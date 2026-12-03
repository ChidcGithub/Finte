/* FAT32 filesystem: 8.3 short names, read/write, directories and unlink.
 *
 * The driver targets the FAT32 subset created by mkfs.vfat: 512-byte
 * sectors, a FAT32 root directory cluster and FSInfo. Long names are read
 * past but created files use unique 8.3 short names. */
#include "fs_internal.h"

#define FAT_ATTR_RO 0x01u
#define FAT_ATTR_DIR 0x10u
#define FAT_ATTR_ARCHIVE 0x20u
#define FAT_ATTR_LFN 0x0Fu
#define FAT_ATTR_VOLUME 0x08u
#define FAT_EOC 0x0FFFFFF8u
#define FAT_BAD 0x0FFFFFF7u
#define FAT_DATE 0x5D82u /* 2026-12-02 */

typedef struct fat_ctx {
    fdfs_t *fs;
    uint32_t reserved;
    uint32_t fats;
    uint32_t fat_size;
    uint32_t total;
    uint32_t root_cluster;
    uint32_t fsinfo;
    uint32_t data_start;
    uint32_t cluster_count;
    uint32_t csize;
    uint32_t free_clusters;
    uint32_t next_free;
    uint8_t *cbuf;
    char label[12];
} fat_ctx_t;

typedef struct fat_entry {
    uint32_t cluster;
    uint32_t offset;
    uint32_t first;
    uint32_t size;
    uint8_t attr;
    uint8_t name[11];
} fat_entry_t;

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int cluster_lba(fat_ctx_t *c, uint32_t cluster)
{
    if (cluster < 2 || cluster >= c->cluster_count + 2) {
        return -1;
    }
    return (int)(c->data_start + (cluster - 2) * (c->csize / 512));
}

static int cluster_read(fat_ctx_t *c, uint32_t cluster, uint8_t *buf)
{
    int lba = cluster_lba(c, cluster);
    if (lba < 0) {
        return FINTE_ERR_IO;
    }
    return fdfs_read_sectors(c->fs, (uint64_t)lba, buf, c->csize / 512) == 0
               ? 0
               : FINTE_ERR_IO;
}

static int cluster_write(fat_ctx_t *c, uint32_t cluster, const uint8_t *buf)
{
    int lba = cluster_lba(c, cluster);
    if (lba < 0) {
        return FINTE_ERR_IO;
    }
    return fdfs_write_sectors(c->fs, (uint64_t)lba, buf, c->csize / 512) == 0
               ? 0
               : FINTE_ERR_IO;
}

static int cluster_zero(fat_ctx_t *c, uint32_t cluster)
{
    finte_memset(c->cbuf, 0, c->csize);
    return cluster_write(c, cluster, c->cbuf);
}

static uint32_t fat_get(fat_ctx_t *c, uint32_t cluster)
{
    uint32_t off = cluster * 4;
    uint32_t lba = c->reserved + off / 512;
    uint8_t sec[512];
    if (cluster >= c->cluster_count + 2 ||
        fdfs_read_sectors(c->fs, lba, sec, 1) != 0) {
        return FAT_BAD;
    }
    return rd32(sec + (off % 512)) & 0x0FFFFFFFu;
}

static int fat_put(fat_ctx_t *c, uint32_t cluster, uint32_t value)
{
    uint32_t off = cluster * 4;
    uint8_t sec[512];
    for (uint32_t copy = 0; copy < c->fats; copy++) {
        uint32_t lba = c->reserved + copy * c->fat_size + off / 512;
        if (fdfs_read_sectors(c->fs, lba, sec, 1) != 0) {
            return FINTE_ERR_IO;
        }
        uint32_t old = rd32(sec + (off % 512));
        wr32(sec + (off % 512),
             (old & 0xF0000000u) | (value & 0x0FFFFFFFu));
        if (fdfs_write_sectors(c->fs, lba, sec, 1) != 0) {
            return FINTE_ERR_IO;
        }
    }
    return 0;
}

static uint32_t fat_alloc(fat_ctx_t *c)
{
    if (c->free_clusters == 0) {
        return 0;
    }
    uint32_t start = c->next_free;
    if (start < 2 || start >= c->cluster_count + 2) {
        start = 2;
    }
    for (uint32_t pass = 0; pass < 2; pass++) {
        uint32_t first = pass ? 2 : start;
        uint32_t last = pass ? start : c->cluster_count + 2;
        for (uint32_t cl = first; cl < last; cl++) {
            if (fat_get(c, cl) == 0) {
                if (fat_put(c, cl, FAT_EOC) != 0) {
                    return 0;
                }
                c->free_clusters--;
                c->next_free = cl + 1;
                return cl;
            }
        }
    }
    return 0;
}

