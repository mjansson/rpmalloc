/* Minimal sys/time.h for building the mimalloc-bench benchmarks on Windows */
#ifndef BENCH_COMPAT_SYS_TIME_H
#define BENCH_COMPAT_SYS_TIME_H

#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

// winsock.h, included by a full windows.h, declares the same struct timeval
#if !defined(_WINSOCKAPI_) && !defined(_WINSOCK2API_)
struct timeval {
	long tv_sec;
	long tv_usec;
};
#endif

struct timezone {
	int tz_minuteswest;
	int tz_dsttime;
};

int gettimeofday(struct timeval* tv, void* tz);

#ifdef __cplusplus
}
#endif

#endif
