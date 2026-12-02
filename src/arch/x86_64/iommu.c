/* Minimal Intel VT-d (DMAR) test path.
 *
 * Discover the IOMMU through ACPI, then give the QEMU edu DMA engine a
 * second-level page table that maps only two scratch pages. A successful
 * device read and write through those pages proves translation is live; a
 * DMA aimed at an unmapped kernel page must be blocked and recorded as a
 * translation fault.
 *
 * This is a proof of the isolation mechanism, not yet a policy for the normal
 * drivers: QEMU exposes a single DRHD and the test device is found through
 * legacy PCI config space. Mapping every DMA-capable device, selecting a DRHD
 * by device scope on multi-unit systems, and handling faults are next.
 */
#include "finte/finte.h"
#include "iommu.h"

#define ACPI_RSDP_SIG "RSD PTR "
#define EDU_VENDOR 0x1234u
#define EDU_DEVICE 0x11e8u

typedef struct dmar_unit {
    uint64_t base;
    uint8_t include_all;
} dmar_unit_t;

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

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int sig4(const uint8_t *p, const char *s)
{
    return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
           p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

static uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)dev << 11) | ((uint32_t)fn << 8) |
                    (off & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

static void pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                        uint32_t value)
{
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)dev << 11) | ((uint32_t)fn << 8) |
                    (off & 0xFCu);
    outl(0xCF8, addr);
    outl(0xCFC, value);
}

static uint8_t *acpi_dmar(uint64_t rsdp_addr)
{
    if (!rsdp_addr) {
        return NULL;
    }
    uint8_t *p = (uint8_t *)(uintptr_t)rsdp_addr;
    for (int i = 0; i < 8; i++) {
        if (p[i] != (uint8_t)ACPI_RSDP_SIG[i]) {
            return NULL;
        }
    }
    uint8_t rev = p[15];
    uint64_t root = rev >= 2 ? rd64(p + 24) : (uint64_t)rd32(p + 16);
    if (!root) {
        return NULL;
    }
    uint8_t *rt = (uint8_t *)(uintptr_t)root;
    if (!sig4(rt, "XSDT") && !sig4(rt, "RSDT")) {
        return NULL;
    }
    uint32_t len = rd32(rt + 4);
    if (len < 36 || len > (1u << 20)) {
        return NULL;
    }
    uint32_t step = rev >= 2 ? 8u : 4u;
    uint32_t n = (len - 36u) / step;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t addr = step == 8
                            ? rd64(rt + 36 + i * 8)
                            : (uint64_t)rd32(rt + 36 + i * 4);
        uint8_t *t = (uint8_t *)(uintptr_t)addr;
        if (sig4(t, "DMAR")) {
            return t;
        }
    }
    return NULL;
}

static int dmar_drhd(uint8_t *dmar, dmar_unit_t *unit)
{
    if (!dmar) {
        return -1;
    }
    uint32_t len = rd32(dmar + 4);
    if (len < 48 || len > (1u << 20)) {
        return -1;
    }
    uint32_t off = 48; /* standard header + DMAR host width/flags/reserved */
    while (off + 4 <= len) {
        uint16_t type = (uint16_t)(dmar[off] | ((uint16_t)dmar[off + 1] << 8));
        uint16_t size = (uint16_t)(dmar[off + 2] |
                                   ((uint16_t)dmar[off + 3] << 8));
        if (size < 4 || off + size > len) {
            return -1;
        }
        if (type == 0 && size >= 16) {
            unit->include_all = (dmar[off + 4] & 1u) != 0;
            unit->base = rd64(dmar + off + 8);
            return unit->base ? 0 : -1;
        }
        off += size;
    }
    return -1;
}

static volatile uint8_t *g_regs;

static uint32_t reg32(uint32_t off)
{
    return *(volatile uint32_t *)(g_regs + off);
}

static uint64_t reg64(uint32_t off)
{
    return *(volatile uint64_t *)(g_regs + off);
}

static void set32(uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(g_regs + off) = v;
}

static void set64(uint32_t off, uint64_t v)
{
    *(volatile uint64_t *)(g_regs + off) = v;
}

