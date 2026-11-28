// SPDX-License-Identifier: MIT

/**
 * @file edlink_proto.c
 * @brief Native POSIX C11 USB link driver and `--mock` simulator for Mega EverDrive PRO/CORE.
 */

#include "edlink_proto.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#define ED_ACK_BLOCK_SIZE   1024u
#define ED_IO_TIMEOUT_MS    2500

/**
 * @brief Writes a 16-bit integer in big-endian order.
 */
static void wr_be16(uint8_t *p, uint16_t v)
{
    /* Match big-endian FPGA register & EDIO protocol word order. */
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Writes a 32-bit integer in big-endian order.
 */
static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Reads a 16-bit big-endian integer from an unaligned buffer.
 */
static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/**
 * @brief Reads a 32-bit big-endian integer from an unaligned buffer.
 */
static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/**
 * @brief Pushes raw bytes into the `--mock` device's USB host-bound RX ring buffer.
 */
static void mock_push_rx(EdMockState *m, const uint8_t *data, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        size_t next = (m->rx_head + 1u) % sizeof(m->rx_ring);
        /* Stop pushing cleanly when the ring is full to avoid overwriting unread telemetry headers. */
        if (next == m->rx_tail) {
            break;
        }
        m->rx_ring[m->rx_head] = data[i];
        m->rx_head = next;
    }
}

/**
 * @brief Enqueues a synthetic plain-text diagnostic line in the `--mock` USB RX stream.
 */
static void mock_push_log(EdMockState *m, const char *msg)
{
    if (!m || !msg) {
        return;
    }
    mock_push_rx(m, (const uint8_t *)msg, strlen(msg));
}

/**
 * @brief Generates one synthetic 68-byte `"SEGT"` telemetry frame matching mock console state.
 */
static void mock_emit_telem(EdMockState *m)
{
    MedProTelem t;
    uint8_t pkt[MEDPRO_TELEM_SIZE];
    uint8_t fps;
    size_t i;

    memset(&t, 0, sizeof(t));
    fps = (m->scene_id & 0x01u) ? 30u : 60u;

    t.version = MEDPRO_WIRE_VER;
    t.platform = m->platform;
    t.seq = m->seq++;
    t.flags = m->flags;
    t.fps = fps;
    t.scene_id = m->scene_id;
    t.frame_time_ms = (fps == 60u) ? 16u : 33u;
    t.master_sh2_pct = (m->platform == MEDPRO_PLAT_GENESIS) ? 0u : ((fps == 60u) ? 54u : 78u);
    t.slave_sh2_pct = (m->platform == MEDPRO_PLAT_GENESIS) ? 0u : 46u;
    t.m68k_pct = 18u;
    t.z80_pct = 24u;
    t.sim_us = 1620u;
    t.render_us = (fps == 60u) ? 7400u : 15800u;
    t.audio_us = 1450u;
    t.vblank_wait_us = (fps == 60u) ? 5100u : 1200u;
    t.phase_us[0] = 3100u;
    t.phase_us[1] = 2800u;
    t.phase_us[2] = 950u;
    t.phase_us[3] = 550u;
    t.bank_swaps_per_sec = (uint16_t)(m->scene_id * 2u);
    t.ram_free_256b = 64u;        /* 16 KiB nominal free RAM */
    t.stack_watermark_256b = 12u; /* 3 KiB peak stack depth */
    t.bank_slot6 = 5u;
    t.bank_slot7 = 7u;
    t.master_ccr = 0x01u;
    t.slave_ccr = 0x01u;
    t.m68k_heartbeat = (uint16_t)(m->tick_ctr & 0xFFFFu);
    t.pad1_raw = m->vpad_ttl[0] ? m->vpad_mask[0] : 0u;
    t.pad2_raw = m->vpad_ttl[1] ? m->vpad_mask[1] : 0u;
    t.fault_vec = 0u;
    t.timeout_count = 0u;
    t.fault_pc = 0u;
    for (i = 0u; i < 6u; ++i) {
        t.user[i] = m->user[i];
    }

    m->mbx_word = medpro_mbx_encode(fps, m->scene_id, 0u);
    medpro_pack_telem(&t, pkt);
    mock_push_rx(m, pkt, sizeof(pkt));

    /* Emit a periodic plain-text log line every 10th packet to exercise dual binary+text parsing. */
    if ((m->seq % 10u) == 0u) {
        char line[96];
        snprintf(line, sizeof(line), "[MOCK] seq=%u scene=%u.%u fps=%u\n",
                 (unsigned)m->seq, (unsigned)m->scene_id, (unsigned)m->sub_id, (unsigned)fps);
        mock_push_log(m, line);
    }
}

/**
 * @brief Applies an inbound `"SEGC"` remote command inside the `--mock` console target.
 */
