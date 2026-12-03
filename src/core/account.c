/* Multi-user account database, password check and session credentials. */
#include "finte/finte.h"
#include "finte/account.h"
#include "finte/disk.h"

#define ACCOUNT_FILE_MAX 2048u

static facct_user_t g_users[FACCT_MAX_USERS];
static uint32_t g_user_count;

static uint32_t g_uid;
static uint32_t g_gid;
static char g_name[32];
static char g_home[FDISK_PATH_MAX];

static uint32_t rotr(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static void sha256_block(const uint8_t *p, uint32_t h[8])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[i * 4] << 24) |
               ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) |
               (uint32_t)p[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + s1 + ch + k[i] + w[i];
        uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

static void sha256(const uint8_t *data, uint32_t len, uint8_t out[32])
{
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint32_t off = 0;
    while (len - off >= 64) {
        sha256_block(data + off, h);
        off += 64;
    }
    uint8_t tail[128];
    uint32_t rem = len - off;
    for (uint32_t i = 0; i < rem; i++) {
        tail[i] = data[off + i];
    }
    tail[rem] = 0x80;
    uint32_t bytes = rem + 1;
    if (bytes > 56) {
        for (uint32_t i = bytes; i < 128; i++) {
            tail[i] = 0;
        }
        bytes = 128;
    } else {
        for (uint32_t i = bytes; i < 64; i++) {
            tail[i] = 0;
        }
        bytes = 64;
    }
    uint64_t bits = (uint64_t)len * 8u;
    for (int i = 0; i < 8; i++) {
        tail[bytes - 1 - i] = (uint8_t)(bits >> (i * 8));
    }
    for (uint32_t i = 0; i < bytes; i += 64) {
        sha256_block(tail + i, h);
    }
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)h[i];
    }
}

static void hash_password(const char *password, char out[65])
{
    uint8_t digest[32];
    const char *hex = "0123456789abcdef";
    sha256((const uint8_t *)password, (uint32_t)finte_strlen(password),
           digest);
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out[64] = 0;
}

static int read_account_file(const char *path, char *buf, size_t cap)
{
    fdfs_stat_t st;
    if (finte_disk_stat(path, &st) != 0 || st.mode != FDISK_MODE_FILE ||
        st.size == 0 || st.size >= cap) {
        return -1;
    }
    int64_t n = finte_disk_read(path, 0, buf, (size_t)st.size);
    if (n != (int64_t)st.size) {
        return -1;
    }
    buf[st.size] = 0;
    return 0;
}

static int parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) {
        return -1;
    }
    uint32_t v = 0;
    while (*s) {
        if (*s < '0' || *s > '9') {
            return -1;
        }
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    *out = v;
    return 0;
}

static void copy_field(const char **p, char *out, size_t cap, char sep)
{
    size_t n = 0;
    while (**p && **p != sep) {
        if (n + 1 < cap) {
            out[n++] = **p;
        }
        (*p)++;
    }
    out[n] = 0;
    if (**p == sep) {
        (*p)++;
    }
}

int finte_account_load(void)
{
    g_user_count = 0;
    char buf[ACCOUNT_FILE_MAX];
    if (read_account_file("/etc/passwd", buf, sizeof(buf)) != 0) {
        return FINTE_ERR_NOENT;
    }
    const char *p = buf;
    while (*p && g_user_count < FACCT_MAX_USERS) {
        const char *line = p;
        while (*p && *p != '\n') {
            p++;
        }
        if (*p == '\n') {
            p++;
        }
        if (*line == 0 || *line == '#' || *line == '\n') {
            continue;
        }
        facct_user_t *u = &g_users[g_user_count];
        finte_memset(u, 0, sizeof(*u));
        const char *q = line;
        copy_field(&q, u->name, sizeof(u->name), ':');
        char field[32];
        copy_field(&q, field, sizeof(field), ':');
        if (parse_u32(field, &u->uid) != 0) {
            continue;
        }
        copy_field(&q, field, sizeof(field), ':');
        if (parse_u32(field, &u->gid) != 0) {
            continue;
        }
        copy_field(&q, u->home, sizeof(u->home), ':');
        if (!u->name[0] || !u->home[0]) {
            continue;
        }
        g_user_count++;
    }

    if (read_account_file("/etc/shadow", buf, sizeof(buf)) == 0) {
        p = buf;
        while (*p) {
            const char *line = p;
            while (*p && *p != '\n') {
                p++;
            }
            if (*p == '\n') {
                p++;
            }
            if (*line == 0 || *line == '#' || *line == '\n') {
                continue;
            }
            char name[32];
            char hash[65];
            const char *q = line;
            copy_field(&q, name, sizeof(name), ':');
            copy_field(&q, hash, sizeof(hash), ':');
            for (uint32_t i = 0; i < g_user_count; i++) {
                if (finte_strcmp(g_users[i].name, name) == 0) {
                    finte_strlcpy(g_users[i].hash, hash,
                                  sizeof(g_users[i].hash));
                    break;
                }
            }
        }
    }
    return 0;
}

static facct_user_t *find_user(const char *name)
{
    for (uint32_t i = 0; i < g_user_count; i++) {
        if (finte_strcmp(g_users[i].name, name) == 0) {
            return &g_users[i];
        }
    }
    return NULL;
}

void finte_account_reset(void)
{
    g_uid = 0;
    g_gid = 0;
    finte_strlcpy(g_name, "root", sizeof(g_name));
    finte_strlcpy(g_home, "/root", sizeof(g_home));
}

