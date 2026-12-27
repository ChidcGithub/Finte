#!/bin/bash
# Boot the arm64 kernel with GICv3 / SMMUv3 platform discovery and verify
# DTB-derived platform data, timer IRQs, SMP, userland, ABI and disks.
# Usage: qemu_arm64_platform_test.sh gicv3|smmu
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

QEMU=${QEMU_ARM64:-qemu-system-aarch64}
mode=${1:-gicv3}
case "$mode" in
    gicv3)
        machine="virt,gic-version=3"
        log=build/arm64-gicv3.log
        expect_smmu="absent"
        ;;
    smmu)
        machine="virt,gic-version=3,iommu=smmuv3"
        log=build/arm64-gicv3-smmu.log
        expect_smmu="probed"
        ;;
    *)
        echo "usage: $0 gicv3|smmu"
        exit 2
        ;;
esac

rm -f "$log"
timeout 60 "$QEMU" -M "$machine" -cpu cortex-a57 -m 256M -smp 4 \
    -nographic -monitor none -no-reboot -snapshot \
    -drive if=none,id=hd1,format=raw,file=build/swap.img \
    -device virtio-blk-device,drive=hd1 \
    -drive if=none,id=hd0,format=raw,file=build/disk-test.img \
    -device virtio-blk-device,drive=hd0 \
    -kernel build/finte-arm64.elf > "$log" 2>&1 || true

ok=1
for pat in \
    'arm64 self-check: PASS' \
    'mmu: identity translations ok' \
    'arm64 smp: 3 application processor(s) online, 4 cpu(s) total' \
    'arm64 smp: hits=2/2/2/2' \
    'arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK' \
    'arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192' \
    'arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288' \
    'lockdep=OK status=OK' \
    '[post] lockdep: locks=' \
    'violations=0 self-test=OK' \
    'arm64 disk: 2 block device(s)' \
    'arm64 disk: hd0p1 lfc1 label=FINTE_LFC1' \
    'arm64 user: init.elf PASS' \
    'arm64 procs: PASS' \
    'arm64 abi: PASS' \
    'arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported guard=OK' \
    'procs] ipc=OK isolation=OK shm=OK arena=OK time=OK preempt=OK fault=OK' \
    'abi] space=OK user=OK conform=OK finter=OK thread=OK fresco=OK fork=OK wait=OK cow=OK filemap=OK exec=OK signal=OK sigset=OK job=OK pgroup=OK alarm=OK cputime=OK fdtab=OK vm=OK cap=OK service=OK bad=OK dyn=OK libc=OK churn=OK blocked=OK' \
    '[conform] edges=OK' \
    '[conform] matrix=101 arch=arm64 OK'; do
    if ! grep -Fq "$pat" "$log"; then
        echo "missing ($mode): $pat"
        ok=0
    fi
done
if ! grep -Eq 'arm64 platform: source=dtb .* gic=v3 cpus=4 timer_irq=30 uart=0x[1-9a-f].* gicd=0x[1-9a-f].* gicr=0x[1-9a-f].* smmu='"$expect_smmu"' psci=hvc virtio=32' "$log"; then
    echo "missing ($mode): DTB platform discovery (gic=v3 smmu=$expect_smmu)"
    ok=0
fi
if ! grep -Eq 'arm64 timer: gic=v3 ticks=[1-9]' "$log"; then
    echo "missing ($mode): GICv3 timer ticks"
    ok=0
fi

if [ "$ok" -eq 1 ]; then
    echo "arm64 platform test ($mode): OK"
    grep -E 'arm64 platform:|arm64 timer:' "$log" | head -4
    exit 0
fi
echo "arm64 platform test ($mode): FAILED"
tail -100 "$log"
exit 1
