#!/bin/bash
# Boot the arm64 UEFI ISO under AAVMF and verify MMU/PMM/GIC/timer/SMP.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

QEMU=${QEMU_ARM64:-qemu-system-aarch64}
MACHINE=${QEMU_ARM64_MACHINE:-virt}
EXPECT_SMMU=${EXPECT_SMMU:-absent}
EXPECT_GIC=${EXPECT_GIC:-v2}
EXPECT_DRIVER=${EXPECT_DRIVER:-0}
ISO=${QEMU_ARM64_ISO:-build/finte-arm64.iso}
EXTRA_ARGS=${QEMU_ARM64_EXTRA_ARGS:-}
CODE=${AAVMF_CODE:-/usr/share/AAVMF/AAVMF_CODE.fd}
VARS_SRC=${AAVMF_VARS:-/usr/share/AAVMF/AAVMF_VARS.fd}
if [ ! -f "$CODE" ] || [ ! -f "$VARS_SRC" ]; then
    echo "arm64 UEFI test: SKIPPED (AAVMF firmware not found)"
    exit 0
fi

cp "$VARS_SRC" build/AAVMF_VARS_TEST.fd
LOG=${QEMU_ARM64_UEFI_LOG:-build/arm64-uefi.log}
rm -f "$LOG"
timeout 60 "$QEMU" -M "$MACHINE" -cpu cortex-a57 -m 512M -smp 4 \
    -nographic -monitor none -no-reboot -snapshot \
    -drive if=pflash,format=raw,unit=0,file="$CODE",readonly=on \
    -drive if=pflash,format=raw,unit=1,file=build/AAVMF_VARS_TEST.fd \
    $EXTRA_ARGS \
    -drive if=none,id=hd1,format=raw,file=build/swap.img \
    -device virtio-blk-device,drive=hd1 \
    -drive if=none,id=hd0,format=raw,file=build/disk-test.img \
    -device virtio-blk-device,drive=hd0 \
    -cdrom "$ISO" > "$LOG" 2>&1 || true

ok=1
for pat in \
    'arm64 self-check: PASS' \
    'boot: protocol v1' \
    'pmm: usable=' \
    'mmu: identity translations ok' \
    'arm64 platform: source=acpi' \
    'arm64 smp: 3 application processor(s) online, 4 cpu(s) total' \
    'arm64 smp: hits=2/2/2/2' \
    'arm64 user: init.elf PASS' \
    'arm64 procs: PASS' \
    'arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported guard=OK' \
    'arm64 abi: PASS'; do
    if ! grep -q "$pat" "$LOG"; then
        echo "missing: $pat"
        ok=0
    fi
done
if [ "$EXPECT_DRIVER" = "1" ]; then
    for pat in \
        '\[init\] policy mode=selftest services=3' \
        'arm64 smmu: active sid_bits=16 queue_log2=4 irq=106' \
        'arm64 smmu: event irq intid=106' \
        'arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000' \
        '\[init\] driver edu0 probe OK' \
        '\[init\] driver edu0 iommu=OK' \
        '\[init\] driver edu0 resources granted OK' \
        '\[init\] driver edu0 resources released OK' \
        '\[init\] driver edu0 restart #1 OK' \
        '\[init\] stopped services OK' \
        '\[init\] PASS'; do
        if ! grep -Eq "$pat" "$LOG"; then
            echo "missing (driver): $pat"
            ok=0
        fi
    done
fi
if [ "$EXPECT_DRIVER" = "1" ] && \
   ! grep -Eq 'arm64 platform: source=acpi .* ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000' "$LOG"; then
    echo "missing: ACPI MCFG/DSDT PCIe discovery (ECAM + MMIO window)"
    ok=0
fi
if ! grep -Eq 'arm64 platform: source=acpi .* gic='"$EXPECT_GIC"' cpus=4 timer_irq=[0-9]+ uart=0x[1-9a-f].* gicd=0x[1-9a-f].* gicr=0x[0-9a-f]+ smmu='"$EXPECT_SMMU"' psci=hvc virtio=32' "$LOG"; then
    echo "missing: ACPI platform discovery (gic=$EXPECT_GIC smmu=$EXPECT_SMMU)"
    ok=0
fi
if ! grep -Eq 'mmu: (39|48)-bit identity map enabled' "$LOG"; then
    echo "missing: MMU identity map"
    ok=0
fi
if ! grep -Eq 'arm64 timer: gic='"$EXPECT_GIC"' ticks=[1-9]' "$LOG"; then
    echo "missing: nonzero timer ticks (gic=$EXPECT_GIC)"
    ok=0
fi
if ! grep -Fq 'procs] ipc=OK isolation=OK shm=OK arena=OK time=OK preempt=OK fault=OK' "$LOG"; then
    echo "missing: full procs demo"
    ok=0
fi
if ! grep -Fq 'abi] space=OK user=OK conform=OK finter=OK thread=OK fresco=OK fork=OK wait=OK cow=OK filemap=OK exec=OK signal=OK sigset=OK job=OK pgroup=OK alarm=OK cputime=OK fdtab=OK vm=OK cap=OK service=OK bad=OK dyn=OK libc=OK churn=OK blocked=OK' "$LOG"; then
    echo "missing: full process ABI suite"
    ok=0
fi
if ! grep -Fq '[libc] stream round trip=OK' "$LOG"; then
    echo "missing: stdio disk round trip"
    ok=0
fi
if ! grep -Fq '[fdtab] pipe=OK' "$LOG"; then
    echo "missing: event-driven pipe wait test"
    ok=0
fi
if ! grep -Fq '[fdtab] elf=OK' "$LOG"; then
    echo "missing: malformed ELF rejection test"
    ok=0
fi
if ! grep -Fq '[conform] edges=OK' "$LOG"; then
    echo "missing: native syscall semantic edge probes"
    ok=0
fi
if ! grep -Fq '[conform] matrix=101 arch=arm64 OK' "$LOG"; then
    echo "missing: native per-syscall conformance matrix"
    ok=0
fi
if ! grep -Eq 'arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=[2-9] lockdep=OK status=OK' "$LOG"; then
    echo "missing: arm64 SMP stress/lockdep stage"
    ok=0
fi
if ! grep -Eq 'arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=[2-9] lockdep=OK status=OK' "$LOG"; then
    echo "missing: arm64 sustained SMP stress stage"
    ok=0
fi
if ! grep -Eq '\[post\] lockdep: locks=[1-9][0-9]* acquired=[1-9][0-9]* violations=0 self-test=OK' "$LOG"; then
    echo "missing: lockdep self-check"
    ok=0
fi

if [ "$ok" -eq 1 ]; then
    echo "arm64 UEFI test: OK"
    grep -E 'mmu:|pmm:|protocol|timer:|smp:|self-check' "$LOG" | tail -10
    exit 0
fi
echo "arm64 UEFI test: FAILED"
tail -100 "$LOG"
exit 1
