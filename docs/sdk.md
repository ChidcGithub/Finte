# Finte native SDK and application contract

The native SDK packages the **Finte Native ABI v1.0** headers, freestanding
library (`libfinte.a` for both architectures), linker scripts, example source
and ABI documentation. The native ABI version (`1.0`) is independent of the
kernel release version (currently `0.3.1`); the kernel release is reported
separately in `finte_abi_info_t.kernel_version`.

## Building the SDK

```sh
make sdk        # builds build/finte-sdk/
make sdk-test   # builds SDK, compiles example for x86_64+aarch64, boots QEMU
```

`make sdk` depends on the normal user libraries and assembles:

```text
build/finte-sdk/
  ABI_VERSION                    "1.0"
  manifest.json                  ABI/kernel versions, file lists, archives
  README.md
  include/
    finte_abi.h                  canonical ABI contract, features, syscalls
    syscall.h                    optional low-level fuser_syscall6 helper
    service.h                    capabilities, channels/endpoints, services
    device.h                     device manager/resource wrappers
    thread.h                     native Thread, Flow and Flow-group wrappers
    sync.h                       native user-space mutex/semaphore/condition
    fresco.h                     Fresco 2D/3D rendering engine API
    unistd.h stdio.h stdlib.h string.h
  lib/
    libfinte-x86_64.a            includes the Fresco implementation
    libfinte-aarch64.a           includes the Fresco implementation
  linker/
    user.ld                      x86_64 ELF layout (0x100000000 base)
    user_arm64.ld                AArch64 ELF layout
  examples/
    abi_probe.c                  example app used by `make sdk-test`
  docs/
    sdk.md abi.md userlib.md fresco.md
  finter/
    finterc.py                   Finter AOT compiler (x86_64 + aarch64 ELF64)
    finter.md                    Finter language and compiler reference
    examples/*.finter            Finter source examples
```

Fresco callers compiled from the SDK must opt into hardware floating point:
remove `-mno-sse -mno-sse2` and add `-msse2 -mfpmath=sse -ffp-contract=off`
on x86_64, and do not pass `-mgeneral-regs-only` on arm64. The packaged
`fresco.h` and archives are otherwise self-contained; see
[fresco.md](fresco.md).

Applications compile against **only** `include/` and link against the packaged
archive and linker script. The test harness does this explicitly:

```sh
cc -m64 ... -ffreestanding -fno-builtin -mno-red-zone -mno-sse -mno-sse2 \
  -Ibuild/finte-sdk/include -c sdk/examples/abi_probe.c -o build/sdk_probe_x86.o
ld -m elf_x86_64 -s --gc-sections -z max-page-size=0x10 \
  -T build/finte-sdk/linker/user.ld -o build/sdk_probe.elf \
  build/sdk_probe_x86.o build/finte-sdk/lib/libfinte-x86_64.a
```

`tools/build_sdk_app.sh` performs the equivalent build for x86_64 and AArch64
with `-Werror`; `make sdk-test` then boots a dedicated BIOS/initrd image that
places the SDK-built binary at `init.elf` (`boot-init` marker, no kernel shell)
and verifies its output ends in `[sdk] PASS` followed by `[boot] init SUCCESS`.

## ABI negotiation

`finte_abi.h` defines the negotiation structures and frozen constants:

```c
#define FINTE_ABI_MAJOR 1u
#define FINTE_ABI_MINOR 0u
#define FINTE_ABI_MAGIC 0x46494E5445414249ull  /* "FINTEABI" */
#define FINTE_ABI_INFO_SIZE 48u
#define FINTE_ABI_PAGE_SIZE 4096u
#define FINTE_ABI_MAX_SYSCALL 270u

typedef struct finte_abi_info {
    unsigned long long magic;
    unsigned long long kernel_version;  /* major<<16 | minor<<8 | patch */
    unsigned abi_major;
    unsigned abi_minor;
    unsigned struct_size;
    unsigned pointer_bits;              /* 64 */
    unsigned page_size;                 /* 4096 */
    unsigned max_syscall;               /* 270 */
    unsigned features;                  /* FINTE_ABI_FEATURE_* */
    unsigned flags;                     /* 0 */
} finte_abi_info_t;
```

Syscall `222` (`FINTE_SYS_ABI_INFO`) arguments:

| Arg | Meaning |
| --- | --- |
| `a0` | requested ABI major (`0` = query current, or `1`) |
| `a1` | user pointer to `finte_abi_info_t` output |
| `a2` | caller buffer size in bytes (>= 48, <= 4096) |
| `a3` | required feature mask (must be subset of supported features) |

The kernel returns `-1` for an unsupported major, unsupported required feature
bit, or too-small/oversized output buffer. On success it writes the 48-byte
structure and zero-fills any tail bytes up to `a2` so a newer caller's larger
structure has defined defaults. Userlib helpers:

```c
int finte_abi_query(unsigned requested_major, finte_abi_info_t *out);
int finte_abi_query_ex(unsigned requested_major, unsigned requested_features,
                       unsigned struct_size, finte_abi_info_t *out);
int finte_abi_require(unsigned major, unsigned minor, unsigned features);
```

Typical startup check:

```c
if (finte_abi_require(FINTE_ABI_MAJOR, FINTE_ABI_MINOR,
        FINTE_ABI_FEATURE_CAPABILITIES | FINTE_ABI_FEATURE_CHANNELS |
        FINTE_ABI_FEATURE_ENDPOINTS | FINTE_ABI_FEATURE_TAGS) != 0) {
    return 1;
}
```

Feature bits in v1.0 (mask `0x7ffff`): `CAPABILITIES`, `CHANNELS`,
`ENDPOINTS`, `TAGS`, `SERVICE_DISCOVERY`, `SERVICE_AUDIT`, `FS_SERVICE`,
`DEVICES`, `SIGNALS`, `MMAP`, `PIPES`, `NETWORK`, `SWAP`, `THREADS` (13),
`FLOW_GROUPS` (14), `THREAD_CAPS` (15), `NS_MOUNTS` (16), `FS_BRIDGE` (17),
`IPC_CAP_MSG` (18). `finte_abi_require` checks major/minor, magic, structure
size, pointer width, page size, and requested features. `make
init-test`/`make driver-test` also run this negotiation from init on x86_64
and arm64; the SDK probe requires
`THREADS`/`FLOW_GROUPS`/`THREAD_CAPS`/`NS_MOUNTS`/`FS_BRIDGE`/`IPC_CAP_MSG`
and checks `flow_self_cap`/`flow_info_cap` (`[sdk] flow=OK`).

## Calling convention and frozen syscall ABI

Native user processes are 64-bit, little-endian, LP64 with 4 KiB pages and
16-bit capability-table indices. Syscall numbers and semantics are frozen for
ABI v1.0 (`FINTE_SYS_*` in `include/finte_abi.h`); they are never reused for
different semantics.

| Architecture | Trap | Number | Arguments | Return |
| --- | --- | --- | --- | --- |
| x86_64 | `int 0x80` | `rax` | `rdi`, `rsi`, `rdx`, `r10`, `r8`, `r9` | `rax` |
| AArch64 | `svc #0` | `x8` | `x0`, `x1`, `x2`, `x3`, `x4`, `x5` | `x0` |

The native surface preserves the existing single-register result convention:
successful values are non-negative; failures are negative (`-1` commonly, and
`FINTE_ERR_*` negative statuses from capability/service operations). The
freestanding libc wrappers normalize failures to `-1`/`NULL`/`EOF` where their
C signatures require it. The internal kernel `fret_t` carries separate status
and value fields for trusted control-plane APIs; ring 3 structs and wrappers
documented here are the stable v1.0 contract. See [abi.md](abi.md),
[syscall-matrix.md](syscall-matrix.md) and
[fnka/kernel/syscall-abi.md](fnka/kernel/syscall-abi.md) for the complete
syscall table, per-number x86_64/arm64 conformance matrix and right masks.
The canonical matrix (`src/include/finte/syscall_matrix.h`, 101 native
syscalls) is executed by `conform.elf` in the x86_64 and arm64 process ABI
suites (`[conform] matrix=101 arch=<arch> OK`, `conform=OK`).

The optional low-level helper in `include/syscall.h` (`fuser_syscall` /
`fuser_syscall6`) performs the raw trap with the exact register order above.
Normal applications should use the typed libc/service/device wrappers, which
validate obvious null pointers and cast sizes on the caller side.

## Application contract

1. **Entry and image.** Programs normally define `int main(int argc, char
   **argv)` and link the `crt0` in `libfinte`. `crt0` reads the argv stack,
   calls `main`, flushes `stdout`/`stderr` via `fflush(NULL)`, and exits with
   the return code (or `1` if a final flush fails). A program may define its
   own `_start`; raw-syscall `_start` programs do not pull `crt0` or libc.
   Images must be W^X native ELF linked with the packaged linker script.
2. **Capabilities are explicit.** A new process has only the capabilities
   installed by its launcher/role or inherited from fork/exec. `init` receives
   read-only root namespace cap 0, write-only console cap 1, device-manager cap
   2, and scoped `/tmp` writable namespace cap 3 for explicit filesystem-service
   delegation; ordinary apps receive read-only namespace + read/write console;
   shell gets writable namespace. No ambient hardware, path, or service authority
   exists. Operations take capability-table indices, never raw handles as
   authority. Capability attachments and service registration require
   `FINTE_R_GRANT`; duplicates/grants may only narrow rights.
