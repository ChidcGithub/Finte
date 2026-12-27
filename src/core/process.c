/* Shared user-process core for x86_64 and arm64.
 *
 * The architecture layer owns page tables, root switching, trap frames and
 * EL0/ring-3 entry. This file owns address-space refcounting, ELF loading,
 * user-copy, the native syscall ABI, file descriptors, mmap, process lifetime
 * and the user demos. */
#include "finte/finte.h"
#include "finte/initrd.h"
#include "finte/process.h"
#include "finte/compat_linux.h"
#include "finte/compat_runtime.h"
#include "finte/account.h"
#include "finte/net.h"
#include "finte/service.h"
#include "finte/verb.h"

typedef struct __attribute__((packed)) elf64_ehdr {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
} elf64_ehdr_t;

typedef struct __attribute__((packed)) elf64_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
} elf64_phdr_t;

#define AS_BYTES ((sizeof(faddr_space_t) + 4095u) & ~(size_t)4095u)
#define PROC_BYTES ((sizeof(fproc_t) + 4095u) & ~(size_t)4095u)

#define DEMO_SHM_MAGIC 0xF17E5EED12345678ull
#define DEMO_IPC_FLAG    (1u << 0)
#define DEMO_ISO_FLAG    (1u << 1)
#define DEMO_SHM_FLAG    (1u << 2)
#define DEMO_TIME_FLAG   (1u << 3)
#define DEMO_PREEMPT_FLAG (1u << 4)
#define DEMO_ARENA_FLAG  (1u << 5)
#define DEMO_ARENA_DENY_FLAG (1u << 6)

typedef struct demo_shm {
    volatile uint64_t magic;
    volatile uint64_t heartbeat;
    volatile uint64_t flags;
    volatile uint64_t secret_addr;
    volatile uint64_t secret_value;
    volatile uint64_t elapsed_ns;
    volatile uint64_t spin_count;
    volatile uint64_t reserved;
} demo_shm_t;

static fproc_t *g_procs[FPROC_MAX_PROCS];
static fproc_t *g_orphans;
static uint32_t g_next_pid = 1;
static uint32_t g_live_spaces;
static volatile int g_proc_lock;

static void proc_maps_release(fproc_t *p);
static void proc_fds_release(fproc_t *p);

/* Copy-on-write registry: physical page -> (spaces mapping it, original
 * protection). Pages are shared read-only on clone; the first write makes a
 * private copy (or upgrades the last owner in place). */
#define FPROC_COW_MAX 4096

typedef struct fcow {
    uint64_t pa;
    uint32_t refs;
    uint32_t prot;
} fcow_t;

static fcow_t g_cow[FPROC_COW_MAX];
static volatile int g_cow_lock;

static uint64_t cow_lock(void)
{
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&g_cow_lock);
    return flags;
}

static void cow_unlock(uint64_t flags)
{
    hal_spin_unlock(&g_cow_lock);
    hal_irq_restore(flags);
}

static fcow_t *cow_find(uint64_t pa)
{
    for (uint32_t i = 0; i < FPROC_COW_MAX; i++) {
        if (g_cow[i].prot && g_cow[i].pa == pa) {
            return &g_cow[i];
        }
    }
    return NULL;
}

uint32_t finte_cow_prot(uint64_t pa)
{
    uint64_t flags = cow_lock();
    fcow_t *e = cow_find(pa);
    uint32_t prot = e ? e->prot : 0;
    cow_unlock(flags);
    return prot;
}

int finte_cow_share(uint64_t pa, uint32_t prot)
{
    uint64_t flags = cow_lock();
    fcow_t *e = cow_find(pa);
    if (e) {
        e->refs++;
        cow_unlock(flags);
        return 0;
    }
    for (uint32_t i = 0; i < FPROC_COW_MAX; i++) {
        if (g_cow[i].prot == 0) {
            g_cow[i].pa = pa;
            g_cow[i].refs = 2; /* source space + clone */
            g_cow[i].prot = prot;
            cow_unlock(flags);
            return 0;
        }
    }
    cow_unlock(flags);
    return -1;
}

/* Drop one mapping reference. Returns 1 when the caller should free the
 * page, 0 while another space still maps it. */
int finte_cow_put(uint64_t pa)
{
    uint64_t flags = cow_lock();
    fcow_t *e = cow_find(pa);
    if (!e) {
        cow_unlock(flags);
        return 1;
    }
    if (e->refs > 1) {
        e->refs--;
        cow_unlock(flags);
        return 0;
    }
    finte_memset(e, 0, sizeof(*e));
    cow_unlock(flags);
    return 1;
}

int finte_as_has_page(faddr_space_t *as, uint64_t pa)
{
    if (!as) {
        return 0;
    }
    for (uint32_t i = 0; i < as->page_count; i++) {
        if (as->pages[i] == pa) {
            return 1;
        }
    }
    return 0;
}

int finte_as_share_page(faddr_space_t *as, uint64_t pa)
{
    if (!as || as->page_count >= FPROC_MAX_PAGES) {
        return -1;
    }
    if (finte_as_has_page(as, pa)) {
        return 0;
    }
    as->pages[as->page_count++] = pa;
    return 0;
}

int finte_as_forget_page(faddr_space_t *as, uint64_t pa)
{
    if (!as) {
        return -1;
    }
    for (uint32_t i = 0; i < as->page_count; i++) {
        if (as->pages[i] == pa) {
            as->pages[i] = as->pages[as->page_count - 1u];
            as->page_count--;
            return 0;
        }
    }
    return -1;
}

/* Resolve a write fault on a COW page. Returns 0 when the instruction can be
 * retried, -1 when the fault is not a COW write and must kill the process. */
int finte_as_cow_fault(faddr_space_t *as, uint64_t va, int write)
{
    if (!as || !write) {
        return -1;
    }
    uint64_t page = va & ~0xFFFull;
    uint64_t pa = finte_as_translate(as, page, 0);
    if (!pa) {
        return -1;
    }
    uint32_t prot = finte_cow_prot(pa);
    if (!prot || !(prot & FPROC_PROT_WRITE)) {
        return -1;
    }

    uint64_t flags = cow_lock();
    fcow_t *e = cow_find(pa);
    if (!e) {
        cow_unlock(flags);
        return -1;
    }
    uint32_t refs = e->refs;
    if (refs == 1) {
        /* Last mapping: upgrade the existing page in place. */
        finte_memset(e, 0, sizeof(*e));
        cow_unlock(flags);
        if (finte_as_map(as, page, pa, prot) != 0) {
            return -1;
        }
        finte_as_flush(as);
        return 0;
    }
    cow_unlock(flags);

    void *fresh = finte_as_alloc_page(as);
    if (!fresh) {
        return -1;
    }
    finte_memcpy(fresh, (const void *)(uintptr_t)pa, 4096);
    if (finte_as_map(as, page, (uint64_t)(uintptr_t)fresh, prot) != 0) {
        finte_as_free_page(as, fresh);
        return -1;
    }
    finte_as_forget_page(as, pa);
    if (finte_cow_put(pa)) {
        hal_pages_free((void *)(uintptr_t)pa, 4096);
    }
    finte_as_flush(as);
    return 0;
}
static faddr_space_t g_kernel_space;
static int g_kernel_space_ready;
static void proc_begin(void);

static int proc_flow_live(const fflow_t *f)
{
    return f && f->state != FINTE_FLOW_DEAD && f->state != FINTE_FLOW_FREE &&
           f->state != FINTE_FLOW_CREATED;
}

static void proc_abort_children(fproc_t *p)
{
    for (fproc_t *c = p ? p->children : NULL; c; c = c->next_sibling) {
        if (proc_flow_live(c->flow)) {
            finte_proc_abort(c);
        }
    }
}

static int proc_live_children(fproc_t *p)
{
    for (fproc_t *c = p ? p->children : NULL; c; c = c->next_sibling) {
        if (proc_flow_live(c->flow)) {
            return 1;
        }
    }
    return 0;
}

static uint64_t proc_lock(void)
{
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&g_proc_lock);
    return flags;
}

static void proc_unlock(uint64_t flags)
{
    hal_spin_unlock(&g_proc_lock);
    hal_irq_restore(flags);
}

static int proc_grant_namespace_view(fproc_t *p, const char *name,
                                     const char *root, uint32_t rights);

/* Return true when the process has a pending signal or termination/stop
 * request that should interrupt a blocking helper syscall. SIGCHLD is not
 * treated as an interrupt. */
static int proc_wait_interrupted(fproc_t *p)
{
    if (!p) {
        return 0;
    }
    if (p->killed || p->stopped) {
        return 1;
    }
    for (uint32_t sig = 1; sig < FPROC_MAX_SIGNALS; sig++) {
        if (sig != FPROC_SIGCHLD && p->sigs[sig].pending) {
            return 1;
        }
    }
    return 0;
}

/* Linux SA_RESTART handlers keep wait4 blocked until a child event arrives;
 * the pending handler runs on syscall return before userland observes the
 * wait result. Non-restartable/default signals still interrupt the wait. */
static int proc_wait_restartable(const fproc_t *p)
{
    if (!p || !p->flow || p->flow->persona != FINTE_PERSONA_LINUX ||
        p->killed || p->stopped) {
        return 0;
    }
    int pending = 0;
    for (uint32_t sig = 1; sig < FPROC_MAX_SIGNALS; sig++) {
        if (sig == FPROC_SIGCHLD || !p->sigs[sig].pending) {
            continue;
        }
        pending = 1;
        if (!p->sigs[sig].handler ||
            (p->sigs[sig].flags & 0x10000000u) == 0) {
            return 0;
        }
    }
    return pending;
}

/* Per-Thread capability tables are inherited by fork/clone from the creator
 * Thread (same handles, slots, rights/flags and restriction masks). */
static int proc_clone_thread_caps(fthread_t *dst, const fthread_t *src)
{
    if (!dst || !src) {
        return -1;
    }
    if (finte_cap_copy_thread(dst, src) != 0) {
        return -1;
    }
    dst->cap_slots = src->cap_slots;
    dst->cap_rights = src->cap_rights;
    dst->fs_bound = src->fs_bound;
    dst->fs_req_cap = src->fs_req_cap;
    dst->fs_rep_cap = src->fs_rep_cap;
    return 0;
}

/* The kernel/shell launcher grants a namespace view capability to a new
 * process. Path helpers (open/stat/exec) only work while a namespace cap
 * with the required rights is installed; fork/exec inherit it. */
static int proc_grant_namespace_view(fproc_t *p, const char *name,
                                     const char *root, uint32_t rights)
{
    if (!p || !p->flow) {
        return -1;
    }
    fhandle_t ns = finte_namespace_create_at(name, root);
    if (!finte_handle_valid(ns)) {
        return -1;
    }
    int slot = finte_cap_install(p->flow, ns, rights);
    if (slot < 0) {
        finte_node_unref(ns);
        return -1;
    }
    return 0;
}

static int proc_grant_namespace(fproc_t *p)
{
    return proc_grant_namespace_view(p, "root", "/",
                                     FINTE_R_READ | FINTE_R_WRITE);
}

static int proc_grant_console(fproc_t *p, uint32_t rights)
{
    if (!p || !p->flow) {
        return -1;
    }
    fhandle_t con = finte_console_create("stdio");
    if (!finte_handle_valid(con)) {
        return -1;
    }
    int slot = finte_cap_install(p->flow, con, rights);
    if (slot < 0) {
        finte_node_unref(con);
        return -1;
    }
    p->console_required = 1;
    return 0;
}

static int proc_console_allowed(fproc_t *p, uint32_t need)
{
    if (!p || !p->flow) {
        return !p || !p->console_required;
    }
    if (!p->console_required) {
        return 1;
    }
    fthread_t *t = finte_cap_target_thread(p->flow);
    if (!t) {
        return 0;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        fcap_t *c = &t->caps[i];
        if (!finte_handle_valid(c->handle) ||
            ((c->rights & t->cap_rights) & need) != need) {
            continue;
        }
        fnode_t *n = finte_node_get(c->handle);
        if (n && n->type == FINTE_NODE_CONSOLE) {
            return 1;
        }
    }
    return 0;
}

static void kernel_space_init(void)
{
    if (g_kernel_space_ready) {
        return;
    }
    const fproc_arch_ops_t *ops = fproc_arch();
    finte_memset(&g_kernel_space, 0, sizeof(g_kernel_space));
    g_kernel_space.ops = ops;
    g_kernel_space.root = ops->kernel_root();
    g_kernel_space.kernel_root = g_kernel_space.root;
    g_kernel_space_ready = 1;
}

uint32_t finte_as_live_spaces(void)
{
    return g_live_spaces;
}

faddr_space_t *finte_as_create(void)
{
    const fproc_arch_ops_t *ops = fproc_arch();
    if (!ops) {
        return NULL;
    }
    faddr_space_t *as = (faddr_space_t *)hal_pages_alloc(AS_BYTES);
    if (!as) {
        return NULL;
    }
    finte_memset(as, 0, sizeof(*as));
    as->refs = 1;
    as->ops = ops;
    if (ops->space_create(as) != 0) {
        if (ops->space_destroy) {
            ops->space_destroy(as);
        }
        for (uint32_t i = 0; i < as->page_count; i++) {
            hal_pages_free((void *)(uintptr_t)as->pages[i], 4096);
        }
        hal_pages_free(as, AS_BYTES);
        return NULL;
    }
    as->kernel_root = ops->kernel_root();
    __atomic_add_fetch(&g_live_spaces, 1, __ATOMIC_RELAXED);
    return as;
}

faddr_space_t *finte_as_clone(faddr_space_t *src)
{
    if (!src || !src->ops) {
        return NULL;
    }
    faddr_space_t *dst = (faddr_space_t *)hal_pages_alloc(AS_BYTES);
    if (!dst) {
        return NULL;
    }
    finte_memset(dst, 0, sizeof(*dst));
    dst->refs = 1;
    dst->ops = src->ops;
    dst->allow_rwx = src->allow_rwx;
    if (src->ops->space_create(dst) != 0) {
        if (dst->ops->space_destroy) {
            dst->ops->space_destroy(dst);
        }
        hal_pages_free(dst, AS_BYTES);
        return NULL;
    }
    __atomic_add_fetch(&g_live_spaces, 1, __ATOMIC_RELAXED);
    if (src->ops->space_clone(dst, src) != 0) {
        finte_as_unref(dst);
        return NULL;
    }
    dst->kernel_root = src->kernel_root;
    /* The clone made the source's writable pages read-only. */
    finte_as_flush(src);
    return dst;
}

faddr_space_t *finte_as_ref(faddr_space_t *as)
{
    if (as) {
        __atomic_add_fetch(&as->refs, 1, __ATOMIC_RELAXED);
    }
    return as;
}

void finte_as_unref(faddr_space_t *as)
{
    if (!as) {
        return;
    }
    if (__atomic_sub_fetch(&as->refs, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    if (as->ops) {
        if (as->ops->flush_space) {
            as->ops->flush_space(as);
        }
        if (as->ops->space_destroy) {
            as->ops->space_destroy(as);
        }
    }
    for (uint32_t i = 0; i < as->page_count; i++) {
        uint64_t pa = as->pages[i];
        if (finte_cow_put(pa)) {
            hal_pages_free((void *)(uintptr_t)pa, 4096);
        }
    }
    as->page_count = 0;
    __atomic_sub_fetch(&g_live_spaces, 1, __ATOMIC_RELAXED);
    hal_pages_free(as, AS_BYTES);
}

void *finte_as_alloc_page(faddr_space_t *as)
{
    if (!as || as->page_count >= FPROC_MAX_PAGES) {
        return NULL;
    }
    void *page = hal_pages_alloc(4096);
    if (!page) {
        return NULL;
    }
    finte_memset(page, 0, 4096);
    as->pages[as->page_count++] = (uint64_t)(uintptr_t)page;
    return page;
}

void finte_as_free_page(faddr_space_t *as, void *page)
{
    if (!as || !page) {
        return;
    }
    uint64_t pa = (uint64_t)(uintptr_t)page;
    for (uint32_t i = 0; i < as->page_count; i++) {
        if (as->pages[i] == pa) {
            as->pages[i] = as->pages[as->page_count - 1u];
            as->page_count--;
            if (finte_cow_put(pa)) {
                hal_pages_free(page, 4096);
            }
            return;
        }
    }
}

int finte_as_map(faddr_space_t *as, uint64_t va, uint64_t pa, uint32_t prot)
{
    if (!as || !as->ops || !as->ops->map_page) {
        return FINTE_ERR_STATE;
    }
    /* Native and ELF address spaces are W^X. Only the historical a.out
     * compatibility loader opts an address space into RWX segments. */
    if ((prot & (FPROC_PROT_WRITE | FPROC_PROT_EXEC)) ==
            (FPROC_PROT_WRITE | FPROC_PROT_EXEC) && !as->allow_rwx) {
        return FINTE_ERR_PERM;
    }
    return as->ops->map_page(as, va, pa, prot);
}

int finte_as_unmap(faddr_space_t *as, uint64_t va, uint64_t *pa)
{
    if (!as || !as->ops || !as->ops->unmap_page) {
        return FINTE_ERR_STATE;
    }
    return as->ops->unmap_page(as, va, pa);
}

uint64_t finte_as_translate(faddr_space_t *as, uint64_t va, int write)
{
    if (!as || !as->ops || !as->ops->translate) {
        return 0;
    }
    return as->ops->translate(as, va, write);
}

uint32_t finte_as_prot(faddr_space_t *as, uint64_t va)
{
    if (!as || !as->ops || !as->ops->prot) {
        return 0;
    }
    return as->ops->prot(as, va);
}

int finte_as_user_ok(faddr_space_t *as, uint64_t va, uint64_t len, int write)
{
    if (len == 0) {
        return 1;
    }
    if (va + len < va || !as) {
        return 0;
    }
    if (va < FPROC_USER_BASE || va + len > FPROC_USER_LIMIT) {
        return 0;
    }
    for (uint64_t page = va & ~0xFFFull; page < va + len; page += 4096u) {
        uint64_t pa = finte_as_translate(as, page, write);
        if (pa) {
            continue;
        }
        if (write) {
            /* A present read-only COW page can be made writable on copy. */
            uint64_t rpa = finte_as_translate(as, page, 0);
            if (rpa && (finte_cow_prot(rpa) & FPROC_PROT_WRITE)) {
                continue;
            }
        }
        return 0;
    }
    return 1;
}

uint64_t finte_as_root(faddr_space_t *as)
{
    return as ? as->root : 0;
}

void finte_as_switch(faddr_space_t *as)
{
    if (!as) {
        finte_as_switch_kernel();
        return;
    }
    if (as->ops && as->ops->switch_root) {
        as->ops->switch_root(as);
    }
}

void finte_as_switch_kernel(void)
{
    kernel_space_init();
    if (g_kernel_space.ops && g_kernel_space.ops->switch_root) {
        g_kernel_space.ops->switch_root(&g_kernel_space);
    }
}

void finte_as_flush(faddr_space_t *as)
{
    if (as && as->ops && as->ops->flush_space) {
        as->ops->flush_space(as);
    }
}

static fproc_t *proc_alloc(void)
{
    fproc_t *p = (fproc_t *)hal_pages_alloc(PROC_BYTES);
    if (p) {
        finte_memset(p, 0, PROC_BYTES);
    }
    return p;
}

static void proc_table_add(fproc_t *p)
{
    uint64_t flags = proc_lock();
    for (uint32_t i = 0; i < FPROC_MAX_PROCS; i++) {
        if (!g_procs[i]) {
            g_procs[i] = p;
            break;
        }
    }
    proc_unlock(flags);
}

static void proc_table_remove(fproc_t *p)
{
    uint64_t flags = proc_lock();
    for (uint32_t i = 0; i < FPROC_MAX_PROCS; i++) {
        if (g_procs[i] == p) {
            g_procs[i] = NULL;
            break;
        }
    }
    proc_unlock(flags);
}

fproc_t *finte_proc_find(uint32_t pid)
{
    uint64_t flags = proc_lock();
    fproc_t *found = NULL;
    for (uint32_t i = 0; i < FPROC_MAX_PROCS; i++) {
        if (g_procs[i] && g_procs[i]->pid == pid) {
            found = g_procs[i];
            break;
        }
    }
    proc_unlock(flags);
    return found;
}

static int proc_pgid_exists(uint32_t pgid)
{
    uint64_t flags = proc_lock();
    int found = 0;
    for (uint32_t i = 0; i < FPROC_MAX_PROCS; i++) {
        if (g_procs[i] && g_procs[i]->pgid == pgid) {
            found = 1;
            break;
        }
    }
    proc_unlock(flags);
    return found;
}

static int proc_collect_pgid(uint32_t pgid, fproc_t **out, uint32_t max)
{
    uint64_t flags = proc_lock();
    uint32_t n = 0;
    for (uint32_t i = 0; i < FPROC_MAX_PROCS && n < max; i++) {
        if (g_procs[i] && g_procs[i]->pgid == pgid) {
            out[n++] = g_procs[i];
        }
    }
    proc_unlock(flags);
    return (int)n;
}

static uint32_t proc_alloc_pid(void)
{
    for (uint32_t tries = 0; tries < 0x10000u; tries++) {
        uint32_t pid = g_next_pid++;
        if (g_next_pid == 0) {
            g_next_pid = 1;
        }
        if (pid != 0 && !finte_proc_find(pid)) {
            return pid;
        }
    }
    return 0;
}

static int proc_read_elf_image(const char *name, const uint8_t **image,
                               uint32_t *size, void **owned,
                               size_t *owned_bytes);
static int proc_read_elf_image_for_flow(fflow_t *flow, const char *name,
                                        const uint8_t **image,
                                        uint32_t *size, void **owned,
                                        size_t *owned_bytes);

static int proc_load_elf(faddr_space_t *as, fflow_t *flow, const char *name,
                         uint64_t *entry)
{
    if (!as || !name || !*name || !entry) {
        return FINTE_ERR_INVAL;
    }
    const uint8_t *image = NULL;
    uint32_t size = 0;
    void *owned = NULL;
    size_t owned_bytes = 0;
    int rc = proc_read_elf_image_for_flow(flow, name, &image, &size, &owned,
                                          &owned_bytes);
    if (rc != 0) {
        return rc;
    }
    rc = FINTE_ERR_TYPE;
    if (size < sizeof(elf64_ehdr_t) || image[0] != 0x7F ||
        image[1] != 'E' || image[2] != 'L' || image[3] != 'F' ||
        image[4] != 2 || image[5] != 1) {
        goto out;
    }
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)image;
    if (eh->machine != as->ops->elf_machine || eh->type != 2 ||
        eh->phentsize < sizeof(elf64_phdr_t) || eh->phnum == 0) {
        goto out;
    }
    uint64_t code_limit = FPROC_STACK_LIMIT;
    int entry_in_text = 0;
    /* Validate every segment before mapping any of them. */
    for (uint16_t i = 0; i < eh->phnum; i++) {
        uint64_t off = eh->phoff + (uint64_t)i * eh->phentsize;
        if (off > size || size - off < sizeof(elf64_phdr_t)) {
            rc = FINTE_ERR_IO;
            goto out;
        }
        const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + off);
        if (ph->type != 1 || ph->memsz == 0) {
            continue;
        }
        if ((ph->flags & (2u | 1u)) == (2u | 1u)) {
            rc = FINTE_ERR_PERM; /* native images must be W^X */
            goto out;
        }
        if (ph->filesz > ph->memsz || ph->vaddr < FPROC_USER_BASE ||
            ph->vaddr >= code_limit || ph->memsz > code_limit - ph->vaddr ||
            ph->offset > size || ph->filesz > size - ph->offset) {
            rc = FINTE_ERR_RANGE;
            goto out;
        }
        if ((ph->flags & 1u) && eh->entry >= ph->vaddr &&
            eh->entry - ph->vaddr < ph->memsz) {
            entry_in_text = 1;
        }
    }
    if (!entry_in_text) {
        rc = FINTE_ERR_RANGE;
        goto out;
    }
    for (uint16_t i = 0; i < eh->phnum; i++) {
        uint64_t off = eh->phoff + (uint64_t)i * eh->phentsize;
        const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + off);
        if (ph->type != 1 || ph->memsz == 0) {
            continue;
        }
        uint32_t prot = FPROC_PROT_READ;
        if (ph->flags & 2u) {
            prot |= FPROC_PROT_WRITE;
        }
        if (ph->flags & 1u) {
            prot |= FPROC_PROT_EXEC;
        }
        uint64_t done = 0;
        while (done < ph->memsz) {
            uint64_t va = ph->vaddr + done;
            uint64_t page = va & ~0xFFFull;
            uint64_t pa = finte_as_translate(as, page, 0);
            if (pa == 0) {
                void *fresh = finte_as_alloc_page(as);
                if (!fresh) {
                    rc = FINTE_ERR_NOMEM;
                    goto out;
                }
                pa = (uint64_t)(uintptr_t)fresh;
                if (finte_as_map(as, page, pa, prot) != 0) {
                    finte_as_free_page(as, fresh);
                    rc = FINTE_ERR_NOMEM;
                    goto out;
                }
            }
            uint64_t page_off = va - page;
            uint64_t chunk = 4096u - page_off;
            if (chunk > ph->memsz - done) {
                chunk = ph->memsz - done;
            }
            uint8_t *dst = (uint8_t *)(uintptr_t)(pa + page_off);
            for (uint64_t j = 0; j < chunk; j++) {
                uint64_t src = done + j;
                dst[j] = src < ph->filesz ? image[ph->offset + src] : 0;
            }
            done += chunk;
        }
    }
    *entry = eh->entry;
    rc = 0;
out:
    if (owned) {
        hal_pages_free(owned, owned_bytes);
    }
    return rc;
}

#if defined(FINTE_ARCH_X86_64)
/* Load a Linux-static ELF. ET_DYN images are placed at the bottom of the
 * private user window (position-independent static-pie binaries relocate
 * themselves); ET_EXEC images must already be linked inside that window. */
typedef struct linux_elf_load {
    uint64_t entry;
    uint64_t phdr;
    uint64_t base;
    uint16_t phentsize;
    uint16_t phnum;
} linux_elf_load_t;

static int proc_load_elf_bytes(faddr_space_t *as, const uint8_t *image,
                               uint32_t size, uint64_t base_hint,
                               uint64_t code_limit, linux_elf_load_t *out)
{
    if (!as || !image || !out || size < sizeof(elf64_ehdr_t) ||
        image[0] != 0x7F || image[1] != 'E' || image[2] != 'L' ||
        image[3] != 'F' || image[4] != 2 || image[5] != 1) {
        return FINTE_ERR_TYPE;
    }
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)image;
    if (eh->machine != as->ops->elf_machine ||
        (eh->type != 2 && eh->type != 3) ||
        eh->phentsize < sizeof(elf64_phdr_t) || eh->phnum == 0 ||
        eh->phnum > 128 || (base_hint & 0xFFFull) != 0) {
        return FINTE_ERR_TYPE;
    }
    uint64_t bias = 0;
    uint64_t load_base = 0;
    uint64_t image_min = 0;
    if (eh->type == 3) {
        uint64_t min_va = UINT64_MAX;
        for (uint16_t i = 0; i < eh->phnum; i++) {
            uint64_t off = eh->phoff + (uint64_t)i * eh->phentsize;
            if (off + sizeof(elf64_phdr_t) > size) {
                return FINTE_ERR_IO;
            }
            const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + off);
            if (ph->type == 1 && ph->memsz && ph->vaddr < min_va) {
                min_va = ph->vaddr;
            }
        }
        if (min_va == UINT64_MAX || (min_va & 0xFFFull) != 0 ||
            min_va > base_hint || base_hint < FPROC_USER_BASE) {
            return FINTE_ERR_RANGE;
        }
        bias = base_hint - min_va;
        load_base = base_hint;
        image_min = min_va;
    } else {
        uint64_t min_va = UINT64_MAX;
        for (uint16_t i = 0; i < eh->phnum; i++) {
            uint64_t off = eh->phoff + (uint64_t)i * eh->phentsize;
            if (off + sizeof(elf64_phdr_t) > size) {
                return FINTE_ERR_IO;
            }
            const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + off);
            if (ph->type == 1 && ph->memsz && ph->vaddr < min_va) {
                min_va = ph->vaddr;
            }
        }
        if (min_va == UINT64_MAX || (min_va & 0xFFFull) != 0 ||
            min_va < FPROC_LOW_USER_BASE || min_va >= code_limit) {
            return FINTE_ERR_RANGE;
        }
        image_min = min_va;
    }
    /* ET_EXEC lives either in the private high window or the capped low
     * window. Keeping the low window below the PMM base prevents user pages
     * from aliasing the kernel's low identity map. */
    int low_exec = eh->type == 2 && image_min < FPROC_USER_BASE;
    uint64_t seg_limit = low_exec ? FPROC_LOW_USER_LIMIT : code_limit;
    for (uint16_t i = 0; i < eh->phnum; i++) {
        uint64_t off = eh->phoff + (uint64_t)i * eh->phentsize;
        if (off + sizeof(elf64_phdr_t) > size) {
            return FINTE_ERR_IO;
        }
        const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + off);
        if (ph->type != 1 || ph->memsz == 0) {
            continue;
        }
        if (ph->vaddr > UINT64_MAX - bias) {
            return FINTE_ERR_RANGE;
        }
        uint64_t va_start = bias + ph->vaddr;
        uint64_t va_floor = low_exec ? FPROC_LOW_USER_BASE : FPROC_USER_BASE;
        if (va_start < va_floor || va_start >= seg_limit ||
            ph->memsz > seg_limit - va_start ||
            ph->filesz > ph->memsz ||
            ph->offset > size || ph->filesz > size - ph->offset) {
            return FINTE_ERR_RANGE;
        }
        uint32_t prot = FPROC_PROT_READ;
        if (ph->flags & 2u) {
            prot |= FPROC_PROT_WRITE;
        }
        if (ph->flags & 1u) {
            prot |= FPROC_PROT_EXEC;
        }
        uint64_t done = 0;
        while (done < ph->memsz) {
            uint64_t va = va_start + done;
            uint64_t page = va & ~0xFFFull;
            uint64_t pa = finte_as_translate(as, page, 0);
            if (pa == 0) {
                void *fresh = finte_as_alloc_page(as);
                if (!fresh) {
                    return FINTE_ERR_NOMEM;
                }
                pa = (uint64_t)(uintptr_t)fresh;
                if (finte_as_map(as, page, pa, prot) != 0) {
                    finte_as_free_page(as, fresh);
                    return FINTE_ERR_NOMEM;
                }
            } else {
                uint32_t old = finte_as_prot(as, page);
                if ((old & prot) != prot) {
                    (void)finte_as_map(as, page, pa, old | prot);
                }
            }
            uint64_t page_off = va - page;
            uint64_t chunk = 4096u - page_off;
            if (chunk > ph->memsz - done) {
                chunk = ph->memsz - done;
            }
            uint8_t *dst = (uint8_t *)(uintptr_t)(pa + page_off);
            for (uint64_t j = 0; j < chunk; j++) {
                uint64_t src = done + j;
                dst[j] = src < ph->filesz ? image[ph->offset + src] : 0;
            }
            done += chunk;
        }
    }
    uint64_t e = bias + eh->entry;
    uint64_t floor = low_exec ? FPROC_LOW_USER_BASE : FPROC_USER_BASE;
    if (e < floor || e >= seg_limit) {
        return FINTE_ERR_RANGE;
    }
    uint64_t ph = (eh->type == 2 ? image_min : bias) + eh->phoff;
    uint64_t ph_bytes = (uint64_t)eh->phnum * eh->phentsize;
    if (ph < floor || ph + ph_bytes < ph ||
        ph + ph_bytes > seg_limit ||
        finte_as_translate(as, ph & ~0xFFFull, 0) == 0) {
        return FINTE_ERR_RANGE;
    }
    out->entry = e;
    out->phdr = ph;
    out->base = load_base;
    out->phentsize = eh->phentsize;
    out->phnum = eh->phnum;
    return 0;
}

#endif

/* Read an ELF image from the initrd first, then from a mounted disk path.
 * Disk images are copied into page-backed memory for the loader. */
static int proc_read_elf_image(const char *name, const uint8_t **image,
                               uint32_t *size, void **owned,
                               size_t *owned_bytes)
{
    *image = NULL;
    *size = 0;
    *owned = NULL;
    *owned_bytes = 0;
    if (!name || !*name) {
        return FINTE_ERR_NOENT;
    }
    const char *lookup = name;
    while (*lookup == '/') {
        lookup++;
    }
    int idx = finte_initrd_find(lookup);
    if (idx >= 0) {
        *image = (const uint8_t *)finte_initrd_data((uint32_t)idx);
        *size = finte_initrd_size((uint32_t)idx);
        return 0;
    }
    char path[FDISK_PATH_MAX];
    if (name[0] == '/') {
        finte_strlcpy(path, name, sizeof(path));
    } else {
        path[0] = '/';
        finte_strlcpy(path + 1, name, sizeof(path) - 1);
    }
    fdfs_stat_t st;
    if (finte_disk_stat(path, &st) != 0 || st.mode != FDISK_MODE_FILE ||
        st.size == 0 || st.size > (16u * 1024u * 1024u)) {
        return FINTE_ERR_NOENT;
    }
    size_t bytes = ((size_t)st.size + 4095u) & ~(size_t)4095u;
    uint8_t *buf = (uint8_t *)hal_pages_alloc(bytes);
    if (!buf) {
        return FINTE_ERR_NOMEM;
    }
    int64_t got = finte_disk_read(path, 0, buf, (size_t)st.size);
    if (got != (int64_t)st.size) {
        hal_pages_free(buf, bytes);
        return FINTE_ERR_IO;
    }
    *image = buf;
    *size = (uint32_t)st.size;
    *owned = buf;
    *owned_bytes = bytes;
    return 0;
}

static int proc_read_elf_image_for_flow(fflow_t *flow, const char *name,
                                        const uint8_t **image,
                                        uint32_t *size, void **owned,
                                        size_t *owned_bytes)
{
    if (!flow) {
        /* Kernel launch bootstrap only (initial process image and the
         * kernel-managed FS service itself). Runtime exec/dynsvc must be
         * bound to an explicit FS-service endpoint pair. */
        return proc_read_elf_image(name, image, size, owned, owned_bytes);
    }
    if (!finte_path_fs_bound(flow)) {
        return FINTE_ERR_PERM;
    }
    return finte_path_fs_read_image(flow, name, image, size, owned,
                                    owned_bytes);
}

static int proc_copy_out(fproc_t *p, uint64_t uva, const void *src,
                         size_t len);

#if defined(FINTE_ARCH_X86_64)
/* Linux 1.0-era i386 a.out images (OMAGIC, ZMAGIC and QMAGIC). */
typedef struct __attribute__((packed)) aout_exec {
    uint32_t a_info;
    uint32_t a_text;
    uint32_t a_data;
    uint32_t a_bss;
    uint32_t a_syms;
    uint32_t a_entry;
    uint32_t a_trsize;
    uint32_t a_drsize;
} aout_exec_t;

#define AOUT_OMAGIC 0407u
#define AOUT_ZMAGIC 0413u
#define AOUT_QMAGIC 0314u
#define AOUT_TASK_LIMIT FPROC_COMPAT_USER_LIMIT

static uint32_t proc_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int aout_map_bytes(faddr_space_t *as, uint64_t va, const uint8_t *src,
                          uint32_t file_len, uint32_t mem_len, uint32_t prot)
{
    if (!as || mem_len == 0) {
        return 0;
    }
    uint64_t done = 0;
    while (done < mem_len) {
        uint64_t addr = va + done;
        uint64_t page = addr & ~0xFFFull;
        uint64_t page_off = addr - page;
        uint64_t chunk = 4096u - page_off;
        if (chunk > (uint64_t)mem_len - done) {
            chunk = (uint64_t)mem_len - done;
        }
        uint64_t pa = finte_as_translate(as, page, 0);
        if (!pa) {
            void *fresh = finte_as_alloc_page(as);
            if (!fresh) {
                return -1;
            }
            pa = (uint64_t)(uintptr_t)fresh;
            if (finte_as_map(as, page, pa, prot) != 0) {
                finte_as_free_page(as, fresh);
                return -1;
            }
        } else if (prot & ~finte_as_prot(as, page)) {
            pa &= ~0xFFFull;
            uint32_t merged = prot | finte_as_prot(as, page);
            if (finte_as_map(as, page, pa, merged) != 0) {
                return -1;
            }
        } else {
            pa &= ~0xFFFull;
        }
        uint8_t *dst = (uint8_t *)(uintptr_t)(pa + page_off);
        for (uint64_t i = 0; i < chunk; i++) {
            uint64_t at = done + i;
            dst[i] = (src && at < file_len) ? src[at] : 0;
        }
        done += chunk;
    }
    return 0;
}

