/* Read-only NTFS driver.
 *
 * Reads the boot sector, $MFT runlist, FILE records with update-sequence
 * fixups, resident/non-resident $DATA streams, and $I30 directory indexes.
 * Directory indexes are scanned as root plus allocation blocks; entries are
 * deduplicated by MFT reference. Compression, encryption and attribute lists
 * are rejected. */
#include "fs_internal.h"

#define NTFS_MAX_RUNS 32
#define NTFS_MAX_RECORD 4096
#define NTFS_MAX_INDEX 4096
#define NTFS_MAX_NAME 255
#define NTFS_MFT_ROOT 5

#define NTFS_ATTR_STANDARD 0x10
#define NTFS_ATTR_LIST 0x20
#define NTFS_ATTR_FILE_NAME 0x30
#define NTFS_ATTR_VOLUME_NAME 0x60
#define NTFS_ATTR_DATA 0x80
#define NTFS_ATTR_INDEX_ROOT 0x90
#define NTFS_ATTR_INDEX_ALLOC 0xA0
#define NTFS_ATTR_BITMAP 0xB0
#define NTFS_ATTR_END 0xFFFFFFFFu
#define NTFS_ATTR_FLAG_COMPRESSED 0x0001
#define NTFS_ATTR_FLAG_ENCRYPTED 0x4000

typedef struct ntfs_run {
    uint64_t vcn;
    uint64_t lcn;
    uint32_t clusters;
    int sparse;
} ntfs_run_t;

typedef struct ntfs_stream {
    ntfs_run_t runs[NTFS_MAX_RUNS];
    int count;
    uint64_t size;
} ntfs_stream_t;

typedef struct ntfs_file {
    uint64_t recno;
    uint16_t seq;
    int is_dir;
    int has_data;
    int data_resident;
    uint16_t data_flags;
    uint64_t data_size;
    ntfs_stream_t data;
    uint32_t res_len;
    int has_index;
    uint16_t index_flags;
    uint32_t index_block_size;
    int has_index_alloc;
    ntfs_stream_t index_alloc;
    uint32_t index_root_len;
    uint8_t *index_root;
    const uint8_t *res_data;
} ntfs_file_t;

typedef struct ntfs_ctx {
    fdfs_t *fs;
    uint32_t sector_size;
    uint32_t cluster_size;
    uint32_t record_size;
    uint32_t index_size;
    uint64_t total_clusters;
    uint64_t mft_lcn;
    uint64_t mft_count;
    ntfs_stream_t mft;
    char label[FDISK_LABEL_MAX];
    uint8_t rec[NTFS_MAX_RECORD];
    uint8_t idx[NTFS_MAX_INDEX];
    uint8_t file_root[NTFS_MAX_INDEX];
    uint8_t file_res[1024];
    /* $MFT's own $BITMAP, cached for record allocation. */
    int mft_bits_resident;
    uint64_t mft_bits_rec_off;
    uint32_t mft_bits_len;
    ntfs_stream_t mft_bits_stream;
    uint8_t mft_bits[256];
    int has_vol_bitmap;
    ntfs_stream_t vol_bitmap;
    uint64_t vol_bitmap_size;
    uint32_t vol_bitmap_cache_len;
    uint8_t vol_bitmap_cache[4096];
} ntfs_ctx_t;

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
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

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t align8(uint32_t v)
{
    return (v + 7u) & ~7u;
}

static int decode_signed8(uint8_t v)
{
    return (int)(int8_t)v;
}

static int ntfs_fixup(uint8_t *rec, uint32_t size, const char *magic)
{
    if (finte_memcmp(rec, magic, 4) != 0) {
        return -1;
    }
    uint16_t usa_off = rd16(rec + 4);
    uint16_t usa_count = rd16(rec + 6);
    if (usa_count != size / 512 + 1 ||
        (uint32_t)usa_off + (uint32_t)usa_count * 2u > size) {
        return -1;
    }
    uint16_t usn = rd16(rec + usa_off);
    for (uint16_t i = 1; i < usa_count; i++) {
        uint32_t at = i * 512 - 2;
        if (rd16(rec + at) != usn) {
            return -1;
        }
        wr16(rec + at, rd16(rec + usa_off + i * 2));
    }
    return 0;
}

static int ntfs_apply_fixup(uint8_t *rec, uint32_t size)
{
    if (size < 512 || (size % 512) != 0) {
        return -1;
    }
    uint16_t usa_off = rd16(rec + 4);
    uint16_t usa_count = rd16(rec + 6);
    if (usa_count != size / 512 + 1 ||
        (uint32_t)usa_off + (uint32_t)usa_count * 2u > size) {
        return -1;
    }
    uint16_t usn = rd16(rec + usa_off);
    for (uint16_t i = 1; i < usa_count; i++) {
        uint32_t at = i * 512 - 2;
        wr16(rec + usa_off + i * 2, rd16(rec + at));
        wr16(rec + at, usn);
    }
    return 0;
}

static int ntfs_mount_size(uint8_t v, uint32_t cluster, uint32_t max,
                           uint32_t *out)
{
    int n = decode_signed8(v);
    uint64_t size;
    if (n < 0) {
        if (n < -16) {
            return -1;
        }
        size = 1ull << (unsigned)(-n);
    } else {
        size = (uint64_t)n * cluster;
    }
    if (size < 512 || size > max || (size & (size - 1)) != 0) {
        return -1;
    }
    *out = (uint32_t)size;
    return 0;
}

static int ntfs_stream_read(ntfs_ctx_t *c, const ntfs_stream_t *s,
                            uint64_t off, void *buf, size_t len)
{
    uint8_t *out = (uint8_t *)buf;
    while (len) {
        uint64_t cluster = off / c->cluster_size;
        uint32_t in = (uint32_t)(off % c->cluster_size);
        const ntfs_run_t *run = NULL;
        for (int i = 0; i < s->count; i++) {
            if (cluster >= s->runs[i].vcn &&
                cluster < s->runs[i].vcn + s->runs[i].clusters) {
                run = &s->runs[i];
                break;
            }
        }
        uint32_t chunk = c->cluster_size - in;
        if (chunk > len) {
            chunk = (uint32_t)len;
        }
        if (!run) {
            finte_memset(out, 0, chunk);
        } else {
            uint64_t avail = (run->vcn + run->clusters - cluster) *
                             c->cluster_size - in;
            if (chunk > avail) {
                chunk = (uint32_t)avail;
            }
            if (run->sparse) {
                finte_memset(out, 0, chunk);
            } else {
                uint64_t phys = (run->lcn + (cluster - run->vcn)) *
                                c->cluster_size + in;
                if (fdfs_read_bytes(c->fs, phys, out, chunk) != 0) {
                    return FINTE_ERR_IO;
                }
            }
        }
        off += chunk;
        out += chunk;
        len -= chunk;
    }
    return 0;
}

/* Write through a non-resident stream. Sparse ranges are skipped; callers
 * only write into allocated runs. */
static int ntfs_stream_write(ntfs_ctx_t *c, const ntfs_stream_t *s,
                             uint64_t off, const void *buf, size_t len)
{
    const uint8_t *in = (const uint8_t *)buf;
    if (off + len > s->size) {
        return FINTE_ERR_IO;
    }
    while (len) {
        uint64_t cluster = off / c->cluster_size;
        uint32_t in_off = (uint32_t)(off % c->cluster_size);
        const ntfs_run_t *run = NULL;
        for (int i = 0; i < s->count; i++) {
            if (cluster >= s->runs[i].vcn &&
                cluster < s->runs[i].vcn + s->runs[i].clusters) {
                run = &s->runs[i];
                break;
            }
        }
        if (!run || run->sparse) {
            return FINTE_ERR_IO;
        }
        uint32_t chunk = c->cluster_size - in_off;
        if (chunk > len) {
            chunk = (uint32_t)len;
        }
        uint64_t avail = (run->vcn + run->clusters - cluster) *
                         c->cluster_size - in_off;
        if (chunk > avail) {
            chunk = (uint32_t)avail;
        }
        uint64_t phys = (run->lcn + (cluster - run->vcn)) *
                        c->cluster_size + in_off;
        if (fdfs_write_bytes(c->fs, phys, in, chunk) != 0) {
            return FINTE_ERR_IO;
        }
        off += chunk;
        in += chunk;
        len -= chunk;
    }
    return 0;
}

static int ntfs_parse_runlist(ntfs_ctx_t *c, const uint8_t *p, uint32_t len,
                              ntfs_stream_t *out)
{
    int64_t lcn = 0;
    uint64_t vcn = 0;
    uint32_t at = 0;
    out->count = 0;
    while (at < len) {
        uint8_t head = p[at++];
        if (head == 0) {
            return 0;
        }
        uint32_t lsize = head & 0x0F;
        uint32_t osize = head >> 4;
        if (lsize == 0 || lsize > 8 || osize > 8 || at + lsize + osize > len) {
            return FINTE_ERR_IO;
        }
        uint64_t run_len = 0;
        for (uint32_t i = 0; i < lsize; i++) {
            run_len |= (uint64_t)p[at + i] << (8 * i);
        }
        at += lsize;
        int64_t delta = 0;
        if (osize) {
            uint64_t raw = 0;
            for (uint32_t i = 0; i < osize; i++) {
                raw |= (uint64_t)p[at + i] << (8 * i);
            }
            if (osize < 8 && (p[at + osize - 1] & 0x80)) {
                raw |= ~0ull << (8 * osize);
            }
            delta = (int64_t)raw;
        }
        at += osize;
        if (run_len == 0 || out->count >= NTFS_MAX_RUNS) {
            return FINTE_ERR_IO;
        }
        lcn += delta;
        ntfs_run_t *r = &out->runs[out->count++];
        r->vcn = vcn;
        r->lcn = (uint64_t)lcn;
        r->clusters = (uint32_t)run_len;
        r->sparse = (osize == 0);
        if (!r->sparse &&
            ((lcn < 0) || (uint64_t)lcn + run_len > c->total_clusters)) {
            return FINTE_ERR_IO;
        }
        vcn += run_len;
    }
    return FINTE_ERR_IO;
}