static int fat_chain_extend(fat_ctx_t *c, uint32_t first, uint32_t need,
                            uint32_t *out_first)
{
    if (need == 0) {
        *out_first = first;
        return 0;
    }
    uint32_t cur = first;
    uint32_t have = 0;
    if (cur) {
        for (;;) {
            have++;
            uint32_t next = fat_get(c, cur);
            if (next == FAT_BAD) {
                return FINTE_ERR_IO;
            }
            if (next >= FAT_EOC) {
                break;
            }
            cur = next;
        }
    }
    while (have < need) {
        uint32_t cl = fat_alloc(c);
        if (!cl) {
            return FINTE_ERR_NOMEM;
        }
        if (!first) {
            first = cur = cl;
        } else {
            if (fat_put(c, cur, cl) != 0) {
                return FINTE_ERR_IO;
            }
            cur = cl;
        }
        if (cluster_zero(c, cl) != 0) {
            return FINTE_ERR_IO;
        }
        have++;
    }
    *out_first = first;
    return 0;
}

static void fat_chain_free(fat_ctx_t *c, uint32_t first)
{
    uint32_t cur = first;
    uint32_t guard = 0;
    while (cur >= 2 && cur < c->cluster_count + 2 &&
           guard++ < c->cluster_count + 2) {
        uint32_t next = fat_get(c, cur);
        (void)fat_put(c, cur, 0);
        c->free_clusters++;
        if (next >= FAT_EOC || next == FAT_BAD) {
            break;
        }
        cur = next;
    }
}

static int fat_chain_truncate(fat_ctx_t *c, uint32_t first, uint32_t keep)
{
    if (!first) {
        return 0;
    }
    if (keep == 0) {
        fat_chain_free(c, first);
        return 0;
    }
    uint32_t cur = first;
    for (uint32_t i = 1; i < keep; i++) {
        uint32_t next = fat_get(c, cur);
        if (next < 2 || next >= FAT_EOC) {
            return FINTE_ERR_IO;
        }
        cur = next;
    }
    uint32_t next = fat_get(c, cur);
    if (next >= 2 && next < FAT_EOC) {
        fat_chain_free(c, next);
    }
    return fat_put(c, cur, FAT_EOC);
}

static uint32_t fat_map(fat_ctx_t *c, uint32_t first, uint32_t index)
{
    uint32_t cur = first;
    for (uint32_t i = 0; i < index; i++) {
        if (cur < 2) {
            return 0;
        }
        cur = fat_get(c, cur);
        if (cur >= FAT_EOC || cur == FAT_BAD) {
            return 0;
        }
    }
    return cur < c->cluster_count + 2 ? cur : 0;
}

static void short_upper(const char *src, char *dst, size_t cap)
{
    size_t i = 0;
    while (src[i] && i + 1 < cap) {
        char ch = src[i];
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        }
        dst[i] = ch;
        i++;
    }
    dst[i] = 0;
}

static int short_valid_char(char ch)
{
    if (ch >= 'A' && ch <= 'Z') return 1;
    if (ch >= '0' && ch <= '9') return 1;
    switch (ch) {
    case '$': case '%': case '-': case '_': case '@': case '~':
    case '!': case '(': case ')': case '{': case '}': case '^':
    case '#': case '&': case '\'': case '`':
        return 1;
    default:
        return 0;
    }
}

static int short_encode(const char *name, uint8_t out[11])
{
    char up[256];
    short_upper(name, up, sizeof(up));
    const char *dot = NULL;
    for (const char *p = up; *p; p++) {
        if (*p == '.') {
            dot = p;
        }
    }
    size_t base_len = dot ? (size_t)(dot - up) : finte_strlen(up);
    size_t ext_len = dot ? finte_strlen(dot + 1) : 0;
    if (base_len == 0 || base_len > 8 || ext_len > 3) {
        return -1;
    }
    finte_memset(out, ' ', 11);
    for (size_t i = 0; i < base_len; i++) {
        if (!short_valid_char(up[i])) {
            return -1;
        }
        out[i] = (uint8_t)up[i];
    }
    for (size_t i = 0; i < ext_len; i++) {
        if (!short_valid_char(dot[1 + i])) {
            return -1;
        }
        out[8 + i] = (uint8_t)dot[1 + i];
    }
    return 0;
}

