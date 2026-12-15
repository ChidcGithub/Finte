#include "finte/finte.h"
#include "finte/service.h"

#define FSERVICE_MAX 32
#define FSERVICE_NAME 24

typedef struct fservice {
    uint8_t used;
    char name[FSERVICE_NAME];
    fhandle_t handle;
    fhandle_t scope;
    uint32_t rights;
    uint32_t owner;
} fservice_t;

static fservice_t g_services[FSERVICE_MAX];
static fservice_audit_t g_service_audit;
static volatile int g_service_lock;

static uint64_t service_lock(void)
{
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&g_service_lock);
    return flags;
}

static void service_unlock(uint64_t flags)
{
    hal_spin_unlock(&g_service_lock);
    hal_irq_restore(flags);
}

static fhandle_t service_scope(fproc_t *p)
{
    if (!p || !p->flow) {
        return FINTE_HANDLE_NONE;
    }
    fthread_t *t = finte_cap_target_thread(p->flow);
    if (!t) {
        return FINTE_HANDLE_NONE;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        fcap_t *c = &t->caps[i];
        if (!finte_handle_valid(c->handle) ||
            ((c->rights & t->cap_rights) & FINTE_R_READ) == 0) {
            continue;
        }
        fnode_t *n = finte_node_get(c->handle);
        if (n && c->epoch == n->epoch &&
            n->type == FINTE_NODE_NAMESPACE) {
            return c->handle;
        }
    }
    return FINTE_HANDLE_NONE;
}

static int service_find(const char *name, fhandle_t scope)
{
    for (uint32_t i = 0; i < FSERVICE_MAX; i++) {
        if (g_services[i].used &&
            g_services[i].scope == scope &&
            finte_strcmp(g_services[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

uint32_t finte_service_count(void)
{
    uint64_t flags = service_lock();
    uint32_t n = 0;
    for (uint32_t i = 0; i < FSERVICE_MAX; i++) {
        if (g_services[i].used) {
            n++;
        }
    }
    service_unlock(flags);
    return n;
}

void finte_service_audit_get(fservice_audit_t *out)
{
    if (!out) {
        return;
    }
    uint64_t flags = service_lock();
    *out = g_service_audit;
    service_unlock(flags);
}

int finte_service_register_rights(fproc_t *p, const char *name, uint16_t cap,
                                  uint32_t client_rights)
{
    if (!p || !p->flow || !name || !*name ||
        finte_strlen(name) >= FSERVICE_NAME) {
        return FINTE_ERR_INVAL;
    }
    fcap_t c;
    int rc = finte_cap_check(p->flow, cap, FINTE_R_GRANT, &c);
    if (rc < 0) {
        return rc;
    }
    fnode_t *cn = finte_node_get(c.handle);
    if (!cn ||
        (cn->type != FINTE_NODE_CHANNEL &&
         cn->type != FINTE_NODE_ENDPOINT)) {
        return FINTE_ERR_TYPE;
    }
    if (cn->type == FINTE_NODE_ENDPOINT &&
        !finte_endpoint_is_live(c.handle)) {
        return FINTE_ERR_STATE;
    }
    uint32_t rights = c.rights;
    if (client_rights != 0) {
        if ((client_rights & ~c.rights) != 0) {
            return FINTE_ERR_PERM;
        }
        rights = client_rights;
    }
    fhandle_t scope = service_scope(p);
    if (!finte_handle_valid(scope)) {
        return FINTE_ERR_PERM;
    }
    uint64_t flags = service_lock();
    int slot = service_find(name, scope);
    if (slot >= 0) {
        if (g_services[slot].owner != p->pid) {
            service_unlock(flags);
            return FINTE_ERR_STATE;
        }
        fhandle_t old = g_services[slot].handle;
        g_services[slot].handle = c.handle;
        g_services[slot].rights = rights;
        finte_node_ref(c.handle);
        g_service_audit.updates++;
        service_unlock(flags);
        finte_node_unref(old);
        return 0;
    }
    for (uint32_t i = 0; i < FSERVICE_MAX; i++) {
        if (!g_services[i].used) {
            g_services[i].used = 1;
            finte_strlcpy(g_services[i].name, name, sizeof(g_services[i].name));
            g_services[i].handle = c.handle;
            g_services[i].scope = scope;
            g_services[i].rights = rights;
            g_services[i].owner = p->pid;
            finte_node_ref(c.handle);
            g_service_audit.registers++;
            service_unlock(flags);
            return 0;
        }
    }
    service_unlock(flags);
    return FINTE_ERR_NOMEM;
}

int finte_service_register(fproc_t *p, const char *name, uint16_t cap)
{
    return finte_service_register_rights(p, name, cap, 0);
}

int finte_service_lookup(fproc_t *p, const char *name)
{
    if (!p || !p->flow || !name) {
        return FINTE_ERR_INVAL;
    }
    fhandle_t scope = service_scope(p);
    if (!finte_handle_valid(scope)) {
        uint64_t flags = service_lock();
        g_service_audit.lookup_denied++;
        service_unlock(flags);
        return FINTE_ERR_PERM;
    }
    uint64_t flags = service_lock();
    int slot = service_find(name, scope);
    if (slot < 0) {
        g_service_audit.lookup_denied++;
        service_unlock(flags);
        return FINTE_ERR_NOENT;
    }
    fhandle_t h = g_services[slot].handle;
    uint32_t rights = g_services[slot].rights;
    if (!finte_endpoint_is_live(h)) {
        g_service_audit.lookup_denied++;
        service_unlock(flags);
        return FINTE_ERR_NOENT;
    }
    service_unlock(flags);
    int out = finte_cap_install(p->flow, h, rights);
    flags = service_lock();
    if (out >= 0) {
        g_service_audit.lookups++;
    } else {
        g_service_audit.lookup_denied++;
    }
    service_unlock(flags);
    return out;
}

int finte_service_unregister(fproc_t *p, const char *name)
{
    if (!p || !name) {
        return FINTE_ERR_INVAL;
    }
    fhandle_t scope = service_scope(p);
    if (!finte_handle_valid(scope)) {
        return FINTE_ERR_PERM;
    }
    uint64_t flags = service_lock();
    int slot = service_find(name, scope);
    if (slot < 0 || g_services[slot].owner != p->pid) {
        service_unlock(flags);
        return FINTE_ERR_NOENT;
    }
    fhandle_t old = g_services[slot].handle;
    finte_memset(&g_services[slot], 0, sizeof(g_services[slot]));
    g_service_audit.unregisters++;
    service_unlock(flags);
    finte_node_unref(old);
    return 0;
}

void finte_service_owner_exit(uint32_t pid)
{
    fhandle_t old[FSERVICE_MAX];
    uint32_t n = 0;
    uint64_t flags = service_lock();
    for (uint32_t i = 0; i < FSERVICE_MAX; i++) {
        if (g_services[i].used && g_services[i].owner == pid) {
            old[n++] = g_services[i].handle;
            finte_memset(&g_services[i], 0, sizeof(g_services[i]));
            g_service_audit.owner_exits++;
        }
    }
    service_unlock(flags);
    for (uint32_t i = 0; i < n; i++) {
        finte_chan_close_by_handle(old[i]);
        finte_node_unref(old[i]);
    }
}
