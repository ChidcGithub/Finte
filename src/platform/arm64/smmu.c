/* ARM SMMUv3 driver: discovery probe, stage-2 translation domains and
 * stream-table attachment for arm64 DMA isolation.
 *
 * The platform layer discovers the SMMUv3 MMIO block from DTB or ACPI IORT.
 * Early probe validates IDR0/IDR1/IDR5. On first DMA-window assignment this
 * driver enables the SMMU with a two-level stream table and a command/event
 * queue pair, then attaches each device StreamID to a stage-2 domain with
 * 39-bit IPA, 4 KiB granule, identity-mapped granted pages. Unmapped DMA
 * raises a translation/permission fault recorded in the event queue; fault
 * status drains the event queue without requiring wired interrupts.
 *
 * Scope: one SMMUv3 block, 16-bit StreamID, 4 KiB granule, up to four
 * translation domains, up to 4 GiB identity IPA window. This matches the
 * arm64 virt / QEMU edu test path and is bounded for physical hardware
 * bring-up; multiple SMMUs and >4 GiB windows remain future work. */
#include "finte/finte.h"
#include "finte/platform.h"
#include "smmu.h"

#define SMMU_IDR0 0x00u
#define SMMU_IDR1 0x04u
#define SMMU_IDR5 0x14u
#define SMMU_CR0 0x20u
#define SMMU_CR0ACK 0x24u
#define SMMU_CR1 0x28u
#define SMMU_GBPA 0x44u
#define SMMU_IRQ_CTRL 0x50u
#define SMMU_GERROR 0x60u
#define SMMU_GERRORN 0x64u
#define SMMU_STRTAB_BASE 0x80u
#define SMMU_STRTAB_BASE_CFG 0x88u
#define SMMU_CMDQ_BASE 0x90u
#define SMMU_CMDQ_PROD 0x98u
#define SMMU_CMDQ_CONS 0x9Cu
#define SMMU_EVENTQ_BASE 0xA0u
#define SMMU_EVENTQ_PROD 0xA8u
#define SMMU_EVENTQ_CONS 0xACu

#define SMMU_CR0_SMMUEN (1u << 0)
#define SMMU_CR0_EVENTQEN (1u << 2)
#define SMMU_CR0_CMDQEN (1u << 3)
#define SMMU_GBPA_ABORT (1u << 20)
#define SMMU_GBPA_UPDATE (1u << 31)

#define SMMU_CFG_S2_TRANS (6ull << 1)
#define SMMU_CFG_V (1ull << 0)
#define SMMU_S2_T0SZ_39 25u
#define SMMU_S2_SL0_1 1u
#define SMMU_S2_PS_44 (4u << 16)
#define SMMU_S2_AA64 (1u << 19)
#define SMMU_S2_RECORD_FAULT (1u << 26)
#define SMMU_S2_CFG_WORD                                                        \
    (SMMU_S2_T0SZ_39 | (SMMU_S2_SL0_1 << 6) | (1u << 8) | (1u << 10) |          \
     (3u << 12) | SMMU_S2_PS_44 | SMMU_S2_AA64 | SMMU_S2_RECORD_FAULT)

#define SMMU_CMD_CFGI_STE 0x03ull
#define SMMU_CMD_TLBI_S12_VMALL 0x28ull
#define SMMU_CMD_SYNC 0x46ull

#define SMMU_QUEUE_LOG2 4u
#define SMMU_QUEUE_ENTRIES (1u << SMMU_QUEUE_LOG2)
#define SMMU_QUEUE_MASK (SMMU_QUEUE_ENTRIES - 1u)
#define SMMU_QUEUE_POS_MASK ((SMMU_QUEUE_ENTRIES << 1) - 1u)

#define SMMU_STREAM_SPLIT 8u
#define SMMU_STREAM_L1_ENTRIES (1u << (16u - SMMU_STREAM_SPLIT))
#define SMMU_STREAM_L2_STES (1u << SMMU_STREAM_SPLIT)
#define SMMU_STREAM_L2_BYTES (SMMU_STREAM_L2_STES * 64u)
#define SMMU_STREAM_L2_ALIGN 0x4000ull

