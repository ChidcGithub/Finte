/* Finter built-in Fresco graphics/track runtime (part of libfinte.a).
 *
 * Finter programs call these gfx_* / track_* built-in runtime functions
 * directly; no per-program bridge source or native declarations are needed.
 * Finter owns game rules, input decoding, fixed-point physics, AI progress,
 * lap counting and HUD values.  This runtime renders the 3D chase scene with
 * Fresco (full 24-bit colour), draws HUD/title/finish overlays as Fresco 2D
 * primitives and text sprites, and blits the framebuffer through the Finte
 * UEFI GOP console path.  The render size adapts at startup: accelerated
 * machines get 256x160, emulated TCG boots get a compact 160x100 mode so the
 * game stays responsive.  Key polling uses the release-aware console event
 * command so held keys stay held until released.
 */
#include <fresco.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "syscall.h"

#define SYS_FCNTL 72
#define F_CONSOLE_POLL_EVENT 104
#define F_CONSOLE_GFX_INFO   110
#define F_CONSOLE_GFX_BEGIN  111
#define F_CONSOLE_GFX_BLIT   112
#define F_CONSOLE_GFX_END    113
#define SYS_SLEEP 201

#define MAX_W 256
#define MAX_H 160
#define FAST_W 160
#define FAST_H 100

#define TRACK_COUNT 4
#define TRACK_N 128
#define TRACK_TABLE_N 256
#define CURB_W 0.55f
#define PROG_PERIOD 100000.0f
#define START_PROG 95225
#define START_LANE_CM (-140)
#define AI_COUNT 3

#define KEY_UP 0x101
#define KEY_DOWN 0x102
#define KEY_LEFT 0x103
#define KEY_RIGHT 0x104

/* ------------------------------------------------------------------ math */
static float b_fabs(float x) { return x < 0.0f ? -x : x; }

static float b_sqrt(float x)
{
    if (!(x > 0.0f)) return 0.0f;
    union { float f; uint32_t u; } v;
    v.f = x;
    v.u = 0x1FBD1DF5u + (v.u >> 1);
    float r = v.f;
    r = 0.5f * (r + x / r);
    r = 0.5f * (r + x / r);
    r = 0.5f * (r + x / r);
    r = 0.5f * (r + x / r);
    r = 0.5f * (r + x / r);
    return r;
}

static int b_floor(float x)
{
    int i = (int)x;
    if ((float)i > x) i--;
    return i;
}

static void b_sincos(float x, float *s, float *c)
{
    const float pi = 3.14159265358979323846f;
    const float two_pi = 6.28318530717958647692f;
    float k = (x + pi) / two_pi;
    x -= (float)b_floor(k) * two_pi;
    float sc = 1.0f;
    if (x > pi * 0.5f) { x = pi - x; sc = -1.0f; }
    else if (x < -pi * 0.5f) { x = -pi - x; sc = -1.0f; }
    float x2 = x * x;
    float sp = x * (1.0f - x2 / 6.0f *
                    (1.0f - x2 / 20.0f *
                     (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
    float cp = 1.0f - x2 * 0.5f *
                         (1.0f - x2 / 12.0f *
                          (1.0f - x2 / 30.0f * (1.0f - x2 / 56.0f)));
    *s = sp;
    *c = cp * sc;
}

static float b_atan2(float y, float x)
{
    const float pi = 3.14159265358979323846f;
    const float half_pi = 1.57079632679489661923f;
    if (x == 0.0f && y == 0.0f) return 0.0f;
    float ax = b_fabs(x), ay = b_fabs(y);
    float t = ay > ax ? ax / ay : ay / (ax > 1e-20f ? ax : 1e-20f);
    float t2 = t * t;
    float a = t * (0.9998660f + t2 * (-0.3302995f +
                 t2 * (0.1801410f + t2 * (-0.0851330f + t2 * 0.0208351f))));
    if (ay > ax) a = half_pi - a;
    if (x < 0.0f) a = pi - a;
    if (y < 0.0f) a = -a;
    return a;
}

static float b_lerp(float a, float b, float t) { return a + (b - a) * t; }

/* ------------------------------------------------------------- tracks */
#define TRACK_PI 3.14159265358979323846f

/* Half-circuit segment list; the full closed loop applies the same list
 * twice (second pass is a 180-degree rotation, so every track closes
 * exactly).  radius == 0 is a straight of length len; otherwise it is a
 * left (+) / right (-) arc of radius metres and deg degrees. */
typedef struct {
    float len;
    float radius;
    float deg;
} track_seg_t;

typedef struct {
    const char *name;
    const track_seg_t *segs;
    int nseg;
    float half_w;
    uint32_t c_ground, c_road, c_sky_top, c_sky_bot;
    uint32_t c_leaf, c_roof, c_curb_a, c_curb_b;
} track_def_t;

static const track_seg_t g_segs_sunset[] = {
    { 5, 0, 0 }, { 0, 8.0f, 50 }, { 3, 0, 0 }, { 0, 7.0f, -30 },
    { 3, 0, 0 }, { 0, 8.0f, 65 }, { 2, 0, 0 }, { 0, 7.0f, -35 },
    { 2, 0, 0 }, { 0, 7.0f, 85 }, { 3, 0, 0 }, { 0, 6.5f, -45 },
    { 4, 0, 0 }, { 0, 7.0f, 90 }, { 12, 0, 0 },
};
static const track_seg_t g_segs_harbor[] = {
    { 6, 0, 0 }, { 0, 7.5f, 90 }, { 4, 0, 0 }, { 0, 6.5f, -90 },
    { 3, 0, 0 }, { 0, 6.0f, 90 }, { 4, 0, 0 }, { 0, 7.5f, 90 },
    { 13, 0, 0 },
};
static const track_seg_t g_segs_alpine[] = {
    { 7, 0, 0 }, { 0, 7.5f, 80 }, { 4, 0, 0 }, { 0, 6.5f, -60 },
    { 3, 0, 0 }, { 0, 6.5f, 80 }, { 2, 0, 0 }, { 0, 6.5f, -60 },
    { 2, 0, 0 }, { 0, 7.0f, 140 }, { 13, 0, 0 },
};
static const track_seg_t g_segs_canyon[] = {
    { 7, 0, 0 }, { 0, 10.0f, 70 }, { 4, 0, 0 }, { 0, 8.0f, -40 },
    { 3, 0, 0 }, { 0, 8.0f, 65 }, { 3, 0, 0 }, { 0, 7.0f, -40 },
    { 3, 0, 0 }, { 0, 8.0f, 125 }, { 13, 0, 0 },
};

static const track_def_t g_tracks[TRACK_COUNT] = {
    { "SUNSET CIRCUIT", g_segs_sunset,
      (int)(sizeof(g_segs_sunset) / sizeof(g_segs_sunset[0])), 3.6f,
      0x2E7A41, 0x454A54, 0x2A1C54, 0xF59B5A,
      0x236B35, 0xC24B2A, 0xE52820, 0xF5F2EC },
    { "HARBOR GP", g_segs_harbor,
      (int)(sizeof(g_segs_harbor) / sizeof(g_segs_harbor[0])), 3.3f,
      0x1C7B63, 0x3E4956, 0x07356B, 0x7CC8E8,
      0x1E8B3C, 0x2E6FA8, 0x2E8FD8, 0xF0F4F8 },
    { "ALPINE TWIST", g_segs_alpine,
      (int)(sizeof(g_segs_alpine) / sizeof(g_segs_alpine[0])), 3.4f,
      0xC9D5E2, 0x3B4656, 0x0B2A66, 0xA7D4EE,
      0x1B5C3B, 0x7A3B2E, 0xD9342A, 0xF4F7FA },
    { "CANYON RUN", g_segs_canyon,
      (int)(sizeof(g_segs_canyon) / sizeof(g_segs_canyon[0])), 3.5f,
      0xB38A55, 0x4C4748, 0x2A103F, 0xE98745,
      0x4A7A34, 0xA84C2E, 0xF2B632, 0xF5F0E0 },
};

typedef struct {
    float x, z, tx, tz, rx, rz;
} track_sample_t;

static track_sample_t g_tbl[TRACK_TABLE_N];
static int g_lane_tbl[TRACK_TABLE_N];
static int g_limit_tbl[TRACK_TABLE_N];
static float g_track_len_m = 150.0f;
static float g_min_x = -30.0f, g_max_x = 30.0f;
static float g_min_z = -30.0f, g_max_z = 30.0f;
static int g_track_id = -1;
static int g_track_ready;
static float g_half_w = 3.5f;
static fre_color_t g_pal_ground, g_pal_road, g_pal_sky_top, g_pal_sky_bot;
static fre_color_t g_pal_leaf, g_pal_roof, g_pal_curb_a, g_pal_curb_b;

static fre_color_t hex_color(uint32_t c)
{
    return fre_color_rgb((float)((c >> 16) & 255u) / 255.0f,
                         (float)((c >> 8) & 255u) / 255.0f,
                         (float)(c & 255u) / 255.0f);
}

static float track_seg_len(const track_seg_t *sg)
{
    if (sg->radius <= 0.0f) {
        return sg->len;
    }
    return sg->radius * b_fabs(sg->deg) * TRACK_PI / 180.0f;
}

static void track_advance(const track_seg_t *sg, float dist,
                          float *x, float *z, float *h)
{
    float sh, ch;
    b_sincos(*h, &sh, &ch);
    if (sg->radius <= 0.0f) {
        *x += ch * dist;
        *z += sh * dist;
        return;
    }
    float sign = sg->deg >= 0.0f ? 1.0f : -1.0f;
    float ang = sign * dist / sg->radius;
    float nx = -sh, nz = ch;
    float cx = *x + sign * nx * sg->radius;
    float cz = *z + sign * nz * sg->radius;
    float ox = *x - cx, oz = *z - cz;
    float sa, ca;
    b_sincos(ang, &sa, &ca);
    *x = cx + ox * ca - oz * sa;
    *z = cz + ox * sa + oz * ca;
    *h += ang;
}

static void track_build_table(void)
{
    const track_def_t *td = &g_tracks[g_track_id];
    float half_len = 0.0f;
    for (int i = 0; i < td->nseg; i++) {
        half_len += track_seg_len(&td->segs[i]);
    }
    g_track_len_m = half_len * 2.0f;
    float step = g_track_len_m / (float)TRACK_TABLE_N;
    int total_segs = td->nseg * 2;
    int seg_i = 0;
    float seg_start = 0.0f;
    float seg_len = track_seg_len(&td->segs[0]);
    float x = 0.0f, z = 0.0f, h = 0.0f;
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        float target = (float)i * step;
        while (seg_i < total_segs - 1 && target > seg_start + seg_len) {
            track_advance(&td->segs[seg_i % td->nseg], seg_len, &x, &z, &h);
            seg_start += seg_len;
            seg_i++;
            seg_len = track_seg_len(&td->segs[seg_i % td->nseg]);
        }
        float lx = x, lz = z, lh = h;
        track_advance(&td->segs[seg_i % td->nseg], target - seg_start,
                      &lx, &lz, &lh);
        float sh, ch;
        b_sincos(lh, &sh, &ch);
        g_tbl[i].x = lx;
        g_tbl[i].z = lz;
        g_tbl[i].tx = ch;
        g_tbl[i].tz = sh;
        g_tbl[i].rx = -sh;
        g_tbl[i].rz = ch;
    }
    float minx = 1e9f, maxx = -1e9f, minz = 1e9f, maxz = -1e9f;
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        if (g_tbl[i].x < minx) minx = g_tbl[i].x;
        if (g_tbl[i].x > maxx) maxx = g_tbl[i].x;
        if (g_tbl[i].z < minz) minz = g_tbl[i].z;
        if (g_tbl[i].z > maxz) maxz = g_tbl[i].z;
    }
    float cx = (minx + maxx) * 0.5f;
    float cz = (minz + maxz) * 0.5f;
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        g_tbl[i].x -= cx;
        g_tbl[i].z -= cz;
    }
    g_min_x = minx - cx;
    g_max_x = maxx - cx;
    g_min_z = minz - cz;
    g_max_z = maxz - cz;

    float raw[TRACK_TABLE_N];
    float lane[TRACK_TABLE_N];
    float tmp[TRACK_TABLE_N];
    float ds = g_track_len_m / (float)TRACK_TABLE_N;
    float maxshift = 0.42f * td->half_w;
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        int prev = (i + TRACK_TABLE_N - 1) % TRACK_TABLE_N;
        int next = (i + 1) % TRACK_TABLE_N;
        float dtx = (g_tbl[next].tx - g_tbl[prev].tx) / (2.0f * ds);
        float dtz = (g_tbl[next].tz - g_tbl[prev].tz) / (2.0f * ds);
        float k = dtx * g_tbl[i].rx + dtz * g_tbl[i].rz;
        float R = 1.0f / (b_fabs(k) + 1e-5f);
        float v = R * 1.55f;
        if (v > 17.0f) v = 17.0f;
        if (v < 2.0f) v = 2.0f;
        raw[i] = v;
        float lv = k * 45.0f;
        if (lv > maxshift) lv = maxshift;
        if (lv < -maxshift) lv = -maxshift;
        lane[i] = lv;
    }
    for (int pass = 0; pass < 3; pass++) {
        for (int i = TRACK_TABLE_N - 1; i >= 0; i--) {
            int j = (i + 1) % TRACK_TABLE_N;
            float lim = b_sqrt(raw[j] * raw[j] + 2.0f * 7.5f * ds);
            if (lim < raw[i]) raw[i] = lim;
        }
    }
    for (int pass = 0; pass < 5; pass++) {
        for (int i = 0; i < TRACK_TABLE_N; i++) {
            int prev = (i + TRACK_TABLE_N - 1) % TRACK_TABLE_N;
            int next = (i + 1) % TRACK_TABLE_N;
            tmp[i] = (lane[prev] + 2.0f * lane[i] + lane[next]) * 0.25f;
        }
        for (int i = 0; i < TRACK_TABLE_N; i++) {
            lane[i] = tmp[i];
        }
    }
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        int v = (int)(raw[i] * (1000.0f / 17.0f) + 0.5f);
        if (v < 250) v = 250;
        if (v > 1000) v = 1000;
        g_limit_tbl[i] = v;
        float lv = lane[i] * 100.0f;
        g_lane_tbl[i] = (int)(lv >= 0.0f ? lv + 0.5f : lv - 0.5f);
    }
}

