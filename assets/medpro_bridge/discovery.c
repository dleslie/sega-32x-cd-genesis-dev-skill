// SPDX-License-Identifier: MIT

/**
 * @file discovery.c
 * @brief Configurable zero-dependency RFC 6762/6763 mDNS/DNS-SD responder and UDP discovery beacon.
 */

#include "discovery.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MDNS_MCAST_IP "224.0.0.251"
#define MDNS_PORT     5353u

/**
 * @brief Writes a big-endian 16-bit integer into a DNS wire buffer.
 */
static void dns_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Writes a big-endian 32-bit integer into a DNS wire buffer.
 */
static void dns_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/**
 * @brief Encodes a dot-separated DNS name into RFC 1035 label-length format.
 */
static size_t dns_put_name(uint8_t *out, size_t cap, size_t pos, const char *name)
{
    const char *p = name;
    while (*p != '\0') {
        const char *dot = strchr(p, '.');
        size_t lbl_len = dot ? (size_t)(dot - p) : strlen(p);
        /* Reject empty or oversized (>63 byte) DNS labels per RFC 1035. */
        if (lbl_len == 0u || lbl_len > 63u || pos + 1u + lbl_len >= cap) {
            return 0u;
        }
        out[pos++] = (uint8_t)lbl_len;
        memcpy(out + pos, p, lbl_len);
        pos += lbl_len;
        if (!dot) {
            break;
        }
        p = dot + 1;
    }
    if (pos >= cap) {
        return 0u;
    }
    out[pos++] = 0u;
    return pos;
}

/**
 * @brief Appends one DNS resource record (`PTR=12`, `SRV=33`, `TXT=16`, `A=1`) into out.
 */
static size_t dns_put_rr(uint8_t *out, size_t cap, size_t pos, const char *owner,
                         uint16_t rr_type, uint16_t rr_class, uint32_t ttl,
                         const uint8_t *rdata, size_t rlen)
{
    pos = dns_put_name(out, cap, pos, owner);
    if (pos == 0u || pos + 10u + rlen > cap) {
        return 0u;
    }
    dns_wr16(out + pos, rr_type);
    dns_wr16(out + pos + 2u, rr_class);
    dns_wr32(out + pos + 4u, ttl);
    dns_wr16(out + pos + 8u, (uint16_t)rlen);
    pos += 10u;
    memcpy(out + pos, rdata, rlen);
    return pos + rlen;
}

/**
 * @brief Selects a usable non-loopback IPv4 interface address for A-record and beacon responses.
 */
static uint32_t pick_local_ipv4(const char *bind_ip)
{
    struct in_addr in;
    struct ifaddrs *ifap = NULL;
    uint32_t fallback = htonl(INADDR_LOOPBACK);

    if (bind_ip && bind_ip[0] != '\0' && strcmp(bind_ip, "0.0.0.0") != 0) {
        if (inet_pton(AF_INET, bind_ip, &in) == 1) {
            return in.s_addr;
        }
    }

    if (getifaddrs(&ifap) == 0 && ifap != NULL) {
        struct ifaddrs *it;
        for (it = ifap; it != NULL; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) {
                continue;
            }
            if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) {
                continue;
            }
            fallback = ((const struct sockaddr_in *)it->ifa_addr)->sin_addr.s_addr;
            break;
        }
        freeifaddrs(ifap);
    }
    return fallback;
}

