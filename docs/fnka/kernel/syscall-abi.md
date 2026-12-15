# Native syscall ABI

> **Status:** Frozen baseline (native ABI v1.0) — x86_64/arm64 share the
> native ring-3 syscall contract in `finte_abi.h`; `ABI_INFO` (222) provides
> major/minor/feature/size negotiation, the register convention is fixed, and
> the SDK (`make sdk`/`make sdk-test`) packages headers, both `libfinte`
> archives, linker scripts and examples. Legacy internal verb APIs remain
> diagnostic/control-plane surfaces, not the published user ABI.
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
| 222 | `ABI_INFO` negotiate ABI major/minor, feature mask, pointer/page/size and max syscall |
| 220/230 | shared-memory address, arena map |
| 223-229 | `FLOW_GROUP_CREATE`/`ADD`/`REMOVE`/`COUNT`/`SUSPEND`/`RESUME`/`TERMINATE` capability-checked group lifecycle |
| 231/232/233 | `THREAD_CREATE` (a3 flags; bit 0 enables a4/a5 per-Thread capability slot/rights masks; copies creator capability table and FS binding)/`THREAD_JOIN`/`THREAD_EXIT` native multi-Thread Flow execution and per-Thread exit codes |
| 234/235 | `FLOW_SELF_CAP` install a capability for the caller's own Flow; `FLOW_INFO_CAP` copy 80-byte `finte_flow_info_t` |
| 236/237/238 | `FLOW_SUSPEND_CAP`/`FLOW_RESUME_CAP`/`FLOW_TERMINATE_CAP` Flow lifecycle control |
| 239/256 | `THREAD_SET_TLS`/`THREAD_GET_TLS` per-Thread user TLS base (x86_64 FS base / arm64 TPIDR_EL0) |
| 247 | `FS_OPEN_CRED` credential-aware open of canonical backend path (uid/gid mode checks) |
| 250 | `FS_NS_ROOT` read namespace view root (service holds namespace cap) |
| 251 | `FS_OPEN` open normalized backend path into object-bound file capability |
| 252 | `FS_STAT` stat normalized backend path inside namespace view |
| 253 | `FD_FROM_CAP` bind a file capability to a process descriptor |
| 254 | `FS_RENAME` rename canonical paths inside writable namespace view |
| 255 | `FS_UNLINK` unlink canonical path inside writable namespace view |
| 257 | `FS_RESOLVE` resolve canonical virtual path through namespace mounts (need READ/WRITE) |
| 258 | `NS_COMPOSE` compose new namespace capability from bounded mount specs |
| 259 | `FS_BIND` bind SEND/RECV FS-service endpoint caps for legacy-caller bridge |
| 260/261 | `DEV_COUNT`/`DEV_INFO` enumerate kernel device registry (devmgr cap) |
| 262 | `DEV_CLAIM` claim device with explicit MMIO/IRQ/DMA/queue/reset rights |
| 263 | `DEV_MMIO_MAP` map granted device window into user address space |
| 264/265 | `DEV_DMA_ALLOC`/`DEV_QUEUE_ALLOC` allocate pinned grant-mapped buffers |
| 266/267 | `DEV_IRQ_BIND`/`DEV_IRQ_ACK` bound device IRQ line |
| 268 | `DEV_FAULT_INFO` read platform IOMMU fault record |
| 269/270 | `DEV_RELEASE`/`DEV_RESET` quiesce/revoke or reset device |
| 240-246 | socket, connect, send, recv, bind, sendto, recvfrom |

Native `SIGPROCMASK` (41) and `SIGRETURN` (13) operate on the calling Thread;
signal handlers and pending sets remain Flow/process-wide. Linux compatibility
`rt_sigprocmask`, `sigaltstack` and `rt_sigreturn` likewise use the current
Linux Thread. `THREAD_CREATE` with `FINTE_THREAD_CREATE_RESTRICT`
(a3 bit 0) accepts the calling Thread's visible capability slot mask in a4
and rights ceiling in a5; both are intersected with the creator's restrictions
and inherited by child Threads. `finte_cap_check` returns effective narrowed
rights, installs narrow to the ceiling in visible slots, and hidden slots
cannot be dropped/masked/revoked. Supported feature mask is `0x7ffff`
including `THREAD_CAPS` (bit 15), `NS_MOUNTS` (bit 16), `FS_BRIDGE`
(bit 17) and `IPC_CAP_MSG` (bit 18, extended `IPC_RECV_CAP` data+cap form).

