# FNKA contracts

This directory is the normative contract set for **Finte Native Kernel
Architecture (FNKA)**. It describes both the behavior the current kernel
provides and the target behavior the project intends to provide.

The project roadmap is planning context. This directory is the source of truth
for terms, invariants, ownership rules, and support claims. If a document here
disagrees with the code, the code is the current behavior and the document must
be corrected or marked as a target.

## Status labels

Every contract uses one of four labels:

| Label | Meaning |
| --- | --- |
| **Implemented** | The behavior exists in the kernel and is covered by a repeatable test. |
| **Partial** | The behavior exists, but has known gaps, limited coverage, or a different shape than the target contract. |
| **Proposed** | The direction is accepted, but no implementation exists yet. |
| **Open** | No normative decision has been made. The document records the questions. |

A feature is supported only to the extent demonstrated by a repeatable test on
a named platform. "Boots in QEMU AArch64 `virt`" is a narrower claim than
"supports AArch64 hardware."

## Reading order

1. [Concepts overview](concepts/overview.md)
2. [Flow](concepts/flow.md)
3. [Thread](concepts/thread.md)
4. [Capability](concepts/capability.md)
5. [Fuel](concepts/fuel.md)
6. [Channel](concepts/channel.md)
7. [Arena](concepts/arena.md)
8. [Kernel boundary](kernel/kernel-boundary.md)
9. [Scheduler](kernel/scheduler.md)
10. [Memory model](kernel/memory-model.md)
11. [Interrupt model](kernel/interrupt-model.md)
12. [Native syscall ABI](kernel/syscall-abi.md)
13. [Boot protocol](kernel/boot-protocol.md)
14. [Testing contract](kernel/testing.md)
15. [Driver model](drivers/driver-model.md)
16. [Device model](drivers/device-model.md)
17. [DMA model](drivers/dma-model.md)
18. [arm64 SMMUv3 plan](drivers/arm64-smmu.md)
19. [x86_64 port](architecture/x86_64.md)
20. [arm64 port](architecture/arm64.md)
21. [Security model](security/security-model.md)
22. [Threat model](security/threat-model.md)

Flow Group is an optional organization layer:
[concepts/flow-group.md](concepts/flow-group.md).

Governance: [decision records](../decisions/), [coding standards](../development/coding-standards.md)
and [release engineering](../development/release-engineering.md).

## Current baseline

- Version: `0.3.1`, built as `0.3.1-<short commit>`.
- Architectures: x86_64 and AArch64.
- Primary validation: QEMU x86_64 (SeaBIOS and OVMF) and QEMU AArch64
  `virt` (direct ELF and AAVMF).
- Core tests: 32 host tests; 435 core checks (9 sections) on x86_64 and arm64;
  x86_64 1-CPU process ABI suite; arm64 platform probes for MMU, GIC/timer,
  4-CPU SMP including 4-CPU Serial/Parallel Flow and shared-Fuel checks, EL0
  user mode, the process ABI suite and virtio block storage.
- User mode: x86_64 ring 3 and arm64 EL0 share one process core with a fd
  table, `mmap`, `fork`, `exec`, per-Thread signal masks with process-wide
  pending sets/default actions,
  cap transfer, a native service supervisor (`init.elf`) and test services;
  `make init-test` proves shell-less boot into init with narrowed capability
  bundles and authorization denial.
- Release media: x86_64 BIOS/UEFI IMG and ISO; arm64 UEFI IMG and ISO.

## Status matrix

