# Architecture implementation status

- **Baseline assessment:** [assessment-and-plan.md](assessment-and-plan.md)
- **Status date:** 2026-12-15
- **Scope:** Implementation pass following the P0 security/lifecycle tasks and
  the Phase 1/2 correctness items in the assessment plan. Source, build and
  configuration changes in this pass are limited to the items listed below;
  unsupported architecture-specific behavior remains documented as limits.

## Implemented in this pass

| Area | Change | Key files | Verification |
| --- | --- | --- | --- |
| Resource-bound namespaces | Added `fnamespace_t` pool/objects with real root views (`finte_namespace_create_at`), path normalization with `..` escape rejection, namespace release callbacks, and namespace-root path resolution for `open`, stat, `exec_args`/`SYS_EXEC`, Linux `execve`, `uselib`, `dynsvc`. | `src/include/finte/object.h`, `src/core/object.c`, `src/core/process.c` | Host namespace view/escape/mask test; `nsprobe.elf` on x86_64 and arm64 (`[ns] view OK`); ABI `cap=OK`. |
| Least-privilege startup roles | Added `fproc_role_t` / `finte_usermode_run_role()`: ordinary native apps get read-only root namespace, shell gets read/write, admin/test gets control, Linux compatibility has explicit policy. Launcher-created processes receive an explicit console capability; kernel-created demo processes are a documented bootstrap exception. | `src/include/finte/process.h`, `src/core/process.c`, `src/arch/x86_64/shell.c` | `make qemu-test` CLI `wc`/`ucat`, `make usersh-test`, `make abi-test` (`fdtab=OK`, `libc=OK`), arm64 ABI. |
| Capability consistency | Central per-object rights masks on install; channel capability attachments and service registration require `FINTE_R_GRANT`; native console I/O gated by console capability for launcher processes; `kill` restricted to self/parent/child/same process group or explicit `FINTE_R_SIGNAL` Flow capability; `swapon`/`swapoff` require namespace `CONTROL`; `dynsvc` path-gated; node-wide epoch revocation verb (`CAP_REVOKE`, verb 23); native `cap_drop` (34) and `cap_mask_type` (35) plus `service.h` wrappers. | `src/core/cap.c`, `src/core/channel.c`, `src/core/service.c`, `src/core/verb.c`, `src/core/process.c`, `src/include/finte/{base,object,verb,process}.h`, `src/user/lib/{service.h,service.c}` | Host cap-mask/revoke/transfer tests; `fdtab` masks console type and verifies subsequent write fails; service/provider ACL with `GRANT`; x86/arm64 ABI pass. |
| File capability lifetime | Disk manager records renames through open file and OFD handles (prefix-safe), marks matching open handles deleted on unlink so a new file at the old path cannot be accessed through a stale capability; map operations reject deleted descriptors. | `src/core/file.c`, `src/core/disk.c`, `src/core/process.c`, `src/include/finte/{object,verb,process}.h` | Host file rename/unlink notification test; ABI fd/filemap/libc/disk tests pass. |
| Flow/wait-queue correctness | Removed stale Flow waiters on external wake/abort by recording `wait_flow` and removing the waiter after resume; `finte_flow_exit` clears waiter links; waitpid checks pending signals/termination; channel release wakes/detaches all blocked send/recv waiters; `finte_flow_wait_scheduled` clears state on early return. | `src/core/flow.c`, `src/core/sched.c`, `src/core/channel.c`, `src/core/process.c`, `src/include/finte/object.h` | Host flow-wait/channel/scheduler tests; `make selfcheck`; ABI pipe/channel/job/pgroup/signal stages pass. |
| Process exit/reap/orphan lifecycle | Split resource release (`proc_on_exit`: maps, fds/OFDs, service ownership/channel close) from reaping; parent destruction aborts and queues live children as orphans instead of leaking them; `finte_proc_reap_orphans()` runs after scheduler batches; service entries removed/closed at process exit rather than only reap. | `src/core/process.c`, `src/core/flow.c`, `src/core/sched.c`, `src/core/service.c`, `src/include/finte/process.h` | Service lifecycle test expects/checks registry cleanup on exit; ABI `churn`, blocked abort, service and fork/wait stages pass on x86/arm64. |
| Pipes/OFD safety | Pipe read/write hold an OFD reference across blocking waits, preventing shared-descriptor close from freeing the OFD/pipe slot underneath a blocked caller. | `src/core/process.c` | ABI `fdtab` pipe wake/EOF/broken-pipe test passes x86/arm64; usersh pipeline stress uses pipes. |
| Service model | Service discovery is scoped by the caller's namespace capability; provider exit closes registered channels and removes entries; unregister/owner-exit release refs cleanly; registration requires `FINTE_R_GRANT`. | `src/core/service.c` | Host namespace-scoped service lookup test; ABI `svc` provider/client and `cap` stages pass x86/arm64. |
| Negative/failure-path tests | Added malformed native ELF rejection on a mounted disk (`[fdtab] elf=OK`); shell hidden test hooks for injected `pipe()` and `fork()` failures prove cleanup and continued operation (`sh: pipe failed`, `sh: fork failed`); console authority masking test; namespace escape/write/read view probe; service provider exit cleanup. | `src/user/fdtab.c`, `src/user/nsprobe.c`, `src/user/sh.c`, `tools/qemu_usersh_test.sh`, `tools/qemu_abi_test.sh`, `tools/qemu_arm64_uefi_test.sh` | `make abi-test`, `make usersh-test`, `make arm64-test` outputs below. |

