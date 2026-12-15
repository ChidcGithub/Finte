/* x86_64 process backend: private PML4 roots, NX/read-only user pages,
 * CR3 switching, ring-3 entry and trap-frame formats. Shared process code is
 * in src/core/process.c. */
#include "finte/finte.h"
#include "finte/process.h"
#include "hal_x86.h"

#define PTE_P      0x1ull
#define PTE_RW     0x2ull
#define PTE_US     0x4ull
#define PTE_PWT    (1ull << 3)
#define PTE_PCD    (1ull << 4)
#define PTE_PS     0x80ull
#define PTE_NX     (1ull << 63)
#define PTE_ADDR   0x000FFFFFFFFFF000ull

typedef struct x86_as {
    uint64_t *pml4;
    uint64_t *pdpt;
    uint64_t *user_pd;
    uint64_t *low_pd;     /* PDPT[0], 0..1 GiB */
    uint64_t *compat_pd[2]; /* PDPT[1..2], 1..3 GiB for 32-bit processes */
} x86_as_t;

static uint64_t g_kernel_pd[4][512] __attribute__((aligned(4096)));
static int g_kernel_pd_ready;
static uint64_t g_kernel_cr3;
static int g_nxe_ready[FINTE_MAX_CPUS];

extern void um_enter(uint64_t rip, uint64_t rsp, uint64_t flags)
    __attribute__((noreturn));
extern void um_enter_arg(uint64_t rip, uint64_t arg, uint64_t rsp,
                         uint64_t flags) __attribute__((noreturn));
extern void um_enter_compat(uint64_t rip, uint64_t rsp, uint64_t flags)
    __attribute__((noreturn));
extern void um_enter_frame(void *frame, uint64_t kstack_top)
    __attribute__((noreturn));

static uint64_t read_cr3(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}

static void write_cr3(uint64_t v)
{
    __asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory");
}

static uint64_t ptr_phys(const void *p)
{
    return (uint64_t)(uintptr_t)p;
}

static void ensure_nxe(void)
{
    uint32_t id = hal_cpu_self()->id;
    if (id >= FINTE_MAX_CPUS) {
        id = 0;
    }
    if (g_nxe_ready[id]) {
        return;
    }
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    lo |= 1u << 11; /* EFER.NXE */
    __asm__ volatile("wrmsr" : : "c"(0xC0000080u), "a"(lo), "d"(hi));
    g_nxe_ready[id] = 1;
}

static void kernel_pd_init(void)
{
    if (g_kernel_pd_ready) {
        return;
    }
    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t j = 0; j < 512; j++) {
            uint64_t addr = (uint64_t)i * 0x40000000ull +
                            (uint64_t)j * 0x200000ull;
            uint64_t flags = PTE_P | PTE_RW | PTE_PS;
            if (i == 3 && addr == 0xFEE00000ull) {
                flags |= PTE_PCD | PTE_PWT; /* LAPIC must not be WB */
            }
            g_kernel_pd[i][j] = addr | flags;
        }
    }
    g_kernel_pd_ready = 1;
}

