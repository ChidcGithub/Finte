#include "finte/object.h"
#include "finte/verb.h"

static fthread_t *cap_current_thread(const fflow_t *f)
{
    if (!f) {
        return NULL;
    }
    fthread_t *t = finte_thread_current();
    if (t && t->in_use && t->flow == f) {
        return t;
    }
    return NULL;
}

int finte_cap_thread_slot_ok(fflow_t *f, uint16_t cap)
{
    if (!f || cap >= FINTE_MAX_CAPS) {
        return 0;
    }
    fthread_t *t = cap_current_thread(f);
    return !t || (t->cap_slots & (1u << cap)) != 0;
}

uint32_t finte_cap_thread_rights(fflow_t *f, uint32_t rights)
{
    fthread_t *t = cap_current_thread(f);
    return t ? (rights & t->cap_rights) : rights;
}

int finte_cap_free_slots(fflow_t *f)
{
    if (!f) {
        return 0;
    }
    fthread_t *t = cap_current_thread(f);
    int n = 0;
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (finte_handle_valid(f->caps[i].handle)) {
            continue;
        }
        if (t && (t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        n++;
    }
    return n;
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
    if (!f || !node) {
        return FINTE_ERR_NOENT;
    }
    if ((rights & ~cap_allowed_rights(node->type)) != 0) {
        return FINTE_ERR_PERM;
    }
    fthread_t *t = cap_current_thread(f);
    uint32_t installed_rights =
        rights == 0 ? 0 : (t ? (rights & t->cap_rights) : rights);
    if (rights != 0 && installed_rights == 0) {
        return FINTE_ERR_PERM;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (finte_handle_valid(f->caps[i].handle)) {
            continue;
        }
        if (t && (t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        f->caps[i].handle = h;
        f->caps[i].rights = installed_rights;
        f->caps[i].flags = flags;
        f->caps[i].offset = offset;
        f->caps[i].length = length;
        f->caps[i].epoch = node->epoch;
        f->caps[i].reserved = 0;
        finte_node_ref(h);
        if (i + 1 > f->cap_count) {
            f->cap_count = (uint16_t)(i + 1);
        }
        finte_core.stats.caps_installed++;
        return (int)i;
    }
    return t ? FINTE_ERR_PERM : FINTE_ERR_LIMIT;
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
    if (!f || !cap || slot >= FINTE_MAX_CAPS) {
        return FINTE_ERR_INVAL;
    }
    fnode_t *node = finte_node_get(cap->handle);
    if (!node) {
        return FINTE_ERR_NOENT;
    }
    if ((cap->rights & ~cap_allowed_rights(node->type)) != 0) {
        return FINTE_ERR_PERM;
    }
    if (finte_handle_valid(f->caps[slot].handle)) {
        return FINTE_ERR_STATE;
    }
    fthread_t *t = cap_current_thread(f);
    if (t && (t->cap_slots & (1u << slot)) == 0) {
        return FINTE_ERR_PERM;
    }
    uint32_t rights =
        cap->rights == 0 ? 0 : (t ? (cap->rights & t->cap_rights) :
                                    cap->rights);
    if (cap->rights != 0 && rights == 0) {
        return FINTE_ERR_PERM;
    }
    f->caps[slot] = *cap;
    f->caps[slot].rights = rights;
    f->caps[slot].epoch = node->epoch;
    f->caps[slot].reserved = 0;
    finte_node_ref(cap->handle);
    if (slot + 1u > f->cap_count) {
        f->cap_count = (uint16_t)(slot + 1u);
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
    fthread_t *t = cap_current_thread(f);
    if (t && (t->cap_slots & (1u << cap)) == 0) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_PERM;
    }
    fcap_t *c = &f->caps[cap];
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
    uint32_t effective = t ? (c->rights & t->cap_rights) : c->rights;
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
    if (!f || cap >= FINTE_MAX_CAPS) {
        return FINTE_ERR_INVAL;
    }
    fcap_t *c = &f->caps[cap];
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
    fthread_t *t = cap_current_thread(f);
    if (t && (t->cap_slots & (1u << cap)) == 0) {
        finte_core.stats.caps_denied++;
        f->stats.denied++;
        return FINTE_ERR_PERM;
    }
    fcap_t *c = &f->caps[cap];
    if (!finte_handle_valid(c->handle)) {
        return FINTE_ERR_NOENT;
    }
    uint32_t effective = t ? (c->rights & t->cap_rights) : c->rights;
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
    fthread_t *t = cap_current_thread(f);
    int changed = 0;
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (t && (t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        fcap_t *c = &f->caps[i];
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
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (finte_handle_valid(f->caps[i].handle)) {
            finte_cap_drop_index(f, (uint16_t)i);
        }
    }
    f->cap_count = 0;
}
