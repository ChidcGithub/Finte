/* Platform state, arm64 board defaults and firmware discovery selection. */
#include "finte/platform.h"

static fplatform_info_t g_platform;

static void p_zero(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    while (n--) {
        *b++ = 0;
    }
}

static void p_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) {
        return;
    }
    if (src) {
        while (i + 1 < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = 0;
}

void finte_platform_reset(void)
{
    p_zero(&g_platform, sizeof(g_platform));
}

void finte_platform_defaults_arm64(fplatform_info_t *out)
{
    if (!out) {
        return;
    }
    p_zero(out, sizeof(*out));
    out->sources = FPLATFORM_SRC_DEFAULT;
    out->arch = FINTE_BOOT_ARCH_ARM64;
    out->gic_version = 2;
    out->cpu_count = 8; /* PSCI CPU_ON attempts probe the real limit */
    out->timer_irq = 30;
    out->ipi_irq = 0;
    out->psci_method = FPLATFORM_PSCI_HVC;
    out->psci_cpu_on = 0xC4000003ull;
    out->psci_system_off = 0x84000008ull;
    out->uart_base = 0x09000000ull;
    out->uart_size = 0x1000ull;
    out->gicd_base = 0x08000000ull;
    out->gicd_size = 0x10000ull;
    out->gicc_base = 0x08010000ull;
    out->gicc_size = 0x10000ull;
    out->gicr_stride = 0x20000ull;
    out->ram_base = 0x40000000ull;
    out->ram_size = 0x40000000ull;
    p_copy(out->model, sizeof(out->model), "qemu-virt-default");
    /* QEMU virt board description used when firmware supplies ACPI only
     * (virtio-mmio transports are not described by the ACPI tables we parse).
     * FDT discovery replaces this list with the tree's virtio,mmio nodes. */
    for (uint32_t i = 0; i < FPLATFORM_MAX_VIRTIO_MMIO; i++) {
        out->virtio_mmio[i].base = 0x0A000000ull + (uint64_t)i * 0x200ull;
        out->virtio_mmio[i].size = 0x200ull;
    }
    out->virtio_mmio_count = FPLATFORM_MAX_VIRTIO_MMIO;
}

const fplatform_info_t *finte_platform_info(void)
{
    return &g_platform;
}

uint64_t finte_platform_default_ram_base_arm64(void)
{
    return 0x40000000ull;
}

uint32_t finte_platform_smmu_stream_split(uint32_t sid_bits)
{
    if (sid_bits < FPLATFORM_SMMU_SID_MIN ||
        sid_bits > FPLATFORM_SMMU_SID_MAX) {
        return 0;
    }
    return FPLATFORM_SMMU_STREAM_SPLIT;
}

uint32_t finte_platform_smmu_stream_l1_entries(uint32_t sid_bits)
{
    uint32_t split = finte_platform_smmu_stream_split(sid_bits);
    if (!split) {
        return 0;
    }
    return 1u << (sid_bits - split);
}

void finte_platform_init_arm64(const fboot_info_t *bi, uint64_t direct_dtb)
{
    fplatform_info_t info;
    finte_platform_defaults_arm64(&info);
    info.initialized = 1;

    uint64_t dtb_addr = 0;
    uint64_t acpi_addr = 0;
    size_t dtb_len = 0;
    if (bi) {
        if ((bi->flags & FINTE_BOOT_FLAG_DTB) && bi->dtb_addr) {
            dtb_addr = bi->dtb_addr;
            dtb_len = 1024u * 1024u;
        }
        if ((bi->flags & FINTE_BOOT_FLAG_ACPI) && bi->acpi_addr) {
            acpi_addr = bi->acpi_addr;
        }
    } else if (direct_dtb) {
        dtb_addr = direct_dtb;
        dtb_len = 2u * 1024u * 1024u;
    }

    /* Priority: Device Tree > ACPI > QEMU virt defaults. Parsers commit only
     * on success, so a malformed table falls through without partial state. */
    int discovered = 0;
    if (dtb_addr && dtb_len) {
        if (finte_platform_parse_fdt((const void *)(uintptr_t)dtb_addr,
                                     dtb_len, &info) == 0) {
            info.dtb_addr = dtb_addr;
            discovered = 1;
        }
    }
    if (!discovered && acpi_addr) {
        if (finte_platform_parse_acpi((const void *)(uintptr_t)acpi_addr,
                                      1024u * 1024u, &info) == 0) {
            info.acpi_addr = acpi_addr;
            discovered = 1;
        }
    }
    if (bi && (bi->flags & FINTE_BOOT_FLAG_MEMMAP) && bi->memmap_addr &&
        bi->memmap_count) {
        const fboot_mmap_entry_t *map =
            (const fboot_mmap_entry_t *)(uintptr_t)bi->memmap_addr;
        uint64_t best_base = 0;
        uint64_t best_len = 0;
        for (uint32_t i = 0; i < bi->memmap_count; i++) {
            if (map[i].type == FINTE_BOOT_MMAP_USABLE &&
                map[i].base >= 0x40000000ull &&
                map[i].base < 0x100000000ull &&
                map[i].length > best_len) {
                best_base = map[i].base;
                best_len = map[i].length;
            }
        }
        if (best_len) {
            info.ram_base = best_base;
            info.ram_size = best_len;
        }
    }
#if defined(__aarch64__) || defined(_M_ARM64)
    if (info.smmu_count) {
        (void)finte_platform_smmu_probe(&info);
    }
#endif
    g_platform = info;
}