static uint64_t *proc_pte(faddr_space_t *as, uint64_t va, int create)
{
    if (!as || !as->arch || va >= FPROC_USER_LIMIT) {
        return NULL;
    }
    x86_as_t *a = (x86_as_t *)as->arch;
    uint32_t pdi = (uint32_t)((va >> 21) & 0x1FFu);
    if (va < FPROC_USER_BASE) {
        /* 32-bit Linux personality layout: keep the kernel's 1 GiB identity
         * map visible for usable RAM, and overlay the ranges old binaries use
         * for text/data, a.out shared libraries (1-3 GiB) and the stack. */
        if (va >= 0x40000000ull && va < 0xC0000000ull) {
            uint32_t idx = (uint32_t)(va >> 30); /* 1 or 2 */
            uint64_t **slot = &a->compat_pd[idx - 1u];
            if (!*slot) {
                if (!create) {
                    return NULL;
                }
                *slot = (uint64_t *)finte_as_alloc_page(as);
                if (!*slot) {
                    return NULL;
                }
                finte_memcpy(*slot, g_kernel_pd[idx], 4096);
                a->pdpt[idx] = ptr_phys(*slot) | PTE_P | PTE_RW | PTE_US;
            }
            uint64_t *pd = *slot;
            uint64_t pde = pd[pdi];
            if (pde & PTE_PS) {
                if (!create) {
                    return NULL;
                }
                uint64_t *pt = (uint64_t *)finte_as_alloc_page(as);
                if (!pt) {
                    return NULL;
                }
                uint64_t base = pde & PTE_ADDR;
                uint64_t flags = pde & (PTE_P | PTE_RW | PTE_PWT | PTE_PCD |
                                       PTE_NX);
                for (uint32_t i = 0; i < 512; i++) {
                    pt[i] = (base + (uint64_t)i * 4096u) | flags;
                }
                pd[pdi] = ptr_phys(pt) | PTE_P | PTE_RW | PTE_US;
                pde = pd[pdi];
            }
            if ((pde & PTE_P) == 0) {
                if (!create) {
                    return NULL;
                }
                uint64_t *pt = (uint64_t *)finte_as_alloc_page(as);
                if (!pt) {
                    return NULL;
                }
                finte_memset(pt, 0, 4096);
                pd[pdi] = ptr_phys(pt) | PTE_P | PTE_RW | PTE_US;
                pde = pd[pdi];
            }
            uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR);
            return &pt[(va >> 12) & 0x1FFu];
        }
        if (va >= FPROC_COMPAT_USER_LIMIT) {
            return NULL;
        }
        if (!a->low_pd) {
            if (!create) {
                return NULL;
            }
            a->low_pd = (uint64_t *)finte_as_alloc_page(as);
            if (!a->low_pd) {
                return NULL;
            }
            finte_memcpy(a->low_pd, g_kernel_pd[0], 4096);
            a->pdpt[0] = ptr_phys(a->low_pd) | PTE_P | PTE_RW | PTE_US;
        }
        uint64_t pde = a->low_pd[pdi];
        if (pde & PTE_PS) {
            if (!create) {
                return NULL;
            }
            uint64_t *pt = (uint64_t *)finte_as_alloc_page(as);
            if (!pt) {
                return NULL;
            }
            uint64_t base = pde & PTE_ADDR;
            uint64_t flags = pde & (PTE_P | PTE_RW | PTE_PWT | PTE_PCD |
                                   PTE_NX);
            for (uint32_t i = 0; i < 512; i++) {
                pt[i] = (base + (uint64_t)i * 4096u) | flags;
            }
            a->low_pd[pdi] = ptr_phys(pt) | PTE_P | PTE_RW | PTE_US;
            pde = a->low_pd[pdi];
        }
        if ((pde & PTE_P) == 0) {
            if (!create) {
                return NULL;
            }
            uint64_t *pt = (uint64_t *)finte_as_alloc_page(as);
            if (!pt) {
                return NULL;
            }
            finte_memset(pt, 0, 4096);
            a->low_pd[pdi] = ptr_phys(pt) | PTE_P | PTE_RW | PTE_US;
            pde = a->low_pd[pdi];
        }
        uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR);
        return &pt[(va >> 12) & 0x1FFu];
    }
    uint64_t pde = a->user_pd[pdi];
    if ((pde & PTE_P) == 0) {
        if (!create) {
            return NULL;
        }
        uint64_t *pt = (uint64_t *)finte_as_alloc_page(as);
        if (!pt) {
            return NULL;
        }
        a->user_pd[pdi] = ptr_phys(pt) | PTE_P | PTE_RW | PTE_US;
        pde = a->user_pd[pdi];
    }
    uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR);
    return &pt[(va >> 12) & 0x1FFu];
}

