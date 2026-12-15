#!/bin/bash
# Boot the dedicated SDK-probe BIOS image (kernel launches the SDK-built
# abi_probe.elf as init.elf) and verify ABI negotiation/endpoint/namespace
# markers with no kernel shell.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/sdk.log
rm -f "$LOG"
timeout 90 qemu-system-x86_64 -m 256M -smp 2 -accel tcg \
    -drive format=raw,file=build/finte-sdk.img,if=ide,index=0,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    < /dev/null > "$LOG" 2>&1 || true

ok=1
for pat in \
    '\[boot\] starting user-space init \(no kernel shell\)' \
    '\[sdk\] abi query=OK abi=1\.0 max=270 features=0x[0-9a-f]+' \
    '\[sdk\] abi require=OK' \
    '\[sdk\] abi reject=OK' \
    '\[sdk\] abi tail=OK' \
    '\[sdk\] endpoints/tags=OK' \
    '\[sdk\] namespace=OK' \
    '\[sdk\] service audit=OK' \
    '\[sdk\] flow=OK' \
    '\[sdk\] PASS' \
    '\[boot\] init SUCCESS'; do
    if ! grep -Eq "$pat" "$LOG"; then
        echo "missing: $pat"
        ok=0
    fi
done
if grep -q "Finte shell" "$LOG" || grep -q "finte>" "$LOG"; then
    echo "kernel shell appeared during SDK boot"
    ok=0
fi
if [ "$ok" -eq 1 ]; then
    echo "native SDK ABI test: OK"
    grep -aE "\[boot\]|\[sdk\]" "$LOG"
    exit 0
fi
echo "native SDK ABI test: FAILED"
tail -120 "$LOG" | tr -d '\000' | sed 's/\x1b\[[0-9;]*m//g'
exit 1
