// SPDX-License-Identifier: MIT

/**
 * @file main.c
 * @brief Portable C11 SBC USB-to-LAN network bridge server for Mega EverDrive PRO/CORE.
 *
 * Exposes live multi-CPU profiling, remote debugging, hardware mailbox/memory/SD access,
 * plain-text debug logging, and remote ROM flashing/patching over HTTP/REST/SSE, OSC 1.0,
 * RFC 6762/6763 mDNS/DNS-SD, and UDP broadcast discovery.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "discovery.h"
#include "edio_wire.h"
#include "edlink_proto.h"
#include "http_ui.h"
#include "osc.h"

static volatile sig_atomic_t g_running = 1;

/**
 * @brief Gracefully stops the main bridge event loop on SIGINT/SIGTERM.
 */
static void on_signal(int sig)
{
    (void)sig;
    g_running = 0;
}

/**
 * @brief Returns current POSIX CLOCK_MONOTONIC timestamp in milliseconds.
 */
static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

typedef struct {
    uint8_t bin_buf[MEDPRO_TELEM_SIZE];
    size_t  bin_len;
    char    log_buf[240];
    size_t  log_len;
} UsbStreamDecoder;

typedef struct {
    EdLink            *ed;
    MedProOscCtx      *osc;
    MedProHttpCtx     *http;
    MedProBridgeState *state;
    uint64_t           now_ms;
} BridgeAppCtx;

/**
 * @brief Publishes a completed console plain-text log line over SSE (`event: log`) and OSC (`<prefix>/log`).
 */
static void flush_log_line(UsbStreamDecoder *dec, BridgeAppCtx *app)
{
    char json[600];
    while (dec->log_len > 0u && dec->log_buf[dec->log_len - 1u] == '\r') {
        dec->log_len--;
    }
    dec->log_buf[dec->log_len] = '\0';
    if (dec->log_len > 0u) {
        snprintf(app->state->last_log, sizeof(app->state->last_log), "%.255s", dec->log_buf);
        app->state->has_log = 1;
        medpro_http_format_log_json(dec->log_buf, json, sizeof(json));
        medpro_http_broadcast_sse(app->http, "log", json);
        medpro_osc_publish_log(app->osc, dec->log_buf, app->now_ms);
    }
    dec->log_len = 0u;
}

/**
 * @brief Routes one non-binary byte into the plain-text line accumulator.
 */
static void push_log_byte(UsbStreamDecoder *dec, uint8_t ch, BridgeAppCtx *app)
{
    if (ch == (uint8_t)'\n') {
        flush_log_line(dec, app);
        return;
    }
    if ((ch >= 0x20u && ch < 0x7Fu) || ch == (uint8_t)'\t' || ch == (uint8_t)'\r') {
        dec->log_buf[dec->log_len++] = (char)ch;
        if (dec->log_len >= sizeof(dec->log_buf) - 1u) {
            flush_log_line(dec, app);
        }
    }
}

/**
 * @brief Checks if `bin_buf[0..bin_len-1]` is a valid prefix of `"SEGT\x01"` or `"SEGM\x01"`.
 */
static int is_wire_header_prefix(const uint8_t *b, size_t len)
{
    static const uint8_t k_pfx_t[5] = { 0x53u, 0x45u, 0x47u, 0x54u, MEDPRO_WIRE_VER };
    static const uint8_t k_pfx_m[5] = { 0x53u, 0x45u, 0x47u, 0x4Du, MEDPRO_WIRE_VER };
    size_t chk = (len < 5u) ? len : 5u;
    if (chk == 0u) {
        return 0;
    }
    return (memcmp(b, k_pfx_t, chk) == 0) || (memcmp(b, k_pfx_m, chk) == 0);
}

/**
 * @brief Demultiplexes USB CDC bytes between `"SEGT"`/`"SEGM"` binary frames and plain-text log lines.
 */
