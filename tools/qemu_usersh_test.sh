#!/bin/bash
# Boot the dedicated user-space shell image twice against one lfc1 disk.
# Boot 1 runs `ucat hello.txt | wc > counts.txt`, syncs and exits the user
# shell. Boot 2 proves the file survived by reading it back in the same shell.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/usersh.log
LOG2=build/usersh-reboot.log
DISK=build/usersh-root-run.img
PART=build/usersh-counts.fs
FIFO=${TMPDIR:-/tmp}/finte-usersh-$$.in
rm -f "$LOG" "$LOG2" "$DISK" "$PART" "$FIFO"
cp build/usersh-root.img "$DISK"

run_boot() {
    local logfile=$1
    local script=$2
    rm -f "$FIFO" "$logfile"
    mkfifo "$FIFO" || return 1
    qemu-system-x86_64 -m 256M -smp 2 -accel tcg \
        -drive format=raw,file=build/finte-usersh.img,if=ide,index=0,media=disk \
        -drive format=raw,file="$DISK",if=ide,index=1,media=disk \
        -boot c -display none -serial stdio -monitor none -no-reboot \
        -device isa-debug-exit,iobase=0xf4,iosize=0x04 < "$FIFO" > "$logfile" 2>&1 &
    local qpid=$!
    exec 3<>"$FIFO"
    for _ in $(seq 1 900); do
        if grep -q "sh> " "$logfile" 2>/dev/null; then break; fi
        if ! kill -0 "$qpid" 2>/dev/null; then break; fi
        sleep 0.1
    done
    printf '%s' "$script" >&3 || true
    for _ in $(seq 1 400); do
        if grep -q "power off" "$logfile" 2>/dev/null; then break; fi
        if ! kill -0 "$qpid" 2>/dev/null; then break; fi
        sleep 0.1
    done
    exec 3>&-
    if kill -0 "$qpid" 2>/dev/null; then kill "$qpid" 2>/dev/null; fi
    wait "$qpid" 2>/dev/null || true
    rm -f "$FIFO"
}

FIRST=$'__test-pipe-fail 1\nucat hello.txt | wc | wc > failpipe.txt\n__test-fork-fail 1\nucat hello.txt | wc > failcase.txt\nucat hello.txt | wc > counts.txt\nsync\nexit\nshutdown\n'
SECOND=$'ucat counts.txt\nexit\nshutdown\n'

run_boot "$LOG" "$FIRST"

ok=1
if ! grep -q "Finte user shell (native)" "$LOG"; then
    echo "missing: user-space shell banner"
    ok=0
fi
if ! grep -q "\[usersh\] starting sh.elf" "$LOG"; then
    echo "missing: usersh startup"
    ok=0
fi
if ! grep -q "\[usersh\] sh exited" "$LOG"; then
    echo "missing: user-space shell exit"
    ok=0
fi
if ! grep -q "sh: fork failed" "$LOG"; then
    echo "missing: injected fork-failure cleanup path"
    ok=0
fi
if ! grep -q "sh: pipe failed" "$LOG"; then
    echo "missing: injected pipe-failure cleanup path"
    ok=0
fi

# Extract hd1p1 (start sector 2048) and inspect counts.txt from the persistent
# lfc1 image after the first QEMU process has stopped.
dd if="$DISK" of="$PART" bs=512 skip=2048 status=none
if ! python3 tools/lfc1ck.py --cat counts.txt "$PART" > build/usersh-counts.txt 2>build/usersh-counts.err; then
    echo "missing persisted counts.txt"
    cat build/usersh-counts.err
    ok=0
fi
if ! grep -q "wc: stdin lines=3 words=18 bytes=103" build/usersh-counts.txt; then
    echo "unexpected counts.txt:"
    cat build/usersh-counts.txt
    ok=0
fi
for rejected in failpipe.txt failcase.txt; do
    if python3 tools/lfc1ck.py --cat "$rejected" "$PART" >/dev/null 2>&1; then
        echo "unexpected output from failed pipeline: $rejected"
        ok=0
    fi
done

run_boot "$LOG2" "$SECOND"
if ! grep -q "wc: stdin lines=3 words=18 bytes=103" "$LOG2"; then
    echo "second boot did not read persisted counts.txt"
    ok=0
fi

if [ "$ok" -eq 1 ]; then
    echo "user-space sh pipeline/reboot test: OK"
    grep -aE "Finte user shell|usersh\]|wc: stdin" "$LOG" "$LOG2" || true
    echo "counts.txt:"
    cat build/usersh-counts.txt
    exit 0
fi
echo "user-space sh pipeline/reboot test: FAILED"
echo "--- boot 1 ---"
tail -80 "$LOG"
echo "--- boot 2 ---"
tail -80 "$LOG2"
exit 1
