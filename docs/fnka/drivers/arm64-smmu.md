# arm64 SMMUv3 implementation and plan

> **Status:** Partial/implemented core — SMMUv3 discovery from DTB and ACPI
> (IORT SMMUv3 nodes + root-complex ID mappings, MCFG ECAM and bounded DSDT
> PCIe resource templates), multi-instance ID probing, sparse two-level stream
> tables for 8..20-bit StreamIDs, stage-2 translation domains over the full
> 39-bit IPA range with dynamic L2/L3 tables and explicit teardown, wired SPI
> event/PRI/SYNC/GERROR interrupt discovery, GERROR handling, shared wired
> interrupt dispatch with polling fallback, and fail-closed device-manager
> DMA-window hooks are implemented. Both the QEMU DTB (`arm64-driver-test`) and
> AAVMF UEFI/ACPI (`arm64-uefi-driver-test`) PCIe `edu` ring-3 driver paths
> pass mapped DMA, unmapped-DMA translation fault, and revoke/re-attach across
> kill/restart; `arm64-multi-smmu-test` additionally boots two live dynamic
> SMMUv3 instances, proves both are discovered/probed with separate wired IRQ
> lines, and runs the mapped stream path on the SMMU referenced by the DTB
> `iommu-map`. MSI/ITS event delivery (QEMU's SMMUv3 model exposes wired IRQ
> outputs only), PRI queue handling, hardware DMA above 4 GiB (stage-2 tables
> support it; QEMU `edu` has 32-bit DMA registers), wider-SID hardware and
> physical hardware validation remain open.
>
> **Normative for:** the arm64 IOMMU contract, discovery data, translation
> domain behavior and DMA-window lifecycle.
>
> **Related:** [DMA model](dma-model.md), [Driver model](driver-model.md),
> [Device model](device-model.md), [arm64 port](../architecture/arm64.md),
> [Security model](../security/security-model.md).

## 1. Implemented (T5.3, SMMU enforcement and ACPI/multi-SMMU follow-up)

- **Discovery:** `src/platform/fdt.c` recognizes `arm,smmu-v3` nodes
  (base/size, phandle, up to four wired SPI lines in EVTQ/PRIQ/CMD_SYNC/GERROR
  order, and per-instance discovery bitmap) and `pci-host-ecam-generic`
  (ECAM base/size, memory `ranges` window and a bounded list of `iommu-map`
  tuples). `iommu-map` phandles are resolved to discovered SMMU indices after
  the full tree walk; mappings with unknown phandles or out-of-range/non-SMMU
  targets are dropped so affected RIDs fail closed. `src/platform/acpi.c`
  parses:
  - MCFG configuration-space allocation entries (segment 0 ECAM base/size
    and bus range, with length/entry validation);
  - IORT SMMUv3 nodes (type 4, base at offset 16, Event GSIV at offset 44,
    PRI at 48, GERROR at 52, CMD_SYNC at 56 when the node is large enough;
    short/malformed nodes leave unavailable lines as zero)
    and root-complex ID mappings (type 2, mapping count/offset, 20-byte
    input/output entries resolved by IORT node offset);
  - FADT/DSDT via the 64-bit or 32-bit DSDT pointer and a bounded AML scan
    for the `PCI0` `_CRS` buffer resource descriptors: DWord memory windows
    populate the PCIe MMIO range and QWord memory entries provide an ECAM
    fallback when MCFG is absent. No general ACPI/AML interpreter is used.
  All parsers are bounded, validate checksums/lengths, and commit atomically.
  `fplatform_info_t` holds up to four `fplatform_smmu_t` instances with
  `event_irq`, IDR probe state and up to eight
  `fplatform_pcie_iommu_map_t` entries with `smmu_index`.
