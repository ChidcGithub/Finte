# Testing contract

> **Status:** Partial — the core suite runs on both architectures and x86/arm64
> QEMU boot, platform-discovery, interrupt, SMP, MMU, user-mode, disk and
> SMMUv3/PCIe DMA-enforcement paths are covered under both DTB and AAVMF
> ACPI, including four-line SMMU IRQ discovery and dual live dynamic-SMMU
> probe. Physical arm64 qualification, live concurrent multi-SMMU/>4 GiB DMA
> validation, MSI/ITS and wider SID hardware testing are still missing.
>
> **Normative for:** what a support claim means, which tests define it, and
> which architecture/feature combinations are currently covered.
>
> **Related:** [README](../README.md), [arm64](../architecture/arm64.md),
> [x86_64](../architecture/x86_64.md), [Scheduler](scheduler.md).

## 1. Rule

A feature is supported only to the extent demonstrated by a repeatable test on
a named platform.

- “Builds” is not “boots”.
- “Boots” is not “passes the core suite”.
- “Passes the core suite” is not “supports the hardware”.
- “Runs under QEMU `virt`” is not “supports AArch64 hardware”.
- A test passing on x86_64 is not evidence that arm64 supports the same
  feature.

## 2. Test levels

| Level | Purpose | Current examples |
| --- | --- | --- |
| Compile-time | Types, warnings, architecture builds | `make all`, `make images`, `build-win.bat` |
| Documentation gate | Governance files, ADRs, status matrix, test-count/stale-claim/platform-layering checks, links | `make docs-check` |
| Unit tests | Objects, caps, queues, allocators, boot protocol, PMM, address spaces, Flow execution model, platform FDT/ACPI parsers, ABI/conformance matrix contract | `make test` (32 host tests) |
| Kernel self-tests | Controlled kernel environment | 435 checks, 9 sections |
| QEMU boot tests | Startup, shell, exceptions, timers, platform discovery/GIC/SMMU probe | `make qemu-test`, `make qemu-uefi-test`, `make arm64-test`, `make arm64-gicv3-test`, `make arm64-smmu-test`, `make arm64-uefi-test`, `make arm64-uefi-smmu-test`, `make arm64-uefi-driver-test` |
| Integration tests | Userland, IPC, storage, drivers | `make qemu-disk-test`, `procs`, `services`, arm64 disk tests |
| Stress/negative tests | Concurrency, allocation pressure, repeated teardown, malformed input, denial paths | PMM churn/fragmentation host test, malformed ELF/DTB/ACPI, namespace/auth/device denials, VT-d fault/restart, deterministic 4-CPU 4-Flow/8-Thread SMP stress stage (blocking channels, arenas, caps, page allocation/free) with lock-order dependency checking on x86 `hwtest` and arm64 boot; sustained long-duration SMP stress remains a gap |
| Hardware qualification | Selected physical systems | x86_64 bare metal/VMware recorded; arm64 checklist pending |

## 3. Current commands

