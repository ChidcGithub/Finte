# Driver model

> **Status:** Partial/implemented core — kernel device registry/manager with
> explicit MMIO/IRQ/DMA/queue/reset resource grants and a ring-3 driver host
> exist; the first isolated non-critical driver (QEMU `edu`) runs in user
> space with VT-d confinement and restart tests, and the same ring-3 driver
> host is confined by arm64 SMMUv3 on the QEMU PCIe `edu` path. Kernel-critical
> storage/console/network/input drivers remain kernel-resident; arm64 SMMU
> support covers the tested DTB and ACPI PCIe `edu` paths (multi-SMMU/wider
> geometry in code/host tests, live one-SMMU/16-bit/<4 GiB; physical hardware
> and MSI/ITS remain open).
>
> **Normative for:** where drivers run, how they receive resources, their
> lifecycle and their failure boundaries.
>
> **Related:** [Kernel boundary](../kernel/kernel-boundary.md), [Device model](device-model.md),
> [DMA model](dma-model.md), [Capability](../concepts/capability.md).

## 1. Selected direction

Finte uses a **hybrid driver model**:

- essential and selected critical drivers may run in kernel space;
- ordinary drivers should preferentially run in isolated user space;
- placement is based on boot dependency, latency/throughput requirements,
  fault containment, DMA/interrupt needs, platform support and complexity;
- “important” is not by itself a reason to keep a driver in the kernel.

Every kernel-resident driver increases the trusted computing base.

## 2. Current implementation

| Driver | Placement | Notes |
| --- | --- | --- |
| Legacy ATA PIO | Kernel | BIOS/SeaBIOS path |
| AHCI / NVMe | Kernel | q35/UEFI path, DMA command lists; optional x86 VT-d protections |
| xHCI USB | Kernel | Boot HID keyboard and USB BOT storage on x86 UEFI; optional VT-d protection |
| Virtio-mmio | Kernel | arm64 legacy/modern block enumerated from platform discovery; pass-through DMA (not behind the PCIe-only QEMU SMMU) |
| PCnet NIC | Kernel | Polled x86 PCI network driver; optional VT-d protection |
| QEMU edu test device | User space (`drvhost.elf`) | First non-critical user-space driver: explicit MMIO/IRQ/DMA/queue caps, VT-d (x86) or SMMUv3 (arm64 DTB/ACPI PCIe) window, fault/restart containment |
| Disk manager / partitions | Kernel | MBR/GPT parsing |
| lfc1 / ext4 / NTFS / FAT32 | Kernel | Filesystem implementations |
| Console / serial / GOP | Kernel | Early output and shell |
| Input (PS/2, COM1, xHCI boot HID) | Kernel | Shell input; firmware ConIn inactive |
| Firmware Block I/O | Kernel, inactive | Only if a producer sets `fw_services`; current loaders exit |

Implemented in the user-space driver stage: a kernel device registry/manager
(`src/core/device.c`) with allowlisted x86 PCI discovery (`src/arch/x86_64/device_platform.c`),
`FINTE_NODE_DEVICE`/`FINTE_NODE_DEVMGR` capabilities and explicit `MMIO`,
`IRQ`, `DMA`, `QUEUE`, `RESET`, `POWER` rights; syscalls 260-270 for
enumeration/claim/mapping/allocation/IRQ/fault-info/release/reset; VT-d device
window replacement/revocation/fault readback; and a ring-3 driver host
(`src/user/drvhost.c`) driving QEMU `edu` with restricted-rights denial,
DMA confinement, and kill/restart containment. Kernel-critical drivers remain
kernel-resident; PCI I/O-port devices, hotplug, arbitrary PCIe enumeration,
live concurrent multi-SMMU/>4 GiB validation and a user-space device-manager
service remain open. x86 VT-d confines claimed device windows; unclaimed devices keep
their bring-up placement. arm64 discovers SMMUv3 and PCIe ECAM/MMIO/ID
mappings from DTB or ACPI (MCFG/DSDT/IORT), probes up to four SMMU instances,
attaches StreamIDs to stage-2 translation domains with dynamic tables and
explicit teardown, delivers event faults through a wired SPI handler with
polling fallback, and enforces granted DMA windows for the QEMU `edu` driver
host; see [arm64-smmu.md](arm64-smmu.md).

## 3. Target placement

### Kernel-resident core drivers

Likely candidates:

- CPU and SMP management;
- interrupt-controller support;
- fundamental timer support;
- memory-management hardware support;
- minimal early console;
- other strictly necessary boot-time components.

Keep this set small and review every addition.

### Trusted performance-critical drivers

Some drivers may remain in kernel space when there is a demonstrated
performance or execution requirement. This must be an explicit exception
supported by measurements and a security review. High throughput alone does
not justify kernel placement; shared memory and batching in user space may be
sufficient.

### Isolated user-space drivers

Potential candidates:

- many USB device drivers;
- input-device drivers;
- audio drivers and services;
- ordinary network-device drivers;
- hot-pluggable or independently recoverable devices.

A user-space driver receives explicit capabilities for its MMIO, IRQ, DMA and
device resources. It must not access arbitrary physical memory or device
registers.

## 4. Resource grants

