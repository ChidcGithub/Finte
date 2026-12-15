# Native ABI v1.0

> **Status:** Frozen native ABI baseline v1.0 (kernel release `0.0.2`).
> Syscall numbers, capability rights/object masks, frozen structure layouts
> and the architecture register convention are published in `finte_abi.h` and
> the packaged SDK (`make sdk`). The Linux persona remains a separate,
> experimental compatibility surface.
>
> **Normative for:** handles, capability/status semantics, native syscall
> numbers and structures, ABI versioning/negotiation and migration notes.
> See [fnka/kernel/syscall-abi.md](fnka/kernel/syscall-abi.md) for the full
> syscall/register contract and [sdk.md](sdk.md) for the SDK/app contract.

The ABI has one purpose: make authority and data movement explicit without turning every operation into a path lookup or an `ioctl` multiplexer.

For the target mechanism contracts, see the [FNKA contract set](fnka/README.md).

## ABI version and negotiation (v1.0)

The **native ABI version (`FINTE_ABI_MAJOR.MINOR`, currently `1.0`) is
independent of the kernel release version** (`FINTE_VERSION_*`, currently
`0.0.2`). `src/include/finte/abi.h` (`<finte_abi.h>` in the SDK) publishes the
frozen constants and the negotiation structure:

```c
#define FINTE_ABI_MAJOR 1u
#define FINTE_ABI_MINOR 0u
#define FINTE_ABI_MAGIC 0x46494E5445414249ull /* "FINTEABI" */
#define FINTE_ABI_INFO_SIZE 48u
#define FINTE_ABI_POINTER_BITS 64u
#define FINTE_ABI_PAGE_SIZE 4096u
#define FINTE_ABI_MAX_SYSCALL 270u

typedef struct finte_abi_info {
    unsigned long long magic;
    unsigned long long kernel_version;  /* kernel release, major<<16|minor<<8|patch */
    unsigned abi_major;
    unsigned abi_minor;
    unsigned struct_size;
    unsigned pointer_bits;              /* 64 */
    unsigned page_size;                 /* 4096 */
    unsigned max_syscall;               /* 270 */
    unsigned features;                  /* FINTE_ABI_FEATURE_* mask */
    unsigned flags;                     /* must be 0 in v1.0 */
} finte_abi_info_t;
```

Syscall `222` (`FINTE_SYS_ABI_INFO`) arguments:

| Arg | Meaning |
| --- | --- |
| `a0` | requested ABI major (`0` = query current, or `1`) |
| `a1` | user pointer to `finte_abi_info_t` output |
| `a2` | output buffer size in bytes (`>= 48`, `<= 4096`) |
| `a3` | required feature mask (`FINTE_ABI_FEATURE_*`) |

The kernel rejects an unknown requested major, any unsupported required
feature bit, or a too-small/oversized output buffer (returning `-1`). On
success it writes the 48-byte structure and zero-fills trailing bytes up to
`a2` for forward-compatible larger callers. Feature bits in v1.0:
`CAPABILITIES` (0), `CHANNELS` (1), `ENDPOINTS` (2), `TAGS` (3),
`SERVICE_DISCOVERY` (4), `SERVICE_AUDIT` (5), `FS_SERVICE` (6), `DEVICES` (7),
`SIGNALS` (8), `MMAP` (9), `PIPES` (10), `NETWORK` (11), `SWAP` (12),
`THREADS` (13), `FLOW_GROUPS` (14), `THREAD_CAPS` (15), `NS_MOUNTS` (16),
`FS_BRIDGE` (17), `IPC_CAP_MSG` (18) (supported mask `0x7ffff`).
`IPC_CAP_MSG` reports the extended `IPC_RECV_CAP` form that receives message
data and an optional attached capability together.
Userlib exposes `finte_abi_query`, `finte_abi_query_ex` and
`finte_abi_require` (`make sdk-test` and init selftests exercise positive and
negative negotiation on x86_64 and arm64).

Versioning and migration rules:

- Within ABI major 1, changes are additive: syscall numbers/rights bits/status
  semantics and existing structure field offsets never change; new syscalls
  and feature bits are added with new numbers and require `ABI_INFO` checks.
- Breaking changes require a new ABI major (unknown majors are rejected by
  `ABI_INFO`); syscall numbers are never reused for different semantics.
- New user-visible structures must include version/size fields; the v1.0
  legacy structures (`fcap_info_t`, `fchan_info_t`, `fs_stat_t`, device/endpoint
  structs) keep the frozen layouts documented below and must not be reordered.
- Pre-v1 `0.0.x` native syscall numbers/layouts were preserved into v1.0; the
  migration adds `ABI_INFO` (222), the frozen `finte_abi.h` header, and the
  packaged SDK (`make sdk`). Application startup should call
  `finte_abi_require` with the major/minor/features it uses.

