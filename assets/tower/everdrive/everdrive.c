/**
 * @file everdrive.c
 * @brief Mega EverDrive PRO / CORE EDIO & USB Debug Implementation (`0xA130D0..DF`).
 *
 * SPDX-License-Identifier: MIT
 */

#include "everdrive.h"

static bool s_evd_present = false;

/**
 * @brief Waits briefly until `EDIO_FIFO_ARM_RXF` goes high (68k->ARM FIFO empty & ready for a packet).
 */
static bool wait_fifo_tx_empty(uint32_t max_spins)
{
    while (max_spins-- > 0u) {
        /* Active-low flag: bit 14 == 1 indicates MCU finished draining prior packet. */
        if ((EDIO_REG_FIFOSTAT & EDIO_FIFO_ARM_RXF) != 0u) {
            return true;
        }
        __asm__ volatile ("nop");
    }
    return false;
}

/**
 * @brief Sends a 4-byte EDIO command header (`+`, `+^0xFF`, `cmd`, `cmd^0xFF`).
 */
static bool send_cmd_hdr(uint8_t cmd)
{
    uint8_t hdr[4];
    hdr[0] = (uint8_t)'+';
    hdr[1] = (uint8_t)('+' ^ 0xFFu);
    hdr[2] = cmd;
    hdr[3] = (uint8_t)(cmd ^ 0xFFu);
    return evd_fifo_write(hdr, 4u);
}

bool evd_probe(void)
{
    uint16_t s1 = EDIO_REG_SYSSTAT;
    uint16_t s2 = EDIO_REG_SYSSTAT;

    /* Zero-write verification: PRO/CORE always returns 0x55A* and flips strobe bit 3 per read. */
    if ((s1 & EDIO_SYSSTAT_SIG_MASK) != EDIO_SYSSTAT_SIG_VAL ||
        (s2 & EDIO_SYSSTAT_SIG_MASK) != EDIO_SYSSTAT_SIG_VAL ||
        ((s1 ^ s2) & EDIO_STAT_STROBE) == 0u) {
        s_evd_present = false;
        return false;
    }

    s_evd_present = true;
    return true;
}

bool evd_init(void)
{
    uint16_t limit = 2048u;

    if (!evd_probe()) {
        return false;
    }

    /* Drain residual bytes in the 2 KiB Host->68k RX FIFO from OS menu boot. */
    while ((EDIO_REG_FIFOSTAT & EDIO_FIFO_RXF_MSK) != 0u && limit > 0u) {
        (void)EDIO_REG_FIFODATA;
        limit--;
    }

    return true;
}

uint16_t evd_fifo_rx_avail(void)
{
    if (!s_evd_present) {
        return 0u;
    }
    return (uint16_t)(EDIO_REG_FIFOSTAT & EDIO_FIFO_RXF_MSK);
}

uint16_t evd_fifo_read(void *dst, uint16_t len)
{
    uint8_t *out = (uint8_t *)dst;
    uint16_t got = 0u;

    if (!s_evd_present || !out || len == 0u) {
        return 0u;
    }

    while (got < len) {
        uint32_t timeout = 50000u;
        uint16_t avail = (uint16_t)(EDIO_REG_FIFOSTAT & EDIO_FIFO_RXF_MSK);
        /* Poll boundedly when RX FIFO temporarily drains mid-sector. */
        while (avail == 0u && timeout-- > 0u) {
            avail = (uint16_t)(EDIO_REG_FIFOSTAT & EDIO_FIFO_RXF_MSK);
            __asm__ volatile ("nop");
        }
        if (avail == 0u) {
            break;
        }
        while (avail-- > 0u && got < len) {
            out[got++] = EDIO_REG_FIFODATA;
        }
    }
    return got;
}

bool evd_fifo_write(const void *src, uint16_t len)
{
    const uint8_t *in = (const uint8_t *)src;
    uint16_t i;

    if (!s_evd_present) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    if (!in) {
        return false;
    }

    if (!wait_fifo_tx_empty(5000u)) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        EDIO_REG_FIFODATA = in[i];
    }
    return true;
}

bool evd_usb_write(const void *src, uint16_t len)
{
    const uint8_t *in = (const uint8_t *)src;
    uint16_t i;

    if (!s_evd_present || !in || len == 0u || len > 1024u) {
        return false;
    }
    /* Non-blocking backpressure check: never stall gameplay when host isn't draining USB. */
    if ((EDIO_REG_FIFOSTAT & EDIO_FIFO_ARM_RXF) == 0u) {
        return false;
    }

    EDIO_REG_FIFODATA = (uint8_t)'+';
    EDIO_REG_FIFODATA = (uint8_t)('+' ^ 0xFFu);
    EDIO_REG_FIFODATA = EDIO_CMD_USB_WR;
    EDIO_REG_FIFODATA = (uint8_t)(EDIO_CMD_USB_WR ^ 0xFFu);
    EDIO_REG_FIFODATA = (uint8_t)((len >> 8) & 0xFFu);
    EDIO_REG_FIFODATA = (uint8_t)(len & 0xFFu);
    for (i = 0u; i < len; ++i) {
        EDIO_REG_FIFODATA = in[i];
    }
    return true;
}

void evd_set_mbx(uint16_t val)
{
    if (s_evd_present) {
        EDIO_REG_MBX = val;
    }
}

void evd_put_char(char c)
{
    (void)evd_usb_write(&c, 1u);
}

void evd_puts(const char *str)
{
    uint16_t len = 0u;
    if (!str) {
        return;
    }
    while (str[len] != '\0' && len < 1024u) {
        len++;
    }
    if (len > 0u) {
        (void)evd_usb_write(str, len);
    }
}

bool evd_read_sectors(uint32_t sector_lba, void *dst_buffer, uint16_t sector_count)
{
    uint8_t args[8];
    uint8_t resp = 0xFFu;
    uint8_t *dst = (uint8_t *)dst_buffer;
    uint16_t s;

    if (!evd_probe() || !dst || sector_count == 0u) {
        return false;
    }

    if (!send_cmd_hdr(EDIO_CMD_DISK_RD)) {
        return false;
    }

    /* Pack big-endian 32-bit starting LBA and 32-bit sector count for CMD_DISK_RD. */
    args[0] = (uint8_t)((sector_lba >> 24) & 0xFFu);
    args[1] = (uint8_t)((sector_lba >> 16) & 0xFFu);
    args[2] = (uint8_t)((sector_lba >> 8) & 0xFFu);
    args[3] = (uint8_t)(sector_lba & 0xFFu);
    args[4] = 0u;
    args[5] = 0u;
    args[6] = (uint8_t)((sector_count >> 8) & 0xFFu);
    args[7] = (uint8_t)(sector_count & 0xFFu);

    for (s = 0u; s < 8u; ++s) {
        EDIO_REG_FIFODATA = args[s];
    }

    if (evd_fifo_read(&resp, 1u) != 1u || resp != 0u) {
        return false;
    }

    for (s = 0u; s < sector_count; ++s) {
        if (evd_fifo_read(dst + ((uint32_t)s * 512u), 512u) != 512u) {
            return false;
        }
    }
    return true;
}
