/* Bounded ACPI RSDP/XSDT/RSDT discovery for arm64 platform information.
 * Parses MADT (GICD/GICR/GICC/CPU entries), SPCR (PL011 UART), MCFG (ECAM
 * window), IORT (SMMUv3 nodes + root-complex ID mappings) and a minimal FADT
 * DSDT resource-template scan for the PCIe MMIO window. No general ACPI/AML
 * interpreter is used; AML scanning is bounded and only extracts resource
 * descriptors from PCI0 buffers. */
#include "finte/platform.h"
#include "finte/base.h"

#define ACPI_MAX_TABLE_BYTES (1024u * 1024u)

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static int sig_eq(const uint8_t *p, const char *sig)
{
    for (int i = 0; i < 4; i++) {
        if (p[i] != (uint8_t)sig[i]) {
            return 0;
        }
    }
    return 1;
}

static int checksum_zero(const uint8_t *p, size_t len)
{
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    return sum == 0;
}

static int parse_madt(const uint8_t *tbl, uint32_t len, fplatform_info_t *out,
                      int *recognized)
{
    if (len < 44u) {
        return -1;
    }
    uint32_t off = 44u;
    uint32_t gicd_base = 0;
    uint32_t gicr_base = 0;
    uint32_t gicr_len = 0;
    uint32_t gicc_base = 0;
    uint32_t gicd_version = 0;
    uint32_t cpus = 0;
    uint32_t enabled_cpus = 0;

    while (off + 2u <= len) {
        uint8_t type = tbl[off];
        uint8_t elen = tbl[off + 1u];
        if (elen < 2u || off + elen > len) {
            return -2;
        }
        const uint8_t *e = tbl + off;
        if (type == 0u && elen >= 8u) {
            /* Processor Local APIC: flags at +4, enabled bit 0. */
            cpus++;
            if (le32(e + 4) & 1u) {
                enabled_cpus++;
            }
        } else if (type == 11u && elen >= 76u) {
            /* GICC: processor UID +4, flags +12, physical base +32,
             * redistributor base +60. */
            cpus++;
            if (le32(e + 12) & 1u) {
                enabled_cpus++;
            }
            uint64_t pb = le64(e + 32);
            if (pb && pb <= 0xFFFFFFFFull && !gicc_base) {
                gicc_base = (uint32_t)pb;
            }
            if (elen >= 68u) {
                uint64_t rb = le64(e + 60);
                if (rb && rb <= 0xFFFFFFFFull && !gicr_base) {
                    gicr_base = (uint32_t)rb;
                }
            }
        } else if (type == 12u && elen >= 17u) {
            /* GICD: physical base +8, version +20. */
            uint64_t pb = le64(e + 8);
            if (pb && pb <= 0xFFFFFFFFull) {
                gicd_base = (uint32_t)pb;
            }
            if (elen >= 21u) {
                gicd_version = e[20];
            }
        } else if (type == 14u && elen >= 16u) {
            /* GICR discovery range: base +4, length +12. */
            uint64_t rb = le64(e + 4);
            if (rb && rb <= 0xFFFFFFFFull) {
                gicr_base = (uint32_t)rb;
            }
            gicr_len = le32(e + 12);
        }
        off += elen;
    }
    if (off != len) {
        return -3;
    }
    if (gicd_base) {
        out->gicd_base = gicd_base;
        out->gicd_size = 0x10000ull;
    }
    if (gicr_base || gicd_version == 3u) {
        if (gicr_base) {
            out->gicr_base = gicr_base;
            out->gicr_size = gicr_len;
        }
        out->gicr_stride = 0x20000ull;
        out->gic_version = 3;
        out->gicc_base = 0;
        out->gicc_size = 0;
    } else if (gicd_base) {
        out->gic_version = 2;
        if (gicc_base) {
            out->gicc_base = gicc_base;
        } else {
            out->gicc_base = (uint64_t)gicd_base + 0x10000ull;
        }
        out->gicc_size = 0x10000ull;
        out->gicr_base = 0;
        out->gicr_size = 0;
    }
    if (cpus) {
        out->cpu_count = enabled_cpus ? enabled_cpus : cpus;
    }
    *recognized = 1;
    return 0;
}

