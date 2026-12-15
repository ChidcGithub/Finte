/* arm64 PCIe ECAM discovery and device-manager hooks for the allowlisted
 * QEMU edu test device, backed by the SMMUv3 DMA-window driver. */
#include "finte/finte.h"
#include "finte/device.h"
#include "finte/platform.h"
#include "smmu.h"

#define PCI_VENDOR_EDU 0x1234u
#define PCI_DEVICE_EDU 0x11e8u

static const fplatform_info_t *arm64_platform(void)
{
    const fplatform_info_t *pi = finte_platform_info();
    return (pi && pi->initialized) ? pi : NULL;
}

static int arm64_pcie_ready(const fplatform_info_t *pi)
{
    if (!pi || !pi->pcie_ecam_base || !pi->pcie_ecam_size) {
        return 0;
    }
    if (pi->pcie_ecam_base >= 0x100000000ull ||
        pi->pcie_ecam_size > 0x100000000ull - pi->pcie_ecam_base ||
        pi->pcie_ecam_size < (1024u * 1024u)) {
        return 0;
    }
    return 1;
}

static uint32_t pci_cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!arm64_pcie_ready(pi) || bus >= (pi->pcie_ecam_size >> 20)) {
        return 0xFFFFFFFFu;
    }
    uint64_t addr = pi->pcie_ecam_base + ((uint64_t)bus << 20) +
                    ((uint64_t)dev << 15) + ((uint64_t)fn << 12) +
                    (uint64_t)(off & 0xFCu);
    if (addr + 4u > pi->pcie_ecam_base + pi->pcie_ecam_size) {
        return 0xFFFFFFFFu;
    }
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static void pci_cfg_write(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                          uint32_t value)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!arm64_pcie_ready(pi) || bus >= (pi->pcie_ecam_size >> 20)) {
        return;
    }
    uint64_t addr = pi->pcie_ecam_base + ((uint64_t)bus << 20) +
                    ((uint64_t)dev << 15) + ((uint64_t)fn << 12) +
                    (uint64_t)(off & 0xFCu);
    if (addr + 4u > pi->pcie_ecam_base + pi->pcie_ecam_size) {
        return;
    }
    *(volatile uint32_t *)(uintptr_t)addr = value;
}

static void pci_command_bits(uint8_t bus, uint8_t dev, uint8_t fn,
                             uint32_t set, uint32_t clear)
{
    uint32_t cmd = pci_cfg_read(bus, dev, fn, 0x04);
    cmd = (cmd & ~clear) | set;
    pci_cfg_write(bus, dev, fn, 0x04, cmd);
}

static int arm64_has_iommu_stream(const fplatform_info_t *pi, uint8_t bus,
                                  uint8_t dev, uint8_t fn, uint32_t *sid)
{
    if (!pi || !pi->has_smmu) {
        return 0;
    }
    if (!pi->smmu_probed) {
        return -1; /* SMMU advertised but probe failed: fail closed */
    }
    if (!pi->pcie_iommu_map_present || pi->pcie_iommu_length == 0) {
        return -1;
    }
    uint32_t rid = ((uint32_t)bus << 8) | ((uint32_t)dev << 3) | fn;
    if (rid < pi->pcie_iommu_input_base ||
        rid - pi->pcie_iommu_input_base >= pi->pcie_iommu_length) {
        return -1;
    }
    uint64_t id = (uint64_t)pi->pcie_iommu_output_base +
                  (rid - pi->pcie_iommu_input_base);
    if (id > 0xFFFFu) {
        return -1;
    }
    if (sid) {
        *sid = (uint32_t)id;
    }
    return 1;
}

