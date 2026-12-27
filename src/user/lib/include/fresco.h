/* Fresco — a tile-parallel 2D/3D software rendering engine.
 *
 * Fresco is deliberately not a global-state API like classic OpenGL:
 * a client records immutable draw packets into a command buffer, each packet
 * carrying its complete pipeline state and resource references, then renders
 * the buffer in independent framebuffer tiles.  Tile jobs share only read-only
 * command/resource data and disjoint output pixels, so any worker pool or
 * multi-core job system can execute tiles without locking a renderer context.
 */
#ifndef FRESCO_H
#define FRESCO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FRE_VERSION_MAJOR 0
#define FRE_VERSION_MINOR 1
#define FRE_VERSION_PATCH 0
#define FRE_MAX_LIGHTS 8

/* ---- math ------------------------------------------------------------ */
typedef struct { float x, y; } fre_vec2_t;
typedef struct { float x, y, z; } fre_vec3_t;
typedef struct { float x, y, z, w; } fre_vec4_t;
typedef struct { float r, g, b, a; } fre_color_t;
typedef struct { float m[16]; } fre_mat4_t; /* column-major */
typedef struct { float x, y, w, h; } fre_rect_t;
typedef struct { int x, y, w, h; } fre_irect_t;

fre_vec2_t fre_v2(float x, float y);
fre_vec3_t fre_v3(float x, float y, float z);
fre_vec3_t fre_v3_add(fre_vec3_t a, fre_vec3_t b);
fre_vec3_t fre_v3_sub(fre_vec3_t a, fre_vec3_t b);
fre_vec3_t fre_v3_scale(fre_vec3_t a, float s);
float fre_v3_dot(fre_vec3_t a, fre_vec3_t b);
fre_vec3_t fre_v3_cross(fre_vec3_t a, fre_vec3_t b);
fre_vec3_t fre_v3_normalize(fre_vec3_t a);
float fre_v3_length(fre_vec3_t a);
fre_color_t fre_color_rgba(float r, float g, float b, float a);
fre_color_t fre_color_rgb(float r, float g, float b);
fre_color_t fre_color_hex(uint32_t rgba);

fre_mat4_t fre_mat4_identity(void);
fre_mat4_t fre_mat4_mul(fre_mat4_t a, fre_mat4_t b);
fre_mat4_t fre_mat4_translate(fre_vec3_t t);
fre_mat4_t fre_mat4_scale(fre_vec3_t s);
fre_mat4_t fre_mat4_rotate_x(float radians);
fre_mat4_t fre_mat4_rotate_y(float radians);
fre_mat4_t fre_mat4_rotate_z(float radians);
fre_mat4_t fre_mat4_look_at(fre_vec3_t eye, fre_vec3_t target, fre_vec3_t up);
fre_mat4_t fre_mat4_perspective(float fovy_radians, float aspect,
                                float near_z, float far_z);
fre_mat4_t fre_mat4_ortho(float left, float right, float bottom, float top,
                          float near_z, float far_z);
fre_vec4_t fre_mat4_mul_vec4(fre_mat4_t m, fre_vec4_t v);
fre_vec3_t fre_mat4_mul_point(fre_mat4_t m, fre_vec3_t p);

/* ---- resources ------------------------------------------------------- */
typedef struct fre_texture fre_texture_t;
typedef struct fre_mesh fre_mesh_t;
typedef struct fre_target fre_target_t;

/* RGBA8 texture.  Texture objects are immutable while a render is running. */
fre_texture_t *fre_texture_create(int width, int height, const uint8_t *rgba8);
void fre_texture_destroy(fre_texture_t *texture);
int fre_texture_width(const fre_texture_t *texture);
int fre_texture_height(const fre_texture_t *texture);

/* Render target with RGBA8 color and float depth buffers. */
fre_target_t *fre_target_create(int width, int height);
void fre_target_destroy(fre_target_t *target);
int fre_target_width(const fre_target_t *target);
int fre_target_height(const fre_target_t *target);
const uint8_t *fre_target_pixels(const fre_target_t *target);
const float *fre_target_depth(const fre_target_t *target);
/* Color attachment usable as a material/sprite texture while target lives. */
fre_texture_t *fre_target_texture(fre_target_t *target);

typedef struct fre_vertex {
    fre_vec3_t pos;
    fre_vec3_t normal;
    fre_vec2_t uv;
    fre_color_t color;
} fre_vertex_t;

fre_mesh_t *fre_mesh_create(const fre_vertex_t *vertices, int vertex_count,
                            const uint32_t *indices, int index_count);
void fre_mesh_destroy(fre_mesh_t *mesh);
int fre_mesh_vertex_count(const fre_mesh_t *mesh);
int fre_mesh_index_count(const fre_mesh_t *mesh);
/* Convenience mesh builder: centered cube with per-face normals/UVs. */
fre_mesh_t *fre_mesh_create_cube(float size);

/* ---- pipeline state -------------------------------------------------- */
typedef enum fre_filter {
    FRE_FILTER_NEAREST = 0,
    FRE_FILTER_LINEAR = 1
} fre_filter_t;

typedef enum fre_wrap {
    FRE_WRAP_CLAMP = 0,
    FRE_WRAP_REPEAT = 1,
    FRE_WRAP_MIRROR = 2
} fre_wrap_t;

typedef struct fre_sampler {
    fre_filter_t min_filter;
    fre_filter_t mag_filter;
    fre_wrap_t wrap_u;
    fre_wrap_t wrap_v;
} fre_sampler_t;

typedef enum fre_shading {
    FRE_SHADING_UNLIT = 0,
    FRE_SHADING_LAMBERT = 1,
    FRE_SHADING_PHONG = 2
} fre_shading_t;

