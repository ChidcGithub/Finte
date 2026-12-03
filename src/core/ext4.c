/* ext4 driver.
 *
 * Reads extent-mapped files and directories, 64-bit block numbers and
 * multi-block group descriptor tables. Directory htree blocks are read as
 * ordinary leaf blocks, so no B-tree traversal is required for listing or
 * lookup.
 *
 * Writes use the extent format, linear directories and the on-disk bitmaps.
 * Only volumes whose journal is clean are writable; the kernel does not
 * replay or update the jbd2 journal, so a crash can require e2fsck. Inline
 * data, encryption, bigalloc, htree directory updates and meta_bg are
 * rejected. */
#include "fs_internal.h"

#define EXT4_MAGIC 0xEF53
#define EXT4_EXT_MAGIC 0xF30A
#define EXT4_EXTENTS_FL 0x00080000u
#define EXT4_INCOMPAT_COMPRESSION 0x0001u
#define EXT4_INCOMPAT_FILETYPE 0x0002u
#define EXT4_INCOMPAT_JOURNAL_DEV 0x0008u
#define EXT4_INCOMPAT_META_BG 0x0010u
#define EXT4_INCOMPAT_EXTENTS 0x0040u
#define EXT4_INCOMPAT_64BIT 0x0080u
#define EXT4_INCOMPAT_FLEX_BG 0x0200u
#define EXT4_INCOMPAT_EA_INODE 0x0400u
#define EXT4_INCOMPAT_DIRDATA 0x1000u
#define EXT4_INCOMPAT_CSUM_SEED 0x2000u
#define EXT4_INCOMPAT_LARGEDIR 0x4000u
#define EXT4_INCOMPAT_INLINE_DATA 0x8000u
#define EXT4_INCOMPAT_ENCRYPT 0x10000u
#define EXT4_INCOMPAT_CASEFOLD 0x20000u
#define EXT4_INCOMPAT_ALLOWED \
    (EXT4_INCOMPAT_FILETYPE | EXT4_INCOMPAT_EXTENTS | EXT4_INCOMPAT_64BIT | \
     EXT4_INCOMPAT_FLEX_BG | EXT4_INCOMPAT_CSUM_SEED | \
     EXT4_INCOMPAT_LARGEDIR)

#define EXT4_MAX_BLOCK 4096u
#define EXT4_MAX_INODE 1024u
#define EXT4_WRITE_MAX (4u * 1024u * 1024u)
#define EXT4_INDEX_FL 0x00001000u
#define EXT4_RO_COMPAT_METADATA_CSUM 0x00000400u
#define EXT4_COMPAT_HAS_JOURNAL 0x0004u
#define EXT4_BG_INODE_UNINIT 0x0001u
#define EXT4_BG_BLOCK_UNINIT 0x0002u
#define EXT4_VALID_FS 0x0001u
#define EXT4_DIR_TAIL 12u
#define EXT4_EXT_MAX 4u
#define EXT4_EXT_DEPTH_MAX 4u
#define EXT4_TIME 1700000000u

static uint32_t ext4_now(void)
{
    /* No RTC is exposed yet; keep a Unix-shaped clock for stat/mtime. */
    return EXT4_TIME + (uint32_t)(hal_now_ns() / 1000000000ull);
}

typedef struct ext4_inode {
    uint32_t ino;
    uint16_t mode;
    uint16_t links;
    uint16_t uid;
    uint16_t gid;
    uint32_t flags;
    uint32_t generation;
    uint16_t extra_isize;
    uint64_t size;
    uint32_t blocks;
    uint32_t mtime;
    uint8_t block[60];
} ext4_inode_t;

typedef struct ext4_ctx {
    fdfs_t *fs;
    uint32_t bs;
    uint32_t inodes_count;
    uint32_t inodes_per_group;
    uint32_t blocks_per_group;
    uint32_t inode_size;
    uint32_t desc_size;
    uint32_t groups;
    uint32_t incompat;
    uint32_t ro_compat;
    uint32_t csum_seed;
    uint32_t free_inodes;
    uint32_t first_data_block;
    uint32_t state;
    int metadata_csum;
    int writable;
    int sb_dirty;
    uint64_t blocks_count;
    uint64_t free_blocks;
    uint64_t gdt_block;
    char label[16];
    uint8_t sb[1024];
    uint8_t meta[EXT4_MAX_BLOCK];
    uint8_t data[EXT4_MAX_BLOCK];
    uint8_t inode[EXT4_MAX_INODE];
    uint8_t raw[EXT4_MAX_INODE];
} ext4_ctx_t;

static uint32_t crc32c(uint32_t crc, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0x82F63B78u : 0u);
        }
    }
    return crc;
}

