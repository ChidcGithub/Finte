/* Fresco software 2D/3D rendering engine implementation.
 *
 * See fresco.h for the public contract.  The renderer is intentionally
 * self-contained: pure C math (no libm), dynamic arrays via malloc/realloc,
 * immutable render plans built once per render call, and disjoint tile jobs
 * suitable for any parallel job runner.
 */
#include <fresco.h>
#include <stdlib.h>
#include <string.h>

/* ---- small math helpers --------------------------------------------- */
static float fre_clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static float fre_fabsf(float v)
{
    return v < 0.0f ? -v : v;
}

static float fre_minf(float a, float b)
{
    return a < b ? a : b;
}

static float fre_maxf(float a, float b)
{
    return a > b ? a : b;
}

static int fre_floor_i(float v)
{
    int i = (int)v;
    if ((float)i > v) {
        i--;
    }
    return i;
}

static int fre_ceil_i(float v)
{
    int i = (int)v;
    if ((float)i < v) {
        i++;
    }
    return i;
}

static float fre_sqrtf(float x)
{
    if (!(x > 0.0f)) {
        return 0.0f;
    }
    /* Fast inverse-square-root seed converted back to sqrt via Newton. */
    union {
        float f;
        uint32_t u;
    } v;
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

static void fre_sincosf(float x, float *s, float *c)
{
    const float pi = 3.14159265358979323846f;
    const float two_pi = 6.28318530717958647692f;
    float k = (x + pi) / two_pi;
    int ki = fre_floor_i(k);
    x -= (float)ki * two_pi;
    float sign_c = 1.0f;
    if (x > pi * 0.5f) {
        x = pi - x;
        sign_c = -1.0f;
    } else if (x < -pi * 0.5f) {
        x = -pi - x;
        sign_c = -1.0f;
    }
    float x2 = x * x;
    float sp = x * (1.0f - x2 / 6.0f *
                    (1.0f - x2 / 20.0f *
                     (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
    float cp = 1.0f - x2 * 0.5f *
                         (1.0f - x2 / 12.0f *
                          (1.0f - x2 / 30.0f * (1.0f - x2 / 56.0f)));
    if (s) {
        *s = sp;
    }
    if (c) {
        *c = cp * sign_c;
    }
}

static float fre_pow_int(float base, int e)
{
    if (e < 1) {
        e = 1;
    }
    if (e > 128) {
        e = 128;
    }
    float r = 1.0f;
    float b = base;
    while (e > 0) {
        if (e & 1) {
            r *= b;
        }
        b *= b;
        e >>= 1;
    }
    return r;
}

/* ---- public math ----------------------------------------------------- */
fre_vec2_t fre_v2(float x, float y)
{
    fre_vec2_t v = { x, y };
    return v;
}

fre_vec3_t fre_v3(float x, float y, float z)
{
    fre_vec3_t v = { x, y, z };
    return v;
}

fre_vec3_t fre_v3_add(fre_vec3_t a, fre_vec3_t b)
{
    return fre_v3(a.x + b.x, a.y + b.y, a.z + b.z);
}

fre_vec3_t fre_v3_sub(fre_vec3_t a, fre_vec3_t b)
{
    return fre_v3(a.x - b.x, a.y - b.y, a.z - b.z);
}

fre_vec3_t fre_v3_scale(fre_vec3_t a, float s)
{
    return fre_v3(a.x * s, a.y * s, a.z * s);
}

float fre_v3_dot(fre_vec3_t a, fre_vec3_t b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

fre_vec3_t fre_v3_cross(fre_vec3_t a, fre_vec3_t b)
{
    return fre_v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                  a.x * b.y - a.y * b.x);
}

float fre_v3_length(fre_vec3_t a)
{
    return fre_sqrtf(fre_v3_dot(a, a));
}

fre_vec3_t fre_v3_normalize(fre_vec3_t a)
{
    float len = fre_v3_length(a);
    if (len <= 1e-12f) {
        return fre_v3(0.0f, 0.0f, 1.0f);
    }
    return fre_v3_scale(a, 1.0f / len);
}

fre_color_t fre_color_rgba(float r, float g, float b, float a)
{
    fre_color_t c = { r, g, b, a };
    return c;
}

fre_color_t fre_color_rgb(float r, float g, float b)
{
    return fre_color_rgba(r, g, b, 1.0f);
}

fre_color_t fre_color_hex(uint32_t rgba)
{
    return fre_color_rgba((float)((rgba >> 24) & 0xFFu) / 255.0f,
                          (float)((rgba >> 16) & 0xFFu) / 255.0f,
                          (float)((rgba >> 8) & 0xFFu) / 255.0f,
                          (float)(rgba & 0xFFu) / 255.0f);
}

fre_mat4_t fre_mat4_identity(void)
{
    fre_mat4_t m;
    memset(&m, 0, sizeof(m));
    m.m[0] = 1.0f;
    m.m[5] = 1.0f;
    m.m[10] = 1.0f;
    m.m[15] = 1.0f;
    return m;
}

fre_mat4_t fre_mat4_mul(fre_mat4_t a, fre_mat4_t b)
{
    fre_mat4_t out;
    memset(&out, 0, sizeof(out));
    for (int c = 0; c < 4; c++) {
        for (int r = 0; r < 4; r++) {
            float v = 0.0f;
            for (int k = 0; k < 4; k++) {
                v += a.m[k * 4 + r] * b.m[c * 4 + k];
            }
            out.m[c * 4 + r] = v;
        }
    }
    return out;
}

fre_mat4_t fre_mat4_translate(fre_vec3_t t)
{
    fre_mat4_t m = fre_mat4_identity();
    m.m[12] = t.x;
    m.m[13] = t.y;
    m.m[14] = t.z;
    return m;
}

fre_mat4_t fre_mat4_scale(fre_vec3_t s)
{
    fre_mat4_t m = fre_mat4_identity();
    m.m[0] = s.x;
    m.m[5] = s.y;
    m.m[10] = s.z;
    return m;
}

fre_mat4_t fre_mat4_rotate_x(float radians)
{
    fre_mat4_t m = fre_mat4_identity();
    float s, c;
    fre_sincosf(radians, &s, &c);
    m.m[5] = c;
    m.m[6] = s;
    m.m[9] = -s;
    m.m[10] = c;
    return m;
}

fre_mat4_t fre_mat4_rotate_y(float radians)
{
    fre_mat4_t m = fre_mat4_identity();
    float s, c;
    fre_sincosf(radians, &s, &c);
    m.m[0] = c;
    m.m[2] = -s;
    m.m[8] = s;
    m.m[10] = c;
    return m;
}

fre_mat4_t fre_mat4_rotate_z(float radians)
{
    fre_mat4_t m = fre_mat4_identity();
    float s, c;
    fre_sincosf(radians, &s, &c);
    m.m[0] = c;
    m.m[1] = s;
    m.m[4] = -s;
    m.m[5] = c;
    return m;
}

fre_mat4_t fre_mat4_look_at(fre_vec3_t eye, fre_vec3_t target, fre_vec3_t up)
{
    fre_vec3_t f = fre_v3_normalize(fre_v3_sub(target, eye));
    fre_vec3_t s = fre_v3_normalize(fre_v3_cross(f, up));
    fre_vec3_t u = fre_v3_cross(s, f);
    fre_mat4_t m = fre_mat4_identity();
    m.m[0] = s.x;
    m.m[1] = u.x;
    m.m[2] = -f.x;
    m.m[4] = s.y;
    m.m[5] = u.y;
    m.m[6] = -f.y;
    m.m[8] = s.z;
    m.m[9] = u.z;
    m.m[10] = -f.z;
    m.m[12] = -fre_v3_dot(s, eye);
    m.m[13] = -fre_v3_dot(u, eye);
    m.m[14] = fre_v3_dot(f, eye);
    return m;
}

fre_mat4_t fre_mat4_perspective(float fovy_radians, float aspect,
                                float near_z, float far_z)
{
    fre_mat4_t m;
    memset(&m, 0, sizeof(m));
    float s, c;
    fre_sincosf(fovy_radians * 0.5f, &s, &c);
    float f = c / (s > 1e-8f ? s : 1e-8f);
    float inv = 1.0f / (near_z - far_z);
    m.m[0] = f / (aspect > 1e-8f ? aspect : 1e-8f);
    m.m[5] = f;
    m.m[10] = (far_z + near_z) * inv;
    m.m[11] = -1.0f;
    m.m[14] = (2.0f * far_z * near_z) * inv;
    return m;
}

fre_mat4_t fre_mat4_ortho(float left, float right, float bottom, float top,
                          float near_z, float far_z)
{
    fre_mat4_t m = fre_mat4_identity();
    m.m[0] = 2.0f / (right - left);
    m.m[5] = 2.0f / (top - bottom);
    m.m[10] = -2.0f / (far_z - near_z);
    m.m[12] = -(right + left) / (right - left);
    m.m[13] = -(top + bottom) / (top - bottom);
    m.m[14] = -(far_z + near_z) / (far_z - near_z);
    return m;
}

fre_vec4_t fre_mat4_mul_vec4(fre_mat4_t m, fre_vec4_t v)
{
    fre_vec4_t out;
    out.x = m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z + m.m[12] * v.w;
    out.y = m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z + m.m[13] * v.w;
    out.z = m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14] * v.w;
    out.w = m.m[3] * v.x + m.m[7] * v.y + m.m[11] * v.z + m.m[15] * v.w;
    return out;
}

fre_vec3_t fre_mat4_mul_point(fre_mat4_t m, fre_vec3_t p)
{
    fre_vec4_t v = fre_mat4_mul_vec4(m, (fre_vec4_t){ p.x, p.y, p.z, 1.0f });
    return fre_v3(v.x, v.y, v.z);
}

static void fre_normal_matrix(fre_mat4_t m, float out[9])
{
    float a = m.m[0], b = m.m[4], c = m.m[8];
    float d = m.m[1], e = m.m[5], f = m.m[9];
    float g = m.m[2], h = m.m[6], i = m.m[10];
    float c00 = e * i - f * h;
    float c01 = -(d * i - f * g);
    float c02 = d * h - e * g;
    float det = a * c00 + b * c01 + c * c02;
    if (fre_fabsf(det) < 1e-12f) {
        out[0] = 1; out[1] = 0; out[2] = 0;
        out[3] = 0; out[4] = 1; out[5] = 0;
        out[6] = 0; out[7] = 0; out[8] = 1;
        return;
    }
    float id = 1.0f / det;
    /* Inverse-transpose is the cofactor matrix / det.  Store it
     * column-major so normals multiply as out[0..2] for the x axis,
     * out[3..5] for y and out[6..8] for z. */
    out[0] = (e * i - f * h) * id;
    out[1] = (c * h - b * i) * id;
    out[2] = (b * f - c * e) * id;
    out[3] = (f * g - d * i) * id;
    out[4] = (a * i - c * g) * id;
    out[5] = (c * d - a * f) * id;
    out[6] = (d * h - e * g) * id;
    out[7] = (b * g - a * h) * id;
    out[8] = (a * e - b * d) * id;
}

/* ---- resources ------------------------------------------------------- */
struct fre_texture {
    int width;
    int height;
    uint8_t *rgba;
    int owned_by_target;
};

typedef struct fre_plan fre_plan_t;

struct fre_target {
    int width;
    int height;
    fre_texture_t color;
    float *depth;
};

fre_texture_t *fre_texture_create(int width, int height, const uint8_t *rgba8)
{
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        return NULL;
    }
    fre_texture_t *t = (fre_texture_t *)malloc(sizeof(*t));
    if (!t) {
        return NULL;
    }
    size_t bytes = (size_t)width * (size_t)height * 4u;
    t->rgba = (uint8_t *)malloc(bytes);
    if (!t->rgba) {
        free(t);
        return NULL;
    }
    t->width = width;
    t->height = height;
    t->owned_by_target = 0;
    if (rgba8) {
        memcpy(t->rgba, rgba8, bytes);
    } else {
        memset(t->rgba, 0, bytes);
    }
    return t;
}

void fre_texture_destroy(fre_texture_t *texture)
{
    if (!texture || texture->owned_by_target) {
        return;
    }
    free(texture->rgba);
    free(texture);
}

int fre_texture_width(const fre_texture_t *texture)
{
    return texture ? texture->width : 0;
}

int fre_texture_height(const fre_texture_t *texture)
{
    return texture ? texture->height : 0;
}

fre_target_t *fre_target_create(int width, int height)
{
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        return NULL;
    }
    fre_target_t *t = (fre_target_t *)malloc(sizeof(*t));
    if (!t) {
        return NULL;
    }
    memset(t, 0, sizeof(*t));
    size_t pixels = (size_t)width * (size_t)height;
    t->color.rgba = (uint8_t *)malloc(pixels * 4u);
    t->depth = (float *)malloc(pixels * sizeof(float));
    if (!t->color.rgba || !t->depth) {
        free(t->color.rgba);
        free(t->depth);
        free(t);
        return NULL;
    }
    t->width = width;
    t->height = height;
    t->color.width = width;
    t->color.height = height;
    t->color.owned_by_target = 1;
    memset(t->color.rgba, 0, pixels * 4u);
    for (size_t i = 0; i < pixels; i++) {
        t->depth[i] = 1.0f;
    }
    return t;
}

void fre_target_destroy(fre_target_t *target)
{
    if (!target) {
        return;
    }
    free(target->color.rgba);
    free(target->depth);
    free(target);
}

int fre_target_width(const fre_target_t *target)
{
    return target ? target->width : 0;
}

int fre_target_height(const fre_target_t *target)
{
    return target ? target->height : 0;
}

const uint8_t *fre_target_pixels(const fre_target_t *target)
{
    return target ? target->color.rgba : NULL;
}

const float *fre_target_depth(const fre_target_t *target)
{
    return target ? target->depth : NULL;
}

fre_texture_t *fre_target_texture(fre_target_t *target)
{
    return target ? &target->color : NULL;
}

struct fre_mesh {
    fre_vertex_t *vertices;
    uint32_t *indices;
    int vertex_count;
    int index_count;
};

fre_mesh_t *fre_mesh_create(const fre_vertex_t *vertices, int vertex_count,
                            const uint32_t *indices, int index_count)
{
    if (!vertices || vertex_count <= 0 ||
        (index_count > 0 && !indices) || index_count < 0) {
        return NULL;
    }
    fre_mesh_t *m = (fre_mesh_t *)malloc(sizeof(*m));
    if (!m) {
        return NULL;
    }
    memset(m, 0, sizeof(*m));
    m->vertices = (fre_vertex_t *)malloc(sizeof(fre_vertex_t) *
                                         (size_t)vertex_count);
    if (!m->vertices) {
        free(m);
        return NULL;
    }
    memcpy(m->vertices, vertices, sizeof(fre_vertex_t) * (size_t)vertex_count);
    m->vertex_count = vertex_count;
    if (index_count > 0) {
        m->indices = (uint32_t *)malloc(sizeof(uint32_t) *
                                        (size_t)index_count);
        if (!m->indices) {
            free(m->vertices);
            free(m);
            return NULL;
        }
        memcpy(m->indices, indices, sizeof(uint32_t) * (size_t)index_count);
        m->index_count = index_count;
    }
    return m;
}

void fre_mesh_destroy(fre_mesh_t *mesh)
{
    if (!mesh) {
        return;
    }
    free(mesh->vertices);
    free(mesh->indices);
    free(mesh);
}

int fre_mesh_vertex_count(const fre_mesh_t *mesh)
{
    return mesh ? mesh->vertex_count : 0;
}

int fre_mesh_index_count(const fre_mesh_t *mesh)
{
    return mesh ? mesh->index_count : 0;
}

fre_mesh_t *fre_mesh_create_cube(float size)
{
    float h = size * 0.5f;
    static const float normals[6][3] = {
        { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 },
        { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }
    };
    static const float pos[6][4][3] = {
        { { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 } },
        { { 1, -1, -1 }, { -1, -1, -1 }, { -1, 1, -1 }, { 1, 1, -1 } },
        { { 1, -1, 1 }, { 1, -1, -1 }, { 1, 1, -1 }, { 1, 1, 1 } },
        { { -1, -1, -1 }, { -1, -1, 1 }, { -1, 1, 1 }, { -1, 1, -1 } },
        { { -1, 1, 1 }, { 1, 1, 1 }, { 1, 1, -1 }, { -1, 1, -1 } },
        { { -1, -1, -1 }, { 1, -1, -1 }, { 1, -1, 1 }, { -1, -1, 1 } }
    };
    static const float uv[4][2] = {
        { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 }
    };
    fre_vertex_t v[24];
    uint32_t idx[36];
    for (int f = 0; f < 6; f++) {
        for (int i = 0; i < 4; i++) {
            int n = f * 4 + i;
            v[n].pos = fre_v3(pos[f][i][0] * h, pos[f][i][1] * h,
                              pos[f][i][2] * h);
            v[n].normal = fre_v3(normals[f][0], normals[f][1], normals[f][2]);
            v[n].uv = fre_v2(uv[i][0], uv[i][1]);
            v[n].color = fre_color_rgba(1, 1, 1, 1);
        }
        int base = f * 6;
        int vb = f * 4;
        idx[base + 0] = (uint32_t)(vb + 0);
        idx[base + 1] = (uint32_t)(vb + 1);
        idx[base + 2] = (uint32_t)(vb + 2);
        idx[base + 3] = (uint32_t)(vb + 0);
        idx[base + 4] = (uint32_t)(vb + 2);
        idx[base + 5] = (uint32_t)(vb + 3);
    }
    return fre_mesh_create(v, 24, idx, 36);
}

/* ---- defaults -------------------------------------------------------- */
fre_sampler_t fre_sampler_default(void)
{
    fre_sampler_t s = { FRE_FILTER_LINEAR, FRE_FILTER_LINEAR,
                        FRE_WRAP_CLAMP, FRE_WRAP_CLAMP };
    return s;
}

fre_material_t fre_material_default(void)
{
    fre_material_t m;
    memset(&m, 0, sizeof(m));
    m.base_color = fre_color_rgba(1, 1, 1, 1);
    m.sampler = fre_sampler_default();
    m.shading = FRE_SHADING_UNLIT;
    m.opacity = 1.0f;
    m.shininess = 32.0f;
    return m;
}

fre_raster_state_t fre_raster_state_default(void)
{
    fre_raster_state_t r;
    memset(&r, 0, sizeof(r));
    r.depth_test = 1;
    r.depth_write = 1;
    r.cull = FRE_CULL_BACK;
    r.blend = FRE_BLEND_NONE;
    return r;
}

fre_draw_state_t fre_draw_state_default(void)
{
    fre_draw_state_t s;
    memset(&s, 0, sizeof(s));
    s.model = fre_mat4_identity();
    s.view_proj = fre_mat4_identity();
    s.camera_pos = fre_v3(0, 0, 0);
    s.material = fre_material_default();
    s.lights.ambient = fre_v3(0.0f, 0.0f, 0.0f);
    s.lights.count = 0;
    s.raster = fre_raster_state_default();
    return s;
}

/* ---- command buffer -------------------------------------------------- */
typedef enum fre_cmd_type {
    FRE_CMD_CLEAR = 0,
    FRE_CMD_MESH,
    FRE_CMD_RECT,
    FRE_CMD_SPRITE,
    FRE_CMD_LINE,
    FRE_CMD_CIRCLE
} fre_cmd_type_t;

typedef struct fre_cmd {
    fre_cmd_type_t type;
    fre_color_t color;
    float depth;
    unsigned clear_flags;
    fre_rect_t rect;
    fre_rect_t src;
    fre_color_t tint;
    fre_texture_t *texture;
    fre_sampler_t sampler;
    fre_blend_t blend;
    fre_mat4_t transform;
    int has_transform;
    fre_mesh_t *mesh;
    fre_draw_state_t state;
    float x0, y0, x1, y1, width, radius, cx, cy;
} fre_cmd_t;

struct fre_cmd_buffer {
    fre_cmd_t *items;
    int count;
    int capacity;
};

fre_cmd_buffer_t *fre_cmd_buffer_create(void)
{
    fre_cmd_buffer_t *c = (fre_cmd_buffer_t *)malloc(sizeof(*c));
    if (!c) {
        return NULL;
    }
    memset(c, 0, sizeof(*c));
    return c;
}

void fre_cmd_buffer_destroy(fre_cmd_buffer_t *cmd)
{
    if (!cmd) {
        return;
    }
    free(cmd->items);
    free(cmd);
}

void fre_cmd_buffer_reset(fre_cmd_buffer_t *cmd)
{
    if (cmd) {
        cmd->count = 0;
    }
}

int fre_cmd_buffer_count(const fre_cmd_buffer_t *cmd)
{
    return cmd ? cmd->count : 0;
}

static fre_cmd_t *cmd_push(fre_cmd_buffer_t *cmd, fre_cmd_type_t type)
{
    if (!cmd) {
        return NULL;
    }
    if (cmd->count == cmd->capacity) {
        int next = cmd->capacity ? cmd->capacity * 2 : 16;
        fre_cmd_t *items = (fre_cmd_t *)realloc(cmd->items,
                                                sizeof(fre_cmd_t) *
                                                    (size_t)next);
        if (!items) {
            return NULL;
        }
        cmd->items = items;
        cmd->capacity = next;
    }
    fre_cmd_t *c = &cmd->items[cmd->count++];
    memset(c, 0, sizeof(*c));
    c->type = type;
    c->sampler = fre_sampler_default();
    c->transform = fre_mat4_identity();
    return c;
}

void fre_cmd_clear(fre_cmd_buffer_t *cmd, fre_color_t color, float depth,
                   unsigned flags)
{
    fre_cmd_t *c = cmd_push(cmd, FRE_CMD_CLEAR);
    if (!c) {
        return;
    }
    c->color = color;
    c->depth = depth;
    c->clear_flags = flags;
}

void fre_cmd_draw_mesh(fre_cmd_buffer_t *cmd, const fre_mesh_t *mesh,
                       const fre_draw_state_t *state)
{
    if (!cmd || !mesh || !state) {
        return;
    }
    fre_cmd_t *c = cmd_push(cmd, FRE_CMD_MESH);
    if (!c) {
        return;
    }
    c->mesh = (fre_mesh_t *)mesh;
    c->state = *state;
}

void fre_cmd_draw_rect(fre_cmd_buffer_t *cmd, fre_rect_t rect,
                       fre_color_t color, fre_blend_t blend,
                       const fre_mat4_t *transform)
{
    fre_cmd_t *c = cmd_push(cmd, FRE_CMD_RECT);
    if (!c) {
        return;
    }
    c->rect = rect;
    c->color = color;
    c->blend = blend;
    if (transform) {
        c->transform = *transform;
        c->has_transform = 1;
    }
}

void fre_cmd_draw_sprite(fre_cmd_buffer_t *cmd, const fre_texture_t *texture,
                         fre_rect_t dst, fre_rect_t src, fre_color_t tint,
                         const fre_sampler_t *sampler, fre_blend_t blend,
                         const fre_mat4_t *transform)
{
    fre_cmd_t *c = cmd_push(cmd, FRE_CMD_SPRITE);
    if (!c) {
        return;
    }
    c->texture = (fre_texture_t *)texture;
    c->rect = dst;
    c->src = src;
    c->tint = tint;
    c->sampler = sampler ? *sampler : fre_sampler_default();
    c->blend = blend;
    if (transform) {
        c->transform = *transform;
        c->has_transform = 1;
    }
}

void fre_cmd_draw_line(fre_cmd_buffer_t *cmd, float x0, float y0, float x1,
                       float y1, float width, fre_color_t color,
                       fre_blend_t blend, const fre_mat4_t *transform)
{
    fre_cmd_t *c = cmd_push(cmd, FRE_CMD_LINE);
    if (!c) {
        return;
    }
    c->x0 = x0;
    c->y0 = y0;
    c->x1 = x1;
    c->y1 = y1;
    c->width = width;
    c->color = color;
    c->blend = blend;
    if (transform) {
        c->transform = *transform;
        c->has_transform = 1;
    }
}

void fre_cmd_draw_circle(fre_cmd_buffer_t *cmd, float cx, float cy,
                         float radius, fre_color_t color, fre_blend_t blend,
                         const fre_mat4_t *transform)
{
    fre_cmd_t *c = cmd_push(cmd, FRE_CMD_CIRCLE);
    if (!c) {
        return;
    }
    c->cx = cx;
    c->cy = cy;
    c->radius = radius;
    c->color = color;
    c->blend = blend;
    if (transform) {
        c->transform = *transform;
        c->has_transform = 1;
    }
}

/* ---- render plan and pipeline --------------------------------------- */
typedef struct fre_style {
    int depth_test;
    int depth_write;
    float depth_bias;
    const fre_texture_t *texture;
    fre_sampler_t sampler;
    fre_shading_t shading;
    fre_color_t base_color;
    fre_vec3_t emissive;
    float specular;
    float shininess;
    float opacity;
    int use_vertex_color;
    fre_light_set_t lights;
    fre_vec3_t camera_pos;
    fre_blend_t blend;
    fre_cull_t cull;
    int scissor_enable;
    int sx0, sy0, sx1, sy1;
} fre_style_t;

typedef struct fre_rvertex {
    float x, y, z;
    float inv_w;
    fre_vec3_t world;
    fre_vec3_t normal;
    fre_vec2_t uv;
    fre_color_t color;
} fre_rvertex_t;

typedef struct fre_tri {
    fre_rvertex_t v[3];
    float minx, miny, maxx, maxy;
} fre_tri_t;

typedef enum fre_plan_type {
    FRE_PLAN_CLEAR = 0,
    FRE_PLAN_DRAW = 1
} fre_plan_type_t;

typedef struct fre_plan_item {
    fre_plan_type_t type;
    fre_color_t clear_color;
    float clear_depth;
    unsigned clear_flags;
    fre_style_t style;
    fre_tri_t *tris;
    int tri_count;
    int tri_cap;
} fre_plan_item_t;

struct fre_plan {
    int width;
    int height;
    fre_plan_item_t *items;
    int count;
    int cap;
};

static void style_from_state(const fre_draw_state_t *state, fre_style_t *st)
{
    memset(st, 0, sizeof(*st));
    st->depth_test = state->raster.depth_test;
    st->depth_write = state->raster.depth_write;
    st->depth_bias = state->raster.depth_bias;
    st->texture = state->material.texture;
    st->sampler = state->material.sampler;
    st->shading = state->material.shading;
    st->base_color = state->material.base_color;
    st->emissive = state->material.emissive;
    st->specular = state->material.specular;
    st->shininess = state->material.shininess;
    st->opacity = state->material.opacity;
    st->use_vertex_color = state->material.use_vertex_color;
    st->lights = state->lights;
    st->camera_pos = state->camera_pos;
    st->blend = state->raster.blend;
    st->cull = state->raster.cull;
    st->scissor_enable = state->raster.scissor_enable;
    st->sx0 = state->raster.scissor.x;
    st->sy0 = state->raster.scissor.y;
    st->sx1 = state->raster.scissor.x + state->raster.scissor.w;
    st->sy1 = state->raster.scissor.y + state->raster.scissor.h;
}

static void style_2d(fre_blend_t blend, const fre_texture_t *texture,
                     fre_sampler_t sampler, fre_style_t *st)
{
    memset(st, 0, sizeof(*st));
    st->blend = blend;
    st->texture = texture;
    st->sampler = sampler;
    st->shading = FRE_SHADING_UNLIT;
    st->base_color = fre_color_rgba(1, 1, 1, 1);
    st->opacity = 1.0f;
    st->use_vertex_color = 1;
}

static fre_plan_item_t *plan_add_item(fre_plan_t *plan, fre_plan_type_t type)
{
    if (plan->count == plan->cap) {
        int next = plan->cap ? plan->cap * 2 : 16;
        fre_plan_item_t *items = (fre_plan_item_t *)realloc(
            plan->items, sizeof(fre_plan_item_t) * (size_t)next);
        if (!items) {
            return NULL;
        }
        plan->items = items;
        plan->cap = next;
    }
    fre_plan_item_t *it = &plan->items[plan->count++];
    memset(it, 0, sizeof(*it));
    it->type = type;
    return it;
}

static void plan_add_tri(fre_plan_t *plan, fre_plan_item_t *item,
                         const fre_rvertex_t *a, const fre_rvertex_t *b,
                         const fre_rvertex_t *c, fre_cull_t cull)
{
    if (!plan || !item) {
        return;
    }
    float area = (b->x - a->x) * (c->y - a->y) -
                 (b->y - a->y) * (c->x - a->x);
    if (fre_fabsf(area) < 1e-7f) {
        return;
    }
    /* Screen space has y down; CCW front faces have negative area. */
    if (cull == FRE_CULL_BACK && area > 0.0f) {
        return;
    }
    if (cull == FRE_CULL_FRONT && area < 0.0f) {
        return;
    }
    float minx = fre_minf(a->x, fre_minf(b->x, c->x));
    float maxx = fre_maxf(a->x, fre_maxf(b->x, c->x));
    float miny = fre_minf(a->y, fre_minf(b->y, c->y));
    float maxy = fre_maxf(a->y, fre_maxf(b->y, c->y));
    if (maxx < 0.0f || maxy < 0.0f || minx > (float)plan->width ||
        miny > (float)plan->height) {
        return;
    }
    if (maxx != maxx || maxy != maxy || minx != minx || miny != miny) {
        return;
    }
    if (item->tri_count == item->tri_cap) {
        /* Small initial capacity keeps 2D sprite/text items tiny; large
         * geometry arrays grow geometrically after the first few triangles. */
        int next = item->tri_cap ? item->tri_cap * 2 : 4;
        fre_tri_t *tris = (fre_tri_t *)realloc(
            item->tris, sizeof(fre_tri_t) * (size_t)next);
        if (!tris) {
            return;
        }
        item->tris = tris;
        item->tri_cap = next;
    }
    fre_tri_t *t = &item->tris[item->tri_count++];
    t->v[0] = *a;
    t->v[1] = *b;
    t->v[2] = *c;
    t->minx = minx;
    t->miny = miny;
    t->maxx = maxx;
    t->maxy = maxy;
}

static void plan_destroy(fre_plan_t *plan)
{
    if (!plan) {
        return;
    }
    for (int i = 0; i < plan->count; i++) {
        free(plan->items[i].tris);
    }
    free(plan->items);
    free(plan);
}

static void transform_2d(const fre_mat4_t *m, int has_transform, float x,
                         float y, float *ox, float *oy)
{
    if (!has_transform || !m) {
        *ox = x;
        *oy = y;
        return;
    }
    fre_vec4_t v = fre_mat4_mul_vec4(*m, (fre_vec4_t){ x, y, 0.0f, 1.0f });
    float w = (v.w != 0.0f) ? v.w : 1.0f;
    *ox = v.x / w;
    *oy = v.y / w;
}

static fre_rvertex_t rvertex_2d(float x, float y, fre_vec2_t uv,
                                fre_color_t color)
{
    fre_rvertex_t v;
    memset(&v, 0, sizeof(v));
    v.x = x;
    v.y = y;
    v.inv_w = 1.0f;
    v.uv = uv;
    v.color = color;
    return v;
}

/* clip-space vertex with attributes */
typedef struct fre_cvertex {
    fre_vec4_t clip;
    fre_vec3_t world;
    fre_vec3_t normal;
    fre_vec2_t uv;
    fre_color_t color;
} fre_cvertex_t;

static fre_cvertex_t cvertex_lerp(const fre_cvertex_t *a,
                                  const fre_cvertex_t *b, float t)
{
    fre_cvertex_t o;
    o.clip.x = a->clip.x + (b->clip.x - a->clip.x) * t;
    o.clip.y = a->clip.y + (b->clip.y - a->clip.y) * t;
    o.clip.z = a->clip.z + (b->clip.z - a->clip.z) * t;
    o.clip.w = a->clip.w + (b->clip.w - a->clip.w) * t;
    o.world.x = a->world.x + (b->world.x - a->world.x) * t;
    o.world.y = a->world.y + (b->world.y - a->world.y) * t;
    o.world.z = a->world.z + (b->world.z - a->world.z) * t;
    o.normal.x = a->normal.x + (b->normal.x - a->normal.x) * t;
    o.normal.y = a->normal.y + (b->normal.y - a->normal.y) * t;
    o.normal.z = a->normal.z + (b->normal.z - a->normal.z) * t;
    o.uv.x = a->uv.x + (b->uv.x - a->uv.x) * t;
    o.uv.y = a->uv.y + (b->uv.y - a->uv.y) * t;
    o.color.r = a->color.r + (b->color.r - a->color.r) * t;
    o.color.g = a->color.g + (b->color.g - a->color.g) * t;
    o.color.b = a->color.b + (b->color.b - a->color.b) * t;
    o.color.a = a->color.a + (b->color.a - a->color.a) * t;
    return o;
}

static float fre_plane_dist(fre_vec4_t c, float a, float b, float d, float e)
{
    return a * c.x + b * c.y + d * c.z + e * c.w;
}

static int fre_clip_plane(const fre_cvertex_t *in, int n,
                          fre_cvertex_t *out, float a, float b, float d,
                          float e)
{
    int m = 0;
    if (n <= 0) {
        return 0;
    }
    fre_cvertex_t prev = in[n - 1];
    float pd = fre_plane_dist(prev.clip, a, b, d, e);
    int pin = pd >= 0.0f;
    for (int i = 0; i < n; i++) {
        fre_cvertex_t cur = in[i];
        float cd = fre_plane_dist(cur.clip, a, b, d, e);
        int cin = cd >= 0.0f;
        if (cin != pin) {
            float den = pd - cd;
            float t = fre_fabsf(den) > 1e-12f ? pd / den : 0.0f;
            t = fre_clampf(t, 0.0f, 1.0f);
            if (m < 16) {
                out[m++] = cvertex_lerp(&prev, &cur, t);
            }
        }
        if (cin && m < 16) {
            out[m++] = cur;
        }
        prev = cur;
        pd = cd;
        pin = cin;
    }
    return m;
}

static int clip_triangle(const fre_cvertex_t in[3], fre_cvertex_t out[16])
{
    static const float planes[6][5] = {
        { 1, 0, 0, 1, 0 },   /* x + w >= 0 */
        { -1, 0, 0, 1, 0 },  /* w - x >= 0 */
        { 0, 1, 0, 1, 0 },   /* y + w >= 0 */
        { 0, -1, 0, 1, 0 },  /* w - y >= 0 */
        { 0, 0, 1, 1, 0 },   /* z + w >= 0 */
        { 0, 0, -1, 1, 0 }   /* w - z >= 0 */
    };
    fre_cvertex_t a[16], b[16];
    int n = 3;
    for (int i = 0; i < 3; i++) {
        a[i] = in[i];
    }
    for (int p = 0; p < 6; p++) {
        n = fre_clip_plane(a, n, b, planes[p][0], planes[p][1],
                           planes[p][2], planes[p][3]);
        if (n < 3) {
            return 0;
        }
        for (int i = 0; i < n; i++) {
            a[i] = b[i];
        }
    }
    for (int i = 0; i < n; i++) {
        out[i] = a[i];
    }
    return n;
}

static fre_rvertex_t cvertex_to_screen(const fre_cvertex_t *c, int width,
                                       int height, int *ok)
{
    fre_rvertex_t v;
    memset(&v, 0, sizeof(v));
    *ok = 1;
    if (c->clip.w <= 1e-6f) {
        *ok = 0;
        return v;
    }
    float iw = 1.0f / c->clip.w;
    float nx = c->clip.x * iw;
    float ny = c->clip.y * iw;
    float nz = c->clip.z * iw;
    v.x = (nx * 0.5f + 0.5f) * (float)width;
    v.y = (1.0f - (ny * 0.5f + 0.5f)) * (float)height;
    v.z = nz * 0.5f + 0.5f;
    v.inv_w = iw;
    v.world = c->world;
    v.normal = c->normal;
    v.uv = c->uv;
    v.color = c->color;
    return v;
}

static int fre_wrap_index(int i, int n, fre_wrap_t mode)
{
    if (n <= 1) {
        return 0;
    }
    if (mode == FRE_WRAP_REPEAT) {
        int r = i % n;
        return r < 0 ? r + n : r;
    }
    if (mode == FRE_WRAP_MIRROR) {
        int p = n * 2;
        int r = i % p;
        if (r < 0) {
            r += p;
        }
        return r < n ? r : p - 1 - r;
    }
    return i < 0 ? 0 : (i >= n ? n - 1 : i);
}

static float fre_wrap_coord(float u, fre_wrap_t mode)
{
    if (mode == FRE_WRAP_REPEAT) {
        return u - (float)fre_floor_i(u);
    }
    if (mode == FRE_WRAP_MIRROR) {
        float m = u - 2.0f * (float)fre_floor_i(u * 0.5f);
        if (m > 1.0f) {
            m = 2.0f - m;
        }
        return fre_clampf(m, 0.0f, 1.0f);
    }
    return fre_clampf(u, 0.0f, 1.0f);
}

static fre_color_t fre_sample_texture(const fre_texture_t *tex, fre_vec2_t uv,
                                      fre_sampler_t s)
{
    if (!tex || !tex->rgba || tex->width <= 0 || tex->height <= 0) {
        return fre_color_rgba(1, 1, 1, 1);
    }
    int w = tex->width;
    int h = tex->height;
    float u = fre_wrap_coord(uv.x, s.wrap_u);
    float v = fre_wrap_coord(uv.y, s.wrap_v);
    if (s.mag_filter == FRE_FILTER_NEAREST &&
        s.min_filter == FRE_FILTER_NEAREST) {
        int x = fre_wrap_index(fre_floor_i(u * (float)w), w, s.wrap_u);
        int y = fre_wrap_index(fre_floor_i(v * (float)h), h, s.wrap_v);
        const uint8_t *p = &tex->rgba[(y * w + x) * 4];
        return fre_color_rgba(p[0] / 255.0f, p[1] / 255.0f,
                              p[2] / 255.0f, p[3] / 255.0f);
    }
    float fx = u * (float)w - 0.5f;
    float fy = v * (float)h - 0.5f;
    int ix = fre_floor_i(fx);
    int iy = fre_floor_i(fy);
    float tx = fx - (float)ix;
    float ty = fy - (float)iy;
    int x0 = fre_wrap_index(ix, w, s.wrap_u);
    int x1 = fre_wrap_index(ix + 1, w, s.wrap_u);
    int y0 = fre_wrap_index(iy, h, s.wrap_v);
    int y1 = fre_wrap_index(iy + 1, h, s.wrap_v);
    const uint8_t *p00 = &tex->rgba[(y0 * w + x0) * 4];
    const uint8_t *p10 = &tex->rgba[(y0 * w + x1) * 4];
    const uint8_t *p01 = &tex->rgba[(y1 * w + x0) * 4];
    const uint8_t *p11 = &tex->rgba[(y1 * w + x1) * 4];
    float w00 = (1.0f - tx) * (1.0f - ty);
    float w10 = tx * (1.0f - ty);
    float w01 = (1.0f - tx) * ty;
    float w11 = tx * ty;
    float out[4];
    for (int c = 0; c < 4; c++) {
        out[c] = (p00[c] * w00 + p10[c] * w10 + p01[c] * w01 +
                  p11[c] * w11) / 255.0f;
    }
    return fre_color_rgba(out[0], out[1], out[2], out[3]);
}

static uint8_t fre_to_u8(float v)
{
    v = fre_clampf(v, 0.0f, 1.0f);
    return (uint8_t)(v * 255.0f + 0.5f);
}

static float fre_edge_val(const fre_rvertex_t *a, const fre_rvertex_t *b,
                          float px, float py)
{
    return (b->x - a->x) * (py - a->y) - (b->y - a->y) * (px - a->x);
}

static int fre_edge_top_left(const fre_rvertex_t *a, const fre_rvertex_t *b)
{
    float dx = b->x - a->x;
    float dy = b->y - a->y;
    return dy > 0.0f || (dy == 0.0f && dx < 0.0f);
}

static fre_color_t shade_fragment(const fre_style_t *st, fre_vec3_t normal,
                                  fre_vec3_t world, fre_vec2_t uv,
                                  fre_color_t vcolor)
{
    fre_color_t col = st->base_color;
    if (st->use_vertex_color) {
        col.r *= vcolor.r;
        col.g *= vcolor.g;
        col.b *= vcolor.b;
        col.a *= vcolor.a;
    }
    if (st->texture) {
        fre_color_t tex = fre_sample_texture(st->texture, uv, st->sampler);
        col.r *= tex.r;
        col.g *= tex.g;
        col.b *= tex.b;
        col.a *= tex.a;
    }
    col.a *= st->opacity;
    if (st->shading != FRE_SHADING_UNLIT) {
        fre_vec3_t n = fre_v3_normalize(normal);
        fre_vec3_t view = fre_v3_normalize(fre_v3_sub(st->camera_pos, world));
        fre_vec3_t lit = st->lights.ambient;
        for (int i = 0; i < st->lights.count && i < FRE_MAX_LIGHTS; i++) {
            const fre_light_t *l = &st->lights.lights[i];
            fre_vec3_t dir;
            float atten = 1.0f;
            if (l->type == FRE_LIGHT_DIRECTIONAL) {
                dir = fre_v3_normalize(fre_v3_scale(l->direction, -1.0f));
            } else {
                fre_vec3_t to = fre_v3_sub(l->position, world);
                float d = fre_v3_length(to);
                if (l->range > 0.0f && d >= l->range) {
                    continue;
                }
                if (d > 1e-8f) {
                    dir = fre_v3_scale(to, 1.0f / d);
                } else {
                    dir = fre_v3(0, 0, 1);
                }
                if (l->range > 0.0f) {
                    float q = 1.0f - d / l->range;
                    atten = q * q;
                } else {
                    atten = 1.0f / (1.0f + 0.05f * d * d);
                }
            }
            float ndl = fre_v3_dot(n, dir);
            if (ndl < 0.0f) {
                ndl = 0.0f;
            }
            float k = ndl * l->intensity * atten;
            lit.x += l->color.x * k;
            lit.y += l->color.y * k;
            lit.z += l->color.z * k;
            if (st->shading == FRE_SHADING_PHONG && st->specular > 0.0f &&
                ndl > 0.0f) {
                fre_vec3_t half = fre_v3_normalize(fre_v3_add(dir, view));
                float nh = fre_v3_dot(n, half);
                if (nh < 0.0f) {
                    nh = 0.0f;
                }
                int shin = (int)(st->shininess + 0.5f);
                float spec = fre_pow_int(nh, shin) * st->specular *
                             l->intensity * atten;
                lit.x += l->color.x * spec;
                lit.y += l->color.y * spec;
                lit.z += l->color.z * spec;
            }
        }
        col.r = col.r * lit.x + st->emissive.x;
        col.g = col.g * lit.y + st->emissive.y;
        col.b = col.b * lit.z + st->emissive.z;
    }
    return col;
}

static void raster_tri(fre_target_t *target, const fre_style_t *st,
                       const fre_tri_t *tri, int clipx0, int clipy0,
                       int clipx1, int clipy1)
{
    const fre_rvertex_t *a = &tri->v[0];
    const fre_rvertex_t *b = &tri->v[1];
    const fre_rvertex_t *c = &tri->v[2];
    float area = (b->x - a->x) * (c->y - a->y) -
                 (b->y - a->y) * (c->x - a->x);
    if (fre_fabsf(area) < 1e-8f) {
        return;
    }
    if (area < 0.0f) {
        const fre_rvertex_t *tmp = b;
        b = c;
        c = tmp;
        area = -area;
    }
    int x0 = fre_floor_i(tri->minx);
    int y0 = fre_floor_i(tri->miny);
    int x1 = fre_ceil_i(tri->maxx);
    int y1 = fre_ceil_i(tri->maxy);
    if (x0 < clipx0) {
        x0 = clipx0;
    }
    if (y0 < clipy0) {
        y0 = clipy0;
    }
    if (x1 > clipx1) {
        x1 = clipx1;
    }
    if (y1 > clipy1) {
        y1 = clipy1;
    }
    int tl0 = fre_edge_top_left(b, c);
    int tl1 = fre_edge_top_left(c, a);
    int tl2 = fre_edge_top_left(a, b);
    int w = target->width;
    uint8_t *pixels = target->color.rgba;
    float *depth = target->depth;
    for (int y = y0; y < y1; y++) {
        float py = (float)y + 0.5f;
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f;
            float w0 = fre_edge_val(b, c, px, py);
            float w1 = fre_edge_val(c, a, px, py);
            float w2 = fre_edge_val(a, b, px, py);
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) {
                continue;
            }
            if ((w0 == 0.0f && !tl0) || (w1 == 0.0f && !tl1) ||
                (w2 == 0.0f && !tl2)) {
                continue;
            }
            float bb0 = w0 / area;
            float bb1 = w1 / area;
            float bb2 = w2 / area;
            float z = bb0 * a->z + bb1 * b->z + bb2 * c->z + st->depth_bias;
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            if (st->depth_test) {
                if (!(z < depth[idx])) {
                    continue;
                }
            }
            float iw0 = a->inv_w;
            float iw1 = b->inv_w;
            float iw2 = c->inv_w;
            float iwsum = bb0 * iw0 + bb1 * iw1 + bb2 * iw2;
            float inv_iw = iwsum != 0.0f ? 1.0f / iwsum : 1.0f;
            float p0 = bb0 * iw0 * inv_iw;
            float p1 = bb1 * iw1 * inv_iw;
            float p2 = bb2 * iw2 * inv_iw;
            fre_vec2_t uv;
            uv.x = p0 * a->uv.x + p1 * b->uv.x + p2 * c->uv.x;
            uv.y = p0 * a->uv.y + p1 * b->uv.y + p2 * c->uv.y;
            fre_color_t vc;
            vc.r = p0 * a->color.r + p1 * b->color.r + p2 * c->color.r;
            vc.g = p0 * a->color.g + p1 * b->color.g + p2 * c->color.g;
            vc.b = p0 * a->color.b + p1 * b->color.b + p2 * c->color.b;
            vc.a = p0 * a->color.a + p1 * b->color.a + p2 * c->color.a;
            fre_vec3_t normal;
            normal.x = p0 * a->normal.x + p1 * b->normal.x + p2 * c->normal.x;
            normal.y = p0 * a->normal.y + p1 * b->normal.y + p2 * c->normal.y;
            normal.z = p0 * a->normal.z + p1 * b->normal.z + p2 * c->normal.z;
            fre_vec3_t world;
            world.x = p0 * a->world.x + p1 * b->world.x + p2 * c->world.x;
            world.y = p0 * a->world.y + p1 * b->world.y + p2 * c->world.y;
            world.z = p0 * a->world.z + p1 * b->world.z + p2 * c->world.z;
            if (st->depth_test && st->depth_write) {
                depth[idx] = z;
            } else if (!st->depth_test && st->depth_write) {
                depth[idx] = z;
            }
            if (!st->depth_test && !st->depth_write) {
                /* still compute shading below */
            }
            fre_color_t src = shade_fragment(st, normal, world, uv, vc);
            uint8_t *dst = &pixels[idx * 4u];
            float dr = dst[0] / 255.0f;
            float dg = dst[1] / 255.0f;
            float db = dst[2] / 255.0f;
            float da = dst[3] / 255.0f;
            float sa = fre_clampf(src.a, 0.0f, 1.0f);
            float or_ = src.r, og = src.g, ob = src.b, oa = sa;
            if (st->blend == FRE_BLEND_NONE) {
                or_ = src.r;
                og = src.g;
                ob = src.b;
                oa = sa;
            } else if (st->blend == FRE_BLEND_ALPHA) {
                or_ = src.r * sa + dr * (1.0f - sa);
                og = src.g * sa + dg * (1.0f - sa);
                ob = src.b * sa + db * (1.0f - sa);
                oa = sa + da * (1.0f - sa);
            } else if (st->blend == FRE_BLEND_ADDITIVE) {
                or_ = dr + src.r * sa;
                og = dg + src.g * sa;
                ob = db + src.b * sa;
                oa = fre_clampf(da + sa, 0.0f, 1.0f);
            } else {
                or_ = src.r + dr * (1.0f - sa);
                og = src.g + dg * (1.0f - sa);
                ob = src.b + db * (1.0f - sa);
                oa = sa + da * (1.0f - sa);
            }
            dst[0] = fre_to_u8(or_);
            dst[1] = fre_to_u8(og);
            dst[2] = fre_to_u8(ob);
            dst[3] = fre_to_u8(oa);
        }
    }
}

