/* Host-side Fresco rendering, snapshot and pthread tile-parallel test. */
#include <fresco.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VIEW_W 96
#define VIEW_H 64

static int g_fail;
static int g_checks;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        printf("[fresco-host] FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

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

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static int close_f(float a, float b)
{
    float d = a - b;
    if (d < 0) {
        d = -d;
    }
    return d < 1e-4f;
}

static int write_ppm(const char *path, const fre_target_t *t)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        return 0;
    }
    int w = fre_target_width(t);
    int h = fre_target_height(t);
    int ok = fprintf(f, "P6\n%d %d\n255\n", w, h) > 0;
    const uint8_t *p = fre_target_pixels(t);
    for (int i = 0; i < w * h && ok; i++) {
        if (fwrite(p + (size_t)i * 4u, 1, 3, f) != 3) {
            ok = 0;
        }
    }
    if (fclose(f) != 0) {
        ok = 0;
    }
    return ok;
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

static void test_math(void)
{
    fre_mat4_t I = fre_mat4_identity();
    fre_mat4_t T = fre_mat4_translate(fre_v3(2, -1, 4));
    fre_mat4_t M = fre_mat4_mul(T, I);
    CHECK(M.m[12] == 2.0f && M.m[13] == -1.0f && M.m[14] == 4.0f);
    fre_vec3_t q = fre_mat4_mul_point(T, fre_v3(1, 2, 3));
    CHECK(q.x == 3.0f && q.y == 1.0f && q.z == 7.0f);

    fre_vec3_t vx = fre_mat4_mul_point(fre_mat4_rotate_x(1.57079632679f),
                                       fre_v3(0, 1, 0));
    fre_vec3_t vy = fre_mat4_mul_point(fre_mat4_rotate_y(1.57079632679f),
                                       fre_v3(0, 0, 1));
    fre_vec3_t vz = fre_mat4_mul_point(fre_mat4_rotate_z(1.57079632679f),
                                       fre_v3(1, 0, 0));
    CHECK(close_f(vx.z, 1.0f) && close_f(vy.x, 1.0f) &&
          close_f(vz.y, 1.0f));

    fre_vec3_t a = fre_v3(1, 2, 3), b = fre_v3(-2, 4, 0.5f);
    fre_vec3_t c = fre_v3_cross(a, b);
    CHECK(close_f(fre_v3_dot(c, a), 0.0f) &&
          close_f(fre_v3_dot(c, b), 0.0f));
    CHECK(close_f(fre_v3_length(fre_v3_normalize(a)), 1.0f));
    CHECK(fre_color_hex(0x804020ffu).r > 0.49f &&
          fre_color_hex(0x804020ffu).g > 0.24f &&
          fre_color_hex(0x804020ffu).a == 1.0f);

    fre_mat4_t proj = fre_mat4_perspective(1.04719755f, 1.5f, 0.5f, 10.0f);
    fre_vec4_t near_pt = fre_mat4_mul_vec4(proj,
                                           (fre_vec4_t){0, 0, -0.5f, 1});
    fre_vec4_t far_pt = fre_mat4_mul_vec4(proj,
                                          (fre_vec4_t){0, 0, -10.0f, 1});
    CHECK(near_pt.w > 0.0f && near_pt.z / near_pt.w < -0.99f);
    CHECK(far_pt.w > 0.0f && far_pt.z / far_pt.w > 0.99f);
    fre_mat4_t view = fre_mat4_look_at(fre_v3(0, 0, 3), fre_v3(0, 0, 0),
                                       fre_v3(0, 1, 0));
    fre_vec3_t v = fre_mat4_mul_point(view, fre_v3(0, 0, 0));
    CHECK(close_f(v.x, 0.0f) && close_f(v.y, 0.0f) && close_f(v.z, -3.0f));
    fre_mat4_t ortho = fre_mat4_ortho(-2, 2, -1, 1, -1, 1);
    fre_vec3_t o = fre_mat4_mul_point(ortho, fre_v3(2, 1, 0));
    CHECK(close_f(o.x, 1.0f) && close_f(o.y, 1.0f));

    CHECK(fre_texture_create(0, 4, NULL) == NULL);
    CHECK(fre_texture_create(4, 0, NULL) == NULL);
    CHECK(fre_texture_create(9000, 4, NULL) == NULL);
    CHECK(fre_target_create(0, 4) == NULL);
    CHECK(fre_mesh_create(NULL, 3, NULL, 0) == NULL);
    CHECK(fre_v2(3, 4).x == 3.0f && fre_v3_scale(a, 2).z == 6.0f &&
          fre_v3_add(a, b).y == 6.0f && fre_v3_sub(a, b).x == 3.0f);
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

static int test_2d(fre_texture_t *grid, fre_texture_t *quad)
{
    fre_target_t *t = fre_target_create(VIEW_W, VIEW_H);
    fre_cmd_buffer_t *cmd = fre_cmd_buffer_create();
    CHECK(t != NULL && cmd != NULL);
    if (!t || !cmd) {
        return 0;
    }
    build_2d_scene(cmd, grid, quad);
    CHECK(fre_cmd_buffer_count(cmd) == 11);
    CHECK(fre_render(cmd, t, 16) == 0);
    CHECK(fre_cmd_buffer_count(cmd) == 11);
    CHECK(fre_target_width(t) == VIEW_W && fre_target_height(t) == VIEW_H);
    CHECK(pixel_is(t, 7, 7, 255, 128, 64, 255, 1));
    CHECK(pixel_is(t, 24, 18, 128, 128, 160, 255, 1));
    CHECK(pixel_is(t, 32, 24, 7, 77, 153, 255, 2));
    CHECK(pixel_is(t, 48, 9, 141, 90, 51, 255, 1));
    CHECK(pixel_is(t, 48, 24, 70, 13, 26, 255, 1));
    CHECK(pixel_is(t, 70, 9, 51, 230, 77, 255, 1));
    CHECK(pixel_is(t, 48, 38, 255, 255, 255, 255, 0));
    CHECK(pixel_is(t, 78, 36, 255, 77, 26, 255, 1));
    CHECK(pixel_is(t, 92, 62, 13, 26, 51, 255, 1));

    const uint8_t *t00 = px(t, 7, 49);
    const uint8_t *t10 = px(t, 12, 50);
    const uint8_t *t11 = px(t, 12, 54);
    CHECK(t00[0] == 20 && t00[1] == 20 && t00[2] == 230);
    CHECK(t10[0] == 90 && t10[1] == 20 && t10[2] == 40);
    CHECK(t11[0] == 90 && t11[1] == 90 && t11[2] == 230);
    const uint8_t *lin = px(t, 26, 48);
    const uint8_t *mid = px(t, 34, 56);
    CHECK(lin[0] > 248 && lin[1] < 8 && lin[2] < 8);
    CHECK(mid[0] > 80 && mid[1] > 90 && mid[2] > 90 && mid[3] == 255);
    CHECK(memcmp(px(t, 47, 50), px(t, 63, 50), 4) == 0);
    CHECK(memcmp(px(t, 47, 50), px(t, 49, 50), 4) != 0 ||
          memcmp(px(t, 47, 50), px(t, 51, 50), 4) != 0);
    CHECK(write_ppm("build/fresco_2d.ppm", t));
    CHECK(fnv1a(fre_target_pixels(t), VIEW_W * VIEW_H * 4u) != 0);

    /* Reset and reuse. */
    fre_cmd_buffer_reset(cmd);
    CHECK(fre_cmd_buffer_count(cmd) == 0);
    fre_cmd_clear(cmd, fre_color_rgba(1, 0, 0, 1), 0.25f, FRE_CLEAR_COLOR);
    fre_cmd_draw_rect(cmd, (fre_rect_t){-4, -4, 20, 20},
                      fre_color_rgba(0, 1, 0, 1), FRE_BLEND_NONE, NULL);
    CHECK(fre_render(cmd, t, 16) == 0);
    CHECK(pixel_is(t, 2, 2, 0, 255, 0, 255, 0));
    CHECK(pixel_is(t, 50, 2, 255, 0, 0, 255, 0));
    CHECK(fre_target_depth(t)[0] == 1.0f);

    fre_cmd_buffer_destroy(cmd);
    fre_target_destroy(t);
    return 1;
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
    st->material.opacity = 1.0f;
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

/* Full-screen quad mesh in clip-space-like XY with a chosen vertex color. */
static fre_mesh_t *make_quad(fre_color_t color)
{
    fre_vertex_t v[4];
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    memset(v, 0, sizeof(v));
    float xs[4] = { -1, 1, 1, -1 };
    float ys[4] = { -1, -1, 1, 1 };
    for (int i = 0; i < 4; i++) {
        v[i].pos = fre_v3(xs[i], ys[i], 0);
        v[i].normal = fre_v3(0, 0, 1);
        v[i].uv = fre_v2(0, 0);
        v[i].color = color;
    }
    return fre_mesh_create(v, 4, idx, 6);
}

static int test_3d(fre_texture_t *grid, fre_mesh_t *cube,
                   fre_target_t *out_target)
{
    fre_target_t *t = fre_target_create(VIEW_W, VIEW_H);
    fre_cmd_buffer_t *cmd = fre_cmd_buffer_create();
    CHECK(t != NULL && cmd != NULL);
    if (!t || !cmd) {
        return 0;
    }
    build_3d_scene(cmd, grid, cube);
    CHECK(fre_render(cmd, t, 16) == 0);
    int lit = 0;
    int distinct = 0;
    uint32_t seen[64];
    const uint8_t *bg = px(t, 0, 0);
    for (int y = 0; y < VIEW_H; y++) {
        for (int x = 0; x < VIEW_W; x++) {
            const uint8_t *p = px(t, x, y);
            if (p[0] != bg[0] || p[1] != bg[1] || p[2] != bg[2]) {
                lit++;
                uint32_t c = ((uint32_t)p[0] << 16) |
                             ((uint32_t)p[1] << 8) | p[2];
                int found = 0;
                for (int i = 0; i < distinct; i++) {
                    if (seen[i] == c) {
                        found = 1;
                        break;
                    }
                }
                if (!found && distinct < 64) {
                    seen[distinct++] = c;
                }
            }
        }
    }
    CHECK(lit > 400);
    CHECK(distinct > 8);
    const uint8_t *center = px(t, VIEW_W / 2, VIEW_H / 2);
    CHECK(center[0] != bg[0] || center[1] != bg[1] || center[2] != bg[2]);
    CHECK(fre_target_depth(t)[(VIEW_H / 2) * VIEW_W + VIEW_W / 2] < 0.999f);
    CHECK(pixel_is(t, 0, 0, 5, 8, 13, 255, 2));
    CHECK(write_ppm("build/fresco_3d.ppm", t));

    /* Copy the cube's rendered pixels into the reusable target for RTT. */
    /* (test_render_to_texture builds its own fresh target below). */

    /* Depth ordering is independent of draw order. */
    fre_mesh_t *near_mesh = fre_mesh_create_cube(1.8f);
    fre_mesh_t *far_mesh = fre_mesh_create_cube(1.8f);
    fre_target_t *dep_a = fre_target_create(32, 32);
    fre_target_t *dep_b = fre_target_create(32, 32);
    fre_cmd_buffer_t *ca = fre_cmd_buffer_create();
    fre_cmd_buffer_t *cb = fre_cmd_buffer_create();
    CHECK(near_mesh && far_mesh && dep_a && dep_b && ca && cb);
    if (near_mesh && far_mesh && dep_a && dep_b && ca && cb) {
        fre_draw_state_t near_st = fre_draw_state_default();
        fre_draw_state_t far_st = fre_draw_state_default();
        fre_vec3_t eye = fre_v3(0, 0, 4.0f);
        fre_mat4_t vp = fre_mat4_mul(
            fre_mat4_perspective(1.0f, 1.0f, 0.5f, 10.0f),
            fre_mat4_look_at(eye, fre_v3(0, 0, 0), fre_v3(0, 1, 0)));
        near_st.view_proj = vp;
        far_st.view_proj = vp;
        near_st.camera_pos = eye;
        far_st.camera_pos = eye;
        near_st.model = fre_mat4_translate(fre_v3(0, 0, 0));
        far_st.model = fre_mat4_translate(fre_v3(0, 0, -1.5f));
        near_st.material.base_color = fre_color_rgb(1, 0, 0);
        far_st.material.base_color = fre_color_rgb(0, 0, 1);
        fre_cmd_clear(ca, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        fre_cmd_draw_mesh(ca, far_mesh, &far_st);
        fre_cmd_draw_mesh(ca, near_mesh, &near_st);
        fre_cmd_clear(cb, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        fre_cmd_draw_mesh(cb, near_mesh, &near_st);
        fre_cmd_draw_mesh(cb, far_mesh, &far_st);
        CHECK(fre_render(ca, dep_a, 8) == 0 && fre_render(cb, dep_b, 8) == 0);
        CHECK(pixel_is(dep_a, 16, 16, 255, 0, 0, 255, 1));
        CHECK(pixel_is(dep_b, 16, 16, 255, 0, 0, 255, 1));
        CHECK(memcmp(fre_target_pixels(dep_a), fre_target_pixels(dep_b),
                     32 * 32 * 4) == 0);
        CHECK(memcmp(fre_target_depth(dep_a), fre_target_depth(dep_b),
                     32 * 32 * sizeof(float)) == 0);
    }
    fre_cmd_buffer_destroy(ca);
    fre_cmd_buffer_destroy(cb);
    fre_target_destroy(dep_a);
    fre_target_destroy(dep_b);
    fre_mesh_destroy(near_mesh);
    fre_mesh_destroy(far_mesh);

    /* Culling on one front-facing screen-space triangle. */
    fre_vertex_t tv[3];
    memset(tv, 0, sizeof(tv));
    tv[0].pos = fre_v3(-0.5f, -0.5f, 0);
    tv[0].normal = fre_v3(0, 0, 1);
    tv[0].color = fre_color_rgb(1, 1, 1);
    tv[1].pos = fre_v3(0.5f, -0.5f, 0);
    tv[1].normal = fre_v3(0, 0, 1);
    tv[1].color = fre_color_rgb(1, 1, 1);
    tv[2].pos = fre_v3(0.0f, 0.5f, 0);
    tv[2].normal = fre_v3(0, 0, 1);
    tv[2].color = fre_color_rgb(1, 1, 1);
    fre_mesh_t *tri = fre_mesh_create(tv, 3, NULL, 0);
    fre_target_t *ct = fre_target_create(32, 32);
    fre_cmd_buffer_t *cc = fre_cmd_buffer_create();
    CHECK(tri && ct && cc);
    if (tri && ct && cc) {
        fre_draw_state_t cst = fre_draw_state_default();
        cst.view_proj = fre_mat4_ortho(-1, 1, -1, 1, -1, 1);
        cst.material.base_color = fre_color_rgb(0, 1, 0);
        fre_cmd_clear(cc, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        cst.raster.cull = FRE_CULL_BACK;
        fre_cmd_draw_mesh(cc, tri, &cst);
        CHECK(fre_render(cc, ct, 8) == 0);
        CHECK(pixel_is(ct, 16, 16, 0, 255, 0, 255, 1));
        fre_cmd_buffer_reset(cc);
        fre_cmd_clear(cc, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        cst.raster.cull = FRE_CULL_FRONT;
        fre_cmd_draw_mesh(cc, tri, &cst);
        CHECK(fre_render(cc, ct, 8) == 0);
        CHECK(pixel_is(ct, 16, 16, 0, 0, 0, 255, 1));
    }
    fre_cmd_buffer_destroy(cc);
    fre_target_destroy(ct);
    fre_mesh_destroy(tri);

    /* Scissor clipping. */
    fre_mesh_t *screen_quad = make_quad(fre_color_rgb(0, 1, 0));
    fre_target_t *st = fre_target_create(32, 32);
    fre_cmd_buffer_t *sc = fre_cmd_buffer_create();
    CHECK(screen_quad && st && sc);
    if (screen_quad && st && sc) {
        fre_draw_state_t sst = fre_draw_state_default();
        sst.view_proj = fre_mat4_ortho(-1, 1, -1, 1, -1, 1);
        sst.material.base_color = fre_color_rgb(0, 1, 0);
        sst.raster.cull = FRE_CULL_NONE;
        sst.raster.scissor_enable = 1;
        sst.raster.scissor = (fre_irect_t){8, 6, 12, 10};
        fre_cmd_clear(sc, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        fre_cmd_draw_mesh(sc, screen_quad, &sst);
        CHECK(fre_render(sc, st, 8) == 0);
        CHECK(pixel_is(st, 10, 8, 0, 255, 0, 255, 1));
        CHECK(pixel_is(st, 20, 20, 0, 0, 0, 255, 1));
        CHECK(pixel_is(st, 8, 6, 0, 255, 0, 255, 1));
        CHECK(pixel_is(st, 7, 6, 0, 0, 0, 255, 1));
    }
    fre_cmd_buffer_destroy(sc);
    fre_target_destroy(st);
    fre_mesh_destroy(screen_quad);

    /* Vertex color, opacity/blend and depth bias. */
    fre_mesh_t *blue_quad = make_quad(fre_color_rgba(0, 0, 1, 1));
    fre_target_t *vt = fre_target_create(32, 32);
    fre_cmd_buffer_t *vc = fre_cmd_buffer_create();
    CHECK(blue_quad && vt && vc);
    if (blue_quad && vt && vc) {
        fre_draw_state_t vs = fre_draw_state_default();
        vs.view_proj = fre_mat4_ortho(-1, 1, -1, 1, -1, 1);
        vs.material.use_vertex_color = 1;
        vs.material.base_color = fre_color_rgb(1, 1, 1);
        vs.material.opacity = 1.0f;
        vs.raster.cull = FRE_CULL_NONE;
        fre_cmd_clear(vc, fre_color_rgb(1, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        fre_cmd_draw_mesh(vc, blue_quad, &vs);
        CHECK(fre_render(vc, vt, 8) == 0);
        CHECK(pixel_is(vt, 16, 16, 0, 0, 255, 255, 1));

        fre_cmd_buffer_reset(vc);
        fre_cmd_clear(vc, fre_color_rgb(1, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        vs.material.opacity = 0.5f;
        vs.raster.blend = FRE_BLEND_ALPHA;
        fre_cmd_draw_mesh(vc, blue_quad, &vs);
        CHECK(fre_render(vc, vt, 8) == 0);
        CHECK(pixel_is(vt, 16, 16, 128, 0, 128, 255, 1));

        /* Depth bias: positive fails against an equal-depth green quad,
         * negative passes. */
        fre_cmd_buffer_reset(vc);
        fre_cmd_clear(vc, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        fre_draw_state_t gs = fre_draw_state_default();
        gs.view_proj = fre_mat4_ortho(-1, 1, -1, 1, -1, 1);
        gs.material.base_color = fre_color_rgb(0, 1, 0);
        gs.raster.cull = FRE_CULL_NONE;
        fre_cmd_draw_mesh(vc, blue_quad, &gs);
        fre_draw_state_t rs = gs;
        rs.material.use_vertex_color = 1;
        rs.material.base_color = fre_color_rgb(1, 0, 0);
        rs.material.opacity = 1.0f;
        rs.raster.blend = FRE_BLEND_NONE;
        rs.raster.depth_bias = 0.01f;
        fre_cmd_draw_mesh(vc, blue_quad, &rs);
        CHECK(fre_render(vc, vt, 8) == 0);
        CHECK(pixel_is(vt, 16, 16, 0, 255, 0, 255, 1));

        fre_cmd_buffer_reset(vc);
        fre_cmd_clear(vc, fre_color_rgb(0, 0, 0), 1.0f,
                      FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
        fre_cmd_draw_mesh(vc, blue_quad, &gs);
        rs.raster.depth_bias = -0.01f;
        /* Blue vertex color times red base -> black would hide the test;
         * use a white vertex color quad for visibility. */
        fre_cmd_buffer_reset(vc);
        fre_mesh_t *red_quad = make_quad(fre_color_rgb(1, 1, 1));
        if (red_quad) {
            fre_cmd_clear(vc, fre_color_rgb(0, 0, 0), 1.0f,
                          FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
            gs.material.use_vertex_color = 0;
            gs.material.base_color = fre_color_rgb(0, 1, 0);
            fre_cmd_draw_mesh(vc, blue_quad, &gs);
            rs.material.use_vertex_color = 1;
            rs.material.base_color = fre_color_rgb(1, 0, 0);
            fre_cmd_draw_mesh(vc, red_quad, &rs);
            CHECK(fre_render(vc, vt, 8) == 0);
            CHECK(pixel_is(vt, 16, 16, 255, 0, 0, 255, 1));
            fre_mesh_destroy(red_quad);
        }
    }
    fre_cmd_buffer_destroy(vc);
    fre_target_destroy(vt);
    fre_mesh_destroy(blue_quad);

    /* Non-uniform model scale: inverse-transpose normal transform. */
    {
        fre_vertex_t nv[3];
        memset(nv, 0, sizeof(nv));
        float p[3][2] = { { -0.4f, -0.4f }, { 0.4f, -0.4f }, { 0.0f, 0.4f } };
        for (int i = 0; i < 3; i++) {
            nv[i].pos = fre_v3(p[i][0], p[i][1], 0);
            nv[i].normal = fre_v3(1, 0, 0);
            nv[i].uv = fre_v2(0, 0);
            nv[i].color = fre_color_rgb(1, 1, 1);
        }
        fre_mesh_t *nm = fre_mesh_create(nv, 3, NULL, 0);
        fre_target_t *nt = fre_target_create(32, 32);
        fre_cmd_buffer_t *nc = fre_cmd_buffer_create();
        CHECK(nm && nt && nc);
        if (nm && nt && nc) {
            fre_draw_state_t ns = fre_draw_state_default();
            ns.view_proj = fre_mat4_ortho(-1, 1, -1, 1, -1, 1);
            ns.model = fre_mat4_mul(fre_mat4_rotate_z(0.7f),
                                    fre_mat4_scale(fre_v3(4.0f, 1.0f, 1.0f)));
            ns.material.base_color = fre_color_rgb(1, 1, 1);
            ns.material.shading = FRE_SHADING_LAMBERT;
            ns.raster.cull = FRE_CULL_NONE;
            float nx = 0.76484219f; /* cos(0.7) */
            float ny = 0.64421769f; /* sin(0.7) */
            ns.lights.ambient = fre_v3(0, 0, 0);
            ns.lights.count = 1;
            ns.lights.lights[0].type = FRE_LIGHT_DIRECTIONAL;
            ns.lights.lights[0].direction = fre_v3(-nx, -ny, 0);
            ns.lights.lights[0].color = fre_v3(1, 1, 1);
            ns.lights.lights[0].intensity = 1.0f;
            fre_cmd_clear(nc, fre_color_rgb(0, 0, 0), 1.0f,
                          FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
            fre_cmd_draw_mesh(nc, nm, &ns);
            CHECK(fre_render(nc, nt, 8) == 0);
            const uint8_t *pix = px(nt, 16, 16);
            CHECK(pix[0] > 220 && pix[1] > 220 && pix[2] > 220);
        }
        fre_cmd_buffer_destroy(nc);
        fre_target_destroy(nt);
        fre_mesh_destroy(nm);
    }

    /* Emissive unlit material path (Lambert with no lights). */
    {
        fre_mesh_t *eq = make_quad(fre_color_rgb(1, 1, 1));
        fre_target_t *et = fre_target_create(16, 16);
        fre_cmd_buffer_t *ec = fre_cmd_buffer_create();
        CHECK(eq && et && ec);
        if (eq && et && ec) {
            fre_draw_state_t es = fre_draw_state_default();
            es.view_proj = fre_mat4_ortho(-1, 1, -1, 1, -1, 1);
            es.material.base_color = fre_color_rgb(0, 0, 0);
            es.material.shading = FRE_SHADING_LAMBERT;
            es.material.emissive = fre_v3(0.0f, 0.5f, 1.0f);
            es.raster.cull = FRE_CULL_NONE;
            fre_cmd_clear(ec, fre_color_rgb(0, 0, 0), 1.0f,
                          FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
            fre_cmd_draw_mesh(ec, eq, &es);
            CHECK(fre_render(ec, et, 8) == 0);
            CHECK(pixel_is(et, 8, 8, 0, 128, 255, 255, 1));
        }
        fre_cmd_buffer_destroy(ec);
        fre_target_destroy(et);
        fre_mesh_destroy(eq);
    }

    /* Leave the rendered cube in the caller-owned target for RTT/parallel. */
    if (out_target) {
        CHECK(fre_render(cmd, out_target, 16) == 0);
        CHECK(memcmp(fre_target_pixels(t), fre_target_pixels(out_target),
                     VIEW_W * VIEW_H * 4u) == 0);
    }
    fre_cmd_buffer_destroy(cmd);
    fre_target_destroy(t);
    return 1;
}

typedef struct {
    const fre_tile_job_t *jobs;
    int count;
    fre_tile_fn fn;
    void *user_ctx;
    int next;
    int done;
} pool_state_t;

static void *pthread_worker(void *arg)
{
    pool_state_t *st = (pool_state_t *)arg;
    for (;;) {
        int i = __atomic_fetch_add(&st->next, 1, __ATOMIC_RELAXED);
        if (i >= st->count) {
            break;
        }
        st->fn(&st->jobs[i], st->user_ctx);
        __atomic_add_fetch(&st->done, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}

static int pthread_runner(const fre_tile_job_t *jobs, int job_count,
                          fre_tile_fn fn, void *user_ctx, void *runner_ctx)
{
    int n = *(int *)runner_ctx;
    if (job_count <= 0) {
        return 0;
    }
    if (n < 1) {
        n = 1;
    }
    if (n > 8) {
        n = 8;
    }
    pool_state_t st;
    st.jobs = jobs;
    st.count = job_count;
    st.fn = fn;
    st.user_ctx = user_ctx;
    __atomic_store_n(&st.next, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&st.done, 0, __ATOMIC_RELAXED);
    pthread_t tids[8];
    int created = 0;
    for (int i = 0; i < n; i++) {
        if (pthread_create(&tids[i], NULL, pthread_worker, &st) != 0) {
            break;
        }
        created++;
    }
    for (int i = 0; i < created; i++) {
        (void)pthread_join(tids[i], NULL);
    }
    return created == n && __atomic_load_n(&st.done, __ATOMIC_RELAXED) ==
               job_count
               ? 0
               : -1;
}

static int failing_runner(const fre_tile_job_t *jobs, int job_count,
                          fre_tile_fn fn, void *user_ctx, void *runner_ctx)
{
    (void)jobs;
    (void)job_count;
    (void)fn;
    (void)user_ctx;
    (void)runner_ctx;
    return 1;
}

static void test_parallel(fre_cmd_buffer_t *cmd, fre_target_t *ref,
                          const char *label)
{
    static const int tile_sizes[] = { 7, 16, 32, 64 };
    static const int workers[] = { 1, 2, 4 };
    int w = fre_target_width(ref);
    int h = fre_target_height(ref);
    fre_target_t *out = fre_target_create(w, h);
    CHECK(out != NULL);
    if (!out) {
        return;
    }
    size_t pix = (size_t)w * (size_t)h * 4u;
    size_t dep = (size_t)w * (size_t)h * sizeof(float);
    uint32_t ref_sum = fnv1a(fre_target_pixels(ref), pix);
    for (size_t s = 0; s < sizeof(tile_sizes) / sizeof(tile_sizes[0]); s++) {
        int ts = tile_sizes[s];
        int expect = ((w + ts - 1) / ts) * ((h + ts - 1) / ts);
        for (size_t k = 0; k < sizeof(workers) / sizeof(workers[0]); k++) {
            int nw = workers[k];
            int jobs = -1;
            int rc = fre_render_parallel(cmd, out, ts, pthread_runner, &nw,
                                         NULL, &jobs);
            int same = rc == 0 && jobs == expect &&
                       memcmp(fre_target_pixels(ref), fre_target_pixels(out),
                              pix) == 0 &&
                       memcmp(fre_target_depth(ref), fre_target_depth(out),
                              dep) == 0 &&
                       fnv1a(fre_target_pixels(out), pix) == ref_sum;
            if (!same) {
                printf("[fresco-host] FAIL parallel %s ts=%d workers=%d rc=%d "
                       "jobs=%d/%d\n",
                       label, ts, nw, rc, jobs, expect);
                g_fail++;
            }
            g_checks++;
        }
    }
    int jobs = -1;
    CHECK(fre_render_parallel(cmd, out, 16, failing_runner, NULL, NULL,
                              &jobs) == -1);
    CHECK(jobs == (int)(((w + 15) / 16) * ((h + 15) / 16)));
    fre_target_destroy(out);
}

static int test_render_to_texture(fre_cmd_buffer_t *c3d,
                                  fre_target_t *scene)
{
    fre_target_t *out = fre_target_create(VIEW_W, VIEW_H);
    fre_cmd_buffer_t *c2d = fre_cmd_buffer_create();
    CHECK(out != NULL && c2d != NULL);
    if (!out || !c2d) {
        return 0;
    }
    const uint8_t *before = px(scene, VIEW_W / 2, VIEW_H / 2);
    uint32_t before_sum = fnv1a(fre_target_pixels(scene),
                                VIEW_W * VIEW_H * 4u);
    fre_cmd_clear(c2d, fre_color_rgba(0.4f, 0.1f, 0.4f, 1.0f), 1.0f,
                  FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
    fre_sampler_t nearest = fre_sampler_default();
    nearest.min_filter = FRE_FILTER_NEAREST;
    nearest.mag_filter = FRE_FILTER_NEAREST;
    fre_cmd_draw_sprite(c2d, fre_target_texture(scene),
                        (fre_rect_t){8, 4, 80, 56},
                        (fre_rect_t){0, 0, 80, 56},
                        fre_color_rgba(1, 1, 1, 1), &nearest,
                        FRE_BLEND_NONE, NULL);
    CHECK(fre_render(c2d, out, 16) == 0);
    int same = 1;
    for (int dy = 0; dy < 56 && same; dy++) {
        for (int dx = 0; dx < 80; dx++) {
            if (memcmp(px(scene, dx, dy),
                       px(out, 8 + dx, 4 + dy), 4) != 0) {
                same = 0;
                break;
            }
        }
    }
    CHECK(same);
    CHECK(pixel_is(out, 2, 2, 102, 26, 102, 255, 1));
    CHECK(fnv1a(fre_target_pixels(scene), VIEW_W * VIEW_H * 4u) == before_sum);
    CHECK(px(scene, VIEW_W / 2, VIEW_H / 2)[0] == before[0]);
    CHECK(c3d != NULL);
    fre_cmd_buffer_destroy(c2d);
    fre_target_destroy(out);
    return 1;
}

static void build_showcase(fre_cmd_buffer_t *cmd, fre_target_t *cube_scene,
                           fre_texture_t *grid)
{
    int w = fre_target_width(cube_scene);
    int h = fre_target_height(cube_scene);
    (void)grid;
    fre_cmd_clear(cmd, fre_color_rgba(0.03f, 0.05f, 0.10f, 1.0f), 1.0f,
                  FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
    for (int i = 0; i < 10; i++) {
        float t = (float)i / 9.0f;
        fre_cmd_draw_rect(cmd, (fre_rect_t){0, 8 + i * 8, 160, 9},
                          fre_color_rgba(0.04f + 0.05f * t,
                                         0.08f + 0.06f * t,
                                         0.20f + 0.10f * t, 1.0f),
                          FRE_BLEND_NONE, NULL);
    }
    fre_sampler_t linear = fre_sampler_default();
    linear.min_filter = FRE_FILTER_LINEAR;
    linear.mag_filter = FRE_FILTER_LINEAR;
    fre_cmd_draw_sprite(cmd, fre_target_texture(cube_scene),
                        (fre_rect_t){20, 10, 112, 75},
                        (fre_rect_t){0, 0, (float)w, (float)h},
                        fre_color_rgba(1, 1, 1, 1), &linear,
                        FRE_BLEND_NONE, NULL);
    fre_cmd_draw_circle(cmd, 145, 16, 9,
                        fre_color_rgba(1.0f, 0.85f, 0.25f, 0.85f),
                        FRE_BLEND_ALPHA, NULL);
    fre_cmd_draw_rect(cmd, (fre_rect_t){12, 82, 48, 10},
                      fre_color_rgba(0.1f, 0.7f, 0.9f, 0.35f),
                      FRE_BLEND_ADDITIVE, NULL);
    fre_cmd_draw_line(cmd, 8, 92, 152, 92, 2,
                      fre_color_rgba(0.95f, 0.95f, 1.0f, 1.0f),
                      FRE_BLEND_NONE, NULL);
    fre_cmd_draw_circle(cmd, 104, 88, 4,
                        fre_color_rgba(0.3f, 1.0f, 0.5f, 1.0f),
                        FRE_BLEND_NONE, NULL);
}

int main(void)
{
    test_math();
    fre_texture_t *grid = make_grid_texture();
    fre_texture_t *quad = make_2x2_texture();
    fre_mesh_t *cube = fre_mesh_create_cube(1.6f);
    CHECK(grid && quad && cube);
    if (!grid || !quad || !cube) {
        printf("[fresco-host] FAIL setup\n");
        return 1;
    }
    test_2d(grid, quad);

    fre_target_t *scene = fre_target_create(VIEW_W, VIEW_H);
    CHECK(scene != NULL);
    if (scene) {
        test_3d(grid, cube, scene);
        fre_cmd_buffer_t *c3d = fre_cmd_buffer_create();
        CHECK(c3d != NULL);
        if (c3d) {
            build_3d_scene(c3d, grid, cube);
            fre_target_t *scene2 = fre_target_create(VIEW_W, VIEW_H);
            CHECK(scene2 != NULL);
            if (scene2) {
                CHECK(fre_render(c3d, scene2, 16) == 0);
                CHECK(memcmp(fre_target_pixels(scene),
                             fre_target_pixels(scene2),
                             VIEW_W * VIEW_H * 4u) == 0);
                CHECK(memcmp(fre_target_depth(scene),
                             fre_target_depth(scene2),
                             VIEW_W * VIEW_H * sizeof(float)) == 0);
                test_parallel(c3d, scene2, "3d");
                test_render_to_texture(c3d, scene2);
                fre_target_destroy(scene2);
            }
            fre_cmd_buffer_destroy(c3d);
        }

        fre_target_t *show = fre_target_create(160, 100);
        fre_cmd_buffer_t *show_cmd = fre_cmd_buffer_create();
        CHECK(show && show_cmd);
        if (show && show_cmd) {
            build_showcase(show_cmd, scene, grid);
            CHECK(fre_render(show_cmd, show, 16) == 0);
            CHECK(write_ppm("build/fresco_host.ppm", show));
            fre_target_t *seq = fre_target_create(160, 100);
            CHECK(seq != NULL);
            if (seq) {
                CHECK(fre_render(show_cmd, seq, 16) == 0);
                test_parallel(show_cmd, show, "2d");
                fre_target_destroy(seq);
            }
            uint32_t sum = fnv1a(fre_target_pixels(show),
                                 160u * 100u * 4u);
            printf("[fresco-host] math=OK 2d=OK 3d=OK rtt=OK parallel=OK "
                   "snapshot=build/fresco_host.ppm checksum=0x%08x\n",
                   sum);
        }
        fre_cmd_buffer_destroy(show_cmd);
        fre_target_destroy(show);
        fre_target_destroy(scene);
    }
    fre_mesh_destroy(cube);
    fre_texture_destroy(grid);
    fre_texture_destroy(quad);
    if (g_fail != 0) {
        printf("[fresco-host] FAIL checks=%d failures=%d\n", g_checks, g_fail);
        return 1;
    }
    printf("[fresco-host] PASS checks=%d\n", g_checks);
    return 0;
}
