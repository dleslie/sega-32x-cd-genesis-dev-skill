// SPDX-License-Identifier: MIT

/**
 * @file edio_wire.c
 * @brief Pure-integer C11 serializer, deserializer, and sliding resync parser for Mega EverDrive EDIO frames.
 */

#include "edio_wire.h"

/**
 * @brief Fills `len` bytes at `dst` with constant byte `val` without requiring hosted libc/newlib.
 */
static void wire_memset(void *dst, uint8_t val, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    size_t i;
    for (i = 0u; i < len; ++i) {
        d[i] = val;
    }
}

/**
 * @brief Copies `len` non-overlapping bytes from `src` to `dst`.
 */
static void wire_memcpy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0u; i < len; ++i) {
        d[i] = s[i];
    }
}

/**
 * @brief Shifts `len` overlapping bytes left or right safely.
 */
static void wire_memmove(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    if (d < s) {
        for (i = 0u; i < len; ++i) {
            d[i] = s[i];
        }
    } else if (d > s) {
        for (i = len; i > 0u; --i) {
            d[i - 1u] = s[i - 1u];
        }
    }
}

/**
 * @brief Compares `len` bytes between two buffers, returning 0 on exact match.
 */
static int wire_memcmp(const uint8_t *a, const uint8_t *b, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (a[i] != b[i]) {
            return (int)a[i] - (int)b[i];
        }
    }
    return 0;
}

/**
 * @brief Writes a 16-bit unsigned integer in big-endian byte order.
 *
 * Preconditions: p points to at least 2 writable bytes.
 * @param p Destination byte buffer.
 * @param v 16-bit value to encode.
 */
