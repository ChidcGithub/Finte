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
  -O2 -s -o dyn_hello.elf ../../../tools/musl_hello.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -shared -fPIC -Wl,-soname,libfoo.so -o libfoo.so ../../../tools/musl_foo.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -O2 -s -Wl,--dynamic-linker=/lib/ld-musl-x86_64.so.1 \
  -L. -o dyn_shared.elf ../../../tools/musl_shared.c -lfoo
```

`dyn_hello.elf` and `dyn_shared.elf` are linked dynamically with interpreter
`/lib/ld-musl-x86_64.so.1`; `dyn_shared.elf` has a `NEEDED` entry for
`libfoo.so`. `libc.so` is the musl interpreter/libc copied from the toolchain
(`.../x86_64-linux-musl/libc.so`); `build/linux-root.img` puts it at
`lib/ld-musl-x86_64.so.1`, `libfoo.so` at `lib/libfoo.so`, and the dynamic
programs at `/dyn_hello` and `/dyn_shared`.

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
