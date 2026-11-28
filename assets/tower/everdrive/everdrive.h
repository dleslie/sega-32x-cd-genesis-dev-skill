/**
 * @file everdrive.h
 * @brief Mega EverDrive PRO / CORE EDIO Driver & USB Debug Interface (`0xA130D0..DF`).
 *
 * Implements the real Mega EverDrive PRO/CORE EDIO hardware registers (`krikzz/mega-ed-pub`),
 * zero-write `SYSSTAT` strobe presence detection, active-low FIFO transfers, `CMD_USB_WR`
 * streaming, hardware mailbox telemetry, and MicroSD `CMD_DISK_RD` sector reads.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef _EVERDRIVE_H_
#define _EVERDRIVE_H_

#if defined(SGDK_GCC)
#include <genesis.h>
#else
#include <stdint.h>
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Mega EverDrive PRO / CORE EDIO Hardware Registers (0xA130D0..0xA130DF)     */
/* ========================================================================== */

#define EDIO_REG_FIFODATA       (*(volatile uint8_t *)0xA130D1)  /**< 8-bit bidirectional FIFO port     */
#define EDIO_REG_FIFOSTAT       (*(volatile uint16_t *)0xA130D2) /**< FIFO status & unread RX count     */
#define EDIO_REG_SYSSTAT        (*(volatile uint16_t *)0xA130D4) /**< Command status & strobe signature */
#define EDIO_REG_TIMER          (*(volatile uint16_t *)0xA130D6) /**< 16-bit 1 ms hardware tick counter */
#define EDIO_REG_MEMDATA        (*(volatile uint8_t *)0xA130D9)  /**< Serial cartridge memory port      */
#define EDIO_REG_MEMADDR        (*(volatile uint8_t *)0xA130DB)  /**< Serial cartridge address select   */
#define EDIO_REG_SSTCTRL        (*(volatile uint16_t *)0xA130DC) /**< Save state & in-game menu control */
#define EDIO_REG_MBX            (*(volatile uint16_t *)0xA130DE) /**< 16-bit host/68k Mailbox register  */

/* FIFOSTAT (0xA130D2) bitfields (active-low empty flags) */
#define EDIO_FIFO_CPU_RXF       0x8000u /**< 1 = Host->68k FIFO empty; 0 = bytes ready to read      */
#define EDIO_FIFO_ARM_RXF       0x4000u /**< 1 = 68k->ARM FIFO empty & safe for CMD_USB_WR writes   */
#define EDIO_FIFO_RXF_MSK       0x07FFu /**< Number of unread Host->68k bytes waiting (0..2048)     */

/* SYSSTAT (0xA130D4) signature and flags */
#define EDIO_SYSSTAT_SIG_MASK   0xFFF0u /**< Constant upper nibbles mask (`0x55A*`)                 */
#define EDIO_SYSSTAT_SIG_VAL    0x55A0u /**< Expected constant upper signature (`0x55A*`)           */
#define EDIO_STAT_CFG_OK        0x0001u /**< MCU configuration complete                             */
#define EDIO_STAT_CMD_OK        0x0002u /**< MCU finished executing last command                    */
#define EDIO_STAT_FPG_OK        0x0004u /**< FPGA bitstream ready                                   */
#define EDIO_STAT_STROBE        0x0008u /**< Hardware strobe bit that toggles on every SYSSTAT read */

/* Standard EDIO MCU opcodes */
#define EDIO_CMD_USB_WR         0x22u   /**< Write length-prefixed payload to host USB CDC port     */
#define EDIO_CMD_DISK_RD        0xC2u   /**< Read raw 512-byte MicroSD sectors by LBA               */