static int x86_space_create(faddr_space_t *as)
{
    kernel_pd_init();
    ensure_nxe();
    x86_as_t *a = (x86_as_t *)hal_pages_alloc(4096);
    if (!a) {
        return -1;
    }
    finte_memset(a, 0, 4096);
    as->arch = a;
    a->pml4 = (uint64_t *)finte_as_alloc_page(as);
    a->pdpt = (uint64_t *)finte_as_alloc_page(as);
    a->user_pd = (uint64_t *)finte_as_alloc_page(as);
    if (!a->pml4 || !a->pdpt || !a->user_pd) {
        return -1;
    }
    a->pml4[0] = ptr_phys(a->pdpt) | PTE_P | PTE_RW | PTE_US;
    for (uint32_t i = 0; i < 4; i++) {
        a->pdpt[i] = ptr_phys(g_kernel_pd[i]) | PTE_P | PTE_RW;
    }
    a->pdpt[4] = ptr_phys(a->user_pd) | PTE_P | PTE_RW | PTE_US;
    as->root = ptr_phys(a->pml4);
    return 0;
}

static void x86_space_destroy(faddr_space_t *as)
{
    if (as && as->arch) {
        hal_pages_free(as->arch, 4096);
        as->arch = NULL;
    }
}

static uint32_t prot_from_pte(uint64_t pte)
{
    uint32_t prot = FPROC_PROT_READ;
    if (pte & PTE_RW) {
        prot |= FPROC_PROT_WRITE;
    }
    if ((pte & PTE_NX) == 0) {
        prot |= FPROC_PROT_EXEC;
    }
    return prot;
}

static int x86_space_clone(faddr_space_t *dst, faddr_space_t *src)
{
    if (!dst || !src || !dst->arch || !src->arch) {
        return -1;
    }
    x86_as_t *sa = (x86_as_t *)src->arch;
    for (uint32_t pdi = 0; pdi < 512; pdi++) {
        uint64_t pde = sa->user_pd[pdi];
        if ((pde & PTE_P) == 0) {
            continue;
        }
        uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR);
        for (uint32_t i = 0; i < 512; i++) {
            uint64_t pte = pt[i];
            if ((pte & (PTE_P | PTE_US)) != (PTE_P | PTE_US)) {
                continue;
            }
            uint64_t va = FPROC_USER_BASE +
                          (uint64_t)pdi * 0x200000ull +
                          (uint64_t)i * 4096ull;
            uint64_t pa = pte & PTE_ADDR;
            uint32_t pte_prot = prot_from_pte(pte);
            if (!finte_as_has_page(src, pa)) {
                /* Externally owned page (shared page or arena slice). */
                if (finte_as_map(dst, va, pa, pte_prot) != 0) {
                    return -1;
                }
                continue;
            }
            uint32_t prot = finte_cow_prot(pa);
            if (!prot) {
                prot = pte_prot;
            }
            uint32_t map_prot = prot & ~FPROC_PROT_WRITE;
            if (finte_cow_share(pa, prot) != 0) {
                return -1;
            }
            if (finte_as_share_page(dst, pa) != 0) {
                (void)finte_cow_put(pa);
                return -1;
            }
            if (finte_as_map(src, va, pa, map_prot) != 0 ||
                finte_as_map(dst, va, pa, map_prot) != 0) {
                return -1;
            }
        }
    }
    x86_as_t *da = (x86_as_t *)dst->arch;
    for (int pdidx = 0; pdidx < 3; pdidx++) {
        uint64_t *src_pd = pdidx == 0 ? sa->low_pd
                                      : sa->compat_pd[pdidx - 1];
        if (!src_pd) {
            continue;
        }
        uint64_t *dst_pd = (uint64_t *)finte_as_alloc_page(dst);
        if (!dst_pd) {
            return -1;
        }
        if (pdidx == 0) {
            da->low_pd = dst_pd;
        } else {
            da->compat_pd[pdidx - 1] = dst_pd;
        }
        finte_memcpy(dst_pd, src_pd, 4096);
        da->pdpt[pdidx] = ptr_phys(dst_pd) | PTE_P | PTE_RW | PTE_US;
        for (uint32_t pdi = 0; pdi < 512; pdi++) {
            uint64_t pde = src_pd[pdi];
            if ((pde & PTE_P) == 0 || (pde & PTE_PS)) {
                continue;
            }
            uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR);
            uint64_t *dpt = (uint64_t *)finte_as_alloc_page(dst);
            if (!dpt) {
                return -1;
            }
            finte_memset(dpt, 0, 4096);
            dst_pd[pdi] = ptr_phys(dpt) | PTE_P | PTE_RW | PTE_US;
            for (uint32_t i = 0; i < 512; i++) {
                uint64_t pte = pt[i];
                if ((pte & PTE_P) == 0) {
                    continue;
                }
                if ((pte & PTE_US) == 0) {
                    dpt[i] = pte;
                    continue;
                }
                uint64_t va = ((uint64_t)pdidx << 30) +
                              (uint64_t)pdi * 0x200000ull +
                              (uint64_t)i * 4096ull;
                uint64_t pa = pte & PTE_ADDR;
                uint32_t pte_prot = prot_from_pte(pte);
                if (!finte_as_has_page(src, pa)) {
                    if (finte_as_map(dst, va, pa, pte_prot) != 0) {
                        return -1;
                    }
                    continue;
                }
                uint32_t prot = finte_cow_prot(pa);
                if (!prot) {
                    prot = pte_prot;
                }
                uint32_t map_prot = prot & ~FPROC_PROT_WRITE;
                if (finte_cow_share(pa, prot) != 0 ||
                    finte_as_share_page(dst, pa) != 0) {
                    return -1;
                }
                if (finte_as_map(src, va, pa, map_prot) != 0 ||
                    finte_as_map(dst, va, pa, map_prot) != 0) {
                    return -1;
                }
            }
        }
    }
    return 0;
}

