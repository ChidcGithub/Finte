/* AMD PCnet-PCI (Am79C970A) polled Ethernet driver.
 *
 * The PCnet has an I/O BAR and uses 16-byte descriptor rings in guest RAM.
 * Both the rings and the initialization block are identity-mapped kernel
 * memory, so their virtual addresses are also their physical addresses. */
#include "finte/net.h"
#include "finte/hal.h"

#define PCNET_VENDOR 0x1022u
#define PCNET_DEVICE 0x2000u

#define PCNET_RAP 0x12
#define PCNET_RDP 0x10
#define PCNET_BDP 0x16
#define PCNET_RESET 0x14

#define CSR0 0
#define CSR0_INIT 0x0001u
#define CSR0_START 0x0002u
#define CSR0_STOP 0x0004u
#define CSR0_TXPOLL 0x0008u
#define CSR0_IDON 0x0100u

#define RX_COUNT 16u
#define TX_COUNT 8u
#define PCNET_BUF 2048u

typedef struct pcnet_desc {
    uint32_t base;
    uint16_t length;
    uint16_t status;
    uint32_t misc;
    uint32_t reserved;
} pcnet_desc_t;

typedef struct __attribute__((packed)) pcnet_init {
    uint16_t mode;
    uint16_t tlen_rlen;
    uint8_t mac[6];
    uint16_t reserved;
    uint32_t filter[2];
    uint32_t rx_ring;
    uint32_t tx_ring;
} pcnet_init_t;

