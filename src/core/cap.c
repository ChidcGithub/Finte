#include "finte/object.h"
#include "finte/verb.h"

fthread_t *finte_cap_target_thread(fflow_t *f)
{
    if (!f) {
        return NULL;
    }
    fthread_t *t = finte_thread_current();
    if (t && t->in_use && t->flow == f) {
        return t;
    }
    t = f->thread;
    if (t && t->in_use && t->flow == f) {
        return t;
    }
    return NULL;
}

const fthread_t *finte_cap_target_thread_const(const fflow_t *f)
{
    return finte_cap_target_thread((fflow_t *)f);
}

int finte_cap_thread_slot_ok(fflow_t *f, uint16_t cap)
{
    if (!f || cap >= FINTE_MAX_CAPS) {
        return 0;
    }
    fthread_t *t = finte_cap_target_thread(f);
    return t && (t->cap_slots & (1u << cap)) != 0;
}

uint32_t finte_cap_thread_rights(fflow_t *f, uint32_t rights)
{
    fthread_t *t = finte_cap_target_thread(f);
    return t ? (rights & t->cap_rights) : 0;
}

int finte_cap_free_slots(fflow_t *f)
{
    if (!f) {
        return 0;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t) {
        return 0;
    }
    int n = 0;
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (finte_handle_valid(t->caps[i].handle)) {
            continue;
        }
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        n++;
    }
    return n;
}

uint16_t finte_cap_table_count(fflow_t *f)
{
    fthread_t *t = finte_cap_target_thread(f);
    return t ? t->cap_count : 0;
}

void finte_cap_clear_thread(fthread_t *t)
{
    if (!t) {
        return;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        fcap_t *c = &t->caps[i];
        if (finte_handle_valid(c->handle)) {
            finte_node_unref(c->handle);
            finte_core.stats.caps_dropped++;
        }
        finte_memset(c, 0, sizeof(*c));
        c->handle = FINTE_HANDLE_NONE;
    }
    t->cap_count = 0;
}

int finte_cap_copy_thread(fthread_t *dst, const fthread_t *src)
{
    if (!dst) {
        return -1;
    }
    if (dst == src) {
        return 0;
    }
    finte_cap_clear_thread(dst);
    if (!src) {
        return 0;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        const fcap_t *sc = &src->caps[i];
        if (!finte_handle_valid(sc->handle)) {
            continue;
        }
        dst->caps[i] = *sc;
        finte_node_ref(sc->handle);
        if (i + 1u > dst->cap_count) {
            dst->cap_count = (uint16_t)(i + 1u);
        }
    }
    return 0;
}

static uint32_t cap_allowed_rights(uint16_t type)
{
    switch (type) {
    case FINTE_NODE_CONSOLE:
        return FINTE_R_READ | FINTE_R_WRITE | FINTE_R_CONTROL |
               FINTE_R_GRANT;
    case FINTE_NODE_CHANNEL:
        return FINTE_R_SEND | FINTE_R_RECV | FINTE_R_CONTROL |
               FINTE_R_GRANT;
    case FINTE_NODE_ARENA:
        return FINTE_R_READ | FINTE_R_WRITE | FINTE_R_CONTROL |
               FINTE_R_GRANT;
    case FINTE_NODE_FLOW:
        return FINTE_R_READ | FINTE_R_CONTROL | FINTE_R_GRANT |
               FINTE_R_SIGNAL;
    case FINTE_NODE_FLOW_GROUP:
        return FINTE_R_READ | FINTE_R_CONTROL | FINTE_R_GRANT;
    case FINTE_NODE_FILE:
    case FINTE_NODE_DIR:
    case FINTE_NODE_NAMESPACE:
        return FINTE_R_READ | FINTE_R_WRITE | FINTE_R_CONTROL |
               FINTE_R_GRANT;
    case FINTE_NODE_DEVICE:
        return FINTE_R_DEVICE_RES | FINTE_R_CONTROL | FINTE_R_GRANT;
    case FINTE_NODE_DEVMGR:
        return FINTE_R_CONTROL | FINTE_R_GRANT;
    case FINTE_NODE_ENDPOINT:
        return FINTE_R_SEND | FINTE_R_RECV | FINTE_R_CONTROL |
               FINTE_R_GRANT;
    default:
        return FINTE_R_ALL;
    }
}

