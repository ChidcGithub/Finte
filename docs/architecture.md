# Finte architecture

For normative mechanism contracts, see the [FNKA contract set](fnka/README.md).

Finte is a system core, not a complete operating system. It owns the parts that decide **who may do what**, **what executes**, **how work is scheduled**, and **how data and authority move**. It currently ships x86_64 and arm64 ports, a host simulator port, one Linux personality, a RAMFS, and bootable BIOS/UEFI media for both architectures.

The design is optimized for two things:

- **Predictable cost**: short, bounded paths for authority checks, message passing and scheduling.
- **Composability without ambient authority**: programs are wired together with explicit capabilities.

## 1. Objects and handles

Every kernel object is registered in a flat node table:

```c
typedef struct fnode {
    uint16_t type;      // console, channel, arena, flow, file, dir
    uint16_t flags;
    uint32_t gen;       // generation
    uint32_t refs;
    uint32_t index;     // pool slot
    uint32_t aux;
} fnode_t;
```

A handle is:

```
(gen << 32) | (slot + 1)
```

- `0` is never a valid handle.
- Lookup is **O(1)**: bounds check, type check, generation check.
- When a node slot is reused, `gen` increments. Stale handles fail instead of aliasing a new object.
- Nodes hold reference counts. Caps, queued messages, directory entries and the scheduler hold references; the last reference frees the node slot and its pooled object.

There is no global `kmalloc` on the hot path. Nodes, flows, channels, arenas, files and directories come from fixed pools sized in `src/include/finte/base.h`. Arenas get page-granular backing memory from the HAL. This keeps object operations bounded and makes the memory envelope visible at build time.

Limits (defaults):

| object | count |
| --- | ---: |
| nodes | 512 |
| flows | 64 |
| threads | 64 |
| channels | 64 |
| arenas | 16 |
| files | 64 |
| dirs | 8 |
| caps per flow | 32 |
| channel capacity | 32 messages |
| message payload | 32 bytes + 2 caps |

## 2. Capabilities

A capability is a per-flow table entry:

```c
typedef struct fcap {
    fhandle_t handle;
    uint32_t rights;
    uint32_t flags;
} fcap_t;
```

Rights:

| bit | meaning | checked by |
| --- | --- | --- |
| `READ` | read a file, inspect an object | `FILE_READ`, dir lookup |
| `WRITE` | mutate an arena, write a console | `ARENA_ALLOC/FREE`, `CONSOLE_WRITE` |
| `SEND` | send on a channel | `CHAN_SEND` |
| `RECV` | receive on a channel | `CHAN_RECV` |
| `EXEC` | reserved for executable images | — |
| `GRANT` | grant this capability to another flow | `CAP_GRANT` |
| `CONTROL` | wait for a flow, close a channel (and future lifecycle control) | `FLOW_WAIT`, `CHAN_CLOSE` |
| `SIGNAL` | reserved for asynchronous notification | — |

A flow starts with **no caps**. The boot image installs exactly the caps a flow needs. A capability can be:

- installed (`finte_cap_install`),
- duplicated with a subset of rights (`CAP_DUP`),
- dropped (`CAP_DROP`),
- granted to another flow that the caller has a `GRANT` cap for (`CAP_GRANT`),
- attached to a channel message (up to 2).

No operation in the core consults a uid, gid, path or global permission table. If a flow lacks a capability, it cannot name the object at all.

### Capability transfer semantics

Sending a message with an attached cap **duplicates the reference**:

- The sender keeps its cap.
- The channel queue holds one reference.
- The receiver gets a new local cap index with the same rights.

The receiver cannot use an index from the sender; indices are local. If the receiver's cap table is full, the receive returns `FINTE_ERR_NOMEM` and the message stays queued. This is deliberate: there is no silent authority loss.

## 3. Flows

A Flow owns task state and a bounded set of Threads; each Thread owns CPU
execution state:

```c
typedef struct fflow {
    uint8_t state;          // CREATED/READY/RUNNING/BLOCKED/SLEEPING/THROTTLED/SUSPENDED/TERMINATING/DEAD
    uint8_t mode;           // SERIAL or PARALLEL (immutable)
    uint8_t suspended;
    uint8_t terminating;
    uint8_t persona;        // NATIVE or LINUX
    uint32_t fuel;          // credits remaining (shared by all Threads)
    uint32_t fuel_max;
    fcap_t caps[32];
    fthread_t *thread;      // primary/first live Thread
    fthread_t *threads[8];
    uint32_t thread_count;
    ...
} fflow_t;

typedef struct fthread {
    uint8_t state;          // FREE, CREATED, READY, RUNNING, BLOCKED, SLEEPING, THROTTLED, SUSPENDED, TERMINATING, DEAD
    uint8_t queued;         // in CPU run queue
    uint8_t serial_queued;  // in Flow serial queue
    uint32_t id;            // bounded internal ID (public ID = id + 1)
    uint32_t cpu;           // affinity
    uint32_t priority;
    uint32_t quantum;       // charged per dispatch
    fhal_ctx_t *ctx;
    ...
} fthread_t;
```

Every Flow is created with a primary Thread; additional Threads are created
with `finte_flow_thread_create()`, up to 8 live Thread records. Serial Flows
dispatch at most one Thread at a time through a per-Flow FIFO queue; Parallel
Flows may execute multiple Threads on different CPUs while sharing the Flow's
Fuel. Each Thread owns its context, stack, CPU affinity, scheduler links,
entry/argument, ID, blocking state, a private 32-slot capability table copied
from its creator (with immutable slot/rights restriction masks) and a
Thread-local FS-service binding. The Flow owns Fuel, persona, lifecycle state,
Thread set and task state.

Flow control includes legal-transition checks for `start`, `suspend`,
`resume`, `terminate` and `join`; external suspend/terminate waits for Thread
quiescence, Thread faults escalate to Flow termination, and Flow Groups group
related Flows for lifecycle operations without granting authority. Native
user processes run Parallel Flows and expose `THREAD_CREATE`/`JOIN`/`EXIT`
(231-233), Flow capability/info/control (234-238) and Flow-group verbs
(223-229) through `<thread.h>`; user Threads share the Flow address space and
file table, own private capability tables copied from their creator (drops and
installs are Thread-local), and start with a caller-provided stack and
explicit entry.
Threads also own independent TLS bases, blocked signal masks, saved handler
frames and immutable capability restriction masks (`THREAD_SET_TLS`/`GET_TLS`,
native `SIGPROCMASK` and `THREAD_CREATE` flag bit 0 / `thread_create_restricted`
for visible slot masks and rights ceilings; Linux-compat altstacks are per
Thread), while signal handlers and pending sets stay Flow/process-wide.

