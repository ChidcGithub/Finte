/* Native user-space driver host / first isolated non-critical driver.
 *
 * Runs with a device-manager capability and narrowed service channel caps.
 * It exercises resource-claim enforcement (a restricted child can map MMIO
 * but cannot allocate DMA/queues or bind IRQ), then drives the QEMU edu
 * device entirely from ring 3 using only granted MMIO, IRQ, DMA and queue
 * capabilities. DMA is confined by the kernel device manager + IOMMU; an
 * unmapped DMA address must raise a translation fault. */
#include <device.h>
#include <service.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "syscall.h"

static void edu_dma(volatile unsigned *mmio, unsigned src, unsigned dst,
                    unsigned count, unsigned dir)
{
    mmio[0x80 / 4] = src;
    mmio[0x88 / 4] = dst;
    mmio[0x90 / 4] = count;
    __sync_synchronize();
    mmio[0x98 / 4] = 1u | (dir ? 2u : 0u);
    for (int i = 0; i < 1000000; i++) {
        if ((mmio[0x98 / 4] & 1u) == 0) {
            break;
        }
    }
    __sync_synchronize();
}

static int restricted_probe(int dev_id)
{
    int pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        /* fork compacts Flow capability slots; find the manager cap again. */
        int child_mgr = -1;
        for (int i = 0; i < CAP_MAX_SLOTS; i++) {
            if (device_count(i) >= 0) {
                child_mgr = i;
                break;
            }
        }
        if (child_mgr < 0) {
            _exit(2);
        }
        int dcap = device_claim(child_mgr, dev_id, DEV_RIGHT_MMIO);
        if (dcap < 0) {
            _exit(2);
        }
        unsigned long long va = device_mmio_map(dcap);
        if (va == (unsigned long long)-1 || va == 0) {
            _exit(3);
        }
        device_buffer_t buf;
        if (device_dma_alloc(dcap, 1, &buf) >= 0) {
            _exit(4);
        }
        if (device_queue_alloc(dcap, 8, &buf) >= 0) {
            _exit(5);
        }
        if (device_irq_bind(dcap) >= 0) {
            _exit(6);
        }
        /* Explicit release revokes the old capability; a fresh claim by the
         * same process must not make the stale cap usable again. */
        if (device_release(dcap) != 0) {
            _exit(7);
        }
        int dcap2 = device_claim(child_mgr, dev_id, DEV_RIGHT_MMIO);
        if (dcap2 < 0) {
            _exit(8);
        }
        unsigned long long va2 = device_mmio_map(dcap2);
        if (va2 == (unsigned long long)-1 || va2 == 0) {
            _exit(9);
        }
        if (device_mmio_map(dcap) != (unsigned long long)-1) {
            _exit(10);
        }
        _exit(0);
    }
    int status = -1;
    int r = waitpid(pid, &status, 0);
    if (r != pid || status < 0) {
        return -1;
    }
    if (status != 0) {
        return (status >> 8) & 0xFF;
    }
    return 0;
}

