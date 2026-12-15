#include "finte/object.h"
#include "finte/process.h"
#include "finte/device.h"
#include "finte/verb.h"
#include "internal.h"

finte_core_t finte_core;

void finte_core_zero(void)
{
    finte_memset(&finte_core, 0, sizeof(finte_core));
    finte_core.rng = 0x9E3779B9u;
}

void finte_init(void)
{
    if (finte_core.initialized) {
        return;
    }
    finte_core_zero();
    finte_core.initialized = 1;
    finte_core.boot_cycles = hal_cycles();
    for (uint32_t i = 0; i < FINTE_MAX_NODES; i++) {
        finte_core.nodes[i].gen = 1;
    }
    finte_device_manager_init();
}

int finte_is_initialized(void)
{
    return finte_core.initialized;
}

void finte_reset(void)
{
    if (finte_sched_active()) {
        return;
    }
    for (uint32_t i = 0; i < FINTE_MAX_FLOWS; i++) {
        fflow_t *f = &finte_core.flows[i];
        if (!f->in_use) {
            continue;
        }
        for (uint32_t ti = 0; ti < FINTE_MAX_FLOW_THREADS; ti++) {
            if (f->threads[ti]) {
                finte_thread_release(f->threads[ti]);
                f->threads[ti] = NULL;
            }
        }
        f->thread = NULL;
    }
    for (uint32_t i = 0; i < FINTE_MAX_ARENAS; i++) {
        if (finte_core.arenas[i].in_use) {
            finte_arena_destroy(&finte_core.arenas[i]);
        }
    }
    for (uint32_t i = 0; i < FINTE_MAX_NAMESPACES; i++) {
        if (finte_core.namespaces[i].in_use &&
            finte_core.namespaces[i].mounts) {
            hal_pages_free(finte_core.namespaces[i].mounts, 4096);
            finte_core.namespaces[i].mounts = NULL;
        }
    }
    finte_core_zero();
    finte_sched_reset();
    finte_core.initialized = 1;
    finte_core.boot_cycles = hal_cycles();
    for (uint32_t i = 0; i < FINTE_MAX_NODES; i++) {
        finte_core.nodes[i].gen = 1;
    }
    finte_device_manager_init();
}

fnode_t *finte_node_get(fhandle_t h)
{
    if (!finte_handle_valid(h)) {
        return NULL;
    }
    uint32_t slot = finte_handle_slot(h);
    if (slot >= FINTE_MAX_NODES) {
        return NULL;
    }
    fnode_t *n = &finte_core.nodes[slot];
    if (n->type == FINTE_NODE_FREE || n->gen != finte_handle_gen(h)) {
        return NULL;
    }
    return n;
}

fhandle_t finte_node_alloc(uint16_t type, uint32_t index, uint32_t aux)
{
    fcpu_t *cpu = hal_cpu_self();
    uint32_t start = cpu->node_hint % FINTE_MAX_NODES;
    for (uint32_t k = 0; k < FINTE_MAX_NODES; k++) {
        uint32_t i = (start + k) % FINTE_MAX_NODES;
        fnode_t *n = &finte_core.nodes[i];
        if (n->type != FINTE_NODE_FREE) {
            continue;
        }
        if (n->gen == 0) {
            n->gen = 1;
        }
        n->type = type;
        n->flags = 0;
        n->refs = 0;
        n->index = index;
        n->aux = aux;
        n->epoch = 0;
        n->reserved = 0;
        cpu->node_hint = (i + 1u) % FINTE_MAX_NODES;
        return finte_handle_make(i, n->gen);
    }
    return FINTE_HANDLE_NONE;
}

void finte_node_ref(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    if (n) {
        n->refs++;
    }
}

static void release_channel(fnode_t *n)
{
    fchan_t *ch = &finte_core.channels[n->index];
    finte_chan_release_queue(ch);
    ch->in_use = 0;
}

static void release_arena(fnode_t *n)
{
    finte_arena_destroy(&finte_core.arenas[n->index]);
}

static void release_flow(fnode_t *n)
{
    fflow_t *f = &finte_core.flows[n->index];
    if (f->in_use && (f->state == FINTE_FLOW_DEAD ||
                      f->state == FINTE_FLOW_FREE ||
                      f->state == FINTE_FLOW_CREATED)) {
        if (f->space) {
            finte_as_unref(f->space);
            f->space = NULL;
        }
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            if (f->threads[i]) {
                finte_thread_release(f->threads[i]);
                f->threads[i] = NULL;
            }
        }
        f->thread = NULL;
        f->thread_count = 0;
        f->in_use = 0;
    }
}

