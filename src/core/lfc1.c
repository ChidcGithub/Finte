/* lfc1: compact, read-optimized filesystem.
 *
 * v1 is read-only. v2 adds copy-on-write updates and a metadata journal:
 * the mounted tree lives in RAM, sync writes a complete new tree, commits a
 * journal record containing the new superblock, then updates the superblock.
 *
 * v3 adds a data redo record and online compaction. Every new extent is
 * written to the redo record, flushed, checkpointed, and flushed again
 * before the superblock commit. Mount replays the record when the most
 * recent extent was committed but not checkpointed. When the append area is
 * full, sync compacts the complete tree into the dead space below it, so a
 * volume can be rewritten indefinitely instead of growing until it is full.
 */
#include "fs_internal.h"

#define LFC1_MAGIC 0x3143464Cu
#define LFC1_VERSION 5
#define LFC1_DIR_MAGIC 0x3144524Cu
#define LFC1_DIR_MAX (256u * 1024u)
#define LFC1_NAME_MAX 255u
#define LFC1_MAX_NODES 8192u
#define LFC1_MAX_DEPTH 24u
#define LFC1_MAX_DATA (256u * 1024u * 1024u)
#define LFC1_ENTRY_DIR 1u
#define LFC1_JOURNAL_MAGIC 0x4A43464Cu
#define LFC1_JOURNAL_COMMIT 0x54494D43u
#define LFC1_JOURNAL_SLOTS 2u
#define LFC1_JOURNAL_SLOT_SECTORS 2u
#define LFC1_JOURNAL_META_SECTORS 4u
#define LFC1_JOURNAL_HDR_OFF 4u
#define LFC1_JOURNAL_DATA_OFF 5u
#define LFC1_JOURNAL_DATA_MAGIC 0x314A444Cu
#define LFC1_JOURNAL_FLAG_DATA 1u

typedef struct __attribute__((packed)) lfc1_sb {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t block_size;
    uint32_t total_sectors;
    uint32_t root_start;
    uint32_t root_size;
    uint32_t data_start;
    char label[32];
    uint8_t uuid[16];
    uint64_t created_ns;
    uint32_t next_free;
    uint32_t generation;
    uint32_t free_sectors;
    uint32_t journal_start;
    uint32_t journal_sectors;
    uint32_t journal_sequence;
    uint32_t journal_flags;
    uint32_t max_data;
    uint8_t reserved[392];
    uint32_t checksum;
} lfc1_sb_t;

_Static_assert(sizeof(lfc1_sb_t) == 512, "lfc1 superblock must be 512 bytes");

typedef struct __attribute__((packed)) lfc1_journal {
    uint32_t magic;
    uint32_t sequence;
    uint32_t sb_size;
    uint32_t sb_crc;
    uint8_t sb[512];
    uint32_t commit;
    uint32_t crc;
} lfc1_journal_t;

_Static_assert(sizeof(lfc1_journal_t) <= 1024, "lfc1 journal record too large");

typedef struct __attribute__((packed)) lfc1_dhdr {
    uint32_t magic;
    uint32_t count;
    uint32_t names_off;
    uint32_t flags;
} lfc1_dhdr_t;

typedef struct __attribute__((packed)) lfc1_de {
    uint32_t name_off;
    uint32_t start;
    uint32_t size;
    uint8_t flags;
    uint8_t name_len;
    uint16_t reserved;
    uint16_t mode;       /* POSIX permission bits, v5+ */
    uint16_t reserved2;
    uint32_t uid;
    uint32_t gid;
    uint32_t mtime;
} lfc1_de_t;

/* v1-v4 directory entry, kept for read compatibility. */
typedef struct __attribute__((packed)) lfc1_de_v4 {
    uint32_t name_off;
    uint32_t start;
    uint32_t size;
    uint8_t flags;
    uint8_t name_len;
    uint16_t reserved;
} lfc1_de_v4_t;

typedef struct lfc1_node {
    uint8_t used;
    uint8_t is_dir;
    uint8_t dirty;
    uint8_t write;
    uint32_t size;
    uint32_t start;
    uint32_t blob_size;
    uint16_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t mtime;
    char name[LFC1_NAME_MAX + 1];
    uint8_t *data;
    struct lfc1_node *parent;
    struct lfc1_node *child;
    struct lfc1_node *next;
} lfc1_node_t;

typedef struct lfc1_gap {
    uint32_t start;
    uint32_t end;
} lfc1_gap_t;

static uint32_t lfc1_now(void)
{
    /* No RTC is exposed yet; use a stable Unix-shaped epoch plus uptime. */
    return 1700000000u + (uint32_t)(hal_now_ns() / 1000000000ull);
}

#define LFC1_MAX_GAPS (LFC1_MAX_NODES + 1)

typedef struct lfc1_ctx {
    fdfs_t *fs;
    lfc1_sb_t sb;
    int writable;
    int data_journal;
    int dirty;
    uint32_t max_data;
    uint32_t node_count;
    uint32_t data_bytes;
    uint32_t free_sectors;
    uint32_t gap_count;
    uint32_t save_start[LFC1_MAX_NODES];
    uint32_t ext_start[LFC1_MAX_NODES];
    uint32_t ext_end[LFC1_MAX_NODES];
    lfc1_gap_t gaps[LFC1_MAX_GAPS];
    lfc1_gap_t work[LFC1_MAX_GAPS];
    lfc1_gap_t next_gaps[LFC1_MAX_GAPS];
    lfc1_node_t nodes[LFC1_MAX_NODES];
    lfc1_node_t *sort_buf[LFC1_MAX_NODES];
    uint8_t dirbuf[LFC1_DIR_MAX];
} lfc1_ctx_t;

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t align4k(uint32_t sec)
{
    if (sec > 0xFFFFFFF0u) {
        return 0xFFFFFFFFu;
    }
    return (sec + 7u) & ~7u;
}

static uint32_t data_limit(const lfc1_ctx_t *c)
{
    return c->sb.journal_start ? c->sb.journal_start : c->sb.total_sectors;
}

static uint32_t journal_payload_capacity_sb(const lfc1_sb_t *s)
{
    if (s->journal_sectors <= LFC1_JOURNAL_DATA_OFF) {
        return 0;
    }
    return s->journal_sectors - LFC1_JOURNAL_DATA_OFF;
}

