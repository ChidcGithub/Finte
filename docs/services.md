# Native capabilities, services and paths

Finte's core exposes objects and capabilities, not paths or ambient authority.
The native user ABI keeps that boundary: a process has a Flow capability table,
a per-process descriptor table, and explicitly installed capabilities. Paths
are a convenience policy implemented by a helper layer, not a permission
model.

## Who does what

| Layer | Responsibility |
| --- | --- |
| Core object table | Assigns generation-checked `fhandle_t` capabilities and refcounts nodes. It has no path lookup. |
| Flow capability table | Holds capabilities granted to a process: channels, arenas, flows, namespace roots and service endpoints. `finte_cap_check()` enforces node type and rights. |
| Descriptor table | Holds open-file descriptions. Duplicate/forked descriptors share an open-file description, and `exec` drops descriptors marked `FD_CLOEXEC`. |
| Path helper (`fd_open` / path stat / exec loader) | Resolves a path only after the process holds a namespace capability with the required rights. For `open`/create on disk it checks owner/group/mode permissions and returns a capability-backed file handle; for program loading it reads the image into a new address space. |
| User-space shell and apps | Ordinary ring-3 programs (`sh.elf`, `wc.elf`, `ucat.elf`, ...) that use descriptors and inherited capabilities. They are not kernel shell commands. |

## Path resolution and capability flow

`open("/some/file", O_RDONLY)` on the native ABI follows this path:

1. **Capability gate.** The process must hold a `FINTE_NODE_NAMESPACE` capability
   with `FINTE_R_READ` (and `FINTE_R_WRITE` for create/truncate/write). A process
   with no namespace capability cannot use path helpers. The launcher grants
   one root namespace capability to the initial Flow; it is an ordinary Flow
   capability: inherited by fork/exec and transferable over a channel, not an
   ambient privilege.
2. **Name resolution.** The capability references a `fnamespace_t` with a
   real root view (`finte_namespace_create_at`); path normalization combines
   the request with that root, collapses slashes/dot components, and rejects
   `..` escapes. Resolution then looks in the initrd and mounted disk
   namespace. Different namespace objects can expose disjoint roots. The core
   itself does not interpret paths.
3. **Access check.** For `open`/create on a mounted disk, the helper calls
   `finte_account_check_path_as()`/`finte_account_check_create_as()` to check
   owner/group/other mode bits against the process `euid`/`egid` before opening
   the file. Initrd entries and path stat have no POSIX ownership metadata, so
   the namespace capability is the gate there. Container filesystems carry no
   POSIX ownership.
4. **Capability acquisition.** `finte_disk_file_open()` returns a
   `FINTE_NODE_FILE` handle. The file handle is stored in the process's
   open-file description and bound to the path object; the disk manager
   rewrites open file/descriptor paths on rename so handles follow the same
   file, and marks handles deleted on unlink so they fail rather than
   retargeting a new file at the old name. The descriptor also keeps a
   path-backed stat helper for compatibility.

**Program loading** follows the same gate: `exec_args()`, `SYS_EXEC`, Linux
`execve` and Linux `uselib` require a namespace capability with read rights
before resolving the image path. The image is loaded into a fresh address space
(W^X for native ELF; the restricted compatibility space for a.out), and the
process keeps its existing Flow and capabilities across exec.

Path-based calls remain a convenience interface. They are not the default
authority mechanism for new kernel operations: a new resource operation should
take a capability handle and check rights with `finte_cap_check()`. Process
creation and the user-space shell hand out capabilities explicitly; no new
capability is synthesized by a path lookup.

**Startup policies and current boundary:** `finte_usermode_run_role()` assigns
an explicit role: ordinary native apps receive a read-only root namespace,
the native shell receives read/write, administrative/test launchers can add
`FINTE_R_CONTROL`, and the Linux compatibility runtime has its own explicit
policy. Launcher-created processes also receive a console capability (read/write)
and can narrow/drop capabilities through native syscalls 34/35. The shell masks
namespace write rights in pipeline children before exec. Kernel-created demo
processes (`finte_proc_create`) remain a trusted bootstrap exception: they get
no namespace unless explicitly granted and retain the kernel demo console
allowance. Capability attachments over channels require `FINTE_R_GRANT` on the
attached capability.

