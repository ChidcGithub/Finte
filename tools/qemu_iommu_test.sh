#!/bin/bash
# Boot q35 under OVMF with an Intel VT-d IOMMU and a QEMU edu DMA device.
# The kernel gives the device a second-level page table that maps exactly two
# guest pages. A DMA to those pages must complete; a DMA to an unmapped kernel
# page must be blocked and recorded as a translation fault.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

QEMU=${QEMU:-qemu-system-x86_64}
ISO=build/finte-x86_64.iso
LOG=build/iommu-test.log
OVMF_CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
OVMF_VARS=${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}

if [ ! -f "$ISO" ]; then
    echo "iommu test: missing $ISO"
    exit 1
fi
if [ ! -f "$OVMF_CODE" ] || [ ! -f "$OVMF_VARS" ]; then
    echo "iommu test: OVMF firmware not found"
    exit 1
fi

cp "$OVMF_VARS" build/OVMF_VARS.fd
rm -f "$LOG"
(sleep 55; echo 'iommu test'; sleep 6; echo 'shutdown') |
    timeout 210 "$QEMU" -m 256M -smp 2 -machine q35 \
        -device intel-iommu,caching-mode=on -device edu \
        -drive if=pflash,format=raw,readonly=on,file="$OVMF_CODE" \
        -drive if=pflash,format=raw,file=build/OVMF_VARS.fd \
        -cdrom "$ISO" -boot d -display none -serial stdio -monitor none \
        -no-reboot >"$LOG" 2>&1 || true

if ! grep -q "iommu: allow=OK block=OK" "$LOG"; then
    echo "iommu test: mapped DMA did not complete or unmapped DMA was not blocked"
    tail -40 "$LOG"
    exit 1
fi
if ! grep -q "iommu: PASS" "$LOG"; then
    echo "iommu test: kernel did not report PASS"
    tail -40 "$LOG"
    exit 1
fi

echo "VT-d DMA isolation test: OK"
