# Finte — Comprehensive Architecture Review and Development Strategy

**Document status:** Assessment and actionable plan (no source changes made during this audit)  
**Audit date:** 2026-12-15  
**Baseline:** `e3bb19b` (`user: harden native runtime, capabilities and compatibility`)  
**Scope:** Entire repository under `src/`, `tools/`, `docs/`, build/CI configuration, and the runtime/test contracts.  
**Method:** Static source audit against the principles and roadmap in `private-docs/tmpmd.md`, plus execution of the host unit suite and the shared core self-check. No feature claim in this document is treated as implemented unless supported by code and/or an executed test.

**Status labels used throughout:**

- **Implemented** — present in code and covered by a repeatable test observed in this audit or in the repository's existing test harness.
- **Partial** — present, but has confirmed gaps, incomplete invariants, or limited coverage.
- **Not implemented** — no implementation exists; only a direction or placeholder is present.
- **Architecturally recommended** — direction is sound and should be designed/implemented, but is not present today.
- **Requires further investigation** — suspicious or unverified behavior; must be confirmed with focused tests or runtime instrumentation.

**Finding classification:**

- **Confirmed defect** — source behavior directly violates a stated invariant or creates a concrete lifecycle/security bug.
- **Potential risk** — code is missing a protection or has a plausible race/unsafe assumption that must be stress-tested or proven.
- **Architectural recommendation** — no immediate bug is claimed, but the structure conflicts with the target architecture.

---

## 1. Executive Summary

Finte has a strong and recognizable architectural core: a generation-checked node table, per-Flow capability tables with rights checks, explicit channels and arenas, a two-band fuel-aware scheduler, a shared user-process core for x86_64 and AArch64, user-space ELF loading with W^X enforcement, a native user library and shell, and a substantial automated test surface. The existing `docs/fnka/` contract set is unusually thorough for a project at this stage.

The main risk is not missing feature count; it is **semantic drift between the stated capability-first architecture and several implementations that still behave like authorization markers or conventional POSIX code**. The highest-priority issues are:

1. **Namespaces are not resource-bound objects.** `finte_namespace_create()` ignores its name and allocates an opaque node with no view, root, mount table, or ownership state. `proc_namespace_allowed()` only scans for any capability whose node type is `FINTE_NODE_NAMESPACE`. Every process with such a capability resolves paths against the same global initrd and mounted disk namespace (`src/core/object.c:297-301`, `src/core/process.c:2076-2091`, `src/core/disk.c:654-860`). This directly contradicts the Priority One requirement that a Namespace define a specific resource view rather than act as a permission marker.
2. **Least-privilege startup is not enforced.** `usermode_run_common()` grants every native and Linux process a root namespace capability with both `READ` and `WRITE`, and fork/exec preserve it (`src/core/process.c:332-351`, `6100-6103`, `314-329`, `5429-5526`). A native shell child inherits its parent's full Flow capability table, including the root namespace. Ordinary applications therefore receive broad filesystem authority automatically.
3. **Several authority paths bypass or weaken capability consistency.**
   - Every process gets auto-created console descriptors (`proc_fds_init`, `src/core/process.c:1935-1951`), and `write`/console `read` call `hal_console_write`/`console_read` without a console capability (`src/core/process.c:2655-2664`, `5112-5128`).
   - `kill` has no capability or parent/relationship check; any process can signal any PID (`src/core/process.c:4700-4731`), including via the Linux persona (`src/core/linux_user.c:1185-1204`, `2023-2028`).
   - `swapon` accepts an arbitrary path without namespace capability or privilege (`src/core/process.c:4624-4651`).
   - `dynsvc` loads an initrd shared object by global name without namespace/read capability (`src/core/process.c:5078-5091`).
   - File capabilities in `ffile_t` retain only a path and re-resolve it through `finte_disk_read/write/stat` on every operation (`src/core/file.c:15-76`, `88-161`), so a renamed/replaced path changes the target of an existing file capability.
   - Channel cap attachment checks only that the sender holds the cap and has `SEND` on the channel, not a separate transfer/grant right (`src/core/channel.c:52-60`, `78-84`).
4. **Resource lifecycle is distributed across several ad-hoc domains** (`fproc_t`, global `g_ofds`, global `g_pipes`, service registry, node table) with confirmed teardown defects:
   - `finte_flow_wait_for()` leaves a Thread linked in `target->waiters` if it is woken by abort/kill/signal rather than target exit; later target exit walks a possibly stale waiter list (`src/core/flow.c:271-298`, `388-398`; `src/core/sched.c:288-320`).
   - `finte_proc_destroy()` detaches live children from the parent list and aborts them, but leaves them without an owner to reap or destroy them (`src/core/process.c:3876-3900`).
   - Service registry entries are removed only in `finte_proc_destroy()`, not when the provider's Flow exits; an unreaped provider's service names remain globally discoverable (`src/core/process.c:3904`, `src/core/service.c:132-147`).
   - Process exit does not release descriptors/open-file descriptions/maps until the parent reaps the zombie, so an unreaped child continues to pin pipes, files, and mappings (`src/core/flow.c:355-406`, `src/core/process.c:3876-3981`).
   - Channel release clears queued messages but does not clear/wake wait queues (`src/core/channel.c:13-31`, `src/core/object.c:106-111`).
   - Pipes are fixed global slots (`g_pipes[16]`), not capability objects or generation-checked nodes, and their waiter/OFD lifetime lacks a generation/reference guard (`src/core/process.c:1558-1580`, `1668-1713`, `2584-2634`).
5. **Flow is still effectively a single-Thread wrapper.** `fflow_t` has one `fthread_t *thread`, state mirrors the Thread, and Linux threads are separate Flows sharing one `fproc_t` rather than multiple Threads in one Flow (`src/include/finte/object.h:85-136`, `src/core/flow.c`, `src/core/process.c:3773-3853`). Parallel Flow mode, suspend/resume, Flow Groups, and shared Fuel across multiple Threads are not implemented.
6. **SMP and reliability remain coarse-grained and under-tested.** A global core lock serializes verbs/disk/console; work stealing is compiled but disabled (`if (!t && 0)`, `src/core/sched.c:678-684`); lock ordering across `g_core_lock`, `g_state_lock`, `g_proc_lock`, `g_service_lock`, `g_pmm`, `g_cow_lock`, and per-CPU run-queue locks is implicit. The x86 ABI suite is pinned to one CPU (`tools/qemu_abi_test.sh`), while the arm64 suite runs four CPUs.
7. **Testing is broad on happy paths but weak on negative and stress paths required by the roadmap.** The suite does not currently cover fork-failure injection in the shell pipeline, malformed native ELF headers, invalid native ELF entry points, concurrent readers/writers on pipes, concurrent resource destruction, resource exhaustion for caps/channels/pipes/processes, or concurrent capability operations. The existing negative tests cover rights denial, bad syscalls, an out-of-text a.out entry, namespace absence for `open`, and one pipe closure case.
8. **Portability boundaries leak.** The shared `process.c` contains x86-only layout constants, a.out/32-bit compatibility loaders, and a hardcoded `"x86_64"` Linux platform string (`src/core/process.c:1004-1240`, `3324-3370`). `src/core/linux_user.c` implements the Linux x86_64 syscall surface; arm64 has no Linux `svc` dispatch or 32-bit compatibility entry. Platform drivers live under `src/arch/x86_64/` and `src/arch/arm64/` rather than a separate platform layer, arm64 hardcodes QEMU `virt` assumptions (`src/arch/arm64/mmu.c:10-14`, `src/arch/arm64/kmain_arm64.c`), and Raspberry Pi 5 validation is absent.
9. **Userland and hybrid driver architecture are at an early stage.** A native shell, libc, utilities, and IPC service examples exist, but filesystem, network, disk, input, and console drivers/services remain largely kernel-resident; there is no service manager, user-space filesystem service, device manager, user-space driver framework, or MMIO/IRQ/DMA capability model. `docs/fnka/security/security-model.md` and `docs/fnka/drivers/driver-model.md` also contain stale claims (e.g., x86-only ring 3, no IOMMU, no signed boot) that no longer match the tree.
10. **Documentation governance is good in volume but inconsistent in truth.** `docs/fnka/` explicitly acknowledges many gaps, yet README and older architecture/security documents disagree on arm64 user support, IOMMU, signed updates, native user syscalls, and feature status. ADRs, coding standards, and a formal release-engineering document are not present in the recommended structure.

**Overall assessment:** Finte is a credible capability-first kernel foundation with a valuable test harness, but it is **not yet architecturally coherent** at the security and lifecycle boundaries. The next development cycle should prioritize making namespaces real, enforcing least-privilege startup and capability consistency, fixing wait/process/service/pipe lifecycle bugs, and adding the missing negative and stress tests before expanding userland or driver features.

**Verified baseline executed during this review:** `make test` → `25 passed, 0 failed`; `./build/finte selfcheck` → `result OK (6 sections, 147 checks, 0 failures)`. These verify the host unit suite and shared core self-check only; the full QEMU/POSIX compatibility suite was not re-executed in this read-only audit.

---

## 2. Current Architecture Assessment

### 2.1 Repository and subsystem map

| Layer | Locations | Current responsibility |
| --- | --- | --- |
| Public kernel headers | `src/include/finte/` | `base.h` (handles, rights, status, pools, fmsg), `object.h` (node, cap, thread, flow, channel, arena, core), `process.h` (user address space, fd/OFD/map, signals, syscall numbers), `verb.h` (23-verb ABI), `hal.h` (platform boundary), `service.h`, `disk.h`, `boot.h`, `arch.h`. |
| Core objects and authority | `src/core/object.c`, `cap.c`, `channel.c`, `arena.c`, `service.c` | Fixed pools, generation node table, per-Flow cap table, channels, arenas, service registry. |
| Execution and scheduling | `src/core/flow.c`, `sched.c`, `lock.c` | Flow/Thread objects, blocking primitives, per-CPU run queues, sleep/throttle lists, timer tick, global core lock. |
| Verbs | `src/core/verb.c` | Direct-indexed verb table and blocking wrappers (`fx_*`). |
| Process and user ABI | `src/core/process.c`, `linux_user.c`, `compat_linux.c` | Shared user-process core, ELF/COW/fd/mmap/signals/pipes/exec/fork, x86 Linux ELF syscall surface, older capability persona. |
| Memory | `src/core/pmm.c`, `src/core/process.c` (COW/AS), `src/arch/*/process.c`, `src/arch/*/mmu.c`, `src/host/hal_host.c` | PMM bitmap allocator, per-process page tables, W^X mapping, COW page registry. |
| Storage/filesystems | `src/core/disk.c`, `file.c`, `lfc1.c`, `ext4.c`, `ntfs.c`, `fat.c`, `initrd.c` | MBR/GPT, mounts, four filesystem backends, capability-backed file handles (path-backed), initrd archive. |
| Networking and drivers | `src/core/net.c`, `src/arch/x86_64/pcnet.c`, `blk.c`, `xhci.c`, `iommu.c`, `src/arch/arm64/virtio_blk.c`, `src/host/blk_host.c` | Kernel-resident protocol stack and device drivers; x86 VT-d DMA windows for selected drivers. |
| Boot/firmware | `src/boot/`, `src/uefi/`, `src/core/bootinfo.c`, `src/arch/*/kmain*.c` | BIOS boot sector/stage2, x86_64/arm64 UEFI loaders, boot protocol v1 validation, PMM reserve setup. |
| Console/shell/demos | `src/arch/x86_64/shell.c`, `input.c`, `vga.c`, `fb.c`, `src/core/demo.c`, `selftest.c`, `cas.c` | Kernel CLI shell, VGA/GOP/serial consoles, hardware POST, demos, self-check. |
| Native userland | `src/user/`, `src/user/lib/` | Ring-3 ELF apps, `sh.elf`, `wc`, `ucat`, `libfinte.a`, `crt0`, service/cap tests, ABI programs. |
| Tests and tooling | `src/tests/test_main.c`, `src/core/selftest.c`, `src/user/*.c`, `tools/qemu_*`, `tools/mk*`, `tools/musl_*`, `tools/aout_*` | Host tests, kernel self-check, QEMU harnesses, disk/boot image builders, Linux/a.out fixtures. |
| Documentation | `README.md`, `docs/`, `docs/fnka/` | Architecture narrative, ABI, compatibility, userlib, services, boot/disk/performance, normative FNKA contracts. |

### 2.2 Implemented / partial / missing status

| Area | Status | Evidence and assessment |
| --- | --- | --- |
| Generation-checked node handles | **Implemented** | `finte_node_alloc/get/unref/release` (`src/core/object.c:58-191`), handle generation in `base.h:74-93`; tested in `test_handles` (`src/tests/test_main.c:40-59`). Note: factories return refs=0 until installed/ref'd; ownership is implicit. |
| Capability table, rights check, dup/drop/grant | **Partial** | `src/core/cap.c:18-147`, `verb.c:66-115`; rights subset enforced for dup/grant. Missing revocation/domains/move, per-object masks, transfer right on channel attachment, and complete authorize-every-action coverage (see §3). |
| Namespace objects | **Not implemented as resource views** | `finte_namespace_create` (`object.c:297-301`) allocates only a node; `proc_namespace_allowed` (`process.c:2076-2091`) only checks node type/rights; global initrd/disk resolution (`process.c:2094-2188`, `disk.c:654-860`). |
| Flow / Thread model | **Partial** | One primary Thread per Flow (`object.h:85-136`), start/exit/block/wait/grant; state mirroring, no parallel mode/suspend/resume, Linux threads are separate Flows (`process.c:3773-3853`). |
| Fuel scheduling | **Partial** | Two-band per-CPU FIFO, quantum charge, throttle/epoch refill, preemption, sleepers (`sched.c`); no multi-Thread shared budget, no deadline/priority classes, work stealing disabled (`sched.c:678-684`). |
| Channels | **Partial** | Bounded fixed ring, cap attachments, blocking send/recv, close/EOF, wait lists (`channel.c`); single object with directional rights, no endpoint object, no transfer authorization, no wait cleanup on release, global name/service issues. |
| Arenas | **Partial** | First-fit split/coalesce, scoped page caps, user mapping on x86/arm64 process backends; scoped reservations persist until arena destroy and have no revocation/unmap lifecycle (`arena.c:78-147`, `docs/fnka/concepts/arena.md`). |
| Process/address spaces | **Partial** | Shared process core, private page tables, COW fork, dynamic fd tables, mmap/mincore/swap, signals, exec, W^X; fixed pools, COW table and page budgets, lifecycle defects in §5. |
| Native ABI and libc | **Partial** | Ring-3 native syscalls and `build/libfinte.a` (strings/stdio/malloc/unistd/service/crt0); documented limitations in `docs/userlib.md`; no capability drop/inheritance API, path ops depend on placeholder namespace. |
| Services | **Partial** | Kernel service registry (`service.c`), user-space `svc`/`svc_client` example, `service.h` wrappers; global unscoped names, exit cleanup tied to reap, no supervision/restart/correlation. |
| Linux compatibility | **Partial / x86_64-specific** | `compat_linux.c` capability persona; `linux_user.c` ring-3 x86_64 static/dynamic ELF and a.out paths; arm64 lacks `svc` personality/32-bit compat; separate fd/uid path in process layer. |
| Hybrid drivers / user-space drivers | **Not implemented** | All drivers kernel-resident; no device node type in `base.h:156-165`, no MMIO/IRQ/DMA capabilities, no driver registry/manager; x86 VT-d protects only specific devices; arm64 virtio has no IOMMU/SMMU. |
| Userland service architecture | **Partial** | Native shell/libc/utilities and sample IPC apps; no init/service manager, user-space filesystem, device manager, network service, driver host; path resolution still in `process.c`. |
| Documentation / governance | **Partial** | Extensive `docs/fnka` contracts and design docs. Initial governance artifacts were added during this assessment: ADR-001/002/003, coding standards, and release-engineering baseline. Stale/duplicate statements remain in older docs and need the T0.1 reconciliation pass. |

### 2.3 Boundary and ownership observations

- **Core vs architecture vs platform:** `fproc_arch_ops_t` (`process.h:264-293`) cleanly abstracts page tables, roots, trap frames, and user entry across x86_64/arm64. However, architecture-specific platform devices and boot policy live beside CPU backends (`src/arch/x86_64/shell.c`, `blk.c`, `xhci.c`, `pcnet.c`, `iommu.c`, `fb.c`, `input.c`, `vga.c`; `src/arch/arm64/virtio_blk.c`, `kmain_arm64.c`). The conceptual architecture in the roadmap separates kernel core, architecture HAL, platform layer, drivers, and userland services; Finte currently conflates several of these.
- **Core has too much policy:** `process.c` (6,533 lines) contains address spaces, ELF/a.out/Linux loading, path resolution, file descriptors, sockets, pipes, signals, swap, process lifecycle, shell launch policy, and a service-call path. `linux_user.c` (2,059 lines) contains a second Linux syscall surface and permission model. This makes capability consistency and lifecycle auditing difficult.
- **User land is exposed directly to global kernel state:** disk mounts are global (`disk.c:12-19,654-860`), service names are global (`service.c:15-40`), console input is a single global line buffer (`process.c:1574-1576,2503-2567`), and the initrd lookup is global (`proc_read_elf_image`, `process.c:950-998`). These are all candidates for namespace/service boundaries.

