# Finte

[![Build and release](https://github.com/ChidcGithub/Finte/actions/workflows/release.yml/badge.svg)](https://github.com/ChidcGithub/Finte/actions/workflows/release.yml)

**A finite, capability-first system core.** Linux-class responsibilities, a deliberately different shape.

Finte is a from-scratch x86_64/arm64 system core and a small CLI OS. It has its **own BIOS bootloader** and **own UEFI loaders**, runs the same core as a host simulator, and carries a Linux syscall personality on top. It is not a Linux clone: it replaces the parts of a kernel that shape how software is written.

```
        native flows              linux64 persona
             |                         |
             +-------- verbs ----------+
                          |
              caps | flows | channels | arenas
                          |
             fuel scheduler (2 bands)
                          |
                 HAL: host / x86_64 / arm64
```

## Status

- **v0.3.1** (nickname **base**), built as `0.3.1-<short commit>`, 32 host tests passing on Linux/WSL and Windows.
- **Own boot path**, no GRUB: 512-byte MBR boot sector + CHS stage2 for BIOS, PE32+ UEFI loaders for x86_64 and arm64, and FAT ESPs. `make images` produces x86_64 BIOS/UEFI hybrid media and arm64 UEFI ISO/IMG media.
- **Boots in QEMU** under SeaBIOS and OVMF, and runs a **CLI shell** with VGA text (BIOS) or a GOP framebuffer (UEFI).
- **Startup POST** checks boot protocol, boot info, CPU mode, GDT/IDT, kernel mapping, TSC and heap, then runs **435 core checks** (9 sections) before the shell starts.
- **Disk manager** with MBR/GPT partitions, ATA PIO (BIOS), AHCI (UEFI; firmware Block I/O only if `fw_services`), writable **lfc1 v5** with mode/uid/gid/mtime metadata, a data redo record and incremental sync, writable **ext4** for extent volumes with a clean journal, writable **FAT32**, and writable **NTFS** files (resident and allocated non-resident data). An 8-entry read cache, superblock-last sync, host `lfc1ck.py` validation/compaction, and capability-backed file handles.
- **Networking**: PCI configuration space discovery of the AMD PCnet-PCI NIC, a polled Ethernet driver, ARP, IPv4, ICMP echo, a DHCP client, DNS A-record resolution, IPv6 link-local addressing, NDP neighbor solicitation/advertisement, and TCP/UDP sockets over both families, including TCP listeners and loopback delivery. The shell's `net` command prints the MAC/address, runs DHCP or configures a static IPv4 address, sets the resolver, resolves host names, resolves ARP, pings, and runs a TCP exchange. Native `socket`/`bind`/`connect`/`sendto`/`recvfrom`/`recvmsg`/`poll` syscalls expose TCP and UDP to user programs; the Linux persona also has `listen`/`accept`/`accept4` and AF_INET6, so a musl program can run IPv4 or IPv6 loopback servers. `netuser` and `netudp` run ring-3 clients (`user net.elf`, `user udp.c`). `make net-test` obtains a QEMU DHCP lease, then runs both clients against host loopback peers; `make linux-test` runs musl IPv4 TCP, IPv6 TCP/UDP and `getaddrinfo` checks; `make net-iommu-test` runs the same exchange with the NIC behind a VT-d second-level domain.
- **Static and dynamic Linux userspace (x86_64-only, isolated runtime)**: the `linux` shell command runs real static-pie musl binaries and dynamically linked musl binaries in a private ring-3 address space with a Linux initial stack/auxv, `syscall` entry, FS-based TLS, `clone(CLONE_VM)` threads and a scheduler-backed `futex` wait/wake queue. Linux `clone(CLONE_VM)` threads are native sibling `fthread_t`s in one Parallel Flow sharing the process object, address space and descriptor table (bounded by the Flow Thread limit of 8), with private per-Thread register/TLS/signal/capability context, thread-only `exit`, process-wide `exit_group`, `CLONE_CHILD_CLEARTID` futex wake and scheduler-backed futex wait/wake. Compatibility code lives in `src/compat/` behind compile/persona/architecture guards; `make linux-test` also runs `linux_negative.elf` for ENOSYS/EFAULT/path-escape/ARCH_SET_GS/native-gate rejection, and arm64 explicitly reports ring-3 Linux ELF/a.out unsupported. `openat`/`read`/`fstat` and file-backed `mmap` work against initrd and disk files; `execve` replaces the image, standard non-PIE ET_EXEC images load at `0x400000`, and `PT_INTERP` loads `/lib/ld-musl-x86_64.so.1` from the mounted disk, the musl loader opens/maps `/lib/libfoo.so` through the file-backed syscalls and finds `/opt/finte/lib/libbar.so` through `/etc/ld-musl-x86_64.path`, and the initial stack top is randomized over a 16 MiB window. `make linux-test` validates a musl hello (TLS/malloc/clock/getrandom/file mmap), an `execve` transition, dynamic, shared-library and non-PIE+configured-path musl programs, a `pthread_create`/`pthread_join`, a raw `clone(CLONE_VM)` per-Thread signal-mask/altstack isolation probe (`linux-sigthread.elf`), a raw multi-Thread Flow probe (`linux-threads.elf`: per-Thread tid/TLS, `CLONE_*_SETTID`, `CLONE_CHILD_CLEARTID` futex wake, thread-only `exit` and process-wide `exit_group`), a ring-3 Linux syscall gap and failure probe (`linux-conform.elf`: `dup`/`dup2`/`fcntl`/`readv`/`pread64`/`pwrite64`/`gettimeofday`/`readlink=EINVAL`, plus `[linux-conform] edge=OK` `EBADF`/`EFAULT`/`EINVAL` buffer/pointer/offset/fcntl/wide-fd/lseek/clock/ioctl semantics), a `fork`/`wait4`/`SIGUSR1` exchange, `SA_SIGINFO`/`sigaltstack`, a two-waiter `FUTEX_WAIT`/`FUTEX_WAKE` contention test, and a musl `getaddrinfo`/UDP exchange. Every `FINTE_NR_*` ring-3 Linux syscall enum entry has an explicit handler; the per-number x86_64/arm64 matrix is in [docs/syscall-matrix.md](docs/syscall-matrix.md). This is separate from the older capability-flow `compat` persona.
- **Linux 1.0 i386 a.out binaries**: `linux <file> [args...]` detects OMAGIC/ZMAGIC/QMAGIC `a.out` images and enters 32-bit compatibility mode through `int 0x80` with the Linux 1.0 syscall numbers and stack layout. `uselib` loads fixed-address a.out shared libraries, so unmodified 1994 SLS 1.05 binaries (`echo`, `cal`, `hexdump`) run with their original `ld.so` and `libc.so.4.5.23`. `make aout-test` checks those binaries plus generated QMAGIC probes, including timer preemption in compatibility mode. The same `linux` command still handles x86_64 static/dynamic musl ELF binaries. See [docs/compat.md](docs/compat.md).
- **Finter programming language**: a small, unique, line-oriented block-ended language (`fn`, `bind`, `when`/`else`, `while`, `repeat`, `say`/`emit`, `end`) documented in [docs/finter.md](docs/finter.md). `tools/finterc.py` is an ahead-of-time compiler that emits native ELF64 machine-code executables for x86_64 and arm64 using Finte syscalls directly; there is no bytecode interpreter. It supports compile-time `import` modules, 1-D arrays (`[..]`, `array`, indexing, `len`), built-in `abs`/`min`/`max`/`clamp`, shorthand syntax (`elif`, `+=`, `++`, ternary `?:`), built-in loop/built-in statements (`for ... to ... by`, `for v in array`, `break`/`continue`, `swap`, `assert`, `exit`), integer native FFI and built-in `gfx_*`/`track_*` Fresco runtime functions shipped in `libfinte.a` (no per-game bridge files). `make finter` builds the demo for both architectures, compiled `finter.elf` is included in native initrds and exercised by the x86_64/arm64 ABI suites (`finter=OK`, `[finter] OK`), the x86 shell exposes `finter`, and `make finter-test` runs the QEMU checks. Examples are in `examples/finter/`; the compiler, reference and examples are packaged in the SDK under `finter/`.
- **Fresco Grand Prix (Finter + Fresco racing game)**: a complete 3-lap full-colour 3D arcade racer for Finte UEFI GOP under `examples/racing/` with **four selectable circuits** (Sunset Circuit, Harbor GP, Alpine Twist, Canyon Run — closed straight/arc layouts with chicanes, 90° street corners, switchbacks and hairpins, each with its own palette, road width, scenery and minimap) and **smarter AI rivals** that follow per-track racing lines, brake for corners using curvature-based speed profiles, overtake and hold their lane side-by-side. `race.finter` is pure Finter: it implements the game loop, release-aware input, fixed-point physics, AI/laps/ranking and pure-pursuit autopilot, and calls Finter's built-in `gfx_*`/`track_*` runtime in `libfinte.a` (no per-game bridge file) to render the selected track, cars, arch/trees/shadows/sky and HUD with Fresco at 256x160 on accelerated machines or a compact 160x100 layout on emulated TCG, blitted to the UEFI GOP framebuffer with aspect-preserving upscaling. The kernel adds capability-checked console `FCNTL` commands `100-104` (text cells, poll, release-aware key events) and `110-113` (GOP graphics info/begin/blit/end), with no new syscall numbers. `make race-image` builds the hybrid UEFI image `build/finte-race.img`; run it with `examples/racing/run.ps1` (Windows QEMU, OVMF discovery, WHPX auto-detect with TCG fallback) or `examples/racing/run.sh` (WSL/Linux, KVM or TCG). See [examples/racing/README.md](examples/racing/README.md).
- **Fresco 2D/3D rendering engine**: a standalone software renderer in `src/user/lib/fresco.c` with an immutable command-buffer API (`fresco.h`) and tile-parallel execution designed for multi-core CPUs. It provides 2D rectangles/sprites/lines/circles, blend modes, transforms, nearest/linear sampling with clamp/repeat/mirror wrap, 3D indexed meshes, perspective/ortho cameras, homogeneous clipping, perspective-correct interpolation, depth test/write/bias, culling, scissor, vertex colors, textures, ambient/directional/point lighting, Lambert/Phong shading, emissive/opacity and render-to-texture. `fre_render_parallel()` builds one immutable render plan and hands disjoint tile jobs to any runner; sequential and parallel output (color+depth) is byte-identical. Built into `libfinte.a` for x86_64/arm64 with SSE2/FP support (arm64 adds FP/SIMD context save/restore and `CPACR_EL1.FPEN` on all CPUs); native `fresco.elf` runs in both ABI suites (`fresco=OK`, `[fresco] OK`, same cross-architecture checksum), the x86 shell has `fresco`, and `make fresco-host-test` runs a 135-assertion host/pthread snapshot test. See [docs/fresco.md](docs/fresco.md).
- **Native user library and SDK (ABI v1.0)**: `build/libfinte.a` provides freestanding string, formatted-output, malloc/free, file/pipe/process, capability/service/device and syscall wrappers plus a `crt0` that calls `main(argc, argv)`; it also contains the Fresco renderer (`fresco.h`). The native ABI is frozen at v1.0 independently of the kernel release via `finte_abi.h` and syscall `222` (`ABI_INFO`: major/minor/feature/size negotiation with rejection of unknown majors/features/short buffers and zero-filled forward tail). `make sdk` packages headers, both architectures' archives, linker scripts, example source, docs and manifest under `build/finte-sdk/`; `make sdk-test` compiles the example from SDK-only paths for x86_64+aarch64 with `-Werror` and boots it shell-less in QEMU, checking negotiation, endpoint/tag IPC, namespace policy, service audit and native Flow-info markers. The native ABI v1.0 also exposes capability-checked Thread/Flow/Flow-group verbs (`THREAD_CREATE`/`JOIN`/`EXIT` 231-233, `FLOW_SELF_CAP`/`FLOW_INFO_CAP`/`FLOW_SUSPEND_CAP`/`FLOW_RESUME_CAP`/`FLOW_TERMINATE_CAP` 234-238, `FLOW_GROUP_*` 223-229, `THREAD_SET_TLS`/`GET_TLS` 239/256) with `thread.h` userlib wrappers (`thread_create_restricted` enables per-Thread capability slot/rights ceilings) and `FINTE_ABI_FEATURE_THREADS`/`FINTE_ABI_FEATURE_FLOW_GROUPS`/`FINTE_ABI_FEATURE_THREAD_CAPS`/`FINTE_ABI_FEATURE_NS_MOUNTS`/`FINTE_ABI_FEATURE_FS_BRIDGE`/`FINTE_ABI_FEATURE_IPC_CAP_MSG` (supported feature mask `0x7ffff`). Native user process Flows run in Parallel mode so created Threads can execute concurrently while sharing the Flow address space and file table; each Thread owns a private 32-slot capability table copied from its creator at `THREAD_CREATE` (with optional irreversible slot/rights restriction masks), independent per-Thread TLS bases, and blocked signal masks (inherited at `THREAD_CREATE`, changed through raw `SIGPROCMASK`; actions and pending signals stay Flow-wide); drops/installs in one Thread do not affect siblings, and process exit or fatal Thread faults terminate all sibling Threads. The freestanding user library also includes cooperative atomic mutex, semaphore and condition-variable primitives (`sync.h`) plus `thread_yield()`, exercised across worker Threads in `thread.elf` on both x86_64 and arm64. The native `wc` and `ucat` apps read files or stdin using buffered `FILE` streams. The canonical 101-syscall native ABI conformance matrix (`src/include/finte/syscall_matrix.h`, documented per number in [docs/syscall-matrix.md](docs/syscall-matrix.md)) is exercised by `conform.elf` on both x86_64 and arm64 inside the process ABI suite; it also runs semantic edge probes (`[conform] edges=OK`) covering wide capability-index and rights/flags/capacity rejection, data-only receive capability cleanup/rollback, invalid output pointers, short `ABI_INFO` buffers/unknown features, endpoint right validation and native read/write pointer-fault no-consumption. See [docs/sdk.md](docs/sdk.md), [docs/abi.md](docs/abi.md), [docs/syscall-matrix.md](docs/syscall-matrix.md) and [docs/userlib.md](docs/userlib.md).
- **User-space shell and pipelines**: `src/user/sh.c` is a native ring-3 shell with pipelines (`|`), `<`/`>` redirection, `fork`/`exec_args`/`waitpid`, `dup2`, console input, `sync` and `exit`. `make usersh-test` boots straight into `sh.elf` with an lfc1 root mounted at `/`, runs `ucat hello.txt | wc > counts.txt`, syncs, and proves the result survives a reboot (`wc: stdin lines=3 words=18 bytes=103`). The test also reads the persisted file back on a second boot.
- **User-space init/service manager and filesystem service**: `src/user/init.c` reads `/init.policy` from the read-only bootstrap namespace and supervises capability-bundled native services. The kernel launches it as an ordinary ring-3 process with `FPROC_ROLE_INIT` (read-only root namespace + write-only console + device-manager cap + scoped `/tmp` writable namespace for filesystem-service delegation); services get only narrowed request/reply channel caps plus read-only namespace, and the policy `writable` flag preserves the scoped writable view only for `fs_svc`. `fs_svc.elf` is a ring-3 filesystem service that performs virtual-path normalization/escape rejection itself, resolves composite mount views via `FS_RESOLVE` (per-mount READ/WRITE ceilings; policy `view`/`mount` composes `/`, `/tmp` and arbitrary `/data` from init's namespace caps), returns object-bound file capabilities/stat data over IPC (`FS_NS_ROOT`/`FS_OPEN`/`FS_OPEN_CRED`/`FS_STAT`/`FD_FROM_CAP`), and serves bounded write, rename and unlink RPCs (`FS_RENAME`/`FS_UNLINK`). The kernel launcher starts a per-launch ring-3 `fs_svc` with an explicit role view (read-only root for app roles, read-only root + writable `/tmp` for init, writable root for shell/admin/Linux roles), installs client request/reply endpoint caps at reserved slots 30/31, and binds them to the target Flow; every runtime legacy native/Linux open/stat/exec/dynsvc/uselib path call traverses the service over chunked packets and private per-request reply endpoint caps (fail-closed if unbound or stale). `src/core/pathsvc.c` is narrowed to low-level FS-service primitives and namespace helpers; direct initrd loading remains only as the kernel launch bootstrap for the initial process image and the FS service itself. Init's policy `fs` service additionally serves `FS_BIND` clients and its selftest proves a namespace-cap-free child executes `ucat.elf`, concurrent bound readers succeed, and service auth probes are denied. Tests cover capability-bundle denial, file-capability read-only/write/escape denial, writable write/rename/unlink/escape RPCs, mount composition and arbitrary `/data` mount, legacy open/exec and concurrent bridges, service kill/failure recovery, restart with fresh endpoints and writable re-delegation, and namespace-scoped discovery. `make init-test` boots a dedicated image directly into init with no kernel shell and powers off on `[init] PASS`; normal boot keeps the shell as recovery/debug CLI.
- **IPC endpoints, tags and service discovery**: paired `FINTE_NODE_ENDPOINT` capabilities provide independent send/recv/control rights, close/peer-death wakeups and deterministic queued-capability release. Native syscalls 215-219 add tagged messages/capability replies, endpoint pair creation, channel info flags and endpoint close; the init supervisor uses paired endpoint request/reply channels with server-only rights, and echo/fs/driver services echo RPC tags. Service lookup is namespace-scoped, owner-replacement-checked and fails closed when an endpoint peer dies, with kernel audit counters. Host, kernel self-check and `make init-test`/`make driver-test` cover endpoint close/peer-death/tags/caps and service fail-closed cleanup.
- **User-space driver host and device manager**: the kernel device registry/manager (`src/core/device.c`) grants explicit device resource capabilities (`MMIO`, `IRQ`, `DMA`, `QUEUE`, `RESET`) to an isolated ring-3 driver host (`drvhost.elf`) under init. The first non-critical driver drives the QEMU `edu` device with VT-d-confined DMA (x86) or SMMUv3-confined DMA (arm64 DTB/ACPI PCIe), a restricted-rights child denial probe, kill/restart grant release/reclaim, and `DEV_FAULT_INFO` unmapped-DMA fault verification. `make driver-test` boots Q35 + Intel VT-d + `edu` shell-less into init and checks `driver edu0 probe OK`/`iommu=OK`/`resources granted OK`/`resources released OK`/`restart #1 OK`; `make arm64-driver-test` (DTB) and `make arm64-uefi-driver-test` (AAVMF ACPI MCFG/DSDT/IORT) run the same driver host under `virt,highmem=off,iommu=smmuv3` with PCIe `edu`, proving SMMUv3 stage-2 mapped DMA, wired event IRQ delivery (`event irq intid=106`), per-instance interrupt-line discovery (`evt=106 pri=107 sync=108 gerr=109`), an unmapped-DMA translation fault (`0x3f000000`), domain table teardown/revoke on kill and re-attach on restart. `make arm64-multi-smmu-test` boots two live dynamic SMMUv3 instances (`smmus=2/2`, `evt=148 pri=149 sync=150 gerr=151`) and verifies dual discovery/probe plus the mapped `edu` stream path.
- **Shell** with `cd`/`pwd`, `write`, `mkdir`, `rm`, `touch`, `cp`, `mv`, `head`, `tail`, `wc`, `hexdump`, `tree`, `df`, `sync`, history, arrows, home/end/delete and tab completion, in addition to the diagnostic commands.
- **Accounts and sessions**: `/etc/passwd` and `/etc/shadow` (SHA-256 passwords), `login`/`logout`/`id`/`whoami`, per-session uid/gid, home-directory selection, and owner/group/other checks on shell file operations. New files and directories inherit the session owner on lfc1/ext4; FAT/NTFS do not store POSIX ownership. `make account-test` boots a two-user lfc1 image and proves that neither user can read, list or write the other's home.
- **Timer preemption**: PIT at 100 Hz on the x86 BSP, calibrated LAPIC timers on x86 APs, and the AArch64 generic timer through GICv2 PPI 30. Flows run with interrupts enabled; the scheduler and verb dispatcher run with them off. The `preempt` command proves two non-yielding flows make progress.
- **Flow execution model**: each Flow owns a bounded set of `fthread_t`s with per-Thread context, stack, CPU affinity, ID, scheduling state, private capability table and runtime accounting; Fuel, lifecycle state and immutable Serial/Parallel mode stay on the Flow. Explicit `CREATED`/`SUSPENDED`/`TERMINATING`/`DEAD` states, joinable Threads, shared Fuel, suspend/resume, quiescent termination, whole-Flow fault escalation and authority-free Flow Groups are implemented and tested; native Thread/Flow/Flow-group ring-3 verbs, `<thread.h>` wrappers, per-Thread TLS bases, per-Thread blocked signal masks and saved signal frames (plus per-Thread Linux-compatibility altstacks), and private per-Thread capability tables with per-Thread slot/rights restriction masks (`THREAD_CREATE` flag bit 0 / `thread_create_restricted`) are implemented (`thread.elf` on x86_64 and arm64; `linux-sigthread.elf` in `make linux-test`).
- **SMP / multi-core scheduling**: a SIPI trampoline starts up to 8 CPUs, each with per-CPU thread run queues and locks, local APIC timers, idle IPIs and a per-CPU GDT/TSS. `finte_sched_migrate()` moves flows between CPUs; work-stealing code exists but is currently disabled (`smp` reports `steals=0`). Per-CPU page/stack caches reduce allocator contention. A global core object lock still serializes verbs while flows compute in parallel, while a lightweight lock-order dependency checker (`src/core/lockdep.c`) wraps every HAL spinlock and reports recursive/unbalanced acquisitions and lock-order cycles. A deterministic 4-Flow/8-Thread stress stage (`src/core/stress.c`) exercises blocking channels, arena/capability churn and page allocation/free on 4 CPUs in both x86 `hwtest` and arm64 boot with lockdep verification; a sustained stage repeats the complete workload across 64 freshly reset core rounds, and `finte_run()` parks APs outside run-queue/core paths before returning so callers can safely reset/reuse state. `smp` shows per-CPU ticks, IPIs, switches, steals and migrations.
- **Color console**: the VGA text and GOP framebuffer consoles parse ANSI SGR sequences (`30`–`37`, `90`–`97`, bold) and expose a `color` palette command. Shell prompts, errors and results use color on real hardware as well as in QEMU.
- **Scrollback**: both consoles keep a 512-line text history. `PageUp`/`PageDown`, `Shift+Up/Down`, `Home`/`End` and the PS/2 mouse wheel scroll it; any other key returns to the live prompt. `help` prints a compact multi-column command grid, and `help -v` keeps the description list.
- **Boot logo and visible shutdown**: the shell prints a cyan `Finte` ASCII logo after POST. `shutdown` walks through a staged checklist — shell, idle CPUs, disk flush, timer preemption, interrupts — with short pauses, then powers off.
- **Native CAS**: `cas` parses polynomial expressions with exact rational coefficients and simplifies, differentiates (`cas diff`) or evaluates (`cas eval`) them entirely in the kernel — no external tools, no floating point.
- **Startup performance**: the GOP console draws glyphs with packed 64-bit stores and skips clearing rows that are already blank. With serial disabled, the BIOS path reaches the shell in about 0.8 seconds; UEFI wall time is dominated by OVMF firmware.
- **Isolated user processes**: `user`, `procs` and `services` load ELF64 programs into private 4 KiB page tables at 4 GiB, with the low identity map supervisor-only. Each process has its own code, data and page-scoped arena window; `procs` runs four of them concurrently and demonstrates message passing, shared memory, monotonic time, `sleep`, preemptive round-robin scheduling, page-level arena caps, and process-kill on a kernel-memory fault. The same demo now runs on x86_64 ring 3 (`int 0x80`) and arm64 EL0 (`svc #0`).
- **Shared process core**: ELF loading, user-copy validation, syscall dispatch, fault policy, demand-paged anonymous and file-backed mappings, `mincore`, `MADV_PAGEOUT`, raw-block swap, dynamic per-process fd tables with shared open-file descriptions, `dup`/`dup2`/`fcntl(F_DUPFD)`, `mmap`/`munmap`, copy-on-write `fork`, `waitpid` with child reaping, `exec`, per-Thread blocked signal masks (and Linux-compat altstacks) with process-wide actions and pending sets, default actions, SIGSTOP/SIGCONT job control, process groups with `setpgid`/`getpgrp` and group `kill`/`waitpid`, SIGALRM and CPU-time interval timers (`alarm`/`setitimer`/`getitimer`), user-to-user cap transfer, a capability-based service registry, fixed-address ET_DYN shared-object loading, native multi-Thread user processes with per-Thread exit/join, TLS, signal state and capability restriction masks and fatal-fault/process-exit sibling cancellation, capability-checked Flow lifecycle and Flow Group operations, and the `init`/`procs` orchestration live in `src/core/process.c`; x86_64 and arm64 keep only page-table, root-switch, trap-frame and EL0/ring-3 entry backends.
- **Flow-owned address spaces**: a refcounted `faddr_space_t` is owned by the Flow. Flow exit queues it for release after switching to the scheduler root, so page tables are freed even if the caller forgets `proc_destroy()`. arm64 uses per-process ASIDs and ASID/TLB invalidation; x86_64 relies on non-global user PTEs and CR3 reload on every root switch. User pages are RX/RW-NX with read-only code mappings.
- **3-strike watchdog**: unexpected user faults, scheduler deadlocks and disk-sync failures add a strike. On the third, the kernel prints a red panic and powers off. `selfcheck` and the expected `procs` fault are excluded. `watchdog` shows the state, `watchdog test` injects a strike, and `watchdog reset` clears it.
- **Portable HAL and platform layer**: the core builds against a platform-neutral `finte/hal.h`; `src/platform/` contains bounded DTB and ACPI (RSDP/XSDT/RSDT, MADT/SPCR/MCFG/IORT, FADT/DSDT PCI0 resource templates) parsers plus a fixed platform snapshot selected as DTB > ACPI > QEMU virt defaults. The x86_64 backend keeps VGA/GOP, PIT/LAPIC/TSC, CR3 and ATA/AHCI; the arm64 backend has an 8 GiB MMU identity map, exception vectors, GICv2/GICv3 from discovered bases with minimal wired SPI registration, generic timer IRQ, PSCI CPU_ON (HVC/SMC and function IDs from DTB), per-CPU state, EL0 processes with `svc #0`, multi-instance SMMUv3 discovery/probe plus a bounded stage-2/stream-table DMA driver (DTB PCIe ECAM/MMIO/`iommu-map` or ACPI MCFG/DSDT/IORT mappings, sparse 8..20-bit SID stream tables, dynamic 39-bit IPA stage-2 tables, explicit domain teardown, wired SPI/polled event queues, revoke/re-attach), and a legacy/modern virtio-mmio block driver enumerated from platform discovery. `make arm64-test` runs 4 CPUs with DTB discovery, the 435 core checks, MMU/timer/SMP probes, per-CPU flow distribution, a 4-CPU Serial/Parallel/shared-Fuel Flow test, the deterministic 4-CPU SMP stress/lockdep stage (`arm64 smp stress: flows=4 workers=8 ... lockdep=OK status=OK`), a sustained 64-round stage (`arm64 smp stress sustained: rounds=64 ... roundtrips=6144 ... lockdep=OK status=OK`), `init.elf` at EL0 and the full `procs` IPC demo. `make arm64-gicv3-test`, `make arm64-smmu-test`, `make arm64-driver-test`, `make arm64-multi-smmu-test` and `make arm64-uefi-driver-test` cover GICv3, SMMUv3 probe, dual dynamic-SMMU discovery/probe, interrupt-line discovery/shared dispatch/GERROR handling, and SMMUv3/PCIe `edu` DMA fault/revoke/restart under DTB and AAVMF ACPI; `make arm64-uefi-test` and `make arm64-uefi-smmu-test` run ACPI GICv2/GICv3 (+IORT) under AAVMF; `make arm64-disk-test` and `make arm64-uefi-disk-test` mount lfc1/ext4/NTFS over virtio. Live qemu tests cover one mapped 16-bit SMMU below 4 GiB and two probed dynamic SMMUv3 instances; >4 GiB device DMA, MSI/ITS (QEMU SMMUv3 has wired IRQ lines only), wider-SID hardware and physical arm64 validation remain open.
- **Ring 3 / ELF64**: `user` loads `init.elf` from the initrd as an isolated process, enters CPL3 through a GDT/TSS and `int 0x80` gate, and returns to the shell when the process exits.
- **Boot Protocol v1**: x86 BIOS, x86 UEFI and arm64 UEFI produce one validated structure with kernel/ramdisk, E820 or UEFI memory map, ACPI/DTB, modules and framebuffer. Both UEFI loaders call `ExitBootServices`; the kernel no longer uses firmware Block I/O or ConIn. arm64 consumes ACPI/DTB through the platform layer (bounded FDT/ACPI MADT/SPCR/MCFG/IORT and DSDT PCI0 resource templates, not a general AML interpreter; QEMU ACPI-only virtio-mmio uses the platform board default list).
- **Physical page allocator**: PMM consumes the v1 memory map, reserves the kernel, ramdisk/modules, boot info, descriptor arrays, ACPI/DTB, framebuffer and page tables, and backs `hal_pages_alloc/free`. Flow stacks and process page tables return to the PMM on teardown; the static heaps and stack caches remain only as a no-boot-info fallback. `make test` includes a churn/fragmentation suite.
- Runs the **same producer/transform/sink pipeline** in the host simulator and on the metal image.
- Runs the **Linux x86_64 persona** in both environments.
- Native Windows host build uses Win32 fibers; Linux uses `ucontext`.

**Physical-hardware status:** verified under QEMU BIOS/UEFI/arm64 `virt`,
VMware UEFI and a physical x86_64 machine (`hwtest`). The UEFI path has native
AHCI, polled NVMe and xHCI USB HID/storage. arm64 discovery/GICv3/SMMUv3
probe and the SMMUv3/PCIe edu DMA confinement path are validated on QEMU
only; physical arm64 validation remains pending (checklist in
[hardware-validation.md](docs/hardware-validation.md)). A production Secure
Boot signing key exists outside the tree; tagged and nightly CI media are
signed when the release secrets are configured, while local default builds are
unsigned. Sign the loader and enroll its certificate, or disable Secure Boot.

## Quick start

On Windows, the kernel build uses WSL because it needs a Linux linker and QEMU:

```powershell
.\build.ps1 -Target all           # host simulator + build/finte.img
.\build.ps1 -Target test
.\build.ps1 -Target selfcheck
.\build.ps1 -Target qemu          # headless BIOS boot, serial in this console
.\build.ps1 -Target gui           # windowed UEFI QEMU
.\build.ps1 -Target gui-bios      # windowed BIOS QEMU
.\build.ps1 -Target qemu-uefi-test
```

If you are already in WSL/Linux:

```bash
make all            # host simulator + build/finte.img
make image          # hybrid BIOS + UEFI USB image
make images         # x86_64 + arm64 ISO and IMG release media
make iso            # both ISO images only
make user           # build native user apps + build/libfinte.a (packed into the initrd)
make sdk            # assemble packaged native SDK (headers, x86_64/arm64 libs, linker scripts, examples)
make sdk-test       # compile SDK example (both arches) and run shell-less x86_64 QEMU ABI probe
make test           # 32 extended core self-tests
make docs-check     # documentation/ADR/status-matrix/link/claim governance gate
make selfcheck      # startup POST/self-check suite
make qemu           # BIOS boot, serial console (4 CPUs by default)
make qemu-uefi      # UEFI/OVMF boot, serial console
make finter         # compile Finter demo ELFs for x86_64 and arm64
make finter-test    # compile and run Finter through ABI/arm64/CLI QEMU tests
make fresco-host-test # host Fresco 2D/3D render, PPM snapshots and pthread tile equivalence
make fresco-test    # host Fresco test + x86_64 and arm64 native ABI suites
make fresco         # build native Fresco test ELFs (also part of `make user`)
make race-image     # build Finter+Fresco racing game boot image (build/finte-race.img)
.\examples\racing\run.ps1 # build and launch the racing game in a QEMU window (Windows)
make qemu-test      # BIOS CLI boot test (includes shell `finter` and `fresco`)
make qemu-uefi-test # UEFI CLI boot test
make disk-test      # host disk manager test (lfc1/ext4/NTFS)
make ext4-write-test # ext4 create/append/rename/truncate/unlink + e2fsck
make ntfs-write-test # host NTFS create/write/truncate/rename/unlink + ntfsfix
make qemu-ntfs-write-test # the same NTFS operations through the booted shell
make fat-test       # FAT32 create/append/rename/truncate/unlink + fsck.fat
make net-test       # DHCP lease, then userland TCP and UDP over a PCI NIC
make net-iommu-test # same TCP exchange with the PCnet rings behind VT-d
make account-test   # two-user login and cross-user file isolation
make recovery-test  # UEFI loader falls back to KERNEL.BAK
make update-test   # signed A/B slots; corrupt A rolls back to B
make iommu-test     # VT-d second-level mapping; blocked DMA to kernel memory
make install-test   # installer dry-run, write and boot-area backup
make capacity-test  # 2000 files, 12 MiB file, 82 KiB dir, fragmentation
make linux-test     # musl hello/execve/pthread + getaddrinfo/UDP in QEMU
make linux-fixtures # rebuild those fixtures with musl-gcc (optional)
make usersh-test    # boot native sh.elf, pipe ucat|wc > counts.txt, verify reboot
make init-test      # boot directly into native init/services (no kernel shell)
make driver-test    # Q35+Intel VT-d+QEMU edu ring-3 driver host containment test
make aout-test      # original 1994 SLS 1.05 a.out binaries + libc/ld.so
make qemu-disk-test      # BIOS + ATA PIO + three filesystems
make qemu-uefi-disk-test # UEFI + AHCI + three filesystems
make qemu-uefi-disk-iommu-test # same AHCI disk test with VT-d enabled
make demo           # host-side native pipeline
make compat         # host-side Linux persona
make bench          # host microbenchmarks
make arm64          # arm64 QEMU virt kernel (build/finte-arm64.elf)
make abi-test       # x86_64 process ABI (fd/mmap/filemmap/cow-fork/waitpid/exec/signal/sigset/job/pgroup/alarm/cputime/fdtab/vm/cap/churn)
make nvme-test      # x86_64 UEFI + polled NVMe + lfc1 mount/read/write
make nvme-iommu-test # same NVMe read/write with the queues behind VT-d
make xhci-test      # x86_64 UEFI + USB HID keyboard + USB storage
make xhci-iommu-test # same USB HID/storage test with xHCI behind VT-d
make arm64-test     # 4-CPU DTB discovery + GICv2 MMU/timer/SMP + Flow + 64-round SMP stress/lockdep + EL0 user/procs/ABI + 435 core checks + disks
make arm64-gicv3-test # DTB discovery + GICv3 timer/SMP + full ABI/user/disk suite
make arm64-smmu-test # virt,gic-version=3,iommu=smmuv3 DTB SMMUv3 discovery/probe + full suite
make arm64-driver-test # virt,highmem=off,iommu=smmuv3 + PCIe edu ring-3 driver: SMMU mapped DMA/fault/restart
make arm64-multi-smmu-test # two live dynamic SMMUv3 devices: dual probe + separate IRQ lines + edu DMA/fault/restart
make arm64-uefi-test # ACPI discovery + GICv2 checks through AAVMF
make arm64-uefi-smmu-test # ACPI GICv3 + IORT SMMUv3 probe through AAVMF
make arm64-uefi-driver-test # AAVMF ACPI MCFG/DSDT/IORT + SMMUv3/PCIe edu DMA/fault/restart + wired event IRQ
make arm64-disk-test # arm64 virtio-mmio lfc1/ext4/NTFS (legacy + modern)
make arm64-uefi-disk-test # arm64 UEFI disk boot through AAVMF
make qemu-arm64     # interactive 4-CPU arm64 serial console
python3 tools/lfc1ck.py build/disk-test.img --list
```

Builds inside a git checkout report `0.3.1-<7-char commit>`; without git they
fall back to `0.3.1`. Pushing to `main` runs the build workflow but does not
release. To publish a stable version, tag the current commit:

```bash
sh tools/tag_release.sh 0.3.1
```

The release workflow publishes the x86_64 and arm64 ISO/IMG media plus
`finte.exe`, with notes generated since the previous stable tag.

A nightly workflow runs at **22:00 Asia/Shanghai**. If `main` has advanced since
the last nightly, it publishes a prerelease named
`Nightly-MMDD-<short commit>` with the same artifacts. If nothing was pushed,
the nightly is skipped. It can also be started manually with an optional force
flag.

### Release media

| file | firmware / use |
| --- | --- |
| `build/finte-x86_64.img` | BIOS and UEFI; write to USB with Rufus in DD mode |
| `build/finte-x86_64.iso` | BIOS and UEFI; boot from CD/DVD or attach as a CD-ROM |
| `build/finte-arm64.img` | UEFI; MBR + FAT16 ESP, attach as a disk (QEMU `virt` + AAVMF) |
| `build/finte-arm64.iso` | UEFI; boot as a CD-ROM (QEMU `virt` + AAVMF) |

The arm64 media use a small AArch64 UEFI loader (`BOOTAA64.EFI`) that loads
`KERNEL.ELF` at `0x40200000` and jumps to it. The same kernel is also available
as `build/finte-arm64.elf` for `qemu-system-aarch64 -kernel`; it discovers
PL011/GICv2/GICv3/SMMUv3/PSCI/virtio-mmio/RAM from DTB or ACPI with bounded
platform parsers (QEMU virt defaults as fallback).

```bash
cp /usr/share/AAVMF/AAVMF_VARS.fd build/AAVMF_VARS.fd
qemu-system-aarch64 -M virt -cpu cortex-a57 -m 512M -nographic \
  -drive if=pflash,format=raw,unit=0,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.fd \
  -drive if=pflash,format=raw,unit=1,file=build/AAVMF_VARS.fd \
  -cdrom build/finte-arm64.iso
```

Native Windows host simulator (MSVC Build Tools + LLVM `clang-cl`):

```powershell
.\build-win.bat
.\build\finte.exe test
.\build\finte.exe selfcheck
.\build\finte.exe demo
```

## Run with a GUI

Use the Windows QEMU launcher to open the OS in a window:

```powershell
.\run-gui.ps1 -Mode uefi    # GOP framebuffer, modern laptop path
.\run-gui.ps1 -Mode uefi -CPUs 4   # 4 virtual CPUs
.\run-gui.ps1 -Mode uefi -Accel whpx  # force WHPX, fall back with -Accel auto
.\run-gui.ps1 -Mode bios    # VGA text, legacy/CSM path
.\run-gui.ps1 -Mode uefi -TestDisk   # attach the lfc1/ext4/NTFS test disk
.\run-gui.ps1 -Mode uefi -FullScreen
```

It rebuilds `build/finte.img` first, stages the image/firmware under
`%LOCALAPPDATA%\FinteGUI` (QEMU for Windows does not handle the non-ASCII
project path), and opens a QEMU window. When available it enables **WHPX**
hardware virtualization automatically, with TCG as a fallback; `-Accel tcg`
forces software emulation. WHPX runs with the **SDL** frontend because QEMU's
GTK frontend can stall before the guest starts on some Windows/WHPX setups;
TCG uses GTK. The launcher also switches the SDL window to the US keyboard
layout so the Windows IME cannot swallow letter keys. Direct PS/2 is the
default for low typing latency. The UEFI kernel has a native xHCI boot-keyboard
path; the launcher still defaults to PS/2 for compatibility. The guest image
and its multi-core behavior are unchanged.
QEMU diagnostics are written to `%LOCALAPPDATA%\FinteGUI\qemu.log` instead of
cluttering the launcher with benign firmware/WHPX warnings.

**Click once inside the QEMU window** to give it keyboard focus, then type at
the `finte>` prompt. `Ctrl+Alt+G` releases the mouse/keyboard grab. `shutdown`
exits; closing the window also stops QEMU.

With `-TestDisk`, a second 64 MiB disk is attached containing lfc1, ext4 and
NTFS partitions. The first is writable:

```text
disks
parts
mount hd1p1 /mnt
cd /mnt
write notes.txt lfc1 is writable
cat notes.txt
sync
umount /mnt
mount hd1p1 /mnt
cat /mnt/notes.txt
```

`hd1p1` (lfc1), `hd1p2` (ext4) and `hd1p3` (NTFS) can be mounted writable.
NTFS files can be created, grown through cluster allocation, renamed and
unlinked; directories can be created and populated, but have a fixed resident
index root.

`make all` produces:

| file | purpose |
| --- | --- |
| `build/finte` | Linux/WSL host simulator |
| `build/finte.exe` | native Windows host simulator (after `build-win.bat`) |
| `build/finte.img` | **hybrid BIOS + UEFI USB image** — write this with Rufus |
| `build/finte-x86_64.img` | architecture-labelled copy of `finte.img` |
| `build/finte-x86_64.iso` | x86_64 BIOS/UEFI hybrid ISO |
| `build/finte-arm64.img` | arm64 UEFI disk image (MBR + FAT16 ESP) |
| `build/finte-arm64.iso` | arm64 UEFI ISO |
| `build/uefi/BOOTX64.EFI` | custom x86_64 UEFI loader |
| `build/uefi/BOOTAA64.EFI` | custom arm64 UEFI loader |
| `build/kernel64.bin` | flat 64-bit kernel (loaded at 64 MiB) |
| `build/finte.elf` | optional Multiboot fallback (`make kernel-elf`) |

## Write it to a USB stick

Use **Rufus** on Windows:

1. Build `build/finte-x86_64.img` with `.\build.ps1 -Target image` (or
   `make images`).
2. In Rufus, select the USB device and `build/finte-x86_64.img`.
3. When Rufus asks between **ISO Image mode** and **DD Image mode**, choose
   **DD Image mode**. The image already contains its own MBR, EFI System
   Partition and FAT32 filesystem; ISO mode would re-partition and destroy it.
4. **Secure Boot:** enroll the production certificate in the firmware `db`
   and use a signed loader (`make sign-loader` / `make signed-images`), or
   disable Secure Boot for the unsigned default build. For a BIOS/CSM machine,
   enable Legacy/CSM boot.
5. Boot the USB entry. On UEFI you get the GOP framebuffer console; on BIOS/CSM
   you get the VGA text console. Serial is also mirrored on COM1.

**Only target the USB device.** Do not write `finte.img` to your internal
drive. Finte does not install itself; the image is self-contained and runs from
RAM. On Linux, the image installer keeps a boot-area backup and refuses
mounted/root devices:

```bash
python3 tools/install_usb.py --image build/finte-x86_64.img \
    --device /dev/sdX --backup finte-boot-backup.img
```

The UEFI loader verifies `KERNEL.CRC` and falls back to a matching
`KERNEL.BAK`/`RAMDISK.BAK` pair, so a damaged primary kernel still reaches the
recovery shell; `make recovery-test` exercises that path. Signed A/B update
slots add RSA-2048/SHA-256 verification and automatic fallback to the other
slot; `make update-test` corrupts slot A and checks the rollback. The raw
installer remains an image writer, not a package channel; the backup can be
written back manually.

More detail: [docs/bootloader.md](docs/bootloader.md).

## The idea

A conventional Unix core gives a program a process, an fd table, a uid, and a path namespace. Authority is ambient: if you can name it, you can usually try to open it. Finte makes three changes:

1. **Authority is a capability, not an identity.** A flow can only touch a node if it holds a capability for it, with the required rights. There is no `uid` check in the core, and no global "open by path" operation.
2. **Execution is finite.** Every flow has a fuel budget. The scheduler charges fuel per slice, throttles exhausted flows, and refills them in epochs. "Run forever" is a service pattern, not the default.
3. **Composition is a graph, not a tree.** The boot image spawns flows from immutable program images and hands out capabilities explicitly. The demo ABI now provides user `fork`/`exec` and a process fd table, but the kernel itself still composes services through capabilities and arenas rather than a global process tree.

The core has **no path namespace**. Names and directories are a policy of the persona using the core. That is why the Linux personality can provide `/hello.txt` without the core knowing what a path is.

## Startup checks

The kernel refuses to start user work until the core passes its POST:

```text
[    0.108382] [post] boot protocol: ok (custom BIOS loader)
[    0.127570] [post] boot info: ok (magic/ramdisk bounds)
[    0.153926] [post] long mode: ok (PE|PG, PAE, LME|LMA)
[    0.175955] [post] gdt/cs: ok (64-bit CS 0x08)
[    0.195014] [post] idt: ok (32 exception gates)
[    0.212878] [post] kernel mapping: ok (64 MiB entry mapped)
[    0.241061] [post] tsc: ok (monotonic)
[    0.260978] [post] heap: ok (page aligned, writable)
[    0.364755] [post] core self-check
[    0.382299] [post] objects
[    0.395512] #001 ok: ch != FINTE_HANDLE_NONE
[    0.413487] #002 ok: finte_node_type(ch) == FINTE_NODE_CHANNEL
...
[    4.253687] #435 ok: finte_linux_call(g, FINTE_NR_getpid, NULL) == (int64..
[    4.289683] [post] linux persona: ok (19 checks, 0 failures)
[    4.318785] [post] self-check PASS: 9 sections, 435 checks
[    4.365978] [post] startup: PASS (9 POST checks, 435 core checks)
   ___  _         _         
  / __\(_) _ __  | |_   ___ 
 / _\  | || '_ \ | __| / _ \
/ /    | || | | || |_ |  __/
\/     |_||_| |_| \__| \___|

[    4.431100] Finte shell. Type 'help' for commands.
[    4.445840] boot: custom BIOS loader
[    4.466978] Finte (base) 0.3.1
[    4.494982] Welcome to Finte.
```

The **boot logo** is written raw — like the prompt, it carries no timestamp so
the art stays aligned. Every log line around it starts with
`[seconds.microseconds]` measured from kernel console init. The interactive
`finte>` prompt and the command being typed are intentionally left raw, so
history recall, backspace and cursor redraws never rewrite a timestamp. The TSC
is calibrated against PIT channel 2, so the values track real time instead of
assuming a fixed clock. The self-check prints **all 435 checks individually**
(numbered, with long expressions truncated to keep one physical line),
followed by a per-section summary.

The same suite runs from the host with `finte selfcheck`. It covers handles and
generation reuse, capability rights/grants, channel FIFO and cap transfer,
blocking send/receive, deadlock detection, flow wait/join, arena coalescing,
fuel epochs, and the Linux persona's `openat`/`read`/`uname`/`mmap` path.

## The CLI

The kernel boots into `finte>`:

```text
Finte shell. Type 'help' for commands.
boot: UEFI loader
Welcome to Finte.
...
finte> ls
  hello.txt (103 bytes)
  motd.txt (146 bytes)
  readme.txt (265 bytes)
finte> cat hello.txt
Hello from the Finte ramdisk.
finte> demo
[shell] pipeline=OK checksum=650/650 denied=2
finte> procs
...
[procs] ipc=OK isolation=OK shm=OK arena=OK time=OK preempt=OK fault=OK heartbeat=3
finte> shutdown
[shutdown] Finte is going down
  [ ok ] stopped shell input
  [ ok ] parked idle CPUs
  [ ok ] flushed writable filesystems
  [ ok ] stopped timer preemption
  [ ok ] disabled interrupts
[shutdown] power off
```

Commands: `help`, `uname`, `uptime`, `mem`, `boot`, `disks`, `parts`, `mount`,
`umount`, `fsinfo`, `df`, `cd`, `pwd`, `ls`, `cat`, `stat`, `write`, `mkdir`,
`rm`, `touch`, `cp`, `mv`, `head`, `tail`, `wc`, `ucat`, `hexdump`, `tree`,
`sync`, `user`, `procs`, `services`, `watchdog`, `ps`, `demo`, `preempt`,
`smp`, `compat`, `linux`, `selfcheck`, `clear`, `color`, `cas`, `echo`, `motd`,
`reboot`, `shutdown`, `halt`. The `linux` command runs both x86_64 Linux ELF
images and Linux 1.0 i386 `a.out` binaries. The
ramdisk is loaded by the
bootloader (raw sectors on BIOS, FAT32 file on UEFI), not by a Linux file
system. The disk manager mounts NTFS, ext4 and lfc1 partitions; all three are
writable, with NTFS files using resident or allocated non-resident storage.
See [docs/disk.md](docs/disk.md).

`help` prints the command names in a compact grid; `help -v` adds one-line
descriptions. At the prompt, `PageUp`/`PageDown`, `Shift+Up/Down`,
`Home`/`End` and the mouse wheel browse the last 512 console lines. Any
other key returns to the live prompt.

```text
finte> disks
hd0  65.0 MiB  sector=512  MBR  partitions=1
finte> mount hd0p1 /mnt
mounted hd0p1 on /mnt type=lfc1 label=FINTE_LFC1
finte> cd /mnt
finte> write hello.txt written by Finte
finte> cat hello.txt
written by Finte
finte> umount /mnt
unmounted /mnt
```

`user` loads the ELF64 `init.elf` from the initrd into its own address space
and runs it in ring 3; exiting returns to the shell. `procs` and `services`
start four isolated `ipc.elf` processes: one maps its own arena page, sends a
capability-checked message and then faults on supervisor memory; one maps a
different page at the same virtual address, verifies isolation, receives the
message and checks that the address holds its own private value; one busy-spins;
and one wakes from sleeps to update a shared heartbeat. The command prints a
seven-part result:
IPC, isolation, shared memory, sleep, preemption and fault kill.

`preempt` starts a spinner and a stopper; the spinner never yields, so it can
only finish after the timer preempts it and the stopper sets the stop flag.

## What the demo shows

The `demo` command builds three flows and two channels:

```
producer --raw[4]--> transform --out[4]--> sink
   |                    |                   |
 console[READ]      console[READ]        console[WRITE]
```

- The channels have capacity 4, so the producer blocks and the scheduler interleaves the flows.
- The producer and transformer hold a console capability with **READ only**. Their writes return `EPERM`; the sink's `WRITE` capability succeeds. No ambient authority, no uid check.
- The sink validates every square and prints `checksum=650`.
- The same pipeline runs in the bootable image. `make qemu-test` and
  `make qemu-uefi-test` drive the shell and check the result.

```
[sink] 12^2 = 144
[sink] checksum=650 expected=650
[sink] authority: 2 write attempts denied (EPERM)
[sink] pipeline OK

-- kernel stats --
  syscalls=67 flows=4/4 switches=120
  msgs=24/24 caps=11/11 denied=2 fuel=288 epochs=0
```

The extra switches come from timer preemption and cross-core scheduling while
the flows compute. The
`preempt` command isolates that behavior: one flow spins without yielding, the
other counts to 60 million and then sets the stop flag. Without a timer tick the
spinner would never let the stopper run; with it, both make progress:

```text
finte> preempt
[shell] preempt=OK spins=57748529 stops=60000000 wall=190638 us
```

The pipeline and the `preempt` flows are distributed across online CPUs. `ps`
shows each flow's assigned CPU, and `smp` shows the per-CPU scheduler:

```text
finte> smp
cpus: 4 online
cpu0 hwid=0 ticks=183 ipis=0 switches=25 steals=0 migrations=0 idle
cpu1 hwid=3 ticks=9 ipis=6 switches=10 steals=0 migrations=0 idle
cpu2 hwid=1 ticks=55 ipis=6 switches=58 steals=0 migrations=2 idle
cpu3 hwid=2 ticks=49 ipis=5 switches=51 steals=0 migrations=0 idle
```

## Linux compatibility

The `linux64` persona translates Linux syscall numbers into Finte verbs, then validates the resulting capability operations. It supports a useful subset, including `open`, `openat`, `read`, `write`, `close`, `stat`, `fstat`, `lstat`, `access`, `lseek`, `pread64`, `pwrite64`, `dup`, `dup2`, `fcntl`, `mmap`, `munmap`, `mprotect`, `brk`, `nanosleep`, `sched_yield`, `getpid`, `gettid`, `getppid`, `getcwd`, `uname`, `getrandom`, `clock_gettime`, `gettimeofday`, `getuid`, `getgid`, `sched_getaffinity`, `readv`, `writev`, `readlink` (`EINVAL`), `exit`, and `exit_group`.

`finte compat` runs a guest that opens and reads `/hello.txt`, calls `uname`, reads the monotonic clock, asks `mmap` for an arena-backed page, writes through the returned pointer, calls `brk`, and gets random bytes. The same flow runs on bare metal.

There is also a **ring-3 static Linux ELF path**, separate from the
capability-flow translator. `linux <file>` loads an ET_DYN static-pie binary
(or an ET_EXEC binary, including standard non-PIE images linked at
`0x400000`), builds the Linux initial stack and `auxv`, and enters through the
`syscall` instruction
with an FS-based TLS base. The current surface covers `read`/`write`/`writev`,
`open`/`openat`/`close`/`lseek`, `fstat`/`stat`/`newfstatat`, `access`,
anonymous and file-backed `mmap`/`mprotect`/`munmap`, `brk`,
`arch_prctl(ARCH_SET_FS)`, `clock_gettime`, `getrandom`, `uname`,
`ioctl(TTY)`, `set_tid_address`, `CLONE_VM` threads, a scheduler-backed
`futex` wait/wake queue, `setuid`/`setgid`, permission-checked `openat`,
`execve`, `PT_INTERP`,
`socket`/`bind`/`listen`/`accept`/`accept4`/`connect` over AF_INET and
AF_INET6 with loopback delivery, `exit` and `exit_group`.

`make linux-test` runs bundled static-pie and dynamic musl fixtures plus the `linux_negative.elf` boundary fixture in QEMU.
They are built from `tools/musl_hello.c`, `tools/musl_exec.c`,
`tools/musl_shared.c`, `tools/musl_exec_config.c`, `tools/musl_foo.c`,
`tools/musl_bar.c`, `tools/musl_perm.c`, `tools/musl_suid.c`,
`tools/musl_suid_driver.c`, `tools/musl_stack.c`,
`tools/musl_pthread.c`, `tools/musl_tcp_server.c`,
`tools/musl_ipv6.c` and `tools/musl_futex_wait.c` with stock `musl-gcc`;
`make linux-fixtures` regenerates them when a baseline musl toolchain is
installed. The hello
exercises TLS, `malloc`/`brk`, the monotonic clock, `getrandom` and
file-backed `open`/`read`/`fstat`/`mmap`; the exec fixture replaces itself
with the hello via `execve` and custom argv; the dynamic fixture runs against
`/lib/ld-musl-x86_64.so.1` on a mounted lfc1 disk; the shared fixture makes
musl load `/lib/libfoo.so` through the file-backed syscalls; the non-PIE
fixture is a standard ET_EXEC at `0x400000` that loads `libbar.so` from
`/opt/finte/lib` using the search path in `/etc/ld-musl-x86_64.path`, then
forks and waits for the child; the permission
fixture drops to uid 1000 and proves a root-owned write is denied while a
user-owned write and mtime update succeed; the setuid driver also drops to
uid 1000, execs a root-owned 06755 file, verifies euid/egid 0 and root file
access, then drops again and proves the escalation is gone; the stack fixture
runs twice and
must report two distinct randomized stack addresses with `pie=1`; the pthread
fixture creates and joins a thread, proving `clone`/FS base restoration; the
TCP fixture binds `127.0.0.1`, listens, accepts one connection with `accept4`
and one with `accept`, exchanges request/reply data in both directions, and
prints `tcp server: OK`; the IPv6 fixture resolves `localhost` to `::1`,
runs TCP and UDP over IPv6 loopback, and prints `ipv6 loopback: OK`; the
futex fixture starts two waiters, wakes them one at a time without changing
the futex word, and also covers `EAGAIN`, timeout and an empty wake. The older `finte compat` capability-flow guest still runs
on bare metal.

Futex waiters block in a scheduler queue and `FUTEX_WAKE` removes and wakes
matching waiters. The capability-flow persona continues to run as a kernel
flow with a read-only RAMFS, while the ELF path uses a private ring-3 address
space.

The same `linux` command also runs Linux 1.0 i386 `a.out` binaries in
compatibility mode: OMAGIC, ZMAGIC and QMAGIC images, the Linux 1.0
`int 0x80` ABI and stack layout, and `uselib` a.out shared libraries at their
fixed addresses. This path is **x86_64-only**; ARM64 has no Linux `svc`
personality or 32-bit compatibility execution entry (compile-time excluded,
ENOSYS stubs/SVC guard, asserted by the `arm64 compat: ... guard=OK` marker).
RWX mappings are confined to the historical a.out loader environment via an
explicit private address-space opt-in, and native ELF/stack/mmap mappings
remain W^X. `make aout-test` runs unmodified 1994 SLS 1.05 `echo`,
`cal` and `hexdump` with the original `/lib/ld.so` and `/lib/libc.so.4.5.23`.
Compat signals, `readdir`, `select` and `execve` of a.out images remain
limits. See [docs/compat.md](docs/compat.md) for the exact table and limits.

## Performance

Measured by `finte bench` on one core (Windows 10 MHz QPC; WSL `CLOCK_MONOTONIC_RAW`). Numbers are indicative, not a Linux-vs-Finte comparison:

| operation | WSL/Linux | native Windows |
| --- | ---: | ---: |
| verb + clock read | 21.9 ns | 20.9 ns |
| capability validate + info | 5.4 ns | 5.1 ns |
| arena alloc + free | 14.3 ns | 14.7 ns |
| channel roundtrip | 734 ns | 223 ns |
| flow spawn + run | 2.0 µs | 10.1 µs |

A channel roundtrip includes two blocking channel operations and the scheduler's context switches. Flow spawn includes host stack/context setup. The bare-metal core is about 142 KiB of flat kernel code and a 32 MiB static heap; it has not been microbenchmarked on metal yet. See [docs/performance.md](docs/performance.md).

Startup work was reduced as well: the GOP console uses packed 64-bit glyph stores and skips clearing blank rows, and the serial UART runs at 115200 baud. With serial disabled, the BIOS path reaches the shell in about **0.8 s**; the kernel itself reaches the shell in roughly **1 s** under UEFI, with most of the displayed UEFI wall time spent in OVMF firmware.

For the Windows GUI, `run-gui.ps1` now enables **WHPX** when the host supports it. On the test machine, the 4-CPU `preempt` benchmark dropped from about **397 ms** under TCG to **135 ms** under WHPX (roughly 3×), and interactive commands are correspondingly faster. TCG remains the automatic fallback.

The performance argument is structural: handles are direct indexes, capability checks are a bounds check and a bitmask, the run queues are O(1), messages are fixed-size and copied into a ring (no allocator), bulk data moves by capability, and there is no address-space copy on spawn.

## Design laws

1. **No ambient authority.** The only way to operate on a node is a capability with the right rights.
2. **Finite by default.** Fuel is charged at dispatch. A flow that exhausts its budget waits for the epoch.
3. **Small messages, large capabilities.** The ABI moves 32 bytes inline and up to 2 capabilities. Anything larger is shared through an arena capability.
4. **Names are persona policy.** The core exposes numbers and capabilities, never paths.
5. **Compatibility is a layer.** The Linux persona is optional; the core does not grow Linux-shaped syscalls.
6. **Fail closed.** Stale handles, missing caps, wrong node types and exhausted budgets return explicit statuses.

## Limits and roadmap

**Works now**

- Own BIOS boot sector/stage2 (CHS) and own x86_64/arm64 UEFI PE loaders.
- Hybrid x86_64 raw USB image with MBR, FAT32 ESP, BIOS payload and UEFI payload.
- x86_64 and arm64 ISO/IMG release media; arm64 boots through AAVMF.
- VGA text console, GOP framebuffer console, PS/2, serial and xHCI boot HID
  keyboard input. Firmware ConIn is unavailable after `ExitBootServices`.
- CLI shell with ramdisk access, writable lfc1 filesystems, line editing,
  history, completion and diagnostic commands, plus a native ring-3 user
  shell (`sh.elf`) with pipes and redirection for pipelines.
- Native `build/libfinte.a` library, `wc`/`ucat` apps, buffered `FILE`
  streams, native pipes and fork/exec/wait; `make usersh-test` checks
  `ucat hello.txt | wc > counts.txt` across a reboot.
- Disk manager over ATA PIO, AHCI, polled NVMe and polled xHCI USB mass storage
  on x86_64, and virtio-mmio on arm64 (legacy version 1 and modern version 2
  transports, polled). Firmware
  Block I/O remains only for a producer that keeps `fw_services`; current
  loaders exit boot services, with MBR/GPT
  parsing, an 8-entry read cache, a journaled lfc1 v5 writer with mode/uid/gid/mtime,
  incremental sync and free-space reuse, host-side
  `lfc1ck.py` validation/compaction, and capability-backed file handles.
- Node table with generation-checked handles and refcounts.
- Capability install/drop/dup/grant and cap transfer in messages.
- Channels with bounded rings, blocking send/receive, backpressure, close/EOF.
- First-fit arenas with splitting and coalescing.
- Fuel scheduler with two priority bands, epochs, sleep/wake, deadlock
  detection, and preemptive per-CPU scheduling.
- SMP bring-up for up to 8 CPUs: SIPI trampoline, per-CPU schedulers, LAPIC
  timers, reschedule IPIs, and a global core lock.
- Flow wait/join with a `CONTROL` capability.
- Ring-3 ELF64 entry, GDT/TSS, per-process page tables, user-mode IPC and
  time syscalls, an `int 0x80` gate, and process-kill on user faults.
- arm64 EL0 entry, per-process L0/L1/L2/L3 tables, TTBR0 switching, `svc #0`
  syscalls, the same IPC/shared-page/arena/time demo, and process-kill on
  user faults. The arm64 initrd is embedded in the kernel image.
- Embedded arm64 initrd with `init.elf` and `ipc.elf`, built for
  `EM_AARCH64`; the UEFI loader needs no separate ramdisk module.
- Linux x86_64 persona subset and RAMFS.
- Linux 1.0 i386 `a.out` compatibility mode with OMAGIC/ZMAGIC/QMAGIC
  loading, the Linux 1.0 `int 0x80` ABI/stack layout and `uselib` a.out
  shared-library loading. `make aout-test` runs original 1994 SLS 1.05
  `echo`, `cal` and `hexdump` binaries with their original `ld.so` and
  `libc.so.4.5.23`.
- Host simulator on Linux (ucontext) and Windows (fibers).
- Startup POST (9 POST checks) and 435 core checks in the kernel.
- 32 extended self-tests, BIOS/UEFI CLI boot tests, native Thread/Flow-group ring-3 ABI (`thread.elf` in x86/arm64 ABI suites), lfc1/ext4/NTFS/FAT32 disk
  tests, writable lfc1 persistence, ext4 writes checked with `e2fsck`, FAT32
  writes checked with `fsck.fat`, TCP over a PCI PCnet NIC in QEMU,
  timer-preemption, boot protocol v1, ring-3 tests,
  x86_64 and arm64 process ABI suites (fd table with dup/dup2/fcntl and shared
  open-file descriptions, demand-paged mmap, file-backed mmap, mincore,
  MADV_PAGEOUT and raw-block swap,
  COW fork, waitpid, exec, signals/sigset, job control, process groups,
  SIGALRM and CPU-time timers, cap transfer, service registry,
  dynamic shared-object load, native libc, churn and blocked-flow abort),
  native user-space shell pipeline/reboot (`make usersh-test`), user-space
  init/service manager start/RPC/authorization/writable-FS/restart/stop (`make init-test`),
  original 1994 Linux 1.0 a.out binaries (`make aout-test`), arm64 EL0
  user/procs tests, and arm64 virtio disk tests.
- x86_64 polled NVMe: QEMU UEFI mounts lfc1 from an NVMe namespace, reads and
  writes a file (`make nvme-test`); `make nvme-iommu-test` repeats it with the
  admin/IO queues and bounce page behind a VT-d domain.
- x86_64 xHCI: USB boot keyboard types a shell command and USB BOT storage
  mounts/reads/writes lfc1 (`make xhci-test`); `make xhci-iommu-test` repeats
  it with the controller rings, contexts and buffers behind a VT-d domain.
- VMware Workstation UEFI and physical x86_64 hardware: `hwtest` passes
  (435 core checks / 9 sections, four-process demo and `init.elf`).

**Open limits and work**

- **Process ABI limits.** The dynamic fd table, shared open-file descriptions,
  `dup`/`dup2`/`fcntl(F_DUPFD)`, demand-paged anonymous and file-backed
  mappings, `mincore`, `MADV_PAGEOUT`, raw-block swap, COW `fork`, `waitpid`,
  `exec`, signal masks/pending sets, SIGSTOP/SIGCONT process groups, SIGALRM
  and CPU-time timers, and user-to-user cap transfer are in place. Mappings are
  capped at 128 pages (512 KiB) per mapping, with at most 64 mappings and 2048
  mapped pages (8 MiB) per process. The user stack starts at four pages and
  grows on demand to 64 pages; a fault below the 256 KiB stack region kills the
  process (the
  hard guard). Swap is explicit (`MADV_PAGEOUT`) rather than automatically
  reclaimed under PMM pressure. The Linux 1.0 a.out path covers OMAGIC,
  ZMAGIC and QMAGIC executables and `uselib` shared libraries, but compat
  signal frames, `readdir`, `select` and `execve` of a.out images are not yet
  implemented; the x86_64 ELF path remains separate.
- **SMP fork/sleep stress.** The x86 process ABI suite is pinned to the BSP and
  the arm64 suite runs 4 CPUs. Kernel-level deterministic 4-CPU stress/lockdep
  coverage runs in x86 `hwtest` and arm64 boot (blocking channels, arenas,
  capabilities, page allocation/free, yields), including a 64-round sustained
  stage that repeatedly resets and reuses core/AP state, but simultaneous
  fork + sleep + migration and long-duration soak/fuzz runs are not yet
  claimed stress-tested configurations.
- **Fine-grained SMP scalability.** Up to 8 CPUs are started, but flows keep a
  static default affinity, verbs take one global core lock, and work stealing
  is currently disabled. `finte_sched_migrate()` can move flows between CPUs;
  Serial/Parallel Flow modes are implemented in the core, but there is no
  general load balancer for Parallel Flow Threads yet.
- **NTFS writes, Linux ABI and FAT naming.** lfc1, ext4 and FAT32 are
  writable; NTFS supports create/write/truncate/same-directory rename/unlink
  for files, growing resident data into one or more non-resident runs through
  the volume `$Bitmap` and freeing clusters on truncate/unlink. Directories
  are created with a resident `$INDEX_ROOT`; a full root grows into one
  `$INDEX_ALLOCATION` block, and directory rename/unlink is supported. lfc1 v5
  has mode/uid/gid/mtime entries, a two-slot
  superblock journal, a one-extent data redo record, incremental sync, a
  free-space allocator and an online compaction fallback
  (8192 nodes, 256 MiB of file data, 256 KiB directories). ext4 writes support
  extent volumes with up to 4 inline extents per file, linear directories,
  `metadata_csum` (and unchecked volumes), a 4 MiB write cap and a clean
  journal; it updates bitmaps, group descriptors and checksums but does not
  replay or write the jbd2 journal, so a crash can require `e2fsck`. FAT32
  writes use 8.3 short names and update FAT/FSInfo; long-name creation and
  exFAT are not implemented. NTFS allocates multiple data runs and grows a
  full directory index root into one `$INDEX_ALLOCATION` block; multi-block
  B-tree splits are not implemented, and there is no trim.
- **Networking scope.** IPv4 and IPv6 link-local, DHCP or a static IPv4
  address, DNS A-record resolution, TCP client/server sockets, UDP sockets,
  loopback delivery and a minimal `poll`/`ppoll`; no IPv6 router discovery,
  SLAAC/global IPv6, fragmentation or `select`. The same UDP path serves DHCP
  and DNS. The userland ABI has `socket`, `bind`, `connect`, `sendto`,
  `recvfrom`, `recvmsg` and `poll` on top of `read`/`write`/`close`; the
  Linux persona adds `listen`/`accept`/`accept4` and AF_INET6. The PCnet
  driver is polled, x86-only and uses one receive/transmit ring; there is no
  NIC IRQ or device hotplug.
- **Native USB storage and HID.** x86 UEFI has a polled xHCI controller with a
  boot HID keyboard and bulk-only USB mass storage (BOT/SCSI), tested on the
  USB2 port set. USB hubs, SuperSpeed companion descriptors and non-boot HID
  reports are not yet handled. BIOS has ATA PIO only, and the NVMe path
  requires UEFI page tables and 512-byte logical namespaces.
- **USB-HID input.** The UEFI loaders exit boot services, so firmware ConIn is
  gone. PS/2 and serial work, and the UEFI xHCI path supports a boot HID
  keyboard; USB3 hubs and non-boot HID report formats remain unsupported.
- **UEFI ownership.** Both UEFI loaders call `ExitBootServices` and clear the
  firmware pointers. The GOP framebuffer remains valid memory; no firmware
  IDT or Boot Services calls are used after handoff.
- **Secure Boot and updates.** A production RSA-2048 Secure Boot key and
  self-signed certificate are stored outside the tree at
  `C:\Users\chidc\.finte\secureboot` (private key user-only). Enroll the
  `.cer` in the firmware `db` and run `make sign-loader` (or
  `make signed-images`). Local builds default to unsigned; tagged and nightly
  CI builds sign when the `SB_KEY` and `SB_CERT` repository secrets are
  configured and attach `finte-secureboot.cer` to the release. Update payloads
  use RSA-2048/SHA-256
  signatures and A/B ESP slots: `/EFI/FINTE/A` and `/B` each carry
  `KERNEL.BIN`, `RAMDISK.BIN` and `.SIG` files, selected by
  `/EFI/FINTE/BOOTCTL`. If the active slot's signature fails, the loader boots
  the other slot and prints `UEFI: rollback slot B`; `make update-test`
  validates this. `tools/mkupdate.py` creates signed slot payloads. There is
  still no package channel or boot-success health check, so rollback is
  triggered by signature failure rather than a kernel that hangs after boot.
- **DMA isolation (x86_64).** The kernel discovers the ACPI DMAR unit and
  programs VT-d second-level page tables that map only explicit DMA windows.
  PCnet allocates its ring, buffer and init pages in one block and maps only
  that block before starting the NIC. AHCI keeps its command lists, FIS,
  command tables, ID buffers and a 64 KiB bounce buffer in one mapped block;
  sector data is copied through that bounce buffer. Devices that are not
  protected yet are marked pass-through so existing drivers keep working.
  `make net-iommu-test` checks the TCP exchange through the translated NIC and
  then runs the `edu` blocking test in the same boot; mapped DMA succeeds and
  a DMA aimed at an unmapped kernel page is blocked and recorded as a
  translation fault. `make qemu-uefi-disk-iommu-test` mounts lfc1/ext4/NTFS
  and writes and reads a file through the translated AHCI path. NVMe maps both
  queue pairs, its ID buffer and bounce page before setting CC.EN;
  `make nvme-iommu-test` mounts lfc1 and writes and reads a file through the
  translated path. xHCI keeps its command/event rings, device and input
  contexts, scratchpad, endpoint rings, HID buffer and storage buffers in one
  mapped block before starting the controller; `make xhci-iommu-test` types
  `uname` on a USB keyboard and mounts and writes USB storage with VT-d on.
- **Physical arm64 validation.** x86_64 `hwtest` passes on real hardware and
  under VMware Workstation UEFI; see
  [hardware-validation.md](docs/hardware-validation.md). arm64 ACPI/DTB
  discovery (including MCFG/DSDT/IORT PCIe resources), GICv2/GICv3, SMMUv3
  probe and SMMUv3 DMA fault/revoke/restart enforcement are implemented and
  QEMU-tested under both DTB and AAVMF ACPI, with wired event/GERROR
  interrupt-line discovery and shared-line handling plus dual live dynamic-SMMU
  probe; physical arm64 qualification, live >4 GiB device DMA, concurrent
  multi-SMMU translation, wider-SID hardware and MSI/ITS validation remain
  pending.
- **Full Linux ABI.** Static-pie binaries, in-window and standard non-PIE
  ET_EXEC binaries, musl `PT_INTERP` dynamic binaries and shared libraries
  from `/lib` or a configured `/etc/ld-musl-x86_64.path` run.
  `clone(CLONE_VM)` threads (native sibling Threads in one Parallel Flow,
  bounded by the Flow Thread limit of 8), COW `fork`/`wait4`, signal handlers,
  FS-based TLS, initrd/disk `openat`/`read`/`fstat`, file-backed `mmap`,
  static `execve` and disk interpreters work. Linux 1.0 i386 `a.out`
  binaries also run in compatibility mode with `uselib` libraries (limited
  to the Linux 1.0 syscall subset listed in [docs/compat.md](docs/compat.md)).
  TCP `bind`/`listen`/`accept` and `accept4` support in-process loopback
  servers; AF_INET6 TCP/UDP and link-local NDP work over `::1` and the derived
  link-local address. `futex` waiters use a scheduler-backed queue with
  address-keyed wake, timeout and real wake counts. `SA_SIGINFO`,
  `sigaltstack` and handler-mask save/restore work; signals above 31,
  sender-specific siginfo fields and `sigqueue` are not supported. On x86_64
  the low ET_EXEC window starts at `0x400000`; arm64 still places user
  processes at `0x100000000`.
- **Arena slice lifetime.** A reserved page slice lasts until the arena is
  destroyed; dropping a scoped cap does not unreserve it.
- **User page permissions.** Code is mapped RX and data/stack/mmap pages RW-NX;
  `fork` shares them read-only and copies on the first write. Demand paging,
  on-demand stack growth with a 256 KiB hard guard, `mincore`,
  `MADV_PAGEOUT` and raw-block swap are in place. Anonymous mapping bases and
  the initial stack top are randomized per process (`aslrtest` and
  `musl_stack.elf`); static-pie and dynamic-pie binaries are supported. lfc1
  v5 and ext4 store mode/uid/gid/mtime, and the Linux `openat`/`stat` path enforces
  owner/group/other read/write bits. The Linux persona tracks real,
  effective and saved uid/gid, and `execve` applies 04000/02000 file bits;
  `musl_suid_driver.elf` proves a uid-1000 process gains euid/egid 0 through a
  06755 root file, then loses access after dropping. The shell now has
  named sessions from `/etc/passwd`/`/etc/shadow`, per-user homes and
  owner/group/other checks; `make account-test` proves cross-user isolation.
  ACLs, user namespaces and a full PAM-style login stack are still absent.

Roadmap order: IPv6 router discovery/SLAAC and external-listener testing →
ext4 journal replay → ACLs and a PAM-style login stack → per-core scheduler
shards → live arm64 >4 GiB/multi-SMMU/wider-SID validation, MSI/ITS SMMU
events and physical hardware validation (ACPI/DTB discovery, MCFG/DSDT/IORT
PCIe/SMMU paths, multi-SMMU/wider-SID geometry, dynamic stage-2 tables,
domain teardown and wired event delivery are implemented and QEMU/host
tested; see `docs/fnka/architecture/arm64.md` and
`docs/fnka/drivers/arm64-smmu.md`).

## Repository map

All system sources live under `src/`. The build launchers, `tools/`, `docs/`
and generated `build/` output stay outside it.

```
src/                 all system source
  include/finte/     public ABI: base, HAL, objects, verbs, persona, boot, platform, UEFI, disk, ANSI
  core/              object table, caps, channels, arenas, scheduler, SMP locks, persona, initrd, disk/fs, file handles, CAS, ANSI
  platform/          bounded DTB/ACPI discovery, fixed platform snapshot, arm64 GICv2/v3, SMMUv3 DMA driver/device hooks
  drivers/           platform-discovered driver modules (arm64 virtio-mmio block host)
  host/              host HAL, CLI, benchmarks, guest program, image block devices
  tests/             core self-tests
  boot/              own BIOS boot sector + CHS stage2
  uefi/              own PE32+ UEFI loader
  arch/x86_64/       long mode, context switch, IDT, timer/APIC, SMP bring-up, VGA, GOP, input, ATA/AHCI/firmware block, user mode, shell
  arch/arm64/        PL011 HAL, generic counter, PSCI, MMU/page tables, EL1 contexts and exception vectors, virtio-mmio block, core self-check boot
  user/              native ring-3 apps, lib/ (libfinte.a) and sh.c/wc.c/ucat.c
  ramdisk/           files packed by tools/mkinitrd.py
tools/               image/FAT32/initrd builders, lfc1 builder/checker, QEMU tests,
                     a.out/SLS 1994 fixtures and mk_lfc1_disk/mkaout helpers
docs/                architecture, ABI, compatibility, performance, building, bootloader, disk, update
Makefile             host + kernel + ring-3 + hybrid image build
build.ps1            WSL driver
build-win.bat        native Windows host build
run-gui.ps1          windowed QEMU launcher for Windows (BIOS/UEFI)
```

## Documentation

- [FNKA contracts](docs/fnka/README.md) — normative Flow/Thread, capability, Fuel, Channel, Arena and kernel contracts.
- [Decision records](docs/decisions/) — ADR-001 Flow abstraction, ADR-002 capability security, ADR-003 hybrid driver model, ADR-004 namespace-bound filesystem service, ADR-005 compatibility runtime boundary.
- [Coding standards](docs/development/coding-standards.md) and [release engineering](docs/development/release-engineering.md) — kernel change rules, test layers and release acceptance gates.
- [Finte updates](docs/UPDATE.md) — short changelog; GitHub releases hold per-commit notes.
- [Disk manager](docs/disk.md) — block devices, MBR/GPT, NTFS/ext4/lfc1, and the lfc1 format.
- [Architecture](docs/architecture.md) — objects, flows, scheduling, boot path, design trade-offs.
- [ABI](docs/abi.md) — handles, capabilities, verbs, messages, errors.
- [Native user library](docs/userlib.md) — strings, stdio, malloc, pipes, process wrappers, crt0 and limits.
- [Fresco rendering engine](docs/fresco.md) — 2D/3D feature set, tile-parallel multi-core API, FP/SIMD kernel support and tests.
- [Finter language](docs/finter.md) — language reference and AOT compiler for x86_64/arm64 native ELF64 output.
- [Capabilities and services](docs/services.md) — namespace/path boundaries, capability passing, fork/exec inheritance and the service registry.
- [Architecture assessment](docs/architecture/assessment-and-plan.md) and [implementation status](docs/architecture/implementation-status.md) — review, roadmap and what has landed.
- [Hardware validation](docs/hardware-validation.md) — QEMU/physical checklist and recorded results.
- [Linux persona](docs/compat.md) — x86_64 ELF and Linux 1.0 a.out syscall coverage, semantics, limits.
- [Performance](docs/performance.md) — methodology, numbers, what is and isn't measured.
- [Bootloader](docs/bootloader.md) — own BIOS/UEFI boot path, hybrid image, Rufus.
- [Building](docs/building.md) — requirements, targets, QEMU, native Windows.

## License

MIT. See [LICENSE](LICENSE).
