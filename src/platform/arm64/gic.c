/* GICv2/GICv3 driver for discovered arm64 platforms + generic timer IRQ and
 * exception/SVC reporting. Bases/version come from the platform abstraction
 * (DTB/ACPI discovery), not hard-coded QEMU addresses. */
#include "finte/finte.h"
#include "finte/platform.h"
#include "gic.h"

#define GIC_IRQ_TIMER_DEFAULT 30u
#define GIC_MAX_HANDLERS 8u
#define GIC_SPI_BASE 32u

typedef struct gic_handler {
    uint32_t intid;
    void *arg;
    gic_irq_handler_t fn;
} gic_handler_t;

static gic_handler_t g_handlers[GIC_MAX_HANDLERS];
static volatile int g_handler_lock;

#define FRAME_ELR  31u
#define FRAME_SPSR 32u
#define FRAME_ESR  33u
#define FRAME_FAR  34u

static int g_gic_version;
static uint32_t g_timer_irq = GIC_IRQ_TIMER_DEFAULT;
static uint32_t g_ipi_irq;
static uint64_t g_gicd_base;
static uint64_t g_gicc_base;
static uint64_t g_gicr_base;
static uint64_t g_gicr_stride = 0x20000ull;

static volatile uint32_t *mmio32(uint64_t base, uint32_t off)
{
    return (volatile uint32_t *)(uintptr_t)(base + off);
}

static volatile uint8_t *mmio8(uint64_t base, uint32_t off)
{
    return (volatile uint8_t *)(uintptr_t)(base + off);
}

static volatile uint64_t *mmio64(uint64_t base, uint32_t off)
{
    return (volatile uint64_t *)(uintptr_t)(base + off);
}

static void spin_wait_mask(uint64_t base, uint32_t off, uint32_t mask,
                           uint32_t want)
{
    volatile uint32_t *r = mmio32(base, off);
    for (uint32_t i = 0; i < 1000000u; i++) {
        if ((*r & mask) == want) {
            return;
        }
    }
}

int gic_version(void)
{
    return g_gic_version;
}

void gic_init(void)
{
    const fplatform_info_t *pi = finte_platform_info();
    if (!pi || !pi->initialized) {
        g_gic_version = 0;
        return;
    }
    g_gic_version = (int)pi->gic_version;
    g_gicd_base = pi->gicd_base;
    g_gicc_base = pi->gicc_base;
    g_gicr_base = pi->gicr_base;
    if (pi->gicr_stride) {
        g_gicr_stride = pi->gicr_stride;
    }
    if (pi->timer_irq) {
        g_timer_irq = pi->timer_irq;
    }
    g_ipi_irq = pi->ipi_irq <= 15u ? pi->ipi_irq : 0u;
    if (g_gic_version == 2) {
        if (!g_gicd_base || !g_gicc_base || g_timer_irq >= 32u) {
            g_gic_version = 0;
            return;
        }
        *mmio32(g_gicd_base, 0x000) = 0;
        for (uint32_t i = 0; i < 32; i++) {
            *mmio32(g_gicd_base, 0x180u + i * 4u) = 0xFFFFFFFFu;
        }
        volatile uint8_t *pri = mmio8(g_gicd_base, 0x400);
        for (uint32_t i = 0; i < 1024; i++) {
            pri[i] = 0xA0;
        }
        *mmio8(g_gicd_base, 0x800u + g_timer_irq) = 1;
        *mmio8(g_gicd_base, 0x800u + g_ipi_irq) = 1;
        *mmio32(g_gicd_base, 0x000) = 1;
    } else if (g_gic_version == 3) {
        if (!g_gicd_base || !g_gicr_base || g_timer_irq >= 32u) {
            g_gic_version = 0;
            return;
        }
        volatile uint32_t *d = mmio32(g_gicd_base, 0);
        uint32_t ctlr = *d;
        uint32_t ds = ctlr & (1u << 6);
        *d = 0;
        spin_wait_mask(g_gicd_base, 0, 1u << 31, 0);
        /* ARE_NS + EnableGrp1NS, preserving firmware DS configuration. */
        *d = (1u << 4) | (1u << 1) | ds;
        spin_wait_mask(g_gicd_base, 0, 1u << 31, 0);
    } else {
        g_gic_version = 0;
    }
}

