# Kernel/user protection boundary

> **Status:** Partial — x86_64 has ring-3 user processes and arm64 has EL0
> processes, both with syscall entry and user-fault kill. The kernel still
> contains all drivers and filesystems.
>
> **Normative for:** trust levels, what belongs in the kernel, how components
> cross the boundary, and what the TCB currently contains.
>
> **Related:** [Capability](../concepts/capability.md), [Security model](../security/security-model.md),
> [Threat model](../security/threat-model.md), [Driver model](../drivers/driver-model.md).

## 1. Trust levels

The architecture uses three logical levels. They describe authority and
isolation, not necessarily three process types in the first implementation.

### Level 0 — Kernel Core

Responsibilities:

- CPU and per-CPU management;
- scheduler and dispatch;
- Flow and Thread lifecycle primitives;
- capability validation;
- physical and virtual memory management;
- address-space switching;
- Channel transport primitives;
- Arena mapping primitives;
- interrupt core;
- fundamental resource management.

The Kernel Core should remain small enough to reason about, test and audit.

### Level 1 — Trusted components

Potential contents:

- essential early drivers;
- selected performance-critical drivers;
- services that require privileged execution for a justified reason.

“Trusted” does not mean unrestricted access to every kernel object. Each
component needs an explicit authority boundary.

### Level 2 — Isolated components

Potential contents:

- ordinary device drivers;
- filesystem services;
- network services;
- logging and diagnostics;
- configuration and other system services.

These should run in user space where practical, communicating through Channels
and receiving resources through capabilities.

## 2. Current boundary

| Component | Current level | Notes |
| --- | --- | --- |
| Scheduler, memory, caps, Channels, Arenas | Level 0 | In-kernel |
| x86_64 ATA/AHCI block drivers | Level 0 | In-kernel |
| UEFI firmware Block I/O and ConIn | Not used by current loaders | Only available when a producer sets `fw_services` |
| Disk manager and lfc1/ext4/NTFS | Level 0 | In-kernel |
| Shell | Level 0 | In-kernel shell |
| `init.elf` and `ipc.elf` | Level 2 | x86 ring-3 and arm64 EL0 demo processes |
| Linux persona | Level 0 (compat runtime module) | Capability translator (`src/compat/linux_persona.c`, arch-neutral) and x86_64-only ring-3 runtime (`src/compat/linux_x86_64.c` with compile/persona/ENOSYS guards); arm64 ring-3 Linux unsupported by explicit policy/test |
| arm64 drivers/services | Level 0 | EL0 user mode and init/services exist; platform discovery/GICv3 and SMMUv3 discovery/probe exist, and the ring-3 edu driver host has an SMMUv3-backed DMA path on the QEMU DTB PCIe test (`make arm64-driver-test`); other devices remain pass-through |

The current x86_64 and arm64 UEFI loaders call `ExitBootServices` and clear
the firmware pointers. The kernel no longer relies on UEFI Block I/O or ConIn.
Firmware-service support remains in the code path only for a producer that
advertises `fw_services`. See [Boot protocol](boot-protocol.md).

## 3. Cross-boundary operations

### System calls

On x86_64, ring-3 enters through `int 0x80` and reaches
`finte_process_syscall()`. The current demo syscall set covers write, getpid,
exit, time, sleep, yield, IPC send/receive, shared-memory address and Arena
mapping. It is not the final native ABI.

Kernel-internal verbs use `finte_syscall(f, nr, args[6])` and a fixed verb
table. Verbs are serialized by the global core lock.

### Capability validation

Every cross-boundary operation that touches an object must validate a
capability in the calling Thread's private table (or, for Flow-targeted
control operations, the target Flow's primary Thread table). The kernel never
trusts a raw object handle supplied by userland as authority.

### User memory access

The x86 user-copy path walks the process page tables and validates:

- the virtual range is inside the user window;
- the page is present and user-accessible;
- writes require writable mappings.

Kernel pointers are never copied directly from user-controlled addresses.

### Faults

A user fault kills the user process and records a watchdog strike. A kernel
fault panics. The target contract must define per-fault policy for Threads and
Flows; see [Thread](../concepts/thread.md).

## 4. What belongs in the kernel

Keep in Level 0:

- CPU, interrupt and memory mechanisms;
- scheduler and context switch;
- capability and handle validation;
- Channel transport primitives;
- Arena mapping primitives;
- minimal early console;
- boot-time CPU and platform initialization.

Do not add without review:

- filesystem implementations;
- network protocols;
- ordinary device drivers;
- policy-heavy device discovery;
- logging and configuration services;
- desktop or application services.

Every kernel-resident driver increases the TCB and the impact of a defect.

## 5. Migration strategy

The move from the current kernel to the target boundary should be incremental:

1. Define stable interfaces for memory, IRQ, DMA and device resources.
2. Move one ordinary driver or service out of the kernel at a time.
3. Preserve a working boot and test path at every step.
4. Keep essential boot drivers in the kernel until a user-space replacement
   has a recovery path.