static int name_eq_short(const uint8_t *a, const char *name)
{
    uint8_t b[11];
    if (short_encode(name, b) != 0) {
        return 0;
    }
    for (int i = 0; i < 11; i++) {
        if ((a[i] & 0xDF) != (b[i] & 0xDF)) {
            return 0;
        }
    }
    return 1;
}

static int dir_scan(fat_ctx_t *c, uint32_t dir, const char *want,
                    fat_entry_t *out, int (*cb)(void *, const char *,
                                                uint32_t, uint8_t),
                    void *cbctx)
{
    uint32_t cur = dir;
    uint32_t guard = 0;
    char display[13];
    while (cur >= 2 && cur < c->cluster_count + 2 &&
           guard++ < c->cluster_count + 2) {
        if (cluster_read(c, cur, c->cbuf) != 0) {
            return FINTE_ERR_IO;
        }
        for (uint32_t off = 0; off < c->csize; off += 32) {
            uint8_t *e = c->cbuf + off;
            if (e[0] == 0) {
                return want ? FINTE_ERR_NOENT : 0;
            }
            uint8_t attr = e[11];
            if (e[0] == 0xE5 || attr == FAT_ATTR_LFN ||
                (attr & FAT_ATTR_VOLUME)) {
                continue;
            }
            if (!want && e[0] == '.' &&
                (e[1] == ' ' || (e[1] == '.' && e[2] == ' '))) {
                continue;
            }
            if (want && name_eq_short(e, want)) {
                if (out) {
                    out->cluster = cur;
                    out->offset = off;
                    out->attr = attr;
                    out->first = rd16(e + 26) |
                                 ((uint32_t)rd16(e + 20) << 16);
                    out->size = rd32(e + 28);
                    finte_memcpy(out->name, e, 11);
                }
                return 0;
            }
            if (!want && cb) {
                int n = 0;
                for (int i = 0; i < 8 && e[i] != ' '; i++) {
                    display[n++] = (char)e[i];
                }
                int el = 0;
                for (int i = 8; i < 11 && e[i] != ' '; i++) {
                    if (el == 0) {
                        display[n++] = '.';
                    }
                    display[n++] = (char)e[i];
                    el++;
                }
                display[n] = 0;
                cb(cbctx, display, rd32(e + 28), attr);
            }
        }
        uint32_t next = fat_get(c, cur);
        if (next >= FAT_EOC || next == FAT_BAD) {
            break;
        }
        cur = next;
    }
    return want ? FINTE_ERR_NOENT : 0;
}

static int dir_find(fat_ctx_t *c, uint32_t dir, const char *name,
                    fat_entry_t *out)
{
    return dir_scan(c, dir, name, out, NULL, NULL);
}

static int dir_slot(fat_ctx_t *c, uint32_t dir, uint32_t *out_cluster,
                    uint32_t *out_off)
{
    uint32_t cur = dir;
    uint32_t guard = 0;
    while (cur >= 2 && cur < c->cluster_count + 2 &&
           guard++ < c->cluster_count + 2) {
        if (cluster_read(c, cur, c->cbuf) != 0) {
            return FINTE_ERR_IO;
        }
        for (uint32_t off = 0; off < c->csize; off += 32) {
            if (c->cbuf[off] == 0 || c->cbuf[off] == 0xE5) {
                *out_cluster = cur;
                *out_off = off;
                return 0;
            }
        }
        uint32_t next = fat_get(c, cur);
        if (next >= FAT_EOC || next == FAT_BAD) {
            uint32_t ncl = fat_alloc(c);
            if (!ncl || fat_put(c, cur, ncl) != 0 ||
                cluster_zero(c, ncl) != 0) {
                return FINTE_ERR_NOMEM;
            }
            *out_cluster = ncl;
            *out_off = 0;
            return 0;
        }
        cur = next;
    }
    return FINTE_ERR_IO;
}

