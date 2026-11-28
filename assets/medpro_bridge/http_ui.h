// SPDX-License-Identifier: MIT

/**
 * @file http_ui.h
 * @brief Embedded HTTP/1.1 REST, Server-Sent Events (SSE), and live web profiler server.
 */

#ifndef MEDPRO_HTTP_UI_H
#define MEDPRO_HTTP_UI_H

#include <stddef.h>
#include <stdint.h>
#include "edio_wire.h"
#include "edlink_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MEDPRO_HTTP_MAX_CLIENTS  24u
#define MEDPRO_HTTP_MAX_BODY     (16u * 1024u * 1024u + 65536u) /* Fits full 16 MiB ROM upload */

typedef struct {
    int      in_use;
    int      fd;
    int      is_sse;
    int      headers_done;
    size_t   hdr_len;
    size_t   content_len;
    size_t   body_read;
    char     method[12];
    char     path[256];
    char     auth_hdr[160];
    char     hdr_buf[2048];
    uint8_t *body_buf;
    uint64_t connected_ms;
} MedProHttpClient;

typedef struct {
    int              listen_sock;
    uint16_t         port;
    char             token[128];
    MedProHttpClient clients[MEDPRO_HTTP_MAX_CLIENTS];
} MedProHttpCtx;

typedef struct {
    int          mock_mode;
    int          connected;
    int          in_menu_or_reset;
    uint8_t      device_id;
    uint16_t     mbx_word;
    EdSysInfo    sys_inf;
    EdVdcInfo    vdc;
    MedProTelem  last_telem;
    int          has_telem;
    MedProMem    last_mem;
    int          has_mem;
    char         last_log[256];
    int          has_log;
    uint32_t     rx_telem_count;
    uint32_t     tx_cmd_count;
    uint16_t     osc_port;
    uint16_t     discover_port;
    char         port_path[128];
    char         service_name[64];
    char         service_type[48];
    char         osc_prefix[48];
    char         title[96];
} MedProBridgeState;

typedef struct {
    EdLink            *ed;
    MedProBridgeState *state;
    void             (*on_state_change)(void *user_ctx);
    void              *user_ctx;
} MedProHttpDispatch;

/**
 * @brief Opens and binds the non-blocking HTTP/1.1 + SSE server socket.
 *
 * Preconditions: ctx != NULL.
 * @param ctx     HTTP server context.
 * @param bind_ip IPv4 bind address (`"0.0.0.0"` or `"127.0.0.1"`).
 * @param port    TCP listen port (`0` for ephemeral).
 * @param token   Optional shared secret for mutating POST endpoints (`Authorization: Bearer` or `X-MedPro-Token`).
 * @return 0 on success, -1 on socket/bind/listen error.
 */
int medpro_http_open(MedProHttpCtx *ctx, const char *bind_ip, uint16_t port, const char *token);

/**
 * @brief Closes the listening socket, frees client upload buffers, and disconnects active clients.
 *
 * Preconditions: ctx != NULL.
 */
void medpro_http_close(MedProHttpCtx *ctx);

/**
 * @brief Accepts new TCP clients and services pending HTTP requests non-blockingly.
 *
 * Preconditions: ctx != NULL, disp != NULL.
 */
void medpro_http_poll(MedProHttpCtx *ctx, MedProHttpDispatch *disp, uint64_t now_ms);

/**
 * @brief Broadcasts one Server-Sent Event (`event: <name>\ndata: <json>\n\n`) to all connected SSE clients.
 *
 * Preconditions: ctx != NULL, event_name != NULL, json_data != NULL.
 */
void medpro_http_broadcast_sse(MedProHttpCtx *ctx, const char *event_name, const char *json_data);

/**
 * @brief Formats a `MedProTelem` snapshot into compact JSON for REST and SSE responses.
 *
 * Preconditions: t != NULL, out != NULL, cap > 0.
 */
void medpro_http_format_telem_json(const MedProTelem *t, char *out, size_t cap);

/**
 * @brief Formats a `MedProMem` peek response into compact JSON for REST and SSE responses.
 *
 * Preconditions: m != NULL, out != NULL, cap > 0.
 */
void medpro_http_format_mem_json(const MedProMem *m, char *out, size_t cap);

/**
 * @brief Formats a console plain-text log line into compact escaped JSON (`{"line":"..."}`).
 *
 * Preconditions: line != NULL, out != NULL, cap > 0.
 */
void medpro_http_format_log_json(const char *line, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* MEDPRO_HTTP_UI_H */