#define SMMU_MAX_DOMAINS 4u
#define SMMU_MAX_L2 4u
#define SMMU_MAX_L3 16u

typedef struct smmu_l3_ref {
    uint8_t l1_idx;
    uint8_t l2_idx;
    uint64_t phys;
} smmu_l3_ref_t;

typedef struct smmu_domain {
    uint32_t in_use;
    uint32_t attached;
    uint32_t stream_id;
    uint16_t vmid;
    uint64_t root_phys;
    uint64_t l2_phys[SMMU_MAX_L2];
    smmu_l3_ref_t l3[SMMU_MAX_L3];
    uint32_t l3_count;
    uint64_t fault_addr;
    uint32_t fault_reason;
    uint32_t fault_valid;
} smmu_domain_t;

static struct {
    uint64_t base;
    uint32_t idr0;
    uint32_t idr1;
    uint32_t idr5;
    uint32_t probed;
    uint32_t active;
    uint32_t sid_bits;
    uint64_t cmdq_phys;
    uint64_t evtq_phys;
    uint64_t stream_l1_phys;
    uint64_t stream_l2_phys[SMMU_STREAM_L1_ENTRIES];
    uint32_t cmds;
    uint32_t evt_cons;
    uint16_t next_vmid;
    smmu_domain_t domains[SMMU_MAX_DOMAINS];
} g_smmu;

static inline void smmu_dsb(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t smmu_rd32(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(g_smmu.base + off);
}

static void smmu_wr32(uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)(g_smmu.base + off) = val;
}

static void smmu_wr64(uint32_t off, uint64_t val)
{
    smmu_wr32(off, (uint32_t)val);
    smmu_wr32(off + 4u, (uint32_t)(val >> 32));
}

int finte_platform_smmu_probe(fplatform_info_t *info)
{
    if (!info || !info->smmu_base) {
        return 0;
    }
    g_smmu.base = info->smmu_base;
    uint32_t idr0 = smmu_rd32(SMMU_IDR0);
    uint32_t idr1 = smmu_rd32(SMMU_IDR1);
    uint32_t idr5 = smmu_rd32(SMMU_IDR5);
    /* Unmapped bus reads on arm64 commonly return 0 or all-ones. Require a
     * non-degenerate IDR block before reporting the SMMU as present. */
    if (idr0 == 0 || idr0 == 0xFFFFFFFFu ||
        idr1 == 0xFFFFFFFFu || idr5 == 0xFFFFFFFFu) {
        g_smmu.probed = 0;
        info->smmu_probed = 0;
        return 0;
    }
    g_smmu.idr0 = idr0;
    g_smmu.idr1 = idr1;
    g_smmu.idr5 = idr5;
    g_smmu.probed = 1;
    info->smmu_idr0 = idr0;
    info->smmu_idr1 = idr1;
    info->smmu_idr5 = idr5;
    info->smmu_probed = 1;
    return 1;
}

int finte_smmu_arm64_active(void)
{
    return g_smmu.active != 0;
}

static uint64_t smmu_alloc_page(void)
{
    void *p = hal_pages_alloc(4096u);
    if (!p) {
        return 0;
    }
    finte_memset(p, 0, 4096u);
    return (uint64_t)(uintptr_t)p;
}

static void smmu_log_line(const char *what, uint32_t a, uint32_t b)
{
    char buf[160];
    int n = finte_format(buf, sizeof(buf),
                         "arm64 smmu: %s a=%u b=%u\n", what,
                         (unsigned)a, (unsigned)b);
    if (n > 0) {
        hal_console_write(buf, (size_t)n);
    }
}

static int smmu_wait_cr0(uint32_t want)
{
    for (uint32_t i = 0; i < 200000u; i++) {
        if ((smmu_rd32(SMMU_CR0ACK) & want) == want) {
            return 0;
        }
    }
    return -1;
}