static void release_flow_group(fnode_t *n)
{
    fflow_group_t *g = &finte_core.flow_groups[n->index];
    for (uint32_t i = 0; i < g->member_count; i++) {
        if (finte_handle_valid(g->members[i])) {
            finte_node_unref(g->members[i]);
        }
        g->members[i] = FINTE_HANDLE_NONE;
    }
    g->member_count = 0;
    g->in_use = 0;
    g->self = FINTE_HANDLE_NONE;
}

static void release_file(fnode_t *n)
{
    finte_core.files[n->index].in_use = 0;
}

static void release_dir(fnode_t *n)
{
    fdir_t *d = &finte_core.dirs[n->index];
    for (uint16_t i = 0; i < d->count; i++) {
        finte_node_unref(d->ents[i].file);
    }
    d->count = 0;
    d->in_use = 0;
}

static void release_namespace(fnode_t *n)
{
    fnamespace_t *ns = &finte_core.namespaces[n->index];
    if (ns->mounts) {
        hal_pages_free(ns->mounts, 4096);
        ns->mounts = NULL;
    }
    ns->mount_count = 0;
    ns->in_use = 0;
    ns->self = FINTE_HANDLE_NONE;
    ns->name[0] = 0;
    ns->root[0] = 0;
}

static void release_device(fnode_t *n)
{
    if (n->index < FINTE_MAX_DEVICES) {
        finte_core.devices[n->index].in_use = 0;
    }
}

static void release_devmgr(fnode_t *n)
{
    (void)n;
    finte_core.devmgr = FINTE_HANDLE_NONE;
}

static void release_endpoint(fnode_t *n)
{
    if (n->index < FINTE_MAX_ENDPOINTS) {
        finte_endpoint_release(&finte_core.endpoints[n->index]);
    }
}

/* Indexed by FINTE_NODE_*; console and free nodes need no cleanup. */
static void (*const release_ops[])(fnode_t *) = {
    [FINTE_NODE_CHANNEL] = release_channel,
    [FINTE_NODE_ARENA] = release_arena,
    [FINTE_NODE_FLOW] = release_flow,
    [FINTE_NODE_FILE] = release_file,
    [FINTE_NODE_DIR] = release_dir,
    [FINTE_NODE_NAMESPACE] = release_namespace,
    [FINTE_NODE_FLOW_GROUP] = release_flow_group,
    [FINTE_NODE_DEVICE] = release_device,
    [FINTE_NODE_DEVMGR] = release_devmgr,
    [FINTE_NODE_ENDPOINT] = release_endpoint,
};

void finte_node_release(fnode_t *n)
{
    if (!n || n->type == FINTE_NODE_FREE) {
        return;
    }
    if (n->type < FINTE_ARRAY_SIZE(release_ops) && release_ops[n->type]) {
        release_ops[n->type](n);
    }

    n->type = FINTE_NODE_FREE;
    n->flags = 0;
    n->refs = 0;
    n->index = 0;
    n->aux = 0;
    n->epoch = 0;
    n->reserved = 0;
    n->gen++;
    if (n->gen == 0) {
        n->gen = 1;
    }
}

void finte_node_unref(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    if (!n) {
        return;
    }
    if (n->refs > 0) {
        n->refs--;
    }
    if (n->refs == 0) {
        finte_node_release(n);
    }
}

uint32_t finte_node_type(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    return n ? n->type : FINTE_NODE_FREE;
}

uint32_t finte_node_refs(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    return n ? n->refs : 0;
}

fhandle_t finte_console_create(const char *name)
{
    (void)name;
    return finte_node_alloc(FINTE_NODE_CONSOLE, 0, 0);
}

