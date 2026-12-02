#!/bin/bash
# Boot UEFI, create/write/rename/unlink a file on the NTFS test partition,
# then validate the resulting image with ntfsfix and ntfsls.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

IMG=build/ntfs-qemu.img
P3=build/ntfs-qemu-p3.img
LOG=build/ntfs-qemu.log
FIFO=${TMPDIR:-/tmp}/finte-ntfs-$$.in
cp build/disk-test.img "$IMG"
cp /usr/share/OVMF/OVMF_VARS_4M.fd build/OVMF_VARS_NTFS.fd
rm -f "$LOG" "$FIFO"
mkfifo "$FIFO"

qemu-system-x86_64 -m 256M -smp 4 -machine q35 \
    -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
    -drive if=pflash,format=raw,file=build/OVMF_VARS_NTFS.fd \
    -drive format=raw,file=build/finte.img,if=ide,index=0,media=disk \
    -drive format=raw,file="$IMG",if=ide,index=1,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 < "$FIFO" > "$LOG" 2>&1 &
qpid=$!
exec 3<>"$FIFO"
for _ in $(seq 1 900); do
    if grep -q "finte>" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qpid" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
if kill -0 "$qpid" 2>/dev/null; then
    printf 'mount hd1p3 /mnt\nwrite /mnt/qemu-ntfs.txt qemu-ntfs-write-ok\nsync\ncat /mnt/qemu-ntfs.txt\nmv /mnt/qemu-ntfs.txt /mnt/qemu-ntfs-renamed.txt\ncat /mnt/qemu-ntfs-renamed.txt\nrm /mnt/qemu-ntfs-renamed.txt\nsync\numount /mnt\nshutdown\n' >&3 || true
else
    echo "NTFS QEMU test: QEMU exited before the shell prompt" >&2
fi
exec 3>&-
for _ in $(seq 1 900); do
    if grep -q "power off" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qpid" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
kill "$qpid" 2>/dev/null || true
wait "$qpid" 2>/dev/null || true
rm -f "$FIFO"

fail() {
    echo "NTFS QEMU test: $1"
    tail -60 "$LOG"
    exit 1
}
grep -q "qemu-ntfs-write-ok" "$LOG" || fail "write/read did not succeed"
[ "$(grep -c 'qemu-ntfs-write-ok' "$LOG")" -ge 2 ] ||
    fail "rename/read did not return the payload twice"
grep -q "power off" "$LOG" || fail "guest did not shut down"

python3 - "$IMG" "$P3" <<'PY'
import struct
import sys

data = open(sys.argv[1], "rb").read()
entry = 446 + 16 * 2
start = struct.unpack_from("<I", data, entry + 8)[0]
count = struct.unpack_from("<I", data, entry + 12)[0]
open(sys.argv[2], "wb").write(data[start * 512:(start + count) * 512])
PY

if ! ntfsfix -n "$P3" >build/ntfs-qemu-fsck.log 2>&1; then
    echo "NTFS QEMU test: ntfsfix failed"
    cat build/ntfs-qemu-fsck.log
    tail -40 "$LOG"
    exit 1
fi
grep -q 'processed successfully' build/ntfs-qemu-fsck.log ||
    { echo "NTFS QEMU test: ntfsfix did not report success"; exit 1; }
if ntfsls "$P3" | grep -q 'qemu-ntfs'; then
    echo "NTFS QEMU test: unlinked file still present"
    exit 1
fi

echo "NTFS QEMU write test: OK"
grep -E 'mounted hd1p3|qemu-ntfs-write-ok|unmounted|power off' "$LOG" | tail -8
