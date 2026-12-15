# Channel contract

> **Status:** Partial/implemented core — fixed-capacity message queues with
> blocking/non-blocking operations, paired endpoint objects with independent
> send/recv/control capability rights, 32-bit message tags for request/reply
> correlation, explicit close/peer-death notification and queued-capability
> release exist. Capability attachments are copied/shared, not moved.
>
> **Normative for:** Channel endpoints, message layout, queue behavior,
> blocking, close/EOF, capability attachment and ownership.
>
> **Related:** [Capability](capability.md), [Arena](arena.md),
> [Flow](flow.md), [Kernel boundary](../kernel/kernel-boundary.md).

## Resolved P0 decisions (2026-11-22)

1. **v0.1 keeps one Channel object with per-direction rights.** `SEND`, `RECV`
   and `CONTROL` are rights on the same node. Separate send/receive endpoint
   objects are a v0.2 native-ABI change, not a silent semantic change.
2. **Message data is copied; attached capabilities are shared references.**
   The sender keeps its capability. The receiver gets copies installed in its
   own table. There is no move/transfer operation in v0.1.
3. **Queue capacity is fixed and bounded.** Capacity is clamped to
   `1..FINTE_CHAN_CAP` (32). Full queues block or return `FINTE_ERR_AGAIN` for
   non-blocking sends.
4. **Close is full-close, not half-close.** A successful close wakes all
   waiters; sends fail with `FINTE_ERR_STATE`; receives drain queued messages
   and then return `FINTE_ERR_EOF`.
5. **Queued messages are owned by the Channel.** The Channel retains attached
   node references until delivery or destruction. A sender exit does not
   invalidate queued messages.
6. **There is no timeout or priority wake policy in v0.1.** Waiters are FIFO
   and one waiter is woken per event.
7. **Memory ordering is provided by the global core lock.** The Channel is not
   a lock-free ring in v0.1. Cross-architecture ordering guarantees follow the
   lock and the platform memory model.

T4.4 implements additive paired endpoint objects and message tags while
preserving the raw Channel capability behavior above for existing callers.

## 1. Definition

A **Channel** is a capability-controlled communication mechanism between
components. It carries small fixed-size messages and optional capability
attachments. Bulk data belongs in an Arena; the Channel should carry the
authority to the Arena, not the bulk bytes.

## 2. Current object model

`fchan_t` in `src/include/finte/object.h` contains:

| Field | Meaning |
| --- | --- |
| `capacity`, `count`, `head`, `tail` | Fixed ring state |
| `closed` | Close flag |
| `self` | Node handle |
| `wait_send`, `wait_recv` | Wait lists |
| `sent`, `received` | Counters |
| `ring[]` | `fmsg_t` entries |
| `qcaps[][]`, `qcap_count[]` | Attached capability entries per message |
| `name` | Diagnostic name |

`finte_channel_create(name, capacity)` clamps capacity to `1..FINTE_CHAN_CAP`
(32) and allocates a node. `finte_endpoint_create_pair(name, capacity, &a,
&b)` creates one underlying Channel plus two paired `FINTE_NODE_ENDPOINT`
objects. Each `fendpoint_t` records `channel`, non-owning `peer`, `self`,
`closed`, `peer_closed` and `peer_dead`; endpoint nodes hold references to the
Channel, so the Channel (and any queued messages/capabilities) is released
only when the last endpoint/raw-channel reference disappears.

### Endpoint model

Raw Channel capabilities and paired endpoint capabilities are both supported:

- `FINTE_R_SEND` — may send;
- `FINTE_R_RECV` — may receive;
- `FINTE_R_CONTROL` — may close;
- `FINTE_R_GRANT` — may register/transfer the endpoint capability.

A raw Channel capability exposes the legacy object-wide behavior. A paired
endpoint capability carries an explicit per-side rights subset (the cap's
allowed-rights mask is `SEND|RECV|CONTROL|GRANT`) and resolves to the shared
Channel only while the endpoint is open. Endpoint capabilities are created via
syscall 218 (`CHAN_ENDPOINT_CREATE`) after a readable namespace capability
check; the caller receives two capability slots for the paired endpoints.
Closing or dropping one endpoint never widens the other's authority.

## 3. Message layout

`fmsg_t` is fixed-size:

```c
typedef struct fmsg {
    uint32_t tag;
    uint16_t len;
    uint8_t cap_count;
    uint8_t flags;
    uint16_t caps[FINTE_MSG_CAPS];
    uint32_t reserved;
    uint8_t data[FINTE_MSG_DATA];
} fmsg_t;
```

- `FINTE_MSG_DATA` is 32 bytes.
- `FINTE_MSG_CAPS` is 2.
- `flags` currently supports `FINTE_MSG_NONBLOCK`, but blocking is normally
  selected by the verb/helper wrapper.
- `caps[]` are **capability-table indices in the sender's table**, not raw
  node handles.
- `tag` is a 32-bit correlation identifier. Native syscalls 215
  (`IPC_SEND_TAG`) and 216 (`IPC_RECV_TAG`) expose tagged data messages, and
  syscalls 212/213 (`IPC_SEND_CAP`/`IPC_RECV_CAP`) optionally carry/read a tag
  (`a2` on send, tag-out pointer on receive). `ipc_send`/`ipc_recv` default the
  tag to zero; services that support correlation echo the request tag.

## 4. Send semantics

`finte_chan_send(f, cap, msg, flags)`:

1. Validates the message length and attachment count.
2. Checks `FINTE_R_SEND` on the Channel/endpoint capability.
3. Resolves every attached capability with `FINTE_R_GRANT` (authorization is
   required; a read-only or non-grantable capability is rejected with
   `FINTE_ERR_PERM` before blocking).
4. If the queue is full:
   - non-blocking returns `FINTE_ERR_AGAIN`;
   - blocking calls `finte_flow_block(f, ch, 1)`.
5. If the Channel/raw channel is closed or the endpoint/peer is closed/dead,
   returns `FINTE_ERR_STATE`.
6. Copies the message (including its `tag`) into the ring.
7. Takes a node reference for each attached capability and stores a copy of
   the capability entry.
8. Advances the tail, updates counters and wakes one receive waiter.

The sender keeps its own capabilities. Attachment is a **share/copy**, not a
move or transfer.

## 5. Receive semantics

`finte_chan_recv(f, cap, out, flags)`:

1. Checks `FINTE_R_RECV`.
2. If the queue is empty:
   - a closed Channel or closed/peer-closed/peer-dead endpoint returns
     `FINTE_ERR_EOF`;
   - non-blocking returns `FINTE_ERR_AGAIN`;
   - blocking calls `finte_flow_block(f, ch, 0)` and rechecks state on wake.
   Queued messages are drained before EOF even after peer close/death.
3. Checks that the receiver has enough free capability slots for the
   attachments. If not, returns `FINTE_ERR_NOMEM` and leaves the message
   queued.
4. Copies the message to `out`.
5. Installs copies of the attached capabilities in the receiver's table and
   replaces `out->caps[]` with the new local indices.
6. Releases the queue's node references.
7. Advances the head, updates counters and wakes one send waiter.

The receiver does not receive the sender's table indices; it receives its own
local indices.

## 6. Close and peer termination

`finte_chan_close(f, cap)` requires `FINTE_R_CONTROL` on the capability:

- **Raw Channel**: sets the object-wide `closed = 1`, wakes all send/receive
  waiters, and leaves already-queued messages in the ring (legacy full-close).
- **Endpoint**: marks that endpoint `closed`, marks the live peer
  `peer_closed` (unless the peer is already closed), and wakes all Channel
  send/receive waiters. The peer drains queued messages, then receives EOF;
  sends from either side fail with `FINTE_ERR_STATE`.

When an endpoint node's last capability reference is dropped (Flow/process
exit, `CAP_DROP`, or service teardown) without an explicit close,
`finte_endpoint_release()` marks the peer `peer_dead` and wakes waiters. A
stale device-style capability on a dead/reclaimed endpoint never revives
authority: the endpoint node stays referenced only by live caps and the peer
handle is generation-checked.

`CHAN_INFO` (syscall 217) exposes `closed` and `flags`
(`FCHAN_INFO_ENDPOINT`, `FCHAN_INFO_PEER_CLOSED`, `FCHAN_INFO_PEER_DEAD`) so
clients can distinguish clean close from peer death while still draining
queued messages. Service lookup checks endpoint liveness and fails closed once
the service-side peer has died, even before supervisor unregistration.

