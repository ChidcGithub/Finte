# Threat model

> **Status:** Proposed — an initial working model. It records plausible threats
> and current mitigations; it is not a formal risk assessment or a security
> proof.
>
> **Related:** [Security model](security-model.md), [Capability](../concepts/capability.md),
> [Kernel boundary](../kernel/kernel-boundary.md), [Boot protocol](../kernel/boot-protocol.md).

## 1. Adversaries

| Adversary | Capability |
| --- | --- |
| Malicious or buggy user Flow | Can issue syscalls, pass bad pointers, send messages, allocate Arenas, fault |
| Compromised user service | Same as a Flow, plus whatever capabilities it was granted |
| Buggy kernel-resident driver | Full kernel privilege; can corrupt memory or hang the CPU |
| Malicious device / firmware | Can DMA, raise interrupts, return malformed data |
| Malicious boot media | Can replace the kernel, ramdisk or loader |
| Physical attacker | Can read storage, tamper with the boot chain, probe hardware |
| Network attacker | Future: no network stack yet |
| Side-channel observer | Timing, cache, speculative execution |

## 2. Assets and threats

### Capability and object integrity

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| Forge a capability | Verbs take table indices; handles are not authority | None known for the current verb ABI |
| Reuse a stale handle | Generation checks | Handles are visible; table index reuse is local |
| Use another Thread's or Flow's cap index | Cap table is private per Thread (copied on Thread creation/fork) | Must audit every new verb |
| Leak a capability through IPC | Attachments are copied into the receiver's table only when sender holds `FINTE_R_GRANT`; sender index is not exposed; endpoint/Channel caps have explicit allowed rights | No revocation of delivered copies |
| Confused deputy | Explicit target Flow cap and `GRANT` right | `GRANT` semantics need review |
| Capability lifetime bug | Node refcounts; drop on Thread release and Flow exit; endpoint release marks peer dead and Channel destruction releases queued caps | No transitive revocation or revocation domain |
| Stale/dead service endpoint | Service lookup checks namespace scope and endpoint liveness (peer dead -> fail closed); owner exit unregisters/closes before reap; audit counters track denials | Supervisor in mode supervise can still race policy restart; no preemptive endpoint revoke while owner alive |

### Filesystem and namespace policy

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| Client escapes a namespace view | Ring-3 `fs_svc` rejects `..` while normalizing; `FS_RESOLVE`/`NS_COMPOSE` enforce canonical virtual prefix, per-mount rights and duplicate rejection; kernel `FS_OPEN`/`FS_OPEN_CRED`/`FS_STAT`/`FS_RENAME`/`FS_UNLINK` verify canonical backend containment (longest mount target) and READ/WRITE rights; host/init tests cover composite resolution, mount roots, read/write/rename/unlink escape denials and bound legacy bridge open/exec | User-created namespace exhaustion is bounded by the 16-object namespace pool and 12-mount table; kernel launch bootstrap still loads initial process/FS-service images from initrd directly |
| Compromised filesystem service writes outside its delegated view | Init policy composes bounded mount views (`/` from read-only cap 0; `/tmp` and arbitrary `/data` from writable cap 3) with per-mount READ/WRITE ceilings enforced by kernel mount containment; launcher FS services use role-specific read-only/read-write views with client endpoints at slots 30/31; mutations require matching cap+mount rights and refuse mount roots; root stays read-only for init/app views | Policy parser and init remain trusted supervisor code; composite tables are bounded (12 entries/namespace, 16 namespaces); a Flow's inherited bound service view is shared across forked children (masking a namespace cap does not narrow it) |
| Bound legacy caller bypasses service or drops endpoint | `FS_BIND` and launcher binding validate SEND/RECV endpoint caps; bound Flow path operations fail closed when bridge/caps/service die; each bridge request attaches a private reply endpoint cap (extended `IPC_RECV_CAP`) so concurrent clients have isolated replies; client credentials passed to `FS_OPEN_CRED`; unbound runtime calls fail closed | Abandoned cap-only bridge requests can occupy one of the service's 16 bounded pending-reply slots until service restart; not covered by a recovery test |
| Writable in-memory filesystem exhausts memory | Bounded `ramfs`: 24 nodes, 64 KiB per file, 192 KiB total; out-of-range writes/truncates fail closed; payload pages and per-mount context are freed on truncate/unlink/unmount | A client with valid write authority can still consume its bounded quota until cleaned up |

### Memory and isolation

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| User reads kernel memory | Low 4 GiB supervisor-only; user window above 4 GiB | No NX/read-only user mappings |
| User writes another Flow's memory | Private PML4 | Shared mappings must be explicit |
| Kernel dereferences a bad user pointer | User copy validation | Needs a complete audit of every copy path |
| Use-after-free of an Arena page | Node refs and scoped caps | Mapping teardown/revocation incomplete |
| Integer overflow in size/range checks | Range checks in Arena and user copy | Needs systematic review |
| Stack overflow into adjacent memory | Fixed stacks | Guard pages not implemented |