## Handles

```c
typedef uint64_t fhandle_t;
```

Layout:

```
bits 63..32   generation
bits 31..0    slot + 1
```

- `0` is invalid.
- `finte_handle_make(slot, gen)` constructs a handle.
- A stale handle fails `finte_node_get` because the generation no longer matches.
- Handles are not capabilities. A flow that somehow obtains a handle value still cannot operate on it without a cap.

## Status and value

```c
typedef struct fret {
    int32_t status;    // 0 or negative FINTE_ERR_*
    uint32_t detail;   // reserved
    uint64_t value;    // result, or 0 on error
} fret_t;
```

There is no global `errno`. Status values:

| status | value | meaning |
| --- | ---: | --- |
| `FINTE_OK` | 0 | success |
| `FINTE_ERR_INVAL` | -1 | bad argument |
| `FINTE_ERR_NOENT` | -2 | no such object/cap |
| `FINTE_ERR_NOMEM` | -3 | out of memory/table space |
| `FINTE_ERR_PERM` | -4 | capability lacks the required right |
| `FINTE_ERR_BUSY` | -5 | object busy |
| `FINTE_ERR_AGAIN` | -6 | would block (nonblocking call) |
| `FINTE_ERR_LIMIT` | -7 | table limit reached |
| `FINTE_ERR_IO` | -8 | I/O failure |
| `FINTE_ERR_DEADLOCK` | -9 | all flows blocked, no sleepers |
| `FINTE_ERR_NOSYS` | -10 | verb not implemented |
| `FINTE_ERR_FAULT` | -11 | invalid pointer |
| `FINTE_ERR_RANGE` | -12 | offset/size out of range |
| `FINTE_ERR_EXIST` | -13 | name already exists |
| `FINTE_ERR_TYPE` | -14 | node type does not match the verb |
| `FINTE_ERR_STATE` | -15 | operation invalid in this state |
| `FINTE_ERR_EOF` | -16 | channel is closed and drained |

`FINTE_ERR_*` constants are already negative. Functions that return an `int` use the same negative values on failure and `>= 0` on success (a cap index or a count).

## Capability rights

```c
#define FINTE_R_READ    (1u << 0)
#define FINTE_R_WRITE   (1u << 1)
#define FINTE_R_SEND    (1u << 2)
#define FINTE_R_RECV    (1u << 3)
#define FINTE_R_EXEC    (1u << 4)   // reserved
#define FINTE_R_GRANT   (1u << 5)
#define FINTE_R_CONTROL (1u << 6)   // FLOW_WAIT, CHAN_CLOSE, Flow/Group control
#define FINTE_R_SIGNAL  (1u << 7)   // Flow signal capability
#define FINTE_R_MMIO    (1u << 8)   // device BAR/window mapping
#define FINTE_R_IRQ     (1u << 9)   // device IRQ bind/ack
#define FINTE_R_DMA     (1u << 10)  // pinned DMA window allocation
#define FINTE_R_QUEUE   (1u << 11)  // device queue page allocation
#define FINTE_R_RESET   (1u << 12)  // device reset/quiesce
#define FINTE_R_POWER   (1u << 13)  // power management (reserved)
```

A cap with rights `0` is legal and useful for tests: it proves that possessing a reference is not the same as possessing authority.

## Verbs

```c
fret_t finte_syscall(fflow_t *flow, uint32_t verb, const uint64_t args[6]);
```

| # | verb | args | result |
| ---: | --- | --- | --- |
| 0 | `NOP` | — | 0 |
| 1 | `SYS_INFO` | — | `major<<16 \| minor<<8 \| patch` |
| 2 | `CAP_INFO` | `cap`, `out*` | 0; fills `fcap_info_t` |
| 3 | `CAP_DUP` | `cap`, `rights` | new cap index |
| 4 | `CAP_DROP` | `cap` | 0 |
| 5 | `CAP_GRANT` | `flow_cap`, `src_cap`, `rights` | cap index in target flow |
| 6 | `CHAN_SEND` | `cap`, `msg*`, `flags` | 0 |
| 7 | `CHAN_RECV` | `cap`, `msg*`, `flags` | 0 |
| 8 | `CHAN_INFO` | `cap`, `out*` | 0; fills `fchan_info_t` |
| 9 | `FLOW_YIELD` | — | 0 (after resume) |
| 10 | `FLOW_EXIT` | `code` | does not return |
| 11 | `FLOW_INFO` | `out*` | 0; fills `fflow_info_t` |
| 12 | `FLOW_FUEL` | `out*` | 0; writes remaining fuel |
| 13 | `ARENA_ALLOC` | `cap`, `size`, `align`, `out*` | 0; writes offset |
| 14 | `ARENA_FREE` | `cap`, `offset` | 0 |
| 15 | `CONSOLE_WRITE` | `cap`, `buf`, `len` | bytes written |
| 16 | `FILE_READ` | `cap`, `offset`, `buf`, `len` | bytes read |
| 17 | `CLOCK_NOW` | `out*` | 0; writes nanoseconds |
| 18 | `SYS_STATS` | `out*` | 0; fills `fstats_t` |
| 19 | `SYS_DUMP` | — | 0 (prints to console) |
| 20 | `FLOW_WAIT` | `flow_cap` | 0 after target exit |
| 21 | `CHAN_CLOSE` | `cap` | 0; remaining messages drain, then `EOF` |
| 22 | `FILE_WRITE` | `cap`, `offset`, `buf`, `len` | bytes written |
| 23 | `CAP_REVOKE` | `cap` | 0; advances the object's revocation epoch |

