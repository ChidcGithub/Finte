/* ARM SMMUv3 driver: multi-instance discovery probe, stage-2 translation
 * domains and stream-table attachment for arm64 DMA isolation.
 *
 * The platform layer discovers SMMUv3 MMIO blocks (DTB `arm,smmu-v3` nodes or
 * ACPI IORT SMMUv3 nodes) together with PCIe ID mappings and wired event
 * interrupts. Early probe validates IDR0/IDR1/IDR5 for every discovered
 * instance. On first DMA-window assignment the driver enables that SMMU with
 * a sparse two-level stream table (8-bit split, 8..20-bit StreamID support),
 * a command/event queue pair, and stage-2 domains with 39-bit IPA, 4 KiB
 * granule and 44-bit output address format. Granted physical pages are
 * identity-mapped in stage-2; unmapped DMA raises translation/permission
 * faults recorded in the event queue. Event delivery is wired SPI with
 * polling fallback; the fault status call drains any pending records and
 * returns the last fault for the stream.
 *
 * Scope: up to four SMMUv3 instances, StreamID width 8..20 bits, 4 KiB
 * granule, up to four domains per SMMU, 39-bit IPA identity window, dynamic
 * L2/L3 tables, explicit domain teardown. Wired event interrupts use the
 * platform GIC; PRI/MSI/ITS delivery and physical validation remain outside
 * this bounded implementation. */
#include "finte/finte.h"
#include "finte/platform.h"
#include "gic.h"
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
#define SMMU_IRQ_CTRL_GERROR (1u << 0)
#define SMMU_IRQ_CTRL_PRIQ (1u << 1)
#define SMMU_IRQ_CTRL_EVENTQ (1u << 2)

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

#define SMMU_STREAM_L2_STES (1u << FPLATFORM_SMMU_STREAM_SPLIT)
#define SMMU_STREAM_L2_BYTES ((uint64_t)SMMU_STREAM_L2_STES * 64u)
#define SMMU_STREAM_L2_ALIGN SMMU_STREAM_L2_BYTES

#define SMMU_ADDR_MASK (((1ull << 52) - 1ull) & ~0x3Full)
#define SMMU_IPA_LIMIT (1ull << 39)
#define SMMU_PA_LIMIT (1ull << 44)
#define SMMU_MAX_DOMAINS 4u
#define SMMU_MAX_L2_PER_DOMAIN 512u
#define SMMU_MAX_L3_PER_DOMAIN 1024u
#define SMMU_L1_ENTRIES 512u

typedef struct smmu_domain {
    uint32_t in_use;
    uint32_t attached;
    uint32_t stream_id;
    uint16_t vmid;
    uint32_t l2_count;
    uint32_t l3_count;
    uint64_t root_phys;
    uint64_t fault_addr;
    uint32_t fault_reason;
    uint32_t fault_valid;
} smmu_domain_t;

typedef struct smmu_dev {
    uint64_t base;
    uint32_t idr0;
    uint32_t idr1;
    uint32_t idr5;
    uint32_t probed;
    uint32_t active;
    uint32_t sid_bits;
    uint32_t event_irq;
    uint32_t pri_irq;
    uint32_t sync_irq;
    uint32_t gerr_irq;
    uint32_t irq_enabled;
    uint32_t irq_seen;
    uint32_t gerror_irq_enabled;
    uint32_t gerror_irq_seen;
    uint32_t gerror_ack;
    uint32_t gerror_logged;
    uint32_t gerror_last;
    uint32_t l1_entries;
    uint64_t cmdq_phys;
    uint64_t evtq_phys;
    uint64_t stream_l1_phys;
    uint64_t stream_l1_bytes;
    uint64_t stream_l1_align;
    void *stream_l1_alloc;
    size_t stream_l1_alloc_bytes;
    uint32_t cmds;
    uint32_t evt_cons;
    uint16_t next_vmid;
    volatile int lock;
    smmu_domain_t domains[SMMU_MAX_DOMAINS];
} smmu_dev_t;