static inline void outw(uint16_t port, uint16_t v)
{
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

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

static uint16_t g_io;
static int g_up;
static uint32_t g_rx_at;
static uint32_t g_tx_at;
static pcnet_desc_t g_rx[RX_COUNT] __attribute__((aligned(16)));
static pcnet_desc_t g_tx[TX_COUNT] __attribute__((aligned(16)));
static uint8_t g_rx_buf[RX_COUNT][PCNET_BUF] __attribute__((aligned(16)));
static uint8_t g_tx_buf[TX_COUNT][PCNET_BUF] __attribute__((aligned(16)));
static pcnet_init_t g_init __attribute__((aligned(16)));

static uint16_t csr_read(uint16_t reg)
{
    outw(g_io + PCNET_RAP, reg);
    return inw(g_io + PCNET_RDP);
}

static void csr_write(uint16_t reg, uint16_t value)
{
    outw(g_io + PCNET_RAP, reg);
    outw(g_io + PCNET_RDP, value);
}

static void bcr_write(uint16_t reg, uint16_t value)
{
    outw(g_io + PCNET_RAP, reg);
    outw(g_io + PCNET_BDP, value);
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

static int pcnet_io_reset(void)
{
    (void)inw(g_io + PCNET_RESET);
    for (int i = 0; i < 100000; i++) {
        if (csr_read(CSR0) & CSR0_STOP) {
            return 0;
        }
    }
    return -1;
}

static int pcnet_start(void)
{
    if (pcnet_io_reset() != 0) {
        return -1;
    }
    csr_write(CSR0, CSR0_STOP);
    bcr_write(20, 2); /* 32-bit shared-memory mode */

    finte_memset(&g_init, 0, sizeof(g_init));
    g_init.mode = 0;
    g_init.tlen_rlen = (uint16_t)((3u << 12) | (4u << 4));
    uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    uint16_t m0 = csr_read(12);
    uint16_t m1 = csr_read(13);
    uint16_t m2 = csr_read(14);
    if ((m0 | m1 | m2) != 0 && (m0 & 1u) == 0) {
        mac[0] = (uint8_t)m0;
        mac[1] = (uint8_t)(m0 >> 8);
        mac[2] = (uint8_t)m1;
        mac[3] = (uint8_t)(m1 >> 8);
        mac[4] = (uint8_t)m2;
        mac[5] = (uint8_t)(m2 >> 8);
    }
    finte_memcpy(g_init.mac, mac, 6);
    g_init.filter[0] = 0;
    g_init.filter[1] = 0;
    g_init.rx_ring = (uint32_t)(uintptr_t)&g_rx[0];
    g_init.tx_ring = (uint32_t)(uintptr_t)&g_tx[0];

    for (uint32_t i = 0; i < RX_COUNT; i++) {
        g_rx[i].base = (uint32_t)(uintptr_t)&g_rx_buf[i][0];
        g_rx[i].length = (uint16_t)(-PCNET_BUF);
        g_rx[i].status = 0x8000u;
        g_rx[i].misc = 0;
        g_rx[i].reserved = 0;
    }
    for (uint32_t i = 0; i < TX_COUNT; i++) {
        g_tx[i].base = (uint32_t)(uintptr_t)&g_tx_buf[i][0];
        g_tx[i].length = 0;
        g_tx[i].status = 0;
        g_tx[i].misc = 0;
        g_tx[i].reserved = 0;
    }

    csr_write(1, (uint16_t)((uintptr_t)&g_init & 0xFFFF));
    csr_write(2, (uint16_t)(((uintptr_t)&g_init >> 16) & 0xFFFF));
    csr_write(4, 0x0915); /* auto transmit padding */
    csr_write(CSR0, CSR0_INIT);
    for (int i = 0; i < 100000; i++) {
        if (csr_read(CSR0) & CSR0_IDON) {
            break;
        }
    }
    csr_write(CSR0, CSR0_START);
    g_up = 1;
    g_rx_at = 0;
    g_tx_at = 0;
    return 0;
}

static int pcnet_send(const void *frame, size_t len)
{
    if (!g_up || len == 0 || len > PCNET_BUF) {
        return -1;
    }
    uint32_t tries = 0;
    volatile uint16_t *ready = &g_tx[g_tx_at].status;
    while ((*ready & 0x8000u) != 0) {
        if (++tries > 1000000u) {
            return -1;
        }
    }
    uint32_t slot = g_tx_at;
    finte_memcpy(g_tx_buf[slot], frame, len);
    g_tx[slot].length = (uint16_t)(-(int)len);
    g_tx[slot].misc = 0;
    __asm__ volatile("mfence" ::: "memory");
    g_tx[slot].status = 0x8300u;
    csr_write(CSR0, CSR0_START | CSR0_TXPOLL);
    volatile uint16_t *status = &g_tx[slot].status;
    for (uint32_t i = 0; i < 1000000u; i++) {
        if ((*status & 0x8000u) == 0) {
            g_tx_at = (slot + 1) % TX_COUNT;
            return (*status & 0x4000u) ? -1 : 0;
        }
        __asm__ volatile("pause" ::: "memory");
    }
    return -1;
}

static int pcnet_recv(void *frame, size_t max)
{
    if (!g_up) {
        return 0;
    }
    for (uint32_t n = 0; n < RX_COUNT; n++) {
        pcnet_desc_t *d = &g_rx[g_rx_at];
        volatile uint16_t *st = &d->status;
        if ((*st & 0x8000u) != 0) {
            break;
        }
        uint16_t status = *st;
        uint32_t len = d->misc;
        if ((status >> 8) == 0x03u && len > 0 && len <= max &&
            len <= PCNET_BUF) {
            finte_memcpy(frame, g_rx_buf[g_rx_at], len);
            d->length = (uint16_t)(-PCNET_BUF);
            d->misc = 0;
            __asm__ volatile("mfence" ::: "memory");
            d->status = 0x8000u;
            g_rx_at = (g_rx_at + 1) % RX_COUNT;
            return (int)len;
        }
        d->length = (uint16_t)(-PCNET_BUF);
        d->misc = 0;
        __asm__ volatile("mfence" ::: "memory");
        d->status = 0x8000u;
        g_rx_at = (g_rx_at + 1) % RX_COUNT;
    }
    return 0;
}

int fnet_hw_init(fnet_hw_t *hw)
{
    if (!hw) {
        return -1;
    }
    for (uint32_t bus = 0; bus < 256; bus++) {
        for (uint32_t dev = 0; dev < 32; dev++) {
            for (uint32_t fn = 0; fn < 8; fn++) {
                uint32_t id = pci_read32((uint8_t)bus, (uint8_t)dev,
                                         (uint8_t)fn, 0);
                if ((id & 0xFFFFu) == 0xFFFFu) {
                    continue;
                }
                if ((id & 0xFFFFu) != PCNET_VENDOR ||
                    (id >> 16) != PCNET_DEVICE) {
                    continue;
                }
                uint32_t bar = pci_read32((uint8_t)bus, (uint8_t)dev,
                                          (uint8_t)fn, 0x10);
                if ((bar & 1u) == 0) {
                    continue; /* this driver needs the I/O BAR */
                }
                uint32_t cmd = pci_read32((uint8_t)bus, (uint8_t)dev,
                                          (uint8_t)fn, 0x04);
                cmd |= 0x5u; /* I/O space + bus master */
                pci_write32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x04,
                            cmd);
                g_io = (uint16_t)(bar & ~3u);
                if (pcnet_start() != 0) {
                    return -1;
                }
                finte_memcpy(hw->mac, g_init.mac, 6);
                hw->send = pcnet_send;
                hw->recv = pcnet_recv;
                return 0;
            }
        }
    }
    return -1;
}
