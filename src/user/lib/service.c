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
#define SYS_FS_NS_ROOT    250
#define SYS_FS_OPEN       251
#define SYS_FS_STAT       252
#define SYS_FD_FROM_CAP   253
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

long ipc_send(int cap, const void *buf, size_t len)
{
    if (!buf && len) {
        return -1;
    }
    return fuser_syscall(SYS_IPC_SEND, cap, (long)buf, (long)len);
}

long ipc_recv(int cap, void *buf, size_t len)
{
    if (!buf && len) {
        return -1;
    }
    return fuser_syscall(SYS_IPC_RECV, cap, (long)buf, (long)len);
}

int cap_send(int channel_cap, int cap)
{
    long r = fuser_syscall(SYS_IPC_SEND_CAP, channel_cap, cap, 0);
    return r < 0 ? -1 : 0;
}

int cap_recv(int channel_cap)
{
    return (int)fuser_syscall(SYS_IPC_RECV_CAP, channel_cap, 0, 0);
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
