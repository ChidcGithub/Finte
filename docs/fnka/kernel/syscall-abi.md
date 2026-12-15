# Native syscall ABI

> **Status:** Partial — a stable internal verb ABI exists and x86_64/arm64
> share a growing native ring-3 syscall set plus a freestanding native
> library (`libfinte.a`). There is still no frozen native ABI version
> negotiation contract; the syscall surface remains experimental 0.0.x.
>
> **Normative for:** syscall numbering, calling convention, argument passing,
> error reporting, capability handles, user/kernel structure layout and
> versioning.
>
> **Related:** [Capability](../concepts/capability.md), [Flow](../concepts/flow.md),
> [Kernel boundary](kernel-boundary.md), [Linux persona](../../compat.md).

## 1. Current internal verb ABI

Kernel components use:

```c
fret_t finte_syscall(fflow_t *f, uint32_t nr, const uint64_t args[6]);
```

A verb is a small fixed request. Arguments are values, never paths. Bulk data
is represented by a capability, usually an Arena capability.

`fret_t` returns status and value separately:

```c
typedef struct fret {
    int32_t status;
    uint32_t detail;
    uint64_t value;
} fret_t;
```

A successful call has `status == FINTE_OK`; errors use the `FINTE_ERR_*`
statuses. A successful call cannot be confused with an error.

The current verb table (`src/include/finte/verb.h`) contains:

| Number | Verb |
| ---: | --- |
| 0 | `NOP` |
| 1 | `SYS_INFO` |
| 2 | `CAP_INFO` |
| 3 | `CAP_DUP` |
| 4 | `CAP_DROP` |
| 5 | `CAP_GRANT` |
| 6 | `CHAN_SEND` |
| 7 | `CHAN_RECV` |
| 8 | `CHAN_INFO` |
| 9 | `FLOW_YIELD` |
| 10 | `FLOW_EXIT` |
| 11 | `FLOW_INFO` |
| 12 | `FLOW_FUEL` |
| 13 | `ARENA_ALLOC` |
| 14 | `ARENA_FREE` |
| 15 | `CONSOLE_WRITE` |
| 16 | `FILE_READ` |
| 17 | `CLOCK_NOW` |
| 18 | `SYS_STATS` |
| 19 | `SYS_DUMP` |
| 20 | `FLOW_WAIT` |
| 21 | `CHAN_CLOSE` |
| 22 | `FILE_WRITE` |

Verbs take capability-table indices, not raw node handles. Unknown or sparse
verb numbers return `FINTE_ERR_NOSYS`.

## 2. Current native ring-3 ABI (x86_64 and arm64)

Ring 3 enters through `int 0x80` into `usermode_syscall()`, which calls
`finte_process_syscall(uint64_t *regs)`.

The native syscall numbers are defined in `src/include/finte/process.h` and
`src/user/syscall.h`, and are shared by x86_64 (`int 0x80`) and arm64
(`svc #0`). The current surface includes:

| Number | Operation |
| ---: | --- |
| 1/3/4/5/6 | console write, fd read/open/close/lseek |
| 7/8/19 | mmap, munmap, mmap-file |
| 9/10/20/40/60 | fork, exec, exec_args, waitpid, exit |
| 11/12/13/41/42/43 | kill, signal, sigreturn, sigprocmask, setpgid, getpgrp |
| 14/32/33/72 | fd write, dup, dup2, fcntl |
| 15/16/17 | service register (+ optional client-rights mask), lookup, unregister |
| 21/22 | pipe, sync |
| 34/35 | capability drop, capability mask-by-type |
| 36/37/38/39 | getitimer, alarm, setitimer, getpid |
| 167/168 | swapon, swapoff |
| 200/201/202 | monotonic time, sleep (ns, capped at 5 s), yield |
| 210/211 | IPC send/recv |
| 212/213 | IPC send/recv capability attachment |
| 214 | `CHAN_CREATE` raw channel capability creation (requires readable namespace) |
| 215/216 | `IPC_SEND_TAG`/`IPC_RECV_TAG` tagged message send/receive (32-bit correlation tag) |
| 217 | `CHAN_INFO` queue stats + endpoint/peer-close/peer-death flags |
| 218 | `CHAN_ENDPOINT_CREATE` paired endpoint channel with explicit rights (`int[2]` slots) |
| 219 | `CHAN_CLOSE` close raw Channel or one endpoint (requires `CONTROL`) |
| 221 | `SERVICE_AUDIT` copy service registration/lookup/denial counters to user space |
| 220/230 | shared-memory address, arena map |
| 250 | `FS_NS_ROOT` read namespace view root (service holds namespace cap) |
| 251 | `FS_OPEN` open normalized backend path into object-bound file capability |
| 252 | `FS_STAT` stat normalized backend path inside namespace view |
| 253 | `FD_FROM_CAP` bind a file capability to a process descriptor |
| 260/261 | `DEV_COUNT`/`DEV_INFO` enumerate kernel device registry (devmgr cap) |
| 262 | `DEV_CLAIM` claim device with explicit MMIO/IRQ/DMA/queue/reset rights |
| 263 | `DEV_MMIO_MAP` map granted device window into user address space |
| 264/265 | `DEV_DMA_ALLOC`/`DEV_QUEUE_ALLOC` allocate pinned grant-mapped buffers |
| 266/267 | `DEV_IRQ_BIND`/`DEV_IRQ_ACK` bound device IRQ line |
| 268 | `DEV_FAULT_INFO` read platform IOMMU fault record |
| 269/270 | `DEV_RELEASE`/`DEV_RESET` quiesce/revoke or reset device |
| 240-246 | socket, connect, send, recv, bind, sendto, recvfrom |

The current convention returns a single `uint64_t`; `-1` indicates failure.
Some Linux-persona functions translate this into `errno`-style behavior. The
native user library wraps the common calls; an ABI version field and stable
structure-size negotiation remain future work.

Native startup roles (`fproc_role_t`) grant explicit namespace/console
capabilities: apps get read-only root namespace + read/write console, shell
gets writable root + console, admin adds namespace control, Linux uses its
explicit policy, and `init` gets read-only namespace + write-only console plus
cap 2 device-manager capability (CONTROL|GRANT) for delegating device resource
grants to a user-space driver host.
The user-space init/service supervisor (`src/user/init.c`) uses syscalls 15/16/
17/34/35/215/216/217/218/219 plus fork/exec/waitpid/kill to create paired
endpoint channels, exchange tagged RPC request/replies, observe peer death and
supervise services with narrowed capability bundles. Service registration and
lookup require a readable namespace capability scope (otherwise
`FINTE_ERR_PERM`), and lookup checks endpoint liveness so a dead service peer
fails closed before unregistration.

Syscall 221 (`SERVICE_AUDIT`) takes one user output pointer and copies
`{registers, updates, unregisters, lookups, lookup_denied, owner_exits}`.

Syscall 218 (`CHAN_ENDPOINT_CREATE`) arguments: `rights_a`, `rights_b`
(non-zero subset of `SEND|RECV|CONTROL|GRANT`, zero defaults to all four),
`capacity`, and a user pointer to `int pair[2]`. It installs `pair[0]` and
`pair[1]` in the caller Flow. Endpoint 215/216 data messages are capped at
`FINTE_MSG_DATA` (32) bytes; `IPC_RECV_CAP` (213) takes an optional tag-out
pointer in `a1`, and `IPC_SEND_CAP` (212) takes an optional tag in `a2`.

## 3. Current ABI properties

- Arguments are passed in registers; the exact register order is
  architecture-specific and not yet documented as a stable contract.