static int smmu_hw_init(void)
{
    if (g_smmu.active) {
        return 0;
    }
    if (!g_smmu.probed || !g_smmu.base) {
        return -1;
    }
    uint32_t sid_bits = g_smmu.idr1 & 0x3Fu;
    uint32_t ttf = (g_smmu.idr0 >> 2) & 0x3u;
    if ((g_smmu.idr0 & 1u) == 0 || (ttf & 2u) == 0 ||
        sid_bits < SMMU_STREAM_SPLIT || sid_bits > 16u) {
        smmu_log_line("unsupported", sid_bits, g_smmu.idr0);
        return -1;
    }
    g_smmu.sid_bits = sid_bits;

    /* Disable the SMMU/queues before programming bases. */
    smmu_wr32(SMMU_CR0, 0);
    smmu_dsb();
    (void)smmu_wait_cr0(SMMU_CR0_SMMUEN | SMMU_CR0_EVENTQEN |
                        SMMU_CR0_CMDQEN);

    g_smmu.cmdq_phys = smmu_alloc_page();
    g_smmu.evtq_phys = smmu_alloc_page();
    g_smmu.stream_l1_phys = smmu_alloc_page();
    if (!g_smmu.cmdq_phys || !g_smmu.evtq_phys ||
        !g_smmu.stream_l1_phys) {
        smmu_log_line("alloc-failed", 0, 0);
        return -1;
    }
    finte_memset(g_smmu.stream_l2_phys, 0, sizeof(g_smmu.stream_l2_phys));
    g_smmu.cmds = 0;
    g_smmu.evt_cons = 0;
    g_smmu.next_vmid = 1;
    finte_memset(g_smmu.domains, 0, sizeof(g_smmu.domains));

    smmu_wr32(SMMU_IRQ_CTRL, 0);
    uint32_t gerror = smmu_rd32(SMMU_GERROR);
    smmu_wr32(SMMU_GERRORN, gerror);
    smmu_wr64(SMMU_STRTAB_BASE,
              g_smmu.stream_l1_phys &
                  (((1ull << 52) - 1ull) & ~0x3Full));
    smmu_wr32(SMMU_STRTAB_BASE_CFG,
              (1u << 16) | (SMMU_STREAM_SPLIT << 6) | sid_bits);
    smmu_wr64(SMMU_CMDQ_BASE,
              (g_smmu.cmdq_phys & ~0xFFFull) | SMMU_QUEUE_LOG2);
    smmu_wr32(SMMU_CMDQ_PROD, 0);
    smmu_wr32(SMMU_CMDQ_CONS, 0);
    smmu_wr64(SMMU_EVENTQ_BASE,
              (g_smmu.evtq_phys & ~0xFFFull) | SMMU_QUEUE_LOG2);
    smmu_wr32(SMMU_EVENTQ_CONS, 0);
    /* Keep table/queue memory accesses non-cacheable/simple for bring-up. */
    smmu_wr32(SMMU_CR1, 0);
    /* Unmatched streams abort rather than bypass. */
    smmu_wr32(SMMU_GBPA, SMMU_GBPA_ABORT | SMMU_GBPA_UPDATE);
    smmu_dsb();
    for (uint32_t i = 0; i < 20000u; i++) {
        if ((smmu_rd32(SMMU_GBPA) & SMMU_GBPA_UPDATE) == 0) {
            break;
        }
    }
    uint32_t want = SMMU_CR0_SMMUEN | SMMU_CR0_EVENTQEN | SMMU_CR0_CMDQEN;
    smmu_wr32(SMMU_CR0, want);
    smmu_dsb();
    if (smmu_wait_cr0(want) != 0) {
        smmu_log_line("enable-failed", smmu_rd32(SMMU_CR0ACK), want);
        smmu_wr32(SMMU_CR0, 0);
        smmu_dsb();
        return -1;
    }
    g_smmu.active = 1;
    {
        char buf[128];
        int n = finte_format(buf, sizeof(buf),
                             "arm64 smmu: active sid_bits=%u queue_log2=%u\n",
                             (unsigned)sid_bits, (unsigned)SMMU_QUEUE_LOG2);
        if (n > 0) {
            hal_console_write(buf, (size_t)n);
        }
    }
    return 0;
}

