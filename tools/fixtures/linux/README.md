# Linux test fixtures

The `aout/` subdirectory holds the original 1994 SLS 1.05 a.out binaries and
matching `ld.so`/`libc.so.4.5.23` used by `make aout-test`; see
`aout/README.md` for provenance.

# Linux musl test fixtures

These stripped ELF64 binaries are the validation payload for `make linux-test`.
They are built from the C sources two levels up with a real musl toolchain:

```sh
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_hello.elf ../../../tools/musl_hello.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -pthread -o musl_pthread.elf ../../../tools/musl_pthread.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_exec.elf ../../../tools/musl_exec.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_perm.elf ../../../tools/musl_perm.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_stack.elf ../../../tools/musl_stack.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_net.elf ../../../tools/musl_net.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_tcp.elf ../../../tools/musl_tcp_server.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_ipv6.elf ../../../tools/musl_ipv6.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -pthread -o musl_futex.elf ../../../tools/musl_futex_wait.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_fork.elf ../../../tools/musl_fork_signal.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_siginfo.elf ../../../tools/musl_siginfo.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -O2 -s -o dyn_hello.elf ../../../tools/musl_hello.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -shared -fPIC -Wl,-soname,libfoo.so -o libfoo.so ../../../tools/musl_foo.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -shared -fPIC -Wl,-soname,libbar.so -o libbar.so ../../../tools/musl_bar.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -O2 -s -Wl,--dynamic-linker=/lib/ld-musl-x86_64.so.1 \
  -L. -o dyn_shared.elf ../../../tools/musl_shared.c -lfoo
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -O2 -s -no-pie -Wl,--dynamic-linker=/lib/ld-musl-x86_64.so.1 \
  -L. -o dyn_exec.elf ../../../tools/musl_exec_config.c -lbar
```

`dyn_hello.elf` and `dyn_shared.elf` are linked dynamically with interpreter
`/lib/ld-musl-x86_64.so.1`; `dyn_shared.elf` has a `NEEDED` entry for
`libfoo.so`. `libc.so` is the musl interpreter/libc copied from the toolchain
(`.../x86_64-linux-musl/libc.so`); `build/linux-root.img` puts it at
`lib/ld-musl-x86_64.so.1`, `libfoo.so` at `lib/libfoo.so`, and the dynamic
programs at `/dyn_hello` and `/dyn_shared`.

`dyn_exec.elf` is a normal ET_EXEC linked at `0x400000` (not PIE) and needs
`libbar.so`. The disk places `libbar.so` in `/opt/finte/lib` and writes
`/etc/ld-musl-x86_64.path` containing `/opt/finte/lib:/lib`, so the musl
interpreter resolves the library from a configured search path rather than
from the same directory or hard-coded `/lib` only. The fixture then forks,
waits for exit code 7 and prints `configured=77 fork=1`, which also checks
COW cloning of the low-address image.

`musl_perm.elf` is the static permission fixture. The same lfc1 image carries
`root-owned.txt` (uid 0, mode 0644, mtime 1700000000) and `user-owned.txt`
(uid/gid 1000, mode 0664, mtime 1700000001); `.lfc1-meta.json` supplies that
metadata. The test starts as root, drops to uid/gid 1000, and checks that a
write to the root-owned file fails with `EACCES` while the user-owned write
succeeds and advances its mtime.

The stack fixture prints its local address and is run twice by QEMU to
check the 16 MiB initial-stack randomization window.

`musl_net.elf` resolves `localhost` through `/etc/hosts` and `example.com`
through `/etc/resolv.conf`/QEMU's DNS using musl's UDP resolver, then performs
a raw UDP `sendto`/`recvfrom` exchange with a host echo server. QEMU must be
started with `-netdev user` and a PCnet device for this test. The fixture
lives on the mounted root disk so the Linux initrd stays within the 192 KiB
low-memory ramdisk window.

`musl_tcp.elf` runs a single-process loopback server: it binds `127.0.0.1`,
listens, connects a client socket to the same port, accepts with `accept4`,
exchanges `ping`/`pong`, then repeats with `accept` and `hello`/`world`. It
checks that `accept4` reports a `127.0.0.1` peer and prints `tcp server: OK`.
The fixture is stored on the mounted Linux root disk rather than the ramdisk.

`musl_ipv6.elf` resolves `localhost` to `::1`, binds and accepts an AF_INET6
TCP connection, then performs an AF_INET6 UDP request/reply. It checks the
IPv6 peer address from `accept`/`recvfrom` and prints `ipv6 loopback: OK`.
The lfc1 root image also carries `::1 localhost ip6-localhost` in `/etc/hosts`.

`musl_futex.elf` checks `FUTEX_WAIT` value mismatch (`EAGAIN`), a 50 ms
timeout, an empty `FUTEX_WAKE`, and two waiter threads. The main thread
wakes exactly one waiter with `FUTEX_WAKE(1)`, checks the second is still
blocked, then wakes it. The futex word is never changed, so a polling
implementation cannot pass.

`musl_fork.elf` installs a `SIGUSR1` handler, forks, has the child signal the
parent and exit 7, checks `waitpid` and the handler, then calls `raise`. It
is stored on the mounted Linux root disk rather than the ramdisk.

`musl_siginfo.elf` installs an `SA_SIGINFO|SA_ONSTACK` handler with an
alternate stack and `sa_mask=SIGUSR2`, raises `SIGUSR1`, and checks the
siginfo/ucontext pointers, alternate-stack execution and mask restoration.

The sources are unmodified ordinary C using musl's stdio, pthreads, TLS,
`malloc`, `open`/`read`/`fstat`/`mmap`, `execve`, `clock_gettime` and
`getrandom`.  The baseline `-march` keeps the
fixtures runnable on the oldest QEMU TCG CPU models and on CPUs without AVX;
Finte can also run AVX binaries when the CPU and QEMU expose AVX.

Regenerate the programs with:

```sh
make linux-fixtures MUSL_CC=musl-gcc
```

The current fixtures were built with musl 1.2.5 on x86_64.
