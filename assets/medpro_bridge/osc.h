// SPDX-License-Identifier: MIT

/**
 * @file osc.h
 * @brief Configurable bidirectional OSC 1.0 over UDP transport and telemetry/command mapper.
 */

#ifndef MEDPRO_OSC_H
#define MEDPRO_OSC_H

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include "edio_wire.h"
#include "edlink_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MEDPRO_OSC_MAX_SUBS     16u
#define MEDPRO_OSC_MAX_ARGS     16u
#define MEDPRO_OSC_DEFAULT_TTL  60u

typedef struct {
    int                in_use;
    int                pinned;
    struct sockaddr_in addr;
    uint64_t           expire_ms;
} MedProOscSubscriber;

typedef struct {
    char     type;
    int32_t  i;
    float    f;
    char     s[128];
} MedProOscArg;

typedef struct {
    char         address[128];
    int          argc;
    MedProOscArg args[MEDPRO_OSC_MAX_ARGS];
} MedProOscMsg;

typedef struct {
    int                 sock;
    uint16_t            port;
    char                prefix[48];
    MedProOscSubscriber subs[MEDPRO_OSC_MAX_SUBS];
} MedProOscCtx;

/**
 * @brief Callback invoked for each decoded OSC message received by medpro_osc_poll_rx().
 */
typedef void (*MedProOscCmdHandler)(const MedProOscMsg *msg, const struct sockaddr_in *src, void *ctx);

/**
 * @brief Encodes a single OSC 1.0 message into a 4-byte aligned packet buffer.
 *
 * Supports typetags `'i'`, `'f'`, `'s'`, `'T'`, `'F'`.
 *
 * Preconditions: msg != NULL, out != NULL.
 * @param msg Message address and argument array.
 * @param out Destination buffer.
 * @param cap Capacity of out in bytes.
 * @return Encoded byte count, or 0 on overflow/invalid message.
 */
size_t medpro_osc_encode_msg(const MedProOscMsg *msg, uint8_t *out, size_t cap);

/**
 * @brief Decodes a single OSC 1.0 message packet.
 *
 * Preconditions: buf != NULL, out != NULL.
 * @param buf Raw UDP packet bytes.
 * @param len Packet byte length (multiple of 4).
 * @param out Destination decoded message.
 * @return 0 on success, -1 on malformed packet.
 */
int medpro_osc_decode_msg(const uint8_t *buf, size_t len, MedProOscMsg *out);

/**
 * @brief Begins an OSC 1.0 `#bundle` packet (16-byte header + immediate timetag).
 *
 * Preconditions: out != NULL, cap >= 16.
 * @return Initial byte offset (16), or 0 on error.
 */
size_t medpro_osc_bundle_begin(uint8_t *out, size_t cap);

/**
 * @brief Appends an encoded OSC message element to an in-progress `#bundle`.
 *
 * Preconditions: out != NULL, msg != NULL.
 * @param out Bundle buffer.
 * @param cap Capacity of out in bytes.
 * @param pos Current byte offset in out.
 * @param msg Message to encode and append.
 * @return Updated byte offset, or 0 on overflow.
 */
size_t medpro_osc_bundle_add(uint8_t *out, size_t cap, size_t pos, const MedProOscMsg *msg);

/**
 * @brief Opens and binds the non-blocking OSC UDP socket with configurable address prefix.
 *
 * Preconditions: osc != NULL.
 * @param osc     OSC context.
 * @param bind_ip IPv4 bind address (`"0.0.0.0"` or `"127.0.0.1"`).
 * @param port    UDP listen port (`0` for ephemeral).
 * @param prefix  OSC path namespace prefix (e.g. `"/sega"`; defaults to `"/sega"` if NULL/empty).
 * @return 0 on success, -1 on socket/bind error.
 */
int medpro_osc_open(MedProOscCtx *osc, const char *bind_ip, uint16_t port, const char *prefix);

/**
 * @brief Closes the OSC UDP socket and clears active subscribers.
 *
 * Preconditions: osc != NULL.
 * @param osc OSC context.
 */
void medpro_osc_close(MedProOscCtx *osc);

/**
 * @brief Registers or refreshes an OSC subscriber endpoint.
 *
 * Preconditions: osc != NULL, addr != NULL.
 * @param osc     OSC context.
 * @param addr    Target IPv4 endpoint.
 * @param pinned  Non-zero for static `--osc-target` subscribers that never expire.
 * @param now_ms  Current monotonic time in milliseconds.
 * @param ttl_sec Dynamic lease duration in seconds (`0` defaults to `MEDPRO_OSC_DEFAULT_TTL`).
 * @return 0 on success, -1 if subscriber table is full.
 */
int medpro_osc_add_sub(MedProOscCtx *osc, const struct sockaddr_in *addr, int pinned,
                       uint64_t now_ms, uint32_t ttl_sec);

/**
 * @brief Removes an OSC subscriber matching IPv4 address and port.
 *
 * Preconditions: osc != NULL, addr != NULL.
 */
void medpro_osc_remove_sub(MedProOscCtx *osc, const struct sockaddr_in *addr);

/**
 * @brief Expires dynamic subscribers whose lease timestamp has passed.
 *
 * Preconditions: osc != NULL.
 */
void medpro_osc_prune_subs(MedProOscCtx *osc, uint64_t now_ms);

/**
 * @brief Reads and dispatches all pending inbound OSC packets and bundles on `osc->sock`.
 *
 * Preconditions: osc != NULL, osc->sock >= 0.
 * @return Count of decoded messages processed.
 */
int medpro_osc_poll_rx(MedProOscCtx *osc, uint64_t now_ms, MedProOscCmdHandler cb, void *ctx);

/**
 * @brief Publishes a `MedProTelem` frame as an OSC `#bundle` (`profile/fps`, `cpu`, `phases`, `memory`, `user`).
 *
 * Preconditions: osc != NULL, t != NULL.
 */
void medpro_osc_publish_telem(MedProOscCtx *osc, const MedProTelem *t, uint64_t now_ms);

/**
 * @brief Publishes mailbox and voltage telemetry as an OSC `#bundle` (`hw/mbx`, `hw/vdc`).
 *
 * Preconditions: osc != NULL, vdc != NULL.
 */
void medpro_osc_publish_hw(MedProOscCtx *osc, uint16_t mbx, const EdVdcInfo *vdc,
                           int connected, uint64_t now_ms);

/**
 * @brief Publishes a decoded memory peek response on `<prefix>/mem/peek`.
 *
 * Preconditions: osc != NULL, mem != NULL.
 */
void medpro_osc_publish_mem(MedProOscCtx *osc, const MedProMem *mem, uint64_t now_ms);

/**
 * @brief Publishes a console plain-text log line on `<prefix>/log`.
 *
 * Preconditions: osc != NULL, line != NULL.
 */
void medpro_osc_publish_log(MedProOscCtx *osc, const char *line, uint64_t now_ms);

/**
 * @brief Translates an inbound `<prefix>/cmd/...` OSC message into a wire `MedProCmd` when applicable.
 *
 * Preconditions: osc != NULL, msg != NULL, out_cmd != NULL.
 * @return 1 if mapped into `out_cmd`, 0 otherwise (e.g., reset/subscribe/unknown paths).
 */
int medpro_osc_msg_to_cmd(const MedProOscCtx *osc, const MedProOscMsg *msg, MedProCmd *out_cmd);

#ifdef __cplusplus
}
#endif

#endif /* MEDPRO_OSC_H */
