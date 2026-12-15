#ifndef FINTE_IOMMU_H
#define FINTE_IOMMU_H

#include <stddef.h>
#include <stdint.h>
#include "finte/boot.h"

/* Physical memory a device is allowed to reach, identity-mapped through the
 * IOMMU. Regions may be unaligned; whole pages are mapped. */
typedef struct finte_dma_region {
    uint64_t phys;
    uint64_t size;
} finte_dma_region_t;

/* Put one PCI function behind a second-level domain and map its DMA regions.
 * All other PCI functions present at first activation are marked pass-through
 * so their existing drivers keep working. Returns 0 on success, 1 when no
 * IOMMU is available, -1 on a mapping/programming error. */
int finte_iommu_protect(uint8_t bus, uint8_t dev, uint8_t fn,
                        const finte_dma_region_t *regions, size_t count);

/* Replace a device's second-level DMA window (used by the device manager
 * for claim/restart). Returns 0 on success, 1 when no IOMMU is available. */
int finte_iommu_assign_window(uint8_t bus, uint8_t dev, uint8_t fn,
                              const finte_dma_region_t *regions,
                              size_t count);
/* Clear all DMA mappings for a device and invalidate the IOMMU caches. */
void finte_iommu_revoke_device(uint8_t bus, uint8_t dev, uint8_t fn);
/* Read the last fault record; returns 0 when an IOMMU is active. */
int finte_iommu_fault_status(uint64_t *addr, uint32_t *reason);

/* QEMU edu self-test: mapped DMA succeeds, unmapped kernel DMA is blocked. */
int finte_iommu_test(const fboot_info_t *bi);

#endif