static int smmu_submit(uint64_t d0, uint64_t d1)
{
    if (!g_smmu.active) {
        return -1;
    }
    uint32_t idx = g_smmu.cmds & SMMU_QUEUE_MASK;
    volatile uint64_t *slot =
        (volatile uint64_t *)(uintptr_t)(g_smmu.cmdq_phys +
                                         (uint64_t)idx * 16u);
    slot[0] = d0;
    slot[1] = d1;
    smmu_dsb();
    g_smmu.cmds++;
    uint32_t reg = g_smmu.cmds & SMMU_QUEUE_POS_MASK;
    smmu_wr32(SMMU_CMDQ_PROD, reg);
    smmu_dsb();
    for (uint32_t i = 0; i < 500000u; i++) {
        uint32_t cons = smmu_rd32(SMMU_CMDQ_CONS);
        uint32_t err = (cons >> 24) & 0x7Fu;
        if (err != 0) {
            smmu_log_line("command-error", err, (uint32_t)(d0 & 0xFFu));
            return -1;
        }
        if ((cons & SMMU_QUEUE_POS_MASK) == reg) {
            return 0;
        }
    }
    smmu_log_line("command-timeout", (uint32_t)(d0 & 0xFFu),
                  smmu_rd32(SMMU_CMDQ_CONS));
    return -1;
}

static int smmu_sync_ste(uint32_t sid, uint32_t vmid)
{
    if (smmu_submit(SMMU_CMD_CFGI_STE | ((uint64_t)sid << 32), 1ull) != 0) {
        return -1;
    }
    if (smmu_submit(SMMU_CMD_TLBI_S12_VMALL | ((uint64_t)vmid << 32),
                    0ull) != 0) {
        return -1;
    }
    return smmu_submit(SMMU_CMD_SYNC, 0ull);
}

static uint64_t smmu_stream_l2(uint32_t l1_idx)
{
    if (l1_idx >= SMMU_STREAM_L1_ENTRIES) {
        return 0;
    }
    if (g_smmu.stream_l2_phys[l1_idx]) {
        return g_smmu.stream_l2_phys[l1_idx];
    }
    void *mem = hal_pages_alloc((size_t)SMMU_STREAM_L2_BYTES +
                                SMMU_STREAM_L2_ALIGN);
    if (!mem) {
        return 0;
    }
    finte_memset(mem, 0,
                 (size_t)SMMU_STREAM_L2_BYTES + SMMU_STREAM_L2_ALIGN);
    uint64_t base =
        ((uint64_t)(uintptr_t)mem + SMMU_STREAM_L2_ALIGN - 1u) &
        ~(SMMU_STREAM_L2_ALIGN - 1u);
    g_smmu.stream_l2_phys[l1_idx] = base;
    volatile uint64_t *l1 =
        (volatile uint64_t *)(uintptr_t)g_smmu.stream_l1_phys;
    l1[l1_idx] = (base & (((1ull << 52) - 1ull) & ~0x3Full)) |
                 (uint64_t)(SMMU_STREAM_SPLIT + 1u);
    smmu_dsb();
    return base;
}

static int smmu_write_ste(smmu_domain_t *d)
{
    uint32_t sid = d->stream_id;
    uint32_t l1_idx = sid >> SMMU_STREAM_SPLIT;
    uint64_t l2 = smmu_stream_l2(l1_idx);
    if (!l2) {
        return -1;
    }
    volatile uint64_t *ste =
        (volatile uint64_t *)(uintptr_t)(l2 +
                                         (uint64_t)(sid & 0xFFu) * 64u);
    for (uint32_t i = 0; i < 8u; i++) {
        ste[i] = 0;
    }
    if (d->attached) {
        ste[0] = SMMU_CFG_V | SMMU_CFG_S2_TRANS;
        ste[1] = 0;
        ste[2] = (uint64_t)d->vmid |
                 ((uint64_t)SMMU_S2_CFG_WORD << 32);
        ste[3] = d->root_phys & (((1ull << 52) - 1ull) & ~0xFull);
    }
    smmu_dsb();
    return smmu_sync_ste(sid, d->vmid);
}

