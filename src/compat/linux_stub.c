/* Non-x86_64 compatibility stubs.
 *
 * Ring-3 Linux ELF/a.out syscall execution is explicitly unsupported on
 * arm64 (and other non-x86_64 builds). Keeping tiny stubs here means the
 * architecture port links cleanly and any accidental syscall entry fails
 * closed with Linux ENOSYS instead of falling through to native dispatch. */
#include "finte/finte.h"
#include "finte/process.h"
#include "finte/compat_runtime.h"

#if defined(FINTE_ARCH_X86_64)
#error "linux_stub.c must not be compiled for x86_64"
#endif

uint64_t finte_linux_proc_syscall(fproc_t *p, uint64_t nr,
                                  const uint64_t args[6], void *frame)
{
    (void)p;
    (void)nr;
    (void)args;
    (void)frame;
    return (uint64_t)-(int64_t)38; /* Linux ENOSYS */
}

int64_t finte_linux32_proc_syscall(fproc_t *p, uint32_t nr,
                                   const uint32_t args[6], void *frame)
{
    (void)p;
    (void)nr;
    (void)args;
    (void)frame;
    return -(int64_t)38; /* Linux ENOSYS */
}

int finte_proc_linux32_uselib(fproc_t *p, const char *path)
{
    (void)p;
    (void)path;
    return FINTE_ERR_NOSYS;
}

void finte_linux_futex_wake_addr(fproc_t *p, uint64_t uaddr)
{
    (void)p;
    (void)uaddr;
}

void finte_linux_futex_reap_thread(fthread_t *t)
{
    (void)t;
}