static uint64_t gicv3_rd_base(uint32_t cpu)
{
    return g_gicr_base + (uint64_t)cpu * g_gicr_stride;
}

void gic_init_cpu(void)
{
    if (g_gic_version == 2) {
        *mmio32(g_gicc_base, 0x000) = 0;
        *mmio32(g_gicc_base, 0x004) = 0xFF;
        *mmio32(g_gicc_base, 0x000) = 1;
        *mmio32(g_gicd_base, 0x100) =
            (1u << g_ipi_irq) | (1u << g_timer_irq);
    } else if (g_gic_version == 3) {
        uint32_t cpu = hal_cpu_self() ? hal_cpu_self()->id : 0;
        uint64_t rd = gicv3_rd_base(cpu);
        uint64_t sgi = rd + 0x10000ull;
        volatile uint32_t *waker = mmio32(rd, 0x14);
        *waker &= ~(1u << 1); /* ProcessorSleep = 0 */
        spin_wait_mask(rd, 0x14, 1u << 2, 0); /* !ChildrenAsleep */
        /* Route the SGIs/PPIs used by the kernel to Group 1 NS. */
        *mmio32(sgi, 0x080) |= (1u << g_ipi_irq) | (1u << g_timer_irq);
        *mmio32(sgi, 0xD00) &= ~((1u << g_ipi_irq) | (1u << g_timer_irq));
        volatile uint8_t *pri = mmio8(sgi, 0x400);
        pri[g_ipi_irq] = 0xA0;
        pri[g_timer_irq] = 0xA0;
        *mmio32(sgi, 0x180) = 0xFFFFFFFFu; /* disable all first */
        *mmio32(sgi, 0x100) =
            (1u << g_ipi_irq) | (1u << g_timer_irq);
        uint64_t sre = 0;
        __asm__ volatile("mrs %0, icc_sre_el1" : "=r"(sre));
        sre |= 1ull; /* SRE */
        __asm__ volatile("msr icc_sre_el1, %0" : : "r"(sre) : "memory");
        __asm__ volatile("isb" : : : "memory");
        __asm__ volatile("msr icc_pmr_el1, %0" : : "r"(0xFFull) : "memory");
        __asm__ volatile("msr icc_ctlr_el1, %0" : : "r"(0ull) : "memory");
        __asm__ volatile("msr icc_bpr1_el1, %0" : : "r"(0ull) : "memory");
        __asm__ volatile("msr icc_igrpen1_el1, %0" : : "r"(1ull) : "memory");
        __asm__ volatile("isb" : : : "memory");
    }
}

static uint64_t gic_current_affinity(void)
{
    uint64_t mpidr = 0;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return mpidr & 0x000000FF00FFFFFFull;
}

static int gic_configure_spi(uint32_t intid)
{
    if (intid < GIC_SPI_BASE || intid >= 1020u || !g_gicd_base) {
        return -1;
    }
    uint32_t reg = intid / 32u;
    uint32_t bit = intid % 32u;
    uint32_t cfg_off = 0xC00u + (intid / 16u) * 4u;
    uint32_t cfg_shift = (intid % 16u) * 2u;

    /* Edge-triggered priority 0xA0 SMMU/driver interrupt. */
    *mmio8(g_gicd_base, 0x400u + intid) = 0xA0;
    volatile uint32_t *cfg = mmio32(g_gicd_base, cfg_off);
    *cfg = (*cfg & ~(3u << cfg_shift)) | (2u << cfg_shift);

    if (g_gic_version == 2) {
        volatile uint32_t *target =
            mmio32(g_gicd_base, 0x800u + (intid & ~3u));
        uint32_t shift = (intid & 3u) * 8u;
        *target = (*target & ~(0xFFu << shift)) | (1u << shift);
    } else if (g_gic_version == 3) {
        /* Group 1 NS, routed to the boot CPU affinity. */
        volatile uint32_t *grp = mmio32(g_gicd_base, 0x80u + reg * 4u);
        *grp |= 1u << bit;
        *mmio64(g_gicd_base, 0x6000u + intid * 8u) =
            gic_current_affinity();
    } else {
        return -1;
    }
    *mmio32(g_gicd_base, 0x100u + reg * 4u) = 1u << bit;
    __asm__ volatile("dsb sy" : : : "memory");
    spin_wait_mask(g_gicd_base, 0, 1u << 31, 0);
    return 0;
}