static void execute_tile_plan(const fre_plan_t *plan,
                              const fre_tile_job_t *job)
{
    fre_target_t *target = job->target;
    int tx0 = job->x0 < 0 ? 0 : job->x0;
    int ty0 = job->y0 < 0 ? 0 : job->y0;
    int tx1 = job->x1 > plan->width ? plan->width : job->x1;
    int ty1 = job->y1 > plan->height ? plan->height : job->y1;
    if (tx0 >= tx1 || ty0 >= ty1) {
        return;
    }
    for (int i = 0; i < plan->count; i++) {
        const fre_plan_item_t *it = &plan->items[i];
        if (it->type == FRE_PLAN_CLEAR) {
            if (it->clear_flags & FRE_CLEAR_COLOR) {
                uint8_t r = fre_to_u8(it->clear_color.r);
                uint8_t g = fre_to_u8(it->clear_color.g);
                uint8_t b = fre_to_u8(it->clear_color.b);
                uint8_t a = fre_to_u8(it->clear_color.a);
                for (int y = ty0; y < ty1; y++) {
                    uint8_t *row = &target->color.rgba[((size_t)y *
                                                        (size_t)plan->width +
                                                        (size_t)tx0) *
                                                       4u];
                    for (int x = tx0; x < tx1; x++) {
                        row[0] = r;
                        row[1] = g;
                        row[2] = b;
                        row[3] = a;
                        row += 4;
                    }
                }
            }
            if (it->clear_flags & FRE_CLEAR_DEPTH) {
                for (int y = ty0; y < ty1; y++) {
                    size_t at = (size_t)y * (size_t)plan->width + (size_t)tx0;
                    for (int x = tx0; x < tx1; x++, at++) {
                        target->depth[at] = it->clear_depth;
                    }
                }
            }
            continue;
        }
        const fre_style_t *st = &it->style;
        int cx0 = tx0;
        int cy0 = ty0;
        int cx1 = tx1;
        int cy1 = ty1;
        if (st->scissor_enable) {
            int sx0 = st->sx0 < 0 ? 0 : st->sx0;
            int sy0 = st->sy0 < 0 ? 0 : st->sy0;
            int sx1 = st->sx1 > plan->width ? plan->width : st->sx1;
            int sy1 = st->sy1 > plan->height ? plan->height : st->sy1;
            if (sx0 > cx0) cx0 = sx0;
            if (sy0 > cy0) cy0 = sy0;
            if (sx1 < cx1) cx1 = sx1;
            if (sy1 < cy1) cy1 = sy1;
        }
        if (cx0 >= cx1 || cy0 >= cy1) {
            continue;
        }
        for (int t = 0; t < it->tri_count; t++) {
            const fre_tri_t *tri = &it->tris[t];
            if (tri->maxx < (float)cx0 || tri->minx > (float)cx1 ||
                tri->maxy < (float)cy0 || tri->miny > (float)cy1) {
                continue;
            }
            raster_tri(target, st, tri, cx0, cy0, cx1, cy1);
        }
    }
}

