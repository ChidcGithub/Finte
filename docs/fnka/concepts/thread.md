# Thread contract

> **Status:** Implemented in the core and native ring-3 ABI — `fthread_t` is
> the scheduler-dispatched execution entity; Flows own bounded Thread sets with
> Serial and Parallel modes, joinable Thread IDs, suspend/cancel quiescence and
> fault escalation. Native syscalls `THREAD_CREATE`/`JOIN`/`EXIT` (231-233),
> `THREAD_SET_TLS`/`GET_TLS` (239/256) and `<thread.h>` wrappers start
> user-mode Threads sharing their Flow's address space and file table; each
> Thread owns a private 32-slot capability table copied from its creator and a
> Thread-local FS-service binding, independent per-Thread TLS bases and signal
> state (blocked masks and saved handler frames; Linux-compat altstacks are
> also per Thread; native `SIGPROCMASK`/`SIGRETURN` operate on the calling
> Thread, while handlers and pending signals stay Flow/process-wide), plus
> immutable per-Thread capability restrictions (visible slot mask + rights
> ceiling, inherited and intersected on creation).
>
> **Normative for:** the CPU execution entity, its relationship to a Flow,
> scheduling state and lifetime.
>
> **Related:** [Flow](flow.md), [Fuel](fuel.md), [Scheduler](../kernel/scheduler.md),
> [Capability](capability.md).

## Resolved decisions (updated 2026-12-15)

1. **The first Thread is implicit; further Threads are explicit.** A Flow
   allocates one primary Thread at creation (public ID 1). Additional Threads
   are created with `finte_flow_thread_create()` before or after Flow start,
   up to `FINTE_MAX_FLOW_THREADS` (8) live Thread records per Flow.
2. **A Thread belongs to exactly one Flow.** The Flow owns its Thread set; a
   Thread cannot outlive its Flow.
3. **The scheduler dispatches Threads.** Run queues, sleep/throttle lists,
   serial queues, blocking state and CPU affinity operate on `fthread_t`; the
   Flow state is derived from its Thread set and lifecycle flags.
4. **Serial and Parallel modes.** Serial Flows dispatch at most one Thread at
   a time through a per-Flow FIFO serial queue. Parallel Flows may dispatch
   multiple Threads on different CPUs; work stealing remains disabled.
5. **Fault policy.** A fatal/self-terminating Thread escalates to terminating
   its owning Flow; siblings are cancelled and joined Threads report the
   termination code. Kernel faults panic.
6. **Cancellation is cooperative and quiescent.** Cancellation prevents new
   dispatch, wakes/moves waits to the reaper path, and waits for running
   Threads to leave the scheduler before external terminate returns; it never
   destroys a running stack asynchronously.
7. **Private per-Thread capability tables with restriction filters.** Every
   Thread owns a private 32-slot capability table copied from its creator at
   creation/fork, narrowed by immutable `cap_slots` and `cap_rights` masks;
   Thread creation grants no authority, later drops/installs stay Thread-local,
   and child restrictions are intersected with the creator's. Hidden entries
   remain in the copy but stay inaccessible.
8. **Threads are joinable by bounded ID.** `finte_flow_thread_join(flow, id,
   &code)` waits for exit and returns the exit/termination code; IDs may be
   reused after a Thread exits.

## 1. Definition

A **Thread** is the entity the scheduler dispatches onto a CPU. It owns:

- saved architecture context (`fhal_ctx_t`) and 32 KiB kernel stack;
- scheduling state, priority, quantum and runtime cycles;
- assigned CPU affinity and queue linkage;
- blocked/wake state, Channel/Flow wait links and pipeline wait links;
- a private 32-slot capability table (`caps[]`/`cap_count`) copied from its
  creator, a Thread-local FS-service binding (`fs_req_cap`/`fs_rep_cap`/
  `fs_bound`), and immutable capability restriction masks (`cap_slots`/
  `cap_rights`);
- per-Thread TLS base, blocked/saved signal masks, saved signal-handler trap
  frame, and Linux-compat alternate signal stack;
- optional entry function and argument for secondary Threads.

