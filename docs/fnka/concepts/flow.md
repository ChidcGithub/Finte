# Flow contract

> **Status:** Implemented in the core and native ring-3 ABI.
> Explicit Flow states, serial/parallel multi-Thread execution, shared Fuel,
> suspend/resume, termination quiescence, and Flow Groups are implemented and
> tested on x86_64 and arm64. Native verbs `THREAD_CREATE`/`JOIN`/`EXIT`,
> `FLOW_SELF_CAP`, `FLOW_INFO_CAP`, `FLOW_SUSPEND_CAP`/`RESUME_CAP`/
> `TERMINATE_CAP` and `FLOW_GROUP_*` expose the lifecycle with capability
> checks and mirror extended Flow info in `finte_flow_info_t`.
>
> **Normative for:** task identity, Flow lifecycle, ownership of Fuel,
> Channels and Arenas, per-Thread capability-table scope within a Flow,
> Flow-level concurrency policy, and Flow Groups.
>
> **Related:** [Thread](thread.md), [Fuel](fuel.md), [Capability](capability.md),
> [Channel](channel.md), [Arena](arena.md), [Scheduler](../kernel/scheduler.md).

## Resolved decisions (updated 2026-12-15)

1. **Flow owns task state; Thread owns execution state and authority context.**
   Fuel, persona, lifecycle state, Flow Groups and the bounded Thread set
   belong to the Flow. Register context, kernel stack, CPU affinity, Thread ID,
   scheduler linkage, a private 32-slot capability table copied from the
   creator, and Thread-local FS-service bindings belong to the Thread. Channels
   and Arenas are referenced through capabilities in Thread tables.
2. **A Flow owns a Thread set.** `finte_flow_create()` /
   `finte_flow_create_mode()` allocate a primary Thread; additional Threads
   are added with `finte_flow_thread_create()` before or after start, up to
   `FINTE_MAX_FLOW_THREADS` (8) live Thread records per Flow.
3. **Concurrency mode is immutable.** `FINTE_FLOW_MODE_SERIAL` is the default
   for `finte_flow_create()`. `finte_flow_create_mode()` selects either
   `FINTE_FLOW_MODE_SERIAL` or `FINTE_FLOW_MODE_PARALLEL`; any other mode is
   rejected with `FINTE_HANDLE_NONE`. Serial and Parallel Flows share the same
   lifecycle, Fuel and cancellation rules.
4. **Flow start is one-shot.** `finte_flow_start()` starts the primary and all
   Threads created while the Flow was unstarted. A second start returns
   `FINTE_ERR_STATE`. Restart requires a new Flow.
5. **Flow exit/termination drops all Thread capability tables and wakes
   waiters.** A Flow is `DEAD` only after its last live Thread has exited or
   been reaped; Thread release clears that Thread's table and Flow
   finalization clears remaining tables.
6. **Suspend/resume and termination are explicit and quiescent.** Both are
   implemented with legal-transition checks, Thread-level queue cleanup and
   external quiescence waits.
7. **Flow Groups are organization only.** Group membership never grants
   capabilities, Fuel or authority.
8. **Capabilities are Thread-private and copy-on-create.** Each Thread owns a
   32-slot capability table copied from its creator and narrowed by immutable
   per-Thread slot masks and rights ceilings; creating a Thread adds no
   authority and no capability slot, drops/installs stay Thread-local, and
   child Threads cannot widen the creator's restrictions.

## 1. Definition

A **Flow** is a unit of work and task-level identity. It owns or references:

- a Fuel budget shared by all its Threads;
- task-level state, exit code, persona and name;
- an immutable concurrency mode and a bounded set of Threads, each with its
  own private capability table and FS-service binding;
- Channels and Arenas through capabilities held by its Threads.

A Flow is not a CPU register context. The CPU context belongs to a Thread.

## 2. Object model

`fflow_t` in `src/include/finte/object.h` contains:

