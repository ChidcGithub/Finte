/* Deterministic multi-Flow SMP stress workload (channels, arenas, caps, PMM). */
#ifndef FINTE_STRESS_H
#define FINTE_STRESS_H

#include "finte/base.h"

#define FINTE_SMP_STRESS_SUSTAINED_ROUNDS 64u

typedef struct fsmp_stress_result {
    uint32_t flows;
    uint32_t workers;
    uint32_t roundtrips;
    uint32_t messages;
    uint32_t allocs;
    uint32_t caps;
    uint32_t pages;
    uint32_t cpus;
    uint32_t errors;
    uint32_t lockdep_violations;
} fsmp_stress_result_t;

int finte_smp_stress_run(fsmp_stress_result_t *out);
/* Repeat the full 4-Flow/8-Thread stage across freshly reset core state. */
int finte_smp_stress_run_sustained(uint32_t rounds,
                                   fsmp_stress_result_t *out);

#endif /* FINTE_STRESS_H */
