# Architecture implementation status

- **Baseline assessment:** [assessment-and-plan.md](assessment-and-plan.md)
- **Status date:** 2026-12-16
- **Scope:** Implementation passes following the P0 security/lifecycle
  hardening and Phase 1/2 correctness work, covering the **Phase 3 Flow
  Execution Model** (T3.1/T3.2), **Phase 4 T4.1-T4.4** user-space
  init/service supervisor, filesystem service, driver host/device manager and
  IPC endpoint/discovery improvements, and **Phase 5 T5.1-T5.2** native
  ABI v1.0/SDK stabilization, compatibility-runtime isolation, **T5.3**
  arm64 platform discovery/GICv3/SMMUv3 work, bounded arm64 SMMUv3/PCIe DMA
  enforcement, ACPI MCFG/DSDT/IORT PCIe discovery, multi-SMMU/wider-SID
  geometry, dynamic 39-bit stage-2 tables, domain teardown, wired SPI
  event/PRI/SYNC/GERROR interrupt discovery, shared-line/GERROR handling and
  dual live dynamic-SMMU probe, writable user-space filesystem-service
  delegation (scoped `/tmp` ramfs namespace, write/rename/unlink RPCs),
  per-Thread TLS base/signal state (masks, Linux-compat altstacks, saved signal
  frames), private per-Thread capability tables copied from creators with
  Thread-local FS bindings and capability restriction masks, Linux
  `clone(CLONE_VM)` threads migrated onto native sibling Threads in one
  Parallel Flow, the 101-syscall cross-architecture native conformance matrix,
  a spinlock lock-order dependency checker and deterministic 4-CPU SMP stress
  stage (`arm64 smp stress`, `[hw] smp stress`),
  policy-composed mount namespace views and FS-service routing of legacy path
  callers, and **T5.4** governance
  ADRs/documentation consistency gate/CI test-layer
  mapping. Unsupported architecture-specific behavior, live concurrent
  multi-SMMU/>4 GiB/wider-SID/MSI validation, physical arm64 qualification
  and partial user-ABI exposure remain documented as limits.

## Implemented in this pass — Fresco Grand Prix (Finter + Fresco racing game)

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Racing game | Added the playable 3-lap full-colour **Fresco Grand Prix** for Finte UEFI GOP: `examples/racing/race.finter` (title/race/finish loop, release-aware input decoding, fixed-point car physics, AI cars, lap/best timing, ranking, `P` auto-demo autopilot) and Finter's built-in graphics/track runtime `src/user/lib/finter_gfx.c` inside `libfinte.a` (Fresco 3D track/cars/scenery/shadows/sky rendering at 24-bit colour, 2D HUD/minimap/title/finish overlays). The game is pure Finter with no bridge source/object; `race.elf` links only `libfinte.a`. The startup probe selects 256x160 detailed HUD on accelerated machines (WHPX/KVM) and a compact 160x100 layout on emulated TCG; rendering uses flat unlit ground/road, baked car-face shading, single-tile sequential rendering and a static GOP blit bounce buffer. Added `make race-image`, hybrid UEFI `build/finte-race.img`, and dedicated `boot-race` image path in x86 `kmain.c`. | `examples/racing/race.finter`, `src/user/lib/finter_gfx.c`, `examples/racing/README.md`, `examples/racing/run.ps1`, `examples/racing/run.sh`, `Makefile`, `src/arch/x86_64/kmain.c` | QEMU UEFI screen dumps (1280x800) show title, race scene/HUD/minimap and 3-lap autopilot finish on all four circuits: Sunset `TIME 0:45.24 BEST 0:13.64 POS 2/4`, Harbor `0:42.92/0:13.40 POS 2/4`, Alpine `0:46.12/0:13.80 POS 2/4`, Canyon `0:42.40/0:12.72 POS 3/4`; QMP down/up input checks cover Enter, held W/D, coast, arrow steering, S brake, R restart, P auto, track cycling and instant Q quit (`[race] complete`, `[boot] race finished`, rc 33); WHPX selects 256x160 (probe ~8.2 ms, ~9 ms/frame). `build/race.elf` 80,704 bytes, `build/initrd-race.bin` 90,388 bytes. |
| Complex tracks and smarter AI | Added four selectable circuits built from closed straight/arc segment lists sampled into 256-point arc-length tables with curvature, smoothed racing-line lane and braking-limited corner speed profiles: **Sunset Circuit** (14-corner sweepers + chicane), **Harbor GP** (90-degree street corners + chicane), **Alpine Twist** (esses + 140-degree hairpin) and **Canyon Run** (sweepers + 125-degree carousel). Each circuit has its own half-width, palette, scenery clearance, tangent-aligned start/finish arch and bounds-fitted minimap; title A/D or arrows cycles circuits. Fixed AI lane units (now on-road cm offsets) and upgraded AI/autopilot with corner speed budgeting, racing-line following, lane smoothing, overtaking shifts, side-by-side `side_guard`, 82/88/94% pace tiers and pure-pursuit lookahead with traffic avoidance. Built-in `track_*` queries expose count, selection, start pose, half-width, base speed, packed progress/lateral, racing line, corner limit and coordinates. | `src/user/lib/finter_gfx.c`, `examples/racing/race.finter`, `examples/racing/README.md` | All four circuits rendered and completed by the autopilot in Windows QEMU UEFI WHPX tests; compact TCG title/HUD layouts verified; A/D and arrow track selection verified; `make docs-check` OK, `make test` 32 passed; existing `abi-test`/`qemu-test`/`qemu-uefi-test`/`arm64-test`/`fresco-host-test` gates remain passing. |
| Finter arrays, imports, built-ins and runtime | Upgraded Finter (`tools/finterc.py`): recursive `import "file.finter"` modules, 1-D arrays (`[..]`, `array(n,fill)`, indexed read/write, `len`), built-in math (`abs/min/max/clamp`), shorthand `elif`, compound assignment (`+= -= *= /= %=`), `++`/`--`, ternary `?:`, numeric `for ... to ... [by]`, `for v in array`, `break`/`continue`, `swap`, `assert`, `exit`, and compile-time built-in runtime calls (`gfx_*`, `track_*`) implemented by `src/user/lib/finter_gfx.c` in `libfinte.a` with no `native fn` declarations or bridge objects. Existing integer native FFI (`native fn`, `--link-obj`/`--link-lib`) is retained for external C. Demo extended with `demo_lib.finter` import and array/math/shorthand/loop checks. | `tools/finterc.py`, `docs/finter.md`, `src/user/lib/finter_gfx.c`, `Makefile`, `examples/finter/demo.finter`, `examples/finter/demo_lib.finter` | `make finter` builds both demo ELFs; `make abi-test` `finter=OK`/`abi: PASS`; `make arm64-test` `[finter] OK`/`finter=OK`/`arm64 abi: PASS`; `make race-image` pure-Finter race builds and runs in compact TCG QEMU; `make docs-check` OK; native initrd 195,884 bytes (<192 KiB). |
| Finte console, input and GOP graphics I/O | Added additive console `FCNTL` commands `100..103` (`CONSOLE_BEGIN`/`BLIT`/`END`/`POLL`, text cells/raw poll), `104` (`CONSOLE_POLL_EVENT`, release-aware key events), and `110..113` (`CONSOLE_GFX_INFO`/`BEGIN`/`BLIT`/`END`) gated by existing console capability checks. Implemented x86 VGA/GOP text-cell blit, release-aware PS/2/input event polling, and UEFI GOP framebuffer blit (`fb_gfx_info`/`fb_gfx_blit`, aspect-preserving nearest upscale of the header-prefixed RGBA8 frame, max 256x160). Host/arm64 provide stubs. No new syscall numbers. | `src/core/process.c`, `src/include/finte/process.h`, `src/include/finte/hal.h`, `src/arch/x86_64/hal_x86.c`, `src/arch/x86_64/fb.c`, `src/arch/x86_64/fb.h`, `src/arch/x86_64/input.c`, `src/arch/x86_64/input.h`, `src/arch/arm64/hal_arm64.c`, `src/host/hal_host.c` | Full-colour title/race/finish frames rendered via UEFI GOP blit; held/released keys behave correctly via console event poll; `make abi-test` PASS (`fresco=OK`), `make qemu-test` PASS, `make qemu-uefi-test` PASS, `make arm64-test` PASS. |
| Memory limits and allocator | Raised process mapping limits for full-colour Fresco targets/plans (`FPROC_MAX_PAGES 2048`, `FPROC_MAX_MAPS 64`, `FPROC_MAX_MAP_PAGES 128`) and updated limits docs. Fixed native `malloc` (`src/user/lib/stdlib.c`) to a best-fit free list with block splitting, adjacent-block coalescing and in-place `realloc` growth/shrink, eliminating per-frame mapping-slot exhaustion/truncated HUD during repeated Fresco plan rebuilds; reduced Fresco `plan_add_tri` initial capacity to 4. | `src/include/finte/process.h`, `src/user/lib/stdlib.c`, `src/user/lib/fresco.c`, `README.md`, `docs/userlib.md`, `docs/sdk.md`, `docs/fnka/**` | 256x160 UEFI race HUD/minimap renders complete after many frames; `make test` 32 passed; `make abi-test`/`make qemu-test`/`make arm64-test` pass (`arm64` timeout raised to 90 s for loaded TCG hosts). |
| Launch scripts and documentation | Updated `examples/racing/run.ps1`/`run.sh` to UEFI/OVMF q35+pflash launch with firmware discovery, staged writable variable store, WHPX/KVM auto-detect and TCG fallback; documented full-colour game, controls, focus note, 100..113 console commands, allocator behavior and mapping limits in README, status/UPDATE, Finter/Fresco/userlib/SDK/FNKA docs. | `examples/racing/run.ps1`, `examples/racing/run.sh`, `examples/racing/README.md`, `docs/fresco.md`, `docs/UPDATE.md`, `docs/architecture/implementation-status.md`, `README.md`, `docs/userlib.md`, `docs/sdk.md` | `make docs-check` OK; Windows QEMU UEFI boot verified with bundled edk2 firmware (TCG and WHPX) and WHPX probe/cache path works. |

## Implemented in this pass — Fresco tile-parallel 2D/3D rendering engine

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Fresco engine and API | Added the standalone **Fresco** software rendering engine: immutable command buffer with complete pipeline state per packet; 2D clear/rect/sprite/line/circle with transforms, alpha/additive/premultiplied blending and nearest/linear samplers with clamp/repeat/mirror wrap; 3D indexed/non-indexed meshes, model/view-proj matrices, homogeneous 6-plane clipping, perspective-correct interpolation, top-left rasterization, depth test/write/bias, front/back cull, scissor, vertex color/texture/emissive/opacity, unlit/Lambert/Phong shading with ambient + up to 8 directional/point lights, and render-to-texture targets. `fre_render_parallel()` builds one immutable plan and submits disjoint framebuffer tiles to a caller-supplied runner; sequential and tile-parallel color/depth output is deterministic and byte-identical. | `src/user/lib/include/fresco.h`, `src/user/lib/fresco.c` | Host `make fresco-host-test`: 135 checks pass; native x86_64 and arm64 ABI suites report `[fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK ... checksum=0x39463c58` and `[fresco] OK` with identical cross-architecture checksum. |
| Finte integration and FP/SIMD context | Built Fresco into `libfinte.a` for x86_64/arm64 with SSE2 (x86_64) and hardware FP/SIMD (arm64), `-ffp-contract=off` for deterministic math; added arm64 `q0-q31`/`FPCR`/`FPSR` save/restore in `hal_ctx_switch()` and `CPACR_EL1.FPEN` enablement on BSP/APs (x86 already used XSAVE/FXSAVE per Thread). Fixed fresh x86 contexts to initialize architectural FP control state (`FCW=0x037F`, `MXCSR=0x1F80`, `XSTATE_BV=x87|SSE`) and reset MXCSR in `hal_cpu_enable_sse()`, eliminating the all-zero FXSAVE image that left exceptions unmasked and raised `#XM` (vector 19) on an SSE divide under the FXSAVE path. Added native `src/user/fresco.c` (`fresco.elf` in standard initrds) exercising 2D/3D scenes, render-to-texture, FP/SIMD register preservation across Thread yields, default FP control state and a native Thread tile runner; wired it as an ABI stage (`fresco=OK`) and x86 shell command `fresco`; packaged `fresco.h`/docs/libraries in the SDK manifest. | `Makefile`, `src/arch/arm64/context.S`, `src/arch/arm64/hal_arm64.c`, `src/arch/x86_64/hal_x86.c`, `src/user/fresco.c`, `src/core/process.c`, `src/arch/x86_64/shell.c`, `tools/mksdk.py` | `make abi-test`: `[abi] ... thread=OK fresco=OK ...`, `abi: PASS`, `[fresco] OK`; `make arm64-test`: `arm64 abi: PASS`, `[fresco] OK`; `make qemu-test`/`qemu-uefi-test` shell `fresco` prints `[fresco] OK`; shell `fresco` passes under `-cpu qemu64,-avx` (FXSAVE) and `-cpu max` (XSAVE/AVX); x86 kernel 389,920 bytes (<0x60000), native initrd 192,004 bytes (<192 KiB), initrd-linux remains 194,816 bytes; racing game image `build/finte-race.img` boots directly into the Finter+Fresco game (`[boot] starting Finter/Fresco racing game`, QEMU UEFI full-colour autopilot finishes on all four circuits, clean quit). |
| Host/pthread rendering tests and snapshots | Added `tools/fresco_test.c`: 135 assertions covering math, 2D primitives/blends/samplers, 3D lighting/culling/depth order/depth bias/scissor/vertex color/opacity/emissive/non-uniform normal transform, render-to-texture exact mapping and sequential-vs-pthread tile equivalence for tile sizes 7/16/32/64 and 1/2/4 workers; writes `build/fresco_2d.ppm`, `build/fresco_3d.ppm` and `build/fresco_host.ppm`. | `tools/fresco_test.c`, `Makefile`, `.github/workflows/build.yml` | `make fresco-host-test`: `[fresco-host] math=OK 2d=OK 3d=OK rtt=OK parallel=OK snapshot=build/fresco_host.ppm checksum=0xdecb5e2e`, `PASS checks=135`. |
| Documentation and tests | Added `docs/fresco.md`; documented Fresco in userlib/SDK/README/status/UPDATE and made it a docs-gate required document; added CI host test step and QEMU shell checks; full QEMU ABI/arm64/UEFI tests require `fresco=OK`/`[fresco] OK`. | `docs/fresco.md`, `docs/userlib.md`, `docs/sdk.md`, `docs/UPDATE.md`, `README.md`, `tools/check_docs.py`, `tools/qemu_*.sh` | `make docs-check` OK; host test and x86_64/arm64 native suites executed. |

## Implemented in this pass — Finter programming language and AOT compiler

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Finter language and compiler | Added the Finter language (`fn`, `bind`, `when`/`else`, `while`, `repeat`, `say`/`emit`, `return`, expressions, strings, 62-bit integers, booleans, recursion) and `tools/finterc.py`, a pure-Python AOT compiler emitting native ELF64 machine code for x86_64 and arm64 using Finte syscalls (`WRITE_FD` 14/`EXIT` 60). Generated ELFs are static stripped `ET_EXEC` binaries with a generated print runtime and stack calling convention; no interpreter/VM. Added `docs/finter.md` and `examples/finter/{demo,hello,fizzbuzz}.finter`. | `tools/finterc.py`, `docs/finter.md`, `examples/finter/*` | `make finter` produces `build/finter.elf` (5.8 KB x86_64) and `build/arm64/finter.elf`; both recognized as ELF64 static stripped executables. |
| Finte OS integration | Standard x86_64/arm64 initrds include compiled `finter.elf`; `finte_proc_abi_test()` runs it as a stage and reports `finter=OK`; the x86 shell exposes `finter`; `make finter-test` runs ABI/arm64/CLI QEMU tests. Packaged compiler/governance/examples in the SDK manifest under `finter/`. | `Makefile`, `src/core/process.c`, `src/arch/x86_64/shell.c`, `tools/qemu_*.sh`, `tools/mksdk.py` | `make abi-test` / `make arm64-test` log `[finter] compiled and running`, `[finter] OK`, `finter=OK`, `abi: PASS`; `make qemu-test` runs shell `finter` and checks marker. |
| Documentation | Added language/compiler reference, Finter status/update notes, SDK/userlib references and docs-gate requirement. | `docs/finter.md`, `README.md`, `docs/**` | `make docs-check` OK; full regression passed. |