static smmu_dev_t g_smmus[FPLATFORM_MAX_SMMUS];

static inline void smmu_dsb(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t smmu_rd32(smmu_dev_t *s, uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(s->base + off);
}

static void smmu_wr32(smmu_dev_t *s, uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)(s->base + off) = val;
}

static void smmu_wr64(smmu_dev_t *s, uint32_t off, uint64_t val)
{
    smmu_wr32(s, off, (uint32_t)val);
    smmu_wr32(s, off + 4u, (uint32_t)(val >> 32));
}

int finte_platform_smmu_probe(fplatform_info_t *info)
{
    if (!info) {
        return 0;
    }
    finte_memset(g_smmus, 0, sizeof(g_smmus));
    int probed = 0;
    for (uint32_t i = 0;
         i < info->smmu_count && i < FPLATFORM_MAX_SMMUS; i++) {
        fplatform_smmu_t *si = &info->smmus[i];
        si->probed = 0;
        si->idr0 = 0;
        si->idr1 = 0;
        si->idr5 = 0;
        if (!si->base) {
            continue;
        }
        smmu_dev_t *s = &g_smmus[i];
        s->base = si->base;
        s->event_irq = si->event_irq;
        s->pri_irq = si->pri_irq;
        s->sync_irq = si->sync_irq;
        s->gerr_irq = si->gerr_irq;
        uint32_t idr0 = smmu_rd32(s, SMMU_IDR0);
        uint32_t idr1 = smmu_rd32(s, SMMU_IDR1);
        uint32_t idr5 = smmu_rd32(s, SMMU_IDR5);
        /* Unmapped bus reads on arm64 commonly return 0 or all-ones.
         * Require a non-degenerate IDR block before reporting presence. */
        if (idr0 == 0 || idr0 == 0xFFFFFFFFu ||
            idr1 == 0xFFFFFFFFu || idr5 == 0xFFFFFFFFu) {
            continue;
        }
        s->idr0 = idr0;
        s->idr1 = idr1;
        s->idr5 = idr5;
        s->probed = 1;
        si->idr0 = idr0;
        si->idr1 = idr1;
        si->idr5 = idr5;
        si->probed = 1;
        probed++;
    }
    return probed;
}

int finte_smmu_arm64_active(uint32_t smmu_index)
{
    return smmu_index < FPLATFORM_MAX_SMMUS &&
           g_smmus[smmu_index].active != 0;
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

static int smmu_wait_cr0(smmu_dev_t *s, uint32_t want)
{
    for (uint32_t i = 0; i < 200000u; i++) {
        if ((smmu_rd32(s, SMMU_CR0ACK) & want) == want) {
            return 0;
        }
    }
    return -1;
}

static void smmu_drain_events_locked(smmu_dev_t *s);

static void smmu_poll_gerror_locked(smmu_dev_t *s)
{
    if (!s || !s->active) {
        return;
    }
    uint32_t g = smmu_rd32(s, SMMU_GERROR);
    uint32_t pending = g ^ s->gerror_ack;
    if (!pending) {
        return;
    }
    s->gerror_last = pending;
    if (g != s->gerror_logged) {
        s->gerror_logged = g;
        char buf[96];
        int n = finte_format(buf, sizeof(buf),
                             "arm64 smmu: gerror=0x%x\n",
                             (unsigned)pending);
        if (n > 0) {
            hal_console_write(buf, (size_t)n);
        }
    }
    s->gerror_ack = g;
    smmu_wr32(s, SMMU_GERRORN, g);
    smmu_dsb();
}

static void smmu_event_irq(void *arg)
{
    smmu_dev_t *s = (smmu_dev_t *)arg;
    if (!s || !s->active) {
        return;
    }
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&s->lock);
    if (s->active) {
        if (!s->irq_seen) {
            s->irq_seen = 1;
            char buf[96];
            int n = finte_format(buf, sizeof(buf),
                                 "arm64 smmu: event irq intid=%u\n",
                                 (unsigned)s->event_irq);
            if (n > 0) {
                hal_console_write(buf, (size_t)n);
            }
        }
        smmu_drain_events_locked(s);
        smmu_poll_gerror_locked(s);
    }
    hal_spin_unlock(&s->lock);
    hal_irq_restore(flags);
}

