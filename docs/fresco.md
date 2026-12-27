# Fresco — tile-parallel 2D and 3D rendering engine

Fresco is Finte's own software rendering engine. It provides an OpenGL-like
feature set (meshes, textures, matrices, lighting, depth, culling, blending,
scissor and render-to-texture) through a deliberately different execution
model designed for multi-core CPUs:

- **Explicit pipeline state per draw packet.** There is no mutable global
  context. `fre_cmd_draw_mesh()` copies the complete `fre_draw_state_t`
  (matrices, material, sampler, lights and raster state) into an immutable
  command buffer.
- **Immutable render plans and disjoint tile jobs.** `fre_render_parallel()`
  builds the vertex/clip/setup plan once, splits the target into rectangular
  tiles, and passes each tile job to a caller-supplied runner. Tiles share only
  read-only plan/resource data and write disjoint pixels and depth samples, so
  no renderer mutex is needed inside the rasterizer.
- **Deterministic results.** Every tile walks the commands in recording order
  and only touches its own pixel range, so sequential rendering and any worker
  count/tile order produce byte-identical RGB and depth buffers. The engine is
  built with `-ffp-contract=off` so x86_64 and arm64 results also match.

## Integration in Finte

- Canonical public header: `src/user/lib/include/fresco.h`
- Engine implementation: `src/user/lib/fresco.c`
- Built into `libfinte.a` for x86_64 and aarch64, and packaged by `make sdk`
  as `include/fresco.h` plus `docs/fresco.md`.
- Native test program: `src/user/fresco.c` → `build/fresco.elf` and
  `build/arm64/fresco.elf`. It is part of the standard initrds, runs as a stage
  of the cross-architecture `finte_proc_abi_test()` suite (`fresco=OK`,
  `[fresco] OK`), and is exposed by the x86 shell command `fresco`.
- Host test: `tools/fresco_test.c` → `build/fresco_test`, run by
  `make fresco-host-test` (uses pthreads and writes PPM snapshots under
  `build/`). `make fresco-test` runs the host test plus the x86_64 and arm64
  process ABI suites.

### Hardware floating-point support

The rest of the native user library is compiled for general registers only
(`-mno-sse -mno-sse2` on x86_64, `-mgeneral-regs-only` on arm64). Fresco needs
hardware floating point/SIMD, so the Makefile compiles the engine and its
native test with:

- x86_64: `-msse -msse2 -mfpmath=sse -ffp-contract=off`
- arm64: general-regs-only removed, plus `-ffp-contract=off`

The kernel supports this safely:

- x86_64 saves/restores each Thread's FXSAVE/XSAVE area on context switch.
  Every fresh context is initialized to architectural control defaults
  (`FCW=0x037F`, `MXCSR=0x1F80`: all SIMD exceptions masked, round-to-nearest;
  `XSTATE_BV=x87|SSE` on XSAVE CPUs); `hal_cpu_enable_sse()` also resets
  `MXCSR=0x1F80`. An all-zero FXSAVE image leaves `MXCSR=0` (unmasked), which
  makes the first SSE divide fault with `#XM` (vector 19) on CPUs using the
  FXSAVE path. The native test checks `stmxcsr`/`fnstcw` after rendering and
  Thread switches.
- arm64 enables `CPACR_EL1.FPEN` on every CPU (BSP and APs), saves/restores
  `q0-q31`, `FPCR` and `FPSR` on every `hal_ctx_switch()` via
  `arm64_fpsimd_save`/`arm64_fpsimd_restore` in `src/arch/arm64/context.S`, and
  zero-initializes the new Thread's FP state. The native test keeps sentinel
  values in `xmm0-xmm7`/`q0-q7` across raw yields from two Threads to verify
  preservation.

Applications built through the SDK must use the same floating-point flags
when compiling code that uses the Fresco API (remove `-mno-sse -mno-sse2` and
add `-msse2 -mfpmath=sse` on x86_64; do not pass `-mgeneral-regs-only` on
arm64).

## Feature overview

### Math and colors

- `fre_vec2_t`, `fre_vec3_t`, `fre_vec4_t`, `fre_color_t`, `fre_irect_t`
- vectors: construct, add/sub/scale, dot, cross, length, normalize
- 4x4 column-major matrices: identity, multiply, translate, scale, rotate
  X/Y/Z, look-at, perspective, orthographic, transform point/vec4
- colors from float RGBA/RGB or packed `0xRRGGBBAA` (`fre_color_hex`)

### Resources

- `fre_texture_t`: immutable RGBA8 texture up to 8192×8192, created from
  caller pixels (copied).
- `fre_target_t`: RGBA8 color + float depth render target. The color
  attachment is exposed as a texture by `fre_target_texture()`, enabling
  render-to-texture composition. Buffers are readable through
  `fre_target_pixels()` / `fre_target_depth()`.
