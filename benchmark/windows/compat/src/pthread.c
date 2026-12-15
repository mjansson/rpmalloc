/* Minimal POSIX threads on Windows, see include/pthread.h */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <errno.h>

#include "../include/pthread.h"

struct bench_thread {
	HANDLE handle;
	void* (*start)(void*);
	void* arg;
	void* result;
	int detached;
};

static __declspec(thread) struct bench_thread* current_thread;

static struct bench_thread*
thread_alloc(void) {
	return (struct bench_thread*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct bench_thread));
}

static void
thread_release(struct bench_thread* thread) {
	if (thread->handle)
		CloseHandle(thread->handle);
	HeapFree(GetProcessHeap(), 0, thread);
}

static unsigned __stdcall
thread_entry(void* arg) {
	struct bench_thread* thread = (struct bench_thread*)arg;
	current_thread = thread;
	thread->result = thread->start(thread->arg);
	return 0;
}

int
pthread_create(pthread_t* out, const pthread_attr_t* attr, void* (*start)(void*), void* arg) {
	struct bench_thread* thread = thread_alloc();
	if (!thread)
		return EAGAIN;
	thread->start = start;
	thread->arg = arg;
	thread->detached = attr ? (attr->detach_state == PTHREAD_CREATE_DETACHED) : 0;
	unsigned stack_size = attr ? (unsigned)attr->stack_size : 0;
	thread->handle = (HANDLE)_beginthreadex(NULL, stack_size, thread_entry, thread, CREATE_SUSPENDED, NULL);
	if (!thread->handle) {
		HeapFree(GetProcessHeap(), 0, thread);
		return EAGAIN;
	}
	*out = thread;
	ResumeThread(thread->handle);
	if (thread->detached) {
		// A detached thread is never joined, its bookkeeping is left behind
		CloseHandle(thread->handle);
		thread->handle = NULL;
	}
	return 0;
}

int
pthread_join(pthread_t thread, void** result) {
	if (!thread || !thread->handle)
		return EINVAL;
	WaitForSingleObject(thread->handle, INFINITE);
	if (result)
		*result = thread->result;
	thread_release(thread);
	return 0;
}

int
pthread_detach(pthread_t thread) {
	(void)thread;
	return 0;
}

void
pthread_exit(void* result) {
	if (current_thread)
		current_thread->result = result;
	_endthreadex(0);
}

pthread_t
pthread_self(void) {
	return current_thread;
}

int
pthread_equal(pthread_t a, pthread_t b) {
	return a == b;
}

int
pthread_setconcurrency(int level) {
	(void)level;
	return 0;
}

int
pthread_getconcurrency(void) {
	return 0;
}

int
pthread_attr_init(pthread_attr_t* attr) {
	attr->detach_state = PTHREAD_CREATE_JOINABLE;
	attr->stack_size = 0;
	return 0;
}

int
pthread_attr_destroy(pthread_attr_t* attr) {
	(void)attr;
	return 0;
}

int
pthread_attr_setscope(pthread_attr_t* attr, int scope) {
	(void)attr;
	(void)scope;
	return 0;
}

int
pthread_attr_setdetachstate(pthread_attr_t* attr, int state) {
	attr->detach_state = state;
	return 0;
}

int
pthread_attr_setstacksize(pthread_attr_t* attr, size_t size) {
	attr->stack_size = size;
	return 0;
}

int
pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr) {
	(void)attr;
	InitializeSRWLock((PSRWLOCK)&mutex->srwlock);
	return 0;
}

int
pthread_mutex_destroy(pthread_mutex_t* mutex) {
	(void)mutex;
	return 0;
}

int
pthread_mutex_lock(pthread_mutex_t* mutex) {
	AcquireSRWLockExclusive((PSRWLOCK)&mutex->srwlock);
	return 0;
}

int
pthread_mutex_trylock(pthread_mutex_t* mutex) {
	return TryAcquireSRWLockExclusive((PSRWLOCK)&mutex->srwlock) ? 0 : EBUSY;
}

int
pthread_mutex_unlock(pthread_mutex_t* mutex) {
	ReleaseSRWLockExclusive((PSRWLOCK)&mutex->srwlock);
	return 0;
}

int
pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr) {
	(void)attr;
	InitializeConditionVariable((PCONDITION_VARIABLE)&cond->condvar);
	return 0;
}

int
pthread_cond_destroy(pthread_cond_t* cond) {
	(void)cond;
	return 0;
}

int
pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
	SleepConditionVariableSRW((PCONDITION_VARIABLE)&cond->condvar, (PSRWLOCK)&mutex->srwlock, INFINITE, 0);
	return 0;
}

int
pthread_cond_signal(pthread_cond_t* cond) {
	WakeConditionVariable((PCONDITION_VARIABLE)&cond->condvar);
	return 0;
}

int
pthread_cond_broadcast(pthread_cond_t* cond) {
	WakeAllConditionVariable((PCONDITION_VARIABLE)&cond->condvar);
	return 0;
}
