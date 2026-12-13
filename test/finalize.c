/* SPDX-FileCopyrightText: 2026 Mattias Jansson
 * SPDX-License-Identifier: Unlicense OR MIT
 */

// Finalizes the allocator with unmap_on_finalize while huge blocks are still allocated, which must unmap every one
// of them: blocks of the heap of a thread, of an exited thread, of a released first class heap and of a first class
// heap made the heap of a thread, and on Linux a block grown with mremap, also while another thread frees its
// neighbours in the list of the blocks no heap tracks. Built against a library without leak detection, whose assert
// at finalize stops the statistics builds of the main test binaries on blocks still allocated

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
#endif

#include <rpmalloc.h>
#include <thread.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define TEST_HUGE_SIZE (8 * 1024 * 1024)

static atomic_int test_map_count;

//! Map with the alignment padding kept in the mapping, counting the mappings not yet unmapped
static void*
test_map(size_t size, size_t alignment, size_t* offset, size_t* mapped_size) {
	size_t map_size = size + alignment;
#if defined(_WIN32)
	void* base = VirtualAlloc(0, map_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
	int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_NORESERVE)
	flags |= MAP_NORESERVE;
#endif
	void* base = mmap(0, map_size, PROT_READ | PROT_WRITE, flags, -1, 0);
	if (base == MAP_FAILED)
		base = 0;
#endif
	if (!base)
		return 0;
	uintptr_t address = (uintptr_t)base;
	if (alignment)
		address = (address + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
	*offset = (size_t)(address - (uintptr_t)base);
	*mapped_size = map_size;
	atomic_fetch_add(&test_map_count, 1);
	return (void*)address;
}

static void
test_unmap(void* address, size_t offset, size_t mapped_size) {
	void* base = (void*)((uintptr_t)address - offset);
#if defined(_WIN32)
	(void)sizeof(mapped_size);
	VirtualFree(base, 0, MEM_RELEASE);
#else
	munmap(base, mapped_size);
#endif
	atomic_fetch_sub(&test_map_count, 1);
}

//! The memory is committed when mapped, the decommit keeps it
static int
test_commit(void* address, size_t size) {
	(void)sizeof(address);
	(void)sizeof(size);
	return 0;
}

static int
test_decommit(void* address, size_t size) {
	(void)sizeof(address);
	(void)sizeof(size);
	return 0;
}

static rpmalloc_interface_t test_interface = {test_map, test_commit, test_decommit, test_unmap, 0, 0};

static int
test_fail(const char* name, const char* reason) {
	fprintf(stderr, "Finalize unmap test failed: %s, %s\n", name, reason);
	return 1;
}

static void
huge_alloc_thread(void* arg) {
	void* block = rpmalloc(TEST_HUGE_SIZE);
	if (block)
		memset(block, 1, 4096);
	*(void**)arg = block;
}

static void
huge_free_thread(void* arg) {
	rpfree(arg);
}

static int
scenario_thread_heap(void) {
	// Blocks of the heap of the thread, one between the others freed by another thread
	void* block[3];
	for (int iblock = 0; iblock < 3; ++iblock) {
		block[iblock] = rpmalloc(TEST_HUGE_SIZE);
		if (!block[iblock])
			return -1;
		memset(block[iblock], 1, 4096);
	}
	thread_arg targ = {huge_free_thread, block[1]};
	thread_join(thread_run(&targ));
	return 0;
}

static int
scenario_exited_thread(void) {
	void* block = 0;
	thread_arg targ = {huge_alloc_thread, &block};
	thread_join(thread_run(&targ));
	return block ? 0 : -1;
}

static int
scenario_released_heap(void) {
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return -1;
	void* block[2] = {rpmalloc_heap_alloc(heap, TEST_HUGE_SIZE), rpmalloc_heap_alloc(heap, TEST_HUGE_SIZE)};
	if (!block[0] || !block[1])
		return -1;
	rpmalloc_heap_release(heap);
	// The released blocks are freed by any thread
	thread_arg targ = {huge_free_thread, block[0]};
	thread_join(thread_run(&targ));
	return 0;
}

static int
scenario_heap_made_current(void) {
	rpmalloc_heap_t* heap = rpmalloc_heap_acquire();
	if (!heap)
		return -1;
	void* block = rpmalloc_heap_alloc(heap, TEST_HUGE_SIZE);
	if (!block)
		return -1;
	rpmalloc_heap_thread_set_current(heap);
	// Allocated by the heap as the heap of the thread
	return rpmalloc(TEST_HUGE_SIZE) ? 0 : -1;
}

static int
test_scenario(const char* name, int (*scenario)(void)) {
	rpmalloc_config_t config;
	memset(&config, 0, sizeof(config));
	config.unmap_on_finalize = 1;
	atomic_store(&test_map_count, 0);
	if (rpmalloc_initialize_config(&test_interface, &config) != 0)
		return test_fail(name, "initialization failed");
	if (scenario() != 0)
		return test_fail(name, "allocation failed");
	rpmalloc_finalize();
	int left = atomic_load(&test_map_count);
	if (left != 0) {
		fprintf(stderr, "Finalize unmap test failed: %s, %d mappings left mapped\n", name, left);
		return 1;
	}
	return 0;
}

#if defined(__linux__)

static int
test_is_mapped(void* address) {
	unsigned char resident = 0;
	uintptr_t page = (uintptr_t)address & ~(uintptr_t)(sysconf(_SC_PAGESIZE) - 1);
	return (mincore((void*)page, 1, &resident) == 0);
}

static atomic_int neighbour_stop;

static void
neighbour_thread(void* arg) {
	(void)sizeof(arg);
	while (!atomic_load(&neighbour_stop)) {
		void* block = rpmalloc(TEST_HUGE_SIZE / 2);
		if (block)
			memset(block, 1, 4096);
		rpfree(block);
	}
}

//! A block of the heap of the thread grown with mremap leaves the list of blocks no heap tracks for the move and
//  joins it again at its new address, which finalize unmaps. A neighbour in the list freed by another thread during
//  the move must not write into the old mapping
static int
test_remap(void) {
	const char* name = "remapped block";
	const size_t grow_size = 300 * 1024 * 1024;
	rpmalloc_config_t config;
	memset(&config, 0, sizeof(config));
	config.unmap_on_finalize = 1;
	if (rpmalloc_initialize_config(0, &config) != 0)
		return test_fail(name, "initialization failed");
	if (rpmalloc_config()->enable_huge_pages || rpmalloc_config()->reserve_only) {
		rpmalloc_finalize();
		printf("Finalize unmap remap test skipped\n");
		return 0;
	}
	unsigned char* block = rpmalloc(TEST_HUGE_SIZE);
	if (!block)
		return test_fail(name, "allocation failed");
	memset(block, 1, 4096);
	unsigned char* grown = rprealloc(block, grow_size);
	if (!grown || (grown[4095] != 1))
		return test_fail(name, "reallocation failed");
	if (test_is_mapped(block))
		return test_fail(name, "huge block not grown with mremap");

	atomic_store(&neighbour_stop, 0);
	thread_arg targ = {neighbour_thread, 0};
	uintptr_t thread = thread_run(&targ);
	if (!thread)
		return test_fail(name, "thread start failed");
	for (int iloop = 0; iloop < 256; ++iloop) {
		unsigned char* moving = rpmalloc(TEST_HUGE_SIZE);
		if (!moving)
			return test_fail(name, "allocation failed");
		moving[0] = 1;
		// The grown block must not reuse a cached mapping
		rpmalloc_thread_trim();
		unsigned char* moved = rprealloc(moving, grow_size);
		if (!moved || (moved[0] != 1))
			return test_fail(name, "reallocation failed");
		rpfree(moved);
	}
	atomic_store(&neighbour_stop, 1);
	thread_join(thread);

	rpmalloc_finalize();
	if (test_is_mapped(grown))
		return test_fail(name, "grown block left mapped");
	return 0;
}

#endif

int
main(void) {
	int failed = test_scenario("thread heap", scenario_thread_heap);
	failed |= test_scenario("exited thread", scenario_exited_thread);
	failed |= test_scenario("released first class heap", scenario_released_heap);
	failed |= test_scenario("first class heap made current", scenario_heap_made_current);
#if defined(__linux__)
	failed |= test_remap();
#endif
	if (failed)
		return 1;
	printf("Finalize unmap of huge blocks tests passed\n");
	return 0;
}
