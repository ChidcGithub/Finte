# Security model

> **Status:** Partial — capabilities, handle generations, ring-3 isolation and
> user-pointer validation exist. Revocation, DMA isolation, signed boot,
> user-space drivers and a stable audit model do not.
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
| Kernel → device | In-kernel drivers; x86 VT-d protects selected DMA devices, arm64 has no SMMU/IOMMU yet |
| Bootloader → kernel | Boot Protocol v1 validated by the kernel; Secure Boot signing/A-B update paths exist when keys are configured |
| Flow → Flow | Capability and page-table isolation |
| Service → service | Channels and explicit Arena caps |
| Kernel → userland | Native ABI not stable |

## 4. Principles

### Default deny

A new Flow has no capabilities. Access requires an explicit grant.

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
- **Namespace-bound path views.** Namespace capabilities own a root view;
  paths normalize below that root, reject `..`, and require read/write rights.
  Startup roles grant read-only namespace to ordinary native apps, write to the
  shell, and explicit control to admin/test launchers.
- **Resource-bound file operations.** Open file handles follow renames and are
  invalidated on unlink instead of retargeting a new pathname.
- **Watchdog.** Three abnormal events lead to panic and power-off.
- **No ambient path namespace in the core.** Paths are resolved by a helper
  layer through a resource-bound namespace capability, not by the core object
  table.

## 6. Current limitations

- No transitive capability revocation or revocation domains; `CAP_REVOKE` is
  node-wide.
- No capability move semantics; attachments/grant copy with `FINTE_R_GRANT`.
- Per-object masks are validated on install, but the capability ABI still
  uses the provisional v0.1 rights vocabulary.
- x86 VT-d protects selected DMA devices (PCnet/AHCI/NVMe/xHCI); other devices
  are pass-through and arm64 has no SMMU/IOMMU yet.
- No user-space drivers or IRQ/MMIO/DMA capability objects yet; all drivers
  remain kernel-resident.
- Secure Boot/signing and signed A/B update paths exist but depend on external
  production keys; local default builds are unsigned.
- Boot Protocol v1 is validated and PMM consumes the memory map; ACPI/DTB
  discovery is not yet parsed into a full platform/device model, and arm64
  lacks ACPI/DTB/GICv3/SMMU support for physical hardware.
- The kernel-resident Linux compatibility surfaces remain separate from the
  native Flow capability table in part; arm64 has no Linux `svc` personality.
- The global core lock serializes verbs; a blocking or long-running verb can
  affect other CPUs, and lock-order stress coverage is limited.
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
8. A device cannot access memory outside its granted DMA window (target; not
   yet enforced).
9. A user-space driver cannot access MMIO or IRQs without a capability
   (target).
10. Boot data is validated before use (target; partially implemented).

## 8. Security work priorities

1. Define the final rights vocabulary and per-object masks.
2. Define revocation semantics and tests.
3. Unify the boot protocol and validate every boot-provided range.
4. Add an IOMMU/DMA isolation plan before user-space drivers.
5. Define MMIO/IRQ/DMA capabilities.
6. Move ordinary drivers and the shell out of the kernel incrementally.
7. Add an audit/telemetry surface for authority grants and denials.
8. Add signed boot or document the unsigned-boot risk explicitly.

## 9. Out of scope for the current baseline

- Formal verification.
- A complete side-channel-resistant implementation.
- A certified secure boot chain.
- Multi-tenant isolation guarantees on physical hardware.
- Network-facing security (no network stack yet).
