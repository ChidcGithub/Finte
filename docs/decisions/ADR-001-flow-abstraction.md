# ADR-001: Flow and Thread abstraction

- **Status:** Accepted architecture direction; implementation partial (v0.0.2)
- **Date:** 2026-12-15
- **Related:** [Flow contract](../fnka/concepts/flow.md), [Thread contract](../fnka/concepts/thread.md), [Architecture assessment](../architecture/assessment-and-plan.md)

## Context

Finte needs a first-class task abstraction that survives without a CPU
context, can own capabilities and budgets, and can later coordinate multiple
executing contexts. Conventional thread-only kernels conflate task identity
with register state, making suspension, cancellation, resource ownership, and
future parallel execution difficult to define consistently.

## Decision

1. **Flow owns task identity and task-level state:** lifecycle, capability
   table, Fuel budget, persona, resource references, and program binding.
2. **Thread owns CPU execution state:** saved register context, kernel stack,
   CPU affinity, scheduler links, blocking/wake handshake, and runtime
   accounting. Threads execute within the authority and Fuel accounting of
   their owning Flow. Creating a Thread never creates authority.
3. **Configurable Flow concurrency:** a Flow selects Serial or Parallel mode
   at creation. Serial Flow executes at most one Thread at a time; Parallel
   Flow may run multiple Threads concurrently on different CPUs, sharing a
   Flow-level Fuel budget or explicitly accounted sub-budgets.
4. **Explicit lifecycle:** Flow and Thread state machines define legal
   transitions, ownership, cancellation/quiescence, fault handling, and
   deferred destruction. Cancellation must not free Flow resources while a
   Thread may still use them.
5. **Incremental implementation:** v0.1/v0.0.2 starts with one internal
   primary Thread per Flow and mirrors Flow state for compatibility. Multi-
   Thread Flow, suspend/resume, Parallel Flow, and Flow Groups are target
   features and must be implemented behind documented contracts and tests.

## Consequences

- The scheduler dispatches Threads, not Flows; Flow policies sit above the
  dispatch primitive.
- Fuel is charged to the owning Flow, never duplicated per Thread.
- Capability ownership and inheritance are defined at Flow granularity;
  per-Thread restrictions, if added, must be explicit and narrower.
- Current Linux `clone(CLONE_VM)` creates a separate Flow per thread while
  sharing `fproc`; this is a compatibility adaptation and does not replace the
  target multi-Thread Flow model. Reconciling it is tracked in the assessment
  plan (T3.2).
- The current Flow state still mirrors its single primary Thread, and
  `CREATED`/`SUSPENDED`/`TERMINATING` semantics are incomplete; see
  `docs/architecture/assessment-and-plan.md` §4 and §12.

## Alternatives considered

- **One Flow == one Thread permanently:** simpler, but prevents Flow-level
  identity, shared Fuel, and future parallel execution; rejected by the
  architecture direction.
- **Thread-only abstraction with capabilities attached to threads:** would
  make task ownership and cancellation ambiguous; rejected.
- **Dynamic conversion between Serial and Parallel modes:** deferred until
  quiescence, synchronization, and state transitions are well-defined.