static void feed_usb_stream(UsbStreamDecoder *dec, const uint8_t *bytes, int count, BridgeAppCtx *app)
{
    int i;
    for (i = 0; i < count; ++i) {
        if (dec->bin_len < sizeof(dec->bin_buf)) {
            dec->bin_buf[dec->bin_len++] = bytes[i];
        }

        /* Forward any leading bytes that cannot begin a `"SEGT\x01"` / `"SEGM\x01"` binary frame as plain text. */
        while (dec->bin_len > 0u && !is_wire_header_prefix(dec->bin_buf, dec->bin_len)) {
            push_log_byte(dec, dec->bin_buf[0], app);
            memmove(dec->bin_buf, dec->bin_buf + 1u, dec->bin_len - 1u);
            dec->bin_len--;
        }

        if (dec->bin_len >= MEDPRO_MEM_SIZE && dec->bin_buf[3] == 0x4Du) {
            MedProMem mem;
            if (medpro_unpack_mem(dec->bin_buf, &mem)) {
                char json[512];
                app->state->last_mem = mem;
                app->state->has_mem = 1;
                medpro_http_format_mem_json(&mem, json, sizeof(json));
                medpro_http_broadcast_sse(app->http, "mem", json);
                medpro_osc_publish_mem(app->osc, &mem, app->now_ms);
                memmove(dec->bin_buf, dec->bin_buf + MEDPRO_MEM_SIZE, dec->bin_len - MEDPRO_MEM_SIZE);
                dec->bin_len -= MEDPRO_MEM_SIZE;
            } else {
                push_log_byte(dec, dec->bin_buf[0], app);
                memmove(dec->bin_buf, dec->bin_buf + 1u, dec->bin_len - 1u);
                dec->bin_len--;
            }
        } else if (dec->bin_len >= MEDPRO_TELEM_SIZE && dec->bin_buf[3] == 0x54u) {
            MedProTelem telem;
            if (medpro_unpack_telem(dec->bin_buf, &telem)) {
                char json[1024];
                app->state->last_telem = telem;
                app->state->has_telem = 1;
                app->state->rx_telem_count++;
                medpro_http_format_telem_json(&telem, json, sizeof(json));
                medpro_http_broadcast_sse(app->http, "telem", json);
                medpro_osc_publish_telem(app->osc, &telem, app->now_ms);
                dec->bin_len = 0u;
            } else {
                push_log_byte(dec, dec->bin_buf[0], app);
                memmove(dec->bin_buf, dec->bin_buf + 1u, dec->bin_len - 1u);
                dec->bin_len--;
            }
        }
    }
}

/**
 * @brief Handles decoded inbound OSC messages (`subscribe`, `unsubscribe`, resets, `hw/mbx`, and `<prefix>/cmd/...`).
 */
static void on_osc_command(const MedProOscMsg *msg, const struct sockaddr_in *src, void *opaque)
{
    BridgeAppCtx *app = (BridgeAppCtx *)opaque;
    size_t plen = strlen(app->osc->prefix);
    const char *sub;
    MedProCmd cmd;

    if (plen > 0u && strncmp(msg->address, app->osc->prefix, plen) != 0) {
        return;
    }
    sub = msg->address + plen;

    if (strcmp(sub, "/subscribe") == 0) {
        struct sockaddr_in dst = *src;
        uint32_t ttl = MEDPRO_OSC_DEFAULT_TTL;
        if (msg->argc >= 1 && msg->args[0].type == 'i' && msg->args[0].i > 0 && msg->args[0].i <= 65535) {
            dst.sin_port = htons((uint16_t)msg->args[0].i);
        }
        if (msg->argc >= 2 && msg->args[1].type == 'i' && msg->args[1].i > 0) {
            ttl = (uint32_t)msg->args[1].i;
        }
        (void)medpro_osc_add_sub(app->osc, &dst, 0, app->now_ms, ttl);
        if (app->state->has_telem) {
            medpro_osc_publish_telem(app->osc, &app->state->last_telem, app->now_ms);
        }
        return;
    }

    if (strcmp(sub, "/unsubscribe") == 0) {
        struct sockaddr_in dst = *src;
        if (msg->argc >= 1 && msg->args[0].type == 'i' && msg->args[0].i > 0 && msg->args[0].i <= 65535) {
            dst.sin_port = htons((uint16_t)msg->args[0].i);
        }
        medpro_osc_remove_sub(app->osc, &dst);
        return;
    }

    if (strcmp(sub, "/cmd/reset/soft") == 0) {
        (void)ed_host_reset(app->ed, ED_HOST_RST_SOFT);
        app->state->in_menu_or_reset = app->ed->in_menu_or_reset;
        return;
    }

    if (strcmp(sub, "/cmd/reset/hard") == 0) {
        (void)ed_host_reset(app->ed, ED_HOST_RST_HARD);
        app->state->in_menu_or_reset = app->ed->in_menu_or_reset;
        return;
    }

    if (strcmp(sub, "/hw/reset") == 0 && msg->argc >= 1 && msg->args[0].type == 's') {
        uint8_t mode = ED_HOST_RST_HARD;
        if (strcmp(msg->args[0].s, "soft") == 0) {
            mode = ED_HOST_RST_SOFT;
        } else if (strcmp(msg->args[0].s, "off") == 0) {
            mode = ED_HOST_RST_OFF;
        }
        (void)ed_host_reset(app->ed, mode);
        app->state->in_menu_or_reset = app->ed->in_menu_or_reset;
        return;
    }

    if (strcmp(sub, "/hw/mbx") == 0 && msg->argc >= 1 && msg->args[0].type == 'i') {
        if (ed_mbx_write(app->ed, (uint16_t)msg->args[0].i) == 0) {
            app->state->mbx_word = (uint16_t)msg->args[0].i;
        }
        return;
    }

    if (medpro_osc_msg_to_cmd(app->osc, msg, &cmd)) {
        if (ed_send_cmd(app->ed, &cmd) == 0) {
            app->state->tx_cmd_count++;
        }
    }
}

