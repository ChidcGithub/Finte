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
| `unistd.h` | `open`, `read`, `write`, `close`, `lseek`, `mmap`, `munmap`, `getpid`, `fork`, `exec_args`, `waitpid`, `pipe`, `dup`, `dup2`, `sync`, `_exit`, `O_*` flags |

`src/user/lib/crt0.c` provides `_start`, reads the native argv stack,
calls `int main(int argc, char **argv)`, flushes output, and exits with
the return value. The shell passes arguments through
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
  `lseek` 6, `mmap` 7, `munmap` 8, `fork` 9, `exec_args` 20, `pipe` 21,
  `sync` 22, `dup` 32, `dup2` 33, `getpid` 39, `waitpid` 40 and `_exit` 60.
- Relative disk paths resolve from `/`; a mounted filesystem at `/` can be
  written by native programs with `open` and `sync`.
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
- `pipe()` creates a shared 4 KiB byte-stream pipe. Reads block until data or
  writer EOF, writes block while full, and fork/dup share the open-file
  description while each process keeps independent descriptor slots.
  `exec_args(path, argv, argc)` replaces the image and builds a native
  `argc`/`argv` stack. `dup2()` returns the new descriptor number.
- `malloc` obtains 64 KiB anonymous mappings through `mmap` and uses a
  first-fit free list with block splitting. It is single-threaded, does not
  coalesce freed blocks, does not `munmap` chunks, and is limited by Finte's
  64-page (256 KiB) per-mapping cap.
- `open` flags are Finte's native bits: `O_RDONLY=1`, `O_WRONLY=2`,
  `O_RDWR=3`, `O_CREAT=4`, `O_TRUNC=8`.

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
