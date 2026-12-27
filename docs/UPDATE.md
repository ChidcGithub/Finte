# Finte updates

Short notes only. GitHub releases carry the per-commit changes.

## 2026-12-27 — 0.3.1

- Version bumped to 0.3.1.
- Added **Fresco**, a tile-parallel 2D/3D software rendering engine with
  immutable command buffers, deterministic sequential/parallel output, native
  x86_64/arm64 tests and host pthread snapshot tests; built into `libfinte.a`
  with required x86 SSE2 and arm64 FP/SIMD context support.
- Added **Finter** native language/runtime upgrades: compile-time imports,
  1-D arrays, built-in math/runtime functions, shorthand expressions and
  built-in statements (`elif`, compound assignment, `++`/`--`, ternary,
  `for ... to ... by`, `for .. in`, `break`/`continue`, `swap`, `assert`,
  `exit`), and the built-in Fresco graphics/track runtime in `libfinte.a`
  with no per-game bridge files.
- Added the full-colour UEFI GOP **Fresco Grand Prix** racing game with four
  complex selectable circuits, smarter cornering/overtaking AI, pure-Finter
  game logic, release-aware keyboard input, adaptive 256x160/160x100 rendering
  and UEFI/OVMF launch scripts.
- Raised process mapping limits for full-colour targets (`FPROC_MAX_PAGES
  2048`, `FPROC_MAX_MAPS 64`, `FPROC_MAX_MAP_PAGES 128`) and fixed the user
  allocator to use best-fit splitting/coalescing and in-place `realloc`.
- Verified with host tests (32), Fresco host (135 checks), x86_64/arm64 ABI
  and boot suites, QEMU BIOS/UEFI CLI suites, Windows QEMU WHPX racing runs
  and documentation governance checks.

## 2026-12-27 — Finter shorthand expressions and built-in statements

- Extended `tools/finterc.py` with shorthand syntax and built-in statements:
  `elif` conditional chains; compound assignments `+= -= *= /= %=` for
  variables and indexed array elements; increment/decrement `x++`, `x--`,
  `++x`, `--x`, `a[i]++`, `++a[i]`; ternary expressions `cond ? a : b`;
  numeric inclusive range loops `for i = start to end [by step] ... end`;
  array iteration `for v in array ... end`; `break`/`continue` in all loop
  forms; `swap a, b`; `assert cond` (exit 70 on failure); and `exit [code]`.
- Extended `examples/finter/demo.finter` to verify all new forms (plus earlier
  imports/arrays/math built-ins) on x86_64 and arm64 in the ABI suites.
- Verified: `make finter` builds both demo ELFs (x86_64 9,728 bytes, arm64
  71,424 bytes); `make abi-test` `finter=OK`/`abi: PASS`; `make arm64-test`
  `[finter] OK`/`finter=OK`/`arm64 abi: PASS`; `make docs-check` OK; native
  initrd 195,884 bytes (<192 KiB); kernel 389,920 bytes (<0x60000).

## 2026-12-27 — Finter arrays, imports, built-in Fresco runtime (no bridge files)

- Upgraded **Finter** (`tools/finterc.py`): compile-time `import "file.finter"`
  modules (relative paths, recursive merge, cycle detection, duplicate-file
  dedup); 1-D arrays with `[a, b, c]` literals, `array(count, fill)`, indexed
  reads `a[i]` (bounds/type-safe return 0), indexed writes `a[i] = value`,
  and `len(array_or_string)`; built-in integer math `abs`, `min`, `max`,
  `clamp`; and a runtime bump heap emitted only for array-using programs.
  Updated `examples/finter/demo.finter` plus new imported helper
  `examples/finter/demo_lib.finter` to verify imports, arrays, indexing,
  out-of-range reads/writes and math built-ins on x86_64 and arm64.
- Added the **built-in Finter Fresco graphics/track runtime** to
  `libfinte.a` (`src/user/lib/finter_gfx.c`): compiler-known built-in
  functions `gfx_*` (graphics session, frame present, pacing, key input,
  player/AI/race state) and `track_*` (circuit selection/geometry/progress/
  racing-line/corner-limit queries) are called directly from Finter with no
  `native fn` declarations, bridge source files or `--link-obj` flags.
  Removed `examples/racing/race_bridge.c`; `examples/racing/race.finter` is
  now pure Finter and `build/race.elf` links only `build/libfinte.a`
  (runtime object compiled with Fresco flags into `libfinte.a` for x86_64 and
  arm64). Native user FFI (`native fn`, `--link-obj`/`--link-lib`) remains
  available for external C code.
- Verified: `make abi-test` (`x86_64 finter=OK`, full abi PASS) and
  `make arm64-test` (`arm64 abi: PASS`, `finter=OK`, arm64 boot test OK)
  execute the upgraded Finter demo with arrays/imports/math; compact 160x100
  TCG title/race screenshots and Windows QEMU UEFI WHPX flow verified for the
  pure-Finter racing game; `make finter` produces both demo ELFs, `make
  race-image` builds `build/race.elf` (80,704 bytes) and
  `build/initrd-race.bin` (90,388 bytes); native initrd 195,884 bytes after
  the follow-up shorthand/built-in statements pass (<192 KiB); kernel 389,920
  bytes (<0x60000); `make docs-check` OK.

## 2026-12-27 — Fresco Grand Prix (UEFI GOP full-colour, Finter + Fresco)

- Added `examples/racing/`, a complete 3-lap car racing game that boots
  directly in Finte as a native x86_64 ring-3 UEFI program. `race.finter` owns
  the title/race/finish state machine, release-aware input decoding,
  fixed-point physics (throttle/brake/reverse/steering/handbrake/off-road
  drag/AI collisions), three AI cars, sector/lap/best timing, ranking and a
  `P` auto-demo autopilot. The built-in Finter runtime
  (`src/user/lib/finter_gfx.c` in `libfinte.a`) renders the selected circuit's 3D
  chase-camera scene with Fresco at full 24-bit colour: asphalt, palette-driven
  curbs/ground/sky, trees/huts cleared from all road sections, a
  tangent-aligned start/finish arch and checkered line, four box-built cars
  with shadows, layered sky gradient and sun, plus a 2D HUD/title/finish
  overlay and a bounds-fitted pre-rendered minimap. The render target adapts
  at startup: **256x160** with the detailed HUD on accelerated machines
  (WHPX/KVM), and a compact **160x100** layout on emulated TCG so frames stay
  within the 40 ms game-loop budget. Rendering uses flat unlit ground/road,
  baked car-face shading, single-tile sequential `fre_render(cmd, target,
  width)` and a static GOP blit bounce buffer.
- Added **four complex selectable circuits** in the built-in Finter runtime
  (`src/user/lib/finter_gfx.c`): each is a
  closed straight/arc segment circuit whose half-list is repeated under a
  180-degree rotation for exact closure, sampled into a 256-point arc-length
  table with signed curvature, a smoothed racing-line lane profile and a
  curvature/braking-limited corner speed profile. Circuits: **Sunset Circuit**
  (flowing sweepers + chicane), **Harbor GP** (90-degree street corners +
  chicane + long straight), **Alpine Twist** (esses + 140-degree hairpin) and
  **Canyon Run** (sweepers + 125-degree carousel), each with its own road
  width, palette, scenery, arch orientation and minimap fit. Title-screen
  A/D or Left/Right cycles tracks; built-in `track_*` queries expose count,
  selection, start pose, half-width, base speed, packed progress/lateral,
  racing line, corner limit and coordinates to Finter.
- Upgraded the **AI competitors and autopilot**: fixed AI lane units (rivals
  previously drove off-road because cm offsets were scaled twice), added
  curvature-aware acceleration/braking with the precomputed speed profile,
  racing-line following, smooth lane changes, overtaking shifts around slower
  traffic, side-by-side lane holding (`side_guard`), distinct 82/88/94% pace
  levels and softer 1.9 m contact radius. The `P` autopilot now uses
  pure-pursuit toward the lookahead racing line with corner speed budgeting
  and traffic avoidance.
- Extended the kernel console descriptor with additive `FCNTL` commands gated
  by existing console capability checks, with no new syscall numbers or ABI
  version changes: `100..103` (`CONSOLE_BEGIN`/`CONSOLE_BLIT`/`CONSOLE_END`/
  `CONSOLE_POLL`) for text cells/raw poll, `104` (`CONSOLE_POLL_EVENT`) for
  release-aware key events (PS/2 press/release plus press-only serial/xHCI/
  UEFI sources), and `110..113` (`CONSOLE_GFX_INFO`/`BEGIN`/`BLIT`/`END`) for
  the UEFI GOP framebuffer. `GFX_BLIT` takes a little-endian `u32 width,
  u32 height` header followed by RGBA8 pixels (max 256x160) and
  `fb_gfx_blit()` scales them into the firmware mode (tested 1280x800) with
  aspect-preserving nearest filtering. HAL hooks have host/arm64 stubs.
- Extended Finter (`tools/finterc.py`) with top-level `native fn` integer FFI
  declarations and `--link-obj`/`--link-lib` link options; generated code
  marshals tagged integers through the x86_64 System V / AArch64 C ABI with
  stack alignment and links extra objects/archives. Documented in
  `docs/finter.md`.
- Raised process mapping limits to support full-colour Fresco targets and
  plans (`FPROC_MAX_PAGES 2048`, `FPROC_MAX_MAPS 64`, `FPROC_MAX_MAP_PAGES
  128`, i.e. 512 KiB per mapping / 8 MiB mapped per process) and updated the
  limits documentation. Fixed the native `malloc` allocator
  (`src/user/lib/stdlib.c`) to use a best-fit free list with block splitting,
  adjacent-block coalescing and in-place `realloc` growth/shrink. Previously
  the per-frame Fresco render-plan reallocations exhausted the 64 mapping
  slots and silently truncated the 256x160 HUD after enough frames; this is
  fixed and the 256x160 HUD/minimap now renders completely.
- Added a `boot-race` initrd marker path in x86 `kmain.c` and Makefile targets
  `race.elf`, `initrd-race.bin`, `finte-race.img`, `race-image`. Updated
  `examples/racing/run.ps1` (Windows QEMU) and `examples/racing/run.sh`
  (WSLg/Linux) to launch the hybrid image under **UEFI/OVMF** with q35 +
  pflash, firmware discovery (or `-OvmfCode`/`-OvmfVars` /
  `FINTE_OVMF_CODE`/`FINTE_OVMF_VARS`), staged writable variable store and
  WHPX/KVM auto-detection with TCG fallback; scripts tell the user to click
  the QEMU window first for keyboard focus. Also raised the arm64 boot-test
  timeout to 90 s for slower TCG hosts.
- Verified on Windows QEMU UEFI (TCG and WHPX) with 1280x800 screen dumps:
  title selector cycles all four circuit palettes/names with A/D and arrows
  and the compact 160x100 layout still fits; every circuit renders complex
  road geometry, correctly aligned start/finish arch, minimap, on-track AI
  cars and HUD. Auto-demo 3-lap finishes: `Sunset TIME 0:45.24 BEST 0:13.64
  POS 2/4`, `Harbor TIME 0:42.92 BEST 0:13.40 POS 2/4`, `Alpine TIME 0:46.12
  BEST 0:13.80 POS 2/4`, `Canyon TIME 0:42.40 BEST 0:12.72 POS 3/4`; all exit
  cleanly (`[race] complete`, `[boot] race finished`, rc 33). QMP down/up
  input test confirms Enter starts, held W/D reaches 61 km/h, releasing
  coasts down, Up/Left and Down brake respond, `R` resets (`TIME 0:00.32`,
  `000 KM/H`), `P` enables `AUTO ON`, and `Q` exits cleanly. Under WHPX the
  game selects 256x160 (probe ~8.2 ms, ~9 ms/frame work); under TCG it selects
  the compact 160x100 layout. `make docs-check` OK, `make test` 32 passed,
  `make fresco-host-test` 135 checks, `make abi-test` PASS (`fresco=OK`),
  `make qemu-test` PASS, `make qemu-uefi-test` PASS and `make arm64-test` PASS
  (`[fresco] ... checksum=0x39463c58`, `arm64 abi: PASS`). Kernel 389,920
  bytes (<0x60000); native initrd 193,868 bytes (<192 KiB); `build/race.elf`
  80,704 bytes and `build/initrd-race.bin` 90,388 bytes.

## 2026-12-27 — Fresco 2D/3D rendering engine

- Added **Fresco**, a tile-parallel 2D/3D software rendering engine in the
  native user library (`src/user/lib/include/fresco.h`, `src/user/lib/fresco.c`).
  The API uses immutable command buffers with complete pipeline state per draw
  packet, no global renderer context, and `fre_render_parallel()` builds one
  immutable render plan split into disjoint framebuffer tile jobs for any
  caller-supplied runner. Sequential and parallel color/depth output is
  byte-identical.
- Feature set: 2D clear/rect/line/circle/sprite with transforms, alpha/
  additive/premultiplied blending, nearest/linear filtering and clamp/repeat/
  mirror wrapping; 3D indexed/non-indexed meshes, perspective/orthographic
  cameras, six-plane clipping, perspective-correct interpolation, depth test/
  write/bias, front/back culling, scissor, vertex colors, textures, emissive/
  opacity, ambient/directional/point lighting, Lambert/Phong shading and
  render-to-texture composition.