- **Probe:** `src/platform/arm64/smmu.c` validates `SMMU_IDR0`, `IDR1` and
  `IDR5` at every discovered MMIO base and records per-instance
  `probed`/IDR values. Degenerate bus reads are not accepted as SMMUs.
  `device_platform.c` rejects claims when a discovered SMMU failed probe, a
  RID mapping is missing, or a mapped StreamID is outside the instance's
  `IDR1.SIDSIZE`.
- **Driver initialization:** on first DMA-window assignment for an SMMU the
  driver disables `CR0`, configures:
  - a sparse two-level stream table (`STRTAB_BASE_CFG`: 2-level format, split
    8, `LOG2SIZE = IDR1.SIDSIZE`, 8..20-bit StreamID, L1 table sized and
    aligned to `2^(SIDSIZE-8) * 8` bytes, on-demand 256-STE 16 KiB L2 tables
    aligned to 16 KiB);
  - a 16-entry command queue and 16-entry event queue (`LOG2SIZE = 4`) in
    page-allocated memory; `CR1 = 0` bring-up attributes;
  - `GBPA.ABORT` so unmatched streams abort instead of bypassing;
  - `CR0 = SMMUEN | EVENTQEN | CMDQEN` with `CR0ACK` polling;
  - wired event and GERROR interrupt registration through
    `gic_irq_register()` plus `IRQ_CTRL.EVENTQ_IRQEN|GERROR_IRQEN` when the
    discovered event/GERROR INTIDs are non-zero; a combined line registers one
    handler that drains both event records and GERROR, and a registration
    failure falls back to polling. GIC dispatch allows multiple handlers on
    one shared SPI (up to 16 handlers), and `GERROR`/`GERRORN` are polled,
    logged (`arm64 smmu: gerror=...`) and acknowledged in both interrupt and
    polling paths;
  - allocation failures during queue/stream-table setup roll back the pages
    already allocated instead of leaking them.
- **Stage-2 domains:** each StreamID gets a bounded domain with a stage-2
  root table, dynamic L2/L3 tables (per-domain caps: 512 L2 and 1024 L3
  pages), and identity IPA→PA mappings for each granted 4 KiB page. STE
  configuration:
  - `V=1`, `CONFIG=S2_TRANS (6)`;
  - `S2VMID` allocated per domain (16-bit VMIDs, unique among live domains);
  - `S2T0SZ=25` (39-bit IPA, 512 GiB range), `S2SL0=1` (start level 1),
    `S2TG=0` (4 KiB), `S2PS=4` (44-bit PA format), `S2AA64=1`, `S2R=1`
    (record faults);
  - `S2TTB` root table; stage-2 page descriptors are valid pages with
    Normal WB MemAttr, inner-shareable, AF=1 and S2AP read/write.
- **Invalidation, replacement and teardown:** STE updates are followed by
  `CFGI_STE`, `TLBI_S12_VMALL` and `CMD_SYNC` commands. Window replacement
  invalidates the STE first, frees old root/L2/L3 tables, maps only the new
  granted regions and re-attaches; revoke invalidates the STE, walks and frees
  every table page, clears fault state and releases the domain slot so a
  restart allocates a fresh VMID/domain. Per-SMMU spinlocks with IRQ masking
  serialize queue/domain operations across CPUs.
- **Fault reporting and interrupts:** event-queue records are drained either
  asynchronously by the registered wired SPI handler (first delivery logs
  `arm64 smmu: event irq intid=...`) or by polling `EVENTQ_PROD`/
  `EVENTQ_CONS` when interrupts are absent/masked. Type, StreamID and input
  address are recorded per domain and returned through `DEV_FAULT_INFO`
  (`finte_platform_device_iommu_fault`); a concise
  `arm64 smmu: fault type=... sid=... addr=...` line is printed. The GIC
  driver configures SPI Group 1 NS, edge trigger, priority, CPU affinity and
  enablement via `gic_irq_register`.