void fre_execute_tile(const fre_tile_job_t *job, void *user_ctx)
{
    (void)user_ctx;
    if (!job || !job->plan || !job->target) {
        return;
    }
    execute_tile_plan((const fre_plan_t *)job->plan, job);
}

static void build_2d_rect(fre_plan_t *plan, const fre_cmd_t *cmd)
{
    fre_style_t st;
    style_2d(cmd->blend, NULL, fre_sampler_default(), &st);
    fre_plan_item_t *item = plan_add_item(plan, FRE_PLAN_DRAW);
    if (!item) {
        return;
    }
    item->style = st;
    float x = cmd->rect.x, y = cmd->rect.y;
    float w = cmd->rect.w, h = cmd->rect.h;
    float xs[4] = { x, x + w, x + w, x };
    float ys[4] = { y, y, y + h, y + h };
    fre_rvertex_t v[4];
    for (int i = 0; i < 4; i++) {
        float ox, oy;
        transform_2d(&cmd->transform, cmd->has_transform, xs[i], ys[i],
                     &ox, &oy);
        v[i] = rvertex_2d(ox, oy, fre_v2(0, 0), cmd->color);
    }
    plan_add_tri(plan, item, &v[0], &v[1], &v[2], FRE_CULL_NONE);
    plan_add_tri(plan, item, &v[0], &v[2], &v[3], FRE_CULL_NONE);
}

