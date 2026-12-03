/* IPv4 networking: Ethernet, ARP, ICMP, UDP and small TCP client/server. */
#ifndef FINTE_NET_H
#define FINTE_NET_H

#include "finte/base.h"

#define FNET_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define FNET_MTU 1500u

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
int finte_net_udp_bind(int fd, uint16_t port);
int finte_net_udp_connect(int fd, uint32_t ip, uint16_t port);
int finte_net_udp_send(int fd, uint32_t ip, uint16_t port,
                       const void *buf, size_t len);
int finte_net_udp_recv(int fd, void *buf, size_t len, uint32_t *src_ip,
                       uint16_t *src_port, uint32_t timeout_ms);
int finte_net_udp_readable(int fd);
int finte_net_udp_nonblock(int fd, int on);
void finte_net_udp_close(int fd);

/* Pure packet helpers, also exercised by the host tests. */
int fnet_dhcp_parse(const uint8_t *p, size_t len, uint32_t xid,
                    uint8_t want, fnet_dhcp_lease_t *out);
int fnet_dns_build_query(const char *name, uint16_t id, uint8_t *buf,
                         size_t cap);
int fnet_dns_parse(const uint8_t *p, size_t len, uint16_t id, uint32_t *ip);

/* TCP client and server sockets. A handle is positive; 0 is invalid. */
int finte_net_tcp_open(void);
int finte_net_tcp_bind(int fd, uint32_t ip, uint16_t port);
int finte_net_tcp_listen(int fd, int backlog);
int finte_net_tcp_accept(int fd, uint32_t *ip, uint16_t *port,
                         uint32_t timeout_ms);
int finte_net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);
int finte_net_tcp_send(int fd, const void *buf, size_t len,
                       uint32_t timeout_ms);
int finte_net_tcp_recv(int fd, void *buf, size_t len, uint32_t timeout_ms);
int finte_net_tcp_readable(int fd);
void finte_net_tcp_close(int fd);

/* Shell command: net [info|config|arp|ping|test] ... */
void finte_net_command(int argc, char **argv);

#endif /* FINTE_NET_H */
