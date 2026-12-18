# Linux x86_64 persona

Finte's compatibility strategy is a **personality**, not a second kernel.

A flow marked `FINTE_PERSONA_LINUX` receives Linux syscall numbers and Linux-shaped results. The persona translates each call into Finte verbs, then the core validates capabilities as usual. The core itself has no `open`, no `read`, no paths and no errno.

```
Linux app / guest
      |  syscall number + args
finte_linux_call
      |  fd -> cap, path -> dir entry, mmap -> arena
finte_syscall
      |  rights check
channel / arena / file / console
```

This is why the core can stay small: compatibility cost is only paid by persona flows.

## T5.2 runtime boundary and architecture policy

The compatibility surfaces live under `src/compat/` as an optional runtime
module, not as core policy:

| Module | Role | x86_64 | arm64 |
| --- | --- | --- | --- |
| `src/compat/linux_persona.c` | Capability-backed Flow translator (`finte_linux_call`, verbs only; requires a Flow already marked `FINTE_PERSONA_LINUX`) | Supported | Supported (kernel/host capability persona only; no ring-3 Linux ELF) |
| `src/compat/linux_x86_64.c` | Ring-3 Linux syscall surface for 64-bit ELF (`syscall` instruction) and a.out (`abi32` + int 0x80) | Supported | Not compiled; `linux_stub.c` returns ENOSYS |
| `src/compat/linux_stub.c` | Non-x86_64 fail-closed stubs for ring-3 Linux syscall symbols | Not compiled | Compiled |
| `src/compat/compat_runtime.c` | Architecture capability query (`FINTE_COMPAT_CAP_*`) used by guards/tests | Persona + ELF + a.out + 32-bit | Persona only |
| `src/compat/linux_guest.c` | Capability-persona demo Flow | Supported | Supported (shared core selftest) |

Boundary enforcement:

- **Compile-time isolation.** `linux_x86_64.c` has a compile guard rejecting
  non-x86_64 builds and is listed only in x86_64 host/kernel source sets.
  arm64 links `linux_stub.c` (which itself rejects x86_64 compilation). The
  x86-only Linux ELF loader, Linux initial stack, a.out loader, `uselib`,
  low compat stack and Linux clone/fork/exec paths in `src/core/process.c` are
  wrapped in `#if defined(FINTE_ARCH_X86_64)`; arm64 gets explicit ENOSYS
  stubs instead.
- **Entry guards.** `usermode_run_common()` rejects ring-3 Linux launches on
  architectures without `FINTE_COMPAT_CAP_LINUX_ELF` with `FINTE_ERR_NOSYS`;
  arm64 `SVC` rejects a `FINTE_PERSONA_LINUX` flow with Linux `ENOSYS` rather
  than dispatching native syscalls; the native `finte_proc_syscall()` gate
  rejects Linux-persona flows; `finte_linux_call()`/`finte_linux_bootstrap()`
  require the Flow to be `FINTE_PERSONA_LINUX` (a native Flow cannot opt in to
  compatibility translation accidentally).
- **Capability-backed adapters.** The x86 runtime is a trusted translator,
  but file/process/memory operations route through the existing
  capability-checked core adapters: path resolution requires a readable
  namespace capability (`finte_path_resolve_flow`/`finte_proc_path_stat`),
  descriptors reference capability-backed file objects/OFDs
  (`finte_proc_fd_*`), and mappings/data live in the process's owned address
  space through validated copy-in/out helpers. It does not grant ambient
  filesystem/service/device authority or widen the native capability model.
  The older capability persona (`src/compat/linux_persona.c`) continues to
  validate every verb directly with `finte_cap_check`.
- **RWX confinement.** Native ELF/stack/mmap mappings are W^X. Historical
  a.out RWX is only accepted after the a.out loader explicitly sets the
  private address space's `allow_rwx` opt-in; `uselib` requires `abi32` and
  that opt-in; `finte_as_map` rejects RWX whenever it is clear.
