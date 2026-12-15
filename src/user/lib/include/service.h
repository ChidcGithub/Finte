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

int service_register(const char *name, int cap);
int service_lookup(const char *name);
int service_unregister(const char *name);

long ipc_send(int cap, const void *buf, size_t len);
long ipc_recv(int cap, void *buf, size_t len);
int cap_send(int channel_cap, int cap);
int cap_recv(int channel_cap);
int cap_drop(int cap);
int cap_mask_type(int node_type, unsigned keep_rights);

#endif /* FINTE_USER_SERVICE_H */