A Thread does **not** own signal actions/pending sets, Fuel, Channels, Arenas,
persona or task exit state. Signal actions and pending sets belong to the
process/Flow; Fuel, persona and task state belong to the owning Flow;
capability tables and FS bindings belong to each Thread and are released with
it or when its Flow exits.

## 2. Relationship to a Flow

```text
Flow
 ├── Fuel budget (shared)
 ├── lifecycle state, persona, exit code
 ├── Channels / Arenas (via Thread caps)
 └── Threads (bounded set, <= 8 live records)
      ├── Thread 1 (primary): ctx, stack, CPU, scheduling state, entry=prog,
      │                       private caps[], FS binding, TLS/signals
      └── Thread 2..: ctx, stack, CPU, scheduling state, entry/arg,
                      private caps[], FS binding, TLS/signals
```

Rules:

- A Flow is created with a primary Thread; its live Thread count becomes zero
  only when the Flow dies.
- A Serial Flow allows at most one executing/dispatched Thread at a time.
- A Parallel Flow allows multiple Threads to execute simultaneously on
  different CPUs.
- Creating a Thread copies the creator's capability table and FS binding with
  intersected restrictions, but creates no authority, Fuel, or new
  Channels/Arenas; later drops/installs are Thread-local.
- A Thread cannot outlive its owning Flow; the Flow finalizer runs after the
  last live Thread is reaped.
- A Thread fault or self-terminate has the explicit whole-Flow escalation
  policy described in [Flow](flow.md) §6.

## 3. Current object mapping

| Concept | Field |
| --- | --- |
| Identity | `fthread_t.slot` (pool index), `fthread_t.id` (0-based internal; public ID = `id + 1`), `flow` |
| Owning Flow | `fthread_t.flow` |
| Architecture context | `fthread_t.ctx` (`fhal_ctx_t`) |
| Kernel stack | `ctx->stack`, allocated by `hal_ctx_create()` (32 KiB) |
| Address space | `ctx->addr_space` (bound from Flow `space` at start) |
| Entry and argument | `entry`, `arg` (secondary Threads) |
| State | `state`, `queued`, `serial_queued`, `blocking`, `wake_pending`, `suspended_ready`, `started` |
| Current/last CPU | `fthread_t.cpu` |
| Serial Flow queue | Flow `serial_head`/`serial_tail`/`serial_scheduled`; Thread `serial_next` |
| Run queue link | `fthread_t.next_run` |
| Sleep link | `fthread_t.next_sleep` |
| Throttle link | `fthread_t.next_throttle` |
| Wait links | `wait_chan`, `wait_flow`, `wait_send`, `wait_next`, `pipe_next` |
| Priority / quantum | `priority`, `quantum` (default `FINTE_FUEL_QUANTUM`) |
| Runtime | `cycles`; Flow `stats` aggregates slices/fuel across Threads |
| Fuel | Flow `fuel`, `fuel_max` (shared by all Threads) |
| Capability table | `caps[]`, `cap_count`, `cap_slots`, `cap_rights` (private to each Thread) |
| FS binding | `fs_req_cap`, `fs_rep_cap`, `fs_bound` (private to each Thread) |
| Join/exit records | Flow `thread_started_mask`, `thread_done_mask`, `thread_exit_code[]` |
| Linux compatibility | `linux_tid`, `clear_child_tid`, `initial_fs_base`, `linux_frame[]` |

The Flow keeps a primary pointer `thread` (first live Thread for legacy
callers) plus the full `threads[]` array and counters `thread_count`,
`live_threads`, `running_threads`.

## 4. Thread lifecycle

Thread states share the Flow state numeric values, with `FREE`, `CREATED`,
`READY`, `RUNNING`, `BLOCKED`, `SLEEPING`, `THROTTLED`, `SUSPENDED`,
`TERMINATING`, and `DEAD`:

```text
CREATED
   |  flow start / started-flow thread create
   v
READY <-------------------+
   |  dispatch           |
   v                      |
RUNNING -------------------+ yield/preempt
   |  |
   |  +--> BLOCKED / SLEEPING / THROTTLED --> READY (wake/refill)
   |
   +--> SUSPENDED --> READY (Flow resume)
   |
   +--> DEAD (exit, fault/terminate cancellation)
```

Transitions:

| From | To | Trigger |
| --- | --- | --- |
| CREATED | READY / SUSPENDED | Thread start (via Flow start or started-Flow create) |
| READY | RUNNING | CPU dispatch |
| RUNNING | READY | Yield, quantum expiry/preemption |
| RUNNING | BLOCKED / SLEEPING / THROTTLED | Wait, sleep, shared Fuel exhausted |
| BLOCKED / SLEEPING / THROTTLED | READY | Wake, timer expiry, Fuel epoch refill |
| READY/RUNNING/BLOCKED/SLEEPING/THROTTLED | SUSPENDED | Flow suspend (ready Threads parked with `suspended_ready`) |
| SUSPENDED | READY | Flow resume |
| any started state | DEAD | Thread exit, Flow termination reap |

The normal exit path marks the Thread `DEAD`, records its per-Thread done bit
and exit code, unlinks it from the Flow Thread set, and updates the derived
Flow state. Only the last exiting Thread runs Flow finalization (address space
release, user process cleanup, waiter wake, capability drop, `flows_finished`).

## 5. Scheduling

- The scheduler dispatches Threads, not Flows.
- A ready Parallel Thread is placed on its assigned CPU's per-CPU run queue
  (two priority bands); per-CPU locks protect queues and the global state lock
  protects sleep/throttle/blocking transitions.
- A Serial Flow's ready Threads enter the Flow's FIFO serial queue; at most one
  `serial_scheduled` Thread is placed on a CPU run queue at a time. Blocking,
  sleeping, throttling, yielding or exiting schedules the next ready Thread.
- Fuel is charged to the owning Flow before dispatch using shared atomic
  accounting. A Thread that finds zero shared Fuel is throttled; epoch refill
  restores `fuel_max` and re-enqueues.
- Thread affinity is `fthread_t.cpu`; `finte_sched_migrate()` moves a Flow's
  primary Thread (and updates affinity for Parallel Flow Threads). Work
  stealing remains disabled in the current scheduler.
- A Flow suspend clears ready Threads from both run queues and the serial
  queue, parks them `SUSPENDED`/`suspended_ready`, and leaves blocked waits
  registered; wake while suspended parks instead of dispatching.
- A Flow cancel moves non-running Threads off wait/sleep/throttle/run/serial
  lists and re-enqueues them to be reaped without switching into their user
  context; running Threads are reaped when they next return to the scheduler.

## 6. Creation, join and authority

- Thread creation occurs through the core API
  `finte_flow_thread_create(flow, name, entry, arg, priority, cpu, &out_id)`.
  `priority` is accepted in the low bands; `cpu` pins the Thread when it is
  below the online CPU count, otherwise the round-robin assignment is kept.
- A created Thread receives a private copy of the creator Thread's capability
  table and FS-service binding with intersected restriction masks; the
  creator's table and sibling Thread tables are unchanged, and later drops or
  installs in either Thread are independent.
- `finte_flow_thread_join(flow, id, &code)` waits cooperatively for a Thread's
  done record and returns its exit code. Self-join returns
  `FINTE_ERR_DEADLOCK`; invalid IDs return `FINTE_ERR_NOENT`; pre-start join
  returns `FINTE_ERR_STATE`; joining from outside a schedulable Flow context
  returns `FINTE_ERR_AGAIN` if the Thread is still live.
- A Thread may exit individually with `finte_flow_exit(flow, code)`; the Flow
  stays live while other started Threads remain. Fatal/self-termination of the
  Flow escalates cancellation to all sibling Threads.

## 7. Cancellation and faults

Cancellation is a request with quiescence:

1. The Flow is marked `TERMINATING`/`abort` with `terminate_code`.
2. Non-running Threads are detached from waits/sleep/throttle/run/serial
   queues and queued for the reaper path; running Threads are not destroyed
   asynchronously.
3. Each Thread reaches `DEAD` in the scheduler without re-entering user code.
4. The last Thread runs Flow finalization (release address space/user process
   state, wake waiters, drop caps, bump `flows_finished`).
5. An external `finte_flow_terminate()` caller waits until the Flow is `DEAD`;
   a self-cancelling Flow unwinds at its next scheduling point.

Fault policy:

- A fatal Thread fault/self-termination terminates the owning Flow and cancels
  siblings; all joined Threads report the termination code.
