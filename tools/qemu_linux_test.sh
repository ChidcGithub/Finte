#!/bin/bash
# Boot the Linux-personality image and run static and dynamic musl programs.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/linux.log
rm -f "$LOG"

(
    sleep 12
    echo 'linux musl_hello.elf'
    sleep 3
    echo 'linux musl_exec.elf'
    sleep 3
    echo 'mount hd1 /'
    sleep 1
    echo 'linux dyn_hello'
    sleep 3
    echo 'linux dyn_shared'
    sleep 3
    echo 'linux musl_perm.elf'
    sleep 3
    echo 'linux musl_suid_driver.elf'
    sleep 4
    echo 'linux musl_stack.elf'
    sleep 2
    echo 'linux musl_stack.elf'
    sleep 2
    echo 'linux musl_pthread.elf'
    sleep 6
    echo 'shutdown'
) | timeout 150 qemu-system-x86_64 -m 256M -smp 4 \
    -drive format=raw,file=build/finte-linux.img,if=ide,index=0,media=disk \
    -drive format=raw,file=build/linux-root.img,if=ide,index=1,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    >"$LOG" 2>&1 || true

if grep -q "file=31 size=103 read0=H map0=H argc=1 arg0=musl_hello.elf" "$LOG" &&
   grep -q "argc=2 arg0=exec-child arg1=extra" "$LOG" &&
   grep -q "arg0=dyn_hello" "$LOG" &&
   grep -q "shared=42" "$LOG" &&
   grep -q "root_denied=1 user_write=1 user_mtime=1700000" "$LOG" &&
   grep -q "suid real_uid=1000 euid=0 real_gid=1000 egid=0 root_open=1" "$LOG" &&
   grep -q "setgid=0 setuid=0 denied=1 reesc=-1" "$LOG" &&
   grep -q "pie=1" "$LOG" &&
   [ "$(grep -o 'stack=0x[0-9a-f]*' "$LOG" | sort -u | wc -l)" -ge 2 ] &&
   grep -q "pthread value=42 ret=42" "$LOG" &&
   [ "$(grep -c 'linux: OK' "$LOG")" -ge 8 ]; then
    echo "Linux musl test: OK"
    grep -E "hello from musl|shared=|perm |stack=|pthread value|linux: OK" "$LOG"
    exit 0
fi

echo "Linux musl test: FAILED"
tail -60 "$LOG"
exit 1