| Area | Current | Target | Evidence |
| --- | --- | --- | --- |
| Node table and handles | Implemented | Keep generation-checked handles | `src/core/object.c`, host tests |
| Capability authority | Partial | Default deny, derivation, transfer, revocation | `src/core/cap.c` (per-object masks, `FINTE_R_GRANT` transfer checks, node-wide epoch revocation), host tests, x86/arm64 ABI tests; transitive revocation domains and move semantics remain open |
| Flow lifecycle | Implemented (core + ring 3) | Multi-Thread, suspend/resume, termination | `src/core/flow.c`, host `flow lifecycle`/`flow suspend/cancel`, 9-section kernel self-check; capability-checked native verbs `FLOW_SELF_CAP`/`FLOW_INFO_CAP`/`FLOW_SUSPEND_CAP`/`FLOW_RESUME_CAP`/`FLOW_TERMINATE_CAP` (234-238) and `<thread.h>` wrappers; `thread.elf` in x86/arm64 ABI suites |
| Thread execution entity | Implemented (core + ring 3) | Handles, multiple Threads, parallel execution | `fthread_t` with bounded Flow Thread sets, joinable IDs, entry/arg, per-Thread context, and private 32-slot capability tables copied from the creator at creation/fork with Thread-local FS bindings; native `THREAD_CREATE`/`THREAD_JOIN`/`THREAD_EXIT` (231-233) start EL0/ring-3 Threads with explicit user stack/arg, per-Thread exit codes, process-exit/fault sibling cancellation, and Process Flow Parallel mode; `THREAD_SET_TLS`/`THREAD_GET_TLS` (239/256) provide per-Thread user TLS base restored across switches, and per-Thread blocked signal masks/saved handler frames are maintained per Thread (native `SIGPROCMASK`/`SIGRETURN`; Linux-compat altstacks are per Thread; actions/pending sets stay Flow/process-wide); `THREAD_CREATE` flag bit 0 / `thread_create_restricted` add immutable per-Thread capability slot masks and rights ceilings inherited/intersected across Threads and enforced centrally; drops/installs are Thread-local |
| Flow concurrency | Implemented (core) | Serial and Parallel modes | immutable `fflow_mode_t`, Serial FIFO and Parallel multi-CPU dispatch, shared Fuel; native user processes run Parallel Flows; arm64 4-CPU `arm64 smp flow` PASS |
| Flow Groups | Implemented (core + ring 3) | Organization layer without authority | `FINTE_NODE_FLOW_GROUP`, membership refs, suspend/resume, two-phase terminate, `READ|CONTROL|GRANT` cap mask; native `FLOW_GROUP_*` (223-229) over Flow capabilities; group Fuel accounting/limits/nesting remain future work |
| Fuel accounting | Implemented (core) | Flow-level CPU budget shared by Threads | `src/core/sched.c` atomic shared charging/epoch refill; host `flow threads/fuel`, arm64 SMP fuel check |
| Channel transport | Partial | Endpoint authority; explicit ownership and peer-death lifecycle | `src/core/channel.c`: fixed queues, cap attachments (GRANT-checked), paired `FINTE_NODE_ENDPOINT` objects with independent rights/close/peer-dead notification, 32-bit tags for request/reply correlation, queued-cap release; host/kernel/init tests; separate unidirectional objects/move semantics remain future |
| Arena mapping | Partial | Explicit lifetime, revocation, cross-arch user maps | `src/core/arena.c`, both process backends |
| Scheduler | Partial | Multi-Thread dispatch, work stealing, policies | `src/core/sched.c`; Serial/Parallel dispatch, shared Fuel, suspend/terminate reaping, exit/reap split, orphan reaping, channel waiter cleanup and pipe OFD hold implemented; HAL spinlocks are traced by the `src/core/lockdep.c` lock-order checker and exercised by the 4-CPU `src/core/stress.c` stage; work stealing still disabled |
| Physical/virtual memory | Partial | Both architectures own MMU and allocator | PMM; shared process core; Flow-owned refcounted spaces; x86 CR3 + arm64 ASID roots; W^X enforced in `finte_as_map` |
| Interrupts and timers | Partial | IDT/GIC, timer IRQ, IPI on both | x86 IDT/APIC/PIT; arm64 GICv2/GICv3 (DTB/ACPI-discovered bases/version), generic timer IRQ (platform timer hwirq, default PPI 30), SGI IPI, minimal wired SPI registration used by SMMUv3 event faults (edge/Group1 NS/boot-CPU affinity); no general driver SPI framework or MSI/ITS |
| SMP | Partial | Same semantics on both | 4-CPU x86 and 4-CPU arm64 PSCI; stealing disabled |
| Boot handoff | Implemented | Parse ACPI/DTB in platform services | `boot.h`, `bootinfo.c`, three producers; PMM consumes the map; `src/platform/` bounded DTB + ACPI MADT/SPCR/MCFG/IORT/DSDT-resource parsers select DTB > ACPI > QEMU virt defaults and feed arm64 MMU/HAL/GIC/PSCI/virtio/SMMU/PCIe discovery (host + QEMU tests, including AAVMF UEFI driver enforcement) |
| Kernel/user boundary | Partial | Small kernel, isolated drivers/services | `src/core/process.c` + x86/arm64 arch backends; startup roles and namespace views added; kernel-created demo processes remain a bootstrap exception |
| Driver framework | Partial | Hybrid kernel/user drivers | kernel device registry/manager with explicit `MMIO/IRQ/DMA/QUEUE/RESET` device capabilities, allowlisted x86 PCI discovery (QEMU edu), VT-d window replacement/revocation/fault readback, ring-3 `drvhost.elf` driver host with restricted-rights denial and kill/restart containment (`make driver-test`); arm64 adds SMMUv3 DTB/ACPI discovery/probe (`arm64-smmu-test`, `arm64-uefi-smmu-test`), PCIe ECAM/MMIO/ID-mapping discovery from DTB `iommu-map` or ACPI MCFG/DSDT/IORT, multi-SMMU/wider-SID geometry (8..20-bit), stage-2 domains over 39-bit IPA with dynamic tables and explicit teardown, four-line event/PRI/SYNC/GERROR wired SPI discovery with shared-line GERROR handling and polling fallback, SMMU-backed DMA fault/revoke/restart containment for PCIe `edu` under DTB (`make arm64-driver-test`) and AAVMF ACPI (`make arm64-uefi-driver-test`), and dual live dynamic-SMMU probe/IRQ-line validation (`make arm64-multi-smmu-test`); live QEMU tests cover one mapped 16-bit SMMU below 4 GiB and two probed SMMUv3 instances; kernel-critical storage/filesystem/network/input drivers remain kernel-resident; live >4 GiB DMA, concurrent multi-SMMU translation, MSI/ITS (QEMU SMMUv3 has wired IRQ outputs only), hotplug/bus matching and user-space devmgr service remain open |
| Native ABI | Frozen baseline (v1.0) | Stable Finte ABI and native libc/SDK | `finte_abi.h` + syscall 222 `ABI_INFO` version/feature/size negotiation (features 0x7ffff including `THREADS`/`FLOW_GROUPS`/`THREAD_CAPS`/`NS_MOUNTS`/`FS_BRIDGE`/`IPC_CAP_MSG`), documented register convention, frozen rights/syscall/struct layouts, canonical 101-entry per-syscall conformance matrix (`src/include/finte/syscall_matrix.h`, `docs/syscall-matrix.md`, `conform.elf` on x86_64+arm64), `libfinte.a` freestanding libc/service/device/thread wrappers + `crt0`, `make sdk`/`make sdk-test` packaged headers/libs/linker scripts/example run in QEMU for x86_64 with arm64 sample link; dynamic fd table/mmap/mincore/swap/COW fork/waitpid/exec/signals/job control/timers/cap transfer/service discovery/ET_DYN remain; native libc is bounded (not POSIX), per-Thread signal masks are kernel-supported through raw `SIGPROCMASK`, and ring-3 status/value wrappers remain future work |
| Linux compatibility runtime | Partial (isolated x86_64 ring3; explicit arm64 scope) | Optional runtime module, capability-backed, explicit architecture policy | `src/compat/{linux_persona,linux_x86_64,linux_stub,linux_guest,compat_runtime}.c`, `src/include/finte/compat_runtime.h`; x86 ring-3 ELF/a.out x86-only with compile/runtime guards, persona/native gate separation, RWX confinement, negative fixture `linux_negative.elf`, clone/Thread fixtures `linux-sigthread.elf`/`linux-threads.elf`, ring-3 syscall gap fixture `linux-conform.elf` (`dup`/`dup2`/`fcntl`/`readv`/`pread64`/`pwrite64`/`gettimeofday`/`readlink=EINVAL`), all `FINTE_NR_*` enum entries handled x86_64 (`docs/syscall-matrix.md`), arm64 `compat: ... guard=OK` in `arm64-test`/`arm64-uefi-test`; full POSIX/Linux compatibility remains out of scope |
| Security model | Partial | Capability revocation, DMA isolation, measured TCB | this directory; console/signal/swap/dynsvc gating, namespace-bound path views, explicit device resource capabilities, exclusive claim/owner-exit revoke/free, x86 VT-d confinement and arm64 SMMUv3 confinement for the denied/restarted ring-3 driver host (DTB and ACPI PCIe discovery, domain table teardown, four-line event/PRI/SYNC/GERROR discovery, shared-line/GERROR handling and polling fallback, dual live dynamic-SMMU probe), paired endpoint capabilities with close/peer-death wakeup, namespace-scoped fail-closed service discovery and service audit counters implemented; revocation domains, live concurrent multi-SMMU/>4 GiB/wider-SID/MSI arm64 validation and preemptive device/endpoint revocation remain targets |
| User-space init/services | Partial | Service supervisor, capability bundles, policy, restart/stop, filesystem/driver services | `src/user/init.c` (`FPROC_ROLE_INIT` with read-only root namespace, write-only console, devmgr cap, and scoped `/tmp` writable namespace; `/init.policy` `service ... [writable]` + `driver` policy lines; paired endpoint request/reply channels with server-only caps; tagged RPC; auth-probe denial; kill/restart/stop; devmgr cap delegation only to driver hosts), `echo_svc.elf`, ring-3 filesystem `fs_svc.elf` with policy-composed mount views (`view`/`mount`/`view=`, `NS_COMPOSE`, `FS_RESOLVE`, per-mount READ/WRITE ceilings, arbitrary `/data` mount), file-capability IPC (`FS_NS_ROOT`/`FS_OPEN`/`FS_OPEN_CRED`/`FS_STAT`/`FD_FROM_CAP`), write/rename/unlink RPCs (`FS_RENAME`/`FS_UNLINK`), bounded `/tmp` `ramfs`, explicit `FS_BIND` kernel bridge plus launcher-installed per-role FS-service endpoint caps (reserved slots 30/31, private per-request reply endpoint caps, concurrent bridge test; unbound runtime path calls fail closed, `pathsvc.c` narrowed to low-level primitives), ring-3 `drvhost.elf` QEMU edu driver with VT-d/SMMUv3 DMA/fault/restart verification, `make init-test` and `make driver-test` shell-less boot |
| Tests | Partial | Full cross-architecture semantic matrix | 32 host tests; 435 core checks (9 sections); x86 BIOS/UEFI/disk + 1-CPU ABI + 4-CPU `hwtest` + shell-less `init-test` + Q35/Intel VT-d/QEMU edu `driver-test` + `sdk-test`; arm64 DTB/ACPI discovery (MADT/SPCR/MCFG/IORT/DSDT resources), GICv2/GICv3, SMMUv3 discovery/probe, PCIe edu SMMUv3 wired-event-IRQ/DMA fault/revoke/domain-teardown/restart under both DTB (`arm64-driver-test`) and AAVMF ACPI (`arm64-uefi-driver-test`), dual live dynamic-SMMU discovery/probe + per-instance IRQ lines (`arm64-multi-smmu-test`), MMU/timer/4-CPU SMP including Parallel Flow, deterministic 4-Flow/8-Thread SMP stress/lockdep stage plus sustained 64-round fresh-reset stage (`arm64 smp stress sustained`, `[hw] smp sustained`) and init supervisor, user/ABI/disk direct+UEFI (including GICv3/SMMU/ACPI-IORT runs); canonical 101-syscall native conformance matrix executed by `conform.elf` on x86_64 and arm64 (`[conform] matrix=101 arch=<arch> OK`, documented in `docs/syscall-matrix.md`); native Thread/Flow-group ring-3 ABI covered by `thread.elf` on x86_64 and arm64 (`[thread] OK`, `thread=OK`); Fresco tile-parallel 2D/3D renderer covered by host `make fresco-host-test` (135 checks, PPM snapshots, pthread equivalence) and native `fresco.elf` on x86_64/arm64 (`[fresco] OK`, `fresco=OK`, identical checksum); Linux ring-3 syscall gap fixture `linux-conform.elf`; negative tests include malformed FDT/ACPI rejection without snapshot mutation, malformed native ELF, namespace view/escape/write denial, injected shell pipe/fork failures, console-rights denial, init auth probe/denials, ABI major/feature/short-buffer rejection + tail zero-fill, restricted device-right claim denial, unmapped-DMA VT-d/SMMUv3 fault, driver kill/restart release, endpoint close/peer-death, blocked-close wake, queued-cap release, service scope/replacement/audit and dead-peer fail-closed lookup; sustained SMP stress and physical >4 GiB/wider-SID/MSI-ITS hardware coverage still limited |