| Field group | Fields | Owner |
| --- | --- | --- |
| Identity | `self`, `slot`, `name`, `prog`, `persona` | Flow |
| Lifecycle | `state`, `started`, `suspended`, `terminating`, `abort`, `exit_code`, `terminate_code` | Flow |
| Concurrency | `mode`, `thread`, `threads[]`, `thread_count`, `live_threads`, `running_threads`, `thread_started_mask`, `thread_done_mask`, `thread_exit_code[]`, serial queue links | Flow |
| Budget | `fuel`, `fuel_max` | Flow |
| Waiters | `waiters` (Thread list) | Flow |
| Accounting | `stats` | Flow aggregate |
| Persona | `linux` | Flow |
| User binding | `user`, `space` | Flow |

`fthread_t` owns identity (`slot`, `id`, `flow`), execution state (`state`,
`queued`, `serial_queued`, `blocking`, `wake_pending`, `suspended_ready`,
`started`), entry/argument (`entry`, `arg`), context (`ctx`, `cycles`, `cpu`,
`priority`, `quantum`), scheduler/wait links (`next_run`, `next_sleep`,
`next_throttle`, `wait_next`, `serial_next`, `wait_chan`, `wait_flow`), a
private capability table (`caps[]`, `cap_count`) with restriction masks
(`cap_slots`, `cap_rights`), and Thread-local FS bridge endpoints
(`fs_req_cap`, `fs_rep_cap`, `fs_bound`). `finte_flow_info_t.caps` reports the
queried Thread's capability-table count.

`fflow_group_t` owns a small fixed pool (`FINTE_MAX_FLOW_GROUPS = 16`,
`FINTE_FLOW_GROUP_MEMBERS = 16`) with `self`, `name`, `members[]` and
`member_count`. A Flow Group is a node of type `FINTE_NODE_FLOW_GROUP` and
holds node references to its members so their handles remain valid for group
cleanup.

`fflow_info_t` (verb `FLOW_INFO`, 11) now also reports `mode`, `threads`,
`live_threads`, `running_threads` and `flags` (`FINTE_FLOW_INFO_SUSPENDED`,
`FINTE_FLOW_INFO_TERMINATING`).

## 3. State machine

```text
FREE
  |  create
  v
CREATED --suspend--> SUSPENDED --resume--> CREATED   (before start)
  |  |                    |
  |  |  start             | start (stays suspended)
  |  v                    v
  | READY <---resume--- SUSPENDED
  |  |                    ^
  |  v                    |
  | RUNNING --suspend-----+
  |  |  ^
  |  |  +-- yield/preempt/wake
  |  +----> BLOCKED / SLEEPING / THROTTLED
  |  |
  |  +----> TERMINATING --last Thread reaped--> DEAD
  |
  +--terminate (unstarted, immediate)----------> DEAD
```

| State | Meaning | Entry paths |
| --- | --- | --- |
| `FINTE_FLOW_FREE` (0) | Pool slot unused | Reset/release |
| `FINTE_FLOW_READY` (1) | Runnable Threads exist; none running | Start, wake, resume, yield |
| `FINTE_FLOW_RUNNING` (2) | At least one Thread is executing or dispatched | Dispatch |
| `FINTE_FLOW_BLOCKED` (3) | No runnable Thread; live Threads blocked on waits | Block on Channel/Flow |
| `FINTE_FLOW_SLEEPING` (4) | Live Threads sleeping on timers | Sleep |
| `FINTE_FLOW_THROTTLED` (5) | Live Threads waiting for a Fuel epoch | Fuel exhaustion |
| `FINTE_FLOW_DEAD` (6) | Terminal/terminated state; never scheduled | Last exit or unstarted terminate |
| `FINTE_FLOW_CREATED` (7) | Allocated, not started | Flow creation; resume before start |
| `FINTE_FLOW_SUSPENDED` (8) | Suspended; no Thread may execute | Suspend |
| `FINTE_FLOW_TERMINATING` (9) | Cancellation requested; Threads being reaped | Terminate on started Flow |

When a Flow has multiple Threads, its state is derived from the whole Thread
set: `CREATED` before start; `TERMINATING` while terminating; `SUSPENDED`
while suspended; `DEAD` when `live_threads == 0`; otherwise `RUNNING` if any
Thread is running/dispatched, else `READY`, else `BLOCKED`, else `SLEEPING`,
else `THROTTLED`. `FINTE_FLOW_DEAD` is the terminal "terminated" state.

### Transition API and errors

