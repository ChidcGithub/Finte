# Architecture implementation status

- **Baseline assessment:** [assessment-and-plan.md](assessment-and-plan.md)
- **Status date:** 2026-12-15
- **Scope:** Implementation pass following the P0 security/lifecycle hardening
  and Phase 1/2 correctness work, now covering the **Phase 3 Flow Execution
  Model** (T3.1/T3.2) in the core. Unsupported architecture-specific behavior
  and partial user-ABI exposure remain documented as limits.

## Implemented in this pass — Phase 3 Flow execution model

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Formal Flow lifecycle | Added explicit `FINTE_FLOW_CREATED` (7), `FINTE_FLOW_SUSPENDED` (8) and `FINTE_FLOW_TERMINATING` (9); `DEAD` (6) is the terminal/terminated state. Flow state is derived from the whole Thread set and lifecycle flags. Added legal-transition checks and deterministic error statuses for start/suspend/resume/terminate/join; pre-start suspend/resume; unstarted terminate finalizes immediately, drops caps, wakes waiters and records done/exit codes; dead Flow never restarts/resumes. | `src/include/finte/object.h`, `src/core/flow.c`, `src/core/sched.c`, `src/core/object.c` | Host `flow lifecycle`; kernel self-check `flow lifecycle`; tested on boot POST, 4-CPU x86 `hwtest` and arm64 4-CPU boot. |
| Multi-Thread Flow ownership and modes | `fflow_t` now owns a bounded Thread set (`threads[]`, `thread_count`, `live_threads`, `running_threads`, started/done masks, per-Thread exit codes), immutable `mode` (`SERIAL` default / `PARALLEL`), primary pointer and per-Flow serial FIFO queue. `fthread_t` gained `id`, `entry`, `arg`, `started`, `serial_queued`, `suspended_ready` and `serial_next`. New APIs: `finte_flow_create_mode`, `finte_flow_thread_create`, `finte_flow_thread_join`, `finte_flow_cancelled`, `finte_flow_running_threads`. Thread IDs are bounded 1-based (primary = 1); join records per-Thread exit codes, detects self-join (`FINTE_ERR_DEADLOCK`), invalid IDs and pre-start joins. Dynamic Thread creation on started Flows enqueues immediately; rollback on start failure releases scheduler/node references. | `src/include/finte/object.h`, `src/core/flow.c`, `src/core/sched.c` | Host `flow threads/fuel` and `flow suspend/cancel`; kernel `flow threads`; arm64 4-CPU `arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK max=4 cpus=f`; Serial ordering verified with zero overlap, Parallel observed max=4 on four CPUs. |
| Shared Fuel and Parallel accounting | All Threads of a Flow share one `fuel`/`fuel_max`. Dispatch charges `min(quantum, fuel)` under the scheduler state lock with atomic decrement/read and atomic slice/fuel stats; zero shared Fuel throttles runnable Threads and epoch refill restores `fuel_max`. Serial mode dispatches at most one `serial_scheduled` Thread; Parallel Threads carry independent affinity/context and may execute simultaneously. | `src/core/sched.c`, `src/core/flow.c` | Host `flow threads/fuel` (2 parallel Threads, fuel 24: slices=10, fuel_used=240, epoch >=9); kernel `flow threads` same; arm64 4-CPU shared-Fuel check in `arm64 smp flow: fuel=OK`. |
| Suspend/resume and cancellation quiescence | `finte_flow_suspend` parks ready Threads out of CPU run queues and serial queues (`SUSPENDED`/`suspended_ready`), preserves blocked/sleeping waits (wake while suspended parks instead of dispatching), waits for dispatched/running Threads via `finte_sched_flow_busy` when called from another Flow, and does not burn Fuel while suspended. `finte_flow_resume` restores suspended-ready Threads through the Serial/Parallel enqueue path. `finte_flow_terminate` marks `TERMINATING`, removes non-running Threads from wait/sleep/throttle/run/serial lists, reaps them without entering user context, kills running Threads at the next scheduler boundary, drops caps, wakes Flow waiters and waits for Flow `DEAD` for external callers; self-terminate is cooperative and idempotent. Whole-Flow fault policy: a Thread fault/self-terminate escalates termination with the code to all joined Threads. | `src/core/flow.c`, `src/core/sched.c` | Host `flow suspend/cancel`: suspend running Flow freeze/resume, suspend Channel-blocked Flow with pending message delivery after resume, terminate quiescence/cap drop/waiter wake/join code, fault escalation; kernel `flow suspend groups` same; x86 4-CPU `hwtest`; arm64. |
| Flow Groups | Added `fflow_group_t` pool (`FINTE_MAX_FLOW_GROUPS = 16`, 16 members each) and `FINTE_NODE_FLOW_GROUP` node type with release callback. APIs: `finte_flow_group_create/add/remove/count/suspend/resume/terminate`. Membership holds node references, grants no capabilities/Fuel/authority, add is idempotent and rejects dead/free Flows; group suspend/resume skip dead/already-target members and defer a calling-Flow member last; group terminate is two-phase deterministic (mark all `TERMINATING`, then wait each to `DEAD`, calling member last), idempotent for dead members. Group destruction releases member references. | `src/include/finte/base.h`, `src/include/finte/object.h`, `src/core/flow.c`, `src/core/object.c` | Host `flow groups`; kernel `flow suspend groups` group section (membership/count/idempotent add, no caps granted, group suspend/resume freeze/resume, two-phase terminate exit code 55/freeze/idempotent, joins, remove/release). |
| Scheduler and batch completion | Serial/Parallel enqueue paths, serial queue cleanup on suspend/cancel/remove/exit, per-Thread `running_threads` accounting with atomic stats, `finte_sched_flow_busy()` quiescence helper, terminating/suspended dispatch handling (reap/park without switching), and owner batch drain now scans all Threads and Flows including `TERMINATING` and `running_threads` so 4-CPU batches cannot return while another CPU is still reaping cancelled Threads. | `src/core/sched.c`, `src/include/finte/object.h` | 4-CPU x86 `hwtest` reruns the 9-section suite with 0 failures; arm64 4-CPU boot `arm64 smp flow` status=OK; Linux pthread/ABI regressions pass. |
| Info ABI and diagnostics | Extended `fflow_info_t` / verb `FLOW_INFO` (11) with `mode`, `threads`, `live_threads`, `running_threads`, `flags` (`FINTE_FLOW_INFO_SUSPENDED`, `FINTE_FLOW_INFO_TERMINATING`). Shell flow state names now include `created`, `suspended`, `terminating`. Startup POST text and docs report the new 9-section suite. | `src/include/finte/verb.h`, `src/core/verb.c`, `src/arch/x86_64/shell.c`, `src/arch/x86_64/post.c` | Host build, x86 boot POST, `hwtest`, arm64 boot; `docs/abi.md` updated. |
| Tests and documentation | Host suite grew from 25 to 29 tests (`flow lifecycle`, `flow threads/fuel`, `flow suspend/cancel`, `flow groups`); kernel self-check grew from 6 sections/147 checks to 9 sections/372 checks (`flow lifecycle`, `flow threads`, `flow suspend groups`); arm64 4-CPU SMP adds Serial/Parallel/shared-Fuel Flow test (`arm64 smp flow`). Updated Flow/Thread/Flow-Group contracts, scheduler/testing/boot/architecture/ABI docs and README. | `src/tests/test_main.c`, `src/core/selftest.c`, `src/arch/arm64/kmain_arm64.c`, `Makefile`, `tools/mkvmware.sh`, `docs/**`, `README.md` | All commands in the verification block below executed. |

