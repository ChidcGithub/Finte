/* Kernel device registry/manager and explicit device resource grants. */
#include "finte/finte.h"
#include "finte/device.h"
#include "finte/process.h"

#define FDEVICE_MMIO_MAX_BYTES (1024u * 1024u)
#define FDEVICE_STRIDE 0x200000ull
#define FDEVICE_DMA_OFFSET 0x100000ull
#define FDEVICE_QUEUE_OFFSET 0x110000ull

static uint64_t device_base_va(uint32_t slot)
{
    return FPROC_DEVICE_VA + (uint64_t)slot * FDEVICE_STRIDE;
}

static fdevice_t *device_slot(uint32_t slot)
{
    if (slot >= FINTE_MAX_DEVICES) {
        return NULL;
    }
    fdevice_t *d = &finte_core.devices[slot];
    return d->in_use ? d : NULL;
}

static fdevice_t *device_by_id(uint32_t id)
{
    return device_slot(id);
}

static void device_quiesce(fdevice_t *d)
{
    if (!d) {
        return;
    }
    (void)finte_platform_device_release(d->bus, d->dev, d->fn);
    finte_platform_device_iommu_revoke(d->bus, d->dev, d->fn);
}

static void device_unmap_pages(struct fproc *p, uint64_t va, uint32_t pages)
{
    if (!p || !p->space || pages == 0) {
        return;
    }
    for (uint32_t i = 0; i < pages; i++) {
        uint64_t pa = 0;
        (void)finte_as_unmap(p->space, va + (uint64_t)i * 4096u, &pa);
    }
    finte_as_flush(p->space);
}

static void device_release_locked(fdevice_t *d, struct fproc *owner,
                                  fdevice_state_t next_state)
{
    if (!d || !d->in_use) {
        return;
    }
    uint32_t slot = (uint32_t)(d - finte_core.devices);
    uint64_t base = device_base_va(slot);
    device_quiesce(d);
    if (owner && owner->pid == d->owner_pid) {
        if (d->mmio_mapped) {
            uint32_t pages = (uint32_t)(((d->mmio_base & 0xFFFull) +
                                          d->mmio_size + 4095u) / 4096u);
            device_unmap_pages(owner, base, pages);
        }
        if (d->dma_pages && d->dma_phys) {
            device_unmap_pages(owner, base + FDEVICE_DMA_OFFSET,
                               d->dma_pages);
            hal_pages_free((void *)(uintptr_t)d->dma_phys,
                           (size_t)d->dma_pages * 4096u);
        }
        if (d->queue_pages && d->queue_phys) {
            device_unmap_pages(owner, base + FDEVICE_QUEUE_OFFSET,
                               d->queue_pages);
            hal_pages_free((void *)(uintptr_t)d->queue_phys,
                           (size_t)d->queue_pages * 4096u);
        }
    }
    d->mmio_mapped = 0;
    d->irq_bound = 0;
    d->irq_ack_count = 0;
    d->dma_phys = 0;
    d->dma_pages = 0;
    d->queue_phys = 0;
    d->queue_pages = 0;
    d->owner_pid = 0;
    d->rights = 0;
    d->state = (uint8_t)next_state;
    /* Invalidate every capability issued for the previous claim (including
     * copies held by the same process) so a later claim on the same device
     * cannot resurrect stale grants. */
    fnode_t *n = finte_node_get(d->self);
    if (n) {
        n->epoch++;
        if (n->epoch == 0) {
            n->epoch = 1;
        }
    }
}

/* Platform hooks: weak defaults for host/arm64 builds without a device bus. */
__attribute__((weak)) int finte_platform_device_scan(void)
{
    return 0;
}

__attribute__((weak)) int finte_platform_device_claim(uint8_t bus, uint8_t dev,
                                                     uint8_t fn)
{
    (void)bus;
    (void)dev;
    (void)fn;
    return 0;
}

__attribute__((weak)) void finte_platform_device_release(uint8_t bus,
                                                        uint8_t dev,
                                                        uint8_t fn)
{
    (void)bus;
    (void)dev;
    (void)fn;
}

