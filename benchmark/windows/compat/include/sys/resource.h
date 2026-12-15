/* Minimal sys/resource.h for building the mimalloc-bench benchmarks on Windows */
#ifndef BENCH_COMPAT_SYS_RESOURCE_H
#define BENCH_COMPAT_SYS_RESOURCE_H

#include <sys/time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RUSAGE_SELF 0

struct rusage {
	struct timeval ru_utime;
	struct timeval ru_stime;
	long ru_maxrss;  // peak working set in KiB
	long ru_minflt;  // page faults
	long ru_majflt;
};

int getrusage(int who, struct rusage* usage);

#ifdef __cplusplus
}
#endif

#endif