/* Returns 1 when name is an a.out image and was loaded, 0 when it is not an
 * a.out (so the caller can try ELF), or a negative FINTE error. */
static int proc_try_load_aout_linux(faddr_space_t *as, const char *name,
                                    uint64_t *entry_out, uint64_t *brk_out,
                                    uint64_t *end_code_out)
{
    const uint8_t *image = NULL;
    uint32_t size = 0;
    void *owned = NULL;
    size_t owned_bytes = 0;
    int rc = proc_read_elf_image(name, &image, &size, &owned, &owned_bytes);
    if (rc != 0) {
        return 0;
    }
    if (size < sizeof(aout_exec_t)) {
        rc = 0;
        goto out;
    }
    uint32_t info = proc_rd32(image);
    uint32_t magic = info & 0xFFFFu;
    if (magic != AOUT_OMAGIC && magic != AOUT_ZMAGIC &&
        magic != AOUT_QMAGIC) {
        rc = 0;
        goto out;
    }
    if (fproc_arch()->elf_machine != 62) {
        rc = FINTE_ERR_TYPE;
        goto out;
    }
    aout_exec_t ex;
    finte_memcpy(&ex, image, sizeof(ex));
    /* Fields are little-endian; the x86 kernel and host are both LE. */
    if (ex.a_trsize || ex.a_drsize ||
        (ex.a_info >> 24) != 0) {
        rc = FINTE_ERR_TYPE;
        goto out;
    }
    uint32_t txtoff = magic == AOUT_ZMAGIC ? 1024u
                      : (magic == AOUT_QMAGIC ? 0u : 32u);
    uint64_t txtaddr = magic == AOUT_QMAGIC ? 0x1000u : 0u;
    uint64_t need = (uint64_t)txtoff + ex.a_text + ex.a_data + ex.a_syms;
    if (need > size || need > AOUT_TASK_LIMIT ||
        ex.a_text == 0 || (ex.a_text & 0x80000000u) ||
        (ex.a_data & 0x80000000u) || (ex.a_bss & 0x80000000u)) {
        rc = FINTE_ERR_RANGE;
        goto out;
    }
    uint64_t end = 0;
    uint64_t end_code = txtaddr + ex.a_text;
    uint64_t dataddr = (end_code + 1023u) & ~1023ull;
    if (magic == AOUT_OMAGIC) {
        end = txtaddr + ex.a_text + ex.a_data + ex.a_bss;
    } else {
        end = dataddr + ex.a_data + ex.a_bss;
    }
    if (ex.a_entry < txtaddr || ex.a_entry >= end_code ||
        ex.a_entry >= AOUT_TASK_LIMIT || end < txtaddr ||
        end_code < txtaddr ||
        end + 4096u >= FPROC_COMPAT_STACK_TOP - FPROC_COMPAT_STACK_BYTES) {
        rc = FINTE_ERR_RANGE;
        goto out;
    }
    /* Historical a.out segments may be RWX; confine that exception to this
     * compatibility address space. */
    as->allow_rwx = 1;
    if (magic == AOUT_OMAGIC) {
        if (aout_map_bytes(as, txtaddr, image + 32,
                           ex.a_text + ex.a_data,
                           ex.a_text + ex.a_data,
                           FPROC_PROT_READ | FPROC_PROT_WRITE |
                               FPROC_PROT_EXEC) != 0 ||
            aout_map_bytes(as, txtaddr + ex.a_text + ex.a_data, NULL, 0,
                           ex.a_bss,
                           FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            rc = FINTE_ERR_NOMEM;
            goto out;
        }
    } else {
        if (aout_map_bytes(as, txtaddr, image + txtoff, ex.a_text,
                           ex.a_text,
                           FPROC_PROT_READ | FPROC_PROT_EXEC) != 0 ||
            aout_map_bytes(as, dataddr, image + txtoff + ex.a_text,
                           ex.a_data, ex.a_data,
                           FPROC_PROT_READ | FPROC_PROT_WRITE) != 0 ||
            aout_map_bytes(as, dataddr + ex.a_data, NULL, 0, ex.a_bss,
                           FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            rc = FINTE_ERR_NOMEM;
            goto out;
        }
    }
    *entry_out = ex.a_entry;
    *brk_out = end;
    *end_code_out = end_code;
    rc = 1;
out:
    if (owned) {
        hal_pages_free(owned, owned_bytes);
    }
    return rc;
}

int finte_proc_linux32_uselib(fproc_t *p, const char *path)
{
    if (!p || !p->space || !p->abi32 || !path ||
        !p->space->allow_rwx) {
        return FINTE_ERR_INVAL;
    }
    if (!finte_path_fs_bound(p->flow)) {
        return FINTE_ERR_PERM;
    }
    const uint8_t *image = NULL;
    uint32_t size = 0;
    void *owned = NULL;
    size_t owned_bytes = 0;
    int rc = proc_read_elf_image_for_flow(p->flow, path, &image, &size,
                                          &owned, &owned_bytes);
    if (rc != 0) {
        return FINTE_ERR_NOENT;
    }
    rc = FINTE_ERR_TYPE;
    if (size < sizeof(aout_exec_t)) {
        goto out;
    }
    aout_exec_t ex;
    finte_memcpy(&ex, image, sizeof(ex));
    uint32_t magic = ex.a_info & 0xFFFFu;
    if ((magic != AOUT_ZMAGIC && magic != AOUT_QMAGIC) ||
        ex.a_trsize || ex.a_drsize || (ex.a_info >> 24) != 0 ||
        (magic == AOUT_ZMAGIC && (ex.a_entry & 0xFFFu) != 0)) {
        goto out;
    }
    uint32_t txtoff = magic == AOUT_ZMAGIC ? 1024u : 0u;
    uint64_t need = (uint64_t)txtoff + ex.a_text + ex.a_data + ex.a_syms;
    if (need > size || ex.a_text == 0 ||
        (ex.a_text & 0x80000000u) || (ex.a_data & 0x80000000u) ||
        (ex.a_bss & 0x80000000u)) {
        rc = FINTE_ERR_RANGE;
        goto out;
    }
    uint64_t start = ex.a_entry & ~0xFFFull;
    /* Match the main executable loader: the data segment starts at the next
     * 1024-byte boundary after text, even when a_text is not aligned. */
    uint64_t dataddr = (start + (uint64_t)ex.a_text + 1023u) & ~1023ull;
    uint64_t end = dataddr + ex.a_data + ex.a_bss;
    uint64_t stack_low = FPROC_COMPAT_STACK_TOP - FPROC_COMPAT_STACK_BYTES;
    if (start < 0x1000u || dataddr < start || end < dataddr ||
        end + 4096u < end || end + 4096u >= stack_low) {
        rc = FINTE_ERR_RANGE;
        goto out;
    }
    if (aout_map_bytes(p->space, start, image + txtoff, ex.a_text,
                       ex.a_text,
                       FPROC_PROT_READ | FPROC_PROT_WRITE |
                           FPROC_PROT_EXEC) != 0 ||
        aout_map_bytes(p->space, dataddr, image + txtoff + ex.a_text,
                       ex.a_data, ex.a_data,
                       FPROC_PROT_READ | FPROC_PROT_WRITE |
                           FPROC_PROT_EXEC) != 0 ||
        aout_map_bytes(p->space, dataddr + ex.a_data, NULL, 0,
                       ex.a_bss,
                       FPROC_PROT_READ | FPROC_PROT_WRITE |
                           FPROC_PROT_EXEC) != 0) {
        rc = FINTE_ERR_NOMEM;
        goto out;
    }
    rc = 0;
out:
    if (owned) {
        hal_pages_free(owned, owned_bytes);
    }
    return rc;
}

static int proc_map_compat_stack(faddr_space_t *as, uint64_t *top)
{
    uint64_t stack_top = FPROC_COMPAT_STACK_TOP;
    uint32_t pages = FPROC_COMPAT_STACK_BYTES / 4096u;
    for (uint32_t i = 0; i < pages; i++) {
        uint64_t va = stack_top - (uint64_t)(i + 1u) * 4096u;
        void *page = finte_as_alloc_page(as);
        if (!page) {
            return -1;
        }
        if (finte_as_map(as, va, (uint64_t)(uintptr_t)page,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            finte_as_free_page(as, page);
            return -1;
        }
    }
    *top = stack_top;
    return 0;
}

/* Linux 1.0 create_tables() layout:
 *   [argc][argv ptr][envp ptr][argv[0]..][NULL][envp[0]..][NULL] */
static int proc_setup_linux32_stack(fproc_t *p, const char *name,
                                    char *const argv[], int argc,
                                    char *const envp[], int envc)
{
    if (!p || !p->space || !name || argc < 0 || argc > 16 || envc < 0 ||
        envc > 16) {
        return -1;
    }
    uint64_t cur = p->stack_top - 16u;
    uint64_t argv_va[16];
    uint64_t env_va[16];
    if (argc == 0) {
        argc = 1;
        argv_va[0] = 0;
        cur = (cur - (finte_strlen(name) + 1u)) & ~3ull;
        if (proc_copy_out(p, cur, name, finte_strlen(name) + 1u) != 0) {
            return -1;
        }
        argv_va[0] = cur;
    } else {
        for (int i = 0; i < argc; i++) {
            const char *s = (argv && argv[i]) ? argv[i] : "";
            size_t len = finte_strlen(s) + 1u;
            cur = (cur - len) & ~3ull;
            if (cur < p->stack_top - FPROC_COMPAT_STACK_BYTES + 64u ||
                proc_copy_out(p, cur, s, len) != 0) {
                return -1;
            }
            argv_va[i] = cur;
        }
    }
    for (int i = 0; i < envc; i++) {
        const char *s = (envp && envp[i]) ? envp[i] : "";
        size_t len = finte_strlen(s) + 1u;
        cur = (cur - len) & ~3ull;
        if (cur < p->stack_top - FPROC_COMPAT_STACK_BYTES + 64u ||
            proc_copy_out(p, cur, s, len) != 0) {
            return -1;
        }
        env_va[i] = cur;
    }
    uint64_t total = 12u + (uint64_t)(argc + 1 + envc + 1) * 4u;
    if (cur < p->stack_top - FPROC_COMPAT_STACK_BYTES + 16u + total) {
        return -1;
    }
    uint64_t sp = (cur - total) & ~3ull;
    uint32_t vals[64];
    uint32_t n = 0;
    uint32_t sp32 = (uint32_t)sp;
    uint32_t argv_ptr = sp32 + 12u;
    uint32_t envp_ptr = argv_ptr + (uint32_t)(argc + 1) * 4u;
    vals[n++] = (uint32_t)argc;
    vals[n++] = argv_ptr;
    vals[n++] = envp_ptr;
    for (int i = 0; i < argc; i++) {
        vals[n++] = (uint32_t)argv_va[i];
    }
    vals[n++] = 0;
    for (int i = 0; i < envc; i++) {
        vals[n++] = (uint32_t)env_va[i];
    }
    vals[n++] = 0;
    if (proc_copy_out(p, sp, vals, (size_t)n * 4u) != 0) {
        return -1;
    }
    p->entry_sp = sp;
    return 0;
}

static int proc_load_elf_linux(faddr_space_t *as, fflow_t *flow,
                               const char *name, uint64_t *start_entry,
                               uint64_t *main_entry, uint64_t *at_base,
                               uint64_t *phdr, uint16_t *phentsize,
                               uint16_t *phnum)
{
    const uint8_t *image = NULL;
    uint32_t size = 0;
    void *owned = NULL;
    size_t owned_bytes = 0;
    int rc = proc_read_elf_image_for_flow(flow, name, &image, &size, &owned,
                                          &owned_bytes);
    if (rc != 0) {
        return rc;
    }
    linux_elf_load_t main;
    rc = proc_load_elf_bytes(as, image, size, FPROC_USER_BASE,
                             FPROC_LINUX_BRK_BASE, &main);
    if (rc != 0) {
        goto out;
    }

    char interp[FDISK_PATH_MAX];
    interp[0] = 0;
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)image;
    for (uint16_t i = 0; i < eh->phnum; i++) {
        const elf64_phdr_t *ph =
            (const elf64_phdr_t *)(image + eh->phoff +
                                   (uint64_t)i * eh->phentsize);
        if (ph->type != 3) {
            continue;
        }
        if (ph->filesz == 0 || ph->filesz >= sizeof(interp) ||
            ph->offset > size || ph->filesz > size - ph->offset) {
            rc = FINTE_ERR_RANGE;
            goto out;
        }
        finte_memcpy(interp, image + ph->offset, (size_t)ph->filesz);
        interp[ph->filesz] = 0;
        break;
    }

    if (interp[0]) {
        const uint8_t *iimage = NULL;
        uint32_t isize = 0;
        void *iowned = NULL;
        size_t iowned_bytes = 0;
        rc = proc_read_elf_image_for_flow(flow, interp, &iimage, &isize,
                                          &iowned, &iowned_bytes);
        if (rc != 0) {
            goto out;
        }
        linux_elf_load_t loader;
        rc = proc_load_elf_bytes(as, iimage, isize, FPROC_INTERP_BASE,
                                 FPROC_SHARED_VA, &loader);
        if (iowned) {
            hal_pages_free(iowned, iowned_bytes);
        }
        if (rc != 0) {
            goto out;
        }
        *start_entry = loader.entry;
        *main_entry = main.entry;
        *at_base = loader.base;
    } else {
        *start_entry = main.entry;
        *main_entry = main.entry;
        *at_base = 0;
    }
    *phdr = main.phdr;
    *phentsize = main.phentsize;
    *phnum = main.phnum;
    rc = 0;
out:
    if (owned) {
        hal_pages_free(owned, owned_bytes);
    }
    return rc;
}

#endif

static int proc_load_shared(faddr_space_t *as, fflow_t *flow,
                            const char *name, uint64_t *entry)
{
    const uint8_t *image = NULL;
    uint32_t size = 0;
    void *owned = NULL;
    size_t owned_bytes = 0;
    int rc = proc_read_elf_image_for_flow(flow, name, &image, &size, &owned,
                                          &owned_bytes);
    if (rc != 0) {
        return FINTE_ERR_NOENT;
    }
    if (size < sizeof(elf64_ehdr_t) || image[0] != 0x7F ||
        image[1] != 'E' || image[2] != 'L' || image[3] != 'F' ||
        image[4] != 2 || image[5] != 1) {
        rc = FINTE_ERR_TYPE;
        goto out;
    }
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)image;
    if (eh->machine != as->ops->elf_machine || eh->type != 3 ||
        eh->phentsize < sizeof(elf64_phdr_t)) {
        rc = FINTE_ERR_TYPE;
        goto out;
    }
    for (uint16_t i = 0; i < eh->phnum; i++) {
        uint64_t off = eh->phoff + (uint64_t)i * eh->phentsize;
        if (off + sizeof(elf64_phdr_t) > size) {
            rc = FINTE_ERR_IO;
            goto out;
        }
        const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + off);
        if (ph->type != 1 || ph->memsz == 0) {
            continue;
        }
        if (ph->vaddr < FPROC_USER_BASE ||
            ph->vaddr + ph->memsz > FPROC_USER_LIMIT ||
            ph->offset + ph->filesz > size) {
            rc = FINTE_ERR_RANGE;
            goto out;
        }
        uint32_t prot = FPROC_PROT_READ;
        if (ph->flags & 2u) {
            prot |= FPROC_PROT_WRITE;
        }
        if (ph->flags & 1u) {
            prot |= FPROC_PROT_EXEC;
        }
        uint64_t done = 0;
        while (done < ph->memsz) {
            uint64_t va = ph->vaddr + done;
            uint64_t page = va & ~0xFFFull;
            uint64_t pa = finte_as_translate(as, page, 0);
            if (pa == 0) {
                void *fresh = finte_as_alloc_page(as);
                if (!fresh) {
                    rc = FINTE_ERR_NOMEM;
                    goto out;
                }
                pa = (uint64_t)(uintptr_t)fresh;
                if (finte_as_map(as, page, pa, prot) != 0) {
                    finte_as_free_page(as, fresh);
                    rc = FINTE_ERR_NOMEM;
                    goto out;
                }
            }
            uint64_t page_off = va - page;
            uint64_t chunk = 4096u - page_off;
            if (chunk > ph->memsz - done) {
                chunk = ph->memsz - done;
            }
            uint8_t *dst = (uint8_t *)(uintptr_t)(pa + page_off);
            for (uint64_t j = 0; j < chunk; j++) {
                uint64_t src = done + j;
                dst[j] = src < ph->filesz ? image[ph->offset + src] : 0;
            }
            done += chunk;
        }
    }
    *entry = eh->entry ? eh->entry : 0x120000000ull;
    rc = 0;
out:
    if (owned) {
        hal_pages_free(owned, owned_bytes);
    }
    return rc;
}

static uint64_t proc_stack_random_top(void)
{
    uint64_t seed = hal_cycles() ^ finte_core.rng;
    seed ^= seed >> 33;
    seed *= 0xff51afd7ed558ccdull;
    seed ^= seed >> 33;
    uint64_t pages = seed % FPROC_STACK_ASLR_PAGES;
    return (FPROC_STACK_TOP - pages * 4096u) & ~0xFull;
}

static int proc_map_stack(faddr_space_t *as, uint64_t top)
{
    for (uint32_t i = 0; i < FPROC_STACK_PAGES; i++) {
        uint64_t va = top - (uint64_t)(i + 1) * 4096u;
        void *page = finte_as_alloc_page(as);
        if (!page) {
            return FINTE_ERR_NOMEM;
        }
        if (finte_as_map(as, va, (uint64_t)(uintptr_t)page,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            finte_as_free_page(as, page);
            return FINTE_ERR_NOMEM;
        }
    }
    return 0;
}

static int proc_map_stack_into(faddr_space_t *as, uint64_t *stack_top)
{
    uint64_t top = proc_stack_random_top();
    int rc = proc_map_stack(as, top);
    if (rc == 0) {
        *stack_top = top;
    }
    return rc;
}

static void proc_stack_reset(fproc_t *p)
{
    if (p) {
        p->stack_low = p->stack_top - FPROC_STACK_BYTES;
        p->stack_limit = p->stack_top -
                         FPROC_STACK_MAX_PAGES * 4096u;
        /* Leave a 256 KiB guard between the growable stack and Linux brk. */
        p->linux_brk_limit = p->stack_limit - 256u * 1024u;
    }
}

/* Shared open-file descriptions. A descriptor references one of these;
 * dup/fork share the offset, while close drops one reference. The pool is
 * independent of the per-process descriptor table. */
struct ffile_desc {
    uint32_t refs;
    uint8_t used;
    uint8_t kind;
    uint16_t reserved;
    uint32_t flags;
    uint32_t rights;
    uint64_t offset;
    uint64_t size;
    fhandle_t handle;
    const uint8_t *data;
    int sock;
    uint8_t sock_type; /* 0 none, 1 SOCK_STREAM, 2 SOCK_DGRAM */
    uint8_t sock_nonblock;
    uint8_t sock_family; /* 4 or 6 */
    uint8_t pipe_id;
    uint8_t pipe_end; /* 0 read, 1 write */
    uint8_t deleted;
    char path[FDISK_PATH_MAX];
};

static ffile_desc_t g_ofds[FPROC_MAX_OFDS];

#define FPROC_MAX_PIPES 16
#define FPROC_PIPE_BYTES 4096

typedef struct fpipe {
    uint8_t used;
    uint16_t readers;
    uint16_t writers;
    uint32_t head;
    uint32_t len;
    fthread_t *read_waiters;
    fthread_t *write_waiters;
    uint8_t data[FPROC_PIPE_BYTES];
} fpipe_t;

static fpipe_t g_pipes[FPROC_MAX_PIPES];

static char g_console_line[256];
static uint32_t g_console_pos;
static uint32_t g_console_len;

static fpipe_t *pipe_at(int id)
{
    return id >= 0 && id < FPROC_MAX_PIPES ? &g_pipes[id] : NULL;
}

static int pipe_create(void)
{
    uint64_t flags = proc_lock();
    for (int i = 0; i < FPROC_MAX_PIPES; i++) {
        if (g_pipes[i].used) {
            continue;
        }
        finte_memset(&g_pipes[i], 0, sizeof(g_pipes[i]));
        g_pipes[i].used = 1;
        g_pipes[i].readers = 1;
        g_pipes[i].writers = 1;
        proc_unlock(flags);
        return i;
    }
    proc_unlock(flags);
    return -1;
}

static void pipe_waiter_add(fthread_t **head, fthread_t *t)
{
    t->pipe_next = NULL;
    if (!*head) {
        *head = t;
        return;
    }
    fthread_t *it = *head;
    while (it->pipe_next) {
        it = it->pipe_next;
    }
    it->pipe_next = t;
}

static void pipe_waiter_remove(fpipe_t *pipe, fthread_t *t)
{
    if (!pipe || !t) {
        return;
    }
    fthread_t **lists[2] = { &pipe->read_waiters, &pipe->write_waiters };
    for (int i = 0; i < 2; i++) {
        fthread_t **pp = lists[i];
        while (*pp) {
            if (*pp == t) {
                *pp = t->pipe_next;
                t->pipe_next = NULL;
                return;
            }
            pp = &(*pp)->pipe_next;
        }
    }
    t->pipe_next = NULL;
}

static fthread_t *pipe_take_waiters(fthread_t **head)
{
    fthread_t *list = *head;
    *head = NULL;
    return list;
}

static void pipe_wake_chain(fthread_t *t)
{
    while (t) {
        fthread_t *next = t->pipe_next;
        t->pipe_next = NULL;
        finte_sched_wake_thread(t);
        t = next;
    }
}

static void pipe_discard(int id)
{
    uint64_t flags = proc_lock();
    fpipe_t *p = pipe_at(id);
    fthread_t *readers = NULL;
    fthread_t *writers = NULL;
    if (p) {
        readers = pipe_take_waiters(&p->read_waiters);
        writers = pipe_take_waiters(&p->write_waiters);
        finte_memset(p, 0, sizeof(*p));
    }
    proc_unlock(flags);
    pipe_wake_chain(readers);
    pipe_wake_chain(writers);
}

static void pipe_end_close(int id, int end)
{
    uint64_t flags = proc_lock();
    fpipe_t *p = pipe_at(id);
    fthread_t *wake_a = NULL;
    fthread_t *wake_b = NULL;
    if (p && p->used) {
        if (end) {
            if (p->writers) {
                p->writers--;
            }
            if (p->writers == 0) {
                wake_a = pipe_take_waiters(&p->read_waiters);
            }
        } else {
            if (p->readers) {
                p->readers--;
            }
            if (p->readers == 0) {
                wake_a = pipe_take_waiters(&p->write_waiters);
            }
        }
        if (p->readers == 0 && p->writers == 0) {
            fthread_t *readers = pipe_take_waiters(&p->read_waiters);
            fthread_t *writers = pipe_take_waiters(&p->write_waiters);
            if (!wake_a) {
                wake_a = readers;
            } else {
                wake_b = readers;
            }
            if (wake_a) {
                fthread_t *tail = wake_a;
                while (tail->pipe_next) {
                    tail = tail->pipe_next;
                }
                tail->pipe_next = writers;
            } else {
                wake_a = writers;
            }
            finte_memset(p, 0, sizeof(*p));
        }
    }
    proc_unlock(flags);
    pipe_wake_chain(wake_a);
    pipe_wake_chain(wake_b);
}

static int pipe_read_bytes(fpipe_t *p, void *dst, size_t len)
{
    uint32_t take = p->len < len ? p->len : (uint32_t)len;
    for (uint32_t i = 0; i < take; i++) {
        ((uint8_t *)dst)[i] = p->data[p->head];
        p->head = (p->head + 1u) % FPROC_PIPE_BYTES;
    }
    p->len -= take;
    return (int)take;
}

static int pipe_write_bytes(fpipe_t *p, const void *src, size_t len)
{
    uint32_t space = FPROC_PIPE_BYTES - p->len;
    uint32_t take = space < len ? space : (uint32_t)len;
    uint32_t tail = (p->head + p->len) % FPROC_PIPE_BYTES;
    for (uint32_t i = 0; i < take; i++) {
        p->data[tail] = ((const uint8_t *)src)[i];
        tail = (tail + 1u) % FPROC_PIPE_BYTES;
    }
    p->len += take;
    return (int)take;
}

#define FPROC_SWAP_SLOTS 256
#define FPROC_SWAP_BYTES ((uint64_t)FPROC_SWAP_SLOTS * 4096u)

static char g_swap_path[FDISK_PATH_MAX];
static uint16_t g_swap_refs[FPROC_SWAP_SLOTS];
static int g_swap_dev = -1;
static uint32_t g_swap_sectors_per_page = 8;

static int swap_active(void)
{
    return g_swap_dev >= 0;
}

static int swap_io(int slot, void *buf, int write)
{
    if (!swap_active() || slot < 0 || slot >= FPROC_SWAP_SLOTS) {
        return -1;
    }
    uint64_t lba = (uint64_t)slot * g_swap_sectors_per_page;
    int rc = write ? finte_disk_block_write(g_swap_path, lba, buf,
                                            g_swap_sectors_per_page)
                   : finte_disk_block_read(g_swap_path, lba, buf,
                                            g_swap_sectors_per_page);
    return rc == 0 ? 0 : -1;
}

static int swap_slot_alloc(void)
{
    int slot = -1;
    uint64_t flags = proc_lock();
    for (int i = 0; i < FPROC_SWAP_SLOTS; i++) {
        if (g_swap_refs[i] == 0) {
            g_swap_refs[i] = 1;
            slot = i;
            break;
        }
    }
    proc_unlock(flags);
    return slot;
}

static void swap_slot_ref(int slot)
{
    if (slot < 0 || slot >= FPROC_SWAP_SLOTS) {
        return;
    }
    uint64_t flags = proc_lock();
    if (g_swap_refs[slot] != 0 && g_swap_refs[slot] != 0xFFFFu) {
        g_swap_refs[slot]++;
    }
    proc_unlock(flags);
}

static void swap_slot_put(int slot)
{
    if (slot < 0 || slot >= FPROC_SWAP_SLOTS) {
        return;
    }
    uint64_t flags = proc_lock();
    if (g_swap_refs[slot] > 0) {
        g_swap_refs[slot]--;
    }
    proc_unlock(flags);
}

static ffile_desc_t *ofd_alloc(uint8_t kind)
{
    uint64_t flags = proc_lock();
    ffile_desc_t *o = NULL;
    for (uint32_t i = 0; i < FPROC_MAX_OFDS; i++) {
        if (g_ofds[i].used) {
            continue;
        }
        o = &g_ofds[i];
        finte_memset(o, 0, sizeof(*o));
        o->used = 1;
        o->refs = 1;
        o->kind = kind;
        o->handle = FINTE_HANDLE_NONE;
        o->sock = 0;
        break;
    }
    proc_unlock(flags);
    return o;
}

static void ofd_ref(ffile_desc_t *o)
{
    if (!o) {
        return;
    }
    uint64_t flags = proc_lock();
    if (o->used && o->refs != 0) {
        o->refs++;
    }
    proc_unlock(flags);
}

static void ofd_unref(ffile_desc_t *o)
{
    if (!o) {
        return;
    }
    fhandle_t close_handle = FINTE_HANDLE_NONE;
    int close_pipe = -1;
    int close_pipe_end = 0;
    uint64_t flags = proc_lock();
    if (!o->used || o->refs == 0) {
        proc_unlock(flags);
        return;
    }
    o->refs--;
    if (o->refs == 0) {
        if (o->kind == FPROC_FD_FILE) {
            close_handle = o->handle;
        } else if (o->kind == FPROC_FD_PIPE) {
            close_pipe = o->pipe_id;
            close_pipe_end = o->pipe_end;
        } else if (o->kind == FPROC_FD_SOCKET && o->sock > 0) {
            if (o->sock_type == 2) {
                finte_net_udp_close(o->sock);
            } else {
                finte_net_tcp_close(o->sock);
            }
        }
        o->sock = 0;
        o->sock_type = 0;
        o->sock_nonblock = 0;
        o->sock_family = 0;
        o->used = 0;
        o->kind = FPROC_FD_NONE;
        o->handle = FINTE_HANDLE_NONE;
        o->data = NULL;
    }
    proc_unlock(flags);
    if (close_pipe >= 0) {
        pipe_end_close(close_pipe, close_pipe_end);
    }
    if (finte_handle_valid(close_handle)) {
        (void)finte_file_handle_close(close_handle);
    }
}

static ffd_t *fd_at(fproc_t *p, int fd)
{
    if (!p || fd < 0 || (uint32_t)fd >= p->fd_capacity || !p->fds) {
        return NULL;
    }
    return p->fds[fd].ofd ? &p->fds[fd] : NULL;
}

/* Grow the descriptor table geometrically. The table itself is page-backed,
 * so 256 16-byte descriptors fit in one page. */
static int fd_table_grow(fproc_t *p, uint32_t need)
{
    if (!p || need > FPROC_MAX_FDS) {
        return -1;
    }
    if (need <= p->fd_capacity) {
        return 0;
    }
    uint32_t cap = p->fd_capacity ? p->fd_capacity : 16;
    while (cap < need && cap < FPROC_MAX_FDS) {
        cap *= 2;
    }
    if (cap > FPROC_MAX_FDS) {
        cap = FPROC_MAX_FDS;
    }
    if (cap < need) {
        return -1;
    }
    ffd_t *table = (ffd_t *)hal_pages_alloc((size_t)cap * sizeof(ffd_t));
    if (!table) {
        return -1;
    }
    if (p->fds) {
        finte_memcpy(table, p->fds, (size_t)p->fd_capacity * sizeof(ffd_t));
        hal_pages_free(p->fds, (size_t)p->fd_capacity * sizeof(ffd_t));
    }
    p->fds = table;
    p->fd_capacity = cap;
    return 0;
}

static int fd_bind(fproc_t *p, int fd, ffile_desc_t *o, uint8_t fd_flags)
{
    if (!p || !o || fd < 0 || (uint32_t)fd >= p->fd_capacity) {
        return -1;
    }
    p->fds[fd].ofd = o;
    p->fds[fd].fd_flags = fd_flags;
    return 0;
}

static void fd_close(fproc_t *p, int fd);

static int proc_fds_init(fproc_t *p)
{
    if (!p || fd_table_grow(p, 3) != 0) {
        return -1;
    }
    ffile_desc_t *o = ofd_alloc(FPROC_FD_CONSOLE);
    if (!o) {
        return -1;
    }
    ofd_ref(o);
    ofd_ref(o);
    for (int i = 0; i < 3; i++) {
        p->fds[i].ofd = o;
        p->fds[i].fd_flags = 0;
    }
    return 0;
}

static void proc_fds_release(fproc_t *p)
{
    if (!p || !p->fds) {
        return;
    }
    for (uint32_t i = 0; i < p->fd_capacity; i++) {
        if (p->fds[i].ofd) {
            fd_close(p, (int)i);
        }
    }
    hal_pages_free(p->fds, (size_t)p->fd_capacity * sizeof(ffd_t));
    p->fds = NULL;
    p->fd_capacity = 0;
}

static int fd_alloc(fproc_t *p, uint32_t minfd)
{
    if (!p || minfd >= FPROC_MAX_FDS) {
        return -1;
    }
    if (minfd >= p->fd_capacity) {
        if (fd_table_grow(p, minfd + 1) != 0) {
            return -1;
        }
    }
    for (uint32_t i = minfd; i < p->fd_capacity; i++) {
        if (!p->fds[i].ofd) {
            return (int)i;
        }
    }
    uint32_t old = p->fd_capacity;
    if (old >= FPROC_MAX_FDS || fd_table_grow(p, old + 1) != 0) {
        return -1;
    }
    for (uint32_t i = old; i < p->fd_capacity; i++) {
        if (!p->fds[i].ofd) {
            return (int)i;
        }
    }
    return -1;
}

static int fd_dup(fproc_t *p, int oldfd, int newfd, int exact)
{
    ffd_t *src = fd_at(p, oldfd);
    if (!src) {
        return -1;
    }
    if (exact) {
        if (newfd < 0 || newfd >= FPROC_MAX_FDS) {
            return -1;
        }
        if (newfd == oldfd) {
            return oldfd;
        }
        if (fd_table_grow(p, (uint32_t)newfd + 1) != 0) {
            return -1;
        }
        if (p->fds[newfd].ofd) {
            fd_close(p, newfd);
        }
    } else {
        int slot = fd_alloc(p, (uint32_t)newfd);
        if (slot < 0) {
            return -1;
        }
        newfd = slot;
    }
    ofd_ref(src->ofd);
    if (fd_bind(p, newfd, src->ofd, 0) != 0) {
        ofd_unref(src->ofd);
        return -1;
    }
    return newfd;
}

static int proc_copy_in(fproc_t *p, void *dst, uint64_t uva, size_t len);
static uint8_t g_console_gfx_bounce[FPROC_GFX_MAX_PIXEL_BYTES];

static int sys_fcntl(fproc_t *p, uint64_t fd, uint64_t cmd, uint64_t arg)
{
    ffd_t *e = fd_at(p, (int)fd);
    if (!e) {
        return -1;
    }
    if (cmd == FPROC_F_CONSOLE_BEGIN || cmd == FPROC_F_CONSOLE_BLIT ||
        cmd == FPROC_F_CONSOLE_END || cmd == FPROC_F_CONSOLE_POLL ||
        cmd == FPROC_F_CONSOLE_POLL_EVENT ||
        cmd == FPROC_F_CONSOLE_GFX_INFO ||
        cmd == FPROC_F_CONSOLE_GFX_BEGIN ||
        cmd == FPROC_F_CONSOLE_GFX_BLIT ||
        cmd == FPROC_F_CONSOLE_GFX_END) {
        if (!e->ofd || e->ofd->kind != FPROC_FD_CONSOLE) {
            return -1;
        }
        if (cmd == FPROC_F_CONSOLE_POLL) {
            if (!proc_console_allowed(p, FINTE_R_READ)) {
                return -1;
            }
            return hal_console_trykey();
        }
        if (cmd == FPROC_F_CONSOLE_POLL_EVENT) {
            if (!proc_console_allowed(p, FINTE_R_READ)) {
                return 0;
            }
            int down = 0;
            int key = hal_console_poll_event(&down);
            if (key < 0) {
                return 0;
            }
            if (down < 0) {
                down = 0;
            }
            if (down > 2) {
                down = 1;
            }
            return (int)(((unsigned)key << 2) | (unsigned)down);
        }
        if (!proc_console_allowed(p, FINTE_R_WRITE)) {
            return -1;
        }
        if (cmd == FPROC_F_CONSOLE_GFX_INFO) {
            uint32_t w = 0, h = 0;
            if (!hal_console_gfx_info(&w, &h) || w == 0 || h == 0 ||
                w > 0xFFFFu || h > 0xFFFFu) {
                return -1;
            }
            return (int)((w & 0xFFFFu) | ((h & 0xFFFFu) << 16));
        }
        if (cmd == FPROC_F_CONSOLE_GFX_BEGIN) {
            uint32_t w = 0, h = 0;
            if (!hal_console_gfx_info(&w, &h)) {
                return -1;
            }
            hal_console_clear();
            hal_console_cursor_hide();
            return 0;
        }
        if (cmd == FPROC_F_CONSOLE_GFX_END) {
            hal_console_cursor_show();
            hal_console_clear();
            return 0;
        }
        if (cmd == FPROC_F_CONSOLE_GFX_BLIT) {
            uint32_t hdr[2];
            if (arg == 0 ||
                proc_copy_in(p, hdr, arg, sizeof(hdr)) != 0) {
                return -1;
            }
            uint32_t w = hdr[0], h = hdr[1];
            if (w == 0 || h == 0 || w > FPROC_GFX_MAX_WIDTH ||
                h > FPROC_GFX_MAX_HEIGHT ||
                w > FPROC_GFX_MAX_PIXEL_BYTES / 4u / h) {
                return -1;
            }
            size_t bytes = (size_t)w * (size_t)h * 4u;
            if (proc_copy_in(p, g_console_gfx_bounce,
                             arg + FPROC_GFX_HEADER_BYTES, bytes) != 0) {
                return -1;
            }
            return hal_console_gfx_blit(g_console_gfx_bounce, (int)w,
                                        (int)h) == 0
                       ? 0
                       : -1;
        }
        if (cmd == FPROC_F_CONSOLE_BEGIN) {
            hal_console_clear();
            hal_console_cursor_hide();
            return 0;
        }
        if (cmd == FPROC_F_CONSOLE_END) {
            hal_console_cursor_show();
            hal_console_clear();
            return 0;
        }
        uint16_t cells[FPROC_CONSOLE_COLS * FPROC_CONSOLE_ROWS];
        if (arg == 0 ||
            proc_copy_in(p, cells, arg, sizeof(cells)) != 0) {
            return -1;
        }
        return hal_console_blit(cells, FPROC_CONSOLE_COLS,
                               FPROC_CONSOLE_ROWS) == 0
                   ? 0
                   : -1;
    }
    if (cmd == FPROC_F_DUPFD) {
        if ((int32_t)arg < 0) {
            return -1;
        }
        return fd_dup(p, (int)fd, (int)arg, 0);
    }
    if (cmd == FPROC_F_GETFD) {
        return e->fd_flags;
    }
    if (cmd == FPROC_F_SETFD) {
        e->fd_flags = (uint8_t)(arg & FPROC_FD_CLOEXEC);
        return 0;
    }
    if (cmd == FPROC_F_GETFL) {
        return (int)e->ofd->flags;
    }
    if (cmd == FPROC_F_SETFL) {
        e->ofd->flags = (uint32_t)arg;
        return 0;
    }
    return -1;
}

static int fd_open(fproc_t *p, const char *path, uint32_t flags)
{
    if (!p || !p->flow || !path || !*path) {
        return -1;
    }
    if (!finte_path_fs_bound(p->flow)) {
        return -1;
    }
    uint32_t svc_flags = flags;
    if ((svc_flags & (FPROC_OPEN_READ | FPROC_OPEN_WRITE)) == 0) {
        svc_flags |= FPROC_OPEN_READ;
    }
    int slot = -1;
    if (finte_path_fs_open(p->flow, path, svc_flags, p->euid, p->egid,
                           &slot) != 0) {
        return -1;
    }
    fcap_t c;
    if (finte_cap_check(p->flow, (uint16_t)slot, 0, &c) < 0) {
        (void)finte_cap_drop_index(p->flow, (uint16_t)slot);
        return -1;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_FILE) {
        (void)finte_cap_drop_index(p->flow, (uint16_t)slot);
        return -1;
    }
    int fd = fd_alloc(p, 0);
    if (fd < 0) {
        (void)finte_cap_drop_index(p->flow, (uint16_t)slot);
        return -1;
    }
    ffile_desc_t *o = ofd_alloc(FPROC_FD_FILE);
    if (!o) {
        (void)finte_cap_drop_index(p->flow, (uint16_t)slot);
        return -1;
    }
    o->flags = flags;
    o->rights = c.rights & (FINTE_R_READ | FINTE_R_WRITE);
    o->handle = c.handle;
    finte_node_ref(c.handle);
    int64_t sz = finte_file_handle_size(c.handle);
    o->size = sz > 0 ? (uint64_t)sz : 0;
    o->path[0] = 0;
    (void)finte_cap_drop_index(p->flow, (uint16_t)slot);
    if (fd_bind(p, fd, o, 0) != 0) {
        ofd_unref(o);
        return -1;
    }
    return fd;
}

static int proc_copy_in(fproc_t *p, void *dst, uint64_t uva, size_t len);

static int sys_socket(fproc_t *p, uint64_t domain, uint64_t type,
                      uint64_t protocol)
{
    int fd = finte_proc_socket(p, (int)domain, (int)type, (int)protocol);
    return fd < 0 ? -1 : fd;
}

static int sys_connect(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len)
{
    return finte_proc_socket_connect(p, (int)fd, uva, len) == 0 ? 0 : -1;
}

static void fd_close(fproc_t *p, int fd)
{
    if (!p || fd < 0 || (uint32_t)fd >= p->fd_capacity || !p->fds) {
        return;
    }
    ffd_t *e = &p->fds[fd];
    ffile_desc_t *o = e->ofd;
    if (!o) {
        return;
    }
    e->ofd = NULL;
    e->fd_flags = 0;
    ofd_unref(o);
}

int finte_proc_fd_open(fproc_t *p, const char *path, uint32_t flags)
{
    return fd_open(p, path, flags);
}

int finte_proc_fd_close(fproc_t *p, int fd)
{
    if (!fd_at(p, fd)) {
        return -1;
    }
    fd_close(p, fd);
    return 0;
}

int finte_proc_fd_dup(fproc_t *p, int oldfd)
{
    return fd_dup(p, oldfd, 0, 0);
}

int finte_proc_fd_dup2(fproc_t *p, int oldfd, int newfd)
{
    if (!fd_at(p, oldfd)) {
        return -1;
    }
    if (newfd < 0 || newfd >= FPROC_MAX_FDS) {
        return -1;
    }
    return fd_dup(p, oldfd, newfd, 1);
}

int finte_proc_fd_fcntl(fproc_t *p, int fd, int cmd, long arg)
{
    return sys_fcntl(p, (uint64_t)fd, (uint64_t)cmd, (uint64_t)arg);
}

int finte_proc_fd_pipe(fproc_t *p, int fds[2])
{
    if (!p || !fds) {
        return -1;
    }
    int id = pipe_create();
    if (id < 0) {
        return -1;
    }
    ffile_desc_t *ro = ofd_alloc(FPROC_FD_PIPE);
    ffile_desc_t *wo = ofd_alloc(FPROC_FD_PIPE);
    if (!ro || !wo) {
        pipe_discard(id);
        if (ro) {
            ro->kind = FPROC_FD_NONE;
            ofd_unref(ro);
        }
        if (wo) {
            wo->kind = FPROC_FD_NONE;
            ofd_unref(wo);
        }
        return -1;
    }
    ro->flags = FPROC_OPEN_READ;
    ro->pipe_id = (uint8_t)id;
    ro->pipe_end = 0;
    wo->flags = FPROC_OPEN_WRITE;
    wo->pipe_id = (uint8_t)id;
    wo->pipe_end = 1;
    int rfd = fd_alloc(p, 0);
    if (rfd < 0) {
        pipe_discard(id);
        ro->kind = FPROC_FD_NONE;
        wo->kind = FPROC_FD_NONE;
        ofd_unref(ro);
        ofd_unref(wo);
        return -1;
    }
    fd_bind(p, rfd, ro, 0);
    int wfd = fd_alloc(p, 0);
    if (wfd < 0) {
        fd_close(p, rfd);
        wo->kind = FPROC_FD_NONE;
        ofd_unref(wo);
        pipe_discard(id);
        return -1;
    }
    fd_bind(p, wfd, wo, 0);
    fds[0] = rfd;
    fds[1] = wfd;
    return 0;
}

int finte_proc_fd_readable(fproc_t *p, int fd)
{
    ffd_t *e = fd_at(p, fd);
    if (!e) {
        return -1;
    }
    ffile_desc_t *o = e->ofd;
    if (o->kind == FPROC_FD_PIPE) {
        uint64_t flags = proc_lock();
        fpipe_t *pipe = pipe_at(o->pipe_id);
        int ready = !pipe || pipe->len > 0 || pipe->writers == 0;
        proc_unlock(flags);
        return ready ? 1 : 0;
    }
    if (o->kind == FPROC_FD_CONSOLE) {
        return g_console_pos < g_console_len || hal_console_trykey() >= 0;
    }
    if (o->kind == FPROC_FD_SOCKET) {
        return finte_proc_socket_readable(p, fd);
    }
    return 1;
}

int finte_proc_fd_writable(fproc_t *p, int fd)
{
    ffd_t *e = fd_at(p, fd);
    if (!e) {
        return -1;
    }
    ffile_desc_t *o = e->ofd;
    if (o->kind == FPROC_FD_PIPE) {
        uint64_t flags = proc_lock();
        fpipe_t *pipe = pipe_at(o->pipe_id);
        int ready = pipe && pipe->readers > 0 &&
                    pipe->len < FPROC_PIPE_BYTES;
        proc_unlock(flags);
        return ready ? 1 : 0;
    }
    return 1;
}

int finte_proc_fd_is_pipe(fproc_t *p, int fd)
{
    ffd_t *e = fd_at(p, fd);
    return e && e->ofd->kind == FPROC_FD_PIPE;
}

int64_t finte_proc_fd_seek(fproc_t *p, int fd, int64_t off, int whence)
{
    ffd_t *e = fd_at(p, fd);
    if (!e) {
        return -1;
    }
    ffile_desc_t *o = e->ofd;
    if (o->kind != FPROC_FD_INITRD && o->kind != FPROC_FD_FILE) {
        return -1;
    }
    int64_t base = 0;
    if (whence == 1) {
        base = (int64_t)o->offset;
    } else if (whence == 2) {
        base = (int64_t)o->size;
    } else if (whence != 0) {
        return -1;
    }
    int64_t pos = base + off;
    if (pos < 0) {
        return -1;
    }
    o->offset = (uint64_t)pos;
    return pos;
}

int finte_proc_fd_size(fproc_t *p, int fd, uint64_t *size)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || !size) {
        return -1;
    }
    *size = e->ofd->size;
    return 0;
}

