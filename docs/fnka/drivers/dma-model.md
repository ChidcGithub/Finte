# DMA model

> **Status:** Partial/implemented core — x86 VT-d provides per-claimed-device
> DMA windows for explicit DMA/queue capability grants, and the ring-3 QEMU
> edu driver host exercises pinned user-space DMA with fault confinement and
> teardown. arm64 has SMMUv3 discovery (DTB and ACPI MCFG/DSDT/IORT),
> multi-instance ID probing, sparse two-level stream tables (8..20-bit SID),
> stage-2 translation domains with dynamic tables and explicit teardown,
> four-line event/PRI/SYNC/GERROR wired SPI discovery, shared-line/GERROR
> handling with polling fallback, and DMA-window enforcement for the QEMU
> PCIe `edu` driver path under both DTB and UEFI/ACPI; live tests cover one
> mapped 16-bit SMMU with <4 GiB DMA pages and two probed dynamic SMMUv3
> instances, while >4 GiB device DMA, concurrent multi-SMMU translation,
> MSI/ITS and physical hardware remain open. Kernel-resident AHCI still uses
> static buffers, and there is no general dynamic DMA-buffer API.
>
> **Normative for:** DMA buffer ownership, device address spaces, cache
> coherency and teardown.
>
> **Related:** [Driver model](driver-model.md), [Device model](device-model.md),
> [Memory model](../kernel/memory-model.md), [Security model](../security/security-model.md).

## 1. Current implementation

- x86_64 AHCI uses DMA command lists, FIS structures and PRDT entries with
  physical addresses.
- The AHCI driver uses static, aligned kernel buffers.
- Legacy ATA PIO uses programmed I/O, not DMA.
- x86 UEFI firmware Block I/O performed DMA inside firmware; the current
  loader exits boot services, so only native AHCI DMA remains.
- x86 VT-d (`src/arch/x86_64/iommu.c`) supports per-device second-level
  domains, window replacement (`finte_iommu_assign_window`), revoke
  (`finte_iommu_revoke_device`) and last-fault readback
  (`finte_iommu_fault_status`). The device manager claims a device behind a
  VT-d domain, maps only its granted DMA/queue pages, revokes/unmaps/frees them
  on release/owner exit and leaves all other PCI functions pass-through.
- A claimed device driver allocates pinned pages via `DEV_DMA_ALLOC` /
  `DEV_QUEUE_ALLOC`, receiving `{user_va, dma_addr, pages}`; only those pages
  are mapped into the owner address space and only those physical pages are
  present in its VT-d window. The ring-3 `drvhost` QEMU edu test drives an
  edu DMA queue->internal->DMA-page transfer, then requests DMA to an unmapped
  address and verifies a nonzero VT-d fault reason via `DEV_FAULT_INFO`.
- Kernel-resident block/network drivers still use static DMA buffers;
  `finte_iommu_protect()` remains available for selected kernel devices.
- The arm64 SMMUv3 driver (`src/platform/arm64/smmu.c`) consumes PCIe
  ECAM/MMIO and `iommu-map`/IORT mappings discovered from DTB or ACPI
  (MCFG + bounded DSDT `_CRS` scan + IORT root-complex entries across up to
  four SMMU instances), validates per-instance IDR registers, attaches a
  claimed StreamID to a stage-2 domain (39-bit IPA, 4 KiB granule,
  identity-mapped granted pages, dynamic L2/L3 tables, explicit teardown),
  programs a sparse two-level stream table for 8..20-bit SIDs, delivers
  translation-fault events through the wired SPI handler (with polling
  fallback) for `DEV_FAULT_INFO`, and revokes/frees the stream entry and
  translations on release or owner exit. `src/platform/arm64/device_platform.c`
  wires the allowlisted QEMU PCIe `edu` device to the device manager and SMMU.
  Tests cover the same path under direct DTB (`arm64-driver-test`) and
  AAVMF/ACPI UEFI (`arm64-uefi-driver-test`); see
  [arm64-smmu.md](arm64-smmu.md).
- The arm64 virtio-mmio block driver passes physical descriptor/data addresses
  to the device and polls for completion; it assumes QEMU's coherent DMA and
  is not behind the PCIe-only machine SMMU, so it has no SMMU path of its own.

On x86 QEMU and the arm64 SMMUv3/PCIe `edu` test path, the user-space driver
is confined by an IOMMU and tested for DMA fault/restart teardown. On arm64
virtio-mmio and kernel-resident pass-through devices the isolation is still
only kernel-resident trust plus the documented non-IOMMU limitation.

## 2. Why DMA is different

A device can access memory without CPU involvement. Kernel pointer validation
and page-table permissions do not, by themselves, constrain a bus-master
device. Without an IOMMU or equivalent, a malicious or buggy device can read or
write arbitrary physical memory.

DMA therefore needs:

- an explicit buffer owner;
- pinning for the duration of the transfer;
- a device-visible address;
- cache coherency rules;
- completion and error handling;
- revocation and quiescence on teardown;
- IOMMU isolation where available.

## 3. Target contract

### Buffer ownership

- A DMA buffer has one owner responsible for its lifetime.
- The owner pins the buffer before mapping it for a device.
- The buffer cannot be freed or repurposed until the transfer completes and
  the device mapping is revoked.