### Required rights

| verb | required right | node type |
| --- | --- | --- |
| `CHAN_SEND` | `SEND` | channel |
| `CHAN_RECV` | `RECV` | channel |
| `CHAN_INFO` | any valid cap | channel |
| `CONSOLE_WRITE` | `WRITE` | console |
| `FILE_READ` | `READ` | file |
| `FILE_WRITE` | `WRITE` | file |
| `ARENA_ALLOC/FREE` | `WRITE` | arena; scoped caps stay inside their page range |
| `CAP_GRANT` (on target) | `GRANT` | flow |
| `FLOW_WAIT` | `CONTROL` | flow |
| `CHAN_CLOSE` | `CONTROL` | channel |
| `CAP_DUP` | any valid cap | any |
| `CAP_REVOKE` | `CONTROL` | any; advances node epoch so other copies become stale |

A grant may not add rights the source cap does not have. `CAP_DUP` follows the same rule.
Capability installation validates a per-object allowed-rights mask. Channel
capability attachments and service registration require `FINTE_R_GRANT` on the
source capability. `CAP_REVOKE` keeps the caller's capability current and
invalidates other copies node-wide; transitive revocation domains remain open.
Native ring-3 `cap_drop` (34) and `cap_mask_type` (35) are documented in
[userlib.md](userlib.md).

Arena caps may be **page-scoped**: the core installs one with a page-aligned
`offset` and `length`, and `CAP_INFO` reports `FINTE_CAP_SCOPED` plus the
window. Scoped `ARENA_ALLOC` stays inside that window; a whole-arena cap
cannot allocate or free inside it.

### Capability ABI rules (v1.0)

- **No ambient authority.** New Flows start with an empty primary-Thread
  capability table; each Thread owns a private 32-slot table copied from its
  creator at `THREAD_CREATE` (drops and installs are Thread-local). Launcher
  roles install explicit bundles into the launched Flow's primary Thread (apps:
  read-only namespace + RW console; shell: writable namespace + console; init:
  read-only root namespace + write-only console + device-manager cap + a
  scoped `/tmp` writable namespace view used only for explicit
  filesystem-service delegation; Linux: its own explicit policy).
- **Indices are authority, handles are not.** Kernel objects have
  generation-checked `fhandle_t` identifiers, but user operations always take
  16-bit indices in the caller’s Thread capability table. Indices are local to
  a Thread and never accepted across processes or sibling Threads.
- **Rights are monotonic.** `FINTE_R_*` rights are frozen in this ABI: bits 0-7
  core (`READ`, `WRITE`, `SEND`, `RECV`, `EXEC` reserved, `GRANT`, `CONTROL`,
  `SIGNAL` reserved), bits 8-13 device resources (`MMIO`, `IRQ`, `DMA`,
  `QUEUE`, `RESET`, `POWER`). `CAP_DUP`/`CAP_GRANT`/channel attachments may
  only narrow rights; attachments and service registration require
  `FINTE_R_GRANT` on the attached/registered capability. Per-object allowed
  masks are enforced at install: Channel raw caps allow `SEND|RECV|CONTROL|
  GRANT`; Endpoint caps allow the same; Flow caps allow `READ|CONTROL|GRANT|
  SIGNAL`; Flow-group caps allow `READ|CONTROL|GRANT`; Device caps allow
  resource bits plus `CONTROL|GRANT`; Device-manager caps allow
  `CONTROL|GRANT`; namespaces allow `READ|WRITE|CONTROL|GRANT`;
  files/dirs/arenas/flows/console/free nodes use their documented masks in
  `src/core/cap.c`.