static int find_edu(uint8_t *bus_out, uint8_t *dev_out, uint8_t *fn_out,
                    uint64_t *bar_out)
{
    for (uint32_t bus = 0; bus < 256; bus++) {
        for (uint32_t dev = 0; dev < 32; dev++) {
            for (uint32_t fn = 0; fn < 8; fn++) {
                uint32_t id = pci_read32((uint8_t)bus, (uint8_t)dev,
                                         (uint8_t)fn, 0);
                if ((id & 0xFFFFu) == 0xFFFFu) {
                    continue;
                }
                if ((id & 0xFFFFu) == EDU_VENDOR &&
                    (id >> 16) == EDU_DEVICE) {
                    uint32_t bar0 = pci_read32((uint8_t)bus, (uint8_t)dev,
                                               (uint8_t)fn, 0x10);
                    if (bar0 & 1u) {
                        return -1;
                    }
                    uint64_t bar = bar0 & ~0xFu;
                    if (((bar0 >> 1) & 3u) == 2u) {
                        bar |= (uint64_t)pci_read32((uint8_t)bus, (uint8_t)dev,
                                                    (uint8_t)fn, 0x14) << 32;
                    }
                    uint32_t cmd = pci_read32((uint8_t)bus, (uint8_t)dev,
                                              (uint8_t)fn, 0x04);
                    cmd |= 0x6u; /* memory space + bus master */
                    pci_write32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn,
                                0x04, cmd);
                    *bus_out = (uint8_t)bus;
                    *dev_out = (uint8_t)dev;
                    *fn_out = (uint8_t)fn;
                    *bar_out = bar;
                    return 0;
                }
            }
        }
    }
    return -1;
}

/* edu DMA. dir 0 reads guest memory into the device's 4 KiB internal buffer
 * (0x40000..0x40fff); dir 1 writes that buffer back to guest memory. Both
 * guest addresses must pass through the IOMMU. */
static void edu_dma(volatile uint32_t *mmio, uint32_t src, uint32_t dst,
                    uint32_t count, uint32_t dir)
{
    mmio[0x80 / 4] = src;
    mmio[0x88 / 4] = dst;
    mmio[0x90 / 4] = count;
    __sync_synchronize();
    mmio[0x98 / 4] = 1u | (dir ? 2u : 0u); /* start | direction */
    for (int i = 0; i < 1000000; i++) {
        if ((mmio[0x98 / 4] & 1u) == 0) {
            break;
        }
    }
    __sync_synchronize();
}

static int setup_unit(uint64_t base, uint8_t bus, uint8_t dev, uint8_t fn,
                      uint64_t scratch_phys, uint32_t scratch_bytes)
{
    if (!base || base > 0xFFFFFFFFull) {
        return -1;
    }
    g_regs = (volatile uint8_t *)(uintptr_t)base;
    uint32_t ver = reg32(0);
    if ((ver & 0xF0u) == 0) {
        return -1;
    }

    uint64_t *root = (uint64_t *)hal_pages_alloc(4096);
    uint64_t *ctx = (uint64_t *)hal_pages_alloc(4096);
    uint64_t *pml4 = (uint64_t *)hal_pages_alloc(4096);
    uint64_t *pdpt = (uint64_t *)hal_pages_alloc(4096);
    uint64_t *pd = (uint64_t *)hal_pages_alloc(4096);
    uint64_t *pt = (uint64_t *)hal_pages_alloc(4096);
    if (!root || !ctx || !pml4 || !pdpt || !pd || !pt) {
        return -1;
    }
    finte_memset(root, 0, 4096);
    finte_memset(ctx, 0, 4096);
    finte_memset(pml4, 0, 4096);
    finte_memset(pdpt, 0, 4096);
    finte_memset(pd, 0, 4096);
    finte_memset(pt, 0, 4096);

    uint64_t root_phys = (uint64_t)(uintptr_t)root;
    uint64_t ctx_phys = (uint64_t)(uintptr_t)ctx;
    uint64_t pml4_phys = (uint64_t)(uintptr_t)pml4;
    uint64_t pdpt_phys = (uint64_t)(uintptr_t)pdpt;
    uint64_t pd_phys = (uint64_t)(uintptr_t)pd;
    uint64_t pt_phys = (uint64_t)(uintptr_t)pt;

    root[bus * 2] = ctx_phys | 1u;
    uint32_t devfn = ((uint32_t)dev << 3) | fn;
    /* Legacy context entry: SSPTPTR in the low qword; AW and DID in the
     * high qword (AW=2 for 48-bit, domain 1). */
    ctx[devfn * 2] = (pml4_phys & ~0xFFFull) | 1u;
    ctx[devfn * 2 + 1] = 2u | (1u << 8);

    /* Map only the scratch window the device may touch. Second-level
     * entries use read/write bits (bit 0/1) like EPT. */
    for (uint64_t pa = scratch_phys & ~0xFFFull;
         pa < scratch_phys + scratch_bytes; pa += 4096) {
        uint32_t i4 = (uint32_t)((pa >> 39) & 0x1FFu);
        uint32_t i3 = (uint32_t)((pa >> 30) & 0x1FFu);
        uint32_t i2 = (uint32_t)((pa >> 21) & 0x1FFu);
        uint32_t i1 = (uint32_t)((pa >> 12) & 0x1FFu);
        pml4[i4] = pdpt_phys | 3u;
        pdpt[i3] = pd_phys | 3u;
        pd[i2] = pt_phys | 3u;
        pt[i1] = pa | 3u;
    }

    /* Mask fault interrupts: the deliberate blocked DMA must not raise an
     * MSI (the test has no interrupt handler). */
    set32(0x38, 1u << 31);
    set64(0x20, root_phys);
    /* Global context-cache invalidation: ICC (63) + CIRG global (61). */
    set64(0x28, (1ull << 63) | (1ull << 61));
    for (int i = 0; i < 1000000; i++) {
        if ((reg64(0x28) & (1ull << 63)) == 0) {
            break;
        }
    }
    /* Make the root table live (SRTP), then enable translation (TE). */
    set32(0x18, 1u << 30);
    for (int i = 0; i < 1000000; i++) {
        if (reg32(0x1C) & (1u << 30)) {
            break;
        }
    }
    if ((reg32(0x1C) & (1u << 30)) == 0) {
        return -1;
    }
    set32(0x18, 1u << 31);
    for (int i = 0; i < 1000000; i++) {
        if (reg32(0x1C) & (1u << 31)) {
            return 0;
        }
    }
    return -1;
}

