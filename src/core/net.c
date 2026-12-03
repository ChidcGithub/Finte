/* IPv4 networking: Ethernet, ARP, ICMP, UDP and a small TCP client.
 *
 * The hardware layer is a frame device: fnet_hw_init() fills a MAC address
 * and send/recv callbacks. The x86 PCnet driver provides the strong symbol;
 * other platforms link the weak stub below. All protocol work is polled. */
#include "finte/net.h"
#include "finte/hal.h"

#define ETH_ARP 0x0806u
#define ETH_IP 0x0800u
#define ETH_IP6 0x86DDu
#define IP_ICMP 1u
#define IP_TCP 6u
#define IP_UDP 17u
#define IP6_ICMPV6 58u
#define IP6_HDR 40u
#define NDP_ENTRIES 8u

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u

#define ARP_ENTRIES 8u
#define TCP_SOCKS 4u
#define TCP_RX_MAX 4096u
#define NET_LOOPBACK 0x7F000001u

#define DHCP_CLIENT_PORT 68u
#define DHCP_SERVER_PORT 67u
#define DHCP_MAGIC 0x63825363u
#define DHCP_MSG_OFFER 2u
#define DHCP_MSG_ACK 5u
#define DHCP_TX_MIN 300u
#define DHCP_RX_MAX 600u
#define DNS_PORT 53u
#define DNS_RX_MAX 512u
#define UDP_SOCKS 4u
#define UDP_QUEUE 4u
#define UDP_DGRAM_MAX 512u

typedef struct arp_entry {
    int used;
    uint32_t ip;
    uint8_t mac[6];
    uint64_t seen;
} arp_entry_t;

typedef struct tcp_sock {
    int used;
    int state;
    int reset;
    int fin;
    int listening;
    int backlog;
    uint32_t parent; /* listener handle while a passive child is pending */
    uint8_t family;  /* 4 or 6 */
    uint32_t rip;
    uint32_t laddr;
    uint8_t rip6[FNET_IP6_LEN];
    uint8_t laddr6[FNET_IP6_LEN];
    uint16_t lport;
    uint16_t rport;
    uint32_t snd_nxt;
    uint32_t snd_una;
    uint32_t rcv_nxt;
    uint16_t snd_wnd;
    uint8_t rx[TCP_RX_MAX];
    uint32_t rxlen;
    uint32_t rxoff;
} tcp_sock_t;

/* One pending UDP receive. DHCP and DNS run one transaction at a time, so a
 * single waiter keeps the stack allocation-free. */
typedef struct udp_wait {
    int active;
    int done;
    uint16_t lport;
    uint8_t *buf;
    size_t cap;
    size_t len;
    uint32_t src_ip;
    uint16_t src_port;
} udp_wait_t;

typedef struct udp_dgram {
    uint8_t family;
    uint32_t src_ip;
    uint8_t src_ip6[FNET_IP6_LEN];
    uint16_t src_port;
    uint16_t len;
    uint8_t data[UDP_DGRAM_MAX];
} udp_dgram_t;

typedef struct udp_sock {
    int used;
    int connected;
    int nonblock;
    uint8_t family;
    uint16_t lport;
    uint32_t peer_ip;
    uint8_t peer_ip6[FNET_IP6_LEN];
    uint16_t peer_port;
    uint8_t head;
    uint8_t tail;
    udp_dgram_t rx[UDP_QUEUE];
} udp_sock_t;

enum {
    TCP_CLOSED = 0,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RCVD,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT,
    TCP_CLOSE_WAIT,
    TCP_LAST_ACK
};

static fnet_hw_t g_hw;
static fnet_info_t g_info;
static int g_up;
static int g_poll_depth;
static arp_entry_t g_arp[ARP_ENTRIES];
typedef struct ndp_entry {
    int used;
    uint8_t ip[FNET_IP6_LEN];
    uint8_t mac[6];
    uint64_t seen;
} ndp_entry_t;
static ndp_entry_t g_ndp[NDP_ENTRIES];
static tcp_sock_t g_tcp[TCP_SOCKS];
static uint16_t g_next_port = 49152;
static uint32_t g_ip_id = 1;
static uint32_t g_iss = 0x12340000;
static uint32_t g_ping_id;
static uint32_t g_ping_seq;
static int g_ping_reply;
static udp_wait_t g_udp_wait;
static udp_sock_t g_udp[UDP_SOCKS];

#if defined(_WIN32)
int fnet_hw_init(fnet_hw_t *hw)
{
    (void)hw;
    return -1;
}
#else
__attribute__((weak)) int fnet_hw_init(fnet_hw_t *hw)
{
    (void)hw;
    return -1;
}
#endif

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint64_t ms_cycles(uint32_t ms)
{
    uint64_t cps = hal_cycles_per_sec();
    if (cps == 0) {
        cps = 1000000000ull;
    }
    return (cps / 1000ull) * ms;
}

static void net_print(const char *s)
{
    hal_console_write(s, finte_strlen(s));
}

static uint32_t csum_add(uint32_t sum, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len > 1) {
        sum += ((uint32_t)p[0] << 8) | p[1];
        p += 2;
        len -= 2;
    }
    if (len) {
        sum += (uint32_t)p[0] << 8;
    }
    return sum;
}

static uint16_t csum_finish(uint32_t sum)
{
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)~sum;
}

int fnet_ip6_from_mac(const uint8_t mac[6], uint8_t out[FNET_IP6_LEN])
{
    if (!mac || !out) {
        return FINTE_ERR_INVAL;
    }
    finte_memset(out, 0, FNET_IP6_LEN);
    out[0] = 0xFE;
    out[1] = 0x80;
    out[8] = (uint8_t)(mac[0] ^ 0x02u);
    out[9] = mac[1];
    out[10] = mac[2];
    out[11] = 0xFF;
    out[12] = 0xFE;
    out[13] = mac[3];
    out[14] = mac[4];
    out[15] = mac[5];
    return 0;
}

int fnet_ip6_is_loopback(const uint8_t a[FNET_IP6_LEN])
{
    if (!a) {
        return 0;
    }
    for (uint32_t i = 0; i < FNET_IP6_LEN - 1u; i++) {
        if (a[i]) {
            return 0;
        }
    }
    return a[15] == 1;
}

int fnet_ip6_is_unspecified(const uint8_t a[FNET_IP6_LEN])
{
    if (!a) {
        return 0;
    }
    for (uint32_t i = 0; i < FNET_IP6_LEN; i++) {
        if (a[i]) {
            return 0;
        }
    }
    return 1;
}

int fnet_ip6_equal(const uint8_t a[FNET_IP6_LEN],
                   const uint8_t b[FNET_IP6_LEN])
{
    return a && b && finte_memcmp(a, b, FNET_IP6_LEN) == 0;
}

static int ip6_multicast(const uint8_t a[FNET_IP6_LEN])
{
    return a && a[0] == 0xFF;
}

int fnet_ip6_solicited_node(const uint8_t target[FNET_IP6_LEN],
                            uint8_t out[FNET_IP6_LEN])
{
    if (!target || !out) {
        return FINTE_ERR_INVAL;
    }
    finte_memset(out, 0, FNET_IP6_LEN);
    out[0] = 0xFF;
    out[1] = 0x02;
    out[11] = 0x01;
    out[12] = 0xFF;
    out[13] = target[13];
    out[14] = target[14];
    out[15] = target[15];
    return 0;
}

static uint8_t *ip6_copy(uint8_t *dst, const uint8_t src[FNET_IP6_LEN])
{
    finte_memcpy(dst, src, FNET_IP6_LEN);
    return dst + FNET_IP6_LEN;
}

static uint16_t ip6_csum(const uint8_t src[FNET_IP6_LEN],
                         const uint8_t dst[FNET_IP6_LEN], uint8_t next,
                         const uint8_t *p, size_t len)
{
    uint8_t pseudo[40];
    uint8_t *q = pseudo;
    q = ip6_copy(q, src);
    q = ip6_copy(q, dst);
    put32(q, (uint32_t)len);
    q[4] = 0;
    q[5] = 0;
    q[6] = 0;
    q[7] = next;
    uint32_t sum = csum_add(0, pseudo, sizeof(pseudo));
    sum = csum_add(sum, p, len);
    return csum_finish(sum);
}

int fnet_ndp_build_ns(const uint8_t src[FNET_IP6_LEN],
                      const uint8_t target[FNET_IP6_LEN],
                      const uint8_t mac[6], uint8_t *buf, size_t cap)
{
    if (!src || !target || !buf || cap < 32) {
        return FINTE_ERR_INVAL;
    }
    uint8_t dst[FNET_IP6_LEN];
    (void)fnet_ip6_solicited_node(target, dst);
    finte_memset(buf, 0, 32);
    buf[0] = 135; /* neighbor solicitation */
    ip6_copy(buf + 8, target);
    buf[24] = 1;  /* source link-layer address */
    buf[25] = 1;  /* eight bytes */
    if (mac) {
        finte_memcpy(buf + 26, mac, 6);
    }
    put16(buf + 2, ip6_csum(src, dst, IP6_ICMPV6, buf, 32));
    return 32;
}

int fnet_ndp_build_na(const uint8_t src[FNET_IP6_LEN],
                      const uint8_t dst[FNET_IP6_LEN],
                      const uint8_t target[FNET_IP6_LEN],
                      const uint8_t mac[6], uint8_t *buf, size_t cap)
{
    if (!src || !dst || !target || !buf || cap < 32) {
        return FINTE_ERR_INVAL;
    }
    finte_memset(buf, 0, 32);
    buf[0] = 136; /* neighbor advertisement */
    buf[4] = 0x60; /* solicited + override */
    ip6_copy(buf + 8, target);
    buf[24] = 2;  /* target link-layer address */
    buf[25] = 1;
    if (mac) {
        finte_memcpy(buf + 26, mac, 6);
    }
    put16(buf + 2, ip6_csum(src, dst, IP6_ICMPV6, buf, 32));
    return 32;
}

