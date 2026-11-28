// SPDX-License-Identifier: MIT

/**
 * @file discovery.h
 * @brief Configurable zero-dependency RFC 6762/6763 mDNS/DNS-SD responder and UDP discovery beacon.
 */

#ifndef MEDPRO_DISCOVERY_H
#define MEDPRO_DISCOVERY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      mdns_sock;
    int      udp_sock;
    int      mdns_enabled;
    uint16_t http_port;
    uint16_t osc_port;
    uint16_t discover_port;
    uint32_t adv_ipv4_net; /* Big-endian IPv4 address advertised in A/UDP responses */
    char     service_type[48];
    char     instance_name[64];
    char     host_label[64];
} MedProDiscoveryCtx;

typedef struct {
    int      connected;
    int      mock_mode;
    int      auth_required;
    uint8_t  device_id;
    char     osc_prefix[48];
    char     device_name[48];
} MedProDiscoveryStatus;

/**
 * @brief Opens the mDNS (`224.0.0.251:5353`) and UDP beacon sockets and announces services.
 *
 * Preconditions: ctx != NULL.
 * @param ctx           Discovery context.
 * @param bind_ip       IPv4 bind address (`"0.0.0.0"` or LAN IP).
 * @param service_type  DNS-SD service type (default `"_sega-medpro._tcp"` if NULL/empty).
 * @param instance_name Human-readable DNS-SD instance label (default `"sega-medpro-<host>"`).
 * @param http_port     Advertised HTTP dashboard/REST port.
 * @param osc_port      Advertised OSC UDP port.
 * @param discover_port UDP beacon port (`0` disables UDP beacon, default `32032`).
 * @param enable_mdns   Non-zero to join mDNS multicast group (falls back gracefully on permission error).
 * @return 0 on success, -1 on fatal UDP bind failure.
 */
int medpro_discovery_open(MedProDiscoveryCtx *ctx, const char *bind_ip, const char *service_type,
                          const char *instance_name, uint16_t http_port, uint16_t osc_port,
                          uint16_t discover_port, int enable_mdns);

/**
 * @brief Sends mDNS TTL=0 goodbye packets (when enabled) and closes discovery sockets.
 *
 * Preconditions: ctx != NULL.
 * @param ctx Discovery context.
 */
void medpro_discovery_close(MedProDiscoveryCtx *ctx);

/**
 * @brief Sends unsolicited mDNS DNS-SD announcement packets for service_type and `_osc._udp`.
 *
 * Preconditions: ctx != NULL.
 * @param ctx     Discovery context.
 * @param ttl_sec Record TTL (`0` announces goodbye).
 */
void medpro_discovery_announce(MedProDiscoveryCtx *ctx, uint32_t ttl_sec);

/**
 * @brief Processes pending mDNS queries and `SEGA_MEDPRO_DISCOVER` UDP discovery probes.
 *
 * Preconditions: ctx != NULL.
 * @param ctx    Discovery context.
 * @param status Live bridge status metadata included in UDP discovery JSON replies.
 */
void medpro_discovery_poll(MedProDiscoveryCtx *ctx, const MedProDiscoveryStatus *status);

/**
 * @brief Encodes an RFC 6762/6763 DNS-SD response packet containing PTR, SRV, TXT, and A records.
 *
 * Preconditions: ctx != NULL, out != NULL.
 * @param ctx     Discovery context.
 * @param out     Output DNS wire buffer.
 * @param cap     Output capacity in bytes.
 * @param ttl_sec Record TTL (`0` for goodbye).
 * @return Encoded packet byte length, or 0 on overflow.
 */
size_t medpro_discovery_build_mdns_packet(const MedProDiscoveryCtx *ctx, uint8_t *out, size_t cap,
                                          uint32_t ttl_sec);

#ifdef __cplusplus
}
#endif

#endif /* MEDPRO_DISCOVERY_H */
