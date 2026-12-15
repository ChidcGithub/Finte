/* Small writable in-memory ramfs used for the /tmp service namespace.
 *
 * The backend implements the same fdfs_ops_t contract as the block-backed
 * filesystems so the path/namespace service layer can open, write, truncate,
 * rename, unlink and stat files without special cases. File payloads are
 * bounded and page-allocated; unmount (or host test cleanup) frees them.
 */
#include "fs_internal.h"

#define RAMFS_MAX_NODES 24u
#define RAMFS_NAME_MAX 32u
#define RAMFS_MAX_FILE_BYTES (64u * 1024u)
#define RAMFS_MAX_TOTAL_BYTES (192u * 1024u)
#define RAMFS_NODE_ROOT 0u
#define RAMFS_NODE_NONE 0xFFu

typedef struct ramfs_node {
    uint8_t used;
    uint8_t is_dir;
    uint8_t parent;
    uint8_t pad;
    uint32_t size;
    uint32_t perm;
    uint32_t uid;
    uint32_t gid;
    uint64_t mtime;
    uint8_t *data;
    char name[RAMFS_NAME_MAX];
} ramfs_node_t;

typedef struct ramfs_ctx {
    uint64_t clock;
    uint32_t data_bytes;
    ramfs_node_t nodes[RAMFS_MAX_NODES];
} ramfs_ctx_t;

static uint32_t next_mtime(ramfs_ctx_t *c)
{
    c->clock++;
    return (uint32_t)c->clock;
}