static int ntfs_parse_attrs(ntfs_ctx_t *c, uint8_t *rec, ntfs_file_t *out)
{
    finte_memset(out, 0, sizeof(*out));
    out->recno = 0;
    uint16_t attr_off = rd16(rec + 0x14);
    uint16_t flags = rd16(rec + 0x16);
    uint32_t used = rd32(rec + 0x18);
    if (used < 0x18 || used > c->record_size ||
        attr_off < 0x18 || attr_off > used) {
        return FINTE_ERR_IO;
    }
    out->is_dir = (flags & 0x2) != 0;
    out->index_root = c->file_root;

    uint32_t off = attr_off;
    while (off + 16 <= used) {
        const uint8_t *a = rec + off;
        uint32_t type = rd32(a);
        if (type == NTFS_ATTR_END) {
            break;
        }
        uint32_t alen = rd32(a + 4);
        if (alen < 16 || alen > used - off) {
            return FINTE_ERR_IO;
        }
        uint8_t nonres = a[8];
        uint8_t name_len = a[9];
        uint16_t aflags = rd16(a + 12);

        if (type == NTFS_ATTR_LIST) {
            return FINTE_ERR_TYPE;
        }
        if (type == NTFS_ATTR_DATA && name_len == 0) {
            out->has_data = 1;
            out->data_flags = aflags;
            if (nonres) {
                uint64_t dsize = rd64(a + 0x30);
                uint16_t roff = rd16(a + 0x20);
                if (roff >= alen ||
                    ntfs_parse_runlist(c, a + roff, alen - roff,
                                       &out->data) != 0) {
                    return FINTE_ERR_IO;
                }
                out->data.size = dsize;
                out->data_size = dsize;
            } else {
                uint32_t vlen = rd32(a + 0x10);
                uint16_t voff = rd16(a + 0x14);
                if (voff + vlen > alen || vlen > sizeof(c->file_res)) {
                    return FINTE_ERR_IO;
                }
                finte_memcpy(c->file_res, a + voff, vlen);
                out->data_resident = 1;
                out->res_data = c->file_res;
                out->res_len = vlen;
                out->data_size = vlen;
            }
        } else if (type == NTFS_ATTR_INDEX_ROOT && !nonres) {
            uint32_t vlen = rd32(a + 0x10);
            uint16_t voff = rd16(a + 0x14);
            if (voff + vlen > alen || vlen > sizeof(c->file_root) || vlen < 32) {
                return FINTE_ERR_IO;
            }
            finte_memcpy(c->file_root, a + voff, vlen);
            out->has_index = 1;
            out->index_flags = aflags;
            out->index_root_len = vlen;
            out->index_block_size = rd32(c->file_root + 8);
        } else if (type == NTFS_ATTR_INDEX_ALLOC) {
            uint64_t dsize = rd64(a + 0x30);
            uint16_t roff = rd16(a + 0x20);
            if (nonres) {
                if (roff >= alen ||
                    ntfs_parse_runlist(c, a + roff, alen - roff,
                                       &out->index_alloc) != 0) {
                    return FINTE_ERR_IO;
                }
                out->index_alloc.size = dsize;
                out->has_index_alloc = 1;
            }
        } else if (type == NTFS_ATTR_VOLUME_NAME && !nonres) {
            uint32_t vlen = rd32(a + 0x10);
            uint16_t voff = rd16(a + 0x14);
            if (voff + vlen <= alen) {
                size_t n = 0;
                for (uint32_t i = 0; i + 1 < vlen && n + 1 < sizeof(c->label);
                     i += 2) {
                    uint16_t ch = rd16(a + voff + i);
                    if (ch == 0) {
                        break;
                    }
                    c->label[n++] = (ch >= 32 && ch < 127) ? (char)ch : '?';
                }
                c->label[n] = 0;
            }
        }
        off += alen;
    }
    if (!out->has_data && !out->is_dir) {
        /* Files with no unnamed data are still valid (empty file). */
        out->data_size = 0;
    }
    return 0;
}

static int ntfs_read_record(ntfs_ctx_t *c, uint64_t recno, ntfs_file_t *out)
{
    if (recno >= c->mft_count) {
        return FINTE_ERR_NOENT;
    }
    uint64_t off = recno * c->record_size;
    if (ntfs_stream_read(c, &c->mft, off, c->rec, c->record_size) != 0) {
        return FINTE_ERR_IO;
    }
    if (ntfs_fixup(c->rec, c->record_size, "FILE") != 0) {
        return FINTE_ERR_IO;
    }
    uint16_t flags = rd16(c->rec + 0x16);
    if (!(flags & 0x1)) {
        return FINTE_ERR_NOENT;
    }
    int rc = ntfs_parse_attrs(c, c->rec, out);
    if (rc == 0) {
        out->recno = recno;
        out->seq = rd16(c->rec + 0x10);
    }
    return rc;
}

static int ntfs_raw_read(ntfs_ctx_t *c, uint64_t recno, uint8_t *rec)
{
    if (recno >= c->mft_count) {
        return FINTE_ERR_NOENT;
    }
    if (ntfs_stream_read(c, &c->mft, recno * c->record_size, rec,
                         c->record_size) != 0) {
        return FINTE_ERR_IO;
    }
    return ntfs_fixup(rec, c->record_size, "FILE") == 0 ? 0 : FINTE_ERR_IO;
}

static int ntfs_raw_write(ntfs_ctx_t *c, uint64_t recno, uint8_t *rec)
{
    if (recno >= c->mft_count) {
        return FINTE_ERR_NOENT;
    }
    uint8_t tmp[NTFS_MAX_RECORD];
    finte_memcpy(tmp, rec, c->record_size);
    if (ntfs_apply_fixup(tmp, c->record_size) != 0) {
        return FINTE_ERR_IO;
    }
    if (ntfs_stream_write(c, &c->mft, recno * c->record_size, tmp,
                          c->record_size) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int ntfs_attr_locate(uint8_t *rec, uint32_t type, uint8_t **attr,
                            uint32_t *alen)
{
    uint32_t used = rd32(rec + 0x18);
    uint32_t off = rd16(rec + 0x14);
    while (off + 16 <= used) {
        uint8_t *a = rec + off;
        uint32_t t = rd32(a);
        if (t == NTFS_ATTR_END) {
            break;
        }
        uint32_t len = rd32(a + 4);
        if (len < 16 || off + len > used) {
            return FINTE_ERR_IO;
        }
        if (t == type) {
            *attr = a;
            *alen = len;
            return 0;
        }
        off += len;
    }
    return FINTE_ERR_NOENT;
}

static int ntfs_load_mft_bitmap(ntfs_ctx_t *c)
{
    uint8_t rec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, 0, rec) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t *a = NULL;
    uint32_t alen = 0;
    if (ntfs_attr_locate(rec, NTFS_ATTR_BITMAP, &a, &alen) != 0) {
        return FINTE_ERR_IO;
    }
    if (!a[8]) {
        uint32_t vlen = rd32(a + 16);
        uint16_t voff = rd16(a + 20);
        if (voff + vlen > alen) {
            return FINTE_ERR_IO;
        }
        c->mft_bits_resident = 1;
        c->mft_bits_rec_off = (uint32_t)(a - rec) + voff;
        c->mft_bits_len = vlen > sizeof(c->mft_bits) ? sizeof(c->mft_bits)
                                                      : vlen;
        finte_memcpy(c->mft_bits, a + voff, c->mft_bits_len);
    } else {
        uint64_t dsize = rd64(a + 0x30);
        uint16_t roff = rd16(a + 0x20);
        if (roff >= alen ||
            ntfs_parse_runlist(c, a + roff, alen - roff,
                               &c->mft_bits_stream) != 0) {
            return FINTE_ERR_IO;
        }
        c->mft_bits_stream.size = dsize;
        c->mft_bits_len = dsize > sizeof(c->mft_bits)
                              ? sizeof(c->mft_bits)
                              : (uint32_t)dsize;
        if (c->mft_bits_len &&
            ntfs_stream_read(c, &c->mft_bits_stream, 0, c->mft_bits,
                             c->mft_bits_len) != 0) {
            return FINTE_ERR_IO;
        }
    }
    return 0;
}

static int ntfs_mft_set_bit(ntfs_ctx_t *c, uint64_t recno, int used)
{
    uint32_t byte = (uint32_t)(recno / 8);
    if (byte >= c->mft_bits_len) {
        return FINTE_ERR_LIMIT;
    }
    uint8_t v = c->mft_bits[byte];
    uint8_t mask = (uint8_t)(1u << (recno % 8));
    uint8_t next = used ? (uint8_t)(v | mask) : (uint8_t)(v & ~mask);
    if (next == v) {
        return 0;
    }
    c->mft_bits[byte] = next;
    if (c->mft_bits_resident) {
        uint8_t rec[NTFS_MAX_RECORD];
        if (ntfs_raw_read(c, 0, rec) != 0) {
            return FINTE_ERR_IO;
        }
        rec[c->mft_bits_rec_off + byte] = next;
        return ntfs_raw_write(c, 0, rec);
    }
    return ntfs_stream_write(c, &c->mft_bits_stream, byte, &next, 1);
}

static int ntfs_find_free_record(ntfs_ctx_t *c, uint64_t *out)
{
    uint64_t limit = c->mft_count;
    if (limit > (uint64_t)c->mft_bits_len * 8u) {
        limit = (uint64_t)c->mft_bits_len * 8u;
    }
    for (uint64_t i = 16; i < limit; i++) {
        if ((c->mft_bits[i / 8] & (1u << (i % 8))) == 0) {
            *out = i;
            return 0;
        }
    }
    return FINTE_ERR_LIMIT;
}

static char ntfs_fold(char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return (char)(ch - 'A' + 'a');
    }
    return ch;
}

