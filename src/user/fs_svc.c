/* User-space filesystem service.
 *
 * In legacy dual-capability mode it holds the read-only root namespace
 * (cap 0) and, when the supervisor policy grants the `writable` flag, the
 * scoped writable namespace (cap 3, rooted at /tmp by the kernel bootstrap
 * bundle). When policy composes a namespace view it receives that view cap
 * from argv[3]; virtual paths are normalized here and resolved through the
 * view's mount table with FS_RESOLVE before the kernel low-level FS/RESOLVE
 * primitives verify mount containment and rights. */
#include <service.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FS_PRIMARY_NS_CAP 0
#define FS_LEGACY_WRITE_NS_CAP 3
#define FS_PATH_MAX 96

#define FS_ASM_MAX 8
#define FS_PENDING_MAX 16

static int g_view_mode;
static int g_view_cap = -1;
static int g_ns_cap = FS_PRIMARY_NS_CAP;
static int g_write_cap = FS_LEGACY_WRITE_NS_CAP;
static int g_have_write;
static char g_root[FS_PATH_MAX];

struct fs_pending {
    int used;
    unsigned tag;
    int cap;
};

static struct fs_pending g_pending[FS_PENDING_MAX];

struct fs_asm {
    int used;
    unsigned tag;
    unsigned char op;
    unsigned char flags;
    unsigned char total;
    unsigned char got;
    unsigned uid;
    unsigned gid;
    char path[FS_PATH_MAX];
};

static struct fs_asm g_asm[FS_ASM_MAX];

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

