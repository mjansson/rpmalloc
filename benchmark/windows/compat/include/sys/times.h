/* Minimal sys/times.h for building the mimalloc-bench benchmarks on Windows */
#ifndef BENCH_COMPAT_SYS_TIMES_H
#define BENCH_COMPAT_SYS_TIMES_H

#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

// Times in clock ticks of CLOCKS_PER_SEC
struct tms {
	clock_t tms_utime;
	clock_t tms_stime;
	clock_t tms_cutime;
	clock_t tms_cstime;
};

clock_t times(struct tms* buffer);

#ifdef __cplusplus
}
#endif

#endif