static int ntfs_name_eq_ascii(const char *a, const char *b)
{
    while (*a && *b) {
        if (ntfs_fold(*a) != ntfs_fold(*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

typedef struct ntfs_ent {
    uint64_t ref;
    uint64_t real_size;
    uint32_t file_attr;
    int is_dir;
    int last;
    int has_sub;
    uint8_t name_len;
    char name[NTFS_MAX_NAME + 1];
} ntfs_ent_t;

static int ntfs_entry_parse(const uint8_t *e, uint32_t avail, ntfs_ent_t *out)
{
    if (avail < 16) {
        return -1;
    }
    uint16_t elen = rd16(e + 8);
    uint16_t klen = rd16(e + 10);
    uint16_t flags = rd16(e + 12);
    if (elen < 16 || elen > avail) {
        return -1;
    }
    finte_memset(out, 0, sizeof(*out));
    out->ref = rd64(e) & 0x0000FFFFFFFFFFFFull;
    out->last = (flags & 0x2) != 0;
    out->has_sub = (flags & 0x1) != 0;
    if (out->last || klen < 66 || (uint32_t)klen + 16 > elen) {
        return 0;
    }
    const uint8_t *k = e + 16;
    out->real_size = rd64(k + 48);
    out->file_attr = rd32(k + 56);
    out->is_dir = (out->file_attr & 0x10000000u) != 0;
    uint8_t nl = k[64];
    if (66u + (uint32_t)nl * 2u > klen) {
        return -1;
    }
    size_t o = 0;
    for (uint8_t i = 0; i < nl; i++) {
        uint16_t ch = rd16(k + 66 + i * 2);
        out->name[o++] = (ch >= 32 && ch < 127) ? (char)ch : '?';
    }
    out->name[o] = 0;
    out->name_len = (uint8_t)o;
    return 0;
}

typedef struct ntfs_seen {
    uint64_t refs[128];
    int count;
} ntfs_seen_t;

static int ntfs_scan_entries(const uint8_t *base, uint32_t avail,
                             const char *want, uint64_t *ref_out,
                             fdfs_dir_cb cb, void *cbctx, ntfs_seen_t *seen)
{
    uint32_t off = 0;
    while (off + 16 <= avail) {
        const uint8_t *e = base + off;
        ntfs_ent_t ent;
        if (ntfs_entry_parse(e, avail - off, &ent) != 0) {
            break;
        }
        uint16_t elen = rd16(e + 8);
        if (ent.last) {
            return want ? FINTE_ERR_NOENT : 0;
        }
        if (ent.name_len && ent.ref) {
            if (ent.name_len == 1 && ent.name[0] == '.') {
                off += elen;
                continue;
            }
            if (ent.name_len == 2 && ent.name[0] == '.' && ent.name[1] == '.') {
                off += elen;
                continue;
            }
            if (want) {
                if (ntfs_name_eq_ascii(ent.name, want)) {
                    *ref_out = ent.ref;
                    return 0;
                }
            } else if (cb) {
                int dup = 0;
                for (int i = 0; i < seen->count; i++) {
                    if (seen->refs[i] == ent.ref) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup && seen->count < 128) {
                    seen->refs[seen->count++] = ent.ref;
                    fdfs_stat_t st;
                    st.size = ent.real_size;
                    st.mode = ent.is_dir ? FDISK_MODE_DIR : FDISK_MODE_FILE;
                    st.perm = ent.is_dir ? 0755u : 0644u;
                    st.uid = 0;
                    st.gid = 0;
                    st.mtime = 0;
                    cb(cbctx, ent.name, &st);
                }
            }
        }
        off += elen;
    }
    return want ? FINTE_ERR_NOENT : 0;
}

static int ntfs_dir_scan(ntfs_ctx_t *c, ntfs_file_t *dir, const char *want,
                         uint64_t *ref_out, fdfs_dir_cb cb, void *cbctx,
                         ntfs_seen_t *seen)
{
    if (!dir->is_dir || !dir->has_index) {
        return FINTE_ERR_TYPE;
    }
    const uint8_t *v = dir->index_root;
    uint32_t vlen = dir->index_root_len;
    if (vlen < 32 || dir->index_block_size < 512 ||
        dir->index_block_size > NTFS_MAX_INDEX) {
        return FINTE_ERR_IO;
    }
    uint32_t ibs = dir->index_block_size;
    uint32_t eoff = rd32(v + 16);
    uint32_t esize = rd32(v + 20);
    if (16u + eoff > vlen) {
        return FINTE_ERR_IO;
    }
    uint32_t avail = vlen - (16u + eoff);
    if (esize < avail) {
        avail = esize;
    }
    int rc = ntfs_scan_entries(v + 16 + eoff, avail, want, ref_out,
                               cb, cbctx, seen);
    if (want && rc == 0) {
        return 0;
    }
    if (rc != 0 && rc != FINTE_ERR_NOENT) {
        return rc;
    }

    if (dir->has_index_alloc && dir->index_alloc.size) {
        uint64_t blocks = (dir->index_alloc.size + ibs - 1) / ibs;
        if (blocks > 32768) {
            return FINTE_ERR_IO;
        }
        for (uint64_t b = 0; b < blocks; b++) {
            if (ntfs_stream_read(c, &dir->index_alloc, b * ibs,
                                 c->idx, ibs) != 0) {
                return FINTE_ERR_IO;
            }
            if (finte_memcmp(c->idx, "INDX", 4) != 0) {
                continue;
            }
            if (ntfs_fixup(c->idx, ibs, "INDX") != 0) {
                continue;
            }
            uint32_t boff = rd32(c->idx + 24);
            uint32_t bsize = rd32(c->idx + 28);
            if (24u + boff > ibs) {
                continue;
            }
            uint32_t bavail = ibs - (24u + boff);
            if (bsize < bavail) {
                bavail = bsize;
            }
            rc = ntfs_scan_entries(c->idx + 24 + boff, bavail, want,
                                   ref_out, cb, cbctx, seen);
            if (want && rc == 0) {
                return 0;
            }
            if (rc != 0 && rc != FINTE_ERR_NOENT) {
                return rc;
            }
        }
    }
    return want ? FINTE_ERR_NOENT : 0;
}

static int ntfs_lookup(ntfs_ctx_t *c, uint64_t dir_rec, const char *name,
                       uint64_t *ref)
{
    ntfs_file_t dir;
    int rc = ntfs_read_record(c, dir_rec, &dir);
    if (rc != 0) {
        return rc;
    }
    return ntfs_dir_scan(c, &dir, name, ref, NULL, NULL, NULL);
}

static int ntfs_resolve(ntfs_ctx_t *c, const char *rel, ntfs_file_t *out)
{
    uint64_t cur = NTFS_MFT_ROOT;
    const char *p = rel;
    char name[256];
    for (;;) {
        int more = fdfs_split_next(&p, name, sizeof(name));
        if (more < 0) {
            return more;
        }
        if (more == 0) {
            break;
        }
        if (finte_strcmp(name, ".") == 0) {
            continue;
        }
        if (finte_strcmp(name, "..") == 0) {
            return FINTE_ERR_NOENT;
        }
        uint64_t ref = 0;
        int rc = ntfs_lookup(c, cur, name, &ref);
        if (rc != 0) {
            return rc;
        }
        cur = ref;
    }
    return ntfs_read_record(c, cur, out);
}

static void ntfs_move(uint8_t *dst, const uint8_t *src, size_t len)
{
    if (dst < src) {
        for (size_t i = 0; i < len; i++) {
            dst[i] = src[i];
        }
    } else {
        for (size_t i = len; i > 0; i--) {
            dst[i - 1] = src[i - 1];
        }
    }
}

static int ntfs_key_name_cmp(const uint8_t *a, const uint8_t *b)
{
    uint8_t la = a[64];
    uint8_t lb = b[64];
    uint8_t n = la < lb ? la : lb;
    for (uint8_t i = 0; i < n; i++) {
        uint16_t ca = rd16(a + 66 + (uint32_t)i * 2);
        uint16_t cb = rd16(b + 66 + (uint32_t)i * 2);
        if (ca >= 'A' && ca <= 'Z') {
            ca = (uint16_t)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (uint16_t)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return ca < cb ? -1 : 1;
        }
    }
    return la == lb ? 0 : (la < lb ? -1 : 1);
}

static int ntfs_key_eq_ascii(const uint8_t *k, const char *name)
{
    uint8_t n = k[64];
    for (uint8_t i = 0; i < n; i++) {
        char ch = name[i];
        if (!ch) {
            return 0;
        }
        if (ch >= 'A' && ch <= 'Z') {
            ch = (char)(ch - 'A' + 'a');
        }
        uint16_t c = rd16(k + 66 + (uint32_t)i * 2);
        if (c >= 'A' && c <= 'Z') {
            c = (uint16_t)(c - 'A' + 'a');
        }
        if (c != (uint8_t)ch) {
            return 0;
        }
    }
    return name[n] == 0;
}

static int ntfs_idx_scan_buf(const uint8_t *hdr, uint32_t cap,
                             const char *want, uint32_t *off_out,
                             uint32_t *len_out, uint8_t *key_out,
                             uint32_t *klen_out)
{
    if (cap < 16) {
        return FINTE_ERR_IO;
    }
    uint32_t entries = rd32(hdr);
    uint32_t used = rd32(hdr + 4);
    uint32_t alloc = rd32(hdr + 8);
    if (entries > used || used > alloc || alloc > cap) {
        return FINTE_ERR_IO;
    }
    uint32_t off = entries;
    while (off + 16 <= used) {
        const uint8_t *e = hdr + off;
        uint16_t elen = rd16(e + 8);
        uint16_t klen = rd16(e + 10);
        uint16_t flags = rd16(e + 12);
        if (elen < 16 || off + elen > used) {
            return FINTE_ERR_IO;
        }
        if (flags & 0x2) {
            return FINTE_ERR_NOENT;
        }
        if (klen >= 66 && 16u + klen <= elen &&
            ntfs_key_eq_ascii(e + 16, want)) {
            *off_out = off;
            *len_out = elen;
            if (key_out && klen_out) {
                finte_memcpy(key_out, e + 16, klen);
                *klen_out = klen;
            }
            return 0;
        }
        off += elen;
    }
    return FINTE_ERR_NOENT;
}

static int ntfs_idx_insert_buf(uint8_t *hdr, uint32_t cap, uint64_t ref,
                               const uint8_t *key, uint32_t klen)
{
    if (cap < 16 || klen < 66) {
        return FINTE_ERR_IO;
    }
    uint32_t entries = rd32(hdr);
    uint32_t used = rd32(hdr + 4);
    uint32_t alloc = rd32(hdr + 8);
    uint32_t elen = align8(16 + klen);
    if (entries > used || used > alloc || alloc > cap ||
        entries + used + elen > alloc) {
        return FINTE_ERR_LIMIT;
    }
    uint32_t off = entries;
    while (off + 16 <= used) {
        const uint8_t *e = hdr + off;
        uint16_t len = rd16(e + 8);
        uint16_t eklen = rd16(e + 10);
        uint16_t eflags = rd16(e + 12);
        if (len < 16 || off + len > used) {
            return FINTE_ERR_IO;
        }
        if (eflags & 0x2) {
            break;
        }
        if (eklen < 66 || 16u + eklen > len) {
            return FINTE_ERR_IO;
        }
        if (ntfs_key_name_cmp(e + 16, key) > 0) {
            break;
        }
        off += len;
    }
    ntfs_move(hdr + off + elen, hdr + off, used - off);
    finte_memset(hdr + off, 0, elen);
    wr64(hdr + off, ref);
    wr16(hdr + off + 8, (uint16_t)elen);
    wr16(hdr + off + 10, (uint16_t)klen);
    wr16(hdr + off + 12, 0);
    finte_memcpy(hdr + off + 16, key, klen);
    wr32(hdr + 4, used + elen);
    return 0;
}

static int ntfs_idx_remove_buf(uint8_t *hdr, uint32_t cap, uint32_t off,
                               uint32_t elen)
{
    uint32_t used = rd32(hdr + 4);
    if (cap < 16 || off < rd32(hdr) || off + elen > used) {
        return FINTE_ERR_IO;
    }
    ntfs_move(hdr + off, hdr + off + elen, used - off - elen);
    wr32(hdr + 4, used - elen);
    return 0;
}

static int ntfs_dir_root_write(ntfs_ctx_t *c, uint64_t dir_rec,
                               ntfs_file_t *dir)
{
    uint8_t rec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, dir_rec, rec) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t *a = NULL;
    uint32_t alen = 0;
    if (ntfs_attr_locate(rec, NTFS_ATTR_INDEX_ROOT, &a, &alen) != 0) {
        return FINTE_ERR_IO;
    }
    uint32_t vlen = rd32(a + 16);
    uint16_t voff = rd16(a + 20);
    if (vlen != dir->index_root_len ||
        (uint32_t)voff + vlen > alen) {
        return FINTE_ERR_IO;
    }
    finte_memcpy(a + voff, dir->index_root, vlen);
    return ntfs_raw_write(c, dir_rec, rec);
}

typedef struct ntfs_idx_loc {
    int in_root;
    uint32_t block;
    uint32_t off;
    uint32_t len;
} ntfs_idx_loc_t;

static int ntfs_idx_find(ntfs_ctx_t *c, ntfs_file_t *dir, uint64_t dir_rec,
                         const char *name, ntfs_idx_loc_t *loc,
                         uint8_t *key, uint32_t *klen)
{
    (void)dir_rec;
    if (!dir->has_index) {
        return FINTE_ERR_NOENT;
    }
    uint32_t off = 0, len = 0, k = 0;
    if (dir->index_root_len > 16 &&
        ntfs_idx_scan_buf(dir->index_root + 16, dir->index_root_len - 16,
                          name, &off, &len, key, &k) == 0) {
        loc->in_root = 1;
        loc->block = 0;
        loc->off = off;
        loc->len = len;
        if (klen) {
            *klen = k;
        }
        return 0;
    }
    if (!dir->has_index_alloc || !dir->index_alloc.size) {
        return FINTE_ERR_NOENT;
    }
    uint32_t ibs = dir->index_block_size;
    uint64_t blocks = (dir->index_alloc.size + ibs - 1) / ibs;
    for (uint64_t b = 0; b < blocks; b++) {
        if (ntfs_stream_read(c, &dir->index_alloc, b * ibs, c->idx,
                             ibs) != 0) {
            return FINTE_ERR_IO;
        }
        if (finte_memcmp(c->idx, "INDX", 4) != 0 ||
            ntfs_fixup(c->idx, ibs, "INDX") != 0) {
            continue;
        }
        if (ntfs_idx_scan_buf(c->idx + 24, ibs - 24, name, &off, &len,
                              key, &k) == 0) {
            loc->in_root = 0;
            loc->block = (uint32_t)b;
            loc->off = off;
            loc->len = len;
            if (klen) {
                *klen = k;
            }
            return 0;
        }
    }
    return FINTE_ERR_NOENT;
}

static int ntfs_dir_grow(ntfs_ctx_t *c, ntfs_file_t *dir, uint64_t dir_rec,
                         uint64_t ref, const uint8_t *key, uint32_t klen);

static int ntfs_idx_insert(ntfs_ctx_t *c, ntfs_file_t *dir, uint64_t dir_rec,
                           uint64_t ref, const uint8_t *key, uint32_t klen)
{
    if (dir->index_root_len > 16 &&
        ntfs_idx_insert_buf(dir->index_root + 16, dir->index_root_len - 16,
                            ref, key, klen) == 0) {
        return ntfs_dir_root_write(c, dir_rec, dir);
    }
    if (!dir->has_index_alloc || !dir->index_alloc.size) {
        return ntfs_dir_grow(c, dir, dir_rec, ref, key, klen);
    }
    uint32_t ibs = dir->index_block_size;
    uint64_t blocks = (dir->index_alloc.size + ibs - 1) / ibs;
    for (uint64_t b = 0; b < blocks; b++) {
        if (ntfs_stream_read(c, &dir->index_alloc, b * ibs, c->idx,
                             ibs) != 0) {
            return FINTE_ERR_IO;
        }
        if (finte_memcmp(c->idx, "INDX", 4) != 0 ||
            ntfs_fixup(c->idx, ibs, "INDX") != 0) {
            continue;
        }
        if (ntfs_idx_insert_buf(c->idx + 24, ibs - 24, ref, key, klen) == 0) {
            if (ntfs_apply_fixup(c->idx, ibs) != 0 ||
                ntfs_stream_write(c, &dir->index_alloc, b * ibs, c->idx,
                                  ibs) != 0) {
                return FINTE_ERR_IO;
            }
            return 0;
        }
    }
    return FINTE_ERR_LIMIT;
}

static int ntfs_idx_remove(ntfs_ctx_t *c, ntfs_file_t *dir, uint64_t dir_rec,
                           const ntfs_idx_loc_t *loc)
{
    if (loc->in_root) {
        if (ntfs_idx_remove_buf(dir->index_root + 16,
                                dir->index_root_len - 16, loc->off,
                                loc->len) != 0) {
            return FINTE_ERR_IO;
        }
        return ntfs_dir_root_write(c, dir_rec, dir);
    }
    uint32_t ibs = dir->index_block_size;
    if (ntfs_stream_read(c, &dir->index_alloc,
                         (uint64_t)loc->block * ibs, c->idx, ibs) != 0 ||
        finte_memcmp(c->idx, "INDX", 4) != 0 ||
        ntfs_fixup(c->idx, ibs, "INDX") != 0 ||
        ntfs_idx_remove_buf(c->idx + 24, ibs - 24, loc->off, loc->len) != 0 ||
        ntfs_apply_fixup(c->idx, ibs) != 0) {
        return FINTE_ERR_IO;
    }
    return ntfs_stream_write(c, &dir->index_alloc,
                             (uint64_t)loc->block * ibs, c->idx, ibs) == 0
               ? 0
               : FINTE_ERR_IO;
}

static int ntfs_idx_update_size(ntfs_ctx_t *c, ntfs_file_t *dir,
                                uint64_t dir_rec, const char *name,
                                uint64_t alloc, uint64_t size)
{
    ntfs_idx_loc_t loc;
    if (ntfs_idx_find(c, dir, dir_rec, name, &loc, NULL, NULL) != 0) {
        return FINTE_ERR_NOENT;
    }
    if (loc.in_root) {
        uint8_t *key = dir->index_root + 16 + loc.off + 16;
        wr64(key + 40, alloc);
        wr64(key + 48, size);
        return ntfs_dir_root_write(c, dir_rec, dir);
    }
    uint32_t ibs = dir->index_block_size;
    if (ntfs_stream_read(c, &dir->index_alloc,
                         (uint64_t)loc.block * ibs, c->idx, ibs) != 0 ||
        ntfs_fixup(c->idx, ibs, "INDX") != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t *key = c->idx + 24 + loc.off + 16;
    wr64(key + 40, alloc);
    wr64(key + 48, size);
    if (ntfs_apply_fixup(c->idx, ibs) != 0) {
        return FINTE_ERR_IO;
    }
    return ntfs_stream_write(c, &dir->index_alloc,
                             (uint64_t)loc.block * ibs, c->idx, ibs) == 0
               ? 0
               : FINTE_ERR_IO;
}

static int ntfs_parent_of(ntfs_ctx_t *c, const char *rel, ntfs_file_t *dir,
                          char *leaf, size_t leaf_len)
{
    const char *last = NULL;
    for (const char *p = rel; *p; p++) {
        if (*p == '/') {
            last = p;
        }
    }
    const char *name = rel;
    if (last) {
        size_t n = (size_t)(last - rel);
        if (n == 0 || n >= leaf_len) {
            return FINTE_ERR_INVAL;
        }
        char parent[512];
        if (n >= sizeof(parent)) {
            return FINTE_ERR_INVAL;
        }
        finte_memcpy(parent, rel, n);
        parent[n] = 0;
        int rc = ntfs_resolve(c, parent, dir);
        if (rc != 0) {
            return rc;
        }
        name = last + 1;
    } else if (ntfs_read_record(c, NTFS_MFT_ROOT, dir) != 0) {
        return FINTE_ERR_IO;
    }
    size_t n = finte_strlen(name);
    if (n == 0 || n >= leaf_len || n > NTFS_MAX_NAME) {
        return FINTE_ERR_INVAL;
    }
    finte_memcpy(leaf, name, n + 1);
    return 0;
}

static uint32_t ntfs_build_fn(uint8_t *fn, uint64_t parent, const char *name,
                              uint64_t size)
{
    finte_memset(fn, 0, 66 + NTFS_MAX_NAME * 2);
    wr64(fn, parent);
    wr64(fn + 40, 0);
    wr64(fn + 48, size);
    wr32(fn + 56, 0x20); /* archive */
    uint8_t n = (uint8_t)finte_strlen(name);
    fn[64] = n;
    fn[65] = 1; /* Win32 namespace */
    for (uint8_t i = 0; i < n; i++) {
        wr16(fn + 66 + (uint32_t)i * 2, (uint16_t)(uint8_t)name[i]);
    }
    return 66u + (uint32_t)n * 2u;
}

static uint32_t ntfs_put_attr_cap(uint8_t *rec, uint32_t off, uint32_t type,
                                  uint16_t attr_id, const uint8_t *val,
                                  uint32_t vlen, uint32_t cap)
{
    if (cap < vlen) {
        cap = vlen;
    }
    uint32_t len = align8(24 + cap);
    uint8_t *a = rec + off;
    finte_memset(a, 0, len);
    wr32(a, type);
    wr32(a + 4, len);
    a[8] = 0;
    a[9] = 0;
    wr16(a + 10, 0);
    wr16(a + 12, 0);
    wr16(a + 14, attr_id);
    wr32(a + 16, vlen);
    wr16(a + 20, 24);
    a[22] = (type == NTFS_ATTR_FILE_NAME) ? 1 : 0;
    a[23] = 0;
    if (vlen) {
        finte_memcpy(a + 24, val, vlen);
    }
    return len;
}

static uint32_t ntfs_put_attr(uint8_t *rec, uint32_t off, uint32_t type,
                              uint16_t attr_id, const uint8_t *val,
                              uint32_t vlen)
{
    return ntfs_put_attr_cap(rec, off, type, attr_id, val, vlen, vlen);
}

static int ntfs_make_record(ntfs_ctx_t *c, uint64_t recno, uint16_t seq,
                            uint64_t parent, const char *name,
                            const uint8_t *si, uint32_t si_len,
                            const uint8_t *data, uint32_t data_len,
                            uint8_t *rec)
{
    finte_memset(rec, 0, NTFS_MAX_RECORD);
    finte_memcpy(rec, "FILE", 4);
    wr16(rec + 4, 0x30);
    wr16(rec + 6, (uint16_t)(c->record_size / 512 + 1));
    wr16(rec + 0x10, seq);
    wr16(rec + 0x12, 1);
    wr16(rec + 0x14, 0x38);
    wr16(rec + 0x16, 1);
    wr32(rec + 0x1c, c->record_size);
    wr16(rec + 0x28, 4);
    wr32(rec + 0x2c, (uint32_t)recno);
    wr16(rec + 0x30, 1); /* update sequence number */

    uint8_t si_default[48];
    finte_memset(si_default, 0, sizeof(si_default));
    wr32(si_default + 32, 0x20);
    if (!si || si_len < 48) {
        si = si_default;
        si_len = sizeof(si_default);
    }
    uint8_t fn[66 + NTFS_MAX_NAME * 2];
    uint32_t fn_len = ntfs_build_fn(fn, parent, name, data_len);

    uint32_t fixed = 0x38 + align8(24 + si_len) +
                     align8(24 + fn_len) + 24u + 8u;
    uint32_t data_cap = fixed < c->record_size
                            ? c->record_size - fixed
                            : 0;
    if (data_cap > 768) {
        data_cap = 768;
    }
    if (data_len > data_cap) {
        return FINTE_ERR_LIMIT;
    }

    uint32_t off = 0x38;
    off += ntfs_put_attr(rec, off, NTFS_ATTR_STANDARD, 0, si, si_len);
    off += ntfs_put_attr(rec, off, NTFS_ATTR_FILE_NAME, 3, fn, fn_len);
    off += ntfs_put_attr_cap(rec, off, NTFS_ATTR_DATA, 2, data, data_len,
                             data_cap);
    wr32(rec + off, NTFS_ATTR_END);
    off += 8;
    if (off > c->record_size) {
        return FINTE_ERR_LIMIT;
    }
    wr32(rec + 0x18, off);
    return 0;
}

static int ntfs_vb_test(ntfs_ctx_t *c, uint64_t cluster)
{
    if (!c->has_vol_bitmap || cluster >= c->total_clusters) {
        return -1;
    }
    uint64_t byte = cluster / 8;
    uint8_t v;
    if (byte < c->vol_bitmap_cache_len) {
        v = c->vol_bitmap_cache[byte];
    } else {
        if (byte >= c->vol_bitmap_size ||
            ntfs_stream_read(c, &c->vol_bitmap, byte, &v, 1) != 0) {
            return -1;
        }
    }
    return (v >> (cluster % 8)) & 1;
}

static int ntfs_vb_set(ntfs_ctx_t *c, uint64_t cluster, int used)
{
    if (!c->has_vol_bitmap || cluster >= c->total_clusters) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t byte = cluster / 8;
    uint8_t v;
    if (byte < c->vol_bitmap_cache_len) {
        v = c->vol_bitmap_cache[byte];
    } else if (byte < c->vol_bitmap_size &&
               ntfs_stream_read(c, &c->vol_bitmap, byte, &v, 1) == 0) {
        /* loaded below */
    } else {
        return FINTE_ERR_IO;
    }
    uint8_t mask = (uint8_t)(1u << (cluster % 8));
    uint8_t next = used ? (uint8_t)(v | mask) : (uint8_t)(v & ~mask);
    if (byte < c->vol_bitmap_cache_len) {
        c->vol_bitmap_cache[byte] = next;
    }
    if (ntfs_stream_write(c, &c->vol_bitmap, byte, &next, 1) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int ntfs_zero_clusters(ntfs_ctx_t *c, uint64_t lcn, uint64_t count)
{
    uint8_t zero[512];
    finte_memset(zero, 0, sizeof(zero));
    for (uint64_t cl = 0; cl < count; cl++) {
        for (uint32_t off = 0; off < c->cluster_size; off += 512) {
            uint32_t n = c->cluster_size - off;
            if (n > 512) {
                n = 512;
            }
            if (fdfs_write_bytes(c->fs,
                                 (lcn + cl) * c->cluster_size + off,
                                 zero, n) != 0) {
                return FINTE_ERR_IO;
            }
        }
    }
    return 0;
}

typedef struct ntfs_alloc {
    ntfs_run_t runs[NTFS_MAX_RUNS];
    int count;
    uint64_t clusters;
} ntfs_alloc_t;

static void ntfs_free_alloc(ntfs_ctx_t *c, ntfs_alloc_t *a)
{
    for (int i = 0; i < a->count; i++) {
        for (uint64_t cl = 0; cl < a->runs[i].clusters; cl++) {
            ntfs_vb_set(c, a->runs[i].lcn + cl, 0);
        }
    }
}

static int ntfs_alloc_runs(ntfs_ctx_t *c, uint64_t need, uint32_t headroom,
                           ntfs_alloc_t *a)
{
    finte_memset(a, 0, sizeof(*a));
    if (need == 0) {
        return 0;
    }
    if (!c->has_vol_bitmap || need > c->total_clusters) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t total = 0;
    uint64_t start = 0, run = 0;
    for (uint64_t cl = 0; cl < c->total_clusters && total < need; cl++) {
        int used = ntfs_vb_test(c, cl);
        if (used < 0) {
            return FINTE_ERR_IO;
        }
        if (!used) {
            if (run == 0) {
                start = cl;
            }
            run++;
            total++;
        } else if (run) {
            if (a->count >= NTFS_MAX_RUNS) {
                return FINTE_ERR_LIMIT;
            }
            a->runs[a->count].lcn = start;
            a->runs[a->count].clusters = (uint32_t)run;
            a->count++;
            run = 0;
        }
    }
    if (run) {
        if (a->count >= NTFS_MAX_RUNS) {
            return FINTE_ERR_LIMIT;
        }
        a->runs[a->count].lcn = start;
        a->runs[a->count].clusters = (uint32_t)run;
        a->count++;
    }
    if (total < need) {
        return FINTE_ERR_LIMIT;
    }
    while (headroom && a->count) {
        ntfs_run_t *last = &a->runs[a->count - 1];
        uint64_t next = last->lcn + last->clusters;
        if (next >= c->total_clusters || ntfs_vb_test(c, next) != 0) {
            break;
        }
        last->clusters++;
        total++;
        headroom--;
    }
    a->clusters = total;
    uint64_t vcn = 0;
    for (int i = 0; i < a->count; i++) {
        a->runs[i].vcn = vcn;
        a->runs[i].sparse = 0;
        vcn += a->runs[i].clusters;
    }
    for (int i = 0; i < a->count; i++) {
        for (uint64_t cl = 0; cl < a->runs[i].clusters; cl++) {
            if (ntfs_vb_set(c, a->runs[i].lcn + cl, 1) != 0) {
                ntfs_free_alloc(c, a);
                return FINTE_ERR_IO;
            }
        }
    }
    for (int i = 0; i < a->count; i++) {
        if (ntfs_zero_clusters(c, a->runs[i].lcn,
                               a->runs[i].clusters) != 0) {
            ntfs_free_alloc(c, a);
            return FINTE_ERR_IO;
        }
    }
    return 0;
}

static int ntfs_free_stream(ntfs_ctx_t *c, const ntfs_stream_t *s)
{
    for (int i = 0; i < s->count; i++) {
        const ntfs_run_t *r = &s->runs[i];
        if (r->sparse) {
            continue;
        }
        for (uint64_t cl = 0; cl < r->clusters; cl++) {
            if (ntfs_vb_set(c, r->lcn + cl, 0) != 0) {
                return FINTE_ERR_IO;
            }
        }
    }
    return 0;
}

static uint32_t ntfs_put_run(uint8_t *p, uint64_t len, int64_t delta)
{
    uint8_t lb[8];
    uint8_t db[8];
    int ls = 0, ds = 0;
    uint64_t l = len;
    do {
        lb[ls++] = (uint8_t)l;
        l >>= 8;
    } while (l);
    for (int n = 1; n <= 8; n++) {
        int64_t lo = -(1ll << (n * 8 - 1));
        int64_t hi = (1ll << (n * 8 - 1)) - 1;
        if (delta >= lo && delta <= hi) {
            ds = n;
            break;
        }
    }
    if (ds == 0) {
        ds = 8;
    }
    for (int i = 0; i < ds; i++) {
        db[i] = (uint8_t)((uint64_t)delta >> (8 * i));
    }
    p[0] = (uint8_t)((ds << 4) | ls);
    for (int i = 0; i < ls; i++) {
        p[1 + i] = lb[i];
    }
    for (int i = 0; i < ds; i++) {
        p[1 + ls + i] = db[i];
    }
    return (uint32_t)(1 + ls + ds);
}

static uint32_t ntfs_put_runlist(const ntfs_run_t *runs, int count,
                                 uint8_t *out, uint32_t cap)
{
    int64_t prev = 0;
    uint32_t at = 0;
    for (int i = 0; i < count; i++) {
        if (at + 17 >= cap) {
            return 0;
        }
        int64_t delta = (int64_t)runs[i].lcn - prev;
        at += ntfs_put_run(out + at, runs[i].clusters, delta);
        prev = (int64_t)runs[i].lcn;
    }
    if (at + 1 > cap) {
        return 0;
    }
    out[at++] = 0;
    return at;
}

static int ntfs_make_ni_record(ntfs_ctx_t *c, uint64_t recno, uint16_t seq,
                               uint64_t parent, const char *name,
                               const uint8_t *si, uint32_t si_len,
                               const ntfs_run_t *runs, int run_count,
                               uint64_t clusters, uint64_t size,
                               uint8_t *rec)
{
    finte_memset(rec, 0, NTFS_MAX_RECORD);
    finte_memcpy(rec, "FILE", 4);
    wr16(rec + 4, 0x30);
    wr16(rec + 6, (uint16_t)(c->record_size / 512 + 1));
    wr16(rec + 0x10, seq);
    wr16(rec + 0x12, 1);
    wr16(rec + 0x14, 0x38);
    wr16(rec + 0x16, 1);
    wr32(rec + 0x1c, c->record_size);
    wr16(rec + 0x28, 4);
    wr32(rec + 0x2c, (uint32_t)recno);
    wr16(rec + 0x30, 1);

    uint8_t si_default[48];
    finte_memset(si_default, 0, sizeof(si_default));
    wr32(si_default + 32, 0x20);
    if (!si || si_len < 48) {
        si = si_default;
        si_len = sizeof(si_default);
    }
    uint8_t fn[66 + NTFS_MAX_NAME * 2];
    uint32_t fn_len = ntfs_build_fn(fn, parent, name, size);
    wr64(fn + 40, clusters * c->cluster_size);

    if (run_count <= 0 || clusters == 0) {
        return FINTE_ERR_IO;
    }
    uint8_t rl[768];
    uint32_t rlen = ntfs_put_runlist(runs, run_count, rl, sizeof(rl));
    if (rlen == 0) {
        return FINTE_ERR_LIMIT;
    }

    uint32_t fixed = 0x38 + align8(24 + si_len) +
                     align8(24 + fn_len) + align8(64 + rlen) + 8u;
    if (fixed > c->record_size) {
        return FINTE_ERR_LIMIT;
    }
    uint32_t off = 0x38;
    off += ntfs_put_attr(rec, off, NTFS_ATTR_STANDARD, 0, si, si_len);
    off += ntfs_put_attr(rec, off, NTFS_ATTR_FILE_NAME, 3, fn, fn_len);
    uint32_t dlen = align8(64 + rlen);
    uint8_t *a = rec + off;
    finte_memset(a, 0, dlen);
    wr32(a, NTFS_ATTR_DATA);
    wr32(a + 4, dlen);
    a[8] = 1;
    a[9] = 0;
    wr16(a + 10, 0);
    wr16(a + 12, 0);
    wr16(a + 14, 2);
    wr64(a + 16, 0);
    wr64(a + 24, clusters - 1);
    wr16(a + 32, 64);
    wr16(a + 34, 0);
    wr64(a + 40, clusters * c->cluster_size);
    wr64(a + 48, size);
    wr64(a + 56, size);
    finte_memcpy(a + 64, rl, rlen);
    off += dlen;
    wr32(rec + off, NTFS_ATTR_END);
    off += 8;
    if (off > c->record_size) {
        return FINTE_ERR_LIMIT;
    }
    wr32(rec + 0x18, off);
    return 0;
}

static uint32_t ntfs_put_attr_named(uint8_t *rec, uint32_t off,
                                    uint32_t type, uint16_t id,
                                    const uint8_t *name, uint8_t nlen,
                                    const uint8_t *val, uint32_t vlen,
                                    uint32_t cap)
{
    if (cap < vlen) {
        cap = vlen;
    }
    uint32_t nb = (uint32_t)nlen * 2u;
    uint32_t voff = 24u + nb;
    uint32_t len = align8(voff + cap);
    uint8_t *a = rec + off;
    finte_memset(a, 0, len);
    wr32(a, type);
    wr32(a + 4, len);
    a[8] = 0;
    a[9] = nlen;
    wr16(a + 10, 24);
    wr16(a + 12, 0);
    wr16(a + 14, id);
    wr32(a + 16, vlen);
    wr16(a + 20, (uint16_t)voff);
    if (nb) {
        finte_memcpy(a + 24, name, nb);
    }
    if (vlen) {
        finte_memcpy(a + voff, val, vlen);
    }
    return len;
}

static uint32_t ntfs_build_index_root(uint8_t *v, uint32_t cap)
{
    if (cap < 48) {
        return 0;
    }
    finte_memset(v, 0, cap);
    wr32(v + 0, NTFS_ATTR_FILE_NAME);
    wr32(v + 4, 1);
    wr32(v + 8, 4096);
    v[12] = 1;
    wr32(v + 16, 16);
    wr32(v + 20, 32);
    wr32(v + 24, cap - 16);
    wr16(v + 32 + 8, 16);
    wr16(v + 32 + 12, 2);
    return cap;
}

static int ntfs_make_dir_record(ntfs_ctx_t *c, uint64_t recno, uint16_t seq,
                                uint64_t parent, const char *name,
                                uint8_t *rec)
{
    static const uint8_t i30[8] = { '$', 0, 'I', 0, '3', 0, '0', 0 };
    finte_memset(rec, 0, NTFS_MAX_RECORD);
    finte_memcpy(rec, "FILE", 4);
    wr16(rec + 4, 0x30);
    wr16(rec + 6, (uint16_t)(c->record_size / 512 + 1));
    wr16(rec + 0x10, seq);
    wr16(rec + 0x12, 1);
    wr16(rec + 0x14, 0x38);
    wr16(rec + 0x16, 3);
    wr32(rec + 0x1c, c->record_size);
    wr16(rec + 0x28, 5);
    wr32(rec + 0x2c, (uint32_t)recno);
    wr16(rec + 0x30, 1);

    uint8_t si[48];
    finte_memset(si, 0, sizeof(si));
    wr32(si + 32, 0x20);
    uint8_t fn[66 + NTFS_MAX_NAME * 2];
    uint32_t fn_len = ntfs_build_fn(fn, parent, name, 0);
    wr32(fn + 56, 0x10000020);
    uint8_t root[512];
    uint32_t root_len = ntfs_build_index_root(root, sizeof(root));

    uint32_t off = 0x38;
    off += ntfs_put_attr(rec, off, NTFS_ATTR_STANDARD, 0, si, sizeof(si));
    off += ntfs_put_attr(rec, off, NTFS_ATTR_FILE_NAME, 3, fn, fn_len);
    off += ntfs_put_attr_named(rec, off, NTFS_ATTR_INDEX_ROOT, 4, i30, 4,
                               root, root_len, root_len);
    wr32(rec + off, NTFS_ATTR_END);
    off += 8;
    if (off > c->record_size) {
        return FINTE_ERR_LIMIT;
    }
    wr32(rec + 0x18, off);
    return 0;
}

static int ntfs_make_grown_dir_record(ntfs_ctx_t *c, uint8_t *oldrec,
                                      uint64_t lcn, uint64_t clusters,
                                      uint8_t *rec)
{
    static const uint8_t i30[8] = { '$', 0, 'I', 0, '3', 0, '0', 0 };
    finte_memset(rec, 0, NTFS_MAX_RECORD);
    finte_memcpy(rec, oldrec, 0x38);
    wr16(rec + 0x16, (uint16_t)(rd16(oldrec + 0x16) | 3u));
    wr32(rec + 0x1c, c->record_size);
    wr16(rec + 0x28, 7);
    uint32_t off = 0x38;
    uint32_t aoff = rd16(oldrec + 0x14);
    uint32_t used = rd32(oldrec + 0x18);
    while (aoff + 16 <= used) {
        uint8_t *x = oldrec + aoff;
        uint32_t t = rd32(x);
        uint32_t l = rd32(x + 4);
        if (t == NTFS_ATTR_END || l < 16 || aoff + l > used) {
            break;
        }
        if (t != NTFS_ATTR_INDEX_ROOT && t != NTFS_ATTR_INDEX_ALLOC &&
            t != NTFS_ATTR_BITMAP) {
            if (off + l > c->record_size) {
                return FINTE_ERR_LIMIT;
            }
            finte_memcpy(rec + off, x, l);
            off += l;
        }
        aoff += l;
    }

    uint8_t root[56];
    finte_memset(root, 0, sizeof(root));
    wr32(root + 0, NTFS_ATTR_FILE_NAME);
    wr32(root + 4, 1);
    wr32(root + 8, 4096);
    root[12] = 1;
    wr32(root + 16, 16);
    wr32(root + 20, 40);
    wr32(root + 24, 40);
    root[16 + 12] = 1; /* index has an allocation block */
    wr16(root + 32 + 8, 24);
    wr16(root + 32 + 12, 3); /* END | child node */
    off += ntfs_put_attr_named(rec, off, NTFS_ATTR_INDEX_ROOT, 4, i30, 4,
                               root, sizeof(root), sizeof(root));

    uint8_t rl[16];
    uint32_t rlen = ntfs_put_run(rl, clusters, (int64_t)lcn);
    rl[rlen++] = 0;
    uint32_t nb = 8;
    uint32_t roff = 64u + nb;
    uint32_t dlen = align8(roff + rlen);
    uint8_t *a = rec + off;
    finte_memset(a, 0, dlen);
    wr32(a, NTFS_ATTR_INDEX_ALLOC);
    wr32(a + 4, dlen);
    a[8] = 1;
    a[9] = 4;
    wr16(a + 10, 64);
    wr16(a + 12, 0);
    wr16(a + 14, 5);
    wr64(a + 24, clusters - 1);
    wr16(a + 32, (uint16_t)roff);
    wr64(a + 40, clusters * c->cluster_size);
    wr64(a + 48, 4096);
    wr64(a + 56, 4096);
    finte_memcpy(a + 64, i30, nb);
    finte_memcpy(a + roff, rl, rlen);
    off += dlen;

    uint8_t bits[8];
    finte_memset(bits, 0, sizeof(bits));
    bits[0] = 1;
    off += ntfs_put_attr_named(rec, off, NTFS_ATTR_BITMAP, 6, i30, 4, bits,
                               sizeof(bits), sizeof(bits));
    wr32(rec + off, NTFS_ATTR_END);
    off += 8;
    if (off > c->record_size) {
        return FINTE_ERR_LIMIT;
    }
    wr32(rec + 0x18, off);
    return 0;
}

static int ntfs_dir_grow(ntfs_ctx_t *c, ntfs_file_t *dir, uint64_t dir_rec,
                         uint64_t ref, const uint8_t *key, uint32_t klen)
{
    if (!c->has_vol_bitmap || c->cluster_size < 4096 || klen < 66) {
        return FINTE_ERR_LIMIT;
    }
    ntfs_alloc_t alloc;
    int rc = ntfs_alloc_runs(c, 1, 0, &alloc);
    if (rc != 0) {
        return rc;
    }
    uint8_t blk[4096];
    finte_memset(blk, 0, sizeof(blk));
    finte_memcpy(blk, "INDX", 4);
    wr16(blk + 4, 0x28);
    wr16(blk + 6, 9);
    wr16(blk + 0x28, 1);
    wr32(blk + 0x18, 40);
    wr32(blk + 0x1C, 56);
    wr32(blk + 0x20, 4096 - 24);
    wr16(blk + 0x40 + 8, 16);
    wr16(blk + 0x40 + 12, 2);

    const uint8_t *rh = dir->index_root + 16;
    uint32_t used = rd32(rh + 4);
    uint32_t off = rd32(rh);
    while (off + 16 <= used) {
        const uint8_t *e = rh + off;
        uint16_t elen = rd16(e + 8);
        uint16_t eklen = rd16(e + 10);
        uint16_t eflags = rd16(e + 12);
        if (elen < 16 || off + elen > used) {
            goto fail;
        }
        if (eflags & 0x2) {
            break;
        }
        if (eklen < 66 || 16u + eklen > elen ||
            ntfs_idx_insert_buf(blk + 24, 4096 - 24, rd64(e), e + 16,
                                eklen) != 0) {
            goto fail;
        }
        off += elen;
    }
    if (ntfs_idx_insert_buf(blk + 24, 4096 - 24, ref, key, klen) != 0) {
        goto fail;
    }
    if (ntfs_apply_fixup(blk, sizeof(blk)) != 0 ||
        fdfs_write_bytes(c->fs, alloc.runs[0].lcn * c->cluster_size, blk,
                         sizeof(blk)) != 0) {
        goto fail;
    }
    uint8_t oldrec[NTFS_MAX_RECORD];
    uint8_t newrec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, dir_rec, oldrec) != 0) {
        goto fail;
    }
    rc = ntfs_make_grown_dir_record(c, oldrec, alloc.runs[0].lcn,
                                    alloc.clusters, newrec);
    if (rc != 0 || ntfs_raw_write(c, dir_rec, newrec) != 0) {
        goto fail;
    }
    return 0;

fail:
    ntfs_free_alloc(c, &alloc);
    return rc != 0 ? rc : FINTE_ERR_IO;
}

static int ntfs_create_dir(void *ctx, const char *rel)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    char leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t dir;
    int rc = ntfs_parent_of(c, rel, &dir, leaf, sizeof(leaf));
    if (rc != 0) {
        return rc;
    }
    uint64_t dummy = 0;
    if (ntfs_lookup(c, dir.recno, leaf, &dummy) == 0) {
        return FINTE_ERR_EXIST;
    }
    uint64_t recno = 0;
    if (ntfs_find_free_record(c, &recno) != 0) {
        return FINTE_ERR_LIMIT;
    }
    uint8_t old[NTFS_MAX_RECORD];
    uint16_t seq = 1;
    if (ntfs_raw_read(c, recno, old) == 0 &&
        finte_memcmp(old, "FILE", 4) == 0) {
        seq = (uint16_t)(rd16(old + 0x10) + 1);
        if (seq == 0) {
            seq = 1;
        }
    }
    uint8_t rec[NTFS_MAX_RECORD];
    uint64_t parent = dir.recno | ((uint64_t)dir.seq << 48);
    rc = ntfs_make_dir_record(c, recno, seq, parent, leaf, rec);
    if (rc != 0) {
        return rc;
    }
    if (ntfs_mft_set_bit(c, recno, 1) != 0) {
        return FINTE_ERR_IO;
    }
    if (ntfs_raw_write(c, recno, rec) != 0) {
        ntfs_mft_set_bit(c, recno, 0);
        return FINTE_ERR_IO;
    }
    uint8_t fn[66 + NTFS_MAX_NAME * 2];
    uint32_t fn_len = ntfs_build_fn(fn, parent, leaf, 0);
    wr32(fn + 56, 0x10000020);
    uint64_t ref = recno | ((uint64_t)seq << 48);
    if (ntfs_idx_insert(c, &dir, dir.recno, ref, fn, fn_len) != 0) {
        ntfs_mft_set_bit(c, recno, 0);
        return FINTE_ERR_LIMIT;
    }
    return 0;
}

static int ntfs_create_file(void *ctx, const char *rel, int is_dir)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    if (is_dir) {
        return ntfs_create_dir(ctx, rel);
    }
    char leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t dir;
    int rc = ntfs_parent_of(c, rel, &dir, leaf, sizeof(leaf));
    if (rc != 0) {
        return rc;
    }
    uint64_t dummy = 0;
    if (ntfs_lookup(c, dir.recno, leaf, &dummy) == 0) {
        return FINTE_ERR_EXIST;
    }
    uint64_t recno = 0;
    if (ntfs_find_free_record(c, &recno) != 0) {
        return FINTE_ERR_LIMIT;
    }
    uint8_t old[NTFS_MAX_RECORD];
    uint16_t seq = 1;
    if (ntfs_raw_read(c, recno, old) == 0 &&
        finte_memcmp(old, "FILE", 4) == 0) {
        seq = (uint16_t)(rd16(old + 0x10) + 1);
        if (seq == 0) {
            seq = 1;
        }
    }
    uint8_t rec[NTFS_MAX_RECORD];
    uint64_t parent = dir.recno | ((uint64_t)dir.seq << 48);
    if (ntfs_make_record(c, recno, seq, parent, leaf, NULL, 0, NULL, 0,
                         rec) != 0) {
        return FINTE_ERR_LIMIT;
    }
    if (ntfs_mft_set_bit(c, recno, 1) != 0) {
        return FINTE_ERR_IO;
    }
    if (ntfs_raw_write(c, recno, rec) != 0) {
        ntfs_mft_set_bit(c, recno, 0);
        return FINTE_ERR_IO;
    }
    uint8_t fn[66 + NTFS_MAX_NAME * 2];
    uint32_t fn_len = ntfs_build_fn(fn, parent, leaf, 0);
    uint64_t ref = recno | ((uint64_t)seq << 48);
    if (ntfs_idx_insert(c, &dir, dir.recno, ref, fn, fn_len) != 0) {
        ntfs_mft_set_bit(c, recno, 0);
        return FINTE_ERR_LIMIT;
    }
    return 0;
}

static void ntfs_update_fn_sizes(uint8_t *rec, uint64_t alloc, uint64_t size)
{
    uint32_t aoff = rd16(rec + 0x14);
    uint32_t used = rd32(rec + 0x18);
    while (aoff + 16 <= used) {
        uint8_t *x = rec + aoff;
        uint32_t t = rd32(x);
        uint32_t l = rd32(x + 4);
        if (t == NTFS_ATTR_END || l < 16 || aoff + l > used) {
            break;
        }
        if (t == NTFS_ATTR_FILE_NAME && !x[8]) {
            uint32_t vl = rd32(x + 16);
            uint16_t vo = rd16(x + 20);
            if (vl >= 56) {
                wr64(x + vo + 40, alloc);
                wr64(x + vo + 48, size);
            }
        }
        aoff += l;
    }
}

static int64_t ntfs_write_file(void *ctx, const char *rel, uint64_t off,
                               const void *buf, size_t len)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, rel, &f);
    if (rc != 0) {
        return rc;
    }
    if (f.is_dir) {
        return FINTE_ERR_TYPE;
    }
    char leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t dir;
    rc = ntfs_parent_of(c, rel, &dir, leaf, sizeof(leaf));
    if (rc != 0) {
        return rc;
    }
    uint8_t rec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, f.recno, rec) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t *a = NULL;
    uint32_t alen = 0;
    rc = ntfs_attr_locate(rec, NTFS_ATTR_DATA, &a, &alen);
    if (rc != 0) {
        return FINTE_ERR_IO;
    }
    int nonres = a[8];
    uint64_t old_size;
    uint64_t allocated;
    uint32_t vlen = 0;
    uint16_t voff = 0;
    uint32_t cap = 0;
    if (!nonres) {
        vlen = rd32(a + 16);
        voff = rd16(a + 20);
        cap = alen > voff ? alen - voff : 0;
        old_size = vlen;
        allocated = cap;
    } else {
        old_size = rd64(a + 0x30);
        allocated = rd64(a + 0x28);
    }
    uint64_t new_size = off + len > old_size ? off + len : old_size;

    if (!nonres && new_size <= cap) {
        if (new_size > vlen) {
            finte_memset(a + voff + vlen, 0, (size_t)(new_size - vlen));
            wr32(a + 16, (uint32_t)new_size);
        }
        if (len) {
            finte_memcpy(a + voff + off, buf, len);
        }
        ntfs_update_fn_sizes(rec, 0, new_size);
        if (ntfs_raw_write(c, f.recno, rec) != 0) {
            return FINTE_ERR_IO;
        }
        rc = ntfs_idx_update_size(c, &dir, dir.recno, leaf, 0, new_size);
        return rc == 0 ? (int64_t)len : rc;
    }

    if (nonres && new_size <= allocated) {
        ntfs_stream_t s = f.data;
        s.size = allocated;
        uint8_t zero[512];
        finte_memset(zero, 0, sizeof(zero));
        for (uint64_t gap = old_size; gap < off;) {
            uint32_t chunk = (uint32_t)(off - gap);
            if (chunk > sizeof(zero)) {
                chunk = sizeof(zero);
            }
            if (ntfs_stream_write(c, &s, gap, zero, chunk) != 0) {
                return FINTE_ERR_IO;
            }
            gap += chunk;
        }
        if (len && ntfs_stream_write(c, &s, off, buf, len) != 0) {
            return FINTE_ERR_IO;
        }
        wr64(a + 0x30, new_size);
        wr64(a + 0x38, new_size);
        ntfs_update_fn_sizes(rec, allocated, new_size);
        if (ntfs_raw_write(c, f.recno, rec) != 0) {
            return FINTE_ERR_IO;
        }
        rc = ntfs_idx_update_size(c, &dir, dir.recno, leaf, allocated,
                                  new_size);
        return rc == 0 ? (int64_t)len : rc;
    }

    if (!c->has_vol_bitmap) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t need = (new_size + c->cluster_size - 1) / c->cluster_size;
    ntfs_alloc_t alloc;
    rc = ntfs_alloc_runs(c, need, 8, &alloc);
    if (rc != 0) {
        return rc;
    }
    uint8_t tmp[4096];
    uint64_t pos = 0;
    for (int ri = 0; ri < alloc.count && pos < old_size; ri++) {
        const ntfs_run_t *r = &alloc.runs[ri];
        for (uint64_t cl = 0; cl < r->clusters && pos < old_size; cl++) {
            uint32_t chunk = (uint32_t)(old_size - pos);
            if (chunk > c->cluster_size) {
                chunk = c->cluster_size;
            }
            if (chunk > sizeof(tmp)) {
                chunk = sizeof(tmp);
            }
            if (nonres) {
                if (ntfs_stream_read(c, &f.data, pos, tmp, chunk) != 0) {
                    goto grow_fail;
                }
            } else {
                finte_memcpy(tmp, a + voff + pos, chunk);
            }
            if (fdfs_write_bytes(c->fs,
                                 (r->lcn + cl) * c->cluster_size, tmp,
                                 chunk) != 0) {
                goto grow_fail;
            }
            pos += chunk;
        }
    }
    ntfs_stream_t ns;
    finte_memset(&ns, 0, sizeof(ns));
    ns.count = alloc.count;
    ns.size = alloc.clusters * c->cluster_size;
    for (int i = 0; i < alloc.count; i++) {
        ns.runs[i] = alloc.runs[i];
    }
    if (len && ntfs_stream_write(c, &ns, off, buf, len) != 0) {
        goto grow_fail;
    }

    uint8_t si[72];
    uint32_t si_len = 0;
    uint8_t *sa = NULL;
    uint32_t salen = 0;
    if (ntfs_attr_locate(rec, NTFS_ATTR_STANDARD, &sa, &salen) == 0 &&
        !sa[8]) {
        uint32_t l = rd32(sa + 16);
        uint16_t o = rd16(sa + 20);
        if ((uint32_t)o + l <= salen && l <= sizeof(si)) {
            finte_memcpy(si, sa + o, l);
            si_len = l;
        }
    }
    uint64_t parent = dir.recno | ((uint64_t)dir.seq << 48);
    uint8_t newrec[NTFS_MAX_RECORD];
    rc = ntfs_make_ni_record(c, f.recno, f.seq, parent, leaf, si, si_len,
                             alloc.runs, alloc.count, alloc.clusters,
                             new_size, newrec);
    if (rc != 0) {
        goto grow_fail;
    }
    if (ntfs_raw_write(c, f.recno, newrec) != 0) {
        rc = FINTE_ERR_IO;
        goto grow_fail;
    }
    if (nonres) {
        (void)ntfs_free_stream(c, &f.data);
    }
    rc = ntfs_idx_update_size(c, &dir, dir.recno, leaf,
                              alloc.clusters * c->cluster_size, new_size);
    return rc == 0 ? (int64_t)len : rc;