- Capability arguments are 16-bit indices in the calling Flow's table.
- User pointers are validated by the x86 user-copy path.
- The kernel returns status in `fret_t` internally; the demo ring-3 path
  collapses errors to `-1`.
- There is no ABI version field, feature negotiation or structure-size
  negotiation.
- The verb table is internal; it is not a published user ABI.

## 4. Target native ABI

Finte should define its own native ABI before investing in compatibility
layers. The ABI specification must cover:

- syscall numbers and calling conventions per architecture;
- parameter validation and error reporting;
- user/kernel data-structure layout and alignment;
- Process and Thread semantics;
- Flow lifecycle operations;
- Capability operations;
- Channel operations;
- Arena mapping operations;
- time and clock interfaces;
- file and device interfaces;
- ABI versioning and compatibility guarantees.

A stable ABI is a prerequisite for a durable native userland.

## 5. Target error contract

The native ABI should preserve the separation between status and value:

- success is explicit;
- errors carry a stable status code;
- a value is never overloaded as an error sentinel unless the ABI says so;
- partial progress is reported explicitly;
- `-1`-style collapsing belongs only in compatibility layers.

The current `fret_t` is a useful internal foundation, but its layout and
lifetime rules must be fixed before userland depends on it.

## 6. Handle and pointer rules

- Userland receives capability-table indices, not authority-bearing handles.
- A raw node handle is diagnostic information, not authority.
- User pointers are validated against the process address space.
- Kernel pointers are never returned to userland unless explicitly part of a
  mapping contract.
- Structures passed across the boundary need fixed width, alignment and
  version/size fields.

## 7. Versioning

Target rules:

- every user-visible structure begins with a version and size;
- the kernel rejects unknown major versions and unsupported feature bits;
- additive changes preserve existing field offsets;
- breaking changes require a new ABI major version;
- the native ABI version is independent of the kernel release version;
- syscall numbers are never reused for different semantics.

The current kernel version (`0.0.2`) is not an ABI version. Boot info has a
`version` field; the verb table does not.

## 8. Linux persona

The Linux persona is an experimental compatibility layer:

- it translates a small set of Linux syscall numbers;
- it provides a path namespace above the core's capability model;
- it is not Linux compatibility;
- it must not shape the native ABI;
- it should remain optional.

A useful Linux compatibility environment would also need process behavior,
signals, threads, file descriptors, synchronization and networking semantics.

## 9. Invariants

1. A syscall never trusts a raw user handle as authority.
2. A failed capability check returns an explicit error.
3. User pointers are validated before access.
4. A syscall does not silently truncate an argument without documenting it.
5. A syscall number keeps its meaning for the life of an ABI major version.
6. Compatibility layers do not change native syscall semantics.
7. Structure layout is fixed and tested across architectures.

## 10. Current limitations

- No stable native user ABI.
- No ABI version negotiation.
- The native libc covers strings, formatted output, malloc and basic file
  wrappers, but is not POSIX-complete.
- No general process/thread syscall model.
- No file-descriptor table in the native ABI.
- The ring-3 demo uses `-1` for errors.
- No cross-architecture syscall conformance suite.
- The Linux persona is in-kernel and experimental.

## 11. Open questions

- Syscall ABI versioning and compatibility policy.
- The exact calling convention on x86_64 and arm64.
- Whether Threads are exposed as handles or only as Flow attributes.
- Process and signal semantics, if introduced.
- Native libc breadth, thread safety and runtime startup evolution.
- Filesystem and file-handle model.
- How capabilities are passed in arguments and messages.
- Which compatibility layers are worth supporting after the native system is
  stable.

## 12. Test evidence

- `src/tests/test_main.c`: verb dispatch, capability and object behavior.
- `src/core/selftest.c`: syscall and ABI checks.
- `compat` shell command: Linux persona demonstration.
- `procs` / `services`: x86 ring-3 syscall path for IPC, time, sleep and Arena
  mapping.
- No native ABI version or cross-architecture user ABI test yet.
