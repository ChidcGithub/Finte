# FNKA concepts overview

> **Status:** Partial — the five mechanisms exist; the multi-Thread Flow model
> (Serial/Parallel, shared Fuel, lifecycle, Flow Groups) and private per-Thread
> 32-slot capability tables copied from creators with restriction masks are
> implemented in the core and exposed through capability-checked native ring-3
> verbs. Several ownership/policy refinements (transitive revocation, dedicated
> Thread objects, broader hardware validation) remain targets; runtime path
> callers use explicit FS-service endpoints and unbound calls fail closed.
>
> **Scope:** Shared vocabulary and relationships. Individual contracts are in
> the linked documents.

## Definition

**Finte Native Kernel Architecture (FNKA)** is Finte's native kernel
organization and execution model. Its distinguishing traits are:

- Capability-centric authority.
- Flow-based task identity.
- Thread-based CPU execution.
- Explicit resource budgeting through Fuel.
- Message-oriented communication through Channels.
- Explicit memory sharing through Arenas.
- A hybrid kernel/user driver model.
- A shared core across x86_64 and AArch64.

The short form is:

> **Capability-centric · Flow-based · Resource-aware · Hybrid-isolation**

FNKA is not defined by mixing monolithic and microkernel features. It is
defined by contracts: what each abstraction means, who owns each resource, how
authority is granted, and what happens when a component fails.

## The five mechanisms

| Mechanism | Primary responsibility | Key invariant |
| --- | --- | --- |
| Capability | Authority to access an object or operation | No valid authority, no access |
| Flow | Task identity and task-level state | Independent of a particular CPU execution context |
| Fuel | Resource budget | Creating more Threads must not create free budget |
| Channel | Communication between components | Endpoint authority and message ownership are explicit |
| Arena | Memory region and sharing domain | Mapping, ownership and lifetime are explicit |

They are related but must not be collapsed:

- A **Flow** owns shared Fuel, lifecycle state, a bounded Thread set, and
  Channels/Arenas accessed through its Threads' capabilities.
- A **Thread** executes a Flow and owns a private capability table copied
  from its creator; its CPU context is not the Flow identity.
- A **Capability** is authority, not a name or a raw object ID; capability
  indices are local to each Thread.
- A **Channel** carries messages; bulk data belongs in an Arena.
- An **Arena** is memory; mapping it does not grant unrelated authority.

## Relationship model

```text
                 +----------------------+
                 |        Flow          |
                 |  fuel, state         |
                 |  bounded thread set  |
                 +----------+-----------+
                            |
              +-------------+-------------+
              |                           |
        +-----v-----+               +-----v-----+
        |  Thread A |               |  Thread B |
        | CPU ctx   |               | CPU ctx   |
        | caps[]    |               | caps[]    |
        +-----------+               +-----------+
```

A Flow may have zero, one, or many Threads. A Serial Flow permits at most one
Thread to execute at a time. A Parallel Flow permits more than one, with
explicit synchronization and shared-budget rules. Each Thread starts with a
copy of its creator's capability table and FS binding (intersected with its
restriction masks); drops and installs remain local to that Thread.

**Current implementation:** `fflow_t` owns shared Fuel, immutable concurrency
mode, persona, lifecycle state and a bounded Thread set; `fthread_t` owns the
context, stack, CPU affinity, ID, scheduler and blocking state, a private
32-slot capability table copied from its creator (with `cap_slots`/`cap_rights`
restrictions) and Thread-local FS-service bindings. Flows support Serial and
Parallel modes, joinable Threads, explicit suspend/resume/terminate quiescence,
whole-Flow fault escalation and Flow Groups. Native ring-3
`THREAD_*`/`FLOW_*`/`FLOW_GROUP_*` verbs and `<thread.h>` wrappers expose
Thread/Flow/Group control with capability checks.

## Principles

### 1. Mechanisms and policies are separable

The kernel provides mechanisms such as address-space management, scheduling
primitives, capability validation and IPC transport. Policies such as
scheduling classes, service restart behavior and device recovery should live
outside the smallest trusted mechanism where practical.