## Implemented in this pass — native user-space synchronization primitives

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Userlib sync primitives | Added `sync.h`/`sync.c` implementing atomic mutex (`trylock`/`lock`/`unlock`), counting semaphore (`wait`/`post`) and sequence-based condition variable (`wait`/`signal`/`broadcast`) using `__atomic` acquire/release operations and cooperative `thread_yield()` (`FINTE_SYS_YIELD`) waits. Added `thread_yield()` to `thread.h`/`thread.c`; SDK packaging picks up the header/library automatically. | `src/user/lib/include/sync.h`, `src/user/lib/sync.c`, `src/user/lib/include/thread.h`, `src/user/lib/thread.c` | Built into both `libfinte.a` archives; `thread.elf` passes on x86_64/arm64. |
| Cross-architecture Thread fixture | Extended `src/user/thread.c` with three mutex-contention workers (serialized increment count), mutex trylock, counting semaphore wait/wake, and two-waiter condition-variable broadcast tests. | `src/user/thread.c` | `make abi-test` / `make arm64-test`: `[thread] OK`, `thread=OK`; full regression passed. |
| Documentation | Documented sync primitives, `thread_yield`, SDK header list and updated Thread/testing/status/UPDATE/README limits. | `docs/**`, `README.md` | `make docs-check` OK; full regression executed. |

## Implemented in this pass — Linux ring-3 descriptor width and syscall edges

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Linux fd width/error validation | Added `lx_fd_valid()` and applied it to `close`, `dup`, `dup2`, `lseek`, `fstat` and `ioctl` so wide 64-bit fd values cannot truncate/alias valid descriptors. `lseek` now translates invalid fd to `EBADF` and invalid whence/negative offset to `EINVAL`; `clock_getres` validates clock IDs (`EINVAL`); `ioctl` rejects invalid fds (`EBADF`). | `src/compat/linux_x86_64.c` | `make test` 32 passed; `make linux-test` `[linux-conform] edge=OK` + `gap-syscalls=8 OK`, all musl/a.out fixtures pass. |
| Linux failure probes | Extended `tools/linux_conform.c` with wide-fd `close`/`dup`/`dup2`/`lseek`/`fstat`, bad `lseek` whence/negative offset, bad `fstat` output pointer, bad `newfstatat` path, null `uname`, invalid `clock_getres` clock/null output, bad `ioctl` fd and bad `gettimeofday` tz pointer checks. | `tools/linux_conform.c`, `tools/qemu_linux_test.sh` | `[linux-conform] edge=OK` printed before `gap-syscalls=8 OK`; QEMU script requires both. |
| Documentation | Updated syscall-matrix, compat/testing/status/UPDATE notes and verification sizes. | `docs/**` | `make docs-check` OK; full regression executed. |

## Implemented in this pass — native syscall rights/flags width validation

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| High-bit rights/flags rejection | Native dispatch now rejects arguments above 32 bits before narrowing for `CHAN_CREATE`, `CHAN_ENDPOINT_CREATE`, `SERVICE_REG`, `CAP_MASK_TYPE`, `FS_OPEN`, `FS_RESOLVE`, `FS_OPEN_CRED` and `DEV_*` (index/rights/count/size fields), preventing high bits from aliasing valid masks/flags/capacities. Extended `conform.elf` edge probes with high-bit `CHAN_CREATE` rights/capacity, `CHAN_ENDPOINT_CREATE` rights and `CAP_MASK_TYPE` mask checks under `[conform] edges=OK`. | `src/core/process.c`, `src/user/conform.c` | `make test` 32 passed; `make abi-test` / `make arm64-test` `[conform] edges=OK`; full regression passed. |
| Documentation | Updated syscall-matrix/status/testing/UPDATE notes and current verification sizes. | `docs/**` | `make docs-check` OK. |

## Implemented in this pass — sustained 64-round SMP stress and native read fault safety

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Sustained 64-round SMP stress | Added `finte_smp_stress_run_sustained()` and `FINTE_SMP_STRESS_SUSTAINED_ROUNDS=64`; repeats the full 4-Flow/8-Thread blocking-channel/arena/cap/page workload across 64 freshly reset rounds, validating aggregate counts (flows=256, workers=512, roundtrips=6144, messages/allocs/caps/pages=12288) and zero lockdep violations per round. Arm64 boot prints `arm64 smp stress sustained: rounds=64 ... lockdep=OK status=OK`; x86 4-CPU `hwtest` prints `[hw] smp sustained=OK rounds=64 ...`; Makefile/QEMU scripts require both single and sustained markers. | `src/include/finte/stress.h`, `src/core/stress.c`, `src/arch/arm64/kmain_arm64.c`, `src/arch/x86_64/shell.c`, `Makefile`, `tools/qemu_test.sh`, `tools/qemu_arm64_platform_test.sh`, `tools/qemu_arm64_uefi_test.sh` | `make arm64-test`: `arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=4 lockdep=OK status=OK`; `make qemu-test`: `[hw] smp sustained=OK rounds=64 ... lockdep=OK`, `[hw] PASS`. |
| Scheduler parking/quiescence and parallel preemption fix | Sustained rounds exposed two SMP races. (1) Teardown: `run_thread()` keeps `cpu->current`/`current_thread` set from entry through terminating/dead/reap/context-destroy/Thread-release cleanup and clears them atomically after `finish_dead()`; `any_running_or_queued()` checks active CPU current pointers; non-owner `sched_loop()` parks (`idle=1`, HLT/WFI) before touching run queues or core state when a batch ends; `finte_run()` waits for every online AP to park after clearing `batch_active`; x86 `hal_cpu_wake()` reads `idle` atomically. (2) Timer preemption: `finte_sched_preempt()` now targets `cpu->current_thread` instead of `f->thread` (the primary Thread), and `finte_sched_preempt_thread()` skips Threads already marked `blocking` for a cooperative block/sleep transition so a timer IRQ cannot corrupt a multi-Thread Parallel Flow. | `src/core/sched.c`, `src/arch/x86_64/smp.c` | Three consecutive 4-CPU x86 `qemu-test` runs pass 64 sustained rounds + `[hw] PASS`; `arm64-test` passes 64 sustained rounds + full ABI; stress/lockdep markers zero violations. |
| Native read fault safety | `fd_read_syscall()` validates the destination user range before reading so a faulting `READ` cannot consume pipe bytes or advance a file offset. Extended `conform.elf` edge probes with `edge_io_fault`: bad `WRITE_FD` pointer rejected, one byte written to a pipe, write end closed, bad-pointer `READ` rejected, then valid `READ` still returns the preserved byte. | `src/core/process.c`, `src/user/conform.c` | `make abi-test` / `make arm64-test`: `[conform] edges=OK`; host `make test` 32 passed. |
| Docs/tests | Updated README, UPDATE, testing/scheduler/status docs and open-gap wording; host test count remains 32, kernel self-check remains 9 sections/435 checks. | `docs/**`, `README.md` | `make docs-check` OK; full suite executed. |

## Implemented in this pass — Linux ring-3 fault and error conformance

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Descriptor/user-range error separation | Added `finte_proc_fd_valid()` and `finte_user_range_ok()` helpers; Linux `read`, `write`, `readv`, `writev`, `pread64` and `pwrite64` now check descriptor validity (`EBADF`) and user buffer/iovec ranges (`EFAULT`) before core I/O, preventing bad-buffer reads from consuming file offsets and returning the wrong error. Legacy 32-bit a.out read/write share the corrected mapping. | `src/include/finte/process.h`, `src/core/process.c`, `src/compat/linux_x86_64.c` | `make test` 32 passed; `make linux-test` `[linux-conform] edge=OK` and all existing Linux fixtures pass. |
| Linux fcntl/edge semantics | `fcntl` validates the fd first, returns `EINVAL` for unknown commands and negative `F_DUPFD` arguments, and translates core access bits to Linux `O_RDONLY`/`O_WRONLY`/`O_RDWR` on `F_GETFL`. `tools/linux_conform.c` adds failure-injection checks for `EFAULT` buffers/iovecs, negative pread/pwrite offsets, `dup2(fd,fd)`, `openat` bad path, `gettimeofday(0,0)`, `getrandom` bad buffer and invalid `clock_gettime`. Prints `[linux-conform] edge=OK`; `tools/qemu_linux_test.sh` requires both edge and gap markers. | `src/compat/linux_x86_64.c`, `tools/linux_conform.c`, `tools/qemu_linux_test.sh` | `make linux-test`: `[linux-conform] edge=OK` + `[linux-conform] gap-syscalls=8 OK`, `Linux musl test: OK`. |
| Documentation | Documented Linux failure/error probes and updated status/testing/compat/syscall-matrix/README text. | `docs/**`, `README.md` | `make docs-check` OK. |

## Implemented in this pass — native syscall semantic edge hardening

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Capability-index width validation | Native syscall dispatcher now rejects capability arguments at or above `FINTE_MAX_CAPS` before narrowing to `uint16_t` for `SERVICE_REG`, `IPC_SEND`/`IPC_SEND_TAG`/`IPC_SEND_CAP`, `IPC_RECV`/`IPC_RECV_TAG`/`IPC_RECV_CAP`, `CHAN_INFO`, `CHAN_CLOSE`, `FS_NS_ROOT`, `FS_OPEN`/`FS_STAT`/`FS_RENAME`/`FS_UNLINK`/`FS_RESOLVE`/`FS_OPEN_CRED`, `DEV_*` and `ARENA_MAP`; wide values cannot wrap/alias a valid slot. | `src/core/process.c` | Host 32 tests; x86_64 `abi-test` and arm64 `arm64-test` edge probes; `[conform] edges=OK`. |
| IPC receive capability cleanup | `IPC_RECV` drops every unexpected attached capability on data-only receives (`a2 != 0`), drops extras on legacy cap-only receives and drops all received caps when user-copy fails, preventing capability-table exhaustion/leak across repeated cap messages. | `src/core/process.c`, `src/user/conform.c` | `conform.elf` runs 40 cap-message send/data-only-receive cycles and checks no slot exhaustion on both architectures. |
| Semantic edge probes and script gates | `src/user/conform.c` now runs semantic edge probes before the matrix pass: wide capability-index rejection (`CHAN_INFO`, `CHAN_CLOSE`, `IPC_SEND`, `IPC_SEND_CAP`, `IPC_RECV`, `FS_NS_ROOT`, `CAP_DROP`), `PIPE` null-output rollback/reuse, `ABI_INFO` short-size/unknown-feature/null-output rejection, `CHAN_ENDPOINT_CREATE` invalid rights/null output, undersized `FS_NS_ROOT` buffer and valid/invalid channel lifecycle. Prints `[conform] edges=OK`; x86_64 ABI script, arm64 Makefile/platform/UEFI scripts require it. | `src/user/conform.c`, `Makefile`, `tools/qemu_abi_test.sh`, `tools/qemu_arm64_platform_test.sh`, `tools/qemu_arm64_uefi_test.sh` | `make abi-test` and `make arm64-test` logs show `[conform] edges=OK` plus matrix marker; `make docs-check` OK. |
| Documentation | Added the edge-probe contract/semantics to `docs/syscall-matrix.md` and updated README/UPDATE/testing/status docs. | `docs/syscall-matrix.md`, `README.md`, `docs/UPDATE.md`, `docs/architecture/implementation-status.md` | `make docs-check` OK. |

## Implemented in this pass — spinlock lock-order checker and 4-CPU SMP stress stage

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Spinlock lock-order dependency checker | Added `src/core/lockdep.c` + `finte/lockdep.h`, hooked into x86_64/arm64/host `hal_spin_lock()`/`hal_spin_unlock()`: per-CPU acquisition stacks, global lock-order graph, recursive-acquisition/unlock-mismatch/cycle detection, lock/acquisition/violation counters and synthetic `A->B`/`B->A` cycle self-test that cleans its fake edges and restores counts. Lockdep only observes; it never changes lock semantics. `finte_selftest_run()` prints `[post] lockdep: locks=... acquired=... violations=0 self-test=OK` and marks the run failed on any violation. | `src/include/finte/lockdep.h`, `src/core/lockdep.c`, `src/arch/x86_64/hal_x86.c`, `src/arch/arm64/hal_arm64.c`, `src/host/hal_host.c`, `src/core/selftest.c`, `src/tests/test_main.c` | `make test` 32 passed (existing `deadlock detection` host test asserts lockdep self-test, zero violations, populated lock/acquisition counters); `./build/finte selfcheck` 9 sections/435 checks with lockdep marker; x86 and arm64 QEMU boot markers. |
| Deterministic 4-CPU SMP stress stage | Added `src/core/stress.c` + `finte/stress.h`: four Parallel Flows with two Threads each, pinned across online CPUs; every Flow owns two capacity-1 channels and an arena; both Threads run 24 iterations of page alloc/write/verify/free, arena alloc/free, cap dup/drop and periodic yield while primary/worker exchange blocking channel request/ack messages. Validates exact counts (roundtrips=96, messages=192, allocs/caps/pages=192), all-dead Flow states, CPU coverage >=2 and zero lockdep delta. Arm64 boot runs it after `arm64 smp flow`; x86 `hwtest` runs it on 4 CPUs after the 9-section selfcheck. | `src/include/finte/stress.h`, `src/core/stress.c`, `src/arch/arm64/kmain_arm64.c`, `src/arch/x86_64/shell.c`, `Makefile`, `tools/qemu_test.sh`, `tools/qemu_uefi_test.sh`, `tools/qemu_arm64_platform_test.sh`, `tools/qemu_arm64_uefi_test.sh` | `make arm64-test`: `arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=4 lockdep=OK status=OK`; `make qemu-test`: `[hw] smp stress=OK flows=4 ... cpus=4 lockdep=OK` and `[hw] PASS`. |
| Arm64 fallback heap SMP hardening | Added a spinlock to the non-PMM arm64 heap fallback allocator (`hal_pages_alloc`/`hal_pages_free`) so concurrent multi-CPU page allocation/free is serialized when boot info/PMM is absent; UEFI and direct boots continue using PMM when available. The 4-CPU stress stage now exercises both PMM and fallback heap paths. | `src/arch/arm64/hal_arm64.c` | `make arm64-test` stress `pages=192` and full ABI/user/procs pass; `make arm64-uefi-test`/`arm64-uefi-driver-test` pass with PMM path. |
| Tests, scripts and documentation | Extended x86 `hwtest` with the stress stage and lockdep gate; added stress/lockdep marker assertions to x86/arm64 QEMU and UEFI scripts and `Makefile`; documented lockdep/stress behavior, remaining sustained-stress limits and verification evidence. Host test count remains 32 and kernel self-check remains 9 sections/435 checks. | `docs/**`, `README.md`, `tools/qemu_*.sh`, `Makefile` | `make docs-check` OK; all documented markers observed in executed logs. |

## Implemented in this pass — cross-architecture syscall conformance matrix

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Canonical native syscall matrix | Added `src/include/finte/syscall_matrix.h` with all 101 published `FINTE_SYS_*` numbers, x86_64+arm64 architecture masks and deterministic probe classes. Host `ABI contract` verifies exact `FINTE_SYS_*`/`FPROC_SYS_*` name/number coverage, uniqueness and probe validity; `tools/check_docs.py` verifies matrix/header/dispatcher/`docs/syscall-matrix.md` synchronization and Linux ring-3 enum handler coverage. | `src/include/finte/syscall_matrix.h`, `src/tests/test_main.c`, `tools/check_docs.py`, `docs/syscall-matrix.md` | `make test` 32 passed; `make docs-check` OK. |
| Cross-architecture runtime probe | Added `src/user/conform.c` (`conform.elf`) to the native initrd and `finte_proc_abi_test()`, executing all 101 syscall entries on x86_64 and arm64 with safe invalid-arg/zero/positive/dedicated positive-cleanup probes (channel/endpoint/group/Flow-info/ABI-info/service-audit/FS-namespace and fork/exit/Thread-exit subtests). Print marker `[conform] matrix=101 arch=<arch> OK`, add `conform=OK` to the `[abi]` summary line and require it in x86_64/arm64 ABI scripts. | `src/user/conform.c`, `src/core/process.c`, `Makefile`, `tools/qemu_abi_test.sh`, `tools/qemu_arm64_platform_test.sh`, `tools/qemu_arm64_uefi_test.sh` | `make abi-test` `[conform] matrix=101 arch=x86_64 OK`/`conform=OK`; `make arm64-test`, `arm64-gicv3-test`, `arm64-smmu-test`, `arm64-uefi-test` `[conform] matrix=101 arch=arm64 OK`. |
| Linux ring-3 syscall gap closure | Implemented missing ring-3 handlers for `dup`, `dup2`, `fcntl` (real fd flags/dup), `readv`, `pread64`/`pwrite64` via new core positional fd helpers, `gettimeofday`, and `readlink` (`EINVAL`, no symlinks); fixed `openat` `O_RDWR` flag conversion to grant READ|WRITE. Every `FINTE_NR_*` enum entry now has an explicit 64-bit handler. Added `tools/linux_conform.c` (`linux-conform.elf` on the mounted lfc1 disk) covering the eight closed gaps plus query/stdio checks and `gettimeofday`/`dup`/`fcntl` flag behavior. | `src/compat/linux_x86_64.c`, `src/core/process.c`, `src/include/finte/process.h`, `tools/linux_conform.c`, `Makefile`, `tools/qemu_linux_test.sh` | `make linux-test`: `[linux-conform] gap-syscalls=8 OK`, existing musl/pthread/futex/fork/signal/sigthread/threads fixtures pass. |
| Documentation | Added `docs/syscall-matrix.md` with full 101-row native x86_64/arm64 table and 74-row Linux ring-3 table; updated README, UPDATE, ABI/syscall/testing/FNKA/status docs and stale Linux runtime details. | `docs/syscall-matrix.md`, `README.md`, `docs/**` | `make docs-check` OK. |

