# arm64 SMMUv3 implementation and plan

> **Status:** Partial/implemented core — SMMUv3 discovery (DTB
> `arm,smmu-v3`, ACPI IORT SMMUv3 node), ID-register probing, command/event
> queues, a two-level stream table, stage-2 translation domains (39-bit IPA,
> 4 KiB granule, identity-mapped granted pages), and device-manager DMA-window
> hooks are implemented. The QEMU `virt,highmem=off,iommu=smmuv3` + PCIe
> `edu` ring-3 driver test passes mapped DMA, unmapped-DMA translation fault
> readback and revoke/re-attach across kill/restart. ACPI MCFG/DSDT PCIe
> discovery, multiple SMMUs, >4 GiB windows, wired/MSI event delivery and
> physical hardware validation remain open.
>
> **Normative for:** the arm64 IOMMU contract, discovery data, translation
> domain behavior and DMA-window lifecycle.
>
> **Related:** [DMA model](dma-model.md), [Driver model](driver-model.md),
> [Device model](device-model.md), [arm64 port](../architecture/arm64.md),
> [Security model](../security/security-model.md).

## 1. Implemented (T5.3 + SMMU enforcement follow-up)

- **Discovery:** `src/platform/fdt.c` recognizes `arm,smmu-v3` (base/size,
>   phandle) and `pci-host-ecam-generic` (ECAM base/size, memory `ranges`
>   window, `iommu-map` input/output/length/phandle), and validates that the
>   PCIe `iommu-map` points at the discovered SMMU phandle. `src/platform/acpi.c`
>   validates the ACPI IORT table and walks bounded nodes for SMMUv3 nodes
>   (type 4, base at node offset 16). An IORT without an SMMUv3 node does not
>   claim an SMMU.
- **Probe:** `src/platform/arm64/smmu.c` validates `SMMU_IDR0`, `IDR1` and
>   `IDR5` at the discovered MMIO base and records `smmu_probed`/IDR values in
>   `fplatform_info_t`.
- **Driver initialization:** on first DMA-window assignment the driver
  disables `CR0`, configures:
  - a two-level stream table (`STRTAB_BASE_CFG`: 2-level format, split 8,
    `LOG2SIZE = IDR1.SIDSIZE`, 16-bit StreamID, 256-entry L1 table and
    256-STE 16 KiB L2 tables allocated on demand with 16 KiB alignment);
  - a 16-entry command queue and 16-entry event queue (`LOG2SIZE = 4`) in
    page-allocated memory; `CR1 = 0` bring-up attributes, interrupts masked;
  - `GBPA.ABORT` so unmatched streams abort instead of bypassing;
  - `CR0 = SMMUEN | EVENTQEN | CMDQEN` with `CR0ACK` polling.
- **Stage-2 domains:** each StreamID gets a bounded domain with a stage-2
  root table, L2/L3 tables allocated on demand, and identity IPA→PA mappings
  for each granted 4 KiB page. STE configuration:
  - `V=1`, `CONFIG=S2_TRANS (6)`;
  - `S2VMID` allocated per domain;
  - `S2T0SZ=25` (39-bit IPA), `S2SL0=1` (start level 1), `S2TG=0` (4 KiB),
    `S2PS=4` (44-bit PA), `S2AA64=1`, `S2R=1` (record faults);
  - `S2TTB` root table; stage-2 page descriptors are valid pages with
    Normal WB MemAttr, inner-shareable, AF=1 and S2AP read/write.
- **Invalidation/attachment:** STE updates are followed by `CFGI_STE`,
  `TLBI_S12_VMALL` and `CMD_SYNC` commands. Window replacement clears all
  tables and re-maps only the newly granted regions; revoke clears the tables,
  writes an invalid STE (`V=0`) and invalidates.
- **Fault reporting:** event-queue records are drained by polling
  `EVENTQ_PROD`/`EVENTQ_CONS` (no wired interrupt dependency). Type, StreamID
  and input address are recorded per domain and returned through
  `DEV_FAULT_INFO` (`finte_platform_device_iommu_fault`); a concise
  `arm64 smmu: fault type=... sid=... addr=...` line is printed.