int fnet_ndp_parse_na(const uint8_t *p, size_t len,
                      uint8_t target[FNET_IP6_LEN], uint8_t mac[6])
{
    if (!p || !target || len < 32 || p[0] != 136 || p[1] != 0) {
        return FINTE_ERR_INVAL;
    }
    finte_memcpy(target, p + 8, FNET_IP6_LEN);
    for (size_t off = 24; off + 8 <= len; off += (size_t)p[off + 1] * 8u) {
        if (p[off] == 2 && p[off + 1] == 1) {
            if (mac) {
                finte_memcpy(mac, p + off + 2, 6);
            }
            return 0;
        }
        if (p[off + 1] == 0) {
            break;
        }
    }
    return FINTE_ERR_NOENT;
}

int net_ip_send(uint32_t dst, uint8_t proto, const void *data, size_t len);

static int eth_send(const uint8_t *dst, uint16_t type, const void *payload,
                    size_t len)
{
    if (!g_up || len > FNET_MTU) {
        return -1;
    }
    uint8_t frame[14 + FNET_MTU];
    finte_memcpy(frame, dst, 6);
    finte_memcpy(frame + 6, g_info.mac, 6);
    put16(frame + 12, type);
    finte_memcpy(frame + 14, payload, len);
    return g_hw.send(frame, len + 14);
}

static void arp_update(uint32_t ip, const uint8_t *mac)
{
    uint64_t now = hal_cycles();
    for (uint32_t i = 0; i < ARP_ENTRIES; i++) {
        if (g_arp[i].used && g_arp[i].ip == ip) {
            finte_memcpy(g_arp[i].mac, mac, 6);
            g_arp[i].seen = now;
            return;
        }
    }
    for (uint32_t i = 0; i < ARP_ENTRIES; i++) {
        if (!g_arp[i].used) {
            g_arp[i].used = 1;
            g_arp[i].ip = ip;
            finte_memcpy(g_arp[i].mac, mac, 6);
            g_arp[i].seen = now;
            return;
        }
    }
    uint32_t victim = 0;
    for (uint32_t i = 1; i < ARP_ENTRIES; i++) {
        if (g_arp[i].seen < g_arp[victim].seen) {
            victim = i;
        }
    }
    g_arp[victim].ip = ip;
    finte_memcpy(g_arp[victim].mac, mac, 6);
    g_arp[victim].seen = now;
}

static int arp_lookup(uint32_t ip, uint8_t *mac)
{
    for (uint32_t i = 0; i < ARP_ENTRIES; i++) {
        if (g_arp[i].used && g_arp[i].ip == ip) {
            finte_memcpy(mac, g_arp[i].mac, 6);
            return 0;
        }
    }
    return -1;
}

static void ndp_update(const uint8_t ip[FNET_IP6_LEN], const uint8_t *mac)
{
    if (!ip || !mac) {
        return;
    }
    uint64_t now = hal_cycles();
    for (uint32_t i = 0; i < NDP_ENTRIES; i++) {
        if (g_ndp[i].used && fnet_ip6_equal(g_ndp[i].ip, ip)) {
            finte_memcpy(g_ndp[i].mac, mac, 6);
            g_ndp[i].seen = now;
            return;
        }
    }
    for (uint32_t i = 0; i < NDP_ENTRIES; i++) {
        if (!g_ndp[i].used) {
            g_ndp[i].used = 1;
            finte_memcpy(g_ndp[i].ip, ip, FNET_IP6_LEN);
            finte_memcpy(g_ndp[i].mac, mac, 6);
            g_ndp[i].seen = now;
            return;
        }
    }
    uint32_t victim = 0;
    for (uint32_t i = 1; i < NDP_ENTRIES; i++) {
        if (g_ndp[i].seen < g_ndp[victim].seen) {
            victim = i;
        }
    }
    g_ndp[victim].used = 1;
    finte_memcpy(g_ndp[victim].ip, ip, FNET_IP6_LEN);
    finte_memcpy(g_ndp[victim].mac, mac, 6);
    g_ndp[victim].seen = now;
}

static int ndp_lookup(const uint8_t ip[FNET_IP6_LEN], uint8_t mac[6])
{
    for (uint32_t i = 0; i < NDP_ENTRIES; i++) {
        if (g_ndp[i].used && fnet_ip6_equal(g_ndp[i].ip, ip)) {
            finte_memcpy(mac, g_ndp[i].mac, 6);
            return 0;
        }
    }
    return -1;
}

static void arp_request(uint32_t ip)
{
    uint8_t req[28];
    put16(req + 0, 1);
    put16(req + 2, ETH_IP);
    req[4] = 6;
    req[5] = 4;
    put16(req + 6, 1);
    finte_memcpy(req + 8, g_info.mac, 6);
    put32(req + 14, g_info.ip);
    finte_memset(req + 18, 0, 6);
    put32(req + 24, ip);
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    eth_send(bcast, ETH_ARP, req, sizeof(req));
}

static void arp_rx(const uint8_t *p, size_t len)
{
    if (len < 28 || be16(p) != 1 || be16(p + 2) != ETH_IP ||
        p[4] != 6 || p[5] != 4) {
        return;
    }
    uint16_t op = be16(p + 6);
    uint32_t spa = be32(p + 14);
    uint32_t tpa = be32(p + 24);
    if (spa != 0) {
        arp_update(spa, p + 8);
    }
    if (op == 1 && tpa == g_info.ip) {
        uint8_t rep[28];
        put16(rep + 0, 1);
        put16(rep + 2, ETH_IP);
        rep[4] = 6;
        rep[5] = 4;
        put16(rep + 6, 2);
        finte_memcpy(rep + 8, g_info.mac, 6);
        put32(rep + 14, g_info.ip);
        finte_memcpy(rep + 18, p + 8, 6);
        put32(rep + 24, spa);
        eth_send(p + 8, ETH_ARP, rep, sizeof(rep));
    }
}

int finte_net_init(void)
{
    if (g_up) {
        return 0;
    }
    finte_memset(&g_hw, 0, sizeof(g_hw));
    if (fnet_hw_init(&g_hw) != 0) {
        return FINTE_ERR_NOENT;
    }
    g_info.present = 1;
    finte_memcpy(g_info.mac, g_hw.mac, 6);
    (void)fnet_ip6_from_mac(g_hw.mac, g_info.ip6);
    g_info.ip6_prefix = 64;
    finte_memset(g_ndp, 0, sizeof(g_ndp));
    g_info.ip = FNET_IP(10, 0, 2, 15);
    g_info.mask = FNET_IP(255, 255, 255, 0);
    g_info.gateway = FNET_IP(10, 0, 2, 2);
    g_up = 1;
    return 0;
}

int finte_net_ready(void)
{
    return g_up;
}

const fnet_info_t *finte_net_info(void)
{
    return &g_info;
}

int finte_net_config(uint32_t ip, uint32_t mask, uint32_t gateway)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    g_info.ip = ip;
    g_info.mask = mask;
    g_info.gateway = gateway;
    finte_memset(g_arp, 0, sizeof(g_arp));
    return 0;
}

static void icmp_rx(uint32_t src, const uint8_t *p, size_t len)
{
    if (len < 8) {
        return;
    }
    uint8_t type = p[0];
    if (type == 8) { /* echo request */
        uint8_t rep[FNET_MTU];
        if (len > sizeof(rep)) {
            return;
        }
        finte_memcpy(rep, p, len);
        rep[0] = 0;
        rep[2] = 0;
        rep[3] = 0;
        uint16_t c = csum_finish(csum_add(0, rep, len));
        put16(rep + 2, c);
        net_ip_send(src, IP_ICMP, rep, len);
    } else if (type == 0 && be16(p + 4) == (uint16_t)g_ping_id &&
               be16(p + 6) == (uint16_t)g_ping_seq) {
        g_ping_reply = 1;
    }
}

static void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *p, size_t len);
static void tcp6_rx(const uint8_t src[FNET_IP6_LEN],
                    const uint8_t dst[FNET_IP6_LEN],
                    const uint8_t *p, size_t len);
static void udp_rx(uint32_t src, uint32_t dst, const uint8_t *p, size_t len);
static void udp6_rx(const uint8_t src[FNET_IP6_LEN],
                    const uint8_t dst[FNET_IP6_LEN],
                    const uint8_t *p, size_t len);
static void icmp6_rx(const uint8_t src[FNET_IP6_LEN],
                     const uint8_t dst[FNET_IP6_LEN],
                     const uint8_t *p, size_t len);
static void ip6_rx(const uint8_t *p, size_t len);

static void ip_rx(const uint8_t *p, size_t len)
{
    if (len < 20 || (p[0] >> 4) != 4) {
        return;
    }
    uint32_t ihl = (uint32_t)(p[0] & 0x0F) * 4;
    uint32_t total = be16(p + 2);
    if (ihl < 20 || total < ihl || total > len) {
        return;
    }
    if (csum_finish(csum_add(0, p, ihl)) != 0) {
        return;
    }
    uint32_t dst = be32(p + 16);
    if (dst != g_info.ip && dst != 0xFFFFFFFFu && !g_udp_wait.active) {
        return;
    }
    uint32_t src = be32(p + 12);
    const uint8_t *payload = p + ihl;
    size_t plen = total - ihl;
    if (p[9] == IP_ICMP) {
        icmp_rx(src, payload, plen);
    } else if (p[9] == IP_TCP) {
        tcp_rx(src, dst, payload, plen);
    } else if (p[9] == IP_UDP) {
        udp_rx(src, dst, payload, plen);
    }
}

static void net_dispatch(const uint8_t *frame, size_t len)
{
    if (len < 14) {
        return;
    }
    uint16_t type = be16(frame + 12);
    if (type == ETH_ARP) {
        arp_rx(frame + 14, len - 14);
    } else if (type == ETH_IP) {
        ip_rx(frame + 14, len - 14);
    } else if (type == ETH_IP6) {
        ip6_rx(frame + 14, len - 14);
    }
}

void finte_net_poll(void)
{
    if (!g_up) {
        return;
    }
    g_poll_depth++;
    uint8_t frame[14 + FNET_MTU];
    int n;
    while ((n = g_hw.recv(frame, sizeof(frame))) > 0) {
        net_dispatch(frame, (size_t)n);
    }
    g_poll_depth--;
}

