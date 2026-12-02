/* IPv4 networking: Ethernet, ARP, ICMP, UDP and a small TCP client. */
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
} fnet_info_t;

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

/* TCP client sockets. A handle is positive; 0 is invalid. */
int finte_net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);
int finte_net_tcp_send(int fd, const void *buf, size_t len,
                       uint32_t timeout_ms);
int finte_net_tcp_recv(int fd, void *buf, size_t len, uint32_t timeout_ms);
void finte_net_tcp_close(int fd);

/* Shell command: net [info|config|arp|ping|test] ... */
void finte_net_command(int argc, char **argv);

#endif /* FINTE_NET_H */