The v1.0 convention returns a single result register: non-negative success
values, negative failures (`-1` commonly; capability/service calls may return
negative `FINTE_ERR_*` statuses). Some Linux-persona functions translate this
into `errno`-style behavior. The native user library wraps the common calls;
`ABI_INFO` negotiation is described above and the packaged SDK is documented
in `docs/sdk.md`.

Native startup roles (`fproc_role_t`) grant explicit namespace/console
capabilities and a kernel-managed per-launch FS service binding: apps get
read-only root view + read/write console, shell gets writable root + console,
admin adds namespace control, Linux uses its explicit policy, and `init` gets
read-only root namespace + write-only console plus cap 2 device-manager
capability (CONTROL|GRANT) for delegating device resource grants to a
user-space driver host and cap 3 scoped writable namespace rooted at `/tmp`
for delegating write/rename/unlink to the policy-marked `writable` filesystem
service (its per-launch service view is read-only root plus writable `/tmp`).
The root namespace remains read-only; fs-service write paths are restricted to
the delegated view. Runtime path calls on unbound flows fail closed.
Native user process Flows are created in Parallel mode so native Threads may
run concurrently; Linux `clone(CLONE_VM)` threads are sibling Threads in the
same Parallel Flow (shared process/address space/fds, private copied
capability tables/FS bindings and per-Thread TLS/signal state, bounded by the
8-Thread Flow limit).
The user-space init/service supervisor (`src/user/init.c`) uses syscalls 15/16/
17/34/35/215/216/217/218/219 plus fork/exec/waitpid/kill to create paired
endpoint channels, exchange tagged RPC request/replies, observe peer death and
supervise services with narrowed capability bundles. Service registration and
lookup require a readable namespace capability scope (otherwise
`FINTE_ERR_PERM`), and lookup checks endpoint liveness so a dead service peer
fails closed before unregistration.

Syscall 221 (`SERVICE_AUDIT`) takes one user output pointer and copies
`{registers, updates, unregisters, lookups, lookup_denied, owner_exits}`.

Syscall 222 (`ABI_INFO`) arguments: `a0` = requested major (`0` = query
current, `1` = native ABI v1), `a1` = user pointer to `finte_abi_info_t`,
`a2` = output size (`>= 48`, `<= 4096`), `a3` = required feature mask. It
rejects unknown majors, unsupported feature bits and too-small/oversized
buffers (`-1`); on success it writes the 48-byte structure (magic
`0x46494E5445414249`, kernel release packed in `kernel_version`, ABI 1.0,
pointer_bits 64, page_size 4096, max_syscall 270, feature bits 0x7ffff) and
zero-fills trailing bytes up to `a2`. Userlib wrappers are `finte_abi_query`,
`finte_abi_query_ex` and `finte_abi_require` in `<finte_abi.h>`.

### Native register convention (frozen v1.0)

| Architecture | Entry | Syscall number | Arguments (0..5) | Result |
| --- | --- | --- | --- | --- |
| x86_64 | `int 0x80` | `rax` | `rdi`, `rsi`, `rdx`, `r10`, `r8`, `r9` | `rax` |
| AArch64 | `svc #0` | `x8` | `x0`, `x1`, `x2`, `x3`, `x4`, `x5` | `x0` |

Native processes are 64-bit little-endian LP64 with 4 KiB pages and 16-bit
capability-table indices. `FINTE_SYS_*` numbers in `src/include/finte/abi.h`
(packaged as SDK `<finte_abi.h>`) are never reused; `FINTE_ABI_MAX_SYSCALL` is
270. The optional low-level SDK helper in `include/syscall.h` encodes this
convention directly.