The core control API is trusted kernel/control-plane code. Transition methods
return `fret_t`; invalid handles return `FINTE_ERR_NOENT`, and illegal state
transitions return `FINTE_ERR_STATE`:

- `finte_flow_start(flow)`: legal once from `CREATED` or a pre-start suspended
  Flow; second start, start after `DEAD`, or start while terminating returns
  `FINTE_ERR_STATE`.
- `finte_flow_suspend(flow)`: legal from `CREATED`, `READY`, `RUNNING`,
  `BLOCKED`, `SLEEPING`, `THROTTLED`; already `SUSPENDED`, `TERMINATING`, or
  `DEAD` returns `FINTE_ERR_STATE`. Returns `FINTE_ERR_BUSY` only if a caller
  outside a Flow context cannot cooperatively wait for active Threads.
- `finte_flow_resume(flow)`: legal only from `SUSPENDED`; otherwise
  `FINTE_ERR_STATE`.
- `finte_flow_terminate(flow, code)`: legal from any non-`DEAD`, non-`FREE`
  state. Repeating termination while `TERMINATING` is idempotent (`FINTE_OK`);
  terminating a `DEAD` Flow returns `FINTE_ERR_STATE`.
- `finte_flow_thread_create(flow, name, entry, arg, priority, cpu, &id)`:
  rejected with `FINTE_ERR_STATE` on a terminating/dead Flow,
  `FINTE_ERR_INVAL` for a null entry, `FINTE_ERR_LIMIT` at the Thread bound.
- `finte_flow_thread_join(flow, id, &code)`: returns `FINTE_ERR_NOENT` for an
  unknown ID, `FINTE_ERR_STATE` before the Flow/Thread starts,
  `FINTE_ERR_DEADLOCK` when a Thread joins itself, and `FINTE_ERR_AGAIN` when
  called outside a schedulable Flow context while the target is still live.

Thread IDs are 1-based in the public API: the primary Thread is ID 1; created
Threads receive the next free ID + 1 (normally 2, 3, ...). IDs are bounded by
`FINTE_MAX_FLOW_THREADS`; an ID may be reused after its prior Thread exits.

## 4. Concurrency modes

### Serial Flow

- At most one Thread is dispatched at a time.
- Multiple Threads may exist; ready Threads wait in a per-Flow FIFO serial
  queue (`serial_head`/`serial_tail`), and `serial_scheduled` tracks the one
  Thread currently dispatched/running.
- Yielding, blocking, sleeping, throttling or exiting gives the next ready
  serial Thread its turn.
- Task-level mutable state needs no additional kernel locking.

### Parallel Flow

- Multiple Threads may be dispatched simultaneously on different CPUs.
- Each Thread retains its own context, stack, CPU affinity and runtime
  counters; shared state requires explicit user synchronization.
- Fuel charging is serialized under the scheduler state lock and uses atomic
  decrement/read, so the Flow's `fuel`/`fuel_max` budget is shared.
- Cancellation marks the Flow terminating and cancels all Threads; an external
  caller waits until every Thread is reaped and the Flow finalizer has run.

## 5. Fuel rules

- Fuel is Flow-owned and shared by all Threads in both modes.
- Each dispatch charges `min(Thread.quantum, Flow.fuel)` from the shared
  budget before switching into the Thread; accounting is atomic across CPUs.
- When shared Fuel reaches zero, runnable Threads become `THROTTLED`; epoch
  refill restores `fuel_max` and makes throttled Threads runnable again.
- Suspended Flows are never dispatched and therefore burn no Fuel. A Thread
  that was already throttled when its Flow was suspended may be refilled by a
  later epoch, but it remains `SUSPENDED`/`suspended_ready` until resume.

## 6. Thread lifecycle, join and fault policy

- A Flow is created with a primary Thread (ID 1, entry `prog->entry`); it runs
  when the Flow starts. Additional Threads run `entry(flow, arg)`.
- A Thread that returns normally records exit code 0. A Thread may call
  `finte_flow_exit(flow, code)` (or send `FLOW_EXIT`) to exit only itself with
  that code. The Flow remains live until its last started Thread exits.
- `finte_flow_thread_join(flow, id, &code)` waits for that Thread's exit and
  returns its exit code. Joining an already-exited Thread returns the recorded
  code again; joining a Thread of a dead Flow reports the Flow exit code if
  the per-Thread record was not set.
