/* Native user-space init / service supervisor.
 *
 * The kernel launches this as an ordinary ring-3 process with a minimal
 * bootstrap bundle: cap 0 is a read-only root namespace (for loading policy,
 * service programs and read-only data) and cap 1 is write-only console
 * logging. No writable root, control or grant authority is implicit.
 *
 * Init reads /init.policy by default, starts each service in a narrowed
 * capability bundle, owns service endpoint registration in its namespace
 * scope, and either supervises restarts or runs an end-to-end selftest that
 * verifies RPC, authorization denial, kill/restart recovery and cleanup. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <service.h>
#include <device.h>
#include <finte_abi.h>
#include <unistd.h>
#include "syscall.h"

#define INIT_MAX_SERVICES 4
#define INIT_MAX_VIEWS 4
#define INIT_MAX_VIEW_MOUNTS 6
#define INIT_NS_CAP 0
#define INIT_CONSOLE_CAP 1
#define INIT_DEVMGR_CAP 2
#define INIT_FS_WRITE_NS_CAP 3
#define SYS_SLEEP_NS 201

struct service {
    char name[16];
    char program[24];
    char device[16];
    char view[16];
    int is_driver;
    int writable_ns;
    int restart_limit;
    int restarts;
    int pid;
    int req_cap;
    int rep_cap;
    int running;
};

struct policy_view {
    char name[16];
    int cap;
    int mount_count;
    struct {
        char vpath[32];
        int source_cap;
    } mounts[INIT_MAX_VIEW_MOUNTS];
};

static struct service g_services[INIT_MAX_SERVICES];
static struct policy_view g_views[INIT_MAX_VIEWS];
static int g_service_count;
static int g_view_count;
static int g_selftest;
static int g_fs_write_ns;
static unsigned g_rpc_seq = 1;

static void fmt_uint(unsigned v, char *out)
{
    char tmp[16];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    }
    while (v > 0) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (int i = 0; i < n; i++) {
        out[i] = tmp[n - 1 - i];
    }
    out[n] = 0;
}

static char *trim(char *line)
{
    char *hash = strchr(line, '#');
    if (hash) {
        *hash = 0;
    }
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r' ||
                     line[n - 1] == ' ' || line[n - 1] == '\t')) {
        line[--n] = 0;
    }
    char *p = line;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

static int tokenize(char *line, char **out, int max)
{
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            break;
        }
        out[n++] = p;
        while (*p && *p != ' ' && *p != '\t') {
            p++;
        }
        if (*p) {
            *p++ = 0;
        }
    }
    return n;
}

static struct policy_view *find_view(const char *name)
{
    for (int i = 0; i < g_view_count; i++) {
        if (strcmp(g_views[i].name, name) == 0) {
            return &g_views[i];
        }
    }
    return NULL;
}

static struct policy_view *get_view(const char *name)
{
    struct policy_view *v = find_view(name);
    if (v) {
        return v;
    }
    if (g_view_count >= INIT_MAX_VIEWS) {
        return NULL;
    }
    v = &g_views[g_view_count++];
    memset(v, 0, sizeof(*v));
    strncpy(v->name, name, sizeof(v->name) - 1);
    v->cap = -1;
    return v;
}

static int parse_policy(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        char *p = trim(line);
        if (!*p) {
            continue;
        }
        char *tok[8];
        int n = tokenize(p, tok, 8);
        if (n >= 2 && strcmp(tok[0], "mode") == 0) {
            g_selftest = strcmp(tok[1], "selftest") == 0;
            continue;
        }
        if (n >= 2 && strcmp(tok[0], "view") == 0) {
            (void)get_view(tok[1]);
            continue;
        }
        if (n >= 4 && strcmp(tok[0], "mount") == 0) {
            struct policy_view *v = get_view(tok[1]);
            if (!v || v->mount_count >= INIT_MAX_VIEW_MOUNTS) {
                fclose(f);
                return -1;
            }
            strncpy(v->mounts[v->mount_count].vpath, tok[2],
                    sizeof(v->mounts[0].vpath) - 1);
            v->mounts[v->mount_count].source_cap = atoi(tok[3]);
            v->mount_count++;
            continue;
        }
        if (n >= 3 && strcmp(tok[0], "service") == 0 &&
            g_service_count < INIT_MAX_SERVICES) {
            struct service *s = &g_services[g_service_count++];
            memset(s, 0, sizeof(*s));
            strncpy(s->name, tok[1], sizeof(s->name) - 1);
            strncpy(s->program, tok[2], sizeof(s->program) - 1);
            s->restart_limit = n >= 4 ? atoi(tok[3]) : 1;
            for (int k = 4; k < n; k++) {
                if (strcmp(tok[k], "writable") == 0) {
                    s->writable_ns = 1;
                } else if (strncmp(tok[k], "view=", 5) == 0) {
                    strncpy(s->view, tok[k] + 5, sizeof(s->view) - 1);
                }
            }
            s->pid = 0;
            s->req_cap = -1;
            s->rep_cap = -1;
            s->running = 0;
        } else if (n >= 4 && strcmp(tok[0], "driver") == 0 &&
                   g_service_count < INIT_MAX_SERVICES) {
            struct service *s = &g_services[g_service_count++];
            memset(s, 0, sizeof(*s));
            s->is_driver = 1;
            strncpy(s->name, tok[1], sizeof(s->name) - 1);
            strncpy(s->device, tok[2], sizeof(s->device) - 1);
            strncpy(s->program, tok[3], sizeof(s->program) - 1);
            s->restart_limit = n >= 5 ? atoi(tok[4]) : 1;
            s->pid = 0;
            s->req_cap = -1;
            s->rep_cap = -1;
            s->running = 0;
        }
    }
    fclose(f);
    return g_service_count > 0 ? 0 : -1;
}

static int compose_views(void)
{
    for (int i = 0; i < g_view_count; i++) {
        struct policy_view *v = &g_views[i];
        finte_ns_mount_spec_t specs[INIT_MAX_VIEW_MOUNTS];
        unsigned count = 0;
        memset(specs, 0, sizeof(specs));
        for (int m = 0; m < v->mount_count; m++) {
            int src = v->mounts[m].source_cap;
            char probe[8];
            /* Exec probes launched with the ordinary app role lack the
             * supervisor's writable namespace cap; omit unavailable mounts
             * so the root mount still composes a read-only view. */
            if (src < 0 || src >= CAP_MAX_SLOTS ||
                fs_ns_root(src, probe, sizeof(probe)) < 0) {
                continue;
            }
            specs[count].source_cap = (unsigned)src;
            specs[count].flags = 0;
            strncpy(specs[count].vpath, v->mounts[m].vpath,
                    sizeof(specs[count].vpath) - 1);
            count++;
        }
        if (count == 0) {
            v->cap = -1;
            continue;
        }
        v->cap = ns_compose(specs, count);
    }
    return 0;
}