- **Revocation.** `CAP_REVOKE` (verb 23; native capability revoke support)
  advances a node’s epoch, invalidating other copies node-wide while keeping
  the caller’s cap current; device release/owner exit advances the device node
  epoch. Transitive revocation domains remain future work.
- **Inheritance.** Thread creation copies the creator Thread's table by value
  with node refs, intersects slot/rights restrictions (hidden entries remain
  in the copy but stay unusable), and copies the creator's FS-service binding.
  Fork/clone copies the creating Thread's table, restriction masks and FS
  binding into the child Flow's primary Thread. Exec preserves the executing
  Thread's capabilities and binding and drops `FD_CLOEXEC` descriptors. No
  exec-time ambient grants are added.
- **Services and endpoints.** Service registration/lookup requires a readable
  namespace scope, stores owner PID/scope, exposes narrowed client rights,
  fails closed when an endpoint peer dies, and supports audit counters.
  Paired endpoint caps wrap one Channel with independent rights and
  close/peer-death notification; queued attachments are released with the
  Channel.
- **Devices.** A `FINTE_NODE_DEVMGR` cap claims a device with an explicit
  subset of `MMIO|IRQ|DMA|QUEUE|RESET|POWER`; only granted windows are
  mapped/allocated and owner exit revokes them. See `device.h`/`services.md`.
- **Conformance matrix.** Every published syscall number is enumerated once
  in `src/include/finte/syscall_matrix.h` with x86_64+arm64 support and a
  deterministic probe class; the per-number table is
  [docs/syscall-matrix.md](syscall-matrix.md). `src/user/conform.c`
  (`conform.elf`) executes the full matrix on both architectures inside the
  process ABI suite, and `tools/check_docs.py`/`ABI contract` keep the
  header, kernel dispatcher, Linux ring-3 enum handlers and documentation in
  sync.

## Structures

```c
typedef struct fcap_info {
    uint32_t type;
    uint32_t rights;
    uint64_t handle;
    uint64_t aux;
    uint64_t offset;   /* scoped arena window */
    uint64_t length;
    uint32_t flags;    /* FINTE_CAP_SCOPED */
    uint32_t pad;
} fcap_info_t;

typedef struct fflow_info {
    uint64_t handle;
    uint32_t state;           /* FREE..TERMINATING; DEAD is terminal */
    uint32_t persona;
    uint32_t fuel;            /* shared remaining Flow Fuel */
    uint32_t fuel_max;
    uint32_t caps;
    uint32_t pad;
    char name[24];
    uint32_t mode;            /* 0 = Serial, 1 = Parallel */
    uint32_t threads;         /* live Thread records owned by the Flow */
    uint32_t live_threads;    /* started Threads not yet exited */
    uint32_t running_threads; /* Threads currently executing on a CPU */
    uint32_t flags;           /* bit 0 suspended, bit 1 terminating */
    uint32_t pad2;
} fflow_info_t;

typedef struct fchan_info {
    uint64_t handle;
    uint32_t capacity;
    uint32_t count;
    uint32_t closed;
    uint32_t pad;
    uint64_t sent;
    uint64_t received;
    uint64_t waiting_send;
    uint64_t waiting_recv;
    char name[24];
} fchan_info_t;
```

`fstats_t` contains global counters (syscalls, flows, context switches, messages, caps, fuel, epochs, console bytes, deadlocks, live objects). `fflow_stats_t` contains the per-flow subset.

## Messages

```c
typedef struct fmsg {
    uint32_t tag;
    uint16_t len;          // 0..32
    uint8_t cap_count;     // 0..2
    uint8_t flags;
    uint16_t caps[2];      // sender-local cap indices
    uint32_t reserved;
    uint8_t data[32];
} fmsg_t;
```

- `flags` currently only carries `FINTE_MSG_NONBLOCK` for the operation.
- `len` is validated against 32.
- `cap_count` is validated against 2.
- On send, each referenced cap is validated and the queue takes a duplicate reference. The sender keeps its cap.
- On receive, each queued cap is installed into the receiver's table and `out->caps[i]` is replaced with the receiver-local index.
- If the receiver has fewer than `cap_count` free slots, receive returns `FINTE_ERR_NOMEM` without consuming the message.
- Data bytes are copied into the 48-byte ring entry. Bulk data should use an arena cap.

## Blocking and nonblocking

