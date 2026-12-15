/* Echo test service. Runs with only its request/reply channel capabilities
 * after dropping the bootstrap namespace capability and narrowing rights. */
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

    /* The supervisor keeps bootstrap/namespace capabilities only through
     * exec; the echo service keeps just its request/reply endpoints. */
    for (int i = 0; i < CAP_MAX_SLOTS; i++) {
        if (i != req && i != rep) {
            (void)cap_drop(i);
        }
    }
    (void)cap_mask_type(CAP_TYPE_CHANNEL, CAP_RIGHT_SEND | CAP_RIGHT_RECV);
    (void)cap_mask_type(CAP_TYPE_ENDPOINT, CAP_RIGHT_SEND | CAP_RIGHT_RECV);

    for (;;) {
        char reqbuf[32];
        unsigned tag = 0;
        long n = ipc_recv_tag(req, reqbuf, sizeof(reqbuf), &tag);
        if (n < 0) {
            return 0;
        }
        const char *reply = "OK";
        if (n >= 4 && memcmp(reqbuf, "ping", 4) == 0) {
            reply = "pong";
        } else if (n >= 4 && memcmp(reqbuf, "auth", 4) == 0) {
            int fd = open("/hello.txt", O_RDONLY);
            if (fd >= 0) {
                close(fd);
                reply = "LEAK";
            } else {
                reply = "DENIED";
            }
        } else if (n >= 3 && memcmp(reqbuf, "log", 3) == 0) {
            long w = write(1, "x", 1);
            reply = w < 0 ? "DENIED" : "LEAK";
        }
        (void)ipc_send_tag(rep, reply, strlen(reply), tag);
    }
}