fhandle_t finte_channel_create(const char *name, uint16_t capacity)
{
    if (capacity == 0) {
        capacity = 1;
    }
    if (capacity > FINTE_CHAN_CAP) {
        capacity = FINTE_CHAN_CAP;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CHANNELS; i++) {
        fchan_t *ch = &finte_core.channels[i];
        if (ch->in_use) {
            continue;
        }
        finte_memset(ch, 0, sizeof(*ch));
        ch->in_use = 1;
        ch->capacity = capacity;
        finte_strlcpy(ch->name, name ? name : "chan", sizeof(ch->name));
        fhandle_t h = finte_node_alloc(FINTE_NODE_CHANNEL, i, 0);
        if (!h) {
            ch->in_use = 0;
            return FINTE_HANDLE_NONE;
        }
        ch->self = h;
        return h;
    }
    return FINTE_HANDLE_NONE;
}

fhandle_t finte_arena_create(const char *name, size_t bytes)
{
    if (bytes == 0) {
        bytes = 64 * 1024;
    }
    bytes = (bytes + 4095u) & ~(size_t)4095u;
    for (uint32_t i = 0; i < FINTE_MAX_ARENAS; i++) {
        farena_t *a = &finte_core.arenas[i];
        if (a->in_use) {
            continue;
        }
        uint8_t *base = (uint8_t *)hal_pages_alloc(bytes);
        if (!base) {
            return FINTE_HANDLE_NONE;
        }
        finte_memset(base, 0, bytes);
        finte_memset(a, 0, sizeof(*a));
        a->in_use = 1;
        a->base = base;
        a->size = bytes;
        fblock_t *b = (fblock_t *)base;
        b->size = bytes;
        b->next = NULL;
        b->free = 1;
        b->magic = 0xF1A7E000u;
        a->free_list = b;
        finte_strlcpy(a->name, name ? name : "arena", sizeof(a->name));
        fhandle_t h = finte_node_alloc(FINTE_NODE_ARENA, i, 0);
        if (!h) {
            hal_pages_free(base, bytes);
            finte_memset(a, 0, sizeof(*a));
            return FINTE_HANDLE_NONE;
        }
        a->self = h;
        return h;
    }
    return FINTE_HANDLE_NONE;
}

fhandle_t finte_file_create(const char *name, const void *data, size_t size)
{
    for (uint32_t i = 0; i < FINTE_MAX_FILES; i++) {
        ffile_t *file = &finte_core.files[i];
        if (file->in_use) {
            continue;
        }
        finte_memset(file, 0, sizeof(*file));
        file->in_use = 1;
        file->backend = 0;
        file->rights = FINTE_R_READ;
        file->data = (const uint8_t *)data;
        file->size = size;
        finte_strlcpy(file->name, name ? name : "file", sizeof(file->name));
        return finte_node_alloc(FINTE_NODE_FILE, i, 0);
    }
    return FINTE_HANDLE_NONE;
}

int finte_namespace_resolve_path(const char *root, const char *path,
                                 char *out, size_t cap)
{
    if (!root || !*root || root[0] != '/' || !path || !out || cap < 2) {
        return -1;
    }
    /* Normalize root and path as a single absolute path rooted at root. */
    char combined[FDISK_PATH_MAX * 2];
    size_t used = 0;
    const char *parts[2] = { root, path };
    for (int part = 0; part < 2; part++) {
        const char *s = parts[part];
        if (part == 1 && !*s) {
            continue;
        }
        while (*s) {
            while (*s == '/') {
                s++;
            }
            if (!*s) {
                break;
            }
            const char *start = s;
            while (*s && *s != '/') {
                s++;
            }
            size_t len = (size_t)(s - start);
            if (len == 1 && start[0] == '.') {
                continue;
            }
            if (len == 2 && start[0] == '.' && start[1] == '.') {
                return -1;
            }
            if (used + 1u + len >= sizeof(combined)) {
                return -1;
            }
            combined[used++] = '/';
            for (size_t i = 0; i < len; i++) {
                combined[used++] = start[i];
            }
        }
    }
    if (used == 0) {
        combined[used++] = '/';
    }
    combined[used] = 0;
    if (used >= cap) {
        return -1;
    }
    finte_memcpy(out, combined, used + 1u);
    return 0;
}