static void build_2d_sprite(fre_plan_t *plan, const fre_cmd_t *cmd)
{
    fre_style_t st;
    style_2d(cmd->blend, cmd->texture, cmd->sampler, &st);
    fre_plan_item_t *item = plan_add_item(plan, FRE_PLAN_DRAW);
    if (!item) {
        return;
    }
    item->style = st;
    int tw = cmd->texture ? cmd->texture->width : 0;
    int th = cmd->texture ? cmd->texture->height : 0;
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    if (tw > 0 && th > 0) {
        float sx = cmd->src.w > 0.0f ? cmd->src.x : 0.0f;
        float sy = cmd->src.h > 0.0f ? cmd->src.y : 0.0f;
        float sw = cmd->src.w > 0.0f ? cmd->src.w : (float)tw;
        float sh = cmd->src.h > 0.0f ? cmd->src.h : (float)th;
        u0 = sx / (float)tw;
        v0 = sy / (float)th;
        u1 = (sx + sw) / (float)tw;
        v1 = (sy + sh) / (float)th;
    }
    float x = cmd->rect.x, y = cmd->rect.y;
    float w = cmd->rect.w, h = cmd->rect.h;
    float xs[4] = { x, x + w, x + w, x };
    float ys[4] = { y, y, y + h, y + h };
    fre_vec2_t uvs[4] = {
        { u0, v0 }, { u1, v0 }, { u1, v1 }, { u0, v1 }
    };
    fre_rvertex_t v[4];
    for (int i = 0; i < 4; i++) {
        float ox, oy;
        transform_2d(&cmd->transform, cmd->has_transform, xs[i], ys[i],
                     &ox, &oy);
        v[i] = rvertex_2d(ox, oy, uvs[i], cmd->tint);
    }
    plan_add_tri(plan, item, &v[0], &v[1], &v[2], FRE_CULL_NONE);
    plan_add_tri(plan, item, &v[0], &v[2], &v[3], FRE_CULL_NONE);
}

