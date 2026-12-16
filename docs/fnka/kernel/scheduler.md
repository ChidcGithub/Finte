# Scheduler contract

> **Status:** Implemented core — per-CPU Thread run queues, Serial/Parallel
> Flow dispatch, shared Fuel charging, affinity, migration, timer preemption,
> suspend/resume parking and termination reaping exist. Work stealing is present
> in code but currently disabled; advanced policy scheduling remains partial.
>
> **Normative for:** run queues, dispatch, affinity, migration, preemption,
> sleep/throttle handling and idle behavior.
>
> **Related:** [Flow](../concepts/flow.md), [Thread](../concepts/thread.md),
> [Fuel](../concepts/fuel.md), [Interrupt model](interrupt-model.md).

## 1. Current model

The scheduler runs one Thread per CPU at a time. Each CPU owns:

- a two-band Thread run queue (`runq[0]`, `runq[1]`);
- a run-queue spinlock;
- a current-Flow pointer and a current-Thread pointer;
- timer, IPI, switch, steal and migration counters;
- page and stack caches.

A smaller global state lock protects:

- sleep and throttle lists;
- blocked/ready transitions;
- queue insertion, serial Flow queues and wake races;
- the `queued` / `serial_queued` flags.

Run-queue pops do not take the global state lock. Flow lifecycle state
(`SUSPENDED`, `TERMINATING`, `DEAD`) and derived Thread-set aggregates are
updated alongside these queues so an external suspend/terminate can quiesce
all Threads before returning.

## 2. Run-queue bands

`band_of()` maps:

- `priority == 0` to band 0;
- every other priority to band 1.

`runq_take_locked()` always drains band 0 before band 1. There is no aging,
fair share or priority inheritance. A continuous band-0 workload can starve
band 1.

Each primary Thread is assigned a CPU at Flow creation (and each additional
Thread at creation) by a round-robin `g_next_cpu` hint; explicit
`finte_flow_thread_create(..., cpu, ...)` can pin a Thread below the online CPU
count. `thread_cpu()` falls back to CPU 0 if the assigned CPU is offline.
A Parallel Flow can place several Threads on different CPUs; a Serial Flow
keeps all but one ready Thread in its per-Flow FIFO serial queue.

## 3. Enqueue and dispatch

`finte_sched_enqueue_thread()`:

1. rejects dead/free/created Threads;
2. takes the state lock;
3. if the Flow is suspended, marks the Thread `SUSPENDED`/`suspended_ready`
   without queueing it;
4. in Serial mode appends the Thread to the Flow FIFO serial queue and
   schedules at most one `serial_scheduled` Thread into a CPU run queue;
5. in Parallel mode calls `enqueue_raw_locked()`: sets the Thread `READY`,
   `queued = 1`, appends to the target CPU band tail, refreshes the derived
   Flow state, and wakes the target CPU when a scheduler batch is active.

`run_thread()`:

1. under the state lock rejects/culls a `TERMINATING` Flow's Thread directly
   into `DEAD` (no user-context switch), or parks a `SUSPENDED` Flow's Thread
   `SUSPENDED`/`suspended_ready` with cleanup of serial scheduling state;
2. checks remaining shared Flow Fuel under the state lock (throttling if
   zero); clamps the Thread quantum to remaining Fuel and atomically charges
   the Flow, increments `running_threads`, and marks Thread/Flow `RUNNING`;
3. starts the CPU timer and switches from scheduler context to Thread context;
4. stops the timer and records Thread cycles;
5. resolves termination/suspend/blocking handshakes and decrements
   `running_threads`;