__attribute__((weak)) int finte_platform_device_reset(uint8_t bus, uint8_t dev,
                                                     uint8_t fn)
{
    (void)bus;
    (void)dev;
    (void)fn;
    return 0;
}

__attribute__((weak)) int finte_platform_device_iommu_window(
    uint8_t bus, uint8_t dev, uint8_t fn, uint64_t phys1, uint64_t size1,
    uint64_t phys2, uint64_t size2)
{
    (void)bus;
    (void)dev;
    (void)fn;
    (void)phys1;
    (void)size1;
    (void)phys2;
    (void)size2;
    return 1; /* no IOMMU on this platform */
}

__attribute__((weak)) void finte_platform_device_iommu_revoke(uint8_t bus,
                                                              uint8_t dev,
                                                              uint8_t fn)
{
    (void)bus;
    (void)dev;
    (void)fn;
}

__attribute__((weak)) int finte_platform_device_iommu_fault(
    uint8_t bus, uint8_t dev, uint8_t fn, uint64_t *addr, uint32_t *reason)
{
    (void)bus;
    (void)dev;
    (void)fn;
    (void)addr;
    (void)reason;
    return -1;
}

void finte_device_manager_init(void)
{
    finte_memset(finte_core.devices, 0, sizeof(finte_core.devices));
    finte_core.devmgr = FINTE_HANDLE_NONE;
    fhandle_t h = finte_node_alloc(FINTE_NODE_DEVMGR, 0, 0);
    if (finte_handle_valid(h)) {
        finte_node_ref(h);
        finte_core.devmgr = h;
    }
    (void)finte_platform_device_scan();
}

fhandle_t finte_device_manager_handle(void)
{
    return finte_core.devmgr;
}

uint32_t finte_device_count(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < FINTE_MAX_DEVICES; i++) {
        if (finte_core.devices[i].in_use) {
            n++;
        }
    }
    return n;
}

int finte_device_info_get(uint32_t index, fdevice_info_t *out)
{
    if (!out) {
        return FINTE_ERR_INVAL;
    }
    uint32_t seen = 0;
    for (uint32_t i = 0; i < FINTE_MAX_DEVICES; i++) {
        fdevice_t *d = &finte_core.devices[i];
        if (!d->in_use) {
            continue;
        }
        if (seen++ != index) {
            continue;
        }
        finte_memset(out, 0, sizeof(*out));
        out->mmio_base = d->mmio_base;
        out->mmio_size = d->mmio_size;
        out->dma_addr = d->dma_phys;
        out->id = i;
        out->state = d->state;
        out->vendor = d->vendor;
        out->device = d->device;
        out->bus = d->bus;
        out->dev = d->dev;
        out->fn = d->fn;
        out->irq = d->irq;
        out->dma_max_pages = d->dma_max_pages;
        out->irq_bound = d->irq_bound;
        out->dma_pages = d->dma_pages;
        out->queue_pages = d->queue_pages;
        out->owner_pid = d->owner_pid;
        finte_strlcpy(out->name, d->name, sizeof(out->name));
        return 0;
    }
    return FINTE_ERR_NOENT;
}

int finte_device_register(const char *name, uint32_t vendor, uint32_t device,
                          uint32_t bus, uint32_t dev, uint32_t fn,
                          uint64_t mmio_base, uint64_t mmio_size,
                          uint32_t irq, uint32_t dma_max_pages)
{
    if (!name || !*name || mmio_size == 0 ||
        mmio_size > FDEVICE_MMIO_MAX_BYTES || dma_max_pages > 16) {
        return -1;
    }
    for (uint32_t i = 0; i < FINTE_MAX_DEVICES; i++) {
        fdevice_t *d = &finte_core.devices[i];
        if (d->in_use) {
            continue;
        }
        fhandle_t self = finte_node_alloc(FINTE_NODE_DEVICE, i, 0);
        if (!finte_handle_valid(self)) {
            return -1;
        }
        finte_node_ref(self); /* registry owns a permanent reference */
        finte_memset(d, 0, sizeof(*d));
        d->in_use = 1;
        d->state = FINTE_DEVICE_DISCOVERED;
        d->id = (uint16_t)i;
        d->vendor = vendor;
        d->device = device;
        d->bus = (uint8_t)bus;
        d->dev = (uint8_t)dev;
        d->fn = (uint8_t)fn;
        d->irq = irq;
        d->mmio_base = mmio_base;
        d->mmio_size = mmio_size;
        d->dma_max_pages = dma_max_pages ? dma_max_pages : 4;
        d->self = self;
        finte_strlcpy(d->name, name, sizeof(d->name));
        return (int)i;
    }
    return -1;
}

