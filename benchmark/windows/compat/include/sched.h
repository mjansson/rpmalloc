/* Minimal sched.h for building the mimalloc-bench benchmarks on Windows */
#ifndef BENCH_COMPAT_SCHED_H
#define BENCH_COMPAT_SCHED_H

#ifdef __cplusplus
extern "C" {
#endif

int sched_yield(void);

#ifdef __cplusplus
}
#endif

#endif