- **Explicit arm64 policy.** Ring-3 Linux ELF, Linux 1.0 a.out and 32-bit
  compatibility are **unsupported on arm64**. `make arm64-test` and
  `make arm64-uefi-test` assert the boot marker
  `arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported
  guard=OK`; the guard also verifies `finte_usermode_linux_run()` returns
  `FINTE_ERR_NOSYS` on arm64. The capability persona translator (used by
  kernel/host demos and shared selftests) remains available on arm64; no
  ring-3 Linux syscall entry exists there.

## Ring-3 static Linux ELF path

There is a second Linux surface for real binaries, implemented in
`src/compat/linux_x86_64.c` (dispatched only for `FINTE_PERSONA_LINUX` flows,
and only compiled on x86_64) and reached from the x86_64 `syscall`
instruction.
**This surface is x86_64-only.** The AArch64 port does not dispatch Linux
`svc` syscalls and has no 32-bit compatibility execution entry; ARM64
processes use the native EL0 ABI and the capability persona only. On x86_64
the shell runs Linux binaries with `linux <file>`:

- **Image types**: ET_DYN static-pie (musl `rcrt1.o` self-relocates), ET_EXEC
  linked inside Finte's 4 GiB user window, standard non-PIE ET_EXEC at
  `0x400000`, or a dynamic image with `PT_INTERP`. The main image is read
  from the initrd first, then from a mounted disk path. On x86_64 a private
  low page-table window beginning at `0x400000` keeps the rest of the
  supervisor-only kernel identity map intact.
- **PT_INTERP**: the interpreter ELF is loaded at `FPROC_INTERP_BASE`
  (`0x106000000`), `AT_BASE` points at it, `AT_PHDR`/`AT_ENTRY` describe the
  main image, and execution starts at the interpreter entry. The QEMU test
  mounts an lfc1 disk with `/lib/ld-musl-x86_64.so.1` (musl libc) and runs a
  dynamically linked musl program. A second fixture links `libfoo.so`; musl's
  loader finds it in `/lib`, opens it, and maps its segments through the
  file-backed syscalls with `MAP_FIXED`. A third fixture is a non-PIE ET_EXEC
  at `0x400000` whose `libbar.so` lives in `/opt/finte/lib`; musl reads
  `/etc/ld-musl-x86_64.path` and loads it from the configured directory. It
  also forks and waitpids the child, which exercises COW cloning of a
  low-address image.
- **Initial stack**: the top is randomized within a 16 MiB window per process.
  The stack contains `argc`, `argv`, `envp`, and `auxv` with `AT_PHDR`,
  `AT_PHENT`, `AT_PHNUM`, `AT_PAGESZ`, `AT_ENTRY`, `AT_BASE`, `AT_RANDOM`,
  `AT_EXECFN`, `AT_PLATFORM`, uid/gid 0 and no vDSO. `execve` rebuilds the
  stack with the supplied argv/envp.
- **TLS**: `arch_prctl(ARCH_SET_FS)` writes `IA32_FS_BASE`; each Flow keeps
  its own FS base and the context switch restores it. `ARCH_SET_GS` is
  rejected because the kernel owns GS for per-CPU state.
- **Files and fd operations**: stdin/stdout/stderr come from the process fd
  table (console). `openat`/`open` (including `O_RDWR`/`O_CREAT`/`O_TRUNC` on
  writable mounts), `read`, `write`, `readv`/`writev`, `pread64`/`pwrite64`
  (positional without moving the shared open-file offset), `close`, `lseek`,
  `fstat`, `newfstatat`, `stat`, `lstat`, `access`, `dup`, `dup2` and `fcntl`
  (`F_DUPFD`/`F_GETFD`/`F_SETFD`/`F_GETFL`/`F_SETFL`) work for initrd files
  and mounted disk paths; `gettimeofday` returns boot-relative timeval and
  `readlink` returns `EINVAL` because there are no symlinks. Every
  `FINTE_NR_*` ring-3 enum syscall has an explicit x86_64 handler; see
  [syscall-matrix.md](syscall-matrix.md) for the per-number matrix.
