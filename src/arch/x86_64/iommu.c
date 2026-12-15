/* Intel VT-d (DMAR) DMA isolation.
 *
 * Discovery is through ACPI: RSDP -> XSDT/RSDT -> DMAR -> first DRHD. Each
 * protected PCI function gets a legacy context entry and its own second-level
 * page table. Only the pages passed to finte_iommu_protect() are mapped; any
 * other DMA address faults and is blocked by the IOMMU.
 *
 * Other PCI functions keep working through pass-through context entries. That
 * is deliberate bring-up order: PCnet is protected first, then the same path
 * can cover AHCI/NVMe/xHCI. Pass-through devices have no IOMMU protection yet.
 *
 * This path assumes a single DRHD and 48-bit second-level paging, which is
 * what QEMU's intel-iommu exposes; selecting a DRHD by device scope on
 * multi-unit hardware is still future work.
 */
#include "finte/finte.h"
#include "hal_x86.h"
#include "iommu.h"

#define ACPI_RSDP_SIG "RSD PTR "
#define EDU_VENDOR 0x1234u
#define EDU_DEVICE 0x11e8u

#define IOMMU_MAX_DOMAINS 8
#define IOMMU_MAX_PTS 8

typedef struct dmar_unit {
    uint64_t base;
} dmar_unit_t;

typedef struct iommu_domain {
    uint8_t bus;
    uint8_t dev;
    uint8_t fn;
    uint64_t pml4_phys;
    uint64_t pdpt_phys;
    uint64_t pd_phys;
    uint64_t pt_phys[IOMMU_MAX_PTS];
    uint16_t pt_index[IOMMU_MAX_PTS];
    int pt_count;
} iommu_domain_t;

static struct {
    int probed;
    int available;
    int active;
    uint64_t base;
    uint64_t root_phys;
    uint64_t ctx_phys[256];
    iommu_domain_t domains[IOMMU_MAX_DOMAINS];
    int domain_count;
} g_io;

static volatile uint8_t *g_regs;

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

static int pci_present(uint8_t bus, uint8_t dev, uint8_t fn)
{
    return (pci_read32(bus, dev, fn, 0) & 0xFFFFu) != 0xFFFFu;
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
            unit->base = rd64(dmar + off + 8);
            return unit->base ? 0 : -1;
        }
        off += size;
    }
    return -1;
}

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

static void iommu_log(const char *what, uint64_t a, uint64_t b)
{
    char buf[128];
    int n = finte_format(buf, sizeof(buf),
                         "iommu: %s a=0x%llx b=0x%llx\n", what,
                         (unsigned long long)a, (unsigned long long)b);
    hal_console_write(buf, (size_t)n);
}

static int iommu_probe(void)
{
    if (g_io.probed) {
        return g_io.available ? 0 : 1;
    }
    g_io.probed = 1;
    const fboot_info_t *bi = hal_boot_info_get();
    if (!bi || !(bi->flags & FINTE_BOOT_FLAG_ACPI) || !bi->acpi_addr) {
        return 1;
    }
    dmar_unit_t unit;
    uint8_t *dmar = acpi_dmar(bi->acpi_addr);
    if (!dmar || dmar_drhd(dmar, &unit) != 0) {
        return 1;
    }
    if (!unit.base || unit.base > 0xFFFFFFFFull) {
        return 1;
    }
    g_io.base = unit.base;
    g_regs = (volatile uint8_t *)(uintptr_t)unit.base;
    if ((reg32(0) & 0xF0u) == 0) {
        return 1;
    }
    uint64_t cap = reg64(0x08);
    uint64_t ecap = reg64(0x10);
    /* Need 48-bit second-level paging and pass-through contexts. */
    if ((cap & (1ull << 10)) == 0 || (ecap & (1ull << 6)) == 0) {
        return 1;
    }
    g_io.available = 1;
    return 0;
}

