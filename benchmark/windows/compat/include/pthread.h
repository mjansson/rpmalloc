/* Minimal POSIX threads for building the mimalloc-bench benchmarks on Windows.
 *
 * Covers only what the benchmarks use. Threads are created with _beginthreadex,
 * mutexes are SRW locks and condition variables are Windows condition variables.
 * The thread bookkeeping is allocated from the process heap with HeapAlloc, so
 * creating a thread does not call into the allocator being measured.
 */
#ifndef BENCH_COMPAT_PTHREAD_H
#define BENCH_COMPAT_PTHREAD_H

#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bench_thread* pthread_t;
typedef struct {
	int detach_state;
	size_t stack_size;
} pthread_attr_t;
typedef struct {
	void* srwlock;
} pthread_mutex_t;
typedef struct {
	void* condvar;
} pthread_cond_t;
typedef int pthread_mutexattr_t;
typedef int pthread_condattr_t;

#define PTHREAD_MUTEX_INITIALIZER {0}
#define PTHREAD_COND_INITIALIZER {0}
#define PTHREAD_SCOPE_SYSTEM 0
#define PTHREAD_SCOPE_PROCESS 1
#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1

int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg);
int pthread_join(pthread_t thread, void** result);
int pthread_detach(pthread_t thread);
void pthread_exit(void* result);
pthread_t pthread_self(void);
int pthread_equal(pthread_t a, pthread_t b);
int pthread_setconcurrency(int level);
int pthread_getconcurrency(void);

int pthread_attr_init(pthread_attr_t* attr);
int pthread_attr_destroy(pthread_attr_t* attr);
int pthread_attr_setscope(pthread_attr_t* attr, int scope);
int pthread_attr_setdetachstate(pthread_attr_t* attr, int state);
int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size);

int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr);
int pthread_mutex_destroy(pthread_mutex_t* mutex);
int pthread_mutex_lock(pthread_mutex_t* mutex);
int pthread_mutex_trylock(pthread_mutex_t* mutex);
int pthread_mutex_unlock(pthread_mutex_t* mutex);

int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr);
int pthread_cond_destroy(pthread_cond_t* cond);
int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex);
int pthread_cond_signal(pthread_cond_t* cond);
int pthread_cond_broadcast(pthread_cond_t* cond);

#ifdef __cplusplus
}

// The Hoard benchmarks declare their thread function as returning void on Windows
inline int
pthread_create(pthread_t* thread, const pthread_attr_t* attr, void (*start)(void*), void* arg) {
	return pthread_create(thread, attr, reinterpret_cast<void* (*)(void*)>(start), arg);
}
#endif

#endif