- **Memory**: `brk` grows a private 32 MiB window through demand pages;
  anonymous `mmap` uses the per-process ASLR mapping area; file-backed
  `mmap` stores the file offset and demand-loads pages through the fd;
  `mprotect`/`munmap` update the map metadata.
- **Credentials and permissions**: each `fproc` tracks real, effective and
  saved uid/gid; `getuid`/`geteuid`/`getgid`/`getegid` and
  `setuid`/`setgid` follow the usual root/real/saved rules. `execve` applies
  04000/02000 file bits from the target's owner, so a non-root process can
  escalate through a setuid/setgid binary and drop back afterwards. `openat`
  checks the effective IDs against owner/group/other read/write bits; root
  bypasses the bits. lfc1 v5 and ext4 stat expose mode/uid/gid/mtime, and
  writes refresh mtime. The shell uses the same check for named sessions
  loaded from `/etc/passwd`/`/etc/shadow`; `login` switches uid/gid/home and
  processes launched by the shell inherit that identity. There are no ACLs,
  user namespaces or PAM stack.
- **execve**: replaces the current ELF image (static or `PT_INTERP`) in
  place, transfers the address-space reference, resets TLS/signals/CLOEXEC
  fds and returns through the syscall frame at the new entry with a new
  argv/envp stack. Requires a single-threaded process at present.
- **Threads**: `clone(CLONE_VM|CLONE_SETTLS|CLONE_PARENT_SETTID|
  CLONE_CHILD_CLEARTID)` creates a sibling native `fthread_t` in the caller's
  Parallel Flow sharing the `fproc`, address space, descriptor table and
  signal dispositions (bounded by the 8-Thread Flow limit), with private
  copied capability table/FS binding and per-Thread register frame, tid,
  clear-child-tid word, TLS base, blocked mask and altstack. The child starts
  after the parent's `syscall` with `RAX=0` and the supplied stack/TLS.
  `FUTEX_WAIT` queues the calling Thread under `(process, user address)` and
  blocks it in the scheduler; `FUTEX_WAKE` removes up to the requested number
  of matching waiters and wakes them. Thread release removes stale futex
  waiters. The queue is process-local: shared futexes across address spaces
  are not implemented. `FUTEX_WAIT_BITSET` timeouts are interpreted against
  the monotonic clock, and the bitset value is currently ignored.
- **Sockets**: AF_INET and AF_INET6 `SOCK_STREAM` support `connect`,
  `bind`/`listen`/`accept`/`accept4`, and `read`/`write` data exchange;
  `SOCK_DGRAM` supports `sendto`/`recvfrom`/`recvmsg`. Connections to the
  guest's own IPv4 address, `127.0.0.1`, its derived IPv6 link-local address
  or `::1` are delivered directly through the local TCP/IP handlers instead
  of the NIC. IPv6 uses NDP neighbor solicitation/advertisement and reports
  the peer `sockaddr_in6`. The TCP table holds four sockets and has a
  single-segment send path, no SACK/window scaling, no IPv6 router
  discovery/SLAAC and no `select`.
- **Exit**: Thread-only `exit` clears that Thread's `clear_child_tid` (waking
  futex waiters), decrements the process thread count and leaves sibling
  Threads running in the same Flow. `exit_group` terminates the whole Flow;
  the Flow finalizer releases process resources, clears the shared address
  space and notifies the parent only after the last Linux Thread exits.

The build target is:

```bash
make linux-test
```