static void build_2d_line(fre_plan_t *plan, const fre_cmd_t *cmd)
{
    float x0, y0, x1, y1;
    transform_2d(&cmd->transform, cmd->has_transform, cmd->x0, cmd->y0,
                 &x0, &y0);
    transform_2d(&cmd->transform, cmd->has_transform, cmd->x1, cmd->y1,
                 &x1, &y1);
    float dx = x1 - x0, dy = y1 - y0;
    float len = fre_sqrtf(dx * dx + dy * dy);
    float half = (cmd->width > 0.0f ? cmd->width : 1.0f) * 0.5f;
    fre_style_t st;
    style_2d(cmd->blend, NULL, fre_sampler_default(), &st);
    fre_plan_item_t *item = plan_add_item(plan, FRE_PLAN_DRAW);
    if (!item) {
        return;
    }
    item->style = st;
    if (len < 1e-5f) {
        fre_rvertex_t a = rvertex_2d(x0 - half, y0 - half, fre_v2(0, 0),
                                     cmd->color);
        fre_rvertex_t b = rvertex_2d(x0 + half, y0 - half, fre_v2(0, 0),
                                     cmd->color);
        fre_rvertex_t c = rvertex_2d(x0 + half, y0 + half, fre_v2(0, 0),
                                     cmd->color);
        fre_rvertex_t d = rvertex_2d(x0 - half, y0 + half, fre_v2(0, 0),
                                     cmd->color);
        plan_add_tri(plan, item, &a, &b, &c, FRE_CULL_NONE);
        plan_add_tri(plan, item, &a, &c, &d, FRE_CULL_NONE);
        return;
    }
    float nx = -dy / len * half;
    float ny = dx / len * half;
    fre_rvertex_t v[4];
    v[0] = rvertex_2d(x0 + nx, y0 + ny, fre_v2(0, 0), cmd->color);
    v[1] = rvertex_2d(x0 - nx, y0 - ny, fre_v2(0, 0), cmd->color);
    v[2] = rvertex_2d(x1 - nx, y1 - ny, fre_v2(0, 0), cmd->color);
    v[3] = rvertex_2d(x1 + nx, y1 + ny, fre_v2(0, 0), cmd->color);
    plan_add_tri(plan, item, &v[0], &v[1], &v[2], FRE_CULL_NONE);
    plan_add_tri(plan, item, &v[0], &v[2], &v[3], FRE_CULL_NONE);
}