```bash
make test                 # 32 host tests
make fresco-host-test     # host Fresco 2D/3D snapshots + pthread tile equivalence
make docs-check           # documentation governance, ADR/status/claim/link consistency gate
make selfcheck            # 435 core checks (9 sections) on the host
make qemu-test            # BIOS boot and CLI checks
make qemu-uefi-test       # UEFI/OVMF boot and CLI checks
make qemu-disk-test       # BIOS + ATA PIO + lfc1/ext4/NTFS
make qemu-uefi-disk-test  # UEFI + AHCI + filesystems
make abi-test             # x86_64 1-CPU fd/mmap/filemmap/thread/fork/waitpid/exec/signal/sigset/job/pgroup/alarm/cputime/fdtab/vm/cap/service/churn
make nvme-test            # x86_64 UEFI + polled NVMe + lfc1 mount/read/write
make journal-test         # lfc1 replay, data redo and incremental reuse
make ext4-write-test      # ext4 create/append/rename/unlink + e2fsck
make fat-test             # FAT32 create/append/rename/unlink + fsck.fat
make net-test             # DHCP lease and userland TCP/UDP over PCnet
make recovery-test        # UEFI KERNEL.BAK fallback through OVMF
make update-test          # signed A/B slots; corrupt A rolls back to B
make install-test         # installer write, backup and dry-run
make capacity-test        # >512 nodes, 12 MiB file, 256 KiB directories
make linux-test           # static-pie musl hello + execve + pthread (clone/futex) + Linux syscall gap probe
make xhci-test            # x86_64 UEFI + USB HID keyboard + USB BOT storage
make sdk                  # assemble packaged native SDK under build/finte-sdk
make sdk-test             # build SDK example (x86_64+aarch64) and run x86_64 QEMU SDK probe
make init-test            # dedicated initrd: boot directly into native init/service supervisor (no shell)
make driver-test          # Q35+Intel VT-d+QEMU edu ring-3 driver host, grant denial/restart/IOMMU fault checks
make arm64-test           # arm64 4 CPUs: DTB discovery + GICv2 timer/SMP + Serial/Parallel Flow + init supervisor + EL0 user/procs/ABI + core checks + disks
make arm64-gicv3-test     # arm64 DTB discovery + GICv3 timer/SMP + full ABI/procs/init/disk suite
make arm64-smmu-test      # arm64 virt,gic-version=3,iommu=smmuv3 DTB SMMUv3 discovery/probe + full suite
make arm64-driver-test    # arm64 virt,highmem=off,iommu=smmuv3 + PCIe edu ring-3 driver: SMMU DMA/fault/restart (DTB)
make arm64-multi-smmu-test # two live dynamic SMMUv3 instances: dual discovery/probe + per-instance IRQ lines + edu DMA/fault/restart
make arm64-uefi-test      # arm64 ACPI discovery + GICv2 under AAVMF + PMM/MMU/ABI suite
make arm64-uefi-smmu-test # arm64 ACPI MADT GICv3 + IORT SMMUv3 probe under AAVMF
make arm64-uefi-driver-test # arm64 AAVMF ACPI MCFG/DSDT/IORT + SMMUv3/PCIe edu DMA/fault/restart + wired event IRQ
make arm64-disk-test      # arm64 virtio-mmio legacy + modern lfc1/ext4/NTFS
make arm64-uefi-disk-test # arm64 UEFI virtio disk boot under AAVMF
make images               # x86_64 and arm64 IMG/ISO release media
```

Local image validation also covers:

- x86_64 ISO boot under SeaBIOS;
- x86_64 ISO boot under OVMF;
- arm64 ISO boot under AAVMF;
- arm64 IMG boot under AAVMF.

`make qemu-test` (x86 BIOS CLI/image boot) and `make qemu-uefi-test` (x86 UEFI
CLI/image boot) run in CI; the release ISO/IMG boot variants above remain
manual/local checks.

## 4. Cross-architecture matrix

