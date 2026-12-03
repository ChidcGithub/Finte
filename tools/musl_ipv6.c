/* Linux IPv6 loopback fixture: AF_INET6 TCP and UDP over ::1. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define TCP6_PORT 45681
#define UDP6_PORT 45682

static int read_n(int fd, char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, buf + off, len - off);
        if (n <= 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int write_n(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n <= 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void fill_addr6(struct sockaddr_in6 *sa, uint16_t port)
{
    memset(sa, 0, sizeof(*sa));
    sa->sin6_family = AF_INET6;
    sa->sin6_port = htons(port);
    sa->sin6_addr = in6addr_loopback;
}

static int tcp_test(void)
{
    int lfd = socket(AF_INET6, SOCK_STREAM, 0);
    if (lfd < 0) {
        perror("ipv6 tcp socket");
        return -1;
    }
    struct sockaddr_in6 sa;
    fill_addr6(&sa, TCP6_PORT);
    if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        perror("ipv6 tcp bind");
        close(lfd);
        return -1;
    }
    if (listen(lfd, 4) != 0) {
        perror("ipv6 tcp listen");
        close(lfd);
        return -1;
    }
    int cfd = socket(AF_INET6, SOCK_STREAM, 0);
    if (cfd < 0 || connect(cfd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        perror("ipv6 tcp connect");
        close(cfd);
        close(lfd);
        return -1;
    }
    struct sockaddr_in6 peer;
    socklen_t plen = sizeof(peer);
    int afd = accept(lfd, (struct sockaddr *)&peer, &plen);
    if (afd < 0) {
        perror("ipv6 tcp accept");
        close(cfd);
        close(lfd);
        return -1;
    }
    char text[64];
    if (write_n(cfd, "ping6", 5) != 0 || read_n(afd, text, 5) != 0 ||
        memcmp(text, "ping6", 5) != 0) {
        printf("ipv6 tcp request failed\n");
        close(afd);
        close(cfd);
        close(lfd);
        return -1;
    }
    if (write_n(afd, "pong6", 5) != 0 || read_n(cfd, text, 5) != 0 ||
        memcmp(text, "pong6", 5) != 0) {
        printf("ipv6 tcp reply failed\n");
        close(afd);
        close(cfd);
        close(lfd);
        return -1;
    }
    char peer_ip[64];
    if (!inet_ntop(AF_INET6, &peer.sin6_addr, peer_ip, sizeof(peer_ip)) ||
        strcmp(peer_ip, "::1") != 0) {
        printf("ipv6 tcp peer=%s\n", peer_ip);
        close(afd);
        close(cfd);
        close(lfd);
        return -1;
    }
    close(afd);
    close(cfd);
    close(lfd);
    return 0;
}

static int udp_test(void)
{
    int sfd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (sfd < 0) {
        perror("ipv6 udp server socket");
        return -1;
    }
    struct sockaddr_in6 sa;
    fill_addr6(&sa, UDP6_PORT);
    if (bind(sfd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        perror("ipv6 udp bind");
        close(sfd);
        return -1;
    }
    int cfd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (cfd < 0) {
        close(sfd);
        return -1;
    }
    const char *msg = "udp6";
    if (sendto(cfd, msg, strlen(msg), 0, (struct sockaddr *)&sa,
               sizeof(sa)) != (ssize_t)strlen(msg)) {
        printf("ipv6 udp send failed\n");
        close(cfd);
        close(sfd);
        return -1;
    }
    char buf[64];
    struct sockaddr_in6 from;
    socklen_t fromlen = sizeof(from);
    ssize_t n = recvfrom(sfd, buf, sizeof(buf) - 1, 0,
                         (struct sockaddr *)&from, &fromlen);
    if (n != (ssize_t)strlen(msg) || memcmp(buf, msg, (size_t)n) != 0) {
        printf("ipv6 udp receive failed n=%ld\n", (long)n);
        close(cfd);
        close(sfd);
        return -1;
    }
    char from_ip[64];
    if (!inet_ntop(AF_INET6, &from.sin6_addr, from_ip, sizeof(from_ip)) ||
        strcmp(from_ip, "::1") != 0) {
        printf("ipv6 udp peer=%s\n", from_ip);
        close(cfd);
        close(sfd);
        return -1;
    }
    if (sendto(sfd, "reply6", 6, 0, (struct sockaddr *)&from,
               fromlen) != 6) {
        printf("ipv6 udp reply failed\n");
        close(cfd);
        close(sfd);
        return -1;
    }
    n = recvfrom(cfd, buf, sizeof(buf) - 1, 0, NULL, NULL);
    if (n != 6 || memcmp(buf, "reply6", 6) != 0) {
        printf("ipv6 udp reply receive failed n=%ld\n", (long)n);
        close(cfd);
        close(sfd);
        return -1;
    }
    close(cfd);
    close(sfd);
    return 0;
}

static int resolve_test(void)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET6;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo("localhost", "45681", &hints, &res);
    if (rc != 0 || !res) {
        printf("ipv6 getaddrinfo failed rc=%d\n", rc);
        return -1;
    }
    struct sockaddr_in6 *sa = (struct sockaddr_in6 *)res->ai_addr;
    char text[64];
    int ok = sa && sa->sin6_family == AF_INET6 &&
             inet_ntop(AF_INET6, &sa->sin6_addr, text, sizeof(text)) &&
             strcmp(text, "::1") == 0;
    freeaddrinfo(res);
    if (!ok) {
        printf("ipv6 getaddrinfo address mismatch\n");
        return -1;
    }
    printf("ipv6 getaddrinfo=::1\n");
    return 0;
}

int main(void)
{
    if (resolve_test() != 0 || tcp_test() != 0 || udp_test() != 0) {
        printf("ipv6 loopback: FAILED\n");
        return 1;
    }
    printf("ipv6 tcp=ping6/pong6 udp=udp6/reply6\n");
    printf("ipv6 loopback: OK\n");
    return 0;
}
