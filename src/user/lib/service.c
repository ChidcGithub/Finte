#include <service.h>
#include <string.h>
#include "syscall.h"

#define SYS_SERVICE_REG   15
#define SYS_SERVICE_LOOK  16
#define SYS_SERVICE_UNREG 17
#define SYS_IPC_SEND      210
#define SYS_IPC_RECV      211
#define SYS_IPC_SEND_CAP  212
#define SYS_IPC_RECV_CAP  213
#define SYS_CHAN_CREATE   214
#define SYS_IPC_SEND_TAG  215
#define SYS_IPC_RECV_TAG  216
#define SYS_CHAN_INFO     217
#define SYS_CHAN_ENDPOINT_CREATE 218
#define SYS_CHAN_CLOSE    219
#define SYS_SERVICE_AUDIT 221
#define SYS_FS_OPEN_CRED  247
#define SYS_FS_NS_ROOT    250
#define SYS_FS_OPEN       251
#define SYS_FS_STAT       252
#define SYS_FD_FROM_CAP   253
#define SYS_FS_RENAME     254
#define SYS_FS_UNLINK     255
#define SYS_FS_RESOLVE    257
#define SYS_NS_COMPOSE    258
#define SYS_FS_BIND       259
#define SYS_CAP_DROP      34
#define SYS_CAP_MASK_TYPE 35

int service_register_rights(const char *name, int cap, unsigned client_rights)
{
    if (!name || !*name) {
        return -1;
    }
    long len = (long)strlen(name);
    return (int)fuser_syscall6(SYS_SERVICE_REG, (long)name, len, cap,
                               (long)client_rights, 0, 0);
}

int service_register(const char *name, int cap)
{
    return service_register_rights(name, cap, 0);
}

int channel_create_rights(unsigned rights, unsigned capacity)
{
    return (int)fuser_syscall(SYS_CHAN_CREATE, (long)rights, (long)capacity,
                              0);
}

int channel_create(void)
{
    return channel_create_rights(0, 0);
}

int channel_create_pair(unsigned rights_a, unsigned rights_b,
                        unsigned capacity, int *first, int *second)
{
    int pair[2] = { -1, -1 };
    long r = fuser_syscall6(SYS_CHAN_ENDPOINT_CREATE, (long)rights_a,
                            (long)rights_b, (long)capacity, (long)pair, 0, 0);
    if (r < 0) {
        return -1;
    }
    if (first) {
        *first = pair[0];
    }
    if (second) {
        *second = pair[1];
    }
    return 0;
}

