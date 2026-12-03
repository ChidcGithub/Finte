/* IPv4 networking: Ethernet, ARP, ICMP, UDP and small TCP client/server. */
#ifndef FINTE_NET_H
#define FINTE_NET_H

#include "finte/base.h"

#define FNET_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define FNET_MTU 1500u
#define FNET_IP6_LEN 16u

typedef struct fnet_peer {
    uint8_t family; /* AF_INET (2) or AF_INET6 (10) */
    uint16_t port;
    uint32_t scope;
    union {
        uint32_t v4;
        uint8_t v6[FNET_IP6_LEN];
    } addr;
} fnet_peer_t;

typedef struct fnet_info {
    int present;
    uint8_t mac[6];
    uint32_t ip;
    uint32_t mask;
    uint32_t gateway;
    uint32_t dns[2];
    uint8_t dns_count;
    uint8_t dhcp;
    uint32_t lease_secs;
    uint8_t ip6[FNET_IP6_LEN]; /* link-local address derived from the MAC */
    uint8_t ip6_prefix;        /* link-local prefix length, normally 64 */
} fnet_info_t;

typedef struct fnet_dhcp_lease {
    uint32_t ip;
    uint32_t mask;
    uint32_t gateway;
    uint32_t server;
    uint32_t dns[2];
    uint8_t dns_count;
    uint32_t lease_secs;
} fnet_dhcp_lease_t;

typedef struct fnet_hw {
    uint8_t mac[6];
    int (*send)(const void *frame, size_t len);
    int (*recv)(void *frame, size_t max);
} fnet_hw_t;

/* Platform probe; the x86 build provides the PCnet implementation and other
 * builds fall back to the weak stub in net.c. */
int fnet_hw_init(fnet_hw_t *hw);

int finte_net_init(void);
int finte_net_ready(void);
const fnet_info_t *finte_net_info(void);
void finte_net_poll(void);

/* Configure the static address. Returns 0 on success. */
int finte_net_config(uint32_t ip, uint32_t mask, uint32_t gateway);

/* Resolve an IPv4 address to a MAC. Returns 0 on success. */
int finte_net_arp(uint32_t ip, uint8_t mac[6], uint32_t timeout_ms);
int finte_net_ping(uint32_t ip, uint32_t timeout_ms);

/* DHCP client and DNS resolver. */
int finte_net_dhcp(uint32_t timeout_ms);
int finte_net_resolve(const char *name, uint32_t *ip, uint32_t timeout_ms);
int finte_net_set_dns(uint32_t dns);

/* UDP sockets. Handles are positive; 0 is invalid. A timeout of 0 polls. */
int finte_net_udp_open(void);
int finte_net_udp_open6(void);
int finte_net_udp_bind(int fd, uint16_t port);
int finte_net_udp_connect(int fd, uint32_t ip, uint16_t port);
int finte_net_udp_connect6(int fd, const uint8_t ip6[FNET_IP6_LEN],
                           uint16_t port);
int finte_net_udp_send(int fd, uint32_t ip, uint16_t port,
                       const void *buf, size_t len);
int finte_net_udp_send6(int fd, const uint8_t ip6[FNET_IP6_LEN],
                        uint16_t port, const void *buf, size_t len);
int finte_net_udp_recv(int fd, void *buf, size_t len, fnet_peer_t *src,
                       uint32_t timeout_ms);
int finte_net_udp_readable(int fd);
int finte_net_udp_nonblock(int fd, int on);
void finte_net_udp_close(int fd);

/* Pure packet helpers, also exercised by the host tests. */
int fnet_dhcp_parse(const uint8_t *p, size_t len, uint32_t xid,
                    uint8_t want, fnet_dhcp_lease_t *out);
int fnet_dns_build_query(const char *name, uint16_t id, uint8_t *buf,
                         size_t cap);
int fnet_dns_parse(const uint8_t *p, size_t len, uint16_t id, uint32_t *ip);

/* IPv6 addressing and NDP packet helpers (also used by host tests). */
int fnet_ip6_from_mac(const uint8_t mac[6], uint8_t out[FNET_IP6_LEN]);
int fnet_ip6_is_loopback(const uint8_t a[FNET_IP6_LEN]);
int fnet_ip6_is_unspecified(const uint8_t a[FNET_IP6_LEN]);
int fnet_ip6_equal(const uint8_t a[FNET_IP6_LEN],
                   const uint8_t b[FNET_IP6_LEN]);
int fnet_ip6_solicited_node(const uint8_t target[FNET_IP6_LEN],
                            uint8_t out[FNET_IP6_LEN]);
int fnet_ndp_build_ns(const uint8_t src[FNET_IP6_LEN],
                      const uint8_t target[FNET_IP6_LEN],
                      const uint8_t mac[6], uint8_t *buf, size_t cap);
int fnet_ndp_build_na(const uint8_t src[FNET_IP6_LEN],
                      const uint8_t dst[FNET_IP6_LEN],
                      const uint8_t target[FNET_IP6_LEN],
                      const uint8_t mac[6], uint8_t *buf, size_t cap);
int fnet_ndp_parse_na(const uint8_t *p, size_t len,
                      uint8_t target[FNET_IP6_LEN], uint8_t mac[6]);

/* TCP client and server sockets. A handle is positive; 0 is invalid. */
int finte_net_tcp_open(void);
int finte_net_tcp_open6(void);
int finte_net_tcp_bind(int fd, uint32_t ip, uint16_t port);
int finte_net_tcp_bind6(int fd, const uint8_t ip6[FNET_IP6_LEN],
                        uint16_t port);
int finte_net_tcp_listen(int fd, int backlog);
int finte_net_tcp_accept(int fd, fnet_peer_t *peer, uint32_t timeout_ms);
int finte_net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);
int finte_net_tcp_connect6(const uint8_t ip6[FNET_IP6_LEN], uint16_t port,
                           uint32_t timeout_ms);
int finte_net_tcp_send(int fd, const void *buf, size_t len,
                       uint32_t timeout_ms);
int finte_net_tcp_recv(int fd, void *buf, size_t len, uint32_t timeout_ms);
int finte_net_tcp_readable(int fd);
void finte_net_tcp_close(int fd);

/* Shell command: net [info|config|arp|ping|test] ... */
void finte_net_command(int argc, char **argv);

#endif /* FINTE_NET_H */