Flows are created from an in-image program:

```c
typedef struct fprogram {
    const char *name;
    void (*entry)(fflow_t *flow);
    uint32_t default_fuel;
} fprogram_t;
```

The core flow model does not create an implicit process tree:

- Spawning a kernel flow is `finte_flow_create` + `finte_cap_install` +
  `finte_flow_start`; authority is installed explicitly, not inherited.
- The native user ABI now provides `fork`, blocking `waitpid` with status and
  child reaping, `exec`, a dynamic per-process fd table with shared open-file
  descriptions, `dup`/`dup2`/`fcntl(F_DUPFD)`, anonymous and file-backed
  private `mmap`, signal masks/pending sets/default actions,
  SIGSTOP/SIGCONT job control, process groups with `setpgid`/`getpgrp` and
  group `kill`/`waitpid`, SIGALRM and CPU-time timers via
  `alarm`/`setitimer`/`getitimer`, and SIGUSR1 delivery for demo processes. Fork
  copies the address space and descriptor table while sharing open-file
  descriptions; it is not a global Unix process tree.
- The program image is still immutable; `exec` replaces the user space with a
  freshly loaded image.

This remains a major usage difference from Unix. A Finte flow is born with
exactly the caps installed into its table and a fuel budget; user processes only
inherit fds and mappings when they explicitly fork.

Flow lifecycle:

```
FREE -> CREATED -> READY <-> RUNNING/BLOCKED/SLEEPING/THROTTLED
                 \-> SUSPENDED -> (resume) READY
                 \-> TERMINATING -> DEAD
CREATED/SUSPENDED --terminate--> DEAD
```

Before start a Flow is `CREATED`; `suspend` parks a Flow in `SUSPENDED`
(preserving pending Channel waits and supporting pre-start suspend), and
`terminate` marks `TERMINATING` until the last live Thread is reaped. The Flow
state is derived from the whole Thread set (then fixed to `SUSPENDED`,
`TERMINATING` or `DEAD` as appropriate). On exit/termination, the Flow drops
every capability, wakes waiters, returns to the scheduler, and the scheduler
releases its ownership reference. If other caps/groups still reference the
Flow, the Flow node remains as a dead object until the last reference is
dropped; this keeps handles safe.

A flow that holds a `CONTROL` cap for another flow can wait for it to finish
(`FLOW_WAIT`). Waiters are kept on the target's `waiters` list; exit wakes them
before the dead flow's capabilities are dropped. This is the join primitive a
supervisor uses without `waitpid`, process trees or signals.

## 4. Channels and messages

A message is fixed-size:

```c
typedef struct fmsg {
    uint32_t tag;
    uint16_t len;          // <= 32
    uint8_t cap_count;     // <= 2
    uint8_t flags;
    uint16_t caps[2];      // local cap indices
    uint32_t reserved;
    uint8_t data[32];
} fmsg_t;                  // 48 bytes
```

Channels are bounded rings of these messages. Sending never allocates. Large data is not copied through a channel; the sender shares an **arena capability** and sends offsets or fixed headers.

Backpressure is explicit:

- `CHAN_SEND` blocks when the ring is full, unless `FINTE_MSG_NONBLOCK` is set.
- `CHAN_RECV` blocks when the ring is empty.
- A send or receive wakes one waiter.
- `fx_send`/`fx_recv` are blocking wrappers; `fx_try_send`/`fx_try_recv` return `FINTE_ERR_AGAIN`.

A holder of a `CONTROL` capability can close the channel. Closing wakes every
waiter; queued messages remain readable, then receive returns `FINTE_ERR_EOF`
and send returns `FINTE_ERR_STATE`. This gives pipelines an explicit
end-of-stream instead of a deadlock or an out-of-band sentinel. Paired
`FINTE_NODE_ENDPOINT` objects add per-side rights subsets, message tags for
request/reply correlation, explicit endpoint close and peer-death wakeups
(queued messages remain drainable, then EOF/STATE); the underlying channel is
released with its last endpoint/raw reference and releases queued capability
attachments then. See [services.md](services.md) and the channel contract.

If every runnable flow is blocked and no flow is sleeping, the scheduler reports
`FINTE_ERR_DEADLOCK` and records the statistic rather than spinning forever.

## 5. Arenas

An arena is a page-backed region with a first-fit allocator:

```
[block header | payload][block header | payload]...
```

- Payloads are 16-byte aligned.
- Allocation splits a free block when the remainder is useful.
- Free coalesces adjacent free blocks.
- `ARENA_ALLOC` returns an **offset**, not a pointer. The owner computes `arena->base + offset`; another flow with an arena cap can do the same.
- A cap may be scoped to a page range. Reserving the range splits the block list so a slice cannot overlap a neighbor, and scoped `ARENA_ALLOC` only uses blocks fully inside it.
- A scoped user service maps its page at `FPROC_ARENA_VA`; the mapped payload begins after the block header.
- `ARENA_FREE` is explicit and scoped caps cannot free outside their range. There is no compaction and no moving GC.
- `mmap` in the Linux persona allocates from an arena and returns a host/kernel pointer directly.

The arena is the intended bulk-data path: a producer allocates, writes, sends the arena cap plus offsets, and the consumer reads in place. This is why the channel message is only 48 bytes.

## 6. Scheduler

The scheduler is a **two-band, O(1) FIFO** over ready Threads:

- band 0: latency-sensitive
- band 1: batch
- within a band, round-robin FIFO
- run queues are intrusive linked lists (`next_run`)
- blocked Threads live on channel wait lists
- sleepers live on a separate list
- Threads with exhausted Flow Fuel live on a throttle list

Each dispatch charges `FINTE_FUEL_QUANTUM` (24) from the owning Flow's `fuel`.
If the Thread yields after its last credit, it is throttled. When the run queues
are empty and only throttled Threads remain, the scheduler runs an **epoch**: it
refills every throttled Flow to `fuel_max`, increments `epochs`, and re-enqueues
their Threads. A Flow cannot monopolize the core by consuming infinite CPU; it
can only consume its budget and then wait for the next epoch.

The scheduler is **timer-preemptive and SMP-aware**:

- The BSP keeps PIT channel 0 at 100 Hz (PIC IRQ0 -> vector `0x20`). APs use
  calibrated local APIC timers on the same vector, with TSC-deadline mode when
  available and a periodic fallback otherwise.
- APs are started through an INIT/SIPI trampoline at physical `0x8000`. Each AP
  loads the BSP's GDT/IDT (relocated to kernel memory first), claims a logical
  CPU slot, installs its own GS base, builds its own GDT/TSS lazily on first
  Thread switch, and enters `finte_sched_ap_run()`.
