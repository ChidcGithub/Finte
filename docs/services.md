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
2. **Name resolution.** The path helper normalizes the name and resolves it
   through the mounted root namespace (initrd first, then the mounted disk
   namespace). The core itself does not interpret paths.
3. **Access check.** For `open`/create on a mounted disk, the helper calls
   `finte_account_check_path_as()`/`finte_account_check_create_as()` to check
   owner/group/other mode bits against the process `euid`/`egid` before opening
   the file. Initrd entries and path stat have no POSIX ownership metadata, so
   the namespace capability is the gate there. Container filesystems carry no
   POSIX ownership.
4. **Capability acquisition.** `finte_disk_file_open()` returns a
   `FINTE_NODE_FILE` handle. The file handle is stored in the process's
   open-file description, and subsequent `read`/`write`/`lseek` operations use
   that handle rather than re-resolving the path. This is the file capability
   backing the descriptor; it cannot be forged by name. Stat of an open
   descriptor currently re-resolves the stored path in the helper layer rather
   than reading the file object.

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

**Current boundary:** the root namespace helper still lives in the process
layer (`src/core/process.c`) so existing native tools can use familiar paths.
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

The kernel checks the channel's rights (`FINTE_R_SEND` / `FINTE_R_RECV`) and
refcounts the transferred node; capability transfer cannot increase rights.

## Formal service model

A service is a named capability endpoint owned by a process:

1. **Provider setup.** The provider obtains an endpoint capability (usually a
   channel from its launcher) and calls `service_register("name", cap)`.
2. **Registration.** The registry stores the node handle, rights and owner PID.
   Re-registering the same name by the same owner updates the endpoint; another
   owner cannot overwrite it. `service_unregister()` removes it.
3. **Lookup.** A client calls `service_lookup("name")`, which installs a fresh
   capability slot in the client Flow with the registered rights. The client
   never receives a raw object handle or path.
4. **Request/reply.** The client sends data or capabilities through the
   endpoint and may receive a capability on a reply channel. A provider can
   expose several names for request and reply directions.
5. **Lifecycle.** When the owning process exits, all its registered names are
   removed and node references are released. Lookup fails with `-1` after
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
- **Dropping:** kernel code can drop a capability index with
  `finte_cap_drop_index` (and descriptors can use `FD_CLOEXEC`); the compact
  native library does not yet expose a dedicated capability-drop syscall.
  Service registry entries are owned by the registering PID and are removed on
  process exit.

## Shell and tooling independence

`src/user/sh.c` is a normal ring-3 process. It receives the root namespace
capability from the launcher, forks pipeline children, redirects descriptors
through `dup2`, and execs `ucat.elf`/`wc.elf` with `exec_args`. The shell does
not run in kernel mode and does not have a kernel-only path privilege: a
process launched without a namespace capability cannot use path-based opens,
exec by path, or stat, as covered by the `cap.elf` receiver in the capability
stage. The
same gate applies to `wc.elf` and `ucat.elf`; they are independent ELF
programs in the native initrd, and `make usersh-test` exercises their pipeline
and persistence.
