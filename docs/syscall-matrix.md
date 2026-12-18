# Native and Linux syscall conformance matrix

> **Status:** Implemented and executed on both architectures for the native ABI; x86_64-only with explicit arm64 unsupported policy for ring-3 Linux compatibility.
>
> **Canonical source:** `src/include/finte/syscall_matrix.h` (native) and `src/include/finte/compat_linux.h` (Linux ring-3).
> **Runtime probe:** `src/user/conform.c` runs inside `finte_proc_abi_test()` on x86_64 (`make abi-test`) and arm64 (`make arm64-test`, `arm64-uefi-test`, `arm64-gicv3-test`, `arm64-smmu-test`), requiring `[conform] edges=OK` and `[conform] matrix=101 arch=<arch> OK`. `tools/check_docs.py` verifies this table and the kernel dispatcher stay in sync with the headers.

## Native ABI v1.0 (x86_64 + arm64)

All 101 published `FINTE_SYS_*` syscall numbers are implemented by the shared core and executed by the matrix probe with deterministic safe arguments on both architectures. `make test` (`ABI contract`) verifies exact name/number/architecture/probe coverage against `finte_abi.h` and `process.h`; the QEMU ABI suites require `[conform] matrix=101 arch=<arch> OK` alongside `conform=OK` in the `[abi]` summary line.