static int cap_install(fflow_t *f, fhandle_t h, uint32_t rights,
                       uint32_t flags, uint64_t offset, uint64_t length)
{
    fnode_t *node = finte_node_get(h);
    fthread_t *t = finte_cap_target_thread(f);
    if (!f || !node) {
        return FINTE_ERR_NOENT;
    }
    if (!t) {
        return FINTE_ERR_STATE;
    }
    if ((rights & ~cap_allowed_rights(node->type)) != 0) {
        return FINTE_ERR_PERM;
    }
    uint32_t installed_rights =
        rights == 0 ? 0 : (rights & t->cap_rights);
    if (rights != 0 && installed_rights == 0) {
        return FINTE_ERR_PERM;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (finte_handle_valid(t->caps[i].handle)) {
            continue;
        }
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        t->caps[i].handle = h;
        t->caps[i].rights = installed_rights;
        t->caps[i].flags = flags;
        t->caps[i].offset = offset;
        t->caps[i].length = length;
        t->caps[i].epoch = node->epoch;
        t->caps[i].reserved = 0;
        finte_node_ref(h);
        if (i + 1 > t->cap_count) {
            t->cap_count = (uint16_t)(i + 1);
        }
        finte_core.stats.caps_installed++;
        return (int)i;
    }
    return FINTE_ERR_PERM;
}

int finte_cap_install(fflow_t *f, fhandle_t h, uint32_t rights)
{
    return cap_install(f, h, rights, 0, 0, 0);
}

int finte_cap_install_scoped(fflow_t *f, fhandle_t h, uint32_t rights,
                             uint64_t offset, uint64_t length)
{
    if (length == 0 || offset + length < offset) {
        return FINTE_ERR_INVAL;
    }
    return cap_install(f, h, rights, FINTE_CAP_SCOPED, offset, length);
}

int finte_cap_install_cap(fflow_t *f, const fcap_t *cap)
{
    if (!cap) {
        return FINTE_ERR_INVAL;
    }
    return cap_install(f, cap->handle, cap->rights, cap->flags,
                       cap->offset, cap->length);
}

int finte_cap_install_cap_at(fflow_t *f, uint16_t slot, const fcap_t *cap)
{
    fthread_t *t = finte_cap_target_thread(f);
    if (!f || !cap || slot >= FINTE_MAX_CAPS || !t) {
        return FINTE_ERR_INVAL;
    }
    fnode_t *node = finte_node_get(cap->handle);
    if (!node) {
        return FINTE_ERR_NOENT;
    }
    if ((cap->rights & ~cap_allowed_rights(node->type)) != 0) {
        return FINTE_ERR_PERM;
    }
    if (finte_handle_valid(t->caps[slot].handle)) {
        return FINTE_ERR_STATE;
    }
    if ((t->cap_slots & (1u << slot)) == 0) {
        return FINTE_ERR_PERM;
    }
    uint32_t rights =
        cap->rights == 0 ? 0 : (cap->rights & t->cap_rights);
    if (cap->rights != 0 && rights == 0) {
        return FINTE_ERR_PERM;
    }
    t->caps[slot] = *cap;
    t->caps[slot].rights = rights;
    t->caps[slot].epoch = node->epoch;
    t->caps[slot].reserved = 0;
    finte_node_ref(cap->handle);
    if (slot + 1u > t->cap_count) {
        t->cap_count = (uint16_t)(slot + 1u);
    }
    finte_core.stats.caps_installed++;
    return (int)slot;
}

int finte_cap_install_arena_pages(fflow_t *f, fhandle_t arena,
                                  uint32_t first_page, uint32_t pages,
                                  uint32_t rights)
{
    fnode_t *n = finte_node_get(arena);
    if (!n || n->type != FINTE_NODE_ARENA) {
        return FINTE_ERR_TYPE;
    }
    farena_t *a = &finte_core.arenas[n->index];
    uint64_t offset = (uint64_t)first_page * 4096u;
    uint64_t length = (uint64_t)pages * 4096u;
    if (pages == 0 || offset / 4096u != first_page ||
        offset + length < offset || offset + length > a->size) {
        return FINTE_ERR_RANGE;
    }
    fret_t r = finte_arena_reserve(a, offset, length);
    if (finte_failed(r)) {
        return r.status;
    }
    return finte_cap_install_scoped(f, arena, rights, offset, length);
}

