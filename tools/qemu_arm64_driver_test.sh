#!/bin/bash
# Boot the arm64 kernel under QEMU virt with the machine SMMUv3 + QEMU edu and
# run the dedicated ring-3 driver-host initrd. Verifies SMMUv3 stages a
# stream table, allows mapped DMA, faults an unmapped DMA address through the
# event queue, and revokes/re-attaches the stream across driver kill/restart.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

QEMU=${QEMU_ARM64:-qemu-system-aarch64}
MACHINE=${QEMU_ARM64_MACHINE:-virt,highmem=off,gic-version=3,iommu=smmuv3}
EXTRA_ARGS=${QEMU_ARM64_EXTRA_ARGS:-}
LOG=${QEMU_ARM64_LOG:-build/arm64-driver.log}
SMMU_IRQ=${EXPECT_SMMU_IRQ:-106}
SMMUS=${EXPECT_SMMUS:-1/1}
SMMU_IRQLINE=${EXPECT_SMMU_IRQLINE:-}
rm -f "$LOG"
timeout 90 "$QEMU" -M "$MACHINE" \
    -cpu cortex-a57 -m 256M -smp 4 \
    -nographic -monitor none -no-reboot -snapshot \
    $EXTRA_ARGS \
    -device edu,dma_mask=0xFFFFFFFF \
    -drive if=none,id=hd1,format=raw,file=build/swap.img \
    -device virtio-blk-device,drive=hd1 \
    -drive if=none,id=hd0,format=raw,file=build/disk-test.img \
    -device virtio-blk-device,drive=hd0 \
    -kernel build/finte-arm64-driver.elf > "$LOG" 2>&1 || true

ok=1
for pat in \
    'arm64 platform: source=dtb' \
    'smmu=probed' \
    "smmus=${SMMUS} " \
    "arm64 smmu: active sid_bits=16 queue_log2=4 irq=${SMMU_IRQ}" \
    "arm64 smmu: event irq intid=${SMMU_IRQ}" \
    'arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000' \
    'arm64 self-check: PASS' \
    '\[init\] policy mode=selftest services=3' \
    '\[init\] driver edu0 probe OK' \
    '\[init\] driver edu0 iommu=OK' \
    '\[init\] driver edu0 resources granted OK' \
    '\[init\] driver edu0 resources released OK' \
    '\[init\] driver edu0 restart #1 OK' \
    '\[init\] stopped services OK' \
    '\[init\] PASS' \
    'arm64 user: init.elf PASS' \
    'arm64 procs: PASS' \
    'arm64 abi: PASS'; do
    if ! grep -Eq "$pat" "$LOG"; then
        echo "missing ($pat)"
        ok=0
    fi
done
if [ -n "$SMMU_IRQLINE" ] && ! grep -Fq "$SMMU_IRQLINE" "$LOG"; then
    echo "missing ($SMMU_IRQLINE)"
    ok=0
fi
if grep -q "Finte shell" "$LOG" || grep -q "finte>" "$LOG"; then
    echo "kernel shell appeared during arm64 driver boot"
    ok=0
fi
if [ "$ok" -eq 1 ]; then
    echo "arm64 SMMUv3 driver host test: OK"
    grep -aE 'arm64 platform:|arm64 smmu:|\[init\]' "$LOG" | head -40
    exit 0
fi
echo "arm64 SMMUv3 driver host test: FAILED"
tail -140 "$LOG" | tr -d '\000' | sed 's/\x1b\[[0-9;]*m//g'
exit 1
