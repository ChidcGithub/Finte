/* Bounded Flattened Device Tree (FDT/DTB) parser for platform discovery.
 *
 * Walks the flattened structure block once, keeping a bounded node stack.
 * Only fields needed by Finte's early platform snapshot are recognized:
 * model, root cells, memory, PL011, GICv2/GICv3, SMMUv3, virtio-mmio,
 * generic timer interrupts, PSCI method/function IDs and CPU nodes.
 * Malformed/truncated trees are rejected without modifying the caller's
 * snapshot (the parser works on a temporary copy and commits on success). */
#include "finte/platform.h"
#include "finte/base.h"

#define FDT_MAGIC 0xD00DFEEDu
#define FDT_BEGIN_NODE 1u
#define FDT_END_NODE 2u
#define FDT_PROP 3u
#define FDT_NOP 4u
#define FDT_END 9u

#define FDT_MAX_DEPTH 8
#define FDT_REG_MAX 32
#define FDT_INTR_MAX 64
#define FDT_RANGES_MAX 64
#define FDT_IOMMU_MAP_MAX 128
#define FDT_NAME_MAX 32

#define CF_GIC3 (1u << 0)
#define CF_GIC2 (1u << 1)
#define CF_PL011 (1u << 2)
#define CF_SMMU3 (1u << 3)
#define CF_GIC_ITS (1u << 4)
#define CF_VIRTIO_MMIO (1u << 5)
#define CF_PCIE (1u << 6)

typedef struct fdt_frame {
    char name[FDT_NAME_MAX];
    uint32_t compat;
    uint32_t phandle;
    uint32_t reg_len;
    uint8_t reg[FDT_REG_MAX];
    uint32_t intr_len;
    uint8_t intr[FDT_INTR_MAX];
    uint32_t ranges_len;
    uint8_t ranges[FDT_RANGES_MAX];
    uint32_t iommu_map_len;
    uint8_t iommu_map[FDT_IOMMU_MAP_MAX];
} fdt_frame_t;

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int str_has_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        if (*s != *prefix) {
            return 0;
        }
        s++;
        prefix++;
    }
    return 1;
}

static int strlist_has(const uint8_t *data, uint32_t len, const char *needle)
{
    uint32_t i = 0;
    while (i < len) {
        const char *s = (const char *)(data + i);
        uint32_t l = 0;
        while (i + l < len && s[l]) {
            l++;
        }
        if (i + l >= len) {
            break;
        }
        if (str_eq(s, needle)) {
            return 1;
        }
        i += l + 1u;
    }
    return 0;
}

static void copy_model(char *dst, size_t cap, const uint8_t *src, uint32_t len)
{
    size_t i = 0;
    if (!dst || cap == 0) {
        return;
    }
    while (i + 1 < cap && i < len && src[i]) {
        dst[i] = (char)src[i];
        i++;
    }
    dst[i] = 0;
}

static uint64_t read_cells(const uint8_t *p, uint32_t cells)
{
    uint64_t v = 0;
    if (cells > 2) {
        cells = 2;
    }
    for (uint32_t i = 0; i < cells; i++) {
        v = (v << 32) | be32(p + i * 4u);
    }
    return v;
}

static int reg_cells(const uint8_t *reg, uint32_t reg_len,
                     uint32_t addr_cells, uint32_t size_cells,
                     uint32_t index, uint64_t *base, uint64_t *size)
{
    uint32_t cells = addr_cells + size_cells;
    uint32_t offset;
    if (cells == 0 || addr_cells > 2 || size_cells > 2) {
        return 0;
    }
    offset = index * cells * 4u;
    if (index > 8u || offset + cells * 4u > reg_len) {
        return 0;
    }
    *base = read_cells(reg + offset, addr_cells);
    *size = size_cells ? read_cells(reg + offset + addr_cells * 4u,
                                    size_cells)
                       : 0;
    return 1;
}

static int node_is_cpu(const char *name)
{
    return str_eq(name, "cpu") || str_has_prefix(name, "cpu@");
}

