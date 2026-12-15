/* Lightweight spinlock dependency checker.
 *
 * Every platform hal_spin_lock()/hal_spin_unlock() reports to this module.
 * It records lock acquisition stacks per CPU, builds a global lock-order
 * graph and flags recursive acquisition, unlock-order mismatches and
 * lock-order cycles. Violations never alter lock behaviour; they are counted
 * for diagnostics and test gates. */
#ifndef FINTE_LOCKDEP_H
#define FINTE_LOCKDEP_H

#include "finte/base.h"

void finte_lockdep_acquire(const volatile void *lock);
void finte_lockdep_release(const volatile void *lock);
uint32_t finte_lockdep_violations(void);
uint64_t finte_lockdep_acquisitions(void);
uint32_t finte_lockdep_locks(void);
void finte_lockdep_release_all(void);
uint32_t finte_lockdep_depth(void);
void finte_lockdep_last_bad(const volatile void **from,
                            const volatile void **to);
/* Exercise synthetic A->B/B->A cycle detection on private dummy lock keys.
 * Returns 1 when detection worked and leaves no violation count behind. */
int finte_lockdep_self_test(void);

#endif /* FINTE_LOCKDEP_H */