6. runs the Thread-state finish operation (`READY` -> throttle/re-enqueue;
   `DEAD` -> destroy context and drop the scheduler's Flow-node reference) and
   schedules the next Serial Thread when appropriate.

`finish_ready()` throttles a Thread at zero shared Flow Fuel, otherwise
re-enqueues it through the Serial/Parallel path. `finish_dead()` destroys the
Thread context, releases any deferred address-space reference and drops the
scheduler's Flow node reference; the last Thread triggers Flow finalization
under the core lock (address space/user cleanup, waiter wake, capability drop,
`flows_finished`).

## 4. Preemption

The timer gate calls `finte_sched_preempt(f)` while its Thread is running:

- if the Thread is still `RUNNING`, mark Thread and Flow `READY`;
- switch to the CPU scheduler context.

After the switch returns, the scheduler sees `READY` and re-enqueues the Thread.
The timer tick also services sleepers when a scheduler batch is active.

Threads run with interrupts enabled; scheduler contexts run with interrupts
disabled.

## 5. Sleep, throttle and deadlock detection

- `finte_sched_sleep_thread()` puts a Thread on the sleep list with `wake_ns`.
- `wake_sleepers()` moves expired sleepers to the ready queues, or sets
  `wake_pending` if the Thread is still switching out.
- `finte_sched_throttle_thread()` puts a Thread with zero shared Flow Fuel on
  the throttle list.
- `throttle_refill()` restores `fuel_max` for throttled Flows and re-enqueues
  the whole throttle list when the scheduler has no runnable work; Parallel
  Threads of one Flow compete for the single shared budget.
- Sleep/suspend/terminate transition helpers remove Threads from wait, sleep,
  throttle, run and serial queues as required. `finte_sched_flow_busy()`
  reports running/queued/ready Threads for suspend quiescence waits.
- If the owner CPU has no runnable work, no sleepers, and blocked Flows exist,
  it increments `stats.deadlocks`, sets `FINTE_ERR_DEADLOCK`, and records a
  watchdog strike. Running, ready, terminating and `running_threads != 0`
  Flows/Threads keep the batch alive until their work drains.
- The owner CPU exits the batch loop; APs park until the next batch.

## 6. Affinity and migration

`finte_sched_migrate(f, target)`:

- validates the target CPU;
- takes the state lock;
- resolves the Flow's primary Thread;
- removes a queued Thread from the old run queue;
- sets `t->cpu = target` and increments the target's migration counter;
- re-enqueues the Thread if it is `READY`;
- for running, blocked or sleeping Threads, changes affinity for the next
  enqueue;
- for a Parallel Flow, updates Thread affinity across the Flow's Thread set
  before the primary Thread migration check.

Migration does not move memory, capabilities, Channels or Arenas. It only
changes where the Flow's Threads will run.

## 7. Work stealing — currently disabled

`steal_one()` exists and can take one ready Thread from another CPU's queue
without taking the global state lock. It:

- scans other online CPUs;
- takes the victim's run-queue lock;
- removes one Thread;
- skips Threads whose Flow has never run (`flow->stats.slices == 0`);
- updates `queued`, `cpu` and the thief's `steals` counter.

However, `sched_loop()` currently contains:

```c
if (!t && 0) {
    t = steal_one(cpu);
}
```

The `&& 0` disables stealing. Current `smp` output reports `steals=0`. The
deterministic 4-CPU SMP stress/lockdep stage covers blocking channel
wake/switch paths, but re-enable stealing only after sustained stress coverage
of migration and wake/switch races, and update the docs with the result.

## 8. Idle and IPI behavior

- `wake_queued()` scans CPUs with queued work and sends a wake IPI when a
  scheduler batch is active.
- A CPU with no work and no active batch parks in `hal_cpu_idle()`.
- With sleepers, the owner waits for the next sleep deadline (capped at 1 ms).
- With runnable or queued Threads, it waits briefly and retries.
- IPIs target CPUs parked with queued work. A wake targeting a running CPU
  waits for its next yield or timer tick.

## 9. Implemented model and remaining target

Implemented:

- Thread dispatch with multiple Threads per Flow, Serial and Parallel modes.
- Shared Flow Fuel charged when any Thread is dispatched, with epoch refill.
- Serial Flow FIFO scheduling ensuring at most one executing Thread.
- Parallel Flow dispatch across different CPUs with per-Thread affinity/join.
- Explicit suspend parking, termination reaping and external quiescence waits.
- Migration of a Flow's primary Thread (and Parallel affinity updates);
  migration does not move authority or memory.

Remaining target work:

- Work stealing moving Threads under stress coverage.
- Scheduling policy separated from dispatch mechanism.
- Fair, priority, fuel-aware and deadline classes sharing the same run-queue
  and accounting foundations.

## 10. Invariants

1. One CPU runs at most one Thread context at a time.
2. A queued Thread is on exactly one run queue.
3. `queued == 1` means the Thread is in a run queue.
4. A Thread is not enqueued while it is switching out without the
   `wake_pending` handshake.
5. A dead Thread is never dispatched.
6. Migration does not change authority or memory ownership.
7. Fuel is charged to the Flow before its Thread runs, not after it exits.
8. A CPU does not steal from an offline CPU.
9. The owner CPU is the only one that declares a scheduler deadlock.
10. APs do not dispatch work until `g_batch` is active.

## 11. Current limitations

- Work stealing is disabled.
- Static affinity; no load balancing across CPUs for Parallel Flow Threads.
- Two strict bands; no aging or fair share.
- Serial/Parallel modes work in core; native user Thread-control verbs are not
  exposed yet.
- No deadline or priority-inheritance policy.
- Global state lock for sleep/throttle/blocked/serial transitions.
- Global core lock serializes verbs across CPUs.
- A busy system can delay throttle refill.
- No CPU hotplug or offline path beyond boot.

## 12. Open questions

- When to re-enable work stealing and with what stress coverage.
- How multiple Threads of one Flow should be placed across run queues for
  load balancing (current assignment is round-robin/pinned at creation).
- Whether priority is per-Flow, per-Thread or both.
- How to prevent band starvation without adding unbounded complexity.
- What load-balancing policy is appropriate for the first release.
- How scheduler policy is configured by userland, if at all.

## 13. Test evidence

- `src/tests/test_main.c`: 32 host tests including Flow/Thread split,
  lifecycle, Serial/Parallel Threads, shared Fuel/throttle, suspend/cancel and
  Flow Groups.
- `src/core/selftest.c`: 9 sections, 435 core checks (shared x86_64/arm64).
- `preempt`: timer preemption against a spinning Flow.
- `smp`: per-CPU ticks, IPIs, switches, steals and migrations.
- `arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK max=4 cpus=f`:
  4-CPU arm64 simultaneous Parallel Flow execution, Serial non-overlap and
  shared Fuel accounting.
- `arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=4 lockdep=OK status=OK`
  and x86 4-CPU `[hw] smp stress=OK ... lockdep=OK`: four Parallel Flows with
  two Threads each run blocking channel round-trips, arena/cap churn and page
  allocation/free while the spinlock lock-order checker (`src/core/lockdep.c`)
  verifies zero recursive/unbalanced/cyclic acquisitions. A sustained
  64-round stage repeats the same 4-Flow/8-Thread workload across fresh core
  resets (`arm64 smp stress sustained: rounds=64 flows=256 workers=512
  roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=4
  lockdep=OK status=OK`, x86 `[hw] smp sustained=OK rounds=64 ...`).
  `finte_run()` keeps APs marked current through scheduler teardown, parks
  non-owner CPUs before any run-queue/core access once a batch ends and waits
  for every online AP to park before returning. Timer preemption now targets
  `cpu->current_thread` (not the Flow's primary Thread) and skips a Thread that
  already set `blocking` for a cooperative block/sleep transition. The
  self-check reports
  `[post] lockdep: locks=... acquired=... violations=0 self-test=OK`.
- `services`: multi-CPU service run and migration exercise.
- `make qemu-test` / `make qemu-uefi-test`: shell, `hwtest` SMP selfcheck and
  demo under SMP.
- No stress test yet for re-enabled work stealing.