| # | Syscall | x86_64 | arm64 | Probe |
| ---: | --- | --- | --- | --- |
| 1 | `WRITE` | PASS | PASS | zero/no-op |
| 3 | `READ` | PASS | PASS | dedicated positive/cleanup |
| 4 | `OPEN` | PASS | PASS | invalid-arg rejection |
| 5 | `CLOSE` | PASS | PASS | dedicated positive/cleanup |
| 6 | `LSEEK` | PASS | PASS | invalid-arg rejection |
| 7 | `MMAP` | PASS | PASS | invalid-arg rejection |
| 8 | `MUNMAP` | PASS | PASS | invalid-arg rejection |
| 9 | `FORK` | PASS | PASS | dedicated positive/cleanup |
| 10 | `EXEC` | PASS | PASS | invalid-arg rejection |
| 11 | `KILL` | PASS | PASS | invalid-arg rejection |
| 12 | `SIGNAL` | PASS | PASS | invalid-arg rejection |
| 13 | `SIGRETURN` | PASS | PASS | invalid-arg rejection |
| 14 | `WRITE_FD` | PASS | PASS | dedicated positive/cleanup |
| 15 | `SERVICE_REG` | PASS | PASS | invalid-arg rejection |
| 16 | `SERVICE_LOOK` | PASS | PASS | invalid-arg rejection |
| 17 | `SERVICE_UNREG` | PASS | PASS | invalid-arg rejection |
| 18 | `DYNSVC` | PASS | PASS | invalid-arg rejection |
| 19 | `MMAP_FILE` | PASS | PASS | invalid-arg rejection |
| 20 | `EXEC_ARGS` | PASS | PASS | invalid-arg rejection |
| 21 | `PIPE` | PASS | PASS | invalid-arg rejection |
| 22 | `SYNC` | PASS | PASS | zero/no-op |
| 27 | `MINCORE` | PASS | PASS | invalid-arg rejection |
| 28 | `MADVISE` | PASS | PASS | invalid-arg rejection |
| 32 | `DUP` | PASS | PASS | invalid-arg rejection |
| 33 | `DUP2` | PASS | PASS | invalid-arg rejection |
| 34 | `CAP_DROP` | PASS | PASS | invalid-arg rejection |
| 35 | `CAP_MASK_TYPE` | PASS | PASS | zero/no-op |
| 36 | `GETITIMER` | PASS | PASS | invalid-arg rejection |
| 37 | `ALARM` | PASS | PASS | non-negative query |
| 38 | `SETITIMER` | PASS | PASS | invalid-arg rejection |
| 39 | `GETPID` | PASS | PASS | positive query |
| 40 | `WAITPID` | PASS | PASS | dedicated positive/cleanup |
| 41 | `SIGPROCMASK` | PASS | PASS | invalid-arg rejection |
| 42 | `SETPGID` | PASS | PASS | invalid-arg rejection |
| 43 | `GETPGRP` | PASS | PASS | positive query |
| 60 | `EXIT` | PASS | PASS | dedicated positive/cleanup |
| 72 | `FCNTL` | PASS | PASS | invalid-arg rejection |
| 167 | `SWAPON` | PASS | PASS | invalid-arg rejection |
| 168 | `SWAPOFF` | PASS | PASS | invalid-arg rejection |
| 200 | `TIME` | PASS | PASS | positive query |
| 201 | `SLEEP` | PASS | PASS | zero/no-op |
| 202 | `YIELD` | PASS | PASS | zero/no-op |
| 210 | `IPC_SEND` | PASS | PASS | invalid-arg rejection |
| 211 | `IPC_RECV` | PASS | PASS | invalid-arg rejection |
| 212 | `IPC_SEND_CAP` | PASS | PASS | invalid-arg rejection |
| 213 | `IPC_RECV_CAP` | PASS | PASS | invalid-arg rejection |
| 214 | `CHAN_CREATE` | PASS | PASS | dedicated positive/cleanup |
| 215 | `IPC_SEND_TAG` | PASS | PASS | invalid-arg rejection |
| 216 | `IPC_RECV_TAG` | PASS | PASS | invalid-arg rejection |
| 217 | `CHAN_INFO` | PASS | PASS | invalid-arg rejection |
| 218 | `CHAN_ENDPOINT_CREATE` | PASS | PASS | dedicated positive/cleanup |
| 219 | `CHAN_CLOSE` | PASS | PASS | dedicated positive/cleanup |
| 220 | `SHM_ADDR` | PASS | PASS | positive query |
| 221 | `SERVICE_AUDIT` | PASS | PASS | dedicated positive/cleanup |
| 222 | `ABI_INFO` | PASS | PASS | dedicated positive/cleanup |
| 223 | `FLOW_GROUP_CREATE` | PASS | PASS | dedicated positive/cleanup |
| 224 | `FLOW_GROUP_ADD` | PASS | PASS | invalid-arg rejection |
| 225 | `FLOW_GROUP_REMOVE` | PASS | PASS | invalid-arg rejection |
| 226 | `FLOW_GROUP_COUNT` | PASS | PASS | invalid-arg rejection |
| 227 | `FLOW_GROUP_SUSPEND` | PASS | PASS | invalid-arg rejection |
| 228 | `FLOW_GROUP_RESUME` | PASS | PASS | invalid-arg rejection |
| 229 | `FLOW_GROUP_TERMINATE` | PASS | PASS | invalid-arg rejection |
| 230 | `ARENA_MAP` | PASS | PASS | invalid-arg rejection |
| 231 | `THREAD_CREATE` | PASS | PASS | invalid-arg rejection |
| 232 | `THREAD_JOIN` | PASS | PASS | invalid-arg rejection |
| 233 | `THREAD_EXIT` | PASS | PASS | dedicated positive/cleanup |
| 234 | `FLOW_SELF_CAP` | PASS | PASS | dedicated positive/cleanup |
| 235 | `FLOW_INFO_CAP` | PASS | PASS | dedicated positive/cleanup |
| 236 | `FLOW_SUSPEND_CAP` | PASS | PASS | invalid-arg rejection |
| 237 | `FLOW_RESUME_CAP` | PASS | PASS | invalid-arg rejection |
| 238 | `FLOW_TERMINATE_CAP` | PASS | PASS | invalid-arg rejection |
| 239 | `THREAD_SET_TLS` | PASS | PASS | invalid-arg rejection |
| 240 | `SOCKET` | PASS | PASS | invalid-arg rejection |
| 241 | `CONNECT` | PASS | PASS | invalid-arg rejection |
| 242 | `SEND` | PASS | PASS | dedicated positive/cleanup |
| 243 | `RECV` | PASS | PASS | dedicated positive/cleanup |
| 244 | `BIND` | PASS | PASS | invalid-arg rejection |
| 245 | `SENDTO` | PASS | PASS | invalid-arg rejection |
| 246 | `RECVFROM` | PASS | PASS | invalid-arg rejection |
| 247 | `FS_OPEN_CRED` | PASS | PASS | invalid-arg rejection |
| 250 | `FS_NS_ROOT` | PASS | PASS | dedicated positive/cleanup |
| 251 | `FS_OPEN` | PASS | PASS | invalid-arg rejection |
| 252 | `FS_STAT` | PASS | PASS | invalid-arg rejection |
| 253 | `FD_FROM_CAP` | PASS | PASS | invalid-arg rejection |
| 254 | `FS_RENAME` | PASS | PASS | invalid-arg rejection |
| 255 | `FS_UNLINK` | PASS | PASS | invalid-arg rejection |
| 256 | `THREAD_GET_TLS` | PASS | PASS | non-negative query |
| 257 | `FS_RESOLVE` | PASS | PASS | invalid-arg rejection |
| 258 | `NS_COMPOSE` | PASS | PASS | invalid-arg rejection |
| 259 | `FS_BIND` | PASS | PASS | invalid-arg rejection |
| 260 | `DEV_COUNT` | PASS | PASS | invalid-arg rejection |
| 261 | `DEV_INFO` | PASS | PASS | invalid-arg rejection |
| 262 | `DEV_CLAIM` | PASS | PASS | invalid-arg rejection |
| 263 | `DEV_MMIO_MAP` | PASS | PASS | invalid-arg rejection |
| 264 | `DEV_DMA_ALLOC` | PASS | PASS | invalid-arg rejection |
| 265 | `DEV_QUEUE_ALLOC` | PASS | PASS | invalid-arg rejection |
| 266 | `DEV_IRQ_BIND` | PASS | PASS | invalid-arg rejection |
| 267 | `DEV_IRQ_ACK` | PASS | PASS | invalid-arg rejection |
| 268 | `DEV_FAULT_INFO` | PASS | PASS | invalid-arg rejection |
| 269 | `DEV_RELEASE` | PASS | PASS | invalid-arg rejection |
| 270 | `DEV_RESET` | PASS | PASS | invalid-arg rejection |