grow_fail:
    ntfs_free_alloc(c, &alloc);
    return rc != 0 ? rc : FINTE_ERR_IO;
}

static int ntfs_truncate_file(void *ctx, const char *rel, uint64_t size)
{
    if (size != 0) {
        return FINTE_ERR_TYPE;
    }
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, rel, &f);
    if (rc != 0) {
        return rc;
    }
    if (f.is_dir) {
        return FINTE_ERR_TYPE;
    }
    char leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t dir;
    rc = ntfs_parent_of(c, rel, &dir, leaf, sizeof(leaf));
    if (rc != 0) {
        return rc;
    }
    uint8_t rec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, f.recno, rec) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t *a = NULL;
    uint32_t alen = 0;
    if (ntfs_attr_locate(rec, NTFS_ATTR_DATA, &a, &alen) != 0) {
        return FINTE_ERR_IO;
    }
    if (a[8]) {
        uint8_t si[72];
        uint32_t si_len = 0;
        uint8_t *sa = NULL;
        uint32_t salen = 0;
        if (ntfs_attr_locate(rec, NTFS_ATTR_STANDARD, &sa, &salen) == 0 &&
            !sa[8]) {
            uint32_t l = rd32(sa + 16);
            uint16_t o = rd16(sa + 20);
            if ((uint32_t)o + l <= salen && l <= sizeof(si)) {
                finte_memcpy(si, sa + o, l);
                si_len = l;
            }
        }
        uint64_t parent = dir.recno | ((uint64_t)dir.seq << 48);
        uint8_t newrec[NTFS_MAX_RECORD];
        rc = ntfs_make_record(c, f.recno, f.seq, parent, leaf, si, si_len,
                              NULL, 0, newrec);
        if (rc != 0) {
            return rc;
        }
        if (ntfs_free_stream(c, &f.data) != 0) {
            return FINTE_ERR_IO;
        }
        if (ntfs_raw_write(c, f.recno, newrec) != 0) {
            return FINTE_ERR_IO;
        }
        return ntfs_idx_update_size(c, &dir, dir.recno, leaf, 0, 0);
    }
    wr32(a + 16, 0);
    ntfs_update_fn_sizes(rec, 0, 0);
    if (ntfs_raw_write(c, f.recno, rec) != 0) {
        return FINTE_ERR_IO;
    }
    return ntfs_idx_update_size(c, &dir, dir.recno, leaf, 0, 0);
}