static int node_child(ramfs_ctx_t *c, uint32_t parent, const char *name)
{
    for (uint32_t i = 1; i < RAMFS_MAX_NODES; i++) {
        if (c->nodes[i].used && c->nodes[i].parent == parent &&
            finte_strcmp(c->nodes[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int resolve_rel(ramfs_ctx_t *c, const char *rel, uint32_t *out)
{
    uint32_t cur = RAMFS_NODE_ROOT;
    const char *p = rel ? rel : "";
    char name[RAMFS_NAME_MAX];
    for (;;) {
        int more = fdfs_split_next(&p, name, sizeof(name));
        if (more < 0) {
            return more;
        }
        if (more == 0) {
            *out = cur;
            return 0;
        }
        if (finte_strcmp(name, ".") == 0) {
            continue;
        }
        if (finte_strcmp(name, "..") == 0) {
            return FINTE_ERR_PERM;
        }
        if (!c->nodes[cur].is_dir) {
            return FINTE_ERR_TYPE;
        }
        int child = node_child(c, cur, name);
        if (child < 0) {
            return FINTE_ERR_NOENT;
        }
        cur = (uint32_t)child;
    }
}

static int split_parent(const char *rel, char *parent, size_t pcap,
                        char *name, size_t ncap)
{
    if (!rel) {
        return FINTE_ERR_INVAL;
    }
    const char *p = rel;
    while (*p == '/') {
        p++;
    }
    if (!*p) {
        return FINTE_ERR_PERM; /* cannot create/unlink the mount root */
    }
    const char *last = NULL;
    size_t last_len = 0;
    while (*p) {
        while (*p == '/') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *start = p;
        while (*p && *p != '/') {
            p++;
        }
        if (p - start >= (long)RAMFS_NAME_MAX) {
            return FINTE_ERR_INVAL;
        }
        last = start;
        last_len = (size_t)(p - start);
    }
    if (!last || last_len == 0 || last_len >= ncap ||
        last_len >= RAMFS_NAME_MAX) {
        return FINTE_ERR_INVAL;
    }
    finte_memcpy(name, last, last_len);
    name[last_len] = 0;
    if (finte_strcmp(name, ".") == 0 || finte_strcmp(name, "..") == 0) {
        return FINTE_ERR_INVAL;
    }
    size_t plen = (size_t)(last - rel);
    while (plen > 0 && rel[plen - 1] == '/') {
        plen--;
    }
    if (plen >= pcap) {
        return FINTE_ERR_RANGE;
    }
    if (plen) {
        finte_memcpy(parent, rel, plen);
    }
    parent[plen] = 0;
    return 0;
}

static void node_free_data(ramfs_ctx_t *c, ramfs_node_t *n)
{
    if (!n || !n->data) {
        return;
    }
    size_t alloc = ((size_t)n->size + 4095u) & ~(size_t)4095u;
    if (alloc == 0) {
        alloc = 4096u;
    }
    hal_pages_free(n->data, alloc);
    n->data = NULL;
    n->size = 0;
    if (c) {
        /* data_bytes is updated by callers that have the old size. */
    }
}

static int node_alloc(ramfs_ctx_t *c, uint32_t parent, const char *name,
                      int is_dir, uint32_t *out)
{
    for (uint32_t i = 1; i < RAMFS_MAX_NODES; i++) {
        ramfs_node_t *n = &c->nodes[i];
        if (n->used) {
            continue;
        }
        finte_memset(n, 0, sizeof(*n));
        n->used = 1;
        n->is_dir = (uint8_t)(is_dir ? 1 : 0);
        n->parent = (uint8_t)parent;
        n->perm = is_dir ? 0755u : 0644u;
        n->mtime = next_mtime(c);
        finte_strlcpy(n->name, name, sizeof(n->name));
        *out = i;
        return 0;
    }
    return FINTE_ERR_LIMIT;
}

static int ramfs_mount(fdfs_t *fs)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)hal_pages_alloc(sizeof(*c));
    if (!c) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(c, 0, sizeof(*c));
    c->nodes[RAMFS_NODE_ROOT].used = 1;
    c->nodes[RAMFS_NODE_ROOT].is_dir = 1;
    c->nodes[RAMFS_NODE_ROOT].parent = RAMFS_NODE_NONE;
    c->nodes[RAMFS_NODE_ROOT].perm = 0755u;
    c->nodes[RAMFS_NODE_ROOT].mtime = next_mtime(c);
    c->nodes[RAMFS_NODE_ROOT].name[0] = 0;
    fs->disk = -1;
    fs->start = 0;
    fs->sectors = 0;
    fs->sector_size = 4096;
    fs->ctx = c;
    return 0;
}

static void ramfs_umount(void *ctx)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    if (!c) {
        return;
    }
    for (uint32_t i = 0; i < RAMFS_MAX_NODES; i++) {
        if (c->nodes[i].used && c->nodes[i].data) {
            node_free_data(c, &c->nodes[i]);
        }
    }
    hal_pages_free(c, sizeof(*c));
}

static int ramfs_stat(void *ctx, const char *rel, fdfs_stat_t *out)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    ramfs_node_t *n = &c->nodes[idx];
    finte_memset(out, 0, sizeof(*out));
    out->size = n->size;
    out->mode = n->is_dir ? FDISK_MODE_DIR : FDISK_MODE_FILE;
    out->perm = n->perm;
    out->uid = n->uid;
    out->gid = n->gid;
    out->mtime = n->mtime;
    return 0;
}

static int ramfs_ls(void *ctx, const char *rel, fdfs_dir_cb cb, void *cbctx)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    if (!c->nodes[idx].is_dir) {
        return FINTE_ERR_TYPE;
    }
    for (uint32_t i = 1; i < RAMFS_MAX_NODES; i++) {
        if (!c->nodes[i].used || c->nodes[i].parent != idx) {
            continue;
        }
        fdfs_stat_t st;
        finte_memset(&st, 0, sizeof(st));
        st.size = c->nodes[i].size;
        st.mode = c->nodes[i].is_dir ? FDISK_MODE_DIR : FDISK_MODE_FILE;
        st.perm = c->nodes[i].perm;
        st.uid = c->nodes[i].uid;
        st.gid = c->nodes[i].gid;
        st.mtime = c->nodes[i].mtime;
        cb(cbctx, c->nodes[i].name, &st);
    }
    return 0;
}