static uint64_t page_alloc(void)
{
    void *p = hal_pages_alloc(4096);
    if (!p) {
        return 0;
    }
    finte_memset(p, 0, 4096);
    return (uint64_t)(uintptr_t)p;
}

static uint64_t *ctx_table(uint8_t bus)
{
    if (!g_io.root_phys) {
        g_io.root_phys = page_alloc();
        if (!g_io.root_phys) {
            return NULL;
        }
    }
    if (!g_io.ctx_phys[bus]) {
        uint64_t ctx = page_alloc();
        if (!ctx) {
            return NULL;
        }
        g_io.ctx_phys[bus] = ctx;
        uint64_t *root = (uint64_t *)(uintptr_t)g_io.root_phys;
        root[bus * 2] = ctx | 1u;
    }
    return (uint64_t *)(uintptr_t)g_io.ctx_phys[bus];
}

static uint64_t *ctx_entry(uint64_t *ctx, uint8_t dev, uint8_t fn)
{
    uint32_t devfn = ((uint32_t)dev << 3) | fn;
    return &ctx[devfn * 2];
}

/* Legacy context entry: SSPTPTR in the low qword, AW and DID in the high
 * qword. TT=00 selects second-level translation. */
static void ctx_translated(uint64_t *ctx, uint8_t dev, uint8_t fn,
                           uint64_t pml4_phys)
{
    uint64_t *e = ctx_entry(ctx, dev, fn);
    e[0] = (pml4_phys & ~0xFFFull) | 1u;
    e[1] = 2u | (1u << 8); /* AW=2 (48-bit), domain 1 */
}

/* TT=10b: the device bypasses translation. */
static void ctx_pass_through(uint64_t *ctx, uint8_t dev, uint8_t fn)
{
    uint64_t *e = ctx_entry(ctx, dev, fn);
    e[0] = 1u | (2u << 2);
    e[1] = 2u | (1u << 8);
}

static iommu_domain_t *domain_find(uint8_t bus, uint8_t dev, uint8_t fn)
{
    for (int i = 0; i < g_io.domain_count; i++) {
        iommu_domain_t *d = &g_io.domains[i];
        if (d->bus == bus && d->dev == dev && d->fn == fn) {
            return d;
        }
    }
    return NULL;
}

static iommu_domain_t *domain_get(uint8_t bus, uint8_t dev, uint8_t fn)
{
    iommu_domain_t *d = domain_find(bus, dev, fn);
    if (d) {
        return d;
    }
    if (g_io.domain_count >= IOMMU_MAX_DOMAINS) {
        return NULL;
    }
    d = &g_io.domains[g_io.domain_count];
    finte_memset(d, 0, sizeof(*d));
    d->bus = bus;
    d->dev = dev;
    d->fn = fn;
    d->pml4_phys = page_alloc();
    d->pdpt_phys = page_alloc();
    d->pd_phys = page_alloc();
    if (!d->pml4_phys || !d->pdpt_phys || !d->pd_phys) {
        return NULL;
    }
    g_io.domain_count++;
    return d;
}

static uint64_t *domain_pt(iommu_domain_t *d, uint32_t index)
{
    for (int i = 0; i < d->pt_count; i++) {
        if (d->pt_index[i] == index) {
            uint64_t *pd = (uint64_t *)(uintptr_t)d->pd_phys;
            pd[index] = d->pt_phys[i] | 3u;
            return (uint64_t *)(uintptr_t)d->pt_phys[i];
        }
    }
    if (d->pt_count >= IOMMU_MAX_PTS) {
        return NULL;
    }
    uint64_t phys = page_alloc();
    if (!phys) {
        return NULL;
    }
    d->pt_phys[d->pt_count] = phys;
    d->pt_index[d->pt_count] = (uint16_t)index;
    d->pt_count++;
    uint64_t *pd = (uint64_t *)(uintptr_t)d->pd_phys;
    pd[index] = phys | 3u;
    return (uint64_t *)(uintptr_t)phys;
}