static smmu_domain_t *smmu_domain_find(uint32_t sid)
{
    for (uint32_t i = 0; i < SMMU_MAX_DOMAINS; i++) {
        if (g_smmu.domains[i].in_use &&
            g_smmu.domains[i].stream_id == sid) {
            return &g_smmu.domains[i];
        }
    }
    return NULL;
}

static smmu_domain_t *smmu_domain_get(uint32_t sid)
{
    smmu_domain_t *d = smmu_domain_find(sid);
    if (d) {
        return d;
    }
    for (uint32_t i = 0; i < SMMU_MAX_DOMAINS; i++) {
        if (g_smmu.domains[i].in_use) {
            continue;
        }
        d = &g_smmu.domains[i];
        finte_memset(d, 0, sizeof(*d));
        d->in_use = 1;
        d->stream_id = sid;
        d->vmid = g_smmu.next_vmid++;
        if (d->vmid == 0 || d->vmid > 15u) {
            d->vmid = (uint16_t)((d->vmid % 15u) + 1u);
        }
        d->root_phys = smmu_alloc_page();
        if (!d->root_phys) {
            d->in_use = 0;
            return NULL;
        }
        return d;
    }
    return NULL;
}

static uint64_t *smmu_table(uint64_t phys)
{
    return (uint64_t *)(uintptr_t)phys;
}

static void smmu_domain_clear_tables(smmu_domain_t *d)
{
    if (!d || !d->root_phys) {
        return;
    }
    finte_memset(smmu_table(d->root_phys), 0, 4096u);
    for (uint32_t i = 0; i < SMMU_MAX_L2; i++) {
        if (d->l2_phys[i]) {
            finte_memset(smmu_table(d->l2_phys[i]), 0, 4096u);
        }
    }
    for (uint32_t i = 0; i < d->l3_count; i++) {
        if (d->l3[i].phys) {
            finte_memset(smmu_table(d->l3[i].phys), 0, 4096u);
        }
    }
}

static int smmu_map_page(smmu_domain_t *d, uint64_t pa)
{
    if (!d || pa >= 0x100000000ull) {
        return -1;
    }
    pa &= ~0xFFFull;
    uint32_t l1i = (uint32_t)((pa >> 30) & 0x3u);
    if (!d->l2_phys[l1i]) {
        uint64_t p = smmu_alloc_page();
        if (!p) {
            return -1;
        }
        d->l2_phys[l1i] = p;
    }
    smmu_table(d->root_phys)[l1i] = d->l2_phys[l1i] | 3ull;
    uint64_t *l2 = smmu_table(d->l2_phys[l1i]);
    uint32_t l2i = (uint32_t)((pa >> 21) & 0x1FFu);
    uint64_t l3p = 0;
    for (uint32_t i = 0; i < d->l3_count; i++) {
        if (d->l3[i].l1_idx == l1i && d->l3[i].l2_idx == l2i) {
            l3p = d->l3[i].phys;
            break;
        }
    }
    if (!l3p) {
        if (d->l3_count >= SMMU_MAX_L3) {
            return -1;
        }
        l3p = smmu_alloc_page();
        if (!l3p) {
            return -1;
        }
        d->l3[d->l3_count].l1_idx = (uint8_t)l1i;
        d->l3[d->l3_count].l2_idx = (uint8_t)l2i;
        d->l3[d->l3_count].phys = l3p;
        d->l3_count++;
    }
    l2[l2i] = l3p | 3ull;
    uint64_t *l3t = smmu_table(l3p);
    /* Stage-2 page descriptor: valid page, Normal WB (MemAttr=0xF),
     * inner-shareable, AF=1, S2AP=read/write. */
    l3t[(pa >> 12) & 0x1FFu] = (pa & ~0xFFFull) | 0x7FFull;
    return 0;
}

static int smmu_map_region(smmu_domain_t *d, uint64_t phys, uint64_t size)
{
    if (!phys || !size) {
        return 0;
    }
    uint64_t start = phys & ~0xFFFull;
    uint64_t end = (phys + size + 0xFFFull) & ~0xFFFull;
    if (end < start || end > 0x100000000ull) {
        return -1;
    }
    for (uint64_t pa = start; pa < end; pa += 4096u) {
        if (smmu_map_page(d, pa) != 0) {
            return -1;
        }
    }
    return 0;
}