int finte_proc_path_stat(fproc_t *p, const char *path, fdfs_stat_t *out)
{
    if (!p || !p->flow) {
        return -1;
    }
    return finte_path_stat_flow(p->flow, path, out);
}

int finte_proc_fd_stat(fproc_t *p, int fd, fdfs_stat_t *out)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || !out || e->ofd->deleted) {
        return -1;
    }
    if (e->ofd->kind == FPROC_FD_CONSOLE) {
        finte_memset(out, 0, sizeof(*out));
        out->mode = FDISK_MODE_FILE;
        out->perm = 0620;
        return 0;
    }
    if (e->ofd->kind == FPROC_FD_PIPE) {
        finte_memset(out, 0, sizeof(*out));
        out->mode = FDISK_MODE_FILE;
        out->perm = 0600;
        return 0;
    }
    if (e->ofd->kind == FPROC_FD_INITRD) {
        finte_memset(out, 0, sizeof(*out));
        out->size = e->ofd->size;
        out->mode = FDISK_MODE_FILE;
        out->perm = 0644;
        return 0;
    }
    if (e->ofd->kind == FPROC_FD_FILE) {
        return finte_file_handle_stat(e->ofd->handle, out) == 0 ? 0 : -1;
    }
    return -1;
}

static int fd_read_at(fproc_t *p, ffd_t *e, uint64_t offset, void *dst,
                      size_t len)
{
    (void)p;
    ffile_desc_t *o = e ? e->ofd : NULL;
    if (!o) {
        return -1;
    }
    if (o->kind == FPROC_FD_INITRD) {
        if (offset >= o->size) {
            return 0;
        }
        size_t n = (size_t)(o->size - offset);
        if (n > len) {
            n = len;
        }
        finte_memcpy(dst, o->data + offset, n);
        return (int)n;
    }
    if (o->kind == FPROC_FD_SOCKET) {
        if (o->sock <= 0) {
            return -1;
        }
        if (o->sock_type == 2) {
            uint32_t timeout = o->sock_nonblock ? 0 : 5000;
            int n = finte_net_udp_recv(o->sock, dst, len, NULL, timeout);
            return n < 0 ? -1 : n;
        }
        int n = finte_net_tcp_recv(o->sock, dst, len, 5000);
        return n < 0 ? -1 : n;
    }
    if (o->kind == FPROC_FD_FILE) {
        uint8_t bounce[256];
        size_t total = 0;
        while (total < len) {
            size_t chunk = len - total;
            if (chunk > sizeof(bounce)) {
                chunk = sizeof(bounce);
            }
            int64_t r = finte_file_handle_read_at(o->handle, offset + total,
                                                  bounce, chunk);
            if (r < 0) {
                return total ? (int)total : -1;
            }
            if (r == 0) {
                break;
            }
            finte_memcpy((uint8_t *)dst + total, bounce, (size_t)r);
            total += (size_t)r;
            if ((size_t)r < chunk) {
                break;
            }
        }
        return (int)total;
    }
    return -1;
}

static int console_read(fproc_t *p, void *dst, size_t len)
{
    if (len == 0) {
        return 0;
    }
    if (proc_wait_interrupted(p)) {
        return -1;
    }
    if (g_console_pos >= g_console_len) {
        g_console_pos = 0;
        g_console_len = 0;
        fflow_t *f = finte_flow_current();
        for (;;) {
            if (proc_wait_interrupted(p)) {
                return -1;
            }
            int c = hal_console_trykey();
            if (c < 0) {
                if (f) {
                    finte_flow_sleep(f, 1000000ull);
                } else {
                    hal_idle(1000000ull);
                }
                continue;
            }
            if (c == '\r') {
                c = '\n';
            }
            if (c == 4 && g_console_len == 0) {
                return 0; /* Ctrl-D on an empty line: EOF */
            }
            if (c == '\n') {
                hal_console_write_raw("\n", 1);
                g_console_line[g_console_len++] = '\n';
                break;
            }
            if (c == '\b' || c == 0x7f) {
                if (g_console_len > 0) {
                    g_console_len--;
                    hal_console_write_raw("\b \b", 3);
                }
                continue;
            }
            if (c == 3) {
                hal_console_write_raw("^C\n", 3);
                g_console_len = 0;
                g_console_line[g_console_len++] = '\n';
                break;
            }
            if (c >= 32 && c < 127 &&
                g_console_len + 1u < sizeof(g_console_line)) {
                char ch = (char)c;
                g_console_line[g_console_len++] = ch;
                hal_console_write_raw(&ch, 1);
            }
        }
    }
    size_t avail = g_console_len - g_console_pos;
    if (avail > len) {
        avail = len;
    }
    finte_memcpy(dst, g_console_line + g_console_pos, avail);
    g_console_pos += (uint32_t)avail;
    return (int)avail;
}

void finte_proc_pipe_remove_thread(fthread_t *t)
{
    if (!t) {
        return;
    }
    uint64_t flags = proc_lock();
    for (int i = 0; i < FPROC_MAX_PIPES; i++) {
        if (g_pipes[i].used) {
            pipe_waiter_remove(&g_pipes[i], t);
        }
    }
    t->pipe_next = NULL;
    proc_unlock(flags);
}

fthread_t *finte_proc_current_thread(fflow_t *f)
{
    fthread_t *t = finte_thread_current();
    if (f && t && t->flow == f) {
        return t;
    }
    return f ? f->thread : NULL;
}

static fthread_t *proc_current_thread(fflow_t *f)
{
    return finte_proc_current_thread(f);
}

static int pipe_read_flow(fflow_t *f, ffile_desc_t *o, void *dst, size_t len)
{
    if (!o || o->kind != FPROC_FD_PIPE || o->pipe_end != 0) {
        return -1;
    }
    for (;;) {
        fthread_t *t = proc_current_thread(f);
        fthread_t *wake_writers = NULL;
        uint64_t flags = proc_lock();
        fpipe_t *pipe = pipe_at(o->pipe_id);
        if (!pipe || !pipe->used) {
            proc_unlock(flags);
            return -1;
        }
        if (pipe->len > 0) {
            int before = (int)pipe->len;
            int n = pipe_read_bytes(pipe, dst, len);
            if (n > 0 && before == FPROC_PIPE_BYTES) {
                wake_writers = pipe_take_waiters(&pipe->write_waiters);
            }
            proc_unlock(flags);
            pipe_wake_chain(wake_writers);
            return n;
        }
        if (pipe->writers == 0) {
            proc_unlock(flags);
            return 0;
        }
        if (!f || !t || !t->ctx) {
            proc_unlock(flags);
            return -1;
        }
        t->pipe_next = NULL;
        pipe_waiter_add(&pipe->read_waiters, t);
        finte_sched_sleep_block_thread(t, hal_now_ns() + (1ull << 62));
        proc_unlock(flags);

        finte_flow_wait_scheduled(f);

        flags = proc_lock();
        fpipe_t *pipe_after = pipe_at(o->pipe_id);
        if (pipe_after) {
            pipe_waiter_remove(pipe_after, t);
        }
        proc_unlock(flags);
        fproc_t *proc = (f->user) ? (fproc_t *)f->user : NULL;
        if (f->abort || proc_wait_interrupted(proc)) {
            return -1;
        }
    }
}

static int fd_read(fproc_t *p, int fd, void *dst, size_t len)
{
    ffd_t *e = fd_at(p, fd);
    if (!e) {
        return -1;
    }
    if (e->ofd->kind == FPROC_FD_CONSOLE) {
        if (!proc_console_allowed(p, FINTE_R_READ)) {
            return -1;
        }
        return console_read(p, dst, len);
    }
    if (e->ofd->kind == FPROC_FD_PIPE) {
        ffile_desc_t *o = e->ofd;
        ofd_ref(o);
        int r = pipe_read_flow(finte_flow_current(), o, dst, len);
        ofd_unref(o);
        return r;
    }
    int n = fd_read_at(p, e, e->ofd->offset, dst, len);
    if (n > 0) {
        e->ofd->offset += (uint64_t)n;
    }
    return n;
}

static int pipe_write_flow(fflow_t *f, ffile_desc_t *o, const void *src,
                           size_t len)
{
    if (!o || o->kind != FPROC_FD_PIPE || o->pipe_end != 1) {
        return -1;
    }
    for (;;) {
        fthread_t *t = proc_current_thread(f);
        fthread_t *wake_readers = NULL;
        uint64_t flags = proc_lock();
        fpipe_t *pipe = pipe_at(o->pipe_id);
        if (!pipe || !pipe->used) {
            proc_unlock(flags);
            return -1;
        }
        if (pipe->readers == 0) {
            proc_unlock(flags);
            return -1;
        }
        if (pipe->len < FPROC_PIPE_BYTES) {
            int before = (int)pipe->len;
            int n = pipe_write_bytes(pipe, src, len);
            if (n > 0 && before == 0) {
                wake_readers = pipe_take_waiters(&pipe->read_waiters);
            }
            proc_unlock(flags);
            pipe_wake_chain(wake_readers);
            return n;
        }
        if (!f || !t || !t->ctx) {
            proc_unlock(flags);
            return -1;
        }
        t->pipe_next = NULL;
        pipe_waiter_add(&pipe->write_waiters, t);
        finte_sched_sleep_block_thread(t, hal_now_ns() + (1ull << 62));
        proc_unlock(flags);

        finte_flow_wait_scheduled(f);

        flags = proc_lock();
        fpipe_t *pipe_after = pipe_at(o->pipe_id);
        if (pipe_after) {
            pipe_waiter_remove(pipe_after, t);
        }
        proc_unlock(flags);
        fproc_t *proc = (f->user) ? (fproc_t *)f->user : NULL;
        if (f->abort || proc_wait_interrupted(proc)) {
            return -1;
        }
    }
}

static int fd_write(fproc_t *p, int fd, const void *src, size_t len)
{
    ffd_t *e = fd_at(p, fd);
    if (!e) {
        return -1;
    }
    ffile_desc_t *o = e->ofd;
    if (o->kind == FPROC_FD_CONSOLE) {
        if (!proc_console_allowed(p, FINTE_R_WRITE)) {
            return -1;
        }
        hal_console_write((const char *)src, len);
        return (int)len;
    }
    if (o->kind == FPROC_FD_SOCKET) {
        if (o->sock <= 0) {
            return -1;
        }
        if (o->sock_type == 2) {
            int n = o->sock_family == 6
                        ? finte_net_udp_send6(o->sock, NULL, 0, src, len)
                        : finte_net_udp_send(o->sock, 0, 0, src, len);
            return n < 0 ? -1 : n;
        }
        int n = finte_net_tcp_send(o->sock, src, len, 5000);
        return n < 0 ? -1 : n;
    }
    if (o->kind == FPROC_FD_PIPE) {
        ofd_ref(o);
        int r = pipe_write_flow(finte_flow_current(), o, src, len);
        ofd_unref(o);
        return r;
    }
    if (o->kind == FPROC_FD_FILE) {
        uint8_t bounce[256];
        size_t total = 0;
        while (total < len) {
            size_t chunk = len - total;
            if (chunk > sizeof(bounce)) {
                chunk = sizeof(bounce);
            }
            finte_memcpy(bounce, (const uint8_t *)src + total, chunk);
            int64_t r = finte_file_handle_write_at(
                o->handle, o->offset + total, bounce, chunk);
            if (r != (int64_t)chunk) {
                return total ? (int)total : -1;
            }
            total += chunk;
        }
        o->offset += total;
        if (o->offset > o->size) {
            o->size = o->offset;
        }
        return (int)total;
    }
    return -1;
}

static uint64_t proc_user_page(fproc_t *p, uint64_t page, int write)
{
    if (!p || !p->space) {
        return 0;
    }
    uint64_t pa = finte_as_translate(p->space, page, write);
    if (pa) {
        return pa;
    }
    if (finte_proc_page_fault(p, page, write) == 0) {
        pa = finte_as_translate(p->space, page, write);
    }
    if (pa) {
        return pa;
    }
    if (write) {
        uint64_t rpa = finte_as_translate(p->space, page, 0);
        if (rpa && (finte_cow_prot(rpa) & FPROC_PROT_WRITE) &&
            finte_as_cow_fault(p->space, page, 1) == 0) {
            return finte_as_translate(p->space, page, 1);
        }
    }
    return 0;
}

static int proc_user_range(fproc_t *p, uint64_t uva, size_t len, int write)
{
    if (!p || !p->space || len == 0) {
        return p && p->space ? 0 : -1;
    }
    if (uva + len < uva || uva + len > FPROC_USER_LIMIT) {
        return -1;
    }
    for (uint64_t page = uva & ~0xFFFull; page < uva + len; page += 4096u) {
        if (!proc_user_page(p, page, write)) {
            return -1;
        }
    }
    return 0;
}

static int proc_copy_in(fproc_t *p, void *dst, uint64_t uva, size_t len)
{
    if (proc_user_range(p, uva, len, 0) != 0) {
        return -1;
    }
    while (len) {
        uint64_t page = uva & ~0xFFFull;
        uint64_t pa = proc_user_page(p, page, 0);
        size_t off = (size_t)(uva - page);
        size_t chunk = 4096u - off;
        if (chunk > len) {
            chunk = len;
        }
        finte_memcpy(dst, (const void *)(uintptr_t)(pa + off), chunk);
        dst = (uint8_t *)dst + chunk;
        uva += chunk;
        len -= chunk;
    }
    return 0;
}

static int proc_copy_out(fproc_t *p, uint64_t uva, const void *src,
                         size_t len)
{
    if (proc_user_range(p, uva, len, 1) != 0) {
        return -1;
    }
    while (len) {
        uint64_t page = uva & ~0xFFFull;
        uint64_t pa = proc_user_page(p, page, 1);
        if (!pa) {
            return -1;
        }
        size_t off = (size_t)(uva - page);
        size_t chunk = 4096u - off;
        if (chunk > len) {
            chunk = len;
        }
        finte_memcpy((void *)(uintptr_t)(pa + off), src, chunk);
        src = (const uint8_t *)src + chunk;
        uva += chunk;
        len -= chunk;
    }
    return 0;
}

int finte_user_copy_in(fflow_t *f, void *dst, uint64_t uva, size_t len)
{
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    return proc_copy_in(p, dst, uva, len);
}

int finte_user_copy_out(fflow_t *f, uint64_t uva, const void *src, size_t len)
{
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    return proc_copy_out(p, uva, src, len);
}

int finte_user_range_ok(fflow_t *f, uint64_t uva, uint64_t len, int write)
{
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    if (len > (uint64_t)(size_t)-1) {
        return -1;
    }
    return proc_user_range(p, uva, (size_t)len, write);
}

static int proc_sockaddr(fproc_t *p, uint64_t uva, uint64_t len,
                         fnet_peer_t *out)
{
    if (!p || !out || len < 8 || len > 28) {
        return -1;
    }
    uint8_t sa[28];
    finte_memset(sa, 0, sizeof(sa));
    if (proc_copy_in(p, sa, uva, (size_t)len) != 0) {
        return -1;
    }
    finte_memset(out, 0, sizeof(*out));
    out->family = (uint8_t)(sa[0] | (sa[1] << 8));
    out->port = (uint16_t)(((uint16_t)sa[2] << 8) | sa[3]);
    if (out->family == 2) { /* AF_INET */
        out->addr.v4 = ((uint32_t)sa[4] << 24) | ((uint32_t)sa[5] << 16) |
                       ((uint32_t)sa[6] << 8) | sa[7];
        return 0;
    }
    if (out->family == 10) { /* AF_INET6 */
        if (len < 28) {
            return -1;
        }
        finte_memcpy(out->addr.v6, sa + 8, FNET_IP6_LEN);
        out->scope = (uint32_t)sa[24] | ((uint32_t)sa[25] << 8) |
                     ((uint32_t)sa[26] << 16) | ((uint32_t)sa[27] << 24);
        return 0;
    }
    return -1;
}

static uint32_t proc_sockaddr_bytes(const fnet_peer_t *peer, uint8_t *sa)
{
    if (!peer || !sa) {
        return 0;
    }
    finte_memset(sa, 0, 28);
    if (peer->family == 10) {
        sa[0] = 10;
        sa[1] = 0;
        sa[2] = (uint8_t)(peer->port >> 8);
        sa[3] = (uint8_t)peer->port;
        finte_memcpy(sa + 8, peer->addr.v6, FNET_IP6_LEN);
        sa[24] = (uint8_t)peer->scope;
        sa[25] = (uint8_t)(peer->scope >> 8);
        sa[26] = (uint8_t)(peer->scope >> 16);
        sa[27] = (uint8_t)(peer->scope >> 24);
        return 28;
    }
    sa[0] = 2;
    sa[1] = 0;
    sa[2] = (uint8_t)(peer->port >> 8);
    sa[3] = (uint8_t)peer->port;
    sa[4] = (uint8_t)(peer->addr.v4 >> 24);
    sa[5] = (uint8_t)(peer->addr.v4 >> 16);
    sa[6] = (uint8_t)(peer->addr.v4 >> 8);
    sa[7] = (uint8_t)peer->addr.v4;
    return 16;
}

static int proc_write_sockaddr(fproc_t *p, uint64_t uva, uint64_t alen_uva,
                               const fnet_peer_t *peer)
{
    if (!p || !peer) {
        return -1;
    }
    uint8_t sa[28];
    uint32_t alen = proc_sockaddr_bytes(peer, sa);
    if (!alen) {
        return -1;
    }
    if (uva && proc_copy_out(p, uva, sa, alen) != 0) {
        return -1;
    }
    if (alen_uva && proc_copy_out(p, alen_uva, &alen, sizeof(alen)) != 0) {
        return -1;
    }
    return 0;
}

int finte_proc_socket(fproc_t *p, int domain, int type, int protocol)
{
    if (!p || (domain != 2 && domain != 10) || protocol != 0) {
        return FINTE_ERR_INVAL;
    }
    int base = type & 0xF;
    if ((base != 1 && base != 2) ||
        (type & ~(0xF | 0x800 | 0x80000)) != 0) {
        return FINTE_ERR_INVAL;
    }
    if (finte_net_init() != 0) {
        return FINTE_ERR_NOENT;
    }
    ffile_desc_t *o = ofd_alloc(FPROC_FD_SOCKET);
    if (!o) {
        return FINTE_ERR_LIMIT;
    }
    o->flags = 2; /* read/write */
    o->sock_type = (uint8_t)base;
    o->sock_family = domain == 10 ? 6 : 4;
    o->sock_nonblock = (type & 0x800) ? 1 : 0;
    if (base == 2) {
        int s = o->sock_family == 6 ? finte_net_udp_open6()
                                    : finte_net_udp_open();
        if (s <= 0) {
            ofd_unref(o);
            return s < 0 ? s : FINTE_ERR_LIMIT;
        }
        o->sock = s;
        (void)finte_net_udp_nonblock(s, o->sock_nonblock);
    }
    int fd = fd_alloc(p, 3);
    if (fd < 0) {
        ofd_unref(o);
        return FINTE_ERR_LIMIT;
    }
    if (fd_bind(p, fd, o,
                (type & 0x80000) ? FPROC_FD_CLOEXEC : 0) != 0) {
        ofd_unref(o);
        return FINTE_ERR_LIMIT;
    }
    return fd;
}

int finte_proc_socket_connect(fproc_t *p, int fd, uint64_t addr_uva,
                              uint64_t addrlen)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET) {
        return FINTE_ERR_INVAL;
    }
    fnet_peer_t peer;
    if (proc_sockaddr(p, addr_uva, addrlen, &peer) != 0 ||
        peer.port == 0 ||
        (peer.family == 2 && peer.addr.v4 == 0) ||
        (peer.family == 10 && fnet_ip6_is_unspecified(peer.addr.v6)) ||
        (peer.family != 2 && peer.family != 10) ||
        (int)(peer.family == 10 ? 6 : 4) != e->ofd->sock_family) {
        return FINTE_ERR_INVAL;
    }
    if (e->ofd->sock_type == 2) {
        if (e->ofd->sock <= 0) {
            int s = e->ofd->sock_family == 6 ? finte_net_udp_open6()
                                            : finte_net_udp_open();
            if (s <= 0) {
                return s < 0 ? s : FINTE_ERR_LIMIT;
            }
            e->ofd->sock = s;
        }
        if (e->ofd->sock_family == 6) {
            return finte_net_udp_connect6(e->ofd->sock, peer.addr.v6,
                                           peer.port);
        }
        return finte_net_udp_connect(e->ofd->sock, peer.addr.v4, peer.port);
    }
    if (e->ofd->sock_type != 1) {
        return FINTE_ERR_INVAL;
    }
    if (e->ofd->sock > 0) {
        finte_net_tcp_close(e->ofd->sock);
        e->ofd->sock = 0;
    }
    int s = e->ofd->sock_family == 6
                ? finte_net_tcp_connect6(peer.addr.v6, peer.port, 5000)
                : finte_net_tcp_connect(peer.addr.v4, peer.port, 5000);
    if (s <= 0) {
        return FINTE_ERR_IO;
    }
    e->ofd->sock = s;
    e->ofd->offset = 0;
    return 0;
}

int finte_proc_socket_bind(fproc_t *p, int fd, uint64_t addr_uva,
                           uint64_t addrlen)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET) {
        return FINTE_ERR_INVAL;
    }
    fnet_peer_t peer;
    if (proc_sockaddr(p, addr_uva, addrlen, &peer) != 0 ||
        (peer.family != 2 && peer.family != 10) ||
        (int)(peer.family == 10 ? 6 : 4) != e->ofd->sock_family) {
        return FINTE_ERR_INVAL;
    }
    if (e->ofd->sock_type == 2) {
        if (e->ofd->sock <= 0) {
            return FINTE_ERR_INVAL;
        }
        return finte_net_udp_bind(e->ofd->sock, peer.port);
    }
    if (e->ofd->sock_type != 1) {
        return FINTE_ERR_INVAL;
    }
    if (e->ofd->sock <= 0) {
        int s = e->ofd->sock_family == 6 ? finte_net_tcp_open6()
                                        : finte_net_tcp_open();
        if (s <= 0) {
            return s < 0 ? s : FINTE_ERR_LIMIT;
        }
        e->ofd->sock = s;
    }
    if (e->ofd->sock_family == 6) {
        return finte_net_tcp_bind6(e->ofd->sock, peer.addr.v6, peer.port);
    }
    return finte_net_tcp_bind(e->ofd->sock, peer.addr.v4, peer.port);
}

int finte_proc_socket_listen(fproc_t *p, int fd, int backlog)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET ||
        e->ofd->sock_type != 1) {
        return FINTE_ERR_INVAL;
    }
    if (e->ofd->sock <= 0) {
        int s = e->ofd->sock_family == 6 ? finte_net_tcp_open6()
                                        : finte_net_tcp_open();
        if (s <= 0) {
            return s < 0 ? s : FINTE_ERR_LIMIT;
        }
        e->ofd->sock = s;
    }
    return finte_net_tcp_listen(e->ofd->sock, backlog);
}

int finte_proc_socket_accept(fproc_t *p, int fd, uint64_t addr_uva,
                             uint64_t addrlen_uva, int flags)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET ||
        e->ofd->sock_type != 1 || e->ofd->sock <= 0 ||
        (flags & ~(0x800 | 0x80000)) != 0) {
        return FINTE_ERR_INVAL;
    }
    if (addr_uva && !addrlen_uva) {
        return FINTE_ERR_INVAL;
    }
    fnet_peer_t peer;
    int s = finte_net_tcp_accept(e->ofd->sock, &peer,
                                 e->ofd->sock_nonblock ? 0 : 5000);
    if (s <= 0) {
        return s < 0 ? s : FINTE_ERR_LIMIT;
    }
    if (addr_uva &&
        proc_write_sockaddr(p, addr_uva, addrlen_uva, &peer) != 0) {
        finte_net_tcp_close(s);
        return FINTE_ERR_INVAL;
    }
    ffile_desc_t *o = ofd_alloc(FPROC_FD_SOCKET);
    if (!o) {
        finte_net_tcp_close(s);
        return FINTE_ERR_LIMIT;
    }
    o->flags = 2;
    o->sock_type = 1;
    o->sock = s;
    o->sock_family = e->ofd->sock_family;
    o->sock_nonblock = (flags & 0x800) ? 1 : 0;
    int nfd = fd_alloc(p, 3);
    if (nfd < 0) {
        ofd_unref(o);
        return FINTE_ERR_LIMIT;
    }
    if (fd_bind(p, nfd, o,
                (flags & 0x80000) ? FPROC_FD_CLOEXEC : 0) != 0) {
        ofd_unref(o);
        return FINTE_ERR_LIMIT;
    }
    return nfd;
}

int finte_proc_socket_sendto(fproc_t *p, int fd, uint64_t buf_uva,
                             uint64_t len, uint64_t flags,
                             uint64_t addr_uva, uint64_t addrlen)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET ||
        e->ofd->sock_type != 2 || e->ofd->sock <= 0 ||
        (flags & ~0x4000u) != 0 || len > FNET_MTU - 28) {
        return FINTE_ERR_INVAL; /* 0x4000 = MSG_NOSIGNAL */
    }
    uint8_t tmp[FNET_MTU - 28];
    if (len && proc_copy_in(p, tmp, buf_uva, (size_t)len) != 0) {
        return FINTE_ERR_INVAL;
    }
    fnet_peer_t peer;
    finte_memset(&peer, 0, sizeof(peer));
    if (addr_uva) {
        if (proc_sockaddr(p, addr_uva, addrlen, &peer) != 0 ||
            (peer.family != 2 && peer.family != 10) ||
            (int)(peer.family == 10 ? 6 : 4) != e->ofd->sock_family) {
            return FINTE_ERR_INVAL;
        }
    }
    if (e->ofd->sock_family == 6) {
        return finte_net_udp_send6(e->ofd->sock,
                                   addr_uva ? peer.addr.v6 : NULL,
                                   peer.port, tmp, (size_t)len);
    }
    return finte_net_udp_send(e->ofd->sock, peer.addr.v4, peer.port, tmp,
                              (size_t)len);
}

int finte_proc_socket_recvfrom(fproc_t *p, int fd, uint64_t buf_uva,
                               uint64_t len, uint64_t flags,
                               uint64_t addr_uva, uint64_t addrlen_uva)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET ||
        e->ofd->sock_type != 2 || e->ofd->sock <= 0 || flags != 0) {
        return FINTE_ERR_INVAL;
    }
    uint8_t tmp[FNET_MTU - 28];
    size_t cap = len;
    if (cap > sizeof(tmp)) {
        cap = sizeof(tmp);
    }
    fnet_peer_t src;
    uint32_t timeout = e->ofd->sock_nonblock ? 0 : 5000;
    int n = finte_net_udp_recv(e->ofd->sock, tmp, cap, &src, timeout);
    if (n < 0) {
        return n;
    }
    if (n && proc_copy_out(p, buf_uva, tmp, (size_t)n) != 0) {
        return FINTE_ERR_INVAL;
    }
    if (addr_uva &&
        proc_write_sockaddr(p, addr_uva, addrlen_uva, &src) != 0) {
        return FINTE_ERR_INVAL;
    }
    return n;
}

