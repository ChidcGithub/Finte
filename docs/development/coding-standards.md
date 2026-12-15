# Finte kernel coding standards

- **Status:** Baseline engineering standard
- **Date:** 2026-12-15
- **Related:** [Architecture assessment](../architecture/assessment-and-plan.md), [FNKA contracts](../fnka/README.md)

These rules apply to new kernel code and to code touched while implementing the
architecture plan. They do not authorize a broad rewrite of working code.

## 1. Authority and security

1. Every resource operation must obtain authority through a capability in the
   calling Thread's private table (or the target Flow's primary Thread table)
   with explicit rights, or through an explicitly documented kernel-internal
   privilege with a narrow trusted caller. Do not add ambient paths, UID/GID
   shortcuts, global name lookups, or implicit console/signal/device authority.
2. Validate capability index, node type, generation, required rights, and
   object state before use. Check object-type-specific rights masks centrally;
   do not assume one bit is universal across node types.
3. Do not add a path-based kernel operation when a capability-valued operation
   is possible. Path helpers belong in the namespace/filesystem policy layer
   and must resolve through a resource-bound namespace view.
4. Validate all user pointers through the copy-in/copy-out helpers or an
   equivalent checked path; never dereference a user address directly.
   Validate lengths, overflow, alignment, and range before allocation or copy.
5. User-visible handles are identifiers, not authority. Verbs/syscalls take
   capability-table indices; never accept a raw handle as authorization.

## 2. Ownership and lifecycle

1. Every object has an explicit owner and a documented create/acquire/reference/
   release/revoke/destroy transition. Constructors return a live object with a
   defined initial reference; do not leave ambiguous refs=0 nodes unless the
   contract is documented and covered by tests.
2. Every allocation path must have a single error-cleanup path. On partial
   failure, release all acquired resources exactly once and leave no stale
   table entry, reserved page, waiter, or registry reference.
3. Destruction is deferred until the last reference is released. Release
   callbacks must detach from global lists/registries, wake/remove all waiters,
   close/release queued capability references, and free backing memory exactly
   once. No code may touch an object after its release callback.
4. Waiters are owned by their wait operation/queue. Any wake, timeout, abort,
   kill, or object destruction must remove the waiter from every list it is on
   before the stack frame/Thread can be reused. Never leave a wait-list link
   valid after the waiting operation returns.
5. Split object destruction from logical exit when peers need prompt release:
   process exit should release descriptors/maps/services and notify peers;
   reaping should free the residual status record.

## 3. Synchronization and interrupts

1. Follow the documented lock hierarchy. If you must acquire multiple locks,
   use a fixed global ordering and record it in the relevant contract/header;
   avoid calling complex callbacks while holding a non-leaf lock (for example
   network/disk close under a process lock).
2. State the rule for each shared field (which lock protects it, whether IRQs
   are disabled, whether the global core lock is held). Do not rely on the
   global core lock as an undocumented substitute for subsystem locking.
3. Blocking paths must publish wait state and release locks atomically with
   respect to wakeup paths. Verify wake-before-switch races (`wake_pending`,
   blocking state) and revalidate conditions after resume.
4. Use IRQ-safe acquisition if a lock can be taken from an interrupt/timer
   context. Do not sleep/block while holding a spinlock or with IRQs disabled.
5. Prefer per-object locks or clear ownership boundaries before adding new
   global locks. Measure contention before changing scheduling/lock policy.

## 4. Architecture and platform boundaries

1. Shared core code (`src/core/`) must not depend on architecture-specific
   constants, syscall layouts, register frames, or hardcoded platform addresses.
   Expose those through `fproc_arch_ops_t`, HAL, or platform interfaces.
2. Keep CPU-specific code in `src/arch/<isa>/` (context, MMU/page tables,
   interrupt/trap entry, timers, SMP bring-up) separate from platform discovery
   and drivers. Do not add board-specific assumptions to architecture code.
3. Feature support is architecture/platform specific. Gate unsupported code at
   compile time or through explicit capability/ops, document the limitation,
   and add a test or clear unsupported-path test for each architecture.
4. Preserve W^X and user/kernel memory isolation; RWX exceptions require a
   documented compatibility address space and an explicit opt-in path.

## 5. Errors, ABI and compatibility

1. Return explicit `fret_t` status/value from core verbs and negative Finte
   error codes from `int` helpers; never silently widen authority or downgrade
   errors. Fail closed on stale/invalid objects.
2. Native ABI changes require a contract/version note and tests. Linux
   compatibility changes stay in the compatibility boundary; do not add
   Linux-shaped policy to the core or weaken native invariants for compatibility.
3. Every syscall/verb case must state its authority check and input validation.
   Do not leave privileged-looking operations available solely because no test
   exercised them.

## 6. Tests and documentation

1. Every bug fix gets a regression test that fails before the fix and passes
   after it, including negative and cleanup paths where applicable.
2. Add tests at the appropriate layer: unit (host), kernel self-check, QEMU
   integration, compatibility, and stress. State the exact architecture/CPU
   configuration and do not generalize results across architectures without a
   test.
3. Update the relevant `docs/fnka` contract/status matrix and ABI/user
   documentation when behavior, ownership, or limits change. Never label a
   feature Implemented without a repeatable test reference.
4. Keep comments focused on invariants, ownership, and failure semantics; do
   not leave undocumented hidden coupling between locks, wait queues, or
   object lifetimes.
5. Run `make docs-check` for documentation/status consistency and update
   ADRs/contracts when decisions or limits change. Keep platform/board
   addresses in `src/platform/` discovery/defaults, not in arch HAL/driver
   code (`tools/check_docs.py` enforces the arm64 QEMU-address rule).