static void mock_apply_cmd(EdMockState *m, const MedProCmd *cmd)
{
    switch (cmd->op) {
    case MEDPRO_OP_PING:
        mock_emit_telem(m);
        break;
    case MEDPRO_OP_SET_STREAM:
        m->stream_on = cmd->arg[0] ? 1u : 0u;
        m->stream_div = (cmd->arg[1] < 1u) ? 1u : (cmd->arg[1] > 60u ? 60u : cmd->arg[1]);
        if (m->stream_on) {
            mock_emit_telem(m);
        }
        break;
    case MEDPRO_OP_SET_FLAG:
        if (cmd->arg[0] < 16u) {
            uint16_t bit = (uint16_t)(1u << cmd->arg[0]);
            if (cmd->arg[1]) {
                m->flags |= bit;
            } else {
                m->flags &= (uint16_t)~bit;
            }
            mock_emit_telem(m);
        }
        break;
    case MEDPRO_OP_SET_SCENE:
        m->scene_id = cmd->arg[0];
        m->sub_id = cmd->arg[1];
        mock_emit_telem(m);
        break;
    case MEDPRO_OP_VPAD: {
        uint8_t port = (cmd->arg[3] != 0u) ? 1u : 0u;
        m->vpad_mask[port] = (uint16_t)(((uint16_t)cmd->arg[0] << 8) | cmd->arg[1]);
        m->vpad_ttl[port] = (cmd->arg[2] > 120u) ? 120u : cmd->arg[2];
        break;
    }
    case MEDPRO_OP_PEEK_MEM: {
        MedProMem mem;
        uint8_t pkt[MEDPRO_MEM_SIZE];
        size_t i;
        mem.version = MEDPRO_WIRE_VER;
        mem.len = MEDPRO_MEM_MAX_DATA;
        mem.seq = m->seq;
        mem.addr = ((uint32_t)cmd->arg[0] << 24) | ((uint32_t)cmd->arg[1] << 16) |
                   ((uint32_t)cmd->arg[2] << 8) | (uint32_t)cmd->arg[3];
        for (i = 0u; i < MEDPRO_MEM_MAX_DATA; ++i) {
            mem.data[i] = (uint8_t)((mem.addr + i) & 0xFFu);
        }
        medpro_pack_mem(&mem, pkt);
        mock_push_rx(m, pkt, sizeof(pkt));
        break;
    }
    case MEDPRO_OP_POKE_U16: {
        uint16_t var_id = (uint16_t)(((uint16_t)cmd->arg[0] << 8) | cmd->arg[1]);
        uint16_t val = (uint16_t)(((uint16_t)cmd->arg[2] << 8) | cmd->arg[3]);
        if (var_id < 6u) {
            m->user[var_id] = val;
        }
        mock_emit_telem(m);
        break;
    }
    default:
        /* Forward custom user opcodes >= 0x80 into user[5] and a diagnostic log line. */
        if (cmd->op >= MEDPRO_OP_USER_BASE) {
            char line[96];
            m->user[5] = (uint16_t)(((uint16_t)cmd->op << 8) | cmd->arg[0]);
            snprintf(line, sizeof(line), "[MOCK] user op=0x%02X args=%02X,%02X,%02X,%02X\n",
                     (unsigned)cmd->op, (unsigned)cmd->arg[0], (unsigned)cmd->arg[1],
                     (unsigned)cmd->arg[2], (unsigned)cmd->arg[3]);
            mock_push_log(m, line);
            mock_emit_telem(m);
        }
        break;
    }
}

/**
 * @brief Writes exact buffer to transport FD, splitting exact 512-byte chunks into 256+256.
 *
 * Preconditions: ed != NULL.
 * @return 0 on success, -1 on write error or timeout.
 */