static fdevice_t *device_from_cap(struct fproc *p, uint16_t cap, uint32_t need,
                                  int *err)
{
    if (err) {
        *err = FINTE_ERR_INVAL;
    }
    if (!p || !p->flow) {
        return NULL;
    }
    fcap_t c;
    int rc = finte_cap_check(p->flow, cap, need, &c);
    if (rc < 0) {
        if (err) {
            *err = rc;
        }
        return NULL;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_DEVICE) {
        if (err) {
            *err = FINTE_ERR_TYPE;
        }
        return NULL;
    }
    fdevice_t *d = device_slot(n->index);
    if (!d) {
        if (err) {
            *err = FINTE_ERR_NOENT;
        }
        return NULL;
    }
    if (d->owner_pid != p->pid ||
        (d->state != FINTE_DEVICE_CLAIMED &&
         d->state != FINTE_DEVICE_RUNNING)) {
        if (err) {
            *err = FINTE_ERR_STATE;
        }
        return NULL;
    }
    if (err) {
        *err = 0;
    }
    return d;
}

static int device_claim_locked(struct fproc *p, uint16_t devmgr_cap,
                               uint32_t index, uint32_t rights,
                               uint16_t *out_cap)
{
    if (!p || !p->flow || !p->space || !out_cap) {
        return FINTE_ERR_INVAL;
    }
    fcap_t mc;
    int rc = finte_cap_check(p->flow, devmgr_cap, FINTE_R_CONTROL, &mc);
    if (rc < 0) {
        return rc;
    }
    fnode_t *mn = finte_node_get(mc.handle);
    if (!mn || mn->type != FINTE_NODE_DEVMGR) {
        return FINTE_ERR_TYPE;
    }
    if (rights == 0 || (rights & ~FINTE_R_DEVICE_RES) != 0) {
        return FINTE_ERR_PERM;
    }
    fdevice_t *d = device_by_id(index);
    if (!d) {
        return FINTE_ERR_NOENT;
    }
    if (d->state == FINTE_DEVICE_CLAIMED || d->state == FINTE_DEVICE_RUNNING ||
        d->owner_pid != 0) {
        return FINTE_ERR_BUSY;
    }
    d->mmio_mapped = 0;
    d->irq_bound = 0;
    d->irq_ack_count = 0;
    d->dma_phys = 0;
    d->dma_pages = 0;
    d->queue_phys = 0;
    d->queue_pages = 0;
    d->rights = rights;
    d->owner_pid = p->pid;
    d->state = FINTE_DEVICE_CLAIMED;
    if (finte_platform_device_claim(d->bus, d->dev, d->fn) != 0) {
        d->owner_pid = 0;
        d->rights = 0;
        d->state = FINTE_DEVICE_DISCOVERED;
        return FINTE_ERR_STATE;
    }
    finte_platform_device_iommu_revoke(d->bus, d->dev, d->fn);
    int slot = finte_cap_install(p->flow, d->self, rights);
    if (slot < 0) {
        device_release_locked(d, p, FINTE_DEVICE_STOPPED);
        return slot;
    }
    *out_cap = (uint16_t)slot;
    return 0;
}

int finte_device_claim(struct fproc *p, uint16_t devmgr_cap, uint32_t index,
                       uint32_t rights, uint16_t *out_cap)
{
    finte_core_lock();
    int rc = device_claim_locked(p, devmgr_cap, index, rights, out_cap);
    finte_core_unlock();
    return rc;
}

