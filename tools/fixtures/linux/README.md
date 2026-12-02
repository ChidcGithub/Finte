# Linux static-pie test fixtures

These two stripped ELF64 binaries are the validation payload for
`make linux-test`.  They are built from the C sources two levels up with a
real musl toolchain:

```sh
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_hello.elf ../../../tools/musl_hello.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -pthread -o musl_pthread.elf ../../../tools/musl_pthread.c
musl-gcc -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
  -static-pie -Os -s -o musl_exec.elf ../../../tools/musl_exec.c
```

The sources are unmodified ordinary C using musl's stdio, pthreads, TLS,
`malloc`, `open`/`read`/`fstat`/`mmap`, `execve`, `clock_gettime` and
`getrandom`.  The baseline `-march` keeps the
fixtures runnable on the oldest QEMU TCG CPU models and on CPUs without AVX;
Finte can also run AVX binaries when the CPU and QEMU expose AVX.

Regenerate both with:

```sh
make linux-fixtures MUSL_CC=musl-gcc
```

The current fixtures were built with musl 1.2.5 on x86_64.