It boots `build/finte-linux.img` plus an lfc1 disk from
`tools/fixtures/linux/` and runs the fixtures through the `linux` shell
command. The static fixtures are built from `tools/musl_hello.c`,
`tools/musl_exec.c` and `tools/musl_pthread.c`; `dyn_hello.elf` is the same
hello source linked dynamically against the bundled `libc.so` (also used as
`/lib/ld-musl-x86_64.so.1` on the disk). `dyn_shared.elf` links
`tools/musl_foo.c` as `libfoo.so` to exercise the interpreter's own shared
library loader. `dyn_exec.elf` is linked `-no-pie` at `0x400000`, needs
`libbar.so`, relies on `/etc/ld-musl-x86_64.path` to find it in
`/opt/finte/lib`, and forks/waits to cover low-address COW. `musl_tcp.elf`
binds `127.0.0.1`, listens, accepts one loopback connection with `accept4`
and a second with `accept`, and exchanges request/reply data on both.
`musl_ipv6.elf` resolves `localhost` to `::1` and runs TCP and UDP exchanges
over IPv6 loopback, checking the peer `sockaddr_in6`.
`musl_futex.elf` checks value mismatch, timeout, an empty wake, and two
waiters woken one at a time without changing the futex word. The permission
fixture drops to uid 1000 and checks a root-owned write, a user-owned write
and mtime update. The stack fixture is run twice and must print two distinct
`stack=...` addresses with `pie=1`.
`linux-sigthread.elf`, `linux-threads.elf` and `linux-conform.elf` cover
per-Thread signal/altstack isolation, native sibling-Thread `clone(CLONE_VM)`
lifetimes/TLS/clear-child-tid/exit-group, the closed Linux syscall gaps
(`dup`/`dup2`/`fcntl`/`readv`/`pread64`/`pwrite64`/`gettimeofday`/
`readlink=EINVAL`) and ring-3 failure/edge behavior (`[linux-conform] edge=OK`:
`EBADF`/`EFAULT`/`EINVAL` separation, iovec/pointer faults, negative offsets,
`F_GETFL` access-mode translation, wide-fd rejection for close/dup/dup2/lseek/
fstat/ioctl, lseek/clock/ioctl validation); the per-number native
x86_64/arm64 matrix is in [syscall-matrix.md](syscall-matrix.md).
`make linux-fixtures` regenerates the static/dynamic test programs with a
baseline `-march=x86-64 -mno-avx` toolchain. Expected evidence:
`hello from musl ...`, `arg0=exec-child arg1=extra`, `arg0=dyn_hello`,
`shared=42`, `perm ... root_denied=1 user_write=1 user_mtime=...`,
`stack=... pie=1` twice with distinct addresses, `pthread value=42 ret=42`,
`tcp accept4 peer=127.0.0.1:...`, `tcp server: OK`,
`ipv6 getaddrinfo=::1`, `ipv6 loopback: OK`, `futex waiters=2 value=0`, and
the expected `linux: OK` lines.

## Linux 1.0 i386 a.out path

The `linux <file> [args...]` shell command also runs original Linux 1.0-era
32-bit `a.out` executables. **This path is x86_64-only.** The current ARM64
port has neither the Linux `svc` personality nor a 32-bit compatibility
execution entry; ARM64 processes still run the native EL0 ABI and the
capability persona only. On x86_64, a.out executables run in hardware
compatibility mode (CS `0x3B`, DPL3 32-bit code descriptor) in a private
address space, using the historical Linux 1.0 `int 0x80` register ABI (`eax`
syscall number, `ebx/ecx/edx/esi/edi/ebp` arguments, negative errno return
and carry flag on error) and the Linux 1.0 `create_tables()` initial stack
layout (`argc`, `argv` pointer, `envp` pointer, argv array, envp array).

- **Image formats**: `OMAGIC`, `ZMAGIC` and `QMAGIC` executables are loaded
  from the initrd or a mounted filesystem. QMAGIC images map file offset 0 at
  `0x1000`; ZMAGIC text maps at virtual 0 from offset 1024; OMAGIC loads
  text+data from offset 32 at virtual 0 and zero-fills BSS. The image entry
  point must lie inside the loaded text segment, not merely inside the user
  address space. The initial stack is near `0xBFFE0000`; compatibility
  page-table windows cover the 0-64 MiB executable/brk area, fixed a.out
  libraries in 1-3 GiB, and the stack, while keeping the kernel's usable
  1 GiB identity map intact. PMM reserves 16-64 MiB for the low compatibility
  mapping window.