static void wr_be16(uint8_t *p, uint16_t v)
{
    /* Shift high byte first so wire order matches Motorola 68000 / Hitachi SH-2 native endianness. */
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Writes a 32-bit unsigned integer in big-endian byte order.
 *
 * Preconditions: p points to at least 4 writable bytes.
 * @param p Destination byte buffer.
 * @param v 32-bit value to encode.
 */
static void wr_be32(uint8_t *p, uint32_t v)
{
    /* Split 32-bit word MSB-to-LSB for alignment-safe encoding on unaligned FIFO buffers. */
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Reads a 16-bit unsigned integer from a big-endian unaligned buffer.
 *
 * Preconditions: p points to at least 2 readable bytes.
 * @param p Source byte buffer.
 * @return Decoded 16-bit value.
 */
static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/**
 * @brief Reads a 32-bit unsigned integer from a big-endian unaligned buffer.
 *
 * Preconditions: p points to at least 4 readable bytes.
 * @param p Source byte buffer.
 * @return Decoded 32-bit value.
 */
static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

uint16_t medpro_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu; /* Standard CCITT-FALSE initial seed */
    size_t i;
    int b;

    if (!data) {
        return crc;
    }

    for (i = 0u; i < len; ++i) {
        /* Align next input byte into top 8 bits of CRC register before bit-by-bit division. */
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (b = 0; b < 8; ++b) {
            /* Fold CCITT generator polynomial 0x1021 whenever bit 15 overflows out. */
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

size_t medpro_pack_telem(const MedProTelem *t, uint8_t out[MEDPRO_TELEM_SIZE])
{
    size_t i;
    uint16_t crc;

    if (!t || !out) {
        return 0u;
    }

    wr_be32(out + 0u, MEDPRO_TELEM_MAGIC);
    out[4] = t->version ? t->version : MEDPRO_WIRE_VER;
    out[5] = t->platform;
    wr_be16(out + 6u, t->seq);
    wr_be16(out + 8u, t->flags);
    out[10] = t->fps;
    out[11] = t->scene_id;
    wr_be16(out + 12u, t->frame_time_ms);
    out[14] = t->master_sh2_pct;
    out[15] = t->slave_sh2_pct;
    out[16] = t->m68k_pct;
    out[17] = t->z80_pct;
    wr_be16(out + 18u, t->sim_us);
    wr_be16(out + 20u, t->render_us);
    wr_be16(out + 22u, t->audio_us);
    wr_be16(out + 24u, t->vblank_wait_us);
    for (i = 0u; i < 4u; ++i) {
        wr_be16(out + 26u + (i * 2u), t->phase_us[i]);
    }
    wr_be16(out + 34u, t->bank_swaps_per_sec);
    out[36] = t->ram_free_256b;
    out[37] = t->stack_watermark_256b;
    out[38] = t->bank_slot6;
    out[39] = t->bank_slot7;
    out[40] = t->master_ccr;
    out[41] = t->slave_ccr;
    wr_be16(out + 42u, t->m68k_heartbeat);
    wr_be16(out + 44u, t->pad1_raw);
    wr_be16(out + 46u, t->pad2_raw);
    out[48] = t->fault_vec;
    out[49] = t->timeout_count;
    wr_be32(out + 50u, t->fault_pc);
    for (i = 0u; i < 6u; ++i) {
        wr_be16(out + 54u + (i * 2u), t->user[i]);
    }

    crc = medpro_crc16(out, 66u);
    wr_be16(out + 66u, crc);
    return MEDPRO_TELEM_SIZE;
}

int medpro_unpack_telem(const uint8_t in[MEDPRO_TELEM_SIZE], MedProTelem *out)
{
    size_t i;
    uint16_t want_crc;
    uint16_t got_crc;

    if (!in || !out) {
        return 0;
    }
    /* Reject misaligned, wrong-version, or non-telemetry packets before validating CRC. */
    if (rd_be32(in + 0u) != MEDPRO_TELEM_MAGIC || in[4] != MEDPRO_WIRE_VER) {
        return 0;
    }
    want_crc = medpro_crc16(in, 66u);
    got_crc = rd_be16(in + 66u);
    if (want_crc != got_crc) {
        return 0;
    }

    out->version = in[4];
    out->platform = in[5];
    out->seq = rd_be16(in + 6u);
    out->flags = rd_be16(in + 8u);
    out->fps = in[10];
    out->scene_id = in[11];
    out->frame_time_ms = rd_be16(in + 12u);
    out->master_sh2_pct = in[14];
    out->slave_sh2_pct = in[15];
    out->m68k_pct = in[16];
    out->z80_pct = in[17];
    out->sim_us = rd_be16(in + 18u);
    out->render_us = rd_be16(in + 20u);
    out->audio_us = rd_be16(in + 22u);
    out->vblank_wait_us = rd_be16(in + 24u);
    for (i = 0u; i < 4u; ++i) {
        out->phase_us[i] = rd_be16(in + 26u + (i * 2u));
    }
    out->bank_swaps_per_sec = rd_be16(in + 34u);
    out->ram_free_256b = in[36];
    out->stack_watermark_256b = in[37];
    out->bank_slot6 = in[38];
    out->bank_slot7 = in[39];
    out->master_ccr = in[40];
    out->slave_ccr = in[41];
    out->m68k_heartbeat = rd_be16(in + 42u);
    out->pad1_raw = rd_be16(in + 44u);
    out->pad2_raw = rd_be16(in + 46u);
    out->fault_vec = in[48];
    out->timeout_count = in[49];
    out->fault_pc = rd_be32(in + 50u);
    for (i = 0u; i < 6u; ++i) {
        out->user[i] = rd_be16(in + 54u + (i * 2u));
    }
    return 1;
}

size_t medpro_pack_cmd(const MedProCmd *c, uint8_t out[MEDPRO_CMD_SIZE])
{
    uint16_t crc;

    if (!c || !out) {
        return 0u;
    }

    wr_be32(out + 0u, MEDPRO_CMD_MAGIC);
    out[4] = c->version ? c->version : MEDPRO_WIRE_VER;
    out[5] = c->op;
    out[6] = c->arg[0];
    out[7] = c->arg[1];
    out[8] = c->arg[2];
    out[9] = c->arg[3];

    crc = medpro_crc16(out, 10u);
    wr_be16(out + 10u, crc);
    return MEDPRO_CMD_SIZE;
}

int medpro_unpack_cmd(const uint8_t in[MEDPRO_CMD_SIZE], MedProCmd *out)
{
    uint16_t want_crc;
    uint16_t got_crc;

    if (!in || !out) {
        return 0;
    }
    /* Verify "SEGC" magic and protocol version before checking trailing CRC-16. */
    if (rd_be32(in + 0u) != MEDPRO_CMD_MAGIC || in[4] != MEDPRO_WIRE_VER) {
        return 0;
    }
    want_crc = medpro_crc16(in, 10u);
    got_crc = rd_be16(in + 10u);
    if (want_crc != got_crc) {
        return 0;
    }

    out->version = in[4];
    out->op = in[5];
    out->arg[0] = in[6];
    out->arg[1] = in[7];
    out->arg[2] = in[8];
    out->arg[3] = in[9];
    return 1;
}

size_t medpro_pack_mem(const MedProMem *m, uint8_t out[MEDPRO_MEM_SIZE])
{
    uint16_t crc;
    size_t copy_len;

    if (!m || !out) {
        return 0u;
    }

    /* Saturate copy_len at 32 bytes so fixed 48-byte wire frame never overruns. */
    copy_len = (m->len > MEDPRO_MEM_MAX_DATA) ? MEDPRO_MEM_MAX_DATA : m->len;
    wr_be32(out + 0u, MEDPRO_MEM_MAGIC);
    out[4] = m->version ? m->version : MEDPRO_WIRE_VER;
    out[5] = (uint8_t)copy_len;
    wr_be16(out + 6u, m->seq);
    wr_be32(out + 8u, m->addr);
    wire_memset(out + 12u, 0, MEDPRO_MEM_MAX_DATA);
    if (copy_len > 0u) {
        wire_memcpy(out + 12u, m->data, copy_len);
    }
    out[44] = 0u;
    out[45] = 0u;

    crc = medpro_crc16(out, 46u);
    wr_be16(out + 46u, crc);
    return MEDPRO_MEM_SIZE;
}

int medpro_unpack_mem(const uint8_t in[MEDPRO_MEM_SIZE], MedProMem *out)
{
    uint16_t want_crc;
    uint16_t got_crc;

    if (!in || !out) {
        return 0;
    }
    if (rd_be32(in + 0u) != MEDPRO_MEM_MAGIC || in[4] != MEDPRO_WIRE_VER) {
        return 0;
    }
    if (in[5] > MEDPRO_MEM_MAX_DATA) {
        return 0;
    }
    want_crc = medpro_crc16(in, 46u);
    got_crc = rd_be16(in + 46u);
    if (want_crc != got_crc) {
        return 0;
    }

    out->version = in[4];
    out->len = in[5];
    out->seq = rd_be16(in + 6u);
    out->addr = rd_be32(in + 8u);
    wire_memcpy(out->data, in + 12u, MEDPRO_MEM_MAX_DATA);
    return 1;
}

void medpro_rx_init(MedProRxParser *p)
{
    if (!p) {
        return;
    }
    wire_memset(p, 0, sizeof(*p));
}

int medpro_rx_feed(MedProRxParser *p, uint8_t byte, MedProCmd *out)
{
    /* Expected 4-byte ASCII preamble 'S','E','G','C' (0x53, 0x45, 0x47, 0x43) */
    static const uint8_t k_magic[4] = { 0x53u, 0x45u, 0x47u, 0x43u };

    if (!p || !out) {
        return 0;
    }

    /* Preamble state machine resynchronizes immediately if junk bytes or 'S' precede a valid frame. */
    if (p->pos < 4u) {
        if (byte == k_magic[p->pos]) {
            p->buf[p->pos++] = byte;
        } else if (byte == k_magic[0]) {
            p->buf[0] = byte;
            p->pos = 1u;
        } else {
            p->pos = 0u;
        }
        return 0;
    }

    p->buf[p->pos++] = byte;
    if (p->pos < MEDPRO_CMD_SIZE) {
        return 0;
    }

    if (medpro_unpack_cmd(p->buf, out)) {
        p->pos = 0u;
        return 1;
    }

    /* Slide buffered window forward until any remaining prefix matches k_magic so valid bytes aren't skipped. */
    wire_memmove(p->buf, p->buf + 1u, MEDPRO_CMD_SIZE - 1u);
    p->pos = (uint8_t)(MEDPRO_CMD_SIZE - 1u);
    while (p->pos > 0u) {
        size_t cmp_len = (p->pos < 4u) ? p->pos : 4u;
        if (wire_memcmp(p->buf, k_magic, cmp_len) == 0) {
            break;
        }
        wire_memmove(p->buf, p->buf + 1u, (size_t)(p->pos - 1u));
        --p->pos;
    }
    return 0;
}

uint16_t medpro_mbx_encode(uint8_t fps, uint8_t scene_id, uint8_t health)
{
    /* Clamp FPS to 6-bit ceiling (63) instead of wrapping modulo 64 on PAL/60fps spikes. */
    uint16_t f6 = (fps > 63u) ? 63u : (uint16_t)fps;
    /* Bits [15:10]=fps, [9:5]=scene_id (5 bits), [4:0]=health/status (5 bits; 0 = nominal). */
    return (uint16_t)((f6 << 10) |
                      (((uint16_t)scene_id & 0x1Fu) << 5) |
                      ((uint16_t)health & 0x1Fu));
}

void medpro_mbx_decode(uint16_t mbx, uint8_t *out_fps, uint8_t *out_scene_id, uint8_t *out_health)
{
    if (out_fps) {
        /* Bits [15:10] hold 6-bit FPS counter. */
        *out_fps = (uint8_t)((mbx >> 10) & 0x3Fu);
    }
    if (out_scene_id) {
        /* Bits [9:5] hold 5-bit scene identifier. */
        *out_scene_id = (uint8_t)((mbx >> 5) & 0x1Fu);
    }
    if (out_health) {
        /* Bits [4:0] hold 5-bit health/fault status. */
        *out_health = (uint8_t)(mbx & 0x1Fu);
    }
}