static void iommu_log(const char *what, uint64_t a, uint64_t b)
{
    char buf[128];
    int n = finte_format(buf, sizeof(buf),
                         "iommu: %s a=0x%llx b=0x%llx\n", what,
                         (unsigned long long)a, (unsigned long long)b);
    hal_console_write(buf, (size_t)n);
}

int finte_iommu_test(const fboot_info_t *bi)
{
    if (!bi || !(bi->flags & FINTE_BOOT_FLAG_ACPI) || !bi->acpi_addr) {
        iommu_log("no ACPI", bi ? bi->flags : 0, 0);
        return -1;
    }
    uint8_t *dmar = acpi_dmar(bi->acpi_addr);
    dmar_unit_t unit;
    if (!dmar || dmar_drhd(dmar, &unit) != 0) {
        iommu_log("no DMAR", bi->acpi_addr, dmar ? 1 : 0);
        return -1;
    }

    uint8_t bus = 0, dev = 0, fn = 0;
    uint64_t bar = 0;
    if (find_edu(&bus, &dev, &fn, &bar) != 0 || bar > 0xFFFFFFFFull) {
        iommu_log("no edu", bar, 0);
        return -1;
    }
    char info[128];
    int in = finte_format(info, sizeof(info),
                          "iommu: DMAR base=0x%llx edu=%02x:%02x.%x\n",
                          (unsigned long long)unit.base, (unsigned)bus,
                          (unsigned)dev, (unsigned)fn);
    hal_console_write(info, (size_t)in);

    /* Two mapped pages: source for device reads, destination for writes. */
    uint8_t *safe = (uint8_t *)hal_pages_alloc(8192);
    uint8_t *target = (uint8_t *)hal_pages_alloc(4096);
    if (!safe || !target) {
        return -1;
    }
    finte_memset(safe, 0x22, 8192);
    finte_memset(target, 0x22, 4096);
    volatile uint32_t *mmio = (volatile uint32_t *)(uintptr_t)bar;
    uint64_t safe_phys = (uint64_t)(uintptr_t)safe;
    uint64_t target_phys = (uint64_t)(uintptr_t)target;
    if (safe_phys > 0xFFFFFFFFull - 8192 ||
        target_phys > 0xFFFFFFFFull) {
        iommu_log("scratch above 4G", safe_phys, target_phys);
        return -1;
    }

    if (setup_unit(unit.base, bus, dev, fn, safe_phys, 8192) != 0) {
        iommu_log("setup failed", unit.base, safe_phys);
        return -1;
    }

    /* Device read: mapped guest page -> internal buffer. */
    *(volatile uint32_t *)safe = 0xA5A5A5A5u;
    edu_dma(mmio, (uint32_t)safe_phys, 0x40000u, 4, 0);
    /* Device write: internal buffer -> second mapped guest page. */
    edu_dma(mmio, 0x40000u, (uint32_t)(safe_phys + 4096), 4, 1);
    int allow = *(volatile uint32_t *)(safe + 4096) == 0xA5A5A5A5u;

    /* The kernel target page has no second-level mapping. Its contents must
     * survive a requested DMA. */
    edu_dma(mmio, 0x40000u, (uint32_t)target_phys, 4, 1);
    int block = 1;
    for (int i = 0; i < 4096; i++) {
        if (target[i] != 0x22) {
            block = 0;
            break;
        }
    }
    uint64_t frcd_lo = reg64(0x220);
    uint64_t frcd_hi = reg64(0x228);
    uint32_t fault_fr = (uint32_t)((frcd_hi >> 32) & 0xFFu);
    char buf[160];
    int n = finte_format(buf, sizeof(buf),
                         "iommu: allow=%s block=%s fault_fr=%u at=0x%llx\n",
                         allow ? "OK" : "FAIL", block ? "OK" : "FAIL",
                         (unsigned)fault_fr,
                         (unsigned long long)(frcd_lo & ~0xFFFull));
    hal_console_write(buf, (size_t)n);
    return allow && block ? 0 : -1;
}