### IPC and shared memory

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| Message outlives sender | Channel owns queued message and cap refs | No move/transfer semantics |
| Receiver gets too many caps | Free-slot check before dequeue | Denial-of-service if receiver holds no slots |
| Sender closes while receiver waits | Close wakes waiters; receive drains then EOF | No half-close |
| Spoofed message tag | Tag is data; authority is the Channel cap | No message authentication |
| Starvation by a full queue | Fixed capacity; non-blocking `AGAIN` | No timeout/fairness policy |

### Scheduling and resource exhaustion

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| One Flow spins forever | Timer preemption; Fuel throttle | Band 0 can starve band 1 |
| Flow creates unbounded objects | Fixed pools, Flow Thread limit and per-Thread 32-slot cap tables | Pool exhaustion still affects the system |
| Blocked Flow deadlock | Watchdog strike and deadlock status | No recovery policy |
| Wake/switch race runs a context twice | `blocking` / `wake_pending` handshake | Deterministic 4-CPU stress stage exercises blocking channel wake/switch with lockdep; sustained stress needed before stealing is re-enabled |
| Throttle refill starvation | Refill when the scheduler is idle | Busy systems can delay refill |

### Drivers and DMA

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| Buggy driver corrupts kernel | Kernel-critical drivers are in-kernel; first non-critical driver runs ring 3 with narrowed caps | Move more ordinary drivers to user space |
| Device DMA reads/writes arbitrary memory | x86 VT-d confines claimed driver windows (QEMU edu) and selected kernel devices; arm64 SMMUv3 confines claimed DTB/ACPI PCIe edu windows with fault/restart tests (multi-SMMU/wider-SID geometry, 39-bit IPA dynamic tables, four-line wired interrupt discovery, shared-line/GERROR handling and polling fallback); other devices pass-through | Live arm64 SMMU cover is one mapped 16-bit SMMU below 4 GiB plus two probed dynamic SMMUv3 instances; live >4 GiB DMA, concurrent multi-SMMU translation, wider-SID hardware, MSI/ITS and complete DMA policy remain open |
| Malicious device raises interrupts forever | Bound IRQ line must be held by an owning device cap; ring-3 test driver polls completion; kernel SMMU event/GERROR IRQ handlers drain bounded queues and acknowledge GERROR with polling fallback | No IRQ storm policy, hardware user-space IRQ delivery or user IRQ event caps |
| Driver binds to an unauthorized device | Kernel device manager + `FINTE_NODE_DEVMGR` CONTROL; claim requires explicit resource-rights subset; exclusive ownership; arm64 resolves DTB/ACPI PCIe ID maps to SMMU index/StreamID and fails closed on probe/mapping errors | Arbitrary bus matching/hotplug, full DSDT/AML binding and user-space devmgr service missing; only allowlisted QEMU edu is bound |
| Driver crash takes down the kernel | Ring-3 driver host is killed/restarted by init; owner exit revokes VT-d window, clears bus-master, frees DMA/queue pages; kernel-critical drivers still unisolated | No full kernel-driver isolation or recovery framework |

### Boot and firmware

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| Tampered kernel or ramdisk | Boot image is self-contained | No signature verification |
| Malicious boot info | Magic/version check; some range checks | No memory-map/pointer ownership validation |
| Firmware services compromised | Loaders exit Boot Services; no runtime firmware calls | Boot-time firmware remains in the TCB; unsigned loaders |
| Unsigned UEFI loader | Documented Secure Boot limitation | No signing path |
| Physical boot tampering | None | No measured boot or TPM integration |

### Side channels and physical access

| Threat | Current mitigation | Gap |
| --- | --- | --- |
| Timing/cache side channels | None | No mitigation |
| Speculative execution | Not addressed | Needs a documented policy |
| Cold-boot or memory extraction | None | Out of scope for now |
| Storage tampering | No encryption | No verified boot or disk encryption |

## 3. Threat priorities

1. **Capability revocation and lifetime.** Needed before user-space drivers and
   broader userland.
2. **DMA isolation.** x86 VT-d enforces claimed user-space windows and selected
   kernel devices; arm64 SMMUv3 enforces claimed DTB/ACPI PCIe edu windows;
   live concurrent multi-SMMU translation/>4 GiB/wider-SID hardware validation,
   MSI/ITS and remaining pass-through devices still lack confinement.
3. **Boot protocol validation.** A unified handoff must validate every pointer
   and range.
4. **User-pointer audit.** Every copy path must be reviewed.
5. **Scheduler starvation.** Band 0 priority and throttle refill need a policy.
6. **Driver isolation.** First isolated driver host (QEMU edu) establishes
   explicit MMIO/IRQ/DMA/queue grants, VT-d fault and restart containment;
   broaden coverage and move more ordinary drivers out of the kernel.
7. **Audit surface.** Authority grants and denials need traceability.

## 4. Explicit non-goals

- Protecting against a compromised kernel.
- Protecting against a malicious hypervisor or physical attacker with full
  memory access.
- Formal side-channel resistance.
- Certified Secure Boot.
- Network-facing hardening before a network stack exists.

## 5. Open questions

- Which threats are in scope for the first native userland?
- Is signed boot required before any physical-hardware release?
- How should arm64 SMMU isolation and preemptive device revocation work?
- How are kernel audit records exposed without creating an information leak?
- What is the policy for capability revocation while a Flow is blocked?
- How are device resets and surprise removal handled securely?
