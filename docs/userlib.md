# Native user library

Finte's native user ABI has a small freestanding C library in
`src/user/lib/`. It is separate from the musl libc used by the Linux
personality: native processes enter through `int 0x80` (x86_64) or `svc #0`
(AArch64) and use Finte syscall numbers.

## Archive and headers

`make user` builds:

```text
build/libfinte.a             x86_64
build/arm64/libfinte.a       AArch64
```

The public headers live in `src/user/lib/include/`:

| Header | Contents |
| --- | --- |
| `string.h` | `memcpy`, `memmove`, `memset`, `memcmp`, `strlen`, `strnlen`, `strcmp`, `strncmp`, `strcpy`, `strncpy`, `strcat`, `strchr`, `strrchr`, `strstr` |
| `stdio.h` | `printf`, `snprintf`, `vsnprintf`, `puts`, `putchar` |
| `stdlib.h` | `malloc`, `calloc`, `realloc`, `free`, `atoi`, `strtoul` |
| `unistd.h` | `open`, `read`, `write`, `close`, `lseek`, `mmap`, `munmap`, `getpid`, `_exit`, `O_*` flags |

`src/user/lib/crt0.c` provides `_start`, builds a native argv stack
(`argc`, argv pointers, strings), calls `int main(int argc, char **argv)`, and
exits with the return value. The shell passes arguments through
`finte_usermode_run_args_as()`. Programs that define their own `_start` do not
pull `crt0` from the archive.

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

- `write` uses `WRITE_FD` (14); `read` uses syscall 3, `open` 4, `close` 5,
  `lseek` 6, `mmap` 7, `munmap` 8, `getpid` 39 and `_exit` 60.
- `printf` formats into a 1 KiB stack buffer and writes with one syscall.
  Supported conversions are `%s`, `%c`, `%d`/`%i`, `%u`, `%x`/`%X`, `%o`,
  `%p`, `%%`, width, `-`/`0` flags and integer precision. Floating point is
  not supported.
- `malloc` obtains 64 KiB anonymous mappings through `mmap` and uses a
  first-fit free list with block splitting. It is single-threaded, does not
  coalesce freed blocks, does not `munmap` chunks, and is limited by Finte's
  64-page (256 KiB) per-mapping cap.
- `open` flags are Finte's native bits: `O_RDONLY=1`, `O_WRONLY=2`,
  `O_RDWR=3`, `O_CREAT=4`, `O_TRUNC=8`.

## Example app: wc

`src/user/wc.c` is a real app built on the library:

```sh
wc hello.txt
```

It opens the path passed in `argv[1]`, reads it in 256-byte chunks, counts
newlines, word transitions and bytes, and prints:

```text
wc: hello.txt lines=3 words=18 bytes=103
```

`cmd_wc` in the shell calls `finte_usermode_run_args_as("wc.elf", ..., 2,
args)`. The BIOS and UEFI CLI tests run the command and check that exact line.

## Validation

`src/user/libc.c` links only against `libfinte.a` and tests strings,
`snprintf`, integer conversion, `malloc`/`realloc`/`calloc`, `open`/`read`,
and `getpid`. `finte_proc_abi_test()` runs it as `libc.elf`; the ABI stage
reports `libc=OK` and the program prints:

```text
[libc] string=OK format=OK malloc=OK file=OK
```

The same test runs in the arm64 UEFI ABI suite.