static void smmu_drain_events(void)
{
    if (!g_smmu.active) {
        return;
    }
    for (uint32_t guard = 0; guard < 64u; guard++) {
        uint32_t prod = smmu_rd32(SMMU_EVENTQ_PROD);
        if ((prod & SMMU_QUEUE_POS_MASK) ==
            (g_smmu.evt_cons & SMMU_QUEUE_POS_MASK)) {
            break;
        }
        uint32_t idx = g_smmu.evt_cons & SMMU_QUEUE_MASK;
        volatile uint64_t *ev =
            (volatile uint64_t *)(uintptr_t)(g_smmu.evtq_phys +
                                             (uint64_t)idx * 32u);
        smmu_dsb();
        uint64_t q0 = ev[0];
        uint64_t q2 = ev[2];
        ev[0] = 0;
        ev[1] = 0;
        ev[2] = 0;
        ev[3] = 0;
        g_smmu.evt_cons++;
        smmu_wr32(SMMU_EVENTQ_CONS, g_smmu.evt_cons & SMMU_QUEUE_POS_MASK);
        uint32_t type = (uint32_t)(q0 & 0xFFu);
        uint32_t sid = (uint32_t)(q0 >> 32);
        smmu_domain_t *d = smmu_domain_find(sid);
        if (d && type) {
            d->fault_addr = q2;
            d->fault_reason = type;
            d->fault_valid = 1;
        }
        if (type) {
            char buf[160];
            int n = finte_format(buf, sizeof(buf),
                                 "arm64 smmu: fault type=0x%x sid=0x%x "
                                 "addr=0x%llx\n",
                                 (unsigned)type, (unsigned)sid,
                                 (unsigned long long)q2);
            if (n > 0) {
                hal_console_write(buf, (size_t)n);
            }
        }
    }
}

int finte_smmu_arm64_assign_window(uint32_t stream_id, uint64_t phys1,
                                   uint64_t size1, uint64_t phys2,
                                   uint64_t size2)
{
    if (smmu_hw_init() != 0) {
        return -1;
    }
    smmu_drain_events();
    smmu_domain_t *d = smmu_domain_get(stream_id);
    if (!d) {
        return -1;
    }
    smmu_domain_clear_tables(d);
    d->fault_addr = 0;
    d->fault_reason = 0;
    d->fault_valid = 0;
    if (smmu_map_region(d, phys1, size1) != 0 ||
        smmu_map_region(d, phys2, size2) != 0) {
        smmu_domain_clear_tables(d);
        return -1;
    }
    smmu_dsb();
    d->attached = 1;
    if (smmu_write_ste(d) != 0) {
        d->attached = 0;
        (void)smmu_write_ste(d);
        return -1;
    }
    return 0;
}

void finte_smmu_arm64_revoke(uint32_t stream_id)
{
    if (!g_smmu.active) {
        return;
    }
    smmu_drain_events();
    smmu_domain_t *d = smmu_domain_find(stream_id);
    if (!d) {
        return;
    }
    smmu_domain_clear_tables(d);
    d->attached = 0;
    d->fault_addr = 0;
    d->fault_reason = 0;
    d->fault_valid = 0;
    smmu_dsb();
    (void)smmu_write_ste(d);
}

int finte_smmu_arm64_fault_status(uint32_t stream_id, uint64_t *addr,
                                  uint32_t *reason)
{
    if (addr) {
        *addr = 0;
    }
    if (reason) {
        *reason = 0;
    }
    if (!g_smmu.active) {
        return -1;
    }
    smmu_drain_events();
    smmu_domain_t *d = smmu_domain_find(stream_id);
    if (!d) {
        return -1;
    }
    if (d->fault_valid) {
        if (addr) {
            *addr = d->fault_addr;
        }
        if (reason) {
            *reason = d->fault_reason;
        }
    }
    return 0;
}