int gic_irq_register(uint32_t intid, gic_irq_handler_t handler, void *arg)
{
    if (!handler || intid < GIC_SPI_BASE || intid >= 1020u) {
        return -1;
    }
    if (g_gic_version != 2 && g_gic_version != 3) {
        return -1;
    }
    hal_spin_lock(&g_handler_lock);
    for (uint32_t i = 0; i < GIC_MAX_HANDLERS; i++) {
        if (g_handlers[i].fn && g_handlers[i].intid == intid) {
            hal_spin_unlock(&g_handler_lock);
            return -1;
        }
    }
    uint32_t slot = GIC_MAX_HANDLERS;
    for (uint32_t i = 0; i < GIC_MAX_HANDLERS; i++) {
        if (!g_handlers[i].fn) {
            slot = i;
            break;
        }
    }
    if (slot == GIC_MAX_HANDLERS) {
        hal_spin_unlock(&g_handler_lock);
        return -1;
    }
    g_handlers[slot].intid = intid;
    g_handlers[slot].arg = arg;
    __atomic_store_n(&g_handlers[slot].fn, handler, __ATOMIC_RELEASE);
    int rc = gic_configure_spi(intid);
    if (rc != 0) {
        __atomic_store_n(&g_handlers[slot].fn, NULL, __ATOMIC_RELEASE);
        g_handlers[slot].arg = NULL;
    }
    hal_spin_unlock(&g_handler_lock);
    return rc;
}

int gic_dispatch_irq(uint32_t intid)
{
    for (uint32_t i = 0; i < GIC_MAX_HANDLERS; i++) {
        gic_irq_handler_t fn =
            __atomic_load_n(&g_handlers[i].fn, __ATOMIC_ACQUIRE);
        if (fn && g_handlers[i].intid == intid) {
            fn(g_handlers[i].arg);
            return 1;
        }
    }
    return 0;
}

void gic_send_sgi(uint32_t cpu, uint32_t irq)
{
    if (irq > 15u) {
        return;
    }
    if (g_gic_version == 2) {
        if (cpu >= 8u) {
            return;
        }
        *mmio32(g_gicd_base, 0xF00) =
            ((1u << cpu) << 16) | (irq & 0xFu);
        __asm__ volatile("dsb sy" : : : "memory");
    } else if (g_gic_version == 3) {
        if (cpu >= 16u) {
            return;
        }
        uint64_t val = ((uint64_t)(irq & 0xFu) << 24) | (1ull << cpu);
        __asm__ volatile("msr icc_sgi1r_el1, %0" : : "r"(val) : "memory");
        __asm__ volatile("dsb sy; isb" : : : "memory");
    }
}

static uint32_t gic_ack(void)
{
    if (g_gic_version == 3) {
        uint64_t iar = 0;
        __asm__ volatile("mrs %0, icc_iar1_el1" : "=r"(iar));
        return (uint32_t)iar;
    }
    return *mmio32(g_gicc_base, 0x00C);
}

static void gic_eoi(uint32_t iar)
{
    if (g_gic_version == 3) {
        __asm__ volatile("msr icc_eoir1_el1, %0" : : "r"((uint64_t)iar)
                         : "memory");
        __asm__ volatile("isb" : : : "memory");
        return;
    }
    *mmio32(g_gicc_base, 0x010) = iar;
}