fhandle_t finte_namespace_create_at(const char *name, const char *root_path)
{
    char root[FDISK_PATH_MAX];
    const char *source = (root_path && *root_path) ? root_path : "/";
    if (finte_namespace_resolve_path("/", source, root, sizeof(root)) != 0) {
        return FINTE_HANDLE_NONE;
    }
    for (uint32_t i = 0; i < FINTE_MAX_NAMESPACES; i++) {
        fnamespace_t *ns = &finte_core.namespaces[i];
        if (ns->in_use) {
            continue;
        }
        finte_memset(ns, 0, sizeof(*ns));
        ns->in_use = 1;
        finte_strlcpy(ns->name, name ? name : "namespace", sizeof(ns->name));
        finte_strlcpy(ns->root, root, sizeof(ns->root));
        fhandle_t h = finte_node_alloc(FINTE_NODE_NAMESPACE, i, 0);
        if (!finte_handle_valid(h)) {
            finte_memset(ns, 0, sizeof(*ns));
            return FINTE_HANDLE_NONE;
        }
        ns->self = h;
        return h;
    }
    return FINTE_HANDLE_NONE;
}

fhandle_t finte_namespace_create(const char *name)
{
    return finte_namespace_create_at(name, "/");
}

static int ns_canonical_path(const char *path, char *out, size_t cap)
{
    if (!path || !out || cap < 2) {
        return -1;
    }
    if (finte_namespace_resolve_path("/", path, out, cap) != 0) {
        return -1;
    }
    return finte_strcmp(out, path) == 0 ? 0 : -1;
}

fhandle_t finte_namespace_compose(const char *name,
                                  const fnamespace_mount_t *mounts,
                                  uint32_t mount_count)
{
    if (!mounts || mount_count == 0 || mount_count > FINTE_NS_MAX_MOUNTS) {
        return FINTE_HANDLE_NONE;
    }
    char canonical[FDISK_PATH_MAX];
    for (uint32_t i = 0; i < mount_count; i++) {
        if (ns_canonical_path(mounts[i].vpath, canonical,
                              sizeof(canonical)) != 0 ||
            ns_canonical_path(mounts[i].root, canonical,
                              sizeof(canonical)) != 0) {
            return FINTE_HANDLE_NONE;
        }
        for (uint32_t j = 0; j < i; j++) {
            if (finte_strcmp(mounts[i].vpath, mounts[j].vpath) == 0) {
                return FINTE_HANDLE_NONE;
            }
        }
    }
    for (uint32_t i = 0; i < FINTE_MAX_NAMESPACES; i++) {
        fnamespace_t *ns = &finte_core.namespaces[i];
        if (ns->in_use) {
            continue;
        }
        fnamespace_mount_t *table = hal_pages_alloc(4096);
        if (!table) {
            return FINTE_HANDLE_NONE;
        }
        finte_memset(table, 0, 4096);
        finte_memcpy(table, mounts,
                     (size_t)mount_count * sizeof(fnamespace_mount_t));
        finte_memset(ns, 0, sizeof(*ns));
        ns->in_use = 1;
        finte_strlcpy(ns->name, name ? name : "namespace", sizeof(ns->name));
        ns->mounts = table;
        ns->mount_count = mount_count;
        const char *root = "/";
        for (uint32_t i = 0; i < mount_count; i++) {
            if (finte_strcmp(table[i].vpath, "/") == 0) {
                root = table[i].root;
                break;
            }
        }
        finte_strlcpy(ns->root, root, sizeof(ns->root));
        fhandle_t h = finte_node_alloc(FINTE_NODE_NAMESPACE, i, 0);
        if (!finte_handle_valid(h)) {
            hal_pages_free(table, 4096);
            finte_memset(ns, 0, sizeof(*ns));
            return FINTE_HANDLE_NONE;
        }
        ns->self = h;
        return h;
    }
    return FINTE_HANDLE_NONE;
}

static int ns_within_root(const char *full, const char *root)
{
    if (!full || !root || full[0] != '/' || root[0] != '/') {
        return 0;
    }
    if (root[1] == 0) {
        return 1;
    }
    size_t rlen = finte_strlen(root);
    return finte_strncmp(full, root, rlen) == 0 &&
           (full[rlen] == 0 || full[rlen] == '/');
}

static int ns_mount_matches(const char *vpath, const char *path,
                            const char **suffix)
{
    if (finte_strcmp(vpath, "/") == 0) {
        *suffix = finte_strcmp(path, "/") == 0 ? "" : path;
        return 1;
    }
    size_t len = finte_strlen(vpath);
    if (finte_strncmp(path, vpath, len) != 0) {
        return 0;
    }
    if (path[len] != 0 && path[len] != '/') {
        return 0;
    }
    *suffix = path + len;
    return 1;
}