- `fre_mesh_t`: vertex/index mesh (`pos`, `normal`, `uv`, `color`), indexed or
  non-indexed; `fre_mesh_create_cube(size)` builds a centered 24-vertex cube
  with per-face normals and UVs.

### 2D pipeline

`src/user` pixel coordinates have origin at top-left with y increasing down.
2D draws use command order, do not depth-test/write, and honor the selected
blend mode; an optional 4x4 transform maps local pixels to framebuffer pixels.

- clear color/depth (`FRE_CLEAR_COLOR`, `FRE_CLEAR_DEPTH`)
- solid rectangle (`fre_cmd_draw_rect`)
- textured sprite with destination/source sub-rectangle, tint, sampler,
  blend and transform (`fre_cmd_draw_sprite`)
- thick line (`fre_cmd_draw_line`)
- filled circle (`fre_cmd_draw_circle`)
- blend modes: none, alpha, additive, premultiplied alpha
- samplers: nearest/linear filtering and clamp/repeat/mirror wrapping in U/V

### 3D pipeline

- per-vertex position, normal, UV and color
- model and view-projection matrices; perspective/orthographic cameras
- homogeneous frustum clipping (six planes) and perspective-correct
  interpolation of UV, color, normal and world position
- screen-space top-left rasterization rule
- depth test/write with optional depth bias; clear depth
- back/front/no face culling; scissor rectangle
- materials: base color, texture + sampler, vertex color multiply, unlit /
  Lambert / Phong shading, specular/shininess, emissive, opacity
- lighting: ambient plus up to 8 directional and point lights (point lights
  support finite range attenuation or infinite falloff)
- blend modes shared with the 2D path

### Command buffer and tile-parallel rendering

```c
fre_cmd_buffer_t *cmd = fre_cmd_buffer_create();
fre_cmd_clear(cmd, fre_color_rgba(0.02f, 0.03f, 0.05f, 1), 1.0f,
              FRE_CLEAR_COLOR | FRE_CLEAR_DEPTH);
fre_cmd_draw_mesh(cmd, cube, &state);
fre_cmd_draw_sprite(cmd, tex, dst, src, fre_color_rgb(1, 1, 1),
                    &sampler, FRE_BLEND_ALPHA, NULL);

/* Sequential: same plan/tile path as parallel, single caller thread. */
fre_render(cmd, target, 32);

/* Parallel: runner receives all disjoint tile jobs and calls execute per job. */
fre_tile_job_t jobs[N];
int tile_count = 0;
fre_render_parallel(cmd, target, 32, my_runner, runner_ctx, user_ctx,
                    &tile_count);
```

`fre_tile_job_t` carries the immutable `plan`, target pointer, pixel bounds
`[x0,x1) × [y0,y1)`, tile coordinates/size. The runner invokes
`fre_execute_tile(job, user_ctx)` (or its own workers), in any order, from as
many CPUs as desired. The native test runner uses Finte native Threads and an
atomic job index; the host test uses `pthread`s. The built-in runner contract
returns non-zero on submission/worker failure (`fre_render_parallel` converts
that to `-1`).

## Resource lifetimes and threading rules

- A command buffer may record references to meshes, textures and render
  targets; those objects must stay alive until all render calls using the
  buffer finish.
- Rendering is read-only with respect to command buffers, meshes, textures and
  source targets. Multiple render calls may share them concurrently.
- A render target must be written by only one render call at a time; tile jobs
  within one call partition its pixels/depth disjointly. `fre_target_texture()`
  must not be used as a source while the same target is being rendered into.
- The plan is allocated and freed by `fre_render_parallel()`; tile jobs include
  `plan` and remain valid only for the duration of the runner call.
- `fre_cmd_buffer_reset()` keeps capacity and allows reuse; `fre_cmd_buffer_count()`
  reports recorded commands.

## Example game: Fresco Grand Prix

`examples/racing/` contains a complete 3-lap car racing game that boots
directly as a native x86_64 Finte ring-3 program:

- `race.finter` owns the game loop, input decoding, fixed-point player physics
  (throttle, brake/reverse, steering, handbrake, off-road drag, collision),
  three smarter AI cars, sector/lap/best timing, ranking, title/finish screens
  and an optional `P` pure-pursuit auto-demo autopilot. On the title screen
  A/D or Left/Right cycles four circuits.
- Finter's built-in graphics/track runtime (`src/user/lib/finter_gfx.c`,
  compiled into `libfinte.a`) defines four complex circuits as closed
  straight/arc segment lists (each half-circuit repeated under a 180° rotation
  for exact closure) — **Sunset Circuit** (fast sweepers + chicane), **Harbor
  GP** (90° street corners + chicane), **Alpine Twist** (esses + 140°
  hairpin) and **Canyon Run** (flowing sweepers + 125° carousel).
  `track_build_table()` samples each into a 256-point arc-length table and
  precomputes signed curvature, a smoothed racing-line lane offset, and a
  curvature-limited corner speed profile with circular backward braking
  lookahead. Pure Finter `race.finter` queries these tables through built-in
  `track_*` functions for track progress/lateral offset, racing line, speed
  limits and geometry, and uses them for AI cornering, overtaking, side-by-side
  lane holding and autopilot steering.