typedef enum fre_blend {
    FRE_BLEND_NONE = 0,
    FRE_BLEND_ALPHA = 1,
    FRE_BLEND_ADDITIVE = 2,
    FRE_BLEND_PREMULTIPLIED = 3
} fre_blend_t;

typedef enum fre_cull {
    FRE_CULL_NONE = 0,
    FRE_CULL_BACK = 1,
    FRE_CULL_FRONT = 2
} fre_cull_t;

typedef enum fre_light_type {
    FRE_LIGHT_DIRECTIONAL = 0,
    FRE_LIGHT_POINT = 1
} fre_light_type_t;

typedef struct fre_light {
    fre_light_type_t type;
    fre_vec3_t position;
    fre_vec3_t direction; /* direction the light travels for directional */
    fre_vec3_t color;
    float intensity;
    float range;          /* point-light falloff radius; <=0 means infinite */
} fre_light_t;

typedef struct fre_light_set {
    fre_vec3_t ambient;
    int count;
    fre_light_t lights[FRE_MAX_LIGHTS];
} fre_light_set_t;

typedef struct fre_material {
    fre_color_t base_color;
    const fre_texture_t *texture;
    fre_sampler_t sampler;
    fre_shading_t shading;
    fre_vec3_t emissive;
    float specular;
    float shininess;
    float opacity;
    int use_vertex_color;
} fre_material_t;

typedef struct fre_raster_state {
    int depth_test;
    int depth_write;
    fre_cull_t cull;
    fre_blend_t blend;
    int scissor_enable;
    fre_irect_t scissor;
    float depth_bias;
} fre_raster_state_t;

typedef struct fre_draw_state {
    fre_mat4_t model;
    fre_mat4_t view_proj;
    fre_vec3_t camera_pos;
    fre_material_t material;
    fre_light_set_t lights;
    fre_raster_state_t raster;
} fre_draw_state_t;

fre_sampler_t fre_sampler_default(void);
fre_material_t fre_material_default(void);
fre_raster_state_t fre_raster_state_default(void);
fre_draw_state_t fre_draw_state_default(void);

/* ---- command buffer -------------------------------------------------- */
#define FRE_CLEAR_COLOR 1u
#define FRE_CLEAR_DEPTH 2u

typedef struct fre_cmd_buffer fre_cmd_buffer_t;

fre_cmd_buffer_t *fre_cmd_buffer_create(void);
void fre_cmd_buffer_destroy(fre_cmd_buffer_t *cmd);
void fre_cmd_buffer_reset(fre_cmd_buffer_t *cmd);
int fre_cmd_buffer_count(const fre_cmd_buffer_t *cmd);

void fre_cmd_clear(fre_cmd_buffer_t *cmd, fre_color_t color, float depth,
                   unsigned flags);
void fre_cmd_draw_mesh(fre_cmd_buffer_t *cmd, const fre_mesh_t *mesh,
                       const fre_draw_state_t *state);
/* 2D primitives use pixel coordinates with origin at top-left, y down.
 * A NULL transform is identity; an affine/4x4 transform maps local pixels to
 * framebuffer pixels.  Drawing order is command order; 2D commands do not
 * depth-test/write and honor the selected blend mode. */
void fre_cmd_draw_rect(fre_cmd_buffer_t *cmd, fre_rect_t rect,
                       fre_color_t color, fre_blend_t blend,
                       const fre_mat4_t *transform);
void fre_cmd_draw_sprite(fre_cmd_buffer_t *cmd, const fre_texture_t *texture,
                         fre_rect_t dst, fre_rect_t src, fre_color_t tint,
                         const fre_sampler_t *sampler, fre_blend_t blend,
                         const fre_mat4_t *transform);
void fre_cmd_draw_line(fre_cmd_buffer_t *cmd, float x0, float y0, float x1,
                       float y1, float width, fre_color_t color,
                       fre_blend_t blend, const fre_mat4_t *transform);
void fre_cmd_draw_circle(fre_cmd_buffer_t *cmd, float cx, float cy,
                         float radius, fre_color_t color, fre_blend_t blend,
                         const fre_mat4_t *transform);

/* ---- tile-parallel execution ---------------------------------------- */
typedef struct fre_tile_job {
    const fre_cmd_buffer_t *cmd;
    fre_target_t *target;
    const void *plan; /* immutable prepared plan owned by render call */
    int x0, y0, x1, y1;       /* pixel bounds of this tile [x0,x1) */
    int tile_x, tile_y;
    int tiles_x, tiles_y;
    int tile_size;
} fre_tile_job_t;

typedef void (*fre_tile_fn)(const fre_tile_job_t *job, void *user_ctx);
/* Runner receives all tile jobs and invokes fn for each (any order).
 * Return non-zero on submission/worker failure. */
typedef int (*fre_parallel_runner_t)(const fre_tile_job_t *jobs,
                                     int job_count, fre_tile_fn fn,
                                     void *user_ctx, void *runner_ctx);

/* Execute one tile from a job supplied by fre_render/fre_render_parallel. */
void fre_execute_tile(const fre_tile_job_t *job, void *user_ctx);
/* Sequential tile renderer (uses the same plan/tile path as parallel). */
int fre_render(const fre_cmd_buffer_t *cmd, fre_target_t *target,
               int tile_size);
/* Build tile jobs once, invoke runner (or sequential when NULL), and return
 * optional executed tile count.  Commands/resources must stay alive. */
int fre_render_parallel(const fre_cmd_buffer_t *cmd, fre_target_t *target,
                        int tile_size, fre_parallel_runner_t runner,
                        void *runner_ctx, void *user_ctx, int *jobs_out);

#ifdef __cplusplus
}
#endif

#endif /* FRESCO_H */
