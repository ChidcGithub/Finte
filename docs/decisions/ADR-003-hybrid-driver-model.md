# ADR-003: Hybrid driver model

- **Status:** Accepted architecture direction; implementation partial (v0.0.2)
- **Date:** 2026-12-15
- **Implementation note (T4.3/T5.3):** the kernel device registry/manager now
  provides explicit `MMIO`/`IRQ`/`DMA`/`QUEUE`/`RESET` device capability grants
  and the QEMU `edu` driver host runs in ring 3 under x86 VT-d with fault and
  restart containment (`make driver-test`). Most drivers remain kernel-resident
  and no user-space device-manager service exists. arm64 has bounded ACPI/DTB
  platform discovery, GICv2/GICv3 and SMMUv3 discovery/ID probe
  (`arm64-smmu-test`, `arm64-uefi-smmu-test`). The follow-up implements
  ACPI MCFG/DSDT/IORT PCIe/SMMU discovery, multi-SMMU/wider-SID geometry
  (8..20-bit), dynamic 39-bit IPA stage-2 domains with explicit table teardown
  and wired SPI event interrupts with polling fallback for the QEMU PCIe `edu`
  driver host under both DTB (`make arm64-driver-test`) and AAVMF ACPI
  (`make arm64-uefi-driver-test`); live >4 GiB/multi-SMMU/wider-SID hardware
  validation, MSI/ITS and physical hardware remain open; see
  [arm64-smmu.md](../fnka/drivers/arm64-smmu.md). The context below records the
  pre-T4.3 starting point.
- **Related:** [Driver contract](../fnka/drivers/driver-model.md), [Device model](../fnka/drivers/device-model.md), [DMA model](../fnka/drivers/dma-model.md), [Assessment](../architecture/assessment-and-plan.md)

## Context

Finte must support boot-critical hardware reliably while keeping the trusted
computing base small and allowing ordinary drivers to fail without taking down
the kernel or unrelated services. The current tree keeps all drivers in kernel
space; x86_64 has partial VT-d DMA isolation for selected devices, arm64 has
virtio-mmio without an IOMMU, and no user-space driver framework exists.

## Decision

1. **Hybrid placement:** essential boot-critical drivers (CPU/SMP, interrupt
   controller, fundamental timer, MMU/page tables, minimal early console and
   boot storage where required) may remain in kernel space. Ordinary,
   hot-pluggable, or independently recoverable drivers should preferentially
   run in isolated user space. Kernel placement for a non-essential driver
   requires an explicit performance/security justification and review.
2. **Explicit resource grants:** a driver receives only the MMIO regions, IRQ
   lines/vectors, DMA buffers/queues, device queues, bus resources, and
   power-management operations it needs, represented by capabilities with
   type-appropriate rights. Discovery alone never grants operation authority.
3. **DMA containment:** devices receive bounded DMA mappings through an IOMMU
   (x86_64 VT-d where available, arm64 SMMU/IOMMU or a documented equivalent).
   DMA buffers have a defined owner and lifetime; removal/reset quiesces DMA
   and interrupts before resources are freed.
4. **Driver lifecycle:** discovery, probe, initialization, resource
   acquisition, start/stop, error reporting, removal, recovery/restart and
   resource release are defined states/operations shared by kernel- and
   user-space drivers. A failed user-space driver is supervised/restarted or
   removed without silently duplicating authority.
5. **Device manager separation:** device discovery, registry/matching,
   resource assignment, lifecycle and access-control policy are separated.
   The device manager does not automatically grant every service access to
   discovered devices.
6. **Incremental migration:** keep working kernel drivers during bootstrap,
   define interfaces before moving implementations, move one non-critical
   driver at a time (e.g., PCnet/input/USB candidate), and preserve boot/test
   paths throughout. Do not force all drivers into user space at once.

## Consequences

- The TCB can stay small while ordinary drivers gain fault containment.
- User-space driver work depends on the capability/namespace/lifecycle
  foundations (ADR-002 and Phase 1/2 plan), plus a platform abstraction for
  ACPI/DTB discovery and IOMMU/SMMU support.
- At decision time all storage/network/input/console drivers were
  kernel-resident; this ADR records a direction and migration plan, not a
  claim that the full hybrid model is already implemented (see the T4.3
  implementation note above).
- Existing x86 VT-d protection for selected drivers is a base to generalize,
  not a complete device/DMA capability model; arm64 needs an explicit SMMU
  or equivalent plan before user-space drivers on that architecture.

## Alternatives considered

- **Monolithic all-kernel drivers:** simpler initially, but increases TCB and
  makes driver crash containment impossible; rejected as long-term direction.
- **Immediate full microkernel migration:** high migration and boot-reliability
  cost; rejected in favor of incremental isolation with documented kernel
  exceptions.
- **Ambient hardware access for user drivers:** violates default-deny and DMA
  safety; rejected.