- **Device-manager integration:** `src/platform/arm64/device_platform.c`
  discovers the allowlisted QEMU PCIe `edu` device through the discovered
  ECAM (DTB or ACPI MCFG/DSDT), assigns its BAR from the PCIe memory window,
  enables memory/bus-master at claim, disables bus-master at
  release/reset, and routes `finte_platform_device_iommu_{window,revoke,fault}`
  through the SMMUv3 driver using the resolved SMMU index and StreamID. If
  firmware advertises an SMMU but probe/map resolution fails, claims fail
  closed rather than falling back to pass-through.
- **MMU/user mapping:** discovered PCIe ECAM/MMIO ranges and every discovered
  SMMU MMIO block are mapped as Device-nGnRnE in the kernel identity map; the
  arm64 identity map covers 8 GiB and PMM can manage a 4 GiB window starting
  at the discovered RAM base, so physical RAM above 4 GiB is addressable when
  firmware exposes it. User MMIO grants use `FPROC_PROT_DEVICE` (MAIR Attr1,
  non-shareable) on arm64.
- **Tests:** both `make arm64-driver-test` (DTB) and
  `make arm64-uefi-driver-test` (AAVMF ACPI) boot the dedicated driver-policy
  initrd under QEMU with
  `-M virt,highmem=off,gic-version=3,iommu=smmuv3 -device edu,dma_mask=0xFFFFFFFF`.
  They verify:
  - `arm64 platform: source=dtb|acpi ... smmu=probed` and
    `ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000`;
  - `arm64 platform: ... smmu=probed ... smmus=1/1`;
  - `arm64 smmu: active sid_bits=16 queue_log2=4 irq=106`;
  - `arm64 smmu: irq evt=106 pri=107 sync=108 gerr=109`;
  - `arm64 smmu: event irq intid=106` proving wired SPI event delivery;
  - ring-3 driver host claims `edu0`, maps MMIO, allocates DMA/queue pages,
    completes mapped DMA through the SMMU, and reports
    `arm64 smmu: fault type=0x10 sid=0x10 addr=0x3f000000` for the requested
    unmapped DMA address (`driver edu0 iommu=OK`);
  - owner kill releases/revokes the window (`resources released OK`), and a
    fresh process re-attaches a new window and passes the probe again
    (`restart #1 OK`);
  - the full arm64 core/ELF/ABI/procs suite still passes.
- **Multi-SMMU live probe test:** `make arm64-multi-smmu-test` boots QEMU
  `virt` with two dynamic `arm-smmuv3,primary-bus=pcie.0,stage=2` devices and
  the same `edu` driver-policy initrd. It verifies `smmus=2/2` (both instances
  probed), `arm64 smmu: irq evt=148 pri=149 sync=150 gerr=151`, active mapped
  stream `irq=148` with event IRQ delivery, translation fault, revoke/restart
  and the full arm64 suite. QEMU maps the `edu` RID range to one of the two
  SMMUs in its `iommu-map`, so this validates multi-instance discovery/probe
  and interrupt geometry while the second instance is probed but not attached.
  Host `platform discovery` covers synthetic two-SMMU DTB/ACPI tables, four
  interrupt-line fields, unknown-`iommu-map` phandle dropping, IORT mappings
  with skipped `id_minus1=0xffffffff` entries and unknown output references,
  MCFG/DSDT resource parsing, malformed-table rejection without snapshot
  mutation, and stream-table geometry helpers (8-bit → 1 L1 entry,
  16-bit → 256 L1 entries, 20-bit → 4096 L1 entries, bounds rejection).

## 2. Bounds and current limitations

- Up to four discovered SMMUv3 instances are supported and probed; live QEMU
  tests exercise one legacy machine SMMU or two dynamic SMMUv3 devices (both
  probed, with one attached device stream through the DTB `iommu-map`).
  Concurrent active translation domains on two separate live SMMUs still need
  a QEMU configuration with per-root-complex device mapping or hardware.
- StreamID width is 8..20 bits with fixed split 8 and up to four domains per
  SMMU; QEMU `arm64-smmuv3` reports SIDSIZE 16, so widths above 16 are
  implemented from IDR1 geometry and host-tested but need hardware validation.
  Each domain has bounded dynamic L2/L3 pools (512/1024 table pages).