static uint32_t timer_irq_from_dt(const uint8_t *intr, uint32_t len)
{
    uint32_t entries = len / 12u;
    if (entries == 0) {
        return 0;
    }
    if (entries > 4u) {
        entries = 4u;
    }
    for (uint32_t i = 0; i < entries; i++) {
        const uint8_t *e = intr + i * 12u;
        uint32_t type = be32(e);
        uint32_t num = be32(e + 4u);
        if (type == 1u && num == 14u) { /* non-secure EL1 physical PPI */
            return 16u + num;
        }
    }
    if (entries >= 2u) {
        uint32_t type = be32(intr + 12u);
        uint32_t num = be32(intr + 16u);
        if (type == 1u) {
            return 16u + num;
        }
        if (type == 0u) {
            return 32u + num;
        }
    }
    return 0;
}

int finte_platform_parse_fdt(const void *dtb, size_t len, fplatform_info_t *out)
{
    const uint8_t *b = (const uint8_t *)dtb;
    if (!b || !out || len < 40u || be32(b) != FDT_MAGIC) {
        return -1;
    }
    uint32_t totalsize = be32(b + 4);
    uint32_t off_struct = be32(b + 8);
    uint32_t off_strings = be32(b + 12);
    uint32_t version = be32(b + 20);
    uint32_t last_comp = be32(b + 24);
    uint32_t size_strings = be32(b + 32);
    uint32_t size_struct = be32(b + 36);
    if (totalsize < 40u || totalsize > len ||
        version < 16u || last_comp > 17u ||
        off_struct < 40u || off_struct > totalsize ||
        off_strings < 40u || off_strings > totalsize ||
        size_strings == 0 || size_struct == 0 ||
        (uint64_t)off_strings + size_strings > totalsize ||
        (uint64_t)off_struct + size_struct > totalsize) {
        return -2;
    }

    fplatform_info_t tmp = *out;
    uint32_t vcount = 0;
    uint32_t pos = off_struct;
    uint32_t end = off_struct + size_struct;
    fdt_frame_t stack[FDT_MAX_DEPTH];
    uint32_t depth = 0;
    uint32_t addr_cells = 2;
    uint32_t size_cells = 2;
    uint32_t cpus = 0;
    uint32_t smmu_phandles[FPLATFORM_MAX_SMMUS];
    uint32_t map_phandles[FPLATFORM_MAX_PCIE_IOMMU_MAPS];
    for (uint32_t i = 0; i < FPLATFORM_MAX_SMMUS; i++) {
        smmu_phandles[i] = 0;
    }
    for (uint32_t i = 0; i < FPLATFORM_MAX_PCIE_IOMMU_MAPS; i++) {
        map_phandles[i] = 0;
    }
    int finished = 0;

    while (pos + 4u <= end) {
        uint32_t tok = be32(b + pos);
        pos += 4u;
        if (tok == FDT_NOP) {
            continue;
        }
        if (tok == FDT_END) {
            finished = 1;
            break;
        }
        if (tok == FDT_BEGIN_NODE) {
            if (depth >= FDT_MAX_DEPTH || pos >= end) {
                return -3;
            }
            uint32_t nstart = pos;
            while (pos < end && b[pos]) {
                pos++;
            }
            if (pos >= end) {
                return -3;
            }
            fdt_frame_t *f = &stack[depth];
            uint32_t i = 0;
            while (i + 1u < FDT_NAME_MAX && nstart + i < pos) {
                f->name[i] = (char)b[nstart + i];
                i++;
            }
            f->name[i] = 0;
            f->compat = 0;
            f->phandle = 0;
            f->reg_len = 0;
            f->intr_len = 0;
            f->ranges_len = 0;
            f->iommu_map_len = 0;
            if (depth >= 1 && str_eq(stack[depth - 1u].name, "cpus") &&
                node_is_cpu(f->name)) {
                cpus++;
            }
            pos = (pos + 4u) & ~3u;
            depth++;
            continue;
        }
        if (tok == FDT_END_NODE) {
            if (depth == 0) {
                return -3;
            }
            fdt_frame_t *f = &stack[depth - 1u];
            uint64_t base = 0, size = 0;
            if (depth == 2u && str_has_prefix(f->name, "memory") &&
                f->reg_len >= 4u) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base && size) {
                    tmp.ram_base = base;
                    tmp.ram_size = size;
                }
            }
            if (depth == 2u && str_has_prefix(f->name, "timer") &&
                f->intr_len >= 12u) {
                uint32_t irq = timer_irq_from_dt(f->intr, f->intr_len);
                if (irq) {
                    tmp.timer_irq = irq;
                }
            }
            if (f->compat & CF_PL011) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base) {
                    tmp.uart_base = base;
                    tmp.uart_size = size ? size : 0x1000ull;
                }
            }
            if (f->compat & CF_GIC3) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base) {
                    tmp.gicd_base = base;
                    tmp.gicd_size = size;
                }
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 1,
                              &base, &size) && base) {
                    tmp.gicr_base = base;
                    tmp.gicr_size = size;
                }
                tmp.gic_version = 3;
                tmp.gicc_base = 0;
                tmp.gicc_size = 0;
                if (!tmp.gicr_stride) {
                    tmp.gicr_stride = 0x20000ull;
                }
            } else if (f->compat & CF_GIC2) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base) {
                    tmp.gicd_base = base;
                    tmp.gicd_size = size;
                }
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 1,
                              &base, &size) && base) {
                    tmp.gicc_base = base;
                    tmp.gicc_size = size;
                }
                tmp.gicr_base = 0;
                tmp.gicr_size = 0;
                tmp.gic_version = 2;
            }
            if (f->compat & CF_SMMU3) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base) {
                    if (tmp.smmu_count >= FPLATFORM_MAX_SMMUS) {
                        return -7;
                    }
                    fplatform_smmu_t *si = &tmp.smmus[tmp.smmu_count];
                    finte_memset(si, 0, sizeof(*si));
                    si->base = base;
                    si->size = size ? size : 0x20000ull;
                    si->discovery = FPLATFORM_SMMU_DTB;
                    /* QEMU/DT SMMUv3 nodes list up to four wired SPI
                     * lines in EVTQ, PRIQ, CMD_SYNC, GERROR order. A
                     * combined line repeats the same INTID. */
                    uint32_t irqs[4] = { 0, 0, 0, 0 };
                    for (uint32_t k = 0; k < 4u; k++) {
                        uint32_t off = k * 12u;
                        if (off + 8u > f->intr_len) {
                            break;
                        }
                        uint32_t irq_type = be32(f->intr + off);
                        uint32_t irq_num = be32(f->intr + off + 4u);
                        if (irq_type != 0u || irq_num >= 990u) {
                            continue;
                        }
                        irqs[k] = irq_num + 32u; /* SPI -> INTID */
                    }
                    si->event_irq = irqs[0];
                    si->pri_irq = irqs[1];
                    si->sync_irq = irqs[2];
                    si->gerr_irq = irqs[3];
                    smmu_phandles[tmp.smmu_count] = f->phandle;
                    tmp.smmu_count++;
                }
            }
            if (f->compat & CF_PCIE) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base) {
                    tmp.pcie_ecam_base = base;
                    tmp.pcie_ecam_size = size;
                    uint64_t buses = size >> 20;
                    if (buses > 256u) {
                        buses = 256u;
                    }
                    if (buses) {
                        tmp.pcie_bus_start = 0;
                        tmp.pcie_bus_end = (uint32_t)(buses - 1u);
                    }
                }
                uint32_t entry_cells = 3u + addr_cells + size_cells;
                uint32_t entry_bytes = entry_cells * 4u;
                if (entry_cells > 0 && f->ranges_len >= entry_bytes) {
                    for (uint32_t off = 0;
                         off + entry_bytes <= f->ranges_len;
                         off += entry_bytes) {
                        uint32_t child_hi = be32(f->ranges + off);
                        if ((child_hi & 0x03000000u) != 0x02000000u) {
                            continue;
                        }
                        uint64_t pbase = 0, psize = 0;
                        for (uint32_t c = 0; c < addr_cells; c++) {
                            pbase = (pbase << 32) |
                                    be32(f->ranges + off + 12u + c * 4u);
                        }
                        for (uint32_t c = 0; c < size_cells; c++) {
                            psize = (psize << 32) |
                                    be32(f->ranges + off + 12u +
                                         addr_cells * 4u + c * 4u);
                        }
                        if (pbase && psize &&
                            pbase + psize <= 0x100000000ull) {
                            if (!tmp.pcie_mmio_base) {
                                tmp.pcie_mmio_base = pbase;
                                tmp.pcie_mmio_size = psize;
                            }
                        }
                    }
                }
                for (uint32_t off = 0;
                     off + 16u <= f->iommu_map_len &&
                     tmp.pcie_iommu_map_count < FPLATFORM_MAX_PCIE_IOMMU_MAPS;
                     off += 16u) {
                    const uint8_t *m = f->iommu_map + off;
                    uint32_t length = be32(m + 12u);
                    if (!length) {
                        continue;
                    }
                    uint32_t idx = tmp.pcie_iommu_map_count;
                    tmp.pcie_iommu_maps[idx].input_base = be32(m);
                    tmp.pcie_iommu_maps[idx].output_base = be32(m + 8u);
                    tmp.pcie_iommu_maps[idx].length = length;
                    tmp.pcie_iommu_maps[idx].smmu_index = 0;
                    map_phandles[idx] = be32(m + 4u);
                    tmp.pcie_iommu_map_count++;
                }
            }
            if (f->compat & CF_VIRTIO_MMIO) {
                if (reg_cells(f->reg, f->reg_len, addr_cells, size_cells, 0,
                              &base, &size) && base &&
                    vcount < FPLATFORM_MAX_VIRTIO_MMIO) {
                    tmp.virtio_mmio[vcount].base = base;
                    tmp.virtio_mmio[vcount].size = size ? size : 0x200ull;
                    vcount++;
                }
            }
            depth--;
            continue;
        }
        if (tok == FDT_PROP) {
            if (depth == 0 || pos + 8u > end) {
                return -4;
            }
            uint32_t plen = be32(b + pos);
            uint32_t nameoff = be32(b + pos + 4u);
            pos += 8u;
            if (plen > end - pos || pos + plen + 3u < pos) {
                return -4;
            }
            if (nameoff >= size_strings) {
                return -4;
            }
            uint32_t npos = off_strings + nameoff;
            uint32_t nend = off_strings + size_strings;
            while (npos < nend && b[npos]) {
                npos++;
            }
            if (npos >= nend) {
                return -4;
            }
            const char *pname = (const char *)(b + off_strings + nameoff);
            const uint8_t *pdata = b + pos;
            fdt_frame_t *f = &stack[depth - 1u];
            if (str_eq(pname, "compatible")) {
                if (strlist_has(pdata, plen, "arm,gic-v3")) {
                    f->compat |= CF_GIC3;
                }
                if (strlist_has(pdata, plen, "arm,gic-v3-its")) {
                    f->compat |= CF_GIC_ITS;
                }
                if (strlist_has(pdata, plen, "arm,gic-400") ||
                    strlist_has(pdata, plen, "arm,cortex-a15-gic")) {
                    f->compat |= CF_GIC2;
                }
                if (strlist_has(pdata, plen, "arm,pl011")) {
                    f->compat |= CF_PL011;
                }
                if (strlist_has(pdata, plen, "arm,smmu-v3")) {
                    f->compat |= CF_SMMU3;
                }
                if (strlist_has(pdata, plen, "virtio,mmio")) {
                    f->compat |= CF_VIRTIO_MMIO;
                }
                if (strlist_has(pdata, plen, "pci-host-ecam-generic")) {
                    f->compat |= CF_PCIE;
                }
            } else if (str_eq(pname, "phandle") ||
                       str_eq(pname, "linux,phandle")) {
                if (plen >= 4u) {
                    f->phandle = be32(pdata);
                }
            } else if (str_eq(pname, "ranges")) {
                uint32_t n = plen < FDT_RANGES_MAX ? plen : FDT_RANGES_MAX;
                for (uint32_t i = 0; i < n; i++) {
                    f->ranges[i] = pdata[i];
                }
                f->ranges_len = n;
            } else if (str_eq(pname, "iommu-map")) {
                uint32_t n = plen < FDT_IOMMU_MAP_MAX ? plen
                                                      : FDT_IOMMU_MAP_MAX;
                for (uint32_t i = 0; i < n; i++) {
                    f->iommu_map[i] = pdata[i];
                }
                f->iommu_map_len = n;
            } else if (str_eq(pname, "reg")) {
                uint32_t n = plen < FDT_REG_MAX ? plen : FDT_REG_MAX;
                for (uint32_t i = 0; i < n; i++) {
                    f->reg[i] = pdata[i];
                }
                f->reg_len = n;
            } else if (str_eq(pname, "interrupts") && f->intr_len == 0) {
                uint32_t n = plen < FDT_INTR_MAX ? plen : FDT_INTR_MAX;
                for (uint32_t i = 0; i < n; i++) {
                    f->intr[i] = pdata[i];
                }
                f->intr_len = n;
            } else if (str_eq(pname, "model") && depth == 1u) {
                copy_model(tmp.model, sizeof(tmp.model), pdata, plen);
            } else if (depth == 1u && plen >= 4u &&
                       str_eq(pname, "#address-cells")) {
                addr_cells = be32(pdata);
                if (addr_cells == 0 || addr_cells > 2) {
                    return -5;
                }
            } else if (depth == 1u && plen >= 4u &&
                       str_eq(pname, "#size-cells")) {
                size_cells = be32(pdata);
                if (size_cells > 2) {
                    return -5;
                }
            } else if (depth == 2u &&
                       str_has_prefix(stack[1].name, "psci")) {
                if (str_eq(pname, "method") && plen >= 3u) {
                    if (pdata[0] == 'h' && pdata[1] == 'v' &&
                        pdata[2] == 'c') {
                        tmp.psci_method = FPLATFORM_PSCI_HVC;
                    } else if (pdata[0] == 's' && pdata[1] == 'm' &&
                               pdata[2] == 'c') {
                        tmp.psci_method = FPLATFORM_PSCI_SMC;
                    }
                } else if (str_eq(pname, "cpu_on") && plen >= 4u) {
                    tmp.psci_cpu_on = be32(pdata);
                } else if (str_eq(pname, "system_off") && plen >= 4u) {
                    tmp.psci_system_off = be32(pdata);
                }
            }
            pos = (pos + plen + 3u) & ~3u;
            continue;
        }
        return -5;
    }
    if (!finished || depth != 0) {
        return -6;
    }
    if (cpus) {
        tmp.cpu_count = cpus;
    }
    /* Resolve PCIe iommu-map entries to discovered SMMU instances. Entries
     * that reference an unknown phandle are dropped so affected RIDs fail
     * closed at claim time rather than falling back to pass-through. */
    uint32_t valid_maps = 0;
    for (uint32_t i = 0; i < tmp.pcie_iommu_map_count; i++) {
        if (!map_phandles[i]) {
            continue;
        }
        for (uint32_t j = 0; j < tmp.smmu_count; j++) {
            if (smmu_phandles[j] && smmu_phandles[j] == map_phandles[i]) {
                tmp.pcie_iommu_maps[valid_maps] = tmp.pcie_iommu_maps[i];
                tmp.pcie_iommu_maps[valid_maps].smmu_index = j;
                valid_maps++;
                break;
            }
        }
    }
    tmp.pcie_iommu_map_count = valid_maps;
    tmp.virtio_mmio_count = vcount;
    tmp.sources |= FPLATFORM_SRC_FDT;
    *out = tmp;
    return 0;
}
