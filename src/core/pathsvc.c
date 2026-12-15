/* Explicit path/namespace policy adapter and FS service kernel primitives. */
#include "finte/pathsvc.h"
#include "finte/initrd.h"
#include "finte/finte.h"

int finte_path_ns_lookup_flow(fflow_t *f, uint32_t need, const char **root_out)
{
    if (root_out) {
        *root_out = NULL;
    }
    if (!f) {
        return 0;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if (!finte_cap_thread_slot_ok(f, (uint16_t)i)) {
            continue;
        }
        fcap_t *c = &f->caps[i];
        if (!finte_handle_valid(c->handle) ||
            (finte_cap_thread_rights(f, c->rights) & need) != need) {
            continue;
        }
        fnode_t *n = finte_node_get(c->handle);
        if (!n || n->type != FINTE_NODE_NAMESPACE) {
            continue;
        }
        const char *root = NULL;
        if (finte_namespace_lookup(c->handle, &root, NULL, 0).status ==
            FINTE_OK) {
            if (root_out) {
                *root_out = root;
            }
            return 1;
        }
    }
    return 0;
}

int finte_path_normalize(const char *root, const char *path, char *out,
                         size_t cap)
{
    return finte_namespace_resolve_path(root, path, out, cap) == 0 ? 0 : -1;
}

int finte_path_resolve_flow(fflow_t *f, uint32_t need, const char *path,
                            char *full, size_t cap)
{
    const char *root = NULL;
    if (!finte_path_ns_lookup_flow(f, need, &root) || !root) {
        return -1;
    }
    return finte_path_normalize(root, path, full, cap);
}

int finte_path_is_canonical(const char *full)
{
    if (!full || full[0] != '/') {
        return 0;
    }
    if (full[1] == 0) {
        return 1;
    }
    const char *p = full + 1;
    while (*p) {
        if (*p == '/') {
            return 0; /* duplicate slash or trailing slash */
        }
        const char *start = p;
        while (*p && *p != '/') {
            p++;
        }
        size_t len = (size_t)(p - start);
        if ((len == 1 && start[0] == '.') ||
            (len == 2 && start[0] == '.' && start[1] == '.')) {
            return 0;
        }
        if (*p == '/') {
            p++;
            if (!*p) {
                return 0;
            }
        }
    }
    return 1;
}

int finte_path_stat_resolved(const char *full, fdfs_stat_t *out)
{
    if (!full || full[0] != '/' || !out) {
        return -1;
    }
    finte_memset(out, 0, sizeof(*out));
    const char *name = full;
    while (*name == '/') {
        name++;
    }
    int idx = finte_initrd_find(name);
    if (idx >= 0) {
        out->size = finte_initrd_size((uint32_t)idx);
        out->mode = FDISK_MODE_FILE;
        out->perm = 0644;
        return 0;
    }
    return finte_disk_stat(full, out) == 0 ? 0 : -1;
}

int finte_path_stat_flow(fflow_t *f, const char *path, fdfs_stat_t *out)
{
    if (!f || !path || !*path || !out) {
        return -1;
    }
    char full[FDISK_PATH_MAX];
    if (finte_path_resolve_flow(f, FINTE_R_READ, path, full, sizeof(full)) !=
        0) {
        return -1;
    }
    return finte_path_stat_resolved(full, out);
}

int finte_path_ns_root_copy(fflow_t *f, uint16_t ns_cap, char *out,
                            size_t cap)
{
    if (!f || !out || cap == 0) {
        return -1;
    }
    fcap_t c;
    if (finte_cap_check(f, ns_cap, 0, &c) < 0) {
        return -1;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_NAMESPACE) {
        return FINTE_ERR_TYPE;
    }
    const char *root = NULL;
    if (finte_namespace_lookup(c.handle, &root, NULL, 0).status != FINTE_OK ||
        !root) {
        return FINTE_ERR_NOENT;
    }
    size_t len = finte_strlen(root);
    if (len + 1 > cap) {
        return FINTE_ERR_RANGE;
    }
    finte_memcpy(out, root, len + 1);
    return (int)len;
}

static int path_within_root(const char *full, const char *root)
{
    if (!full || !root || root[0] != '/') {
        return 0;
    }
    if (root[1] == 0) {
        return 1;
    }
    size_t rlen = finte_strlen(root);
    if (finte_strncmp(full, root, rlen) != 0) {
        return 0;
    }
    return full[rlen] == 0 || full[rlen] == '/';
}

int finte_path_ns_changes(fflow_t *f, uint16_t ns_cap, uint32_t need)
{
    if (!f) {
        return 0;
    }
    fcap_t c;
    if (finte_cap_check(f, ns_cap, need, &c) < 0) {
        return 0;
    }
    fnode_t *n = finte_node_get(c.handle);
    return n && n->type == FINTE_NODE_NAMESPACE;
}

