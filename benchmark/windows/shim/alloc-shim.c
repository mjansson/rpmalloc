/* C runtime allocation entry points for the allocator selected in alloc-shim.h */

#include "alloc-shim.h"

void* malloc(size_t size) { return SHIM_MALLOC(size); }
void* calloc(size_t count, size_t size) { return SHIM_CALLOC(count, size); }
void* realloc(void* ptr, size_t size) { return SHIM_REALLOC(ptr, size); }
void free(void* ptr) { SHIM_FREE(ptr); }
size_t _msize(void* ptr) { return SHIM_USABLE_SIZE(ptr); }

// The internal entry points the C runtime calls for its own allocations
void* _malloc_base(size_t size) { return SHIM_MALLOC(size); }
void* _calloc_base(size_t count, size_t size) { return SHIM_CALLOC(count, size); }
void* _realloc_base(void* ptr, size_t size) { return SHIM_REALLOC(ptr, size); }
void _free_base(void* ptr) { SHIM_FREE(ptr); }
size_t _msize_base(void* ptr) { return SHIM_USABLE_SIZE(ptr); }

// The aligned allocation entry points rpmalloc's override also defines, rptest allocates with memalign
void* memalign(size_t alignment, size_t size) { return SHIM_ALIGNED_ALLOC(alignment, size); }
void* aligned_alloc(size_t alignment, size_t size) { return SHIM_ALIGNED_ALLOC(alignment, size); }
int posix_memalign(void** ptr, size_t alignment, size_t size) {
	*ptr = SHIM_ALIGNED_ALLOC(alignment, size);
	return *ptr ? 0 : 12;  // ENOMEM
}
