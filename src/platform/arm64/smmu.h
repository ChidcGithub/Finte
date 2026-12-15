/* arm64 SMMUv3 DMA-window interface used by the platform device hooks. */
#ifndef FINTE_PLATFORM_ARM64_SMMU_H
#define FINTE_PLATFORM_ARM64_SMMU_H

#include <stdint.h>

/* Replace one stream's stage-2 window with the granted physical pages
 * (identity-mapped IPA->PA on 4 KiB pages) on one discovered SMMU.
 * Returns 0 on success, -1 on hardware/programming failure. */
int finte_smmu_arm64_assign_window(uint32_t smmu_index, uint32_t stream_id,
                                   uint64_t phys1, uint64_t size1,
                                   uint64_t phys2, uint64_t size2);
/* Clear the stream's translation, destroy its domain, invalidate STE/TLB
 * and clear its fault. */
void finte_smmu_arm64_revoke(uint32_t smmu_index, uint32_t stream_id);
/* Drain event-queue records and return the last fault for the stream.
 * Returns 0 when the SMMU is active, -1 when unavailable. */
int finte_smmu_arm64_fault_status(uint32_t smmu_index, uint32_t stream_id,
                                  uint64_t *addr, uint32_t *reason);
int finte_smmu_arm64_active(uint32_t smmu_index);

#endif /* FINTE_PLATFORM_ARM64_SMMU_H */