static int path_service_check_root(fflow_t *f, uint16_t ns_cap,
                                   const char *full, uint32_t need,
                                   const char **root_out)
{
    if (!f || !full || !finte_path_is_canonical(full)) {
        return FINTE_ERR_INVAL;
    }
    fcap_t c;
    int rc = finte_cap_check(f, ns_cap, need, &c);
    if (rc < 0) {
        return rc;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_NAMESPACE) {
        return FINTE_ERR_TYPE;
    }
    const char *root = NULL;
    if (finte_namespace_lookup(c.handle, &root, NULL, 0).status != FINTE_OK ||
        !root || !path_within_root(full, root)) {
        return FINTE_ERR_PERM;
    }
    if (root_out) {
        *root_out = root;
    }
    return 0;
}

static int path_service_check(fflow_t *f, uint16_t ns_cap, const char *full,
                              uint32_t need)
{
    return path_service_check_root(f, ns_cap, full, need, NULL);
}

int finte_path_service_open(fflow_t *f, uint16_t ns_cap, const char *full,
                            uint32_t flags, int *out_slot)
{
    if (!out_slot) {
        return FINTE_ERR_INVAL;
    }
    uint32_t access = flags & (FINTE_OPEN_READ | FINTE_OPEN_WRITE);
    if (access == 0) {
        return FINTE_ERR_INVAL;
    }
    uint32_t need = 0;
    if (access & FINTE_OPEN_READ) {
        need |= FINTE_R_READ;
    }
    if (access & FINTE_OPEN_WRITE ||
        (flags & (FINTE_OPEN_CREATE | FINTE_OPEN_TRUNC))) {
        need |= FINTE_R_READ | FINTE_R_WRITE;
    }
    int rc = path_service_check(f, ns_cap, full, need);
    if (rc < 0) {
        return rc;
    }
    uint32_t oflags = 0;
    if (access & FINTE_OPEN_READ) {
        oflags |= FINTE_OPEN_READ;
    }
    if (access & FINTE_OPEN_WRITE) {
        oflags |= FINTE_OPEN_WRITE;
    }
    if (flags & FINTE_OPEN_CREATE) {
        oflags |= FINTE_OPEN_CREATE;
    }
    if (flags & FINTE_OPEN_TRUNC) {
        oflags |= FINTE_OPEN_TRUNC;
    }

    const char *name = full;
    while (*name == '/') {
        name++;
    }
    fhandle_t h = FINTE_HANDLE_NONE;
    if (finte_initrd_find(name) >= 0) {
        if (flags & (FINTE_OPEN_WRITE | FINTE_OPEN_CREATE | FINTE_OPEN_TRUNC)) {
            return FINTE_ERR_PERM;
        }
        rc = finte_file_open_ramfs(full, oflags, &h);
    } else {
        rc = finte_disk_file_open(full, oflags, &h);
    }
    if (rc != 0) {
        return rc;
    }
    uint32_t rights = FINTE_R_GRANT;
    if (oflags & FINTE_OPEN_READ) {
        rights |= FINTE_R_READ;
    }
    if (oflags & FINTE_OPEN_WRITE) {
        rights |= FINTE_R_WRITE;
    }
    int slot = finte_cap_install(f, h, rights);
    if (slot < 0) {
        (void)finte_file_handle_close(h);
        return slot;
    }
    /* Drop the creator reference; the Flow capability now owns the object. */
    (void)finte_file_handle_close(h);
    *out_slot = slot;
    return 0;
}

int finte_path_service_stat(fflow_t *f, uint16_t ns_cap, const char *full,
                            fdfs_stat_t *out)
{
    int rc = path_service_check(f, ns_cap, full, FINTE_R_READ);
    if (rc < 0) {
        return rc;
    }
    return finte_path_stat_resolved(full, out) == 0 ? 0 : FINTE_ERR_NOENT;
}

int finte_path_service_rename(fflow_t *f, uint16_t ns_cap,
                              const char *from_full, const char *to_full)
{
    const char *root = NULL;
    uint32_t need = FINTE_R_READ | FINTE_R_WRITE;
    int rc = path_service_check_root(f, ns_cap, from_full, need, &root);
    if (rc < 0) {
        return rc;
    }
    if (finte_strcmp(from_full, root) == 0) {
        return FINTE_ERR_PERM;
    }
    const char *to_root = NULL;
    rc = path_service_check_root(f, ns_cap, to_full, need, &to_root);
    if (rc < 0) {
        return rc;
    }
    if (finte_strcmp(to_full, to_root) == 0) {
        return FINTE_ERR_PERM;
    }
    return finte_disk_rename(from_full, to_full);
}

int finte_path_service_unlink(fflow_t *f, uint16_t ns_cap, const char *full)
{
    const char *root = NULL;
    int rc = path_service_check_root(f, ns_cap, full,
                                     FINTE_R_READ | FINTE_R_WRITE, &root);
    if (rc < 0) {
        return rc;
    }
    if (finte_strcmp(full, root) == 0) {
        return FINTE_ERR_PERM;
    }
    return finte_disk_unlink(full);
}