size_t medpro_discovery_build_mdns_packet(const MedProDiscoveryCtx *ctx, uint8_t *out, size_t cap,
                                          uint32_t ttl_sec)
{
    char svc_fqdn[96];
    char http_inst[160];
    char osc_inst[160];
    char host_fqdn[96];
    char txt_kv[128];
    uint8_t rdata[256];
    size_t rlen;
    size_t pos;

    if (!ctx || !out || cap < 64u) {
        return 0u;
    }

    snprintf(svc_fqdn, sizeof(svc_fqdn), "%.47s.local", ctx->service_type);
    snprintf(http_inst, sizeof(http_inst), "%.63s.%.72s", ctx->instance_name, svc_fqdn);
    snprintf(osc_inst, sizeof(osc_inst), "%.63s._osc._udp.local", ctx->instance_name);
    snprintf(host_fqdn, sizeof(host_fqdn), "%.63s.local", ctx->host_label);

    memset(out, 0, 12u);
    dns_wr16(out + 2u, 0x8400u); /* Authoritative DNS-SD multicast response */
    dns_wr16(out + 6u, 9u);      /* 9 answers: meta-PTR x2, instance PTR x2, SRV x2, TXT x2, A x1 */
    pos = 12u;

    rlen = dns_put_name(rdata, sizeof(rdata), 0u, svc_fqdn);
    pos = dns_put_rr(out, cap, pos, "_services._dns-sd._udp.local", 12u, 0x0001u, ttl_sec, rdata, rlen);
    rlen = dns_put_name(rdata, sizeof(rdata), 0u, "_osc._udp.local");
    pos = dns_put_rr(out, cap, pos, "_services._dns-sd._udp.local", 12u, 0x0001u, ttl_sec, rdata, rlen);

    rlen = dns_put_name(rdata, sizeof(rdata), 0u, http_inst);
    pos = dns_put_rr(out, cap, pos, svc_fqdn, 12u, 0x0001u, ttl_sec, rdata, rlen);
    rlen = dns_put_name(rdata, sizeof(rdata), 0u, osc_inst);
    pos = dns_put_rr(out, cap, pos, "_osc._udp.local", 12u, 0x0001u, ttl_sec, rdata, rlen);

    dns_wr16(rdata + 0u, 0u);
    dns_wr16(rdata + 2u, 0u);
    dns_wr16(rdata + 4u, ctx->http_port);
    rlen = dns_put_name(rdata, sizeof(rdata), 6u, host_fqdn);
    pos = dns_put_rr(out, cap, pos, http_inst, 33u, 0x8001u, ttl_sec, rdata, rlen);

    dns_wr16(rdata + 0u, 0u);
    dns_wr16(rdata + 2u, 0u);
    dns_wr16(rdata + 4u, ctx->osc_port);
    rlen = dns_put_name(rdata, sizeof(rdata), 6u, host_fqdn);
    pos = dns_put_rr(out, cap, pos, osc_inst, 33u, 0x8001u, ttl_sec, rdata, rlen);

    /* TXT RR uses Pascal length-prefixed key=value strings (max 250 bytes per chunk). */
    snprintf(txt_kv, sizeof(txt_kv), "proto=medpro-edio-v1 osc=%u http=%u",
             (unsigned)ctx->osc_port, (unsigned)ctx->http_port);
    rlen = strlen(txt_kv);
    if (rlen > 250u) {
        rlen = 250u;
    }
    rdata[0] = (uint8_t)rlen;
    memcpy(rdata + 1u, txt_kv, rlen);
    pos = dns_put_rr(out, cap, pos, http_inst, 16u, 0x8001u, ttl_sec, rdata, rlen + 1u);
    pos = dns_put_rr(out, cap, pos, osc_inst, 16u, 0x8001u, ttl_sec, rdata, rlen + 1u);

    memcpy(rdata, &ctx->adv_ipv4_net, 4u);
    pos = dns_put_rr(out, cap, pos, host_fqdn, 1u, 0x8001u, ttl_sec, rdata, 4u);
    return pos;
}

