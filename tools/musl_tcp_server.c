/* Linux TCP server/client fixture: bind, listen, accept4/accept, exchange. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define TCP_PORT 45680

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

static int connect_loopback(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("tcp client socket");
        return -1;
    }
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(TCP_PORT);
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
        perror("tcp connect");
        close(fd);
        return -1;
    }
    return fd;
}

static int exchange(int client, int server, const char *request,
                    const char *reply, char *got, size_t cap)
{
    if (write_n(client, request, strlen(request)) != 0) {
        printf("tcp client write failed\n");
        return -1;
    }
    if (read_n(server, got, strlen(request)) != 0) {
        printf("tcp server read failed\n");
        return -1;
    }
    got[strlen(request)] = 0;
    if (strcmp(got, request) != 0) {
        printf("tcp request mismatch: %s\n", got);
        return -1;
    }
    if (write_n(server, reply, strlen(reply)) != 0) {
        printf("tcp server write failed\n");
        return -1;
    }
    if (read_n(client, got, strlen(reply)) != 0) {
        printf("tcp client read failed\n");
        return -1;
    }
    got[strlen(reply)] = 0;
    if (strcmp(got, reply) != 0) {
        printf("tcp reply mismatch: %s\n", got);
        return -1;
    }
    return 0;
}

int main(void)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        perror("tcp listen socket");
        return 1;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(TCP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("tcp bind");
        close(lfd);
        return 1;
    }
    if (listen(lfd, 8) != 0) {
        perror("tcp listen");
        close(lfd);
        return 1;
    }

    int c1 = connect_loopback();
    if (c1 < 0) {
        close(lfd);
        return 1;
    }
    struct sockaddr_in peer;
    socklen_t peerlen = sizeof(peer);
    int s1 = accept4(lfd, (struct sockaddr *)&peer, &peerlen, SOCK_CLOEXEC);
    if (s1 < 0) {
        perror("tcp accept4");
        close(c1);
        close(lfd);
        return 1;
    }
    char name[64];
    if (!inet_ntop(AF_INET, &peer.sin_addr, name, sizeof(name))) {
        strcpy(name, "?");
    }
    printf("tcp accept4 peer=%s:%u addrlen=%u\n", name,
           (unsigned)ntohs(peer.sin_port), (unsigned)peerlen);

    char buf[64];
    if (exchange(c1, s1, "ping", "pong", buf, sizeof(buf)) != 0) {
        close(s1);
        close(c1);
        close(lfd);
        return 1;
    }
    close(s1);
    close(c1);

    int c2 = connect_loopback();
    if (c2 < 0) {
        close(lfd);
        return 1;
    }
    int s2 = accept(lfd, NULL, NULL);
    if (s2 < 0) {
        perror("tcp accept");
        close(c2);
        close(lfd);
        return 1;
    }
    if (exchange(c2, s2, "hello", "world", buf, sizeof(buf)) != 0) {
        close(s2);
        close(c2);
        close(lfd);
        return 1;
    }
    close(s2);
    close(c2);
    close(lfd);
    printf("tcp exchanges=2\n");
    printf("tcp server: OK\n");
    return 0;
}
