/* Early AArch64 identity map.
 *
 * 39-bit or 48-bit VA (from the firmware TCR), 4 KiB granule, 2 MiB identity
 * blocks. The identity map covers the first 8 GiB so RAM above 4 GiB can be
 * used by SMMU stage-2 domains. RAM ranges come from the UEFI memory map or
 * the discovered platform snapshot; device blocks (PL011, GICv2/v3, SMMUv3,
 * discovered virtio-mmio transports) come from platform discovery.
 * Everything else is left invalid.
 */
#include "finte/finte.h"
#include "finte/platform.h"

#define ARM64_MAP_GB 8u

_Static_assert(sizeof(uint64_t) == 8, "AArch64 page tables need 64-bit entries");

static uint64_t g_l0[512] __attribute__((aligned(4096)));
static uint64_t g_l1[512] __attribute__((aligned(4096)));
static uint64_t g_l2[ARM64_MAP_GB][512] __attribute__((aligned(4096)));

uint64_t arm64_mmu_ttbr0;
uint64_t arm64_mmu_tcr;
uint64_t arm64_mmu_mair;
uint64_t arm64_mmu_sctlr;

static int g_mmu_on;

static int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
    return a < b + blen && b < a + alen;
}

static int is_ram(const fboot_info_t *bi, uint64_t base, uint64_t len)
{
    if (bi && (bi->flags & FINTE_BOOT_FLAG_MEMMAP) && bi->memmap_addr) {
        const fboot_mmap_entry_t *map =
            (const fboot_mmap_entry_t *)(uintptr_t)bi->memmap_addr;
        for (uint32_t i = 0; i < bi->memmap_count; i++) {
            if (map[i].type == FINTE_BOOT_MMAP_USABLE &&
                overlaps(base, len, map[i].base, map[i].length)) {
                return 1;
            }
        }
        return 0;
    }
    const fplatform_info_t *pi = finte_platform_info();
    if (pi && pi->initialized && pi->ram_base && pi->ram_size) {
        return overlaps(base, len, pi->ram_base, pi->ram_size);
    }
    return 0;
}

static int is_device_block(const fboot_info_t *bi, uint64_t base, uint64_t len)
{
    (void)bi;
    const fplatform_info_t *pi = finte_platform_info();
    if (!pi || !pi->initialized) {
        return 0;
    }
    if (overlaps(base, len, pi->uart_base, pi->uart_size) ||
        overlaps(base, len, pi->gicd_base, pi->gicd_size) ||
        overlaps(base, len, pi->gicc_base, pi->gicc_size) ||
        overlaps(base, len, pi->gicr_base, pi->gicr_size) ||
        overlaps(base, len, pi->pcie_ecam_base, pi->pcie_ecam_size) ||
        overlaps(base, len, pi->pcie_mmio_base, pi->pcie_mmio_size)) {
        return 1;
    }
    for (uint32_t i = 0; i < pi->smmu_count; i++) {
        if (overlaps(base, len, pi->smmus[i].base, pi->smmus[i].size)) {
            return 1;
        }
    }
    for (uint32_t i = 0; i < pi->virtio_mmio_count; i++) {
        if (overlaps(base, len, pi->virtio_mmio[i].base,
                     pi->virtio_mmio[i].size)) {
            return 1;
        }
    }
    return 0;
}

static uint32_t dcache_line(void)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uint32_t line = 4u << ((ctr >> 16) & 0xFu);
    return line ? line : 64u;
}

void arm64_cache_clean(const void *start, size_t bytes)
{
    if (!start || bytes == 0) {
        return;
    }
    uint32_t line = dcache_line();
    uint64_t s = (uint64_t)(uintptr_t)start & ~(uint64_t)(line - 1u);
    uint64_t e = (uint64_t)(uintptr_t)start + bytes;
    for (uint64_t p = s; p < e; p += line) {
        __asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
    }
    __asm__ volatile("dsb ish" : : : "memory");
}

void arm64_icache_invalidate_all(void)
{
    __asm__ volatile("ic iallu; dsb nsh; isb" : : : "memory");
}

