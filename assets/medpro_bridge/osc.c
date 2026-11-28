// SPDX-License-Identifier: MIT

/**
 * @file osc.c
 * @brief Configurable bidirectional OSC 1.0 UDP encoder/decoder and telemetry/command mapper.
 */

#include "osc.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/**
 * @brief Rounds a length up to the 4-byte OSC padding boundary.
 */
static size_t osc_pad4(size_t n)
{
    return (n + 3u) & ~3u;
}

/**
 * @brief Encodes a NUL-terminated 4-byte padded OSC string into out at offset pos.
 */
static size_t osc_put_str(uint8_t *out, size_t cap, size_t pos, const char *s)
{
    size_t len = strlen(s);
    size_t padded = osc_pad4(len + 1u);
    if (pos + padded > cap) {
        return 0u;
    }
    memcpy(out + pos, s, len);
    memset(out + pos + len, 0, padded - len);
    return pos + padded;
}

/**
 * @brief Writes a 32-bit big-endian integer into an OSC packet buffer.
 */
static void osc_wr32(uint8_t *p, uint32_t v)
{
    /* OSC 1.0 specifies big-endian network order for all ints, floats, and element sizes. */
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Reads a 32-bit big-endian integer from an OSC packet buffer.
 */
static uint32_t osc_rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/**
 * @brief Reads a NUL-terminated 4-byte padded OSC string safely from an incoming packet.
 */
static int osc_get_str(const uint8_t *buf, size_t len, size_t *io_pos, char *dst, size_t dst_cap)
{
    size_t pos = *io_pos;
    size_t end = pos;
    while (end < len && buf[end] != '\0') {
        ++end;
    }
    if (end >= len) {
        return -1;
    }
    size_t slen = end - pos;
    size_t padded = osc_pad4(slen + 1u);
    if (pos + padded > len) {
        return -1;
    }
    if (dst && dst_cap > 0u) {
        size_t cp = (slen < dst_cap - 1u) ? slen : (dst_cap - 1u);
        memcpy(dst, buf + pos, cp);
        dst[cp] = '\0';
    }
    *io_pos = pos + padded;
    return 0;
}

/**
 * @brief Normalizes the configurable OSC address prefix to `/<name>` with no trailing slash.
 */
static void normalize_prefix(const char *src, char *dst, size_t cap)
{
    size_t plen;
    if (!src || src[0] == '\0') {
        snprintf(dst, cap, "/sega");
        return;
    }
    if (src[0] == '/') {
        snprintf(dst, cap, "%.46s", src);
    } else {
        snprintf(dst, cap, "/%.45s", src);
    }
    plen = strlen(dst);
    while (plen > 1u && dst[plen - 1u] == '/') {
        dst[--plen] = '\0';
    }
    if (plen == 1u && dst[0] == '/') {
        dst[0] = '\0';
    }
}

size_t medpro_osc_encode_msg(const MedProOscMsg *msg, uint8_t *out, size_t cap)
{
    char tags[MEDPRO_OSC_MAX_ARGS + 2u];
    int i;
    size_t pos = 0u;

    if (!msg || !out || msg->address[0] != '/' || msg->argc < 0 || msg->argc > (int)MEDPRO_OSC_MAX_ARGS) {
        return 0u;
    }

    pos = osc_put_str(out, cap, pos, msg->address);
    if (pos == 0u) {
        return 0u;
    }

    tags[0] = ',';
    for (i = 0; i < msg->argc; ++i) {
        tags[1 + i] = msg->args[i].type;
    }
    tags[1 + msg->argc] = '\0';

    pos = osc_put_str(out, cap, pos, tags);
    if (pos == 0u) {
        return 0u;
    }

    for (i = 0; i < msg->argc; ++i) {
        const MedProOscArg *a = &msg->args[i];
        if (a->type == 'i') {
            if (pos + 4u > cap) {
                return 0u;
            }
            osc_wr32(out + pos, (uint32_t)a->i);
            pos += 4u;
        } else if (a->type == 'f') {
            uint32_t bits = 0u;
            if (pos + 4u > cap) {
                return 0u;
            }
            memcpy(&bits, &a->f, 4u);
            osc_wr32(out + pos, bits);
            pos += 4u;
        } else if (a->type == 's') {
            pos = osc_put_str(out, cap, pos, a->s);
            if (pos == 0u) {
                return 0u;
            }
        } else if (a->type == 'T' || a->type == 'F') {
            /* OSC boolean 'T'/'F' carry zero argument payload bytes. */
        } else {
            return 0u;
        }
    }
    return pos;
}

int medpro_osc_decode_msg(const uint8_t *buf, size_t len, MedProOscMsg *out)
{
    char tags[MEDPRO_OSC_MAX_ARGS + 4u];
    size_t pos = 0u;
    int i;

    if (!buf || !out || len < 8u || (len & 3u) != 0u) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (osc_get_str(buf, len, &pos, out->address, sizeof(out->address)) != 0 || out->address[0] != '/') {
        return -1;
    }
    if (pos >= len) {
        return 0;
    }
    if (osc_get_str(buf, len, &pos, tags, sizeof(tags)) != 0 || tags[0] != ',') {
        return -1;
    }

    for (i = 1; tags[i] != '\0' && out->argc < (int)MEDPRO_OSC_MAX_ARGS; ++i) {
        MedProOscArg *a = &out->args[out->argc++];
        a->type = tags[i];
        if (a->type == 'i') {
            if (pos + 4u > len) {
                return -1;
            }
            a->i = (int32_t)osc_rd32(buf + pos);
            pos += 4u;
        } else if (a->type == 'f') {
            uint32_t bits;
            if (pos + 4u > len) {
                return -1;
            }
            bits = osc_rd32(buf + pos);
            memcpy(&a->f, &bits, 4u);
            pos += 4u;
        } else if (a->type == 's') {
            if (osc_get_str(buf, len, &pos, a->s, sizeof(a->s)) != 0) {
                return -1;
            }
        } else if (a->type == 'T') {
            a->i = 1;
        } else if (a->type == 'F') {
            a->i = 0;
        } else {
            return -1;
        }
    }
    return 0;
}

size_t medpro_osc_bundle_begin(uint8_t *out, size_t cap)
{
    if (!out || cap < 16u) {
        return 0u;
    }
    memcpy(out, "#bundle\0", 8u);
    /* Immediate timetag (0, 1) requests immediate delivery without scheduling delay. */
    osc_wr32(out + 8u, 0u);
    osc_wr32(out + 12u, 1u);
    return 16u;
}

size_t medpro_osc_bundle_add(uint8_t *out, size_t cap, size_t pos, const MedProOscMsg *msg)
{
    size_t el_len;
    if (!out || !msg || pos < 16u || pos + 4u >= cap) {
        return 0u;
    }
    el_len = medpro_osc_encode_msg(msg, out + pos + 4u, cap - pos - 4u);
    if (el_len == 0u) {
        return 0u;
    }
    osc_wr32(out + pos, (uint32_t)el_len);
    return pos + 4u + el_len;
}

int medpro_osc_open(MedProOscCtx *osc, const char *bind_ip, uint16_t port, const char *prefix)
{
    struct sockaddr_in sa;
    socklen_t slen = (socklen_t)sizeof(sa);
    int fd;
    int yes = 1;
    int flags;

    if (!osc) {
        return -1;
    }
    memset(osc, 0, sizeof(*osc));
    osc->sock = -1;
    normalize_prefix(prefix, osc->prefix, sizeof(osc->prefix));

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (!bind_ip || bind_ip[0] == '\0' || strcmp(bind_ip, "0.0.0.0") == 0) {
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip, &sa.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    if (getsockname(fd, (struct sockaddr *)&sa, &slen) == 0) {
        osc->port = ntohs(sa.sin_port);
    } else {
        osc->port = port;
    }

    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    osc->sock = fd;
    return 0;
}

void medpro_osc_close(MedProOscCtx *osc)
{
    if (!osc) {
        return;
    }
    if (osc->sock >= 0) {
        close(osc->sock);
        osc->sock = -1;
    }
    memset(osc->subs, 0, sizeof(osc->subs));
}

int medpro_osc_add_sub(MedProOscCtx *osc, const struct sockaddr_in *addr, int pinned,
                       uint64_t now_ms, uint32_t ttl_sec)
{
    size_t i;
    int free_idx = -1;
    uint32_t ttl = (ttl_sec == 0u) ? MEDPRO_OSC_DEFAULT_TTL : ttl_sec;

    if (!osc || !addr) {
        return -1;
    }
    for (i = 0u; i < MEDPRO_OSC_MAX_SUBS; ++i) {
        if (osc->subs[i].in_use &&
            osc->subs[i].addr.sin_addr.s_addr == addr->sin_addr.s_addr &&
            osc->subs[i].addr.sin_port == addr->sin_port) {
            osc->subs[i].pinned |= pinned;
            osc->subs[i].expire_ms = now_ms + (uint64_t)ttl * 1000u;
            return 0;
        }
        if (!osc->subs[i].in_use && free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx < 0) {
        return -1;
    }
    osc->subs[free_idx].in_use = 1;
    osc->subs[free_idx].pinned = pinned;
    osc->subs[free_idx].addr = *addr;
    osc->subs[free_idx].expire_ms = now_ms + (uint64_t)ttl * 1000u;
    return 0;
}

void medpro_osc_remove_sub(MedProOscCtx *osc, const struct sockaddr_in *addr)
{
    size_t i;
    if (!osc || !addr) {
        return;
    }
    for (i = 0u; i < MEDPRO_OSC_MAX_SUBS; ++i) {
        if (osc->subs[i].in_use &&
            osc->subs[i].addr.sin_addr.s_addr == addr->sin_addr.s_addr &&
            osc->subs[i].addr.sin_port == addr->sin_port) {
            osc->subs[i].in_use = 0;
        }
    }
}

void medpro_osc_prune_subs(MedProOscCtx *osc, uint64_t now_ms)
{
    size_t i;
    if (!osc) {
        return;
    }
    for (i = 0u; i < MEDPRO_OSC_MAX_SUBS; ++i) {
        if (osc->subs[i].in_use && !osc->subs[i].pinned && now_ms >= osc->subs[i].expire_ms) {
            osc->subs[i].in_use = 0;
        }
    }
}

/**
 * @brief Recursively unpacks an OSC `#bundle` or single message and invokes handler callback.
 */
static int osc_dispatch_packet(const uint8_t *buf, size_t len, const struct sockaddr_in *src,
                               MedProOscCmdHandler cb, void *ctx)
{
    int count = 0;
    if (len >= 16u && memcmp(buf, "#bundle\0", 8u) == 0) {
        size_t pos = 16u;
        while (pos + 4u <= len) {
            uint32_t el_len = osc_rd32(buf + pos);
            pos += 4u;
            if (el_len == 0u || pos + el_len > len) {
                break;
            }
            count += osc_dispatch_packet(buf + pos, el_len, src, cb, ctx);
            pos += (size_t)el_len;
        }
        return count;
    }

    MedProOscMsg msg;
    if (medpro_osc_decode_msg(buf, len, &msg) == 0) {
        if (cb) {
            cb(&msg, src, ctx);
        }
        return 1;
    }
    return 0;
}

int medpro_osc_poll_rx(MedProOscCtx *osc, uint64_t now_ms, MedProOscCmdHandler cb, void *ctx)
{
    uint8_t buf[2048];
    int total = 0;

    if (!osc || osc->sock < 0) {
        return 0;
    }
    (void)now_ms;

    for (;;) {
        struct sockaddr_in src;
        socklen_t slen = (socklen_t)sizeof(src);
        ssize_t n = recvfrom(osc->sock, buf, sizeof(buf), 0, (struct sockaddr *)&src, &slen);
        if (n <= 0) {
            break;
        }
        total += osc_dispatch_packet(buf, (size_t)n, &src, cb, ctx);
    }
    return total;
}

/**
 * @brief Broadcasts an encoded UDP OSC packet or bundle to all active subscribers.
 */
static void osc_broadcast_pkt(MedProOscCtx *osc, const uint8_t *pkt, size_t len, uint64_t now_ms)
{
    size_t i;
    if (!osc || osc->sock < 0 || !pkt || len == 0u) {
        return;
    }
    medpro_osc_prune_subs(osc, now_ms);
    for (i = 0u; i < MEDPRO_OSC_MAX_SUBS; ++i) {
        if (osc->subs[i].in_use) {
            (void)sendto(osc->sock, pkt, len, 0,
                         (const struct sockaddr *)&osc->subs[i].addr,
                         (socklen_t)sizeof(osc->subs[i].addr));
        }
    }
}

/**
 * @brief Appends a prefixed multi-integer OSC message into an active bundle.
 */
static size_t osc_add_ints(const MedProOscCtx *osc, uint8_t *buf, size_t cap, size_t pos,
                           const char *suffix, const int32_t *vals, int count)
{
    MedProOscMsg m;
    int i;
    if (pos == 0u) {
        return 0u;
    }
    memset(&m, 0, sizeof(m));
    snprintf(m.address, sizeof(m.address), "%.47s%.78s", osc->prefix, suffix);
    m.argc = count;
    for (i = 0; i < count; ++i) {
        m.args[i].type = 'i';
        m.args[i].i = vals[i];
    }
    return medpro_osc_bundle_add(buf, cap, pos, &m);
}

void medpro_osc_publish_telem(MedProOscCtx *osc, const MedProTelem *t, uint64_t now_ms)
{
    uint8_t pkt[1536];
    size_t pos;
    int32_t v[8];
    size_t i;

    if (!osc || !t) {
        return;
    }
    pos = medpro_osc_bundle_begin(pkt, sizeof(pkt));
    if (pos == 0u) {
        return;
    }

    v[0] = (int32_t)t->fps;
    v[1] = (int32_t)t->frame_time_ms;
    v[2] = (int32_t)t->platform;
    v[3] = (int32_t)t->scene_id;
    v[4] = (int32_t)t->flags;
    pos = osc_add_ints(osc, pkt, sizeof(pkt), pos, "/profile/fps", v, 5);

    v[0] = (int32_t)t->master_sh2_pct;
    v[1] = (int32_t)t->slave_sh2_pct;
    v[2] = (int32_t)t->m68k_pct;
    v[3] = (int32_t)t->z80_pct;
    pos = osc_add_ints(osc, pkt, sizeof(pkt), pos, "/profile/cpu", v, 4);

    v[0] = (int32_t)t->sim_us;
    v[1] = (int32_t)t->render_us;
    v[2] = (int32_t)t->audio_us;
    v[3] = (int32_t)t->vblank_wait_us;
    for (i = 0u; i < 4u; ++i) {
        v[4u + i] = (int32_t)t->phase_us[i];
    }
    pos = osc_add_ints(osc, pkt, sizeof(pkt), pos, "/profile/phases", v, 8);

    v[0] = (int32_t)t->ram_free_256b * 256;
    v[1] = (int32_t)t->stack_watermark_256b * 256;
    v[2] = (int32_t)t->bank_swaps_per_sec;
    v[3] = (int32_t)t->bank_slot6;
    v[4] = (int32_t)t->bank_slot7;
    v[5] = (int32_t)t->master_ccr;
    v[6] = (int32_t)t->slave_ccr;
    pos = osc_add_ints(osc, pkt, sizeof(pkt), pos, "/profile/memory", v, 7);

    v[0] = (int32_t)t->m68k_heartbeat;
    v[1] = (int32_t)t->pad1_raw;
    v[2] = (int32_t)t->pad2_raw;
    v[3] = (int32_t)t->fault_vec;
    v[4] = (int32_t)t->timeout_count;
    v[5] = (int32_t)t->fault_pc;
    pos = osc_add_ints(osc, pkt, sizeof(pkt), pos, "/profile/hw", v, 6);

    for (i = 0u; i < 6u; ++i) {
        v[i] = (int32_t)t->user[i];
    }
    pos = osc_add_ints(osc, pkt, sizeof(pkt), pos, "/profile/user", v, 6);

    if (pos > 16u) {
        osc_broadcast_pkt(osc, pkt, pos, now_ms);
    }
}

void medpro_osc_publish_hw(MedProOscCtx *osc, uint16_t mbx, const EdVdcInfo *vdc,
                           int connected, uint64_t now_ms)
{
    uint8_t pkt[512];
    size_t pos;
    MedProOscMsg m;

    if (!osc || !vdc) {
        return;
    }
    pos = medpro_osc_bundle_begin(pkt, sizeof(pkt));
    if (pos == 0u) {
        return;
    }

    memset(&m, 0, sizeof(m));
    snprintf(m.address, sizeof(m.address), "%.47s/hw/mbx", osc->prefix);
    m.argc = 2;
    m.args[0].type = 'i';
    m.args[0].i = (int32_t)mbx;
    m.args[1].type = 'i';
    m.args[1].i = connected ? 1 : 0;
    pos = medpro_osc_bundle_add(pkt, sizeof(pkt), pos, &m);

    memset(&m, 0, sizeof(m));
    snprintf(m.address, sizeof(m.address), "%.47s/hw/vdc", osc->prefix);
    m.argc = 4;
    m.args[0].type = 'f';
    m.args[0].f = (float)vdc->v50_mv / 1000.0f;
    m.args[1].type = 'f';
    m.args[1].f = (float)vdc->v25_mv / 1000.0f;
    m.args[2].type = 'f';
    m.args[2].f = (float)vdc->v12_mv / 1000.0f;
    m.args[3].type = 'f';
    m.args[3].f = (float)vdc->bat_mv / 1000.0f;
    pos = medpro_osc_bundle_add(pkt, sizeof(pkt), pos, &m);

    if (pos > 16u) {
        osc_broadcast_pkt(osc, pkt, pos, now_ms);
    }
}

void medpro_osc_publish_mem(MedProOscCtx *osc, const MedProMem *mem, uint64_t now_ms)
{
    MedProOscMsg m;
    uint8_t pkt[256];
    size_t len;
    char hex[MEDPRO_MEM_MAX_DATA * 2u + 1u];
    uint8_t i;

    if (!osc || !mem) {
        return;
    }
    memset(&m, 0, sizeof(m));
    snprintf(m.address, sizeof(m.address), "%.47s/mem/peek", osc->prefix);
    m.argc = 3;
    m.args[0].type = 'i';
    m.args[0].i = (int32_t)mem->addr;
    m.args[1].type = 'i';
    m.args[1].i = (int32_t)mem->len;
    for (i = 0u; i < mem->len && i < MEDPRO_MEM_MAX_DATA; ++i) {
        snprintf(hex + (i * 2u), 3u, "%02X", mem->data[i]);
    }
    hex[i * 2u] = '\0';
    m.args[2].type = 's';
    snprintf(m.args[2].s, sizeof(m.args[2].s), "%.120s", hex);

    len = medpro_osc_encode_msg(&m, pkt, sizeof(pkt));
    if (len > 0u) {
        osc_broadcast_pkt(osc, pkt, len, now_ms);
    }
}

void medpro_osc_publish_log(MedProOscCtx *osc, const char *line, uint64_t now_ms)
{
    MedProOscMsg m;
    uint8_t pkt[256];
    size_t len;

    if (!osc || !line) {
        return;
    }
    memset(&m, 0, sizeof(m));
    snprintf(m.address, sizeof(m.address), "%.47s/log", osc->prefix);
    m.argc = 1;
    m.args[0].type = 's';
    snprintf(m.args[0].s, sizeof(m.args[0].s), "%.120s", line);

    len = medpro_osc_encode_msg(&m, pkt, sizeof(pkt));
    if (len > 0u) {
        osc_broadcast_pkt(osc, pkt, len, now_ms);
    }
}

/**
 * @brief Extracts integer/boolean argument value from an OSC argument.
 */
static int osc_arg_int(const MedProOscMsg *msg, int idx, int32_t *out)
{
    if (!msg || idx >= msg->argc || !out) {
        return 0;
    }
    if (msg->args[idx].type == 'i' || msg->args[idx].type == 'T' || msg->args[idx].type == 'F') {
        *out = msg->args[idx].i;
        return 1;
    }
    if (msg->args[idx].type == 'f') {
        *out = (int32_t)msg->args[idx].f;
        return 1;
    }
    return 0;
}

int medpro_osc_msg_to_cmd(const MedProOscCtx *osc, const MedProOscMsg *msg, MedProCmd *out_cmd)
{
    size_t plen;
    const char *sub;
    int32_t a0 = 0;
    int32_t a1 = 0;
    int32_t a2 = 0;
    int32_t a3 = 0;

    if (!osc || !msg || !out_cmd) {
        return 0;
    }
    plen = strlen(osc->prefix);
    if (plen > 0u && strncmp(msg->address, osc->prefix, plen) != 0) {
        return 0;
    }
    sub = msg->address + plen;
    if (strncmp(sub, "/cmd/", 5) != 0) {
        return 0;
    }
    sub += 5;

    memset(out_cmd, 0, sizeof(*out_cmd));
    out_cmd->version = MEDPRO_WIRE_VER;

    if (strcmp(sub, "ping") == 0) {
        out_cmd->op = MEDPRO_OP_PING;
        return 1;
    }
    if (strcmp(sub, "stream") == 0) {
        if (!osc_arg_int(msg, 0, &a0)) {
            return 0;
        }
        a1 = 6;
        (void)osc_arg_int(msg, 1, &a1);
        out_cmd->op = MEDPRO_OP_SET_STREAM;
        out_cmd->arg[0] = (uint8_t)(a0 ? 1 : 0);
        out_cmd->arg[1] = (uint8_t)((a1 < 1) ? 1 : ((a1 > 60) ? 60 : a1));
        return 1;
    }
    if (strcmp(sub, "flag") == 0) {
        if (!osc_arg_int(msg, 0, &a0) || !osc_arg_int(msg, 1, &a1)) {
            return 0;
        }
        out_cmd->op = MEDPRO_OP_SET_FLAG;
        out_cmd->arg[0] = (uint8_t)(a0 & 0x0F);
        out_cmd->arg[1] = (uint8_t)(a1 ? 1 : 0);
        return 1;
    }
    if (strcmp(sub, "scene") == 0) {
        if (!osc_arg_int(msg, 0, &a0)) {
            return 0;
        }
        (void)osc_arg_int(msg, 1, &a1);
        out_cmd->op = MEDPRO_OP_SET_SCENE;
        out_cmd->arg[0] = (uint8_t)(a0 & 0xFF);
        out_cmd->arg[1] = (uint8_t)(a1 & 0xFF);
        return 1;
    }
    if (strcmp(sub, "vpad") == 0) {
        if (!osc_arg_int(msg, 0, &a0)) {
            return 0;
        }
        a1 = 4;
        a2 = 0;
        (void)osc_arg_int(msg, 1, &a1);
        (void)osc_arg_int(msg, 2, &a2);
        out_cmd->op = MEDPRO_OP_VPAD;
        out_cmd->arg[0] = (uint8_t)(((uint32_t)a0 >> 8) & 0xFFu);
        out_cmd->arg[1] = (uint8_t)((uint32_t)a0 & 0xFFu);
        out_cmd->arg[2] = (uint8_t)((a1 < 0) ? 0 : ((a1 > 120) ? 120 : a1));
        out_cmd->arg[3] = (uint8_t)(a2 ? 1u : 0u);
        return 1;
    }
    if (strcmp(sub, "peek") == 0) {
        uint32_t addr;
        if (!osc_arg_int(msg, 0, &a0)) {
            return 0;
        }
        addr = (uint32_t)a0;
        out_cmd->op = MEDPRO_OP_PEEK_MEM;
        out_cmd->arg[0] = (uint8_t)((addr >> 24) & 0xFFu);
        out_cmd->arg[1] = (uint8_t)((addr >> 16) & 0xFFu);
        out_cmd->arg[2] = (uint8_t)((addr >> 8) & 0xFFu);
        out_cmd->arg[3] = (uint8_t)(addr & 0xFFu);
        return 1;
    }
    if (strcmp(sub, "poke") == 0) {
        uint16_t var_id;
        uint16_t val;
        if (!osc_arg_int(msg, 0, &a0) || !osc_arg_int(msg, 1, &a1)) {
            return 0;
        }
        var_id = (uint16_t)a0;
        val = (uint16_t)a1;
        out_cmd->op = MEDPRO_OP_POKE_U16;
        out_cmd->arg[0] = (uint8_t)((var_id >> 8) & 0xFFu);
        out_cmd->arg[1] = (uint8_t)(var_id & 0xFFu);
        out_cmd->arg[2] = (uint8_t)((val >> 8) & 0xFFu);
        out_cmd->arg[3] = (uint8_t)(val & 0xFFu);
        return 1;
    }
    if (strcmp(sub, "user") == 0) {
        if (!osc_arg_int(msg, 0, &a0)) {
            return 0;
        }
        (void)osc_arg_int(msg, 1, &a1);
        (void)osc_arg_int(msg, 2, &a2);
        (void)osc_arg_int(msg, 3, &a3);
        out_cmd->op = (uint8_t)((a0 >= (int32_t)MEDPRO_OP_USER_BASE) ? (a0 & 0xFF) : ((int32_t)MEDPRO_OP_USER_BASE + (a0 & 0x7F)));
        out_cmd->arg[0] = (uint8_t)(a1 & 0xFF);
        out_cmd->arg[1] = (uint8_t)(a2 & 0xFF);
        out_cmd->arg[2] = (uint8_t)(a3 & 0xFF);
        if (osc_arg_int(msg, 4, &a0)) {
            out_cmd->arg[3] = (uint8_t)(a0 & 0xFF);
        }
        return 1;
    }
    return 0;
}