/**
 * @brief Parses `<ipv4>:<port>` CLI target specifications for static `--osc-target` subscribers.
 */
static int parse_host_port(const char *arg, struct sockaddr_in *out)
{
    char host[128];
    const char *colon = strrchr(arg, ':');
    long port;
    if (!colon || colon == arg) {
        return -1;
    }
    size_t hlen = (size_t)(colon - arg);
    if (hlen >= sizeof(host)) {
        return -1;
    }
    memcpy(host, arg, hlen);
    host[hlen] = '\0';
    port = strtol(colon + 1, NULL, 10);
    if (port <= 0 || port > 65535) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;
    out->sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &out->sin_addr) != 1) {
        return -1;
    }
    return 0;
}

/**
 * @brief Prints CLI help describing all flags and defaults.
 */
static void print_usage(const char *prog)
{
    printf("Usage: %s [options]\n"
           "  --port <dev>           USB serial device (default: auto-scan /dev/ttyACM*)\n"
           "  --baud <rate>          Serial baud rate (default: 921600)\n"
           "  --mock                 Simulate Mega EverDrive PRO console target\n"
           "  --bind <ip>            Bind IPv4 address (default: 0.0.0.0)\n"
           "  --http-port <port>     HTTP UI/REST/SSE port (default: 8080, 0=ephemeral)\n"
           "  --osc-port <port>      OSC UDP port (default: 9000, 0=ephemeral)\n"
           "  --osc-target <ip:pt>   Pin static OSC subscriber target (repeatable)\n"
           "  --osc-prefix <path>    OSC address prefix (default: /sega)\n"
           "  --discover-port <pt>   UDP beacon port (default: 32032, 0=disable)\n"
           "  --service-type <type>  DNS-SD service type (default: _sega-medpro._tcp)\n"
           "  --name <label>         DNS-SD instance name (default: sega-medpro-<host>)\n"
           "  --title <text>         Dashboard HTML header title\n"
           "  --token <secret>       Require Bearer/X-MedPro-Token on POST endpoints\n"
           "  --no-mdns              Disable mDNS/DNS-SD multicast responder\n"
           "  --poll-ms <ms>         Event loop poll interval ms (default: 16)\n"
           "  --help                 Show this help\n",
           prog);
}

/**
 * @brief Refreshes live hardware mailbox and rail voltage telemetry once per second.
 */
static void refresh_hw_state(EdLink *ed, MedProBridgeState *st, MedProOscCtx *osc, uint64_t now_ms)
{
    uint16_t mbx = 0u;
    if (!ed->connected) {
        st->connected = 0;
        return;
    }
    st->connected = 1;
    st->device_id = ed->device_id;
    st->in_menu_or_reset = ed->in_menu_or_reset;
    snprintf(st->port_path, sizeof(st->port_path), "%.120s", ed->port_path);
    if (ed_mbx_read(ed, &mbx) == 0) {
        st->mbx_word = mbx;
    }
    (void)ed_get_vdc(ed, &st->vdc);
    medpro_osc_publish_hw(osc, st->mbx_word, &st->vdc, st->connected, now_ms);
}