- **Device-manager integration:** `src/platform/arm64/device_platform.c`
  discovers the allowlisted QEMU PCIe `edu` device through ECAM, assigns its
  BAR from the DTB PCIe memory window, enables memory/bus-master at claim,
  disables bus-master at release/reset, and routes
  `finte_platform_device_iommu_{window,revoke,fault}` through the SMMUv3
  driver using the `iommu-map` StreamID. If firmware advertises an SMMU but
  probe/map resolution fails, claims fail closed rather than falling back to
  pass-through.
- **MMU/user mapping:** discovered PCIe ECAM/MMIO ranges are mapped as
  Device-nGnRnE in the kernel identity map; user MMIO grants use
  `FPROC_PROT_DEVICE` (MAIR Attr1, non-shareable) on arm64.
- **Tests:** `make arm64-driver-test` boots the dedicated driver-policy initrd
  under `qemu-system-aarch64 -M virt,highmem=off,gic-version=3,iommu=smmuv3
  -device edu,dma_mask=0xFFFFFFFF`. It verifies:
  - `arm64 platform: source=dtb ... smmu=probed`;
  - `arm64 smmu: active sid_bits=16 queue_log2=4`;
  - ring-3 driver host claims `edu0`, maps MMIO, allocates DMA/queue pages,
    completes mapped DMA through the SMMU, and reports
    `arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000` for the requested
    unmapped DMA address (`driver edu0 iommu=OK`);
  - owner kill releases/revokes the window (`resources released OK`), and a
    fresh process re-attaches a new window and passes the probe again
    (`restart #1 OK`);
  - the full arm64 core/ELF/ABI/procs suite still passes.

## 2. Bounds and current limitations

- Single discovered SMMUv3 block; multiple SMMUs and IORT multi-node stream
  topology are not supported yet.
- StreamID width is bounded to 16 bits with split 8 and up to four domains;
  IPA identity window is bounded to 4 GiB (39-bit IPA, PA<4 GiB), and each
  domain has bounded L2/L3 table pools (4 L2, 16 L3 tables) with no dynamic
  domain teardown/free beyond table clearing/reuse.
- PCIe ECAM/MMIO/`iommu-map` discovery is implemented for DTB
  (`pci-host-ecam-generic`). ACPI MCFG/DSDT PCIe resource discovery and IORT
  PCI root-complex/ID-mapping parsing are still future work; the UEFI test
  proves ACPI IORT SMMU discovery/probe only.
- Event/command queues are polled synchronously with interrupts masked;
  wired event/error interrupts and MSI/ITS delivery are not implemented.
- Table/queue memory accesses use simple non-cacheable `CR1 = 0` bring-up
  attributes; cache coherency relies on SMMU `COHACC`/coherent DMA, and
  non-coherent hardware cache maintenance is not implemented.
- QEMU `edu` defaults to a 28-bit DMA mask; the test explicitly uses
  `dma_mask=0xFFFFFFFF`, and the driver host still requires DMA addresses
  below 4 GiB. Other PCIe devices, ACPI DSDT binding, user-space devmgr
  service and physical arm64 validation (including a Raspberry Pi 5 plan)
  remain open.

## 3. Target/next steps

1. Parse ACPI MCFG + IORT ID mappings/root complexes (and DSDT/PCIe memory
   windows or platform PCIe defaults) so UEFI/ACPI platforms get the same
   PCIe/SMMU path without DTB.
2. Generalize stream-table/domain management to multiple SMMUs, >4 GiB IPA
   windows, wider SID sizes, and explicit domain destruction.
3. Add wired SPI/ITS event-queue fault delivery and asynchronous fault
   handling instead of polling; integrate with `DEV_IRQ_BIND`.
4. Validate on physical arm64 hardware (stream IDs, coherency, SMMU firmware
   configuration) per `docs/hardware-validation.md`.
5. Extend the ring-3 driver framework beyond the allowlisted QEMU edu test
   device once PCIe enumeration and more drivers exist.

## 4. Security invariants

1. A DMA-capable claimed device cannot access memory outside its granted
   domain window (QEMU `arm64-driver-test` proves mapped transfer and
   unmapped-DMA translation fault).
2. A stream-table entry or translation is revoked before granted pages are
   freed or reused; restart requires a fresh claim/attach (`restart #1 OK`).
3. An SMMU-advertised device with failed probe or unresolved StreamID mapping
   fails closed rather than using pass-through.
4. Fault/event and command queue storage is kernel-owned, bounded and polled
   without allocating in the fault path.
5. Discovery uses bounded DT/ACPI parsing; MMIO ranges are mapped
   Device-nGnRnE before access.