- **RWX restriction**: native ELF segments, stacks and mappings are W^X and
  `finte_as_map()` rejects any write+execute mapping unless the address
  space was explicitly opted in by the historical a.out loader. Thus RWX is
  confined to OMAGIC executables and a.out shared-library mappings in this
  compatibility environment, not a default native mapping policy.
- **Shared a.out libraries**: `uselib(path)` maps ZMAGIC/QMAGIC libraries at
  `a_entry & ~0xfff` with text/data/BSS; ZMAGIC data segments start at the
  next 1024-byte boundary after `a_text`, even when `a_text` is unaligned,
  matching the main executable convention. This is enough for the original
  1994 `/lib/ld.so` and `/lib/libc.so.4.5.23` pair. The dynamic linker starts
  at `base + 0x20`, loads `libc.so.4` at `0x60000000`, and the executable
  continues through libc. The `ld.so`/`libc` addresses and the 3 GiB 32-bit
  window are mapped per process.
- **Syscall surface**: `exit`, `fork` frame forwarding, `read`, `write`,
  `open`/`creat`, `close`, `waitpid`/`wait4`, `lseek`, `brk`, `pipe`,
  `dup`/`dup2`, `fcntl`, `ioctl(TTY/termios)`, `stat`/`fstat`/`lstat` (old and
  new 32-bit layouts), `access`, `time`, `times`, `gettimeofday`, `uname`,
  `getpid`/`getppid`/`getpgrp`, uid/gid queries, `signal`/`sigaction` state,
  `sync`/`fsync`, and `uselib`.
- **Limits**: compat signals are not delivered through a 32-bit signal frame,
  `execve` of a.out images, `readdir`, `select` and old SysV IPC are not
  implemented yet. The x86_64 ELF path above is unchanged. ARM64 has no
  Linux `svc` syscall entry and no 32-bit compatibility mode, so neither the
  x86_64 ELF surface nor the a.out surface is available there.

`make aout-test` boots the BIOS image with an lfc1 disk holding unmodified
SLS 1.05 binaries from 1994 (`echo`, `cal`, `hexdump`, with their matching
`ld.so` and `libc.so.4.5.23`) and generated QMAGIC probes. Expected evidence:
`hello from 1994`, `April 1994`, a `hexdump -x` line starting
`0000000    6548`, `hello from a.out i386`, `a.out spin complete` (timer
interrupt in compatibility mode), `uselib ZMAGIC align OK` (unaligned
`a_text` data-segment placement), rejection of an entry point outside the
text segment without a fault, and `linux: OK` after each successful run.
Fixture provenance is in `tools/fixtures/linux/aout/README.md`.

## Enabling the persona

```c
fhandle_t fh = finte_flow_create("guest", &guest_program, 8192,
                                 FINTE_PERSONA_LINUX);
fflow_t *f = finte_flow_lookup(fh);

int console = finte_cap_install(f, console_handle, FINTE_R_WRITE | FINTE_R_READ);
int dir     = finte_cap_install(f, dir_handle, FINTE_R_READ);
int arena   = finte_cap_install(f, arena_handle, FINTE_R_WRITE);

finte_linux_bootstrap(f, console, dir, arena);
finte_flow_start(fh);
```

`finte_linux_bootstrap` validates the three capabilities, initializes fds 0/1/2 to the console cap, and stores the hidden dir/arena cap indices. `openat` later installs file caps and returns fd numbers >= 3.

The same setup is shared by the host simulator (`finte compat`) and the kernel (`finte_compat_bootstrap`).

## Supported syscalls