## Previously implemented (retained)

- **Resource-bound namespaces:** `fnamespace_t` pool/real root views,
  `..` escape rejection, namespace-root resolution for open/stat/exec/uselib/
  dynsvc; `nsprobe.elf` x86/arm64 tests.
- **Least-privilege startup roles:** `fproc_role_t` / `finte_usermode_run_role()`,
  read-only native root namespace, shell RW, admin/test CONTROL, explicit Linux
  policy, launcher console capability.
- **Capability consistency:** per-object rights masks, `FINTE_R_GRANT` for
  channel attachments/service registration, console I/O gating, restricted
  `kill`, namespace CONTROL for swap/dynsvc, node-wide epoch revocation
  (`CAP_REVOKE` 23), native `cap_drop`/`cap_mask_type` + service wrappers.
- **File capability lifetime:** rename tracking, unlink invalidation, deleted
  OFD mmap rejection.
- **Lifecycle/waiter/pipes:** Flow waiter cleanup on external wake/abort,
  interruptible `waitpid`, channel release waiter wake/detach, process exit
  release (fds/maps/services) before reap, orphan reaping, service-scoped
  registry with exit cleanup, pipe OFD references across blocking waits.
- **Negative/failure paths:** malformed native ELF rejection, injected shell
  `pipe()`/`fork()` failures, console masking denial, namespace view/escape/
  write denial, service scope/exit cleanup.

