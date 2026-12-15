/* alloc-test defines its get_timestamp only for GNU compilers, this is the x86-64 one for MSVC (forced include) */
#ifndef BENCH_COMPAT_ALLOC_TEST_TIMESTAMP_H
#define BENCH_COMPAT_ALLOC_TEST_TIMESTAMP_H

#include <stdint.h>
#include <intrin.h>

static inline uint64_t
get_timestamp(void) {
	return __rdtsc();
}

#endif