- Each CPU owns a two-band Thread run queue and a **per-CPU run-queue lock**. A
  small state lock covers sleep/throttle lists and blocked/ready transitions,
  not queue pops. A `queued` flag prevents double insertion.
- `steal_one()` implements work stealing without taking the state lock, but
  the scheduler currently disables it with `if (!t && 0)`. `finte_sched_migrate()`
  moves a Flow's primary Thread (or updates Parallel Flow Thread affinity)
  between CPUs and changes affinity for running/blocked/sleeping Threads; `smp`
  reports the steal and migration counters per CPU.
- Multi-Thread Flows use a per-Flow serial queue for Serial mode (one
  `serial_scheduled` Thread at a time) and direct per-CPU run queues for
  Parallel mode. Shared Fuel is charged under the state lock with atomic
  accounting; suspend removes ready Threads from run/serial queues and parks
  them `SUSPENDED`, while termination reaps non-running Threads without
  switching into their context. The owner CPU batch loop waits for terminating
  Flows and running/queued Threads to drain before returning.
- Per-CPU page and 32 KiB stack caches absorb allocator traffic before the
  global free lists; node and Flow allocation scan from per-CPU hints.
- The timer gate calls `finte_sched_preempt()`, which marks the running Thread
  READY and switches to that CPU's scheduler stack. `kx_switch` saves RFLAGS as
  well as the callee-saved registers. Threads run with IF=1; schedulers keep
  IF=0.
- `finte_syscall` takes a global **core lock** and disables interrupts. The lock
  serializes object, capability, channel, arena, disk and console operations
  across CPUs. Blocking verbs release it around the context switch and
  reacquire it when woken; a timer cannot preempt a Thread in the middle of a
  verb. Splitting this object-table lock is the next scheduling stage.
- Every HAL spinlock acquisition/release is reported to the lightweight
  lock-order dependency checker in `src/core/lockdep.c`. It tracks per-CPU
  acquisition stacks, detects recursive acquisition, unlock-order mismatches
  and lock-order cycles, and reports counters/self-test status in the kernel
  self-check (`[post] lockdep: locks=... acquired=... violations=0
  self-test=OK`). The checker observes only; lock semantics are unchanged.
- The deterministic 4-CPU SMP stress stage (`src/core/stress.c`) creates four
  Parallel Flows with two Threads each, two capacity-1 channels per Flow and
  an arena, then runs blocking request/ack round-trips, arena/capability churn
  and page allocation/free with periodic yields. x86 4-CPU `hwtest` prints
  `[hw] smp stress=OK ... lockdep=OK`; arm64 boot prints `arm64 smp stress:
  flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192
  cpus=4 lockdep=OK status=OK`. A sustained stage repeats the workload across
  64 freshly reset core rounds (`[hw] smp sustained=OK rounds=64 ...` /
  `arm64 smp stress sustained: rounds=64 ...`), validating aggregate counts and
  zero lockdep violations. Finalizing APs remain marked current and park before
  the owner clears a batch; `finte_run()` waits for every online AP to park
  before returning, making repeated reset/batch reuse safe. Timer preemption
  targets the current Thread rather than the Flow's primary Thread and skips
  Threads already committed to a cooperative block/sleep switch.
- Reschedule IPIs are sent only to CPUs parked in HLT. Batch start broadcasts a
  wakeup; an idle AP sleeps until an IPI or its local timer. AP timers are
  masked while no Thread is running.
- The host HAL implements the interrupt and SMP hooks as no-ops, so host tests
  keep deterministic single-threaded behavior.

The `preempt` shell command proves preemption: a spinner never yields, a second
flow counts to 60 million and sets the stop flag, and both finish only because
timer ticks interleave them. Under `-smp 4`, `smp` shows all CPUs and their
per-CPU tick/IPI/switch counters; `ps` shows each Thread's assigned CPU.

Sleeping Threads use `hal_now_ns`. The timer IRQ calls `finte_sched_tick()`,
which expires sleepers even while a CPU-bound Thread never yields; this is what
lets a sleeping task preempt a user spinner. The scheduler loop still checks
the earliest wake time when the CPU is idle. User processes can run on APs; the
per-CPU TSS/GDT binds the user stack on each switch. The UEFI loaders exit boot
services, so the runtime uses native AHCI and PS/2/serial input. The
firmware-IDT switch path remains in the kernel only for a producer that sets
`fw_services`; current loaders clear it.

Statistics are kept globally and per flow: syscalls, context switches, messages, caps installed/dropped/denied, fuel burned, epochs, deadlocks.

### System watchdog

`src/arch/x86_64/watchdog.c` keeps a three-strike abnormality counter. Unexpected
user-mode faults, scheduler deadlocks and disk-sync failures each add a strike
and print `[watchdog] abnormal N/3`. The third strike prints a red panic and
powers off (`hal_exit`). The self-check suite suspends the watchdog because it
deliberately provokes a deadlock, and the `procs` PID 1 fault is marked
expected because it is the isolation test. `watchdog` prints the counter,
`watchdog test` injects a manual strike, and `watchdog reset` clears it.

## 7. Verb ABI

All operations go through one dispatcher:

```c
fret_t finte_syscall(fflow_t *flow, uint32_t verb, const uint64_t args[6]);
```

`fret_t` separates status from value:

```c
typedef struct fret {
    int32_t status;   // 0 or a negative FINTE_ERR_*
    uint32_t detail;
    uint64_t value;
} fret_t;
```

Unlike the `errno` convention, a successful call cannot be confused with an error
and a value can be 64-bit without sign ambiguity. The verb set is intentionally
small: 23 verbs. See [abi.md](abi.md). Verbs dispatch through a direct-indexed
handler table; the Linux personality uses a sorted syscall table and binary
search.

Native flows call the dispatcher directly. Ring-3 programs use a per-process
address space and two entry paths in `src/arch/x86_64/usermode.c`: the native
demo ABI through `int 0x80`, and the Linux static-ELF ABI through the `syscall`
instruction (`LSTAR`/`STAR`/`SFMASK`, XMM state in the context switch, FS base
restored per thread). User pointers are copied in/out page by page after a
range check rather than dereferenced directly. The Linux path accepts
static-pie ET_DYN images and ET_EXEC images, including standard non-PIE
binaries linked at `0x400000`; x86_64 gives each process a private low
page-table window there, while arm64 user images start at `0x100000000`.

## 8. Linux persona

The Linux personality is a layer above the verb dispatcher:

```
Linux syscall number + args
        |
finte_linux_call
        |
fd -> cap table, path -> dir lookup, mmap -> arena
        |
finte_syscall (verbs)
        |
capability check
```

It provides:

- fd 0/1/2 mapped to a console cap
- read-only flat RAMFS with `openat`, `read`, `lseek`, `fstat`, `newfstatat`
- `mmap` from an arena, `brk`, `munmap`, `mprotect`
- `uname`, `clock_gettime`, `gettimeofday`, `nanosleep`
- `getpid`, `gettid`, `getuid`, `getgid`, `getrandom`
- `readv`, `writev`, `rt_sigaction`, `fcntl`, `arch_prctl`
- `exit`, `exit_group`

The core does not know what a path is. The persona owns the directory object and resolves names. This keeps naming policy out of the trusted core and makes alternative namespaces possible (a graph service registry, a capability-only UI, etc.).

See [compat.md](compat.md) for supported numbers, return conventions and limitations.

### 8.1 Ring-3 Linux ELF and dynamic loader

`src/compat/linux_x86_64.c` is the x86_64-only ring-3 compatibility runtime
for user processes whose Flow carries `FINTE_PERSONA_LINUX` (compiled only for
x86_64; arm64 links fail-closed ENOSYS stubs and rejects the Linux persona at
SVC). It uses the process fd table, private address space and validated
copy-in/copy-out helpers in `src/core/process.c`; path/file/process operations
route through the capability-checked namespace/OFD adapters. Native syscall
gates are closed to Linux-persona flows. See [compat.md](compat.md).

- `proc_load_elf_linux` maps ET_DYN segments at the bottom of the 4 GiB user
  window and maps ET_EXEC at its link address, including the standard
  `0x400000` base through the x86_64 low user window. It zeroes BSS and
  points `AT_PHDR` at the in-image program headers, so musl's `rcrt1`
  self-relocator sees the load bias correctly and the dynamic linker can
  relocate a non-PIE main image. Images come from the initrd first, then a
  mounted disk path; the latter is copied into page-backed memory for the
  loader.
- For `PT_INTERP`, the wrapper loads the interpreter at
  `FPROC_INTERP_BASE` (`0x106000000`), sets `AT_BASE` to that base, keeps
  `AT_PHDR`/`AT_ENTRY` on the main image, and starts at the interpreter
  entry. musl's `ld-musl`/`libc.so` self-relocates and runs the main image;
  the QEMU test mounts the disk carrying `/lib/ld-musl-x86_64.so.1`. A second
  fixture links `/lib/libfoo.so`, which musl opens and maps through
  `MAP_FIXED` file mappings handled by `proc_unmap_range`. A third fixture
  is a non-PIE `0x400000` executable whose `libbar.so` is stored in
  `/opt/finte/lib` and found through `/etc/ld-musl-x86_64.path`.
- `proc_setup_linux_stack` builds `argc/argv/envp/auxv`, including
  `AT_PAGESZ`, `AT_ENTRY`, `AT_RANDOM`, `AT_EXECFN` and `AT_PLATFORM`. The
  initial stack top is chosen from a 16 MiB ASLR window and each process gets
  its own growable-stack limit and Linux brk ceiling.
- File-backed syscalls use the existing process fd table: initrd files are
  immutable byte buffers, mounted disk files use file handles, and
  `fmap_t.file_off` demand-loads a mapped range. `execve` builds a new
  address space and stack, releases the old maps, transfers the Flow's space
  reference, resets TLS/signals/CLOEXEC fds and rewrites the syscall return
  frame to the new entry.
- Linux `clone` without `CLONE_VM` clones the address space and descriptor
  table into a new process; the child resumes after the syscall with
  `RAX=0`. `wait4` reaps children through the process tree. Signal actions
  from `rt_sigaction` are delivered on syscall/timer return through a
  Linux-specific signal frame; `SA_SIGINFO` adds siginfo/ucontext pointers,
  `SA_ONSTACK` switches to the calling Linux Thread's `sigaltstack`, and
  `sa_mask` bits are saved and restored with that Thread's blocked mask.
  Each Linux Thread keeps its own mask, altstack and saved frame
  (cloned from the creating Thread); `kill`/`tkill`/`tgkill` set pending
  signals, and `rt_sigreturn` restores the calling Thread's register frame and
  mask.
- Each Linux process tracks real, effective and saved uid/gid. `setuid` and
  `setgid` follow the root/real/saved rules, and `execve` applies 04000/02000
  file bits from the target's owner. `openat` checks the target's
  `fdfs_stat_t` mode bits against the effective IDs for the requested
  read/write access; root bypasses the check. lfc1 v5 and ext4 expose
  mode/uid/gid/mtime, and `stat`/`fstat` return them. Initrd files default to
  root-owned 0644.
- The shell has named sessions loaded from `/etc/passwd` and `/etc/shadow`
  (SHA-256 passwords). `login` selects uid/gid/home, `logout` returns to the
  boot root session, and `user`/`linux`/`netuser`/`netudp` launch processes
  with the session's real/effective IDs. Shell file commands and native
  `open` use the same owner/group/other and directory-traversal checks as
  `openat`; newly created lfc1/ext4 files inherit the caller's uid/gid.
  `make account-test` proves cross-user read, list and write denial.
- `um_syscall_entry` saves the user frame, switches to the guarded kernel
  stack from the per-CPU block, calls `finte_linux_proc_syscall`, and returns
  with `sysretq`. SSE2 is enabled on every CPU because x86_64 libc code uses
  XMM registers even when the kernel is built `-mgeneral-regs-only`. When
  CPUID reports OSXSAVE+AVX, the CPU also enables `CR4.OSXSAVE`, sets
  `XCR0=7`, and the context switch uses an 832-byte `XSAVE`/`XRSTOR` area per
  context; otherwise it uses `FXSAVE`/`FXRSTOR`. The bundled Linux test
  fixtures stay at the x86-64/SSE2 baseline so they run on every QEMU CPU
  model; a binary that actually uses AVX runs when the host/QEMU exposes it.
