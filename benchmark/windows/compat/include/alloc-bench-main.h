/* The Windows build of mstress includes this header from its author's own harness. It maps the allocation calls to
 * the standard library ones, as its non-Windows build does, so the allocator linked into the process is measured. */
#ifndef BENCH_COMPAT_ALLOC_BENCH_MAIN_H
#define BENCH_COMPAT_ALLOC_BENCH_MAIN_H

#include <stdlib.h>

#define CUSTOM_MALLOC(n) malloc(n)
#define CUSTOM_FREE(p) free(p)
#define CUSTOM_REALLOC(p, n) realloc(p, n)
static void bench_start_program(void) {}
static void bench_end_program(void) {}
static void bench_start_thread(void) {}
static void bench_end_thread(void) {}

#endif