static int dir_write_entry(fat_ctx_t *c, uint32_t cluster, uint32_t off,
                           uint32_t first, uint32_t size, uint8_t attr,
                           const uint8_t name[11])
{
    if (cluster_read(c, cluster, c->cbuf) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t *e = c->cbuf + off;
    finte_memcpy(e, name, 11);
    e[11] = attr;
    e[12] = 0;
    e[13] = 0;
    wr16(e + 14, 0);
    wr16(e + 16, FAT_DATE);
    wr16(e + 18, FAT_DATE);
    wr16(e + 20, (uint16_t)(first >> 16));
    wr16(e + 22, 0);
    wr16(e + 24, FAT_DATE);
    wr16(e + 26, (uint16_t)first);
    wr32(e + 28, size);
    return cluster_write(c, cluster, c->cbuf);
}

static int dir_remove(fat_ctx_t *c, uint32_t dir, const char *name)
{
    fat_entry_t e;
    int rc = dir_find(c, dir, name, &e);
    if (rc != 0) {
        return rc;
    }
    if (cluster_read(c, e.cluster, c->cbuf) != 0) {
        return FINTE_ERR_IO;
    }
    c->cbuf[e.offset] = 0xE5;
    /* Drop immediately preceding long-name entries too. */
    uint32_t off = e.offset;
    while (off >= 32) {
        uint8_t *p = c->cbuf + off - 32;
        if (p[11] != FAT_ATTR_LFN) {
            break;
        }
        p[0] = 0xE5;
        off -= 32;
    }
    return cluster_write(c, e.cluster, c->cbuf);
}

static int dir_empty(fat_ctx_t *c, uint32_t dir)
{
    uint32_t cur = dir;
    uint32_t guard = 0;
    while (cur >= 2 && cur < c->cluster_count + 2 &&
           guard++ < c->cluster_count + 2) {
        if (cluster_read(c, cur, c->cbuf) != 0) {
            return FINTE_ERR_IO;
        }
        for (uint32_t off = 0; off < c->csize; off += 32) {
            uint8_t *e = c->cbuf + off;
            if (e[0] == 0) {
                return 0;
            }
            if (e[0] == 0xE5 || e[11] == FAT_ATTR_LFN ||
                (e[11] & FAT_ATTR_VOLUME)) {
                continue;
            }
            if (e[0] == '.' &&
                (e[1] == ' ' || (e[1] == '.' && e[2] == ' '))) {
                continue;
            }
            return FINTE_ERR_BUSY;
        }
        uint32_t next = fat_get(c, cur);
        if (next >= FAT_EOC || next == FAT_BAD) {
            break;
        }
        cur = next;
    }
    return 0;
}

static int split_parent(const char *rel, char *parent, size_t pcap,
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
    if (nl == 0 || nl + 1 > ncap) {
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

static int resolve(fat_ctx_t *c, const char *rel, fat_entry_t *out)
{
    fat_entry_t cur;
    finte_memset(&cur, 0, sizeof(cur));
    cur.cluster = c->root_cluster;
    cur.first = c->root_cluster;
    cur.attr = FAT_ATTR_DIR;
    const char *p = rel;
    char name[256];
    if (!rel || !*rel) {
        *out = cur;
        return 0;
    }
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
            return FINTE_ERR_NOENT;
        }
        if (!(cur.attr & FAT_ATTR_DIR)) {
            return FINTE_ERR_TYPE;
        }
        fat_entry_t e;
        int rc = dir_find(c, cur.first, name, &e);
        if (rc != 0) {
            return rc;
        }
        cur = e;
    }
}

static int resolve_parent(fat_ctx_t *c, const char *rel, fat_entry_t *parent,
                          char *name, size_t ncap)
{
    char pbuf[FDISK_PATH_MAX];
    int rc = split_parent(rel, pbuf, sizeof(pbuf), name, ncap);
    if (rc != 0) {
        return rc;
    }
    return resolve(c, pbuf, parent);
}

static int unique_short(fat_ctx_t *c, uint32_t dir, const char *name,
                        uint8_t out[11])
{
    if (short_encode(name, out) == 0 &&
        dir_find(c, dir, name, NULL) != 0) {
        return 0;
    }
    char up[256];
    short_upper(name, up, sizeof(up));
    const char *dot = NULL;
    for (const char *p = up; *p; p++) {
        if (*p == '.') {
            dot = p;
        }
    }
    size_t base = dot ? (size_t)(dot - up) : finte_strlen(up);
    if (base > 6) {
        base = 6;
    }
    for (int n = 1; n <= 9; n++) {
        char cand[64];
        size_t at = 0;
        for (size_t i = 0; i < base; i++) {
            if (short_valid_char(up[i])) {
                cand[at++] = up[i];
            }
        }
        cand[at++] = '~';
        cand[at++] = (char)('0' + n);
        if (dot) {
            cand[at++] = '.';
            size_t ext = finte_strlen(dot + 1);
            if (ext > 3) {
                ext = 3;
            }
            for (size_t i = 0; i < ext; i++) {
                if (short_valid_char(dot[1 + i])) {
                    cand[at++] = dot[1 + i];
                }
            }
        }
        cand[at] = 0;
        if (short_encode(cand, out) == 0 &&
            dir_find(c, dir, cand, NULL) != 0) {
            return 0;
        }
    }
    return FINTE_ERR_LIMIT;
}

static int fat_mount(fdfs_t *fs)
{
    uint8_t bs[512];
    if (fdfs_read_sectors(fs, 0, bs, 1) != 0 ||
        bs[510] != 0x55 || bs[511] != 0xAA) {
        return FINTE_ERR_TYPE;
    }
    uint32_t bps = rd16(bs + 11);
    uint32_t spc = bs[13];
    uint32_t reserved = rd16(bs + 14);
    uint32_t fats = bs[16];
    uint32_t root_entries = rd16(bs + 17);
    uint32_t total = rd32(bs + 32);
    uint32_t fat_size = rd32(bs + 36);
    uint32_t root = rd32(bs + 44);
    uint32_t fsinfo = rd16(bs + 48);
    if (bps != 512 || spc == 0 || (spc & (spc - 1)) || spc > 128 ||
        reserved == 0 || fats == 0 || root_entries != 0 ||
        rd16(bs + 22) != 0 || total == 0 || fat_size == 0 ||
        root < 2) {
        return FINTE_ERR_TYPE; /* not a writable FAT32 volume */
    }
    uint32_t data_start = reserved + fats * fat_size;
    if (data_start >= total) {
        return FINTE_ERR_TYPE;
    }
    uint32_t clusters = (total - data_start) / spc;
    if (clusters == 0 || root >= clusters + 2) {
        return FINTE_ERR_TYPE;
    }
    fat_ctx_t *c = (fat_ctx_t *)hal_pages_alloc(sizeof(*c));
    if (!c) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(c, 0, sizeof(*c));
    c->fs = fs;
    c->reserved = reserved;
    c->fats = fats;
    c->fat_size = fat_size;
    c->total = total;
    c->root_cluster = root;
    c->fsinfo = fsinfo;
    c->data_start = data_start;
    c->cluster_count = clusters;
    c->csize = spc * 512;
    c->cbuf = (uint8_t *)hal_pages_alloc(c->csize);
    if (!c->cbuf) {
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_NOMEM;
    }
    for (int i = 0; i < 11 && bs[71 + i]; i++) {
        char ch = (char)bs[71 + i];
        c->label[i] = (ch >= 32 && ch < 127) ? ch : '?';
    }

    uint8_t fi[512];
    uint32_t free = 0xFFFFFFFFu;
    uint32_t next = 2;
    if (fsinfo && fsinfo < reserved &&
        fdfs_read_sectors(fs, fsinfo, fi, 1) == 0 &&
        rd32(fi) == 0x41615252u && rd32(fi + 0x1E4) == 0x61417272u) {
        free = rd32(fi + 0x1E8);
        next = rd32(fi + 0x1EC);
    }
    if (free == 0xFFFFFFFFu || free > clusters) {
        free = 0;
        for (uint32_t cl = 2; cl < clusters + 2; cl++) {
            if (fat_get(c, cl) == 0) {
                free++;
            }
        }
    }
    c->free_clusters = free;
    c->next_free = (next >= 2 && next < clusters + 2) ? next : 2;
    fs->ctx = c;
    return 0;
}

static int fat_sync(void *ctx)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    if (!c || !c->fsinfo) {
        return 0;
    }
    uint8_t fi[512];
    if (fdfs_read_sectors(c->fs, c->fsinfo, fi, 1) != 0 ||
        rd32(fi) != 0x41615252u) {
        return 0;
    }
    wr32(fi + 0x1E8, c->free_clusters);
    wr32(fi + 0x1EC, c->next_free);
    if (fdfs_write_sectors(c->fs, c->fsinfo, fi, 1) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t boot[512];
    if (fdfs_read_sectors(c->fs, 0, boot, 1) == 0) {
        uint32_t backup = rd16(boot + 50);
        if (backup && backup + 1 < c->reserved) {
            (void)fdfs_write_sectors(c->fs, backup + 1, fi, 1);
        }
    }
    return 0;
}

static void fat_umount(void *ctx)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    if (!c) {
        return;
    }
    (void)fat_sync(c);
    if (c->cbuf) {
        hal_pages_free(c->cbuf, c->csize);
    }
    hal_pages_free(c, sizeof(*c));
}