Syscall 218 (`CHAN_ENDPOINT_CREATE`) arguments: `rights_a`, `rights_b`
(non-zero subset of `SEND|RECV|CONTROL|GRANT`, zero defaults to all four),
`capacity`, and a user pointer to `int pair[2]`. It installs `pair[0]` and
`pair[1]` in the caller Thread. Endpoint 215/216 data messages are capped at
`FINTE_MSG_DATA` (32) bytes; `IPC_RECV_CAP` (213) takes an optional tag-out
pointer in `a1`, and `IPC_SEND_CAP` (212) takes an optional tag in `a2`.
When `a2 != 0`, `IPC_RECV_CAP` uses its additive extended form: `a2` is a data
buffer pointer, `a3` its length, and `a4` an `int *` receiving the first
attached capability slot or `-1`; it returns the copied data length and writes
the optional tag to `a1` (`IPC_CAP_MSG` feature bit 18). Existing cap-only
callers pass `a2 == 0` and keep the original behavior.

The kernel launcher binds a per-launch filesystem service's client request and
reply endpoint caps at reserved slots `FINTE_ABI_FS_BRIDGE_REQ_CAP` (30) and
`FINTE_ABI_FS_BRIDGE_REP_CAP` (31) in the launched Flow's primary Thread;
`FS_BIND` (259) accepts explicit request/reply endpoint caps in the calling
Thread and validates `SEND`/`RECV` rights. Thread creation/fork copies the
binding into the new Thread's private table, and exec preserves the executing
Thread's binding. Kernel-bridge requests carry a private reply endpoint
capability using the extended `IPC_RECV_CAP` form, so concurrent bound Threads
receive isolated replies.

## 3. ABI v1.0 properties

- **Bitness/layout:** 64-bit little-endian LP64, 4 KiB page size, 64-bit
  pointers, 16-bit capability indices, fixed-width user structures with natural
  alignment; see `FINTE_ABI_*` constants in `<finte_abi.h>`.
- **Register convention:** frozen in the table above; x86_64 uses `int 0x80`,
  AArch64 uses `svc #0`.
- **Error contract:** ring-3 syscalls use one result register. Successful
  results are non-negative; failures are negative (`-1` is the common sentinel
  and capability/service APIs may return negative `FINTE_ERR_*` statuses).
  Freestanding libc wrappers normalize failures to `-1`/`NULL`/`EOF` for C
  callers. The kernel’s internal `fret_t { status, detail, value }` keeps
  status and value separate for trusted/control-plane APIs and is not exposed
  as a ring-3 result layout in v1.0.
- **User pointers:** validated per process address space by copy-in/out
  before kernel dereference; null/bad pointers fail. Kernel pointers are never
  returned unless explicitly part of a mapping contract.
- **Versioning:** `FINTE_ABI_MAJOR.MINOR` is independent of the kernel release
  (`FINTE_VERSION_*`). `ABI_INFO` rejects unknown requested majors/feature
  bits/short buffers; within a major, changes are additive and preserve field
  offsets, syscall numbers, rights bits and status semantics. Breaking changes
  require a new major.
- **Structures:** `finte_abi_info_t` is 48 bytes with magic/version/struct_size
  and zero-filled tail for larger callers. Existing v1.0 legacy structures
  (`fcap_info_t`, `fflow_info_t`, `fchan_info_t`, `fstat`/`fs_stat_t`, endpoint
  flags, device structures) keep their documented fixed layouts; new structures
  must carry version/size fields.
- **Verbs:** the kernel verb table (`finte_syscall`, verbs 0-23) remains the
  internal/control-plane ABI used by the kernel self-check and demos; new
  userlands use the numbered native syscall surface and capability API.

## 4. Capability ABI (v1.0)

Finte follows default-deny, explicit capability authority. Handles are
generation-checked identifiers, never authority; operations take indices into
the calling Thread’s private 32-slot capability table. Each Thread receives a
copy of its creator's table at `THREAD_CREATE`/fork (with intersected slot and
rights restriction masks); drops/installs are Thread-local, and hidden entries
remain inaccessible. Duplicate/grant/attachment may only reduce rights;
channel attachments and service registration require `FINTE_R_GRANT` on the
source cap.

Frozen rights (`src/include/finte/base.h`): bits 0-7 core
`READ|WRITE|SEND|RECV|EXEC(reserved)|GRANT|CONTROL|SIGNAL`; bits 8-13 device
resource `MMIO|IRQ|DMA|QUEUE|RESET|POWER`. Per-object allowed-rights masks are
enforced at install (`src/core/cap.c`): Console `READ|WRITE|CONTROL|GRANT`;
Channel/Endpoint `SEND|RECV|CONTROL|GRANT`; Arena `READ|WRITE|CONTROL|GRANT`;
Flow `READ|CONTROL|GRANT|SIGNAL`; Flow-group `READ|CONTROL|GRANT`;
File/Dir/Namespace `READ|WRITE|CONTROL|GRANT`; Device `DEVICE_RES|CONTROL|
GRANT`; Device-manager `CONTROL|GRANT`.