static void build_2d_circle(fre_plan_t *plan, const fre_cmd_t *cmd)
{
    if (cmd->radius <= 0.0f) {
        return;
    }
    fre_style_t st;
    style_2d(cmd->blend, NULL, fre_sampler_default(), &st);
    fre_plan_item_t *item = plan_add_item(plan, FRE_PLAN_DRAW);
    if (!item) {
        return;
    }
    item->style = st;
    float cx, cy;
    transform_2d(&cmd->transform, cmd->has_transform, cmd->cx, cmd->cy,
                 &cx, &cy);
    int segs = 16 + (int)(cmd->radius * 0.5f);
    if (segs < 16) {
        segs = 16;
    }
    if (segs > 64) {
        segs = 64;
    }
    fre_rvertex_t center = rvertex_2d(cx, cy, fre_v2(0, 0), cmd->color);
    fre_rvertex_t prev;
    for (int i = 0; i < segs; i++) {
        float a0 = 6.28318530718f * (float)i / (float)segs;
        float a1 = 6.28318530718f * (float)(i + 1) / (float)segs;
        float s0, c0, s1, c1;
        fre_sincosf(a0, &s0, &c0);
        fre_sincosf(a1, &s1, &c1);
        float p0x, p0y, p1x, p1y;
        transform_2d(&cmd->transform, cmd->has_transform,
                     cmd->cx + c0 * cmd->radius,
                     cmd->cy + s0 * cmd->radius, &p0x, &p0y);
        transform_2d(&cmd->transform, cmd->has_transform,
                     cmd->cx + c1 * cmd->radius,
                     cmd->cy + s1 * cmd->radius, &p1x, &p1y);
        prev = rvertex_2d(p0x, p0y, fre_v2(0, 0), cmd->color);
        fre_rvertex_t next = rvertex_2d(p1x, p1y, fre_v2(0, 0), cmd->color);
        (void)prev;
        plan_add_tri(plan, item, &center, &prev, &next, FRE_CULL_NONE);
    }
}