static int fat_stat(void *ctx, const char *rel, fdfs_stat_t *out)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t e;
    int rc = resolve(c, rel, &e);
    if (rc != 0) {
        return rc;
    }
    out->size = (e.attr & FAT_ATTR_DIR) ? 0 : e.size;
    out->mode = (e.attr & FAT_ATTR_DIR) ? FDISK_MODE_DIR : FDISK_MODE_FILE;
    out->perm = (e.attr & FAT_ATTR_DIR) ? 0755u : 0644u;
    out->uid = 0;
    out->gid = 0;
    out->mtime = 0;
    return 0;
}

typedef struct fat_ls_ctx {
    fdfs_dir_cb cb;
    void *cbctx;
} fat_ls_ctx_t;

static int fat_ls_cb2(void *ctx, const char *name, uint32_t size,
                      uint8_t attr)
{
    fat_ls_ctx_t *l = (fat_ls_ctx_t *)ctx;
    fdfs_stat_t st;
    st.size = (attr & FAT_ATTR_DIR) ? 0 : size;
    st.mode = (attr & FAT_ATTR_DIR) ? FDISK_MODE_DIR : FDISK_MODE_FILE;
    st.perm = (attr & FAT_ATTR_DIR) ? 0755u : 0644u;
    st.uid = 0;
    st.gid = 0;
    st.mtime = 0;
    l->cb(l->cbctx, name, &st);
    return 0;
}

