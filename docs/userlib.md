# Native user library

Finte's native user ABI has a small freestanding C library in
`src/user/lib/`. It is separate from the musl libc used by the Linux
personality: native processes enter through `int 0x80` (x86_64) or `svc #0`
(AArch64) and use Finte syscall numbers.

## Archive and headers

`make user` builds the x86_64 archive; `make arm64` builds the AArch64 archive:

```text
build/libfinte.a             x86_64
build/arm64/libfinte.a       AArch64
```

The public headers live in `src/user/lib/include/`:

| Header | Contents |
| --- | --- |
| `string.h` | `memcpy`, `memmove`, `memset`, `memcmp`, `strlen`, `strnlen`, `strcmp`, `strncmp`, `strcpy`, `strncpy`, `strcat`, `strchr`, `strrchr`, `strstr` |
| `stdio.h` | `FILE`, `stdin`/`stdout`/`stderr`, `fopen`, `fclose`, `fflush`, `fread`, `fwrite`, `fgetc`, `fputc`, `fgets`, `fputs`, `feof`, `ferror`, `clearerr`, `fprintf`, `vfprintf`, `printf`, `snprintf`, `vsnprintf`, `puts`, `putchar` |
| `stdlib.h` | `malloc`, `calloc`, `realloc`, `free`, `atoi`, `strtoul` |
| `unistd.h` | `open`, `read`, `write`, `close`, `lseek`, `mmap`, `munmap`, `getpid`, `fork`, `exec_args`, `waitpid`, `pipe`, `dup`, `dup2`, `sync`, `kill`, `_exit`, `O_*` flags, `SIG*` constants |
| `finte_abi.h` | Native ABI v1.0 constants, frozen `FINTE_SYS_*` numbers, `FINTE_ABI_FEATURE_*`, `finte_abi_info_t`, `finte_abi_query`, `finte_abi_query_ex`, `finte_abi_require` |
| `service.h` | `service_register`, `service_register_rights`, `service_lookup`, `service_unregister`, `service_audit`, `channel_create`, `channel_create_pair`, `channel_close`, `chan_info`, tagged/untagged `ipc_*`/`cap_*`, combined message+cap receive (`ipc_recv_tag_cap`), `cap_drop`, `cap_mask_type`, FS helpers (`fs_ns_root`, `fs_open_cap`, `fs_open_cap_as`, `fs_stat_cap`, `fs_rename_cap`, `fs_unlink_cap`, `fs_resolve_cap`, `fd_from_cap`), namespace composition (`ns_compose`), FS-service bind (`fs_bind`), FS/device/Flow/Flow-group cap types and rights constants |
| `device.h` | device manager/resource wrappers (`device_count`, `device_info`, `device_claim`, `device_mmio_map`, `device_dma_alloc`, `device_queue_alloc`, `device_irq_bind`, `device_irq_ack`, `device_fault_info`, `device_release`, `device_reset`) |
| `thread.h` | native Thread/Flow/Flow-group wrappers (`thread_create`, `thread_join`, `thread_exit`, `thread_yield`, `thread_set_tls`, `thread_get_tls`, `flow_self_cap`, `flow_info_cap`, `flow_suspend_cap`, `flow_resume_cap`, `flow_terminate_cap`, `flow_group_create/add/remove/count/suspend/resume/terminate`) |
| `sync.h` | user-space synchronization primitives for sibling Threads sharing a Flow: atomic acquire/release `finte_mutex_t` (`finte_mutex_init`/`trylock`/`lock`/`unlock`), counting `finte_sem_t` (`init`/`wait`/`post`), and `finte_cond_t` (`init`/`wait`/`signal`/`broadcast`); waits call `thread_yield()` and are process-local |
| `fresco.h` | Fresco 2D/3D rendering engine: math, textures/render targets/meshes, materials/lights/samplers/raster state, immutable command buffer, 2D primitives and tile-parallel render calls; see [fresco.md](fresco.md) |

## Fresco renderer and floating point

`fresco.h`/`fresco.c` are part of both `libfinte.a` archives and the SDK.
Unlike the rest of the native user library, Fresco uses hardware floating
point/SIMD. The Makefile compiles the engine (and the native `fresco.elf`
test) with `-msse -msse2 -mfpmath=sse -ffp-contract=off` on x86_64 and
without `-mgeneral-regs-only` on arm64. Applications compiling their own code
against `fresco.h` must use the same per-architecture floating-point flags.
The kernel preserves FP/SIMD state across Thread switches (x86 XSAVE/FXSAVE;
arm64 `q0-q31`/`FPCR`/`FPSR` save/restore with `CPACR_EL1.FPEN` enabled on
every CPU) and the native `fresco.elf` test verifies sentinel vector registers
across yields in two Threads. `make fresco-host-test` runs the host/pthread
rendering test; `make fresco-test` also runs the x86_64/arm64 ABI suites.
See [fresco.md](fresco.md) for the API, multi-core contract, limits and
snapshot verification.