static int ip_send_src(uint32_t src, uint32_t dst, uint8_t proto,
                       const void *data, size_t len)
{
    if (dst == g_info.ip || dst == NET_LOOPBACK) {
        if (proto == IP_ICMP) {
            icmp_rx(src, data, len);
        } else if (proto == IP_TCP) {
            tcp_rx(src, dst, data, len);
        } else if (proto == IP_UDP) {
            udp_rx(src, dst, data, len);
        }
        return 0;
    }
    uint8_t mac[6];
    if (dst == 0xFFFFFFFFu) {
        finte_memset(mac, 0xFF, sizeof(mac));
    } else {
        uint32_t next = ((dst & g_info.mask) == (src & g_info.mask))
                            ? dst
                            : g_info.gateway;
        if (arp_lookup(next, mac) != 0) {
            if (g_poll_depth) {
                return -1;
            }
            if (finte_net_arp(next, mac, 2000) != 0) {
                return -1;
            }
        }
    }
    if (len > FNET_MTU - 20) {
        return -1;
    }
    uint8_t pkt[20 + FNET_MTU];
    pkt[0] = 0x45;
    pkt[1] = 0;
    put16(pkt + 2, (uint16_t)(20 + len));
    put16(pkt + 4, (uint16_t)(g_ip_id++ & 0xFFFF));
    pkt[6] = 0x40;
    pkt[7] = 0;
    pkt[8] = 64;
    pkt[9] = proto;
    put16(pkt + 10, 0);
    put32(pkt + 12, src);
    put32(pkt + 16, dst);
    put16(pkt + 10, csum_finish(csum_add(0, pkt, 20)));
    finte_memcpy(pkt + 20, data, len);
    return eth_send(mac, ETH_IP, pkt, 20 + len);
}

int net_ip_send(uint32_t dst, uint8_t proto, const void *data, size_t len)
{
    return ip_send_src(g_info.ip, dst, proto, data, len);
}

static int ndp_resolve(const uint8_t ip[FNET_IP6_LEN], uint8_t mac[6],
                       uint32_t timeout_ms);

static int ip6_emit(const uint8_t src[FNET_IP6_LEN],
                    const uint8_t dst[FNET_IP6_LEN], uint8_t proto,
                    const void *data, size_t len)
{
    if (!src || !dst || len > FNET_MTU - IP6_HDR) {
        return -1;
    }
    if (fnet_ip6_is_loopback(dst) || fnet_ip6_equal(dst, g_info.ip6)) {
        if (proto == IP6_ICMPV6) {
            icmp6_rx(src, dst, (const uint8_t *)data, len);
        } else if (proto == IP_TCP) {
            tcp6_rx(src, dst, (const uint8_t *)data, len);
        } else if (proto == IP_UDP) {
            udp6_rx(src, dst, (const uint8_t *)data, len);
        }
        return 0;
    }
    uint8_t mac[6];
    if (ip6_multicast(dst)) {
        mac[0] = 0x33;
        mac[1] = 0x33;
        mac[2] = dst[12];
        mac[3] = dst[13];
        mac[4] = dst[14];
        mac[5] = dst[15];
    } else if (ndp_lookup(dst, mac) != 0) {
        if (ndp_resolve(dst, mac, 2000) != 0) {
            return -1;
        }
    }
    uint8_t pkt[IP6_HDR + FNET_MTU];
    finte_memset(pkt, 0, IP6_HDR);
    pkt[0] = 0x60;
    put16(pkt + 4, (uint16_t)len);
    pkt[6] = proto;
    pkt[7] = 64;
    ip6_copy(pkt + 8, src);
    ip6_copy(pkt + 24, dst);
    if (len) {
        finte_memcpy(pkt + IP6_HDR, data, len);
    }
    return eth_send(mac, ETH_IP6, pkt, IP6_HDR + len);
}

