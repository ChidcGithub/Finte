/* Ring-3 GDT/TSS and the int 0x80 syscall gate.
 *
 * Address spaces and ELF loading live in process.c.  This file only owns the
 * privileged transition state: the user GDT descriptors, the TSS (whose RSP0
 * follows the running process's kernel stack) and the syscall entry. */
#include "finte/finte.h"
#include "process.h"
#include "hal_x86.h"

typedef struct __attribute__((packed)) tss64 {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} tss64_t;

typedef struct __attribute__((packed)) gdtr64 {
    uint16_t limit;
    uint64_t base;
} gdtr64_t;

static uint64_t g_gdt[FINTE_MAX_CPUS][8] __attribute__((aligned(16)));
static tss64_t g_tss[FINTE_MAX_CPUS] __attribute__((aligned(16)));
static uint8_t g_gdt_ready[FINTE_MAX_CPUS];

extern void um_load_gdt(const gdtr64_t *g);
extern void um_enter(uint64_t rip, uint64_t rsp, uint64_t flags)
    __attribute__((noreturn));
extern void um_syscall_entry(void);
extern void faults_set_kernel_cs(uint16_t cs);

static void wrmsr(uint32_t msr, uint64_t value)
{
    uint32_t lo = (uint32_t)value;
    uint32_t hi = (uint32_t)(value >> 32);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi));
}

static void enable_syscall_instruction(void)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    if ((lo & 1u) == 0) {
        lo |= 1u; /* EFER.SCE */
        __asm__ volatile("wrmsr" : : "c"(0xC0000080u), "a"(lo), "d"(hi));
    }
    /* Return to user CS=0x23/SS=0x1B from kernel CS=0x08. */
    wrmsr(0xC0000081u, ((uint64_t)0x13u << 48) | ((uint64_t)0x08u << 32));
    wrmsr(0xC0000082u, (uint64_t)(uintptr_t)&um_syscall_entry);
    /* TF|IF|DF|NT|RF|AC must be clear while the kernel uses the user stack
     * slot before switching to the guarded kernel stack. */
    wrmsr(0xC0000084u, 0x54700u);
}

static void gdt_set(uint64_t *gdt, int index, uint64_t value)
{
    gdt[index] = value;
}

static void build_gdt(uint32_t cpu)
{
    if (cpu >= FINTE_MAX_CPUS) {
        return;
    }
    hal_cpu_enable_sse();
    uint64_t *gdt = g_gdt[cpu];
    tss64_t *tss = &g_tss[cpu];
    uint64_t base = (uint64_t)(uintptr_t)tss;
    uint64_t limit = sizeof(*tss) - 1;
    gdt_set(gdt, 0, 0);
    gdt_set(gdt, 1, 0x00AF9A000000FFFFull); /* kernel code, L=1 */
    gdt_set(gdt, 2, 0x00CF92000000FFFFull); /* kernel data */
    gdt_set(gdt, 3, 0x00CFF2000000FFFFull); /* user data, DPL3 */
    gdt_set(gdt, 4, 0x00AFFA000000FFFFull); /* user code, DPL3, L=1 */
    gdt[5] = (limit & 0xFFFFu) |
             ((base & 0xFFFFFFu) << 16) |
             ((uint64_t)0x89 << 40) |
             (((limit >> 16) & 0xFu) << 48) |
             (((base >> 24) & 0xFFu) << 56);
    gdt[6] = base >> 32;
    gdt[7] = 0x00CFFA000000FFFFull; /* 32-bit user code, DPL3 (0x3B) */
    tss->iomap_base = sizeof(*tss);
    gdtr64_t gdtr = { sizeof(g_gdt[cpu]) - 1,
                      (uint64_t)(uintptr_t)g_gdt[cpu] };
    um_load_gdt(&gdtr);
    faults_set_kernel_cs(0x08);
    __asm__ volatile("mov $0x28, %%ax; ltr %%ax" : : : "rax");
}

/* Called by hal_ctx_switch before entering a flow.  It keeps this CPU's
 * TSS.RSP0 on the kernel stack of whichever user process is about to run. */
void hal_user_bind_stack(void *top)
{
    uint32_t cpu = hal_cpu_self()->id;
    if (cpu >= FINTE_MAX_CPUS) {
        return;
    }
    if (!g_gdt_ready[cpu]) {
        build_gdt(cpu);
        enable_syscall_instruction();
        g_gdt_ready[cpu] = 1;
    }
    uint64_t rsp0 = ((uint64_t)(uintptr_t)top & ~0xFull) - 16u;
    g_tss[cpu].rsp0 = rsp0;
    hal_cpu_self()->user_kstack = rsp0;
}

void usermode_prepare_cpu(uint32_t cpu)
{
    if (cpu >= FINTE_MAX_CPUS || g_gdt_ready[cpu]) {
        return;
    }
    build_gdt(cpu);
    enable_syscall_instruction();
    g_gdt_ready[cpu] = 1;
}

void usermode_prepare(void)
{
    usermode_prepare_cpu(hal_cpu_self()->id);
}

void usermode_syscall(uint64_t *regs)
{
    fflow_t *f = finte_flow_current();
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    if (p && p->abi32) {
        uint32_t args[6] = {
            (uint32_t)regs[13], /* ebx */
            (uint32_t)regs[12], /* ecx */
            (uint32_t)regs[11], /* edx */
            (uint32_t)regs[10], /* esi */
            (uint32_t)regs[9],  /* edi */
            (uint32_t)regs[8],  /* ebp */
        };
        int64_t rc = finte_linux32_proc_syscall(p, (uint32_t)regs[14], args,
                                                regs);
        regs[14] = (uint32_t)rc;
        if (rc < 0) {
            regs[17] |= 1ull; /* carry flag, Linux 1.0 _system_call style */
        } else {
            regs[17] &= ~1ull;
        }
        finte_process_signal_check(p, regs);
        return;
    }
    uint64_t nr = regs[14];
    uint64_t a0 = regs[9];  /* rdi */
    uint64_t a1 = regs[10]; /* rsi */
    uint64_t a2 = regs[11]; /* rdx */
    uint64_t a3 = regs[5];  /* r10 */
    uint64_t a4 = regs[7];  /* r8 */
    uint64_t a5 = regs[6];  /* r9 */
    regs[14] = finte_proc_syscall(p, nr, a0, a1, a2, a3, a4, a5, regs);
    if (p) {
        finte_process_signal_check(p, regs);
    }
}

/* syscall instruction frame: regs[0..14] are r15..rax in the same order as
 * the int 0x80 frame. regs[15..17] hold the user RIP, RFLAGS and RSP. */
void usermode_linux_syscall(uint64_t *regs)
{
    fflow_t *f = finte_flow_current();
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    uint64_t args[6];
    args[0] = regs[9];  /* rdi */
    args[1] = regs[10]; /* rsi */
    args[2] = regs[11]; /* rdx */
    args[3] = regs[5];  /* r10 */
    args[4] = regs[7];  /* r8 */
    args[5] = regs[6];  /* r9 */
    regs[14] = finte_linux_proc_syscall(p, regs[14], args, regs);
    if (p) {
        finte_process_signal_check(p, regs);
    }
}
