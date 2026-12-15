/* Capability-based user-service registry.
 *
 * A service registers an existing capability under a short name. Lookup
 * installs a fresh capability in the caller's table; the registry owns one
 * node reference for the lifetime of the entry. */
#ifndef FINTE_SERVICE_H
#define FINTE_SERVICE_H

#include "finte/base.h"
#include "finte/object.h"

struct fproc;

typedef struct fservice_audit {
    uint32_t registers;
    uint32_t updates;
    uint32_t unregisters;
    uint32_t lookups;
    uint32_t lookup_denied;
    uint32_t owner_exits;
} fservice_audit_t;

int finte_service_register(struct fproc *p, const char *name, uint16_t cap);
/* Register an endpoint while exposing only client_rights to lookup callers.
 * client_rights must be a subset of the registered capability's rights and
 * cannot exceed it. A zero mask keeps the legacy full-rights behavior. */
int finte_service_register_rights(struct fproc *p, const char *name,
                                  uint16_t cap, uint32_t client_rights);
int finte_service_lookup(struct fproc *p, const char *name);
int finte_service_unregister(struct fproc *p, const char *name);
void finte_service_owner_exit(uint32_t pid);
uint32_t finte_service_count(void);
void finte_service_audit_get(fservice_audit_t *out);

#endif /* FINTE_SERVICE_H */