| number | name | status | notes |
| ---: | --- | --- | --- |
| 0 | `read` | yes | console returns 0; files read at the fd position |
| 1 | `write` | yes | console only; file fds return `EROFS` |
| 2 | `open` | subset | read-only, flat RAMFS |
| 3 | `close` | yes | drops file caps; stdio fds are marked closed |
| 4 | `stat` | subset | fills `flinux_stat_t` |
| 5 | `fstat` | subset | fills `flinux_stat_t` |
| 6 | `lstat` | subset | same as `stat`; no symlinks |
| 8 | `lseek` | yes | `SET`/`CUR`/`END` |
| 9 | `mmap` | subset | anonymous from arena; file mapping returns a read pointer |
| 10 | `mprotect` | no-op | protection is not enforced yet |
| 11 | `munmap` | no-op | arena memory is not individually unmapped |
| 12 | `brk` | subset | within the current arena chunk |
| 13 | `rt_sigaction` | no-op | no signal delivery |
| 16 | `ioctl` | `ENOSYS` | no device multiplexer |
| 17 | `pread64` | yes | does not move the fd position |
| 18 | `pwrite64` | `EROFS` | read-only RAMFS |
| 19 | `readv` | yes | iterates iovecs |
| 20 | `writev` | yes | iterates iovecs |
| 21 | `access` | subset | read/execute checks; `W_OK` returns `EROFS` |
| 24 | `sched_yield` | yes | cooperative yield when called by a running flow |
| 32 | `dup` | yes | duplicates the fd's capability |
| 33 | `dup2` | yes | replaces a target fd capability |
| 35 | `nanosleep` | yes | cooperative sleep |
| 39 | `getpid` | yes | flow slot + 1 |
| 60 | `exit` | yes | terminates the flow |
| 63 | `uname` | yes | reports `Linux` / `finte` / `x86_64` for compatibility |
| 72 | `fcntl` | no-op | returns 0 |
| 79 | `getcwd` | yes | always `/` |
| 89 | `readlink` | `EINVAL` | no symlinks |
| 96 | `gettimeofday` | yes | nanoseconds since HAL boot |
| 102/104 | `getuid`/`getgid` | yes | always 0; no uid model |
| 110 | `getppid` | yes | always 0; no process tree |
| 158 | `arch_prctl` | no-op | no FS/GS TLS setup |
| 186 | `gettid` | yes | flow slot + 1 |
| 204 | `sched_getaffinity` | subset | one CPU, mask bit 0 |
| 218 | `set_tid_address` | yes | returns the flow id |
| 228 | `clock_gettime` | yes | `REALTIME` and `MONOTONIC` both use boot time |
| 229 | `clock_getres` | yes | reports 1 ns |
| 231 | `exit_group` | yes | same as `exit` |
| 257 | `openat` | subset | read-only, flat RAMFS |
| 262 | `newfstatat` | subset | resolves within the root dir |
| 302 | `prlimit64` | no-op | returns 0; no resource limits |
| 318 | `getrandom` | yes | xorshift from the core RNG |

Unsupported numbers return `-ENOSYS`.

The table above describes the legacy capability-persona translator
(`src/compat/linux_persona.c`). The ring-3 x86_64 runtime
(`src/compat/linux_x86_64.c`) implements every syscall number in the
`FINTE_NR_*` enum with explicit handlers and has the per-number
x86_64/arm64 conformance table in [syscall-matrix.md](syscall-matrix.md).
The authoritative constants are in `src/include/finte/compat_linux.h`.

## Return convention

`finte_linux_call` returns:

- `>= 0` on success (bytes, fd, pid, pointer as `int64_t`)
- `-errno` on failure

Status-to-errno mapping includes `EINVAL`, `ENOENT`, `ENOMEM`, `EPERM`, `EAGAIN`, `ENOSYS`, `EFAULT`, `ERANGE`, `EEXIST`, `EBADF`, `EROFS`, `ENOTDIR`, `EISDIR`.

The core's `fret_t` status/value split is preserved underneath; the persona flattens it into Linux convention at the boundary.

## RAMFS and paths

- A directory node holds a flat list of up to 24 entries.
- File names are at most 23 characters (`FINTE_NAME_MAX - 1`).
- Up to 64 files.
- `openat` strips leading `/`, rejects nested paths, and looks up the name in the flow's root directory cap.
- Files are read-only; `O_WRONLY`, `O_RDWR`, `O_CREAT`, `O_TRUNC` return `EROFS` (or are ignored where harmless).
- fd 0/1/2 all map to the console capability, so stdin reads return 0 and stdout/stderr write.
- `fstat`/`newfstatat` fill Finte's `flinux_stat_t` (size, mode, nlink, block counts), not the exact glibc `struct stat` layout. These structures are a compatibility shape, not a promise of binary compatibility.

