# ADR-004: Namespace-bound filesystem authority and user-space filesystem service

- **Status:** Accepted architecture direction; implementation partial (v0.0.2, T4.1/T4.2)
- **Date:** 2026-12-16
- **Related:** [Capability contract](../fnka/concepts/capability.md), [Kernel boundary](../fnka/kernel/kernel-boundary.md), [Services](../services.md), [Architecture assessment](../architecture/assessment-and-plan.md)

## Context

The original finte filesystem path resolved every open/stat/exec against a
global initrd/disk namespace. A namespace capability was a type/marker rather
than a view, file capabilities stored mutable path strings, open/stat paths
were resolved repeatedly in the core, and kernel-created processes could rely
on ambient console/namespace startup state. That made least authority hard to
enforce and let path mutations (rename/replace/unlink) retarget open handles.

## Decision

1. **Namespaces are resource-bound views, not names.** A namespace object owns
   a root/mount view with explicit `READ`/`WRITE`/`CONTROL`/`GRANT` rights.
   Path normalization and `..` escape rejection happen relative to that view;
   child namespaces derive narrower views without gaining rights.
2. **Path resolution is a policy adapter, not core authority.** The kernel
   compatibility path adapter lives in `src/core/pathsvc.c` and resolves paths
   only through a supplied namespace capability. Core object/process code does
   not perform global name lookups. This adapter is an explicit transitional
   trust boundary until ordinary callers move fully onto the filesystem service.
3. **File capabilities bind to file objects, not path strings.** A file
   capability references the underlying file object identity captured at open;
   rename follows the object, unlink invalidates it, and replacement at the old
   path does not retarget an existing capability. Reads/writes/stats go through
   the bound object.
4. **The filesystem service is an ordinary user-space service.** `fs_svc.elf`
   receives a narrowed namespace capability plus paired endpoint channel
   capabilities (no console, namespace `GRANT`/`CONTROL`, or ambient rights).
   It normalizes/validates paths in ring 3 and serves capability/stat/read RPCs
   (`FS_NS_ROOT`, `FS_OPEN`, `FS_STAT`, `FD_FROM_CAP` supporting syscalls).
   Init's supervisor launches it from policy with a narrowed bundle and
   supervises kill/reap/restart; a stale service name fails closed while
   already-open file capabilities remain usable.
5. **Testable failure and recovery semantics.** Namespace alias isolation,
   escape/write denial, capability rename/replace/unlink identity, service
   restart and old-fd survival are part of the contract tests
   (`make test`, `make init-test`, kernel self-check, arm64 boot).

## Consequences

- Namespace and file authority can be delegated as explicit capabilities and
  clients cannot escape their view through paths.
- The kernel-resident `pathsvc.c` adapter remains a documented compatibility
  boundary; writable filesystem service RPCs (write/rename/unlink) and moving
  legacy native/Linux callers fully onto the service are follow-up work.
- Directory/path operations still have limits (no general mount namespace
  composition, deleted-file data retention differs from a full inode model).
- Ambient console/namespace defaults for kernel-created demo processes remain a
  bootstrap exception; normal launch roles install explicit bundles.

## Alternatives considered

- **Keep global paths with capability checks:** simpler, but preserves
  TOCTOU/path retargeting and ambient authority; rejected.
- **Move all filesystem operations to user space immediately:** would make
  boot and kernel self-tests depend on service availability before recovery
  exists; rejected in favor of the isolated adapter plus service-first new
  operations.
- **Make namespace capabilities type-only markers:** cannot isolate clients or
  derive narrower views; rejected.