- `fx_send`, `fx_recv`, `fx_send_msg`, `fx_recv_msg` block.
- `fx_try_send`, `fx_try_recv` set `FINTE_MSG_NONBLOCK` and return `FINTE_ERR_AGAIN` when the operation would block.
- Blocking is cooperative: the calling Thread is marked `BLOCKED`, placed on the channel's wait list, and switches to the scheduler. The Flow state is derived from its Thread set (`SUSPENDED`/`TERMINATING` override the aggregate); in a multi-Thread Flow other Threads may remain runnable.
- A successful send/receive wakes one waiter.
- `CHAN_CLOSE` marks the channel closed and wakes every waiter. Already-queued messages can still be received; once the ring is empty, receive returns `FINTE_ERR_EOF`. Send returns `FINTE_ERR_STATE`.
- If all flows are blocked and there are no sleepers, the scheduler returns `FINTE_ERR_DEADLOCK`.

## Flow and scheduling ABI

`finte_flow_create(name, program, fuel, persona)` creates a serial Flow with an empty cap table and one primary Thread (public ID 1). `finte_flow_create_mode(name, program, fuel, persona, mode)` selects `FINTE_FLOW_MODE_SERIAL` (0) or `FINTE_FLOW_MODE_PARALLEL` (1); the mode is immutable. `finte_flow_start(handle)` allocates Thread stacks/contexts, takes a scheduler reference per started Thread, and enqueues them through the Serial/Parallel path.

Flow states (`fflow_info_t.state`): `FREE=0`, `READY=1`, `RUNNING=2`,
`BLOCKED=3`, `SLEEPING=4`, `THROTTLED=5`, `DEAD=6` (terminal/terminated),
`CREATED=7`, `SUSPENDED=8`, `TERMINATING=9`. `FLOW_INFO` also reports `mode`,
`threads`, `live_threads`, `running_threads` and `flags` bit 0 suspended /
bit 1 terminating.

Core lifecycle APIs (`finte_flow_thread_create/join`,
`finte_flow_suspend/resume/terminate`, `finte_flow_cancelled`,
`finte_flow_running_threads`, Flow Group create/add/remove/suspend/resume/
terminate/count) are exposed to native user space through capability-checked
syscall verbs and `<thread.h>` wrappers:

| Syscall | Arguments | Result |
| ---: | --- | --- |
| 231 `THREAD_CREATE` | `entry`, `arg`, `stack_top`, `flags`, `cap_slots`, `cap_rights` | new Thread ID (>0) or -1 |
| 232 `THREAD_JOIN` | `tid`, `out_code*` | 0 after exit or -1; writes per-Thread exit code |
| 233 `THREAD_EXIT` | `code` | does not return; exits calling Thread only |
| 234 `FLOW_SELF_CAP` | `rights` | cap slot for caller's Flow (`READ\|CONTROL\|SIGNAL\|GRANT` subset) |
| 235 `FLOW_INFO_CAP` | `flow_cap`, `out*` | 0; fills `finte_flow_info_t` (80 bytes) |
| 236 `FLOW_SUSPEND_CAP` | `flow_cap` | 0 or -1 (requires `CONTROL`) |
| 237 `FLOW_RESUME_CAP` | `flow_cap` | 0 or -1 (requires `CONTROL`) |
| 238 `FLOW_TERMINATE_CAP` | `flow_cap`, `code` | 0 or -1 (requires `CONTROL`; self unwinds immediately) |
| 239 `THREAD_SET_TLS` | `base` | 0 or -1; sets calling Thread's user TLS base (0 or user window) |
| 256 `THREAD_GET_TLS` | — | current Thread's user TLS base or -1 |
| 223 `FLOW_GROUP_CREATE` | — | cap slot for a new Flow Group (`READ\|CONTROL\|GRANT`) |
| 224 `FLOW_GROUP_ADD` | `group_cap`, `flow_cap` | 0 or -1 (requires `CONTROL` on both) |
| 225 `FLOW_GROUP_REMOVE` | `group_cap`, `flow_cap` | 0 or -1 (requires group `CONTROL`) |
| 226 `FLOW_GROUP_COUNT` | `group_cap` | member count or -1 (requires `READ`) |
| 227/228 `FLOW_GROUP_SUSPEND`/`RESUME` | `group_cap` | 0 or -1 (requires group `CONTROL`) |
| 229 `FLOW_GROUP_TERMINATE` | `group_cap`, `code` | 0 or -1 (requires group `CONTROL`; calling-Flow member exits last) |

