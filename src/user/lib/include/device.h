#ifndef FINTE_USER_DEVICE_H
#define FINTE_USER_DEVICE_H

#include <stddef.h>

/* Device resource rights (mirror the kernel capability rights). */
#define DEV_RIGHT_MMIO   (1u << 8)
#define DEV_RIGHT_IRQ    (1u << 9)
#define DEV_RIGHT_DMA    (1u << 10)
#define DEV_RIGHT_QUEUE  (1u << 11)
#define DEV_RIGHT_RESET  (1u << 12)
#define DEV_RIGHT_POWER  (1u << 13)
#define DEV_RIGHT_ALL    (DEV_RIGHT_MMIO | DEV_RIGHT_IRQ | DEV_RIGHT_DMA | \
                          DEV_RIGHT_QUEUE | DEV_RIGHT_RESET | DEV_RIGHT_POWER)

#define DEVICE_STATE_DISCOVERED 1u
#define DEVICE_STATE_CLAIMED    2u
#define DEVICE_STATE_RUNNING    3u
#define DEVICE_STATE_STOPPED    4u
#define DEVICE_STATE_FAULTED    5u

typedef struct device_info {
    unsigned long long mmio_base;
    unsigned long long mmio_size;
    unsigned long long dma_addr;
    unsigned id;
    unsigned state;
    unsigned vendor;
    unsigned device;
    unsigned bus;
    unsigned dev;
    unsigned fn;
    unsigned irq;
    unsigned dma_max_pages;
    unsigned irq_bound;
    unsigned dma_pages;
    unsigned queue_pages;
    unsigned owner_pid;
    unsigned reserved;
    char name[24];
} device_info_t;

typedef struct device_buffer {
    unsigned long long user_va;
    unsigned long long dma_addr;
    unsigned pages;
    unsigned reserved;
} device_buffer_t;

typedef struct device_fault {
    unsigned long long addr;
    unsigned reason;
    unsigned reserved;
} device_fault_t;

int device_count(int devmgr_cap);
int device_info(int devmgr_cap, int index, device_info_t *out);
int device_claim(int devmgr_cap, int device_id, unsigned rights);
unsigned long long device_mmio_map(int dev_cap);
int device_dma_alloc(int dev_cap, unsigned pages, device_buffer_t *out);
int device_queue_alloc(int dev_cap, unsigned entries, device_buffer_t *out);
int device_irq_bind(int dev_cap);
int device_irq_ack(int dev_cap);
int device_reset(int dev_cap);
int device_release(int dev_cap);
int device_fault_info(int dev_cap, device_fault_t *out);

#endif /* FINTE_USER_DEVICE_H */