static int tx_raw(EdLink *ed, const uint8_t *buf, size_t len)
{
    size_t off = 0u;
    if (ed->wr_fd < 0) {
        snprintf(ed->last_err, sizeof(ed->last_err), "write fd closed");
        return -1;
    }
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 4096u) {
            chunk = 4096u;
        }
        /* Split exact 512-byte bulk writes to avoid FTDI/STM32 CDC ZLP stall documented in Link.cs. */
        if (chunk == 512u) {
            chunk = 256u;
        }
        ssize_t n = write(ed->wr_fd, buf + off, chunk);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd;
                pfd.fd = ed->wr_fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                if (poll(&pfd, 1, ED_IO_TIMEOUT_MS) <= 0) {
                    snprintf(ed->last_err, sizeof(ed->last_err), "usb write timeout");
                    return -1;
                }
                continue;
            }
            snprintf(ed->last_err, sizeof(ed->last_err), "usb write error: %s", strerror(errno));
            return -1;
        }
        if (n == 0) {
            snprintf(ed->last_err, sizeof(ed->last_err), "usb write returned 0");
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

/**
 * @brief Reads exact byte count from transport FD within timeout_ms.
 */
static int rx_raw_exact(EdLink *ed, uint8_t *buf, size_t len, int timeout_ms)
{
    size_t off = 0u;
    if (ed->rd_fd < 0) {
        snprintf(ed->last_err, sizeof(ed->last_err), "read fd closed");
        return -1;
    }
    while (off < len) {
        struct pollfd pfd;
        pfd.fd = ed->rd_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, timeout_ms);
        if (rc <= 0) {
            snprintf(ed->last_err, sizeof(ed->last_err), "usb read timeout (%zu/%zu)", off, len);
            return -1;
        }
        ssize_t n = read(ed->rd_fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            snprintf(ed->last_err, sizeof(ed->last_err), "usb read error: %s", strerror(errno));
            return -1;
        }
        if (n == 0) {
            snprintf(ed->last_err, sizeof(ed->last_err), "usb device disconnected");
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

/**
 * @brief Drains any leftover unread bytes from the serial/FD receive buffer before probing.
 */
static void flush_rx(EdLink *ed)
{
    uint8_t tmp[256];
    if (ed->rd_fd < 0) {
        return;
    }
    for (;;) {
        struct pollfd pfd;
        pfd.fd = ed->rd_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 15) <= 0) {
            break;
        }
        ssize_t n = read(ed->rd_fd, tmp, sizeof(tmp));
        if (n <= 0) {
            break;
        }
    }
}

/**
 * @brief Sends the 4-byte EDIO command preamble (`+`, `^0xFF`, `cmd`, `cmd^0xFF`).
 */
static int tx_cmd(EdLink *ed, uint8_t cmd)
{
    uint8_t pkt[4];
    pkt[0] = (uint8_t)'+';
    pkt[1] = (uint8_t)('+' ^ 0xFFu);
    pkt[2] = cmd;
    pkt[3] = (uint8_t)(cmd ^ 0xFFu);
    return tx_raw(ed, pkt, sizeof(pkt));
}

/**
 * @brief Sends a single byte over the USB link.
 */
static int tx_u8(EdLink *ed, uint8_t v)
{
    return tx_raw(ed, &v, 1u);
}

/**
 * @brief Sends a 32-bit big-endian integer over the USB link.
 */
static int tx_u32(EdLink *ed, uint32_t v)
{
    uint8_t b[4];
    wr_be32(b, v);
    return tx_raw(ed, b, sizeof(b));
}

/**
 * @brief Sends a length-prefixed string (be16 byte length + ASCII bytes without NUL).
 */
static int tx_string(EdLink *ed, const char *s)
{
    uint8_t hdr[2];
    size_t len = strlen(s);
    if (len > 0xFFFFu) {
        return -1;
    }
    wr_be16(hdr, (uint16_t)len);
    if (tx_raw(ed, hdr, 2u) != 0) {
        return -1;
    }
    return tx_raw(ed, (const uint8_t *)s, len);
}

/**
 * @brief Streams bulk data in 1024-byte blocks after waiting for each 1-byte MCU zero ACK.
 */
static int tx_data_ack(EdLink *ed, const uint8_t *buf, size_t len,
                       EdProgressFn cb, void *ctx, const char *stage)
{
    size_t off = 0u;
    while (off < len) {
        uint8_t ack = 0xFFu;
        size_t block = len - off;
        if (rx_raw_exact(ed, &ack, 1u, ED_IO_TIMEOUT_MS) != 0) {
            return -1;
        }
        if (ack != 0u) {
            snprintf(ed->last_err, sizeof(ed->last_err), "tx ack error: 0x%02X", ack);
            return -1;
        }
        if (block > ED_ACK_BLOCK_SIZE) {
            block = ED_ACK_BLOCK_SIZE;
        }
        if (tx_raw(ed, buf + off, block) != 0) {
            return -1;
        }
        off += block;
        if (cb && ((off % (64u * 1024u)) == 0u || off == len)) {
            cb((uint32_t)off, (uint32_t)len, stage, ctx);
        }
    }
    return 0;
}

/**
 * @brief Issues `CMD_STATUS` and validates cartridge completion status byte (`0x00` = OK).
 */
static int check_status(EdLink *ed, int timeout_ms)
{
    uint8_t resp[4];
    if (tx_cmd(ed, ED_CMD_STATUS) != 0) {
        return -1;
    }
    /* Protocol gen 3 returns 4 bytes natively; gen 1/2 returns legacy 2-byte pair starting with 0xA5. */
    if (ed->protocol_gen == 3u) {
        if (rx_raw_exact(ed, resp, 4u, timeout_ms) != 0) {
            return -1;
        }
    } else {
        uint8_t pair[2];
        if (rx_raw_exact(ed, pair, 2u, timeout_ms) != 0) {
            return -1;
        }
        if (pair[0] != ED_STATUS_KEY_OLD) {
            snprintf(ed->last_err, sizeof(ed->last_err), "invalid legacy status key: 0x%02X", pair[0]);
            return -1;
        }
        resp[0] = ED_STATUS_KEY;
        resp[1] = ed->protocol_id;
        resp[2] = ed->device_id;
        resp[3] = pair[1];
    }

    if (resp[0] != ED_STATUS_KEY || resp[1] != ed->protocol_id) {
        snprintf(ed->last_err, sizeof(ed->last_err), "unexpected status (%02X %02X %02X %02X)",
                 resp[0], resp[1], resp[2], resp[3]);
        return -1;
    }
    if (resp[3] != 0u) {
        snprintf(ed->last_err, sizeof(ed->last_err), "device error status: 0x%02X", resp[3]);
        return -1;
    }
    return 0;
}

/**
 * @brief Executes the Link.cs `OpenConnection()` sync sequence (66 zeros + `CMD_STATUS2` + `CMD_STATUS`).
 */
static int probe_handshake(EdLink *ed)
{
    uint8_t zeros[66];
    uint8_t id[4];

    memset(zeros, 0, sizeof(zeros));
    if (tx_raw(ed, zeros, sizeof(zeros)) != 0) {
        return -1;
    }
    flush_rx(ed);

    if (tx_cmd(ed, ED_CMD_STATUS2) != 0 || tx_cmd(ed, ED_CMD_STATUS) != 0) {
        return -1;
    }
    if (rx_raw_exact(ed, id, 2u, 400) != 0) {
        return -1;
    }

    if (id[0] == ED_STATUS_KEY) {
        if (rx_raw_exact(ed, id + 2u, 2u, 400) != 0) {
            return -1;
        }
        /* Mega EverDrive firmware echoes 2 trailing legacy CMD_STATUS bytes when proto_id == 0x05. */
        if (id[1] == ED_PROTOCOL_MEGA) {
            uint8_t old_stat[2];
            if (rx_raw_exact(ed, old_stat, 2u, 400) != 0) {
                return -1;
            }
            ed->protocol_gen = 2u;
        } else {
            ed->protocol_gen = 3u;
        }
        ed->protocol_id = id[1];
        ed->device_id = id[2];
    } else if (id[0] == ED_STATUS_KEY_OLD) {
        ed->protocol_gen = 1u;
        ed->protocol_id = ED_PROTOCOL_MEGA;
        ed->device_id = ED_DEV_MEGA_PRO;
    } else {
        snprintf(ed->last_err, sizeof(ed->last_err), "unexpected status key: 0x%02X", id[0]);
        return -1;
    }

    if (ed->protocol_id != ED_PROTOCOL_MEGA) {
        snprintf(ed->last_err, sizeof(ed->last_err), "not a Mega EverDrive (protocol 0x%02X)", ed->protocol_id);
        return -1;
    }

    return check_status(ed, 400);
}

/**
 * @brief Maps numeric baud rate (115200..921600) to POSIX termios speed constant.
 */
static speed_t map_baud_speed(uint32_t baud)
{
#ifdef B921600
    if (baud == 921600u || baud == 0u) {
        return B921600;
    }
#endif
#ifdef B460800
    if (baud == 460800u) {
        return B460800;
    }
#endif
#ifdef B230400
    if (baud == 230400u) {
        return B230400;
    }
#endif
    return B115200;
}

/**
 * @brief Configures an open TTY file descriptor for raw 8N1 USB CDC binary transfers.
 */
static int configure_tty(int fd, uint32_t baud_rate)
{
    struct termios tio;
    speed_t spd = map_baud_speed(baud_rate);
    if (tcgetattr(fd, &tio) != 0) {
        return -1;
    }
    tio.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    tio.c_oflag &= (tcflag_t)~OPOST;
    tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= (tcflag_t)~(CSIZE | PARENB | CSTOPB);
    tio.c_cflag |= (CS8 | CREAD | CLOCAL);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 2;
    (void)cfsetispeed(&tio, spd);
    (void)cfsetospeed(&tio, spd);
    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        return -1;
    }
    (void)tcflush(fd, TCIOFLUSH);
    return 0;
}

