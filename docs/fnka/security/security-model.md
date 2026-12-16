# Security model

> **Status:** Partial — capabilities, handle generations, ring-3 isolation,
> user-pointer validation, device resource capabilities, a ring-3 driver host
> and x86 VT-d DMA confinement exist. Transitive revocation domains, arm64
> SMMU/IOMMU isolation, signed boot and a stable audit model remain open.
>
> **Normative for:** assets, trust boundaries, security invariants and the
> current limits of isolation.
>
> **Related:** [Threat model](threat-model.md), [Capability](../concepts/capability.md),
> [Kernel boundary](../kernel/kernel-boundary.md), [Driver model](../drivers/driver-model.md).

## 1. Security goals

1. **Kernel integrity** — a user Flow cannot corrupt kernel memory or control
   CPU state.
2. **Authority confinement** — a Flow can only use objects for which it holds
   a valid capability with the required rights.
3. **Memory isolation** — Flows cannot read or write each other's private
   memory without an explicit shared mapping.
4. **IPC integrity** — a message cannot forge authority, leak a sender's
   capability index, or outlive its backing object.
5. **Boot integrity** — the kernel is loaded from the intended image and does
   not trust unvalidated boot data.
6. **Availability** — a faulty or malicious Flow cannot trivially starve the
   scheduler or exhaust all kernel objects.
7. **Recoverability** — a failing ordinary driver or service should not
   automatically take down the kernel.

## 2. Assets

- Kernel code, data, page tables, interrupt state and scheduler state.
- Capability tables and node reference counts.
- Flow, Thread, Channel, Arena and device objects.
- User address spaces, stacks and shared mappings.
- Boot image, kernel image, initrd and configuration.
- Persistent filesystems and storage.
- Device MMIO, IRQ lines, DMA windows and firmware services.
- Availability of CPU time and object pools.

## 3. Trust boundaries

| Boundary | Current status |
| --- | --- |
| Ring 3/EL0 → kernel syscall | x86_64 ring 3 and arm64 EL0; user pointers validated |
| Kernel → firmware | Boot-time only; both UEFI loaders exit Boot Services |
| Kernel → device | Kernel-critical drivers are in-kernel; x86 VT-d confines selected kernel DMA devices and claimed user-space device windows (QEMU edu driver host); arm64 SMMUv3 confines claimed DTB/ACPI PCIe edu windows (multi-SMMU/wider-SID geometry, dynamic 39-bit IPA tables, explicit teardown, four-line event/PRI/SYNC/GERROR interrupt discovery, shared-line/GERROR handling with polling fallback; live one mapped 16-bit SMMU <4 GiB and two probed SMMUv3 instances), while other devices remain pass-through |
| Bootloader → kernel | Boot Protocol v1 validated by the kernel; Secure Boot signing/A-B update paths exist when keys are configured |
| Flow → Flow | Capability and page-table isolation |
| Service → service | Channels and explicit Arena caps |
| User-space driver → device | Device capability with explicit `MMIO`/`IRQ`/`DMA`/`QUEUE`/`RESET` rights; exclusive claim, VT-d window on x86, owner-exit revoke/free |
| Kernel → userland | Native ABI v1.0 frozen (`ABI_INFO` negotiation, additive feature changes with new majors/feature bits); user pointers copied/validated, each Thread owns a private 32-slot capability table copied from its creator with inherited restriction masks |

## 4. Principles

### Default deny

A newly created Flow's primary Thread has an empty capability table; each new
Thread receives a private copy of its creator's table and restrictions, and
access requires an explicit grant.

### Least authority

Capabilities should carry the minimum rights and, where useful, a range
(`FINTE_CAP_SCOPED`). A send-only endpoint should not carry receive or control
authority.

### Explicit ownership

Every object, message, mapping, DMA buffer and device resource needs an owner
and a destruction rule.

### Fail closed

A missing capability, stale handle, wrong object type or invalid range returns
an explicit error. The kernel does not guess or silently widen authority.

### Small TCB

Keep the kernel core, boot chain and kernel-resident drivers small and
reviewable. Every addition to the TCB needs a security rationale.

### No ambient hardware access

A user-space driver must receive MMIO, IRQ and DMA capabilities. It must not
map arbitrary physical memory or program arbitrary device registers.

## 5. Current mechanisms

- **Capability table per Flow.** Verbs take local table indices, not raw
  handles as authority.
- **Generation-checked handles.** A reused node slot increments the generation,
  so stale handles fail.
- **Node reference counting.** Caps, queued messages and scheduler ownership
  retain objects.
- **User-mode isolation.** x86_64 uses private PML4 roots with a supervisor-only
  low identity map; arm64 uses per-process TTBR0 roots/ASIDs and EL0. Code is
  W^X (`finte_as_map` rejects write+execute unless the historical a.out loader
  opts in).
- **User-pointer validation.** Native/Linux copy-in/out paths validate user
  ranges, page presence and write permission before copying.
- **Per-CPU TSS/GDT.** User processes can run on APs without sharing a single
  TSS.