static int ndp_resolve(const uint8_t ip[FNET_IP6_LEN], uint8_t mac[6],
                       uint32_t timeout_ms)
{
    if (!ip || !mac) {
        return FINTE_ERR_INVAL;
    }
    if (ndp_lookup(ip, mac) == 0) {
        return 0;
    }
    if (g_poll_depth) {
        return FINTE_ERR_NOENT;
    }
    uint8_t ns[32];
    int n = fnet_ndp_build_ns(g_info.ip6, ip, g_info.mac, ns, sizeof(ns));
    if (n < 0) {
        return n;
    }
    uint8_t dst[FNET_IP6_LEN];
    (void)fnet_ip6_solicited_node(ip, dst);
    if (ip6_emit(g_info.ip6, dst, IP6_ICMPV6, ns, (size_t)n) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    while (hal_cycles() < deadline) {
        finte_net_poll();
        hal_yield();
        if (ndp_lookup(ip, mac) == 0) {
            return 0;
        }
    }
    return FINTE_ERR_NOENT;
}

static void icmp6_rx(const uint8_t src[FNET_IP6_LEN],
                     const uint8_t dst[FNET_IP6_LEN],
                     const uint8_t *p, size_t len)
{
    if (!p || len < 4 ||
        ip6_csum(src, dst, IP6_ICMPV6, p, len) != 0) {
        return;
    }
    uint8_t type = p[0];
    if (type == 128 && len <= FNET_MTU - IP6_HDR) {
        uint8_t rep[FNET_MTU];
        finte_memcpy(rep, p, len);
        rep[0] = 129;
        put16(rep + 2, 0);
        put16(rep + 2, ip6_csum(dst, src, IP6_ICMPV6, rep, len));
        (void)ip6_emit(dst, src, IP6_ICMPV6, rep, len);
        return;
    }
    if (type == 135 && len >= 32) {
        const uint8_t *target = p + 8;
        if (!fnet_ip6_equal(target, g_info.ip6)) {
            return;
        }
        for (size_t off = 24; off + 8 <= len;
             off += (size_t)p[off + 1] * 8u) {
            if (p[off + 1] == 0) {
                break;
            }
            if (p[off] == 1 && p[off + 1] == 1) {
                ndp_update(src, p + off + 2);
                break;
            }
        }
        uint8_t na[32];
        int n = fnet_ndp_build_na(g_info.ip6, src, target, g_info.mac,
                                  na, sizeof(na));
        if (n > 0) {
            (void)ip6_emit(g_info.ip6, src, IP6_ICMPV6, na, (size_t)n);
        }
        return;
    }
    if (type == 136) {
        uint8_t target[FNET_IP6_LEN];
        uint8_t mac[6];
        if (fnet_ndp_parse_na(p, len, target, mac) == 0) {
            ndp_update(target, mac);
        }
    }
}

static void ip6_rx(const uint8_t *p, size_t len)
{
    if (!p || len < IP6_HDR || (p[0] >> 4) != 6) {
        return;
    }
    size_t plen = be16(p + 4);
    if (plen + IP6_HDR > len || p[7] == 0) {
        return;
    }
    const uint8_t *src = p + 8;
    const uint8_t *dst = p + 24;
    if (!fnet_ip6_equal(dst, g_info.ip6) && !ip6_multicast(dst)) {
        return;
    }
    const uint8_t *payload = p + IP6_HDR;
    if (p[6] == IP6_ICMPV6) {
        icmp6_rx(src, dst, payload, plen);
    } else if (p[6] == IP_TCP) {
        tcp6_rx(src, dst, payload, plen);
    } else if (p[6] == IP_UDP) {
        udp6_rx(src, dst, payload, plen);
    }
}

static uint16_t udp_csum(uint32_t src, uint32_t dst, const uint8_t *seg,
                         size_t len)
{
    uint8_t pseudo[12];
    put32(pseudo, src);
    put32(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = IP_UDP;
    put16(pseudo + 10, (uint16_t)len);
    uint32_t sum = csum_add(0, pseudo, sizeof(pseudo));
    return csum_finish(csum_add(sum, seg, len));
}

static int udp_emit_from(uint32_t src, uint16_t lport, uint32_t dst,
                         uint16_t rport, const void *data, size_t len)
{
    if (len > FNET_MTU - 28) {
        return FINTE_ERR_LIMIT;
    }
    uint8_t seg[8 + FNET_MTU];
    put16(seg, lport);
    put16(seg + 2, rport);
    put16(seg + 4, (uint16_t)(8 + len));
    put16(seg + 6, 0);
    finte_memcpy(seg + 8, data, len);
    uint16_t c = udp_csum(src, dst, seg, 8 + len);
    if (c == 0) {
        c = 0xFFFF;
    }
    put16(seg + 6, c);
    return ip_send_src(src, dst, IP_UDP, seg, 8 + len);
}

static int udp_emit(uint16_t lport, uint32_t dst, uint16_t rport,
                    const void *data, size_t len)
{
    return udp_emit_from(g_info.ip, lport, dst, rport, data, len);
}

static int udp6_emit(const uint8_t dst[FNET_IP6_LEN], uint16_t lport,
                     uint16_t rport, const void *data, size_t len)
{
    if (!dst || len > FNET_MTU - 48) {
        return FINTE_ERR_LIMIT;
    }
    uint8_t seg[8 + FNET_MTU];
    put16(seg, lport);
    put16(seg + 2, rport);
    put16(seg + 4, (uint16_t)(8 + len));
    put16(seg + 6, 0);
    if (len) {
        finte_memcpy(seg + 8, data, len);
    }
    uint8_t src[FNET_IP6_LEN];
    if (fnet_ip6_is_loopback(dst)) {
        finte_memset(src, 0, sizeof(src));
        src[15] = 1;
    } else {
        finte_memcpy(src, g_info.ip6, FNET_IP6_LEN);
    }
    uint16_t c = ip6_csum(src, dst, IP_UDP, seg, 8 + len);
    if (c == 0) {
        c = 0xFFFF;
    }
    put16(seg + 6, c);
    return ip6_emit(src, dst, IP_UDP, seg, 8 + len);
}

static int udp_wait_begin(uint16_t lport, void *buf, size_t cap)
{
    if (!g_up || !buf || cap == 0) {
        return FINTE_ERR_INVAL;
    }
    if (g_udp_wait.active) {
        return FINTE_ERR_BUSY;
    }
    g_udp_wait.active = 1;
    g_udp_wait.done = 0;
    g_udp_wait.lport = lport;
    g_udp_wait.buf = (uint8_t *)buf;
    g_udp_wait.cap = cap;
    g_udp_wait.len = 0;
    g_udp_wait.src_ip = 0;
    g_udp_wait.src_port = 0;
    return 0;
}

static int udp_wait_finish(uint32_t timeout_ms, uint32_t *src_ip,
                           uint16_t *src_port)
{
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    while (!g_udp_wait.done && hal_cycles() < deadline) {
        finte_net_poll();
        hal_yield();
    }
    int len = g_udp_wait.done ? (int)g_udp_wait.len : FINTE_ERR_NOENT;
    if (src_ip) {
        *src_ip = g_udp_wait.src_ip;
    }
    if (src_port) {
        *src_port = g_udp_wait.src_port;
    }
    g_udp_wait.active = 0;
    g_udp_wait.done = 0;
    return len;
}

static void udp_wait_cancel(void)
{
    g_udp_wait.active = 0;
    g_udp_wait.done = 0;
}

static void udp_rx(uint32_t src, uint32_t dst, const uint8_t *p, size_t len)
{
    if (len < 8) {
        return;
    }
    uint16_t sport = be16(p);
    uint16_t dport = be16(p + 2);
    uint16_t ulen = be16(p + 4);
    if (ulen < 8 || ulen > len) {
        return;
    }
    uint16_t c = be16(p + 6);
    if (c != 0 && udp_csum(src, dst, p, ulen) != 0) {
        return;
    }
    for (uint32_t i = 0; i < UDP_SOCKS; i++) {
        udp_sock_t *u = &g_udp[i];
        if (!u->used || u->family == 6 || u->lport != dport) {
            continue;
        }
        if (u->connected &&
            (u->peer_ip != src || u->peer_port != sport)) {
            continue;
        }
        uint8_t next = (uint8_t)((u->tail + 1u) % UDP_QUEUE);
        if (next == u->head) {
            return; /* queue full: drop */
        }
        udp_dgram_t *d = &u->rx[u->tail];
        size_t n = ulen - 8;
        if (n > UDP_DGRAM_MAX) {
            n = UDP_DGRAM_MAX;
        }
        finte_memcpy(d->data, p + 8, n);
        d->len = (uint16_t)n;
        d->family = 4;
        d->src_ip = src;
        d->src_port = sport;
        u->tail = next;
        return;
    }
    if (!g_udp_wait.active || dport != g_udp_wait.lport) {
        return;
    }
    size_t n = ulen - 8;
    if (n > g_udp_wait.cap) {
        n = g_udp_wait.cap;
    }
    finte_memcpy(g_udp_wait.buf, p + 8, n);
    g_udp_wait.len = n;
    g_udp_wait.src_ip = src;
    g_udp_wait.src_port = sport;
    g_udp_wait.done = 1;
}

static void udp6_rx(const uint8_t src[FNET_IP6_LEN],
                    const uint8_t dst[FNET_IP6_LEN],
                    const uint8_t *p, size_t len)
{
    if (len < 8) {
        return;
    }
    uint16_t sport = be16(p);
    uint16_t dport = be16(p + 2);
    uint16_t ulen = be16(p + 4);
    if (ulen < 8 || ulen > len ||
        ip6_csum(src, dst, IP_UDP, p, ulen) != 0) {
        return;
    }
    if (be16(p + 6) == 0) {
        return; /* UDP checksum is mandatory over IPv6 */
    }
    for (uint32_t i = 0; i < UDP_SOCKS; i++) {
        udp_sock_t *u = &g_udp[i];
        if (!u->used || u->family != 6 || u->lport != dport) {
            continue;
        }
        if (u->connected &&
            (!fnet_ip6_equal(u->peer_ip6, src) || u->peer_port != sport)) {
            continue;
        }
        uint8_t next = (uint8_t)((u->tail + 1u) % UDP_QUEUE);
        if (next == u->head) {
            return; /* queue full: drop */
        }
        udp_dgram_t *d = &u->rx[u->tail];
        size_t n = ulen - 8;
        if (n > UDP_DGRAM_MAX) {
            n = UDP_DGRAM_MAX;
        }
        finte_memcpy(d->data, p + 8, n);
        d->len = (uint16_t)n;
        d->family = 6;
        finte_memcpy(d->src_ip6, src, FNET_IP6_LEN);
        d->src_port = sport;
        u->tail = next;
        return;
    }
}

int finte_net_arp(uint32_t ip, uint8_t mac[6], uint32_t timeout_ms)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    if (arp_lookup(ip, mac) == 0) {
        return 0;
    }
    if (g_poll_depth) {
        return FINTE_ERR_NOENT;
    }
    arp_request(ip);
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    while (hal_cycles() < deadline) {
        finte_net_poll();
        hal_yield();
        if (arp_lookup(ip, mac) == 0) {
            return 0;
        }
    }
    return FINTE_ERR_NOENT;
}

int finte_net_ping(uint32_t ip, uint32_t timeout_ms)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    uint8_t req[64];
    finte_memset(req, 0, sizeof(req));
    req[0] = 8;
    g_ping_seq++;
    put16(req + 4, (uint16_t)g_ping_id);
    put16(req + 6, (uint16_t)g_ping_seq);
    for (uint32_t i = 8; i < sizeof(req); i++) {
        req[i] = (uint8_t)i;
    }
    put16(req + 2, csum_finish(csum_add(0, req, sizeof(req))));
    g_ping_reply = 0;
    if (net_ip_send(ip, IP_ICMP, req, sizeof(req)) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    while (hal_cycles() < deadline) {
        finte_net_poll();
        hal_yield();
        if (g_ping_reply) {
            return 0;
        }
    }
    return FINTE_ERR_NOENT;
}

static const uint8_t *dns_skip_name(const uint8_t *p, const uint8_t *end)
{
    while (p < end) {
        uint8_t c = *p++;
        if (c == 0) {
            return p;
        }
        if ((c & 0xC0) == 0xC0) {
            return p < end ? p + 1 : NULL;
        }
        if (c & 0xC0) {
            return NULL;
        }
        if ((size_t)c > (size_t)(end - p)) {
            return NULL;
        }
        p += c;
    }
    return NULL;
}

int fnet_dhcp_parse(const uint8_t *p, size_t len, uint32_t xid,
                    uint8_t want, fnet_dhcp_lease_t *out)
{
    if (!p || !out || len < 240) {
        return FINTE_ERR_INVAL;
    }
    if (p[0] != 2 || be32(p + 4) != xid ||
        be32(p + 236) != DHCP_MAGIC) {
        return FINTE_ERR_NOENT;
    }
    finte_memset(out, 0, sizeof(*out));
    out->ip = be32(p + 16);
    uint8_t type = 0;
    const uint8_t *o = p + 240;
    const uint8_t *end = p + len;
    while (o < end) {
        uint8_t code = *o++;
        if (code == 0) {
            continue;
        }
        if (code == 255) {
            break;
        }
        if (o >= end) {
            break;
        }
        uint8_t olen = *o++;
        if ((size_t)olen > (size_t)(end - o)) {
            break;
        }
        if (code == 53 && olen >= 1) {
            type = o[0];
        } else if (code == 54 && olen >= 4) {
            out->server = be32(o);
        } else if (code == 1 && olen >= 4) {
            out->mask = be32(o);
        } else if (code == 3 && olen >= 4) {
            out->gateway = be32(o);
        } else if (code == 6 && olen >= 4) {
            uint8_t n = (uint8_t)(olen / 4);
            if (n > 2) {
                n = 2;
            }
            out->dns_count = n;
            for (uint8_t i = 0; i < n; i++) {
                out->dns[i] = be32(o + (uint32_t)i * 4);
            }
        } else if (code == 51 && olen >= 4) {
            out->lease_secs = be32(o);
        }
        o += olen;
    }
    if (type != want) {
        return FINTE_ERR_NOENT;
    }
    if (out->ip == 0) {
        return FINTE_ERR_IO;
    }
    if (out->mask == 0) {
        out->mask = FNET_IP(255, 255, 255, 0);
    }
    return 0;
}

static void dhcp_build(uint8_t *p, uint32_t xid, uint8_t type,
                       uint32_t requested, uint32_t server)
{
    finte_memset(p, 0, DHCP_TX_MIN);
    p[0] = 1; /* BOOTREQUEST */
    p[1] = 1; /* Ethernet */
    p[2] = 6; /* MAC length */
    put32(p + 4, xid);
    put16(p + 10, 0x8000); /* broadcast reply */
    finte_memcpy(p + 28, g_info.mac, 6);
    put32(p + 236, DHCP_MAGIC);
    uint8_t *o = p + 240;
    *o++ = 53;
    *o++ = 1;
    *o++ = type;
    if (type == 3) { /* DHCPREQUEST */
        *o++ = 50;
        *o++ = 4;
        put32(o, requested);
        o += 4;
        if (server) {
            *o++ = 54;
            *o++ = 4;
            put32(o, server);
            o += 4;
        }
    }
    *o++ = 55; /* parameter request list */
    *o++ = 4;
    *o++ = 1; /* subnet mask */
    *o++ = 3; /* router */
    *o++ = 6; /* DNS */
    *o++ = 42;
    *o++ = 255;
}

int finte_net_dhcp(uint32_t timeout_ms)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    if (timeout_ms == 0) {
        timeout_ms = 5000;
    }
    uint32_t per = timeout_ms / 3;
    if (per < 500) {
        per = 500;
    }
    uint32_t xid = (uint32_t)(hal_now_ns() >> 8) ^ 0x46544E45u;
    uint8_t pkt[DHCP_TX_MIN];
    uint8_t rx[DHCP_RX_MAX];
    fnet_dhcp_lease_t offer;
    fnet_dhcp_lease_t lease;
    int got = 0;

    for (int attempt = 0; attempt < 3 && !got; attempt++) {
        dhcp_build(pkt, xid, 1, 0, 0); /* DHCPDISCOVER */
        if (udp_wait_begin(DHCP_CLIENT_PORT, rx, sizeof(rx)) != 0) {
            return FINTE_ERR_BUSY;
        }
        if (udp_emit_from(0, DHCP_CLIENT_PORT, 0xFFFFFFFFu,
                          DHCP_SERVER_PORT, pkt, sizeof(pkt)) != 0) {
            udp_wait_cancel();
            return FINTE_ERR_IO;
        }
        int n = udp_wait_finish(per, NULL, NULL);
        if (n >= 240 && finte_memcmp(rx + 28, g_info.mac, 6) == 0 &&
            fnet_dhcp_parse(rx, (size_t)n, xid, DHCP_MSG_OFFER,
                            &offer) == 0) {
            got = 1;
        }
    }
    if (!got) {
        return FINTE_ERR_NOENT;
    }

    got = 0;
    for (int attempt = 0; attempt < 3 && !got; attempt++) {
        dhcp_build(pkt, xid, 3, offer.ip, offer.server); /* DHCPREQUEST */
        if (udp_wait_begin(DHCP_CLIENT_PORT, rx, sizeof(rx)) != 0) {
            return FINTE_ERR_BUSY;
        }
        if (udp_emit_from(0, DHCP_CLIENT_PORT, 0xFFFFFFFFu,
                          DHCP_SERVER_PORT, pkt, sizeof(pkt)) != 0) {
            udp_wait_cancel();
            return FINTE_ERR_IO;
        }
        int n = udp_wait_finish(per, NULL, NULL);
        if (n >= 240 && finte_memcmp(rx + 28, g_info.mac, 6) == 0 &&
            fnet_dhcp_parse(rx, (size_t)n, xid, DHCP_MSG_ACK,
                            &lease) == 0) {
            got = 1;
        }
    }
    if (!got) {
        return FINTE_ERR_NOENT;
    }

    if (lease.mask == 0) {
        lease.mask = FNET_IP(255, 255, 255, 0);
    }
    finte_net_config(lease.ip, lease.mask, lease.gateway);
    g_info.dhcp = 1;
    g_info.lease_secs = lease.lease_secs;
    g_info.dns_count = lease.dns_count;
    g_info.dns[0] = lease.dns[0];
    g_info.dns[1] = lease.dns[1];
    return 0;
}