## Implemented in this pass — Linux clone threads on native multi-Thread Flows

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Linux `clone(CLONE_VM)` on native Threads | Replaced per-Linux-thread compatibility Flows with sibling native `fthread_t`s in the caller's Parallel Flow using new core-internal `finte_flow_thread_create_init()` + pre-start initializer callback. Linux process Flows (main, fork and clone) are created in Parallel mode; clone Threads share `fproc_t`, address space, fds and signal dispositions while inheriting private copied capability tables/FS bindings and per-Thread Linux tid/clear-child-tid/TLS/register frame/blocked mask/altstack. Per-Thread death clears `CLONE_CHILD_CLEARTID`, wakes futex waiters on the address and decrements the process thread count; the Flow finalizer releases process resources/notifies parent only after the last Linux Thread exits. `exit` is Thread-local while `exit_group` terminates the whole Flow; futex waiters are reaped on Thread release. Updated `gettid`, `set_tid_address`, `arch_prctl`, futex wait/wake, `tkill`/`tgkill` and Linux `execve` to use the current Thread; added a bounded SA_RESTART wait4 retry path and prioritized reaping available child events over pending signals. | `src/core/{flow.c,process.c}`, `src/compat/{linux_x86_64.c,linux_stub.c}`, `src/include/finte/{object.h,process.h}` | `make linux-test` passes (`musl_pthread.elf`, `linux-sigthread.elf`, `musl_futex.elf`, `musl_fork.elf` and new `linux-threads.elf`); `make kernel` x86 BIOS kernel 378,240 bytes (<0x60000); `build/initrd-linux.bin` 194,816 bytes (<192 KiB). |
| Linux multi-Thread Flow fixture and bounds | Added raw x86_64 fixture `tools/linux_threads.c` (`linux-threads.elf`, `-Os`/stripped to fit the Linux initrd) covering per-Thread tid/pid/TLS and `arch_prctl` isolation, `CLONE_PARENT_SETTID`/`CLONE_CHILD_SETTID`/`CLONE_SETTLS`/`CLONE_CHILD_CLEARTID` futex wake, Thread-only `SYS_EXIT` with parent survival, and `SYS_EXIT_GROUP` cancelling a sleeping sibling with the correct wait status. Updated `tools/linux_sigthread.c` to use thread-only `SYS_EXIT`, added the new fixture to `initrd-linux` and `tools/qemu_linux_test.sh`. | `tools/linux_threads.c`, `tools/linux_sigthread.c`, `Makefile`, `tools/qemu_linux_test.sh` | `make linux-test`: `[linux-sigthread] perthread=1 OK`, `[linux-threads] clone_flow=1 tid=1 tls=1 clear_tid=1 exit_group=1 OK`, `pthread value=42 ret=42`, `futex wait/wake: OK`, `fork/signal: OK`. |
| Documentation | Updated README, architecture, compat, ABI/syscall, ADR-001, FNKA flow/thread/overview/README/testing/threat-model, UPDATE and status docs to describe Linux clone Threads on native multi-Thread Flows, x86_64-only scope, 8-Thread Flow bound and the new fixture; removed the stale separate-compatibility-Flow deferral. | `docs/**`, `README.md`, `docs/UPDATE.md` | `make docs-check` OK. |

## Implemented in this pass — private per-Thread capability tables

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Private per-Thread capability tables and Thread-local FS binding | Moved `caps[FINTE_MAX_CAPS]`/`cap_count` and `fs_req_cap`/`fs_rep_cap`/`fs_bound` from `fflow_t` to `fthread_t`. Added `finte_cap_target_thread`/`finte_cap_target_thread_const` (current Thread when it belongs to the Flow, else Flow primary Thread), `finte_cap_copy_thread`/`finte_cap_clear_thread` and `finte_cap_table_count`. Thread creation copies the creator table and FS binding with intersected `cap_slots`/`cap_rights` while preserving hidden entries; fork/clone copy the creating Thread's table/masks/binding; exec preserves the executing Thread; Thread release and Flow finalization clear affected tables. Capability operations, namespace/console/signal/service scans, FS bridge requests and `FS_BIND` now target the appropriate Thread table; `flow_info.caps` reports the queried Thread table count. Added static `shell_thread` backing the kernel shell Flow capability table. | `src/include/finte/object.h`, `src/core/{cap.c,flow.c,process.c,pathsvc.c,service.c,verb.c}`, `src/arch/x86_64/shell.c` | Host `flow threads/fuel` private-table assertions and `ABI contract` pass; `make abi-test`/`arm64-test` `thread=OK`/`abi: PASS`; `make init-test`/`linux-test`/`aout-test` pass; `make kernel` x86 BIOS kernel 377,024 bytes (<0x60000). |
| Ring-3 and host isolation coverage | Added host test scenario with a copied private table: worker drops/replaces slot 0, parent slot 0 stays valid, parent installs a new slot after worker creation, existing worker cannot see the later parent install, and both Threads' caps are released on Flow exit. Extended `thread.elf` on x86_64/arm64 with a worker that drops a copied Flow-info cap and installs/drops a local self cap while the main Thread's capabilities remain valid. | `src/tests/test_main.c`, `src/user/thread.c`, `src/user/lib/include/thread.h` | `make test` 32 passed; `make abi-test` `[thread] OK`; `make arm64-test` `[thread] OK`/`arm64 abi: PASS`. |
| Build sizing and docs | Added `-Os` rules for `lfc1.o`/`ext4.o`/`ntfs.o` in the x86 kernel build to retain the BIOS 0x60000 window. Updated README, ABI/services/SDK/userlib/architecture/ADR-001/ADR-002/FNKA concepts/kernel/x86_64/testing/syscall/README/UPDATE/status docs for private per-Thread tables, Thread-local FS bindings and Thread-table `caps` counts; removed private tables from deferred lists. | `Makefile`, `src/include/finte/object.h`, `docs/**`, `README.md`, `docs/UPDATE.md` | `make docs-check` OK; `make kernel` 377,024 bytes (<0x60000). |

## Implemented in this pass — Phase 3 Flow execution model

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Formal Flow lifecycle | Added explicit `FINTE_FLOW_CREATED` (7), `FINTE_FLOW_SUSPENDED` (8) and `FINTE_FLOW_TERMINATING` (9); `DEAD` (6) is the terminal/terminated state. Flow state is derived from the whole Thread set and lifecycle flags. Added legal-transition checks and deterministic error statuses for start/suspend/resume/terminate/join; pre-start suspend/resume; unstarted terminate finalizes immediately, drops caps, wakes waiters and records done/exit codes; dead Flow never restarts/resumes. | `src/include/finte/object.h`, `src/core/flow.c`, `src/core/sched.c`, `src/core/object.c` | Host `flow lifecycle`; kernel self-check `flow lifecycle`; tested on boot POST, 4-CPU x86 `hwtest` and arm64 4-CPU boot. |
| Multi-Thread Flow ownership and modes | `fflow_t` now owns a bounded Thread set (`threads[]`, `thread_count`, `live_threads`, `running_threads`, started/done masks, per-Thread exit codes), immutable `mode` (`SERIAL` default / `PARALLEL`), primary pointer and per-Flow serial FIFO queue. `fthread_t` gained `id`, `entry`, `arg`, `started`, `serial_queued`, `suspended_ready` and `serial_next`. New APIs: `finte_flow_create_mode`, `finte_flow_thread_create`, `finte_flow_thread_join`, `finte_flow_cancelled`, `finte_flow_running_threads`. Thread IDs are bounded 1-based (primary = 1); join records per-Thread exit codes, detects self-join (`FINTE_ERR_DEADLOCK`), invalid IDs and pre-start joins. Dynamic Thread creation on started Flows enqueues immediately; rollback on start failure releases scheduler/node references. | `src/include/finte/object.h`, `src/core/flow.c`, `src/core/sched.c` | Host `flow threads/fuel` and `flow suspend/cancel`; kernel `flow threads`; arm64 4-CPU `arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK max=4 cpus=f`; Serial ordering verified with zero overlap, Parallel observed max=4 on four CPUs. |
| Shared Fuel and Parallel accounting | All Threads of a Flow share one `fuel`/`fuel_max`. Dispatch charges `min(quantum, fuel)` under the scheduler state lock with atomic decrement/read and atomic slice/fuel stats; zero shared Fuel throttles runnable Threads and epoch refill restores `fuel_max`. Serial mode dispatches at most one `serial_scheduled` Thread; Parallel Threads carry independent affinity/context and may execute simultaneously. | `src/core/sched.c`, `src/core/flow.c` | Host `flow threads/fuel` (2 parallel Threads, fuel 24: slices=10, fuel_used=240, epoch >=9); kernel `flow threads` same; arm64 4-CPU shared-Fuel check in `arm64 smp flow: fuel=OK`. |
| Suspend/resume and cancellation quiescence | `finte_flow_suspend` parks ready Threads out of CPU run queues and serial queues (`SUSPENDED`/`suspended_ready`), preserves blocked/sleeping waits (wake while suspended parks instead of dispatching), waits for dispatched/running Threads via `finte_sched_flow_busy` when called from another Flow, and does not burn Fuel while suspended. `finte_flow_resume` restores suspended-ready Threads through the Serial/Parallel enqueue path. `finte_flow_terminate` marks `TERMINATING`, removes non-running Threads from wait/sleep/throttle/run/serial lists, reaps them without entering user context, kills running Threads at the next scheduler boundary, drops caps, wakes Flow waiters and waits for Flow `DEAD` for external callers; self-terminate is cooperative and idempotent. Whole-Flow fault policy: a Thread fault/self-terminate escalates termination with the code to all joined Threads. | `src/core/flow.c`, `src/core/sched.c` | Host `flow suspend/cancel`: suspend running Flow freeze/resume, suspend Channel-blocked Flow with pending message delivery after resume, terminate quiescence/cap drop/waiter wake/join code, fault escalation; kernel `flow suspend groups` same; x86 4-CPU `hwtest`; arm64. |
| Flow Groups | Added `fflow_group_t` pool (`FINTE_MAX_FLOW_GROUPS = 16`, 16 members each) and `FINTE_NODE_FLOW_GROUP` node type with release callback. APIs: `finte_flow_group_create/add/remove/count/suspend/resume/terminate`. Membership holds node references, grants no capabilities/Fuel/authority, add is idempotent and rejects dead/free Flows; group suspend/resume skip dead/already-target members and defer a calling-Flow member last; group terminate is two-phase deterministic (mark all `TERMINATING`, then wait each to `DEAD`, calling member last), idempotent for dead members. Group destruction releases member references. | `src/include/finte/base.h`, `src/include/finte/object.h`, `src/core/flow.c`, `src/core/object.c` | Host `flow groups`; kernel `flow suspend groups` group section (membership/count/idempotent add, no caps granted, group suspend/resume freeze/resume, two-phase terminate exit code 55/freeze/idempotent, joins, remove/release). |
| Scheduler and batch completion | Serial/Parallel enqueue paths, serial queue cleanup on suspend/cancel/remove/exit, per-Thread `running_threads` accounting with atomic stats, `finte_sched_flow_busy()` quiescence helper, terminating/suspended dispatch handling (reap/park without switching), and owner batch drain now scans all Threads and Flows including `TERMINATING` and `running_threads` so 4-CPU batches cannot return while another CPU is still reaping cancelled Threads. | `src/core/sched.c`, `src/include/finte/object.h` | 4-CPU x86 `hwtest` reruns the 9-section suite with 0 failures; arm64 4-CPU boot `arm64 smp flow` status=OK; Linux pthread/ABI regressions pass. |
| Info ABI and diagnostics | Extended `fflow_info_t` / verb `FLOW_INFO` (11) with `mode`, `threads`, `live_threads`, `running_threads`, `flags` (`FINTE_FLOW_INFO_SUSPENDED`, `FINTE_FLOW_INFO_TERMINATING`). Shell flow state names now include `created`, `suspended`, `terminating`. Startup POST text and docs report the new 9-section suite. | `src/include/finte/verb.h`, `src/core/verb.c`, `src/arch/x86_64/shell.c`, `src/arch/x86_64/post.c` | Host build, x86 boot POST, `hwtest`, arm64 boot; `docs/abi.md` updated. |
| Tests and documentation | Host suite grew from 25 to 29 tests (`flow lifecycle`, `flow threads/fuel`, `flow suspend/cancel`, `flow groups`); kernel self-check grew from 6 sections/147 checks to 9 sections/435 checks (`flow lifecycle`, `flow threads`, `flow suspend groups`); arm64 4-CPU SMP adds Serial/Parallel/shared-Fuel Flow test (`arm64 smp flow`). Updated Flow/Thread/Flow-Group contracts, scheduler/testing/boot/architecture/ABI docs and README. | `src/tests/test_main.c`, `src/core/selftest.c`, `src/arch/arm64/kmain_arm64.c`, `Makefile`, `tools/mkvmware.sh`, `docs/**`, `README.md` | All commands in the verification block below executed. |

## Implemented in this pass — Phase 4 T4.1 user-space init/service manager

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Init bootstrap role and boot path | Added `FPROC_ROLE_INIT` / `finte_usermode_run_init()`: init is an ordinary ring-3 process with minimal bootstrap caps — cap 0 read-only root namespace + cap 1 write-only console (no writable root, control, grant, or console read). x86 boot checks the initrd `boot-init` marker and launches init before the shell, powering off on success with no kernel shell (failure falls back to the recovery shell). Arm64 direct boot launches init with the same role. | `src/include/finte/process.h`, `src/core/process.c`, `src/arch/x86_64/kmain.c`, `src/arch/arm64/kmain_arm64.c`, `Makefile` | `make init-test` log: `[boot] starting user-space init (no kernel shell)`, `[init] bootstrap-readonly=OK`, `[init] PASS`, `[boot] init SUCCESS`, and no shell banner/prompt; arm64 `arm64 user: init.elf PASS`; x86 `hwtest` `user=OK`. |
| Capability-bounded service launch primitives | Added native syscall `CHAN_CREATE` (214) gated by a readable namespace capability (creates an endpoint cap with bounded channel rights); extended `SERVICE_REG` (15) with optional client-rights mask (`finte_service_register_rights`) so lookup installs only narrowed `SEND`/`RECV` rights while the supervisor retains `GRANT`/`CONTROL`; userlib wrappers `channel_create`, `channel_create_rights`, `service_register_rights`. Fixed fork propagation of `console_required` so dropped console caps are enforced in forked services, and made SIGKILL abort blocked Channel/IPC waits so supervision kill/reap does not deadlock. | `src/include/finte/{process,service}.h`, `src/core/{process,service}.c`, `src/user/lib/{service.c,include/service.h}` | `make init-test` (`service grant-denial=OK`, `auth probe=OK`, `echo sandbox=OK`, `fs write-denial=OK`, kill/restart/stop); `make abi-test` (`service=OK`, `signal=OK`, all stages); `make linux-test`; `make usersh-test`. |
| Native user-space init/service supervisor | Replaced the hello `init.elf` with `src/user/init.c`: reads `/init.policy` (or `argv[1]`), parses `mode selftest|supervise` and `service <name> <elf> <restart-limit>`; creates request/reply channels, registers `<name>`/`<name>.reply` with narrowed client rights in its namespace scope, forks and execs services with a narrowed bundle (read-only namespace only for exec/FS + channel caps; console and other caps dropped; namespace/channel rights masked); implements start, WNOHANG supervision with restart limits, kill/reap/unregister/restart, stop cleanup and structured logging; selftest verifies read-only bootstrap, echo RPC/sandbox, filesystem-like read RPC and write denial, service grant denial, capability-free auth probe denial, and echo kill/restart with fresh endpoint. Added `echo_svc.c`, `fs_svc.c`, `src/ramdisk/init.policy`. | `src/user/init.c`, `src/user/echo_svc.c`, `src/user/fs_svc.c`, `src/ramdisk/init.policy`, `Makefile` | `make init-test`: all expected markers including `[init] echo RPC OK`, `[init] fs RPC OK`, `[init] fs stat RPC OK`, `[init] auth probe=OK`, `[init] fs failure-recovery=OK`, `[init] fs restart #1 OK`, `[init] echo restart #1 OK`, `[init] stopped services OK`, `[init] PASS`, `[boot] init SUCCESS`; arm64 boot and x86 4-CPU `hwtest` also run the init selftest. |
| Initrd/ELF sizing and build | Added `-ffunction-sections -fdata-sections` to user compilation and `--gc-sections -z max-page-size=0x10` to all x86 user ELF links, allowing the new supervisor/services/policy to fit comfortably inside the 192 KiB low-memory window (main initrd now ~100 KB). Added dedicated `initrd-init.bin` / `finte-init.img` / `init-test` target and `tools/qemu_init_test.sh`. | `Makefile`, `tools/qemu_init_test.sh` | `make initrd` reports `41 files, 99508 bytes`; all native ELF ABI/usersh tests pass with the compact layout. |
| Documentation | Documented init bootstrap bundle, policy format, service capability bundles, narrow service registration/channel creation, supervision lifecycle, auth denials and init-test in services/ABI/architecture/status docs. | `docs/services.md`, `docs/abi.md`, `docs/fnka/kernel/syscall-abi.md`, `docs/architecture.md`, `docs/architecture/implementation-status.md`, `docs/UPDATE.md`, `README.md` | Docs updated with executed evidence. |