static int64_t ramfs_read(void *ctx, const char *rel, uint64_t off, void *buf,
                          size_t len)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    ramfs_node_t *n = &c->nodes[idx];
    if (n->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (off >= n->size) {
        return 0;
    }
    uint64_t avail = n->size - off;
    if (len > avail) {
        len = (size_t)avail;
    }
    if (len) {
        finte_memcpy(buf, n->data + off, len);
    }
    return (int64_t)len;
}

static int ramfs_info(void *ctx, fdfs_info_t *out)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    finte_memset(out, 0, sizeof(*out));
    finte_strlcpy(out->fstype, "ramfs", sizeof(out->fstype));
    finte_strlcpy(out->label, "ramfs", sizeof(out->label));
    out->block_size = 4096;
    out->total_bytes = RAMFS_MAX_TOTAL_BYTES;
    out->used_bytes = c->data_bytes;
    out->free_bytes = RAMFS_MAX_TOTAL_BYTES - c->data_bytes;
    return 0;
}

static int ramfs_create(void *ctx, const char *rel, int is_dir)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    char parent_path[FDISK_PATH_MAX];
    char name[RAMFS_NAME_MAX];
    int rc = split_parent(rel, parent_path, sizeof(parent_path), name,
                          sizeof(name));
    if (rc != 0) {
        return rc;
    }
    uint32_t parent = 0;
    rc = resolve_rel(c, parent_path, &parent);
    if (rc != 0) {
        return rc;
    }
    if (!c->nodes[parent].is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (node_child(c, parent, name) >= 0) {
        return FINTE_ERR_EXIST;
    }
    uint32_t idx = 0;
    return node_alloc(c, parent, name, is_dir, &idx);
}

static int ramfs_unlink(void *ctx, const char *rel)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    if (idx == RAMFS_NODE_ROOT) {
        return FINTE_ERR_PERM;
    }
    ramfs_node_t *n = &c->nodes[idx];
    if (n->is_dir) {
        for (uint32_t i = 1; i < RAMFS_MAX_NODES; i++) {
            if (c->nodes[i].used && c->nodes[i].parent == idx) {
                return FINTE_ERR_BUSY;
            }
        }
    }
    if (n->data) {
        c->data_bytes -= n->size;
    }
    node_free_data(c, n);
    finte_memset(n, 0, sizeof(*n));
    return 0;
}

static int ramfs_rename(void *ctx, const char *from, const char *to)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t src = 0;
    int rc = resolve_rel(c, from, &src);
    if (rc != 0) {
        return rc;
    }
    if (src == RAMFS_NODE_ROOT) {
        return FINTE_ERR_PERM;
    }
    char parent_path[FDISK_PATH_MAX];
    char name[RAMFS_NAME_MAX];
    rc = split_parent(to, parent_path, sizeof(parent_path), name,
                      sizeof(name));
    if (rc != 0) {
        return rc;
    }
    uint32_t dst_parent = 0;
    rc = resolve_rel(c, parent_path, &dst_parent);
    if (rc != 0) {
        return rc;
    }
    if (!c->nodes[dst_parent].is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (node_child(c, dst_parent, name) >= 0) {
        return FINTE_ERR_EXIST;
    }
    if (c->nodes[src].is_dir) {
        uint32_t p = dst_parent;
        for (;;) {
            if (p == src) {
                return FINTE_ERR_INVAL;
            }
            if (p == RAMFS_NODE_ROOT || !c->nodes[p].used) {
                break;
            }
            p = c->nodes[p].parent;
        }
    }
    c->nodes[src].parent = (uint8_t)dst_parent;
    finte_strlcpy(c->nodes[src].name, name, sizeof(c->nodes[src].name));
    c->nodes[src].mtime = next_mtime(c);
    return 0;
}