static int parse_spcr(const uint8_t *tbl, uint32_t len, fplatform_info_t *out,
                      int *recognized)
{
    if (len < 52u) {
        return -1;
    }
    /* Interface type +36 (3 = ARM PL011); Generic Address Structure at +40,
     * memory-space address at +44. */
    uint8_t iface = tbl[36];
    uint8_t space = tbl[40];
    uint64_t addr = le64(tbl + 44);
    if (iface == 3 && space == 0 && addr) {
        out->uart_base = addr;
        out->uart_size = 0x1000ull;
        *recognized = 1;
    }
    return 0;
}

static int parse_mcfg(const uint8_t *tbl, uint32_t len, fplatform_info_t *out,
                      int *recognized)
{
    if (len < 44u || ((len - 44u) % 16u) != 0) {
        return -1;
    }
    uint32_t off = 44u;
    int found = 0;
    while (off + 16u <= len) {
        uint64_t base = le64(tbl + off);
        uint16_t seg = le16(tbl + off + 8u);
        uint8_t start = tbl[off + 10u];
        uint8_t end = tbl[off + 11u];
        off += 16u;
        if (end < start) {
            return -2;
        }
        uint64_t size = ((uint64_t)end - (uint64_t)start + 1u) << 20;
        if (!base) {
            continue;
        }
        /* Segment 0 covers the platform ECAM window used by the bounded
         * device enumeration; other segments are validated and ignored. */
        if (!found && seg == 0) {
            out->pcie_ecam_base = base;
            out->pcie_ecam_size = size;
            out->pcie_bus_start = start;
            out->pcie_bus_end = end;
            found = 1;
        }
    }
    if (found) {
        *recognized = 1;
    }
    return 0;
}

static int aml_pkg_length(const uint8_t *p, uint32_t avail, uint32_t *out_len,
                          uint32_t *out_bytes)
{
    if (avail == 0) {
        return -1;
    }
    uint8_t lead = p[0];
    uint32_t follow = ((uint32_t)lead >> 6) & 3u;
    if (avail < 1u + follow) {
        return -1;
    }
    uint32_t v;
    if (follow == 0) {
        v = (uint32_t)lead & 0x3Fu;
    } else {
        v = (uint32_t)lead & 0x0Fu;
        for (uint32_t i = 0; i < follow; i++) {
            v |= (uint32_t)p[1u + i] << (4u + i * 8u);
        }
    }
    *out_len = v;
    *out_bytes = 1u + follow;
    return 0;
}

static int aml_parse_buffer(const uint8_t *p, uint32_t len,
                            const uint8_t **data, uint32_t *dlen)
{
    if (len < 3u || p[0] != 0x11u) {
        return 0;
    }
    uint32_t pkg_len = 0, pkg_bytes = 0;
    if (aml_pkg_length(p + 1u, len - 1u, &pkg_len, &pkg_bytes) != 0) {
        return 0;
    }
    uint32_t content_start = 1u + pkg_bytes;
    uint32_t content_end = 1u + pkg_len;
    if (pkg_len < pkg_bytes + 2u || content_end > len ||
        content_start >= content_end) {
        return 0;
    }
    const uint8_t *t = p + content_start;
    uint32_t rem = content_end - content_start;
    uint64_t size = 0;
    uint32_t used = 0;
    switch (t[0]) {
    case 0x00:
        size = 0;
        used = 1;
        break;
    case 0x01:
        size = 1;
        used = 1;
        break;
    case 0x0A:
        if (rem < 2u) {
            return 0;
        }
        size = t[1];
        used = 2;
        break;
    case 0x0B:
        if (rem < 3u) {
            return 0;
        }
        size = (uint64_t)t[1] | ((uint64_t)t[2] << 8);
        used = 3;
        break;
    case 0x0C:
        if (rem < 5u) {
            return 0;
        }
        size = le32(t + 1u);
        used = 5;
        break;
    case 0x0E:
        if (rem < 9u) {
            return 0;
        }
        size = le64(t + 1u);
        used = 9;
        break;
    default:
        return 0;
    }
    if (size > 0xFFFFFFFFull || size > (uint64_t)(rem - used)) {
        return 0;
    }
    *data = t + used;
    *dlen = (uint32_t)size;
    return 1;
}