static int fat_ls(void *ctx, const char *rel, fdfs_dir_cb cb, void *cbctx)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t e;
    int rc = resolve(c, rel, &e);
    if (rc != 0) {
        return rc;
    }
    if (!(e.attr & FAT_ATTR_DIR)) {
        return FINTE_ERR_TYPE;
    }
    fat_ls_ctx_t l = { cb, cbctx };
    return dir_scan(c, e.first, NULL, NULL, fat_ls_cb2, &l);
}

static int64_t fat_read(void *ctx, const char *rel, uint64_t off, void *buf,
                        size_t len)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t e;
    int rc = resolve(c, rel, &e);
    if (rc != 0) {
        return rc;
    }
    if (e.attr & FAT_ATTR_DIR) {
        return FINTE_ERR_TYPE;
    }
    if (off >= e.size) {
        return 0;
    }
    uint64_t avail = e.size - off;
    if (len > avail) {
        len = (size_t)avail;
    }
    uint8_t *out = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        uint64_t abs = off + done;
        uint32_t index = (uint32_t)(abs / c->csize);
        uint32_t boff = (uint32_t)(abs % c->csize);
        uint32_t chunk = c->csize - boff;
        if (chunk > len - done) {
            chunk = (uint32_t)(len - done);
        }
        uint32_t cl = fat_map(c, e.first, index);
        if (cl < 2) {
            finte_memset(out + done, 0, chunk);
        } else {
            if (cluster_read(c, cl, c->cbuf) != 0) {
                return FINTE_ERR_IO;
            }
            finte_memcpy(out + done, c->cbuf + boff, chunk);
        }
        done += chunk;
    }
    return (int64_t)done;
}

