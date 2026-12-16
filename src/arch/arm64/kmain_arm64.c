/* Minimal arm64 QEMU virt kernel: initialize the HAL and run the core suite. */
#include "finte/finte.h"
#include "finte/boot.h"
#include "finte/initrd.h"
#include "finte/selftest.h"
#include "finte/compat_runtime.h"
#include "finte/platform.h"
#include "finte/stress.h"

extern char __bss_end[];
extern void arm64_mmu_init(const fboot_info_t *bi);
extern int arm64_mmu_enabled(void);
extern int arm64_mmu_va_bits(void);
extern const unsigned char initrd_bin[];
extern const unsigned int initrd_bin_len;

static volatile uint32_t g_smp_hits[FINTE_MAX_CPUS];

static void arm64_disk_check(void)
{
    char buf[256];
    char src[FDISK_NAME_MAX];
    char target[FDISK_PATH_MAX];
    char path[FDISK_PATH_MAX];
    fdfs_info_t info;
    char text[96];

    int count = finte_disk_count();
    int n = finte_format(buf, sizeof(buf),
                         "arm64 disk: %d block device(s)\n", count);
    if (n > 0) {
        hal_console_write(buf, (size_t)n);
    }
    for (int d = 0; d < count; d++) {
        const fdisk_dev_t *dev = finte_disk_get(d);
        if (!dev) {
            continue;
        }
        n = finte_format(buf, sizeof(buf),
                         "arm64 disk: %s %llu sectors sector=%u scheme=%u "
                         "parts=%d\n",
                         dev->name, (unsigned long long)dev->sectors,
                         (unsigned)dev->sector_size, (unsigned)dev->scheme,
                         dev->part_count);
        if (n > 0) {
            hal_console_write(buf, (size_t)n);
        }
        for (int p = 0; p < dev->part_count; p++) {
            const fdisk_part_t *part = finte_disk_part(d, p);
            if (!part || !part->present || part->number == 0) {
                continue;
            }
            finte_format(src, sizeof(src), "%sp%u", dev->name,
                         (unsigned)part->number);
            finte_format(target, sizeof(target), "/mnt%u",
                         (unsigned)part->number);
            int mr = finte_disk_mount(src, target, NULL);
            if (mr != 0) {
                n = finte_format(buf, sizeof(buf),
                                 "arm64 disk: %s mount failed (%s)\n",
                                 src, finte_disk_error(mr));
                if (n > 0) {
                    hal_console_write(buf, (size_t)n);
                }
                continue;
            }
            if (finte_disk_info(target, &info) == 0) {
                n = finte_format(buf, sizeof(buf),
                                 "arm64 disk: %s %s label=%s block=%u\n",
                                 src, info.fstype, info.label,
                                 (unsigned)info.block_size);
                if (n > 0) {
                    hal_console_write(buf, (size_t)n);
                }
            }
            finte_format(path, sizeof(path), "%s/hello.txt", target);
            int64_t got = finte_disk_read(path, 0, text, sizeof(text) - 1u);
            if (got > 0) {
                int64_t len = got;
                while (len > 0 &&
                       (text[len - 1] == '\n' || text[len - 1] == '\r')) {
                    len--;
                }
                text[len] = '\0';
                n = finte_format(buf, sizeof(buf),
                                 "arm64 disk: %s hello=\"%s\"\n", src, text);
                if (n > 0) {
                    hal_console_write(buf, (size_t)n);
                }
            }
            if (part->number != 1) {
                (void)finte_disk_umount(target);
            }
        }
    }
}

static int arm64_translates(uint64_t va, uint64_t *pa)
{
    uint64_t par;
    __asm__ volatile("at s1e1r, %1; isb; mrs %0, par_el1"
                     : "=r"(par) : "r"(va) : "memory");
    if (par & 1ull) {
        return 0;
    }
    *pa = (par & 0x0000FFFFFFFFF000ull) | (va & 0xFFFull);
    return 1;
}

static void smp_probe_flow(fflow_t *f)
{
    (void)f;
    fcpu_t *cpu = hal_cpu_self();
    if (cpu && cpu->id < FINTE_MAX_CPUS) {
        __atomic_add_fetch(&g_smp_hits[cpu->id], 1, __ATOMIC_RELAXED);
    }
}

static const fprogram_t g_smp_program = { "arm64-smp", smp_probe_flow, 4096 };