The root namespace helper still lives in the process layer
(`src/core/process.c`) so existing native tools can use familiar paths.
Open-file handles are not yet passable over IPC; only installed Flow
capabilities can be passed. Moving name resolution into a dedicated user-space
filesystem service that holds the namespace capability and returns file
capabilities is the intended next step, while keeping the core path-free.

## Passing capabilities

Capabilities travel by value inside a channel message:

- `ipc_send(cap, data, len)` / `ipc_recv(cap, data, len)` send ordinary bytes
  through a channel capability.
- `cap_send(channel_cap, cap)` sends a capability into the channel queue.
- `cap_recv(channel_cap)` blocks until a capability arrives and installs it in
  the receiving Flow table with the sender's rights and flags preserved.
- The existing raw ABI syscalls are `SYS_IPC_SEND_CAP` (212) and
  `SYS_IPC_RECV_CAP` (213); `service.h` exposes the native wrappers.

The kernel checks the channel's rights (`FINTE_R_SEND` / `FINTE_R_RECV`),
requires each attached capability to carry `FINTE_R_GRANT` (transfer/derivation
authority), and refcounts the transferred node; capability transfer cannot
increase rights. `cap_mask_type()` can narrow rights on all capabilities of a
type, and `CAP_REVOKE` (verb 23) advances the object's revocation epoch so other
copies become stale while the caller's `CONTROL` capability remains current.
Transitive revocation domains and individual untransitive revocation are still
future work.

## Formal service model

A service is a named capability endpoint owned by a process:

1. **Provider setup.** The provider obtains an endpoint capability (usually a
   channel from its launcher) and calls `service_register("name", cap)`.
2. **Registration.** Registration requires `FINTE_R_GRANT` on the endpoint
   capability. The registry stores the node handle, rights, namespace scope and
   owner PID. Re-registering the same name by the same owner updates the
   endpoint; another owner cannot overwrite it. `service_unregister()` removes
   it.
3. **Lookup.** A client calls `service_lookup("name")`, which matches the
   caller's namespace scope and installs a fresh capability slot in the client
   Flow with the registered rights. The client never receives a raw object
   handle or path. A process in a different namespace cannot discover the
   service.
4. **Request/reply.** The client sends data or capabilities through the
   endpoint and may receive a capability on a reply channel. A provider can
   expose several names for request and reply directions.
5. **Lifecycle.** When the owning process exits, all its registered names are
   removed, registered channel endpoints are closed, and node references are
   released before the process is reaped. Lookup fails with `-1` after
   teardown, and clients cannot obtain stale capabilities.

The native library wraps these calls in `src/user/lib/include/service.h`:
`service_register`, `service_lookup`, `service_unregister`, `ipc_send`,
`ipc_recv`, `cap_send` and `cap_recv`. The ABI test suite covers registration,
lookup, transfer, reply, fork/exec capability inheritance and owner-exit
cleanup through `svc.elf`, `svc_client.elf`, `cap.elf`, `capexec.elf` and the
kernel service lifecycle test.

## Inheritance

- **Fork / clone:** the child Flow receives a copy of the parent's installed
  Flow capability table (same handles, rights and flags; one node reference
  per capability). The child also receives a duplicated descriptor table
  sharing open-file descriptions. A forked user-space process therefore keeps
  access to explicitly granted channels, arenas, services and namespace roots.
- **Exec:** the process keeps its Flow object, so installed Flow capabilities
  survive `exec_args()`/`execve()` automatically. Descriptors survive unless
  marked `FD_CLOEXEC`; their shared open-file descriptions are preserved.
  New capabilities are never added by exec.
- **Dropping/narrowing:** native syscalls 34/35 (`cap_drop`, `cap_mask_type`
  in `service.h`) drop one slot or narrow rights by node type; descriptors can
  use `FD_CLOEXEC`. Service registry entries are owned by the registering PID
  and are removed, and their channels closed, when the process exits (not only
  when it is reaped).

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