- **Fault policy:** a fatal Thread fault or explicit self-termination
  (`finte_flow_terminate(finte_flow_handle(flow), code)` from a Thread)
  escalates to terminating the whole Flow with `code`: sibling Threads are
  cancelled, waiters wake, capabilities drop, and all joined Threads report
  the termination code. Kernel faults still panic; user faults retain the
  process/Flow kill path.
- Thread creation inherits the Flow's capability context and does not alter
  `cap_count` or grant new capabilities.

## 7. Suspend, resume and termination quiescence

### Suspend/resume

- `finte_flow_suspend()` sets the Flow `suspended` flag and `SUSPENDED` state.
  Ready Threads are removed from CPU run queues or the serial queue and marked
  `FINTE_THREAD_SUSPENDED` with `suspended_ready = 1`.
- Threads already running return to the scheduler at their next dispatch
  boundary and are parked `SUSPENDED` without resuming user execution.
- Blocked/sleeping Threads keep their wait registration; a wake that arrives
  while suspended marks the Thread `SUSPENDED`/`suspended_ready` instead of
  running it.
- When called from another Flow, suspend waits for active Threads to quiesce
  before returning. When a Flow suspends itself, it suspends at its next
  scheduling point. Suspending before start is allowed and remains suspended
  across `finte_flow_start()`.
- `finte_flow_resume()` clears suspension and enqueues `suspended_ready`
  Threads through the normal Serial/Parallel enqueue path.

### Terminate/cancel

- Terminating a started Flow sets `TERMINATING`/`abort`, removes non-running
  Threads from waits, sleep/throttle lists and run/serial queues, and
  re-enqueues them to be reaped by the scheduler without ever switching into
  their user context.
- Running Threads are killed when they next return to the scheduler (timer
  preemption/yield/block/syscall boundary); their context and stack are
  destroyed by the scheduler's finalizer.
- An external caller waits until the Flow state is `DEAD`, its last Thread
  has been reaped, capabilities are dropped and waiters are woken. A Flow
  cancelling itself returns immediately and unwinds with `terminate_code` at
  its next scheduling point.
- Terminating an unstarted Flow is synchronous: all Thread records are
  released, capabilities dropped, waiters woken, done records populated, and
  state becomes `DEAD`.
- A dead Flow is never restarted, resumed, suspended or scheduled again.

## 8. Flow Groups

- `finte_flow_group_create(name)` allocates a `FINTE_NODE_FLOW_GROUP` object
  (pool size 16).
- `finte_flow_group_add/remove/count` manage up to 16 member Flow handles.
  Adding is idempotent; adding a dead/free Flow returns `FINTE_ERR_STATE`;
  duplicate/limit/error paths leave membership unchanged. Membership holds a
  node reference to each member.
- `finte_flow_group_suspend/resume` operate on all live members, skip dead or
  already-in-target-state members (idempotent group operations), and defer a
  member that is the calling Flow until last.
- `finte_flow_group_terminate(group, code)` is two-phase and deterministic:
  it first marks every live member `TERMINATING` (non-blocking), then waits
  for each started member to reach `DEAD`, and finally terminates a calling
  Flow member last. Repeated group termination is idempotent for dead members.
- Groups grant no capabilities, Fuel, Channels, Arenas or namespace access and
  never transfer authority between members.

## 9. Linux compatibility mapping

Linux `clone(CLONE_VM)` creates a sibling native `fthread_t` in the caller's
Parallel Flow instead of a separate Flow. Threads share the process object
(`fproc_t`), address space, descriptor table and signal dispositions, keep
private copied capability tables/FS bindings and per-Thread register/TLS/
signal-mask/altstack state, and are bounded by `FINTE_MAX_FLOW_THREADS` (8).
Thread-only `exit` leaves siblings running; `exit_group` terminates the Flow;
`CLONE_CHILD_CLEARTID` clears the user word and wakes futex waiters; the
process record and parent `SIGCHLD` are finalized only after the last Linux
Thread exits. Ring-3 Linux compatibility remains x86_64-only.

## 10. Invariants