static void build_3d_mesh(fre_plan_t *plan, const fre_cmd_t *cmd)
{
    const fre_mesh_t *mesh = cmd->mesh;
    if (!mesh || mesh->vertex_count <= 0) {
        return;
    }
    fre_style_t st;
    style_from_state(&cmd->state, &st);
    fre_plan_item_t *item = plan_add_item(plan, FRE_PLAN_DRAW);
    if (!item) {
        return;
    }
    item->style = st;
    float nrm[9];
    fre_normal_matrix(cmd->state.model, nrm);
    int tri_count = (mesh->index_count > 0 ? mesh->index_count
                                           : mesh->vertex_count) / 3;
    for (int t = 0; t < tri_count; t++) {
        fre_cvertex_t cv[3];
        int valid = 1;
        for (int k = 0; k < 3; k++) {
            int vi;
            if (mesh->index_count > 0) {
                vi = (int)mesh->indices[t * 3 + k];
            } else {
                vi = t * 3 + k;
            }
            if (vi < 0 || vi >= mesh->vertex_count) {
                valid = 0;
                break;
            }
            const fre_vertex_t *v = &mesh->vertices[vi];
            fre_vec3_t world = fre_mat4_mul_point(cmd->state.model, v->pos);
            fre_vec4_t clip = fre_mat4_mul_vec4(
                cmd->state.view_proj,
                (fre_vec4_t){ world.x, world.y, world.z, 1.0f });
            cv[k].clip = clip;
            cv[k].world = world;
            cv[k].normal = fre_v3(nrm[0] * v->normal.x +
                                      nrm[3] * v->normal.y +
                                      nrm[6] * v->normal.z,
                                  nrm[1] * v->normal.x +
                                      nrm[4] * v->normal.y +
                                      nrm[7] * v->normal.z,
                                  nrm[2] * v->normal.x +
                                      nrm[5] * v->normal.y +
                                      nrm[8] * v->normal.z);
            cv[k].uv = v->uv;
            cv[k].color = v->color;
        }
        if (!valid) {
            continue;
        }
        fre_cvertex_t poly[16];
        int n = clip_triangle(cv, poly);
        if (n < 3) {
            continue;
        }
        fre_rvertex_t rv[16];
        int ok = 1;
        for (int i = 0; i < n; i++) {
            int o = 1;
            rv[i] = cvertex_to_screen(&poly[i], plan->width, plan->height,
                                      &o);
            if (!o) {
                ok = 0;
                break;
            }
        }
        if (!ok) {
            continue;
        }
        for (int i = 1; i + 1 < n; i++) {
            plan_add_tri(plan, item, &rv[0], &rv[i], &rv[i + 1], st.cull);
        }
    }
}