static struct service *find_service(const char *name)
{
    for (int i = 0; i < g_service_count; i++) {
        if (strcmp(g_services[i].name, name) == 0) {
            return &g_services[i];
        }
    }
    return NULL;
}

static struct service *find_driver_service(void)
{
    for (int i = 0; i < g_service_count; i++) {
        if (g_services[i].is_driver) {
            return &g_services[i];
        }
    }
    return NULL;
}

static void service_reply_name(const char *name, char *out, size_t cap)
{
    size_t used = 0;
    for (size_t i = 0; name[i] && used + 7 < cap; i++) {
        out[used++] = name[i];
    }
    static const char suffix[] = ".reply";
    for (size_t i = 0; suffix[i] && used + 1 < cap; i++) {
        out[used++] = suffix[i];
    }
    out[used] = 0;
}

static int spawn_service(struct service *s)
{
    struct policy_view *view = NULL;
    if (s->view[0]) {
        view = find_view(s->view);
        if (!view || view->cap < 0) {
            return -1;
        }
    }
    int view_cap = view ? view->cap : -1;
    char reply_name[24];
    service_reply_name(s->name, reply_name, sizeof(reply_name));

    /* Two paired endpoint channels: the supervisor keeps the client-facing
     * endpoint for registration/lookup and passes the server-facing peer
     * endpoint to the child. Service process death releases the server
     * endpoint, so clients observe peer death even before unregistration. */
    int req = -1;
    int rep = -1;
    int srv_req = -1;
    int srv_rep = -1;
    if (channel_create_pair(CAP_RIGHT_SEND | CAP_RIGHT_GRANT,
                            CAP_RIGHT_RECV, 4, &req, &srv_req) != 0) {
        return -1;
    }
    if (channel_create_pair(CAP_RIGHT_RECV | CAP_RIGHT_GRANT,
                            CAP_RIGHT_SEND, 4, &rep, &srv_rep) != 0) {
        (void)cap_drop(req);
        (void)cap_drop(srv_req);
        return -1;
    }
    if (service_register_rights(s->name, req, CAP_RIGHT_SEND) != 0 ||
        service_register_rights(reply_name, rep, CAP_RIGHT_RECV) != 0) {
        (void)service_unregister(s->name);
        (void)service_unregister(reply_name);
        (void)cap_drop(req);
        (void)cap_drop(rep);
        (void)cap_drop(srv_req);
        (void)cap_drop(srv_rep);
        return -1;
    }
    int pid = fork();
    if (pid < 0) {
        (void)service_unregister(s->name);
        (void)service_unregister(reply_name);
        (void)cap_drop(req);
        (void)cap_drop(rep);
        (void)cap_drop(srv_req);
        (void)cap_drop(srv_rep);
        return -1;
    }
    if (pid == 0) {
        /* Service bundle: keep cap 0 (read-only namespace, needed for exec
         * and for filesystem services) and the server-side endpoint caps.
         * Driver services additionally receive the device-manager capability
         * (cap 2) explicitly; all other capabilities (including the
         * supervisor's client-side endpoints) are dropped. */
        for (int i = 0; i < CAP_MAX_SLOTS; i++) {
            if (i == srv_req || i == srv_rep) {
                continue;
            }
            /* Keep the one-shot launcher FS bridge endpoints through exec so
             * the child can load its program image through the service. Each
             * service drops all unused capabilities after exec. */
            if (i == (int)FINTE_ABI_FS_BRIDGE_REQ_CAP ||
                i == (int)FINTE_ABI_FS_BRIDGE_REP_CAP) {
                continue;
            }
            if (s->is_driver && i == INIT_DEVMGR_CAP) {
                continue;
            }
            if (view_cap >= 0) {
                if (i == view_cap) {
                    continue;
                }
            } else if (i == INIT_NS_CAP ||
                       (s->writable_ns && i == INIT_FS_WRITE_NS_CAP)) {
                continue;
            }
            (void)cap_drop(i);
        }
        (void)cap_mask_type(CAP_TYPE_NAMESPACE,
                            CAP_RIGHT_READ |
                                ((s->writable_ns || view_cap >= 0)
                                     ? CAP_RIGHT_WRITE
                                     : 0));
        (void)cap_mask_type(CAP_TYPE_CHANNEL,
                            CAP_RIGHT_SEND | CAP_RIGHT_RECV);
        (void)cap_mask_type(CAP_TYPE_ENDPOINT,
                            CAP_RIGHT_SEND | CAP_RIGHT_RECV);
        char reqbuf[12];
        char repbuf[12];
        char viewbuf[12];
        fmt_uint((unsigned)srv_req, reqbuf);
        fmt_uint((unsigned)srv_rep, repbuf);
        char *argv[6];
        argv[0] = s->program;
        argv[1] = reqbuf;
        argv[2] = repbuf;
        argv[3] = NULL;
        argv[4] = NULL;
        argv[5] = NULL;
        if (s->is_driver) {
            char devmgrbuf[12];
            fmt_uint((unsigned)INIT_DEVMGR_CAP, devmgrbuf);
            argv[3] = devmgrbuf;
            argv[4] = s->device;
            argv[5] = NULL;
            exec_args(s->program, argv, 5);
        } else if (view_cap >= 0) {
            fmt_uint((unsigned)view_cap, viewbuf);
            argv[3] = viewbuf;
            exec_args(s->program, argv, 4);
        } else {
            exec_args(s->program, argv, 3);
        }
        _exit(127);
    }
    /* Only the child owns the server endpoint; the parent registration keeps
     * the client-facing endpoint alive. */
    (void)cap_drop(srv_req);
    (void)cap_drop(srv_rep);
    s->pid = pid;
    s->req_cap = req;
    s->rep_cap = rep;
    s->running = 1;
    printf("[init] %s service started pid=%d\n", s->name, pid);
    return 0;
}

static void reap_child(int pid)
{
    int status = 0;
    for (;;) {
        int r = waitpid(pid, &status, 0);
        if (r == pid || r < 0) {
            break;
        }
    }
}

