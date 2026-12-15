# Physical-hardware validation

Finte is verified under QEMU (SeaBIOS, OVMF, AAVMF, AHCI, virtio). A physical
run needs the same on-device checks, captured from serial or the VGA console.

## Build and boot media

```sh
make images
```

Write `build/finte.img` to a USB device (the disk image boots on BIOS and UEFI
x86_64). For arm64, write `build/finte-arm64.img`; the kernel now discovers
PL011/GICv2/GICv3/timer/PSCI/SMMUv3/RAM/virtio-mmio from DTB or ACPI with
QEMU virt defaults as fallback, so physical arm64 validation is no longer
blocked on platform discovery, but real-board firmware/UART/storage coverage
and the RPi5 plan still need execution (QEMU remains the only validated arm64
platform).

For VMware, build a ready-to-open bundle:

```sh
make vmware
```

Open `build/vmware/Finte-UEFI.vmx` (UEFI ISO) or
`build/vmware/Finte-BIOS.vmx` (legacy BIOS + VMDK). Both reach the shell, and
`serial.log` beside the VMX captures the run.

## On-device run

At the `finte>` prompt:

```
hwtest
```

Expected report:

```
[hw] validation start
[hw] selfcheck=OK sections=9 checks=435 failures=0
[hw] procs=OK
[hw] user=OK
[hw] cpus=N disks=N mounts=N
[hw] PASS
```

`hwtest` runs the 435 core checks (9 sections), the four-process IPC/arena/preemption/fault
demo, and `init.elf` at ring 3. `disks`/`mounts` report the detected storage.
The shell `abi` command additionally runs the full process ABI (fd table,
demand paging, swap, fork/exec, signals, timers) but requires a second raw block
device (`hd1`) for the swap test.

## Checklist

- [ ] BIOS boot reaches the shell.
- [ ] UEFI boot reaches the shell.
- [ ] `hwtest` prints `[hw] PASS`.
- [ ] Keyboard and serial input both work.
- [ ] `disks`/`parts`/`mount` work with the machine's SATA/AHCI disk.
- [ ] On a UEFI NVMe machine, `disks` shows the namespace and `mount hd0p1 /mnt`
      reads/writes it.
- [ ] A USB keyboard types at the shell and a USB mass-storage disk appears in
      `disks` (USB2 ports; USB3 companion descriptors are not yet supported).
- [ ] `shutdown` powers the machine off.
- [ ] Capture the serial log and machine model/firmware version.

## arm64 physical validation checklist (plan; not yet executed)

QEMU validates the software paths; these items require real arm64 hardware
(initial target: UEFI/ACPI arm64 board with PL011 console and a DTB-capable
boot path; Raspberry Pi 5 bring-up needs its own firmware DTB/board notes
because its memory/UART/PSCI topology differs from QEMU virt defaults):

- [ ] Build `make images` and write `build/finte-arm64.img` to USB (or boot
      `build/finte-arm64.iso`/UEFI media); confirm firmware loads
      `EFI/FINTE/KERNEL.ELF`.
- [ ] Capture the serial log. Confirm `arm64 platform: source=dtb` or
      `source=acpi` (not `source=default`) and that model/UART/GICD/GICR/GICC/
      CPU count/timer IRQ match the board manual/firmware tables.
- [ ] Confirm `mmu: (39|48)-bit identity map enabled` and
      `mmu: identity translations ok` with the board's actual UART address.
- [ ] Confirm `arm64 timer: gic=v2` or `gic=v3` has nonzero ticks and that
      `arm64 smp:` brings up all firmware-described CPUs (verify PSCI method
      HVC vs SMC from `/psci` or ACPI FADT). If GICv3 APs fail, verify the
      GICR frame ordering vs MPIDR affinity topology.