static void smmu_gerror_irq(void *arg)
{
    smmu_dev_t *s = (smmu_dev_t *)arg;
    if (!s || !s->active) {
        return;
    }
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&s->lock);
    if (s->active) {
        if (!s->gerror_irq_seen) {
            s->gerror_irq_seen = 1;
            char buf[96];
            int n = finte_format(buf, sizeof(buf),
                                 "arm64 smmu: gerror irq intid=%u\n",
                                 (unsigned)s->gerr_irq);
            if (n > 0) {
                hal_console_write(buf, (size_t)n);
            }
        }
        smmu_poll_gerror_locked(s);
    }
    hal_spin_unlock(&s->lock);
    hal_irq_restore(flags);
}

static int smmu_hw_init(smmu_dev_t *s)
{
    if (s->active) {
        return 0;
    }
    if (!s->probed || !s->base) {
        return -1;
    }
    uint32_t sid_bits = s->idr1 & 0x3Fu;
    uint32_t split = finte_platform_smmu_stream_split(sid_bits);
    uint32_t l1_entries = finte_platform_smmu_stream_l1_entries(sid_bits);
    uint32_t ttf = (s->idr0 >> 2) & 0x3u;
    uint32_t st_level = (s->idr0 >> 27) & 0x3u;
    if ((s->idr0 & 1u) == 0 || (ttf & 2u) == 0 || !split ||
        !l1_entries || st_level == 0) {
        smmu_log_line("unsupported", sid_bits, s->idr0);
        return -1;
    }
    s->sid_bits = sid_bits;
    s->l1_entries = l1_entries;

    /* Disable the SMMU/queues before programming bases. */
    smmu_wr32(s, SMMU_CR0, 0);
    smmu_dsb();
    (void)smmu_wait_cr0(s, SMMU_CR0_SMMUEN | SMMU_CR0_EVENTQEN |
                              SMMU_CR0_CMDQEN);

    uint64_t cmdq_phys = smmu_alloc_page();
    uint64_t evtq_phys = smmu_alloc_page();
    uint64_t l1_bytes = (uint64_t)l1_entries * 8u;
    uint64_t l1_align = l1_bytes < 64u ? 64u : l1_bytes;
    size_t l1_alloc = (size_t)(l1_bytes + l1_align);
    void *l1_mem = hal_pages_alloc(l1_alloc);
    if (!cmdq_phys || !evtq_phys || !l1_mem) {
        if (cmdq_phys) {
            hal_pages_free((void *)(uintptr_t)cmdq_phys, 4096u);
        }
        if (evtq_phys) {
            hal_pages_free((void *)(uintptr_t)evtq_phys, 4096u);
        }
        if (l1_mem) {
            hal_pages_free(l1_mem, l1_alloc);
        }
        smmu_log_line("alloc-failed", sid_bits, l1_entries);
        return -1;
    }
    finte_memset(l1_mem, 0, l1_alloc);
    uint64_t l1_phys =
        ((uint64_t)(uintptr_t)l1_mem + l1_align - 1u) & ~(l1_align - 1u);
    s->cmdq_phys = cmdq_phys;
    s->evtq_phys = evtq_phys;
    s->stream_l1_phys = l1_phys;
    s->stream_l1_bytes = l1_bytes;
    s->stream_l1_align = l1_align;
    s->stream_l1_alloc = l1_mem;
    s->stream_l1_alloc_bytes = l1_alloc;
    s->cmds = 0;
    s->evt_cons = 0;
    s->next_vmid = 1;
    s->irq_seen = 0;
    s->irq_enabled = 0;
    s->gerror_irq_seen = 0;
    s->gerror_irq_enabled = 0;
    s->gerror_ack = 0;
    s->gerror_logged = 0;
    s->gerror_last = 0;
    finte_memset(s->domains, 0, sizeof(s->domains));

    smmu_wr32(s, SMMU_IRQ_CTRL, 0);
    uint32_t gerror = smmu_rd32(s, SMMU_GERROR);
    smmu_wr32(s, SMMU_GERRORN, gerror);
    s->gerror_ack = gerror;
    s->gerror_logged = gerror;
    smmu_wr64(s, SMMU_STRTAB_BASE, l1_phys & SMMU_ADDR_MASK);
    smmu_wr32(s, SMMU_STRTAB_BASE_CFG,
              (1u << 16) | (split << 6) | sid_bits);
    smmu_wr64(s, SMMU_CMDQ_BASE,
              (s->cmdq_phys & ~0xFFFull) | SMMU_QUEUE_LOG2);
    smmu_wr32(s, SMMU_CMDQ_PROD, 0);
    smmu_wr32(s, SMMU_CMDQ_CONS, 0);
    smmu_wr64(s, SMMU_EVENTQ_BASE,
              (s->evtq_phys & ~0xFFFull) | SMMU_QUEUE_LOG2);
    smmu_wr32(s, SMMU_EVENTQ_CONS, 0);
    /* Keep table/queue memory accesses non-cacheable/simple for bring-up. */
    smmu_wr32(s, SMMU_CR1, 0);
    /* Unmatched streams abort rather than bypass. */
    smmu_wr32(s, SMMU_GBPA, SMMU_GBPA_ABORT | SMMU_GBPA_UPDATE);
    smmu_dsb();
    for (uint32_t i = 0; i < 20000u; i++) {
        if ((smmu_rd32(s, SMMU_GBPA) & SMMU_GBPA_UPDATE) == 0) {
            break;
        }
    }
    uint32_t want = SMMU_CR0_SMMUEN | SMMU_CR0_EVENTQEN | SMMU_CR0_CMDQEN;
    smmu_wr32(s, SMMU_CR0, want);
    smmu_dsb();
    if (smmu_wait_cr0(s, want) != 0) {
        smmu_log_line("enable-failed", smmu_rd32(s, SMMU_CR0ACK), want);
        smmu_wr32(s, SMMU_CR0, 0);
        smmu_dsb();
        hal_pages_free((void *)(uintptr_t)s->cmdq_phys, 4096u);
        hal_pages_free((void *)(uintptr_t)s->evtq_phys, 4096u);
        hal_pages_free(s->stream_l1_alloc, s->stream_l1_alloc_bytes);
        s->cmdq_phys = 0;
        s->evtq_phys = 0;
        s->stream_l1_phys = 0;
        s->stream_l1_alloc = NULL;
        s->stream_l1_alloc_bytes = 0;
        return -1;
    }
    s->active = 1;

    if (s->event_irq &&
        gic_irq_register(s->event_irq, smmu_event_irq, s) == 0) {
        s->irq_enabled = 1;
    } else if (s->event_irq) {
        char buf[128];
        int n = finte_format(buf, sizeof(buf),
                             "arm64 smmu: irq unavailable intid=%u\n",
                             (unsigned)s->event_irq);
        if (n > 0) {
            hal_console_write(buf, (size_t)n);
        }
    }
    if (s->gerr_irq) {
        if (s->gerr_irq == s->event_irq) {
            /* Combined event/GERROR wired line: the event handler also
             * drains and acknowledges GERROR. */
            s->gerror_irq_enabled = s->irq_enabled;
        } else if (gic_irq_register(s->gerr_irq, smmu_gerror_irq, s) == 0) {
            s->gerror_irq_enabled = 1;
        } else {
            char buf[128];
            int n = finte_format(buf, sizeof(buf),
                                 "arm64 smmu: gerror irq unavailable "
                                 "intid=%u\n",
                                 (unsigned)s->gerr_irq);
            if (n > 0) {
                hal_console_write(buf, (size_t)n);
            }
        }
    }
    uint32_t irq_en = 0;
    if (s->irq_enabled) {
        irq_en |= SMMU_IRQ_CTRL_EVENTQ;
    }
    if (s->gerror_irq_enabled) {
        irq_en |= SMMU_IRQ_CTRL_GERROR;
    }
    if (irq_en) {
        smmu_wr32(s, SMMU_IRQ_CTRL, irq_en);
        smmu_dsb();
    }
    {
        char buf[160];
        int n = finte_format(buf, sizeof(buf),
                             "arm64 smmu: active sid_bits=%u queue_log2=%u "
                             "irq=%u\n",
                             (unsigned)sid_bits, (unsigned)SMMU_QUEUE_LOG2,
                             (unsigned)(s->irq_enabled ? s->event_irq : 0u));
        if (n > 0) {
            hal_console_write(buf, (size_t)n);
        }
    }
    {
        char buf[160];
        int n = finte_format(buf, sizeof(buf),
                             "arm64 smmu: irq evt=%u pri=%u sync=%u "
                             "gerr=%u\n",
                             (unsigned)s->event_irq, (unsigned)s->pri_irq,
                             (unsigned)s->sync_irq, (unsigned)s->gerr_irq);
        if (n > 0) {
            hal_console_write(buf, (size_t)n);
        }
    }
    return 0;
}

