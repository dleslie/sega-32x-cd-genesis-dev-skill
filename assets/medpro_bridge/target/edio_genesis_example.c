// SPDX-License-Identifier: MIT

/**
 * @file edio_genesis_example.c
 * @brief Minimal Genesis / SGDK runtime integration example for Mega EverDrive PRO/CORE EDIO USB telemetry.
 *
 * Uses safe zero-write EDIO_SYSSTAT (0xA130D4) strobe detection so unattached consoles and emulators
 * (`ares`, PicoDrive, non-PRO flashcarts) cleanly return false without bus writes or hangs.
 */

#if defined(SGDK_GCC)
#include <genesis.h>
#else
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#endif
#include "edio_wire.h"

#define EDIO_REG_FIFODATA     (*(volatile uint8_t *)0xA130D1)
#define EDIO_REG_FIFOSTAT     (*(volatile uint16_t *)0xA130D2)
#define EDIO_REG_SYSSTAT      (*(volatile uint16_t *)0xA130D4)
#define EDIO_REG_MBX          (*(volatile uint16_t *)0xA130DE)

#define EDIO_SYSSTAT_SIG_MASK 0xFFF0u
#define EDIO_SYSSTAT_SIG_VAL  0x55A0u
#define EDIO_SYSSTAT_STROBE   0x0008u

#define EDIO_FIFO_ARM_RXF     0x4000u /* Active-low: 1 = 68k->ARM USB FIFO empty & safe to write */
#define EDIO_FIFO_RXF_MSK     0x07FFu /* Unread host->68k byte count */

static uint8_t        s_edio_present = 0u;
static uint8_t        s_stream_on    = 1u;
static uint8_t        s_stream_div   = 6u;
static uint16_t       s_frame_ctr    = 0u;
static MedProRxParser s_rx_parser;

/**
 * @brief Probes Mega EverDrive PRO/CORE EDIO hardware via zero-write SYSSTAT strobe verification.
 *
 * Preconditions: Must execute on Motorola 68000 (on 32X hardware, wrap with `RV=1` in WRAM).
 * @return 1 if Mega EverDrive PRO/CORE responds with toggling `0x55A*` strobe signature, else 0.
 */
uint8_t edio_gen_probe(void)
{
    uint16_t s1 = EDIO_REG_SYSSTAT;
    uint16_t s2 = EDIO_REG_SYSSTAT;
    uint16_t limit = 2048u;

    /* Both consecutive reads must carry 0x55A* and flip hardware bit 3 (STATUS_STROBE). */
    if ((s1 & EDIO_SYSSTAT_SIG_MASK) != EDIO_SYSSTAT_SIG_VAL ||
        (s2 & EDIO_SYSSTAT_SIG_MASK) != EDIO_SYSSTAT_SIG_VAL ||
        ((s1 ^ s2) & EDIO_SYSSTAT_STROBE) == 0u) {
        s_edio_present = 0u;
        return 0u;
    }

    /* Flush any stale unread host FIFO bytes left over from boot/menu handoff. */
    while ((EDIO_REG_FIFOSTAT & EDIO_FIFO_RXF_MSK) != 0u && limit > 0u) {
        (void)EDIO_REG_FIFODATA;
        limit--;
    }

    medpro_rx_init(&s_rx_parser);
    EDIO_REG_MBX = medpro_mbx_encode(60u, 0u, 0u);
    s_edio_present = 1u;
    return 1u;
}

/**
 * @brief Transmits one payload block over USB CDC via EDIO `CMD_USB_WR` (`0x22`).
 *
 * Skips transmission immediately with backpressure return 0 when `fifo_b` still holds unread bytes.
 *
 * Preconditions: data != NULL, len > 0.
 * @param data Payload bytes (wire packet or ASCII log text).
 * @param len  Byte length (1..1024).
 * @return 1 if queued into EDIO FIFO, 0 if skipped/absent/busy.
 */
