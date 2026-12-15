/* Platform GIC IRQ registration used by kernel-resident arm64 drivers. */
#ifndef FINTE_PLATFORM_ARM64_GIC_H
#define FINTE_PLATFORM_ARM64_GIC_H

#include <stdint.h>

typedef void (*gic_irq_handler_t)(void *arg);

/* Route and enable one wired SPI (edge-triggered) to a handler. Returns 0 on
 * success, -1 when the GIC is unavailable, the INTID is not an SPI or the
 * handler table is full. */
int gic_irq_register(uint32_t intid, gic_irq_handler_t handler, void *arg);

/* Internal IRQ dispatch helper used by the arm64 exception handler. */
int gic_dispatch_irq(uint32_t intid);

#endif /* FINTE_PLATFORM_ARM64_GIC_H */
