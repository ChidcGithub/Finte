/* musl getaddrinfo + UDP test for the Linux personality. */
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define UDP_PORT 45679

static int resolve(const char *name)
{
    struct addrinfo hints;
    struct addrinfo *res = 0;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    int rc = getaddrinfo(name, "80", &hints, &res);
    if (rc != 0 || !res) {
        printf("getaddrinfo %s failed rc=%d\n", name, rc);
        return -1;
    }
    char ip[64];
    struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
    if (!inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) {
        freeaddrinfo(res);
        return -1;
    }
    printf("getaddrinfo %s %s\n", name, ip);
    freeaddrinfo(res);
    return 0;
}

int main(void)
{
    int ok = 1;
    if (resolve("localhost") != 0) {
        ok = 0;
    }
    if (resolve("example.com") != 0) {
        ok = 0;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        printf("udp socket failed\n");
        return 1;
    }
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(UDP_PORT);
    inet_pton(AF_INET, "10.0.2.2", &dst.sin_addr);
    const char *msg = "finte-udp";
    if (sendto(fd, msg, strlen(msg), 0, (struct sockaddr *)&dst,
               sizeof(dst)) != (ssize_t)strlen(msg)) {
        printf("udp sendto failed\n");
        close(fd);
        return 1;
    }
    char reply[128];
    struct sockaddr_in from;
    socklen_t fromlen = sizeof(from);
    ssize_t n = recvfrom(fd, reply, sizeof(reply) - 1, 0,
                         (struct sockaddr *)&from, &fromlen);
    close(fd);
    if (n <= 0) {
        printf("udp recvfrom failed\n");
        return 1;
    }
    reply[n] = 0;
    char ip[64];
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
    printf("udp from %s:%u %s\n", ip, (unsigned)ntohs(from.sin_port), reply);
    if (strcmp(reply, "udp-from-host") != 0) {
        ok = 0;
    }
    if (!ok) {
        printf("linux net: FAILED\n");
        return 1;
    }
    printf("linux net: OK\n");
    return 0;
}