static void track_prepare(void)
{
    const track_def_t *td = &g_tracks[g_track_id];
    g_half_w = td->half_w;
    g_pal_ground = hex_color(td->c_ground);
    g_pal_road = hex_color(td->c_road);
    g_pal_sky_top = hex_color(td->c_sky_top);
    g_pal_sky_bot = hex_color(td->c_sky_bot);
    g_pal_leaf = hex_color(td->c_leaf);
    g_pal_roof = hex_color(td->c_roof);
    g_pal_curb_a = hex_color(td->c_curb_a);
    g_pal_curb_b = hex_color(td->c_curb_b);
    track_build_table();
}

static int track_lookup_i(const int *tab, int prog)
{
    prog = ((prog % 100000) + 100000) % 100000;
    float f = (float)prog * ((float)TRACK_TABLE_N / PROG_PERIOD);
    int i = b_floor(f);
    float t = f - (float)i;
    if (i < 0) { i = 0; t = 0.0f; }
    if (i >= TRACK_TABLE_N) { i = TRACK_TABLE_N - 1; t = 0.0f; }
    int j = (i + 1) % TRACK_TABLE_N;
    float v = (float)tab[i] + ((float)tab[j] - (float)tab[i]) * t;
    return (int)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

static void track_query(float px_cm, float pz_cm, int *prog_out,
                        int *lat_cm_out)
{
    float x = px_cm * 0.01f, z = pz_cm * 0.01f;
    float best = 1e30f;
    int bi = 0;
    float bt = 0.0f;
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        int j = (i + 1) % TRACK_TABLE_N;
        float ax = g_tbl[i].x, az = g_tbl[i].z;
        float vx = g_tbl[j].x - ax, vz = g_tbl[j].z - az;
        float len2 = vx * vx + vz * vz;
        float t = len2 > 1e-9f
                      ? ((x - ax) * vx + (z - az) * vz) / len2
                      : 0.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        float cx = ax + vx * t, cz = az + vz * t;
        float dx = x - cx, dz = z - cz;
        float d2 = dx * dx + dz * dz;
        if (d2 < best) {
            best = d2;
            bi = i;
            bt = t;
        }
    }
    int bj = (bi + 1) % TRACK_TABLE_N;
    float ax = g_tbl[bi].x, az = g_tbl[bi].z;
    float vx = g_tbl[bj].x - ax, vz = g_tbl[bj].z - az;
    float cx = ax + vx * bt, cz = az + vz * bt;
    float rx = b_lerp(g_tbl[bi].rx, g_tbl[bj].rx, bt);
    float rz = b_lerp(g_tbl[bi].rz, g_tbl[bj].rz, bt);
    float nl = b_sqrt(rx * rx + rz * rz);
    if (nl > 1e-6f) {
        rx /= nl;
        rz /= nl;
    }
    float lat = (x - cx) * rx + (z - cz) * rz;
    int prog = (int)(((float)bi + bt) *
                     ((float)PROG_PERIOD / (float)TRACK_TABLE_N));
    if (prog < 0) prog = 0;
    if (prog >= 100000) prog = 99999;
    int lat_cm = (int)(lat * 100.0f + (lat >= 0.0f ? 0.5f : -0.5f));
    if (lat_cm < -4900) lat_cm = -4900;
    if (lat_cm > 4900) lat_cm = 4900;
    *prog_out = prog;
    *lat_cm_out = lat_cm;
}

static int track_clear_point(float x, float z, float margin)
{
    float clear = g_half_w + margin;
    float cl2 = clear * clear;
    for (int i = 0; i < TRACK_TABLE_N; i++) {
        float dx = x - g_tbl[i].x, dz = z - g_tbl[i].z;
        if (dx * dx + dz * dz < cl2) {
            return 0;
        }
    }
    return 1;
}

static void track_at(float prog, float lane_m, float *x, float *z,
                     float *tx, float *tz)
{
    prog = prog - b_floor(prog / PROG_PERIOD) * PROG_PERIOD;
    if (prog < 0.0f) prog += PROG_PERIOD;
    float f = prog * ((float)TRACK_TABLE_N / PROG_PERIOD);
    int i = b_floor(f);
    float t = f - (float)i;
    if (i < 0) { i = 0; t = 0.0f; }
    if (i >= TRACK_TABLE_N) { i = TRACK_TABLE_N - 1; t = 0.0f; }
    int j = (i + 1) % TRACK_TABLE_N;
    float cx = b_lerp(g_tbl[i].x, g_tbl[j].x, t);
    float cz = b_lerp(g_tbl[i].z, g_tbl[j].z, t);
    float dx = b_lerp(g_tbl[i].tx, g_tbl[j].tx, t);
    float dz = b_lerp(g_tbl[i].tz, g_tbl[j].tz, t);
    float len = b_sqrt(dx * dx + dz * dz);
    if (len < 1e-6f) len = 1.0f;
    dx /= len;
    dz /= len;
    float rx = -dz, rz = dx;
    *x = cx + rx * lane_m;
    *z = cz + rz * lane_m;
    if (tx) *tx = dx;
    if (tz) *tz = dz;
}

/* ------------------------------------------------------------ minimap map */
static void mini_map(float wx, float wz, int w, int h,
                     float *ox, float *oy)
{
    float cx = (g_min_x + g_max_x) * 0.5f;
    float cz = (g_min_z + g_max_z) * 0.5f;
    float sx = (float)(w - 10) / (g_max_x - g_min_x + 1e-4f);
    float sz = (float)(h - 10) / (g_max_z - g_min_z + 1e-4f);
    float sc = sx < sz ? sx : sz;
    *ox = (float)w * 0.5f + (wx - cx) * sc;
    *oy = (float)h * 0.5f + (wz - cz) * sc;
}

/* ------------------------------------------------------------- state */
typedef struct {
    int px, pz, fx, fz, speed;
    int ai_prog[AI_COUNT];
    int ai_lane[AI_COUNT];
    int lap, pos, race_ms, lap_ms, best_ms;
    int mode, offroad, auto_mode;
    int orbit_ms;
} race_state_t;

static race_state_t g_state;

typedef struct {
    fre_vertex_t *v;
    uint32_t *idx;
    int vc, vcap, ic, icap;
    int oom;
} mb_t;

static int g_inited;
static int g_rw = MAX_W, g_rh = MAX_H, g_compact;
static int g_mini_w = 60, g_mini_h = 64;
static uint8_t *g_out_buf;
static int g_work_ms;
static long mono_ns(void) { return fuser_syscall(200, 0, 0, 0); }
static fre_target_t *g_target;
static fre_cmd_buffer_t *g_cmd;
static fre_texture_t *g_font_tex;
static fre_target_t *g_mini_target;
static fre_mesh_t *g_ground;
static fre_mesh_t *g_road;
static fre_mesh_t *g_curbs;
static fre_mesh_t *g_arch;
static fre_mesh_t *g_scenery;
static fre_mesh_t *g_cars[4];
static fre_mesh_t *g_shadow;
static int g_glyph_map[128];
static fre_sampler_t g_near_sampler;

/* ---------------------------------------------------------- mesh builder */
static void mb_free(mb_t *b)
{
    free(b->v);
    free(b->idx);
    b->v = NULL;
    b->idx = NULL;
}

static int mb_need_v(mb_t *b)
{
    if (b->vc < b->vcap) return 1;
    int cap = b->vcap ? b->vcap * 2 : 256;
    fre_vertex_t *nv = (fre_vertex_t *)realloc(b->v, sizeof(fre_vertex_t) *
                                                       (size_t)cap);
    if (!nv) { b->oom = 1; return 0; }
    b->v = nv;
    b->vcap = cap;
    return 1;
}

static int mb_need_i(mb_t *b)
{
    if (b->ic < b->icap) return 1;
    int cap = b->icap ? b->icap * 2 : 512;
    uint32_t *ni = (uint32_t *)realloc(b->idx, sizeof(uint32_t) *
                                                    (size_t)cap);
    if (!ni) { b->oom = 1; return 0; }
    b->idx = ni;
    b->icap = cap;
    return 1;
}

static int mb_vertex(mb_t *b, fre_vec3_t p, fre_vec3_t n, fre_vec2_t uv,
                     fre_color_t col)
{
    if (!mb_need_v(b)) return -1;
    int i = b->vc++;
    b->v[i].pos = p;
    b->v[i].normal = n;
    b->v[i].uv = uv;
    b->v[i].color = col;
    return i;
}

static void mb_index(mb_t *b, int i)
{
    if (!mb_need_i(b)) return;
    b->idx[b->ic++] = (uint32_t)i;
}

