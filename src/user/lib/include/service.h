#ifndef FINTE_USER_SERVICE_H
#define FINTE_USER_SERVICE_H

#include <stddef.h>

/* Native capability and service helpers.
 *
 * A service is a named capability registered by its owning process. Lookup
 * installs a fresh capability slot in the caller with the same rights; the
 * registry entry disappears when the owner exits. Capabilities can also be
 * passed directly over a channel with cap_send/cap_recv. */
#define CAP_TYPE_NAMESPACE 7
#define CAP_TYPE_CHANNEL   2
#define CAP_RIGHT_READ    1u
#define CAP_RIGHT_WRITE   2u
#define CAP_RIGHT_SEND    4u
#define CAP_RIGHT_RECV    8u
#define CAP_RIGHT_GRANT   32u
#define CAP_RIGHT_CONTROL 64u
#define CAP_MAX_SLOTS     32

int service_register(const char *name, int cap);
int service_register_rights(const char *name, int cap, unsigned client_rights);
int service_lookup(const char *name);
int service_unregister(const char *name);
int channel_create(void);
int channel_create_rights(unsigned rights, unsigned capacity);

/* User-space filesystem service primitives: the service holds a namespace
 * capability, normalizes paths itself, then obtains object-bound file
 * capabilities for clients. */
typedef struct fs_stat {
    unsigned long long size;
    unsigned mode;
    unsigned perm;
    unsigned uid;
    unsigned gid;
    unsigned long long mtime;
} fs_stat_t;

int fs_ns_root(int ns_cap, char *buf, size_t len);
int fs_open_cap(int ns_cap, const char *path, unsigned flags);
int fs_stat_cap(int ns_cap, const char *path, fs_stat_t *out);
int fd_from_cap(int cap);

long ipc_send(int cap, const void *buf, size_t len);
long ipc_recv(int cap, void *buf, size_t len);
int cap_send(int channel_cap, int cap);
int cap_recv(int channel_cap);
int cap_drop(int cap);
int cap_mask_type(int node_type, unsigned keep_rights);

#endif /* FINTE_USER_SERVICE_H */