static int ntfs_idx_has_entries(const uint8_t *hdr, uint32_t cap)
{
    if (cap < 16) {
        return 0;
    }
    uint32_t entries = rd32(hdr);
    uint32_t used = rd32(hdr + 4);
    uint32_t alloc = rd32(hdr + 8);
    if (entries > used || used > alloc || alloc > cap) {
        return -1;
    }
    uint32_t off = entries;
    while (off + 16 <= used) {
        const uint8_t *e = hdr + off;
        uint16_t elen = rd16(e + 8);
        uint16_t klen = rd16(e + 10);
        uint16_t flags = rd16(e + 12);
        if (elen < 16 || off + elen > used) {
            return -1;
        }
        if (flags & 0x2) {
            return 0;
        }
        if (klen >= 66 && 16u + klen <= elen && rd64(e) != 0) {
            return 1;
        }
        off += elen;
    }
    return 0;
}

static int ntfs_dir_empty(ntfs_ctx_t *c, ntfs_file_t *dir)
{
    if (!dir->is_dir) {
        return 0;
    }
    if (dir->has_index && dir->index_root_len > 16) {
        int r = ntfs_idx_has_entries(dir->index_root + 16,
                                     dir->index_root_len - 16);
        if (r < 0) {
            return -1;
        }
        if (r > 0) {
            return 0;
        }
    }
    if (dir->has_index_alloc && dir->index_alloc.size) {
        uint32_t ibs = dir->index_block_size;
        uint64_t blocks = (dir->index_alloc.size + ibs - 1) / ibs;
        for (uint64_t b = 0; b < blocks; b++) {
            if (ntfs_stream_read(c, &dir->index_alloc, b * ibs, c->idx,
                                 ibs) != 0 ||
                finte_memcmp(c->idx, "INDX", 4) != 0 ||
                ntfs_fixup(c->idx, ibs, "INDX") != 0) {
                return -1;
            }
            int r = ntfs_idx_has_entries(c->idx + 24, ibs - 24);
            if (r < 0) {
                return -1;
            }
            if (r > 0) {
                return 0;
            }
        }
    }
    return 1;
}

