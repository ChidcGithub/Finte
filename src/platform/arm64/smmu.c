/* ARM SMMUv3 early probe.
 *
 * The platform layer discovers the SMMUv3 MMIO block from DTB or records an
 * ACPI IORT discovery. This file validates the block by reading the
 * identification registers (IDR0/IDR1/IDR5) and records them in the platform
 * snapshot. Translation domains, stream tables, command/event queues and
 * device attachment are intentionally not enabled yet: arm64 virtio-mmio
 * transports on QEMU virt are not behind the PCIe-only machine SMMU, so DMA
 * confinement for arm64 remains a documented T5.3 gap rather than a claim. */
#include "finte/platform.h"

static uint32_t smmu_rd(uint64_t base, uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(base + off);
}

int finte_platform_smmu_probe(fplatform_info_t *info)
{
    if (!info || !info->smmu_base) {
        return 0;
    }
    uint32_t idr0 = smmu_rd(info->smmu_base, 0x00);
    uint32_t idr1 = smmu_rd(info->smmu_base, 0x04);
    uint32_t idr5 = smmu_rd(info->smmu_base, 0x14);
    /* Unmapped bus reads on arm64 commonly return 0 or all-ones. Require a
     * non-degenerate IDR block before reporting the SMMU as present. */
    if (idr0 == 0 || idr0 == 0xFFFFFFFFu ||
        idr1 == 0xFFFFFFFFu || idr5 == 0xFFFFFFFFu) {
        info->smmu_probed = 0;
        return 0;
    }
    info->smmu_idr0 = idr0;
    info->smmu_idr1 = idr1;
    info->smmu_idr5 = idr5;
    info->smmu_probed = 1;
    return 1;
}