---

## 3. Security Architecture Assessment

### 3.1 What works

- **Capabilities are table indices, not raw handles.** Verbs take a Flow-local cap index (`finte_cap_check`, `cap.c:88-114`); raw `fhandle_t` values are identifiers with generation checks (`object.c:58-72`, `base.h:74-93`). This is the right foundation.
- **Default deny at the basic verb boundary.** Missing cap, wrong rights, wrong node type, and stale handles return explicit errors (`cap.c`, `verb.c`); capability grant/dup enforce rights subset (`verb.c:73-79`, `108-114`); denial counters exist.
- **Broad user-pointer/hardware isolation exists.** Private page tables, supervisor-only low identity map on x86/EL0 separation on arm64, W^X (`process.c:497-509`, `x86`/`arm64` backends), user copy validation (`process.c:2780-2852`), fault kill only for user processes (`process.c:4057-4083`), and x86 VT-d DMA windows for selected drivers (`src/arch/x86_64/iommu.c:415+`).
- **Channel and service transfer use references.** Attached caps hold node refs and install local copies on receive (`channel.c:132-152`); dropped flow caps release node refs (`cap.c:136-147`); stale handles fail generation checks.
- **Native and Linux userland have explicit limits and negative checks in places:** `cap.elf` checks that a process without a namespace cap cannot open `hello.txt`; `fdtab` tests pipe wake/EOF/broken pipe; account tests check cross-user file isolation; a.out checks reject an out-of-text entry.

### 3.2 Confirmed security weaknesses and violations

| ID | Severity | Classification | Summary |
| --- | --- | --- | --- |
| S-01 | Critical | Confirmed defect | Namespace capability is an authorization marker, not a resource-bound view. |
| S-02 | High | Confirmed defect | Every user-mode process receives a root namespace cap with `READ|WRITE`; ordinary apps and shell children inherit broad FS authority. |
| S-03 | High | Confirmed defect | File capabilities are path-tracked, not resource-bound; rename/replace changes what a cap accesses. |
| S-04 | High | Confirmed defect | Console, signal/kill, swap, dynsvc, and service operations bypass capability authorization or use ambient defaults. |
| S-05 | High | Confirmed defect | IPC cap attachment does not require a transfer/derivation right and there is no meaningful revocation. |
| S-06 | High | Confirmed defect | Linux compatibility uses a separate UID/GID + fd path in the process layer, not the Flow capability table, and is granted the same root namespace. |
| S-07 | Medium | Confirmed defect | Service registry is global by name and not namespace/authority-scoped; cleanup occurs only at reap, not provider exit. |
| S-08 | Medium | Confirmed defect | Process lifecycle/authority boundaries leak: unreaped zombies retain descriptors/maps/services; parent destruction orphans live children. |
| S-09 | Medium | Potential risk | Global core lock + implicit lock ordering across proc/state/service/net/cow locks; no stress validation on SMP. |

**S-01 — Namespace capability is only a type marker.**  
`finte_namespace_create()` returns `finte_node_alloc(FINTE_NODE_NAMESPACE, 0, 0)` and ignores `name` (`src/core/object.c:297-301`). `finte_namespace_allowed()` scans every Flow cap and returns true if any valid node has type `FINTE_NODE_NAMESPACE` and rights contain the request (`src/core/process.c:2076-2091`). Path resolution then uses the global initrd followed by the global mounted root (`process.c:2094-2188`, `2390-2414`, `950-998`, `disk.c:654-860`). Consequently two processes with different namespace nodes still see the exact same filesystem view; a namespace cap cannot restrict a service to a subtree, mount set, or file group. This is the single most important architectural mismatch with Priority One.

**S-02 — Least-privilege startup is not implemented.**  
`proc_grant_namespace()` creates a fresh namespace node and installs `FINTE_R_READ | FINTE_R_WRITE` (`src/core/process.c:332-351`); `usermode_run_common()` unconditionally calls it for every native and Linux process (`process.c:6086-6103`). `proc_clone_flow_caps()` copies every Flow cap on fork/clone (`process.c:314-329`), and exec keeps the Flow (`process.c:5680-5920`); the native shell forks children leading to `ucat`/`wc` without dropping or narrowing caps (`src/user/sh.c:159-236`). There is no startup policy object, no distinction between system service, shell, ordinary application, administrative process, and user-space driver, and no native capability-drop syscall in `libfinte.a`. An ordinary app can therefore open/write any path visible to the global mounted root.

**S-03 — File capabilities are not resource-bound.**  
`finte_disk_file_open()` creates a `ffile_t` containing `path` (`src/core/file.c:48-74`). `finte_file_handle_read`, `_write`, `_read_at`, `_write_at`, and `_size` all call `finte_disk_read/write/stat(f->path, ...)` (`file.c:88-191`). The capability node is a handle to a *name*, not an open file object. If another process renames, unlinks, or replaces the path (where filesystems support it), the existing capability silently retargets. This violates the requirement that capabilities represent actual authority over resources and creates TOCTOU/path-confusion hazards. It also conflicts with the goal of moving name resolution out of the core: the core currently re-resolves paths on every file operation.

**S-04 — Ambient authority paths.**  
- **Console:** Every process gets fds 0/1/2 bound to a shared global console OFD with no Flow console capability (`proc_fds_init`, `process.c:1935-1951`). `fd_write` writes directly to `hal_console_write` (`process.c:2655-2664`), `FPROC_SYS_WRITE` likewise bypasses the `FINTE_VERB_CONSOLE_WRITE` capability check (`process.c:5112-5128`), and `console_read` uses a single global input buffer for all processes (`process.c:1574-1576`, `2503-2567`). Any process can write to or steal input from the console.
- **Signals/process control:** `sys_kill()` finds any PID and calls `proc_deliver_signal` with no permission check, parent check, uid check, or `FINTE_R_SIGNAL`/capability check (`process.c:4700-4731`); `finte_proc_kill` and Linux `kill`/`tkill`/`tgkill` reach the same path (`process.c:4733-4753`, `linux_user.c:1185-1204`, `2023-2028`). `FINTE_R_SIGNAL` is declared but unused (`base.h:150`).
- **Swap:** `FPROC_SYS_SWAPON` copies an arbitrary path and calls `finte_disk_block_info` directly, with no namespace gate, capability, or role check (`process.c:4624-4651`); `SWAPOFF` is global (`4633-4667`).
- **Dynamic service loading:** `FPROC_SYS_DYNSVC` loads an initrd shared object by name via `proc_load_shared()` without namespace/read capability or object capability (`process.c:5078-5091`, `1412-1484`).
- **Service calls:** `service_register/lookup/unregister` are available to any process with a Flow and validate only that an arbitrary cap exists on register; names are global and unscoped (`service.c:55-147`, `process.c:5093-5110`).
- **Other native syscalls** (`SYNC`, `MMAP` metadata, etc.) are broadly available; some are acceptable for the bootstrap stage, but the capability contract should explicitly classify each as unprivileged or capability-gated.

**S-05 — Transfer/derivation/revocation gaps.**  
Channel send validates attached caps with `need = 0`, i.e., only that the sender holds *some* valid cap; it does not require `GRANT`, `TRANSFER`, or a per-object transfer mask (`channel.c:52-60`, `78-84`). Any sender with `SEND` on a channel can delegate its namespace, file, console, or Flow caps. `CAP_GRANT` checks `GRANT` on the target Flow cap, not on the source object (`verb.c:88-115`); `CAP_DUP` has no duplicate right (`verb.c:66-80`). There is no individual/transitive revocation, no revocation epoch/domain, and dropping a cap only clears one table entry (`cap.c:116-147`; acknowledged in `docs/fnka/concepts/capability.md:249-295`). Node destruction relies on lazy generation checks (`cap.c:99-104`), while in-flight blocking operations continue after a cap is dropped. This is insufficient for a default-deny authority model.

**S-06 — Compatibility layer diverges from capability model.**  
`linux_user.c` is a second syscall surface operating on `fproc_t` fd tables and calling process/disk helpers directly; path permissions are UID/GID checks in `finte_proc_fd_open`/`fd_open` (`process.c:2146-2157`), not Flow capabilities. It is acceptable as a compatibility translation layer, but it currently shares the same `usermode_run_common` root namespace grant and kernel core path helpers, and it does not route ordinary file operations through per-process capability entries. The native/Unix mode model and capability model coexist without an explicit boundary contract or enforcement test. The older `compat_linux.c` capability persona also uses `finte_dir`/file caps, showing two incompatible compatibility designs in the same tree.

**S-07 — Service discovery and lifecycle.**  
The registry is a fixed 32-entry global array keyed only by string (`service.c:7-40`); there is no per-namespace service view, no endpoint ownership type, no authorization policy beyond registration, no lookup audit, and no health/restart. `finte_service_lookup()` installs a cap with the registered rights (`service.c:97-112`). `finte_service_owner_exit()` is called only from `finte_proc_destroy()` (`process.c:3904`), not when the provider Flow exits or when an unreaped process dies (`flow.c:355-406`); an unreaped provider's names remain discoverable and clients can receive stale channel capabilities. Channel close is global on the channel object, so one holder can close all endpoints (`channel.c:168-198`), and owner/peer death is not propagated to a service-specific lifecycle.

**S-08 — Process exit/orphan lifecycle leaks.**  
`finte_flow_exit()` marks the Flow dead, drops Flow caps, releases the address space via the scheduler, and wakes the parent (`flow.c:355-406`), but it does not release the process's fd table/open-file descriptions, maps, service entries, or other process-owned resources. Those are released only by `finte_proc_destroy()` during `waitpid` reaping (`process.c:3876-3981`). A child that has exited but not been reaped remains a zombie that pins pipes/files/maps and keeps service names alive. Worse, destroying a parent with live children detaches each child (`p->children` removal, `child->parent = NULL`), calls `finte_proc_abort(child)`, and `continue`s without any future owner (`process.c:3889-3900`); there is no init/reaper service in the kernel, so the child remains in `g_procs` after it dies. This is both a resource leak and an availability/security concern.

**S-09 — Locking and isolation risks.**  
`finte_syscall()` serializes all verbs with the global core lock (`verb.c:420-428`, `lock.c:10-51`). `finte_core_lock_suspend()` releases it around context switches, so any shared state used after resume must be revalidated. Separate locks exist for scheduler state, per-CPU run queues, process/OFD/pipe state (`g_proc_lock`), COW registry (`g_cow_lock`), PMM, service registry, and various filesystem/network globals. For example `ofd_unref()` calls network close functions while holding `g_proc_lock` (`process.c:1845-1873`), and `finte_proc_pipe_remove_thread()` uses `g_proc_lock` from `finte_flow_exit()` (`flow.c:361`). No explicit lock hierarchy or lockdep assertion exists. This is a potential deadlock/race risk requiring investigation and stress testing rather than a proven defect in every path.

### 3.3 Security architecture direction

1. **Make Namespace a real kernel object** with an owned resource view (root node/namespace reference, mount entries, cwd/root handles, policy metadata), a pool/index or `finte_core` table, release/refcount rules, and creation APIs that derive a restricted child view from a parent rather than fabricating a generic marker.
2. **Define a startup authorization policy** (`proc_start_policy_t` / capability bundle) for system services, shell, ordinary applications, administrative processes, and user-space drivers. The launcher grants only the bundle; no implicit root namespace, no implicit console, no implicit signals/swap. Add a user-space capability drop operation and test it.
3. **Bind file capabilities to actual filesystem objects** (open-file/file-handle object with inode/identity/fs service handle); require namespace resolution only at open/exec time; ensure rename/replace cannot retarget a live capability. Move path resolution out of `process.c` into a user-space filesystem service with a capability-holding contract.
4. **Unify authority checks:** per-object rights masks; require transfer/derivation rights for cap attachment/grant; consolidate service/signal/console/swap/dynsvc behind caps or explicit privileged policy; audit every native and Linux syscall for ambient authority; define revocation semantics and in-flight behavior.
5. **Scope services by namespace and tie ownership to process death**, not reap; add peer-death/endpoint-close semantics and restart/recovery policy.

---

## 4. Flow Model Assessment

### 4.1 Current implementation

`fflow_t` (`src/include/finte/object.h:114-136`) owns:
- `state`, `persona`, `started`, `abort`, `exit_code`;
- `caps[]`/`cap_count`, `fuel`/`fuel_max`, `stats`, `linux` state, `user` binding, `space`;
- one `fthread_t *thread`, one `waiters` list.

`fthread_t` (`object.h:85-112`) owns:
- `state`, `queued`, `blocking`, `wake_pending`, `wait_send`;
- `cpu`, `priority`, `quantum`, `cycles`, `ctx`, `flow`;
- wait/sleep/throttle/run/pipe links;
- Linux thread fields (`linux_tid`, `clear_child_tid`, `initial_fs_base`, `linux_frame`).

Implemented behavior:
- `finte_flow_create` allocates a Flow + one primary Thread with default quantum and round-robin CPU affinity; fuel defaults to 1024 if zero (`flow.c:65-104`).
- `finte_flow_start` allocates the 32 KiB context, binds address space, takes scheduler node ref, marks READY and enqueues (`flow.c:106-148`).
- Flow state and Thread state are explicitly mirrored in serial mode (`object.h:46-57` comments; `flow.c`, `sched.c`, `test_main.c:308-328`).
- `finte_flow_exit` marks DEAD, queues address-space release, wakes waiters, drops Flow caps, and switches permanently (`flow.c:355-406`; scheduler `finish_dead` drops scheduler ref in `sched.c:610-626`).
- Scheduler charges Fuel per dispatch, throttles at zero, refills epochs, supports sleepers, preemption, and migration (`sched.c:180-383`, `459-536`, `634-750`).
- Flow-level wait/join is provided via `FINTE_R_CONTROL` on a Flow cap and `finte_flow_wait_for` (`flow.c:271-298`, `verb.c:356-376`).

### 4.2 Gaps and defects

**F-01 — Flow is still one primary Thread; separation is only structural.**  
There is no Thread set, no multiple Threads per Flow, no `concurrency_mode` field, and no way to create or join a Thread inside a Flow. `fflow_t.state` is set from Thread state in `run_thread`, `flow_block`, `flow_yield`, etc. The state names include `FINTE_THREAD_CREATED = 7` while Flow has no `CREATED` state; a newly created Flow has `f->state == FINTE_FLOW_FREE` and `t->state == FINTE_THREAD_CREATED` (`flow.c:65-104`; `test_thread_model`, `test_main.c:308-328`), and `finte_flow_alive()` treats `FREE` as not alive (`flow.c:165-169`). This is an internally consistent v0.1 adapter but not the target "Flow may be implemented by one or multiple Threads" model. Parallel Flow, suspend/resume, and Flow Group are absent; `docs/fnka/concepts/flow.md` marks them Proposed.

**F-02 — Linux `clone` does not use a multi-Thread Flow.**  
`finte_proc_linux_clone()` creates a new `fflow_t` (`linux-thread`) with its own caps copied from the parent Flow and shares `fproc_t`/address space (`process.c:3773-3853`). This gives Linux `pthread` behavior, but from Finte's architecture perspective the OS task identity is fragmented: one `fproc` owns multiple independent Flows, each with duplicate capability tables and separate Fuel budgets, while `fproc.flow` points only to the main Flow. Thread accounting, cancellation, and capability consistency across Threads are not expressed in the Flow model.

**F-03 — `finte_flow_wait_for` waiter cleanup defect (confirmed).**  
`finte_flow_wait_for()` adds `t` to `target->waiters` and sets `t->blocking = 1`, `t->wait_chan = NULL`, `t->state` remains RUNNING until the scheduler handles the switch (`flow.c:271-298`). If the waiting Flow is woken by another event (kill/abort/signal `finte_sched_wake_thread`, `sched.c:288-320`), the wake path sees `blocking && wait_chan == NULL` and `state != SLEEPING`; it only sets `wake_pending = 1` and returns, leaving `t` linked in `target->waiters`. On resume, `finte_flow_wait_for` clears its blocking flag but never removes it from the target list. When the target later exits, `finte_flow_exit` walks `f->waiters` and calls `finte_sched_wake_thread(w)` on potentially reused/stale `fthread_t` pointers or corrupts the list (`flow.c:388-398`). `finte_proc_waitpid()` uses this primitive for blocking waits (`process.c:5588-5608`) and also does not check pending signals/abort before re-waiting. This is a high-severity lifecycle/concurrency defect.

