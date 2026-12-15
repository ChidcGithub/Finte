# ADR-002: Capability-first security model

- **Status:** Accepted architecture direction; implementation partial (v0.0.2)
- **Date:** 2026-12-15
- **Related:** [Capability contract](../fnka/concepts/capability.md), [Security model](../fnka/security/security-model.md), [Assessment](../architecture/assessment-and-plan.md)

## Context

Finte is an independent capability-first OS. Authority must be explicit,
resource-bound, transferable only under defined rules, and revocable so that
faulty or compromised components cannot retain authority invisibly. The core
currently has a solid foundation: private per-Thread capability tables copied
from their creators with inherited restriction masks within Flows,
generation-checked node handles, explicit rights checks, bounded channels and
arenas, and reference-counted objects. Several paths still use ambient
authorization or authorization markers instead of real capabilities.

## Decision

1. **Default deny:** a newly created Flow's primary Thread has an empty
   capability table; each Thread owns a private 32-slot table copied from its
   creator at creation/fork and narrowed by immutable restriction masks. Every
   resource operation requires a valid capability with the required rights in
   the calling Thread's table. Names, addresses, numeric IDs, or process
   identity do not by themselves grant authority.
2. **Capabilities bind to resources:** a capability references a kernel object
   or resource view, not merely a permission flag or a mutable path string.
   File capabilities must target a specific file object; namespace capabilities
   must reference an isolated resource view.
3. **Rights and object types are explicit:** each object type has a defined
   valid-rights mask. Capability installation, duplication, grant, and transfer
   validate type/mask/source-rights constraints. Derivation is rights-reducing;
   transfer rules and move/copy/share semantics are specified before the ABI is
   frozen.
4. **Namespaces are resource-bound views:** a Namespace owns its root/mount/
   cwd view and lifecycle. Path resolution is a convenience operation through
   the process's Namespace view and returns capability-backed file objects.
   Paths are not authority and do not imply global root access.
5. **Least-privilege startup:** system services, shell, ordinary applications,
   administrative processes, and user-space drivers receive explicit startup
   capability bundles. There is no implicit root namespace, console, signal,
   swap, or dynamic-loading authority.
6. **Controlled transfer and revocation:** capability transfer over IPC and
   `CAP_GRANT`/`CAP_DUP` require explicit authority; revocation semantics,
   revocation domains/transitive effects, in-flight operation behavior, and
   stale-handle behavior are specified and tested. Dropping one local
   capability does not silently destroy unrelated copies unless a defined
   revocation rule applies.
7. **Consistent application:** process, file, IPC/channel, device, namespace,
   service, console, and interoperability operations use the same capability
   model. Compatibility runtimes translate Linux semantics into Finte
   capabilities/policy at a defined boundary rather than creating an
   unconfined parallel security model.

## Consequences

- Handles are identifiers, not authority; verbs accept capability-table
  indices, and generation checks prevent stale-handle aliasing.
- Reference counting and deferred destruction must protect objects and
  in-flight operations; wait queues and registries must be detached on
  destruction.
- The current code has confirmed gaps tracked in the assessment: namespace
  markers, unconditional root namespace grants, path-bound file handles,
  ambient console/signal/swap/dynsvc paths, incomplete transfer/revocation
  semantics, and global service registry lifecycle. These are P0 implementation
  tasks, not exceptions to the model.
- Linux compatibility requires an explicit isolation/authority boundary; both
  the older capability persona and the ring-3 Linux file/UID path must be
  reconciled with this decision.

## Alternatives considered

- **UID/GID + mode/ACL as primary kernel authority:** familiar, but gives
  ambient identity-based authority and conflicts with Thread capability-table
  ownership.
  UID/GID and mode checks may remain compatibility policy inside a service,
  not the native core authority model.
- **Simple permission-bit capability tables without object binding:** cheap,
  but permits path/identity retargeting and cannot revoke resource-bound
  authority safely; rejected.
- **Trusted ambient system services:** convenient early, but enlarges the TCB
  and prevents fault containment; rejected for ordinary services/drivers.
