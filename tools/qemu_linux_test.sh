#!/bin/bash
# Boot the Linux-personality image and run a real static-pie musl program.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/linux.log
rm -f "$LOG"

(
    sleep 12
    echo 'linux musl_hello.elf'
    sleep 3
    echo 'linux musl_pthread.elf'
    sleep 6
    echo 'shutdown'
) | timeout 150 qemu-system-x86_64 -m 256M -smp 4 -cpu max \
    -drive format=raw,file=build/finte-linux.img,if=ide,index=0,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    >"$LOG" 2>&1 || true

if grep -q "hello from musl pid=" "$LOG" &&
   grep -q "tls=41 heap=165 clock=" "$LOG" &&
   grep -q "pthread value=42 ret=42" "$LOG" &&
   [ "$(grep -c 'linux: OK' "$LOG")" -ge 2 ]; then
    echo "Linux musl test: OK"
    grep -E "hello from musl|pthread value|linux: OK" "$LOG"
    exit 0
fi

echo "Linux musl test: FAILED"
tail -60 "$LOG"
exit 1