`src/user/lib/crt0.c` provides `_start`, reads the native argv stack,
calls `int main(int argc, char **argv)`, flushes output, and exits with
the return value. The shell passes arguments through
`finte_usermode_run_args_as()`. Programs that define their own `_start` do not
pull `crt0` from the archive.

## SDK packaging

`make sdk` assembles `build/finte-sdk/` with the public headers (including the
canonical `finte_abi.h` copy), `libfinte-x86_64.a`, `libfinte-aarch64.a`,
linker scripts, `sdk/examples/abi_probe.c`, `manifest.json`, `ABI_VERSION` and
docs. External applications should compile against only the SDK include path
and link the packaged archive/linker script; `make sdk-test` builds the example
for both architectures with `-Werror` and runs it in QEMU. See
[sdk.md](sdk.md) for the complete app contract.

## Linking

A program that only defines `main` links like this:

```sh
cc -m64 -march=x86-64 -mtune=generic -std=c11 -O2 -ffreestanding \
  -fno-builtin -fno-pic -fno-pie -fno-stack-protector -mno-red-zone \
  -mno-sse -mno-sse2 -mcmodel=large -Wall -Wextra \
  -Isrc/user -Isrc/user/lib/include -c src/user/libc.c -o build/libc.o

ld -m elf_x86_64 -s -T src/user/user.ld -o build/libc.elf \
  build/libc.o build/libfinte.a
```

The `-s` strip is intentional: the native initrd has a 192 KiB low-memory
window, and stripped test ELFs leave room for the library and future programs.
The arm64 rules use `ARM64_USER_CFLAGS`, `build/arm64/libfinte.a`, and
`src/user/user_arm64.ld`.

Existing programs that define `_start` and make raw syscalls continue to link
without pulling any library members.

## Runtime behavior

- Native ABI negotiation uses syscall `222` (`FINTE_SYS_ABI_INFO`) through
  `finte_abi_query`/`finte_abi_query_ex`/`finte_abi_require`. `finte_abi.h`
  publishes ABI version 1.0 and frozen `FINTE_SYS_*` numbers; the kernel
  release is reported separately in `finte_abi_info_t.kernel_version`.
- `write` uses `WRITE_FD` (14); `read` uses syscall 3, `open` 4, `close` 5,
  `lseek` 6, `mmap` 7, `munmap` 8, `fork` 9, `kill` 11, `exec_args` 20,
  `pipe` 21, `sync` 22, `dup` 32, `dup2` 33, `cap_drop` 34,
  `cap_mask_type` 35, `getpid` 39, `waitpid` 40, `_exit` 60 and the
  Flow/Thread/Flow-group/TLS verbs `223-229`/`231-239`/`256` in `thread.h`;
  `thread_yield()` uses syscall 202. User-space `sync.h` mutexes, semaphores and
  condition variables use atomic acquire/release operations and cooperative
  `thread_yield()` wait loops; they are non-recursive, process-local and are
  not robust if a Thread terminates while holding a lock (future work).
- Path helpers (`open`, file-backed stat, and program loading through
  `exec_args`) require a resource-bound namespace capability with
  `FINTE_R_READ` / `FINTE_R_WRITE` in the process Flow. A namespace capability
  has a real root view; paths are resolved below that root and `..` escapes
  are rejected. The launcher grants a role-specific namespace: ordinary native
  apps get read-only root access, the interactive shell gets write access for
  redirection, and administrative/test launchers can additionally grant
  `FINTE_R_CONTROL`. Fork/exec preserve the capability. The user-space shell
  masks namespace write rights off in pipeline children before exec. See
  [services.md](services.md). Relative disk paths resolve from the namespace
  root; a mounted filesystem at `/` can be written by roles with namespace
  write authority using `open`/`sync`.
- Native console I/O on launcher-created processes is authorized by a console
  capability installed as part of the startup bundle; masking its rights
  (`cap_mask_type(CAP_TYPE_CONSOLE, 0)`) causes subsequent console reads/writes
  to fail. Kernel-created demo processes (`finte_proc_create`) retain the
  bootstrap console allowance because they are launched by trusted kernel
  demos. `kill` authorizes self, parent/child, same process group, or an
  explicit `FINTE_R_SIGNAL` capability on the target Flow.
- `pipe()` creates a shared 4 KiB byte-stream pipe. Readers and writers block
  on scheduler wait queues (no polling): readers wake on data or last-writer
  close, writers wake on freed space or last-reader close. Fork/dup share the
  open-file description while each process keeps independent descriptor slots.
  `exec_args(path, argv, argc)` replaces the image from the initrd or a
  mounted filesystem and builds a native `argc`/`argv` stack. `dup2()` returns
  the new descriptor number. `kill(pid, sig)` sends a native signal.