### 2. Authority is explicit

A component must not gain access because it knows an address, a numeric ID or
another component's name. Access requires a valid capability checked at the
kernel boundary.

### 3. Execution is separate from task identity

A Flow describes a task. A Thread provides an execution context. Task
suspension, migration or temporary absence of an executing Thread should not
change the meaning of the task.

### 4. Ownership and lifetime are explicit

Memory regions, messages, device resources, capabilities and execution objects
need defined owners and destruction rules. Ambiguous ownership causes leaks,
use-after-free and authority leaks.

### 5. Failure boundaries are deliberate

A failure in an ordinary user-space driver or service should not automatically
compromise the kernel or unrelated services. Kernel-resident components must
stay small and reviewable.

## Trust levels

These are authority and isolation levels, not necessarily three process types
in the first implementation.

| Level | Contents | Current status |
| --- | --- | --- |
| 0 — Kernel Core | CPU, scheduler, Flow/Thread primitives, capabilities, memory, Channels, Arenas, interrupts | Implemented in one kernel image |
| 1 — Trusted components | Essential early drivers, selected performance-critical drivers, justified privileged services | Proposed; in-kernel drivers are currently part of the core |
| 2 — Isolated components | Ordinary drivers, filesystem/network/logging/configuration services | Partial; ring-3 init/services, filesystem service and an isolated QEMU edu driver host exist; most drivers remain kernel-resident |

## Shared core, separate HALs

The target structure is:

> **One Kernel Core + Two Architecture HALs + Multiple Platform Backends.**

The core owns shared semantics. The HAL owns CPU mechanisms: context switch,
interrupt masking, address-space activation, atomics, per-CPU state, time and
cache maintenance. The platform layer owns firmware and machine description:
UEFI, ACPI, Device Tree, PCIe, interrupt controllers, timers and CPU startup.

**Current implementation:** `src/include/finte/hal.h` is the common HAL.
`src/arch/x86_64/` and `src/arch/arm64/` provide the two ports. Platform and
architecture code are still mixed, and the arm64 HAL hard-codes QEMU `virt`
devices. The scheduler dispatches `fthread_t` objects; native ring-3
Thread/Flow/Flow-group verbs, per-Thread TLS/signal state and private
per-Thread capability tables are implemented on both architectures.

## Contract vocabulary

- **Decision:** A direction selected for the project.
- **Proposal:** A recommended design that still needs detailed specification
  and implementation review.
- **Open question:** A topic that must be resolved before the related
  subsystem is stable.
- **Implemented / Partial / Proposed / Open:** Support labels defined in the
  [README](../README.md).

## Current reading of the implementation

The current kernel has the core mechanisms in place:

- private per-Thread capability tables copied from creators with restriction
  masks and Thread-local FS bindings;
- multi-Thread Flow execution with immutable Serial/Parallel modes, shared
  Fuel, lifecycle quiescence and Flow Groups;
- per-CPU run queues, affinity and migration (work stealing remains disabled);
- ring-3 user processes on x86_64 and arm64 with a frozen native ABI v1.0 and
  SDK, plus x86_64 Linux `clone(CLONE_VM)` threads mapped onto native sibling
  Threads in one Parallel Flow;
- init/service supervisor, filesystem service, explicit device resource
  capabilities and a ring-3 QEMU edu driver host;
- a common HAL, shared core and two architecture ports with GICv2/GICv3,
  SMMUv3 discovery/probe and bounded QEMU/ACPI/DTB platform discovery.

Remaining work is concentrated in physical arm64 hardware validation, live
concurrent multi-SMMU/>4 GiB/wider-SID/MSI-ITS validation, long-duration
soak/fuzz SMP stress beyond the deterministic 64-round lockdep stage, transitive
revocation/revocation domains, broader Linux compatibility syscall coverage,
and dedicated Thread objects where needed. See
the [Flow](flow.md), [Thread](thread.md) and [Capability](capability.md)
documents for the contracts.