3. **Paths are namespace-scoped.** `open`, `exec_args`, and filesystem service
   calls require an explicit namespace view or bound FS-service endpoint pair
   (launchers install the latter at reserved slots 30/31); `..` escapes are
   rejected. Namespace views may be composed from up to 12 virtual mount
   points with per-mount rights (`NS_COMPOSE` 258 / `ns_compose`, `FS_RESOLVE`
   257 / `fs_resolve_cap`). Filesystem-service write/rename/unlink RPCs
   (`FS_RENAME` 254, `FS_UNLINK` 255) require the delegated writable view/mount
   rights. `FS_BIND` (259 / `fs_bind`) binds explicit request/reply FS-service
   endpoint caps so legacy native/Linux open/stat/exec callers route through
   the user-space service. The launcher pre-installs a per-launch FS service
   binding at reserved endpoint slots 30/31; runtime path calls on unbound or
   stale-bound Flows fail closed, and services drop unused inherited bridge
   caps after exec. File descriptors refer to object-bound open files;
   rename/unlink behavior follows the file-capability contract.
4. **Services and IPC.** Use `service_register_rights`/`service_lookup` with a
   readable namespace scope; use `channel_create_pair` for paired endpoints
   with per-side rights, `ipc_send_tag`/`ipc_recv_tag` (and tagged cap send/recv)
   for request/reply correlation, and `chan_info` to observe peer close/death.
   Discovery fails closed once a service peer is dead.
5. **Devices.** Use `DEV_COUNT`/`DEV_INFO`/`DEV_CLAIM` with the device-manager
   capability and an explicit subset of `MMIO|IRQ|DMA|QUEUE|RESET`; only
   granted windows are mapped/allocated and owner exit revokes them.
6. **Threads and Flows.** `<thread.h>` exposes `thread_create(fn, arg,
   stack_top)`, `thread_create_restricted(fn, arg, stack_top, cap_slots,
   cap_rights)`, `thread_join(tid, &code)`, `thread_exit(code)`,
   `thread_set_tls(base)`/`thread_get_tls()` and capability-checked Flow
   control (`flow_self_cap`, `flow_info_cap`,
   `flow_suspend_cap`/`resume_cap`/`terminate_cap`, `flow_group_*`). Threads
   share the Flow address space and file table but each Thread owns a private
   32-slot capability table copied from its creator (irreversible per-Thread
   slot mask + rights ceiling intersected with the creator's restrictions);
   drops/installs in one Thread do not affect siblings. They also have
   independent per-Thread TLS bases (x86_64 FS base / arm64 TPIDR_EL0)
   restored by the scheduler on Thread switches and per-Thread blocked signal
   masks; native process Flows run in Parallel mode. The caller owns the Thread stack; the wrapper stores
   a 16-byte trampoline record at `stack_top` (which must be 16-byte aligned).
   Process exit (`_exit`) and fatal Thread faults terminate sibling Threads.
   Per-Thread TLS bases, blocked signal masks and capability restrictions are
   kernel-supported (`THREAD_SET_TLS`/`GET_TLS`, raw `SIGPROCMASK` 41 inherited
   by `THREAD_CREATE`, `thread_create_restricted` with slot/rights ceilings;
   handlers and pending sets remain Flow-wide), while POSIX `pthread`-style
   synchronization remains outside the native libc.
7. **Resource limits.** The native libc is freestanding and bounded (not
   thread-safe): fixed private capability table (32 slots per Thread), 256
   descriptors per process, 64 mmap mappings with a 128-page (512 KiB) cap
   each and 2048 mapped pages total, 8 `FILE` streams, no floating-point
   `printf`.
   See [userlib.md](userlib.md) for the stable libc subset and limits.

## Versioning, migration and compatibility rules

- ABI major changes require new syscall/structure contracts and are rejected
  by old kernels via `ABI_INFO` requested-major mismatch. Minor versions add
  backward-compatible behavior/features; existing field offsets, syscall
  numbers, rights bits and status semantics do not change within a major.
- Every new user-visible structure must carry explicit version/size fields;
  existing v1.0 legacy structures (`fcap_info_t`, `fchan_info_t`, `fs_stat_t`,
  device structs) keep their frozen layout documented in `docs/abi.md` and
  must not be reordered. Newer callers may pass larger buffers to `ABI_INFO`
  and rely on zero-filled trailing bytes.
- Migration from the pre-v1 experimental 0.0.x surface: existing syscall
  numbers and structure layouts were preserved; v1.0 adds `ABI_INFO` (222),
  publishes `finte_abi.h` with frozen constants/feature bits, and packages the
  headers/archive/linker scripts as the SDK. Application code that used the
  in-tree headers should switch to the SDK include path and call
  `finte_abi_require` at startup.
- Compatibility tests: host `ABI contract` test checks frozen constants,
  structure size/alignment and kernel/user syscall-number agreement; QEMU
  `make sdk-test` builds and runs the SDK example in a shell-less native boot
  checking major/missing-feature/short-buffer rejection, tail zero-fill,
  endpoint/tag IPC, namespace read-only/scoped denial, service audit and
  native Flow self-cap/info (`[sdk] flow=OK`). `make init-test`/`make
  driver-test`/`make arm64-test` exercise ABI negotiation through init on
  x86_64 and arm64, and `thread.elf` exercises the Thread/Flow/Flow-group
  verbs in both process ABI suites.