`finte_flow_info_t` mirrors `fflow_info_t` exactly (80 bytes): `handle`,
`state`, `persona`, `fuel`, `fuel_max`, `caps`, `pad`, `name[24]`, `mode`,
`threads`, `live_threads`, `running_threads`, `flags` and `pad2`. `caps`
reports the queried Thread's capability-table count (the calling Thread for
the caller's own Flow; the target Flow's primary Thread for
`FLOW_INFO_CAP`). `THREAD_CREATE`
accepts an executable user entry, a 16-byte-aligned writable user stack
boundary and `arg` delivered in the first argument register; raw entries must
not return (call `THREAD_EXIT`) while the `<thread.h>` wrapper supplies a
trampoline that calls `fn(arg)` and exits the Thread with code 0. Thread IDs
are 1-based; new Threads receive the next free ID + 1. Threads share their
Flow's address space and file table but each Thread owns a private 32-slot
capability table copied from its creator (plus a copy of the creator's
FS-service binding); creating a Thread grants no authority, and drops/installs
in one Thread do not affect siblings or the creator. `flags` bit 0
(`FINTE_THREAD_CREATE_RESTRICT`) enables per-Thread capability restrictions:
`cap_slots` (a4) is a 32-bit mask of Thread capability slots the Thread may
see, and `cap_rights` (a5) is a rights ceiling (`FINTE_R_*` subset of
`0x3fff`; invalid high bits are rejected). Restrictions are intersected with
the creator's own restrictions, inherited by child Threads and cannot be
widened; when bit 0 is clear, a4/a5 are ignored and the Thread inherits the
creator's restrictions. Hidden entries are still copied into the private
table but every capability check applies the slot mask and intersects stored
rights with the ceiling; `finte_cap_check` returns the effective narrowed
rights, grants/derived copies preserve only those rights, capability installs
choose visible free slots and narrow stored rights to the ceiling, and hidden
slots cannot be dropped/masked/revoked. `THREAD_CREATE` always inherits the
creator's blocked signal mask as well.
Each Thread has an independent user TLS base (`THREAD_SET_TLS`
239 / `THREAD_GET_TLS` 256; x86_64 IA32_FS_BASE / arm64 TPIDR_EL0) restored by
the scheduler on every Thread switch; a new Thread starts with TLS base 0 and
`thread_set_tls()` rejects non-user/out-of-range bases. Signal state is also
per Thread: `SIGPROCMASK` (41) reads/updates the calling Thread's blocked mask
and returns the old mask; `THREAD_CREATE` inherits the creator's blocked mask;
`SIGRETURN` (13) restores the calling Thread's saved trap frame and mask, and
signal delivery checks the current Thread's mask. Handlers and pending signals
remain process/Flow-wide; Linux-compatibility `sigaltstack` state is per
Linux Thread. Native user process
Flows and Linux process Flows are created in Parallel mode so Threads can
execute concurrently on SMP; Linux `clone(CLONE_VM)` creates sibling Threads
in the caller's Flow (shared process/address space/fds, private copied
capability table/FS binding and per-Thread TLS/signal state, bounded by the
8-Thread Flow limit). Linux Thread-only `exit` leaves siblings running while
`exit_group` terminates the whole Flow.
Process `exit` (`60`) and fatal user faults cancel all sibling Threads before
Flow finalization; `THREAD_EXIT` exits only the calling Thread. Suspension
parks Threads and skips dispatch/Fuel burn; termination cancels and reaps all
Threads before external quiescence returns. Flow Groups organize Flows without
granting authority; membership requires a target Flow capability carrying
`CONTROL`.

Native ring-3 additions for Thread/Flow/Flow-group control:
- syscalls `223`-`229` (`FLOW_GROUP_*`), `231`-`238` (`THREAD_*`,
  `FLOW_SELF_CAP`, `FLOW_INFO_CAP`, `FLOW_SUSPEND_CAP`, `FLOW_RESUME_CAP`,
  `FLOW_TERMINATE_CAP`) and `239`/`256` (`THREAD_SET_TLS`/`THREAD_GET_TLS`)
  expose the core Thread and Flow lifecycle plus per-Thread TLS base, signal
  state and capability restriction masks with capability/user-range checks;
  userlib wrappers live in `<thread.h>` (`thread_create_restricted`), and the
  ABI probe checks Flow self-cap/info. The `thread.elf`
  test in the x86/arm64 process ABI suite covers Thread create/join/exit
  codes, per-Thread TLS base isolation, blocked signal-mask inheritance and
  delivery isolation, slot/rights restriction isolation and nested-Thread
  inheritance across switches, process exit and fatal fault sibling
  cancellation, Flow suspend/resume/terminate and Flow Groups over a
  transferred child Flow capability;
- syscall `15` (`SERVICE_REG`) accepts an optional `a3` client-rights mask so a
  supervisor can register a channel endpoint exposing only `SEND`/`RECV` to
  lookup callers while retaining `GRANT` locally (`service_register_rights`);
- syscall `214` (`CHAN_CREATE`) creates a raw channel capability for a
  process holding a readable namespace capability (default rights
  `SEND|RECV|GRANT|CONTROL`, bounded capacity);