## Memory calls

`mmap` has two paths:

1. **Anonymous** (`MAP_PRIVATE | MAP_ANONYMOUS`): allocate a page-aligned chunk from the flow's arena cap, zero it, bump `brk`, return the pointer. The host simulator returns a real host pointer; the kernel returns a kernel-heap pointer (identity mapped). A ring-3 port would return a user virtual address backed by a mapped arena window.
2. **File-backed**: return a pointer into the RAMFS bytes. The mapping is read-only in practice because the file is immutable.

`brk(0)` returns 0 before the first heap allocation. `brk(addr)` only accepts addresses inside the current chunk. A new chunk is allocated when `mmap` needs more room; the break then jumps to the new chunk. This is intentionally simple and not a full demand-paging implementation.

`mprotect` and `munmap` are accepted as no-ops. There is no page table manipulation in the persona yet.

## What is deliberately missing

- **The capability-flow persona runs in the kernel address space.** The old
  `finte_linux_call` translator operates on Finte handles and capabilities in
  ring 0. The ring-3 static ELF path (`src/compat/linux_x86_64.c`) is the
  isolated one; it has a private address space and a narrower syscall surface,
  is compiled only for x86_64, and is guarded by persona/architecture checks.
- **Limited loader inputs.** Static-pie ET_DYN, in-window and standard
  non-PIE ET_EXEC, and musl `PT_INTERP` binaries work. The main image can
  come from the initrd or a mounted disk; the interpreter path is read from
  the same namespace (the QEMU test mounts an lfc1 disk carrying
  `/lib/ld-musl-x86_64.so.1`). Shared libraries are found through musl's
  `/etc/ld-musl-x86_64.path`; `ld.so.cache`-style configuration is not part
  of the Finte loader.
- **Fork, clone and wait4.** `clone` without `CLONE_VM` creates a COW process
  with a copied address space and descriptor table; the child returns 0 and
  the parent gets the PID. `clone(CLONE_VM)` creates a sibling native Thread
  in the caller's Parallel Flow (shared address space, fds and process
  record; private copied capability table/FS binding, TLS and signal state;
  bounded by the 8-Thread Flow limit), with Thread-local `exit` and
  process-wide `exit_group`. `wait4`/`waitpid` report normal exits, signals
  and `WNOHANG` and honor `SA_RESTART` handler restarts for blocked waits.
  `fork()`/`waitpid()` and the clone Thread lifecycle are covered by
  `musl_fork.elf`, `musl_pthread.elf` and `linux-threads.elf`.
- **Signals.** `rt_sigaction`, `rt_sigprocmask`, `kill`, `tkill` and
  `tgkill` drive the kernel pending-signal path; `rt_sigreturn` restores the
  interrupted frame and the saved mask. Simple and `SA_SIGINFO` handlers work,
  including `sigaltstack` with `SA_ONSTACK` and `sa_mask` save/restore.
  Blocked masks, altstacks and saved return frames are per Linux Thread
  (inherited by `clone(CLONE_VM)`), while actions and pending signals remain
  process-wide. Sender-specific siginfo fields, signals above 31, `sigqueue`
  and nested altstack edge cases are not implemented.
- **Futex scope.** Wait/wake is process-local and keyed by virtual address;
  shared futexes across address spaces, priority inheritance/robust lists and
  `FUTEX_REQUEUE`/`CMP_REQUEUE` are not implemented. The bitset argument is
  accepted but ignored, so a wake covers all waiters at the address up to the
  requested count.
- **Limited writable files.** Initrd files are read-only; mounted disk files
  can be opened with `O_CREAT`/`O_TRUNC`/write flags. There is no Linux
  `mkdir`, `unlink` or `rename` syscall. IPv4 and IPv6 link-local UDP/TCP
  client/server sockets and a minimal `poll`/`ppoll` are supported; IPv6
  router discovery/SLAAC, `select`, external listener testing and most
  `ioctl` requests still return `ENOSYS`.