## Native semantic edge probes (`[conform] edges=OK`)

After the per-syscall matrix, `conform.elf` runs the same deterministic semantic edge probes on x86_64 and arm64 and requires `[conform] edges=OK` before printing the matrix marker:

- **Capability-index width:** `CHAN_INFO`, `CHAN_CLOSE`, `IPC_SEND`, `IPC_SEND_CAP`, `IPC_RECV`, `FS_NS_ROOT`, `CAP_DROP`, `ARENA_MAP`, `FD_FROM_CAP`, `FS_*`, `SERVICE_REG` and `DEV_*` reject any argument at or above `FINTE_MAX_CAPS` before narrowing to `uint16_t`; a wide value can never alias a valid slot (`0`, etc.).
- **Rights/flags width:** `CHAN_CREATE`, `CHAN_ENDPOINT_CREATE`, `SERVICE_REG`, `CAP_MASK_TYPE`, `FS_OPEN`, `FS_RESOLVE`, `FS_OPEN_CRED` and `DEV_*` reject values above 32 bits before narrowing, so high bits cannot truncate into valid rights masks, flags, capacities, device indices, counts or sizes.
- **Data-only receive cleanup:** `IPC_RECV` with a nonzero data length drops all unexpected attached capabilities instead of leaving them installed in the Thread's capability table; repeated cap-message send/data-only-receive cycles (40 iterations) must not exhaust slots. Legacy cap-only receive keeps only the first cap and drops extra attachments.
- **Fault rollback:** `PIPE` rejects a null output pointer and leaves no leaked descriptors; valid pipes still close and reopen. `CHAN_ENDPOINT_CREATE` rejects invalid rights bits and a null output pointer. Native `READ`/`WRITE_FD` reject bad user pointers in `edge_io_fault`; a faulting read does not advance a file offset or drain a pipe, so a subsequent valid read still returns the preserved byte.
- **Argument validation:** `FS_NS_ROOT` rejects an undersized buffer; `ABI_INFO` rejects short structure size, unknown feature bits and a null output pointer while keeping the frozen v1.0 negotiation contract.