- syscalls `215`/`216` (`IPC_SEND_TAG`/`IPC_RECV_TAG`) send/receive a tagged
  message (32-bit tag; `IPC_SEND_CAP`/`IPC_RECV_CAP` also carry/read an
  optional tag) for request/reply correlation; `IPC_RECV_CAP` (213) retains
  its cap-only behavior when `a2==0`, and an additive extended form (`a2` =
  data buffer, `a3` = length, `a4` = `int *cap_out`) copies bounded message
  data, writes the optional tag to `a1`, and reports the first attached cap
  slot (or `-1`) for ring-3 services that receive capability-grant requests;
- syscall `218` (`CHAN_ENDPOINT_CREATE`) creates a paired endpoint channel
  (two `FINTE_NODE_ENDPOINT` capabilities with explicit rights and an output
  `int pair[2]`); syscall `217` (`CHAN_INFO`) reports queue counts and
  endpoint flags (`FCHAN_INFO_ENDPOINT`, `FCHAN_INFO_PEER_CLOSED`,
  `FCHAN_INFO_PEER_DEAD`); syscall `219` (`CHAN_CLOSE`) closes a raw Channel
  or one endpoint (peer observes close; endpoint release without close reports
  peer death). Service lookup requires a readable namespace scope and fails
  closed for dead endpoints; syscall `221` (`SERVICE_AUDIT`) copies the
  service register/update/unregister/lookup/denial/owner-exit counters to
  user space (`service_audit()`);
- filesystem service primitives `250` (`FS_NS_ROOT`), `251` (`FS_OPEN`),
  `252` (`FS_STAT`), `253` (`FD_FROM_CAP`), `254` (`FS_RENAME`), `255`
  (`FS_UNLINK`), `247` (`FS_OPEN_CRED`), `257` (`FS_RESOLVE`), `258`
  (`NS_COMPOSE`) and `259` (`FS_BIND`): a ring-3 filesystem service holds a
  policy-composed namespace view or a read-only root + scoped writable
  namespace; it normalizes virtual paths itself, resolves them through
  `FS_RESOLVE` (longest virtual mount prefix with per-mount READ/WRITE
  ceilings) and obtains object-bound file capabilities or performs mutations
  for clients. `FS_OPEN`/`FS_OPEN_CRED` verify the canonical backend path
  remains inside a mounted view and check capability/mount rights before
  returning a file cap; `FS_OPEN_CRED` additionally applies client uid/gid
  mode checks on resolved disk/ramfs paths. `FS_RENAME`/`FS_UNLINK` require
  `READ|WRITE`, canonical paths within the view, and cannot target a namespace
  or mount root. `NS_COMPOSE` takes an array of 104-byte
  `finte_ns_mount_spec_t { source_cap, flags=0, vpath[96] }` specs and returns
  a new Flow namespace capability with the union of source/mount rights (max
  12 mounts; duplicate virtual paths invalid; creators cannot widen their
  held namespace/mount rights). `FS_BIND(req_cap, rep_cap, 0)` binds validated
  SEND/RECV channel or endpoint caps to the calling Thread (the binding is
  inherited by Thread creation/fork and preserved by exec): legacy native/Linux
  `open`/path `stat`/`exec`/`exec_args`/`dynsvc`/`uselib` and Linux
  `openat`/`stat`/`execve`/`uselib` then route through the user-space FS
  service over chunked 32-byte channel packets (96-byte path bound),
  object-bound file caps and client credentials. Each kernel-bridge request
  attaches a private reply endpoint capability (using the extended
  `IPC_RECV_CAP` form in the service) so concurrent bound Threads cannot
  consume each other's replies. The kernel launcher installs a per-launch FS
  service's client endpoints in the launched Flow's primary Thread at slots
  `FINTE_ABI_FS_BRIDGE_REQ_CAP`/`REP_CAP` (30/31) and drops all direct path
  fallbacks: unbound or stale-bound Threads fail closed for runtime path
  calls. `pathsvc.c` is narrowed to low-level FS
  service primitives and namespace helpers; direct initrd loading is only the
  kernel bootstrap for the initial process image and FS service. Initrd
  entries, mounted disk files and the bounded in-memory `/tmp` ramfs use
  `FINTE_NODE_FILE` capability objects; file caps keep rename/unlink identity
  rules;
- device manager/resource syscalls `260`-`270` (`DEV_COUNT`, `DEV_INFO`,
  `DEV_CLAIM`, `DEV_MMIO_MAP`, `DEV_DMA_ALLOC`, `DEV_QUEUE_ALLOC`,
  `DEV_IRQ_BIND`, `DEV_IRQ_ACK`, `DEV_FAULT_INFO`, `DEV_RELEASE`,
  `DEV_RESET`). A `FINTE_NODE_DEVMGR` capability claims a `FINTE_NODE_DEVICE`
  with an explicit subset of the resource rights above; `DEV_MMIO_MAP`,
  `DEV_DMA_ALLOC` and `DEV_QUEUE_ALLOC` map only granted windows into the
  driver process (`FPROC_DEVICE_VA` 0x109000000 region); `DEV_FAULT_INFO`
  exposes the VT-d fault record for confinement checks;