static int stop_service(struct service *s)
{
    int ok = 1;
    if (s->pid > 0) {
        if (s->running) {
            (void)kill(s->pid, SIGKILL);
        }
        reap_child(s->pid);
        s->pid = 0;
    }
    char reply_name[24];
    service_reply_name(s->name, reply_name, sizeof(reply_name));
    if (s->running) {
        if (service_unregister(s->name) != 0) {
            ok = 0;
        }
        if (service_unregister(reply_name) != 0) {
            ok = 0;
        }
        if (s->req_cap >= 0) {
            if (cap_drop(s->req_cap) != 0) {
                ok = 0;
            }
            s->req_cap = -1;
        }
        if (s->rep_cap >= 0) {
            if (cap_drop(s->rep_cap) != 0) {
                ok = 0;
            }
            s->rep_cap = -1;
        }
        s->running = 0;
    } else {
        if (s->req_cap >= 0) {
            (void)cap_drop(s->req_cap);
            s->req_cap = -1;
        }
        if (s->rep_cap >= 0) {
            (void)cap_drop(s->rep_cap);
            s->rep_cap = -1;
        }
    }
    return ok;
}

static int rpc_call(const char *name, const void *req, long reqlen,
                    void *reply, long cap, long *outlen)
{
    char reply_name[24];
    service_reply_name(name, reply_name, sizeof(reply_name));
    int req_slot = service_lookup(name);
    int rep_slot = req_slot >= 0 ? service_lookup(reply_name) : -1;
    if (req_slot < 0 || rep_slot < 0) {
        if (req_slot >= 0) {
            (void)cap_drop(req_slot);
        }
        if (rep_slot >= 0) {
            (void)cap_drop(rep_slot);
        }
        return -1;
    }
    unsigned tag = ++g_rpc_seq;
    long sent = ipc_send_tag(req_slot, req, (size_t)reqlen, tag);
    (void)cap_drop(req_slot);
    if (sent != reqlen) {
        (void)cap_drop(rep_slot);
        return -1;
    }
    unsigned rtag = 0;
    long n = ipc_recv_tag(rep_slot, reply, (size_t)cap, &rtag);
    (void)cap_drop(rep_slot);
    if (n < 0 || rtag != tag) {
        return -1;
    }
    if (outlen) {
        *outlen = n;
    }
    return 0;
}

static int reply_is(const char *reply, long len, const char *expect)
{
    size_t n = strlen(expect);
    return len == (long)n && memcmp(reply, expect, n) == 0;
}

static int find_device_id(int devmgr_cap, const char *name,
                          device_info_t *out)
{
    int n = device_count(devmgr_cap);
    if (n <= 0) {
        return -1;
    }
    for (int i = 0; i < n; i++) {
        device_info_t info;
        if (device_info(devmgr_cap, i, &info) != 0) {
            continue;
        }
        if (strcmp(info.name, name) == 0) {
            if (out) {
                *out = info;
            }
            return (int)info.id;
        }
    }
    return -1;
}

/* Ask the filesystem service to open an object-bound file capability. */
static int fs_open_rpc(const char *name, char mode, const char *path)
{
    char req[32];
    size_t plen = strlen(path);
    if (plen == 0 || 4u + plen >= sizeof(req) ||
        (mode != 'R' && mode != 'W')) {
        return -1;
    }
    req[0] = 'O';
    req[1] = ':';
    req[2] = mode;
    req[3] = ':';
    memcpy(req + 4, path, plen);
    long reqlen = (long)(4u + plen);
    char reply_name[24];
    service_reply_name(name, reply_name, sizeof(reply_name));
    int req_slot = service_lookup(name);
    int rep_slot = req_slot >= 0 ? service_lookup(reply_name) : -1;
    if (req_slot < 0 || rep_slot < 0) {
        if (req_slot >= 0) {
            (void)cap_drop(req_slot);
        }
        if (rep_slot >= 0) {
            (void)cap_drop(rep_slot);
        }
        return -1;
    }
    unsigned tag = ++g_rpc_seq;
    long sent = ipc_send_tag(req_slot, req, (size_t)reqlen, tag);
    (void)cap_drop(req_slot);
    unsigned rtag = 0;
    int file_cap = cap_recv_tag(rep_slot, &rtag);
    if (sent != reqlen || rtag != tag) {
        if (file_cap >= 0) {
            (void)cap_drop(file_cap);
        }
        file_cap = -1;
    }
    (void)cap_drop(rep_slot);
    return file_cap;
}

static int fs_stat_rpc(const char *name, const char *path, fs_stat_t *out)
{
    char req[32];
    size_t plen = strlen(path);
    if (plen == 0 || 2u + plen >= sizeof(req)) {
        return -1;
    }
    req[0] = 'S';
    req[1] = ':';
    memcpy(req + 2, path, plen);
    char reply_name[24];
    service_reply_name(name, reply_name, sizeof(reply_name));
    int req_slot = service_lookup(name);
    int rep_slot = req_slot >= 0 ? service_lookup(reply_name) : -1;
    if (req_slot < 0 || rep_slot < 0) {
        if (req_slot >= 0) {
            (void)cap_drop(req_slot);
        }
        if (rep_slot >= 0) {
            (void)cap_drop(rep_slot);
        }
        return -1;
    }
    unsigned tag = ++g_rpc_seq;
    long sent = ipc_send_tag(req_slot, req, (size_t)(2u + plen), tag);
    (void)cap_drop(req_slot);
    unsigned rtag = 0;
    long n = sent == (long)(2u + plen)
                 ? ipc_recv_tag(rep_slot, out, sizeof(*out), &rtag)
                 : -1;
    (void)cap_drop(rep_slot);
    return n == (long)sizeof(*out) && rtag == tag ? 0 : -1;
}

static int fs_write_rpc(const char *name, const char *path, const char *data)
{
    char req[32];
    size_t plen = strlen(path);
    size_t dlen = strlen(data);
    if (plen == 0 || dlen == 0 || 3u + plen + dlen >= sizeof(req)) {
        return -1;
    }
    req[0] = 'D';
    req[1] = ':';
    memcpy(req + 2, path, plen);
    req[2 + plen] = '|';
    memcpy(req + 3 + plen, data, dlen);
    char reply[8];
    long rlen = 0;
    if (rpc_call(name, req, (long)(3u + plen + dlen), reply,
                 sizeof(reply), &rlen) != 0) {
        return -1;
    }
    return reply_is(reply, rlen, "OK") ? 0 : -1;
}

static int fs_rename_rpc(const char *name, const char *from, const char *to)
{
    char req[32];
    size_t flen = strlen(from);
    size_t tlen = strlen(to);
    if (flen == 0 || tlen == 0 || 3u + flen + tlen >= sizeof(req)) {
        return -1;
    }
    req[0] = 'R';
    req[1] = ':';
    memcpy(req + 2, from, flen);
    req[2 + flen] = '|';
    memcpy(req + 3 + flen, to, tlen);
    char reply[8];
    long rlen = 0;
    if (rpc_call(name, req, (long)(3u + flen + tlen), reply,
                 sizeof(reply), &rlen) != 0) {
        return -1;
    }
    return reply_is(reply, rlen, "OK") ? 0 : -1;
}