static void arm64_timer_irq(void)
{
    fcpu_t *cpu = hal_cpu_self();
    if (cpu) {
        cpu->ticks++;
    }
    __asm__ volatile("msr cntp_ctl_el0, xzr" : : : "memory");
    uint64_t freq = hal_cycles_per_sec();
    if (freq) {
        uint64_t tval = freq / 100u;
        if (tval == 0) {
            tval = 1;
        }
        __asm__ volatile("msr cntp_tval_el0, %0" : : "r"(tval) : "memory");
        __asm__ volatile("msr cntp_ctl_el0, %0" : : "r"(1ull) : "memory");
    }
    finte_sched_tick();
    finte_proc_timer_tick();
    if (cpu && cpu->current) {
        finte_sched_preempt(cpu->current);
    }
}

void arm64_irq_handler(uint64_t *frame)
{
    if (g_gic_version != 2 && g_gic_version != 3) {
        return;
    }
    uint32_t iar = gic_ack();
    uint32_t irq = iar & 0x3FFu;
    int from_el0 = (frame[FRAME_SPSR] & 0xFu) == 0;
    if (irq == g_timer_irq && irq < 1020u) {
        gic_eoi(iar);
        arm64_timer_irq();
        finte_proc_cpu_tick(10000000ull, from_el0);
        if (from_el0) {
            fflow_t *f = finte_flow_current();
            fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
            if (p && finte_proc_signal_pending(p)) {
                finte_process_signal_check(p, frame);
            }
        }
        return;
    }
    if (irq < 1020u) {
        (void)gic_dispatch_irq(irq);
        gic_eoi(iar);
    }
}

void arm64_sync_handler(uint64_t *frame)
{
    uint64_t esr = frame[FRAME_ESR];
    uint64_t far = frame[FRAME_FAR];
    uint64_t elr = frame[FRAME_ELR];
    uint64_t spsr = frame[FRAME_SPSR];
    unsigned ec = (unsigned)((esr >> 26) & 0x3Fu);
    int from_el0 = (spsr & 0xFu) == 0;

    if (from_el0 && ec == 0x15u) { /* SVC from AArch64 EL0 */
        fflow_t *f = finte_flow_current();
        fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
        if (f && p && f->persona == FINTE_PERSONA_LINUX) {
            /* T5.2 boundary: ring-3 Linux ELF/a.out is x86_64-only. Fail
             * closed with Linux ENOSYS instead of dispatching native syscalls
             * for a Linux-persona flow. */
            frame[0] = (uint64_t)-(int64_t)38;
            return;
        }
        uint64_t nr = frame[8];
        uint64_t a0 = frame[0];
        uint64_t a1 = frame[1];
        uint64_t a2 = frame[2];
        uint64_t a3 = frame[3];
        uint64_t a4 = frame[4];
        uint64_t a5 = frame[5];
        frame[0] = finte_proc_syscall(p, nr, a0, a1, a2, a3, a4, a5,
                                      frame);
        if (p) {
            finte_process_signal_check(p, frame);
        }
        /* SVC's preferred return address already points past the
         * instruction; do not advance ELR again. */
        return;
    }
    if (from_el0 && (ec == 0x20u || ec == 0x21u || ec == 0x24u ||
                     ec == 0x25u || ec == 0x26u)) {
        fflow_t *f = finte_flow_current();
        fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
        int write = (ec == 0x24u || ec == 0x25u) &&
                    (esr & (1ull << 6)) != 0;
        if (p && p->space && finte_proc_page_fault(p, far, write) == 0) {
            return;
        }
        if (p && p->space && write &&
            finte_as_cow_fault(p->space, far, 1) == 0) {
            return; /* retry the write with the private page */
        }
    }
    if (from_el0 && (ec == 0x20u || ec == 0x21u || ec == 0x22u ||
                     ec == 0x24u || ec == 0x25u || ec == 0x26u ||
                     ec == 0x3Cu)) {
        finte_user_fault(ec, elr, far);
        /* No user process owned this fault: fall through to the panic. */
    }

    char buf[192];
    int n = finte_format(buf, sizeof(buf),
                         "\n[arm64] exception ec=0x%x esr=0x%llx far=0x%llx "
                         "elr=0x%llx spsr=0x%llx\n",
                         ec, (unsigned long long)esr,
                         (unsigned long long)far, (unsigned long long)elr,
                         (unsigned long long)spsr);
    if (n > 0) {
        hal_console_write(buf, (size_t)n);
    }
    hal_panic("arm64 exception");
}