Native operations: `CAP_DROP` (34), `CAP_MASK_TYPE` (35), verb `CAP_REVOKE`
(node-wide epoch advance), service discovery (`15/16/17/221`), paired
endpoint/Channel ops (`210-219`), Flow-group/Thread/Flow control (`223-229`,
`231-238`), filesystem service (`250-255`) and device manager (`260-270`).
Thread creation copies the creator Thread's capability table and FS binding
with node references and intersected restrictions; fork/clone copies the
creating Thread's table, masks and FS binding into the child Flow's primary
Thread; exec preserves the executing Thread's capabilities/binding and closes
`FD_CLOEXEC` descriptors; no ambient grants are added by exec. Owner exit
before reap removes services, closes endpoints (`peer_dead`), revokes device
grants and releases process maps/fds. Namespace scope gates path/service
discovery. Transitive revocation domains/move semantics remain future work.

## 5. Layout/version rules

1. User-visible structs use fixed-width fields with natural alignment; the
   frozen v1.0 sizes/layouts are tested by the host `ABI contract` test.
2. `finte_abi_info_t` fields are ordered magic, kernel_version, abi_major,
   abi_minor, struct_size, pointer_bits, page_size, max_syscall, features,
   flags (48 bytes total). Future fields append at the end; kernel zero-fills
   requested tail bytes.
3. `ABI_INFO` rejects `a2 < sizeof(finte_abi_info_t)`, `a2 > 4096`, unknown
   `a0` majors, and `a3` bits outside `FINTE_ABI_SUPPORTED_FEATURES`.
4. Existing legacy structs do not retroactively grow version headers within
   major 1; they are frozen as documented in `docs/abi.md`. New structures
   must start with explicit size/version metadata.

## 6. Migration notes (0.0.x → ABI v1.0)

- All pre-v1 native syscall numbers and existing structure layouts were kept;
  no renumbering was performed.
- Added syscall 222 `ABI_INFO`, `src/include/finte/abi.h`, SDK package and
  startup negotiation helpers. Existing in-tree programs that do not call
  `ABI_INFO` continue to work.
- SDK consumers compile with only `build/finte-sdk/include` and link the
  packaged archive/linker script (`make sdk-test` enforces this and builds both
  x86_64 and aarch64 samples with `-Werror`).
- Applications requiring post-v1 features must check ABI major/minor and the
  corresponding `FINTE_ABI_FEATURE_*` bits with `finte_abi_require`.

## 7. Linux persona

The Linux persona is an experimental compatibility layer:

- it translates a small set of Linux syscall numbers;
- it provides a path namespace above the core's capability model;
- it is not Linux compatibility;
- it must not shape the native ABI;
- it should remain optional.

A useful Linux compatibility environment would also need process behavior,
signals, threads, file descriptors, synchronization and networking semantics.

## 8. Invariants

1. A syscall never trusts a raw user handle as authority.
2. A failed capability check returns an explicit error.
3. User pointers are validated before access.
4. A syscall does not silently truncate an argument without documenting it.
5. A syscall number keeps its meaning for the life of an ABI major version.
6. Compatibility layers do not change native syscall semantics.
7. Structure layout is fixed and tested across architectures.
8. Unknown ABI majors, unsupported feature bits and undersized ABI buffers are
   rejected rather than guessed.

## 9. Current limitations

- The native libc covers strings, formatted output, malloc and basic file/
  process/IPC wrappers, but is not POSIX-complete; the Thread wrapper starts
  one user entry per native Thread, with per-Thread TLS base via
  `THREAD_SET_TLS`/`THREAD_GET_TLS` and per-Thread signal masks via the raw
  `SIGPROCMASK` syscall (inherited by `THREAD_CREATE`), while pthread-level
  synchronization remains outside the bounded libc.