uint8_t edio_gen_usb_tx(const uint8_t *data, uint16_t len)
{
    uint16_t i;

    if (!s_edio_present || !data || len == 0u || len > 1024u) {
        return 0u;
    }
    /* Waitless backpressure: avoid stalling game frame when no USB host is reading. */
    if ((EDIO_REG_FIFOSTAT & EDIO_FIFO_ARM_RXF) == 0u) {
        return 0u;
    }

    EDIO_REG_FIFODATA = (uint8_t)'+';
    EDIO_REG_FIFODATA = (uint8_t)('+' ^ 0xFFu);
    EDIO_REG_FIFODATA = 0x22u;               /* CMD_USB_WR */
    EDIO_REG_FIFODATA = (uint8_t)(0x22u ^ 0xFFu);
    EDIO_REG_FIFODATA = (uint8_t)((len >> 8) & 0xFFu);
    EDIO_REG_FIFODATA = (uint8_t)(len & 0xFFu);
    for (i = 0u; i < len; ++i) {
        EDIO_REG_FIFODATA = data[i];
    }
    return 1u;
}

/**
 * @brief Sends a NUL-terminated plain-text log line to `medpro_bridge` over USB CDC.
 *
 * Preconditions: msg != NULL.
 * @param msg Text string (newline recommended for immediate SSE/OSC line flush).
 * @return 1 if transmitted, 0 on absent/busy FIFO.
 */
uint8_t edio_gen_log(const char *msg)
{
    uint16_t len = 0u;
    if (!msg) {
        return 0u;
    }
    while (msg[len] != '\0' && len < 240u) {
        len++;
    }
    if (len == 0u) {
        return 0u;
    }
    return edio_gen_usb_tx((const uint8_t *)msg, len);
}

/**
 * @brief Per-frame telemetry, hardware mailbox update, and remote command poll for Genesis/SGDK games.
 *
 * Call once per frame after gameplay + VBlank prep.
 *
 * Preconditions: `edio_gen_probe()` called at boot.
 * @param fps      Current measured frames per second.
 * @param scene_id Current game state / level identifier.
 * @param m68k_pct Estimated Motorola 68000 frame budget load percentage (0..100).
 * @param pad1     Current raw Pad 1 bitmask.
 */
void edio_gen_frame_service(uint8_t fps, uint8_t scene_id, uint8_t m68k_pct, uint16_t pad1)
{
    uint16_t rx_avail;
    MedProCmd cmd;
    uint8_t pkt[MEDPRO_TELEM_SIZE];

    if (!s_edio_present) {
        return;
    }

    s_frame_ctr++;
    EDIO_REG_MBX = medpro_mbx_encode(fps, scene_id, 0u);

    /* Drain up to 32 bytes per frame from host->68k FIFO without stalling VBlank. */
    rx_avail = (uint16_t)(EDIO_REG_FIFOSTAT & EDIO_FIFO_RXF_MSK);
    if (rx_avail > 32u) {
        rx_avail = 32u;
    }
    while (rx_avail-- > 0u) {
        if (medpro_rx_feed(&s_rx_parser, EDIO_REG_FIFODATA, &cmd)) {
            if (cmd.op == MEDPRO_OP_PING) {
                /* Force immediate telemetry packet on next block. */
                s_stream_on = 1u;
                s_frame_ctr = s_stream_div;
            } else if (cmd.op == MEDPRO_OP_SET_STREAM) {
                s_stream_on = cmd.arg[0] ? 1u : 0u;
                s_stream_div = cmd.arg[1] ? cmd.arg[1] : 1u;
            }
        }
    }

    if (s_stream_on && (s_frame_ctr % s_stream_div) == 0u) {
        MedProTelem t;
        memset(&t, 0, sizeof(t));
        t.version = MEDPRO_WIRE_VER;
        t.platform = MEDPRO_PLAT_GENESIS;
        t.seq = s_frame_ctr;
        t.fps = fps;
        t.scene_id = scene_id;
        t.frame_time_ms = (fps >= 50u) ? 16u : 33u;
        t.m68k_pct = m68k_pct;
        t.m68k_heartbeat = s_frame_ctr;
        t.pad1_raw = pad1;
        medpro_pack_telem(&t, pkt);
        (void)edio_gen_usb_tx(pkt, (uint16_t)sizeof(pkt));
    }
}
