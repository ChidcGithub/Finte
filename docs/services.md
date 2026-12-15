# Native capabilities, services and paths

Finte's core exposes objects and capabilities, not paths or ambient authority.
The native user ABI keeps that boundary: every Thread owns a private 32-slot
capability table (new Threads copy their creator's table), a process has a
per-process descriptor table, and capabilities are installed explicitly. Paths
are a convenience policy implemented by a helper layer, not a permission
model.

## Who does what

| Layer | Responsibility |
| --- | --- |
| Core object table | Assigns generation-checked `fhandle_t` capabilities and refcounts nodes. It has no path lookup. |
| Thread capability table | Each Thread owns a private 32-slot table (copied from its creator at Thread creation/fork) holding capabilities for that Thread: channels, arenas, flows, namespace roots and service endpoints. `finte_cap_check()` enforces node type, rights, and Thread restrictions; drops/installs are local to the Thread. |
| Descriptor table | Holds open-file descriptions. Duplicate/forked descriptors share an open-file description, and `exec` drops descriptors marked `FD_CLOEXEC`. |
| FS-service bridge (`fd_open` / path stat / exec loader) | Routes runtime path open/stat/exec through the calling Thread's bound user-space FS-service endpoints (or fails closed if unbound/stale). The service performs normalization/rights/credential checks and returns object-bound file capabilities or ELF image data; only kernel launch bootstrap reads the initial image/service directly from initrd. |
| User-space shell and apps | Ordinary ring-3 programs (`sh.elf`, `wc.elf`, `ucat.elf`, ...) that use descriptors and inherited capabilities. They are not kernel shell commands. |

## Path resolution and capability flow

`open("/some/file", O_RDONLY)` on the native ABI follows this path:

1. **Capability gate.** The launcher installs a per-launch FS-service binding
   (request/reply endpoint caps at reserved slots 30/31) and grants the role's
   namespace capability in the launched Flow's primary Thread; callers can
   also bind explicitly with `FS_BIND`. A Thread with no bound FS endpoints (or
   whose bound caps were dropped/stale) cannot use runtime path helpers. The
   binding is Thread-local: it is copied by Thread creation/fork and preserved
   by exec. Both endpoints and namespace grants are ordinary capabilities in
   the Thread's private table, explicitly droppable, not ambient privileges.
2. **Service name resolution.** The bound FS service normalizes the virtual
   path in ring 3, rejects `..` escapes, resolves through its namespace
   mount table (`FS_RESOLVE`) and checks capability plus per-mount
   `READ`/`WRITE` ceilings. Different namespace objects/mount tables can
   expose disjoint roots. The core itself does not interpret paths.
3. **Access check.** For `open`/create on a mounted disk or ramfs, the service
   calls `FS_OPEN_CRED` (247) with the client's `euid`/`egid` so
   owner/group/other mode bits are checked on the resolved real path; initrd
   entries are immutable capability-gated objects.
4. **Capability acquisition.** The service obtains a `FINTE_NODE_FILE` handle
   and sends it over the request's private reply endpoint capability. The
   kernel binds it to the process's open-file description; file handles follow
   renames and fail on unlink rather than retargeting a new file at the old
   name. `fd_stat` reads object metadata from the file handle.

**Program loading** follows the same gate: runtime `exec_args()`, `SYS_EXEC`,
Linux `execve`, `uselib` and `dynsvc` require a bound FS-service endpoint pair
and read the image through the service. (Only initial process creation and
spawning the per-launch FS service itself use the kernel initrd bootstrap
loader.) The image is loaded into a fresh address space (W^X for native ELF;
the restricted compatibility space for a.out), and the process keeps its
existing Flow and capabilities across exec.

Path-based calls remain a convenience interface. They are not the default
authority mechanism for new kernel operations: a new resource operation should
take a capability handle and check rights with `finte_cap_check()`. Process
creation and the user-space shell hand out capabilities explicitly; no new
capability is synthesized by a path lookup.

**Startup policies and current boundary:** `finte_usermode_run_role()` assigns
an explicit role: ordinary native apps receive a read-only root namespace/view,
the native shell receives read/write root, administrative/test launchers can
add `FINTE_R_CONTROL`, and the Linux compatibility runtime has its own explicit
policy. The launcher starts a per-launch ring-3 `fs_svc` with the role's view
and installs its client endpoints at reserved slots 30/31; the kernel-created
`init` role view is read-only root plus writable `/tmp`. Launcher-created
processes also receive a console capability (read/write) and can
narrow/drop capabilities through native syscalls 34/35. Bound FS-service
endpoint caps are explicit authority: forked children inherit them, and
masking a namespace capability does not narrow the service's own view. Kernel
launcher services drop inherited bridge caps after exec when they need no path
authority. Kernel-created demo/test flows (`finte_proc_create`) receive no
namespace/service binding unless explicitly granted and fail closed on path
calls. Capability attachments over channels require `FINTE_R_GRANT` on the
attached capability.

Namespace views can be composed from bounded mount tables (up to 12 mounts):
each mount maps a canonical virtual mount point to a real backend root with a
per-mount `READ`/`WRITE` ceiling. `NS_COMPOSE` (258) derives a new namespace
capability from source namespace caps held by the caller; it flattens existing
source views under the requested virtual prefix, intersects rights with the
source cap/mount ceilings, rejects duplicate virtual mount points and returns
the union of derived rights (creators cannot gain rights they did not already
hold). `FS_RESOLVE` (257) resolves a canonical virtual path through the longest
matching mount prefix and checks the requested mount rights; mount-aware
`FS_OPEN`/`FS_STAT`/`FS_RENAME`/`FS_UNLINK` containment uses the longest
matching real target root and refuses mount-root targets.

`src/core/pathsvc.c` is narrowed to low-level FS-service primitives
(`FS_OPEN`/`FS_OPEN_CRED`/`FS_STAT`/`FS_RESOLVE`/rename/unlink/namespace
helpers) and the kernel bridge; runtime legacy path resolution is no longer
performed in the kernel. Callers can explicitly bind a user-space FS service
with `FS_BIND` (259): the Flow stores the validated request/reply endpoint cap
indices, inherited across fork/exec. The kernel launcher installs equivalent
capacities at slots 30/31 for each launched Flow's role view; every runtime
native `open`/path `stat`/`exec`/`exec_args`/`dynsvc` and Linux
`openat`/`stat`/`execve`/`uselib` routes path open/stat and ELF image reads
through the bound service using chunked 32-byte channel packets (bounded
96-byte paths), reply tags and object-bound file capabilities. Each request
attaches a private reply endpoint capability, so concurrent bound flows do not
consume one shared reply queue; `IPC_RECV_CAP` (213) has an additive extended
form (`IPC_CAP_MSG`) to receive message data and the attached endpoint cap
together. `FS_OPEN_CRED` (247) preserves client uid/gid permission checks on
resolved real paths. Unbound or stale-bound runtime path calls fail closed.
Direct initrd image loading is limited to the kernel launch bootstrap (initial
process image and the FS service itself). Open file capabilities are passable
over IPC; legacy open-file descriptions remain process-local. The core stays
path-free.

## User-space driver host and device manager

The kernel device manager (`src/core/device.c`, `src/include/finte/device.h`)
discovers an allowlist of non-critical devices and represents each as a
`FINTE_NODE_DEVICE` object with a bounded resource-right mask:

- `FINTE_R_MMIO` — map the device's BAR/window into the driver process;
- `FINTE_R_IRQ` — bind/acknowledge the device IRQ line;
- `FINTE_R_DMA` — allocate a pinned DMA buffer window;
- `FINTE_R_QUEUE` — allocate a pinned device queue page;
- `FINTE_R_RESET` — reset/quiesce the device;
- `FINTE_R_POWER` — reserved for power management.

A `FINTE_NODE_DEVMGR` device-manager capability is installed as init's explicit
cap 2 (CONTROL|GRANT) alongside the read-only namespace and write-only console.
Normal services drop it; a policy `driver <service> <device> <program>
<limit>` line passes it to the user-space driver host. The host claims a
device with an explicit rights subset and receives only that subset in its
device capability; all resource syscalls check both the right and ownership.

| Syscall | Arguments | Result |
| ---: | --- | --- |
| 260 `DEV_COUNT` | `devmgr_cap` | number of registered devices |
| 261 `DEV_INFO` | `devmgr_cap`, `index`, `out*` | fills `fdevice_info_t` |
| 262 `DEV_CLAIM` | `devmgr_cap`, `device_id`, `rights` | device cap slot |
| 263 `DEV_MMIO_MAP` | `dev_cap` | maps device window into `FPROC_DEVICE_VA`, returns user VA |
| 264 `DEV_DMA_ALLOC` | `dev_cap`, `pages`, `out*` | pinned DMA buffer (user VA + device physical address) |
| 265 `DEV_QUEUE_ALLOC` | `dev_cap`, `entries`, `out*` | pinned queue page (user VA + device physical address) |
| 266 `DEV_IRQ_BIND` | `dev_cap` | binds/returns the IRQ line |
| 267 `DEV_IRQ_ACK` | `dev_cap` | acknowledges the bound IRQ |
| 268 `DEV_FAULT_INFO` | `dev_cap`, `out*` | reads platform IOMMU fault record |
| 269 `DEV_RELEASE` | `dev_cap` | quiesces device, revokes grants/window |
| 270 `DEV_RESET` | `dev_cap` | platform reset/quiesce hook |

Device ownership is exclusive: a second claim while claimed/running returns
busy. When the owning process releases or exits (fault or kill),
`finte_device_owner_exit`/`DEV_RELEASE` disables bus mastering, revokes the
device's VT-d window, unmaps and frees granted DMA/queue pages, clears
IRQ/DMA/queue grants, advances the device node revocation epoch so stale or
duplicated device caps fail even if the same process later reclaims the
device, and marks the device stopped/faulted, allowing a restarted driver to
claim it cleanly without duplicated authority. On x86 the platform hook discovers the QEMU `edu` PCI device (BAR,
IRQ line, 4 DMA pages max); other device classes remain kernel-resident in
this stage; arm64 has SMMUv3 and PCIe ECAM/MMIO/ID-mapping discovery from DTB
or ACPI (MCFG/DSDT/IORT), stage-2/stream-table DMA enforcement with dynamic
domain tables, explicit teardown and wired SPI event interrupts with polling
fallback for the QEMU PCIe edu driver path under both DTB
(`make arm64-driver-test`) and UEFI/ACPI (`make arm64-uefi-driver-test`).
Live tests cover one mapped 16-bit SMMU below 4 GiB and two probed dynamic
SMMUv3 instances with four wired interrupt lines; wider SID geometry and
invalid-map edge cases are host-tested, while other devices, live >4 GiB DMA,
concurrent multi-SMMU translation, MSI/ITS and physical hardware remain open
(see `docs/fnka/drivers/arm64-smmu.md`).

`src/user/drvhost.c` (`drvhost.elf`) is the first isolated user-space driver
host/driver. It holds the device-manager cap and narrowed endpoint capabilities,
drops filesystem namespace authority after exec, claims `edu0`, maps MMIO,
allocates 2 DMA pages and an 8-entry queue page, binds/acks IRQ, and drives the
edu DMA engine entirely from ring 3: the device copies a pattern from the
granted queue page through its internal buffer into the granted DMA page, then
attempts DMA to the unmapped address `0x3F000000`, which must raise a VT-d or
SMMUv3 stage-2 translation fault (`DEV_FAULT_INFO`). A forked restricted child
claims only `MMIO` and proves DMA/queue allocation and IRQ bind fail, while its
exit returns the device to the manager. Init kills and restarts the driver
host, verifies the device grants were released (`owner_pid=0`, `dma_pages=0`,
`queue_pages=0`, `irq_bound=0`) and that a fresh claim/probe succeeds.

`make driver-test` boots a dedicated Q35 + Intel VT-d + `-device edu` UEFI
image directly into init (no kernel shell), with policy
`driver edu edu0 drvhost.elf 1`, and checks:
`driver edu0 probe OK`, `driver edu0 iommu=OK`,
`driver edu0 resources granted OK`, `driver edu0 resources released OK`,
`driver edu0 restart #1 OK`, `[init] PASS`, `[boot] init SUCCESS`.
`make arm64-driver-test` and `make arm64-uefi-driver-test` run the same driver
host under QEMU virt + SMMUv3 + PCIe `edu` with DTB and AAVMF ACPI discovery,
checking wired event/GERROR IRQ discovery and delivery, mapped DMA, unmapped
fault, revoke/domain teardown and restart re-attach; `arm64-multi-smmu-test`
additionally probes two live dynamic SMMUv3 instances and their interrupt
lines. SMMU domain scope/limits are documented in
`docs/fnka/drivers/arm64-smmu.md` (live one mapped 16-bit SMMU below 4 GiB
and dual live probe, with multi-SMMU/wider SID parsing and tables implemented;
ACPI PCIe is no longer a gap).

## Channel endpoints, tags and peer death

T4.4 adds paired endpoint objects and request/reply correlation while keeping
raw Channel capabilities compatible:

| Syscall | Arguments | Result |
| ---: | --- | --- |
| 215 `IPC_SEND_TAG` | `cap`, `buf*`, `len`, `tag` | sends a message carrying a 32-bit tag; returns length |
| 216 `IPC_RECV_TAG` | `cap`, `buf*`, `len`, `tag_out*` | receives a data message and writes its tag; EOF/dead peer returns `-1` |
| 217 `CHAN_INFO` | `cap`, `out*` | fills `chan_info_t` (queue counts, closed, endpoint flags) |
| 218 `CHAN_ENDPOINT_CREATE` | `rights_a`, `rights_b`, `capacity`, `out_pair*` | creates a paired-endpoint channel, installing two Thread cap slots |
| 219 `CHAN_CLOSE` | `cap` | closes raw Channel or one endpoint (requires `CONTROL`) |
| 221 `SERVICE_AUDIT` | `out*` | copies service registration/update/lookup/denial/owner-exit counters |

Syscall 218 requires a readable namespace capability and installs endpoint
capabilities with explicit rights (`0` defaults to
`SEND|RECV|CONTROL|GRANT`). Each `FINTE_NODE_ENDPOINT` wraps the same
underlying Channel, holds a channel reference and has a non-owning peer link.
Rights live on each endpoint capability, so server bundles can receive only
`RECV`/`SEND` while supervisors retain `GRANT` on client-facing endpoints.
`CHAN_CLOSE` on an endpoint marks its peer `peer_closed`; releasing the last
capability reference to an endpoint (process exit, `CAP_DROP`, teardown)
marks the peer `peer_dead`. Both wake blocked send/receive waiters: queued
messages remain drainable, then receive returns EOF and send returns `-1`.
`CHAN_INFO` exposes `FCHAN_INFO_ENDPOINT`, `FCHAN_INFO_PEER_CLOSED` and
`FCHAN_INFO_PEER_DEAD`. When all endpoint/raw Channel references are gone, the
Channel releases queued messages and their attached capability references, so
no dangling queued caps survive.

Message correlation: `ipc_send_tag`/`ipc_recv_tag` carry a 32-bit
`fmsg_t.tag`; `cap_send_tag`/`cap_recv_tag` use the optional tag arguments of
syscalls 212/213 for capability replies. The init supervisor, echo, filesystem
and driver services echo request tags on replies and reject mismatched tags.

## Passing capabilities

Capabilities travel by value inside a channel message:

- `ipc_send(cap, data, len)` / `ipc_recv(cap, data, len)` send ordinary bytes
  through a channel capability.
- `cap_send(channel_cap, cap)` sends a capability into the channel queue.
- `cap_recv(channel_cap)` blocks until a capability arrives and installs it in
  the receiving Thread's table with the sender's rights and flags preserved
  (narrowed by the receiver's restrictions).
- The existing raw ABI syscalls are `SYS_IPC_SEND_CAP` (212) and
  `SYS_IPC_RECV_CAP` (213); `service.h` exposes the native wrappers
  (`cap_send_tag`/`cap_recv_tag` include the tag argument).
- Endpoint capabilities are ordinary Thread capabilities with allowed rights
  `SEND|RECV|CONTROL|GRANT` and can be attached/granted like channels when the
  sender holds `FINTE_R_GRANT`.

The kernel checks the channel/endpoint rights (`FINTE_R_SEND` /
`FINTE_R_RECV`), requires each attached capability to carry `FINTE_R_GRANT`
(transfer/derivation authority) before blocking or enqueueing, and refcounts
the transferred node; capability transfer cannot increase rights.
`cap_mask_type()` can narrow rights on all capabilities of a type, and
`CAP_REVOKE` (verb 23) advances the object's revocation epoch so other copies
become stale while the caller's `CONTROL` capability remains current.
Transitive revocation domains and individual untransitive revocation are still
future work.

## Formal service model

A service is a named capability endpoint owned by a process:

1. **Provider setup.** The provider (or a supervising owner acting on its
   behalf) obtains an endpoint capability: either a raw Channel capability
   from syscall 214 `CHAN_CREATE`, or one side of a paired endpoint pair from
   syscall 218 `CHAN_ENDPOINT_CREATE`. Both require a readable namespace
   capability. Init creates two pairs (request and reply) per service, keeps
   the client-facing endpoint capabilities (request `SEND|GRANT`, reply
   `RECV|GRANT`) for registration/lookup, and gives the child only the
   server-facing peer endpoints (request `RECV`, reply `SEND`). This removes
   ambient channel authority from the service bundle.
2. **Registration.** Registration requires `FINTE_R_GRANT` on a Channel or
   Endpoint capability and a readable namespace scope (no namespace returns
   `FINTE_ERR_PERM`). `FINTE_NODE_ENDPOINT` registrations must be live (peer
   not closed/dead). The registry stores the node handle, client-visible
   rights, namespace scope and owner PID. With `service_register_rights`,
   requested client rights must be a subset of the endpoint's rights
   (otherwise `FINTE_ERR_PERM`); the legacy `service_register` uses the full
   rights. Re-registering the same name by the same owner updates the endpoint;
   another owner cannot overwrite it (`FINTE_ERR_STATE`).
   `service_unregister()` removes it; non-owners get `FINTE_ERR_NOENT`.
3. **Lookup and audit.** A client calls `service_lookup("name")`, which
   matches the caller's namespace scope, checks endpoint/Channel liveness, and
   installs a fresh capability slot in the client Flow with the registered
   client-visible rights (request endpoint `SEND`-only, reply endpoint
   `RECV`-only, no `GRANT`/`CONTROL`). A process in a different namespace or
   with no namespace capability cannot discover the service. If the service
   peer died, lookup fails closed (`-1`) even before the supervisor
   unregisters the name. Audit counters (`registers`, `updates`,
   `unregisters`, `lookups`, `lookup_denied`, `owner_exits`) are exposed in
   the kernel via `finte_service_audit_get()` and to ring 3 via syscall 221
   (`service_audit()`); host tests and the init selftest check them.
4. **Request/reply.** Clients send tagged data/capability requests through
   the request endpoint and read tagged replies through the reply endpoint;
   tag mismatch or EOF fails the RPC. Raw byte replies and capability replies
   (`cap_send_tag`/`cap_recv_tag`) preserve the request tag. A provider can
   expose several names for request and reply directions.
5. **Lifecycle.** When the owning process exits (before reap), all its
   registered names are removed, registered handles are closed (an endpoint
   close marks its peer `peer_dead`), and node references are released. A
   service child exiting releases its server endpoints immediately, marking
   client-facing endpoints `peer_dead` and waking blocked callers; when the
   supervisor unregisters/drops client endpoints, the underlying Channel is
   released and queued capabilities are released with it. Lookup fails with
   `-1` after teardown, and clients cannot obtain stale capabilities.

The native library wraps these calls in `src/user/lib/include/service.h`:
`service_register`, `service_lookup`, `service_unregister`, `ipc_send`,
`ipc_recv`, `ipc_send_tag`, `ipc_recv_tag`, `cap_send`, `cap_recv`,
`cap_send_tag`, `cap_recv_tag`, `channel_create`, `channel_create_pair`,
`channel_close` and `chan_info`. The ABI test suite covers registration,
lookup, transfer, reply, fork/exec capability inheritance and owner-exit
cleanup through `svc.elf`, `svc_client.elf`, `cap.elf`, `capexec.elf` and the
kernel service lifecycle test; endpoint-backed service fail-closed lookup and
audit counters are covered by host tests and the init/driver QEMU selftests.

## Inheritance

- **Thread creation:** `THREAD_CREATE` copies the creator Thread's private
  capability table and FS-service binding into the new Thread; optional
  restriction masks are intersected with the creator's masks. Later drops or
  installs in either Thread are independent, and hidden entries in the copy
  remain inaccessible.
- **Fork / clone:** the child Flow's primary Thread receives a copy of the
  creating Thread's private capability table, restriction masks and FS-service
  binding (same handles, rights and flags; one node reference per capability).
  The child also receives a duplicated descriptor table sharing open-file
  descriptions. A forked user-space process therefore keeps access to
  explicitly granted channels, arenas, services and namespace roots.
- **Exec:** the process keeps its Flow and executing Thread, so installed
  Thread capabilities and the FS binding survive `exec_args()`/`execve()`
  automatically. Descriptors survive unless marked `FD_CLOEXEC`; their shared
  open-file descriptions are preserved. New capabilities are never added by
  exec.
- **Dropping/narrowing:** native syscalls 34/35 (`cap_drop`, `cap_mask_type`
  in `service.h`) drop one slot or narrow rights by node type in the calling
  Thread only; sibling Threads keep their copied tables. Descriptors can use
  `FD_CLOEXEC`. Service registry entries are owned by the registering PID and
  are removed, and their channels closed, when the process exits (not only
  when it is reaped).

## User-space filesystem service and path policy

General namespace/path policy is removed from `src/core/process.c` and no
longer has a kernel compatibility path fallback. Runtime path callers use the
Flow's bound FS-service endpoints (or fail closed); `src/core/pathsvc.c`
contains only the low-level FS-service primitives and the bridge. The kernel
launcher spawns a per-launch ring-3 FS service with an explicit view (read-only
root for apps, read-only root + `/tmp` write for init, writable root for
shell/admin/Linux) and binds client endpoints into the target Flow at reserved
slots 30/31; `FS_BIND` supports explicit rebinding and init's supervisor
service remains a policy-view FS service.

The isolated user-space filesystem service is `src/user/fs_svc.c` (`fs.elf` in
the supervisor policy). In policy-view mode it receives a composed namespace
view capability (argv[3]) whose mount table supplies read-only root plus
writable `/tmp` and arbitrary mounts (the shipped policy mounts `/data` as a
second virtual point onto the writable `/tmp` source); per-launch kernel
services use the same view mode with role-specific views. In legacy mode it
holds the read-only root namespace cap 0 and, when policy marks the service
`writable`, scoped writable cap 3 rooted at `/tmp`. It performs path
normalization and escape rejection in ring 3 and resolves virtual paths with
`FS_RESOLVE` before calling the low-level FS service primitives:

| Syscall | Arguments | Result |
| ---: | --- | --- |
| 247 `FS_OPEN_CRED` | `ns_cap`, `path*`, `len`, `flags`, `uid`, `gid` | credential-aware open returning a file-cap slot |
| 250 `FS_NS_ROOT` | `ns_cap`, `buf*`, `len` | copies the namespace view root (returns length) |
| 251 `FS_OPEN` | `ns_cap`, `path*`, `len`, `flags` | returns a Flow file-capability slot |
| 252 `FS_STAT` | `ns_cap`, `path*`, `len`, `out*` | fills `fdfs_stat_t` |
| 253 `FD_FROM_CAP` | `file_cap` | binds a file capability to a process fd |
| 254 `FS_RENAME` | `ns_cap`, `from*`, `from_len`, `to*`, `to_len` | renames within the writable view |
| 255 `FS_UNLINK` | `ns_cap`, `path*`, `len` | unlinks within a writable view |
| 257 `FS_RESOLVE` | `ns_cap`, `path*`, `len`, `out*`, `out_cap`, `need` | resolves virtual path through mounts |
| 258 `NS_COMPOSE` | `specs*` (`finte_ns_mount_spec_t[]`), `count` | returns new namespace cap slot |
| 259 `FS_BIND` | `req_cap`, `rep_cap` | binds FS-service RPC endpoints to the Flow |

`FS_OPEN`/`FS_OPEN_CRED` take a canonical backend path, verify it remains
inside the matching mount target of the supplied namespace capability, check
capability and per-mount rights (read requires `READ`; write/create/truncate
require `READ|WRITE`), and return an object-bound `FINTE_NODE_FILE` capability.
`FS_OPEN_CRED` applies owner/group/other checks using the supplied client
uid/gid on disk/ramfs paths (initrd stays capability-gated); the kernel
`FS_BIND` bridge forwards client credentials in its open request. It
unifies initrd entries (immutable read-only backend), mounted disk files and
the kernel's bounded in-memory `ramfs` backend (used for `/tmp`), so a client
receives the same capability object regardless of backing filesystem.
`FS_RENAME` and `FS_UNLINK` require `READ|WRITE` on the supplied namespace
capability and canonical paths inside its root view; they refuse to remove or
rename the namespace root itself. For bridge requests the service receives a
per-request reply endpoint capability on its request channel (using the
extended `IPC_RECV_CAP` form, `IPC_CAP_MSG`), stores it in a bounded pending
table keyed by request tag, and exports file capabilities or stat/error replies
on that private endpoint; legacy supervisor RPCs keep using the shared reply
channel. The client binds file capabilities to a descriptor with
`FD_FROM_CAP` and uses normal `read`/`write`/`lseek`/`mmap`/`fstat` paths.
File capabilities retain the rename/unlink behavior from the file layer: open
objects follow renames, a replacement at the old name does not retarget them,
and unlink invalidates stale paths rather than retargeting.

The kernel bootstrap bundle for `FPROC_ROLE_INIT` installs cap 3 as a scoped
writable namespace view rooted at `/tmp`; init's root namespace cap 0 stays
read-only. Policy `view`/`mount` lines compose namespace views after parsing:
`mount <view> <vpath> <source-cap>` derives a mount from a held namespace cap
(omitting unavailable caps in the app-role exec probe), and
`service ... view=<name>` passes the composed view cap slot to a service and
drops its raw root caps. The shipped `fsview` mounts `/` from cap 0, `/tmp`
from cap 3, and arbitrary `/data` from cap 3; per-mount READ/WRITE ceilings
remain enforced by the kernel even though the capability carries the union of
rights. Legacy `writable` token preservation remains supported for dual-cap
service mode. The `/tmp` view is backed by the `ramfs` filesystem backend
mounted by the kernel boot path, so writable-service tests work on every boot
without requiring a writable block device. The root mount remains read-only and
mutations outside writable mounts fail closed.

The `fs` service RPC contract over its request/reply channels is:

- `O:R:<path>` / `O:W:<path>`: normalize `<path>` against the service root and
  open a file capability (read-only or write/create). `O:W` uses the writable
  namespace capability and therefore succeeds only for paths inside the
  delegated writable view; success sends the file capability as an attached
  message, failure sends `ERR` data.
- `S:<path>`: namespace-normalized stat through the read-only root; replies
  with a 32-byte `fs_stat_t` or `ERR`.
- `D:<path>|<data>`: write a small bounded payload to a file inside the
  writable namespace view (create/truncate + write) and reply `OK`/`ERR`.
- `R:<from>|<to>`: rename a path inside the writable namespace view; replies
  `OK`/`ERR`.
- `U:<path>`: unlink a path inside the writable namespace view; replies
  `OK`/`ERR`.
- `<path>` (legacy read helper): reads file contents via the read-only
  capability path and replies with bytes (bounded by the 32-byte message
  payload).
- `W:<path>`: probe write/create through the writable namespace view; replies
  `OK` when allowed and `DENIED` for paths outside the delegated view or when
  the service has no writable namespace capability.

Namespace/service security tests cover: client path escape (`../hello.txt`)
denied by service normalization; write-open to read-only root paths and
escapes denied; read-only file capability rejects write; a forked
capability-free auth probe cannot open paths; and a client's filesystem
service lookup is scoped by namespace. `make init-test` also exercises the
writable path through `fs`: `fs write RPC OK`, `fs rename RPC OK`,
`fs unlink RPC OK` and `fs write-escape-denial=OK`, followed by the existing
write/escape denials. Failure recovery is tested by killing the `fs` service
while a client holds an open file capability/fd: the old descriptor continues
to read the same object (capabilities are object-bound, not tied to the
service process), the stale service names disappear, and after init restarts
`fs` a fresh RPC opens a new capability and reads the same file, including a
fresh write/unlink after restart. The service never runs in kernel mode and
its failure does not corrupt kernel state or leak file references.

Rename/replace behavior and mount composition are covered on both
architectures by the shared core self-check, host `handles/generation` and
`filesystem service primitives` tests (composite prefix resolution, per-mount
rights/containment, duplicate-vpath rejection, read-only denial and escaped
rename), and the init QEMU tests (`namespace views=1 OK`, `view mount
/data=OK`, `[init] fs bridge legacy open/exec=OK`, `[init] fs bridge
concurrent=OK`). In the bridge test a forked child drops all namespace caps,
keeps only the bound FS endpoints plus console, performs legacy open/read (plus
create/write to `/tmp/bridge-write` when the FS service has a writable mount)
and `exec_args("ucat.elf")` (image load and file read both traverse the FS
service); the parent verifies the resulting file through the service when
writable, and read-only role invocations still verify legacy open/read/exec
via the bridge. The concurrent bridge test runs two bound children issuing
pipelined legacy opens through one shared request endpoint and verifies each
reply arrives through its private endpoint cap. Unbound or stale-bound runtime
path calls fail closed; native/Linux callers use the explicit service
endpoints.

## User-space init / service supervisor

`src/user/init.c` is the native ring-3 supervisor. The kernel launches it via
`finte_usermode_run_init()` with role `FPROC_ROLE_INIT`, an ordinary
capability-bounded process whose bootstrap bundle is deliberately minimal:

- cap 0: read-only root namespace (policy and program loading/read-only data);
- cap 1: write-only console (logging only; no console read, no namespace
  write/control, no `GRANT`/`CONTROL` authority);
- cap 2: device-manager capability (CONTROL|GRANT) delegated only to
  user-space driver hosts;
- cap 3: scoped writable namespace rooted at `/tmp` for explicit delegation to
  the policy-marked writable filesystem service (the root namespace cap 0
  remains read-only; init verifies both root write denial and the `/tmp` scope
  during bootstrap).

Init reads a policy file (default `/init.policy`, or `argv[1]`) using a small
line format:

```text
mode selftest            # run verifying start/RPC/auth/kill/restart/stop, then exit
# mode supervise         # run forever, restarting failed services up to limit
view fsview              # policy-composed namespace view
mount fsview / 0         # map virtual / to source namespace cap 0
mount fsview /data 3     # arbitrary virtual mount point from source cap 3
mount fsview /tmp 3
service echo echo_svc.elf 2
service fs fs_svc.elf 1 writable view=fsview
```

Each `service <name> <program> <restart-limit> [writable]` entry creates two
paired endpoint channels: a request pair and a reply pair. Init registers
`<name>` with client `SEND` rights and `<name>.reply` with client `RECV`
rights in its own namespace/service scope using the client-facing endpoints
(retaining `GRANT` locally). It forks a service child, drops all capabilities
from the child except the read-only namespace capability (needed for exec and
read-only filesystem work), the two server-facing endpoint capabilities
(request `RECV`, reply `SEND`), and the scoped writable namespace capability
only for a `writable` service, masks namespace rights to read-only (or
`READ|WRITE` for the writable view; the root cap stays read-only) and endpoint
rights to `SEND|RECV`, and execs the program. Programs receive the two server
endpoint cap indices as `argv[1]`/`argv[2]`. Service processes therefore have
no console capability, no client-facing endpoint copies, no `GRANT`/`CONTROL`
authority and only the authority their role needs:

- `echo_svc.elf` drops the namespace capability after exec, keeps only its
  narrowed endpoint capabilities, echoes request tags, and answers `ping`/echo
  requests; its sandbox checks confirm `open` and console writes fail.
- `fs_svc.elf` keeps the read-only root namespace and, with the `writable`
  policy flag, cap 3; it serves tagged file-stat/read/stat/file-capability
  requests, bounded writes, rename/unlink and write probes over its endpoints
  (tagged cap replies via `cap_send_tag`). Read paths use root namespace read
  rights; write/rename/unlink paths use the scoped writable view and fail
  closed for paths outside it. A service started without `writable` has no
  cap 3 and rejects all mutation RPCs.

Lifecycle behavior:

- **Start:** every policy service is spawned and logged
  (`[init] <name> service started pid=N`); service registry entries are owned
  by init so killing/restarting a child does not leave stale entries. The
  child owns only the server-facing endpoint peer; init retains the
  client-facing endpoints for registration/lookup.
- **Supervision:** in `mode supervise`, init polls `waitpid(..., WNOHANG)` for
  child exits, unregisters/drops both client-facing endpoint capabilities of
  the dead child, and restarts it up to `restart-limit`, logging restarts or
  limit exhaustion.
- **Kill/restart/stop:** `SIGKILL` aborts blocked Channel/IPC waits so a
  blocked service terminates promptly; reaping releases the child endpoint
  refs, marking the supervisor/client endpoint peer `peer_dead` and waking
  blocked clients. Init unregisters both names, drops client endpoint
  capabilities (releasing the underlying Channels/queued caps) and spawns a
  fresh service with new endpoint pairs. Service lookup already fails closed
  on peer death before unregistration. `sigterm`/kill authority stays
  parent/child based (init is the service parent); no extra ambient signal
  capability is granted.
- **Authorization denials:** selftest starts a forked probe that drops every
  capability and confirms path open, service lookup, channel creation,
  endpoint-pair creation and console write all fail; init also confirms a
  looked-up client endpoint lacks `GRANT` (capability transfer denied), and
  that echo cannot read files or write console while fs cannot mutate the
  read-only root or escape its delegated writable view.
- **Logging and diagnostics:** init logs lifecycle transitions, policy mode
  and denial/selftest results on the console capability; it does not need
  console input.

The default x86 image keeps the kernel shell as the recovery/debug CLI. The
dedicated `make init-test` image contains a `boot-init` initrd marker; the
kernel then launches `init.elf` as the normal startup path (no kernel shell),
and powers off after init reports success. Failure falls back to the recovery
shell. Arm64 direct/UEFI boots run `init.elf` with the same init role and
policy, including the FS service file-capability/stat/write/rename/unlink
RPC/denial/failure-recovery and endpoint close/peer-death/tag selftests; the
`init.elf` exec-ABI probe runs without the writable namespace cap and skips
the writable-RPC expectations while still passing its read-only selftest.

`service_register_rights()`, `channel_create()`, `channel_create_pair()`,
`channel_close()`, `chan_info()`, `ipc_send_tag()`/`ipc_recv_tag()` and
`cap_send_tag()`/`cap_recv_tag()` are available through
`src/user/lib/include/service.h` (`fs_rename_cap`/`fs_unlink_cap` included).
`make init-test` boots the dedicated image and checks bootstrap read-only
enforcement, service RPC, authorization denials, writable `fs` write/rename/
unlink/escape RPCs, endpoint close/peer-death/tag checks, service audit
counters, service peer-death fail-closed lookup, kill/restart recovery, stop
cleanup, `[init] PASS` and that no kernel shell banner/prompt appeared.

## Shell and tooling independence

`src/user/sh.c` is a normal ring-3 process. It receives the shell namespace
capability from the launcher, forks pipeline children, redirects descriptors
through `dup2`, and execs `ucat.elf`/`wc.elf` with `exec_args`. Pipeline
children mask namespace write rights to read-only before exec. The shell does
not run in kernel mode and does not have a kernel-only path privilege: a
process launched without a namespace capability cannot use path-based opens,
exec by path, or stat, as covered by the `cap.elf` receiver and `nsprobe.elf`
namespace-view probe in the capability stage. `nsprobe.elf` additionally checks
a namespace rooted at the mounted disk, `..` escape denial, and write denial
with a read-only namespace capability. `make usersh-test` exercises pipeline
persistence and injected `pipe()`/`fork()` failure cleanup paths.