static int x86_map_page(faddr_space_t *as, uint64_t va, uint64_t pa,
                        uint32_t prot)
{
    uint64_t *pte = proc_pte(as, va & ~0xFFFull, 1);
    if (!pte) {
        return FINTE_ERR_NOMEM;
    }
    uint64_t flags = PTE_P | PTE_US;
    if (prot & FPROC_PROT_WRITE) {
        flags |= PTE_RW;
    }
    if (!(prot & FPROC_PROT_EXEC)) {
        flags |= PTE_NX;
    }
    *pte = (pa & PTE_ADDR) | flags;
    return 0;
}

static int x86_unmap_page(faddr_space_t *as, uint64_t va, uint64_t *pa)
{
    uint64_t *pte = proc_pte(as, va & ~0xFFFull, 0);
    if (!pte || (*pte & PTE_P) == 0) {
        return -1;
    }
    if (pa) {
        *pa = *pte & PTE_ADDR;
    }
    *pte = 0;
    __asm__ volatile("invlpg (%0)" : : "r"(va & ~0xFFFull) : "memory");
    return 0;
}

static uint64_t x86_translate(faddr_space_t *as, uint64_t va, int write)
{
    uint64_t *pte = proc_pte(as, va & ~0xFFFull, 0);
    if (!pte || (*pte & (PTE_P | PTE_US)) != (PTE_P | PTE_US)) {
        return 0;
    }
    if (write && (*pte & PTE_RW) == 0) {
        return 0;
    }
    return (*pte & PTE_ADDR) | (va & 0xFFFull);
}

static uint32_t x86_prot(faddr_space_t *as, uint64_t va)
{
    uint64_t *pte = proc_pte(as, va & ~0xFFFull, 0);
    if (!pte || (*pte & (PTE_P | PTE_US)) != (PTE_P | PTE_US)) {
        return 0;
    }
    uint32_t prot = FPROC_PROT_READ;
    if (*pte & PTE_RW) {
        prot |= FPROC_PROT_WRITE;
    }
    if ((*pte & PTE_NX) == 0) {
        prot |= FPROC_PROT_EXEC;
    }
    return prot;
}