static void mb_quad(mb_t *b, fre_vec3_t p0, fre_vec3_t p1, fre_vec3_t p2,
                    fre_vec3_t p3, fre_vec3_t n, fre_color_t c)
{
    fre_vec2_t uv = fre_v2(0, 0);
    int a = mb_vertex(b, p0, n, uv, c);
    int d = mb_vertex(b, p1, n, uv, c);
    int e = mb_vertex(b, p2, n, uv, c);
    int f = mb_vertex(b, p3, n, uv, c);
    if (a < 0 || d < 0 || e < 0 || f < 0) return;
    mb_index(b, a); mb_index(b, d); mb_index(b, e);
    mb_index(b, a); mb_index(b, e); mb_index(b, f);
}

static const float CUBE_P[6][4][3] = {
    { { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 } },
    { { 1, -1, -1 }, { -1, -1, -1 }, { -1, 1, -1 }, { 1, 1, -1 } },
    { { 1, -1, 1 }, { 1, -1, -1 }, { 1, 1, -1 }, { 1, 1, 1 } },
    { { -1, -1, -1 }, { -1, -1, 1 }, { -1, 1, 1 }, { -1, 1, -1 } },
    { { -1, 1, 1 }, { 1, 1, 1 }, { 1, 1, -1 }, { -1, 1, -1 } },
    { { -1, -1, -1 }, { 1, -1, -1 }, { 1, -1, 1 }, { -1, -1, 1 } }
};
static const float CUBE_N[6][3] = {
    { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 },
    { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }
};
static const float CUBE_UV[4][2] = {
    { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 }
};

static void mb_box(mb_t *b, float cx, float cy, float cz, float sx, float sy,
                   float sz, fre_color_t col)
{
    /* Baked per-face shading (top brightest, local front -z lit, rear/sides
     * darker).  The game draws vertex-coloured meshes with the cheap unlit
     * Fresco path, avoiding per-pixel lighting maths on emulated CPUs. */
    static const float FACE_SHADE[6] = {
        0.78f, 0.96f, 0.68f, 0.68f, 1.00f, 0.42f
    };
    for (int f = 0; f < 6; f++) {
        int base = b->vc;
        fre_vec3_t n = fre_v3(CUBE_N[f][0], CUBE_N[f][1], CUBE_N[f][2]);
        fre_color_t sc = fre_color_rgba(col.r * FACE_SHADE[f],
                                         col.g * FACE_SHADE[f],
                                         col.b * FACE_SHADE[f], col.a);
        for (int i = 0; i < 4; i++) {
            fre_vec3_t p = fre_v3(cx + CUBE_P[f][i][0] * sx * 0.5f,
                                  cy + CUBE_P[f][i][1] * sy * 0.5f,
                                  cz + CUBE_P[f][i][2] * sz * 0.5f);
            fre_vec2_t uv = fre_v2(CUBE_UV[i][0], CUBE_UV[i][1]);
            if (mb_vertex(b, p, n, uv, sc) < 0) return;
        }
        mb_index(b, base + 0); mb_index(b, base + 1); mb_index(b, base + 2);
        mb_index(b, base + 0); mb_index(b, base + 2); mb_index(b, base + 3);
    }
}

static fre_mesh_t *mb_finish(mb_t *b)
{
    if (b->oom) { mb_free(b); return NULL; }
    fre_mesh_t *m = fre_mesh_create(b->v, b->vc, b->idx, b->ic);
    mb_free(b);
    return m;
}

/* ----------------------------------------------------------- textures */
#if 0
static uint32_t hash_u32(uint32_t x, uint32_t y, uint32_t salt)
{
    uint32_t h = x * 374761393u + y * 668265263u + salt * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return h;
}

static int clamp_u8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

static fre_texture_t *make_grass_texture(void)
{
    uint8_t data[64 * 64 * 4];
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            int j = (int)(hash_u32((uint32_t)x, (uint32_t)y, 17) & 31u) - 15;
            int stripe = ((x / 8 + y / 8) & 1) ? 14 : 0;
            int r = 32 + stripe / 2 + j / 2;
            int g = 132 + stripe + j;
            int b = 48 + stripe / 3 + j / 2;
            uint8_t *p = &data[(y * 64 + x) * 4];
            p[0] = (uint8_t)clamp_u8(r);
            p[1] = (uint8_t)clamp_u8(g);
            p[2] = (uint8_t)clamp_u8(b);
            p[3] = 255;
        }
    }
    return fre_texture_create(64, 64, data);
}

static fre_texture_t *make_asphalt_texture(void)
{
    uint8_t data[64 * 64 * 4];
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            int j = (int)(hash_u32((uint32_t)x, (uint32_t)y, 99) & 31u) - 15;
            int base = 64 + j;
            int r = base, g = base + 3, b = base + 10;
            if (x < 3 || x >= 61) {
                r = g = b = 238;
            } else if (x >= 30 && x <= 33 && (y % 32) < 15) {
                r = g = b = 246;
            }
            uint8_t *p = &data[(y * 64 + x) * 4];
            p[0] = (uint8_t)clamp_u8(r);
            p[1] = (uint8_t)clamp_u8(g);
            p[2] = (uint8_t)clamp_u8(b);
            p[3] = 255;
        }
    }
    return fre_texture_create(64, 64, data);
}

static fre_texture_t *make_sky_texture(void)
{
    uint8_t *data = (uint8_t *)malloc(VIEW_W * VIEW_H * 4);
    if (!data) return NULL;
    for (int y = 0; y < VIEW_H; y++) {
        float t = (float)y / (float)(VIEW_H - 1);
        float rr = b_lerp(8.0f, 128.0f, t);
        float gg = b_lerp(24.0f, 156.0f, t);
        float bb = b_lerp(86.0f, 210.0f, t);
        for (int x = 0; x < VIEW_W; x++) {
            float r = rr, g = gg, bl = bb;
            float dx = (float)x - 252.0f;
            float dy = (float)y - 42.0f;
            float d = b_sqrt(dx * dx + dy * dy);
            if (d < 34.0f) {
                float k = 1.0f - d / 34.0f;
                float a = k * k * 0.55f;
                r = r * (1.0f - a) + 255.0f * a;
                g = g * (1.0f - a) + 150.0f * a;
                bl = bl * (1.0f - a) + 50.0f * a;
            }
            if (d < 11.0f) {
                float a = 1.0f - d / 11.0f;
                a = a * a * 0.9f;
                r = r * (1.0f - a) + 255.0f * a;
                g = g * (1.0f - a) + 235.0f * a;
                bl = bl * (1.0f - a) + 140.0f * a;
            }
            uint8_t *p = &data[(y * VIEW_W + x) * 4];
            p[0] = (uint8_t)clamp_u8((int)r);
            p[1] = (uint8_t)clamp_u8((int)g);
            p[2] = (uint8_t)clamp_u8((int)bl);
            p[3] = 255;
        }
    }
    fre_texture_t *t = fre_texture_create(VIEW_W, VIEW_H, data);
    free(data);
    return t;
}
#endif

/* ------------------------------------------------------------- font */
typedef struct { char c; uint8_t rows[7]; } glyph_t;
static const glyph_t GLYPHS[] = {
    { '0', { 0x0E,0x11,0x13,0x15,0x19,0x11,0x0E } },
    { '1', { 0x04,0x0C,0x04,0x04,0x04,0x04,0x0E } },
    { '2', { 0x0E,0x11,0x01,0x02,0x04,0x08,0x1F } },
    { '3', { 0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E } },
    { '4', { 0x02,0x06,0x0A,0x12,0x1F,0x02,0x02 } },
    { '5', { 0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E } },
    { '6', { 0x06,0x08,0x10,0x1E,0x11,0x11,0x0E } },
    { '7', { 0x1F,0x01,0x02,0x04,0x08,0x08,0x08 } },
    { '8', { 0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E } },
    { '9', { 0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C } },
    { 'A', { 0x0E,0x11,0x11,0x1F,0x11,0x11,0x11 } },
    { 'B', { 0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E } },
    { 'C', { 0x0E,0x11,0x10,0x10,0x10,0x11,0x0E } },
    { 'D', { 0x1C,0x12,0x11,0x11,0x11,0x12,0x1C } },
    { 'E', { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F } },
    { 'F', { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x10 } },
    { 'G', { 0x0E,0x11,0x10,0x17,0x11,0x11,0x0F } },
    { 'H', { 0x11,0x11,0x11,0x1F,0x11,0x11,0x11 } },
    { 'I', { 0x0E,0x04,0x04,0x04,0x04,0x04,0x0E } },
    { 'J', { 0x07,0x02,0x02,0x02,0x02,0x12,0x0C } },
    { 'K', { 0x11,0x12,0x14,0x18,0x14,0x12,0x11 } },
    { 'L', { 0x10,0x10,0x10,0x10,0x10,0x10,0x1F } },
    { 'M', { 0x11,0x1B,0x15,0x15,0x11,0x11,0x11 } },
    { 'N', { 0x11,0x19,0x15,0x13,0x11,0x11,0x11 } },
    { 'O', { 0x0E,0x11,0x11,0x11,0x11,0x11,0x0E } },
    { 'P', { 0x1E,0x11,0x11,0x1E,0x10,0x10,0x10 } },
    { 'Q', { 0x0E,0x11,0x11,0x11,0x15,0x12,0x0D } },
    { 'R', { 0x1E,0x11,0x11,0x1E,0x14,0x12,0x11 } },
    { 'S', { 0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E } },
    { 'T', { 0x1F,0x04,0x04,0x04,0x04,0x04,0x04 } },
    { 'U', { 0x11,0x11,0x11,0x11,0x11,0x11,0x0E } },
    { 'V', { 0x11,0x11,0x11,0x11,0x11,0x0A,0x04 } },
    { 'W', { 0x11,0x11,0x11,0x15,0x15,0x1B,0x11 } },
    { 'X', { 0x11,0x11,0x0A,0x04,0x0A,0x11,0x11 } },
    { 'Y', { 0x11,0x11,0x0A,0x04,0x04,0x04,0x04 } },
    { 'Z', { 0x1F,0x01,0x02,0x04,0x08,0x10,0x1F } },
    { ':', { 0x00,0x04,0x04,0x00,0x04,0x04,0x00 } },
    { '.', { 0x00,0x00,0x00,0x00,0x00,0x06,0x06 } },
    { '/', { 0x01,0x02,0x02,0x04,0x08,0x08,0x10 } },
    { '-', { 0x00,0x00,0x00,0x1F,0x00,0x00,0x00 } },
    { '!', { 0x04,0x04,0x04,0x04,0x04,0x00,0x04 } },
    { ',', { 0x00,0x00,0x00,0x00,0x06,0x04,0x08 } },
    { '+', { 0x00,0x04,0x04,0x1F,0x04,0x04,0x00 } }
};
#define GLYPH_COUNT ((int)(sizeof(GLYPHS) / sizeof(GLYPHS[0])))

static fre_texture_t *make_font_texture(void)
{
    uint8_t data[128 * 32 * 4];
    memset(data, 0, sizeof(data));
    for (int i = 0; i < GLYPH_COUNT; i++) {
        int gx = (i % 16) * 8;
        int gy = (i / 16) * 8;
        for (int row = 0; row < 7; row++) {
            uint8_t bits = GLYPHS[i].rows[row];
            for (int col = 0; col < 5; col++) {
                if (bits & (1u << (4 - col))) {
                    uint8_t *p = &data[((gy + row) * 128 + gx + col) * 4];
                    p[0] = p[1] = p[2] = 255;
                    p[3] = 255;
                }
            }
        }
    }
    for (int i = 0; i < 128; i++) g_glyph_map[i] = -1;
    for (int i = 0; i < GLYPH_COUNT; i++) {
        unsigned char c = (unsigned char)GLYPHS[i].c;
        if (c < 128) g_glyph_map[c] = i;
        if (c >= 'A' && c <= 'Z') g_glyph_map[c + 32] = i;
    }
    return fre_texture_create(128, 32, data);
}

