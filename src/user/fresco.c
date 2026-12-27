/* Native Fresco 2D/3D rendering test.
 *
 * Runs as a ring-3 Finte program on x86_64 and arm64.  It covers the public
 * 2D/3D API, render-to-texture composition, FP/SIMD context preservation
 * across native Thread switches and a tile-parallel renderer backed by real
 * Threads.  Parallel pixels and depth must match sequential rendering exactly. */
#include <fresco.h>
#include <thread.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include "syscall.h"

#define VIEW_W 96
#define VIEW_H 64
#define STACK_BYTES 16384u

static int g_fail;
static int g_checks;

static void putstr(const char *s)
{
    (void)write(1, s, strlen(s));
}

static void put_uint(unsigned int v)
{
    char buf[12];
    int i = 11;
    buf[i] = 0;
    do {
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0);
    putstr(&buf[i]);
}

static void put_hex(unsigned int v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[8];
    for (int i = 0; i < 8; i++) {
        buf[i] = hex[(v >> ((7 - i) * 4)) & 0xfu];
    }
    (void)write(1, buf, 8);
}

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok) {
        putstr("[fresco] FAIL ");
        putstr(what);
        putstr("\n");
        g_fail++;
    }
}

static const uint8_t *px(const fre_target_t *t, int x, int y)
{
    return fre_target_pixels(t) +
           ((size_t)y * (size_t)fre_target_width(t) + (size_t)x) * 4u;
}

static int near_u8(int got, int want, int tol)
{
    int d = got - want;
    return d >= -tol && d <= tol;
}

static int pixel_is(const fre_target_t *t, int x, int y, int r, int g, int b,
                    int a, int tol)
{
    const uint8_t *p = px(t, x, y);
    return near_u8(p[0], r, tol) && near_u8(p[1], g, tol) &&
           near_u8(p[2], b, tol) && near_u8(p[3], a, tol);
}

static unsigned int fnv1a(const uint8_t *p, size_t n)
{
    unsigned int h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static fre_texture_t *make_grid_texture(void)
{
    uint8_t rgba[4 * 4 * 4];
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            size_t i = ((size_t)y * 4u + (size_t)x) * 4u;
            rgba[i + 0] = (uint8_t)(20 + x * 70);
            rgba[i + 1] = (uint8_t)(20 + y * 70);
            rgba[i + 2] = (uint8_t)(x == y ? 230 : 40);
            rgba[i + 3] = 255;
        }
    }
    return fre_texture_create(4, 4, rgba);
}

static fre_texture_t *make_2x2_texture(void)
{
    static const uint8_t rgba[2 * 2 * 4] = {
        255, 0, 0, 255,    0, 255, 0, 255,
        0, 0, 255, 255,    255, 255, 255, 255
    };
    return fre_texture_create(2, 2, rgba);
}