**F-04 — `finte_flow_wait_scheduled` has an incomplete early-return path.**  
The pipe wait helper assumes the caller already set the thread sleeping/blocking; if `!f || !t || !t->ctx || !sched_ctx`, it returns without clearing `blocking`, `wake_pending`, or the sleep/waiter state (`flow.c:221-236`). Normal user execution always has `sched_ctx`, so this is edge-case, but it is another lifecycle hole to harden.

**F-05 — Flow creation authority/inheritance is implicit.**  
The kernel `finte_flow_create` starts with an empty cap table, which is correct. But the user-process layer's fork/clone copies all Flow caps by value (`proc_clone_flow_caps`, `process.c:314-329`) and exec keeps the Flow; there is no principal/policy object deciding which caps an ordinary app should inherit, no capability drop API, and no per-Thread restriction. Combined with S-01/S-02 this turns a sound object-level default-deny design into broad inheritance at the process layer.

### 4.3 Target Flow model recommendations

- Define a formal Flow lifecycle with explicit states: `CREATED`, `READY`, `RUNNING`, `BLOCKED`, `SLEEPING`, `SUSPENDED`, `TERMINATING`, `TERMINATED`; distinguish `FREE` (pool slot) from created-but-not-started; define legal transitions and owner.
- Make a Flow own a Thread set (`thread_count`, intrusive/list), with Serial and Parallel concurrency modes selected at creation; define Flow-level Fuel sharing, cancellation/quiescence, fault policy, and capability context for Threads. Keep `fthread_t` as the scheduler dispatch entity; add Thread create/join operations and explicit thread lists or an object index.
- Implement `suspend`/`resume` as real Flow/Thread state transitions, not the current SIGSTOP sleep trick (`finte_flow_stop`, `flow.c:300-322`).
- Define a Flow Group as optional organization/supervision with aggregate accounting and coordinated shutdown, but no implicit capability grants.
- Add per-Thread restriction/affinity metadata only after the base multi-Thread contract exists; do not silently grant capabilities by creating a Thread.
- Add tests for legal/illegal transitions, suspend/resume, parallel shared Fuel, cancellation waiting for quiescence, waiter abort, and Flow Group cleanup.

---

## 5. Resource Lifecycle Assessment

### 5.1 Resource inventory and current ownership

| Resource | Owner / storage | Acquire / release | Current weaknesses |
| --- | --- | --- | --- |
| Node handle | `finte_core.nodes[]` (`object.c`) | `finte_node_alloc`, refs via `finte_node_ref/unref`, generation increment on release | Factories return refs=0; ref/unref rely on callers holding core lock; no unified lifecycle registry. |
| Capability | `fflow_t.caps[]` (`cap.c`) | install/check/drop/dup/grant; node ref per cap | No revocation/derivation graph; lazy stale clear; transfer rules incomplete; no cap audit beyond counters. |
| Flow/Thread | `finte_core.flows[]`, `threads[]` | `finte_flow_create/start/exit`, scheduler ref | One Thread per Flow; waiter cleanup bug; state mirroring; Linux thread/Flow mismatch. |
| Process | `g_procs[]` + `fproc_t` | `finte_proc_create/fork/clone/exec/destroy`, waitpid reap | Exit retains fds/maps/services until reap; parent destruction orphans live children; service cleanup at reap. |
| Descriptor / OFD | `fproc->fds` (page-backed dynamic), `g_ofds[256]` | `fd_alloc`, `ofd_alloc/ref/unref`, fd_close | Shared OFD freed on last ref while other threads may still be blocked using raw `ofd` pointer; no generation. |
| Pipe | `g_pipes[16]` global array | `pipe_create`, `pipe_end_close`, `pipe_discard` | Not a node/capability; no generation; close while blocked edge; basic single-reader/writer test only. |
| Address space / map | `faddr_space_t` owned by Flow, `fproc->maps[16]` | `finte_as_create/ref/unref`, COW, unmap | Fixed budgets (512 pages/space, 4096 COW entries); map/page inconsistent max; no unified map revoke; COW/AS cleanup complex. |
| Arena | `finte_core.arenas[16]` | create/destroy, alloc/free/reserve | Scoped reservations never unreserved until arena destroy; no cap-scoped unmap/revocation. |
| Channel | `finte_core.channels[64]` | create/release, send/recv/close | Release doesn't clean waiters; global close; queued caps released on release; no endpoint ownership/lifecycle. |
| Service entry | `g_services[32]` global | register/unregister/owner_exit | Global names, cleanup at proc destroy, no provider death close/restart, no namespaces. |
| Namespace | node only (`object.c:297`) | create/drop through cap | No backing object, view, or mount ownership; no release logic needed only because it has no resources yet. |
| Wait queues | `fchan_t.wait_send/recv`, `flow.waiters`, `fpipe_t.read/write_waiters` | manual list add/remove in callers | Wait list ownership fragmented; abort/release paths miss removals; no dedicated wait node/lifetime. |
| PMM pages | `pmm.c` bitmap | `pmm_init/reserve/alloc/free` | Global lock; no per-caller accounting except counters; page cache fallback; `pmm_reserve` can leave alloc/used inconsistent (rare); no stress on simultaneous alloc/free across CPUs. |
| File/FS state | `ffile_t` (`file.c`), global mounts | `finte_disk_file_open/close`, file handle refs | Path re-resolution (S-03), global mounts, all FS code in kernel, handle not tied to inode. |

### 5.2 Confirmed lifecycle defects

1. **Waiter list corruption on flow wait (F-03).** Discussed above; fix requires each wait operation to own a wait node and remove from *all* wait structures on any wake/abort/timeout, or a dedicated wait queue object with a removal API.
2. **Parent destruction orphans live children (process.c:3889-3900).** The child is removed from the parent list and aborted; after abort, its `fproc_t` has no parent and no reaper. `finte_flow_exit` for a child wakes `p->parent` only if non-NULL, so nothing wakes a parent; the child's Flow node/scheduler ref may be released, but `p` remains in `g_procs` with stale resources. Need either reparent to an init/service manager, defer destroy based on Flow death, or a process-service reap path. Test parent abort/destroy with live child.
3. **Exit vs reap resource split (flow.c:355-406, process.c:3876-3981).** Native process Flow exit drops Flow caps and releases address space, but leaves fd table/open files, maps, service entries, and `fproc` allocation until `finte_proc_destroy`. A zombie can keep pipe writers/readers alive, block peers, retain file capabilities, and occupy service names. Standard process semantics require closing descriptors/streams at process exit; only exit status/process record should survive until reap. Need a `proc_on_exit()` releasing descriptors/maps/services/signals except status, plus reaping freeing the small record.
4. **Service lifecycle tied to reap (S-07).** Provider Flow exit should clear/unpublish services, close endpoints or notify clients, and release provider resources immediately; `finte_service_owner_exit()` should be called at process death (or Flow exit) and idempotent on destroy.
5. **Channel release does not clean waiters (channel.c:13-31, object.c:106-111).** `finte_chan_release_queue()` clears rings and queued caps but leaves `ch->wait_send/wait_recv` intact. `release_channel()` then sets `ch->in_use=0`, leaving waiters pointing into a possibly reused channel. In current usage a blocked Flow holds a cap to the channel, so normal node release may not race, but kernel-side cap drops/teardown or future revocation can hit this. Channel destruction must wake/abort/remove all waiters under the same lock and reset wait lists.
6. **`finte_reset()` is not a complete lifecycle teardown (object.c:32-56).** It releases Flow threads and arenas, then zeroes `finte_core`, losing nodes/channels/queued cap refs/file handles and process state without unref/release callbacks. Fine for a cold test reset only if no resources are live; not safe as a general cleanup path. Add assertions/complete teardown for tests.
7. **Pipe/OFD shared lifetime (Potential, needs stress test).** `fd_read` obtains `ffile_desc_t *e` from `p->fds` and passes `e->ofd` into blocking pipe read without holding an extra OFD reference (`process.c:2636-2647`, `2584-2634`). `ofd_unref` frees/reset the OFD when refs reach zero (`process.c:1837-1879`). In Linux CLONE_VM threads, multiple Threads share `fproc` and fd table; one Thread can close an fd while another is blocked or about to read/write. `ofd` should be ref-held for the duration of the syscall/blocking wait, or descriptors should be object-versioned; add concurrent thread close/read stress.
8. **Pipe close/waiter lifetime (Potential).** `pipe_end_close()` zeros the pipe when readers and writers hit zero (`process.c:1690-1708`), taking waiters and waking them after unlocking. A blocked reader/writer still holds an OFD with `pipe_id`; it rechecks `pipe_at(o->pipe_id)` after wake, which could refer to a newly reused pipe slot if the old pipe was discarded and recreated under the same id before the waiter removes itself. A node/generation handle or dedicated `fpipe_t` object with refcount/generation prevents ABA.
9. **Arena scoped reservation lifetime.** `finte_cap_install_arena_pages()` reserves the range in `finte_arena_reserve()` (`arena.c:78-147`); freeing/dropping the scoped cap only decrements the node ref when last reference goes, and destroying the arena frees all pages (`arena.c:198-211`). There is no per-scope unreserve, no revoke, and no way to reclaim a reservation while the arena lives; `docs/fnka/concepts/arena.md` documents this as a known v0.1 gap. This is a lifecycle/availability issue for long-lived services.
10. **Fixed pool exhaustion and rollback.** `FINTE_MAX_*`, `FPROC_MAX_OFDS=256`, `FPROC_MAX_PIPES=16`, `FPROC_MAX_FDS=256`, `FPROC_MAX_MAPS=16`, `FPROC_MAX_MAP_PAGES=64`, `FPROC_MAX_PAGES=512`, `FPROC_COW_MAX=4096` produce many independent failure points. Several constructors have careful rollback (e.g., `finte_proc_fork` failure paths, `finte_as_create/clone`), but no systematic failure-injection test covers every partial-allocation path; rollback in `finte_proc_create`/`finte_proc_destroy` is nontrivial. Need a resource-table and lifecycle test harness.

### 5.3 Desired lifecycle semantics

Adopt a uniform model per resource:

```text
create -> acquire -> reference -> release -> revoke -> destroy
```

- **Creation** returns a live object with an explicit ownership reference; no refs=0 handles.
- **Acquire/reference** increments the object's refcount or installs a capability with defined rights; every reference has an owner and release path.
- **Revocation** removes or invalidates authority (cap entries/domains or handle generation) without requiring object destruction; define in-flight behavior.
- **Destruction** is deferred until the last reference is gone; release callbacks wake/remove all waiters, detach from registries, and release backing resources exactly once. Handles are generation-checked; wait queues are cleanable by ownership.
- **Cross-CPU safety:** define lock hierarchy, use per-object or clear global ordering, and verify with stress tests and optional lockdep under a debug build.
- **Process exit** should be split from **reaping**: exit drops caps/fds/maps/services and notifies peers/parent; reaping frees process record and returns status.

---

## 6. Kernel Reliability Assessment

### 6.1 Strengths

- **Requested page-table and memory isolation** across x86_64 and arm64: private roots, per-process ASIDs on arm64, W^X enforcement (`process.c:497-509`), COW fault handling, user-copy checks, fault containment, and PMM-backed page reuse with churn tests.
- **Scheduler core** supports timer preemption, sleep/wake, per-CPU run queues, migration, Fuel throttling and epochs; tested in host `test_main.c` (`test_sleep`, `test_fuel`, `test_blocking`, `test_deadlock`, `test_flow_wait`) and in QEMU on both architectures (`procs`/arm64 ABI).
- **Deterministic boot/POST**: boot protocol validation, PMM reservation, startup self-check (147 checks), recovery/update/Secure Boot flows on x86; arm64 QEMU direct/UEFI tests.
- **Storage and network** have substantial mature code and QEMU coverage (BIOS/UEFI/ATA/AHCI/NVMe/xHCI/virtio, lfc1/ext4/NTFS/FAT, PCnet TCP/UDP, Linux musl compatibility).

### 6.2 Confirmed risks and reliability gaps

| ID | Risk | Evidence | Consequence | Classification |
| --- | --- | --- | --- | --- |
| K-01 | Flow waiter list corruption | `flow.c:271-298`, `388-398`; `sched.c:288-320` | Kernel list corruption/panic after wait abort + target exit; waitpid hangs/races | Confirmed defect |
| K-02 | Orphaned live child after parent destroy | `process.c:3889-3900` | Process table/resource leak; orphan never reaped; service/fd leaks | Confirmed defect |
| K-03 | Exit retains process resources until reap | `flow.c:355-406`, `process.c:3876-3981` | Zombie holds pipes/files/maps/services; availability and authority leak | Confirmed defect |
| K-04 | Channel release leaves waiters | `channel.c:13-31`, `object.c:106-111` | Dangling wait entries / scheduler wake of freed thread if release while waiting | Confirmed defect (edge path) |
| K-05 | `finte_chan_close`/`finte_flow_exit` cross-lock state | `channel.c:168-198`, `flow.c:388-398`, `sched.c:288-320` | Waiters and channel state manipulated under different locks; race if lock discipline changes or abort path | Requires further investigation/stress |
| K-06 | Shared OFD used across blocking wait without ref | `process.c:1837-1879`, `2584-2647`; Linux CLONE_VM `3773-3853` | Use-after-free/stale descriptor if another thread closes while read blocks | Potential risk |
| K-07 | Global core lock and long kernel paths | `verb.c:420-428`, `lock.c`, `process.c` disk/socket paths | Serializes all CPUs; priority inversion/latency; blocking paths release lock but revalidate tiny window | Architectural + reliability risk |
| K-08 | Disabled work stealing / static affinity | `sched.c:678-684`, README limits | Idle CPUs can starve while a CPU has queue; SMP scalability limited | Confirmed limitation |
| K-09 | Implicit lock ordering across proc/state/service/PMM/COW/network | `process.c:1845-1873`, `service.c`, `pmm.c`, `sched.c` | Deadlock risk under concurrent teardown/IO/network paths; no lockdep | Requires audit/instrumentation |
| K-10 | `finte_proc_syscall` direct handlers duplicate/check state with minimal locking | `process.c:5042-5390`; user syscall entry x86 `usermode.c:160`, arm64 `gic.c:152` | Inconsistent lock coverage (some operations assume core lock via `finte_syscall`, other user syscall code does not) | Requires audit |
| K-11 | `finte_get_stats`/diagnostics read shared counters without synchronization | `object.c:353-382`; called from `SYS_STATS` inside core lock and tests outside | Benign in single-core tests, data races on SMP | Potential risk |
| K-12 | Fixed pool/COW/page budget exhaustion rollback | `process.c:83`, `371-463`; constants `process.h:34-45`; `object.c` pools | Fork/mmap failure under pressure; partial rollback paths unverified by failure injection | Requires tests |
| K-13 | Pipe/console polling/hacks | `pipe_read_flow` uses sleeper with huge timeout + wake_pending; `console_read` sleeps in 1 ms loops (`process.c:2503-2567`) | Complexity, latency, wake correctness depends on scheduler handshake; console not event-driven | Partial/Requires investigation |
| K-14 | Reset/test harness incomplete release | `object.c:32-56` | Leaks/lost refs if reset used with live queue/file state; masks lifecycle bugs in tests | Confirmed risk |

### 6.3 Reliability priorities

1. Fix waiter ownership/removal and process exit/orphan/service cleanup before adding SMP features; add regression tests that deliberately abort/kill waiters and destroy owners with live resources.
2. Introduce a documented lock hierarchy (core lock → scheduler state → per-CPU queue; proc lock vs scheduler; service lock; filesystem/network locks) and assert ordering in debug builds. Investigate moving global core lock out of hot/hardware/FS paths later.
3. Convert pipes/wait queues to refcounted objects with generation-tested handles and remove large-timeout sleeper hacks where possible.
4. Add failure-injection tests for every fixed-pool constructor/rollback; ensure partial allocations are released and no stale node/cap/fd leaks.
5. Enable work stealing only after wake/switch stress tests; add SMP fork/sleep/pipe/cap stress.

---

## 7. Userland Architecture Assessment

### 7.1 Implemented

- **Native ring-3 ABI and library:** `build/libfinte.a` (`src/user/lib/`) provides strings, buffered stdio, malloc/free, file/process/pipe/sync/kill wrappers, service/capability wrappers (`service.h`), `crt0` for `main(argc,argv)`. `src/user/libc.c` exercises strings/format/malloc/files/streams; `docs/userlib.md` documents limits precisely.
- **Native user-space shell:** `src/user/sh.c` implements pipelines, `<`/`>` redirection, `fork`/`pipe`/`dup2`/`exec_args`/`waitpid`, `sync`, `exit`; `make usersh-test` boots it, runs `ucat hello.txt | wc > counts.txt`, verifies persisted output across reboot. Cleanup on `pipe()`/`fork()` failure newly added (`sh.c:120-190`) with `abort_children`/`close_pipe_set`.
- **Native utilities/examples:** `wc`, `ucat`, `init`, `ipc`, `fork`, `exec`, `signal`, `kill`, `cap`, `svc`, `svc_client`, `dyn`, `cow`, `wait`, etc. Service wrappers and capability fork/exec inheritance are tested in `cap`/`capexec`/`svc`.
- **Semantic separation of flow/thread and process** for basic demos; `procs` demonstrates IPC/shared memory/preemption/fault kill.