- **Limited multi-user security.** Mode/uid/gid/mtime, read/write checks,
  setuid/setgid execution, `chown`/`chmod` on lfc1/ext4, and a named
  login/session model exist. ACLs, user namespaces and a PAM-style
  authentication stack do not; FAT/NTFS have no POSIX ownership.
- **Read-only capability-persona RAMFS.** The old translator keeps its flat,
  read-only RAMFS. Disk lfc1/ext4/FAT files are writable through native verbs
  and the shell, and read-only through the new Linux file calls.
- **No `struct stat` binary compatibility.** The capability persona uses
  Finte's structures, not the exact Linux layout.
- **x86_64 only for the Linux ELF and a.out paths.** The arm64 port runs the
  native user ABI and the capability persona only; its Linux `svc` syscall
  personality and 32-bit compatibility execution entry are not wired. This is
  enforced by compile-time source selection, stubs returning ENOSYS, the arm64
  SVC persona guard, `usermode_run_common` returning `FINTE_ERR_NOSYS`, and
  the arm64 boot marker checked by both arm64 tests.
- **Negative/security fixtures.** `make linux-test` also runs the static
  no-libc `linux_negative.elf` fixture (`tools/linux_negative.c`): unknown
  syscall -> `-ENOSYS`, invalid user pointer -> `-EFAULT`, `/../` path escape
  rejected, `arch_prctl(ARCH_SET_GS)` -> `-EINVAL`, and a Linux-persona
  `int 0x80` attempt must return `-1` instead of reaching the native syscall
  table (`[linux-neg] enosys=1 efault=1 escape=1 arch_gs=1 gate=1 OK`). The
  a.out test also runs the existing `aout_badentry.elf` rejection fixture and
  verifies no fault/watchdog strike; host `test_persona`/`test_process_space`
  check persona bootstrap/call guards and RWX opt-in confinement.

## Security properties

The ring-3 path does not weaken the capability model, and it adds memory
isolation:

- Linux processes enter at CPL3 with a private PML4; the kernel identity map
  stays supervisor-only.
- Only `FINTE_PERSONA_LINUX` flows can use the Linux syscall table; native
  flows and the native `int 0x80`/`svc` gates are closed to cross-persona
  dispatch, and the x86 runtime is excluded from arm64 builds.
- User pointers are range-checked and copied page by page with copy-in/out.
- `arch_prctl(ARCH_SET_GS)` is rejected because the kernel owns GS.
- The old capability persona still ends every path in `finte_cap_check`.

The remaining gaps are IPv6 router discovery/SLAAC, external-listener
coverage, signals above 31, sender-specific siginfo fields, `sigqueue`,
shared/priority futexes and `FUTEX_REQUEUE`.

## Adding a syscall

1. Add the number to `src/include/finte/compat_linux.h`.
2. Add a `case` in `src/compat/linux_persona.c` for the capability persona
   (or `src/compat/linux_x86_64.c` for the x86-only ring-3 runtime).
3. Translate arguments into a native verb or a persona helper.
4. Validate the relevant capability through the core.
5. Return a Linux-shaped result (`>= 0` or `-errno`).
6. Add a test in `src/tests/test_main.c` using a non-running persona flow and,
   for ring-3/security behavior, a negative fixture in `linux-test`/`aout-test`.

Do not add a syscall-shaped path to the core. If the operation is useful natively, add a verb; if it is naming/ABI policy, keep it in the persona.

## Example guest

The demo guest (`src/compat/linux_guest.c`) performs:

```c
int64_t fd = lx(f, FINTE_NR_openat, AT_FDCWD, "/hello.txt", O_RDONLY, ...);
int64_t n  = lx(f, FINTE_NR_read, fd, buf, sizeof(buf), ...);
lx(f, FINTE_NR_write, 1, text, len, ...);
void *p    = (void *)lx(f, FINTE_NR_mmap, 0, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
lx(f, FINTE_NR_exit, 0, ...);
```

It runs unchanged in the host simulator and in QEMU.
