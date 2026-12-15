# Flow Group contract

> **Status:** Implemented in the core and native ring-3 ABI —
> `FINTE_NODE_FLOW_GROUP` objects, membership references, suspend/resume and
> two-phase terminate exist and are tested on x86_64 and arm64. Native
> `FLOW_GROUP_*` syscalls `223-229` and `<thread.h>` wrappers operate on
> capability-protected group handles; group Fuel accounting/limits and nested
> groups remain future work.
>
> **Normative for:** the optional organization layer for related Flows. It is
> not an authority mechanism.

## 1. Definition

A **Flow Group** is an optional management abstraction for related Flows. It
groups Flows for:

- group-level lifecycle management;
- aggregate resource accounting;
- budget distribution or limits;
- coordinated shutdown;
- service-level observability and statistics.

A Flow Group must not implicitly grant its members access to one another's
capabilities, Channels, Arenas or memory. Membership is an organizational
relationship, not an authority grant.

## 2. Why it is optional

Flow Groups are not needed for:

- one Flow per service;
- a single init/supervisor;
- basic Channel and Arena operation;
- the first native ABI.

They become useful when a service has several Flows that should start, stop,
account or fail together.

## 3. Implemented core model

`fflow_group_t` in `src/include/finte/object.h` contains:

| Field | Meaning |
| --- | --- |
| `self` | Generation-checked Flow Group node handle |
| `name` | Diagnostic name |
| `in_use` | Pool slot state (`FINTE_MAX_FLOW_GROUPS = 16`) |
| `members[16]` | Member Flow handles (hold node references) |
| `member_count` | Current membership count |

Implemented core operations (`src/core/flow.c`):

- `finte_flow_group_create(name)`;
- `finte_flow_group_add/remove(group, flow)` and `finte_flow_group_count`;
- `finte_flow_group_suspend/resume(group)`;
- `finte_flow_group_terminate(group, code)`.

`add` is idempotent and rejects dead/free Flows; `remove` drops the membership
node reference. `suspend`/`resume` skip dead members and members already in the
target state (idempotent group operations), defer a calling-Flow member until
last, and use each member's normal Flow control path. `terminate` is two-phase:
it first marks every live member `TERMINATING` (non-blocking), then waits for
each started member to become `DEAD`, and terminates a calling-Flow member last
so the caller cannot block on itself. Repeated group termination skips already
dead members and returns OK.

Native ABI (`223-229`): `FLOW_GROUP_CREATE` installs the group node as a
capability with `READ|CONTROL|GRANT` rights; `FLOW_GROUP_ADD` requires
`CONTROL` on both the group cap and a target Flow cap; `FLOW_GROUP_REMOVE`
requires group `CONTROL` and a matching Flow cap; `FLOW_GROUP_COUNT` requires
`READ`; `FLOW_GROUP_SUSPEND`/`RESUME`/`TERMINATE` require group `CONTROL`.
Groups grant no authority; membership holds a node reference and a Flow
capability remains the explicit handle. The `<thread.h>` userlib wrappers are
tested by `thread.elf` in the x86/arm64 process ABI suites (group suspend,
resume, terminate exit code, idempotent add, removal and capability denials).

Not yet implemented: direct group `start`/`wait` helpers, aggregate group Fuel
accounting/limits/division, parent/nested groups, explicit failure/exit policy
configuration, and group-level statistics.

## 4. Invariants

1. Group membership does not create capabilities.
2. Removing a Flow from a group does not revoke its capabilities.
3. A group cannot outlive a member that still holds group-owned resources
   without an explicit transfer or teardown rule.
4. Group-level Fuel limits never create additional Fuel.
5. A member's failure policy is explicit; it is not inferred from group
   membership alone.
6. Destroying a group does not silently destroy unrelated Flows.

## 5. Open questions

- Whether Flow Groups are kernel objects or a userland service convention.
- How group-level Fuel is divided among members.
- Whether groups can nest.
- How coordinated shutdown waits for active Threads.
- Whether a group can own Channels or Arenas, or only reference them.
- How group failure policy interacts with Flow fault policy.
- What aggregate Fuel accounting, exit-policy configuration and nesting
  semantics Flow Groups should expose beyond the current capability-protected
  organization/lifecycle verbs.

## 6. Current status and evidence

The core Flow Group object and lifecycle operations are implemented. Tests in
`src/tests/test_main.c` (`flow groups`) and `src/core/selftest.c` cover
membership refs/count/idempotent add, no authority grant, group suspend/resume
with frozen counters, calling-state restore, deterministic two-phase group
terminate/freeze/idempotence, member join codes, removal and group destruction.
The native ring-3 verbs and `thread.elf` test additionally cover group
capability creation, Flow-capability transfer over a channel, group membership
control gates, suspend/resume state observation and terminate exit codes on
x86_64 and arm64. Aggregate accounting/exit policy and nesting remain open.