- [ ] If the board has an SMMU, confirm `smmu=probed`. Current enforcement
      covers the allowlisted PCIe `edu` device path under DTB
      (`arm64-driver-test`) and AAVMF ACPI (`arm64-uefi-driver-test`): ACPI
      MCFG/DSDT PCIe ECAM/MMIO discovery and IORT root-complex ID mappings to
      up to four SMMU instances, sparse 8..20-bit SID stream tables, dynamic
      39-bit IPA stage-2 tables, domain teardown and wired SPI event
      interrupts (event/GERROR shared-line handling) with polling fallback.
      Live QEMU tests cover one mapped 16-bit SMMU with <4 GiB DMA pages and
      two probed dynamic SMMUv3 instances; verify the board DTB/ACPI exposes
      the required ECAM/MMIO/ID-mapping/interrupt resources and remember
      >4 GiB device DMA, concurrent multi-SMMU translation, wider SID
      hardware, MSI/ITS and other devices remain open.
- [ ] Attach block storage supported on that platform (virtio-mmio on QEMU;
      PCIe/AHCI or USB on real boards requires the corresponding driver/bus
      work) and verify `disks`/`mount`/read/write.
- [ ] Run the kernel self-check/selftest and the init/service supervisor flow;
      verify PSCI system-off/reboot behavior and watchdog/reset recovery.
- [ ] Record board model, firmware version, DTB/ACPI source, GIC version,
      CPU count, console output and any cache-maintenance/GICR/PSCI quirks in
      the results table below.

## Recorded results

| Platform | Firmware | Result | Notes |
| --- | --- | --- | --- |
| QEMU pc (SeaBIOS, AHCI) | SeaBIOS | PASS | `make qemu-test`, `make qemu-disk-test` |
| QEMU q35 (OVMF, AHCI) | OVMF | PASS | `make qemu-uefi-test`, `make qemu-uefi-disk-test` |
| QEMU q35 + NVMe (UEFI) | OVMF | PASS | `make nvme-test`: mount lfc1, read/write/sync |
| QEMU q35 + xHCI USB2 | OVMF | PASS | `make xhci-test`: USB keyboard `uname`, USB storage mount/read/write |
| QEMU virt (direct DTB, GICv2) | QEMU | PASS | `make arm64-test`: DTB discovery, GICv2 timer, 4-CPU SMP, init/procs/ABI, disks |
| QEMU virt,gic-version=3 (direct DTB) | QEMU | PASS | `make arm64-gicv3-test`: GICv3 discovery/timer/4-CPU SMP/full suite |
| QEMU virt,gic-version=3,iommu=smmuv3 (direct DTB) | QEMU | PASS | `make arm64-smmu-test`: `smmu=probed`, full GICv3/SMP/ABI/disk suite |
| QEMU virt,highmem=off,gic-version=3,iommu=smmuv3 + PCIe edu (direct DTB) | QEMU | PASS | `make arm64-driver-test`: arm64 SMMUv3 active (`irq=106`), wired event IRQ delivery, mapped DMA OK, unmapped DMA fault `0x3f000000`, domain teardown/release/revoke and restart re-attach OK, full ABI/procs PASS |
| QEMU virt (AAVMF, ACPI GICv2) | AAVMF | PASS | `make arm64-uefi-test`: ACPI MADT discovery, PMM/MMU/4-CPU/ABI |
| QEMU virt,gic-version=3,iommu=smmuv3 (AAVMF) | AAVMF | PASS | `make arm64-uefi-smmu-test`: ACPI GICv3 MADT + IORT SMMUv3 probe, full suite |
| QEMU virt,highmem=off,gic-version=3,iommu=smmuv3 + PCIe edu (AAVMF ACPI) | AAVMF | PASS | `make arm64-uefi-driver-test`: ACPI MCFG/DSDT PCIe ECAM/MMIO, IORT root-complex/event GSIV mapping, wired event IRQ, mapped DMA/fault/revoke/restart, full suite |
| VMware Workstation, 2 vCPU | VMware UEFI | PASS | `Finte-UEFI.vmx`: `[hw] PASS`, 435 checks, procs/user OK |
| Physical x86_64 | user hardware | PASS | `hwtest` passed on real hardware (user-reported) |
| Physical arm64 / Raspberry Pi 5 | | pending | Checklist above; discovery/GICv3/SMMUv3 DTB+ACPI enforcement implemented on QEMU, physical hardware not yet executed |