static void parse_aml_resources(const uint8_t *d, uint32_t len,
                                fplatform_info_t *out)
{
    uint32_t i = 0;
    while (i < len) {
        uint8_t tag = d[i];
        if (tag == 0x79u) {
            return;
        }
        if (tag & 0x80u) {
            if (i + 3u > len) {
                return;
            }
            uint32_t rlen = (uint32_t)le16(d + i + 1u);
            if (rlen > len - (i + 3u)) {
                return;
            }
            const uint8_t *b = d + i + 3u;
            if (tag == 0x87u && rlen >= 23u && b[0] == 0) {
                /* DWord Address Space, memory: min +7, max +11, len +19. */
                uint32_t min = le32(b + 7u);
                uint32_t max = le32(b + 11u);
                uint32_t rl = le32(b + 19u);
                if (rl == 0 && max >= min) {
                    rl = max - min + 1u;
                }
                if (min && rl &&
                    (uint64_t)min + (uint64_t)rl <= 0x100000000ull &&
                    (uint64_t)rl > out->pcie_mmio_size) {
                    out->pcie_mmio_base = min;
                    out->pcie_mmio_size = rl;
                }
            } else if (tag == 0x8Au && rlen >= 43u && b[0] == 0 &&
                       out->pcie_ecam_base == 0) {
                /* QWord Address Space fallback (e.g. RES0 ECAM window):
                 * min +11, max +19, len +35. */
                uint64_t min = le64(b + 11u);
                uint64_t max = le64(b + 19u);
                uint64_t rl = le64(b + 35u);
                if (rl == 0 && max >= min) {
                    rl = max - min + 1u;
                }
                if (min && min < 0x100000000ull && rl >= (1024u * 1024u) &&
                    rl <= (256u * 1024u * 1024u) &&
                    min + rl <= 0x100000000ull) {
                    out->pcie_ecam_base = min;
                    out->pcie_ecam_size = rl;
                    uint64_t buses = rl >> 20;
                    if (buses > 256u) {
                        buses = 256u;
                    }
                    out->pcie_bus_start = 0;
                    out->pcie_bus_end = (uint32_t)(buses - 1u);
                }
            }
            i += 3u + rlen;
        } else {
            uint32_t slen = (uint32_t)tag & 0x07u;
            if (slen > len - (i + 1u)) {
                return;
            }
            i += 1u + slen;
        }
    }
}

static void parse_dsdt_table(const uint8_t *tbl, fplatform_info_t *out)
{
    if (!tbl || !sig_eq(tbl, "DSDT")) {
        return;
    }
    uint32_t len = le32(tbl + 4u);
    if (len < 36u || len > ACPI_MAX_TABLE_BYTES ||
        !checksum_zero(tbl, len)) {
        return;
    }
    const uint8_t *a = tbl + 36u;
    uint32_t n = len - 36u;
    for (uint32_t off = 0; off + 6u <= n; off++) {
        if (a[off] != 0x5Bu || a[off + 1u] != 0x82u) {
            continue; /* ExtOpPrefix DeviceOp */
        }
        uint32_t plen = 0, pbytes = 0;
        if (aml_pkg_length(a + off + 2u, n - (off + 2u), &plen,
                           &pbytes) != 0) {
            continue;
        }
        uint32_t pkg_start = off + 2u;
        if (plen < pbytes + 4u || pkg_start + plen > n) {
            continue;
        }
        const uint8_t *name = a + pkg_start + pbytes;
        if (name[0] != 'P' || name[1] != 'C' || name[2] != 'I' ||
            name[3] != '0') {
            continue;
        }
        uint32_t body_start = pkg_start + pbytes + 4u;
        uint32_t body_end = pkg_start + plen;
        for (uint32_t j = body_start; j + 2u < body_end; j++) {
            if (a[j] != 0x11u) {
                continue;
            }
            const uint8_t *bd = NULL;
            uint32_t bl = 0;
            if (!aml_parse_buffer(a + j, body_end - j, &bd, &bl)) {
                continue;
            }
            parse_aml_resources(bd, bl, out);
        }
    }
}