static void domain_clear(iommu_domain_t *d)
{
    if (!d) {
        return;
    }
    if (d->pml4_phys) {
        finte_memset((void *)(uintptr_t)d->pml4_phys, 0, 4096);
    }
    if (d->pdpt_phys) {
        finte_memset((void *)(uintptr_t)d->pdpt_phys, 0, 4096);
    }
    if (d->pd_phys) {
        finte_memset((void *)(uintptr_t)d->pd_phys, 0, 4096);
    }
    for (int i = 0; i < d->pt_count; i++) {
        if (d->pt_phys[i]) {
            finte_memset((void *)(uintptr_t)d->pt_phys[i], 0, 4096);
        }
    }
}

static int domain_map(iommu_domain_t *d, uint64_t phys, uint64_t size)
{
    if (size == 0) {
        return 0;
    }
    uint64_t end = phys + size;
    if (end < phys || ((end - 1) >> 30) != 0) {
        return -1; /* this path covers the first 1 GiB only */
    }
    uint64_t *pml4 = (uint64_t *)(uintptr_t)d->pml4_phys;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)d->pdpt_phys;
    pml4[0] = d->pdpt_phys | 3u;
    pdpt[0] = d->pd_phys | 3u;
    for (uint64_t pa = phys & ~0xFFFull; pa < end; pa += 4096) {
        uint32_t i2 = (uint32_t)((pa >> 21) & 0x1FFu);
        uint64_t *pt = domain_pt(d, i2);
        if (!pt) {
            return -1;
        }
        pt[(pa >> 12) & 0x1FFu] = pa | 3u;
    }
    return 0;
}

static void invalidate_context(void)
{
    set64(0x28, (1ull << 63) | (1ull << 61)); /* ICC + global */
    for (int i = 0; i < 1000000; i++) {
        if ((reg64(0x28) & (1ull << 63)) == 0) {
            break;
        }
    }
}

static void invalidate_iotlb(void)
{
    set64(0xF8, (1ull << 63) | (1ull << 60)); /* IVT + global */
    for (int i = 0; i < 1000000; i++) {
        if ((reg64(0xF8) & (1ull << 63)) == 0) {
            break;
        }
    }
}

static int mark_others_pass_through(uint8_t tbus, uint8_t tdev, uint8_t tfn)
{
    for (uint32_t bus = 0; bus < 256; bus++) {
        for (uint32_t dev = 0; dev < 32; dev++) {
            for (uint32_t fn = 0; fn < 8; fn++) {
                if (!pci_present((uint8_t)bus, (uint8_t)dev, (uint8_t)fn)) {
                    continue;
                }
                if (bus == tbus && dev == tdev && fn == tfn) {
                    continue;
                }
                if (domain_find((uint8_t)bus, (uint8_t)dev, (uint8_t)fn)) {
                    continue;
                }
                uint64_t *ctx = ctx_table((uint8_t)bus);
                if (!ctx) {
                    return -1;
                }
                ctx_pass_through(ctx, (uint8_t)dev, (uint8_t)fn);
            }
        }
    }
    return 0;
}