- **Capability masks, transfer checks and node-wide revocation.** Install
  validates per-object masks; channel attachments and service registration
  require `FINTE_R_GRANT`; `CAP_REVOKE` advances the object epoch; console,
  signal/kill, swapon and dynsvc paths require capabilities/session authority.
- **Namespace-bound path views and policy mount composition.** Namespace
  capabilities own a root view or a bounded composite mount table (up to 12
  virtual mount points mapped to real roots with per-mount READ/WRITE
  ceilings); paths normalize below the selected mount, reject `..`, and require
  matching capability and mount rights. `NS_COMPOSE`/`FS_RESOLVE` derive only
  intersected rights from held namespace capabilities; mount roots and
  duplicate virtual paths cannot be bypassed or overwritten. Init policy
  composes named views (`view`/`mount`/`view=`) and `FS_BIND` routes legacy
  native/Linux open/stat/exec callers over explicit FS-service endpoint caps
  with client uid/gid checks (`FS_OPEN_CRED`). The kernel launcher also starts
  a per-launch ring-3 FS service with the role view and installs request/reply
  endpoints at reserved slots 30/31; each bridge request attaches a private
  reply endpoint cap (extended `IPC_RECV_CAP`) so concurrent flows have
  isolated replies. Unbound or stale-bound runtime path calls fail closed;
  direct initrd loading is limited to the kernel launch bootstrap. Startup
  roles grant read-only namespace to ordinary native apps, write to the shell,
  and explicit control to admin/test launchers. Init gets a read-only root
  namespace plus scoped writable/mounted views for explicit delegation to a
  policy-marked filesystem service; root/subtree write/rename/unlink requires
  `READ|WRITE` on the matching mount and capability views, and mount roots
  cannot be mutated. Bound FS endpoint caps are explicit authority inherited
  by forked children; masking a namespace cap does not narrow the service's
  view.
- **Resource-bound file operations.** Open file handles follow renames and are
  invalidated on unlink instead of retargeting a new pathname.
- **Watchdog.** Three abnormal events lead to panic and power-off.
- **No ambient path namespace in the core.** Paths are resolved by the ring-3
  filesystem service through resource-bound namespace views/mount tables, not
  by the core object table. Composite mount views and the low-level
  `pathsvc.c` service primitives check canonical paths, mount/root containment
  and rights; `fs_svc` write/rename/unlink RPCs only succeed inside writable
  mounts (`/tmp` and policy-mounted `/data` backed by bounded ramfs in the
  bootstrap policy). Launcher-installed per-role services and `FS_BIND`
  endpoints route legacy callers through the service; unbound runtime callers
  fail closed.
- **Endpoint-scoped IPC and fail-closed discovery.** Paired
  `FINTE_NODE_ENDPOINT` capabilities carry independent `SEND`/`RECV`/`CONTROL`
  authority and are released with node refs: explicit close marks the peer
  closed, abnormal release marks it dead and wakes blocked callers; queued
  messages/caps drain or release deterministically. Service registration/
  lookup requires a readable namespace capability scope, only Channel/Endpoint
  types with `GRANT`, and checks endpoint liveness so dead service peers fail
  closed before unregistration. Service replacement is owner-only and audit
  counters track registrations/updates/lookups/denials/owner exits. Tagged
  messages (`IPC_SEND_TAG`/`IPC_RECV_TAG`, tagged cap replies) allow
  request/reply correlation.
- **Explicit device resource authority.** Devices are `FINTE_NODE_DEVICE`
  objects managed through a `FINTE_NODE_DEVMGR` capability (CONTROL for
  enumeration/claim). `DEV_CLAIM` takes an explicit subset of
  `MMIO|IRQ|DMA|QUEUE|RESET|POWER`; each resource syscall rechecks the right and
  owner. Only granted MMIO/DMA/queue windows are mapped into the owner process;
  a restricted MMIO-only claim cannot allocate DMA/queue or bind IRQ.
- **Driver containment and teardown.** The ring-3 `drvhost` test driver drives
  QEMU edu through the device manager; on owner exit the kernel clears PCI
  bus-master, revokes/clears the VT-d domain, unmaps and frees granted pages,
  clears grants and marks the device faulted, so restart cannot inherit old
  DMA authority. Unmapped DMA raises a VT-d fault readable via
  `DEV_FAULT_INFO`.

## 6. Current limitations

- No transitive capability revocation or revocation domains; `CAP_REVOKE` is
  node-wide.
- No capability move semantics; attachments/grant copy with `FINTE_R_GRANT`.
  Paired endpoints wrap one bidirectional Channel; separate unidirectional
  endpoint objects and preemptive endpoint revocation while the owner remains
  alive are future work. IPC tags are carried data, not authentication; a
  trusted service still relies on its endpoint capability and namespace scope.
- Per-object masks are validated on install, but the capability ABI still
  uses the provisional v0.1 rights vocabulary.