## P0 decisions

The six P0 concept contracts now contain a **Resolved P0 decisions
(2026-11-22)** section:

- [Flow](concepts/flow.md) — task/Thread ownership, explicit lifecycle,
  Serial/Parallel modes, shared Fuel, suspend/resume, termination quiescence
  and Flow Groups.
- [Thread](concepts/thread.md) — bounded Flow Thread sets, scheduler dispatch,
  join/exit/fault escalation, cancellation, private per-Thread capability
  tables copied from their creators, and per-Thread restriction masks.
- [Capability](concepts/capability.md) — frozen v0.1 rights plus additive
  device resource rights (`MMIO`/`IRQ`/`DMA`/`QUEUE`/`RESET`/`POWER`) and
  endpoint capability rights (`SEND`/`RECV`/`CONTROL`/`GRANT`), per-object
  masks, copy-only grant and individual revocation.
- [Fuel](concepts/fuel.md) — abstract quantum unit, Flow ownership, event-driven
  refill and strict bands.
- [Channel](concepts/channel.md) — one object with directional rights, copy/share
  attachments, full close and fixed capacity.
- [Arena](concepts/arena.md) — writable scoped x86 mappings, no unmap/revocation
  in v0.1, deferred read-only and cross-arch mappings.

The multi-Thread Flow/Thread model is implemented in the core and native
ring-3 ABI: `fthread_t` owns execution state, the scheduler dispatches Threads
in Serial or Parallel Flows, explicit suspend/terminate/group lifecycle
operations are tested, and `THREAD_*`/`FLOW_*`/`FLOW_GROUP_*` syscalls with
`<thread.h>` wrappers expose them safely (`thread.elf` on x86_64 and arm64).
See [Thread](concepts/thread.md) and [Flow](concepts/flow.md).