int finte_iommu_protect(uint8_t bus, uint8_t dev, uint8_t fn,
                        const finte_dma_region_t *regions, size_t count)
{
    if (iommu_probe() != 0) {
        return 1;
    }
    if (!regions || count == 0) {
        return -1;
    }
    iommu_domain_t *d = domain_get(bus, dev, fn);
    if (!d) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (domain_map(d, regions[i].phys, regions[i].size) != 0) {
            return -1;
        }
    }
    uint64_t *ctx = ctx_table(bus);
    if (!ctx) {
        return -1;
    }
    ctx_translated(ctx, dev, fn, d->pml4_phys);

    if (g_io.active) {
        invalidate_context();
        invalidate_iotlb();
        return 0;
    }

    /* Mask fault interrupts: a blocked DMA is reported in the fault record
     * but must not raise an MSI. */
    set32(0x38, 1u << 31);
    if (mark_others_pass_through(bus, dev, fn) != 0) {
        return -1;
    }
    set64(0x20, g_io.root_phys);
    invalidate_context();
    set32(0x18, 1u << 30); /* SRTP */
    for (int i = 0; i < 1000000; i++) {
        if (reg32(0x1C) & (1u << 30)) {
            break;
        }
    }
    if ((reg32(0x1C) & (1u << 30)) == 0) {
        return -1;
    }
    set32(0x18, 1u << 31); /* TE */
    for (int i = 0; i < 1000000; i++) {
        if (reg32(0x1C) & (1u << 31)) {
            g_io.active = 1;
            return 0;
        }
    }
    return -1;
}

int finte_iommu_assign_window(uint8_t bus, uint8_t dev, uint8_t fn,
                              const finte_dma_region_t *regions, size_t count)
{
    if (iommu_probe() != 0) {
        return 1;
    }
    if (!regions || count == 0) {
        finte_iommu_revoke_device(bus, dev, fn);
        return 0;
    }
    iommu_domain_t *d = domain_get(bus, dev, fn);
    if (!d) {
        return -1;
    }
    domain_clear(d);
    for (size_t i = 0; i < count; i++) {
        if (domain_map(d, regions[i].phys, regions[i].size) != 0) {
            return -1;
        }
    }
    uint64_t *ctx = ctx_table(bus);
    if (!ctx) {
        return -1;
    }
    ctx_translated(ctx, dev, fn, d->pml4_phys);
    if (g_io.active) {
        invalidate_context();
        invalidate_iotlb();
        return 0;
    }
    set32(0x38, 1u << 31);
    if (mark_others_pass_through(bus, dev, fn) != 0) {
        return -1;
    }
    set64(0x20, g_io.root_phys);
    invalidate_context();
    set32(0x18, 1u << 30); /* SRTP */
    for (int i = 0; i < 1000000; i++) {
        if (reg32(0x1C) & (1u << 30)) {
            break;
        }
    }
    if ((reg32(0x1C) & (1u << 30)) == 0) {
        return -1;
    }
    set32(0x18, 1u << 31); /* TE */
    for (int i = 0; i < 1000000; i++) {
        if (reg32(0x1C) & (1u << 31)) {
            g_io.active = 1;
            return 0;
        }
    }
    return -1;
}

void finte_iommu_revoke_device(uint8_t bus, uint8_t dev, uint8_t fn)
{
    if (iommu_probe() != 0) {
        return;
    }
    iommu_domain_t *d = domain_find(bus, dev, fn);
    if (!d) {
        return;
    }
    domain_clear(d);
    if (g_io.active) {
        invalidate_context();
        invalidate_iotlb();
    }
}

int finte_iommu_fault_status(uint64_t *addr, uint32_t *reason)
{
    if (addr) {
        *addr = 0;
    }
    if (reason) {
        *reason = 0;
    }
    if (iommu_probe() != 0 || !g_io.active) {
        return -1;
    }
    uint64_t lo = reg64(0x220);
    uint64_t hi = reg64(0x228);
    if (addr) {
        *addr = lo & ~0xFFFull;
    }
    if (reason) {
        *reason = (uint32_t)((hi >> 32) & 0xFFu);
    }
    return 0;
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

int finte_iommu_test(const fboot_info_t *bi)
{
    (void)bi;
    if (iommu_probe() != 0) {
        iommu_log("no IOMMU", 0, 0);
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
                          (unsigned long long)g_io.base, (unsigned)bus,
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

    finte_dma_region_t region = { safe_phys, 8192 };
    if (finte_iommu_protect(bus, dev, fn, &region, 1) != 0) {
        iommu_log("protection failed", safe_phys, 0);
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