int medpro_discovery_open(MedProDiscoveryCtx *ctx, const char *bind_ip, const char *service_type,
                          const char *instance_name, uint16_t http_port, uint16_t osc_port,
                          uint16_t discover_port, int enable_mdns)
{
    char host[64];
    char *dot;
    int yes = 1;

    if (!ctx) {
        return -1;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->mdns_sock = -1;
    ctx->udp_sock = -1;
    ctx->http_port = http_port;
    ctx->osc_port = osc_port;
    ctx->discover_port = discover_port;
    ctx->adv_ipv4_net = pick_local_ipv4(bind_ip);

    if (service_type && service_type[0] != '\0') {
        snprintf(ctx->service_type, sizeof(ctx->service_type), "%.47s", service_type);
    } else {
        snprintf(ctx->service_type, sizeof(ctx->service_type), "_sega-medpro._tcp");
    }

    if (gethostname(host, sizeof(host)) != 0 || host[0] == '\0') {
        snprintf(ctx->host_label, sizeof(ctx->host_label), "sega-medpro-sbc");
    } else {
        host[sizeof(host) - 1u] = '\0';
        dot = strchr(host, '.');
        if (dot) {
            *dot = '\0';
        }
        snprintf(ctx->host_label, sizeof(ctx->host_label), "%.63s", host);
    }

    if (instance_name && instance_name[0] != '\0') {
        snprintf(ctx->instance_name, sizeof(ctx->instance_name), "%.63s", instance_name);
    } else {
        snprintf(ctx->instance_name, sizeof(ctx->instance_name), "sega-medpro-%.48s", ctx->host_label);
    }

    if (discover_port > 0u) {
        struct sockaddr_in sa;
        socklen_t slen = (socklen_t)sizeof(sa);
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        int flags;
        if (fd < 0) {
            return -1;
        }
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(discover_port);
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
            ctx->discover_port = ntohs(sa.sin_port);
        }
        flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
        ctx->udp_sock = fd;
    }

    if (enable_mdns) {
        struct sockaddr_in sa;
        struct ip_mreq mreq;
        unsigned char ttl = 255u;
        unsigned char loop = 1u;
        int flags;
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd >= 0) {
            (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_REUSEPORT
            (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#endif
            memset(&sa, 0, sizeof(sa));
            sa.sin_family = AF_INET;
            sa.sin_port = htons(MDNS_PORT);
            sa.sin_addr.s_addr = htonl(INADDR_ANY);
            memset(&mreq, 0, sizeof(mreq));
            mreq.imr_multiaddr.s_addr = inet_addr(MDNS_MCAST_IP);
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0 &&
                setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) == 0) {
                (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
                (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
                flags = fcntl(fd, F_GETFL, 0);
                if (flags >= 0) {
                    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
                }
                ctx->mdns_sock = fd;
                ctx->mdns_enabled = 1;
                medpro_discovery_announce(ctx, 120u);
            } else {
                close(fd);
            }
        }
    }
    return 0;
}

void medpro_discovery_announce(MedProDiscoveryCtx *ctx, uint32_t ttl_sec)
{
    uint8_t pkt[1400];
    size_t len;
    struct sockaddr_in dst;

    if (!ctx || !ctx->mdns_enabled || ctx->mdns_sock < 0) {
        return;
    }
    len = medpro_discovery_build_mdns_packet(ctx, pkt, sizeof(pkt), ttl_sec);
    if (len == 0u) {
        return;
    }
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(MDNS_PORT);
    dst.sin_addr.s_addr = inet_addr(MDNS_MCAST_IP);
    (void)sendto(ctx->mdns_sock, pkt, len, 0, (const struct sockaddr *)&dst, (socklen_t)sizeof(dst));
}

void medpro_discovery_close(MedProDiscoveryCtx *ctx)
{
    if (!ctx) {
        return;
    }
    if (ctx->mdns_enabled && ctx->mdns_sock >= 0) {
        medpro_discovery_announce(ctx, 0u);
    }
    if (ctx->mdns_sock >= 0) {
        close(ctx->mdns_sock);
        ctx->mdns_sock = -1;
    }
    if (ctx->udp_sock >= 0) {
        close(ctx->udp_sock);
        ctx->udp_sock = -1;
    }
    ctx->mdns_enabled = 0;
}

/**
 * @brief Checks if an incoming DNS query contains any label matching our advertised services or host.
 */
static int mdns_packet_matches_interest(const uint8_t *buf, size_t len, const MedProDiscoveryCtx *ctx)
{
    const char *dot = strchr(ctx->service_type, '.');
    size_t svc_lbl_len = dot ? (size_t)(dot - ctx->service_type) : strlen(ctx->service_type);
    size_t host_len = strlen(ctx->host_label);
    size_t i;

    /* Ignore DNS responses (QR bit 0x80 at byte 2) and malformed short headers. */
    if (len < 12u || (buf[2] & 0x80u) != 0u) {
        return 0;
    }
    for (i = 12u; i < len; ++i) {
        if ((svc_lbl_len > 0u && i + svc_lbl_len <= len && memcmp(buf + i, ctx->service_type, svc_lbl_len) == 0) ||
            (i + 4u <= len && memcmp(buf + i, "_osc", 4u) == 0) ||
            (i + 9u <= len && memcmp(buf + i, "_services", 9u) == 0) ||
            (host_len > 0u && i + host_len <= len && memcmp(buf + i, ctx->host_label, host_len) == 0)) {
            return 1;
        }
    }
    return 0;
}

void medpro_discovery_poll(MedProDiscoveryCtx *ctx, const MedProDiscoveryStatus *status)
{
    uint8_t buf[1024];

    if (!ctx) {
        return;
    }

    if (ctx->udp_sock >= 0) {
        for (;;) {
            struct sockaddr_in src;
            socklen_t slen = (socklen_t)sizeof(src);
            ssize_t n = recvfrom(ctx->udp_sock, buf, sizeof(buf) - 1u, 0,
                                 (struct sockaddr *)&src, &slen);
            if (n <= 0) {
                break;
            }
            buf[n] = '\0';
            if (strncmp((const char *)buf, "SEGA_MEDPRO_DISCOVER", 20) == 0) {
                char reply[512];
                char ip_str[INET_ADDRSTRLEN];
                struct in_addr in;
                in.s_addr = ctx->adv_ipv4_net;
                if (!inet_ntop(AF_INET, &in, ip_str, sizeof(ip_str))) {
                    snprintf(ip_str, sizeof(ip_str), "127.0.0.1");
                }
                snprintf(reply, sizeof(reply),
                         "{\"service\":\"medpro-bridge\",\"service_type\":\"%.47s\","
                         "\"name\":\"%.63s\",\"host\":\"%.63s.local\","
                         "\"ip\":\"%s\",\"http_port\":%u,\"osc_port\":%u,"
                         "\"osc_prefix\":\"%.47s\",\"connected\":%s,\"mock\":%s,"
                         "\"auth_required\":%s,\"device_id\":\"0x%02X\",\"device\":\"%.47s\"}\n",
                         ctx->service_type, ctx->instance_name, ctx->host_label, ip_str,
                         (unsigned)ctx->http_port, (unsigned)ctx->osc_port,
                         (status && status->osc_prefix[0]) ? status->osc_prefix : "/sega",
                         (status && status->connected) ? "true" : "false",
                         (status && status->mock_mode) ? "true" : "false",
                         (status && status->auth_required) ? "true" : "false",
                         (unsigned)(status ? status->device_id : 0u),
                         (status && status->device_name[0]) ? status->device_name : "disconnected");
                (void)sendto(ctx->udp_sock, reply, strlen(reply), 0,
                             (const struct sockaddr *)&src, slen);
            }
        }
    }

    if (ctx->mdns_enabled && ctx->mdns_sock >= 0) {
        for (;;) {
            struct sockaddr_in src;
            socklen_t slen = (socklen_t)sizeof(src);
            ssize_t n = recvfrom(ctx->mdns_sock, buf, sizeof(buf), 0,
                                 (struct sockaddr *)&src, &slen);
            if (n <= 0) {
                break;
            }
            if (mdns_packet_matches_interest(buf, (size_t)n, ctx)) {
                medpro_discovery_announce(ctx, 120u);
            }
        }
    }
}