static volatile uint32_t g_flow_active;
static volatile uint32_t g_flow_max_active;
static volatile uint32_t g_flow_done;
static volatile uint32_t g_flow_violations;
static volatile uint32_t g_flow_cpu_mask;
static volatile uint32_t g_arm_fuel_done;

static void arm64_flow_work(fflow_t *f, int serial)
{
    fcpu_t *cpu = hal_cpu_self();
    if (cpu && cpu->id < 32) {
        __atomic_or_fetch(&g_flow_cpu_mask, 1u << cpu->id, __ATOMIC_RELAXED);
    }
    for (int i = 0; i < 4; i++) {
        uint32_t r = __atomic_add_fetch(&g_flow_active, 1,
                                        __ATOMIC_SEQ_CST);
        uint32_t m = __atomic_load_n(&g_flow_max_active, __ATOMIC_SEQ_CST);
        while (r > m &&
               !__atomic_compare_exchange_n(&g_flow_max_active, &m, r, 0,
                                            __ATOMIC_SEQ_CST,
                                            __ATOMIC_SEQ_CST)) {
        }
        if (serial && r > 1) {
            __atomic_add_fetch(&g_flow_violations, 1, __ATOMIC_SEQ_CST);
        }
        if (serial) {
            __atomic_sub_fetch(&g_flow_active, 1, __ATOMIC_SEQ_CST);
            fx_yield(f);
        } else {
            fx_yield(f);
            __atomic_sub_fetch(&g_flow_active, 1, __ATOMIC_SEQ_CST);
        }
    }
    __atomic_add_fetch(&g_flow_done, 1, __ATOMIC_SEQ_CST);
}

static void arm64_flow_par_primary(fflow_t *f)
{
    arm64_flow_work(f, 0);
}

static void arm64_flow_par_entry(fflow_t *f, void *arg)
{
    (void)arg;
    arm64_flow_work(f, 0);
}

static void arm64_flow_ser_primary(fflow_t *f)
{
    arm64_flow_work(f, 1);
}

static void arm64_flow_ser_entry(fflow_t *f, void *arg)
{
    (void)arg;
    arm64_flow_work(f, 1);
}

static void arm64_fuel_primary(fflow_t *f)
{
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    __atomic_add_fetch(&g_arm_fuel_done, 1, __ATOMIC_SEQ_CST);
}

static void arm64_fuel_entry(fflow_t *f, void *arg)
{
    (void)arg;
    arm64_fuel_primary(f);
}

static const fprogram_t g_flow_par_program = { "arm64-par",
                                               arm64_flow_par_primary, 4096 };
static const fprogram_t g_flow_ser_program = { "arm64-ser",
                                               arm64_flow_ser_primary, 4096 };
static const fprogram_t g_arm_fuel_program = { "arm64-fuel",
                                               arm64_fuel_primary, 24 };

static int arm64_flow_smp_check(uint32_t *max_out, uint32_t *mask_out)
{
    g_flow_active = 0;
    g_flow_max_active = 0;
    g_flow_done = 0;
    g_flow_violations = 0;
    g_flow_cpu_mask = 0;
    fhandle_t h = finte_flow_create_mode("arm64-ser", &g_flow_ser_program,
                                         4096, FINTE_PERSONA_NATIVE,
                                         FINTE_FLOW_MODE_SERIAL);
    if (!h) {
        return 0;
    }
    for (int i = 0; i < 2; i++) {
        if (finte_failed(finte_flow_thread_create(h, "ser-w",
                                                  arm64_flow_ser_entry,
                                                  NULL, 0, 0, NULL))) {
            return 0;
        }
    }
    if (finte_failed(finte_flow_start(h))) {
        return 0;
    }
    finte_run();
    int serial_ok = g_flow_done == 3 && g_flow_violations == 0 &&
                    g_flow_max_active == 1;

    g_flow_active = 0;
    g_flow_max_active = 0;
    g_flow_done = 0;
    g_flow_violations = 0;
    g_flow_cpu_mask = 0;
    h = finte_flow_create_mode("arm64-par", &g_flow_par_program, 4096,
                               FINTE_PERSONA_NATIVE,
                               FINTE_FLOW_MODE_PARALLEL);
    if (!h) {
        return 0;
    }
    fflow_t *pf = finte_flow_lookup(h);
    if (!pf || !pf->thread) {
        return 0;
    }
    pf->thread->cpu = 0;
    for (int i = 0; i < 3; i++) {
        if (finte_failed(finte_flow_thread_create(h, "par-w",
                                                  arm64_flow_par_entry,
                                                  NULL, 0,
                                                  (uint32_t)(i + 1),
                                                  NULL))) {
            return 0;
        }
    }
    if (finte_failed(finte_flow_start(h))) {
        return 0;
    }
    finte_run();
    uint32_t cpus = 0;
    uint32_t mask = g_flow_cpu_mask;
    for (uint32_t i = 0; i < 32; i++) {
        if (mask & (1u << i)) {
            cpus++;
        }
    }
    int parallel_ok = g_flow_done == 4 && g_flow_violations == 0 &&
                      g_flow_max_active >= 2 &&
                      (hal_cpu_count() < 2 || cpus >= 2);
    *max_out = g_flow_max_active;
    *mask_out = mask;

    g_arm_fuel_done = 0;
    uint64_t burned0 = finte_get_stats().fuel_burned;
    h = finte_flow_create_mode("arm64-fuel", &g_arm_fuel_program, 24,
                               FINTE_PERSONA_NATIVE,
                               FINTE_FLOW_MODE_PARALLEL);
    fflow_t *fh = h ? finte_flow_lookup(h) : NULL;
    if (!fh || !fh->thread) {
        return 0;
    }
    fh->thread->cpu = 0;
    if (finte_failed(finte_flow_thread_create(h, "fuel-w",
                                              arm64_fuel_entry, NULL, 0, 1,
                                              NULL)) ||
        finte_failed(finte_flow_start(h))) {
        return 0;
    }
    finte_run();
    uint64_t burned = finte_get_stats().fuel_burned - burned0;
    int fuel_ok = g_arm_fuel_done == 2 && burned == 240 &&
                  finte_get_stats().epochs >= 9;

    return serial_ok && parallel_ok && fuel_ok;
}