static int smmu_submit(smmu_dev_t *s, uint64_t d0, uint64_t d1)
{
    if (!s->active) {
        return -1;
    }
    uint32_t idx = s->cmds & SMMU_QUEUE_MASK;
    volatile uint64_t *slot =
        (volatile uint64_t *)(uintptr_t)(s->cmdq_phys +
                                         (uint64_t)idx * 16u);
    slot[0] = d0;
    slot[1] = d1;
    smmu_dsb();
    s->cmds++;
    uint32_t reg = s->cmds & SMMU_QUEUE_POS_MASK;
    smmu_wr32(s, SMMU_CMDQ_PROD, reg);
    smmu_dsb();
    for (uint32_t i = 0; i < 500000u; i++) {
        uint32_t cons = smmu_rd32(s, SMMU_CMDQ_CONS);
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
                  smmu_rd32(s, SMMU_CMDQ_CONS));
    return -1;
}

static int smmu_sync_ste(smmu_dev_t *s, uint32_t sid, uint32_t vmid)
{
    if (smmu_submit(s, SMMU_CMD_CFGI_STE | ((uint64_t)sid << 32), 1ull) !=
        0) {
        return -1;
    }
    if (smmu_submit(s, SMMU_CMD_TLBI_S12_VMALL | ((uint64_t)vmid << 32),
                    0ull) != 0) {
        return -1;
    }
    return smmu_submit(s, SMMU_CMD_SYNC, 0ull);
}