static void parse_fadt_table(const uint8_t *tbl, uint32_t len,
                             fplatform_info_t *out)
{
    uint64_t dsdt = 0;
    if (len >= 148u) {
        dsdt = le64(tbl + 140u);
    }
    if (!dsdt && len >= 44u) {
        dsdt = le32(tbl + 40u);
    }
    if (dsdt) {
        parse_dsdt_table((const uint8_t *)(uintptr_t)dsdt, out);
    }
}

static int parse_iort(const uint8_t *tbl, uint32_t len, fplatform_info_t *out,
                      int *recognized)
{
    /* IORT header is the 36-byte ACPI header plus node count, node array
     * offset and 4 reserved bytes. Each node starts with type(1), length(2),
     * revision(1), identifier(4), mapping count(4), mapping offset(4); an
     * SMMUv3 node (type 4) carries its 64-bit base address at node offset 16
     * and its wired event GSIV at node offset 44 when present. Root-complex
     * nodes (type 2) map PCI RIDs to SMMU StreamIDs via ID mapping entries
     * (20 bytes each) at node-relative mapping_offset. */
    if (len < 48u) {
        return -1;
    }
    uint32_t nodes = le32(tbl + 36);
    uint32_t node_off = le32(tbl + 40);
    if (nodes == 0 || node_off < 48u || node_off > len) {
        return -1;
    }
    uint32_t smmu_pos[FPLATFORM_MAX_SMMUS];
    uint32_t smmu_count = 0;
    int found = 0;
    uint32_t pos = node_off;

    /* First pass validates the node array and collects SMMUv3 instances. */
    for (uint32_t i = 0; i < nodes; i++) {
        if (pos + 16u > len) {
            return -2;
        }
        uint8_t type = tbl[pos];
        uint16_t nlen = le16(tbl + pos + 1u);
        if (nlen < 16u || pos + nlen > len) {
            return -2;
        }
        if (type == 4u && nlen >= 24u) {
            uint64_t base = le64(tbl + pos + 16u);
            if (base) {
                if (smmu_count >= FPLATFORM_MAX_SMMUS) {
                    return -2;
                }
                fplatform_smmu_t *si = &out->smmus[smmu_count];
                finte_memset(si, 0, sizeof(*si));
                si->base = base;
                si->size = 0x20000ull;
                si->discovery = FPLATFORM_SMMU_IORT;
                if (nlen >= 48u) {
                    si->event_irq = le32(tbl + pos + 44u);
                }
                if (nlen >= 52u) {
                    si->pri_irq = le32(tbl + pos + 48u);
                }
                if (nlen >= 56u) {
                    si->gerr_irq = le32(tbl + pos + 52u);
                }
                if (nlen >= 60u) {
                    si->sync_irq = le32(tbl + pos + 56u);
                }
                smmu_pos[smmu_count] = pos;
                smmu_count++;
                found = 1;
            }
        }
        pos += nlen;
    }
    out->smmu_count = smmu_count;

    /* Second pass resolves root-complex ID mappings to SMMU instances. */
    out->pcie_iommu_map_count = 0;
    if (smmu_count) {
        pos = node_off;
        for (uint32_t i = 0; i < nodes; i++) {
            uint8_t type = tbl[pos];
            uint16_t nlen = le16(tbl + pos + 1u);
            if (type == 2u && nlen >= 36u) {
                uint32_t map_count = le32(tbl + pos + 8u);
                uint32_t map_off = le32(tbl + pos + 12u);
                if (map_count && map_off >= 16u &&
                    map_count <= 64u &&
                    (uint64_t)map_off + (uint64_t)map_count * 20u <= nlen) {
                    for (uint32_t m = 0; m < map_count; m++) {
                        const uint8_t *mp =
                            tbl + pos + map_off + m * 20u;
                        uint32_t input_base = le32(mp);
                        uint32_t id_minus1 = le32(mp + 4u);
                        uint32_t output_base = le32(mp + 8u);
                        uint32_t output_ref = le32(mp + 12u);
                        if (id_minus1 == 0xFFFFFFFFu) {
                            continue;
                        }
                        uint32_t target = 0;
                        int matched = 0;
                        for (uint32_t s = 0; s < smmu_count; s++) {
                            if (smmu_pos[s] == output_ref) {
                                target = s;
                                matched = 1;
                                break;
                            }
                        }
                        if (!matched ||
                            out->pcie_iommu_map_count >=
                                FPLATFORM_MAX_PCIE_IOMMU_MAPS) {
                            continue;
                        }
                        uint32_t idx = out->pcie_iommu_map_count++;
                        out->pcie_iommu_maps[idx].input_base = input_base;
                        out->pcie_iommu_maps[idx].output_base = output_base;
                        out->pcie_iommu_maps[idx].length = id_minus1 + 1u;
                        out->pcie_iommu_maps[idx].smmu_index = target;
                    }
                }
            }
            pos += nlen;
        }
    }
    if (found) {
        *recognized = 1;
    }
    return 0;
}