int main(int argc, char **argv)
{
    const char *usb_port = NULL;
    uint32_t baud_rate = 921600u;
    const char *bind_ip = "0.0.0.0";
    const char *osc_prefix = "/sega";
    const char *service_type = "_sega-medpro._tcp";
    const char *svc_name = NULL;
    const char *ui_title = "SEGA // MEGA EVERDRIVE PRO BRIDGE";
    const char *token = NULL;
    uint16_t http_port = 8080u;
    uint16_t osc_port = 9000u;
    uint16_t discover_port = 32032u;
    int mock_mode = 0;
    int enable_mdns = 1;
    int poll_ms = 16;
    struct sockaddr_in static_targets[8];
    int n_static_targets = 0;
    int i;

    EdLink ed;
    MedProHttpCtx http;
    MedProOscCtx osc;
    MedProDiscoveryCtx disc;
    MedProBridgeState state;
    MedProHttpDispatch disp;
    BridgeAppCtx app;
    UsbStreamDecoder usb_dec;
    uint64_t last_hw_poll = 0u;
    uint64_t last_usb_retry = 0u;
    uint64_t last_mdns_adv = 0u;
    uint64_t last_mock_tick = 0u;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--mock") == 0) {
            mock_mode = 1;
        } else if (strcmp(argv[i], "--no-mdns") == 0) {
            enable_mdns = 0;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            usb_port = argv[++i];
        } else if (strcmp(argv[i], "--baud") == 0 && i + 1 < argc) {
            baud_rate = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if (strcmp(argv[i], "--http-port") == 0 && i + 1 < argc) {
            http_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--osc-port") == 0 && i + 1 < argc) {
            osc_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--osc-prefix") == 0 && i + 1 < argc) {
            osc_prefix = argv[++i];
        } else if (strcmp(argv[i], "--discover-port") == 0 && i + 1 < argc) {
            discover_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--service-type") == 0 && i + 1 < argc) {
            service_type = argv[++i];
        } else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
            svc_name = argv[++i];
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            ui_title = argv[++i];
        } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
            token = argv[++i];
        } else if (strcmp(argv[i], "--poll-ms") == 0 && i + 1 < argc) {
            poll_ms = atoi(argv[++i]);
            if (poll_ms < 1) {
                poll_ms = 1;
            }
        } else if (strcmp(argv[i], "--osc-target") == 0 && i + 1 < argc) {
            if (n_static_targets < 8 && parse_host_port(argv[++i], &static_targets[n_static_targets]) == 0) {
                n_static_targets++;
            } else {
                fprintf(stderr, "invalid --osc-target: %s\n", argv[i]);
                return 2;
            }
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    ed_init_ctx(&ed);
    ed.baud_rate = baud_rate;
    memset(&state, 0, sizeof(state));
    memset(&usb_dec, 0, sizeof(usb_dec));
    state.mock_mode = mock_mode;
    snprintf(state.title, sizeof(state.title), "%.95s", ui_title);

    if (medpro_http_open(&http, bind_ip, http_port, token) != 0) {
        fprintf(stderr, "failed to open HTTP server on %s:%u\n", bind_ip, (unsigned)http_port);
        return 1;
    }
    if (medpro_osc_open(&osc, bind_ip, osc_port, osc_prefix) != 0) {
        fprintf(stderr, "failed to open OSC UDP server on %s:%u\n", bind_ip, (unsigned)osc_port);
        medpro_http_close(&http);
        return 1;
    }
    if (medpro_discovery_open(&disc, bind_ip, service_type, svc_name,
                              http.port, osc.port, discover_port, enable_mdns) != 0) {
        fprintf(stderr, "failed to open discovery UDP server\n");
        medpro_osc_close(&osc);
        medpro_http_close(&http);
        return 1;
    }

    state.osc_port = osc.port;
    state.discover_port = disc.discover_port;
    snprintf(state.service_name, sizeof(state.service_name), "%.63s", disc.instance_name);
    snprintf(state.service_type, sizeof(state.service_type), "%.47s", disc.service_type);
    snprintf(state.osc_prefix, sizeof(state.osc_prefix), "%.47s", osc.prefix);

    {
        uint64_t now = monotonic_ms();
        for (i = 0; i < n_static_targets; ++i) {
            (void)medpro_osc_add_sub(&osc, &static_targets[i], 1, now, 0u);
        }
        if (mock_mode) {
            (void)ed_connect_mock(&ed);
            (void)ed_get_sys_info(&ed, &state.sys_inf);
            refresh_hw_state(&ed, &state, &osc, now);
        } else if (ed_connect_serial(&ed, usb_port) == 0) {
            (void)ed_get_sys_info(&ed, &state.sys_inf);
            refresh_hw_state(&ed, &state, &osc, now);
        }
        last_hw_poll = now;
        last_usb_retry = now;
        last_mdns_adv = now;
        last_mock_tick = now;
    }

    disp.ed = &ed;
    disp.state = &state;
    disp.on_state_change = NULL;
    disp.user_ctx = NULL;

    app.ed = &ed;
    app.osc = &osc;
    app.http = &http;
    app.state = &state;

    printf("READY http=%u osc=%u discover=%u mdns=%d mock=%d connected=%d name=%s prefix=%s\n",
           (unsigned)http.port, (unsigned)osc.port, (unsigned)disc.discover_port,
           disc.mdns_enabled, mock_mode, ed.connected, disc.instance_name, osc.prefix);
    fflush(stdout);

    while (g_running) {
        struct pollfd pfds[MEDPRO_HTTP_MAX_CLIENTS + 5u];
        nfds_t nfds = 0u;
        uint64_t now = monotonic_ms();
        app.now_ms = now;

        if (http.listen_sock >= 0) {
            pfds[nfds].fd = http.listen_sock;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        for (i = 0; i < (int)MEDPRO_HTTP_MAX_CLIENTS; ++i) {
            if (http.clients[i].in_use && !http.clients[i].is_sse && http.clients[i].fd >= 0) {
                pfds[nfds].fd = http.clients[i].fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                nfds++;
            }
        }
        if (osc.sock >= 0) {
            pfds[nfds].fd = osc.sock;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (disc.udp_sock >= 0) {
            pfds[nfds].fd = disc.udp_sock;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (disc.mdns_enabled && disc.mdns_sock >= 0) {
            pfds[nfds].fd = disc.mdns_sock;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (ed.connected && ed.kind == ED_TRANSPORT_SERIAL && ed.rd_fd >= 0) {
            pfds[nfds].fd = ed.rd_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        (void)poll(pfds, nfds, poll_ms);
        now = monotonic_ms();
        app.now_ms = now;

        if (mock_mode && (now - last_mock_tick) >= 16u) {
            ed_mock_tick(&ed, (uint32_t)(now - last_mock_tick));
            last_mock_tick = now;
        }

        if (!ed.connected && !mock_mode && (now - last_usb_retry) >= 2000u) {
            last_usb_retry = now;
            if (ed_connect_serial(&ed, usb_port) == 0) {
                (void)ed_get_sys_info(&ed, &state.sys_inf);
                refresh_hw_state(&ed, &state, &osc, now);
            }
        }

        if (ed.connected) {
            uint8_t rx_chunk[512];
            int n = ed_usb_rx_nonblock(&ed, rx_chunk, sizeof(rx_chunk));
            if (n > 0) {
                feed_usb_stream(&usb_dec, rx_chunk, n, &app);
            } else if (n < 0) {
                ed_close(&ed);
                state.connected = 0;
            }
        }

        if (ed.connected && (now - last_hw_poll) >= 1000u) {
            last_hw_poll = now;
            refresh_hw_state(&ed, &state, &osc, now);
        }

        (void)medpro_osc_poll_rx(&osc, now, on_osc_command, &app);
        medpro_http_poll(&http, &disp, now);

        {
            MedProDiscoveryStatus ds;
            memset(&ds, 0, sizeof(ds));
            ds.connected = state.connected;
            ds.mock_mode = state.mock_mode;
            ds.auth_required = (token && token[0]) ? 1 : 0;
            ds.device_id = state.device_id;
            snprintf(ds.osc_prefix, sizeof(ds.osc_prefix), "%.47s", osc.prefix);
            snprintf(ds.device_name, sizeof(ds.device_name), "%s",
                     ed.connected ? (ed.device_id == ED_DEV_MEGA_CORE ? "Mega EverDrive CORE" : "Mega EverDrive PRO")
                                  : "disconnected");
            medpro_discovery_poll(&disc, &ds);
        }

        if (disc.mdns_enabled && (now - last_mdns_adv) >= 60000u) {
            last_mdns_adv = now;
            medpro_discovery_announce(&disc, 120u);
        }
    }

    medpro_discovery_close(&disc);
    medpro_osc_close(&osc);
    medpro_http_close(&http);
    ed_close(&ed);
    return 0;
}