- Native Thread and Flow-Group lifecycle operations are exposed as ring-3
  verbs (`223-229`, `231-238`, TLS `239`/`256`) and `<thread.h>` wrappers;
  Flow handles are explicit capabilities, private per-Thread capability tables
  are copied from the creator at creation/fork, and per-Thread restriction
  masks are implemented via `THREAD_CREATE` flag bit 0 and
  `thread_create_restricted`; dedicated Thread objects/fault events remain
  future work.
- Ring-3 syscalls keep the single-register negative-error convention for v1.0;
  a separate status/value result structure is not exposed to user space yet
  (the kernel `fret_t` remains internal).
- The native per-syscall conformance matrix (`src/include/finte/syscall_matrix.h`, table in
  [docs/syscall-matrix.md](../../../docs/syscall-matrix.md)) executes all 101 published
  syscall numbers on x86_64 and arm64 through `src/user/conform.c` inside the
  process ABI suite; full semantic edge-case fuzzing of every syscall remains
  separate from this deterministic matrix.
- The Linux persona is in-kernel and experimental.

## 10. Open questions

- Whether Thread handles should gain dedicated Thread objects or stay
  Flow-scoped IDs; private per-Thread capability tables, per-Thread TLS base
  (`THREAD_SET_TLS`/`GET_TLS`), signal masks (`SIGPROCMASK`/`SIGRETURN`) and
  capability restriction masks (`THREAD_CREATE` flag bit 0, `THREAD_CAPS`
  feature bit) are already exposed in v1.0.
- Whether a future major adds an explicit status/value syscall/return pair.
- Native libc breadth, thread safety and runtime startup evolution.
- Compatibility strategy for additional filesystems/handles beyond the current
  object-bound file capabilities.
- Which compatibility layers are worth supporting after the native system is
  stable.

## 11. Test evidence

- Host `src/tests/test_main.c` (`ABI contract`): 32 host tests pass; verifies
  frozen constants, structure size/feature mask, every published `FINTE_SYS_*`
  number against the kernel `FPROC_SYS_*` definitions and the 101-entry
  canonical conformance matrix (unique numbers, both-architecture support and
  valid probe classes).
- `make abi-test` / `make arm64-test`: `conform.elf` executes the full
  101-syscall native matrix on x86_64 and arm64 and prints
  `[conform] matrix=101 arch=<arch> OK`; the `[abi]` summary requires
  `conform=OK`.
- `make sdk-test`: assembles `build/finte-sdk`, compiles
  `sdk/examples/abi_probe.c` for x86_64 and AArch64 using only SDK headers/
  archive/linker script with `-Werror`, boots the x86_64 SDK probe as shell-less
  init.elf and checks `abi query=OK abi=1.0 max=270`, `require=OK`,
  `reject=OK` (wrong major, unsupported feature, short buffer), `tail=OK`
  (zero-filled forward tail), `endpoints/tags=OK`, `namespace=OK`,
  `service audit=OK`, `flow=OK`, `[sdk] PASS`, `[boot] init SUCCESS`.
  The SDK probe requires `THREADS` and `FLOW_GROUPS` features and checks
  `flow_self_cap`/`flow_info_cap`.
- `make abi-test` / `make arm64-test`: the shared process ABI suite runs
  `thread.elf` (`[thread] OK`) checking native Thread create/join/exit codes,
  per-Thread TLS base isolation, private capability-table drop/install
  isolation, blocked signal-mask inheritance/isolation across scheduler
  switches, process exit and fatal-fault sibling cancellation, Flow
  self-cap/info and capability-checked Flow/Group suspend/resume/terminate over
  a transferred child Flow capability (`abi] ... thread=OK ...`). `make linux-test` runs `linux-sigthread.elf`
  (`[linux-sigthread] perthread=1 OK`) for Linux-compat per-Thread mask and
  altstack isolation.
- `make init-test` / `make driver-test`: `[init] abi=OK` plus tagged RPC,
  endpoints and services; `make arm64-test`: arm64 `[init] abi=OK` and
  `arm64 self-check: PASS (9 sections, 435 checks)`.
- `make qemu-test`, `make qemu-uefi-test`, `make abi-test`, `make usersh-test`,
  `make linux-test`, `make arm64-uefi-test`: native process/ELF/libc/register
  paths and compatibility regression gates.