## Verification executed

```text
make test
  25 passed, 0 failed

./build/finte selfcheck
  [post] self-check PASS: 6 sections, 147 checks
  result     OK (6 sections, 147 checks, 0 failures)

make abi-test
  x86 process ABI test: OK
  [abi] ... fdtab=OK ... cap=OK service=OK ... dyn=OK libc=OK ...
  abi: PASS

make arm64-test
  arm64 boot test: OK
  arm64 abi: PASS

make usersh-test
  user-space sh pipeline/reboot test: OK
  build/usersh.log: sh: pipe failed / sh: fork failed / [usersh] sh exited (ok)
  counts.txt: wc: stdin lines=3 words=18 bytes=103

make aout-test
  Linux 1.0 a.out test: OK

make linux-test
  Linux musl test: OK

make qemu-test
  CLI boot test: OK
  [hw] PASS

make qemu-uefi-test
  UEFI CLI boot test: OK

make arm64-uefi-test
  arm64 UEFI test: OK

make account-test
  account isolation test: OK
```

## Still open / planned (not claimed complete)

- **Namespace/service architecture:** path resolution still runs in the process
  helper layer, not a separate user-space filesystem service; kernel-created
  demo processes remain a bootstrap exception for console/namespace startup.
- **Capability model:** revocation is node-wide epoch revocation; no
  per-holder revocation domains/transitivity, no move semantics, and open-file
  capabilities are not yet passable over IPC. File handles follow renames and
  fail on unlink but do not preserve deleted file data like a true inode.
- **Flow model:** still one primary Thread per Flow; Parallel Flow, explicit
  suspend/resume states, Flow Groups, and Linux-thread/Flow reconciliation are
  not implemented.
- **Resource lifecycle:** some fixed pools still have ad hoc rollback paths;
  console input is still a shared global line buffer with polling; full SMP
  stress/lockdep coverage is not in CI.
- **Drivers/services/platform:** all drivers remain kernel-resident; no
  user-space init/service manager, filesystem service, device manager, or
  MMIO/IRQ/DMA capability framework; arm64 lacks ACPI/DTB/GICv3/SMMU and
  physical hardware validation; Linux compatibility is x86_64-only for ELF/a.out
  and still partly separate from Flow capability accounting.
- **Governance:** further ADRs, doc reconciliation, coding-standard enforcement
  checks and negative/stress CI expansion remain in the assessment plan.