int finte_account_login(const char *name, const char *password)
{
    if (!name || !password) {
        return FINTE_ERR_INVAL;
    }
    if (finte_account_load() != 0) {
        /* No account database: retain the historical root-only behavior. */
        if (finte_strcmp(name, "root") == 0 && password[0] == 0) {
            finte_account_reset();
            return 0;
        }
        return FINTE_ERR_NOENT;
    }
    facct_user_t *u = find_user(name);
    if (!u) {
        return FINTE_ERR_NOENT;
    }
    char hash[65];
    hash_password(password, hash);
    if (u->hash[0]) {
        if (finte_strcmp(u->hash, hash) != 0) {
            return FINTE_ERR_PERM;
        }
    } else if (u->uid != 0 || password[0] != 0) {
        return FINTE_ERR_PERM;
    }
    g_uid = u->uid;
    g_gid = u->gid;
    finte_strlcpy(g_name, u->name, sizeof(g_name));
    finte_strlcpy(g_home, u->home, sizeof(g_home));
    return 0;
}

uint32_t finte_account_uid(void)
{
    return g_uid;
}

uint32_t finte_account_gid(void)
{
    return g_gid;
}

const char *finte_account_name(void)
{
    return g_name;
}

const char *finte_account_home(void)
{
    return g_home;
}

int finte_account_is_root(void)
{
    return g_uid == 0;
}

static uint32_t account_bits_as(const fdfs_stat_t *st, uint32_t uid,
                                uint32_t gid)
{
    if (uid == 0) {
        return 7;
    }
    uint32_t perm = st->perm ? st->perm
                             : (st->mode == FDISK_MODE_DIR ? 0755u : 0644u);
    if (st->uid == uid) {
        return (perm >> 6) & 7u;
    }
    if (st->gid == gid) {
        return (perm >> 3) & 7u;
    }
    return perm & 7u;
}

static int account_check_path_as(uint32_t uid, uint32_t gid, const char *path,
                                 uint32_t access)
{
    if (!path || path[0] != '/') {
        return FINTE_ERR_INVAL;
    }
    if (uid == 0) {
        return 0;
    }
    char prefix[FDISK_PATH_MAX];
    size_t pn = 0;
    prefix[pn++] = '/';
    prefix[pn] = 0;
    const char *p = path;
    while (*p == '/') {
        p++;
    }
    if (!*p) {
        fdfs_stat_t st;
        if (finte_disk_stat("/", &st) != 0) {
            return FINTE_ERR_NOENT;
        }
        return (account_bits_as(&st, uid, gid) & access) == access
                   ? 0
                   : FINTE_ERR_PERM;
    }
    while (*p) {
        const char *start = p;
        while (*p && *p != '/') {
            p++;
        }
        size_t len = (size_t)(p - start);
        if (pn > 1) {
            prefix[pn++] = '/';
        }
        if (pn + len + 1 >= sizeof(prefix)) {
            return FINTE_ERR_RANGE;
        }
        finte_memcpy(prefix + pn, start, len);
        pn += len;
        prefix[pn] = 0;
        while (*p == '/') {
            p++;
        }
        int last = (*p == 0);
        fdfs_stat_t st;
        int rc = finte_disk_stat(prefix, &st);
        if (rc != 0) {
            return rc;
        }
        uint32_t need = last ? access : 1u;
        if ((account_bits_as(&st, uid, gid) & need) != need) {
            return FINTE_ERR_PERM;
        }
        if (!last && st.mode != FDISK_MODE_DIR) {
            return FINTE_ERR_TYPE;
        }
    }
    return 0;
}

static int account_parent(const char *path, char *parent, size_t cap)
{
    finte_strlcpy(parent, path, cap);
    char *slash = parent;
    char *last = NULL;
    while (*slash) {
        if (*slash == '/') {
            last = slash;
        }
        slash++;
    }
    if (!last) {
        return -1;
    }
    if (last == parent) {
        parent[1] = 0;
    } else {
        *last = 0;
    }
    return 0;
}

static int account_check_create_as(uint32_t uid, uint32_t gid,
                                   const char *path, int is_dir)
{
    if (!path || path[0] != '/') {
        return FINTE_ERR_INVAL;
    }
    if (uid == 0) {
        return 0;
    }
    char parent[FDISK_PATH_MAX];
    if (account_parent(path, parent, sizeof(parent)) != 0) {
        return FINTE_ERR_INVAL;
    }
    fdfs_stat_t st;
    if (finte_disk_stat(path, &st) == 0) {
        if (is_dir) {
            return FINTE_ERR_EXIST;
        }
        return account_check_path_as(uid, gid, path, 2);
    }
    return account_check_path_as(uid, gid, parent, 3);
}

int finte_account_check_path(const char *path, uint32_t access)
{
    return account_check_path_as(g_uid, g_gid, path, access);
}

int finte_account_check_create(const char *path, int is_dir)
{
    return account_check_create_as(g_uid, g_gid, path, is_dir);
}

int finte_account_check_parent(const char *path, uint32_t access)
{
    if (!path || path[0] != '/') {
        return FINTE_ERR_INVAL;
    }
    char parent[FDISK_PATH_MAX];
    if (account_parent(path, parent, sizeof(parent)) != 0) {
        return FINTE_ERR_INVAL;
    }
    return finte_account_check_path(parent, access);
}

int finte_account_check_path_as(uint32_t uid, uint32_t gid,
                                const char *path, uint32_t access)
{
    return account_check_path_as(uid, gid, path, access);
}

int finte_account_check_create_as(uint32_t uid, uint32_t gid,
                                  const char *path, int is_dir)
{
    return account_check_create_as(uid, gid, path, is_dir);
}