/**
 * @brief Attempts to open and probe a candidate serial device node.
 */
static int try_open_serial_port(EdLink *ed, const char *path)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        snprintf(ed->last_err, sizeof(ed->last_err), "open %s: %s", path, strerror(errno));
        return -1;
    }
    if (configure_tty(fd, ed->baud_rate) != 0) {
        snprintf(ed->last_err, sizeof(ed->last_err), "termios %s: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    ed->kind = ED_TRANSPORT_SERIAL;
    ed->rd_fd = fd;
    ed->wr_fd = fd;
    snprintf(ed->port_path, sizeof(ed->port_path), "%s", path);
    if (probe_handshake(ed) != 0) {
        close(fd);
        ed->rd_fd = -1;
        ed->wr_fd = -1;
        ed->kind = ED_TRANSPORT_NONE;
        ed->port_path[0] = '\0';
        return -1;
    }
    ed->connected = 1;
    ed->in_menu_or_reset = 0;
    ed->rst_state = ED_HOST_RST_OFF;
    return 0;
}

void ed_init_ctx(EdLink *ed)
{
    if (!ed) {
        return;
    }
    memset(ed, 0, sizeof(*ed));
    ed->rd_fd = -1;
    ed->wr_fd = -1;
    ed->baud_rate = 921600u;
}

int ed_connect_serial(EdLink *ed, const char *port_path)
{
    static const char *const k_prefixes[] = { "ttyACM", "ttyUSB", "cu.usbmodem" };
    DIR *d;
    struct dirent *de;

    if (!ed) {
        return -1;
    }
    ed_close(ed);

    if (port_path && port_path[0] != '\0') {
        return try_open_serial_port(ed, port_path);
    }

    d = opendir("/dev");
    if (!d) {
        snprintf(ed->last_err, sizeof(ed->last_err), "cannot scan /dev: %s", strerror(errno));
        return -1;
    }
    while ((de = readdir(d)) != NULL) {
        size_t pi;
        for (pi = 0u; pi < sizeof(k_prefixes) / sizeof(k_prefixes[0]); ++pi) {
            size_t plen = strlen(k_prefixes[pi]);
            if (strncmp(de->d_name, k_prefixes[pi], plen) == 0 && strlen(de->d_name) < 120u) {
                char candidate[128];
                snprintf(candidate, sizeof(candidate), "/dev/%.120s", de->d_name);
                if (try_open_serial_port(ed, candidate) == 0) {
                    closedir(d);
                    return 0;
                }
            }
        }
    }
    closedir(d);
    if (ed->last_err[0] == '\0') {
        snprintf(ed->last_err, sizeof(ed->last_err), "no Mega EverDrive PRO/CORE found on /dev");
    }
    return -1;
}

int ed_connect_fdpair(EdLink *ed, int rd_fd, int wr_fd, int do_probe)
{
    if (!ed || rd_fd < 0 || wr_fd < 0) {
        return -1;
    }
    ed_close(ed);
    ed->kind = ED_TRANSPORT_FDPAIR;
    ed->rd_fd = rd_fd;
    ed->wr_fd = wr_fd;
    snprintf(ed->port_path, sizeof(ed->port_path), "fdpair");
    if (do_probe) {
        if (probe_handshake(ed) != 0) {
            ed->rd_fd = -1;
            ed->wr_fd = -1;
            ed->kind = ED_TRANSPORT_NONE;
            return -1;
        }
    } else {
        ed->protocol_gen = 2u;
        ed->protocol_id = ED_PROTOCOL_MEGA;
        ed->device_id = ED_DEV_MEGA_PRO;
    }
    ed->connected = 1;
    return 0;
}

int ed_connect_mock(EdLink *ed)
{
    if (!ed) {
        return -1;
    }
    ed_close(ed);
    ed->kind = ED_TRANSPORT_MOCK;
    ed->connected = 1;
    ed->protocol_gen = 2u;
    ed->protocol_id = ED_PROTOCOL_MEGA;
    ed->device_id = ED_DEV_MEGA_PRO;
    ed->in_menu_or_reset = 0;
    snprintf(ed->port_path, sizeof(ed->port_path), "mock://mega-everdrive-pro");

    memset(&ed->mock, 0, sizeof(ed->mock));
    ed->mock.active = 1;
    ed->mock.platform = MEDPRO_PLAT_TOWER;
    ed->mock.stream_on = 1u;
    ed->mock.stream_div = 6u;
    ed->mock.flags = (uint16_t)MEDPRO_FLAG_DEBUG_HUD;
    ed->mock.scene_id = 1u;
    ed->mock.boot_ctr = 42u;
    ed->mock.game_ctr = 19u;
    ed->mock.mbx_word = medpro_mbx_encode(30u, 1u, 0u);
    mock_push_log(&ed->mock, "[MOCK] Mega EverDrive PRO USB bridge initialized\n");
    mock_emit_telem(&ed->mock);
    return 0;
}

void ed_close(EdLink *ed)
{
    if (!ed) {
        return;
    }
    if (ed->kind == ED_TRANSPORT_SERIAL && ed->rd_fd >= 0) {
        close(ed->rd_fd);
    } else if (ed->kind == ED_TRANSPORT_FDPAIR) {
        if (ed->rd_fd >= 0) {
            close(ed->rd_fd);
        }
        if (ed->wr_fd >= 0 && ed->wr_fd != ed->rd_fd) {
            close(ed->wr_fd);
        }
    }
    ed->rd_fd = -1;
    ed->wr_fd = -1;
    ed->connected = 0;
    ed->kind = ED_TRANSPORT_NONE;
}

int ed_get_sys_info(EdLink *ed, EdSysInfo *out)
{
    uint8_t buf[64];
    if (!ed || !ed->connected || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (ed->kind == ED_TRANSPORT_MOCK) {
        out->serial_g = 0x5E6A2026u;
        out->serial_l = 0x00000018u;
        out->boot_ctr = ed->mock.boot_ctr;
        out->game_ctr = ed->mock.game_ctr;
        out->sw_ver = 0x0414u;
        out->hw_ver = 0x0100u;
        out->boot_ver = 0x0102u;
        out->device_id = ED_DEV_MEGA_PRO;
        out->flash_size = 8u * 1024u * 1024u;
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_SYS_INF) != 0 || rx_raw_exact(ed, buf, sizeof(buf), ED_IO_TIMEOUT_MS) != 0) {
        return -1;
    }
    /* Match krikzz/edlink DEV_MEGA/DeviceIO.cs SysInfo fields starting at offset 20. */
    out->serial_g = rd_be32(buf + 20u);
    out->serial_l = rd_be32(buf + 24u);
    out->boot_ctr = rd_be32(buf + 28u);
    out->game_ctr = rd_be32(buf + 32u);
    out->sw_ver = rd_be16(buf + 44u);
    out->hw_ver = rd_be16(buf + 46u);
    out->boot_ver = rd_be16(buf + 48u);
    out->device_id = buf[50u];
    out->flash_size = (buf[58u] < 31u) ? (1u << buf[58u]) : 0u;
    return 0;
}

int ed_get_vdc(EdLink *ed, EdVdcInfo *out)
{
    uint8_t buf[8];
    if (!ed || !ed->connected || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (ed->kind == ED_TRANSPORT_MOCK) {
        out->v50_mv = 4980u;
        out->v25_mv = 2505u;
        out->v12_mv = 1204u;
        out->bat_mv = 3020u;
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_GET_VDC) != 0 || rx_raw_exact(ed, buf, sizeof(buf), ED_IO_TIMEOUT_MS) != 0) {
        return -1;
    }
    out->v50_mv = rd_be16(buf + 0u);
    out->v25_mv = rd_be16(buf + 2u);
    out->v12_mv = rd_be16(buf + 4u);
    out->bat_mv = rd_be16(buf + 6u);
    return 0;
}

int ed_host_reset(EdLink *ed, uint8_t mode)
{
    if (!ed || !ed->connected) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        ed->mock.rst_state = mode;
        if (mode != ED_HOST_RST_OFF) {
            ed->in_menu_or_reset = 1;
            ed->mock.in_menu = 1u;
            ed->mock.boot_ctr++;
        } else {
            ed->in_menu_or_reset = ed->mock.in_menu ? 1 : 0;
        }
        ed->rst_state = mode;
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_HOST_RST) != 0 || tx_u8(ed, mode) != 0) {
        return -1;
    }
    if (ed->rst_state == ED_HOST_RST_OFF && mode != ED_HOST_RST_OFF) {
        usleep(50000);
    }
    ed->rst_state = mode;
    if (mode != ED_HOST_RST_OFF) {
        ed->in_menu_or_reset = 1;
    }
    return 0;
}