static void build_2d_scene(fre_cmd_buffer_t *cmd, fre_texture_t *grid,
                           fre_texture_t *quad)
{
    fre_cmd_clear(cmd, fre_color_rgba(0.05f, 0.10f, 0.20f, 1.0f), 1.0f,
                  FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
    fre_cmd_draw_rect(cmd, (fre_rect_t){6, 6, 24, 16},
                      fre_color_rgba(1.0f, 0.5f, 0.25f, 1.0f),
                      FRE_BLEND_NONE, NULL);
    fre_cmd_draw_rect(cmd, (fre_rect_t){18, 12, 20, 16},
                      fre_color_rgba(0.0f, 0.5f, 1.0f, 0.5f),
                      FRE_BLEND_ALPHA, NULL);
    fre_cmd_draw_rect(cmd, (fre_rect_t){44, 6, 14, 12},
                      fre_color_rgba(0.5f, 0.25f, 0.0f, 1.0f),
                      FRE_BLEND_ADDITIVE, NULL);
    fre_cmd_draw_rect(cmd, (fre_rect_t){44, 20, 14, 12},
                      fre_color_rgba(0.25f, 0.0f, 0.0f, 0.5f),
                      FRE_BLEND_PREMULTIPLIED, NULL);
    fre_mat4_t m = fre_mat4_mul(fre_mat4_translate(fre_v3(60, 4, 0)),
                                fre_mat4_scale(fre_v3(20, 10, 1)));
    fre_cmd_draw_rect(cmd, (fre_rect_t){0, 0, 1, 1},
                      fre_color_rgba(0.2f, 0.9f, 0.3f, 1.0f),
                      FRE_BLEND_NONE, &m);
    fre_cmd_draw_line(cmd, 6, 38, 90, 38, 2.0f,
                      fre_color_rgba(1, 1, 1, 1), FRE_BLEND_NONE, NULL);
    fre_cmd_draw_circle(cmd, 78, 36, 9.0f,
                        fre_color_rgba(1.0f, 0.3f, 0.1f, 1.0f),
                        FRE_BLEND_NONE, NULL);
    fre_sampler_t nearest = fre_sampler_default();
    nearest.min_filter = FRE_FILTER_NEAREST;
    nearest.mag_filter = FRE_FILTER_NEAREST;
    fre_cmd_draw_sprite(cmd, grid, (fre_rect_t){6, 48, 16, 16},
                        (fre_rect_t){0, 0, 4, 4},
                        fre_color_rgba(1, 1, 1, 1), &nearest,
                        FRE_BLEND_NONE, NULL);
    fre_sampler_t linear = fre_sampler_default();
    fre_cmd_draw_sprite(cmd, quad, (fre_rect_t){26, 48, 16, 16},
                        (fre_rect_t){0, 0, 2, 2},
                        fre_color_rgba(1, 1, 1, 1), &linear,
                        FRE_BLEND_NONE, NULL);
    fre_sampler_t repeat = nearest;
    repeat.wrap_u = FRE_WRAP_REPEAT;
    repeat.wrap_v = FRE_WRAP_REPEAT;
    fre_cmd_draw_sprite(cmd, grid, (fre_rect_t){46, 48, 32, 8},
                        (fre_rect_t){0, 0, 8, 4},
                        fre_color_rgba(1, 1, 1, 1), &repeat,
                        FRE_BLEND_NONE, NULL);
}

static void test_2d(fre_texture_t *grid, fre_texture_t *quad)
{
    fre_target_t *t = fre_target_create(VIEW_W, VIEW_H);
    fre_cmd_buffer_t *cmd = fre_cmd_buffer_create();
    check(t && cmd, "2d allocation");
    if (!t || !cmd) {
        return;
    }
    build_2d_scene(cmd, grid, quad);
    check(fre_cmd_buffer_count(cmd) == 11, "2d command count");
    check(fre_render(cmd, t, 16) == 0, "2d render");
    check(fre_target_width(t) == VIEW_W && fre_target_height(t) == VIEW_H,
          "target dims");
    check(pixel_is(t, 7, 7, 255, 128, 64, 255, 1), "2d rect");
    check(pixel_is(t, 24, 18, 128, 128, 160, 255, 1), "2d alpha overlap");
    check(pixel_is(t, 32, 24, 7, 77, 153, 255, 2), "2d alpha clear");
    check(pixel_is(t, 48, 9, 141, 90, 51, 255, 1), "2d additive");
    check(pixel_is(t, 48, 24, 70, 13, 26, 255, 1), "2d premultiplied");
    check(pixel_is(t, 70, 9, 51, 230, 77, 255, 1), "2d transform");
    check(pixel_is(t, 48, 38, 255, 255, 255, 255, 0), "2d line");
    check(pixel_is(t, 78, 36, 255, 77, 26, 255, 1), "2d circle");
    check(pixel_is(t, 92, 62, 13, 26, 51, 255, 1), "2d clear");
    const uint8_t *t00 = px(t, 7, 49);
    const uint8_t *t10 = px(t, 12, 50);
    const uint8_t *t11 = px(t, 12, 54);
    check(t00[0] == 20 && t00[1] == 20 && t00[2] == 230 &&
              t10[0] == 90 && t10[1] == 20 && t10[2] == 40 &&
              t11[0] == 90 && t11[1] == 90 && t11[2] == 230,
          "2d sprite nearest texels");
    const uint8_t *lin = px(t, 26, 48);
    const uint8_t *mid = px(t, 34, 56);
    check(lin[0] > 248 && lin[1] < 8 && lin[2] < 8 &&
              mid[0] > 80 && mid[1] > 90 && mid[2] > 90,
          "2d sprite linear");
    check(memcmp(px(t, 47, 50), px(t, 63, 50), 4) == 0 &&
              (memcmp(px(t, 47, 50), px(t, 49, 50), 4) != 0 ||
               memcmp(px(t, 47, 50), px(t, 51, 50), 4) != 0),
          "2d sprite repeat wrap");
    fre_cmd_buffer_reset(cmd);
    check(fre_cmd_buffer_count(cmd) == 0, "command reset");
    fre_cmd_buffer_destroy(cmd);
    fre_target_destroy(t);
}

static void make_3d_state(fre_draw_state_t *st, fre_texture_t *tex)
{
    *st = fre_draw_state_default();
    fre_vec3_t eye = fre_v3(0.0f, 0.0f, 3.2f);
    fre_mat4_t vp = fre_mat4_mul(
        fre_mat4_perspective(1.04719755f, (float)VIEW_W / (float)VIEW_H,
                             0.5f, 10.0f),
        fre_mat4_look_at(eye, fre_v3(0, 0, 0), fre_v3(0, 1, 0)));
    st->view_proj = vp;
    st->camera_pos = eye;
    st->model = fre_mat4_mul(fre_mat4_rotate_y(0.55f),
                             fre_mat4_rotate_x(0.35f));
    st->material.texture = tex;
    st->material.shading = FRE_SHADING_PHONG;
    st->material.specular = 0.6f;
    st->material.shininess = 16.0f;
    st->lights.ambient = fre_v3(0.15f, 0.15f, 0.18f);
    st->lights.count = 2;
    st->lights.lights[0].type = FRE_LIGHT_DIRECTIONAL;
    st->lights.lights[0].direction = fre_v3(0.4f, -0.7f, -1.0f);
    st->lights.lights[0].color = fre_v3(1, 1, 1);
    st->lights.lights[0].intensity = 0.9f;
    st->lights.lights[1].type = FRE_LIGHT_POINT;
    st->lights.lights[1].position = fre_v3(-2.0f, 2.0f, 2.0f);
    st->lights.lights[1].color = fre_v3(0.3f, 0.6f, 1.0f);
    st->lights.lights[1].intensity = 2.0f;
    st->lights.lights[1].range = 8.0f;
}

static void build_3d_scene(fre_cmd_buffer_t *cmd, fre_texture_t *grid,
                           fre_mesh_t *cube)
{
    fre_cmd_clear(cmd, fre_color_rgba(0.02f, 0.03f, 0.05f, 1.0f), 1.0f,
                  FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
    fre_draw_state_t st;
    make_3d_state(&st, grid);
    fre_cmd_draw_mesh(cmd, cube, &st);
}

/* ---- Threaded tile runner ------------------------------------------- */
struct render_shared {
    const fre_tile_job_t *jobs;
    int count;
    fre_tile_fn fn;
    void *user_ctx;
    volatile int next;
    volatile int done;
};

static void tile_worker(void *arg)
{
    struct render_shared *sh = (struct render_shared *)arg;
    for (;;) {
        int i = __atomic_fetch_add(&sh->next, 1, __ATOMIC_RELAXED);
        if (i >= sh->count) {
            break;
        }
        sh->fn(&sh->jobs[i], sh->user_ctx);
        __atomic_add_fetch(&sh->done, 1, __ATOMIC_RELAXED);
    }
}

static int native_thread_runner(const fre_tile_job_t *jobs, int job_count,
                                fre_tile_fn fn, void *user_ctx,
                                void *runner_ctx)
{
    int nworkers = *(int *)runner_ctx;
    if (job_count <= 0) {
        return 0;
    }
    if (nworkers < 1) {
        nworkers = 1;
    }
    if (nworkers > 4) {
        nworkers = 4;
    }
    struct render_shared sh;
    sh.jobs = jobs;
    sh.count = job_count;
    sh.fn = fn;
    sh.user_ctx = user_ctx;
    __atomic_store_n(&sh.next, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&sh.done, 0, __ATOMIC_RELAXED);
    void *stacks[4];
    int tids[4];
    int created = 0;
    int failed = 0;
    for (int i = 0; i < nworkers; i++) {
        void *base = mmap(NULL, STACK_BYTES, 3);
        if (!base) {
            failed = 1;
            break;
        }
        stacks[i] = base;
        int tid = thread_create(tile_worker, &sh,
                                (char *)base + STACK_BYTES);
        if (tid <= 0) {
            (void)munmap(base, STACK_BYTES);
            failed = 1;
            break;
        }
        tids[i] = tid;
        created++;
    }
    for (int i = 0; i < created; i++) {
        int code = -1;
        if (thread_join(tids[i], &code) != 0 || code != 0) {
            failed = 1;
        }
        (void)munmap(stacks[i], STACK_BYTES);
    }
    if (__atomic_load_n(&sh.done, __ATOMIC_RELAXED) != job_count) {
        failed = 1;
    }
    return failed ? -1 : 0;
}

static void test_parallel(fre_cmd_buffer_t *cmd, fre_target_t *ref,
                          const char *label)
{
    static const int tile_sizes[] = { 8, 16, 32 };
    static const int workers[] = { 1, 4 };
    int w = fre_target_width(ref);
    int h = fre_target_height(ref);
    fre_target_t *out = fre_target_create(w, h);
    check(out != NULL, "parallel target");
    if (!out) {
        return;
    }
    size_t pix = (size_t)w * (size_t)h * 4u;
    size_t dep = (size_t)w * (size_t)h * sizeof(float);
    for (size_t s = 0; s < sizeof(tile_sizes) / sizeof(tile_sizes[0]); s++) {
        int ts = tile_sizes[s];
        int expect = ((w + ts - 1) / ts) * ((h + ts - 1) / ts);
        for (size_t k = 0; k < sizeof(workers) / sizeof(workers[0]); k++) {
            int nw = workers[k];
            int jobs = -1;
            int rc = fre_render_parallel(cmd, out, ts, native_thread_runner,
                                         &nw, NULL, &jobs);
            int same = rc == 0 && jobs == expect &&
                       memcmp(fre_target_pixels(ref), fre_target_pixels(out),
                              pix) == 0 &&
                       memcmp(fre_target_depth(ref), fre_target_depth(out),
                              dep) == 0;
            check(same, label);
        }
    }
    fre_target_destroy(out);
}

/* ---- FP/SIMD context preservation across a raw yield ----------------- */
static void fp_yield_roundtrip(const unsigned char in[128],
                               unsigned char out[128])
{
#if defined(__aarch64__)
    __asm__ volatile(
        "ldp q0, q1, [%0, #0]\n\t"
        "ldp q2, q3, [%0, #32]\n\t"
        "ldp q4, q5, [%0, #64]\n\t"
        "ldp q6, q7, [%0, #96]\n\t"
        "mov x8, %2\n\t"
        "svc #0\n\t"
        "stp q0, q1, [%1, #0]\n\t"
        "stp q2, q3, [%1, #32]\n\t"
        "stp q4, q5, [%1, #64]\n\t"
        "stp q6, q7, [%1, #96]\n\t"
        :
        : "r"(in), "r"(out), "r"((long)FINTE_SYS_YIELD)
        : "x0", "x8", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7",
          "memory");
#else
    __asm__ volatile(
        "movups 0(%0), %%xmm0\n\t"
        "movups 16(%0), %%xmm1\n\t"
        "movups 32(%0), %%xmm2\n\t"
        "movups 48(%0), %%xmm3\n\t"
        "movups 64(%0), %%xmm4\n\t"
        "movups 80(%0), %%xmm5\n\t"
        "movups 96(%0), %%xmm6\n\t"
        "movups 112(%0), %%xmm7\n\t"
        "mov %2, %%rax\n\t"
        "int $0x80\n\t"
        "movups %%xmm0, 0(%1)\n\t"
        "movups %%xmm1, 16(%1)\n\t"
        "movups %%xmm2, 32(%1)\n\t"
        "movups %%xmm3, 48(%1)\n\t"
        "movups %%xmm4, 64(%1)\n\t"
        "movups %%xmm5, 80(%1)\n\t"
        "movups %%xmm6, 96(%1)\n\t"
        "movups %%xmm7, 112(%1)\n\t"
        :
        : "r"(in), "r"(out), "r"((long)FINTE_SYS_YIELD)
        : "rax", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6",
          "xmm7", "memory");
#endif
}

static int fp_control_ok(void)
{
#if defined(__x86_64__)
    unsigned int mxcsr = 0;
    unsigned short cw = 0;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return (mxcsr & 0x1F80u) == 0x1F80u && cw == 0x037Fu;
#else
    return 1;
#endif
}

static volatile int g_fp_bad[2];

static void fp_context_worker(void *arg)
{
    int id = (int)(long)arg;
    unsigned char in[128];
    unsigned char out[128];
    int bad = 0;
    for (int round = 0; round < 128; round++) {
        for (int i = 0; i < 128; i++) {
            in[i] = (unsigned char)(id * 83 + round * 29 + i * 7 +
                                    ((i >> 3) & 1) * 0x5a);
        }
        fp_yield_roundtrip(in, out);
        if (memcmp(in, out, 128) != 0) {
            bad++;
        }
    }
    g_fp_bad[id] = bad;
}

static void test_fp_context(void)
{
    g_fp_bad[0] = -1;
    g_fp_bad[1] = -1;
    void *s0 = mmap(NULL, STACK_BYTES, 3);
    void *s1 = mmap(NULL, STACK_BYTES, 3);
    check(s0 && s1, "fp stacks");
    if (!s0 || !s1) {
        return;
    }
    int t0 = thread_create(fp_context_worker, (void *)0,
                           (char *)s0 + STACK_BYTES);
    int t1 = thread_create(fp_context_worker, (void *)1,
                           (char *)s1 + STACK_BYTES);
    check(t0 > 0 && t1 > 0, "fp threads");
    int c0 = -1, c1 = -1;
    if (t0 > 0) {
        check(thread_join(t0, &c0) == 0 && c0 == 0, "join fp 0");
    }
    if (t1 > 0) {
        check(thread_join(t1, &c1) == 0 && c1 == 0, "join fp 1");
    }
    check(g_fp_bad[0] == 0 && g_fp_bad[1] == 0, "FP/SIMD saved on switch");
    check(fp_control_ok(), "default FP control state (MXCSR/FCW)");
    (void)munmap(s0, STACK_BYTES);
    (void)munmap(s1, STACK_BYTES);
}

int main(void)
{
    unsigned int checksum = 0;
    fre_texture_t *grid = make_grid_texture();
    fre_texture_t *quad = make_2x2_texture();
    fre_mesh_t *cube = fre_mesh_create_cube(1.6f);
    check(grid && quad && cube, "resources");
    if (grid && quad && cube) {
        test_2d(grid, quad);
        fre_target_t *t3d = fre_target_create(VIEW_W, VIEW_H);
        fre_target_t *out = fre_target_create(VIEW_W, VIEW_H);
        fre_cmd_buffer_t *c3d = fre_cmd_buffer_create();
        fre_cmd_buffer_t *cf = fre_cmd_buffer_create();
        check(t3d && out && c3d && cf, "3d allocation");
        if (t3d && out && c3d && cf) {
            build_3d_scene(c3d, grid, cube);
            check(fre_mesh_vertex_count(cube) == 24 &&
                      fre_mesh_index_count(cube) == 36 &&
                      fre_render(c3d, t3d, 16) == 0,
                  "3d scene render");
            const uint8_t *bg = px(t3d, 0, 0);
            int lit = 0;
            for (int y = 0; y < VIEW_H; y++) {
                for (int x = 0; x < VIEW_W; x++) {
                    const uint8_t *p = px(t3d, x, y);
                    if (p[0] != bg[0] || p[1] != bg[1] || p[2] != bg[2]) {
                        lit++;
                    }
                }
            }
            const uint8_t *center = px(t3d, VIEW_W / 2, VIEW_H / 2);
            check(lit > 400 && (center[0] != bg[0] || center[1] != bg[1] ||
                                center[2] != bg[2]),
                  "3d cube coverage");
            check(fre_target_depth(t3d)[(VIEW_H / 2) * VIEW_W + VIEW_W / 2] <
                      0.999f,
                  "3d depth written");

            fre_cmd_clear(cf, fre_color_rgba(0.08f, 0.12f, 0.22f, 1.0f),
                          1.0f, FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
            fre_sampler_t nearest = fre_sampler_default();
            nearest.min_filter = FRE_FILTER_NEAREST;
            nearest.mag_filter = FRE_FILTER_NEAREST;
            fre_cmd_draw_sprite(cf, fre_target_texture(t3d),
                                (fre_rect_t){8, 4, 80, 56},
                                (fre_rect_t){0, 0, 80, 56},
                                fre_color_rgba(1, 1, 1, 1), &nearest,
                                FRE_BLEND_NONE, NULL);
            fre_cmd_draw_circle(cf, 92, 8, 3,
                                fre_color_rgba(1, 0.8f, 0.2f, 0.8f),
                                FRE_BLEND_ALPHA, NULL);
            fre_cmd_draw_line(cf, 4, 62, 92, 62, 2,
                              fre_color_rgba(0.9f, 0.9f, 1.0f, 1.0f),
                              FRE_BLEND_NONE, NULL);
            check(fre_render(cf, out, 16) == 0, "rtt render");
            int same = 1;
            for (int dy = 0; dy < 56 && same; dy++) {
                for (int dx = 0; dx < 80; dx++) {
                    if (memcmp(px(t3d, dx, dy),
                               px(out, 8 + dx, 4 + dy), 4) != 0) {
                        same = 0;
                        break;
                    }
                }
            }
            check(same, "rtt exact mapping");
            check(pixel_is(out, 2, 2, 20, 30, 56, 255, 1), "rtt clear");
            checksum = fnv1a(fre_target_pixels(out), VIEW_W * VIEW_H * 4u);
            test_parallel(c3d, t3d, "parallel 3d");
            test_parallel(cf, out, "parallel 2d");
            int nw = 4;
            int jobs = 0;
            fre_target_t *tmp = fre_target_create(VIEW_W, VIEW_H);
            if (tmp) {
                int rc = fre_render_parallel(cf, tmp, 16,
                                             native_thread_runner, &nw, NULL,
                                             &jobs);
                check(rc == 0 && jobs == 24 &&
                          fnv1a(fre_target_pixels(tmp),
                                VIEW_W * VIEW_H * 4u) == checksum,
                      "parallel jobs/checksum");
                fre_target_destroy(tmp);
            } else {
                check(0, "parallel temp target");
            }
            fre_cmd_buffer_destroy(c3d);
            fre_cmd_buffer_destroy(cf);
            fre_target_destroy(t3d);
            fre_target_destroy(out);
        }
    }
    test_fp_context();
    if (cube) {
        fre_mesh_destroy(cube);
    }
    if (grid) {
        fre_texture_destroy(grid);
    }
    if (quad) {
        fre_texture_destroy(quad);
    }
    if (g_fail != 0) {
        putstr("[fresco] FAIL\n");
        return 1;
    }
    putstr("[fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK tiles=24 "
           "checks=");
    put_uint((unsigned int)g_checks);
    putstr(" checksum=0x");
    put_hex(checksum);
    putstr("\n[fresco] OK\n");
    return 0;
}