### 7.2 Gaps relative to the roadmap

| Area | Status | Gap / recommendation |
| --- | --- | --- |
| Init / service manager | **Not implemented as a service supervisor** | `src/user/init.c` is a minimal hello program. Kernel `usermode_run_common` launches one process and waits; there is no user-space init that owns policy, starts/restarts services, tracks dependencies, or exposes supervision. Build an init/service manager with a capability bundle and service registry scoped to a namespace. |
| Core filesystem service | **Not implemented in user space** | Path resolution and global mounts live in `src/core/process.c`/`disk.c`; filesystems are kernel code. Move path resolution/open into a filesystem service that receives a namespace cap and returns file capabilities (with object-bound file identity), keeping the core path-free. |
| Device manager / driver framework | **Not implemented** | All drivers are kernel-resident; no device registry, driver matching, resource assignment, hotplug, or recovery. Need a user-space driver contract with MMIO/IRQ/DMA/device-queue capabilities, IOMMU/SMMU isolation, restart and device reset semantics. |
| Network service | **Kernel protocol stack + socket syscalls** | No isolated network service; Linux/native sockets directly reach kernel `net.c`. Long-term move protocol/driver service behind capability endpoints/queues; at minimum define a stable IPC interface and fault boundary. |
| IPC architecture | **Partial** | Channels exist and support caps, but no endpoint objects, no peer-death/close notifications, no request/reply correlation, no service discovery scoping, no async notification. Add endpoint capabilities, close/peer-exit notifications, service lifecycle, and message ownership contracts. |
| Native runtime/SDK | **Partial** | `libfinte.a`, headers, `crt0`, docs exist; no stable ABI versioning scheme, package/SDK, SDK tests, or capability-drop/namespace API. Freeze and version the native ABI, add SDK docs and compile-time ABI compatibility tests. |
| Linux runtime | **Partial, x86-only** | Two separate compatibility designs (`compat_linux.c` capability persona and `linux_user.c` ring-3), both in core; arm64 lacks Linux `svc`/32-bit compat. Decide one long-term compatibility runtime boundary, isolate it from core policy, and explicitly document arm64 support matrix. |
| User-space driver tools | **Not implemented** | Need `driver-model.md` implementation, resource-grant protocol, fault-recovery test; choose one non-critical device (e.g., PCnet/input/USB) as first migration target. |

### 7.3 Userland architectural recommendation

Use the roadmap's conceptual userland tree as a target, but execute incrementally:

1. Build a **native init/service manager** that starts minimal services with explicit capability bundles and owns the root service namespace.
2. Implement a **user-space filesystem/path service** as the first real isolated service: it holds a namespace capability, resolves paths within its view, enforces policy, and returns object-bound file capabilities over IPC. This directly enables Phase 1 namespaces and removes path policy from `process.c`.
3. Define an **IPC service API** (endpoint names scoped to namespaces, request/reply correlation, peer death/close, cap transfer with authorization, service registration/supervision).
4. Build the **user-space driver framework** only after the device/MMIO/IRQ/DMA capability model and IOMMU/SMMU plan exist; migrate a non-critical driver first (PCnet/input), add fault-injection/recovery tests, and keep boot-critical storage/console in kernel with explicitly documented TCB rationale.
5. Keep the native runtime compact and explicit; expand libc only as needed for service/app ecosystem, and document limits in `docs/userlib.md` with each addition.

---

## 8. x86_64 and ARM64 Portability Assessment

### 8.1 What is well-separated

- `src/core/` holds shared semantics (objects, caps, scheduler, channel/arena, process core, service, filesystems, network) and compiles for host, x86_64 and arm64.
- Architecture backends implement page tables, root switching, context switching, trap frames, user entry and timer/interrupt controllers: `src/arch/x86_64/process.c`, `src/arch/arm64/process.c`, `mmu.c`, `hal_*.c`, `context.S`, `usermode.S`, `entry.S`, timers/GIC/APIC, SMP trampoline/PSCI.
- `fproc_arch_ops_t` is a genuinely useful abstraction boundary for user-process state; `hal.h` boundary keeps most core code hardware-neutral.
- Both architectures run the same self-check and significant portions of the process ABI (`make arm64-test` includes 4-CPU self-check, EL0 user, procs demo, ABI stage per README/scripts).

### 8.2 Architecture-specific logic leaking into shared code

1. **x86-specific constants/loaders in `src/core/process.c`:**
   - low-address user window constants (`FPROC_LOW_USER_BASE/LIMIT`, `FPROC_COMPAT_*`) in `process.h:16-31` and x86-specific handling in `process.c` (`proc_try_load_aout_linux`, `proc_load_elf_linux`, `uselib`, 32-bit compat stack).
   - `proc_try_load_aout_linux` rejects non-x86 via `fproc_arch()->elf_machine != 62` (`process.c:1073+`), but the loader code is still compiled into arm64 and shares core code paths; `abi32`, `FPROC_MAX_SIGNALS`, etc. are in shared `fproc_t`.
   - `proc_setup_linux_stack` hardcodes `static const char machine[] = "x86_64"` (`process.c:3367`) even though the file is shared; arm64 Linux compatibility is absent (and should be either explicitly implemented via a new arch personality module or clearly excluded at build/dispatch level).
2. **Linux surface in core:** `src/core/linux_user.c` is x86_64-specific (syscall numbers, compat a.out, `sysretq` architecture entry); it is dispatched only from x86 `src/arch/x86_64/usermode.c`, while arm64 `src/arch/arm64/gic.c` handles only native syscalls. Document this as a first-class architecture limit, not an accident: `docs/compat.md` now states x86_64-only, but the roadmap target expects consistent semantics and a deliberate decision on whether ARM64 gets a Linux `svc` personality or only native/capability compatibility.
3. **Platform/device code inside architecture directories:** `src/arch/x86_64/{shell.c,blk.c,xhci.c,pcnet.c,iommu.c,fb.c,input.c,vga.c}` and `src/arch/arm64/{virtio_blk.c,kmain_arm64.c}` mix CPU/HAL with platform discovery, drivers, CLI policy and tests. The recommended architecture has `architecture/` (CPU/MMU/interrupt/context) separate from `platform/` (UEFI/ACPI/DTB/PCIe/timer source/boards) and `drivers/` (storage/network/input/display), with a device model.
4. **ARM64 platform assumptions:** `src/arch/arm64/mmu.c` hardcodes `RAM_DEFAULT_BASE/END`, `DEV_BASE/END`, QEMU `virt` layout; `kmain_arm64.c` hardcodes RAM base/end and runs a fixed test sequence then exits, with no interactive shell or generic boot platform; GICv2 only, PSCI hardcoded, no ACPI/DTB parsing, no GICv3, no SMMU/IOMMU, no Raspberry Pi 5/real hardware validation. This is explicitly acknowledged in places but conflicts with the roadmap's platform-layer target.
5. **Boot and parity differences:** x86 has BIOS stage2 + custom UEFI loader + full shell + firmware recovery/update/signing flows; arm64 has embedded initrd in kernel, direct/UEFI boot, no shell and no equivalent disk/network userland; arm64 Linux compatibility is absent. Cross-arch semantic tests are shared for core/procs/ABI, but feature surface is asymmetric.

### 8.3 Portability recommendations

- Split `src/core/process.c` x86 compatibility loaders into an architecture/persona module selected through `fproc_arch_ops_t` or a separate `persona_x86_linux` unit; define a `compat_arch_ops_t` interface for 32-bit/Linux entry, auxv/platform string, low user window. Keep shared process core architecture-neutral.
- Decide and document ARM64 compatibility policy: either implement a proper Linux `svc` persona behind an arch personality module with its own tests, or formally scope Finte's ARM64 compatibility to native ABI + capability persona and enforce compile-time/CI exclusion of x86-only code.
- Create `src/platform/` (or equivalent boundary) for firmware/boot-platform discovery and `src/drivers/` interfaces: ACPI/DTB parsing, GICv3/PSCI discovery, PCIe, timer sources, board descriptions (QEMU virt first, Raspberry Pi 5 later). Keep CPU-specific MMU/interrupt/context code in `src/arch/<isa>/`.
- Add platform HAL contracts for device enumeration/IRQ/MMIO/DMA; build arm64 IOMMU/SMMU or a documented isolation strategy before user-space drivers; validate on QEMU and then RPi5 with a hardware-validation doc and recovery procedure.
- Align test parity: shared semantic tests run on both; mark architecture-specific tests explicitly; add arm64 boot/shell/disk/net parity only when code exists; avoid implying x86 features exist on arm64 in docs/status tables.

---

## 9. Testing Infrastructure Assessment

### 9.1 Existing five-layer mapping

| Layer | Current tests and evidence | Assessment |
| --- | --- | --- |
| **Unit** | `src/tests/test_main.c`: 25 host tests including handles/generation, cap rights/grant, channel FIFO/close/EOF/cap transfer, arena allocator/scoped caps, flow/thread split, spawn/join, blocking, deadlock detection, sleep/wake, Fuel/throttle, flow wait, Linux persona, no ambient authority, native demo, ANSI, status, boot protocol, PMM, PMM churn/fragmentation, process address spaces (incl. W^X rejection added), network packet parsing, formatter. Executed: `make test` → 25 passed. | Good core coverage of happy paths and basic negative checks. Missing namespace view semantics, revocation, capability consistency/ambient paths, malformed ELF, waiter cleanup, concurrency/lifecycle stress, cross-architecture parity of this suite (host only). |
| **Kernel** | `src/core/selftest.c`: 6 sections/147 checks (objects, capabilities, channels, arenas, scheduler, Linux persona) run on x86 and arm64; kernel POST includes boot/memory/CPU/IDT checks; `procs` demo (IPC/isolation/shm/preempt/fault); arm64 SMP/MMU/timer probes. | Strong startup/kernel mechanism coverage. Missing explicit Flow lifecycle transition/abort tests, multi-thread/parallel future, service owner-exit-before-reap, waiter abort, resource exhaustion, lock/stress instrumentation. |
| **Integration** | QEMU scripts: `qemu-test`, `qemu-uefi-test` (CLI/selfcheck/demo/user), `usersh-test` (native shell pipeline + persistence across reboot), disk tests (`qemu-disk-test`, `qemu-uefi-disk-test`, ext4/NTFS/FAT/lfc1 capacity/journal), `account-test`, network tests, update/recovery/install/IOMMU/NVMe/xHCI, arm64 direct/UEFI/disk. | Broad and valuable integration harness. Missing shell failure-path injection (pipe/fork failure cleanup is code-only, no deterministic test), concurrent multi-process pipe/shell stress, fault recovery/service failure tests, and systematic cleanup/leak assertions in many paths. |
| **Compatibility** | `make linux-test` (static-pie musl hello/exec/perm/stack/pthread/fork/signals/net/IPv6/futex/dynamic/shared/non-PIE config), `make aout-test` (1994 SLS binaries + generated QMAGIC/uselib/entry probes), native ELF loading in ABI tests, `bad.elf` invalid syscall, namespace denial in `cap.elf`, W^X checks. | Strong compatibility fixture coverage for x86. Missing malformed native ELF/segment/header tests in QEMU/user space, a.out negative variants beyond entry, ARM64 Linux compatibility tests (feature absent and documented), stress/error injection for ELF failures. |
| **Stress** | `pmm_churn` (host), `finte_proc_churn(8)` (ABI), Linux pthread/futex two-waiter test, arm64 4-CPU SMP scheduler self-check/procs, `preempt` demo. | Not a true stress layer yet: no concurrent readers/writers stress, no repeated resource exhaustion/destruction across many cycles with caps/channels/pipes/files, no concurrent capability operations, no thread termination under contention, no cross-CPU pipe/shell stress; x86 ABI pinned `-smp 1`. |

### 9.2 Required negative-testing matrix

| Requirement | Current status | Evidence/gap |
| --- | --- | --- |
| Unauthorized resource access | **Partial** | Rights denial in host caps/console, procs authority denial, account login/file isolation, `cap.elf` namespace-open denial, `bad.elf` bad syscall. Gaps: bypass paths (S-04) not tested; service/namespace/cap transfer denial tests missing; kill permission absent. |
| Invalid ELF files | **Not covered (native)** | No malformed native ELF header/segment tests; `dyn`/exec tests only valid images. Add fixture generators/tests for bad magic, machine, type, phdr bounds/overlap, W^X, entry outside executable segment, BSS overflow, truncated image, relocations/interp errors. |
| Malformed executable headers | **Partial** | a.out entry outside text tested (`aout_badentry.elf` in `qemu_aout_test`); native ELF header/segment garbage not tested. |
| Invalid memory mappings | **Partial** | `vm.elf`/ABI checks map/protect/munmap/mincore/madvise/swap; host `test_process_space` checks W^X; need explicit tests for overlapping/unmapped/out-of-range/wrong-prot mmap/mprotect/munmap, overflow lengths, RWX native rejection, COW permission failures. |
| Pipe closure during blocking operations | **Partial** | `fdtab.c` `pipe_wait_test` covers reader waits for data/EOF, writer waits for space, last-reader close wakes writer; single reader/writer only. Missing multiple readers/writers, close while blocked with shared OFD, pipe destruction while waiting, cross-CPU stress. |
| Fork failure during pipeline construction | **Not covered** | `src/user/sh.c` cleanup code added (`close_pipe_set`/`abort_children`) and `kill` wrapper, but no deterministic fork/pipe failure injection or test. Need test hook/limited-process condition in a test shell build, verify no leaked fds/children/pipes. |
| Process termination with outstanding resources | **Partial** | `finte_proc_churn`, blocked-flow abort, `fdtab`; gaps: service registry cleanup at exit, unreaped zombie fd/pipe retention, parent-destroy orphan children, outstanding maps/COW. |
| Invalid or stale resource handles | **Partial** | Host `test_handles` checks generation reuse; no user/kernel tests for stale cap/wait entries after node destroy/revoke, stale pipe/OFD generations, double-drop/dup stale. |
| Concurrent resource destruction | **Not covered** | No stress tests for concurrent process/pipe/channel/arena/cap destroy or SMP teardown; lock-order/race tests absent. |

### 9.3 CI and test infrastructure gaps

- `.github/workflows/build.yml` runs a broad matrix of host/QEMU tests; Windows job runs `build\finte.exe test` only (no Windows selfcheck/ABI). Good regression baseline but no sanitizer builds (ASan/UBSan on host), no lockdep/debug assertions, no fuzzing for ELF/boot/disk parsers, no automated coverage metrics, and no cross-arch parity matrix enforcing which features exist on which CPU.
- x86 `qemu_abi_test.sh` is `-smp 1`; arm64 ABI is 4 CPUs. Cross-CPU concurrency semantics are not tested on x86.
- Tests often assert output strings/well-known counts; adding negative cases should report exact rejection status/leaks, not just no-crash.
- Need a documented **test contract** mapping each architectural invariant to a test, per architecture/platform, and marking tests that are intentionally x86-only (Linux/a.out) or not yet implemented (arm64 Linux).

### 9.4 Testing recommendations

1. Add **unit/kernel tests** for namespace views, capability masks/transfer/revocation, waiter/abort/destroy races, service lifecycle, malformed ELF/mmap, and fixed-pool rollback.
2. Add **integration tests** for shell fork/pipe failure injection, multi-stage pipeline cleanup, multi-reader/multi-writer pipes, process termination with open files/services/pipes, and orphan handling.
3. Add a **stress suite** (x86 SMP >1 CPU and arm64 4 CPU): concurrent pipe readers/writers, concurrent cap install/transfer/drop, concurrent process create/fork/exec/exit/churn, concurrent destroy/close with waiters, resource exhaustion loops with leak assertions (PMM/page/object/cap/fd counters).
4. Add **fuzz/negative harnesses** for ELF/a.out/boot/disk parsers on host, and sanitizer/assertion builds in CI.
5. Make every change update the `docs/fnka` status matrix and add a test reference; never label a feature Implemented without a repeatable test on a named platform.

---

## 10. Technical Debt and Risk Register