- `clone(CLONE_VM)` creates a sibling native `fthread_t` in the caller's
  Parallel Flow (shared `fproc`, address space, descriptor table and signal
  dispositions; private copied capability table/FS binding, TLS base and
  signal mask/altstack), bounded by `FINTE_MAX_FLOW_THREADS` (8). It copies
  the parent's syscall register frame with `RAX=0`, restores the supplied TLS
  base, writes the child TID for `pthread_join`, clears/wakes
  `CLONE_CHILD_CLEARTID` on Thread exit, treats `exit` as Thread-local and
  `exit_group` as whole-Flow termination, and finalizes the process record
  only after the last Linux Thread exits. `FUTEX_WAIT` publishes a waiter
  keyed by `(fproc, user address)`, blocks the calling Thread through the
  scheduler, and `FUTEX_WAKE` removes up to the requested number of matching
  waiters and wakes them. Timeouts use the scheduler sleeper list; waiters
  clean their slot on wake, timeout, Thread release or abort. Ring-3 file and
  query syscalls include `dup`/`dup2`, `fcntl`, `readv`, positional
  `pread64`/`pwrite64`, `gettimeofday` and `readlink=EINVAL`; every
  `FINTE_NR_*` enum entry has an explicit x86_64 handler, and the native
  101-syscall conformance matrix is documented in `docs/syscall-matrix.md`.
- `make linux-test` runs static-pie hello/exec/perm/stack/pthread fixtures, a
  dynamically linked `dyn_hello.elf` against the bundled musl `libc.so` on a
  mounted lfc1 disk, and a `dyn_shared.elf` that makes musl load
  `/lib/libfoo.so`. The permission fixture drops to uid 1000 and checks the
  mode/uid/gid/mtime path; the stack fixture is run twice and must show
  distinct addresses; the futex fixture wakes two waiters one at a time
  without changing the futex word; `linux-sigthread.elf` checks per-Thread
  mask/altstack isolation and `linux-threads.elf` checks native-Flow clone
  register/TLS state, clear-child-tid futex wake, Thread-only `exit` and
  whole-Flow `exit_group` cleanup. `make linux-fixtures` regenerates the test
  programs.

## 9. Boot path

Finte does not use GRUB. One hybrid raw image contains two independent boot paths.

### BIOS/CSM

1. **MBR boot sector** (`src/boot/boot.S`, 512 bytes)
   - reads CHS geometry with INT 13h AH=08h
   - loads 32 sectors of stage2 to `0x0000:0x8000` one sector at a time
   - CHS is used instead of EDD LBA for maximum BIOS USB compatibility
2. **Stage2** (`src/boot/stage2.S`)
   - reads the image header at LBA 33
   - loads the kernel to `0x10000` and the ramdisk to `0x70000`
   - copies the kernel to **64 MiB**
   - probes E820 into a boot memory map
   - builds PML4 → PDPT → PD, identity mapping 1 GiB with **8-byte** 2 MiB entries
   - enables PAE, EFER.LME, CR0.PG, far-jumps to `0x4000000`
   - passes boot protocol v1 `fboot_info*` in RDI and `0xF17E0001` in RSI
3. **UEFI path** (`src/uefi/loader.c`)
   - PE32+ EFI application on a FAT32 EFI System Partition
   - opens `EFI/FINTE/KERNEL.BIN` and `RAMDISK.BIN` via the firmware file protocol
   - verifies the FNV-1a `KERNEL.CRC`/`RAMDISK.CRC` manifests and falls back
     to `KERNEL.BAK`/`KBAK.CRC` and `RAMDISK.BAK`/`RBAK.CRC` on a missing or
     mismatched primary file
   - allocates 36 MiB for code+bss+heap at 64 MiB
   - fills v1 `fboot_info` with the UEFI memory map, ACPI pointer, ramdisk
     module, GOP framebuffer and kernel range
   - calls `ExitBootServices` and clears the firmware pointers/Block I/O/ConIn
   - jumps to the flat kernel; no firmware services are used afterward

### Kernel

- `src/arch/x86_64/entry64.S` clears `.bss` (including the 32 MiB fallback heap)
  and calls `kmain`; the PMM takes over page allocation when boot info carries
  a memory map.
- IDT with 32 exception stubs, a timer gate on `0x20`, a reschedule IPI gate,
  and an `int 0x80` gate;
  a fault prints vector and CR2. Gate selectors follow the live `CS`, so the
  same code works with BIOS's `0x08` and OVMF's `0x38`.
- SMP bring-up copies an INIT/SIPI trampoline to `0x8000`, starts up to 8 APs,
  gives each a per-CPU run queue, GS base, IDT/GDT and LAPIC timer, and parks
  idle CPUs in HLT until an IPI arrives.
- startup POST: boot protocol, boot info, long mode, GDT/CS, IDT, 64 MiB mapping,
  TSC, heap, then the shared core suite (**9 POST checks, 435 core checks**).
  If the initrd carries a `boot-init` marker, the kernel then launches the
  native user-space init/service supervisor as an ordinary ring-3 process with
  minimal bootstrap caps and powers off on success (no kernel shell); otherwise
  the shell remains the recovery/debug CLI. Init's filesystem service holds a
  read-only root namespace capability plus a policy-delegated scoped writable
  namespace (`/tmp` ramfs view), performs path normalization in ring 3, and
  returns object-bound file capabilities or performs write/rename/unlink
  mutations for clients over IPC.
- Console selection:
  - BIOS: 80x25 VGA text + COM1.
  - UEFI: GOP linear framebuffer + COM1. Console output never calls firmware.
  Both drivers feed the same incremental ANSI parser in `src/core/ansi.c`
  (`0`, `1`, `22`, `30`–`37`, `39`, `40`–`47`, `49`, `90`–`97`), so a sequence
  split across writes still applies and neither backend can drift. VGA maps
  ANSI codes to the classic palette indices; GOP uses the shared 16-color RGB
  table.
- The bootloader loads a read-only ramdisk archive; the shell uses it for
  `ls`/`cat`/`stat` and for `init.elf`.
- The shell runs on the kernel main context and provides file operations
  (`cd`, `pwd`, `write`, `mkdir`, `rm`, `touch`, `cp`, `mv`, `head`, `tail`,
  `hexdump`, `tree`, `df`, `sync`), disk commands, diagnostics (`boot`, `mem`,
  `ps`, `disks`, `parts`, `mount`, `umount`, `fsinfo`), and the demos
  (`demo`, `preempt`, `smp`, `compat`, `user`, `procs`, `selfcheck`). One
  command table supplies the dispatch lookup, tab completion and both help
  layouts, so a new command is one row rather than three separate edits. `help`
  prints the command grid; `help -v` adds descriptions.
- The shell banner is the cyan `Finte` ASCII logo, written raw so timestamps do
  not skew it. `shutdown` prints a staged checklist (shell input, idle CPUs,
  disk sync, timer preemption, interrupts) before powering off.
- Both consoles keep a shared 512-line history. `PageUp`/`PageDown`,
  `Shift+Up/Down`, `Home`/`End` and the PS/2 wheel move the view; any other key
  returns to live. While scrolled, the bottom row is a status bar and the VGA
  cursor is hidden.