static int fat_create(void *ctx, const char *rel, int is_dir)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t parent;
    char name[256];
    int rc = resolve_parent(c, rel, &parent, name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    if (!(parent.attr & FAT_ATTR_DIR)) {
        return FINTE_ERR_TYPE;
    }
    if (dir_find(c, parent.first, name, NULL) == 0) {
        return FINTE_ERR_EXIST;
    }
    uint8_t sn[11];
    rc = unique_short(c, parent.first, name, sn);
    if (rc != 0) {
        return rc;
    }
    uint32_t cluster = 0;
    uint32_t size = 0;
    if (is_dir) {
        cluster = fat_alloc(c);
        if (!cluster) {
            return FINTE_ERR_NOMEM;
        }
        if (cluster_zero(c, cluster) != 0) {
            fat_chain_free(c, cluster);
            return FINTE_ERR_IO;
        }
        uint8_t dot[11];
        uint8_t dotdot[11];
        finte_memset(dot, ' ', 11);
        finte_memset(dotdot, ' ', 11);
        dot[0] = '.';
        dotdot[0] = '.';
        dotdot[1] = '.';
        uint32_t dotdot_cluster =
            (parent.first == c->root_cluster) ? 0 : parent.first;
        if (dir_write_entry(c, cluster, 0, cluster, 0, FAT_ATTR_DIR, dot) !=
                0 ||
            dir_write_entry(c, cluster, 32, dotdot_cluster, 0, FAT_ATTR_DIR,
                            dotdot) != 0) {
            fat_chain_free(c, cluster);
            return FINTE_ERR_IO;
        }
    }
    uint32_t slot_cluster = 0;
    uint32_t slot_off = 0;
    rc = dir_slot(c, parent.first, &slot_cluster, &slot_off);
    if (rc != 0) {
        if (is_dir) {
            fat_chain_free(c, cluster);
        }
        return rc;
    }
    rc = dir_write_entry(c, slot_cluster, slot_off, cluster, size,
                         is_dir ? FAT_ATTR_DIR : FAT_ATTR_ARCHIVE, sn);
    if (rc != 0 && is_dir) {
        fat_chain_free(c, cluster);
    }
    return rc;
}

static int fat_unlink(void *ctx, const char *rel)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t parent;
    char name[256];
    int rc = resolve_parent(c, rel, &parent, name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    fat_entry_t e;
    rc = dir_find(c, parent.first, name, &e);
    if (rc != 0) {
        return rc;
    }
    if (e.attr & FAT_ATTR_DIR) {
        if (dir_empty(c, e.first) != 0) {
            return FINTE_ERR_BUSY;
        }
    }
    rc = dir_remove(c, parent.first, name);
    if (rc != 0) {
        return rc;
    }
    if (e.first >= 2) {
        fat_chain_free(c, e.first);
    }
    return 0;
}

static int fat_rename(void *ctx, const char *from, const char *to)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t parent;
    char name[256];
    int rc = resolve_parent(c, from, &parent, name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    fat_entry_t e;
    rc = dir_find(c, parent.first, name, &e);
    if (rc != 0) {
        return rc;
    }
    char p2[FDISK_PATH_MAX];
    char n2[256];
    rc = split_parent(to, p2, sizeof(p2), n2, sizeof(n2));
    if (rc != 0 || finte_strlen(p2) != 0) {
        return FINTE_ERR_INVAL; /* same-directory rename only */
    }
    if (dir_find(c, parent.first, n2, NULL) == 0) {
        return FINTE_ERR_EXIST;
    }
    uint8_t sn[11];
    rc = unique_short(c, parent.first, n2, sn);
    if (rc != 0) {
        return rc;
    }
    return dir_write_entry(c, e.cluster, e.offset, e.first, e.size, e.attr,
                           sn);
}