| ID | Area | Severity | Classification | Risk / debt | Evidence | Mitigation |
| --- | --- | --- | --- | --- | --- | --- |
| S-01 | Security / Namespace | Critical | Confirmed defect | Namespace cap has no view; global FS root | `object.c:297-301`, `process.c:2076-2091` | Implement real namespace object/root/mount view; path resolution through it |
| S-02 | Security / Startup | High | Confirmed defect | All user processes get root namespace RW; inheritance broad | `process.c:332-351`, `6100-6103`, `314-329`; `sh.c` | Startup policies/role capability bundles; drop API; tests |
| S-03 | Security / Files | High | Confirmed defect | File caps are path-bound; rename/replace retarget | `file.c:15-191`, `process.c:2094-2188` | Bind to object/inode/fs handle or user-space FS service |
| S-04 | Security / Ambient paths | High | Confirmed defect | Console/kill/swap/dynsvc/service bypass caps | `process.c:1935-1951`, `5112-5128`, `4700-4731`, `4624-4651`, `5078-5091`; `channel.c` | Gate all authority via caps/policy; audit syscall table |
| S-05 | Capability model | High | Confirmed defect | No transfer right, revocation, per-object masks; channel attaches any cap | `channel.c:52-60`, `78-84`; `verb.c:66-115`; `cap.c` | Implement transfer/derivation masks, revocation semantics; tests |
| S-06 | Compatibility boundary | High | Confirmed defect | Linux UID/fd surface diverges from capability model | `linux_user.c`; `process.c:2146-2157`; `services.md` | Define compatibility authority boundary; route file ops through caps/service; isolate runtime |
| S-07 | Services | Medium | Confirmed defect | Global names, cleanup on reap, stale endpoints | `service.c`, `process.c:3904`, `flow.c:355-406` | Namespace-scoped services, provider death close, supervision |
| S-08 | Process lifecycle | High | Confirmed defect | Zombie retains resources; parent destroy orphans live children | `flow.c:355-406`, `process.c:3876-3981` | Separate exit/reap; release resources on exit; reparent/destroy children; tests |
| F-03 | Flow waits | High | Confirmed defect | Waiter left in target list after external wake | `flow.c:271-298`, `388-398`; `sched.c:288-320` | Dedicated waiter nodes + removal on all wake/abort paths; waitpid interruptibility |
| F-04 | Pipe wait helper | Low | Confirmed defect | Early return leaves blocking/sleep state | `flow.c:221-236` | Guard or always clear state; assert preconditions |
| K-04 | Channel lifecycle | Medium | Confirmed defect | Release doesn't clean waiters | `channel.c:13-31`, `object.c:106-111` | Teardown wait lists under lock; tests |
| K-06 | FD/OFD concurrency | Medium | Potential risk | Raw OFD pointer across blocking wait with shared threads | `process.c:1837-1879`, `2584-2647`, `3773-3853` | Hold OFD ref or object version; stress test |
| K-07/K-08 | SMP/scheduler | Medium | Confirmed limitation / risk | Global core lock; stealing disabled; lock hierarchy undocumented | `verb.c:420-428`, `lock.c`, `sched.c:678-684` | Document lock order, enable stealing safely, split locks in stages, SMP stress |
| K-09 | Lock ordering | Medium | Requires investigation | Cross-lock callbacks (e.g., network close under proc lock) | `process.c:1845-1873`; service/PMM/COW locks | Lockdep/audit, push callbacks outside locks, stress |
| K-12 | Fixed pools | Medium | Confirmed limitation | Hard limits/partial rollback untested | `base.h`, `process.h`, `object.c` pools | Failure-injection tests, unified lifecycle/rollback |
| A-01 | Flow model | High (architecture) | Confirmed partial | Flow is still 1 primary Thread wrapper; no parallel/suspend | `object.h:85-136`; `flow.c`; `process.c:3773-3853` | Thread sets, state machine, parallel mode, cancellation/Fuel tests |
| A-02 | Drivers | High (architecture) | Confirmed missing | All drivers kernel resident; no user-space driver/device caps | `base.h:156-165`; `arch/*` drivers; `docs/fnka/drivers` | Platform/driver layer, MMIO/IRQ/DMA caps, IOMMU/SMMU, migration plan |
| A-03 | Userland services | High (architecture) | Confirmed partial | No init/service manager/user FS/device manager | `src/user/init.c`, `process.c`, `service.c` | Incremental userland services, FS service first, service supervision |
| A-04 | Portability | High (architecture) | Confirmed partial | x86-only compat in shared core, arm64 lacks platform discovery/Linux/GICv3/SMMU | `process.c` x86 loaders; `arch/arm64`; `docs/compat.md` | Arch/platform split, compat ops interface, arm64 policy/platform roadmap |
| A-05 | Docs/governance | Medium | Confirmed risk | Stale/duplicated docs (security/driver/README), no ADRs/coding standards | `docs/fnka/security/security-model.md`, `drivers/driver-model.md`, `README.md`, `docs/architecture.md` | Reconcile contracts, add ADRs/coding standards/release docs, CI checks |
| T-01 | Tests | High | Confirmed gap | Missing negative/stress layers and fork-failure test | §9; `qemu_abi_test.sh -smp 1`; no ELF malformed/fork injection tests | Add test matrix, stress harness, CI sanitizer/lockdep, cross-arch contract |
| R-01 | Performance/scalability | Low/Medium | Architectural | Global lock, static pools, polled drivers, no automatic reclaim | README limits; `pmm.c`; `net.c` | Measure before optimizing; phase with lock/scheduler and service architecture |

**Technical debt themes:**

1. **Implicit contracts in glue code:** many handlers manually combine locks, object refs, and cleanup (process syscalls, pipes, services, disk helpers). A unified lifecycle/error-handling framework would reduce defects.
2. **Bootstrap shortcuts hardening into policy:** kernel shell, global mounts, global services, automatic console fds, and root namespace grants were acceptable early conveniences; they now conflict with capability-first principles and must be explicitly replaced or documented as bootstrap exceptions with migration plans.
3. **Duplicate/legacy documentation:** existing FNKA contracts are excellent but some pre-date arm64 userland, VT-d, Secure Boot/update, and native user syscalls; they must be reconciled so the normative docs remain trustworthy.
4. **Testing is assertion-rich but not adversarial:** add failure injection, race stress, exhaustion, malformed input, and cross-architecture enforcement.

---

## 11. Prioritized Development Roadmap

The priority order is adjusted from the strategic phases based on the code audit. Correctness/security defects in Phase 1/2 must be fixed before expanding userland or driver features.

### P0 — Security Foundation (Phase 1)

1. **Real Namespace objects and isolated views** (S-01): owned view/mount/root state, namespace pool/lifecycle, path resolution through namespace capability.
2. **Least-privilege process initialization** (S-02): explicit startup policies for system service, shell, ordinary application, administrative process, user-space driver; bundle-based grants; native capability drop; update shell/apps.
3. **Capability consistency & authorization closure** (S-04/S-05): per-object rights masks; transfer/derive rights; gate console, signals/kill, swap, dynsvc, services; transfer/revocation semantics.
4. **Resource-bound file capabilities** (S-03): object/inode/file-handle backing, rename-safe; then FS service contract.
5. **Capability inheritance and IPC/service authority** (S-05/S-07): explicit fork/exec inheritance policy, channel transfer/revocation, namespace-scoped service registry, provider death/peer close semantics.

**Exit criteria:** unauthorized access and ambient paths rejected across native/Linux syscall tables; ordinary apps cannot access root FS or signals/swap/services beyond explicit caps; namespace isolation tests run on both x86_64 and arm64; capability transfer/revocation tests pass.

### P0 — Resource Reliability (Phase 2)

1. **Fix confirmed lifecycle defects** (F-03, S-08, S-07, K-04): waiter removal on all wake/abort paths, exit/reap split releasing fds/maps/services, orphan/child destruction policy, channel wait cleanup, service cleanup at process death.
2. **Unified resource lifecycle framework** (K-12, K-14): explicit create/acquire/ref/release/revoke/destroy; objectify/refcount pipes and shared OFD access; audit every constructor rollback; fix reset teardown.
3. **Pipe concurrency correctness** (S-04, K-04, K-06, K-13): object-based pipe endpoints or equivalent generation/refcount lifecycle; multi-reader/writer, close-while-blocked, destruction-while-waiting, cross-CPU wake tests; remove polling/timeout hacks where possible.
4. **SMP/locking and stress** (K-07, K-08, K-09): document/assert lock hierarchy; audit cross-lock callbacks; add debug lockdep; SMP stress tests (x86 -smp 2-4, arm64 4 CPU) for pipe/fork/sleep/cap/destroy; enable work stealing only after validation.
5. **Resource exhaustion/leak verification** (K-12): failure injection for fixed pools/COW/page budgets; loop churn tests checking PMM/nodes/caps/fds/pipes/services.

**Exit criteria:** no waiter/orphan/zombie/service leak defects; stress suites pass on SMP; failure injection shows clean rollback; x86 ABI runs multi-CPU capable tests.

### P1 — Flow Execution Model (Phase 3)

1. Formal Flow lifecycle state machine and Flow Groups.
2. Multi-Thread Flow serial/parallel modes with shared Fuel, cancellation/quiescence, fault policy; reconcile Linux clone with Flow/Thread model.
3. Thread creation/join/permission/tests; suspend/resume.

**Exit criteria:** documented/verified transition table; parallel shared-Fuel/cancellation tests; no regression in Linux musl thread tests; docs marked Implemented with tests.

### P1 — Userland Infrastructure (Phase 4)

1. Native init/service manager with capability bundles and supervised service lifecycle.
2. User-space filesystem/path service returning object-bound file capabilities; remove path policy from `process.c`.
3. IPC improvements: endpoint ownership, peer death/close notifications, message/request-reply semantics, namespace-scoped service discovery.
4. Device manager and user-space driver framework: MMIO/IRQ/DMA/device-queue capabilities, platform IOMMU/SMMU plan, first non-critical driver migration and crash/recovery tests.

**Exit criteria:** boot reaches user-space init/service manager; root shell/apps receive least privilege; FS service namespace isolation test; a user-space driver can be killed/restarted without kernel corruption and DMA is confined.

### P2 — Ecosystem & Platform Expansion (Phase 5)

1. Freeze/version native ABI; native SDK, developer docs, package/application interfaces.
2. Linux compatibility runtime strategy: isolate compatibility layer, decide arm64 `svc` support or explicitly scope parity; keep x86 a.out confined/documented.
3. Platform layer and hardware expansion: ACPI/DTB parsing, GICv3/PSCI discovery, arm64 SMMU/IOMMU, Raspberry Pi 5 validation plan; additional drivers/services; display/audio/network expansion after foundations.
4. Governance: ADRs for Flow/capability/hybrid drivers, kernel coding standards, capability ABI spec, driver development guide, memory/release engineering docs; CI doc-consistency checks and regression/stress gates.

**Exit criteria:** stable ABI/versioning docs; SDK builds native apps; cross-arch compatibility policy explicit; supported platform/hardware list and known limitations published; CI enforces tests and doc consistency.

---

## 12. Detailed Implementation Plan

Each task below lists objective, required changes/files, dependencies, expected behavior/security, testing, and acceptance criteria. Tasks are intentionally small and independently verifiable; do not begin a downstream task until its dependencies' tests pass.

### Phase 0 — Governance and truth baseline

**T0.1 Reconcile normative documentation, add ADRs and coding standards.**

- **Objective:** Make `docs/fnka/` and architecture/security/driver docs truthful and consistent with the code; establish ADRs and engineering standards.
- **Required changes:** Rewrite stale claims in `docs/fnka/security/security-model.md`, `docs/fnka/drivers/driver-model.md`, `docs/fnka/README.md` status matrix, `docs/architecture.md` native syscall table (or split into `docs/architecture/overview.md`), README feature status. The initial `docs/decisions/ADR-001-flow-abstraction.md`, `ADR-002-capability-security.md`, `ADR-003-hybrid-driver-model.md`, `docs/development/coding-standards.md`, and `docs/development/release-engineering.md` are now present; remaining work is reconciling existing contract/architecture docs and adding a CI check/review checklist for doc/status claims.
- **Relevant files:** `docs/**`, `README.md`, `.github/workflows/build.yml` (read-only in this audit; changes in implementation stage).
- **Dependencies:** none.
- **Expected behavior / security:** single source of truth; every Implemented claim links to a test/platform; stale security claims removed (e.g., arm64 EL0/IOMMU/signed boot status).
- **Testing requirements:** docs review; grep check for stale statements; CI workflow lint/link check.
- **Acceptance criteria:** ADRs exist and state alternatives/consequences; docs/fnka status labels match code/tests; no contradictory README/security/driver statements.

### Phase 1 — Security Foundation

**T1.1 Implement real Namespace objects and isolated views.**

- **Objective:** Replace the type-only namespace marker with resource-bound namespace objects that define root/mount/cwd views and ownership.
- **Required changes:** add `fnamespace_t` pool/state to `finte_core` or a new `namespace.c`; node type release/lookup; APIs to create a namespace from a parent with selected initrd/disk mounts/root and rights; resolve `fd_open`, `proc_path_stat`, `proc_read_elf_image`, `exec`, `uselib` through the holder's `FINTE_NODE_NAMESPACE` capability rather than global `/`; remove global assumption from `process.c` path helpers; eventually move this logic behind a user-space FS service (T4.2).
- **Relevant files:** `src/include/finte/base.h`, `object.h`, `process.h`, `src/core/object.c`, `namespace.c` (new), `process.c`, `disk.c`, `docs/services.md`.
- **Dependencies:** T0.1; object/cap core.
- **Expected behavior / security:** two namespace objects can expose disjoint file views; a namespace cap with read-only rights cannot create/write; child namespace creation cannot gain mounts/rights beyond parent; no global root fallback.
- **Testing requirements:** host unit tests for namespace create/child restriction/refcount/release; user ABI tests with two namespace views (mount aliases or initrd subsets); path stat/open/exec denied outside view; arm64 + x86.
- **Acceptance criteria:** no path helper references global root when resolving; namespace tests pass on host and both architectures; `docs/fnka` namespace contract updated to Implemented/Partial with evidence.

**T1.2 Implement least-privilege process startup policies and capability drop.**

- **Objective:** Replace unconditional root namespace grant with explicit per-role startup bundles and make capability dropping available to native programs.
- **Required changes:** define startup policy/role model (system service, shell, ordinary app, admin, user-space driver) and `finte_proc_create`/launcher API taking an explicit capability bundle; `usermode_run_common` must stop calling `proc_grant_namespace` blindly; update shell `sh.c` to drop unneeded caps before spawning children or pass restricted caps; add native syscall/libc `cap_drop`/`cap_drop_all`/`cap_dup` (or documented native API) and tests; define fork/exec inheritance rules per policy (capability set snapshots, no ambient escalation).
- **Relevant files:** `src/core/process.c`, `src/include/finte/process.h`, `object.h`, `src/user/sh.c`, `src/user/lib/unistd.c`/headers, `docs/services.md`, tests.
- **Dependencies:** T1.1.
- **Expected behavior / security:** ordinary app receives only required namespace/file/channel caps; shell receives a restricted view/bundle; no implicit root FS; exec preserves explicitly inherited caps but never adds authority; drop is effective immediately.
- **Testing requirements:** negative test app without namespace/cap cannot open/stat/exec; ordinary app launched by shell cannot write root file; admin role can; cap drop test; fork/exec inheritance matrix; x86 + arm64.
- **Acceptance criteria:** no unconditional root namespace/RW grant remains in process startup; tests demonstrate least privilege and inheritance/drop behavior.

**T1.3 Enforce capability consistency: per-object masks, transfer/derive rules, and ambient-path closure.**

- **Objective:** Make capabilities the single authority mechanism for console, signals, swap, dynamic loading, channel transfer, and services; add central rights masks.
- **Required changes:** define per-node valid rights masks (`finte_cap_validate_rights(type,rights,flags)`), enforce on install/dup/grant/check; require transfer/derive rights for channel cap attachments (`FINTE_R_GRANT` or new explicit right without breaking ABI; document migration); gate console I/O through console capabilities (remove auto console fds or back them with console caps; stop direct `hal_console_write` in syscall); gate process signal/kill and group signals with Flow/process signal caps or explicit session policy; gate `swapon`/`swapoff` and `dynsvc` (namespace/read cap or privileged policy); audit all native/Linux syscall cases.
- **Relevant files:** `src/include/finte/base.h`, `object.h`, `verb.h`, `src/core/cap.c`, `verb.c`, `channel.c`, `process.c`, `linux_user.c`, `service.c`.
- **Dependencies:** T1.1/T1.2.
- **Expected behavior / security:** unauthorized console write/read, kill/signal, swap, dynsvc, service registration, and cap transfer are rejected; rights checks centralized; no direct ambient calls remain in syscall paths.
- **Testing requirements:** negative unit/user tests for each previously ambient operation; capability mask matrix tests; Linux and native paths; SMP stress for concurrent cap ops.
- **Acceptance criteria:** all syscall/verb handlers obtain authority through a cap or explicit privileged policy marker; tests reject unauthorized operations deterministically; counters/audit reflect denials; docs/ABI updated.

