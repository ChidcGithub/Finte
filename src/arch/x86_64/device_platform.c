/* x86_64 platform device discovery and resource hooks for the device manager.
 *
 * Only explicitly non-critical, allowlisted devices are exposed to
 * user-space drivers. Currently this is the QEMU edu test device used by the
 * VT-d and driver-host tests. */
#include "finte/finte.h"
#include "hal_x86.h"
#include "iommu.h"

#define PCI_CONFIG_ADDR 0xCF8
#define PCI_CONFIG_DATA 0xCFC
#define EDU_VENDOR 0x1234u
#define EDU_DEVICE 0x11e8u

static inline void outl(uint16_t port, uint32_t v)
{
    __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)dev << 11) | ((uint32_t)fn << 8) |
                    (off & 0xFCu);
    outl(PCI_CONFIG_ADDR, addr);
    return inl(PCI_CONFIG_DATA);
}

static void pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                        uint32_t value)
{
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)dev << 11) | ((uint32_t)fn << 8) |
                    (off & 0xFCu);
    outl(PCI_CONFIG_ADDR, addr);
    outl(PCI_CONFIG_DATA, value);
}

static void pci_set_command_bits(uint8_t bus, uint8_t dev, uint8_t fn,
                                 uint32_t set, uint32_t clear)
{
    uint32_t cmd = pci_read32(bus, dev, fn, 0x04);
    cmd = (cmd & ~clear) | set;
    pci_write32(bus, dev, fn, 0x04, cmd);
}

int finte_platform_device_scan(void)
{
    for (uint32_t bus = 0; bus < 16; bus++) {
        for (uint32_t dev = 0; dev < 32; dev++) {
            uint32_t id0 = pci_read32((uint8_t)bus, (uint8_t)dev, 0, 0);
            if ((id0 & 0xFFFFu) == 0xFFFFu) {
                continue;
            }
            for (uint32_t fn = 0; fn < 8; fn++) {
                uint32_t id = fn == 0 ? id0
                                      : pci_read32((uint8_t)bus, (uint8_t)dev,
                                                   (uint8_t)fn, 0);
                if ((id & 0xFFFFu) == 0xFFFFu) {
                    continue;
                }
                if ((id & 0xFFFFu) != EDU_VENDOR ||
                    (id >> 16) != EDU_DEVICE) {
                    continue;
                }
                uint32_t orig = pci_read32((uint8_t)bus, (uint8_t)dev,
                                           (uint8_t)fn, 0x10);
                if (orig & 1u) {
                    continue; /* I/O BAR; needs port-IO grant support */
                }
                pci_write32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                            0xFFFFFFFFu);
                uint32_t mask = pci_read32((uint8_t)bus, (uint8_t)dev,
                                           (uint8_t)fn, 0x10);
                pci_write32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                            orig);
                uint64_t bar = orig & ~0xFu;
                if (((orig >> 1) & 3u) == 2u) {
                    uint32_t hi = pci_read32((uint8_t)bus, (uint8_t)dev,
                                             (uint8_t)fn, 0x14);
                    bar |= (uint64_t)hi << 32;
                }
                uint32_t size = (~(mask & ~0xFu)) + 1u;
                if (size == 0 || size > (1024u * 1024u)) {
                    continue;
                }
                uint32_t irq = pci_read32((uint8_t)bus, (uint8_t)dev,
                                          (uint8_t)fn, 0x3C) & 0xFFu;
                (void)finte_device_register(
                    "edu0", EDU_VENDOR, EDU_DEVICE, bus, dev, fn, bar, size,
                    irq, 4);
                return 1;
            }
        }
    }
    return 0;
}

int finte_platform_device_claim(uint8_t bus, uint8_t dev, uint8_t fn)
{
    /* Memory-space decode + bus-master enable for the claimed device. */
    pci_set_command_bits(bus, dev, fn, 0x6u, 0);
    return 0;
}

void finte_platform_device_release(uint8_t bus, uint8_t dev, uint8_t fn)
{
    /* Quiesce DMA when the owner dies/releases: clear bus-master bit. */
    pci_set_command_bits(bus, dev, fn, 0, 0x4u);
}

int finte_platform_device_reset(uint8_t bus, uint8_t dev, uint8_t fn)
{
    pci_set_command_bits(bus, dev, fn, 0, 0x4u);
    pci_set_command_bits(bus, dev, fn, 0x6u, 0);
    return 0;
}

int finte_platform_device_iommu_window(uint8_t bus, uint8_t dev, uint8_t fn,
                                       uint64_t phys1, uint64_t size1,
                                       uint64_t phys2, uint64_t size2)
{
    finte_dma_region_t regions[2];
    size_t count = 0;
    if (phys1 && size1) {
        regions[count].phys = phys1;
        regions[count].size = size1;
        count++;
    }
    if (phys2 && size2) {
        regions[count].phys = phys2;
        regions[count].size = size2;
        count++;
    }
    if (count == 0) {
        finte_iommu_revoke_device(bus, dev, fn);
        return 0;
    }
    return finte_iommu_assign_window(bus, dev, fn, regions, count);
}

void finte_platform_device_iommu_revoke(uint8_t bus, uint8_t dev, uint8_t fn)
{
    finte_iommu_revoke_device(bus, dev, fn);
}

int finte_platform_device_iommu_fault(uint8_t bus, uint8_t dev, uint8_t fn,
                                      uint64_t *addr, uint32_t *reason)
{
    (void)bus;
    (void)dev;
    (void)fn;
    return finte_iommu_fault_status(addr, reason);
}
