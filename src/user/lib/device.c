#include <device.h>
#include "syscall.h"

#define SYS_DEV_COUNT       260
#define SYS_DEV_INFO        261
#define SYS_DEV_CLAIM       262
#define SYS_DEV_MMIO_MAP    263
#define SYS_DEV_DMA_ALLOC   264
#define SYS_DEV_QUEUE_ALLOC 265
#define SYS_DEV_IRQ_BIND    266
#define SYS_DEV_IRQ_ACK     267
#define SYS_DEV_FAULT_INFO  268
#define SYS_DEV_RELEASE     269
#define SYS_DEV_RESET       270

int device_count(int devmgr_cap)
{
    long r = fuser_syscall(SYS_DEV_COUNT, devmgr_cap, 0, 0);
    return (int)r;
}

int device_info(int devmgr_cap, int index, device_info_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(SYS_DEV_INFO, devmgr_cap, index, (long)out);
    return r < 0 ? -1 : (int)r;
}

int device_claim(int devmgr_cap, int device_id, unsigned rights)
{
    long r = fuser_syscall(SYS_DEV_CLAIM, devmgr_cap, device_id, (long)rights);
    return (int)r;
}

unsigned long long device_mmio_map(int dev_cap)
{
    long r = fuser_syscall(SYS_DEV_MMIO_MAP, dev_cap, 0, 0);
    return (unsigned long long)r;
}

int device_dma_alloc(int dev_cap, unsigned pages, device_buffer_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(SYS_DEV_DMA_ALLOC, dev_cap, (long)pages,
                           (long)out);
    return r < 0 ? -1 : (int)r;
}

int device_queue_alloc(int dev_cap, unsigned entries, device_buffer_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(SYS_DEV_QUEUE_ALLOC, dev_cap, (long)entries,
                           (long)out);
    return r < 0 ? -1 : (int)r;
}

int device_irq_bind(int dev_cap)
{
    long r = fuser_syscall(SYS_DEV_IRQ_BIND, dev_cap, 0, 0);
    return (int)r;
}

int device_irq_ack(int dev_cap)
{
    long r = fuser_syscall(SYS_DEV_IRQ_ACK, dev_cap, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int device_reset(int dev_cap)
{
    long r = fuser_syscall(SYS_DEV_RESET, dev_cap, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int device_release(int dev_cap)
{
    long r = fuser_syscall(SYS_DEV_RELEASE, dev_cap, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int device_fault_info(int dev_cap, device_fault_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(SYS_DEV_FAULT_INFO, dev_cap, (long)out, 0);
    return r < 0 ? -1 : (int)r;
}