/* --------------------------------------------------------- geometry */
static fre_mesh_t *make_ground(void)
{
    fre_vertex_t v[4];
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    fre_vec3_t n = fre_v3(0, 1, 0);
    fre_color_t c = fre_color_rgb(1, 1, 1);
    fre_vec3_t p[4] = {
        fre_v3(-90, 0, -90), fre_v3(-90, 0, 90),
        fre_v3(90, 0, 90), fre_v3(90, 0, -90)
    };
    fre_vec2_t uv[4] = {
        fre_v2(0, 0), fre_v2(0, 24), fre_v2(24, 24), fre_v2(24, 0)
    };
    for (int i = 0; i < 4; i++) {
        v[i].pos = p[i]; v[i].normal = n; v[i].uv = uv[i]; v[i].color = c;
    }
    return fre_mesh_create(v, 4, idx, 6);
}

static fre_mesh_t *make_road(void)
{
    fre_vertex_t *v = (fre_vertex_t *)malloc(sizeof(fre_vertex_t) *
                                             (TRACK_N + 1) * 2);
    uint32_t *idx = (uint32_t *)malloc(sizeof(uint32_t) * TRACK_N * 6);
    if (!v || !idx) { free(v); free(idx); return NULL; }
    fre_color_t white = fre_color_rgb(1, 1, 1);
    fre_vec3_t up = fre_v3(0, 1, 0);
    float dist = 0.0f, lx = 0, lz = 0;
    for (int i = 0; i <= TRACK_N; i++) {
        float prog = (float)(i % TRACK_N) * (PROG_PERIOD / TRACK_N);
        float cx, cz, tx, tz;
        track_at(prog, 0.0f, &cx, &cz, &tx, &tz);
        if (i > 0) {
            float dx = cx - lx, dz = cz - lz;
            dist += b_sqrt(dx * dx + dz * dz);
        }
        lx = cx; lz = cz;
        float rx = -tz, rz = tx;
        float vv = dist / 6.0f;
        int k = i * 2;
        v[k].pos = fre_v3(cx - rx * g_half_w, 0.04f, cz - rz * g_half_w);
        v[k].normal = up; v[k].uv = fre_v2(0.0f, vv); v[k].color = white;
        v[k + 1].pos = fre_v3(cx + rx * g_half_w, 0.04f,
                              cz + rz * g_half_w);
        v[k + 1].normal = up; v[k + 1].uv = fre_v2(1.0f, vv);
        v[k + 1].color = white;
    }
    for (int i = 0; i < TRACK_N; i++) {
        int k = i * 2;
        uint32_t *q = &idx[i * 6];
        q[0] = (uint32_t)k; q[1] = (uint32_t)(k + 1);
        q[2] = (uint32_t)(k + 2); q[3] = (uint32_t)k;
        q[4] = (uint32_t)(k + 2); q[5] = (uint32_t)(k + 3);
    }
    fre_mesh_t *m = fre_mesh_create(v, (TRACK_N + 1) * 2, idx,
                                    TRACK_N * 6);
    free(v); free(idx);
    return m;
}

static fre_mesh_t *make_curbs(void)
{
    mb_t b;
    memset(&b, 0, sizeof(b));
    fre_color_t white = fre_color_rgb(0.95f, 0.95f, 0.95f);
    for (int i = 0; i < TRACK_N; i++) {
        float p0 = (float)i * (PROG_PERIOD / TRACK_N);
        float p1 = (float)(i + 1) * (PROG_PERIOD / TRACK_N);
        float c0x, c0z, t0x, t0z, c1x, c1z, t1x, t1z;
        track_at(p0, 0.0f, &c0x, &c0z, &t0x, &t0z);
        track_at(p1, 0.0f, &c1x, &c1z, &t1x, &t1z);
        float r0x = -t0z, r0z = t0x;
        float r1x = -t1z, r1z = t1x;
        int red = ((i / 2) & 1) == 0;
        fre_color_t col = red ? g_pal_curb_a : g_pal_curb_b;
        for (int side = -1; side <= 1; side += 2) {
            float a = (float)side * g_half_w;
            float e = (float)side * (g_half_w + CURB_W);
            fre_vec3_t p00 = fre_v3(c0x + r0x * a, 0.062f, c0z + r0z * a);
            fre_vec3_t p01 = fre_v3(c0x + r0x * e, 0.062f, c0z + r0z * e);
            fre_vec3_t p10 = fre_v3(c1x + r1x * a, 0.062f, c1z + r1z * a);
            fre_vec3_t p11 = fre_v3(c1x + r1x * e, 0.062f, c1z + r1z * e);
            if (side < 0)
                mb_quad(&b, p00, p10, p11, p01, fre_v3(0, 1, 0), col);
            else
                mb_quad(&b, p00, p01, p11, p10, fre_v3(0, 1, 0), col);
            /* Thin white edge line just inside each road edge. */
            float ia = (float)side * (g_half_w - 0.24f);
            float ie = (float)side * (g_half_w - 0.06f);
            fre_vec3_t q00 = fre_v3(c0x + r0x * ia, 0.054f, c0z + r0z * ia);
            fre_vec3_t q01 = fre_v3(c0x + r0x * ie, 0.054f, c0z + r0z * ie);
            fre_vec3_t q10 = fre_v3(c1x + r1x * ia, 0.054f, c1z + r1z * ia);
            fre_vec3_t q11 = fre_v3(c1x + r1x * ie, 0.054f, c1z + r1z * ie);
            if (side < 0)
                mb_quad(&b, q00, q10, q11, q01, fre_v3(0, 1, 0), white);
            else
                mb_quad(&b, q00, q01, q11, q10, fre_v3(0, 1, 0), white);
        }
        /* Dashed center line: 2.1 m dash / 2.1 m gap. */
        if ((i & 1) == 0) {
            float cw = 0.16f;
            fre_vec3_t d00 = fre_v3(c0x - r0x * cw, 0.055f, c0z - r0z * cw);
            fre_vec3_t d01 = fre_v3(c0x + r0x * cw, 0.055f, c0z + r0z * cw);
            fre_vec3_t d10 = fre_v3(c1x - r1x * cw, 0.055f, c1z - r1z * cw);
            fre_vec3_t d11 = fre_v3(c1x + r1x * cw, 0.055f, c1z + r1z * cw);
            mb_quad(&b, d00, d10, d11, d01, fre_v3(0, 1, 0), white);
        }
    }
    return mb_finish(&b);
}

static fre_mesh_t *make_arch(void)
{
    mb_t b;
    memset(&b, 0, sizeof(b));
    fre_color_t red = fre_color_rgb(0.92f, 0.10f, 0.08f);
    fre_color_t white = fre_color_rgb(0.96f, 0.96f, 0.96f);
    fre_color_t blue = fre_color_rgb(0.08f, 0.20f, 0.62f);
    fre_color_t gold = fre_color_rgb(1.0f, 0.86f, 0.18f);
    fre_color_t black = fre_color_rgb(0.05f, 0.05f, 0.06f);
    float px = g_half_w + 0.75f;
    mb_box(&b, -px, 2.1f, 0.0f, 0.55f, 4.2f, 0.55f, red);
    mb_box(&b, px, 2.1f, 0.0f, 0.55f, 4.2f, 0.55f, red);
    mb_box(&b, -px, 0.35f, 0.0f, 0.75f, 0.7f, 0.75f, white);
    mb_box(&b, px, 0.35f, 0.0f, 0.75f, 0.7f, 0.75f, white);
    mb_box(&b, 0.0f, 4.55f, 0.0f, px * 2.0f + 0.55f, 0.9f, 0.5f, blue);
    mb_box(&b, 0.0f, 4.55f, -0.28f, px * 1.3f, 0.45f, 0.05f, gold);
    mb_box(&b, 0.0f, 4.55f, 0.28f, px * 1.3f, 0.45f, 0.05f, gold);
    float step = (g_half_w * 2.0f) / 10.0f;
    for (int ix = 0; ix < 10; ix++) {
        for (int iz = 0; iz < 2; iz++) {
            float x0 = -g_half_w + ix * step;
            float x1 = x0 + step;
            float z0 = -0.55f + iz * 0.55f;
            float z1 = z0 + 0.55f;
            fre_color_t c = ((ix + iz) & 1) ? white : black;
            mb_quad(&b, fre_v3(x0, 0.072f, z0), fre_v3(x1, 0.072f, z0),
                    fre_v3(x1, 0.072f, z1), fre_v3(x0, 0.072f, z1),
                    fre_v3(0, 1, 0), c);
        }
    }
    return mb_finish(&b);
}

static fre_mesh_t *make_scenery(void)
{
    mb_t b;
    memset(&b, 0, sizeof(b));
    fre_color_t trunk = fre_color_rgb(0.36f, 0.22f, 0.11f);
    int step = TRACK_N / 16;
    int tree_idx = 0;
    for (int i = step / 2; i < TRACK_N; i += step) {
        float prog = ((float)i + 1.5f) * (PROG_PERIOD / TRACK_N);
        int side = (tree_idx & 1) ? 1 : -1;
        float lane = (float)side * (g_half_w + 3.0f +
                                    (float)((tree_idx * 7) % 5) * 0.6f);
        float x, z;
        track_at(prog, lane, &x, &z, NULL, NULL);
        tree_idx++;
        if (!track_clear_point(x, z, 1.9f)) {
            continue;
        }
        float h = 1.6f + (float)(tree_idx % 3) * 0.35f;
        float w = 1.7f + (float)(tree_idx % 2) * 0.45f;
        mb_box(&b, x, h * 0.5f, z, 0.34f, h, 0.34f, trunk);
        float tint = (float)(tree_idx % 3) * 0.035f;
        fre_color_t leaf = fre_color_rgb(
            g_pal_leaf.r * 0.85f + tint, g_pal_leaf.g * 0.90f + tint,
            g_pal_leaf.b * 0.85f + tint * 0.4f);
        mb_box(&b, x, h + 0.95f, z, w, 1.9f, w, leaf);
    }
    fre_color_t hut = fre_color_rgb(0.88f, 0.88f, 0.84f);
    static const float hut_prog[3] = { 17000.0f, 52000.0f, 81000.0f };
    int placed = 0;
    for (int k = 0; k < 3; k++) {
        for (int side = -1; side <= 1; side += 2) {
            if (placed >= 2) {
                break;
            }
            float lane = (float)side * (g_half_w + 4.2f);
            float x, z;
            track_at(hut_prog[k], lane, &x, &z, NULL, NULL);
            if (!track_clear_point(x, z, 3.2f)) {
                continue;
            }
            mb_box(&b, x, 1.3f, z, 3.0f, 2.6f, 2.4f, hut);
            mb_box(&b, x, 2.85f, z, 3.4f, 0.4f, 2.8f, g_pal_roof);
            placed++;
            break;
        }
    }
    return mb_finish(&b);
}

