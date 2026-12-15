# ADR-004: Namespace-bound filesystem authority and user-space filesystem service

- **Status:** Accepted architecture direction; implementation in progress (v0.0.2, T4.1/T4.2)
- **Date:** 2026-12-16
- **Implementation note:** composite mount namespace views (`NS_COMPOSE`,
  `FS_RESOLVE`, per-mount rights), policy `view`/`mount` syntax in
  `/init.policy`, and the `FS_BIND` kernel bridge are implemented. Bound
  native/Linux legacy path callers route open/stat/exec through the ring-3
  filesystem service over chunked channel packets and object-bound file
  capabilities; unbound bootstrap/recovery/kernel-created flows retain the
  explicit `pathsvc.c` compatibility adapter. Host, kernel self-check and init
  QEMU tests cover composition, mount-root/escape/write denial, legacy
  open/exec through the service, and restart re-delegation.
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
2. **Path resolution is namespace-view policy, not core authority.** Composite
   namespace objects hold explicit mount tables mapping virtual mount points to
   real backend roots with per-mount rights ceilings; kernel path operations
   resolve only through a supplied namespace capability. `FS_BIND` routes
   legacy native/Linux path callers through the ring-3 FS service; the
   `src/core/pathsvc.c` adapter remains the explicit bootstrap/recovery path
   for unbound flows and holds no global name lookup.
3. **File capabilities bind to file objects, not path strings.** A file
   capability references the underlying file object identity captured at open;
   rename follows the object, unlink invalidates it, and replacement at the old
   path does not retarget an existing capability. Reads/writes/stats go through
   the bound object.
4. **The filesystem service is an ordinary user-space service.** `fs_svc.elf`
   receives a policy-composed namespace view capability (or legacy read-only
   root + scoped writable caps), plus paired endpoint channel capabilities (no
   console, namespace `GRANT`/`CONTROL`, or ambient rights). It normalizes
   virtual paths in ring 3, resolves them through `FS_RESOLVE` with per-mount
   rights, and serves capability/stat/read RPCs plus write/rename/unlink
   mutations (`FS_NS_ROOT`, `FS_OPEN`, `FS_STAT`, `FD_FROM_CAP`, `FS_RENAME`,
   `FS_UNLINK`, credential-aware `FS_OPEN_CRED`). Init's supervisor composes
   views from policy (`view`/`mount`/`view=`), launches services with narrowed
   bundles and supervises kill/reap/restart; a stale service name fails closed
   while already-open file capabilities remain usable.
5. **Testable failure and recovery semantics.** Namespace alias isolation,
   escape/write denial, capability rename/replace/unlink identity, service
   restart and old-fd survival are part of the contract tests
   (`make test`, `make init-test`, kernel self-check, arm64 boot).

## Consequences

- Namespace and file authority can be delegated as explicit capabilities and
  clients cannot escape their view through paths.
- The kernel-resident `pathsvc.c` adapter remains the documented
  bootstrap/recovery compatibility boundary for unbound flows (kernel-created
  processes and kernel shell/Linux fixture launches without an FS binding).
  Bound native/Linux legacy callers route through the user-space service via
  `FS_BIND` and chunked channel RPCs.
- Composite mount tables are bounded (12 entries/page-backed); directory/path
  operations still have limits (deleted-file data retention differs from a full
  inode model, no general directory enumeration RPC yet).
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