int finte_namespace_resolve_cap(fhandle_t ns, const char *path,
                                uint32_t need, char *out, size_t cap)
{
    fnode_t *n = finte_node_get(ns);
    if (!n || n->type != FINTE_NODE_NAMESPACE ||
        n->index >= FINTE_MAX_NAMESPACES) {
        return -1;
    }
    fnamespace_t *obj = &finte_core.namespaces[n->index];
    if (!obj->in_use || !path || !out || cap < 2) {
        return -1;
    }
    char norm[FDISK_PATH_MAX];
    if (finte_namespace_resolve_path("/", path, norm, sizeof(norm)) != 0) {
        return -1;
    }
    const char *best_suffix = NULL;
    const char *best_root = NULL;
    uint32_t best_rights = 0;
    size_t best_len = 0;
    int found = 0;
    if (obj->mounts && obj->mount_count) {
        for (uint32_t i = 0; i < obj->mount_count; i++) {
            fnamespace_mount_t *m = &obj->mounts[i];
            const char *suffix = NULL;
            if (!ns_mount_matches(m->vpath, norm, &suffix)) {
                continue;
            }
            size_t len = finte_strlen(m->vpath);
            if (!found || len > best_len) {
                found = 1;
                best_len = len;
                best_suffix = suffix;
                best_root = m->root;
                best_rights = m->rights;
            }
        }
    } else {
        found = ns_mount_matches("/", norm, &best_suffix);
        best_root = obj->root;
        best_rights = FINTE_R_READ | FINTE_R_WRITE;
    }
    if (!found || (best_rights & need) != need) {
        return -1;
    }
    size_t rlen = finte_strlen(best_root);
    size_t slen = finte_strlen(best_suffix);
    size_t total = rlen + slen;
    int root_slash = finte_strcmp(best_root, "/") == 0 &&
                     best_suffix[0] == '/';
    if (root_slash) {
        total = slen;
    }
    if (total + 1u > cap || total >= FDISK_PATH_MAX) {
        return -1;
    }
    if (root_slash) {
        finte_memcpy(out, best_suffix, slen + 1u);
    } else {
        finte_memcpy(out, best_root, rlen);
        finte_memcpy(out + rlen, best_suffix, slen + 1u);
    }
    return 0;
}

int finte_namespace_contains_real(fhandle_t ns, const char *full,
                                  uint32_t need)
{
    fnode_t *n = finte_node_get(ns);
    if (!n || n->type != FINTE_NODE_NAMESPACE ||
        n->index >= FINTE_MAX_NAMESPACES || !full || full[0] != '/') {
        return 0;
    }
    fnamespace_t *obj = &finte_core.namespaces[n->index];
    if (!obj->in_use) {
        return 0;
    }
    uint32_t best_rights = 0;
    size_t best_len = 0;
    int found = 0;
    if (obj->mounts && obj->mount_count) {
        for (uint32_t i = 0; i < obj->mount_count; i++) {
            fnamespace_mount_t *m = &obj->mounts[i];
            if (!ns_within_root(full, m->root)) {
                continue;
            }
            size_t len = finte_strlen(m->root);
            if (!found || len > best_len) {
                found = 1;
                best_len = len;
                best_rights = m->rights;
            }
        }
    } else if (ns_within_root(full, obj->root)) {
        found = 1;
        best_rights = FINTE_R_READ | FINTE_R_WRITE;
    }
    return found && (best_rights & need) == need;
}

int finte_namespace_is_mount_root(fhandle_t ns, const char *full)
{
    fnode_t *n = finte_node_get(ns);
    if (!n || n->type != FINTE_NODE_NAMESPACE ||
        n->index >= FINTE_MAX_NAMESPACES || !full) {
        return 0;
    }
    fnamespace_t *obj = &finte_core.namespaces[n->index];
    if (!obj->in_use) {
        return 0;
    }
    if (obj->mounts && obj->mount_count) {
        for (uint32_t i = 0; i < obj->mount_count; i++) {
            if (finte_strcmp(obj->mounts[i].root, full) == 0) {
                return 1;
            }
        }
        return 0;
    }
    return finte_strcmp(obj->root, full) == 0;
}

