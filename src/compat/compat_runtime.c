/* Compatibility runtime policy queries shared by core and tests. */
#include "finte/compat_runtime.h"

unsigned finte_compat_arch_caps(void)
{
#if defined(FINTE_ARCH_X86_64)
    return FINTE_COMPAT_CAP_PERSONA | FINTE_COMPAT_CAP_LINUX_ELF |
           FINTE_COMPAT_CAP_AOUT32 | FINTE_COMPAT_CAP_LINUX_32BIT;
#else
    /* The capability persona translator is arch-neutral (host demo only on
     * arm64); ring-3 Linux ELF/a.out/32-bit compatibility is x86_64-only. */
    return FINTE_COMPAT_CAP_PERSONA;
#endif
}

int finte_compat_persona_supported(void)
{
    return (finte_compat_arch_caps() & FINTE_COMPAT_CAP_PERSONA) != 0;
}

int finte_compat_linux_ring3_supported(void)
{
    return (finte_compat_arch_caps() & FINTE_COMPAT_CAP_LINUX_ELF) != 0;
}

int finte_compat_linux_aout_supported(void)
{
    return (finte_compat_arch_caps() & FINTE_COMPAT_CAP_AOUT32) != 0;
}

const char *finte_compat_arch_name(void)
{
    return FINTE_ARCH_NAME;
}