int fnet_dns_build_query(const char *name, uint16_t id, uint8_t *buf,
                         size_t cap)
{
    if (!name || !buf) {
        return FINTE_ERR_INVAL;
    }
    size_t nlen = finte_strlen(name);
    if (nlen == 0 || nlen > 253 || cap < 12 + nlen + 2 + 4) {
        return FINTE_ERR_LIMIT;
    }
    finte_memset(buf, 0, 12);
    put16(buf, id);
    put16(buf + 2, 0x0100); /* standard query, recursion desired */
    put16(buf + 4, 1);
    uint8_t *o = buf + 12;
    const char *s = name;
    while (*s) {
        const char *dot = s;
        while (*dot && *dot != '.') {
            dot++;
        }
        size_t l = (size_t)(dot - s);
        if (l == 0 || l > 63) {
            return FINTE_ERR_INVAL;
        }
        *o++ = (uint8_t)l;
        for (size_t i = 0; i < l; i++) {
            *o++ = (uint8_t)s[i];
        }
        if (*dot == '.') {
            s = dot + 1;
            if (*s == 0) {
                break;
            }
        } else {
            s = dot;
        }
    }
    *o++ = 0;
    put16(o, 1); /* A */
    o += 2;
    put16(o, 1); /* IN */
    o += 2;
    if ((size_t)(o - (buf + 12)) > 255) {
        return FINTE_ERR_LIMIT;
    }
    return (int)(o - buf);
}

int fnet_dns_parse(const uint8_t *p, size_t len, uint16_t id, uint32_t *ip)
{
    if (!p || !ip || len < 12) {
        return FINTE_ERR_INVAL;
    }
    if (be16(p) != id) {
        return FINTE_ERR_NOENT;
    }
    uint16_t flags = be16(p + 2);
    if (!(flags & 0x8000) || (flags & 0x000F) != 0) {
        return FINTE_ERR_NOENT;
    }
    uint16_t qd = be16(p + 4);
    uint16_t an = be16(p + 6);
    if (qd < 1 || an < 1) {
        return FINTE_ERR_NOENT;
    }
    const uint8_t *end = p + len;
    const uint8_t *q = dns_skip_name(p + 12, end);
    if (!q || q + 4 > end) {
        return FINTE_ERR_IO;
    }
    q += 4;
    for (uint16_t i = 0; i < an; i++) {
        q = dns_skip_name(q, end);
        if (!q || q + 10 > end) {
            return FINTE_ERR_IO;
        }
        uint16_t type = be16(q);
        uint16_t cls = be16(q + 2);
        uint16_t rdlen = be16(q + 8);
        q += 10;
        if (q + rdlen > end) {
            return FINTE_ERR_IO;
        }
        if (type == 1 && cls == 1 && rdlen == 4) {
            *ip = be32(q);
            return 0;
        }
        q += rdlen;
    }
    return FINTE_ERR_NOENT;
}

int finte_net_resolve(const char *name, uint32_t *ip, uint32_t timeout_ms)
{
    if (!g_up || !name || !ip) {
        return FINTE_ERR_INVAL;
    }
    uint32_t server = g_info.dns_count ? g_info.dns[0] : g_info.gateway;
    if (server == 0) {
        return FINTE_ERR_NOENT;
    }
    uint8_t q[DNS_RX_MAX];
    uint16_t id = (uint16_t)(hal_now_ns() >> 7);
    int qlen = fnet_dns_build_query(name, id, q, sizeof(q));
    if (qlen < 0) {
        return qlen;
    }
    uint16_t lport = g_next_port++;
    if (g_next_port < 49152) {
        g_next_port = 49152;
    }
    uint8_t rx[DNS_RX_MAX];
    if (udp_wait_begin(lport, rx, sizeof(rx)) != 0) {
        return FINTE_ERR_BUSY;
    }
    if (udp_emit(lport, server, DNS_PORT, q, (size_t)qlen) != 0) {
        udp_wait_cancel();
        return FINTE_ERR_IO;
    }
    int n = udp_wait_finish(timeout_ms, NULL, NULL);
    if (n <= 0) {
        return FINTE_ERR_NOENT;
    }
    return fnet_dns_parse(rx, (size_t)n, id, ip);
}

int finte_net_set_dns(uint32_t dns)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    g_info.dns[0] = dns;
    g_info.dns[1] = 0;
    g_info.dns_count = dns ? 1 : 0;
    return 0;
}

static uint16_t udp_port_alloc(void)
{
    for (uint32_t tries = 0; tries < 16384u; tries++) {
        uint16_t port = g_next_port++;
        if (g_next_port < 49152) {
            g_next_port = 49152;
        }
        int used = 0;
        for (uint32_t i = 0; i < UDP_SOCKS; i++) {
            if (g_udp[i].used && g_udp[i].lport == port) {
                used = 1;
                break;
            }
        }
        if (!used) {
            return port;
        }
    }
    return 0;
}

static udp_sock_t *udp_sock_get(int fd)
{
    if (fd <= 0 || fd > (int)UDP_SOCKS) {
        return NULL;
    }
    udp_sock_t *u = &g_udp[fd - 1];
    return u->used ? u : NULL;
}

int finte_net_udp_open(void)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    for (uint32_t i = 0; i < UDP_SOCKS; i++) {
        if (!g_udp[i].used) {
            finte_memset(&g_udp[i], 0, sizeof(g_udp[i]));
            g_udp[i].used = 1;
            g_udp[i].family = 4;
            return (int)i + 1;
        }
    }
    return FINTE_ERR_LIMIT;
}

int finte_net_udp_open6(void)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    for (uint32_t i = 0; i < UDP_SOCKS; i++) {
        if (!g_udp[i].used) {
            finte_memset(&g_udp[i], 0, sizeof(g_udp[i]));
            g_udp[i].used = 1;
            g_udp[i].family = 6;
            return (int)i + 1;
        }
    }
    return FINTE_ERR_LIMIT;
}

int finte_net_udp_bind(int fd, uint16_t port)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u) {
        return FINTE_ERR_INVAL;
    }
    if (u->lport != 0) {
        return FINTE_ERR_BUSY;
    }
    if (port == 0) {
        port = udp_port_alloc();
        if (port == 0) {
            return FINTE_ERR_LIMIT;
        }
    }
    for (uint32_t i = 0; i < UDP_SOCKS; i++) {
        if (&g_udp[i] != u && g_udp[i].used &&
            g_udp[i].lport == port) {
            return FINTE_ERR_BUSY;
        }
    }
    u->lport = port;
    return 0;
}

int finte_net_udp_connect(int fd, uint32_t ip, uint16_t port)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u || u->family == 6 || ip == 0 || port == 0) {
        return FINTE_ERR_INVAL;
    }
    if (u->lport == 0) {
        int rc = finte_net_udp_bind(fd, 0);
        if (rc != 0) {
            return rc;
        }
    }
    u->peer_ip = ip;
    u->peer_port = port;
    u->connected = 1;
    return 0;
}

int finte_net_udp_connect6(int fd, const uint8_t ip6[FNET_IP6_LEN],
                           uint16_t port)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u || u->family != 6 || !ip6 || port == 0) {
        return FINTE_ERR_INVAL;
    }
    if (u->lport == 0) {
        int rc = finte_net_udp_bind(fd, 0);
        if (rc != 0) {
            return rc;
        }
    }
    finte_memcpy(u->peer_ip6, ip6, FNET_IP6_LEN);
    u->peer_port = port;
    u->connected = 1;
    return 0;
}

int finte_net_udp_send(int fd, uint32_t ip, uint16_t port,
                       const void *buf, size_t len)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u || u->family == 6 || !buf || len > FNET_MTU - 28) {
        return FINTE_ERR_INVAL;
    }
    if (ip == 0 || port == 0) {
        if (!u->connected) {
            return FINTE_ERR_INVAL;
        }
        ip = u->peer_ip;
        port = u->peer_port;
    }
    if (u->lport == 0) {
        int rc = finte_net_udp_bind(fd, 0);
        if (rc != 0) {
            return rc;
        }
    }
    if (udp_emit(u->lport, ip, port, buf, len) != 0) {
        return FINTE_ERR_IO;
    }
    return (int)len;
}

int finte_net_udp_send6(int fd, const uint8_t ip6[FNET_IP6_LEN],
                        uint16_t port, const void *buf, size_t len)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u || u->family != 6 || !buf || len > FNET_MTU - 48) {
        return FINTE_ERR_INVAL;
    }
    uint8_t dst[FNET_IP6_LEN];
    if (!ip6 || port == 0) {
        if (!u->connected) {
            return FINTE_ERR_INVAL;
        }
        finte_memcpy(dst, u->peer_ip6, FNET_IP6_LEN);
        port = u->peer_port;
    } else {
        finte_memcpy(dst, ip6, FNET_IP6_LEN);
    }
    if (u->lport == 0) {
        int rc = finte_net_udp_bind(fd, 0);
        if (rc != 0) {
            return rc;
        }
    }
    if (udp6_emit(dst, u->lport, port, buf, len) != 0) {
        return FINTE_ERR_IO;
    }
    return (int)len;
}