- Capability transfer and service helpers live in `service.h`. Channel
  capability attachments and service registration require the source
  capability to carry `FINTE_R_GRANT`; capability transfer cannot add rights.
  `cap_drop` removes one slot and `cap_mask_type` narrows rights for all
  capabilities of a node type (for example namespace or console). Services are
  scoped by the caller's namespace capability and registered by owner PID;
  lookup installs a fresh slot with the registered rights, and owner exit
  removes service entries and closes registered service channels before reap.
  Each Thread owns a private capability table copied from its creator at
  Thread creation; fork/clone copies the creating Thread's table and FS
  binding into the child's primary Thread, and exec preserves the executing
  Thread's table and binding; open-file handles are not yet passable over IPC.
- Open file capabilities follow renames through the disk manager and are
  invalidated when their pathname is unlinked, rather than retargeting a new
  file created at the old name.
- `printf` and `fprintf` use the same formatter as `snprintf`, writing
  formatted output in chunks.
  Supported conversions are `%s`, `%c`, `%d`/`%i`, `%u`, `%x`/`%X`, `%o`,
  `%p`, `%%`, width, `-`/`0` flags and precision for strings and integers.
  Width and precision are capped at 999. Floating point is not supported.
- `fopen` accepts `r`, `rb`, `w`, and `wb`. Append and read/write update
  modes are unsupported. Up to eight files can be open through `fopen` at
  once. Files use 256-byte buffers; `stdout` and `stderr` write immediately.
  `stdin` wraps native descriptor 0; the kernel provides canonical console
  input (echo, backspace, newline) for user processes. `fflush(NULL)` flushes
  open output streams; input buffers are left alone. Check `fflush` or
  `fclose` to detect write errors.
- `malloc` obtains anonymous mappings through `mmap` (64 KiB chunks for small
  allocations, one mapping for larger requests) and uses a best-fit free list
  with block splitting, coalescing of adjacent free blocks and in-place
  `realloc` growth/shrink when possible. It is single-threaded, does not
  `munmap` chunks, and is bounded by Finte's mapping limits (64 mappings per
  process, 128 pages / 512 KiB per mapping, 2048 mapped pages in total).
- `open` flags are Finte's native bits: `O_RDONLY=1`, `O_WRONLY=2`,
  `O_RDWR=3`, `O_CREAT=4`, `O_TRUNC=8`.
- `service.h` wraps the T4.4 endpoint/tag surface: `channel_create_pair`
  (218), `channel_close` (219), `chan_info` (217) with endpoint/peer-close/
  peer-death flags, `ipc_send_tag`/`ipc_recv_tag` (215/216),
  `ipc_recv_tag_cap` (extended `IPC_RECV_CAP` 213 carrying both message data
  and an optional attached cap), tagged cap send/recv (`212/213` tag fields),
  and `service_audit` (221); it also exposes FS-service client helpers
  `fs_resolve_cap` (257), `ns_compose` (258), `fs_bind` (259) and
  credential-aware `fs_open_cap_as` (247); `service.h`
  rights constants (`CAP_RIGHT_READ/WRITE/SEND/RECV/EXEC/GRANT/CONTROL/SIGNAL`,
  `CAP_TYPE_FLOW`/`FLOW_GROUP`) and `device.h` device rights mirror the frozen
  capability ABI.
- `thread.h` wraps native Thread/Flow/Flow-group syscalls `223-229` and
  `231-238`: `thread_create(fn, arg, stack_top)` stores a 16-byte trampoline
  record at the 16-byte-aligned `stack_top` and calls `fn(arg)` in a new
  Thread sharing the Flow address space and file table while receiving a
  private copy of the creator's capability table and FS binding; the Thread
  exits with code 0 when `fn` returns (`thread_exit(code)` for explicit codes).
  `thread_join(tid, &code)` returns the per-Thread exit code; join-self,
  invalid IDs and null/bad entries return `-1`. `thread_set_tls(base)` and
  `thread_get_tls()` set/read the calling Thread's user TLS base (x86_64
  IA32_FS_BASE / arm64 TPIDR_EL0; zero disables, non-zero must be in the user
  window; scheduler restores it across Thread switches). `flow_self_cap(rights)`
  installs a capability for the caller's own Flow; `flow_info_cap` reports
  `finte_flow_info_t`; suspend/resume/terminate require `CONTROL`; Flow Group
  calls require group `CONTROL` (add also requires target-Flow `CONTROL`).
  Native process Flows run in Parallel mode; process `_exit` and fatal Thread
  faults cancel sibling Threads. `thread_create_restricted(fn, arg, stack_top,
  cap_slots, cap_rights)` passes `THREAD_CREATE` flag bit 0 and the per-Thread
  capability slot/rights masks; restrictions are intersected with the
  creator's, inherited by child Threads, and narrow all capability checks and
  derived installs. Raw `SIGPROCMASK` (41) operates on the calling Thread's
  blocked mask and `THREAD_CREATE` inherits the creator's mask; handlers and
  pending signals remain process/Flow-wide.