5. Do not move a component merely to match a diagram.

The first candidates are ordinary, recoverable devices and filesystem
services, not the interrupt controller, timer or boot console.

## 6. Invariants

1. A Level 2 component cannot access kernel memory or arbitrary physical
   memory.
2. A Level 2 component can only use capabilities granted to it.
3. A Level 1 component has an explicit, reviewed authority boundary.
4. Crossing the boundary validates capabilities and user pointers.
5. A user fault does not corrupt kernel state.
6. A kernel fault is not silently converted into a user-visible success.
7. The TCB is documented and does not grow by accident.

## 7. Current limitations

- Kernel-critical drivers and filesystems remain in the kernel; one isolated
  non-critical ring-3 test driver (QEMU edu) exists under init.
- The shell is in the kernel.
- x86 UEFI has no native USB-HID keyboard driver; USB-only systems need one
  for a non-serial console.
- arm64 has EL0 user mode, init/services, a ring-3 filesystem service with a
  policy-delegated scoped `/tmp` writable namespace and write/rename/unlink
  RPCs, shared device registry selftests and an SMMUv3-backed user-space
  driver DMA path for the allowlisted QEMU PCIe edu test device under both DTB
  and ACPI (multi-SMMU/wider-SID geometry and 39-bit IPA dynamic tables; live
  tests cover one mapped 16-bit SMMU below 4 GiB plus two probed dynamic
  SMMUv3 instances with four wired interrupt-line discovery, GERROR/shared
  line handling and polling fallback; physical >4 GiB DMA, concurrent
  multi-SMMU translation, MSI/ITS and physical hardware validation remain
  open).
- The device manager is kernel-resident and delegates only via the init-held
  device-manager capability; there is no user-space device-manager service or
  driver matching/hotplug layer.
- The native syscall ABI is frozen at v1.0 with `ABI_INFO` negotiation and
  additive feature bits; a ring-3 status/value wrapper remains future work.
  Per-Thread TLS base (`THREAD_SET_TLS`/`GET_TLS`), per-Thread signal state
  (`SIGPROCMASK`/`SIGRETURN`; actions/pending sets stay Flow/process-wide),
  private per-Thread 32-slot capability tables copied from the creator at
  Thread creation/fork with Thread-local FS bindings, and immutable per-Thread
  capability restriction masks (`THREAD_CREATE` flag bit 0 /
  `thread_create_restricted`; supported features `0x7ffff` including
  `IPC_CAP_MSG`) are implemented; composite mount views
  (`NS_COMPOSE`/`FS_RESOLVE`) and the `FS_BIND` bridge route native/Linux
  legacy path callers through explicit user-space FS-service endpoints.
  The launcher binds each Flow to a per-launch role-view FS service (client
  caps at slots 30/31), private per-request reply endpoints allow concurrent
  bridge callers, and `pathsvc.c` is narrowed to low-level service primitives
  and namespace helpers; unbound runtime path calls fail closed.
- The Linux capability persona runs in the kernel as a capability translator;
  the x86_64 ring-3 Linux ELF/a.out runtime is a separately compiled
  compatibility module (`src/compat/linux_x86_64.c`), excluded from arm64
  (ENOSYS stubs + SVC guard) and requiring an explicit `FINTE_PERSONA_LINUX`
  Flow.

## 8. Open questions

- Which drivers must remain in the kernel for boot and recovery?
- How do additional user-space driver targets get bus matching and I/O-port /
  hardware IRQ event delivery?
- How does a user-space driver recover from a device fault beyond owner-exit
  revoke/free plus init restart?
- What is the stable native syscall ABI?
- How does the shell become a user-space service?
- How is the TCB measured and reviewed over time?

## 9. Test evidence

- `src/core/process.c` plus `src/arch/x86_64/process.c` and
  `src/arch/arm64/process.c`: ELF loading, dynamic fd table, mmap, file-backed mmap, COW fork, waitpid, exec,
  signals, cap transfer, page tables, user copy validation and user faults.
- `make abi-test`: x86_64 process ABI suite on one CPU.
- `make arm64-test` / `make arm64-uefi-test`: EL0 `init.elf`, `procs`, the same
  process ABI suite on 4 CPUs, and user-fault kill.
- `procs` / `services`: isolation, IPC, shared memory, Arena caps and fault
  kill.
- `make driver-test`: Q35 + Intel VT-d + QEMU edu ring-3 driver host, explicit
  device rights, restricted-rights denial, DMA confinement/fault and
  kill/restart resource release/reclaim; no hardware user-space IRQ delivery
  test yet.
- `make init-test`/host/kernel/arm64 init: paired endpoint capabilities,
  independent close/peer-death notification, tagged request/reply correlation,
  namespace-scoped fail-closed service lookup, owner replacement rules, audit
  counters and queued-capability release on Channel destruction.
