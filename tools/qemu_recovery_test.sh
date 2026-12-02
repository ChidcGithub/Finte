#!/bin/bash
# Build an ESP with no primary kernel and a valid KERNEL.BAK, then verify the
# UEFI loader verifies the checksum and boots the recovery kernel.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

ESP=build/esp-recovery.img
ISO=build/finte-recovery.iso
LOG=build/recovery.log

python3 tools/mkesp.py --out "$ESP" --size-mb 16 \
    --add EFI/BOOT/BOOTX64.EFI=build/uefi/BOOTX64.EFI \
    --add EFI/FINTE/KERNEL.BAK=build/kernel64.bin \
    --add EFI/FINTE/RAMDISK.BAK=build/initrd.bin >/dev/null || exit 1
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

if ! grep -q "UEFI: recovery kernel" "$LOG"; then
    echo "recovery test: loader did not select the backup kernel"
    tail -30 "$LOG"
    exit 1
fi
if ! grep -q "Finte (base) 0.0.2" "$LOG"; then
    echo "recovery test: recovery kernel did not reach the shell"
    tail -30 "$LOG"
    exit 1
fi
echo "UEFI recovery test: OK"