## Known gaps and documentation debt

These are deliberately called out so the docs do not overstate the current
system:

- **Work stealing is currently disabled.** `steal_one()` exists in
  `src/core/sched.c`, but the scheduler guards the call with `if (!t && 0)`.
  Current `smp` output therefore reports `steals=0`. Migration works.
- **Multi-Thread Flow support is implemented in the core and native ABI.**
  `fflow_t` owns shared Fuel, persona, immutable concurrency mode and a
  bounded Thread set; `fthread_t` owns context, stack, CPU affinity, ID,
  scheduler links, blocking state, a private 32-slot capability table copied
  from its creator (with restriction masks and a Thread-local FS binding).
  Explicit Flow states, suspend/resume, termination quiescence, joinable
  Threads, fault escalation and Flow Groups pass host and x86/arm64 kernel
  tests. Native user Thread/group verbs, per-Thread TLS/signal state, private
  per-Thread capability tables with restriction masks, composite mount
  namespace views and the FS-service legacy-caller bridge are implemented;
  x86_64 Linux `clone(CLONE_VM)` threads run as native sibling Threads in one
  Parallel Flow (bounded by the 8-Thread Flow limit) with `linux-threads.elf`
  QEMU coverage.
- **Boot Protocol v1 is produced, validated and consumed by the PMM.** arm64
  parses ACPI/DTB through the bounded platform layer (`src/platform/`) into a
  fixed snapshot for RAM/UART/GIC/timer/PSCI/SMMU/virtio discovery; x86
  consumes ACPI DMAR for VT-d. Both UEFI loaders call `ExitBootServices`; x86
  UEFI input is serial/PS/2 until a native USB-HID driver exists.