- `FPROC_ROLE_INIT` launches `init.elf` with the minimal bootstrap bundle:
  cap 0 read-only root namespace + cap 1 write-only console + cap 2 device
  manager capability (CONTROL|GRANT, delegated only to driver-host services)
  + cap 3 scoped writable namespace rooted at `/tmp` (delegated only to
  policy-marked `writable` services such as the filesystem service). `make
  init-test` boots directly into `init.elf` with no kernel shell and exercises
  service start/RPC/stat/authorization/file-capability/write/rename/unlink/
  restart/stop.

- Default quantum: `FINTE_FUEL_QUANTUM` (24), stored on each Thread.
- `fuel_max` is the shared refill amount at the start of an epoch, stored on
  the Flow; all Threads of the Flow share one budget with atomic accounting.
- Priority 0 is the latency band; priority 1 is the batch band.
- `FLOW_YIELD` returns after the scheduler runs the Thread again.
- `FLOW_EXIT` exits the calling Thread and records its exit code; the Flow
  finalizes and drops all caps when its last live Thread exits. Native user
  `THREAD_EXIT` (233) has the same per-Thread semantics, while process exit
  (60) and fatal faults terminate the whole Flow. Thread errors return `-1`
  (self-join/deadlock, unknown Thread, wrong state, capability denial).
- `FLOW_WAIT` blocks the calling Thread until the target Flow exits. It
  requires a `CONTROL` cap, returns immediately if the target is already dead,
  and rejects a target that has not started. It is a Flow join, not a process
  wait: no pid, no signal state.

The kernel keeps the flow's program image and stack out of the application ABI; userspace programs will eventually refer to program IDs rather than function pointers.

## Pointers and copy-in/out

Native flows trust pointers passed to verbs because they share the kernel
address space. `NULL` is rejected where a buffer is required. The ring-3 demo
uses a separate minimal gate that range-checks pointers against the 64 MiB user
limit; a general user ABI still needs per-flow address spaces and a full
copy-in/copy-out user-access layer. The verb numbers and structures stay the
same.

## Example: a flow

```c
static void worker(fflow_t *f)
{
    fmsg_t msg;
    fret_t r = fx_recv(f, 0, &msg);          // cap 0: channel RECV
    if (finte_failed(r)) {
        return;
    }
    uint64_t value;
    finte_memcpy(&value, msg.data, sizeof(value));

    fmsg_t out = { .tag = 0x1234, .len = sizeof(value) };
    finte_memcpy(out.data, &value, sizeof(value));
    fx_send(f, 1, &out);                     // cap 1: channel SEND
}
```

Wiring is explicit:

```c
fhandle_t ch = finte_channel_create("work", 8);
fhandle_t fh = finte_flow_create("worker", &worker_program, 4096,
                                 FINTE_PERSONA_NATIVE);
fflow_t *f = finte_flow_lookup(fh);
finte_cap_install(f, ch, FINTE_R_RECV);
finte_flow_start(fh);
```

There is no `fork`, no inherited fd, and no ambient permission.

## Compatibility contract

The native ABI is versioned independently with `FINTE_ABI_MAJOR/MINOR` and
negotiated via syscall `222` (`ABI_INFO`). The kernel release (`FINTE_VERSION_*`)
is reported in `finte_abi_info_t.kernel_version` but is not the ABI version.
Within major 1, syscall numbers, rights bits, status semantics and existing
structure offsets are frozen; additive changes increment the minor version and
use feature bits. Breaking changes require a new major version. The Linux
personality has its own syscall-number contract and maps errors to Linux errno
values; see [compat.md](compat.md). Adding a native syscall/verb is a core ABI
change; adding a Linux syscall is a persona change.

## Native user library and SDK

The ring-3 syscall ABI has a small freestanding library and `crt0` in
`src/user/lib/`. Native programs can link `build/libfinte.a` (or the arm64
archive) for strings, formatted output, malloc/free and file/syscall
wrappers; `src/include/finte/abi.h` (packaged as `<finte_abi.h>`) contains the
frozen ABI constants and negotiation helpers. `make sdk` assembles the
self-contained SDK tree under `build/finte-sdk/` (headers, both archives,
linker scripts, examples and docs) and `make sdk-test` compiles/runs the SDK
example. See [userlib.md](userlib.md) and [sdk.md](sdk.md) for the API, app
contract and limits.
