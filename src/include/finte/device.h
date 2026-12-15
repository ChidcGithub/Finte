/* Kernel device registry/manager and explicit device resource grants.
 *
 * Devices are discovered by the platform/manager, represented as
 * FINTE_NODE_DEVICE objects with bounded resource rights, and delegated
 * through a FINTE_NODE_DEVMGR capability. User-space drivers claim a device
 * with an explicit rights subset and map only the granted MMIO/DMA/queue
 * resources. */
#ifndef FINTE_DEVICE_H
#define FINTE_DEVICE_H

#include "finte/object.h"

struct fproc;

typedef struct fdevice_info {
    uint64_t mmio_base;
    uint64_t mmio_size;
    uint64_t dma_addr;
    uint32_t id;
    uint32_t state;
    uint32_t vendor;
    uint32_t device;
    uint32_t bus;
    uint32_t dev;
    uint32_t fn;
    uint32_t irq;
    uint32_t dma_max_pages;
    uint32_t irq_bound;
    uint32_t dma_pages;
    uint32_t queue_pages;
    uint32_t owner_pid;
    uint32_t reserved;
    char name[FINTE_DEVICE_NAME_MAX];
} fdevice_info_t;

typedef struct fdevice_buffer_info {
    uint64_t user_va;
    uint64_t dma_addr;
    uint32_t pages;
    uint32_t reserved;
} fdevice_buffer_info_t;

typedef struct fdevice_fault_info {
    uint64_t addr;
    uint32_t reason;
    uint32_t reserved;
} fdevice_fault_info_t;

void finte_device_manager_init(void);
fhandle_t finte_device_manager_handle(void);
uint32_t finte_device_count(void);
int finte_device_info_get(uint32_t index, fdevice_info_t *out);

int finte_device_register(const char *name, uint32_t vendor, uint32_t device,
                          uint32_t bus, uint32_t dev, uint32_t fn,
                          uint64_t mmio_base, uint64_t mmio_size,
                          uint32_t irq, uint32_t dma_max_pages);

int finte_device_claim(struct fproc *p, uint16_t devmgr_cap, uint32_t index,
                       uint32_t rights, uint16_t *out_cap);
int finte_device_mmio_map(struct fproc *p, uint16_t dev_cap,
                          uint64_t *out_va);
int finte_device_dma_alloc(struct fproc *p, uint16_t dev_cap,
                           uint32_t pages, fdevice_buffer_info_t *out);
int finte_device_queue_alloc(struct fproc *p, uint16_t dev_cap,
                             uint32_t entries,
                             fdevice_buffer_info_t *out);
int finte_device_irq_bind(struct fproc *p, uint16_t dev_cap);
int finte_device_irq_ack(struct fproc *p, uint16_t dev_cap);
int finte_device_reset(struct fproc *p, uint16_t dev_cap);
int finte_device_release(struct fproc *p, uint16_t dev_cap);
int finte_device_fault_info(struct fproc *p, uint16_t dev_cap,
                            fdevice_fault_info_t *out);
void finte_device_owner_exit(struct fproc *p);

/* Platform hooks: strong implementations in architecture/platform code,
 * weak no-IOMMU/no-device defaults in device.c. */
int finte_platform_device_scan(void);
int finte_platform_device_claim(uint8_t bus, uint8_t dev, uint8_t fn);
void finte_platform_device_release(uint8_t bus, uint8_t dev, uint8_t fn);
int finte_platform_device_reset(uint8_t bus, uint8_t dev, uint8_t fn);
int finte_platform_device_iommu_window(uint8_t bus, uint8_t dev, uint8_t fn,
                                       uint64_t phys1, uint64_t size1,
                                       uint64_t phys2, uint64_t size2);
void finte_platform_device_iommu_revoke(uint8_t bus, uint8_t dev, uint8_t fn);
int finte_platform_device_iommu_fault(uint8_t bus, uint8_t dev, uint8_t fn,
                                      uint64_t *addr, uint32_t *reason);

#endif /* FINTE_DEVICE_H */