## Implemented in this pass — Phase 4 T4.2 user-space filesystem service

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Path/namespace policy isolation | Moved namespace-root selection, path normalization and resolved-path stat out of `src/core/process.c` into a dedicated compatibility adapter `src/core/pathsvc.c` (`finte_path_ns_lookup_flow`, `finte_path_resolve_flow`, `finte_path_stat_flow`, `finte_path_stat_resolved`, `finte_path_is_canonical`). Native open/stat/exec/Linux/uselib/dynsvc and swapon gates now call this explicit adapter; process.c contains no path-resolution/namespace scan helpers. | `src/core/pathsvc.c`, `src/include/finte/pathsvc.h`, `src/core/process.c`, `src/include/finte/finte.h`, `Makefile` | Host test namespace view resolution/isolation/normalization/escape; kernel self-check `st_objects` namespace alias views; `make test`, host/kernel self-check; all existing ABI/usersh/Linux path tests pass. |
| Object-bound file service primitives | Added FS service syscalls `FS_NS_ROOT` (250), `FS_OPEN` (251), `FS_STAT` (252), `FD_FROM_CAP` (253) plus userlib wrappers (`fs_ns_root`, `fs_open_cap`, `fs_stat_cap`, `fd_from_cap`). `FS_OPEN` takes a service-normalized canonical path, enforces that it remains within the supplied namespace capability's root view and checks `READ`/`WRITE` rights, then returns a `FINTE_NODE_FILE` Flow capability (with `GRANT` for service-to-client attachment); `FD_FROM_CAP` binds it to a process fd for existing read/write/lseek/mmap paths. Unified read-only initrd/ramfs backend and writable disk backend under file capabilities; file reads/writes/size/rename/unlink notifications respect backend type. | `src/core/pathsvc.c`, `src/core/file.c`, `src/core/process.c`, `src/include/finte/{process,verb}.h`, `src/user/lib/{service.c,include/service.h}` | Kernel self-check file-capability rename/replace/unlink transitions; host `test_handles` rename/replace/unlink and path adapter checks; `make init-test` file-capability RPC/read/stat/write-denial/recovery tests; `make abi-test` fd/file/mmap paths. |
| User-space FS service | `src/user/fs_svc.c` now holds the namespace capability, reads its root with `FS_NS_ROOT`, normalizes/validates paths in ring 3 (rejects `../` escapes and duplicate/dot traversal), and serves an IPC contract: `O:R:<path>`/`O:W:<path>` return file capabilities or `ERR`, `S:<path>` returns 32-byte stat, legacy `<path>` reads via capability, `W:<path>` write-denial check. No console cap, namespace WRITE/GRANT authority by default; only narrowed channel endpoints plus read-only namespace bundle. | `src/user/fs_svc.c`, `src/user/init.c`, `src/user/echo_svc.c` | `make init-test`: `fs RPC OK`, `fs stat RPC OK`, `fs write-denial=OK`, `fs cap RPC OK`, `fs cap-readonly=OK`, `fs escape-denial=OK`, `fs cap-write-denial=OK`, `fs failure-recovery=OK`, `fs restart #1 OK`, `stopped services OK`, `PASS`; arm64 boot runs the same init selftest (`[init] PASS`). |
| Failure recovery and rename/replace evidence | Init opens a file capability through `fs`, verifies read-only write denial, kills/reaps the `fs` service, confirms stale service names fail while the already-open file descriptor still reads the same object, restarts the service with fresh channels and verifies a new capability/open RPC works. Core self-check and host tests cover namespace alias isolation and file-capability rename/replace/unlink identity (replacement at old name does not retarget open object; rename follows object; unlink invalidates). | `src/user/init.c`, `tools/qemu_init_test.sh`, `src/core/selftest.c`, `src/tests/test_main.c` | `make init-test` markers and host/kernel counts (9 sections, 435 checks); `make arm64-test` init PASS; QEMU boot runs on x86_64 and arm64. |
| Docs/build | Documented T4.2 FS service contract, file-capability syscalls, path policy boundary, namespace/rights/escape/recovery tests and the then-open writable-service follow-up (now implemented in the later writable delegation section); added `pathsvc.c` to build and optimized large x86 kernel objects with `-Os` to keep BIOS image within 0x60000. | `docs/services.md`, `docs/abi.md`, `docs/fnka/kernel/syscall-abi.md`, `docs/architecture.md`, `docs/architecture/implementation-status.md`, `docs/UPDATE.md`, `README.md`, `Makefile` | All verification below. |