- Once POST passes, the shell prints `Finte (base) 0.0.2` immediately before the
  motd line `Welcome to Finte.` The version (`0.0.2`) and nickname (`base`) come
  from `base.h`.
- The optional Multiboot ELF (`make kernel-elf`) is a development fallback only.

The flat kernel is about 142 KiB before bss. `make qemu-test` drives the BIOS
shell over serial; `make qemu-uefi-test` does the same under OVMF. Any POST
failure halts before the shell starts.

### Startup self-check

The POST is deliberately built from the same code as the runtime. It creates
temporary objects and flows, runs them, then calls `finte_reset()` before the
boot scenario. The six sections are:

| section | covers |
| --- | --- |
| objects | handles, generation reuse, refcounts, node types |
| capabilities | rights denial, dup, grant, grant escalation rejection |
| channels | FIFO, full/empty nonblocking, cap transfer, blocking pair, paired endpoints/peer-death/tags |
| arenas | split, coalesce, reuse, alignment rejection, out-of-memory |
| scheduler | spawn/run, fuel epochs, flow wait/join, deadlock detection |
| linux persona | RAMFS open/read, uname, mmap, getpid |

Each **output** line carries a `[seconds.microseconds]` prefix from a
PIT-calibrated TSC. The live `finte>` prompt and the command being edited are
written raw, without a prefix, so line editing and history recall do not rewrite
a timestamp. During the self-check every individual assertion is printed as a
numbered `#NNN ok: ...` line, and long expressions are truncated so a check
never wraps on an 80-column console. The host exposes the same suite as
`finte selfcheck`.

## 10. Disk manager

The disk manager is a thin layer over block devices and filesystems:

- **Block HAL**: `hal_blk_count/info/read/write`; BIOS uses ATA PIO, UEFI uses
  AHCI DMA, and the host simulator can attach raw image files. Firmware Block
  I/O support remains only for a producer that sets `fw_services`; current
  loaders exit boot services and disable it. The core never touches controller
  registers.
- **Firmware calls**: `hal_fw_begin()` / `hal_fw_end()` save RFLAGS, disable
  interrupts, switch to the firmware IDT, enable interrupts, then restore the
  kernel IDT and the caller's flag state. This path is unused when the loader
  clears `fw_services`.
- **Partitions**: MBR primary/extended entries and GPT headers are parsed at
  mount time. A device with no table is exposed as a whole-disk partition.
- **Mounts**: `mount hd1p2 /mnt` stores a filesystem instance and a target
  prefix. Absolute shell paths are resolved by longest-prefix match; relative
  names stay on the current disk directory or the ramdisk.
- **Filesystems**: NTFS, ext4, lfc1, FAT32 and the bounded in-memory `ramfs`
  backend (kernel-boot `/tmp` delegation view) implement `fdfs_ops_t` in
  `src/core/fs_internal.h` / `src/core/ramfs.c`. NTFS is writable for files and directories:
  files can use multiple non-resident runs allocated through `$Bitmap`, new
  directories get a resident `$INDEX_ROOT`, and a full root grows into one
  `$INDEX_ALLOCATION` block. Directory rename and empty-directory unlink are
  supported; multi-block B-tree splits are not. lfc1 v5 is writable with
  mode/uid/gid/mtime and a
  superblock commit journal, a data redo record, incremental sync and
  free-space reuse. ext4 is writable for extent volumes with a clean journal;
  it updates the bitmaps, group descriptors and checksums directly. FAT32 is
  writable with 8.3 short names.
- **Network**: a PCI scan finds the AMD PCnet-PCI NIC; a polled driver feeds
  Ethernet/ARP/IPv4/ICMP, IPv6 link-local, ICMPv6/NDP, UDP, DHCP, a DNS
  resolver and TCP clients and listeners. The `net` shell command can request
  a lease, set a static IPv4 address or resolver, resolve names, ping and run
  a TCP exchange. Socket descriptors live in the process open-file table;
  native `socket`, `bind`, `connect`, `sendto`, `recvfrom`, `recvmsg` and
  `poll` syscalls expose TCP and UDP, and `netuser`/`netudp` run ring-3
  clients. The Linux personality maps `socket`/`bind`/`listen`/`accept`/
  `accept4`/`connect`/`sendto`/`recvfrom`/`recvmsg`/`poll`/`ppoll` and
  AF_INET6 onto the same layer. Packets destined for the guest's own
  addresses, `127.0.0.1` or `::1` bypass the NIC and call the protocol receive
  path directly, so loopback connections complete synchronously. IPv6
  uses a MAC-derived link-local address and solicited-node NDP; router
  discovery and global addresses are not implemented. `make net-test` checks
  DHCP plus TCP/UDP userland exchanges; `make linux-test` checks musl DNS,
  UDP, IPv4 TCP and IPv6 TCP/UDP loopback.
- **lfc1 writes**: mount loads the whole tree into RAM (8192 nodes, 256 MiB
  data, 256 KiB directory blobs) and builds a free-space list. Mutations
  update RAM only. `sync` allocates new extents only for dirty files and the
  directory blobs above them, writes each through a data redo record, then
  writes a new superblock last; an interrupted sync leaves the previous tree
  valid. Old extents are released after the commit. If the best-fit allocator
  cannot satisfy a dirty write because free space is fragmented, a compaction
  fallback repacks every live extent into one contiguous run before the same
  journal commit. `tools/lfc1ck.py --compact` can also repack an image from
  the host.
- **Read cache**: eight 4 KiB read-through entries, invalidated on any write to
  the mount.
- **File handles**: opened disk files are core nodes with READ/WRITE rights.
  `FINTE_VERB_FILE_READ` and `FINTE_VERB_FILE_WRITE` check the capability before
  calling the filesystem, so the shell cannot bypass its own authority.

There is no block allocator, VFS inode cache or page cache; lfc1 has a small
superblock journal and a one-extent data redo record. `docs/disk.md`
contains the command reference, the on-disk lfc1 layout and the exact NTFS/ext4
coverage.

## 11. Console color and CAS

**Color.** ANSI SGR parsing lives in one shared module (`src/core/ansi.c`),
used by VGA, the GOP framebuffer and the scrollback grid, so any kernel output
can use it without a backend-specific parser. The shell exposes `color` for a
palette preview and uses cyan for the prompt, red for errors and bold green for
success and CAS results. The serial console passes the raw bytes through, so a
terminal emulator sees the same colors.

