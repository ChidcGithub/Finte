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
#define FPLATFORM_MAX_SMMUS 4u
#define FPLATFORM_MAX_PCIE_IOMMU_MAPS 8u

/* Stream-table geometry bounds shared by discovery validation, the SMMUv3
 * driver and host tests. SMMUv3 supports up to 20-bit StreamIDs; Finte uses
 * a fixed split of 8 bits (256-entry, 16 KiB L2 STE tables) and sparse L1
 * tables sized from IDR1.SIDSIZE. */
#define FPLATFORM_SMMU_SID_MIN 8u
#define FPLATFORM_SMMU_SID_MAX 20u
#define FPLATFORM_SMMU_STREAM_SPLIT 8u

typedef struct fplatform_mmio_region {
    uint64_t base;
    uint64_t size;
} fplatform_mmio_region_t;

typedef struct fplatform_smmu {
    uint64_t base;
    uint64_t size;
    uint32_t discovery;      /* FPLATFORM_SMMU_* */
    uint32_t probed;
    uint32_t idr0;
    uint32_t idr1;
    uint32_t idr5;
    uint32_t event_irq;      /* GIC INTID for event queue, 0 if none */
    uint32_t pri_irq;        /* GIC INTID for PRI queue, 0 if none */
    uint32_t sync_irq;       /* GIC INTID for CMD_SYNC, 0 if none */
    uint32_t gerr_irq;       /* GIC INTID for GERROR, 0 if none */
} fplatform_smmu_t;

typedef struct fplatform_pcie_iommu_map {
    uint32_t input_base;     /* PCI RID base */
    uint32_t output_base;    /* SMMU StreamID base */
    uint32_t length;         /* number of input RIDs */
    uint32_t smmu_index;     /* index into fplatform_info_t.smmus */
} fplatform_pcie_iommu_map_t;

/* Fixed-size discovery result shared by arm64/platform code and tests. */
typedef struct fplatform_info {
    uint32_t initialized;
    uint32_t sources;        /* FPLATFORM_SRC_* */
    uint32_t arch;           /* FINTE_BOOT_ARCH_* */
    uint32_t gic_version;    /* 2 or 3 */
    uint32_t cpu_count;
    uint32_t timer_irq;      /* hwirq: PPI 30 = PPI 14 (non-secure phys) */
    uint32_t ipi_irq;        /* SGI 0 */
    uint32_t psci_method;    /* FPLATFORM_PSCI_* */
    uint32_t pcie_bus_start;
    uint32_t pcie_bus_end;
    uint32_t smmu_count;
    uint32_t pcie_iommu_map_count;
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
    uint64_t ram_base;
    uint64_t ram_size;
    uint64_t dtb_addr;
    uint64_t acpi_addr;
    uint32_t virtio_mmio_count;
    char model[32];
    fplatform_smmu_t smmus[FPLATFORM_MAX_SMMUS];
    fplatform_pcie_iommu_map_t pcie_iommu_maps[FPLATFORM_MAX_PCIE_IOMMU_MAPS];
    fplatform_mmio_region_t virtio_mmio[FPLATFORM_MAX_VIRTIO_MMIO];
} fplatform_info_t;

void finte_platform_reset(void);
const fplatform_info_t *finte_platform_info(void);
void finte_platform_defaults_arm64(fplatform_info_t *out);
uint64_t finte_platform_default_ram_base_arm64(void);
void finte_platform_init_arm64(const fboot_info_t *bi, uint64_t direct_dtb);

/* Validate every discovered SMMUv3 MMIO block and record IDR/probe state.
 * Does not enable translation or attach devices; returns the number of
 * successfully probed SMMUs. */
int finte_platform_smmu_probe(fplatform_info_t *info);

/* Stream-table geometry helpers; return 0 for unsupported SID widths. */
uint32_t finte_platform_smmu_stream_split(uint32_t sid_bits);
uint32_t finte_platform_smmu_stream_l1_entries(uint32_t sid_bits);

/* Bounded firmware-table parsers; return 0 on success, negative error on
 * malformed/truncated/unrecognized input. On success all discovered fields
 * and the source bit are committed atomically to `out`; on failure `out` is
 * left unchanged. */
int finte_platform_parse_fdt(const void *dtb, size_t len, fplatform_info_t *out);
int finte_platform_parse_acpi(const void *rsdp, size_t max_len,
                              fplatform_info_t *out);

#endif /* FINTE_PLATFORM_H */