int finte_net_udp_recv(int fd, void *buf, size_t len, fnet_peer_t *src,
                       uint32_t timeout_ms)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u || !buf) {
        return FINTE_ERR_INVAL;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    for (;;) {
        if (u->head != u->tail) {
            udp_dgram_t *d = &u->rx[u->head];
            size_t n = d->len;
            if (n > len) {
                n = len;
            }
            finte_memcpy(buf, d->data, n);
            if (src) {
                finte_memset(src, 0, sizeof(*src));
                src->family = d->family == 6 ? 10 : 2;
                src->port = d->src_port;
                if (d->family == 6) {
                    finte_memcpy(src->addr.v6, d->src_ip6, FNET_IP6_LEN);
                } else {
                    src->addr.v4 = d->src_ip;
                }
            }
            u->head = (uint8_t)((u->head + 1u) % UDP_QUEUE);
            return (int)n;
        }
        if (timeout_ms == 0 || hal_cycles() >= deadline) {
            return FINTE_ERR_AGAIN;
        }
        finte_net_poll();
        hal_yield();
    }
}

int finte_net_udp_readable(int fd)
{
    udp_sock_t *u = udp_sock_get(fd);
    return u ? (u->head != u->tail) : 0;
}

int finte_net_udp_nonblock(int fd, int on)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (!u) {
        return FINTE_ERR_INVAL;
    }
    u->nonblock = on ? 1 : 0;
    return 0;
}

void finte_net_udp_close(int fd)
{
    udp_sock_t *u = udp_sock_get(fd);
    if (u) {
        finte_memset(u, 0, sizeof(*u));
    }
}

static tcp_sock_t *tcp_find(uint16_t lport, uint32_t rip, uint16_t rport)
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        tcp_sock_t *t = &g_tcp[i];
        if (t->used && !t->listening && t->family != 6 &&
            t->lport == lport && t->rip == rip && t->rport == rport) {
            return t;
        }
    }
    return NULL;
}

static tcp_sock_t *tcp_find_listener(uint16_t lport, uint32_t dst)
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        tcp_sock_t *t = &g_tcp[i];
        if (t->used && t->listening && t->family != 6 &&
            t->lport == lport && (t->laddr == 0 || t->laddr == dst)) {
            return t;
        }
    }
    return NULL;
}

static tcp_sock_t *tcp_find6(uint16_t lport,
                             const uint8_t rip[FNET_IP6_LEN],
                             uint16_t rport)
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        tcp_sock_t *t = &g_tcp[i];
        if (t->used && !t->listening && t->family == 6 &&
            t->lport == lport && t->rport == rport &&
            fnet_ip6_equal(t->rip6, rip)) {
            return t;
        }
    }
    return NULL;
}

static tcp_sock_t *tcp_find_listener6(uint16_t lport,
                                      const uint8_t dst[FNET_IP6_LEN])
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        tcp_sock_t *t = &g_tcp[i];
        if (t->used && t->listening && t->family == 6 &&
            t->lport == lport &&
            (fnet_ip6_is_unspecified(t->laddr6) ||
             fnet_ip6_equal(t->laddr6, dst))) {
            return t;
        }
    }
    return NULL;
}

static tcp_sock_t *tcp_alloc(void)
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        if (!g_tcp[i].used) {
            finte_memset(&g_tcp[i], 0, sizeof(g_tcp[i]));
            g_tcp[i].used = 1;
            return &g_tcp[i];
        }
    }
    return NULL;
}

static int tcp_port_used(uint16_t port)
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        if (g_tcp[i].used && g_tcp[i].lport == port) {
            return 1;
        }
    }
    return 0;
}

static uint16_t tcp_alloc_port(uint16_t requested)
{
    if (requested) {
        return tcp_port_used(requested) ? 0 : requested;
    }
    for (uint32_t tries = 0; tries < 16384u; tries++) {
        uint16_t port = g_next_port++;
        if (g_next_port < 49152) {
            g_next_port = 49152;
        }
        if (!tcp_port_used(port)) {
            return port;
        }
    }
    return 0;
}

static int tcp_pending_count(int listener)
{
    int n = 0;
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        if (g_tcp[i].used && g_tcp[i].parent == (uint32_t)listener) {
            n++;
        }
    }
    return n;
}

static uint16_t tcp_csum(uint32_t src, uint32_t dst, const uint8_t *seg,
                         size_t len)
{
    uint32_t sum = 0;
    uint8_t pseudo[12];
    put32(pseudo, src);
    put32(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = IP_TCP;
    put16(pseudo + 10, (uint16_t)len);
    sum = csum_add(sum, pseudo, sizeof(pseudo));
    sum = csum_add(sum, seg, len);
    return csum_finish(sum);
}

static uint16_t tcp_csum6(const uint8_t src[FNET_IP6_LEN],
                          const uint8_t dst[FNET_IP6_LEN],
                          const uint8_t *seg, size_t len)
{
    return ip6_csum(src, dst, IP_TCP, seg, len);
}

static int tcp_emit(tcp_sock_t *t, uint8_t flags, uint32_t seq,
                    const void *data, size_t len)
{
    if (20 + len > FNET_MTU - 20) {
        return -1;
    }
    uint8_t seg[20 + FNET_MTU];
    put16(seg, t->lport);
    put16(seg + 2, t->rport);
    put32(seg + 4, seq);
    put32(seg + 8, t->rcv_nxt);
    put16(seg + 12, (uint16_t)(0x5000u | flags));
    put16(seg + 14, 4096);
    put16(seg + 16, 0);
    put16(seg + 18, 0);
    if (len) {
        finte_memcpy(seg + 20, data, len);
    }
    if (t->family == 6) {
        put16(seg + 16, tcp_csum6(t->laddr6, t->rip6, seg, 20 + len));
        return ip6_emit(t->laddr6, t->rip6, IP_TCP, seg, 20 + len);
    }
    put16(seg + 16, tcp_csum(t->laddr, t->rip, seg, 20 + len));
    return ip_send_src(t->laddr, t->rip, IP_TCP, seg, 20 + len);
}

static void tcp_ack(tcp_sock_t *t)
{
    (void)tcp_emit(t, TCP_ACK, t->snd_nxt, NULL, 0);
}

static void tcp_handle(tcp_sock_t *t, const uint8_t *p, size_t len)
{
    uint32_t seq = be32(p + 4);
    uint32_t ack = be32(p + 8);
    uint8_t flags = p[13];
    uint32_t off = (uint32_t)(p[12] >> 4) * 4;
    if (off < 20 || off > len) {
        return;
    }
    if (flags & TCP_RST) {
        t->reset = 1;
        t->state = TCP_CLOSED;
        return;
    }
    if ((flags & TCP_SYN) && !(flags & TCP_ACK) &&
        t->state == TCP_SYN_RCVD) {
        t->rcv_nxt = seq + 1;
        (void)tcp_emit(t, TCP_SYN | TCP_ACK, t->snd_una, NULL, 0);
        return;
    }
    if ((flags & TCP_SYN) && (flags & TCP_ACK) &&
        t->state == TCP_SYN_SENT) {
        t->snd_una = ack;
        t->snd_nxt = ack;
        t->rcv_nxt = seq + 1;
        t->state = TCP_ESTABLISHED;
        tcp_ack(t);
    }
    if (flags & TCP_ACK) {
        if (ack > t->snd_una && ack <= t->snd_nxt) {
            t->snd_una = ack;
        }
        if (t->state == TCP_SYN_RCVD && ack == t->snd_nxt) {
            t->state = TCP_ESTABLISHED;
        }
    }
    size_t dlen = len - off;
    if (dlen) {
        if (seq == t->rcv_nxt) {
            uint32_t space = TCP_RX_MAX - t->rxlen;
            uint32_t take = dlen < space ? (uint32_t)dlen : space;
            finte_memcpy(t->rx + t->rxlen, p + off, take);
            t->rxlen += take;
            t->rcv_nxt += (uint32_t)dlen;
            tcp_ack(t);
        } else if (seq < t->rcv_nxt) {
            tcp_ack(t);
        } else {
            tcp_ack(t);
        }
    }
    if (flags & TCP_FIN) {
        t->rcv_nxt = seq + (uint32_t)dlen + 1;
        t->fin = 1;
        tcp_ack(t);
        if (t->state == TCP_ESTABLISHED) {
            t->state = TCP_CLOSE_WAIT;
        } else if (t->state == TCP_FIN_WAIT) {
            t->state = TCP_CLOSED;
        }
    }
}

static void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *p, size_t len)
{
    if (len < 20 || tcp_csum(src, dst, p, len) != 0) {
        return;
    }
    uint16_t sport = be16(p);
    uint16_t dport = be16(p + 2);
    uint8_t flags = p[13];
    tcp_sock_t *t = tcp_find(dport, src, sport);
    if (t) {
        tcp_handle(t, p, len);
        return;
    }
    if ((flags & TCP_SYN) == 0 || (flags & TCP_ACK)) {
        return;
    }
    tcp_sock_t *l = tcp_find_listener(dport, dst);
    if (!l) {
        return;
    }
    int listener = (int)(l - g_tcp) + 1;
    int backlog = l->backlog > 0 ? l->backlog : 1;
    if (tcp_pending_count(listener) >= backlog) {
        return;
    }
    tcp_sock_t *c = tcp_alloc();
    if (!c) {
        return;
    }
    c->state = TCP_SYN_RCVD;
    c->parent = (uint32_t)listener;
    c->rip = src;
    c->rport = sport;
    c->lport = l->lport;
    c->laddr = l->laddr ? l->laddr : dst;
    c->snd_nxt = g_iss;
    c->snd_una = g_iss;
    g_iss += 0x10000;
    c->rcv_nxt = be32(p + 4) + 1;
    uint32_t syn_seq = c->snd_nxt++;
    if (tcp_emit(c, TCP_SYN | TCP_ACK, syn_seq, NULL, 0) != 0) {
        c->used = 0;
    }
}