static uint64_t x86_root(faddr_space_t *as)
{
    return as ? as->root : 0;
}

static void x86_switch_root(faddr_space_t *as)
{
    ensure_nxe();
    if (as) {
        write_cr3(as->root);
    }
}

static uint64_t x86_kernel_root(void)
{
    if (g_kernel_cr3 == 0) {
        g_kernel_cr3 = read_cr3();
    }
    return g_kernel_cr3;
}

static void x86_flush_space(faddr_space_t *as)
{
    (void)as;
    write_cr3(read_cr3());
}

static void x86_enter_user(uint64_t entry, uint64_t usp, uint64_t kstack_top)
    __attribute__((noreturn));
static void x86_enter_user(uint64_t entry, uint64_t usp, uint64_t kstack_top)
{
    ensure_nxe();
    usermode_prepare_cpu(hal_cpu_self()->id);
    hal_user_bind_stack((void *)(uintptr_t)kstack_top);
    fflow_t *f = finte_flow_current();
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    if (p && p->abi32) {
        um_enter_compat(entry & 0xFFFFFFFFu, usp & 0xFFFFFFFFu, 0x202u);
    }
    um_enter(entry, usp, 0x202u);
}

static void x86_enter_user_arg(uint64_t entry, uint64_t arg, uint64_t usp,
                               uint64_t kstack_top)
    __attribute__((noreturn));
static void x86_enter_user_arg(uint64_t entry, uint64_t arg, uint64_t usp,
                               uint64_t kstack_top)
{
    ensure_nxe();
    usermode_prepare_cpu(hal_cpu_self()->id);
    hal_user_bind_stack((void *)(uintptr_t)kstack_top);
    um_enter_arg(entry, arg, usp - 8u, 0x202u);
}

static void x86_exec_frame(void *frame, uint64_t entry, uint64_t sp)
{
    uint64_t *regs = (uint64_t *)frame;
    regs[14] = 0;  /* RAX */
    regs[15] = entry;
    regs[18] = sp;
}

static uint32_t x86_frame_size(void)
{
    return 160;
}

static void x86_fork_frame(void *dst, const void *src)
{
    finte_memcpy(dst, src, 160);
    ((uint64_t *)dst)[14] = 0; /* child returns 0 from fork (RAX slot) */
}

static int x86_signal_setup(faddr_space_t *as, void *frame, uint64_t handler,
                            uint64_t restorer, uint32_t sig)
{
    uint64_t *regs = (uint64_t *)frame;
    uint64_t *iret = (uint64_t *)((uint8_t *)frame + 120);
    regs[9] = sig;      /* RDI */
    iret[0] = handler;  /* RIP */
    uint64_t sp = iret[3] - 8u;
    uint64_t pa = finte_as_translate(as, sp, 1);
    if (!pa) {
        if (finte_as_cow_fault(as, sp, 1) != 0) {
            return -1;
        }
        pa = finte_as_translate(as, sp, 1);
    }
    if (!pa) {
        return -1;
    }
    *(uint64_t *)(uintptr_t)pa = restorer;
    iret[3] = sp;
    return 0;
}

#define X86_SA_SIGINFO  0x00000004u
#define X86_SA_ONSTACK  0x08000000u
#define X86_SA_NODEFER  0x40000000u
#define X86_SIGFRAME_BYTES (8u + 128u + 1024u)

static int x86_stack_write(faddr_space_t *as, uint64_t va, const void *src,
                           size_t len)
{
    const uint8_t *p = (const uint8_t *)src;
    while (len) {
        uint64_t page = va & ~0xFFFull;
        size_t off = (size_t)(va - page);
        size_t chunk = 4096u - off;
        if (chunk > len) {
            chunk = len;
        }
        uint64_t pa = finte_as_translate(as, page, 1);
        if (!pa) {
            if (finte_as_cow_fault(as, page, 1) != 0) {
                return -1;
            }
            pa = finte_as_translate(as, page, 1);
        }
        if (!pa) {
            return -1;
        }
        finte_memcpy((void *)(uintptr_t)(pa + off), p, chunk);
        p += chunk;
        va += chunk;
        len -= chunk;
    }
    return 0;
}