static uint64_t smmu_stream_l2(smmu_dev_t *s, uint32_t l1_idx)
{
    if (l1_idx >= s->l1_entries || !s->stream_l1_phys) {
        return 0;
    }
    volatile uint64_t *l1 =
        (volatile uint64_t *)(uintptr_t)s->stream_l1_phys;
    uint64_t desc = l1[l1_idx];
    if ((desc & SMMU_ADDR_MASK) != 0) {
        return desc & SMMU_ADDR_MASK;
    }
    size_t alloc_bytes =
        (size_t)(SMMU_STREAM_L2_BYTES + SMMU_STREAM_L2_ALIGN);
    void *mem = hal_pages_alloc(alloc_bytes);
    if (!mem) {
        return 0;
    }
    finte_memset(mem, 0, alloc_bytes);
    uint64_t base =
        ((uint64_t)(uintptr_t)mem + SMMU_STREAM_L2_ALIGN - 1u) &
        ~(SMMU_STREAM_L2_ALIGN - 1u);
    l1[l1_idx] = (base & SMMU_ADDR_MASK) |
                 (uint64_t)(FPLATFORM_SMMU_STREAM_SPLIT + 1u);
    smmu_dsb();
    return base;
}

static int smmu_write_ste(smmu_dev_t *s, smmu_domain_t *d)
{
    uint32_t sid = d->stream_id;
    uint32_t l1_idx = sid >> FPLATFORM_SMMU_STREAM_SPLIT;
    uint64_t l2 = smmu_stream_l2(s, l1_idx);
    if (!l2) {
        return -1;
    }
    uint32_t l2_idx = sid & (SMMU_STREAM_L2_STES - 1u);
    volatile uint64_t *ste =
        (volatile uint64_t *)(uintptr_t)(l2 + (uint64_t)l2_idx * 64u);
    for (uint32_t i = 0; i < 8u; i++) {
        ste[i] = 0;
    }
    if (d->attached) {
        ste[0] = SMMU_CFG_V | SMMU_CFG_S2_TRANS;
        ste[1] = 0;
        ste[2] = (uint64_t)d->vmid |
                 ((uint64_t)SMMU_S2_CFG_WORD << 32);
        ste[3] = d->root_phys & SMMU_ADDR_MASK;
    }
    smmu_dsb();
    return smmu_sync_ste(s, sid, d->vmid);
}