static int normalize_legacy(const char *root, const char *path, char *out,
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

static int normalize_virtual(const char *path, char *out, size_t cap)
{
    if (!path || cap < 2) {
        return -1;
    }
    size_t used = 0;
    if (append_segments(out, cap, &used, path) != 0) {
        return -1;
    }
    if (used == 0) {
        out[used++] = '/';
    }
    out[used] = 0;
    return 0;
}

static int resolve_path(int cap, const char *path, unsigned need, char *full,
                        size_t capsz)
{
    char norm[FS_PATH_MAX];
    if (g_view_mode) {
        if (normalize_virtual(path, norm, sizeof(norm)) != 0 ||
            fs_resolve_cap(cap, norm, full, capsz, need) < 0) {
            return -1;
        }
        return 0;
    }
    if (normalize_legacy(g_root, path, norm, sizeof(norm)) != 0) {
        return -1;
    }
    if (strlen(norm) + 1u > capsz) {
        return -1;
    }
    memcpy(full, norm, strlen(norm) + 1u);
    return 0;
}

static int open_read_path(const char *path)
{
    char full[FS_PATH_MAX];
    if (resolve_path(g_ns_cap, path, CAP_RIGHT_READ, full, sizeof(full)) !=
        0) {
        return -1;
    }
    return fs_open_cap(g_ns_cap, full, O_RDONLY);
}

static int open_write_path(const char *path, unsigned flags)
{
    char full[FS_PATH_MAX];
    if (!g_have_write ||
        resolve_path(g_write_cap, path,
                     CAP_RIGHT_READ | CAP_RIGHT_WRITE, full,
                     sizeof(full)) != 0) {
        return -1;
    }
    return fs_open_cap(g_write_cap, full, flags);
}

static int open_cred_path(const char *path, unsigned flags, unsigned uid,
                          unsigned gid)
{
    unsigned need = CAP_RIGHT_READ;
    if (flags & (O_WRONLY | O_CREAT | O_TRUNC)) {
        need |= CAP_RIGHT_WRITE;
    }
    int cap = (need & CAP_RIGHT_WRITE) ? g_write_cap : g_ns_cap;
    if ((need & CAP_RIGHT_WRITE) && !g_have_write) {
        return -1;
    }
    char full[FS_PATH_MAX];
    if (resolve_path(cap, path, need, full, sizeof(full)) != 0) {
        return -1;
    }
    return fs_open_cap_as(cap, full, flags, uid, gid);
}

static struct fs_asm *asm_find(unsigned tag)
{
    for (int i = 0; i < FS_ASM_MAX; i++) {
        if (g_asm[i].used && g_asm[i].tag == tag) {
            return &g_asm[i];
        }
    }
    return NULL;
}

static struct fs_asm *asm_alloc(unsigned tag)
{
    for (int i = 0; i < FS_ASM_MAX; i++) {
        if (!g_asm[i].used) {
            memset(&g_asm[i], 0, sizeof(g_asm[i]));
            g_asm[i].used = 1;
            g_asm[i].tag = tag;
            return &g_asm[i];
        }
    }
    return NULL;
}

static struct fs_pending *pending_find(unsigned tag)
{
    for (int i = 0; i < FS_PENDING_MAX; i++) {
        if (g_pending[i].used && g_pending[i].tag == tag) {
            return &g_pending[i];
        }
    }
    return NULL;
}

static struct fs_pending *pending_add(unsigned tag, int cap)
{
    if (pending_find(tag)) {
        return NULL;
    }
    for (int i = 0; i < FS_PENDING_MAX; i++) {
        if (!g_pending[i].used) {
            g_pending[i].used = 1;
            g_pending[i].tag = tag;
            g_pending[i].cap = cap;
            return &g_pending[i];
        }
    }
    return NULL;
}

static void pending_reject(unsigned tag)
{
    struct fs_pending *p = pending_find(tag);
    if (!p) {
        return;
    }
    int cap = p->cap;
    p->used = 0;
    p->tag = 0;
    p->cap = -1;
    (void)ipc_send_tag(cap, "ERR", 3, tag);
    (void)cap_drop(cap);
}

/* Reply to a bridge request on the private endpoint cap attached to that
 * request; legacy service RPC clients continue to use the shared rep cap. */
static int reply_bridge(unsigned tag, const void *data, size_t len,
                        int cap_to_send)
{
    struct fs_pending *p = pending_find(tag);
    if (!p) {
        return -1;
    }
    int target = p->cap;
    p->used = 0;
    p->tag = 0;
    p->cap = -1;
    long r = cap_to_send >= 0
                 ? cap_send_tag(target, cap_to_send, tag)
                 : ipc_send_tag(target, data, len, tag);
    (void)cap_drop(target);
    return r < 0 ? -1 : 0;
}

static int stat_path(const char *path, fs_stat_t *out)
{
    char full[FS_PATH_MAX];
    if (resolve_path(g_ns_cap, path, CAP_RIGHT_READ, full, sizeof(full)) !=
        0) {
        return -1;
    }
    return fs_stat_cap(g_ns_cap, full, out);
}

static int rename_path(const char *from, const char *to)
{
    char full[FS_PATH_MAX];
    char full2[FS_PATH_MAX];
    if (!g_have_write ||
        resolve_path(g_write_cap, from,
                     CAP_RIGHT_READ | CAP_RIGHT_WRITE, full,
                     sizeof(full)) != 0 ||
        resolve_path(g_write_cap, to,
                     CAP_RIGHT_READ | CAP_RIGHT_WRITE, full2,
                     sizeof(full2)) != 0) {
        return -1;
    }
    return fs_rename_cap(g_write_cap, full, full2);
}

static int unlink_path(const char *path)
{
    char full[FS_PATH_MAX];
    if (!g_have_write ||
        resolve_path(g_write_cap, path,
                     CAP_RIGHT_READ | CAP_RIGHT_WRITE, full,
                     sizeof(full)) != 0) {
        return -1;
    }
    return fs_unlink_cap(g_write_cap, full);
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

static int small_write(const char *path, const char *data, size_t dlen)
{
    int cap = open_write_path(path, O_WRONLY | O_CREAT | O_TRUNC);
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
    if (argc > 3) {
        g_view_cap = atoi(argv[3]);
        if (g_view_cap < 0 || g_view_cap >= CAP_MAX_SLOTS) {
            return 2;
        }
        g_view_mode = 1;
        g_ns_cap = g_view_cap;
        g_write_cap = g_view_cap;
        g_have_write = 1;
        strcpy(g_root, "/");
    } else {
        if (fs_ns_root(FS_PRIMARY_NS_CAP, g_root, sizeof(g_root)) < 0 ||
            g_root[0] != '/') {
            return 3;
        }
        char write_root[FS_PATH_MAX];
        g_have_write =
            fs_ns_root(FS_LEGACY_WRITE_NS_CAP, write_root,
                       sizeof(write_root)) >= 0 &&
            write_root[0] == '/';
    }

    /* Drop inherited launcher/bootstrap capabilities that the service does
     * not need (including the one-shot bridge caps kept for exec). */
    for (int i = 0; i < CAP_MAX_SLOTS; i++) {
        int keep = (i == req || i == rep);
        if (g_view_mode) {
            keep = keep || i == g_view_cap;
        } else {
            keep = keep || i == FS_PRIMARY_NS_CAP ||
                   i == FS_LEGACY_WRITE_NS_CAP;
        }
        if (!keep) {
            (void)cap_drop(i);
        }
    }
    (void)cap_mask_type(CAP_TYPE_NAMESPACE,
                        CAP_RIGHT_READ | CAP_RIGHT_WRITE);
    (void)cap_mask_type(CAP_TYPE_CHANNEL, CAP_RIGHT_SEND | CAP_RIGHT_RECV);
    (void)cap_mask_type(CAP_TYPE_ENDPOINT, CAP_RIGHT_SEND | CAP_RIGHT_RECV);

    for (;;) {
        char reqbuf[32];
        unsigned tag = 0;
        int rcap = -1;
        long n = ipc_recv_tag_cap(req, reqbuf, sizeof(reqbuf), &tag, &rcap);
        if (n < 0) {
            return 0;
        }
        if (rcap >= 0) {
            if (n == 0) {
                if (!pending_add(tag, rcap)) {
                    (void)ipc_send_tag(rcap, "ERR", 3, tag);
                    (void)cap_drop(rcap);
                }
            } else {
                (void)cap_drop(rcap);
            }
            continue;
        }
        /* Kernel bridge chunked path requests: first packet starts with
         * marker 0x01 and op/flags/len/uid/gid header; continuations reuse
         * the request tag until path_len bytes have been assembled. */
        struct fs_asm *as = asm_find(tag);
        if (as) {
            size_t remain = (size_t)as->total - as->got;
            size_t take = (size_t)n < remain ? (size_t)n : remain;
            memcpy(as->path + as->got, reqbuf, take);
            as->got = (unsigned char)(as->got + take);
        } else if (n >= 12 && reqbuf[0] == 0x01 &&
                   (reqbuf[1] == 1 || reqbuf[1] == 2) &&
                   (unsigned char)reqbuf[3] > 0 &&
                   (unsigned char)reqbuf[3] < FS_PATH_MAX) {
            as = asm_alloc(tag);
            if (!as) {
                pending_reject(tag);
                continue;
            }
            as->op = (unsigned char)reqbuf[1];
            as->flags = (unsigned char)reqbuf[2];
            as->total = (unsigned char)reqbuf[3];
            as->uid = (unsigned char)reqbuf[4] |
                      ((unsigned)(unsigned char)reqbuf[5] << 8) |
                      ((unsigned)(unsigned char)reqbuf[6] << 16) |
                      ((unsigned)(unsigned char)reqbuf[7] << 24);
            as->gid = (unsigned char)reqbuf[8] |
                      ((unsigned)(unsigned char)reqbuf[9] << 8) |
                      ((unsigned)(unsigned char)reqbuf[10] << 16) |
                      ((unsigned)(unsigned char)reqbuf[11] << 24);
            size_t avail = (size_t)n - 12u;
            size_t take = avail < as->total ? avail : as->total;
            memcpy(as->path, reqbuf + 12, take);
            as->got = (unsigned char)take;
        }
        if (as) {
            if (as->got < as->total) {
                continue;
            }
            as->path[as->total] = 0;
            if (as->op == 1) {
                int cap = open_cred_path(as->path, as->flags, as->uid,
                                         as->gid);
                if (cap >= 0) {
                    (void)reply_bridge(tag, NULL, 0, cap);
                    (void)cap_drop(cap);
                } else {
                    (void)reply_bridge(tag, "ERR", 3, -1);
                }
            } else {
                fs_stat_t st;
                if (stat_path(as->path, &st) == 0) {
                    (void)reply_bridge(tag, &st, sizeof(st), -1);
                } else {
                    (void)reply_bridge(tag, "ERR", 3, -1);
                }
            }
            as->used = 0;
            continue;
        }
        char path[32];
        char reply[32];
        if (n >= 4 && reqbuf[0] == 'O' && reqbuf[1] == ':' &&
            reqbuf[3] == ':' && (reqbuf[2] == 'R' || reqbuf[2] == 'W')) {
            int cap = -1;
            if (copy_path(path, sizeof(path), reqbuf + 4, n - 4) == 0) {
                cap = reqbuf[2] == 'R'
                          ? open_read_path(path)
                          : open_write_path(path, O_WRONLY | O_CREAT);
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
            fs_stat_t st;
            if (copy_path(path, sizeof(path), reqbuf + 2, n - 2) == 0 &&
                stat_path(path, &st) == 0) {
                (void)ipc_send_tag(rep, &st, sizeof(st), tag);
            } else {
                (void)ipc_send_tag(rep, "ERR", 3, tag);
            }
            continue;
        }
        if (n >= 3 && reqbuf[0] == 'D' && reqbuf[1] == ':') {
            long bar = -1;
            for (long i = 2; i < n; i++) {
                if (reqbuf[i] == '|') {
                    bar = i;
                    break;
                }
            }
            if (bar > 2 && bar + 1 < n &&
                copy_path(path, sizeof(path), reqbuf + 2, bar - 2) == 0 &&
                small_write(path, reqbuf + bar + 1,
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
            int ok = bar > 2 && bar + 1 < n &&
                     copy_path(from, sizeof(from), reqbuf + 2,
                               bar - 2) == 0 &&
                     copy_path(to, sizeof(to), reqbuf + bar + 1,
                               n - bar - 1) == 0 &&
                     rename_path(from, to) == 0;
            (void)write_reply(rep, ok ? "OK" : "ERR", tag);
            continue;
        }
        if (n >= 2 && reqbuf[0] == 'U' && reqbuf[1] == ':') {
            int ok = n > 2 &&
                     copy_path(path, sizeof(path), reqbuf + 2, n - 2) ==
                         0 &&
                     unlink_path(path) == 0;
            (void)write_reply(rep, ok ? "OK" : "ERR", tag);
            continue;
        }
        if (n >= 2 && reqbuf[0] == 'W' && reqbuf[1] == ':') {
            int cap = -1;
            if (copy_path(path, sizeof(path), reqbuf + 2, n - 2) == 0) {
                cap = open_write_path(path,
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
            int cap = copy_path(path, sizeof(path), reqbuf, n) == 0
                          ? open_read_path(path)
                          : -1;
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