**History and scrollback.** `scroll.c` mirrors every byte sent to the local
console into a 512-line, 256-column grid of character cells with ANSI color
indices. The grid uses a ring index, so long boot and self-check runs do not
shift memory. A scroll request clamps an absolute view line to the retained
history, repaints the window through `vga_render_cell` or `fb_render_cell`, and
draws a status bar on the last row. Returning to live repaints the tail and
restores the VGA CRTC cursor. While scrolled, `console_emit` keeps feeding the
grid but skips the live drivers, so background output cannot overwrite the
history view. PS/2 IntelliMouse packets provide the wheel; the input layer
normalizes QEMU's negative-for-wheel-up packet into a positive notch count.

**CAS.** `src/core/cas.c` implements exact rational polynomial algebra in one
variable:

- A recursive-descent parser handles integers, `x`, unary `+`/`-`, `+`, `-`,
  `*`, `/` by a constant polynomial, `^` with a non-negative integer exponent,
  and parentheses. Multiplication must be explicit.
- Coefficients are `int64_t` numerator/denominator pairs kept reduced and
  positive-denominator. Every add, multiply and power checks for overflow with
  `__builtin_*_overflow`.
- The degree limit is 32 and parenthesis nesting is limited to 8, so a deep
  expression cannot overflow the 32 KiB boot stack through parser recursion.
  `cas_parse` returns a normalized polynomial;
  `cas_diff` differentiates term by term; `cas_eval` uses Horner's rule on
  rationals and returns an exact fraction.
- `cas_format` prints the canonical `a*x^n + b*x + c` form, skipping zero terms
  and coefficient `1` where conventional.
- The host binary links the same code, so `finte cas ...` is useful for
  regression checks outside QEMU.

## 12. Memory and isolation

| environment | backing | isolation |
| --- | --- | --- |
| host simulator | `malloc`-aligned pages | one process, one address space |
| kernel flows | PMM pages; 32 MiB static heap fallback | one address space, ring 0 |
| user processes | private 4 KiB pages per process | own PML4/root, CPL3/EL0, supervisor kernel map |

Native kernel flows are still ring-0 code and can touch the whole image.
User processes use the shared `src/core/process.c` core with x86_64/arm64
page-table backends:

- The low 4 GiB identity map is shared as **supervisor-only** 2 MiB pages, so
  the kernel retains direct physical access while user code cannot read VGA,
  page tables, firmware memory or the kernel image at 64 MiB.
- x86_64 Linux ET_EXEC images may additionally use a private 4-16 MiB window.
  Those PD entries are split and only the image pages are made user-accessible;
  the window ends at the PMM base, and the kernel itself lives at 64 MiB, so
  user pages cannot alias kernel or allocator memory.
- Each process gets private 4 KiB mappings at 4 GiB: ELF `PT_LOAD` segments are
  copied into freshly zeroed pages, a 16 KiB stack is mapped just below
  4 GiB + 64 MiB, an optional shared page is mapped at 4 GiB + 128 MiB, and a
  page-scoped arena window is mapped at 4 GiB + 192 MiB.
- The page tables, user data pages and process record come from the PMM. The
  address space is refcounted and Flow-owned; flow death queues it for release
  after switching to the scheduler root, so page tables are freed even without
  `proc_destroy()`. Flow stacks are freed to the PMM when active.
- Code is mapped RX and data/stack/shared/arena/mmap pages RW-NX. arm64 uses
  per-process ASIDs and ASID invalidation; x86_64 uses non-global PTEs and CR3
  reloads on root switches plus local `invlpg` on unmap.
- User pointers go through `finte_user_copy_in` / `finte_user_copy_out`, which
  check the user range, walk every page, require the user and write bits as
  needed, and copy through the physical mappings.
- A page-scoped arena cap reserves a page slice in the block list. Allocation
  from that cap stays inside the slice, and a whole-arena cap cannot allocate
  or free inside it.