int finte_cap_check(fflow_t *f, uint16_t cap, uint32_t need, fcap_t *out)
{
    if (!f || cap >= FINTE_MAX_CAPS) {
        finte_core.stats.caps_denied++;
        return FINTE_ERR_INVAL;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_STATE;
    }
    if ((t->cap_slots & (1u << cap)) == 0) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_PERM;
    }
    fcap_t *c = &t->caps[cap];
    if (!finte_handle_valid(c->handle)) {
        finte_core.stats.caps_denied++;
        return FINTE_ERR_NOENT;
    }
    fnode_t *n = finte_node_get(c->handle);
    if (!n) {
        finte_core.stats.caps_denied++;
        c->handle = FINTE_HANDLE_NONE;
        c->rights = 0;
        c->epoch = 0;
        return FINTE_ERR_NOENT;
    }
    if (c->epoch != n->epoch) {
        finte_core.stats.caps_denied++;
        finte_node_unref(c->handle);
        c->handle = FINTE_HANDLE_NONE;
        c->rights = 0;
        c->epoch = 0;
        return FINTE_ERR_NOENT;
    }
    uint32_t effective = c->rights & t->cap_rights;
    if ((effective & need) != need) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_PERM;
    }
    if (out) {
        *out = *c;
        out->rights = effective;
    }
    return 0;
}

int finte_cap_drop_index(fflow_t *f, uint16_t cap)
{
    fthread_t *t = finte_cap_target_thread(f);
    if (!f || !t || cap >= FINTE_MAX_CAPS) {
        return FINTE_ERR_INVAL;
    }
    fcap_t *c = &t->caps[cap];
    if (!finte_handle_valid(c->handle)) {
        return FINTE_ERR_NOENT;
    }
    fhandle_t h = c->handle;
    c->handle = FINTE_HANDLE_NONE;
    c->rights = 0;
    c->flags = 0;
    c->offset = 0;
    c->length = 0;
    c->epoch = 0;
    finte_core.stats.caps_dropped++;
    finte_node_unref(h);
    return 0;
}

/* Node-wide revocation: advance the object's epoch and keep the caller's cap
 * current. All other capabilities for the same node become stale on their
 * next check (a scoped, non-transitive v0.1 revocation primitive). */
int finte_cap_revoke(fflow_t *f, uint16_t cap)
{
    if (!f || cap >= FINTE_MAX_CAPS) {
        return FINTE_ERR_INVAL;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t) {
        return FINTE_ERR_STATE;
    }
    if ((t->cap_slots & (1u << cap)) == 0) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_PERM;
    }
    fcap_t *c = &t->caps[cap];
    if (!finte_handle_valid(c->handle)) {
        return FINTE_ERR_NOENT;
    }
    uint32_t effective = c->rights & t->cap_rights;
    if ((effective & FINTE_R_CONTROL) == 0) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_PERM;
    }
    fnode_t *n = finte_node_get(c->handle);
    if (!n || c->epoch != n->epoch) {
        return FINTE_ERR_NOENT;
    }
    n->epoch++;
    if (n->epoch == 0) {
        n->epoch = 1;
        /* Epoch wrap is theoretical; refresh all caps to the new baseline. */
        c->epoch = 1;
    } else {
        c->epoch = n->epoch;
    }
    return 0;
}

int finte_cap_mask_type(fflow_t *f, uint32_t node_type, uint32_t keep_rights)
{
    if (!f) {
        return -1;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t) {
        return -1;
    }
    int changed = 0;
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        fcap_t *c = &t->caps[i];
        if (!finte_handle_valid(c->handle)) {
            continue;
        }
        fnode_t *n = finte_node_get(c->handle);
        if (!n || n->type != node_type) {
            continue;
        }
        uint32_t next = c->rights & keep_rights;
        if (next != c->rights) {
            c->rights = next;
            changed++;
        }
    }
    return changed;
}

void finte_cap_drop_all(fflow_t *f)
{
    if (!f) {
        return;
    }
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (f->threads[i]) {
            finte_cap_clear_thread(f->threads[i]);
        }
    }
    if (f->thread) {
        finte_cap_clear_thread(f->thread);
    }
}