/**
 * @brief Blocks live PSRAM accesses (`< 0x01000000`) while console runs from ROM.
 *
 * Preconditions: ed != NULL.
 * @return 0 if access is safe, -1 if rejected.
 */
static int check_mem_safety(EdLink *ed, uint32_t addr)
{
    /* In Mega EverDrive FPGA var.sv, USB dma_req preempts CPU ROM cycles; restrict to reset/menu. */
    if (addr < ED_ADDR_SRAM && !ed->in_menu_or_reset) {
        snprintf(ed->last_err, sizeof(ed->last_err),
                 "blocked PSRAM access at 0x%08X while game is running (reset/menu required)", addr);
        return -1;
    }
    return 0;
}

int ed_mem_rd(EdLink *ed, uint32_t addr, uint8_t *buf, size_t len)
{
    if (!ed || !ed->connected) {
        return -1;
    }
    if (len == 0u) {
        return 0;
    }
    if (!buf || check_mem_safety(ed, addr) != 0) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        if (addr == ED_ADDR_MBX && len == 2u) {
            wr_be16(buf, ed->mock.mbx_word);
            return 0;
        }
        if (addr >= ED_ADDR_SRAM && addr + len <= ED_ADDR_SRAM + sizeof(ed->mock.sram)) {
            memcpy(buf, ed->mock.sram + (addr - ED_ADDR_SRAM), len);
            return 0;
        }
        memset(buf, 0, len);
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_MEM_RD) != 0 ||
        tx_u32(ed, addr) != 0 ||
        tx_u32(ed, (uint32_t)len) != 0 ||
        tx_u8(ed, 0u) != 0) {
        return -1;
    }
    return rx_raw_exact(ed, buf, len, ED_IO_TIMEOUT_MS);
}

