# Finte ABI v0.0.1

The ABI has one purpose: make authority and data movement explicit without turning every operation into a path lookup or an `ioctl` multiplexer.

For the target mechanism contracts, see the [FNKA contract set](fnka/README.md).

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
#define FINTE_R_CONTROL (1u << 6)   // FLOW_WAIT, CHAN_CLOSE
#define FINTE_R_SIGNAL  (1u << 7)   // reserved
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

Core lifecycle APIs (trusted kernel/control-plane layer; native user verbs are
not exposed yet for these):
`finte_flow_thread_create/join`, `finte_flow_suspend/resume/terminate`,
`finte_flow_cancelled`, `finte_flow_running_threads`, and Flow Group
create/add/remove/suspend/resume/terminate/count. Thread IDs are 1-based;
new Threads receive the next free ID + 1. Suspension parks Threads and skips
dispatch/Fuel burn; termination cancels and reaps all Threads before external
quiescence returns. Flow Groups organize Flows without granting caps.

Native ring-3 additions for the user-space init/service manager:
- syscall `15` (`SERVICE_REG`) accepts an optional `a3` client-rights mask so a
  supervisor can register a channel endpoint exposing only `SEND`/`RECV` to
  lookup callers while retaining `GRANT` locally (`service_register_rights`);
- syscall `214` (`CHAN_CREATE`) creates a raw channel capability for a
  process holding a readable namespace capability (default rights
  `SEND|RECV|GRANT|CONTROL`, bounded capacity);
- syscalls `215`/`216` (`IPC_SEND_TAG`/`IPC_RECV_TAG`) send/receive a tagged
  message (32-bit tag; `IPC_SEND_CAP`/`IPC_RECV_CAP` also carry/read an
  optional tag) for request/reply correlation;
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
  `252` (`FS_STAT`) and `253` (`FD_FROM_CAP`): a ring-3 filesystem service
  holds a namespace capability, normalizes paths itself, and obtains
  object-bound file capabilities for clients; `FS_OPEN` verifies the
  canonical path remains inside the namespace root and checks capability
  rights before returning a file cap. Initrd entries and mounted disk files
  both use `FINTE_NODE_FILE` capability objects; file caps keep rename/unlink
  identity rules;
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
  manager capability (CONTROL|GRANT, delegated only to driver-host services).
  `make init-test` boots directly into `init.elf` with no kernel shell and
  exercises service start/RPC/stat/authorization/file-capability/restart/stop.

- Default quantum: `FINTE_FUEL_QUANTUM` (24), stored on each Thread.
- `fuel_max` is the shared refill amount at the start of an epoch, stored on
  the Flow; all Threads of the Flow share one budget with atomic accounting.
- Priority 0 is the latency band; priority 1 is the batch band.
- `FLOW_YIELD` returns after the scheduler runs the Thread again.
- `FLOW_EXIT` exits the calling Thread and records its exit code; through the
  current single-Thread user process path it drops all Flow caps and never
  returns. The Flow dies when its last live Thread exits.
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

The native ABI is versioned with `FINTE_VERSION_*`. The Linux personality has its own syscall-number contract and maps errors to Linux errno values; see [compat.md](compat.md). Adding a native verb is a core ABI change; adding a Linux syscall is a persona change.

## Native user library

The ring-3 syscall ABI has a small freestanding library and `crt0` in
`src/user/lib/`. Native programs can link `build/libfinte.a` (or the arm64
archive) for strings, formatted output, malloc/free and file/syscall
wrappers. See [userlib.md](userlib.md) for the API and limits.