typedef struct proc_msghdr {
    uint64_t msg_name;
    uint32_t msg_namelen;
    uint32_t pad0;
    uint64_t msg_iov;
    uint64_t msg_iovlen;
    uint64_t msg_control;
    uint64_t msg_controllen;
    int32_t msg_flags;
    int32_t pad1;
} proc_msghdr_t;

typedef struct proc_iovec {
    uint64_t base;
    uint64_t len;
} proc_iovec_t;

int finte_proc_socket_recvmsg(fproc_t *p, int fd, uint64_t msg_uva,
                              uint64_t flags)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET ||
        e->ofd->sock_type != 2 || e->ofd->sock <= 0 || flags != 0) {
        return FINTE_ERR_INVAL;
    }
    proc_msghdr_t mh;
    if (proc_copy_in(p, &mh, msg_uva, sizeof(mh)) != 0 ||
        mh.msg_iovlen == 0 || mh.msg_iovlen > 8) {
        return FINTE_ERR_INVAL;
    }
    proc_iovec_t iov[8];
    size_t total = 0;
    for (uint32_t i = 0; i < (uint32_t)mh.msg_iovlen; i++) {
        if (proc_copy_in(p, &iov[i],
                         mh.msg_iov + (uint64_t)i * sizeof(proc_iovec_t),
                         sizeof(proc_iovec_t)) != 0) {
            return FINTE_ERR_INVAL;
        }
        if (iov[i].len > FNET_MTU - 28 - total) {
            total = FNET_MTU - 28;
        } else {
            total += (size_t)iov[i].len;
        }
    }
    uint8_t tmp[FNET_MTU - 28];
    if (total > sizeof(tmp)) {
        total = sizeof(tmp);
    }
    fnet_peer_t src;
    uint32_t timeout = e->ofd->sock_nonblock ? 0 : 5000;
    int n = finte_net_udp_recv(e->ofd->sock, tmp, total, &src, timeout);
    if (n < 0) {
        return n;
    }
    size_t copied = 0;
    for (uint32_t i = 0; i < (uint32_t)mh.msg_iovlen && copied < (size_t)n;
         i++) {
        size_t chunk = (size_t)iov[i].len;
        if (chunk > (size_t)n - copied) {
            chunk = (size_t)n - copied;
        }
        if (chunk && proc_copy_out(p, iov[i].base, tmp + copied,
                                   chunk) != 0) {
            return FINTE_ERR_INVAL;
        }
        copied += chunk;
    }
    uint32_t alen = 0;
    if (mh.msg_name) {
        uint8_t sa[28];
        uint32_t nlen = proc_sockaddr_bytes(&src, sa);
        alen = mh.msg_namelen < nlen ? mh.msg_namelen : nlen;
        if (alen && proc_copy_out(p, mh.msg_name, sa, alen) != 0) {
            return FINTE_ERR_INVAL;
        }
    }
    mh.msg_namelen = alen;
    mh.msg_controllen = 0;
    mh.msg_flags = 0;
    if (proc_copy_out(p, msg_uva, &mh, sizeof(mh)) != 0) {
        return FINTE_ERR_INVAL;
    }
    return n;
}

int finte_proc_socket_readable(fproc_t *p, int fd)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET) {
        return -1;
    }
    if (e->ofd->sock_type == 2 && e->ofd->sock > 0) {
        return finte_net_udp_readable(e->ofd->sock);
    }
    if (e->ofd->sock_type == 1 && e->ofd->sock > 0) {
        return finte_net_tcp_readable(e->ofd->sock);
    }
    return 1;
}

int finte_proc_socket_nonblock(fproc_t *p, int fd)
{
    ffd_t *e = fd_at(p, fd);
    if (!e || e->ofd->kind != FPROC_FD_SOCKET) {
        return -1;
    }
    return e->ofd->sock_nonblock ? 1 : 0;
}

#if defined(FINTE_ARCH_X86_64)
static int linux_stack_bytes(fproc_t *p, uint64_t *cur, const void *src,
                             size_t len, uint64_t *va)
{
    if (!p || !cur || len > 4096) {
        return -1;
    }
    if (*cur < p->stack_top - FPROC_STACK_BYTES + 64u) {
        return -1;
    }
    uint64_t at = (*cur - len) & ~0x7ull;
    if (at < p->stack_top - FPROC_STACK_BYTES + 64u) {
        return -1;
    }
    if (proc_copy_out(p, at, src, len) != 0) {
        return -1;
    }
    *cur = at;
    if (va) {
        *va = at;
    }
    return 0;
}

/* Build the x86_64 SysV/Linux initial stack: strings, then
 * argc/argv/envp/auxv. AT_PHDR points at the mapped program headers because
 * musl's static-pie self-relocator derives the load bias from them. */
static int proc_setup_linux_stack(fproc_t *p, const char *name,
                                  char *const argv[], int argc,
                                  char *const envp[], int envc,
                                  uint64_t at_base, uint64_t entry,
                                  uint64_t phdr, uint16_t phentsize,
                                  uint16_t phnum)
{
    if (!p || !name || argc < 0 || argc > 16 || envc < 0 || envc > 16) {
        return -1;
    }
    uint64_t cur = p->stack_top - 16u;
    uint64_t execfn = 0;
    uint64_t platform = 0;
    uint64_t random = 0;
    uint64_t argv_va[16];
    uint64_t env_va[16];
    if (argc == 0) {
        argc = 1;
        argv_va[0] = 0;
        if (linux_stack_bytes(p, &cur, name, finte_strlen(name) + 1u,
                              &argv_va[0]) != 0) {
            return -1;
        }
    } else {
        for (int i = 0; i < argc; i++) {
            const char *s = (argv && argv[i]) ? argv[i] : "";
            if (linux_stack_bytes(p, &cur, s, finte_strlen(s) + 1u,
                                  &argv_va[i]) != 0) {
                return -1;
            }
        }
    }
    for (int i = 0; i < envc; i++) {
        const char *s = (envp && envp[i]) ? envp[i] : "";
        if (linux_stack_bytes(p, &cur, s, finte_strlen(s) + 1u,
                              &env_va[i]) != 0) {
            return -1;
        }
    }
    if (linux_stack_bytes(p, &cur, name, finte_strlen(name) + 1u, &execfn) != 0) {
        return -1;
    }
    static const char machine[] = "x86_64";
    if (linux_stack_bytes(p, &cur, machine, sizeof(machine), &platform) != 0) {
        return -1;
    }
    uint8_t rnd[16];
    for (int i = 0; i < 16; i++) {
        finte_core.rng ^= finte_core.rng << 13;
        finte_core.rng ^= finte_core.rng >> 17;
        finte_core.rng ^= finte_core.rng << 5;
        rnd[i] = (uint8_t)(finte_core.rng >> 24);
    }
    if (linux_stack_bytes(p, &cur, rnd, sizeof(rnd), &random) != 0) {
        return -1;
    }

    uint64_t vals[128];
    uint32_t n = 0;
    vals[n++] = (uint64_t)argc;
    for (int i = 0; i < argc; i++) {
        vals[n++] = argv_va[i];
    }
    vals[n++] = 0;       /* argv NULL */
    for (int i = 0; i < envc; i++) {
        vals[n++] = env_va[i];
    }
    vals[n++] = 0;       /* envp NULL */
#define LX_AUX(tag, value) \
    do {                    \
        vals[n++] = (tag);  \
        vals[n++] = (value);\
    } while (0)
    LX_AUX(3, phdr);                 /* AT_PHDR */
    LX_AUX(4, phentsize);            /* AT_PHENT */
    LX_AUX(5, phnum);                /* AT_PHNUM */
    LX_AUX(6, 4096);                 /* AT_PAGESZ */
    LX_AUX(7, at_base);              /* AT_BASE */
    LX_AUX(8, 0);                    /* AT_FLAGS */
    LX_AUX(9, entry);                /* AT_ENTRY */
    LX_AUX(11, 0);                   /* AT_UID */
    LX_AUX(12, 0);                   /* AT_EUID */
    LX_AUX(13, 0);                   /* AT_GID */
    LX_AUX(14, 0);                   /* AT_EGID */
    LX_AUX(15, platform);            /* AT_PLATFORM */
    LX_AUX(16, 0);                   /* AT_HWCAP */
    LX_AUX(17, 100);                 /* AT_CLKTCK */
    LX_AUX(23, 0);                   /* AT_SECURE */
    LX_AUX(25, random);              /* AT_RANDOM */
    LX_AUX(31, execfn);              /* AT_EXECFN */
    LX_AUX(33, 0);                   /* AT_SYSINFO_EHDR (no vDSO) */
#undef LX_AUX
    vals[n++] = 0; /* AT_NULL */
    vals[n++] = 0;
    if (n > FINTE_ARRAY_SIZE(vals)) {
        return -1;
    }
    uint64_t sp = (cur - (uint64_t)n * 8u) & ~0xFull;
    if (sp < p->stack_top - FPROC_STACK_BYTES) {
        return -1;
    }
    if (proc_copy_out(p, sp, vals, (size_t)n * 8u) != 0) {
        return -1;
    }
    p->entry_sp = sp;
    p->linux_brk = FPROC_LINUX_BRK_BASE;
    p->linux_brk_end = FPROC_LINUX_BRK_BASE;
    return 0;
}

#endif

static void user_process_entry(fflow_t *f)
{
    fproc_t *p = f ? (fproc_t *)f->user : NULL;
    fthread_t *t = f ? finte_proc_current_thread(f) : NULL;
    if (!p || !t || !t->ctx) {
        finte_flow_exit(f, 1);
    }
    fhal_ctx_t *ctx = t->ctx;
    ctx->addr_space = finte_as_root(p->space);
    finte_as_switch(p->space);
    uint64_t kstack_top = (uint64_t)(uintptr_t)ctx->stack + ctx->stack_size;
    if (t->linux_frame_valid && fproc_arch()->enter_frame) {
        fproc_arch()->enter_frame(t->linux_frame, kstack_top);
    }
    uint64_t usp = p->entry_sp ? p->entry_sp : p->stack_top - 16u;
    fproc_arch()->enter_user(p->entry, usp, kstack_top);
}

static void user_thread_entry(fflow_t *f, void *arg)
{
    (void)arg;
    fthread_t *t = finte_thread_current();
    fproc_t *p = f ? (fproc_t *)f->user : NULL;
    if (!p || !p->space || !t || !t->ctx) {
        finte_flow_exit(f, 1);
    }
    fhal_ctx_t *ctx = t->ctx;
    ctx->addr_space = finte_as_root(p->space);
    finte_as_switch(p->space);
    uint64_t kstack_top = (uint64_t)(uintptr_t)ctx->stack + ctx->stack_size;
    fproc_arch()->enter_user_arg(t->user_entry, t->user_arg, t->user_stack,
                                 kstack_top);
    finte_flow_exit(f, 1);
}

static const fprogram_t g_user_program = {
    "user-process", user_process_entry, 1u << 20
};

static fmap_t *proc_find_map(fproc_t *p, uint64_t va, uint32_t *page_index)
{
    if (!p) {
        return NULL;
    }
    fmap_t *best = NULL;
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        fmap_t *m = &p->maps[i];
        if (!m->used || va < m->va || va >= m->va + m->len) {
            continue;
        }
        if (!best || m->len < best->len) {
            best = m;
        }
    }
    if (best && page_index) {
        *page_index = (uint32_t)((va - best->va) / 4096u);
    }
    return best;
}

static void proc_maps_release(fproc_t *p)
{
    if (!p) {
        return;
    }
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        fmap_t *m = &p->maps[i];
        if (!m->used) {
            continue;
        }
        for (uint32_t j = 0; j < m->page_count; j++) {
            if (m->swapped[j]) {
                swap_slot_put((int)m->swapped[j] - 1);
            }
        }
        if (m->kind == FPROC_MAP_FILE && finte_handle_valid(m->file)) {
            (void)finte_file_handle_close(m->file);
        }
        finte_memset(m, 0, sizeof(*m));
    }
}

static void proc_maps_clone(fproc_t *child, const fproc_t *parent)
{
    finte_memcpy(child->maps, parent->maps, sizeof(child->maps));
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        fmap_t *m = &child->maps[i];
        if (!m->used) {
            continue;
        }
        if (m->kind == FPROC_MAP_FILE && finte_handle_valid(m->file)) {
            finte_node_ref(m->file);
        }
        for (uint32_t j = 0; j < m->page_count; j++) {
            if (m->swapped[j]) {
                swap_slot_ref((int)m->swapped[j] - 1);
            }
        }
    }
}

static void proc_init_maps(fproc_t *p)
{
    proc_maps_release(p);
    finte_memset(p->maps, 0, sizeof(p->maps));
    /* Randomize the first anonymous mapping per process. The fixed code,
     * stack, shared and arena regions are unaffected. */
    uint64_t seed = hal_cycles() ^ ((uint64_t)p->pid << 32) ^
                    (uintptr_t)p;
    seed ^= seed >> 33;
    seed *= 0xff51afd7ed558ccdull;
    seed ^= seed >> 33;
    p->mmap_next = FPROC_MMAP_BASE + ((seed & 0x3FFull) * 4096ull);
}

static void proc_free_aux(fproc_t *p)
{
    if (p->fork_frame) {
        hal_pages_free(p->fork_frame, 4096);
        p->fork_frame = NULL;
    }
}

static void proc_thread_reset_signal_on_exec(fthread_t *t)
{
    if (!t) {
        return;
    }
    t->sig_frame_valid = 0;
    t->altstack_sp = 0;
    t->altstack_size = 0;
    t->altstack_flags = 2; /* SS_DISABLE */
    t->altstack_active = 0;
}

