# arm64 SMMUv3 plan and current implementation

> **Status:** Partial — SMMUv3 discovery (DTB `arm,smmu-v3` and ACPI IORT
> SMMUv3 nodes) and early ID-register probing are implemented and covered by
> QEMU tests; stream-table/stage-2 translation, event/command queues,
> device attachment and DMA enforcement are **not** implemented yet.
>
> **Normative for:** the target arm64 IOMMU contract and the boundary between
> discovery, device grants and DMA isolation.
>
> **Related:** [DMA model](dma-model.md), [Driver model](driver-model.md),
> [Device model](device-model.md), [arm64 port](../architecture/arm64.md),
> [Security model](../security/security-model.md).

## 1. What exists now (T5.3)

- **Discovery:** `src/platform/fdt.c` recognizes `arm,smmu-v3`, reads its
  first `reg` entry into `smmu_base`/`smmu_size`, and records
  `FPLATFORM_SMMU_DTB`. `src/platform/acpi.c` parses the ACPI IORT table,
  walking its bounded node array for SMMUv3 nodes (type 4, base at node
  offset 16) and records `FPLATFORM_SMMU_IORT`. An IORT without an SMMUv3 node
  (the default QEMU `virt` configuration) does **not** report an SMMU.
- **Probe:** `src/platform/arm64/smmu.c` validates `SMMU_IDR0`, `IDR1` and
  `IDR5` at the discovered MMIO base and marks `smmu_probed` only for a
  non-degenerate ID block (not 0 / all-ones). The platform snapshot carries
  `smmu_base`, `smmu_size`, `smmu_idr0/1/5` and discovery source bits.
- **MMU:** the early identity map treats discovered SMMU MMIO blocks as
  Device-nGnRnE so the probe and a future driver can access the registers.
- **Tests:** `make arm64-smmu-test` boots direct DTB on
  `qemu-system-aarch64 -M virt,gic-version=3,iommu=smmuv3` and checks
  `source=dtb ... smmu=probed`; `make arm64-uefi-smmu-test` boots AAVMF on the
  same machine and checks `source=acpi ... smmu=probed` through IORT.
- **No enforcement:** the probe does not program `CR0`/`CR1`, stream tables,
  command/event queues or stage-2 page tables. arm64 DMA remains pass-through
  and kernel-trusted. The QEMU `virt` machine-wide SMMU sits on the PCIe
  topology, while the current arm64 block driver is polled virtio-mmio (not
  behind that SMMU), so there is no arm64 DMA-confinement test yet.

## 2. Target contract

Before arm64 gains isolated user-space DMA drivers, the SMMUv3 driver must
provide the same authority shape as x86 VT-d:

1. **Device stream identity.** Obtain each device's stream ID from firmware
   topology (DTB `iommus`/`#iommu-cells` phandles and PCIe RID mapping, or
   ACPI IORT root-complex/device ID mappings). Refuse DMA grants when a claimed
   device's stream ID cannot be resolved unambiguously.
2. **Per-claim translation domain.** A claimed device receives a stage-2
   translation domain (4 KiB/2 MiB page tables, input addresses bounded by the
   IDR5 OAS/GRAN fields) containing only the physical pages granted through
   `DEV_DMA_ALLOC`/`DEV_QUEUE_ALLOC`.
3. **Stream table attachment.** Build the linear/two-level stream table using
   the IDR1 SID width, install the device's stream-table entry, issue
   `CFGI_S2`/`TLBI` and wait for `CR0ACK`/`STATUSR` acknowledgements before
   enabling the device's DMA path.
4. **Faults and teardown.** Enable event queue/event interrupts (GIC SPI from
   DTB/IORT). Record event records (stream ID, input address, reason) for
   `DEV_FAULT_INFO`-style readback. On release/owner exit: stop the device,
   revoke the stream-table entry/domain, invalidate translations, quiesce
   outstanding events, then free pages. A stale translation must never survive
   restart.
5. **Fail closed.** If firmware advertises an SMMUv3 but probe or domain setup
   fails, DMA-capable claims for devices behind that SMMU are denied rather
   than silently falling back to pass-through. Devices with no SMMU path are
   documented pass-through and excluded from isolated driver grants.

## 3. Implementation steps

1. **Structures:** add `src/platform/arm64/smmu.h` and extend `smmu.c` with
   `smmu_domain_t`, command/event queue allocation through the hal page
   allocator, and linear stream-table sizing from `IDR1.SIDSIZE`/S2D.
2. **Stage-2 tables:** implement 4 KiB/2 MiB stage-2 leaf mapping, leaf
   staging for `TLBI_S2` invalidation, and `STE`/`CD`/`S2CR` encodings (GICv3
   SMMUv3 architecture, REV from `IDR0`/`AIDR`).
3. **Queues:** command queue producer with `CFGI_S2`/`CFGI_STE`/`TLBI_S2` and
   `SYNC` completion polling; event queue consumer draining fault records into
   a bounded per-domain ring; MSI or wired SPI is a platform option (wired SPI
   first for QEMU virt).
4. **Device manager hook:** extend `src/core/device.c` platform hooks so a
   claimed device carries a stream ID and an optional `smmu_domain`; map
   `DEV_DMA_ALLOC`/`DEV_QUEUE_ALLOC` pages into that domain rather than using
   physical addresses directly. Wire x86 VT-d and arm64 SMMU behind the same
   device-manager DMA-window abstraction.
5. **QEMU test path:** use a PCIe device behind `-M virt,iommu=smmuv3`
   (virtio-pci block/network or QEMU `edu`/`pci-testdev`) through a minimal
   PCIe enumerator, then test mapped DMA succeeds, unmapped DMA raises an
   event/fault reason, and kill/restart revokes the stream entry/domain.
6. **Physical validation:** follow `docs/hardware-validation.md` on arm64
   hardware (including a Raspberry Pi 5 plan) once a board port exists; verify
   IORT/DTB stream IDs, wiring/IRQs and cache coherency on real silicon.

## 4. Security invariants (target)

1. A DMA-capable claimed device cannot access memory outside its granted
   domain window.
2. A stream-table entry or translation is revoked before granted pages are
   freed or reused.
3. A device behind a failed/unresolved SMMU never falls back to pass-through.
4. Fault/event queue storage is kernel-owned and bounded; a fault storm cannot
   exhaust memory or spin a CPU without scheduling.
5. A released/faulted driver cannot retain stream-table or translation
   authority across restart.
6. Discovery uses bounded DT/ACPI parsing and validates MMIO ranges before
   touching the SMMU.

## 5. Open questions

- Whether the first PCIe path should use virtio-pci + a shared virtio core, or
  a minimal PCIe test device, when there is no user-space PCIe driver host yet.
- MSI doorbell handling for SMMUv3 event queues under QEMU `virt` (wired SPI is
  sufficient initially; MSI needs ITS support).
- Stream-ID source precedence when both DTB and ACPI describe a device, and
  representation of RID-to-stream mappings in the platform snapshot.
- Whether SMMUv3 nested/accelerated modes are ever exposed to guest drivers or
  remain host-only features.
