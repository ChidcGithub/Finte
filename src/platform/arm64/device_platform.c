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

static int pci_bus_in_range(const fplatform_info_t *pi, uint8_t bus)
{
    return bus >= pi->pcie_bus_start && bus <= pi->pcie_bus_end &&
           (uint64_t)(bus - pi->pcie_bus_start) <
               (pi->pcie_ecam_size >> 20);
}

static uint32_t pci_cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!arm64_pcie_ready(pi) || !pci_bus_in_range(pi, bus)) {
        return 0xFFFFFFFFu;
    }
    uint64_t addr = pi->pcie_ecam_base +
                    ((uint64_t)(bus - pi->pcie_bus_start) << 20) +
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
    if (!arm64_pcie_ready(pi) || !pci_bus_in_range(pi, bus)) {
        return;
    }
    uint64_t addr = pi->pcie_ecam_base +
                    ((uint64_t)(bus - pi->pcie_bus_start) << 20) +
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
                                  uint8_t dev, uint8_t fn,
                                  uint32_t *smmu_index, uint32_t *sid)
{
    if (smmu_index) {
        *smmu_index = 0;
    }
    if (sid) {
        *sid = 0;
    }
    if (!pi || pi->smmu_count == 0) {
        return 0; /* no SMMU on this platform */
    }
    if (pi->pcie_iommu_map_count == 0) {
        return -1; /* SMMU advertised but no PCIe ID mapping: fail closed */
    }
    uint32_t rid = ((uint32_t)bus << 8) | ((uint32_t)dev << 3) | fn;
    for (uint32_t i = 0; i < pi->pcie_iommu_map_count; i++) {
        const fplatform_pcie_iommu_map_t *m = &pi->pcie_iommu_maps[i];
        if (!m->length || m->smmu_index >= pi->smmu_count) {
            continue;
        }
        if (rid < m->input_base || rid - m->input_base >= m->length) {
            continue;
        }
        const fplatform_smmu_t *si = &pi->smmus[m->smmu_index];
        if (!si->probed) {
            return -1; /* target SMMU probe failed: fail closed */
        }
        uint32_t sid_bits = si->idr1 & 0x3Fu;
        if (sid_bits < FPLATFORM_SMMU_SID_MIN ||
            sid_bits > FPLATFORM_SMMU_SID_MAX) {
            return -1;
        }
        uint64_t id = (uint64_t)m->output_base +
                      (uint64_t)(rid - m->input_base);
        if (id >= (1ull << sid_bits)) {
            return -1;
        }
        if (smmu_index) {
            *smmu_index = m->smmu_index;
        }
        if (sid) {
            *sid = (uint32_t)id;
        }
        return 1;
    }
    return -1;
}

int finte_platform_device_scan(void)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!arm64_pcie_ready(pi) || !pi->pcie_mmio_base || !pi->pcie_mmio_size) {
        return 0;
    }
    uint32_t bus_lo = pi->pcie_bus_start;
    uint32_t bus_hi = pi->pcie_bus_end;
    if (bus_hi < bus_lo) {
        bus_hi = bus_lo;
    }
    uint32_t bus_count = bus_hi - bus_lo + 1u;
    uint64_t ecam_buses = pi->pcie_ecam_size >> 20;
    if (ecam_buses < bus_count) {
        bus_count = (uint32_t)ecam_buses;
    }
    if (bus_count > 64u) {
        bus_count = 64u;
    }
    for (uint32_t bi = 0; bi < bus_count; bi++) {
        uint32_t bus = bus_lo + bi;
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
    if (pi && pi->smmu_count) {
        uint32_t smmu_idx = 0;
        uint32_t sid = 0;
        if (arm64_has_iommu_stream(pi, bus, dev, fn, &smmu_idx, &sid) <= 0) {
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
    if (!pi || pi->smmu_count == 0) {
        return 1; /* no SMMU on this platform */
    }
    uint32_t smmu_idx = 0;
    uint32_t sid = 0;
    int mapped = arm64_has_iommu_stream(pi, bus, dev, fn, &smmu_idx, &sid);
    if (mapped <= 0) {
        return -1;
    }
    return finte_smmu_arm64_assign_window(smmu_idx, sid, phys1, size1, phys2,
                                          size2) == 0
               ? 0
               : -1;
}

void finte_platform_device_iommu_revoke(uint8_t bus, uint8_t dev, uint8_t fn)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!pi || pi->smmu_count == 0) {
        return;
    }
    uint32_t smmu_idx = 0;
    uint32_t sid = 0;
    if (arm64_has_iommu_stream(pi, bus, dev, fn, &smmu_idx, &sid) == 1) {
        finte_smmu_arm64_revoke(smmu_idx, sid);
    }
}

int finte_platform_device_iommu_fault(uint8_t bus, uint8_t dev, uint8_t fn,
                                      uint64_t *addr, uint32_t *reason)
{
    const fplatform_info_t *pi = arm64_platform();
    if (!pi || pi->smmu_count == 0) {
        return -1;
    }
    uint32_t smmu_idx = 0;
    uint32_t sid = 0;
    if (arm64_has_iommu_stream(pi, bus, dev, fn, &smmu_idx, &sid) != 1) {
        return -1;
    }
    return finte_smmu_arm64_fault_status(smmu_idx, sid, addr, reason);
}