static uint32_t crc_run(uint32_t crc, uint32_t value)
{
    uint8_t le[4];
    le[0] = (uint8_t)value;
    le[1] = (uint8_t)(value >> 8);
    le[2] = (uint8_t)(value >> 16);
    le[3] = (uint8_t)(value >> 24);
    return crc32c(crc, le, sizeof(le));
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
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

static int is_power_of_two(uint32_t v)
{
    return v && (v & (v - 1)) == 0;
}

static int ext4_read_block(ext4_ctx_t *c, uint64_t phys, uint8_t *buf)
{
    if (phys >= c->blocks_count) {
        return FINTE_ERR_IO;
    }
    if (fdfs_read_bytes(c->fs, phys * c->bs, buf, c->bs) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int ext4_load_inode(ext4_ctx_t *c, uint32_t ino, ext4_inode_t *out)
{
    if (ino == 0 || ino > c->inodes_count) {
        return FINTE_ERR_NOENT;
    }
    uint32_t group = (ino - 1) / c->inodes_per_group;
    uint32_t index = (ino - 1) % c->inodes_per_group;
    if (group >= c->groups) {
        return FINTE_ERR_IO;
    }
    uint8_t gd[1024];
    if (c->desc_size > sizeof(gd)) {
        return FINTE_ERR_IO;
    }
    uint64_t gd_off = c->gdt_block * c->bs + (uint64_t)group * c->desc_size;
    if (fdfs_read_bytes(c->fs, gd_off, gd, c->desc_size) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t itable = rd32(gd + 8);
    if (c->desc_size >= 64) {
        itable |= (uint64_t)rd32(gd + 40) << 32;
    }
    uint64_t off = itable * c->bs + (uint64_t)index * c->inode_size;
    if (fdfs_read_bytes(c->fs, off, c->inode, c->inode_size) != 0) {
        return FINTE_ERR_IO;
    }
    const uint8_t *p = c->inode;
    out->ino = ino;
    out->mode = rd16(p + 0);
    out->uid = rd16(p + 2);
    out->gid = rd16(p + 24);
    out->mtime = rd32(p + 16);
    out->links = rd16(p + 26);
    out->flags = rd32(p + 32);
    out->generation = rd32(p + 100);
    out->extra_isize = rd16(p + 128);
    out->size = rd32(p + 4);
    if ((out->mode & 0xF000) == 0x8000) {
        out->size |= (uint64_t)rd32(p + 108) << 32;
    }
    out->blocks = rd32(p + 28);
    finte_memcpy(out->block, p + 40, 60);
    finte_memcpy(c->raw, p, c->inode_size);
    return 0;
}

static uint32_t ext4_inode_csum(ext4_ctx_t *c, uint32_t ino, uint8_t *raw)
{
    uint8_t tmp[EXT4_MAX_INODE];
    finte_memcpy(tmp, raw, c->inode_size);
    tmp[0x7C] = 0;
    tmp[0x7D] = 0;
    tmp[0x82] = 0;
    tmp[0x83] = 0;
    uint32_t crc = crc_run(c->csum_seed, ino);
    crc = crc_run(crc, rd32(tmp + 100));
    return crc32c(crc, tmp, c->inode_size);
}

static int ext4_inode_store(ext4_ctx_t *c, uint32_t ino, uint8_t *raw)
{
    if (!c->writable || ino == 0 || ino > c->inodes_count) {
        return FINTE_ERR_PERM;
    }
    if (c->metadata_csum) {
        uint32_t sum = ext4_inode_csum(c, ino, raw);
        raw[0x7C] = (uint8_t)sum;
        raw[0x7D] = (uint8_t)(sum >> 8);
        if (c->inode_size > 128 && rd16(raw + 128) >= 4) {
            raw[0x82] = (uint8_t)(sum >> 16);
            raw[0x83] = (uint8_t)(sum >> 24);
        }
    }
    uint32_t group = (ino - 1) / c->inodes_per_group;
    uint32_t index = (ino - 1) % c->inodes_per_group;
    uint8_t gd[1024];
    if (group >= c->groups || c->desc_size > sizeof(gd)) {
        return FINTE_ERR_IO;
    }
    uint64_t gd_off = c->gdt_block * c->bs +
                      (uint64_t)group * c->desc_size;
    if (fdfs_read_bytes(c->fs, gd_off, gd, c->desc_size) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t itable = rd32(gd + 8);
    if (c->desc_size >= 64) {
        itable |= (uint64_t)rd32(gd + 40) << 32;
    }
    uint64_t off = itable * c->bs + (uint64_t)index * c->inode_size;
    if (fdfs_write_bytes(c->fs, off, raw, c->inode_size) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int ext4_gd_read(ext4_ctx_t *c, uint32_t group, uint8_t *gd)
{
    if (group >= c->groups || c->desc_size > 1024) {
        return FINTE_ERR_IO;
    }
    uint64_t off = c->gdt_block * c->bs +
                   (uint64_t)group * c->desc_size;
    return fdfs_read_bytes(c->fs, off, gd, c->desc_size) == 0
               ? 0
               : FINTE_ERR_IO;
}

static int ext4_gd_write(ext4_ctx_t *c, uint32_t group, uint8_t *gd)
{
    if (c->metadata_csum) {
        uint8_t tmp[1024];
        finte_memcpy(tmp, gd, c->desc_size);
        tmp[0x1E] = 0;
        tmp[0x1F] = 0;
        uint32_t crc = crc_run(c->csum_seed, group);
        crc = crc32c(crc, tmp, c->desc_size);
        gd[0x1E] = (uint8_t)crc;
        gd[0x1F] = (uint8_t)(crc >> 8);
    }
    uint64_t off = c->gdt_block * c->bs +
                   (uint64_t)group * c->desc_size;
    return fdfs_write_bytes(c->fs, off, gd, c->desc_size) == 0
               ? 0
               : FINTE_ERR_IO;
}

static void ext4_gd_add_free_blocks(ext4_ctx_t *c, uint8_t *gd, int delta)
{
    uint32_t lo = rd16(gd + 0x0C);
    uint32_t hi = c->desc_size >= 64 ? rd16(gd + 0x2C) : 0;
    int64_t v = (int64_t)(lo | (hi << 16)) + delta;
    if (v < 0) {
        v = 0;
    }
    gd[0x0C] = (uint8_t)v;
    gd[0x0D] = (uint8_t)(v >> 8);
    if (c->desc_size >= 64) {
        gd[0x2C] = (uint8_t)(v >> 16);
        gd[0x2D] = (uint8_t)(v >> 24);
    }
}

static void ext4_gd_add_free_inodes(ext4_ctx_t *c, uint8_t *gd, int delta)
{
    uint32_t lo = rd16(gd + 0x0E);
    uint32_t hi = c->desc_size >= 64 ? rd16(gd + 0x2E) : 0;
    int64_t v = (int64_t)(lo | (hi << 16)) + delta;
    if (v < 0) {
        v = 0;
    }
    gd[0x0E] = (uint8_t)v;
    gd[0x0F] = (uint8_t)(v >> 8);
    if (c->desc_size >= 64) {
        gd[0x2E] = (uint8_t)(v >> 16);
        gd[0x2F] = (uint8_t)(v >> 24);
    }
}

static void ext4_gd_add_dirs(ext4_ctx_t *c, uint8_t *gd, int delta)
{
    uint32_t lo = rd16(gd + 0x10);
    uint32_t hi = c->desc_size >= 64 ? rd16(gd + 0x30) : 0;
    int64_t v = (int64_t)(lo | (hi << 16)) + delta;
    if (v < 0) {
        v = 0;
    }
    gd[0x10] = (uint8_t)v;
    gd[0x11] = (uint8_t)(v >> 8);
    if (c->desc_size >= 64) {
        gd[0x30] = (uint8_t)(v >> 16);
        gd[0x31] = (uint8_t)(v >> 24);
    }
}

static int ext4_sb_write(ext4_ctx_t *c)
{
    if (!c->sb_dirty || !c->writable) {
        return 0;
    }
    c->sb[0x0C] = (uint8_t)c->free_blocks;
    c->sb[0x0D] = (uint8_t)(c->free_blocks >> 8);
    c->sb[0x0E] = (uint8_t)(c->free_blocks >> 16);
    c->sb[0x0F] = (uint8_t)(c->free_blocks >> 24);
    c->sb[0x10] = (uint8_t)c->free_inodes;
    c->sb[0x11] = (uint8_t)(c->free_inodes >> 8);
    c->sb[0x12] = (uint8_t)(c->free_inodes >> 16);
    c->sb[0x13] = (uint8_t)(c->free_inodes >> 24);
    if (c->incompat & EXT4_INCOMPAT_64BIT) {
        uint32_t hi = (uint32_t)(c->free_blocks >> 32);
        c->sb[0x158] = (uint8_t)hi;
        c->sb[0x159] = (uint8_t)(hi >> 8);
        c->sb[0x15A] = (uint8_t)(hi >> 16);
        c->sb[0x15B] = (uint8_t)(hi >> 24);
    }
    c->sb[0x3A] = (uint8_t)c->state;
    c->sb[0x3B] = (uint8_t)(c->state >> 8);
    if (c->metadata_csum) {
        c->sb[0x3FC] = 0;
        c->sb[0x3FD] = 0;
        c->sb[0x3FE] = 0;
        c->sb[0x3FF] = 0;
        uint32_t crc = crc32c(0xFFFFFFFFu, c->sb, 0x3FC);
        c->sb[0x3FC] = (uint8_t)crc;
        c->sb[0x3FD] = (uint8_t)(crc >> 8);
        c->sb[0x3FE] = (uint8_t)(crc >> 16);
        c->sb[0x3FF] = (uint8_t)(crc >> 24);
    }
    if (fdfs_write_bytes(c->fs, 1024, c->sb, sizeof(c->sb)) != 0) {
        return FINTE_ERR_IO;
    }
    c->sb_dirty = 0;
    return 0;
}

static int ext4_mark_dirty(ext4_ctx_t *c)
{
    if (!c->writable) {
        return FINTE_ERR_PERM;
    }
    if (c->state & EXT4_VALID_FS) {
        c->state &= ~EXT4_VALID_FS;
        c->sb_dirty = 1;
        /* Mark the volume unclean before the first metadata change so a
         * crash cannot leave it looking clean. */
        return ext4_sb_write(c);
    }
    return 0;
}

static int bitmap_test(const uint8_t *b, uint32_t bit)
{
    return (b[bit >> 3] >> (bit & 7)) & 1;
}

static void bitmap_set(uint8_t *b, uint32_t bit, int value)
{
    if (value) {
        b[bit >> 3] |= (uint8_t)(1u << (bit & 7));
    } else {
        b[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
    }
}

static void ext4_update_unused(ext4_ctx_t *c, uint8_t *gd,
                               const uint8_t *bmp, uint32_t group)
{
    uint64_t first = (uint64_t)group * c->inodes_per_group;
    uint32_t limit = c->inodes_per_group;
    if (first >= c->inodes_count) {
        limit = 0;
    } else if (first + limit > c->inodes_count) {
        limit = (uint32_t)(c->inodes_count - first);
    }
    int highest = -1;
    for (int i = (int)limit - 1; i >= 0; i--) {
        if (bitmap_test(bmp, (uint32_t)i)) {
            highest = i;
            break;
        }
    }
    uint32_t unused = c->inodes_per_group - (uint32_t)(highest + 1);
    wr16(gd + 0x1C, (uint16_t)unused);
    if (c->desc_size >= 64) {
        wr16(gd + 0x32, (uint16_t)(unused >> 16));
    }
}

static int find_free_run(const uint8_t *b, uint32_t start, uint32_t limit,
                         uint32_t count)
{
    uint32_t run = 0;
    for (uint32_t i = start; i < limit; i++) {
        if (bitmap_test(b, i)) {
            run = 0;
            continue;
        }
        if (++run == count) {
            return (int)(i - count + 1);
        }
    }
    return -1;
}

static int ext4_bmp_read(ext4_ctx_t *c, uint64_t block, uint8_t *buf)
{
    return fdfs_read_bytes(c->fs, block * c->bs, buf, c->bs) == 0
               ? 0
               : FINTE_ERR_IO;
}

static int ext4_bmp_write(ext4_ctx_t *c, uint64_t block, const uint8_t *buf)
{
    return fdfs_write_bytes(c->fs, block * c->bs, buf, c->bs) == 0
               ? 0
               : FINTE_ERR_IO;
}

static void ext4_block_bmp_csum(ext4_ctx_t *c, uint8_t *gd,
                                const uint8_t *bmp)
{
    if (!c->metadata_csum) {
        return;
    }
    uint32_t len = c->blocks_per_group / 8;
    if (len > c->bs) {
        len = c->bs;
    }
    uint32_t crc = crc32c(c->csum_seed, bmp, len);
    gd[0x18] = (uint8_t)crc;
    gd[0x19] = (uint8_t)(crc >> 8);
    if (c->desc_size >= 64) {
        gd[0x38] = (uint8_t)(crc >> 16);
        gd[0x39] = (uint8_t)(crc >> 24);
    }
}

static void ext4_inode_bmp_csum(ext4_ctx_t *c, uint8_t *gd,
                                const uint8_t *bmp)
{
    if (!c->metadata_csum) {
        return;
    }
    uint32_t len = c->inodes_per_group / 8;
    if (len > c->bs) {
        len = c->bs;
    }
    uint32_t crc = crc32c(c->csum_seed, bmp, len);
    gd[0x1A] = (uint8_t)crc;
    gd[0x1B] = (uint8_t)(crc >> 8);
    if (c->desc_size >= 64) {
        gd[0x3A] = (uint8_t)(crc >> 16);
        gd[0x3B] = (uint8_t)(crc >> 24);
    }
}

static int ext4_alloc_blocks(ext4_ctx_t *c, uint32_t group_hint,
                             uint32_t count, uint32_t *out)
{
    if (!c->writable || count == 0 || c->free_blocks < count) {
        return FINTE_ERR_NOMEM;
    }
    for (uint32_t pass = 0; pass < 2; pass++) {
        uint32_t first = pass ? 0 : group_hint;
        uint32_t last = pass ? c->groups : group_hint + 1u;
        for (uint32_t g = first; g < last && g < c->groups; g++) {
            uint8_t gd[1024];
            if (ext4_gd_read(c, g, gd) != 0) {
                return FINTE_ERR_IO;
            }
            if (rd16(gd + 0x12) & EXT4_BG_BLOCK_UNINIT) {
                continue;
            }
            uint64_t bmap = rd32(gd);
            if (c->desc_size >= 64) {
                bmap |= (uint64_t)rd32(gd + 0x20) << 32;
            }
            if (ext4_bmp_read(c, bmap, c->data) != 0) {
                return FINTE_ERR_IO;
            }
            uint64_t group_start = (uint64_t)g * c->blocks_per_group;
            uint32_t limit = c->blocks_per_group;
            if (group_start + limit > c->blocks_count) {
                limit = (uint32_t)(c->blocks_count - group_start);
            }
            int bit = find_free_run(c->data, 0, limit, count);
            if (bit < 0) {
                continue;
            }
            for (uint32_t i = 0; i < count; i++) {
                bitmap_set(c->data, (uint32_t)bit + i, 1);
            }
            ext4_block_bmp_csum(c, gd, c->data);
            ext4_gd_add_free_blocks(c, gd, -(int)count);
            if (ext4_bmp_write(c, bmap, c->data) != 0 ||
                ext4_gd_write(c, g, gd) != 0) {
                return FINTE_ERR_IO;
            }
            c->free_blocks -= count;
            c->sb_dirty = 1;
            *out = (uint32_t)(group_start + (uint32_t)bit);
            return 0;
        }
    }
    return FINTE_ERR_NOMEM;
}

static int ext4_free_blocks(ext4_ctx_t *c, uint64_t start, uint32_t count)
{
    while (count) {
        uint32_t g = (uint32_t)(start / c->blocks_per_group);
        uint32_t bit = (uint32_t)(start % c->blocks_per_group);
        uint32_t part = c->blocks_per_group - bit;
        if (part > count) {
            part = count;
        }
        if (g >= c->groups) {
            return FINTE_ERR_IO;
        }
        uint8_t gd[1024];
        if (ext4_gd_read(c, g, gd) != 0) {
            return FINTE_ERR_IO;
        }
        uint64_t bmap = rd32(gd);
        if (c->desc_size >= 64) {
            bmap |= (uint64_t)rd32(gd + 0x20) << 32;
        }
        if (ext4_bmp_read(c, bmap, c->data) != 0) {
            return FINTE_ERR_IO;
        }
        for (uint32_t i = 0; i < part; i++) {
            bitmap_set(c->data, bit + i, 0);
        }
        ext4_block_bmp_csum(c, gd, c->data);
        ext4_gd_add_free_blocks(c, gd, (int)part);
        if (ext4_bmp_write(c, bmap, c->data) != 0 ||
            ext4_gd_write(c, g, gd) != 0) {
            return FINTE_ERR_IO;
        }
        c->free_blocks += part;
        c->sb_dirty = 1;
        start += part;
        count -= part;
    }
    return 0;
}

static int ext4_alloc_inode(ext4_ctx_t *c, uint32_t group_hint, int is_dir,
                            uint32_t *out)
{
    if (!c->writable || c->free_inodes == 0) {
        return FINTE_ERR_NOMEM;
    }
    for (uint32_t pass = 0; pass < 2; pass++) {
        uint32_t first = pass ? 0 : group_hint;
        uint32_t last = pass ? c->groups : group_hint + 1u;
        for (uint32_t g = first; g < last && g < c->groups; g++) {
            uint8_t gd[1024];
            if (ext4_gd_read(c, g, gd) != 0) {
                return FINTE_ERR_IO;
            }
            if (rd16(gd + 0x12) & EXT4_BG_INODE_UNINIT) {
                continue;
            }
            uint64_t bmap = rd32(gd + 4);
            if (c->desc_size >= 64) {
                bmap |= (uint64_t)rd32(gd + 0x24) << 32;
            }
            if (ext4_bmp_read(c, bmap, c->data) != 0) {
                return FINTE_ERR_IO;
            }
            uint64_t group_start = (uint64_t)g * c->inodes_per_group;
            if (group_start >= c->inodes_count) {
                continue;
            }
            uint32_t limit = c->inodes_per_group;
            if (group_start + limit > c->inodes_count) {
                limit = (uint32_t)(c->inodes_count - group_start);
            }
            int bit = find_free_run(c->data, 0, limit, 1);
            if (bit < 0) {
                continue;
            }
            bitmap_set(c->data, (uint32_t)bit, 1);
            ext4_inode_bmp_csum(c, gd, c->data);
            ext4_update_unused(c, gd, c->data, g);
            ext4_gd_add_free_inodes(c, gd, -1);
            if (is_dir) {
                ext4_gd_add_dirs(c, gd, 1);
            }
            if (ext4_bmp_write(c, bmap, c->data) != 0 ||
                ext4_gd_write(c, g, gd) != 0) {
                return FINTE_ERR_IO;
            }
            c->free_inodes--;
            c->sb_dirty = 1;
            *out = (uint32_t)(group_start + (uint32_t)bit + 1u);
            return 0;
        }
    }
    return FINTE_ERR_NOMEM;
}

static int ext4_free_inode(ext4_ctx_t *c, uint32_t ino, int is_dir)
{
    if (ino == 0 || ino > c->inodes_count) {
        return FINTE_ERR_INVAL;
    }
    uint32_t g = (ino - 1) / c->inodes_per_group;
    uint32_t bit = (ino - 1) % c->inodes_per_group;
    uint8_t gd[1024];
    if (ext4_gd_read(c, g, gd) != 0) {
        return FINTE_ERR_IO;
    }
    uint64_t bmap = rd32(gd + 4);
    if (c->desc_size >= 64) {
        bmap |= (uint64_t)rd32(gd + 0x24) << 32;
    }
    if (ext4_bmp_read(c, bmap, c->data) != 0) {
        return FINTE_ERR_IO;
    }
    bitmap_set(c->data, bit, 0);
    ext4_inode_bmp_csum(c, gd, c->data);
    ext4_update_unused(c, gd, c->data, g);
    ext4_gd_add_free_inodes(c, gd, 1);
    if (is_dir) {
        ext4_gd_add_dirs(c, gd, -1);
    }
    if (ext4_bmp_write(c, bmap, c->data) != 0 ||
        ext4_gd_write(c, g, gd) != 0) {
        return FINTE_ERR_IO;
    }
    c->free_inodes++;
    c->sb_dirty = 1;
    return 0;
}

static void ext4_inode_init(ext4_ctx_t *c, uint8_t *raw, uint16_t mode,
                            uint16_t links, uint64_t size, uint32_t blocks)
{
    finte_memset(raw, 0, c->inode_size);
    uint32_t now = ext4_now();
    wr16(raw + 0, mode);
    wr16(raw + 0x1A, links);
    wr32(raw + 0x08, now);
    wr32(raw + 0x0C, now);
    wr32(raw + 0x10, now);
    if (c->inode_size >= 0x98) {
        wr32(raw + 0x90, now);
    }
    wr32(raw + 4, (uint32_t)size);
    wr32(raw + 0x1C, blocks);
    wr32(raw + 0x20, EXT4_EXTENTS_FL);
    uint8_t *e = raw + 0x28;
    wr16(e, 0xF30A);
    wr16(e + 2, 0);
    wr16(e + 4, EXT4_EXT_MAX);
    wr16(e + 6, 0);
    wr32(e + 8, 0);
    if ((mode & 0xF000) == 0x8000) {
        wr32(raw + 0x6C, (uint32_t)(size >> 32));
    }
    if (c->inode_size > 128) {
        wr16(raw + 0x80, 32);
    }
}

static int ext4_extent_lookup(ext4_ctx_t *c, const ext4_inode_t *inode,
                              uint32_t logical, uint64_t *phys, int *uninit)
{
    uint8_t root[60];
    finte_memcpy(root, inode->block, sizeof(root));
    const uint8_t *node = root;
    uint32_t node_len = sizeof(root);
    uint8_t *heap = c->meta;
    uint32_t depth = 0;

    for (;;) {
        if (node_len < 12 || rd16(node) != EXT4_EXT_MAGIC) {
            return FINTE_ERR_IO;
        }
        uint16_t entries = rd16(node + 2);
        uint16_t max = rd16(node + 4);
        depth = rd16(node + 6);
        if (depth > 8 || 12u + (uint32_t)entries * 12u > node_len ||
            12u + (uint32_t)max * 12u > node_len) {
            return FINTE_ERR_IO;
        }
        if (depth == 0) {
            for (uint16_t i = 0; i < entries; i++) {
                const uint8_t *e = node + 12 + (uint32_t)i * 12;
                uint32_t first = rd32(e);
                uint16_t raw = rd16(e + 4);
                if (raw == 0) {
                    continue;
                }
                int u = raw > 32768;
                uint32_t len = u ? (uint32_t)(raw - 32768) : raw;
                uint64_t start = rd32(e + 8) |
                                 ((uint64_t)rd16(e + 6) << 32);
                if (logical >= first && logical - first < len) {
                    *phys = start + (logical - first);
                    *uninit = u;
                    if (*phys >= c->blocks_count) {
                        return FINTE_ERR_IO;
                    }
                    return 0;
                }
            }
            return FINTE_ERR_NOENT;
        }
        const uint8_t *chosen = NULL;
        for (uint16_t i = 0; i < entries; i++) {
            const uint8_t *e = node + 12 + (uint32_t)i * 12;
            uint32_t first = rd32(e);
            if (first <= logical) {
                chosen = e;
            } else {
                break;
            }
        }
        if (!chosen) {
            return FINTE_ERR_NOENT;
        }
        uint64_t child = rd32(chosen + 4) |
                         ((uint64_t)rd16(chosen + 8) << 32);
        if (ext4_read_block(c, child, heap) != 0) {
            return FINTE_ERR_IO;
        }
        node = heap;
        node_len = c->bs;
    }
}

static int ext4_bmap(ext4_ctx_t *c, const ext4_inode_t *inode,
                     uint32_t logical, uint64_t *phys, int *uninit)
{
    *uninit = 0;
    if (inode->flags & EXT4_EXTENTS_FL) {
        return ext4_extent_lookup(c, inode, logical, phys, uninit);
    }
    const uint8_t *b = inode->block;
    if (logical < 12) {
        uint32_t p = rd32(b + logical * 4);
        if (p == 0) {
            return FINTE_ERR_NOENT;
        }
        *phys = p;
        return 0;
    }
    if (logical < 12 + c->bs / 4) {
        uint32_t ind = rd32(b + 12 * 4);
        if (ind == 0) {
            return FINTE_ERR_NOENT;
        }
        uint8_t *tmp = c->data;
        if (ext4_read_block(c, ind, tmp) != 0) {
            return FINTE_ERR_IO;
        }
        uint32_t p = rd32(tmp + (logical - 12) * 4);
        if (p == 0) {
            return FINTE_ERR_NOENT;
        }
        *phys = p;
        return 0;
    }
    return FINTE_ERR_NOENT;
}

typedef struct ext4_run {
    uint32_t phys;
    uint32_t len;
} ext4_run_t;

static int ext4_extent_free(ext4_ctx_t *c, const ext4_inode_t *inode)
{
    if (!(inode->flags & EXT4_EXTENTS_FL)) {
        return FINTE_ERR_LIMIT;
    }
    const uint8_t *e = inode->block;
    if (rd16(e) != 0xF30A) {
        return FINTE_ERR_IO;
    }
    uint16_t depth = rd16(e + 6);
    uint16_t entries = rd16(e + 2);
    if (depth != 0 || entries > EXT4_EXT_MAX) {
        return FINTE_ERR_LIMIT; /* extent trees are read-only */
    }
    for (uint16_t i = 0; i < entries; i++) {
        const uint8_t *x = e + 12 + (uint32_t)i * 12;
        uint16_t raw = rd16(x + 4);
        uint32_t len = raw > 32768 ? (uint32_t)(raw - 32768) : raw;
        uint64_t start = rd32(x + 8) | ((uint64_t)rd16(x + 6) << 32);
        if (len && start) {
            int rc = ext4_free_blocks(c, start, len);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

static void ext4_inode_apply(ext4_ctx_t *c, const ext4_inode_t *ino,
                             uint8_t *raw)
{
    wr16(raw + 0, ino->mode);
    wr16(raw + 2, ino->uid);
    wr16(raw + 24, ino->gid);
    wr32(raw + 16, ino->mtime);
    wr16(raw + 0x1A, ino->links);
    wr32(raw + 4, (uint32_t)ino->size);
    if ((ino->mode & 0xF000) == 0x8000) {
        wr32(raw + 0x6C, (uint32_t)(ino->size >> 32));
    }
    wr32(raw + 0x1C, ino->blocks);
    wr32(raw + 0x20, ino->flags);
    finte_memcpy(raw + 0x28, ino->block, 60);
    (void)c;
}

static void ext4_extent_build(ext4_ctx_t *c, ext4_inode_t *ino,
                              const ext4_run_t *runs, uint32_t nruns)
{
    (void)c;
    finte_memset(ino->block, 0, sizeof(ino->block));
    uint8_t *e = ino->block;
    wr16(e, 0xF30A);
    wr16(e + 2, (uint16_t)nruns);
    wr16(e + 4, EXT4_EXT_MAX);
    wr16(e + 6, 0);
    wr32(e + 8, 0);
    uint32_t logical = 0;
    for (uint32_t i = 0; i < nruns; i++) {
        uint8_t *x = e + 12 + i * 12;
        wr32(x, logical);
        wr16(x + 4, (uint16_t)runs[i].len);
        wr16(x + 6, (uint16_t)((uint64_t)runs[i].phys >> 32));
        wr32(x + 8, (uint32_t)runs[i].phys);
        logical += runs[i].len;
    }
    ino->flags |= EXT4_EXTENTS_FL;
}

static void ext4_dir_csum(ext4_ctx_t *c, const ext4_inode_t *dir,
                          uint8_t *block)
{
    if (!c->metadata_csum) {
        return;
    }
    uint32_t crc = crc_run(c->csum_seed, dir->ino);
    crc = crc_run(crc, dir->generation);
    crc = crc32c(crc, block, c->bs - EXT4_DIR_TAIL);
    wr32(block + c->bs - 4, crc);
}

static int ext4_dir_write(ext4_ctx_t *c, const ext4_inode_t *dir,
                          uint64_t phys, uint8_t *block)
{
    uint8_t *tail = block + c->bs - EXT4_DIR_TAIL;
    wr32(tail, 0);
    wr16(tail + 4, EXT4_DIR_TAIL);
    tail[6] = 0;
    tail[7] = 0xDE;
    ext4_dir_csum(c, dir, block);
    return fdfs_write_bytes(c->fs, phys * c->bs, block, c->bs) == 0
               ? 0
               : FINTE_ERR_IO;
}

static void ext4_dirent_write(uint8_t *block, uint32_t off, uint16_t rec,
                              uint32_t ino, const char *name, uint8_t nlen,
                              uint8_t type)
{
    finte_memset(block + off, 0, rec);
    wr32(block + off, ino);
    wr16(block + off + 4, rec);
    block[off + 6] = nlen;
    block[off + 7] = type;
    if (nlen) {
        finte_memcpy(block + off + 8, name, nlen);
    }
}

static uint32_t ext4_dirent_need(uint8_t nlen)
{
    return (8u + nlen + 3u) & ~3u;
}

static int ext4_dir_lookup(ext4_ctx_t *c, const ext4_inode_t *dir,
                           const char *name, uint32_t *ino_out,
                           uint64_t *phys_out, uint32_t *off_out,
                           uint32_t *prev_out)
{
    uint64_t blocks = (dir->size + c->bs - 1) / c->bs;
    uint32_t want = (uint32_t)finte_strlen(name);
    if (blocks > 0x100000) {
        return FINTE_ERR_IO;
    }
    for (uint64_t bi = 0; bi < blocks; bi++) {
        uint64_t phys = 0;
        int uninit = 0;
        int rc = ext4_bmap(c, dir, (uint32_t)bi, &phys, &uninit);
        if (rc == FINTE_ERR_NOENT || uninit) {
            continue;
        }
        if (rc != 0) {
            return rc;
        }
        if (ext4_read_block(c, phys, c->data) != 0) {
            return FINTE_ERR_IO;
        }
        uint32_t off = 0;
        uint32_t prev = 0xFFFFFFFFu;
        while (off + 8 <= c->bs - EXT4_DIR_TAIL) {
            const uint8_t *e = c->data + off;
            uint16_t rec = rd16(e + 4);
            uint8_t nlen = e[6];
            if (rec < 8 || (rec & 3) || off + rec > c->bs - EXT4_DIR_TAIL) {
                break;
            }
            if (rd32(e) != 0 && nlen == want &&
                finte_memcmp(e + 8, name, want) == 0) {
                if (ino_out) *ino_out = rd32(e);
                if (phys_out) *phys_out = phys;
                if (off_out) *off_out = off;
                if (prev_out) *prev_out = prev;
                return 0;
            }
            prev = off;
            off += rec;
        }
    }
    return FINTE_ERR_NOENT;
}

static int ext4_dir_add(ext4_ctx_t *c, ext4_inode_t *dir, const char *name,
                        uint32_t ino, uint8_t type)
{
    if (dir->flags & EXT4_INDEX_FL) {
        return FINTE_ERR_LIMIT; /* indexed directories are read-only */
    }
    uint32_t nlen = (uint32_t)finte_strlen(name);
    if (nlen == 0 || nlen > 255) {
        return FINTE_ERR_INVAL;
    }
    uint32_t need = ext4_dirent_need((uint8_t)nlen);
    uint64_t blocks = (dir->size + c->bs - 1) / c->bs;
    for (uint64_t bi = 0; bi < blocks; bi++) {
        uint64_t phys = 0;
        int uninit = 0;
        int rc = ext4_bmap(c, dir, (uint32_t)bi, &phys, &uninit);
        if (rc == FINTE_ERR_NOENT || uninit) {
            continue;
        }
        if (rc != 0) {
            return rc;
        }
        if (ext4_read_block(c, phys, c->data) != 0) {
            return FINTE_ERR_IO;
        }
        uint32_t off = 0;
        while (off + 8 <= c->bs - EXT4_DIR_TAIL) {
            uint8_t *e = c->data + off;
            uint16_t rec = rd16(e + 4);
            uint8_t old_len = e[6];
            if (rec < 8 || (rec & 3) || off + rec > c->bs - EXT4_DIR_TAIL) {
                break;
            }
            uint32_t used = rd32(e) == 0 ? 0 : ext4_dirent_need(old_len);
            if (rec >= used + need) {
                if (used == 0) {
                    ext4_dirent_write(c->data, off, (uint16_t)need, ino,
                                      name, (uint8_t)nlen, type);
                    uint32_t left = rec - need;
                    if (left >= 8) {
                        ext4_dirent_write(c->data, off + need,
                                          (uint16_t)left, 0, "", 0, 0);
                    } else {
                        wr16(c->data + off + 4, rec);
                    }
                } else {
                    wr16(c->data + off + 4, (uint16_t)used);
                    ext4_dirent_write(c->data, off + used,
                                      (uint16_t)(rec - used), ino, name,
                                      (uint8_t)nlen, type);
                }
                return ext4_dir_write(c, dir, phys, c->data);
            }
            off += rec;
        }
    }

    /* Append a fresh directory block. */
    uint8_t *e = dir->block;
    if ((dir->flags & EXT4_EXTENTS_FL) == 0 || rd16(e) != 0xF30A ||
        rd16(e + 6) != 0 || rd16(e + 2) >= EXT4_EXT_MAX) {
        return FINTE_ERR_LIMIT;
    }
    uint32_t group = (dir->ino - 1) / c->inodes_per_group;
    uint32_t blk = 0;
    int rc = ext4_alloc_blocks(c, group, 1, &blk);
    if (rc != 0) {
        return rc;
    }
    uint16_t nruns = rd16(e + 2);
    uint32_t logical = (uint32_t)(blocks);
    if (nruns) {
        uint8_t *last = e + 12 + (uint32_t)(nruns - 1) * 12;
        uint64_t last_start = rd32(last + 8) |
                              ((uint64_t)rd16(last + 6) << 32);
        uint16_t last_len = rd16(last + 4);
        if (last_start + last_len == blk && last_len < 32767) {
            wr16(last + 4, (uint16_t)(last_len + 1));
        } else {
            uint8_t *x = e + 12 + (uint32_t)nruns * 12;
            wr32(x, logical);
            wr16(x + 4, 1);
            wr16(x + 6, (uint16_t)((uint64_t)blk >> 32));
            wr32(x + 8, blk);
            wr16(e + 2, (uint16_t)(nruns + 1));
        }
    } else {
        uint8_t *x = e + 12;
        wr32(x, 0);
        wr16(x + 4, 1);
        wr16(x + 6, (uint16_t)((uint64_t)blk >> 32));
        wr32(x + 8, blk);
        wr16(e + 2, 1);
    }
    dir->size += c->bs;
    dir->blocks += c->bs / 512;
    finte_memset(c->data, 0, c->bs);
    ext4_dirent_write(c->data, 0, (uint16_t)(c->bs - EXT4_DIR_TAIL), ino,
                      name, (uint8_t)nlen, type);
    return ext4_dir_write(c, dir, blk, c->data);
}

static int ext4_dir_remove(ext4_ctx_t *c, const ext4_inode_t *dir,
                           const char *name, uint32_t *ino_out)
{
    if (dir->flags & EXT4_INDEX_FL) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t phys = 0;
    uint32_t off = 0;
    uint32_t prev = 0;
    uint32_t ino = 0;
    int rc = ext4_dir_lookup(c, dir, name, &ino, &phys, &off, &prev);
    if (rc != 0) {
        return rc;
    }
    if (ext4_read_block(c, phys, c->data) != 0) {
        return FINTE_ERR_IO;
    }
    uint16_t rec = rd16(c->data + off + 4);
    if (prev != 0xFFFFFFFFu) {
        uint16_t prev_rec = rd16(c->data + prev + 4);
        wr16(c->data + prev + 4, (uint16_t)(prev_rec + rec));
    } else {
        wr32(c->data + off, 0);
        c->data[off + 6] = 0;
        c->data[off + 7] = 0;
    }
    rc = ext4_dir_write(c, dir, phys, c->data);
    if (rc == 0 && ino_out) {
        *ino_out = ino;
    }
    return rc;
}

static int ext4_dir_empty(ext4_ctx_t *c, const ext4_inode_t *dir)
{
    uint64_t blocks = (dir->size + c->bs - 1) / c->bs;
    for (uint64_t bi = 0; bi < blocks; bi++) {
        uint64_t phys = 0;
        int uninit = 0;
        int rc = ext4_bmap(c, dir, (uint32_t)bi, &phys, &uninit);
        if (rc == FINTE_ERR_NOENT || uninit) {
            continue;
        }
        if (rc != 0 || ext4_read_block(c, phys, c->data) != 0) {
            return FINTE_ERR_IO;
        }
        uint32_t off = 0;
        while (off + 8 <= c->bs - EXT4_DIR_TAIL) {
            const uint8_t *e = c->data + off;
            uint16_t rec = rd16(e + 4);
            uint8_t nlen = e[6];
            if (rec < 8 || (rec & 3) || off + rec > c->bs - EXT4_DIR_TAIL) {
                break;
            }
            if (rd32(e) != 0 &&
                !(nlen == 1 && e[8] == '.') &&
                !(nlen == 2 && e[8] == '.' && e[9] == '.')) {
                return FINTE_ERR_BUSY;
            }
            off += rec;
        }
    }
    return 0;
}

static int ext4_split_parent(const char *rel, char *parent, size_t pcap,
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
    if (nl == 0 || nl > 255 || nl + 1 > ncap) {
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

typedef struct ext4_dirent {
    uint32_t ino;
    const char *name;
    uint8_t name_len;
} ext4_dirent_t;

/* Scan every directory data block. htree index blocks carry one fake
 * dirent with rec_len covering the rest of the block, so they are skipped
 * automatically. */
static int ext4_dir_scan(ext4_ctx_t *c, const ext4_inode_t *dir,
                         const char *want, uint32_t *ino_out,
                         fdfs_dir_cb cb, void *cbctx)
{
    if ((dir->mode & 0xF000) != 0x4000) {
        return FINTE_ERR_TYPE;
    }
    uint64_t blocks = (dir->size + c->bs - 1) / c->bs;
    if (blocks > 0x100000) {
        return FINTE_ERR_IO;
    }
    char name[256];
    for (uint64_t bi = 0; bi < blocks; bi++) {
        uint64_t phys;
        int uninit = 0;
        int rc = ext4_bmap(c, dir, (uint32_t)bi, &phys, &uninit);
        if (rc == FINTE_ERR_NOENT) {
            continue;
        }
        if (rc != 0 || uninit) {
            if (rc != 0) {
                return rc;
            }
            continue;
        }
        if (ext4_read_block(c, phys, c->data) != 0) {
            return FINTE_ERR_IO;
        }
        uint32_t off = 0;
        while (off + 8 <= c->bs) {
            const uint8_t *e = c->data + off;
            uint32_t ino = rd32(e);
            uint16_t rec = rd16(e + 4);
            uint8_t nlen = e[6];
            if (rec < 8 || (rec & 3) || off + rec > c->bs) {
                break;
            }
            if (ino == 0 || nlen == 0 || (uint32_t)nlen > (uint32_t)rec - 8) {
                off += rec;
                continue;
            }
            const char *nm = (const char *)(e + 8);
            if (!(nlen == 1 && nm[0] == '.') &&
                !(nlen == 2 && nm[0] == '.' && nm[1] == '.')) {
                if (want) {
                    if (finte_strlen(want) == nlen &&
                        finte_memcmp(nm, want, nlen) == 0) {
                        *ino_out = ino;
                        return 0;
                    }
                } else if (cb) {
                    finte_memcpy(name, nm, nlen);
                    name[nlen] = 0;
                    ext4_inode_t child;
                    if (ext4_load_inode(c, ino, &child) == 0) {
                        fdfs_stat_t st;
                        st.size = child.size;
                        st.mode = (child.mode & 0xF000) == 0x4000
                                      ? FDISK_MODE_DIR : FDISK_MODE_FILE;
                        st.perm = child.mode & 07777u;
                        st.uid = child.uid;
                        st.gid = child.gid;
                        st.mtime = child.mtime;
                        cb(cbctx, name, &st);
                    }
                }
            }
            off += rec;
        }
    }
    return want ? FINTE_ERR_NOENT : 0;
}

static int ext4_resolve(ext4_ctx_t *c, const char *rel, ext4_inode_t *out)
{
    if (ext4_load_inode(c, 2, out) != 0) {
        return FINTE_ERR_IO;
    }
    const char *p = rel;
    char name[256];
    for (;;) {
        int more = fdfs_split_next(&p, name, sizeof(name));
        if (more < 0) {
            return more;
        }
        if (more == 0) {
            return 0;
        }
        if (finte_strcmp(name, ".") == 0) {
            continue;
        }
        if (finte_strcmp(name, "..") == 0) {
            return FINTE_ERR_NOENT;
        }
        uint32_t ino = 0;
        int rc = ext4_dir_scan(c, out, name, &ino, NULL, NULL);
        if (rc != 0) {
            return rc;
        }
        rc = ext4_load_inode(c, ino, out);
        if (rc != 0) {
            return rc;
        }
    }
}

static int ext4_mount(fdfs_t *fs)
{
    uint8_t sb[1024];
    if (fdfs_read_bytes(fs, 1024, sb, sizeof(sb)) != 0) {
        return FINTE_ERR_IO;
    }
    if (rd16(sb + 56) != EXT4_MAGIC) {
        return FINTE_ERR_TYPE;
    }
    uint32_t log_bs = rd32(sb + 24);
    if (log_bs > 6) {
        return FINTE_ERR_TYPE;
    }
    uint32_t bs = 1024u << log_bs;
    if (bs < 1024 || bs > EXT4_MAX_BLOCK || !is_power_of_two(bs)) {
        return FINTE_ERR_TYPE;
    }
    uint32_t incompat = rd32(sb + 96);
    uint32_t ro_compat = rd32(sb + 100);
    uint32_t compat = rd32(sb + 92);
    if ((incompat & ~EXT4_INCOMPAT_ALLOWED) ||
        (ro_compat & 0x00000200u)) { /* unsupported bigalloc */
        return FINTE_ERR_TYPE;
    }
    int metadata_csum = (ro_compat & EXT4_RO_COMPAT_METADATA_CSUM) != 0;
    uint32_t csum_seed = (incompat & EXT4_INCOMPAT_CSUM_SEED)
                             ? rd32(sb + 0x270)
                             : crc32c(0xFFFFFFFFu, sb + 0x68, 16);
    uint32_t rev = rd32(sb + 76);
    uint32_t inode_size = rev == 0 ? 128 : rd16(sb + 88);
    if (inode_size < 128 || inode_size > EXT4_MAX_INODE ||
        !is_power_of_two(inode_size)) {
        return FINTE_ERR_TYPE;
    }
    uint64_t blocks = rd32(sb + 4);
    if (incompat & EXT4_INCOMPAT_64BIT) {
        blocks |= (uint64_t)rd32(sb + 336) << 32;
    }
    uint32_t bpg = rd32(sb + 32);
    uint32_t ipg = rd32(sb + 40);
    uint32_t inodes = rd32(sb + 0);
    if (blocks == 0 || bpg == 0 || ipg == 0 || inodes == 0) {
        return FINTE_ERR_IO;
    }
    uint32_t desc_size = 32;
    if (incompat & EXT4_INCOMPAT_64BIT) {
        desc_size = rd16(sb + 254);
        if (desc_size == 0) {
            desc_size = 64;
        }
        if (desc_size < 32 || desc_size > 1024 || !is_power_of_two(desc_size)) {
            return FINTE_ERR_TYPE;
        }
    }
    uint64_t groups64 = (blocks + bpg - 1) / bpg;
    uint64_t igroups = (inodes + ipg - 1) / ipg;
    if (igroups > groups64) {
        groups64 = igroups;
    }
    if (groups64 == 0 || groups64 > 0x10000) {
        return FINTE_ERR_TYPE;
    }

    ext4_ctx_t *c = (ext4_ctx_t *)hal_pages_alloc(sizeof(*c));
    if (!c) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(c, 0, sizeof(*c));
    c->fs = fs;
    c->bs = bs;
    c->inodes_count = inodes;
    c->inodes_per_group = ipg;
    c->blocks_per_group = bpg;
    c->inode_size = inode_size;
    c->desc_size = desc_size;
    c->groups = (uint32_t)groups64;
    c->incompat = incompat;
    c->ro_compat = ro_compat;
    c->metadata_csum = metadata_csum;
    c->csum_seed = csum_seed;
    c->blocks_count = blocks;
    c->gdt_block = (bs == 1024) ? 2 : 1;
    c->first_data_block = rd32(sb + 0x14);
    c->state = rd16(sb + 0x3A);
    finte_memcpy(c->sb, sb, sizeof(c->sb));
    uint64_t free_blocks = rd32(sb + 12);
    if (incompat & EXT4_INCOMPAT_64BIT) {
        free_blocks |= (uint64_t)rd32(sb + 344) << 32;
    }
    c->free_blocks = free_blocks;
    c->free_inodes = rd32(sb + 0x10);
    size_t ln = 0;
    while (ln < sizeof(c->label) && ln < 16 && sb[120 + ln]) {
        char ch = (char)sb[120 + ln];
        c->label[ln] = (ch >= 32 && ch < 127) ? ch : '?';
        ln++;
    }
    c->label[ln] = 0;

    ext4_inode_t root;
    if (ext4_load_inode(c, 2, &root) != 0 ||
        (root.mode & 0xF000) != 0x4000) {
        hal_pages_free(c, sizeof(*c));
        return FINTE_ERR_IO;
    }
    fs->ctx = c;

    /* Writes need extent mapping, file-type directory entries and a clean
     * journal. A journal with s_start == 0 needs no recovery. */
    c->writable = (c->state & EXT4_VALID_FS) &&
                  (incompat & EXT4_INCOMPAT_EXTENTS) &&
                  (incompat & EXT4_INCOMPAT_FILETYPE) &&
                  c->bs <= EXT4_MAX_BLOCK;
    if (c->writable && (compat & EXT4_COMPAT_HAS_JOURNAL)) {
        ext4_inode_t jino;
        if (ext4_load_inode(c, 8, &jino) != 0 || jino.size == 0) {
            c->writable = 0;
        } else {
            uint64_t phys = 0;
            int uninit = 0;
            if (ext4_bmap(c, &jino, 0, &phys, &uninit) != 0 ||
                ext4_read_block(c, phys, c->data) != 0) {
                c->writable = 0;
            } else if (rd_be32(c->data) == 0xC03B3998u &&
                       rd_be32(c->data + 28) != 0) {
                c->writable = 0;
            }
        }
    }
    if (c->writable) {
        /* The superblock counters are a summary; the group descriptors are
         * updated with every bitmap change and are authoritative. */
        uint64_t fb = 0;
        uint32_t fi = 0;
        for (uint32_t g = 0; g < c->groups; g++) {
            uint8_t gd[1024];
            if (ext4_gd_read(c, g, gd) != 0) {
                c->writable = 0;
                break;
            }
            uint32_t bfree = rd16(gd + 0x0C);
            uint32_t ifree = rd16(gd + 0x0E);
            if (c->desc_size >= 64) {
                bfree |= (uint32_t)rd16(gd + 0x2C) << 16;
                ifree |= (uint32_t)rd16(gd + 0x2E) << 16;
            }
            fb += bfree;
            fi += ifree;
        }
        if (c->writable &&
            (fb != c->free_blocks || fi != c->free_inodes)) {
            c->free_blocks = fb;
            c->free_inodes = fi;
            c->sb_dirty = 1;
        }
    }
    return 0;
}

static int ext4_sync(void *ctx);

static void ext4_umount(void *ctx)
{
    if (ctx) {
        (void)ext4_sync(ctx);
        hal_pages_free(ctx, sizeof(ext4_ctx_t));
    }
}

static int ext4_stat(void *ctx, const char *rel, fdfs_stat_t *out)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    out->size = ino.size;
    out->mode = (ino.mode & 0xF000) == 0x4000 ? FDISK_MODE_DIR
                                                : FDISK_MODE_FILE;
    out->perm = ino.mode & 07777u;
    out->uid = ino.uid;
    out->gid = ino.gid;
    out->mtime = ino.mtime;
    return 0;
}

static int ext4_ls(void *ctx, const char *rel, fdfs_dir_cb cb, void *cbctx)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    return ext4_dir_scan(c, &ino, NULL, NULL, cb, cbctx);
}

static int64_t ext4_read(void *ctx, const char *rel, uint64_t off, void *buf,
                         size_t len)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    if ((ino.mode & 0xF000) != 0x8000) {
        return FINTE_ERR_TYPE;
    }
    if (off >= ino.size) {
        return 0;
    }
    uint64_t avail = ino.size - off;
    if (len > avail) {
        len = (size_t)avail;
    }
    uint8_t *out = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        uint64_t abs = off + done;
        uint32_t logical = (uint32_t)(abs / c->bs);
        uint32_t boff = (uint32_t)(abs % c->bs);
        uint32_t chunk = c->bs - boff;
        if (chunk > len - done) {
            chunk = (uint32_t)(len - done);
        }
        uint64_t phys = 0;
        int uninit = 0;
        rc = ext4_bmap(c, &ino, logical, &phys, &uninit);
        if (rc == FINTE_ERR_NOENT || uninit) {
            finte_memset(out + done, 0, chunk);
        } else if (rc != 0) {
            return rc;
        } else if (boff == 0 && chunk == c->bs) {
            if (fdfs_read_bytes(c->fs, phys * c->bs, out + done, chunk) != 0) {
                return FINTE_ERR_IO;
            }
        } else {
            if (ext4_read_block(c, phys, c->data) != 0) {
                return FINTE_ERR_IO;
            }
            finte_memcpy(out + done, c->data + boff, chunk);
        }
        done += chunk;
    }
    return (int64_t)done;
}

static int ext4_info(void *ctx, fdfs_info_t *out)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    finte_strlcpy(out->fstype, "ext4", sizeof(out->fstype));
    finte_strlcpy(out->label, c->label, sizeof(out->label));
    out->block_size = c->bs;
    out->total_bytes = c->blocks_count * c->bs;
    uint64_t used = 0;
    if (c->free_blocks < c->blocks_count) {
        used = (c->blocks_count - c->free_blocks) * c->bs;
    }
    out->used_bytes = used;
    out->free_bytes = c->free_blocks * c->bs;
    return 0;
}

static int ext4_read_inode_data(ext4_ctx_t *c, const ext4_inode_t *ino,
                                uint64_t off, void *buf, size_t len)
{
    uint8_t *out = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        uint64_t abs = off + done;
        uint32_t logical = (uint32_t)(abs / c->bs);
        uint32_t boff = (uint32_t)(abs % c->bs);
        uint32_t chunk = c->bs - boff;
        if (chunk > len - done) {
            chunk = (uint32_t)(len - done);
        }
        uint64_t phys = 0;
        int uninit = 0;
        int rc = ext4_bmap(c, ino, logical, &phys, &uninit);
        if (rc == FINTE_ERR_NOENT || uninit) {
            finte_memset(out + done, 0, chunk);
        } else if (rc != 0) {
            return rc;
        } else if (boff == 0 && chunk == c->bs) {
            if (fdfs_read_bytes(c->fs, phys * c->bs, out + done, chunk) != 0) {
                return FINTE_ERR_IO;
            }
        } else {
            if (ext4_read_block(c, phys, c->data) != 0) {
                return FINTE_ERR_IO;
            }
            finte_memcpy(out + done, c->data + boff, chunk);
        }
        done += chunk;
    }
    return 0;
}

static int ext4_write_inode_data(ext4_ctx_t *c, const ext4_inode_t *ino,
                                 uint64_t off, const void *buf, size_t len)
{
    const uint8_t *in = (const uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        uint64_t abs = off + done;
        uint32_t logical = (uint32_t)(abs / c->bs);
        uint32_t boff = (uint32_t)(abs % c->bs);
        uint32_t chunk = c->bs - boff;
        if (chunk > len - done) {
            chunk = (uint32_t)(len - done);
        }
        uint64_t phys = 0;
        int uninit = 0;
        int rc = ext4_bmap(c, ino, logical, &phys, &uninit);
        if (rc != 0 || uninit) {
            return FINTE_ERR_IO;
        }
        if (boff == 0 && chunk == c->bs) {
            if (fdfs_write_bytes(c->fs, phys * c->bs, in + done, chunk) != 0) {
                return FINTE_ERR_IO;
            }
        } else {
            if (ext4_read_block(c, phys, c->data) != 0) {
                return FINTE_ERR_IO;
            }
            finte_memcpy(c->data + boff, in + done, chunk);
            if (fdfs_write_bytes(c->fs, phys * c->bs, c->data, c->bs) != 0) {
                return FINTE_ERR_IO;
            }
        }
        done += chunk;
    }
    return 0;
}

static int ext4_alloc_runs(ext4_ctx_t *c, uint32_t group, uint32_t total,
                           ext4_run_t *runs, uint32_t *nruns)
{
    uint32_t got = 0;
    *nruns = 0;
    while (got < total) {
        if (*nruns >= EXT4_EXT_MAX) {
            break;
        }
        uint32_t want = total - got;
        uint32_t start = 0;
        while (want > 0 &&
               ext4_alloc_blocks(c, group, want, &start) != 0) {
            want--;
        }
        if (want == 0) {
            break;
        }
        runs[*nruns].phys = start;
        runs[*nruns].len = want;
        (*nruns)++;
        got += want;
    }
    if (got < total) {
        for (uint32_t i = 0; i < *nruns; i++) {
            (void)ext4_free_blocks(c, runs[i].phys, runs[i].len);
        }
        *nruns = 0;
        return FINTE_ERR_NOMEM;
    }
    return 0;
}

static int ext4_inode_sync(ext4_ctx_t *c, ext4_inode_t *ino)
{
    ext4_inode_apply(c, ino, c->raw);
    return ext4_inode_store(c, ino->ino, c->raw);
}

static int ext4_create(void *ctx, const char *rel, int is_dir)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    char pbuf[FDISK_PATH_MAX];
    char name[256];
    int rc = ext4_split_parent(rel, pbuf, sizeof(pbuf), name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    ext4_inode_t parent;
    rc = ext4_resolve(c, pbuf, &parent);
    if (rc != 0) {
        return rc;
    }
    if ((parent.mode & 0xF000) != 0x4000) {
        return FINTE_ERR_TYPE;
    }
    if (ext4_dir_lookup(c, &parent, name, NULL, NULL, NULL, NULL) == 0) {
        return FINTE_ERR_EXIST;
    }
    uint8_t praw[EXT4_MAX_INODE];
    finte_memcpy(praw, c->raw, c->inode_size);

    uint32_t group = (parent.ino - 1) / c->inodes_per_group;
    uint32_t child_ino = 0;
    rc = ext4_alloc_inode(c, group, is_dir, &child_ino);
    if (rc != 0) {
        return rc;
    }
    uint8_t craw[EXT4_MAX_INODE];
    ext4_inode_init(c, craw, is_dir ? 0x41ED : 0x81A4, is_dir ? 2 : 1, 0, 0);
    ext4_inode_t child;
    finte_memset(&child, 0, sizeof(child));
    child.ino = child_ino;
    child.mode = is_dir ? 0x41ED : 0x81A4;
    child.links = is_dir ? 2 : 1;
    child.mtime = ext4_now();
    child.flags = EXT4_EXTENTS_FL;
    uint32_t child_block = 0;
    if (is_dir) {
        rc = ext4_alloc_blocks(c, group, 1, &child_block);
        if (rc != 0) {
            (void)ext4_free_inode(c, child_ino, is_dir);
            return rc;
        }
        ext4_run_t run = { child_block, 1 };
        ext4_extent_build(c, &child, &run, 1);
        child.size = c->bs;
        child.blocks = c->bs / 512;
        finte_memcpy(craw + 0x28, child.block, 60);
        wr32(craw + 4, (uint32_t)child.size);
        wr32(craw + 0x1C, child.blocks);
        finte_memset(c->data, 0, c->bs);
        ext4_dirent_write(c->data, 0, 12, child_ino, ".", 1, 2);
        uint32_t rlen = c->bs - EXT4_DIR_TAIL - 12;
        ext4_dirent_write(c->data, 12, (uint16_t)rlen, parent.ino, "..", 2, 2);
        child.generation = 0;
        rc = ext4_dir_write(c, &child, child_block, c->data);
        if (rc != 0) {
            (void)ext4_free_blocks(c, child_block, 1);
            (void)ext4_free_inode(c, child_ino, is_dir);
            return rc;
        }
    }
    rc = ext4_inode_store(c, child_ino, craw);
    if (rc != 0) {
        return rc;
    }
    rc = ext4_dir_add(c, &parent, name, child_ino, is_dir ? 2 : 1);
    if (rc != 0) {
        if (is_dir) {
            (void)ext4_free_blocks(c, child_block, 1);
        }
        (void)ext4_free_inode(c, child_ino, is_dir);
        return rc;
    }
    if (is_dir) {
        parent.links++;
    }
    ext4_inode_apply(c, &parent, praw);
    return ext4_inode_store(c, parent.ino, praw);
}

static int ext4_unlink(void *ctx, const char *rel)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    char pbuf[FDISK_PATH_MAX];
    char name[256];
    int rc = ext4_split_parent(rel, pbuf, sizeof(pbuf), name, sizeof(name));
    if (rc != 0) {
        return rc;
    }
    ext4_inode_t parent;
    rc = ext4_resolve(c, pbuf, &parent);
    if (rc != 0) {
        return rc;
    }
    uint8_t praw[EXT4_MAX_INODE];
    finte_memcpy(praw, c->raw, c->inode_size);
    uint32_t child_ino = 0;
    rc = ext4_dir_lookup(c, &parent, name, &child_ino, NULL, NULL, NULL);
    if (rc != 0) {
        return rc;
    }
    ext4_inode_t child;
    rc = ext4_load_inode(c, child_ino, &child);
    if (rc != 0) {
        return rc;
    }
    int is_dir = (child.mode & 0xF000) == 0x4000;
    if (is_dir && ext4_dir_empty(c, &child) != 0) {
        return FINTE_ERR_BUSY;
    }
    const uint8_t *e = child.block;
    if (!(child.flags & EXT4_EXTENTS_FL) || rd16(e) != 0xF30A ||
        rd16(e + 6) != 0) {
        return FINTE_ERR_LIMIT;
    }
    rc = ext4_dir_remove(c, &parent, name, NULL);
    if (rc != 0) {
        return rc;
    }
    rc = ext4_extent_free(c, &child);
    if (rc != 0) {
        return rc;
    }
    wr16(c->raw + 0x1A, 0);
    wr32(c->raw + 0x04, 0);  /* size */
    wr32(c->raw + 0x6C, 0);  /* size high */
    wr32(c->raw + 0x1C, 0);  /* blocks */
    wr32(c->raw + 0x74, 0);  /* blocks high */
    finte_memset(c->raw + 0x28, 0, 60);
    wr32(c->raw + 0x14, EXT4_TIME); /* i_dtime */
    rc = ext4_inode_store(c, child_ino, c->raw);
    if (rc == 0) {
        rc = ext4_free_inode(c, child_ino, is_dir);
    }
    if (is_dir && parent.links) {
        parent.links--;
    }
    ext4_inode_apply(c, &parent, praw);
    if (ext4_inode_store(c, parent.ino, praw) != 0) {
        return FINTE_ERR_IO;
    }
    return rc;
}

static int ext4_dir_set_ino(ext4_ctx_t *c, const ext4_inode_t *dir,
                            const char *name, uint32_t ino)
{
    if (dir->flags & EXT4_INDEX_FL) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t phys = 0;
    uint32_t off = 0;
    int rc = ext4_dir_lookup(c, dir, name, NULL, &phys, &off, NULL);
    if (rc != 0) {
        return rc;
    }
    if (ext4_read_block(c, phys, c->data) != 0) {
        return FINTE_ERR_IO;
    }
    wr32(c->data + off, ino);
    return ext4_dir_write(c, dir, phys, c->data);
}

static int ext4_rename(void *ctx, const char *from, const char *to)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    char op[FDISK_PATH_MAX];
    char oname[256];
    char np[FDISK_PATH_MAX];
    char nname[256];
    if (ext4_split_parent(from, op, sizeof(op), oname, sizeof(oname)) != 0 ||
        ext4_split_parent(to, np, sizeof(np), nname, sizeof(nname)) != 0) {
        return FINTE_ERR_INVAL;
    }
    ext4_inode_t oldp;
    int rc = ext4_resolve(c, op, &oldp);
    if (rc != 0) {
        return rc;
    }
    uint8_t praw_old[EXT4_MAX_INODE];
    finte_memcpy(praw_old, c->raw, c->inode_size);
    uint32_t child_ino = 0;
    rc = ext4_dir_lookup(c, &oldp, oname, &child_ino, NULL, NULL, NULL);
    if (rc != 0) {
        return rc;
    }
    int same = finte_strcmp(op, np) == 0;
    ext4_inode_t newp;
    uint8_t praw_new[EXT4_MAX_INODE];
    if (same) {
        newp = oldp;
        finte_memcpy(praw_new, praw_old, c->inode_size);
    } else {
        rc = ext4_resolve(c, np, &newp);
        if (rc != 0) {
            return rc;
        }
        finte_memcpy(praw_new, c->raw, c->inode_size);
    }
    if ((newp.mode & 0xF000) != 0x4000) {
        return FINTE_ERR_TYPE;
    }
    if (ext4_dir_lookup(c, &newp, nname, NULL, NULL, NULL, NULL) == 0) {
        return FINTE_ERR_EXIST;
    }
    ext4_inode_t child;
    rc = ext4_load_inode(c, child_ino, &child);
    if (rc != 0) {
        return rc;
    }
    int is_dir = (child.mode & 0xF000) == 0x4000;
    if (is_dir && newp.ino == child_ino) {
        return FINTE_ERR_INVAL;
    }
    if (is_dir && (child.flags & EXT4_INDEX_FL)) {
        return FINTE_ERR_LIMIT;
    }
    rc = ext4_dir_remove(c, &oldp, oname, NULL);
    if (rc != 0) {
        return rc;
    }
    rc = ext4_dir_add(c, &newp, nname, child_ino, is_dir ? 2 : 1);
    if (rc != 0) {
        return rc;
    }
    if (is_dir) {
        rc = ext4_dir_set_ino(c, &child, "..", newp.ino);
        if (rc != 0) {
            return rc;
        }
        if (!same) {
            if (oldp.links) {
                oldp.links--;
            }
            newp.links++;
        }
    }
    ext4_inode_apply(c, &oldp, praw_old);
    if (ext4_inode_store(c, oldp.ino, praw_old) != 0) {
        return FINTE_ERR_IO;
    }
    ext4_inode_apply(c, &newp, praw_new);
    if (ext4_inode_store(c, newp.ino, praw_new) != 0) {
        return FINTE_ERR_IO;
    }
    return 0;
}

static int64_t ext4_write(void *ctx, const char *rel, uint64_t off,
                          const void *buf, size_t len)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    if ((ino.mode & 0xF000) != 0x8000) {
        return FINTE_ERR_TYPE;
    }
    ino.mtime = ext4_now();
    if (!(ino.flags & EXT4_EXTENTS_FL) || rd16(ino.block) != 0xF30A ||
        rd16(ino.block + 6) != 0) {
        return FINTE_ERR_LIMIT; /* extent trees are read-only */
    }
    if (off > EXT4_WRITE_MAX || len > EXT4_WRITE_MAX - off) {
        return FINTE_ERR_LIMIT;
    }
    uint64_t new_size = ino.size;
    if (off + len > new_size) {
        new_size = off + len;
    }
    if (new_size > EXT4_WRITE_MAX) {
        return FINTE_ERR_LIMIT;
    }
    if (len == 0) {
        return 0;
    }

    if (off == ino.size) {
        uint32_t old_blocks = (uint32_t)((ino.size + c->bs - 1) / c->bs);
        uint32_t new_blocks = (uint32_t)((new_size + c->bs - 1) / c->bs);
        ext4_inode_t ni = ino;
        int have = 0;
        if (new_blocks > old_blocks) {
            uint32_t add = new_blocks - old_blocks;
            uint8_t *e = ni.block;
            if (!(ni.flags & EXT4_EXTENTS_FL) || rd16(e) != 0xF30A ||
                rd16(e + 6) != 0) {
                return FINTE_ERR_LIMIT;
            }
            uint16_t entries = rd16(e + 2);
            uint32_t group = (ni.ino - 1) / c->inodes_per_group;
            if (entries) {
                uint8_t *last = ni.block + 12 + (uint32_t)(entries - 1) * 12;
                uint64_t last_start = rd32(last + 8) |
                                      ((uint64_t)rd16(last + 6) << 32);
                uint16_t last_len = rd16(last + 4);
                uint32_t got = 0;
                if (ext4_alloc_blocks(c, group, add, &got) == 0) {
                    if (got == last_start + last_len && last_len + add < 32768) {
                        wr16(last + 4, (uint16_t)(last_len + add));
                        have = 1;
                    } else {
                        (void)ext4_free_blocks(c, got, add);
                    }
                }
            }
            if (!have) {
                if (entries >= EXT4_EXT_MAX) {
                    return FINTE_ERR_LIMIT;
                }
                uint32_t start = 0;
                if (ext4_alloc_blocks(c, group, add, &start) != 0) {
                    return FINTE_ERR_NOMEM;
                }
                uint8_t *x = ni.block + 12 + (uint32_t)entries * 12;
                wr32(x, old_blocks);
                wr16(x + 4, (uint16_t)add);
                wr16(x + 6, (uint16_t)((uint64_t)start >> 32));
                wr32(x + 8, start);
                wr16(e + 2, (uint16_t)(entries + 1));
            }
            ni.flags |= EXT4_EXTENTS_FL;
            ni.size = new_size;
            ni.blocks = new_blocks * (c->bs / 512);
            rc = ext4_write_inode_data(c, &ni, off, buf, len);
            if (rc != 0) {
                return rc;
            }
            rc = ext4_inode_sync(c, &ni);
            return rc == 0 ? (int64_t)len : rc;
        }
        rc = ext4_write_inode_data(c, &ino, off, buf, len);
        if (rc != 0) {
            return rc;
        }
        if (new_size != ino.size) {
            ino.size = new_size;
            rc = ext4_inode_sync(c, &ino);
            if (rc != 0) {
                return rc;
            }
        } else {
            rc = ext4_inode_sync(c, &ino); /* persist mtime */
            if (rc != 0) {
                return rc;
            }
        }
        return (int64_t)len;
    }

    /* Overwrite or hole: rebuild the file from its old bytes and the new
     * range. This keeps the inode to one contiguous extent list. */
    uint32_t alloc = (uint32_t)((new_size + 4095u) & ~4095u);
    if (alloc == 0) {
        alloc = 4096;
    }
    uint8_t *tmp = (uint8_t *)hal_pages_alloc(alloc);
    if (!tmp) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(tmp, 0, (size_t)new_size);
    if (ino.size) {
        rc = ext4_read_inode_data(c, &ino, 0, tmp,
                                  (size_t)(ino.size < new_size ? ino.size
                                                               : new_size));
        if (rc != 0) {
            hal_pages_free(tmp, alloc);
            return rc;
        }
    }
    if (off > ino.size) {
        finte_memset(tmp + ino.size, 0, (size_t)(off - ino.size));
    }
    finte_memcpy(tmp + off, buf, len);
    ext4_inode_t ni = ino;
    finte_memset(ni.block, 0, sizeof(ni.block));
    uint32_t total = (uint32_t)((new_size + c->bs - 1) / c->bs);
    ext4_run_t runs[EXT4_EXT_MAX];
    uint32_t nruns = 0;
    uint32_t group = (ni.ino - 1) / c->inodes_per_group;
    if (total) {
        rc = ext4_alloc_runs(c, group, total, runs, &nruns);
        if (rc != 0) {
            hal_pages_free(tmp, alloc);
            return rc;
        }
    }
    rc = ext4_extent_free(c, &ino);
    if (rc != 0) {
        for (uint32_t i = 0; i < nruns; i++) {
            (void)ext4_free_blocks(c, runs[i].phys, runs[i].len);
        }
        hal_pages_free(tmp, alloc);
        return rc;
    }
    if (total) {
        ext4_extent_build(c, &ni, runs, nruns);
    }
    ni.size = new_size;
    ni.blocks = total * (c->bs / 512);
    rc = ext4_write_inode_data(c, &ni, 0, tmp, (size_t)new_size);
    if (rc == 0) {
        finte_memcpy(c->raw + 0x28, ni.block, 60);
        rc = ext4_inode_sync(c, &ni);
    }
    hal_pages_free(tmp, alloc);
    return rc == 0 ? (int64_t)len : rc;
}

static int ext4_truncate(void *ctx, const char *rel, uint64_t size)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    if (size > EXT4_WRITE_MAX) {
        return FINTE_ERR_LIMIT;
    }
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    if ((ino.mode & 0xF000) != 0x8000) {
        return FINTE_ERR_TYPE;
    }
    ino.mtime = ext4_now();
    if (!(ino.flags & EXT4_EXTENTS_FL) || rd16(ino.block) != 0xF30A ||
        rd16(ino.block + 6) != 0) {
        return FINTE_ERR_LIMIT;
    }
    if (size == ino.size) {
        return 0;
    }
    if (size == 0) {
        rc = ext4_extent_free(c, &ino);
        if (rc != 0) {
            return rc;
        }
        finte_memset(ino.block, 0, sizeof(ino.block));
        wr16(ino.block, 0xF30A);
        wr16(ino.block + 4, EXT4_EXT_MAX);
        ino.size = 0;
        ino.blocks = 0;
        finte_memcpy(c->raw + 0x28, ino.block, 60);
        return ext4_inode_sync(c, &ino);
    }
    uint32_t alloc = (uint32_t)((size + 4095u) & ~4095u);
    uint8_t *tmp = (uint8_t *)hal_pages_alloc(alloc);
    if (!tmp) {
        return FINTE_ERR_NOMEM;
    }
    finte_memset(tmp, 0, (size_t)size);
    if (ino.size) {
        rc = ext4_read_inode_data(c, &ino, 0, tmp,
                                  (size_t)(ino.size < size ? ino.size : size));
        if (rc != 0) {
            hal_pages_free(tmp, alloc);
            return rc;
        }
    }
    ext4_inode_t ni = ino;
    finte_memset(ni.block, 0, sizeof(ni.block));
    uint32_t total = (uint32_t)((size + c->bs - 1) / c->bs);
    ext4_run_t runs[EXT4_EXT_MAX];
    uint32_t nruns = 0;
    uint32_t group = (ni.ino - 1) / c->inodes_per_group;
    rc = ext4_alloc_runs(c, group, total, runs, &nruns);
    if (rc != 0) {
        hal_pages_free(tmp, alloc);
        return rc;
    }
    rc = ext4_extent_free(c, &ino);
    if (rc != 0) {
        for (uint32_t i = 0; i < nruns; i++) {
            (void)ext4_free_blocks(c, runs[i].phys, runs[i].len);
        }
        hal_pages_free(tmp, alloc);
        return rc;
    }
    ext4_extent_build(c, &ni, runs, nruns);
    ni.size = size;
    ni.blocks = total * (c->bs / 512);
    rc = ext4_write_inode_data(c, &ni, 0, tmp, (size_t)size);
    if (rc == 0) {
        finte_memcpy(c->raw + 0x28, ni.block, 60);
        rc = ext4_inode_sync(c, &ni);
    }
    hal_pages_free(tmp, alloc);
    return rc;
}

static int ext4_chmod(void *ctx, const char *rel, uint32_t perm)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    ino.mode = (uint16_t)((ino.mode & 0xF000u) | (perm & 07777u));
    return ext4_inode_sync(c, &ino);
}

static int ext4_chown(void *ctx, const char *rel, uint32_t uid, uint32_t gid)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    ext4_inode_t ino;
    int rc = ext4_resolve(c, rel, &ino);
    if (rc != 0) {
        return rc;
    }
    int mrc = ext4_mark_dirty(c);
    if (mrc != 0) {
        return mrc;
    }
    ino.uid = (uint16_t)uid;
    ino.gid = (uint16_t)gid;
    return ext4_inode_sync(c, &ino);
}

static int ext4_sync(void *ctx)
{
    ext4_ctx_t *c = (ext4_ctx_t *)ctx;
    if (!c || !c->writable) {
        return 0;
    }
    if ((c->state & EXT4_VALID_FS) && !c->sb_dirty) {
        return 0;
    }
    c->state |= EXT4_VALID_FS;
    c->sb_dirty = 1;
    return ext4_sb_write(c);
}

const fdfs_ops_t fdfs_ext4 = {
    "ext4",
    ext4_mount,
    ext4_umount,
    ext4_stat,
    ext4_ls,
    ext4_read,
    ext4_info,
    ext4_create,
    ext4_unlink,
    ext4_rename,
    ext4_write,
    ext4_truncate,
    ext4_chmod,
    ext4_chown,
    ext4_sync,
};