- The built-in runtime owns Fresco resources and renders the selected circuit
  at full 24-bit colour with Fresco: asphalt, palette-driven curbs/ground/sky,
  trees/huts cleared from every road section, start/finish arch aligned to the
  track tangent, four box-built cars with shadows, layered sky gradient/sun,
  a 2D HUD/title/finish overlay drawn with solid primitives and a pre-baked
  font texture, and a bounds-fitted pre-rendered minimap target. The render
  target adapts at startup: 256x160 with the detailed HUD on accelerated
  machines (WHPX/KVM), and a compact 160x100 layout on emulated TCG so frames
  stay inside the game's 40 ms loop budget. The game itself has no bridge
  source/object: `race.finter` calls the built-in `gfx_*`/`track_*` functions
  directly and links only `libfinte.a`.
- The runtime renders in single-tile sequential mode (`fre_render(cmd, target,
  width)`) and sends its RGBA8 pixels to Finte's UEFI GOP console path, which
  scales the target to the firmware mode (for example 1280x800) with
  aspect-preserving nearest filtering.
- `run.ps1` (Windows) and `run.sh` (WSLg/Linux) build the hybrid UEFI image
  `build/finte-race.img` via `make race-image`, locate OVMF/edk2 firmware and
  launch QEMU with q35 + pflash. Use Enter to start, A/D or arrows on the
  title to choose a circuit, W/Up throttle, S/Down brake/reverse, A/D or
  arrows steer, Space handbrake, R restart, Q quit, P auto demo. Pressing keys
  requires clicking inside the QEMU window first.
- The console path uses additive `FCNTL` commands on a console descriptor with
  existing console capability checks: `100..103` (`CONSOLE_BEGIN`,
  `CONSOLE_BLIT`, `CONSOLE_END`, `CONSOLE_POLL`) for text cells/raw poll,
  `104` (`CONSOLE_POLL_EVENT`) for release-aware key events, and `110..113`
  (`CONSOLE_GFX_INFO/BEGIN/BLIT/END`) for the UEFI GOP framebuffer. The
  graphics blit accepts a little-endian `u32 width, u32 height` header
  followed by RGBA8 pixels up to 256x160. Finter's built-in runtime calls
  these helpers. No syscall numbers were added.

The user library allocator (`src/user/lib/stdlib.c`) uses a best-fit free list
with block splitting, adjacent-block coalescing and in-place `realloc`
growth/shrink. This matters for Fresco's per-frame render-plan allocations: it
reuses heap chunks instead of leaking a process mapping slot per frame, which
previously truncated command buffers after enough frames at 256x160.

Verified with QEMU UEFI screen dumps (WHPX and TCG): all four circuit titles
and palettes, track cycling with A/D or arrows, full-colour 3D race
scene/HUD/minimap, held-key acceleration/coast/brake/steer/restart/quit,
3-lap autopilot races to finish screens on every circuit, compact 160x100
layout on TCG, and clean `Q` exit (`[race] complete` / `[boot] race
finished`).

## Verification

`make fresco-host-test` runs 135 host assertions and writes
`build/fresco_2d.ppm`, `build/fresco_3d.ppm` and `build/fresco_host.ppm`
snapshots. It covers all math operations, 2D/3D features listed above,
render-to-texture exact mapping, model normal inverse-transpose under
non-uniform scale, and sequential-vs-pthread-parallel exact pixel/depth
equality for tile sizes 7/16/32/64 and 1/2/4 workers.

The native test runs on both architectures via `make abi-test`,
`make arm64-test` and `make qemu-test`/`make qemu-uefi-test` (shell command
`fresco`). Markers:

```text
[fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK tiles=24 checks=46 checksum=0x39463c58
[fresco] OK
```

The native x86_64 and arm64 builds produce the same `checksum=0x39463c58`,
confirming deterministic rendering across architectures.

## Current limits

- Software rasterizer; no GPU acceleration, MSAA, mipmaps, anisotropic
  filtering, cubemaps, geometry/compute or programmable shaders.
- One color target and one depth buffer per draw; no stencil, early-Z or
  multi-render-target support.
- Frustum clipping caps a clipped triangle at 16 vertices; simpler clip
  against side planes is done per triangle in the plan build.
- Lighting supports at most `FRE_MAX_LIGHTS` (8) lights per draw packet.
- Textures and targets are limited to 8192×8192 and must be RGBA8/float depth.
- No public debug/statistics API or GPU-style timer queries; use
  `fre_cmd_buffer_count`, `fre_target_pixels`, `fre_target_depth` and tile
  jobs.
- The native demo is single-threaded during recording/plan build (the userlib
  allocator is single-threaded); worker Threads only execute immutable tile
  jobs. A custom runner that allocates on multiple workers must provide a
  thread-safe allocator.