static fre_mesh_t *make_car(fre_color_t body)
{
    mb_t b;
    memset(&b, 0, sizeof(b));
    fre_color_t dark = fre_color_rgb(0.06f, 0.065f, 0.08f);
    fre_color_t glass = fre_color_rgb(0.09f, 0.19f, 0.32f);
    fre_color_t white = fre_color_rgb(0.95f, 0.95f, 0.95f);
    fre_color_t head = fre_color_rgb(1.0f, 0.96f, 0.70f);
    fre_color_t tail = fre_color_rgb(1.0f, 0.08f, 0.05f);
    mb_box(&b, 0.0f, 0.55f, 0.0f, 1.64f, 0.52f, 3.38f, body);
    mb_box(&b, 0.0f, 0.96f, 0.14f, 1.24f, 0.35f, 1.32f, glass);
    mb_box(&b, 0.0f, 1.16f, 0.20f, 1.12f, 0.08f, 1.04f, body);
    mb_box(&b, 0.0f, 0.835f, -0.98f, 0.32f, 0.03f, 1.5f, white);
    mb_box(&b, -0.88f, 0.37f, -1.10f, 0.26f, 0.64f, 0.72f, dark);
    mb_box(&b, 0.88f, 0.37f, -1.10f, 0.26f, 0.64f, 0.72f, dark);
    mb_box(&b, -0.88f, 0.37f, 1.12f, 0.26f, 0.64f, 0.72f, dark);
    mb_box(&b, 0.88f, 0.37f, 1.12f, 0.26f, 0.64f, 0.72f, dark);
    mb_box(&b, 0.0f, 1.02f, 1.52f, 1.95f, 0.09f, 0.38f, dark);
    mb_box(&b, -0.52f, 0.68f, -1.70f, 0.30f, 0.13f, 0.06f, head);
    mb_box(&b, 0.52f, 0.68f, -1.70f, 0.30f, 0.13f, 0.06f, head);
    mb_box(&b, -0.52f, 0.68f, 1.70f, 0.33f, 0.12f, 0.06f, tail);
    mb_box(&b, 0.52f, 0.68f, 1.70f, 0.33f, 0.12f, 0.06f, tail);
    return mb_finish(&b);
}

static fre_mesh_t *make_shadow(void)
{
    fre_vertex_t v[4];
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    fre_color_t c = fre_color_rgba(0, 0, 0, 0.42f);
    fre_vec3_t n = fre_v3(0, 1, 0);
    float xs[4] = { -1.08f, 1.08f, 1.08f, -1.08f };
    float zs[4] = { -2.02f, -2.02f, 2.02f, 2.02f };
    for (int i = 0; i < 4; i++) {
        v[i].pos = fre_v3(xs[i], 0.0f, zs[i]);
        v[i].normal = n; v[i].uv = fre_v2(0, 0); v[i].color = c;
    }
    return fre_mesh_create(v, 4, idx, 6);
}

/* ------------------------------------------------------------ text/2D */
static int text_width(const char *s, int scale)
{
    int n = 0;
    while (s[n]) n++;
    return n > 0 ? n * 6 * scale - scale : 0;
}

static void draw_text_fx(fre_cmd_buffer_t *cmd, int x, int y, int scale,
                         fre_color_t col, int shadow, const char *s)
{
    int cx = x;
    for (int i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        if (c >= 128) c = '?';
        int idx = g_glyph_map[c];
        if (c != ' ' && idx >= 0) {
            fre_rect_t src = { (float)((idx % 16) * 8),
                               (float)((idx / 16) * 8), 5.0f, 7.0f };
            fre_rect_t dst = { (float)cx, (float)y,
                               (float)(5 * scale), (float)(7 * scale) };
            if (shadow) {
                fre_rect_t sdst = { (float)(cx + 1), (float)(y + scale),
                                    (float)(5 * scale), (float)(7 * scale) };
                fre_cmd_draw_sprite(cmd, g_font_tex, sdst, src,
                                    fre_color_rgba(0, 0, 0, 0.65f),
                                    &g_near_sampler, FRE_BLEND_ALPHA, NULL);
            }
            fre_cmd_draw_sprite(cmd, g_font_tex, dst, src, col,
                                &g_near_sampler, FRE_BLEND_ALPHA, NULL);
        }
        cx += 6 * scale;
    }
}

static void draw_text(fre_cmd_buffer_t *cmd, int x, int y, int scale,
                      fre_color_t col, const char *s)
{
    draw_text_fx(cmd, x, y, scale, col, 0, s);
}

static void draw_text_center(fre_cmd_buffer_t *cmd, int y, int scale,
                             fre_color_t col, const char *s)
{
    int w = text_width(s, scale);
    draw_text(cmd, (g_rw - w) / 2, y, scale, col, s);
}

static void draw_panel(fre_cmd_buffer_t *cmd, int x, int y, int w, int h,
                       fre_color_t bg, fre_color_t border)
{
    fre_cmd_draw_rect(cmd, (fre_rect_t){ (float)x, (float)y, (float)w,
                                         (float)h },
                      bg, FRE_BLEND_ALPHA, NULL);
    fre_color_t bc = fre_color_rgba(border.r, border.g, border.b, 0.9f);
    fre_cmd_draw_line(cmd, (float)x, (float)y, (float)(x + w), (float)y,
                      1.0f, bc, FRE_BLEND_ALPHA, NULL);
    fre_cmd_draw_line(cmd, (float)x, (float)(y + h), (float)(x + w),
                      (float)(y + h), 1.0f, bc, FRE_BLEND_ALPHA, NULL);
    fre_cmd_draw_line(cmd, (float)x, (float)y, (float)x, (float)(y + h),
                      1.0f, bc, FRE_BLEND_ALPHA, NULL);
    fre_cmd_draw_line(cmd, (float)(x + w), (float)y, (float)(x + w),
                      (float)(y + h), 1.0f, bc, FRE_BLEND_ALPHA, NULL);
}

static char *append_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

static char *append_uint(char *p, unsigned int v, int width)
{
    char tmp[16];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v && n < 15);
    while (n < width) tmp[n++] = '0';
    while (n > 0) *p++ = tmp[--n];
    return p;
}

static void format_time(char *out, int ms)
{
    if (ms <= 0) {
        append_str(out, "--:--.--");
        return;
    }
    char *p = out;
    p = append_uint(p, (unsigned int)(ms / 60000), 1);
    *p++ = ':';
    p = append_uint(p, (unsigned int)((ms / 1000) % 60), 2);
    *p++ = '.';
    p = append_uint(p, (unsigned int)((ms / 10) % 100), 2);
    *p = 0;
}

static void draw_minimap(fre_cmd_buffer_t *cmd)
{
    int px = g_rw - 6 - g_mini_w, py = g_rh - 22 - 6 - g_mini_h;
    int pw = g_mini_w, ph = g_mini_h;
    if (g_mini_target) {
        fre_cmd_draw_sprite(cmd, fre_target_texture(g_mini_target),
                            (fre_rect_t){ (float)px, (float)py,
                                          (float)g_mini_w,
                                          (float)g_mini_h },
                            (fre_rect_t){ 0, 0, (float)g_mini_w,
                                          (float)g_mini_h },
                            fre_color_rgb(1, 1, 1), &g_near_sampler,
                            FRE_BLEND_NONE, NULL);
    }
    fre_color_t ai_col[3] = {
        fre_color_rgb(0.20f, 0.45f, 1.0f),
        fre_color_rgb(1.0f, 0.82f, 0.15f),
        fre_color_rgb(0.18f, 0.88f, 0.38f)
    };
    for (int i = 0; i < AI_COUNT; i++) {
        float prog = (float)g_state.ai_prog[i];
        float lane = (float)g_state.ai_lane[i] * 0.01f;
        float wx, wz, mox, moy;
        track_at(prog, lane, &wx, &wz, NULL, NULL);
        mini_map(wx, wz, pw, ph, &mox, &moy);
        fre_cmd_draw_circle(cmd, (float)px + mox, (float)py + moy,
                            g_compact ? 1.6f : 2.0f, ai_col[i],
                            FRE_BLEND_NONE, NULL);
    }
    float pwx = (float)g_state.px * 0.01f;
    float pwz = (float)g_state.pz * 0.01f;
    float mox, moy;
    mini_map(pwx, pwz, pw, ph, &mox, &moy);
    fre_cmd_draw_circle(cmd, (float)px + mox, (float)py + moy,
                        g_compact ? 2.0f : 2.6f,
                        fre_color_rgb(1.0f, 0.18f, 0.12f),
                        FRE_BLEND_NONE, NULL);
}

static void draw_hud(fre_cmd_buffer_t *cmd)
{
    char buf[96], tbuf[16];
    char *p;
    int edge = g_compact ? 4 : 6;
    /* Top bar: two compact rows of HUD text. */
    fre_cmd_draw_rect(cmd, (fre_rect_t){0, 0, (float)g_rw, 22.0f},
                      fre_color_rgba(0.01f, 0.02f, 0.06f, 0.66f),
                      FRE_BLEND_ALPHA, NULL);
    p = buf;
    p = append_str(p, "LAP ");
    int lap_now = g_state.lap + 1;
    if (lap_now > 3) lap_now = 3;
    p = append_uint(p, (unsigned int)lap_now, 1);
    p = append_str(p, "/3");
    *p = 0;
    draw_text(cmd, edge, 3, 1, fre_color_rgb(1.0f, 1.0f, 1.0f), buf);

    format_time(tbuf, g_state.race_ms);
    p = buf;
    p = append_str(p, "TIME ");
    p = append_str(p, tbuf);
    *p = 0;
    int tw = text_width(buf, 1);
    draw_text(cmd, (g_compact ? g_rw - edge - tw : g_rw / 2 - tw / 2), 3,
              1, fre_color_rgb(1.0f, 0.92f, 0.35f), buf);

    p = buf;
    p = append_str(p, "POS ");
    p = append_uint(p, (unsigned int)(g_state.pos < 1 ? 1 : g_state.pos), 1);
    p = append_str(p, "/4");
    *p = 0;
    if (!g_compact) {
        draw_text(cmd, g_rw - edge - text_width(buf, 1), 3, 1,
                  fre_color_rgb(0.55f, 0.95f, 1.0f), buf);
    }

    format_time(tbuf, g_state.best_ms);
    p = buf;
    p = append_str(p, "BEST ");
    p = append_str(p, tbuf);
    *p = 0;
    draw_text(cmd, edge, 12, 1, fre_color_rgb(0.70f, 0.85f, 1.0f), buf);

    if (g_compact) {
        p = buf;
        p = append_str(p, "POS ");
        p = append_uint(p, (unsigned int)(g_state.pos < 1 ? 1 : g_state.pos),
                        1);
        p = append_str(p, "/4");
        *p = 0;
        draw_text(cmd, g_rw - edge - text_width(buf, 1), 12, 1,
                  fre_color_rgb(0.55f, 0.95f, 1.0f), buf);
    } else {
        if (g_state.auto_mode) {
            draw_text(cmd, 94, 12, 1, fre_color_rgb(1.0f, 0.55f, 0.25f),
                      "AUTO");
        }
        draw_text(cmd, g_rw - edge - text_width("R RESTART  Q QUIT", 1), 12,
                  1, fre_color_rgb(0.85f, 0.85f, 0.9f),
                  "R RESTART  Q QUIT");
    }

    /* Bottom bar with a larger speed readout. */
    fre_cmd_draw_rect(cmd, (fre_rect_t){0, (float)(g_rh - 22), (float)g_rw,
                                        22.0f},
                      fre_color_rgba(0.01f, 0.02f, 0.06f, 0.66f),
                      FRE_BLEND_ALPHA, NULL);
    int kmh = (g_state.speed < 0 ? -g_state.speed : g_state.speed) * 36 / 1000;
    if (!g_compact) {
        draw_text(cmd, 8, g_rh - 14, 1, fre_color_rgb(0.55f, 1.0f, 0.55f),
                  "SPD");
    }
    p = buf;
    p = append_uint(p, (unsigned int)kmh, 3);
    *p = 0;
    int sx = g_compact ? 4 : 30;
    draw_text(cmd, sx, g_rh - 18, 2, fre_color_rgb(0.65f, 1.0f, 0.65f), buf);
    draw_text(cmd, sx + 40, g_rh - 14, 1, fre_color_rgb(0.65f, 1.0f, 0.65f),
              "KM/H");
    const char *atxt = g_state.auto_mode ? "AUTO ON" : "P AUTO";
    draw_text(cmd, g_rw - edge - text_width(atxt, 1), g_rh - 14, 1,
              g_state.auto_mode ? fre_color_rgb(0.45f, 1.0f, 0.55f)
                                : fre_color_rgb(1.0f, 0.65f, 0.3f),
              atxt);

    if (g_state.offroad && ((g_state.race_ms / 220) & 1) == 0) {
        if (g_compact) {
            int w = text_width("OFF TRACK!", 1);
            draw_panel(cmd, g_rw / 2 - w / 2 - 6, 27, w + 12, 13,
                       fre_color_rgba(0.35f, 0.02f, 0.02f, 0.74f),
                       fre_color_rgb(1.0f, 0.35f, 0.2f));
            draw_text_center(cmd, 30, 1, fre_color_rgb(1.0f, 0.85f, 0.25f),
                             "OFF TRACK!");
        } else {
            int w = text_width("OFF TRACK!", 2);
            draw_panel(cmd, g_rw / 2 - w / 2 - 6, 28, w + 12, 21,
                       fre_color_rgba(0.35f, 0.02f, 0.02f, 0.74f),
                       fre_color_rgb(1.0f, 0.35f, 0.2f));
            draw_text_center(cmd, 35, 2, fre_color_rgb(1.0f, 0.85f, 0.25f),
                             "OFF TRACK!");
        }
    }
    draw_minimap(cmd);
}