static int handle_table(const uint8_t *tbl, fplatform_info_t *out,
                        int *recognized)
{
    if (!tbl) {
        return -1;
    }
    uint32_t len = le32(tbl + 4);
    if (len < 36u || len > ACPI_MAX_TABLE_BYTES ||
        !checksum_zero(tbl, len)) {
        return -1;
    }
    if (sig_eq(tbl, "APIC")) {
        return parse_madt(tbl, len, out, recognized);
    }
    if (sig_eq(tbl, "SPCR")) {
        return parse_spcr(tbl, len, out, recognized);
    }
    if (sig_eq(tbl, "MCFG")) {
        return parse_mcfg(tbl, len, out, recognized);
    }
    if (sig_eq(tbl, "IORT")) {
        return parse_iort(tbl, len, out, recognized);
    }
    if (sig_eq(tbl, "FACP")) {
        parse_fadt_table(tbl, len, out);
        return 0;
    }
    if (sig_eq(tbl, "DSDT")) {
        parse_dsdt_table(tbl, out);
        return 0;
    }
    return 0;
}

int finte_platform_parse_acpi(const void *rsdp_ptr, size_t max_len,
                              fplatform_info_t *out)
{
    const uint8_t *rsdp = (const uint8_t *)rsdp_ptr;
    if (!rsdp || !out || max_len < 20u) {
        return -1;
    }
    for (int i = 0; i < 8; i++) {
        if (rsdp[i] != (uint8_t)"RSD PTR "[i]) {
            return -2;
        }
    }
    if (!checksum_zero(rsdp, 20u)) {
        return -3;
    }
    uint8_t rev = rsdp[15];
    uint64_t root_addr = 0;
    int xsdt = 0;
    if (rev >= 2u) {
        if (max_len < 36u) {
            return -4;
        }
        uint32_t total = le32(rsdp + 20);
        if (total < 36u || total > max_len || !checksum_zero(rsdp, total)) {
            return -4;
        }
        root_addr = le64(rsdp + 24);
        xsdt = 1;
    }
    if (!root_addr) {
        root_addr = le32(rsdp + 16);
        xsdt = 0;
    }
    if (!root_addr) {
        return -5;
    }
    const uint8_t *root = (const uint8_t *)(uintptr_t)root_addr;
    if ((xsdt && !sig_eq(root, "XSDT")) || (!xsdt && !sig_eq(root, "RSDT"))) {
        return -6;
    }
    uint32_t root_len = le32(root + 4);
    uint32_t step = xsdt ? 8u : 4u;
    if (root_len < 36u || root_len > ACPI_MAX_TABLE_BYTES ||
        ((root_len - 36u) % step) != 0 || !checksum_zero(root, root_len)) {
        return -7;
    }

    fplatform_info_t tmp = *out;
    int recognized = 0;
    uint32_t entries = (root_len - 36u) / step;
    for (uint32_t i = 0; i < entries; i++) {
        uint64_t addr = xsdt ? le64(root + 36u + i * 8u)
                             : le32(root + 36u + i * 4u);
        if (!addr) {
            continue;
        }
        const uint8_t *tbl = (const uint8_t *)(uintptr_t)addr;
        if (handle_table(tbl, &tmp, &recognized) != 0) {
            return -8;
        }
    }
    if (!recognized) {
        return -9;
    }
    tmp.sources |= FPLATFORM_SRC_ACPI;
    *out = tmp;
    return 0;
}