- **Both architectures share one process core.** ELF loading, user copy,
  syscall dispatch, fd tables, `mmap`, `fork`, `exec`, signals and cap transfer
  live in `src/core/process.c`; arch files only own page tables, roots, trap
  frames and EL0/ring-3 entry. Address spaces are refcounted and Flow-owned, so
  flow death frees page tables even without `proc_destroy()`.
- **The process ABI is functional but bounded.** Fork is copy-on-write,
  anonymous mappings are capped at 128 pages each (64 mappings / 2048 pages
  per process), the fd table grows to 256 slots
  with shared open-file descriptions, and demand paging, `mincore`,
  `MADV_PAGEOUT` and raw-block swap are implemented. Signals cover masks,
  pending sets, SIGUSR1/2/SIGCHLD, default TERM/INT/SEGV, SIGSTOP/SIGCONT and
  SIGALRM/SIGVTALRM/SIGPROF timers. Remaining limits are guard pages, stack
  growth, automatic reclaim under PMM pressure and the full Linux
  libc/TLS/dynamic-linker layer. arm64 now has ACPI/DTB discovery and GICv3;
  static-heap fallback remains for direct `-kernel` boot, and SMMUv3
  translation/DMA enforcement remains a documented gap.
- **The Linux persona is experimental and isolated.** It demonstrates syscall
  translation and a subset of POSIX-shaped operations and is not full Linux
  compatibility. T5.2 isolates the capability persona (`src/compat/linux_persona.c`)
  and the x86-only ring-3 runtime (`src/compat/linux_x86_64.c`), enforces
  persona/architecture gates and ENOSYS stubs on arm64, confines a.out RWX to
  its opt-in address space, and adds negative/security fixtures.