When the underlying Channel node is destroyed (all endpoint/raw-channel
references gone), `finte_chan_release_queue()` wakes/detaches waiters and
releases all attached capability references for queued messages; no dangling
queued caps remain. If a Flow exits, all of its Thread capability tables are
dropped; releasing an individual Thread drops only that Thread's table. The
Channel remains alive while other node/capability references exist. Queued
messages and their attachments are owned by the Channel, not by the exiting
sender.

## 7. Blocking and wakes

- Wait lists are per Channel and per direction.
- Waiters are appended FIFO and one waiter is woken per successful
  send/receive.
- The wake path uses the Flow `blocking` / `wake_pending` handshake so a wake
  that races a context switch does not run the same context on two CPUs.
- Send and receive operations are serialized by the global core lock; blocking
  verbs release it around the context switch.

There is no fairness guarantee beyond FIFO insertion order and no priority
inheritance.

## 8. Endpoint model status

The implemented core model separates endpoint authority with paired endpoint
objects around one Channel:

```text
Channel object
 ├── endpoint A capability(ies)  (explicit rights subset)
 └── endpoint B capability(ies)  (explicit rights subset, peer of A)
```

Rules now enforced:

- Sending requires an endpoint/Channel cap with `SEND`; receiving requires
  `RECV`; closing requires `CONTROL` on that endpoint/Channel.
- Neither endpoint automatically receives full control over the Channel;
  service bundles give server endpoints only `RECV`/`SEND` and keep `GRANT`
  on the supervisor's client-facing endpoints.
- Closing or revoking one endpoint never grants authority to the other; it
  marks the peer closed/dead and wakes waiters.
- Endpoint lifetime and peer-termination behavior are explicit and testable
  through `CHAN_INFO` flags and EOF/STATE results.
- Capability attachments remain copy/share and require `FINTE_R_GRANT`;
  move semantics remain future work.

## 9. Invariants

1. A message is either queued or owned by a receiver, never both.
2. A queued message's attached capabilities retain their nodes.
3. A receiver never gets a sender's local capability index as authority.
4. A closed Channel does not accept new sends.
5. A receive after close drains queued messages before EOF.
6. A blocked sender or receiver is woken at most once per event.
7. The same Flow context is never running on two CPUs because of a wake race.
8. Queue capacity is fixed and bounded.

## 10. Current limitations

- Paired endpoints wrap one bidirectional Channel rather than separate
  unidirectional send/receive Channel objects; raw Channel capabilities remain
  for legacy callers.
- No move/transfer semantics for attached capabilities.
- No priority or deadline wake policy; no per-message timeout.
- No preemptive endpoint revocation while the owning Flow remains alive beyond
  explicit close/cap-drop/revoke; no separate endpoint health/restart policy.
- No formal memory-ordering contract beyond the global core lock.
- Endpoint close is one-shot; raw Channel close remains full-close.

## 11. Remaining open questions (post-v0.1)

- Move/transfer semantics for attached capabilities.
- Whether separate unidirectional Channel objects should replace paired
  endpoints in a future ABI.
- Timeout/priority wake policy and backpressure beyond the 32-message ring.
- Preemptive endpoint revocation and queued-message interaction with in-flight
  operations.
- Cross-architecture memory ordering if the ring becomes lock-free.
- Reference semantics for payloads larger than the inline message.

## 12. Test evidence

- `src/tests/test_main.c`: send/receive, blocking, raw close, capability
  attachment grant denial, paired endpoint close/peer-death, blocked receiver
  wake on peer close, queued-capability release on channel destruction, and
  endpoint-backed service fail-closed lookup plus service audit counters.
- `src/core/selftest.c`: Channel and paired endpoint lifecycle/peer-death
  checks in the shared 9-section suite (435 checks on x86_64 and arm64).
- `ipc.elf` / `procs`: cross-process message passing and capability transfer.
- `demo`: producer/transform/sink pipeline.
- `make init-test` / `make driver-test`: init/supervisor uses paired endpoint
  channels and tagged RPC; verifies `endpoint close=OK`,
  `endpoint peer-death=OK`, `endpoint tags/caps=OK`, `service peer-death=OK`,
  tagged echo/fs/driver replies and service restart/cleanup.
- No test yet for move semantics or a standalone unidirectional endpoint ABI.