- A user-mode fault (#PF, #GP, #UD) prints the PID, faulting RIP and CR2, then
  kills only that flow; kernel faults still panic.
- User processes run on all CPUs: each CPU has its own GDT/TSS (x86) or
  TPIDR_EL1 context (arm64). The process ABI suite is pinned to the BSP on
  x86_64 and runs 4 CPUs on arm64.

The native user ABI is `int 0x80` (x86_64) or `svc #0` (arm64) with the call
number in `rax`/`x8`; the current syscall table, capability checks and library
wrappers are documented in [abi.md](abi.md), [userlib.md](userlib.md),
[services.md](services.md) and `src/include/finte/process.h`. The surface
includes validated console I/O, `open/read/write/close/lseek`, `mmap`/`munmap`,
`fork`/`exec_args`/`waitpid`, `pipe`/`dup`/`dup2`/`fcntl`, signals/timers,
`kill` with signal-capability/relationship checks, IPC/channel code, socket
calls, capability drop/mask syscalls (34/35), composite mount namespace views
(`NS_COMPOSE` 258, `FS_RESOLVE` 257, per-mount rights; `pathsvc.c` narrowed to
low-level FS-service primitives and the bridge), filesystem service primitives
(`FS_OPEN_CRED` 247, `FS_NS_ROOT` 250, `FS_OPEN` 251, `FS_STAT` 252,
`FD_FROM_CAP` 253, `FS_RENAME` 254, `FS_UNLINK` 255, `FS_BIND` 259 routing
bound legacy native/Linux open/stat/exec callers over the user-space service
with private per-request reply endpoint caps; launcher-installed per-role FS
services bind explicit endpoints at reserved slots 30/31 and unbound runtime
path calls fail closed; extended `IPC_RECV_CAP` 213 carries data+cap under
`IPC_CAP_MSG`),
Thread/Flow/Flow-group control (`THREAD_CREATE`/`JOIN`/`EXIT` 231-233,
`FLOW_SELF_CAP`/`INFO_CAP`/`SUSPEND_CAP`/`RESUME_CAP`/`TERMINATE_CAP`
234-238, `FLOW_GROUP_*` 223-229), shared
memory/arena mapping, time/sleep/yield, namespace-scoped fail-closed service
registration/lookup with audit counters, and the init/service primitives
(`CHAN_CREATE` 214, paired endpoints `CHAN_ENDPOINT_CREATE` 218, tagged
messages 215/216/212/213, `CHAN_INFO` 217, `CHAN_CLOSE` 219, client-rights-
narrowed service registration via syscall 15). `exec` replaces the user image
with W^X validation; startup roles grant role-specific namespace and console
capabilities, including `FPROC_ROLE_INIT` (read-only root namespace +
write-only console + devmgr cap + scoped `/tmp` writable namespace for explicit
filesystem-service delegation). The native user-space supervisor `src/user/init.c` reads
`/init.policy`, starts services with narrowed capability bundles and paired
server endpoint caps, owns client endpoint registration in its namespace
scope, and supports tagged RPC, peer-death fail-closed lookup,
start/restart/stop, authorization-denial checks and logging over an ordinary
ring-3 process. The
dedicated `make init-test` image boots directly into init without the kernel
shell; the default image retains the shell as recovery/debug CLI. See
[userlib.md](userlib.md) for native library limits and [services.md](services.md)
for capability, namespace and service semantics.

The published native ABI is frozen at v1.0 independently of the kernel
release: `finte_abi.h` + syscall 222 `ABI_INFO` negotiate major/minor/features
and buffer size, and `make sdk`/`make sdk-test` package and run the headers,
`libfinte` archives, linker scripts and sample app. Exact register conventions,
frozen syscall numbers and capability rules are in [abi.md](abi.md),
[fnka/kernel/syscall-abi.md](fnka/kernel/syscall-abi.md) and [sdk.md](sdk.md).

The Linux personality additionally exposes `listen` (50), `accept` (43) and
`accept4` (288); the native ABI has no listener syscall yet.

`procs` exercises this ABI with four processes: message passing, shared memory,
private-data isolation, a 50 ms sleep, two CPU-bound tasks with a heartbeat, and
a deliberate read of supervisor memory that kills only the offending process.

A user stack starts at four pages and grows on demand to 64 pages; a fault
below the process's `stack_limit` is fatal, which is the hard guard region.
The initial stack top is randomized within a 16 MiB window, the first
anonymous mapping base within a 4 MiB window, and static-pie/dynamic-pie
images are supported. Automatic reclaim under PMM pressure is still missing;
swap remains explicit.

## 13. HAL and portability

The core sees only `src/include/finte/hal.h`: console, monotonic time, CPU-local
state, IRQ masks, spinlocks, page allocation, context switching, block I/O and a
firmware-call window. Platform-specific boot data and UEFI hooks live in
`src/arch/x86_64/hal_x86.h`; the host image hook lives in
`src/host/hal_host.h`; the generic three-strike watchdog is in `src/core/`.

- **x86_64** (`src/arch/x86_64/`): VGA/GOP/serial consoles, PIT/LAPIC/TSC
  timers, CR3 address spaces, ATA/AHCI/UEFI block devices.
- **arm64** (`src/arch/arm64/`): QEMU `virt` with a PL011 console, `CNTPCT_EL0`
  timebase, PSCI power-off/CPU_ON, DAIF interrupt masking, identity MMU with
  per-process TTBR0 roots, packed context switch, EL0 exception vectors and
  `svc #0` syscalls, GICv2 timer/IPI, and a polled legacy/modern virtio-mmio
  block driver.
- `make arm64-test` boots the arm64 ELF, runs the same **435** core checks plus
  a 4-CPU SMP Flow test (`arm64 smp flow: serial=OK parallel=OK fuel=OK
  status=OK max=4 cpus=f`), the 4-CPU SMP stress/lockdep stage (`arm64 smp
  stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192
  pages=192 cpus=4 lockdep=OK status=OK`), runs the native user-space init/service supervisor
  (`arm64 user: init.elf PASS`, including service RPC/auth/kill/restart/stop
  checks) and the four-process IPC/shared-memory/preemption demo at EL0. The
  arm64 port has no kernel shell; `arm64-disk-test` exercises lfc1/ext4/NTFS
  directly from `kmain_arm64`. The Linux ring-3 syscall runtime is explicitly
  unsupported on arm64 (compile-time excluded, ENOSYS stubs/SVC guard, tested
  by the `arm64 compat: ... guard=OK` marker); the capability persona remains
  arch-neutral for kernel/host demos.
- The public CPU/context fields are neutral (`hw_id`, `timer_mode`,
  `addr_space`, `sp`), so adding another platform does not change core code.

## 14. Why this shape performs

- **No path resolution.** A handle is an index; a cap is an index plus a rights mask.
- **Bounded object tables.** No global lock, no allocator on lookup.
- **O(1) run queues.** Intrusive FIFO lists, not a red-black tree scan.
- **No kernel-thread-per-process spawn cost.** Kernel flow spawn is an object
  allocation, stack/context setup and queue insertion; user processes add
  demand-paged address spaces and COPY-ON-WRITE fork when needed.
- **Fixed messages.** Channel send copies 48 bytes into a ring; no allocation, no fragmentation.
- **Bulk by capability.** Payloads stay in arenas; the kernel does not copy megabytes.
- **Persona opt-in.** Native flows pay nothing for Linux compatibility; the translator only runs when a flow is marked Linux.
- **Fuel caps tails.** A misbehaving flow is throttled at slice granularity instead of running to completion.

The trade-offs are equally explicit: preemptive but coarse-grained SMP (a
global core lock), static flow affinity, fixed-size process tables and mapping
budgets, copy-on-write lfc1 with incremental sync, an x86-only Linux/a.out
compatibility path, kernel-resident critical drivers alongside an allowlisted
ring-3 driver host (QEMU edu) with explicit device grants and x86 VT-d
confinement; arm64 has bounded DTB/ACPI platform discovery (including
MCFG/DSDT/IORT PCIe/SMMU resources), GICv2/GICv3 with minimal wired SPI
registration, multi-instance SMMUv3 probe/wider-SID geometry and
stage-2/stream-table DMA enforcement with dynamic tables, explicit teardown
and wired event/GERROR interrupts with shared-line dispatch for the QEMU PCIe
`edu` driver path under DTB and AAVMF ACPI (live tests cover one mapped
16-bit SMMU below 4 GiB and two probed dynamic SMMUv3 instances; >4 GiB device
DMA, concurrent multi-SMMU translation, MSI/ITS and other devices remain open).
These are the boundaries of v0.0.2, not accidents.

## 15. Comparison with Linux

| concern | Linux | Finte v0.0.2 |
| --- | --- | --- |
| authority | uid/gid + mode/ACL + namespaces | capability per object + rights |
| process model | fork/exec, process tree | immutable flow image, explicit graph |
| fd table | inherited across fork | cap table, installed explicitly |
| names | global VFS + mount namespace | persona policy; core has no paths |
| scheduling | CFS/EEVDF, preemptive, SMP | two-band per-CPU FIFO, preemptive, up to 8 CPUs |
| IPC | pipes, sockets, shared memory | fixed messages + cap transfer + arena |
| error style | return value + errno | status + value |
| compatibility | native | Linux persona subset + ring-3 static-pie musl |
| isolation | MMU + rings | ring 3 for user processes; native flows ring 0 |

The point is not that one is universally better. Finte explores what a core looks like when authority and finiteness are the primary design constraints, and then adds enough Linux shape to run useful code.