fproc_t *finte_proc_create(const char *name, const char *elf, uint32_t pid,
                           uint64_t shared_phys, fhandle_t chan,
                           uint32_t chan_rights, fhandle_t arena,
                           uint32_t arena_page, uint32_t arena_rights)
{
    fproc_t *p = proc_alloc();
    if (!p) {
        return NULL;
    }
    if (pid == 0) {
        pid = proc_alloc_pid();
    }
    if (pid == 0 || finte_proc_find(pid)) {
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    p->pid = pid;
    p->pgid = pid;
    p->thread_count = 1;
    p->next_tid = pid;
    p->uid = 0;
    p->euid = 0;
    p->suid = 0;
    p->gid = 0;
    p->egid = 0;
    p->sgid = 0;
    p->shared_phys = shared_phys;
    p->ipc_cap = -1;
    p->arena_cap = -1;
    finte_strlcpy(p->name, name, sizeof(p->name));
    p->space = finte_as_create();
    if (!p->space) {
        proc_free_aux(p);
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    proc_init_maps(p);
    if (proc_load_elf(p->space, NULL, elf, &p->entry) != 0 ||
        proc_map_stack_into(p->space, &p->stack_top) != 0) {
        finte_as_unref(p->space);
        proc_free_aux(p);
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    proc_stack_reset(p);
    if (shared_phys) {
        if (finte_as_map(p->space, FPROC_SHARED_VA, shared_phys,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            finte_as_unref(p->space);
            proc_free_aux(p);
            hal_pages_free(p, PROC_BYTES);
            return NULL;
        }
    }
    p->flow_handle = finte_flow_create_mode(name, &g_user_program, 1u << 20,
                                            FINTE_PERSONA_NATIVE,
                                            FINTE_FLOW_MODE_PARALLEL);
    if (!finte_handle_valid(p->flow_handle)) {
        finte_as_unref(p->space);
        proc_free_aux(p);
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    p->flow = finte_flow_lookup(p->flow_handle);
    if (!p->flow) {
        finte_node_unref(p->flow_handle);
        p->flow_handle = FINTE_HANDLE_NONE;
        finte_as_unref(p->space);
        proc_free_aux(p);
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    p->flow->user = p;
    p->cpu = p->flow->thread ? p->flow->thread->cpu : 0;
    if (p->flow->thread) {
        p->flow->thread->priority = 0;
        p->flow->thread->linux_tid = pid;
    }
    if (finte_handle_valid(chan) && chan_rights) {
        int slot = finte_cap_install(p->flow, chan, chan_rights);
        if (slot < 0) {
            finte_proc_destroy(p);
            return NULL;
        }
        p->ipc_cap = slot;
    }
    if (finte_handle_valid(arena) && arena_rights) {
        int slot = finte_cap_install_arena_pages(p->flow, arena, arena_page, 1,
                                                 arena_rights);
        if (slot < 0) {
            finte_proc_destroy(p);
            return NULL;
        }
        p->arena_cap = slot;
    }
    if (proc_fds_init(p) != 0) {
        finte_proc_destroy(p);
        return NULL;
    }
    proc_table_add(p);
    return p;
}

#if defined(FINTE_ARCH_X86_64)
/* One ring-3 process running a Linux-static ELF or a Linux 1.0 i386 a.out
 * with the Linux initial stack. */
static fproc_t *finte_proc_create_linux_args(const char *name, const char *elf,
                                             uint32_t pid, int argc,
                                             char *const argv[])
{
    fproc_t *p = proc_alloc();
    if (!p) {
        return NULL;
    }
    if (pid == 0) {
        pid = proc_alloc_pid();
    }
    if (pid == 0 || finte_proc_find(pid)) {
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    p->pid = pid;
    p->pgid = pid;
    p->thread_count = 1;
    p->next_tid = pid;
    p->uid = 0;
    p->euid = 0;
    p->suid = 0;
    p->gid = 0;
    p->egid = 0;
    p->sgid = 0;
    p->ipc_cap = -1;
    p->arena_cap = -1;
    finte_strlcpy(p->name, name, sizeof(p->name));
    p->space = finte_as_create();
    if (!p->space) {
        proc_free_aux(p);
        hal_pages_free(p, PROC_BYTES);
        return NULL;
    }
    proc_init_maps(p);
    uint64_t entry = 0;
    uint64_t main_entry = 0;
    uint64_t at_base = 0;
    uint64_t phdr = 0;
    uint16_t phentsize = 0;
    uint16_t phnum = 0;
    uint64_t aout_brk = 0;
    uint64_t aout_end_code = 0;
    int aout = proc_try_load_aout_linux(p->space, elf, &entry, &aout_brk,
                                        &aout_end_code);
    if (aout < 0) {
        goto fail_space;
    }
    if (aout == 1) {
        if (proc_map_compat_stack(p->space, &p->stack_top) != 0) {
            goto fail_space;
        }
        p->abi32 = 1;
        p->stack_low = p->stack_top - FPROC_COMPAT_STACK_BYTES;
        p->stack_limit = p->stack_low;
        p->entry = entry;
        p->linux_brk = aout_brk;
        p->linux_brk_end = (aout_brk + 4095u) & ~4095ull;
        p->linux_end_code = aout_end_code;
        if (proc_setup_linux32_stack(p, elf, argv, argc, NULL, 0) != 0) {
            goto fail_space;
        }
    } else {
        if (proc_load_elf_linux(p->space, NULL, elf, &entry, &main_entry,
                                &at_base, &phdr, &phentsize, &phnum) != 0 ||
            proc_map_stack_into(p->space, &p->stack_top) != 0) {
            goto fail_space;
        }
        proc_stack_reset(p);
        if (proc_setup_linux_stack(p, elf, argv, argc, NULL, 0, at_base,
                                   main_entry, phdr, phentsize, phnum) != 0) {
            goto fail_space;
        }
        p->entry = entry;
    }
    p->flow_handle = finte_flow_create_mode(name, &g_user_program, 1u << 20,
                                            FINTE_PERSONA_LINUX,
                                            FINTE_FLOW_MODE_PARALLEL);
    if (!finte_handle_valid(p->flow_handle)) {
        goto fail_space;
    }
    p->flow = finte_flow_lookup(p->flow_handle);
    if (!p->flow) {
        finte_node_unref(p->flow_handle);
        p->flow_handle = FINTE_HANDLE_NONE;
        goto fail_space;
    }
    p->flow->user = p;
    p->cpu = p->flow->thread ? p->flow->thread->cpu : 0;
    if (p->flow->thread) {
        p->flow->thread->priority = 0;
        p->flow->thread->linux_tid = pid;
        if (p->flow->thread->ctx) {
            p->flow->thread->ctx->fs_base = 0;
        }
    }
    if (proc_fds_init(p) != 0) {
        finte_proc_destroy(p);
        return NULL;
    }
    proc_table_add(p);
    return p;
fail_space:
    finte_as_unref(p->space);
    p->space = NULL;
    proc_free_aux(p);
    hal_pages_free(p, PROC_BYTES);
    return NULL;
}

#else
static fproc_t *finte_proc_create_linux_args(const char *name, const char *elf,
                                             uint32_t pid, int argc,
                                             char *const argv[])
{
    (void)name;
    (void)elf;
    (void)pid;
    (void)argc;
    (void)argv;
    return NULL;
}
#endif

#if defined(FINTE_ARCH_X86_64)
typedef struct linux_clone_init {
    const uint64_t *parent_frame;
    uint64_t child_stack;
    uint64_t tid;
    uint64_t clear_child_tid;
    uint64_t tls;
    uint8_t set_tls;
} linux_clone_init_t;

static void linux_clone_thread_init(fthread_t *t, const fthread_t *creator,
                                    void *arg)
{
    linux_clone_init_t *init = (linux_clone_init_t *)arg;
    if (!t || !init || !init->parent_frame) {
        return;
    }
    if (creator) {
        t->sig_blocked = creator->sig_blocked;
        t->altstack_sp = creator->altstack_sp;
        t->altstack_size = creator->altstack_size;
        t->altstack_flags = creator->altstack_flags;
        t->altstack_active = 0;
    }
    t->linux_tid = init->tid;
    t->clear_child_tid = init->clear_child_tid;
    t->initial_fs_base =
        init->set_tls ? init->tls
                      : ((creator && creator->ctx) ? creator->ctx->fs_base
                                                   : hal_user_get_fs());
    for (int i = 0; i < 15; i++) {
        t->linux_frame[i] = init->parent_frame[i];
    }
    t->linux_frame[14] = 0;                  /* child RAX */
    t->linux_frame[15] = init->parent_frame[15]; /* return RIP */
    t->linux_frame[16] = 0x23;               /* user CS */
    t->linux_frame[17] = init->parent_frame[16]; /* RFLAGS */
    t->linux_frame[18] = init->child_stack;  /* user RSP */
    t->linux_frame[19] = 0x1B;               /* user SS */
    t->linux_frame_valid = 1;
}

static void linux_clone_entry(fflow_t *f, void *arg)
{
    (void)arg;
    fproc_t *p = f ? (fproc_t *)f->user : NULL;
    fthread_t *t = finte_proc_current_thread(f);
    if (!p || !p->space || !t || !t->ctx || !t->linux_frame_valid ||
        !fproc_arch()->enter_frame) {
        finte_flow_exit(f, 1);
    }
    fhal_ctx_t *ctx = t->ctx;
    ctx->addr_space = finte_as_root(p->space);
    finte_as_switch(p->space);
    uint64_t kstack_top = (uint64_t)(uintptr_t)ctx->stack + ctx->stack_size;
    fproc_arch()->enter_frame(t->linux_frame, kstack_top);
    finte_flow_exit(f, 1);
}

/* CLONE_VM thread for the Linux personality. The child is a sibling Thread
 * in the caller's Flow (shared address space, fds and signal dispositions,
 * private per-Thread capability table/FS binding/TLS/signal masks) and starts
 * after the parent's syscall instruction with RAX=0, the supplied user stack
 * and the supplied TLS base, matching Linux's register-state copy. */
uint64_t finte_proc_linux_clone(fproc_t *p, const uint64_t *parent_frame,
                                uint64_t flags, uint64_t child_stack,
                                uint64_t parent_tid, uint64_t child_tid,
                                uint64_t tls)
{
    fflow_t *f = finte_flow_current();
    if (!p || !p->space || !p->flow || !f || f != p->flow ||
        f->persona != FINTE_PERSONA_LINUX || !parent_frame ||
        !(flags & 0x100u)) {
        return (uint64_t)-(int64_t)FINTE_ENOSYS;
    }
    if (child_stack < FPROC_USER_BASE || child_stack >= FPROC_USER_LIMIT) {
        return (uint64_t)-(int64_t)FINTE_EINVAL;
    }
    uint32_t tid = p->next_tid + 1u;
    if (tid == 0 || tid == p->pid) {
        tid = p->pid + 1u;
    }
    if ((flags & 0x00100000u) &&
        finte_user_copy_out(f, parent_tid, &tid, sizeof(tid)) != 0) {
        return (uint64_t)-(int64_t)FINTE_EFAULT;
    }
    if ((flags & 0x01000000u) &&
        finte_user_copy_out(f, child_tid, &tid, sizeof(tid)) != 0) {
        return (uint64_t)-(int64_t)FINTE_EFAULT;
    }
    linux_clone_init_t init;
    init.parent_frame = parent_frame;
    init.child_stack = child_stack;
    init.tid = tid;
    init.clear_child_tid = (flags & 0x00200000u) ? child_tid : 0;
    init.tls = tls;
    init.set_tls = (flags & 0x00080000u) ? 1u : 0u;
    uint32_t prev_next = p->next_tid;
    p->next_tid = tid;
    __atomic_add_fetch(&p->thread_count, 1, __ATOMIC_SEQ_CST);
    fret_t r = finte_flow_thread_create_init(
        f->self, "linux-thread", linux_clone_entry, NULL, 0, ~0u,
        linux_clone_thread_init, &init, NULL);
    if (finte_failed(r)) {
        __atomic_sub_fetch(&p->thread_count, 1, __ATOMIC_SEQ_CST);
        p->next_tid = prev_next;
        return (uint64_t)-(int64_t)(r.status == FINTE_ERR_LIMIT
                                        ? FINTE_EAGAIN : FINTE_ENOMEM);
    }
    return tid;
}

#else
uint64_t finte_proc_linux_clone(fproc_t *p, const uint64_t *parent_frame,
                                uint64_t flags, uint64_t child_stack,
                                uint64_t parent_tid, uint64_t child_tid,
                                uint64_t tls)
{
    (void)p;
    (void)parent_frame;
    (void)flags;
    (void)child_stack;
    (void)parent_tid;
    (void)child_tid;
    (void)tls;
    return (uint64_t)-(int64_t)FINTE_ENOSYS;
}
#endif

int finte_proc_start(fproc_t *p)
{
    if (!p || !p->space || !p->flow) {
        return FINTE_ERR_STATE;
    }
    if (!p->flow->space) {
        /* Transfer the creation reference to the Flow. This is the only
         * owner of the address space; p->space is a weak pointer. */
        p->flow->space = p->space;
    }
    if (p->flow->thread && p->flow->thread->ctx) {
        p->flow->thread->ctx->addr_space = finte_as_root(p->space);
    }
    int rc = finte_flow_start(p->flow_handle).status;
    if (rc != 0 && p->flow->space == p->space) {
        finte_as_unref(p->flow->space);
        p->flow->space = NULL;
    }
    return rc;
}

static void proc_orphan_add(fproc_t *p)
{
    if (!p || p->orphan) {
        return;
    }
    p->orphan = 1;
    p->parent = NULL;
    p->next_orphan = g_orphans;
    g_orphans = p;
}

static void proc_orphan_remove(fproc_t *p)
{
    if (!p || !p->orphan) {
        return;
    }
    fproc_t **pp = &g_orphans;
    while (*pp) {
        if (*pp == p) {
            *pp = p->next_orphan;
            break;
        }
        pp = &(*pp)->next_orphan;
    }
    p->next_orphan = NULL;
    p->orphan = 0;
}

void finte_proc_on_exit(fproc_t *p)
{
    if (!p || p->resources_released) {
        return;
    }
    p->resources_released = 1;
    finte_device_owner_exit(p);
    proc_maps_release(p);
    proc_fds_release(p);
    finte_service_owner_exit(p->pid);
}

static int ofd_path_matches(const char *path, const char *prefix, size_t plen)
{
    if (finte_strncmp(path, prefix, plen) != 0) {
        return 0;
    }
    return path[plen] == 0 || path[plen] == '/';
}

void finte_proc_fd_notify_rename(const char *from, const char *to)
{
    if (!from || !to || from[0] != '/' || to[0] != '/') {
        return;
    }
    size_t flen = finte_strlen(from);
    uint64_t flags = proc_lock();
    for (uint32_t i = 0; i < FPROC_MAX_OFDS; i++) {
        ffile_desc_t *o = &g_ofds[i];
        if (!o->used || o->kind == FPROC_FD_CONSOLE ||
            o->kind == FPROC_FD_PIPE || o->kind == FPROC_FD_SOCKET) {
            continue;
        }
        if (!o->path[0] || !ofd_path_matches(o->path, from, flen)) {
            continue;
        }
        const char *suffix = o->path + flen;
        char updated[FDISK_PATH_MAX];
        if (!*suffix) {
            finte_strlcpy(updated, to, sizeof(updated));
        } else if (finte_format(updated, sizeof(updated), "%s%s", to,
                                suffix) < 0) {
            finte_strlcpy(updated, to, sizeof(updated));
        }
        finte_strlcpy(o->path, updated, sizeof(o->path));
    }
    proc_unlock(flags);
}

void finte_proc_fd_notify_unlink(const char *path)
{
    if (!path || path[0] != '/') {
        return;
    }
    size_t plen = finte_strlen(path);
    uint64_t flags = proc_lock();
    for (uint32_t i = 0; i < FPROC_MAX_OFDS; i++) {
        ffile_desc_t *o = &g_ofds[i];
        if (!o->used || !o->path[0] || o->kind == FPROC_FD_CONSOLE ||
            o->kind == FPROC_FD_PIPE || o->kind == FPROC_FD_SOCKET) {
            continue;
        }
        if (finte_strcmp(o->path, path) == 0 ||
            ofd_path_matches(o->path, path, plen)) {
            o->deleted = 1;
        }
    }
    proc_unlock(flags);
}

void finte_proc_reap_orphans(void)
{
    fproc_t **pp = &g_orphans;
    while (*pp) {
        fproc_t *p = *pp;
        if (proc_flow_live(p->flow)) {
            pp = &p->next_orphan;
            continue;
        }
        *pp = p->next_orphan;
        p->next_orphan = NULL;
        p->orphan = 0;
        finte_proc_destroy(p);
    }
}

void finte_proc_destroy(fproc_t *p)
{
    if (!p) {
        return;
    }
    if (p->orphan) {
        proc_orphan_remove(p);
    }
    if (p->parent) {
        fproc_t **pp = &p->parent->children;
        while (*pp) {
            if (*pp == p) {
                *pp = p->next_sibling;
                break;
            }
            pp = &(*pp)->next_sibling;
        }
    }
    p->parent = NULL;
    p->next_sibling = NULL;
    if (p->flow && p->flow->started && proc_flow_live(p->flow)) {
        /* The live flow still owns this process object; abort it and defer
         * final teardown until the flow dies. */
        finte_proc_abort(p);
        proc_orphan_add(p);
        return;
    }
    while (p->children) {
        fproc_t *child = p->children;
        p->children = child->next_sibling;
        child->next_sibling = NULL;
        child->parent = NULL;
        if (proc_flow_live(child->flow)) {
            finte_proc_abort(child);
            proc_orphan_add(child);
            continue;
        }
        finte_proc_destroy(child);
    }
    proc_maps_release(p);
    proc_fds_release(p);
    proc_table_remove(p);
    finte_service_owner_exit(p->pid);
    if (p->flow && p->flow->space == p->space) {
        if (!p->flow->started) {
            finte_as_unref(p->flow->space);
            p->flow->space = NULL;
        }
    } else if (p->space) {
        finte_as_unref(p->space);
    }
    p->space = NULL;
    if (finte_handle_valid(p->flow_handle)) {
        if (p->flow) {
            finte_cap_drop_all(p->flow);
        }
        finte_node_unref(p->flow_handle);
    }
    p->flow_handle = FINTE_HANDLE_NONE;
    p->flow = NULL;
    proc_free_aux(p);
    hal_pages_free(p, PROC_BYTES);
}

static int proc_clone_fds(fproc_t *child, const fproc_t *parent);

#if defined(FINTE_ARCH_X86_64)
uint64_t finte_proc_linux_fork(fproc_t *parent, const uint64_t *parent_frame)
{
    if (!parent || !parent->space || !parent->flow || !parent_frame) {
        return (uint64_t)-(int64_t)FINTE_EINVAL;
    }
    fproc_t *child = proc_alloc();
    if (!child) {
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    child->pid = proc_alloc_pid();
    child->pgid = parent->pgid;
    child->cpu = parent->cpu;
    child->thread_count = 1;
    child->next_tid = parent->next_tid;
    child->uid = parent->uid;
    child->euid = parent->euid;
    child->suid = parent->suid;
    child->gid = parent->gid;
    child->egid = parent->egid;
    child->sgid = parent->sgid;
    child->console_required = parent->console_required;
    child->entry = parent->entry;
    child->entry_sp = parent->entry_sp;
    child->stack_top = parent->stack_top;
    child->stack_low = parent->stack_low;
    child->stack_limit = parent->stack_limit;
    child->linux_brk_limit = parent->linux_brk_limit;
    child->linux_brk = parent->linux_brk;
    child->linux_brk_end = parent->linux_brk_end;
    child->linux_end_code = parent->linux_end_code;
    child->shared_phys = parent->shared_phys;
    child->mmap_next = parent->mmap_next;
    child->clear_child_tid = parent->clear_child_tid;
    child->robust_list = parent->robust_list;
    child->abi32 = parent->abi32;
    child->fork_child = 1;
    finte_format(child->name, sizeof(child->name), "%s-fork", parent->name);

    proc_maps_clone(child, parent);
    finte_memcpy(child->sigs, parent->sigs, sizeof(child->sigs));
    child->space = finte_as_clone(parent->space);
    if (!child->space) {
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    if (parent->shared_phys) {
        (void)finte_as_map(child->space, FPROC_SHARED_VA, parent->shared_phys,
                           FPROC_PROT_READ | FPROC_PROT_WRITE);
    }
    child->flow_handle = finte_flow_create_mode(
        child->name, &g_user_program, 1u << 20, FINTE_PERSONA_LINUX,
        FINTE_FLOW_MODE_PARALLEL);
    if (!finte_handle_valid(child->flow_handle)) {
        finte_as_unref(child->space);
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    child->flow = finte_flow_lookup(child->flow_handle);
    if (!child->flow || !child->flow->thread) {
        finte_node_unref(child->flow_handle);
        finte_as_unref(child->space);
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    child->flow->user = child;
    {
        fthread_t *pt = finte_thread_current();
        if (!pt || !pt->flow) {
            pt = parent->flow ? parent->flow->thread : NULL;
        }
        if (pt) {
            fthread_t *ct = child->flow->thread;
            ct->sig_blocked = pt->sig_blocked;
            ct->altstack_sp = pt->altstack_sp;
            ct->altstack_size = pt->altstack_size;
            ct->altstack_flags = pt->altstack_flags;
            ct->altstack_active = 0;
        }
    }
    child->flow->thread->linux_tid = child->pid;
    child->flow->thread->priority = 0;
    child->flow->thread->cpu = parent->cpu;
    child->flow->thread->initial_fs_base = hal_user_get_fs();
    if (child->flow->thread->ctx) {
        child->flow->thread->ctx->addr_space = finte_as_root(child->space);
        child->flow->thread->ctx->fs_base =
            child->flow->thread->initial_fs_base;
    }
    for (int i = 0; i < 15; i++) {
        child->flow->thread->linux_frame[i] = parent_frame[i];
    }
    child->flow->thread->linux_frame[14] = 0;
    child->flow->thread->linux_frame[15] = parent_frame[15];
    if (parent->abi32) {
        child->flow->thread->linux_frame[16] = 0x3B;
        child->flow->thread->linux_frame[17] = parent_frame[17];
        child->flow->thread->linux_frame[18] = parent_frame[18];
        child->flow->thread->linux_frame[19] = 0x1B;
    } else {
        child->flow->thread->linux_frame[16] = 0x23;
        child->flow->thread->linux_frame[17] = parent_frame[16];
        child->flow->thread->linux_frame[18] = parent_frame[17];
        child->flow->thread->linux_frame[19] = 0x1B;
    }
    child->flow->thread->linux_frame_valid = 1;

    child->parent = parent;
    fflow_t *src_flow = finte_flow_current();
    if (!src_flow || src_flow->user != parent) {
        src_flow = parent->flow;
    }
    fthread_t *src_thread =
        src_flow ? finte_cap_target_thread(src_flow) : NULL;
    if (!src_thread ||
        proc_clone_thread_caps(child->flow->thread, src_thread) != 0 ||
        proc_clone_fds(child, parent) != 0) {
        finte_proc_destroy(child);
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    child->next_sibling = parent->children;
    parent->children = child;
    proc_table_add(child);
    if (finte_proc_start(child) != 0) {
        parent->children = child->next_sibling;
        child->next_sibling = NULL;
        finte_proc_destroy(child);
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    return child->pid;
}

#else
uint64_t finte_proc_linux_fork(fproc_t *parent, const uint64_t *parent_frame)
{
    (void)parent;
    (void)parent_frame;
    return (uint64_t)-(int64_t)FINTE_ENOSYS;
}
#endif

/* Terminate the whole Flow from its current Thread (process exit, fatal
 * Thread fault or default signal action). Sibling Threads are cancelled by
 * finte_flow_terminate before the calling Thread exits; the Flow finalizes
 * once its last Thread is reaped. */
static void proc_exit_flow(fflow_t *f, int code)
{
    if (!f) {
        return;
    }
    if (f->live_threads > 1) {
        (void)finte_flow_terminate(f->self, code);
    }
    finte_flow_exit(f, code);
}

void finte_user_fault(uint64_t vec, uint64_t rip, uint64_t cr2)
{
    fflow_t *f = finte_flow_current();
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    if (!p) {
        return;
    }
    char buf[192];
    int n = finte_format(buf, sizeof(buf),
                         "\n[user] pid %u killed: exception %llu "
                         "pc=0x%llx addr=0x%llx\n",
                         (unsigned)p->pid, (unsigned long long)vec,
                         (unsigned long long)rip,
                         (unsigned long long)cr2);
    hal_console_write(buf, (size_t)n);
    p->faulted = 1;
    if (!p->expected_fault) {
        char reason[64];
        int rn = finte_format(reason, sizeof(reason),
                              "user fault pid %u vec %llu",
                              (unsigned)p->pid, (unsigned long long)vec);
        if (rn > 0) {
            hal_watchdog_strike(reason);
        }
    }
    proc_exit_flow(f, 128 + (int)vec);
}

static void proc_timer_poll(fproc_t *p);

int finte_proc_signal_pending(const fproc_t *p)
{
    if (!p) {
        return 0;
    }
    if (p->killed || p->stopped) {
        return 1;
    }
    for (uint32_t i = 1; i < FPROC_MAX_SIGNALS; i++) {
        if (p->sigs[i].pending) {
            return 1;
        }
    }
    return 0;
}

/* Run pending signals on the way back to user mode. The arch frame remains
 * owned by the trap handler; this only mutates it. */
void finte_process_signal_check(fproc_t *p, void *frame)
{
    if (p) {
        proc_timer_poll(p);
    }
    if (!p || !frame) {
        return;
    }
    fflow_t *f = finte_flow_current();
    if (!f) {
        f = p->flow;
    }
    fthread_t *t = proc_current_thread(f);
    if (!t) {
        return;
    }
    for (;;) {
        if (p->killed) {
            p->killed = 0;
            p->term_sig = FPROC_SIGKILL;
            proc_exit_flow(p->flow, 128 + FPROC_SIGKILL);
        }
        if (!p->stopped) {
            break;
        }
        finte_flow_stop(p->flow);
    }
    const fproc_arch_ops_t *ops = fproc_arch();
    int linux = f && f->persona == FINTE_PERSONA_LINUX &&
                ops->signal_setup_linux;
    if (!ops->frame_size ||
        ops->frame_size() > FINTE_THREAD_SIG_FRAME_BYTES ||
        (!ops->signal_setup && !linux)) {
        return;
    }
    for (uint32_t sig = 1; sig < FPROC_MAX_SIGNALS; sig++) {
        if (!p->sigs[sig].pending) {
            continue;
        }
        if (t->sig_blocked & (1u << sig)) {
            continue;
        }
        if (p->sigs[sig].handler == 1) { /* SIG_IGN */
            p->sigs[sig].pending = 0;
            continue;
        }
        if (p->sigs[sig].handler) {
            if (!t->sig_frame) {
                t->sig_frame = hal_pages_alloc(4096);
                if (!t->sig_frame) {
                    return;
                }
            }
            p->sigs[sig].pending = 0;
            finte_memcpy(t->sig_frame, frame, ops->frame_size());
            t->sig_frame_valid = 1;
            int rc;
            if (linux) {
                rc = ops->signal_setup_linux(
                    p, t, frame, p->sigs[sig].handler,
                    p->sigs[sig].restorer, sig, p->sigs[sig].flags,
                    p->sigs[sig].mask);
            } else {
                uint32_t saved = t->sig_blocked;
                t->sig_saved_mask = saved;
                t->sig_blocked |= 1u << sig;
                t->sig_blocked |= (uint32_t)p->sigs[sig].mask;
                rc = ops->signal_setup(p->space, frame,
                                       p->sigs[sig].handler,
                                       p->sigs[sig].restorer, sig);
                if (rc != 0) {
                    t->sig_blocked = saved;
                }
            }
            if (rc == 0) {
                return;
            }
            t->sig_frame_valid = 0;
            p->sigs[sig].pending = 1;
            continue;
        }
        /* Default action: SIGCHLD is ignored, the rest terminate. */
        p->sigs[sig].pending = 0;
        if (sig == FPROC_SIGCHLD) {
            continue;
        }
        p->term_sig = sig;
        proc_exit_flow(p->flow, 128 + (int)sig);
    }
}

static int fd_read_syscall(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len)
{
    if (!p || fd >= FPROC_MAX_FDS || len > 1024u * 1024u) {
        return -1;
    }
    /* Validate the destination before consuming data so a faulting read does
     * not advance a file offset or drain a pipe. */
    if (len && proc_user_range(p, uva, (size_t)len, 1) != 0) {
        return -1;
    }
    uint8_t bounce[256];
    size_t total = 0;
    while (total < len) {
        size_t chunk = len - total;
        if (chunk > sizeof(bounce)) {
            chunk = sizeof(bounce);
        }
        int n = fd_read(p, (int)fd, bounce, chunk);
        if (n < 0) {
            return total ? (int)total : -1;
        }
        if (n == 0) {
            break;
        }
        if (proc_copy_out(p, uva + total, bounce, (size_t)n) != 0) {
            return -1;
        }
        total += (size_t)n;
        if ((size_t)n < chunk) {
            break;
        }
    }
    return (int)total;
}

static int fd_write_syscall(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len)
{
    if (!p || fd >= FPROC_MAX_FDS || len > 1024u * 1024u) {
        return -1;
    }
    uint8_t bounce[256];
    size_t total = 0;
    while (total < len) {
        size_t chunk = len - total;
        if (chunk > sizeof(bounce)) {
            chunk = sizeof(bounce);
        }
        if (proc_copy_in(p, bounce, uva + total, chunk) != 0) {
            return -1;
        }
        int n = fd_write(p, (int)fd, bounce, chunk);
        if (n <= 0) {
            return total ? (int)total : -1;
        }
        total += (size_t)n;
    }
    return (int)total;
}

int finte_proc_fd_valid(fproc_t *p, uint64_t fd)
{
    if (!p || fd > 0x7FFFFFFFull) {
        return 0;
    }
    return fd_at(p, (int)fd) != NULL;
}

int finte_proc_fd_read(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len)
{
    return fd_read_syscall(p, fd, uva, len);
}

int finte_proc_fd_write(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len)
{
    return fd_write_syscall(p, fd, uva, len);
}

/* Positional file I/O does not disturb the shared open-file description
 * offset (Linux pread64/pwrite64 semantics). */
int finte_proc_fd_pread(fproc_t *p, int fd, uint64_t offset, uint64_t uva,
                        uint64_t len)
{
    if (!p || fd < 0 || fd >= FPROC_MAX_FDS || len > 1024u * 1024u ||
        offset + len < offset) {
        return -1;
    }
    ffd_t *e = fd_at(p, fd);
    if (!e || !e->ofd ||
        (e->ofd->kind != FPROC_FD_INITRD && e->ofd->kind != FPROC_FD_FILE)) {
        return -1;
    }
    uint8_t bounce[256];
    size_t total = 0;
    while (total < len) {
        size_t chunk = len - total;
        if (chunk > sizeof(bounce)) {
            chunk = sizeof(bounce);
        }
        int n = fd_read_at(p, e, offset + total, bounce, chunk);
        if (n < 0) {
            return total ? (int)total : -1;
        }
        if (n == 0) {
            break;
        }
        if (proc_copy_out(p, uva + total, bounce, (size_t)n) != 0) {
            return -1;
        }
        total += (size_t)n;
        if ((size_t)n < chunk) {
            break;
        }
    }
    return (int)total;
}

int finte_proc_fd_pwrite(fproc_t *p, int fd, uint64_t offset, uint64_t uva,
                         uint64_t len)
{
    if (!p || fd < 0 || fd >= FPROC_MAX_FDS || len > 1024u * 1024u ||
        offset + len < offset) {
        return -1;
    }
    ffd_t *e = fd_at(p, fd);
    if (!e || !e->ofd || e->ofd->kind != FPROC_FD_FILE) {
        return -1;
    }
    uint8_t bounce[256];
    size_t total = 0;
    while (total < len) {
        size_t chunk = len - total;
        if (chunk > sizeof(bounce)) {
            chunk = sizeof(bounce);
        }
        if (proc_copy_in(p, bounce, uva + total, chunk) != 0) {
            return -1;
        }
        int64_t r = finte_file_handle_write_at(
            e->ofd->handle, offset + total, bounce, chunk);
        if (r != (int64_t)chunk) {
            return total ? (int)total : -1;
        }
        total += chunk;
    }
    if (offset + total > e->ofd->size) {
        e->ofd->size = offset + total;
    }
    return (int)total;
}

static uint64_t sys_mmap(fproc_t *p, uint64_t addr, uint64_t len, uint64_t prot)
{
    if (!p || len == 0) {
        return (uint64_t)-1;
    }
    if (prot == 0) {
        prot = FPROC_PROT_READ | FPROC_PROT_WRITE;
    }
    uint64_t pages64 = (len + 4095u) / 4096u;
    if (pages64 == 0 || pages64 > FPROC_MAX_MAP_PAGES) {
        return (uint64_t)-1;
    }
    uint32_t pages = (uint32_t)pages64;
    int slot = -1;
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        if (!p->maps[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return (uint64_t)-1;
    }
    uint64_t va = addr ? (addr & ~0xFFFull)
                       : ((p->mmap_next + 0xFFFu) & ~0xFFFull);
    uint64_t end = va + (uint64_t)pages * 4096u;
    if (end < va || va < FPROC_MMAP_BASE || end > FPROC_MMAP_LIMIT) {
        return (uint64_t)-1;
    }
    fmap_t *m = &p->maps[slot];
    finte_memset(m, 0, sizeof(*m));
    m->used = 1;
    m->kind = FPROC_MAP_ANON;
    m->prot = (uint8_t)prot;
    m->va = va;
    m->len = (uint64_t)pages * 4096u;
    m->page_count = (uint16_t)pages;
    if (!addr) {
        p->mmap_next = end;
    }
    return va;
}

uint64_t finte_proc_mmap_anon(fproc_t *p, uint64_t addr, uint64_t len,
                              uint64_t prot)
{
    return sys_mmap(p, addr, len, prot);
}

static void proc_drop_map(fproc_t *p, fmap_t *m)
{
    for (uint32_t j = 0; j < m->page_count; j++) {
        uint64_t page_va = m->va + j * 4096u;
        uint64_t pa = 0;
        if (finte_as_unmap(p->space, page_va, &pa) == 0 && pa) {
            finte_as_free_page(p->space, (void *)(uintptr_t)pa);
        }
        if (m->swapped[j]) {
            swap_slot_put((int)m->swapped[j] - 1);
        }
    }
    if (m->kind == FPROC_MAP_FILE && finte_handle_valid(m->file)) {
        (void)finte_file_handle_close(m->file);
    }
    finte_memset(m, 0, sizeof(*m));
}

static void proc_unmap_map_pages(fproc_t *p, fmap_t *m, uint64_t va,
                                 uint64_t end)
{
    for (uint32_t j = 0; j < m->page_count; j++) {
        uint64_t page_va = m->va + j * 4096u;
        if (page_va < va || page_va >= end) {
            continue;
        }
        uint64_t pa = 0;
        if (finte_as_unmap(p->space, page_va, &pa) == 0 && pa) {
            finte_as_free_page(p->space, (void *)(uintptr_t)pa);
        }
        if (m->swapped[j]) {
            swap_slot_put((int)m->swapped[j] - 1);
            m->swapped[j] = 0;
        }
    }
}

static int proc_unmap_range(fproc_t *p, uint64_t va, uint64_t end)
{
    if (!p || end <= va) {
        return -1;
    }
    /* MAP_FIXED replacement: a loader reserves a range and then overlays
     * segments. If the whole map is covered, drop it; otherwise unmap only
     * the covered pages so the reservation's other pages stay valid. */
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        fmap_t *m = &p->maps[i];
        if (!m->used || m->va >= end || m->va + m->len <= va) {
            continue;
        }
        if (m->va >= va && m->va + m->len <= end) {
            proc_drop_map(p, m);
        } else {
            proc_unmap_map_pages(p, m, va, end);
        }
    }
    return 0;
}

static uint64_t sys_mmap_file_at(fproc_t *p, uint64_t fd, uint64_t len,
                                 uint64_t prot, uint64_t offset,
                                 uint64_t addr, int fixed)
{
    if (!p || !p->space || fd >= FPROC_MAX_FDS || len == 0 ||
        (offset & 0xFFFull) != 0 || (addr & 0xFFFull) != 0) {
        return (uint64_t)-1;
    }
    ffd_t *e = fd_at(p, (int)fd);
    if (!e || e->ofd->kind == FPROC_FD_CONSOLE || e->ofd->deleted) {
        return (uint64_t)-1;
    }
    if (prot == 0) {
        prot = FPROC_PROT_READ | FPROC_PROT_WRITE;
    }
    if (!(prot & FPROC_PROT_READ)) {
        return (uint64_t)-1;
    }
    uint64_t pages64 = (len + 4095u) / 4096u;
    if (pages64 == 0 || pages64 > FPROC_MAX_MAP_PAGES) {
        return (uint64_t)-1;
    }
    uint32_t pages = (uint32_t)pages64;
    uint64_t va = fixed ? addr
                        : ((p->mmap_next + 0xFFFu) & ~0xFFFull);
    uint64_t end = va + (uint64_t)pages * 4096u;
    if (end < va || va < FPROC_MMAP_BASE || end > FPROC_MMAP_LIMIT) {
        return (uint64_t)-1;
    }
    if (fixed && proc_unmap_range(p, va, end) != 0) {
        return (uint64_t)-1;
    }
    int slot = -1;
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        if (!p->maps[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return (uint64_t)-1;
    }
    fmap_t *m = &p->maps[slot];
    finte_memset(m, 0, sizeof(*m));
    m->used = 1;
    m->prot = (uint8_t)prot;
    m->va = va;
    m->len = (uint64_t)pages * 4096u;
    m->page_count = (uint16_t)pages;
    m->file_size = e->ofd->size;
    m->file_off = offset;
    if (e->ofd->kind == FPROC_FD_INITRD) {
        m->kind = FPROC_MAP_INITRD;
        m->data = e->ofd->data;
    } else {
        m->kind = FPROC_MAP_FILE;
        m->file = e->ofd->handle;
        finte_node_ref(m->file);
    }
    if (!fixed) {
        p->mmap_next = end;
    }
    return va;
}

static uint64_t sys_mmap_file(fproc_t *p, uint64_t fd, uint64_t len,
                              uint64_t prot)
{
    return sys_mmap_file_at(p, fd, len, prot, 0, 0, 0);
}

uint64_t finte_proc_mmap_file_at(fproc_t *p, uint64_t fd, uint64_t len,
                                 uint64_t prot, uint64_t offset, uint64_t addr,
                                 int fixed)
{
    return sys_mmap_file_at(p, fd, len, prot, offset, addr, fixed);
}

static int sys_munmap(fproc_t *p, uint64_t va, uint64_t len)
{
    if (!p || len == 0) {
        return -1;
    }
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        fmap_t *m = &p->maps[i];
        if (!m->used) {
            continue;
        }
        if (va != m->va) {
            continue;
        }
        uint64_t rounded = (len + 0xFFFu) & ~0xFFFull;
        if (rounded < len || rounded != m->len) {
            continue;
        }
        for (uint32_t j = 0; j < m->page_count; j++) {
            uint64_t page_va = m->va + j * 4096u;
            uint64_t pa = 0;
            if (finte_as_unmap(p->space, page_va, &pa) == 0 && pa) {
                finte_as_free_page(p->space, (void *)(uintptr_t)pa);
            }
            if (m->swapped[j]) {
                swap_slot_put((int)m->swapped[j] - 1);
            }
        }
        if (m->kind == FPROC_MAP_FILE && finte_handle_valid(m->file)) {
            (void)finte_file_handle_close(m->file);
        }
        finte_memset(m, 0, sizeof(*m));
        return 0;
    }
    return -1;
}

int finte_proc_munmap(fproc_t *p, uint64_t addr, uint64_t len)
{
    return sys_munmap(p, addr, len);
}

int finte_proc_page_fault(fproc_t *p, uint64_t va, int write)
{
    if (!p || !p->space) {
        return -1;
    }
    uint64_t page = va & ~0xFFFull;
    uint32_t idx = 0;
    fmap_t *m = proc_find_map(p, page, &idx);
    if (!m) {
        /* Demand-grow the user stack down to this process's randomized
         * limit. The page below the low-water mark is the next growable
         * page; the unmapped region below the limit is the hard guard. */
        if (page < p->stack_low && page >= p->stack_limit) {
            for (uint64_t at = page; at < p->stack_low; at += 4096u) {
                if (finte_as_translate(p->space, at, 0)) {
                    continue;
                }
                void *fresh = finte_as_alloc_page(p->space);
                if (!fresh) {
                    return -1;
                }
                if (finte_as_map(p->space, at,
                                 (uint64_t)(uintptr_t)fresh,
                                 FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
                    finte_as_free_page(p->space, fresh);
                    return -1;
                }
            }
            p->stack_low = page;
            return 0;
        }
        return -1;
    }
    if (idx >= m->page_count) {
        return -1;
    }
    if (write && !(m->prot & FPROC_PROT_WRITE)) {
        return -1;
    }
    if (finte_as_translate(p->space, page, 0)) {
        return -1; /* present: the COW path owns write upgrades */
    }
    void *fresh = finte_as_alloc_page(p->space);
    if (!fresh) {
        return -1;
    }
    if (m->swapped[idx]) {
        int slot = (int)m->swapped[idx] - 1;
        if (!swap_active() || swap_io(slot, fresh, 0) != 0) {
            finte_as_free_page(p->space, fresh);
            return -1;
        }
        if (finte_as_map(p->space, page, (uint64_t)(uintptr_t)fresh,
                         m->prot) != 0) {
            finte_as_free_page(p->space, fresh);
            return -1;
        }
        swap_slot_put(slot);
        m->swapped[idx] = 0;
        finte_as_flush(p->space);
        return 0;
    }
    finte_memset(fresh, 0, 4096);
    if (m->kind == FPROC_MAP_FILE || m->kind == FPROC_MAP_INITRD) {
        uint64_t off = m->file_off + (uint64_t)idx * 4096u;
        if (off < m->file_size) {
            uint64_t want = m->file_size - off;
            if (want > 4096u) {
                want = 4096u;
            }
            if (m->kind == FPROC_MAP_FILE) {
                if (finte_file_handle_read_at(m->file, off, fresh,
                                              (size_t)want) < 0) {
                    finte_as_free_page(p->space, fresh);
                    return -1;
                }
            } else if (m->data) {
                finte_memcpy(fresh, m->data + off, (size_t)want);
            }
        }
    }
    if (finte_as_map(p->space, page, (uint64_t)(uintptr_t)fresh, m->prot) !=
        0) {
        finte_as_free_page(p->space, fresh);
        return -1;
    }
    finte_as_flush(p->space);
    return 0;
}

static int sys_mincore(fproc_t *p, uint64_t addr, uint64_t len,
                       uint64_t vec_uva)
{
    if (!p || !p->space || len == 0 || vec_uva == 0) {
        return -1;
    }
    uint64_t start = addr & ~0xFFFull;
    uint64_t end = (addr + len + 0xFFFu) & ~0xFFFull;
    if (end < start) {
        return -1;
    }
    uint64_t pages = (end - start) / 4096u;
    if (pages == 0 || pages > FPROC_MAX_MAP_PAGES) {
        return -1;
    }
    uint8_t vec[FPROC_MAX_MAP_PAGES];
    for (uint64_t i = 0; i < pages; i++) {
        vec[i] = finte_as_translate(p->space, start + i * 4096u, 0) ? 1 : 0;
    }
    return proc_copy_out(p, vec_uva, vec, (size_t)pages);
}

static int sys_madvise(fproc_t *p, uint64_t addr, uint64_t len, uint64_t advice){
    if (!p || !p->space || advice != FPROC_MADV_PAGEOUT || len == 0) {
        return -1;
    }
    if (!swap_active()) {
        return -1;
    }
    uint64_t start = addr & ~0xFFFull;
    uint64_t end = (addr + len + 0xFFFu) & ~0xFFFull;
    if (end < start) {
        return -1;
    }
    for (uint64_t page = start; page < end; page += 4096u) {
        uint32_t idx = 0;
        fmap_t *m = proc_find_map(p, page, &idx);
        if (!m || idx >= m->page_count) {
            return -1;
        }
        if (m->swapped[idx]) {
            continue;
        }
        uint64_t pa = finte_as_translate(p->space, page, 0);
        if (!pa) {
            continue;
        }
        int slot = swap_slot_alloc();
        if (slot < 0) {
            return -1;
        }
        if (swap_io(slot, (void *)(uintptr_t)pa, 1) != 0) {
            swap_slot_put(slot);
            return -1;
        }
        uint64_t un = 0;
        if (finte_as_unmap(p->space, page, &un) == 0 && un) {
            finte_as_free_page(p->space, (void *)(uintptr_t)un);
        }
        m->swapped[idx] = (uint64_t)slot + 1;
    }
    finte_as_flush(p->space);
    return 0;
}

static int sys_swapon(fproc_t *p, uint64_t path_uva, uint64_t len)
{
    if (!p || !p->space || len == 0 || len >= sizeof(g_swap_path)) {
        return -1;
    }
    if (!p || !p->flow ||
        !finte_path_ns_lookup_flow(p->flow, FINTE_R_CONTROL, NULL)) {
        return -1;
    }
    char path[FDISK_PATH_MAX];
    if (proc_copy_in(p, path, path_uva, (size_t)len) != 0) {
        return -1;
    }
    path[len] = 0;
    if (swap_active()) {
        return -1;
    }
    uint64_t sectors = 0;
    uint32_t ssize = 0;
    if (finte_disk_block_info(path, &sectors, &ssize) != 0 ||
        ssize == 0 || (4096u % ssize) != 0 ||
        sectors * (uint64_t)ssize < FPROC_SWAP_BYTES) {
        return -1;
    }
    uint64_t flags = proc_lock();
    finte_memset(g_swap_refs, 0, sizeof(g_swap_refs));
    finte_strlcpy(g_swap_path, path, sizeof(g_swap_path));
    g_swap_sectors_per_page = 4096u / ssize;
    g_swap_dev = 1;
    proc_unlock(flags);
    return 0;
}

static int sys_swapoff(fproc_t *p)
{
    if (!p || !p->flow ||
        !finte_path_ns_lookup_flow(p->flow, FINTE_R_CONTROL, NULL)) {
        return -1;
    }
    uint64_t flags = proc_lock();
    for (int i = 0; i < FPROC_SWAP_SLOTS; i++) {
        if (g_swap_refs[i] != 0) {
            proc_unlock(flags);
            return -1;
        }
    }
    g_swap_path[0] = 0;
    g_swap_dev = -1;
    proc_unlock(flags);
    return 0;
}

static void proc_wake_flow_threads(fflow_t *f)
{
    if (!f) {
        return;
    }
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (f->threads[i]) {
            finte_sched_wake_thread(f->threads[i]);
        }
    }
    if (f->thread) {
        finte_sched_wake_thread(f->thread);
    }
}

static void proc_deliver_signal(fproc_t *target, uint64_t sig)
{
    if (!target) {
        return;
    }
    finte_core_lock();
    if (sig == FPROC_SIGSTOP) {
        if (!target->stopped) {
            target->stopped = 1;
            target->stop_acked = 0;
            target->stop_pending = 1;
        }
    } else if (sig == FPROC_SIGCONT) {
        if (target->stopped) {
            target->stopped = 0;
            target->stop_acked = 0;
            target->cont_pending = 1;
        }
    } else if (sig == FPROC_SIGKILL) {
        target->killed = 1;
        target->stopped = 0;
        target->stop_acked = 0;
        /* Abort blocking Channel/IPC waits so the signal check on syscall
         * return can terminate the process without waiting for a peer. */
        if (target->flow) {
            target->flow->abort = 1;
        }
    } else {
        target->sigs[sig].pending = 1;
    }
    finte_core_unlock();
    if (target->flow) {
        if (sig == FPROC_SIGKILL) {
            proc_wake_flow_threads(target->flow);
        } else if (target->flow->thread) {
            finte_sched_wake_thread(target->flow->thread);
        }
    }
}

static int proc_can_signal(fproc_t *caller, fproc_t *target)
{
    if (!caller || !target) {
        return 0;
    }
    if (caller == target || target->parent == caller ||
        caller->parent == target) {
        return 1;
    }
    if (caller->pgid && caller->pgid == target->pgid) {
        return 1;
    }
    if (caller->flow && target->flow) {
        fthread_t *ct = finte_cap_target_thread(caller->flow);
        if (ct) {
            for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
                if ((ct->cap_slots & (1u << i)) == 0) {
                    continue;
                }
                fcap_t *c = &ct->caps[i];
                if (!finte_handle_valid(c->handle) ||
                    ((c->rights & ct->cap_rights) & FINTE_R_SIGNAL) == 0) {
                    continue;
                }
                fnode_t *n = finte_node_get(c->handle);
                if (!n || n->type != FINTE_NODE_FLOW) {
                    continue;
                }
                fflow_t *tf = finte_flow_lookup(c->handle);
                if (tf && tf->user == target) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int sys_kill(fproc_t *p, uint64_t pid, uint64_t sig)
{
    if (!p || sig >= FPROC_MAX_SIGNALS) {
        return -1;
    }
    int32_t target = (int32_t)pid;
    if (target <= 0) {
        uint32_t pgid = (target == 0) ? p->pgid
                                     : (uint32_t)(-(int64_t)target);
        fproc_t *members[FPROC_MAX_PROCS];
        int n = proc_collect_pgid(pgid, members, FPROC_MAX_PROCS);
        if (n <= 0) {
            return -1;
        }
        for (int i = 0; i < n; i++) {
            if (!proc_can_signal(p, members[i])) {
                return -1;
            }
        }
        if (sig == 0) {
            return 0;
        }
        for (int i = 0; i < n; i++) {
            proc_deliver_signal(members[i], sig);
        }
        return 0;
    }
    fproc_t *t = finte_proc_find((uint32_t)target);
    if (!t) {
        return -1;
    }
    if (!proc_can_signal(p, t)) {
        return -1;
    }
    if (sig == 0) {
        return 0;
    }
    proc_deliver_signal(t, sig);
    return 0;
}

int finte_proc_kill(fproc_t *p, int32_t pid, uint32_t sig)
{
    return sys_kill(p, (uint64_t)(int64_t)pid, sig) == 0 ? 0 : -1;
}

int finte_proc_tkill(fproc_t *p, uint32_t tid, uint32_t sig)
{
    if (!p || sig >= FPROC_MAX_SIGNALS) {
        return -1;
    }
    fthread_t *target = NULL;
    if (tid != 0 && tid != p->pid) {
        if (p->flow) {
            for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
                fthread_t *t = p->flow->threads[i];
                if (t && t->linux_tid == tid) {
                    target = t;
                    break;
                }
            }
        }
        if (!target) {
            return -1;
        }
    }
    if (sig == 0) {
        return 0;
    }
    proc_deliver_signal(p, sig);
    if (target && p->flow && target != p->flow->thread) {
        finte_sched_wake_thread(target);
    }
    return 0;
}

static int sys_setpgid(fproc_t *p, uint64_t pid, uint64_t pgid)
{
    if (!p) {
        return -1;
    }
    int32_t tpid = (int32_t)pid;
    if (tpid < 0 || (int32_t)pgid < 0) {
        return -1;
    }
    fproc_t *target = (tpid == 0) ? p : finte_proc_find((uint32_t)tpid);
    if (!target || (target != p && target->parent != p)) {
        return -1;
    }
    uint32_t group = (pgid == 0) ? target->pid : (uint32_t)pgid;
    if (group == 0) {
        return -1;
    }
    if (group != target->pid && !proc_pgid_exists(group)) {
        return -1;
    }
    finte_core_lock();
    target->pgid = group;
    finte_core_unlock();
    return 0;
}

static uint64_t sys_getpgrp(fproc_t *p)
{
    return p ? (uint64_t)p->pgid : 0;
}

/* POSIX interval timers, ITIMER_REAL only. The scheduler tick calls
 * finte_proc_timer_tick(), which arms SIGALRM; handlers and masks are the
 * normal signal path. */
typedef struct {
    int64_t tv_sec;
    int64_t tv_usec;
} proc_timeval_t;

typedef struct {
    proc_timeval_t interval;
    proc_timeval_t value;
} proc_itimerval_t;

static int proc_timeval_ns(const proc_timeval_t *tv, uint64_t *out)
{
    if (!tv || !out || tv->tv_sec < 0 || tv->tv_usec < 0 ||
        tv->tv_usec >= 1000000) {
        return -1;
    }
    uint64_t sec = (uint64_t)tv->tv_sec;
    if (sec > (~0ull - 999999ull * 1000ull) / 1000000000ull) {
        return -1;
    }
    *out = sec * 1000000000ull + (uint64_t)tv->tv_usec * 1000ull;
    return 0;
}

static void proc_timer_snapshot(fproc_t *p, uint64_t which,
                                proc_itimerval_t *out)
{
    finte_memset(out, 0, sizeof(*out));
    if (!p || which > 2) {
        return;
    }
    uint64_t now = hal_now_ns();
    uint64_t left = 0;
    uint64_t interval = 0;
    uint64_t flags = proc_lock();
    if (which == 0) {
        uint64_t expire = p->timer_expire_ns;
        interval = p->timer_interval_ns;
        left = expire > now ? expire - now : 0;
    } else if (which == 1) {
        left = p->vtimer_left_ns;
        interval = p->vtimer_interval_ns;
    } else {
        left = p->ptimer_left_ns;
        interval = p->ptimer_interval_ns;
    }
    proc_unlock(flags);
    uint64_t us = (left + 999ull) / 1000ull;
    out->value.tv_sec = (int64_t)(us / 1000000ull);
    out->value.tv_usec = (int64_t)(us % 1000000ull);
    out->interval.tv_sec = (int64_t)(interval / 1000000000ull);
    out->interval.tv_usec = (int64_t)((interval % 1000000000ull) / 1000ull);
}

static int sys_getitimer(fproc_t *p, uint64_t which, uint64_t old_uva)
{
    if (!p || !p->space || which > 2 || old_uva == 0) {
        return -1;
    }
    proc_itimerval_t old;
    proc_timer_snapshot(p, which, &old);
    return proc_copy_out(p, old_uva, &old, sizeof(old));
}

static int sys_setitimer(fproc_t *p, uint64_t which, uint64_t new_uva,
                         uint64_t old_uva)
{
    if (!p || !p->space || which > 2) {
        return -1;
    }
    proc_itimerval_t nv;
    uint64_t value = 0;
    uint64_t interval = 0;
    if (new_uva != 0) {
        if (proc_copy_in(p, &nv, new_uva, sizeof(nv)) != 0 ||
            proc_timeval_ns(&nv.value, &value) != 0 ||
            proc_timeval_ns(&nv.interval, &interval) != 0) {
            return -1;
        }
    }
    if (old_uva != 0) {
        proc_itimerval_t old;
        proc_timer_snapshot(p, which, &old);
        if (proc_copy_out(p, old_uva, &old, sizeof(old)) != 0) {
            return -1;
        }
    }
    uint64_t now = hal_now_ns();
    if (value > ~0ull - now) {
        value = ~0ull - now;
    }
    uint64_t flags = proc_lock();
    if (which == 0) {
        if (value) {
            p->timer_expire_ns = now + value;
            p->timer_interval_ns = interval;
        } else {
            p->timer_expire_ns = 0;
            p->timer_interval_ns = 0;
        }
    } else if (which == 1) {
        p->vtimer_left_ns = value;
        p->vtimer_interval_ns = value ? interval : 0;
    } else {
        p->ptimer_left_ns = value;
        p->ptimer_interval_ns = value ? interval : 0;
    }
    proc_unlock(flags);
    return 0;
}

static uint64_t sys_alarm(fproc_t *p, uint64_t seconds)
{
    if (!p) {
        return 0;
    }
    uint32_t secs = (uint32_t)seconds;
    uint64_t now = hal_now_ns();
    uint64_t flags = proc_lock();
    uint64_t remain = 0;
    if (p->timer_expire_ns) {
        uint64_t delta =
            p->timer_expire_ns > now ? p->timer_expire_ns - now : 0;
        remain = (delta + 999999999ull) / 1000000000ull;
    }
    if (secs) {
        p->timer_expire_ns = now + (uint64_t)secs * 1000000000ull;
        p->timer_interval_ns = 0;
    } else {
        p->timer_expire_ns = 0;
        p->timer_interval_ns = 0;
    }
    proc_unlock(flags);
    return remain;
}

static void proc_timer_expire_locked(fproc_t *p, uint64_t now)
{
    if (!p || !p->timer_expire_ns || now < p->timer_expire_ns) {
        return;
    }
    p->sigs[FPROC_SIGALRM].pending = 1;
    if (p->timer_interval_ns) {
        p->timer_expire_ns = now + p->timer_interval_ns;
    } else {
        p->timer_expire_ns = 0;
    }
}

static void proc_timer_poll(fproc_t *p)
{
    if (!p) {
        return;
    }
    uint64_t now = hal_now_ns();
    uint64_t flags = proc_lock();
    proc_timer_expire_locked(p, now);
    proc_unlock(flags);
}

void finte_proc_timer_tick(void)
{
    uint64_t now = hal_now_ns();
    fproc_t *fired[FPROC_MAX_PROCS];
    uint32_t nfired = 0;
    uint64_t flags = proc_lock();
    for (uint32_t i = 0; i < FPROC_MAX_PROCS; i++) {
        fproc_t *p = g_procs[i];
        if (!p || !p->timer_expire_ns || now < p->timer_expire_ns) {
            continue;
        }
        proc_timer_expire_locked(p, now);
        fired[nfired++] = p;
    }
    proc_unlock(flags);
    for (uint32_t i = 0; i < nfired; i++) {
        if (fired[i]->flow && fired[i]->flow->thread) {
            finte_sched_wake_thread(fired[i]->flow->thread);
        }
    }
}

/* Charge one timer quantum of CPU time to the current process. Virtual time
 * accrues only while the interrupted context is user mode; prof time also
 * includes kernel/syscall time. */
void finte_proc_cpu_tick(uint64_t ns, int user)
{
    if (ns == 0) {
        return;
    }
    fflow_t *f = finte_flow_current();
    fproc_t *p = (f && f->user) ? (fproc_t *)f->user : NULL;
    if (!p) {
        return;
    }
    uint64_t flags = proc_lock();
    if (user && p->vtimer_left_ns) {
        if (ns >= p->vtimer_left_ns) {
            p->sigs[FPROC_SIGVTALRM].pending = 1;
            p->vtimer_left_ns = p->vtimer_interval_ns;
        } else {
            p->vtimer_left_ns -= ns;
        }
    }
    if (p->ptimer_left_ns) {
        if (ns >= p->ptimer_left_ns) {
            p->sigs[FPROC_SIGPROF].pending = 1;
            p->ptimer_left_ns = p->ptimer_interval_ns;
        } else {
            p->ptimer_left_ns -= ns;
        }
    }
    proc_unlock(flags);
}

static uint64_t sys_sigprocmask(fproc_t *p, fflow_t *f, uint64_t how,
                                uint64_t mask)
{
    if (!p) {
        return (uint64_t)-1;
    }
    fthread_t *t = proc_current_thread(f ? f : p->flow);
    if (!t) {
        return (uint64_t)-1;
    }
    uint32_t bits = (uint32_t)mask & ~(1u << FPROC_SIGKILL);
    uint32_t old = t->sig_blocked;
    if (how == FPROC_SIG_BLOCK) {
        bits = old | bits;
    } else if (how == FPROC_SIG_UNBLOCK) {
        bits = old & ~bits;
    } else if (how != FPROC_SIG_SETMASK) {
        return (uint64_t)-1;
    }
    t->sig_blocked = bits;
    return (uint64_t)old;
}

static int sys_signal(fproc_t *p, uint64_t sig, uint64_t handler,
                      uint64_t restorer)
{
    if (!p || sig >= FPROC_MAX_SIGNALS || sig == FPROC_SIGKILL ||
        sig == FPROC_SIGSTOP) {
        return -1;
    }
    p->sigs[sig].handler = handler;
    p->sigs[sig].restorer = restorer;
    p->sigs[sig].flags = 0;
    p->sigs[sig].mask = 0;
    p->sigs[sig].pending = 0;
    return 0;
}

static uint64_t sys_exec_args(fproc_t *p, uint64_t path_uva,
                              uint64_t path_len, uint64_t argv_uva,
                              uint64_t argc, void *frame);

static int proc_has_readable_namespace(fflow_t *f)
{
    if (!f) {
        return 0;
    }
    fthread_t *t = finte_cap_target_thread(f);
    if (!t) {
        return 0;
    }
    for (uint32_t i = 0; i < FINTE_MAX_CAPS; i++) {
        if ((t->cap_slots & (1u << i)) == 0) {
            continue;
        }
        fcap_t *c = &t->caps[i];
        if (!finte_handle_valid(c->handle) ||
            ((c->rights & t->cap_rights) & FINTE_R_READ) == 0) {
            continue;
        }
        fnode_t *n = finte_node_get(c->handle);
        if (n && c->epoch == n->epoch &&
            n->type == FINTE_NODE_NAMESPACE) {
            return 1;
        }
    }
    return 0;
}

static uint64_t proc_ipc_send_common(fproc_t *p, fflow_t *f, uint16_t cap,
                                     uint64_t buf, uint64_t len,
                                     uint32_t tag)
{
    if (!p || !f || len > FINTE_MSG_DATA) {
        return (uint64_t)-1;
    }
    fmsg_t msg;
    finte_memset(&msg, 0, sizeof(msg));
    msg.tag = tag;
    msg.len = (uint16_t)len;
    if (finte_user_copy_in(f, msg.data, buf, (size_t)len) != 0) {
        return (uint64_t)-1;
    }
    fret_t r = finte_chan_send(f, cap, &msg, 0);
    return finte_failed(r) ? (uint64_t)-1 : len;
}

static fflow_t *proc_flow_from_cap(fflow_t *f, uint64_t cap, uint32_t need)
{
    if (!f || cap >= FINTE_MAX_CAPS) {
        return NULL;
    }
    fcap_t c;
    if (finte_cap_check(f, (uint16_t)cap, need, &c) < 0) {
        return NULL;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_FLOW) {
        return NULL;
    }
    return finte_flow_lookup(c.handle);
}

static int proc_group_from_cap(fflow_t *f, uint64_t cap, uint32_t need,
                               fhandle_t *out)
{
    if (!f || !out || cap >= FINTE_MAX_CAPS) {
        return -1;
    }
    fcap_t c;
    if (finte_cap_check(f, (uint16_t)cap, need, &c) < 0) {
        return -1;
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n || n->type != FINTE_NODE_FLOW_GROUP) {
        return -1;
    }
    *out = c.handle;
    return 0;
}

uint64_t finte_proc_syscall(fproc_t *p, uint64_t nr, uint64_t a0,
                            uint64_t a1, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, void *frame)
{
    fflow_t *f = finte_flow_current();
    if (f && f->persona == FINTE_PERSONA_LINUX) {
        /* Linux persona flows enter through the compatibility runtime only;
         * the native syscall gate is closed to them. */
        return (uint64_t)-1;
    }
    if (!p) {
        p = (f && f->user) ? (fproc_t *)f->user : NULL;
    }
    if (nr == FPROC_SYS_WRITE_FD) {
        return (uint64_t)fd_write_syscall(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_SOCKET) {
        return (uint64_t)sys_socket(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_CONNECT) {
        return (uint64_t)sys_connect(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_BIND) {
        return (uint64_t)(finte_proc_socket_bind(p, (int)a0, a1, a2) == 0
                              ? 0
                              : -1);
    }
    if (nr == FPROC_SYS_SENDTO) {
        return (uint64_t)finte_proc_socket_sendto(p, (int)a0, a1, a2, a3,
                                                  a4, a5);
    }
    if (nr == FPROC_SYS_RECVFROM) {
        return (uint64_t)finte_proc_socket_recvfrom(p, (int)a0, a1, a2,
                                                    a3, a4, a5);
    }
    if (nr == FPROC_SYS_SEND) {
        return (uint64_t)fd_write_syscall(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_RECV) {
        return (uint64_t)fd_read_syscall(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_DYNSVC) {
        if (!p || !p->space || a1 == 0 || a1 >= FINTE_NAME_MAX) {
            return (uint64_t)-1;
        }
        char name[FINTE_NAME_MAX];
        if (proc_copy_in(p, name, a0, (size_t)a1) != 0) {
            return (uint64_t)-1;
        }
        name[a1] = 0;
        if (!finte_path_fs_bound(p->flow)) {
            return (uint64_t)-1;
        }
        uint64_t entry = 0;
        if (proc_load_shared(p->space, p->flow, name, &entry) != 0) {
            return (uint64_t)-1;
        }
        return entry;
    }
    if (nr == FPROC_SYS_SERVICE_REG || nr == FPROC_SYS_SERVICE_LOOK ||
        nr == FPROC_SYS_SERVICE_UNREG) {
        if (!p || a1 == 0 || a1 >= FINTE_NAME_MAX) {
            return (uint64_t)-1;
        }
        char name[FINTE_NAME_MAX];
        if (proc_copy_in(p, name, a0, (size_t)a1) != 0) {
            return (uint64_t)-1;
        }
        name[a1] = 0;
        if (nr == FPROC_SYS_SERVICE_REG) {
            if (a2 >= FINTE_MAX_CAPS || a3 > 0xFFFFFFFFull) {
                return (uint64_t)-1;
            }
            return (uint64_t)finte_service_register_rights(
                p, name, (uint16_t)a2, (uint32_t)a3);
        }
        if (nr == FPROC_SYS_SERVICE_LOOK) {
            int slot = finte_service_lookup(p, name);
            return slot < 0 ? (uint64_t)-1 : (uint64_t)slot;
        }
        return (uint64_t)finte_service_unregister(p, name);
    }
    if (nr == FPROC_SYS_WRITE) {
        if (a1 > 1024u * 1024u ||
            !proc_console_allowed(p, FINTE_R_WRITE)) {
            return (uint64_t)-1;
        }
        char buf[256];
        uint64_t left = a1;
        uint64_t at = a0;
        while (left) {
            size_t chunk = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
            if (finte_user_copy_in(f, buf, at, chunk) != 0) {
                return (uint64_t)-1;
            }
            hal_console_write(buf, chunk);
            at += chunk;
            left -= chunk;
        }
        return a1;
    }
    if (nr == FPROC_SYS_READ) {
        return (uint64_t)fd_read_syscall(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_OPEN) {
        if (!p || a2 > 4096u) {
            return (uint64_t)-1;
        }
        char path[FDISK_PATH_MAX];
        size_t n = (size_t)a2;
        if (n == 0 || n >= sizeof(path) ||
            finte_user_copy_in(f, path, a0, n) != 0) {
            return (uint64_t)-1;
        }
        path[n] = 0;
        return (uint64_t)fd_open(p, path, (uint32_t)a1);
    }
    if (nr == FPROC_SYS_CLOSE) {
        fd_close(p, (int)a0);
        return 0;
    }
    if (nr == FPROC_SYS_PIPE) {
        int fds[2];
        if (!p || finte_proc_fd_pipe(p, fds) != 0) {
            return (uint64_t)-1;
        }
        int32_t out[2] = { fds[0], fds[1] };
        if (proc_copy_out(p, a0, out, sizeof(out)) != 0) {
            fd_close(p, fds[0]);
            fd_close(p, fds[1]);
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_SYNC) {
        return (uint64_t)(finte_disk_sync() == 0 ? 0 : -1);
    }
    if (nr == FPROC_SYS_EXEC_ARGS) {
        return sys_exec_args(p, a0, a1, a2, a3, frame);
    }
    if (nr == FPROC_SYS_DUP) {
        return (uint64_t)fd_dup(p, (int)a0, 0, 0);
    }
    if (nr == FPROC_SYS_DUP2) {
        return (uint64_t)fd_dup(p, (int)a0, (int)a1, 1);
    }
    if (nr == FPROC_SYS_FCNTL) {
        return (uint64_t)sys_fcntl(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_LSEEK) {
        ffd_t *e = fd_at(p, (int)a0);
        if (!e) {
            return (uint64_t)-1;
        }
        ffile_desc_t *o = e->ofd;
        if (o->kind != FPROC_FD_INITRD && o->kind != FPROC_FD_FILE) {
            return (uint64_t)-1;
        }
        int64_t base = 0;
        if (a2 == 1) {
            base = (int64_t)o->offset;
        } else if (a2 == 2) {
            base = (int64_t)o->size;
        } else if (a2 != 0) {
            return (uint64_t)-1;
        }
        int64_t pos = base + (int64_t)a1;
        if (pos < 0) {
            return (uint64_t)-1;
        }
        o->offset = (uint64_t)pos;
        return (uint64_t)pos;
    }
    if (nr == FPROC_SYS_MMAP) {
        return sys_mmap(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_MMAP_FILE) {
        return sys_mmap_file(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_MUNMAP) {
        return (uint64_t)sys_munmap(p, a0, a1);
    }
    if (nr == FPROC_SYS_MADVISE) {
        return (uint64_t)sys_madvise(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_MINCORE) {
        return (uint64_t)sys_mincore(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_SWAPON) {
        return (uint64_t)sys_swapon(p, a0, a1);
    }
    if (nr == FPROC_SYS_SWAPOFF) {
        return (uint64_t)sys_swapoff(p);
    }
    if (nr == FPROC_SYS_CAP_DROP) {
        if (!p || !p->flow || !f || a0 >= FINTE_MAX_CAPS ||
            !finte_cap_thread_slot_ok(f, (uint16_t)a0)) {
            return (uint64_t)-1;
        }
        int r = finte_cap_drop_index(p->flow, (uint16_t)a0);
        return r < 0 ? (uint64_t)-1 : 0;
    }
    if (nr == FPROC_SYS_CAP_MASK_TYPE) {
        if (!p || !p->flow || a0 > 0xFFFFFFFFull ||
            a1 > 0xFFFFFFFFull) {
            return (uint64_t)-1;
        }
        int r = finte_cap_mask_type(p->flow, (uint32_t)a0,
                                    (uint32_t)a1);
        return r < 0 ? (uint64_t)-1 : (uint64_t)r;
    }
    if (nr == FPROC_SYS_FORK) {
        extern uint64_t finte_proc_fork(fproc_t *parent, void *frame);
        return finte_proc_fork(p, frame);
    }
    if (nr == FPROC_SYS_EXEC) {
        extern uint64_t finte_proc_exec(fproc_t *p, uint64_t path_uva,
                                        uint64_t path_len, void *frame);
        return finte_proc_exec(p, a0, a1, frame);
    }
    if (nr == FPROC_SYS_KILL) {
        return (uint64_t)sys_kill(p, a0, a1);
    }
    if (nr == FPROC_SYS_SIGNAL) {
        return (uint64_t)sys_signal(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_SIGPROCMASK) {
        return sys_sigprocmask(p, f, a0, a1);
    }
    if (nr == FPROC_SYS_SIGRETURN) {
        const fproc_arch_ops_t *ops = fproc_arch();
        fthread_t *t = proc_current_thread(f ? f : (p ? p->flow : NULL));
        if (!p || !t || !t->sig_frame_valid || !ops->signal_restore) {
            return (uint64_t)-1;
        }
        t->sig_ret = ops->signal_restore(frame, t->sig_frame);
        t->sig_frame_valid = 0;
        t->sig_blocked = t->sig_saved_mask;
        t->altstack_active = 0;
        return t->sig_ret;
    }
    if (nr == FPROC_SYS_GETPID) {
        return p ? p->pid : 1u;
    }
    if (nr == FPROC_SYS_GETITIMER) {
        return (uint64_t)sys_getitimer(p, a0, a1);
    }
    if (nr == FPROC_SYS_ALARM) {
        return sys_alarm(p, a0);
    }
    if (nr == FPROC_SYS_SETITIMER) {
        return (uint64_t)sys_setitimer(p, a0, a1, a2);
    }
    if (nr == FPROC_SYS_WAITPID) {
        return (uint64_t)finte_proc_waitpid(p, (int32_t)a0, a1, (int)a2, 0);
    }
    if (nr == FPROC_SYS_SETPGID) {
        return (uint64_t)sys_setpgid(p, a0, a1);
    }
    if (nr == FPROC_SYS_GETPGRP) {
        return sys_getpgrp(p);
    }
    if (nr == FPROC_SYS_EXIT) {
        if (p && f) {
            proc_exit_flow(f, (int)a0);
        }
        (void)finte_disk_sync();
        hal_exit(0);
    }
    if (nr == FPROC_SYS_TIME) {
        return hal_now_ns();
    }
    if (nr == FPROC_SYS_SLEEP) {
        if (!p || !f) {
            return (uint64_t)-1;
        }
        uint64_t ns = a0;
        if (ns > 5000000000ull) {
            ns = 5000000000ull;
        }
        finte_flow_sleep(f, ns);
        return 0;
    }
    if (nr == FPROC_SYS_YIELD) {
        if (!p || !f) {
            return (uint64_t)-1;
        }
        finte_flow_yield(f);
        return 0;
    }
    if (nr == FPROC_SYS_IPC_SEND) {
        if (a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        return proc_ipc_send_common(p, f, (uint16_t)a0, a1, a2, 0);
    }
    if (nr == FPROC_SYS_IPC_SEND_TAG) {
        if (a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        return proc_ipc_send_common(p, f, (uint16_t)a0, a1, a2,
                                    (uint32_t)a3);
    }
    if (nr == FPROC_SYS_IPC_SEND_CAP) {
        if (!p || !f || a0 >= FINTE_MAX_CAPS || a1 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fmsg_t msg;
        finte_memset(&msg, 0, sizeof(msg));
        msg.tag = (uint32_t)a2;
        msg.cap_count = 1;
        msg.caps[0] = (uint16_t)a1;
        msg.len = 0;
        fret_t r = finte_chan_send(f, (uint16_t)a0, &msg, 0);
        return finte_failed(r) ? (uint64_t)-1 : a1;
    }
    if (nr == FPROC_SYS_IPC_RECV) {
        if (!p || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fmsg_t msg;
        fret_t r = finte_chan_recv(f, (uint16_t)a0, &msg, 0);
        if (finte_failed(r)) {
            return (uint64_t)-1;
        }
        uint64_t n = msg.len;
        if (n > a2) {
            n = a2;
        }
        if (n && finte_user_copy_out(f, a1, msg.data, (size_t)n) != 0) {
            for (uint8_t i = 0; i < msg.cap_count; i++) {
                (void)finte_cap_drop_index(f, msg.caps[i]);
            }
            return (uint64_t)-1;
        }
        if (msg.cap_count > 0 && a2 == 0) {
            int first = msg.caps[0];
            for (uint8_t i = 1; i < msg.cap_count; i++) {
                (void)finte_cap_drop_index(f, msg.caps[i]);
            }
            return (uint64_t)first;
        }
        for (uint8_t i = 0; i < msg.cap_count; i++) {
            (void)finte_cap_drop_index(f, msg.caps[i]);
        }
        return n;
    }
    if (nr == FPROC_SYS_IPC_RECV_TAG) {
        if (!p || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fmsg_t msg;
        fret_t r = finte_chan_recv(f, (uint16_t)a0, &msg, 0);
        if (finte_failed(r)) {
            return (uint64_t)-1;
        }
        if (msg.cap_count > 0) {
            for (uint8_t i = 0; i < msg.cap_count; i++) {
                (void)finte_cap_drop_index(f, msg.caps[i]);
            }
            return (uint64_t)-1;
        }
        uint64_t n = msg.len;
        if (n > a2) {
            n = a2;
        }
        if (n && finte_user_copy_out(f, a1, msg.data, (size_t)n) != 0) {
            return (uint64_t)-1;
        }
        if (a3 && proc_copy_out(p, a3, &msg.tag, sizeof(msg.tag)) != 0) {
            return (uint64_t)-1;
        }
        return n;
    }
    if (nr == FPROC_SYS_IPC_RECV_CAP) {
        if (!p || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fmsg_t msg;
        fret_t r = finte_chan_recv(f, (uint16_t)a0, &msg, 0);
        if (finte_failed(r)) {
            return (uint64_t)-1;
        }
        if (a2 == 0) {
            /* Legacy form: cap-only receive contract. */
            if (msg.cap_count == 0) {
                return (uint64_t)-1;
            }
            if (a1 && proc_copy_out(p, a1, &msg.tag, sizeof(msg.tag)) != 0) {
                for (uint8_t i = 0; i < msg.cap_count; i++) {
                    (void)finte_cap_drop_index(f, msg.caps[i]);
                }
                return (uint64_t)-1;
            }
            int first = msg.caps[0];
            for (uint8_t i = 1; i < msg.cap_count; i++) {
                (void)finte_cap_drop_index(f, msg.caps[i]);
            }
            return (uint64_t)first;
        }
        /* Extended form (a2 != 0): copy bounded message data to a2, optional
         * tag to a1, and write the first attached cap (or -1) to a4. */
        uint64_t n = msg.len;
        if (n > a3) {
            n = a3;
        }
        if ((n && proc_copy_out(p, a2, msg.data, (size_t)n) != 0) ||
            (a1 && proc_copy_out(p, a1, &msg.tag, sizeof(msg.tag)) != 0)) {
            for (uint8_t i = 0; i < msg.cap_count; i++) {
                (void)finte_cap_drop_index(f, msg.caps[i]);
            }
            return (uint64_t)-1;
        }
        int cap = -1;
        if (msg.cap_count > 0) {
            cap = msg.caps[0];
            for (uint8_t i = 1; i < msg.cap_count; i++) {
                (void)finte_cap_drop_index(f, msg.caps[i]);
            }
        }
        if (a4) {
            if (proc_copy_out(p, a4, &cap, sizeof(cap)) != 0) {
                if (cap >= 0) {
                    (void)finte_cap_drop_index(f, (uint16_t)cap);
                }
                return (uint64_t)-1;
            }
        } else if (cap >= 0) {
            (void)finte_cap_drop_index(f, (uint16_t)cap);
        }
        return n;
    }
    if (nr == FPROC_SYS_CHAN_CREATE) {
        if (!p || !f || !proc_has_readable_namespace(f) ||
            a0 > 0xFFFFFFFFull || a1 > 0xFFFFFFFFull) {
            return (uint64_t)-1;
        }
        /* Creating an endpoint is an IPC-namespace operation: require a
         * readable namespace capability, then install full local rights on
         * the caller's Flow. Forked children inherit the capability and can
         * narrow rights via CAP_MASK_TYPE / CAP_DROP before serving. */
        uint32_t rights = a0 ? (uint32_t)a0
                             : (FINTE_R_SEND | FINTE_R_RECV |
                                FINTE_R_GRANT | FINTE_R_CONTROL);
        uint32_t capacity = a1 ? (uint32_t)a1 : 4u;
        if (capacity > FINTE_CHAN_CAP) {
            capacity = FINTE_CHAN_CAP;
        }
        fhandle_t ch = finte_channel_create("user-chan", (uint16_t)capacity);
        if (!finte_handle_valid(ch)) {
            return (uint64_t)-1;
        }
        int slot = finte_cap_install(f, ch, rights);
        if (slot < 0) {
            finte_node_unref(ch);
            return (uint64_t)-1;
        }
        return (uint64_t)slot;
    }
    if (nr == FPROC_SYS_CHAN_ENDPOINT_CREATE) {
        if (!p || !p->space || !f || !proc_has_readable_namespace(f) ||
            a0 > 0xFFFFFFFFull || a1 > 0xFFFFFFFFull ||
            a2 > 0xFFFFFFFFull) {
            return (uint64_t)-1;
        }
        uint32_t ra = a0 ? (uint32_t)a0 : FPROC_ENDPOINT_RIGHTS;
        uint32_t rb = a1 ? (uint32_t)a1 : FPROC_ENDPOINT_RIGHTS;
        if ((ra & ~(uint32_t)FPROC_ENDPOINT_RIGHTS) != 0 ||
            (rb & ~(uint32_t)FPROC_ENDPOINT_RIGHTS) != 0) {
            return (uint64_t)-1;
        }
        uint32_t capacity = a2 ? (uint32_t)a2 : 4u;
        if (capacity > FINTE_CHAN_CAP) {
            capacity = FINTE_CHAN_CAP;
        }
        if (!a3) {
            return (uint64_t)-1;
        }
        fhandle_t ha = FINTE_HANDLE_NONE;
        fhandle_t hb = FINTE_HANDLE_NONE;
        if (finte_endpoint_create_pair("user-endpoint", (uint16_t)capacity,
                                       &ha, &hb) != 0) {
            return (uint64_t)-1;
        }
        int sa = finte_cap_install(f, ha, ra);
        if (sa < 0) {
            finte_node_unref(ha);
            finte_node_unref(hb);
            return (uint64_t)-1;
        }
        int sb = finte_cap_install(f, hb, rb);
        if (sb < 0) {
            (void)finte_cap_drop_index(f, (uint16_t)sa);
            finte_node_unref(hb);
            return (uint64_t)-1;
        }
        int pair[2] = { sa, sb };
        if (proc_copy_out(p, a3, pair, sizeof(pair)) != 0) {
            (void)finte_cap_drop_index(f, (uint16_t)sa);
            (void)finte_cap_drop_index(f, (uint16_t)sb);
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_CHAN_INFO) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fchan_info_t info;
        fret_t r = finte_chan_info_cap(f, (uint16_t)a0, &info);
        if (finte_failed(r)) {
            return (uint64_t)-1;
        }
        if (proc_copy_out(p, a1, &info, sizeof(info)) != 0) {
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_CHAN_CLOSE) {
        if (!p || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fret_t r = finte_chan_close(f, (uint16_t)a0);
        return finte_failed(r) ? (uint64_t)-1 : 0;
    }
    if (nr == FPROC_SYS_FS_NS_ROOT) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a1 == 0 || a2 == 0) {
            return (uint64_t)-1;
        }
        char root[FDISK_PATH_MAX];
        int n = finte_path_ns_root_copy(f, (uint16_t)a0, root, sizeof(root));
        if (n < 0 || (uint64_t)n + 1u > a2) {
            return (uint64_t)-1;
        }
        if (proc_copy_out(p, a1, root, (size_t)n + 1u) != 0) {
            return (uint64_t)-1;
        }
        return (uint64_t)n;
    }
    if (nr == FPROC_SYS_FS_OPEN) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a3 > 0xFFFFFFFFull || a1 == 0 || a2 == 0 ||
            a2 >= FDISK_PATH_MAX) {
            return (uint64_t)-1;
        }
        char path[FDISK_PATH_MAX];
        if (proc_copy_in(p, path, a1, (size_t)a2) != 0) {
            return (uint64_t)-1;
        }
        path[a2] = 0;
        int slot = -1;
        int rc = finte_path_service_open(f, (uint16_t)a0, path,
                                         (uint32_t)a3, &slot);
        return rc == 0 && slot >= 0 ? (uint64_t)slot : (uint64_t)-1;
    }
    if (nr == FPROC_SYS_FS_STAT) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a1 == 0 || a2 == 0 ||
            a2 >= FDISK_PATH_MAX) {
            return (uint64_t)-1;
        }
        char path[FDISK_PATH_MAX];
        if (proc_copy_in(p, path, a1, (size_t)a2) != 0) {
            return (uint64_t)-1;
        }
        path[a2] = 0;
        fdfs_stat_t st;
        if (finte_path_service_stat(f, (uint16_t)a0, path, &st) != 0) {
            return (uint64_t)-1;
        }
        if (proc_copy_out(p, a3, &st, sizeof(st)) != 0) {
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_FS_RENAME) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a1 == 0 || a2 == 0 ||
            a2 >= FDISK_PATH_MAX || a3 == 0 || a4 == 0 ||
            a4 >= FDISK_PATH_MAX) {
            return (uint64_t)-1;
        }
        char from[FDISK_PATH_MAX];
        char to[FDISK_PATH_MAX];
        if (proc_copy_in(p, from, a1, (size_t)a2) != 0 ||
            proc_copy_in(p, to, a3, (size_t)a4) != 0) {
            return (uint64_t)-1;
        }
        from[a2] = 0;
        to[a4] = 0;
        return finte_path_service_rename(f, (uint16_t)a0, from, to) == 0
                   ? 0
                   : (uint64_t)-1;
    }
    if (nr == FPROC_SYS_FS_UNLINK) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a1 == 0 || a2 == 0 ||
            a2 >= FDISK_PATH_MAX) {
            return (uint64_t)-1;
        }
        char path[FDISK_PATH_MAX];
        if (proc_copy_in(p, path, a1, (size_t)a2) != 0) {
            return (uint64_t)-1;
        }
        path[a2] = 0;
        return finte_path_service_unlink(f, (uint16_t)a0, path) == 0
                   ? 0
                   : (uint64_t)-1;
    }
    if (nr == FPROC_SYS_FS_RESOLVE) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a5 > 0xFFFFFFFFull || a1 == 0 || a2 == 0 ||
            a2 >= FDISK_PATH_MAX || a3 == 0 || a4 < 2 ||
            a4 > FDISK_PATH_MAX) {
            return (uint64_t)-1;
        }
        uint32_t need = (uint32_t)a5;
        if ((need & ~(uint32_t)(FINTE_R_READ | FINTE_R_WRITE)) != 0) {
            return (uint64_t)-1;
        }
        if (need == 0) {
            need = FINTE_R_READ;
        }
        char path[FDISK_PATH_MAX];
        if (proc_copy_in(p, path, a1, (size_t)a2) != 0) {
            return (uint64_t)-1;
        }
        path[a2] = 0;
        char full[FDISK_PATH_MAX];
        if (finte_path_resolve_cap(f, (uint16_t)a0, need, path, full,
                                   sizeof(full)) != 0) {
            return (uint64_t)-1;
        }
        size_t n = finte_strlen(full);
        if (n + 1u > a4 || proc_copy_out(p, a3, full, n + 1u) != 0) {
            return (uint64_t)-1;
        }
        return (uint64_t)n;
    }
    if (nr == FPROC_SYS_NS_COMPOSE) {
        if (!p || !p->space || !f || a0 == 0 || a1 == 0 ||
            a1 > FINTE_NS_MAX_MOUNTS) {
            return (uint64_t)-1;
        }
        _Static_assert(FDISK_PATH_MAX == FINTE_ABI_NS_PATH_MAX,
                       "namespace mount path width mismatch");
        _Static_assert(sizeof(finte_ns_mount_spec_t) == 104u,
                       "namespace mount spec layout");
        fnamespace_mount_t entries[FINTE_NS_MAX_MOUNTS];
        finte_memset(entries, 0, sizeof(entries));
        uint32_t count = 0;
        uint32_t union_rights = 0;
        for (uint32_t i = 0; i < (uint32_t)a1; i++) {
            finte_ns_mount_spec_t spec;
            uint64_t off = a0 + (uint64_t)i * sizeof(spec);
            if (proc_copy_in(p, &spec, off, sizeof(spec)) != 0) {
                return (uint64_t)-1;
            }
            if (spec.flags != 0 || spec.source_cap >= FINTE_MAX_CAPS) {
                return (uint64_t)-1;
            }
            size_t vlen = 0;
            while (vlen < sizeof(spec.vpath) && spec.vpath[vlen]) {
                vlen++;
            }
            if (vlen == 0 || vlen >= sizeof(spec.vpath) ||
                !finte_path_is_canonical(spec.vpath)) {
                return (uint64_t)-1;
            }
            fcap_t c;
            if (finte_cap_check(f, (uint16_t)spec.source_cap, 0, &c) < 0) {
                return (uint64_t)-1;
            }
            fnode_t *sn = finte_node_get(c.handle);
            if (!sn || sn->type != FINTE_NODE_NAMESPACE ||
                sn->index >= FINTE_MAX_NAMESPACES) {
                return (uint64_t)-1;
            }
            fnamespace_t *src = &finte_core.namespaces[sn->index];
            if (!src->in_use || c.rights == 0) {
                return (uint64_t)-1;
            }
            for (uint32_t mi = 0;; mi++) {
                fnamespace_mount_t sm;
                finte_memset(&sm, 0, sizeof(sm));
                if (src->mounts && src->mount_count) {
                    if (mi >= src->mount_count) {
                        break;
                    }
                    sm = src->mounts[mi];
                } else if (mi == 0) {
                    finte_strlcpy(sm.vpath, "/", sizeof(sm.vpath));
                    finte_strlcpy(sm.root, src->root, sizeof(sm.root));
                    sm.rights = FINTE_R_READ | FINTE_R_WRITE;
                } else {
                    break;
                }
                char combined[FDISK_PATH_MAX];
                if (finte_strcmp(spec.vpath, "/") == 0) {
                    finte_strlcpy(combined, sm.vpath, sizeof(combined));
                } else if (finte_strcmp(sm.vpath, "/") == 0) {
                    finte_strlcpy(combined, spec.vpath, sizeof(combined));
                } else if (finte_format(combined, sizeof(combined), "%s%s",
                                        spec.vpath, sm.vpath) < 0) {
                    return (uint64_t)-1;
                }
                if (!finte_path_is_canonical(combined)) {
                    return (uint64_t)-1;
                }
                uint32_t rights = c.rights & sm.rights;
                if (rights == 0) {
                    continue;
                }
                if (count >= FINTE_NS_MAX_MOUNTS) {
                    return (uint64_t)-1;
                }
                for (uint32_t j = 0; j < count; j++) {
                    if (finte_strcmp(entries[j].vpath, combined) == 0) {
                        return (uint64_t)-1;
                    }
                }
                finte_strlcpy(entries[count].vpath, combined,
                              sizeof(entries[count].vpath));
                finte_strlcpy(entries[count].root, sm.root,
                              sizeof(entries[count].root));
                entries[count].rights = rights;
                entries[count].reserved = 0;
                union_rights |= rights;
                count++;
            }
        }
        if (count == 0 || union_rights == 0) {
            return (uint64_t)-1;
        }
        fhandle_t nh = finte_namespace_compose("composed", entries, count);
        if (!finte_handle_valid(nh)) {
            return (uint64_t)-1;
        }
        int slot = finte_cap_install(f, nh, union_rights);
        if (slot < 0) {
            finte_node_unref(nh);
            return (uint64_t)-1;
        }
        return (uint64_t)slot;
    }
    if (nr == FPROC_SYS_FS_BIND) {
        if (!p || !p->flow || !f || a0 >= FINTE_MAX_CAPS ||
            a1 >= FINTE_MAX_CAPS || a2 != 0) {
            return (uint64_t)-1;
        }
        fcap_t req;
        fcap_t rep;
        if (finte_cap_check(f, (uint16_t)a0, FINTE_R_SEND, &req) < 0 ||
            finte_cap_check(f, (uint16_t)a1, FINTE_R_RECV, &rep) < 0) {
            return (uint64_t)-1;
        }
        fnode_t *rn = finte_node_get(req.handle);
        fnode_t *pn = finte_node_get(rep.handle);
        if (!rn || (rn->type != FINTE_NODE_CHANNEL &&
                    rn->type != FINTE_NODE_ENDPOINT) ||
            !pn || (pn->type != FINTE_NODE_CHANNEL &&
                    pn->type != FINTE_NODE_ENDPOINT)) {
            return (uint64_t)-1;
        }
        fthread_t *t = finte_cap_target_thread(f);
        if (!t) {
            return (uint64_t)-1;
        }
        t->fs_req_cap = (int16_t)a0;
        t->fs_rep_cap = (int16_t)a1;
        t->fs_bound = 1;
        return 0;
    }
    if (nr == FPROC_SYS_FS_OPEN_CRED) {
        if (!p || !p->space || !f || a0 >= FINTE_MAX_CAPS ||
            a3 > 0xFFFFFFFFull || a4 > 0xFFFFFFFFull ||
            a5 > 0xFFFFFFFFull || a1 == 0 || a2 == 0 ||
            a2 >= FDISK_PATH_MAX) {
            return (uint64_t)-1;
        }
        char path[FDISK_PATH_MAX];
        if (proc_copy_in(p, path, a1, (size_t)a2) != 0) {
            return (uint64_t)-1;
        }
        path[a2] = 0;
        int slot = -1;
        int rc = finte_path_service_open_as(
            f, (uint16_t)a0, path, (uint32_t)a3, (uint32_t)a4,
            (uint32_t)a5, &slot);
        return rc == 0 && slot >= 0 ? (uint64_t)slot : (uint64_t)-1;
    }
    if (nr == FPROC_SYS_FD_FROM_CAP) {
        if (!p || !p->flow || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fcap_t c;
        if (finte_cap_check(f, (uint16_t)a0, 0, &c) < 0) {
            return (uint64_t)-1;
        }
        fnode_t *n = finte_node_get(c.handle);
        if (!n || n->type != FINTE_NODE_FILE ||
            (c.rights & (FINTE_R_READ | FINTE_R_WRITE)) == 0) {
            return (uint64_t)-1;
        }
        int fd = fd_alloc(p, 0);
        if (fd < 0) {
            return (uint64_t)-1;
        }
        ffile_desc_t *o = ofd_alloc(FPROC_FD_FILE);
        if (!o) {
            return (uint64_t)-1;
        }
        o->flags = (c.rights & FINTE_R_WRITE) ? 3u : 1u;
        o->rights = c.rights & (FINTE_R_READ | FINTE_R_WRITE);
        o->handle = c.handle;
        finte_node_ref(c.handle);
        int64_t sz = finte_file_handle_size(c.handle);
        o->size = sz > 0 ? (uint64_t)sz : 0;
        o->path[0] = 0;
        if (fd_bind(p, fd, o, 0) != 0) {
            ofd_unref(o);
            return (uint64_t)-1;
        }
        return (uint64_t)fd;
    }
    if (nr >= FPROC_SYS_DEV_COUNT && nr <= FPROC_SYS_DEV_RESET) {
        if (!p || !p->flow || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        if (nr == FPROC_SYS_DEV_COUNT || nr == FPROC_SYS_DEV_INFO ||
            nr == FPROC_SYS_DEV_CLAIM) {
            fcap_t mc;
            if (finte_cap_check(f, (uint16_t)a0, FINTE_R_CONTROL, &mc) <
                0) {
                return (uint64_t)-1;
            }
            fnode_t *mn = finte_node_get(mc.handle);
            if (!mn || mn->type != FINTE_NODE_DEVMGR) {
                return (uint64_t)-1;
            }
            if (nr == FPROC_SYS_DEV_COUNT) {
                return finte_device_count();
            }
            if (nr == FPROC_SYS_DEV_INFO) {
                fdevice_info_t info;
                if (a1 > 0xFFFFFFFFull ||
                    finte_device_info_get((uint32_t)a1, &info) != 0 ||
                    proc_copy_out(p, a2, &info, sizeof(info)) != 0) {
                    return (uint64_t)-1;
                }
                return 0;
            }
            if (a1 > 0xFFFFFFFFull || a2 > 0xFFFFFFFFull) {
                return (uint64_t)-1;
            }
            uint16_t slot = 0;
            int rc = finte_device_claim(p, (uint16_t)a0, (uint32_t)a1,
                                        (uint32_t)a2, &slot);
            return rc == 0 ? (uint64_t)slot : (uint64_t)-1;
        }
        if (nr == FPROC_SYS_DEV_MMIO_MAP) {
            uint64_t va = 0;
            if (finte_device_mmio_map(p, (uint16_t)a0, &va) != 0) {
                return (uint64_t)-1;
            }
            return va;
        }
        if (nr == FPROC_SYS_DEV_DMA_ALLOC) {
            fdevice_buffer_info_t out;
            if (a1 > 0xFFFFFFFFull ||
                finte_device_dma_alloc(p, (uint16_t)a0, (uint32_t)a1,
                                       &out) != 0 ||
                proc_copy_out(p, a2, &out, sizeof(out)) != 0) {
                return (uint64_t)-1;
            }
            return 0;
        }
        if (nr == FPROC_SYS_DEV_QUEUE_ALLOC) {
            fdevice_buffer_info_t out;
            if (a1 > 0xFFFFFFFFull ||
                finte_device_queue_alloc(p, (uint16_t)a0, (uint32_t)a1,
                                         &out) != 0 ||
                proc_copy_out(p, a2, &out, sizeof(out)) != 0) {
                return (uint64_t)-1;
            }
            return 0;
        }
        if (nr == FPROC_SYS_DEV_IRQ_BIND) {
            int rc = finte_device_irq_bind(p, (uint16_t)a0);
            return rc >= 0 ? (uint64_t)rc : (uint64_t)-1;
        }
        if (nr == FPROC_SYS_DEV_IRQ_ACK) {
            return finte_device_irq_ack(p, (uint16_t)a0) == 0
                       ? 0
                       : (uint64_t)-1;
        }
        if (nr == FPROC_SYS_DEV_FAULT_INFO) {
            fdevice_fault_info_t out;
            if (finte_device_fault_info(p, (uint16_t)a0, &out) != 0 ||
                proc_copy_out(p, a1, &out, sizeof(out)) != 0) {
                return (uint64_t)-1;
            }
            return 0;
        }
        if (nr == FPROC_SYS_DEV_RELEASE) {
            return finte_device_release(p, (uint16_t)a0) == 0
                       ? 0
                       : (uint64_t)-1;
        }
        if (nr == FPROC_SYS_DEV_RESET) {
            return finte_device_reset(p, (uint16_t)a0) == 0
                       ? 0
                       : (uint64_t)-1;
        }
        return (uint64_t)-1;
    }
    if (nr == FPROC_SYS_THREAD_CREATE) {
        if (!p || !p->space || !f ||
            (a3 & ~(uint64_t)FINTE_THREAD_CREATE_RESTRICT) != 0 ||
            a0 < FPROC_USER_BASE || a0 >= FPROC_USER_LIMIT ||
            (a2 & 0xFull) != 0 || a2 < FPROC_USER_BASE + 32u ||
            a2 > FPROC_USER_LIMIT) {
            return (uint64_t)-1;
        }
        uint64_t page = a0 & ~0xFFFull;
        if (finte_as_translate(p->space, page, 0) == 0 ||
            (finte_as_prot(p->space, page) & FPROC_PROT_EXEC) == 0 ||
            proc_user_range(p, a2 - 16u, 16u, 1) != 0) {
            return (uint64_t)-1;
        }
        fthread_t *cur = proc_current_thread(f);
        uint32_t cap_slots =
            cur ? cur->cap_slots : FINTE_CAP_SLOTS_ALL;
        uint32_t cap_rights = cur ? cur->cap_rights : FINTE_R_ALL;
        if (a3 & FINTE_THREAD_CREATE_RESTRICT) {
            if ((a4 >> 32) != 0 ||
                (a5 & ~(uint64_t)FINTE_R_ALL) != 0) {
                return (uint64_t)-1;
            }
            cap_slots &= (uint32_t)a4;
            cap_rights &= (uint32_t)a5;
        }
        uint32_t tid = 0;
        fret_t r = finte_flow_thread_create_user(
            f->self, user_thread_entry, a0, a1, a2, 0, 0,
            cur ? cur->sig_blocked : 0, cap_slots, cap_rights, &tid);
        return finte_failed(r) ? (uint64_t)-1 : (uint64_t)tid;
    }
    if (nr == FPROC_SYS_THREAD_JOIN) {
        if (!p || !p->space || !f || a0 == 0 ||
            a0 > FINTE_MAX_FLOW_THREADS) {
            return (uint64_t)-1;
        }
        int code = 0;
        fret_t r = finte_flow_thread_join(f->self, (uint32_t)a0, &code);
        if (finte_failed(r)) {
            return (uint64_t)-1;
        }
        if (a1 && proc_copy_out(p, a1, &code, sizeof(code)) != 0) {
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_THREAD_EXIT) {
        if (!f) {
            return (uint64_t)-1;
        }
        finte_flow_exit(f, (int)a0);
        return (uint64_t)-1;
    }
    if (nr == FPROC_SYS_THREAD_SET_TLS ||
        nr == FPROC_SYS_THREAD_GET_TLS) {
        if (!p || !p->space || !f) {
            return (uint64_t)-1;
        }
        fthread_t *t = finte_thread_current();
        if (!t || t->flow != f || !t->ctx) {
            return (uint64_t)-1;
        }
        if (nr == FPROC_SYS_THREAD_GET_TLS) {
            return t->ctx->fs_base;
        }
        uint64_t base = a0;
        if (base != 0 &&
            (base < FPROC_USER_BASE || base >= FPROC_USER_LIMIT)) {
            return (uint64_t)-1;
        }
        t->initial_fs_base = base;
        t->ctx->fs_base = base;
        hal_user_set_fs(base);
        return 0;
    }
    if (nr == FPROC_SYS_FLOW_SELF_CAP) {
        const uint64_t allowed = FINTE_R_READ | FINTE_R_CONTROL |
                                 FINTE_R_SIGNAL | FINTE_R_GRANT;
        if (!f || a0 == 0 || (a0 & ~allowed) != 0) {
            return (uint64_t)-1;
        }
        int slot = finte_cap_install(f, f->self, (uint32_t)a0);
        return slot < 0 ? (uint64_t)-1 : (uint64_t)slot;
    }
    if (nr == FPROC_SYS_FLOW_INFO_CAP) {
        if (!p || !p->space || !f || a1 == 0 || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fcap_t c;
        if (finte_cap_check(f, (uint16_t)a0, FINTE_R_READ, &c) < 0) {
            return (uint64_t)-1;
        }
        fnode_t *n = finte_node_get(c.handle);
        if (!n || n->type != FINTE_NODE_FLOW) {
            return (uint64_t)-1;
        }
        fflow_t *tf = finte_flow_lookup(c.handle);
        if (!tf) {
            return (uint64_t)-1;
        }
        finte_flow_info_t info;
        finte_memset(&info, 0, sizeof(info));
        info.handle = tf->self;
        info.state = tf->state;
        info.persona = tf->persona;
        info.fuel = tf->fuel;
        info.fuel_max = tf->fuel_max;
        info.caps = finte_cap_table_count(tf);
        finte_strlcpy(info.name, tf->name, sizeof(info.name));
        info.mode = tf->mode;
        info.threads = tf->thread_count;
        info.live_threads = tf->live_threads;
        info.running_threads = __atomic_load_n(&tf->running_threads,
                                               __ATOMIC_ACQUIRE);
        info.flags = (tf->suspended ? FINTE_ABI_FLOW_FLAG_SUSPENDED : 0) |
                     (tf->terminating ? FINTE_ABI_FLOW_FLAG_TERMINATING : 0);
        if (proc_copy_out(p, a1, &info, sizeof(info)) != 0) {
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_FLOW_SUSPEND_CAP) {
        fflow_t *tf = proc_flow_from_cap(f, a0, FINTE_R_CONTROL);
        if (!tf) {
            return (uint64_t)-1;
        }
        return finte_failed(finte_flow_suspend(tf->self)) ? (uint64_t)-1 : 0;
    }
    if (nr == FPROC_SYS_FLOW_RESUME_CAP) {
        fflow_t *tf = proc_flow_from_cap(f, a0, FINTE_R_CONTROL);
        if (!tf) {
            return (uint64_t)-1;
        }
        return finte_failed(finte_flow_resume(tf->self)) ? (uint64_t)-1 : 0;
    }
    if (nr == FPROC_SYS_FLOW_TERMINATE_CAP) {
        fflow_t *tf = proc_flow_from_cap(f, a0, FINTE_R_CONTROL);
        if (!tf) {
            return (uint64_t)-1;
        }
        if (finte_failed(finte_flow_terminate(tf->self, (int)a1))) {
            return (uint64_t)-1;
        }
        if (tf == f) {
            finte_flow_exit(f, (int)a1);
        }
        return 0;
    }
    if (nr == FPROC_SYS_FLOW_GROUP_CREATE) {
        if (!f) {
            return (uint64_t)-1;
        }
        fhandle_t g = finte_flow_group_create("flow-group");
        if (!finte_handle_valid(g)) {
            return (uint64_t)-1;
        }
        int slot = finte_cap_install(f, g, FINTE_R_READ | FINTE_R_CONTROL |
                                           FINTE_R_GRANT);
        if (slot < 0) {
            finte_node_unref(g);
            return (uint64_t)-1;
        }
        return (uint64_t)slot;
    }
    if (nr == FPROC_SYS_FLOW_GROUP_ADD) {
        fhandle_t gh = FINTE_HANDLE_NONE;
        if (proc_group_from_cap(f, a0, FINTE_R_CONTROL, &gh) != 0) {
            return (uint64_t)-1;
        }
        fflow_t *tf = proc_flow_from_cap(f, a1, FINTE_R_CONTROL);
        if (!tf) {
            return (uint64_t)-1;
        }
        return finte_failed(finte_flow_group_add(gh, tf->self)) ? (uint64_t)-1
                                                                 : 0;
    }
    if (nr == FPROC_SYS_FLOW_GROUP_REMOVE) {
        fhandle_t gh = FINTE_HANDLE_NONE;
        if (proc_group_from_cap(f, a0, FINTE_R_CONTROL, &gh) != 0 ||
            a1 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fcap_t fc;
        if (finte_cap_check(f, (uint16_t)a1, 0, &fc) < 0) {
            return (uint64_t)-1;
        }
        fnode_t *fn = finte_node_get(fc.handle);
        if (!fn || fn->type != FINTE_NODE_FLOW) {
            return (uint64_t)-1;
        }
        return finte_failed(finte_flow_group_remove(gh, fc.handle))
                   ? (uint64_t)-1
                   : 0;
    }
    if (nr == FPROC_SYS_FLOW_GROUP_COUNT) {
        fhandle_t gh = FINTE_HANDLE_NONE;
        if (proc_group_from_cap(f, a0, FINTE_R_READ, &gh) != 0) {
            return (uint64_t)-1;
        }
        return finte_flow_group_count(gh);
    }
    if (nr == FPROC_SYS_FLOW_GROUP_SUSPEND ||
        nr == FPROC_SYS_FLOW_GROUP_RESUME ||
        nr == FPROC_SYS_FLOW_GROUP_TERMINATE) {
        fhandle_t gh = FINTE_HANDLE_NONE;
        if (proc_group_from_cap(f, a0, FINTE_R_CONTROL, &gh) != 0) {
            return (uint64_t)-1;
        }
        fret_t r;
        if (nr == FPROC_SYS_FLOW_GROUP_SUSPEND) {
            r = finte_flow_group_suspend(gh);
        } else if (nr == FPROC_SYS_FLOW_GROUP_RESUME) {
            r = finte_flow_group_resume(gh);
        } else {
            r = finte_flow_group_terminate(gh, (int)a1);
        }
        if (finte_failed(r)) {
            return (uint64_t)-1;
        }
        if (f && f->terminating && nr == FPROC_SYS_FLOW_GROUP_TERMINATE) {
            finte_flow_exit(f, (int)a1);
        }
        return 0;
    }
    if (nr == FPROC_SYS_SERVICE_AUDIT) {
        if (!p || !p->space) {
            return (uint64_t)-1;
        }
        fservice_audit_t au;
        finte_service_audit_get(&au);
        if (proc_copy_out(p, a0, &au, sizeof(au)) != 0) {
            return (uint64_t)-1;
        }
        return 0;
    }
    if (nr == FPROC_SYS_ABI_INFO) {
        if (!p || !p->space || !a1) {
            return (uint64_t)-1;
        }
        if (a0 != 0 && a0 != (uint64_t)FINTE_ABI_MAJOR) {
            return (uint64_t)-1;
        }
        if ((a3 & ~(uint64_t)FINTE_ABI_SUPPORTED_FEATURES) != 0) {
            return (uint64_t)-1;
        }
        if (a2 < (uint64_t)sizeof(finte_abi_info_t) || a2 > 4096u) {
            return (uint64_t)-1;
        }
        finte_abi_info_t info;
        finte_memset(&info, 0, sizeof(info));
        info.magic = FINTE_ABI_MAGIC;
        info.kernel_version = ((uint64_t)FINTE_VERSION_MAJOR << 16) |
                              ((uint64_t)FINTE_VERSION_MINOR << 8) |
                              FINTE_VERSION_PATCH;
        info.abi_major = FINTE_ABI_MAJOR;
        info.abi_minor = FINTE_ABI_MINOR;
        info.struct_size = (unsigned)sizeof(info);
        info.pointer_bits = FINTE_ABI_POINTER_BITS;
        info.page_size = FINTE_ABI_PAGE_SIZE;
        info.max_syscall = FINTE_ABI_MAX_SYSCALL;
        info.features = FINTE_ABI_SUPPORTED_FEATURES;
        info.flags = 0;
        if (proc_copy_out(p, a1, &info, sizeof(info)) != 0) {
            return (uint64_t)-1;
        }
        /* Forward-compatible zero-fill for a caller using a newer, larger
         * ABI info structure. */
        uint64_t off = sizeof(info);
        uint64_t zero = 0;
        while (off < a2) {
            uint64_t chunk = a2 - off;
            if (chunk > sizeof(zero)) {
                chunk = sizeof(zero);
            }
            if (a1 + off < a1 ||
                proc_copy_out(p, a1 + off, &zero, (size_t)chunk) != 0) {
                return (uint64_t)-1;
            }
            off += chunk;
        }
        return 0;
    }
    if (nr == FPROC_SYS_SHM_ADDR) {
        return p ? FPROC_SHARED_VA : 0;
    }
    if (nr == FPROC_SYS_ARENA_MAP) {
        if (!p || !f || a0 >= FINTE_MAX_CAPS) {
            return (uint64_t)-1;
        }
        fcap_t c;
        if (finte_cap_check(f, (uint16_t)a0, FINTE_R_WRITE, &c) < 0 ||
            !(c.flags & FINTE_CAP_SCOPED) || c.length == 0 ||
            c.length > FPROC_ARENA_MAX_PAGES * 4096ull) {
            return (uint64_t)-1;
        }
        fnode_t *n = finte_node_get(c.handle);
        if (!n || n->type != FINTE_NODE_ARENA) {
            return (uint64_t)-1;
        }
        farena_t *a = &finte_core.arenas[n->index];
        if (c.offset + c.length > a->size) {
            return (uint64_t)-1;
        }
        for (uint64_t off = 0; off < c.length; off += 4096u) {
            uint64_t pa = (uint64_t)(uintptr_t)(a->base + c.offset + off);
            if (finte_as_map(p->space, FPROC_ARENA_VA + off, pa,
                             FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
                return (uint64_t)-1;
            }
        }
        return FPROC_ARENA_VA + FINTE_ARENA_BLOCK_HDR;
    }
    return (uint64_t)-1;
}

static void fork_user_entry(fflow_t *f)
{
    fproc_t *p = f ? (fproc_t *)f->user : NULL;
    if (!p || !f->thread || !f->thread->ctx) {
        finte_flow_exit(f, 1);
    }
    fhal_ctx_t *ctx = f->thread->ctx;
    ctx->addr_space = finte_as_root(p->space);
    finte_as_switch(p->space);
    uint64_t kstack_top = (uint64_t)(uintptr_t)ctx->stack + ctx->stack_size;
    fproc_arch()->enter_frame(p->fork_frame, kstack_top);
}

static const fprogram_t g_fork_program = {
    "fork-child", fork_user_entry, 1u << 20
};

static int proc_clone_fds(fproc_t *child, const fproc_t *parent)
{
    if (!child || !parent || !parent->fds) {
        return 0;
    }
    if (fd_table_grow(child, parent->fd_capacity) != 0) {
        return -1;
    }
    for (uint32_t i = 0; i < parent->fd_capacity; i++) {
        if (!parent->fds[i].ofd) {
            continue;
        }
        ffile_desc_t *o = parent->fds[i].ofd;
        ofd_ref(o);
        if (fd_bind(child, (int)i, o, parent->fds[i].fd_flags) != 0) {
            ofd_unref(o);
            return -1;
        }
    }
    return 0;
}

uint64_t finte_proc_fork(fproc_t *parent, void *frame)
{
    if (!parent || !parent->space || !parent->flow || !frame) {
        return (uint64_t)-1;
    }
    fproc_t *child = proc_alloc();
    if (!child) {
        return (uint64_t)-1;
    }
    child->pid = proc_alloc_pid();
    child->cpu = parent->cpu;
    child->uid = parent->uid;
    child->euid = parent->euid;
    child->suid = parent->suid;
    child->gid = parent->gid;
    child->egid = parent->egid;
    child->sgid = parent->sgid;
    child->console_required = parent->console_required;
    child->entry = parent->entry;
    child->stack_top = parent->stack_top;
    child->stack_low = parent->stack_low;
    child->stack_limit = parent->stack_limit;
    child->linux_brk_limit = parent->linux_brk_limit;
    child->shared_phys = parent->shared_phys;
    child->mmap_next = parent->mmap_next;
    child->fork_child = 1;
    finte_format(child->name, sizeof(child->name), "%s-child", parent->name);
    proc_maps_clone(child, parent);
    finte_memcpy(child->sigs, parent->sigs, sizeof(child->sigs));
    child->space = finte_as_clone(parent->space);
    if (!child->space) {
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-1;
    }
    if (parent->shared_phys) {
        (void)finte_as_map(child->space, FPROC_SHARED_VA, parent->shared_phys,
                           FPROC_PROT_READ | FPROC_PROT_WRITE);
    }
    child->fork_frame = hal_pages_alloc(4096);
    if (!child->fork_frame) {
        finte_as_unref(child->space);
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-1;
    }
    finte_memset(child->fork_frame, 0, 4096);
    fproc_arch()->fork_frame(child->fork_frame, frame);
    child->flow_handle = finte_flow_create_mode(child->name, &g_fork_program,
                                                1u << 20,
                                                FINTE_PERSONA_NATIVE,
                                                FINTE_FLOW_MODE_PARALLEL);
    if (!finte_handle_valid(child->flow_handle)) {
        finte_as_unref(child->space);
        hal_pages_free(child->fork_frame, 4096);
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-1;
    }
    child->flow = finte_flow_lookup(child->flow_handle);
    if (!child->flow) {
        finte_node_unref(child->flow_handle);
        finte_as_unref(child->space);
        hal_pages_free(child->fork_frame, 4096);
        hal_pages_free(child, PROC_BYTES);
        return (uint64_t)-1;
    }
    child->flow->user = child;
    child->parent = parent;
    child->pgid = parent->pgid;
    for (uint32_t i = 1; i < FPROC_MAX_SIGNALS; i++) {
        child->sigs[i].handler = parent->sigs[i].handler;
        child->sigs[i].restorer = parent->sigs[i].restorer;
    }
    fthread_t *restrict_parent = NULL;
    if (child->flow->thread) {
        fthread_t *pt = finte_thread_current();
        if (!pt || !pt->flow) {
            pt = parent->flow ? parent->flow->thread : NULL;
        }
        child->flow->thread->priority = 0;
        child->flow->thread->cpu = parent->cpu;
        if (pt) {
            restrict_parent = pt;
            child->flow->thread->sig_blocked = pt->sig_blocked;
            child->flow->thread->altstack_sp = pt->altstack_sp;
            child->flow->thread->altstack_size = pt->altstack_size;
            child->flow->thread->altstack_flags = pt->altstack_flags;
            child->flow->thread->altstack_active = 0;
        }
    }
    fthread_t *src_thread = restrict_parent;
    if (!src_thread && parent->flow) {
        src_thread = parent->flow->thread;
    }
    if (!src_thread || !child->flow->thread ||
        proc_clone_thread_caps(child->flow->thread, src_thread) != 0 ||
        proc_clone_fds(child, parent) != 0) {
        finte_proc_destroy(child);
        return (uint64_t)-1;
    }
    child->next_sibling = parent->children;
    parent->children = child;
    proc_table_add(child);
    if (finte_proc_start(child) != 0) {
        parent->children = child->next_sibling;
        finte_proc_destroy(child);
        return (uint64_t)-1;
    }
    return child->pid;
}

static int proc_child_matches(fproc_t *parent, fproc_t *c, int32_t pid)
{
    if (pid > 0) {
        return c->pid == (uint32_t)pid;
    }
    if (pid == 0) {
        return c->pgid == parent->pgid;
    }
    if (pid == -1) {
        return 1;
    }
    return c->pgid == (uint32_t)(-(int64_t)pid);
}

enum { FPROC_WAIT_NONE, FPROC_WAIT_EXIT, FPROC_WAIT_STOP, FPROC_WAIT_CONT };

/* Pick the first matching child with a reportable event. Exits win over
 * stop/continue events only when encountered first; POSIX allows any
 * eligible child to be reported. */
static fproc_t *proc_wait_scan(fproc_t *p, int32_t pid, int options,
                               int *event, fproc_t **block_on)
{
    fproc_t *match = NULL;
    *event = FPROC_WAIT_NONE;
    *block_on = NULL;
    for (fproc_t *c = p->children; c; c = c->next_sibling) {
        if (!proc_child_matches(p, c, pid)) {
            continue;
        }
        if (!match) {
            match = c;
        }
        if (!c->flow) {
            *event = FPROC_WAIT_EXIT;
            return c;
        }
        if (!*block_on) {
            *block_on = c;
        }
        if ((options & FPROC_WUNTRACED) && c->stop_pending && c->stop_acked) {
            *event = FPROC_WAIT_STOP;
            return c;
        }
        if ((options & FPROC_WCONTINUED) && c->cont_pending) {
            *event = FPROC_WAIT_CONT;
            return c;
        }
    }
    return match;
}

int finte_proc_waitpid(fproc_t *p, int32_t pid, uint64_t status_uva,
                       int options, int linux_status)
{
    const int allowed = FPROC_WNOHANG | FPROC_WUNTRACED | FPROC_WCONTINUED;
    if (!p || !p->space || !p->flow || (options & ~allowed)) {
        return -1;
    }
    fproc_t *child = NULL;
    int event = FPROC_WAIT_NONE;
    for (;;) {
        fproc_t *block_on = NULL;
        child = proc_wait_scan(p, pid, options, &event, &block_on);
        if (!child) {
            return -1;
        }
        if (event != FPROC_WAIT_NONE) {
            break;
        }
        if (options & FPROC_WNOHANG) {
            return 0;
        }
        if (proc_wait_interrupted(p) && !proc_wait_restartable(p)) {
            return -1;
        }
        if (options & (FPROC_WUNTRACED | FPROC_WCONTINUED)) {
            /* Stop/continue acknowledgements have no wake channel; poll. */
            finte_flow_sleep(p->flow, 1000000ull);
        } else {
            /* Flow exit clears child->flow before waking waiters, and the
             * process keeps the flow handle referenced, so the flow object
             * cannot be recycled under us. */
            finte_flow_wait_for(p->flow, block_on->flow);
        }
    }
    int status = 0;
    if (event == FPROC_WAIT_EXIT) {
        if (linux_status && child->term_sig) {
            status = (int)(child->term_sig & 0x7Fu);
        } else {
            status = child->faulted ? -1
                                    : (int)((child->exit_code & 0xFFu) << 8);
        }
    } else if (event == FPROC_WAIT_STOP) {
        status = (FPROC_SIGSTOP << 8) | 0x7F;
    } else {
        status = 0xFFFF;
    }
    if (status_uva != 0 &&
        proc_copy_out(p, status_uva, &status, sizeof(status)) != 0) {
        return -1;
    }
    if (event == FPROC_WAIT_STOP) {
        child->stop_pending = 0;
        return (int)child->pid;
    }
    if (event == FPROC_WAIT_CONT) {
        child->cont_pending = 0;
        return (int)child->pid;
    }
    fproc_t **link = &p->children;
    while (*link && *link != child) {
        link = &(*link)->next_sibling;
    }
    if (*link) {
        *link = child->next_sibling;
    }
    child->next_sibling = NULL;
    child->parent = NULL;
    uint32_t reaped = child->pid;
    finte_proc_destroy(child);
    return (int)reaped;
}

static void proc_exec_fds(fproc_t *p)
{
    if (!p || !p->fds) {
        return;
    }
    for (uint32_t i = 0; i < p->fd_capacity; i++) {
        if (p->fds[i].ofd &&
            (p->fds[i].fd_flags & FPROC_FD_CLOEXEC)) {
            fd_close(p, (int)i);
        }
    }
}

static int proc_copy_user_string(fproc_t *p, char *dst, size_t cap,
                                 uint64_t uva)
{
    if (!p || !dst || cap < 2 || uva == 0) {
        return -1;
    }
    for (size_t i = 0; i + 1 < cap; i++) {
        if (proc_copy_in(p, &dst[i], uva + i, 1) != 0) {
            return -1;
        }
        if (dst[i] == 0) {
            return 0;
        }
    }
    dst[cap - 1] = 0;
    return -1;
}

#if defined(FINTE_ARCH_X86_64)
uint64_t finte_proc_linux_exec(fproc_t *p, uint64_t path_uva,
                               uint64_t argv_uva, uint64_t envp_uva,
                               void *frame)
{
    if (!p || !p->space || !p->flow || !frame) {
        return (uint64_t)-(int64_t)FINTE_EINVAL;
    }
    if (__atomic_load_n(&p->thread_count, __ATOMIC_SEQ_CST) != 1) {
        return (uint64_t)-(int64_t)FINTE_ENOSYS;
    }
    char path[FDISK_PATH_MAX];
    if (proc_copy_user_string(p, path, sizeof(path), path_uva) != 0 ||
        path[0] == 0) {
        return (uint64_t)-(int64_t)FINTE_ENOENT;
    }
    if (!finte_path_fs_bound(p->flow)) {
        return (uint64_t)-(int64_t)FINTE_EACCES;
    }

    char argbuf[16][128];
    char *argv[16];
    int argc = 0;
    if (argv_uva) {
        for (; argc < 16; argc++) {
            uint64_t ptr = 0;
            if (proc_copy_in(p, &ptr, argv_uva + (uint64_t)argc * 8u,
                             sizeof(ptr)) != 0) {
                return (uint64_t)-(int64_t)FINTE_EFAULT;
            }
            if (!ptr) {
                break;
            }
            if (proc_copy_user_string(p, argbuf[argc],
                                      sizeof(argbuf[argc]), ptr) != 0) {
                return (uint64_t)-(int64_t)FINTE_ERANGE;
            }
            argv[argc] = argbuf[argc];
        }
    }
    char envbuf[16][128];
    char *envp[16];
    int envc = 0;
    if (envp_uva) {
        for (; envc < 16; envc++) {
            uint64_t ptr = 0;
            if (proc_copy_in(p, &ptr, envp_uva + (uint64_t)envc * 8u,
                             sizeof(ptr)) != 0) {
                return (uint64_t)-(int64_t)FINTE_EFAULT;
            }
            if (!ptr) {
                break;
            }
            if (proc_copy_user_string(p, envbuf[envc],
                                      sizeof(envbuf[envc]), ptr) != 0) {
                return (uint64_t)-(int64_t)FINTE_ERANGE;
            }
            envp[envc] = envbuf[envc];
        }
    }

    faddr_space_t *new = finte_as_create();
    if (!new) {
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    uint64_t entry = 0;
    uint64_t main_entry = 0;
    uint64_t at_base = 0;
    uint64_t phdr = 0;
    uint16_t phentsize = 0;
    uint16_t phnum = 0;
    uint64_t new_top = 0;
    if (proc_load_elf_linux(new, p->flow, path, &entry, &main_entry,
                            &at_base, &phdr, &phentsize, &phnum) != 0 ||
        proc_map_stack_into(new, &new_top) != 0) {
        finte_as_unref(new);
        return (uint64_t)-(int64_t)FINTE_ENOENT;
    }

    faddr_space_t *old = p->space;
    uint64_t old_top = p->stack_top;
    uint64_t old_low = p->stack_low;
    uint64_t old_entry = p->entry;
    uint64_t old_sp = p->entry_sp;
    p->space = new;
    p->stack_top = new_top;
    proc_stack_reset(p);
    p->entry_sp = 0;
    if (proc_setup_linux_stack(p, path, argv, argc, envp, envc, at_base,
                               main_entry, phdr, phentsize, phnum) != 0) {
        p->space = old;
        p->stack_top = old_top;
        p->stack_low = old_low;
        p->entry = old_entry;
        p->entry_sp = old_sp;
        finte_as_unref(new);
        return (uint64_t)-(int64_t)FINTE_ENOMEM;
    }
    uint64_t new_sp = p->entry_sp;

    /* Release the old mappings using the old space, then install the new
     * images. The new stack has already been built above. */
    p->space = old;
    proc_maps_release(p);
    p->space = new;
    proc_init_maps(p);
    p->entry = entry;
    p->entry_sp = new_sp;
    p->stack_top = new_top;
    p->clear_child_tid = 0;
    p->robust_list = 0;
    p->flow->space = new;
    fthread_t *cur = finte_proc_current_thread(p->flow);
    if (cur && cur->ctx) {
        cur->ctx->addr_space = finte_as_root(new);
        cur->ctx->fs_base = 0;
        cur->initial_fs_base = 0;
        cur->linux_frame_valid = 0;
        cur->clear_child_tid = 0;
    }
    proc_thread_reset_signal_on_exec(cur);
    if (p->flow->thread && p->flow->thread != cur) {
        proc_thread_reset_signal_on_exec(p->flow->thread);
    }
    proc_exec_fds(p);
    finte_memset(p->sigs, 0, sizeof(p->sigs));
    finte_as_switch(new);
    finte_as_unref(old);
    hal_user_set_fs(0);

    fdfs_stat_t st;
    int have_st = finte_proc_path_stat(p, path, &st) == 0;
    if (have_st && st.mode == FDISK_MODE_FILE) {
        if (st.perm & 04000u) {
            p->euid = st.uid;
            p->suid = st.uid;
        }
        if (st.perm & 02000u) {
            p->egid = st.gid;
            p->sgid = st.gid;
        }
    }

    uint64_t *regs = (uint64_t *)frame;
    for (int i = 0; i < 15; i++) {
        regs[i] = 0;
    }
    regs[14] = 0;       /* RAX */
    regs[15] = entry;   /* user RIP */
    regs[16] = 0x202;   /* RFLAGS */
    regs[17] = new_sp;  /* user RSP */
    return 0;
}

#else
uint64_t finte_proc_linux_exec(fproc_t *p, uint64_t path_uva,
                               uint64_t argv_uva, uint64_t envp_uva,
                               void *frame)
{
    (void)p;
    (void)path_uva;
    (void)argv_uva;
    (void)envp_uva;
    (void)frame;
    return (uint64_t)-(int64_t)FINTE_ENOSYS;
}
#endif

uint64_t finte_proc_exec(fproc_t *p, uint64_t path_uva, uint64_t path_len,
                         void *frame)
{
    if (!p || !p->space || !p->flow || !frame) {
        return (uint64_t)-1;
    }
    if (path_len == 0 || path_len >= FDISK_PATH_MAX) {
        return (uint64_t)-1;
    }
    char path[FDISK_PATH_MAX];
    if (proc_copy_in(p, path, path_uva, (size_t)path_len) != 0) {
        return (uint64_t)-1;
    }
    path[path_len] = 0;
    if (!finte_path_fs_bound(p->flow)) {
        return (uint64_t)-1;
    }
    faddr_space_t *new = finte_as_create();
    if (!new) {
        return (uint64_t)-1;
    }
    uint64_t entry = 0;
    uint64_t stack_top = 0;
    if (proc_load_elf(new, p->flow, path, &entry) != 0 ||
        proc_map_stack_into(new, &stack_top) != 0) {
        finte_as_unref(new);
        return (uint64_t)-1;
    }
    if (p->shared_phys) {
        if (finte_as_map(new, FPROC_SHARED_VA, p->shared_phys,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            finte_as_unref(new);
            return (uint64_t)-1;
        }
    }
    faddr_space_t *old = p->space;
    p->space = new;
    p->entry = entry;
    p->stack_top = stack_top;
    proc_stack_reset(p);
    p->flow->space = new; /* transfer the creation reference */
    if (p->flow->thread && p->flow->thread->ctx) {
        p->flow->thread->ctx->addr_space = finte_as_root(new);
    }
    proc_thread_reset_signal_on_exec(
        finte_proc_current_thread(finte_flow_current()));
    proc_thread_reset_signal_on_exec(p->flow->thread);
    proc_init_maps(p);
    proc_exec_fds(p);
    finte_memset(p->sigs, 0, sizeof(p->sigs));
    finte_as_switch(new);
    finte_as_unref(old);
    fproc_arch()->exec_frame(frame, entry, stack_top - 16u);
    return 0;
}

static int proc_setup_native_args(fproc_t *p, int argc, char *const argv[]);

static uint64_t sys_exec_args(fproc_t *p, uint64_t path_uva,
                              uint64_t path_len, uint64_t argv_uva,
                              uint64_t argc, void *frame)
{
    if (!p || !p->space || !p->flow || !frame) {
        return (uint64_t)-1;
    }
    if (path_len == 0 || path_len >= FDISK_PATH_MAX || argc > 16) {
        return (uint64_t)-1;
    }
    char path[FDISK_PATH_MAX];
    if (proc_copy_in(p, path, path_uva, (size_t)path_len) != 0) {
        return (uint64_t)-1;
    }
    path[path_len] = 0;
    if (!finte_path_fs_bound(p->flow)) {
        return (uint64_t)-1;
    }
    char argbuf[16][128];
    char *argv[16];
    int cargv = (int)argc;
    for (int i = 0; i < cargv; i++) {
        uint64_t ptr = 0;
        if (proc_copy_in(p, &ptr, argv_uva + (uint64_t)i * 8u,
                         sizeof(ptr)) != 0 ||
            proc_copy_user_string(p, argbuf[i], sizeof(argbuf[i]),
                                  ptr) != 0) {
            return (uint64_t)-1;
        }
        argv[i] = argbuf[i];
    }

    faddr_space_t *new = finte_as_create();
    if (!new) {
        return (uint64_t)-1;
    }
    uint64_t entry = 0;
    uint64_t stack_top = 0;
    if (proc_load_elf(new, p->flow, path, &entry) != 0 ||
        proc_map_stack_into(new, &stack_top) != 0) {
        finte_as_unref(new);
        return (uint64_t)-1;
    }
    if (p->shared_phys) {
        if (finte_as_map(new, FPROC_SHARED_VA, p->shared_phys,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            finte_as_unref(new);
            return (uint64_t)-1;
        }
    }
    faddr_space_t *old = p->space;
    uint64_t old_top = p->stack_top;
    uint64_t old_low = p->stack_low;
    uint64_t old_limit = p->stack_limit;
    p->space = new;
    p->stack_top = stack_top;
    proc_stack_reset(p);
    if (proc_setup_native_args(p, cargv, argv) != 0) {
        p->space = old;
        p->stack_top = old_top;
        p->stack_low = old_low;
        p->stack_limit = old_limit;
        finte_as_unref(new);
        return (uint64_t)-1;
    }
    uint64_t sp = p->entry_sp;
    p->space = old;
    p->stack_top = old_top;
    p->stack_low = old_low;
    p->stack_limit = old_limit;

    proc_maps_release(p);
    p->space = new;
    p->entry = entry;
    p->entry_sp = sp;
    p->stack_top = stack_top;
    proc_stack_reset(p);
    p->flow->space = new;
    if (p->flow->thread && p->flow->thread->ctx) {
        p->flow->thread->ctx->addr_space = finte_as_root(new);
    }
    proc_thread_reset_signal_on_exec(
        finte_proc_current_thread(finte_flow_current()));
    proc_thread_reset_signal_on_exec(p->flow->thread);
    proc_init_maps(p);
    proc_exec_fds(p);
    finte_memset(p->sigs, 0, sizeof(p->sigs));
    finte_as_switch(new);
    finte_as_unref(old);
    fproc_arch()->exec_frame(frame, entry, sp);
    return 0;
}

void finte_proc_abort(fproc_t *p)
{
    if (!p) {
        return;
    }
    p->killed = 1;
    p->stopped = 0;
    p->stop_acked = 0;
    if (p->flow) {
        p->flow->abort = 1;
        proc_wake_flow_threads(p->flow);
    }
}

int finte_proc_churn(uint32_t count)
{
    if (hal_cpu_self()->id != 0) {
        return FINTE_ERR_STATE;
    }
    proc_begin();
    uint64_t pm0 = pmm_active() ? pmm_free_page_count() : 0;
    int flow_ok = 1;
    for (uint32_t i = 0; i < count; i++) {
        fproc_t *p = finte_proc_create("churn", "exit.elf", 0, 0, 0, 0, 0, 0, 0);
        if (!p) {
            return FINTE_ERR_NOMEM;
        }
        if (p->flow && p->flow->thread) {
            p->flow->thread->cpu = 0;
            p->cpu = 0;
        }
        if (finte_proc_start(p) != 0) {
            finte_proc_destroy(p);
            return FINTE_ERR_STATE;
        }
        finte_run();
        finte_as_switch_kernel();
        if (finte_as_live_spaces() != 0 || p->exit_code != 0) {
            flow_ok = 0;
        }
        finte_proc_destroy(p);
    }
    uint64_t pm1 = pmm_active() ? pmm_free_page_count() : 0;
    uint32_t spaces = finte_as_live_spaces();
    char buf[160];
    int n = finte_format(buf, sizeof(buf),
                         "[procs] churn n=%u spaces=%u flow=%s pmm=%llu->%llu\n",
                         (unsigned)count, (unsigned)spaces,
                         flow_ok ? "OWNED" : "LEAK",
                         (unsigned long long)pm0, (unsigned long long)pm1);
    if (n > 0) {
        hal_console_write(buf, (size_t)n);
    }
    if (!flow_ok || spaces != 0 || (pmm_active() && pm1 != pm0)) {
        return FINTE_ERR_STATE;
    }
    return 0;
}

static const char *ok_str(int ok)
{
    return ok ? "OK" : "FAIL";
}

/* Native crt0 expects [rsp]=argc followed by argv pointers and a NULL. */
static int proc_setup_native_args(fproc_t *p, int argc, char *const argv[])
{
    if (!p || argc < 0 || argc > 16) {
        return -1;
    }
    uint64_t low = p->stack_top - FPROC_STACK_BYTES + 64u;
    uint64_t cur = p->stack_top - 16u;
    uint64_t argv_va[16];
    for (int i = argc - 1; i >= 0; i--) {
        const char *s = (argv && argv[i]) ? argv[i] : "";
        size_t len = finte_strlen(s) + 1u;
        if (cur < low + len) {
            return -1;
        }
        cur -= len;
        if (proc_copy_out(p, cur, s, len) != 0) {
            return -1;
        }
        argv_va[i] = cur;
    }
    uint64_t ptr_bytes = (uint64_t)(argc + 2) * 8u;
    if (cur < low + ptr_bytes) {
        return -1;
    }
    cur = (cur - ptr_bytes) & ~0xFull;
    if (cur < low) {
        return -1;
    }
    uint64_t vals[18];
    vals[0] = (uint64_t)argc;
    for (int i = 0; i < argc; i++) {
        vals[1 + i] = argv_va[i];
    }
    vals[1 + argc] = 0;
    if (proc_copy_out(p, cur, vals, (size_t)(argc + 2) * sizeof(uint64_t)) != 0) {
        return -1;
    }
    p->entry_sp = cur;
    return 0;
}

static void proc_begin(void)
{
    finte_as_switch_kernel();
    fproc_arch()->prepare();
}

static uint32_t proc_role_ns_rights(int role)
{
    switch (role) {
    case FPROC_ROLE_APP:
        return FINTE_R_READ;
    case FPROC_ROLE_SHELL:
        return FINTE_R_READ | FINTE_R_WRITE;
    case FPROC_ROLE_ADMIN:
        return FINTE_R_READ | FINTE_R_WRITE | FINTE_R_CONTROL;
    case FPROC_ROLE_LINUX:
        return FINTE_R_READ | FINTE_R_WRITE;
    case FPROC_ROLE_INIT:
        return FINTE_R_READ;
    default:
        return FINTE_R_READ;
    }
}

static uint32_t proc_role_console_rights(int role)
{
    /* Init only logs to console; services drop this capability from their
     * bundles. Other native/launcher roles keep interactive console I/O. */
    if (role == FPROC_ROLE_INIT) {
        return FINTE_R_WRITE;
    }
    return FINTE_R_READ | FINTE_R_WRITE;
}

typedef struct proc_fs_service {
    fproc_t *proc;
} proc_fs_service_t;

static int proc_fs_cap_at(fflow_t *f, uint16_t slot, fhandle_t h,
                          uint32_t rights)
{
    fcap_t cap;
    finte_memset(&cap, 0, sizeof(cap));
    cap.handle = h;
    cap.rights = rights;
    return finte_cap_install_cap_at(f, slot, &cap);
}

static int proc_fs_make_view(const char *root, uint32_t rights,
                             int split_tmp, fhandle_t *out)
{
    if (!root || !out) {
        return -1;
    }
    if (!split_tmp) {
        *out = finte_namespace_create_at("fs-boot-view", root);
        return finte_handle_valid(*out) ? 0 : -1;
    }
    fnamespace_mount_t mounts[2];
    finte_memset(mounts, 0, sizeof(mounts));
    finte_strlcpy(mounts[0].vpath, "/", sizeof(mounts[0].vpath));
    finte_strlcpy(mounts[0].root, root, sizeof(mounts[0].root));
    mounts[0].rights = FINTE_R_READ;
    finte_strlcpy(mounts[1].vpath, "/tmp", sizeof(mounts[1].vpath));
    finte_strlcpy(mounts[1].root, "/tmp", sizeof(mounts[1].root));
    mounts[1].rights = FINTE_R_READ | FINTE_R_WRITE;
    (void)rights;
    *out = finte_namespace_compose("fs-boot-view", mounts, 2);
    return finte_handle_valid(*out) ? 0 : -1;
}

/* Spawn an ordinary ring-3 filesystem service for one launcher-owned Flow
 * view and bind the client endpoints at the reserved bridge slots. The
 * service image itself is loaded from the kernel bootstrap initrd; every
 * subsequent path/exec operation uses these explicit endpoint caps. */
static int proc_fs_service_start(proc_fs_service_t *out, fproc_t *client,
                                 const char *root, uint32_t rights,
                                 int split_tmp)
{
    if (!out || !client || !client->flow || !client->flow->thread || !root) {
        return -1;
    }
    finte_memset(out, 0, sizeof(*out));
    fhandle_t creq = FINTE_HANDLE_NONE;
    fhandle_t sreq = FINTE_HANDLE_NONE;
    fhandle_t crep = FINTE_HANDLE_NONE;
    fhandle_t srep = FINTE_HANDLE_NONE;
    fhandle_t view = FINTE_HANDLE_NONE;
    if (finte_endpoint_create_pair("fs-boot-req", 4, &creq, &sreq) != 0) {
        return -1;
    }
    if (finte_endpoint_create_pair("fs-boot-rep", 4, &crep, &srep) != 0) {
        finte_node_unref(creq);
        finte_node_unref(sreq);
        return -1;
    }
    if (proc_fs_make_view(root, rights, split_tmp, &view) != 0) {
        finte_node_unref(creq);
        finte_node_unref(sreq);
        finte_node_unref(crep);
        finte_node_unref(srep);
        return -1;
    }
    fproc_t *svc = finte_proc_create("fs-boot", "fs_svc.elf", 0, 0, 0, 0, 0,
                                     0, 0);
    if (!svc) {
        finte_node_unref(creq);
        finte_node_unref(sreq);
        finte_node_unref(crep);
        finte_node_unref(srep);
        finte_node_unref(view);
        return -1;
    }
    int sreq_slot = finte_cap_install(svc->flow, sreq, FINTE_R_RECV);
    int srep_slot = sreq_slot >= 0
                        ? finte_cap_install(svc->flow, srep, FINTE_R_SEND)
                        : -1;
    uint32_t view_rights =
        split_tmp ? (FINTE_R_READ | FINTE_R_WRITE) : rights;
    int view_slot = srep_slot >= 0
                        ? finte_cap_install(svc->flow, view, view_rights)
                        : -1;
    int creq_slot =
        view_slot >= 0
            ? proc_fs_cap_at(client->flow, FINTE_ABI_FS_BRIDGE_REQ_CAP,
                             creq, FINTE_R_SEND)
            : -1;
    int crep_slot =
        creq_slot >= 0
            ? proc_fs_cap_at(client->flow, FINTE_ABI_FS_BRIDGE_REP_CAP,
                             crep, FINTE_R_RECV)
            : -1;
    int ok = sreq_slot >= 0 && srep_slot >= 0 && view_slot >= 0 &&
             creq_slot >= 0 && crep_slot >= 0;
    char reqbuf[8];
    char repbuf[8];
    char viewbuf[8];
    char *argv[5] = { (char *)"fs_svc.elf", reqbuf, repbuf, viewbuf, NULL };
    if (ok) {
        finte_format(reqbuf, sizeof(reqbuf), "%d", sreq_slot);
        finte_format(repbuf, sizeof(repbuf), "%d", srep_slot);
        finte_format(viewbuf, sizeof(viewbuf), "%d", view_slot);
        if (proc_setup_native_args(svc, 4, argv) != 0) {
            ok = 0;
        }
    }
    if (ok && svc->flow && svc->flow->thread) {
        svc->flow->thread->cpu = 0;
        svc->cpu = 0;
    }
    if (ok && finte_proc_start(svc) != 0) {
        ok = 0;
    }
    if (!ok) {
        if (crep_slot >= 0) {
            (void)finte_cap_drop_index(client->flow, (uint16_t)crep_slot);
        } else {
            finte_node_unref(crep);
        }
        if (creq_slot >= 0) {
            (void)finte_cap_drop_index(client->flow, (uint16_t)creq_slot);
        } else {
            finte_node_unref(creq);
        }
        finte_proc_destroy(svc);
        if (srep_slot < 0) {
            finte_node_unref(srep);
        }
        if (sreq_slot < 0) {
            finte_node_unref(sreq);
        }
        if (view_slot < 0) {
            finte_node_unref(view);
        }
        return -1;
    }
    fthread_t *client_thread = client->flow->thread;
    client_thread->fs_req_cap = (int16_t)creq_slot;
    client_thread->fs_rep_cap = (int16_t)crep_slot;
    client_thread->fs_bound = 1;
    out->proc = svc;
    return 0;
}

static void proc_fs_service_stop(proc_fs_service_t *svc)
{
    if (!svc || !svc->proc) {
        return;
    }
    fproc_t *p = svc->proc;
    for (int i = 0; i < 4; i++) {
        if (!p->flow || !proc_flow_live(p->flow)) {
            break;
        }
        finte_proc_abort(p);
        finte_run();
        finte_as_switch_kernel();
    }
    finte_proc_destroy(p);
    svc->proc = NULL;
}

static int usermode_run_common(const char *name, int linux, uint32_t uid,
                               uint32_t gid, int role, int argc,
                               char *const argv[])
{
    if (linux && !finte_compat_linux_ring3_supported()) {
        return FINTE_ERR_NOSYS;
    }
    if (hal_cpu_self()->id != 0) {
        return FINTE_ERR_STATE;
    }
    proc_begin();
    fproc_t *p = linux
                      ? finte_proc_create_linux_args("linux", name, 1,
                                                     argc, argv)
                      : finte_proc_create("user", name, 1, 0, 0, 0, 0, 0, 0);
    if (!p) {
        return FINTE_ERR_NOMEM;
    }
    if (proc_grant_namespace_view(p, "root", "/",
                                  proc_role_ns_rights(role)) != 0 ||
        proc_grant_console(p, proc_role_console_rights(role)) != 0) {
        finte_proc_destroy(p);
        return FINTE_ERR_NOMEM;
    }
    if (role == FPROC_ROLE_INIT) {
        fhandle_t devmgr = finte_device_manager_handle();
        if (!finte_handle_valid(devmgr) || !p->flow ||
            finte_cap_install(p->flow, devmgr,
                              FINTE_R_CONTROL | FINTE_R_GRANT) < 0) {
            finte_proc_destroy(p);
            return FINTE_ERR_NOMEM;
        }
        /* Cap 3 is a scoped writable namespace view rooted at the ramfs
         * mounted at /tmp. Init delegates it only to the filesystem service
         * selected by the policy `writable` flag; the root namespace (cap 0)
         * remains read-only. */
        if (proc_grant_namespace_view(p, "fs-write", "/tmp",
                                      FINTE_R_READ | FINTE_R_WRITE) != 0) {
            finte_proc_destroy(p);
            return FINTE_ERR_NOMEM;
        }
    }
    p->uid = p->euid = p->suid = uid;
    p->gid = p->egid = p->sgid = gid;
    if (p->flow && p->flow->thread) {
        p->flow->thread->cpu = 0;
        p->cpu = 0;
    }
    if (!linux && proc_setup_native_args(p, argc, argv) != 0) {
        finte_proc_destroy(p);
        return FINTE_ERR_STATE;
    }
    uint32_t fs_rights =
        proc_role_ns_rights(role) & (FINTE_R_READ | FINTE_R_WRITE);
    if ((fs_rights & FINTE_R_READ) == 0) {
        fs_rights = FINTE_R_READ;
    }
    int split_tmp = role == FPROC_ROLE_INIT;
    if (split_tmp) {
        fs_rights = FINTE_R_READ;
    }
    proc_fs_service_t fsvc;
    if (proc_fs_service_start(&fsvc, p, "/", fs_rights, split_tmp) != 0) {
        finte_proc_destroy(p);
        return FINTE_ERR_NOMEM;
    }
    int rc = finte_proc_start(p);
    if (rc != 0) {
        finte_proc_destroy(p);
        proc_fs_service_stop(&fsvc);
        return rc;
    }
    finte_run();
    finte_as_switch_kernel();
    if (proc_live_children(p)) {
        proc_abort_children(p);
        finte_run();
        finte_as_switch_kernel();
    }
    int status = p->faulted ? FINTE_ERR_FAULT : finte_run_status();
    if (status == FINTE_OK && p->exit_code != 0) {
        status = FINTE_ERR_STATE;
    }
    for (fproc_t *c = p->children; c; c = c->next_sibling) {
        if (c->faulted || c->exit_code != 0) {
            status = FINTE_ERR_STATE;
        }
    }
    finte_proc_destroy(p);
    proc_fs_service_stop(&fsvc);
    /* A process may legitimately grow a mounted filesystem (for example a
     * shell redirecting output to a new lfc1 file), so PMM free-page deltas
     * here are not a leak signal. Explicit churn checks cover process pages. */
    return status;
}

int finte_usermode_run_role(const char *name, uint32_t uid, uint32_t gid,
                            int role, int argc, char *const argv[])
{
    int linux = role == FPROC_ROLE_LINUX;
    if (linux) {
        /* Linux compatibility uses the Linux process setup path, while the
         * namespace policy remains explicit through role_ns_rights. */
        return usermode_run_common(name, 1, uid, gid, role, argc, argv);
    }
    return usermode_run_common(name, 0, uid, gid, role, argc, argv);
}

int finte_usermode_run_init(const char *name, int argc, char *const argv[])
{
    return usermode_run_common(name, 0, 0, 0, FPROC_ROLE_INIT, argc, argv);
}

int finte_usermode_run(const char *name)
{
    return usermode_run_common(name, 0, 0, 0, FPROC_ROLE_APP, 0, NULL);
}

int finte_usermode_run_args(const char *name, int argc, char *const argv[])
{
    return usermode_run_common(name, 0, 0, 0, FPROC_ROLE_APP, argc, argv);
}

int finte_usermode_linux_run(const char *name)
{
    return usermode_run_common(name, 1, 0, 0, FPROC_ROLE_LINUX, 0, NULL);
}

int finte_usermode_run_as(const char *name, uint32_t uid, uint32_t gid)
{
    return usermode_run_common(name, 0, uid, gid, FPROC_ROLE_APP, 0, NULL);
}

int finte_usermode_run_args_as(const char *name, uint32_t uid, uint32_t gid,
                               int argc, char *const argv[])
{
    return usermode_run_common(name, 0, uid, gid, FPROC_ROLE_APP, argc, argv);
}

int finte_usermode_linux_run_as(const char *name, uint32_t uid,
                                uint32_t gid)
{
    return usermode_run_common(name, 1, uid, gid, FPROC_ROLE_LINUX, 0, NULL);
}

int finte_usermode_linux_run_args_as(const char *name, uint32_t uid,
                                     uint32_t gid, int argc,
                                     char *const argv[])
{
    return usermode_run_common(name, 1, uid, gid, FPROC_ROLE_LINUX, argc,
                               argv);
}

int finte_proc_demo(void)
{
    if (hal_cpu_self()->id != 0) {
        return FINTE_ERR_STATE;
    }
    proc_begin();
    uint64_t pm0 = pmm_active() ? pmm_free_page_count() : 0;
    fhandle_t chan = finte_channel_create("proc-ipc", 4);
    if (!finte_handle_valid(chan)) {
        return FINTE_ERR_NOMEM;
    }
    demo_shm_t *shm = (demo_shm_t *)hal_pages_alloc(4096);
    if (!shm) {
        finte_node_unref(chan);
        return FINTE_ERR_NOMEM;
    }
    finte_memset(shm, 0, 4096);
    shm->magic = DEMO_SHM_MAGIC;
    fhandle_t arena = finte_arena_create("svc-arena", 2 * 4096);
    if (!finte_handle_valid(arena)) {
        hal_pages_free(shm, 4096);
        finte_node_unref(chan);
        return FINTE_ERR_NOMEM;
    }
    fproc_t *p1 = finte_proc_create("proc-ipc", "ipc.elf", 1, (uint64_t)(uintptr_t)shm,
                                    chan, FINTE_R_SEND, arena, 0, FINTE_R_WRITE);
    fproc_t *p2 = finte_proc_create("proc-rx", "ipc.elf", 2, (uint64_t)(uintptr_t)shm,
                                    chan, FINTE_R_RECV, arena, 1, FINTE_R_WRITE);
    fproc_t *p3 = finte_proc_create("proc-spin", "ipc.elf", 3, (uint64_t)(uintptr_t)shm,
                                    0, 0, 0, 0, 0);
    fproc_t *p4 = finte_proc_create("proc-watch", "ipc.elf", 4, (uint64_t)(uintptr_t)shm,
                                    0, 0, 0, 0, 0);
    int result = FINTE_ERR_NOMEM;
    if (!p1 || !p2 || !p3 || !p4) {
        goto out;
    }
    if (hal_cpu_count() > 1 && p4->flow) {
        uint32_t cpu = p4->flow->thread ? p4->flow->thread->cpu : 0;
        uint32_t target = (cpu + 1u) % hal_cpu_count();
        (void)finte_sched_migrate(p4->flow, target);
    }
    p1->expected_fault = 1;
    int rc = 0;
    rc |= finte_proc_start(p1);
    rc |= finte_proc_start(p2);
    rc |= finte_proc_start(p3);
    rc |= finte_proc_start(p4);
    if (rc != 0) {
        result = FINTE_ERR_STATE;
        goto out;
    }
    finte_run();
    finte_as_switch_kernel();
    int ipc = (shm->flags & DEMO_IPC_FLAG) != 0;
    int iso = (shm->flags & DEMO_ISO_FLAG) != 0;
    int shm_ok = (shm->flags & DEMO_SHM_FLAG) != 0 &&
                 shm->magic == DEMO_SHM_MAGIC;
    int time_ok = (shm->flags & DEMO_TIME_FLAG) != 0;
    int preempt = (shm->flags & DEMO_PREEMPT_FLAG) != 0 && shm->heartbeat > 0;
    int arena_ok = (shm->flags & (DEMO_ARENA_FLAG | DEMO_ARENA_DENY_FLAG)) ==
                   (DEMO_ARENA_FLAG | DEMO_ARENA_DENY_FLAG);
    int fault_ok = p1->faulted;
    char buf[256];
    int n = finte_format(buf, sizeof(buf),
                         "[procs] ipc=%s isolation=%s shm=%s arena=%s "
                         "time=%s preempt=%s fault=%s heartbeat=%llu\n",
                         ok_str(ipc), ok_str(iso), ok_str(shm_ok),
                         ok_str(arena_ok), ok_str(time_ok), ok_str(preempt),
                         ok_str(fault_ok),
                         (unsigned long long)shm->heartbeat);
    hal_console_write(buf, (size_t)n);
    result = (ipc && iso && shm_ok && arena_ok && time_ok && preempt &&
              fault_ok) ? 0 : FINTE_ERR_STATE;
out:
    finte_proc_destroy(p1);
    finte_proc_destroy(p2);
    finte_proc_destroy(p3);
    finte_proc_destroy(p4);
    finte_node_unref(arena);
    hal_pages_free(shm, 4096);
    finte_node_unref(chan);
    uint64_t pm1 = pmm_active() ? pmm_free_page_count() : 0;
    if (pmm_active() && pm1 != pm0) {
        char buf[128];
        int n = finte_format(buf, sizeof(buf),
                             "[procs] pmm free %llu -> %llu\n",
                             (unsigned long long)pm0,
                             (unsigned long long)pm1);
        hal_console_write(buf, (size_t)n);
        result = FINTE_ERR_STATE;
    } else if (pmm_active()) {
        char buf[96];
        int n = finte_format(buf, sizeof(buf),
                             "[procs] pmm free stable=%llu\n",
                             (unsigned long long)pm1);
        hal_console_write(buf, (size_t)n);
    }
    return result;
}

static int proc_cap_test(void)
{
    proc_begin();
    fhandle_t chan = finte_channel_create("cap-ipc", 4);
    fhandle_t reply = finte_channel_create("reply-ipc", 4);
    if (!finte_handle_valid(chan) || !finte_handle_valid(reply)) {
        if (finte_handle_valid(chan)) {
            finte_node_unref(chan);
        }
        if (finte_handle_valid(reply)) {
            finte_node_unref(reply);
        }
        return FINTE_ERR_NOMEM;
    }
    fproc_t *p1 = finte_proc_create("cap-tx", "cap.elf", 1, 0, chan,
                                    FINTE_R_SEND, 0, 0, 0);
    fproc_t *p2 = finte_proc_create("cap-rx", "cap.elf", 2, 0, chan,
                                    FINTE_R_RECV, 0, 0, 0);
    fproc_t *p3 = finte_proc_create("ns-probe", "nsprobe.elf", 3, 0, 0, 0,
                                    0, 0, 0);
    int caps_ready = 1;
    if (p1 && p1->flow) {
        if (finte_cap_install(p1->flow, reply,
                              FINTE_R_SEND | FINTE_R_RECV |
                                  FINTE_R_GRANT) < 0 ||
            proc_grant_namespace(p1) != 0) {
            caps_ready = 0;
        }
    }
    const char *view_root;
#if defined(__aarch64__)
    view_root = "/mnt1";
#else
    view_root = "/mnt";
#endif
    if (p3 && p3->flow) {
        if (proc_grant_namespace_view(p3, "mnt-view", view_root,
                                      FINTE_R_READ) != 0) {
            caps_ready = 0;
        }
    }
    int services_ok = caps_ready;
    proc_fs_service_t svc1;
    proc_fs_service_t svc3;
    finte_memset(&svc1, 0, sizeof(svc1));
    finte_memset(&svc3, 0, sizeof(svc3));
    if (services_ok &&
        (!p1 || !p1->flow ||
         proc_fs_service_start(&svc1, p1, "/",
                               FINTE_R_READ | FINTE_R_WRITE, 0) != 0)) {
        services_ok = 0;
    }
    if (services_ok &&
        (!p3 || !p3->flow ||
         proc_fs_service_start(&svc3, p3, view_root, FINTE_R_READ, 0) !=
             0)) {
        services_ok = 0;
    }
    if (p1 && p1->flow && p1->flow->thread) {
        p1->flow->thread->cpu = 0;
        p1->cpu = 0;
    }
    if (p2 && p2->flow && p2->flow->thread) {
        p2->flow->thread->cpu = 0;
        p2->cpu = 0;
    }
    if (p3 && p3->flow && p3->flow->thread) {
        p3->flow->thread->cpu = 0;
        p3->cpu = 0;
    }
    int ok = 0;
    if (services_ok && p1 && p2 && p3 &&
        finte_proc_start(p1) == 0 && finte_proc_start(p2) == 0 &&
        finte_proc_start(p3) == 0) {
        finte_run();
        finte_as_switch_kernel();
        ok = !p1->faulted && !p2->faulted && !p3->faulted &&
             p1->exit_code == 0 && p2->exit_code == 0 &&
             p3->exit_code == 0;
    }
    finte_proc_destroy(p1);
    finte_proc_destroy(p2);
    finte_proc_destroy(p3);
    proc_fs_service_stop(&svc1);
    proc_fs_service_stop(&svc3);
    finte_node_unref(chan);
    finte_node_unref(reply);
    return ok ? 0 : FINTE_ERR_STATE;
}

static int proc_service_test(void)
{
    proc_begin();
    fhandle_t req = finte_channel_create("svc-echo", 4);
    fhandle_t rep = finte_channel_create("svc-echo-reply", 4);
    fhandle_t own = finte_channel_create("svc-self", 4);
    if (!finte_handle_valid(req) || !finte_handle_valid(rep) ||
        !finte_handle_valid(own)) {
        if (finte_handle_valid(req)) {
            finte_node_unref(req);
        }
        if (finte_handle_valid(rep)) {
            finte_node_unref(rep);
        }
        if (finte_handle_valid(own)) {
            finte_node_unref(own);
        }
        return FINTE_ERR_NOMEM;
    }
    fproc_t *provider = finte_proc_create("svc-provider", "svc.elf", 1, 0,
                                          req, FINTE_R_SEND | FINTE_R_RECV |
                                                   FINTE_R_GRANT,
                                          0, 0, 0);
    fproc_t *client = finte_proc_create("svc-client", "svc_client.elf", 2, 0,
                                        own, FINTE_R_SEND | FINTE_R_RECV |
                                                 FINTE_R_GRANT,
                                        0, 0, 0);
    int ok = 0;
    if (provider && client && provider->flow && client->flow) {
        /* Two channels keep request and reply directions apart, so a fast
         * client cannot consume its own request on an SMP boot. Register the
         * provider before either flow starts so lookup is deterministic.
         * Both processes share the same readable namespace scope. */
        fhandle_t ns = finte_namespace_create_at("svc-root", "/");
        ok = finte_handle_valid(ns) &&
             finte_cap_install(provider->flow, rep,
                               FINTE_R_SEND | FINTE_R_RECV |
                                   FINTE_R_GRANT) == 1 &&
             finte_cap_install(provider->flow, ns, FINTE_R_READ) == 2 &&
             finte_cap_install(client->flow, ns, FINTE_R_READ) == 1 &&
             finte_service_register(provider, "echo", 0) == 0 &&
             finte_service_register(provider, "echo-reply", 1) == 0;
        if (!ok && finte_handle_valid(ns)) {
            finte_node_unref(ns);
        }
        if (ok && finte_proc_start(provider) == 0 &&
            finte_proc_start(client) == 0) {
            finte_run();
            finte_as_switch_kernel();
            ok = !provider->faulted && !client->faulted &&
                 provider->exit_code == 0 && client->exit_code == 0 &&
                 finte_service_count() == 0;
        } else {
            ok = 0;
        }
    }
    finte_proc_destroy(provider);
    finte_proc_destroy(client);
    if (finte_service_count() != 0) {
        ok = 0;
    }
    finte_node_unref(req);
    finte_node_unref(rep);
    finte_node_unref(own);
    return ok ? 0 : FINTE_ERR_STATE;
}

static int proc_signal_test(void)
{
    proc_begin();
    fproc_t *rx = finte_proc_create("signal", "signal.elf", 1, 0, 0, 0, 0, 0, 0);
    fproc_t *tx = finte_proc_create("killer", "kill.elf", 2, 0, 0, 0, 0, 0, 0);
    if (rx && rx->flow && tx && tx->flow) {
        (void)finte_cap_install(tx->flow, rx->flow->self, FINTE_R_SIGNAL);
    }
    if (rx && rx->flow && rx->flow->thread) {
        rx->flow->thread->cpu = 0;
        rx->cpu = 0;
    }
    if (tx && tx->flow && tx->flow->thread) {
        tx->flow->thread->cpu = 0;
        tx->cpu = 0;
    }
    int ok = 0;
    if (rx && tx && finte_proc_start(rx) == 0 && finte_proc_start(tx) == 0) {
        finte_run();
        finte_as_switch_kernel();
        ok = !rx->faulted && !tx->faulted &&
             rx->exit_code == 0 && tx->exit_code == 0;
    }
    finte_proc_destroy(rx);
    finte_proc_destroy(tx);
    return ok ? 0 : FINTE_ERR_STATE;
}

/* Cross-architecture process ABI test: PTE protection, fd/mmap, fork, exec,
 * signal delivery, churn and abort of a blocked process. */
int finte_proc_abi_test(void)
{
    /* The suite deliberately provokes user faults and aborts blocked flows.
     * Those are expected events, so keep the three-strike watchdog from
     * turning them into a machine panic. */
    hal_watchdog_suspend();
    int space_ok = 0;
    faddr_space_t *as = finte_as_create();
    if (as) {
        void *rx = finte_as_alloc_page(as);
        void *rw = finte_as_alloc_page(as);
        if (rx && rw &&
            finte_as_map(as, FPROC_USER_BASE, (uint64_t)(uintptr_t)rx,
                         FPROC_PROT_READ | FPROC_PROT_EXEC) == 0 &&
            finte_as_map(as, FPROC_USER_BASE + 4096u,
                         (uint64_t)(uintptr_t)rw,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) == 0) {
            uint32_t rxp = finte_as_prot(as, FPROC_USER_BASE);
            uint32_t rwp = finte_as_prot(as, FPROC_USER_BASE + 4096u);
            space_ok = (rxp & FPROC_PROT_EXEC) &&
                       !(rxp & FPROC_PROT_WRITE) &&
                       finte_as_translate(as, FPROC_USER_BASE, 1) == 0 &&
                       finte_as_translate(as, FPROC_USER_BASE, 0) != 0 &&
                       (rwp & FPROC_PROT_WRITE) &&
                       !(rwp & FPROC_PROT_EXEC) &&
                       finte_as_translate(as, FPROC_USER_BASE + 4096u, 1) != 0;
        }
        finte_as_unref(as);
    }
    int abi = finte_usermode_run("abi.elf");
    hal_console_write("[abi] stage fd/mmap done\n", 25);
    int conform_rc = finte_usermode_run("conform.elf");
    hal_console_write("[abi] stage conform done\n", 25);
    int finter_rc = finte_usermode_run("finter.elf");
    hal_console_write("[abi] stage finter done\n", 24);
    int thread_rc = finte_usermode_run("thread.elf");
    hal_console_write("[abi] stage thread done\n", 24);
    int fresco_rc = finte_usermode_run("fresco.elf");
    hal_console_write("[abi] stage fresco done\n", 24);
    int fork_rc = finte_usermode_run("fork.elf");
    hal_console_write("[abi] stage fork done\n", 22);
    int wait_rc = finte_usermode_run("wait.elf");
    hal_console_write("[abi] stage wait done\n", 22);
    int cow_rc = finte_usermode_run("cow.elf");
    hal_console_write("[abi] stage cow done\n", 21);
    int filemap_rc = finte_usermode_run("filemap.elf");
    hal_console_write("[abi] stage filemap done\n", 25);
    int exec_rc = finte_usermode_run("exec.elf");
    hal_console_write("[abi] stage exec done\n", 22);
    int sig_rc = proc_signal_test();
    hal_console_write("[abi] stage signal done\n", 24);
    int sigset_rc = finte_usermode_run("sigset.elf");
    hal_console_write("[abi] stage sigset done\n", 24);
    int job_rc = finte_usermode_run("job.elf");
    hal_console_write("[abi] stage job done\n", 21);
    int pgroup_rc = finte_usermode_run("pgroup.elf");
    hal_console_write("[abi] stage pgroup done\n", 24);
    int alarm_rc = finte_usermode_run("alarm.elf");
    hal_console_write("[abi] stage alarm done\n", 23);
    int cputime_rc = finte_usermode_run("cputimer.elf");
    hal_console_write("[abi] stage cputime done\n", 25);
    int fdtab_rc = finte_usermode_run_role("fdtab.elf", 0, 0,
                                           FPROC_ROLE_ADMIN, 0, NULL);
    hal_console_write("[abi] stage fdtab done\n", 23);
    int vm_rc = finte_usermode_run_role("vm.elf", 0, 0,
                                        FPROC_ROLE_ADMIN, 0, NULL);
    hal_console_write("[abi] stage vm done\n", 20);
    int cap_rc = proc_cap_test();
    hal_console_write("[abi] stage cap done\n", 21);
    int svc_rc = proc_service_test();
    hal_console_write("[abi] stage service done\n", 25);
    int bad_rc = finte_usermode_run("bad.elf");
    int dyn_rc = finte_usermode_run("dyn.elf");
    int libc_rc = finte_usermode_run_role("libc.elf", 0, 0,
                                          FPROC_ROLE_ADMIN, 0, NULL);
    hal_console_write("[abi] stage libc done\n", 22);
    int churn_rc = finte_proc_churn(8);

    /* A process blocked in ipc_recv must keep its space alive until aborted,
     * then release it through the normal flow-death path. */
    int blocked_ok = 0;
    fhandle_t chan = finte_channel_create("abi-block", 1);
    fproc_t *blocked = finte_proc_create("blocked", "block.elf", 0, 0, chan,
                                         FINTE_R_RECV, 0, 0, 0);
    if (blocked && blocked->flow && blocked->flow->thread) {
        blocked->flow->thread->cpu = 0;
        blocked->cpu = 0;
    }
    if (blocked && finte_proc_start(blocked) == 0) {
        finte_run();
        uint32_t held = finte_as_live_spaces();
        finte_proc_abort(blocked);
        finte_run();
        finte_as_switch_kernel();
        blocked_ok = held >= 1 && finte_as_live_spaces() == 0;
        finte_proc_destroy(blocked);
    }
    if (finte_handle_valid(chan)) {
        finte_node_unref(chan);
    }

    char buf[512];
    int n = finte_format(buf, sizeof(buf),
                         "[abi] space=%s user=%s conform=%s finter=%s thread=%s "
                         "fresco=%s fork=%s wait=%s cow=%s filemap=%s exec=%s "
                         "signal=%s sigset=%s job=%s pgroup=%s alarm=%s "
                         "cputime=%s fdtab=%s vm=%s cap=%s service=%s bad=%s "
                         "dyn=%s libc=%s churn=%s blocked=%s\n",
                         ok_str(space_ok), ok_str(abi == 0),
                         ok_str(conform_rc == 0), ok_str(finter_rc == 0),
                         ok_str(thread_rc == 0), ok_str(fresco_rc == 0),
                         ok_str(fork_rc == 0), ok_str(wait_rc == 0),
                         ok_str(cow_rc == 0), ok_str(filemap_rc == 0),
                         ok_str(exec_rc == 0), ok_str(sig_rc == 0),
                         ok_str(sigset_rc == 0), ok_str(job_rc == 0),
                         ok_str(pgroup_rc == 0), ok_str(alarm_rc == 0),
                         ok_str(cputime_rc == 0), ok_str(fdtab_rc == 0),
                         ok_str(vm_rc == 0), ok_str(cap_rc == 0),
                         ok_str(svc_rc == 0), ok_str(bad_rc == 0),
                         ok_str(dyn_rc == 0), ok_str(libc_rc == 0),
                         ok_str(churn_rc == 0), ok_str(blocked_ok));
    if (n > 0) {
        hal_console_write(buf, (size_t)n);
    }
    hal_watchdog_resume();
    return (space_ok && abi == 0 && conform_rc == 0 && finter_rc == 0 &&
            thread_rc == 0 && fresco_rc == 0 &&
            fork_rc == 0 && wait_rc == 0 && cow_rc == 0 &&
            filemap_rc == 0 && exec_rc == 0 && sig_rc == 0 &&
            sigset_rc == 0 && job_rc == 0 && pgroup_rc == 0 &&
            alarm_rc == 0 && cputime_rc == 0 && fdtab_rc == 0 &&
            vm_rc == 0 && cap_rc == 0 && svc_rc == 0 && bad_rc == 0 &&
            dyn_rc == 0 && libc_rc == 0 && churn_rc == 0 &&
            blocked_ok) ? 0 : FINTE_ERR_STATE;
}