static int ntfs_unlink_file(void *ctx, const char *rel)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, rel, &f);
    if (rc != 0) {
        return rc;
    }
    if (f.is_dir) {
        int empty = ntfs_dir_empty(c, &f);
        if (empty < 0) {
            return FINTE_ERR_IO;
        }
        if (empty == 0) {
            return FINTE_ERR_BUSY;
        }
        if (f.has_index_alloc && ntfs_free_stream(c, &f.index_alloc) != 0) {
            return FINTE_ERR_IO;
        }
    }
    char leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t dir;
    rc = ntfs_parent_of(c, rel, &dir, leaf, sizeof(leaf));
    if (rc != 0) {
        return rc;
    }
    ntfs_idx_loc_t loc;
    if (ntfs_idx_find(c, &dir, dir.recno, leaf, &loc, NULL, NULL) != 0) {
        return FINTE_ERR_NOENT;
    }
    if (f.has_data && !f.data_resident) {
        if (ntfs_free_stream(c, &f.data) != 0) {
            return FINTE_ERR_IO;
        }
    }
    if (ntfs_idx_remove(c, &dir, dir.recno, &loc) != 0) {
        return FINTE_ERR_IO;
    }
    uint8_t rec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, f.recno, rec) != 0) {
        return FINTE_ERR_IO;
    }
    wr16(rec + 0x16, (uint16_t)(rd16(rec + 0x16) & ~1u));
    if (ntfs_raw_write(c, f.recno, rec) != 0) {
        return FINTE_ERR_IO;
    }
    return ntfs_mft_set_bit(c, f.recno, 0);
}