fret_t finte_namespace_lookup(fhandle_t ns, const char **root_out,
                              char *name_out, size_t name_cap)
{
    fnode_t *n = finte_node_get(ns);
    if (!n || n->type != FINTE_NODE_NAMESPACE ||
        n->index >= FINTE_MAX_NAMESPACES) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }
    fnamespace_t *obj = &finte_core.namespaces[n->index];
    if (!obj->in_use) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    if (root_out) {
        *root_out = obj->root;
    }
    if (name_out && name_cap) {
        finte_strlcpy(name_out, obj->name, name_cap);
    }
    return finte_ret_ok(0);
}

fhandle_t finte_dir_create(const char *name)
{
    for (uint32_t i = 0; i < FINTE_MAX_DIRS; i++) {
        fdir_t *d = &finte_core.dirs[i];
        if (d->in_use) {
            continue;
        }
        finte_memset(d, 0, sizeof(*d));
        d->in_use = 1;
        finte_strlcpy(d->name, name ? name : "/", sizeof(d->name));
        fhandle_t h = finte_node_alloc(FINTE_NODE_DIR, i, 0);
        if (!h) {
            d->in_use = 0;
            return FINTE_HANDLE_NONE;
        }
        d->self = h;
        return h;
    }
    return FINTE_HANDLE_NONE;
}

fret_t finte_dir_add(fhandle_t dir, const char *name, fhandle_t file)
{
    fnode_t *dn = finte_node_get(dir);
    fnode_t *fn = finte_node_get(file);
    if (!dn || dn->type != FINTE_NODE_DIR) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }
    if (!fn || fn->type != FINTE_NODE_FILE) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }
    if (!name || !*name) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    fdir_t *d = &finte_core.dirs[dn->index];
    for (uint16_t i = 0; i < d->count; i++) {
        if (finte_strcmp(d->ents[i].name, name) == 0) {
            return finte_ret(FINTE_ERR_EXIST, 0);
        }
    }
    if (d->count >= FINTE_DIR_ENTS) {
        return finte_ret(FINTE_ERR_LIMIT, 0);
    }
    finte_strlcpy(d->ents[d->count].name, name, sizeof(d->ents[0].name));
    d->ents[d->count].file = file;
    finte_node_ref(file);
    d->count++;
    return finte_ret_ok((uint64_t)d->count - 1u);
}

fstats_t finte_get_stats(void)
{
    fstats_t s = finte_core.stats;
    s.nodes_live = 0;
    s.flows_live = 0;
    s.channels_live = 0;
    s.arenas_live = 0;
    for (uint32_t i = 0; i < FINTE_MAX_NODES; i++) {
        if (finte_core.nodes[i].type != FINTE_NODE_FREE) {
            s.nodes_live++;
        }
    }
    for (uint32_t i = 0; i < FINTE_MAX_FLOWS; i++) {
        if (finte_core.flows[i].in_use &&
            finte_core.flows[i].state != FINTE_FLOW_DEAD) {
            s.flows_live++;
        }
    }
    for (uint32_t i = 0; i < FINTE_MAX_CHANNELS; i++) {
        if (finte_core.channels[i].in_use) {
            s.channels_live++;
        }
    }
    for (uint32_t i = 0; i < FINTE_MAX_ARENAS; i++) {
        if (finte_core.arenas[i].in_use) {
            s.arenas_live++;
        }
    }
    return s;
}

static void dump_line(const char *text)
{
    hal_console_write(text, finte_strlen(text));
}

void finte_dump(const char *title)
{
    char buf[256];
    fstats_t s = finte_get_stats();
    dump_line("\n-- ");
    dump_line(title ? title : "finte");
    dump_line(" --\n");
    finte_format(buf, sizeof(buf),
                 "nodes=%u flows=%u channels=%u arenas=%u\n",
                 (unsigned)s.nodes_live, (unsigned)s.flows_live,
                 (unsigned)s.channels_live, (unsigned)s.arenas_live);
    dump_line(buf);
    finte_format(buf, sizeof(buf),
                 "syscalls=%llu msgs=%llu/%llu switches=%llu epochs=%llu\n",
                 (unsigned long long)s.syscalls,
                 (unsigned long long)s.messages_sent,
                 (unsigned long long)s.messages_received,
                 (unsigned long long)s.context_switches,
                 (unsigned long long)s.epochs);
    dump_line(buf);
    finte_format(buf, sizeof(buf), "fuel=%llu console=%llu\n",
                 (unsigned long long)s.fuel_burned,
                 (unsigned long long)s.console_bytes);
    dump_line(buf);
}
