/* Compatibility runtime boundary (T5.2).
 *
 * The Linux surfaces are optional compatibility modules, not part of the
 * native Finte ABI. This header is the small policy/query surface shared by
 * the core, architectures and tests:
 *   - capability persona translator: arch-neutral, explicit cap-based;
 *   - ring-3 Linux ELF/32-bit syscall runtime: x86_64 only;
 *   - Linux 1.0 i386 a.out: x86_64 only and RWX-confined to its own space.
 */
#ifndef FINTE_COMPAT_RUNTIME_H
#define FINTE_COMPAT_RUNTIME_H

#include "finte/arch.h"

#define FINTE_COMPAT_CAP_PERSONA        (1u << 0)
#define FINTE_COMPAT_CAP_LINUX_ELF      (1u << 1)
#define FINTE_COMPAT_CAP_AOUT32         (1u << 2)
#define FINTE_COMPAT_CAP_LINUX_32BIT    (1u << 3)

/* Capabilities compiled into this architecture port. */
unsigned finte_compat_arch_caps(void);
int finte_compat_persona_supported(void);
int finte_compat_linux_ring3_supported(void);
int finte_compat_linux_aout_supported(void);
const char *finte_compat_arch_name(void);

#endif /* FINTE_COMPAT_RUNTIME_H */