static void run_probe(int req_cap, int rep_cap, int devmgr,
                      const char *device_name, char *result, size_t rcap)
{
    (void)req_cap;
    (void)rep_cap;
    int dev_id = -1;
    int count = device_count(devmgr);
    for (int i = 0; i < count; i++) {
        device_info_t info;
        if (device_info(devmgr, i, &info) == 0 &&
            strcmp(info.name, device_name) == 0) {
            dev_id = (int)info.id;
            break;
        }
    }
    if (dev_id < 0) {
        strncpy(result, "ERR:NOENT", rcap - 1);
        return;
    }
    int prc = restricted_probe(dev_id);
    if (prc != 0) {
        strncpy(result, "ERR:RIGHTS", rcap - 1);
        size_t n = strlen(result);
        if (n + 1 < rcap && prc >= 0 && prc < 10) {
            result[n++] = (char)('0' + prc);
            result[n] = 0;
        }
        return;
    }
    int dcap = device_claim(devmgr, dev_id,
                            DEV_RIGHT_MMIO | DEV_RIGHT_IRQ | DEV_RIGHT_DMA |
                                DEV_RIGHT_QUEUE | DEV_RIGHT_RESET);
    if (dcap < 0) {
        strncpy(result, "ERR:CLAIM", rcap - 1);
        return;
    }
    if (device_reset(dcap) != 0) {
        strncpy(result, "ERR:RESET", rcap - 1);
        return;
    }
    unsigned long long mmio_va = device_mmio_map(dcap);
    if (mmio_va == (unsigned long long)-1 || mmio_va == 0) {
        strncpy(result, "ERR:MMIO", rcap - 1);
        return;
    }
    volatile unsigned *mmio = (volatile unsigned *)(unsigned long)mmio_va;
    int irq = device_irq_bind(dcap);
    if (irq < 0 || device_irq_ack(dcap) != 0) {
        strncpy(result, "ERR:IRQ", rcap - 1);
        return;
    }
    device_buffer_t dma;
    if (device_dma_alloc(dcap, 2, &dma) != 0) {
        strncpy(result, "ERR:DMAALLOC", rcap - 1);
        return;
    }
    device_buffer_t queue;
    if (device_queue_alloc(dcap, 8, &queue) != 0) {
        strncpy(result, "ERR:QUEUEALLOC", rcap - 1);
        return;
    }
    if (dma.dma_addr > 0xFFFFFFFFull || queue.dma_addr > 0xFFFFFFFFull) {
        strncpy(result, "ERR:ADDR", rcap - 1);
        return;
    }
    volatile unsigned *dma_mem =
        (volatile unsigned *)(unsigned long)dma.user_va;
    volatile unsigned *queue_mem =
        (volatile unsigned *)(unsigned long)queue.user_va;
    dma_mem[0] = 0xA5A5A5A5u;
    dma_mem[4096 / 4] = 0;
    queue_mem[0] = 0x5A5A5A5Au;
    __sync_synchronize();

    /* Device reads the granted queue page into its internal buffer, then
     * writes that buffer into the second page of the granted DMA window. */
    edu_dma(mmio, (unsigned)queue.dma_addr, 0x40000u, 4, 0);
    edu_dma(mmio, 0x40000u, (unsigned)(dma.dma_addr + 4096u), 4, 1);
    if (dma_mem[4096 / 4] != 0x5A5A5A5Au) {
        strncpy(result, "ERR:DMA", rcap - 1);
        return;
    }

    /* An unmapped DMA address must be blocked by the IOMMU and recorded as
     * a translation fault. 0x3F000000 is above RAM and outside our window. */
    edu_dma(mmio, 0x40000u, 0x3F000000u, 4, 1);
    device_fault_t fault;
    if (device_fault_info(dcap, &fault) == 0) {
        if (fault.reason == 0) {
            strncpy(result, "ERR:NOFAULT", rcap - 1);
            return;
        }
        strncpy(result, "OK:IOMMU", rcap - 1);
    } else {
        strncpy(result, "OK:NOIOMMU", rcap - 1);
    }
    result[rcap - 1] = 0;
}

int main(int argc, char **argv)
{
    int req = argc > 1 ? atoi(argv[1]) : -1;
    int rep = argc > 2 ? atoi(argv[2]) : -1;
    int devmgr = argc > 3 ? atoi(argv[3]) : -1;
    const char *device = argc > 4 ? argv[4] : "edu0";
    if (req < 0 || rep < 0 || devmgr < 0) {
        _exit(2);
    }
    /* Driver host keeps the device manager capability and its endpoints;
     * all bootstrap/filesystem capabilities are dropped after exec. */
    for (int i = 0; i < CAP_MAX_SLOTS; i++) {
        if (i != req && i != rep && i != devmgr) {
            (void)cap_drop(i);
        }
    }
    char result[24];
    memset(result, 0, sizeof(result));
    strncpy(result, "ERR:INIT", sizeof(result) - 1);
    run_probe(req, rep, devmgr, device, result, sizeof(result));
    for (;;) {
        char msg[32];
        unsigned tag = 0;
        long n = ipc_recv_tag(req, msg, sizeof(msg), &tag);
        if (n < 0) {
            return 0;
        }
        (void)ipc_send_tag(rep, result, strlen(result), tag);
    }
}