static int fs_unlink_rpc(const char *name, const char *path)
{
    char req[32];
    size_t plen = strlen(path);
    if (plen == 0 || 2u + plen >= sizeof(req)) {
        return -1;
    }
    req[0] = 'U';
    req[1] = ':';
    memcpy(req + 2, path, plen);
    char reply[8];
    long rlen = 0;
    if (rpc_call(name, req, (long)(2u + plen), reply, sizeof(reply),
                 &rlen) != 0) {
        return -1;
    }
    return reply_is(reply, rlen, "OK") ? 0 : -1;
}

static long fs_read_file_rpc(const char *name, const char *path, char *out,
                             size_t cap)
{
    int fcap = fs_open_rpc(name, 'R', path);
    if (fcap < 0) {
        return -1;
    }
    int fd = fd_from_cap(fcap);
    long n = fd >= 0 ? read(fd, out, cap) : -1;
    if (fd >= 0) {
        close(fd);
    }
    (void)cap_drop(fcap);
    return n;
}

/* Exercise legacy native open/exec callers routed through the user-space FS
 * service via FS_BIND. The child keeps only the bound endpoint caps and the
 * console cap (no namespace capability), proving the service owns path
 * authority while the kernel bridge only carries requests/replies. */
static int fs_service_can_write(const struct service *fs)
{
    if (!fs || !g_fs_write_ns) {
        return 0;
    }
    if (fs->writable_ns) {
        return 1;
    }
    if (fs->view[0]) {
        struct policy_view *v = find_view(fs->view);
        if (v && v->cap >= 0) {
            for (int m = 0; m < v->mount_count; m++) {
                if (v->mounts[m].source_cap == INIT_FS_WRITE_NS_CAP) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int run_fs_bridge_test(struct service *fs)
{
    if (!fs || fs->req_cap < 0 || fs->rep_cap < 0) {
        return -1;
    }
    if (fs_bind(0, 0) == 0) {
        return -1;
    }
    int can_write = fs_service_can_write(fs);
    int pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        int req = fs->req_cap;
        int rep = fs->rep_cap;
        if (fs_bind(req, rep) != 0) {
            _exit(20);
        }
        for (int i = 0; i < CAP_MAX_SLOTS; i++) {
            if (i == req || i == rep || i == INIT_CONSOLE_CAP) {
                continue;
            }
            (void)cap_drop(i);
        }
        if (can_write) {
            int wfd = open("/tmp/bridge-write",
                           O_WRONLY | O_CREAT | O_TRUNC);
            if (wfd < 0 || write(wfd, "bridge-ok", 9) != 9) {
                _exit(21);
            }
            close(wfd);
        }
        int rfd = open("/hello.txt", O_RDONLY);
        char hdr[2];
        if (rfd < 0 || read(rfd, hdr, sizeof(hdr)) != 2 ||
            hdr[0] != 'H' || hdr[1] != 'e') {
            _exit(22);
        }
        close(rfd);
        char *av[3];
        av[0] = (char *)"ucat.elf";
        av[1] = (char *)"/hello.txt";
        av[2] = NULL;
        exec_args("/ucat.elf", av, 2);
        _exit(23);
    }
    int status = -1;
    int r = waitpid(pid, &status, 0);
    if (r != pid || status != 0) {
        return -1;
    }
    if (!can_write) {
        return 0;
    }
    char buf[16];
    long got = fs_read_file_rpc("fs", "/tmp/bridge-write", buf, sizeof(buf));
    int unlinked = fs_unlink_rpc("fs", "/tmp/bridge-write");
    return got == 9 && memcmp(buf, "bridge-ok", 9) == 0 && unlinked == 0
               ? 0
               : -1;
}

static int bridge_reader_child(int req, int rep)
{
    if (fs_bind(req, rep) != 0) {
        _exit(30);
    }
    for (int i = 0; i < CAP_MAX_SLOTS; i++) {
        if (i == req || i == rep || i == INIT_CONSOLE_CAP) {
            continue;
        }
        (void)cap_drop(i);
    }
    for (int round = 0; round < 4; round++) {
        int fd = open("/hello.txt", O_RDONLY);
        char buf[2];
        if (fd < 0 || read(fd, buf, sizeof(buf)) != 2 ||
            buf[0] != 'H' || buf[1] != 'e') {
            _exit(31);
        }
        close(fd);
    }
    _exit(0);
}

/* Two bound children issue legacy opens concurrently through one shared FS
 * request endpoint; each reply must arrive on its private endpoint cap. */
static int run_fs_bridge_concurrent_test(struct service *fs)
{
    if (!fs || fs->req_cap < 0 || fs->rep_cap < 0) {
        return -1;
    }
    int req = fs->req_cap;
    int rep = fs->rep_cap;
    int pids[2] = { -1, -1 };
    for (int i = 0; i < 2; i++) {
        int pid = fork();
        if (pid < 0) {
            for (int j = 0; j < i; j++) {
                int status = -1;
                (void)waitpid(pids[j], &status, 0);
            }
            return -1;
        }
        if (pid == 0) {
            bridge_reader_child(req, rep);
        }
        pids[i] = pid;
    }
    int ok = 1;
    for (int i = 0; i < 2; i++) {
        int status = -1;
        int r = waitpid(pids[i], &status, 0);
        if (r != pids[i] || status != 0) {
            ok = 0;
        }
    }
    return ok ? 0 : -1;
}

static int run_auth_probe(void)
{
    int pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        for (int i = 0; i < CAP_MAX_SLOTS; i++) {
            (void)cap_drop(i);
        }
        int ok = 1;
        int fd = open("/hello.txt", O_RDONLY);
        if (fd >= 0) {
            close(fd);
            ok = 0;
        }
        if (service_lookup("echo") >= 0) {
            ok = 0;
        }
        if (channel_create() >= 0) {
            ok = 0;
        }
        if (channel_create_pair(CAP_RIGHT_SEND, CAP_RIGHT_RECV, 2,
                                NULL, NULL) >= 0) {
            ok = 0;
        }
        if (write(1, "x", 1) >= 0) {
            ok = 0;
        }
        _exit(ok ? 0 : 1);
    }
    int status = -1;
    int r = waitpid(pid, &status, 0);
    return r == pid && status == 0 ? 0 : -1;
}

static int run_endpoint_selftest(void)
{
    int ok = 1;
    int a = -1;
    int b = -1;
    if (channel_create_pair(CAP_RIGHT_SEND | CAP_RIGHT_RECV | CAP_RIGHT_CONTROL,
                            CAP_RIGHT_SEND | CAP_RIGHT_RECV | CAP_RIGHT_CONTROL,
                            4, &a, &b) != 0) {
        return -1;
    }
    chan_info_t ci;
    char buf[8];
    unsigned tag = 0;
    if (ipc_send_tag(b, "hi", 2, 9) != 2 || channel_close(b) != 0 ||
        chan_info(a, &ci) != 0 ||
        (ci.flags & FCHAN_INFO_ENDPOINT) == 0 ||
        (ci.flags & FCHAN_INFO_PEER_CLOSED) == 0 ||
        ipc_recv_tag(a, buf, sizeof(buf), &tag) != 2 || tag != 9 ||
        memcmp(buf, "hi", 2) != 0 ||
        ipc_recv_tag(a, buf, sizeof(buf), &tag) >= 0 ||
        ipc_send_tag(a, "x", 1, 10) >= 0) {
        ok = 0;
    }
    (void)cap_drop(a);
    (void)cap_drop(b);
    if (ok) {
        printf("[init] endpoint close=OK\n");
    } else {
        printf("[init] FAIL endpoint close\n");
    }

    int p[2] = { -1, -1 };
    int peer_ok = 1;
    if (channel_create_pair(CAP_RIGHT_SEND | CAP_RIGHT_RECV | CAP_RIGHT_CONTROL,
                            CAP_RIGHT_SEND | CAP_RIGHT_RECV | CAP_RIGHT_CONTROL,
                            4, &p[0], &p[1]) != 0) {
        return -1;
    }
    int pid = fork();
    if (pid == 0) {
        for (int i = 0; i < CAP_MAX_SLOTS; i++) {
            if (i != p[1]) {
                (void)cap_drop(i);
            }
        }
        (void)ipc_send_tag(p[1], "bye", 3, 42);
        _exit(0);
    }
    if (pid < 0) {
        (void)cap_drop(p[0]);
        (void)cap_drop(p[1]);
        return -1;
    }
    (void)cap_drop(p[1]);
    int status = -1;
    int r = waitpid(pid, &status, 0);
    if (r != pid || status != 0) {
        peer_ok = 0;
    }
    unsigned rtag = 0;
    char pbuf[8];
    long n = ipc_recv_tag(p[0], pbuf, sizeof(pbuf), &rtag);
    if (n != 3 || rtag != 42 || memcmp(pbuf, "bye", 3) != 0) {
        peer_ok = 0;
    }
    if (ipc_recv_tag(p[0], pbuf, sizeof(pbuf), &rtag) >= 0) {
        peer_ok = 0;
    }
    if (chan_info(p[0], &ci) != 0 ||
        (ci.flags & FCHAN_INFO_PEER_DEAD) == 0 ||
        ipc_send_tag(p[0], "x", 1, 43) >= 0) {
        peer_ok = 0;
    }
    (void)cap_drop(p[0]);
    if (peer_ok) {
        printf("[init] endpoint peer-death=OK\n");
    } else {
        printf("[init] FAIL endpoint peer-death\n");
    }
    return ok && peer_ok ? 0 : -1;
}

static void supervise_loop(void)
{
    printf("[init] supervising %d service(s)\n", g_service_count);
    for (;;) {
        for (int i = 0; i < g_service_count; i++) {
            struct service *s = &g_services[i];
            if (!s->running || s->pid <= 0) {
                continue;
            }
            int status = 0;
            int r = waitpid(s->pid, &status, WNOHANG);
            if (r != s->pid) {
                continue;
            }
            printf("[init] %s exited status=%d\n", s->name, status);
            s->pid = 0;
            char reply_name[24];
            service_reply_name(s->name, reply_name, sizeof(reply_name));
            if (service_unregister(s->name) != 0 ||
                service_unregister(reply_name) != 0) {
                printf("[init] %s unregister failed\n", s->name);
            }
            if (s->req_cap >= 0) {
                (void)cap_drop(s->req_cap);
                s->req_cap = -1;
            }
            if (s->rep_cap >= 0) {
                (void)cap_drop(s->rep_cap);
                s->rep_cap = -1;
            }
            s->running = 0;
            if (s->restarts < s->restart_limit) {
                s->restarts++;
                if (spawn_service(s) != 0) {
                    printf("[init] %s restart failed\n", s->name);
                } else {
                    printf("[init] %s restart #%d\n", s->name, s->restarts);
                }
            } else {
                printf("[init] %s restart limit reached\n", s->name);
            }
        }
        (void)fuser_syscall(SYS_SLEEP_NS, 10000000, 0, 0);
    }
}

static int selftest_run(void)
{
    int failed = 0;
    char reply[32];
    long rlen = 0;
    struct service *echo = find_service("echo");
    struct service *fs = find_service("fs");
    if (!echo || !fs) {
        printf("[init] FAIL policy missing echo/fs services\n");
        return 1;
    }

    if (rpc_call("echo", "ping", 4, reply, sizeof(reply), &rlen) == 0 &&
        reply_is(reply, rlen, "pong")) {
        printf("[init] echo RPC OK\n");
    } else {
        printf("[init] FAIL echo RPC\n");
        failed = 1;
    }

    int sandbox_ok = 1;
    rlen = 0;
    if (rpc_call("echo", "auth", 4, reply, sizeof(reply), &rlen) != 0 ||
        !reply_is(reply, rlen, "DENIED")) {
        sandbox_ok = 0;
    }
    rlen = 0;
    if (rpc_call("echo", "log", 3, reply, sizeof(reply), &rlen) != 0 ||
        !reply_is(reply, rlen, "DENIED")) {
        sandbox_ok = 0;
    }
    if (sandbox_ok) {
        printf("[init] echo sandbox=OK\n");
    } else {
        printf("[init] FAIL echo sandbox\n");
        failed = 1;
    }

    static const char file_path[] = "/hello.txt";
    char local[32];
    int local_fd = open(file_path, O_RDONLY);
    long local_len = local_fd >= 0 ? read(local_fd, local, sizeof(local)) : -1;
    if (local_fd >= 0) {
        close(local_fd);
    }
    rlen = 0;
    if (local_len > 0 &&
        rpc_call("fs", file_path, (long)strlen(file_path), reply,
                 sizeof(reply), &rlen) == 0 &&
        rlen == local_len &&
        memcmp(reply, local, (size_t)local_len) == 0) {
        printf("[init] fs RPC OK\n");
    } else {
        printf("[init] FAIL fs RPC\n");
        failed = 1;
    }

    fs_stat_t fst;
    if (fs_stat_rpc("fs", "/hello.txt", &fst) == 0 && fst.mode == 2u &&
        fst.size > (unsigned long long)local_len) {
        printf("[init] fs stat RPC OK\n");
    } else {
        printf("[init] FAIL fs stat RPC\n");
        failed = 1;
    }

    static const char write_req[] = "W:/hello.txt";
    rlen = 0;
    if (rpc_call("fs", write_req, (long)strlen(write_req), reply,
                 sizeof(reply), &rlen) == 0 &&
        reply_is(reply, rlen, "DENIED")) {
        printf("[init] fs write-denial=OK\n");
    } else {
        printf("[init] FAIL fs write-denial\n");
        failed = 1;
    }

    int slot = service_lookup("echo");
    int grant_denied = slot >= 0 && cap_send(slot, slot) < 0;
    if (slot >= 0) {
        (void)cap_drop(slot);
    }
    if (grant_denied) {
        printf("[init] service grant-denial=OK\n");
    } else {
        printf("[init] FAIL service grant-denial\n");
        failed = 1;
    }

    if (run_auth_probe() == 0) {
        printf("[init] auth probe=OK\n");
    } else {
        printf("[init] FAIL auth probe\n");
        failed = 1;
    }

    if (run_endpoint_selftest() == 0) {
        printf("[init] endpoint tags/caps=OK\n");
    } else {
        printf("[init] FAIL endpoint selftest\n");
        failed = 1;
    }
    service_audit_t au;
    if (service_audit(&au) == 0 && au.registers >= 2 &&
        au.lookups > 0 && au.lookup_denied > 0) {
        printf("[init] service audit=OK\n");
    } else {
        printf("[init] FAIL service audit\n");
        failed = 1;
    }
    finte_abi_info_t ai;
    unsigned need = FINTE_ABI_FEATURE_CAPABILITIES |
                    FINTE_ABI_FEATURE_CHANNELS |
                    FINTE_ABI_FEATURE_ENDPOINTS |
                    FINTE_ABI_FEATURE_TAGS |
                    FINTE_ABI_FEATURE_SERVICE_DISCOVERY;
    if (finte_abi_require(FINTE_ABI_MAJOR, FINTE_ABI_MINOR, need) == 0 &&
        finte_abi_query(0, &ai) == 0 &&
        ai.magic == FINTE_ABI_MAGIC &&
        ai.abi_major == FINTE_ABI_MAJOR &&
        ai.struct_size >= FINTE_ABI_INFO_SIZE &&
        ai.page_size == FINTE_ABI_PAGE_SIZE &&
        ai.pointer_bits == FINTE_ABI_POINTER_BITS &&
        ai.max_syscall >= FINTE_SYS_DEV_RESET &&
        finte_abi_query(99, &ai) < 0 &&
        finte_abi_query_ex(FINTE_ABI_MAJOR, 1u << 31, sizeof(ai), &ai) < 0 &&
        finte_abi_query_ex(FINTE_ABI_MAJOR, 0, 8, &ai) < 0) {
        printf("[init] abi=OK\n");
    } else {
        printf("[init] FAIL abi negotiation\n");
        failed = 1;
    }

    /* Filesystem service: obtain an object-bound file capability, prove the
     * namespace escape/write denials, and prove the file capability survives
     * a service crash/restart while new requests use fresh endpoints. */
    int fcap = fs_open_rpc("fs", 'R', "/hello.txt");
    int ffd = fcap >= 0 ? fd_from_cap(fcap) : -1;
    char capbuf[32];
    long capread = ffd >= 0 ? read(ffd, capbuf, sizeof(capbuf)) : -1;
    if (fcap >= 0 && ffd >= 0 && local_len > 0 && capread == local_len &&
        memcmp(capbuf, local, (size_t)local_len) == 0) {
        printf("[init] fs cap RPC OK\n");
    } else {
        printf("[init] FAIL fs cap RPC\n");
        failed = 1;
    }
    if (ffd >= 0 && write(ffd, "x", 1) < 0) {
        printf("[init] fs cap-readonly=OK\n");
    } else {
        printf("[init] FAIL fs cap-readonly\n");
        failed = 1;
    }
    int esc_cap = fs_open_rpc("fs", 'R', "../hello.txt");
    if (esc_cap >= 0) {
        (void)cap_drop(esc_cap);
    }
    if (esc_cap < 0) {
        printf("[init] fs escape-denial=OK\n");
    } else {
        printf("[init] FAIL fs escape-denial\n");
        failed = 1;
    }
    int wcap = fs_open_rpc("fs", 'W', "/hello.txt");
    if (wcap >= 0) {
        (void)cap_drop(wcap);
    }
    if (wcap < 0) {
        printf("[init] fs cap-write-denial=OK\n");
    } else {
        printf("[init] FAIL fs cap-write-denial\n");
        failed = 1;
    }
    if (run_fs_bridge_test(fs) == 0) {
        printf("[init] fs bridge legacy open/exec=OK\n");
    } else {
        printf("[init] FAIL fs bridge legacy open/exec\n");
        failed = 1;
    }
    if (run_fs_bridge_concurrent_test(fs) == 0) {
        printf("[init] fs bridge concurrent=OK\n");
    } else {
        printf("[init] FAIL fs bridge concurrent\n");
        failed = 1;
    }

    static const char wpath[] = "/tmp/fs-svc-w";
    static const char rpath[] = "/tmp/fs-svc-r";
    static const char wdata[] = "hello-fs";
    static const char epath[] = "/tmp/fs-svc-e";
    char wbuf[16];
    fs_stat_t wst;
    if (g_fs_write_ns && fs->writable_ns) {
        int wr = fs_write_rpc("fs", wpath, wdata);
        long wread = wr == 0 ? fs_read_file_rpc("fs", wpath, wbuf,
                                               sizeof(wbuf))
                             : -1;
        if (wr == 0 && wread == (long)strlen(wdata) &&
            memcmp(wbuf, wdata, strlen(wdata)) == 0 &&
            fs_stat_rpc("fs", wpath, &wst) == 0 &&
            wst.size == strlen(wdata)) {
            printf("[init] fs write RPC OK\n");
        } else {
            printf("[init] FAIL fs write RPC\n");
            failed = 1;
        }
        if (fs_rename_rpc("fs", wpath, rpath) == 0 &&
            fs_stat_rpc("fs", wpath, &wst) != 0 &&
            fs_stat_rpc("fs", rpath, &wst) == 0 &&
            fs_read_file_rpc("fs", rpath, wbuf, sizeof(wbuf)) ==
                (long)strlen(wdata) &&
            memcmp(wbuf, wdata, strlen(wdata)) == 0) {
            printf("[init] fs rename RPC OK\n");
        } else {
            printf("[init] FAIL fs rename RPC\n");
            failed = 1;
        }
        if (fs_unlink_rpc("fs", rpath) == 0 &&
            fs_stat_rpc("fs", rpath, &wst) != 0) {
            printf("[init] fs unlink RPC OK\n");
        } else {
            printf("[init] FAIL fs unlink RPC\n");
            failed = 1;
        }
        int escape_ok = fs_write_rpc("fs", epath, "x") == 0 &&
                        fs_rename_rpc("fs", epath, "/hello.txt") != 0 &&
                        fs_unlink_rpc("fs", epath) == 0 &&
                        fs_write_rpc("fs", "/hello.txt", "x") != 0;
        if (escape_ok) {
            printf("[init] fs write-escape-denial=OK\n");
        } else {
            printf("[init] FAIL fs write-escape-denial\n");
            failed = 1;
        }
        /* Policy-composed mount: /data maps the writable source view at an
         * arbitrary virtual mount point distinct from /tmp. */
        static const char vpath[] = "/data/fs-view";
        static const char vdata[] = "mount-ok";
        char vbuf[16];
        if (fs_write_rpc("fs", vpath, vdata) == 0 &&
            fs_read_file_rpc("fs", vpath, vbuf, sizeof(vbuf)) ==
                (long)strlen(vdata) &&
            memcmp(vbuf, vdata, strlen(vdata)) == 0 &&
            fs_unlink_rpc("fs", vpath) == 0 &&
            fs_stat_rpc("fs", vpath, &wst) != 0) {
            printf("[init] view mount /data=OK\n");
        } else {
            printf("[init] FAIL view mount /data\n");
            failed = 1;
        }
    }

    int old_fs_pid = fs->pid;
    (void)kill(old_fs_pid, SIGKILL);
    reap_child(old_fs_pid);
    fs->pid = 0;
    int dead_lookup = service_lookup("fs");
    if (dead_lookup >= 0) {
        (void)cap_drop(dead_lookup);
        printf("[init] FAIL service peer-death lookup\n");
        failed = 1;
    } else {
        printf("[init] service peer-death=OK\n");
    }
    if (service_unregister("fs") != 0 ||
        service_unregister("fs.reply") != 0) {
        printf("[init] FAIL fs unregister\n");
        failed = 1;
    }
    if (fs->req_cap >= 0) {
        (void)cap_drop(fs->req_cap);
        fs->req_cap = -1;
    }
    if (fs->rep_cap >= 0) {
        (void)cap_drop(fs->rep_cap);
        fs->rep_cap = -1;
    }
    fs->running = 0;
    int fs_gone = service_lookup("fs");
    if (fs_gone >= 0) {
        (void)cap_drop(fs_gone);
    }
    char survive[32];
    long sread = ffd >= 0 ? lseek(ffd, 0, 0) : -1;
    if (sread == 0) {
        sread = read(ffd, survive, local_len);
    }
    if (fs_gone < 0 && ffd >= 0 && sread == local_len &&
        memcmp(survive, local, (size_t)local_len) == 0) {
        printf("[init] fs failure-recovery=OK\n");
    } else {
        printf("[init] FAIL fs failure-recovery\n");
        failed = 1;
    }
    if (ffd >= 0) {
        close(ffd);
    }
    if (fcap >= 0) {
        (void)cap_drop(fcap);
    }
    fs->restarts++;
    if (spawn_service(fs) == 0) {
        int ncap = fs_open_rpc("fs", 'R', "/hello.txt");
        int nfd = ncap >= 0 ? fd_from_cap(ncap) : -1;
        long nread = nfd >= 0 ? read(nfd, capbuf, sizeof(capbuf)) : -1;
        int rw_ok = !(g_fs_write_ns && fs->writable_ns) ||
                    (fs_write_rpc("fs", "/tmp/fs-svc-r2", "ok") == 0 &&
                     fs_unlink_rpc("fs", "/tmp/fs-svc-r2") == 0);
        if (ncap >= 0 && nfd >= 0 && nread == local_len &&
            memcmp(capbuf, local, (size_t)local_len) == 0 && rw_ok) {
            printf("[init] fs restart #%d OK\n", fs->restarts);
        } else {
            printf("[init] FAIL fs restart RPC\n");
            failed = 1;
        }
        if (nfd >= 0) {
            close(nfd);
        }
        if (ncap >= 0) {
            (void)cap_drop(ncap);
        }
    } else {
        printf("[init] FAIL fs respawn\n");
        failed = 1;
    }

    struct service *drv = find_driver_service();
    if (drv) {
        char drep[32];
        long drlen = 0;
        if (rpc_call(drv->name, "check", 5, drep, sizeof(drep), &drlen) ==
                0 &&
            drlen >= 2 && memcmp(drep, "OK", 2) == 0) {
            printf("[init] driver %s probe OK\n", drv->device);
            if (drlen >= 8 && memcmp(drep, "OK:IOMMU", 8) == 0) {
                printf("[init] driver %s iommu=OK\n", drv->device);
            }
        } else {
            if (drlen < (long)sizeof(drep)) {
                drep[drlen > 0 ? drlen : 0] = 0;
            }
            printf("[init] FAIL driver %s probe (%s)\n", drv->device, drep);
            failed = 1;
        }
        device_info_t di;
        int devid = find_device_id(INIT_DEVMGR_CAP, drv->device, &di);
        if (devid >= 0 && di.state == DEVICE_STATE_RUNNING &&
            di.dma_pages > 0 && di.queue_pages > 0 && di.irq_bound) {
            printf("[init] driver %s resources granted OK\n", drv->device);
        } else {
            printf("[init] FAIL driver %s grants\n", drv->device);
            failed = 1;
        }

        int old_drv_pid = drv->pid;
        (void)kill(old_drv_pid, SIGKILL);
        reap_child(old_drv_pid);
        drv->pid = 0;
        char drv_reply_name[24];
        service_reply_name(drv->name, drv_reply_name,
                           sizeof(drv_reply_name));
        if (service_unregister(drv->name) != 0 ||
            service_unregister(drv_reply_name) != 0) {
            printf("[init] FAIL driver unregister\n");
            failed = 1;
        }
        if (drv->req_cap >= 0) {
            (void)cap_drop(drv->req_cap);
            drv->req_cap = -1;
        }
        if (drv->rep_cap >= 0) {
            (void)cap_drop(drv->rep_cap);
            drv->rep_cap = -1;
        }
        drv->running = 0;
        int dgone = service_lookup(drv->name);
        if (dgone >= 0) {
            (void)cap_drop(dgone);
        }
        device_info_t released;
        int released_id =
            find_device_id(INIT_DEVMGR_CAP, drv->device, &released);
        if (dgone < 0 && released_id >= 0 &&
            (released.state == DEVICE_STATE_FAULTED ||
             released.state == DEVICE_STATE_STOPPED) &&
            released.owner_pid == 0 && released.dma_pages == 0 &&
            released.queue_pages == 0 && released.irq_bound == 0) {
            printf("[init] driver %s resources released OK\n", drv->device);
        } else {
            printf("[init] FAIL driver %s release\n", drv->device);
            failed = 1;
        }
        drv->restarts++;
        if (spawn_service(drv) == 0) {
            drlen = 0;
            if (rpc_call(drv->name, "check", 5, drep, sizeof(drep),
                         &drlen) == 0 &&
                drlen >= 2 && memcmp(drep, "OK", 2) == 0) {
                printf("[init] driver %s restart #%d OK\n", drv->device,
                       drv->restarts);
            } else {
                printf("[init] FAIL driver %s restart probe\n", drv->device);
                failed = 1;
            }
        } else {
            printf("[init] FAIL driver %s respawn\n", drv->device);
            failed = 1;
        }
    }

    int old_pid = echo->pid;
    (void)kill(old_pid, SIGKILL);
    reap_child(old_pid);
    echo->pid = 0;
    printf("[init] echo service killed pid=%d\n", old_pid);
    if (service_unregister("echo") != 0 ||
        service_unregister("echo.reply") != 0) {
        printf("[init] FAIL echo unregister\n");
        failed = 1;
    }
    if (echo->req_cap >= 0) {
        (void)cap_drop(echo->req_cap);
        echo->req_cap = -1;
    }
    if (echo->rep_cap >= 0) {
        (void)cap_drop(echo->rep_cap);
        echo->rep_cap = -1;
    }
    echo->running = 0;
    int gone = service_lookup("echo");
    if (gone >= 0) {
        (void)cap_drop(gone);
        printf("[init] FAIL stale echo service\n");
        failed = 1;
    }
    echo->restarts++;
    if (spawn_service(echo) == 0) {
        rlen = 0;
        if (rpc_call("echo", "ping", 4, reply, sizeof(reply), &rlen) == 0 &&
            reply_is(reply, rlen, "pong") && echo->pid != old_pid) {
            printf("[init] echo restart #%d OK\n", echo->restarts);
        } else {
            printf("[init] FAIL echo restart RPC\n");
            failed = 1;
        }
    } else {
        printf("[init] FAIL echo respawn\n");
        failed = 1;
    }

    int stop_ok = 1;
    for (int i = 0; i < g_service_count; i++) {
        if (!stop_service(&g_services[i])) {
            stop_ok = 0;
        }
    }
    for (int i = 0; i < g_service_count; i++) {
        int left = service_lookup(g_services[i].name);
        if (left >= 0) {
            (void)cap_drop(left);
            stop_ok = 0;
        }
        char reply_name[24];
        service_reply_name(g_services[i].name, reply_name,
                           sizeof(reply_name));
        left = service_lookup(reply_name);
        if (left >= 0) {
            (void)cap_drop(left);
            stop_ok = 0;
        }
    }
    if (stop_ok) {
        printf("[init] stopped services OK\n");
    } else {
        printf("[init] FAIL stop cleanup\n");
        failed = 1;
    }

    if (failed) {
        printf("[init] FAIL\n");
        return 1;
    }
    printf("[init] PASS\n");
    return 0;
}

int main(int argc, char **argv)
{
    const char *policy =
        (argc > 1 && argv[1] && argv[1][0]) ? argv[1] : NULL;
    if (!policy) {
        policy = "/init.policy";
        int marker = open("/use-driver-policy", O_RDONLY);
        if (marker >= 0) {
            close(marker);
            /* Driver policy needs the bootstrap device-manager capability;
             * exec'd copies of init (e.g. the exec ABI probe) lack it and
             * fall back to the ordinary service policy. */
            if (device_count(INIT_DEVMGR_CAP) >= 0) {
                policy = "/init.driver.policy";
            }
        }
    }
    printf("[init] native service manager starting\n");

    int fd = open(policy, O_RDONLY);
    if (fd < 0) {
        printf("[init] FAIL cannot open policy %s\n", policy);
        return 1;
    }
    close(fd);
    /* The bootstrap root namespace must remain read-only, and the scoped
     * writable namespace (present only for the init supervisor role) may only
     * reach its delegated subtree (/tmp). */
    char write_probe[96];
    g_fs_write_ns = fs_ns_root(INIT_FS_WRITE_NS_CAP, write_probe,
                               sizeof(write_probe)) >= 0;
    int root_w = fs_open_cap(INIT_NS_CAP, "/hello.txt",
                             O_WRONLY | O_CREAT | O_TRUNC);
    int escaped_w = fs_open_cap(INIT_FS_WRITE_NS_CAP, "/hello.txt",
                                O_WRONLY | O_CREAT | O_TRUNC);
    if (root_w >= 0) {
        (void)cap_drop(root_w);
        root_w = 0;
    }
    if (escaped_w >= 0) {
        (void)cap_drop(escaped_w);
        escaped_w = 0;
    }
    if (root_w == 0 || escaped_w == 0) {
        printf("[init] FAIL bootstrap namespace writable\n");
        return 1;
    }
    printf("[init] bootstrap-readonly=OK\n");

    if (parse_policy(policy) != 0) {
        printf("[init] FAIL policy parse\n");
        return 1;
    }
    compose_views();
    int views_ok = 1;
    for (int i = 0; i < g_view_count; i++) {
        if (g_views[i].cap < 0) {
            views_ok = 0;
        }
    }
    if (views_ok) {
        printf("[init] namespace views=%d OK\n", g_view_count);
    } else {
        printf("[init] FAIL namespace view compose\n");
        return 1;
    }
    printf("[init] policy mode=%s services=%d\n",
           g_selftest ? "selftest" : "supervise", g_service_count);

    for (int i = 0; i < g_service_count; i++) {
        if (spawn_service(&g_services[i]) != 0) {
            printf("[init] FAIL starting %s\n", g_services[i].name);
            for (int j = 0; j < i; j++) {
                (void)stop_service(&g_services[j]);
            }
            return 1;
        }
    }

    if (!g_selftest) {
        supervise_loop();
        return 0;
    }
    int rc = selftest_run();
    if (rc != 0) {
        for (int i = 0; i < g_service_count; i++) {
            (void)stop_service(&g_services[i]);
        }
    }
    return rc;
}