static void draw_title(fre_cmd_buffer_t *cmd)
{
    char tbuf[64];
    char *p = tbuf;
    p = append_str(p, "TRACK ");
    p = append_uint(p, (unsigned int)(g_track_id + 1), 1);
    p = append_str(p, "/");
    p = append_uint(p, (unsigned int)TRACK_COUNT, 1);
    p = append_str(p, " ");
    p = append_str(p, g_tracks[g_track_id].name);
    *p = 0;
    if (g_compact) {
        draw_panel(cmd, 2, 1, 156, 98,
                   fre_color_rgba(0.025f, 0.04f, 0.14f, 0.86f),
                   fre_color_rgb(1.0f, 0.78f, 0.18f));
        draw_text_center(cmd, 4, 2, fre_color_rgb(1.0f, 0.86f, 0.25f),
                         "FRESCO");
        draw_text_center(cmd, 18, 2, fre_color_rgb(1.0f, 0.86f, 0.25f),
                         "GRAND PRIX");
        draw_text_center(cmd, 35, 1, fre_color_rgb(0.55f, 0.95f, 1.0f),
                         tbuf);
        fre_cmd_draw_line(cmd, 14, 44, g_rw - 14, 44, 1.0f,
                          fre_color_rgba(1.0f, 0.78f, 0.18f, 0.6f),
                          FRE_BLEND_ALPHA, NULL);
        draw_text_center(cmd, 46, 1, fre_color_rgb(1.0f, 1.0f, 1.0f),
                         "ENTER START RACE");
        draw_text_center(cmd, 54, 1, fre_color_rgb(0.55f, 1.0f, 0.60f),
                         "LEFT/RIGHT: CHANGE TRACK");
        draw_text_center(cmd, 63, 1, fre_color_rgb(0.80f, 0.93f, 1.0f),
                         "W/UP GAS  S/DN BRAKE");
        draw_text_center(cmd, 71, 1, fre_color_rgb(0.80f, 0.93f, 1.0f),
                         "A/D STEER  SPACE BRAKE");
        draw_text_center(cmd, 79, 1, fre_color_rgb(1.0f, 0.65f, 0.30f),
                         "R RESTART Q QUIT P DEMO");
        draw_text_center(cmd, 89, 1, fre_color_rgb(0.72f, 0.80f, 0.92f),
                         "CLICK WINDOW FIRST");
    } else {
        draw_panel(cmd, 18, 6, 220, 146,
                   fre_color_rgba(0.025f, 0.04f, 0.14f, 0.86f),
                   fre_color_rgb(1.0f, 0.78f, 0.18f));
        draw_text_center(cmd, 12, 2, fre_color_rgb(1.0f, 0.86f, 0.25f),
                         "FRESCO GRAND PRIX");
        draw_text_center(cmd, 30, 1, fre_color_rgb(0.50f, 0.92f, 1.0f),
                         "FINTER + FRESCO");
        draw_text_center(cmd, 40, 1, fre_color_rgb(0.55f, 0.95f, 1.0f),
                         tbuf);
        fre_cmd_draw_line(cmd, 40, 49, g_rw - 40, 49, 1.0f,
                          fre_color_rgba(1.0f, 0.78f, 0.18f, 0.6f),
                          FRE_BLEND_ALPHA, NULL);
        draw_text_center(cmd, 53, 1, fre_color_rgb(1.0f, 1.0f, 1.0f),
                         "ENTER   START RACE");
        draw_text_center(cmd, 63, 1, fre_color_rgb(0.55f, 1.0f, 0.60f),
                         "A/D OR ARROWS  CHANGE TRACK");
        draw_text_center(cmd, 73, 1, fre_color_rgb(0.80f, 0.93f, 1.0f),
                         "W/UP THROTTLE  S/DOWN BRAKE");
        draw_text_center(cmd, 83, 1, fre_color_rgb(0.80f, 0.93f, 1.0f),
                         "A/D OR ARROWS STEER");
        draw_text_center(cmd, 93, 1, fre_color_rgb(0.80f, 0.93f, 1.0f),
                         "SPACE HANDBRAKE  R RESTART");
        draw_text_center(cmd, 103, 1, fre_color_rgb(1.0f, 0.65f, 0.30f),
                         "Q QUIT    P AUTO DEMO");
        draw_text_center(cmd, 119, 1, fre_color_rgb(0.55f, 1.0f, 0.60f),
                         "3 LAPS - BEAT THE PACK");
        draw_text_center(cmd, 135, 1, fre_color_rgb(0.72f, 0.80f, 0.92f),
                         "CLICK WINDOW, THEN PRESS KEYS");
    }
}

static void draw_finish(fre_cmd_buffer_t *cmd)
{
    char buf[64], tbuf[16];
    char *p;
    if (g_compact) {
        draw_panel(cmd, 4, 1, 152, 98,
                   fre_color_rgba(0.02f, 0.05f, 0.16f, 0.88f),
                   fre_color_rgb(1.0f, 0.80f, 0.20f));
        draw_text_center(cmd, 4, 3, fre_color_rgb(1.0f, 0.85f, 0.25f),
                         "FINISH!");
        p = buf; p = append_str(p, "TIME ");
        format_time(tbuf, g_state.race_ms); p = append_str(p, tbuf);
        *p = 0;
        draw_text_center(cmd, 27, 2, fre_color_rgb(1.0f, 1.0f, 1.0f), buf);
        p = buf; p = append_str(p, "BEST ");
        format_time(tbuf, g_state.best_ms); p = append_str(p, tbuf);
        *p = 0;
        draw_text_center(cmd, 42, 2, fre_color_rgb(0.60f, 0.90f, 1.0f), buf);
        p = buf; p = append_str(p, "POS ");
        p = append_uint(p, (unsigned int)(g_state.pos < 1 ? 1 : g_state.pos),
                        1);
        p = append_str(p, "/4"); *p = 0;
        draw_text_center(cmd, 57, 2, fre_color_rgb(0.60f, 1.0f, 0.60f), buf);
        if (g_state.pos == 1) {
            draw_text_center(cmd, 72, 2, fre_color_rgb(1.0f, 0.85f, 0.25f),
                             "YOU WIN!");
        } else {
            draw_text_center(cmd, 72, 2, fre_color_rgb(0.75f, 0.90f, 1.0f),
                             "GOOD RACE!");
        }
        draw_text_center(cmd, 88, 1, fre_color_rgb(0.90f, 0.92f, 1.0f),
                         "ENTER/R AGAIN  Q QUIT");
        return;
    }
    draw_panel(cmd, 28, 8, 200, 144,
               fre_color_rgba(0.02f, 0.05f, 0.16f, 0.88f),
               fre_color_rgb(1.0f, 0.80f, 0.20f));
    draw_text_center(cmd, 16, 3, fre_color_rgb(1.0f, 0.85f, 0.25f),
                     "FINISH!");
    p = buf; p = append_str(p, "TIME ");
    format_time(tbuf, g_state.race_ms); p = append_str(p, tbuf);
    *p = 0;
    draw_text_center(cmd, 44, 2, fre_color_rgb(1.0f, 1.0f, 1.0f), buf);
    p = buf; p = append_str(p, "BEST ");
    format_time(tbuf, g_state.best_ms); p = append_str(p, tbuf);
    *p = 0;
    draw_text_center(cmd, 62, 2, fre_color_rgb(0.60f, 0.90f, 1.0f), buf);
    p = buf; p = append_str(p, "POS ");
    p = append_uint(p, (unsigned int)(g_state.pos < 1 ? 1 : g_state.pos), 1);
    p = append_str(p, "/4"); *p = 0;
    draw_text_center(cmd, 80, 2, fre_color_rgb(0.60f, 1.0f, 0.60f), buf);
    if (g_state.pos == 1) {
        draw_text_center(cmd, 98, 2, fre_color_rgb(1.0f, 0.85f, 0.25f),
                         "YOU WIN!");
    } else {
        draw_text_center(cmd, 98, 2, fre_color_rgb(0.75f, 0.90f, 1.0f),
                         "GOOD RACE!");
    }
    draw_text_center(cmd, 126, 1, fre_color_rgb(0.90f, 0.92f, 1.0f),
                     "ENTER/R RACE AGAIN  Q QUIT");
}

/* ------------------------------------------------------- drawing states */
static void setup_unlit(fre_draw_state_t *st)
{
    st->material.texture = NULL;
    st->material.base_color = fre_color_rgb(1, 1, 1);
    st->material.use_vertex_color = 1;
    st->material.shading = FRE_SHADING_UNLIT;
    st->material.opacity = 1.0f;
    st->raster = fre_raster_state_default();
    st->raster.depth_test = 1;
    st->raster.depth_write = 1;
    st->raster.cull = FRE_CULL_BACK;
    st->raster.blend = FRE_BLEND_NONE;
}

static fre_mat4_t car_model(float x, float z, float yaw, float y)
{
    return fre_mat4_mul(fre_mat4_translate(fre_v3(x, y, z)),
                        fre_mat4_rotate_y(yaw));
}

static void compute_ai(int i, float *x, float *z, float *yaw)
{
    float prog = (float)g_state.ai_prog[i];
    float lane = (float)g_state.ai_lane[i] * 0.01f;
    float tx, tz;
    track_at(prog, lane, x, z, &tx, &tz);
    *yaw = b_atan2(-tx, -tz);
}

