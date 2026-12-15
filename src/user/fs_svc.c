/* Filesystem-like test service. Holds a read-only namespace capability and
 * serves file reads over its request/reply channels; write requests are
 * denied by the namespace rights. */
#include <service.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int req = argc > 1 ? atoi(argv[1]) : -1;
    int rep = argc > 2 ? atoi(argv[2]) : -1;
    if (req < 0 || req >= CAP_MAX_SLOTS || rep < 0 || rep >= CAP_MAX_SLOTS) {
        return 2;
    }

    (void)cap_mask_type(CAP_TYPE_NAMESPACE, CAP_RIGHT_READ);
    (void)cap_mask_type(CAP_TYPE_CHANNEL, CAP_RIGHT_SEND | CAP_RIGHT_RECV);

    for (;;) {
        char reqbuf[32];
        long n = ipc_recv(req, reqbuf, sizeof(reqbuf));
        if (n < 0) {
            return 0;
        }
        char reply[32];
        long rlen = 0;
        if (n >= 2 && reqbuf[0] == 'W' && reqbuf[1] == ':') {
            char path[32];
            long plen = n - 2;
            while (plen > 0 && (reqbuf[2 + plen - 1] == '\n' ||
                                reqbuf[2 + plen - 1] == '\r')) {
                plen--;
            }
            if (plen <= 0 || plen >= (long)sizeof(path)) {
                memcpy(reply, "ERR", 3);
                rlen = 3;
            } else {
                memcpy(path, reqbuf + 2, (size_t)plen);
                path[plen] = 0;
                int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
                if (fd >= 0) {
                    close(fd);
                    memcpy(reply, "LEAK", 4);
                    rlen = 4;
                } else {
                    memcpy(reply, "DENIED", 6);
                    rlen = 6;
                }
            }
        } else {
            char path[32];
            long plen = n;
            while (plen > 0 &&
                   (reqbuf[plen - 1] == '\n' || reqbuf[plen - 1] == '\r')) {
                plen--;
            }
            if (plen <= 0 || plen >= (long)sizeof(path)) {
                memcpy(reply, "ERR", 3);
                rlen = 3;
            } else {
                memcpy(path, reqbuf, (size_t)plen);
                path[plen] = 0;
                int fd = open(path, O_RDONLY);
                if (fd < 0) {
                    memcpy(reply, "ERR", 3);
                    rlen = 3;
                } else {
                    long got = read(fd, reply, sizeof(reply));
                    close(fd);
                    if (got < 0) {
                        memcpy(reply, "ERR", 3);
                        rlen = 3;
                    } else {
                        rlen = got;
                    }
                }
            }
        }
        (void)ipc_send(rep, reply, (size_t)rlen);
    }
}
