# ADR-001: Flow and Thread abstraction

- **Status:** Accepted architecture direction; core model implemented (v0.0.2), native user ABI partial
- **Date:** 2026-12-15
- **Related:** [Flow contract](../fnka/concepts/flow.md), [Thread contract](../fnka/concepts/thread.md), [Architecture assessment](../architecture/assessment-and-plan.md)

## Context

Finte needs a first-class task abstraction that survives without a CPU
context, can own capabilities and budgets, and can later coordinate multiple
executing contexts. Conventional thread-only kernels conflate task identity
with register state, making suspension, cancellation, resource ownership, and
future parallel execution difficult to define consistently.

## Decision

1. **Flow owns task identity and task-level state:** lifecycle, Fuel budget,
   persona, resource references, program binding, and a bounded Thread set.
   Each Thread owns a private capability table copied from its creator and a
   Thread-local FS-service binding; Thread-local grants and drops cannot alter
   sibling Threads.
2. **Thread owns CPU execution state and private authority context:** saved
   register context, kernel stack, CPU affinity, scheduler links,
   blocking/wake handshake, runtime accounting, and a private 32-slot
   capability table with immutable slot/rights restrictions. Threads execute
   within the Fuel accounting of their owning Flow; creating a Thread copies
   the creator's table with intersected restrictions and never widens
   authority.
3. **Configurable Flow concurrency:** a Flow selects Serial or Parallel mode
   at creation. Serial Flow executes at most one Thread at a time; Parallel
   Flow may run multiple Threads concurrently on different CPUs, sharing a
   Flow-level Fuel budget or explicitly accounted sub-budgets.
4. **Explicit lifecycle:** Flow and Thread state machines define legal
   transitions, ownership, cancellation/quiescence, fault handling, and
   deferred destruction. Cancellation must not free Flow resources while a
   Thread may still use them.
5. **Incremental implementation:** the core now implements bounded Flow-owned
   Thread sets, immutable Serial/Parallel modes, explicit `CREATED`/
   `SUSPENDED`/`TERMINATING`/`DEAD` lifecycle, shared Fuel, joinable Threads,
   suspend/resume and termination quiescence, fault escalation, and Flow
   Groups. Native Thread/Flow/Flow-group ring-3 verbs and `<thread.h>` wrappers
   are exposed behind capability checks and documented contracts; per-Thread
   TLS bases (`THREAD_SET_TLS`/`GET_TLS`), signal masks (`SIGPROCMASK`,
   inherited by `THREAD_CREATE`), private per-Thread capability tables copied
   from the creator and per-Thread capability restriction masks
   (`FINTE_THREAD_CREATE_RESTRICT`, intersected with creator restrictions) are
   implemented; dedicated Thread objects remain future work.

## Consequences

- The scheduler dispatches Threads, not Flows; Flow policies sit above the
  dispatch primitive.
- Fuel is charged to the owning Flow, never duplicated per Thread.
- Capability tables are private per Thread and copied at Thread creation or
  fork/clone; hidden entries persist but remain inaccessible, and restriction
  masks can only narrow the creator's authority. Capability indices are
  Thread-local.
- Linux `clone(CLONE_VM)` threads run as native sibling Threads in one
  Parallel Flow sharing the process record/address space/descriptor table,
  with per-Thread register/TLS/signal state and private copied capability
  tables/FS bindings. The x86_64-only Linux compatibility scope and bounded
  8-Thread Flow limit remain documented limits.
- Core Flow lifecycle, multi-Thread Serial/Parallel scheduling, shared Fuel,
  suspend/resume/terminate quiescence, Flow Groups and extended `FLOW_INFO`
  fields are implemented and tested on x86_64 and arm64; native user-visible
  Thread/group control verbs, per-Thread TLS/signal state, private per-Thread
  capability tables and restriction masks, and Linux `clone(CLONE_VM)` on
  native sibling Threads are implemented; dedicated Thread objects remain
  deferred.

## Alternatives considered

- **One Flow == one Thread permanently:** simpler, but prevents Flow-level
  identity, shared Fuel, and future parallel execution; rejected by the
  architecture direction.
- **Thread-only abstraction with capabilities attached to threads:** would
  make task ownership and cancellation ambiguous; rejected.
- **Dynamic conversion between Serial and Parallel modes:** deferred until
  quiescence, synchronization, and state transitions are well-defined.