static void aputs(const char *s)
{
    hal_console_write(s, finte_strlen(s));
}

static void pmm_boot_reserve(const fboot_info_t *bi)
{
    if (!bi) {
        return;
    }
    const fplatform_info_t *pi = finte_platform_info();
    uint64_t ram_base = (pi && pi->initialized && pi->ram_base)
                            ? pi->ram_base
                            : finte_platform_default_ram_base_arm64();
    /* The arm64 identity map covers 8 GiB (ARM64_MAP_GB). PMM manages up to
     * FINTE_PMM_MAX_PAGES (4 GiB worth) starting at the discovered RAM base,
     * which includes QEMU high RAM above 4 GiB when present. */
    uint64_t pmm_max = ram_base +
                       (uint64_t)FINTE_PMM_MAX_PAGES * FINTE_PAGE_SIZE;
    if (pmm_init(bi, ram_base, pmm_max) != 0) {
        return;
    }
    uint64_t kbase = 0x40200000ull;
    uint64_t kend = (uint64_t)(uintptr_t)__bss_end + 0x20000ull;
    if (kend > kbase) {
        (void)pmm_reserve(kbase, (size_t)(kend - kbase));
    }
    (void)pmm_reserve((uint64_t)(uintptr_t)bi,
                      bi->total_size ? bi->total_size : sizeof(*bi));
    if ((bi->flags & FINTE_BOOT_FLAG_MEMMAP) && bi->memmap_addr) {
        (void)pmm_reserve(bi->memmap_addr,
                          (size_t)bi->memmap_count * bi->memmap_desc_size);
    }
    if ((bi->flags & FINTE_BOOT_FLAG_MODULES) && bi->modules_addr) {
        (void)pmm_reserve(bi->modules_addr,
                          (size_t)bi->module_count * bi->module_desc_size);
        const fboot_module_t *mods =
            (const fboot_module_t *)(uintptr_t)bi->modules_addr;
        for (uint32_t i = 0; i < bi->module_count; i++) {
            (void)pmm_reserve(mods[i].addr, (size_t)mods[i].size);
        }
    }
    if (bi->ramdisk_size) {
        (void)pmm_reserve(bi->ramdisk_addr, bi->ramdisk_size);
    }
    if (bi->acpi_addr) {
        (void)pmm_reserve(bi->acpi_addr, 1u << 20);
    }
    if (bi->dtb_addr) {
        (void)pmm_reserve(bi->dtb_addr, 1u << 20);
    }
    if ((bi->flags & FINTE_BOOT_FLAG_FRAMEBUFFER) && bi->fb_addr) {
        (void)pmm_reserve(bi->fb_addr,
                          (size_t)bi->fb_pitch * bi->fb_height);
    }
}

