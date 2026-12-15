# Capability contract

> **Status:** Partial/frozen baseline — install/check/drop/duplicate/grant,
> private per-Thread 32-slot capability tables copied from their creators with
> inherited restriction masks, per-object allowed-rights masks, explicit device
> resource rights and paired endpoint rights exist; the rights vocabulary/object
> masks are frozen for native ABI v1.0 (`finte_abi.h`). Transitive revocation,
> revocation domains and move semantics do not exist yet.
>
> **Normative for:** authority representation, capability-table operations,
> rights derivation, transfer, invalidation and lifetime.
>
> **Related:** [Flow](flow.md), [Channel](channel.md), [Arena](arena.md),
> [Kernel boundary](../kernel/kernel-boundary.md), [Security model](../security/security-model.md).

## Resolved P0 decisions (2026-11-22)

1. **Handles remain generation-checked identifiers; capability-table indices are
   the user-visible authority.** Verbs never accept a raw node handle as
   authority. The handle layout stays `(generation << 32) | (slot + 1)` for
   v0.1.
2. **The current `FINTE_R_*` vocabulary is frozen for the 0.0.x ABI.** The
   target names (`EXECUTE`, `TRANSFER`, `DUPLICATE`, `MAP`, `WAIT`) are reserved
   for the native ABI and will not be introduced by silently renaming bits.
3. **Per-object rights masks are fixed as follows for v0.1:**

   | Object | Valid rights |
   | --- | --- |
   | Console | `READ`, `WRITE`, `CONTROL` |
   | Flow | `READ`, `CONTROL` (wait), `GRANT`, `SIGNAL` |
   | Channel | `SEND`, `RECV`, `CONTROL`, `GRANT`, `WAIT` |
   | Arena | `READ`, `WRITE`, `MAP`, `CONTROL` |
   | File | `READ`, `WRITE`, `CONTROL` |
   | Directory | `READ`, `WRITE`, `CONTROL` |
   | Namespace | `READ`, `WRITE`, `CONTROL`, `GRANT` |
   | Device | `MMIO`, `IRQ`, `DMA`, `QUEUE`, `RESET`, `POWER`, `CONTROL`, `GRANT` |
   | Device manager | `CONTROL`, `GRANT` |
   | Endpoint | `SEND`, `RECV`, `CONTROL`, `GRANT` |

   Device resource rights (`MMIO`, `IRQ`, `DMA`, `QUEUE`, `RESET`, `POWER`)
   are an additive extension of the frozen v0.1 vocabulary for T4.3; existing
   bits are unchanged.

   Current verbs may use `WRITE` for Arena allocation/mapping and `CONTROL` for
   Flow wait until `MAP`/`WAIT` are added in the native ABI. These masks define
   the ABI vocabulary; v0.1 still enforces the specific bits in each verb
   rather than through a central mask validator.
