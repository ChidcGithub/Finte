/* IPv4 networking: Ethernet, ARP, ICMP, UDP and a small TCP client.
 *
 * The hardware layer is a frame device: fnet_hw_init() fills a MAC address
 * and send/recv callbacks. The x86 PCnet driver provides the strong symbol;
 * other platforms link the weak stub below. All protocol work is polled. */
#include "finte/net.h"
#include "finte/hal.h"

#define ETH_ARP 0x0806u
#define ETH_IP 0x0800u
#define IP_ICMP 1u
#define IP_TCP 6u
#define IP_UDP 17u

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u

#define ARP_ENTRIES 8u
#define TCP_SOCKS 4u
#define TCP_RX_MAX 4096u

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
    uint32_t rip;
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

enum {
    TCP_CLOSED = 0,
    TCP_SYN_SENT,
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
static tcp_sock_t g_tcp[TCP_SOCKS];
static uint16_t g_next_port = 49152;
static uint32_t g_ip_id = 1;
static uint32_t g_iss = 0x12340000;
static uint32_t g_ping_id;
static uint32_t g_ping_seq;
static int g_ping_reply;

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

static void tcp_rx(uint32_t src, const uint8_t *p, size_t len);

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
    if (dst != g_info.ip && dst != 0xFFFFFFFFu) {
        return;
    }
    uint32_t src = be32(p + 12);
    const uint8_t *payload = p + ihl;
    size_t plen = total - ihl;
    if (p[9] == IP_ICMP) {
        icmp_rx(src, payload, plen);
    } else if (p[9] == IP_TCP) {
        tcp_rx(src, payload, plen);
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

int net_ip_send(uint32_t dst, uint8_t proto, const void *data, size_t len)
{
    uint8_t mac[6];
    uint32_t next = ((dst & g_info.mask) == (g_info.ip & g_info.mask))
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
    if (len > FNET_MTU - 20) {
        return -1;
    }
    uint8_t pkt[20 + FNET_MTU];
    pkt[0] = 0x45;
    pkt[1] = 0;
    put16(pkt + 2, (uint16_t)(20 + len));
    put16(pkt + 4, (uint16_t)(g_ip_id++ & 0xFFFF));
    put16(pkt + 6, 0x4000);
    pkt[8] = 64;
    pkt[9] = proto;
    put16(pkt + 10, 0);
    put32(pkt + 12, g_info.ip);
    put32(pkt + 16, dst);
    put16(pkt + 10, csum_finish(csum_add(0, pkt, 20)));
    finte_memcpy(pkt + 20, data, len);
    return eth_send(mac, ETH_IP, pkt, 20 + len);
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

static tcp_sock_t *tcp_find(uint16_t lport, uint32_t rip, uint16_t rport)
{
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        tcp_sock_t *t = &g_tcp[i];
        if (t->used && t->lport == lport && t->rip == rip &&
            t->rport == rport) {
            return t;
        }
    }
    return NULL;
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
    put16(seg + 16, tcp_csum(g_info.ip, t->rip, seg, 20 + len));
    return net_ip_send(t->rip, IP_TCP, seg, 20 + len);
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

static void tcp_rx(uint32_t src, const uint8_t *p, size_t len)
{
    if (len < 20) {
        return;
    }
    uint16_t sport = be16(p);
    uint16_t dport = be16(p + 2);
    tcp_sock_t *t = tcp_find(dport, src, sport);
    if (!t) {
        return;
    }
    if (tcp_csum(src, g_info.ip, p, len) != 0) {
        return;
    }
    tcp_handle(t, p, len);
}

int finte_net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms)
{
    if (!g_up) {
        return FINTE_ERR_NOENT;
    }
    tcp_sock_t *t = NULL;
    for (uint32_t i = 0; i < TCP_SOCKS; i++) {
        if (!g_tcp[i].used) {
            t = &g_tcp[i];
            break;
        }
    }
    if (!t) {
        return FINTE_ERR_LIMIT;
    }
    finte_memset(t, 0, sizeof(*t));
    t->used = 1;
    t->state = TCP_SYN_SENT;
    t->rip = ip;
    t->rport = port;
    t->lport = g_next_port++;
    if (g_next_port < 49152) {
        g_next_port = 49152;
    }
    t->snd_nxt = g_iss;
    t->snd_una = g_iss;
    g_iss += 0x10000;
    if (tcp_emit(t, TCP_SYN, t->snd_nxt, NULL, 0) != 0) {
        t->used = 0;
        return FINTE_ERR_IO;
    }
    t->snd_nxt++;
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
        if (tcp_emit(t, TCP_ACK | TCP_PSH, seq, p + sent, chunk) != 0) {
            return FINTE_ERR_IO;
        }
        t->snd_nxt += (uint32_t)chunk;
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
    if (!t->used) {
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
    if (t->state == TCP_ESTABLISHED || t->state == TCP_CLOSE_WAIT) {
        (void)tcp_emit(t, TCP_FIN | TCP_ACK, t->snd_nxt, NULL, 0);
        t->snd_nxt++;
        /* A client may close as soon as its FIN is on the wire; the peer
         * acknowledges it independently. Do not block a syscall on it. */
        for (int i = 0; i < 4; i++) {
            finte_net_poll();
        }
    }
    t->used = 0;
    t->state = TCP_CLOSED;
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
        net_print("\n");
        return;
    }
    if (finte_strcmp(sub, "config") == 0 && argc >= 5) {
        uint32_t ip = 0, mask = 0, gw = 0;
        if (parse_ip(argv[2], &ip) != 0 || parse_ip(argv[3], &mask) != 0 ||
            parse_ip(argv[4], &gw) != 0) {
            net_print("net: bad address\n");
            return;
        }
        finte_net_config(ip, mask, gw);
        net_print("net: configured\n");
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
        if (parse_ip(argv[2], &ip) != 0) {
            net_print("net: bad address\n");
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
    net_print("usage: net info | net config <ip> <mask> <gw> | "
              "net arp <ip> | net ping <ip> | net test [port]\n");
}
