/* SPDX-FileCopyrightText: 2017 Mattias Jansson
 * SPDX-License-Identifier: Unlicense OR MIT
 */

#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifdef _MSC_VER
#if !defined(__clang__)
#pragma warning(disable : 5105)
#endif
#endif
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wnonportable-system-include-path"
#if __has_warning("-Wunsafe-buffer-usage")
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#endif
#if __has_warning("-Wimplicit-void-ptr-cast")
#pragma clang diagnostic ignored "-Wimplicit-void-ptr-cast"
#endif
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-result"
#endif

#include <rpmalloc.h>
#include <thread.h>
#include <test.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <stdatomic.h>

#ifndef _MSC_VER
#include <unistd.h>
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/utsname.h>
#include <sched.h>
#endif
#include <pthread.h>
#endif

// Set to 1 for the test binary built against the rpmalloc library with ENABLE_OVERRIDE=1 (runs the
// standard library override tests). The override-incompatible tests (unmap_on_finalize, which is a
// no-op under the override) instead run in a separate binary built with ENABLE_OVERRIDE=0.
#ifndef RPMALLOC_TEST_OVERRIDE
#define RPMALLOC_TEST_OVERRIDE 0
#endif

#define pointer_offset(ptr, ofs) (void*)((char*)(ptr) + (ptrdiff_t)(ofs))
#define pointer_diff(first, second) (ptrdiff_t)((const char*)(first) - (const char*)(second))

static size_t hardware_threads;

// Test load scaling, controllable via environment so the suite can run on constrained
// runners (e.g. Android emulators / iOS simulators) without overwhelming them:
//   RPMALLOC_TEST_THREADS  caps the worker thread count used by the threaded tests
//   RPMALLOC_TEST_SCALE    scales per-thread loops/passes, as a percentage (1-100)
static unsigned int test_loop_scale = 100;

static unsigned int
test_scale(unsigned int value) {
	unsigned int scaled = (unsigned int)(((uint64_t)value * (uint64_t)test_loop_scale) / 100u);
	return scaled ? scaled : 1u;
}
static int test_failed;

static void
test_initialize(void);

int
test_stack_moved(int first);

//! Check if the stack of the caller is at another depth than at the first call
#if defined(_MSC_VER) && !defined(__clang__)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int
test_stack_moved(int first) {
	static uintptr_t frame;
#if defined(_MSC_VER) && !defined(__clang__)
	volatile char local = 0;
	uintptr_t current = (uintptr_t)&local;
#else
	uintptr_t current = (uintptr_t)__builtin_frame_address(0);
#endif
	if (first)
		frame = current;
	return (current != frame);
}

int
test_fail_cb(const char* reason, const char* file, int line) {
	fprintf(stderr, "FAIL: %s @ %s:%d\n", reason, file, line);
	fflush(stderr);
	test_failed = 1;
	return -1;
}

static void
defer_free_thread(void* arg) {
	rpfree(arg);
}

static int
test_alloc(void) {
	unsigned int iloop = 0;
	unsigned int ipass = 0;
	unsigned int icheck = 0;
	unsigned int id = 0;
	void* addr[18142];
	char data[40000];
	unsigned int datasize[7] = {473, 39, 195, 24, 73, 376, 245};

	rpmalloc_initialize(0);

	void* zero_alloc = rpmalloc(0);
	size_t small_granularity = rpmalloc_usable_size(zero_alloc);
	if (small_granularity != 16)
		return test_fail("Unexpected block granularity");
	rpfree(zero_alloc);

	for (id = 0; id < 30000; ++id)
		data[id] = (char)(id % 139 + id % 17);

	// Verify that blocks are aligned to small granularity
	void* testptr = rpmalloc(small_granularity);
	if (rpmalloc_usable_size(testptr) != small_granularity)
		return test_fail("Bad base alloc usable size");
	rpfree(testptr);
	testptr = rpmalloc(small_granularity + 1);
	if (rpmalloc_usable_size(testptr) != (small_granularity * 2))
		return test_fail("Bad base alloc usable size");
	rpfree(testptr);
	testptr = rpmalloc(small_granularity * 2);
	if (rpmalloc_usable_size(testptr) != (small_granularity * 2))
		return test_fail("Bad base alloc usable size");
	rpfree(testptr);
	testptr = rpmalloc(128);
	if (rpmalloc_usable_size(testptr) != 128)
		return test_fail("Bad base alloc usable size");
	rpfree(testptr);
	testptr = rpmalloc(129);
	if (rpmalloc_usable_size(testptr) < (128 + small_granularity))
		return test_fail("Bad base alloc usable size");
	rpfree(testptr);
	for (iloop = 128; iloop <= 128 * 1024; ++iloop) {
		testptr = rpmalloc(iloop);
		size_t usable_size = rpmalloc_usable_size(testptr);
		double overhead = (double)usable_size / (double)iloop;
		if (overhead > 1.255) {
			printf("For %u got %zu - overhead %.2f\n", iloop, usable_size, (overhead - 1.0) * 100.0);
			return test_fail("Bad base alloc usable size");
		}
		rpfree(testptr);
	}

	// Reallocation tests
	for (iloop = 1; iloop < 24; ++iloop) {
		size_t size = 37 * iloop;
		testptr = rpmalloc(size);
		*((uintptr_t*)testptr) = 0x12345678;
		if (rpmalloc_usable_size(testptr) < size)
			return test_fail("Bad usable size (alloc)");
		testptr = rprealloc(testptr, size + 16);
		if (rpmalloc_usable_size(testptr) < (size + 16))
			return test_fail("Bad usable size (realloc)");
		if (*((uintptr_t*)testptr) != 0x12345678)
			return test_fail("Data not preserved on realloc");
		rpfree(testptr);

		testptr = rpaligned_alloc(128, size);
		*((uintptr_t*)testptr) = 0x12345678;
		if (rpmalloc_usable_size(testptr) < size)
			return test_fail("Bad usable size (aligned alloc)");
		testptr = rpaligned_realloc(testptr, 128, size + 32, 0, 0);
		if (rpmalloc_usable_size(testptr) < (size + 32))
			return test_fail("Bad usable size (aligned realloc)");
		if (*((uintptr_t*)testptr) != 0x12345678)
			return test_fail("Data not preserved on realloc");
		if (rpaligned_realloc(testptr, 128, size * 1024 * 4, 0, RPMALLOC_GROW_OR_FAIL))
			return test_fail("Realloc with grow-or-fail did not fail as expected");
		void* unaligned = rprealloc(testptr, size);
		if (unaligned != testptr) {
			ptrdiff_t diff = pointer_diff(testptr, unaligned);
			if (diff < 0)
				return test_fail("Bad realloc behaviour");
			if (diff >= 128)
				return test_fail("Bad realloc behaviour");
		}
		rpfree(testptr);
	}

	static size_t alignment[6] = {0, 32, 64, 128, 256, 1024};
	for (iloop = 0; iloop < 6; ++iloop) {
		for (ipass = 0; ipass < 128 * 1024; ++ipass) {
			size_t this_alignment = alignment[iloop];
			char* baseptr = rpaligned_alloc(this_alignment, ipass);
			if (this_alignment && ((uintptr_t)baseptr & (this_alignment - 1)))
				return test_fail("Alignment failed");
			rpfree(baseptr);
		}
	}
	for (iloop = 0; iloop < 64; ++iloop) {
		for (ipass = 0; ipass < 8142; ++ipass) {
			size_t this_alignment = alignment[ipass % 5];
			size_t size = iloop + ipass + datasize[(iloop + ipass) % 7];
			char* baseptr = rpaligned_alloc(this_alignment, size);
			if (this_alignment && ((uintptr_t)baseptr & (this_alignment - 1)))
				return test_fail("Alignment failed");
			for (size_t ibyte = 0; ibyte < size; ++ibyte)
				baseptr[ibyte] = (char)(ibyte & 0xFF);

			size_t resize = (iloop * ipass + datasize[(iloop + ipass) % 7]) & 0x2FF;
			size_t capsize = (size > resize ? resize : size);
			baseptr = rprealloc(baseptr, resize);
			for (size_t ibyte = 0; ibyte < capsize; ++ibyte) {
				if (baseptr[ibyte] != (char)(ibyte & 0xFF))
					return test_fail("Data not preserved on realloc");
			}

			size_t alignsize = (iloop * ipass + datasize[(iloop + ipass * 3) % 7]) & 0x2FF;
			this_alignment = alignment[(ipass + 1) % 5];
			capsize = (capsize > alignsize ? alignsize : capsize);
			baseptr = rpaligned_realloc(baseptr, this_alignment, alignsize, resize, 0);
			for (size_t ibyte = 0; ibyte < capsize; ++ibyte) {
				if (baseptr[ibyte] != (char)(ibyte & 0xFF))
					return test_fail("Data not preserved on realloc");
			}

			rpfree(baseptr);
		}
	}

	// Large reallocation test
	testptr = rpmalloc(256310000);
	testptr = rprealloc(testptr, 151);
	size_t usable_size = rpmalloc_usable_size(testptr);
	if (usable_size < 160)
		return test_fail("Bad usable size");
	if (rpmalloc_usable_size(pointer_offset(testptr, 16)) != (usable_size - 16))
		return test_fail("Bad offset usable size");
	rpfree(testptr);
	// Large (>4 GiB) allocation test, only meaningful and representable on 64-bit size_t.
#if SIZE_MAX > 0xFFFFFFFFu
	{
		testptr = rpmalloc(7525631000);
		memset(testptr, 0x13, 1024);
		testptr = rprealloc(testptr, 3151000);
		for (size_t ibyte = 0; ibyte < 1024; ++ibyte) {
			if (((char*)testptr)[ibyte] != 0x13)
				return test_fail("Bad realloc did not preserve memory content");
		}
		usable_size = rpmalloc_usable_size(testptr);
		if (usable_size > 4 * 1024 * 1024)
			return test_fail("Bad usable size");
		if (rpmalloc_usable_size(pointer_offset(testptr, 16)) != (usable_size - 16))
			return test_fail("Bad offset usable size");
		rpfree(testptr);
	}
#endif

	for (iloop = 0; iloop < 64; ++iloop) {
		for (ipass = 0; ipass < 18142; ++ipass) {
			addr[ipass] = rpzalloc(500);
			if (addr[ipass] == 0)
				return test_fail("Allocation failed");

			for (size_t ibyte = 0; ibyte < 500; ++ibyte) {
				if (((char*)addr[ipass])[ibyte])
					return test_fail("Zero allocation not zero");
			}

			memcpy(addr[ipass], data + ipass, 500);

			for (icheck = 0; icheck < ipass; ++icheck) {
				if (addr[icheck] == addr[ipass])
					return test_fail("Bad allocation result");
				if (addr[icheck] < addr[ipass]) {
					if (pointer_offset(addr[icheck], 500) > addr[ipass])
						return test_fail("Bad allocation result");
				} else if (addr[icheck] > addr[ipass]) {
					if (pointer_offset(addr[ipass], 500) > addr[icheck])
						return test_fail("Bad allocation result");
				}
			}
		}

		for (ipass = 0; ipass < 18142; ++ipass) {
			if (memcmp(addr[ipass], data + ipass, 500))
				return test_fail("Data corruption");
		}

		for (ipass = 0; ipass < 18142; ++ipass)
			rpfree(addr[ipass]);
	}

	for (iloop = 0; iloop < 64; ++iloop) {
		for (ipass = 0; ipass < 18142; ++ipass) {
			unsigned int cursize = datasize[ipass % 7] + ipass;

			addr[ipass] = rpzalloc(cursize);
			if (addr[ipass] == 0)
				return test_fail("Allocation failed");

			for (size_t ibyte = 0; ibyte < cursize; ++ibyte) {
				if (((char*)addr[ipass])[ibyte])
					return test_fail("Zero allocation not zero");
			}

			memcpy(addr[ipass], &data[ipass], cursize);

			for (icheck = 0; icheck < ipass; ++icheck) {
				if (addr[icheck] == addr[ipass])
					return test_fail("Identical pointer returned from allocation");
				if (addr[icheck] < addr[ipass]) {
					if (pointer_offset(addr[icheck], rpmalloc_usable_size(addr[icheck])) > addr[ipass])
						return test_fail("Invalid pointer inside another block returned from allocation");
				} else if (addr[icheck] > addr[ipass]) {
					if (pointer_offset(addr[ipass], rpmalloc_usable_size(addr[ipass])) > addr[icheck])
						return test_fail("Invalid pointer inside another block returned from allocation");
				}
			}
		}

		for (ipass = 0; ipass < 18142; ++ipass) {
			unsigned int cursize = datasize[ipass % 7] + ipass;
			if (memcmp(addr[ipass], &data[ipass], cursize))
				return test_fail("Data corruption");
		}

		for (ipass = 0; ipass < 18142; ++ipass)
			rpfree(addr[ipass]);
	}

	for (iloop = 0; iloop < 128; ++iloop) {
		for (ipass = 0; ipass < 1024; ++ipass) {
			addr[ipass] = rpmalloc(500);
			if (addr[ipass] == 0)
				return test_fail("Allocation failed");

			memcpy(addr[ipass], data + ipass, 500);

			for (icheck = 0; icheck < ipass; ++icheck) {
				if (addr[icheck] == addr[ipass])
					return test_fail("Identical pointer returned from allocation");
				if (addr[icheck] < addr[ipass]) {
					if (pointer_offset(addr[icheck], 500) > addr[ipass])
						return test_fail("Invalid pointer inside another block returned from allocation");
				} else if (addr[icheck] > addr[ipass]) {
					if (pointer_offset(addr[ipass], 500) > addr[icheck])
						return test_fail("Invalid pointer inside another block returned from allocation");
				}
			}
		}

		for (ipass = 0; ipass < 1024; ++ipass) {
			if (memcmp(addr[ipass], data + ipass, 500))
				return test_fail("Data corruption");
		}

		for (ipass = 0; ipass < 1024; ++ipass)
			rpfree(addr[ipass]);
	}

	rpmalloc_finalize();

	for (iloop = 0; iloop < 2048; iloop += 16) {
		rpmalloc_initialize(0);
		addr[0] = rpmalloc(iloop);
		if (!addr[0])
			return test_fail("Allocation failed");
		rpfree(addr[0]);
		rpmalloc_finalize();
	}

	for (iloop = 2048; iloop < (64 * 1024); iloop += 512) {
		rpmalloc_initialize(0);
		addr[0] = rpmalloc(iloop);
		if (!addr[0])
			return test_fail("Allocation failed");
		rpfree(addr[0]);
		rpmalloc_finalize();
	}

	for (iloop = (64 * 1024); iloop < (2 * 1024 * 1024); iloop += 4096) {
		rpmalloc_initialize(0);
		addr[0] = rpmalloc(iloop);
		if (!addr[0])
			return test_fail("Allocation failed");
		rpfree(addr[0]);
		rpmalloc_finalize();
	}

	rpmalloc_initialize(0);
	for (iloop = 0; iloop < (2 * 1024 * 1024); iloop += 16) {
		addr[0] = rpmalloc(iloop);
		if (!addr[0])
			return test_fail("Allocation failed");
		rpfree(addr[0]);
	}
	rpmalloc_finalize();

	// Test that a full span with deferred block is finalized properly
	// Also test that a deferred huge span is finalized properly
	rpmalloc_initialize(0);
	{
		addr[0] = rpmalloc(23457);

		thread_arg targ;
		targ.fn = defer_free_thread;
		targ.arg = addr[0];
		uintptr_t thread = thread_run(&targ);
		thread_sleep(100);
		thread_join(thread);

		addr[0] = rpmalloc(234567890);

		targ.fn = defer_free_thread;
		targ.arg = addr[0];
		thread = thread_run(&targ);
		thread_sleep(100);
		thread_join(thread);
	}
	rpmalloc_finalize();

	printf("Memory allocation tests passed\n");

	return 0;
}

#if RPMALLOC_TEST_OVERRIDE
extern void*
rpreallocarray(void* ptr, size_t count, size_t size);

extern void*
rpreallocf(void* ptr, size_t size);

extern void*
reallocf(void* ptr, size_t size);

extern size_t
rpmalloc_good_size(size_t size);

extern size_t
malloc_good_size(size_t size);

extern int
rpreallocarr(void* ptrp, size_t count, size_t size);

extern void*
rpvalloc(size_t size);

extern void*
rppvalloc(size_t size);

extern size_t
test_system_page_size(void);

//! System page size, the alignment of valloc and pvalloc, also used by the override tests in main-override.cc
size_t
test_system_page_size(void) {
#if defined(_WIN32)
	SYSTEM_INFO system_info;
	GetSystemInfo(&system_info);
	return (size_t)system_info.dwPageSize;
#else
	return (size_t)sysconf(_SC_PAGESIZE);
#endif
}
#endif

//! Allocate and free blocks of the given size with the requested bytes set, so the next allocation of the
//  size class reuses a dirty block
static void
test_zero_dirty(size_t size) {
	void* block[4];
	for (int i = 0; i < 4; ++i) {
		block[i] = rpmalloc(size);
		memset(block[i], 0xff, size);
	}
	for (int i = 0; i < 4; ++i)
		rpfree(block[i]);
}

static int
test_zero_check(const unsigned char* ptr, size_t size, size_t alignment) {
	if (!ptr)
		return test_fail("Zero allocation failed");
	if (alignment && ((uintptr_t)ptr & (alignment - 1)))
		return test_fail("Zero allocation not aligned");
	for (size_t ibyte = 0; ibyte < size; ++ibyte) {
		if (ptr[ibyte])
			return test_fail("Zero allocation not zero");
	}
	return 0;
}

static int
test_zero_alloc(void) {
	// calloc and zalloc zero the requested bytes. Blocks of the size classes involved are dirtied and freed
	// first so the zeroed allocations reuse them, across class boundaries, alignments, page types and huge
	// blocks (the freed huge block is cached and reused)
	rpmalloc_initialize(0);
	static const size_t sizes[] = {0,    1,    8,     9,     16,     17,     1023,   1024,
	                               1025, 2049, 5121,  20480, 20481,  131073, 300000, 2100000};
	static const size_t alignments[] = {0, 8, 16, 32, 64, 128, 256, 4096};
	for (size_t isize = 0; isize < sizeof(sizes) / sizeof(sizes[0]); ++isize) {
		for (size_t ialign = 0; ialign < sizeof(alignments) / sizeof(alignments[0]); ++ialign) {
			size_t size = sizes[isize];
			size_t alignment = alignments[ialign];
			size_t aligned_size = alignment ? ((size + alignment - 1) & ~(alignment - 1)) : size;
			for (int izero = 0; izero < 2; ++izero) {
				test_zero_dirty(size);
				test_zero_dirty(aligned_size);
				test_zero_dirty(size + alignment);
				unsigned char* ptr;
				if (izero)
					ptr = alignment ? rpaligned_zalloc(alignment, size) : rpzalloc(size);
				else
					ptr = alignment ? rpaligned_calloc(alignment, 1, size) : rpcalloc(1, size);
				if (test_zero_check(ptr, size, alignment))
					return -1;
				rpfree(ptr);
			}
		}
	}
	rpmalloc_finalize();
	printf("Zero allocation tests passed\n");
	return 0;
}

static int
test_mul_overflow(void) {
	// Volatile so the compiler cannot fold or reject the overflowing products at compile time
	volatile size_t half = (SIZE_MAX / 2) + 2;
	volatile size_t two = 2;
	volatile size_t big = SIZE_MAX / 4 + 1;
	volatile size_t sixteen = 16;

	rpmalloc_initialize(0);

	errno = 0;
	void* ptr = rpcalloc(half, two);
	if (ptr || (errno != ENOMEM))
		return test_fail("calloc with overflowing size did not fail");
	ptr = rpcalloc(two, half);
	if (ptr)
		return test_fail("calloc with overflowing size did not fail");
	ptr = rpcalloc(big, sixteen);
	if (ptr)
		return test_fail("calloc with overflowing size did not fail");
	ptr = rpaligned_calloc(64, half, two);
	if (ptr)
		return test_fail("aligned calloc with overflowing size did not fail");

	ptr = rpcalloc(two, sixteen);
	if (!ptr)
		return test_fail("calloc with valid size failed");

#if RPMALLOC_TEST_OVERRIDE
	errno = 0;
	void* newptr = rpreallocarray(ptr, half, two);
	if (newptr || (errno != ENOMEM))
		return test_fail("reallocarray with overflowing size did not fail");
	newptr = rpreallocarray(0, big, sixteen);
	if (newptr)
		return test_fail("reallocarray with overflowing size did not fail");
	newptr = rpreallocarray(ptr, two, two * sixteen);
	if (!newptr)
		return test_fail("reallocarray with valid size failed");
	ptr = newptr;
#endif
	rpfree(ptr);

#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (rpmalloc_heap_calloc(heap, half, two))
		return test_fail("heap calloc with overflowing size did not fail");
	if (rpmalloc_heap_aligned_calloc(heap, 64, big, sixteen))
		return test_fail("heap aligned calloc with overflowing size did not fail");
	rpmalloc_heap_release(heap);
#endif

	rpmalloc_finalize();

	printf("Multiplication overflow tests passed\n");

	return 0;
}

//! Check that an allocation of a size above the size limit returned null with errno ENOMEM, clearing errno for the
//  next check
static int
test_size_limit_failed(void* result) {
	int failed = !result && (errno == ENOMEM);
	errno = 0;
	return failed;
}

static void
test_size_limit_fill(unsigned char* block, size_t size) {
	for (size_t ofs = 0; ofs < size; ofs += 61)
		block[ofs] = (unsigned char)(ofs >> 6);
}

static int
test_size_limit_kept(unsigned char* block, size_t size, size_t usable) {
	if (rpmalloc_usable_size(block) != usable)
		return 0;
	for (size_t ofs = 0; ofs < size; ofs += 61) {
		if (block[ofs] != (unsigned char)(ofs >> 6))
			return 0;
	}
	return 1;
}

static int
test_size_limit(void) {
	// A size above PTRDIFF_MAX fails with ENOMEM in every build and a reallocation leaves the block as it was, with
	// RPMALLOC_GROW_OR_FAIL too. Sizes in the top 256MiB of size_t wrapped around in the huge block size computation,
	// returning a small block or crashing, and with ENABLE_VALIDATE_ARGS a reallocation returned the old block.
	// Volatile so the compiler cannot reject the sizes at compile time
	volatile size_t sizes[3];
	sizes[0] = SIZE_MAX;
	sizes[1] = SIZE_MAX - (256 * 1024 * 1024);
	sizes[2] = (size_t)PTRDIFF_MAX + 1;
	static const size_t alignments[] = {0, 16, 64, 4096};
	static const unsigned int realloc_flags[] = {0, RPMALLOC_GROW_OR_FAIL};
	const size_t small_size = 100;
	const size_t huge_size = 8 * 1024 * 1024;

#if RPMALLOC_TEST_OVERRIDE
	// The standard library functions are called through pointers the compiler cannot see through. It takes their
	// errno as unchanged with -fno-math-errno, part of -ffast-math, removes an allocation only compared to null as
	// successful, and warns of a use after free of a block whose reallocation failed
	void* (*volatile std_malloc)(size_t) = malloc;
	void* (*volatile std_calloc)(size_t, size_t) = calloc;
	void* (*volatile std_realloc)(void*, size_t) = realloc;
#if defined(__linux__)
	void* (*volatile std_aligned_alloc)(size_t, size_t) = aligned_alloc;
#endif
#endif

	rpmalloc_initialize(0);
	unsigned char* small = rpmalloc(small_size);
	unsigned char* huge = rpmalloc(huge_size);
	if (!small || !huge)
		return test_fail("Allocation failed");
	test_size_limit_fill(small, small_size);
	test_size_limit_fill(huge, huge_size);
	size_t small_usable = rpmalloc_usable_size(small);
	size_t huge_usable = rpmalloc_usable_size(huge);
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	unsigned char* heap_small = rpmalloc_heap_alloc(heap, small_size);
	unsigned char* heap_huge = rpmalloc_heap_alloc(heap, huge_size);
	if (!heap_small || !heap_huge)
		return test_fail("Heap allocation failed");
	test_size_limit_fill(heap_small, small_size);
	test_size_limit_fill(heap_huge, huge_size);
	size_t heap_small_usable = rpmalloc_usable_size(heap_small);
	size_t heap_huge_usable = rpmalloc_usable_size(heap_huge);
#endif

	errno = 0;
	for (size_t isize = 0; isize < sizeof(sizes) / sizeof(sizes[0]); ++isize) {
		size_t size = sizes[isize];
		if (!test_size_limit_failed(rpmalloc(size)) || !test_size_limit_failed(rpzalloc(size)) ||
		    !test_size_limit_failed(rpcalloc(1, size)))
			return test_fail("Allocation above the size limit did not fail with ENOMEM");
		if (!test_size_limit_failed(rprealloc(0, size)))
			return test_fail("Reallocation of null above the size limit did not fail with ENOMEM");
		if (!test_size_limit_failed(rprealloc(small, size)) || !test_size_limit_kept(small, small_size, small_usable))
			return test_fail("Reallocation above the size limit did not fail with ENOMEM keeping the block");
		if (!test_size_limit_failed(rprealloc(huge, size)) || !test_size_limit_kept(huge, huge_size, huge_usable))
			return test_fail("Huge block reallocation above the size limit did not fail with ENOMEM keeping the block");
		for (size_t ialign = 0; ialign < sizeof(alignments) / sizeof(alignments[0]); ++ialign) {
			size_t alignment = alignments[ialign];
			if (!test_size_limit_failed(rpaligned_alloc(alignment, size)) ||
			    !test_size_limit_failed(rpaligned_zalloc(alignment, size)) ||
			    !test_size_limit_failed(rpaligned_calloc(alignment, 1, size)) ||
			    !test_size_limit_failed(rpmemalign(alignment, size)))
				return test_fail("Aligned allocation above the size limit did not fail with ENOMEM");
			for (size_t iflags = 0; iflags < sizeof(realloc_flags) / sizeof(realloc_flags[0]); ++iflags) {
				unsigned int flags = realloc_flags[iflags];
				if (!test_size_limit_failed(rpaligned_realloc(0, alignment, size, 0, flags)))
					return test_fail("Aligned reallocation of null above the size limit did not fail with ENOMEM");
				if (!test_size_limit_failed(rpaligned_realloc(small, alignment, size, 0, flags)) ||
				    !test_size_limit_kept(small, small_size, small_usable))
					return test_fail("Aligned reallocation above the size limit did not fail keeping the block");
				if (!test_size_limit_failed(rpaligned_realloc(huge, alignment, size, 0, flags)) ||
				    !test_size_limit_kept(huge, huge_size, huge_usable))
					return test_fail("Aligned huge reallocation above the size limit did not fail keeping the block");
#if RPMALLOC_FIRST_CLASS_HEAPS
				if (!test_size_limit_failed(rpmalloc_heap_aligned_realloc(heap, heap_small, alignment, size, flags)) ||
				    !test_size_limit_kept(heap_small, small_size, heap_small_usable) ||
				    !test_size_limit_failed(rpmalloc_heap_aligned_realloc(heap, heap_huge, alignment, size, flags)) ||
				    !test_size_limit_kept(heap_huge, huge_size, heap_huge_usable))
					return test_fail("Heap aligned reallocation above the size limit did not fail keeping the block");
#endif
			}
			if (alignment >= sizeof(void*)) {
				void* result = 0;
				if ((rpposix_memalign(&result, alignment, size) != ENOMEM) || result || (errno != ENOMEM))
					return test_fail("Aligned allocation above the size limit did not fail with ENOMEM");
				errno = 0;
			}
#if RPMALLOC_FIRST_CLASS_HEAPS
			if (!test_size_limit_failed(rpmalloc_heap_aligned_alloc(heap, alignment, size)) ||
			    !test_size_limit_failed(rpmalloc_heap_aligned_zalloc(heap, alignment, size)) ||
			    !test_size_limit_failed(rpmalloc_heap_aligned_calloc(heap, alignment, 1, size)))
				return test_fail("Heap aligned allocation above the size limit did not fail with ENOMEM");
#endif
		}
#if RPMALLOC_FIRST_CLASS_HEAPS
		if (!test_size_limit_failed(rpmalloc_heap_alloc(heap, size)) ||
		    !test_size_limit_failed(rpmalloc_heap_calloc(heap, 1, size)) ||
		    !test_size_limit_failed(rpmalloc_heap_realloc(heap, 0, size, 0)))
			return test_fail("Heap allocation above the size limit did not fail with ENOMEM");
		for (size_t iflags = 0; iflags < sizeof(realloc_flags) / sizeof(realloc_flags[0]); ++iflags) {
			unsigned int flags = realloc_flags[iflags];
			if (!test_size_limit_failed(rpmalloc_heap_realloc(heap, heap_small, size, flags)) ||
			    !test_size_limit_kept(heap_small, small_size, heap_small_usable) ||
			    !test_size_limit_failed(rpmalloc_heap_realloc(heap, heap_huge, size, flags)) ||
			    !test_size_limit_kept(heap_huge, huge_size, heap_huge_usable))
				return test_fail("Heap reallocation above the size limit did not fail with ENOMEM keeping the block");
		}
#endif
#if RPMALLOC_TEST_OVERRIDE
		if (!test_size_limit_failed(std_malloc(size)) || !test_size_limit_failed(std_calloc(1, size)) ||
		    !test_size_limit_failed(rpvalloc(size)) || !test_size_limit_failed(rppvalloc(size)))
			return test_fail("Standard library allocation above the size limit did not fail with ENOMEM");
#if defined(__linux__)
		if (!test_size_limit_failed(std_aligned_alloc(64, size)) ||
		    !test_size_limit_failed(std_aligned_alloc(4096, size)))
			return test_fail("Standard library aligned allocation above the size limit did not fail with ENOMEM");
#endif
		if (!test_size_limit_failed(std_realloc(small, size)) ||
		    !test_size_limit_kept(small, small_size, small_usable) ||
		    !test_size_limit_failed(rpreallocarray(small, 1, size)) ||
		    !test_size_limit_kept(small, small_size, small_usable))
			return test_fail("Standard library reallocation above the size limit did not fail keeping the block");
		void* array = small;
		if ((rpreallocarr(&array, 1, size) != ENOMEM) || (array != small) ||
		    !test_size_limit_kept(small, small_size, small_usable))
			return test_fail("Standard library reallocation above the size limit did not fail keeping the block");
		errno = 0;
#endif
	}

#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_free(heap, heap_small);
	rpmalloc_heap_free(heap, heap_huge);
	rpmalloc_heap_release(heap);
#endif
	rpfree(small);
	rpfree(huge);
	rpmalloc_finalize();

	printf("Size limit tests passed\n");

	return 0;
}

static int
test_reallocf(void) {
#if RPMALLOC_TEST_OVERRIDE
	// reallocf frees the block and returns null when the reallocation fails, where it kept the block as realloc does.
	// A null block is an allocation and a size of zero keeps a block that fits. The free shows in the huge block
	// statistics, which read zero without ENABLE_STATISTICS
	void* (*volatile functions[2])(void*, size_t) = {rpreallocf, reallocf};
	volatile size_t limit_size = SIZE_MAX;
	const size_t huge_size = 8 * 1024 * 1024;
	rpmalloc_initialize(0);
	for (int ifunc = 0; ifunc < 2; ++ifunc) {
		unsigned char* block = functions[ifunc](0, 100);
		if (!block || (rpmalloc_usable_size(block) < 100))
			return test_fail("reallocf of a null block did not allocate");
		for (unsigned int ibyte = 0; ibyte < 100; ++ibyte)
			block[ibyte] = (unsigned char)ibyte;
		block = functions[ifunc](block, 5000);
		if (!block || (rpmalloc_usable_size(block) < 5000))
			return test_fail("reallocf did not reallocate");
		for (unsigned int ibyte = 0; ibyte < 100; ++ibyte) {
			if (block[ibyte] != (unsigned char)ibyte)
				return test_fail("Data not preserved by reallocf");
		}
		if (functions[ifunc](block, 0) != block)
			return test_fail("reallocf to a size of zero did not keep the block");
		rpfree(block);

		// An aligned block can start past the start of its block, with less space than the block size. One byte more
		// than its usable size does not fit, though it can be below the block size
		for (size_t alignment = 32; alignment <= (64 * 1024); alignment *= 2) {
			for (size_t size = 1000; size <= 300000; size += size / 3) {
				unsigned char* aligned = rpaligned_alloc(alignment, size);
				if (!aligned || ((uintptr_t)aligned & (alignment - 1)))
					return test_fail("Aligned allocation failed");
				size_t usable = rpmalloc_usable_size(aligned);
				memset(aligned, 0x5a, size);
				aligned = functions[ifunc](aligned, usable + 1);
				if (!aligned || (rpmalloc_usable_size(aligned) <= usable))
					return test_fail("reallocf kept an aligned block the size does not fit in");
				for (size_t ibyte = 0; ibyte < size; ++ibyte) {
					if (aligned[ibyte] != 0x5a)
						return test_fail("Data of an aligned block not preserved by reallocf");
				}
				rpfree(aligned);
			}
		}

		void* huge = rpmalloc(huge_size);
		if (!huge)
			return test_fail("Huge allocation failed");
		rpmalloc_global_statistics_t before;
		rpmalloc_global_statistics_t after;
		rpmalloc_global_statistics(&before);
		errno = 0;
		if (functions[ifunc](huge, limit_size) || (errno != ENOMEM))
			return test_fail("Failed reallocf did not return null with ENOMEM");
		rpmalloc_global_statistics(&after);
		if (before.huge_alloc && ((after.huge_alloc + huge_size) > before.huge_alloc))
			return test_fail("Failed reallocf did not free the block");
		errno = 0;
		if (functions[ifunc](0, limit_size) || (errno != ENOMEM))
			return test_fail("Failed reallocf of a null block did not return null with ENOMEM");
	}
	rpmalloc_finalize();
	printf("reallocf tests passed\n");
#endif
	return 0;
}

static int
test_good_size(void) {
#if RPMALLOC_TEST_OVERRIDE
	// malloc_good_size returns the size an allocation rounds up to, the usable size of a new block of the size, for
	// every size up to 2KiB, across the tiny sizes up to 1KiB that take their size class as the allocation does, also
	// with transparent huge pages, where it returned a size rounded to the page size below the usable size of a block
	// its mapping rounded to the huge page size. A size above PTRDIFF_MAX comes back as it is: near SIZE_MAX the
	// rounding up wrapped around, returning 3840 for SIZE_MAX. Without transparent huge pages the second pass repeats
	// the first
	size_t (*volatile functions[2])(size_t) = {rpmalloc_good_size, malloc_good_size};
	static const size_t sizes[] = {0, 1, 16, 1000, 1025, 40000, 262144, 2097152, 2097153, 3964928, 7864320,
	                               20971523};
	volatile size_t limit_sizes[4];
	limit_sizes[0] = (size_t)PTRDIFF_MAX + 1;
	limit_sizes[1] = SIZE_MAX - (256 * 1024 * 1024);
	limit_sizes[2] = SIZE_MAX - 1;
	limit_sizes[3] = SIZE_MAX;
	for (int ithp = 0; ithp < 2; ++ithp) {
		rpmalloc_config_t config = {0};
		config.enable_thp = ithp;
		rpmalloc_initialize_config(0, &config);
		for (int ifunc = 0; ifunc < 2; ++ifunc) {
			for (size_t size = 0; size <= 2048; ++size) {
				void* block = rpmalloc(size);
				if (!block || (rpmalloc_usable_size(block) != functions[ifunc](size)))
					return test_fail("malloc_good_size of a size up to 2KiB not the usable size of its block");
				rpfree(block);
			}
			for (size_t isize = 0; isize < sizeof(sizes) / sizeof(sizes[0]); ++isize) {
				size_t good_size = functions[ifunc](sizes[isize]);
				void* block = rpmalloc(sizes[isize]);
				if (!block || (good_size < sizes[isize]) || (rpmalloc_usable_size(block) != good_size))
					return test_fail("malloc_good_size did not return the size an allocation rounds up to");
				rpfree(block);
			}
			if (functions[ifunc]((size_t)PTRDIFF_MAX) < (size_t)PTRDIFF_MAX)
				return test_fail("malloc_good_size of the size limit returned a smaller size");
			for (size_t isize = 0; isize < sizeof(limit_sizes) / sizeof(limit_sizes[0]); ++isize) {
				if (functions[ifunc](limit_sizes[isize]) != limit_sizes[isize])
					return test_fail("malloc_good_size above the size limit did not return the size");
			}
		}
		rpmalloc_finalize();
	}
	printf("malloc_good_size tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_TEST_OVERRIDE && defined(__linux__)
extern void*
memalign(size_t alignment, size_t size);
#endif

//! Whether an aligned allocation failed for an invalid alignment, with null and EINVAL, freeing a block it returned
static int
test_alignment_rejected(void* block) {
	int rejected = !block && (errno == EINVAL);
	errno = 0;
	if (block)
		rpfree(block);
	return rejected;
}

static int
test_alignment_invalid(void) {
	// An alignment that is not a power of two fails with null and EINVAL in every build, in every aligned allocation
	// and reallocation function and the aligned_alloc and memalign of the override, before the size is checked, and a
	// reallocation leaves the block as it was. They returned a block not aligned to it, aligned_alloc(48, 64) one 16 or
	// 32 bytes past a multiple of 48, or asserted. An alignment of zero is no alignment, the natural 16 byte alignment,
	// except for posix_memalign. Called through pointers the compiler cannot see through, as with -fno-math-errno it
	// takes errno as unchanged
	typedef void* (*aligned_alloc_fn)(size_t, size_t);
#if RPMALLOC_TEST_OVERRIDE && defined(__linux__)
	volatile aligned_alloc_fn functions[] = {rpaligned_alloc, rpaligned_zalloc, rpmemalign, aligned_alloc, memalign};
#else
	volatile aligned_alloc_fn functions[] = {rpaligned_alloc, rpaligned_zalloc, rpmemalign};
#endif
	void* (*volatile aligned_calloc)(size_t, size_t, size_t) = rpaligned_calloc;
	void* (*volatile aligned_realloc)(void*, size_t, size_t, size_t, unsigned int) = rpaligned_realloc;
	static const size_t invalid[] = {
	    3, 12, 24, 48, 96, 3 * 4096, 3 * 65536, RPMALLOC_MAX_ALIGNMENT - 16, RPMALLOC_MAX_ALIGNMENT + 16};
	volatile size_t sizes[5];
	sizes[0] = 64;
	sizes[1] = 640;
	sizes[2] = 100000;
	sizes[3] = 3 * 1024 * 1024;
	sizes[4] = SIZE_MAX;
	const size_t block_size = 1000;
	rpmalloc_initialize(0);
	unsigned char* block = rpmalloc(block_size);
	if (!block)
		return test_fail("Allocation failed");
	for (size_t ofs = 0; ofs < block_size; ++ofs)
		block[ofs] = (unsigned char)ofs;
	errno = 0;
	for (size_t ialign = 0; ialign < sizeof(invalid) / sizeof(invalid[0]); ++ialign) {
		size_t alignment = invalid[ialign];
		for (size_t isize = 0; isize < 5; ++isize) {
			for (size_t ifunc = 0; ifunc < sizeof(functions) / sizeof(functions[0]); ++ifunc) {
				if (!test_alignment_rejected(functions[ifunc](alignment, sizes[isize])))
					return test_fail("Aligned allocation with an alignment not a power of two did not fail with EINVAL");
			}
			if (!test_alignment_rejected(aligned_calloc(alignment, 1, sizes[isize])) ||
			    !test_alignment_rejected(aligned_realloc(0, alignment, sizes[isize], 0, 0)))
				return test_fail("Aligned allocation with an alignment not a power of two did not fail with EINVAL");
			for (unsigned int flags = 0; flags <= RPMALLOC_GROW_OR_FAIL; flags += RPMALLOC_GROW_OR_FAIL) {
				if (aligned_realloc(block, alignment, sizes[isize], 0, flags) || (errno != EINVAL))
					return test_fail("Aligned reallocation with an alignment not a power of two did not fail");
				errno = 0;
			}
#if RPMALLOC_FIRST_CLASS_HEAPS
			rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
			if (!test_alignment_rejected(rpmalloc_heap_aligned_alloc(heap, alignment, sizes[isize])) ||
			    !test_alignment_rejected(rpmalloc_heap_aligned_zalloc(heap, alignment, sizes[isize])) ||
			    !test_alignment_rejected(rpmalloc_heap_aligned_calloc(heap, alignment, 1, sizes[isize])) ||
			    !test_alignment_rejected(rpmalloc_heap_aligned_realloc(heap, 0, alignment, sizes[isize], 0)))
				return test_fail("First class heap allocation with an alignment not a power of two did not fail");
			rpmalloc_heap_release(heap);
#endif
		}
	}
	for (size_t ofs = 0; ofs < block_size; ++ofs) {
		if (block[ofs] != (unsigned char)ofs)
			return test_fail("Aligned reallocation with an alignment not a power of two changed the block");
	}
	// A calloc whose count times size overflows fails with the alignment error for an invalid alignment, and with
	// ENOMEM for a valid one
	static const size_t calloc_alignment[5] = {64, 3, 48, RPMALLOC_MAX_ALIGNMENT, SIZE_MAX};
	volatile size_t calloc_count = 2;
	volatile size_t calloc_size = (SIZE_MAX / 2) + 1;
	for (size_t ialign = 0; ialign < 5; ++ialign) {
		int expected = ialign ? EINVAL : ENOMEM;
		if (aligned_calloc(calloc_alignment[ialign], calloc_count, calloc_size) || (errno != expected))
			return test_fail("Aligned calloc overflowing its size did not fail with the alignment error first");
		errno = 0;
#if RPMALLOC_FIRST_CLASS_HEAPS
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		void* heap_block = rpmalloc_heap_aligned_calloc(heap, calloc_alignment[ialign], calloc_count, calloc_size);
		int heap_error = errno;
		rpmalloc_heap_release(heap);
		if (heap_block || (heap_error != expected))
			return test_fail("First class heap aligned calloc overflow did not fail with the alignment error first");
		errno = 0;
#endif
	}
	for (size_t ifunc = 0; ifunc < sizeof(functions) / sizeof(functions[0]); ++ifunc) {
		void* natural = functions[ifunc](0, 100);
		if (!natural || ((uintptr_t)natural & 15) || (rpmalloc_usable_size(natural) < 100))
			return test_fail("Aligned allocation with an alignment of zero did not allocate a block");
		rpfree(natural);
	}
	unsigned char* moved = aligned_realloc(block, 0, 4 * block_size, 0, 0);
	if (!moved || ((uintptr_t)moved & 15) || (rpmalloc_usable_size(moved) < 4 * block_size))
		return test_fail("Aligned reallocation with an alignment of zero did not reallocate the block");
	for (size_t ofs = 0; ofs < block_size; ++ofs) {
		if (moved[ofs] != (unsigned char)ofs)
			return test_fail("Data not preserved by aligned reallocation with an alignment of zero");
	}
	rpfree(moved);
	rpmalloc_finalize();
	printf("Invalid alignment tests passed\n");
	return 0;
}

static int
test_posix_memalign(void) {
	// posix_memalign takes the alignments POSIX accepts, powers of two multiple of sizeof(void*), in every build. It
	// returned blocks not aligned to an alignment of 12, 48 or 48KiB, and with ENABLE_ASSERTS asserted. Others return
	// EINVAL with the result unchanged, also above RPMALLOC_MAX_ALIGNMENT, where powers of two return ENOMEM. errno is
	// set to the error returned, where it was left EINVAL for ENOMEM at RPMALLOC_MAX_ALIGNMENT and above. Called
	// through pointers the compiler cannot see through, as with -fno-math-errno it takes errno as unchanged
	const size_t invalid[] = {0, sizeof(void*) / 2, 12, 3 * sizeof(void*), 48, 48 * 1024,
	                          RPMALLOC_MAX_ALIGNMENT + sizeof(void*)};
	const size_t valid[] = {sizeof(void*), 16, 64, 4096, RPMALLOC_MAX_ALIGNMENT / 2};
	const size_t unsupported[] = {RPMALLOC_MAX_ALIGNMENT, 2 * RPMALLOC_MAX_ALIGNMENT};
	typedef int (*posix_memalign_fn)(void**, size_t, size_t);
#if RPMALLOC_TEST_OVERRIDE && !defined(_WIN32)
	volatile posix_memalign_fn functions[] = {rpposix_memalign, posix_memalign};
#else
	volatile posix_memalign_fn functions[] = {rpposix_memalign};
#endif
	const size_t size = 100;
	char unchanged;

	rpmalloc_initialize(0);
	errno = 0;
	if ((functions[0](0, 64, size) != EINVAL) || (errno != EINVAL))
		return test_fail("posix_memalign with a null result pointer did not return EINVAL");
	for (size_t ifunc = 0; ifunc < sizeof(functions) / sizeof(functions[0]); ++ifunc) {
		for (size_t ialign = 0; ialign < sizeof(invalid) / sizeof(invalid[0]); ++ialign) {
			void* result = &unchanged;
			errno = 0;
			if ((functions[ifunc](&result, invalid[ialign], size) != EINVAL) || (result != &unchanged) ||
			    (errno != EINVAL))
				return test_fail("posix_memalign with an invalid alignment did not return EINVAL");
		}
		for (size_t ialign = 0; ialign < sizeof(valid) / sizeof(valid[0]); ++ialign) {
			void* result = &unchanged;
			if ((functions[ifunc](&result, valid[ialign], size) != 0) || !result ||
			    ((uintptr_t)result & (valid[ialign] - 1)) || (rpmalloc_usable_size(result) < size))
				return test_fail("posix_memalign with a valid alignment did not return an aligned block");
			memset(result, 0x5a, size);
			rpfree(result);
		}
		for (size_t ialign = 0; ialign < sizeof(unsupported) / sizeof(unsupported[0]); ++ialign) {
			void* result = &unchanged;
			errno = 0;
			if ((functions[ifunc](&result, unsupported[ialign], size) != ENOMEM) || result || (errno != ENOMEM))
				return test_fail("posix_memalign with an alignment of RPMALLOC_MAX_ALIGNMENT or more did not fail");
		}
	}
	rpmalloc_finalize();

	printf("posix_memalign tests passed\n");

	return 0;
}

static int
test_realloc(void) {
	srand((unsigned int)time(0));

	rpmalloc_initialize(0);

	// An aligned reallocation of a null pointer allocates a block, whatever the size and alignment
	for (size_t alignment = 16; alignment <= 256; alignment *= 2) {
		for (size_t size = 0; size <= 64; size += 64) {
			void* block = rpaligned_realloc(0, alignment, size, 0, 0);
			if (!block || ((uintptr_t)block & (alignment - 1)))
				return test_fail("Aligned reallocation of a null pointer did not allocate an aligned block");
			rpfree(block);
		}
	}

	size_t pointer_count = 4096;
	void** pointers = rpmalloc(sizeof(void*) * pointer_count);
	memset(pointers, 0, sizeof(void*) * pointer_count);

	size_t alignments[5] = {0, 16, 32, 64, 128};

	for (size_t iloop = 0; iloop < 8000; ++iloop) {
		for (size_t iptr = 0; iptr < pointer_count; ++iptr) {
			if (iloop)
				rpfree(rprealloc(pointers[iptr], (size_t)rand() % 4096));
			pointers[iptr] = rpaligned_alloc(alignments[(iptr + iloop) % 5], iloop + iptr);
		}
	}

	for (size_t iptr = 0; iptr < pointer_count; ++iptr)
		rpfree(pointers[iptr]);
	rpfree(pointers);

	// Grow-or-fail either grows a huge block in place within its mapping or fails, and fails past the mapping. Each
	// growth commits and its shrink back decommits tens of MiB, so past 2MiB only every 4096th size grows
	const size_t large_limit = 2 * 1024 * 1024;
	size_t bigsize = 1024 * 1024;
	void* bigptr = rpmalloc(bigsize);
	while (bigsize < 3000000) {
		++bigsize;
		bigptr = rprealloc(bigptr, bigsize);
		if ((bigsize > large_limit) && ((bigsize - large_limit - 1) % 4096))
			continue;
		void* grown = rpaligned_realloc(bigptr, 0, bigsize * 32, 0, RPMALLOC_GROW_OR_FAIL);
		if (grown && ((grown != bigptr) || (rpmalloc_usable_size(grown) < bigsize * 32)))
			return test_fail("Reallocation with grow-or-fail moved the block");
		grown = rpaligned_realloc(bigptr, 128, bigsize * 32, 0, RPMALLOC_GROW_OR_FAIL);
		if (grown && ((grown != bigptr) || (rpmalloc_usable_size(grown) < bigsize * 32)))
			return test_fail("Reallocation with aligned grow-or-fail moved the block");
		if (rpaligned_realloc(bigptr, 0, 512 * 1024 * 1024, 0, RPMALLOC_GROW_OR_FAIL))
			return test_fail("Reallocation with grow-or-fail past the mapping did not fail as expected");
		bigptr = rprealloc(bigptr, bigsize);
	}
	rpfree(bigptr);

	rpmalloc_finalize();

	printf("Memory reallocation tests passed\n");

	return 0;
}

static int
test_superalign(void) {
	rpmalloc_initialize(0);

	size_t alignment[] = {2048, 4096, 8192, 16384, 32768};
	size_t sizes[] = {187, 1057, 2436, 5234, 9235, 17984, 35783, 72436};

	for (size_t ipass = 0; ipass < 8; ++ipass) {
		for (size_t iloop = 0; iloop < 4096; ++iloop) {
			for (size_t ialign = 0, asize = sizeof(alignment) / sizeof(alignment[0]); ialign < asize; ++ialign) {
				if (alignment[ialign] > RPMALLOC_MAX_ALIGNMENT)
					continue;
				for (size_t isize = 0, ssize = sizeof(sizes) / sizeof(sizes[0]); isize < ssize; ++isize) {
					size_t alloc_size = sizes[isize] + iloop + ipass;
					uint8_t* ptr = rpaligned_alloc(alignment[ialign], alloc_size);
					if (!ptr || ((uintptr_t)ptr & (alignment[ialign] - 1)))
						return test_fail("Super alignment allocation failed");
					ptr[0] = 1;
					ptr[alloc_size - 1] = 1;
					rpfree(ptr);
				}
			}
		}
	}

	rpmalloc_finalize();

	printf("Memory super aligned tests passed\n");

	return 0;
}

#ifndef ENABLE_CACHE_COLORING
#define ENABLE_CACHE_COLORING 1
#endif

typedef struct cache_color_free_arg_t {
	void** blocks;
	size_t count;
} cache_color_free_arg_t;

static void
cache_color_free_thread(void* argp) {
	cache_color_free_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[iblock]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

//! Fill a block with a pattern from its index
static void
cache_color_fill(unsigned char* block, size_t size, size_t index) {
	memset(block, (int)(index & 0xff), size);
}

static int
cache_color_check(const unsigned char* block, size_t size, size_t index) {
	for (size_t ibyte = 0; ibyte < size; ++ibyte) {
		if (block[ibyte] != (unsigned char)(index & 0xff))
			return 1;
	}
	return 0;
}

//! Medium pages start their blocks a cache color offset past the page start, which spreads the blocks of a size class
//  that is a multiple of the memory page over the offsets within a memory page, keeping them aligned to 64 bytes.
//  Aligned allocations above 64 bytes of sizes in medium pages are realigned within an over-allocated block: they keep
//  their alignment and content through realloc, report the usable size from the pointer, and are freed from the
//  allocating thread, from another thread and from a first class heap
static int
test_cache_color(void) {
	rpmalloc_initialize(0);

	enum { color_blocks = 1024 };
	void** blocks = rpmalloc(sizeof(void*) * color_blocks);
	size_t offset_seen[64] = {0};
	size_t offset_count = 0;
	for (size_t iblock = 0; iblock < color_blocks; ++iblock) {
		blocks[iblock] = rpmalloc(16384);
		if (!blocks[iblock])
			return test_fail("Medium block allocation failed");
		uintptr_t offset = (uintptr_t)blocks[iblock] & 4095;
		if (offset & 63)
			return test_fail("Medium block not aligned to a cache line");
		if (!offset_seen[offset / 64]++)
			++offset_count;
	}
	for (size_t iblock = 0; iblock < color_blocks; ++iblock)
		rpfree(blocks[iblock]);
#if ENABLE_CACHE_COLORING
	if (offset_count < 2)
		return test_fail("Medium blocks of 16KiB all start at the same offset within a memory page");
#else
	if (offset_count != 1)
		return test_fail("Medium blocks start past the page start without cache coloring");
#endif

	static const size_t alignments[] = {128, 256, 1024, 4096, 16384, 65536};
	static const size_t sizes[] = {4097, 5000, 8192, 12345, 16384, 40000, 100000, 200000};
	enum { live_blocks = 128 };
	void** live = rpmalloc(sizeof(void*) * live_blocks);
	size_t* live_size = rpmalloc(sizeof(size_t) * live_blocks);
	for (size_t ialign = 0; ialign < sizeof(alignments) / sizeof(alignments[0]); ++ialign) {
		size_t alignment = alignments[ialign];
		for (size_t isize = 0; isize < sizeof(sizes) / sizeof(sizes[0]); ++isize) {
			for (size_t iblock = 0; iblock < live_blocks; ++iblock) {
				size_t size = sizes[isize] + (iblock * 7);
				unsigned char* block = rpaligned_alloc(alignment, size);
				if (!block || ((uintptr_t)block & (alignment - 1)))
					return test_fail("Aligned allocation of a medium size not aligned");
				if (rpmalloc_usable_size(block) < size)
					return test_fail("Aligned allocation of a medium size has a too small usable size");
				cache_color_fill(block, size, iblock);
				live[iblock] = block;
				live_size[iblock] = size;
			}
			for (size_t iblock = 0; iblock < live_blocks; ++iblock) {
				if (cache_color_check(live[iblock], live_size[iblock], iblock))
					return test_fail("Aligned allocations of a medium size overlap");
			}
			// Grow every fourth block and shrink every fourth, which must keep the content
			for (size_t iblock = 0; iblock < live_blocks; iblock += 2) {
				size_t new_size = (iblock & 2) ? (live_size[iblock] / 2) : (live_size[iblock] + 3000);
				unsigned char* block = rprealloc(live[iblock], new_size);
				if (!block)
					return test_fail("Reallocation of an aligned block failed");
				size_t kept = (new_size < live_size[iblock]) ? new_size : live_size[iblock];
				if (cache_color_check(block, kept, iblock))
					return test_fail("Reallocation of an aligned block lost its content");
				cache_color_fill(block, new_size, iblock);
				live[iblock] = block;
				live_size[iblock] = new_size;
			}
			// Free half of the blocks from another thread, the rest here
			cache_color_free_arg_t free_arg = {live, live_blocks / 2};
			thread_arg targ = {cache_color_free_thread, &free_arg};
			uintptr_t thread = thread_run(&targ);
			for (size_t iblock = live_blocks / 2; iblock < live_blocks; ++iblock) {
				if (cache_color_check(live[iblock], live_size[iblock], iblock))
					return test_fail("Aligned allocations of a medium size overlap");
				rpfree(live[iblock]);
			}
			thread_join(thread);
			// The pages now take the generic free path, blocks of the same sizes must still allocate and free
			for (size_t iblock = 0; iblock < live_blocks; ++iblock) {
				live[iblock] = rpmalloc(sizes[isize]);
				if (!live[iblock])
					return test_fail("Allocation after aligned allocations failed");
				cache_color_fill(live[iblock], sizes[isize], iblock);
			}
			for (size_t iblock = 0; iblock < live_blocks; ++iblock) {
				if (cache_color_check(live[iblock], sizes[isize], iblock))
					return test_fail("Allocations after aligned allocations overlap");
				rpfree(live[iblock]);
			}
		}
	}

#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	for (size_t iblock = 0; iblock < live_blocks; ++iblock) {
		size_t size = 9000 + (iblock * 13);
		unsigned char* block = rpmalloc_heap_aligned_alloc(heap, 4096, size);
		if (!block || ((uintptr_t)block & 4095))
			return test_fail("First class heap aligned allocation of a medium size not aligned");
		cache_color_fill(block, size, iblock);
		live[iblock] = block;
		live_size[iblock] = size;
	}
	for (size_t iblock = 0; iblock < live_blocks; ++iblock) {
		if (cache_color_check(live[iblock], live_size[iblock], iblock))
			return test_fail("First class heap aligned allocations of a medium size overlap");
		if (iblock & 1)
			rpmalloc_heap_free(heap, live[iblock]);
	}
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
#endif

	rpfree(live_size);
	rpfree(live);
	rpfree(blocks);
	rpmalloc_finalize();

	printf("Cache color tests passed\n");

	return 0;
}

typedef struct allocator_thread_arg_t {
	unsigned int loops;
	unsigned int passes;  // max 4096
	unsigned int datasize[32];
	unsigned int num_datasize;  // max 32
	int init_fini_each_loop;
	void** pointers;
	void** crossthread_pointers;
} allocator_thread_arg_t;

static void
allocator_thread(void* argp) {
	allocator_thread_arg_t arg = *(allocator_thread_arg_t*)argp;
	unsigned int iloop = 0;
	unsigned int ipass = 0;
	unsigned int icheck = 0;
	unsigned int id = 0;
	void** addr;
	uint32_t* data;
	unsigned int cursize;
	unsigned int iwait = 0;
	int ret = 0;

	rpmalloc_thread_initialize();

	addr = rpmalloc(sizeof(void*) * arg.passes);
	data = rpmalloc(512 * 1024);
	for (id = 0; id < 512 * 1024 / 4; ++id)
		data[id] = id;

	thread_sleep(1);

	if (arg.init_fini_each_loop)
		rpmalloc_thread_finalize();

	for (iloop = 0; iloop < arg.loops; ++iloop) {
		if (arg.init_fini_each_loop)
			rpmalloc_thread_initialize();

		for (ipass = 0; ipass < arg.passes; ++ipass) {
			cursize = 4 + arg.datasize[(iloop + ipass + iwait) % arg.num_datasize] + ((iloop + ipass) % 1024);

			addr[ipass] = rpmalloc(4 + cursize);
			if (addr[ipass] == 0) {
				ret = test_fail("Allocation failed");
				goto end;
			}

			*(uint32_t*)addr[ipass] = (uint32_t)cursize;
			memcpy(pointer_offset(addr[ipass], 4), data, cursize);

			for (icheck = 0; icheck < ipass; ++icheck) {
				if (addr[icheck] == addr[ipass]) {
					ret = test_fail("Identical pointer returned from allocation");
					goto end;
				}
				if (addr[icheck] < addr[ipass]) {
					if (pointer_offset(addr[icheck], *(uint32_t*)addr[icheck] + 4) > addr[ipass]) {
						ret = test_fail("Invalid pointer inside another block returned from allocation");
						goto end;
					}
				} else if (addr[icheck] > addr[ipass]) {
					if (pointer_offset(addr[ipass], *(uint32_t*)addr[ipass] + 4) > addr[icheck]) {
						ret = test_fail("Invalid pointer inside another block returned from allocation");
						goto end;
					}
				}
			}
		}

		for (ipass = 0; ipass < arg.passes; ++ipass) {
			cursize = *(uint32_t*)addr[ipass];

			if (memcmp(pointer_offset(addr[ipass], 4), data, cursize)) {
				ret = test_fail("Data corrupted");
				goto end;
			}

			rpfree(addr[ipass]);
		}

		if (arg.init_fini_each_loop)
			rpmalloc_thread_finalize();
	}

	if (arg.init_fini_each_loop)
		rpmalloc_thread_initialize();

	rpfree(data);
	rpfree(addr);

	rpmalloc_thread_finalize();

end:
	thread_exit((uintptr_t)ret);
}

#if RPMALLOC_FIRST_CLASS_HEAPS

static void
heap_allocator_thread(void* argp) {
	allocator_thread_arg_t arg = *(allocator_thread_arg_t*)argp;
	unsigned int iloop = 0;
	unsigned int ipass = 0;
	unsigned int icheck = 0;
	unsigned int id = 0;
	void** addr;
	uint32_t* data;
	unsigned int cursize;
	unsigned int iwait = 0;
	int ret = 0;

	rpmalloc_heap_t* outer_heap = rpmalloc_heap_acquire();

	addr = rpmalloc_heap_alloc(outer_heap, sizeof(void*) * arg.passes);
	data = rpmalloc_heap_alloc(outer_heap, 512 * 1024);
	for (id = 0; id < 512 * 1024 / 4; ++id)
		data[id] = id;

	thread_sleep(1);

	for (iloop = 0; iloop < arg.loops; ++iloop) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();

		for (ipass = 0; ipass < arg.passes; ++ipass) {
			cursize = 4 + arg.datasize[(iloop + ipass + iwait) % arg.num_datasize] + ((iloop + ipass) % 1024);

			addr[ipass] = rpmalloc_heap_alloc(heap, 4 + cursize);
			if (addr[ipass] == 0) {
				ret = test_fail("Allocation failed");
				goto end;
			}

			*(uint32_t*)addr[ipass] = (uint32_t)cursize;
			memcpy(pointer_offset(addr[ipass], 4), data, cursize);

			for (icheck = 0; icheck < ipass; ++icheck) {
				if (addr[icheck] == addr[ipass]) {
					ret = test_fail("Identical pointer returned from allocation");
					goto end;
				}
				if (addr[icheck] < addr[ipass]) {
					if (pointer_offset(addr[icheck], *(uint32_t*)addr[icheck] + 4) > addr[ipass]) {
						ret = test_fail("Invalid pointer inside another block returned from allocation");
						goto end;
					}
				} else if (addr[icheck] > addr[ipass]) {
					if (pointer_offset(addr[ipass], *(uint32_t*)addr[ipass] + 4) > addr[icheck]) {
						ret = test_fail("Invalid pointer inside another block returned from allocation");
						goto end;
					}
				}
			}
		}

		for (ipass = 0; ipass < arg.passes; ++ipass) {
			cursize = *(uint32_t*)addr[ipass];

			if (memcmp(pointer_offset(addr[ipass], 4), data, cursize)) {
				ret = test_fail("Data corrupted");
				goto end;
			}
		}

		rpmalloc_heap_calloc(heap, 2, 89273432);

		rpmalloc_heap_free_all(heap);
		rpmalloc_heap_release(heap);
	}

	rpmalloc_heap_calloc(outer_heap, 2, 69273432);

	rpmalloc_heap_free_all(outer_heap);
	rpmalloc_heap_release(outer_heap);

end:
	thread_exit((uintptr_t)ret);
}

#endif

static void
crossallocator_thread(void* argp) {
	allocator_thread_arg_t arg = *(allocator_thread_arg_t*)argp;
	unsigned int iloop = 0;
	unsigned int ipass = 0;
	unsigned int cursize;
	unsigned int iextra = 0;
	int ret = 0;

	rpmalloc_thread_initialize();

	thread_sleep(10);

	size_t next_crossthread = 0;
	size_t end_crossthread = arg.loops * arg.passes;

	void** extra_pointers = rpmalloc(sizeof(void*) * arg.loops * arg.passes);

	for (iloop = 0; iloop < arg.loops; ++iloop) {
		for (ipass = 0; ipass < arg.passes; ++ipass) {
			size_t iarg = (iloop + ipass + iextra++) % arg.num_datasize;
			cursize = arg.datasize[iarg] + ((iloop + ipass) % 439);
			void* first_addr = rpmalloc(cursize);
			if (first_addr == 0) {
				ret = test_fail("Allocation failed");
				goto end;
			}

			iarg = (iloop + ipass + iextra++) % arg.num_datasize;
			cursize = arg.datasize[iarg] + ((iloop + ipass) % 71);
			void* second_addr = rpmalloc(cursize);
			if (second_addr == 0) {
				ret = test_fail("Allocation failed");
				goto end;
			}

			iarg = (iloop + ipass + iextra++) % arg.num_datasize;
			cursize = arg.datasize[iarg] + ((iloop + ipass) % 751);
			void* third_addr = rpmalloc(cursize);
			if (third_addr == 0) {
				ret = test_fail("Allocation failed");
				goto end;
			}

			rpfree(first_addr);
			arg.pointers[iloop * arg.passes + ipass] = second_addr;
			extra_pointers[iloop * arg.passes + ipass] = third_addr;

			while ((next_crossthread < end_crossthread) && arg.crossthread_pointers[next_crossthread]) {
				rpfree(arg.crossthread_pointers[next_crossthread]);
				arg.crossthread_pointers[next_crossthread] = 0;
				++next_crossthread;
			}
		}
	}

	for (iloop = 0; iloop < arg.loops; ++iloop) {
		for (ipass = 0; ipass < arg.passes; ++ipass) {
			rpfree(extra_pointers[(iloop * arg.passes) + ipass]);
		}
	}

	rpfree(extra_pointers);

	while ((next_crossthread < end_crossthread) && !test_failed) {
		if (arg.crossthread_pointers[next_crossthread]) {
			rpfree(arg.crossthread_pointers[next_crossthread]);
			arg.crossthread_pointers[next_crossthread] = 0;
			++next_crossthread;
		} else {
			thread_yield();
		}
	}

end:
	rpmalloc_thread_finalize();

	thread_exit((uintptr_t)ret);
}

static void
initfini_thread(void* argp) {
	allocator_thread_arg_t arg = *(allocator_thread_arg_t*)argp;
	unsigned int iloop;
	unsigned int ipass;
	unsigned int icheck;
	unsigned int id = 0;
	uint32_t* addr[4096];
	uint32_t blocksize[4096];
	char data[8192];
	unsigned int cursize;
	unsigned int max_datasize = 0;
	uint32_t this_size;
	uint32_t check_size;
	int ret = 0;

	for (id = 0; id < sizeof(data); ++id)
		data[id] = (char)id;

	thread_yield();

	if (arg.passes > (sizeof(addr) / sizeof(addr[0])))
		arg.passes = sizeof(addr) / sizeof(addr[0]);

	for (iloop = 0; iloop < arg.loops; ++iloop) {
		rpmalloc_thread_initialize();

		max_datasize = 0;
		for (ipass = 0; ipass < arg.passes; ++ipass) {
			cursize = arg.datasize[(iloop + ipass) % arg.num_datasize] + ((iloop + ipass) % 1024);
			if (cursize > sizeof(data))
				cursize = sizeof(data);
			if (cursize > max_datasize)
				max_datasize = cursize;

			addr[ipass] = rpmalloc(sizeof(uint32_t) + cursize);
			if (addr[ipass] == 0) {
				ret = test_fail("Allocation failed");
				goto end;
			}

			blocksize[ipass] = (uint32_t)cursize;
			addr[ipass][0] = (uint32_t)cursize;
			memcpy(addr[ipass] + 1, data, cursize);

			for (icheck = 0; icheck < ipass; ++icheck) {
				this_size = addr[ipass][0];
				check_size = addr[icheck][0];
				if (this_size != cursize) {
					ret = test_fail("Data corrupted in this block (size)");
					goto end;
				}
				if (check_size != blocksize[icheck]) {
					printf("For %u:%u got previous block size %u (%x) wanted %u (%x)\n", iloop, ipass, check_size,
					       check_size, blocksize[icheck], blocksize[icheck]);
					ret = test_fail("Data corrupted in previous block (size)");
					goto end;
				}
				if (addr[icheck] == addr[ipass]) {
					ret = test_fail("Identical pointer returned from allocation");
					goto end;
				}
				if (addr[icheck] < addr[ipass]) {
					if (pointer_offset(addr[icheck], check_size + sizeof(uint32_t)) > (void*)addr[ipass]) {
						ret = test_fail("Invalid pointer inside another block returned from allocation");
						goto end;
					}
				} else {
					if (pointer_offset(addr[ipass], this_size + sizeof(uint32_t)) > (void*)addr[icheck]) {
						ret = test_fail("Invalid pointer inside another block returned from allocation");
						goto end;
					}
				}
			}
		}

		for (ipass = 0; ipass < arg.passes; ++ipass) {
			cursize = addr[ipass][0];

			if (cursize != blocksize[ipass]) {
				printf("For %u:%u got size %u (%x) wanted %u (%x)\n", iloop, ipass, cursize, cursize, blocksize[ipass],
				       blocksize[ipass]);
				ret = test_fail("Data corrupted (size)");
				goto end;
			}
			if (cursize > max_datasize) {
				printf("For %u:%u got size %u (%x) >= %u\n", iloop, ipass, cursize, cursize, max_datasize);
				ret = test_fail("Data corrupted (size)");
				goto end;
			}
			if (memcmp(addr[ipass] + 1, data, cursize)) {
				ret = test_fail("Data corrupted");
				goto end;
			}

			rpfree(addr[ipass]);
		}

		rpmalloc_thread_finalize();
		thread_yield();
	}

end:
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)ret);
}

static int
test_thread_implementation(void) {
	uintptr_t thread[32];
	uintptr_t threadres[32];
	unsigned int i;
	size_t num_alloc_threads;
	allocator_thread_arg_t arg;

	num_alloc_threads = hardware_threads;
	if (num_alloc_threads < 2)
		num_alloc_threads = 2;
	if (num_alloc_threads > 32)
		num_alloc_threads = 32;

	arg.datasize[0] = 19;
	arg.datasize[1] = 249;
	arg.datasize[2] = 797;
	arg.datasize[3] = 3058;
	arg.datasize[4] = 47892;
	arg.datasize[5] = 173902;
	arg.datasize[6] = 389;
	arg.datasize[7] = 19;
	arg.datasize[8] = 2493;
	arg.datasize[9] = 7979;
	arg.datasize[10] = 3;
	arg.datasize[11] = 79374;
	arg.datasize[12] = 3432;
	arg.datasize[13] = 548;
	arg.datasize[14] = 38934;
	arg.datasize[15] = 234;
	arg.num_datasize = 16;
#if defined(__LLP64__) || defined(__LP64__) || defined(_WIN64)
	arg.loops = test_scale(100);
	arg.passes = test_scale(4000);
#else
	arg.loops = test_scale(30);
	arg.passes = test_scale(1000);
#endif
	arg.init_fini_each_loop = 0;

	thread_arg targ;
	targ.fn = allocator_thread;
	targ.arg = &arg;
	for (i = 0; i < num_alloc_threads; ++i)
		thread[i] = thread_run(&targ);

	thread_sleep(1000);

	for (i = 0; i < num_alloc_threads; ++i)
		threadres[i] = thread_join(thread[i]);

	rpmalloc_finalize();

	for (i = 0; i < num_alloc_threads; ++i) {
		if (threadres[i])
			return -1;
	}

	return 0;
}

static int
test_threaded(void) {
	rpmalloc_config_t config = {0};
	//config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);

	int ret = test_thread_implementation();

	rpmalloc_finalize();

	if (ret == 0)
		printf("Memory threaded tests passed\n");

	return ret;
}

static int
test_crossthread(void) {
	uintptr_t thread[32];
	allocator_thread_arg_t arg[32];
	thread_arg targ[32];

	rpmalloc_config_t config = {0};
	//config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);

	size_t num_alloc_threads = hardware_threads;
	if (num_alloc_threads < 2)
		num_alloc_threads = 2;
	if (num_alloc_threads > 16)
		num_alloc_threads = 16;

	for (unsigned int ithread = 0; ithread < num_alloc_threads; ++ithread) {
		unsigned int iadd = (ithread * (16 + ithread) + ithread) % 128;
#if defined(__LLP64__) || defined(__LP64__) || defined(_WIN64)
		arg[ithread].loops = test_scale(50);
		arg[ithread].passes = test_scale(1024);
#else
		arg[ithread].loops = test_scale(20);
		arg[ithread].passes = test_scale(200);
#endif
		arg[ithread].pointers = rpmalloc(sizeof(void*) * arg[ithread].loops * arg[ithread].passes);
		memset(arg[ithread].pointers, 0, sizeof(void*) * arg[ithread].loops * arg[ithread].passes);
		arg[ithread].datasize[0] = 19 + iadd;
		arg[ithread].datasize[1] = 249 + iadd;
		arg[ithread].datasize[2] = 797 + iadd;
		arg[ithread].datasize[3] = 3 + iadd;
		arg[ithread].datasize[4] = 7923 + iadd;
		arg[ithread].datasize[5] = 344 + iadd;
		arg[ithread].datasize[6] = 3892 + iadd;
		arg[ithread].datasize[7] = 19 + iadd;
		arg[ithread].datasize[8] = 154 + iadd;
		arg[ithread].datasize[9] = 9723 + iadd;
		arg[ithread].datasize[10] = 15543 + iadd;
		arg[ithread].datasize[11] = 32493 + iadd;
		arg[ithread].datasize[12] = 34 + iadd;
		arg[ithread].datasize[13] = 1894 + iadd;
		arg[ithread].datasize[14] = 193 + iadd;
		arg[ithread].datasize[15] = 2893 + iadd;
		arg[ithread].num_datasize = 16;

		targ[ithread].fn = crossallocator_thread;
		targ[ithread].arg = &arg[ithread];
	}

	for (unsigned int ithread = 0; ithread < num_alloc_threads; ++ithread) {
		arg[ithread].crossthread_pointers = arg[(ithread + 1) % num_alloc_threads].pointers;
	}

	for (int iloop = 0; iloop < 32; ++iloop) {
		for (unsigned int ithread = 0; ithread < num_alloc_threads; ++ithread)
			thread[ithread] = thread_run(&targ[ithread]);

		thread_sleep(100);

		for (unsigned int ithread = 0; ithread < num_alloc_threads; ++ithread) {
			if (thread_join(thread[ithread]) != 0)
				return -1;
		}
	}

	for (unsigned int ithread = 0; ithread < num_alloc_threads; ++ithread)
		rpfree(arg[ithread].pointers);

	printf("Memory cross thread free tests passed\n");

	rpmalloc_finalize();

	return 0;
}

static int
test_threadspam(void) {
	uintptr_t thread[64];
	uintptr_t threadres[64];
	unsigned int i, j;
	size_t num_passes, num_alloc_threads;
	allocator_thread_arg_t arg;

	rpmalloc_config_t config = {0};
	//config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);

	num_passes = 100;
	num_alloc_threads = hardware_threads;
	if (num_alloc_threads < 2)
		num_alloc_threads = 2;
#if defined(__LLP64__) || defined(__LP64__) || defined(_WIN64)
	if (num_alloc_threads > 32)
		num_alloc_threads = 32;
#else
	if (num_alloc_threads > 16)
		num_alloc_threads = 16;
#endif

	arg.loops = test_scale(500);
	arg.passes = test_scale(10);
	arg.datasize[0] = 19;
	arg.datasize[1] = 249;
	arg.datasize[2] = 797;
	arg.datasize[3] = 3;
	arg.datasize[4] = 79;
	arg.datasize[5] = 34;
	arg.datasize[6] = 389;
	arg.num_datasize = 7;

	thread_arg targ;
	targ.fn = initfini_thread;
	targ.arg = &arg;
	for (i = 0; i < num_alloc_threads; ++i)
		thread[i] = thread_run(&targ);

	for (j = 0; j < num_passes; ++j) {
		thread_sleep(100);

		for (i = 0; i < num_alloc_threads; ++i) {
			threadres[i] = thread_join(thread[i]);
			if (threadres[i])
				return -1;
			thread[i] = thread_run(&targ);
		}
	}

	thread_sleep(1000);

	for (i = 0; i < num_alloc_threads; ++i)
		threadres[i] = thread_join(thread[i]);

	rpmalloc_finalize();

	for (i = 0; i < num_alloc_threads; ++i) {
		if (threadres[i])
			return -1;
	}

	printf("Memory thread spam tests passed\n");

	return 0;
}

typedef struct thread_exit_heap_arg_t {
	void* block;
	int finalize;
} thread_exit_heap_arg_t;

static void
thread_exit_heap_thread(void* argp) {
	thread_exit_heap_arg_t* arg = argp;
	void* block = rpmalloc(100);
	arg->block = rpmalloc(1000);
	rpfree(block);
	if (arg->finalize)
		rpmalloc_thread_finalize();
}

static int
test_thread_exit_heap(void) {
	// The thread exit destructor releases the heap of a thread that exits without finalizing, for the next
	// thread to reuse. A thread that finalizes first leaves the fallback heap as the destructor value
	rpmalloc_initialize(0);

	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	size_t heap_count = stats.heap_count;

	for (unsigned int ithread = 0; ithread < 16; ++ithread) {
		thread_exit_heap_arg_t arg = {0};
		arg.finalize = (ithread % 4) == 3;
		thread_arg targ;
		targ.fn = thread_exit_heap_thread;
		targ.arg = &arg;
		uintptr_t thread = thread_run(&targ);
		if (!thread)
			return test_fail("Unable to create thread");
		thread_join(thread);
		if (!arg.block)
			return test_fail("Allocation failed");
		rpfree(arg.block);
	}

	rpmalloc_global_statistics(&stats);
	if (stats.heap_count != heap_count)
		return test_fail("Heap of thread exiting without finalize was not released");

	rpmalloc_finalize();

	printf("Thread exit heap tests passed\n");

	return 0;
}

static int
test_first_class_heaps(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS
	uintptr_t thread[32];
	uintptr_t threadres[32];
	unsigned int i;
	size_t num_alloc_threads;
	allocator_thread_arg_t arg[32];
	thread_arg targ[32];

	rpmalloc_config_t config = {0};
	//config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);

	num_alloc_threads = hardware_threads * 2;
	if (num_alloc_threads < 2)
		num_alloc_threads = 2;
	if (num_alloc_threads > 16)
		num_alloc_threads = 16;

	for (i = 0; i < num_alloc_threads; ++i) {
		arg[i].datasize[0] = 19;
		arg[i].datasize[1] = 249;
		arg[i].datasize[2] = 797;
		arg[i].datasize[3] = 3058;
		arg[i].datasize[4] = 47892;
		arg[i].datasize[5] = 173932;
		arg[i].datasize[6] = 389;
		arg[i].datasize[7] = 19;
		arg[i].datasize[8] = 2493;
		arg[i].datasize[9] = 7979;
		arg[i].datasize[10] = 3;
		arg[i].datasize[11] = 79374;
		arg[i].datasize[12] = 3432;
		arg[i].datasize[13] = 548;
		arg[i].datasize[14] = 38934;
		arg[i].datasize[15] = 234;
		arg[i].num_datasize = 16;
#if defined(__LLP64__) || defined(__LP64__) || defined(_WIN64)
		arg[i].loops = test_scale(100);
		arg[i].passes = test_scale(4000);
#else
		arg[i].loops = test_scale(50);
		arg[i].passes = test_scale(1000);
#endif
		arg[i].init_fini_each_loop = 1;

		// targ must outlive the thread, which reads it asynchronously until join below, so it
		// cannot be a per-iteration stack local
		targ[i].fn = heap_allocator_thread;
		if ((i % 2) != 0)
			targ[i].fn = allocator_thread;
		targ[i].arg = &arg[i];

		thread[i] = thread_run(&targ[i]);
	}

	thread_sleep(1000);

	for (i = 0; i < num_alloc_threads; ++i)
		threadres[i] = thread_join(thread[i]);

	rpmalloc_finalize();

	for (i = 0; i < num_alloc_threads; ++i) {
		if (threadres[i])
			return -1;
	}

	printf("First class heap tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
typedef struct heapless_free_arg_t {
	void* block[4];
} heapless_free_arg_t;

static void
heapless_free_thread(void* argp) {
	heapless_free_arg_t* arg = argp;
	// Without a current heap every free is a cross-thread free into pages of other heaps
	rpmalloc_thread_initialize();
	rpmalloc_heap_thread_set_current(0);
	for (unsigned int iblock = 0; iblock < 4; ++iblock)
		rpfree(arg->block[iblock]);
}
#endif

static int
test_first_class_heap_reuse(void) {
	// A released first class heap holding no span is reused by the next acquire instead of a new heap block being
	// mapped, while a released heap still holding blocks is not handed to a first class request
	rpmalloc_initialize(0);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire failed");
	void* block = rpmalloc_heap_alloc(heap, 64);
	void* huge = rpmalloc_heap_alloc(heap, 16 * 1024 * 1024);
	if (!block || !huge)
		return test_fail("Allocation failed");
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
	rpmalloc_heap_t* reused = rpmalloc_heap_acquire();
	if (reused != heap)
		return test_fail("Released first class heap holding no span not reused");
	void* held = rpmalloc_heap_alloc(reused, 64);
	if (!held)
		return test_fail("Allocation failed");

	// Released with a block allocated, the heap is not taken by a first class request
	rpmalloc_heap_release(reused);
	rpmalloc_heap_t* other = rpmalloc_heap_acquire();
	if (other == reused)
		return test_fail("Released first class heap holding blocks reused by a first class request");
	rpmalloc_heap_free_all(other);
	rpmalloc_heap_release(other);
	rpfree(held);

	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	size_t mapped = stats.mapped;
	for (unsigned int icycle = 0; icycle < 1000; ++icycle) {
		rpmalloc_heap_t* cycle_heap = rpmalloc_heap_acquire();
		if (!cycle_heap || !rpmalloc_heap_alloc(cycle_heap, 64))
			return test_fail("Allocation failed");
		rpmalloc_heap_free_all(cycle_heap);
		rpmalloc_heap_release(cycle_heap);
	}
	rpmalloc_global_statistics(&stats);
	// Statistics are only gathered with ENABLE_STATISTICS, then each cycle mapped a heap block
	if (stats.mapped > (mapped + (64 * 1024)))
		return test_fail("First class heap acquire and release cycles mapped new heap blocks");

	// A heap whose blocks were all freed one by one, without free all, holds no live block and is reused with its
	// spans, instead of each cycle taking a new heap and mapping a new span
	heap = rpmalloc_heap_acquire();
	block = rpmalloc_heap_alloc(heap, 64);
	void* medium = rpmalloc_heap_alloc(heap, 20000);
	if (!block || !medium)
		return test_fail("Allocation failed");
	rpfree(block);
	rpmalloc_heap_free(heap, medium);
	rpmalloc_heap_release(heap);
	reused = rpmalloc_heap_acquire();
	if (reused != heap)
		return test_fail("Released first class heap without live blocks not reused");
	rpfree(rpmalloc_heap_alloc(reused, 64));
	rpmalloc_heap_release(reused);
	rpmalloc_global_statistics(&stats);
	mapped = stats.mapped;
	for (unsigned int icycle = 0; icycle < 1000; ++icycle) {
		rpmalloc_heap_t* cycle_heap = rpmalloc_heap_acquire();
		void* cycle_block = cycle_heap ? rpmalloc_heap_alloc(cycle_heap, 64) : 0;
		if (!cycle_block)
			return test_fail("Allocation failed");
		rpfree(cycle_block);
		rpmalloc_heap_release(cycle_heap);
	}
	rpmalloc_global_statistics(&stats);
	if (stats.mapped > (mapped + (64 * 1024)))
		return test_fail("First class heap cycles freeing their blocks one by one mapped new memory");
	rpmalloc_finalize();
	printf("First class heap reuse tests passed\n");
	return 0;
}

#if defined(__linux__)
#include <sys/resource.h>
#endif

#if RPMALLOC_FIRST_CLASS_HEAPS
static long
test_reset_faults(void) {
#if defined(__linux__)
	struct rusage usage;
	getrusage(RUSAGE_SELF, &usage);
	return usage.ru_minflt;
#else
	return 0;
#endif
}
#endif

#if defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
static size_t
test_resident_size(void) {
	char statm[128] = {0};
	int fd = open("/proc/self/statm", O_RDONLY);
	if (fd < 0)
		return 0;
	ssize_t got = read(fd, statm, sizeof(statm) - 1);
	close(fd);
	if (got <= 0)
		return 0;
	char* end = 0;
	strtoull(statm, &end, 10);
	return (size_t)strtoull(end, 0, 10) * (size_t)sysconf(_SC_PAGESIZE);
}

static int
test_trim_pass(rpmalloc_heap_t* heap, const char* name) {
	enum { BLOCK_COUNT = 4096 };
	static unsigned char* block[BLOCK_COUNT];
	const size_t mib = 1024 * 1024;
	size_t total = 0;
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		// 16 B to 256 KiB, every page type
		size_t size = (size_t)16 << (iblock % 15);
		block[iblock] = heap ? rpmalloc_heap_alloc(heap, size) : rpmalloc(size);
		if (!block[iblock])
			return test_fail("Allocation failed");
		memset(block[iblock], 0x5a, size);
		total += size;
	}
	void* huge = heap ? rpmalloc_heap_alloc(heap, 32 * mib) : rpmalloc(32 * mib);
	if (!huge)
		return test_fail("Allocation failed");
	memset(huge, 0x5a, 32 * mib);
	total += 32 * mib;
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		if (heap)
			rpmalloc_heap_free(heap, block[iblock]);
		else
			rpfree(block[iblock]);
	}
	if (heap)
		rpmalloc_heap_free(heap, huge);
	else
		rpfree(huge);
	size_t resident = test_resident_size();
	if (heap)
		rpmalloc_heap_trim(heap);
	else
		rpmalloc_thread_trim();
	size_t trimmed = test_resident_size();
	// Most of the freed memory is released, the heap keeps its metadata and the pages other tests left resident
	if ((resident < trimmed) || ((resident - trimmed) < (total / 2))) {
		printf("%s: resident %zu KiB, after trim %zu KiB, freed %zu KiB\n", name, resident / 1024, trimmed / 1024,
		       total / 1024);
		return test_fail("Trim did not release the memory of free pages");
	}
	// The trimmed pages are reused
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		size_t size = (size_t)16 << (iblock % 15);
		block[iblock] = heap ? rpmalloc_heap_alloc(heap, size) : rpmalloc(size);
		if (!block[iblock])
			return test_fail("Allocation failed");
		memset(block[iblock], iblock & 0xFF, size);
	}
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		size_t size = (size_t)16 << (iblock % 15);
		for (size_t ofs = 0; ofs < size; ofs += 509) {
			if (block[iblock][ofs] != (unsigned char)(iblock & 0xFF))
				return test_fail("Blocks allocated from trimmed pages overlap");
		}
	}
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		if (heap)
			rpmalloc_heap_free(heap, block[iblock]);
		else
			rpfree(block[iblock]);
	}
	return 0;
}
#endif

static int
test_trim(void) {
#if defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// A trim releases the memory of the free pages of a heap and of the cached huge block mappings, with decommit
	// disabled as with decommit enabled, where the free pages within the retain count and decommit window are kept
	for (int disable_decommit = 1; disable_decommit >= 0; --disable_decommit) {
		rpmalloc_config_t config = {0};
		config.disable_decommit = disable_decommit;
		config.unmap_on_finalize = 1;
		if (rpmalloc_initialize_config(0, &config) != 0)
			return test_fail("Initialize failed");
		if (rpmalloc_config()->enable_huge_pages) {
			rpmalloc_finalize();
			printf("Trim test skipped\n");
			break;
		}
#if RPMALLOC_FIRST_CLASS_HEAPS
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		if (!heap)
			return test_fail("Heap acquire failed");
		if (test_trim_pass(heap, "first class heap"))
			return -1;
		rpmalloc_heap_free_all(heap);
		rpmalloc_heap_release(heap);
#endif
		if (test_trim_pass(0, "thread heap"))
			return -1;
		rpmalloc_finalize();
	}
	rpmalloc_config_t config = {0};
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Trim tests passed\n");
#endif
	return 0;
}

#if defined(__linux__)
//! Size of a transparent huge page, 512MiB on systems with 64KiB base pages, 2MiB if not known
static size_t
test_thp_pmd_size(void) {
	size_t thp_size = 2 * 1024 * 1024;
	char buf[64] = {0};
	int fd = open("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size", O_RDONLY);
	if (fd != -1) {
		ssize_t was_read = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (was_read > 0)
			thp_size = (size_t)strtoull(buf, 0, 10);
	}
	return thp_size;
}
#endif

#if defined(__linux__) && RPMALLOC_FIRST_CLASS_HEAPS && !RPMALLOC_TEST_OVERRIDE
//! Read the VmFlags of the mapping holding the address from /proc/self/smaps, returns zero if not found
static int
test_vm_flags(void* address, char* flags, size_t capacity) {
	FILE* file = fopen("/proc/self/smaps", "r");
	if (!file)
		return 0;
	char line[512];
	int in_range = 0;
	int found = 0;
	while (fgets(line, sizeof(line), file)) {
		unsigned long long start = 0;
		unsigned long long end = 0;
		if (sscanf(line, "%llx-%llx ", &start, &end) == 2) {
			in_range = ((uintptr_t)address >= start) && ((uintptr_t)address < end);
			continue;
		}
		if (in_range && !strncmp(line, "VmFlags:", 8)) {
			strncpy(flags, line + 8, capacity - 1);
			flags[capacity - 1] = 0;
			found = 1;
			break;
		}
	}
	fclose(file);
	return found;
}

static int
test_has_vm_flag(const char* flags, const char* flag) {
	char needle[8];
	snprintf(needle, sizeof(needle), " %s", flag);
	return strstr(flags, needle) != 0;
}
#endif

static int
test_heap_huge_pages(void) {
#if defined(__linux__) && RPMALLOC_FIRST_CLASS_HEAPS && !RPMALLOC_TEST_OVERRIDE
	// The huge page mode of a heap advises its huge block mappings at map time, and a cached mapping is only reused
	// for a heap with the same mode. Skipped without transparent huge page support in mode "madvise", or with huge
	// pages larger than the 2MiB huge blocks use, as the 512MiB huge pages of 64KiB base pages
	char thp_state[128] = {0};
	int fd = open("/sys/kernel/mm/transparent_hugepage/enabled", O_RDONLY);
	if (fd >= 0) {
		ssize_t got = read(fd, thp_state, sizeof(thp_state) - 1);
		(void)got;
		close(fd);
	}
	if (!strstr(thp_state, "[madvise]") || (test_thp_pmd_size() > (2 * 1024 * 1024))) {
		printf("Heap huge pages test skipped\n");
		return 0;
	}
	rpmalloc_config_t config = {0};
	rpmalloc_initialize_config(0, &config);
	if (rpmalloc_config()->enable_huge_pages || rpmalloc_config()->enable_thp) {
		rpmalloc_finalize();
		printf("Heap huge pages test skipped\n");
		return 0;
	}
	const size_t mib = 1024 * 1024;
	char flags[256];
	rpmalloc_heap_t* huge_heap = rpmalloc_heap_acquire();
	rpmalloc_heap_t* default_heap = rpmalloc_heap_acquire();
	rpmalloc_heap_t* small_heap = rpmalloc_heap_acquire();
	if (!huge_heap || !default_heap || !small_heap)
		return test_fail("Heap acquire failed");
	rpmalloc_heap_set_huge_pages(huge_heap, RPMALLOC_HUGE_PAGES_ON);
	rpmalloc_heap_set_huge_pages(small_heap, RPMALLOC_HUGE_PAGES_OFF);

	void* block = rpmalloc_heap_alloc(huge_heap, 16 * mib);
	if (!block)
		return test_fail("Allocation failed");
	if (!test_vm_flags(block, flags, sizeof(flags)))
		return test_fail("Mapping of huge block not found");
	if (!test_has_vm_flag(flags, "hg"))
		return test_fail("Huge block of a heap with huge pages on not advised");
	// Huge blocks get huge pages by default in mode "madvise", also without enable_thp
	void* plain = rpmalloc_heap_alloc(default_heap, 16 * mib);
	if (!plain || !test_vm_flags(plain, flags, sizeof(flags)))
		return test_fail("Allocation failed");
	if (!test_has_vm_flag(flags, "hg"))
		return test_fail("Huge block of a heap with the default mode not advised");
	rpmalloc_heap_free(default_heap, plain);

#if !(defined(HUGE_CACHE_SLOT_COUNT) && (HUGE_CACHE_SLOT_COUNT == 0))
	// The cached mapping advised for huge pages is not reused by a heap with huge pages off, and is by one with them on
	rpmalloc_heap_free(huge_heap, block);
	void* other = rpmalloc_heap_alloc(small_heap, 16 * mib);
	if (!other)
		return test_fail("Allocation failed");
	if (other == block)
		return test_fail("Cached huge page mapping reused by a heap with huge pages off");
	if (!test_vm_flags(other, flags, sizeof(flags)) || test_has_vm_flag(flags, "hg"))
		return test_fail("Huge block of a heap with huge pages off advised");
	void* again = rpmalloc_heap_alloc(huge_heap, 16 * mib);
	if (again != block)
		return test_fail("Cached huge page mapping not reused by a heap with huge pages on");
	// Nor is a cached mapping without huge pages reused by a heap with them on
	rpmalloc_heap_free(small_heap, other);
	void* back = rpmalloc_heap_alloc(huge_heap, 16 * mib);
	if (!back)
		return test_fail("Allocation failed");
	if (back == other)
		return test_fail("Cached mapping without huge pages reused by a heap with huge pages on");
	if (!test_vm_flags(back, flags, sizeof(flags)) || !test_has_vm_flag(flags, "hg"))
		return test_fail("Huge block of a heap with huge pages on not advised");
#endif
	rpmalloc_heap_free_all(huge_heap);
	rpmalloc_heap_free_all(default_heap);
	rpmalloc_heap_free_all(small_heap);
	rpmalloc_heap_release(huge_heap);
	rpmalloc_heap_release(default_heap);
	rpmalloc_heap_release(small_heap);
	rpmalloc_finalize();
	printf("Heap huge pages tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
//! Regions mapped by the counting memory interface of the heap configuration test
#define HEAP_CONFIG_REGION_MAX 1024
static uintptr_t heap_config_region[HEAP_CONFIG_REGION_MAX][2];
static atomic_int heap_config_region_count;
static atomic_int heap_config_map_count;
static atomic_int heap_config_unmap_count;

static void*
heap_config_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	size_t total = size + alignment;
	void* ptr = mmap(0, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (ptr == MAP_FAILED)
		return 0;
	uintptr_t address = (uintptr_t)ptr;
	uintptr_t aligned = alignment ? ((address + alignment - 1) & ~(uintptr_t)(alignment - 1)) : address;
	*offset = aligned - address;
	*mapped_size = total;
	int iregion = atomic_fetch_add(&heap_config_region_count, 1);
	if (iregion < HEAP_CONFIG_REGION_MAX) {
		heap_config_region[iregion][0] = address;
		heap_config_region[iregion][1] = address + total;
	}
	atomic_fetch_add(&heap_config_map_count, 1);
	return (void*)aligned;
}

static void
heap_config_unmap(void* address, size_t offset, size_t mapped_size) {
	uintptr_t start = (uintptr_t)address - offset;
	// The kernel can map the range again for other heaps, it is no longer a region of the interface
	int count = atomic_load(&heap_config_region_count);
	for (int iregion = 0; (iregion < count) && (iregion < HEAP_CONFIG_REGION_MAX); ++iregion) {
		if (heap_config_region[iregion][0] == start)
			heap_config_region[iregion][0] = heap_config_region[iregion][1] = 0;
	}
	munmap((void*)start, mapped_size);
	atomic_fetch_add(&heap_config_unmap_count, 1);
}

static atomic_int heap_config_commit_count;
static atomic_int heap_config_decommit_count;

static int
heap_config_commit(void* address, size_t size) {
	(void)sizeof(address);
	(void)sizeof(size);
	atomic_fetch_add(&heap_config_commit_count, 1);
	return 0;
}

static int
heap_config_decommit(void* address, size_t size) {
	atomic_fetch_add(&heap_config_decommit_count, 1);
	// Keeps the content readable, as a custom interface may
	return madvise(address, size, MADV_FREE) ? 1 : 0;
}

//! Whether the block was mapped by the counting memory interface
static int
heap_config_inside(void* block) {
	int count = atomic_load(&heap_config_region_count);
	for (int iregion = 0; (iregion < count) && (iregion < HEAP_CONFIG_REGION_MAX); ++iregion) {
		if (((uintptr_t)block >= heap_config_region[iregion][0]) && ((uintptr_t)block < heap_config_region[iregion][1]))
			return 1;
	}
	return 0;
}

static atomic_int heap_config_thread_inside;

static void
heap_config_thread(void* argp) {
	(void)sizeof(argp);
	rpmalloc_thread_initialize();
	static const size_t size[] = {16, 1000, 20000, 200000};
	for (int iloop = 0; iloop < 64; ++iloop) {
		for (size_t isize = 0; isize < sizeof(size) / sizeof(size[0]); ++isize) {
			void* block = rpmalloc(size[isize]);
			if (!block || heap_config_inside(block))
				atomic_store(&heap_config_thread_inside, 1);
			rpfree(block);
		}
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}

//! Find the mapping holding the address in the process memory maps, its permissions and name
//! Count the mappings of the process
static int
test_maps_count(void) {
	FILE* file = fopen("/proc/self/maps", "r");
	if (!file)
		return 0;
	int count = 0;
	char line[512];
	while (fgets(line, sizeof(line), file))
		++count;
	fclose(file);
	return count;
}

static int
test_maps_find(uintptr_t address, uintptr_t* start, uintptr_t* end, char* perms, char* name, size_t name_capacity) {
	FILE* file = fopen("/proc/self/maps", "r");
	if (!file)
		return 0;
	char line[512];
	int found = 0;
	while (fgets(line, sizeof(line), file)) {
		unsigned long from = 0, to = 0;
		char mode[8] = {0};
		int consumed = 0;
		if (sscanf(line, "%lx-%lx %7s %*s %*s %*s%n", &from, &to, mode, &consumed) < 3)
			continue;
		if ((address < from) || (address >= to))
			continue;
		const char* label = line + consumed;
		while (*label == ' ')
			++label;
		strncpy(name, label, name_capacity - 1);
		name[name_capacity - 1] = 0;
		char* newline = strchr(name, '\n');
		if (newline)
			*newline = 0;
		strcpy(perms, mode);
		*start = from;
		*end = to;
		found = 1;
		break;
	}
	fclose(file);
	return found;
}

//! Whether the kernel names anonymous mappings
static int
test_anon_names_supported(void) {
	size_t size = 4096;
	void* ptr = mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (ptr == MAP_FAILED)
		return 0;
	int ok = (prctl(0x53564d41, 0, (uintptr_t)ptr, size, (uintptr_t)"rpmalloc-probe") == 0);
	munmap(ptr, size);
	return ok;
}
#endif

static int
test_heap_config(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// A heap acquired with a memory interface maps its spans and huge blocks with it, other heaps never take its
	// memory, its huge blocks bypass the huge block cache, and a released heap still holding memory is never handed
	// to a thread and is unmapped with its interface at finalize
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	atomic_store(&heap_config_thread_inside, 0);

	rpmalloc_interface_t partial = {0};
	partial.memory_map = heap_config_map;
	rpmalloc_heap_config_t heap_config = {&partial, 0};
	errno = 0;
	if (rpmalloc_heap_acquire_ex(&heap_config) || (errno != EINVAL))
		return test_fail("Heap acquired with a memory interface without memory_unmap");

	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_unmap = heap_config_unmap;
	heap_config.memory_interface = &memory_interface;
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
	if (!heap)
		return test_fail("Heap acquire with configuration failed");
	const size_t mib = 1024 * 1024;
	static const size_t size[] = {16, 1000, 20000, 200000, 3 * 1024 * 1024, 64 * 1024 * 1024};
	void* block[sizeof(size) / sizeof(size[0])];
	for (size_t isize = 0; isize < sizeof(size) / sizeof(size[0]); ++isize) {
		block[isize] = rpmalloc_heap_alloc(heap, size[isize]);
		if (!block[isize])
			return test_fail("Allocation from configured heap failed");
		memset(block[isize], 0x5a, size[isize]);
		if (!heap_config_inside(block[isize]))
			return test_fail("Block of configured heap not mapped by its memory interface");
	}
	void* plain = rpmalloc(1000);
	if (!plain || heap_config_inside(plain))
		return test_fail("Thread heap block mapped by the memory interface of a configured heap");
	rpfree(plain);

	// A huge block is unmapped when freed, not kept in the huge block cache, and grows within the interface
	int unmapped = atomic_load(&heap_config_unmap_count);
	rpmalloc_heap_free(heap, block[5]);
	if (atomic_load(&heap_config_unmap_count) != unmapped + 1)
		return test_fail("Huge block of configured heap not unmapped with its memory interface");
	block[5] = rpmalloc_heap_alloc(heap, 32 * mib);
	if (!block[5] || !heap_config_inside(block[5]))
		return test_fail("Huge block of configured heap not mapped by its memory interface");
	memset(block[5], 0x11, 32 * mib);
	block[5] = rpmalloc_heap_realloc(heap, block[5], 160 * mib, 0);
	if (!block[5] || !heap_config_inside(block[5]) || (((unsigned char*)block[5])[32 * mib - 1] != 0x11))
		return test_fail("Huge block of configured heap not grown within its memory interface");
	void* other = rpmalloc(32 * mib);
	if (!other || heap_config_inside(other))
		return test_fail("Huge block mapped by the memory interface of a configured heap reused");
	rpfree(other);

	rpmalloc_heap_free_all(heap);
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of configured heap not unmapped by free all");
	rpmalloc_heap_release(heap);

	// A released configured heap holding no memory is reused as a heap without configuration
	rpmalloc_heap_t* reused = rpmalloc_heap_acquire();
	void* reused_block = rpmalloc_heap_alloc(reused, 1000);
	if (!reused_block || heap_config_inside(reused_block))
		return test_fail("Heap reused after configured heap mapped by its memory interface");
	rpmalloc_heap_free_all(reused);
	rpmalloc_heap_release(reused);

	// A configured heap reusing a released heap without blocks that still holds spans of the global memory interface
	// unmaps them and maps its own with its interface
	rpmalloc_heap_t* cached = rpmalloc_heap_acquire();
	void* cached_block = rpmalloc_heap_alloc(cached, 1000);
	if (!cached_block || heap_config_inside(cached_block))
		return test_fail("Allocation from heap without configuration failed");
	rpmalloc_heap_free(cached, cached_block);
	rpmalloc_heap_release(cached);
	heap = rpmalloc_heap_acquire_ex(&heap_config);
	if (heap != cached)
		return test_fail("Released heap without blocks not reused by the next configured heap");
	void* configured_block = rpmalloc_heap_alloc(heap, 1000);
	if (!configured_block || !heap_config_inside(configured_block))
		return test_fail("Configured heap reusing a heap with spans allocated outside its memory interface");
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of configured heap not unmapped by free all");

	// A configured heap whose blocks were all freed unmaps its memory with its interface on release, and its
	// configuration entry is recycled
	for (int iheap = 0; iheap < 50; ++iheap) {
		heap = rpmalloc_heap_acquire_ex(&heap_config);
		if (!heap)
			return test_fail("Heap acquire with configuration failed");
		void* freed[3] = {rpmalloc_heap_alloc(heap, 1000), rpmalloc_heap_alloc(heap, 200000),
		                  rpmalloc_heap_alloc(heap, 4 * mib)};
		for (int ifreed = 0; ifreed < 3; ++ifreed) {
			if (!freed[ifreed] || !heap_config_inside(freed[ifreed]))
				return test_fail("Allocation from configured heap failed");
			rpmalloc_heap_free(heap, freed[ifreed]);
		}
		rpmalloc_heap_release(heap);
		if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
			return test_fail("Memory of released configured heap without blocks not unmapped on release");
	}

	// A heap with an interface that commits and decommits commits its pages with it as they are used, decommits them
	// with it on trim, and does not take decommitted pages as zero filled. With decommit disabled, as in a build with
	// ENABLE_DECOMMIT=0, it commits and decommits nothing
	{
		int decommit = !rpmalloc_config()->disable_decommit;
		rpmalloc_interface_t commit_interface = memory_interface;
		commit_interface.memory_commit = heap_config_commit;
		commit_interface.memory_decommit = heap_config_decommit;
		rpmalloc_heap_config_t commit_config = {&commit_interface, 0};
		rpmalloc_heap_t* commit_heap = rpmalloc_heap_acquire_ex(&commit_config);
		if (!commit_heap)
			return test_fail("Heap acquire with configuration failed");
		int commits = atomic_load(&heap_config_commit_count);
		void* blocks[64];
		for (int iblock = 0; iblock < 64; ++iblock) {
			blocks[iblock] = rpmalloc_heap_alloc(commit_heap, 200000);
			if (!blocks[iblock] || !heap_config_inside(blocks[iblock]))
				return test_fail("Allocation from configured heap failed");
			memset(blocks[iblock], 0x77, 200000);
		}
		if (decommit && (atomic_load(&heap_config_commit_count) == commits))
			return test_fail("Pages of configured heap not committed with its memory interface");
		for (int iblock = 0; iblock < 64; ++iblock)
			rpmalloc_heap_free(commit_heap, blocks[iblock]);
		int decommits = atomic_load(&heap_config_decommit_count);
		rpmalloc_heap_trim(commit_heap);
		if (decommit && (atomic_load(&heap_config_decommit_count) == decommits))
			return test_fail("Pages of configured heap not decommitted with its memory interface");
		for (int iblock = 0; iblock < 64; ++iblock) {
			unsigned char* zeroed = rpmalloc_heap_calloc(commit_heap, 1, 200000);
			if (!zeroed)
				return test_fail("Allocation from configured heap failed");
			for (size_t ibyte = 0; ibyte < 200000; ibyte += 4093) {
				if (zeroed[ibyte])
					return test_fail("Zeroed block of configured heap holds old content");
			}
			blocks[iblock] = zeroed;
		}
		rpmalloc_heap_free_all(commit_heap);
		rpmalloc_heap_release(commit_heap);
	}

	// A released configured heap holding memory is never handed to a thread. Once its blocks are freed, the next
	// collect sweeps it, unmapping its memory, and the next acquire reuses it
	heap = rpmalloc_heap_acquire_ex(&heap_config);
	void* kept = rpmalloc_heap_alloc(heap, 1000);
	void* kept_huge = rpmalloc_heap_alloc(heap, 16 * mib);
	if (!kept || !kept_huge || !heap_config_inside(kept) || !heap_config_inside(kept_huge))
		return test_fail("Allocation from configured heap failed");
	rpmalloc_heap_release(heap);
	thread_arg targ;
	targ.fn = heap_config_thread;
	targ.arg = 0;
	uintptr_t thread[8];
	for (int ithread = 0; ithread < 8; ++ithread)
		thread[ithread] = thread_run(&targ);
	for (int ithread = 0; ithread < 8; ++ithread)
		thread_join(thread[ithread]);
	if (atomic_load(&heap_config_thread_inside))
		return test_fail("Released configured heap handed to a thread");
	// The huge block freed after its heap is released is still unmapped with the interface
	unmapped = atomic_load(&heap_config_unmap_count);
	rpfree(kept_huge);
	if (atomic_load(&heap_config_unmap_count) != unmapped + 1)
		return test_fail("Huge block of released configured heap not unmapped with its memory interface");
	rpfree(kept);
	rpmalloc_thread_collect();
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of released configured heap not unmapped by a sweep after its last free");
	reused = rpmalloc_heap_acquire();
	if (reused != heap)
		return test_fail("Released configured heap not reused after a sweep found its blocks freed");
	rpmalloc_heap_release(reused);
	rpmalloc_finalize();
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of released configured heap not unmapped at finalize");

	// A heap with a page name names its mappings, the other heaps keep the global name
	if (test_anon_names_supported()) {
		rpmalloc_initialize(0);
		rpmalloc_heap_config_t name_config = {0, "rpmalloc-heap-config-test"};
		heap = rpmalloc_heap_acquire_ex(&name_config);
		void* named[2] = {rpmalloc_heap_alloc(heap, 1000), rpmalloc_heap_alloc(heap, 16 * mib)};
		plain = rpmalloc(1000);
		uintptr_t start, end;
		char perms[8], name[256];
		for (int inamed = 0; inamed < 2; ++inamed) {
			if (!named[inamed] ||
			    !test_maps_find((uintptr_t)named[inamed], &start, &end, perms, name, sizeof(name)))
				return test_fail("Mapping of named heap block not found");
			if (!strstr(name, "rpmalloc-heap-config-test"))
				return test_fail("Mapping of configured heap not named");
		}
		if (!plain || !test_maps_find((uintptr_t)plain, &start, &end, perms, name, sizeof(name)))
			return test_fail("Mapping of thread heap block not found");
		if (strstr(name, "rpmalloc-heap-config-test"))
			return test_fail("Mapping of thread heap named by configured heap");
		rpfree(plain);
		rpmalloc_heap_free_all(heap);
		rpmalloc_heap_release(heap);
		rpmalloc_finalize();
	}
	printf("Heap config tests passed\n");
#endif
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
static void
test_initialize_unmapped(void);
#endif

#if RPMALLOC_FIRST_CLASS_HEAPS
typedef struct heap_switch_release_arg_t {
	const rpmalloc_heap_config_t* config;
	int finalize;
	int fill;
	const char* failure;
} heap_switch_release_arg_t;

static void
heap_switch_release_thread(void* argp) {
	heap_switch_release_arg_t* arg = argp;
	rpmalloc_thread_initialize();
#if defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	static const size_t size[] = {16, 1000, 20000, 200000};
	enum { SWITCH_BLOCKS = 64 };
	static void* block[sizeof(size) / sizeof(size[0])][SWITCH_BLOCKS];
	for (int icycle = 0; arg->config && (icycle < 4); ++icycle) {
		rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire_ex(arg->config));
		for (size_t isize = 0; isize < sizeof(size) / sizeof(size[0]); ++isize) {
			for (int iblock = 0; iblock < SWITCH_BLOCKS; ++iblock) {
				block[isize][iblock] = rpmalloc(size[isize]);
				if (!block[isize][iblock] || !heap_config_inside(block[isize][iblock])) {
					arg->failure = "Allocation from configured heap set as thread heap failed";
					return;
				}
			}
		}
		for (size_t isize = 0; isize < sizeof(size) / sizeof(size[0]); ++isize) {
			for (int iblock = 0; iblock < SWITCH_BLOCKS; ++iblock)
				rpfree(block[isize][iblock]);
		}
		rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
		if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count)) {
			arg->failure = "Memory of configured heap without blocks not unmapped when switched away from";
			return;
		}
	}
#endif
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	rpmalloc_heap_thread_set_current(heap);
	rpfree(rpmalloc(1000));
	rpfree(rpmalloc(20000));
	rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
	rpmalloc_heap_t* reused = rpmalloc_heap_acquire();
	if (reused != heap)
		arg->failure = "First class heap without blocks switched away from not reused by the next acquire";
	rpmalloc_heap_release(reused);
	rpmalloc_thread_finalize();
}

#if RPMALLOC_TEST_YIELD_POINTS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
extern atomic_uint rpmalloc_test_pending_push_delay_ms;

static void
heap_switch_window_free_thread(void* argp) {
	rpfree(argp);
}

//! Another thread frees the only used block of a page of the configured heap set as the thread heap, and is held
//  after it queued the page, before it pushes the page to the pending list of the heap. The thread then switches
//  heap or finalizes, releasing the heap while the page counts no used block outside its thread free list, and
//  sweeps the retired heap while the other thread is still held. With fill set the thread first fills the queued
//  page, taking the freed block back, so the page is full and still queued, and frees every block of the heap from
//  its next heap before the sweep
static void
heap_switch_window_thread(void* argp) {
	heap_switch_release_arg_t* arg = argp;
	enum { FILL_BLOCKS = 64 };
	void* fill[FILL_BLOCKS];
	rpmalloc_thread_initialize();
	// Each collect sweeps one retired heap, the heaps of the earlier runs are unmapped before this heap is retired
	for (int icollect = 0; icollect < 4; ++icollect)
		rpmalloc_thread_collect();
	rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire_ex(arg->config));
	void* block = rpmalloc(3000);
	if (!block || !heap_config_inside(block)) {
		arg->failure = "Allocation from configured heap set as thread heap failed";
		return;
	}
	atomic_store(&rpmalloc_test_pending_push_delay_ms, 500);
	thread_arg targ;
	targ.fn = heap_switch_window_free_thread;
	targ.arg = block;
	uintptr_t thread = thread_run(&targ);
	if (!thread) {
		arg->failure = "Failed to start thread in heap switch release test";
		return;
	}
	// The other thread takes the delay when it is held in the push
	for (int iwait = 0; atomic_load(&rpmalloc_test_pending_push_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int unmapped = atomic_load(&heap_config_unmap_count);
	for (int iblock = 0; arg->fill && (iblock < FILL_BLOCKS); ++iblock)
		fill[iblock] = rpmalloc(3000);
	if (!arg->finalize)
		rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
	for (int iblock = 0; arg->fill && (iblock < FILL_BLOCKS); ++iblock)
		rpfree(fill[iblock]);
	rpmalloc_thread_finalize();
	for (int icollect = 0; icollect < 4; ++icollect)
		rpmalloc_thread_collect();
	if (atomic_load(&heap_config_unmap_count) != unmapped)
		arg->failure = "Memory of configured heap unmapped while a free of its last used block was held";
	thread_join(thread);
}
#endif
#endif

static int
test_heap_switch_release(void) {
	// A heap switched away from with rpmalloc_heap_thread_set_current is released as rpmalloc_heap_release does: a
	// configured heap whose blocks are all freed unmaps its memory through its interface, and a first class heap whose
	// blocks are all freed is reused by the next acquire. A page queued by a free of its last used block that is not
	// yet pushed to the pending list of the heap is live, the freeing thread still writes the page and reads the heap,
	// also once the heap filled the page again and its blocks were freed
#if RPMALLOC_FIRST_CLASS_HEAPS
#if !RPMALLOC_TEST_OVERRIDE
	test_initialize_unmapped();
#else
	rpmalloc_initialize(0);
#endif
	heap_switch_release_arg_t arg = {0, 0, 0, 0};
#if defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_unmap = heap_config_unmap;
	rpmalloc_heap_config_t heap_config = {&memory_interface, 0};
	arg.config = &heap_config;
#endif
	thread_arg targ;
	targ.fn = heap_switch_release_thread;
	targ.arg = &arg;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in heap switch release test");
	thread_join(thread);
	if (arg.failure)
		return test_fail(arg.failure);

#if RPMALLOC_TEST_YIELD_POINTS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	for (int mode = 0; mode < 3; ++mode) {
		arg.finalize = (mode == 1);
		arg.fill = (mode == 2);
		targ.fn = heap_switch_window_thread;
		thread = thread_run(&targ);
		if (!thread)
			return test_fail("Failed to start thread in heap switch release test");
		thread_join(thread);
		if (arg.failure)
			return test_fail(arg.failure);
	}
	// The heap of the last run stays retired until a sweep after the held free
	rpmalloc_thread_collect();
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of retired configured heap not unmapped by a sweep after its last free");
#endif
	rpmalloc_finalize();
#if defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of released configured heap not unmapped at finalize");
#endif
	printf("Heap switch release tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
enum {
	SWEEP_RELEASERS = 2,
	SWEEP_FREERS = 4,
	SWEEP_MAX_ROUNDS = 64,
	SWEEP_FULL_BLOCKS = 1024,
	SWEEP_SMALL_BLOCKS = 1500,
	SWEEP_BLOCKS = SWEEP_SMALL_BLOCKS + 64,
	SWEEP_SLOTS = SWEEP_RELEASERS * SWEEP_MAX_ROUNDS * SWEEP_BLOCKS
};

typedef struct heap_sweep_test_t {
	const rpmalloc_heap_config_t* config;
	unsigned int rounds;
	//! Blocks of released heaps handed to the freeing threads, each slot set once by a releasing thread
	atomic_uintptr_t slot[SWEEP_SLOTS];
	atomic_uint slot_reserved;
	atomic_uint slot_claimed;
	unsigned int slot_count;
	atomic_int failed;
} heap_sweep_test_t;

static heap_sweep_test_t heap_sweep_test;

static size_t
heap_sweep_size(size_t iblock) {
	return (iblock < SWEEP_SMALL_BLOCKS) ? 64 : ((iblock & 1) ? 3000 : 20000);
}

//! Whether the block is handed to the freeing threads. The first 64 byte blocks fill pages that are full when the heap
//  is released, the other blocks share partly used pages with blocks the releasing thread frees itself
static int
heap_sweep_handed(size_t iblock) {
	return (iblock < SWEEP_FULL_BLOCKS) || (iblock % 3);
}

//! Releases configured heaps holding blocks, after freeing some of them itself, and hands the rest to the freeing
//  threads, each block holding its index and a fill of it. Each release sweeps a retired heap
static void
heap_sweep_release_thread(void* argp) {
	heap_sweep_test_t* test = argp;
	void** block = rpmalloc(sizeof(void*) * SWEEP_BLOCKS);
	if (!block) {
		atomic_store(&test->failed, 1);
		return;
	}
	unsigned int handed = 0;
	for (size_t iblock = 0; iblock < SWEEP_BLOCKS; ++iblock)
		handed += heap_sweep_handed(iblock) ? 1 : 0;
	for (unsigned int iround = 0; iround < test->rounds; ++iround) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(test->config);
		unsigned int first = atomic_fetch_add(&test->slot_reserved, handed);
		for (size_t iblock = 0; iblock < SWEEP_BLOCKS; ++iblock) {
			size_t size = heap_sweep_size(iblock);
			block[iblock] = heap ? rpmalloc_heap_alloc(heap, size) : 0;
			if (!block[iblock] || (!iblock && !heap_config_inside(block[iblock]))) {
				// The freeing threads take a null slot as a failure and stop waiting for it
				atomic_store(&test->failed, 1);
				break;
			}
			*(uint64_t*)block[iblock] = iblock;
			memset((char*)block[iblock] + sizeof(uint64_t), (int)(iblock & 0xFF), size - sizeof(uint64_t));
		}
		if (atomic_load(&test->failed))
			break;
		for (size_t iblock = 0; iblock < SWEEP_BLOCKS; ++iblock) {
			if (!heap_sweep_handed(iblock))
				rpmalloc_heap_free(heap, block[iblock]);
		}
		rpmalloc_heap_release(heap);
		for (size_t iblock = 0; iblock < SWEEP_BLOCKS; ++iblock) {
			if (heap_sweep_handed(iblock))
				atomic_store(&test->slot[first++], (uintptr_t)block[iblock]);
		}
	}
	rpfree(block);
	rpmalloc_thread_finalize();
}

//! Frees the blocks handed over in the order the releasing threads reserved them, checking their content first, and
//  collects every 64 frees, sweeping a retired heap
static void
heap_sweep_free_thread(void* argp) {
	heap_sweep_test_t* test = argp;
	unsigned int freed = 0;
	while (!atomic_load(&test->failed)) {
		unsigned int islot = atomic_fetch_add(&test->slot_claimed, 1);
		if (islot >= test->slot_count)
			break;
		uintptr_t value;
		while (!(value = atomic_load(&test->slot[islot])) && !atomic_load(&test->failed))
			thread_yield();
		unsigned char* data = (unsigned char*)value;
		if (!data)
			break;
		uint64_t iblock = *(uint64_t*)data;
		size_t size = (iblock < SWEEP_BLOCKS) ? heap_sweep_size((size_t)iblock) : 0;
		for (size_t ibyte = sizeof(uint64_t); size && (ibyte < size); ibyte += 61) {
			if (data[ibyte] != (unsigned char)(iblock & 0xFF))
				size = 0;
		}
		if (!size || (data[size - 1] != (unsigned char)(iblock & 0xFF))) {
			atomic_store(&test->failed, 2);
			break;
		}
		rpfree(data);
		if (!(++freed % 64))
			rpmalloc_thread_collect();
	}
	rpmalloc_thread_finalize();
}
#endif

static int
test_heap_retired_sweep(void) {
	// Configured heaps released holding blocks are retired, and swept by the releases and the thread collect and
	// trim calls for the blocks other threads free: a heap left with no live block has its memory unmapped through
	// its interface and is reused. Releasing threads release heaps while freeing threads free their blocks into full
	// pages and partly used pages and collect, and new heaps take the swept ones, so a heap unmapped while a block of
	// it was live, or a free into it after it was unmapped, shows as changed content or a crash
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// Each retired heap keeps a span of each page type, 512MiB of address space as the counting interface maps them
	if (sizeof(void*) < 8) {
		printf("Retired heap sweep test skipped (address space)\n");
		return 0;
	}
	test_initialize_unmapped();
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_unmap = heap_config_unmap;
	rpmalloc_heap_config_t heap_config = {&memory_interface, 0};

	heap_sweep_test_t* test = &heap_sweep_test;
	memset(test, 0, sizeof(*test));
	test->config = &heap_config;
	test->rounds = test_scale(SWEEP_MAX_ROUNDS);
	unsigned int handed = 0;
	for (size_t iblock = 0; iblock < SWEEP_BLOCKS; ++iblock)
		handed += heap_sweep_handed(iblock) ? 1 : 0;
	test->slot_count = SWEEP_RELEASERS * test->rounds * handed;

	thread_arg targ[SWEEP_RELEASERS + SWEEP_FREERS];
	uintptr_t thread[SWEEP_RELEASERS + SWEEP_FREERS];
	for (int ithread = 0; ithread < SWEEP_RELEASERS + SWEEP_FREERS; ++ithread) {
		targ[ithread].fn = (ithread < SWEEP_RELEASERS) ? heap_sweep_release_thread : heap_sweep_free_thread;
		targ[ithread].arg = test;
		thread[ithread] = thread_run(&targ[ithread]);
		if (!thread[ithread])
			return test_fail("Failed to start thread in retired heap sweep test");
	}
	for (int ithread = 0; ithread < SWEEP_RELEASERS + SWEEP_FREERS; ++ithread)
		thread_join(thread[ithread]);
	if (atomic_load(&test->failed) == 1)
		return test_fail("Allocation from configured heap failed in retired heap sweep test");
	if (atomic_load(&test->failed))
		return test_fail("Block of a retired configured heap changed before it was freed");

	// Every block is freed, a collect per retired heap sweeps them all
	for (unsigned int iheap = 0; iheap <= SWEEP_RELEASERS * test->rounds; ++iheap)
		rpmalloc_thread_collect();
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of retired configured heaps not unmapped by sweeps once their blocks were freed");
	rpmalloc_finalize();
	printf("Retired heap sweep tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
enum { RELEASE_SWEEP_HEAPS = 8 };

typedef struct heap_release_sweep_arg_t {
	const rpmalloc_heap_config_t* config;
	void* block;
} heap_release_sweep_arg_t;

//! Takes a configured heap as its thread heap and exits holding a block of it, retiring the heap
static void
heap_release_sweep_exit_thread(void* argp) {
	heap_release_sweep_arg_t* arg = argp;
	rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire_ex(arg->config));
	arg->block = rpmalloc(1000);
}

//! Exits with a thread heap of its own, releasing it
static void
heap_release_sweep_plain_thread(void* argp) {
	(void)sizeof(argp);
	rpfree(rpmalloc(1000));
}
#endif

static int
test_heap_retired_release_sweep(void) {
	// Every heap release sweeps a retired heap, also a release by a switch of the thread heap and by a thread exit:
	// configured heaps retired holding a block, by switching the thread heap to null and by thread exit, are unmapped
	// once their blocks are freed by the sweeps of later switches and thread exits, with no collect call
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// Each retired heap keeps a span of each page type, 512MiB of address space as the counting interface maps them
	if (sizeof(void*) < 8) {
		printf("Retired heap release sweep test skipped (address space)\n");
		return 0;
	}
	test_initialize_unmapped();
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_unmap = heap_config_unmap;
	rpmalloc_heap_config_t heap_config = {&memory_interface, 0};

	void* block[RELEASE_SWEEP_HEAPS];
	for (int iheap = 0; iheap < RELEASE_SWEEP_HEAPS; ++iheap) {
		rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire_ex(&heap_config));
		block[iheap] = rpmalloc(1000);
		if (!block[iheap] || !heap_config_inside(block[iheap]))
			return test_fail("Allocation from configured heap set as thread heap failed");
		rpmalloc_heap_thread_set_current(0);
	}
	if (atomic_load(&heap_config_unmap_count) == atomic_load(&heap_config_map_count))
		return test_fail("Configured heap switched away from holding a block not retired");
	for (int iheap = 0; iheap < RELEASE_SWEEP_HEAPS; ++iheap)
		rpfree(block[iheap]);
	for (int iswitch = 0; iswitch <= RELEASE_SWEEP_HEAPS; ++iswitch) {
		rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
		rpmalloc_heap_thread_set_current(0);
	}
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Configured heaps retired by a switch not unmapped by the sweeps of later switches");

	heap_release_sweep_arg_t arg[RELEASE_SWEEP_HEAPS];
	thread_arg targ[RELEASE_SWEEP_HEAPS];
	for (int iheap = 0; iheap < RELEASE_SWEEP_HEAPS; ++iheap) {
		arg[iheap].config = &heap_config;
		arg[iheap].block = 0;
		targ[iheap].fn = heap_release_sweep_exit_thread;
		targ[iheap].arg = &arg[iheap];
		uintptr_t thread = thread_run(&targ[iheap]);
		if (!thread)
			return test_fail("Failed to start thread in retired heap release sweep test");
		thread_join(thread);
		if (!arg[iheap].block || !heap_config_inside(arg[iheap].block))
			return test_fail("Allocation from configured heap set as thread heap failed");
	}
	if (atomic_load(&heap_config_unmap_count) == atomic_load(&heap_config_map_count))
		return test_fail("Configured heap of an exited thread holding a block not retired");
	for (int iheap = 0; iheap < RELEASE_SWEEP_HEAPS; ++iheap)
		rpfree(arg[iheap].block);
	for (int ithread = 0; ithread <= RELEASE_SWEEP_HEAPS; ++ithread) {
		targ[0].fn = heap_release_sweep_plain_thread;
		targ[0].arg = 0;
		uintptr_t thread = thread_run(&targ[0]);
		if (!thread)
			return test_fail("Failed to start thread in retired heap release sweep test");
		thread_join(thread);
	}
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Configured heaps retired by thread exit not unmapped by the sweeps of later thread exits");
	rpmalloc_finalize();
	printf("Retired heap release sweep tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE && RPMALLOC_TEST_YIELD_POINTS
extern atomic_uint rpmalloc_test_sweep_hold;

//! Releases a heap, whose release sweeps the retired heap and is held by the test with the heap lock held
static void
heap_retired_hold_thread(void* argp) {
	(void)sizeof(argp);
	rpmalloc_heap_release(rpmalloc_heap_acquire());
	rpmalloc_thread_finalize();
}
#endif

static int
test_heap_retired_collect_try(void) {
	// While a heap is retired the thread collect and trim calls only try the heap lock, skipping their sweep while
	// another thread holds it: with the sweep of a heap release held under the lock, they all return while it is still
	// held, and once the lock is free a collect sweeps the heap again. A trim waits for a few milliseconds, for the
	// memory of exited threads
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE && RPMALLOC_TEST_YIELD_POINTS
	test_initialize_unmapped();
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_unmap = heap_config_unmap;
	rpmalloc_heap_config_t heap_config = {&memory_interface, 0};

	rpfree(rpmalloc(1000));
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
	void* block = rpmalloc_heap_alloc(heap, 1000);
	if (!block || !heap_config_inside(block))
		return test_fail("Allocation from configured heap failed");
	rpmalloc_heap_release(heap);

	atomic_store(&rpmalloc_test_sweep_hold, 1);
	thread_arg targ;
	targ.fn = heap_retired_hold_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in retired heap collect test");
	for (int iwait = 0; (atomic_load(&rpmalloc_test_sweep_hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&rpmalloc_test_sweep_hold) == 2);
	for (int icall = 0; held && (icall < 1000); ++icall) {
		rpmalloc_thread_collect();
		rpmalloc_thread_collect_unused();
		if (icall < 50)
			rpmalloc_thread_trim();
	}
	int still_held = (atomic_load(&rpmalloc_test_sweep_hold) == 2);
	atomic_store(&rpmalloc_test_sweep_hold, 0);
	thread_join(thread);
	if (!held)
		return test_fail("Sweep of a heap release not held in retired heap collect test");
	if (!still_held)
		return test_fail("Thread collect or trim call waited for a sweep holding the heap lock");

	rpfree(block);
	rpmalloc_thread_collect();
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Retired heap not unmapped by a collect once the heap lock was free");
	rpmalloc_finalize();
	printf("Retired heap collect tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
//! Blocks of the retired heap decommit tests, of one size class of each page type, filling several pages: small (64KiB
//  pages), medium small (1MiB), medium large (4MiB) and large (16MiB)
enum { RETIRED_DECOMMIT_CLASSES = 4, RETIRED_DECOMMIT_BLOCKS = 4096, RETIRED_DECOMMIT_RANGES = 1024 };
static const size_t heap_retired_decommit_size[RETIRED_DECOMMIT_CLASSES] = {1000, 6000, 40000, 300000};
static const size_t heap_retired_decommit_count[RETIRED_DECOMMIT_CLASSES] = {4096, 512, 256, 112};
static void* heap_retired_decommit_block[RETIRED_DECOMMIT_CLASSES][RETIRED_DECOMMIT_BLOCKS];
//! Bytes committed through the memory interface of the retired heap decommit tests, less those decommitted
static atomic_size_t heap_retired_committed;
//! Ranges decommitted through the interface, one per decommit call, since the count was reset
static uintptr_t heap_retired_range[RETIRED_DECOMMIT_RANGES][2];
static atomic_int heap_retired_range_count;

static int
heap_retired_commit(void* address, size_t size) {
	(void)sizeof(address);
	atomic_fetch_add(&heap_retired_committed, size);
	return 0;
}

static int
heap_retired_decommit(void* address, size_t size) {
	if (madvise(address, size, MADV_DONTNEED))
		return 1;
	int irange = atomic_fetch_add(&heap_retired_range_count, 1);
	if (irange < RETIRED_DECOMMIT_RANGES) {
		heap_retired_range[irange][0] = (uintptr_t)address;
		heap_retired_range[irange][1] = (uintptr_t)address + size;
	}
	atomic_fetch_sub(&heap_retired_committed, size);
	return 0;
}

//! Allocate the blocks of the retired heap decommit tests from the heap, filled with a pattern
static int
heap_retired_decommit_fill(rpmalloc_heap_t* heap) {
	for (int iclass = 0; iclass < RETIRED_DECOMMIT_CLASSES; ++iclass) {
		for (size_t iblock = 0; iblock < heap_retired_decommit_count[iclass]; ++iblock) {
			void* block = rpmalloc_heap_alloc(heap, heap_retired_decommit_size[iclass]);
			if (!block)
				return 1;
			memset(block, 0x3c, heap_retired_decommit_size[iclass]);
			heap_retired_decommit_block[iclass][iblock] = block;
		}
	}
	return 0;
}

//! Count the blocks of the size classes up to the given one, other than the first block, kept live, and the blocks in
//  its page, that the decommits since the range count was reset covered, or did not cover
static size_t
heap_retired_decommit_blocks(int class_count, int covered_wanted) {
	int range_count = atomic_load(&heap_retired_range_count);
	if (range_count > RETIRED_DECOMMIT_RANGES)
		range_count = RETIRED_DECOMMIT_RANGES;
	const uintptr_t page_mask = ~(uintptr_t)(64 * 1024 - 1);
	uintptr_t kept_page = (uintptr_t)heap_retired_decommit_block[0][0] & page_mask;
	size_t count = 0;
	for (int iclass = 0; iclass < class_count; ++iclass) {
		for (size_t iblock = 0; iblock < heap_retired_decommit_count[iclass]; ++iblock) {
			uintptr_t start = (uintptr_t)heap_retired_decommit_block[iclass][iblock];
			uintptr_t end = start + heap_retired_decommit_size[iclass];
			if (!iclass && ((start & page_mask) == kept_page))
				continue;
			int covered = 0;
			for (int irange = 0; (irange < range_count) && !covered; ++irange)
				covered = (start >= heap_retired_range[irange][0]) && (end <= heap_retired_range[irange][1]);
			count += (covered == covered_wanted) ? 1 : 0;
		}
	}
	return count;
}

//! Check that the first block, kept live, still holds its pattern
static int
heap_retired_decommit_kept_intact(void) {
	const unsigned char* kept = heap_retired_decommit_block[0][0];
	for (size_t ibyte = 0; ibyte < heap_retired_decommit_size[0]; ++ibyte) {
		if (kept[ibyte] != 0x3c)
			return 0;
	}
	return 1;
}

//! Frees every block of the retired heap but the first
static void
heap_retired_decommit_thread(void* argp) {
	(void)sizeof(argp);
	for (int iclass = 0; iclass < RETIRED_DECOMMIT_CLASSES; ++iclass) {
		for (size_t iblock = iclass ? 0 : 1; iblock < heap_retired_decommit_count[iclass]; ++iblock)
			rpfree(heap_retired_decommit_block[iclass][iblock]);
	}
	rpmalloc_thread_finalize();
}

static long long
test_outstanding_blocks(void);
#endif

static int
test_heap_retired_decommit(void) {
	// A retired heap still holding a block decommits through its interface every page a sweep frees, the last
	// available page of its size class included, unless its decommit policy is off, and each run of contiguous pages
	// with one call: with one block left of a heap filling pages of each page type, a sweep after another thread freed
	// the other blocks decommits all their pages, those of each page type in one call, and with the off policy none.
	// The blocks a sweep collects leave the deferred blocks the leak detection subtracts. A build that does not commit
	// on demand (ENABLE_DECOMMIT=0) commits and decommits nothing
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// Each page type takes a span, 512MiB of address space as the counting interface maps them
	if (sizeof(void*) < 8) {
		printf("Retired heap decommit test skipped (address space)\n");
		return 0;
	}
	test_initialize_unmapped();
	if (rpmalloc_config()->page_size > 65536) {
		rpmalloc_finalize();
		printf("Retired heap decommit test skipped\n");
		return 0;
	}
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_commit = heap_retired_commit;
	memory_interface.memory_decommit = heap_retired_decommit;
	memory_interface.memory_unmap = heap_config_unmap;
	rpmalloc_heap_config_t heap_config = {&memory_interface, 0};

	long long freed_count = -1;
	for (int iclass = 0; iclass < RETIRED_DECOMMIT_CLASSES; ++iclass)
		freed_count += (long long)heap_retired_decommit_count[iclass];
	for (int policy = RPMALLOC_DECOMMIT_DEFAULT; policy <= RPMALLOC_DECOMMIT_OFF; ++policy) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
		if (!heap)
			return test_fail("Heap acquire with configuration failed");
		rpmalloc_heap_set_decommit_policy(heap, policy);
		if (heap_retired_decommit_fill(heap))
			return test_fail("Allocation from configured heap failed");
		rpmalloc_heap_release(heap);
		size_t committed = atomic_load(&heap_retired_committed);
		long long outstanding = test_outstanding_blocks();

		atomic_store(&heap_retired_range_count, 0);
		thread_arg targ;
		targ.fn = heap_retired_decommit_thread;
		targ.arg = 0;
		uintptr_t thread = thread_run(&targ);
		if (!thread)
			return test_fail("Failed to start thread in retired heap decommit test");
		thread_join(thread);
		rpmalloc_thread_collect();
		int calls = atomic_load(&heap_retired_range_count);
		if ((policy == RPMALLOC_DECOMMIT_OFF) && calls)
			return test_fail("Retired heap with decommit policy off decommitted free pages");
		if ((policy != RPMALLOC_DECOMMIT_OFF) && committed) {
			if (heap_retired_decommit_blocks(RETIRED_DECOMMIT_CLASSES, 0))
				return test_fail("Free page of a retired heap not decommitted after a sweep");
			if (calls > RETIRED_DECOMMIT_CLASSES)
				return test_fail("Contiguous free pages of a retired heap not decommitted in one call");
		}
		if ((outstanding >= 0) && (test_outstanding_blocks() != (outstanding - freed_count)))
			return test_fail("Blocks a sweep collected still subtracted as deferred by the leak detection");
		if (!heap_retired_decommit_kept_intact())
			return test_fail("Block of a retired heap changed by the decommit of its free pages");

		rpfree(heap_retired_decommit_block[0][0]);
		rpmalloc_thread_collect();
		if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
			return test_fail("Memory of retired heap not unmapped by a sweep after its last free");
	}
#if RPMALLOC_HEAP_STATISTICS
	// With heap statistics a huge block the heap allocated as the heap of a thread counts in it until freed, keeping it
	// retired once all its other blocks are freed, and the sweep freeing those decommits their pages all the same
	rpmalloc_heap_t* huge_heap = rpmalloc_heap_acquire_ex(&heap_config);
	if (!huge_heap || heap_retired_decommit_fill(huge_heap))
		return test_fail("Allocation from configured heap failed");
	rpmalloc_heap_thread_set_current(huge_heap);
	void* huge = rpmalloc(4 * 1024 * 1024);
	rpmalloc_heap_thread_set_current(0);
	if (!huge)
		return test_fail("Huge allocation from configured thread heap failed");
	size_t committed = atomic_load(&heap_retired_committed);
	atomic_store(&heap_retired_range_count, 0);
	for (int iclass = 0; iclass < RETIRED_DECOMMIT_CLASSES; ++iclass) {
		for (size_t iblock = 0; iblock < heap_retired_decommit_count[iclass]; ++iblock)
			rpfree(heap_retired_decommit_block[iclass][iblock]);
	}
	rpmalloc_thread_collect();
	if (committed && heap_retired_decommit_blocks(RETIRED_DECOMMIT_CLASSES, 0))
		return test_fail("Free page of a retired heap kept by a huge block not decommitted after a sweep");
	rpfree(huge);
	rpmalloc_thread_collect();
	if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
		return test_fail("Memory of retired heap not unmapped by a sweep after its huge block was freed");
#endif
	rpmalloc_finalize();
	printf("Retired heap decommit tests passed\n");
#endif
	return 0;
}

static int
test_heap_retired_release_decommit(void) {
	// A configured heap retired at its release, still holding a block, decommits the free pages it holds through its
	// interface right away, unless its decommit policy is off: with one block left of a heap that filled pages of each
	// page type and freed the other blocks itself, the release decommits all their pages, before any sweep. With the
	// off policy it decommits none of the small and medium small pages, the release trimming the medium large and
	// large free pages beyond the overflow threshold under any policy. A heap configured with only a page name maps
	// through the default functions, whose commits the active memory counts, and once a sweep unmapped it after its
	// last free the active memory is back where it was before the heap allocated. A build that does not commit on
	// demand (ENABLE_DECOMMIT=0) commits and decommits nothing
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// Each page type takes a span, 512MiB of address space as the counting interface maps them
	if (sizeof(void*) < 8) {
		printf("Retired heap release decommit test skipped (address space)\n");
		return 0;
	}
	test_initialize_unmapped();
	if (rpmalloc_config()->page_size > 65536) {
		rpmalloc_finalize();
		printf("Retired heap release decommit test skipped\n");
		return 0;
	}
	atomic_store(&heap_config_region_count, 0);
	atomic_store(&heap_config_map_count, 0);
	atomic_store(&heap_config_unmap_count, 0);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = heap_config_map;
	memory_interface.memory_commit = heap_retired_commit;
	memory_interface.memory_decommit = heap_retired_decommit;
	memory_interface.memory_unmap = heap_config_unmap;
	rpmalloc_heap_config_t heap_config = {&memory_interface, 0};

	for (int policy = RPMALLOC_DECOMMIT_DEFAULT; policy <= RPMALLOC_DECOMMIT_OFF; ++policy) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
		if (!heap)
			return test_fail("Heap acquire with configuration failed");
		// The off policy keeps the pages committed as they are freed, for the release to find them
		rpmalloc_heap_set_decommit_policy(heap, RPMALLOC_DECOMMIT_OFF);
		if (heap_retired_decommit_fill(heap))
			return test_fail("Allocation from configured heap failed");
		for (int iclass = 0; iclass < RETIRED_DECOMMIT_CLASSES; ++iclass) {
			for (size_t iblock = iclass ? 0 : 1; iblock < heap_retired_decommit_count[iclass]; ++iblock)
				rpmalloc_heap_free(heap, heap_retired_decommit_block[iclass][iblock]);
		}
		rpmalloc_heap_set_decommit_policy(heap, policy);
		size_t committed = atomic_load(&heap_retired_committed);
		atomic_store(&heap_retired_range_count, 0);
		rpmalloc_heap_release(heap);
		if ((policy == RPMALLOC_DECOMMIT_OFF) && heap_retired_decommit_blocks(2, 1))
			return test_fail("Configured heap with decommit policy off decommitted free pages at its retirement");
		if ((policy != RPMALLOC_DECOMMIT_OFF) && committed && heap_retired_decommit_blocks(RETIRED_DECOMMIT_CLASSES, 0))
			return test_fail("Free page of a configured heap not decommitted at its retirement");
		if (!heap_retired_decommit_kept_intact())
			return test_fail("Block of a retired heap changed by the decommit of its free pages");

		rpfree(heap_retired_decommit_block[0][0]);
		rpmalloc_thread_collect();
		if (atomic_load(&heap_config_unmap_count) != atomic_load(&heap_config_map_count))
			return test_fail("Memory of retired heap not unmapped by a sweep after its last free");
	}

	// The first round maps the heap structures the second reuses
	rpmalloc_heap_config_t named_config = {0, "rpmalloc-test-retired"};
	for (int iround = 0; iround < 2; ++iround) {
		rpmalloc_global_statistics_t before;
		rpmalloc_global_statistics(&before);
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&named_config);
		if (!heap || heap_retired_decommit_fill(heap))
			return test_fail("Allocation from heap configured with a page name failed");
		for (int iclass = 0; iclass < RETIRED_DECOMMIT_CLASSES; ++iclass) {
			for (size_t iblock = iclass ? 0 : 1; iblock < heap_retired_decommit_count[iclass]; ++iblock)
				rpmalloc_heap_free(heap, heap_retired_decommit_block[iclass][iblock]);
		}
		rpmalloc_heap_release(heap);
		rpfree(heap_retired_decommit_block[0][0]);
		rpmalloc_thread_collect();
		rpmalloc_global_statistics_t after;
		rpmalloc_global_statistics(&after);
		if (iround && (after.active != before.active))
			return test_fail("Active memory not back at its value before a retired heap once a sweep unmapped it");
	}
	rpmalloc_finalize();
	printf("Retired heap release decommit tests passed\n");
#endif
	return 0;
}

static int
test_reserve_only(void) {
#if defined(__linux__) && !RPMALLOC_TEST_OVERRIDE
	// With reserve_only spans are mapped without access and pages are made accessible as they are committed, so the
	// uncommitted part of a span cannot be touched. Decommitted pages keep their access, so a heap with free pages
	// between used ones does not split its mappings
	rpmalloc_config_t config = {0};
	config.reserve_only = 1;
	rpmalloc_initialize_config(0, &config);
	if (!rpmalloc_config()->reserve_only) {
		rpmalloc_finalize();
		printf("Reserve only test skipped\n");
		return 0;
	}
	enum { BLOCK_COUNT = 4096 };
	static void* block[BLOCK_COUNT];
	uint32_t seed = 0x12345;
	void* first = rpmalloc(1000);
	if (!first)
		return test_fail("Allocation failed");
	uintptr_t start, end;
	char perms[8], name[256];
	if (!test_maps_find((uintptr_t)first, &start, &end, perms, name, sizeof(name)) || (perms[0] != 'r'))
		return test_fail("Committed page of reserve only span not accessible");
	if (!test_maps_find(end, &start, &end, perms, name, sizeof(name)) || strncmp(perms, "---", 3))
		return test_fail("Uncommitted part of reserve only span accessible");
	for (int ipass = 0; ipass < 4; ++ipass) {
		for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
			seed = seed * 1103515245 + 12345;
			size_t size = (size_t)16 << ((seed >> 16) % 15);
			block[iblock] = rpmalloc(size);
			if (!block[iblock])
				return test_fail("Allocation failed");
			memset(block[iblock], (int)iblock, size);
		}
		for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock)
			rpfree(block[iblock]);
		rpmalloc_thread_trim();
	}
	// Every other small page of about a span freed and trimmed, decommitting the free pages between used ones, adds
	// no mapping per page
	{
		enum { FRAG_COUNT = 60000 };
		static void* frag[FRAG_COUNT];
		for (int iblock = 0; iblock < FRAG_COUNT; ++iblock) {
			frag[iblock] = rpmalloc(4000);
			if (!frag[iblock])
				return test_fail("Allocation failed");
			memset(frag[iblock], 0x44, 4000);
		}
		int maps_before = test_maps_count();
		for (int iblock = 0; iblock < FRAG_COUNT; ++iblock) {
			if (((uintptr_t)frag[iblock] >> 16) & 1) {
				rpfree(frag[iblock]);
				frag[iblock] = 0;
			}
		}
		rpmalloc_thread_trim();
		int maps_after = test_maps_count();
		if (maps_after > maps_before + 64)
			return test_fail("Decommitted pages of reserve only spans split their mappings");
		for (int iblock = 0; iblock < FRAG_COUNT; ++iblock)
			rpfree(frag[iblock]);
	}
	// A huge block is committed as it grows in place
	const size_t mib = 1024 * 1024;
	unsigned char* huge = rpmalloc(64 * mib);
	if (!huge)
		return test_fail("Allocation failed");
	memset(huge, 0x22, 64 * mib);
	huge = rprealloc(huge, 200 * mib);
	if (!huge || (huge[64 * mib - 1] != 0x22))
		return test_fail("Reallocation failed");
	memset(huge, 0x33, 200 * mib);
	rpfree(huge);
	rpfree(first);
	rpmalloc_finalize();
	// Spans mapped reserve-only are kept across the finalize, a configuration without reserve_only still commits
	// their pages accessible
	rpmalloc_initialize(0);
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		seed = seed * 1103515245 + 12345;
		size_t size = (size_t)16 << ((seed >> 16) % 15);
		block[iblock] = rpmalloc(size);
		if (!block[iblock])
			return test_fail("Allocation failed");
		memset(block[iblock], (int)iblock, size);
	}
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock)
		rpfree(block[iblock]);
	rpmalloc_finalize();
	printf("Reserve only tests passed\n");
#endif
	return 0;
}

static int
test_heap_reset(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS
	// A reset frees every block of a first class heap and keeps its pages committed, the next working set of the same
	// shape is allocated from them without mapping memory or faulting in pages. Blocks of the reused pages do not
	// overlap, and the heap is still freed and released as before
	enum { BLOCK_COUNT = 2048 };
	static unsigned char* block[BLOCK_COUNT];
	static size_t block_size[BLOCK_COUNT];
	rpmalloc_initialize(0);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire failed");
	rpmalloc_global_statistics_t stats;
	size_t mapped = 0;
	long faults_first = 0;
	for (int iteration = 0; iteration < 4; ++iteration) {
		long faults = test_reset_faults();
		uint32_t seed = 0x1234567U;
		for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
			seed = seed * 1103515245U + 12345U;
			// Sizes of every page type, a few aligned blocks and one huge block
			size_t size = (size_t)16 << ((seed >> 16) % 14);
			size += (seed >> 8) % size;
			if (iblock == 7)
				size = 8 * 1024 * 1024;
			// Change the shape slightly between iterations, the pages are reused for other size classes
			size += (size_t)iteration * 16;
			block_size[iblock] = size;
			if ((iblock % 64) == 3)
				block[iblock] = rpmalloc_heap_aligned_alloc(heap, 256, size);
			else
				block[iblock] = rpmalloc_heap_alloc(heap, size);
			if (!block[iblock])
				return test_fail("Allocation failed");
			memset(block[iblock], (iblock + iteration) & 0xFF, size);
			if (iblock & 1)
				rpmalloc_heap_free(heap, block[iblock - 1]);
		}
		for (int iblock = 1; iblock < BLOCK_COUNT; iblock += 2) {
			unsigned char pattern = (unsigned char)((iblock + iteration) & 0xFF);
			for (size_t ofs = 0; ofs < block_size[iblock]; ofs += 61) {
				if (block[iblock][ofs] != pattern)
					return test_fail("Blocks allocated after a heap reset overlap");
			}
		}
		faults = test_reset_faults() - faults;
		rpmalloc_heap_reset(heap);
		rpmalloc_global_statistics(&stats);
		if (!iteration) {
			faults_first = faults;
			mapped = stats.mapped;
		} else {
			// Statistics are only gathered with ENABLE_STATISTICS
			if (stats.mapped > mapped)
				return test_fail("Allocations after a heap reset mapped memory");
			if (faults > (faults_first / 8))
				return test_fail("Allocations after a heap reset faulted in pages");
		}
	}
#if RPMALLOC_HEAP_STATISTICS
	if (rpmalloc_heap_statistics(heap).allocated_size)
		return test_fail("Allocated size not zero after heap reset");
#endif
#if RPMALLOC_HEAP_STATISTICS
	// The pages a large working set left are decommitted once later, smaller working sets have not used them
	// through a decommit window, the pages the small working set reuses stay committed
	rpmalloc_heap_free_all(heap);
	for (int iblock = 0; iblock < BLOCK_COUNT; ++iblock) {
		block[iblock] = rpmalloc_heap_alloc(heap, 16000);
		if (!block[iblock])
			return test_fail("Allocation failed");
		memset(block[iblock], 1, 16000);
	}
	rpmalloc_heap_reset(heap);
	size_t committed_large = rpmalloc_heap_statistics(heap).committed_size;
	for (int iteration = 0; iteration < 12; ++iteration) {
		for (int iblock = 0; iblock < 32; ++iblock) {
			block[iblock] = rpmalloc_heap_alloc(heap, 16000);
			if (!block[iblock])
				return test_fail("Allocation failed");
			memset(block[iblock], 2, 16000);
		}
		rpmalloc_heap_reset(heap);
		thread_sleep(100);
	}
	size_t committed_small = rpmalloc_heap_statistics(heap).committed_size;
	// Pages are only decommitted with decommit enabled
	if (!rpmalloc_config()->disable_decommit && ((committed_small + ((BLOCK_COUNT * 16000) / 2)) > committed_large))
		return test_fail("Pages left by a large working set kept committed across heap resets");
#endif

	// Freed and released as before, and a reset heap holding spans is not handed to a first class request as empty
	void* last = rpmalloc_heap_alloc(heap, 100);
	if (!last)
		return test_fail("Allocation failed");
	rpmalloc_heap_reset(heap);
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
	rpmalloc_finalize();
	printf("Heap reset tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS && RPMALLOC_HEAP_STATISTICS
typedef struct heap_statistics_arg_t {
	void* block[64];
	void* huge;
} heap_statistics_arg_t;

static void
heap_statistics_free_thread(void* argp) {
	heap_statistics_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	for (unsigned int iblock = 0; iblock < 64; ++iblock)
		rpfree(arg->block[iblock]);
	rpfree(arg->huge);
	rpmalloc_thread_finalize();
}
#endif

static int
test_heap_statistics(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS && RPMALLOC_HEAP_STATISTICS
	// Heap statistics count every allocated block once, including blocks freed by other threads once the owner
	// collects them and huge blocks freed by any thread, and return to zero once the heap holds nothing
	rpmalloc_initialize(0);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire failed");
	struct rpmalloc_heap_statistics_t stats = rpmalloc_heap_statistics(heap);
	if (stats.allocated_size)
		return test_fail("Allocated size not zero for new heap");

	heap_statistics_arg_t arg;
	for (unsigned int iblock = 0; iblock < 64; ++iblock) {
		arg.block[iblock] = rpmalloc_heap_alloc(heap, 64);
		if (!arg.block[iblock])
			return test_fail("Allocation failed");
	}
	void* local = rpmalloc_heap_alloc(heap, 1000);
	arg.huge = rpmalloc_heap_alloc(heap, 8 * 1024 * 1024);
	if (!local || !arg.huge)
		return test_fail("Allocation failed");
	size_t local_size = rpmalloc_usable_size(local);
	size_t huge_size = rpmalloc_usable_size(arg.huge);
	stats = rpmalloc_heap_statistics(heap);
	if (stats.allocated_size < (64 * 64) + local_size + huge_size)
		return test_fail("Allocated size does not count all blocks");
	if (stats.allocated_size > (64 * 64) + local_size + huge_size + 65536)
		return test_fail("Allocated size counts more than the blocks");
	if ((stats.committed_size < stats.allocated_size) || (stats.mapped_size < stats.committed_size))
		return test_fail("Committed or mapped size smaller than allocated size");

	thread_arg targ;
	targ.fn = heap_statistics_free_thread;
	targ.arg = &arg;
	uintptr_t thread = thread_run(&targ);
	thread_join(thread);

	// The huge block is uncounted at once, the blocks freed to the heap pages when the owner collects them
	stats = rpmalloc_heap_statistics(heap);
	if (stats.allocated_size >= (64 * 64) + local_size + huge_size)
		return test_fail("Huge block freed by other thread still counted");
	rpmalloc_heap_free(heap, local);
	for (unsigned int iblock = 0; iblock < 64; ++iblock) {
		arg.block[iblock] = rpmalloc_heap_alloc(heap, 64);
		if (!arg.block[iblock])
			return test_fail("Allocation failed");
	}
	stats = rpmalloc_heap_statistics(heap);
	if (stats.allocated_size != 64 * 64)
		return test_fail("Blocks freed by other thread not uncounted when collected");
	for (unsigned int iblock = 0; iblock < 64; ++iblock)
		rpmalloc_heap_free(heap, arg.block[iblock]);
	stats = rpmalloc_heap_statistics(heap);
	if (stats.allocated_size)
		return test_fail("Allocated size not zero with all blocks freed");

	if (!rpmalloc_heap_alloc(heap, 64) || !rpmalloc_heap_alloc(heap, 4 * 1024 * 1024))
		return test_fail("Allocation failed");
	rpmalloc_heap_free_all(heap);
	stats = rpmalloc_heap_statistics(heap);
	if (stats.allocated_size || stats.committed_size || stats.mapped_size)
		return test_fail("Statistics not zero after free all");
	rpmalloc_heap_release(heap);

	// A reused heap starts from zero
	rpmalloc_heap_t* reused = rpmalloc_heap_acquire();
	if (!reused)
		return test_fail("Heap acquire failed");
	stats = rpmalloc_heap_statistics(reused);
	if (stats.allocated_size || stats.committed_size || stats.mapped_size)
		return test_fail("Statistics not zero for reused heap");
	rpmalloc_heap_release(reused);

	// A heap released with a live huge block is handed to the next first class request, the block is no longer
	// counted by it, also when it grows and is freed. Repeated, the cycle keeps reusing the same heap
	for (int icycle = 0; icycle < 8; ++icycle) {
		rpmalloc_heap_t* holder = rpmalloc_heap_acquire();
		if (!holder)
			return test_fail("Heap acquire failed");
		if (icycle && (holder != reused))
			return test_fail("Heap released with a live huge block not reused by a first class request");
		reused = holder;
		void* outlive = rpmalloc_heap_alloc(holder, 8 * 1024 * 1024);
		if (!outlive)
			return test_fail("Allocation failed");
		rpmalloc_heap_release(holder);
		rpmalloc_heap_t* next = rpmalloc_heap_acquire();
		if (next != holder)
			return test_fail("Heap released with a live huge block not reused by a first class request");
		outlive = rprealloc(outlive, 12 * 1024 * 1024);
		if (!outlive)
			return test_fail("Reallocation failed");
		stats = rpmalloc_heap_statistics(next);
		if (stats.allocated_size || stats.committed_size || stats.mapped_size)
			return test_fail("Huge block of released heap counted by the heap reusing it");
		rpfree(outlive);
		stats = rpmalloc_heap_statistics(next);
		if (stats.allocated_size || stats.committed_size || stats.mapped_size)
			return test_fail("Free of huge block of released heap uncounted from the heap reusing it");
		rpmalloc_heap_release(next);
	}

	// Blocks of a thread heap freed by another thread are counted until the owner collects them, then uncounted once.
	// Without the override the allocations collect them, as the main thread heap holds no free blocks in the pages
	// they take from, which would survive the rpmalloc_finalize of an earlier test. With the override the thread heap
	// also holds blocks of the C runtime and of earlier tests, some freed by other threads and not yet collected, and
	// the allocations may take free blocks of other pages, leaving the blocks freed by the other thread in the thread
	// free list of their page: rpmalloc_thread_collect_unused collects them all before each count
	rpmalloc_heap_t* thread_heap = rpmalloc_get_heap_for_ptr(local = rpmalloc(16));
	rpfree(local);
#if RPMALLOC_TEST_OVERRIDE
	rpmalloc_thread_collect_unused();
#endif
	stats = rpmalloc_heap_statistics(thread_heap);
	size_t baseline = stats.allocated_size;
	static const size_t thread_size[4] = {64, 3000, 40000, 300000};
	for (unsigned int isize = 0; isize < 4; ++isize) {
		for (unsigned int iblock = 0; iblock < 64; ++iblock) {
			arg.block[iblock] = rpmalloc(thread_size[isize]);
			if (!arg.block[iblock])
				return test_fail("Allocation failed");
		}
		arg.huge = 0;
		thread = thread_run(&targ);
		thread_join(thread);
		// Without the override allocating again collects the blocks freed by the other thread
		for (unsigned int iblock = 0; iblock < 64; ++iblock) {
			arg.block[iblock] = rpmalloc(thread_size[isize]);
			if (!arg.block[iblock])
				return test_fail("Allocation failed");
		}
		for (unsigned int iblock = 0; iblock < 64; ++iblock)
			rpfree(arg.block[iblock]);
#if RPMALLOC_TEST_OVERRIDE
		rpmalloc_thread_collect_unused();
#endif
		stats = rpmalloc_heap_statistics(thread_heap);
		if (stats.allocated_size != baseline)
			return test_fail("Thread heap blocks freed by other thread not uncounted exactly once");
	}
	rpmalloc_finalize();
	printf("Heap statistics tests passed\n");
#endif
	return 0;
}

static int
test_aligned_realloc_huge(void) {
	// Aligned reallocation of a huge block with an alignment the huge block start satisfies takes the in place
	// paths of unaligned reallocation, and accepts every alignment aligned allocation accepts
	rpmalloc_initialize(0);
	const size_t mib = 1024 * 1024;
	const size_t span_size = 256 * mib;
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	unsigned char* block = rpaligned_alloc(64, 20 * mib);
	if (!block || ((uintptr_t)block & 63))
		return test_fail("Aligned huge allocation failed");
	rpmalloc_global_statistics(&after);
	// The mapping reserves the range up to the span size unless the system charges the reserved range as committed
	// memory, which the mapped size shows (statistics are only gathered with ENABLE_STATISTICS)
	int reserved = (after.mapped >= (before.mapped + span_size));
	for (size_t ofs = 0; ofs < 20 * mib; ofs += 4096)
		block[ofs] = (unsigned char)(ofs >> 12);

	unsigned char* grown = rpaligned_realloc(block, 64, 40 * mib, 0, 0);
	if (!grown || ((uintptr_t)grown & 63))
		return test_fail("Aligned huge reallocation failed");
	if (reserved && (grown != block))
		return test_fail("Aligned huge block not grown in place within its mapping");
	for (size_t ofs = 0; ofs < 20 * mib; ofs += 4096) {
		if (grown[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by aligned huge reallocation");
	}

	// Saves more than half and stays huge, shrinks in place
	unsigned char* shrunk = rpaligned_realloc(grown, 256, 8 * mib, 0, 0);
	if (shrunk != grown)
		return test_fail("Aligned huge block not shrunk in place");
	if (rpmalloc_usable_size(shrunk) >= 20 * mib)
		return test_fail("Aligned huge block shrink kept its size");
	for (size_t ofs = 0; ofs < 8 * mib; ofs += 4096) {
		if (shrunk[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by aligned huge shrink");
	}

	// The same size, and grow-or-fail to a size it fits, keep the block without copying
	size_t usable = rpmalloc_usable_size(shrunk);
	if (rpaligned_realloc(shrunk, 64, usable, 0, 0) != shrunk)
		return test_fail("Aligned huge reallocation to the same size moved the block");
	if (rpaligned_realloc(shrunk, 64, usable, 0, RPMALLOC_GROW_OR_FAIL) != shrunk)
		return test_fail("Aligned huge grow-or-fail reallocation to the same size failed");
	if (rprealloc(shrunk, usable) != shrunk)
		return test_fail("Huge reallocation to the same size moved the block");
	// A block realigned within its mapping is kept by grow-or-fail to a smaller size it fits
	unsigned char* offset_block = rpaligned_alloc(4096, 20 * mib);
	if (!offset_block || (rpaligned_realloc(offset_block, 64, 4 * mib, 0, RPMALLOC_GROW_OR_FAIL) != offset_block))
		return test_fail("Aligned grow-or-fail shrink of a realigned huge block failed");
	rpfree(offset_block);

	// An alignment the huge block start does not satisfy moves the block
	unsigned char* moved = rpaligned_realloc(shrunk, 64 * 1024, 16 * mib, 0, 0);
	if (!moved || ((uintptr_t)moved & (64 * 1024 - 1)))
		return test_fail("Aligned huge reallocation with large alignment failed");
	for (size_t ofs = 0; ofs < 8 * mib; ofs += 4096) {
		if (moved[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by aligned huge reallocation with large alignment");
	}
	// Reallocated with a small alignment, the block moves to the huge block start
	unsigned char* realigned = rpaligned_realloc(moved, 64, 12 * mib, 0, 0);
	if (!realigned || ((uintptr_t)realigned & 63))
		return test_fail("Aligned huge reallocation to small alignment failed");
	for (size_t ofs = 0; ofs < 8 * mib; ofs += 4096) {
		if (realigned[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by aligned huge reallocation to small alignment");
	}
	rpfree(realigned);

	// Grow-or-fail of a normal block to a huge size fails without touching the block
	void* small = rpaligned_alloc(64, 1000);
	if (rpaligned_realloc(small, 64, 8 * mib, 0, RPMALLOC_GROW_OR_FAIL))
		return test_fail("Aligned grow-or-fail reallocation to huge size did not fail");
	rpfree(small);

	// Every alignment accepted by aligned allocation is accepted by aligned reallocation
	const size_t alignment = 128 * 1024;
	void* aligned = rpaligned_alloc(alignment, 1000);
	if (!aligned || ((uintptr_t)aligned & (alignment - 1)))
		return test_fail("Aligned allocation with 128KiB alignment failed");
	void* realloced = rpaligned_realloc(aligned, alignment, 300 * 1024, 0, 0);
	if (!realloced || ((uintptr_t)realloced & (alignment - 1)))
		return test_fail("Aligned reallocation with 128KiB alignment failed");
	errno = 0;
	if (rpaligned_realloc(realloced, RPMALLOC_MAX_ALIGNMENT, 1000, 0, 0) || (errno != EINVAL))
		return test_fail("Aligned reallocation with alignment beyond the limit did not fail");
	rpfree(realloced);
	rpmalloc_finalize();
	printf("Aligned huge reallocation tests passed\n");
	return 0;
}

static int
test_grow_or_fail_huge(void) {
	// Grow-or-fail grows a huge block in place within its mapping, which it refused before, also through the aligned
	// reallocation, fails where the block would move, and keeps a huge block for a smaller size, also one that is no
	// longer huge or a realigned block, where it failed and left the caller with the larger block, shrinking it in
	// place
	rpmalloc_initialize(0);
	const size_t mib = 1024 * 1024;
	const size_t span_size = 256 * mib;
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	unsigned char* block = rpmalloc(20 * mib);
	if (!block)
		return test_fail("Huge allocation failed");
	rpmalloc_global_statistics(&after);
	// The mapping reserves the range up to the span size unless the system charges the reserved range as committed
	// memory, which the mapped size shows (statistics are only gathered with ENABLE_STATISTICS)
	int reserved = (after.mapped >= (before.mapped + span_size));
	for (size_t ofs = 0; ofs < 20 * mib; ofs += 4096)
		block[ofs] = (unsigned char)(ofs >> 12);

	unsigned char* grown = rpaligned_realloc(block, 0, 40 * mib, 0, RPMALLOC_GROW_OR_FAIL);
	if (reserved && !grown)
		return test_fail("Grow-or-fail did not grow a huge block within its mapping");
	if (grown && ((grown != block) || (rpmalloc_usable_size(grown) < 40 * mib)))
		return test_fail("Grow-or-fail moved a huge block");
	for (size_t ofs = 0; ofs < 20 * mib; ofs += 4096) {
		if (block[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by grow-or-fail of a huge block");
	}
	if (rpaligned_realloc(block, 0, span_size, 0, RPMALLOC_GROW_OR_FAIL))
		return test_fail("Grow-or-fail past the mapping of a huge block did not fail");

	// The aligned reallocation takes the same in place growth for an alignment the huge block start has, on a block
	// mapped while the first is live so it comes from no cached mapping
	unsigned char* aligned_block = rpmalloc(20 * mib);
	if (!aligned_block)
		return test_fail("Huge allocation failed");
	for (size_t ofs = 0; ofs < 20 * mib; ofs += 4096)
		aligned_block[ofs] = (unsigned char)(ofs >> 12);
	grown = rpaligned_realloc(aligned_block, 128, 40 * mib, 0, RPMALLOC_GROW_OR_FAIL);
	if (reserved && !grown)
		return test_fail("Aligned grow-or-fail did not grow a huge block within its mapping");
	if (grown && ((grown != aligned_block) || (rpmalloc_usable_size(grown) < 40 * mib)))
		return test_fail("Aligned grow-or-fail moved a huge block");
	for (size_t ofs = 0; ofs < 20 * mib; ofs += 4096) {
		if (aligned_block[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by aligned grow-or-fail of a huge block");
	}
	rpfree(aligned_block);

	// An alignment above the 256 bytes of the block start keeps no block at its block start, also for a smaller size
	if (rpaligned_realloc(block, 512, mib, 0, RPMALLOC_GROW_OR_FAIL))
		return test_fail("Grow-or-fail with an alignment the huge block start does not have kept the block");

	// A size no longer huge keeps the block at the same address and shrinks it in place, decommitting the tail as a
	// size that stays huge does, where it kept all of the block committed. The block then grows in place within its
	// mapping again, also to a size that is not huge. Without statistics the committed bytes read zero
	int decommit = !rpmalloc_config()->disable_decommit;
	rpmalloc_global_statistics(&before);
	if (rpaligned_realloc(block, 0, mib, 0, RPMALLOC_GROW_OR_FAIL) != block)
		return test_fail("Grow-or-fail shrink of a huge block to a large size did not keep the block");
	rpmalloc_global_statistics(&after);
	if ((rpmalloc_usable_size(block) < mib) || (rpmalloc_usable_size(block) >= 2 * mib))
		return test_fail("Grow-or-fail shrink of a huge block to a large size did not shrink it in place");
	if (decommit && ((after.huge_alloc + 16 * mib) > before.huge_alloc) && before.huge_alloc)
		return test_fail("Grow-or-fail shrink of a huge block to a large size did not decommit its tail");
	for (size_t ofs = 0; ofs < mib; ofs += 4096) {
		if (block[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by grow-or-fail shrink of a huge block");
	}
	// Any alignment up to the 256 bytes of the block start grows it in place as no alignment does
	static const size_t start_alignment[5] = {0, 32, 64, 128, 256};
	for (size_t ialign = 0; ialign < 5; ++ialign) {
		size_t grow_size = mib + ((ialign + 1) * (mib / 8));
		if ((rpaligned_realloc(block, start_alignment[ialign], grow_size, 0, RPMALLOC_GROW_OR_FAIL) != block) ||
		    (rpmalloc_usable_size(block) < grow_size))
			return test_fail("Grow-or-fail of a shrunk huge block to a large size did not grow it in place");
	}
	if ((rpaligned_realloc(block, 0, 16 * mib, 0, RPMALLOC_GROW_OR_FAIL) != block) ||
	    (rpmalloc_usable_size(block) < 16 * mib))
		return test_fail("Grow-or-fail of a shrunk huge block did not grow it in place");
	for (size_t ofs = 0; ofs < mib; ofs += 4096) {
		if (block[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by grow-or-fail of a shrunk huge block");
	}
	rpfree(block);

	// A realigned block is kept at its block start, its content moved there, and shrunk in place
	unsigned char* offset_block = rpaligned_alloc(4096, 20 * mib);
	if (!offset_block)
		return test_fail("Aligned huge allocation failed");
	for (size_t ofs = 0; ofs < 4 * mib; ofs += 4096)
		offset_block[ofs] = (unsigned char)(ofs >> 12);
	unsigned char* kept = rpaligned_realloc(offset_block, 0, 4 * mib, 0, RPMALLOC_GROW_OR_FAIL);
	if (!kept || (rpmalloc_usable_size(kept) < 4 * mib) || (kept > offset_block) ||
	    ((size_t)(offset_block - kept) >= 4096))
		return test_fail("Grow-or-fail shrink of a realigned huge block did not keep the block");
	if (rpmalloc_usable_size(kept) >= 8 * mib)
		return test_fail("Grow-or-fail shrink of a realigned huge block did not shrink it in place");
	for (size_t ofs = 0; ofs < 4 * mib; ofs += 4096) {
		if (kept[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by grow-or-fail shrink of a realigned huge block");
	}
	rpfree(kept);

	// The aligned reallocation with the alignment of a realigned block keeps it at its address for a size up to its
	// usable size, shrinking it in place, and fails for a larger size even within its capacity from the block start
	offset_block = rpaligned_alloc(4096, 20 * mib);
	if (!offset_block)
		return test_fail("Aligned huge allocation failed");
	for (size_t ofs = 0; ofs < mib; ofs += 4096)
		offset_block[ofs] = (unsigned char)(ofs >> 12);
	size_t usable = rpmalloc_usable_size(offset_block);
	if (rpaligned_realloc(offset_block, 4096, usable + 1024, 0, RPMALLOC_GROW_OR_FAIL))
		return test_fail("Aligned grow-or-fail of a realigned huge block past its usable size did not fail");
	if ((rpaligned_realloc(offset_block, 4096, mib, 0, RPMALLOC_GROW_OR_FAIL) != offset_block) ||
	    (rpmalloc_usable_size(offset_block) < mib) || (rpmalloc_usable_size(offset_block) >= 2 * mib))
		return test_fail("Aligned grow-or-fail shrink of a realigned huge block did not shrink it in place");
	for (size_t ofs = 0; ofs < mib; ofs += 4096) {
		if (offset_block[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Data not preserved by aligned grow-or-fail shrink of a realigned huge block");
	}
	rpfree(offset_block);

	// With no alignment or one up to the 256 bytes of the block start, a realigned block shrunk in place is kept for
	// a size past its usable size within its capacity, at its block start with its content moved there
	for (size_t ialign = 0; ialign < 5; ++ialign) {
		offset_block = rpaligned_alloc(4096, 20 * mib);
		if (!offset_block || (rpaligned_realloc(offset_block, 4096, mib, 0, RPMALLOC_GROW_OR_FAIL) != offset_block))
			return test_fail("Aligned grow-or-fail shrink of a realigned huge block did not keep the block");
		for (size_t ofs = 0; ofs < mib; ofs += 4096)
			offset_block[ofs] = (unsigned char)(ofs >> 12);
		size_t keep_size = rpmalloc_usable_size(offset_block) + 1024;
		unsigned char* start =
		    rpaligned_realloc(offset_block, start_alignment[ialign], keep_size, 0, RPMALLOC_GROW_OR_FAIL);
		if (!start || (start >= offset_block) || ((size_t)(offset_block - start) >= 4096) ||
		    ((uintptr_t)start & 255) || (rpmalloc_usable_size(start) < keep_size))
			return test_fail("Grow-or-fail of a shrunk realigned huge block within its capacity did not keep it");
		for (size_t ofs = 0; ofs < mib; ofs += 4096) {
			if (start[ofs] != (unsigned char)(ofs >> 12))
				return test_fail("Data not preserved by grow-or-fail of a shrunk realigned huge block");
		}
		rpfree(start);
	}

	rpmalloc_finalize();
	printf("Grow-or-fail huge block tests passed\n");
	return 0;
}

#if defined(__linux__)
//! Count the resident pages of a range starting at a system page boundary, returns -1 if the query fails
static long
test_resident_pages(void* start, size_t size, unsigned char* resident) {
	size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
	if (mincore(start, size, resident))
		return -1;
	long count = 0;
	for (size_t ipage = 0; ipage < (size / page_size); ++ipage)
		count += (resident[ipage] & 1);
	return count;
}
#endif

static int
test_realigned_huge_keep(void) {
#if defined(__linux__)
	// A block realigned within its huge mapping and kept by a reallocation, a shrink with grow-or-fail or a size of at
	// least half the capacity, is moved to its block start only up to the new size. It moved the whole old block,
	// faulting in every page of it. Finalization empties the cache of mappings, so the checked range starts untouched
	const size_t mib = 1024 * 1024;
	const size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
	const size_t tail_size = 8 * mib;
	static unsigned char resident[(8 * 1024 * 1024) / 4096];
	const size_t sizes[2] = {4 * mib, 40 * mib};
	const unsigned int flags[2] = {RPMALLOC_GROW_OR_FAIL, 0};
	rpmalloc_initialize(0);
	for (int icase = 0; icase < 2; ++icase) {
		unsigned char* block = rpaligned_alloc(4096, 64 * mib);
		if (!block)
			return test_fail("Aligned huge allocation failed");
		for (size_t ofs = 0; ofs < 4 * mib; ofs += 4096)
			block[ofs] = (unsigned char)(ofs >> 12);
		// A range past the new size and the transparent huge pages the move and the writes touch
		void* tail = (void*)(((uintptr_t)block + 48 * mib) & ~(uintptr_t)(page_size - 1));
		long resident_before = test_resident_pages(tail, tail_size, resident);
		unsigned char* kept = rpaligned_realloc(block, 0, sizes[icase], 0, flags[icase]);
		long resident_after = test_resident_pages(tail, tail_size, resident);
		if (!kept || (rpmalloc_usable_size(kept) < sizes[icase]) || (kept > block) || ((size_t)(block - kept) >= 4096))
			return test_fail("Reallocation of a realigned huge block did not keep the block");
		for (size_t ofs = 0; ofs < 4 * mib; ofs += 4096) {
			if (kept[ofs] != (unsigned char)(ofs >> 12))
				return test_fail("Data not preserved by reallocation of a realigned huge block");
		}
		if ((resident_before < 0) || (resident_after < 0))
			return test_fail("Failed to query the resident pages of a huge block");
		if (resident_after > resident_before)
			return test_fail("Reallocation of a realigned huge block faulted in pages past its new size");
		rpfree(kept);
	}
	rpmalloc_finalize();
#endif
	printf("Realigned huge block keep tests passed\n");
	return 0;
}

#if defined(__linux__)
//! Memory interface keeping the padding of its maps, so a huge block has address range past its end, and never
//  advising huge pages, counting its maps
static size_t test_thp_custom_maps;

static void*
test_thp_custom_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	size_t map_size = size + alignment;
	void* ptr = mmap(0, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (ptr == MAP_FAILED)
		return 0;
	uintptr_t unalign = alignment ? ((uintptr_t)ptr & (uintptr_t)(alignment - 1)) : 0;
	*offset = unalign ? (alignment - unalign) : 0;
	*mapped_size = map_size;
	++test_thp_custom_maps;
	return pointer_offset(ptr, *offset);
}

static void
test_thp_custom_unmap(void* address, size_t offset, size_t mapped_size) {
	munmap(pointer_offset(address, -(ptrdiff_t)offset), mapped_size);
}

static int
test_thp_custom_commit(void* address, size_t size) {
	(void)address;
	(void)size;
	return 0;
}

static int
test_thp_custom_decommit(void* address, size_t size) {
	return madvise(address, size, MADV_DONTNEED) ? 1 : 0;
}

//! Committed bytes of the live huge blocks, from the huge block statistics
static size_t
test_huge_committed(void) {
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	return stats.huge_alloc;
}
#endif

static int
test_huge_thp_resize(void) {
#if defined(__linux__)
	// With transparent huge pages a huge block of the OS memory interface resized in place, or reusing a cached mapping,
	// in a mapping whose range holds the huge page of its new end, is committed up to the end of that huge page, as the
	// fault of its last partial huge page fills the whole huge page. Its committed size ended at the page holding its
	// end: a shrink decommitted from inside a huge page, splitting it, and a growth or a reused mapping left the write
	// of its last page making most of a huge page resident past what the statistics, its heap and the cache budget
	// counted. A custom memory interface is not advised for huge pages and keeps the rounded size. The committed size
	// is read from the huge block statistics, skipped without statistics or transparent huge pages, where the shrink
	// does not decommit, and for the custom interface where the configuration is not in use
	const size_t mib = 1024 * 1024;
	const size_t span_size = 256 * mib;
	static unsigned char resident[(4 * 1024 * 1024) / 4096];
	size_t thp_size = test_thp_pmd_size();
	rpmalloc_config_t config = {0};
	config.enable_thp = 1;
	rpmalloc_initialize_config(0, &config);
	size_t before = test_huge_committed();
	unsigned char* block = rpmalloc(20 * mib);
	if (!block)
		return test_fail("Huge allocation failed");
	if (!rpmalloc_config()->enable_thp || !thp_size || (thp_size > 2 * mib) || (test_huge_committed() == before)) {
		rpfree(block);
		rpmalloc_finalize();
		printf("Transparent huge page huge block resize tests skipped\n");
		return 0;
	}
	memset(block, 1, 20 * mib);
	unsigned char* span = (unsigned char*)((uintptr_t)block & ~(uintptr_t)(span_size - 1));
	if (rpaligned_realloc(block, 0, 1, 0, RPMALLOC_GROW_OR_FAIL) != block)
		return test_fail("Grow-or-fail shrink of a huge block did not keep the block");
	size_t shrunk = test_huge_committed() - before;
	if (shrunk % thp_size)
		return test_fail("Shrink in place of a transparent huge page block decommitted from inside a huge page");
	if (shrunk >= 20 * mib) {
		rpfree(block);
		rpmalloc_finalize();
		printf("Transparent huge page huge block resize tests skipped\n");
		return 0;
	}
	if (rpaligned_realloc(block, 0, 2 * mib, 0, RPMALLOC_GROW_OR_FAIL) != block)
		return test_fail("Grow-or-fail of a shrunk huge block did not grow it in place");
	memset(block, 2, 2 * mib);
	size_t committed = test_huge_committed() - before;
	if (committed % thp_size)
		return test_fail("Growth in place of a transparent huge page block committed up to inside a huge page");
	long past = test_resident_pages(span + committed, 4 * mib, resident);
	if (past < 0)
		return test_fail("Failed to query the resident pages of a huge block");
	if (past)
		return test_fail("Transparent huge page block grown in place has pages resident past its committed size");
	rpfree(block);

#if !(defined(HUGE_CACHE_SLOT_COUNT) && (HUGE_CACHE_SLOT_COUNT == 0))
	// The cached mapping, committed below the request, is committed up to the end of its huge page
	before = test_huge_committed();
	unsigned char* reused = rpmalloc(6 * mib + 4096);
	if (reused != block)
		return test_fail("Cached transparent huge page mapping not reused for a larger request");
	memset(reused, 3, 6 * mib + 4096);
	committed = test_huge_committed() - before;
	if (committed % thp_size)
		return test_fail("Reused transparent huge page mapping committed up to inside a huge page");
	past = test_resident_pages(span + committed, 4 * mib, resident);
	if (past < 0)
		return test_fail("Failed to query the resident pages of a huge block");
	if (past)
		return test_fail("Reused transparent huge page mapping has pages resident past its committed size");
	rpfree(reused);
#endif
	rpmalloc_finalize();

	// A custom memory interface keeps the rounded size, its mappings are not advised for huge pages
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = test_thp_custom_map;
	memory_interface.memory_commit = test_thp_custom_commit;
	memory_interface.memory_decommit = test_thp_custom_decommit;
	memory_interface.memory_unmap = test_thp_custom_unmap;
	size_t maps = test_thp_custom_maps;
	rpmalloc_initialize_config(&memory_interface, &config);
	before = test_huge_committed();
	block = rpmalloc(20 * mib);
	if (!block)
		return test_fail("Huge allocation failed");
	if (rpmalloc_config()->enable_thp && (test_thp_custom_maps != maps)) {
		if (rpaligned_realloc(block, 0, 1, 0, RPMALLOC_GROW_OR_FAIL) != block)
			return test_fail("Grow-or-fail shrink of a huge block did not keep the block");
		if ((test_huge_committed() - before) >= thp_size)
			return test_fail("Shrink in place of a custom interface block kept a huge page committed");
		if (rpaligned_realloc(block, 0, 2 * mib, 0, RPMALLOC_GROW_OR_FAIL) != block)
			return test_fail("Grow-or-fail of a shrunk huge block did not grow it in place");
		if ((test_huge_committed() - before) >= 2 * thp_size)
			return test_fail("Growth in place of a custom interface block committed up to a huge page boundary");
	}
	rpfree(block);
	rpmalloc_finalize();
#endif
	printf("Transparent huge page huge block resize tests passed\n");
	return 0;
}

static void
heap_block_share_free_thread(void* arg) {
	void** blocks = arg;
	for (unsigned int i = 0; i < 64; ++i)
		rpfree(blocks[i]);
	thread_exit(0);
}

static int
test_heap_block_share(void) {
	// Without statistics two heaps are carved from each 4KiB heap block. Heaps sharing a block must stay apart: blocks
	// written through one, frees from other threads into it and its free all and release leave the other untouched.
	// Released heaps are handed out first, in any order, and the override keeps those of earlier tests across finalize,
	// so heaps are acquired until two share a block, which the heaps of a new heap block do once the released ones run
	// out. The heaps not needed are released
	rpmalloc_initialize(0);
	enum { HEAPS = 6, BLOCKS = 64, ACQUIRE_LIMIT = 1024 };
	static const size_t sizes[4] = {16, 1000, 20000, 200000};
	rpmalloc_heap_t* heap[HEAPS];
	static rpmalloc_heap_t* acquired[ACQUIRE_LIMIT];
	static void* block[HEAPS][BLOCKS];
#if !ENABLE_STATISTICS && !RPMALLOC_HEAP_STATISTICS
	const unsigned int acquire_limit = ACQUIRE_LIMIT;
#else
	// Heaps with statistics take a block each, the remaining checks still hold for two heaps
	const unsigned int acquire_limit = HEAPS;
#endif
	unsigned int acquired_count = 0;
	unsigned int ia = ACQUIRE_LIMIT, ib = ACQUIRE_LIMIT;
	while ((acquired_count < HEAPS) || ((ia == ACQUIRE_LIMIT) && (acquired_count < acquire_limit))) {
		rpmalloc_heap_t* new_heap = rpmalloc_heap_acquire();
		if (!new_heap)
			return test_fail("Failed to acquire heap");
		for (unsigned int i = 0; (i < acquired_count) && (ia == ACQUIRE_LIMIT); ++i) {
			if (((uintptr_t)acquired[i] >> 12) == ((uintptr_t)new_heap >> 12)) {
				ia = i;
				ib = acquired_count;
			}
		}
		acquired[acquired_count++] = new_heap;
	}
#if !ENABLE_STATISTICS && !RPMALLOC_HEAP_STATISTICS
	if (ia == ACQUIRE_LIMIT)
		return test_fail("No two heaps share a heap block");
	uintptr_t distance = (uintptr_t)acquired[ia] > (uintptr_t)acquired[ib] ?
	                         (uintptr_t)acquired[ia] - (uintptr_t)acquired[ib] :
	                         (uintptr_t)acquired[ib] - (uintptr_t)acquired[ia];
	if (distance != 2048)
		return test_fail("Heaps sharing a heap block are not 2KiB apart");
#endif
	if (ia == ACQUIRE_LIMIT) {
		ia = 0;
		ib = 1;
	}
	heap[0] = acquired[ia];
	heap[1] = acquired[ib];
	unsigned int heap_count = 2;
	for (unsigned int i = 0; i < acquired_count; ++i) {
		if ((i == ia) || (i == ib))
			continue;
		if (heap_count < HEAPS)
			heap[heap_count++] = acquired[i];
		else
			rpmalloc_heap_release(acquired[i]);
	}
	ia = 0;
	ib = 1;

	for (unsigned int iheap = 0; iheap < HEAPS; ++iheap) {
		for (unsigned int i = 0; i < BLOCKS; ++i) {
			size_t size = sizes[i % 4];
			block[iheap][i] = rpmalloc_heap_alloc(heap[iheap], size);
			if (!block[iheap][i])
				return test_fail("Failed to allocate from heap");
			memset(block[iheap][i], (int)(0x10 + iheap), size);
		}
	}
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		for (unsigned int j = 0; j < BLOCKS; ++j) {
			if (((uintptr_t)block[ia][i] >> 16) == ((uintptr_t)block[ib][j] >> 16))
				return test_fail("Heaps sharing a heap block allocated from the same page");
		}
	}

	// Another thread frees every block of the first heap into its thread free lists
	thread_arg targ;
	targ.fn = heap_block_share_free_thread;
	targ.arg = block[ia];
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Free thread failed");
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		const unsigned char* ptr = block[ib][i];
		for (size_t ibyte = 0; ibyte < sizes[i % 4]; ++ibyte) {
			if (ptr[ibyte] != (unsigned char)(0x10 + ib))
				return test_fail("Block of a heap sharing a heap block overwritten by cross-thread frees");
		}
	}
	// The first heap reuses its blocks, the second keeps allocating new ones
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		size_t size = sizes[i % 4];
		block[ia][i] = rpmalloc_heap_alloc(heap[ia], size);
		void* extra = rpmalloc_heap_alloc(heap[ib], size);
		if (!block[ia][i] || !extra)
			return test_fail("Failed to allocate from heap");
		memset(block[ia][i], 0x5a, size);
		memset(extra, 0xa5, size);
	}
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		const unsigned char* ptr = block[ib][i];
		for (size_t ibyte = 0; ibyte < sizes[i % 4]; ++ibyte) {
			if (ptr[ibyte] != (unsigned char)(0x10 + ib))
				return test_fail("Block of a heap sharing a heap block overwritten by the other heap");
		}
	}

	// Free all and release the first heap, a heap acquired after it takes its place
	rpmalloc_heap_free_all(heap[ia]);
	rpmalloc_heap_release(heap[ia]);
	heap[ia] = rpmalloc_heap_acquire();
	if (!heap[ia])
		return test_fail("Failed to acquire heap");
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		size_t size = sizes[i % 4];
		void* ptr = rpmalloc_heap_alloc(heap[ia], size);
		if (!ptr)
			return test_fail("Failed to allocate from heap");
		memset(ptr, 0x77, size);
	}
	for (unsigned int iheap = 0; iheap < HEAPS; ++iheap) {
		if (iheap == ia)
			continue;
		for (unsigned int i = 0; i < BLOCKS; ++i) {
			const unsigned char* ptr = block[iheap][i];
			for (size_t ibyte = 0; ibyte < sizes[i % 4]; ++ibyte) {
				if (ptr[ibyte] != (unsigned char)(0x10 + iheap))
					return test_fail("Block of a heap overwritten after the release of a heap sharing its heap block");
			}
		}
	}
	for (unsigned int iheap = 0; iheap < HEAPS; ++iheap) {
		rpmalloc_heap_free_all(heap[iheap]);
		rpmalloc_heap_release(heap[iheap]);
	}

	rpmalloc_finalize();
	printf("Heap block share tests passed\n");
	return 0;
}

static int
test_heapless_free(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS
	// Blocks freed by a thread without a heap must take the generic cross-thread path. The free fast path
	// compares the page key with a key made from the thread heap, which for the fallback heap must match no page,
	// neither the pages of other heaps nor the full and huge block pages taking the generic path. A block
	// pushed as is to the local free list of a page of another heap would later be handed out twice, and a
	// huge block would never be released
	enum { BLOCK_COUNT = 256 };
	const size_t block_size = 4000;  // 4KiB size class, 16 blocks per small page
	void* blocks[BLOCK_COUNT];
	unsigned int block_used = 0;
	heapless_free_arg_t arg;
	memset(&arg, 0, sizeof(arg));

	rpmalloc_initialize(0);

	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	size_t huge_alloc = stats.huge_alloc;

	// The first page of the size class fills up and is marked full by the refill finding it without free
	// blocks, the second page has free blocks. Free a block of each, replaced by new blocks from the second page
	for (unsigned int iblock = 0; iblock < 24; ++iblock)
		blocks[block_used++] = rpmalloc(block_size);
	arg.block[0] = blocks[0];
	arg.block[1] = blocks[23];
	blocks[0] = rpmalloc(block_size);
	blocks[23] = rpmalloc(block_size);
	// A huge block and an aligned huge block, which starts past the first slot of its span
	arg.block[2] = rpmalloc(4 * 1024 * 1024);
	arg.block[3] = rpaligned_alloc(64 * 1024, 3 * 1024 * 1024);
	for (unsigned int iblock = 0; iblock < 4; ++iblock) {
		if (!arg.block[iblock])
			return test_fail("Allocation failed before free from thread without heap");
	}
	if ((uintptr_t)arg.block[3] & (64 * 1024 - 1))
		return test_fail("Aligned huge allocation not aligned");

	thread_arg targ;
	targ.fn = heapless_free_thread;
	targ.arg = &arg;
	uintptr_t thread = thread_run(&targ);
	thread_join(thread);

	// Allocate more blocks of the size class than the pages of the freed blocks hold, then check that no
	// blocks overlap
	while (block_used < BLOCK_COUNT) {
		blocks[block_used] = rpmalloc(block_size);
		if (!blocks[block_used])
			return test_fail("Allocation failed after free from thread without heap");
		++block_used;
	}
	for (unsigned int iblock = 0; iblock < block_used; ++iblock)
		memset(blocks[iblock], (int)(iblock & 0xFF), block_size);
	for (unsigned int iblock = 0; iblock < block_used; ++iblock) {
		const unsigned char* data = blocks[iblock];
		for (size_t ibyte = 0; ibyte < block_size; ++ibyte) {
			if (data[ibyte] != (unsigned char)(iblock & 0xFF))
				return test_fail("Block overlap after free from thread without heap");
		}
	}

	rpmalloc_global_statistics(&stats);
	if (stats.huge_alloc != huge_alloc)
		return test_fail("Huge block freed from thread without heap was not released");

	for (unsigned int iblock = 0; iblock < block_used; ++iblock)
		rpfree(blocks[iblock]);

	rpmalloc_finalize();

	printf("Heapless free tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
typedef struct first_class_huge_free_arg_t {
	rpmalloc_heap_t* heap;
	void* block[2];
	size_t huge_alloc[2];
} first_class_huge_free_arg_t;

static size_t
first_class_huge_alloc(void) {
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	return stats.huge_alloc;
}

static void
first_class_huge_free_thread(void* argp) {
	// Free huge blocks of a first class heap from another thread, with the heap API while the heap is acquired
	// and with rpfree once it is released
	first_class_huge_free_arg_t* arg = argp;
	for (unsigned int iblock = 0; iblock < 2; ++iblock) {
		if (arg->heap)
			rpmalloc_heap_free(arg->heap, arg->block[iblock]);
		else
			rpfree(arg->block[iblock]);
	}
}

static void
first_class_huge_current_thread(void* argp) {
	// Free a huge block allocated before its heap became the thread heap, then free all memory of the heap
	first_class_huge_free_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	arg->huge_alloc[0] = first_class_huge_alloc();
	arg->block[0] = rpmalloc_heap_alloc(heap, 6 * 1024 * 1024);
	rpmalloc_heap_thread_set_current(heap);
	rpfree(arg->block[0]);
	rpmalloc_heap_free_all(heap);
	arg->huge_alloc[1] = first_class_huge_alloc();
}
#endif

static int
test_first_class_huge_free(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS
	// Huge blocks of a first class heap are tracked in its span list for rpmalloc_heap_free_all. A huge block freed
	// on its own must leave the list before its mapping is cached or unmapped, or free_all reads the span of an
	// unmapped mapping, or unmaps a cached mapping that another heap may already have reused. The huge byte count
	// must match the live huge blocks after each free_all. A huge block of the thread heap stays live throughout,
	// so a freed block released a second time lowers the count
	const size_t mib = 1024 * 1024;
	first_class_huge_free_arg_t arg = {0};
	thread_arg targ;
	uintptr_t thread;

	rpmalloc_initialize(0);
	void* live = rpmalloc(3 * mib);
	if (!live)
		return test_fail("Huge allocation failed");
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	// Freeing a null pointer does nothing, as with rpfree
	rpmalloc_heap_free(heap, 0);

	// A block whose mapping is cached when freed and reused by the thread heap before free_all
	void* block = rpmalloc_heap_alloc(heap, 8 * mib);
	if (!block)
		return test_fail("First class heap huge allocation failed");
	memset(block, 1, 8 * mib);
	rpmalloc_heap_free(heap, block);
	void* reuse = rpmalloc(8 * mib);
	if (!reuse)
		return test_fail("Huge allocation failed");
	size_t huge_alloc = first_class_huge_alloc();
	rpmalloc_heap_free_all(heap);
	if (first_class_huge_alloc() != huge_alloc)
		return test_fail("Free all released a huge block freed on its own");
	memset(reuse, 2, 8 * mib);
	rpfree(reuse);

	// A block too large to be cached, unmapped when freed
	block = rpmalloc_heap_alloc(heap, 64 * mib);
	if (!block)
		return test_fail("First class heap huge allocation failed");
	memset(block, 3, mib);
	rpmalloc_heap_free(heap, block);
	huge_alloc = first_class_huge_alloc();
	rpmalloc_heap_free_all(heap);
	if (first_class_huge_alloc() != huge_alloc)
		return test_fail("Free all released an unmapped huge block");

	// Free from the middle, the head and the tail of the list, with aligned, reused and reallocated blocks, then free
	// all with two blocks left in the list
	void* tail = rpmalloc_heap_alloc(heap, 3 * mib);
	void* middle = rpmalloc_heap_aligned_alloc(heap, 64 * 1024, 4 * mib);
	void* head = rpmalloc_heap_alloc(heap, 5 * mib);
	if (!tail || !middle || !head)
		return test_fail("First class heap huge allocation failed");
	rpmalloc_heap_free(heap, middle);
	rpmalloc_heap_free(heap, head);
	void* reused = rpmalloc_heap_alloc(heap, 4 * mib);
	unsigned char* grown = rpmalloc_heap_alloc(heap, 3 * mib);
	if (!reused || !grown)
		return test_fail("First class heap huge allocation failed");
	memset(grown, 4, 3 * mib);
	grown = rpmalloc_heap_realloc(heap, grown, 12 * mib, 0);
	if (!grown)
		return test_fail("First class heap huge reallocation failed");
	for (size_t ibyte = 0; ibyte < (3 * mib); ibyte += 4093) {
		if (grown[ibyte] != 4)
			return test_fail("Data not preserved by first class heap huge reallocation");
	}
	rpmalloc_heap_free(heap, tail);
	rpmalloc_heap_free_all(heap);
	if (first_class_huge_alloc() != huge_alloc)
		return test_fail("Free all did not release exactly the huge blocks left in the heap");

	// Free from another thread with the heap API, then free all
	arg.heap = heap;
	arg.block[0] = rpmalloc_heap_alloc(heap, 4 * mib);
	arg.block[1] = rpmalloc_heap_alloc(heap, 6 * mib);
	if (!arg.block[0] || !arg.block[1])
		return test_fail("First class heap huge allocation failed");
	targ.fn = first_class_huge_free_thread;
	targ.arg = &arg;
	thread = thread_run(&targ);
	thread_join(thread);
	rpmalloc_heap_free_all(heap);
	if (first_class_huge_alloc() != huge_alloc)
		return test_fail("Free all released a huge block freed by another thread");

	// Release the heap with live huge blocks, freed later by another thread, which may adopt the heap
	arg.heap = 0;
	arg.block[0] = rpmalloc_heap_alloc(heap, 4 * mib);
	arg.block[1] = rpmalloc_heap_alloc(heap, 6 * mib);
	if (!arg.block[0] || !arg.block[1])
		return test_fail("First class heap huge allocation failed");
	rpmalloc_heap_release(heap);
	thread = thread_run(&targ);
	thread_join(thread);
	if (first_class_huge_alloc() != huge_alloc)
		return test_fail("Huge blocks of a released first class heap not released");

	// A huge block allocated before its heap became the thread heap and freed after is not released again by
	// free all
	targ.fn = first_class_huge_current_thread;
	thread = thread_run(&targ);
	thread_join(thread);
	if (!arg.block[0])
		return test_fail("First class heap huge allocation failed");
	if (arg.huge_alloc[1] != arg.huge_alloc[0])
		return test_fail("Free all released a huge block freed after the heap became the thread heap");

	rpfree(live);
	rpmalloc_finalize();

	printf("First class heap huge free tests passed\n");
#endif
	return 0;
}

static int
test_large_pages(void) {
	int ret = 0;

	rpmalloc_config_t config = {0};
	config.page_size = 16 * 1024 * 1024;

	rpmalloc_initialize_config(0, &config);

	ret = test_thread_implementation();

	rpmalloc_finalize();

	if (ret == 0)
		printf("Large page config test passed\n");

	return ret;
}

static int
test_huge_pages_alloc(void) {
	// Exercise all page types (small, medium, large) and huge blocks
	const size_t size[] = {16,         1000,            4000,            25 * 1024,
	                       150 * 1024, 2 * 1024 * 1024, 7 * 1024 * 1024, 26 * 1024 * 1024};
	const size_t size_count = sizeof(size) / sizeof(size[0]);
	const size_t alloc_count = 8;
	void* addr[sizeof(size) / sizeof(size[0])][8];
	for (size_t isize = 0; isize < size_count; ++isize) {
		for (size_t ialloc = 0; ialloc < alloc_count; ++ialloc) {
			void* ptr = rpmalloc(size[isize]);
			if (!ptr)
				return test_fail("Allocation failed");
			memset(ptr, 0xab, size[isize]);
			addr[isize][ialloc] = ptr;
		}
	}
	for (size_t isize = 0; isize < size_count; ++isize) {
		for (size_t ialloc = 0; ialloc < alloc_count; ++ialloc) {
			const unsigned char* ptr = addr[isize][ialloc];
			if ((ptr[0] != 0xab) || (ptr[size[isize] - 1] != 0xab))
				return test_fail("Data not preserved in allocation");
			rpfree(addr[isize][ialloc]);
		}
	}
	// Verify zeroed allocations survive the free page commit/decommit cycles (decommit is deferred,
	// force it so the recommit path is exercised)
	rpmalloc_thread_collect();
	for (size_t isize = 0; isize < size_count; ++isize) {
		void* ptr = rpcalloc(1, size[isize]);
		if (!ptr)
			return test_fail("Allocation failed");
		const unsigned char* bytes = ptr;
		for (size_t ibyte = 0; ibyte < size[isize]; ++ibyte) {
			if (bytes[ibyte] != 0)
				return test_fail("Zeroed allocation not zeroed");
		}
		rpfree(ptr);
	}
#if RPMALLOC_TEST_OVERRIDE
	// valloc and pvalloc align to the system page, also where huge pages raise the page size to an alignment the
	// aligned allocation refuses
	size_t page_size = test_system_page_size();
	void* page_block = rpvalloc(1000);
	void* page_rounded = rppvalloc(1000);
	if (!page_block || !page_rounded || ((uintptr_t)page_block & (page_size - 1)) ||
	    ((uintptr_t)page_rounded & (page_size - 1)) || (rpmalloc_usable_size(page_rounded) < page_size))
		return test_fail("valloc or pvalloc did not return a block aligned to the system page");
	rpfree(page_block);
	rpfree(page_rounded);
#endif
	return 0;
}

static int
test_initialize_already(void) {
	// rpmalloc_initialize_config tells a configuration it applied from one it did not, because the allocator was
	// already initialized, and copies back the configuration in effect either way
	rpmalloc_initialize(0);
	rpmalloc_config_t config = {0};
	config.disable_decommit = !rpmalloc_config()->disable_decommit;
	int result = rpmalloc_initialize_config(0, &config);
	if (result != RPMALLOC_ALREADY_INITIALIZED)
		return test_fail("Initialize of an initialized allocator did not report it");
	if (config.disable_decommit != rpmalloc_config()->disable_decommit)
		return test_fail("Initialize did not copy back the configuration in effect");
	if (rpmalloc_initialize(0) != 0)
		return test_fail("Initialize without a configuration of an initialized allocator did not return zero");
	rpmalloc_finalize();
#if !RPMALLOC_TEST_OVERRIDE
	// Applied once the allocator is finalized. A build with ENABLE_DECOMMIT=0 forces disable_decommit, so
	// unmap_on_finalize is checked too, toggled from the configuration in effect
	int unmap_on_finalize = !rpmalloc_config()->unmap_on_finalize;
	memset(&config, 0, sizeof(config));
	config.disable_decommit = 1;
	config.unmap_on_finalize = unmap_on_finalize;
	result = rpmalloc_initialize_config(0, &config);
	if (result != 0)
		return test_fail("Initialize of a finalized allocator did not apply the configuration");
	if (!config.disable_decommit || !rpmalloc_config()->disable_decommit ||
	    (config.unmap_on_finalize != unmap_on_finalize) || (rpmalloc_config()->unmap_on_finalize != unmap_on_finalize))
		return test_fail("Initialize did not apply the configuration");
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
#endif
	printf("Initialize already initialized tests passed\n");
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if !defined(_WIN32) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#include <sys/wait.h>
#include <unistd.h>
#define TEST_MAIN_EXIT 1

static unsigned char* main_exit_block[64];

static void
main_exit_handler(void) {
	// Runs on the last thread, after the main thread released its heap
	void* block = rpmalloc(5000);
	if (!block)
		_exit(4);
	rpfree(block);
}

static void
main_exit_worker(void* arg) {
	(void)sizeof(arg);
	// Not joined, the address sanitizer takes the main thread for already joined
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	for (int iwait = 0; stats.heap_count && (iwait < 5000); ++iwait) {
		thread_sleep(1);
		rpmalloc_global_statistics(&stats);
	}
	if (stats.heap_count)
		_exit(2);
	// The blocks of the main thread stay valid, and their memory is used again
	for (int iloop = 0; iloop < 10; ++iloop) {
		for (int iblock = 0; iblock < 64; ++iblock) {
			size_t size = (size_t)100 << (iblock % 12);
			unsigned char* block = main_exit_block[iblock];
			if (!block || (block[0] != iblock) || (block[size - 1] != iblock))
				_exit(3);
			rpfree(block);
			main_exit_block[iblock] = rpmalloc(size);
			if (main_exit_block[iblock])
				memset(main_exit_block[iblock], iblock, size);
		}
	}
	exit(0);
}

static int
test_main_thread_exit(void) {
	// Runs first, before anything initializes the allocator. The main thread of a child process allocates first and
	// exits with pthread_exit, which releases its heap while the process goes on with another thread
	fflush(stdout);
	pid_t pid = fork();
	if (pid < 0)
		return test_fail("Fork failed");
	if (!pid) {
		// A child that hangs is ended by the signal
		alarm(60);
		for (int iblock = 0; iblock < 64; ++iblock) {
			size_t size = (size_t)100 << (iblock % 12);
			main_exit_block[iblock] = rpmalloc(size);
			if (main_exit_block[iblock])
				memset(main_exit_block[iblock], iblock, size);
		}
		static thread_arg targ;
		targ.fn = main_exit_worker;
		targ.arg = 0;
		if (atexit(main_exit_handler) || !thread_run(&targ))
			_exit(6);
		thread_exit(0);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) != pid)
		return test_fail("Wait for child failed");
	if (WIFEXITED(status) && (WEXITSTATUS(status) == 2))
		return test_fail("Heap of the main thread not released when it exited");
	if (!WIFEXITED(status) || WEXITSTATUS(status))
		return test_fail("Process going on after the main thread exited failed");
	printf("Main thread exit tests passed\n");
	return 0;
}
#endif

static void
exit_heap_thread(void* arg) {
	// Exits without finalizing the thread, the heap is released by the exit
	void* block = rpmalloc(1000);
	if (block)
		atomic_fetch_add((atomic_int*)arg, 1);
	rpfree(block);
	thread_exit(0);
}

static int
test_thread_exit_first(void) {
	// Runs before anything initializes the allocator. The thread of the first allocation of the process exits. The
	// threads after it, each given the thread pointer of the one before, release their heaps at exit all the same. Only
	// the first may keep its heap, on Windows, where it is taken as the main thread
	atomic_int allocated;
	atomic_store(&allocated, 0);
	for (int ithread = 0; ithread < 32; ++ithread) {
		thread_arg targ;
		targ.fn = exit_heap_thread;
		targ.arg = &allocated;
		uintptr_t thread = thread_run(&targ);
		if (!thread)
			return test_fail("Failed to start thread");
		thread_join(thread);
	}
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	rpmalloc_finalize();
	if (atomic_load(&allocated) != 32)
		return test_fail("Allocation failed");
#if defined(_WIN32)
	const size_t kept = 1;
#else
	const size_t kept = 0;
#endif
	if (stats.heap_count > kept)
		return test_fail("Heap of an exited thread not released, after the first thread to allocate exited");
	printf("Thread exit first tests passed\n");
	return 0;
}

static int
test_thread_initialize_first(void) {
	// The allocator is finalized. A thread initialize as the first call initializes the allocator and gives the thread
	// one heap, where the initialization took a thread heap that the call replaced. On Windows the heap of the first
	// thread, which exited, is still in use
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_initialize();
	int initialized = (rpmalloc_initialize_config(0, 0) == RPMALLOC_ALREADY_INITIALIZED);
	rpmalloc_global_statistics(&stats);
	rpmalloc_finalize();
	if (!initialized)
		return test_fail("Thread initialize as the first call did not initialize the allocator");
	if (stats.heap_count > (before.heap_count + 1))
		return test_fail("Thread initialize as the first call took two heaps");
	printf("Thread initialize first tests passed\n");
	return 0;
}

static void
initialize_thread(void* argp) {
	(void)sizeof(argp);
	rpmalloc_thread_initialize();
	void* block = rpmalloc(16);
	rpfree(block);
}

static atomic_int initialize_race_ready;
static atomic_int initialize_race_returned;
static int initialize_race_heap_acquire;
static int initialize_race_heap_failed;

//! Wait until the initialization on the main thread has copied the configuration naming the argument as page name,
//  then initialize the thread, or acquire, use and release a first class heap if initialize_race_heap_acquire is set,
//  while the initialization runs. The page size is set from the start, as the previous initialization of the trial
//  copied it back into the configuration and the finalize kept it. Reads the configuration while it is written, only
//  to time the call, a data race a thread sanitizer reports
static void
initialize_race_thread(void* argp) {
	const rpmalloc_config_t* config = rpmalloc_config();
	atomic_store(&initialize_race_ready, 1);
	while (!atomic_load(&initialize_race_returned) &&
	       (*(const char* const volatile*)&config->page_name != (const char*)argp))
		;
#if RPMALLOC_FIRST_CLASS_HEAPS
	if (initialize_race_heap_acquire) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		void* block = heap ? rpmalloc_heap_alloc(heap, 16) : 0;
		initialize_race_heap_failed = !block;
		if (block)
			rpmalloc_heap_free(heap, block);
		rpmalloc_heap_release(heap);
		return;
	}
#endif
	initialize_thread(0);
}
#endif

static int
test_initialize_after_finalize(void) {
#if !RPMALLOC_TEST_OVERRIDE
	// A heap acquire and a thread initialize after a finalize initialize the allocator again. They took a heap and
	// left the allocator uninitialized, the next finalize doing nothing. The thread initializing the allocator again
	// releases its heap at exit, it was taken as the main thread
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire after finalize failed");
	if (rpmalloc_initialize_config(0, 0) != RPMALLOC_ALREADY_INITIALIZED)
		return test_fail("Heap acquire after finalize did not initialize the allocator");
	void* block = rpmalloc_heap_alloc(heap, 1000);
	if (!block)
		return test_fail("Allocation failed");
	rpmalloc_heap_free(heap, block);
	rpmalloc_heap_release(heap);
	rpmalloc_finalize();
#endif
	thread_arg targ;
	targ.fn = initialize_thread;
	targ.arg = 0;
	thread_join(thread_run(&targ));
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	if (rpmalloc_initialize_config(0, 0) != RPMALLOC_ALREADY_INITIALIZED)
		return test_fail("Thread initialize after finalize did not initialize the allocator");
	if (stats.heap_count)
		return test_fail("Heap of a thread initializing the allocator after finalize not released at thread exit");
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Initialize after finalize tests passed\n");
#endif
	return 0;
}

static int
test_initialize_after_failure(void) {
#if !RPMALLOC_TEST_OVERRIDE
	// A thread initialize and a heap acquire after an initialization failed for huge pages initialize the allocator,
	// on normal pages as the failure cleared enable_huge_pages. Skipped where huge pages are available
	for (int iroute = 0; iroute < (RPMALLOC_FIRST_CLASS_HEAPS ? 2 : 1); ++iroute) {
		rpmalloc_config_t config = {0};
		config.enable_huge_pages = 1;
		config.unmap_on_finalize = 1;
		int result = rpmalloc_initialize_config(0, &config);
		if (result == 0) {
			rpmalloc_finalize();
			memset(&config, 0, sizeof(config));
			rpmalloc_initialize_config(0, &config);
			rpmalloc_finalize();
			printf("Initialize after failure test skipped (huge pages available)\n");
			return 0;
		}
		if (result != -1)
			return test_fail("Allocator already initialized at the start of the initialize after failure test");
		if (iroute == 0) {
			rpmalloc_thread_initialize();
			if (!rpmalloc_is_thread_initialized())
				return test_fail("Thread initialize after a failed initialization did not initialize the thread");
		}
#if RPMALLOC_FIRST_CLASS_HEAPS
		if (iroute == 1) {
			rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
			if (!heap)
				return test_fail("Heap acquire after a failed initialization failed");
			rpmalloc_heap_release(heap);
		}
#endif
		if (rpmalloc_initialize_config(0, 0) != RPMALLOC_ALREADY_INITIALIZED)
			return test_fail("Allocator not initialized after a failed initialization");
		if (rpmalloc_config()->enable_huge_pages)
			return test_fail("Huge pages enabled after a failed initialization");
		rpmalloc_finalize();
	}
	rpmalloc_config_t config = {0};
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Initialize after failure tests passed\n");
#endif
	return 0;
}

static int
test_initialize_race(void) {
#if !RPMALLOC_TEST_OVERRIDE
	// A thread initialize while another thread initializes the allocator waits for the initialization, a thread
	// heap taken before it registered the thread exit destructor was never released. With first class heaps every
	// other trial races a heap acquire, which waits for the initialization too, where it took a heap while the
	// initialization ran. The heap acquire trials pass without the wait as well, the acquire racing the initialization
	// shows only under a thread sanitizer. Needs a second hardware thread
	if (hardware_threads < 2) {
		printf("Initialize race test skipped (one hardware thread)\n");
		return 0;
	}
	static const char race_page_name[] = "rpmalloc-initialize-race";
	static const unsigned int variant_count = RPMALLOC_FIRST_CLASS_HEAPS ? 2 : 1;
	rpmalloc_config_t config;
	for (unsigned int itrial = 0; itrial < 16 * variant_count; ++itrial) {
		memset(&config, 0, sizeof(config));
		config.unmap_on_finalize = 1;
		rpmalloc_initialize_config(0, &config);
		rpmalloc_finalize();
		atomic_store(&initialize_race_ready, 0);
		atomic_store(&initialize_race_returned, 0);
		initialize_race_heap_acquire = (int)(itrial % variant_count);
		initialize_race_heap_failed = 0;
		thread_arg targ;
		targ.fn = initialize_race_thread;
		targ.arg = (void*)(uintptr_t)race_page_name;
		uintptr_t thread = thread_run(&targ);
		if (!thread)
			return test_fail("Unable to create thread");
		while (!atomic_load(&initialize_race_ready))
			thread_yield();
		config.page_name = race_page_name;
		int result = rpmalloc_initialize_config(0, &config);
		atomic_store(&initialize_race_returned, 1);
		thread_join(thread);
		rpmalloc_global_statistics_t stats;
		rpmalloc_global_statistics(&stats);
		rpmalloc_finalize();
		if (result != 0)
			return test_fail("Initialization raced by a thread initialize or a heap acquire not done");
		if (initialize_race_heap_failed)
			return test_fail("Heap acquired during the initialization failed to allocate");
		if (stats.heap_count > 1)
			return test_fail("Heap a thread took during the initialization not released");
	}
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Initialize race tests passed\n");
#endif
	return 0;
}

static int
test_huge_pages(void) {
	rpmalloc_config_t config = {0};
	config.enable_huge_pages = 1;

	// Explicit huge pages now fail initialization when no huge pages are available on the
	// system, rather than silently falling back to normal pages behind a huge page size.
	int init_result = rpmalloc_initialize_config(0, &config);
	if (init_result == RPMALLOC_ALREADY_INITIALIZED) {
		printf("Huge pages test skipped (allocator already initialized)\n");
		return 0;
	}
	if (init_result != 0) {
		printf("Huge pages test skipped (huge pages not supported)\n");
		return 0;
	}

	const rpmalloc_config_t* effective_config = rpmalloc_config();
	if (!effective_config->enable_huge_pages) {
		rpmalloc_finalize();
		return test_fail("Huge pages initialized but not enabled in effective config");
	}
	if (effective_config->page_size < (2 * 1024 * 1024)) {
		rpmalloc_finalize();
		return test_fail("Page size not raised to huge page size");
	}

	int ret = test_huge_pages_alloc();

	rpmalloc_finalize();

	if (ret == 0)
		printf("Huge pages test passed\n");

	return ret;
}

static int
test_transparent_huge_pages(void) {
	rpmalloc_config_t config = {0};
	config.enable_thp = 1;

	rpmalloc_initialize_config(0, &config);

	const rpmalloc_config_t* effective_config = rpmalloc_config();
	int thp_in_use = effective_config->enable_thp;
	if (thp_in_use && effective_config->enable_huge_pages) {
		rpmalloc_finalize();
		return test_fail("Transparent huge pages should not enable explicit huge pages");
	}

	int ret = test_huge_pages_alloc();

#if defined(__linux__)
	size_t thp_size = test_thp_pmd_size();
	// Small page spans cannot use a huge page as large as a span, as the 512MiB huge pages of 64KiB base pages
	if ((ret == 0) && thp_in_use && (thp_size >= (256 * 1024 * 1024)))
		ret = test_fail("Transparent huge pages in use with a huge page too large for small page spans");
	// Huge blocks use huge pages of at most 2MiB
	if ((ret == 0) && thp_in_use && (thp_size <= (2 * 1024 * 1024))) {
		// A huge block mapping ends on a huge page boundary when that adds at most an eighth of its size, so its
		// last huge page can be a huge page
		void* block = rpmalloc((17 * 1024 * 1024) + 1);
		if (!block || (((uintptr_t)block + rpmalloc_usable_size(block)) % thp_size))
			ret = test_fail("Huge block mapping not a whole number of transparent huge pages");
		rpfree(block);
		// A power of two size just above a whole number of huge pages with the block header is not rounded up to
		// another huge page
		block = rpmalloc(4 * 1024 * 1024);
		if (!block || (rpmalloc_usable_size(block) >= ((4 * 1024 * 1024) + (thp_size / 2))))
			ret = test_fail("Huge block mapping rounded up a whole huge page past a power of two size");
		rpfree(block);
	}
#endif

	rpmalloc_finalize();

	if (ret == 0) {
		if (thp_in_use)
			printf("Transparent huge pages test passed\n");
		else
			printf("Transparent huge pages test skipped (not supported)\n");
	}

	return ret;
}

static int
test_named_pages(void) {
	rpmalloc_config_t config = {0};
	char page_name[64] = {0};
	snprintf(page_name, sizeof(page_name), "rpmalloc ::%s::", __func__);
	config.page_name = page_name;
	//config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);

	void* testptr = rpmalloc(16 * 1024 * 1024);
#if defined(__linux__)
	char name[256], buf[4096] = {0};
	int pid = getpid();
	snprintf(name, sizeof(name), "/proc/%d/maps", pid);
	int fd = open(name, O_RDONLY);
	if (fd != -1) {
		ssize_t was_read = read(fd, buf, sizeof(buf));
		(void)sizeof(was_read);
		close(fd);
	}
#endif
	rpfree(testptr);

	rpmalloc_finalize();

	printf("Named pages test passed\n");
#if defined(__linux__)
	// Since it is kernel version and config dependent
	// we do not make an issue out of it.
	if (!strstr(buf, page_name))
		printf("\tbut the page did not get an id as expected\n");
#endif
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
// unmap_on_finalize is a no-op under the standard library override (see rpmalloc.h), so the tests
// that exercise it are compiled only into the no-override test binary (RPMALLOC_TEST_OVERRIDE == 0).
static int
test_finalize_unmap(void) {
	// Exercises heap packing together with unmap_on_finalize, which the other tests leave disabled
	// (they let the OS reclaim memory at exit). Threads repeatedly create and destroy heaps, drawing
	// from the pristine and reuse pools, and first-class heaps draw pristine heaps from the same
	// shared blocks. rpmalloc_finalize then unmaps every shared block exactly once via its owner.
	// Runs with the default page size and with a forced larger page size so many heaps are carved
	// per block.
	size_t page_size[2];
	page_size[0] = 0;
	page_size[1] = 256 * 1024;

	for (unsigned int icfg = 0; icfg < 2; ++icfg) {
		rpmalloc_config_t config = {0};
		config.page_size = page_size[icfg];
		config.unmap_on_finalize = 1;
		rpmalloc_initialize_config(0, &config);

		allocator_thread_arg_t arg = {0};
		arg.loops = test_scale(30);
		arg.passes = test_scale(8);
		arg.datasize[0] = 19;
		arg.datasize[1] = 249;
		arg.datasize[2] = 797;
		arg.datasize[3] = 3;
		arg.datasize[4] = 7949;
		arg.datasize[5] = 34;
		arg.datasize[6] = 389;
		arg.num_datasize = 7;

		size_t num_threads = hardware_threads;
		if (num_threads < 2)
			num_threads = 2;
		if (num_threads > 16)
			num_threads = 16;

		thread_arg targ;
		targ.fn = initfini_thread;
		targ.arg = &arg;

		uintptr_t thread[16];
		for (size_t i = 0; i < num_threads; ++i)
			thread[i] = thread_run(&targ);

#if RPMALLOC_FIRST_CLASS_HEAPS
		// First-class heaps must come back pristine; here they reuse never-used heaps carved from
		// the shared blocks (mapped for the worker heaps or for earlier first-class heaps).
		rpmalloc_heap_t* heap[64];
		for (unsigned int i = 0; i < 64; ++i) {
			heap[i] = rpmalloc_heap_acquire();
			void* p = rpmalloc_heap_alloc(heap[i], 1000 + i * 137);
			if (!p)
				return test_fail("First class allocation failed in finalize unmap test");
			rpmalloc_heap_free(heap[i], p);
		}
		for (unsigned int i = 0; i < 64; ++i)
			rpmalloc_heap_release(heap[i]);
#endif

		int failed = 0;
		for (size_t i = 0; i < num_threads; ++i) {
			if (thread_join(thread[i]) != 0)
				failed = 1;
		}

		rpmalloc_finalize();

		if (failed)
			return test_fail("Thread failed in finalize unmap test");
	}

	printf("Finalize unmap (heap packing) tests passed\n");
	return 0;
}

#if !defined(_WIN32) && RPMALLOC_FIRST_CLASS_HEAPS

// Counting memory interface used by test_heap_packing. Heap control blocks are the only mappings
// requested with alignment 0 (spans and huge blocks use span-size alignment), so counting those
// maps tells us exactly how many heap blocks were mapped. The test drives this single-threaded, so
// a plain counter is sufficient.
static size_t test_pack_block_maps;

static void*
test_pack_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	size_t map_size = size + alignment;
	void* ptr = mmap(0, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (ptr == MAP_FAILED)
		return 0;
	*offset = 0;
	if (alignment) {
		uintptr_t unalign = (uintptr_t)ptr & (uintptr_t)(alignment - 1);
		size_t padding = unalign ? (alignment - unalign) : 0;
		if (padding)
			munmap(ptr, padding);
		ptr = pointer_offset(ptr, padding);
		if (alignment - padding)
			munmap(pointer_offset(ptr, size), alignment - padding);
		map_size = size;
	} else {
		++test_pack_block_maps;
	}
	*mapped_size = map_size;
	return ptr;
}

static void
test_pack_unmap(void* address, size_t offset, size_t mapped_size) {
	munmap(pointer_offset(address, -(ptrdiff_t)offset), mapped_size);
}

static int
test_pack_commit(void* address, size_t size) {
	(void)address;
	(void)size;
	return 0;
}

static int
test_pack_decommit(void* address, size_t size) {
	(void)address;
	(void)size;
	return 0;
}

#endif

static int
test_heap_packing(void) {
	// Regression guard for the heap packing guarantees: many heaps are carved from a single mapped
	// block, and first-class heaps reuse the pristine carved heaps instead of mapping a fresh block
	// each time. Driven single-threaded through a counting memory interface so it is deterministic.
#if defined(_WIN32) || !RPMALLOC_FIRST_CLASS_HEAPS
	printf("Heap packing test skipped\n");
	return 0;
#else
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_pack_map;
	iface.memory_unmap = test_pack_unmap;
	iface.memory_commit = test_pack_commit;
	iface.memory_decommit = test_pack_decommit;

	rpmalloc_config_t config = {0};
	config.page_size = 256 * 1024;  // large page so many heaps pack into one block
	config.unmap_on_finalize = 1;

	test_pack_block_maps = 0;
	rpmalloc_initialize_config(&iface, &config);

	// Initializing the main thread heap maps one block and carves its pristine extras from it
	if (test_pack_block_maps < 1)
		return test_fail("No heap block was mapped at initialize");

	// Acquire first-class heaps one at a time. They must draw pristine carved heaps from the existing
	// block with no new mapping until the block's pristine heaps run out, at which point exactly one
	// new block is mapped. No acquire may map more than one block.
	rpmalloc_heap_t* heap[1024];
	unsigned int reused_before_remap = 0;
	unsigned int acquired = 0;
	while (acquired < 1024) {
		size_t before = test_pack_block_maps;
		heap[acquired] = rpmalloc_heap_acquire();
		if (!heap[acquired])
			return test_fail("First class heap acquire failed");
		size_t after = test_pack_block_maps;
		++acquired;
		if (after == before) {
			++reused_before_remap;
		} else if (after == before + 1) {
			break;  // pristine pool drained, one new block mapped
		} else {
			return test_fail("More than one heap block mapped for a single acquire");
		}
	}

	// Packing and first-class reuse: those acquires were served from the existing block with no new
	// mapping (the loop above errors out otherwise). With a 256KiB page and a heap control block of
	// at most 4KiB a block holds at least 64 heaps; require a comfortably lower bound so the test is
	// robust to heap_t size changes.
	if (reused_before_remap < 16)
		return test_fail("Heap block packed too few heaps, or first class did not reuse pristine heaps");

	for (unsigned int i = 0; i < acquired; ++i)
		rpmalloc_heap_release(heap[i]);
	rpmalloc_finalize();

	printf("Heap packing tests passed (%u first class heaps reused from one block)\n", reused_before_remap);
	return 0;
#endif
}
#endif /* !RPMALLOC_TEST_OVERRIDE */

#if RPMALLOC_FIRST_CLASS_HEAPS
typedef struct huge_count_arg_t {
	size_t current_made;
	size_t current_freed;
	int failed;
} huge_count_arg_t;

static void
huge_count_current_thread(void* argp) {
	// The live huge block count of a first class heap comes along when the heap is made the heap of the thread, less
	// the blocks the heap freed all of
	huge_count_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	void* freed_block = heap ? rpmalloc_heap_alloc(heap, 16 * 1024 * 1024) : 0;
	if (!freed_block) {
		arg->failed = 1;
		return;
	}
	rpmalloc_heap_free_all(heap);
	void* block = rpmalloc_heap_alloc(heap, 16 * 1024 * 1024);
	if (!block) {
		arg->failed = 1;
		return;
	}
	rpmalloc_heap_thread_set_current(heap);
	rpmalloc_thread_statistics_t stats;
	rpmalloc_thread_statistics(&stats);
	arg->current_made = stats.span_use[4].current;
	rpfree(block);
	rpmalloc_thread_statistics(&stats);
	arg->current_freed = stats.span_use[4].current;
	rpmalloc_thread_finalize();
}
#endif

static int
test_thread_statistics(void) {
	// Exercises rpmalloc_thread_statistics / rpmalloc_dump_statistics, which are otherwise never
	// called by the suite. When ENABLE_STATISTICS is disabled the counters read back zero and the
	// strict checks are skipped; the calls must still be safe.
	rpmalloc_initialize(0);

	rpmalloc_thread_statistics_t ts;
	size_t base_current = 0, base_total = 0, base_free = 0;
	rpmalloc_thread_statistics(&ts);
	for (unsigned int i = 0; i < 128; ++i) {
		base_current += ts.size_use[i].alloc_current;
		base_total += ts.size_use[i].alloc_total;
		base_free += ts.size_use[i].free_total;
	}

	enum { N = 100 };
	void* ptr[N];
	for (unsigned int i = 0; i < N; ++i) {
		ptr[i] = rpmalloc(123);
		if (!ptr[i])
			return test_fail("Allocation failed in statistics test");
	}

	rpmalloc_thread_statistics(&ts);
	size_t cur = 0, tot = 0, span_current = 0, span_maps = 0;
	for (unsigned int i = 0; i < 128; ++i) {
		cur += ts.size_use[i].alloc_current;
		tot += ts.size_use[i].alloc_total;
	}
	for (unsigned int i = 0; i < 5; ++i) {
		span_current += ts.span_use[i].current;
		span_maps += ts.span_use[i].map_calls;
	}

	int stats_enabled = (tot > base_total);
	if (stats_enabled) {
		if ((cur - base_current) < N)
			return test_fail("alloc_current did not reflect allocations");
		if ((tot - base_total) < N)
			return test_fail("alloc_total did not reflect allocations");
		if (span_current < 1)
			return test_fail("span current did not reflect mapped spans");
		if (span_maps < 1)
			return test_fail("span map_calls did not reflect mapped spans");
		if (ts.sizecache == 0 && ts.spancache == 0) {
			// At least the partially used page should hold free blocks
			return test_fail("sizecache/spancache both zero after allocations");
		}
	}

	for (unsigned int i = 0; i < N; ++i)
		rpfree(ptr[i]);

	rpmalloc_thread_statistics(&ts);
	size_t cur2 = 0, free2 = 0;
	for (unsigned int i = 0; i < 128; ++i) {
		cur2 += ts.size_use[i].alloc_current;
		free2 += ts.size_use[i].free_total;
	}
	if (stats_enabled) {
		if (cur2 >= cur || (cur - cur2) < N)
			return test_fail("alloc_current did not drop after free");
		if ((free2 - base_free) < N)
			return test_fail("free_total did not reflect frees");
	}

	// Dump must be safe to call (output discarded)
	FILE* f = tmpfile();
	if (f) {
		rpmalloc_dump_statistics(f);
		fclose(f);
	}

	rpmalloc_global_statistics_t gs;
	rpmalloc_global_statistics(&gs);
	if (stats_enabled && (gs.heap_count < 1))
		return test_fail("heap_count should count in-use heaps");

	if (stats_enabled) {
		// The current huge spans count the huge blocks the heap allocated and no thread has freed yet
		rpmalloc_thread_statistics(&ts);
		size_t huge_base = ts.span_use[4].current;
		void* huge[2] = {rpmalloc(16 * 1024 * 1024), rpmalloc(16 * 1024 * 1024)};
		if (!huge[0] || !huge[1])
			return test_fail("Huge allocation failed in statistics test");
		rpmalloc_thread_statistics(&ts);
		if (ts.span_use[4].current != (huge_base + 2))
			return test_fail("span current did not count live huge blocks");
		thread_arg targ;
		targ.fn = defer_free_thread;
		targ.arg = huge[0];
		thread_join(thread_run(&targ));
		rpmalloc_thread_statistics(&ts);
		if (ts.span_use[4].current != (huge_base + 1))
			return test_fail("span current did not drop for a huge block freed by another thread");
		rpfree(huge[1]);
		rpmalloc_thread_statistics(&ts);
		if (ts.span_use[4].current != huge_base)
			return test_fail("span current did not drop for a freed huge block");
#if RPMALLOC_FIRST_CLASS_HEAPS
		huge_count_arg_t count_arg = {0};
		targ.fn = huge_count_current_thread;
		targ.arg = &count_arg;
		thread_join(thread_run(&targ));
		if (count_arg.failed)
			return test_fail("Huge allocation failed in statistics test");
		if ((count_arg.current_made != 1) || (count_arg.current_freed != 0))
			return test_fail("span current did not count the huge blocks of a heap made current");
#endif
	}

	rpmalloc_finalize();
	printf("Thread statistics tests passed%s\n", stats_enabled ? "" : " (statistics disabled)");
	return 0;
}

static int
test_active_statistics(void) {
#if RPMALLOC_FIRST_CLASS_HEAPS
	// The active memory counts the commits of mappings committing on demand, so an unmap subtracts what its mapping
	// committed: freeing every block of a heap brings it back to the value before the heap allocated, as do a trim
	// unmapping a cached huge block and the free of a huge block above the 1 GiB the huge block cache holds, which is
	// unmapped at once, and a huge block grown with mremap adds the grown range only. Starts from a heap holding
	// nothing and an empty huge block cache. Skipped without statistics or with decommit disabled or compiled out,
	// where nothing is counted
	rpmalloc_initialize(0);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire failed");
	rpmalloc_heap_free_all(heap);
	rpmalloc_thread_trim();
	rpmalloc_global_statistics_t start;
	rpmalloc_global_statistics(&start);
	if (!start.mapped || !start.committed || rpmalloc_config()->disable_decommit) {
		rpmalloc_heap_release(heap);
		rpmalloc_finalize();
		printf("Active statistics test skipped\n");
		return 0;
	}
	const size_t mib = 1024 * 1024;
	void* small = rpmalloc_heap_alloc(heap, 64);
	void* huge = rpmalloc_heap_alloc(heap, 20 * mib);
	if (!small || !huge)
		return test_fail("Allocation failed");
	rpmalloc_global_statistics_t used;
	rpmalloc_global_statistics(&used);
	if (used.active < (start.active + 20 * mib))
		return test_fail("Active memory does not count the committed memory of a heap");
	rpmalloc_heap_free_all(heap);
	rpmalloc_global_statistics_t freed;
	rpmalloc_global_statistics(&freed);
	if (freed.active != start.active)
		return test_fail("Active memory not back at its value before the heap allocated once the heap freed all");
	rpmalloc_heap_release(heap);

#if defined(__linux__)
	// Beyond the address range reserved for the block, so it is grown by a remap, not in place
	rpmalloc_global_statistics_t block_start;
	rpmalloc_global_statistics(&block_start);
	void* block = rpmalloc(20 * mib);
	if (!block)
		return test_fail("Allocation failed");
	size_t block_size = rpmalloc_usable_size(block);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics(&before);
	void* grown = rprealloc(block, 300 * mib);
	if (!grown)
		return test_fail("Reallocation failed");
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&after);
	if (!rpmalloc_config()->enable_huge_pages && !rpmalloc_config()->reserve_only &&
	    ((after.active - before.active) != (rpmalloc_usable_size(grown) - block_size)))
		return test_fail("Active memory of a huge block grown with mremap not grown by the committed growth");
	rpfree(grown);
	rpmalloc_thread_trim();
	rpmalloc_global_statistics_t trimmed;
	rpmalloc_global_statistics(&trimmed);
	if (trimmed.active != block_start.active)
		return test_fail("Active memory not back at its value before a huge block once its cached mapping is unmapped");
#endif

#if SIZE_MAX > 0xFFFFFFFFu
	rpmalloc_global_statistics_t uncached_start;
	rpmalloc_global_statistics(&uncached_start);
	void* uncached = rpmalloc(1280 * mib);
	if (!uncached)
		return test_fail("Allocation failed");
	rpmalloc_global_statistics_t uncached_used;
	rpmalloc_global_statistics(&uncached_used);
	if (uncached_used.active < (uncached_start.active + 1280 * mib))
		return test_fail("Active memory does not count the committed memory of a huge block");
	rpfree(uncached);
	rpmalloc_global_statistics_t uncached_freed;
	rpmalloc_global_statistics(&uncached_freed);
	if (uncached_freed.active != uncached_start.active)
		return test_fail("Active memory not back at its value before a huge block once the block is unmapped");
#endif

	rpmalloc_finalize();
	printf("Active statistics tests passed\n");
#endif
	return 0;
}

#define DUMP_RACE_BLOCK_COUNT 65536

typedef struct dump_race_arg_t {
	void* block[2][DUMP_RACE_BLOCK_COUNT];
	atomic_long round_ready;
	atomic_long round_done;
	atomic_int stop;
	long round_count;
	int cpu;
	int failed;
	FILE* file;
} dump_race_arg_t;

static dump_race_arg_t dump_race_arg;

//! Pin the owner and the dumping thread to one CPU on Linux, so the owner runs while the dump is preempted inside its
//  walk: unpinned, that depends on the machine load
static void
dump_race_pin(const dump_race_arg_t* arg) {
#if defined(__linux__)
	if (arg->cpu < 0)
		return;
	cpu_set_t mask;
	CPU_ZERO(&mask);
	CPU_SET(arg->cpu, &mask);
	sched_setaffinity(0, sizeof(mask), &mask);
#else
	(void)sizeof(arg);
#endif
}

static void
dump_race_owner_thread(void* argp) {
	// Each round fills blocks with program data and hands them to the freeing thread. The freed blocks go to the
	// heap level list of full pages, and the next round collects them and writes over their links
	dump_race_arg_t* arg = argp;
	dump_race_pin(arg);
	rpmalloc_thread_initialize();
	for (long round = 0; (round < arg->round_count) && !atomic_load(&arg->stop); ++round) {
		while ((atomic_load(&arg->round_done) < (round - 2)) && !atomic_load(&arg->stop))
			thread_yield();
		void** block = arg->block[round & 1];
		for (unsigned int iblock = 0; iblock < DUMP_RACE_BLOCK_COUNT; ++iblock) {
			block[iblock] = rpmalloc(16);
			if (!block[iblock]) {
				arg->failed = 1;
				atomic_store(&arg->stop, 1);
				break;
			}
			memset(block[iblock], 0x41, 16);
		}
		atomic_store(&arg->round_ready, round);
		while ((atomic_load(&arg->round_done) < (round - 1)) && !atomic_load(&arg->stop))
			thread_yield();
	}
	while ((atomic_load(&arg->round_done) < (arg->round_count - 1)) && !atomic_load(&arg->stop))
		thread_yield();
	rpmalloc_thread_finalize();
}

static void
dump_race_free_thread(void* argp) {
	dump_race_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	for (long round = 0; round < arg->round_count; ++round) {
		while ((atomic_load(&arg->round_ready) < round) && !atomic_load(&arg->stop))
			thread_yield();
		if (atomic_load(&arg->stop))
			break;
		void** block = arg->block[round & 1];
		for (unsigned int iblock = 0; iblock < DUMP_RACE_BLOCK_COUNT; ++iblock)
			rpfree(block[iblock]);
		atomic_store(&arg->round_done, round);
	}
	rpmalloc_thread_finalize();
}

static void
dump_race_dump_thread(void* argp) {
	dump_race_arg_t* arg = argp;
	dump_race_pin(arg);
	while (!atomic_load(&arg->stop)) {
		rewind(arg->file);
		rpmalloc_dump_statistics(arg->file);
	}
	rpmalloc_thread_finalize();
}

static int
test_dump_statistics_concurrent(void) {
	// rpmalloc_dump_statistics while other threads free blocks into the full pages of a heap and its owner collects
	// them and writes program data over them. The leak detection of the dump counted the heap level lists of freed
	// blocks by following their links, which then pointed into program data
	rpmalloc_initialize(0);
	dump_race_arg_t* arg = &dump_race_arg;
	memset(arg, 0, sizeof(dump_race_arg_t));
	atomic_store(&arg->round_ready, -1);
	atomic_store(&arg->round_done, -1);
	arg->round_count = (long)test_scale(64);
	arg->cpu = -1;
#if defined(__linux__)
	cpu_set_t mask;
	CPU_ZERO(&mask);
	if (!sched_getaffinity(0, sizeof(mask), &mask)) {
		for (int icpu = 0; (icpu < CPU_SETSIZE) && (arg->cpu < 0); ++icpu) {
			if (CPU_ISSET(icpu, &mask))
				arg->cpu = icpu;
		}
	}
#endif
	arg->file = tmpfile();
	if (!arg->file)
		return test_fail("Unable to create temporary file");
	thread_arg owner_arg = {dump_race_owner_thread, arg};
	thread_arg free_arg = {dump_race_free_thread, arg};
	thread_arg dump_arg = {dump_race_dump_thread, arg};
	uintptr_t dump_thread = thread_run(&dump_arg);
	uintptr_t owner_thread = thread_run(&owner_arg);
	uintptr_t free_thread = thread_run(&free_arg);
	thread_join(owner_thread);
	thread_join(free_thread);
	atomic_store(&arg->stop, 1);
	thread_join(dump_thread);
	fclose(arg->file);
	if (arg->failed)
		return test_fail("Allocation failed in concurrent statistics dump test");
	rpmalloc_finalize();
	printf("Concurrent statistics dump tests passed\n");
	return 0;
}

//! Blocks allocated and not freed, or freed but not yet pushed to their owner, as reported by leak
//  detection (allocated blocks minus the blocks waiting in the deferred cross-thread free lists). Exact
//  while no other thread uses the allocator. Returns -1 when leak detection is not built in
static long long
test_outstanding_blocks(void) {
	long long outstanding = -1;
	FILE* file = tmpfile();
	if (!file)
		return -1;
	rpmalloc_dump_statistics(file);
	fflush(file);
	rewind(file);
	char line[256];
	while (fgets(line, sizeof(line), file)) {
		if (sscanf(line, "Outstanding blocks: %lld", &outstanding) == 1)
			break;
	}
	fclose(file);
	return outstanding;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
typedef struct dump_unmap_arg_t {
	FILE* file;
	atomic_int stop;
} dump_unmap_arg_t;

static void
dump_unmap_dump_thread(void* argp) {
	dump_unmap_arg_t* arg = argp;
	while (!atomic_load(&arg->stop)) {
		rewind(arg->file);
		rpmalloc_dump_statistics(arg->file);
	}
	rpmalloc_thread_finalize();
}

//! Allocate and free blocks of each page type from the heap, or from the heap of the thread if null, leaving it with
//  spans and no block
static int
dump_unmap_fill(rpmalloc_heap_t* heap) {
	static const size_t size[4] = {100, 6000, 40000, 300000};
	void* block[64];
	for (int iblock = 0; iblock < 64; ++iblock) {
		block[iblock] = heap ? rpmalloc_heap_alloc(heap, size[iblock & 3]) : rpmalloc(size[iblock & 3]);
		if (!block[iblock])
			return 1;
	}
	for (int iblock = 0; iblock < 64; ++iblock) {
		if (heap)
			rpmalloc_heap_free(heap, block[iblock]);
		else
			rpfree(block[iblock]);
	}
	return 0;
}

//! Free all of first class heaps while they are listed, as the statistics dump heap unmap test races
static int
dump_unmap_cycle(void) {
	// A configured heap reusing a released heap that holds spans unmaps them, and so does a configured heap released
	// holding spans and no block, by rpmalloc_heap_release or by a switch away from it as the heap of the thread
	rpmalloc_heap_config_t named_config = {0, "rpmalloc-test-dump"};
	rpmalloc_heap_t* reused = rpmalloc_heap_acquire();
	if (!reused || dump_unmap_fill(reused))
		return 1;
	rpmalloc_heap_release(reused);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&named_config);
	if (!heap || dump_unmap_fill(heap))
		return 1;
	rpmalloc_heap_release(heap);
	heap = rpmalloc_heap_acquire_ex(&named_config);
	if (!heap)
		return 1;
	rpmalloc_heap_thread_set_current(heap);
	int failed = dump_unmap_fill(0);
	rpmalloc_heap_thread_set_current(0);
	return failed;
}
#endif

static int
test_dump_statistics_heap_unmap(void) {
	// rpmalloc_dump_statistics with leak detection walks the spans of every listed heap under the heap lock while
	// another thread frees all of first class heaps: rpmalloc_heap_acquire_ex reusing a released heap that holds spans,
	// and the release of a configured heap holding spans and no block, take them under the lock and unmap them after
	// it. A dump reading spans unmapped meanwhile crashed
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_initialize(0);
	if (test_outstanding_blocks() < 0) {
		rpmalloc_finalize();
		printf("Statistics dump heap unmap test skipped (no leak detection)\n");
		return 0;
	}
	dump_unmap_arg_t arg;
	arg.file = tmpfile();
	if (!arg.file)
		return test_fail("Unable to create temporary file");
	atomic_store(&arg.stop, 0);
	thread_arg dump_arg = {dump_unmap_dump_thread, &arg};
	uintptr_t dump_thread = thread_run(&dump_arg);
	if (!dump_thread)
		return test_fail("Failed to start thread in statistics dump heap unmap test");
	int failed = 0;
	unsigned int cycle_count = test_scale(2000);
	for (unsigned int icycle = 0; (icycle < cycle_count) && !failed; ++icycle)
		failed = dump_unmap_cycle();
	atomic_store(&arg.stop, 1);
	thread_join(dump_thread);
	fclose(arg.file);
	if (failed)
		return test_fail("Allocation failed in statistics dump heap unmap test");
	rpmalloc_finalize();
	printf("Statistics dump heap unmap tests passed\n");
#endif
	return 0;
}

#define REMOTE_FREE_EXIT 0
#define REMOTE_FREE_FINALIZE 1
#define REMOTE_FREE_COLLECT 2

// Bytes of blocks a thread free chain holds before it is pushed, as the library is built (256KiB by default)
#ifndef THREAD_FREE_CHAIN_LIMIT_BYTES
#define THREAD_FREE_CHAIN_LIMIT_BYTES (256 * 1024)
#endif
// Length of the run of frees into one page that ends the frees in collect mode
#define REMOTE_FREE_RUN 96

typedef struct remote_free_arg_t {
	void** blocks;
	size_t count;
	int mode;
	atomic_int state;
} remote_free_arg_t;

static void
remote_free_thread(void* argp) {
	remote_free_arg_t* arg = argp;
	// In exit mode the thread calls nothing but rpfree, so it has no heap (unless the runtime allocates
	// on its behalf) and its free chain is pushed by the thread exit destructor
	if (arg->mode != REMOTE_FREE_EXIT)
		rpmalloc_thread_initialize();
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[iblock]);
	if (arg->mode == REMOTE_FREE_COLLECT) {
		atomic_store(&arg->state, 1);
		while (atomic_load(&arg->state) != 2)
			thread_yield();
		rpmalloc_thread_collect();
		atomic_store(&arg->state, 3);
		while (atomic_load(&arg->state) != 4)
			thread_yield();
	}
	if (arg->mode != REMOTE_FREE_EXIT)
		rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
test_remote_free_flush(void) {
	// A thread freeing blocks into pages of another heap links consecutive frees into the same page in a
	// thread local chain, invisible to the owner until pushed. Verify the chain is pushed at the thread
	// exit destructor (for a thread without a heap), at rpmalloc_thread_finalize and at
	// rpmalloc_thread_collect, that a chain is pushed once it holds THREAD_FREE_CHAIN_LIMIT_BYTES of blocks,
	// that frees into medium large pages are not chained and that the owner reuses the blocks. The
	// outstanding block count is only available with leak detection, otherwise only the free paths are
	// exercised
	rpmalloc_initialize(0);

	enum { BLOCKS = 4000 };
	static void* block[BLOCKS];
	static void* ordered[BLOCKS];
	const size_t block_size[3] = {64, 6000, 33000};
	// Blocks of 64 bytes are in small pages (64KiB), blocks of 6000 bytes in medium small pages (1MiB) and
	// blocks of 33000 bytes in medium large pages (4MiB), all aligned to their size
	const uintptr_t page_mask[3] = {~(uintptr_t)(64 * 1024 - 1), ~(uintptr_t)(1024 * 1024 - 1),
	                                ~(uintptr_t)(4 * 1024 * 1024 - 1)};
	for (int mode = REMOTE_FREE_EXIT; mode <= REMOTE_FREE_COLLECT; ++mode) {
		for (unsigned int isize = 0; isize < 3; ++isize) {
			// Several pages of each size, so the frees switch pages and the owner marks pages full
			size_t count = (isize == 0) ? BLOCKS : (BLOCKS / 16);
			long long baseline = test_outstanding_blocks();
			for (size_t iblock = 0; iblock < count; ++iblock) {
				block[iblock] = rpmalloc(block_size[isize]);
				if (!block[iblock])
					return test_fail("Allocation failed in remote free test");
				memset(block[iblock], 0x5a, block_size[isize]);
			}
			if ((baseline >= 0) && (test_outstanding_blocks() != (baseline + (long long)count)))
				return test_fail("Outstanding block count does not include allocations");

			long long held = 0;
			if (mode == REMOTE_FREE_COLLECT) {
				// End the frees with a run of REMOTE_FREE_RUN frees into one page. The other blocks of that
				// page are freed first and the blocks of the other pages in between, so the run starts a new
				// chain after its first block and leaves a known number of blocks in the chain
				uintptr_t run_page = 0;
				for (size_t iblock = 0; (iblock < count) && !run_page; ++iblock) {
					uintptr_t page = (uintptr_t)block[iblock] & page_mask[isize];
					size_t in_page = 0;
					for (size_t jblock = 0; jblock < count; ++jblock)
						in_page += (((uintptr_t)block[jblock] & page_mask[isize]) == page) ? 1 : 0;
					if ((in_page >= REMOTE_FREE_RUN) && (in_page < count))
						run_page = page;
				}
				if (!run_page)
					return test_fail("No page holds a run of blocks in remote free test");
				size_t ordered_count = 0;
				for (int pass = 0; pass < 3; ++pass) {
					size_t in_page = 0;
					for (size_t iblock = 0; iblock < count; ++iblock) {
						int is_run_page = (((uintptr_t)block[iblock] & page_mask[isize]) == run_page);
						int in_run = is_run_page && (in_page++ < REMOTE_FREE_RUN);
						if (((pass == 0) && is_run_page && !in_run) || ((pass == 1) && !is_run_page) ||
						    ((pass == 2) && in_run))
							ordered[ordered_count++] = block[iblock];
					}
				}
				memcpy(block, ordered, count * sizeof(void*));
				// The first block of the run is pushed at once, the rest are chained and pushed whenever the
				// chain holds THREAD_FREE_CHAIN_LIMIT_BYTES of blocks, which a small page never fills. Frees into
				// a medium large page are all pushed at once
				held = (isize < 2) ? (REMOTE_FREE_RUN - 1) : 0;
#if THREAD_FREE_CHAIN_LIMIT_BYTES
				long long class_size = (long long)rpmalloc_usable_size(block[0]);
				long long chain_max = (THREAD_FREE_CHAIN_LIMIT_BYTES + class_size - 1) / class_size;
				held %= chain_max;
#endif
			}

			remote_free_arg_t arg;
			arg.blocks = block;
			arg.count = count;
			arg.mode = mode;
			atomic_init(&arg.state, 0);
			thread_arg targ;
			targ.fn = remote_free_thread;
			targ.arg = &arg;
			uintptr_t thread = thread_run(&targ);
			if (!thread)
				return test_fail("Failed to start thread in remote free test");
			if (mode == REMOTE_FREE_COLLECT) {
				while (atomic_load(&arg.state) != 1)
					thread_yield();
				// The end of the run of frees into the last page is held in the freeing thread's chain
				if ((baseline >= 0) && (test_outstanding_blocks() != (baseline + held)))
					return test_fail("Remote free chain does not hold the expected blocks before collect");
				atomic_store(&arg.state, 2);
				while (atomic_load(&arg.state) != 3)
					thread_yield();
				if ((baseline >= 0) && (test_outstanding_blocks() != baseline))
					return test_fail("Remote free chain not pushed by thread collect");
				atomic_store(&arg.state, 4);
			}
			if (thread_join(thread) != 0)
				return test_fail("Thread failed in remote free test");
			if ((baseline >= 0) && (test_outstanding_blocks() != baseline))
				return test_fail("Remote free chain not pushed at thread exit or finalize");

			// The owner picks the blocks up again
			for (size_t iblock = 0; iblock < count; ++iblock) {
				block[iblock] = rpmalloc(block_size[isize]);
				if (!block[iblock])
					return test_fail("Allocation failed in remote free test");
			}
			for (size_t iblock = 0; iblock < count; ++iblock)
				rpfree(block[iblock]);
			if ((baseline >= 0) && (test_outstanding_blocks() != baseline))
				return test_fail("Outstanding block count does not match after local frees");
		}
	}

	rpmalloc_finalize();
	printf("Remote free flush tests passed\n");
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS

typedef struct released_heap_arg_t {
	void** blocks;
	size_t count;
	atomic_int state;
} released_heap_arg_t;

static void
released_heap_thread(void* argp) {
	released_heap_arg_t* arg = argp;
	// The thread takes the released first class heap from the heap queue as its thread heap
	rpmalloc_thread_initialize();
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		arg->blocks[iblock] = rpmalloc(64);
	atomic_store(&arg->state, 1);
	while (atomic_load(&arg->state) != 2)
		thread_yield();
	rpmalloc_thread_finalize();
	thread_exit(0);
}

#endif

static int
test_released_heap_batching(void) {
	// A released first class heap is taken over as the heap of the next thread that needs one. The first class
	// heap functions must not be called on it once released, so cross-thread frees into its pages are chained as
	// for any thread heap. Starts from unmapped heaps so the released heap is the only one in the heap queue,
	// skipped when another heap is taken over (the override build cannot unmap at finalize)
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize(0);

	// The first class heap allocates from another size class than the thread taking it over, a page initialized
	// while the heap was first class keeps its frees unchained until it is initialized again
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	rpmalloc_heap_free(heap, rpmalloc_heap_alloc(heap, 1000));
	rpmalloc_heap_release(heap);

	enum { BLOCKS = 1000 };
	static void* block[BLOCKS];
	released_heap_arg_t arg;
	arg.blocks = block;
	arg.count = BLOCKS;
	atomic_init(&arg.state, 0);
	thread_arg targ;
	targ.fn = released_heap_thread;
	targ.arg = &arg;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in released heap test");
	while (atomic_load(&arg.state) != 1)
		thread_yield();

	int taken_over = (rpmalloc_get_heap_for_ptr(block[0]) == heap);
	long long baseline = test_outstanding_blocks();
	for (size_t iblock = 0; iblock < BLOCKS; ++iblock)
		rpfree(block[iblock]);
	// The frees after the first one into the page of the last block are held in the chain of this thread, a
	// small page never fills the chain limit
	const uintptr_t page_mask = ~(uintptr_t)(64 * 1024 - 1);
	long long run = 0;
	for (size_t iblock = BLOCKS;
	     (iblock > 0) && (((uintptr_t)block[iblock - 1] & page_mask) == ((uintptr_t)block[BLOCKS - 1] & page_mask));
	     --iblock)
		++run;
	long long outstanding = test_outstanding_blocks();
	rpmalloc_thread_collect();
	long long collected = test_outstanding_blocks();

	atomic_store(&arg.state, 2);
	if (thread_join(thread) != 0)
		return test_fail("Thread failed in released heap test");

	if (!taken_over) {
		printf("Released heap batching test skipped (another heap taken over)\n");
	} else if (baseline >= 0) {
		if (outstanding != (baseline - BLOCKS + run - 1))
			return test_fail("Cross-thread frees into a released first class heap taken over by a thread not chained");
		if (collected != (baseline - BLOCKS))
			return test_fail("Chain of frees into a released first class heap not pushed by thread collect");
	}
	rpmalloc_finalize();
	printf("Released heap batching tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS

enum { RELEASED_FREE_BLOCKS = 1024, RELEASED_ADOPT_BLOCKS = 2048, RELEASED_FREE_THREADS = 2 };

typedef struct released_free_test_t {
	void* leftover[RELEASED_FREE_BLOCKS];
	uint64_t* adopted[RELEASED_ADOPT_BLOCKS];
	rpmalloc_heap_t* heap;
	//! Number of freeing threads freeing the leftover blocks of the current iteration
	int free_threads;
	//! Iteration the threads get ready for, and the iteration started once all are ready
	atomic_int iteration;
	atomic_int go;
	atomic_int free_ready[RELEASED_FREE_THREADS];
	atomic_int free_done[RELEASED_FREE_THREADS];
	atomic_int adopt_ready;
	atomic_int adopt_done;
	atomic_int quit;
	int adopted_count;
	int corrupt_count;
} released_free_test_t;

typedef struct released_free_thread_arg_t {
	released_free_test_t* test;
	int index;
} released_free_thread_arg_t;

static void
released_free_wait(atomic_int* value, int expected) {
	while (atomic_load(value) != expected)
		thread_yield();
}

static void
released_free_thread(void* argp) {
	released_free_thread_arg_t* arg = argp;
	released_free_test_t* test = arg->test;
	rpmalloc_thread_initialize();
	atomic_store(&test->free_done[arg->index], 0);
	int seen = 0;
	while (!atomic_load(&test->quit)) {
		int iteration = atomic_load(&test->iteration);
		if (iteration == seen) {
			thread_yield();
			continue;
		}
		seen = iteration;
		atomic_store(&test->free_ready[arg->index], iteration);
		released_free_wait(&test->go, iteration);
		for (int iblock = RELEASED_FREE_BLOCKS - 1 - arg->index; (arg->index < test->free_threads) && (iblock >= 0);
		     iblock -= test->free_threads)
			rpfree(test->leftover[iblock]);
		atomic_store(&test->free_done[arg->index], iteration);
	}
}

//! The thread takes the released heap as its thread heap at its first allocation, and stays alive until the test
//  ends so that its heap is not queued for the next iteration's thread to take instead
static void
released_adopt_thread(void* argp) {
	released_free_test_t* test = argp;
	int iteration = atomic_load(&test->iteration);
	atomic_store(&test->adopt_ready, iteration);
	released_free_wait(&test->go, iteration);
	int corrupt = 0;
	for (int iblock = 0; iblock < RELEASED_ADOPT_BLOCKS; ++iblock) {
		uint64_t* block = rpmalloc(64);
		test->adopted[iblock] = block;
		if (!block) {
			corrupt = 1;
			continue;
		}
		block[1] = ((uint64_t)iteration << 32) | (uint64_t)iblock;
		block[2] = ~block[1];
	}
	for (int iblock = 0; iblock < RELEASED_ADOPT_BLOCKS; ++iblock) {
		uint64_t* block = test->adopted[iblock];
		if (block && ((block[1] != (((uint64_t)iteration << 32) | (uint64_t)iblock)) || (block[2] != ~block[1])))
			corrupt = 1;
	}
	if (test->adopted[0] && (rpmalloc_get_heap_for_ptr(test->adopted[0]) == test->heap))
		++test->adopted_count;
	if (corrupt) {
		++test->corrupt_count;
	} else {
		for (int iblock = 0; iblock < RELEASED_ADOPT_BLOCKS; ++iblock)
			rpfree(test->adopted[iblock]);
	}
	atomic_store(&test->adopt_done, iteration);
	while (!atomic_load(&test->quit))
		thread_sleep(10);
}

#endif

static int
test_released_heap_free(void) {
	// The blocks a first class heap still holds when released are freed by other threads, either one thread while a
	// new thread takes the released heap as its thread heap at its first allocation, or two threads at once before a
	// new thread takes it. A released heap is freed into through the cross-thread path, a free taken as local raced
	// with the allocations of the new thread and handed out blocks twice. Starts from unmapped heaps so the released
	// heap is the only one in the heap queue (the override build cannot unmap at finalize, threads may take other
	// heaps first)
#if RPMALLOC_FIRST_CLASS_HEAPS
#if !RPMALLOC_TEST_OVERRIDE
	test_initialize_unmapped();
#else
	rpmalloc_initialize(0);
#endif
	static released_free_test_t test;
	memset(&test, 0, sizeof(test));
	// Each iteration keeps a thread and the span of its heap, 256MiB of address space
	const int iterations = (sizeof(void*) > 4) ? (int)test_scale(128) : 2;
	enum { MAX_ITERATIONS = 2 * 128 };
	static uintptr_t adopt_thread[MAX_ITERATIONS];
	static thread_arg adopt_arg[MAX_ITERATIONS];
	released_free_thread_arg_t free_arg[RELEASED_FREE_THREADS];
	thread_arg free_targ[RELEASED_FREE_THREADS];
	uintptr_t free_thread[RELEASED_FREE_THREADS];
	for (int ithread = 0; ithread < RELEASED_FREE_THREADS; ++ithread) {
		free_arg[ithread].test = &test;
		free_arg[ithread].index = ithread;
		free_targ[ithread].fn = released_free_thread;
		free_targ[ithread].arg = &free_arg[ithread];
		atomic_store(&test.free_done[ithread], -1);
		free_thread[ithread] = thread_run(&free_targ[ithread]);
		if (!free_thread[ithread])
			return test_fail("Failed to start thread in released heap free test");
		// The freeing thread takes its heap before a heap is released
		released_free_wait(&test.free_done[ithread], 0);
	}

	int thread_count = 0;
	for (int iteration = 1; iteration <= 2 * iterations; ++iteration) {
		int two_threads = (iteration > iterations);
		test.free_threads = two_threads ? 2 : 1;
		test.heap = rpmalloc_heap_acquire();
		if (!test.heap)
			return test_fail("Heap acquire failed");
		for (int iblock = 0; iblock < RELEASED_FREE_BLOCKS; ++iblock) {
			test.leftover[iblock] = rpmalloc_heap_alloc(test.heap, 64);
			if (!test.leftover[iblock])
				return test_fail("Allocation failed");
		}
		rpmalloc_heap_release(test.heap);

		atomic_store(&test.iteration, iteration);
		adopt_arg[thread_count].fn = released_adopt_thread;
		adopt_arg[thread_count].arg = &test;
		if (!two_threads) {
			adopt_thread[thread_count] = thread_run(&adopt_arg[thread_count]);
			if (!adopt_thread[thread_count])
				return test_fail("Failed to start thread in released heap free test");
			released_free_wait(&test.adopt_ready, iteration);
		}
		for (int ithread = 0; ithread < RELEASED_FREE_THREADS; ++ithread)
			released_free_wait(&test.free_ready[ithread], iteration);
		atomic_store(&test.go, iteration);
		for (int ithread = 0; ithread < RELEASED_FREE_THREADS; ++ithread)
			released_free_wait(&test.free_done[ithread], iteration);
		if (two_threads) {
			adopt_thread[thread_count] = thread_run(&adopt_arg[thread_count]);
			if (!adopt_thread[thread_count])
				return test_fail("Failed to start thread in released heap free test");
		}
		++thread_count;
		released_free_wait(&test.adopt_done, iteration);
		if (test.corrupt_count)
			break;
	}

	atomic_store(&test.quit, 1);
	for (int ithread = 0; ithread < RELEASED_FREE_THREADS; ++ithread)
		thread_join(free_thread[ithread]);
	for (int ithread = 0; ithread < thread_count; ++ithread)
		thread_join(adopt_thread[ithread]);
	if (test.corrupt_count)
		return test_fail("Blocks handed out twice by a released first class heap freed into by other threads");
	rpmalloc_finalize();
	if (!test.adopted_count)
		printf("Released heap free test skipped (other heaps taken)\n");
	else
		printf("Released heap free tests passed\n");
#endif
	return 0;
}

typedef struct chain_test_arg_t {
	void** blocks;
	size_t count;
	int result;
	atomic_int state;
} chain_test_arg_t;

static void
chain_test_wait(atomic_int* state, int value) {
	while (atomic_load(state) != value)
		thread_yield();
}

//! Check that the blocks are all in one small page (64KiB), as blocks allocated in a row from a heap with no
//  page of their size class yet are
static int
chain_test_one_page(void** block, size_t count) {
	const uintptr_t page_mask = ~(uintptr_t)(64 * 1024 - 1);
	for (size_t iblock = 0; iblock < count; ++iblock) {
		if (!block[iblock] || (((uintptr_t)block[iblock] & page_mask) != ((uintptr_t)block[0] & page_mask)))
			return 0;
	}
	return 1;
}

#if RPMALLOC_FIRST_CLASS_HEAPS

static void
heap_switch_thread(void* argp) {
	chain_test_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[iblock]);
	atomic_store(&arg->state, 1);
	chain_test_wait(&arg->state, 2);
	rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
	atomic_store(&arg->state, 3);
	chain_test_wait(&arg->state, 4);
	rpmalloc_heap_thread_set_current(0);
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[arg->count + iblock]);
	atomic_store(&arg->state, 5);
	chain_test_wait(&arg->state, 6);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static void
first_class_owner_thread(void* argp) {
	chain_test_arg_t* arg = argp;
	// A first class heap set as the heap of a thread is owned by that thread, frees from other threads into its
	// pages are cross-thread frees. Without an owner thread every free into its pages is a local free
	rpmalloc_thread_initialize();
	rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		arg->blocks[iblock] = rpmalloc(64);
	atomic_store(&arg->state, 1);
	chain_test_wait(&arg->state, 2);
	// The heap picks the blocks up again
	for (size_t iblock = 0; iblock < arg->count; ++iblock) {
		arg->blocks[iblock] = rpmalloc(64);
		if (!arg->blocks[iblock])
			arg->result = -1;
	}
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[iblock]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

#endif

static int
test_heap_switch_flush(void) {
	// A thread switching heap with rpmalloc_heap_thread_set_current pushes its free chain, and a thread switched to
	// a null heap has the fallback heap and chains as a thread that has not allocated, pushing the chain when it is
	// finalized. Starts from unmapped heaps so the blocks the main thread allocates are in one page (the override
	// build cannot unmap at finalize)
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize(0);

	enum { RUN = 96 };
	static void* block[2 * RUN];
	long long baseline = test_outstanding_blocks();
	for (size_t iblock = 0; iblock < 2 * RUN; ++iblock)
		block[iblock] = rpmalloc(64);
	if ((baseline >= 0) && !chain_test_one_page(block, 2 * RUN))
		return test_fail("Blocks not allocated in one page in heap switch test");

	chain_test_arg_t arg;
	arg.blocks = block;
	arg.count = RUN;
	arg.result = 0;
	atomic_init(&arg.state, 0);
	thread_arg targ;
	targ.fn = heap_switch_thread;
	targ.arg = &arg;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in heap switch test");
	// The first free of the run is pushed at once, the rest are held in the chain
	chain_test_wait(&arg.state, 1);
	long long held = test_outstanding_blocks();
	atomic_store(&arg.state, 2);
	chain_test_wait(&arg.state, 3);
	long long switched = test_outstanding_blocks();
	atomic_store(&arg.state, 4);
	chain_test_wait(&arg.state, 5);
	long long fallback = test_outstanding_blocks();
	atomic_store(&arg.state, 6);
	if (thread_join(thread) != 0)
		return test_fail("Thread failed in heap switch test");

	if (baseline >= 0) {
		if (held != (baseline + (2 * RUN) - 1))
			return test_fail("Cross-thread frees into one page not held in the free chain");
		if (switched != (baseline + RUN))
			return test_fail("Free chain not pushed when switching the thread heap");
		if (fallback != (baseline + RUN - 1))
			return test_fail("Cross-thread frees not chained by a thread switched to a null heap");
	}
	rpmalloc_finalize();
	printf("Heap switch chain flush tests passed\n");
#endif
	return 0;
}

static int
test_first_class_unbatched(void) {
	// Cross-thread frees into the pages of a first class heap are not chained, rpmalloc_heap_free_all unmaps the
	// pages regardless of the blocks other threads hold. Starts from unmapped heaps so the first class heap is
	// pristine and gives one page to the blocks (the override build cannot unmap at finalize)
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize(0);

	enum { RUN = 96 };
	static void* block[RUN];
	chain_test_arg_t arg;
	arg.blocks = block;
	arg.count = RUN;
	arg.result = 0;
	atomic_init(&arg.state, 0);
	long long baseline = test_outstanding_blocks();
	thread_arg targ;
	targ.fn = first_class_owner_thread;
	targ.arg = &arg;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in first class heap free test");
	chain_test_wait(&arg.state, 1);
	if ((baseline >= 0) && !chain_test_one_page(block, RUN))
		return test_fail("Blocks not allocated in one page in first class heap free test");
	long long allocated = test_outstanding_blocks();
	for (size_t iblock = 0; iblock < RUN; ++iblock)
		rpfree(block[iblock]);
	long long freed = test_outstanding_blocks();
	atomic_store(&arg.state, 2);
	if (thread_join(thread) != 0)
		return test_fail("Thread failed in first class heap free test");
	long long reused = test_outstanding_blocks();

	if (arg.result)
		return test_fail("Allocation failed in first class heap free test");
	if (baseline >= 0) {
		if (allocated != (baseline + RUN))
			return test_fail("Outstanding block count does not include first class heap allocations");
		if (freed != baseline)
			return test_fail("Cross-thread frees into a first class heap page held in a free chain");
		if (reused != baseline)
			return test_fail("Outstanding block count does not match after first class heap reuse");
	}
	rpmalloc_finalize();
	printf("First class heap unbatched free tests passed\n");
#endif
	return 0;
}

static void
takeover_owner_thread(void* argp) {
	chain_test_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	for (size_t iblock = 0; iblock < 2 * arg->count; ++iblock)
		arg->blocks[iblock] = rpmalloc(64);
	atomic_store(&arg->state, 1);
	chain_test_wait(&arg->state, 2);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static void
takeover_free_thread(void* argp) {
	chain_test_arg_t* arg = argp;
	// Frees without a heap, holding all but the first block of the run in the chain
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[iblock]);
	atomic_store(&arg->state, 3);
	chain_test_wait(&arg->state, 4);
	// Takes over the heap the owner released, which holds the chain page, so the following frees into the page
	// are frees into the own heap
	rpmalloc_thread_initialize();
	for (size_t iblock = 0; iblock < arg->count; ++iblock)
		rpfree(arg->blocks[arg->count + iblock]);
	atomic_store(&arg->state, 5);
	chain_test_wait(&arg->state, 6);
	rpmalloc_thread_collect();
	atomic_store(&arg->state, 7);
	chain_test_wait(&arg->state, 8);
	// Every block is handed out once, a block handed out twice has its index overwritten
	size_t total = 2 * arg->count;
	for (size_t iblock = 0; iblock < total; ++iblock) {
		arg->blocks[iblock] = rpmalloc(64);
		if (arg->blocks[iblock])
			*(size_t*)arg->blocks[iblock] = iblock;
	}
	for (size_t iblock = 0; iblock < total; ++iblock) {
		if (!arg->blocks[iblock] || (*(size_t*)arg->blocks[iblock] != iblock))
			arg->result = -1;
	}
	for (size_t iblock = 0; iblock < total; ++iblock)
		rpfree(arg->blocks[iblock]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
test_heap_takeover_held_chain(void) {
	// A thread without a heap holds blocks of a page of another thread heap in its free chain when the owner
	// thread exits and the freeing thread takes the released heap over. The chained blocks are still counted
	// as used by the page, now of the own heap, and are pushed to it at the next flush point. Starts from
	// unmapped heaps so the released heap is the only one in the heap queue, skipped when another heap is taken
	// over (the override build cannot unmap at finalize)
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize(0);

	enum { RUN = 96 };
	static void* block[2 * RUN];
	chain_test_arg_t arg;
	arg.blocks = block;
	arg.count = RUN;
	arg.result = 0;
	atomic_init(&arg.state, 0);
	long long baseline = test_outstanding_blocks();
	thread_arg owner_targ;
	owner_targ.fn = takeover_owner_thread;
	owner_targ.arg = &arg;
	uintptr_t owner = thread_run(&owner_targ);
	if (!owner)
		return test_fail("Failed to start owner thread in heap takeover test");
	chain_test_wait(&arg.state, 1);
	if ((baseline >= 0) && !chain_test_one_page(block, 2 * RUN))
		return test_fail("Blocks not allocated in one page in heap takeover test");

	thread_arg free_targ;
	free_targ.fn = takeover_free_thread;
	free_targ.arg = &arg;
	uintptr_t freer = thread_run(&free_targ);
	if (!freer)
		return test_fail("Failed to start freeing thread in heap takeover test");
	chain_test_wait(&arg.state, 3);
	long long held = test_outstanding_blocks();
	atomic_store(&arg.state, 2);
	if (thread_join(owner) != 0)
		return test_fail("Owner thread failed in heap takeover test");
	atomic_store(&arg.state, 4);
	chain_test_wait(&arg.state, 5);
	long long taken = test_outstanding_blocks();
	atomic_store(&arg.state, 6);
	chain_test_wait(&arg.state, 7);
	long long collected = test_outstanding_blocks();
	atomic_store(&arg.state, 8);
	if (thread_join(freer) != 0)
		return test_fail("Freeing thread failed in heap takeover test");
	long long reused = test_outstanding_blocks();

	if (arg.result)
		return test_fail("Block handed out twice after a heap takeover with a held free chain");
	// Without the takeover the frees after it are chained as well, and the outstanding count does not change
	int taken_over = (taken != held);
	if (baseline >= 0) {
		if (held != (baseline + (2 * RUN) - 1))
			return test_fail("Cross-thread frees of a thread without a heap not held in the free chain");
		if (taken_over && (taken != (baseline + RUN - 1)))
			return test_fail("Frees into a page of a heap taken over not freed locally");
		if (collected != baseline)
			return test_fail("Free chain held across a heap takeover not pushed by thread collect");
		if (reused != baseline)
			return test_fail("Outstanding block count does not match after a heap takeover");
	}
	rpmalloc_finalize();
	if ((baseline >= 0) && !taken_over)
		printf("Heap takeover with held chain test skipped (another heap taken over)\n");
	else
		printf("Heap takeover with held chain tests passed\n");
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS

static void
set_current_unallocated_thread(void* argp) {
	(void)argp;
	rpmalloc_heap_thread_set_current(rpmalloc_heap_acquire());
	rpmalloc_thread_finalize();
	thread_exit(0);
}

typedef struct heap_queue_arg_t {
	int initialized;
	atomic_int* release;
	atomic_int ready;
} heap_queue_arg_t;

static void
heap_queue_thread(void* argp) {
	heap_queue_arg_t* arg = argp;
	rpmalloc_thread_initialize();
	arg->initialized = rpmalloc_is_thread_initialized();
	atomic_store(&arg->ready, 1);
	while (!atomic_load(arg->release))
		thread_yield();
	rpmalloc_thread_finalize();
	thread_exit(0);
}

#endif

static int
test_heap_set_current_unallocated(void) {
	// A thread that has not allocated has the default heap as its heap. Changing its heap with
	// rpmalloc_heap_thread_set_current must not release the default heap to the heap queue, where threads
	// take their heap from. Starts from unmapped heaps so the heap queue is empty (the override build cannot
	// unmap at finalize)
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize(0);

	thread_arg targ;
	targ.fn = set_current_unallocated_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in heap set current test");
	if (thread_join(thread) != 0)
		return test_fail("Thread failed in heap set current test");

	// The heap queue holds the first class heap the thread released at finalize, and the default heap had it
	// been released too. Threads alive at the same time take one heap each
	enum { THREADS = 2 };
	atomic_int release;
	atomic_init(&release, 0);
	heap_queue_arg_t arg[THREADS];
	thread_arg queue_targ[THREADS];
	uintptr_t queue_thread[THREADS];
	for (int ithread = 0; ithread < THREADS; ++ithread) {
		arg[ithread].initialized = 0;
		arg[ithread].release = &release;
		atomic_init(&arg[ithread].ready, 0);
		queue_targ[ithread].fn = heap_queue_thread;
		queue_targ[ithread].arg = &arg[ithread];
		queue_thread[ithread] = thread_run(&queue_targ[ithread]);
		if (!queue_thread[ithread])
			return test_fail("Failed to start thread in heap set current test");
		while (!atomic_load(&arg[ithread].ready))
			thread_yield();
	}
	atomic_store(&release, 1);
	for (int ithread = 0; ithread < THREADS; ++ithread) {
		if (thread_join(queue_thread[ithread]) != 0)
			return test_fail("Thread failed in heap set current test");
	}
	for (int ithread = 0; ithread < THREADS; ++ithread) {
		if (!arg[ithread].initialized)
			return test_fail("Thread took the default heap from the heap queue");
	}
	rpmalloc_finalize();
	printf("Heap set current without allocation tests passed\n");
#endif
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
static void
set_current_null_thread(void* argp) {
	const char** failure = argp;
	void* block = rpmalloc(64);
	rpmalloc_heap_thread_set_current(0);
	if (rpmalloc_is_thread_initialized())
		*failure = "Thread switched to a null heap still initialized";
	rpfree(block);
	rpmalloc_thread_collect();
	rpmalloc_thread_collect_unused();
	rpmalloc_thread_trim();
	rpmalloc_thread_finalize();
	rpmalloc_heap_thread_set_current(0);
	rpmalloc_thread_initialize();
	if (!rpmalloc_is_thread_initialized())
		*failure = "Thread switched to a null heap not given a heap by thread initialize";
	rpmalloc_heap_thread_set_current(0);
	rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_OFF);
	if (!rpmalloc_is_thread_initialized())
		*failure = "Thread switched to a null heap not given a heap by setting its decommit policy";
	rpmalloc_heap_thread_set_current(0);
	void* blocks[4] = {rpmalloc(64), rpmalloc(4096), rpaligned_alloc(4096, 1000), rpcalloc(16, 100)};
	for (int iblock = 0; iblock < 4; ++iblock) {
		if (!blocks[iblock])
			*failure = "Allocation failed on a thread switched to a null heap";
		rpfree(blocks[iblock]);
	}
	rpmalloc_heap_thread_set_current(0);
	rpmalloc_thread_finalize();
}
#endif

static int
test_heap_set_current_null(void) {
	// A thread switched to a null heap with rpmalloc_heap_thread_set_current is left as a thread that has not
	// allocated: it is not initialized, its thread calls do nothing, and thread initialize, setting its decommit
	// policy or allocating gives it a heap. A null heap made every allocation and finalize crash
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_initialize(0);
	const char* failure = 0;
	thread_arg targ;
	targ.fn = set_current_null_thread;
	targ.arg = &failure;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in heap set current null test");
	thread_join(thread);
	if (failure)
		return test_fail(failure);
	rpmalloc_heap_thread_set_current(0);
	rpmalloc_finalize();
	printf("Heap set current null tests passed\n");
#endif
	return 0;
}

static int
test_finalize_twice(void) {
	// Finalizing when not initialized does nothing. A second finalize deleted the thread local key the first one
	// left, zero, which can be the key of another library by then. Only detected when the key created between the
	// two takes slot zero
#if !defined(_WIN32)
	rpmalloc_initialize(0);
	rpmalloc_finalize();
	pthread_key_t other;
	if (pthread_key_create(&other, 0) != 0)
		return test_fail("Failed to create thread local key in finalize test");
	int value = 0;
	pthread_setspecific(other, &value);
	rpmalloc_finalize();
	int intact = (pthread_getspecific(other) == &value) && (pthread_setspecific(other, 0) == 0);
	pthread_key_delete(other);
	if (!intact)
		return test_fail("Finalize when not initialized deleted another thread local key");
	if (other != 0)
		printf("Finalize when not initialized test skipped (key slot zero taken)\n");
	else
		printf("Finalize when not initialized tests passed\n");
#endif
	return 0;
}

static int
test_page_decommit(void) {
	// Free pages above the overflow threshold are decommitted after a delay rather than immediately,
	// rpmalloc_thread_collect forces the decommit. Verify the free pages have been decommitted once
	// collect returns (when statistics are enabled; the snapshot is taken before the frees since a slow
	// run can pass the delay and decommit during the frees) and that blocks served from recommitted
	// pages are still zeroed by rpcalloc.
	rpmalloc_initialize(0);
	enum { BLOCKS = 48 * 16 };
	const size_t size = 4000;  // 4KiB size class, 16 blocks per 64KiB small page, 48 pages
	static void* block[BLOCKS];
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		block[i] = rpmalloc(size);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, size);
	}

	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics(&before);
	for (unsigned int i = 0; i < BLOCKS; ++i)
		rpfree(block[i]);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&after);
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && (config->page_size <= (64 * 1024));
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Free pages not decommitted after thread collect");

	for (unsigned int i = 0; i < BLOCKS; ++i) {
		void* ptr = rpcalloc(1, size);
		if (!ptr)
			return test_fail("Allocation failed");
		const unsigned char* bytes = ptr;
		for (size_t ibyte = 0; ibyte < size; ++ibyte) {
			if (bytes[ibyte] != 0)
				return test_fail("Zeroed allocation not zeroed after decommit");
		}
		block[i] = ptr;
	}
	for (unsigned int i = 0; i < BLOCKS; ++i)
		rpfree(block[i]);

	rpmalloc_finalize();
	printf("Page decommit tests passed\n");
	return 0;
}

// Memory interface failing the next commit or decommit when asked to, used by test_huge_cache and
// test_page_commit_parts. It keeps the alignment padding mapped and reports it in the mapped size, so the mapped region
// extends beyond the requested size. It counts the unmapped mappings and the decommitted bytes. The memory is mapped
// accessible and a decommit discards it, as on Linux, and on Windows too. The counts are declared only where the tests
// reading them are built, clang warns of a global set but never read
static int test_commit_fail_next;
static int test_commit_collect_next;
static int test_decommit_fail_next;
static size_t test_commit_calls;
static size_t test_commit_fail_maps;
#if !defined(_WIN32) || (!RPMALLOC_TEST_OVERRIDE && RPMALLOC_FIRST_CLASS_HEAPS)
#define TEST_COMMIT_FAIL_COUNT_UNMAPS 1
static size_t test_commit_fail_unmaps;
#endif
#if !defined(_WIN32)
static size_t test_commit_fail_decommitted;
#endif

static void*
test_commit_fail_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	size_t map_size = size + alignment;
#if defined(_WIN32)
	void* ptr = VirtualAlloc(0, map_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
	if (!ptr)
		return 0;
#else
	void* ptr = mmap(0, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (ptr == MAP_FAILED)
		return 0;
#endif
	uintptr_t unalign = alignment ? ((uintptr_t)ptr & (uintptr_t)(alignment - 1)) : 0;
	*offset = unalign ? (alignment - unalign) : 0;
	*mapped_size = map_size;
	++test_commit_fail_maps;
	return pointer_offset(ptr, *offset);
}

static void
test_commit_fail_unmap(void* address, size_t offset, size_t mapped_size) {
#if defined(_WIN32)
	(void)sizeof(mapped_size);
	VirtualFree(pointer_offset(address, -(ptrdiff_t)offset), 0, MEM_RELEASE);
#else
	munmap(pointer_offset(address, -(ptrdiff_t)offset), mapped_size);
#endif
#if TEST_COMMIT_FAIL_COUNT_UNMAPS
	++test_commit_fail_unmaps;
#endif
}

static int
test_commit_fail_commit(void* address, size_t size) {
	(void)address;
	(void)size;
	++test_commit_calls;
	if (test_commit_collect_next) {
		// Collects as a map fail callback can before the commit is retried
		test_commit_collect_next = 0;
		rpmalloc_thread_collect_unused();
	}
	if (!test_commit_fail_next)
		return 0;
	test_commit_fail_next = 0;
	return 1;
}

static int
test_commit_fail_decommit(void* address, size_t size) {
	if (test_decommit_fail_next) {
		test_decommit_fail_next = 0;
		return 1;
	}
#if defined(_WIN32)
	if (!VirtualFree(address, size, MEM_DECOMMIT))
		return 1;
	return VirtualAlloc(address, size, MEM_COMMIT, PAGE_READWRITE) ? 0 : 1;
#else
	test_commit_fail_decommitted += size;
	return madvise(address, size, MADV_DONTNEED);
#endif
}

#if !defined(_WIN32)
// Memory interface keeping the content of the pages it decommits, as an advisory decommit does
static void*
test_keep_mmap(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	size_t map_size = size + alignment;
	void* ptr = mmap(0, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (ptr == MAP_FAILED)
		return 0;
	uintptr_t unalign = alignment ? ((uintptr_t)ptr & (uintptr_t)(alignment - 1)) : 0;
	*offset = unalign ? (alignment - unalign) : 0;
	*mapped_size = map_size;
	return pointer_offset(ptr, *offset);
}

static size_t test_keep_maps;

static void*
test_keep_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	void* ptr = test_keep_mmap(size, alignment, offset, mapped_size);
	if (ptr)
		++test_keep_maps;
	return ptr;
}

static void
test_keep_unmap(void* address, size_t offset, size_t mapped_size) {
	munmap(pointer_offset(address, -(ptrdiff_t)offset), mapped_size);
}

static int
test_keep_commit(void* address, size_t size) {
	(void)address;
	(void)size;
	return 0;
}

static int
test_keep_decommit(void* address, size_t size) {
	(void)address;
	(void)size;
	return 0;
}
#endif

#if !defined(_WIN32) && RPMALLOC_FIRST_CLASS_HEAPS
// Memory interface failing its maps while test_map_fail_next is set, counting the failed maps
static int test_map_fail_next;
static size_t test_map_fail_count;

static void*
test_map_fail_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	if (test_map_fail_next) {
		++test_map_fail_count;
		return 0;
	}
	return test_keep_map(size, alignment, offset, mapped_size);
}

static void
test_map_fail_unmap(void* address, size_t offset, size_t mapped_size) {
	munmap(pointer_offset(address, -(ptrdiff_t)offset), mapped_size);
}

static int
test_map_fail_commit(void* address, size_t size) {
	(void)address;
	(void)size;
	return 0;
}

static int
test_map_fail_decommit(void* address, size_t size) {
	return madvise(address, size, MADV_DONTNEED);
}

static void* test_map_fail_thread_block;
static int test_map_fail_thread_initialized;

static void
test_map_fail_thread(void* argp) {
	(void)sizeof(argp);
	// The heap block of the thread heap cannot be mapped, the allocation fails and the thread keeps no heap
	test_map_fail_thread_block = rpmalloc(16);
	test_map_fail_thread_initialized = rpmalloc_is_thread_initialized();
	if (!test_map_fail_thread_block) {
		// Once maps succeed again the thread gets its heap
		test_map_fail_next = 0;
		test_map_fail_thread_block = rpmalloc(16);
		rpfree(test_map_fail_thread_block);
		test_map_fail_thread_block = 0;
		test_map_fail_thread_initialized |= (rpmalloc_is_thread_initialized() ? 0 : 2);
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}
#endif

#if !defined(_WIN32) && !RPMALLOC_TEST_OVERRIDE
// Memory interface counting the decommit calls and bytes
static size_t test_count_decommit_calls;
static size_t test_count_decommit_bytes;

static int
test_count_decommit(void* address, size_t size) {
	++test_count_decommit_calls;
	test_count_decommit_bytes += size;
	return madvise(address, size, MADV_DONTNEED);
}

static int
test_decommit_burst(rpmalloc_heap_t* heap, size_t block_count) {
	enum { BLOCK_MAX = 32768 };
	static void* block[BLOCK_MAX];
	for (size_t iblock = 0; iblock < block_count; ++iblock) {
		block[iblock] = heap ? rpmalloc_heap_alloc(heap, 1000) : rpmalloc(1000);
		if (!block[iblock])
			return test_fail("Allocation failed");
		*(volatile char*)block[iblock] = 1;
	}
	for (size_t iblock = 0; iblock < block_count; ++iblock) {
		if (heap)
			rpmalloc_heap_free(heap, block[iblock]);
		else
			rpfree(block[iblock]);
	}
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
static int
test_decommit_fill(rpmalloc_heap_t* heap, size_t block_count) {
	for (size_t iblock = 0; iblock < block_count; ++iblock) {
		void* block = rpmalloc_heap_alloc(heap, 1000);
		if (!block)
			return test_fail("Allocation failed");
		*(volatile char*)block = 1;
	}
	return 0;
}
#endif
#endif

static int
test_decommit_policy(void) {
#if !defined(_WIN32) && !RPMALLOC_TEST_OVERRIDE
	// Contiguous free pages are decommitted with one call. A heap with the off policy decommits no free page until a
	// collect, also past the decommit delay, and a heap with the immediate policy decommits free pages beyond the
	// retain count as they are freed. A heap reset follows the policy: with the off policy the pages it frees stay
	// committed past the decommit delay, through a page of another type and a second reset, and with the immediate
	// policy those beyond the retain count are decommitted at the reset. Skipped when the interface is not in use or
	// decommit is disabled
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_keep_map;
	iface.memory_unmap = test_map_fail_unmap;
	iface.memory_commit = test_map_fail_commit;
	iface.memory_decommit = test_count_decommit;
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize_config(&iface, &config);
	if (rpmalloc_config()->disable_decommit || (rpmalloc_config()->page_size > 65536)) {
		rpmalloc_finalize();
		printf("Decommit policy test skipped\n");
		return 0;
	}
	// 32 MiB of 1000 byte blocks in 64KiB pages
	const size_t block_count = 32768;

#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	rpmalloc_heap_t* reset_heap = rpmalloc_heap_acquire();
	if (!heap || !reset_heap)
		return test_fail("Heap acquire failed");
	rpmalloc_heap_set_decommit_policy(heap, RPMALLOC_DECOMMIT_OFF);
	rpmalloc_heap_set_decommit_policy(reset_heap, RPMALLOC_DECOMMIT_OFF);
	test_count_decommit_calls = 0;
	if (test_decommit_burst(heap, block_count))
		return -1;
	if (test_decommit_fill(reset_heap, block_count))
		return -1;
	rpmalloc_heap_reset(reset_heap);
	if (test_count_decommit_calls)
		return test_fail("Heap with decommit policy off decommitted free pages at a reset");
	thread_sleep(400);
	if (test_decommit_burst(heap, 1024))
		return -1;
	if (test_count_decommit_calls)
		return test_fail("Heap with decommit policy off decommitted free pages");
	// Nor are they traded for a new page of another page type
	void* other_type = rpmalloc_heap_alloc(heap, 100000);
	if (!other_type)
		return test_fail("Allocation failed");
	if (test_count_decommit_calls)
		return test_fail("Heap with decommit policy off decommitted free pages for a page of another type");
	rpmalloc_heap_free(heap, other_type);
	other_type = rpmalloc_heap_alloc(reset_heap, 100000);
	if (!other_type)
		return test_fail("Allocation failed");
	if (test_count_decommit_calls)
		return test_fail("Heap with decommit policy off decommitted pages of a reset for a page of another type");
	rpmalloc_heap_reset(reset_heap);
	if (test_count_decommit_calls)
		return test_fail("Heap with decommit policy off decommitted free pages at a second reset");
	// Setting the policy the heap has changes nothing
	rpmalloc_heap_set_decommit_policy(heap, RPMALLOC_DECOMMIT_OFF);
	if (test_count_decommit_calls)
		return test_fail("Setting the same decommit policy decommitted free pages");

	// A trim decommits the free pages beyond the retain count, contiguous pages with one call
	test_count_decommit_bytes = 0;
	rpmalloc_heap_trim(heap);
	if (test_count_decommit_bytes < (16 * 1024 * 1024))
		return test_fail("Trim did not decommit the free pages");
	if ((test_count_decommit_bytes / test_count_decommit_calls) < (4 * 65536))
		return test_fail("Contiguous free pages not decommitted together");

	rpmalloc_heap_set_decommit_policy(heap, RPMALLOC_DECOMMIT_IMMEDIATE);
	test_count_decommit_calls = 0;
	test_count_decommit_bytes = 0;
	if (test_decommit_burst(heap, block_count))
		return -1;
	if (test_count_decommit_bytes < (16 * 1024 * 1024))
		return test_fail("Heap with immediate decommit policy kept free pages committed");
	if (test_decommit_fill(heap, block_count))
		return -1;
	test_count_decommit_bytes = 0;
	rpmalloc_heap_reset(heap);
	if (test_count_decommit_bytes < (16 * 1024 * 1024))
		return test_fail("Heap reset with immediate decommit policy kept free pages committed");
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
	rpmalloc_heap_free_all(reset_heap);
	rpmalloc_heap_release(reset_heap);
#endif

	// The thread heap policy
	rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_OFF);
	test_count_decommit_calls = 0;
	if (test_decommit_burst(0, block_count))
		return -1;
	if (test_count_decommit_calls)
		return test_fail("Thread heap with decommit policy off decommitted free pages");
	rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_DEFAULT);
	test_count_decommit_calls = 0;
	test_count_decommit_bytes = 0;
	rpmalloc_thread_collect();
	if (test_count_decommit_bytes < (16 * 1024 * 1024))
		return test_fail("Collect did not decommit the free pages of the thread heap");
	if ((test_count_decommit_bytes / test_count_decommit_calls) < (4 * 65536))
		return test_fail("Contiguous free pages of the thread heap not decommitted together");
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Decommit policy tests passed\n");
#endif
	return 0;
}

static int
test_page_size_decommit(void) {
#if !defined(_WIN32) && !RPMALLOC_TEST_OVERRIDE
	// A page type the size of the page size is decommitted as the larger page types are, its page structure is in the
	// span metadata. With a 64KiB page size, as on 64KiB page kernels, a collect decommits the free small pages, and
	// with the immediate policy a burst reusing them decommits them again as they are freed, leaving none for a
	// collect. Skipped when the page size is not in use or decommit is disabled
	rpmalloc_interface_t iface = {0};
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	config.page_size = 65536;
	rpmalloc_initialize_config(&iface, &config);
	if (rpmalloc_config()->disable_decommit || (rpmalloc_config()->page_size != 65536)) {
		rpmalloc_finalize();
		printf("Page size decommit test skipped\n");
		return 0;
	}
	// 32 MiB of 1000 byte blocks in 64KiB pages, kept committed until the collect
	const size_t block_count = 32768;
	const size_t decommit_min = 16 * 1024 * 1024;
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_OFF);
	if (test_decommit_burst(0, block_count))
		return -1;
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	if (before.mapped && ((after.decommitted - before.decommitted) < decommit_min))
		return test_fail("Free pages the size of the page size not decommitted by a collect");

	rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_IMMEDIATE);
	rpmalloc_global_statistics(&before);
	if (test_decommit_burst(0, block_count))
		return -1;
	rpmalloc_global_statistics(&after);
	if (before.mapped && ((after.decommitted - before.decommitted) < decommit_min))
		return test_fail("Free pages the size of the page size not decommitted by the immediate policy");
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	if (before.mapped && (after.decommitted != before.decommitted))
		return test_fail("Free pages the size of the page size left committed by the immediate policy");
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Page size decommit tests passed\n");
#endif
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
// 32MiB of 1000 byte blocks in 64KiB pages
#define PAGE_SHARE_BLOCKS 32768
static void* test_share_block[PAGE_SHARE_BLOCKS];

static int
test_share_alloc(void) {
	for (size_t iblock = 0; iblock < PAGE_SHARE_BLOCKS; ++iblock) {
		test_share_block[iblock] = rpmalloc(1000);
		if (!test_share_block[iblock])
			return test_fail("Allocation failed");
		memset(test_share_block[iblock], (int)(iblock & 0xFF), 1000);
	}
	return 0;
}

static int
test_share_free(void) {
	for (size_t iblock = 0; iblock < PAGE_SHARE_BLOCKS; ++iblock) {
		const unsigned char* block = (const unsigned char*)test_share_block[iblock];
		if ((block[0] != (iblock & 0xFF)) || (block[999] != (iblock & 0xFF)))
			return test_fail("Block in a page another thread heap gave up overlaps another block");
		rpfree(test_share_block[iblock]);
	}
	return 0;
}

static void
test_share_burst_thread(void* arg) {
	(void)sizeof(arg);
	int failed = test_share_alloc() || test_share_free();
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)failed);
}

static int
test_share_run(void (*fn)(void*), void* arg) {
	thread_arg targ;
	targ.fn = fn;
	targ.arg = arg;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Failed to start thread in page share test");
	return thread_join(thread) ? -1 : 0;
}

static int
test_share_burst(void) {
	return test_share_run(test_share_burst_thread, 0);
}

//! Statistics when the thread of a large burst had freed its blocks, before it exits
static rpmalloc_global_statistics_t test_share_freed;

// 320MiB of 100000 byte blocks in 4MiB pages, freed by one thread
static void
test_share_large_burst_thread(void* arg) {
	(void)sizeof(arg);
	enum { BLOCKS = 3355 };
	static void* block[BLOCKS];
	int failed = 0;
	for (size_t iblock = 0; iblock < BLOCKS; ++iblock) {
		block[iblock] = rpmalloc(100000);
		failed |= !block[iblock];
	}
	for (size_t iblock = 0; iblock < BLOCKS; ++iblock)
		rpfree(block[iblock]);
	rpmalloc_global_statistics(&test_share_freed);
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)failed);
}

static void
test_share_free_thread(void* arg) {
	(void)sizeof(arg);
	int failed = test_share_free();
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)failed);
}

static void
test_share_trim_thread(void* arg) {
	// The thread has no heap, the shared pages and cached huge blocks belong to none
	if ((uintptr_t)arg == 1)
		rpmalloc_thread_trim();
	else if (arg)
		rpmalloc_thread_collect_unused();
	else
		rpmalloc_thread_collect();
	thread_exit((uintptr_t)rpmalloc_is_thread_initialized());
}
#endif

#if !RPMALLOC_TEST_OVERRIDE && !defined(PAGE_SHARE_USED_PERCENT) && !defined(PAGE_SHARE_MIN_SIZE) && \
    !defined(PAGE_SHARE_MAX_SIZE) && (!defined(PAGE_SHARE_DELAY_MS) || PAGE_SHARE_DELAY_MS)
static uint64_t
test_share_time_ms(void) {
#if defined(_WIN32)
	return (uint64_t)GetTickCount64();
#else
	struct timespec time_spec;
	clock_gettime(CLOCK_MONOTONIC, &time_spec);
	return ((uint64_t)time_spec.tv_sec * 1000ULL) + ((uint64_t)time_spec.tv_nsec / 1000000ULL);
#endif
}
#endif

static int
test_page_share(void) {
#if !RPMALLOC_TEST_OVERRIDE && (!defined(PAGE_SHARE_DELAY_MS) || PAGE_SHARE_DELAY_MS)
	// The free pages a thread heap gives up at the hard limit of its decommit window stay committed for any thread heap
	// to take: a thread freeing a burst of 32MiB of small pages decommits none of them, and another thread allocating
	// as much right after takes them, committing at most the memory of the pages the first heap kept, its blocks
	// intact. A trim decommits the pages given up right away, and a collect once none took them for the share delay.
	// Counted by the statistics of the default memory interface, skipped without statistics or with decommit disabled
#ifdef PAGE_SHARE_DELAY_MS
	const int share_delay_ms = PAGE_SHARE_DELAY_MS;
#else
	const int share_delay_ms = 1000;
#endif
	rpmalloc_initialize(0);
	if (rpmalloc_config()->disable_decommit || (rpmalloc_config()->page_size > 65536)) {
		rpmalloc_finalize();
		printf("Page share test skipped\n");
		return 0;
	}
	const size_t mib = 1024 * 1024;
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;

	rpmalloc_global_statistics(&before);
	if (test_share_burst())
		return -1;
	rpmalloc_global_statistics(&after);
	if (!after.mapped) {
		rpmalloc_finalize();
		printf("Page share test skipped (statistics)\n");
		return 0;
	}
	if (after.decommitted != before.decommitted)
		return test_fail("Free pages a thread heap gave up at the hard limit decommitted right away");

	rpmalloc_global_statistics(&before);
	if (test_share_alloc())
		return -1;
	rpmalloc_global_statistics(&after);
	if ((after.committed - before.committed) >= (16 * mib))
		return test_fail("Free pages another thread heap gave up not taken before committing memory");
	if (test_share_free())
		return -1;

	// The calling thread gave up the pages it took as the other thread did, the trim decommits them all
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_trim();
	rpmalloc_global_statistics(&after);
	if ((after.decommitted - before.decommitted) < (16 * mib))
		return test_fail("Trim did not decommit the free pages thread heaps gave up");

	if (test_share_burst())
		return -1;
	thread_sleep(share_delay_ms + 500);
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	if ((after.decommitted - before.decommitted) < (16 * mib))
		return test_fail("Collect did not decommit the free pages thread heaps gave up after the share delay");

	// So does a thread taking pages for its allocations, without giving up pages of its own, a reap with no idle heap
	// to reap, and the collects by a thread without a heap. A trim by such a thread decommits them right away
	for (int imode = 0; imode < 5; ++imode) {
		// Reaps the heaps left idle before, for the reap below to find none
		if (imode == 1)
			rpmalloc_reap_idle_heaps(0, 0);
		if (test_share_burst())
			return -1;
		if (imode != 3)
			thread_sleep(share_delay_ms + 500);
		rpmalloc_global_statistics(&before);
		if (imode == 0) {
			// Some of the small pages a thread takes only
			static void* page_block[12 * (65536 / 1000)];
			for (size_t iblock = 0; iblock < (12 * (65536 / 1000)); ++iblock)
				page_block[iblock] = rpmalloc(1000);
			for (size_t iblock = 0; iblock < (12 * (65536 / 1000)); ++iblock)
				rpfree(page_block[iblock]);
		} else if (imode == 1) {
			rpmalloc_reap_idle_heaps(0, 0);
		} else if (test_share_run(test_share_trim_thread, (void*)(uintptr_t)(imode - 2))) {
			return test_fail("Collect or trim gave a thread a heap");
		}
		rpmalloc_global_statistics(&after);
		if ((after.decommitted - before.decommitted) < (16 * mib))
			return test_fail(!imode        ? "Page refill did not decommit the expired shared pages" :
			                 (imode == 1) ? "Reap did not decommit the expired shared pages" :
			                 (imode == 3) ? "Trim without a heap did not decommit the shared pages" :
			                                "Collect without a heap did not decommit the expired shared pages");
	}

	// A collect decommits the pages it frees itself rather than sharing them, here all freed by another thread
	for (int iunused = 0; iunused < 2; ++iunused) {
		if (test_share_alloc() || test_share_run(test_share_free_thread, 0))
			return -1;
		rpmalloc_global_statistics(&before);
		if (iunused)
			rpmalloc_thread_collect_unused();
		else
			rpmalloc_thread_collect();
		rpmalloc_global_statistics(&after);
		if ((after.decommitted - before.decommitted) < (24 * mib))
			return test_fail("Collect did not decommit the pages it freed");
	}

	// The shared pages are bounded: of 320MiB a thread frees, with little else in use, 64MiB stay for other threads
	rpmalloc_thread_trim();
	rpmalloc_global_statistics(&before);
	if (test_share_run(test_share_large_burst_thread, 0))
		return test_fail("Allocation failed");
	rpmalloc_global_statistics(&after);
	if ((after.decommitted - before.decommitted) < (192 * mib))
		return test_fail("Free pages thread heaps gave up not bounded");
	// By the frees themselves, the thread could go on without giving up a page or exiting
	if ((test_share_freed.decommitted - before.decommitted) < (128 * mib))
		return test_fail("Free pages a thread heap gave up not bounded while it frees");

	// One allocation decommits a part of the expired pages, and leaves the others to the ones after it
	thread_sleep(share_delay_ms + 500);
	rpmalloc_global_statistics(&before);
	static void* refill_block[4096];
	size_t refill_count = 0;
	do {
		refill_block[refill_count] = rpmalloc(1000);
		if (!refill_block[refill_count++])
			return test_fail("Allocation failed");
		rpmalloc_global_statistics(&after);
	} while ((after.decommitted == before.decommitted) && (refill_count < 4096));
	size_t swept = after.decommitted - before.decommitted;
	while (((after.decommitted - before.decommitted) < (40 * mib)) && (refill_count < 4096)) {
		refill_block[refill_count] = rpmalloc(1000);
		if (!refill_block[refill_count++])
			return test_fail("Allocation failed");
		rpmalloc_global_statistics(&after);
	}
	size_t swept_all = after.decommitted - before.decommitted;
	for (size_t iblock = 0; iblock < refill_count; ++iblock)
		rpfree(refill_block[iblock]);
	if (!swept || (swept > (32 * mib)))
		return test_fail(swept ? "One allocation decommitted all expired shared pages" :
		                         "Page refill did not decommit the expired shared pages");
	if (swept_all < (40 * mib))
		return test_fail("Allocations did not go on decommitting the expired shared pages");

	// So does one free, giving up pages at the hard limit
	rpmalloc_thread_trim();
	if (test_share_alloc())
		return -1;
	if (test_share_run(test_share_large_burst_thread, 0))
		return test_fail("Allocation failed");
	thread_sleep(share_delay_ms + 500);
	size_t swept_free = 0;
	rpmalloc_global_statistics(&before);
	size_t freed_start = before.decommitted;
	for (size_t iblock = 0; iblock < PAGE_SHARE_BLOCKS; ++iblock) {
		rpfree(test_share_block[iblock]);
		rpmalloc_global_statistics(&after);
		if ((after.decommitted - before.decommitted) > swept_free)
			swept_free = after.decommitted - before.decommitted;
		before = after;
	}
	if ((after.decommitted - freed_start) < (16 * mib))
		return test_fail("Frees giving up pages did not decommit the expired shared pages");
	if (swept_free > (40 * mib))
		return test_fail("One free decommitted all expired shared pages");
#if !defined(PAGE_SHARE_USED_PERCENT) && !defined(PAGE_SHARE_MIN_SIZE) && !defined(PAGE_SHARE_MAX_SIZE)
	// With 640MiB in use a fifth of that stays, 128MiB, until a collect of the thread that freed it lowers the bound
	if (sizeof(void*) == 8) {
		enum { USED_BLOCKS = 6710 };
		static void* used[USED_BLOCKS];
		for (int iunused = 0; iunused < 2; ++iunused) {
			rpmalloc_thread_trim();
			rpmalloc_global_statistics(&before);
			size_t active = before.active;
			for (size_t iblock = 0; iblock < USED_BLOCKS; ++iblock) {
				used[iblock] = rpmalloc(100000);
				if (!used[iblock])
					return test_fail("Allocation failed");
			}
			rpmalloc_global_statistics(&before);
			uint64_t burst_ms = test_share_time_ms();
			if (test_share_run(test_share_large_burst_thread, 0))
				return test_fail("Allocation failed");
			burst_ms = test_share_time_ms() - burst_ms;
			rpmalloc_global_statistics(&after);
			size_t decommitted = after.decommitted - before.decommitted;
			// On a stalled machine the pages can be shared for so long that they are decommitted for that
			if ((decommitted < (160 * mib)) ||
			    ((decommitted > (224 * mib)) && (burst_ms < (uint64_t)(share_delay_ms / 2))))
				return test_fail("Free pages thread heaps gave up not bounded by the memory in use");
			// The policy keeps the frees from sharing the pages, which would trim the shared pages too
			rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_OFF);
			for (size_t iblock = 0; iblock < USED_BLOCKS; ++iblock)
				rpfree(used[iblock]);
			if (iunused)
				rpmalloc_thread_collect_unused();
			else
				rpmalloc_thread_collect();
			rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_DEFAULT);
			rpmalloc_global_statistics(&after);
			// The 64MiB of the lowered bound, and what the heap of the exited thread kept for the next thread, 52MiB
			if (after.active > (active + (160 * mib)))
				return test_fail("Collect did not lower the memory of the shared pages with the memory in use");
		}

		// The oldest pages go first, of any type: 32MiB of small pages, shared a while before large ones to the bound
		rpmalloc_thread_trim();
		if (test_share_burst())
			return -1;
		thread_sleep(20);
		if (test_share_run(test_share_large_burst_thread, 0))
			return test_fail("Allocation failed");
		rpmalloc_global_statistics(&before);
		if (test_share_burst())
			return -1;
		rpmalloc_global_statistics(&after);
		if ((after.committed - before.committed) < (24 * mib))
			return test_fail("Shared pages kept while pages shared later were decommitted");
	}
#endif
	rpmalloc_thread_trim();
	rpmalloc_finalize();
	printf("Page share tests passed\n");
#endif
	return 0;
}

#if defined(__linux__) && ENABLE_ASSERTS && RPMALLOC_FIRST_CLASS_HEAPS && !RPMALLOC_TEST_OVERRIDE
#include <sys/wait.h>
// Memory interface blocking a map while test_overlap_map_block is set, until the process exits
static atomic_int test_overlap_map_block;
static atomic_int test_overlap_map_reached;

static void*
test_overlap_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	if (atomic_load(&test_overlap_map_block)) {
		atomic_store(&test_overlap_map_reached, 1);
		for (;;)
			thread_sleep(1000);
	}
	return test_keep_map(size, alignment, offset, mapped_size);
}

static void
test_overlap_thread(void* argp) {
	// Holds the heap in use while the map of the huge block blocks
	rpmalloc_heap_alloc(argp, 64 * 1024 * 1024);
}

typedef struct test_turns_arg_t {
	rpmalloc_heap_t* heap;
	void* block[16];
	int free;
} test_turns_arg_t;

static void
test_turns_thread(void* argp) {
	test_turns_arg_t* arg = argp;
	for (int iblock = 0; iblock < 16; ++iblock) {
		if (arg->free)
			rpfree(arg->block[iblock]);
		else
			arg->block[iblock] = rpmalloc_heap_alloc(arg->heap, 64 + (size_t)iblock * 1000);
	}
	rpmalloc_thread_finalize();
}
#endif

// Blocks of the unused page reuse test, eight of the largest size of a page type fill a page
enum { KEPT_PAGE_BLOCKS = 8, KEPT_PAGE_MAX = 64 };

typedef struct unused_test_t {
	void* block[KEPT_PAGE_BLOCKS];
	uintptr_t page[KEPT_PAGE_MAX];
	size_t page_count;
	size_t page_size;
	//! Free the blocks from another thread
	int remote;
} unused_test_t;

static void
unused_free_thread(void* arg) {
	unused_test_t* test = arg;
	for (int iblock = 0; iblock < KEPT_PAGE_BLOCKS; ++iblock)
		rpfree(test->block[iblock]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

//! Allocate the given number of blocks of the size, count the pages not seen before, check the content and free them
static int
unused_test_phase(unused_test_t* test, size_t size, int count) {
	for (int iblock = 0; iblock < KEPT_PAGE_BLOCKS; ++iblock)
		test->block[iblock] = 0;
	for (int iblock = 0; iblock < count; ++iblock) {
		test->block[iblock] = rpmalloc(size);
		if (!test->block[iblock])
			return test_fail("Allocation failed");
		memset(test->block[iblock], iblock + 1, size);
		uintptr_t block_page = (uintptr_t)test->block[iblock] & ~(uintptr_t)(test->page_size - 1);
		size_t ipage = 0;
		while ((ipage < test->page_count) && (test->page[ipage] != block_page))
			++ipage;
		if ((ipage == test->page_count) && (test->page_count < KEPT_PAGE_MAX))
			test->page[test->page_count++] = block_page;
	}
	for (int iblock = 0; iblock < count; ++iblock) {
		const unsigned char* bytes = test->block[iblock];
		if ((bytes[0] != (iblock + 1)) || (bytes[size - 1] != (iblock + 1)))
			return test_fail("Block content changed");
	}
	if (test->remote) {
		thread_arg targ;
		targ.fn = unused_free_thread;
		targ.arg = test;
		thread_join(thread_run(&targ));
	} else {
		for (int iblock = 0; iblock < count; ++iblock)
			rpfree(test->block[iblock]);
	}
	return 0;
}

//! Check that alternating allocations of two sizes stay in the page each took
static int
unused_test_alternate(size_t page_size, size_t first, size_t second) {
	uintptr_t kept_page[2] = {0, 0};
	// The first rounds can take pages left unused by other sizes
	for (int iround = 0; iround < 16; ++iround) {
		for (int isize = 0; isize < 2; ++isize) {
			void* block = rpmalloc(isize ? second : first);
			if (!block)
				return test_fail("Allocation failed");
			uintptr_t page = (uintptr_t)block & ~(uintptr_t)(page_size - 1);
			rpfree(block);
			if ((iround > 4) && (page != kept_page[isize]))
				return test_fail("Alternating sizes take the page from each other");
			kept_page[isize] = page;
		}
	}
	return 0;
}

//! Initialize with no span of an earlier initialization left. The override ignores unmap_on_finalize and keeps them
static void
unused_test_initialize(int disable_decommit) {
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	config.disable_decommit = disable_decommit;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_thread_trim();
}

static void
unused_test_finalize(void) {
	rpmalloc_finalize();
	rpmalloc_config_t config = {0};
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
}

//! Check that a program going around the same sizes, each needing more or less of a page, settles with the pages it has
//  rather than decommitting one on every round. A decommit window can decommit a page meanwhile
static int
unused_test_rounds(size_t page_size, const size_t size[3], const int count[3]) {
	static void* block[128];
	rpmalloc_global_statistics_t before = {0};
	rpmalloc_global_statistics_t after;
	for (int iround = 0; iround < 50; ++iround) {
		if (iround == 10)
			rpmalloc_global_statistics(&before);
		for (int isize = 0; isize < 3; ++isize) {
			for (int iblock = 0; iblock < count[isize]; ++iblock) {
				block[iblock] = rpmalloc(size[isize]);
				if (!block[iblock])
					return test_fail("Allocation failed");
			}
			for (int iblock = 0; iblock < count[isize]; ++iblock)
				rpfree(block[iblock]);
		}
	}
	rpmalloc_global_statistics(&after);
	if ((after.decommitted - before.decommitted) > (10 * page_size))
		return test_fail("Pages decommitted on every round of the same sizes");
	return 0;
}

static int
test_page_unused_rounds(void) {
	const size_t kib = 1024;
	const size_t size[2][3] = {{56 * kib, 40 * kib, 192 * kib}, {2048 * kib, 1024 * kib, 512 * kib}};
	const int count[2][3] = {{74, 1, 21}, {8, 1, 40}};
	unused_test_initialize(0);
	int failed = 0;
	for (int itype = 0; itype < 2; ++itype)
		failed |= unused_test_rounds((itype ? 16384 : 4096) * kib, size[itype], count[itype]);
	unused_test_finalize();
	if (failed)
		return -1;
	printf("Unused page round tests passed\n");
	return 0;
}

//! Fill a page with 2MiB blocks and one with three of them, and free them all, by a reset of the heap if it is a first
//  class heap. Then use one block of 1MiB and one of 512KiB. Returns the page of the last block or zero if it is a new
//  one, or one if the blocks were not where they should be
static uintptr_t
unused_test_touched(void* heap) {
	const size_t mib = 1024 * 1024;
	const uintptr_t page_mask = ~(uintptr_t)((16 * mib) - 1);
	void* block[11];
	uintptr_t page[2] = {0, 0};
	int failed = 0;
	for (int iblock = 0; iblock < 11; ++iblock) {
#if RPMALLOC_FIRST_CLASS_HEAPS
		block[iblock] = heap ? rpmalloc_heap_alloc(heap, 2 * mib) : rpmalloc(2 * mib);
#else
		block[iblock] = rpmalloc(2 * mib);
#endif
		failed |= !block[iblock];
		page[iblock / 8] = (uintptr_t)block[iblock] & page_mask;
	}
	failed |= (page[0] == page[1]) || (page[0] != ((uintptr_t)block[0] & page_mask)) ||
	          (page[1] != ((uintptr_t)block[8] & page_mask));
	void* last;
	void* other;
#if RPMALLOC_FIRST_CLASS_HEAPS
	if (heap) {
		rpmalloc_heap_reset(heap);
		// Two blocks at a time of the sizes before the last, for the pages to be kept for them
		other = rpmalloc_heap_alloc(heap, mib);
		rpmalloc_heap_free(heap, other);
		void* third = rpmalloc_heap_alloc(heap, 768 * 1024);
		failed |= (((uintptr_t)third & page_mask) != page[0]) && (((uintptr_t)third & page_mask) != page[1]);
		rpmalloc_heap_free(heap, third);
		last = rpmalloc_heap_alloc(heap, mib / 2);
		rpmalloc_heap_free(heap, last);
	} else
#endif
	{
		(void)sizeof(heap);
		for (int iblock = 0; iblock < 11; ++iblock)
			rpfree(block[iblock]);
		other = rpmalloc(mib);
		rpfree(other);
		last = rpmalloc(mib / 2);
		rpfree(last);
	}
	failed |= (((uintptr_t)other & page_mask) != page[0]) && (((uintptr_t)other & page_mask) != page[1]);
	uintptr_t last_page = (uintptr_t)last & page_mask;
	if (failed)
		return 1;
	return ((last_page == page[0]) || (last_page == page[1])) ? last_page : 0;
}

static int
test_page_unused_touched(void) {
	// Without decommit a page keeps all memory blocks were ever written in, also those of an earlier size class or from
	// before a reset of the heap. Of the two pages one stays with the first size, and the next size takes the other,
	// which still holds 16MiB. The last size takes one of the pages instead of a new one
	unused_test_initialize(1);
	uintptr_t page = unused_test_touched(0);
#if RPMALLOC_FIRST_CLASS_HEAPS
	if (page > 1) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		page = unused_test_touched(heap);
		rpmalloc_heap_free_all(heap);
		rpmalloc_heap_release(heap);
	}
#endif
	unused_test_finalize();
	if (page == 1)
		return test_fail("Blocks of the large page type not allocated page by page");
	if (!page)
		return test_fail("Memory written for an earlier size class not counted for an unused page");
	printf("Unused page touched memory tests passed\n");
	return 0;
}

//! Allocate 16MiB of blocks of a size and free them
static int
unused_test_fill(size_t size) {
	static void* block[64];
	const size_t count = (16 * 1024 * 1024) / size;
	int failed = 0;
	for (size_t iblock = 0; iblock < count; ++iblock) {
		block[iblock] = rpmalloc(size);
		failed |= !block[iblock];
	}
	for (size_t iblock = 0; iblock < count; ++iblock)
		rpfree(block[iblock]);
	return failed;
}

static int
test_page_unused_mark(void) {
	// The page of a size is found in use with a free list that begins with a certain block. Later all its blocks are
	// free, with the same block first in the list, but more of them. The page is given up for other sizes then
	const size_t size = 2 * 1024 * 1024;
	const size_t other[4] = {1024 * 1024, 512 * 1024, 1536 * 1024, 1280 * 1024};
	unused_test_initialize(0);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	void* block[4];
	void* first = rpmalloc(size);
	void* head = rpmalloc(size);
	void* used = rpmalloc(size);
	rpfree(first);
	rpfree(head);
	rpfree(used);
	used = rpmalloc(size);
	int failed = unused_test_fill(other[0]) || unused_test_fill(other[1]) || unused_test_fill(other[2]);
	rpfree(used);
	for (int iblock = 0; iblock < 4; ++iblock)
		block[iblock] = rpmalloc(size);
	void* rest[3];
	int count = 0;
	for (int iblock = 0; iblock < 4; ++iblock) {
		if ((block[iblock] != head) && (count < 3))
			rest[count++] = block[iblock];
	}
	failed |= (count != 3);
	rpfree(rest[1]);
	rpfree(rest[0]);
	rpfree(head);
	rpfree(rest[2]);
	rpfree(rpmalloc(size));
	for (int iround = 0; iround < 20; ++iround) {
		for (int isize = 0; isize < 4; ++isize)
			failed |= unused_test_fill(other[isize]);
	}
	rpmalloc_global_statistics(&after);
	unused_test_finalize();
	if (failed)
		return test_fail("Allocation failed");
	// The page in use and one of another size, and 8MiB more with the page of the first size
	if (after.active > (before.active + ((size_t)36 * 1024 * 1024)))
		return test_fail("Page found in use before kept for its size after its blocks were freed");
	printf("Unused page mark tests passed\n");
	return 0;
}

static int
test_page_unused_kept_block(void) {
	// A size whose blocks fill a page at a time, a block of a small size now and then, and a block kept of each other
	// size. The kept blocks get pages with little committed, a full page would stay committed for the one block in it.
	// Also if the heap has free pages with all memory committed from the start
	const size_t size[2] = {256 * 1024, 2 * 1024 * 1024};
	const size_t page_size[2] = {4 * 1024 * 1024, 16 * 1024 * 1024};
	for (int itest = 0; itest < 4; ++itest) {
		const int itype = itest & 1;
		const int free_pages = (itest & 2) ? 3 : 0;
		unused_test_initialize(0);
		rpmalloc_global_statistics_t before;
		rpmalloc_global_statistics_t after;
		rpmalloc_global_statistics(&before);
		void* kept[10];
		int kept_count = 0;
		int failed = 0;
		void* first[3 * 16];
		const int first_count = free_pages * (int)(page_size[itype] / size[itype]);
		for (int iblock = 0; iblock < first_count; ++iblock) {
			first[iblock] = rpmalloc(size[itype]);
			failed |= !first[iblock];
		}
		for (int iblock = 0; iblock < first_count; ++iblock)
			rpfree(first[iblock]);
		for (size_t base = size[itype] / 8; base < size[itype]; base *= 2) {
			for (size_t step = 5; step <= 8; ++step) {
				size_t kept_size = (base / 4) * step;
				if ((kept_size == (size[itype] / 32) * 5) || (kept_size == size[itype]))
					continue;
				void* block[16];
				const int count = (int)(page_size[itype] / size[itype]);
				for (int iblock = 0; iblock < count; ++iblock) {
					block[iblock] = rpmalloc(size[itype]);
					failed |= !block[iblock];
				}
				for (int iblock = 0; iblock < count; ++iblock)
					rpfree(block[iblock]);
				rpfree(rpmalloc((size[itype] / 32) * 5));
				kept[kept_count] = rpmalloc(kept_size);
				failed |= !kept[kept_count++];
			}
		}
		rpmalloc_global_statistics(&after);
		for (int iblock = 0; iblock < kept_count; ++iblock)
			rpfree(kept[iblock]);
		unused_test_finalize();
		if (failed)
			return test_fail("Allocation failed");
		if (after.active > (before.active + ((3 + free_pages) * page_size[itype])))
			return test_fail("Pages with all memory committed each kept for a single block");
	}
	printf("Unused page kept block tests passed\n");
	return 0;
}

static int
test_page_unused_policy(void) {
	// A thread that never decommits holds unused pages of two sizes with all memory committed, and then uses more and
	// more of a page of a third size. That commits memory, and decommits the unused pages under the default policy,
	// before the page of a fourth size with little committed
	const size_t mib = 1024 * 1024;
	size_t decommitted[2] = {0, 0};
	int decommits = 0;
	int failed = 0;
	for (int ipolicy = 0; ipolicy < 2; ++ipolicy) {
		unused_test_initialize(0);
		if (ipolicy)
			rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_OFF);
		rpmalloc_global_statistics_t before;
		rpmalloc_global_statistics_t after;
		rpmalloc_global_statistics(&before);
		void* block[2][32];
		void* grow[8];
		grow[0] = rpmalloc(2 * mib);
		rpfree(rpmalloc(320 * 1024));
		for (int isize = 0; isize < 2; ++isize) {
			for (int iblock = 0; iblock < (32 >> isize); ++iblock) {
				block[isize][iblock] = rpmalloc((mib / 2) << isize);
				failed |= !block[isize][iblock];
			}
		}
		for (int isize = 0; isize < 2; ++isize) {
			for (int iblock = 0; iblock < (32 >> isize); ++iblock)
				rpfree(block[isize][iblock]);
		}
		for (int iblock = 1; iblock < 8; ++iblock)
			grow[iblock] = rpmalloc(2 * mib);
		for (int iblock = 0; iblock < 8; ++iblock) {
			failed |= !grow[iblock];
			rpfree(grow[iblock]);
		}
		rpmalloc_global_statistics(&after);
		decommitted[ipolicy] = after.decommitted - before.decommitted;
		// Zero without statistics
		decommits = after.active && !rpmalloc_config()->disable_decommit;
		rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_DEFAULT);
		unused_test_finalize();
	}
	if (failed)
		return test_fail("Allocation failed");
	if (decommitted[1])
		return test_fail("Unused page decommitted by a thread that never decommits");
	if (decommits && (decommitted[0] < (24 * mib)))
		return test_fail("Unused pages not decommitted as another grows");
	printf("Unused page policy tests passed\n");
	return 0;
}

//! Alternate two sizes, the first of 512KiB, with pages of 1MiB and 2MiB blocks left unused with all memory committed.
//  Returns nonzero if they do not end up with a page each that they keep
static int
unused_test_settle(size_t second, int first_used, int before) {
	const size_t mib = 1024 * 1024;
	const uintptr_t page_mask = ~(uintptr_t)((16 * mib) - 1);
	void* block[2][16];
	int failed = 0;
	// Each size takes the page of the one before
	for (int iround = 0; iround < before; ++iround) {
		for (size_t size = mib / 2; size <= (2 * mib); size += mib / 4)
			failed |= unused_test_fill(size);
	}
	if (first_used)
		rpfree(rpmalloc(mib / 2));
	for (int isize = 0; isize < 2; ++isize) {
		for (int iblock = 0; iblock < (16 >> isize); ++iblock) {
			block[isize][iblock] = rpmalloc(mib << isize);
			failed |= !block[isize][iblock];
		}
	}
	for (int isize = 0; isize < 2; ++isize) {
		for (int iblock = 0; iblock < (16 >> isize); ++iblock)
			rpfree(block[isize][iblock]);
	}
	uintptr_t page[2] = {0, 0};
	for (int iround = 0; iround < 6; ++iround) {
		for (int isize = 0; isize < 2; ++isize) {
			void* alternate = rpmalloc(isize ? second : (mib / 2));
			failed |= !alternate || ((iround > 3) && (((uintptr_t)alternate & page_mask) != page[isize]));
			page[isize] = (uintptr_t)alternate & page_mask;
			rpfree(alternate);
		}
	}
	return failed || (page[0] == page[1]);
}

static int
test_page_unused_settle(void) {
	// Two sizes in use one block at a time do not take a page from each other over and over while pages of other sizes
	// are left unused. Without a page of their own they take those pages, also if the second size is one of them. With
	// a page of the first size, with little committed, the second size takes that, and the first size then another one.
	// Also if every size took a page of another before
	for (int itest = 0; itest < 24; ++itest) {
		unused_test_initialize(itest & 1);
		int failed = unused_test_settle((size_t)((itest & 2) ? 1024 : 768) * 1024, itest & 4, itest / 8);
		unused_test_finalize();
		if (failed)
			return test_fail("Two sizes take a page from each other with pages of other sizes unused");
	}
	printf("Unused page settle tests passed\n");
	return 0;
}

static int
test_page_unused_reuse(void) {
	// A thread using one block size after another, everything freed in between, reuses the pages kept for the previous
	// sizes once they take more than a page of memory, instead of holding a page of each of the 12 size classes of the
	// page type: its committed memory stays within a few pages. Also if it holds a page of every size class before,
	// each with one block used, if other threads free the blocks, and if the memory is never decommitted. Two
	// alternating sizes keep their pages, and a page with a block in use is left alone. Each size is used again with
	// fewer blocks, leaving others in the heap free list of the size
	const size_t mib = 1024 * 1024;
	const size_t page_size[2] = {4 * mib, 16 * mib};
	const size_t largest[2] = {256 * 1024, 2 * mib};
	const size_t active_limit[2] = {13 * mib, 80 * mib};
	for (int itype = 0; itype < 2; ++itype) {
		for (int imode = 0; imode < 4; ++imode) {
			unused_test_initialize(imode == 3);
			static unused_test_t test;
			memset(&test, 0, sizeof(test));
			test.page_size = page_size[itype];
			test.remote = (imode == 2);
			unsigned char* used = rpmalloc(largest[itype]);
			if (!used)
				return test_fail("Allocation failed");
			memset(used, 0xa5, largest[itype]);
			rpmalloc_global_statistics_t before;
			rpmalloc_global_statistics_t after;
			rpmalloc_global_statistics(&before);
			for (int iround = (imode == 1) ? 0 : 1; iround < 4; ++iround) {
				for (size_t base = largest[itype] / 8; base < largest[itype]; base *= 2) {
					for (size_t step = 5; step <= 8; ++step) {
						if (unused_test_phase(&test, (base / 4) * step, iround ? KEPT_PAGE_BLOCKS : 1) ||
						    unused_test_phase(&test, (base / 4) * step, iround ? (KEPT_PAGE_BLOCKS / 2) : 1))
							return -1;
					}
				}
			}
			rpmalloc_global_statistics(&after);
			// One page in use, one of the previous size, one page of memory in others, and one other threads freed the
			// blocks of that the heap has yet to collect. A page of every class takes 17 and 112MiB
			if (after.active && (after.active > (before.active + active_limit[itype])))
				return test_fail("Memory of a page kept for every size class of a large page type");
			// Without statistics or decommit the pages of the 12 classes are seen from the block addresses
			if (!after.active && (!imode || (imode == 3)) && (test.page_count > 10))
				return test_fail("A page kept for every size class of a large page type");
			if (unused_test_alternate(page_size[itype], largest[itype] / 2, (largest[itype] / 8) * 5) ||
			    unused_test_alternate(page_size[itype], largest[itype], (largest[itype] / 8) * 7))
				return -1;
			for (size_t ibyte = 0; ibyte < largest[itype]; ibyte += 1024) {
				if (used[ibyte] != 0xa5)
					return test_fail("Block in a page of a size class changed");
			}
			rpfree(used);
			unused_test_finalize();
		}
	}
	printf("Unused page reuse tests passed\n");
	return 0;
}

static int
test_heap_overlap_assert(void) {
#if defined(__linux__) && ENABLE_ASSERTS && RPMALLOC_FIRST_CLASS_HEAPS && !RPMALLOC_TEST_OVERRIDE
	// A first class heap used by two threads at once asserts in asserts builds, while threads taking turns on a heap
	// and freeing its blocks through rpfree do not
	rpmalloc_initialize(0);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire failed");
	test_turns_arg_t arg;
	arg.heap = heap;
	arg.free = 0;
	thread_arg targ;
	targ.fn = test_turns_thread;
	targ.arg = &arg;
	thread_join(thread_run(&targ));
	arg.free = 1;
	thread_join(thread_run(&targ));
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
	rpmalloc_finalize();

	fflush(stdout);
	pid_t pid = fork();
	if (pid < 0)
		return test_fail("Fork failed");
	if (!pid) {
		// Quiet the expected assert message
		int null_fd = open("/dev/null", O_WRONLY);
		if (null_fd >= 0)
			dup2(null_fd, 2);
		rpmalloc_interface_t iface = {0};
		iface.memory_map = test_overlap_map;
		iface.memory_unmap = test_map_fail_unmap;
		iface.memory_commit = test_map_fail_commit;
		iface.memory_decommit = test_map_fail_decommit;
		rpmalloc_initialize(&iface);
		rpmalloc_heap_t* shared = rpmalloc_heap_acquire();
		// The span of the small block is mapped before maps block, the overlapping allocation needs no map
		void* first = rpmalloc_heap_alloc(shared, 16);
		if (!shared || !first)
			_exit(2);
		atomic_store(&test_overlap_map_block, 1);
		targ.fn = test_overlap_thread;
		targ.arg = shared;
		thread_run(&targ);
		while (!atomic_load(&test_overlap_map_reached))
			thread_sleep(1);
		rpmalloc_heap_alloc(shared, 16);
		_exit(0);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) != pid)
		return test_fail("Wait for child failed");
	if (!WIFSIGNALED(status) || (WTERMSIG(status) != SIGABRT))
		return test_fail("First class heap used by two threads at once did not assert");
	printf("Heap overlap assert tests passed\n");
#endif
	return 0;
}

static int
test_heap_map_fail(void) {
#if !defined(_WIN32) && RPMALLOC_FIRST_CLASS_HEAPS
	// A heap whose heap block cannot be mapped is not created: rpmalloc_heap_acquire returns null and the allocation of
	// a thread without a heap fails, instead of using a null heap. Skipped when the interface is not in use (the
	// allocator was initialized by another allocation, as with the standard library override)
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_map_fail_map;
	iface.memory_unmap = test_map_fail_unmap;
	iface.memory_commit = test_map_fail_commit;
	iface.memory_decommit = test_map_fail_decommit;
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	test_keep_maps = 0;
	test_map_fail_next = 0;
	test_map_fail_count = 0;
	rpmalloc_initialize_config(&iface, &config);
	if (!test_keep_maps) {
		rpmalloc_finalize();
		printf("Heap map fail test skipped\n");
		return 0;
	}
	enum { HEAPS = 64 };
	rpmalloc_heap_t* heap[HEAPS];
	unsigned int count = 0;
	test_map_fail_next = 1;
	// The heaps carved from mapped heap blocks are taken before a heap block is mapped
	while (count < HEAPS) {
		heap[count] = rpmalloc_heap_acquire();
		if (!heap[count])
			break;
		++count;
	}
	if (count == HEAPS)
		return test_fail("Heap acquired without mapping a heap block");
	if (!test_map_fail_count)
		return test_fail("Heap acquire failed without a failed map");

	// No heap is left to reuse, a new thread needs a heap block
	thread_arg targ;
	targ.fn = test_map_fail_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	thread_join(thread);
	test_map_fail_next = 0;
	if (test_map_fail_thread_block)
		return test_fail("Thread allocated without a heap block");
	if (test_map_fail_thread_initialized != 0)
		return test_fail("Thread without a heap block initialized, or not initialized once maps succeeded");

	rpmalloc_heap_t* last = rpmalloc_heap_acquire();
	if (!last)
		return test_fail("Heap acquire failed once maps succeeded");
	void* block = rpmalloc_heap_alloc(last, 128);
	if (!block)
		return test_fail("Allocation failed");
	rpmalloc_heap_free_all(last);
	rpmalloc_heap_release(last);
	for (unsigned int iheap = 0; iheap < count; ++iheap)
		rpmalloc_heap_release(heap[iheap]);
	rpmalloc_finalize();
#endif
	printf("Heap map fail tests passed\n");
	return 0;
}

#if ENABLE_ASSERTS && !RPMALLOC_TEST_OVERRIDE && (UINTPTR_MAX > 0xFFFFFFFFu)
static unsigned int test_error_count;
static const char* test_error_message;

//! Error callback counting the failed asserts and keeping the first message, a string literal
static void
test_error_report(const char* message) {
	if (!test_error_count++)
		test_error_message = message;
}
#endif

static int
test_error_callback(void) {
#if ENABLE_ASSERTS && !RPMALLOC_TEST_OVERRIDE && (UINTPTR_MAX > 0xFFFFFFFFu)
	// A failed assert calls the error callback of the memory interface instead of the standard assert(), and the
	// library continues past the check: a petabyte allocation, which no system can map, fails its map without a map
	// fail callback, asserts once and returns null. 64-bit only, a 32-bit size cannot hold it
	rpmalloc_finalize();
	rpmalloc_interface_t iface = {0};
	iface.error_callback = test_error_report;
	test_error_count = 0;
	test_error_message = 0;
	if (rpmalloc_initialize_config(&iface, 0) != 0)
		return test_fail("Initialization with an error callback failed");
	void* block = rpmalloc((size_t)1 << 50);
	unsigned int count = test_error_count;
	const char* message = test_error_message;
	rpfree(block);
	rpmalloc_finalize();
	if (block)
		return test_fail("Allocation the system cannot map succeeded");
	if (count != 1)
		return test_fail("Error callback not called once for the failed map");
	if (test_error_count != count)
		return test_fail("Error callback called by finalize");
	const char* expected = "Failed to map more virtual memory (ptr != 0) at ";
	if (strncmp(message, expected, strlen(expected)))
		return test_fail("Error callback message lacks the assert message or condition");
	const char* location = strstr(message, "rpmalloc.c:");
	if (!location || (location[11] < '0') || (location[11] > '9'))
		return test_fail("Error callback message lacks the source location");
	printf("Error callback tests passed\n");
#endif
	return 0;
}

#if defined(__linux__)
#include <sys/resource.h>
static size_t test_remap_fail_calls;

static int
test_remap_fail_callback(size_t size) {
	(void)sizeof(size);
	++test_remap_fail_calls;
	return 0;
}
#endif

static int
test_huge_remap_fail(void) {
// The fallback reuses a cached mapping, which needs the huge block cache
#if defined(__linux__) && !(defined(HUGE_CACHE_SLOT_COUNT) && (HUGE_CACHE_SLOT_COUNT == 0))
	// A huge block growing through mremap maps its target first. When that map fails the reallocation falls back to
	// allocate, copy and free, which reuses a cached mapping here, so the map fail callback must not be called for the
	// failed target map of a reallocation that succeeds. Decommit is disabled so the block has no reserved range to
	// grow into in place. Skipped when the configuration is not in use (the allocator was initialized by another
	// allocation, as with the standard library override)
	rpmalloc_interface_t iface = {0};
	iface.map_fail_callback = test_remap_fail_callback;
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	config.disable_decommit = 1;
	config.disable_thp = 0;
	rpmalloc_initialize_config(&iface, &config);
	if (!rpmalloc_config()->disable_decommit || rpmalloc_config()->enable_huge_pages) {
		rpmalloc_finalize();
		printf("Huge remap fail test skipped\n");
		return 0;
	}
	const size_t mib = 1024 * 1024;
	unsigned char* block = rpmalloc(64 * mib);
	void* cached = rpmalloc(128 * mib);
	if (!block || !cached)
		return test_fail("Allocation failed");
	for (size_t ofs = 0; ofs < 64 * mib; ofs += 4096)
		block[ofs] = (unsigned char)(ofs >> 12);
	rpfree(cached);

	// Leave room for the cached mapping only, not for the remap target of the span size alignment
	struct rlimit saved;
	getrlimit(RLIMIT_AS, &saved);
	char statm[128] = {0};
	int fd = open("/proc/self/statm", O_RDONLY);
	if (fd < 0)
		return test_fail("Failed to read address space size");
	ssize_t got = read(fd, statm, sizeof(statm) - 1);
	close(fd);
	if (got <= 0)
		return test_fail("Failed to read address space size");
	struct rlimit limit = saved;
	limit.rlim_cur = (rlim_t)(strtoull(statm, 0, 10) * (unsigned long long)sysconf(_SC_PAGESIZE)) + 128 * mib;
	if ((saved.rlim_cur != RLIM_INFINITY) && (limit.rlim_cur > saved.rlim_cur))
		limit.rlim_cur = saved.rlim_cur;
	setrlimit(RLIMIT_AS, &limit);
	test_remap_fail_calls = 0;
	unsigned char* grown = rprealloc(block, 100 * mib);
	setrlimit(RLIMIT_AS, &saved);
	if (!grown)
		return test_fail("Reallocation failed with a cached mapping to reuse");
	for (size_t ofs = 0; ofs < 64 * mib; ofs += 4096) {
		if (grown[ofs] != (unsigned char)(ofs >> 12))
			return test_fail("Reallocation lost the block content");
	}
	if (test_remap_fail_calls)
		return test_fail("Map fail callback called for the remap target of a reallocation that succeeded");
	rpfree(grown);
	rpmalloc_finalize();
	// The configuration is kept for the next initialization without one, restore the default
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
#endif
	printf("Huge remap fail tests passed\n");
	return 0;
}

#if defined(__linux__)
//! Limit the resource to the address space in use plus the given room
static int
test_limit_address_space(int resource, size_t room) {
	char statm[128] = {0};
	int fd = open("/proc/self/statm", O_RDONLY);
	ssize_t got = (fd < 0) ? 0 : read(fd, statm, sizeof(statm) - 1);
	if (fd >= 0)
		close(fd);
	struct rlimit limit;
	if ((got <= 0) || getrlimit(resource, &limit))
		return -1;
	limit.rlim_cur = (rlim_t)(strtoull(statm, 0, 10) * (unsigned long long)sysconf(_SC_PAGESIZE)) + room;
	return setrlimit(resource, &limit);
}
#endif

#if defined(__linux__)
//! Limit the data size to the current one plus the given room
static int
test_limit_data_size(size_t room) {
	char status[4096] = {0};
	int fd = open("/proc/self/status", O_RDONLY);
	ssize_t got = (fd < 0) ? 0 : read(fd, status, sizeof(status) - 1);
	if (fd >= 0)
		close(fd);
	const char* data = (got > 0) ? strstr(status, "VmData:") : 0;
	struct rlimit limit;
	if (!data || getrlimit(RLIMIT_DATA, &limit))
		return -1;
	limit.rlim_cur = (rlim_t)(strtoull(data + 7, 0, 10) * 1024) + room;
	return setrlimit(RLIMIT_DATA, &limit);
}

static atomic_int reserve_limit_started;
static atomic_int reserve_limit_go;
static atomic_int reserve_limit_failed;

static void
reserve_limit_thread(void* arg) {
	// Threads allocating a huge block have a heap already, they would take turns in mapping it
	if ((size_t)arg > (1024 * 1024))
		rpfree(rpmalloc(16));
	atomic_fetch_add(&reserve_limit_started, 1);
	while (!atomic_load(&reserve_limit_go))
		thread_yield();
	errno = 0;
	void* block = rpmalloc((size_t)arg);
	if (!block || errno)
		atomic_fetch_add(&reserve_limit_failed, 1);
	rpfree(block);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

#if RPMALLOC_TEST_YIELD_POINTS
extern atomic_uint rpmalloc_test_huge_unmap_delay_ms;
extern atomic_uint rpmalloc_test_huge_unmap_wait_ms;
#endif

//! Threads allocate, all at once, under a limit that the cached huge mappings use up, set the given
//  size below what is mapped. The cached blocks were written, so unmapping them takes a while, which a thread whose map
//  fails meanwhile must wait for. With idle they were cached for long enough to be unmapped by the first look at the
//  cache
static int
reserve_limit_threads(int thread_count, size_t size, size_t below, int cached_count, size_t cached_size, int idle) {
	struct rlimit saved;
	if (getrlimit(RLIMIT_AS, &saved) || (saved.rlim_cur != RLIM_INFINITY))
		return 0;
	// No heap of an earlier thread is left, except with the override
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize_config(0, &config);
	uintptr_t thread[8];
	thread_arg targ;
	targ.fn = reserve_limit_thread;
	targ.arg = (void*)size;
	atomic_store(&reserve_limit_started, 0);
	atomic_store(&reserve_limit_go, 0);
	atomic_store(&reserve_limit_failed, 0);
	for (int ithread = 0; ithread < thread_count; ++ithread)
		thread[ithread] = thread_run(&targ);
	while (atomic_load(&reserve_limit_started) < thread_count)
		thread_sleep(1);
	void* block[16];
	for (int iblock = 0; iblock < cached_count; ++iblock) {
		block[iblock] = rpmalloc(cached_size - 256);
		memset(block[iblock], 0x5a, cached_size - 256);
	}
	for (int iblock = 0; iblock < cached_count; ++iblock)
		rpfree(block[iblock]);
	if (idle) {
		// Mappings cached for a second are unmapped by the first thread to look at the cache, outside its lock, and the
		// others find it empty
		thread_sleep(1100);
#if RPMALLOC_TEST_YIELD_POINTS
		atomic_store(&rpmalloc_test_huge_unmap_wait_ms, 10000);
		atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 100);
#endif
	}
	int limited = !test_limit_address_space(RLIMIT_AS, 0 - below);
	atomic_store(&reserve_limit_go, 1);
	for (int ithread = 0; ithread < thread_count; ++ithread)
		thread_join(thread[ithread]);
	setrlimit(RLIMIT_AS, &saved);
#if RPMALLOC_TEST_YIELD_POINTS
	atomic_store(&rpmalloc_test_huge_unmap_wait_ms, 200);
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 0);
#endif
	rpmalloc_finalize();
	if (!limited)
		return test_fail("Failed to set limit");
	if (atomic_load(&reserve_limit_failed))
		return test_fail("Cached huge mappings failed the first allocations of threads under a limit");
	return 0;
}

static void* reserve_limit_kept[3];
static int reserve_limit_kept_count;
static int reserve_limit_tries;
static int reserve_limit_moved;

//! Free a block the program can do without and ask for another try
static int
reserve_limit_map_fail(size_t size) {
	(void)sizeof(size);
	// Many tries first, as while waiting for another process to free memory
	reserve_limit_moved |= test_stack_moved(reserve_limit_tries == 0);
	if (++reserve_limit_tries < 100)
		return 1;
	if (!reserve_limit_kept_count)
		return 0;
	rpfree(reserve_limit_kept[--reserve_limit_kept_count]);
	return 1;
}

//! A map fails under a limit, and the map fail callback frees huge blocks. They end up in the cache, which is unmapped
//  for each try
static int
reserve_limit_callback(void) {
	const size_t mib = 1024 * 1024;
	struct rlimit saved;
	if (getrlimit(RLIMIT_AS, &saved) || (saved.rlim_cur != RLIM_INFINITY))
		return 0;
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.map_fail_callback = reserve_limit_map_fail;
	rpmalloc_initialize(&memory_interface);
	rpfree(rpmalloc(16));
	reserve_limit_kept_count = 0;
	reserve_limit_tries = 0;
	reserve_limit_moved = 0;
	for (int iblock = 0; iblock < 3; ++iblock) {
		reserve_limit_kept[iblock] = rpmalloc(300 * mib);
		reserve_limit_kept_count += (reserve_limit_kept[iblock] != 0);
	}
	int failed = (reserve_limit_kept_count != 3) || test_limit_address_space(RLIMIT_AS, 16 * mib);
	void* block = failed ? 0 : rpmalloc(500 * mib);
	setrlimit(RLIMIT_AS, &saved);
	rpfree(block);
	while (reserve_limit_kept_count)
		rpfree(reserve_limit_kept[--reserve_limit_kept_count]);
	rpmalloc_finalize();
	if (reserve_limit_moved)
		return test_fail("Each try the map fail callback asks for uses more stack");
	return (failed || !block) ? test_fail("Blocks freed by the map fail callback did not make room for the map") : 0;
}

//! The mappings are reserve only, the limit is reached by the commit of a page or block and not by its map
static int
reserve_limit_commit(void) {
	const size_t mib = 1024 * 1024;
	struct rlimit saved;
	if (getrlimit(RLIMIT_DATA, &saved) || (saved.rlim_cur != RLIM_INFINITY))
		return 0;
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	config.reserve_only = 1;
	rpmalloc_initialize_config(0, &config);
	int failed = 0;
	if (rpmalloc_config()->reserve_only) {
		void* block[8];
		for (int iblock = 0; iblock < 8; ++iblock)
			block[iblock] = rpmalloc(32 * mib);
		for (int iblock = 0; iblock < 8; ++iblock)
			rpfree(block[iblock]);
		failed = test_limit_data_size(65536);
		errno = 0;
		block[0] = rpmalloc(200000);
		block[1] = rpmalloc(40 * mib);
		failed |= !block[0] || !block[1] || errno;
		setrlimit(RLIMIT_DATA, &saved);
		rpfree(block[0]);
		rpfree(block[1]);
	}
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	return failed ? test_fail("Cached huge mappings failed a commit under a limit") : 0;
}
#endif

#if defined(__linux__)
static void* reserve_limit_grown;

static void
reserve_limit_grow_thread(void* arg) {
	(void)sizeof(arg);
	while (!atomic_load(&reserve_limit_go))
		thread_yield();
	reserve_limit_grown = rprealloc(reserve_limit_grown, 104 * 1024 * 1024);
	rpmalloc_thread_finalize();
	thread_exit(0);
}
#endif

#if defined(__linux__) && RPMALLOC_TEST_YIELD_POINTS
static void
reserve_limit_trim_thread(void* arg) {
	void* block = rpmalloc(50 * 1024 * 1024);
	atomic_fetch_add(&reserve_limit_started, 1);
	while (!atomic_load(&reserve_limit_go))
		thread_yield();
	// Grows in place. More live memory lowers what the cache may hold, and the cached mapping is taken out to be
	// trimmed
	block = rprealloc(block, 253 * 1024 * 1024);
	rpfree(block);
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)arg);
}

static void
reserve_limit_wait_thread(void* arg) {
	rpfree(rpmalloc(16));
	atomic_fetch_add(&reserve_limit_started, 1);
	while (atomic_load(&reserve_limit_go) < 2)
		thread_yield();
	// Large enough for a span or huge block of its own
	void* block = rpmalloc((4 * 1024 * 1024) - 256);
	if (!block)
		atomic_fetch_add(&reserve_limit_failed, 1);
	rpfree(block);
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)arg);
}

//! Returns 1 if the mapping was not trimmed, as after a stall for a second, when the cache unmaps it as unused
static int
reserve_limit_trim(void) {
	// Two threads out of memory wait for a cached mapping another thread took out to trim it. The mapping goes back
	// into the cache with its address range. One of the two takes it out again to unmap it, and the other waits for
	// that too
	const size_t mib = 1024 * 1024;
	struct rlimit saved;
	if (getrlimit(RLIMIT_AS, &saved) || (saved.rlim_cur != RLIM_INFINITY))
		return 0;
	rpmalloc_initialize(0);
	rpfree(rpmalloc(16));
	rpmalloc_thread_trim();
	atomic_store(&reserve_limit_started, 0);
	atomic_store(&reserve_limit_go, 0);
	atomic_store(&reserve_limit_failed, 0);
	void* cached = rpmalloc(257 * mib);
	if (cached)
		memset(cached, 1, 58 * mib);
	rpfree(cached);
	void* live = rpmalloc(20 * mib);
	thread_arg targ[3];
	uintptr_t thread[3];
	for (int ithread = 0; ithread < 3; ++ithread) {
		targ[ithread].fn = ithread ? reserve_limit_wait_thread : reserve_limit_trim_thread;
		targ[ithread].arg = 0;
		thread[ithread] = thread_run(&targ[ithread]);
		while (atomic_load(&reserve_limit_started) <= ithread)
			thread_sleep(1);
	}
	atomic_store(&rpmalloc_test_huge_unmap_wait_ms, 10000);
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 200);
	int limited = !test_limit_address_space(RLIMIT_AS, 100 * mib);
	atomic_store(&reserve_limit_go, 1);
	for (int iwait = 0; atomic_load(&rpmalloc_test_huge_unmap_delay_ms) && (iwait < 2000); ++iwait)
		thread_sleep(1);
	int trimmed = !atomic_load(&rpmalloc_test_huge_unmap_delay_ms);
	if (!trimmed)
		setrlimit(RLIMIT_AS, &saved);
	// Of the unmap by the first of the two
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 100);
	atomic_store(&reserve_limit_go, 2);
	thread_join(thread[1]);
	thread_join(thread[2]);
	setrlimit(RLIMIT_AS, &saved);
	thread_join(thread[0]);
	atomic_store(&rpmalloc_test_huge_unmap_wait_ms, 200);
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 0);
	rpfree(live);
	rpmalloc_finalize();
	if (!limited)
		return test_fail("Failed to set limit");
	if (!trimmed)
		return 1;
	if (atomic_load(&reserve_limit_failed))
		return test_fail("Cached mapping trimmed by another thread failed an allocation under a limit");
	return 0;
}
#endif

static int
test_huge_reserve_limit(void) {
#if defined(__linux__)
	// Huge blocks reserve address range past their end, up to the next multiple of the 256MiB span size. Under a limit
	// charging the range, set after the allocator is initialized, they must not: the limit leaves room for 4GiB, which
	// 16 blocks would use up
	static void* block[256];
	const int resource[2] = {RLIMIT_AS, RLIMIT_DATA};
	const size_t mib = 1024 * 1024;
	// The block ends on a huge page boundary, transparent huge pages do not keep it from reserving
	const size_t size = (4 * mib) - 256;
	rpmalloc_initialize(0);
	int disable_decommit = rpmalloc_config()->disable_decommit;
	rpmalloc_finalize();
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
	// The sanitizers map memory of their own, which fails under the limit
	disable_decommit = 1;
#endif
	if (disable_decommit) {
		printf("Huge reserve limit tests skipped\n");
		return 0;
	}
	for (int itest = 0; itest < 2; ++itest) {
		struct rlimit saved;
		if (getrlimit(resource[itest], &saved) || (saved.rlim_cur != RLIM_INFINITY)) {
			printf("Huge reserve limit test %d skipped (limited)\n", itest);
			continue;
		}
		rpmalloc_initialize(0);
		// Map the heap and span of the thread before the limit is set
		rpfree(rpmalloc(16));
		if (test_limit_address_space(resource[itest], 4096 * mib))
			return test_fail("Failed to set limit");
		size_t count = 0;
		while ((count < 256) && ((block[count] = rpmalloc(size)) != 0))
			++count;
		setrlimit(resource[itest], &saved);
		for (size_t iblock = 0; iblock < count; ++iblock)
			rpfree(block[iblock]);
		if (count < 256)
			return test_fail("Huge blocks reserved the address range a resource limit allows");
		rpmalloc_thread_trim();

		// The cached mappings of blocks freed before the limit is set hold the range they reserved. They are unmapped
		// for a map the limit has no room for otherwise
		for (size_t iblock = 0; iblock < 16; ++iblock)
			block[iblock] = rpmalloc(size);
		for (size_t iblock = 0; iblock < 16; ++iblock)
			rpfree(block[iblock]);
		if (test_limit_address_space(resource[itest], 64 * mib))
			return test_fail("Failed to set limit");
		block[0] = rpmalloc(300 * mib);
		setrlimit(resource[itest], &saved);
		if (!block[0])
			return test_fail("Cached huge mappings kept while a resource limit failed an allocation");
		rpfree(block[0]);
		rpmalloc_thread_trim();

		// A reallocation asks for more than the size, for further growth, but does with the size if there is no room.
		// The block is allocated under a limit, so it has no range to grow into in place, and the maps need the span
		// size on top for the alignment
		if (test_limit_address_space(resource[itest], 4096 * mib))
			return test_fail("Failed to set limit");
		unsigned char* grown = rpmalloc(100 * mib);
		if (!grown || test_limit_address_space(resource[itest], (256 + 120) * mib))
			return test_fail("Failed to set limit");
		memset(grown, 0x5a, mib);
		errno = 0;
		grown = rprealloc(grown, 104 * mib);
		int grown_error = errno;
		setrlimit(resource[itest], &saved);
		if (!grown)
			return test_fail("Reallocation failed with room for the size but not for the extra for further growth");
		if ((grown[0] != 0x5a) || (grown[mib - 1] != 0x5a))
			return test_fail("Reallocation lost the block content");
		if (grown_error)
			return test_fail("Reallocation that succeeded changed errno");
		rpfree(grown);
		rpmalloc_thread_trim();

		// The same by a thread whose first call it is, which has no heap yet
		if (test_limit_address_space(resource[itest], 4096 * mib))
			return test_fail("Failed to set limit");
		reserve_limit_grown = rpmalloc(100 * mib);
		thread_arg targ;
		targ.fn = reserve_limit_grow_thread;
		targ.arg = 0;
		atomic_store(&reserve_limit_go, 0);
		uintptr_t thread = thread_run(&targ);
		int limited = reserve_limit_grown && !test_limit_address_space(resource[itest], (256 + 120) * mib);
		atomic_store(&reserve_limit_go, 1);
		thread_join(thread);
		setrlimit(resource[itest], &saved);
		if (!limited)
			return test_fail("Failed to set limit");
		if (!reserve_limit_grown)
			return test_fail("Reallocation by a thread without a heap failed with room for the size");
		rpfree(reserve_limit_grown);
		rpmalloc_finalize();
	}
	// Each cached mapping takes 256MiB of address range. The block of 300MiB fits in none, and mapping it takes 556MiB
	// until the map is aligned
	if (reserve_limit_threads(6, 64, 0, 16, 4 * mib, 0) ||
	    reserve_limit_threads(2, 300 * mib, 700 * mib, 8, 16 * mib, 0) ||
	    reserve_limit_threads(6, 64, 0, 16, 4 * mib, 1) || reserve_limit_threads(8, 3 * mib, 0, 16, 4 * mib, 1) ||
	    reserve_limit_commit() || reserve_limit_callback())
		return -1;
#if RPMALLOC_TEST_YIELD_POINTS
	int trimmed = 1;
	for (int iround = 0; (iround < 5) && (trimmed > 0); ++iround)
		trimmed = reserve_limit_trim();
	if (trimmed)
		return (trimmed < 0) ? -1 : test_fail("Cached mapping not trimmed for a block growing in place");
#endif
	printf("Huge reserve limit tests passed\n");
#endif
	return 0;
}

#if defined(__linux__)
static long
test_minor_faults(void) {
	struct rusage usage;
	getrusage(RUSAGE_SELF, &usage);
	return usage.ru_minflt;
}

static void
test_fill_pages(unsigned char* block, size_t size, unsigned char seed) {
	for (size_t ofs = 0; ofs < size; ofs += 4096)
		block[ofs] = (unsigned char)((ofs >> 12) + seed);
}

//! Map a page right after the address range reserved for a huge block, unless something is mapped there already
static void*
test_map_after(void* block) {
	void* address = (void*)(((uintptr_t)block | (((uintptr_t)256 * 1024 * 1024) - 1)) + 1);
	return mmap(address, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

static int
test_check_pages(const unsigned char* block, size_t size, unsigned char seed) {
	for (size_t ofs = 0; ofs < size; ofs += 4096) {
		if (block[ofs] != (unsigned char)((ofs >> 12) + seed))
			return 0;
	}
	return 1;
}
#endif

#if defined(__linux__) && RPMALLOC_FIRST_CLASS_HEAPS
static unsigned char* huge_grow_thread_block;
static rpmalloc_heap_t* huge_grow_thread_owner;

static void
huge_grow_thread(void* arg) {
	(void)sizeof(arg);
	// The first call of the thread, which has no heap of its own yet, grows a block of another thread by its size
	// while a fitting cached mapping is free. It skips the cache and grows the block with a remap, or allocates it on
	// the regular path, which gives the thread a heap
	const size_t mib = 1024 * 1024;
	unsigned char* grown = rprealloc(huge_grow_thread_block, 420 * mib);
	if (!grown || !test_check_pages(grown, 200 * mib, 5))
		thread_exit(1);
	test_fill_pages(grown + 200 * mib, 220 * mib, 6);
	// The block grows in place, keeping its heap, or is allocated by the heap the thread was given, never by the
	// fallback heap of a thread without a heap
	void* small = rpmalloc(16);
	rpmalloc_heap_t* owner = rpmalloc_get_heap_for_ptr(grown);
	int owned = small && ((owner == huge_grow_thread_owner) || (owner == rpmalloc_get_heap_for_ptr(small)));
	rpfree(small);
	huge_grow_thread_block = grown;
	if (!owned)
		thread_exit(2);
	thread_exit(0);
}
#endif

static int
test_huge_grow(void) {
#if defined(__linux__) && RPMALLOC_FIRST_CLASS_HEAPS
	// A huge block of a first class heap that cannot grow in place within its mapping grows with mremap like a block
	// of a thread heap, staying in the huge span list the heap frees. A block of any heap grows into a cached mapping
	// that fits, already committed, before mapping a new one
	const size_t mib = 1024 * 1024;
	rpmalloc_config_t config = {0};
	if (rpmalloc_initialize_config(0, &config) != 0) {
		printf("Huge grow test skipped\n");
		return 0;
	}
	if (config.enable_huge_pages) {
		rpmalloc_finalize();
		printf("Huge grow test skipped\n");
		return 0;
	}
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return test_fail("Heap acquire failed");
	unsigned char* other = rpmalloc_heap_alloc(heap, 8 * mib);
	unsigned char* block = rpmalloc_heap_alloc(heap, 250 * mib);
	unsigned char* last = rpmalloc_heap_alloc(heap, 8 * mib);
	if (!other || !block || !last)
		return test_fail("Huge allocation failed");
	test_fill_pages(block, 250 * mib, 1);
	// Beyond the span size reserved for the block it can only grow into free address range, which a page mapped after
	// it takes
	void* after = test_map_after(block);
	long faults = test_minor_faults();
	unsigned char* grown = rpmalloc_heap_realloc(heap, block, 300 * mib, 0);
	faults = test_minor_faults() - faults;
	munmap(after, 4096);
	if (!grown)
		return test_fail("Huge reallocation failed");
	if (grown == block)
		return test_fail("Huge block grown into mapped address range");
	if (!test_check_pages(grown, 250 * mib, 1))
		return test_fail("Data not preserved by huge block growth");
	// Copying faults in every page of the new mapping, a remap none of the moved pages
	if (faults > 4096)
		return test_fail("First class heap huge block not grown with mremap");
	test_fill_pages(grown + 250 * mib, 50 * mib, 2);
	// The heap frees the grown block, the list links of the moved span and its neighbors are fixed up
	rpmalloc_heap_free(heap, other);
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);

	// A freed, cached mapping that fits the grown size is used instead of a remap. The block grows by its size, so
	// the cache is preferred with transparent huge pages too
	unsigned char* cached = rpmalloc(500 * mib);
	block = rpmalloc(200 * mib);
	if (!cached || !block)
		return test_fail("Huge allocation failed");
	test_fill_pages(cached, 500 * mib, 3);
	test_fill_pages(block, 200 * mib, 4);
	rpfree(cached);
	faults = test_minor_faults();
	grown = rprealloc(block, 420 * mib);
	faults = test_minor_faults() - faults;
	if (!grown)
		return test_fail("Huge reallocation failed");
	if (!test_check_pages(grown, 200 * mib, 4))
		return test_fail("Data not preserved by huge block growth into cached mapping");
	if (grown != cached)
		return test_fail("Huge block not grown into a fitting cached mapping");
	if (faults > 4096)
		return test_fail("Huge block growth into a cached mapping faulted in pages");
	rpfree(grown);

	// A thread without a heap of its own does not grow a block into a cached mapping on the fallback heap
	cached = rpmalloc(500 * mib);
	block = rpmalloc(200 * mib);
	if (!cached || !block)
		return test_fail("Huge allocation failed");
	test_fill_pages(cached, 500 * mib, 3);
	test_fill_pages(block, 200 * mib, 5);
	rpfree(cached);
	huge_grow_thread_block = block;
	huge_grow_thread_owner = rpmalloc_get_heap_for_ptr(block);
	thread_arg targ;
	targ.fn = huge_grow_thread;
	targ.arg = 0;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Huge block growth from a thread without a heap failed");
	grown = huge_grow_thread_block;
	if (!test_check_pages(grown, 200 * mib, 5) || !test_check_pages(grown + 200 * mib, 220 * mib, 6))
		return test_fail("Data not preserved by huge block growth from a thread without a heap");
	rpfree(grown);
	rpmalloc_finalize();
	printf("Huge grow tests passed\n");
#endif
	return 0;
}

#if defined(__linux__) && defined(MADV_DONTDUMP)
#include <sys/resource.h>
static atomic_int huge_split_stop;

static size_t
test_address_space_size(void) {
	char statm[128] = {0};
	int fd = open("/proc/self/statm", O_RDONLY);
	ssize_t got = (fd < 0) ? 0 : read(fd, statm, sizeof(statm) - 1);
	if (fd >= 0)
		close(fd);
	return (got > 0) ? ((size_t)strtoull(statm, 0, 10) * (size_t)sysconf(_SC_PAGESIZE)) : 0;
}

//! Maps memory while another thread fails to remap blocks, a page unmapped under it crashes or reads as zero
static void
huge_split_map_thread(void* arg) {
	(void)sizeof(arg);
	const size_t size = (size_t)512 * 1024 * 1024;
	int failed = 0;
	while (!atomic_load(&huge_split_stop) && !failed) {
		volatile char* map =
		    mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		if (map == MAP_FAILED)
			continue;
		for (size_t ofs = 0; ofs < size; ofs += size / 16)
			map[ofs] = 42;
		for (size_t ofs = 0; ofs < size; ofs += size / 16)
			failed |= (map[ofs] != 42);
		munmap((void*)map, size);
	}
	thread_exit((uintptr_t)failed);
}
#endif

static int
test_huge_split_grow(void) {
#if defined(__linux__) && defined(MADV_DONTDUMP)
	// The kernel refuses to remap a huge block whose mapping a program call on a part of it split, as excluding it from
	// core dumps does, or that is locked in memory and would grow past the lock limit. The block is copied instead,
	// keeping its content, and no remap target is left mapped. Decommit is disabled so the block has no reserved range
	// to grow into in place
	const size_t mib = 1024 * 1024;
	rpmalloc_config_t config = {0};
	config.disable_decommit = 1;
	rpmalloc_initialize_config(0, &config);
	struct rlimit saved;
	getrlimit(RLIMIT_MEMLOCK, &saved);
	struct rlimit limit = saved;
	limit.rlim_cur = 8 * mib;
	if ((limit.rlim_max == RLIM_INFINITY) || (limit.rlim_max >= limit.rlim_cur))
		setrlimit(RLIMIT_MEMLOCK, &limit);
	for (int locked = 0; locked < 2; ++locked) {
		size_t mapped = 0;
		for (int iloop = 0; iloop < 32; ++iloop) {
			unsigned char* block = rpmalloc(5 * mib);
			if (!block)
				return test_fail("Huge allocation failed");
			test_fill_pages(block, 5 * mib, (unsigned char)iloop);
			if (locked) {
				// Fails without the privilege or limit to lock that much, the block then moves
				(void)!mlock(block, rpmalloc_usable_size(block));
			} else {
				uintptr_t part = ((uintptr_t)block + (2 * mib)) & ~(uintptr_t)(mib - 1);
				if (madvise((void*)part, mib, MADV_DONTDUMP))
					return test_fail("Failed to split huge block mapping");
			}
			errno = 0;
			unsigned char* grown = rprealloc(block, 14 * mib);
			if (!grown || errno)
				return test_fail("Failed to grow a huge block the kernel does not remap");
			if (!test_check_pages(grown, 5 * mib, (unsigned char)iloop))
				return test_fail("Data not preserved by the growth of a huge block the kernel does not remap");
			test_fill_pages(grown, 14 * mib, 7);
			rpfree(grown);
			// The next block does not grow into a cached mapping
			rpmalloc_thread_trim();
			if (!iloop)
				mapped = test_address_space_size();
		}
		if (test_address_space_size() > (mapped + 64 * mib))
			return test_fail("Address range left mapped by growing huge blocks the kernel does not remap");
	}
	setrlimit(RLIMIT_MEMLOCK, &saved);

	// Up to Linux 6.16 a failing remap unmaps its target first, where another thread can then have mapped memory
	atomic_store(&huge_split_stop, 0);
	thread_arg targ;
	targ.fn = huge_split_map_thread;
	targ.arg = 0;
	uintptr_t thread[2] = {thread_run(&targ), thread_run(&targ)};
	for (int iloop = 0; iloop < 1000; ++iloop) {
		unsigned char* block = rpmalloc(5 * mib);
		if (!block)
			return test_fail("Huge allocation failed");
		madvise((void*)(((uintptr_t)block + (2 * mib)) & ~(uintptr_t)(mib - 1)), mib, MADV_DONTDUMP);
		block = rprealloc(block, 14 * mib);
		if (!block)
			return test_fail("Failed to grow a huge block with a split mapping");
		rpfree(block);
		// The next block does not grow into a cached mapping, it is remapped too
		rpmalloc_thread_trim();
	}
	atomic_store(&huge_split_stop, 1);
	int failed = (thread_join(thread[0]) != 0);
	failed |= (thread_join(thread[1]) != 0);
	if (failed)
		return test_fail("Memory another thread mapped unmapped by a failed remap");
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Huge split mapping grow tests passed\n");
#endif
	return 0;
}

#if defined(__linux__) && RPMALLOC_TEST_YIELD_POINTS && RPMALLOC_FIRST_CLASS_HEAPS
extern atomic_int rpmalloc_test_remap_error;
extern _Atomic(void*) rpmalloc_test_remap_page;

//! Grow the middle one of three huge blocks of a heap, or without one of the thread, whose move fails with the error
static int
huge_move_fail(rpmalloc_heap_t* heap, int error, int lost) {
	const size_t mib = 1024 * 1024;
	unsigned char* block[3];
	for (int iblock = 0; iblock < 3; ++iblock) {
		block[iblock] = heap ? rpmalloc_heap_alloc(heap, 5 * mib) : rpmalloc(5 * mib);
		if (!block[iblock])
			return test_fail("Huge allocation failed");
		test_fill_pages(block[iblock], 5 * mib, (unsigned char)iblock);
	}
	void* after = test_map_after(block[1]);
	atomic_store(&rpmalloc_test_remap_page, 0);
	atomic_store(&rpmalloc_test_remap_error, error);
	errno = 0;
	unsigned char* grown = heap ? rpmalloc_heap_realloc(heap, block[1], 300 * mib, 0) : rprealloc(block[1], 300 * mib);
	int grown_error = errno;
	munmap(after, 4096);
	if (atomic_exchange(&rpmalloc_test_remap_error, 0))
		return test_fail("Huge block not moved to grow");
	if (!grown || grown_error)
		return test_fail("Failed to grow a huge block after a failed move");
	unsigned char* page = atomic_load(&rpmalloc_test_remap_page);
	if (lost != (page != 0))
		return test_fail("Target of a failed move taken as mapped or unmapped by the wrong error");
	unsigned char resident;
	if (page && mincore(page, 4096, &resident))
		return test_fail("Memory another thread mapped unmapped by a failed move");
	if (page)
		munmap(page, 4096);
	block[1] = grown;
	for (int iblock = 0; iblock < 3; ++iblock) {
		if (!test_check_pages(block[iblock], 5 * mib, (unsigned char)iblock))
			return test_fail("Data not preserved by a failed move of a huge block");
		if (heap)
			rpmalloc_heap_free(heap, block[iblock]);
		else
			rpfree(block[iblock]);
	}
	rpmalloc_thread_trim();
	return 0;
}

static int
test_kernel_before_52(void) {
	struct utsname name;
	int major = 0;
	int minor = 0;
	return !uname(&name) && (sscanf(name.release, "%d.%d", &major, &minor) == 2) &&
	       ((major < 5) || ((major == 5) && (minor < 2)));
}

static int
test_huge_move_fail(void) {
	// A move the kernel fails, as at the limit on the number of mappings, leaves the block where it was, in its huge
	// block list, and the block is copied instead. The target is unmapped unless the kernel can have done so, when
	// another thread can have mapped memory there. Before Linux 5.2 that is so at the limit too, tested with the
	// kernel reporting an old version
	const int error[3] = {ENOMEM, EFAULT, ENOMEM};
	const unsigned long uname26 = 0x20000;
	rpmalloc_config_t config = {0};
	rpmalloc_initialize_config(0, &config);
	if (rpmalloc_config()->enable_huge_pages) {
		rpmalloc_finalize();
		printf("Huge move fail tests skipped\n");
		return 0;
	}
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	int persona = personality(0xffffffff);
	const int old_kernel = test_kernel_before_52();
	for (int itest = 0; itest < 3; ++itest) {
		if ((itest == 2) && ((persona < 0) || (personality((unsigned long)persona | uname26) < 0)))
			break;
		// Emulated systems can report a version of their own
		if ((itest == 2) && !test_kernel_before_52()) {
			personality((unsigned long)persona);
			break;
		}
		int failed = 0;
		size_t mapped = 0;
		for (int iloop = 0; (iloop < 8) && !failed; ++iloop) {
			failed = huge_move_fail((iloop & 1) ? heap : 0, error[itest], itest || old_kernel);
			if (iloop == 1)
				mapped = test_address_space_size();
		}
		if (itest == 2)
			personality((unsigned long)persona);
		if (failed)
			return -1;
		if (test_address_space_size() > (mapped + 64 * 1024 * 1024))
			return test_fail("Address range left mapped by failed moves of huge blocks");
	}
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
	rpmalloc_finalize();
	printf("Huge move fail tests passed\n");
	return 0;
}
#else
static int
test_huge_move_fail(void) {
	return 0;
}
#endif

static int
test_custom_decommit_zero(void) {
#if !defined(_WIN32)
	// Zeroed allocations take recommitted pages as zero only with the default memory interface, a custom interface
	// may keep the content of the pages it decommits. Skipped when the interface is not in use (the allocator was
	// initialized by another allocation)
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_keep_map;
	iface.memory_unmap = test_keep_unmap;
	iface.memory_commit = test_keep_commit;
	iface.memory_decommit = test_keep_decommit;
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	test_keep_maps = 0;
	rpmalloc_initialize_config(&iface, &config);
	enum { BLOCKS = 48 * 16 };
	const size_t size = 4000;
	static void* block[BLOCKS];
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		block[i] = rpmalloc(size);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, size);
	}
	int used = (test_keep_maps != 0);
	for (unsigned int i = 0; i < BLOCKS; ++i)
		rpfree(block[i]);
	// Decommits the free pages, which keep their content
	rpmalloc_thread_collect();
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		const unsigned char* bytes = rpcalloc(1, size);
		if (!bytes)
			return test_fail("Allocation failed");
		for (size_t ibyte = 0; ibyte < size; ++ibyte) {
			if (bytes[ibyte] != 0)
				return test_fail("Zeroed allocation from a page recommitted by a custom interface not zeroed");
		}
		block[i] = (void*)bytes;
	}
	for (unsigned int i = 0; i < BLOCKS; ++i)
		rpfree(block[i]);
	rpmalloc_finalize();
	if (!used) {
		printf("Custom interface decommit test skipped\n");
		return 0;
	}
#endif
	printf("Custom interface decommit tests passed\n");
	return 0;
}

static int
test_map_only_interface(void) {
#if !RPMALLOC_TEST_OVERRIDE
	// A global memory interface with only map and unmap functions has its memory used as mapped with decommit
	// enabled, the blocks of heap structures too, which were committed with the missing commit function. First the
	// heaps are kept from an initialization with the default interface, so only a block of heap configuration entries
	// is mapped and committed, then every heap structure is mapped through the interface. The interface unmaps with
	// munmap or VirtualFree(MEM_RELEASE), and both also release the mappings of the default interface, so it can run
	// over heaps the default interface mapped
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	config.unmap_on_finalize = 0;
	rpmalloc_initialize_config(0, &config);
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_release(rpmalloc_heap_acquire());
#endif
	rpmalloc_finalize();

	rpmalloc_interface_t iface = {0};
#if defined(_WIN32)
	iface.memory_map = test_commit_fail_map;
	iface.memory_unmap = test_commit_fail_unmap;
	size_t* map_count = &test_commit_fail_maps;
#else
	iface.memory_map = test_keep_map;
	iface.memory_unmap = test_keep_unmap;
	size_t* map_count = &test_keep_maps;
#endif
	config.unmap_on_finalize = 1;
	*map_count = 0;
	if (rpmalloc_initialize_config(&iface, &config) != 0)
		return test_fail("Initialize with a map and unmap only interface failed");
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_config_t heap_config = {0, "rpmalloc-map-only-test"};
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
	void* heap_block = heap ? rpmalloc_heap_alloc(heap, 1000) : 0;
	if (!heap_block)
		return test_fail("Allocation from a configured heap failed with a map and unmap only interface");
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
#endif
	rpmalloc_finalize();

	if (rpmalloc_initialize_config(&iface, &config) != 0)
		return test_fail("Initialize with a map and unmap only interface failed");
	static const size_t size[] = {16, 1000, 20000, 200000, 1024 * 1024, 3 * 1024 * 1024, 64 * 1024 * 1024};
	enum { SIZES = sizeof(size) / sizeof(size[0]) };
	void* block[SIZES];
	for (int iloop = 0; iloop < 2; ++iloop) {
		for (int isize = 0; isize < SIZES; ++isize) {
			block[isize] = iloop ? rpcalloc(1, size[isize]) : rpmalloc(size[isize]);
			if (!block[isize])
				return test_fail("Allocation failed with a map and unmap only interface");
			const unsigned char* bytes = block[isize];
			for (size_t ibyte = 0; iloop && (ibyte < size[isize]); ibyte += 1021) {
				if (bytes[ibyte])
					return test_fail("Zeroed allocation not zeroed with a map and unmap only interface");
			}
			memset(block[isize], 0x5a, size[isize]);
		}
		for (int isize = 0; isize < SIZES; ++isize)
			rpfree(block[isize]);
		rpmalloc_thread_collect_unused();
	}
#if RPMALLOC_FIRST_CLASS_HEAPS
	for (int iheap = 0; iheap < 2; ++iheap) {
		heap = iheap ? rpmalloc_heap_acquire_ex(&heap_config) : rpmalloc_heap_acquire();
		heap_block = heap ? rpmalloc_heap_alloc(heap, 200000) : 0;
		if (!heap_block)
			return test_fail("Allocation from a first class heap failed with a map and unmap only interface");
		rpmalloc_heap_free_all(heap);
		rpmalloc_heap_release(heap);
	}
#endif
	rpmalloc_thread_trim();
	int used = (*map_count != 0);
	rpmalloc_finalize();
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	if (!used)
		return test_fail("Map and unmap only interface not used");
	printf("Map and unmap only interface tests passed\n");
#endif
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
static int test_interface_fail_calls;

static int
test_interface_map_fail(size_t size) {
	(void)sizeof(size);
	++test_interface_fail_calls;
	return 0;
}

static const rpmalloc_interface_t test_const_interface = {0, 0, 0, 0, test_interface_map_fail, 0};

//! Initialize with an interface on the stack, out of scope once this returns. Called through a pointer so it is not
//  inlined, and the next call overwrites the stack of the interface
static int
test_interface_initialize_scoped(void) {
	rpmalloc_interface_t scoped;
	memset(&scoped, 0, sizeof(scoped));
	scoped.map_fail_callback = test_interface_map_fail;
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	if (rpmalloc_initialize_config(&scoped, &config) != 0)
		return -1;
	return (scoped.memory_map || scoped.memory_commit || scoped.memory_decommit || scoped.memory_unmap) ? -2 : 0;
}

static void
test_interface_overwrite_stack(void) {
	volatile unsigned char stack[1024];
	for (size_t ibyte = 0; ibyte < sizeof(stack); ++ibyte)
		stack[ibyte] = 0xa5;
}

static void* volatile test_interface_block;

//! A map of a quarter of the address space, which cannot succeed on 64-bit platforms, reaches the map fail callback of
//  the interface in use. Passes where the map succeeds
static int
test_interface_map_fails(void) {
	test_interface_fail_calls = 0;
	test_interface_block = rpmalloc((size_t)-1 >> 2);
	if (test_interface_block) {
		rpfree(test_interface_block);
		test_interface_block = 0;
		return 1;
	}
	return test_interface_fail_calls ? 1 : 0;
}
#endif

static int
test_interface_copy(void) {
#if !RPMALLOC_TEST_OVERRIDE
	// The memory interface is copied at initialization, so a const interface in read-only memory and one going out of
	// scope after the call work and are never changed. The default functions were written to the interface, which
	// crashed for one in read-only memory, and the allocator kept a pointer to it. An interface without memory_map and
	// memory_unmap is no longer filled in, so a heap acquire rejects it also when it was passed to the initialization
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	if (rpmalloc_initialize(&test_const_interface) != 0)
		return test_fail("Initialize with a const interface failed");
	void* block = rpmalloc(64 * 1024 * 1024);
	if (!block)
		return test_fail("Allocation failed with a const interface");
	rpfree(block);
	if (!test_interface_map_fails())
		return test_fail("Map fail callback of a const interface not called");
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_config_t const_heap_config = {&test_const_interface, 0};
	errno = 0;
	if (rpmalloc_heap_acquire_ex(&const_heap_config) || (errno != EINVAL))
		return test_fail("Heap acquired with the initialization interface without memory_map and memory_unmap");
#endif
	rpmalloc_finalize();

	int (*volatile initialize_scoped)(void) = test_interface_initialize_scoped;
	void (*volatile overwrite_stack)(void) = test_interface_overwrite_stack;
	int result = initialize_scoped();
	if (result == -1)
		return test_fail("Initialize with an interface on the stack failed");
	if (result == -2)
		return test_fail("Initialize wrote to the memory interface");
	overwrite_stack();
	static const size_t size[] = {16, 1000, 20000, 200000, 64 * 1024 * 1024};
	for (size_t isize = 0; isize < sizeof(size) / sizeof(size[0]); ++isize) {
		block = rpmalloc(size[isize]);
		if (!block)
			return test_fail("Allocation failed with an interface out of scope");
		memset(block, 0x5a, size[isize]);
		rpfree(block);
	}
	if (!test_interface_map_fails())
		return test_fail("Map fail callback of an interface out of scope not called");
	rpmalloc_finalize();

#if RPMALLOC_FIRST_CLASS_HEAPS
	// A heap acquired with the interface passed to the initialization is configured with it like with any other
	// interface, its huge blocks bypass the huge block cache and are unmapped when freed
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_commit_fail_map;
	iface.memory_unmap = test_commit_fail_unmap;
	rpmalloc_initialize_config(&iface, &config);
	rpmalloc_heap_config_t heap_config = {&iface, 0};
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
	block = heap ? rpmalloc_heap_alloc(heap, 16 * 1024 * 1024) : 0;
	if (!block)
		return test_fail("Allocation from a heap configured with the global interface failed");
	size_t unmaps = test_commit_fail_unmaps;
	rpmalloc_heap_free(heap, block);
	if (test_commit_fail_unmaps != unmaps + 1)
		return test_fail("Huge block of a heap configured with the interface passed to initialize not unmapped");
	rpmalloc_heap_release(heap);
	rpmalloc_finalize();

	// A heap configured with only a page name maps through the default interface, and a span it keeps across a
	// finalize is unmapped through it after an initialization with another interface. The span recorded the copy of
	// the interface, which that initialization overwrote
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_heap_config_t name_config = {0, "rpmalloc-interface-copy-test"};
	heap = rpmalloc_heap_acquire_ex(&name_config);
	block = heap ? rpmalloc_heap_alloc(heap, 1000) : 0;
	if (!block)
		return test_fail("Allocation from a heap configured with a page name failed");
	rpmalloc_heap_free(heap, block);
	rpmalloc_finalize();
	rpmalloc_initialize_config(&iface, &config);
	unmaps = test_commit_fail_unmaps;
	rpmalloc_heap_release(heap);
	if (test_commit_fail_unmaps != unmaps)
		return test_fail("Span of a heap configured with a page name unmapped through a later interface");
	rpmalloc_finalize();
#endif
	memset(&config, 0, sizeof(config));
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	printf("Memory interface copy tests passed\n");
#endif
	return 0;
}

//! Set if huge blocks may use transparent huge pages: on Linux with a huge page of at most 2MiB, either with
//  enable_thp or unless explicit huge pages are in use, disable_thp is set or the system mode is "never", as huge
//  blocks then get huge pages by default
static int
test_huge_thp(void) {
	const rpmalloc_config_t* config = rpmalloc_config();
#if defined(__linux__)
	if (test_thp_pmd_size() > (2 * 1024 * 1024))
		return 0;
	if (config->enable_thp)
		return 1;
	if (config->enable_huge_pages || config->disable_thp)
		return 0;
	char thp_state[128] = {0};
	int fd = open("/sys/kernel/mm/transparent_hugepage/enabled", O_RDONLY);
	if (fd >= 0) {
		ssize_t got = read(fd, thp_state, sizeof(thp_state) - 1);
		(void)got;
		close(fd);
	}
	return !strstr(thp_state, "[never]");
#else
	return config->enable_thp;
#endif
}

//! Check the huge allocation statistics are back at the given value once the test has freed its huge blocks, so
//  reuse, growth and shrinking in place account the same committed bytes as the free
//! Largest usable size of a huge block beyond its request: the page size, or with transparent huge pages in use a
//  huge page, as huge block mappings are then rounded up to whole huge pages
static size_t
test_huge_slack(void) {
	size_t page_size = rpmalloc_config()->page_size;
	size_t thp_size = 2 * 1024 * 1024;
	return (test_huge_thp() && (thp_size > page_size)) ? thp_size : page_size;
}

static int
test_huge_alloc_restored(size_t huge_alloc) {
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	return stats.huge_alloc == huge_alloc;
}

static int
test_huge_cache(void) {
	// A freed huge block mapping is cached and reused for a smaller request (of at least two fifths of its committed
	// size) with the requested usable size, the reused block grows in place within the mapping and is zeroed for
	// calloc. Where the mapping reserves the address range up to a multiple of the span size, it is reused for a
	// larger request and grows in place up to it. A cached mapping is evicted when cached plus live huge bytes exceed
	// the recent peak of live huge bytes plus the headroom or the cached bytes exceed the cached limit, or trimmed by
	// the excess if it holds more, and unmapped by a collect or the page refill path once idle for an epoch. A request
	// missing the cache while it holds mappings too large for it takes the bytes it commits out of the cache. With
	// decommit disabled, as in a build with ENABLE_DECOMMIT=0, mappings cannot decommit and are reused for requests of
	// at least half their committed size, and the parts decommitting, trimming or committing a mapping are skipped
	rpmalloc_initialize(0);
	int decommit = !rpmalloc_config()->disable_decommit;
	rpmalloc_global_statistics_t baseline;
	rpmalloc_global_statistics(&baseline);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	const size_t mib = 1024 * 1024;
	const size_t span_size = 256 * mib;

	char* block = rpmalloc(48 * mib);
	if (!block)
		return test_fail("Huge allocation failed");
	rpmalloc_global_statistics(&after);
	// The mapping reserves the range up to the span size unless the system charges the reserved range as committed
	// memory (strict overcommit accounting or an address space limit), which the mapped size shows
	int reserved = (after.mapped >= (baseline.mapped + span_size));
	memset(block, 0x5a, 48 * mib);
	rpfree(block);

	const size_t reuse_size = decommit ? (20 * mib) : (25 * mib);
	char* reuse = rpmalloc(reuse_size);
	if (reuse != block)
		return test_fail("Cached huge mapping not reused for a smaller request");
	size_t usable_size = rpmalloc_usable_size(reuse);
	if ((usable_size < reuse_size) || (usable_size > (reuse_size + test_huge_slack())))
		return test_fail("Reused huge mapping has bad usable size");
	memset(reuse, 0x11, reuse_size);

	char* grown = rprealloc(reuse, 40 * mib);
	if (grown != block)
		return test_fail("Huge block not grown in place within its mapping");
	if (rpmalloc_usable_size(grown) < (40 * mib))
		return test_fail("Grown huge block has bad usable size");
	for (size_t ibyte = 0; ibyte < reuse_size; ibyte += 4093) {
		if (grown[ibyte] != 0x11)
			return test_fail("Data not preserved by in place huge block growth");
	}
	memset(grown, 0x22, 40 * mib);
	rpfree(grown);

	unsigned char* zeroed = rpcalloc(1, 30 * mib);
	if ((void*)zeroed != (void*)block)
		return test_fail("Cached huge mapping not reused for calloc");
	for (size_t ibyte = 0; ibyte < (30 * mib); ibyte += 509) {
		if (zeroed[ibyte])
			return test_fail("Reused huge mapping not zeroed by calloc");
	}
	rpfree(zeroed);
	if (!test_huge_alloc_restored(baseline.huge_alloc))
		return test_fail("Huge allocation statistics not restored after freeing the reused and grown blocks");

	if (reserved) {
		// The cached mapping is reused for a larger request within its reserved range, and the block grows in place
		// beyond the size the mapping was first made for
		char* larger = rpmalloc(100 * mib);
		if (larger != block)
			return test_fail("Cached huge mapping not reused for a larger request within its reserved range");
		memset(larger, 0x33, 100 * mib);
		char* wider = rprealloc(larger, 200 * mib);
		if (wider != block)
			return test_fail("Huge block not grown in place within its reserved range");
		for (size_t ibyte = 0; ibyte < (100 * mib); ibyte += 4093) {
			if (wider[ibyte] != 0x33)
				return test_fail("Data not preserved by huge block growth within its reserved range");
		}
		rpfree(wider);
		if (!test_huge_alloc_restored(baseline.huge_alloc))
			return test_fail("Huge allocation statistics not restored after freeing the block grown within its range");
	}
	rpmalloc_finalize();

	// The cache holds two mappings freed together (40MiB and 200MiB committed). The 500MiB block fits neither and
	// raises live plus cached bytes over the peak plus headroom by more than the least recently freed mapping holds,
	// so that one is unmapped
	rpmalloc_initialize(0);
	char* first = rpmalloc(40 * mib);
	char* second = rpmalloc(200 * mib);
	if (!first || !second)
		return test_fail("Huge allocation failed");
	memset(first, 0x33, 40 * mib);
	memset(second, 0x33, 200 * mib);
	rpfree(first);
	rpfree(second);
	rpmalloc_global_statistics(&before);
	char* third = rpmalloc(500 * mib);
	if (!third)
		return test_fail("Huge allocation failed");
	rpmalloc_global_statistics(&after);
	size_t third_mapped = reserved ? (2 * span_size) : (500 * mib);
	size_t first_mapped = reserved ? span_size : (40 * mib);
	if (before.mapped && (after.mapped > (before.mapped + third_mapped - first_mapped + test_huge_slack())))
		return test_fail("Cached huge mapping not evicted over the budget");
	rpfree(third);

	// Idle for an epoch, a collect unmaps the cached mappings
	rpmalloc_global_statistics(&before);
	thread_sleep(1100);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	if (before.mapped && ((after.mapped + (500 * mib)) > before.mapped))
		return test_fail("Idle cached huge mapping not unmapped by collect");

	// Idle for an epoch, the page refill path of small block allocations unmaps the cached mapping without a
	// collect or a huge block allocation. The small block pages are mapped up front and freed, so the refills
	// reuse them and the mapped size only changes by the unmapped huge mapping
	enum { SMALL_COUNT = 4096 };
	static void* small[SMALL_COUNT];
	for (int pass = 0; pass < 2; ++pass) {
		if (pass) {
			block = rpmalloc(100 * mib);
			if (!block)
				return test_fail("Huge allocation failed");
			rpfree(block);
			rpmalloc_global_statistics(&before);
			thread_sleep(1100);
		}
		for (size_t iblock = 0; iblock < SMALL_COUNT; ++iblock) {
			small[iblock] = rpmalloc(1000);
			if (!small[iblock])
				return test_fail("Small allocation failed");
		}
		if (pass)
			rpmalloc_global_statistics(&after);
		for (size_t iblock = 0; iblock < SMALL_COUNT; ++iblock)
			rpfree(small[iblock]);
	}
	if (before.mapped && ((after.mapped + (100 * mib)) > before.mapped))
		return test_fail("Idle cached huge mapping not unmapped by the page refill path");

	// A reused mapping decommits its tail beyond twice the request, a later calloc reusing it commits part of the
	// tail again, which must read as zero along with the cleared previously committed pages
	if (decommit) {
		char* dirty = rpmalloc(64 * mib);
		if (!dirty)
			return test_fail("Huge allocation failed");
		memset(dirty, 0x77, 64 * mib);
		rpfree(dirty);
		char* shrunk = rpmalloc(28 * mib);
		if (shrunk != dirty)
			return test_fail("Cached huge mapping not reused for a smaller request");
		rpfree(shrunk);
		zeroed = rpcalloc(1, 60 * mib);
		if ((void*)zeroed != (void*)dirty)
			return test_fail("Cached huge mapping not reused for calloc beyond its committed size");
		for (size_t ibyte = 0; ibyte < (60 * mib); ibyte += 509) {
			if (zeroed[ibyte])
				return test_fail("Reused huge mapping not zeroed by calloc beyond its committed size");
		}
		rpfree(zeroed);
	}

	// A block held live through epochs without any huge block allocation or free counts in the peak when freed,
	// and is cached (only the idle cached mappings are unmapped)
	char* held = rpmalloc(200 * mib);
	if (!held)
		return test_fail("Huge allocation failed");
	thread_sleep(2200);
	rpmalloc_global_statistics(&before);
	rpfree(held);
	rpmalloc_global_statistics(&after);
	if (before.mapped && ((after.mapped + (100 * mib)) < before.mapped))
		return test_fail("Huge block held through idle epochs not cached when freed");

	// Shrinking a huge block to less than half its size keeps the block in place with the requested usable size
	// and its data, and decommits the committed pages beyond twice the new size
	char* large = rpmalloc(120 * mib);
	if (!large)
		return test_fail("Huge allocation failed");
	memset(large, 0x44, 120 * mib);
	rpmalloc_global_statistics(&before);
	char* shrunk_large = rprealloc(large, 20 * mib);
	rpmalloc_global_statistics(&after);
	if (shrunk_large != large)
		return test_fail("Huge block not shrunk in place");
	usable_size = rpmalloc_usable_size(shrunk_large);
	if ((usable_size < (20 * mib)) || (usable_size > ((20 * mib) + test_huge_slack())))
		return test_fail("Huge block shrunk in place has bad usable size");
	for (size_t ibyte = 0; ibyte < (20 * mib); ibyte += 4093) {
		if (shrunk_large[ibyte] != 0x44)
			return test_fail("Data not preserved by in place huge block shrink");
	}
	if (decommit && before.huge_alloc && (after.huge_alloc > (before.huge_alloc - (60 * mib))))
		return test_fail("Huge block shrunk in place did not decommit its tail");
	rpfree(shrunk_large);
	if (!test_huge_alloc_restored(baseline.huge_alloc))
		return test_fail("Huge allocation statistics not restored after freeing the block shrunk in place");

	// Freed mappings beyond the cached limit (HUGE_CACHE_CACHED_LIMIT, 1GiB by default) are unmapped or trimmed
	// even when within the demand budget, so at most four of the 256MiB mappings stay cached. The blocks are not
	// touched, so they only reserve address space
	enum { LIMIT_COUNT = 5 };
	char* limit_block[LIMIT_COUNT];
	rpmalloc_global_statistics(&before);
	for (size_t iblock = 0; iblock < LIMIT_COUNT; ++iblock) {
		limit_block[iblock] = rpmalloc(256 * mib);
		if (!limit_block[iblock])
			return test_fail("Huge allocation failed");
	}
	rpmalloc_global_statistics(&after);
	size_t limit_mapped = (after.mapped - before.mapped) / LIMIT_COUNT;
	for (size_t iblock = 0; iblock < LIMIT_COUNT; ++iblock)
		rpfree(limit_block[iblock]);
	rpmalloc_global_statistics(&after);
	if (before.mapped && (after.mapped > (before.mapped + (4 * limit_mapped))))
		return test_fail("Cached huge mappings exceed the cached limit");
	if (!test_huge_alloc_restored(baseline.huge_alloc))
		return test_fail("Huge allocation statistics not restored after freeing the blocks beyond the cached limit");

	rpmalloc_finalize();

#if !defined(_WIN32)
	// When committing a reused mapping up to the request fails, the allocation maps a fresh mapping instead of
	// failing. Skipped when the interface is not in use (the allocator was initialized by another allocation)
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_commit_fail_map;
	iface.memory_unmap = test_commit_fail_unmap;
	iface.memory_commit = test_commit_fail_commit;
	iface.memory_decommit = test_commit_fail_decommit;
	test_commit_fail_next = 0;
	test_commit_fail_maps = 0;
	rpmalloc_initialize_config(&iface, 0);
	block = rpmalloc(48 * mib);
	if (!block)
		return test_fail("Huge allocation failed");
	if (test_commit_fail_maps && decommit) {
		rpfree(block);
		reuse = rpmalloc(20 * mib);
		if (reuse != block)
			return test_fail("Cached huge mapping not reused for a smaller request");
		rpfree(reuse);
		size_t maps_before = test_commit_fail_maps;
		test_commit_fail_next = 1;
		char* fallback = rpmalloc(44 * mib);
		if (!fallback)
			return test_fail("Huge allocation failed when committing a reused mapping failed");
		if (test_commit_fail_next || (test_commit_fail_maps != (maps_before + 1)))
			return test_fail("Failed commit of a reused mapping not replaced by a fresh mapping");
		memset(fallback, 0x55, 44 * mib);

		// When decommitting the tail of a reused mapping fails, the block keeps and accounts all its committed
		// pages (the fallback block stays live, leaving the freed mapping the only one in the cache)
		char* wide = rpmalloc(96 * mib);
		if (!wide)
			return test_fail("Huge allocation failed");
		rpfree(wide);
		rpmalloc_global_statistics(&before);
		test_decommit_fail_next = 1;
		char* narrow = rpmalloc(40 * mib);
		rpmalloc_global_statistics(&after);
		if (narrow != wide)
			return test_fail("Cached huge mapping not reused for a smaller request");
		if (test_decommit_fail_next)
			return test_fail("Tail of a reused huge mapping not decommitted");
		usable_size = rpmalloc_usable_size(narrow);
		if ((usable_size < (40 * mib)) || (usable_size > ((40 * mib) + test_huge_slack())))
			return test_fail("Reused huge mapping with a failed decommit has bad usable size");
		if (before.huge_alloc && (after.huge_alloc < (before.huge_alloc + (96 * mib))))
			return test_fail("Reused huge mapping with a failed decommit not accounted with all its pages");
		memset(narrow, 0x66, 40 * mib);
		rpfree(narrow);
		rpfree(fallback);
	} else {
		rpfree(block);
		printf("Huge cache commit failure test skipped\n");
	}
	rpmalloc_finalize();

	// Over the budget, the least recently freed cached mapping is unmapped when it holds no more than the excess,
	// and the next one holding more is trimmed by the rest of the excess and stays cached. When decommitting its tail
	// fails it is unmapped instead
	for (int pass = 0; pass < 2; ++pass) {
		test_commit_fail_maps = 0;
		rpmalloc_initialize_config(&iface, 0);
		first = rpmalloc(40 * mib);
		second = rpmalloc(200 * mib);
		if (!first || !second)
			return test_fail("Huge allocation failed");
		if (!test_commit_fail_maps || !decommit) {
			rpfree(first);
			rpfree(second);
			printf("Huge cache trim test skipped\n");
			rpmalloc_finalize();
			break;
		}
		memset(first, 0x33, 40 * mib);
		memset(second, 0x33, 200 * mib);
		rpfree(first);
		rpfree(second);
		size_t unmaps_before = test_commit_fail_unmaps;
		size_t decommitted_before = test_commit_fail_decommitted;
		test_decommit_fail_next = pass;
		// The test interface keeps the alignment padding, a 500MiB request is larger than either mapped range
		third = rpmalloc(500 * mib);
		if (!third)
			return test_fail("Huge allocation failed");
		size_t unmaps = test_commit_fail_unmaps - unmaps_before;
		if (!pass) {
			if (unmaps != 1)
				return test_fail("Least recently freed cached huge mapping not unmapped over the budget");
			if (test_commit_fail_decommitted == decommitted_before)
				return test_fail("Cached huge mapping holding more than the excess not trimmed");
			char* trimmed = rpmalloc(100 * mib);
			if (trimmed != second)
				return test_fail("Trimmed huge mapping not cached");
			rpfree(trimmed);
		} else if ((unmaps != 2) || test_decommit_fail_next) {
			return test_fail("Cached huge mapping not unmapped when trimming it failed");
		}
		rpfree(third);
		rpmalloc_finalize();
	}

	// A request below two fifths of the committed size of a cached mapping maps a fresh mapping, and takes the bytes
	// it commits out of the cache by trimming the cached mapping
	test_commit_fail_maps = 0;
	rpmalloc_initialize_config(&iface, 0);
	first = rpmalloc(100 * mib);
	if (!first)
		return test_fail("Huge allocation failed");
	if (test_commit_fail_maps) {
		memset(first, 0x33, 100 * mib);
		rpfree(first);
		size_t maps_before = test_commit_fail_maps;
		size_t unmaps_before = test_commit_fail_unmaps;
		size_t decommitted_before = test_commit_fail_decommitted;
		second = rpmalloc(20 * mib);
		if (!second)
			return test_fail("Huge allocation failed");
		if ((second == first) || (test_commit_fail_maps != (maps_before + 1)))
			return test_fail("Cached huge mapping reused for a request below two fifths of its size");
		if (decommit && ((test_commit_fail_unmaps != unmaps_before) ||
		                 ((test_commit_fail_decommitted - decommitted_before) < (20 * mib))))
			return test_fail("Cached huge mapping too large for a request missing the cache not trimmed by it");
		rpfree(second);
	} else {
		rpfree(first);
		printf("Huge cache miss trim test skipped\n");
	}
	rpmalloc_finalize();
#endif

	// A mapping that cannot decommit is reused only for requests of at least half its committed size and keeps all
	// its committed pages. Skipped when the allocator was initialized by another allocation without the config
	rpmalloc_config_t config = {0};
	config.disable_decommit = 1;
	rpmalloc_initialize_config(0, &config);
	if (rpmalloc_config()->disable_decommit) {
		block = rpmalloc(48 * mib);
		if (!block)
			return test_fail("Huge allocation failed");
		rpfree(block);
		reuse = rpmalloc(16 * mib);
		if (!reuse)
			return test_fail("Huge allocation failed");
		if (reuse == block)
			return test_fail("Huge mapping that cannot decommit reused for a request below half its size");
		rpfree(reuse);
		rpmalloc_global_statistics(&before);
		char* half = rpmalloc(30 * mib);
		rpmalloc_global_statistics(&after);
		if (half != block)
			return test_fail("Huge mapping that cannot decommit not reused for a request of half its size");
		usable_size = rpmalloc_usable_size(half);
		if ((usable_size < (30 * mib)) || (usable_size > ((30 * mib) + test_huge_slack())))
			return test_fail("Reused huge mapping that cannot decommit has bad usable size");
		if (after.huge_alloc && (after.huge_alloc < (before.huge_alloc + (48 * mib))))
			return test_fail("Reused huge mapping that cannot decommit not accounted with all its pages");
		memset(half, 0x77, 30 * mib);
		rpfree(half);
	} else {
		printf("Huge cache decommit disabled test skipped\n");
	}
	rpmalloc_finalize();

	printf("Huge cache tests passed\n");
	return 0;
}

enum { COLLECT_BLOCKS = 48 * 16 };

static void
collect_free_thread(void* arg) {
	void** block = arg;
	rpmalloc_thread_initialize();
	for (unsigned int i = 0; i < COLLECT_BLOCKS; ++i)
		rpfree(block[i]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
test_collect_crossthread(void) {
	// Blocks another thread frees into full pages wait in a list of the owning heap. rpmalloc_thread_collect
	// collects them, so the pages they empty are free and decommitted even though the owner does not
	// allocate that page type again. Blocks served from the recommitted pages are still zeroed by rpcalloc.
	rpmalloc_initialize(0);
	const size_t size = 4000;  // 4KiB size class, 15 blocks per 64KiB small page, about 50 pages
	static void* block[COLLECT_BLOCKS];
	for (unsigned int i = 0; i < COLLECT_BLOCKS; ++i) {
		block[i] = rpmalloc(size);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, size);
	}

	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics(&before);
	thread_arg targ;
	targ.fn = collect_free_thread;
	targ.arg = block;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Free thread failed");
	rpmalloc_thread_collect();
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&after);
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && (config->page_size <= (64 * 1024));
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Pages emptied by another thread not decommitted after thread collect");

	for (unsigned int i = 0; i < COLLECT_BLOCKS; ++i) {
		unsigned char* ptr = rpcalloc(1, size);
		if (!ptr)
			return test_fail("Allocation failed");
		for (size_t ibyte = 0; ibyte < size; ++ibyte) {
			if (ptr[ibyte] != 0)
				return test_fail("Zeroed allocation not zeroed after collect");
		}
		block[i] = ptr;
	}
	for (unsigned int i = 0; i < COLLECT_BLOCKS; ++i)
		rpfree(block[i]);

	rpmalloc_finalize();
	printf("Cross thread collect tests passed\n");
	return 0;
}

static int
test_page_commit_parts(void) {
	// A page of a span committing on demand commits its memory in parts as its blocks are initialized, so the first
	// block of a 16MiB large page does not commit the whole page. The parts initialized later read as zero, and
	// freeing the blocks and collecting decommits the parts committed
#if !RPMALLOC_TEST_OVERRIDE
	test_initialize_unmapped();
#else
	rpmalloc_initialize(0);
#endif
	const size_t mib = 1024 * 1024;
	const size_t size = 1200 * 1024;  // Large page type, 16MiB pages committed in 1MiB parts
	enum { PARTS_BLOCKS = 13 };
	static void* block[PARTS_BLOCKS];
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && !config->enable_huge_pages && (config->page_size < (1024 * 1024));

	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics(&before);
	block[0] = rpmalloc(size);
	if (!block[0])
		return test_fail("Allocation failed");
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && ((after.committed - before.committed) >= (8 * mib)))
		return test_fail("First block of a large page committed the whole page");
	if (can_decommit && before.mapped && ((after.committed - before.committed) < size))
		return test_fail("First block of a large page not committed");
	memset(block[0], 0x5a, size);

	for (unsigned int i = 1; i < PARTS_BLOCKS; ++i) {
		unsigned char* ptr = rpcalloc(1, size);
		if (!ptr)
			return test_fail("Allocation failed");
		for (size_t ibyte = 0; ibyte < size; ++ibyte) {
			if (ptr[ibyte] != 0)
				return test_fail("Zeroed allocation from a part committed later not zeroed");
		}
		memset(ptr, 0x5a, size);
		block[i] = ptr;
	}
	rpmalloc_global_statistics(&before);
	for (unsigned int i = 0; i < PARTS_BLOCKS; ++i)
		rpfree(block[i]);
	rpmalloc_thread_collect_unused();
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && ((after.decommitted - before.decommitted) < (PARTS_BLOCKS * size)))
		return test_fail("Committed parts of a free large page not decommitted after thread collect");
	// A page holding one block decommits only the parts the block committed
	block[0] = rpmalloc(size);
	if (!block[0])
		return test_fail("Allocation failed");
	rpfree(block[0]);
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect_unused();
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && ((after.decommitted - before.decommitted) >= (8 * mib)))
		return test_fail("Page holding one block decommitted more than the parts it committed");
	rpmalloc_finalize();

	// When committing the next part of a page fails the allocation fails, and the next allocation commits it. Skipped
	// when the interface is not in use (the allocator was initialized by another allocation)
	rpmalloc_interface_t iface = {0};
	iface.memory_map = test_commit_fail_map;
	iface.memory_unmap = test_commit_fail_unmap;
	iface.memory_commit = test_commit_fail_commit;
	iface.memory_decommit = test_commit_fail_decommit;
	test_commit_fail_next = 0;
	test_commit_fail_maps = 0;
	rpmalloc_initialize_config(&iface, 0);
	block[0] = rpmalloc(size);
	if (!block[0])
		return test_fail("Allocation failed");
	if (test_commit_fail_maps && !rpmalloc_config()->disable_decommit) {
		// The first block committed the first two 1MiB parts, the second block ends in the third part
		test_commit_fail_next = 1;
		block[1] = rpmalloc(size);
		if (block[1] || test_commit_fail_next)
			return test_fail("Allocation did not fail when committing the next part of the page failed");
		block[1] = rpmalloc(size);
		if (!block[1])
			return test_fail("Allocation failed after a failed commit of the next part of the page");
		// Each commit at least doubles the committed memory of the page, the second block committed 4MiB, so filling
		// the page up commits 8MiB and 16MiB. The blocks beyond the page take the next page
		unsigned int page_blocks = (unsigned int)((16 * mib) / rpmalloc_usable_size(block[0]));
		if (page_blocks > PARTS_BLOCKS)
			page_blocks = PARTS_BLOCKS;
		test_commit_calls = 0;
		for (unsigned int i = 2; i < PARTS_BLOCKS; ++i) {
			if ((i == page_blocks) && (test_commit_calls > 2))
				return test_fail("Page filled up committed its memory in more calls than doubling it takes");
			block[i] = rpmalloc(size);
			if (!block[i])
				return test_fail("Allocation failed");
		}
		if ((page_blocks == PARTS_BLOCKS) && (test_commit_calls > 2))
			return test_fail("Page filled up committed its memory in more calls than doubling it takes");
		for (unsigned int i = 0; i < PARTS_BLOCKS; ++i)
			memset(block[i], 0x5a, size);
		for (unsigned int i = 0; i < PARTS_BLOCKS; ++i)
			rpfree(block[i]);

		// A collect from the commit of the first part of a page, as by a map fail callback, leaves the page to the
		// allocation committing it, which hands out its first block once
		rpmalloc_thread_collect_unused();
		test_commit_collect_next = 1;
		block[0] = rpmalloc(size);
		block[1] = rpmalloc(size);
		if (!block[0] || !block[1] || test_commit_collect_next)
			return test_fail("Allocation failed");
		if (block[0] == block[1])
			return test_fail("Block handed out twice after a collect from the commit of its page");
		memset(block[0], 0x5a, size);
		memset(block[1], 0x5a, size);
		rpfree(block[1]);
	} else {
		printf("Page commit part failure test skipped\n");
	}
	rpfree(block[0]);
	rpmalloc_finalize();

	printf("Page commit part tests passed\n");
	return 0;
}

enum { UNUSED_SIZE = 200 * 1024, UNUSED_BLOCKS = 10 };

static void
collect_unused_free_thread(void* arg) {
	void** block = arg;
	rpmalloc_thread_initialize();
	for (unsigned int i = 0; i < UNUSED_BLOCKS; i += 2)
		rpfree(block[i]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
test_collect_unused(void) {
	// rpmalloc_thread_collect_unused retires the pages holding no used block and decommits them: the last available
	// page of a size class, which the heap keeps, and a page whose used blocks are in its thread free list and local
	// free list together. The free medium-large pages are all decommitted
#if !RPMALLOC_TEST_OVERRIDE
	test_initialize_unmapped();
#else
	rpmalloc_initialize(0);
#endif
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && !config->enable_huge_pages && (config->page_size < (1024 * 1024));
	static void* block[UNUSED_BLOCKS];

	// The last available page of the size class, kept when its only block is freed
	block[0] = rpmalloc(UNUSED_SIZE);
	if (!block[0])
		return test_fail("Allocation failed");
	memset(block[0], 0xcd, UNUSED_SIZE);
	rpfree(block[0]);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect_unused();
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Last available page of a size class not decommitted after thread collect");

	// A page whose free blocks the heap keeps for its next allocations: two blocks freed to the page, the next
	// allocation takes one and hands the other to the heap list, then the others are freed
	block[0] = rpmalloc(UNUSED_SIZE);
	block[1] = rpmalloc(UNUSED_SIZE);
	block[2] = rpmalloc(UNUSED_SIZE);
	if (!block[0] || !block[1] || !block[2])
		return test_fail("Allocation failed");
	rpfree(block[0]);
	rpfree(block[1]);
	block[3] = rpmalloc(UNUSED_SIZE);
	if (!block[3])
		return test_fail("Allocation failed");
	rpfree(block[2]);
	rpfree(block[3]);
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect_unused();
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Page of the free blocks the heap keeps not decommitted after thread collect");

	// Half the blocks of a page freed by another thread and the others by the owner, the page stays available
	for (unsigned int i = 0; i < UNUSED_BLOCKS; ++i) {
		block[i] = rpmalloc(UNUSED_SIZE);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, UNUSED_SIZE);
	}
	thread_arg targ;
	targ.fn = collect_unused_free_thread;
	targ.arg = block;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Free thread failed");
	for (unsigned int i = 1; i < UNUSED_BLOCKS; i += 2)
		rpfree(block[i]);
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_collect_unused();
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Page emptied by thread free and local free not decommitted after thread collect");

	rpmalloc_global_statistics(&before);
	for (unsigned int i = 0; i < UNUSED_BLOCKS; ++i) {
		unsigned char* ptr = rpcalloc(1, UNUSED_SIZE);
		if (!ptr)
			return test_fail("Allocation failed");
		for (size_t ibyte = 0; ibyte < UNUSED_SIZE; ++ibyte) {
			if (ptr[ibyte] != 0)
				return test_fail("Zeroed allocation not zeroed after collect");
		}
		block[i] = ptr;
	}
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && ((after.committed - before.committed) < (UNUSED_BLOCKS * UNUSED_SIZE)))
		return test_fail("Blocks of decommitted pages reused without committing them again");
	for (unsigned int i = 0; i < UNUSED_BLOCKS; ++i)
		rpfree(block[i]);

	rpmalloc_finalize();
	printf("Collect unused tests passed\n");
	return 0;
}

//! Sort block pointers and check none is handed out twice
static int
test_blocks_unique(void** block, size_t count) {
	for (size_t i = 1; i < count; ++i) {
		void* value = block[i];
		size_t j = i;
		while ((j > 0) && ((uintptr_t)block[j - 1] > (uintptr_t)value)) {
			block[j] = block[j - 1];
			--j;
		}
		block[j] = value;
	}
	for (size_t i = 1; i < count; ++i) {
		if (block[i] == block[i - 1])
			return 0;
	}
	return 1;
}

enum { COLLECT_RACE_SIZE = 3000, COLLECT_RACE_BLOCKS = 21 * 16, COLLECT_RACE_ROUNDS = 64 };

typedef struct collect_race_t {
	void* block[COLLECT_RACE_BLOCKS];
	atomic_uint round;
	atomic_uint done;
} collect_race_t;

static collect_race_t collect_race;

static void
collect_race_free_thread(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_initialize();
	unsigned int rounds = test_scale(COLLECT_RACE_ROUNDS);
	for (unsigned int round = 1; round <= rounds; ++round) {
		while (atomic_load_explicit(&collect_race.round, memory_order_acquire) != round)
			thread_yield();
		// Every other block, the owner frees the rest, so pages empty from a free by either thread
		for (unsigned int i = 0; i < COLLECT_RACE_BLOCKS; i += 2)
			rpfree(collect_race.block[i]);
		atomic_store_explicit(&collect_race.done, round, memory_order_release);
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
test_collect_race(void) {
	// The owner collects while another thread frees blocks into its available pages. A free emptying a page the
	// collect claims the thread free list of queues the page to the pending list, which retires it, and the collect
	// leaves the page, so no page is retired twice and no block handed out twice
	rpmalloc_initialize(0);
	static void* check[2 * COLLECT_RACE_BLOCKS];
	atomic_store_explicit(&collect_race.round, 0, memory_order_relaxed);
	atomic_store_explicit(&collect_race.done, 0, memory_order_relaxed);
	thread_arg targ;
	targ.fn = collect_race_free_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Unable to create thread");
	unsigned int rounds = test_scale(COLLECT_RACE_ROUNDS);
	for (unsigned int round = 1; round <= rounds; ++round) {
		for (unsigned int i = 0; i < COLLECT_RACE_BLOCKS; ++i) {
			collect_race.block[i] = rpmalloc(COLLECT_RACE_SIZE);
			if (!collect_race.block[i])
				return test_fail("Allocation failed");
		}
		atomic_store_explicit(&collect_race.round, round, memory_order_release);
		for (unsigned int i = 1; i < COLLECT_RACE_BLOCKS; i += 2) {
			rpfree(collect_race.block[i]);
			if (!((i + 1) % 8))
				rpmalloc_thread_collect_unused();
		}
		while (atomic_load_explicit(&collect_race.done, memory_order_acquire) != round) {
			rpmalloc_thread_collect_unused();
			thread_yield();
		}
		rpmalloc_thread_collect_unused();
		for (unsigned int i = 0; i < 2 * COLLECT_RACE_BLOCKS; ++i) {
			check[i] = rpmalloc(COLLECT_RACE_SIZE);
			if (!check[i])
				return test_fail("Allocation failed");
		}
		if (!test_blocks_unique(check, 2 * COLLECT_RACE_BLOCKS))
			return test_fail("Block handed out twice after collecting alongside thread frees");
		for (unsigned int i = 0; i < 2 * COLLECT_RACE_BLOCKS; ++i)
			*(unsigned int*)check[i] = i;
		for (unsigned int i = 0; i < 2 * COLLECT_RACE_BLOCKS; ++i) {
			if (*(unsigned int*)check[i] != i)
				return test_fail("Blocks overlap after collecting alongside thread frees");
		}
		for (unsigned int i = 0; i < 2 * COLLECT_RACE_BLOCKS; ++i)
			rpfree(check[i]);
	}
	if (thread_join(thread) != 0)
		return test_fail("Free thread failed");
	rpmalloc_finalize();
	printf("Collect race tests passed\n");
	return 0;
}

enum { IDLE_SIZE = 200 * 1024, IDLE_BLOCKS = 40 };

typedef struct idle_test_t {
	void* block[IDLE_BLOCKS];
	//! Steps of the test, the idle thread waits for the main thread to set the next one
	atomic_uint step;
	atomic_uint ready;
	//! Set to end the idle period with rpmalloc_thread_idle_end rather than exit the thread with the heap idle
	int end_idle;
	int failed;
} idle_test_t;

static idle_test_t idle_test;

static void
idle_wait_step(unsigned int step) {
	while (atomic_load_explicit(&idle_test.step, memory_order_acquire) < step)
		thread_sleep(1);
}

static void
idle_test_thread(void* arg) {
	(void)sizeof(arg);
	for (unsigned int i = 0; i < IDLE_BLOCKS; ++i) {
		idle_test.block[i] = rpmalloc(IDLE_SIZE);
		if (!idle_test.block[i])
			idle_test.failed = 1;
		else
			memset(idle_test.block[i], 0xcd, IDLE_SIZE);
	}
	rpmalloc_thread_idle_begin();
	atomic_store_explicit(&idle_test.ready, 1, memory_order_release);
	idle_wait_step(1);
	if (idle_test.end_idle) {
		rpmalloc_thread_idle_end();
		// The heap is used again after it was reaped
		for (unsigned int i = 0; i < IDLE_BLOCKS; ++i) {
			unsigned char* ptr = rpcalloc(1, IDLE_SIZE);
			if (!ptr) {
				idle_test.failed = 1;
				continue;
			}
			for (size_t ibyte = 0; ibyte < IDLE_SIZE; ++ibyte) {
				if (ptr[ibyte] != 0)
					idle_test.failed = 1;
			}
			idle_test.block[i] = ptr;
		}
		for (unsigned int i = 0; i < IDLE_BLOCKS; ++i)
			rpfree(idle_test.block[i]);
	}
	thread_exit(0);
}

enum { IDLE_STRESS_THREADS = 4, IDLE_STRESS_LOOPS = 2000, IDLE_STRESS_SLOTS = 64 };

static atomic_uint idle_stress_done;
static atomic_uintptr_t idle_stress_slot[IDLE_STRESS_SLOTS];

static void
idle_stress_thread(void* arg) {
	uint32_t seed = (uint32_t)(uintptr_t)arg;
	void* local[32] = {0};
	unsigned int loops = test_scale(IDLE_STRESS_LOOPS);
	for (unsigned int loop = 0; loop < loops; ++loop) {
		for (unsigned int i = 0; i < 32; ++i) {
			seed = seed * 1103515245u + 12345u;
			size_t size = 16 + (seed >> 8) % ((seed & 1) ? 1024 : (300 * 1024));
			if (local[i])
				rpfree(local[i]);
			local[i] = rpmalloc(size);
			if (local[i])
				memset(local[i], 0x3c, size < 256 ? size : 256);
		}
		// Hand blocks to the other threads, which free them, also while their heaps are idle
		seed = seed * 1103515245u + 12345u;
		unsigned int slot = (seed >> 8) % IDLE_STRESS_SLOTS;
		void* prev =
		    (void*)atomic_exchange_explicit(&idle_stress_slot[slot], (uintptr_t)local[seed & 31], memory_order_acq_rel);
		local[seed & 31] = 0;
		rpmalloc_thread_idle_begin();
		if (prev)
			rpfree(prev);
		if (seed & 0x100) {
			// An allocation while idle takes the heap back
			void* ptr = rpmalloc(64);
			rpfree(ptr);
		}
		if (seed & 0x200)
			thread_yield();
		rpmalloc_thread_idle_end();
	}
	for (unsigned int i = 0; i < 32; ++i)
		rpfree(local[i]);
	atomic_fetch_add_explicit(&idle_stress_done, 1, memory_order_release);
	thread_exit(0);
}

static int
test_thread_idle(void) {
	// A thread leaving its heap idle takes the same heap back at rpmalloc_thread_idle_end or its next allocation,
	// another thread reaps the heap meanwhile, and a thread exiting with its heap idle releases it
	rpmalloc_initialize(0);
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && !config->enable_huge_pages && (config->page_size < (1024 * 1024));
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;

	void* block = rpmalloc(64);
	rpmalloc_global_statistics(&before);
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* heap = rpmalloc_get_heap_for_ptr(block);
#endif
	rpmalloc_thread_idle_begin();
	rpmalloc_thread_idle_begin();
	if (!rpmalloc_is_thread_initialized())
		return test_fail("Thread with its heap idle not initialized");
	rpmalloc_thread_idle_end();
	rpmalloc_thread_idle_end();
	void* again = rpmalloc(64);
	rpmalloc_thread_idle_begin();
	// A free while idle takes the cross-thread path, an allocation takes the heap back
	rpfree(block);
	void* idle = rpmalloc(64);
	rpmalloc_thread_idle_end();
	rpmalloc_global_statistics(&after);
	if (!again || !idle)
		return test_fail("Allocation failed");
#if RPMALLOC_FIRST_CLASS_HEAPS
	if ((rpmalloc_get_heap_for_ptr(again) != heap) || (rpmalloc_get_heap_for_ptr(idle) != heap))
		return test_fail("Thread did not take back the heap it left idle");
#endif
	if (after.heap_count != before.heap_count)
		return test_fail("Thread taking back its idle heap allocated another heap");
	rpfree(again);
	rpfree(idle);

	// A heap left idle and reaped by another thread, and a thread exiting with its heap idle
	for (int pass = 0; pass < 2; ++pass) {
		memset(&idle_test, 0, sizeof(idle_test));
		idle_test.end_idle = !pass;
		rpmalloc_global_statistics(&before);
		size_t heap_count = before.heap_count;
		thread_arg targ;
		targ.fn = idle_test_thread;
		targ.arg = 0;
		uintptr_t thread = thread_run(&targ);
		if (!thread)
			return test_fail("Unable to create thread");
		while (!atomic_load_explicit(&idle_test.ready, memory_order_acquire))
			thread_sleep(1);
		if (idle_test.failed)
			return test_fail("Allocation failed");
		if (!pass) {
			// Freed by this thread, the pages of the idle heap are left without used blocks
			for (unsigned int i = 0; i < IDLE_BLOCKS; ++i)
				rpfree(idle_test.block[i]);
			if (rpmalloc_reap_idle_heaps(60 * 1000, 0) != 0)
				return test_fail("Heap idle for less than the minimum idle time reaped");
			rpmalloc_global_statistics(&before);
			if (rpmalloc_reap_idle_heaps(0, 0) != 1)
				return test_fail("Idle heap not reaped");
			rpmalloc_global_statistics(&after);
			if (can_decommit && before.mapped && ((after.decommitted - before.decommitted) < (IDLE_BLOCKS * IDLE_SIZE)))
				return test_fail("Pages of a reaped idle heap not decommitted");
			if (rpmalloc_reap_idle_heaps(0, 0) != 0)
				return test_fail("Idle heap reaped again without being used");
		}
		atomic_store_explicit(&idle_test.step, 1, memory_order_release);
		if (thread_join(thread) != 0)
			return test_fail("Idle thread failed");
		if (idle_test.failed)
			return test_fail("Allocation failed after the idle heap was reaped");
		if (pass) {
			for (unsigned int i = 0; i < IDLE_BLOCKS; ++i)
				rpfree(idle_test.block[i]);
		}
		rpmalloc_global_statistics(&after);
		if (after.heap_count != heap_count)
			return test_fail("Heap of a thread exiting with its heap idle not released");
		if (rpmalloc_reap_idle_heaps(0, 0) != 0)
			return test_fail("Heap of an exited thread left idle");
	}

	// Threads leaving their heaps idle, freeing blocks of the others and allocating while idle, while this thread
	// reaps the idle heaps in steps
	atomic_store_explicit(&idle_stress_done, 0, memory_order_relaxed);
	uintptr_t thread[IDLE_STRESS_THREADS];
	thread_arg targ[IDLE_STRESS_THREADS];
	for (unsigned int ithread = 0; ithread < IDLE_STRESS_THREADS; ++ithread) {
		targ[ithread].fn = idle_stress_thread;
		targ[ithread].arg = (void*)(uintptr_t)(ithread * 7919 + 1);
		thread[ithread] = thread_run(&targ[ithread]);
		if (!thread[ithread])
			return test_fail("Unable to create thread");
	}
	while (atomic_load_explicit(&idle_stress_done, memory_order_acquire) < IDLE_STRESS_THREADS) {
		rpmalloc_reap_idle_heaps(0, 2);
		thread_yield();
	}
	for (unsigned int ithread = 0; ithread < IDLE_STRESS_THREADS; ++ithread) {
		if (thread_join(thread[ithread]) != 0)
			return test_fail("Idle stress thread failed");
	}
	for (unsigned int slot = 0; slot < IDLE_STRESS_SLOTS; ++slot)
		rpfree((void*)atomic_exchange_explicit(&idle_stress_slot[slot], 0, memory_order_relaxed));

	rpmalloc_finalize();
	printf("Thread idle tests passed\n");
	return 0;
}

static void
idle_rules_thread(void* arg) {
	(void)sizeof(arg);
	for (unsigned int i = 0; i < IDLE_BLOCKS; ++i)
		idle_test.block[i] = rpmalloc(IDLE_SIZE);
	rpmalloc_thread_idle_begin();
	rpmalloc_thread_idle_end();
	if (!rpmalloc_is_thread_initialized())
		idle_test.failed = 1;
	atomic_store_explicit(&idle_test.ready, 1, memory_order_release);
	idle_wait_step(1);
	// Full pages, a page the main thread empties is queued to the heap and retired by the next reap
	for (unsigned int i = 0; i < IDLE_BLOCKS; ++i)
		idle_test.block[i] = rpmalloc(IDLE_SIZE);
	rpmalloc_thread_idle_begin();
	atomic_store_explicit(&idle_test.ready, 2, memory_order_release);
	// Woken without work each time, the heap keeps its idle time
	for (unsigned int step = 2; step <= 3; ++step) {
		idle_wait_step(step);
		rpmalloc_thread_idle_end();
		rpmalloc_thread_idle_begin();
		atomic_store_explicit(&idle_test.ready, step + 1, memory_order_release);
	}
	idle_wait_step(4);
	rpmalloc_thread_idle_end();
	thread_exit(0);
}

static atomic_uint idle_many_ready;
static atomic_uint idle_many_go;

static void
idle_many_thread(void* arg) {
	(void)sizeof(arg);
	void* block[8];
	for (unsigned int i = 0; i < 8; ++i)
		block[i] = rpmalloc(IDLE_SIZE);
	for (unsigned int i = 0; i < 8; ++i)
		rpfree(block[i]);
	rpmalloc_thread_idle_begin();
	atomic_fetch_add_explicit(&idle_many_ready, 1, memory_order_release);
	while (!atomic_load_explicit(&idle_many_go, memory_order_acquire))
		thread_sleep(1);
	rpmalloc_thread_idle_end();
	thread_exit(0);
}

static void* idle_flush_block[2];
static atomic_uint idle_flush_state;

static void
idle_flush_thread(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_initialize();
	atomic_store_explicit(&idle_flush_state, 1, memory_order_release);
	while (atomic_load_explicit(&idle_flush_state, memory_order_acquire) != 2)
		thread_sleep(1);
	// The second free into the same page is held in the thread free chain until a flush point
	rpfree(idle_flush_block[0]);
	rpfree(idle_flush_block[1]);
	rpmalloc_thread_idle_begin();
	atomic_store_explicit(&idle_flush_state, 3, memory_order_release);
	while (atomic_load_explicit(&idle_flush_state, memory_order_acquire) != 4)
		thread_sleep(1);
	rpmalloc_thread_idle_end();
	thread_exit(0);
}

static size_t
idle_alloc_current(void) {
	rpmalloc_thread_statistics_t stats;
	rpmalloc_thread_statistics(&stats);
	size_t sum = 0;
	for (unsigned int i = 0; i < sizeof(stats.size_use) / sizeof(stats.size_use[0]); ++i)
		sum += stats.size_use[i].alloc_current;
	return sum;
}

static atomic_uint idle_exit_stop;

static void
idle_exit_worker(void* arg) {
	uint32_t seed = (uint32_t)(uintptr_t)arg;
	void* local[16] = {0};
	for (unsigned int loop = 0; loop < 200; ++loop) {
		for (unsigned int i = 0; i < 16; ++i) {
			seed = seed * 1103515245u + 12345u;
			rpfree(local[i]);
			local[i] = rpmalloc(16 + (seed >> 8) % ((seed & 1) ? 2048 : (256 * 1024)));
		}
		rpmalloc_thread_idle_begin();
		thread_yield();
		rpmalloc_thread_idle_end();
	}
	for (unsigned int i = 0; i < 16; ++i)
		rpfree(local[i]);
	// Exits with the heap idle, the thread exit takes it back while the reaper may hold it
	rpmalloc_thread_idle_begin();
	thread_exit(0);
}

static void
idle_exit_reaper(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_initialize();
	while (!atomic_load_explicit(&idle_exit_stop, memory_order_acquire)) {
		rpmalloc_reap_idle_heaps(0, 0);
		thread_yield();
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}

#if RPMALLOC_FIRST_CLASS_HEAPS
static atomic_uint idle_first_class_state;
static int idle_first_class_failed;

static void
idle_first_class_thread(void* arg) {
	(void)sizeof(arg);
	void* block = rpmalloc(64);
	rpfree(block);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	rpmalloc_thread_idle_begin();
	// Taking a first class heap while idle releases the idle heap
	rpmalloc_heap_thread_set_current(heap);
	rpmalloc_global_statistics(&after);
	if (before.mapped && (after.heap_count != before.heap_count - 1))
		idle_first_class_failed = 1;
	// A first class heap is never left idle
	block = rpmalloc(IDLE_SIZE);
	rpfree(block);
	rpmalloc_thread_idle_begin();
	atomic_store_explicit(&idle_first_class_state, 1, memory_order_release);
	while (atomic_load_explicit(&idle_first_class_state, memory_order_acquire) != 2)
		thread_sleep(1);
	rpmalloc_thread_idle_end();
	// Releases the first class heap, the current heap of the thread
	rpmalloc_heap_thread_set_current(0);
	thread_exit(0);
}
#endif

static int
test_thread_idle_reap(void) {
	// The calling thread heap is collected as by rpmalloc_thread_collect and not counted. rpmalloc_thread_idle_end
	// takes the heap back from the reaps. An idle heap is reaped once idle for the min idle time and used since its
	// last reap, not again within the min idle time, nor after a check finding nothing to reap, and a thread woken
	// without work keeps its idle time. Reaps are limited to max_heaps per call, a thread exiting while its idle
	// heap is reaped releases it, and a first class heap is never left idle
	rpmalloc_initialize(0);
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && (config->page_size <= (64 * 1024));
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;

	// Pages of this thread emptied by another thread freeing into them
	static void* block[COLLECT_BLOCKS];
	for (unsigned int i = 0; i < COLLECT_BLOCKS; ++i) {
		block[i] = rpmalloc(4000);
		if (!block[i])
			return test_fail("Allocation failed");
	}
	thread_arg targ;
	targ.fn = collect_free_thread;
	targ.arg = block;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Free thread failed");
	rpmalloc_global_statistics(&before);
	if (rpmalloc_reap_idle_heaps(0, 0) != 0)
		return test_fail("Calling thread heap counted as reaped");
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Calling thread heap not collected by the reap");

	// Real time, a call right after another must run within the min idle time
	const unsigned int min_ms = 300;
	memset(&idle_test, 0, sizeof(idle_test));
	targ.fn = idle_rules_thread;
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail("Unable to create thread");
	size_t reaped[8] = {0};
	while (atomic_load_explicit(&idle_test.ready, memory_order_acquire) < 1)
		thread_sleep(1);
	for (unsigned int i = 0; i < IDLE_BLOCKS; ++i)
		rpfree(idle_test.block[i]);
	reaped[1] = rpmalloc_reap_idle_heaps(0, 0);
	atomic_store_explicit(&idle_test.step, 1, memory_order_release);
	while (atomic_load_explicit(&idle_test.ready, memory_order_acquire) < 2)
		thread_sleep(1);
	thread_sleep((int)min_ms + 150);
	for (unsigned int i = 4; i < IDLE_BLOCKS; ++i)
		rpfree(idle_test.block[i]);
	reaped[2] = rpmalloc_reap_idle_heaps(min_ms, 0);
	rpfree(idle_test.block[0]);
	reaped[3] = rpmalloc_reap_idle_heaps(min_ms, 0);
	// Woken without work after a reap retired pages of the heap, the heap is due again
	thread_sleep((int)min_ms + 150);
	atomic_store_explicit(&idle_test.step, 2, memory_order_release);
	while (atomic_load_explicit(&idle_test.ready, memory_order_acquire) < 3)
		thread_sleep(1);
	reaped[4] = rpmalloc_reap_idle_heaps(min_ms, 0);
	thread_sleep((int)min_ms + 150);
	reaped[5] = rpmalloc_reap_idle_heaps(min_ms, 0);
	rpfree(idle_test.block[1]);
	reaped[6] = rpmalloc_reap_idle_heaps(min_ms, 0);
	thread_sleep((int)min_ms + 150);
	atomic_store_explicit(&idle_test.step, 3, memory_order_release);
	while (atomic_load_explicit(&idle_test.ready, memory_order_acquire) < 4)
		thread_sleep(1);
	rpfree(idle_test.block[2]);
	reaped[7] = rpmalloc_reap_idle_heaps(min_ms, 0);
	atomic_store_explicit(&idle_test.step, 4, memory_order_release);
	if (thread_join(thread) != 0)
		return test_fail("Idle thread failed");
	rpfree(idle_test.block[3]);
	if (idle_test.failed)
		return test_fail("Thread not initialized after rpmalloc_thread_idle_end");
	if (reaped[1] != 0)
		return test_fail("Heap reaped after its thread took it back with rpmalloc_thread_idle_end");
	if (reaped[2] != 1)
		return test_fail("Idle heap not reaped after the min idle time");
	if (reaped[3] != 0)
		return test_fail("Heap reaped again within the min idle time");
	if (reaped[4] != 1)
		return test_fail("Heap with blocks freed into an available page not reaped, or its idle time restarted");
	if (reaped[5] != 0)
		return test_fail("Heap with nothing to reap reaped");
	if (reaped[6] != 0)
		return test_fail("Heap found with nothing to reap reaped again within the min idle time");
	if (reaped[7] != 1)
		return test_fail("Heap of a thread woken without work did not keep its idle time");

	// A call reaps up to max_heaps heaps, a heap used only by its own thread included
	enum { IDLE_MANY = 3 };
	atomic_store_explicit(&idle_many_ready, 0, memory_order_relaxed);
	atomic_store_explicit(&idle_many_go, 0, memory_order_relaxed);
	uintptr_t many[IDLE_MANY];
	targ.fn = idle_many_thread;
	for (unsigned int i = 0; i < IDLE_MANY; ++i) {
		many[i] = thread_run(&targ);
		if (!many[i])
			return test_fail("Unable to create thread");
	}
	while (atomic_load_explicit(&idle_many_ready, memory_order_acquire) < IDLE_MANY)
		thread_sleep(1);
	reaped[1] = rpmalloc_reap_idle_heaps(0, 1);
	reaped[2] = rpmalloc_reap_idle_heaps(0, 2);
	reaped[3] = rpmalloc_reap_idle_heaps(0, 1);
	atomic_store_explicit(&idle_many_go, 1, memory_order_release);
	for (unsigned int i = 0; i < IDLE_MANY; ++i) {
		if (thread_join(many[i]) != 0)
			return test_fail("Idle thread failed");
	}
	if ((reaped[1] != 1) || (reaped[2] != 2) || (reaped[3] != 0))
		return test_fail("Reap did not reap max_heaps heaps per call");

	// rpmalloc_thread_idle_begin pushes the blocks the thread freed into other heaps
	idle_flush_block[0] = rpmalloc(4000);
	idle_flush_block[1] = rpmalloc(4000);
	if (!idle_flush_block[0] || !idle_flush_block[1])
		return test_fail("Allocation failed");
	atomic_store_explicit(&idle_flush_state, 0, memory_order_relaxed);
	targ.fn = idle_flush_thread;
	thread = thread_run(&targ);
	if (!thread)
		return test_fail("Unable to create thread");
	// Counted once the thread runs: with malloc overridden, starting a thread allocates from the calling thread heap
	while (atomic_load_explicit(&idle_flush_state, memory_order_acquire) != 1)
		thread_sleep(1);
	rpmalloc_thread_collect_unused();
	size_t current = idle_alloc_current();
	atomic_store_explicit(&idle_flush_state, 2, memory_order_release);
	while (atomic_load_explicit(&idle_flush_state, memory_order_acquire) != 3)
		thread_sleep(1);
	rpmalloc_thread_collect_unused();
	size_t collected = current - idle_alloc_current();
	atomic_store_explicit(&idle_flush_state, 4, memory_order_release);
	if (thread_join(thread) != 0)
		return test_fail("Idle thread failed");
	if (before.mapped && (collected != 2))
		return test_fail("Blocks freed by a thread before rpmalloc_thread_idle_begin not pushed");

	// Threads exiting with their heaps idle while another thread reaps them
	for (unsigned int round = 0; round < 20; ++round) {
		enum { IDLE_EXITERS = 4 };
		rpmalloc_global_statistics(&before);
		atomic_store_explicit(&idle_exit_stop, 0, memory_order_relaxed);
		targ.fn = idle_exit_reaper;
		uintptr_t reaper = thread_run(&targ);
		if (!reaper)
			return test_fail("Unable to create thread");
		uintptr_t exiter[IDLE_EXITERS];
		thread_arg etarg[IDLE_EXITERS];
		for (unsigned int i = 0; i < IDLE_EXITERS; ++i) {
			etarg[i].fn = idle_exit_worker;
			etarg[i].arg = (void*)(uintptr_t)(round * 131 + i * 7919 + 1);
			exiter[i] = thread_run(&etarg[i]);
			if (!exiter[i])
				return test_fail("Unable to create thread");
		}
		for (unsigned int i = 0; i < IDLE_EXITERS; ++i) {
			if (thread_join(exiter[i]) != 0)
				return test_fail("Idle exit thread failed");
		}
		atomic_store_explicit(&idle_exit_stop, 1, memory_order_release);
		if (thread_join(reaper) != 0)
			return test_fail("Reaper thread failed");
		rpmalloc_global_statistics(&after);
		if (after.heap_count != before.heap_count)
			return test_fail("Heap of a thread exiting while its idle heap is reaped not released");
	}

#if RPMALLOC_FIRST_CLASS_HEAPS
	atomic_store_explicit(&idle_first_class_state, 0, memory_order_relaxed);
	idle_first_class_failed = 0;
	targ.fn = idle_first_class_thread;
	thread = thread_run(&targ);
	if (!thread)
		return test_fail("Unable to create thread");
	while (atomic_load_explicit(&idle_first_class_state, memory_order_acquire) != 1)
		thread_sleep(1);
	reaped[1] = rpmalloc_reap_idle_heaps(0, 0);
	atomic_store_explicit(&idle_first_class_state, 2, memory_order_release);
	if (thread_join(thread) != 0)
		return test_fail("First class heap thread failed");
	if (idle_first_class_failed)
		return test_fail("Taking a first class heap while idle did not release the idle heap");
	if (reaped[1] != 0)
		return test_fail("First class heap left idle and reaped");
#endif

	rpmalloc_finalize();
	printf("Thread idle reap tests passed\n");
	return 0;
}

enum { IDLE_FREE_SIZE = 16 * 1024, IDLE_FREE_PAGES = 6, IDLE_FREE_PAGE_SIZE = 1024 * 1024 };

typedef struct idle_free_test_t {
	void* block[IDLE_FREE_PAGES * (IDLE_FREE_PAGE_SIZE / IDLE_FREE_SIZE)];
	unsigned int count;
	atomic_uint step;
	int failed;
} idle_free_test_t;

static idle_free_test_t idle_free_test;

static void
idle_free_wait_step(unsigned int step) {
	while (atomic_load_explicit(&idle_free_test.step, memory_order_acquire) < step)
		thread_sleep(1);
}

static void
idle_free_owner_thread(void* arg) {
	(void)sizeof(arg);
	// Whole medium-small pages of blocks
	void* first = rpmalloc(IDLE_FREE_SIZE);
	unsigned int per_page = first ? (unsigned int)(IDLE_FREE_PAGE_SIZE / rpmalloc_usable_size(first)) : 0;
	idle_free_test.count = IDLE_FREE_PAGES * per_page;
	idle_free_test.block[0] = first;
	for (unsigned int i = 1; i < idle_free_test.count; ++i) {
		idle_free_test.block[i] = rpmalloc(IDLE_FREE_SIZE);
		if (!idle_free_test.block[i])
			idle_free_test.failed = 1;
	}
	if (!first)
		idle_free_test.failed = 1;
	rpmalloc_thread_idle_begin();
	atomic_store_explicit(&idle_free_test.step, 1, memory_order_release);
	idle_free_wait_step(3);
	rpmalloc_thread_idle_end();
	thread_exit(0);
}

static void
idle_free_freer_thread(void* arg) {
	(void)sizeof(arg);
	void* own = rpmalloc(64);
	idle_free_wait_step(1);
	rpmalloc_thread_idle_begin();
	for (unsigned int i = 0; i < idle_free_test.count; ++i)
		rpfree(idle_free_test.block[i]);
	atomic_store_explicit(&idle_free_test.step, 2, memory_order_release);
	idle_free_wait_step(3);
	rpmalloc_thread_idle_end();
	rpfree(own);
	thread_exit(0);
}

static int
test_thread_idle_free(void) {
	// A thread with its heap idle frees the blocks of another heap at once rather than in its free chain, which it
	// would push only once it allocates again, so a reap of the other heap retires all the pages the frees empty and
	// decommits those beyond the two free medium-small pages it keeps
	rpmalloc_initialize(0);
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && !config->enable_huge_pages && (config->page_size < (64 * 1024));
	memset(&idle_free_test, 0, sizeof(idle_free_test));
	thread_arg targ[2];
	targ[0].fn = idle_free_owner_thread;
	targ[0].arg = 0;
	targ[1].fn = idle_free_freer_thread;
	targ[1].arg = 0;
	uintptr_t thread[2];
	for (unsigned int ithread = 0; ithread < 2; ++ithread) {
		thread[ithread] = thread_run(&targ[ithread]);
		if (!thread[ithread])
			return test_fail("Unable to create thread");
	}
	idle_free_wait_step(2);
	if (idle_free_test.failed)
		return test_fail("Allocation failed");
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	rpmalloc_reap_idle_heaps(0, 0);
	rpmalloc_global_statistics(&after);
	if (can_decommit && before.mapped &&
	    ((after.decommitted - before.decommitted) < ((IDLE_FREE_PAGES - 2) * (size_t)IDLE_FREE_PAGE_SIZE)))
		return test_fail("Page emptied by frees of a thread with its heap idle not decommitted by a reap");
	atomic_store_explicit(&idle_free_test.step, 3, memory_order_release);
	for (unsigned int ithread = 0; ithread < 2; ++ithread) {
		if (thread_join(thread[ithread]) != 0)
			return test_fail("Idle free thread failed");
	}
	rpmalloc_finalize();
	printf("Thread idle free tests passed\n");
	return 0;
}

enum { RETIRE_PAGES = 40, RETIRE_BLOCKS_PER_PAGE = 16, RETIRE_BLOCKS = RETIRE_PAGES * RETIRE_BLOCKS_PER_PAGE };

static void
retire_free_thread(void* arg) {
	void** block = arg;
	for (unsigned int i = 0; i < RETIRE_BLOCKS; ++i) {
		if (i % RETIRE_BLOCKS_PER_PAGE)
			rpfree(block[i]);
	}
	thread_exit(0);
}

static int
test_remote_free_retire(void) {
	// A page whose used blocks are all freed by another thread is queued to its heap, which retires it at its next
	// allocation slow path without allocating from the page again, so a block of another size class reuses it
	rpmalloc_initialize(0);
	const size_t size = 4000;  // 4KiB size class, 16 blocks per 64KiB small page
	static void* block[RETIRE_BLOCKS];
	for (unsigned int i = 0; i < RETIRE_BLOCKS; ++i) {
		block[i] = rpmalloc(size);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, size);
	}
	// Free one block of each page locally so the pages are available, not full, then the rest in another thread
	for (unsigned int i = 0; i < RETIRE_BLOCKS; i += RETIRE_BLOCKS_PER_PAGE)
		rpfree(block[i]);
	thread_arg targ;
	targ.fn = retire_free_thread;
	targ.arg = block;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Free thread failed");

	// 2KiB size class, 32 blocks per page, more blocks than pages of the class left by earlier tests hold
	enum { OTHER_BLOCKS = 32 * 8 };
	static void* other[OTHER_BLOCKS];
	int reused = 0;
	for (unsigned int iother = 0; iother < OTHER_BLOCKS; ++iother) {
		other[iother] = rpmalloc(2000);
		if (!other[iother])
			return test_fail("Allocation failed");
		uintptr_t other_page = (uintptr_t)other[iother] & ~(uintptr_t)(64 * 1024 - 1);
		for (unsigned int i = 0; i < RETIRE_BLOCKS; ++i)
			reused |= (((uintptr_t)block[i] & ~(uintptr_t)(64 * 1024 - 1)) == other_page);
	}
	for (unsigned int iother = 0; iother < OTHER_BLOCKS; ++iother)
		rpfree(other[iother]);
	if (!reused)
		return test_fail("Page freed by another thread not retired and reused for another size class");

	rpmalloc_finalize();
	printf("Remote free retire tests passed\n");
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
//! Initialize without the heaps and pages the tests before left, which a finalize keeps unless it unmaps them, so the
//  test threads take new heaps and the pages of a size class hold only the blocks the test allocates. The finalize
//  of the test unmaps its heaps too. Under the standard library override the C runtime allocates from the heaps the
//  test threads take and unmap_on_finalize is ignored, the tests needing this run only in the no-override binary
static void
test_initialize_unmapped(void) {
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize_config(0, &config);
}

// Pending page queue tests. An owner thread and a remote thread step through sequences of local and cross-thread
// frees of the blocks of a page, the remote thread freeing the used blocks of a page so that the page is queued to
// the pending list of the owner heap. The sequences use 3000 byte blocks, 21 per 64KiB small page, in new heaps
enum { PENDING_SIZE = 3000, PENDING_OTHER_SIZE = 1200, PENDING_MAX_BLOCKS = 64, PENDING_ROUNDS = 400 };

typedef struct pending_test_t {
	void* block[2 * PENDING_MAX_BLOCKS];
	//! First and last index of the blocks the remote thread frees in the current step
	atomic_uint free_first;
	atomic_uint free_end;
	//! Step counter, the owner bumps it to an odd value to start a remote step, the remote thread to the next even
	atomic_uint step;
	atomic_int quit;
} pending_test_t;

static pending_test_t pending_test;

static uintptr_t
pending_page(void* block) {
	return (uintptr_t)block & ~(uintptr_t)(64 * 1024 - 1);
}

static void
pending_remote_thread(void* arg) {
	(void)sizeof(arg);
	unsigned int seen = 0;
	while (!atomic_load(&pending_test.quit)) {
		unsigned int step = atomic_load(&pending_test.step);
		if ((step == seen) || !(step & 1)) {
			thread_yield();
			continue;
		}
		unsigned int end = atomic_load(&pending_test.free_end);
		for (unsigned int i = atomic_load(&pending_test.free_first); i < end; ++i) {
			rpfree(pending_test.block[i]);
			pending_test.block[i] = 0;
		}
		// The frees wait in the thread free chain of this thread until a flush point, a thread that only frees
		// reaches none, so flush the chain to the pages before the owner continues
		rpmalloc_thread_collect();
		seen = step + 1;
		atomic_store(&pending_test.step, seen);
	}
	thread_exit(0);
}

//! Let the remote thread free blocks [first, end) and wait for it
static void
pending_remote_free(unsigned int first, unsigned int end) {
	atomic_store(&pending_test.free_first, first);
	atomic_store(&pending_test.free_end, end);
	unsigned int step = atomic_load(&pending_test.step) + 1;
	atomic_store(&pending_test.step, step);
	while (atomic_load(&pending_test.step) == step)
		thread_yield();
}

static int
pending_fill(unsigned int first, unsigned int count, unsigned int round) {
	for (unsigned int i = first; i < first + count; ++i) {
		pending_test.block[i] = rpmalloc(PENDING_SIZE);
		if (!pending_test.block[i])
			return -1;
		memset(pending_test.block[i], (int)((round + i) & 0xFF), PENDING_SIZE);
	}
	return 0;
}

static int
pending_check(unsigned int first, unsigned int count, unsigned int round) {
	for (unsigned int i = first; i < first + count; ++i) {
		const unsigned char* data = pending_test.block[i];
		if (!data)
			continue;
		for (size_t ibyte = 0; ibyte < PENDING_SIZE; ibyte += 97) {
			if (data[ibyte] != (unsigned char)((round + i) & 0xFF))
				return -1;
		}
	}
	return 0;
}

static int pending_result;
static uintptr_t pending_exit_page;

#if RPMALLOC_TEST_YIELD_POINTS
// Test builds hold the next push of a queued page to its heap pending list for this many milliseconds
extern atomic_uint rpmalloc_test_pending_push_delay_ms;

static void
pending_window_free_thread(void* arg) {
	rpfree(arg);
	rpmalloc_thread_collect();
	thread_exit(0);
}

//! The remote thread queues a page and is held before it pushes the page to the pending list of the owner heap. In
//  that window the owner allocates every block of the page again and frees them, the page has no used block while
//  queued and not in the pending list. It must stay out of the free pages until the owner takes it from the pending
//  list, which the remote thread pushes it to after the owner may already have reused it. With full, the owner also
//  fills the page and has it flagged full, and another thread frees a block of it, so the page goes through the full
//  pages while queued
static int
pending_window(unsigned int n, int full) {
	if (pending_fill(0, 2 * n, 0))
		return test_fail("Allocation failed");
	uintptr_t page = pending_page(pending_test.block[0]);
	rpfree(pending_test.block[0]);
	pending_test.block[0] = 0;
	atomic_store(&rpmalloc_test_pending_push_delay_ms, 400);
	atomic_store(&pending_test.free_first, 1);
	atomic_store(&pending_test.free_end, n);
	unsigned int step = atomic_load(&pending_test.step) + 1;
	atomic_store(&pending_test.step, step);
	// The remote thread frees the blocks and is then held in the push, for which it takes the delay
	for (int iwait = 0; atomic_load(&rpmalloc_test_pending_push_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	if (pending_fill(0, n, 1))
		return test_fail("Allocation failed");
	for (unsigned int i = 0; i < n; ++i) {
		if (pending_page(pending_test.block[i]) != page)
			return test_fail("Queued page not allocated from before it is in the pending list");
	}
	if (full) {
		// The next block takes another page and flags the queued page full, then another thread frees a block of it
		// into the full pages list of the heap. The collect takes the pending list, still empty, and then the full
		// pages list, making the queued page available again
		void* extra = rpmalloc(PENDING_SIZE);
		void* freed = pending_test.block[n - 1];
		pending_test.block[n - 1] = 0;
		thread_arg free_arg;
		free_arg.fn = pending_window_free_thread;
		free_arg.arg = freed;
		thread_join(thread_run(&free_arg));
		rpmalloc_thread_collect();
		rpfree(extra);
	}
	if (pending_check(0, n, 1))
		return test_fail("Block content changed while live");
	for (unsigned int i = 0; i < n; ++i) {
		rpfree(pending_test.block[i]);
		pending_test.block[i] = 0;
	}
	while (atomic_load(&pending_test.step) == step)
		thread_yield();
	// The owner takes the page from the pending list and retires it. A page retired twice is in the free pages twice
	// and given to two size classes, blocks of the two classes in it overlap
	for (unsigned int i = n; i < 2 * n; ++i) {
		rpfree(pending_test.block[i]);
		pending_test.block[i] = 0;
	}
	enum { WINDOW_COUNT = 4 * (64 * 1024 / PENDING_OTHER_SIZE) };
	static void* other[WINDOW_COUNT];
	static void* same[2 * PENDING_MAX_BLOCKS];
	for (unsigned int i = 0; i < WINDOW_COUNT; ++i) {
		other[i] = rpmalloc(PENDING_OTHER_SIZE);
		if (!other[i])
			return test_fail("Allocation failed");
		memset(other[i], 0x3c, PENDING_OTHER_SIZE);
	}
	for (unsigned int i = 0; i < 2 * n; ++i) {
		same[i] = rpmalloc(PENDING_SIZE);
		if (!same[i])
			return test_fail("Allocation failed");
		memset(same[i], 0xc3, PENDING_SIZE);
	}
	int overlap = 0;
	for (unsigned int i = 0; i < WINDOW_COUNT; ++i) {
		const unsigned char* data = other[i];
		for (size_t ibyte = 0; ibyte < PENDING_OTHER_SIZE; ibyte += 61)
			overlap |= (data[ibyte] != 0x3c);
	}
	for (unsigned int i = 0; i < 2 * n; ++i) {
		const unsigned char* data = same[i];
		for (size_t ibyte = 0; ibyte < PENDING_SIZE; ibyte += 61)
			overlap |= (data[ibyte] != 0xc3);
		rpfree(same[i]);
	}
	for (unsigned int i = 0; i < WINDOW_COUNT; ++i)
		rpfree(other[i]);
	if (overlap)
		return test_fail("Page queued and emptied before it was in the pending list retired twice");
	return 0;
}
#endif

static void
pending_owner_thread(void* arg) {
	(void)sizeof(arg);
	pending_result = -1;
	// Count the blocks of a page of the size class from the first page the heap takes for it
	unsigned int per_page = 0;
	void* probe[PENDING_MAX_BLOCKS + 1];
	for (unsigned int i = 0; i <= PENDING_MAX_BLOCKS; ++i) {
		probe[i] = rpmalloc(PENDING_SIZE);
		if (!probe[i] || (pending_page(probe[i]) != pending_page(probe[0])))
			break;
		++per_page;
	}
	for (unsigned int i = 0; (i <= per_page) && (i <= PENDING_MAX_BLOCKS); ++i)
		rpfree(probe[i]);
	if ((per_page < 4) || (per_page > PENDING_MAX_BLOCKS)) {
		test_fail("Unexpected block count of a page");
		thread_exit(1);
	}
	const unsigned int n = per_page;

	// The page whose used blocks the remote thread frees is the last available page of its size class. The heap
	// keeps it, with the blocks in its free list, and allocates every block of the next round from it again. Each
	// round frees a different split of the blocks between the owner and the remote thread: none, one or two
	// locally first, or all but one remotely with the last one freed locally after, which leaves the page with
	// blocks in its thread free list without queuing it
	if (pending_fill(0, n, 0)) {
		test_fail("Allocation failed");
		thread_exit(1);
	}
	uintptr_t page = pending_page(pending_test.block[0]);
	for (unsigned int round = 1; round <= PENDING_ROUNDS; ++round) {
		for (unsigned int i = 0; i < n; ++i) {
			if (pending_page(pending_test.block[i]) != page) {
				test_fail("Block of the last available page not allocated from it after the page was queued");
				thread_exit(1);
			}
		}
		if (pending_check(0, n, round - 1)) {
			test_fail("Block content changed while live");
			thread_exit(1);
		}
		unsigned int local = round % 4;
		if (local == 3) {
			pending_remote_free(1, n);
			rpfree(pending_test.block[0]);
			pending_test.block[0] = 0;
		} else {
			for (unsigned int i = 0; i < local; ++i) {
				rpfree(pending_test.block[i]);
				pending_test.block[i] = 0;
			}
			pending_remote_free(local, n);
		}
		if (pending_fill(0, n, round)) {
			test_fail("Allocation failed");
			thread_exit(1);
		}
		for (unsigned int i = 0; i < n; ++i) {
			for (unsigned int j = i + 1; j < n; ++j) {
				if (pending_test.block[i] == pending_test.block[j]) {
					test_fail("Block allocated twice");
					thread_exit(1);
				}
			}
		}
	}
	if (pending_check(0, n, PENDING_ROUNDS)) {
		test_fail("Block content changed while live");
		thread_exit(1);
	}
	for (unsigned int i = 0; i < n; ++i) {
		rpfree(pending_test.block[i]);
		pending_test.block[i] = 0;
	}

	// A queued page that is not the last available page of its size class is retired by rpmalloc_thread_collect,
	// and a block of another size class takes it from the free pages. The first page is filled and flagged full
	// by the allocation from the second, one of its blocks is freed locally so it is available again, and the
	// remote thread frees the rest
	for (unsigned int round = 0; round < 8; ++round) {
		if (pending_fill(0, 2 * n, round)) {
			test_fail("Allocation failed");
			thread_exit(1);
		}
		uintptr_t first_page = pending_page(pending_test.block[0]);
		if ((pending_page(pending_test.block[n - 1]) != first_page) ||
		    (pending_page(pending_test.block[n]) == first_page)) {
			test_fail("Blocks of the size class not allocated page by page");
			thread_exit(1);
		}
		rpfree(pending_test.block[0]);
		pending_test.block[0] = 0;
		pending_remote_free(1, n);
		rpmalloc_thread_collect();
		// The size class of the other blocks keeps its last available page from the previous round, two pages of
		// blocks take the next page from the free pages, where the retired page is the most recently freed
		enum { OTHER_COUNT = 2 * (64 * 1024 / PENDING_OTHER_SIZE) + 2 };
		static void* other[OTHER_COUNT];
		int reused = 0;
		for (unsigned int iother = 0; iother < OTHER_COUNT; ++iother) {
			other[iother] = rpmalloc(PENDING_OTHER_SIZE);
			if (other[iother] && (pending_page(other[iother]) == first_page))
				reused = 1;
		}
		for (unsigned int iother = 0; iother < OTHER_COUNT; ++iother)
			rpfree(other[iother]);
		if (pending_check(n, n, round)) {
			test_fail("Block content changed while live");
			thread_exit(1);
		}
		for (unsigned int i = n; i < 2 * n; ++i) {
			rpfree(pending_test.block[i]);
			pending_test.block[i] = 0;
		}
		if (!reused) {
			test_fail("Queued page not retired by rpmalloc_thread_collect");
			thread_exit(1);
		}
	}

#if RPMALLOC_TEST_YIELD_POINTS
	if (pending_window(n, 0) || pending_window(n, 1))
		thread_exit(1);
#endif

	// The thread exits with a page queued and not yet collected, the heap release collects it and the next thread
	// taking the heap reuses the page for another size class
	if (pending_fill(0, 2 * n, 0)) {
		test_fail("Allocation failed");
		thread_exit(1);
	}
	pending_exit_page = pending_page(pending_test.block[0]);
	// The second page is emptied first and stays as the last available page of the size class, the queued page is
	// then not the last one and is retired
	for (unsigned int i = n; i < 2 * n; ++i) {
		rpfree(pending_test.block[i]);
		pending_test.block[i] = 0;
	}
	rpfree(pending_test.block[0]);
	pending_test.block[0] = 0;
	pending_remote_free(1, n);
	pending_result = 0;
	thread_exit(0);
}

static int pending_exit_reused;

static void
pending_exit_check_thread(void* arg) {
	(void)sizeof(arg);
	enum { OTHER_COUNT = 2 * (64 * 1024 / PENDING_OTHER_SIZE) + 2 };
	static void* other[OTHER_COUNT];
	pending_exit_reused = 0;
	for (unsigned int iother = 0; iother < OTHER_COUNT; ++iother) {
		other[iother] = rpmalloc(PENDING_OTHER_SIZE);
		if (other[iother] && (pending_page(other[iother]) == pending_exit_page))
			pending_exit_reused = 1;
	}
	for (unsigned int iother = 0; iother < OTHER_COUNT; ++iother)
		rpfree(other[iother]);
	thread_exit(0);
}

static int
test_remote_free_pending(void) {
	test_initialize_unmapped();
	memset(pending_test.block, 0, sizeof(pending_test.block));
	atomic_store(&pending_test.step, 0);
	atomic_store(&pending_test.quit, 0);
	thread_arg remote_arg;
	remote_arg.fn = pending_remote_thread;
	remote_arg.arg = 0;
	uintptr_t remote = thread_run(&remote_arg);
	thread_arg owner_arg;
	owner_arg.fn = pending_owner_thread;
	owner_arg.arg = 0;
	int owner_failed = (thread_join(thread_run(&owner_arg)) != 0) || pending_result;
	if (!owner_failed) {
		// The remote thread still holds its heap, the owner heap is the most recently released one
		thread_arg check_arg;
		check_arg.fn = pending_exit_check_thread;
		check_arg.arg = 0;
		thread_join(thread_run(&check_arg));
	}
	atomic_store(&pending_test.quit, 1);
	thread_join(remote);
	if (owner_failed)
		return -1;
	if (!pending_exit_reused)
		return test_fail("Page queued when its thread exited not retired by the heap release");
	rpmalloc_finalize();
	printf("Remote free pending page tests passed\n");
	return 0;
}
#endif

// Concurrent pending page test. Producer threads allocate batches of blocks of a few size classes, write a tag
// and a pattern in each block and keep one block of every few, and hand the rest of each batch to consumer
// threads, which check the blocks and free them. The consumers empty pages of the producer heaps while the
// producers keep allocating from the same size classes, freeing their kept blocks locally and collecting, so
// pages are queued, collected, retired and taken again in every order. Producers exit after a number of batches
// and new ones take their released heaps, with pages still being queued to them. A block handed out twice or a
// broken free list shows as a changed tag or pattern, or trips an assert of the allocator
enum { RACE_PRODUCERS = 3, RACE_CONSUMERS = 3, RACE_BATCH = 48, RACE_RING = 32, RACE_KEEP = 64, RACE_PATTERN = 64 };

typedef struct race_batch_t {
	void* block[RACE_BATCH];
	size_t size[RACE_BATCH];
	uint64_t seq[RACE_BATCH];
	uint32_t count;
} race_batch_t;

typedef struct race_ring_t {
	race_batch_t batch[RACE_RING];
	atomic_uint head;
	atomic_uint tail;
} race_ring_t;

static race_ring_t race_ring[RACE_PRODUCERS][RACE_CONSUMERS];
static atomic_int race_stop;
static atomic_int race_failed;
static unsigned int race_batches;

static const size_t race_size[] = {48, 512, 3000, 20000};

//! Write a tag unique to this allocation of the block, and a pattern derived from it up to the last byte, which holds
//  the low byte of the tag. A block handed out again while live is overwritten with another tag
static void
race_write(void* block, size_t size, uint64_t seq) {
	uint64_t tag = (uint64_t)(uintptr_t)block ^ (seq * 0x9E3779B97F4A7C15ULL);
	memcpy(block, &tag, sizeof(tag));
	unsigned char* data = block;
	size_t end = ((size - 1) < RACE_PATTERN) ? (size - 1) : RACE_PATTERN;
	for (size_t ibyte = sizeof(tag); ibyte < end; ++ibyte)
		data[ibyte] = (unsigned char)(tag >> (ibyte & 7));
	data[size - 1] = (unsigned char)tag;
}

static int
race_verify(void* block, size_t size, uint64_t seq) {
	uint64_t tag = (uint64_t)(uintptr_t)block ^ (seq * 0x9E3779B97F4A7C15ULL);
	uint64_t stored;
	memcpy(&stored, block, sizeof(stored));
	if (stored != tag)
		return -1;
	const unsigned char* data = block;
	size_t end = ((size - 1) < RACE_PATTERN) ? (size - 1) : RACE_PATTERN;
	for (size_t ibyte = sizeof(tag); ibyte < end; ++ibyte) {
		if (data[ibyte] != (unsigned char)(tag >> (ibyte & 7)))
			return -1;
	}
	return (data[size - 1] == (unsigned char)tag) ? 0 : -1;
}

static atomic_ullong race_seq;

static uint32_t
race_random(uint32_t* state) {
	*state ^= *state << 13;
	*state ^= *state >> 17;
	*state ^= *state << 5;
	return *state;
}

typedef struct race_producer_arg_t {
	unsigned int index;
	uint32_t seed;
} race_producer_arg_t;

static void
race_producer_thread(void* arg) {
	race_producer_arg_t* producer = arg;
	uint32_t random_state = producer->seed;
	void* keep[RACE_KEEP];
	size_t keep_size[RACE_KEEP];
	uint64_t keep_seq[RACE_KEEP];
	unsigned int keep_count = 0;
	for (unsigned int ibatch = 0; (ibatch < race_batches) && !atomic_load(&race_failed); ++ibatch) {
		unsigned int consumer = race_random(&random_state) % RACE_CONSUMERS;
		race_ring_t* ring = &race_ring[producer->index][consumer];
		unsigned int head = atomic_load_explicit(&ring->head, memory_order_relaxed);
		while ((head - atomic_load_explicit(&ring->tail, memory_order_acquire)) >= RACE_RING) {
			if (atomic_load(&race_failed))
				break;
			thread_yield();
		}
		// The ring is still full if the wait ended on a failure, its batches are not written over
		if (atomic_load(&race_failed))
			break;
		race_batch_t* batch = &ring->batch[head % RACE_RING];
		size_t size = race_size[race_random(&random_state) % (sizeof(race_size) / sizeof(race_size[0]))];
		unsigned int keep_every = 4 + (race_random(&random_state) % 13);
		batch->count = 0;
		for (unsigned int i = 0; i < RACE_BATCH; ++i) {
			void* block = rpmalloc(size);
			if (!block) {
				atomic_store(&race_failed, 1);
				break;
			}
			uint64_t seq = atomic_fetch_add_explicit(&race_seq, 1, memory_order_relaxed);
			race_write(block, size, seq);
			if (((i % keep_every) == 0) && (keep_count < RACE_KEEP)) {
				keep[keep_count] = block;
				keep_size[keep_count] = size;
				keep_seq[keep_count++] = seq;
			} else {
				batch->block[batch->count] = block;
				batch->size[batch->count] = size;
				batch->seq[batch->count++] = seq;
			}
		}
		atomic_store_explicit(&ring->head, head + 1, memory_order_release);
		// Free some of the kept blocks locally, while the consumers free the other blocks of their pages
		unsigned int release = keep_count ? (race_random(&random_state) % (keep_count + 1)) : 0;
		for (unsigned int i = 0; i < release; ++i) {
			unsigned int ikeep = race_random(&random_state) % keep_count;
			if (race_verify(keep[ikeep], keep_size[ikeep], keep_seq[ikeep]))
				atomic_store(&race_failed, 2);
			rpfree(keep[ikeep]);
			keep[ikeep] = keep[--keep_count];
			keep_size[ikeep] = keep_size[keep_count];
			keep_seq[ikeep] = keep_seq[keep_count];
		}
		if ((race_random(&random_state) % 16) == 0)
			rpmalloc_thread_collect();
	}
	// Leave with some kept blocks live, freed by the next producer of this index from another heap
	for (unsigned int i = 0; i < keep_count; ++i) {
		if (race_verify(keep[i], keep_size[i], keep_seq[i]))
			atomic_store(&race_failed, 2);
		rpfree(keep[i]);
	}
	thread_exit(0);
}

static void
race_consumer_thread(void* arg) {
	unsigned int consumer = (unsigned int)(uintptr_t)arg;
	while (1) {
		// The producers have exited when stop is set. Read before the scan, so the scan that ends the thread finds their
		// last batches: read after it, a thread preempted in between left them unfreed, failing the leak check
		int stop = atomic_load(&race_stop);
		int idle = 1;
		for (unsigned int iproducer = 0; iproducer < RACE_PRODUCERS; ++iproducer) {
			race_ring_t* ring = &race_ring[iproducer][consumer];
			unsigned int tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
			if (tail == atomic_load_explicit(&ring->head, memory_order_acquire))
				continue;
			race_batch_t* batch = &ring->batch[tail % RACE_RING];
			for (uint32_t i = 0; i < batch->count; ++i) {
				if (race_verify(batch->block[i], batch->size[i], batch->seq[i]))
					atomic_store(&race_failed, 3);
				rpfree(batch->block[i]);
			}
			atomic_store_explicit(&ring->tail, tail + 1, memory_order_release);
			idle = 0;
		}
		if (idle) {
			if (stop)
				break;
			thread_yield();
		}
	}
	thread_exit(0);
}

//! Run the producer waves and consumers, returns the failure code
static int
race_run(void) {
	memset(race_ring, 0, sizeof(race_ring));
	atomic_store(&race_stop, 0);
	atomic_store(&race_failed, 0);
	// RPMALLOC_TEST_RACE_WAVES sets the number of producer waves for longer runs
	race_batches = 300;
	unsigned int waves = test_scale(200);
	const char* env_waves = getenv("RPMALLOC_TEST_RACE_WAVES");
	if (env_waves && (atol(env_waves) > 0))
		waves = (unsigned int)atol(env_waves);
	uintptr_t consumer[RACE_CONSUMERS];
	thread_arg consumer_arg[RACE_CONSUMERS];
	for (unsigned int i = 0; i < RACE_CONSUMERS; ++i) {
		consumer_arg[i].fn = race_consumer_thread;
		consumer_arg[i].arg = (void*)(uintptr_t)i;
		consumer[i] = thread_run(&consumer_arg[i]);
		// The producers would wait forever for a ring no thread drains
		if (!consumer[i])
			atomic_store(&race_failed, 4);
	}
	// Waves of producers, each producer exits after its batches and the next wave takes the released heaps
	race_producer_arg_t producer[RACE_PRODUCERS];
	thread_arg producer_arg[RACE_PRODUCERS];
	uintptr_t producer_thread[RACE_PRODUCERS];
	for (unsigned int wave = 0; (wave < waves) && !atomic_load(&race_failed); ++wave) {
		for (unsigned int i = 0; i < RACE_PRODUCERS; ++i) {
			producer[i].index = i;
			producer[i].seed = 0x9E3779B9U * (wave * RACE_PRODUCERS + i + 1);
			producer_arg[i].fn = race_producer_thread;
			producer_arg[i].arg = &producer[i];
			producer_thread[i] = thread_run(&producer_arg[i]);
		}
		for (unsigned int i = 0; i < RACE_PRODUCERS; ++i)
			thread_join(producer_thread[i]);
	}
	atomic_store(&race_stop, 1);
	for (unsigned int i = 0; i < RACE_CONSUMERS; ++i) {
		if (consumer[i])
			thread_join(consumer[i]);
	}
	return atomic_load(&race_failed);
}

static int
test_remote_free_race(void) {
	rpmalloc_initialize(0);
	int failed = race_run();
	if (failed == 1)
		return test_fail("Allocation failed in concurrent pending page test");
	if (failed == 4)
		return test_fail("Failed to start thread in concurrent pending page test");
	if (failed)
		return test_fail("Block content changed in concurrent pending page test");
	rpmalloc_finalize();
	printf("Remote free pending page race tests passed\n");
	return 0;
}

#if RPMALLOC_TEST_YIELD_POINTS
// Test builds orphan the heaps released for this many milliseconds, the tests shorten the delay
extern atomic_uint rpmalloc_test_orphan_delay_ms;
// Test builds hold the next push of a block freed into a full page for this many milliseconds
extern atomic_uint rpmalloc_test_full_free_delay_ms;
// Test builds hold the next thread about to orphan a full page for this many milliseconds, once it read the page heap
extern atomic_uint rpmalloc_test_orphan_full_delay_ms;
static unsigned int orphan_delay_saved;
#endif

#if !RPMALLOC_TEST_OVERRIDE || RPMALLOC_TEST_YIELD_POINTS
//! Set the orphan delay of test builds with the hooks to the given time, returns the time to wait for a released heap
//  to be orphaned by the next heap release
static unsigned int
orphan_delay_begin(unsigned int delay_ms) {
#if RPMALLOC_TEST_YIELD_POINTS
	orphan_delay_saved = atomic_exchange(&rpmalloc_test_orphan_delay_ms, delay_ms);
	return delay_ms + 10;
#else
	(void)sizeof(delay_ms);
	return 1100;
#endif
}

static void
orphan_delay_end(void) {
#if RPMALLOC_TEST_YIELD_POINTS
	atomic_store(&rpmalloc_test_orphan_delay_ms, orphan_delay_saved);
#endif
}
#endif

#if RPMALLOC_TEST_YIELD_POINTS
// Test builds count the released heaps the orphan passes walk
extern atomic_uint rpmalloc_test_orphan_pass_walked;
#endif

static int
test_orphan_pass_first_class(void) {
#if RPMALLOC_TEST_YIELD_POINTS
	// First class heaps are never orphaned. A heap release must not walk the released first class heaps in its orphan
	// pass, the pass of every release and thread exit would otherwise take time linear in the first class heaps
	// released before it
	rpmalloc_initialize(0);
	orphan_delay_begin(0);
	enum { CYCLES = 1000 };
	static void* kept[CYCLES];
	for (unsigned int icycle = 0; icycle < CYCLES; ++icycle) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		if (!heap)
			return test_fail("Heap acquire failed");
		// The heap is released holding a live block, so it is kept in the queue of released first class heaps
		void* block = rpmalloc_heap_alloc(heap, 64);
		if (!block)
			return test_fail("Allocation failed");
		kept[icycle] = block;
		rpmalloc_heap_release(heap);
	}
	unsigned int walked_before = atomic_load(&rpmalloc_test_orphan_pass_walked);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	rpmalloc_heap_release(heap);
	unsigned int walked = atomic_load(&rpmalloc_test_orphan_pass_walked) - walked_before;
	orphan_delay_end();
	for (unsigned int icycle = 0; icycle < CYCLES; ++icycle)
		rpfree(kept[icycle]);
	// The queue holds the released thread heaps of earlier tests, orphaned in batches as the pass advances
	if (walked >= (CYCLES / 4)) {
		printf("Orphan pass walked %u released heaps\n", walked);
		return test_fail("Heap release walked the released first class heaps");
	}
	rpmalloc_finalize();
#endif
	printf("Orphan pass first class heap tests passed\n");
	return 0;
}

#if RPMALLOC_TEST_YIELD_POINTS
static atomic_uint orphan_burst_ready;
static atomic_uint orphan_burst_go;

static void
orphan_burst_thread(void* argp) {
	(void)sizeof(argp);
	void* block = rpmalloc(64);
	atomic_fetch_add(&orphan_burst_ready, 1);
	while (!atomic_load(&orphan_burst_go))
		thread_yield();
	rpfree(block);
	rpmalloc_thread_finalize();
	thread_exit(0);
}
#endif

static int
test_orphan_pass_burst(void) {
#if RPMALLOC_TEST_YIELD_POINTS
	// A burst of thread exits releases heaps all within the orphan delay. The orphan pass of each release must stop at
	// the first heap released within the delay instead of walking every queued heap, which made a burst take time
	// quadratic in the number of exiting threads under the heap lock
	rpmalloc_initialize(0);
	orphan_delay_begin(100000);
	enum { THREADS = 64 };
	uintptr_t thread[THREADS];
	thread_arg targ;
	targ.fn = orphan_burst_thread;
	targ.arg = 0;
	atomic_store(&orphan_burst_ready, 0);
	atomic_store(&orphan_burst_go, 0);
	for (unsigned int ithread = 0; ithread < THREADS; ++ithread)
		thread[ithread] = thread_run(&targ);
	while (atomic_load(&orphan_burst_ready) < THREADS)
		thread_yield();
	unsigned int walked_before = atomic_load(&rpmalloc_test_orphan_pass_walked);
	atomic_store(&orphan_burst_go, 1);
	for (unsigned int ithread = 0; ithread < THREADS; ++ithread)
		thread_join(thread[ithread]);
	unsigned int walked = atomic_load(&rpmalloc_test_orphan_pass_walked) - walked_before;
	orphan_delay_end();
	if (walked > (THREADS * 2)) {
		printf("Orphan passes of %u thread exits walked %u released heaps\n", (unsigned int)THREADS, walked);
		return test_fail("Orphan pass walked the heaps released within the orphan delay");
	}
	rpmalloc_finalize();
#endif
	printf("Orphan pass burst tests passed\n");
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
enum { ORPHAN_PAGES = 40, ORPHAN_BLOCKS_PER_PAGE = 18, ORPHAN_BLOCKS = ORPHAN_PAGES * ORPHAN_BLOCKS_PER_PAGE };
static void* orphan_block[ORPHAN_BLOCKS];
static int orphan_reused;
static atomic_int orphan_hold;
static long long orphan_reuse_counted;
static long long orphan_reuse_left;

//! Sum of the current allocation counters of the heap of the calling thread, -1 without statistics
static long long
orphan_thread_allocated(void) {
	rpmalloc_thread_statistics_t stats;
	rpmalloc_thread_statistics(&stats);
	long long current = 0, total = 0;
	for (unsigned int i = 0; i < 128; ++i) {
		current += (long long)(int32_t)stats.size_use[i].alloc_current;
		total += (long long)stats.size_use[i].alloc_total;
	}
	return total ? current : -1;
}

static void
orphan_alloc_thread(void* arg) {
	(void)sizeof(arg);
	for (unsigned int i = 0; i < ORPHAN_BLOCKS; ++i) {
		orphan_block[i] = rpmalloc(3500);
		if (!orphan_block[i])
			thread_exit(1);
		memset(orphan_block[i], 0xcd, 3500);
	}
	for (unsigned int i = 0; i < ORPHAN_BLOCKS; i += 2) {
		rpfree(orphan_block[i]);
		orphan_block[i] = 0;
	}
	thread_exit(0);
}

static void
orphan_hold_thread(void* arg) {
	(void)sizeof(arg);
	rpfree(rpmalloc(16));
	atomic_store(&orphan_hold, 2);
	while (atomic_load(&orphan_hold))
		thread_sleep(1);
	thread_exit(0);
}

//! Start a thread holding a heap until orphan_hold is cleared. Returns once it has the heap, or it could start late
//  and take over the heap another thread released
static uintptr_t
orphan_hold_begin(void) {
	atomic_store(&orphan_hold, 1);
	thread_arg hold_arg;
	hold_arg.fn = orphan_hold_thread;
	hold_arg.arg = 0;
	uintptr_t hold = thread_run(&hold_arg);
	while (atomic_load(&orphan_hold) != 2)
		thread_sleep(1);
	return hold;
}

static void
orphan_release_thread(void* arg) {
	(void)sizeof(arg);
	rpfree(rpmalloc(16));
	thread_exit(0);
}

static void
orphan_reuse_thread(void* arg) {
	(void)sizeof(arg);
	static void* block[ORPHAN_BLOCKS];
	rpfree(rpmalloc(16));
	int counted = (orphan_thread_allocated() >= 0);
	for (unsigned int i = 0; i < ORPHAN_BLOCKS; ++i) {
		block[i] = rpmalloc(3500);
		if (!block[i])
			thread_exit(1);
		memset(block[i], 0xab, 3500);
		uintptr_t page = (uintptr_t)block[i] & ~(uintptr_t)(64 * 1024 - 1);
		for (unsigned int iorphan = 1; iorphan < ORPHAN_BLOCKS; iorphan += 2)
			orphan_reused |= (((uintptr_t)orphan_block[iorphan] & ~(uintptr_t)(64 * 1024 - 1)) == page);
	}
	// The blocks left in the pages the heap reused are counted as allocated by the heap, which counts their frees
	// when another thread frees them. That holds for orphan pages it took and for the pages of a released heap it
	// took over before the heap was orphaned, as when the release of another thread had not yet put a heap above it
	orphan_reuse_left = 0;
	for (unsigned int iorphan = 1; iorphan < ORPHAN_BLOCKS; iorphan += 2) {
		uintptr_t page = (uintptr_t)orphan_block[iorphan] & ~(uintptr_t)(64 * 1024 - 1);
		for (unsigned int i = 0; i < ORPHAN_BLOCKS; ++i) {
			if (((uintptr_t)block[i] & ~(uintptr_t)(64 * 1024 - 1)) == page) {
				++orphan_reuse_left;
				break;
			}
		}
	}
	for (unsigned int i = 0; i < ORPHAN_BLOCKS; ++i)
		rpfree(block[i]);
	orphan_reuse_counted = counted ? orphan_thread_allocated() : -1;
	thread_exit(0);
}

static int
test_orphan_pages(void) {
	// The partly used pages of a heap left in the queue of released heaps for the orphan delay are handed to the
	// orphan lists by the next heap release. Another thread takes them for blocks of the size class before it takes
	// new pages, and the blocks left in them are freed into them from a third thread
	test_initialize_unmapped();
	unsigned int orphan_wait = orphan_delay_begin(20);
	orphan_reused = 0;
	// A second thread holds a heap until the allocating thread has released its heap, then releases its heap on
	// top of it, so the heap of the allocating thread stays below in the queue
	uintptr_t hold = orphan_hold_begin();
	thread_arg targ;
	targ.fn = orphan_alloc_thread;
	targ.arg = 0;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Allocation thread failed");
	atomic_store(&orphan_hold, 0);
	if (thread_join(hold) != 0)
		return test_fail("Hold thread failed");
	thread_sleep(orphan_wait);
	targ.fn = orphan_release_thread;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Release thread failed");
	targ.fn = orphan_reuse_thread;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Reuse thread failed");
	for (unsigned int i = 1; i < ORPHAN_BLOCKS; i += 2) {
		unsigned char* ptr = orphan_block[i];
		for (size_t ibyte = 0; ibyte < 3500; ++ibyte) {
			if (ptr[ibyte] != 0xcd)
				return test_fail("Block of an orphan page overwritten");
		}
		rpfree(ptr);
	}
	orphan_delay_end();
	if (!orphan_reused)
		return test_fail("Partly used pages of a released heap not reused by another thread");
	if ((orphan_reuse_counted >= 0) && (orphan_reuse_counted != orphan_reuse_left)) {
		fprintf(stderr, "Blocks counted %lld, left in the reused pages %lld\n", orphan_reuse_counted,
		        orphan_reuse_left);
		return test_fail("Allocation counters of a heap taking orphan pages do not count the blocks left in them");
	}

	rpmalloc_finalize();
	printf("Orphan page tests passed\n");
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
static void
orphan_heap_alloc_thread(void* arg) {
	void* block = rpmalloc(64);
	int failed = !block || (rpmalloc_get_heap_for_ptr(block) == arg);
	rpfree(block);
	thread_exit(failed ? 1 : 0);
}
#endif

static int
test_orphan_heap_calls(void) {
	// rpmalloc_get_heap_for_ptr returns the internal orphan heap for a block of an exited thread whose pages are
	// orphaned. The heap calls ignore it: released, it became the heap of the next thread, whose allocations all
	// failed. The blocks left in the orphan pages stay intact
#if RPMALLOC_FIRST_CLASS_HEAPS
	test_initialize_unmapped();
	unsigned int orphan_wait = orphan_delay_begin(20);
	uintptr_t hold = orphan_hold_begin();
	thread_arg targ;
	targ.fn = orphan_alloc_thread;
	targ.arg = 0;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Allocation thread failed");
	rpmalloc_heap_t* released = rpmalloc_get_heap_for_ptr(orphan_block[1]);
	atomic_store(&orphan_hold, 0);
	if (thread_join(hold) != 0)
		return test_fail("Hold thread failed");
	thread_sleep(orphan_wait);
	targ.fn = orphan_release_thread;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Release thread failed");
	rpmalloc_heap_t* orphan = rpmalloc_get_heap_for_ptr(orphan_block[1]);
	if (!orphan || (orphan == released))
		return test_fail("Pages of an exited thread not orphaned");

	targ.fn = orphan_heap_alloc_thread;
	targ.arg = orphan;
	rpmalloc_heap_release(orphan);
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Thread allocation failed after releasing the orphan heap");
	rpmalloc_heap_free_all(orphan);
	rpmalloc_heap_reset(orphan);
	rpmalloc_heap_thread_set_current(orphan);
	void* block = rpmalloc(64);
	if (!block || (rpmalloc_get_heap_for_ptr(block) == orphan))
		return test_fail("Orphan heap set as the heap of a thread");
	rpfree(block);
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Thread allocation failed after heap calls on the orphan heap");
	for (unsigned int i = 1; i < ORPHAN_BLOCKS; i += 2) {
		unsigned char* ptr = orphan_block[i];
		for (size_t ibyte = 0; ibyte < 3500; ibyte += 7) {
			if (ptr[ibyte] != 0xcd)
				return test_fail("Block of an orphan page overwritten");
		}
		rpfree(ptr);
	}
	orphan_delay_end();
	rpmalloc_finalize();
	printf("Orphan heap call tests passed\n");
#endif
	return 0;
}

static int orphan_refill_own_first;

static void
orphan_refill_thread(void* arg) {
	(void)sizeof(arg);
	static void* block[ORPHAN_BLOCKS];
	// Free pages of the small page type through blocks of another size class, so the heap has free pages of its
	// own when it first needs a page for the size class of the orphan pages
	enum { FILL_BLOCKS = 3 * 32 };
	static void* fill[FILL_BLOCKS];
	for (unsigned int i = 0; i < FILL_BLOCKS; ++i) {
		fill[i] = rpmalloc(2000);
		if (!fill[i])
			thread_exit(1);
	}
	for (unsigned int i = 0; i < FILL_BLOCKS; ++i)
		rpfree(fill[i]);
	for (unsigned int i = 0; i < ORPHAN_BLOCKS; ++i) {
		block[i] = rpmalloc(3500);
		if (!block[i])
			thread_exit(1);
		uintptr_t page = (uintptr_t)block[i] & ~(uintptr_t)(64 * 1024 - 1);
		int in_orphan = 0;
		for (unsigned int iorphan = 1; iorphan < ORPHAN_BLOCKS; iorphan += 2)
			in_orphan |= (((uintptr_t)orphan_block[iorphan] & ~(uintptr_t)(64 * 1024 - 1)) == page);
		if (!i)
			orphan_refill_own_first = !in_orphan;
		orphan_reused |= in_orphan;
	}
	for (unsigned int i = 0; i < ORPHAN_BLOCKS; ++i)
		rpfree(block[i]);
	thread_exit(0);
}

static int
test_orphan_refill_order(void) {
	// A heap needing a page takes its own free page before a partly used orphan page, which takes the orphan lock
	// and pulls in page structures other threads wrote. It takes the orphan pages once it has no free page
	test_initialize_unmapped();
	unsigned int orphan_wait = orphan_delay_begin(20);
	orphan_reused = 0;
	orphan_refill_own_first = 0;
	uintptr_t hold = orphan_hold_begin();
	thread_arg targ;
	targ.fn = orphan_alloc_thread;
	targ.arg = 0;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Allocation thread failed");
	atomic_store(&orphan_hold, 0);
	if (thread_join(hold) != 0)
		return test_fail("Hold thread failed");
	thread_sleep(orphan_wait);
	targ.fn = orphan_release_thread;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Release thread failed");
	targ.fn = orphan_refill_thread;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Refill thread failed");
	for (unsigned int i = 1; i < ORPHAN_BLOCKS; i += 2)
		rpfree(orphan_block[i]);
	orphan_delay_end();
	if (!orphan_reused)
		return test_fail("Partly used pages of a released heap not reused by another thread");
	if (!orphan_refill_own_first)
		return test_fail("Heap took an orphan page before its own free page");

	rpmalloc_finalize();
	printf("Orphan refill order tests passed\n");
	return 0;
}

static void* orphan_region_block[2];
static atomic_int orphan_region_step;

static void
orphan_region_first_thread(void* arg) {
	(void)sizeof(arg);
	orphan_region_block[0] = rpmalloc(3500);
	atomic_store(&orphan_region_step, 1);
	while (atomic_load(&orphan_region_step) != 2)
		thread_sleep(1);
	rpfree(orphan_region_block[0]);
	thread_exit(orphan_region_block[0] ? 0 : 1);
}

static void
orphan_region_second_thread(void* arg) {
	(void)sizeof(arg);
	orphan_region_block[1] = rpmalloc(3500);
	rpfree(orphan_region_block[1]);
	thread_exit(orphan_region_block[1] ? 0 : 1);
}

//! Get the orphan page of the given block, or zero if the block is in none of the orphan pages
static uintptr_t
orphan_region_page(void* block) {
	uintptr_t page = (uintptr_t)block & ~(uintptr_t)(64 * 1024 - 1);
	for (unsigned int iorphan = 1; iorphan < ORPHAN_BLOCKS; iorphan += 2) {
		if (((uintptr_t)orphan_block[iorphan] & ~(uintptr_t)(64 * 1024 - 1)) == page)
			return page;
	}
	return 0;
}

static int
test_orphan_region(void) {
	// A heap taking an orphan page takes the other orphan pages of its span region along, so the orphan pages of a
	// released heap are not spread one at a time over the heaps of the running threads. The 40 orphan pages of the
	// allocating thread are consecutive pages of its span, in one region, and a second thread running at the same
	// time as the first one takes none of them
	test_initialize_unmapped();
	unsigned int orphan_wait = orphan_delay_begin(20);
	atomic_store(&orphan_region_step, 0);
	uintptr_t hold = orphan_hold_begin();
	thread_arg targ;
	targ.fn = orphan_alloc_thread;
	targ.arg = 0;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Allocation thread failed");
	atomic_store(&orphan_hold, 0);
	if (thread_join(hold) != 0)
		return test_fail("Hold thread failed");
	thread_sleep(orphan_wait);
	targ.fn = orphan_release_thread;
	if (thread_join(thread_run(&targ)) != 0)
		return test_fail("Release thread failed");
	thread_arg first_arg;
	first_arg.fn = orphan_region_first_thread;
	first_arg.arg = 0;
	uintptr_t first = thread_run(&first_arg);
	while (!atomic_load(&orphan_region_step))
		thread_sleep(1);
	targ.fn = orphan_region_second_thread;
	int second_failed = (thread_join(thread_run(&targ)) != 0);
	atomic_store(&orphan_region_step, 2);
	if ((thread_join(first) != 0) || second_failed)
		return test_fail("Region thread failed");
	uintptr_t first_page = orphan_region_page(orphan_region_block[0]);
	uintptr_t second_page = orphan_region_page(orphan_region_block[1]);
	for (unsigned int i = 1; i < ORPHAN_BLOCKS; i += 2)
		rpfree(orphan_block[i]);
	orphan_delay_end();
	if (!first_page)
		return test_fail("Thread did not take an orphan page");
	if (second_page)
		return test_fail("Orphan pages of one region taken by heaps of two threads");

	rpmalloc_finalize();
	printf("Orphan region tests passed\n");
	return 0;
}

// The orphan sequence tests drive worker threads step by step. A worker takes a heap of its own when it starts, runs
// the steps the test thread gives it one at a time, and releases its heap when it is stopped
typedef struct orphan_worker_t {
	void (*fn)(void*);
	void* arg;
	atomic_uint start;
	atomic_uint done;
	atomic_int quit;
	uintptr_t thread;
	thread_arg targ;
} orphan_worker_t;

static void
orphan_worker_thread(void* arg) {
	orphan_worker_t* worker = arg;
	rpfree(rpmalloc(16));
	unsigned int seen = atomic_load(&worker->start);
	atomic_store(&worker->done, seen);
	while (1) {
		unsigned int start = atomic_load(&worker->start);
		if (start == seen) {
			if (atomic_load(&worker->quit))
				break;
			thread_yield();
			continue;
		}
		worker->fn(worker->arg);
		seen = start;
		atomic_store(&worker->done, seen);
	}
	thread_exit(0);
}

static void
orphan_worker_start(orphan_worker_t* worker) {
	atomic_store(&worker->start, 1);
	atomic_store(&worker->done, 0);
	atomic_store(&worker->quit, 0);
	worker->targ.fn = orphan_worker_thread;
	worker->targ.arg = worker;
	worker->thread = thread_run(&worker->targ);
	while (atomic_load(&worker->done) != 1)
		thread_yield();
}

//! Start a step on the worker without waiting for it
static void
orphan_worker_step(orphan_worker_t* worker, void (*fn)(void*), void* arg) {
	worker->fn = fn;
	worker->arg = arg;
	atomic_store(&worker->start, atomic_load(&worker->start) + 1);
}

static void
orphan_worker_wait(orphan_worker_t* worker) {
	while (atomic_load(&worker->done) != atomic_load(&worker->start))
		thread_yield();
}

static void
orphan_worker_run(orphan_worker_t* worker, void (*fn)(void*), void* arg) {
	orphan_worker_step(worker, fn, arg);
	orphan_worker_wait(worker);
}

//! Stop the worker, its thread exits and releases its heap
static void
orphan_worker_stop(orphan_worker_t* worker) {
	atomic_store(&worker->quit, 1);
	thread_join(worker->thread);
}

enum { ORPHAN_STEP_BLOCKS = 2048 };

typedef struct orphan_alloc_t {
	void* block[ORPHAN_STEP_BLOCKS];
	size_t size;
	unsigned int count;
	//! Number of blocks to allocate, or zero to allocate until a block is in another page than the first
	unsigned int alloc;
	unsigned char fill;
} orphan_alloc_t;

//! Page of a block, of the small page type up to 4KiB and of the medium-small type above
static uintptr_t
orphan_page(const void* block, size_t size) {
	return (uintptr_t)block & ~(uintptr_t)(((size > 4096) ? 1024 : 64) * 1024 - 1);
}

static void
orphan_step_alloc(void* arg) {
	orphan_alloc_t* alloc = arg;
	unsigned int end = alloc->alloc ? (alloc->count + alloc->alloc) : ORPHAN_STEP_BLOCKS;
	while (alloc->count < end) {
		void* block = rpmalloc(alloc->size);
		if (!block)
			break;
		memset(block, alloc->fill, alloc->size);
		alloc->block[alloc->count++] = block;
		if (!alloc->alloc && (orphan_page(block, alloc->size) != orphan_page(alloc->block[0], alloc->size)))
			break;
	}
}

static void
orphan_step_free_all(void* arg) {
	orphan_alloc_t* alloc = arg;
	for (unsigned int i = 0; i < alloc->count; ++i)
		rpfree(alloc->block[i]);
	alloc->count = 0;
}

static int
orphan_alloc_check(const orphan_alloc_t* alloc, unsigned int first) {
	for (unsigned int i = first; i < alloc->count; ++i) {
		const unsigned char* data = alloc->block[i];
		for (size_t ibyte = 0; ibyte < alloc->size; ibyte += 61) {
			if (data[ibyte] != alloc->fill)
				return -1;
		}
	}
	return 0;
}

static int
test_orphan_free_pages(void) {
	// The free pages of a heap left in the queue of released heaps for the orphan delay are handed to the empty
	// orphan pages and decommitted, and another thread takes them for blocks of another size class of the page type
	// before it takes new pages
	test_initialize_unmapped();
	unsigned int orphan_wait = orphan_delay_begin(20);
	static orphan_worker_t hold, owner, reuse;
	static orphan_alloc_t freed, other;
	orphan_worker_start(&hold);
	orphan_worker_start(&owner);
	// Eight pages of 3000 byte blocks, all freed, leave seven free pages and the last available page of the class.
	// Blocks of 1200 bytes for four pages then take them
	freed.size = 3000;
	freed.count = 0;
	freed.alloc = 8 * (64 * 1024 / 3000);
	freed.fill = 0x3c;
	orphan_worker_run(&owner, orphan_step_alloc, &freed);
	if (freed.count != freed.alloc)
		return test_fail("Allocation failed");
	uintptr_t freed_page[8 * (64 * 1024 / 3000)];
	for (unsigned int i = 0; i < freed.count; ++i)
		freed_page[i] = pending_page(freed.block[i]);
	unsigned int freed_count = freed.count;
	orphan_worker_run(&owner, orphan_step_free_all, &freed);
	orphan_worker_stop(&owner);
	thread_sleep(orphan_wait);
	// The hold heap is released on top of the owner heap, whose release time is past the delay, and orphans it
	orphan_worker_stop(&hold);
	orphan_worker_start(&reuse);
	other.size = 1200;
	other.count = 0;
	other.alloc = 4 * (64 * 1024 / 1200);
	other.fill = 0x5a;
	orphan_worker_run(&reuse, orphan_step_alloc, &other);
	if (other.count != other.alloc)
		return test_fail("Allocation failed");
	unsigned int reused = 0;
	for (unsigned int i = 0; i < freed_count; i += 64 * 1024 / 3000) {
		for (unsigned int iother = 0; iother < other.count; ++iother) {
			if (pending_page(other.block[iother]) == freed_page[i]) {
				++reused;
				break;
			}
		}
	}
	if (orphan_alloc_check(&other, 0))
		return test_fail("Block content changed while live");
	orphan_worker_run(&reuse, orphan_step_free_all, &other);
	orphan_worker_stop(&reuse);
	orphan_delay_end();
	if (reused < 4)
		return test_fail("Free pages of a released heap not reused by another thread");

	rpmalloc_finalize();
	printf("Orphan free page tests passed\n");
	return 0;
}

#if RPMALLOC_TEST_YIELD_POINTS
static void
orphan_step_collect(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_collect();
}

static void
orphan_step_collect_unused(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_collect_unused();
}

static void
orphan_step_free(void* arg) {
	rpfree(arg);
	// The free waits in the thread free chain until a flush point, flush it to the page
	rpmalloc_thread_collect();
}

static int
orphan_alloc_has(const orphan_alloc_t* alloc, const void* block) {
	for (unsigned int i = 0; i < alloc->count; ++i) {
		if (alloc->block[i] == block)
			return 1;
	}
	return 0;
}

extern atomic_uint rpmalloc_test_heap_lock_busy;

//! Free a block into a full page of the released heap, pushed to the heap list at once, and chain a second block of
//  the page, then flush the chain with the flush held after it found the page full
static void
orphan_step_free_chain_held(void* arg) {
	void** block = arg;
	rpfree(block[0]);
	rpfree(block[1]);
	atomic_store(&rpmalloc_test_full_free_delay_ms, 400);
	rpmalloc_thread_collect();
}

enum { ORPHAN_WINDOW_TAKEN, ORPHAN_WINDOW_LATE, ORPHAN_WINDOW_OWNED, ORPHAN_WINDOW_CHAIN };

//! A thread freeing a block into a full page of an orphaned heap is held after it found the page full. In that window
//  another thread frees a block of the page, which orphans the page, and a thread takes the page from the orphan
//  list. The held block must be freed into the page, or the heap list of the heap that took it, and the thread must
//  allocate it again. With late, the taking thread fills the page again before the held block is freed. With owned it
//  does so too, and the held thread is held after it read the heap of the page, about to orphan it: the page must stay
//  a page of the heap that took it. With chain, the held thread flushes a chain of the page and the orphan pass of the
//  heap collects the block it pushed before and hands the page to the orphan list in the window
static int
orphan_full_window(int mode, int busy) {
	int late = (mode == ORPHAN_WINDOW_LATE) || (mode == ORPHAN_WINDOW_OWNED);
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t hold, producer, free_held, free_other, taker;
	static orphan_alloc_t produced, taken;
	orphan_worker_start(&free_held);
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	orphan_worker_start(&hold);
	orphan_worker_start(&producer);
	// The producer fills a page, which is flagged full when the next block is allocated from a new page
	produced.size = PENDING_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	unsigned int n = produced.count - 1;
	if ((n < 4) || (pending_page(produced.block[n]) == pending_page(produced.block[0])))
		return test_fail("Blocks of the size class not allocated page by page");
	uintptr_t page = pending_page(produced.block[0]);
	// The producer heap is released below the hold heap, whose release orphans it with the delay at zero
	orphan_worker_stop(&producer);
	if (mode == ORPHAN_WINDOW_CHAIN) {
		static void* chain[2];
		chain[0] = produced.block[0];
		chain[1] = produced.block[1];
		orphan_worker_step(&free_held, orphan_step_free_chain_held, chain);
		thread_sleep(100);
		orphan_worker_stop(&hold);
	} else {
		orphan_worker_stop(&hold);
		atomic_store((mode == ORPHAN_WINDOW_OWNED) ? &rpmalloc_test_orphan_full_delay_ms :
		                                             &rpmalloc_test_full_free_delay_ms,
		             400);
		orphan_worker_step(&free_held, orphan_step_free, produced.block[0]);
		thread_sleep(100);
		orphan_worker_run(&free_other, orphan_step_free, produced.block[1]);
	}
	taken.size = PENDING_SIZE;
	taken.count = 0;
	taken.fill = 0x77;
	if (late) {
		taken.alloc = 2;
		orphan_worker_run(&taker, orphan_step_alloc, &taken);
		if ((taken.count != 2) || (pending_page(taken.block[0]) != page))
			return test_fail("Orphaned full page not taken by another thread");
	}
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* taker_heap = late ? rpmalloc_get_heap_for_ptr(taken.block[0]) : 0;
#endif
	atomic_store(&rpmalloc_test_heap_lock_busy, busy);
	orphan_worker_wait(&free_held);
	atomic_store(&rpmalloc_test_heap_lock_busy, 0);
#if RPMALLOC_FIRST_CLASS_HEAPS
	if (late && (rpmalloc_get_heap_for_ptr(taken.block[0]) != taker_heap))
		return test_fail("Full page of a running heap taken from it by a free that read its former heap");
#endif
	taken.alloc = late ? n : (n + 1);
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	if (!orphan_alloc_has(&taken, produced.block[1]))
		return test_fail("Block freed into an orphaned full page not allocated again");
	if (!orphan_alloc_has(&taken, produced.block[0]))
		return test_fail("Block freed into a full page while the page was orphaned not allocated again");
	if (orphan_alloc_check(&produced, 2) || orphan_alloc_check(&taken, 0))
		return test_fail("Block content changed while live");
	// The pages taken from the orphan lists are pages of the taking heap. Once the other blocks are freed from this
	// thread they are queued to its pending list, the heap retires one and blocks of another size class reuse it
	uintptr_t next_page = pending_page(produced.block[n]);
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	for (unsigned int i = 2; i < produced.count; ++i)
		rpfree(produced.block[i]);
	rpmalloc_thread_collect();
	static orphan_alloc_t other;
	other.size = PENDING_OTHER_SIZE;
	other.count = 0;
	other.alloc = 2 * (64 * 1024 / PENDING_OTHER_SIZE) + 2;
	other.fill = 0x11;
	orphan_worker_run(&taker, orphan_step_collect, 0);
	orphan_worker_run(&taker, orphan_step_alloc, &other);
	int reused = 0;
	for (unsigned int i = 0; i < other.count; ++i)
		reused |= (pending_page(other.block[i]) == page) || (pending_page(other.block[i]) == next_page);
	orphan_worker_run(&taker, orphan_step_free_all, &other);
	if (!reused)
		return test_fail("Page taken from the orphan lists not retired when its blocks were freed");
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_other);
	orphan_worker_stop(&free_held);
	orphan_delay_end();
	rpmalloc_finalize();
	return 0;
}

static void
orphan_step_free_three(void* arg) {
	void** block = arg;
	for (unsigned int i = 0; i < 3; ++i)
		rpfree(block[i]);
}

static void
orphan_step_flush_held(void* arg) {
	(void)sizeof(arg);
	atomic_store(&rpmalloc_test_orphan_full_delay_ms, 400);
	rpmalloc_thread_collect();
}

//! The window of orphan_full_window with owned, for a thread flushing a chain of blocks. The chain must be started
//  while the heap of the page is in use, or the first free orphans the page, so the page passes through a second heap:
//  the thread frees three blocks of the full page, the first goes to the list of the heap and the others are chained,
//  the heap is orphaned, which collects the first, and another thread takes the page, fills it and exits. Its flush is
//  then held before it orphans the page of that heap, while the page is orphaned by another free, taken and filled
static int
orphan_full_window_chain_owned(void) {
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t free_held, free_other, taker, middle, producer;
	static orphan_alloc_t produced, filled, taken;
	orphan_worker_start(&free_held);
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	orphan_worker_start(&middle);
	orphan_worker_start(&producer);
	produced.size = PENDING_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	unsigned int n = produced.count - 1;
	uintptr_t page = pending_page(produced.block[0]);
	static void* chain[3];
	memcpy(chain, produced.block, sizeof(chain));
	orphan_worker_run(&free_held, orphan_step_free_three, chain);
	orphan_worker_stop(&producer);
	filled.size = PENDING_SIZE;
	filled.count = 0;
	filled.alloc = 2;
	filled.fill = 0x33;
	orphan_worker_run(&middle, orphan_step_alloc, &filled);
	if ((filled.count != 2) || (filled.block[0] != chain[0]))
		return test_fail("Orphaned page not taken by another thread");
	orphan_worker_stop(&middle);
	orphan_worker_step(&free_held, orphan_step_flush_held, 0);
	thread_sleep(100);
	orphan_worker_run(&free_other, orphan_step_free, produced.block[3]);
	taken.size = PENDING_SIZE;
	taken.count = 0;
	taken.alloc = 2;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	if ((taken.count != 2) || (pending_page(taken.block[0]) != page))
		return test_fail("Orphaned full page not taken by another thread");
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* taker_heap = rpmalloc_get_heap_for_ptr(taken.block[0]);
#endif
	orphan_worker_wait(&free_held);
#if RPMALLOC_FIRST_CLASS_HEAPS
	if (rpmalloc_get_heap_for_ptr(taken.block[0]) != taker_heap)
		return test_fail("Full page of a running heap taken from it by a flush that read its former heap");
#endif
	taken.alloc = 2 * n;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	if (!orphan_alloc_has(&taken, chain[1]) || !orphan_alloc_has(&taken, chain[2]))
		return test_fail("Chain flushed to a page while it was orphaned not allocated again");
	if (orphan_alloc_check(&produced, 4) || orphan_alloc_check(&filled, 0) || orphan_alloc_check(&taken, 0))
		return test_fail("Block content changed while live");
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	for (unsigned int i = 4; i < produced.count; ++i)
		rpfree(produced.block[i]);
	for (unsigned int i = 0; i < filled.count; ++i)
		rpfree(filled.block[i]);
	rpmalloc_thread_collect();
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_other);
	orphan_worker_stop(&free_held);
	orphan_delay_end();
	rpmalloc_finalize();
	return 0;
}

static int
test_orphan_full_window(void) {
	// The last one has the heap lock held by another thread when the held free finds the page taken
	if (orphan_full_window(ORPHAN_WINDOW_TAKEN, 0) || orphan_full_window(ORPHAN_WINDOW_LATE, 0) ||
	    orphan_full_window(ORPHAN_WINDOW_OWNED, 0) || orphan_full_window(ORPHAN_WINDOW_CHAIN, 0) ||
	    orphan_full_window_chain_owned() || orphan_full_window(ORPHAN_WINDOW_OWNED, 1))
		return -1;
	printf("Orphan full page window tests passed\n");
	return 0;
}

extern atomic_uint rpmalloc_test_full_push_hold;

enum { ORPHAN_PUSH_USED, ORPHAN_PUSH_CHAIN, ORPHAN_PUSH_ADOPTED };

//! A thread freeing a block into a full page of a heap in use is held before it pushes the block to the list of the
//  heap, and the heap is released and orphaned meanwhile. The page must be handed to the orphan lists once the block is
//  pushed, for another thread to allocate the block. With chain the thread flushes a chain of blocks of the page. With
//  adopted the heap was orphaned when the free read its flag, a thread adopts it before the free has the heap lock and
//  exits again while the free is held before the push. If that thread is not started in time the free orphans the page
//  and is not held. Returns -1 if failed and 1 if the free was not held
static int
orphan_full_push(int mode) {
	const int adopted = (mode == ORPHAN_PUSH_ADOPTED);
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer, middle, free_held, taker;
	static orphan_alloc_t produced, small, taken;
	static void* freed[3];
	orphan_worker_start(&free_held);
	orphan_worker_start(&taker);
	orphan_worker_start(&producer);
	produced.size = PENDING_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	unsigned int n = produced.count - 1;
	if ((n < 4) || (pending_page(produced.block[n]) == pending_page(produced.block[0])))
		return test_fail("Blocks of the size class not allocated page by page");
	memcpy(freed, produced.block, sizeof(freed));
	unsigned int freed_count = 1;
	if (adopted) {
		orphan_worker_stop(&producer);
		atomic_store(&rpmalloc_test_orphan_full_delay_ms, 400);
	} else if (mode == ORPHAN_PUSH_CHAIN) {
		// The first of the blocks goes to the list of the heap and the others are chained until the thread collects
		orphan_worker_run(&free_held, orphan_step_free_three, freed);
		freed_count = 3;
	}
	atomic_store(&rpmalloc_test_full_push_hold, 1);
	orphan_worker_step(&free_held, (freed_count == 3) ? orphan_step_collect : orphan_step_free, freed[0]);
	if (adopted) {
		thread_sleep(100);
		orphan_worker_start(&middle);
		small.size = 64;
		small.count = 0;
		small.alloc = 1;
		small.fill = 0x33;
		orphan_worker_run(&middle, orphan_step_alloc, &small);
		orphan_worker_run(&middle, orphan_step_free_all, &small);
	}
	for (int iwait = 0; (atomic_load(&rpmalloc_test_full_push_hold) != 2) && (iwait < 2000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&rpmalloc_test_full_push_hold) == 2);
	orphan_worker_stop(adopted ? &middle : &producer);
	atomic_store(&rpmalloc_test_full_push_hold, 0);
	orphan_worker_wait(&free_held);
	// Take every free page there is, which page comes first depends on whether a sweep ran before
	taken.size = PENDING_SIZE;
	taken.count = 0;
	taken.alloc = ORPHAN_STEP_BLOCKS;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	for (unsigned int i = 0; i < freed_count; ++i) {
		if (!orphan_alloc_has(&taken, freed[i]))
			return test_fail("Block pushed to the list of a heap orphaned meanwhile not allocated again");
	}
	if (orphan_alloc_check(&produced, freed_count) || orphan_alloc_check(&taken, 0))
		return test_fail("Block content changed while live");
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	for (unsigned int i = freed_count; i < produced.count; ++i)
		rpfree(produced.block[i]);
	rpmalloc_thread_collect();
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_held);
	orphan_delay_end();
	rpmalloc_finalize();
	return held ? 0 : 1;
}

static int
test_orphan_full_push(void) {
	for (int mode = ORPHAN_PUSH_USED; mode <= ORPHAN_PUSH_ADOPTED; ++mode) {
		int result = 1;
		for (int iround = 0; (iround < 10) && (result > 0); ++iround)
			result = orphan_full_push(mode);
		if (result)
			return (result < 0) ? -1 : test_fail("Free into a full page of an orphaned heap not held");
	}
	printf("Orphan full page push tests passed\n");
	return 0;
}

extern atomic_uint rpmalloc_test_orphan_pass_hold;
extern atomic_uint rpmalloc_test_orphan_flag_hold;

// Blocks of this size are initialized one at a time, the only block allocated from a page is its only used block
enum { PASS_SIZE = 10000 };

static int
test_orphan_pass_held(void) {
	// The orphan pass collects the blocks other threads freed into a released heap, which can take long, without the
	// heap lock: while a pass is held in it, a thread starts and exits, with another heap than the one in the pass. The
	// blocks of a full page of the heap freed in that time, after the pass collected the heap, are freed into the page
	// again, which other threads then take. The only block of the last page, with room for more, is freed too, which
	// queues the page to the heap: the pass empties it, for any thread and size class
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer, started, free_other, taker;
	static orphan_alloc_t produced, taken, other;
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	orphan_worker_start(&producer);
	produced.size = PASS_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	unsigned int n = produced.count - 1;
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpmalloc_heap_t* pass_heap = rpmalloc_get_heap_for_ptr(produced.block[0]);
#endif
	if ((n < 4) || (orphan_page(produced.block[n], PASS_SIZE) == orphan_page(produced.block[0], PASS_SIZE)))
		return test_fail("Blocks of the size class not allocated page by page");
	// With the delay at zero the release of the heap orphans it
	atomic_store(&rpmalloc_test_orphan_pass_hold, 1);
	atomic_store(&producer.quit, 1);
	for (int iwait = 0; (atomic_load(&rpmalloc_test_orphan_pass_hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&rpmalloc_test_orphan_pass_hold) == 2);
	uintptr_t last_page = orphan_page(produced.block[n], PASS_SIZE);
	orphan_worker_run(&free_other, orphan_step_free, produced.block[n]);
	produced.count = n;
	static void* freed[ORPHAN_STEP_BLOCKS];
	memcpy(freed, produced.block, n * sizeof(void*));
	orphan_worker_run(&free_other, orphan_step_free_all, &produced);
	orphan_worker_run(&free_other, orphan_step_collect, 0);
	orphan_worker_start(&started);
	other.size = 64;
	other.count = 0;
	other.alloc = 1;
	other.fill = 0x11;
	orphan_worker_run(&started, orphan_step_alloc, &other);
	int adopted = 0;
#if RPMALLOC_FIRST_CLASS_HEAPS
	adopted = (rpmalloc_get_heap_for_ptr(other.block[0]) == pass_heap);
#endif
	orphan_worker_run(&started, orphan_step_free_all, &other);
	orphan_worker_stop(&started);
	int still_held = (atomic_load(&rpmalloc_test_orphan_pass_hold) == 2);
	atomic_store(&rpmalloc_test_orphan_pass_hold, 0);
	thread_join(producer.thread);
	if (!held)
		return test_fail("Orphan pass of a heap release not held");
	if (adopted)
		return test_fail("Thread adopted a heap during its orphan pass");
	if (!still_held)
		return test_fail("Thread start or exit waited for an orphan pass");
	// Take every free page there is, which page comes first depends on whether a sweep ran before
	taken.size = PASS_SIZE;
	taken.count = 0;
	taken.alloc = ORPHAN_STEP_BLOCKS;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	for (unsigned int i = 0; i < n; ++i) {
		if (!orphan_alloc_has(&taken, freed[i]))
			return test_fail("Block freed into a heap during its orphan pass not allocated again");
	}
	if (orphan_alloc_check(&taken, 0))
		return test_fail("Block content changed while live");
	int reused = 0;
	for (unsigned int i = 0; i < taken.count; ++i)
		reused |= (orphan_page(taken.block[i], PASS_SIZE) == last_page);
	if (!reused)
		return test_fail("Page emptied during the orphan pass of its heap not used again");
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	printf("Orphan pass hold tests passed\n");
	return 0;
}

//! A free flags a page of a heap queued and is held before it pushes the page to the list of the heap, while the heap
//  is released and the orphan pass leaves the page with it. The push comes after the pass flagged the heap orphaned or,
//  with late, after it looked at the list and before it flagged the heap. The page is handed over by the heap release
//  or by the next collect of the unused memory
static int
orphan_pass_queued(int late) {
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer, free_held, free_other, taker;
	static orphan_alloc_t produced, taken;
	orphan_worker_start(&free_held);
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	orphan_worker_start(&producer);
	produced.size = PASS_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	unsigned int n = produced.count - 1;
	uintptr_t last_page = orphan_page(produced.block[n], PASS_SIZE);
	int held = 1;
	atomic_store(&rpmalloc_test_pending_push_delay_ms, 400);
	orphan_worker_step(&free_held, orphan_step_free, produced.block[n]);
	for (int iwait = 0; atomic_load(&rpmalloc_test_pending_push_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	if (late) {
		atomic_store(&rpmalloc_test_orphan_flag_hold, 1);
		atomic_store(&producer.quit, 1);
		for (int iwait = 0; (atomic_load(&rpmalloc_test_orphan_flag_hold) != 2) && (iwait < 5000); ++iwait)
			thread_sleep(1);
		orphan_worker_wait(&free_held);
		held = (atomic_load(&rpmalloc_test_orphan_flag_hold) == 2);
		atomic_store(&rpmalloc_test_orphan_flag_hold, 0);
		thread_join(producer.thread);
	} else {
		orphan_worker_stop(&producer);
		orphan_worker_wait(&free_held);
	}
	if (!held)
		return test_fail("Orphan pass of a heap release not held");
	orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
	taken.size = PASS_SIZE;
	taken.count = 0;
	taken.alloc = ORPHAN_STEP_BLOCKS;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	int reused = 0;
	for (unsigned int i = 0; i < taken.count; ++i)
		reused |= (orphan_page(taken.block[i], PASS_SIZE) == last_page);
	if (!reused)
		return test_fail("Page queued to a heap after its orphan pass not used again");
	produced.count = n;
	if (orphan_alloc_check(&produced, 0) || orphan_alloc_check(&taken, 0))
		return test_fail("Block content changed while live");
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	orphan_worker_run(&free_other, orphan_step_free_all, &produced);
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_held);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	return 0;
}

static int
test_orphan_pass_queued(void) {
	if (orphan_pass_queued(0) || orphan_pass_queued(1))
		return -1;
	printf("Orphan pass queued page tests passed\n");
	return 0;
}

extern atomic_uint rpmalloc_test_heap_lock_hold;

//! Wait for a hold point to be reached
static int
orphan_hold_wait(atomic_uint* hold) {
	for (int iwait = 0; (atomic_load(hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	return (atomic_load(hold) == 2);
}

//! Another pass goes over an orphaned heap, for a page queued to it late, run by a call collecting memory. Another
//  thread takes the heap lock and keeps it before the pass ends. The call returns all the same. Returns 1 if the
//  threads were not held where they should be
static int
orphan_pass_end(void) {
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer, holder, free_held, free_other;
	static orphan_alloc_t produced;
	orphan_worker_start(&free_held);
	orphan_worker_start(&free_other);
	orphan_worker_start(&holder);
	orphan_worker_start(&producer);
	produced.size = PASS_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	atomic_store(&rpmalloc_test_pending_push_delay_ms, 400);
	orphan_worker_step(&free_held, orphan_step_free, produced.block[--produced.count]);
	for (int iwait = 0; atomic_load(&rpmalloc_test_pending_push_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	orphan_worker_stop(&producer);
	atomic_store(&rpmalloc_test_orphan_flag_hold, 1);
	// The pass is run by the collect of this step or of the next one
	thread_sleep(500);
	orphan_worker_step(&free_other, orphan_step_collect_unused, 0);
	int held = orphan_hold_wait(&rpmalloc_test_orphan_flag_hold);
	atomic_store(&rpmalloc_test_heap_lock_hold, held);
	atomic_store(&holder.quit, 1);
	held = held && orphan_hold_wait(&rpmalloc_test_heap_lock_hold);
	atomic_store(&rpmalloc_test_orphan_flag_hold, 0);
	for (int iwait = 0; ((atomic_load(&free_held.done) != atomic_load(&free_held.start)) ||
	                     (atomic_load(&free_other.done) != atomic_load(&free_other.start))) &&
	                    (iwait < 5000);
	     ++iwait)
		thread_sleep(1);
	int still_held = (atomic_load(&rpmalloc_test_heap_lock_hold) == 2);
	int returned = (atomic_load(&free_held.done) == atomic_load(&free_held.start)) &&
	               (atomic_load(&free_other.done) == atomic_load(&free_other.start));
	atomic_store(&rpmalloc_test_heap_lock_hold, 0);
	thread_join(holder.thread);
	orphan_worker_wait(&free_held);
	orphan_worker_wait(&free_other);
	orphan_worker_run(&free_other, orphan_step_free_all, &produced);
	orphan_worker_stop(&free_held);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (held && still_held && !returned)
		return test_fail("Collect waited for a thread holding the heap lock to end an orphan pass");
	return !held || !still_held;
}

extern atomic_uint rpmalloc_test_full_kept_hold;

//! A free finds a full page queued to its orphaned heap, where it stays, and is held before it pushes the block to the
//  list of the heap. The page gets to the pending list only then, and another pass hands it over. The block pushed
//  after that is found all the same. Returns 1 if the threads were not held where they should be
static int
orphan_pass_kept(void) {
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer, free_queued, free_held, free_other, taker;
	static orphan_alloc_t first, produced, taken;
	orphan_worker_start(&free_queued);
	orphan_worker_start(&free_held);
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	orphan_worker_start(&producer);
	first.size = PASS_SIZE;
	first.count = 0;
	first.alloc = 1;
	first.fill = 0x33;
	orphan_worker_run(&producer, orphan_step_alloc, &first);
	// Frees the only used block of the page, which queues the page, and is held before the push
	atomic_store(&rpmalloc_test_pending_push_delay_ms, 1000);
	orphan_worker_step(&free_queued, orphan_step_free, first.block[0]);
	for (int iwait = 0; atomic_load(&rpmalloc_test_pending_push_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	// The owner fills the queued page and leaves it full
	produced.size = PASS_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	orphan_worker_stop(&producer);
	atomic_store(&rpmalloc_test_full_kept_hold, 1);
	void* kept = produced.block[1];
	orphan_worker_step(&free_held, orphan_step_free, kept);
	int held = 0;
	while (!held && (atomic_load(&free_held.done) != atomic_load(&free_held.start))) {
		held = (atomic_load(&rpmalloc_test_full_kept_hold) == 2);
		thread_sleep(1);
	}
	orphan_worker_wait(&free_queued);
	orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
	atomic_store(&rpmalloc_test_full_kept_hold, 0);
	orphan_worker_wait(&free_held);
	produced.block[1] = produced.block[--produced.count];
	orphan_worker_run(&free_other, orphan_step_free_all, &produced);
	orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
	orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
	taken.size = PASS_SIZE;
	taken.count = 0;
	taken.alloc = ORPHAN_STEP_BLOCKS;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	int found = orphan_alloc_has(&taken, kept);
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_queued);
	orphan_worker_stop(&free_held);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (!found)
		return test_fail("Block freed into a queued full page of an orphaned heap not allocated again");
	return !held;
}

extern atomic_uint rpmalloc_test_free_flushed;

//! Many blocks are freed into a heap while a pass is on it, and wait in its list as the pass ends, while it frees those
//  of another heap again. One more free then does not free them all. The block it freed is found all the same
static int
orphan_pass_pile(void) {
	test_initialize_unmapped();
	orphan_delay_begin(60000);
	static orphan_worker_t producer[2], releaser, free_other, free_held, taker;
	static orphan_alloc_t produced[2], freed, taken;
	orphan_worker_start(&free_other);
	orphan_worker_start(&free_held);
	orphan_worker_start(&taker);
	orphan_worker_start(&releaser);
	for (int iheap = 0; iheap < 2; ++iheap)
		orphan_worker_start(&producer[iheap]);
	for (int iheap = 0; iheap < 2; ++iheap) {
		produced[iheap].size = PASS_SIZE;
		produced[iheap].count = 0;
		produced[iheap].alloc = 0;
		produced[iheap].fill = 0xcd;
		orphan_worker_run(&producer[iheap], orphan_step_alloc, &produced[iheap]);
	}
	// The pass takes the heaps in this order
	for (int iheap = 0; iheap < 2; ++iheap)
		orphan_worker_stop(&producer[iheap]);
	atomic_store(&rpmalloc_test_orphan_delay_ms, 0);
	atomic_store(&rpmalloc_test_orphan_flag_hold, 1);
	atomic_store(&releaser.quit, 1);
	int held = orphan_hold_wait(&rpmalloc_test_orphan_flag_hold);
	atomic_store(&rpmalloc_test_orphan_delay_ms, 60000);
	freed.count = 0;
	freed.block[freed.count++] = produced[0].block[0];
	for (unsigned int iblock = 1; iblock < 60; ++iblock)
		freed.block[freed.count++] = produced[1].block[iblock];
	orphan_worker_run(&free_other, orphan_step_free_all, &freed);
	orphan_worker_run(&free_other, orphan_step_collect, 0);
	atomic_store(&rpmalloc_test_free_flushed, 0);
	atomic_store(&rpmalloc_test_full_push_hold, 1);
	void* late = produced[1].block[0];
	orphan_worker_step(&free_held, orphan_step_free, late);
	held = orphan_hold_wait(&rpmalloc_test_full_push_hold) && held;
	// Holds the end of the pass at the block of the first heap
	atomic_store(&rpmalloc_test_full_free_delay_ms, 500);
	atomic_store(&rpmalloc_test_orphan_flag_hold, 0);
	for (int iwait = 0; atomic_load(&rpmalloc_test_full_free_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	atomic_store(&rpmalloc_test_full_push_hold, 0);
	orphan_worker_wait(&free_held);
	unsigned int flushed = atomic_load(&rpmalloc_test_free_flushed);
	atomic_store(&rpmalloc_test_full_free_delay_ms, 0);
	thread_join(releaser.thread);
	atomic_store(&rpmalloc_test_orphan_delay_ms, 0);
	orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
	taken.size = PASS_SIZE;
	taken.count = 0;
	taken.alloc = ORPHAN_STEP_BLOCKS;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	int found = orphan_alloc_has(&taken, late);
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	for (int iheap = 0; iheap < 2; ++iheap) {
		for (unsigned int iblock = iheap ? 60 : 1; iblock < produced[iheap].count; ++iblock)
			rpfree(produced[iheap].block[iblock]);
	}
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_held);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (!held)
		return 1;
	if (flushed > 10)
		return test_fail("One free freed all blocks waiting in the list of an orphaned heap again");
	if (!found)
		return test_fail("Block freed into a heap as its orphan pass ended not allocated again");
	return 0;
}

static int
test_orphan_pass_again(void) {
	int result = 1;
	for (int iround = 0; (iround < 10) && (result > 0); ++iround)
		result = orphan_pass_end();
	if (result)
		return (result < 0) ? -1 : test_fail("Second orphan pass of a heap not held");
	result = 1;
	for (int iround = 0; (iround < 10) && (result > 0); ++iround)
		result = orphan_pass_kept();
	if (result)
		return (result < 0) ? -1 : test_fail("Free into a queued full page of an orphaned heap not held");
	result = 1;
	for (int iround = 0; (iround < 10) && (result > 0); ++iround)
		result = orphan_pass_pile();
	if (result)
		return (result < 0) ? -1 : test_fail("Free into a heap during its orphan pass not held");
	printf("Second orphan pass tests passed\n");
	return 0;
}

extern atomic_uint rpmalloc_test_heap_lock_wait_ms;
extern atomic_uint rpmalloc_test_heap_lock_given_up;
extern atomic_uint rpmalloc_test_heap_lock_waited_out;

static void
orphan_step_free_flush(void* arg) {
	rpfree(arg);
	// Flushes the thread free chain without a collect, which gives up on the heap lock as well
	rpmalloc_thread_idle_begin();
	rpmalloc_thread_idle_end();
}

//! Frees into a full page of an orphaned heap wait for a thread holding the heap lock, here one releasing its heap.
//  Left in the list of the heap, a block kept the page from being emptied once the other blocks were freed, here to be
//  used for another size class. With bounded the first free gives up on the lock, and the ones after it do not wait at
//  all. The blocks they leave are freed again by the heap release that held it
static int
orphan_full_lock(int bounded) {
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer, holder, free_other, taker;
	static orphan_alloc_t produced, other;
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	orphan_worker_start(&holder);
	orphan_worker_start(&producer);
	produced.size = PENDING_SIZE;
	produced.count = 0;
	produced.alloc = 0;
	produced.fill = 0xcd;
	orphan_worker_run(&producer, orphan_step_alloc, &produced);
	uintptr_t page = pending_page(produced.block[0]);
	orphan_worker_stop(&producer);

	atomic_store(&rpmalloc_test_heap_lock_given_up, 0);
	atomic_store(&rpmalloc_test_heap_lock_waited_out, 0);
	unsigned int wait_ms = atomic_load(&rpmalloc_test_heap_lock_wait_ms);
	if (!bounded)
		atomic_store(&rpmalloc_test_heap_lock_wait_ms, 60000);
	atomic_store(&rpmalloc_test_heap_lock_hold, 1);
	atomic_store(&holder.quit, 1);
	for (int iwait = 0; (atomic_load(&rpmalloc_test_heap_lock_hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&rpmalloc_test_heap_lock_hold) == 2);
	const unsigned int freed = bounded ? 3 : 1;
	unsigned int waited_out = 0;
	if (bounded) {
		for (unsigned int i = 0; i < freed; ++i)
			orphan_worker_run(&free_other, orphan_step_free_flush, produced.block[i]);
		// Nor does a collect wait, which would free the blocks again
		orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
		waited_out = atomic_load(&rpmalloc_test_heap_lock_waited_out);
		held &= (atomic_load(&rpmalloc_test_heap_lock_hold) == 2);
	} else {
		orphan_worker_step(&free_other, orphan_step_free, produced.block[0]);
		thread_sleep(50);
	}
	atomic_store(&rpmalloc_test_heap_lock_hold, 0);
	thread_join(holder.thread);
	orphan_worker_wait(&free_other);
	atomic_store(&rpmalloc_test_heap_lock_wait_ms, wait_ms);
	if (!held)
		return test_fail(bounded ? "Free waited for a thread holding the heap lock" : "Heap release not held");
	// The collects give up on it too
	unsigned int given_up = atomic_load(&rpmalloc_test_heap_lock_given_up);
	if (bounded ? (given_up < freed) : (given_up != 0))
		return test_fail(bounded ? "Free did not give up on the heap lock" : "Free did not wait for the heap lock");
	if (waited_out != (bounded ? 1U : 0U))
		return test_fail("Each free, or a collect, waited for the heap lock after one free gave up");
	produced.count -= freed;
	memmove(produced.block, produced.block + freed, produced.count * sizeof(void*));
	orphan_worker_run(&free_other, orphan_step_free_all, &produced);
	// The exit flushes the chain of the thread, and its heap release sweeps the emptied orphan pages
	orphan_worker_stop(&free_other);
	other.size = PENDING_OTHER_SIZE;
	other.count = 0;
	other.alloc = ORPHAN_STEP_BLOCKS;
	other.fill = 0x11;
	orphan_worker_run(&taker, orphan_step_alloc, &other);
	int reused = 0;
	for (unsigned int i = 0; i < other.count; ++i)
		reused |= (pending_page(other.block[i]) == page);
	orphan_worker_run(&taker, orphan_step_free_all, &other);
	orphan_worker_stop(&taker);
	orphan_delay_end();
	rpmalloc_finalize();
	if (!reused)
		return test_fail("Page of an orphaned heap not emptied by freeing its blocks while the heap lock was held");
	return 0;
}

static int
test_orphan_full_lock(void) {
	if (orphan_full_lock(0) || orphan_full_lock(1))
		return -1;
	printf("Orphan full page lock tests passed\n");
	return 0;
}

enum { ORPHAN_LEFT_HEAPS = 40 };

//! Free the first block of each producer, all of them in full pages of orphaned heaps
static void
orphan_step_free_first(void* arg) {
	orphan_alloc_t* produced = arg;
	for (int iheap = 0; iheap < ORPHAN_LEFT_HEAPS; ++iheap)
		rpfree(produced[iheap].block[0]);
	rpmalloc_thread_collect();
}

static int
test_orphan_left_many(void) {
	// Frees gave up on the heap lock and left a block in each of more heaps than one lock section of the flush takes.
	// Between two of the sections a thread starts and takes the top heap of the queue, which moves the others up. No
	// heap may be skipped, nothing looks for its block later
	test_initialize_unmapped();
	orphan_delay_begin(0);
	static orphan_worker_t producer[ORPHAN_LEFT_HEAPS], free_other, started, taker;
	static orphan_alloc_t produced[ORPHAN_LEFT_HEAPS], taken;
	orphan_worker_start(&free_other);
	orphan_worker_start(&taker);
	for (int iheap = 0; iheap < ORPHAN_LEFT_HEAPS; ++iheap)
		orphan_worker_start(&producer[iheap]);
	for (int iheap = 0; iheap < ORPHAN_LEFT_HEAPS; ++iheap) {
		produced[iheap].size = PENDING_SIZE;
		produced[iheap].count = 0;
		produced[iheap].alloc = 0;
		produced[iheap].fill = (unsigned char)(iheap + 1);
		orphan_worker_run(&producer[iheap], orphan_step_alloc, &produced[iheap]);
	}
	for (int iheap = 0; iheap < ORPHAN_LEFT_HEAPS; ++iheap)
		orphan_worker_stop(&producer[iheap]);
	atomic_store(&rpmalloc_test_heap_lock_given_up, 0);
	atomic_store(&rpmalloc_test_heap_lock_busy, 1);
	orphan_worker_run(&free_other, orphan_step_free_first, produced);
	atomic_store(&rpmalloc_test_heap_lock_busy, 0);
	if (atomic_load(&rpmalloc_test_heap_lock_given_up) < ORPHAN_LEFT_HEAPS)
		return test_fail("Free did not give up on the heap lock");
	// The first page the flush hands over is held before it takes the heap lock, past the first lock section
	atomic_store(&rpmalloc_test_orphan_full_delay_ms, 400);
	orphan_worker_step(&free_other, orphan_step_collect_unused, 0);
	for (int iwait = 0; atomic_load(&rpmalloc_test_orphan_full_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	orphan_worker_start(&started);
	orphan_worker_wait(&free_other);
	orphan_worker_stop(&started);
	taken.size = PENDING_SIZE;
	taken.count = 0;
	taken.alloc = ORPHAN_STEP_BLOCKS;
	taken.fill = 0x77;
	orphan_worker_run(&taker, orphan_step_alloc, &taken);
	for (int iheap = 0; iheap < ORPHAN_LEFT_HEAPS; ++iheap) {
		if (!orphan_alloc_has(&taken, produced[iheap].block[0]))
			return test_fail("Block left in the list of an orphaned heap not allocated again");
		if (orphan_alloc_check(&produced[iheap], 1))
			return test_fail("Block content changed while live");
	}
	orphan_worker_run(&taker, orphan_step_free_all, &taken);
	for (int iheap = 0; iheap < ORPHAN_LEFT_HEAPS; ++iheap) {
		for (unsigned int i = 1; i < produced[iheap].count; ++i)
			rpfree(produced[iheap].block[i]);
	}
	rpmalloc_thread_collect();
	orphan_worker_stop(&taker);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	printf("Orphan blocks left in many heaps tests passed\n");
	return 0;
}
#endif
#endif

#if RPMALLOC_TEST_YIELD_POINTS
#if !RPMALLOC_TEST_OVERRIDE
static void
orphan_step_share_alloc(void* arg) {
	(void)sizeof(arg);
	(void)!test_share_alloc();
}

static void
orphan_step_share_free(void* arg) {
	(void)sizeof(arg);
	(void)!test_share_free();
	// Flushes the last blocks chained, without a collect
	rpmalloc_thread_idle_begin();
	rpmalloc_thread_idle_end();
}
#endif

#if !RPMALLOC_TEST_OVERRIDE
static void
orphan_step_alloc_large(void* arg) {
	void** block = arg;
	for (int iblock = 0; iblock < 6710; ++iblock)
		block[iblock] = rpmalloc(100000);
}

static void
orphan_step_free_large(void* arg) {
	// The policy keeps the frees from sharing the pages, which would trim the shared pages too
	rpmalloc_thread_set_decommit_policy(RPMALLOC_DECOMMIT_OFF);
	void** block = arg;
	for (int iblock = 0; iblock < 6710; ++iblock)
		rpfree(block[iblock]);
}
#endif

static int
test_share_release(void) {
	// The memory in use bounds the shared pages, also when it goes down as a thread exits: 640MiB in use let 128MiB of
	// the pages another thread gave up stay, and 64MiB once the thread using them exited
#if !RPMALLOC_TEST_OVERRIDE && !defined(PAGE_SHARE_DELAY_MS) && !defined(PAGE_SHARE_USED_PERCENT) && \
    !defined(PAGE_SHARE_MIN_SIZE) && !defined(PAGE_SHARE_MAX_SIZE)
	const size_t mib = 1024 * 1024;
	test_initialize_unmapped();
	if (rpmalloc_config()->disable_decommit || (rpmalloc_config()->page_size > 65536) || (sizeof(void*) < 8)) {
		rpmalloc_finalize();
		return 0;
	}
	static void* block[6710];
	static orphan_worker_t worker;
	orphan_worker_start(&worker);
	orphan_worker_run(&worker, orphan_step_alloc_large, block);
	if (test_share_run(test_share_large_burst_thread, 0))
		return test_fail("Allocation failed");
	rpmalloc_global_statistics_t after;
	orphan_worker_run(&worker, orphan_step_free_large, block);
	orphan_worker_stop(&worker);
	rpmalloc_global_statistics(&after);
	rpmalloc_finalize();
	// The heap gives up its memory, as another released heap is queued for the next thread, with 52MiB
	if (after.active > (150 * mib))
		return test_fail("Thread exit did not lower the memory of the shared pages with the memory in use");
	printf("Page share release tests passed\n");
#endif
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE
extern atomic_uint rpmalloc_test_heap_lock_hold;
extern atomic_uint rpmalloc_test_orphan_pass_hold;

static void
orphan_step_trim(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_trim();
}

//! A collect finds the heap lock held by another thread and skips the heaps of exited threads. The next collect right
//  after hands them over, although only one collect a second does otherwise
static int
orphan_collect_skipped(void) {
	const size_t mib = 1024 * 1024;
	const unsigned int delay_ms = 500;
	test_initialize_unmapped();
	orphan_delay_begin(delay_ms);
	static orphan_worker_t producer, free_other, holder;
	orphan_worker_start(&free_other);
	orphan_worker_start(&holder);
	orphan_worker_start(&producer);
	orphan_worker_run(&producer, orphan_step_share_alloc, 0);
	orphan_worker_stop(&producer);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	thread_sleep((int)delay_ms + 100);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	atomic_store(&rpmalloc_test_heap_lock_hold, 1);
	atomic_store(&holder.quit, 1);
	while (atomic_load(&rpmalloc_test_heap_lock_hold) != 2)
		thread_yield();
	rpmalloc_thread_collect();
	// The thread holding the lock exits, and does not hand over the heaps itself with this delay
	atomic_store(&rpmalloc_test_orphan_delay_ms, 60000);
	atomic_store(&rpmalloc_test_heap_lock_hold, 0);
	thread_join(holder.thread);
	atomic_store(&rpmalloc_test_orphan_delay_ms, delay_ms);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (before.mapped && ((after.decommitted - before.decommitted) < (24 * mib)))
		return test_fail("Collect after one that found the heap lock held did not decommit the orphan pages");
	return 0;
}

//! A thread exits and hands over a few of the heaps of threads that exited before. A collect right after hands over the
//  others
static int
orphan_collect_after_exit(void) {
	const size_t mib = 1024 * 1024;
	const unsigned int delay_ms = 400;
	test_initialize_unmapped();
	orphan_delay_begin(delay_ms);
	static orphan_worker_t before_worker[5], producer, free_other, last;
	orphan_worker_start(&free_other);
	orphan_worker_start(&last);
	for (int iworker = 0; iworker < 5; ++iworker)
		orphan_worker_start(&before_worker[iworker]);
	orphan_worker_start(&producer);
	orphan_worker_run(&producer, orphan_step_share_alloc, 0);
	for (int iworker = 0; iworker < 5; ++iworker)
		orphan_worker_stop(&before_worker[iworker]);
	orphan_worker_stop(&producer);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	thread_sleep((int)delay_ms + 100);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	orphan_worker_stop(&last);
	rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (before.mapped && ((after.decommitted - before.decommitted) < (24 * mib)))
		return test_fail("Collect after a thread exit did not decommit the pages of threads that exited before");
	return 0;
}

static void
orphan_step_small(void* arg) {
	(void)sizeof(arg);
	rpfree(rpmalloc(100));
}

//! The blocks of an exited thread are freed by another thread. A thread that starts takes the heap of the exited one,
//  the last released, uses little of it and exits, as others would after it, so the heap is never released for long.
//  Its exit collects the blocks
static int
orphan_collect_reused(void) {
	const size_t mib = 1024 * 1024;
	test_initialize_unmapped();
	orphan_delay_begin(60000);
	static orphan_worker_t producer, free_other, small;
	orphan_worker_start(&free_other);
	orphan_worker_start(&producer);
	orphan_worker_run(&producer, orphan_step_share_alloc, 0);
	orphan_worker_run(&producer, orphan_step_small, 0);
	orphan_worker_stop(&producer);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	orphan_worker_start(&small);
	orphan_worker_run(&small, orphan_step_small, 0);
	orphan_worker_stop(&small);
	// The pages are free for any thread now, or decommitted if the heaps do not share them
	orphan_worker_run(&free_other, orphan_step_share_alloc, 0);
	rpmalloc_global_statistics(&after);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if ((after.committed - before.committed) > ((after.decommitted - before.decommitted) + (16 * mib)))
		return test_fail("Memory of an exited thread kept by threads that take its heap and exit");
	return 0;
}

//! Another thread holds the heap lock for a moment as a trim hands over the heaps of exited threads. The trim waits for
//  it
static int
orphan_trim_wait(void) {
	const size_t mib = 1024 * 1024;
	test_initialize_unmapped();
	orphan_delay_begin(60000);
	static orphan_worker_t producer, free_other, holder, trimmer;
	orphan_worker_start(&free_other);
	orphan_worker_start(&trimmer);
	orphan_worker_start(&holder);
	orphan_worker_start(&producer);
	orphan_worker_run(&producer, orphan_step_share_alloc, 0);
	orphan_worker_stop(&producer);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	unsigned int wait_ms = atomic_exchange(&rpmalloc_test_heap_lock_wait_ms, 8000);
	atomic_store(&rpmalloc_test_heap_lock_hold, 1);
	atomic_store(&holder.quit, 1);
	while (atomic_load(&rpmalloc_test_heap_lock_hold) != 2)
		thread_yield();
	orphan_worker_step(&trimmer, orphan_step_trim, 0);
	thread_sleep(100);
	atomic_store(&rpmalloc_test_heap_lock_hold, 0);
	orphan_worker_wait(&trimmer);
	thread_join(holder.thread);
	atomic_store(&rpmalloc_test_heap_lock_wait_ms, wait_ms);
	rpmalloc_global_statistics(&after);
	orphan_worker_stop(&trimmer);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (before.mapped && ((after.decommitted - before.decommitted) < (24 * mib)))
		return test_fail("Trim gave up on the heap lock held for a moment");
	return 0;
}

//! Threads exit while a trim hands over the heaps of threads that exited before. It leaves the new ones, or it would
//  not end while threads exit as fast
static int
orphan_trim_bound(void) {
	enum { EXITED = 4 };
	test_initialize_unmapped();
	orphan_delay_begin(60000);
	static orphan_worker_t before_worker[EXITED], after_worker[EXITED], trimmer;
	orphan_worker_start(&trimmer);
	for (int iworker = 0; iworker < EXITED; ++iworker) {
		orphan_worker_start(&before_worker[iworker]);
		orphan_worker_start(&after_worker[iworker]);
	}
	for (int iworker = 0; iworker < EXITED; ++iworker)
		orphan_worker_stop(&before_worker[iworker]);
	atomic_store(&rpmalloc_test_orphan_pass_walked, 0);
	atomic_store(&rpmalloc_test_orphan_pass_hold, 1);
	orphan_worker_step(&trimmer, orphan_step_trim, 0);
	while ((atomic_load(&rpmalloc_test_orphan_pass_hold) != 2) &&
	       (atomic_load(&trimmer.done) != atomic_load(&trimmer.start)))
		thread_sleep(1);
	// Later than the trim for a clock advancing every 16ms too
	thread_sleep(50);
	for (int iworker = 0; iworker < EXITED; ++iworker)
		orphan_worker_stop(&after_worker[iworker]);
	atomic_store(&rpmalloc_test_orphan_pass_hold, 0);
	orphan_worker_wait(&trimmer);
	unsigned int walked = atomic_load(&rpmalloc_test_orphan_pass_walked);
	orphan_worker_stop(&trimmer);
	orphan_delay_end();
	rpmalloc_finalize();
	if (walked < EXITED)
		return test_fail("Trim did not hand over the heaps of the exited threads");
	// It can look at the first of the new ones
	if (walked > (EXITED + 1))
		return test_fail("Trim went on with the heaps of threads that exited after it started");
	return 0;
}

#if defined(__linux__)
//! With decommit disabled a trim releases the physical memory of the pages of exited threads
static int
orphan_trim_purge(void) {
	const size_t mib = 1024 * 1024;
	rpmalloc_config_t config;
	memset(&config, 0, sizeof(config));
	config.unmap_on_finalize = 1;
	config.disable_decommit = 1;
	rpmalloc_initialize_config(0, &config);
	orphan_delay_begin(60000);
	static orphan_worker_t producer, free_other;
	orphan_worker_start(&free_other);
	orphan_worker_start(&producer);
	orphan_worker_run(&producer, orphan_step_share_alloc, 0);
	orphan_worker_stop(&producer);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	size_t before = test_resident_size();
	rpmalloc_thread_trim();
	size_t after = test_resident_size();
	// The pages are used again, zeroed where that is asked for
	int failed = 0;
	for (size_t iblock = 0; iblock < PAGE_SHARE_BLOCKS; ++iblock) {
		unsigned char* block = rpcalloc(1, 1000);
		failed |= !block || block[0] || block[500] || block[999];
		test_share_block[iblock] = block;
	}
	for (size_t iblock = 0; iblock < PAGE_SHARE_BLOCKS; ++iblock)
		rpfree(test_share_block[iblock]);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	test_initialize_unmapped();
	rpmalloc_finalize();
	if (failed)
		return test_fail("Block in a page of an exited thread released by a trim not zeroed");
	if (before && ((before < after) || ((before - after) < (24 * mib))))
		return test_fail("Trim did not release the pages of exited threads with decommit disabled");
	return 0;
}
#endif
#endif

static int
test_orphan_collect(void) {
	// The orphan pages emptied by freeing the blocks of exited threads belong to no heap. A program that only collects,
	// reaps or trims from then on has them decommitted too, with or without a heap of the thread. Also if no thread
	// exits later: the exits here are within the orphan delay of each other, so none of them handed over the pages, and
	// there are more of them than an exit takes at once. A trim takes them before the delay is over as well
#if !RPMALLOC_TEST_OVERRIDE
	const size_t mib = 1024 * 1024;
	for (int itest = 0; itest < 13; ++itest) {
		// The last is a trim shortly after a sweep of the orphan pages
		const int imode = (itest < 12) ? (itest % 6) : 2;
		const int late = (itest >= 6) && (itest < 12);
		test_initialize_unmapped();
		if (rpmalloc_config()->disable_decommit) {
			rpmalloc_finalize();
			printf("Orphan page collect test skipped\n");
			return 0;
		}
		orphan_delay_begin(late ? ((imode == 2) ? 60000 : 200) : 0);
		static orphan_worker_t before_worker[5], producer, free_other;
		orphan_worker_start(&free_other);
		for (int iworker = 0; iworker < 5; ++iworker)
			orphan_worker_start(&before_worker[iworker]);
		orphan_worker_start(&producer);
		orphan_worker_run(&producer, orphan_step_share_alloc, 0);
		for (int iworker = 0; iworker < 5; ++iworker)
			orphan_worker_stop(&before_worker[iworker]);
		orphan_worker_stop(&producer);
		orphan_worker_run(&free_other, orphan_step_share_free, 0);
		if (late && (imode != 2))
			thread_sleep(300);
		if (itest == 12)
			atomic_store(&rpmalloc_test_orphan_delay_ms, 60000);
		rpmalloc_global_statistics_t before;
		rpmalloc_global_statistics_t after;
		rpmalloc_global_statistics(&before);
		if (imode == 0)
			rpmalloc_thread_collect();
		else if (imode == 1)
			rpmalloc_reap_idle_heaps(0, 0);
		else if (imode == 2)
			rpmalloc_thread_trim();
		else if (imode == 3)
			orphan_worker_run(&free_other, orphan_step_collect, 0);
		else if (imode == 4)
			rpmalloc_thread_collect_unused();
		else
			orphan_worker_run(&free_other, orphan_step_collect_unused, 0);
		rpmalloc_global_statistics(&after);
		orphan_worker_stop(&free_other);
		orphan_delay_end();
		rpmalloc_finalize();
		if (before.mapped && ((after.decommitted - before.decommitted) < (24 * mib)))
			return test_fail(!imode       ? "Collect did not decommit the emptied pages of exited threads" :
			                 (imode == 1) ? "Reap did not decommit the emptied pages of exited threads" :
			                 (imode == 2) ? "Trim did not decommit the emptied pages of exited threads" :
			                 (imode == 3) ? "Collect with a heap did not decommit the pages of exited threads" :
			                 (imode == 4) ? "Collect of unused memory did not decommit the pages of exited threads" :
			                                "Collect of unused memory with a heap did not decommit the orphan pages");
	}
	if (orphan_collect_skipped() || orphan_collect_after_exit() || orphan_collect_reused() || orphan_trim_bound() ||
	    orphan_trim_wait())
		return -1;
#if defined(__linux__)
	if (orphan_trim_purge())
		return -1;
#endif
	printf("Orphan page collect tests passed\n");
#endif
	return 0;
}

#if !RPMALLOC_TEST_OVERRIDE && ENABLE_STATISTICS
extern atomic_size_t rpmalloc_test_commit_limit;

//! A commit fails, under a limit as the commit limit of Windows, while free pages are committed no heap uses: the ones
//  a thread heap gave up, or with exited those of a thread that exited. They are given back, and the commit succeeds
static int
commit_limit_release(int exited) {
	const size_t mib = 1024 * 1024;
	test_initialize_unmapped();
	if (rpmalloc_config()->disable_decommit) {
		rpmalloc_finalize();
		return 0;
	}
	orphan_delay_begin(60000);
	static orphan_worker_t producer, free_other;
	orphan_worker_start(&free_other);
	orphan_worker_start(&producer);
	orphan_worker_run(exited ? &producer : &free_other, orphan_step_share_alloc, 0);
	orphan_worker_stop(&producer);
	orphan_worker_run(&free_other, orphan_step_share_free, 0);
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	atomic_store(&rpmalloc_test_commit_limit, stats.active + (4 * mib));
	errno = 0;
	void* block = rpmalloc(12 * mib);
	int error = errno;
	atomic_store(&rpmalloc_test_commit_limit, 0);
	int failed = !block;
	rpfree(block);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	rpmalloc_finalize();
	if (failed)
		return test_fail(exited ? "Commit failed with free pages of exited threads committed" :
		                          "Commit failed with shared free pages committed");
	return error ? test_fail("Commit that succeeded after giving back memory changed errno") : 0;
}

static atomic_int commit_limit_ready;
static atomic_int commit_limit_go;
static atomic_int commit_limit_reports;

static int
commit_limit_report(size_t size) {
	(void)sizeof(size);
	atomic_fetch_add(&commit_limit_reports, 1);
	return 0;
}

//! Initialize with failures counted instead of asserting, and set the limit to what is committed and room bytes
static void
commit_limit_initialize(void) {
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.map_fail_callback = commit_limit_report;
	rpmalloc_initialize(&memory_interface);
	atomic_store(&commit_limit_reports, 0);
}

static void
commit_limit_set(size_t room) {
	rpmalloc_global_statistics_t stats;
	rpmalloc_global_statistics(&stats);
	atomic_store(&rpmalloc_test_commit_limit, stats.active + room);
}

static void
commit_limit_thread(void* arg) {
	rpfree(rpmalloc(16));
	atomic_fetch_add(&commit_limit_ready, 1);
	while (!atomic_load(&commit_limit_go))
		thread_yield();
	void* block = rpmalloc((size_t)(uintptr_t)arg);
	atomic_fetch_sub(&commit_limit_ready, 1);
	// Keep the block until every thread has its own
	while (atomic_load(&commit_limit_ready))
		thread_yield();
	rpfree(block);
	rpmalloc_thread_finalize();
	thread_exit(block ? 0 : 1);
}

//! Threads commit at once more than there is room for, while the shared free pages hold enough for all of them. The
//  first takes all those pages, and the others wait for it to give them back
static int
commit_limit_together(void) {
	const size_t mib = 1024 * 1024;
	static void* block[2000];
	int failed = 0;
	for (int iround = 0; (iround < 10) && !failed; ++iround) {
		commit_limit_initialize();
		for (int iblock = 0; iblock < 2000; ++iblock)
			block[iblock] = rpmalloc(60000);
		for (int iblock = 0; iblock < 2000; ++iblock)
			rpfree(block[iblock]);
		uintptr_t thread[4];
		thread_arg targ;
		targ.fn = commit_limit_thread;
		targ.arg = (void*)(uintptr_t)(12 * mib);
		atomic_store(&commit_limit_ready, 0);
		atomic_store(&commit_limit_go, 0);
		for (int ithread = 0; ithread < 4; ++ithread)
			thread[ithread] = thread_run(&targ);
		while (atomic_load(&commit_limit_ready) < 4)
			thread_sleep(1);
		commit_limit_set(4 * mib);
		atomic_store(&commit_limit_go, 1);
		for (int ithread = 0; ithread < 4; ++ithread)
			failed |= (thread_join(thread[ithread]) != 0);
		atomic_store(&rpmalloc_test_commit_limit, 0);
		rpmalloc_finalize();
	}
	return failed ? test_fail("Commit failed while another thread gave back memory") : 0;
}

//! Check if huge blocks can grow in place by more than their size, which they cannot under a limit on the address space
//  or data size, for one
static int
test_huge_range(void) {
	const size_t mib = 1024 * 1024;
	void* block = rpmalloc(100 * mib);
	void* grown = block ? rpaligned_realloc(block, 16, 240 * mib, 0, RPMALLOC_GROW_OR_FAIL) : 0;
	rpfree(block);
	rpmalloc_thread_trim();
	return grown != 0;
}

//! A reallocation that succeeds with the size asked for, but not with the extra for further growth, reports nothing
static int
commit_limit_quiet(void) {
	const size_t mib = 1024 * 1024;
	const size_t size[2][3] = {{100 * mib, 104 * mib, 20 * mib}, {250 * mib, 260 * mib, 300 * mib}};
	int failed = 0;
	for (int itest = 0; itest < 2; ++itest) {
		commit_limit_initialize();
		if (!itest && !test_huge_range()) {
			rpmalloc_finalize();
			continue;
		}
		atomic_store(&commit_limit_reports, 0);
		void* block = rpmalloc(size[itest][0]);
		commit_limit_set(size[itest][2]);
		errno = 0;
		void* grown = block ? rprealloc(block, size[itest][1]) : 0;
		failed |= !grown || errno || atomic_load(&commit_limit_reports);
		atomic_store(&rpmalloc_test_commit_limit, 0);
		if (!itest) {
			// One that only grows in place, and cannot, is reported
			commit_limit_set(mib);
			failed |= (rpaligned_realloc(grown, 16, 230 * mib, 0, RPMALLOC_GROW_OR_FAIL) != 0);
			failed |= !atomic_load(&commit_limit_reports);
		}
		atomic_store(&rpmalloc_test_commit_limit, 0);
		rpfree(grown);
		rpmalloc_finalize();
	}
	return failed ? test_fail("Reallocation that succeeded reported a failed commit") : 0;
}

#define COMMIT_LIMIT_TRIES 100
static int commit_limit_moved;

//! Ask for another try many times over, until there is room, as while waiting for another thread to free memory
static int
commit_limit_retry(size_t size) {
	(void)sizeof(size);
	const int tries = atomic_fetch_add(&commit_limit_reports, 1);
	commit_limit_moved |= test_stack_moved(tries == 0);
	if (tries == COMMIT_LIMIT_TRIES)
		atomic_store(&rpmalloc_test_commit_limit, 0);
	return tries <= COMMIT_LIMIT_TRIES;
}

static int
commit_limit_callback(void) {
	const size_t mib = 1024 * 1024;
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.map_fail_callback = commit_limit_retry;
	rpmalloc_initialize(&memory_interface);
	rpfree(rpmalloc(16));
	atomic_store(&commit_limit_reports, 0);
	commit_limit_moved = 0;
	commit_limit_set(4 * mib);
	errno = 0;
	void* block = rpmalloc(10 * mib);
	int failed = !block || errno || (atomic_load(&commit_limit_reports) != (COMMIT_LIMIT_TRIES + 1));
	atomic_store(&rpmalloc_test_commit_limit, 0);
	rpfree(block);
	rpmalloc_finalize();
	if (commit_limit_moved)
		return test_fail("Each try the map fail callback asks for uses more stack");
	return failed ? test_fail("Commit not tried again for as long as the map fail callback asked for it") : 0;
}

#if RPMALLOC_TEST_YIELD_POINTS
extern atomic_uint rpmalloc_test_huge_unmap_delay_ms;
extern atomic_uint rpmalloc_test_huge_unmap_wait_ms;

//! Allocate while another thread has the memory of the cache: a cached mapping it cannot commit enough of, unmapped
//  after a delay, or with shrink one it needs less of and decommits the rest. The allocation waits for that, or with a
//  wait shorter than the delay fails once that is over
static int
commit_limit_wait(int shrink, unsigned int delay_ms, unsigned int wait_ms, int expect) {
	const size_t mib = 1024 * 1024;
	commit_limit_initialize();
	rpfree(rpmalloc(16));
	atomic_store(&commit_limit_ready, 0);
	atomic_store(&commit_limit_go, 0);
	thread_arg targ;
	targ.fn = commit_limit_thread;
	targ.arg = (void*)(uintptr_t)((shrink ? 120 : 100) * mib);
	uintptr_t thread = thread_run(&targ);
	while (!atomic_load(&commit_limit_ready))
		thread_sleep(1);
	rpfree(rpmalloc((shrink ? 290 : 60) * mib));
	commit_limit_set(4 * mib);
	atomic_store(&rpmalloc_test_huge_unmap_wait_ms, wait_ms);
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, delay_ms);
	atomic_store(&commit_limit_go, 1);
	for (int iwait = 0; atomic_load(&rpmalloc_test_huge_unmap_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = !atomic_load(&rpmalloc_test_huge_unmap_delay_ms);
	void* block = rpmalloc(10 * mib);
	int waited = !atomic_load(&commit_limit_ready);
	thread_join(thread);
	atomic_store(&rpmalloc_test_commit_limit, 0);
	atomic_store(&rpmalloc_test_huge_unmap_wait_ms, 200);
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 0);
	int allocated = (block != 0);
	rpfree(block);
	rpmalloc_finalize();
	if (!held)
		return test_fail("Cached mapping not taken to commit more of it");
	if (allocated != expect)
		return test_fail(expect ? "Commit failed while another thread held a cached mapping" :
		                          "Commit succeeded without the memory of a cached mapping");
	return (!expect && waited) ? test_fail("Failed commit waited without a bound for another thread") : 0;
}
#endif

static int
test_commit_limit(void) {
#if defined(PAGE_SHARE_DELAY_MS) && !PAGE_SHARE_DELAY_MS
	const int shares = 0;
#else
	const int shares = 1;
#endif
	if ((shares && commit_limit_release(0)) || commit_limit_release(1))
		return -1;
	rpmalloc_initialize(0);
	const int disable_decommit = rpmalloc_config()->disable_decommit;
	rpmalloc_finalize();
	if (!disable_decommit) {
		if ((shares && commit_limit_together()) || commit_limit_quiet() || commit_limit_callback())
			return -1;
#if RPMALLOC_TEST_YIELD_POINTS && !defined(HUGE_CACHE_SLOT_COUNT)
		if (commit_limit_wait(0, 200, 10000, 1) || commit_limit_wait(1, 200, 10000, 1) ||
		    commit_limit_wait(0, 2000, 50, 0))
			return -1;
#endif
	}
	printf("Commit limit tests passed\n");
	return 0;
}
#else
static int
test_commit_limit(void) {
	return 0;
}
#endif

static int
test_orphan_race(void) {
	// The concurrent pending page test with the orphan delay at zero. Each heap release orphans the heaps released
	// before it in the queue, while consumers free blocks into their full pages and orphan pages, the producers of
	// the next wave take the orphan pages and adopt the orphaned heaps, and the sweep empties orphan pages
	rpmalloc_initialize(0);
	orphan_delay_begin(0);
	int failed = race_run();
	orphan_delay_end();
	if (failed == 1)
		return test_fail("Allocation failed in concurrent orphan page test");
	if (failed == 4)
		return test_fail("Failed to start thread in concurrent orphan page test");
	if (failed)
		return test_fail("Block content changed in concurrent orphan page test");
	rpmalloc_finalize();
	printf("Orphan page race tests passed\n");
	return 0;
}
#endif

static int
test_page_decommit_other_type(void) {
	// Committing pages of one page type decommits the free pages of another type held above the overflow
	// threshold, which cannot be reused for the new pages, instead of holding the memory of both
	rpmalloc_initialize(0);
	const rpmalloc_config_t* config = rpmalloc_config();
	int can_decommit = !config->disable_decommit && (config->page_size <= (64 * 1024));
	enum { BLOCKS = 40 * 16, LARGE_BLOCKS = 100 };
	const size_t size = 4000;  // 4KiB size class, 16 blocks per 64KiB small page, 40 pages
	const size_t large_size = 200 * 1024;  // 4MiB medium-large pages, 5 pages
	static void* block[BLOCKS];
	// Start from a collected heap, without free pages from earlier tests above the threshold
	rpmalloc_thread_collect();
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	for (unsigned int i = 0; i < BLOCKS; ++i) {
		block[i] = rpmalloc(size);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, size);
	}
	for (unsigned int i = 0; i < BLOCKS; ++i)
		rpfree(block[i]);
	for (unsigned int i = 0; i < LARGE_BLOCKS; ++i) {
		block[i] = rpmalloc(large_size);
		if (!block[i])
			return test_fail("Allocation failed");
		memset(block[i], 0xcd, large_size);
	}
	rpmalloc_global_statistics(&after);
	for (unsigned int i = 0; i < LARGE_BLOCKS; ++i)
		rpfree(block[i]);
	if (can_decommit && before.mapped && (after.decommitted <= before.decommitted))
		return test_fail("Free pages of another page type not decommitted");

	rpmalloc_finalize();
	printf("Page decommit other type tests passed\n");
	return 0;
}

extern int
test_malloc(int print_log);

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if !defined(_WIN32) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE) && \
    (!defined(ENABLE_FORK_HANDLER) || ENABLE_FORK_HANDLER)
#define TEST_FORK 1
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>

//! The address and thread sanitizers do not support threads started in the child of a multithreaded program
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define TEST_FORK_THREADS 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define TEST_FORK_THREADS 0
#endif
#endif
#ifndef TEST_FORK_THREADS
#define TEST_FORK_THREADS 1
#endif

static atomic_int fork_stop;
static atomic_int fork_failed;

static int
fork_cycle_blocks(size_t size, int count) {
	void* block[256];
	int failed = 0;
	if (count > 256)
		count = 256;
	for (int iblock = 0; iblock < count; ++iblock) {
		block[iblock] = rpmalloc(size);
		if (block[iblock])
			memset(block[iblock], iblock + 1, 64);
		else
			failed = 1;
	}
	for (int iblock = 0; iblock < count; ++iblock) {
		if (block[iblock] && (*(unsigned char*)block[iblock] != (unsigned char)(iblock + 1)))
			failed = 1;
		rpfree(block[iblock]);
	}
	return failed;
}

static void
fork_child_thread(void* arg) {
	(void)sizeof(arg);
	thread_exit(
	    (uintptr_t)(fork_cycle_blocks(1000, 64) || fork_cycle_blocks(200, 256) || fork_cycle_blocks(4000, 256)));
}

//! Allocate every kind of block, and in threads started at the same time, which take the released heaps
static int
fork_child_allocate(void* arg) {
	(void)sizeof(arg);
	int failed = fork_cycle_blocks(100, 64) || fork_cycle_blocks(32000, 64) || fork_cycle_blocks(200000, 64) ||
	             fork_cycle_blocks(3 * 1024 * 1024, 40);
#if TEST_FORK_THREADS
	uintptr_t thread[4];
	thread_arg targ;
	targ.fn = fork_child_thread;
	targ.arg = 0;
	for (int ithread = 0; ithread < 4; ++ithread)
		thread[ithread] = thread_run(&targ);
	for (int ithread = 0; ithread < 4; ++ithread) {
		if (!thread[ithread] || thread_join(thread[ithread]))
			failed = 1;
	}
#endif
	return failed;
}

//! Set in the child of a fork, where another thread can have held the lock of stdout at the fork
static int fork_in_child;

//! Run the function in the child of a fork. Returns 0 if it did, 1 if it failed, and 2 if the child did not exit within
//  20 seconds, as one waiting for a lock no thread in it holds
static int
fork_run(int (*fn)(void*), void* arg) {
	if (!fork_in_child)
		fflush(stdout);
	pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (!pid) {
		fork_in_child = 1;
		_exit(fn(arg) ? 1 : 0);
	}
	int status = 0;
	for (int iwait = 0; iwait < 20000; ++iwait) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			return !(WIFEXITED(status) && !WEXITSTATUS(status));
		thread_sleep(1);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return 2;
}

static int fork_early_allocate;

//! Child handler that runs before the one of the allocator, as one of a library registered first does
static void
fork_early_child(void) {
	if (fork_early_allocate && (fork_cycle_blocks(1000, 64) || fork_cycle_blocks(32000, 64) ||
	                            fork_cycle_blocks(200000, 64) || fork_cycle_blocks(3 * 1024 * 1024, 20)))
		_exit(1);
}

//! A fork in a fork handler works with glibc since 2.36. Before that and in musl it waits for a lock the fork the
//  handler runs for holds, and macOS aborts it
#define TEST_FORK_NESTED 0
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 36)
#undef TEST_FORK_NESTED
#define TEST_FORK_NESTED 1
#endif
#endif

static int fork_early_nested;

//! A handler of another library that forks itself, before the fork it runs for
static void
fork_early_prepare(void) {
	if (!fork_early_nested)
		return;
	fork_early_nested = 0;
	// The signal ends the test if the fork hangs
	alarm(60);
	pid_t pid = fork();
	if (!pid) {
		alarm(60);
		_exit(0);
	}
	int status = 0;
	if (pid > 0)
		waitpid(pid, &status, 0);
	alarm(0);
}

__attribute__((constructor(101))) static void
fork_early_register(void) {
	pthread_atfork(fork_early_prepare, 0, fork_early_child);
}

//! Threads taking and giving up pages of several types, mapping huge blocks, and starting threads
static void
fork_load_thread(void* arg) {
	uintptr_t mode = (uintptr_t)arg;
	while (!atomic_load(&fork_stop)) {
		int failed = 0;
		if (mode == 2) {
			failed = fork_cycle_blocks(3 * 1024 * 1024, 40);
		} else if (mode == 3) {
			thread_arg targ;
			targ.fn = fork_child_thread;
			targ.arg = 0;
			uintptr_t thread = thread_run(&targ);
			failed = !thread || thread_join(thread);
		} else {
			enum { BLOCKS = 4096 };
			void** block = rpmalloc(BLOCKS * sizeof(void*));
			for (int iblock = 0; block && (iblock < BLOCKS); ++iblock)
				block[iblock] = rpmalloc(mode ? 32000 : 4000);
			for (int iblock = 0; block && (iblock < BLOCKS); ++iblock)
				rpfree(block[iblock]);
			rpfree(block);
		}
		if (failed)
			atomic_store(&fork_failed, 1);
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
test_fork_load(void) {
	// Forks at random points of threads taking the locks of the allocator, with the heap of the forking thread in use
	// or idle, which it is again after the fork
	rpmalloc_initialize(0);
	uintptr_t load[4];
	thread_arg load_arg[4];
	atomic_store(&fork_stop, 0);
	atomic_store(&fork_failed, 0);
#if defined(__ANDROID__)
	// The C library of older releases can fail to start a thread in the child while the parent starts one
	enum { LOAD_THREADS = 3 };
#else
	enum { LOAD_THREADS = 4 };
#endif
	for (uintptr_t iload = 0; iload < LOAD_THREADS; ++iload) {
		load_arg[iload].fn = fork_load_thread;
		load_arg[iload].arg = (void*)iload;
		load[iload] = thread_run(&load_arg[iload]);
	}
	int result = 0;
	for (int ifork = 0; (ifork < 100) && !result; ++ifork) {
		rpfree(rpmalloc(100));
		if (ifork & 1)
			rpmalloc_thread_idle_begin();
#if defined(__linux__)
		// Elsewhere the memory of the child is not of one moment, and only usable once the allocator dropped its lists
		fork_early_allocate = ((ifork & 2) != 0);
#endif
		result = fork_run(fork_child_allocate, 0);
		rpmalloc_thread_idle_end();
	}
	fork_early_allocate = 0;
	atomic_store(&fork_stop, 1);
	for (int iload = 0; iload < LOAD_THREADS; ++iload)
		thread_join(load[iload]);
	rpmalloc_finalize();
	if (result == 2)
		return test_fail("Child of a fork in a multithreaded process hangs");
	if (result || atomic_load(&fork_failed))
		return test_fail("Allocation failed around a fork");
	return 0;
}

//! Use the allocator with a heap only for a moment at a time
static void
fork_brief_thread(void* arg) {
	(void)sizeof(arg);
	while (!atomic_load(&fork_stop)) {
		if (fork_cycle_blocks(200, 256) || fork_cycle_blocks(4000, 256))
			atomic_store(&fork_failed, 1);
		rpmalloc_thread_finalize();
		for (int iyield = 0; iyield < 100; ++iyield)
			thread_yield();
	}
	thread_exit(0);
}

static int
fork_child_brief(void* arg) {
	int failed = 0;
	for (int iround = 0; iround < 2; ++iround)
		failed |= fork_cycle_blocks(200, 256) || fork_cycle_blocks(4000, 256) || fork_cycle_blocks(32000, 256);
	return failed || fork_child_allocate(arg);
}

static int
test_fork_brief(void) {
	// The other thread holds no heap at most forks, it can take and release one while the memory is copied
	rpmalloc_initialize(0);
	int result = fork_child_brief(0);
	atomic_store(&fork_stop, 0);
	atomic_store(&fork_failed, 0);
	thread_arg targ;
	targ.fn = fork_brief_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	for (int ifork = 0; (ifork < 150) && !result; ++ifork)
		result = fork_run(fork_child_brief, 0);
	atomic_store(&fork_stop, 1);
	thread_join(thread);
	rpmalloc_finalize();
	if (result || atomic_load(&fork_failed))
		return test_fail("Child of a fork of a program with a thread without a heap failed");
	return 0;
}

enum { FORK_RING_SIZE = 4096 };
static _Atomic(void*) fork_ring[FORK_RING_SIZE];

//! Free the blocks of the ring, never taking a heap
static void
fork_consumer_thread(void* arg) {
	(void)sizeof(arg);
	while (!atomic_load(&fork_stop)) {
		for (int iblock = 0; iblock < FORK_RING_SIZE; ++iblock) {
			void* block = atomic_exchange(&fork_ring[iblock], 0);
			if (block)
				rpfree(block);
		}
	}
	thread_exit(0);
}

static int
fork_child_consumer_finalize(void* arg) {
	int failed = fork_child_brief(arg);
	for (int iblock = 0; iblock < FORK_RING_SIZE; ++iblock)
		rpfree(atomic_exchange(&fork_ring[iblock], 0));
	rpmalloc_finalize();
	return failed;
}

static int
test_fork_consumer(void) {
	// The other thread only frees the blocks of the forking thread, into the lists of its heap, and has no heap
	static const size_t size[8] = {32, 200, 1000, 4000, 16000, 32000, 60000, 100};
	rpmalloc_initialize(0);
	atomic_store(&fork_stop, 0);
	thread_arg targ;
	targ.fn = fork_consumer_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	int result = 0;
	unsigned int random = 1;
	for (int ifork = 0; (ifork < 40) && !result; ++ifork) {
		for (int iblock = 0; iblock < 10000; ++iblock) {
			random = random * 1103515245U + 12345U;
			unsigned int slot = (random >> 16) % FORK_RING_SIZE;
			void* block = rpmalloc(size[(random >> 8) & 7]);
			if (!block)
				return test_fail("Allocation failed");
			*(volatile unsigned char*)block = 1;
			block = atomic_exchange(&fork_ring[slot], block);
			if (block)
				rpfree(block);
		}
		// Every other child finalizes, with the blocks the consumer had freed and not handed over yet lost
		result = fork_run((ifork & 1) ? fork_child_consumer_finalize : fork_child_brief, 0);
	}
	atomic_store(&fork_stop, 1);
	thread_join(thread);
	for (int iblock = 0; iblock < FORK_RING_SIZE; ++iblock)
		rpfree(atomic_exchange(&fork_ring[iblock], 0));
	rpmalloc_finalize();
	return result ? test_fail("Child of a fork of a program with a thread that only frees failed") : 0;
}

static int
fork_child_nested(void* arg) {
	// The child forks again, with and without a thread of its own
	int failed = fork_child_brief(arg) || (fork_run(fork_child_brief, arg) != 0);
#if TEST_FORK_THREADS
	thread_arg targ;
	targ.fn = fork_brief_thread;
	targ.arg = 0;
	atomic_store(&fork_stop, 0);
	uintptr_t thread = thread_run(&targ);
	for (int ifork = 0; ifork < 4; ++ifork)
		failed |= (fork_run(fork_child_brief, arg) != 0);
	atomic_store(&fork_stop, 1);
	thread_join(thread);
#endif
	return failed;
}

static void
fork_forking_thread(void* arg) {
	int result = 0;
	for (int ifork = 0; (ifork < 12) && !result; ++ifork)
		result = fork_cycle_blocks(1000, 256) || fork_run(ifork % 4 ? fork_child_brief : fork_child_nested, arg);
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)(result != 0));
}

static int
test_fork_concurrent(void) {
	// Several threads fork at once, and some of the children again
	rpmalloc_initialize(0);
	rpfree(rpmalloc(100));
	uintptr_t thread[4];
	thread_arg targ;
	targ.fn = fork_forking_thread;
	targ.arg = 0;
	for (int ithread = 0; ithread < 4; ++ithread)
		thread[ithread] = thread_run(&targ);
	int failed = 0;
	for (int ithread = 0; ithread < 4; ++ithread)
		failed |= (thread_join(thread[ithread]) != 0);
	rpmalloc_finalize();
	return failed ? test_fail("Child of a fork by one of several forking threads failed") : 0;
}

#if !RPMALLOC_TEST_OVERRIDE && defined(__linux__)
static void
fork_initialize_thread(void* arg) {
	(void)sizeof(arg);
	while (!atomic_load(&fork_stop)) {
		rpmalloc_initialize(0);
		rpmalloc_finalize();
	}
	thread_exit(0);
}

static int
test_fork_initialize(void) {
	// The initialization another thread was running at the fork never ends in the child. Finalizing during a fork is
	// only safe where the memory of the child is of one moment
	atomic_store(&fork_stop, 0);
	thread_arg targ;
	targ.fn = fork_initialize_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	int result = 0;
	for (int ifork = 0; (ifork < 60) && !result; ++ifork)
		result = fork_run(fork_child_brief, 0);
	atomic_store(&fork_stop, 1);
	thread_join(thread);
	if (result)
		return test_fail((result == 2) ? "Child of a fork during an initialization hangs" : "Child of a fork failed");
	return 0;
}
#endif

#if !RPMALLOC_TEST_OVERRIDE
static atomic_int fork_map_slow;
static atomic_int fork_map_entered;

//! Map with the first map of a heap block after fork_map_slow was set taking a while
static void*
fork_slow_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	int slow = 1;
	if ((size < (1024 * 1024)) && atomic_compare_exchange_strong(&fork_map_slow, &slow, 0)) {
		atomic_store(&fork_map_entered, 1);
		thread_sleep(300);
	}
	return test_keep_mmap(size, alignment, offset, mapped_size);
}

static void
fork_hold_thread(void* arg) {
	(void)sizeof(arg);
	rpfree(rpmalloc(100));
	while (!atomic_load(&fork_stop))
		thread_sleep(1);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

//! Initialize with a memory interface, null for the default one, unmapping the heaps of the initialization before
static void
fork_initialize(rpmalloc_interface_t* memory_interface) {
	rpmalloc_config_t config = {0};
	config.unmap_on_finalize = 1;
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
	rpmalloc_initialize_config(memory_interface, &config);
}

static void
fork_finalize(void) {
	rpmalloc_finalize();
	rpmalloc_config_t config = {0};
	rpmalloc_initialize_config(0, &config);
	rpmalloc_finalize();
}

static int
test_fork_heap_create(void) {
	// A fork while another thread maps a heap block, which the threads starting in the child would wait for
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = fork_slow_map;
	memory_interface.memory_unmap = test_keep_unmap;
	fork_initialize(&memory_interface);
	enum { HOLDERS = 40 };
	uintptr_t holder[HOLDERS];
	thread_arg hold_arg;
	hold_arg.fn = fork_hold_thread;
	hold_arg.arg = 0;
	atomic_store(&fork_stop, 0);
	atomic_store(&fork_map_entered, 0);
	atomic_store(&fork_map_slow, 1);
	int holder_count = 0;
	while ((holder_count < HOLDERS) && !atomic_load(&fork_map_entered)) {
		holder[holder_count++] = thread_run(&hold_arg);
		thread_sleep(5);
	}
	int entered = atomic_load(&fork_map_entered);
	int result = fork_run(fork_child_allocate, 0);
	atomic_store(&fork_stop, 1);
	for (int iholder = 0; iholder < holder_count; ++iholder)
		thread_join(holder[iholder]);
	fork_finalize();
	if (!entered)
		return test_fail("No heap block mapped in fork test");
	if (result)
		return test_fail((result == 2) ? "Child of a fork during a heap creation hangs" : "Child of a fork failed");
	return 0;
}

static atomic_int fork_decommit_hold;

//! Decommit held by the test: with the hold set to 1 the first call sets it to 2 and waits until the test clears it
static int
fork_hold_decommit(void* address, size_t size) {
	(void)sizeof(address);
	(void)sizeof(size);
	int hold = 1;
	if (atomic_compare_exchange_strong(&fork_decommit_hold, &hold, 2)) {
		for (int iwait = 0; (iwait < 10000) && atomic_load(&fork_decommit_hold); ++iwait)
			thread_sleep(1);
	}
	return 0;
}

static void
fork_reap_thread(void* arg) {
	(void)sizeof(arg);
	rpmalloc_reap_idle_heaps(0, 0);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
fork_child_idle(void* arg) {
	int failed = fork_child_allocate(arg);
	rpmalloc_thread_idle_end();
	rpmalloc_thread_idle_begin();
	rpmalloc_reap_idle_heaps(0, 0);
	return failed || fork_child_allocate(arg);
}

static int
test_fork_idle_reap(void) {
	// A fork by a thread that left its heap idle while another thread reaps the heap, which the child would wait for
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = test_keep_mmap;
	memory_interface.memory_unmap = test_keep_unmap;
	memory_interface.memory_commit = test_keep_commit;
	memory_interface.memory_decommit = fork_hold_decommit;
	fork_initialize(&memory_interface);
	if (rpmalloc_config()->disable_decommit) {
		fork_finalize();
		return 0;
	}
	atomic_store(&fork_decommit_hold, 0);
	enum { BLOCKS = 2048 };
	static void* block[BLOCKS];
	for (int iblock = 0; iblock < BLOCKS; ++iblock)
		block[iblock] = rpmalloc(1000);
	for (int iblock = 0; iblock < BLOCKS; ++iblock)
		rpfree(block[iblock]);
	rpmalloc_thread_idle_begin();
	atomic_store(&fork_decommit_hold, 1);
	thread_arg targ;
	targ.fn = fork_reap_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	for (int iwait = 0; (atomic_load(&fork_decommit_hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&fork_decommit_hold) == 2);
	int result = held ? fork_run(fork_child_idle, 0) : 0;
	fork_early_allocate = 1;
	if (held && !result)
		result = fork_run(fork_child_idle, 0);
#if TEST_FORK_NESTED
	fork_early_nested = 1;
	if (held && !result)
		result = fork_run(fork_child_idle, 0);
	fork_early_nested = 0;
#endif
	fork_early_allocate = 0;
	atomic_store(&fork_decommit_hold, 0);
	thread_join(thread);
	rpmalloc_thread_idle_end();
	fork_finalize();
	if (!held)
		return test_fail("Reap of an idle heap not held in fork test");
	if (result)
		return test_fail((result == 2) ? "Child of a fork during a reap of its heap hangs" : "Child of a fork failed");
	return 0;
}

#if RPMALLOC_FIRST_CLASS_HEAPS
//! Free all blocks of a heap of several spans at once, or release a heap with huge blocks
static void
fork_heap_thread(void* arg) {
	while (!atomic_load(&fork_stop)) {
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		if (arg) {
			void* block[16];
			for (int iblock = 0; iblock < 16; ++iblock)
				block[iblock] = rpmalloc_heap_alloc(heap, 9 * 1024 * 1024);
			rpmalloc_heap_release(heap);
			for (int iblock = 0; iblock < 16; ++iblock)
				rpfree(block[iblock]);
		} else {
			for (int iblock = 0; iblock < 12000; ++iblock)
				(void)!rpmalloc_heap_alloc(heap, 60000);
			rpmalloc_heap_free_all(heap);
			rpmalloc_heap_release(heap);
		}
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}
#endif

static int
fork_child_finalize(void* arg) {
	int failed = fork_child_allocate(arg);
	rpmalloc_finalize();
	rpmalloc_initialize(0);
	failed |= fork_child_allocate(arg);
	rpmalloc_finalize();
	return failed;
}

static int
test_fork_finalize(void) {
	// The child finalizes, unmapping the heaps, while the threads using the other heaps were changing their spans
	fork_initialize(0);
	rpfree(rpmalloc(100));
	atomic_store(&fork_stop, 0);
	atomic_store(&fork_failed, 0);
	uintptr_t thread[3];
	thread_arg targ[3];
	for (uintptr_t ithread = 0; ithread < 3; ++ithread) {
#if RPMALLOC_FIRST_CLASS_HEAPS
		targ[ithread].fn = fork_heap_thread;
		targ[ithread].arg = (void*)(ithread / 2);
#else
		targ[ithread].fn = fork_load_thread;
		targ[ithread].arg = (void*)ithread;
#endif
		thread[ithread] = thread_run(&targ[ithread]);
	}
	int result = 0;
	for (int ifork = 0; (ifork < 40) && !result; ++ifork)
		result = fork_run(fork_child_finalize, 0);
	atomic_store(&fork_stop, 1);
	for (int ithread = 0; ithread < 3; ++ithread)
		thread_join(thread[ithread]);
	fork_finalize();
	return result ? test_fail("Child of a fork failed to finalize") : 0;
}

#if RPMALLOC_TEST_YIELD_POINTS
extern atomic_uint rpmalloc_test_fork_locks_lost;
extern atomic_uint rpmalloc_test_fork_heaps_dropped;

enum { FORK_STATE_BLOCKS = 8192, FORK_STATE_THREADS = 4, FORK_STATE_HUGE = 8 };

typedef struct fork_state_t {
	void* block[FORK_STATE_THREADS][FORK_STATE_BLOCKS];
	void* huge[FORK_STATE_THREADS][FORK_STATE_HUGE];
#if RPMALLOC_FIRST_CLASS_HEAPS
	//! Heap in use between the other two in the list of heaps in use, and one above it
	rpmalloc_heap_t* heap;
	rpmalloc_heap_t* heap_above;
	void* heap_block[2];
	void* released_block;
	void* retired_block;
#endif
} fork_state_t;
static fork_state_t fork_state;

static size_t
fork_state_size(size_t iblock) {
	return (iblock & 63) ? (500 + (iblock & 7) * 500) : 40000;
}

//! Allocate blocks and free most of them, leaving partly used pages and huge blocks for the orphan pass, free pages for
//  the shared pages and mappings for the huge block cache
static void
fork_state_thread(void* arg) {
	uintptr_t index = (uintptr_t)arg;
	void** block = fork_state.block[index];
	for (size_t iblock = 0; iblock < FORK_STATE_BLOCKS; ++iblock) {
		block[iblock] = rpmalloc(fork_state_size(iblock));
		memset(block[iblock], (int)(iblock & 0xFF), 64);
	}
	for (size_t iblock = 0; iblock < FORK_STATE_BLOCKS; ++iblock) {
		if ((iblock < (FORK_STATE_BLOCKS / 2)) || (iblock & 7)) {
			rpfree(block[iblock]);
			block[iblock] = 0;
		}
	}
	for (int ihuge = 0; ihuge < FORK_STATE_HUGE; ++ihuge)
		fork_state.huge[index][ihuge] = rpmalloc(20 * 1024 * 1024 + (size_t)ihuge * 65536);
	for (int ihuge = 0; ihuge < FORK_STATE_HUGE; ihuge += 2) {
		rpfree(fork_state.huge[index][ihuge]);
		fork_state.huge[index][ihuge] = 0;
	}
	rpmalloc_thread_finalize();
	thread_exit(0);
}

//! Free every block of the state in the order that unlinks list entries from the middle, allocate, and finalize, which
//  walks every list, then start over
static int
fork_child_state(void* arg) {
	int failed = fork_child_allocate(arg);
	for (int ithread = 0; ithread < FORK_STATE_THREADS; ++ithread) {
		for (int ihuge = 1; ihuge < FORK_STATE_HUGE; ihuge += 4)
			rpfree(fork_state.huge[ithread][ihuge]);
		for (size_t iblock = 0; iblock < FORK_STATE_BLOCKS; ++iblock) {
			unsigned char* block = fork_state.block[ithread][iblock];
			failed |= block && ((block[0] != (iblock & 0xFF)) || (block[63] != (iblock & 0xFF)));
			rpfree(block);
		}
	}
	failed |= fork_child_allocate(arg);
	for (int ithread = 0; ithread < FORK_STATE_THREADS; ++ithread) {
		for (int ihuge = 3; ihuge < FORK_STATE_HUGE; ihuge += 4)
			rpfree(fork_state.huge[ithread][ihuge]);
	}
#if RPMALLOC_FIRST_CLASS_HEAPS
	rpfree(fork_state.released_block);
	rpfree(fork_state.retired_block);
	rpmalloc_heap_free(fork_state.heap, fork_state.heap_block[0]);
	rpmalloc_heap_free_all(fork_state.heap);
	rpmalloc_heap_release(fork_state.heap);
	rpmalloc_heap_release(fork_state.heap_above);
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	failed |= !heap || !rpmalloc_heap_alloc(heap, 1000);
	rpmalloc_heap_free_all(heap);
	rpmalloc_heap_release(heap);
#endif
	rpmalloc_thread_collect_unused();
	rpmalloc_reap_idle_heaps(0, 0);
	rpmalloc_thread_trim();
	rpmalloc_finalize();
	rpmalloc_initialize(0);
	failed |= fork_child_allocate(arg);
	rpmalloc_finalize();
	return failed;
}

static int
fork_child_again(void* arg) {
	(void)sizeof(arg);
	static void* block[2000];
	int failed = 0;
	for (int iblock = 0; iblock < 2000; ++iblock) {
		block[iblock] = rpmalloc(30000);
		failed |= !block[iblock];
	}
	for (int iblock = 0; iblock < 2000; ++iblock)
		rpfree(block[iblock]);
	rpmalloc_thread_idle_begin();
	failed |= !rpmalloc_reap_idle_heaps(0, 0);
	rpmalloc_thread_idle_end();
	return failed;
}

static int
fork_child_again_parent(void* arg) {
	atomic_store(&rpmalloc_test_fork_locks_lost, 0);
	(void)sizeof(arg);
	// Without starting a thread, the second fork would drop the lists again
	return fork_cycle_blocks(1000, 64) || fork_run(fork_child_again, 0);
}

static int
test_fork_again(void) {
	// The child of a fork that dropped every list forks again, as a daemon does. The heap its thread took in between is
	// still in the list of used heaps, where a reap finds it
	fork_initialize(0);
	rpfree(rpmalloc(100));
	atomic_store(&rpmalloc_test_fork_locks_lost, 2);
	int result = fork_run(fork_child_again_parent, 0);
	atomic_store(&rpmalloc_test_fork_locks_lost, 0);
	fork_finalize();
	return result ? test_fail("Heap of the child of a fork lost in a second fork") : 0;
}

extern atomic_uint rpmalloc_test_huge_unmap_delay_ms;
extern atomic_uint rpmalloc_test_huge_unmap_wait_ms;

static int
fork_map_fail(size_t size) {
	(void)sizeof(size);
	return 0;
}

static void
fork_trim_thread(void* arg) {
	rpfree(rpmalloc(20 * 1024 * 1024));
	atomic_store(&rpmalloc_test_huge_unmap_delay_ms, 1000);
	rpmalloc_thread_trim();
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)arg);
}

static int
fork_child_map_fail(void* arg) {
	(void)sizeof(arg);
	struct timespec start;
	struct timespec end;
	atomic_store(&rpmalloc_test_huge_unmap_wait_ms, 6000);
	clock_gettime(CLOCK_MONOTONIC, &start);
	// More than any address space
	void* block = rpmalloc((size_t)1 << 60);
	clock_gettime(CLOCK_MONOTONIC, &end);
	return block || ((end.tv_sec - start.tv_sec) >= 3);
}

static int
test_fork_huge_unmap(void) {
	// Another thread is unmapping cached huge blocks at the fork, which a thread out of memory waits for. In the child
	// it never ends, and a map that fails does not wait for it
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.map_fail_callback = fork_map_fail;
	fork_initialize(&memory_interface);
	rpfree(rpmalloc(100));
	thread_arg targ;
	targ.fn = fork_trim_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	// Set by the thread, and cleared as it holds the unmap
	for (int iwait = 0; !atomic_load(&rpmalloc_test_huge_unmap_delay_ms) && (iwait < 200); ++iwait)
		thread_sleep(1);
	for (int iwait = 0; atomic_load(&rpmalloc_test_huge_unmap_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int result = fork_run(fork_child_map_fail, 0);
	thread_join(thread);
	fork_finalize();
	return result ? test_fail("Child of a fork waited for another thread to unmap huge blocks") : 0;
}

static int
test_fork_state(int locks_lost) {
	// The child of a fork uses every list of the allocator: the released heaps, orphan pages, shared pages, cached and
	// tracked huge blocks and first class heaps. With locks_lost the child takes every lock as held by another thread
	// at the fork, so the lists are repaired, or with 2 all dropped
	fork_initialize(0);
	orphan_delay_begin(0);
	memset(&fork_state, 0, sizeof(fork_state));
	uintptr_t thread[FORK_STATE_THREADS];
	thread_arg targ[FORK_STATE_THREADS];
	for (uintptr_t ithread = 0; ithread < FORK_STATE_THREADS; ++ithread) {
		targ[ithread].fn = fork_state_thread;
		targ[ithread].arg = (void*)ithread;
		thread[ithread] = thread_run(&targ[ithread]);
	}
	for (int ithread = 0; ithread < FORK_STATE_THREADS; ++ithread)
		thread_join(thread[ithread]);
	rpfree(rpmalloc(100));
#if RPMALLOC_FIRST_CLASS_HEAPS
	fork_state.heap = rpmalloc_heap_acquire();
	fork_state.heap_block[0] = rpmalloc_heap_alloc(fork_state.heap, 1000);
	fork_state.heap_block[1] = rpmalloc_heap_alloc(fork_state.heap, 20 * 1024 * 1024);
	fork_state.heap_above = rpmalloc_heap_acquire();
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	fork_state.released_block = rpmalloc_heap_alloc(heap, 1000);
	rpmalloc_heap_release(heap);
	rpmalloc_heap_config_t heap_config = {0};
	heap_config.page_name = "fork";
	heap = rpmalloc_heap_acquire_ex(&heap_config);
	fork_state.retired_block = rpmalloc_heap_alloc(heap, 1000);
	rpmalloc_heap_release(heap);
	rpmalloc_heap_release(rpmalloc_heap_acquire());
#endif
	atomic_store(&rpmalloc_test_fork_locks_lost, (unsigned int)locks_lost);
	int result = fork_run(fork_child_state, 0);
	atomic_store(&rpmalloc_test_fork_locks_lost, 0);
	// The parent is unaffected, and frees the same blocks
	int parent_failed = fork_child_state(0);
	orphan_delay_end();
	fork_finalize();
	if (result)
		return test_fail(locks_lost ? "Child of a fork failed with its locks lost" : "Child of a fork failed");
	return parent_failed ? test_fail("Parent of a fork failed") : 0;
}

static void
fork_orphan_pass_thread(void* arg) {
	(void)sizeof(arg);
	void* block[64];
	for (int iblock = 0; iblock < 64; ++iblock)
		block[iblock] = rpmalloc(3000);
	for (int iblock = 0; iblock < 64; ++iblock)
		rpfree(block[iblock]);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
fork_child_orphan_pass(void* arg) {
#if defined(__linux__)
	// Elsewhere the whole queue is dropped
	if (atomic_load(&rpmalloc_test_fork_heaps_dropped) != 1)
		return 1;
#endif
	return fork_child_finalize(arg);
}

static void
fork_orphan_alloc_thread(void* arg) {
	void** block = arg;
	for (int iblock = 0; iblock < 2000; ++iblock)
		block[iblock] = rpmalloc(100);
	rpmalloc_thread_finalize();
	thread_exit(0);
}

static int
fork_orphan_pass(int freed) {
	// A fork while the orphan pass of another thread hands over the pages of a queued heap, which nothing in the child
	// clears the flag of. The heap leaves the queue, no thread may take it and the finalize must not walk it. With
	// freed the pages of an earlier pass over the heap hold blocks freed since, and the finalize of the child, which
	// misses them with the heap gone, must not take the others for leaked
	fork_initialize(0);
	orphan_delay_begin(0);
	rpfree(rpmalloc(100));
	thread_arg targ;
	static void* block[2000];
	if (freed) {
		targ.fn = fork_orphan_alloc_thread;
		targ.arg = block;
		thread_join(thread_run(&targ));
	}
	atomic_store(&rpmalloc_test_orphan_pass_hold, 1);
	targ.fn = fork_orphan_pass_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	for (int iwait = 0; (atomic_load(&rpmalloc_test_orphan_pass_hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&rpmalloc_test_orphan_pass_hold) == 2);
	if (freed) {
		// No sweep takes the pages before the child finalizes
		atomic_store(&rpmalloc_test_orphan_delay_ms, 60000);
		for (int iblock = 0; iblock < 2000; ++iblock)
			rpfree(block[iblock]);
		rpmalloc_thread_collect();
	}
	int result = held ? fork_run(fork_child_orphan_pass, 0) : 0;
	atomic_store(&rpmalloc_test_orphan_pass_hold, 0);
	thread_join(thread);
	orphan_delay_end();
	fork_finalize();
	if (!held)
		return test_fail("Orphan pass not held in fork test");
	return result ? test_fail("Child of a fork during an orphan pass failed") : 0;
}

static int
test_fork_orphan_pass(void) {
	return (fork_orphan_pass(0) || fork_orphan_pass(1)) ? -1 : 0;
}

#if defined(__linux__)
static void
orphan_step_idle(void* arg) {
	(void)sizeof(arg);
	rpmalloc_thread_idle_begin();
	rpmalloc_thread_idle_end();
}

enum { FORK_LEFT_HEAPS = 6, FORK_LEFT_BLOCKS = 1500 };

static int
fork_child_blocks_left(void* arg) {
	(void)sizeof(arg);
	atomic_store(&rpmalloc_test_full_free_delay_ms, 0);
	rpmalloc_global_statistics_t before;
	rpmalloc_global_statistics_t after;
	rpmalloc_global_statistics(&before);
	for (int icollect = 0; icollect < 3; ++icollect)
		rpmalloc_thread_collect();
	rpmalloc_global_statistics(&after);
	return before.mapped && ((before.active - after.active) < ((size_t)40 * 1024 * 1024));
}

static int
test_fork_blocks_left(void) {
	// Frees leave blocks in the lists of six released heaps, about 90MiB, as they did not get the heap lock. Another
	// thread frees them again at the fork and is held in the first heap. The child frees those of the others
	fork_initialize(0);
	orphan_delay_begin(0);
	static orphan_worker_t producer[FORK_LEFT_HEAPS], free_other;
	static orphan_alloc_t produced[FORK_LEFT_HEAPS];
	orphan_worker_start(&free_other);
	for (int iheap = 0; iheap < FORK_LEFT_HEAPS; ++iheap)
		orphan_worker_start(&producer[iheap]);
	for (int iheap = 0; iheap < FORK_LEFT_HEAPS; ++iheap) {
		produced[iheap].size = PASS_SIZE;
		produced[iheap].count = 0;
		produced[iheap].alloc = FORK_LEFT_BLOCKS;
		produced[iheap].fill = 0x55;
		orphan_worker_run(&producer[iheap], orphan_step_alloc, &produced[iheap]);
	}
	for (int iheap = 0; iheap < FORK_LEFT_HEAPS; ++iheap)
		orphan_worker_stop(&producer[iheap]);
	atomic_store(&rpmalloc_test_heap_lock_busy, 1);
	for (int iheap = 0; iheap < FORK_LEFT_HEAPS; ++iheap)
		orphan_worker_run(&free_other, orphan_step_free_all, &produced[iheap]);
	// Pushes the last blocks, which the thread holds back in a chain
	orphan_worker_run(&free_other, orphan_step_idle, 0);
	atomic_store(&rpmalloc_test_heap_lock_busy, 0);
	atomic_store(&rpmalloc_test_full_free_delay_ms, 2000);
	orphan_worker_step(&free_other, orphan_step_collect, 0);
	for (int iwait = 0; atomic_load(&rpmalloc_test_full_free_delay_ms) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = !atomic_load(&rpmalloc_test_full_free_delay_ms);
	int result = held ? fork_run(fork_child_blocks_left, 0) : 0;
	atomic_store(&rpmalloc_test_full_free_delay_ms, 0);
	orphan_worker_stop(&free_other);
	orphan_delay_end();
	fork_finalize();
	if (!held)
		return test_fail("Free of the blocks left in released heaps not held in fork test");
	if (result)
		return test_fail((result == 2) ? "Child of a fork hangs" :
		                                 "Child of a fork kept the blocks another thread was freeing again");
	return 0;
}
#endif

#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__)
static int
test_fork_heap_lock(void) {
	// A fork while another thread holds the heap lock, in the sweep of a retired heap
	fork_initialize(0);
	rpfree(rpmalloc(100));
	rpmalloc_heap_config_t heap_config = {0};
	heap_config.page_name = "fork";
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire_ex(&heap_config);
	void* block = rpmalloc_heap_alloc(heap, 1000);
	rpmalloc_heap_release(heap);
	atomic_store(&rpmalloc_test_sweep_hold, 1);
	thread_arg targ;
	targ.fn = heap_retired_hold_thread;
	targ.arg = 0;
	uintptr_t thread = thread_run(&targ);
	for (int iwait = 0; (atomic_load(&rpmalloc_test_sweep_hold) != 2) && (iwait < 5000); ++iwait)
		thread_sleep(1);
	int held = (atomic_load(&rpmalloc_test_sweep_hold) == 2);
	int result = held ? fork_run(fork_child_allocate, 0) : 0;
	atomic_store(&rpmalloc_test_sweep_hold, 0);
	thread_join(thread);
	rpfree(block);
	fork_finalize();
	if (!held)
		return test_fail("Sweep of a heap release not held in fork test");
	if (result)
		return test_fail((result == 2) ? "Child of a fork with the heap lock held hangs" : "Child of a fork failed");
	return 0;
}
#endif
#endif
#endif
#endif

#if defined(TEST_FORK) && !RPMALLOC_TEST_OVERRIDE && RPMALLOC_FIRST_CLASS_HEAPS
#define TEST_FORK_LEAK_CHECK (ENABLE_ASSERTS && ENABLE_STATISTICS)
static size_t fork_mapped;

static void*
fork_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	void* address = test_keep_mmap(size, alignment, offset, mapped_size);
	if (address)
		fork_mapped += *mapped_size;
	return address;
}

static void
fork_unmap(void* address, size_t offset, size_t mapped_size) {
	fork_mapped -= mapped_size;
	test_keep_unmap(address, offset, mapped_size);
}

static int fork_leaks;

static void
fork_error(const char* message) {
	if (strstr(message, "Memory leak detected"))
		++fork_leaks;
	else
		abort();
}

//! Allocate blocks of every kind in the child and leave them to the finalize, several times over
static int
fork_child_unmap(void* arg) {
	(void)sizeof(arg);
	const size_t mib = 1024 * 1024;
	const size_t before = fork_mapped;
	size_t left = 0;
	for (int iround = 0; iround < 3; ++iround) {
		if (iround) {
			rpmalloc_interface_t memory_interface = {0};
			memory_interface.memory_map = fork_map;
			memory_interface.memory_unmap = fork_unmap;
			memory_interface.error_callback = fork_error;
			rpmalloc_config_t config = {0};
			config.unmap_on_finalize = 1;
			rpmalloc_initialize_config(&memory_interface, &config);
		}
		rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
		if (!rpmalloc(100) || !rpmalloc(20 * mib) || !heap || !rpmalloc_heap_alloc(heap, 1000) ||
		    !rpmalloc_heap_alloc(heap, 20 * mib))
			return 1;
		fork_leaks = 0;
		rpmalloc_finalize();
		// Only the blocks of the other threads are left the first time, which is not told from a leak
		if (iround ? (fork_mapped != left) : (fork_mapped > before))
			return 1;
		if (TEST_FORK_LEAK_CHECK && ((iround != 0) != (fork_leaks != 0)))
			return 1;
		left = fork_mapped;
	}
	return 0;
}

static void
fork_unmap_thread(void* arg) {
	void* block = rpmalloc(1000);
	atomic_store(&fork_stop, 2);
	while (atomic_load(&fork_stop) == 2)
		thread_sleep(1);
	rpfree(block);
	rpmalloc_thread_finalize();
	thread_exit((uintptr_t)arg);
}

static int
test_fork_unmap(void) {
	// A finalize that unmaps leaves the heaps in use at the fork mapped in the child of a program with threads, but not
	// what the child took itself: a first class heap released before the fork, and huge blocks. After it the child is
	// as a program that did not fork
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = fork_map;
	memory_interface.memory_unmap = fork_unmap;
	memory_interface.error_callback = fork_error;
	fork_initialize(&memory_interface);
	rpfree(rpmalloc(100));
	thread_arg targ;
	targ.fn = fork_unmap_thread;
	targ.arg = 0;
	atomic_store(&fork_stop, 0);
	uintptr_t thread = thread_run(&targ);
	while (atomic_load(&fork_stop) != 2)
		thread_sleep(1);
	rpmalloc_heap_release(rpmalloc_heap_acquire());
	int result = fork_run(fork_child_unmap, 0);
	atomic_store(&fork_stop, 1);
	thread_join(thread);
	fork_finalize();
	return result ? test_fail("Child of a fork left its own memory mapped, or missed a leak") : 0;
}
#elif defined(TEST_FORK)
static int
test_fork_unmap(void) {
	return 0;
}
#endif

// Systems that tell if a program has other threads
#if defined(__has_include)
#if __has_include(<sys/single_threaded.h>)
#define TEST_FORK_SINGLE 1
#endif
#endif
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__DragonFly__)
#undef TEST_FORK_SINGLE
#define TEST_FORK_SINGLE 1
#endif
#if defined(TEST_FORK) && TEST_FORK_SINGLE && TEST_FORK_THREADS && !RPMALLOC_TEST_OVERRIDE && RPMALLOC_FIRST_CLASS_HEAPS
static int
fork_child_single(void* arg) {
	rpmalloc_heap_free_all(arg);
	if (!rpmalloc(100))
		return 1;
	rpmalloc_finalize();
	// The block not freed is a leak, as in a program that did not fork
	return (fork_mapped != 0) || (TEST_FORK_LEAK_CHECK && !fork_leaks);
}

static int
fork_single_parent(void* arg) {
	(void)sizeof(arg);
	rpmalloc_interface_t memory_interface = {0};
	memory_interface.memory_map = fork_map;
	memory_interface.memory_unmap = fork_unmap;
	memory_interface.error_callback = fork_error;
	fork_initialize(&memory_interface);
	rpfree(rpmalloc(100));
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	return !heap || !rpmalloc_heap_alloc(heap, 1000) || fork_run(fork_child_single, heap);
}

static int
test_fork_single(void) {
	// Runs first, in a process that never had another thread. A child forked by such a process unmaps all heaps in a
	// finalize, also a first class heap it did not release. Run in a child, to leave the allocator not initialized here
	return fork_run(fork_single_parent, 0) ?
	           test_fail("Child of a fork of a program without other threads left memory mapped, or missed a leak") :
	           0;
}
#else
static int
test_fork_single(void) {
	return 0;
}
#endif

static int
test_fork(void) {
#if defined(TEST_FORK)
#if !RPMALLOC_TEST_OVERRIDE
#if defined(__linux__)
	if (test_fork_initialize())
		return -1;
#endif
	if (test_fork_heap_create() || test_fork_idle_reap() || test_fork_finalize())
		return -1;
#if RPMALLOC_TEST_YIELD_POINTS
	if (test_fork_state(0) || test_fork_state(1) || test_fork_state(2) || test_fork_again() ||
	    test_fork_orphan_pass() || test_fork_huge_unmap())
		return -1;
#if defined(__linux__)
	if (test_fork_blocks_left())
		return -1;
#endif
#if RPMALLOC_FIRST_CLASS_HEAPS && defined(__linux__)
	if (test_fork_heap_lock())
		return -1;
#endif
#endif
#endif
	if (test_fork_unmap() || test_fork_brief() || test_fork_consumer() || test_fork_concurrent() || test_fork_load())
		return -1;
	printf("Fork tests passed\n");
#endif
	return 0;
}

extern int
test_free(int print_log);

extern int
test_malloc_thread(void);

int
test_run(int argc, char** argv) {
	(void)sizeof(argc);
	(void)sizeof(argv);
	test_initialize();

	{
		const char* env_threads = getenv("RPMALLOC_TEST_THREADS");
		if (env_threads) {
			long value = atol(env_threads);
			if (value > 0 && (size_t)value < hardware_threads)
				hardware_threads = (size_t)value;
		}
		const char* env_scale = getenv("RPMALLOC_TEST_SCALE");
		if (env_scale) {
			long value = atol(env_scale);
			if (value > 0 && value <= 100)
				test_loop_scale = (unsigned int)value;
		}
	}
	if (test_fork_single())
		return -1;
#if !RPMALLOC_TEST_OVERRIDE
#if TEST_MAIN_EXIT
	if (test_main_thread_exit())
		return -1;
#endif
	if (test_thread_exit_first())
		return -1;
	if (test_thread_initialize_first())
		return -1;
#endif
	// Runs first, while the heap has no free pages of the medium-large page type left by other tests
	if (test_page_decommit_other_type())
		return -1;
	if (test_remote_free_retire())
		return -1;
#if !RPMALLOC_TEST_OVERRIDE
	if (test_remote_free_pending())
		return -1;
#endif
	if (test_remote_free_race())
		return -1;
#if !RPMALLOC_TEST_OVERRIDE
	if (test_orphan_pages())
		return -1;
	if (test_orphan_heap_calls())
		return -1;
	if (test_orphan_refill_order())
		return -1;
	if (test_orphan_region())
		return -1;
	if (test_orphan_free_pages())
		return -1;
#if RPMALLOC_TEST_YIELD_POINTS
	if (test_orphan_full_window())
		return -1;
	if (test_orphan_full_push())
		return -1;
	if (test_orphan_pass_held())
		return -1;
	if (test_orphan_pass_queued())
		return -1;
	if (test_orphan_pass_again())
		return -1;
	if (test_orphan_full_lock())
		return -1;
	if (test_orphan_left_many())
		return -1;
#endif
#endif
#if RPMALLOC_TEST_YIELD_POINTS
	if (test_share_release())
		return -1;
	if (test_orphan_collect())
		return -1;
	if (test_commit_limit())
		return -1;
	if (test_orphan_race())
		return -1;
#endif
	if (test_alloc())
		return -1;
	if (test_zero_alloc())
		return -1;
	if (test_realloc())
		return -1;
	if (test_mul_overflow())
		return -1;
	if (test_size_limit())
		return -1;
	if (test_reallocf())
		return -1;
	if (test_good_size())
		return -1;
	if (test_posix_memalign())
		return -1;
	if (test_alignment_invalid())
		return -1;
	if (test_superalign())
		return -1;
	if (test_cache_color())
		return -1;
	if (test_aligned_realloc_huge())
		return -1;
	if (test_grow_or_fail_huge())
		return -1;
	if (test_realigned_huge_keep())
		return -1;
	if (test_huge_thp_resize())
		return -1;
	if (test_crossthread())
		return -1;
	if (test_remote_free_flush())
		return -1;
	if (test_released_heap_batching())
		return -1;
	if (test_released_heap_free())
		return -1;
	if (test_heap_switch_flush())
		return -1;
	if (test_first_class_unbatched())
		return -1;
	if (test_heap_takeover_held_chain())
		return -1;
	if (test_heap_set_current_unallocated())
		return -1;
	if (test_heap_set_current_null())
		return -1;
	if (test_finalize_twice())
		return -1;
	if (test_threaded())
		return -1;
#if RPMALLOC_TEST_OVERRIDE
	// Standard library override tests, only valid when rpmalloc is built with ENABLE_OVERRIDE
	// (these are linked from main-override.cc and cross-check malloc/new against rpmalloc).
	if (test_malloc(1))
		return -1;
	if (test_free(1))
		return -1;
	if (test_malloc_thread())
		return -1;
#endif
	if (test_threadspam())
		return -1;
	if (test_thread_exit_heap())
		return -1;
	if (test_large_pages())
		return -1;
	if (test_initialize_already())
		return -1;
	if (test_initialize_after_finalize())
		return -1;
	if (test_initialize_after_failure())
		return -1;
	if (test_initialize_race())
		return -1;
	if (test_huge_pages())
		return -1;
	if (test_transparent_huge_pages())
		return -1;
	if (test_first_class_heaps())
		return -1;
	if (test_first_class_heap_reuse())
		return -1;
	if (test_heap_statistics())
		return -1;
	if (test_heap_reset())
		return -1;
	if (test_heap_huge_pages())
		return -1;
	if (test_heap_config())
		return -1;
	if (test_heap_switch_release())
		return -1;
	if (test_heap_retired_sweep())
		return -1;
	if (test_heap_retired_release_sweep())
		return -1;
	if (test_heap_retired_collect_try())
		return -1;
	if (test_heap_retired_decommit())
		return -1;
	if (test_heap_retired_release_decommit())
		return -1;
	if (test_reserve_only())
		return -1;
	if (test_trim())
		return -1;
	if (test_decommit_policy())
		return -1;
	if (test_page_size_decommit())
		return -1;
	if (test_page_share())
		return -1;
	if (test_page_unused_reuse())
		return -1;
	if (test_page_unused_touched())
		return -1;
	if (test_page_unused_mark())
		return -1;
	if (test_page_unused_rounds())
		return -1;
	if (test_page_unused_kept_block())
		return -1;
	if (test_page_unused_policy())
		return -1;
	if (test_page_unused_settle())
		return -1;
	if (test_heap_block_share())
		return -1;
	if (test_heapless_free())
		return -1;
	if (test_first_class_huge_free())
		return -1;
	if (test_named_pages())
		return -1;
#if !RPMALLOC_TEST_OVERRIDE
	// unmap_on_finalize is a no-op under the standard library override (see rpmalloc.h), so these
	// tests run only in the no-override binary where the option is actually honored.
	if (test_finalize_unmap())
		return -1;
	if (test_heap_packing())
		return -1;
#endif
	if (test_thread_statistics())
		return -1;
	if (test_active_statistics())
		return -1;
	if (test_dump_statistics_concurrent())
		return -1;
	if (test_dump_statistics_heap_unmap())
		return -1;
	if (test_page_decommit())
		return -1;
	if (test_custom_decommit_zero())
		return -1;
	if (test_map_only_interface())
		return -1;
	if (test_interface_copy())
		return -1;
	if (test_heap_map_fail())
		return -1;
	if (test_error_callback())
		return -1;
	if (test_heap_overlap_assert())
		return -1;
	if (test_huge_remap_fail())
		return -1;
	if (test_huge_reserve_limit())
		return -1;
	if (test_huge_grow())
		return -1;
	if (test_huge_split_grow())
		return -1;
	if (test_huge_move_fail())
		return -1;
	if (test_orphan_pass_first_class())
		return -1;
	if (test_orphan_pass_burst())
		return -1;
	if (test_huge_cache())
		return -1;
	if (test_collect_crossthread())
		return -1;
	if (test_page_commit_parts())
		return -1;
	if (test_collect_unused())
		return -1;
	if (test_collect_race())
		return -1;
	if (test_thread_idle())
		return -1;
	if (test_thread_idle_reap())
		return -1;
	if (test_thread_idle_free())
		return -1;
	if (test_fork())
		return -1;
	printf("All tests passed\n");
	return 0;
}

#if (defined(__APPLE__) && __APPLE__)
#include <TargetConditionals.h>
#if defined(__IPHONE__) || (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE) || \
    (defined(TARGET_IPHONE_SIMULATOR) && TARGET_IPHONE_SIMULATOR)
#define NO_MAIN 1
#endif
#elif (defined(__linux__) || defined(__linux))
#include <sched.h>
#endif

// RPMALLOC_TEST_FORCE_MAIN lets CI build a runnable console entry on platforms that otherwise
// suppress it (e.g. the iOS simulator, where the test is launched via `simctl spawn`).
#if !defined(NO_MAIN) || defined(RPMALLOC_TEST_FORCE_MAIN)

int
main(int argc, char** argv) {
	return test_run(argc, argv);
}

#endif

#ifdef _WIN32
#include <windows.h>

static void
test_initialize(void) {
	SYSTEM_INFO system_info;
	GetSystemInfo(&system_info);
	hardware_threads = (size_t)system_info.dwNumberOfProcessors;
}

#elif (defined(__linux__) || defined(__linux))

static void
test_initialize(void) {
	cpu_set_t prevmask, testmask;
	CPU_ZERO(&prevmask);
	CPU_ZERO(&testmask);
	sched_getaffinity(0, sizeof(prevmask), &prevmask);  // Get current mask
	sched_setaffinity(0, sizeof(testmask), &testmask);  // Set zero mask
	sched_getaffinity(0, sizeof(testmask), &testmask);  // Get mask for all CPUs
	sched_setaffinity(0, sizeof(prevmask), &prevmask);  // Reset current mask
	int num = CPU_COUNT(&testmask);
	hardware_threads = (size_t)(num > 1 ? num : 1);
}

#else

static void
test_initialize(void) {
#if defined(_SC_NPROCESSORS_ONLN)
	long num = sysconf(_SC_NPROCESSORS_ONLN);
	hardware_threads = (size_t)(num > 1 ? num : 1);
#else
	hardware_threads = 1;
#endif
}

#endif