static void tcp6_rx(const uint8_t src[FNET_IP6_LEN],
                    const uint8_t dst[FNET_IP6_LEN],
                    const uint8_t *p, size_t len)
{
    if (len < 20 || tcp_csum6(src, dst, p, len) != 0) {
        return;
    }
    uint16_t sport = be16(p);
    uint16_t dport = be16(p + 2);
    uint8_t flags = p[13];
    tcp_sock_t *t = tcp_find6(dport, src, sport);
    if (t) {
        tcp_handle(t, p, len);
        return;
    }
    if ((flags & TCP_SYN) == 0 || (flags & TCP_ACK)) {
        return;
    }
    tcp_sock_t *l = tcp_find_listener6(dport, dst);
    if (!l) {
        return;
    }
    int listener = (int)(l - g_tcp) + 1;
    int backlog = l->backlog > 0 ? l->backlog : 1;
    if (tcp_pending_count(listener) >= backlog) {
        return;
    }
    tcp_sock_t *c = tcp_alloc();
    if (!c) {
        return;
    }
    c->family = 6;
    c->state = TCP_SYN_RCVD;
    c->parent = (uint32_t)listener;
    finte_memcpy(c->rip6, src, FNET_IP6_LEN);
    c->rport = sport;
    c->lport = l->lport;
    if (fnet_ip6_is_unspecified(l->laddr6)) {
        finte_memcpy(c->laddr6, dst, FNET_IP6_LEN);
    } else {
        finte_memcpy(c->laddr6, l->laddr6, FNET_IP6_LEN);
    }
    c->snd_nxt = g_iss;
    c->snd_una = g_iss;
    g_iss += 0x10000;
    c->rcv_nxt = be32(p + 4) + 1;
    uint32_t syn_seq = c->snd_nxt++;
    if (tcp_emit(c, TCP_SYN | TCP_ACK, syn_seq, NULL, 0) != 0) {
        c->used = 0;
    }
}

int finte_net_tcp_open(void)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    tcp_sock_t *t = tcp_alloc();
    if (!t) {
        return FINTE_ERR_LIMIT;
    }
    t->state = TCP_CLOSED;
    t->family = 4;
    return (int)(t - g_tcp) + 1;
}

int finte_net_tcp_open6(void)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    tcp_sock_t *t = tcp_alloc();
    if (!t) {
        return FINTE_ERR_LIMIT;
    }
    t->state = TCP_CLOSED;
    t->family = 6;
    return (int)(t - g_tcp) + 1;
}

int finte_net_tcp_bind(int fd, uint32_t ip, uint16_t port)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return FINTE_ERR_INVAL;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used || t->listening || t->lport != 0 ||
        (ip != 0 && ip != NET_LOOPBACK && ip != g_info.ip)) {
        return FINTE_ERR_INVAL;
    }
    uint16_t p = tcp_alloc_port(port);
    if (p == 0) {
        return port ? FINTE_ERR_BUSY : FINTE_ERR_LIMIT;
    }
    t->lport = p;
    t->laddr = ip;
    return 0;
}

int finte_net_tcp_bind6(int fd, const uint8_t ip6[FNET_IP6_LEN],
                        uint16_t port)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS || !ip6) {
        return FINTE_ERR_INVAL;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used || t->listening || t->lport != 0) {
        return FINTE_ERR_INVAL;
    }
    if (!fnet_ip6_is_unspecified(ip6) &&
        !fnet_ip6_is_loopback(ip6) &&
        !fnet_ip6_equal(ip6, g_info.ip6)) {
        return FINTE_ERR_INVAL;
    }
    uint16_t p = tcp_alloc_port(port);
    if (p == 0) {
        return port ? FINTE_ERR_BUSY : FINTE_ERR_LIMIT;
    }
    t->lport = p;
    t->family = 6;
    finte_memcpy(t->laddr6, ip6, FNET_IP6_LEN);
    return 0;
}

int finte_net_tcp_listen(int fd, int backlog)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return FINTE_ERR_INVAL;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used || t->state != TCP_CLOSED) {
        return FINTE_ERR_INVAL;
    }
    if (t->lport == 0) {
        uint16_t p = tcp_alloc_port(0);
        if (p == 0) {
            return FINTE_ERR_LIMIT;
        }
        t->lport = p;
    }
    t->listening = 1;
    t->state = TCP_LISTEN;
    t->backlog = backlog > 0 ? backlog : 1;
    if (t->backlog > (int)TCP_SOCKS - 1) {
        t->backlog = (int)TCP_SOCKS - 1;
    }
    return 0;
}

int finte_net_tcp_accept(int fd, fnet_peer_t *peer, uint32_t timeout_ms)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return FINTE_ERR_INVAL;
    }
    tcp_sock_t *l = &g_tcp[fd - 1];
    if (!l->used || !l->listening) {
        return FINTE_ERR_INVAL;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    for (;;) {
        for (uint32_t i = 0; i < TCP_SOCKS; i++) {
            tcp_sock_t *c = &g_tcp[i];
            if (!c->used || c->parent != (uint32_t)fd) {
                continue;
            }
            if (c->state == TCP_CLOSED) {
                c->used = 0;
                continue;
            }
            if (c->state != TCP_ESTABLISHED &&
                c->state != TCP_CLOSE_WAIT) {
                continue;
            }
            c->parent = 0;
            if (peer) {
                finte_memset(peer, 0, sizeof(*peer));
                peer->family = c->family == 6 ? 10 : 2;
                peer->port = c->rport;
                if (c->family == 6) {
                    finte_memcpy(peer->addr.v6, c->rip6, FNET_IP6_LEN);
                } else {
                    peer->addr.v4 = c->rip;
                }
            }
            return (int)i + 1;
        }
        if (timeout_ms == 0 || hal_cycles() >= deadline) {
            return FINTE_ERR_AGAIN;
        }
        finte_net_poll();
        hal_yield();
    }
}

int finte_net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms)
{
    if (!g_up || port == 0) {
        return FINTE_ERR_NOENT;
    }
    tcp_sock_t *t = tcp_alloc();
    if (!t) {
        return FINTE_ERR_LIMIT;
    }
    uint16_t lport = tcp_alloc_port(0);
    if (lport == 0) {
        t->used = 0;
        return FINTE_ERR_LIMIT;
    }
    t->family = 4;
    t->state = TCP_SYN_SENT;
    t->rip = ip;
    t->laddr = ip == NET_LOOPBACK ? NET_LOOPBACK : g_info.ip;
    t->rport = port;
    t->lport = lport;
    t->snd_nxt = g_iss;
    t->snd_una = g_iss;
    g_iss += 0x10000;
    uint32_t syn_seq = t->snd_nxt++;
    if (tcp_emit(t, TCP_SYN, syn_seq, NULL, 0) != 0) {
        t->used = 0;
        return FINTE_ERR_IO;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    uint64_t retry = hal_cycles() + ms_cycles(500);
    while (hal_cycles() < deadline) {
        finte_net_poll();
        hal_yield();
        if (t->state == TCP_ESTABLISHED) {
            return (int)(t - g_tcp) + 1;
        }
        if (t->reset) {
            break;
        }
        if (hal_cycles() > retry) {
            (void)tcp_emit(t, TCP_SYN, t->snd_nxt - 1, NULL, 0);
            retry = hal_cycles() + ms_cycles(500);
        }
    }
    t->used = 0;
    return FINTE_ERR_IO;
}

int finte_net_tcp_connect6(const uint8_t ip6[FNET_IP6_LEN], uint16_t port,
                           uint32_t timeout_ms)
{
    if (!g_up || !ip6 || port == 0) {
        return FINTE_ERR_NOENT;
    }
    tcp_sock_t *t = tcp_alloc();
    if (!t) {
        return FINTE_ERR_LIMIT;
    }
    uint16_t lport = tcp_alloc_port(0);
    if (lport == 0) {
        t->used = 0;
        return FINTE_ERR_LIMIT;
    }
    t->family = 6;
    t->state = TCP_SYN_SENT;
    finte_memcpy(t->rip6, ip6, FNET_IP6_LEN);
    if (fnet_ip6_is_loopback(ip6)) {
        finte_memset(t->laddr6, 0, FNET_IP6_LEN);
        t->laddr6[15] = 1;
    } else {
        finte_memcpy(t->laddr6, g_info.ip6, FNET_IP6_LEN);
    }
    t->rport = port;
    t->lport = lport;
    t->snd_nxt = g_iss;
    t->snd_una = g_iss;
    g_iss += 0x10000;
    uint32_t syn_seq = t->snd_nxt++;
    if (tcp_emit(t, TCP_SYN, syn_seq, NULL, 0) != 0) {
        t->used = 0;
        return FINTE_ERR_IO;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    uint64_t retry = hal_cycles() + ms_cycles(500);
    while (hal_cycles() < deadline) {
        finte_net_poll();
        hal_yield();
        if (t->state == TCP_ESTABLISHED) {
            return (int)(t - g_tcp) + 1;
        }
        if (t->reset) {
            break;
        }
        if (hal_cycles() > retry) {
            (void)tcp_emit(t, TCP_SYN, t->snd_nxt - 1, NULL, 0);
            retry = hal_cycles() + ms_cycles(500);
        }
    }
    t->used = 0;
    return FINTE_ERR_IO;
}

int finte_net_tcp_send(int fd, const void *buf, size_t len,
                       uint32_t timeout_ms)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return FINTE_ERR_INVAL;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used || (t->state != TCP_ESTABLISHED &&
                     t->state != TCP_CLOSE_WAIT)) {
        return FINTE_ERR_INVAL;
    }
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
        if (chunk > 1400) {
            chunk = 1400;
        }
        uint32_t seq = t->snd_nxt;
        t->snd_nxt += (uint32_t)chunk;
        if (tcp_emit(t, TCP_ACK | TCP_PSH, seq, p + sent, chunk) != 0) {
            t->snd_nxt = seq;
            return FINTE_ERR_IO;
        }
        uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
        int acked = 0;
        int retried = 0;
        while (hal_cycles() < deadline) {
            finte_net_poll();
            hal_yield();
            if (t->snd_una >= t->snd_nxt) {
                acked = 1;
                break;
            }
            if (t->reset) {
                return FINTE_ERR_IO;
            }
            if (!retried &&
                hal_cycles() > deadline - ms_cycles(timeout_ms / 2)) {
                (void)tcp_emit(t, TCP_ACK | TCP_PSH, seq, p + sent, chunk);
                retried = 1;
            }
        }
        if (!acked) {
            return FINTE_ERR_IO;
        }
        sent += chunk;
    }
    return (int)sent;
}