| Area | x86_64 | arm64 | Notes |
| --- | --- | --- | --- |
| Build and link | Required / passing | Required / passing | CI builds both |
| Boot to kernel entry | Passing | Passing | BIOS/UEFI; `-kernel` and AAVMF |
| Boot protocol v1 | Passing | Passing | E820/UEFI map, ACPI/DTB, modules, validator |
| Core self-tests | Passing (435, 9 sections) | Passing (435, 9 sections) | Same core suite |
| Physical allocator | Passing | Passing | Shared PMM from boot map; static-heap fallback |
| Virtual memory | Partial | Partial | Shared process core; per-process roots, NX/RO, anonymous mmap on both |
| Exception handling | Passing | Passing | arm64 user faults, IRQ and SVC return; EL1 sync panics |
| Platform discovery | ACPI/VT-d x86 | Passing (DTB + ACPI MADT/SPCR/MCFG/IORT/DSDT resources) | `platform discovery` host test (two-SMMU DTB/ACPI, PCIe ECAM/MMIO/ID maps) + arm64 DTB/ACPI logs; DTB > ACPI > QEMU virt defaults |
| Interrupt dispatch | Passing | Passing | x86 IDT/APIC; arm64 GICv2/GICv3 from discovered bases; minimal wired SPI registration used by SMMU event IRQ |
| Timer operation | Passing | Passing | x86 PIT/LAPIC; arm64 platform timer PPI (default 30) at 100 Hz |
| SMP startup | Passing | Passing | x86 and arm64 up to 8 CPUs (discovery-bounded); 4-CPU tests |
| SMP stress/lockdep | Passing (`make qemu-test` 4-CPU `hwtest`) | Passing (`make arm64-test`, arm64 platform/UEFI targets) | `src/core/lockdep.c` wraps HAL spinlocks and reports cycles/unbalanced/recursive acquisitions; `src/core/stress.c` runs 4 parallel Flows x2 Threads with capacity-1 blocking channels, arena/cap churn and page alloc/free (`arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=4 lockdep=OK status=OK`, `[hw] smp stress=OK ... lockdep=OK`); sustained 64-round fresh-reset stage (`arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=4 lockdep=OK status=OK`, `[hw] smp sustained=OK rounds=64 ... lockdep=OK`); timer preemption targets the current Thread and skips cooperative block windows; work stealing remains disabled |
| Work stealing | Disabled | N/A | `steal_one()` guarded by `&& 0` |
| Flow lifecycle | Passing | Passing | Core checks cover states, illegal transitions, suspend/resume, terminate quiescence, Flow Groups; `hwtest` reruns on 4-CPU x86 |
| Thread execution entity | Passing | Passing | Bounded Flow Thread sets, Serial/Parallel, shared Fuel, join/exit/fault; native `THREAD_CREATE`/`JOIN`/`EXIT` user Threads sharing Flow address space/file table with private 32-slot capability tables copied from the creator, per-Thread exit codes and process-exit/fault sibling cancellation, per-Thread TLS base via `THREAD_SET_TLS`/`GET_TLS`, per-Thread blocked signal masks (inherited at `THREAD_CREATE`, changed via `SIGPROCMASK`, restored by `SIGRETURN`), and per-Thread capability slot masks/rights ceilings (`THREAD_CREATE` flag bit 0 / `thread_create_restricted`, inherited/intersected, enforced across checks/grants/installs); host isolation assertions in `flow threads/fuel` and `thread.elf` on x86_64 and arm64 |
| Capability validation | Passing | Passing | Core checks; `ABI contract` checks frozen rights/feature/syscall constants; Flow/Flow-group cap masks and `thread.elf` capability denials |
| Native ABI/SDK | Passing (`sdk-test`, `ABI contract`, `abi-test` conform + thread + fresco stages) | Passing (arm64 init `abi=OK`, arm64 `conform.elf`/`thread.elf`/`fresco.elf`, aarch64 SDK sample link/build) | ABI v1.0 negotiation (positive + rejected major/feature/short buffer, tail zero-fill, features 0x7ffff), SDK-only x86_64 QEMU sample run (`[sdk] flow=OK`, `[sdk] PASS`), `conform.elf` executes the canonical 101-entry per-syscall matrix on x86_64 and arm64 (`[conform] matrix=101 arch=<arch> OK`, `conform=OK`) plus semantic edge probes (`[conform] edges=OK`: wide cap-index rejection, high-bit rights/flags/capacity rejection, data-only IPC receive cap cleanup, pipe rollback, ABI/namespace argument validation, native read/write pointer-fault no-consumption), `thread.elf` Thread/Flow/Flow-group ABI test on x86_64 and arm64, compiled Finter demo `finter.elf` (`[finter] OK`, `finter=OK`) on both architectures, Fresco renderer native test `fresco.elf` (`[fresco] OK`, `fresco=OK`, same checksum on x86_64/arm64) and host `make fresco-host-test` (135 checks, PPM snapshots, pthread tile equivalence), 32 host tests; full per-number table in `docs/syscall-matrix.md` |
| Linux compatibility runtime | Passing (`linux-test`, `aout-test`, host `test_persona`) | Passing explicit-unsupported policy: arm64 boot marker `compat: ... guard=OK`; capability persona shared selftest | x86_64 static/dynamic musl + `linux_negative.elf` (ENOSYS/EFAULT/escape/ARCH_SET_GS/native-gate closure) + `linux-sigthread.elf` (raw `clone(CLONE_VM)` per-Thread mask/altstack isolation) + `linux-threads.elf` (native sibling-Thread Flow clone: per-Thread tid/TLS, `CLONE_*_SETTID`, `CLONE_CHILD_CLEARTID` futex wake, Thread-only `exit`, process-wide `exit_group`) + `linux-conform.elf` (`dup`/`dup2`/`fcntl`/`readv`/`pread64`/`pwrite64`/`gettimeofday`/`readlink=EINVAL` gap coverage plus `EBADF`/`EFAULT`/`EINVAL` failure probes, `[linux-conform] edge=OK`, `[linux-conform] gap-syscalls=8 OK`), a.out 1994/negative bad-entry + RWX confinement, persona/module guards; every `FINTE_NR_*` ring-3 enum entry has an explicit x86_64 handler (`docs/syscall-matrix.md`); no arm64 ring-3 Linux ELF/a.out by design |
| Channel behavior | Passing | Passing | Core checks; paired endpoint close/peer-death, blocked-close wake, queued-cap release, 32-bit tags and service fail-closed lookup covered by host/init/kernel tests |
| Arena mapping | Passing | Passing | Page-scoped arena caps on both user demos |
| User-mode transition | Passing | Passing | x86 ring 3 `int 0x80`; arm64 EL0 `svc #0` |
| Process ABI | Passing (1 CPU) | Passing (4 CPUs) | dynamic fd table with dup/dup2/fcntl and shared open-file descriptions, demand-paged mmap, file-backed mmap, mincore, MADV_PAGEOUT, raw-block swap, COW fork, waitpid, exec, signal masks/SIGUSR1/2/SIGCHLD/defaults, SIGSTOP/SIGCONT job control, process groups via setpgid/getpgrp and group kill/waitpid, SIGALRM/SIGVTALRM/SIGPROF timers, cap transfer, service registry, ET_DYN load, churn, blocked abort, native Thread create/join/exit and Flow/Flow-group capability control (`thread.elf`) |
| Init/service supervisor | Passing (`make init-test`, shell-less) | Passing (init role in arm64 boot) | policy `view`/`mount`/`view=` composition and `namespace views=1 OK`, `view mount /data=OK`, `fs bridge legacy open/exec=OK`, `fs bridge concurrent=OK`, policy-driven start, paired endpoint request/reply channels with server-only caps, tagged RPC/data+cap replies, namespace-scoped fail-closed service discovery/audit, echo/fs capability narrowing, auth-probe/grant/write/console denial, SIGKILL reap/restart with fresh endpoints, stop cleanup |
| Filesystem service/path policy | Passing | Passing (host `filesystem service primitives`/`handles/generation` + shared self-check + arm64/x86 init selftests) | composite mount namespace tables (`NS_COMPOSE`, `FS_RESOLVE`, per-mount rights, arbitrary `/data` policy mount), bounded `/tmp` `ramfs`, scoped writable delegation, kernel-managed per-launch FS services with role views and reserved slots 30/31, user-space fs service namespace normalization + escape/write denial + write/rename/unlink RPCs, file-capability stat/read-only/recovery/restart, `FS_BIND` bridge routing native/Linux legacy open/stat/exec callers over service with private per-request reply endpoint caps (namespace-cap-free child executes `ucat.elf`; two concurrent bound children open via shared request endpoint), unbound runtime calls fail closed, arm64 heap free-block reuse fix (no multi-page leak), race-safe rename/replace/unlink transitions, exec probe read-only selftest |
| IPC endpoints/tags/service lifecycle | Passing (`make init-test`, host, kernel, arm64 init) | Passing (init selftest on arm64; shared kernel self-check) | paired endpoints, independent close/peer-death, blocked receiver wake, queued-cap release, request/reply tags (data+cap), namespace-scoped fail-closed service lookup, replacement rules and audit counters, supervisor endpoint pair bundles |
| User-space driver framework | Passing (`make driver-test`, VT-d + edu) | Passing (`make arm64-driver-test` DTB and `make arm64-uefi-driver-test` AAVMF ACPI, SMMUv3 + PCIe edu; `arm64-smmu-test`/`arm64-uefi-smmu-test` discovery/probe; `arm64-multi-smmu-test` dual live probe/IRQ lines) | device registry/rights, restricted MMIO-only child denial, MMIO/DMA/queue/IRQ binds, edu DMA window, unmapped DMA translation fault via VT-d or SMMUv3 event queue/IRQ (`driver edu0 iommu=OK`), GERROR/shared wired IRQ support, kill/restart stream/window revoke/domain teardown and re-attach, no shell; bounded arm64 scope documented |
| Block storage | Passing | Passing | x86 ATA/AHCI + polled NVMe (UEFI) + USB BOT; arm64 virtio-mmio legacy + modern enumerated from platform discovery |
| ISO/IMG boot | Passing | Passing | Local checks and CI arm64 targets |
| Hardware validation | Passing (bare metal + VMware UEFI) | Pending (discovery/GICv3 prerequisites implemented) | x86_64 `hwtest`; arm64 physical checklist in `docs/hardware-validation.md` |