- Kernel faults panic; unexpected x86/arm64 user faults retain the process
  kill path and watchdog accounting.
- Finer-grained fault policies (kill-only-Thread or supervisor fault events)
  remain future work.

## 8. Invariants

1. A Thread belongs to exactly one Flow for its lifetime.
2. A Thread never has broader capability authority than its creator or its
   restriction masks; Thread creation adds no authority and drops/installs stay
   Thread-local.
3. A Thread is never simultaneously running on two CPUs.
4. A Thread is not freed while it is running, blocked or queued; context and
   stack are released by the scheduler finalizer after switching away.
5. A Flow does not disappear while one of its Threads is still executing.
6. Fuel is charged to the Flow, not created per Thread.
7. A Serial Flow never has two executing Threads.
8. A dead Thread is never scheduled again; a dead Flow is never resumed.
9. Suspending a Flow parks ready Threads and prevents new user execution;
   resume passes them through the normal Serial/Parallel enqueue path.

## 9. Migration and ABI status

Completed in the multi-Thread pass:

1. Added bounded Flow Thread sets, primary pointer, thread count/live/running
   counters and per-Thread IDs/start masks/done masks/exit codes.
2. Added Serial FIFO scheduling and Parallel multi-CPU dispatch over the
   existing Thread scheduler.
3. Implemented shared Flow Fuel charging under the scheduler state lock with
   atomic stats and epoch refill.
4. Implemented explicit Flow/Thread `SUSPENDED` and `TERMINATING` behavior,
   queue cleanup, quiescent external suspend/terminate, and Flow Groups.
5. Implemented join, per-Thread exit codes, self-join rejection, dynamic
   Thread creation and whole-Flow fault escalation.
6. Extended `fflow_info_t`/`FLOW_INFO` with mode, Thread counts and flags;
   added host (30 tests) and kernel (9 sections, 435 checks) coverage.
7. Preserved Linux compatibility and x86_64-only Linux scope; Linux
   `clone(CLONE_VM)` now creates sibling native Threads in one Parallel Flow
   sharing `fproc_t`, with Thread-only `exit`, whole-Flow `exit_group`,
   `CLONE_CHILD_CLEARTID` futex wake and per-Thread TLS/signal/capability
   state (`linux-threads.elf`).

Native user ABI (implemented):
`THREAD_CREATE(entry, arg, stack_top, flags, cap_slots, cap_rights)` validates
an executable user entry and 16-byte-aligned writable user stack, creates a
Thread in the caller Flow (IDs 1-based, grants no capability) and enters
ring 3/EL0 with `arg` in the first argument register. `flags` bit 0
(`FINTE_THREAD_CREATE_RESTRICT`) enables the per-Thread capability masks:
`cap_slots` limits visible Thread capability slots and `cap_rights` is the
rights ceiling; both are intersected with the creator's masks and inherited by
child Threads. With bit 0 clear the masks are ignored and inherited unchanged;
invalid `flags`/`cap_rights` bits fail. The Thread also receives a private copy
of the creator's 32-slot table and FS binding; hidden entries remain in the
copy but are inaccessible. Checks return effective narrowed rights, derived
installs/grants preserve no broader rights, installs use visible free slots,
and hidden slots cannot be dropped/masked/revoked; drops/installs remain local
to that Thread.
`THREAD_JOIN(tid, out_code*)` waits and returns
the per-Thread exit code; `THREAD_EXIT(code)` exits only the calling Thread.
`FLOW_SELF_CAP` installs explicit `READ|CONTROL|SIGNAL|GRANT` rights on the
caller's own Flow; `FLOW_INFO_CAP` (READ) reports the extended 80-byte Flow
info; `FLOW_SUSPEND_CAP`/`RESUME_CAP`/`TERMINATE_CAP` require `CONTROL`.
`THREAD_SET_TLS(base)`/`THREAD_GET_TLS()` set/read the calling Thread's user
TLS base (x86_64 FS base / arm64 TPIDR_EL0); the scheduler saves and restores
it per Thread context, a new Thread starts at base 0, and non-zero bases must
lie in the user window. `SIGPROCMASK` (41) changes the calling Thread's blocked
signal mask and returns the previous mask; a new Thread inherits the creator's
blocked mask. `SIGRETURN` restores the calling Thread's saved frame/mask, and
signal checks use the current Thread's mask. Signal handlers and pending
signals remain process/Flow-wide. Native user process Flows run in Parallel
mode.
Process exit (`60`) and fatal Thread faults terminate all sibling Threads;
`<thread.h>` wraps the verbs and provides `thread_create(fn, arg, stack_top)`
and `thread_create_restricted(fn, arg, stack_top, cap_slots, cap_rights)` via
a user trampoline that exits with code 0 when `fn` returns.