int ed_mem_wr(EdLink *ed, uint32_t addr, const uint8_t *buf, size_t len)
{
    if (!ed || !ed->connected) {
        return -1;
    }
    if (len == 0u) {
        return 0;
    }
    if (!buf || check_mem_safety(ed, addr) != 0) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        if (addr == ED_ADDR_MBX && len == 2u) {
            ed->mock.mbx_word = rd_be16(buf);
            return 0;
        }
        if (addr >= ED_ADDR_SRAM && addr + len <= ED_ADDR_SRAM + sizeof(ed->mock.sram)) {
            memcpy(ed->mock.sram + (addr - ED_ADDR_SRAM), buf, len);
            return 0;
        }
        if (addr == ED_ADDR_FIFO) {
            /* Intercept "*t"/"*i"/"*s" menu commands and live 12-byte "SEGC" command frames. */
            if (len >= 2u && buf[0] == (uint8_t)'*') {
                if (buf[1] == (uint8_t)'t') {
                    uint8_t k = (uint8_t)'k';
                    mock_push_rx(&ed->mock, &k, 1u);
                } else if (buf[1] == (uint8_t)'i') {
                    uint8_t ok = 0u;
                    mock_push_rx(&ed->mock, &ok, 1u);
                } else if (buf[1] == (uint8_t)'s') {
                    ed->mock.in_menu = 0u;
                    ed->in_menu_or_reset = 0;
                    ed->mock.game_ctr++;
                    mock_emit_telem(&ed->mock);
                }
            } else if (len == MEDPRO_CMD_SIZE) {
                MedProCmd cmd;
                if (medpro_unpack_cmd(buf, &cmd)) {
                    mock_apply_cmd(&ed->mock, &cmd);
                }
            }
        }
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_MEM_WR) != 0 ||
        tx_u32(ed, addr) != 0 ||
        tx_u32(ed, (uint32_t)len) != 0 ||
        tx_u8(ed, 0u) != 0) {
        return -1;
    }
    return tx_raw(ed, buf, len);
}

int ed_mbx_read(EdLink *ed, uint16_t *out_word)
{
    uint8_t b[2];
    if (!out_word) {
        return -1;
    }
    if (ed_mem_rd(ed, ED_ADDR_MBX, b, sizeof(b)) != 0) {
        return -1;
    }
    *out_word = rd_be16(b);
    return 0;
}

int ed_mbx_write(EdLink *ed, uint16_t word)
{
    uint8_t b[2];
    wr_be16(b, word);
    return ed_mem_wr(ed, ED_ADDR_MBX, b, sizeof(b));
}

int ed_fifo_wr(EdLink *ed, const uint8_t *data, size_t len)
{
    return ed_mem_wr(ed, ED_ADDR_FIFO, data, len);
}

int ed_send_cmd(EdLink *ed, const MedProCmd *cmd)
{
    uint8_t pkt[MEDPRO_CMD_SIZE];
    if (!cmd) {
        return -1;
    }
    if (medpro_pack_cmd(cmd, pkt) != MEDPRO_CMD_SIZE) {
        return -1;
    }
    return ed_fifo_wr(ed, pkt, sizeof(pkt));
}

int ed_usb_rx_nonblock(EdLink *ed, uint8_t *out_buf, size_t max_len)
{
    if (!ed || !ed->connected || !out_buf || max_len == 0u) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        size_t n = 0u;
        while (n < max_len && ed->mock.rx_tail != ed->mock.rx_head) {
            out_buf[n++] = ed->mock.rx_ring[ed->mock.rx_tail];
            ed->mock.rx_tail = (ed->mock.rx_tail + 1u) % sizeof(ed->mock.rx_ring);
        }
        return (int)n;
    }
    if (ed->rd_fd < 0) {
        return -1;
    }
    {
        struct pollfd pfd;
        pfd.fd = ed->rd_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, 0);
        if (rc <= 0) {
            return 0;
        }
        ssize_t n = read(ed->rd_fd, out_buf, max_len);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return 0;
            }
            snprintf(ed->last_err, sizeof(ed->last_err), "usb rx error: %s", strerror(errno));
            return -1;
        }
        if (n == 0) {
            snprintf(ed->last_err, sizeof(ed->last_err), "usb device disconnected");
            return -1;
        }
        return (int)n;
    }
}

void ed_mock_tick(EdLink *ed, uint32_t elapsed_ms)
{
    size_t p;
    if (!ed || ed->kind != ED_TRANSPORT_MOCK || !ed->connected || ed->mock.in_menu) {
        return;
    }
    (void)elapsed_ms;
    ed->mock.tick_ctr++;
    for (p = 0u; p < 2u; ++p) {
        if (ed->mock.vpad_ttl[p] > 0u) {
            ed->mock.vpad_ttl[p]--;
        }
    }
    if (ed->mock.stream_on && (ed->mock.tick_ctr % (ed->mock.stream_div ? ed->mock.stream_div : 1u)) == 0u) {
        mock_emit_telem(&ed->mock);
    }
}

int ed_sd_file_open(EdLink *ed, const char *path, uint8_t mode)
{
    if (!ed || !ed->connected || !path) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        snprintf(ed->mock.last_rom_name, sizeof(ed->mock.last_rom_name), "%s", path);
        return 0;
    }
    /* Match Link.MakePath(FS_MAKEPATH) semantics before issuing CMD_F_FOPN. */
    if (mode & ED_FA_MAKEPATH) {
        const char *slash = strchr(path, '/');
        while (slash != NULL) {
            size_t dir_len = (size_t)(slash - path);
            if (dir_len > 0u && dir_len < 256u) {
                char dir[256];
                memcpy(dir, path, dir_len);
                dir[dir_len] = '\0';
                if (tx_cmd(ed, ED_CMD_F_DIR_MK) == 0 && tx_string(ed, dir) == 0) {
                    (void)check_status(ed, ED_IO_TIMEOUT_MS);
                }
            }
            slash = strchr(slash + 1, '/');
        }
    }
    if (tx_cmd(ed, ED_CMD_F_FOPN) != 0 ||
        tx_u8(ed, (uint8_t)(mode & (uint8_t)~ED_FA_MAKEPATH)) != 0 ||
        tx_string(ed, path) != 0) {
        return -1;
    }
    return check_status(ed, ED_IO_TIMEOUT_MS);
}

int ed_sd_file_available(EdLink *ed, uint64_t *out_bytes)
{
    uint8_t b[8];
    if (!ed || !ed->connected || !out_bytes) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        *out_bytes = ed->mock.last_rom_size;
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_F_AVB) != 0 || rx_raw_exact(ed, b, sizeof(b), ED_IO_TIMEOUT_MS) != 0) {
        return -1;
    }
    *out_bytes = ((uint64_t)rd_be32(b) << 32) | (uint64_t)rd_be32(b + 4u);
    return 0;
}