static smmu_domain_t *smmu_domain_find(smmu_dev_t *s, uint32_t sid)
{
    for (uint32_t i = 0; i < SMMU_MAX_DOMAINS; i++) {
        if (s->domains[i].in_use && s->domains[i].stream_id == sid) {
            return &s->domains[i];
        }
    }
    return NULL;
}

static smmu_domain_t *smmu_domain_get(smmu_dev_t *s, uint32_t sid)
{
    smmu_domain_t *d = smmu_domain_find(s, sid);
    if (d && d->root_phys) {
        return d;
    }
    for (uint32_t i = 0; i < SMMU_MAX_DOMAINS; i++) {
        if (s->domains[i].in_use && s->domains[i].root_phys) {
            continue;
        }
        d = &s->domains[i];
        finte_memset(d, 0, sizeof(*d));
        uint64_t root = smmu_alloc_page();
        if (!root) {
            return NULL;
        }
        d->in_use = 1;
        d->stream_id = sid;
        d->root_phys = root;
        uint16_t v = s->next_vmid ? s->next_vmid : 1u;
        for (uint32_t guard = 0; guard < 0xFFFFu; guard++) {
            int used = 0;
            for (uint32_t j = 0; j < SMMU_MAX_DOMAINS; j++) {
                if (s->domains[j].in_use && j != i &&
                    s->domains[j].vmid == v) {
                    used = 1;
                    break;
                }
            }
            if (!used) {
                break;
            }
            v = (uint16_t)(v + 1u);
            if (v == 0) {
                v = 1u;
            }
        }
        if (v == 0) {
            v = 1u;
        }
        d->vmid = v;
        s->next_vmid = (uint16_t)(v == 0xFFFFu ? 1u : v + 1u);
        return d;
    }
    return NULL;
}

static uint64_t *smmu_table(uint64_t phys)
{
    return (uint64_t *)(uintptr_t)phys;
}

static void smmu_domain_free_tables(smmu_domain_t *d)
{
    if (!d || !d->root_phys) {
        return;
    }
    uint64_t *root = smmu_table(d->root_phys);
    for (uint32_t i = 0; i < SMMU_L1_ENTRIES; i++) {
        uint64_t l2e = root[i];
        if (!l2e) {
            continue;
        }
        uint64_t l2_phys = l2e & SMMU_ADDR_MASK;
        if (l2_phys) {
            uint64_t *l2 = smmu_table(l2_phys);
            for (uint32_t j = 0; j < SMMU_L1_ENTRIES; j++) {
                uint64_t l3e = l2[j];
                if (!l3e) {
                    continue;
                }
                uint64_t l3_phys = l3e & SMMU_ADDR_MASK;
                if (l3_phys) {
                    hal_pages_free((void *)(uintptr_t)l3_phys, 4096u);
                }
            }
            hal_pages_free((void *)(uintptr_t)l2_phys, 4096u);
        }
        root[i] = 0;
    }
    hal_pages_free((void *)(uintptr_t)d->root_phys, 4096u);
    d->root_phys = 0;
    d->l2_count = 0;
    d->l3_count = 0;
}

