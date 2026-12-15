/* Maps the C runtime allocation entry points to the allocator selected by a SHIM_<name> define. The benchmarks link
 * the static C runtime (/MT), and defining these entry points in the executable keeps the linker from pulling the C
 * runtime's own heap functions, so every allocation in the process, including those of the C runtime itself, goes
 * to the selected allocator. This is the same set of entry points that rpmalloc's own override defines on Windows
 * (rpmalloc/malloc.c), which the rpmalloc build uses instead of this shim. */
#ifndef BENCH_ALLOC_SHIM_H
#define BENCH_ALLOC_SHIM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(SHIM_MI)

void* mi_malloc(size_t size);
void* mi_calloc(size_t count, size_t size);
void* mi_realloc(void* ptr, size_t size);
void mi_free(void* ptr);
size_t mi_usable_size(const void* ptr);
void* mi_malloc_aligned(size_t size, size_t alignment);
#define SHIM_MALLOC(size) mi_malloc(size)
#define SHIM_CALLOC(count, size) mi_calloc(count, size)
#define SHIM_REALLOC(ptr, size) mi_realloc(ptr, size)
#define SHIM_FREE(ptr) mi_free(ptr)
#define SHIM_USABLE_SIZE(ptr) mi_usable_size(ptr)
#define SHIM_ALIGNED_ALLOC(alignment, size) mi_malloc_aligned(size, alignment)
#define SHIM_ALIGNED_FREE(ptr) mi_free(ptr)

#elif defined(SHIM_JE)

void* je_malloc(size_t size);
void* je_calloc(size_t count, size_t size);
void* je_realloc(void* ptr, size_t size);
void je_free(void* ptr);
size_t je_malloc_usable_size(const void* ptr);
void* je_aligned_alloc(size_t alignment, size_t size);
#define SHIM_MALLOC(size) je_malloc(size)
#define SHIM_CALLOC(count, size) je_calloc(count, size)
#define SHIM_REALLOC(ptr, size) je_realloc(ptr, size)
#define SHIM_FREE(ptr) je_free(ptr)
#define SHIM_USABLE_SIZE(ptr) je_malloc_usable_size(ptr)
#define SHIM_ALIGNED_ALLOC(alignment, size) je_aligned_alloc(alignment, size)
#define SHIM_ALIGNED_FREE(ptr) je_free(ptr)

#elif defined(SHIM_TC)

void* tc_malloc(size_t size);
void* tc_calloc(size_t count, size_t size);
void* tc_realloc(void* ptr, size_t size);
void tc_free(void* ptr);
size_t tc_malloc_size(void* ptr);
void* tc_memalign(size_t alignment, size_t size);
#define SHIM_MALLOC(size) tc_malloc(size)
#define SHIM_CALLOC(count, size) tc_calloc(count, size)
#define SHIM_REALLOC(ptr, size) tc_realloc(ptr, size)
#define SHIM_FREE(ptr) tc_free(ptr)
#define SHIM_USABLE_SIZE(ptr) tc_malloc_size(ptr)
#define SHIM_ALIGNED_ALLOC(alignment, size) tc_memalign(alignment, size)
#define SHIM_ALIGNED_FREE(ptr) tc_free(ptr)

#elif defined(SHIM_TBB)

__declspec(dllimport) void* scalable_malloc(size_t size);
__declspec(dllimport) void* scalable_calloc(size_t count, size_t size);
__declspec(dllimport) void* scalable_realloc(void* ptr, size_t size);
__declspec(dllimport) void scalable_free(void* ptr);
__declspec(dllimport) size_t scalable_msize(void* ptr);
__declspec(dllimport) void* scalable_aligned_malloc(size_t size, size_t alignment);
__declspec(dllimport) void scalable_aligned_free(void* ptr);
#define SHIM_MALLOC(size) scalable_malloc(size)
#define SHIM_CALLOC(count, size) scalable_calloc(count, size)
#define SHIM_REALLOC(ptr, size) scalable_realloc(ptr, size)
#define SHIM_FREE(ptr) scalable_free(ptr)
#define SHIM_USABLE_SIZE(ptr) scalable_msize(ptr)
#define SHIM_ALIGNED_ALLOC(alignment, size) scalable_aligned_malloc(size, alignment)
#define SHIM_ALIGNED_FREE(ptr) scalable_aligned_free(ptr)

#else
#error Define one of SHIM_MI, SHIM_JE, SHIM_TC or SHIM_TBB
#endif

#ifdef __cplusplus
}
#endif

#endif