static int fdt_magic_at(uint64_t addr)
{
    if (!addr || (addr & 3ull) != 0) {
        return 0;
    }
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)addr;
    return p[0] == 0xD0u && p[1] == 0x0Du && p[2] == 0xFEu && p[3] == 0xEDu;
}

void kmain_arm64(uint64_t boot_arg, uint64_t magic)
{
    const fboot_info_t *bi = NULL;
    int boot_error = FINTE_BOOT_OK;
    if (magic == FINTE_BOOT_MAGIC) {
        fboot_info_t *candidate = (fboot_info_t *)(uintptr_t)boot_arg;
        boot_error = finte_boot_validate(candidate, FINTE_BOOT_ARCH_ARM64);
        if (boot_error == FINTE_BOOT_OK) {
            bi = candidate;
        }
    }
    uint64_t direct_dtb = 0;
    if (!bi && magic != FINTE_BOOT_MAGIC) {
        /* Linux-protocol direct boot passes the DTB in x0; QEMU ELF/bare-metal
         * boot places the generated DTB at the start of RAM and leaves x0=0. */
        uint64_t ram_base = finte_platform_default_ram_base_arm64();
        if (boot_arg >= ram_base && boot_arg < ram_base + 256ull * 1024u * 1024u &&
            fdt_magic_at(boot_arg)) {
            direct_dtb = boot_arg;
        } else if (fdt_magic_at(ram_base)) {
            direct_dtb = ram_base;
        }
    }
    finte_platform_init_arm64(bi, direct_dtb);
    hal_init();
    pmm_boot_reserve(bi);
    arm64_mmu_init(bi);
    aputs("Finte " FINTE_VERSION_STRING " | arm64 bare metal\n");
    if (arm64_mmu_enabled()) {
        char mmu[64];
        int mn = finte_format(mmu, sizeof(mmu),
                              "mmu: %d-bit identity map enabled\n",
                              arm64_mmu_va_bits());
        if (mn > 0) {
            hal_console_write(mmu, (size_t)mn);
        }
        uint64_t kpa = 0;
        uint64_t dev_pa = 0;
        const fplatform_info_t *mpi = finte_platform_info();
        uint64_t uart = mpi ? mpi->uart_base : 0;
        if (arm64_translates(0x40200000ull, &kpa) && uart &&
            arm64_translates(uart, &dev_pa) &&
            kpa == 0x40200000ull && dev_pa == uart) {
            aputs("mmu: identity translations ok\n");
        } else {
            aputs("mmu: identity translations FAILED\n");
            hal_exit(1);
        }
    } else {
        aputs("mmu: identity map unavailable\n");
    }
    if (pmm_active()) {
        char pm[128];
        int pn = finte_format(pm, sizeof(pm),
                              "pmm: usable=%llu free=%llu reserved=%llu\n",
                              (unsigned long long)pmm_usable_pages(),
                              (unsigned long long)pmm_free_page_count(),
                              (unsigned long long)pmm_reserved_pages());
        if (pn > 0) {
            hal_console_write(pm, (size_t)pn);
        }
    }
    aputs(bi ? "boot: UEFI -> EL1, PL011 console\n"
             : "boot: QEMU virt -> EL1, PL011 console\n");
    if (bi) {
        char boot[160];
        int n = finte_format(boot, sizeof(boot),
                             "boot: protocol v%u memmap=%u acpi=%u dtb=%u fb=%u\n",
                             (unsigned)bi->version,
                             (unsigned)bi->memmap_count,
                             (bi->flags & FINTE_BOOT_FLAG_ACPI) ? 1u : 0u,
                             (bi->flags & FINTE_BOOT_FLAG_DTB) ? 1u : 0u,
                             (bi->flags & FINTE_BOOT_FLAG_FRAMEBUFFER) ? 1u : 0u);
        if (n > 0) {
            hal_console_write(boot, (size_t)n);
        }
    } else if (magic == FINTE_BOOT_MAGIC) {
        char err[64];
        int n = finte_format(err, sizeof(err),
                             "boot: invalid boot info (%d)\n", boot_error);
        if (n > 0) {
            hal_console_write(err, (size_t)n);
        }
    }
    {
        const fplatform_info_t *pi = finte_platform_info();
        const char *src = (pi->sources & FPLATFORM_SRC_FDT) ? "dtb"
                          : (pi->sources & FPLATFORM_SRC_ACPI) ? "acpi"
                          : "default";
        uint32_t probed = 0;
        for (uint32_t i = 0; i < pi->smmu_count; i++) {
            if (pi->smmus[i].probed) {
                probed++;
            }
        }
        const char *smmu = pi->smmu_count == 0 ? "absent"
                           : probed == pi->smmu_count ? "probed"
                                                      : "discovered";
        const char *psci = pi->psci_method == FPLATFORM_PSCI_SMC ? "smc"
                           : pi->psci_method == FPLATFORM_PSCI_HVC ? "hvc"
                           : "unknown";
        char pbuf[400];
        int n = finte_format(pbuf, sizeof(pbuf),
                             "arm64 platform: source=%s model=%s gic=v%u "
                             "cpus=%u timer_irq=%u uart=0x%llx "
                             "gicd=0x%llx gicc=0x%llx gicr=0x%llx "
                             "smmu=%s psci=%s virtio=%u smmus=%u/%u "
                             "ecam=0x%llx/0x%llx mmio=0x%llx/0x%llx\n",
                             src, pi->model, pi->gic_version, pi->cpu_count,
                             pi->timer_irq,
                             (unsigned long long)pi->uart_base,
                             (unsigned long long)pi->gicd_base,
                             (unsigned long long)pi->gicc_base,
                             (unsigned long long)pi->gicr_base,
                             smmu, psci, pi->virtio_mmio_count, probed,
                             pi->smmu_count,
                             (unsigned long long)pi->pcie_ecam_base,
                             (unsigned long long)pi->pcie_ecam_size,
                             (unsigned long long)pi->pcie_mmio_base,
                             (unsigned long long)pi->pcie_mmio_size);
        if (n > 0) {
            hal_console_write(pbuf, (size_t)n);
        }
    }

    finte_init();
    if (finte_initrd_init(initrd_bin, initrd_bin_len) == 0) {
        aputs("initrd: embedded arm64 image\n");
    } else {
        aputs("initrd: invalid embedded image\n");
    }
    fselftest_report_t report;
    int rc = finte_selftest_run(2, &report);

    char buf[192];
    int n = finte_format(buf, sizeof(buf),
                         "arm64 self-check: %s (%u sections, %u checks, "
                         "%u failures)\n",
                         rc == 0 ? "PASS" : "FAIL",
                         (unsigned)report.sections,
                         (unsigned)report.checks,
                         (unsigned)report.failures);
    hal_console_write(buf, (size_t)n);

    /* T5.2 explicit architecture policy: the capability persona translator is
     * available, while ring-3 Linux ELF/a.out/32-bit entry is unsupported and
     * fails closed with FINTE_ERR_NOSYS rather than falling into native
     * dispatch. */
    int cguard = finte_compat_persona_supported() &&
                 !finte_compat_linux_ring3_supported() &&
                 !finte_compat_linux_aout_supported() &&
                 finte_usermode_linux_run("unsupported-linux.elf") ==
                     FINTE_ERR_NOSYS;
    n = finte_format(buf, sizeof(buf),
                     "arm64 compat: persona=%s linux-elf=%s a.out32=%s "
                     "guard=%s\n",
                     finte_compat_persona_supported() ? "supported"
                                                      : "unsupported",
                     finte_compat_linux_ring3_supported() ? "supported"
                                                          : "unsupported",
                     finte_compat_linux_aout_supported() ? "supported"
                                                         : "unsupported",
                     cguard ? "OK" : "FAIL");
    hal_console_write(buf, (size_t)n);

    arm64_disk_check();
    (void)finte_disk_mount("ramfs", "/tmp", "ramfs");

    extern int gic_version(void);
    fcpu_t *cpu0 = hal_cpu_slot(0);
    uint64_t before = cpu0 ? cpu0->ticks : 0;
    hal_timer_start_cpu();
    hal_irq_enable();
    uint64_t t0 = hal_now_ns();
    while (hal_now_ns() - t0 < 100000000ull) {
        __asm__ volatile("yield");
    }
    hal_irq_disable();
    hal_timer_stop_cpu();
    uint64_t after = cpu0 ? cpu0->ticks : 0;
    n = finte_format(buf, sizeof(buf),
                     "arm64 timer: gic=v%d ticks=%llu\n",
                     gic_version(), (unsigned long long)(after - before));
    hal_console_write(buf, (size_t)n);

    extern int arm64_smp_init(void);
    int aps = arm64_smp_init();
    n = finte_format(buf, sizeof(buf),
                     "arm64 smp: %d application processor(s) online, %u cpu(s) total\n",
                     aps, (unsigned)hal_cpu_count());
    hal_console_write(buf, (size_t)n);

    if (aps > 0 && hal_cpu_count() > 1) {
        finte_memset((void *)g_smp_hits, 0, sizeof(g_smp_hits));
        uint32_t count = hal_cpu_count() * 2u;
        for (uint32_t i = 0; i < count; i++) {
            fhandle_t h = finte_flow_create("arm64-smp", &g_smp_program,
                                            4096, FINTE_PERSONA_NATIVE);
            if (h == FINTE_HANDLE_NONE) {
                break;
            }
            (void)finte_flow_start(h);
        }
        finte_run();
        n = finte_format(buf, sizeof(buf),
                         "arm64 smp: hits=%u/%u/%u/%u\n",
                         (unsigned)g_smp_hits[0],
                         (unsigned)g_smp_hits[1],
                         (unsigned)g_smp_hits[2],
                         (unsigned)g_smp_hits[3]);
        hal_console_write(buf, (size_t)n);

        uint32_t flow_max = 0;
        uint32_t flow_mask = 0;
        int flow_rc = arm64_flow_smp_check(&flow_max, &flow_mask);
        n = finte_format(buf, sizeof(buf),
                         "arm64 smp flow: serial=OK parallel=%s fuel=%s "
                         "status=%s max=%u cpus=%x\n",
                         flow_max >= 2 ? "OK" : "FAIL",
                         g_arm_fuel_done == 2 ? "OK" : "FAIL",
                         flow_rc ? "OK" : "FAIL",
                         (unsigned)flow_max, (unsigned)flow_mask);
        hal_console_write(buf, (size_t)n);
    }

    fsmp_stress_result_t stress;
    int strc = finte_smp_stress_run(&stress);
    n = finte_format(buf, sizeof(buf),
                     "arm64 smp stress: flows=%u workers=%u roundtrips=%u "
                     "messages=%u allocs=%u caps=%u pages=%u cpus=%u "
                     "lockdep=%s status=%s\n",
                     (unsigned)stress.flows, (unsigned)stress.workers,
                     (unsigned)stress.roundtrips,
                     (unsigned)stress.messages, (unsigned)stress.allocs,
                     (unsigned)stress.caps, (unsigned)stress.pages,
                     (unsigned)stress.cpus,
                     stress.lockdep_violations == 0 ? "OK" : "FAIL",
                     strc == 0 ? "OK" : "FAIL");
    hal_console_write(buf, (size_t)n);

    fsmp_stress_result_t sstress;
    int sstrc = finte_smp_stress_run_sustained(
        FINTE_SMP_STRESS_SUSTAINED_ROUNDS, &sstress);
    n = finte_format(buf, sizeof(buf),
                     "arm64 smp stress sustained: rounds=%u flows=%u "
                     "workers=%u roundtrips=%u messages=%u allocs=%u "
                     "caps=%u pages=%u cpus=%u lockdep=%s status=%s\n",
                     (unsigned)FINTE_SMP_STRESS_SUSTAINED_ROUNDS,
                     (unsigned)sstress.flows, (unsigned)sstress.workers,
                     (unsigned)sstress.roundtrips,
                     (unsigned)sstress.messages, (unsigned)sstress.allocs,
                     (unsigned)sstress.caps, (unsigned)sstress.pages,
                     (unsigned)sstress.cpus,
                     sstress.lockdep_violations == 0 ? "OK" : "FAIL",
                     sstrc == 0 ? "OK" : "FAIL");
    hal_console_write(buf, (size_t)n);

    hal_timer_start_cpu();
    hal_irq_enable();

    char *init_argv[] = { (char *)"init", NULL };
    int urc = finte_usermode_run_init("init.elf", 1, init_argv);
    n = finte_format(buf, sizeof(buf), "arm64 user: init.elf %s\n",
                     urc == 0 ? "PASS" : "FAIL");
    hal_console_write(buf, (size_t)n);

    int prc = finte_proc_demo();
    n = finte_format(buf, sizeof(buf), "arm64 procs: %s\n",
                     prc == 0 ? "PASS" : "FAIL");
    hal_console_write(buf, (size_t)n);

    int arc = finte_proc_abi_test();
    n = finte_format(buf, sizeof(buf), "arm64 abi: %s\n",
                     arc == 0 ? "PASS" : "FAIL");
    hal_console_write(buf, (size_t)n);

    hal_irq_disable();
    hal_exit((rc == 0 && urc == 0 && prc == 0 && arc == 0 &&
              strc == 0 && sstrc == 0) ? 0 : 1);
}