## Limits: not a POSIX libc

This is a compact freestanding runtime, not glibc or musl. Applications must
not assume the following POSIX/libc behavior:

- No `errno`, `perror`, locale/wide-character support, `setjmp`/`longjmp`,
  dynamic loader, environment-variable API (`getenv`/`setenv`), `qsort`,
  `bsearch`, `time`/date formatting, `printf` floating point, or `scanf`
  family.
- No POSIX `pthread` API, process groups, `sigaction`, or `fork`+`execve`
  POSIX wrappers in the library. Native Threads use `thread.h`
  (`thread_create`/`join`/`exit` plus `thread_set_tls`/`thread_get_tls`) with
  caller-provided stacks, shared address-space context and private per-Thread
  capability tables copied from the creator; per-Thread TLS base, signal masks
  and capability restrictions are kernel-supported (`THREAD_SET_TLS`, raw
  `SIGPROCMASK`, `thread_create_restricted`), but POSIX thread-local storage
  conventions and pthread synchronization are not implemented. `fork()` +
  `exec_args()` is the native process launch mechanism; `kill()` is a raw
  signal send.
- `FILE` supports only `r`/`rb`/`w`/`wb`; no append or update modes, no
  `fseek`/`ftell`/`rewind`/`ungetc`, and at most eight open `FILE *` objects
  with 256-byte buffers. `stdin` has line-oriented console input; there is no
  terminal-mode API.
- `malloc` does not return chunks to the kernel, is not thread-safe, and is
  bounded by the 64-mapping / 128-page-per-mapping caps (2048 pages per
  process). There is no `alloca`/`posix_memalign`.
- Filesystem helpers expose only file operations (`open`/`read`/`write`/
  `lseek`/`close`), not directories, `unlink`, `rename`, `chmod`, `stat`, or
  symbolic links. Path resolution is the namespace helper described above;
  it is not a POSIX root/cwd virtual filesystem.
- The formatter supports `%s`, `%c`, `%d`/`%i`, `%u`, `%x`/`%X`, `%o`, `%p`
  and `%%` with width, flags and integer/string precision capped at 999.
- Failures return `-1` (or `NULL`/`EOF`), not portable POSIX error codes.

Use the Linux persona's musl environment for POSIX applications; the native
library is intended for small, explicit Finte user-space programs and
services.

## Example apps and user-space shell

`src/user/wc.c` is a real app built on the library:

```sh
wc hello.txt
wc                     # reads stdin
```

It opens the path passed in `argv[1]` (or `stdin` when no path is given), uses
`fgetc` over buffered input, counts newlines, word transitions and bytes, and
prints:

```text
wc: hello.txt lines=3 words=18 bytes=103
```

`ucat readme.txt` runs the native `src/user/ucat.c` app, which copies a file
byte for byte with `fread` and `fwrite`; with no argument it copies stdin.
The BIOS and UEFI CLI tests run both utilities.

`src/user/sh.c` is a native user-space shell supporting pipelines (`|`), `<`
and `>` redirection, `sync`, and `exit`. It resolves command names to
initrd/disk native apps (`ucat`, `wc`, or `name.elf`) and uses
`fork`/`pipe`/`dup2`/`exec_args`/`waitpid`. `make usersh-test` boots a
dedicated BIOS image straight into `sh.elf` with an lfc1 disk mounted at `/`,
runs:

```text
ucat hello.txt | wc > counts.txt
sync
```

and proves the result survives a reboot by reading `counts.txt` on a second
boot as `wc: stdin lines=3 words=18 bytes=103`.

## Validation

`src/user/libc.c` links only against `libfinte.a` and tests strings,
`snprintf`, integer conversion, `malloc`/`realloc`/`calloc`, `open`/`read`,
`getpid`, and the buffered stream API. `finte_proc_abi_test()` runs it as
`libc.elf`; the ABI stage reports `libc=OK` and the program prints:

```text
[libc] string=OK format=OK malloc=OK file=OK
```

The same test runs in the arm64 UEFI ABI suite. With a writable test disk
mounted, it also checks formatted and binary writes, flushing, and reopening
the file to verify its contents. `make usersh-test` covers the native
fork/pipe/dup2/exec/wait path and persistence across two boots.