static uint32_t journal_payload_capacity(const lfc1_ctx_t *c)
{
    return journal_payload_capacity_sb(&c->sb);
}

static int name_eq(const char *a, const char *b)
{
    return finte_strcmp(a, b) == 0;
}

static lfc1_node_t *node_child(lfc1_node_t *dir, const char *name)
{
    for (lfc1_node_t *n = dir->child; n; n = n->next) {
        if (name_eq(n->name, name)) {
            return n;
        }
    }
    return NULL;
}

static void node_attach(lfc1_node_t *parent, lfc1_node_t *node)
{
    node->parent = parent;
    node->next = NULL;
    if (!parent->child) {
        parent->child = node;
        return;
    }
    lfc1_node_t *p = parent->child;
    while (p->next) {
        p = p->next;
    }
    p->next = node;
}

static void node_detach(lfc1_node_t *node)
{
    lfc1_node_t *p = node->parent;
    if (!p) {
        return;
    }
    if (p->child == node) {
        p->child = node->next;
    } else {
        lfc1_node_t *q = p->child;
        while (q && q->next != node) {
            q = q->next;
        }
        if (q) {
            q->next = node->next;
        }
    }
    node->next = NULL;
    node->parent = NULL;
}

static void node_free_data(lfc1_ctx_t *c, lfc1_node_t *n)
{
    if (n->data) {
        uint32_t bytes = (n->size + 4095u) & ~4095u;
        hal_pages_free(n->data, bytes ? bytes : 4096u);
        if (c->data_bytes >= n->size) {
            c->data_bytes -= n->size;
        } else {
            c->data_bytes = 0;
        }
        n->data = NULL;
    }
    n->size = 0;
}

static void node_free_tree(lfc1_ctx_t *c, lfc1_node_t *n)
{
    lfc1_node_t *ch = n->child;
    while (ch) {
        lfc1_node_t *next = ch->next;
        node_free_tree(c, ch);
        ch = next;
    }
    node_free_data(c, n);
    n->child = NULL;
    n->used = 0;
    if (c->node_count) {
        c->node_count--;
    }
}

static lfc1_node_t *node_alloc(lfc1_ctx_t *c, const char *name, int is_dir)
{
    if (c->node_count >= LFC1_MAX_NODES) {
        return NULL;
    }
    size_t len = finte_strlen(name);
    if (len == 0 || len > LFC1_NAME_MAX) {
        return NULL;
    }
    for (uint32_t i = 0; i < LFC1_MAX_NODES; i++) {
        lfc1_node_t *n = &c->nodes[i];
        if (n->used) {
            continue;
        }
        finte_memset(n, 0, sizeof(*n));
        n->used = 1;
        n->is_dir = (uint8_t)is_dir;
        n->mode = is_dir ? 0755u : 0644u;
        n->mtime = lfc1_now();
        finte_memcpy(n->name, name, len + 1);
        c->node_count++;
        return n;
    }
    return NULL;
}

static int load_dir(lfc1_ctx_t *c, lfc1_node_t *dir, uint32_t start,
                    uint32_t size, uint32_t depth)
{
    if (!dir->is_dir || depth > LFC1_MAX_DEPTH ||
        size < sizeof(lfc1_dhdr_t) || size > LFC1_DIR_MAX) {
        return FINTE_ERR_IO;
    }
    dir->size = size;
    dir->start = start;
    if ((uint64_t)start * 512u + size >
        (uint64_t)c->sb.total_sectors * 512u) {
        return FINTE_ERR_IO;
    }
    uint8_t *buf = (uint8_t *)hal_pages_alloc((size + 4095u) & ~4095u);
    if (!buf) {
        return FINTE_ERR_NOMEM;
    }
    if (fdfs_read_bytes(c->fs, (uint64_t)start * 512u, buf, size) != 0) {
        hal_pages_free(buf, (size + 4095u) & ~4095u);
        return FINTE_ERR_IO;
    }
    const lfc1_dhdr_t *h = (const lfc1_dhdr_t *)buf;
    uint32_t esize = c->sb.version >= 5 ? (uint32_t)sizeof(lfc1_de_t)
                                       : (uint32_t)sizeof(lfc1_de_v4_t);
    if (h->magic != LFC1_DIR_MAGIC || esize == 0 ||
        h->count > LFC1_DIR_MAX / esize) {
        hal_pages_free(buf, (size + 4095u) & ~4095u);
        return FINTE_ERR_IO;
    }
    uint64_t entries_end = sizeof(lfc1_dhdr_t) +
                           (uint64_t)h->count * esize;
    if (entries_end > size || h->names_off < entries_end ||
        h->names_off > size) {
        hal_pages_free(buf, (size + 4095u) & ~4095u);
        return FINTE_ERR_IO;
    }
    for (uint32_t i = 0; i < h->count; i++) {
        const uint8_t *ep = buf + sizeof(*h) + (uint64_t)i * esize;
        uint32_t name_off;
        uint32_t fstart;
        uint32_t fsize;
        uint8_t flags;
        uint8_t name_len;
        uint16_t mode = 0;
        uint32_t uid = 0;
        uint32_t gid = 0;
        uint32_t mtime = 0;
        if (c->sb.version >= 5) {
            const lfc1_de_t *e = (const lfc1_de_t *)ep;
            name_off = e->name_off;
            fstart = e->start;
            fsize = e->size;
            flags = e->flags;
            name_len = e->name_len;
            mode = e->mode;
            uid = e->uid;
            gid = e->gid;
            mtime = e->mtime;
        } else {
            const lfc1_de_v4_t *e = (const lfc1_de_v4_t *)ep;
            name_off = e->name_off;
            fstart = e->start;
            fsize = e->size;
            flags = e->flags;
            name_len = e->name_len;
        }
        if (name_len == 0 ||
            (uint64_t)h->names_off + name_off + name_len > size) {
            hal_pages_free(buf, (size + 4095u) & ~4095u);
            return FINTE_ERR_IO;
        }
        char name[LFC1_NAME_MAX + 1];
        finte_memcpy(name, buf + h->names_off + name_off, name_len);
        name[name_len] = 0;
        if (node_child(dir, name)) {
            hal_pages_free(buf, (size + 4095u) & ~4095u);
            return FINTE_ERR_IO;
        }
        lfc1_node_t *n = node_alloc(c, name, (flags & LFC1_ENTRY_DIR) != 0);
        if (!n) {
            hal_pages_free(buf, (size + 4095u) & ~4095u);
            return FINTE_ERR_NOMEM;
        }
        node_attach(dir, n);
        n->size = fsize;
        n->start = fstart;
        n->mode = mode;
        n->uid = uid;
        n->gid = gid;
        n->mtime = mtime;
        if ((uint64_t)fstart * 512u + fsize >
            (uint64_t)c->sb.total_sectors * 512u) {
            hal_pages_free(buf, (size + 4095u) & ~4095u);
            return FINTE_ERR_IO;
        }
        if (n->is_dir) {
            int rc = load_dir(c, n, fstart, fsize, depth + 1);
            if (rc != 0) {
                hal_pages_free(buf, (size + 4095u) & ~4095u);
                return rc;
            }
        } else if (fsize) {
            if (fsize > c->max_data ||
                c->data_bytes + fsize > LFC1_MAX_DATA) {
                hal_pages_free(buf, (size + 4095u) & ~4095u);
                return FINTE_ERR_NOMEM;
            }
            uint32_t alloc = (fsize + 4095u) & ~4095u;
            n->data = (uint8_t *)hal_pages_alloc(alloc);
            if (!n->data) {
                hal_pages_free(buf, (size + 4095u) & ~4095u);
                return FINTE_ERR_NOMEM;
            }
            if (fdfs_read_bytes(c->fs, (uint64_t)fstart * 512u,
                                n->data, fsize) != 0) {
                hal_pages_free(buf, (size + 4095u) & ~4095u);
                return FINTE_ERR_IO;
            }
            c->data_bytes += fsize;
        }
    }
    hal_pages_free(buf, (size + 4095u) & ~4095u);
    return 0;
}