## 5. Current coverage gaps

- No arm64 physical-hardware validation yet; QEMU covers DTB/ACPI discovery,
  GICv2/GICv3, SMMUv3 discovery/probe and virtio disks. x86_64 bare metal and
  VMware UEFI `hwtest` pass.
- No fd-table stress test beyond 256 descriptors or across concurrent closes;
  the 80-file disk test covers the former capability-slot limit.
- x86_64 process ABI runs on one CPU; arm64 covers 4 CPUs. Simultaneous
  fork/sleep/migration is not stress-tested; the deterministic 4-CPU kernel
  stress stage covers blocking channels/arenas/caps/page allocation and
  lockdep, not user-process migration or sustained load.
- No virtio IRQ or queue-stress test; the arm64 block driver is polled.
- No work-stealing stress test; stealing is disabled.
- Parallel Flow and shared-Fuel tests exist on host, 4-CPU x86 `hwtest`,
  `thread.elf` and arm64 4-CPU SMP; the deterministic 4-CPU SMP stress stage,
  a sustained 64-round fresh-reset stage and the lock-order checker run in x86
  `hwtest` and arm64 boot, while long-duration soak/fuzz SMP stress,
  work-stealing stress and blocking/robust user-space synchronization remain
  open; yield-based atomic mutex/semaphore/condition primitives are tested by
  `thread.elf` on x86_64 and arm64. Per-Thread TLS, signal
  masks, private capability tables and capability restriction masks are
  covered by `thread.elf`, `ABI contract` and host `flow threads/fuel`;
  `linux-sigthread.elf` and `linux-threads.elf` cover x86_64 Linux
  `clone(CLONE_VM)` native-Flow Threads, per-Thread mask/altstack/TLS state,
  clear-child-tid futex wake, Thread-only exit and process-wide `exit_group`.