**T1.4 Define and implement capability transfer, derivation and revocation semantics.**

- **Objective:** Provide well-defined copy/move/share, revocation, and in-flight behavior.
- **Required changes:** choose and document v0.2 semantics (individual revocation first; optional domains); add cap derivation metadata (parent/domain or kernel-managed token) and revoke verb/API; define stale/invalidated checks and error status; ensure references released safely; define behavior for blocking operations holding validated caps; add tests.
- **Relevant files:** `src/core/cap.c`, `object.h`, `base.h`, `verb.c`, `channel.c`, `process.c`, `src/user/lib/include/service.h`, `service.c`, docs/ABI.
- **Dependencies:** T1.3.
- **Expected behavior / security:** revoked caps fail subsequent checks; derived copies can be revoked per documented rule; no escalation on dup/grant/transfer; node destruction remains safe.
- **Testing requirements:** unit tests for drop/revoke/derived/in-flight, stale slot reuse, cross-process revoke, channel queue; stress concurrent cap operations.
- **Acceptance criteria:** documented state/transition and ABI; tests cover all revocation paths and no use-after-free; status docs updated.

**T1.5 Make file capabilities resource-bound.**

- **Objective:** Ensure an open file capability targets a specific file object/inode, not a mutable path string.
- **Required changes:** add stable file identity to filesystem/file object or introduce open-file handle returned by filesystem (e.g., include inode/identity/generation or open handle in `ffile_t`/backend); make `finte_file_handle_read/write/stat` use the bound object rather than `finte_disk_*` path; ensure rename/replace/unlink semantics; synchronize filesystem mutations; update `fd_open`/Linux open/stat; if moving to FS service (T4.2), implement contract then.
- **Relevant files:** `src/core/file.c`, `disk.c`, `lfc1.c`, `ext4.c`, `ntfs.c`, `fat.c`, `fs_internal.h`, `process.c`, `verb.c`, `linux_user.c`.
- **Dependencies:** T1.1 (namespace path resolution), T2.1 lifecycle interface.
- **Expected behavior / security:** holding a read cap to a file continues to read that file after rename/replacement; no path retarget; unlink while open follows defined semantics; unauthorized replacement cannot be accessed through stale cap.
- **Testing requirements:** host/FS tests for rename/replace/unlink while open, path capability vs inode identity; QEMU disk tests on lfc1/ext4/NTFS where supported; negative tests.
- **Acceptance criteria:** no read/write/stat path re-resolution in file capability operations; tests prove rename/replace safety; docs describe semantics.

**T1.6 Namespace-scoped services and IPC endpoint lifecycle.**

- **Objective:** Make service discovery authority-scoped and provider-death lifecycle explicit.
- **Required changes:** scope service registry entries to namespaces/endpoint owners; add endpoint ownership/close/peer-exit notifications; cleanup on provider Flow/process death (not reap); define lookup authorization and service replacement rules; define handle rights and stale behavior; add tests.
- **Relevant files:** `src/core/service.c`, `process.c`, `flow.c`, `channel.c`, headers, `src/user/lib/service.c`/header, docs/services.
- **Dependencies:** T1.1, T1.3, T1.4, T2.1/T2.3.
- **Expected behavior / security:** only principals in the same namespace/authority scope discover a service; provider exit/closes cause deterministic client errors; unreaped provider no longer exposes names.
- **Testing requirements:** provider/client tests with two namespaces; provider exit before reap; client sends after death; unregister/lookup denial; concurrent lookup/exit; x86 + arm64.
- **Acceptance criteria:** service registry ownership tied to process death/endpoint close; tests pass; docs/services and fnka contracts updated.

### Phase 2 — Resource Reliability

**T2.1 Unified resource lifecycle framework and audit.**

- **Objective:** Define and enforce Create/Acquire/Ref/Release/Revoke/Destroy for nodes, caps, flows, processes, channels, arenas, files, pipes, OFDs, services and wait queues.
- **Required changes:** add documented lifecycle API/ownership rules; fix factory reference semantics (consistent ref ownership, debug assertions for refs/live objects); ensure destructor callbacks detach from global lists/wait queues/registries exactly once; add accounting/leak checks and optional debug lockdep; fix `finte_reset` to release all live resources; audit every constructor rollback.
- **Relevant files:** `src/core/object.c`, `cap.c`, `flow.c`, `channel.c`, `arena.c`, `service.c`, `process.c`, `sched.c`, `pmm.c`, headers.
- **Dependencies:** T0.1; parallel with T1 work but landing before T2.2+.
- **Expected behavior / security:** deterministic ownership, no double free/stale ref; resource limits fail cleanly; reset/reap returns counters to baseline; waiters/registries cleaned on destroy.
- **Testing requirements:** churn/failure-injection for every pool, destroy-with-waiters, stale handle, concurrent destroy/lookup, reset with live objects; PMM/counter leak assertions.
- **Acceptance criteria:** all known lifecycle defects have regression tests; no leaks under stress; lifecycle docs/status updated.

**T2.2 Fix wait-queue ownership and Flow wait semantics.**

- **Objective:** Eliminate stale wait-list entries and make blocking operations cancellable/abortable consistently.
- **Required changes:** dedicated wait-node or per-wait queue APIs used by channel, pipe, flow-wait, sleep/stop; remove waiter on all wake/abort/timeout/destroy paths; fix `finte_flow_wait_for`/`finte_sched_wake_thread`; make `finte_proc_waitpid` honor signals/abort; fix `finte_flow_wait_scheduled` early return; ensure `finte_flow_exit` wakes/cleans waiters safely; add tests for aborting waiters before target exit.
- **Relevant files:** `flow.c`, `sched.c`, `channel.c`, `process.c` (pipe waits/waitpid), `object.[ch]`.
- **Dependencies:** T2.1.
- **Expected behavior / security:** no stale pointers/wakeups; killed/aborted waiters return defined errors and cannot corrupt target/channel wait lists; no lost wakeups cross-CPU.
- **Testing requirements:** host unit tests for waiter abort/target exit, waitpid interrupt, channel/pipe destroy while waiting; SMP stress.
- **Acceptance criteria:** all waiter lists are empty/clean at destroy; regression tests run on host and QEMU; no panics/leaks in stress.

**T2.3 Split process exit from reaping and fix orphan/child teardown.**

- **Objective:** Release process resources at exit and define parent-destroy/orphan handling.
- **Required changes:** implement `proc_on_exit()` releasing fd table/OFDs/maps/services/signals (keeping status/process record only as needed); call on Flow exit/thread last exit; ensure exit closes pipe/file/socket references; `finte_service_owner_exit` on death; fix `finte_proc_destroy` parent-with-live-children by reparenting to an init/reaper or ensuring deferred destruction; define zombie semantics; verify waitpid status unaffected.
- **Relevant files:** `src/core/process.c`, `flow.c`, `service.c`, `object.c`, headers.
- **Dependencies:** T2.1, T1.6.
- **Expected behavior / security:** zombie cannot retain pipes/files/services; parent destroy cannot leak children; waitpid still returns status; orphaned children are reaped by designated supervisor.
- **Testing requirements:** QEMU/host tests: child exits while parent not reaping, verify pipe EOF/close, service lookup fails; parent destroy with live child, verify cleanup/orphan handling; churn.
- **Acceptance criteria:** resource counters return to baseline after exit/reap/orphan tests; no stale process/service entries.

**T2.4 Make pipes object-based/refcounted and stress concurrent behavior.**

- **Objective:** Correct multi-reader/writer, closure, destruction and cross-CPU wake semantics.
- **Required changes:** replace `g_pipes[16]` ad-hoc array with node/object or refcounted endpoint object with generation/ref lifecycle; ensure OFD holds pipe ref through blocking operation; define reader/writer counts per endpoint/open-file; broadcast wakes as required; handle close/reset/discard while waiting; remove sleep-timeout hack if scheduler wait handshake can be clean; add fairness/multiple waiter behavior.
- **Relevant files:** `src/core/process.c` (pipe code), `object.c`/`object.h` or new `pipe.c`, `sched.c`, `flow.c`, tests.
- **Dependencies:** T2.1, T2.2.
- **Expected behavior / security:** correct EOF/broken-pipe behavior with multiple readers/writers, no stale pipe id/ABA, no lost wakeups, efficient event-driven wait; destruction cleans waiters.
- **Testing requirements:** host/kernel unit tests + QEMU stress: N readers/writers, partial reads/writes, close last writer/reader, kill/abort blocked threads, destroy pipe while waiters; x86 SMP >1 and arm64 4 CPUs.
- **Acceptance criteria:** stress tests pass with zero lost wakeups/leaks/deadlocks; `fdtab` pipe plus new stress run on both arch/CI.

**T2.5 SMP stress, locking discipline and work stealing validation.**

- **Objective:** Establish concurrency confidence and safe scheduling scalability.
- **Required changes:** document/assert lock hierarchy; audit lock ordering (especially `g_proc_lock` around network close, scheduler state vs core lock, service/PMM/COW); move callbacks outside locks where needed; add debug lockdep/assertion build option; validate work stealing with stress; extend x86 ABI/stress tests to >1 CPU; test migration, fork/sleep, pipe, channel, cap operations concurrently.
- **Relevant files:** `lock.c`, `sched.c`, `process.c`, `service.c`, `channel.c`, `pmm.c`, `net.c`, tests/tools.
- **Dependencies:** T2.1-T2.4.
- **Expected behavior / security:** no deadlocks/races under concurrent load; scheduler work-stealing safe; lock order documented and checked.
- **Testing requirements:** stress suite on x86 SMP and arm64 4 CPU; sanitizer/lockdep where feasible; run in CI.
- **Acceptance criteria:** stress runs meet time/leak/panic criteria and are part of CI.

**T2.6 Resource exhaustion and cleanup verification.**

- **Objective:** Prove invalid/limited operations fail safely and release all resources.
- **Required changes:** add controllable failure injection and limits tests for caps/nodes/channels/arenas/flows/threads/fds/OFDs/pipes/maps/COW/PMM; assert exact error statuses and refcounts; include fork/pipe failure paths and malformed requests.
- **Relevant files:** tests, host/kernel test hooks (simulation-friendly), docs/testing.
- **Dependencies:** T2.1, T2.4.
- **Expected behavior / security:** resource limits fail closed; no leak/partial object on failure; no panic/use-after-free.
- **Testing requirements:** host + QEMU loops, failure injection for every constructor/rollback, counter deltas; include in CI.
- **Acceptance criteria:** no leaks and deterministic rejection statuses across matrix.

### Phase 3 — Flow Execution Model

**T3.1 Formal Flow lifecycle and Flow Groups.**

- **Objective:** Make Flow lifecycle a first-class state machine with explicit transitions and optional group organization.
- **Required changes:** add `CREATED`, `SUSPENDED`, `TERMINATING`, `TERMINATED` states or formalize existing with distinct pool state; define transition API/permissions/errors; implement suspend/resume/cancel; add Flow Group object/organization without implicit capability grants; update info ABI/docs/tests.
- **Relevant files:** `object.h`, `flow.c`, `sched.c`, `verb.c`, tests/docs.
- **Dependencies:** T2.2, T2.3.
- **Expected behavior / security:** legal transitions enforced; suspend blocks execution/Fuel rules defined; cancel/terminate waits for quiescence; group shutdown deterministic; no capability grant via group.
- **Testing requirements:** host/kernel transition matrix, invalid transition rejection, suspend/resume/cancel with pending waits, group cleanup; both arch.
- **Acceptance criteria:** state machine tests cover all edges; dead Flow never resumed; docs status Implemented/Partial with evidence.

**T3.2 Multi-Thread Flow, Serial/Parallel modes and shared Fuel.**

- **Objective:** Implement genuine Flow-owned Thread sets with serial/parallel execution modes.
- **Required changes:** extend `fflow_t` with Thread set/count/concurrency mode; Thread creation/join/exit semantics; scheduler dispatch multiple Threads per Flow with shared Fuel accounting; cancellation/quiescence waiting for all Threads; fault policy; reconcile/migrate Linux threads into this model or explicitly document separate compatibility mapping; preserve per-Thread context/TLS while capability context stays Flow-owned. Update process/user ABI if Thread handles/operations exposed.
- **Relevant files:** `object.h`, `flow.c`, `sched.c`, `process.c` (Linux threads), `verb.c`, userlib/tests.
- **Dependencies:** T2.2, T2.5, T3.1.
- **Expected behavior / security:** Serial Flow allows at most one concurrent Thread; Parallel Flow allows simultaneous Threads sharing Flow Fuel and capability context, with cancellation waiting for quiescence; Thread fault handling defined; no extra authority from Thread creation.
- **Testing requirements:** host + QEMU tests for serial ordering, parallel concurrency on multiple CPUs, shared Fuel exhaustion/epoch behavior, cancellation/quiescence, thread fault, capability shared context/restrictions; run on x86 SMP and arm64 4 CPU.
- **Acceptance criteria:** Thread/Flow tests pass on both architectures; Linux pthread regression remains green; docs status updated.

### Phase 4 — Userland Infrastructure

**T4.1 User-space init/service manager.**

- **Objective:** Boot into a native supervisor that owns startup policy and service lifecycle.
- **Required changes:** implement native `init` service with capability bundle/policy input, process/service supervision, start/restart/stop, namespace/service discovery coordination, logging/diagnostics; kernel launches init with minimal bootstrap caps and no global root FS by default; tests boot into a service environment.
- **Relevant files:** `src/user/init.c` or new userland init, `process.c`, `service.c`, docs/services, Makefile/initrd.
- **Dependencies:** T1.1, T1.2, T1.6, T2.3.
- **Expected behavior / security:** services start with least privilege; failure/restart does not corrupt kernel; service clients discover only authorized services; init is a normal ring-3 process with explicit caps.
- **Testing requirements:** QEMU boot test with init starting echo/filesystem-like service, kill/restart service, authorization denial, reboot/persistence as applicable.
- **Acceptance criteria:** boot reaches user-space init; service failure/recovery test passes; kernel shell not required for normal startup (may remain as recovery/debug CLI).

**T4.2 User-space filesystem/path service.**

- **Objective:** Move path resolution and namespace policy out of `process.c` into an isolated service returning file capabilities.
- **Required changes:** define FS service IPC contract (namespace lookup/open/stat/exec?); service holds namespace capability and FS backends or delegates; client passes namespace/path/rights and receives object-bound file capability; kernel path helpers become thin compatibility wrappers or removed/restricted; update open/stat/exec/Linux compatibility paths to use service or explicit trusted adapter.
- **Relevant files:** new user service, `process.c` path helpers, `disk.c`/FS interfaces, `file.c` (T1.5), `linux_user.c`, docs/services.
- **Dependencies:** T1.1, T1.5, T4.1.
- **Expected behavior / security:** namespace views enforced by service; path names only resolved by service; rename-safe file caps; core has no global path policy; service crash does not leak/corrupt kernel.
- **Testing requirements:** namespace isolation, permission/rights denial, rename/replace behavior, service failure/recovery, Linux/native path tests.
- **Acceptance criteria:** path resolution no longer in process layer (or only explicitly isolated compat adapter); namespace/file-cap tests pass on both arch.

**T4.3 User-space driver framework and device manager.**

- **Objective:** Establish stable hybrid driver architecture and migrate first non-critical driver.
- **Required changes:** define device object capability type and resource grants (MMIO, IRQ, DMA, device queues, power), kernel device manager registry/discovery, user-space driver host/APIs, IOMMU/SMMU enforcement (x86 VT-d already partial, arm64 SMMU/IOMMU design), driver lifecycle/restart/device reset, fault containment; choose PCnet/input/USB as first candidates; document placement rationale for kernel-critical drivers.
- **Relevant files:** `base.h` (node type/rights), `object.h`, `hal.h`, new `src/drivers/`/user driver host, `src/arch/*` drivers, `iommu.c`/arm64 SMMU, docs/fnka/drivers, tests.
- **Dependencies:** T1.3, T2.1, T4.1, T4.2 (for device service config), platform work T5.3 for arm64.
- **Expected behavior / security:** user driver accesses only granted MMIO/IRQ/DMA; driver crash/restart does not take down kernel or corrupt unrelated DMA; kernel-critical driver set documented/small.
- **Testing requirements:** QEMU driver fault injection/restart, DMA confinement on x86 VT-d and arm64 (SMMU or documented equivalent), device read/write integration tests.
- **Acceptance criteria:** at least one non-critical driver runs in user space with explicit resource caps and recovery test; security/driver docs updated.

**T4.4 IPC service discovery and endpoint improvements.**

