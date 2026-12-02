#!/bin/bash
# Build an ESP with two signed A/B slots, corrupt slot A, and verify that the
# UEFI loader automatically falls back to slot B.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
WORK=build/update-src
ESP=build/esp-update.img
ISO=build/finte-update.iso
LOG=build/update.log
KEY=tools/update-test-key.pem

if [ ! -f "$KEY" ]; then
    echo "update test: missing $KEY"
    exit 1
fi
rm -rf "$WORK"
mkdir -p "$WORK/a" "$WORK/b"

python3 tools/mkupdate.py --kernel build/kernel64.bin \
    --ramdisk build/initrd.bin --key "$KEY" --out "$WORK/b" >/dev/null || exit 1
python3 tools/mkupdate.py --kernel build/kernel64.bin \
    --ramdisk build/initrd.bin --key "$KEY" --out "$WORK/a" >/dev/null || exit 1
python3 - "$WORK/a/KERNEL.BIN" <<'PY'
from pathlib import Path
import sys
p = bytearray(Path(sys.argv[1]).read_bytes())
p[100] ^= 0xFF
Path(sys.argv[1]).write_bytes(p)
PY
printf 'A' > "$WORK/BOOTCTL"

python3 tools/mkesp.py --out "$ESP" --size-mb 16 \
    --add EFI/BOOT/BOOTX64.EFI=build/uefi/BOOTX64.EFI \
    --add EFI/FINTE/BOOTCTL="$WORK/BOOTCTL" \
    --add EFI/FINTE/A/KERNEL.BIN="$WORK/a/KERNEL.BIN" \
    --add EFI/FINTE/A/KERNEL.SIG="$WORK/a/KERNEL.SIG" \
    --add EFI/FINTE/A/RAMDISK.BIN="$WORK/a/RAMDISK.BIN" \
    --add EFI/FINTE/A/RAMDISK.SIG="$WORK/a/RAMDISK.SIG" \
    --add EFI/FINTE/B/KERNEL.BIN="$WORK/b/KERNEL.BIN" \
    --add EFI/FINTE/B/KERNEL.SIG="$WORK/b/KERNEL.SIG" \
    --add EFI/FINTE/B/RAMDISK.BIN="$WORK/b/RAMDISK.BIN" \
    --add EFI/FINTE/B/RAMDISK.SIG="$WORK/b/RAMDISK.SIG" >/dev/null || exit 1
python3 tools/mkiso.py --arch x86_64 --bios build/finte-bios.img \
    --efi "$ESP" --out "$ISO" >/dev/null || exit 1

cp /usr/share/OVMF/OVMF_VARS_4M.fd build/OVMF_VARS.fd
rm -f "$LOG"
(sleep 45; echo 'uname'; sleep 2; echo 'shutdown') |
    timeout 210 qemu-system-x86_64 -m 256M -machine q35 \
        -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
        -drive if=pflash,format=raw,file=build/OVMF_VARS.fd \
        -cdrom "$ISO" -boot d -display none -serial stdio -monitor none \
        -no-reboot >"$LOG" 2>&1 || true

if ! grep -q "UEFI: rollback slot B" "$LOG"; then
    echo "update test: loader did not roll back to slot B"
    tail -40 "$LOG"
    exit 1
fi
if ! grep -q "UEFI: signed kernel verified" "$LOG"; then
    echo "update test: signed kernel was not verified"
    tail -40 "$LOG"
    exit 1
fi
if ! grep -q "Finte (base)" "$LOG"; then
    echo "update test: rollback kernel did not reach the shell"
    tail -40 "$LOG"
    exit 1
fi
echo "signed update / A-B rollback test: OK"