- No transitive revocation test.
- No hardware user-space IRQ event/MSI-X delivery test (device IRQ bind/ack is
  exercised, but the edu driver polls completion); `make driver-test` covers
  the first ring-3 driver, explicit device-right denial, VT-d DMA confinement,
  unmapped-DMA fault readback and kill/restart resource release/reclaim.
- No standalone unidirectional endpoint objects, move semantics or preemptive
  endpoint revocation test; paired endpoint close/peer-death/tag/audit paths
  are covered by host, kernel selftest and init/driver QEMU tests.
- Native ABI v1.0 negotiation and SDK packaging are tested on x86_64 QEMU and
  by aarch64 sample compile/link + arm64 init/ABI; `thread.elf` covers native
  Thread/Flow/Flow-group verbs on both architectures, and the canonical
  per-syscall conformance matrix (`docs/syscall-matrix.md`, 101 native
  syscalls) is executed by `conform.elf` on both x86_64 and arm64. Full
  semantic edge-case fuzzing for every syscall and status-value ring-3
  wrappers remain unimplemented.
  Per-Thread TLS base, signal masks and capability restrictions are covered by
  `thread.elf`/`ABI contract` (native) and `linux-sigthread.elf` (Linux
  compatibility). Composite mount views, launcher-installed per-role FS
  services and the FS-service legacy bridge (including concurrent clients) are
  covered by host tests and `make init-test`; unbound runtime path calls fail
  closed and `pathsvc.c` is narrowed to low-level primitives. Private
  per-Thread capability tables are covered by host `flow threads/fuel`
  isolation assertions and `thread.elf` on both architectures.