- **Objective:** Make IPC a stable primary mechanism for isolated services.
- **Required changes:** endpoint capability types/ownership, request/reply correlation, close/peer-death notification, message ownership/lifetime contract, namespace-scoped service discovery, authorization/audit; update `service.h`/channel APIs/tests. This overlaps T1.6; split implementation if needed.
- **Relevant files:** `channel.c`, `service.c`, `object.h`, `verb.c`, userlib, docs/fnka/concepts/channel.md.
- **Dependencies:** T1.6.
- **Expected behavior / security:** endpoints have independent send/recv/control authority; peer exit observable; no dangling queued caps; discovery scoped.
- **Testing requirements:** endpoint ownership/close/peer-death, namespace discovery, cap transfer authorization, concurrent send/recv/close; host + QEMU.
- **Acceptance criteria:** channel/service contract tests pass; docs mark implemented items with tests.

### Phase 5 — Ecosystem, Compatibility, Portability and Governance

**T5.1 Native ABI/SDK stabilization and native application interfaces.**

- **Objective:** Freeze/version native ABI and provide SDK/docs for native applications.
- **Required changes:** formal syscall/verb versioning, capability ABI spec, stable libc subset, headers/docs/SDK packaging/examples, capability/namespace APIs, app contract; compatibility tests.
- **Relevant files:** `docs/abi.md`, `docs/fnka/kernel/syscall-abi.md`, `src/include/finte/`, `src/user/lib/`, new SDK docs/examples, tests.
- **Dependencies:** T1.*, T3.*.
- **Expected behavior / security:** documented ABI; apps use explicit caps; no undocumented kernel behavior; ABI changes migration notes/tests.
- **Testing requirements:** SDK compile/link tests, ABI contract tests, version compatibility checks.
- **Acceptance criteria:** SDK builds sample app and runs in native/QEMU; ABI spec/versioning published.

**T5.2 Linux compatibility runtime strategy and isolation.**

- **Objective:** Define and enforce the compatibility boundary; decide ARM64 Linux support or explicit scope.
- **Required changes:** separate compatibility syscall surface from core policy via a runtime module/persona; route file/process ops through capability-backed adapters or documented trusted translation; decide ARM64 Linux `svc`/32-bit compat (implement or document unsupported with compile/test guard); document a.out x86-only limits; add compatibility negative tests and fixture coverage.
- **Relevant files:** `src/core/linux_user.c`, `compat_linux.c`, `process.c` x86 loaders/arch ops, `docs/compat.md`, tests/tools.
- **Dependencies:** T1.5, T4.2, T5.1.
- **Expected behavior / security:** compatibility layer does not widen native capability model or pull kernel core into Linux policy; architecture support explicit and tested; a.out RWX confined.
- **Testing requirements:** Linux ABI test matrix on x86; arm64 tests explicitly assert supported/unavailable behavior; compatibility negative/security tests.
- **Acceptance criteria:** compatibility runtime boundary documented/implemented; ARM64 policy reflected in docs/tests; no x86-only code accidentally compiled into arm64 path without guard.

**T5.3 Platform layer, ARM64 discovery and hardware expansion.**

- **Objective:** Establish architecture/platform separation and extend supported hardware toward Raspberry Pi 5 and production PCs.
- **Required changes:** move platform discovery/drivers out of arch dirs into `platform/`/`drivers/`; implement ACPI and/or DTB parsing, GICv3 discovery, PSCI/DTB-derived platform data; remove hardcoded QEMU virt addresses; add platform abstraction contracts and docs; plan/implement SMMU/IOMMU arm64 and physical hardware validation/recovery.
- **Relevant files:** `src/arch/arm64/*`, `src/arch/x86_64/*` platform files, `src/include/finte/` platform interfaces, new platform/driver modules, docs/hardware-validation/boot.
- **Dependencies:** T4.3 (device model), T0.1.
- **Expected behavior / security:** kernel core remains architecture/platform neutral; QEMU x86/arm64 and RPi5 platform support structured; drivers receive bounded resources; hardware validation documented.
- **Testing requirements:** QEMU x86/arm64 UEFI/direct; arm64 DTB/ACPI tests; physical hardware checklist per docs/hardware-validation; regression suite both arch.
- **Acceptance criteria:** platform boundaries documented and code moved incrementally without regressions; arm64 discovery works from ACPI/DTB; RPi5 validation plan/tests executed where hardware available.

**T5.4 Governance completion and CI regression gates.**

- **Objective:** Complete the governance deliverables from the strategy and enforce them in CI.
- **Required changes:** ADRs (Flow, capability security, hybrid driver, namespace/FS service, compatibility runtime), kernel coding standards, capability ABI spec, syscall ABI spec, driver/memory docs, release engineering procedure; CI gates for unit/kernel/ABI/integration/negative/stress tests, docs consistency/status matrix, optional sanitizer/lockdep.
- **Relevant files:** `docs/decisions/`, `docs/architecture/`, `docs/development/`, `docs/fnka/`, `.github/workflows/`, `Makefile` test targets.
- **Dependencies:** T0.1, all prior phases.
- **Expected behavior / security:** documented decisions/constraints; repeatable CI prevents regressions; no unverified claims.
- **Testing requirements:** CI run matrix includes all supported platforms and the required five test layers; documentation check passes.
- **Acceptance criteria:** governance docs exist and are referenced from README; CI regression suite green; status matrix matches tests.

### Migration and compatibility costs

- **Namespace objects and least-privilege startup (T1.1/T1.2):** Existing native utilities, the user-space shell, and Linux fixtures assume access to `/` and console fds. Introducing explicit startup bundles will require a bootstrap init/launcher adapter, updating tests/apps to request or drop caps, and a temporary compatibility policy for Linux bootstrap. This is a deliberate compatibility break and must include migration notes; doing it before freezing the native ABI is cheaper than retrofitting later.
- **Resource-bound file capabilities (T1.5):** Requires filesystem backends to expose stable file identities/open handles (lfc1/ext4/NTFS/FAT differ in metadata and rename semantics) and changes open/stat/mmap behavior. Roll out per-filesystem behind a common file-object interface with tests for rename/unlink/replace; keep path only as resolution input at open time.
- **Capability masks/transfer/revocation (T1.3/T1.4):** Tightening channel attachment and ambient paths (console/kill/swap/dynsvc) may break existing native apps and Linux compatibility expectations. Because the native ABI is explicitly experimental (`0.0.x`), version the changes and update `docs/abi.md`; provide transitional privileged bootstrap only where boot/recovery requires it, not as a default for ordinary apps.
- **User-space filesystem/init service (T4.1/T4.2):** Moving path resolution out of `process.c` changes boot dependency order (init and FS service must start before ordinary apps) and requires a fallback/recovery path if the FS service crashes. Stage it with the service manager first and a kernel compatibility adapter behind an explicit capability/trusted boundary, then remove the adapter after tests pass on both architectures.
- **Flow multi-Thread/parallel semantics (T3.2):** Changes scheduler/Flow ownership, cancellation, and Linux `clone` mapping; existing single-thread tests must keep passing in Serial mode, and Linux pthread compatibility must be covered during the transition. Avoid exposing half-defined per-Thread capabilities.
- **Hybrid drivers and ARM64 platform expansion (T4.3/T5.3):** Moving ordinary drivers to user space requires platform discovery, MMIO/IRQ/DMA caps, IOMMU/SMMU, and driver recovery; boot-critical storage/console must remain kernel-resident until recovery/service infrastructure is proven. ARM64 Linux `svc`/32-bit compatibility is a large separate cost; explicitly scoping it out (while documenting the limitation) is a valid decision, whereas claiming parity without tests is not.
- **Documentation migration (T0.1/T5.4):** Existing `docs/fnka` contracts and README are widely linked; reconcile status labels and architecture notes in place rather than silently replacing them, and add CI checks so old claims do not recur.

---

## Appendix A — Stage A Repository Audit Notes

### A.1 Source inventory highlights

- Core C/headers: ~31k lines across `src/core`, `src/include`, architecture backends; `process.c` (6,533 lines) and `linux_user.c` (2,059 lines) are the largest policy-heavy cores; filesystem/network implementation adds ~7k lines.
- Build: single `Makefile` with host, x86_64 kernel/image/UEFI, arm64 kernel/UEFI, native user library/apps, QEMU test scripts under `tools/`.
- Host tests: `src/tests/test_main.c` 25 named tests; kernel self-check `src/core/selftest.c` 6 sections/147 checks; ABI/integration programs under `src/user/` and `tools/musl_*`/`tools/aout_*`.
- Existing documentation: `docs/fnka/` (concept/kernel/driver/architecture/security contracts), `docs/architecture.md`, `docs/abi.md`, `docs/compat.md`, `docs/userlib.md`, `docs/services.md`, `docs/disk.md`, `docs/bootloader.md`, `docs/building.md`, `docs/performance.md`, `docs/UPDATE.md`, `README.md`.

### A.2 Build/test commands discovered (not all rerun this audit)

Host/selfcheck: `make test`, `./build/finte selfcheck`. Kernel/user suites in `Makefile`: `make abi-test`, `make usersh-test`, `make aout-test`, `make linux-test`, `make qemu-test`, `make qemu-uefi-test`, `make arm64-test`, `make arm64-uefi-test`, `make arm64-disk-test`, `make arm64-uefi-disk-test`, plus disk/network/account/recovery/update/IOMMU/NVMe/xHCI tests. CI in `.github/workflows/build.yml` invokes these targets on Ubuntu and runs `build\finte.exe test` on Windows.

### A.3 Executed verification evidence

```text
$ make test
  25 passed, 0 failed

$ ./build/finte selfcheck
[post] self-check PASS: 6 sections, 147 checks
  result     OK (6 sections, 147 checks, 0 failures)
```

These commands were run against the baseline `e3bb19b` in this audit. No source/config/build files were modified for this assessment; only documentation artifacts (this report, three ADRs, coding standards, and release-engineering baseline) are new.

---

## Appendix B — Stage B Detailed Gap Catalogue

Each finding gives source, current behavior, architectural concern, severity, consequence, recommendation, and classification. Findings are also referenced in §§3-10.

### B.1 Confirmed defects

**B-01 Namespace is only a marker (Critical).**
- **Sources:** `src/core/object.c:297-301`, `src/core/process.c:2076-2091`, `2094-2188`, `950-998`, `src/core/disk.c:654-860`.
- **Current behavior:** `finte_namespace_create(name)` ignores `name`, returns a type-only node with index 0; `proc_namespace_allowed` only checks type and rights; all path operations resolve global initrd/mount root.
- **Concern:** Namespace does not define a resource view or isolation boundary; violates Priority One and capability authority semantics.
- **Technical consequence:** cannot isolate services/apps to subtrees or mounts; namespace cap gives all-or-nothing global FS authority; path-based authority bypasses capability binding.
- **Recommended solution:** implement namespace object with owned view/mount/root state, refcount/lifecycle/release ops, child creation derivation, path resolution through namespace cap; tests with disjoint views.
- **Classification:** Confirmed defect / architectural requirement.

**B-02 Unconditional root namespace + broad inheritance (High).**
- **Sources:** `src/core/process.c:332-351`, `6086-6103`, `314-329`, `5429-5526`; `src/user/sh.c:159-236`.
- **Current behavior:** all usermode processes get fresh namespace node with READ|WRITE; fork clones all caps; exec preserves Flow; shell passes full table to apps; native libc has no drop.
- **Concern:** violates least-privilege process initialization and explicit startup authorization policies for system services/shell/apps/admin/drivers.
- **Consequence:** ordinary native/Linux app can read/write any file in global root; compromised child retains root namespace and other caps.
- **Recommended:** role/startup bundles, explicit cap install/remove, shell drops unneeded caps, drop syscall/API, policy tests per role.
- **Classification:** Confirmed defect.

**B-03 File capabilities are path-bound (High).**
- **Sources:** `src/core/file.c:15-76`, `88-191`; `src/core/process.c:2094-2188`, `2390-2443`.
- **Current behavior:** file node stores `path` and every read/write/stat resolves path via `finte_disk_*`.
- **Concern:** capability is not bound to a real resource object; TOCTOU/rename/replace semantics; path resolution remains inside core.
- **Consequence:** file authority can be retargeted by filesystem mutations; open descriptor does not guarantee same object.
- **Recommended:** bind file handle to inode/object identity or FS service handle; resolve only at open; tests for rename/replace/unlink.
- **Classification:** Confirmed defect.

**B-04 Ambient/unauthorized syscall paths (High).**
- **Sources:** console `process.c:1935-1951`, `2503-2567`, `2655-2664`, `5112-5128`; kill `process.c:4700-4731`, `linux_user.c:1185-1204`, `2023-2028`; swap `process.c:4624-4667`; dynsvc `process.c:5078-5091`; service `service.c`, `process.c:5093-5110`.
- **Current behavior:** console fds automatically installed, console write/read bypass capabilities; kill no authorization; swapon arbitrary path; dynsvc global initrd name; service global.
- **Concern:** capabilities are not consistently applied across resources/operations; ambient authority remains.
- **Consequence:** any process can write console, signal/kill any PID, configure swap, load initrd shared object by name; violates default deny/least authority.
- **Recommended:** remove ambient defaults and gate each operation by explicit capability/session policy; audit syscall table.
- **Classification:** Confirmed defects (multiple).

**B-05 Capability transfer/revocation incomplete (High).**
- **Sources:** `src/core/channel.c:52-60`, `78-84`; `src/core/verb.c:66-115`; `src/core/cap.c:88-147`; `docs/fnka/concepts/capability.md:249-295`.
- **Current behavior:** channel attachments require only sender possession; no transfer/derive right or per-object mask; drop only local entry; no revoke/domain; in-flight ops continue; lazy stale clear.
- **Concern:** authority delegation uncontrolled, no response to compromise, ambiguous derivation/lifetime.
- **Consequence:** any cap (namespace/file/service/flow) can be shared over any SEND channel; revocation impossible; compromised service can retain/forward authority.
- **Recommended:** central per-object rights masks; transfer/derive rights; individual revocation/domains; define in-flight semantics; tests.
- **Classification:** Confirmed defect/architectural gap.

**B-06 Compatibility boundary diverges from capabilities (High).**
- **Sources:** `src/core/linux_user.c` (entire), `src/core/process.c:2146-2157`, `src/core/compat_linux.c`; `docs/services.md` current-boundary note.
- **Current behavior:** Linux ring3 surface uses `fproc` fd table and UID/GID checks in process layer; separate capability-flow compat persona also exists; all get root namespace.
- **Concern:** two compatibility models and a parallel security model weaken capability consistency and portability.
- **Consequence:** native capability guarantees do not hold uniformly for Linux apps; core holds Linux policy; arm64 lacks Linux svc path.
- **Recommended:** declare compatibility runtime contract; isolate/route file/process authority through capability-backed service/adapters; decide arm64 support explicitly; update docs/tests.
- **Classification:** Confirmed architectural/security gap.

**B-07 Service lifecycle/reachability defects (Medium/High).**
- **Sources:** `src/core/service.c:7-147`, `src/core/process.c:3904`, `src/core/flow.c:355-406`, `src/core/channel.c:168-198`.
- **Current behavior:** global 32-entry name registry; cleanup only on `finte_proc_destroy`; provider Flow exit does not remove service; channel close global; no peer death; no namespace scoping.
- **Concern:** resource/service lifecycle not tied to owner death; global naming has no isolation.
- **Consequence:** unreaped dead provider still discoverable; clients get stale/closed endpoints; cross-service name arguments.
- **Recommended:** namespace-scoped registry, provider death/close cleanup, endpoint ownership/notifications, supervision; test exit-before-reap and isolation.
- **Classification:** Confirmed defect.

**B-08 Process exit/reap/orphan defects (High).**
- **Sources:** `src/core/flow.c:355-406`, `src/core/process.c:3876-3981`, `3876-3900`, `5579-5646`.
- **Current behavior:** Flow exit drops caps/space only; fds/maps/services/process record released at reap; parent destroy detaches/aborts live children with no new owner; waitpid uses flow wait primitive with F-03 bug and no signal interruption.
- **Concern:** lifecycle ownership ambiguous; zombies pin resources; orphan children leak.
- **Consequence:** availability/resource leaks, stale services, blocked pipes/files; potential list corruption.
- **Recommended:** split exit/reap; release descriptors/maps/services on exit; reparent/orphan policy (init/reaper); tests.
- **Classification:** Confirmed defect.

**B-09 Flow waiter cleanup bug (High).**
- **Sources:** `src/core/flow.c:271-298`, `388-398`; `src/core/sched.c:288-320`; `src/core/process.c:5588-5608`.
- **Current behavior:** waiter stays in target->waiters on external wake; waitpid loop doesn't check interrupt.
- **Concern:** wait list ownership/lifetime; use-after-free/list corruption after unrelated wake + target exit.
- **Consequence:** panic/list corruption/hang under signal/kill/abort around wait.
- **Recommended:** dedicated wait node/queue API, remove on all exits; cancellation-aware waitpid; tests.
- **Classification:** Confirmed defect.

