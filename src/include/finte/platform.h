/* Platform abstraction and early discovery contract (T5.3).
 *
 * Platform discovery is separated from the core and from the CPU HALs.
 * Firmware tables (DTB or ACPI) are parsed into a fixed fplatform_info_t
 * snapshot; architecture HALs, MMU setup and drivers consume the snapshot
 * instead of hard-coding board addresses. Parsers are bounded and fail
 * closed on malformed/truncated tables without partially updating output. */
#ifndef FINTE_PLATFORM_H
#define FINTE_PLATFORM_H

#include <stddef.h>
#include "finte/boot.h"

#define FPLATFORM_SRC_DEFAULT 0x01u
#define FPLATFORM_SRC_FDT     0x02u
#define FPLATFORM_SRC_ACPI    0x04u

#define FPLATFORM_SMMU_DTB    0x01u
#define FPLATFORM_SMMU_IORT   0x02u

#define FPLATFORM_PSCI_HVC    1u
#define FPLATFORM_PSCI_SMC    2u

#define FPLATFORM_MAX_VIRTIO_MMIO 32u

typedef struct fplatform_mmio_region {
    uint64_t base;
    uint64_t size;
} fplatform_mmio_region_t;

/* Fixed-size discovery result shared by arm64/platform code and tests. */
typedef struct fplatform_info {
    uint32_t initialized;
    uint32_t sources;        /* FPLATFORM_SRC_* */
    uint32_t arch;           /* FINTE_BOOT_ARCH_* */
    uint32_t gic_version;    /* 2 or 3 */
    uint32_t cpu_count;
    uint32_t timer_irq;      /* hwirq: PPI 30 = PPI 14 (non-secure phys) */
    uint32_t ipi_irq;        /* SGI 0 */
    uint32_t has_smmu;
    uint32_t smmu_discovery; /* FPLATFORM_SMMU_* */
    uint32_t smmu_probed;
    uint32_t smmu_idr0;
    uint32_t smmu_idr1;
    uint32_t smmu_idr5;
    uint32_t psci_method;    /* FPLATFORM_PSCI_* */
    uint32_t pcie_iommu_map_present;
    uint32_t pcie_iommu_input_base;
    uint32_t pcie_iommu_output_base;
    uint32_t pcie_iommu_length;
    uint64_t psci_cpu_on;
    uint64_t psci_system_off;
    uint64_t pcie_ecam_base;
    uint64_t pcie_ecam_size;
    uint64_t pcie_mmio_base;
    uint64_t pcie_mmio_size;
    uint64_t uart_base;
    uint64_t uart_size;
    uint64_t gicd_base;
    uint64_t gicd_size;
    uint64_t gicc_base;
    uint64_t gicc_size;
    uint64_t gicr_base;
    uint64_t gicr_size;
    uint64_t gicr_stride;
    uint64_t smmu_base;
    uint64_t smmu_size;
    uint64_t ram_base;
    uint64_t ram_size;
    uint64_t dtb_addr;
    uint64_t acpi_addr;
    uint32_t virtio_mmio_count;
    char model[32];
    fplatform_mmio_region_t virtio_mmio[FPLATFORM_MAX_VIRTIO_MMIO];
} fplatform_info_t;

void finte_platform_reset(void);
const fplatform_info_t *finte_platform_info(void);
void finte_platform_defaults_arm64(fplatform_info_t *out);
uint64_t finte_platform_default_ram_base_arm64(void);
void finte_platform_init_arm64(const fboot_info_t *bi, uint64_t direct_dtb);

/* Validate the SMMUv3 MMIO block described by the platform snapshot when one
 * was discovered. Does not enable translation or attach devices; returns 1
 * when ID registers are valid. */
int finte_platform_smmu_probe(fplatform_info_t *info);

/* Bounded firmware-table parsers; return 0 on success, negative error on
 * malformed/truncated/unrecognized input. On success all discovered fields
 * and the source bit are committed atomically to `out`; on failure `out` is
 * left unchanged. */
int finte_platform_parse_fdt(const void *dtb, size_t len, fplatform_info_t *out);
int finte_platform_parse_acpi(const void *rsdp, size_t max_len,
                              fplatform_info_t *out);

#endif /* FINTE_PLATFORM_H */