- Linux compatibility is comprehensive only for the x86_64 fixture matrix;
  arm64 explicitly asserts ring-3 Linux ELF/a.out unsupported (no `svc`
  Linux persona or 32-bit entry); signed a.out signals, `readdir`, `select`
  and a.out `execve` remain limits.
- arm64 SMMUv3 discovery/probe, DTB and ACPI MCFG/DSDT/IORT PCIe discovery,
  stage-2 DMA confinement/fault/restart, four wired interrupt line discovery
  (event/PRI/SYNC/GERROR), shared-line dispatch/GERROR handling and dual
  live dynamic-SMMU probe (`smmus=2/2`) are tested; live concurrent
  multi-SMMU translation/>4 GiB device DMA validation, wider SID hardware
  testing, MSI/ITS delivery (QEMU SMMUv3 model has wired IRQ outputs only) and
  physical hardware validation remain open
  (`docs/fnka/drivers/arm64-smmu.md`); x86 IOMMU coverage is partial (QEMU
  VT-d device windows and selected kernel devices; no AMD-Vi).
- No unified boot-protocol conformance test.
- x86_64 physical and VMware UEFI validation pass; arm64 physical
  qualification remains.
- No long-running stress or leak test.

## 6. What a new feature needs

Before a feature is labeled **Implemented**:

1. A host or core unit test for the state machine and error paths.
2. A QEMU boot or integration test where the feature affects boot, interrupts,
   storage or userland.
3. An arm64 test if the feature claims cross-architecture support.
4. A negative test for the main denial or failure path.
5. A documented limitation if coverage is partial.

Before a release:

1. Run the host tests and core self-check.
2. Run the BIOS and UEFI CLI tests.
3. Run the disk tests.
4. Build and boot the arm64 kernel.
5. Build the release images and boot each image at least once.
6. Record the exact platforms and QEMU/firmware versions used.

## 7. Reporting

Test output should state:

- the architecture;
- the platform (QEMU machine, firmware);
- the test count and failures;
- any known skipped coverage.

An example claim is:

> “arm64 QEMU `virt` boots through AAVMF and passes the 435 core checks and
> 4-CPU SMP Flow checks.”

It is not:

> “Finte supports arm64.”

## 8. Open questions

- Which image boot checks should become mandatory CI jobs?
- How to run OVMF/AAVMF tests in CI reliably.
- How to add arm64 MMU/GIC/SMP tests without a second test harness.
- What stress duration and allocation pressure are meaningful.
- How to test hardware without risking unrecoverable boards.
- How to publish a machine-readable support matrix.