static int path_split(const char *rel, char *parent, size_t pcap,
                      char *name, size_t ncap)
{
    if (!rel || !*rel) {
        return FINTE_ERR_INVAL;
    }
    size_t len = finte_strlen(rel);
    if (rel[len - 1] == '/') {
        return FINTE_ERR_INVAL;
    }
    const char *slash = NULL;
    for (const char *p = rel; *p; p++) {
        if (*p == '/') {
            slash = p;
        }
    }
    const char *leaf = slash ? slash + 1 : rel;
    size_t nl = finte_strlen(leaf);
    if (nl == 0 || nl > LFC1_NAME_MAX || nl + 1 > ncap) {
        return FINTE_ERR_INVAL;
    }
    if (slash) {
        size_t pl = (size_t)(slash - rel);
        if (pl + 1 > pcap) {
            return FINTE_ERR_INVAL;
        }
        finte_memcpy(parent, rel, pl);
        parent[pl] = 0;
    } else {
        parent[0] = 0;
    }
    finte_memcpy(name, leaf, nl + 1);
    return 0;
}

static int resolve(lfc1_ctx_t *c, const char *rel, lfc1_node_t **out)
{
    lfc1_node_t *cur = &c->nodes[0];
    const char *p = rel;
    char name[LFC1_NAME_MAX + 1];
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
            if (cur->parent) {
                cur = cur->parent;
            }
            continue;
        }
        if (!cur->is_dir) {
            return FINTE_ERR_TYPE;
        }
        lfc1_node_t *n = node_child(cur, name);
        if (!n) {
            return FINTE_ERR_NOENT;
        }
        cur = n;
    }
}

static int resolve_parent(lfc1_ctx_t *c, const char *rel,
                          lfc1_node_t **parent, char *name, size_t ncap)
{
    char pbuf[FDISK_PATH_MAX];
    int rc = path_split(rel, pbuf, sizeof(pbuf), name, ncap);
    if (rc != 0) {
        return rc;
    }
    return resolve(c, pbuf, parent);
}

static uint32_t blob_size(const lfc1_node_t *dir)
{
    uint32_t count = 0;
    uint32_t names = 0;
    for (const lfc1_node_t *n = dir->child; n; n = n->next) {
        count++;
        names += (uint32_t)finte_strlen(n->name);
    }
    return 16u + count * (uint32_t)sizeof(lfc1_de_t) + names;
}

static void compute_blob_sizes(lfc1_node_t *n)
{
    if (!n->is_dir) {
        return;
    }
    n->blob_size = blob_size(n);
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        compute_blob_sizes(ch);
    }
}

static uint32_t node_sectors(const lfc1_node_t *n)
{
    uint32_t bytes = n->is_dir ? n->blob_size : n->size;
    return (bytes + 511u) / 512u;
}

static uint32_t node_end(const lfc1_node_t *n)
{
    return align4k(n->start + node_sectors(n));
}

static void sort_children(lfc1_node_t *dir, lfc1_node_t **kids, uint32_t count)
{
    uint32_t i = 0;
    for (lfc1_node_t *n = dir->child; n; n = n->next) {
        kids[i++] = n;
    }
    for (uint32_t a = 1; a < count; a++) {
        lfc1_node_t *key = kids[a];
        uint32_t b = a;
        while (b > 0 && finte_strcmp(kids[b - 1]->name, key->name) > 0) {
            kids[b] = kids[b - 1];
            b--;
        }
        kids[b] = key;
    }
}

