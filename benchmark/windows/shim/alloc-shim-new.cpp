/* C++ operators new and delete for the allocator selected in alloc-shim.h, the same set rpmalloc/rpnew.h defines */

#include <new>

#include "alloc-shim.h"

void operator delete(void* p) noexcept { SHIM_FREE(p); }
void operator delete[](void* p) noexcept { SHIM_FREE(p); }
void* operator new(std::size_t size) noexcept(false) { return SHIM_MALLOC(size); }
void* operator new[](std::size_t size) noexcept(false) { return SHIM_MALLOC(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return SHIM_MALLOC(size); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return SHIM_MALLOC(size); }
void operator delete(void* p, std::size_t) noexcept { SHIM_FREE(p); }
void operator delete[](void* p, std::size_t) noexcept { SHIM_FREE(p); }
void operator delete(void* p, std::align_val_t) noexcept { SHIM_ALIGNED_FREE(p); }
void operator delete[](void* p, std::align_val_t) noexcept { SHIM_ALIGNED_FREE(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { SHIM_ALIGNED_FREE(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { SHIM_ALIGNED_FREE(p); }
void* operator new(std::size_t size, std::align_val_t align) noexcept(false) {
	return SHIM_ALIGNED_ALLOC(static_cast<std::size_t>(align), size);
}
void* operator new[](std::size_t size, std::align_val_t align) noexcept(false) {
	return SHIM_ALIGNED_ALLOC(static_cast<std::size_t>(align), size);
}
void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
	return SHIM_ALIGNED_ALLOC(static_cast<std::size_t>(align), size);
}
void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
	return SHIM_ALIGNED_ALLOC(static_cast<std::size_t>(align), size);
}
