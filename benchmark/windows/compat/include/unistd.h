/* Minimal unistd.h for building the mimalloc-bench benchmarks on Windows */
#ifndef BENCH_COMPAT_UNISTD_H
#define BENCH_COMPAT_UNISTD_H

#include <stddef.h>
#include <stdlib.h>
#include <process.h>

#ifdef __cplusplus
extern "C" {
#endif

#define _SC_PAGESIZE 30
#define _SC_PAGE_SIZE _SC_PAGESIZE
#define _SC_NPROCESSORS_CONF 83
#define _SC_NPROCESSORS_ONLN 84

long sysconf(int name);
int usleep(unsigned int usec);
unsigned int sleep(unsigned int seconds);
unsigned int alarm(unsigned int seconds);

extern char* optarg;
extern int optind, opterr, optopt;
int getopt(int argc, char* const argv[], const char* optstring);

#ifdef __cplusplus
}
#endif

#endif