1. A Flow has exactly one persona and one immutable concurrency mode.
2. Capability rights never exceed granted rights; Thread creation grants none.
3. A Flow starts at most once; a dead Flow is never scheduled or resumed.
4. A Serial Flow never has two Threads executing simultaneously.
5. A Parallel Flow's Threads share one Fuel budget charged under lock/atomics.
6. A Thread never outlives its owning Flow; the Flow finalizer runs only after
   the last live Thread is reaped.
7. Suspended Flows execute no user code and burn no Fuel.
8. Termination waits for quiescence externally; cancellation never destroys a
   running stack asynchronously.
9. Flow Group operations never add authority and release member references on
   group destruction.

## 11. Remaining open questions / partial ABI

- Native Thread/Flow/Flow-group ring-3 verbs are exposed (`223-229`,
  `231-238`) with `<thread.h>` wrappers; Threads remain Flow-scoped IDs and
  Flow/Group handles are explicit capabilities. Per-Thread TLS base
  (`THREAD_SET_TLS`/`GET_TLS`), per-Thread signal masks/altstack/saved handler
  frames (actions and pending sets remain Flow/process-wide), private
  per-Thread 32-slot capability tables copied from their creators,
  Thread-local FS bindings, and per-Thread capability restrictions
  (`FINTE_THREAD_CREATE_RESTRICT` slot mask + rights ceiling, inherited and
  enforced centrally across checks/installs) are implemented; dedicated Thread
  objects remain deferred.
- Linux compatibility is x86_64-only for ring-3 ELF/a.out; Linux
  `clone(CLONE_VM)` threads use native sibling Threads in one Parallel Flow
  bounded by the 8-Thread Flow limit.
- More granular fault policies (kill-only-Thread, fault events to a
  supervisor) remain future work; current fault policy terminates the Flow.
- User-space synchronization primitives remain planned. Kernel-level
  deterministic 4-CPU SMP stress with blocking channels, arenas, capability
  churn, page allocation and lock-order dependency checking is implemented
  (`arm64 smp stress` / `[hw] smp stress`); sustained stress remains open.

## 12. Test evidence

- `src/tests/test_main.c`: 32 host tests including `flow lifecycle`,
  `flow threads/fuel`, `flow suspend/cancel`, `flow groups` covering:
  transition matrix/illegal transitions, limits, Serial ordering, Parallel
  overlap, private per-Thread capability tables copied from creators with
  Thread-local drops/installs and restriction masks, shared Fuel
  accounting/epochs, Thread join codes/self-join rejection, suspend of runnable
  and Channel-blocked Flows with pending waits, terminate quiescence/waiter
  wake/cap drop, Thread
  fault escalation, group suspend/resume/terminate/cleanup and no-authority
  membership.
- `src/core/selftest.c`: 9 sections, 435 core checks (shared by x86_64 and
  arm64) including the same Flow lifecycle, Thread, Fuel, suspend/cancel and
  group scenarios.
- `make abi-test`, `make qemu-test` (`hwtest` reruns the 9-section suite with
  4 CPUs online plus `[hw] smp stress=OK ... lockdep=OK`), `make arm64-test`
  (arm64 4-CPU boot; `arm64 smp flow: serial=OK parallel=OK fuel=OK
  status=OK max=4 cpus=f`; `arm64 smp stress: flows=4 workers=8 roundtrips=96
  messages=192 allocs=192 caps=192 pages=192 cpus=4 lockdep=OK status=OK`).
- Native ring-3 ABI: `thread.elf` in the process ABI suite (`[thread] OK`,
  `abi] ... thread=OK ...`) on x86_64 and arm64 covers Thread create/join/exit,
  per-Thread capability-table drop/install isolation, process-exit/fault
  sibling cancellation, Flow self-cap/info, Flow suspend/resume/terminate and
  Flow Groups over a transferred Flow capability; the SDK probe requires
  `THREADS`/`FLOW_GROUPS` and reports `[sdk] flow=OK`. `linux-threads.elf` in
  `make linux-test` covers x86_64 Linux `clone(CLONE_VM)` on sibling Threads
  of one Parallel Flow (TLS/tid, clear-child-tid futex wake, Thread-only exit
  and whole-Flow `exit_group`).
- `make usersh-test`, `make linux-test`, `make aout-test`: existing pipeline,
  pthread/Linux compatibility and a.out regressions remain green.