- **Physical validation is partial.** x86_64 passes `hwtest` on bare metal and
  under VMware UEFI. arm64 ACPI/DTB discovery, GICv2/GICv3 and SMMUv3 probe are
  QEMU-tested; physical arm64 qualification (including RPi5 planning) remains
  pending in `docs/hardware-validation.md`.
- **The native ABI v1.0 baseline is frozen and packaged.** `finte_abi.h`,
  syscall `ABI_INFO`, the register/syscall/capability contract and the SDK
  (`make sdk`/`make sdk-test`) define the published baseline; the internal
  verb table remains a control-plane surface. Native Thread/Flow/Flow-group
  ring-3 verbs, `<thread.h>` wrappers, per-Thread TLS base
  (`THREAD_SET_TLS`/`THREAD_GET_TLS`), signal masks and private per-Thread
  capability tables with restriction masks are exposed; a separate ring-3
  status/value wrapper, dedicated Thread objects, transitive revocation
  domains/move semantics and broader libc coverage remain future work.
- **Kernel-created demo processes are a bootstrap exception.** Processes
  created directly through `finte_proc_create()` receive no namespace unless a
  kernel test grants one explicitly and retain the bootstrap console allowance;
  normal launcher paths (`finte_usermode_run_role`) install role-specific
  namespace and console capabilities.

## How to change a contract

1. Decide whether the statement is a decision, a proposal, or an open question.
2. Update the status label and the status matrix in this README.
3. Add or update a test reference. If no test exists, do not label it
   Implemented.
4. Record ownership and failure semantics, not only the happy path.
5. Keep architecture-specific behavior in the architecture documents; keep
   shared semantics in the concept and kernel documents.

## Non-goals of this directory

- It is not a full formal specification or a security proof.
- It is not a hardware compatibility list.
- It does not replace the roadmap or release notes.
- It does not claim that every proposed item will ship in a particular
  release.
