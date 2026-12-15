#!/bin/bash
# Boot q35 under OVMF with Intel VT-d + QEMU edu and the dedicated driver-host
# initrd. Init starts the ring-3 driver host, which claims the device with
# explicit MMIO/IRQ/DMA/queue caps, validates DMA confinement via the IOMMU,
# is killed/restarted by init, and verifies grant release/reclaim.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
QEMU=${QEMU:-qemu-system-x86_64}
ISO=build/finte-driver.iso
LOG=build/driver-test.log
OVMF_CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
OVMF_VARS=${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}
if [ ! -f "$ISO" ]; then
    echo "driver test: missing $ISO"
    exit 1
fi
if [ ! -f "$OVMF_CODE" ] || [ ! -f "$OVMF_VARS" ]; then
    echo "driver test: OVMF firmware not found"
    exit 1
fi
cp "$OVMF_VARS" build/OVMF_DRIVER_VARS.fd
rm -f "$LOG"
timeout 90 "$QEMU" -m 256M -smp 2 -machine q35 \
    -device intel-iommu,caching-mode=on -device edu \
    -drive if=pflash,format=raw,readonly=on,file="$OVMF_CODE" \
    -drive if=pflash,format=raw,file=build/OVMF_DRIVER_VARS.fd \
    -cdrom "$ISO" -boot d -display none -serial stdio -monitor none \
    -no-reboot < /dev/null > "$LOG" 2>&1 || true

ok=1
for pat in \
    '\[boot\] starting user-space init \(no kernel shell\)' \
    '\[init\] policy mode=selftest services=3' \
    '\[init\] driver edu0 probe OK' \
    '\[init\] driver edu0 iommu=OK' \
    '\[init\] driver edu0 resources granted OK' \
    '\[init\] driver edu0 resources released OK' \
    '\[init\] driver edu0 restart #1 OK' \
    '\[init\] stopped services OK' \
    '\[init\] PASS' \
    '\[boot\] init SUCCESS'; do
    if ! grep -Eq "$pat" "$LOG"; then
        echo "missing: $pat"
        ok=0
    fi
done
if grep -q "Finte shell" "$LOG" || grep -q "finte>" "$LOG"; then
    echo "kernel shell appeared during driver boot"
    ok=0
fi
if [ "$ok" -eq 1 ]; then
    echo "user-space driver host/VT-d test: OK"
    grep -aE "\[boot\]|\[init\]" "$LOG"
    exit 0
fi
echo "user-space driver host/VT-d test: FAILED"
tail -120 "$LOG" | tr -d '\000' | sed 's/\x1b\[[0-9;]*m//g'
exit 1