- Shared buffers need explicit synchronization and lifetime rules.

### Device address space

- Each device or driver receives a constrained DMA address window.
- The kernel translates CPU physical addresses to device-visible addresses.
- An IOMMU, where available, enforces the window.
- Without an IOMMU, the platform must document the reduced isolation and
  restrict DMA-capable drivers accordingly.

### Cache coherency

- x86_64: DMA is coherent with CPU caches for normal memory; the driver still
  needs ordering and completion rules.
- arm64: cache maintenance and memory barriers may be required depending on
  the device and platform. The contract must state whether the platform is
  coherent and who performs maintenance.

### Completion

- A transfer is complete only after the device reports completion and the
  driver observes the required ordering.
- Timeouts and device resets are part of the contract.
- A failed transfer must not leave a buffer pinned forever.

## 4. Invariants

1. A DMA buffer is not freed while a device can access it.
2. A device cannot access memory outside its granted window.
3. A DMA mapping is revoked before the buffer is reused.
4. Completion is observed with the required memory ordering.
5. A device reset quiesces outstanding DMA.
6. Cache maintenance follows the platform contract.
7. A user-space driver cannot create an arbitrary physical DMA mapping.
8. A failed transfer releases its pins and mappings.

## 5. Current limitations

- IOMMU enforcement coverage is x86 QEMU VT-d and the arm64 QEMU SMMUv3/PCIe
  `edu` path (DTB and UEFI/ACPI); there is no AMD-Vi support. arm64 SMMU
  support is bounded to four discovered SMMU instances (live: one mapped
  legacy SMMU or two probed dynamic SMMUs), 8..20-bit SID geometry (16-bit
  live), 39-bit IPA identity mapping with dynamic tables (live tests below
  4 GiB because QEMU `edu` has 32-bit DMA registers), 4 KiB granule, four-line
  wired SPI discovery (event/GERROR handlers, shared/combined line dispatch
  and polling fallback), and no MSI/ITS, PRI queue or non-coherent cache
  maintenance support. QEMU/virtio and other unclaimed/pass-through devices
  are outside the per-device window policy.
- Pinning is limited to the device-manager page-grant API for a claimed
  device (up to the device's `dma_max_pages`, one queue page); there is no
  general kernel/user DMA-buffer pinning or import API.
- There is no DMA-buf-like sharing between drivers and no multi-region/scatter
  gather abstraction beyond DMA + queue window mapping.
- Cache-maintenance contract is x86-coherent only; arm64 non-coherent DMA is
  not handled by a generic API.
- AHCI and other kernel drivers still use static buffers; no dynamic DMA
  allocation.
- Fault readback exposes the global last VT-d fault record (address + reason);
  there is no per-device fault queue, fault-injection API or automatic
  recovery policy beyond release/restart and page revocation. The 5-level
  translation path covers the first 1 GiB of physical address.

## 6. Open questions

- AMD-Vi support, live concurrent multi-SMMU/>4 GiB/wider-SID arm64 SMMUv3
  validation (tables and parsers exist; dual live probe is covered), MSI/ITS
  fault delivery and non-coherent cache maintenance rules; see
  [arm64-smmu.md](arm64-smmu.md).
- General buffer pinning/import/revocation API beyond the claimed-device
  DMA/queue allocation path.
- DMA-buf-like sharing between drivers; scatter/gather and iova allocation.
- Per-device fault queues, fault recovery policy and outstanding-transfer
  quiescence on reset.
- How firmware-owned DMA is quiesced before native driver takeover.

## 7. Test evidence

- `make qemu-uefi-disk-test`: AHCI DMA reads/writes in QEMU.
- `make iommu-test`: Q35 + Intel VT-d mapped DMA succeeds and unmapped kernel
  DMA is blocked/faulted (QEMU edu self-test).
- `make driver-test`: ring-3 driver claims QEMU edu with explicit
  `MMIO|IRQ|DMA|QUEUE|RESET`, completes a queue->internal->DMA-page transfer,
  triggers an unmapped-DMA VT-d fault (`driver edu0 iommu=OK`), has grants
  revoked/freed on kill and reclaims the device on restart (`restart #1 OK`).
- `make arm64-smmu-test` / `make arm64-uefi-smmu-test`: QEMU
  `virt,iommu=smmuv3` discovers SMMUv3 via DTB/ACPI IORT and validates ID
  registers (`smmu=probed`); these remain discovery/probe tests.
- `make arm64-driver-test` / `make arm64-uefi-driver-test`: QEMU
  `virt,highmem=off,gic-version=3,iommu=smmuv3 -device edu,dma_mask=0xFFFFFFFF`
  under direct DTB or AAVMF ACPI runs the ring-3 `drvhost` against PCIe
  `edu`: mapped DMA succeeds, the wired event SPI handler runs
  (`arm64 smmu: event irq intid=106`), unmapped DMA `0x3f000000` raises a
  stage-2 translation fault (`arm64 smmu: fault type=0x10 sid=0x10
  addr=0x3f000000`, `driver edu0 iommu=OK`), kill/release revokes/frees the
  domain and restart re-attaches a fresh window (`restart #1 OK`), with the
  full arm64 ABI/procs suite passing.