/* Rebuild an existing FILE record with a new name while copying every other
 * attribute verbatim. This keeps a non-resident $DATA runlist intact. */
static int ntfs_rebuild_name(ntfs_ctx_t *c, uint8_t *oldrec, uint64_t parent,
                             const char *name, uint8_t *fn_out,
                             uint32_t *fn_len_out, uint8_t *newrec)
{
    finte_memset(newrec, 0, NTFS_MAX_RECORD);
    finte_memcpy(newrec, oldrec, 0x38);
    uint32_t off = 0x38;
    uint32_t aoff = rd16(oldrec + 0x14);
    uint32_t used = rd32(oldrec + 0x18);
    int fn_seen = 0;
    while (aoff + 16 <= used) {
        uint8_t *x = oldrec + aoff;
        uint32_t t = rd32(x);
        uint32_t l = rd32(x + 4);
        if (t == NTFS_ATTR_END || l < 16 || aoff + l > used) {
            break;
        }
        if (t == NTFS_ATTR_FILE_NAME && !x[8]) {
            uint32_t vl = rd32(x + 16);
            uint16_t vo = rd16(x + 20);
            if (vl < 56) {
                return FINTE_ERR_IO;
            }
            uint64_t alloc = rd64(x + vo + 40);
            uint64_t size = rd64(x + vo + 48);
            uint8_t fn[66 + NTFS_MAX_NAME * 2];
            uint32_t fn_len = ntfs_build_fn(fn, parent, name, size);
            wr64(fn + 40, alloc);
            wr32(fn + 56, rd32(x + vo + 56) & 0x10000020u);
            if (!fn_seen) {
                finte_memcpy(fn_out, fn, fn_len);
                *fn_len_out = fn_len;
                fn_seen = 1;
            }
            off += ntfs_put_attr(newrec, off, NTFS_ATTR_FILE_NAME,
                                 rd16(x + 14), fn, fn_len);
        } else if (t == NTFS_ATTR_DATA && !x[8]) {
            uint32_t vl = rd32(x + 16);
            uint16_t vo = rd16(x + 20);
            if ((uint32_t)vo + vl > l) {
                return FINTE_ERR_IO;
            }
            off += ntfs_put_attr(newrec, off, NTFS_ATTR_DATA,
                                 rd16(x + 14), x + vo, vl);
        } else {
            if (off + l > c->record_size) {
                return FINTE_ERR_LIMIT;
            }
            finte_memcpy(newrec + off, x, l);
            off += l;
        }
        aoff += l;
    }
    wr32(newrec + off, NTFS_ATTR_END);
    off += 8;
    if (!fn_seen || off > c->record_size) {
        return FINTE_ERR_LIMIT;
    }
    wr32(newrec + 0x18, off);
    return 0;
}