static int smmu_map_page(smmu_dev_t *s, smmu_domain_t *d, uint64_t ipa,
                         uint64_t pa)
{
    (void)s;
    if (!d || !d->root_phys || (ipa & 0xFFFull) || (pa & 0xFFFull)) {
        return -1;
    }
    if (ipa >= SMMU_IPA_LIMIT || pa >= SMMU_PA_LIMIT) {
        return -1;
    }
    uint64_t *root = smmu_table(d->root_phys);
    uint32_t l1i = (uint32_t)((ipa >> 30) & 0x1FFu);
    uint64_t l2_phys = root[l1i] & SMMU_ADDR_MASK;
    if (!l2_phys) {
        if (d->l2_count >= SMMU_MAX_L2_PER_DOMAIN) {
            return -1;
        }
        l2_phys = smmu_alloc_page();
        if (!l2_phys) {
            return -1;
        }
        root[l1i] = l2_phys | 3ull;
        d->l2_count++;
    }
    uint64_t *l2 = smmu_table(l2_phys);
    uint32_t l2i = (uint32_t)((ipa >> 21) & 0x1FFu);
    uint64_t l3_phys = l2[l2i] & SMMU_ADDR_MASK;
    if (!l3_phys) {
        if (d->l3_count >= SMMU_MAX_L3_PER_DOMAIN) {
            return -1;
        }
        l3_phys = smmu_alloc_page();
        if (!l3_phys) {
            return -1;
        }
        l2[l2i] = l3_phys | 3ull;
        d->l3_count++;
    }
    uint64_t *l3 = smmu_table(l3_phys);
    uint32_t l3i = (uint32_t)((ipa >> 12) & 0x1FFu);
    /* Stage-2 page descriptor: valid page, Normal WB (MemAttr=0xF),
     * inner-shareable, AF=1, S2AP=read/write. */
    l3[l3i] = (pa & ~0xFFFull) | 0x7FFull;
    return 0;
}

static int smmu_map_region(smmu_dev_t *s, smmu_domain_t *d, uint64_t phys,
                           uint64_t size)
{
    if (!phys || !size) {
        return 0;
    }
    if (phys >= SMMU_IPA_LIMIT || size > SMMU_IPA_LIMIT - phys) {
        return -1;
    }
    uint64_t start = phys & ~0xFFFull;
    uint64_t end = (phys + size + 0xFFFull) & ~0xFFFull;
    if (end < start || end > SMMU_IPA_LIMIT) {
        return -1;
    }
    for (uint64_t pa = start; pa < end; pa += 4096u) {
        if (smmu_map_page(s, d, pa, pa) != 0) {
            return -1;
        }
    }
    return 0;
}