int channel_close(int cap)
{
    long r = fuser_syscall(SYS_CHAN_CLOSE, cap, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int chan_info(int cap, chan_info_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(SYS_CHAN_INFO, cap, (long)out, 0);
    return r < 0 ? -1 : (int)r;
}

int fs_ns_root(int ns_cap, char *buf, size_t len)
{
    if (!buf || len == 0) {
        return -1;
    }
    long r = fuser_syscall(SYS_FS_NS_ROOT, ns_cap, (long)buf, (long)len);
    return (int)r;
}

int fs_open_cap(int ns_cap, const char *path, unsigned flags)
{
    if (!path) {
        return -1;
    }
    long plen = (long)strlen(path);
    if (plen <= 0 || plen >= 96) {
        return -1;
    }
    long r = fuser_syscall6(SYS_FS_OPEN, ns_cap, (long)path, plen,
                            (long)flags, 0, 0);
    return (int)r;
}

int fs_stat_cap(int ns_cap, const char *path, fs_stat_t *out)
{
    if (!path || !out) {
        return -1;
    }
    long plen = (long)strlen(path);
    if (plen <= 0 || plen >= 96) {
        return -1;
    }
    long r = fuser_syscall6(SYS_FS_STAT, ns_cap, (long)path, plen,
                            (long)out, 0, 0);
    return (int)r;
}

int fs_rename_cap(int ns_cap, const char *from, const char *to)
{
    if (!from || !to) {
        return -1;
    }
    long flen = (long)strlen(from);
    long tlen = (long)strlen(to);
    if (flen <= 0 || flen >= 96 || tlen <= 0 || tlen >= 96) {
        return -1;
    }
    long r = fuser_syscall6(SYS_FS_RENAME, ns_cap, (long)from, flen,
                            (long)to, tlen, 0);
    return r < 0 ? -1 : 0;
}

int fs_unlink_cap(int ns_cap, const char *path)
{
    if (!path) {
        return -1;
    }
    long plen = (long)strlen(path);
    if (plen <= 0 || plen >= 96) {
        return -1;
    }
    long r = fuser_syscall6(SYS_FS_UNLINK, ns_cap, (long)path, plen,
                            0, 0, 0);
    return r < 0 ? -1 : 0;
}

int fs_open_cap_as(int ns_cap, const char *path, unsigned flags,
                   unsigned uid, unsigned gid)
{
    if (!path) {
        return -1;
    }
    long plen = (long)strlen(path);
    if (plen <= 0 || plen >= 96) {
        return -1;
    }
    long r = fuser_syscall6(SYS_FS_OPEN_CRED, ns_cap, (long)path, plen,
                            (long)flags, (long)uid, (long)gid);
    return (int)r;
}

int fs_resolve_cap(int ns_cap, const char *path, char *buf, size_t len,
                   unsigned need)
{
    if (!path || !buf || len < 2) {
        return -1;
    }
    long plen = (long)strlen(path);
    if (plen <= 0 || plen >= 96) {
        return -1;
    }
    long r = fuser_syscall6(SYS_FS_RESOLVE, ns_cap, (long)path, plen,
                            (long)buf, (long)len, (long)need);
    return r < 0 ? -1 : (int)r;
}

int ns_compose(const finte_ns_mount_spec_t *specs, unsigned count)
{
    if (!specs || count == 0 || count > FINTE_ABI_NS_MAX_MOUNTS) {
        return -1;
    }
    long r = fuser_syscall(SYS_NS_COMPOSE, (long)specs, (long)count, 0);
    return r < 0 ? -1 : (int)r;
}

int fs_bind(int req_cap, int rep_cap)
{
    long r = fuser_syscall(SYS_FS_BIND, req_cap, rep_cap, 0);
    return r < 0 ? -1 : 0;
}

int fd_from_cap(int cap)
{
    return (int)fuser_syscall(SYS_FD_FROM_CAP, cap, 0, 0);
}

int service_lookup(const char *name)
{
    if (!name || !*name) {
        return -1;
    }
    long len = (long)strlen(name);
    return (int)fuser_syscall(SYS_SERVICE_LOOK, (long)name, len, 0);
}

int service_unregister(const char *name)
{
    if (!name || !*name) {
        return -1;
    }
    long len = (long)strlen(name);
    return (int)fuser_syscall(SYS_SERVICE_UNREG, (long)name, len, 0);
}

int service_audit(service_audit_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(SYS_SERVICE_AUDIT, (long)out, 0, 0);
    return r < 0 ? -1 : (int)r;
}

long ipc_send(int cap, const void *buf, size_t len)
{
    if (!buf && len) {
        return -1;
    }
    return fuser_syscall(SYS_IPC_SEND, cap, (long)buf, (long)len);
}

long ipc_send_tag(int cap, const void *buf, size_t len, unsigned tag)
{
    if (!buf && len) {
        return -1;
    }
    return fuser_syscall6(SYS_IPC_SEND_TAG, cap, (long)buf, (long)len,
                          (long)tag, 0, 0);
}

long ipc_recv(int cap, void *buf, size_t len)
{
    if (!buf && len) {
        return -1;
    }
    return fuser_syscall(SYS_IPC_RECV, cap, (long)buf, (long)len);
}

long ipc_recv_tag(int cap, void *buf, size_t len, unsigned *tag)
{
    if (!buf && len) {
        return -1;
    }
    return fuser_syscall6(SYS_IPC_RECV_TAG, cap, (long)buf, (long)len,
                          (long)tag, 0, 0);
}

long ipc_recv_tag_cap(int cap, void *buf, size_t len, unsigned *tag,
                      int *cap_out)
{
    if ((!buf && len) || !cap_out) {
        return -1;
    }
    int received_cap = -1;
    long r = fuser_syscall6(SYS_IPC_RECV_CAP, cap, (long)tag, (long)buf,
                            (long)len, (long)&received_cap, 0);
    if (r < 0) {
        return -1;
    }
    *cap_out = received_cap;
    return r;
}

int cap_send(int channel_cap, int cap)
{
    return cap_send_tag(channel_cap, cap, 0);
}

int cap_send_tag(int channel_cap, int cap, unsigned tag)
{
    long r = fuser_syscall6(SYS_IPC_SEND_CAP, channel_cap, cap, (long)tag,
                            0, 0, 0);
    return r < 0 ? -1 : 0;
}

int cap_recv(int channel_cap)
{
    return cap_recv_tag(channel_cap, 0);
}

int cap_recv_tag(int channel_cap, unsigned *tag)
{
    return (int)fuser_syscall6(SYS_IPC_RECV_CAP, channel_cap, (long)tag,
                               0, 0, 0, 0);
}

int cap_drop(int cap)
{
    long r = fuser_syscall(SYS_CAP_DROP, cap, 0, 0);
    return r < 0 ? -1 : 0;
}

int cap_mask_type(int node_type, unsigned keep_rights)
{
    long r = fuser_syscall(SYS_CAP_MASK_TYPE, node_type, (long)keep_rights, 0);
    return r < 0 ? -1 : (int)r;
}