int finte_device_mmio_map(struct fproc *p, uint16_t dev_cap, uint64_t *out_va)
{
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, FINTE_R_MMIO, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    uint32_t slot = (uint32_t)(d - finte_core.devices);
    uint64_t va = device_base_va(slot);
    uint64_t page_base = d->mmio_base & ~0xFFFull;
    uint64_t offset = d->mmio_base & 0xFFFull;
    uint32_t pages = (uint32_t)((offset + d->mmio_size + 4095u) / 4096u);
    if (pages == 0 || pages > 256) {
        finte_core_unlock();
        return FINTE_ERR_RANGE;
    }
    if (!d->mmio_mapped) {
        for (uint32_t i = 0; i < pages; i++) {
            if (finte_as_map(p->space, va + (uint64_t)i * 4096u,
                             page_base + (uint64_t)i * 4096u,
                             FPROC_PROT_READ | FPROC_PROT_WRITE |
                                 FPROC_PROT_DEVICE) != 0) {
                for (uint32_t j = 0; j < i; j++) {
                    uint64_t pa = 0;
                    (void)finte_as_unmap(p->space,
                                         va + (uint64_t)j * 4096u, &pa);
                }
                finte_core_unlock();
                return FINTE_ERR_NOMEM;
            }
        }
        finte_as_flush(p->space);
        d->mmio_mapped = 1;
        d->state = FINTE_DEVICE_RUNNING;
    }
    if (out_va) {
        *out_va = va + offset;
    }
    finte_core_unlock();
    return 0;
}

static int device_update_iommu_window(fdevice_t *d)
{
    uint64_t p1 = 0, s1 = 0, p2 = 0, s2 = 0;
    if (d->dma_pages && d->dma_phys) {
        p1 = d->dma_phys;
        s1 = (uint64_t)d->dma_pages * 4096u;
    }
    if (d->queue_pages && d->queue_phys) {
        if (!p1) {
            p1 = d->queue_phys;
            s1 = (uint64_t)d->queue_pages * 4096u;
        } else {
            p2 = d->queue_phys;
            s2 = (uint64_t)d->queue_pages * 4096u;
        }
    }
    if (p1) {
        int rc = finte_platform_device_iommu_window(d->bus, d->dev, d->fn,
                                                    p1, s1, p2, s2);
        return rc < 0 ? -1 : 0;
    }
    finte_platform_device_iommu_revoke(d->bus, d->dev, d->fn);
    return 0;
}