/**
 * @brief Safely probes Mega EverDrive PRO/CORE EDIO hardware without performing bus writes.
 *
 * Reads `EDIO_REG_SYSSTAT` (`0xA130D4`) twice and checks that both reads match `0x55A*`
 * while flipping hardware bit 3 (`EDIO_STAT_STROBE`). Safe on stock Genesis, Sega CD,
 * non-PRO flashcarts, and emulators (which return `0` / `0xFFFF` and never toggle).
 * Note: On real 32X hardware (`ADEN=1`), call from 68000 WRAM under `RV=1` (`0xA15107`).
 *
 * @return true if Mega EverDrive PRO/CORE EDIO responds, false otherwise.
 */
bool evd_probe(void);

/**
 * @brief Probes EverDrive EDIO hardware, flushes stale RX FIFO bytes, and marks active state.
 *
 * Preconditions: Must execute on Motorola 68000 (`RV=1` if running behind 32X).
 * @return true if Mega EverDrive PRO/CORE initialized successfully.
 */
bool evd_init(void);

/**
 * @brief Returns unread Host->68k byte count currently buffered in the EDIO RX FIFO.
 *
 * @return Unread byte count (`0..2048`), or `0` if EverDrive is absent.
 */
uint16_t evd_fifo_rx_avail(void);

/**
 * @brief Reads up to `len` bytes from the EDIO RX FIFO (`0xA130D1`) with bounded timeout.
 *
 * Preconditions: `dst != NULL`.
 * @param dst Destination byte buffer.
 * @param len Desired byte count.
 * @return Actual bytes read (`0..len`).
 */
uint16_t evd_fifo_read(void *dst, uint16_t len);

/**
 * @brief Writes `len` raw bytes into the EDIO TX FIFO (`0xA130D1`) respecting `FIFO_ARM_RXF`.
 *
 * Preconditions: `src != NULL` when `len > 0`.
 * @param src Source byte buffer.
 * @param len Byte count to write.
 * @return true if all bytes were written, false on absent hardware or timeout.
 */
bool evd_fifo_write(const void *src, uint16_t len);

/**
 * @brief Sends a framed `CMD_USB_WR` (`0x22`) packet over USB CDC to the host (`medpro_bridge`).
 *
 * Uses active-low `EDIO_FIFO_ARM_RXF` backpressure so calls return false immediately
 * without stalling VBlank when no host terminal is draining USB.
 *
 * Preconditions: `src != NULL` when `len > 0`.
 * @param src Payload byte buffer.
 * @param len Payload length (`1..1024`).
 * @return true if queued to EDIO FIFO, false if absent, busy, or out of range.
 */
bool evd_usb_write(const void *src, uint16_t len);

/**
 * @brief Writes a 16-bit diagnostic word into `EDIO_REG_MBX` (`0xA130DE`), mirrored at FCI `0x01800300`.
 *
 * @param val 16-bit status or crash breadcrumb word.
 */
void evd_set_mbx(uint16_t val);

/**
 * @brief Sends a single character over USB link via `evd_usb_write()`.
 *
 * @param c ASCII character to transmit.
 */
void evd_put_char(char c);

/**
 * @brief Sends a NUL-terminated string over USB link via `evd_usb_write()`.
 *
 * Preconditions: `str != NULL`.
 * @param str NUL-terminated string (sent without trailing NUL).
 */
void evd_puts(const char *str);

/**
 * @brief Streams 512-byte sectors from the MicroSD card directly into RAM using `CMD_DISK_RD`.
 *
 * Preconditions: `evd_probe()` succeeds, `dst_buffer != NULL`, `sector_count > 0`.
 * @param sector_lba   Starting 32-bit Logical Block Address on MicroSD.
 * @param dst_buffer   Destination memory buffer.
 * @param sector_count Number of 512-byte sectors to read.
 * @return true on success, false on missing hardware, MCU error, or timeout.
 */
bool evd_read_sectors(uint32_t sector_lba, void *dst_buffer, uint16_t sector_count);

#ifdef __cplusplus
}
#endif

#endif /* _EVERDRIVE_H_ */