## Linux ring-3 compatibility (x86_64 only)

Ring-3 Linux ELF/a.out is unavailable on arm64 by explicit architecture policy (`linux_stub.c` returns `ENOSYS`; the arm64 boot guard marker is `arm64 compat: persona=supported linux-elf=unsupported aout32=unsupported guard=OK`). On x86_64 every syscall number in the `FINTE_NR_*` enum has an explicit handler in `src/compat/linux_x86_64.c`; unknown numbers return `-ENOSYS`. The conformance pass closed the previously unhandled `dup`, `dup2`, `fcntl`, `readv`, `pread64`, `pwrite64`, `gettimeofday` and `readlink` (documented `EINVAL`, no symlinks) cases; `tools/linux_conform.c` (`linux-conform.elf`, run by `make linux-test`) verifies them plus failure/edge semantics (`[linux-conform] edge=OK`: `EBADF` vs `EFAULT` for read/write/readv/writev/pread64/pwrite64, bad iovec arrays/data pointers, negative offsets, wide-fd rejection for close/dup/dup2/lseek/fstat/ioctl, lseek/clock_getres/ioctl validation, fcntl invalid command/F_DUPFD/F_GETFL access mode, `dup2(fd,fd)`, bad open/stat/uname paths and output pointers, `gettimeofday(NULL,NULL)`/bad tz, bad getrandom buffer and invalid clocks) alongside the existing musl/pthread/futex/fork/signal fixtures.

| # | Linux syscall | x86_64 | arm64 |
| ---: | --- | --- | --- |
| 0 | `read` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 1 | `write` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 2 | `open` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 3 | `close` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 4 | `stat` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 5 | `fstat` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 6 | `lstat` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 7 | `poll` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 8 | `lseek` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 9 | `mmap` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 10 | `mprotect` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 11 | `munmap` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 12 | `brk` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 13 | `rt_sigaction` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 14 | `rt_sigprocmask` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 15 | `rt_sigreturn` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 16 | `ioctl` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 17 | `pread64` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 18 | `pwrite64` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 19 | `readv` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 20 | `writev` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 21 | `access` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 24 | `sched_yield` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 28 | `madvise` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 32 | `dup` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 33 | `dup2` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 35 | `nanosleep` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 38 | `setitimer` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 39 | `getpid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 41 | `socket` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 42 | `connect` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 43 | `accept` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 44 | `sendto` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 45 | `recvfrom` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 46 | `sendmsg` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 47 | `recvmsg` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 49 | `bind` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 50 | `listen` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 56 | `clone` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 57 | `fork` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 61 | `wait4` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 62 | `kill` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 59 | `execve` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 60 | `exit` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 63 | `uname` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 72 | `fcntl` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 79 | `getcwd` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 89 | `readlink` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 96 | `gettimeofday` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 102 | `getuid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 104 | `getgid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 105 | `setuid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 106 | `setgid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 107 | `geteuid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 108 | `getegid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 110 | `getppid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 131 | `sigaltstack` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 158 | `arch_prctl` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 202 | `futex` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 186 | `gettid` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 204 | `sched_getaffinity` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 229 | `clock_getres` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 228 | `clock_gettime` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 231 | `exit_group` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 257 | `openat` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 262 | `newfstatat` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 218 | `set_tid_address` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 273 | `set_robust_list` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 288 | `accept4` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 302 | `prlimit64` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 318 | `getrandom` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 200 | `tkill` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 234 | `tgkill` | handled + fixture coverage | unsupported (ENOSYS policy) |
| 271 | `ppoll` | handled + fixture coverage | unsupported (ENOSYS policy) |