4. **Derivation is rights-reducing copy.** `CAP_DUP` and `CAP_GRANT` may only
   produce a subset of the source rights (further narrowed by the calling
   Thread's rights ceiling). `CAP_GRANT` copies; it does not move. There is no
   move/transfer operation in v0.1.
5. **Revocation is individual in v0.1.** Dropping a capability removes one
   table entry. There are no revocation domains and no transitive revocation of
   derived copies. Node destruction invalidates outstanding capabilities
   lazily through generation checks.
6. **In-flight operations keep their validated authority.** Verbs are
   serialized by the core lock. A blocking operation that validated its
   capability before sleeping may complete after another Flow drops its own
   copy; the kernel does not tear down an in-flight operation.
7. **Private per-Thread capability tables with restriction filters.** Each
   Thread owns a fixed 32-slot table copied from its creator at
   `THREAD_CREATE`/fork/clone; drops, installs and rights masking affect only
   that Thread. Immutable restriction metadata (`cap_slots` visible-slot mask
   and `cap_rights` rights ceiling) is intersected with the creator's, inherited
   by child Threads, and applied to every check, derived grant/copy and
   capability install (which narrows stored rights and selects visible free
   slots). Hidden entries remain in the copied table but cannot be used,
   dropped, masked or revoked. Thread release and Flow exit clear the affected
   Thread tables.

## 1. Governing rule

> **No Capability, No Access.**

A Thread receives no ambient authority. To operate on an object, it must hold
a capability for that object with the required rights in its private table.
The kernel validates the capability at the protected boundary.

Knowledge of an object's numeric handle is not authority. Verbs take a
capability-table index, not a raw object handle. A handle by itself cannot be
used to obtain a capability.

## 2. Current representation

### Node and handle

Every kernel object is a node in a fixed table:

```c
typedef struct fnode {
    uint16_t type;
    uint16_t flags;
    uint32_t gen;
    uint32_t refs;
    uint32_t index;
    uint32_t aux;
} fnode_t;
```

A handle is:

```text
(gen << 32) | (slot + 1)
```

- Zero is never valid.
- Lookup is O(1): bounds check, type check, generation check.
- A reused slot increments `gen`, so a stale handle fails instead of aliasing
  a new object.
- Nodes are reference counted. Capabilities, queued Channel messages, the
  scheduler, directories and other holders retain references.

Handles are identifiers, not authority. The capability table is the authority.

### Capability entry

`fcap_t` in `src/include/finte/object.h` currently contains:

| Field | Meaning |
| --- | --- |
| `handle` | Node handle |
| `rights` | Granted rights bitmask |
| `flags` | `FINTE_CAP_SCOPED` for range-scoped capabilities |
| `offset`, `length` | Range for a scoped capability |
| `epoch` | Node revocation epoch captured at install/check |

Each Thread has a fixed private table of `FINTE_MAX_CAPS` (32) entries. A table
slot is identified by its index. The index is local to the Thread; the same
numeric index in another Thread or Flow is unrelated. A new Thread receives a
copy of its creator's table (retaining hidden entries but referencing the same
nodes) and the creator's FS-service binding; fork/clone similarly copies the
creating Thread's table, masks and binding into the child Flow's primary
Thread. Each Thread stores `cap_slots` (allowed slot bitmask, default all) and
`cap_rights` (rights ceiling, default `FINTE_R_ALL`); `finte_cap_check()`
applies both and returns narrowed effective rights, and restrictions are
intersected on Thread creation/fork and never widened. Native `THREAD_CREATE`
exposes them through `FINTE_THREAD_CREATE_RESTRICT` with
`thread_create_restricted()`.

## 3. Current rights

The current rights vocabulary is defined in `src/include/finte/base.h`:

| Right | Current use |
| --- | --- |
| `FINTE_R_READ` | File read, inspection |
| `FINTE_R_WRITE` | Console write, Arena allocation/free/map, file write |
| `FINTE_R_SEND` | Channel send |
| `FINTE_R_RECV` | Channel receive |
| `FINTE_R_EXEC` | Reserved for executable images |
| `FINTE_R_GRANT` | Permission to grant capabilities to a target Flow |
| `FINTE_R_CONTROL` | Flow wait, Channel close, lifecycle control |
| `FINTE_R_SIGNAL` | Reserved for asynchronous notification |
| `FINTE_R_MMIO` | Device BAR/window mapping (`DEV_MMIO_MAP`) |
| `FINTE_R_IRQ` | Device IRQ bind/ack (`DEV_IRQ_BIND`/`DEV_IRQ_ACK`) |
| `FINTE_R_DMA` | Pinned DMA buffer allocation (`DEV_DMA_ALLOC`) |
| `FINTE_R_QUEUE` | Pinned device queue page allocation (`DEV_QUEUE_ALLOC`) |
| `FINTE_R_RESET` | Device reset/quiesce (`DEV_RESET`) |
| `FINTE_R_POWER` | Reserved for device power management |

Operation checks in the current kernel:

| Operation | Required right |
| --- | --- |
| `CHAN_SEND` | `SEND` on the Channel cap |
| `CHAN_RECV` | `RECV` on the Channel cap |
| `CHAN_CLOSE` | `CONTROL` on the Channel cap |
| `FLOW_WAIT` | `CONTROL` on the Flow cap |
| `ARENA_ALLOC` / `ARENA_FREE` | `WRITE` on the Arena cap |
| User Arena map (x86) | `WRITE` and a scoped cap |
| `FILE_READ` | `READ` on the file cap |
| `FILE_WRITE` | `WRITE` on the file cap |
| `CAP_GRANT` | `GRANT` on the target Flow cap |
| `CAP_DUP` | Any valid cap; optional rights subset |
| `CONSOLE_WRITE` | `WRITE` on the console cap |
| `DEV_COUNT`/`DEV_INFO`/`DEV_CLAIM` | `CONTROL` on the device-manager cap; claim requests a nonempty subset of device resource rights |
| `DEV_MMIO_MAP` | `MMIO` on an owned device cap |
| `DEV_DMA_ALLOC` / `DEV_QUEUE_ALLOC` | `DMA` / `QUEUE` on an owned device cap |
| `DEV_IRQ_BIND` / `DEV_IRQ_ACK` | `IRQ` on an owned device cap |
| `DEV_RESET` | `RESET` on an owned device cap |
| `DEV_RELEASE` / `DEV_FAULT_INFO` | Any valid device cap owned by the caller |

