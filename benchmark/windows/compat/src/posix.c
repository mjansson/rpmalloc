/* Minimal POSIX functions for building the mimalloc-bench benchmarks on Windows */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <string.h>

#include "../include/unistd.h"
#include "../include/sched.h"
#include "../include/sys/time.h"
#include "../include/sys/resource.h"
#include "../include/sys/times.h"
#include "../include/signal.h"

long
sysconf(int name) {
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	switch (name) {
		case _SC_PAGESIZE:
			return (long)info.dwPageSize;
		case _SC_NPROCESSORS_CONF:
		case _SC_NPROCESSORS_ONLN:
			return (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
	}
	return -1;
}

int
usleep(unsigned int usec) {
	Sleep(usec ? (usec + 999) / 1000 : 0);
	return 0;
}

unsigned int
sleep(unsigned int seconds) {
	Sleep(seconds * 1000);
	return 0;
}

int
sched_yield(void) {
	SwitchToThread();
	return 0;
}

int
gettimeofday(struct timeval* tv, void* tz) {
	(void)tz;
	FILETIME ft;
	GetSystemTimePreciseAsFileTime(&ft);
	// 100 ns intervals since 1601-01-01 to microseconds since 1970-01-01
	unsigned long long usec = ((((unsigned long long)ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10ULL;
	usec -= 11644473600000000ULL;
	tv->tv_sec = (long)(usec / 1000000ULL);
	tv->tv_usec = (long)(usec % 1000000ULL);
	return 0;
}

static void
filetime_to_timeval(const FILETIME* ft, struct timeval* tv) {
	unsigned long long usec = ((((unsigned long long)ft->dwHighDateTime) << 32) | ft->dwLowDateTime) / 10ULL;
	tv->tv_sec = (long)(usec / 1000000ULL);
	tv->tv_usec = (long)(usec % 1000000ULL);
}

int
getrusage(int who, struct rusage* usage) {
	(void)who;
	FILETIME creation, exit, kernel, user;
	PROCESS_MEMORY_COUNTERS counters;
	memset(usage, 0, sizeof(*usage));
	if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
		filetime_to_timeval(&user, &usage->ru_utime);
		filetime_to_timeval(&kernel, &usage->ru_stime);
	}
	if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
		usage->ru_maxrss = (long)(counters.PeakWorkingSetSize / 1024);
		usage->ru_minflt = (long)counters.PageFaultCount;
	}
	return 0;
}

static clock_t
filetime_to_clock(const FILETIME* ft) {
	unsigned long long ticks = ((((unsigned long long)ft->dwHighDateTime) << 32) | ft->dwLowDateTime);
	return (clock_t)(ticks / (10000000ULL / CLOCKS_PER_SEC));
}

clock_t
times(struct tms* buffer) {
	FILETIME creation, exit, kernel, user;
	memset(buffer, 0, sizeof(*buffer));
	if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
		buffer->tms_utime = filetime_to_clock(&user);
		buffer->tms_stime = filetime_to_clock(&kernel);
	}
	return clock();
}

static void (*alarm_handler)(int);

int
sigaction(int signum, const struct sigaction* act, struct sigaction* oldact) {
	if (signum != SIGALRM)
		return -1;
	if (oldact) {
		memset(oldact, 0, sizeof(*oldact));
		oldact->sa_handler = alarm_handler;
	}
	if (act)
		alarm_handler = act->sa_handler;
	return 0;
}

int
sigemptyset(sigset_t* set) {
	*set = 0;
	return 0;
}

static DWORD WINAPI
alarm_thread(LPVOID arg) {
	Sleep((DWORD)(UINT_PTR)arg);
	if (alarm_handler)
		alarm_handler(SIGALRM);
	return 0;
}

unsigned int
alarm(unsigned int seconds) {
	if (seconds) {
		HANDLE thread = CreateThread(NULL, 64 * 1024, alarm_thread, (LPVOID)(UINT_PTR)(seconds * 1000), 0, NULL);
		if (thread)
			CloseHandle(thread);
	}
	return 0;
}