int finte_net_tcp_recv(int fd, void *buf, size_t len, uint32_t timeout_ms)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return FINTE_ERR_INVAL;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used || t->listening) {
        return FINTE_ERR_INVAL;
    }
    uint64_t deadline = hal_cycles() + ms_cycles(timeout_ms);
    for (;;) {
        if (t->rxoff < t->rxlen) {
            size_t avail = t->rxlen - t->rxoff;
            if (avail > len) {
                avail = len;
            }
            finte_memcpy(buf, t->rx + t->rxoff, avail);
            t->rxoff += (uint32_t)avail;
            if (t->rxoff == t->rxlen) {
                t->rxoff = 0;
                t->rxlen = 0;
            }
            return (int)avail;
        }
        if (t->fin) {
            return 0;
        }
        if (t->reset) {
            return FINTE_ERR_IO;
        }
        if (hal_cycles() >= deadline) {
            return FINTE_ERR_NOENT;
        }
        finte_net_poll();
        hal_yield();
    }
}

void finte_net_tcp_close(int fd)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used) {
        return;
    }
    if (t->listening) {
        for (uint32_t i = 0; i < TCP_SOCKS; i++) {
            tcp_sock_t *c = &g_tcp[i];
            if (c->used && c->parent == (uint32_t)fd) {
                c->used = 0;
                c->state = TCP_CLOSED;
                c->parent = 0;
            }
        }
    } else if (t->state == TCP_ESTABLISHED ||
               t->state == TCP_CLOSE_WAIT) {
        uint32_t seq = t->snd_nxt++;
        (void)tcp_emit(t, TCP_FIN | TCP_ACK, seq, NULL, 0);
        /* A client may close as soon as its FIN is on the wire; the peer
         * acknowledges it independently. Do not block a syscall on it. */
        for (int i = 0; i < 4; i++) {
            finte_net_poll();
        }
    }
    t->used = 0;
    t->state = TCP_CLOSED;
    t->listening = 0;
}

int finte_net_tcp_readable(int fd)
{
    if (fd <= 0 || fd > (int)TCP_SOCKS) {
        return 0;
    }
    tcp_sock_t *t = &g_tcp[fd - 1];
    if (!t->used) {
        return 0;
    }
    if (t->listening) {
        return tcp_pending_count(fd) > 0;
    }
    return t->rxoff < t->rxlen || t->fin || t->reset;
}

static int parse_ip(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int parts = 0;
    while (*s) {
        uint32_t n = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            n = n * 10 + (uint32_t)(*s - '0');
            s++;
            digits++;
        }
        if (digits == 0 || n > 255 || parts >= 4) {
            return -1;
        }
        v = (v << 8) | n;
        parts++;
        if (*s == '.') {
            s++;
        } else {
            break;
        }
    }
    if (parts != 4 || *s != 0) {
        return -1;
    }
    *out = v;
    return 0;
}

static void print_ip(uint32_t ip, char *buf, size_t cap)
{
    finte_format(buf, cap, "%u.%u.%u.%u", (ip >> 24) & 0xFF,
                 (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
}

static void print_ip6(const uint8_t *ip, char *buf, size_t cap)
{
    finte_format(buf, cap, "%x:%x:%x:%x:%x:%x:%x:%x",
                 be16(ip + 0), be16(ip + 2), be16(ip + 4), be16(ip + 6),
                 be16(ip + 8), be16(ip + 10), be16(ip + 12), be16(ip + 14));
}

static void print_mac(const uint8_t *mac, char *buf, size_t cap)
{
    finte_format(buf, cap, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1],
                 mac[2], mac[3], mac[4], mac[5]);
}

static void net_test(uint16_t port)
{
    char line[128];
    uint32_t gw = g_info.gateway;
    uint8_t mac[6];
    if (finte_net_arp(gw, mac, 2000) != 0) {
        net_print("net: gateway ARP failed\n");
        return;
    }
    print_mac(mac, line, sizeof(line));
    net_print("net: gateway ");
    net_print(line);
    net_print("\n");
    int fd = finte_net_tcp_connect(gw, port, 4000);
    if (fd <= 0) {
        net_print("net: TCP connect failed\n");
        return;
    }
    const char *hello = "finte-hello";
    if (finte_net_tcp_send(fd, hello, finte_strlen(hello), 2000) < 0) {
        net_print("net: TCP send failed\n");
        finte_net_tcp_close(fd);
        return;
    }
    char reply[128];
    int n = finte_net_tcp_recv(fd, reply, sizeof(reply) - 1, 4000);
    if (n <= 0) {
        net_print("net: TCP receive failed\n");
        finte_net_tcp_close(fd);
        return;
    }
    reply[n] = 0;
    net_print("net: received ");
    net_print(reply);
    net_print("\n");
    finte_net_tcp_close(fd);
    net_print("net test: OK\n");
}

void finte_net_command(int argc, char **argv)
{
    if (finte_net_init() != 0) {
        net_print("net: no supported NIC found\n");
        return;
    }
    const char *sub = argc > 1 ? argv[1] : "info";
    char line[128];
    if (finte_strcmp(sub, "info") == 0) {
        print_mac(g_info.mac, line, sizeof(line));
        net_print("net: mac ");
        net_print(line);
        print_ip(g_info.ip, line, sizeof(line));
        net_print(" ip ");
        net_print(line);
        print_ip(g_info.mask, line, sizeof(line));
        net_print(" mask ");
        net_print(line);
        print_ip(g_info.gateway, line, sizeof(line));
        net_print(" gateway ");
        net_print(line);
        print_ip6(g_info.ip6, line, sizeof(line));
        net_print(" ip6 ");
        net_print(line);
        if (g_info.dns_count) {
            print_ip(g_info.dns[0], line, sizeof(line));
            net_print(" dns ");
            net_print(line);
        }
        net_print(g_info.dhcp ? " dhcp 1\n" : " dhcp 0\n");
        return;
    }
    if (finte_strcmp(sub, "config") == 0 && argc >= 5) {
        uint32_t ip = 0, mask = 0, gw = 0, dns = 0;
        if (parse_ip(argv[2], &ip) != 0 || parse_ip(argv[3], &mask) != 0 ||
            parse_ip(argv[4], &gw) != 0 ||
            (argc >= 6 && parse_ip(argv[5], &dns) != 0)) {
            net_print("net: bad address\n");
            return;
        }
        finte_net_config(ip, mask, gw);
        g_info.dhcp = 0;
        if (argc >= 6) {
            finte_net_set_dns(dns);
        }
        net_print("net: configured\n");
        return;
    }
    if (finte_strcmp(sub, "dhcp") == 0) {
        uint32_t timeout = 5000;
        if (argc >= 3) {
            timeout = 0;
            for (const char *p = argv[2]; *p; p++) {
                if (*p < '0' || *p > '9') {
                    net_print("net: bad timeout\n");
                    return;
                }
                timeout = timeout * 10 + (uint32_t)(*p - '0');
            }
        }
        if (finte_net_dhcp(timeout) != 0) {
            net_print("net: dhcp failed\n");
            return;
        }
        print_ip(g_info.ip, line, sizeof(line));
        net_print("net: dhcp ip ");
        net_print(line);
        print_ip(g_info.mask, line, sizeof(line));
        net_print(" mask ");
        net_print(line);
        print_ip(g_info.gateway, line, sizeof(line));
        net_print(" gateway ");
        net_print(line);
        if (g_info.dns_count) {
            print_ip(g_info.dns[0], line, sizeof(line));
            net_print(" dns ");
            net_print(line);
        }
        finte_format(line, sizeof(line), " lease %u\n",
                     (unsigned)g_info.lease_secs);
        net_print(line);
        return;
    }
    if (finte_strcmp(sub, "dns") == 0 && argc >= 3) {
        uint32_t dns = 0;
        if (parse_ip(argv[2], &dns) != 0) {
            net_print("net: bad address\n");
            return;
        }
        finte_net_set_dns(dns);
        net_print("net: dns configured\n");
        return;
    }
    if (finte_strcmp(sub, "resolve") == 0 && argc >= 3) {
        uint32_t ip = 0;
        if (finte_net_resolve(argv[2], &ip, 5000) != 0) {
            net_print("net: resolve failed\n");
            return;
        }
        print_ip(ip, line, sizeof(line));
        net_print("net: ");
        net_print(argv[2]);
        net_print(" ");
        net_print(line);
        net_print("\n");
        return;
    }
    if (finte_strcmp(sub, "arp") == 0 && argc >= 3) {
        uint32_t ip = 0;
        uint8_t mac[6];
        if (parse_ip(argv[2], &ip) != 0) {
            net_print("net: bad address\n");
            return;
        }
        if (finte_net_arp(ip, mac, 2000) != 0) {
            net_print("net: no ARP reply\n");
            return;
        }
        print_mac(mac, line, sizeof(line));
        net_print("net: ");
        net_print(line);
        net_print("\n");
        return;
    }
    if (finte_strcmp(sub, "ping") == 0 && argc >= 3) {
        uint32_t ip = 0;
        if (parse_ip(argv[2], &ip) != 0 &&
            finte_net_resolve(argv[2], &ip, 5000) != 0) {
            net_print("net: resolve failed\n");
            return;
        }
        if (finte_net_ping(ip, 2000) == 0) {
            net_print("net: ping reply\n");
        } else {
            net_print("net: ping timeout\n");
        }
        return;
    }
    if (finte_strcmp(sub, "test") == 0) {
        uint32_t port = 45678;
        if (argc >= 3) {
            port = 0;
            for (const char *p = argv[2]; *p; p++) {
                if (*p < '0' || *p > '9') {
                    net_print("net: bad port\n");
                    return;
                }
                port = port * 10 + (uint32_t)(*p - '0');
            }
        }
        net_test((uint16_t)port);
        return;
    }
    net_print("usage: net info | net config <ip> <mask> <gw> [dns] | "
              "net dhcp | net dns <ip> | net resolve <host> | "
              "net arp <ip> | net ping <ip|host> | net test [port]\n");
}