int finte_platform_device_scan(void)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!arm64_pcie_ready(pi) || !pi->pcie_mmio_base || !pi->pcie_mmio_size) {
        return 0;
    }
    uint32_t max_bus = (uint32_t)(pi->pcie_ecam_size >> 20);
    if (max_bus > 16u) {
        max_bus = 16u;
    }
    for (uint32_t bus = 0; bus < max_bus; bus++) {
        for (uint32_t dev = 0; dev < 32u; dev++) {
            uint32_t id0 = pci_cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0);
            if ((id0 & 0xFFFFu) == 0xFFFFu) {
                continue;
            }
            for (uint32_t fn = 0; fn < 8u; fn++) {
                uint32_t id = fn == 0
                                  ? id0
                                  : pci_cfg_read((uint8_t)bus, (uint8_t)dev,
                                                 (uint8_t)fn, 0);
                if ((id & 0xFFFFu) == 0xFFFFu) {
                    continue;
                }
                if ((id & 0xFFFFu) != PCI_VENDOR_EDU ||
                    (id >> 16) != PCI_DEVICE_EDU) {
                    continue;
                }
                uint32_t orig = pci_cfg_read((uint8_t)bus, (uint8_t)dev,
                                             (uint8_t)fn, 0x10);
                if (orig & 1u) {
                    continue; /* I/O BAR; no port-IO grant yet */
                }
                pci_cfg_write((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                              0xFFFFFFFFu);
                uint32_t mask = pci_cfg_read((uint8_t)bus, (uint8_t)dev,
                                             (uint8_t)fn, 0x10);
                pci_cfg_write((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                              orig);
                uint32_t size = (~(mask & ~0xFu)) + 1u;
                if (size == 0 || size > pi->pcie_mmio_size ||
                    size > (1024u * 1024u)) {
                    continue;
                }
                uint64_t base =
                    (pi->pcie_mmio_base + size - 1u) & ~((uint64_t)size - 1u);
                if (!base || base + size > pi->pcie_mmio_base +
                                   pi->pcie_mmio_size ||
                    base + size > 0x100000000ull) {
                    continue;
                }
                pci_cfg_write((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                              (orig & 0xFu) | (uint32_t)base);
                (void)finte_device_register(
                    "edu0", PCI_VENDOR_EDU, PCI_DEVICE_EDU, bus, dev, fn,
                    base, size, 0, 4);
                return 1;
            }
        }
    }
    return 0;
}

int finte_platform_device_claim(uint8_t bus, uint8_t dev, uint8_t fn)
{
    const fplatform_info_t *pi = arm64_platform();
    if (pi && pi->has_smmu) {
        uint32_t sid = 0;
        if (arm64_has_iommu_stream(pi, bus, dev, fn, &sid) <= 0) {
            return -1;
        }
    }
    /* Memory-space decode + bus-master enable for the claimed device. */
    pci_command_bits(bus, dev, fn, 0x6u, 0);
    return 0;
}

void finte_platform_device_release(uint8_t bus, uint8_t dev, uint8_t fn)
{
    pci_command_bits(bus, dev, fn, 0, 0x4u);
}

int finte_platform_device_reset(uint8_t bus, uint8_t dev, uint8_t fn)
{
    pci_command_bits(bus, dev, fn, 0, 0x4u);
    pci_command_bits(bus, dev, fn, 0x6u, 0);
    return 0;
}

int finte_platform_device_iommu_window(uint8_t bus, uint8_t dev, uint8_t fn,
                                       uint64_t phys1, uint64_t size1,
                                       uint64_t phys2, uint64_t size2)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!pi || !pi->has_smmu) {
        return 1; /* no SMMU on this platform */
    }
    uint32_t sid = 0;
    int mapped = arm64_has_iommu_stream(pi, bus, dev, fn, &sid);
    if (mapped <= 0) {
        return -1;
    }
    return finte_smmu_arm64_assign_window(sid, phys1, size1, phys2, size2) == 0
               ? 0
               : -1;
}

void finte_platform_device_iommu_revoke(uint8_t bus, uint8_t dev, uint8_t fn)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!pi || !pi->has_smmu) {
        return;
    }
    uint32_t sid = 0;
    if (arm64_has_iommu_stream(pi, bus, dev, fn, &sid) == 1) {
        finte_smmu_arm64_revoke(sid);
    }
}

int finte_platform_device_iommu_fault(uint8_t bus, uint8_t dev, uint8_t fn,
                                      uint64_t *addr, uint32_t *reason)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!pi || !pi->has_smmu) {
        return -1;
    }
    uint32_t sid = 0;
    if (arm64_has_iommu_stream(pi, bus, dev, fn, &sid) != 1) {
        return -1;
    }
    return finte_smmu_arm64_fault_status(sid, addr, reason);
}