## Implemented in this pass — Phase 4 T4.3 user-space driver host and device manager

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Device object capability and resource grants | Added `FINTE_NODE_DEVICE` / `FINTE_NODE_DEVMGR` node types and explicit resource rights `MMIO`, `IRQ`, `DMA`, `QUEUE`, `RESET`, `POWER`; capability-rights masks updated for device/manager objects. Device registry supports bounded device pool, exclusive claim, rights-subset caps, MMIO/DMA/queue mapping, IRQ bind/ack, reset/release, owner-exit revocation and node-epoch invalidation of stale device capabilities. | `src/include/finte/{base,object,process,verb,device}.h`, `src/core/cap.c`, `src/core/device.c`, `src/core/object.c` | Host `test_handles` device registry/info/invalid-register checks; kernel self-check `st_objects` device registry checks on x86/arm64; `make driver-test` rights denial (restricted MMIO-only child can map MMIO but DMA/queue/IRQ bind fail) and stale-cap rejection after explicit release/reclaim. |
| Kernel device registry/manager and platform hooks | Added `src/core/device.c` registry with platform weak hooks and x86 PCI discovery in `src/arch/x86_64/device_platform.c` (allowlisted QEMU `edu` BAR/IRQ device, bus-master claim/release/reset). Added VT-d window replacement/revocation (`finte_iommu_assign_window`, `finte_iommu_revoke_device`, `finte_iommu_fault_status`) with domain page-table clear/rebuild so restart revokes old DMA windows and normalizes active domain mapping. Owner exit quiesces bus mastering, revokes IOMMU mappings, unmaps/frees DMA/queue pages and clears grants. | `src/core/device.c`, `src/arch/x86_64/{device_platform,iommu}.c`, `src/arch/x86_64/iommu.h`, `Makefile` | `make driver-test` (`resources granted OK`, `resources released OK`, restart #1 OK); `make iommu-test` regression; qemu-test/arm64 build. |
| User-space driver host / first non-critical driver | Added `src/user/drvhost.c` (`drvhost.elf`) and userlib `device.h`/`device.c` syscall wrappers. Init bootstrap cap 2 carries the device-manager capability; policy `driver <service> <device> <program> <limit>` passes it (and device name) only to driver services while normal services drop it. Driver host drops namespace after exec, claims `edu0`, maps MMIO, allocates 2 DMA pages + queue page, binds/acks IRQ, drives QEMU edu DMA from ring 3 (queue -> internal -> DMA page), requests unmapped DMA `0x3F000000` and verifies VT-d translation fault via `DEV_FAULT_INFO`, and serves RPC status. Init kills/restarts the driver host, checks grant release and fresh claim/DMA/IOMMU probe. | `src/user/drvhost.c`, `src/user/init.c`, `src/user/lib/{include/device.h,device.c}`, `src/ramdisk/init.driver.policy`, `tools/qemu_driver_test.sh`, `Makefile` | `make driver-test`: `[init] policy mode=selftest services=3`, `driver edu0 probe OK`, `driver edu0 iommu=OK`, `driver edu0 resources granted OK`, `driver edu0 resources released OK`, `driver edu0 restart #1 OK`, `[init] PASS`, `[boot] init SUCCESS`, no shell prompt. |
| Testing/build/CI | Added dedicated Q35 + Intel VT-d + QEMU edu UEFI driver image/script (`finte-driver.iso`, `driver-test` target), CI step, docs/contracts updates; optimized x86 kernel object layout with existing `-Os` rules to stay within BIOS window. Added device registry checks to host/kernel self-check (counts 9 sections / 435 checks). | `Makefile`, `tools/qemu_driver_test.sh`, `.github/workflows/build.yml`, `docs/**`, `README.md` | All commands in verification block below executed. |

## Implemented in this pass — Phase 4 T4.4 IPC endpoints, tags and discovery lifecycle

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Paired endpoint capabilities and ownership | Added `FINTE_NODE_ENDPOINT` (`fendpoint_t`, bounded pool 64): each pair wraps one Channel, holds channel refs, records non-owning peer handle and `closed`/`peer_closed`/`peer_dead` state. Capability allowed-rights mask is `SEND|RECV|CONTROL|GRANT`; syscall 218 `CHAN_ENDPOINT_CREATE` requires readable namespace, installs two right-bounded endpoint caps and writes `int[2]`; `CHAN_INFO` (217) reports endpoint/peer flags; `CHAN_CLOSE` (219) closes raw Channel or one endpoint; endpoint node release marks peer dead and wakes waiters; channel release releases all queued capability attachments only after last endpoint/raw ref. | `src/include/finte/{base,object,verb,process}.h`, `src/core/{channel,cap,object,verb,process}.c` | Host `channel close/EOF` endpoint close/peer-death/blocked-wake/queued-cap release checks; kernel self-check `st_channels` endpoint lifecycle/peer death (9 sections/435 checks on x86_64+arm64); `make init-test`/`make driver-test` endpoint close/peer-death markers. |
| Tagged request/reply correlation | Added 32-bit message-tag plumbing in native syscalls 215 `IPC_SEND_TAG`/216 `IPC_RECV_TAG`; extended existing 212/213 cap send/recv with optional tag argument/out pointer; added userlib `ipc_send_tag`/`ipc_recv_tag`, `cap_send_tag`/`cap_recv_tag`. Init RPC/stat/open helpers now allocate sequence tags, services (echo/fs/drvhost) echo request tags on data and capability replies, and init rejects mismatched tags. | `src/include/finte/{process,verb}.h`, `src/core/process.c`, `src/user/lib/{service.c,include/service.h}`, `src/user/{init,echo_svc,fs_svc,drvhost}.c` | `make init-test`/`make driver-test`: `[init] endpoint tags/caps=OK`, tagged echo/fs/stat/file-cap/driver probes and restarts pass; host service/endpoint tests exercise tagged messages. |
| Discovery authorization, fail-closed liveness and audit | Service registration/lookup/unregister require a valid readable namespace scope (no namespace returns `FINTE_ERR_PERM`) and only Channel/Endpoint capability types with `GRANT`; endpoint registration/lookup checks peer liveness so provider death fails closed before unregistration; replacement rules enforced (same owner updates, other owner `STATE`, non-owner unregister `NOENT`); added audit counters (`registers`, `updates`, `unregisters`, `lookups`, `lookup_denied`, `owner_exits`) via `finte_service_audit_get()`. Init supervisor uses paired endpoints per service (server caps lack `GRANT`/`CONTROL`), child exit gives peer-death before unregister, and queued caps release with Channel destruction. | `src/core/service.c`, `src/include/finte/service.h`, `src/user/init.c` | Host `capability grant` service scope/replacement/audit/endpoint-provider fail-closed checks; `make init-test` markers `endpoint close=OK`, `endpoint peer-death=OK`, `endpoint tags/caps=OK`, `service peer-death=OK`, `stopped services OK`; arm64 boot runs same init selftest. |
| Docs/build/CI | Updated channel/capability/service/ABI/syscall/architecture/status/testing/security/threat/kernel-boundary/arm64 docs and README/UPDATE; added `-Os` kernel object rules for channel/service to preserve x86 BIOS window; test counts 29 host tests and 9 sections/435 checks at this pass. | `Makefile`, `docs/**`, `README.md`, `tools/qemu_init_test.sh` | All commands in verification block below executed. |

## Implemented in this pass — Phase 5 T5.1 native ABI v1.0 and SDK stabilization

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| ABI versioning, feature negotiation and frozen header | Added canonical `src/include/finte/abi.h` (packaged as SDK `<finte_abi.h>`) defining ABI major/minor 1.0 independent of kernel release, magic, frozen `FINTE_SYS_*` numbers (max 270), `FINTE_ABI_FEATURE_*` bits, `finte_abi_info_t` (48 bytes, fields magic/kernel_version/abi_major/abi_minor/struct_size/pointer_bits/page_size/max_syscall/features/flags). Added syscall 222 `ABI_INFO` handler: checks requested major, required feature mask, buffer size 48..4096; writes info and zero-fills forward-compatible tail. Added userlib `finte_abi_query`/`finte_abi_query_ex`/`finte_abi_require`. | `src/include/finte/{abi.h,process.h}`, `src/core/process.c`, `src/user/lib/include/finte_abi.h`, `src/user/lib/abi.c` | Host `ABI contract` test (30 host tests total); `make sdk-test` rejects wrong major/unsupported feature/short buffer and checks forward tail zero-fill; `make init-test`/`make driver-test` and arm64 init report `[init] abi=OK`. |
| Register/syscall/capability ABI documentation and contract tests | Documented frozen x86_64 (`int 0x80`, rax + rdi/rsi/rdx/r10/r8/r9, return rax) and AArch64 (`svc #0`, x8 + x0..x5, return x0) conventions, single-register negative error semantics, 16-bit Flow cap indices, per-object allowed-rights masks, inheritance/service/device/endpoint rules, structure-freezing rules, versioning/migration policy and remaining limits. Host `ABI contract` verifies structure size, feature mask, magic/max constants and every published `FINTE_SYS_*` number against the kernel `FPROC_SYS_*` definitions. | `docs/abi.md`, `docs/fnka/kernel/syscall-abi.md`, `docs/sdk.md`, `src/user/syscall.h`, `src/tests/test_main.c` | `make test`: 30 passed, 0 failed; `./build/finte selfcheck`: 9 sections/435 checks; SDK probe QEMU run. |
| Self-contained SDK assembly and sample app | Added `tools/mksdk.py` (`make sdk`) assembling headers (canonical `finte_abi.h` + libc/service/device/thread/raw-syscall headers), x86_64/aarch64 `libfinte` archives, linker scripts, example source, docs, `manifest.json` and `ABI_VERSION`. Added `sdk/examples/abi_probe.c`, `sdk/README.md`, `docs/sdk.md`, `tools/build_sdk_app.sh` (builds both arches using only SDK include/lib/linker with `-Werror`) and `tools/qemu_sdk_test.sh` (dedicated shell-less BIOS/initrd boots SDK-built app as init.elf). | `tools/mksdk.py`, `tools/build_sdk_app.sh`, `tools/qemu_sdk_test.sh`, `sdk/examples/abi_probe.c`, `sdk/README.md`, `docs/sdk.md`, `Makefile` | `make sdk-test`: `native SDK ABI test: OK` with `[sdk] abi query=OK abi=1.0 max=270 features=0x7ffff`, `require=OK`, `reject=OK`, `tail=OK`, `endpoints/tags=OK`, `namespace=OK`, `service audit=OK`, `flow=OK`, `[sdk] PASS`, `[boot] init SUCCESS`, no shell; arm64 sample link verified (ELF build). |
| Docs/CI and counts | Updated ABI/syscall/userlib/SDK/testing/architecture/status docs, README/UPDATE; added `make sdk`, `make sdk-test` and CI step; updated host test count to 30 while kernel self-check stays 9 sections/435 checks. | `.github/workflows/build.yml`, `Makefile`, `docs/**`, `README.md` | All commands in verification block below executed. |

## Implemented in this pass — Phase 5 T5.2 Linux compatibility runtime boundary

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Compatibility module isolation and compile guards | Moved compatibility code into `src/compat/`: capability persona (`linux_persona.c`), x86_64 ring-3 Linux syscall runtime (`linux_x86_64.c`), arch capability policy (`compat_runtime.c`), arm64 fail-closed stubs (`linux_stub.c`) and guest demo (`linux_guest.c`). Added `compat_runtime.h` (`FINTE_COMPAT_CAP_*`, `finte_compat_*` queries). `linux_x86_64.c` is listed only in x86_64 host/kernel sources and has a compile-time `#error` guard; arm64 builds `linux_stub.c` returning ENOSYS. x86-only Linux ELF/a.out/uselib/initial-stack/clone/fork/exec blocks in `src/core/process.c` are wrapped in `FINTE_ARCH_X86_64` with arm64 stubs; `build-win.bat` updated. | `src/compat/*`, `src/include/finte/compat_runtime.h`, `src/core/process.c`, `Makefile`, `build-win.bat` | `make host`/`make arm64` build; host `test_persona` checks arch caps; arm64 boot tests assert `arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported guard=OK`. |
| Runtime boundary enforcement | Kernel native syscall gate rejects Linux-persona flows; Linux syscall entry rejects non-Linux/`abi32` misuse; `finte_linux_call`/`finte_linux_bootstrap` require persona LINUX (native flows cannot enter the translator); `usermode_run_common` returns `FINTE_ERR_NOSYS` for Linux launches on unsupported arches; arm64 SVC handler returns Linux ENOSYS for Linux-persona flows; file/process/memory operations documented as capability-backed trusted translation (namespace path resolver, capability-backed fd/OFD table, owned address space copy/map helpers); a.out RWX strictly opt-in via `allow_rwx` and tested alongside native W^X. | `src/core/process.c`, `src/compat/{linux_x86_64,linux_persona,compat_runtime}.c`, `src/platform/arm64/gic.c`, `src/arch/arm64/kmain_arm64.c`, `src/include/finte/compat_runtime.h` | Host `test_persona`/`test_process_space` negative guards and RWX confinement; arm64 boot guard; existing `make linux-test`/`aout-test` still pass. |
| Compatibility negative tests and fixture coverage | Added no-libc static x86_64 negative fixture `tools/linux_negative.c` built as `linux-negative.elf` into the Linux test initrd: checks unknown syscall ENOSYS, invalid user pointer EFAULT, `/../` path escape failure, `ARCH_SET_GS` EINVAL and Linux-persona `int 0x80` native-gate rejection. `qemu_linux_test.sh` runs it and requires `[linux-neg] enosys=1 efault=1 escape=1 arch_gs=1 gate=1 OK`. Existing `aout_badentry.elf` and musl fixture matrix remain covered; arm64 direct/UEFI tests assert unsupported-policy marker. | `tools/linux_negative.c`, `tools/qemu_linux_test.sh`, `Makefile`, `tools/qemu_arm64_uefi_test.sh`, `src/arch/arm64/kmain_arm64.c` | `make linux-test`: `Linux musl test: OK` including `[linux-neg] ... OK`; `make aout-test`: `Linux 1.0 a.out test: OK`; `make arm64-test`/`make arm64-uefi-test`: `arm64 compat: ... guard=OK`. |
| Docs/status | Added runtime boundary/architecture policy, module matrix, guard/fixture docs and updated path references in compat/architecture/arm64/README/status/testing/security/kernel-boundary docs and UPDATE. | `docs/compat.md`, `docs/architecture.md`, `docs/fnka/README.md`, `docs/fnka/kernel/{testing,kernel-boundary}.md`, `docs/fnka/architecture/arm64.md`, `docs/architecture/implementation-status.md`, `docs/UPDATE.md`, `README.md` | All commands in verification block below executed. |

## Implemented in this pass — Phase 5 T5.3 platform layer and arm64 discovery

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Platform abstraction contract and snapshot | Added `src/include/finte/platform.h` + `src/platform/platform.c` defining a fixed `fplatform_info_t` snapshot (discovery source bits, GIC version/bases, timer/IPI hwirqs, CPU count, UART/RAM ranges, PSCI method/function IDs, up to 32 virtio-mmio regions, SMMUv3 base/size/IDRs, model) and arm64 defaults. `finte_platform_init_arm64()` selects **DTB > ACPI > QEMU virt defaults**; parsers commit atomically on success so malformed tables never partially update state. Moved the GIC/timer/exception driver from `src/arch/arm64/gic.c` to `src/platform/arm64/gic.c`. | `src/include/finte/platform.h`, `src/platform/platform.c`, `src/platform/arm64/gic.c`, `Makefile` | Host `platform discovery` test (DTB/ACPI/default selection, malformed rejection preserves snapshot); arm64 DTB/ACPI platform log assertions in direct/UEFI tests. |
| Bounded FDT parser | Added `src/platform/fdt.c`: validates FDT header/magic/totalsize/block/string bounds with bounded node stack/depth; parses model, root cells, memory, PL011, GICv3 (GICD+GICR), GICv2 (`arm,gic-400`/`arm,cortex-a15-gic`), SMMUv3, `virtio,mmio` transports, timer PPI interrupts (prefer non-secure physical PPI 14 → hwirq 30), PSCI `method`/`cpu_on`/`system_off` and CPU nodes. FDT discovery replaces the default virtio list. | `src/platform/fdt.c` | Synthetic FDT host test covers all node types, property ordering (`reg` before `compatible`), timer/PSCI/virtio fields and truncated/invalid rejection; live QEMU DTB tested in `arm64-test`, `arm64-gicv3-test`, `arm64-smmu-test`. |
| Bounded ACPI parser | Added `src/platform/acpi.c`: RSDP checksum/revision validation, XSDT/RSDT bounds/checksum and entry stride checks, MADT GICD/GICC/GICR/CPU parsing (GICv2 and GICv3), SPCR ARM PL011 GAS parsing, IORT node walk locating SMMUv3 (type 4) base addresses; no AML interpreter. A default IORT without an SMMUv3 node does not claim an SMMU. | `src/platform/acpi.c` | Synthetic ACPI host test (RSDP→XSDT→MADT GICv3+SPCR+IORT SMMUv3) plus malformed IORT/checksum rejection; AAVMF ACPI GICv2/GICv3 and SMMUv3 tests (`arm64-uefi-test`, `arm64-uefi-smmu-test`). |
| arm64 integration and address removal | Kernel relinked at `0x40200000` (2 MiB gap for the QEMU bare-metal DTB at `0x40000000`), UEFI loader reserves the same base; direct ELF boot detects FDT at RAM base or Linux-protocol `x0`; UEFI boot parses `bi->dtb_addr`/`bi->acpi_addr`. HAL/MMU/GIC/virtio-mmio/PSCI consume platform info instead of hard-coded QEMU addresses (platform defaults live in `src/platform/`). MMU maps discovered RAM/device/virtio-mmio/SMMU blocks. PSCI HVC/SMC method and CPU_ON/SYSTEM_OFF IDs come from DTB. | `src/arch/arm64/{kernel.ld,kmain_arm64.c,hal_arm64.c,mmu.c}`, `src/drivers/virtio_blk.c`, `src/uefi/loader_arm64.c`, `src/platform/arm64/gic.c` | `make arm64-test`, `make arm64-gicv3-test`, `make arm64-smmu-test`, `make arm64-uefi-test`, `make arm64-uefi-smmu-test`, `make arm64-disk-test`, `make arm64-uefi-disk-test`. |
| GICv2/GICv3 support | Extended GIC driver for discovered bases/version/timer hwirq: GICv2 distributor/CPU interface/enable/targets; GICv3 GICD ARE_NS/EnableGrp1NS (preserve DS), GICR `WAKER` wake, SGI-frame group/priority/enable setup, ICC system-register CPU interface (`ICC_SRE_EL1`/`PMR`/`CTLR`/`BPR1`/`IGRPEN1`/`IAR1`/`EOIR1`/`SGI1R_EL1`), GICv3 SGI IPI and timer PPI handling. `hal_timer_start_cpu()` accepts v2 or v3. | `src/platform/arm64/gic.c`, `src/arch/arm64/hal_arm64.c` | `arm64-gicv3-test` (DTB GICv3 timer ticks=9, 4-CPU SMP, full ABI suite); `arm64-uefi-smmu-test` (ACPI MADT GICv3 timer ticks=9, 4-CPU SMP, full ABI suite); GICv2 regressions `arm64-test`/`arm64-uefi-test`. |
| SMMUv3 discovery/probe and plan (extended by the follow-up below) | Added `src/platform/arm64/smmu.c`: validates discovered SMMUv3 IDR0/IDR1/IDR5 and records `smmu_probed`/IDR snapshot; fail-closed on degenerate ID blocks. Added `docs/fnka/drivers/arm64-smmu.md` describing the stream-table/stage-2/queue/device-manager contract and QEMU/physical test plan. At this commit translation/DMA enforcement was not implemented; the follow-up section below adds it. | `src/platform/arm64/smmu.c`, `src/include/finte/platform.h`, `docs/fnka/drivers/arm64-smmu.md` | `arm64-smmu-test` (DTB `smmu=probed`) and `arm64-uefi-smmu-test` (ACPI IORT `smmu=probed`); default configs assert `smmu=absent`. |
| Tests, scripts, CI and docs | Added host `platform discovery` test (32 host tests total), new QEMU scripts `tools/qemu_arm64_platform_test.sh` and UEFI script env switches for machine/GIC/SMMU/log, Makefile targets `arm64-gicv3-test`, `arm64-smmu-test`, `arm64-uefi-smmu-test`, CI steps; updated arm64/boot/memory/interrupt/testing/driver/DMA/SMMU/security/threat/hardware-validation/status/README/UPDATE docs and loader address references. Kernel self-check remains 9 sections/435 checks. | `src/tests/test_main.c`, `tools/qemu_arm64_platform_test.sh`, `tools/qemu_arm64_uefi_test.sh`, `Makefile`, `.github/workflows/build.yml`, `docs/**`, `README.md` | All verification commands below executed. |

## Implemented in this pass — Phase 5 T5.4 governance completion and CI regression gates

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Governance decisions and references | Added ADR-004 (namespace-bound filesystem authority + user-space filesystem service) and ADR-005 (compatibility runtime boundary and architecture policy), complementing ADR-001 Flow, ADR-002 capability security and ADR-003 hybrid driver model. README and `docs/fnka/README.md` now reference the ADRs, coding standards, release engineering and hardware-validation contract. | `docs/decisions/ADR-004-namespace-filesystem-service.md`, `docs/decisions/ADR-005-compatibility-runtime.md`, `README.md`, `docs/fnka/README.md` | `make docs-check`; ADR status/heading checks and README reference checks. |
| Documentation consistency gate | Added `tools/check_docs.py` and `make docs-check` (+ CI step): verifies required governance/contract files exist, ADR headings/status, README governance references, FNKA status labels and matrix rows, current host test count against `src/tests/test_main.c`, stale claim removal, arm64/driver platform-address layering, and relative Markdown links. | `tools/check_docs.py`, `Makefile`, `.github/workflows/build.yml` | `make docs-check`: `docs consistency check: OK`; linked files/rows/claims verified. |
| CI test-layer gates and release procedure | Documented the five required CI layers (unit, kernel/ABI, integration, compatibility, negative/stress) mapped to concrete Make targets in `docs/development/release-engineering.md`, added coding-standard enforcement notes, and extended CI with `docs-check` plus arm64 GICv3/SMMU3/UEFI-SMMU discovery targets. | `docs/development/release-engineering.md`, `docs/development/coding-standards.md`, `docs/fnka/kernel/testing.md`, `.github/workflows/build.yml` | `make test` (31), `make selfcheck` (9 sections/435), `make docs-check`, x86/arm64 QEMU regression runs below. |
| Status matrix and limits reconciliation | Updated arm64/discovery/GICv3/SMMU-probe/platform-layer claims across arm64, boot, memory, interrupt, driver/DMA/SMMU, security/threat, testing, hardware-validation, README and status docs; at that pass SMMU translation/DMA enforcement, physical arm64 qualification, writable FS service delegation and broader SMP stress were flagged open (SMMU and writable FS delegation have since been implemented in later sections). | `docs/**`, `README.md`, `docs/UPDATE.md` | Docs gate + executed verification block. |

## Implemented in this pass — arm64 SMMUv3 translation domains and DMA enforcement

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| SMMUv3 driver and stage-2 domains | Extended `src/platform/arm64/smmu.c` from probe to active driver: disables/enables `CR0` with `CR0ACK`, programs two-level stream table (`STRTAB_BASE_CFG` split 8, 16-bit SID, on-demand 16 KiB L2 tables), 16-entry command/event queues, `CR1=0` bring-up attributes, `GBPA.ABORT`, STEs with S2 translation (39-bit IPA, start level 1, 4 KiB granule, 44-bit PA, `S2AA64`, `S2R`), stage-2 L1/L2/L3 page tables (valid WB/shared/AF/S2AP RW pages), `CFGI_STE` + `TLBI_S12_VMALL` + `SYNC`, event-queue polling fault capture and window revoke/replacement. | `src/platform/arm64/smmu.c`, `src/platform/arm64/smmu.h` | Host build/test; `make arm64-driver-test`: `arm64 smmu: active sid_bits=16 queue_log2=4`, mapped DMA succeeds, unmapped DMA fault `arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000`. |
| DTB PCIe discovery and arm64 device hooks | Extended FDT parser/platform snapshot with `pci-host-ecam-generic` ECAM reg, PCIe memory `ranges` and `iommu-map` fields plus SMMU/PCIe phandle match (fail-closed). Added `src/platform/arm64/device_platform.c`: allowlisted PCIe `edu` scan through ECAM, BAR assignment in the PCIe MMIO window, claim/release/reset command control, StreamID resolution via `iommu-map`, and DMA-window/revoke/fault hooks into SMMUv3. MMU maps PCIe ECAM/MMIO as Device-nGnRnE; arm64 user MMIO maps use new `FPROC_PROT_DEVICE` (MAIR Attr1, non-shareable). | `src/platform/fdt.c`, `src/include/finte/platform.h`, `src/platform/arm64/device_platform.c`, `src/arch/arm64/mmu.c`, `src/arch/arm64/process.c`, `src/core/device.c` | Synthetic FDT host test covers PCIe ECAM/ranges/iommu-map; `make arm64-driver-test` claims `edu0` from PCIe config, maps MMIO, performs mapped DMA, faults unmapped DMA, releases and re-attaches after kill/restart. |
| Driver-host enforcement/restart test and init fallback | Added dedicated arm64 driver-policy initrd/kernel (`build/arm64/initrd-driver.bin`, `build/finte-arm64-driver.elf`) and `make arm64-driver-test`/`tools/qemu_arm64_driver_test.sh` using `virt,highmem=off,gic-version=3,iommu=smmuv3 -device edu,dma_mask=0xFFFFFFFF` plus disks. Init only selects `/init.driver.policy` when the bootstrap device-manager capability is present, so the exec ABI probe (`init.elf`) still runs the ordinary service policy. CI and docs updated. | `Makefile`, `tools/qemu_arm64_driver_test.sh`, `src/user/init.c`, `.github/workflows/build.yml`, `docs/**`, `README.md` | `make arm64-driver-test`: `[init] driver edu0 probe OK`, `driver edu0 iommu=OK`, `resources granted OK`, `resources released OK`, `restart #1 OK`, `[init] PASS`, full `procs`/ABI suite PASS. |

## Implemented in this pass — arm64 ACPI PCIe discovery and wider SMMUv3

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| ACPI MCFG/DSDT PCIe and IORT ID-mapping wiring | Added bounded MCFG parsing (segment 0 ECAM base/size/bus range, entry-length validation), FADT/DSDT lookup and a bounded AML resource-template scan of `PCI0` `_CRS` for DWord memory (PCIe MMIO window) and QWord memory (ECAM fallback), and IORT root-complex ID-mapping resolution to discovered SMMU instances with event GSIV extraction. FDT now captures SMMU event SPIs and a bounded list of PCIe `iommu-map` tuples, resolving phandles to SMMU indices after the tree walk. `device_platform.c` routes claims/windows/revokes/faults using the resolved SMMU index and StreamID and fails closed on missing/unprobed/out-of-range mappings. Synthetic host tests cover MCFG/DSDT/IORT multi-node tables, DSDT ECAM fallback, malformed table atomicity, and two-SMMU mappings. | `src/platform/acpi.c`, `src/platform/fdt.c`, `src/include/finte/platform.h`, `src/platform/arm64/device_platform.c`, `src/tests/test_main.c` | Host `platform discovery` PASS; `make arm64-uefi-driver-test` reports `source=acpi ... ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000` and full SMMU/PCIe edu enforcement. |
| Multi-SMMU snapshot, wider SID and domain teardown | Extended `fplatform_info_t` with up to four `fplatform_smmu_t` instances (base/size/event IRQ/probed IDRs) and up to eight resolved PCIe `iommu_map` entries. SMMUv3 driver now probes every discovered instance, sizes sparse 2-level stream-table L1 tables from IDR1.SIDSIZE for 8..20-bit StreamIDs with fixed split 8 (host-tested 16→256 and 20→4096 entries), allocates stage-2 L2/L3 tables dynamically up to 512/1024 pages per domain over the full 39-bit IPA range, uses 16-bit unique VMIDs, serializes per-SMMU state with IRQ-safe spinlocks, and frees all tables on revoke/window replacement (domain teardown). Kernel identity map expanded to 8 GiB and arm64 PMM range covers a 4 GiB window from discovered RAM base (high RAM support; live QEMU edu tests remain below 4 GiB). | `src/include/finte/platform.h`, `src/platform/platform.c`, `src/platform/arm64/smmu.c`, `src/platform/arm64/smmu.h`, `src/arch/arm64/mmu.c`, `src/arch/arm64/kmain_arm64.c` | Host geometry and multi-SMMU parser tests; `make arm64-driver-test`/`arm64-uefi-driver-test`: `active sid_bits=16 queue_log2=4 irq=106`, fault/revoke/free/restart PASS. |
| Wired SPI SMMU event interrupts with polling fallback | Added `src/platform/arm64/gic.h` and GIC IRQ registration/dispatch: up to eight wired SPIs configured Group 1 NS, edge-triggered, priority `0xA0`, GICv3 boot-CPU affinity routing, GICv2 target path, distributor enable and RWP wait; SMMUv3 registers its discovered DTB event SPI / ACPI IORT event GSIV before enabling `IRQ_CTRL.EVENTQ_IRQEN` and drains/acknowledges in the handler before EOI. Polling remains the fallback when no interrupt is advertised or registration fails. | `src/platform/arm64/gic.c`, `src/platform/arm64/gic.h`, `src/platform/arm64/smmu.c` | Both arm64 driver tests log `arm64 smmu: event irq intid=106` followed by the translation fault and `driver edu0 iommu=OK`; DTB and AAVMF ACPI both PASS. |
| UEFI/ACPI driver test and CI | Added arm64 driver ESP/ISO (`build/finte-arm64-driver.iso`), `make arm64-uefi-driver-test` using AAVMF + `virt,highmem=off,gic-version=3,iommu=smmuv3 -device edu,dma_mask=0xFFFFFFFF`, extended `tools/qemu_arm64_uefi_test.sh` with driver/ISO/extra-arg switches and assertions, asserted wired event IRQ in DTB driver script, and added the CI step. Docs updated across SMMU/DMA/driver/device/arm64/security/threat/testing/boot/interrupt/memory/README/UPDATE. | `Makefile`, `tools/qemu_arm64_uefi_test.sh`, `tools/qemu_arm64_driver_test.sh`, `.github/workflows/build.yml`, `docs/**`, `README.md`, `docs/UPDATE.md` | `make arm64-uefi-driver-test`: `arm64 UEFI test: OK`; full self-check/init/ABI/procs suite PASS; no shell. |

## Implemented in this pass — writable filesystem service delegation

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Bounded writable ramfs backend | Added `src/core/ramfs.c`, a bounded in-memory `fdfs_ops_t` backend (24 nodes, 64 KiB/file, 192 KiB total) supporting mount/umount/stat/ls/read/write/truncate/create/unlink/rename/chmod/chown/info/sync with page-allocated payloads freed on truncate/unlink/umount. Integrated through `disk.c` as the `"ramfs"` source/fstype (not block-probe eligible; per-mount ctx page-allocated and freed on unmount so `/tmp` and self-test mounts can coexist) and mounted at `/tmp` by the x86 and arm64 kernel boot paths after disk initialization so the scoped writable namespace is available on all boots without a writable block device. | `src/core/ramfs.c`, `src/core/disk.c`, `src/core/fs_internal.h`, `src/arch/x86_64/kmain.c`, `src/arch/arm64/kmain_arm64.c`, `Makefile` | Host `filesystem service primitives`; kernel self-check 9 sections/435 checks; `make init-test`/arm64/driver boots pass writable `/tmp` RPCs; x86 BIOS kernel remained 391,232 bytes (< 0x60000) at that pass with `ramfs.o`/`disk.o` `-Os` rules (386,240 bytes after the later Thread/Flow-group pass). |
| FS mutation syscalls and path policy | Added native syscalls 254 `FS_RENAME` (`ns_cap, from*, from_len, to*, to_len`) and 255 `FS_UNLINK` (`ns_cap, path*, len`) with userlib `fs_rename_cap`/`fs_unlink_cap`. `pathsvc.c` verifies canonical paths remain inside the namespace view, require `READ|WRITE` on the supplied namespace cap, protect the namespace root, and delegate to `finte_disk_rename`/`finte_disk_unlink` so file/descriptor rename and unlink notifications stay consistent. Updated frozen `FINTE_SYS_*`/`FPROC_SYS_*` constants and ABI contract checks. | `src/include/finte/{abi.h,process.h,pathsvc.h}`, `src/core/{pathsvc.c,process.c}`, `src/user/lib/{include/service.h,service.c}`, `src/tests/test_main.c` | Host `filesystem service primitives` PASS (read-only write denial, write/stat, rename follow, escaped rename denial, unlink invalidation); ABI contract test covers 254/255. |
| Scoped writable namespace delegation and `fs_svc` RPCs | Kernel `FPROC_ROLE_INIT` bundle now installs cap 3 as a scoped writable namespace rooted at `/tmp` in addition to read-only root cap 0, write-only console cap 1 and devmgr cap 2; root namespace remains read-only and bootstrap self-check verifies root write denial and `/tmp` scope. Init policy supports `service <name> <program> <limit> [writable]` and preserves cap 3 only for the marked service (`fs_svc.elf`); other services keep read-only root only. `fs_svc` serves read paths via cap 0 and write/create/rename/unlink via cap 3: `O:W`, `D:<path>|<data>` bounded write, `R:<from>|<to>` rename, `U:<path>` unlink, `W:` scoped write probe, plus existing `O:R`/`S`/legacy read; mutations outside the delegated view fail closed. Exec-ABI probe running `init.elf` without cap 3 skips writable expectations and still passes its read-only selftest. | `src/core/process.c`, `src/user/init.c`, `src/user/fs_svc.c`, `src/ramdisk/init.policy`, `src/ramdisk/init.driver.policy` | `make init-test` (`fs write RPC OK`, `fs rename RPC OK`, `fs unlink RPC OK`, `fs write-escape-denial=OK`, restart write/unlink OK, `[init] PASS`); arm64 direct/driver/UEFI paths PASS; `drvhost` x86 driver test continues PASS. |
| Host/kernel tests, docs and build | Added host test `filesystem service primitives` (32 host tests total) and kernel self-check writable path/mutation checks (435 checks/9 sections); updated `tools/qemu_init_test.sh` markers; fixed arm64 initrd Makefile dependencies on `src/ramdisk/*`; added `-Os` object rules for `ramfs.c`/`disk.c` to preserve the x86 BIOS kernel window; updated services/ABI/syscall/architecture/status/README/UPDATE/testing/security/threat/ADR-004 docs; updated the SDK ABI probe to verify read-only root cap 0 denial and scoped cap 3 `/tmp` escape denial. | `src/tests/test_main.c`, `src/core/selftest.c`, `tools/qemu_init_test.sh`, `Makefile`, `sdk/examples/abi_probe.c`, `docs/**`, `README.md`, `docs/UPDATE.md` | `make test`: 32 passed; `make selfcheck`/arm64 self-check: 9 sections/435 checks; `make init-test`/`driver-test`/`arm64-*`/`abi-test`/`sdk-test` verification below. |

## Implemented in this pass — kernel-managed FS bootstrap bridges and pathsvc narrowing

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Launcher-managed per-role FS services | `usermode_run_common` now starts an ordinary ring-3 `fs_svc` for every launched Flow with an explicit role view (read-only root for app roles, read-only root + `/tmp` write for init, writable root for shell/admin/Linux) and installs its client request/reply endpoint caps at reserved slots `FINTE_ABI_FS_BRIDGE_REQ_CAP`/`REP_CAP` (30/31), binding the Flow to the service and stopping the service after the top-level launch completes. Kernel-created `proc_cap_test` path flows (`cap.elf` root RW, `nsprobe.elf` `/mnt`/`/mnt1` read-only) get dedicated per-view services; namespace-cap-free flows remain unbound and fail closed. Service child programs drop all inherited bridge/namespace caps after exec except the capabilities they need (`echo_svc`, `drvhost`, `fs_svc`); init preserves the one-shot bridge caps only through service exec. | `src/core/process.c`, `src/user/{init,echo_svc,drvhost,fs_svc}.c`, `src/include/finte/abi.h` | `make abi-test`/`arm64-test`/`usersh-test`/`linux-test`/`init-test`/`driver-test` all pass; `[init] auth probe=OK` proves echo drops bridge authority. |
| Narrowed `pathsvc.c` and fail-closed runtime paths | Removed the unbound `finte_path_resolve_flow` fallback and legacy direct initrd/disk `fd_open`/stat/exec/`dynsvc`/uselib blocks. Runtime native/Linux open/stat/exec/exec_args/dynsvc/uselib and Linux `openat`/`stat`/`execve`/`uselib` require a bound FS-service endpoint pair and fail closed otherwise; `pathsvc.c` now holds only low-level FS-service primitives/namespace helpers and the bridge. Kernel direct initrd/disk ELF loading is narrowed to launch bootstrap (initial process image and spawning the per-launch `fs_svc`). File-backed `fd_stat` now reads object metadata via `finte_file_handle_stat` instead of path stat; Linux read-only opens normalize zero flags to read. | `src/core/{pathsvc.c,process.c,file.c}`, `src/include/finte/{pathsvc.h,verb.h}`, `src/compat/linux_x86_64.c`, `src/core/selftest.c`, `src/tests/test_main.c` | `make test` 32 passed; `make abi-test` full ABI stages pass (fdtab/vm/libc/cap/nsprobe); `make linux-test` and `make aout-test` pass. |
| Concurrent bridge replies and extended `IPC_RECV_CAP` | Kernel bridge requests attach a private reply endpoint capability (granted to the service); `fs_svc` receives request data plus the optional reply cap via the additive extended `IPC_RECV_CAP` form (`a2` buffer, `a3` len, `a4` cap-out), keeps a bounded 16-entry pending-reply table keyed by request tag, and replies on the private endpoint; legacy supervisor RPCs still use the shared reply endpoint. Added `ipc_recv_tag_cap()` userlib wrapper and feature bit `FINTE_ABI_FEATURE_IPC_CAP_MSG` (18), extending supported mask to `0x7ffff`; SDK probe requires it. Init selftest adds `run_fs_bridge_concurrent_test` with two bound children interleaving legacy opens against one shared request endpoint. | `src/include/finte/abi.h`, `src/core/{process.c,pathsvc.c}`, `src/user/fs_svc.c`, `src/user/lib/{include/service.h,service.c}`, `src/user/init.c`, `tools/qemu_init_test.sh`, `sdk/examples/abi_probe.c`, `src/tests/test_main.c` | `make init-test`: `fs bridge legacy open/exec=OK`, `fs bridge concurrent=OK`, full FS RPC/restart/stop suite and `[init] PASS`; `make arm64-test` init/ABI stages pass; host ABI contract passes. |
| Portable arm64 heap reuse and page-accounting fix | Exposed and fixed arm64 non-PMM heap allocator: multi-page allocations (`fproc_t`, address spaces, fd tables, stacks) now come from a page-granular free-block list with first-fit splitting and address-ordered coalescing instead of bump-only allocation that leaked every freed multi-page block; the PMM free path is checked before heap bounds so UEFI PMM pages are reclaimed too. This removed the launch-time ownership exhaustion exposed by per-launch FS services on arm64 and keeps direct/UEFI ABI suites passing with stable churn PMM counts. | `src/arch/arm64/hal_arm64.c` | `make arm64-test`, `arm64-uefi-test`, `arm64-uefi-driver-test`, `arm64-driver-test`, `arm64-multi-smmu-test`, `arm64-smmu-test`, `arm64-gicv3-test` pass; `make linux-test`/`aout-test` pass; `make kernel` remains 392,960 bytes (<0x60000). |
| Documentation | Updated ABI/syscall/SDK/userlib/services/architecture/ADR-004/testing/security/README/UPDATE/status docs for `IPC_CAP_MSG`, kernel-managed per-launch FS services, reserved bridge slots, private reply endpoint caps, fail-closed unbound runtime paths, narrowed `pathsvc.c`, concurrent bridge test and arm64 allocator fix. | `docs/**`, `README.md` | `make docs-check` OK. |

## Implemented in this pass — policy mount composition and FS-service legacy bridge

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Composite mount namespace views | Extended `fnamespace_t` with a page-backed bounded mount table (`FINTE_NS_MAX_MOUNTS` 12): each entry maps a canonical virtual mount point to a real backend root with a per-mount rights ceiling. Longest virtual-prefix resolution maps virtual paths to canonical backend paths; containment and mount-root checks use the longest matching real target. Simple `finte_namespace_create_at` namespaces remain single-root fast paths; `release_namespace`/`finte_reset` free mount tables. Added `finte_namespace_compose`, `finte_namespace_resolve_cap`, `finte_namespace_contains_real`, `finte_namespace_is_mount_root`. | `src/include/finte/{base.h,object.h}`, `src/core/object.c`, `src/core/pathsvc.c` | Host `handles/generation` composite view assertions (prefix resolution, per-mount read/write ceilings, containment, mount roots, duplicate-vpath rejection, flow path resolver); kernel self-check and boot pass. |
| Policy-driven init views and FS service | Added ABI syscalls `FS_RESOLVE` (257), `NS_COMPOSE` (258), `FS_OPEN_CRED` (247), `FS_BIND` (259), userlib wrappers (`fs_resolve_cap`, `ns_compose`, `fs_open_cap_as`, `fs_bind`) and `FINTE_ABI_FEATURE_NS_MOUNTS`/`FS_BRIDGE` (mask `0x3ffff`; later extended to `0x7ffff` with `IPC_CAP_MSG`). `init.policy` supports `view <name>` / `mount <view> <vpath> <source-cap>` and `service ... view=<name>`; init composes `fsview` (`/` from cap0, `/tmp` and arbitrary `/data` from cap3), passes the composed view cap to `fs_svc`, and `fs_svc` resolves virtual paths through `FS_RESOLVE` with mount-specific rights. Missing writable cap on the exec probe falls back to a read-only root view. | `src/include/finte/{abi.h,process.h,pathsvc.h}`, `src/core/{pathsvc.c,process.c,object.c}`, `src/user/init.c`, `src/user/fs_svc.c`, `src/user/lib/{include/service.h,service.c}`, `src/ramdisk/init*.policy` | `make init-test`: `namespace views=1 OK`, `view mount /data=OK`, full FS RPC/restart/stop suite and `[init] PASS`; host/kernel tests 32 passed. |
| Legacy native/Linux caller routing | `FS_BIND` stores an explicit request/reply endpoint cap pair on the Flow (inherited by native/Linux fork/clone, validated SEND/RECV). When bound, native `open`/path `stat`/`exec`/`exec_args`/`dynsvc` and Linux `openat`/`stat`/`execve`/`uselib` route open/stat/ELF image reads through the user-space FS service; kernel bridge uses chunked path packets (bounded 96-byte paths), reply tags and object-bound file capabilities, applying client uid/gid checks through `FS_OPEN_CRED` and credential-aware path service open. At that pass unbound bootstrap/recovery/kernel-created flows retained the explicit `pathsvc.c` compatibility adapter (superseded by the later kernel-managed per-launch FS services and fail-closed unbound runtime paths). | `src/core/{pathsvc.c,process.c,pathsvc.h}`, `src/compat/linux_x86_64.c`, `src/user/fs_svc.c`, `src/user/lib/service.c` | Init QEMU `[init] fs bridge legacy open/exec=OK`: forked child drops all namespace caps, retains only bound FS endpoints + console, performs legacy open/read (plus create/write to `/tmp/bridge-write` when the FS service has a writable mount), then `exec_args("ucat.elf")` whose image load and file read both traverse the FS service and emit `Hello from the Finte ramdisk.`; the parent verifies bridge-created files through service RPC when writable, and read-only role invocations (for example `exec.elf` chaining into `init.elf`) exercise legacy open/read/exec through the bridge without write authority. |
| Documentation | Updated ABI/syscall/SDK/userlib/services/architecture/ADR-004/testing/security/README/UPDATE/status docs for composite mounts, policy grammar, `FS_RESOLVE`/`NS_COMPOSE`/`FS_BIND`/`FS_OPEN_CRED`, feature bits and the bound-vs-bootstrap path boundary. | `docs/**`, `README.md`, `docs/UPDATE.md` | `make docs-check` OK. |

## Implemented in this pass — per-Thread capability restrictions

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Per-Thread restriction metadata and central enforcement | Added immutable `fthread_t.cap_slots` (32-bit visible Flow capability-slot mask) and `cap_rights` (rights ceiling, default `FINTE_CAP_SLOTS_ALL`/`FINTE_R_ALL`). `finte_cap_check` applies the slot mask and intersects stored rights with the ceiling, returning effective narrowed rights; grants/derived copies preserve only effective rights; `finte_cap_install` selects visible free slots and narrows stored rights; `finte_cap_revoke` requires visible slot + effective `CONTROL`; `CAP_DROP`/cap-mask/direct namespace/console/signal/service scans honor restrictions. Added exact-slot fork copying (`finte_cap_install_cap_at`) so fork preserves capability indices and restriction masks; child Threads inherit/intersect creator masks. | `src/include/finte/{abi.h,base.h,object.h}`, `src/core/{cap.c,flow.c,process.c,verb.c,pathsvc.c,service.c}` | Host `flow threads/fuel` restriction assertions (effective rights, hidden slot denial, narrowed install, visible-only masking) and `ABI contract` pass; `make test` 32 passed. |
| Native ABI, userlib and SDK | `THREAD_CREATE` (231) accepts flag bit 0 `FINTE_THREAD_CREATE_RESTRICT` with a4 `cap_slots` and a5 `cap_rights`; invalid flag/rights bits are rejected, creators cannot widen their own restrictions, and `thread_create_restricted()` wraps the masked creation. Added `FINTE_ABI_FEATURE_THREAD_CAPS` (bit 15), extending the supported feature mask to `0xffff` (now `0x7ffff` with `NS_MOUNTS`/`FS_BRIDGE`/`IPC_CAP_MSG`); SDK probe requires it. Extended `thread.elf` on x86_64/arm64 with slot-restricted worker (hidden slot `flow_info`/`cap_drop` denial, no free visible slot install denial, nested-Thread inheritance) and rights-restricted worker (console WRITE denial, narrowed self-cap install), plus raw invalid-rights rejection. | `src/include/finte/abi.h`, `src/core/{flow.c,process.c}`, `src/user/lib/{include/thread.h,thread.c}`, `src/user/thread.c`, `src/tests/test_main.c`, `sdk/examples/abi_probe.c` | `make abi-test` `abi: PASS`/`thread=OK`; `make arm64-test` `arm64 abi: PASS`; `make sdk-test` `native SDK ABI test: OK`; host tests 32 passed; `make kernel` x86 BIOS kernel 388,544 bytes (<0x60000). |
| Documentation | Updated ABI/syscall/SDK/userlib/capability/Flow/Thread/ADR/testing/README/UPDATE/status docs for restriction masks, inheritance, install narrowing and feature bit `THREAD_CAPS`; per-Thread capability restrictions removed from deferred lists (private per-Thread capability tables were implemented in the following pass). | `docs/**`, `README.md`, `docs/UPDATE.md` | `make docs-check` OK. |

## Implemented in this pass — per-Thread signal state

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Per-Thread masks, altstack and saved handler frames | Moved blocked/saved signal masks, alternate-stack state, handler-return state and the saved trap frame from `fproc_t` to `fthread_t`; each Thread lazily allocates a 4 KiB signal-frame page released with the Thread. Native `SIGPROCMASK` (41) and `SIGRETURN` (13) now operate on the calling Thread, `THREAD_CREATE` inherits the creator's blocked mask, signal delivery checks the current Thread's mask, and fork/clone copy the creating Thread's mask/altstack state; exec clears the Thread's altstack/frame state while preserving its blocked mask. Process/Flow-wide actions and pending signals remain shared (per-Thread capability restrictions were added in the following pass). | `src/include/finte/{object.h,process.h}`, `src/core/{flow.c,process.c}`, `src/arch/x86_64/process.c`, `src/compat/linux_x86_64.c` | Host `ABI contract` and process tests pass; `make abi-test` `thread=OK`; `make arm64-test` `arm64 abi: PASS`; `make linux-test` `Linux musl test: OK`; `make kernel` x86 BIOS kernel 386,752 bytes (<0x60000). |
| Native and Linux compatibility tests | Extended `thread.elf` on x86_64/arm64 to inherit a blocked SIGUSR1 mask into a worker, unblock/send/receive SIGUSR1 on the worker only, and verify the main Thread's mask is preserved and restored across scheduling. Migrated Linux `rt_sigprocmask`, `rt_sigreturn`, `sigaltstack` and x86 Linux signal setup to the current compatibility Thread; added raw static fixture `tools/linux_sigthread.c` (`clone(CLONE_VM)` child verifies inherited mask/altstack, changes both independently and proves the parent state is unchanged) to `make linux-test`/initrd. Updated thread/syscall/userlib/SDK/testing/status/README/UPDATE docs. | `src/user/thread.c`, `tools/linux_sigthread.c`, `src/compat/linux_x86_64.c`, `Makefile`, `tools/qemu_linux_test.sh`, `docs/**`, `README.md`, `docs/UPDATE.md` | `thread.elf` passes on x86_64 and arm64; `make linux-test` requires `[linux-sigthread] perthread=1 OK`; `make test` 32 passed; `make docs-check` OK. |

## Implemented in this pass — per-Thread TLS base ABI

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Per-Thread TLS syscalls and wrappers | Added native syscalls 239 `THREAD_SET_TLS(base)` and 256 `THREAD_GET_TLS()` for the calling Thread's user TLS base (x86_64 IA32_FS_BASE / arm64 TPIDR_EL0). Non-zero bases must lie in the native user window; setting updates the Thread's saved `ctx->fs_base`/`initial_fs_base` and the current CPU register (`hal_user_set_fs`) so scheduler switches restore per-Thread values independently. New Threads start at TLS base 0. Added `thread_set_tls`/`thread_get_tls` wrappers in `thread.h`/`thread.c`. | `src/include/finte/{abi.h,process.h}`, `src/core/process.c`, `src/user/lib/{include/thread.h,thread.c}`, `src/tests/test_main.c` | Host `ABI contract` checks 239/256; `make abi-test` and `make arm64-test` pass with `thread.elf` (`[thread] OK`, `thread=OK`). |
| TLS ABI test and docs | Extended `thread.elf` to set distinct main/worker TLS bases, read actual FS/TPIDR-addressed memory on both architectures, verify isolation and main-base restoration after joining the worker, and reject non-user bases. Updated ABI/syscall/userlib/SDK/thread/testing/README/UPDATE docs; subsequent passes added per-Thread signal masks and capability restriction masks. | `src/user/thread.c`, `docs/**`, `README.md`, `docs/UPDATE.md` | `make test` 32 passed; `make abi-test` `[thread] OK`/`abi: PASS`; `make arm64-test` `arm64 boot test: OK`; `make kernel` x86 BIOS kernel 386,368 bytes (<0x60000); `make docs-check` OK. |

## Implemented in this pass — arm64 SMMU interrupt/error hardening and dual-instance validation

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| SMMU interrupt-line discovery | Extended `fplatform_smmu_t` with `pri_irq`, `sync_irq` and `gerr_irq` alongside `event_irq`. FDT parsing reads up to four wired SPI entries in EVTQ/PRIQ/CMD_SYNC/GERROR order; ACPI IORT parsing reads Event (+44), PRI (+48), GERROR (+52) and CMD_SYNC (+56) GSIVs when node length permits, leaving absent lines zero. Unknown `iommu-map` phandles remain dropped; IORT mappings with `id_minus1=0xffffffff` or unknown output references are skipped. | `src/include/finte/platform.h`, `src/platform/fdt.c`, `src/platform/acpi.c` | Host `platform discovery` checks four-line DTB/ACPI extraction, single-line nodes, unknown phandle skipping, IORT invalid-mapping skipping, malformed atomicity and 8/16/20-bit stream geometry; 32 host tests pass. |
| GIC shared lines and SMMU GERROR/rollback | GIC handler table increased to 16 entries and `gic_dispatch_irq` now invokes every handler registered on one INTID (shared/combined lines). SMMU registers event and GERROR handlers (one combined handler when the INTID matches), enables `IRQ_CTRL.EVENTQ_IRQEN|GERROR_IRQEN`, polls/acknowledges `GERROR`/`GERRORN`, logs `arm64 smmu: gerror=...`, and rolls back cmd/event/stream-table allocations on setup failure. Startup logs per-instance `arm64 smmu: irq evt=... pri=... sync=... gerr=...` and platform log reports `smmus=probed/total`. | `src/platform/arm64/gic.c`, `src/platform/arm64/smmu.c`, `src/arch/arm64/kmain_arm64.c` | Both arm64 driver tests log `arm64 smmu: irq evt=106 pri=107 sync=108 gerr=109`; existing DMA/fault/restart and full arm64 suites pass. |
| Live dual-SMMU probe test and CI/docs | Added `make arm64-multi-smmu-test` using QEMU `virt,gic-version=3` with two dynamic `arm-smmuv3,primary-bus=pcie.0,stage=2` devices, asserting `smmus=2/2`, per-instance IRQ lines `evt=148 pri=149 sync=150 gerr=151`, active mapped stream/event IRQ/fault/restart and the full arm64 suite. Generalized `tools/qemu_arm64_driver_test.sh` via `QEMU_ARM64_MACHINE`/`QEMU_ARM64_EXTRA_ARGS`/`EXPECT_SMMU_*`. Documented that QEMU's SMMUv3 model exposes wired IRQ outputs only, so live MSI/ITS and concurrent mapped streams on both SMMUs remain hardware/future validation. Updated CI, SMMU/arm64/testing/testing-matrix/README/UPDATE docs. | `tools/qemu_arm64_driver_test.sh`, `Makefile`, `.github/workflows/build.yml`, `docs/**`, `README.md`, `docs/UPDATE.md` | `make arm64-multi-smmu-test`: `arm64 SMMUv3 driver host test: OK`, `smmus=2/2`, `irq evt=148 pri=149 sync=150 gerr=151`, `driver edu0 iommu=OK`, `restart #1 OK`, `[init] PASS`, `arm64 abi: PASS`; `make arm64-driver-test`, `make arm64-uefi-driver-test`, `make test` and `make docs-check` pass. |

## Implemented in this pass — native Thread/Flow-group ring-3 ABI

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| User-mode Thread creation and execution | Added `fthread_t.user_entry/user_arg/user_stack`, `finte_flow_thread_create_user()` and architecture `enter_user_arg` entry paths (`um_enter_arg` on x86_64, `arm64_um_enter_arg` on AArch64) so `THREAD_CREATE` enters ring 3/EL0 with the Flow's shared address space/capabilities and `arg` in the first argument register. Entry/stack validation rejects non-executable entries, out-of-range/unaligned stacks and reserved flags; native process Flows use `FINTE_FLOW_MODE_PARALLEL` so Threads execute concurrently. `THREAD_JOIN` waits on the bounded per-Flow Thread record and copies the exit code; `THREAD_EXIT` exits only the calling Thread. `THREAD_SET_TLS` (239)/`THREAD_GET_TLS` (256) set/read the calling Thread's user TLS base (x86_64 FS base / arm64 TPIDR_EL0), updating the per-Thread context so scheduler switches restore each Thread's base independently; non-zero bases must be in the user window. | `src/include/finte/object.h`, `src/core/flow.c`, `src/core/process.c`, `src/include/finte/{process.h,abi.h}`, `src/user/lib/{include/thread.h,thread.c}`, `src/arch/x86_64/{process.c,usermode.S}`, `src/arch/arm64/{process.c,usermode.S}` | `make abi-test` / `make arm64-test`: `thread.elf` `[thread] OK` (including main/worker TLS base isolation and restore after switch), `abi] ... thread=OK ...`; arm64 4-CPU ABI suite PASS. |
| Process-exit/fault sibling cancellation and Flow control verbs | Process `exit` (60) and fatal Thread faults now cancel sibling Threads before Flow finalization (`proc_exit_flow`); default signal terminations use the same path. Added native syscalls `FLOW_SELF_CAP` (234), `FLOW_INFO_CAP` (235, 80-byte `finte_flow_info_t`), `FLOW_SUSPEND_CAP`/`RESUME_CAP`/`TERMINATE_CAP` (236-238) with capability checks (`READ`/`CONTROL`) and self-terminate immediate unwind. Flow-group caps get an explicit `READ|CONTROL|GRANT` allowed-rights mask. | `src/include/finte/abi.h`, `src/include/finte/process.h`, `src/core/{process.c,cap.c,flow.c}`, `src/include/finte/verb.h` | Host `ABI contract` checks syscall/struct/feature constants; SDK probe `flow=OK`; `thread.elf` capability denials/suspend/resume/terminate and exit codes. |
| Flow Group ring-3 verbs | Added `FLOW_GROUP_CREATE`/`ADD`/`REMOVE`/`COUNT`/`SUSPEND`/`RESUME`/`TERMINATE` (223-229) over capability-protected Flow Group objects. Group creation installs a group cap; add requires `CONTROL` on both group and target Flow caps; remove/count/suspend/resume/terminate enforce group rights and preserve no-authority membership semantics; group terminate of a calling-Flow member exits the caller last. | `src/core/process.c`, `src/include/finte/abi.h`, `src/include/finte/process.h`, `src/core/cap.c` | `thread.elf` child Flow capability transfer over a channel, group count/idempotent add/suspend/resume/terminate exit code/remove and wrong-cap denials on x86_64 and arm64. |
| Userlib wrappers, ABI probe and docs | Added `thread.h`/`thread.c` wrappers (`thread_create` trampoline, `thread_join`, `thread_exit`, `flow_*`, `flow_group_*`), `CAP_TYPE_FLOW`/`CAP_TYPE_FLOW_GROUP` and `CAP_RIGHT_EXEC/SIGNAL` constants; added `FINTE_ABI_FEATURE_THREADS`/`FLOW_GROUPS` (mask `0x7fff`); SDK probe requires them and checks Flow self-cap/info (`[sdk] flow=OK`); added `src/user/thread.c` `thread.elf` to the shared process ABI suite and updated `ABI_LINE`/arm64 markers. | `src/user/lib/{include/thread.h,include/service.h,thread.c}`, `src/user/thread.c`, `sdk/examples/abi_probe.c`, `src/core/process.c`, `src/tests/test_main.c`, `Makefile`, `tools/qemu_*.sh`, `docs/**`, `README.md` | `make test` 32 passed (extended `ABI contract`), `make sdk-test` `flow=OK`, `make abi-test`/`make arm64-test` pass; `make kernel` x86 BIOS image 386,240 bytes (<0x60000) after `flow.o`/`sched.o` `-Os` rules. |

## Previously implemented (retained)

- **Resource-bound namespaces:** `fnamespace_t` pool/real root views,
  `..` escape rejection, namespace-root resolution for open/stat/exec/uselib/
  dynsvc; `nsprobe.elf` x86/arm64 tests.
- **Least-privilege startup roles:** `fproc_role_t` / `finte_usermode_run_role()`,
  read-only native root namespace, shell RW, admin/test CONTROL, explicit Linux
  policy, launcher console capability.
- **Capability consistency:** per-object rights masks, `FINTE_R_GRANT` for
  channel attachments/service registration, console I/O gating, restricted
  `kill`, namespace CONTROL for swap/dynsvc, node-wide epoch revocation
  (`CAP_REVOKE` 23), native `cap_drop`/`cap_mask_type` + service wrappers.
- **File capability lifetime:** rename tracking, unlink invalidation, deleted
  OFD mmap rejection.
- **Lifecycle/waiter/pipes:** Flow waiter cleanup on external wake/abort,
  interruptible `waitpid`, channel release waiter wake/detach, process exit
  release (fds/maps/services) before reap, orphan reaping, service-scoped
  registry with exit cleanup, pipe OFD references across blocking waits.
- **Negative/failure paths:** malformed native ELF rejection, injected shell
  `pipe()`/`fork()` failures, console masking denial, namespace view/escape/
  write denial, service scope/exit cleanup.

## Verification executed

```text
make test
  32 passed, 0 failed (ABI contract validates 101-entry matrix)

./build/finte selfcheck
  [post] self-check PASS: 9 sections, 435 checks
  result     OK (9 sections, 435 checks, 0 failures)

make abi-test
  x86 process ABI test: OK
  [abi] ... fdtab=OK ... cap=OK service=OK ... dyn=OK libc=OK ...
  [conform] edges=OK
  [conform] matrix=101 arch=x86_64 OK
  [finter] compiled and running / [finter] OK
  [fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK tiles=24 checks=46 checksum=0x39463c58
  [fresco] OK
  abi] space=OK user=OK conform=OK finter=OK thread=OK fresco=OK ... blocked=OK
  abi: PASS

make arm64-test
  arm64 boot test: OK
  arm64 self-check: PASS (9 sections, 435 checks, 0 failures)
  [post] lockdep: locks=15 acquired=5251 violations=0 self-test=OK depth=0 bad=0->0
  arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK max=4 cpus=f
  arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=4 lockdep=OK status=OK
  arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=4 lockdep=OK status=OK
  [conform] edges=OK
  [conform] matrix=101 arch=arm64 OK
  [finter] compiled and running / [finter] OK
  [fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK tiles=24 checks=46 checksum=0x39463c58
  [fresco] OK
  [thread] OK / [init] abi=OK / [init] PASS / arm64 user: init.elf PASS
  arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported guard=OK
  arm64 abi: PASS

make fresco-host-test
  [fresco-host] math=OK 2d=OK 3d=OK rtt=OK parallel=OK snapshot=build/fresco_host.ppm checksum=0xdecb5e2e
  [fresco-host] PASS checks=135

make arm64-uefi-test
  arm64 UEFI test: OK
  [fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK tiles=24 checks=46 checksum=0x39463c58
  [fresco] OK / arm64 abi: PASS

make driver-test
  user-space driver host/VT-d test: OK
  [init] policy mode=selftest services=3
  [init] endpoint close=OK / endpoint peer-death=OK / endpoint tags/caps=OK
  [init] service audit=OK / abi=OK / service peer-death=OK
  [init] driver edu0 probe OK
  [init] driver edu0 iommu=OK
  [init] driver edu0 resources granted OK
  [init] driver edu0 resources released OK
  [init] driver edu0 restart #1 OK
  [init] PASS / [boot] init SUCCESS

make sdk-test
  native SDK ABI test: OK
  SDK app: built build/sdk_probe.elf and build/sdk_probe_arm64.elf
  [sdk] abi query=OK abi=1.0 max=270 features=0x7ffff
  [sdk] abi require=OK / reject=OK / tail=OK
  [sdk] endpoints/tags=OK / namespace=OK / service audit=OK / flow=OK
  [sdk] PASS / [boot] init SUCCESS

make iommu-test
  VT-d DMA isolation test: OK

make init-test
  user-space init/service supervisor test: OK
  [boot] starting user-space init (no kernel shell)
  [init] bootstrap-readonly=OK / namespace views=1 OK
  [init] policy mode=selftest services=2
  [init] echo RPC OK / echo sandbox=OK / fs RPC OK / fs stat RPC OK
  [init] fs write-denial=OK / service grant-denial=OK / auth probe=OK
  [init] endpoint close=OK / endpoint peer-death=OK / endpoint tags/caps=OK
  [init] service audit=OK / abi=OK
  [init] fs cap RPC OK / fs cap-readonly=OK / fs escape-denial=OK
  [init] fs cap-write-denial=OK / fs bridge legacy open/exec=OK
  [init] fs bridge concurrent=OK / service peer-death=OK
  [init] fs write RPC OK / fs rename RPC OK / fs unlink RPC OK
  [init] fs write-escape-denial=OK / view mount /data=OK
  [init] fs failure-recovery=OK / fs restart #1 OK
  [init] echo restart #1 OK / stopped services OK / PASS
  [boot] init SUCCESS

make usersh-test
  user-space sh pipeline/reboot test: OK
  build/usersh.log: sh: pipe failed / sh: fork failed / [usersh] sh exited (ok)
  counts.txt: wc: stdin lines=3 words=18 bytes=103

make linux-test
  Linux musl test: OK (including pthread/clone/futex, network stages,
  [linux-sigthread] perthread=1 OK, [linux-threads] clone_flow=1 tid=1 tls=1
  clear_tid=1 exit_group=1 OK, [linux-conform] edge=OK,
  [linux-conform] gap-syscalls=8 OK and
  [linux-neg] enosys=1 efault=1 escape=1 arch_gs=1 gate=1 OK)

make aout-test
  Linux 1.0 a.out test: OK (including aout_badentry rejection, no fault)

make qemu-test
  CLI boot test: OK
  [hw] selfcheck=OK sections=9 checks=435 failures=0
  [hw] smp stress=OK flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=4 lockdep=OK
  [hw] smp sustained=OK rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=4 lockdep=OK
  shell `finter`: [finter] compiled and running / [finter] OK
  shell `fresco`: [fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK tiles=24 checks=46 checksum=0x39463c58 / [fresco] OK
  [hw] PASS

make qemu-uefi-test
  UEFI CLI boot test: OK (includes shell `fresco` -> [fresco] OK)

make arm64-gicv3-test
  arm64 platform test (gicv3): OK
  arm64 platform: source=dtb ... gic=v3 ... gicr=0x80a0000 smmu=absent psci=hvc virtio=32
  arm64 timer: gic=v3 ticks=9
  arm64 self-check: PASS (9 sections, 435 checks, 0 failures)
  arm64 abi: PASS

make arm64-smmu-test
  arm64 platform test (smmu): OK
  arm64 platform: source=dtb ... gic=v3 ... smmu=probed ... virtio=32
  arm64 timer: gic=v3 ticks=9

make arm64-driver-test
  arm64 SMMUv3 driver host test: OK
  arm64 platform: source=dtb ... smmu=probed psci=hvc virtio=32 smmus=1/1 ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000
  arm64 smmu: active sid_bits=16 queue_log2=4 irq=106
  arm64 smmu: irq evt=106 pri=107 sync=108 gerr=109
  arm64 smmu: event irq intid=106
  arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000
  [init] driver edu0 probe OK / driver edu0 iommu=OK
  [init] driver edu0 resources granted OK / resources released OK
  [init] driver edu0 restart #1 OK / [init] PASS
  arm64 self-check: PASS (9 sections, 435 checks, 0 failures)
  arm64 user: init.elf PASS / arm64 procs: PASS / arm64 abi: PASS

make arm64-multi-smmu-test
  arm64 SMMUv3 driver host test: OK
  arm64 platform: source=dtb ... smmu=probed psci=hvc virtio=32 smmus=2/2 ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000
  arm64 smmu: active sid_bits=16 queue_log2=4 irq=148
  arm64 smmu: irq evt=148 pri=149 sync=150 gerr=151
  arm64 smmu: event irq intid=148
  arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000
  [init] driver edu0 probe OK / driver edu0 iommu=OK
  [init] driver edu0 resources granted OK / resources released OK
  [init] driver edu0 restart #1 OK / [init] PASS
  arm64 self-check: PASS (9 sections, 435 checks, 0 failures)
  arm64 user: init.elf PASS / arm64 procs: PASS / arm64 abi: PASS

make arm64-uefi-test
  arm64 UEFI test: OK
  arm64 platform: source=acpi ... gic=v2 ... gicc=0x8010000 smmu=absent psci=hvc virtio=32
  arm64 timer: gic=v2 ticks=9

make arm64-uefi-smmu-test
  arm64 UEFI test: OK
  arm64 platform: source=acpi ... gic=v3 ... gicr=0x80a0000 smmu=probed psci=hvc virtio=32
  arm64 timer: gic=v3 ticks=9

make arm64-uefi-driver-test
  arm64 UEFI test: OK
  arm64 platform: source=acpi ... gic=v3 ... smmu=probed psci=hvc virtio=32 ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000
  arm64 smmu: active sid_bits=16 queue_log2=4 irq=106
  arm64 smmu: event irq intid=106
  arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000
  [init] driver edu0 probe OK / driver edu0 iommu=OK
  [init] driver edu0 resources granted OK / resources released OK
  [init] driver edu0 restart #1 OK / [init] PASS
  arm64 self-check: PASS (9 sections, 435 checks, 0 failures)
  arm64 user: init.elf PASS / arm64 procs: PASS / arm64 abi: PASS

make account-test
  account isolation test: OK

make kernel
  x86 BIOS kernel: 388,352 bytes (< 0x60000); initrd: 191,172 bytes;
  initrd-linux: 194,816 bytes (< 192 KiB)

make finter
  finterc: examples/finter/demo.finter -> build/finter.elf (x86_64)
  finterc: examples/finter/demo.finter -> build/arm64/finter.elf (arm64)

make fresco / make initrd
  build/fresco.elf (x86_64 stripped ELF, 32,176 bytes)
  build/arm64/fresco.elf (AArch64 stripped ELF)
  [fresco] native test runs in both ABI suites and x86 shell

make docs-check
  docs consistency check: OK
```

Host `platform discovery` now additionally covers MCFG/DSDT PCIe ECAM/MMIO
parsing, DSDT ECAM fallback, IORT root-complex mappings to multiple SMMU
nodes (including skipped `id_minus1=0xffffffff` and unknown output-reference
entries), two-SMMU DTB iommu-map resolution with unknown-phandle dropping,
four-line DTB/ACPI event/PRI/SYNC/GERROR GSIV extraction, malformed table
atomicity, and stream-table geometry bounds (8..20-bit SID). Host
`filesystem service primitives` covers bounded ramfs mount/umount, read-only
namespace denial, write/stat, rename follow, escaped rename denial and unlink
invalidation; `handles/generation` covers composite mount resolution,
per-mount rights/containment, mount roots and duplicate-vpath rejection;
`make init-test` and the arm64/driver boots verify the scoped `/tmp` writable
namespace, policy `view`/`mount` composition, arbitrary `/data` mount, `fs`
write/rename/unlink/escape RPCs, `FS_BIND` legacy open/read/exec callers and
restart re-delegation.

## Still open / planned (not claimed complete)

- **Flow/Thread user ABI:** native Thread/Flow/Flow-group ring-3 verbs
  (`223-229`, `231-238`) and `<thread.h>` wrappers are implemented with
  capability checks, per-Thread exit/join codes, per-Thread TLS base
  (`THREAD_SET_TLS`/`GET_TLS`), per-Thread signal masks/altstack and saved
  signal frames, private per-Thread 32-slot capability tables copied from their
  creators with Thread-local FS bindings and capability restriction masks
  (visible slot mask + rights ceiling, inherited/intersected and enforced
  centrally), process-exit/fault sibling cancellation and Flow Group lifecycle
  over Flow capabilities; `thread.elf`, `linux-sigthread.elf` and
  `linux-threads.elf` cover them. Threads share the Flow address space and
  file table; group Fuel accounting/nesting and dedicated Thread objects
  remain future work.
- **Linux compatibility mapping:** x86_64 `clone(CLONE_VM)` threads run as
  native sibling Threads in one Parallel Flow (shared `fproc_t`/address
  space/fds/signal dispositions; per-Thread register/TLS/signal state and
  private copied capability tables/FS bindings; bounded by the 8-Thread Flow
  limit). `exit` is Thread-local and `exit_group` terminates the Flow;
  `CLONE_CHILD_CLEARTID` wakes futex waiters; ring-3 Linux remains
  x86_64-only with the bounded syscall surface documented in `docs/compat.md`.
- **Fault policy granularity:** current Thread fault/self-terminate policy
  terminates the whole Flow; kill-only-Thread or supervisor fault-event
  policies are future work.
- **Namespace/service architecture:** general client path/namespace policy,
  object-bound file capabilities, policy-composed mount views (`view`/`mount`
  and `NS_COMPOSE`, arbitrary virtual mount points with per-mount rights) and
  write/rename/unlink RPCs are implemented in the ring-3 filesystem service
  (`T4.2`). Launcher-managed per-role services bind explicit endpoints at
  reserved slots 30/31, and `FS_BIND` flows route legacy native/Linux
  open/stat/exec/dynsvc/uselib through the user-space service with private
  per-request reply endpoint caps; unbound or stale-bound runtime path calls
  fail closed. `pathsvc.c` is narrowed to low-level FS-service primitives and
  namespace helpers; direct initrd loading is limited to kernel launch
  bootstrap.
- **Capability model:** revocation is node-wide epoch revocation; no
  per-holder revocation domains/transitivity, no move semantics (file
  capabilities are passable over IPC via channel attachment, legacy OFD
  descriptors remain process-local). File handles follow renames and fail on
  unlink but do not preserve deleted file data like a true inode.
- **Resource lifecycle and SMP stress:** some fixed pools still have ad hoc
  rollback paths; console input is still a shared global line buffer with
  polling; work stealing remains disabled. A lightweight lock-order checker
  wraps every HAL spinlock; a deterministic 4-Flow/8-Thread 4-CPU stage and a
  sustained 64-round fresh-reset stage cover blocking channels, arenas,
  capability churn, page allocation/free and AP parking/quiescence in x86
  4-CPU `hwtest` and arm64 boot. Yield-based native mutex/semaphore/condition
  primitives are available in `sync.h` and tested across Threads; long-duration
  soak/fuzz stress, fork/sleep/migration stress and user-space CPU stress
  remain open.
- **User-space service architecture:** the native init/service supervisor
  (`T4.1`) and user-space filesystem service (`T4.2`) are implemented with
  capability bundles, policy input, service start/restart/stop,
  namespace-scoped discovery, authorization denial, object-bound file
  capabilities, path escape/write denial, scoped writable namespace
  delegation (`writable` policy flag, `/tmp` ramfs view), write/rename/unlink
  RPCs, service failure recovery and rename/replace file-capability tests; the
  dedicated init boot image bypasses the kernel shell on success. Policy
  `view`/`mount` composition builds composite namespace views; `fs_svc` uses
  `FS_RESOLVE` with per-mount rights, and launcher-installed per-role services
  plus `FS_BIND` route legacy native/Linux open/stat/exec callers over the
  service with private per-request reply endpoint caps. Unbound runtime path
  calls fail closed; `pathsvc.c` retains only low-level FS-service primitives
  and namespace helpers.
  The user-space driver framework/device manager (`T4.3`) is implemented with
  explicit MMIO/IRQ/DMA/queue/reset device rights, kernel registry and
  allowlisted x86 PCI (QEMU edu) discovery, a ring-3 driver host (`drvhost`)
  with VT-d DMA confinement and fault/restart containment. IPC endpoints and
  service discovery (`T4.4`) use paired endpoint objects, tagged messages,
  peer-close/death notifications and namespace-scoped fail-closed lookup. The
  native ABI/SDK stabilization (`T5.1`) freezes the v1.0 syscall/register/
  capability contract in `finte_abi.h`, adds `ABI_INFO` negotiation and ships a
  self-contained SDK with a QEMU-run sample app; remaining limits are separate
  unidirectional endpoint objects, move semantics, preemptive endpoint
  revocation, ring-3 status/value wrapper, dedicated Thread objects, wider
  driver/platform/SMMU enforcement coverage and later roadmap
  phase T5.4 governance noted in the driver/threat/platform docs. The
  compatibility runtime boundary (`T5.2`) is
  isolated under `src/compat/`: the capability persona translates through
  capability-checked adapters; the x86_64-only ring-3 ELF/a.out runtime has
  compile/runtime/persona guards, negative fixtures and arm64 explicit
  unsupported-policy tests; full POSIX/Linux compatibility remains out of
  scope, while bound Linux path callers use the same FS-service bridge as
  native callers. The platform layer and arm64
  discovery (`T5.3`) are implemented in `src/platform/`: bounded DTB/ACPI
  parsers select a fixed snapshot (DTB > ACPI > QEMU virt defaults) that feeds
  arm64 MMU/HAL/GICv2/GICv3/PSCI/virtio-mmio/SMMUv3 and PCIe discovery; host
  and QEMU GICv2/GICv3/SMMUv3 tests pass. The SMMUv3 follow-up adds two-level
  stream tables, stage-2 translation domains, event-queue fault readback,
  revoke/re-attach and PCIe edu enforcement under DTB (`arm64-driver-test`)
  and AAVMF ACPI (`arm64-uefi-driver-test`). ACPI MCFG/DSDT/IORT PCIe
  discovery, multi-SMMU/wider-SID geometry (8..20-bit), dynamic 39-bit IPA
  tables, explicit domain teardown, wired event/PRI/SYNC/GERROR line
  discovery, shared-line GERROR handling and polling fallback are implemented
  and host/QEMU tested. Live QEMU coverage includes one mapped 16-bit SMMU
  below 4 GiB and two live dynamic SMMUv3 instances discovered/probed with
  separate IRQ lines (`arm64-multi-smmu-test`); >4 GiB device DMA validation,
  concurrent mapped streams on both SMMUs, MSI/ITS (QEMU SMMUv3 has wired IRQ
  outputs only), wider-SID hardware and physical arm64/RPi5 validation remain
  open (`docs/fnka/drivers/arm64-smmu.md`).
- **Drivers/platform:** kernel-critical drivers remain kernel-resident (ATA/
  AHCI/NVMe/xHCI/virtio/console/input/network/filesystems); x86 VT-d protects
  driver windows and the user-space edu driver is tested under QEMU VT-d.
  arm64 has ACPI/DTB platform discovery (including MCFG/DSDT PCIe resources and
  IORT mappings), GICv2/GICv3 with minimal wired SPI registration, SMMUv3
  multi-instance discovery/probe, wider-SID dynamic stage-2 domains, domain
  teardown, wired event/GERROR interrupts with shared-line dispatch and
  polling fallback, and PCIe SMMUv3 DMA confinement for the same edu ring-3
  driver host under DTB (`make arm64-driver-test`), dual live dynamic-SMMU
  probe (`make arm64-multi-smmu-test`) and AAVMF ACPI
  (`make arm64-uefi-driver-test`): mapped DMA, unmapped fault,
  release/revoke/table free and restart re-attach; virtio-mmio and other
  devices remain pass-through. Live concurrent >4 GiB/multi-SMMU translation
  and wider-SID hardware validation, hotplug/bus matching, MSI/ITS and a
  user-space device-manager service remain future work.
  Physical arm64 validation is pending; Linux compatibility is x86_64-only for
  ELF/a.out and still partly separate from Flow capability accounting. The
  default interactive image keeps the kernel shell as recovery/debug CLI; the
  init-test/driver-test images prove shell-less init startup.
- **Governance:** ADR-001..005, coding standards, release engineering,
  hardware-validation checklist and `make docs-check` are in place and wired
  into README/CI. Remaining governance/CI expansion: optional ASan/UBSan
  builds, parser fuzz harnesses, long-duration soak/fuzz SMP stress beyond the
  deterministic 64-round stage and periodic status-matrix review as features
  land.