## Verification executed

```text
make test
  29 passed, 0 failed

./build/finte selfcheck
  [post] self-check PASS: 9 sections, 372 checks
  result     OK (9 sections, 372 checks, 0 failures)

make abi-test
  x86 process ABI test: OK
  [abi] ... fdtab=OK ... cap=OK service=OK ... dyn=OK libc=OK ...
  abi: PASS

make arm64-test
  arm64 boot test: OK
  arm64 self-check: PASS (9 sections, 372 checks, 0 failures)
  arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK max=4 cpus=f
  arm64 abi: PASS

make usersh-test
  user-space sh pipeline/reboot test: OK
  build/usersh.log: sh: pipe failed / sh: fork failed / [usersh] sh exited (ok)
  counts.txt: wc: stdin lines=3 words=18 bytes=103

make aout-test
  Linux 1.0 a.out test: OK

make linux-test
  Linux musl test: OK (including pthread/clone/futex and network stages)

make qemu-test
  CLI boot test: OK
  [hw] selfcheck=OK sections=9 checks=372 failures=0
  [hw] PASS

make qemu-uefi-test
  UEFI CLI boot test: OK

make arm64-uefi-test
  arm64 UEFI test: OK

make account-test
  account isolation test: OK
```

## Still open / planned (not claimed complete)

- **Flow/Thread user ABI:** core Thread creation/join, suspend/resume,
  terminate and Flow Group APIs plus extended `FLOW_INFO` fields are
  implemented, but native user syscall verbs and userlib wrappers for Thread
  control and Flow Groups are not exposed yet; they must be capability-checked
  when added. Per-Thread capability restrictions are deferred (Threads share
  the Flow capability table by design).
- **Linux compatibility mapping:** `clone(CLONE_VM)` still creates a separate
  compatibility Flow per Linux thread sharing `fproc_t`; this documented
  mapping preserves x86_64-only Linux/pthread compatibility and is not yet
  migrated onto native multi-Thread Flows.
- **Fault policy granularity:** current Thread fault/self-terminate policy
  terminates the whole Flow; kill-only-Thread or supervisor fault-event
  policies are future work.
- **Namespace/service architecture:** path resolution still lives in the
  process helper layer, not a separate user-space filesystem service;
  kernel-created demo processes remain a bootstrap exception for console/
  namespace startup.
- **Capability model:** revocation is node-wide epoch revocation; no
  per-holder revocation domains/transitivity, no move semantics, and open-file
  capabilities are not yet passable over IPC. File handles follow renames and
  fail on unlink but do not preserve deleted file data like a true inode.
- **Resource lifecycle and SMP stress:** some fixed pools still have ad hoc
  rollback paths; console input is still a shared global line buffer with
  polling; work stealing remains disabled; no sustained SMP stress/lockdep
  coverage is in CI.
- **Drivers/services/platform:** all drivers remain kernel-resident; no
  user-space init/service manager, filesystem service, device manager, or
  MMIO/IRQ/DMA capability framework; arm64 lacks ACPI/DTB/GICv3/SMMU and
  physical hardware validation; Linux compatibility is x86_64-only for ELF/a.out
  and still partly separate from Flow capability accounting.
- **Governance:** further ADRs, doc reconciliation, coding-standard enforcement
  checks and negative/stress CI expansion remain in the assessment plan.
