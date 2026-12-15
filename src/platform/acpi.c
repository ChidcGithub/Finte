/* Bounded ACPI RSDP/XSDT/RSDT discovery for arm64 platform information.
 * Parses MADT (GICD/GICR/GICC/CPU entries), SPCR (PL011 UART) and records
 * IORT presence for SMMUv3 discovery. No ACPI interpreter/AML is used. */
#include "finte/platform.h"

#define ACPI_MAX_TABLE_BYTES (1024u * 1024u)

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

static int parse_iort(const uint8_t *tbl, uint32_t len, fplatform_info_t *out,
                      int *recognized)
{
    /* IORT header is the 36-byte ACPI header plus node count, node array
     * offset and 4 reserved bytes. Each node starts with type(1), length(2),
     * revision(1); an SMMUv3 node (type 4) carries its 64-bit base address at
     * node offset 16. */
    if (len < 48u) {
        return -1;
    }
    uint32_t nodes = le32(tbl + 36);
    uint32_t node_off = le32(tbl + 40);
    if (nodes == 0 || node_off < 48u || node_off > len) {
        return -1;
    }
    uint32_t pos = node_off;
    int found = 0;
    for (uint32_t i = 0; i < nodes; i++) {
        if (pos + 4u > len) {
            return -2;
        }
        uint8_t type = tbl[pos];
        uint16_t nlen = (uint16_t)((uint16_t)tbl[pos + 1u] |
                                   ((uint16_t)tbl[pos + 2u] << 8));
        if (nlen < 4u || pos + nlen > len) {
            return -2;
        }
        if (type == 4u && nlen >= 24u) {
            uint64_t base = le64(tbl + pos + 16u);
            if (base) {
                if (!out->smmu_base) {
                    out->smmu_base = base;
                }
                if (!out->smmu_size) {
                    out->smmu_size = 0x20000ull;
                }
                out->has_smmu = 1;
                out->smmu_discovery |= FPLATFORM_SMMU_IORT;
                found = 1;
            }
        }
        pos += nlen;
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
    if (sig_eq(tbl, "IORT")) {
        return parse_iort(tbl, len, out, recognized);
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