static int build_blob(lfc1_ctx_t *c, lfc1_node_t *dir, uint8_t *buf,
                      uint32_t *out_len)
{
    uint32_t count = 0;
    for (lfc1_node_t *n = dir->child; n; n = n->next) {
        count++;
    }
    if (count > LFC1_MAX_NODES - 1) {
        return FINTE_ERR_LIMIT;
    }
    sort_children(dir, c->sort_buf, count);
    uint32_t names_off = 16u + count * (uint32_t)sizeof(lfc1_de_t);
    uint32_t names = 0;
    for (uint32_t i = 0; i < count; i++) {
        names += (uint32_t)finte_strlen(c->sort_buf[i]->name);
    }
    uint32_t len = names_off + names;
    if (len > LFC1_DIR_MAX) {
        return FINTE_ERR_LIMIT;
    }
    lfc1_dhdr_t *h = (lfc1_dhdr_t *)buf;
    h->magic = LFC1_DIR_MAGIC;
    h->count = count;
    h->names_off = names_off;
    h->flags = 0;
    uint32_t name_at = 0;
    for (uint32_t i = 0; i < count; i++) {
        lfc1_node_t *n = c->sort_buf[i];
        lfc1_de_t *e = (lfc1_de_t *)(buf + 16u +
                                     i * sizeof(lfc1_de_t));
        size_t nl = finte_strlen(n->name);
        e->name_off = name_at;
        e->start = n->start;
        e->size = n->is_dir ? n->blob_size : n->size;
        e->flags = n->is_dir ? LFC1_ENTRY_DIR : 0;
        e->name_len = (uint8_t)nl;
        e->reserved = 0;
        e->mode = n->is_dir ? (n->mode ? n->mode : 0755u)
                            : (n->mode ? n->mode : 0644u);
        e->reserved2 = 0;
        e->uid = n->uid;
        e->gid = n->gid;
        e->mtime = n->mtime;
        finte_memcpy(buf + names_off + name_at, n->name, nl);
        name_at += (uint32_t)nl;
    }
    *out_len = len;
    return 0;
}

static int mark_writes(lfc1_node_t *n)
{
    int write = n->dirty != 0;
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        if (mark_writes(ch)) {
            write = 1;
        }
    }
    n->write = (uint8_t)write;
    return write;
}

/* Build the sorted list of free sector ranges for the in-memory tree. Extents
 * are 4 KiB aligned, so every gap starts and ends on an eight-sector
 * boundary. */
static void build_gaps(lfc1_ctx_t *c, uint32_t data_start, uint32_t limit,
                       lfc1_gap_t *out, uint32_t *out_count,
                       uint32_t *max_end)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < LFC1_MAX_NODES; i++) {
        lfc1_node_t *n = &c->nodes[i];
        if (!n->used || (!n->is_dir && n->size == 0)) {
            continue;
        }
        uint32_t start = n->start;
        uint32_t end = node_end(n);
        uint32_t at = count;
        while (at > 0 && c->ext_start[at - 1] > start) {
            c->ext_start[at] = c->ext_start[at - 1];
            c->ext_end[at] = c->ext_end[at - 1];
            at--;
        }
        c->ext_start[at] = start;
        c->ext_end[at] = end;
        count++;
    }
    uint32_t cursor = data_start;
    uint32_t gaps = 0;
    uint32_t end_max = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t start = c->ext_start[i];
        uint32_t end = c->ext_end[i];
        if (end > end_max) {
            end_max = end;
        }
        if (end <= cursor) {
            continue;
        }
        if (start < cursor) {
            start = cursor;
        }
        if (start > cursor && gaps < LFC1_MAX_GAPS) {
            out[gaps].start = cursor;
            out[gaps].end = start;
            gaps++;
        }
        if (end > cursor) {
            cursor = end;
        }
    }
    if (cursor < limit && gaps < LFC1_MAX_GAPS) {
        out[gaps].start = cursor;
        out[gaps].end = limit;
        gaps++;
    }
    *out_count = gaps;
    *max_end = end_max;
}

static uint32_t gaps_total(const lfc1_gap_t *gaps, uint32_t count)
{
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (gaps[i].end > gaps[i].start) {
            total += gaps[i].end - gaps[i].start;
        }
    }
    return total;
}

/* Best-fit allocation from a sector range list. The extent keeps its 4 KiB
 * alignment, so the requested size is rounded up to eight sectors. */
static int gap_alloc(lfc1_gap_t *gaps, uint32_t *count, uint32_t sectors,
                     uint32_t *out)
{
    uint32_t need = align4k(sectors);
    if (need == 0xFFFFFFFFu) {
        return FINTE_ERR_RANGE;
    }
    int best = -1;
    uint32_t best_len = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < *count; i++) {
        uint32_t len = gaps[i].end - gaps[i].start;
        if (len >= need && len < best_len) {
            best = (int)i;
            best_len = len;
        }
    }
    if (best < 0) {
        return FINTE_ERR_NOMEM;
    }
    *out = gaps[best].start;
    gaps[best].start += need;
    if (gaps[best].start == gaps[best].end) {
        gaps[best] = gaps[*count - 1];
        (*count)--;
    }
    return 0;
}

