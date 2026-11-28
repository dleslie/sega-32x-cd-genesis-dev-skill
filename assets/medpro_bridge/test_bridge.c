// SPDX-License-Identifier: MIT

/**
 * @file test_bridge.c
 * @brief Unit and wire-level tests for edio_wire, edlink_proto, configurable OSC 1.0, and mDNS/UDP discovery.
 */

#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "discovery.h"
#include "edio_wire.h"
#include "edlink_proto.h"
#include "osc.h"

/**
 * @brief Reads exact byte count from a test socketpair fd.
 */
static int read_exact(int fd, uint8_t *buf, size_t n)
{
    size_t off = 0u;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r <= 0) {
            return -1;
        }
        off += (size_t)r;
    }
    return 0;
}

/**
 * @brief Writes exact byte count to a test socketpair fd.
 */
static int write_exact(int fd, const uint8_t *buf, size_t n)
{
    size_t off = 0u;
    while (off < n) {
        ssize_t w = write(fd, buf + off, n - off);
        if (w <= 0) {
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

/**
 * @brief Verifies edio_wire serialization, CRC rejection, sliding resync parser, and MBX packing.
 */
static void test_edio_wire_codec(void)
{
    MedProTelem t_in, t_out;
    uint8_t t_pkt[MEDPRO_TELEM_SIZE];
    MedProCmd c_in, c_out;
    uint8_t c_pkt[MEDPRO_CMD_SIZE];
    MedProMem m_in, m_out;
    uint8_t m_pkt[MEDPRO_MEM_SIZE];
    MedProRxParser rx;
    uint8_t stream[48];
    int hits = 0;
    uint8_t dfps = 0u;
    uint8_t dscene = 0u;
    uint8_t dhealth = 0u;

    memset(&t_in, 0, sizeof(t_in));
    t_in.version = MEDPRO_WIRE_VER;
    t_in.platform = MEDPRO_PLAT_32X;
    t_in.seq = 0x1234u;
    t_in.flags = MEDPRO_FLAG_PAUSED | MEDPRO_FLAG_USER2;
    t_in.fps = 59u;
    t_in.scene_id = 7u;
    t_in.frame_time_ms = 17u;
    t_in.master_sh2_pct = 62u;
    t_in.slave_sh2_pct = 41u;
    t_in.m68k_pct = 19u;
    t_in.z80_pct = 12u;
    t_in.phase_us[0] = 1100u;
    t_in.phase_us[3] = 4400u;
    t_in.fault_pc = 0x02001234u;
    t_in.user[0] = 0xABCDu;
    t_in.user[5] = 0x55AAu;

    assert(medpro_pack_telem(&t_in, t_pkt) == MEDPRO_TELEM_SIZE && "telem pack length mismatch");
    assert(medpro_unpack_telem(t_pkt, &t_out) == 1 && "telem roundtrip unpack failed");
    assert(t_out.platform == MEDPRO_PLAT_32X && t_out.seq == 0x1234u && t_out.user[0] == 0xABCDu);
    assert(t_out.fault_pc == 0x02001234u && t_out.phase_us[3] == 4400u);

    t_pkt[14] ^= 0xFFu;
    assert(medpro_unpack_telem(t_pkt, &t_out) == 0 && "corrupted SEGT CRC must be rejected");

    memset(&c_in, 0, sizeof(c_in));
    c_in.version = MEDPRO_WIRE_VER;
    c_in.op = (uint8_t)(MEDPRO_OP_USER_BASE + 3u);
    c_in.arg[0] = 0x11u;
    c_in.arg[1] = 0x22u;
    c_in.arg[2] = 0x33u;
    c_in.arg[3] = 0x44u;
    assert(medpro_pack_cmd(&c_in, c_pkt) == MEDPRO_CMD_SIZE);
    assert(medpro_unpack_cmd(c_pkt, &c_out) == 1 && c_out.op == c_in.op && c_out.arg[3] == 0x44u);

    c_pkt[7] ^= 0x01u;
    assert(medpro_unpack_cmd(c_pkt, &c_out) == 0 && "corrupted SEGC CRC must be rejected");
    assert(medpro_pack_cmd(&c_in, c_pkt) == MEDPRO_CMD_SIZE);

    /* Inject partial overlapping "SEGC" false header + garbage before real command frame. */
    memset(stream, 0xAAu, sizeof(stream));
    stream[2] = 'S';
    stream[3] = 'E';
    stream[4] = 'G';
    stream[5] = 'C';
    stream[6] = 0xFFu; /* Bad version triggers sliding resync */
    memcpy(stream + 7, c_pkt, MEDPRO_CMD_SIZE);
    medpro_rx_init(&rx);
    for (size_t i = 0u; i < sizeof(stream); ++i) {
        MedProCmd tmp;
        if (medpro_rx_feed(&rx, stream[i], &tmp)) {
            hits++;
            assert(tmp.op == c_in.op && tmp.arg[2] == 0x33u);
        }
    }
    assert(hits == 1 && "sliding resync parser must decode embedded SEGC frame cleanly");

    memset(&m_in, 0, sizeof(m_in));
    m_in.version = MEDPRO_WIRE_VER;
    m_in.len = 16u;
    m_in.seq = 99u;
    m_in.addr = 0x06000400u;
    for (size_t i = 0u; i < 16u; ++i) {
        m_in.data[i] = (uint8_t)(0xA0u + i);
    }
    assert(medpro_pack_mem(&m_in, m_pkt) == MEDPRO_MEM_SIZE);
    assert(medpro_unpack_mem(m_pkt, &m_out) == 1 && m_out.addr == 0x06000400u && m_out.data[15] == 0xAFu);

    uint16_t mbx = medpro_mbx_encode(60u, 19u, 5u);
    medpro_mbx_decode(mbx, &dfps, &dscene, &dhealth);
    assert(dfps == 60u && dscene == 19u && dhealth == 5u && "MBX encode/decode mismatch");
}

/**
 * @brief Virtual Mega EverDrive PRO hardware responder verifying exact krikzz/edlink wire framing.
 */
static void virtual_everdrive_child(int fd)
{
    uint8_t zeros[66];
    uint8_t cmd_hdr[4];
    uint8_t sram[1024];
    uint8_t sd_rom[4096];
    uint16_t mbx = medpro_mbx_encode(60u, 1u, 0u);
    uint32_t fptr = 0u;
    uint32_t flen = 0u;
    uint8_t last_rst = 0u;
    int cfg_cleared = 0;
    int install_state = 0;

    memset(sram, 0, sizeof(sram));
    memset(sd_rom, 0, sizeof(sd_rom));

    assert(read_exact(fd, zeros, sizeof(zeros)) == 0);
    for (size_t i = 0u; i < sizeof(zeros); ++i) {
        assert(zeros[i] == 0u && "initial sync stream must be 66 zeros");
    }

    while (read_exact(fd, cmd_hdr, 4u) == 0) {
        assert(cmd_hdr[0] == '+' && cmd_hdr[1] == (uint8_t)('+' ^ 0xFFu) &&
               cmd_hdr[3] == (uint8_t)(cmd_hdr[2] ^ 0xFFu) &&
               "EDIO command header framing mismatch");
        uint8_t cmd = cmd_hdr[2];
        if (cmd == ED_CMD_STATUS2) {
            uint8_t resp[4] = { ED_STATUS_KEY, ED_PROTOCOL_MEGA, ED_DEV_MEGA_PRO, 0x00u };
            assert(write_exact(fd, resp, 4u) == 0);
        } else if (cmd == ED_CMD_STATUS) {
            uint8_t resp[2] = { ED_STATUS_KEY_OLD, 0x00u };
            assert(write_exact(fd, resp, 2u) == 0);
        } else if (cmd == ED_CMD_GET_VDC) {
            uint8_t vdc[8];
            wr16(vdc + 0u, 5010u);
            wr16(vdc + 2u, 2500u);
            wr16(vdc + 4u, 1210u);
            wr16(vdc + 6u, 3050u);
            assert(write_exact(fd, vdc, 8u) == 0);
        } else if (cmd == ED_CMD_SYS_INF) {
            uint8_t inf[64];
            memset(inf, 0, sizeof(inf));
            wr32(inf + 20u, 0x11223344u);
            wr32(inf + 24u, 0x55667788u);
            wr32(inf + 28u, 7u);
            wr32(inf + 32u, 3u);
            inf[50u] = ED_DEV_MEGA_PRO;
            inf[58u] = 23u;
            assert(write_exact(fd, inf, sizeof(inf)) == 0);
        } else if (cmd == ED_CMD_HOST_RST) {
            uint8_t mode = 0u;
            assert(read_exact(fd, &mode, 1u) == 0);
            if (mode == ED_HOST_RST_OFF && last_rst != ED_HOST_RST_OFF && cfg_cleared) {
                uint8_t rbyte = (uint8_t)'r';
                assert(write_exact(fd, &rbyte, 1u) == 0);
                cfg_cleared = 0;
            }
            last_rst = mode;
        } else if (cmd == ED_CMD_MEM_WR) {
            uint8_t hdr[9];
            uint32_t addr, len;
            uint8_t buf[2048];
            assert(read_exact(fd, hdr, sizeof(hdr)) == 0);
            addr = rd32(hdr + 0u);
            len = rd32(hdr + 4u);
            assert(len <= sizeof(buf));
            assert(read_exact(fd, buf, len) == 0);
            if (addr == ED_ADDR_MBX && len == 2u) {
                mbx = rd16(buf);
            } else if (addr == ED_ADDR_CFG && len == 256u) {
                cfg_cleared = 1;
            } else if (addr >= ED_ADDR_SRAM && addr + len <= ED_ADDR_SRAM + sizeof(sram)) {
                memcpy(sram + (addr - ED_ADDR_SRAM), buf, len);
            } else if (addr == ED_ADDR_FIFO) {
                if (install_state == 0 && len == 2u && buf[0] == '*' && buf[1] == 'i') {
                    install_state = 1;
                } else if (install_state == 1 && len == 2u) {
                    install_state = 2;
                } else if (install_state == 2) {
                    uint8_t ok = 0u;
                    install_state = 0;
                    assert(write_exact(fd, &ok, 1u) == 0);
                } else if (len == 2u && buf[0] == '*' && buf[1] == 's') {
                    MedProTelem t;
                    uint8_t tbuf[MEDPRO_TELEM_SIZE];
                    const char *log_msg = "[TARGET] boot ok\n";
                    memset(&t, 0, sizeof(t));
                    t.version = MEDPRO_WIRE_VER;
                    t.platform = MEDPRO_PLAT_TOWER;
                    t.fps = 30u;
                    t.seq = 1u;
                    t.user[0] = sd_rom[0];
                    medpro_pack_telem(&t, tbuf);
                    assert(write_exact(fd, (const uint8_t *)log_msg, strlen(log_msg)) == 0);
                    assert(write_exact(fd, tbuf, sizeof(tbuf)) == 0);
                }
            } else if (addr == ED_ADDR_ROM && len <= sizeof(sd_rom)) {
                memcpy(sd_rom, buf, len);
            }
        } else if (cmd == ED_CMD_MEM_RD) {
            uint8_t hdr[9];
            uint32_t addr, len;
            uint8_t buf[1024];
            assert(read_exact(fd, hdr, sizeof(hdr)) == 0);
            addr = rd32(hdr + 0u);
            len = rd32(hdr + 4u);
            assert(len <= sizeof(buf));
            if (addr == ED_ADDR_MBX && len == 2u) {
                wr16(buf, mbx);
            } else if (addr >= ED_ADDR_SRAM && addr + len <= ED_ADDR_SRAM + sizeof(sram)) {
                memcpy(buf, sram + (addr - ED_ADDR_SRAM), len);
            } else {
                memset(buf, 0xCC, len);
            }
            assert(write_exact(fd, buf, len) == 0);
        } else if (cmd == ED_CMD_F_DIR_MK) {
            uint8_t lbuf[2];
            char path[128];
            uint16_t slen;
            assert(read_exact(fd, lbuf, 2u) == 0);
            slen = rd16(lbuf);
            assert(slen < sizeof(path));
            assert(read_exact(fd, (uint8_t *)path, slen) == 0);
        } else if (cmd == ED_CMD_F_FOPN) {
            uint8_t mode;
            uint8_t lbuf[2];
            char path[128];
            uint16_t slen;
            assert(read_exact(fd, &mode, 1u) == 0);
            assert(read_exact(fd, lbuf, 2u) == 0);
            slen = rd16(lbuf);
            assert(slen < sizeof(path));
            assert(read_exact(fd, (uint8_t *)path, slen) == 0);
            if (mode == (ED_FA_WRITE | ED_FA_CREATE_ALWAYS)) {
                flen = 0u;
            }
            fptr = 0u;
        } else if (cmd == ED_CMD_F_AVB) {
            uint8_t avb[8];
            wr32(avb + 0u, 0u);
            wr32(avb + 4u, flen);
            assert(write_exact(fd, avb, 8u) == 0);
        } else if (cmd == ED_CMD_F_FPTR) {
            uint8_t p[4];
            assert(read_exact(fd, p, 4u) == 0);
            fptr = rd32(p);
        } else if (cmd == ED_CMD_F_FWR) {
            uint8_t lbuf[4];
            uint32_t wlen;
            uint32_t off = 0u;
            assert(read_exact(fd, lbuf, 4u) == 0);
            wlen = rd32(lbuf);
            while (off < wlen) {
                uint8_t ack = 0u;
                uint32_t blk = wlen - off;
                if (blk > 1024u) {
                    blk = 1024u;
                }
                assert(write_exact(fd, &ack, 1u) == 0);
                assert(read_exact(fd, sd_rom + fptr + off, blk) == 0);
                off += blk;
            }
            if (fptr + wlen > flen) {
                flen = fptr + wlen;
            }
        } else if (cmd == ED_CMD_F_FCLOSE) {
            /* Followed by trailing CMD_STATUS check. */
        } else {
            assert(0 && "unexpected EDIO command in virtual responder");
        }
    }
    _exit(0);
}

static void test_edlink_wire_and_guards(void)
{
    int sp[2];
    pid_t pid;
    EdLink ed;
    EdSysInfo inf;
    EdVdcInfo vdc;
    uint16_t mbx = 0u;
    uint8_t blk512[512];
    uint8_t rd512[512];

    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(sp[0]);
        virtual_everdrive_child(sp[1]);
        _exit(0);
    }
    close(sp[1]);

    ed_init_ctx(&ed);
    assert(ed_connect_fdpair(&ed, sp[0], sp[0], 1) == 0 && "virtual handshake must succeed");
    assert(ed.device_id == ED_DEV_MEGA_PRO && ed.protocol_id == ED_PROTOCOL_MEGA);

    assert(ed_get_sys_info(&ed, &inf) == 0 && inf.serial_g == 0x11223344u && inf.flash_size == (8u << 20));
    assert(ed_get_vdc(&ed, &vdc) == 0 && vdc.v50_mv == 5010u && vdc.bat_mv == 3050u);

    /* Guard: PSRAM accesses (< 0x01000000) MUST fail while game is active. */
    assert(ed_mem_rd(&ed, ED_ADDR_ROM, blk512, 16u) == -1);
    assert(ed_mem_wr(&ed, ED_ADDR_ROM, blk512, 16u) == -1);

    /* Live MBX & 512 KiB SRAM (0x01000000) MUST work at runtime across 512->256 split. */
    assert(ed_mbx_read(&ed, &mbx) == 0);
    assert(ed_mbx_write(&ed, 0xCAFEu) == 0);
    assert(ed_mbx_read(&ed, &mbx) == 0 && mbx == 0xCAFEu);

    for (size_t i = 0u; i < sizeof(blk512); ++i) {
        blk512[i] = (uint8_t)(i ^ 0x5Au);
    }
    assert(ed_mem_wr(&ed, ED_ADDR_SRAM, blk512, sizeof(blk512)) == 0);
    assert(ed_mem_rd(&ed, ED_ADDR_SRAM, rd512, sizeof(rd512)) == 0);
    assert(memcmp(blk512, rd512, sizeof(blk512)) == 0);

    assert(ed_host_reset(&ed, ED_HOST_RST_HARD) == 0);
    assert(ed_mem_wr(&ed, ED_ADDR_ROM, blk512, 32u) == 0);
    assert(ed_host_reset(&ed, ED_HOST_RST_OFF) == 0);

    {
        uint8_t rom[2048];
        uint8_t patch[512];
        const char *expected_log = "[TARGET] boot ok\n";
        size_t log_len = strlen(expected_log);
        uint8_t rx_buf[128];
        MedProTelem t;
        size_t got = 0u;

        memset(rom, 0x33u, sizeof(rom));
        rom[0] = 0x5Au;
        assert(ed_flash_and_run(&ed, "test.32x", rom, sizeof(rom), NULL, 0u, 1, NULL, NULL) == 0);
        while (got < log_len + MEDPRO_TELEM_SIZE) {
            usleep(2000);
            int n = ed_usb_rx_nonblock(&ed, rx_buf + got, log_len + MEDPRO_TELEM_SIZE - got);
            if (n > 0) {
                got += (size_t)n;
            }
        }
        assert(memcmp(rx_buf, expected_log, log_len) == 0);
        assert(medpro_unpack_telem(rx_buf + log_len, &t) == 1 && t.fps == 30u && t.user[0] == 0x5Au);

        memset(patch, 0x77u, sizeof(patch));
        patch[0] = 0x99u;
        assert(ed_patch_code_and_run(&ed, "test.32x", patch, sizeof(patch), 1, NULL, NULL) == 0);
        got = 0u;
        while (got < log_len + MEDPRO_TELEM_SIZE) {
            usleep(2000);
            int n = ed_usb_rx_nonblock(&ed, rx_buf + got, log_len + MEDPRO_TELEM_SIZE - got);
            if (n > 0) {
                got += (size_t)n;
            }
        }
        assert(medpro_unpack_telem(rx_buf + log_len, &t) == 1 && t.user[0] == 0x99u);
    }

    ed_close(&ed);
    waitpid(pid, NULL, 0);
}

static int s_osc_seen = 0;
static void test_osc_cb(const MedProOscMsg *msg, const struct sockaddr_in *src, void *ctx)
{
    (void)src;
    (void)ctx;
    if (strcmp(msg->address, "/custom/profile/fps") == 0 && msg->argc >= 1 && msg->args[0].i == 60) {
        s_osc_seen++;
    }
}

static void test_osc_and_discovery(void)
{
    MedProOscMsg m;
    MedProOscMsg dec;
    uint8_t pkt[256];
    size_t len;
    MedProCmd cmd;
    MedProOscCtx osc_srv;
    MedProOscCtx osc_cli;
    MedProTelem telem;
    MedProDiscoveryCtx disc;
    uint8_t mdns_pkt[1400];
    size_t mlen;

    assert(medpro_osc_open(&osc_srv, "127.0.0.1", 0u, "/custom") == 0);
    assert(medpro_osc_open(&osc_cli, "127.0.0.1", 0u, "/custom") == 0);

    memset(&m, 0, sizeof(m));
    snprintf(m.address, sizeof(m.address), "/custom/cmd/poke");
    m.argc = 2;
    m.args[0].type = 'i';
    m.args[0].i = 2;
    m.args[1].type = 'i';
    m.args[1].i = 0x1234;
    len = medpro_osc_encode_msg(&m, pkt, sizeof(pkt));
    assert(len > 0u && (len & 3u) == 0u);
    assert(medpro_osc_decode_msg(pkt, len, &dec) == 0 && dec.args[1].i == 0x1234);
    assert(medpro_osc_msg_to_cmd(&osc_srv, &dec, &cmd) == 1 &&
           cmd.op == MEDPRO_OP_POKE_U16 && cmd.arg[1] == 2u && cmd.arg[2] == 0x12u && cmd.arg[3] == 0x34u);

    /* Check user command mapping (>= 0x80). */
    snprintf(m.address, sizeof(m.address), "/custom/cmd/user");
    m.argc = 3;
    m.args[0].type = 'i';
    m.args[0].i = 5;
    m.args[1].type = 'i';
    m.args[1].i = 0x41;
    m.args[2].type = 'i';
    m.args[2].i = 0x42;
    assert(medpro_osc_msg_to_cmd(&osc_srv, &m, &cmd) == 1 &&
           cmd.op == (MEDPRO_OP_USER_BASE + 5u) && cmd.arg[0] == 0x41u && cmd.arg[1] == 0x42u);

    {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(osc_cli.port);
        dst.sin_addr.s_addr = inet_addr("127.0.0.1");
        assert(medpro_osc_add_sub(&osc_srv, &dst, 0, 1000u, 60u) == 0);
    }
    memset(&telem, 0, sizeof(telem));
    telem.fps = 60u;
    medpro_osc_publish_telem(&osc_srv, &telem, 1000u);
    usleep(5000);
    assert(medpro_osc_poll_rx(&osc_cli, 1000u, test_osc_cb, NULL) >= 1 && s_osc_seen == 1);
    medpro_osc_close(&osc_cli);
    medpro_osc_close(&osc_srv);

    assert(medpro_discovery_open(&disc, "127.0.0.1", "_my-sega._tcp", "my-sbc",
                                 8080u, 9000u, 0u, 0) == 0);
    mlen = medpro_discovery_build_mdns_packet(&disc, mdns_pkt, sizeof(mdns_pkt), 120u);
    assert(mlen > 100u && rd16(mdns_pkt + 6u) == 9u && "mDNS packet must encode 9 DNS-SD records");
    medpro_discovery_close(&disc);
}

int main(void)
{
    test_edio_wire_codec();
    test_edlink_wire_and_guards();
    test_osc_and_discovery();
    printf("PASS test_medpro_bridge\n");
    return 0;
}
