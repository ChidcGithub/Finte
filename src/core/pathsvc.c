/* Explicit path/namespace policy adapter and FS service kernel primitives. */
#include "finte/pathsvc.h"
#include "finte/initrd.h"
#include "finte/account.h"
#include "finte/finte.h"

int finte_path_ns_lookup_flow(fflow_t *f, uint32_t need, const char **root_out)
{
    if (root_out) {
        *root_out = NULL;
    }
    if (!f) {
        return 0;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t) {
        return 0;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        fcap_t *c = &t->caps[i];
        if (!finte_handle_valid(c->handle) ||
            ((c->rights & t->cap_rights) & need) != need) {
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

int finte_path_resolve_cap(fflow_t *f, uint16_t ns_cap, uint32_t need,
                           const char *path, char *full, size_t cap)
{
    if (!f || !path || !full || cap == 0) {
        return -1;
    }
    fcap_t c;
    if (finte_cap_check(f, ns_cap, need, &c) < 0) {
        return -1;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_NAMESPACE) {
        return -1;
    }
    return finte_namespace_resolve_cap(c.handle, path, need, full, cap);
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
    if (!f || !path || !*path || !out || !finte_path_fs_bound(f)) {
        return -1;
    }
    return finte_path_fs_stat(f, path, out);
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
    if (!finte_namespace_contains_real(c.handle, full, need)) {
        return FINTE_ERR_PERM;
    }
    if (root_out) {
        const char *root = NULL;
        if (finte_namespace_lookup(c.handle, &root, NULL, 0).status ==
                FINTE_OK &&
            root) {
            *root_out = root;
        } else {
            *root_out = NULL;
        }
    }
    return 0;
}

static int path_service_check(fflow_t *f, uint16_t ns_cap, const char *full,
                              uint32_t need)
{
    return path_service_check_root(f, ns_cap, full, need, NULL);
}

static int path_service_open_impl(fflow_t *f, uint16_t ns_cap,
                                  const char *full, uint32_t flags,
                                  int check_credentials, uint32_t uid,
                                  uint32_t gid, int *out_slot)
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
        fdfs_stat_t before;
        int existed = finte_path_stat_resolved(full, &before) == 0;
        if (check_credentials) {
            uint32_t amode = (oflags & FINTE_OPEN_WRITE) ? 2u : 4u;
            int prc =
                existed
                    ? finte_account_check_path_as(uid, gid, full, amode)
                    : ((flags & FINTE_OPEN_CREATE)
                           ? finte_account_check_create_as(uid, gid, full, 0)
                           : FINTE_ERR_NOENT);
            if (prc != 0) {
                return prc;
            }
        }
        rc = finte_disk_file_open(full, oflags, &h);
        if (rc == 0 && check_credentials && (flags & FINTE_OPEN_CREATE) &&
            !existed) {
            (void)finte_disk_chown(full, uid, gid);
            (void)finte_disk_chmod(full, 0644);
        }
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

int finte_path_service_open(fflow_t *f, uint16_t ns_cap, const char *full,
                            uint32_t flags, int *out_slot)
{
    return path_service_open_impl(f, ns_cap, full, flags, 0, 0, 0,
                                  out_slot);
}

int finte_path_service_open_as(fflow_t *f, uint16_t ns_cap, const char *full,
                               uint32_t flags, uint32_t uid, uint32_t gid,
                               int *out_slot)
{
    return path_service_open_impl(f, ns_cap, full, flags, 1, uid, gid,
                                  out_slot);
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

static int path_cap_handle(fflow_t *f, uint16_t ns_cap, uint32_t need,
                           fcap_t *out)
{
    if (!f || !out || finte_cap_check(f, ns_cap, need, out) < 0) {
        return -1;
    }
    fnode_t *n = finte_node_get(out->handle);
    return n && n->type == FINTE_NODE_NAMESPACE ? 0 : -1;
}

int finte_path_service_rename(fflow_t *f, uint16_t ns_cap,
                              const char *from_full, const char *to_full)
{
    uint32_t need = FINTE_R_READ | FINTE_R_WRITE;
    int rc = path_service_check(f, ns_cap, from_full, need);
    if (rc < 0) {
        return rc;
    }
    rc = path_service_check(f, ns_cap, to_full, need);
    if (rc < 0) {
        return rc;
    }
    fcap_t c;
    if (path_cap_handle(f, ns_cap, need, &c) != 0 ||
        finte_namespace_is_mount_root(c.handle, from_full) ||
        finte_namespace_is_mount_root(c.handle, to_full)) {
        return FINTE_ERR_PERM;
    }
    return finte_disk_rename(from_full, to_full);
}

int finte_path_service_unlink(fflow_t *f, uint16_t ns_cap, const char *full)
{
    uint32_t need = FINTE_R_READ | FINTE_R_WRITE;
    int rc = path_service_check(f, ns_cap, full, need);
    if (rc < 0) {
        return rc;
    }
    fcap_t c;
    if (path_cap_handle(f, ns_cap, need, &c) != 0 ||
        finte_namespace_is_mount_root(c.handle, full)) {
        return FINTE_ERR_PERM;
    }
    return finte_disk_unlink(full);
}

/* ---- Kernel bridge to an explicitly bound user-space FS service ---- */

static uint32_t g_fs_bridge_tag = 0x40000000u;

static uint32_t fs_bridge_next_tag(void)
{
    uint32_t tag = __atomic_add_fetch(&g_fs_bridge_tag, 1u, __ATOMIC_RELAXED);
    if (tag == 0) {
        tag = __atomic_add_fetch(&g_fs_bridge_tag, 1u, __ATOMIC_RELAXED);
    }
    return tag;
}

int finte_path_fs_bound(const fflow_t *f)
{
    const fthread_t *t = finte_cap_target_thread_const(f);
    return t && t->fs_bound;
}

static int fs_bridge_send(fflow_t *f, uint8_t op, uint8_t flags, uint32_t uid,
                          uint32_t gid, const char *path, uint32_t tag)
{
    size_t plen = finte_strlen(path);
    if (plen == 0 || plen >= FDISK_PATH_MAX) {
        return -1;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t || t->fs_req_cap < 0 || t->fs_req_cap >= FINTE_MAX_CAPS) {
        return -1;
    }
    uint16_t req_cap = (uint16_t)t->fs_req_cap;
    fmsg_t msg;
    finte_memset(&msg, 0, sizeof(msg));
    msg.tag = tag;
    msg.len = FINTE_MSG_DATA;
    msg.data[0] = 0x01u;
    msg.data[1] = op;
    msg.data[2] = flags;
    msg.data[3] = (uint8_t)plen;
    msg.data[4] = (uint8_t)uid;
    msg.data[5] = (uint8_t)(uid >> 8);
    msg.data[6] = (uint8_t)(uid >> 16);
    msg.data[7] = (uint8_t)(uid >> 24);
    msg.data[8] = (uint8_t)gid;
    msg.data[9] = (uint8_t)(gid >> 8);
    msg.data[10] = (uint8_t)(gid >> 16);
    msg.data[11] = (uint8_t)(gid >> 24);
    size_t sent = plen < 20u ? plen : 20u;
    finte_memcpy(msg.data + 12, path, sent);
    fret_t r = finte_chan_send(f, req_cap, &msg, 0);
    if (finte_failed(r)) {
        return -1;
    }
    while (sent < plen) {
        size_t chunk = plen - sent;
        if (chunk > FINTE_MSG_DATA) {
            chunk = FINTE_MSG_DATA;
        }
        finte_memset(&msg, 0, sizeof(msg));
        msg.tag = tag;
        msg.len = (uint16_t)chunk;
        finte_memcpy(msg.data, path + sent, chunk);
        r = finte_chan_send(f, req_cap, &msg, 0);
        if (finte_failed(r)) {
            return -1;
        }
        sent += chunk;
    }
    return 0;
}

/* Each bridge request carries a private reply endpoint capability so
 * concurrent bound flows never contend on one shared reply channel. */
static int fs_bridge_rpc(fflow_t *f, uint8_t op, uint8_t flags, uint32_t uid,
                         uint32_t gid, const char *path, fmsg_t *out)
{
    if (!f || !out || !path || !*path) {
        return -1;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t || !t->fs_bound || t->fs_req_cap < 0 ||
        t->fs_req_cap >= FINTE_MAX_CAPS || t->fs_rep_cap < 0 ||
        t->fs_rep_cap >= FINTE_MAX_CAPS) {
        return -1;
    }
    if (finte_cap_check(f, (uint16_t)t->fs_req_cap, FINTE_R_SEND, NULL) < 0 ||
        finte_cap_check(f, (uint16_t)t->fs_rep_cap, FINTE_R_RECV, NULL) < 0) {
        return -1;
    }
    uint16_t req_cap = (uint16_t)t->fs_req_cap;
    uint32_t tag = fs_bridge_next_tag();
    fhandle_t recv_ep = FINTE_HANDLE_NONE;
    fhandle_t send_ep = FINTE_HANDLE_NONE;
    if (finte_endpoint_create_pair("fs-bridge-reply", 1, &recv_ep,
                                   &send_ep) != 0) {
        return -1;
    }
    int recv_slot = finte_cap_install(f, recv_ep, FINTE_R_RECV);
    if (recv_slot < 0) {
        finte_node_unref(recv_ep);
        finte_node_unref(send_ep);
        return -1;
    }
    int send_slot =
        finte_cap_install(f, send_ep, FINTE_R_SEND | FINTE_R_GRANT);
    if (send_slot < 0) {
        (void)finte_cap_drop_index(f, (uint16_t)recv_slot);
        finte_node_unref(send_ep);
        return -1;
    }
    fmsg_t grant;
    finte_memset(&grant, 0, sizeof(grant));
    grant.tag = tag;
    grant.cap_count = 1;
    grant.caps[0] = (uint16_t)send_slot;
    fret_t gr = finte_chan_send(f, req_cap, &grant, 0);
    (void)finte_cap_drop_index(f, (uint16_t)send_slot);
    if (finte_failed(gr) || fs_bridge_send(f, op, flags, uid, gid, path, tag) != 0) {
        (void)finte_cap_drop_index(f, (uint16_t)recv_slot);
        return -1;
    }
    for (int tries = 0; tries < 8; tries++) {
        finte_memset(out, 0, sizeof(*out));
        fret_t r = finte_chan_recv(f, (uint16_t)recv_slot, out, 0);
        if (finte_failed(r)) {
            (void)finte_cap_drop_index(f, (uint16_t)recv_slot);
            return -1;
        }
        if (out->tag == tag) {
            (void)finte_cap_drop_index(f, (uint16_t)recv_slot);
            return 0;
        }
        for (uint8_t i = 0; i < out->cap_count; i++) {
            (void)finte_cap_drop_index(f, out->caps[i]);
        }
    }
    (void)finte_cap_drop_index(f, (uint16_t)recv_slot);
    return -1;
}

int finte_path_fs_open(fflow_t *f, const char *path, uint32_t flags,
                       uint32_t uid, uint32_t gid, int *out_slot)
{
    if (!out_slot) {
        return -1;
    }
    fmsg_t out;
    if (fs_bridge_rpc(f, 1, (uint8_t)flags, uid, gid, path, &out) != 0) {
        return -1;
    }
    if (out.cap_count < 1 || out.len != 0) {
        for (uint8_t i = 0; i < out.cap_count; i++) {
            (void)finte_cap_drop_index(f, out.caps[i]);
        }
        return -1;
    }
    int slot = out.caps[0];
    for (uint8_t i = 1; i < out.cap_count; i++) {
        (void)finte_cap_drop_index(f, out.caps[i]);
    }
    fcap_t c;
    if (finte_cap_check(f, (uint16_t)slot, 0, &c) < 0) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
        return -1;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_FILE) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
        return -1;
    }
    *out_slot = slot;
    return 0;
}

int finte_path_fs_stat(fflow_t *f, const char *path, fdfs_stat_t *out)
{
    _Static_assert(sizeof(fdfs_stat_t) == 32u, "fs stat layout");
    if (!out) {
        return -1;
    }
    fmsg_t msg;
    if (fs_bridge_rpc(f, 2, 0, 0, 0, path, &msg) != 0) {
        return -1;
    }
    if (msg.len != sizeof(fdfs_stat_t) || msg.cap_count != 0) {
        return -1;
    }
    finte_memcpy(out, msg.data, sizeof(*out));
    return 0;
}

int finte_path_fs_read_image(fflow_t *f, const char *path,
                             const uint8_t **image, uint32_t *size,
                             void **owned, size_t *owned_bytes)
{
    if (!image || !size || !owned || !owned_bytes) {
        return -1;
    }
    *image = NULL;
    *size = 0;
    *owned = NULL;
    *owned_bytes = 0;
    int slot = -1;
    if (finte_path_fs_open(f, path, FINTE_OPEN_READ, 0, 0, &slot) != 0) {
        return -1;
    }
    fcap_t c;
    if (finte_cap_check(f, (uint16_t)slot, FINTE_R_READ, &c) < 0) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
        return -1;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_FILE) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
        return -1;
    }
    int64_t sz = finte_file_handle_size(c.handle);
    if (sz <= 0 || sz > (16 * 1024 * 1024)) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
        return -1;
    }
    size_t bytes = ((size_t)sz + 4095u) & ~(size_t)4095u;
    uint8_t *buf = (uint8_t *)hal_pages_alloc(bytes);
    if (!buf) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
        return -1;
    }
    int64_t got = 0;
    while (got < sz) {
        int64_t r = finte_file_handle_read_at(c.handle, (uint64_t)got,
                                              buf + got, (size_t)(sz - got));
        if (r <= 0) {
            break;
        }
        got += r;
    }
    (void)finte_cap_drop_index(f, (uint16_t)slot);
    if (got != sz) {
        hal_pages_free(buf, bytes);
        return -1;
    }
    *image = buf;
    *size = (uint32_t)sz;
    *owned = buf;
    *owned_bytes = bytes;
    return 0;
}
