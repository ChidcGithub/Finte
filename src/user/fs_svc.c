/* User-space filesystem service.
 *
 * Holds a namespace capability (cap 0 from the supervisor bundle), enforces
 * the namespace view and path normalization in user space, and asks the
 * kernel low-level FS primitives to return object-bound file capabilities for
 * clients. It also keeps the simple read/write-denial RPC used by init's
 * self-check. */
#include <service.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int append_segments(char *out, size_t cap, size_t *used, const char *s)
{
    while (*s) {
        while (*s == '/') {
            s++;
        }
        if (!*s) {
            break;
        }
        const char *start = s;
        while (*s && *s != '/') {
            s++;
        }
        size_t len = (size_t)(s - start);
        if (len == 1 && start[0] == '.') {
            continue;
        }
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            return -1;
        }
        if (*used + 1u + len + 1u > cap) {
            return -1;
        }
        out[(*used)++] = '/';
        memcpy(out + *used, start, len);
        *used += len;
    }
    return 0;
}

static int normalize_path(const char *root, const char *path, char *out,
                          size_t cap)
{
    if (!root || !path || root[0] != '/' || cap < 2) {
        return -1;
    }
    size_t used = 0;
    if (append_segments(out, cap, &used, root) != 0 ||
        append_segments(out, cap, &used, path) != 0) {
        return -1;
    }
    if (used == 0) {
        out[used++] = '/';
    }
    out[used] = 0;
    return 0;
}

static void copy_path(char *dst, size_t cap, const char *src, long len)
{
    if (len < 0) {
        len = 0;
    }
    if ((size_t)len >= cap) {
        len = (long)(cap - 1);
    }
    if (len > 0) {
        memcpy(dst, src, (size_t)len);
    }
    dst[len] = 0;
}

int main(int argc, char **argv)
{
    int req = argc > 1 ? atoi(argv[1]) : -1;
    int rep = argc > 2 ? atoi(argv[2]) : -1;
    if (req < 0 || req >= CAP_MAX_SLOTS || rep < 0 || rep >= CAP_MAX_SLOTS) {
        return 2;
    }
    char root[96];
    if (fs_ns_root(0, root, sizeof(root)) < 0 || root[0] != '/') {
        return 3;
    }

    (void)cap_mask_type(CAP_TYPE_NAMESPACE, CAP_RIGHT_READ);
    (void)cap_mask_type(CAP_TYPE_CHANNEL, CAP_RIGHT_SEND | CAP_RIGHT_RECV);
    (void)cap_mask_type(CAP_TYPE_ENDPOINT, CAP_RIGHT_SEND | CAP_RIGHT_RECV);

    for (;;) {
        char reqbuf[32];
        unsigned tag = 0;
        long n = ipc_recv_tag(req, reqbuf, sizeof(reqbuf), &tag);
        if (n < 0) {
            return 0;
        }
        char full[96];
        char reply[32];
        long rlen = 0;
        if (n >= 4 && reqbuf[0] == 'O' && reqbuf[1] == ':' &&
            reqbuf[3] == ':' && (reqbuf[2] == 'R' || reqbuf[2] == 'W')) {
            char path[32];
            copy_path(path, sizeof(path), reqbuf + 4, n - 4);
            unsigned flags = reqbuf[2] == 'R' ? O_RDONLY
                                              : (O_WRONLY | O_CREAT);
            int cap = -1;
            if (normalize_path(root, path, full, sizeof(full)) == 0) {
                cap = fs_open_cap(0, full, flags);
            }
            if (cap >= 0) {
                (void)cap_send_tag(rep, cap, tag);
                (void)cap_drop(cap);
            } else {
                (void)ipc_send_tag(rep, "ERR", 3, tag);
            }
            continue;
        }
        if (n >= 2 && reqbuf[0] == 'S' && reqbuf[1] == ':') {
            char path[32];
            copy_path(path, sizeof(path), reqbuf + 2, n - 2);
            fs_stat_t st;
            if (normalize_path(root, path, full, sizeof(full)) == 0 &&
                fs_stat_cap(0, full, &st) == 0) {
                (void)ipc_send_tag(rep, &st, sizeof(st), tag);
            } else {
                (void)ipc_send_tag(rep, "ERR", 3, tag);
            }
            continue;
        }
        if (n >= 2 && reqbuf[0] == 'W' && reqbuf[1] == ':') {
            char path[32];
            copy_path(path, sizeof(path), reqbuf + 2, n - 2);
            int cap = -1;
            if (normalize_path(root, path, full, sizeof(full)) == 0) {
                cap = fs_open_cap(0, full, O_WRONLY | O_CREAT | O_TRUNC);
            }
            if (cap >= 0) {
                (void)cap_drop(cap);
                memcpy(reply, "LEAK", 4);
                rlen = 4;
            } else {
                memcpy(reply, "DENIED", 6);
                rlen = 6;
            }
            (void)ipc_send_tag(rep, reply, (size_t)rlen, tag);
            continue;
        } else {
            char path[32];
            copy_path(path, sizeof(path), reqbuf, n);
            int cap = -1;
            if (normalize_path(root, path, full, sizeof(full)) == 0) {
                cap = fs_open_cap(0, full, O_RDONLY);
            }
            if (cap >= 0) {
                int fd = fd_from_cap(cap);
                long got = fd >= 0 ? read(fd, reply, sizeof(reply)) : -1;
                if (fd >= 0) {
                    close(fd);
                }
                (void)cap_drop(cap);
                if (got >= 0) {
                    (void)ipc_send_tag(rep, reply, (size_t)got, tag);
                    continue;
                }
            }
            (void)ipc_send_tag(rep, "ERR", 3, tag);
        }
    }
}
