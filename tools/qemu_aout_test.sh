#!/bin/bash
# Boot the BIOS image with an lfc1 disk carrying original 1994 SLS 1.05
# a.out binaries and their 1994 libc/ld.so. Exercises uselib, compat-mode
# int 0x80 syscalls, the Linux 1.0 stack layout and a generated QMAGIC probe.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/aout.log
FIFO=${TMPDIR:-/tmp}/finte-aout-$$.in
rm -f "$LOG" "$FIFO"
if ! mkfifo "$FIFO"; then
    echo "a.out test: cannot create $FIFO" >&2
    exit 1
fi
qemu-system-x86_64 -m 256M -smp 1 -machine pc -accel tcg \
    -drive if=floppy,format=raw,file=build/finte-bios.img -boot a \
    -drive format=raw,file=build/aout-root.img,if=ide,index=0,media=disk \
    -display none -serial stdio -monitor none -no-reboot -snapshot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    < "$FIFO" > "$LOG" 2>&1 &
qpid=$!
exec 3<>"$FIFO"
for _ in $(seq 1 900); do
    if grep -q "finte>" "$LOG" 2>/dev/null; then break; fi
    if ! kill -0 "$qpid" 2>/dev/null; then break; fi
    sleep 0.1
done
printf 'mount hd0p1 /\nlinux echo.elf hello from 1994\nlinux cal.elf 4 1994\nlinux hexdump.elf -x hello.txt\nlinux aout_hello.elf\nlinux aout_spin.elf\nlinux aout_uselib.elf\nlinux aout_badentry.elf\nshutdown\n' >&3 || true
exec 3>&-
for _ in $(seq 1 400); do
    if grep -q "power off" "$LOG" 2>/dev/null; then break; fi
    if ! kill -0 "$qpid" 2>/dev/null; then break; fi
    sleep 0.1
done
if kill -0 "$qpid" 2>/dev/null; then kill "$qpid" 2>/dev/null; fi
wait "$qpid" 2>/dev/null || true
rm -f "$FIFO"

ok=1
for pat in 'mounted hd0p1 on / type=lfc1 label=AOUT' \
           'hello from 1994' 'April 1994' \
           '0000000    6548    6c6c' \
           'hello from a.out i386' \
           'a.out spin complete' \
           'uselib ZMAGIC align OK'; do
    if ! grep -aFq "$pat" "$LOG"; then
        echo "missing: $pat"
        ok=0
    fi
done
if [ "$(grep -ac 'linux: OK' "$LOG")" -lt 6 ]; then
    echo "expected six successful a.out executions"
    ok=0
fi
if grep -aFq 'uselib ZMAGIC align FAIL' "$LOG"; then
    echo "uselib alignment check failed"
    ok=0
fi
if grep -aqE '\[user\].*killed|EXCEPTION|PANIC|watchdog.*abnormal' "$LOG"; then
    echo "unexpected fault while running a.out binaries"
    ok=0
fi
if [ "$ok" -eq 1 ]; then
    echo "Linux 1.0 a.out test: OK"
    grep -aE 'mounted|hello from 1994|April 1994|0000000|hello from a\.out|linux: OK' "$LOG"
    exit 0
fi
echo "Linux 1.0 a.out test: FAILED"
tail -90 "$LOG"
exit 1
