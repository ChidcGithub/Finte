#!/bin/bash
# Boot the dedicated init image straight into native user-space init with
# minimal bootstrap capabilities and no kernel shell. Init reads its policy,
# starts echo + filesystem-like services, verifies authorization denial and
# kill/restart recovery, then exits so the kernel powers off.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/init.log
rm -f "$LOG"
timeout 90 qemu-system-x86_64 -m 256M -smp 2 -accel tcg \
    -drive format=raw,file=build/finte-init.img,if=ide,index=0,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    < /dev/null > "$LOG" 2>&1 || true

ok=1
for pat in \
    '\[boot\] starting user-space init \(no kernel shell\)' \
    '\[init\] native service manager starting' \
    '\[init\] bootstrap-readonly=OK' \
    '\[init\] namespace views=1 OK' \
    '\[init\] policy mode=selftest services=2' \
    '\[init\] echo service started pid=[0-9]' \
    '\[init\] fs service started pid=[0-9]' \
    '\[init\] echo RPC OK' \
    '\[init\] echo sandbox=OK' \
    '\[init\] fs RPC OK' \
    '\[init\] fs stat RPC OK' \
    '\[init\] fs write-denial=OK' \
    '\[init\] service grant-denial=OK' \
    '\[init\] auth probe=OK' \
    '\[init\] endpoint close=OK' \
    '\[init\] endpoint peer-death=OK' \
    '\[init\] endpoint tags/caps=OK' \
    '\[init\] service audit=OK' \
    '\[init\] abi=OK' \
    '\[init\] service peer-death=OK' \
    '\[init\] fs cap RPC OK' \
    '\[init\] fs cap-readonly=OK' \
    '\[init\] fs escape-denial=OK' \
    '\[init\] fs cap-write-denial=OK' \
    '\[init\] fs bridge legacy open/exec=OK' \
    '\[init\] fs bridge concurrent=OK' \
    '\[init\] fs write RPC OK' \
    '\[init\] fs rename RPC OK' \
    '\[init\] fs unlink RPC OK' \
    '\[init\] fs write-escape-denial=OK' \
    '\[init\] view mount /data=OK' \
    '\[init\] fs failure-recovery=OK' \
    '\[init\] fs restart #1 OK' \
    '\[init\] echo service killed pid=[0-9]' \
    '\[init\] echo restart #1 OK' \
    '\[init\] stopped services OK' \
    '\[init\] PASS' \
    '\[boot\] init SUCCESS'; do
    if ! grep -Eq "$pat" "$LOG"; then
        echo "missing: $pat"
        ok=0
    fi
done
if grep -q "Finte shell" "$LOG" || grep -q "finte>" "$LOG"; then
    echo "kernel shell appeared during init boot"
    ok=0
fi
if [ "$ok" -eq 1 ]; then
    echo "user-space init/service supervisor test: OK"
    grep -aE "\[boot\]|\[init\]" "$LOG"
    exit 0
fi
echo "user-space init/service supervisor test: FAILED"
tail -100 "$LOG" | tr -d '\000' | sed 's/\x1b\[[0-9;]*m//g'
exit 1