int ed_sd_file_read(EdLink *ed, uint8_t *buf, size_t len, EdProgressFn cb, void *ctx)
{
    size_t off = 0u;
    if (!ed || !ed->connected || (!buf && len > 0u)) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        size_t cp = (len < sizeof(ed->mock.last_rom_head)) ? len : sizeof(ed->mock.last_rom_head);
        memset(buf, 0, len);
        memcpy(buf, ed->mock.last_rom_head, cp);
        if (cb) {
            cb((uint32_t)len, (uint32_t)len, "sd-read", ctx);
        }
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_F_FRD) != 0 || tx_u32(ed, (uint32_t)len) != 0) {
        return -1;
    }
    while (off < len) {
        uint8_t resp = 0xFFu;
        size_t block = len - off;
        if (block > 4096u) {
            block = 4096u;
        }
        if (rx_raw_exact(ed, &resp, 1u, ED_IO_TIMEOUT_MS) != 0) {
            return -1;
        }
        if (resp != 0u) {
            snprintf(ed->last_err, sizeof(ed->last_err), "sd read error: 0x%02X", resp);
            return -1;
        }
        if (rx_raw_exact(ed, buf + off, block, ED_IO_TIMEOUT_MS) != 0) {
            return -1;
        }
        off += block;
        if (cb && ((off % (64u * 1024u)) == 0u || off == len)) {
            cb((uint32_t)off, (uint32_t)len, "sd-read", ctx);
        }
    }
    return 0;
}

int ed_sd_file_write(EdLink *ed, const uint8_t *buf, size_t len, EdProgressFn cb, void *ctx)
{
    if (!ed || !ed->connected || (!buf && len > 0u)) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        size_t cp = (len < sizeof(ed->mock.last_rom_head)) ? len : sizeof(ed->mock.last_rom_head);
        memcpy(ed->mock.last_rom_head, buf, cp);
        ed->mock.last_rom_size = (uint32_t)len;
        if (cb) {
            cb((uint32_t)len, (uint32_t)len, "sd-write", ctx);
        }
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_F_FWR) != 0 || tx_u32(ed, (uint32_t)len) != 0) {
        return -1;
    }
    if (tx_data_ack(ed, buf, len, cb, ctx, "sd-write") != 0) {
        return -1;
    }
    return check_status(ed, 6000);
}

int ed_sd_file_close(EdLink *ed)
{
    if (!ed || !ed->connected) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        return 0;
    }
    if (tx_cmd(ed, ED_CMD_F_FCLOSE) != 0) {
        return -1;
    }
    return check_status(ed, ED_IO_TIMEOUT_MS);
}

int ed_sd_upload(EdLink *ed, const char *sd_path, const uint8_t *data, size_t len,
                 EdProgressFn cb, void *ctx)
{
    if (ed_sd_file_open(ed, sd_path, (uint8_t)(ED_FA_WRITE | ED_FA_CREATE_ALWAYS | ED_FA_MAKEPATH)) != 0) {
        return -1;
    }
    if (ed_sd_file_write(ed, data, len, cb, ctx) != 0) {
        (void)ed_sd_file_close(ed);
        return -1;
    }
    return ed_sd_file_close(ed);
}

int ed_sd_download(EdLink *ed, const char *sd_path, uint8_t **out_buf, size_t *out_len,
                   EdProgressFn cb, void *ctx)
{
    uint64_t avail = 0u;
    uint8_t *buf;

    if (!out_buf || !out_len) {
        return -1;
    }
    *out_buf = NULL;
    *out_len = 0u;

    if (ed_sd_file_open(ed, sd_path, ED_FA_READ) != 0) {
        return -1;
    }
    if (ed_sd_file_available(ed, &avail) != 0 || avail > (32u * 1024u * 1024u)) {
        (void)ed_sd_file_close(ed);
        return -1;
    }
    buf = (uint8_t *)malloc((size_t)(avail ? avail : 1u));
    if (!buf) {
        (void)ed_sd_file_close(ed);
        return -1;
    }
    if (avail > 0u && ed_sd_file_read(ed, buf, (size_t)avail, cb, ctx) != 0) {
        free(buf);
        (void)ed_sd_file_close(ed);
        return -1;
    }
    if (ed_sd_file_close(ed) != 0) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_len = (size_t)avail;
    return 0;
}

int ed_reboot_to_menu(EdLink *ed, int hard_rst)
{
    uint8_t cfg_zero[256];
    uint8_t resp = 0u;
    int tout_ms = hard_rst ? 6000 : 2500;
    uint8_t mode = hard_rst ? ED_HOST_RST_HARD : ED_HOST_RST_SOFT;

    if (!ed || !ed->connected) {
        return -1;
    }
    if (ed->kind == ED_TRANSPORT_MOCK) {
        ed->mock.in_menu = 1u;
        ed->in_menu_or_reset = 1;
        return 0;
    }

    if (ed_host_reset(ed, mode) != 0) {
        return -1;
    }
    usleep(10000);
    /* Clear system configuration block (0x01800000) so FPGA exits game mapper back into menu OS. */
    memset(cfg_zero, 0, sizeof(cfg_zero));
    if (ed_mem_wr(ed, ED_ADDR_CFG, cfg_zero, sizeof(cfg_zero)) != 0) {
        return -1;
    }
    if (ed_host_reset(ed, ED_HOST_RST_OFF) != 0) {
        return -1;
    }
    if (rx_raw_exact(ed, &resp, 1u, tout_ms) != 0) {
        snprintf(ed->last_err, sizeof(ed->last_err), "reset to menu timeout (power cycle if 32X stayed wedged)");
        return -1;
    }
    if (resp != (uint8_t)'r') {
        snprintf(ed->last_err, sizeof(ed->last_err), "unexpected menu reset status byte: 0x%02X", resp);
        return -1;
    }
    ed->in_menu_or_reset = 1;
    return 0;
}

/**
 * @brief Executes EverDrive OS menu install (`*i` + path) and start (`*s`) sequence.
 */