- x86 VT-d protects selected kernel DMA devices (PCnet/AHCI/NVMe/xHCI) and
  claimed user-space driver windows (QEMU edu); other devices remain
  pass-through. arm64 SMMUv3 discovers PCIe/SMMU topology from DTB or ACPI
  (MCFG/DSDT/IORT), attaches claimed PCIe `edu` StreamIDs to stage-2 domains,
  frees domain tables on revoke and enforces granted DMA windows with wired
  event/GERROR IRQ, shared-line dispatch and polling fault/restart coverage
  (`make arm64-driver-test`, `make arm64-multi-smmu-test` dual live
  discovery/probe and `make arm64-uefi-driver-test`); other arm64 devices
  (virtio-mmio, kernel drivers) remain pass-through, and live concurrent
  multi-SMMU translation/>4 GiB DMA, wider-SID hardware, MSI/ITS and physical
  hardware validation are still open.
- The first isolated user-space driver host drives only the allowlisted QEMU
  edu test device. Kernel-critical storage/network/input/console drivers remain
  kernel-resident; there is no user-space device-manager service, PCI I/O-port
  grant or hardware IRQ event delivery to user space yet.
- Device revocation occurs on explicit release or owner exit; there is no
  preemptive revoke of a still-running other Flow and no transitive capability
  revocation/audit trail for device grants beyond state counters.
- Secure Boot/signing and signed A/B update paths exist but depend on external
  production keys; local default builds are unsigned.
- Boot Protocol v1 is validated and PMM consumes the memory map; arm64 parses
  ACPI/DTB through bounded platform parsers into a fixed platform snapshot
  (RAM/UART/GICv2/GICv3/timer/PSCI/SMMUv3/PCIe/virtio-mmio) and SMMUv3
  stage-2/stream-table DMA enforcement on the QEMU DTB and UEFI/ACPI paths,
  while a full device model (arbitrary PCIe/DSDT/AML binding, stream-ID
  topology beyond the bounded parser), live >4 GiB/MSI validation and
  physical-hardware validation remain open.
- Compatibility runtimes are isolated under `src/compat/` with compile/persona
  guards: the Linux translator requires `FINTE_PERSONA_LINUX`; the x86_64
  ring-3 runtime routes file/process/memory operations through
  capability-checked namespace/fd/address-space adapters, closes the native
  syscall gate to Linux-persona flows and is excluded from arm64 (ENOSYS stubs
  + SVC guard; explicit test markers). Historical a.out RWX requires the
  private-space `allow_rwx` opt-in; native mappings remain W^X. Full POSIX
  permission semantics beyond the shared namespace/UID checks remain a limit.
- The global core lock serializes verbs; a blocking or long-running verb can
  affect other CPUs. A lightweight lock-order dependency checker wraps every
  HAL spinlock, the deterministic 4-CPU SMP stress stage and the sustained
  64-round fresh-reset stage exercise channels, arenas, capabilities, page
  allocation and AP parking/quiescence under it; long-duration soak/fuzz
  coverage remains limited.
- No audit log beyond counters; fixed pools/user virtual layout; no KASLR or
  side-channel mitigations.
- Physical x86_64 validation has passed; physical arm64 qualification remains.

## 7. Security invariants

1. A Flow cannot access an object without a valid capability.
2. A capability never grants more rights than its parent.
3. A stale handle never aliases a new object.
4. Ring 3 cannot read or write supervisor memory.
5. A user pointer is validated before the kernel dereferences it.
6. A queued message's attached nodes remain alive until delivery or release.
7. A dead Flow's capabilities are dropped before final release.
8. A claimed device behind x86 VT-d or the arm64 SMMUv3 path cannot access
   memory outside its granted DMA/queue window (tested for QEMU edu on both;
   arm64 SMMU scope is bounded and other devices remain pass-through).
9. A user-space driver cannot claim/map MMIO, allocate DMA/queue or bind IRQs
   without the corresponding device capability authority.
10. A released/faulted driver cannot retain DMA authority across restart (old
    VT-d window revoked, pages freed, grants cleared).
11. Boot data is validated before use (target; partially implemented).

## 8. Security work priorities

1. Finalize the native rights vocabulary/declarative per-object masks and
   preemptive/transitive revocation semantics with tests.
2. Unify the boot protocol and validate every boot-provided range.
3. Extend IOMMU/DMA isolation to arm64 SMMU and remaining kernel/pass-through
   devices.
4. Generalize device capabilities beyond allowlisted QEMU edu (bus matching,
   I/O-port grants, user-space IRQ delivery/queues).
5. Move more ordinary drivers and the shell out of the kernel incrementally;
   define preemptive device revocation and recovery policy.
6. Add an audit/telemetry surface for authority grants and denials.
7. Complete Secure Boot key management/measured boot and document any
   unsigned-boot deployment risk.

## 9. Out of scope for the current baseline

- Formal verification.
- A complete side-channel-resistant implementation.
- A certified secure boot chain.
- Multi-tenant isolation guarantees on physical hardware.
- Network-facing security (no network stack yet).