static int x86_signal_setup_linux(fproc_t *p, fthread_t *t, void *frame,
                                  uint64_t handler, uint64_t restorer,
                                  uint32_t sig, uint32_t flags, uint64_t mask)
{
    if (!p || !t || !p->space || sig >= FPROC_MAX_SIGNALS) {
        return -1;
    }
    faddr_space_t *as = p->space;
    uint64_t *regs = (uint64_t *)frame;
    uint64_t base = regs[17];
    int on_alt = 0;
    if ((flags & X86_SA_ONSTACK) && t->altstack_size >= 2048 &&
        !t->altstack_active && t->altstack_sp) {
        base = t->altstack_sp + t->altstack_size;
        on_alt = 1;
    }
    if (base < X86_SIGFRAME_BYTES + 64u) {
        return -1;
    }
    uint64_t sp = (base - X86_SIGFRAME_BYTES) & ~0xFULL;
    sp -= 8u;
    uint64_t si = sp + 8u;
    uint64_t uc = si + 128u;
    uint8_t info[128];
    uint8_t context[1024];
    finte_memset(info, 0, sizeof(info));
    finte_memset(context, 0, sizeof(context));
    finte_memcpy(info, &sig, sizeof(sig)); /* si_signo, si_code = SI_USER */
    if (x86_stack_write(as, sp, &restorer, sizeof(restorer)) != 0 ||
        x86_stack_write(as, si, info, sizeof(info)) != 0 ||
        x86_stack_write(as, uc, context, sizeof(context)) != 0) {
        return -1;
    }
    uint32_t old_mask = t->sig_blocked;
    t->sig_saved_mask = old_mask;
    if (!(flags & X86_SA_NODEFER)) {
        t->sig_blocked |= 1u << sig;
    }
    t->sig_blocked |= (uint32_t)mask;
    if (on_alt) {
        t->altstack_active = 1;
    }
    regs[9] = sig;
    if (flags & X86_SA_SIGINFO) {
        regs[10] = si;   /* RSI -> siginfo_t */
        regs[11] = uc;   /* RDX -> ucontext_t */
    } else {
        regs[10] = 0;
        regs[11] = 0;
    }
    regs[15] = handler;
    regs[17] = sp;
    return 0;
}

static uint64_t x86_signal_restore(void *frame, const void *saved)
{
    uint64_t ret = ((const uint64_t *)saved)[14];
    finte_memcpy(frame, saved, 160);
    return ret;
}

static const fproc_arch_ops_t g_x86_ops = {
    .elf_machine = 62,
    .name = "x86_64",
    .space_create = x86_space_create,
    .space_destroy = x86_space_destroy,
    .space_clone = x86_space_clone,
    .map_page = x86_map_page,
    .unmap_page = x86_unmap_page,
    .translate = x86_translate,
    .prot = x86_prot,
    .root = x86_root,
    .switch_root = x86_switch_root,
    .kernel_root = x86_kernel_root,
    .flush_space = x86_flush_space,
    .enter_user = x86_enter_user,
    .enter_user_arg = x86_enter_user_arg,
    .enter_frame = um_enter_frame,
    .exec_frame = x86_exec_frame,
    .prepare = usermode_prepare,
    .frame_size = x86_frame_size,
    .fork_frame = x86_fork_frame,
    .signal_setup = x86_signal_setup,
    .signal_setup_linux = x86_signal_setup_linux,
    .signal_restore = x86_signal_restore,
};

const fproc_arch_ops_t *fproc_arch(void)
{
    ensure_nxe();
    (void)x86_kernel_root();
    return &g_x86_ops;
}