Not every right is meaningful for every object type. Per-object allowed-rights
masks are enforced at capability installation (`cap_allowed_rights`): device
rights are accepted only on `FINTE_NODE_DEVICE`, and the manager capability is
restricted to `CONTROL|GRANT`. Device syscalls additionally recheck the exact
resource right and exclusive owner on every call.

## 4. Operations

### Install

`finte_cap_install()` places a handle and rights into the first free slot and
retains a node reference. `finte_cap_install_scoped()` adds an offset/length
range. `finte_cap_install_arena_pages()` reserves a page range and installs a
scoped Arena capability.

Installation must never create authority: the caller must already hold the
object or be constructing it as a trusted creator. Installation now validates
the requested rights against a central per-object allowed-rights mask (with
`FINTE_R_GRANT` allowed on transferable object types).

### Check

`finte_cap_check(f, slot, need, out)`:

1. resolves the target Thread (calling Thread, otherwise Flow primary Thread)
   and validates the slot index;
2. rejects slots hidden by `cap_slots`;
3. rejects an invalid handle and looks up the node;
4. rejects a missing node and clears the stale slot;
5. computes effective rights `cap.rights & cap_rights` and checks
   `(effective & need) == need`;
6. increments denial counters on failure;
7. optionally returns a copy of the capability entry with narrowed effective
   rights.

A failed check returns `FINTE_ERR_NOENT`, `FINTE_ERR_PERM` or another explicit
status. It does not silently downgrade.

### Drop and revoke

`finte_cap_drop_index()` clears one slot in the calling/target Thread and
releases its node reference. It does not revoke other copies of the same
object or affect sibling Threads. `finte_cap_clear_thread()` clears one
Thread's table on release, and `finte_cap_drop_all()` clears every Thread
table when a Flow exits. `CAP_REVOKE` (verb 23, `FINTE_R_CONTROL`
required) implements node-wide epoch revocation: the node epoch advances, the
caller's cap is refreshed, and all other caps for that node become stale and
are cleared on their next check. This is not yet individual per-holder
revocation or transitive revocation-domain revocation. Native syscall 35 and
`cap_mask_type()` narrow rights for all caps of a node type (for example
removing namespace write or console authority).

### Duplicate

`CAP_DUP` copies an existing capability into another slot of the same Flow,
optionally reducing rights:

```text
Rights(child) ⊆ Rights(parent)
```

The current verb does not require a separate `DUPLICATE` right; holding the
source capability is sufficient.

### Grant

`CAP_GRANT` installs a copy of a source capability into a target Flow. The
current implementation requires `GRANT` on a capability for the target Flow,
then checks the source capability and optionally reduces rights. The source
Flow retains its capability. This is a **copy**, not a move.

### Channel attachment

A Channel message may carry up to two capability attachments. The sender must
hold each attached capability with `FINTE_R_GRANT`; a cap without the transfer
right is rejected before the message is queued. On send, the Channel takes a
node reference for each attachment; the sender keeps its capability. On
receive, the receiver gets copies installed in its own table. This is
capability **sharing**, not move transfer. Service registration uses the same
`FINTE_R_GRANT` requirement for the registered endpoint capability.

## 5. Target rights vocabulary

The target contract proposes a more operation-oriented vocabulary:

| Target right | Meaning | Current mapping |
| --- | --- | --- |
| `READ` | Read or inspect an object | `FINTE_R_READ` |
| `WRITE` | Modify an object | `FINTE_R_WRITE` |
| `EXECUTE` | Execute an object or invoke an executable operation | `FINTE_R_EXEC` |
| `TRANSFER` | Transfer a capability to another authorized holder | `FINTE_R_GRANT` (copy, not move) |
| `DUPLICATE` | Create a restricted duplicate | currently implicit in holding the cap |
| `CONTROL` | Change lifecycle or configuration | `FINTE_R_CONTROL` |
| `MAP` | Map an object into an address space | currently `WRITE` for Arena map |
| `WAIT` | Wait for an event or state change | currently `CONTROL` for Flow wait |
| `SIGNAL` | Request asynchronous notification | `FINTE_R_SIGNAL`, reserved |

This mapping is **provisional**. Renaming or adding rights is an ABI change and
must be accompanied by a migration note and tests.

## 6. Derivation, transfer and revocation

### Derivation

A derived capability must never grant more authority than its parent:

```text
Rights(child) ⊆ Rights(parent)
```

The current `CAP_DUP` and `CAP_GRANT` paths enforce the rights subset. Scoped
Arena capabilities additionally constrain the byte range.