static int assign_dirs(lfc1_node_t *n, lfc1_gap_t *gaps, uint32_t *count)
{
    if (n->write) {
        uint32_t sectors = (n->blob_size + 511u) / 512u;
        int rc = gap_alloc(gaps, count, sectors, &n->start);
        if (rc != 0) {
            return rc;
        }
    }
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        if (ch->is_dir && ch->write) {
            int rc = assign_dirs(ch, gaps, count);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

static int assign_files(lfc1_node_t *n, lfc1_gap_t *gaps, uint32_t *count)
{
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        if (ch->is_dir) {
            if (ch->write) {
                int rc = assign_files(ch, gaps, count);
                if (rc != 0) {
                    return rc;
                }
            }
        } else if (ch->write) {
            if (ch->size == 0) {
                ch->start = 0;
                continue;
            }
            uint32_t sectors = (ch->size + 511u) / 512u;
            int rc = gap_alloc(gaps, count, sectors, &ch->start);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

static int assign_tree(lfc1_ctx_t *c, lfc1_gap_t *gaps, uint32_t *count)
{
    lfc1_node_t *root = &c->nodes[0];
    if (!mark_writes(root)) {
        return 0;
    }
    int rc = assign_dirs(root, gaps, count);
    if (rc == 0) {
        rc = assign_files(root, gaps, count);
    }
    return rc;
}

static int lfc1_data_write(lfc1_ctx_t *c, uint32_t lba, const void *buf,
                           uint32_t bytes, uint32_t sequence)
{
    if (!c->data_journal || bytes == 0) {
        return fdfs_write_bytes(c->fs, (uint64_t)lba * 512u, buf, bytes) == 0
                   ? 0
                   : FINTE_ERR_IO;
    }
    uint32_t sectors = (bytes + 511u) / 512u;
    if (sectors > journal_payload_capacity(c)) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t payload = ((uint64_t)c->sb.journal_start +
                        LFC1_JOURNAL_DATA_OFF) * 512u;
    if (fdfs_write_bytes(c->fs, payload, buf, bytes) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t rec[512];
    finte_memset(rec, 0, sizeof(rec));
    uint32_t *h = (uint32_t *)(void *)rec;
    h[0] = LFC1_JOURNAL_DATA_MAGIC;
    h[1] = sequence;
    h[2] = lba;
    h[3] = bytes;
    h[4] = fnv1a((const uint8_t *)buf, bytes);
    h[5] = 0;
    uint32_t crc = fnv1a(rec, 508);
    finte_memcpy(rec + 508, &crc, sizeof(crc));
    if (fdfs_write_sectors(c->fs, c->sb.journal_start +
                           LFC1_JOURNAL_HDR_OFF, rec, 1) != 0) {
        return FINTE_ERR_IO;
    }
    if (fdfs_flush(c->fs) != 0) {
        return FINTE_ERR_IO;
    }
    if (fdfs_write_bytes(c->fs, (uint64_t)lba * 512u, buf, bytes) != 0) {
        return FINTE_ERR_IO;
    }
    if (fdfs_flush(c->fs) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int write_dirs(lfc1_ctx_t *c, lfc1_node_t *n, uint32_t sequence)
{
    if (n->write) {
        uint32_t len = 0;
        int rc = build_blob(c, n, c->dirbuf, &len);
        if (rc != 0) {
            return rc;
        }
        uint32_t bytes = (len + 511u) & ~511u;
        finte_memset(c->dirbuf + len, 0, bytes - len);
        rc = lfc1_data_write(c, n->start, c->dirbuf, bytes, sequence);
        if (rc != 0) {
            return rc;
        }
    }
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        if (ch->is_dir && ch->write) {
            int rc = write_dirs(c, ch, sequence);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

static int write_files(lfc1_ctx_t *c, lfc1_node_t *n, uint32_t sequence)
{
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        if (ch->is_dir) {
            if (ch->write) {
                int rc = write_files(c, ch, sequence);
                if (rc != 0) {
                    return rc;
                }
            }
        } else if (ch->write && ch->size) {
            int rc = lfc1_data_write(c, ch->start, ch->data, ch->size,
                                     sequence);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

static int lfc1_journal_valid(const uint8_t *rec, uint32_t *seq,
                              uint8_t *sb_out)
{
    const lfc1_journal_t *j = (const lfc1_journal_t *)(const void *)rec;
    if (j->magic != LFC1_JOURNAL_MAGIC || j->sb_size != 512 ||
        j->commit != LFC1_JOURNAL_COMMIT) {
        return -1;
    }
    if (fnv1a(rec, 532) != j->crc ||
        fnv1a(j->sb, 508) != j->sb_crc) {
        return -1;
    }
    const lfc1_sb_t *s = (const lfc1_sb_t *)(const void *)j->sb;
    if (s->magic != LFC1_MAGIC ||
        (s->version != 1 && s->version != 2 && s->version != 3 &&
         s->version != 4 && s->version != 5)) {
        return -1;
    }
    if (s->flags & 1u) {
        if (fnv1a(j->sb, 508) != s->checksum) {
            return -1;
        }
    }
    if (seq) {
        *seq = j->sequence;
    }
    if (sb_out) {
        finte_memcpy(sb_out, j->sb, 512);
    }
    return 0;
}

static int lfc1_journal_replay(fdfs_t *fs, uint8_t *sbraw)
{
    const lfc1_sb_t *s = (const lfc1_sb_t *)(const void *)sbraw;
    if (s->journal_start == 0 || s->journal_sectors < 4 ||
        (uint64_t)s->journal_start + s->journal_sectors >
            s->total_sectors ||
        (uint64_t)s->journal_start * 512u > fs->sectors * 512u) {
        return 0;
    }
    uint32_t best = s->generation;
    uint8_t best_sb[512];
    int found = 0;
    for (uint32_t slot = 0; slot < LFC1_JOURNAL_SLOTS; slot++) {
        uint8_t rec[1024];
        uint64_t off = ((uint64_t)s->journal_start +
                        (uint64_t)slot * LFC1_JOURNAL_SLOT_SECTORS) * 512u;
        if (fdfs_read_bytes(fs, off, rec, sizeof(rec)) != 0) {
            continue;
        }
        uint32_t seq = 0;
        uint8_t sb[512];
        if (lfc1_journal_valid(rec, &seq, sb) != 0 || seq <= best) {
            continue;
        }
        best = seq;
        finte_memcpy(best_sb, sb, sizeof(best_sb));
        found = 1;
    }
    if (!found) {
        return 0;
    }
    if (fdfs_write_sectors(fs, 0, best_sb, 1) != 0 ||
        fdfs_flush(fs) != 0) {
        return FINTE_ERR_IO;
    }
    finte_memcpy(sbraw, best_sb, 512);
    return 0;
}

static uint32_t crc_region(fdfs_t *fs, uint64_t off, uint32_t bytes)
{
    uint8_t buf[512];
    uint32_t h = 2166136261u;
    uint32_t done = 0;
    while (done < bytes) {
        uint32_t take = bytes - done;
        if (take > sizeof(buf)) {
            take = sizeof(buf);
        }
        if (fdfs_read_bytes(fs, off + done, buf, take) != 0) {
            return 0;
        }
        for (uint32_t i = 0; i < take; i++) {
            h ^= buf[i];
            h *= 16777619u;
        }
        done += take;
    }
    return h;
}

static int lfc1_data_replay(fdfs_t *fs, const lfc1_sb_t *s)
{
    if (s->version < 3 || !(s->journal_flags & LFC1_JOURNAL_FLAG_DATA) ||
        s->journal_start == 0 ||
        s->journal_sectors <= LFC1_JOURNAL_DATA_OFF) {
        return 0;
    }
    uint8_t rec[512];
    if (fdfs_read_sectors(fs, s->journal_start + LFC1_JOURNAL_HDR_OFF,
                          rec, 1) != 0) {
        return 0;
    }
    uint32_t crc = 0;
    finte_memcpy(&crc, rec + 508, sizeof(crc));
    if (fnv1a(rec, 508) != crc) {
        return 0;
    }
    uint32_t magic = rd32(rec + 0);
    uint32_t sequence = rd32(rec + 4);
    uint32_t target = rd32(rec + 8);
    uint32_t bytes = rd32(rec + 12);
    uint32_t data_crc = rd32(rec + 16);
    if (magic != LFC1_JOURNAL_DATA_MAGIC || bytes == 0 ||
        s->data_start == 0 ||
        target < s->data_start ||
        (uint64_t)target * 512u + bytes >
            (uint64_t)s->journal_start * 512u ||
        (bytes + 511u) / 512u > journal_payload_capacity_sb(s)) {
        return 0;
    }
    uint64_t payload = ((uint64_t)s->journal_start +
                        LFC1_JOURNAL_DATA_OFF) * 512u;
    if (crc_region(fs, payload, bytes) != data_crc) {
        return 0;
    }
    int redo = 0;
    if (sequence > s->generation) {
        redo = 1;
    } else if (sequence == s->generation &&
               crc_region(fs, (uint64_t)target * 512u, bytes) != data_crc) {
        redo = 1;
    }
    if (!redo) {
        return 0;
    }
    uint8_t buf[512];
    uint32_t done = 0;
    while (done < bytes) {
        uint32_t take = bytes - done;
        if (take > sizeof(buf)) {
            take = sizeof(buf);
        }
        if (fdfs_read_bytes(fs, payload + done, buf, take) != 0 ||
            fdfs_write_bytes(fs, (uint64_t)target * 512u + done, buf,
                             take) != 0) {
            return FINTE_ERR_IO;
        }
        done += take;
    }
    if (fdfs_flush(fs) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t zero[512];
    finte_memset(zero, 0, sizeof(zero));
    if (fdfs_write_sectors(fs, s->journal_start + LFC1_JOURNAL_HDR_OFF,
                           zero, 1) != 0 ||
        fdfs_flush(fs) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int lfc1_journal_commit(lfc1_ctx_t *c, const lfc1_sb_t *nsb)
{
    if (c->sb.journal_start == 0 || c->sb.journal_sectors < 4) {
        return 0;
    }
    uint8_t rec[1024];
    finte_memset(rec, 0, sizeof(rec));
    lfc1_journal_t *j = (lfc1_journal_t *)(void *)rec;
    j->magic = LFC1_JOURNAL_MAGIC;
    j->sequence = nsb->generation;
    j->sb_size = 512;
    j->sb_crc = fnv1a((const uint8_t *)nsb, 508);
    finte_memcpy(j->sb, nsb, 512);
    j->commit = LFC1_JOURNAL_COMMIT;
    j->crc = fnv1a(rec, 532);
    uint32_t slot = nsb->generation & 1u;
    uint64_t off = ((uint64_t)c->sb.journal_start +
                    (uint64_t)slot * LFC1_JOURNAL_SLOT_SECTORS) * 512u;
    if (fdfs_write_bytes(c->fs, off, rec, sizeof(rec)) != 0) {
        return FINTE_ERR_IO;
    }
    if (fdfs_flush(c->fs) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}


static void clear_writes(lfc1_node_t *n)
{
    if (n->write) {
        n->dirty = 0;
        n->write = 0;
    }
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        clear_writes(ch);
    }
}

static void mark_all_writes(lfc1_node_t *n)
{
    n->write = 1;
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        mark_all_writes(ch);
    }
}

static void clear_write_flags(lfc1_node_t *n)
{
    n->write = 0;
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        clear_write_flags(ch);
    }
}

/* Fragmentation fallback: relocate every live extent into one contiguous
 * allocation run. This writes clean data too, so it is only used when the
 * best-fit allocator cannot satisfy a dirty write. */
static int compact_tree(lfc1_ctx_t *c, uint32_t limit)
{
    lfc1_node_t *root = &c->nodes[0];
    mark_all_writes(root);
    uint32_t count = 1;
    c->work[0].start = c->sb.data_start;
    c->work[0].end = limit;
    int rc = assign_dirs(root, c->work, &count);
    if (rc == 0) {
        rc = assign_files(root, c->work, &count);
    }
    if (rc != 0) {
        clear_write_flags(root);
        return rc;
    }
    return 0;
}

static int lfc1_sync(void *ctx)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable || !c->dirty) {
        return 0;
    }
    lfc1_node_t *root = &c->nodes[0];
    compute_blob_sizes(root);
    uint32_t limit = data_limit(c);

    for (uint32_t i = 0; i < LFC1_MAX_NODES; i++) {
        c->save_start[i] = c->nodes[i].start;
    }
    uint32_t count = c->gap_count;
    for (uint32_t i = 0; i < count; i++) {
        c->work[i] = c->gaps[i];
    }
    int rc = assign_tree(c, c->work, &count);
    if (rc != 0) {
        for (uint32_t i = 0; i < LFC1_MAX_NODES; i++) {
            c->nodes[i].start = c->save_start[i];
        }
        rc = compact_tree(c, limit);
        if (rc != 0) {
            return FINTE_ERR_NOMEM;
        }
    }

    uint32_t max_end = 0;
    uint32_t next_count = 0;
    build_gaps(c, c->sb.data_start, limit, c->next_gaps, &next_count,
               &max_end);
    uint32_t free_sectors = gaps_total(c->next_gaps, next_count);

    uint32_t sequence = c->sb.generation + 1u;
    rc = write_dirs(c, root, sequence);
    if (rc == 0) {
        rc = write_files(c, root, sequence);
    }
    if (rc != 0) {
        for (uint32_t i = 0; i < LFC1_MAX_NODES; i++) {
            c->nodes[i].start = c->save_start[i];
        }
        clear_write_flags(root);
        return rc;
    }

    lfc1_sb_t nsb = c->sb;
    nsb.root_start = root->start;
    nsb.root_size = root->blob_size;
    nsb.next_free = max_end;
    nsb.generation = sequence;
    nsb.journal_sequence = sequence;
    nsb.free_sectors = free_sectors;
    nsb.checksum = fnv1a((const uint8_t *)&nsb, 508);
    rc = lfc1_journal_commit(c, &nsb);
    if (rc != 0) {
        return rc;
    }
    uint8_t sb[512];
    finte_memcpy(sb, &nsb, sizeof(sb));
    if (fdfs_write_sectors(c->fs, 0, sb, 1) != 0 ||
        fdfs_flush(c->fs) != 0) {
        return FINTE_ERR_IO;
    }
    c->sb = nsb;
    c->free_sectors = free_sectors;
    c->gap_count = next_count;
    for (uint32_t i = 0; i < next_count; i++) {
        c->gaps[i] = c->next_gaps[i];
    }
    clear_writes(root);
    c->dirty = 0;
    return 0;
}

static int lfc1_mount(fdfs_t *fs)
{
    uint8_t sbraw[512];
    if (fdfs_read_sectors(fs, 0, sbraw, 1) != 0) {
        return FINTE_ERR_IO;
    }
    const lfc1_sb_t *s = (const lfc1_sb_t *)sbraw;
    if (s->magic != LFC1_MAGIC ||
        (s->version != 1 && s->version != 2 && s->version != 3 &&
         s->version != 4 && s->version != 5)) {
        return FINTE_ERR_TYPE;
    }
    if (s->version >= 2 && s->journal_start != 0) {
        int jr = lfc1_journal_replay(fs, sbraw);
        if (jr != 0) {
            return jr;
        }
        s = (const lfc1_sb_t *)sbraw;
    }
    if (s->flags & 1u) {
        if (fnv1a(sbraw, 508) != rd32(sbraw + 508)) {
            return FINTE_ERR_IO;
        }
    }
    uint32_t bs = s->block_size;
    uint32_t sb_limit = s->journal_start ? s->journal_start
                                         : s->total_sectors;
    if (bs < 512 || bs > 65536 || (bs & (bs - 1)) != 0 ||
        s->total_sectors == 0 || s->total_sectors > fs->sectors ||
        s->root_size < sizeof(lfc1_dhdr_t) || s->root_size > LFC1_DIR_MAX ||
        (uint64_t)s->root_start * 512u + s->root_size >
            (uint64_t)sb_limit * 512u ||
        (s->journal_start != 0 &&
         (s->journal_sectors < 4 ||
          (uint64_t)s->journal_start + s->journal_sectors >
              s->total_sectors))) {
        return FINTE_ERR_IO;
    }
    if (s->version >= 3) {
        uint32_t payload = s->journal_sectors > LFC1_JOURNAL_DATA_OFF
                               ? (s->journal_sectors -
                                  LFC1_JOURNAL_DATA_OFF) * 512u
                               : 0;
        if (s->journal_start == 0 || s->journal_sectors < 6 ||
            !(s->journal_flags & LFC1_JOURNAL_FLAG_DATA) ||
            s->max_data < 4096 || s->max_data > LFC1_MAX_DATA ||
            s->max_data > payload || s->data_start < 1 ||
            s->data_start >= s->journal_start) {
            return FINTE_ERR_IO;
        }
        int dr = lfc1_data_replay(fs, s);
        if (dr != 0) {
            return dr;
        }
    }
    lfc1_ctx_t *c = (lfc1_ctx_t *)hal_pages_alloc(sizeof(*c));
    if (!c) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(c, 0, sizeof(*c));
    c->fs = fs;
    finte_memcpy(&c->sb, s, sizeof(c->sb));
    c->writable = (s->version >= 2);
    c->data_journal = (s->version >= 3 &&
                       (s->journal_flags & LFC1_JOURNAL_FLAG_DATA));
    c->max_data = (s->version >= 3) ? s->max_data : LFC1_MAX_DATA;
    c->node_count = 1;
    c->nodes[0].used = 1;
    c->nodes[0].is_dir = 1;
    c->nodes[0].name[0] = 0;
    int rc = load_dir(c, &c->nodes[0], c->sb.root_start, c->sb.root_size, 0);
    if (rc != 0) {
        node_free_tree(c, &c->nodes[0]);
        hal_pages_free(c, sizeof(*c));
        return rc;
    }
    if (c->writable && c->sb.version < LFC1_VERSION) {
        c->sb.version = LFC1_VERSION;
        c->dirty = 1;
    }
    uint32_t end = 0;
    build_gaps(c, c->sb.data_start, data_limit(c), c->gaps,
               &c->gap_count, &end);
    if (end == 0 || end > data_limit(c)) {
        node_free_tree(c, &c->nodes[0]);
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_IO;
    }
    c->free_sectors = gaps_total(c->gaps, c->gap_count);
    c->sb.next_free = end;
    c->sb.free_sectors = c->free_sectors;
    fs->ctx = c;
    return 0;
}

static void lfc1_umount(void *ctx)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c) {
        return;
    }
    if (c->writable) {
        (void)lfc1_sync(c);
    }
    node_free_tree(c, &c->nodes[0]);
    hal_pages_free(c, sizeof(*c));
}

static int lfc1_stat(void *ctx, const char *rel, fdfs_stat_t *out)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    out->size = n->size;
    out->mode = n->is_dir ? FDISK_MODE_DIR : FDISK_MODE_FILE;
    out->perm = n->mode ? n->mode : (n->is_dir ? 0755u : 0644u);
    out->uid = n->uid;
    out->gid = n->gid;
    out->mtime = n->mtime;
    return 0;
}

static int lfc1_ls(void *ctx, const char *rel, fdfs_dir_cb cb, void *cbctx)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    if (!n->is_dir) {
        return FINTE_ERR_TYPE;
    }
    for (lfc1_node_t *ch = n->child; ch; ch = ch->next) {
        fdfs_stat_t st;
        st.size = ch->size;
        st.mode = ch->is_dir ? FDISK_MODE_DIR : FDISK_MODE_FILE;
        st.perm = ch->mode ? ch->mode : (ch->is_dir ? 0755u : 0644u);
        st.uid = ch->uid;
        st.gid = ch->gid;
        st.mtime = ch->mtime;
        cb(cbctx, ch->name, &st);
    }
    return 0;
}

static int64_t lfc1_read(void *ctx, const char *rel, uint64_t off, void *buf,
                         size_t len)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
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
    finte_memcpy(buf, n->data + off, len);
    return (int64_t)len;
}

static int lfc1_info(void *ctx, fdfs_info_t *out)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    finte_strlcpy(out->fstype, "lfc1", sizeof(out->fstype));
    size_t n = 0;
    while (n < sizeof(c->sb.label) && n + 1 < sizeof(out->label) &&
           c->sb.label[n]) {
        char ch = c->sb.label[n];
        out->label[n] = (ch >= 32 && ch < 127) ? ch : '?';
        n++;
    }
    out->label[n] = 0;
    out->block_size = c->sb.block_size;
    uint64_t total = (uint64_t)c->sb.total_sectors * 512u;
    uint64_t free = (uint64_t)c->free_sectors * 512u;
    out->total_bytes = total;
    out->free_bytes = free;
    out->used_bytes = total > free ? total - free : 0;
    return 0;
}

static int lfc1_create(void *ctx, const char *rel, int is_dir)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *parent = NULL;
    char name[LFC1_NAME_MAX + 1];
    int rc = resolve_parent(c, rel, &parent, name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    if (!parent->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (node_child(parent, name)) {
        return FINTE_ERR_EXIST;
    }
    lfc1_node_t *n = node_alloc(c, name, is_dir);
    if (!n) {
        return FINTE_ERR_NOMEM;
    }
    node_attach(parent, n);
    parent->dirty = 1;
    c->dirty = 1;
    return 0;
}

static int lfc1_unlink(void *ctx, const char *rel)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    if (n == &c->nodes[0]) {
        return FINTE_ERR_PERM;
    }
    if (n->is_dir && n->child) {
        return FINTE_ERR_BUSY;
    }
    lfc1_node_t *parent = n->parent;
    node_detach(n);
    node_free_tree(c, n);
    if (parent) {
        parent->dirty = 1;
    }
    c->dirty = 1;
    return 0;
}

static int lfc1_rename(void *ctx, const char *from, const char *to)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *n = NULL;
    int rc = resolve(c, from, &n);
    if (rc != 0) {
        return rc;
    }
    if (n == &c->nodes[0]) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *parent = NULL;
    char name[LFC1_NAME_MAX + 1];
    rc = resolve_parent(c, to, &parent, name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    if (!parent->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (node_child(parent, name)) {
        return FINTE_ERR_EXIST;
    }
    if (n->is_dir) {
        for (lfc1_node_t *p = parent; p; p = p->parent) {
            if (p == n) {
                return FINTE_ERR_INVAL;
            }
        }
    }
    lfc1_node_t *old_parent = n->parent;
    node_detach(n);
    finte_strlcpy(n->name, name, sizeof(n->name));
    node_attach(parent, n);
    if (old_parent) {
        old_parent->dirty = 1;
    }
    parent->dirty = 1;
    c->dirty = 1;
    return 0;
}

static int64_t lfc1_write(void *ctx, const char *rel, uint64_t off,
                          const void *buf, size_t len)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    if (n->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (off > c->max_data || len > c->max_data - off) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t end = off + len;
    uint32_t new_size = n->size;
    if (end > new_size) {
        new_size = (uint32_t)end;
    }
    uint32_t alloc = (new_size + 4095u) & ~4095u;
    if (alloc == 0) {
        alloc = 4096;
    }
    uint8_t *nb = (uint8_t *)hal_pages_alloc(alloc);
    if (!nb) {
        return FINTE_ERR_NOMEM;
    }
    if (n->data && n->size) {
        finte_memcpy(nb, n->data, n->size);
    }
    if (off > n->size) {
        finte_memset(nb + n->size, 0, (size_t)off - n->size);
    }
    if (len) {
        finte_memcpy(nb + off, buf, len);
    }
    if (c->data_bytes - n->size + new_size > LFC1_MAX_DATA) {
        hal_pages_free(nb, alloc);
        return FINTE_ERR_NOMEM;
    }
    node_free_data(c, n);
    n->data = nb;
    n->size = new_size;
    n->mtime = lfc1_now();
    n->dirty = 1;
    c->data_bytes += new_size;
    c->dirty = 1;
    return (int64_t)len;
}

static int lfc1_truncate(void *ctx, const char *rel, uint64_t size)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    if (size > c->max_data) {
        return FINTE_ERR_LIMIT;
    }
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    if (n->is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (size == 0) {
        node_free_data(c, n);
        n->mtime = lfc1_now();
        n->dirty = 1;
        c->dirty = 1;
        return 0;
    }
    uint32_t alloc = ((uint32_t)size + 4095u) & ~4095u;
    uint8_t *nb = (uint8_t *)hal_pages_alloc(alloc);
    if (!nb) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(nb, 0, (size_t)size);
    if (n->data && n->size) {
        uint32_t copy = n->size < size ? n->size : (uint32_t)size;
        finte_memcpy(nb, n->data, copy);
    }
    if (c->data_bytes - n->size + size > LFC1_MAX_DATA) {
        hal_pages_free(nb, alloc);
        return FINTE_ERR_NOMEM;
    }
    node_free_data(c, n);
    n->data = nb;
    n->size = (uint32_t)size;
    n->mtime = lfc1_now();
    n->dirty = 1;
    c->data_bytes += (uint32_t)size;
    c->dirty = 1;
    return 0;
}

static int lfc1_chmod(void *ctx, const char *rel, uint32_t perm)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    n->mode = (uint16_t)(perm & 07777u);
    n->mtime = lfc1_now();
    n->dirty = 1;
    c->dirty = 1;
    return 0;
}

static int lfc1_chown(void *ctx, const char *rel, uint32_t uid, uint32_t gid)
{
    lfc1_ctx_t *c = (lfc1_ctx_t *)ctx;
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    lfc1_node_t *n = NULL;
    int rc = resolve(c, rel, &n);
    if (rc != 0) {
        return rc;
    }
    n->uid = uid;
    n->gid = gid;
    n->dirty = 1;
    c->dirty = 1;
    return 0;
}

const fdfs_ops_t fdfs_lfc1 = {
    "lfc1",
    lfc1_mount,
    lfc1_umount,
    lfc1_stat,
    lfc1_ls,
    lfc1_read,
    lfc1_info,
    lfc1_create,
    lfc1_unlink,
    lfc1_rename,
    lfc1_write,
    lfc1_truncate,
    lfc1_chmod,
    lfc1_chown,
    lfc1_sync,
};
