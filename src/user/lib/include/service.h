#ifndef FINTE_USER_SERVICE_H
#define FINTE_USER_SERVICE_H

#include <stddef.h>
#include <finte_abi.h>

/* Native capability and service helpers.
 *
 * A service is a named capability registered by its owning process. Lookup
 * installs a fresh capability slot in the caller with the same rights; the
 * registry entry disappears when the owner exits. Capabilities can also be
 * passed directly over a channel with cap_send/cap_recv. */
#define CAP_TYPE_CHANNEL    2
#define CAP_TYPE_FLOW       4
#define CAP_TYPE_NAMESPACE  7
#define CAP_TYPE_FLOW_GROUP 8
#define CAP_TYPE_ENDPOINT   11
#define CAP_RIGHT_READ    1u
#define CAP_RIGHT_WRITE   2u
#define CAP_RIGHT_SEND    4u
#define CAP_RIGHT_RECV    8u
#define CAP_RIGHT_EXEC    16u
#define CAP_RIGHT_GRANT   32u
#define CAP_RIGHT_CONTROL 64u
#define CAP_RIGHT_SIGNAL  128u
#define CAP_MAX_SLOTS     32

/* Channel/endpoint info flags (mirror fchan_info_t). */
#define FCHAN_INFO_ENDPOINT    0x01u
#define FCHAN_INFO_PEER_CLOSED 0x02u
#define FCHAN_INFO_PEER_DEAD   0x04u

typedef struct chan_info {
    unsigned long long handle;
    unsigned capacity;
    unsigned count;
    unsigned closed;
    unsigned flags;
    unsigned long long sent;
    unsigned long long received;
    unsigned long long waiting_send;
    unsigned long long waiting_recv;
    char name[24];
} chan_info_t;

typedef struct service_audit {
    unsigned registers;
    unsigned updates;
    unsigned unregisters;
    unsigned lookups;
    unsigned lookup_denied;
    unsigned owner_exits;
} service_audit_t;

int service_register(const char *name, int cap);
int service_register_rights(const char *name, int cap, unsigned client_rights);
int service_lookup(const char *name);
int service_unregister(const char *name);
int service_audit(service_audit_t *out);
int channel_create(void);
int channel_create_rights(unsigned rights, unsigned capacity);
int channel_create_pair(unsigned rights_a, unsigned rights_b,
                        unsigned capacity, int *first, int *second);
int channel_close(int cap);
int chan_info(int cap, chan_info_t *out);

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
int fs_open_cap_as(int ns_cap, const char *path, unsigned flags,
                   unsigned uid, unsigned gid);
int fs_stat_cap(int ns_cap, const char *path, fs_stat_t *out);
int fs_rename_cap(int ns_cap, const char *from, const char *to);
int fs_unlink_cap(int ns_cap, const char *path);
int fs_resolve_cap(int ns_cap, const char *path, char *buf, size_t len,
                   unsigned need);
int ns_compose(const finte_ns_mount_spec_t *specs, unsigned count);
int fs_bind(int req_cap, int rep_cap);
int fd_from_cap(int cap);

long ipc_send(int cap, const void *buf, size_t len);
long ipc_send_tag(int cap, const void *buf, size_t len, unsigned tag);
long ipc_recv(int cap, void *buf, size_t len);
long ipc_recv_tag(int cap, void *buf, size_t len, unsigned *tag);
/* Extended receive: copies message data, writes the correlation tag if
 * non-NULL, and installs an attached capability into *cap_out (or -1 when
 * the message carried none). Returns the copied data length or -1. */
long ipc_recv_tag_cap(int cap, void *buf, size_t len, unsigned *tag,
                      int *cap_out);
int cap_send(int channel_cap, int cap);
int cap_send_tag(int channel_cap, int cap, unsigned tag);
int cap_recv(int channel_cap);
int cap_recv_tag(int channel_cap, unsigned *tag);
int cap_drop(int cap);
int cap_mask_type(int node_type, unsigned keep_rights);

#endif /* FINTE_USER_SERVICE_H */