### Transfer

The current model has no move operation. `CAP_GRANT` and Channel attachment
create additional references. The source remains usable unless its holder
drops it.

Target semantics must distinguish:

- **copy:** both holders retain authority;
- **move:** the source loses authority atomically;
- **share:** a new reference to the same object with independently constrained
  rights.

### Revocation

Current behavior:

- Dropping one capability removes only that table entry.
- Other capabilities for the same node remain valid.
- Node destruction invalidates capabilities lazily: a later check finds the
  node missing and clears the stale entry.
- There is no transitive revocation of capabilities derived from a common
  parent.
- There is no revocation domain, epoch or bulk-revoke operation.
- In-flight operations are serialized by the global core lock; a capability
  dropped by another Flow cannot race an ordinary verb. A blocking operation
  may have already validated its capability before it sleeps.

Target behavior must define:

- whether individual capabilities can be revoked;
- whether derived capabilities are revoked transitively;
- how in-flight operations behave;
- whether revocation is synchronous or asynchronous;
- how object destruction interacts with outstanding capabilities;
- how stale slots are detected;
- how references prevent use-after-free.

## 7. Invariants

1. A capability slot belongs to exactly one Thread.
2. A capability's rights are a subset of the rights it was derived from and
   of the owning Thread's rights ceiling.
3. A capability never outlives its node without becoming invalid.
4. A stale handle never aliases a new object; generation checks prevent this.
5. Dropping one capability does not silently revoke unrelated copies or
   sibling Thread tables.
6. A Thread cannot use another Thread's or Flow's capability slot index as
   authority.
7. A message attachment retains the node while the message is queued.
8. A capability check failure is explicit and counted.

## 8. Current limitations

- No revocation domains or transitive revocation; `CAP_REVOKE` is node-wide,
  not per-holder.
- No `TRANSFER`/move operation (channel attachments require `FINTE_R_GRANT` on
  the attached capability and copy/share it).
- Per-object masks are enforced on installation and verbs still check the
  specific rights they require; a single declarative capability ABI table is
  still desirable.
- Device grants are revocable on explicit release or owner exit, not by a
  preemptive revoke of another live owner; device capabilities are bound to the
  claimant process (`owner_pid`) and cannot be delegated to another process.
- `GRANT` for `CAP_GRANT` is checked on the target Flow capability, not the
  source object.
- Cross-Flow `CAP_GRANT` installs into the target Flow's primary Thread table;
  there is no ABI to target a specific sibling Thread.
- `CAP_DUP` does not require a separate `DUPLICATE` right.
- Rights names are not yet the target vocabulary.
- No capability audit log beyond counters.
- Service discovery is scoped by namespace capability, but open-file handles
  are still not passable over IPC.

## 9. Remaining open questions (post-v0.1)

- Move/transfer semantics and whether `CAP_GRANT` becomes move or stays copy.
- Revocation domains and transitive revocation.
- Whether a blocking operation should be aborted when its capability is dropped.
- Capability inheritance policy at Flow creation.
- The native rights vocabulary and the final per-object masks.
- Auditing and debugging of authority grants.
- Whether capabilities can be scoped to operations as well as objects.
- How revocation interacts with mapped Arena pages and DMA windows.

## 10. Test evidence

- `src/tests/test_main.c`: capability install/check/drop, scoped Arena caps,
  rights denial, private per-Thread table copy/isolation (drops/installs in one
  Thread leave siblings unchanged and post-creation parent installs are unseen
  by existing children), device registry and resource-right validation.
- `thread.elf` in `make abi-test`/`make arm64-test`: ring-3 per-Thread
  capability-table drop/install isolation and restriction checks on x86_64 and
  arm64.
- `src/core/selftest.c`: core capability checks.
- `procs`/`services`: Channel capability passing and Arena page caps.
- Host `ABI contract` and `make sdk-test`: frozen feature/rights constants,
  ABI_INFO negotiation/rejection and capability behavior in the SDK sample.
- `make driver-test`: restricted MMIO-only claim maps MMIO but is denied DMA,
  queue and IRQ operations; full claim exercises all resource rights, and
  owner-exit release clears grants before restart.
- Endpoint capabilities: `make init-test`/`make driver-test` exercise paired
  endpoint rights (server caps lack `GRANT`/`CONTROL`; client lookup caps are
  narrowed), peer-death/close invalidation, and transfer denial when
  `FINTE_R_GRANT` is absent; host/kernel tests cover endpoint release and
  queued-capability cleanup.
- No test yet for transitive revocation, move semantics or a full revocation
  domain.