static void build_scene(fre_cmd_buffer_t *cmd)
{
    fre_cmd_clear(cmd, g_pal_sky_top, 1.0f,
                  FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
    /* Sky gradient (only the upper part is ever visible above the ground)
     * with a glowing sun; flat 2D fills are cheap on emulated CPUs. */
    int bands = g_compact ? 5 : 8;
    float band_h = (float)g_rh * 0.62f / (float)bands;
    for (int i = 0; i < bands; i++) {
        float t = (float)i / (float)(bands - 1);
        fre_color_t c = fre_color_rgb(b_lerp(g_pal_sky_top.r, g_pal_sky_bot.r, t),
                                      b_lerp(g_pal_sky_top.g, g_pal_sky_bot.g, t),
                                      b_lerp(g_pal_sky_top.b, g_pal_sky_bot.b, t));
        fre_cmd_draw_rect(cmd, (fre_rect_t){0, (float)i * band_h,
                                             (float)g_rw, band_h + 1.0f},
                          c, FRE_BLEND_NONE, NULL);
    }
    float sun_x = (float)g_rw * 0.775f;
    float sun_y = (float)g_rh * 0.215f;
    float sr = (float)g_rw * 15.0f / 256.0f;
    fre_cmd_draw_circle(cmd, sun_x, sun_y, sr,
                        fre_color_rgb(0.72f, 0.62f, 0.52f),
                        FRE_BLEND_NONE, NULL);
    fre_cmd_draw_circle(cmd, sun_x, sun_y, sr * 0.62f,
                        fre_color_rgb(1.0f, 0.86f, 0.48f),
                        FRE_BLEND_NONE, NULL);
    fre_cmd_draw_circle(cmd, sun_x, sun_y, sr * 0.34f,
                        fre_color_rgb(1.0f, 0.94f, 0.62f),
                        FRE_BLEND_NONE, NULL);

    float px = (float)g_state.px * 0.01f;
    float pz = (float)g_state.pz * 0.01f;
    float fx = (float)g_state.fx, fz = (float)g_state.fz;
    float flen = b_sqrt(fx * fx + fz * fz);
    if (flen < 1.0f) { fx = 0.0f; fz = -1.0f; flen = 1.0f; }
    fx /= flen; fz /= flen;
    float yaw = b_atan2(-fx, -fz);

    fre_vec3_t eye, look;
    if (g_state.mode != 1) {
        float a = (float)g_state.orbit_ms * 0.00052f;
        float s, c;
        b_sincos(a, &s, &c);
        eye = fre_v3(px + c * 10.5f, 5.4f, pz + s * 10.5f);
        look = fre_v3(px - fx * 1.0f, 0.9f, pz - fz * 1.0f);
    } else {
        eye = fre_v3(px - fx * 7.4f, 3.15f, pz - fz * 7.4f);
        look = fre_v3(px + fx * 6.0f, 0.88f, pz + fz * 6.0f);
    }
    float aspect = (float)g_rw / (float)g_rh;
    fre_mat4_t view = fre_mat4_look_at(eye, look, fre_v3(0, 1, 0));
    fre_mat4_t proj = fre_mat4_perspective(1.12f, aspect, 0.25f, 150.0f);
    fre_mat4_t vp = fre_mat4_mul(proj, view);

    fre_draw_state_t st = fre_draw_state_default();
    st.view_proj = vp;
    st.camera_pos = eye;
    st.model = fre_mat4_identity();
    st.raster = fre_raster_state_default();
    st.raster.depth_test = 1;
    st.raster.depth_write = 1;
    st.raster.cull = FRE_CULL_NONE;
    st.raster.blend = FRE_BLEND_NONE;
    st.material = fre_material_default();
    st.material.shading = FRE_SHADING_UNLIT;
    st.material.base_color = g_pal_ground;
    st.material.use_vertex_color = 0;
    st.material.texture = NULL;
    fre_cmd_draw_mesh(cmd, g_ground, &st);
    st.material.base_color = g_pal_road;
    fre_cmd_draw_mesh(cmd, g_road, &st);
    st.material.base_color = fre_color_rgb(1, 1, 1);
    st.material.use_vertex_color = 1;
    fre_cmd_draw_mesh(cmd, g_curbs, &st);

    setup_unlit(&st);
    st.view_proj = vp;
    st.camera_pos = eye;
    st.raster.cull = FRE_CULL_NONE;
    float afx, afz, atx, atz;
    track_at(0.0f, 0.0f, &afx, &afz, &atx, &atz);
    float arch_yaw = b_atan2(atx, atz);
    st.model = fre_mat4_mul(fre_mat4_translate(fre_v3(afx, 0.0f, afz)),
                            fre_mat4_rotate_y(arch_yaw));
    fre_cmd_draw_mesh(cmd, g_arch, &st);
    st.raster.cull = FRE_CULL_BACK;
    st.model = fre_mat4_identity();
    fre_cmd_draw_mesh(cmd, g_scenery, &st);

    /* Shadows. */
    st = fre_draw_state_default();
    st.view_proj = vp;
    st.camera_pos = eye;
    setup_unlit(&st);
    st.raster.blend = FRE_BLEND_ALPHA;
    st.raster.depth_test = 1;
    st.raster.depth_write = 0;
    st.raster.cull = FRE_CULL_NONE;
    st.model = car_model(px, pz, yaw, 0.076f);
    fre_cmd_draw_mesh(cmd, g_shadow, &st);
    for (int i = 0; i < AI_COUNT; i++) {
        float ax, az, ayaw;
        compute_ai(i, &ax, &az, &ayaw);
        st.model = car_model(ax, az, ayaw, 0.076f);
        fre_cmd_draw_mesh(cmd, g_shadow, &st);
    }

    /* Cars (baked face shading, unlit). */
    st = fre_draw_state_default();
    st.view_proj = vp;
    st.camera_pos = eye;
    setup_unlit(&st);
    st.model = car_model(px, pz, yaw, 0.05f);
    fre_cmd_draw_mesh(cmd, g_cars[0], &st);
    for (int i = 0; i < AI_COUNT; i++) {
        float ax, az, ayaw;
        compute_ai(i, &ax, &az, &ayaw);
        st.model = car_model(ax, az, ayaw, 0.05f);
        fre_cmd_draw_mesh(cmd, g_cars[i + 1], &st);
    }
}

/* ------------------------------------------------------------ native ABI */
static long console_fcntl(long fd, long cmd, long arg)
{
    return fuser_syscall(SYS_FCNTL, fd, cmd, arg);
}

static void cleanup_resources(void)
{
    if (g_ground) fre_mesh_destroy(g_ground);
    if (g_road) fre_mesh_destroy(g_road);
    if (g_curbs) fre_mesh_destroy(g_curbs);
    if (g_arch) fre_mesh_destroy(g_arch);
    if (g_scenery) fre_mesh_destroy(g_scenery);
    if (g_shadow) fre_mesh_destroy(g_shadow);
    for (int i = 0; i < 4; i++) {
        if (g_cars[i]) fre_mesh_destroy(g_cars[i]);
        g_cars[i] = NULL;
    }
    if (g_font_tex) fre_texture_destroy(g_font_tex);
    if (g_mini_target) fre_target_destroy(g_mini_target);
    if (g_cmd) fre_cmd_buffer_destroy(g_cmd);
    if (g_target) fre_target_destroy(g_target);
    if (g_out_buf) free(g_out_buf);
    g_ground = g_road = g_curbs = g_arch = g_scenery = g_shadow = NULL;
    g_font_tex = NULL;
    g_mini_target = NULL;
    g_cmd = NULL;
    g_target = NULL;
    g_out_buf = NULL;
}

static fre_target_t *make_minimap_target(int w, int h)
{
    fre_target_t *t = fre_target_create(w, h);
    fre_cmd_buffer_t *c = fre_cmd_buffer_create();
    if (!t || !c) {
        if (c) fre_cmd_buffer_destroy(c);
        if (t) fre_target_destroy(t);
        return NULL;
    }
    fre_cmd_clear(c, fre_color_rgb(0.02f, 0.03f, 0.08f), 1.0f,
                  FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
    fre_color_t border = fre_color_rgb(0.55f, 0.65f, 0.85f);
    fre_cmd_draw_line(c, 0.5f, 0.5f, w - 0.5f, 0.5f, 1.0f, border,
                      FRE_BLEND_NONE, NULL);
    fre_cmd_draw_line(c, 0.5f, h - 0.5f, w - 0.5f, h - 0.5f,
                      1.0f, border, FRE_BLEND_NONE, NULL);
    fre_cmd_draw_line(c, 0.5f, 0.5f, 0.5f, h - 0.5f, 1.0f, border,
                      FRE_BLEND_NONE, NULL);
    fre_cmd_draw_line(c, w - 0.5f, 0.5f, w - 0.5f, h - 0.5f,
                      1.0f, border, FRE_BLEND_NONE, NULL);
    int prev_x = 0, prev_y = 0;
    for (int i = 0; i <= TRACK_N; i++) {
        float prog = (float)(i % TRACK_N) * (PROG_PERIOD / TRACK_N);
        float wx, wz, mox, moy;
        track_at(prog, 0.0f, &wx, &wz, NULL, NULL);
        mini_map(wx, wz, w, h, &mox, &moy);
        int mx = (int)(mox + 0.5f);
        int my = (int)(moy + 0.5f);
        if (i > 0) {
            fre_cmd_draw_line(c, (float)prev_x, (float)prev_y, (float)mx,
                              (float)my, 1.0f,
                              fre_color_rgb(0.72f, 0.78f, 0.90f),
                              FRE_BLEND_NONE, NULL);
        }
        prev_x = mx; prev_y = my;
    }
    (void)fre_render(c, t, 256);
    fre_cmd_buffer_destroy(c);
    return t;
}

static int rebuild_track_resources(int with_mini)
{
    fre_mesh_t *road = make_road();
    fre_mesh_t *curbs = make_curbs();
    fre_mesh_t *arch = make_arch();
    fre_mesh_t *scenery = make_scenery();
    if (!road || !curbs || !arch || !scenery) {
        if (road) fre_mesh_destroy(road);
        if (curbs) fre_mesh_destroy(curbs);
        if (arch) fre_mesh_destroy(arch);
        if (scenery) fre_mesh_destroy(scenery);
        return -1;
    }
    fre_target_t *mini = NULL;
    if (with_mini) {
        mini = make_minimap_target(g_mini_w, g_mini_h);
        if (!mini) {
            fre_mesh_destroy(road);
            fre_mesh_destroy(curbs);
            fre_mesh_destroy(arch);
            fre_mesh_destroy(scenery);
            return -1;
        }
    }
    if (g_road) fre_mesh_destroy(g_road);
    if (g_curbs) fre_mesh_destroy(g_curbs);
    if (g_arch) fre_mesh_destroy(g_arch);
    if (g_scenery) fre_mesh_destroy(g_scenery);
    g_road = road;
    g_curbs = curbs;
    g_arch = arch;
    g_scenery = scenery;
    if (with_mini) {
        if (g_mini_target) fre_target_destroy(g_mini_target);
        g_mini_target = mini;
    }
    return 0;
}

long finter_gfx_init(void)
{
    if (g_inited) return 1;
    memset(&g_state, 0, sizeof(g_state));
    long info = console_fcntl(1, F_CONSOLE_GFX_INFO, 0);
    if (info <= 0) return 0;
    g_near_sampler = fre_sampler_default();
    g_near_sampler.min_filter = FRE_FILTER_NEAREST;
    g_near_sampler.mag_filter = FRE_FILTER_NEAREST;
    g_rw = MAX_W;
    g_rh = MAX_H;
    g_compact = 0;
    g_mini_w = 60;
    g_mini_h = 64;
    g_track_id = 0;
    track_prepare();
    g_track_ready = 1;
    g_target = fre_target_create(MAX_W, MAX_H);
    g_cmd = fre_cmd_buffer_create();
    g_font_tex = make_font_texture();
    g_out_buf = (uint8_t *)malloc(8u + MAX_W * MAX_H * 4u);
    g_ground = make_ground();
    g_road = make_road();
    g_curbs = make_curbs();
    g_arch = make_arch();
    g_scenery = make_scenery();
    g_shadow = make_shadow();
    fre_color_t body[4] = {
        fre_color_rgb(0.95f, 0.12f, 0.08f),
        fre_color_rgb(0.12f, 0.38f, 0.96f),
        fre_color_rgb(1.0f, 0.82f, 0.12f),
        fre_color_rgb(0.12f, 0.78f, 0.32f)
    };
    for (int i = 0; i < 4; i++) g_cars[i] = make_car(body[i]);
    if (!g_target || !g_cmd || !g_font_tex || !g_out_buf || !g_ground ||
        !g_road || !g_curbs || !g_arch || !g_scenery || !g_shadow ||
        !g_cars[0] || !g_cars[1] || !g_cars[2] || !g_cars[3]) {
        cleanup_resources();
        return 0;
    }
    /* Probe render speed with two title frames; emulated TCG boots select
     * the compact 160x100 mode, accelerated machines keep 256x160. */
    g_state.mode = 0;
    g_state.orbit_ms = 0;
    long b0 = mono_ns();
    for (int pass = 0; pass < 2; pass++) {
        fre_cmd_buffer_reset(g_cmd);
        build_scene(g_cmd);
        draw_title(g_cmd);
        if (fre_render(g_cmd, g_target, g_rw) != 0) {
            cleanup_resources();
            return 0;
        }
    }
    long b1 = mono_ns();
    long avg_us = (b1 - b0) / 2 / 1000;
    if (avg_us > 45000) {
        fre_target_destroy(g_target);
        g_target = fre_target_create(FAST_W, FAST_H);
        if (!g_target) {
            cleanup_resources();
            return 0;
        }
        g_rw = FAST_W;
        g_rh = FAST_H;
        g_compact = 1;
        g_mini_w = 44;
        g_mini_h = 46;
    }
    g_mini_target = make_minimap_target(g_mini_w, g_mini_h);
    if (!g_mini_target) {
        cleanup_resources();
        return 0;
    }
    if (console_fcntl(1, F_CONSOLE_GFX_BEGIN, 0) != 0) {
        cleanup_resources();
        return 0;
    }
    g_inited = 1;
    return 1;
}

long finter_gfx_end(void)
{
    if (!g_inited) return 0;
    console_fcntl(1, F_CONSOLE_GFX_END, 0);
    cleanup_resources();
    g_inited = 0;
    return 0;
}

long finter_gfx_sleep(long ms)
{
    if (ms < 0) ms = 0;
    long remain = ms - (long)g_work_ms;
    g_work_ms = 0;
    if (remain < 0) remain = 0;
    return fuser_syscall(SYS_SLEEP, remain * 1000000L, 0, 0);
}

long finter_gfx_set_player(long px, long pz, long fx, long fz, long speed)
{
    g_state.px = (int)px;
    g_state.pz = (int)pz;
    g_state.fx = (int)fx;
    g_state.fz = (int)fz;
    g_state.speed = (int)speed;
    return 0;
}

long finter_gfx_set_ai(long idx, long prog, long lane)
{
    if (idx < 0 || idx >= AI_COUNT) return -1;
    g_state.ai_prog[idx] = (int)prog;
    g_state.ai_lane[idx] = (int)lane;
    return 0;
}

long finter_gfx_set_race(long lap, long pos, long race_ms, long lap_ms, long best_ms)
{
    g_state.lap = (int)lap;
    g_state.pos = (int)pos;
    g_state.race_ms = (int)race_ms;
    g_state.lap_ms = (int)lap_ms;
    g_state.best_ms = (int)best_ms;
    return 0;
}

long finter_gfx_set_flags(long mode, long flags)
{
    g_state.mode = (int)mode;
    g_state.offroad = (int)(flags % 2);
    g_state.auto_mode = (int)(flags / 2);
    return 0;
}

long finter_track_set(long idx)
{
    if (idx < 0 || idx >= TRACK_COUNT) return -1;
    if ((int)idx == g_track_id && g_track_ready) return 0;
    int old = g_track_id;
    g_track_id = (int)idx;
    track_prepare();
    if (rebuild_track_resources(g_inited ? 1 : 0) != 0) {
        if (old >= 0) {
            g_track_id = old;
            track_prepare();
            if (rebuild_track_resources(g_inited ? 1 : 0) != 0) {
                g_track_ready = 0;
            }
        } else {
            g_track_id = -1;
        }
        return -1;
    }
    g_track_ready = 1;
    return 0;
}

long finter_track_count(void)
{
    return TRACK_COUNT;
}

long finter_track_start_prog(void)
{
    return START_PROG;
}

long finter_track_start_x(void)
{
    float x, z;
    track_at((float)START_PROG, (float)START_LANE_CM * 0.01f, &x, &z,
             NULL, NULL);
    return (long)(x * 100.0f + (x >= 0.0f ? 0.5f : -0.5f));
}

long finter_track_start_z(void)
{
    float x, z;
    track_at((float)START_PROG, (float)START_LANE_CM * 0.01f, &x, &z,
             NULL, NULL);
    return (long)(z * 100.0f + (z >= 0.0f ? 0.5f : -0.5f));
}

long finter_track_start_fx(void)
{
    float x, z, tx, tz;
    track_at((float)START_PROG, 0.0f, &x, &z, &tx, &tz);
    return (long)(tx * 1024.0f + (tx >= 0.0f ? 0.5f : -0.5f));
}

long finter_track_start_fz(void)
{
    float x, z, tx, tz;
    track_at((float)START_PROG, 0.0f, &x, &z, &tx, &tz);
    return (long)(tz * 1024.0f + (tz >= 0.0f ? 0.5f : -0.5f));
}

long finter_track_half_width(void)
{
    return (long)(g_half_w * 100.0f + 0.5f);
}

long finter_track_base_speed(void)
{
    float v = 17000.0f / g_track_len_m;
    return (long)(v + 0.5f);
}

long finter_track_query(long px, long pz)
{
    int prog = 0, lat = 0;
    track_query((float)px, (float)pz, &prog, &lat);
    return (long)prog + (long)(lat + 5000) * 100000L;
}

long finter_track_lane(long prog)
{
    return (long)track_lookup_i(g_lane_tbl, (int)prog);
}

long finter_track_limit(long prog)
{
    return (long)track_lookup_i(g_limit_tbl, (int)prog);
}

long finter_track_x(long prog, long lane_cm)
{
    float x, z;
    track_at((float)prog, (float)lane_cm * 0.01f, &x, &z, NULL, NULL);
    return (long)(x * 100.0f + (x >= 0.0f ? 0.5f : -0.5f));
}

long finter_track_z(long prog, long lane_cm)
{
    float x, z;
    track_at((float)prog, (float)lane_cm * 0.01f, &x, &z, NULL, NULL);
    return (long)(z * 100.0f + (z >= 0.0f ? 0.5f : -0.5f));
}

long finter_gfx_ai_x(long idx)
{
    if (idx < 0 || idx >= AI_COUNT) return 0;
    float x, z, yaw;
    compute_ai((int)idx, &x, &z, &yaw);
    return (long)(x * 100.0f + (x >= 0 ? 0.5f : -0.5f));
}

long finter_gfx_ai_z(long idx)
{
    if (idx < 0 || idx >= AI_COUNT) return 0;
    float x, z, yaw;
    compute_ai((int)idx, &x, &z, &yaw);
    return (long)(z * 100.0f + (z >= 0 ? 0.5f : -0.5f));
}

long finter_gfx_frame(void)
{
    if (!g_inited) return -1;
    if (g_state.mode != 1) g_state.orbit_ms += 40;
    fre_cmd_buffer_reset(g_cmd);
    build_scene(g_cmd);
    if (g_state.mode == 0) draw_title(g_cmd);
    else if (g_state.mode == 2) draw_finish(g_cmd);
    else draw_hud(g_cmd);
    long t0 = mono_ns();
    /* One tile: the game is single-threaded and avoids per-tile command and
     * triangle rescanning on emulated CPUs. */
    if (fre_render(g_cmd, g_target, g_rw) != 0) return -1;
    uint8_t *out = g_out_buf;
    uint32_t w = (uint32_t)g_rw, h = (uint32_t)g_rh;
    out[0] = (uint8_t)(w & 0xFF); out[1] = (uint8_t)((w >> 8) & 0xFF);
    out[2] = (uint8_t)((w >> 16) & 0xFF); out[3] = (uint8_t)(w >> 24);
    out[4] = (uint8_t)(h & 0xFF); out[5] = (uint8_t)((h >> 8) & 0xFF);
    out[6] = (uint8_t)((h >> 16) & 0xFF); out[7] = (uint8_t)(h >> 24);
    memcpy(out + 8, fre_target_pixels(g_target), (size_t)w * h * 4u);
    if (console_fcntl(1, F_CONSOLE_GFX_BLIT,
                      (long)(uintptr_t)out) != 0) {
        return -1;
    }
    long t1 = mono_ns();
    long ms = (t1 - t0) / 1000000L;
    g_work_ms = ms > 0 ? (int)ms : 0;
    return 1;
}

/* --------------------------------------------------------------- input */
/* Held-key indices: throttle, brake, left, right, handbrake. */
static int held[5];
static int pulse[5];
static int cd_start, cd_restart, cd_quit, cd_auto, cd_track;

static void decay(int *v)
{
    if (*v > 0) (*v)--;
}

long finter_gfx_input(void)
{
    for (int i = 0; i < 5; i++) decay(&pulse[i]);
    decay(&cd_start);
    decay(&cd_restart);
    decay(&cd_quit);
    decay(&cd_auto);
    decay(&cd_track);
    int start = 0, restart = 0, quit = 0, autok = 0;
    int tprev = 0, tnext = 0;
    for (int n = 0; n < 32; n++) {
        long ev = console_fcntl(0, F_CONSOLE_POLL_EVENT, 0);
        if (ev <= 0) break;
        int key = (int)(ev >> 2);
        int act = (int)(ev & 3); /* 1 press, 0 release, 2 press-only */
        int idx = -1;
        if (key == 'w' || key == 'W' || key == KEY_UP) idx = 0;
        else if (key == 's' || key == 'S' || key == KEY_DOWN) idx = 1;
        else if (key == 'a' || key == 'A' || key == KEY_LEFT) idx = 2;
        else if (key == 'd' || key == 'D' || key == KEY_RIGHT) idx = 3;
        else if (key == ' ') idx = 4;
        if (idx >= 0) {
            if (act == 0) {
                held[idx] = 0;
            } else if (act == 1) {
                held[idx] = 1;
                pulse[idx] = 2;
            } else {
                pulse[idx] = 6;
            }
            if (act != 0 && cd_track == 0) {
                if (idx == 2) { tprev = 1; cd_track = 8; }
                else if (idx == 3) { tnext = 1; cd_track = 8; }
            }
            continue;
        }
        if (act == 0) continue;
        if (key == '\n' || key == '\r') {
            if (cd_start == 0) { start = 1; cd_start = 10; }
        } else if (key == 'r' || key == 'R') {
            if (cd_restart == 0) { restart = 1; cd_restart = 10; }
        } else if (key == 'q' || key == 'Q') {
            if (cd_quit == 0) { quit = 1; cd_quit = 10; }
        } else if (key == 'p' || key == 'P') {
            if (cd_auto == 0) { autok = 1; cd_auto = 10; }
        }
    }
    int th = held[0] || pulse[0] > 0;
    int br = held[1] || pulse[1] > 0;
    int lf = held[2] || pulse[2] > 0;
    int rt = held[3] || pulse[3] > 0;
    int hb = held[4] || pulse[4] > 0;
    return (long)((th ? 1 : 0) +
                  (br ? 10 : 0) +
                  (lf ? 100 : 0) +
                  (rt ? 1000 : 0) +
                  (hb ? 10000 : 0) +
                  (start ? 100000 : 0) +
                  (restart ? 1000000 : 0) +
                  (quit ? 10000000 : 0) +
                  (autok ? 100000000 : 0) +
                  (tprev ? 1000000000L : 0L) +
                  (tnext ? 10000000000L : 0L));
}