The driver model must define how a driver receives:

- MMIO regions;
- interrupt lines or vectors;
- DMA buffers;
- device queues;
- bus resources;
- power-management operations.

Each grant is validated and constrained by the kernel. DMA requires special
care because a device may access memory independently of the CPU. Plan for an
IOMMU or equivalent platform isolation mechanism where available.

## 5. Lifecycle

```text
DISCOVERED
    |
    v
PROBED
    |
    v
INITIALIZED
    |
    v
RUNNING
    |
    v
STOPPING
    |
    v
REMOVED
```

The framework should define:

- discovery and matching;
- probe and initialization;
- resource acquisition;
- start and stop;
- error reporting;
- recovery or restart;
- removal and resource release.

Kernel-space and user-space drivers may share lifecycle semantics while using
different call and IPC mechanisms.

## 6. Failure and recovery

- A user-space driver failure should not automatically crash the kernel.
- The supervising service decides whether to restart, isolate or remove the
  driver.
- Restart requires reclaiming MMIO, IRQ and DMA resources without leaking
  authority.
- A device reset may be required before re-probing.
- Kernel-resident drivers should validate hardware responses and avoid
  unbounded loops.

## 7. Invariants

1. A driver only accesses resources granted to it.
2. A user-space driver cannot access arbitrary physical memory.
3. An IRQ is acknowledged exactly once.
4. DMA buffers have a defined owner and lifetime.
5. A driver crash does not corrupt unrelated kernel state.
6. Device removal quiesces DMA and interrupts before freeing resources.
7. Driver restart does not duplicate authority.
8. Kernel-resident drivers stay small and auditable.

## 8. Current limitations

- Kernel-critical drivers remain in the kernel and no user-space device
  manager service exists yet (init delegates the manager cap to driver hosts).
- The user-space driver host runs on x86 QEMU (Q35 + Intel VT-d + QEMU edu)
  and arm64 QEMU (`-M virt,highmem=off,iommu=smmuv3` + PCIe `edu` under both
  DTB `arm64-driver-test` and AAVMF ACPI `arm64-uefi-driver-test`); PCI
  I/O-port devices need a resource grant for port ranges, hotplug/bus matching
  is absent, and live arm64 SMMU coverage is one mapped 16-bit SMMU with
  <4 GiB DMA pages plus two probed dynamic SMMUv3 instances with four wired
  IRQ lines (multi-SMMU/wider SID parsing and tables exist; MSI/ITS,
  concurrent multi-SMMU translation, >4 GiB device DMA and physical validation
  remain open; see `arm64-smmu.md`).
- IRQ grants validate/reserve the line and expose bind/ack; hardware INTx/MSI
  delivery into user-space event queues is not implemented yet (the edu driver
  uses MMIO/DMA status while acknowledging its bound IRQ).
- VT-d fault/restart coverage is on x86 QEMU; arm64 SMMUv3 fault/restart
  containment is covered by `make arm64-driver-test` (DTB) and
  `make arm64-uefi-driver-test` (ACPI) for the allowlisted QEMU PCIe edu
  device, including wired event interrupt delivery, while other arm64 devices
  remain pass-through.
- The x86 UEFI path exits firmware services; storage uses AHCI, polled NVMe
  and xHCI USB mass storage, input uses PS/2/serial or the xHCI boot keyboard.
  USB3 SuperSpeed companion descriptors and hubs remain unsupported.
- No general native USB stack beyond the xHCI boot/storage path.

## 9. Open questions

- How does the kernel device manager grow into a policy/bus-matching layer
  (ACPI/DTB, PCI bridges/SR-IOV, I/O-port BAR grants, hotplug) and possibly a
  user-space device-manager service?
- How are hardware IRQ events/MSI-X delivered into user-space event/queue
  objects (current IRQ grants cover line bind/ack ownership)?
- How is a device reset/removal coordinated with other drivers and outstanding
  DMA, beyond owner-exit revoke/free?
- How does arm64 SMMU isolation fit behind the same device-grant contract?
- What is the recovery path for the boot storage device?
- How are firmware-provided devices replaced incrementally?
- What performance measurements justify kernel placement?

## 10. Test evidence

- `make qemu-disk-test`: ATA PIO and filesystems.
- `make qemu-uefi-disk-test`: AHCI and filesystems.
- `make qemu-uefi-test`: native AHCI/serial/PS/2 after `ExitBootServices`.
- `make driver-test`: Q35 + Intel VT-d + QEMU edu, shell-less init/driver-host
  boot. Verifies `driver edu0 probe OK`, `iommu=OK`, resources granted/released,
  kill/restart recovery (`restart #1 OK`), no shell prompt.
- `make arm64-driver-test` / `make arm64-uefi-driver-test`: arm64 SMMUv3 + PCIe
  edu under DTB and AAVMF ACPI, verifying `arm64 smmu: event irq intid=106`,
  mapped DMA, unmapped fault (`0x3f000000`), release/revoke/domain teardown and
  restart re-attach.
- `make iommu-test`: VT-d mapped/unmapped DMA self-test regression.
- Host/core self-check: device registry/register/info/rights checks on x86_64
  and arm64 (9 sections / 435 checks).