static int64_t ramfs_write(void *ctx, const char *rel, uint64_t off,
                           const void *buf, size_t len)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    ramfs_node_t *n = &c->nodes[idx];
    if (n->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (off > RAMFS_MAX_FILE_BYTES || len > RAMFS_MAX_FILE_BYTES - off) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t end = off + len;
    uint32_t new_size = n->size;
    if (end > new_size) {
        new_size = (uint32_t)end;
    }
    if (new_size == n->size && end <= n->size) {
        if (len && buf) {
            finte_memcpy(n->data + off, buf, len);
            n->mtime = next_mtime(c);
        }
        return (int64_t)len;
    }
    uint32_t old_size = n->size;
    if (c->data_bytes - old_size + new_size > RAMFS_MAX_TOTAL_BYTES) {
        return FINTE_ERR_NOMEM;
    }
    size_t alloc = ((size_t)new_size + 4095u) & ~(size_t)4095u;
    if (alloc == 0) {
        alloc = 4096u;
    }
    uint8_t *fresh = (uint8_t *)hal_pages_alloc(alloc);
    if (!fresh) {
        return FINTE_ERR_NOMEM;
    }
    if (n->data && old_size) {
        finte_memcpy(fresh, n->data, old_size);
    }
    if (off > old_size) {
        finte_memset(fresh + old_size, 0, (size_t)(off - old_size));
    }
    if (len && buf) {
        finte_memcpy(fresh + off, buf, len);
    }
    if (n->data) {
        node_free_data(c, n);
    }
    n->data = fresh;
    n->size = new_size;
    c->data_bytes = c->data_bytes - old_size + new_size;
    n->mtime = next_mtime(c);
    return (int64_t)len;
}

static int ramfs_truncate(void *ctx, const char *rel, uint64_t size)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    ramfs_node_t *n = &c->nodes[idx];
    if (n->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (size > RAMFS_MAX_FILE_BYTES) {
        return FINTE_ERR_LIMIT;
    }
    uint32_t old_size = n->size;
    if (c->data_bytes - old_size + (uint32_t)size > RAMFS_MAX_TOTAL_BYTES) {
        return FINTE_ERR_NOMEM;
    }
    if (size == 0) {
        if (n->data) {
            node_free_data(c, n);
        }
        c->data_bytes -= old_size;
        n->size = 0;
        n->mtime = next_mtime(c);
        return 0;
    }
    size_t alloc = ((size_t)size + 4095u) & ~(size_t)4095u;
    uint8_t *fresh = (uint8_t *)hal_pages_alloc(alloc);
    if (!fresh) {
        return FINTE_ERR_NOMEM;
    }
    uint32_t copy = old_size < size ? old_size : (uint32_t)size;
    if (n->data && copy) {
        finte_memcpy(fresh, n->data, copy);
    }
    if (size > copy) {
        finte_memset(fresh + copy, 0, (size_t)size - copy);
    }
    if (n->data) {
        node_free_data(c, n);
    }
    n->data = fresh;
    n->size = (uint32_t)size;
    c->data_bytes = c->data_bytes - old_size + (uint32_t)size;
    n->mtime = next_mtime(c);
    return 0;
}

static int ramfs_chmod(void *ctx, const char *rel, uint32_t perm)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    c->nodes[idx].perm = perm & 07777u;
    c->nodes[idx].mtime = next_mtime(c);
    return 0;
}

static int ramfs_chown(void *ctx, const char *rel, uint32_t uid, uint32_t gid)
{
    ramfs_ctx_t *c = (ramfs_ctx_t *)ctx;
    uint32_t idx = 0;
    int rc = resolve_rel(c, rel, &idx);
    if (rc != 0) {
        return rc;
    }
    c->nodes[idx].uid = uid;
    c->nodes[idx].gid = gid;
    c->nodes[idx].mtime = next_mtime(c);
    return 0;
}

static int ramfs_sync(void *ctx)
{
    (void)ctx;
    return 0;
}

const fdfs_ops_t fdfs_ramfs = {
    "ramfs",
    ramfs_mount,
    ramfs_umount,
    ramfs_stat,
    ramfs_ls,
    ramfs_read,
    ramfs_info,
    ramfs_create,
    ramfs_unlink,
    ramfs_rename,
    ramfs_write,
    ramfs_truncate,
    ramfs_chmod,
    ramfs_chown,
    ramfs_sync,
};