- Finte integration: built into `libfinte.a` for x86_64 and arm64 with SSE2
  and hardware FP/SIMD (`-ffp-contract=off` for deterministic math). arm64 now
  enables `CPACR_EL1.FPEN` on every CPU and saves/restores `q0-q31`/`FPCR`/
  `FPSR` on every Thread context switch (`arm64_fpsimd_save`/`restore`); x86
  continues to use XSAVE/FXSAVE per Thread. Fresh x86 contexts now initialize
  `FCW=0x037F` and `MXCSR=0x1F80` (all SIMD exceptions masked) instead of an
  all-zero FXSAVE image; the zero image left `MXCSR=0` and caused `#XM`
  (vector 19) at an SSE divide on CPUs using the FXSAVE path/shell `fresco`.
  Added native `fresco.elf` to both initrds and the process ABI suite
  (`fresco=OK`, `[fresco] OK`), added the x86 shell command `fresco`, and
  packaged `fresco.h`/`docs/fresco.md` in the SDK. The native test verifies
  sentinel FP/SIMD registers across Thread yields with two Threads, checks
  default x86 FP control state, and runs a native Thread tile runner.
- Added host `tools/fresco_test.c` (`make fresco-host-test`): 135 assertions
  across math, 2D/3D features, render-to-texture and sequential-vs-pthread
  tile equivalence (tile sizes 7/16/32/64, 1/2/4 workers), writing PPM
  snapshots `build/fresco_2d.ppm`, `build/fresco_3d.ppm` and
  `build/fresco_host.ppm`; `make fresco-test` combines the host test with the
  x86_64/arm64 ABI suites. CI runs the host test, and CLI/ABI QEMU gates
  require Fresco markers.
- Verified: host test 135 checks (`checksum=0xdecb5e2e`); x86_64 `make
  abi-test` and arm64 `make arm64-test` print `[fresco] 2d=OK 3d=OK rtt=OK
  parallel=OK fpctx=OK tiles=24 checks=46 checksum=0x39463c58` with identical
  cross-architecture checksum and `fresco=OK`; `make qemu-test` and
  `make qemu-uefi-test` pass shell `fresco`; shell `fresco` also passes under
  QEMU `-cpu qemu64,-avx` (FXSAVE path) and `-cpu max` (XSAVE/AVX path); x86
  BIOS kernel 387,616 bytes (<0x60000), native initrd 191,172 bytes (<192 KiB),
  initrd-linux 194,816 bytes; `make docs-check` OK.

## 2026-12-27 — 0.0.3
- Version bumped to 0.0.3.
- Finter programming language, ahead-of-time compiler for x86_64/arm64, native
  initrd/ABI/shell integration, SDK packaging and examples.
- Native user-space mutex/semaphore/condition primitives (`sync.h`) and
  `thread_yield()`.
- Native/Linux syscall argument-width, fault, rollback and edge hardening plus
  cross-architecture conformance/edge probes.
- Sustained 64-round 4-CPU SMP stress/lockdep stage and scheduler
  AP-parking/timer-preemption fixes.
- CI workflow alignment: Windows host source list and QEMU CLI integration
  tests.
- Version references across README/docs/tests and release-tag helper updated
  for 0.0.3.

## 2026-12-27 — Finter language and compiler

- Added the **Finter** programming language: a small, unique, block-ended
  (`fn`/`bind`/`when`/`else`/`while`/`repeat`/`say`/`emit`/`end`) language
  documented in `docs/finter.md`. It supports 62-bit signed integers, strings,
  booleans, arithmetic/comparison/logical expressions, recursion, conditionals,
  loops, repeat, functions and native console output.