int finte_device_dma_alloc(struct fproc *p, uint16_t dev_cap, uint32_t pages,
                           fdevice_buffer_info_t *out)
{
    if (!out) {
        return FINTE_ERR_INVAL;
    }
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, FINTE_R_DMA, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    if (pages == 0 || pages > d->dma_max_pages || d->dma_pages != 0) {
        finte_core_unlock();
        return pages == 0 || pages > d->dma_max_pages
                   ? FINTE_ERR_RANGE
                   : FINTE_ERR_BUSY;
    }
    uint32_t slot = (uint32_t)(d - finte_core.devices);
    uint64_t va = device_base_va(slot) + FDEVICE_DMA_OFFSET;
    size_t bytes = (size_t)pages * 4096u;
    void *mem = hal_pages_alloc(bytes);
    if (!mem) {
        finte_core_unlock();
        return FINTE_ERR_NOMEM;
    }
    finte_memset(mem, 0, bytes);
    uint64_t phys = (uint64_t)(uintptr_t)mem;
    for (uint32_t i = 0; i < pages; i++) {
        if (finte_as_map(p->space, va + (uint64_t)i * 4096u,
                         phys + (uint64_t)i * 4096u,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            for (uint32_t j = 0; j < i; j++) {
                uint64_t pa = 0;
                (void)finte_as_unmap(p->space, va + (uint64_t)j * 4096u,
                                     &pa);
            }
            hal_pages_free(mem, bytes);
            finte_core_unlock();
            return FINTE_ERR_NOMEM;
        }
    }
    finte_as_flush(p->space);
    d->dma_phys = phys;
    d->dma_pages = pages;
    if (device_update_iommu_window(d) != 0) {
        d->dma_phys = 0;
        d->dma_pages = 0;
        device_unmap_pages(p, va, pages);
        hal_pages_free(mem, bytes);
        (void)device_update_iommu_window(d);
        finte_core_unlock();
        return FINTE_ERR_IO;
    }
    d->state = FINTE_DEVICE_RUNNING;
    out->user_va = va;
    out->dma_addr = phys;
    out->pages = pages;
    out->reserved = 0;
    finte_core_unlock();
    return 0;
}

int finte_device_queue_alloc(struct fproc *p, uint16_t dev_cap,
                             uint32_t entries, fdevice_buffer_info_t *out)
{
    if (!out || entries == 0 || entries > 64) {
        return FINTE_ERR_INVAL;
    }
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, FINTE_R_QUEUE, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    if (d->queue_pages != 0) {
        finte_core_unlock();
        return FINTE_ERR_BUSY;
    }
    uint32_t slot = (uint32_t)(d - finte_core.devices);
    uint64_t va = device_base_va(slot) + FDEVICE_QUEUE_OFFSET;
    void *mem = hal_pages_alloc(4096);
    if (!mem) {
        finte_core_unlock();
        return FINTE_ERR_NOMEM;
    }
    finte_memset(mem, 0, 4096);
    uint64_t phys = (uint64_t)(uintptr_t)mem;
    if (finte_as_map(p->space, va, phys,
                     FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
        hal_pages_free(mem, 4096);
        finte_core_unlock();
        return FINTE_ERR_NOMEM;
    }
    finte_as_flush(p->space);
    d->queue_phys = phys;
    d->queue_pages = 1;
    if (device_update_iommu_window(d) != 0) {
        d->queue_phys = 0;
        d->queue_pages = 0;
        device_unmap_pages(p, va, 1);
        hal_pages_free(mem, 4096);
        (void)device_update_iommu_window(d);
        finte_core_unlock();
        return FINTE_ERR_IO;
    }
    d->state = FINTE_DEVICE_RUNNING;
    out->user_va = va;
    out->dma_addr = phys;
    out->pages = 1;
    out->reserved = 0;
    finte_core_unlock();
    return 0;
}

int finte_device_irq_bind(struct fproc *p, uint16_t dev_cap)
{
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, FINTE_R_IRQ, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    d->irq_bound = 1;
    d->irq_ack_count = 0;
    int line = (int)d->irq;
    finte_core_unlock();
    return line;
}

int finte_device_irq_ack(struct fproc *p, uint16_t dev_cap)
{
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, FINTE_R_IRQ, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    if (!d->irq_bound) {
        finte_core_unlock();
        return FINTE_ERR_STATE;
    }
    d->irq_ack_count++;
    finte_core_unlock();
    return 0;
}

int finte_device_reset(struct fproc *p, uint16_t dev_cap)
{
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, FINTE_R_RESET, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    int rc = finte_platform_device_reset(d->bus, d->dev, d->fn);
    finte_core_unlock();
    return rc == 0 ? 0 : FINTE_ERR_IO;
}

int finte_device_release(struct fproc *p, uint16_t dev_cap)
{
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, 0, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    device_release_locked(d, p, FINTE_DEVICE_STOPPED);
    finte_core_unlock();
    return 0;
}

int finte_device_fault_info(struct fproc *p, uint16_t dev_cap,
                            fdevice_fault_info_t *out)
{
    if (!out) {
        return FINTE_ERR_INVAL;
    }
    finte_core_lock();
    int err = 0;
    fdevice_t *d = device_from_cap(p, dev_cap, 0, &err);
    if (!d) {
        finte_core_unlock();
        return err;
    }
    uint64_t addr = 0;
    uint32_t reason = 0;
    int rc = finte_platform_device_iommu_fault(d->bus, d->dev, d->fn, &addr,
                                               &reason);
    finte_core_unlock();
    if (rc != 0) {
        return FINTE_ERR_IO;
    }
    out->addr = addr;
    out->reason = reason;
    out->reserved = 0;
    return 0;
}

void finte_device_owner_exit(struct fproc *p)
{
    if (!p || p->pid == 0) {
        return;
    }
    finte_core_lock();
    for (uint32_t i = 0; i < FINTE_MAX_DEVICES; i++) {
        fdevice_t *d = &finte_core.devices[i];
        if (!d->in_use || d->owner_pid != p->pid) {
            continue;
        }
        device_release_locked(d, p, FINTE_DEVICE_FAULTED);
    }
    finte_core_unlock();
}
