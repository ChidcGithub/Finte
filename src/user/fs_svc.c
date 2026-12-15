/* User-space filesystem service.
 *
 * Holds the read-only root namespace (cap 0) and, when the supervisor policy
 * grants the `writable` flag, the scoped writable namespace (cap 3, rooted at
 * /tmp by the kernel bootstrap bundle). Path normalization and escape
 * rejection happen here; the kernel low-level FS primitives still verify that
 * every path stays inside the selected namespace capability and enforce its
 * READ/WRITE rights before returning object-bound file capabilities or
 * performing rename/unlink mutations. */
#include <service.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FS_NS_CAP 0
#define FS_WRITE_NS_CAP 3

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

static int copy_path(char *dst, size_t cap, const char *src, long len)
{
    if (len <= 0 || (size_t)len >= cap) {
        return -1;
    }
    memcpy(dst, src, (size_t)len);
    dst[len] = 0;
    return 0;
}

static int write_reply(int rep, const char *text, unsigned tag)
{
    return ipc_send_tag(rep, text, strlen(text), tag) >= 0 ? 0 : -1;
}

static int small_write(const char *full, const char *data, size_t dlen)
{
    int cap = fs_open_cap(FS_WRITE_NS_CAP, full,
                          O_WRONLY | O_CREAT | O_TRUNC);
    if (cap < 0) {
        return -1;
    }
    int fd = fd_from_cap(cap);
    long written = fd >= 0 ? write(fd, data, dlen) : -1;
    if (fd >= 0) {
        close(fd);
    }
    (void)cap_drop(cap);
    return written == (long)dlen ? 0 : -1;
}

int main(int argc, char **argv)
{
    int req = argc > 1 ? atoi(argv[1]) : -1;
    int rep = argc > 2 ? atoi(argv[2]) : -1;
    if (req < 0 || req >= CAP_MAX_SLOTS || rep < 0 || rep >= CAP_MAX_SLOTS) {
        return 2;
    }
    char root[96];
    if (fs_ns_root(FS_NS_CAP, root, sizeof(root)) < 0 || root[0] != '/') {
        return 3;
    }
    char write_root[96];
    int have_write = fs_ns_root(FS_WRITE_NS_CAP, write_root,
                                sizeof(write_root)) >= 0 &&
                     write_root[0] == '/';

    (void)cap_mask_type(CAP_TYPE_NAMESPACE,
                        CAP_RIGHT_READ |
                            (have_write ? CAP_RIGHT_WRITE : 0));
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
        char full2[96];
        char reply[32];
        if (n >= 4 && reqbuf[0] == 'O' && reqbuf[1] == ':' &&
            reqbuf[3] == ':' && (reqbuf[2] == 'R' || reqbuf[2] == 'W')) {
            char path[32];
            int cap = -1;
            if (copy_path(path, sizeof(path), reqbuf + 4, n - 4) == 0 &&
                normalize_path(root, path, full, sizeof(full)) == 0) {
                if (reqbuf[2] == 'R') {
                    cap = fs_open_cap(FS_NS_CAP, full, O_RDONLY);
                } else if (have_write) {
                    cap = fs_open_cap(FS_WRITE_NS_CAP, full,
                                      O_WRONLY | O_CREAT);
                }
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
            fs_stat_t st;
            if (copy_path(path, sizeof(path), reqbuf + 2, n - 2) == 0 &&
                normalize_path(root, path, full, sizeof(full)) == 0 &&
                fs_stat_cap(FS_NS_CAP, full, &st) == 0) {
                (void)ipc_send_tag(rep, &st, sizeof(st), tag);
            } else {
                (void)ipc_send_tag(rep, "ERR", 3, tag);
            }
            continue;
        }
        if (n >= 3 && reqbuf[0] == 'D' && reqbuf[1] == ':') {
            char path[32];
            long bar = -1;
            for (long i = 2; i < n; i++) {
                if (reqbuf[i] == '|') {
                    bar = i;
                    break;
                }
            }
            if (bar > 2 && bar + 1 < n &&
                copy_path(path, sizeof(path), reqbuf + 2, bar - 2) == 0 &&
                normalize_path(root, path, full, sizeof(full)) == 0 &&
                have_write &&
                small_write(full, reqbuf + bar + 1,
                            (size_t)(n - bar - 1)) == 0) {
                (void)write_reply(rep, "OK", tag);
            } else {
                (void)write_reply(rep, "ERR", tag);
            }
            continue;
        }
        if (n >= 4 && reqbuf[0] == 'R' && reqbuf[1] == ':') {
            char from[32];
            char to[32];
            long bar = -1;
            for (long i = 2; i < n; i++) {
                if (reqbuf[i] == '|') {
                    bar = i;
                    break;
                }
            }
            int ok = 0;
            if (bar > 2 && bar + 1 < n &&
                copy_path(from, sizeof(from), reqbuf + 2, bar - 2) == 0 &&
                copy_path(to, sizeof(to), reqbuf + bar + 1,
                          n - bar - 1) == 0 &&
                normalize_path(root, from, full, sizeof(full)) == 0 &&
                normalize_path(root, to, full2, sizeof(full2)) == 0 &&
                have_write &&
                fs_rename_cap(FS_WRITE_NS_CAP, full, full2) == 0) {
                ok = 1;
            }
            (void)write_reply(rep, ok ? "OK" : "ERR", tag);
            continue;
        }
        if (n >= 2 && reqbuf[0] == 'U' && reqbuf[1] == ':') {
            char path[32];
            int ok = 0;
            if (n > 2 &&
                copy_path(path, sizeof(path), reqbuf + 2, n - 2) == 0 &&
                normalize_path(root, path, full, sizeof(full)) == 0 &&
                have_write && fs_unlink_cap(FS_WRITE_NS_CAP, full) == 0) {
                ok = 1;
            }
            (void)write_reply(rep, ok ? "OK" : "ERR", tag);
            continue;
        }
        if (n >= 2 && reqbuf[0] == 'W' && reqbuf[1] == ':') {
            char path[32];
            int cap = -1;
            if (copy_path(path, sizeof(path), reqbuf + 2, n - 2) == 0 &&
                normalize_path(root, path, full, sizeof(full)) == 0 &&
                have_write) {
                cap = fs_open_cap(FS_WRITE_NS_CAP, full,
                                  O_WRONLY | O_CREAT | O_TRUNC);
            }
            if (cap >= 0) {
                (void)cap_drop(cap);
                (void)write_reply(rep, "OK", tag);
            } else {
                (void)write_reply(rep, "DENIED", tag);
            }
            continue;
        } else {
            char path[32];
            int cap = -1;
            if (copy_path(path, sizeof(path), reqbuf, n) == 0 &&
                normalize_path(root, path, full, sizeof(full)) == 0) {
                cap = fs_open_cap(FS_NS_CAP, full, O_RDONLY);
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
            (void)write_reply(rep, "ERR", tag);
        }
    }
}