**B-10 Channel release leaves waiters (Medium).**
- **Sources:** `src/core/channel.c:13-31`, `106-111` (`object.c`).
- **Current behavior:** release clears queue/caps, not `wait_send/wait_recv`; `release_channel` marks in_use=0.
- **Concern:** waiter lifetime not tied to channel destruction; node/channel reuse race.
- **Consequence:** dangling wait pointers/wake of freed thread in teardown/revocation scenarios.
- **Recommended:** clean/wake/abort all waiters in release/destroy under correct lock; generation/refcount verification; test destroy with waiters.
- **Classification:** Confirmed defect (edge path).

**B-11 `finte_reset` incomplete lifecycle reset (Medium).**
- **Sources:** `src/core/object.c:32-56`; `src/core/object.c:353-382`.
- **Current behavior:** release threads/arenas then zero core; does not drop caps/unref nodes/channels queued refs/file handles; stats unsynchronized.
- **Concern:** test/reset path violates lifecycle; may mask leaks and corrupt ref reasoning.
- **Consequence:** leaks/lost refs if reset runs with live objects; invalidates lifecycle tests.
- **Recommended:** complete teardown with assertions; leak checks; synchronized stats.
- **Classification:** Confirmed risk.

**B-12 Fixed pool/rollback lifecycle (Medium).**
- **Sources:** `base.h:38-67`, `process.h:34-45`, `process.c` AS/COW/fd/pipe/process, `object.c` pools.
- **Current behavior:** hard-coded fixed limits, many partial allocation/rollback paths; no systematic failure injection.
- **Concern:** resource exhaustion and concurrent destruction correctness unverified.
- **Consequence:** leaks/stuck resources under pressure; hard-coded limits may surprise services.
- **Recommended:** lifecycle framework + failure injection; audit rollback; document limits; tests.
- **Classification:** Confirmed technical risk.

**B-13 Flow model incomplete (High architectural).**
- **Sources:** `object.h:85-136`, `flow.c`, `sched.c`, `process.c:3773-3853`.
- **Current behavior:** one Thread per Flow, state mirror, no suspend/parallel/Flow Group; Linux clone creates separate Flow sharing fproc; created Flow state FREE vs Thread CREATED; `finte_flow_alive` false for created unstarted Flow.
- **Concern:** Flow not genuine first-class multi-Thread abstraction; state model ambiguous.
- **Consequence:** can't implement parallel services/cancellation/Fuel sharing; inconsistent lifecycle/identity.
- **Recommended:** formal state machine, Thread sets, serial/parallel modes, shared Fuel/cancel, reconcile Linux threads; tests/docs.
- **Classification:** Confirmed partial / architectural gap.

**B-14 Hybrid driver/userland service gap (High architectural).**
- **Sources:** `base.h:156-165`, `src/arch/x86_64/{blk.c,pcnet.c,xhci.c,iommu.c,input.c,shell.c}`, `src/arch/arm64/virtio_blk.c`, `src/core/net.c`, `src/core/disk.c`, `src/user/init.c`, `src/core/service.c`.
- **Current behavior:** all drivers/network protocols/disk/filesystems kernel-resident; no device node/capability type, no MMIO/IRQ/DMA grants, no driver manager/recovery; userland only shell/libc/utilities/examples; no service manager/user FS.
- **Concern:** violates hybrid driver target and userland service architecture; TCB large; crash containment absent.
- **Consequence:** driver/service faults affect kernel; cannot isolate or restart ordinary drivers/services; DMA only partially constrained (x86 VT-d selected devices, no arm64 IOMMU).
- **Recommended:** platform/driver framework, user init/service manager, user FS service, driver resource caps, IOMMU/SMMU and recovery plan; migrate non-critical drivers incrementally.
- **Classification:** Confirmed missing (phase roadmap).

**B-15 x86/ARM64 boundary leakage and platform assumptions (High architectural).**
- **Sources:** `src/core/process.c:1004-1240`, `3324-3370`, `3773-3853`, `src/core/linux_user.c`, `src/arch/arm64/mmu.c:10-14`, `src/arch/arm64/kmain_arm64.c`, `src/arch/arm64/gic.c`, docs/compat.
- **Current behavior:** x86 loaders/low constants/hardcoded "x86_64" string in shared process core; Linux x86 surface only; arm64 lacks Linux svc/32-bit compat, shell, ACPI/DTB/GICv3/SMMU, hardcoded QEMU virt; platform drivers mixed with arch; docs partly stale.
- **Concern:** architecture-independent core isn't fully architecture-neutral; feature parity/claims inconsistent; platform layer missing.
- **Consequence:** portability bugs when adding arm64 platforms; accidental x86 assumptions; cannot validate RPi5/physical arm64.
- **Recommended:** arch compat ops interface/gating, platform/driver directory boundaries, ACPI/DTB/GICv3/SMMU work, explicit support matrix/docs; tests.
- **Classification:** Confirmed architectural/portability gap.

**B-16 Test coverage/negative/stress gaps (High).**
- **Sources:** `src/tests/test_main.c:1090-1114`, `src/core/selftest.c:494-499`, `src/user/*`, `tools/qemu_abi_test.sh` (`-smp 1`), `tools/qemu_*`, `.github/workflows/build.yml`.
- **Current behavior:** strong happy-path/unit/integration; missing fork-failure injection, malformed native ELF headers, multi-reader/writer pipe stress, concurrent destruction/cap ops, resource exhaustion; x86 ABI single CPU.
- **Concern:** invalid operations/concurrency requirements not demonstrably verified; regressions likely during Phase 1/2 changes.
- **Consequence:** latent defects in wait/lifecycle/locking/namespace survive basic tests.
- **Recommended:** implement five-layer test plan including negative matrix/stress/CI sanitizer/lockdep/cross-arch contract.
- **Classification:** Confirmed gap.

**B-17 Documentation/governance drift (Medium).**
- **Sources:** `docs/fnka/security/security-model.md:43-51,106-122`, `docs/fnka/drivers/driver-model.md:25-40,150-162`, `docs/architecture.md` (old native ABI table/limits), `README.md`, `docs/fnka/README.md`.
- **Current behavior:** contracts claim x86-only ring3/no IOMMU/no signed boot/no USB stack/no user feature yet repo implements arm64 EL0, x86 VT-d, signed updates, xHCI; README/docs status spread across 800+ lines; no ADR/coding standards/release docs in recommended structure.
- **Concern:** normative docs disagree with code, making decisions and status unreliable.
- **Consequence:** reviewers/users/agents may implement to stale assumptions; security status misrepresented.
- **Recommended:** T0.1 doc reconciliation, ADRs, standards, CI doc checks.
- **Classification:** Confirmed governance debt.

### B.2 Potential risks / items requiring further investigation

- **B-18 Shared OFD/blocking wait lifetime (Medium):** `ofd_unref` can release shared OFD while another Linux thread blocked/using raw `ofd` pointer; hold refs across blocking operations or version objects; stress test. (`process.c:1837-1879`, `2584-2647`, `3773-3853`.)
- **B-19 Pipe id ABA/close race (Medium):** global `g_pipes[16]`, `uint8_t pipe_id`, zeroing on close; pipe may be reused while woken waiter still resolving id; object/generation lifecycle needed. (`process.c:1558-1713`, `2584-2730`.)
- **B-20 Lock-order/deadlock potential (Medium):** callbacks under locks (e.g., network close inside `g_proc_lock`, `ofd_unref` `process.c:1845-1873`), multiple locks without documented order; add lockdep/stress.
- **B-21 `finte_flow_wait_scheduled` early return state leak (Low):** `flow.c:221-236`; ensure states always cleared or assert scheduler context.
- **B-22 Console polling/global input concurrency (Medium):** global `g_console_line`, 1 ms poll loops, no per-terminal/process isolation; event-driven console/standalone tty service needed. (`process.c:1574-1576`, `2503-2567`).
- **B-23 Syscall handler lock assumptions (Medium):** user syscalls in `finte_proc_syscall` call process helpers with `g_proc_lock`/`g_core_lock` interleavings; many direct handlers duplicate `finte_syscall` logic; audit for races and uniform validation. (`process.c:5042-5390`, x86 `usermode.c:160`, arm64 `gic.c:152`.)
- **B-24 Fixed mapping/page budget mismatch (Low):** `FPROC_MAX_PAGES=512` vs `FPROC_MAX_MAPS=16 * FPROC_MAX_MAP_PAGES=64` plus stacks/page tables; document/test bounds; failure behavior. (`process.h:34-45`).
- **B-25 Kernel/driver DMA isolation scope (Medium):** x86 VT-d only selected devices; passthrough for unprotected; arm64 no IOMMU; investigate coverage and plan SMMU/arm64. (`src/arch/x86_64/iommu.c`, README limits).
- **B-26 `pmm_reserve` alloc/used accounting edge (Low):** reserved range over an allocated page clears alloc bit without incrementing free appropriately; inspect invariant under concurrent reserve/alloc; add tests. (`pmm.c:161-195`).
- **B-27 `finte_get_stats`/counter reads outside locks (Low):** diagnostic reads on SMP; use atomic/snapshot lock. (`object.c:353-382`.)

---

## Appendix C — Stage C Dependency Map and Sequencing

```text
T0.1 docs/ADRs/standards
   |
   +--> T1.1 real Namespace objects --------------------------------+
   |        |                                                       |
   |        +--> T1.2 least-privilege startup/drop                  |
   |        |                                                       |
   |        +--> T1.3 capability masks/ambient closure              |
   |        |        |                                              |
   |        |        +--> T1.4 transfer/revoke semantics             |
   |        |        |                                              |
   |        |        +--> T1.5 resource-bound file capabilities     |
   |        |        |        |                                      |
   |        |        |        +--> T4.2 user-space FS service ------+--> T4.1 init/service manager
   |        |        |                                              |
   |        |        +--> T1.6 service/endpoint authority -----------+
   |        |                                                       |
   +--------+--> T2.1 lifecycle framework --------------------------+
                     |                                               |
                     +--> T2.2 wait-queue/flow-wait fixes            |
                     +--> T2.3 exit/reap/orphan fixes                |
                     +--> T2.4 pipe object/concurrency stress         |
                     +--> T2.5 SMP/lock stress                       |
                     +--> T2.6 exhaustion/rollback tests             |
                     |
                     +--> T3.1 Flow state/Flow Group                 |
                              |
                              +--> T3.2 Multi-Thread/Parallel Flow --+
                                                                   |
T4.1 init + T4.2 FS + T1.6 IPC ------------------------------------+--> T4.3 device/driver framework
                                                                   |        |
T5.2 Linux runtime policy/isolation --------------------------------        +--> T5.3 platform/ARM64
T5.1 native ABI/SDK (after T1/T3/T4) --------------------------------------+--> T5.4 governance/CI gates
```

Recommended landing order (small independently verifiable increments):

1. **Sprint 1:** T0.1; T1.1; T1.2; T2.2 (waiter fixes); T2.3 (exit/reap/orphan); add regression tests for B-07/B-08/B-09/B-10 first.
2. **Sprint 2:** T1.3; T1.4; T1.5; T2.1 (lifecycle framework), T2.4 (pipes), T2.6 (exhaustion tests).
3. **Sprint 3:** T1.6; T2.5 (SMP/lock stress); T3.1; T3.2.
4. **Sprint 4:** T4.1; T4.2; T4.4; T5.1 ABI/SDK.
5. **Sprint 5:** T4.3 driver framework + T5.2 compatibility policy + T5.3 platform/ARM64; T5.4 governance/CI completion.

Do not mark a task complete until its acceptance tests pass on the named architecture/platform and `docs/fnka` status matrix is updated.

---

## Appendix D — Verified Baseline and Documentation Drift Details

### D.1 Executed commands and output

Executed in this audit:

```text
make test:
[ ok ] native demo
[ ok ] ANSI SGR parser
[ ok ] status text
[ ok ] boot protocol
[ ok ] physical memory manager
[ ok ] PMM churn and fragmentation
[ ok ] process address spaces
[ ok ] network packet parsing
[ ok ] formatter

  25 passed, 0 failed

./build/finte selfcheck:
[post] linux persona: ok (19 checks, 0 failures)
[post] self-check PASS: 6 sections, 147 checks
  result     OK (6 sections, 147 checks, 0 failures)
```

Existing repository targets/tests observed in source (not re-executed in this audit; to be used by CI/implementation validation): `make abi-test`, `make usersh-test`, `make aout-test`, `make linux-test`, `make qemu-test`, `make qemu-uefi-test`, `make arm64-test`, `make arm64-uefi-test`, `make arm64-disk-test`, `make arm64-uefi-disk-test`, `make account-test`, disk/journal/capacity/FAT/NTFS tests, net/net-iommu, recovery, update, iommu, install, nvme, xhci. Do not treat these as freshly verified until executed again after implementation changes.

### D.2 Documentation inconsistencies found

1. **`docs/fnka/security/security-model.md`** (lines 43-51, 106-122) says ring 3 is x86-only, there is no IOMMU/DMA isolation, no signed boot/Secure Boot, no native USB-HID, and "No network stack yet" — contradicted by `src/arch/arm64/gic.c`/`src/arch/arm64/process.c` EL0 support, `src/arch/x86_64/iommu.c`, `src/uefi/update_sig.c`, `src/arch/x86_64/xhci.c`, and `src/core/net.c`.
2. **`docs/fnka/drivers/driver-model.md`** (lines 25-40, 150-162) says no IOMMU, no native USB stack; current tree has x86 VT-d (`src/arch/x86_64/iommu.c`) and xHCI storage/HID while still lacking a user-space driver framework; the real remaining gap should be phrased precisely.
3. **`docs/architecture.md`** contains older statements/table for native ring-3 syscalls (e.g., says a general user ABI still needs per-flow address spaces/copy-in/out, lists older syscall set) while `src/core/process.c`/`process.h`/`docs/userlib.md` now implement dynamic fd tables, mmap/mincore/swap, signals, fork/exec, pipes, service registry, and more; update or link to current contract docs.
4. **`docs/fnka/README.md`** status matrix says `Security model Partial — DMA isolation...`, `Driver framework Partial — in-kernel block/filesystem code`, etc.; it should reflect the actual VT-d/IOMMU scope, arm64 EL0/native ABI, current compatibility split, and doc/ADR status. It already correctly flags work stealing disabled, flow single-thread, native ABI not frozen, arm64 platform gaps.
5. **README** is extensive and mostly current, but combines historical/feature narrative with current limits; ensure each "Works now" claim is tied to a repeatable target/architecture (especially arm64 vs x86 and Linux/musl coverage).

### D.3 Governance artifacts added in this assessment

The following documentation artifacts were created as the initial governance baseline (no source, build, or configuration files were changed):

- `docs/decisions/ADR-001-flow-abstraction.md` — selected Flow/Thread split, serial/parallel semantics, and alternatives.
- `docs/decisions/ADR-002-capability-security.md` — capability representation, rights/masks, transfer/dup/revoke semantics, namespace/file binding, service authority.
- `docs/decisions/ADR-003-hybrid-driver-model.md` — kernel vs user driver placement, resource-grant contract, IOMMU/DMA/failure boundaries.
- `docs/development/coding-standards.md` — authority, ownership/lifecycle, synchronization, architecture-boundary, error/ABI, and test/documentation rules.
- `docs/development/release-engineering.md` — versioning/ABI checklist, change acceptance gates, CI/artifacts, signing/update/recovery, release-note rules.

Remaining governance work in T0.1/T5.4: reconcile stale existing docs (`docs/fnka/security/security-model.md`, `docs/fnka/drivers/driver-model.md`, `docs/architecture.md`, README status claims), add ADRs for namespace/FS service, compatibility runtime isolation, and SMP/locking as decisions are finalized, and add CI/documentation consistency checks.

---

## Appendix E — Conclusion and Recommended First Actions

Finte's core abstractions and test foundation are worth preserving: generation handles, capability-indexed authority, finite Fuel scheduling, fixed-size messaging, and the shared process core are coherent starting points. The project should now reject feature accretion that weakens those guarantees. In the immediate next implementation cycle:

1. **Fix the confirmed lifecycle defects first** (F-03 flow waiters; B-08 exit/reap/orphan; B-07 service cleanup; B-10 channel release; pipe/OFD lifetime) with regression tests.
2. **Turn Namespace into a real resource-bound object** and **remove unconditional root namespace grants** from ordinary process startup; add explicit startup policies and capability-drop APIs.
3. **Close capability bypasses**: bind file caps to object identity, gate console/signals/swap/dynsvc/services, enforce transfer/revoke rules and per-object masks.
4. **Expand tests adversarially** (negative matrix, failure injection, SMP/stress, malformed ELF, concurrent destruction) and add CI gates.
5. **Only then** proceed to Flow multi-thread/parallel semantics, user-space init/FS/driver services, and platform/ARM64 expansion, following the staged plan in §12.

This document is the Stage D final report and actionable development plan requested by the roadmap; no source, build, or configuration files were modified during the assessment.