static int menu_install_and_start(EdLink *ed, const char *sd_path)
{
    uint8_t resp = 0xFFu;
    uint8_t len_hdr[2];
    size_t plen = strlen(sd_path);

    if (ed->kind == ED_TRANSPORT_MOCK) {
        ed->mock.in_menu = 0u;
        ed->in_menu_or_reset = 0;
        ed->mock.game_ctr++;
        mock_emit_telem(&ed->mock);
        return 0;
    }

    if (ed_fifo_wr(ed, (const uint8_t *)"*i", 2u) != 0) {
        return -1;
    }
    wr_be16(len_hdr, (uint16_t)plen);
    if (ed_fifo_wr(ed, len_hdr, 2u) != 0 || ed_fifo_wr(ed, (const uint8_t *)sd_path, plen) != 0) {
        return -1;
    }
    if (rx_raw_exact(ed, &resp, 1u, 15000) != 0) {
        return -1;
    }
    if (resp != 0u) {
        snprintf(ed->last_err, sizeof(ed->last_err), "menu app install error: 0x%02X", resp);
        return -1;
    }
    if (ed_fifo_wr(ed, (const uint8_t *)"*s", 2u) != 0) {
        return -1;
    }
    ed->in_menu_or_reset = 0;
    return 0;
}

int ed_flash_and_run(EdLink *ed, const char *rom_name, const uint8_t *rom_data, size_t rom_len,
                     const uint8_t *fpga_data, size_t fpga_len, int hard_rst,
                     EdProgressFn cb, void *ctx)
{
    char sd_dir[192];
    char sd_rom[256];
    char sd_rbf[256];
    const char *base_name = rom_name;
    const char *slash;

    if (!ed || !ed->connected || !rom_name || !rom_data || rom_len == 0u || rom_len > (16u * 1024u * 1024u)) {
        return -1;
    }
    slash = strrchr(rom_name, '/');
    if (slash) {
        base_name = slash + 1;
    }
    if (base_name[0] == '\0') {
        base_name = "game.32x";
    }

    if (cb) {
        cb(0u, (uint32_t)rom_len, "reset-to-menu", ctx);
    }
    if (ed_reboot_to_menu(ed, hard_rst) != 0) {
        return -1;
    }

    if (fpga_data && fpga_len > 0u) {
        snprintf(sd_dir, sizeof(sd_dir), "usb-games/%.64s.fpgrom", base_name);
        snprintf(sd_rom, sizeof(sd_rom), "%.180s/%.48s", sd_dir, base_name);
        snprintf(sd_rbf, sizeof(sd_rbf), "%.180s/mapper.rbf", sd_dir);
    } else {
        snprintf(sd_rom, sizeof(sd_rom), "usb-games/%.180s", base_name);
    }

    if (ed_sd_upload(ed, sd_rom, rom_data, rom_len, cb, ctx) != 0) {
        return -1;
    }
    if (fpga_data && fpga_len > 0u) {
        if (ed_sd_upload(ed, sd_rbf, fpga_data, fpga_len, NULL, NULL) != 0) {
            return -1;
        }
    }

    if (cb) {
        cb((uint32_t)rom_len, (uint32_t)rom_len, "booting", ctx);
    }
    return menu_install_and_start(ed, sd_rom);
}

int ed_patch_code_and_run(EdLink *ed, const char *rom_name, const uint8_t *code_data, size_t code_len,
                          int hard_rst, EdProgressFn cb, void *ctx)
{
    char sd_rom[256];
    const char *base_name = rom_name;
    const char *slash;
    uint64_t existing_sz = 0u;

    if (!ed || !ed->connected || !rom_name || !code_data || code_len == 0u || code_len > 0x80000u) {
        return -1;
    }
    slash = strrchr(rom_name, '/');
    if (slash) {
        base_name = slash + 1;
    }
    snprintf(sd_rom, sizeof(sd_rom), "usb-games/%.180s", base_name[0] ? base_name : "game.32x");

    if (cb) {
        cb(0u, (uint32_t)code_len, "reset-to-menu", ctx);
    }
    if (ed_reboot_to_menu(ed, hard_rst) != 0) {
        return -1;
    }

    if (ed->kind == ED_TRANSPORT_MOCK) {
        if (ed->mock.last_rom_size < code_len) {
            ed->mock.last_rom_size = 1024u * 1024u;
        }
        memcpy(ed->mock.last_rom_head, code_data,
               code_len < sizeof(ed->mock.last_rom_head) ? code_len : sizeof(ed->mock.last_rom_head));
        if (cb) {
            cb((uint32_t)code_len, (uint32_t)code_len, "booting", ctx);
        }
        return menu_install_and_start(ed, sd_rom);
    }

    if (ed_sd_file_open(ed, sd_rom, (uint8_t)(ED_FA_READ | ED_FA_WRITE)) != 0) {
        snprintf(ed->last_err, sizeof(ed->last_err), "cannot open existing SD ROM %.160s for code patch", sd_rom);
        return -1;
    }
    if (ed_sd_file_available(ed, &existing_sz) != 0 || existing_sz < code_len) {
        (void)ed_sd_file_close(ed);
        snprintf(ed->last_err, sizeof(ed->last_err), "existing SD ROM %.160s smaller than patch (%llu < %zu)",
                 sd_rom, (unsigned long long)existing_sz, code_len);
        return -1;
    }
    /* Seek back to offset 0 via CMD_F_FPTR so upper banked pages remain untouched on MicroSD. */
    if (tx_cmd(ed, ED_CMD_F_FPTR) != 0 || tx_u32(ed, 0u) != 0 || check_status(ed, ED_IO_TIMEOUT_MS) != 0) {
        (void)ed_sd_file_close(ed);
        return -1;
    }
    if (ed_sd_file_write(ed, code_data, code_len, cb, ctx) != 0) {
        (void)ed_sd_file_close(ed);
        return -1;
    }
    if (ed_sd_file_close(ed) != 0) {
        return -1;
    }
    if (cb) {
        cb((uint32_t)code_len, (uint32_t)code_len, "booting", ctx);
    }
    return menu_install_and_start(ed, sd_rom);
}