Next stages / partial items:

1. Dedicated Thread objects if needed by a future ABI (Thread handles remain
   Flow-scoped IDs; private per-Thread capability tables, Flow/Group control
   capabilities and per-Thread restriction masks are implemented).
2. Extend native user-space synchronization beyond the implemented atomic
   mutex/semaphore/condition-variable primitives (`sync.h`, cooperative
   `thread_yield()` waits) toward blocking futex-like waits and robust
   owner-death handling; the deterministic 4-CPU SMP stress stage, sustained
   64-round stage and lock-order dependency checker run in x86 4-CPU `hwtest`
   and arm64 boot.
3. Allow finer fault policy selection per Flow/fault class.
4. Broaden Linux compatibility syscall coverage beyond the current x86_64
   fixture set (remaining limits in `docs/compat.md`).

## 10. Remaining open questions

- Whether Threads are joinable, detached, or both at the user ABI level.
- Whether dedicated Thread objects are needed beyond Flow-scoped IDs; private
  per-Thread capability tables and restriction masks are implemented.
- How cancellation interacts with in-flight kernel operations and IPC across
  all architectures.
- Whether Thread migration of individual Threads should be exposed to users.
- How user and kernel stacks are represented across further architectures.
- Whether Flow Groups should be representable as capabilities in the native
  ABI while remaining organization-only (no authority grant).
- How far to extend the x86_64 Linux compatibility syscall surface and whether
  any non-x86_64 Linux persona should be supported.

## 11. Test evidence

- `src/tests/test_main.c`: 32 host tests, including `flow/thread split`,
  `flow lifecycle`, `flow threads/fuel`, `flow suspend/cancel` and
  `flow groups`; they verify Serial non-overlap, Parallel overlap, copied
  private capability tables with Thread-local drops/installs and post-creation
  isolation, restriction masks, shared Fuel/epoch math, join codes and
  deadlock rejection, suspend with pending Channel waits, terminate
  quiescence/waiters/capability drop, fault escalation, and group
  suspend/resume/terminate.
- `make selfcheck`: 9 sections, 435 core checks pass on the host.
- `make arm64-test`: 4-CPU arm64 boot with 9-section self-check and dedicated
  SMP Flow test `arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK
  max=4 cpus=f` (observed simultaneous execution on all four CPUs plus shared
  Fuel accounting).
- `make abi-test`, `make qemu-test` (`hwtest` reruns the 9-section suite with
  4 x86 CPUs online), `make linux-test`, `make aout-test`, `make usersh-test`:
  existing process, pthread/Linux compatibility, a.out and shell pipelines
  remain green. `thread.elf` (`[thread] OK`, `abi] ... thread=OK ...`) runs in
  both the x86_64 1-CPU and arm64 4-CPU ABI suites and exercises native
  Thread create/join/exit codes, user-space mutex contention/serialization,
  mutex trylock, semaphore wait/wake and condition-variable broadcast (three
  and two worker Threads respectively), per-Thread TLS base isolation, private
  per-Thread capability-table drop/install isolation, blocked signal-mask
  inheritance/isolation/delivery and capability slot/rights restriction
  isolation with nested-Thread inheritance across scheduler switches,
  process-exit/fault sibling cancellation, Flow capability-checked control and
  Flow Groups over a capability-transferred child Flow. The raw
  `linux-sigthread.elf` and `linux-threads.elf` fixtures in `make linux-test`
  check Linux `clone(CLONE_VM)` native-Flow Thread execution: per-Thread
  signal mask/altstack isolation, per-Thread tid/TLS, `CLONE_*_SETTID`,
  `CLONE_CHILD_CLEARTID` futex wake, Thread-only `exit` and process-wide
  `exit_group`.