static int64_t fat_write(void *ctx, const char *rel, uint64_t off,
                         const void *buf, size_t len)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t e;
    int rc = resolve(c, rel, &e);
    if (rc != 0) {
        return rc;
    }
    if (e.attr & FAT_ATTR_DIR) {
        return FINTE_ERR_TYPE;
    }
    uint64_t end = off + len;
    if (end > 0xFFFFFFFFu || off > 0xFFFFFFFFu) {
        return FINTE_ERR_LIMIT;
    }
    uint32_t new_size = e.size;
    if (end > new_size) {
        new_size = (uint32_t)end;
    }
    uint32_t need = (new_size + c->csize - 1) / c->csize;
    uint32_t first = e.first;
    rc = fat_chain_extend(c, first, need, &first);
    if (rc != 0) {
        return rc;
    }
    if (off > e.size) {
        /* zero the gap */
        uint8_t zero[512];
        finte_memset(zero, 0, sizeof(zero));
        for (uint64_t at = e.size; at < off;) {
            uint32_t index = (uint32_t)(at / c->csize);
            uint32_t boff = (uint32_t)(at % c->csize);
            uint32_t chunk = c->csize - boff;
            if ((uint64_t)chunk > off - at) {
                chunk = (uint32_t)(off - at);
            }
            uint32_t cl = fat_map(c, first, index);
            if (cl < 2 || cluster_read(c, cl, c->cbuf) != 0) {
                return FINTE_ERR_IO;
            }
            finte_memset(c->cbuf + boff, 0, chunk);
            if (cluster_write(c, cl, c->cbuf) != 0) {
                return FINTE_ERR_IO;
            }
            at += chunk;
        }
    }
    const uint8_t *in = (const uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        uint64_t abs = off + done;
        uint32_t index = (uint32_t)(abs / c->csize);
        uint32_t boff = (uint32_t)(abs % c->csize);
        uint32_t chunk = c->csize - boff;
        if (chunk > len - done) {
            chunk = (uint32_t)(len - done);
        }
        uint32_t cl = fat_map(c, first, index);
        if (cl < 2) {
            return FINTE_ERR_IO;
        }
        if (boff == 0 && chunk == c->csize) {
            if (cluster_write(c, cl, in + done) != 0) {
                return FINTE_ERR_IO;
            }
        } else {
            if (cluster_read(c, cl, c->cbuf) != 0) {
                return FINTE_ERR_IO;
            }
            finte_memcpy(c->cbuf + boff, in + done, chunk);
            if (cluster_write(c, cl, c->cbuf) != 0) {
                return FINTE_ERR_IO;
            }
        }
        done += chunk;
    }
    char pbuf[FDISK_PATH_MAX];
    char name[256];
    if (split_parent(rel, pbuf, sizeof(pbuf), name, sizeof(name)) != 0) {
        return FINTE_ERR_INVAL;
    }
    fat_entry_t parent;
    if (resolve(c, pbuf, &parent) != 0) {
        return FINTE_ERR_IO;
    }
    fat_entry_t fe;
    if (dir_find(c, parent.first, name, &fe) != 0) {
        return FINTE_ERR_IO;
    }
    rc = dir_write_entry(c, fe.cluster, fe.offset, first, new_size, fe.attr,
                         fe.name);
    return rc == 0 ? (int64_t)len : rc;
}

static int fat_truncate(void *ctx, const char *rel, uint64_t size)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    fat_entry_t e;
    int rc = resolve(c, rel, &e);
    if (rc != 0) {
        return rc;
    }
    if (e.attr & FAT_ATTR_DIR) {
        return FINTE_ERR_TYPE;
    }
    if (size > 0xFFFFFFFFu) {
        return FINTE_ERR_LIMIT;
    }
    uint32_t need = (uint32_t)((size + c->csize - 1) / c->csize);
    uint32_t first = e.first;
    if (size == 0) {
        if (first >= 2) {
            fat_chain_free(c, first);
        }
        first = 0;
    } else if (need < (e.size + c->csize - 1) / c->csize) {
        rc = fat_chain_truncate(c, first, need);
        if (rc != 0) {
            return rc;
        }
    } else if (need > (e.size + c->csize - 1) / c->csize) {
        rc = fat_chain_extend(c, first, need, &first);
        if (rc != 0) {
            return rc;
        }
    }
    char pbuf[FDISK_PATH_MAX];
    char name[256];
    if (split_parent(rel, pbuf, sizeof(pbuf), name, sizeof(name)) != 0) {
        return FINTE_ERR_INVAL;
    }
    fat_entry_t parent;
    if (resolve(c, pbuf, &parent) != 0) {
        return FINTE_ERR_IO;
    }
    fat_entry_t fe;
    if (dir_find(c, parent.first, name, &fe) != 0) {
        return FINTE_ERR_IO;
    }
    return dir_write_entry(c, fe.cluster, fe.offset, first, (uint32_t)size,
                           fe.attr, fe.name);
}

static int fat_info(void *ctx, fdfs_info_t *out)
{
    fat_ctx_t *c = (fat_ctx_t *)ctx;
    finte_strlcpy(out->fstype, "fat32", sizeof(out->fstype));
    finte_strlcpy(out->label, c->label, sizeof(out->label));
    out->block_size = c->csize;
    out->total_bytes = (uint64_t)c->cluster_count * c->csize;
    out->free_bytes = (uint64_t)c->free_clusters * c->csize;
    out->used_bytes = out->total_bytes - out->free_bytes;
    return 0;
}

const fdfs_ops_t fdfs_fat32 = {
    "fat32",
    fat_mount,
    fat_umount,
    fat_stat,
    fat_ls,
    fat_read,
    fat_info,
    fat_create,
    fat_unlink,
    fat_rename,
    fat_write,
    fat_truncate,
    NULL,
    NULL,
    fat_sync,
};