- Stage-2 supports the full 39-bit IPA range and up to 44-bit output address
  format, with identity IPA→PA mappings. The kernel identity map covers 8 GiB
  and PMM includes high RAM inside its 4 GiB window, but the tested QEMU
  `edu` DMA path stays below 4 GiB because QEMU `edu` exposes 32-bit DMA
  registers and device DMA grants remain low pages; actual >4 GiB device DMA
  validation remains open.
- Event delivery discovers up to four wired SPI lines per SMMU (EVTQ, PRIQ,
  CMD_SYNC, GERROR) via DTB/ACPI and registers event plus GERROR handlers;
  combined event/GERROR lines share one handler and the GIC dispatches
  multiple handlers on a shared INTID (up to 16 wired handlers). PRI queue
  events and CMD_SYNC interrupt delivery are not implemented (PRIQ_IRQEN is
  not enabled), and `DEV_IRQ_BIND` integration remains open. MSI/ITS event
  delivery is not implemented; QEMU's SMMUv3 model exposes wired IRQ outputs
  only and does not implement MSI signaling, so live MSI/ITS validation needs
  hardware or a different model. No interrupts or a registration failure
  falls back to polling.
- Table/queue memory accesses use simple non-cacheable `CR1 = 0` bring-up
  attributes; cache coherency relies on SMMU `COHACC`/coherent DMA, and
  non-coherent hardware cache maintenance is not implemented.
- ACPI discovery extracts ECAM from MCFG and the PCIe MMIO window from
  bounded DSDT resource templates; it is not a general AML interpreter and
  does not bind arbitrary device `_DSM`/`_PRT`/power resources or support
  multiple PCI segments/ECAM windows beyond segment 0.
- Only the allowlisted QEMU `edu` device is enumerated; other PCIe devices,
  hotplug/bus matching, a user-space device-manager service, non-coherent
  hardware and physical arm64 validation (including a Raspberry Pi 5 plan)
  remain open. QEMU `edu` defaults to a 28-bit DMA mask; tests explicitly use
  `dma_mask=0xFFFFFFFF`, and the driver host still rejects DMA addresses
  above 4 GiB.

## 3. Target/next steps

1. Validate wider SID (17..20 bit), concurrent active translation on multiple
   SMMU instances and per-SMMU fault isolation on hardware or a QEMU topology
   with separate mapped root complexes.
2. Add >4 GiB device DMA coverage (64-bit PCIe device or IOMMU translation
   test) and non-coherent table/queue cache maintenance policy.
3. Add MSI/ITS event delivery (hardware or a QEMU model with SMMU MSI), PRI
   queue drain/response and CMD_SYNC interrupt handling, and integrate fault
   events with `DEV_IRQ_BIND`.
4. Validate on physical arm64 hardware (stream IDs, coherency, SMMU firmware
   configuration, ACPI MCFG/DSDT geometry) per
   `docs/hardware-validation.md`.
5. Extend the ring-3 driver framework beyond the allowlisted QEMU edu test
   device once PCIe enumeration and more drivers exist.

## 4. Security invariants

1. A DMA-capable claimed device cannot access memory outside its granted
   domain window (QEMU `arm64-driver-test` and `arm64-uefi-driver-test` prove
   mapped transfer and unmapped-DMA translation fault).
2. A stream-table entry or translation is revoked and its page tables are
   freed before granted pages are freed or reused; restart requires a fresh
   claim/attach (`restart #1 OK`).
3. An SMMU-advertised device with failed probe, missing ID mapping or
   out-of-range StreamID fails closed rather than using pass-through.
4. Fault/event and command queue storage is kernel-owned, bounded and
   serialized; the fault path does not allocate memory.
5. Discovery uses bounded DT/ACPI parsing; MMIO ranges are mapped
   Device-nGnRnE before access.