static void smmu_drain_events_locked(smmu_dev_t *s)
{
    if (!s->active || !s->evtq_phys) {
        return;
    }
    smmu_poll_gerror_locked(s);
    for (uint32_t guard = 0; guard < 64u; guard++) {
        uint32_t prod = smmu_rd32(s, SMMU_EVENTQ_PROD);
        if ((prod & SMMU_QUEUE_POS_MASK) ==
            (s->evt_cons & SMMU_QUEUE_POS_MASK)) {
            break;
        }
        uint32_t idx = s->evt_cons & SMMU_QUEUE_MASK;
        volatile uint64_t *ev =
            (volatile uint64_t *)(uintptr_t)(s->evtq_phys +
                                             (uint64_t)idx * 32u);
        smmu_dsb();
        uint64_t q0 = ev[0];
        uint64_t q2 = ev[2];
        ev[0] = 0;
        ev[1] = 0;
        ev[2] = 0;
        ev[3] = 0;
        s->evt_cons++;
        smmu_wr32(s, SMMU_EVENTQ_CONS, s->evt_cons & SMMU_QUEUE_POS_MASK);
        smmu_dsb();
        uint32_t type = (uint32_t)(q0 & 0xFFu);
        uint32_t sid = (uint32_t)(q0 >> 32);
        smmu_domain_t *d = smmu_domain_find(s, sid);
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

int finte_smmu_arm64_assign_window(uint32_t smmu_index, uint32_t stream_id,
                                   uint64_t phys1, uint64_t size1,
                                   uint64_t phys2, uint64_t size2)
{
    if (smmu_index >= FPLATFORM_MAX_SMMUS) {
        return -1;
    }
    smmu_dev_t *s = &g_smmus[smmu_index];
    if (!s->probed) {
        return -1;
    }
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&s->lock);
    if (!s->active && smmu_hw_init(s) != 0) {
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
        return -1;
    }
    smmu_drain_events_locked(s);
    if (stream_id >= (1u << s->sid_bits)) {
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
        return -1;
    }
    smmu_domain_t *d = smmu_domain_find(s, stream_id);
    if (d) {
        if (d->attached) {
            d->attached = 0;
            if (smmu_write_ste(s, d) != 0) {
                hal_spin_unlock(&s->lock);
                hal_irq_restore(flags);
                return -1;
            }
        }
        smmu_domain_free_tables(d);
        d->fault_addr = 0;
        d->fault_reason = 0;
        d->fault_valid = 0;
        d->in_use = 0;
    }
    d = smmu_domain_get(s, stream_id);
    if (!d) {
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
        return -1;
    }
    d->fault_addr = 0;
    d->fault_reason = 0;
    d->fault_valid = 0;
    if (smmu_map_region(s, d, phys1, size1) != 0 ||
        smmu_map_region(s, d, phys2, size2) != 0) {
        smmu_domain_free_tables(d);
        d->in_use = 0;
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
        return -1;
    }
    smmu_dsb();
    d->attached = 1;
    if (smmu_write_ste(s, d) != 0) {
        d->attached = 0;
        (void)smmu_write_ste(s, d);
        smmu_domain_free_tables(d);
        d->in_use = 0;
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
        return -1;
    }
    hal_spin_unlock(&s->lock);
    hal_irq_restore(flags);
    return 0;
}

void finte_smmu_arm64_revoke(uint32_t smmu_index, uint32_t stream_id)
{
    if (smmu_index >= FPLATFORM_MAX_SMMUS) {
        return;
    }
    smmu_dev_t *s = &g_smmus[smmu_index];
    if (!s->active) {
        return;
    }
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&s->lock);
    if (s->active) {
        smmu_drain_events_locked(s);
        smmu_domain_t *d = smmu_domain_find(s, stream_id);
        if (d) {
            d->attached = 0;
            (void)smmu_write_ste(s, d);
            smmu_domain_free_tables(d);
            d->fault_addr = 0;
            d->fault_reason = 0;
            d->fault_valid = 0;
            d->in_use = 0;
        }
    }
    hal_spin_unlock(&s->lock);
    hal_irq_restore(flags);
}

int finte_smmu_arm64_fault_status(uint32_t smmu_index, uint32_t stream_id,
                                  uint64_t *addr, uint32_t *reason)
{
    if (addr) {
        *addr = 0;
    }
    if (reason) {
        *reason = 0;
    }
    if (smmu_index >= FPLATFORM_MAX_SMMUS) {
        return -1;
    }
    smmu_dev_t *s = &g_smmus[smmu_index];
    if (!s->active) {
        return -1;
    }
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&s->lock);
    if (!s->active) {
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
        return -1;
    }
    smmu_drain_events_locked(s);
    smmu_domain_t *d = smmu_domain_find(s, stream_id);
    if (!d) {
        hal_spin_unlock(&s->lock);
        hal_irq_restore(flags);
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
    hal_spin_unlock(&s->lock);
    hal_irq_restore(flags);
    return 0;
}