- Added `tools/finterc.py`, an ahead-of-time Finter compiler producing native
  stripped ELF64 `ET_EXEC` machine-code executables for x86_64 and arm64. It
  emits assembly with direct Finte syscalls (`WRITE_FD` 14, `EXIT` 60), a
  self-contained integer/string print runtime, stack calling convention, and
  compiles with the Finte toolchain (`cc`/`ld` or `clang`/aarch64-linux-gnu-ld`);
  no interpreter/VM is used at runtime.
- Added examples `examples/finter/demo.finter`, `hello.finter`,
  `fizzbuzz.finter`; the demo exercises recursion/fibonacci, loops, repeat,
  arithmetic, comparisons, short-circuit logic and strings and returns 0 iff all
  checks pass.
- Integrated compiled `finter.elf` into standard x86_64/arm64 initrds and the
  native process ABI suite on both architectures (`[finter] compiled and
  running`, `[finter] OK`, `finter=OK` summary field, stage marker); added x86
  shell command `finter`, `make finter`/`make finter-test`, and packaged the
  compiler/docs/examples in the SDK (`finter/finterc.py`, `finter/finter.md`,
  `finter/examples/*.finter`).
- Fixed ABI stage console writes to use exact string lengths (removing stray
  NUL/extra bytes from stage log lines).
- Verified `make finter` compiles both targets; `make abi-test`, `arm64-test`,
  `qemu-test` execute the compiled Finter ELF and print `[finter] OK` / include
  `finter=OK`; SDK packaging includes Finter (`make sdk` manifest verified);
  full regression passes; kernel 387,200 bytes (<0x60000), native initrd
  158,960 bytes, initrd-linux 194,816 bytes (<192 KiB).

## 2026-12-23 — CI workflow alignment

- Fixed `build-win.bat` to compile the current host source set (`ramfs.c`,
  `lockdep.c` and `stress.c` were missing, which broke the Windows CI link).
- Added `make qemu-test` and `make qemu-uefi-test` steps to
  `.github/workflows/build.yml`, matching the documented integration test
  layer; updated testing docs to distinguish CI CLI/image boot checks from
  manual ISO/IMG media checks.

## 2026-12-21 — native user-space synchronization primitives

- Added `src/user/lib/include/sync.h` and `src/user/lib/sync.c` to the shared
  freestanding library (x86_64 and arm64, automatically packaged in the SDK):
  atomic acquire/release `finte_mutex_t` (`init`/`trylock`/`lock`/`unlock`),
  counting `finte_sem_t` (`init`/`wait`/`post`) and sequence-based
  `finte_cond_t` (`init`/`wait`/`signal`/`broadcast`). Wait loops call the new
  `thread_yield()` wrapper (`FINTE_SYS_YIELD`) so sibling Threads make progress
  on single-CPU and multi-CPU Flows without kernel futex changes.
- Extended `thread.elf` on both architectures to verify mutex trylock and
  serialized concurrent increments across three worker Threads, counting
  semaphore wait/wake, and condition-variable broadcast waking two waiters.
- Updated userlib/SDK/Thread/testing/status/README docs. Verified `make test`
  32 passed; `make abi-test` and `make arm64-test` pass with `[thread] OK`;
  full regression passes; kernel 386,880 bytes (<0x60000), native initrd
  153,076 bytes, initrd-linux 194,816 bytes (<192 KiB).

## 2026-12-16 — Linux ring-3 descriptor width, lseek/clock/ioctl edge semantics

- Hardened Linux ring-3 fd handling against 64→32-bit truncation: `close`,
  `dup`, `dup2` (old and new fd), `lseek`, `fstat`, and `ioctl` now validate
  the fd argument via `lx_fd_valid()` before narrowing to `int`, so a wide
  value such as `0x100000000` returns `-EBADF` instead of aliasing fd 0.
- Fixed `lseek` error translation: invalid fd returns `-EBADF`, invalid
  whence or negative resulting offset returns `-EINVAL`; fixed `clock_getres`
  to validate clock IDs and return `-EINVAL` for unknown clocks; made `ioctl`
  reject invalid fds with `-EBADF`.
- Extended `tools/linux_conform.c` edge probes for wide-fd `close`/`dup`/
  `dup2`/`lseek`/`fstat`, invalid `lseek` whence/negative offset, `fstat` bad
  output pointer, `newfstatat` bad path, null `uname`, invalid `clock_getres`
  clock / null output, invalid-fd `ioctl`, and bad `gettimeofday` tz pointer.
  Requires `[linux-conform] edge=OK` alongside `gap-syscalls=8 OK`.
- Updated compat/testing/status docs. Verified `make test` 32 passed;
  `make linux-test` passes all fixtures and edge markers; full regression
  passes; kernel 386,880 bytes (<0x60000), initrd-linux 194,816 bytes.

## 2026-12-16 — native syscall rights/flags width validation

- Hardened remaining 64-bit→32-bit argument narrowing in the native syscall
  dispatcher: `CHAN_CREATE` (rights/capacity), `CHAN_ENDPOINT_CREATE`
  (rights/rights/capacity), `SERVICE_REG` (client rights), `CAP_MASK_TYPE`
  (type/keep-rights), `FS_OPEN` (flags), `FS_RESOLVE` (rights),
  `FS_OPEN_CRED` (flags/uid/gid) and `DEV_*` (device index/claim
  rights/counts/size) now reject arguments above 32 bits before narrowing, so
  high bits cannot truncate into a valid right mask, flag set or capacity.
  Added `conform.elf` edge checks for high-bit rights/capacity on
  `CHAN_CREATE`/`CHAN_ENDPOINT_CREATE` and `CAP_MASK_TYPE`, still required via
  `[conform] edges=OK` on x86_64 and arm64.
- Updated syscall-matrix/status/testing docs. Verified `make test` (32),
  `make abi-test`, `make arm64-test` and full regression with
  `[conform] edges=OK`; kernel 386,624 bytes (<0x60000), native initrd
  150,356 bytes.

## 2026-12-16 — sustained 64-round SMP stress, parking barrier and native read fault safety

- Added `finte_smp_stress_run_sustained(rounds)` with
  `FINTE_SMP_STRESS_SUSTAINED_ROUNDS=64`: repeats the complete 4-Flow/
  8-Thread stage (blocking channels, arena/cap churn, page alloc/free, yields,
  lockdep delta) across 64 freshly reset core rounds. Arm64 boot prints
  `arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144
  messages=12288 allocs=12288 caps=12288 pages=12288 cpus=4 lockdep=OK
  status=OK`; x86 4-CPU `hwtest` prints `[hw] smp sustained=OK ...`; scripts
  require the markers.
- Fixed the scheduler/AP teardown race exposed by the sustained rounds:
  `run_thread()` keeps `cpu->current`/`current_thread` set from entry through
  terminating/dead/reap/context-destroy/Thread-release cleanup and clears them
  atomically afterward; `any_running_or_queued()` observes active CPU current
  pointers; non-owner scheduler loops park (idle) before touching run queues or
  core state once a batch ends; `finte_run()` waits for all online APs to park
  after clearing `batch_active` before returning. This makes repeated
  `finte_reset()`/batch reuse safe under 4-CPU SMP instead of racing finalizing
  APs. Also fixed parallel timer preemption: `finte_sched_preempt()` now
  preempts `cpu->current_thread` (not `f->thread`, which is only the Flow's
  primary Thread) and `finte_sched_preempt_thread()` refuses to preempt a
  Thread that has already committed to a cooperative block/sleep transition
  (`t->blocking`), preventing a timer IRQ in the IRQ-enabled switch window from
  corrupting Parallel Flow Thread state.
- Fixed native `READ` fault semantics: `fd_read_syscall()` prevalidates the
  writable destination range before reading so a bad-pointer read returns an
  error without advancing a file offset or draining a pipe. Added the native
  `edge_io_fault` probe in `conform.elf` (bad write pointer, bad read pointer
  after closing the pipe write end, then successful read of the preserved byte).
- Updated docs/scripts/status/open-gap wording. Verified full regression:
  `make test` (32), native ABI x86/arm64, `linux-test`, `init-test`,
  `aout-test`, `sdk-test`, `usersh-test`, `kernel` (386,432 bytes <0x60000,
  initrd 150,196, initrd-linux 194,816), x86/arm64 QEMU/UEFI/platform/SMMU/
  driver/IOMMU targets and `docs-check`.

## 2026-12-16 — Linux ring-3 fault/error conformance

- Added `finte_proc_fd_valid()` and `finte_user_range_ok()` core helpers and
  tightened Linux ring-3 x86_64 error semantics in `src/compat/linux_x86_64.c`:
  `read`/`write`/`readv`/`writev`/`pread64`/`pwrite64` now validate descriptor
  presence and user buffer ranges separately, returning `-EBADF` for invalid
  descriptors and `-EFAULT` for bad buffers without consuming file data.
  `fcntl` now validates the descriptor first, returns `-EINVAL` for unknown
  commands and negative `F_DUPFD` arguments, and translates core read/write
  access flags to Linux `O_RDONLY`/`O_WRONLY`/`O_RDWR` `F_GETFL` values.
  Legacy 32-bit a.out `read`/`write` share the corrected error mapping.
- Extended `tools/linux_conform.c` with failure-injection/edge probes:
  `read`/`write`/`readv`/`writev`/`pread64`/`pwrite64` `EFAULT` cases for bad
  iovec arrays and data pointers, negative-offset `EINVAL`,
  `fcntl` `EBADF`/`EINVAL`/`F_DUPFD` validation and `F_GETFL` access modes,
  `dup2(fd, fd)`, `openat` bad path `EFAULT`, `gettimeofday(NULL, NULL)`,
  `getrandom` bad buffer `EFAULT` and `clock_gettime` invalid clock `EINVAL`.
  Prints `[linux-conform] edge=OK` before `gap-syscalls=8 OK`; the Linux QEMU
  script requires both.
- Updated docs/syscall-matrix.md, compat/testing/status docs. Verified:
  `make test` 32 passed; `make linux-test` passes with
  `[linux-conform] edge=OK` and all musl/a.out/pthread/forks/signal/network
  fixtures; full regression (host, native ABI/arm64, init/usersh/Linux/a.out,
  SDK, kernel, x86/arm64 QEMU/UEFI/platform/SMMU/driver/IOMMU and docs-check)
  passes; kernel 385,472 bytes (<0x60000), initrd-linux 194,816 bytes.

## 2026-12-16 — native syscall semantic edge hardening

- Fixed native syscall argument-width truncation: capability indices are
  validated against `FINTE_MAX_CAPS` before narrowing to `uint16_t` in
  `SERVICE_REG`, IPC send/receive (`IPC_SEND`, `IPC_SEND_TAG`, `IPC_SEND_CAP`,
  `IPC_RECV`, `IPC_RECV_TAG`, `IPC_RECV_CAP`), `CHAN_INFO`/`CHAN_CLOSE`,
  `FS_NS_ROOT`, `FS_OPEN`/`FS_STAT`/`FS_RENAME`/`FS_UNLINK`/`FS_RESOLVE`/
  `FS_OPEN_CRED`, `DEV_*` and `ARENA_MAP`, so wide values such as
  `0x10000 | slot` cannot alias a valid slot.
- Fixed capability leaks/rollback in `IPC_RECV`: data-only receives
  (`a2 != 0`) now drop every unexpected attached capability, legacy cap-only
  receives keep only the first and drop extras, and user-copy failure drops
  all received caps before returning an error.
- Added semantic edge probes to `src/user/conform.c` executed on x86_64 and
  arm64 inside `finte_proc_abi_test()`: `[conform] edges=OK` covers wide
  capability-index rejection, invalid/empty `IPC_RECV` behavior with 40
  cap-message cleanup cycles, `PIPE` null-output rollback/reuse,
  `CHAN_ENDPOINT_CREATE` invalid rights/null output, `FS_NS_ROOT` undersized
  buffer, `ABI_INFO` short buffer/unknown-feature/null output and oversized
  `CAP_DROP`. ABI/arm64 platform/UEFI scripts and Makefile require the edge
  marker alongside the matrix marker.
- Updated `docs/syscall-matrix.md`, README, testing and status docs.
  Verified: full regression (`make test`, `abi-test`, `arm64-test`,
  `init-test`, `linux-test`, `aout-test`, `sdk-test`, `usersh-test`, `kernel`,
  x86/arm64 QEMU/UEFI/platform/SMMU/driver/IOMMU targets and `docs-check`)
  passes with `[conform] edges=OK` and `[conform] matrix=101
  arch=x86_64|arm64 OK`; kernel 384,768 bytes (<0x60000), native initrd
  149,716 bytes, initrd-linux 194,816 bytes (<192 KiB).

## 2026-12-16 — spinlock lock-order checker and 4-CPU SMP stress stage

- Added `src/core/lockdep.c` and `finte/lockdep.h`: a lightweight spinlock
  dependency checker hooked into x86_64, arm64 and host `hal_spin_lock()`/
  `hal_spin_unlock()`. It records per-CPU acquisition stacks, builds a global
  lock-order graph, detects recursive acquisition, unlock-order mismatches and
  lock-order cycles, and exposes lock/acquisition/violation counters plus a
  synthetic cycle self-test (`finte_lockdep_self_test()`). Kernel self-check
  prints `[post] lockdep: locks=... acquired=... violations=0 self-test=OK` and
  fails if violations are observed.
- Added `src/core/stress.c` and `finte/stress.h`: deterministic 4-Flow/8-Thread
  Parallel Flow stress stage. Each Flow owns a pair of capacity-1 channels and
  an arena; both Threads repeatedly allocate/free arena blocks and pages,
  duplicate/drop caps and yield while primary/worker exchange blocking
  channel messages across assigned CPUs. It validates exact roundtrip, message,
  arena, cap and page counts, CPU coverage, all-dead Flow cleanup and zero
  lockdep violations. Arm64 boot runs it after the SMP Flow checks
  (`arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192
  caps=192 pages=192 cpus=4 lockdep=OK status=OK`); x86 `hwtest` runs the same
  stage on 4 CPUs (`[hw] smp stress=OK ... lockdep=OK`). QEMU/UEFI/arm64
  scripts require the stress and lockdep markers.
- Hardened the arm64 non-PMM heap fallback allocator with a spinlock so
  concurrent 4-CPU page allocation/free is safe when boot info/PMM is absent;
  the stress stage exercises this path as well as the PMM path under UEFI.
- Verified: host 32 tests (`deadlock detection` checks lockdep self-test and
  zero violations) and `./build/finte selfcheck` (9 sections/435 checks,
  `lockdep: locks=6 acquired=4479 violations=0 self-test=OK`); x86 `qemu-test`
  `[hw] PASS` with 4-CPU stress/lockdep; `arm64-test` `arm64 boot test: OK`
  with stress/lockdep and full ABI/user/procs suite; kernel size 384,512 bytes
  (<0x60000); `qemu-uefi-test`, `arm64-uefi-test`, platform/SMMU/driver and
  remaining regression targets pass.

## 2026-12-16 — cross-architecture syscall conformance matrix and Linux gaps

- Added canonical `FINTE_NATIVE_SYSCALL_MATRIX` (`src/include/finte/
  syscall_matrix.h`) covering all 101 published `FINTE_SYS_*` syscall numbers
  with x86_64+arm64 architecture masks and deterministic probe classes. Host
  `ABI contract` now verifies matrix uniqueness, exact `FINTE_SYS_*`/
  `FPROC_SYS_*` number/name coverage and architecture/probe validity;
  `tools/check_docs.py` verifies the matrix, kernel dispatcher references,
  Linux ring-3 enum handlers and `docs/syscall-matrix.md` stay in sync.
- Added `src/user/conform.c` (`conform.elf`, linked into the native initrd and
  executed by `finte_proc_abi_test()` on x86_64 and arm64): it runs every
  matrix syscall with deterministic safe probes, including positive/cleanup
  checks for `CHAN_CREATE`, endpoint create/close, `FLOW_GROUP_CREATE`,
  `FLOW_SELF_CAP`/`FLOW_INFO_CAP`, `ABI_INFO`, `SERVICE_AUDIT`, `FS_NS_ROOT`
  and fork/exec/thread-exit subtests, and prints `[conform] matrix=101
  arch=x86_64|arm64 OK`. ABI scripts and `make arm64-test`/arm64 platform
  tests require `conform=OK` and the architecture marker.
- Closed ring-3 Linux compatibility gaps in `src/compat/linux_x86_64.c`:
  `dup`, `dup2`, real `fcntl` (`F_DUPFD`/`F_GETFD`/`F_SETFD`/`F_GETFL`/
  `F_SETFL`), `readv`, `pread64`/`pwrite64` (new core positional-fd helpers
  in `process.c`), `gettimeofday`, and `readlink` (`EINVAL`, no symlinks).
  Fixed `openat` `O_RDWR` mapping to install both READ and WRITE file rights
  so positional reads of a writable file work. Every `FINTE_NR_*` enum entry
  now has an explicit 64-bit ring-3 handler.
- Added `tools/linux_conform.c` (`linux-conform.elf`, placed on the mounted
  lfc1 disk so the 192 KiB Linux initrd stays at 194,816 bytes) covering the
  eight closed Linux syscall gaps plus adjacent query/stdio checks; wired
  into `linux-root.img` and `tools/qemu_linux_test.sh` with marker
  `[linux-conform] gap-syscalls=8 OK`.
- Added `docs/syscall-matrix.md` with the complete native per-syscall
  x86_64/arm64 table and the x86_64-only Linux ring-3 syscall table, and
  updated README, ABI/syscall/testing/FNKA/status/UPDATE documentation.
- Verified: host 32 tests; `abi-test`/`arm64-test` execute the full 101-syscall
  matrix on both architectures; `linux-test`, `init-test`, `aout-test`,
  `sdk-test`, `usersh-test`, qemu/UEFI/driver/arm64/SMMU/GICv3 targets and
  `docs-check` pass; x86 BIOS kernel 379,648 bytes (<0x60000); initrd-linux
  194,816 bytes (<192 KiB).

## 2026-12-16 — Linux clone threads on native multi-Thread Flows

- Migrated x86_64 Linux `clone(CLONE_VM)` off separate per-thread
  compatibility Flows: each Linux thread is now a native sibling `fthread_t`
  in the caller's Parallel Flow sharing the process record (`fproc_t`),
  address space, descriptor table and signal dispositions, with a private
  copied capability table/FS binding and per-Thread Linux tid, clear-child-tid
  word, register frame, TLS base, blocked mask and altstack. Added core
  `finte_flow_thread_create_init()` with a pre-start initializer callback and
  switched Linux main/fork Flows to Parallel mode.
- Split Linux Thread death from process exit: every Thread clears
  `CLONE_CHILD_CLEARTID`, wakes futex waiters on that address and decrements
  the process thread count; the Flow finalizer releases process resources and
  notifies the parent only after the last Linux Thread exits. `SYS_EXIT` exits
  only the calling Thread; `SYS_EXIT_GROUP` terminates the whole Flow with its
  exit code. Futex waiters are reaped with their Thread.
- Fixed per-Thread Linux state: `gettid`, `set_tid_address`, `arch_prctl`,
  `FUTEX_WAIT` and Linux `execve` now target the current Thread; `tkill`/
  `tgkill` accept any live Thread tid; Linux futex waiters wake on
  `CLONE_CHILD_CLEARTID`. `wait4` now reaps available child events before
  checking pending signals and keeps SA_RESTART handlers blocked until a child
  event arrives (fixing the fork/signal race exposed by Parallel Linux Flows).
- Added `tools/linux_threads.c` (`linux-threads.elf`, built `-Os`/stripped for
  the 192 KiB Linux initrd) covering per-Thread tid/pid/TLS/`arch_prctl`,
  `CLONE_PARENT_SETTID`/`CLONE_CHILD_SETTID`/`CLONE_SETTLS`/
  `CLONE_CHILD_CLEARTID` futex wake, thread-only `SYS_EXIT`, and
  `SYS_EXIT_GROUP` sibling cancellation. Updated `linux_sigthread.c` to exit
  its clone child with `SYS_EXIT`; wired the new fixture into `initrd-linux`
  and `tools/qemu_linux_test.sh`.
- Updated README, architecture/compat/ABI/syscall/ADR/FNKA/status/UPDATE docs
  for the native-Flow Linux Thread mapping, x86_64-only scope and 8-Thread
  Flow bound. Verified: `make test` 32 passed; `abi-test`, `arm64-test`,
  `init-test`, `linux-test`, `aout-test`, `sdk-test`, `usersh-test`, all
  qemu/UEFI/driver/arm64/SMMU/GICv3 targets and `docs-check` pass; x86 BIOS
  kernel 378,240 bytes (<0x60000); `build/initrd-linux.bin` 194,816 bytes
  (<192 KiB).

## 2026-12-16 — private per-Thread capability tables

- Moved the 32-slot capability table (`caps[]`/`cap_count`) and FS-service
  binding (`fs_req_cap`/`fs_rep_cap`/`fs_bound`) from `fflow_t` to `fthread_t`.
  Every Thread now owns a private capability table; Thread creation copies the
  creator Thread's table and binding, intersects `cap_slots`/`cap_rights`, and
  keeps hidden entries present-but-inaccessible. Fork/clone copies the creating
  Thread's table, masks and binding into the child Flow's primary Thread; exec
  preserves the executing Thread's table/binding; Thread release and Flow exit
  clear the affected tables (`finte_cap_clear_thread`/`finte_cap_drop_all`).
- Central capability operations resolve the running Thread when it belongs to
  the target Flow, otherwise the Flow's primary Thread. Checks, installs,
  grants/dups, drops, masking, revocation, flow-info cap counts, namespace/
  console/signal/service scope scans, FS bridge requests and `FS_BIND` now use
  the target Thread's private table; cross-Flow `CAP_GRANT` installs into the
  target Flow's primary Thread. `finte_cap_install_cap_at` remains available
  for exact-slot internal installs.
- Added host `flow threads/fuel` isolation coverage: a worker drops and
  replaces slot 0, the parent's slot 0 stays intact, the parent installs a new
  slot after worker creation, and the existing worker cannot observe that
  later parent install. Extended `thread.elf` on x86_64/arm64 with a ring-3
  worker that drops its copied capability and installs/drops a local self
  capability while the main Thread's capabilities remain valid.
- Updated `thread.h`, `object.h` comments, README, ABI/services/SDK/userlib/
  architecture/ADR/FNKA/testing/status docs for private per-Thread tables,
  Thread-local FS bindings and the `flow_info.caps` Thread-table count.
- Size/build: added `-Os` rules for `lfc1.o`/`ext4.o`/`ntfs.o` in the x86
  kernel; `make kernel` is 377,024 bytes (< 0x60000).

## 2026-12-16 — kernel-managed FS bootstrap bridges and pathsvc narrowing

- Removed the unbound kernel path adapter fallback: `usermode_run_common`
  starts an ordinary ring-3 `fs_svc` per launched Flow with an explicit role
  view (read-only root for app roles, read-only root + writable `/tmp` for
  init, writable root for shell/admin/Linux), installs client request/reply
  endpoint caps at reserved slots 30/31, binds the Flow, and stops the service
  when the top-level launch completes. Kernel-created path test Flows get
  dedicated per-view services; unbound or stale-bound runtime calls fail closed.
- Runtime native/Linux open/stat/exec/exec_args/dynsvc/uselib and Linux
  `openat`/`stat`/`execve`/`uselib` now exclusively use bound FS-service
  endpoints. `src/core/pathsvc.c` is narrowed to low-level FS-service
  primitives, namespace helpers and the bridge; direct initrd/disk loading is
  limited to the kernel launch bootstrap (initial process image and service).
  Per-launch services drop inherited bridge caps after exec; init preserves
  them only through service exec.
- Kernel bridge requests attach a private reply endpoint capability; `fs_svc`
  uses the additive extended `IPC_RECV_CAP` form (`a2` buffer, `a3` len, `a4`
  cap-out) via new `ipc_recv_tag_cap()` and a bounded 16-entry pending-reply
  table keyed by tag, so concurrent bound flows cannot steal or drop each
  other's replies. Extended receive is advertised as
  `FINTE_ABI_FEATURE_IPC_CAP_MSG` (bit 18, supported mask `0x7ffff`) and
  required by the SDK probe. Added init selftest `fs bridge concurrent=OK`
  with two bound children on one shared request endpoint.
- Fixed `fd_stat` for object-bound files (`finte_file_handle_stat`) and
  normalized Linux zero read flags in the bound open path.
- Fixed the arm64 non-PMM heap allocator: multi-page allocations (process
  records, address spaces, fd tables, stacks) now use a page-granular
  first-fit free-block list with splitting and address-ordered coalescing,
  eliminating per-process bump-only leaks that exhausted arm64 heap after
  adding per-launch FS services. `initrd-usersh`, `initrd-sdk` and
  `initrd-linux` now include `fs_svc.elf` for the launcher service.
- Verified: host 32 tests, init/abi/arm64/arm64-UEFI/linux/usersh/sdk/qemu/
  qemu-uefi/aout/arm64 driver/arm64 UEFI driver/multi-SMMU/SMMU/GICv3 tests
  pass; x86 BIOS kernel is 392,960 bytes (< 0x60000). Docs updated for the
  narrowed pathsvc boundary, `IPC_CAP_MSG`, reserved bridge slots, private
  reply endpoints and the arm64 allocator fix.

## 2026-12-16 — policy mount composition and FS-service legacy bridge

- Extended namespace objects with a bounded page-backed mount table
  (`FINTE_NS_MAX_MOUNTS` 12): canonical virtual mount points map to real
  backend roots with per-mount rights ceilings, longest-prefix resolution,
  mount-aware containment/mount-root checks and exact virtual path mapping.
  `finte_namespace_compose`/`finte_namespace_resolve_cap` plus `release`/reset
  mount-table cleanup; simple root namespaces remain the fast path.
- Added ABI syscalls `FS_OPEN_CRED` (247), `FS_RESOLVE` (257), `NS_COMPOSE`
  (258), `FS_BIND` (259) and userlib wrappers (`fs_open_cap_as`,
  `fs_resolve_cap`, `ns_compose`, `fs_bind`). Supported ABI features now
  `0x3ffff` including `NS_MOUNTS` (bit 16) and `FS_BRIDGE` (bit 17).
  `FS_OPEN_CRED` performs credential-aware account checks on resolved real
  paths.
- `init.policy` now supports `view <name>`, `mount <view> <vpath> <cap>` and
  `service ... view=<name>`. The shipped policy composes `fsview` (`/` from
  cap 0, `/tmp` and arbitrary `/data` from cap 3), passes the composed view
  cap to `fs_svc`, and `fs_svc` resolves virtual paths via `FS_RESOLVE` with
  per-mount READ/WRITE ceilings. The exec-only init probe gracefully omits
  unavailable writable mounts and stays read-only.
- Added the explicit `FS_BIND` kernel bridge: native `open`/path `stat`/
  `exec`/`exec_args`/`dynsvc` and Linux `openat`/`stat`/`execve`/`uselib`
  route through the bound user-space FS service using chunked path packets
  (32-byte channel messages, 96-byte paths), reply tags and object-bound file
  capabilities. Unbound bootstrap/recovery/kernel-created flows keep the
  explicit `pathsvc.c` compatibility adapter.
- Host `handles/generation` tests composite resolution/rights/containment/
  duplicate rejection. `make init-test` verifies `namespace views=1 OK`,
  `view mount /data=OK`, and `[init] fs bridge legacy open/exec=OK`: a child
  with no namespace capability (only bound FS endpoints + console) performs
  legacy open/read (plus create/write to `/tmp/bridge-write` when the service
  has a writable mount) and `exec_args("ucat.elf")`, loading the image and
  reading `/hello.txt` through the FS service; read-only role invocations
  (such as `exec.elf` chaining into `init.elf`) still exercise legacy
  open/read/exec through the bridge without write authority. x86 BIOS kernel is
  391,520 bytes (< 0x60000) after `-Os` for `object.o`/`verb.o`.
- Updated services/ABI/syscall/SDK/userlib/security/ADR-004/testing/README/
  UPDATE/status docs.

## 2026-12-16 — per-Thread capability restrictions

- Added immutable per-Thread capability restrictions: `fthread_t.cap_slots`
  (visible capability-slot bitmask; later applied to private per-Thread tables)
  and `cap_rights` (rights ceiling).
  `finte_cap_check()` applies the slot mask and intersects stored rights with
  the ceiling, returning effective rights; derived grants/copies preserve only
  effective rights; capability installs choose visible free slots and narrow
  stored rights; hidden slots cannot be dropped, masked or revoked. Direct
  namespace/console/signal/service scans and `CAP_DROP`/`CAP_MASK_TYPE` honor
  the restrictions.
- Native `THREAD_CREATE` (231) flag bit 0 `FINTE_THREAD_CREATE_RESTRICT`
  accepts a4 `cap_slots` and a5 `cap_rights`; restrictions intersect with the
  creator's masks, are inherited by nested Threads, cannot be widened, and
  invalid flag/rights bits fail closed. Added `<thread.h>`
  `thread_create_restricted()` wrapper and `FINTE_ABI_FEATURE_THREAD_CAPS`
  (bit 15, supported feature mask `0xffff`); SDK probe requires the feature.
- Native fork preserves exact capability slot indices and restriction masks
  via `finte_cap_install_cap_at`; host `flow threads/fuel` tests effective
  rights, hidden-slot denial, narrowed installs and visible-only masking.
- Extended `thread.elf` on x86_64/arm64 with slot-restricted and
  rights-restricted workers, nested Thread restriction inheritance, hidden-slot
  drop/`flow_info` denial and narrowed self-cap install checks.
- Updated capability/Flow/Thread/ABI/syscall/SDK/userlib/ADR/testing/README/
  UPDATE/status docs; x86 BIOS kernel remains 388,544 bytes (< 0x60000).
  Private per-Thread capability tables remained future work at that pass
  (implemented in the following private per-Thread capability-table pass).

## 2026-12-16 — per-Thread signal masks and altstack

- Moved blocked/saved signal masks, altstack state, handler-return state and
  the saved trap frame from `fproc_t` to `fthread_t`; each Thread lazily
  allocates its 4 KiB signal-frame page and frees it on Thread release.
  Native `SIGPROCMASK` (41) and `SIGRETURN` (13) now act on the calling Thread,
  `THREAD_CREATE` inherits the creator's blocked mask, signal delivery checks
  the current Thread's mask, and native fork/Linux fork+clone copy the creating
  Thread's mask/altstack state; exec clears the Thread's altstack/frame state
  while preserving its blocked mask. Signal actions and pending sets remain
  process/Flow-wide.
- Migrated Linux x86_64 `rt_sigprocmask`, `rt_sigreturn`, `sigaltstack` and
  `SA_ONSTACK`/`sa_mask` signal setup to the calling compatibility Thread.
- Extended `thread.elf` on x86_64 and arm64 to verify inherited `SIGUSR1`
  blocking in a worker, worker-only unblock/send/delivery, mask restoration on
  `SIGRETURN`, and main-mask preservation across thread switches.
- Added `tools/linux_sigthread.c` as a raw static `linux-sigthread.elf` fixture
  in `make linux-test`: a `clone(CLONE_VM)` child verifies inherited mask and
  altstack, changes both independently, and proves the parent state is
  unchanged (`[linux-sigthread] perthread=1 OK`).
- Updated thread/syscall/userlib/SDK/testing/status/README/UPDATE docs; x86 BIOS
  kernel remained 386,752 bytes (< 0x60000). Per-Thread capability
  restrictions were implemented in the following pass.

## 2026-12-16 — per-Thread TLS base ABI
- Added native syscalls 239 `THREAD_SET_TLS(base)` and 256 `THREAD_GET_TLS()`
  for the calling Thread's user TLS base (x86_64 IA32_FS_BASE / arm64
  TPIDR_EL0). Non-zero bases must lie in the native user window; setting a
  base updates both the Thread's saved context and the current CPU register
  so context switches restore per-Thread TLS independently. New Threads start
  with TLS base 0.
- Added `thread.h`/`thread.c` wrappers `thread_set_tls`/`thread_get_tls` and
  extended `thread.elf` (`[thread] OK`) on x86_64 and arm64 to verify main
  and worker Threads use distinct TLS bases via actual FS/TPIDR accesses,
  restore main's base after thread switch, and reject non-user bases.
- Updated host `ABI contract` syscall checks, ABI/syscall/userlib/SDK/thread/
  testing/status/README/UPDATE docs; x86 BIOS kernel remained 386,368 bytes
  (< 0x60000) at that pass. Subsequent passes added per-Thread signal masks
  and capability restriction masks.

## 2026-12-16 — arm64 SMMU interrupt/error hardening and dual-instance test
- Extended SMMUv3 platform discovery with all four wired interrupt lines
  (`event_irq`, `pri_irq`, `sync_irq`, `gerr_irq`) from DTB `interrupts` and
  ACPI IORT SMMUv3 nodes (Event +44, PRI +48, GERROR +52, CMD_SYNC +56).
- GIC wired-SPI dispatch now supports shared/combined INTIDs (up to 16
  handlers, all matching handlers invoked). SMMUv3 registers event and GERROR
  handlers (one combined handler if the INTIDs match), enables
  `IRQ_CTRL.GERROR_IRQEN|EVENTQ_IRQEN`, polls/acknowledges `GERROR`/`GERRORN`
  with `arm64 smmu: gerror=...` logging, rolls back queue/stream-table
  allocations on init failure, and logs per-instance IRQ geometry.
- Platform boot log now reports `smmus=probed/total`.
- Added `make arm64-multi-smmu-test`: boots QEMU `virt,gic-version=3` with
  two live dynamic `arm-smmuv3,primary-bus=pcie.0,stage=2` devices and asserts
  `smmus=2/2`, `evt=148 pri=149 sync=150 gerr=151`, mapped `edu` stream
  active/event IRQ/fault/revoke/restart on the `iommu-map` target SMMU and the
  full arm64 suite. `tools/qemu_arm64_driver_test.sh` accepts machine/extra
  args and expected IRQ values for this variant; CI, Makefile and docs updated.
- Host `platform discovery` adds four-line DTB/ACPI extraction, unknown-phandle
  iommu-map dropping, IORT invalid-mapping skipping and 8-bit stream geometry
  checks. QEMU's SMMUv3 model exposes wired IRQ outputs only, so live MSI/ITS,
  concurrent multi-SMMU translation, wider-SID hardware, >4 GiB DMA and
  physical arm64 validation remain documented open limits.

## 2026-12-16 — Native Thread/Flow-group ring-3 ABI
- Exposed native user-mode Thread and Flow control: syscalls 231
  `THREAD_CREATE` (validated executable user entry, 16-byte-aligned writable
  user stack, arg in first argument register), 232 `THREAD_JOIN`, 233
  `THREAD_EXIT`, 234 `FLOW_SELF_CAP`, 235 `FLOW_INFO_CAP` (80-byte
  `finte_flow_info_t`), and 236-238 `FLOW_SUSPEND_CAP`/`FLOW_RESUME_CAP`/
  `FLOW_TERMINATE_CAP` with `READ`/`CONTROL` capability checks.
- Exposed Flow Groups through syscalls 223-229 (`FLOW_GROUP_CREATE`/`ADD`/
  `REMOVE`/`COUNT`/`SUSPEND`/`RESUME`/`TERMINATE`); Flow-group capabilities
  have an explicit `READ|CONTROL|GRANT` allowed-rights mask, adding a Flow
  requires `CONTROL` on its capability, and group terminate of a caller member
  exits last.
- Added `src/user/lib/include/thread.h` + `thread.c` wrappers (`thread_create`
  with a user trampoline, `thread_join`, `thread_exit`, Flow and Flow-group
  wrappers), `CAP_TYPE_FLOW`/`CAP_TYPE_FLOW_GROUP` and
  `CAP_RIGHT_EXEC`/`SIGNAL` constants.
- Native user process Flows now run in Parallel mode so created Threads can
  execute concurrently on SMP while sharing the Flow address space and file
  table (per-Thread private capability tables were added in a later pass);
  process exit and fatal Thread faults cancel sibling Threads before
  finalization.
- Added `src/user/thread.c` (`thread.elf`) to the shared x86_64/arm64 process
  ABI suite (`[thread] OK`, `abi] ... thread=OK ...`) covering Thread
  create/join/exit codes, self/unknown joins, process exit and fatal-fault
  sibling cancellation, Flow self-cap/info/rights checks, Flow suspend/resume/
  terminate, and Flow Groups over a channel-transferred child Flow capability.
- Added `FINTE_ABI_FEATURE_THREADS`/`FLOW_GROUPS` (supported feature mask
  `0x7fff`), updated SDK probe to require them and check Flow self-cap/info
  (`[sdk] flow=OK`), extended host `ABI contract` checks, updated ABI/syscall/
  SDK/userlib/thread/flow/flow-group/testing/status/README docs, and added
  `-Os` rules for `flow.c`/`sched.c` keeping the x86 BIOS kernel at 386,240
  bytes (< 0x60000).

## 2026-12-16 — Writable filesystem-service delegation
- Added bounded in-memory `ramfs` backend (`src/core/ramfs.c`, 24 nodes,
  64 KiB/file, 192 KiB total, page-backed payloads, mount/stat/read/write/
  truncate/create/rename/unlink/chmod/chown/sync) and mounted it at `/tmp`
  during x86 and arm64 kernel boot after disk initialization; `disk.c` accepts
  the `ramfs` source without block-device probing.
- Added native filesystem-service syscalls 254 `FS_RENAME` and 255
  `FS_UNLINK` with `pathsvc` canonical-path/root/rights enforcement
  (`READ|WRITE`, namespace root protected) and userlib `fs_rename_cap`/
  `fs_unlink_cap`; updated frozen syscall constants and ABI contract checks.
- Kernel `FPROC_ROLE_INIT` now installs cap 3 as a scoped writable namespace
  rooted at `/tmp` alongside read-only root cap 0, write-only console cap 1
  and devmgr cap 2; the root remains read-only and bootstrap verifies both
  root write denial and `/tmp` scope. Init policy supports
  `service <name> <program> <limit> [writable]` and preserves cap 3 only for
  the marked service; policies mark `fs` as writable. The exec-ABI init probe
  running without cap 3 skips writable expectations and still passes.
- `src/user/fs_svc.c` now serves write/create over the writable view and adds
  bounded write (`D:<path>|<data>`), rename (`R:<from>|<to>`), unlink
  (`U:<path>`) and scoped write-probe (`W:<path>`) RPCs; mutations outside the
  delegated namespace fail closed. Init selftest verifies `fs write RPC OK`,
  `fs rename RPC OK`, `fs unlink RPC OK`, `fs write-escape-denial=OK` and
  write/unlink after service restart.
- Added host test `filesystem service primitives` (32 host tests total),
  kernel self-check writable path-service checks (9 sections/435 checks),
  updated the SDK ABI probe to check read-only root cap 0 denial and scoped
  cap 3 `/tmp` escape denial, and updated `tools/qemu_init_test.sh` markers;
  fixed arm64 initrd Makefile
  dependencies on `src/ramdisk/*` and added `-Os` rules for `ramfs.c`/`disk.c`
  so the x86 BIOS kernel stayed below 0x60000 (391,232 bytes at that pass;
  386,240 after the later Thread/Flow-group pass). Updated
  services/ABI/syscall/architecture/status/README/testing/security/threat/
  ADR-004 docs. Remaining follow-ups: general policy-driven mount view composition and
  moving legacy native/Linux callers fully onto the filesystem service.

## 2026-12-16 — arm64 ACPI PCIe discovery and wider SMMUv3
- Added bounded ACPI MCFG parsing (segment-0 ECAM base/size/bus range), direct
  FADT/DSDT handling with a bounded AML scan of `PCI0` `_CRS` resource
  templates for the PCIe MMIO window and ECAM fallback, and IORT root-complex
  ID-mapping extraction across multiple SMMUv3 nodes (base and event GSIV).
  Extended FDT SMMU discovery to event SPIs and a bounded list of PCIe
  `iommu-map` tuples resolved to SMMU indices after the tree walk; missing or
  mismatched mappings fail closed at claim time.
- Extended `fplatform_info_t` with up to four SMMU instances and eight
  PCIe ID-mapping entries. Generalised the arm64 SMMUv3 driver to probe every
  instance, size sparse two-level stream tables for 8..20-bit StreamIDs
  (fixed split 8), allocate stage-2 L2/L3 tables dynamically over the full
  39-bit IPA range, use unique 16-bit VMIDs, serialize per-SMMU state with
  IRQ-safe locks and free all domain tables on revoke/window replacement.
  Expanded the arm64 identity map to 8 GiB and the PMM window to include high
  RAM above 4 GiB when present (live QEMU edu tests remain below 4 GiB).
- Added `src/platform/arm64/gic.h` + GIC wired SPI registration/dispatch
  (Group 1 NS, edge, priority, boot-CPU affinity on GICv3/GICv2 targets) and
  wired the SMMUv3 event queue interrupt from DTB event SPI / ACPI IORT event
  GSIV with `IRQ_CTRL.EVENTQ_IRQEN` and polling fallback. Both driver tests
  log `arm64 smmu: event irq intid=106` before the stage-2 translation fault.
- Added `build/finte-arm64-driver.iso` and `make arm64-uefi-driver-test`
  (AAVMF + `virt,highmem=off,gic-version=3,iommu=smmuv3 -device
  edu,dma_mask=0xFFFFFFFF`), extended the UEFI test script with driver/ISO/
  extra-arg switches and event-IRQ assertions, and added the CI step.
- Updated the host `platform discovery` test (two-SMMU FDT/ACPI, MCFG/DSDT
  ECAM+MMIO, DSDT fallback, IORT mappings, malformed atomicity, stream-table
  geometry bounds) and refreshed SMMU/DMA/driver/device/arm64/security/
  threat/testing/boot/interrupt/memory/hardware-validation/status/README
  docs. Remaining limits: live >4 GiB device DMA, MSI/ITS, shared/combined
  interrupt lines, live multi-SMMU/wider-SID hardware and physical arm64
  validation.

## 2026-12-16 — arm64 SMMUv3 translation domains and DMA enforcement
- Extended `src/platform/arm64/smmu.c` from ID probe to a working SMMUv3
  driver: two-level stream table (split 8, 16-bit StreamID), 16-entry command
  and event queues, `GBPA.ABORT`, CR0 enable/CR0ACK polling, STEs with
  stage-2 translation (39-bit IPA, 4 KiB granule, 44-bit PA, 4 KiB page
  descriptors), CFGI_STE/TLBI_S12_VMALL/SYNC invalidation, event-queue fault
  draining (`DEV_FAULT_INFO`), window replacement and revoke.
- Added DTB parsing for PCIe `pci-host-ecam-generic` (ECAM reg, memory ranges,
  iommu-map input/output/length/phandle validation) and platform snapshot
  fields; MMU maps PCIe ECAM/MMIO windows as Device-nGnRnE and arm64 user
  device mappings use `FPROC_PROT_DEVICE` (MAIR Attr1 non-shareable).
- Added `src/platform/arm64/device_platform.c` implementing arm64 device
  manager hooks: allowlisted PCIe `edu` discovery through ECAM, BAR assignment
  in the PCIe memory window, claim/release/reset command control, and
  SMMUv3 DMA-window/revoke/fault routing via the `iommu-map` StreamID.
  Fail-closed when an SMMU is advertised but probe or StreamID mapping fails.
- Added dedicated arm64 driver-policy initrd/kernel and `make
  arm64-driver-test` (`virt,highmem=off,gic-version=3,iommu=smmuv3 -device
  edu,dma_mask=0xFFFFFFFF`): ring-3 `drvhost.elf` mapped DMA succeeds,
  unmapped DMA `0x3f000000` records `arm64 smmu: fault type=0x10 sid=0x10
  addr=0x3f000000` and `driver edu0 iommu=OK`, kill/restart revokes and
  re-attaches the window (`resources released OK`, `restart #1 OK`), and the
  full self-check/init/procs/ABI suite passes. Init now falls back to the
  ordinary policy when `/use-driver-policy` exists without a device-manager
  capability (exec ABI probe).
- Added synthetic PCIe/iommu-map coverage to the host `platform discovery`
  test, CI step, and updated arm64/SMMU/DMA/driver/security/threat/testing/
  hardware-validation/README/status docs with the bounded scope and remaining
  gaps (ACPI MCFG/DSDT PCIe discovery, multi-SMMU/>4 GiB/wider SID, wired/MSI
  event delivery, non-coherent cache maintenance, physical hardware).

## 2026-12-16 — Governance completion and CI regression gates (Phase 5 T5.4)
- Added ADR-004 (namespace-bound filesystem authority and user-space FS
  service) and ADR-005 (compatibility runtime boundary/architecture policy),
  and referenced all ADRs, coding standards, release-engineering and
  hardware-validation docs from README and the FNKA contract index.
- Added `tools/check_docs.py` / `make docs-check` and a CI step validating
  required governance/contract files, ADR headings/status, README references,
  FNKA status labels/matrix rows, current host test count against the source
  table, stale-claim removal, platform-address layering (QEMU addresses only
  in `src/platform/`), and relative documentation links.
- Documented the five CI test layers (unit, kernel/ABI, integration,
  compatibility, negative/stress) with concrete targets in release
  engineering, added coding-standard/docs-gate notes, and added arm64 GICv3 /
  SMMUv3 / UEFI-SMMU tests to CI alongside the existing matrix.
- Reconciled status/limits across arm64, memory, boot, interrupt, driver/DMA/
  SMMU, security/threat, testing, hardware-validation, README and status docs;
  SMMU translation/DMA enforcement, physical arm64 qualification, writable FS
  service delegation and broad SMP stress remain explicitly open.

## 2026-12-16 — Platform layer, arm64 DTB/ACPI discovery and GICv3 (Phase 5 T5.3)
- Added `src/include/finte/platform.h` and `src/platform/`: fixed
  `fplatform_info_t` snapshot, arm64 defaults, and bounded FDT/ACPI parsers.
  FDT parses memory, PL011, GICv2/GICv3, SMMUv3, virtio-mmio, timer PPI,
  PSCI method/IDs and CPU nodes; ACPI validates RSDP/XSDT/RSDT checksums and
  parses MADT (GICD/GICC/GICR/CPUs), SPCR (PL011) and IORT (SMMUv3 base).
  Discovery selects DTB > ACPI > QEMU virt defaults; parsers commit
  atomically and reject malformed/truncated tables.
- Relinked the arm64 kernel at `0x40200000` (UEFI loader updated) leaving a
  2 MiB gap for QEMU's bare-metal DTB at `0x40000000`; direct ELF boot finds
  the DTB at RAM base or in Linux-protocol `x0`, UEFI passes ACPI/DTB via
  `fboot_info`. MMU/HAL/GIC/virtio-mmio/PSCI consume the platform snapshot;
  hard-coded QEMU addresses moved out of the HAL/driver into platform
  defaults and discovered virtio-mmio slots replace the fixed scan.
- Moved the arm64 GIC/exception driver to `src/platform/arm64/gic.c` and
  added GICv3 support: GICD ARE_NS/EnableGrp1NS, GICR wake/SGI-frame setup,
  ICC system-register CPU interface, GICv3 SGIs and timer PPI; GICv2 path
  preserved. `hal_timer_start_cpu()` accepts v2/v3 and PSCI uses
  DTB-derived HVC/SMC and CPU_ON/SYSTEM_OFF IDs.
- Moved the arm64 virtio-mmio block host from `src/arch/arm64/virtio_blk.c`
  to `src/drivers/virtio_blk.c`; it enumerates the snapshot's virtio-mmio
  regions instead of scanning a fixed QEMU window.
- Added SMMUv3 discovery (DTB `arm,smmu-v3` and ACPI IORT type 4) plus
  IDR0/IDR1/IDR5 probe (`src/platform/arm64/smmu.c`) and the arm64 SMMU
  implementation plan in `docs/fnka/drivers/arm64-smmu.md`; translation
  domains/DMA enforcement remain explicitly unimplemented and documented.
- Added host `platform discovery` test (31 host tests total), new targets
  `arm64-gicv3-test`, `arm64-smmu-test`, `arm64-uefi-smmu-test` (UEFI script
  now covers ACPI GICv3+IORT SMMU), CI steps, and updated arm64/boot/memory/
  interrupt/testing/driver/DMA/security/threat/hardware-validation/status/
  README docs. SMMU probe tests are not DMA-confinement tests.

## 2026-12-16 — Linux compatibility runtime boundary and isolation (Phase 5 T5.2)
- Moved the compatibility runtime out of core into `src/compat/`
  (`linux_persona.c`, `linux_x86_64.c`, `linux_stub.c`, `linux_guest.c`,
  `compat_runtime.c`) with `src/include/finte/compat_runtime.h` architecture
  capability queries; updated Makefile and `build-win.bat`.
- Compile-time isolation: `linux_x86_64.c` is x86_64-only with an `#error`
  guard; arm64 links ENOSYS stubs; x86-only Linux ELF/a.out/uselib/stack/
  clone/fork/exec blocks in `src/core/process.c` are guarded by
  `FINTE_ARCH_X86_64` with arm64 stubs.
- Enforced runtime boundary: native syscall gate rejects Linux-persona flows;
  Linux syscall entry requires persona LINUX (and non-abi32 for 64-bit);
  `finte_linux_call`/`finte_linux_bootstrap` require persona LINUX;
  `usermode_run_common` returns `FINTE_ERR_NOSYS` for Linux launches on
  unsupported arches; arm64 SVC returns ENOSYS for Linux-persona flows.
- Documented capability-backed file/process/memory adapters and RWX
  confinement: native ELF/stack/mmap remain W^X; a.out RWX only on explicit
  private address-space `allow_rwx` opt-in; uselib requires abi32+allow_rwx.
- Added no-libc static x86_64 negative fixture `tools/linux_negative.c`
  (unknown syscall ENOSYS, bad user pointer EFAULT, `/../` escape rejection,
  ARCH_SET_GS EINVAL, native `int 0x80` gate rejection) run by
  `make linux-test`; host tests cover arch caps/persona guards/RWX opt-in;
  arm64 direct+UEFI tests assert `arm64 compat: persona=supported
  linux-elf=unsupported a.out32=unsupported guard=OK`.
- Updated compat/architecture/status/testing/security/kernel-boundary/README
  docs.

## 2026-12-16 — Native ABI v1.0 and SDK stabilization (Phase 5 T5.1)
- Added canonical `finte_abi.h` (`src/include/finte/abi.h`) freezing ABI
  major/minor 1.0, magic, feature bits and all native syscall numbers
  (`FINTE_SYS_*`, max 270) independently of the kernel release.
- Added syscall 222 `ABI_INFO` negotiation: requested major, required feature
  mask and buffer size validation, rejection of unknown majors/unsupported
  features/short buffers, 48-byte `finte_abi_info_t` (magic, kernel release,
  ABI version, struct size, pointer/page bits, max syscall, features) and
  zero-filled forward-compatible trailing bytes; added userlib
  `finte_abi_query`, `finte_abi_query_ex`, `finte_abi_require`.
- Documented and tested the frozen x86_64/AArch64 register convention,
  single-register error contract, capability rights/masks/inheritance/service/
  endpoint/device ABI, structure layout rules, versioning and 0.0.x→v1.0
  migration notes.
- Added self-contained SDK packaging: `tools/mksdk.py` (`make sdk`) assembles
  headers, both architectures' `libfinte` archives, linker scripts, example,
  docs, `manifest.json`/`ABI_VERSION`; `tools/build_sdk_app.sh` builds
  `sdk/examples/abi_probe.c` with SDK-only include/link paths for x86_64 and
  AArch64; `tools/qemu_sdk_test.sh` boots the SDK-built app shell-less via
  `make sdk-test` and checks negotiation/rejection/tail/IPC/namespace/audit
  markers.
- Added host `ABI contract` test (30 host tests total), init `[init] abi=OK`
  checks on x86_64/arm64/driver boots, CI `sdk-test` step, and updated
  ABI/syscall/userlib/SDK/testing/architecture/status docs + README.

## 2026-12-16 — IPC endpoints, tags and service discovery lifecycle (Phase 4 T4.4)
- Added `FINTE_NODE_ENDPOINT` paired endpoint objects wrapping a Channel with
  independent `SEND`/`RECV`/`CONTROL`/`GRANT` capability rights, non-owning
  peer links, explicit close and peer-death flags, waiter wakeups and
  deterministic queued-capability release on final Channel destruction.
- Added native syscalls 215-219 (`IPC_SEND_TAG`/`IPC_RECV_TAG`, `CHAN_INFO`,
  `CHAN_ENDPOINT_CREATE`, `CHAN_CLOSE`) and optional tag plumbing on existing
  cap send/recv (212/213); added userlib `ipc_send_tag`/`ipc_recv_tag`,
  `cap_send_tag`/`cap_recv_tag`, `channel_create_pair`, `channel_close`,
  `chan_info`.
- Migrated init/supervisor to paired endpoint request/reply channels (server
  caps lack `GRANT`/`CONTROL`), and updated echo/fs/driver RPC services plus
  init helpers to use and verify sequence tags, including tagged capability
  replies; init endpoint close/peer-death/tag selftests run on x86_64 and
  arm64 init boots.
- Hardened service discovery: readable namespace scope required, Channel/
  Endpoint type + `GRANT` check, endpoint liveness fail-closed lookup, owner-
  only replacement/unregister rules and `finte_service_audit_get()` counters;
  provider death releases server endpoints so lookup fails before supervisor
  cleanup; queued caps released with Channel release.
- Added host/kernel self-check coverage (29 host tests, 9 sections/422 checks),
  updated qemu_init_test markers, docs/ABI/service/channel/security/status
  contracts, and kept x86 BIOS kernel image under `0x60000` with `-Os` rules
  for channel/service objects.

## 2026-12-15 — User-space driver host and device manager (Phase 4 T4.3)
- Added `FINTE_NODE_DEVICE`/`FINTE_NODE_DEVMGR` object types and explicit
  device resource rights (`MMIO`, `IRQ`, `DMA`, `QUEUE`, `RESET`, `POWER`)
  with a bounded kernel device registry/manager and exclusive claim/release.
- Added native device syscalls 260-270 (`DEV_COUNT/INFO/CLAIM`,
  `DEV_MMIO_MAP`, `DEV_DMA_ALLOC`, `DEV_QUEUE_ALLOC`, `DEV_IRQ_BIND/ACK`,
  `DEV_FAULT_INFO`, `DEV_RELEASE`, `DEV_RESET`) plus userlib wrappers.
- Added x86 platform discovery for the allowlisted QEMU `edu` test device,
  VT-d window replacement/revocation/fault readback, and owner-exit cleanup
  (bus-master disable, IOMMU revoke, unmap/free DMA/queue pages, clear grants).
- Added user-space driver host `drvhost.elf`: narrows/claims device rights,
  runs a restricted MMIO-only child probe, maps MMIO, allocates DMA/queue,
  binds IRQ, drives edu DMA from ring 3 and verifies unmapped DMA faults under
  Intel VT-d; init kills/restarts it and verifies resource release/reclaim.
- Added `src/ramdisk/init.driver.policy`, `driver <service> <device> <program>
  <limit>` init support (device-manager cap delegated only to drivers), and
  `make driver-test` Q35+VT-d+edu shell-less image/CI target.
- Extended host/self-check device registry checks; optimized kernel scan to
  reduce boot overhead. Docs/driver model/device model/DMA model/ABI/status
  updated.

## 2026-12-15 — User-space filesystem service and path policy (Phase 4 T4.2)
- Moved namespace-root selection/path normalization/resolved stat out of
  `src/core/process.c` into the explicit compatibility adapter
  `src/core/pathsvc.c`; updated native open/stat/exec/Linux/uselib/dynsvc and
  swapon namespace gates to use it.
- Added filesystem service syscalls `FS_NS_ROOT` (250), `FS_OPEN` (251),
  `FS_STAT` (252) and `FD_FROM_CAP` (253), with userlib wrappers; unified
  immutable initrd/ramfs and disk backends behind object-bound file
  capabilities.
- Upgraded `fs_svc.elf` into a ring-3 filesystem service holding a namespace
  capability, reading its root via `FS_NS_ROOT`, normalizing/rejecting escape
  paths in user space and returning file capabilities/stat data over IPC.
- Extended init selftest with file-capability read-only/write-open/escape
  denial, stat RPC, failure recovery (old fd survives service kill) and
  service restart with fresh endpoints; extended core/host tests for
  namespace alias isolation and file-capability rename/replace/unlink.
- Optimized large x86 kernel objects with `-Os` to keep BIOS image space
  within limits; docs/status updated.

## 2026-12-15 — User-space init/service manager (Phase 4 T4.1)
- Added `FPROC_ROLE_INIT` / `finte_usermode_run_init()` with minimal bootstrap
  capabilities: read-only root namespace + write-only console. The x86 boot
  path checks an initrd `boot-init` marker, launches init before the shell and
  powers off on success (no kernel shell; failure falls back to recovery).
- Added native syscall `CHAN_CREATE` (214, namespace-gated) and optional
  client-rights masking for `SERVICE_REG` (15), with `channel_create`,
  `channel_create_rights` and `service_register_rights` userlib wrappers.
- Replaced `init.elf` with a policy-driven supervisor: reads `/init.policy`,
  creates request/reply endpoints, starts services in narrowed capability
  bundles, supports supervise/restart-limit loops and selftest scenarios
  covering RPC, authorization denial, kill/reap/restart with fresh endpoints,
  and stop cleanup.
- Added `echo_svc.elf` and filesystem-like `fs_svc.elf` test services plus
  policy input; services drop the console cap, narrow namespace/channel
  rights, and prove open/console/grant/write denial.
- Fixed fork `console_required` propagation and SIGKILL aborting blocked
  Channel/IPC waits so killed services terminate promptly.
- Compacted x86 user ELFs with function/data sections and `--gc-sections
  -z max-page-size=0x10` (main initrd ~99.5 KB); added `make init-test` and
  `tools/qemu_init_test.sh`. Arm64 direct boot now runs init with the init
  role; all existing tests remain green.

## 2026-12-15 — Flow execution model (Phase 3)
- Added explicit Flow states `CREATED`, `SUSPENDED`, `TERMINATING` and
  terminal `DEAD`, with legal-transition checks and deterministic errors for
  start, suspend, resume, terminate and join; pre-start suspend/resume and
  immediate unstarted termination drop caps and wake waiters.
- Added bounded Flow-owned Thread sets (`FINTE_MAX_FLOW_THREADS = 8`),
  immutable `SERIAL`/`PARALLEL` modes, per-Flow serial FIFO dispatch, joinable
  1-based Thread IDs, dynamic Thread creation on started Flows, per-Thread
  exit codes and whole-Flow fault escalation.
- Shared Flow Fuel across Parallel Threads with locked/atomic dispatch
  charging, shared stats, throttle/epoch refill, and no Fuel burn while
  suspended.
- Implemented suspend/resume with ready-queue/serial-queue parking and
  pending-wait preservation, plus cancellation that reaps non-running Threads
  without entering user context and makes external terminate wait for
  quiescence (caps dropped, waiters woken, last Thread finalized).
- Added authority-free Flow Groups (`FINTE_NODE_FLOW_GROUP`) with idempotent
  membership, suspend/resume, and deterministic two-phase group termination.
- Extended `fflow_info_t` / `FLOW_INFO` with mode, thread counts and
  suspended/terminating flags; updated shell state names and docs.
- Tests: 29 host tests; 9-section/422-check kernel self-check on x86_64 and
  arm64; arm64 4-CPU `arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK
  max=4 cpus=f`; all existing ABI, BIOS/UEFI, user-shell, Linux/pthread,
  a.out and account tests remain green.

## 2026-12-15 — User-space shell, pipes and Linux 1.0 a.out
- Added shared byte-stream pipes, `dup`/`dup2`/`fcntl`, native console
  input, relative path resolution to a mounted root, `sync`, and
  `exec_args(path, argv, argc)` to the native ABI.
- Added the native `src/user/sh.c` shell with pipelines and `<`/`>`
  redirection; `wc` and `ucat` now read stdin when no path is given.
- `make usersh-test` boots straight into `sh.elf` and runs
  `ucat hello.txt | wc > counts.txt` on an lfc1 root, then verifies the
  persisted result on a second boot.
- Added Linux 1.0 i386 `a.out` support: OMAGIC/ZMAGIC/QMAGIC loading, compat
  mode entry, the historical `int 0x80` ABI and `create_tables()` stack,
  fixed-address a.out shared libraries via `uselib`, and 32-bit page-table
  windows for text, libraries and stack.
- `make aout-test` runs unmodified 1994 SLS 1.05 `echo`, `cal` and `hexdump`
  with their original `ld.so` and `libc.so.4.5.23`, plus generated QMAGIC
  probes covering timer preemption in compatibility mode.
- Added `--cat PATH` to `tools/lfc1ck.py` for inspecting persisted files.

## 2026-12-06 — Native user library
- Added `build/libfinte.a` for the native ABI: freestanding string functions,
  `printf`/`snprintf`, a first-fit `malloc`/`free`/`calloc`/`realloc`,
  `open`/`read`/`write`/`close`/`lseek`/`mmap`/`munmap` wrappers, and
  `crt0` startup for programs that define `main`.
- Added public headers under `src/user/lib/include/` and build rules for
  x86_64 and arm64 archives. Existing raw-syscall programs continue to link
  without pulling library members.
- Stripped native test ELFs to keep the initrd inside the 192 KiB low-memory
  window.
- Added `src/user/libc.c` as an ABI-suite stage; it checks strings,
  formatting, allocation, file I/O and `getpid`, prints
  `[libc] string=OK format=OK malloc=OK file=OK`, and adds `libc=OK` to both
  x86 and arm64 ABI reports.
- Added native argv startup (`argc`/argv stack in the kernel, naked `_start`
  in `crt0`, and `finte_usermode_run_args_as`) and a real `wc` app.
  `wc hello.txt` reports `lines=3 words=18 bytes=103`; the BIOS and UEFI CLI
  tests run it.
- Documented the API, linking model and limitations in
  [docs/userlib.md](userlib.md).

## 2026-12-03 — IPv6 link-local, NDP and AF_INET6 sockets
- Added an IPv6 packet path: 40-byte headers, ICMPv6 checksums, TCP/UDP
  checksums, link-local address derivation from the MAC (`fe80::/64`,
  EUI-64), and direct loopback delivery for `::1` and the local address.
- Added NDP neighbor solicitation/advertisement, a neighbor cache, and
  solicited-node multicast mapping. Router discovery/SLAAC and global IPv6
  addresses are not implemented.
- Extended AF_INET6 sockets through the Linux persona for TCP `connect`/
  `bind`/`listen`/`accept`/`accept4` and UDP `sendto`/`recvfrom`, with
  generic `sockaddr_in`/`sockaddr_in6` parsing and peer reporting.
- Added `musl_ipv6.elf` to `make linux-test`: it resolves `localhost` to
  `::1`, exchanges TCP and UDP data over IPv6 loopback, and checks the peer
  `sockaddr_in6`.
- Added host checks for MAC-to-link-local derivation, solicited-node
  multicast, and NDP NS/NA packet construction/parsing.
- Moved the ramdisk load window from `0x60000` to `0x70000`, raised the
  stage-2 kernel limit to `0x60000` (384 KiB), and moved `musl_net.elf` to
  the mounted disk so the Linux initrd stays below the 192 KiB window.

## 2026-12-03 — Scheduler-backed futex wait/wake
- Replaced the 5-second polling loop with a kernel waiter pool keyed by
  `(process, user address)`. `FUTEX_WAIT` rechecks the word, publishes the
  waiter, blocks through the scheduler and returns on wake, timeout or abort.
- `FUTEX_WAKE` now removes up to the requested number of matching waiters,
  marks them woken and returns the actual count instead of always returning 1.
  `FUTEX_WAIT_BITSET` timeouts use the monotonic clock; bitsets are ignored.
- Added `musl_futex.elf` to `make linux-test`: it checks value mismatch,
  timeout, an empty wake, and two waiters woken one at a time without changing
  the futex word.
- Documented that futexes are process-local and that shared/priority futexes
  and `FUTEX_REQUEUE` remain unimplemented.

## 2026-12-03 — TCP listeners, accept and loopback
- Added passive TCP opens: `bind` reserves a port, `listen` enters the
  listener state, and `accept`/`accept4` return a connected child socket with
  its peer `sockaddr_in`. The Linux ABI now dispatches `listen` (50),
  `accept` (43) and `accept4` (288).
- Datagrams and segments addressed to the guest's own IPv4 address or
  `127.0.0.1` are delivered directly to the protocol receive path, so a
  loopback connection completes without a NIC round trip.
- Fixed TCP sequence accounting for synchronous loopback ACKs and added
  SYN-ACK handling for passive children.
- Added `musl_tcp.elf` to `make linux-test`: it binds `127.0.0.1`, listens,
  accepts one connection with `accept4` and one with `accept`, exchanges
  request/reply data on both, and prints `tcp server: OK`.
- Pinned Linux fork children to the parent CPU, removing an SMP startup
  watchdog race exposed by the low-address non-PIE fork fixture.

## 2026-12-03 — Non-PIE ET_EXEC and configured library paths
- x86_64 process address spaces now include a private low user window at
  `0x400000`, so standard non-PIE ET_EXEC binaries run. The supervisor-only
  kernel identity map is preserved and user-only pages are mapped beside it.
  The shared ELF loader computes `AT_PHDR` from the image's link address for
  ET_EXEC instead of assuming the 4 GiB window.
- The Linux fixture disk now carries `/etc/ld-musl-x86_64.path` with
  `/opt/finte/lib:/lib`; musl finds `libbar.so` there for the new non-PIE
  `dyn_exec` fixture.
- Added `tools/musl_exec_config.c` and `tools/musl_bar.c`; `make linux-test`
  checks `configured=77 fork=1` from a `-no-pie` executable linked at
  `0x400000`, including a COW fork of the low-address image.

## 2026-12-03 — SA_SIGINFO, sigaltstack and signal masks
- Linux signal delivery now supports `SA_SIGINFO` handlers with siginfo and
  ucontext pointers, `SA_ONSTACK`/`sigaltstack`, and per-action `sa_mask`
  blocking with restore on `rt_sigreturn`.
- Added `musl_siginfo.elf` to `make linux-test`: it verifies `si_signo`,
  non-null ucontext, execution on the alternate stack, `SIGUSR1`+`SIGUSR2`
  blocking inside the handler, and restoration of the caller's mask.

## 2026-12-03 — Linux fork, wait4 and signals
- `clone` without `CLONE_VM` now creates a COW child process; the child
  returns 0 and the parent receives its PID. `wait4`/`waitpid`, `getppid`,
  `kill`, `tkill` and `tgkill` are wired to the process table.
- `rt_sigaction`, `rt_sigprocmask` and `rt_sigreturn` use a Linux-specific
  signal frame (RIP/RFLAGS/RSP layout), so simple musl handlers and `raise`
  work. `SA_SIGINFO` siginfo/ucontext details remain unsupported.
- Added `musl_fork.elf` to `make linux-test`: it forks, sends `SIGUSR1` to
  the parent, waits for exit code 7 and then raises `SIGUSR1` itself.

## 2026-12-03 — lfc1 capacity and online compaction
- Raised the in-memory lfc1 ceilings from 4096 nodes/64 MiB/64 KiB to
  **8192 nodes/256 MiB/256 KiB**; the builder and `lfc1ck.py` use the same
  limits.
- Added a compaction fallback to `lfc1_sync`: when fragmented gaps cannot
  satisfy a dirty write, every live extent is repacked into one contiguous
  run through the data redo record before the superblock commit.
- `make capacity-test` now creates 2000 files (82 KiB directory blob), a
  12 MiB file, rewrites it repeatedly with stable free space, then fragments a
  40x1 MiB volume by deleting every other file and requires a 12 MiB write to
  trigger compaction successfully.

## 2026-12-03 — multi-user accounts and login isolation
- Added `/etc/passwd` and `/etc/shadow` parsing with SHA-256 password
  verification, `login`/`logout`/`id`/`whoami`, per-session uid/gid and
  home-directory selection. The shell enforces owner/group/other bits for
  read, write, create, rename, unlink and directory traversal.
- Added `chmod`/`chown` to the filesystem operation table. lfc1 and ext4
  persist mode/uid/gid; new files inherit the session identity. FAT and NTFS
  explicitly do not provide POSIX ownership.
- `make account-test` builds a two-user lfc1 image with 0700 homes and 0600
  files, checks wrong-password rejection, verifies both users' own files, and
  requires cross-user `cat`, `ls` and `write` to be denied. A file created by
  alice is checked afterwards for `uid=1000`.

## 2026-12-03 — userland UDP sockets and musl getaddrinfo
- Added a UDP socket table with `bind`, `connect`, `sendto`, `recvfrom` and
  `recvmsg`, plus a minimal `poll`/`ppoll`. The native ABI grew 6-argument
  syscalls for `sendto`/`recvfrom`; the Linux personality maps the same calls
  for musl, including `SOCK_DGRAM|SOCK_NONBLOCK` and `MSG_NOSIGNAL`.
- `make net-test` now runs a native UDP client beside the TCP client, and
  `make linux-test` runs `musl getaddrinfo` over DNS plus a raw UDP exchange.
- Fixed the BIOS stage-2 page tables: they moved from `0x90000` (inside a
  ramdisk larger than 192 KiB) to `0x2000..0x4FFF`, and the ramdisk limit is
  now `0x3F000` so it stays below the EBDA.

## 2026-12-03 — DHCP client and DNS resolver
- The IPv4 stack gained an internal UDP receive path, a DHCP
  DISCOVER/OFFER/REQUEST/ACK client and an A-record DNS resolver. `net dhcp`
  applies the lease, mask, gateway, DNS server and lease time; `net dns`,
  `net resolve` and host-name `net ping` use the resolver.
- `make net-test` now requires a QEMU lease before running the existing
  userland TCP exchange. Host tests cover DHCP option parsing and DNS query
  building/answer parsing with compressed names.

## 2026-12-02 — stack ASLR and PIE validation
- The initial user stack top is randomized per process over a 16 MiB window;
  the growable-stack guard and Linux brk limit are now per-process.
- Static-pie and dynamic-pie images remain the supported ELF shape; a new
  `musl_stack.elf` fixture prints its stack address and `pie=1`.
- `make linux-test` runs the fixture twice and requires two distinct stack
  addresses, in addition to the existing PIE/dynamic/exec/pthread checks.

## 2026-12-02 — signed A/B update slots
- The x86_64 UEFI loader verifies RSA-2048/SHA-256 signatures for A/B slot
  kernels and ramdisks. `BOOTCTL` selects A or B; an invalid active slot falls
  back to the other and prints `UEFI: rollback slot B`.
- `tools/mkupdate.py` creates a signed slot payload from a kernel, ramdisk and
  private key. Test-only key: `tools/update-test-key.pem`; replace it for
  production. The public modulus is generated into
  `src/uefi/update_pubkey.h` by `tools/gen_update_pubkey.py`.
- `make update-test` builds a 16 MiB ESP with a corrupted A slot and a valid B
  slot, boots it under OVMF and requires the rollback message plus the shell.
  The loader can be signed with the production Secure Boot key via
  `make sign-loader`; tagged and nightly CI builds sign when the `SB_KEY` and
  `SB_CERT` repository secrets are configured, otherwise media remain
  unsigned.

## 2026-12-02 — filesystem permissions and timestamps
- lfc1 v5 directory entries carry POSIX mode, uid, gid and mtime. The builder
  reads a `.lfc1-meta.json` manifest; writable v4 images upgrade on mount.
  Writes/truncates refresh mtime.
- ext4 inode mode/uid/gid/mtime are loaded, exposed through stat, and refreshed
  by writes/truncates.
- The Linux persona has per-process uid/gid, `setuid`/`setgid`, permission
  checks in `openat`, metadata in `stat`/`fstat`, and a `musl_perm` QEMU test
  that drops to uid 1000 and proves a root-owned write is denied while a
  user-owned write and mtime update succeed.

## 2026-12-02 — static Linux userspace
- Added a ring-3 Linux static ELF path (`linux_user.c`): ET_DYN static-pie and
  in-window ET_EXEC loading, a Linux initial stack/auxv, the `syscall`
  instruction entry, FS-based TLS (`arch_prctl`), copy-in/out syscalls,
  anonymous mmap/mprotect/munmap, brk, clock/getrandom/ioctl and exit.
- Enabled SSE2 on every CPU; when CPUID reports AVX, enable `XCR0=7` and save
  832 bytes of x87/SSE/AVX state per context with `XSAVE`/`XRSTOR`, falling
  back to `FXSAVE`/`FXRSTOR`. Real x86_64 libc code uses XMM/YMM even though
  the kernel is built `-mgeneral-regs-only`.
- Implemented `clone(CLONE_VM)` threads sharing one process address space
  with per-thread TLS and TID. `futex` is a bounded cooperative poll for now.
- Added file-backed Linux syscalls (`openat`/`open`, `read`, `close`,
  `lseek`, `fstat`/`newfstatat`, `stat`/`lstat`, `access`, file-backed
  `mmap` with offsets) and `execve` for static ELFs, including argv/envp.
- Added `PT_INTERP` loading: the interpreter (musl libc) is mapped at
  `FPROC_INTERP_BASE`, `AT_BASE` is set, and the main image's
  `AT_PHDR`/`AT_ENTRY` are preserved. `linux-test` mounts an lfc1 disk with
  `/lib/ld-musl-x86_64.so.1` and runs a real dynamically linked musl binary.
- Honored fixed file mappings with page-range replacement so musl can load
  `/lib/libfoo.so`; `linux-test` now verifies a shared-library program
  (`shared=42`) in addition to the dynamic hello.
- Added `tools/musl_exec.c`, the dynamic fixture/libc, and raised the BIOS
  kernel limit to 0x50000 bytes; the stage-2 ramdisk still starts at 0x60000.
- `make linux-test` runs baseline static-pie fixtures built from
  `tools/musl_hello.c`, `tools/musl_exec.c` and `tools/musl_pthread.c` with
  stock `musl-gcc -static-pie` and verifies TLS/malloc, file-backed reads and
  mmap, execve with argv, and pthread create/join in QEMU.
  `make linux-fixtures` regenerates them; CI does not need a musl
  cross-toolchain.

## 2026-12-02 — lfc1 capacity
- Raised the in-memory lfc1 limits from 512 nodes/8 MiB to 4096 nodes/64 MiB
  of file data. The per-file extent limit remains volume-derived and is still
  enforced by `mklfc1.py` and `lfc1ck.py`.
- `make capacity-test` builds a 32 MiB image with two 5 MiB files and verifies
  a full read-back through the host disk manager.

## 2026-12-02 — installer and UEFI recovery
- The UEFI loader verifies an FNV-1a manifest (`KERNEL.CRC`, `RAMDISK.CRC`)
  before boot and falls back to `KERNEL.BAK`/`KBAK.CRC` plus
  `RAMDISK.BAK`/`RBAK.CRC` when the primary pair is missing or damaged. It
  prints `UEFI: recovery kernel` and continues to the shell.
- `tools/mkesp.py` emits the manifests automatically. `make recovery-test`
  builds an ESP with no primary kernel and boots the backup through OVMF.
- Added `tools/install_usb.py`: refuses mounted/root block devices, keeps an
  optional boot-area backup, writes the hybrid image and flushes it.
  `make install-test` exercises dry-run, write and backup against a file.

## 2026-12-02 — networking and FAT32
- Added PCI configuration-space discovery and a polled AMD PCnet-PCI NIC
  driver. The core stack implements Ethernet, ARP, IPv4, ICMP echo and a TCP
  client with retransmission and timeouts.
- Added the `net` shell command (`info`, `config`, `arp`, `ping`, `test`) and
  native `socket`/`connect`/`send`/`recv` syscalls. Socket descriptors share
  the existing open-file table, so `read`/`write`/`close`/`dup` work normally.
- Added `src/user/net.c`, a ring-3 TCP client run with `netuser`. `make
  net-test` boots a BIOS image with a QEMU PCnet, runs the user client,
  connects to a host loopback server, sends `finte-hello`, receives
  `hello-from-host` and checks both logs.
- User stacks grow on demand from four to 64 pages; a fault below the 256 KiB
  stack region is fatal, providing a hard guard. `stacktest` touches a 48 KiB
  frame, and the BIOS/UEFI CLI boot tests require `stack grow: OK`.
- Each process randomizes its first anonymous mapping base within a 4 MiB
  window. `aslrtest` runs two processes and the CLI boot tests require two
  distinct `aslr:` addresses. Stack ASLR/PIE is not implemented.
- Added a writable FAT32 driver: 8.3 short names, both FAT copies, FSInfo,
  cluster chains, directories, create/write/truncate/unlink and same-directory
  rename. `make fat-test` validates the image with `fsck.fat -n`.

## 2026-12-02 — writable ext4
- ext4 create, write, truncate, unlink, rename and mkdir allocate inodes and
  blocks from the on-disk bitmaps and update group descriptor and superblock
  free counts.
- Writes use inline extents (up to four runs), linear directory insertion and
  the `metadata_csum` checksums for superblocks, group descriptors, bitmaps,
  inodes and directory tails. Volumes without checksums are accepted.
- A volume whose jbd2 journal needs recovery mounts read-only. The kernel does
  not write the journal, so an interrupted write can require e2fsck; completed
  writes leave a consistent volume.
- Added `make ext4-write-test`, which creates, appends, overwrites, renames,
  truncates and unlinks files, then runs `e2fsck -fn`; it also checks a
  non-checksummed volume and that a dirty journal refuses writes.

## 2026-12-02 — incremental lfc1
- lfc1 v4 builds a sorted free-space list at mount. Sync allocates new extents
  only for dirty files and the directory blobs above them, so untouched files
  keep their extents and write amplification drops from the whole tree to the
  changed set.
- Old extents are released after the superblock commit and reused by later
  syncs. A rewrite needs a free run for the new extent plus room for the old
  copy until the commit; allocation failure leaves the previous tree intact.
- Removed the whole-tree compaction fallback and the append cursor. `next_free`
  is now the live high-water mark, `free_sectors` is the actual free count, and
  `lfc1ck.py` validates both.
- `make journal-test` now rewrites a 1 MiB file twelve times with constant free
  space, then checks that twenty small writes do not move the untouched file.

## 2026-12-02 — lfc1 data journal and online compaction
- lfc1 v3 writes every extent through a checksummed data redo record: journal,
  flush, checkpoint, flush. Mount replays a record that is ahead of the
  superblock and repairs a lost checkpoint when the target checksum does not
  match.
- Sync now compacts online. When the append area is full, the complete tree is
  rewritten into the dead space below the live tree, so a volume can be
  rewritten indefinitely instead of filling up. The builder records a
  per-volume extent limit so a replacement always has room.
- Added block-cache flushes to the host image backend, ATA PIO, AHCI, NVMe,
  xHCI BOT and virtio-mmio. The journal commit and checkpoint ordering use
  them instead of assuming write ordering.
- `mklfc1.py` emits v3 images and reserves the data journal; `lfc1ck.py`
  validates the extent limit, journal bounds and redo target. The host CLI
  gained `put` for large test files.
- `make journal-test` now also runs data replay, torn-record rejection and a
  12 MiB rewrite loop over an 8 MiB volume.

## 2026-11-22 — shared process layer
- Moved ELF loading, user copy, syscall dispatch, fault policy, fd tables,
  mmap, fork, exec, signals and the user demos into `src/core/process.c`.
- x86_64 and arm64 now keep only page-table, root-switch, trap-frame and
  user-entry backends.
- Address spaces are refcounted and Flow-owned; flow death releases page tables
  even when `proc_destroy()` is omitted.
- Added arm64 ASID allocation/invalidation and RX/RW-NX user mappings on both
  architectures.
- Added the x86_64 `abi-test` and extended the arm64 boot tests with the shared
  process ABI suite, including a capability service registry and fixed-address
  ET_DYN shared-object loading.
- Added blocking `waitpid` with child status and reaping. The first activation
  of a user Flow now installs its address-space root before the switch, so
  `hal_ctx_switch` binds the TSS stack and CR3 on the first entry instead of
  leaving the flow on the previous stack.
- Fork is copy-on-write: owned pages are shared read-only, a per-page registry
  counts mapping spaces, and the first write copies (or upgrades the last owner
  in place). Write faults are resolved in the x86 page-fault return path and
  the arm64 data-abort path; kernel user-copy paths COW before writing.
- Added file-backed private `mmap`: the kernel reads the fd's bytes into private
  pages, so writes to the mapping never modify the underlying file. The new
  `filemap.elf` checks the mapped contents, a private write and an unchanged
  fd read.
- Extended the signal layer: per-process masks via `sigprocmask`, pending
  signals delivered on unblock, SIGUSR1/2/SIGCHLD handlers, SIGCHLD queued on
  child exit, and default terminate actions for SIGTERM/SIGINT/SIGSEGV. The
  new `sigset.elf` checks masks, two blocked signals, SIGCHLD and the default
  actions.
- Added basic SIGSTOP/SIGCONT job control: a stopped Flow parks as an
  indefinite sleeper, SIGCONT wakes it, and `waitpid` reports stops with
  WUNTRACED and continues with WCONTINUED. Exit status is now POSIX-encoded as
  `(code & 0xFF) << 8`; `job.elf` covers stop, continue and the SIGTERM exit.
- Added process groups: each process has a `pgid`, `setpgid`/`getpgrp` manage
  it, `kill(-pgid)` targets every member, `waitpid(-pgid)` selects children in
  a group, and group SIGSTOP/SIGCONT/SIGTERM drive the whole job. `waitpid`
  now rescans all matching children per event, so one stopped child no longer
  hides another. The new `pgroup.elf` covers group membership, group stop,
  continue, terminate and statuses; the shared ABI line reports `pgroup=OK`.
- Added SIGALRM signal timers: `alarm(2)`, `getitimer(2)` and `setitimer(2)`
  provide one-shot and repeating ITIMER_REAL timers. Expiry is detected in the
  timer IRQ and again on the syscall return path, so delivery does not depend
  on interrupts being unmasked while the scheduler idles. The new `alarm.elf`
  checks remaining-time reporting, cancel, one-shot delivery, a repeating
  200 ms timer, `getitimer` and the default SIGALRM exit status; the shared ABI
  line reports `alarm=OK`.
- Replaced the fixed 16-entry fd array with a dynamic descriptor table (up to
  256 slots) backed by refcounted open-file descriptions. `dup`, `dup2` and
  `fcntl(F_DUPFD)` share descriptions and offsets; `fcntl` also exposes
  `FD_CLOEXEC` and the descriptor flags. Fork clones descriptors onto the same
  descriptions, exec preserves every descriptor except `FD_CLOEXEC`, and close
  drops one reference before the file handle is released. The new `fdtab.elf`
  covers growth past 16 slots, shared offsets, exact and minimum dup targets,
  fork and fork+exec inheritance and close isolation; the shared ABI line
  reports `fdtab=OK`.
- Decoupled file descriptors from capability slots: a descriptor now reads and
  writes through its open-file description's kernel file handle using
  offset-based read/write helpers, so neither `open` nor `dup` spends one of
  the flow's 32 capability slots. `FINTE_MAX_FILES` grows to 256. The ABI
  harness now mounts the lfc1 test disk, and `fdtab.elf` creates and opens 80
  independent disk files (`[fdtab] disk=OK`), beyond both the old 32-slot cap
  limit and the old 64-file table.
- Added ITIMER_VIRTUAL and ITIMER_PROF. The timer IRQ charges 10 ms to the
  current process, with virtual time only when the interrupted context is user
  mode and prof time in both user and kernel. Expiry raises SIGVTALRM/SIGPROF,
  reloads the interval or disarms, and the timer IRQ now delivers pending
  signals immediately so a CPU-bound loop is interrupted without syscalls.
  `cputimer.elf` checks CPU-vs-wall semantics, a pure spin loop, repeated
  intervals and invalid selectors; the ABI line reports `cputime=OK`.
- Added demand paging and swap. `mmap` and `mmap_file` now reserve mappings
  without allocating physical pages; user faults fill anonymous pages with
  zero, load file-backed pages from the open description, or restore a page
  from a swap slot. `mincore` reports residency, `MADV_PAGEOUT` writes resident
  pages to a raw block swap device and invalidates their PTEs, and swapped
  pages are reference-counted so fork children can share the slot. `swapon`
  uses a dedicated raw block device; the QEMU tests attach `build/swap.img` as
  `hd1`. `vm.elf` checks lazy residency, 16-page pageout/fault-in with intact
  patterns, private file mappings across pageout and swapoff; the ABI line
  reports `vm=OK`.
- Added the `hwtest` shell command and
  `docs/hardware-validation.md`. `hwtest` runs the 147 core checks, the
  four-process demo, `init.elf` and a CPU/disk/mount report, then prints
  `[hw] PASS`; the CLI boot test now executes it. The actual physical-laptop
  run remains a manual step and is recorded as pending in the results table.
- Recorded a VMware Workstation UEFI run from `Finte-UEFI.vmx`: `[hw] PASS`
  with the 147 checks, procs demo and `init.elf` at 2 vCPUs. The bare-metal
  x86_64 row remains pending.
- Physical x86_64 `hwtest` passed on real hardware, completing the x86_64
  hardware-validation row. Arm64 physical boot still needs DTB/ACPI platform
  discovery.
- Added a polled x86_64 NVMe driver: PCI class `01:08:02` discovery, admin
  and I/O queues, Identify Controller/Namespace, 4 KiB PRP transfers and HAL
  block registration. QEMU UEFI mounts lfc1 from an NVMe namespace and verifies
  file read and write (`make nvme-test`); CI installs OVMF and runs it.
- Added a polled xHCI controller, boot HID keyboard and bulk-only USB mass
  storage. USB storage registers through `hal_blk_*`; `usb-kbd` input is polled
  by the shell. The QEMU test types `uname` through the emulated keyboard and
  mounts/reads/writes lfc1 over `usb-storage` (`make xhci-test`, CI). Current
  scope is the USB2 port set, boot keyboard reports and BOT/SCSI; hubs and
  SuperSpeed companion descriptors are not handled.
- Added an lfc1 write-ahead superblock journal. lfc1 reserves a four-sector tail
  region with two 1 KiB records; sync writes tree/data, commits a checksummed
  record with the new superblock, then updates sector 0. Mount replays the
  newest valid record if it is ahead of the superblock and ignores stale or
  torn records. `make journal-test` simulates a crash between commit and
  superblock write, verifies replay, then corrupts the record and verifies the
  old tree is used.
- NVMe details: UEFI only, namespace 1, 512-byte logical blocks, one polled I/O
  queue and 4 KiB PRP transfers. The QEMU test and CI run mount, read, write and
  sync lfc1 over the NVMe namespace.
- Fixed the CI boot by pinning x86 builds to `-march=x86-64`; the runner's
  compiler emitted BMI2 `shlx`, which the `qemu64` guest rejects. The ABI
  harness boots the BIOS floppy image and reports boot milestones on COM1.
- Host suite is now 24 tests, including address-space refcount/lifetime and
  RX/RW-NX checks.

## 2026-11-22 — 0.0.2
- Version bumped to 0.0.2.
- Shared PMM now backs flow stacks and process page tables, with a host
  churn/fragmentation test and stable-free teardown checks.
- arm64 EL0 user mode: per-process L0/L1/L2/L3 tables, TTBR0 switching,
  `svc #0` syscalls, user-fault kill, embedded initrd, `init.elf` and the
  four-process `procs` demo.
- arm64 virtio-mmio block driver (legacy v1 and modern v2) with direct and
  AAVMF lfc1/ext4/NTFS tests.
- CTR_EL0-based arm64 D-cache clean/I-cache invalidation for MMU tables and AP
  startup; the UEFI loader uses the same line sizes.
- Fixed x86 flow-stack PMM accounting, shell file-buffer frees and the POST
  probe page leak.
- Host suite is now 23 tests; arm64 user mode and disk checks run in CI.

## 2026-11-22 — Boot Protocol v1
- One validated `fboot_info` structure for x86 BIOS, x86 UEFI and arm64 UEFI.
- BIOS E820 memory map and ramdisk module; UEFI memory map, ACPI/DTB, modules
  and GOP framebuffer.
- Both UEFI loaders call `ExitBootServices`; the kernel no longer uses firmware
  Block I/O, ConIn or the firmware IDT.
- Host boot-protocol validation test; suite is now 21 tests.
- x86 UEFI input is serial/PS/2; USB HID needs a native driver.

## 2026-11-22 — first-stage Flow/Thread split
- Added `fthread_t`; each Flow owns one primary Thread.
- Scheduler queues, sleep/throttle lists, channel wait lists and migration now
  operate on Threads.
- Fuel, capabilities, Channels, Arenas and persona remain on the Flow.
- Added the `flow/thread split` host test; suite is now 20 tests.
- User-visible Threads and Parallel Flows remain deferred.

## 2026-11-22 — FNKA contract set
- Added `docs/fnka/`: Flow, Thread, Capability, Fuel, Channel, Arena, kernel,
  driver, architecture and security contracts.
- Each contract has an explicit Implemented/Partial/Proposed/Open status.
- Documented current gaps: Flow/Thread merge, disabled work stealing, x86 UEFI
  firmware dependency, arm64 missing MMU/GIC/SMP/user mode.

## 2026-11-21 — ISO/IMG release media
- `make images` builds x86_64 and arm64 `.iso` and `.img` files.
- x86_64 images are BIOS/UEFI hybrid; arm64 images are UEFI/MBR/FAT16.
- x86_64 ISO is BIOS + UEFI; arm64 ISO/IMG boot through AAVMF.
- Added a minimal AArch64 UEFI loader (`BOOTAA64.EFI`).
- Releases and nightlies now publish all four images plus `finte.exe`.

## 2026-11-21 — nightly prereleases
- Nightly run at 22:00 Asia/Shanghai when `main` has new commits.
- Version `Nightly-MMDD-<commit>`; published as a prerelease with images and exe.

## 2026-11-21 — 0.0.1
- Version bumped to 0.0.1.

## 2026-11-21 — per-CPU scheduling
- Per-CPU run-queue locks, loops, work stealing and migration API.
- Per-CPU GDT/TSS lets user flows run on APs.
- Per-CPU page/stack caches and node/flow allocation hints.
- Global core object lock remains for the next stage.

## 2026-11-21 — portable HAL and arm64
- HAL is platform-neutral: console, time, IRQ, contexts, pages, block I/O.
- Added QEMU `virt` arm64 backend and `make arm64-test`.
- arm64 runs the same 147 core checks; Linux persona remains x86_64.

## 2026-11-21 — memory isolation
- User copy-in/out walks page tables and checks write rights.
- Page-scoped arena caps reserve slices; `procs` maps one page per service.
- Exited user processes return all pages; heap stays flat across runs.
- Releases run only for pushed tags.

## 2026-11-21 — table-driven modules
- Shell dispatch, completion and help share one command table.
- Syscall, verb, node-release and input key maps are table-driven.
- One ANSI parser serves VGA, GOP and scrollback; host tests now 19.
- Version follows git: `0.0.x-<short commit>`.
- Tag-triggered image and Windows build releases.

## 2026-11-21 — 3-strike watchdog
- Panic and power off after three abnormal events.

## 2026-11-21 — user processes
- Private address spaces, IPC/shared memory, time and timer preemption.

## 2026-11-21 — console polish
- Boot logo, visible shutdown stages, compact help and scrollback.

## 2026-11-21 — color and CAS
- ANSI color consoles and exact-rational polynomial CAS.

## 2026-11-17 — SMP and performance
- Up to 8 CPUs plus startup and I/O fast paths.

## 2026-11-17 — filesystems and ring 3
- Writable lfc1, NTFS/ext4 reads, timer preemption, firmware NVMe/USB.

## 2026-11-16 — base
- Own BIOS and UEFI boot, 147 core checks, shell and Linux syscall persona.