static fre_plan_t *build_plan(const fre_cmd_buffer_t *cmd,
                              fre_target_t *target)
{
    fre_plan_t *plan = (fre_plan_t *)malloc(sizeof(*plan));
    if (!plan) {
        return NULL;
    }
    memset(plan, 0, sizeof(*plan));
    plan->width = target->width;
    plan->height = target->height;
    for (int i = 0; i < cmd->count; i++) {
        const fre_cmd_t *c = &cmd->items[i];
        switch (c->type) {
        case FRE_CMD_CLEAR: {
            fre_plan_item_t *it = plan_add_item(plan, FRE_PLAN_CLEAR);
            if (it) {
                it->clear_color = c->color;
                it->clear_depth = c->depth;
                it->clear_flags = c->clear_flags;
            }
            break;
        }
        case FRE_CMD_MESH:
            build_3d_mesh(plan, c);
            break;
        case FRE_CMD_RECT:
            build_2d_rect(plan, c);
            break;
        case FRE_CMD_SPRITE:
            build_2d_sprite(plan, c);
            break;
        case FRE_CMD_LINE:
            build_2d_line(plan, c);
            break;
        case FRE_CMD_CIRCLE:
            build_2d_circle(plan, c);
            break;
        default:
            break;
        }
    }
    return plan;
}

int fre_render_parallel(const fre_cmd_buffer_t *cmd, fre_target_t *target,
                        int tile_size, fre_parallel_runner_t runner,
                        void *runner_ctx, void *user_ctx, int *jobs_out)
{
    if (!cmd || !target) {
        return -1;
    }
    if (tile_size <= 0) {
        tile_size = 32;
    }
    fre_plan_t *plan = build_plan(cmd, target);
    if (!plan) {
        return -1;
    }
    int tiles_x = (target->width + tile_size - 1) / tile_size;
    int tiles_y = (target->height + tile_size - 1) / tile_size;
    int count = tiles_x * tiles_y;
    if (count <= 0) {
        plan_destroy(plan);
        if (jobs_out) {
            *jobs_out = 0;
        }
        return 0;
    }
    fre_tile_job_t *jobs = (fre_tile_job_t *)malloc(sizeof(*jobs) *
                                                    (size_t)count);
    if (!jobs) {
        plan_destroy(plan);
        return -1;
    }
    int idx = 0;
    for (int ty = 0; ty < tiles_y; ty++) {
        for (int tx = 0; tx < tiles_x; tx++) {
            fre_tile_job_t *j = &jobs[idx++];
            j->cmd = cmd;
            j->target = target;
            j->plan = plan;
            j->x0 = tx * tile_size;
            j->y0 = ty * tile_size;
            j->x1 = j->x0 + tile_size;
            j->y1 = j->y0 + tile_size;
            if (j->x1 > target->width) {
                j->x1 = target->width;
            }
            if (j->y1 > target->height) {
                j->y1 = target->height;
            }
            j->tile_x = tx;
            j->tile_y = ty;
            j->tiles_x = tiles_x;
            j->tiles_y = tiles_y;
            j->tile_size = tile_size;
        }
    }
    int rc = 0;
    if (runner) {
        rc = runner(jobs, count, fre_execute_tile, user_ctx, runner_ctx);
    } else {
        for (int i = 0; i < count; i++) {
            fre_execute_tile(&jobs[i], user_ctx);
        }
    }
    free(jobs);
    plan_destroy(plan);
    if (jobs_out) {
        *jobs_out = count;
    }
    return rc == 0 ? 0 : -1;
}

int fre_render(const fre_cmd_buffer_t *cmd, fre_target_t *target,
               int tile_size)
{
    return fre_render_parallel(cmd, target, tile_size, NULL, NULL, NULL,
                               NULL);
}