static int ntfs_rename_file(void *ctx, const char *from, const char *to)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, from, &f);
    if (rc != 0) {
        return rc;
    }
    char leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t dir;
    rc = ntfs_parent_of(c, from, &dir, leaf, sizeof(leaf));
    if (rc != 0) {
        return rc;
    }
    char new_leaf[NTFS_MAX_NAME + 1];
    ntfs_file_t new_dir;
    rc = ntfs_parent_of(c, to, &new_dir, new_leaf, sizeof(new_leaf));
    if (rc != 0) {
        return rc;
    }
    if (new_dir.recno != dir.recno) {
        return FINTE_ERR_TYPE; /* same-directory rename only */
    }
    uint64_t existing = 0;
    if (ntfs_lookup(c, new_dir.recno, new_leaf, &existing) == 0) {
        return FINTE_ERR_EXIST;
    }
    ntfs_idx_loc_t loc;
    if (ntfs_idx_find(c, &dir, dir.recno, leaf, &loc, NULL, NULL) != 0) {
        return FINTE_ERR_NOENT;
    }
    uint8_t rec[NTFS_MAX_RECORD];
    if (ntfs_raw_read(c, f.recno, rec) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t parent = dir.recno | ((uint64_t)dir.seq << 48);
    uint8_t newrec[NTFS_MAX_RECORD];
    uint8_t new_key[66 + NTFS_MAX_NAME * 2];
    uint32_t new_klen = 0;
    rc = ntfs_rebuild_name(c, rec, parent, new_leaf, new_key, &new_klen,
                           newrec);
    if (rc != 0) {
        return rc;
    }
    if (ntfs_raw_write(c, f.recno, newrec) != 0) {
        return FINTE_ERR_IO;
    }
    if (ntfs_idx_remove(c, &dir, dir.recno, &loc) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t ref = f.recno | ((uint64_t)rd16(newrec + 0x10) << 48);
    return ntfs_idx_insert(c, &new_dir, new_dir.recno, ref, new_key,
                           new_klen);
}

static int ntfs_sync_fs(void *ctx)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    return fdfs_flush(c->fs) == 0 ? 0 : FINTE_ERR_IO;
}

static int ntfs_mount(fdfs_t *fs)
{
    uint8_t boot[512];
    if (fdfs_read_sectors(fs, 0, boot, 1) != 0) {
        return FINTE_ERR_IO;
    }
    if (finte_memcmp(boot + 3, "NTFS    ", 8) != 0) {
        return FINTE_ERR_TYPE;
    }
    uint16_t bps = rd16(boot + 0x0B);
    uint8_t spc = boot[0x0D];
    if (bps < 512 || bps > 4096 || (bps & (bps - 1)) ||
        spc == 0 || (spc & (spc - 1)) || (uint32_t)bps * spc > 65536) {
        return FINTE_ERR_TYPE;
    }
    uint32_t cluster = (uint32_t)bps * spc;
    uint64_t total_sectors = rd64(boot + 0x28);
    uint64_t mft_lcn = rd64(boot + 0x30);
    uint64_t total_clusters = total_sectors / spc;
    uint32_t record_size, index_size;
    if (total_clusters == 0 || mft_lcn >= total_clusters ||
        ntfs_mount_size(boot[0x40], cluster, NTFS_MAX_RECORD,
                        &record_size) != 0 ||
        ntfs_mount_size(boot[0x44], cluster, NTFS_MAX_INDEX,
                        &index_size) != 0) {
        return FINTE_ERR_TYPE;
    }

    ntfs_ctx_t *c = (ntfs_ctx_t *)hal_pages_alloc(sizeof(*c));
    if (!c) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(c, 0, sizeof(*c));
    c->fs = fs;
    c->sector_size = bps;
    c->cluster_size = cluster;
    c->record_size = record_size;
    c->index_size = index_size;
    c->total_clusters = total_clusters;
    c->mft_lcn = mft_lcn;
    finte_strlcpy(c->label, "NTFS", sizeof(c->label));

    /* Record 0 is at the MFT start and gives us the MFT data runlist. */
    uint64_t mft_off = mft_lcn * cluster;
    if (fdfs_read_bytes(fs, mft_off, c->rec, record_size) != 0 ||
        ntfs_fixup(c->rec, record_size, "FILE") != 0) {
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_IO;
    }
    ntfs_file_t f;
    if (ntfs_parse_attrs(c, c->rec, &f) != 0 || !f.has_data ||
        f.data_resident || f.data_flags & (NTFS_ATTR_FLAG_COMPRESSED |
                                           NTFS_ATTR_FLAG_ENCRYPTED)) {
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_IO;
    }
    c->mft = f.data;
    c->mft_count = f.data_size / record_size;
    if (c->mft_count < 16 || ntfs_load_mft_bitmap(c) != 0) {
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_IO;
    }

    ntfs_file_t bm;
    if (ntfs_read_record(c, 6, &bm) == 0 && bm.has_data &&
        !bm.data_resident) {
        c->vol_bitmap = bm.data;
        c->vol_bitmap_size = bm.data_size;
        c->has_vol_bitmap = 1;
        uint32_t n = bm.data_size > sizeof(c->vol_bitmap_cache)
                         ? sizeof(c->vol_bitmap_cache)
                         : (uint32_t)bm.data_size;
        if (n && ntfs_stream_read(c, &c->vol_bitmap, 0, c->vol_bitmap_cache,
                                  n) == 0) {
            c->vol_bitmap_cache_len = n;
        }
    }

    ntfs_file_t root;
    if (ntfs_read_record(c, NTFS_MFT_ROOT, &root) != 0 || !root.is_dir ||
        !root.has_index) {
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_IO;
    }
    ntfs_file_t vol;
    if (ntfs_read_record(c, 3, &vol) == 0) {
        /* ntfs_parse_attrs already copied the volume name. */
    }
    fs->ctx = c;
    return 0;
}

static void ntfs_umount(void *ctx)
{
    if (ctx) {
        hal_pages_free(ctx, sizeof(ntfs_ctx_t));
    }
}

static int ntfs_stat(void *ctx, const char *rel, fdfs_stat_t *out)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, rel, &f);
    if (rc != 0) {
        return rc;
    }
    out->size = f.is_dir ? 0 : f.data_size;
    out->mode = f.is_dir ? FDISK_MODE_DIR : FDISK_MODE_FILE;
    out->perm = f.is_dir ? 0755u : 0644u;
    out->uid = 0;
    out->gid = 0;
    out->mtime = 0;
    return 0;
}

static int ntfs_ls(void *ctx, const char *rel, fdfs_dir_cb cb, void *cbctx)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, rel, &f);
    if (rc != 0) {
        return rc;
    }
    if (!f.is_dir) {
        return FINTE_ERR_TYPE;
    }
    ntfs_seen_t seen;
    finte_memset(&seen, 0, sizeof(seen));
    return ntfs_dir_scan(c, &f, NULL, NULL, cb, cbctx, &seen);
}

static int64_t ntfs_read(void *ctx, const char *rel, uint64_t off, void *buf,
                         size_t len)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    ntfs_file_t f;
    int rc = ntfs_resolve(c, rel, &f);
    if (rc != 0) {
        return rc;
    }
    if (f.is_dir) {
        return FINTE_ERR_TYPE;
    }
    if (!f.has_data || off >= f.data_size) {
        return 0;
    }
    uint64_t avail = f.data_size - off;
    if (len > avail) {
        len = (size_t)avail;
    }
    if (f.data_flags & (NTFS_ATTR_FLAG_COMPRESSED | NTFS_ATTR_FLAG_ENCRYPTED)) {
        return FINTE_ERR_TYPE;
    }
    if (f.data_resident) {
        if (off + len > f.res_len) {
            return FINTE_ERR_IO;
        }
        finte_memcpy(buf, f.res_data + off, len);
    } else if (ntfs_stream_read(c, &f.data, off, buf, len) != 0) {
        return FINTE_ERR_IO;
    }
    return (int64_t)len;
}

static int ntfs_info(void *ctx, fdfs_info_t *out)
{
    ntfs_ctx_t *c = (ntfs_ctx_t *)ctx;
    finte_strlcpy(out->fstype, "ntfs", sizeof(out->fstype));
    finte_strlcpy(out->label, c->label, sizeof(out->label));
    out->block_size = c->cluster_size;
    out->total_bytes = c->total_clusters * c->cluster_size;
    out->used_bytes = 0;
    return 0;
}

const fdfs_ops_t fdfs_ntfs = {
    "ntfs",
    ntfs_mount,
    ntfs_umount,
    ntfs_stat,
    ntfs_ls,
    ntfs_read,
    ntfs_info,
    ntfs_create_file,
    ntfs_unlink_file,
    ntfs_rename_file,
    ntfs_write_file,
    ntfs_truncate_file,
    NULL,
    NULL,
    ntfs_sync_fs,
};