void arm64_mmu_init(const fboot_info_t *bi)
{
    for (uint32_t i = 0; i < 512; i++) {
        g_l0[i] = 0;
        g_l1[i] = 0;
    }
    for (uint32_t g = 0; g < ARM64_MAP_GB; g++) {
        for (uint32_t i = 0; i < 512; i++) {
            g_l2[g][i] = 0;
        }
    }

    g_l0[0] = (uint64_t)(uintptr_t)g_l1 | 0x3u;
    for (uint32_t g = 0; g < ARM64_MAP_GB; g++) {
        g_l1[g] = (uint64_t)(uintptr_t)g_l2[g] | 0x3u;
        for (uint32_t i = 0; i < 512; i++) {
            uint64_t base = (uint64_t)g * 0x40000000ull +
                            (uint64_t)i * 0x200000ull;
            uint64_t len = 0x200000ull;
            if (is_device_block(bi, base, len)) {
                /* Device-nGnRnE, AF, EL1 RW, no execute. */
                g_l2[g][i] = base | 0x1u | (1u << 2) | (1u << 10) |
                             (1ull << 53) | (1ull << 54);
            } else if (is_ram(bi, base, len)) {
                /* Normal WB, inner shareable, AF, EL1 RW, executable. */
                g_l2[g][i] = base | 0x1u | (3u << 8) | (1u << 10);
            }
        }
    }

    uint64_t mair = 0xFFull;             /* Attr0 normal WB */
    mair |= 0x00ull << 8;                /* Attr1 device nGnRnE */
    arm64_mmu_mair = mair;
    __asm__ volatile("msr mair_el1, %0" : : "r"(mair) : "memory");

    /* Keep the current root depth. Firmware may use 48-bit VA (4 levels,
     * TTBR0 -> L0); direct QEMU boot may leave TCR_EL1 at reset (also 48-bit).
     * If firmware uses 39-bit VA, use the 3-level L1 root instead. */
    uint64_t old_tcr;
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(old_tcr));
    int use_48 = (old_tcr & 0x3Full) < 25u;
    uint64_t tsz = use_48 ? 16ull : 25ull;
    uint64_t tcr = tsz;                  /* T0SZ */
    tcr |= 1ull << 8;                    /* IRGN0 WB */
    tcr |= 1ull << 10;                   /* ORGN0 WB */
    tcr |= 3ull << 12;                   /* SH0 inner shareable */
    tcr |= tsz << 16;                    /* T1SZ */
    tcr |= 0ull << 30;                   /* TG1 4K */
    tcr |= 2ull << 32;                   /* IPS 40-bit */
    tcr |= 1ull << 23;                   /* EPD1: no TTBR1 walks */
    /* T0SZ=16 is a 48-bit VA (L0 root); T0SZ=25 is 39-bit (L1 root). */
    uint64_t ttbr0 = (uint64_t)(uintptr_t)(use_48 ? g_l0 : g_l1);
    arm64_mmu_ttbr0 = ttbr0;
    arm64_mmu_tcr = tcr;
    /* APs read these tables and values with caches off, so make the BSP's
     * writes visible to the point of coherency before CPU_ON. */
    arm64_cache_clean(g_l0, sizeof(g_l0));
    arm64_cache_clean(g_l1, sizeof(g_l1));
    arm64_cache_clean(g_l2, sizeof(g_l2));
    arm64_cache_clean(&arm64_mmu_ttbr0, sizeof(arm64_mmu_ttbr0));
    arm64_cache_clean(&arm64_mmu_tcr, sizeof(arm64_mmu_tcr));
    arm64_cache_clean(&arm64_mmu_mair, sizeof(arm64_mmu_mair));
    __asm__ volatile("msr ttbr0_el1, %0" : : "r"(ttbr0) : "memory");
    __asm__ volatile("msr tcr_el1, %0" : : "r"(tcr) : "memory");
    __asm__ volatile("msr ttbr1_el1, xzr" : : : "memory");

    __asm__ volatile("dsb sy; tlbi vmalle1; dsb sy; isb" : : : "memory");

    uint64_t sctlr;
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr |= (1ull << 0) | (1ull << 2) | (1ull << 12); /* M, C, I */
    sctlr &= ~(1ull << 1);                              /* no alignment check */
    sctlr &= ~(1ull << 19);                             /* WXN off */
    arm64_mmu_sctlr = sctlr;
    arm64_cache_clean(&arm64_mmu_sctlr, sizeof(arm64_mmu_sctlr));
    __asm__ volatile("msr sctlr_el1, %0; isb" : : "r"(sctlr) : "memory");
    arm64_icache_invalidate_all();
    g_mmu_on = 1;
}

int arm64_mmu_enabled(void)
{
    return g_mmu_on;
}

int arm64_mmu_va_bits(void)
{
    return 64 - (int)(arm64_mmu_tcr & 0x3Full);
}

uint64_t *arm64_mmu_kernel_l1(void)
{
    return g_l1;
}

void arm64_mmu_set_ttbr0(uint64_t token)
{
    if (!token) {
        return;
    }
    __asm__ volatile("msr ttbr0_el1, %0; dsb ish; isb"
                     : : "r"(token) : "memory");
}

void arm64_mmu_set_root_asid(uint64_t root, uint32_t asid)
{
    if (!root) {
        return;
    }
    uint64_t ttbr = (root & 0x0000FFFFFFFFF000ull) |
                    ((uint64_t)(asid & 0xFFu) << 48);
    arm64_mmu_set_ttbr0(ttbr);
}

void arm64_mmu_set_root(uint64_t root)
{
    arm64_mmu_set_root_asid(root, 0);
}

void arm64_mmu_flush_asid(uint32_t asid)
{
    if (asid == 0) {
        __asm__ volatile("dsb ish; tlbi vmalle1is; dsb ish; isb"
                         : : : "memory");
        return;
    }
    uint64_t operand = (uint64_t)(asid & 0xFFu) << 48;
    __asm__ volatile("dsb ish; tlbi aside1is, %0; dsb ish; isb"
                     : : "r"(operand) : "memory");
}

void arm64_mmu_flush_all(void)
{
    __asm__ volatile("dsb ish; tlbi vmalle1is; dsb ish; isb"
                     : : : "memory");
}
