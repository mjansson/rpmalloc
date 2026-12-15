/* signal.h with SIGALRM and sigaction for building the mimalloc-bench benchmarks on Windows. Only the alarm signal
 * is supported: alarm() calls the SIGALRM handler from a timer thread. */
#ifndef BENCH_COMPAT_SIGNAL_H
#define BENCH_COMPAT_SIGNAL_H

#include_next <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIGALRM 14

typedef int sigset_t;

struct sigaction {
	void (*sa_handler)(int);
	sigset_t sa_mask;
	int sa_flags;
};

int sigaction(int signum, const struct sigaction* act, struct sigaction* oldact);
int sigemptyset(sigset_t* set);

#ifdef __cplusplus
}
#endif

#endif
