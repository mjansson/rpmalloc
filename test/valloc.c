/* SPDX-FileCopyrightText: 2026 Mattias Jansson
 * SPDX-License-Identifier: Unlicense OR MIT
 */

// Makes pvalloc the first allocation of the process, and in child processes valloc and malloc_good_size of a huge size
// the first call, before anything initialized the allocator: pvalloc and malloc_good_size divided by the page size,
// still zero, and valloc did not align a block above 2MiB. valloc and pvalloc align to the system page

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

#include <stdint.h>
#include <stdio.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#if defined(__linux__)
#include <sys/wait.h>
#endif
#endif

extern void*
rpvalloc(size_t size);

extern void*
rppvalloc(size_t size);

extern size_t
rpmalloc_good_size(size_t size);

static size_t
test_system_page_size(void) {
#if defined(_WIN32)
	SYSTEM_INFO system_info;
	GetSystemInfo(&system_info);
	return (size_t)system_info.dwPageSize;
#else
	return (size_t)sysconf(_SC_PAGESIZE);
#endif
}

static int
test_page_aligned(const char* name, void* block, size_t size, size_t page_size) {
	if (!block || ((uintptr_t)block & (page_size - 1)) || (rpmalloc_usable_size(block) < size)) {
		fprintf(stderr, "FAIL: first allocation %s returned %p, not a page aligned block of %u bytes\n", name, block,
		        (unsigned int)size);
		return 1;
	}
	return 0;
}

int
main(void) {
	if (rpmalloc_config()->page_size) {
		printf("First call valloc, pvalloc and malloc_good_size tests skipped (allocator already initialized)\n");
		return 0;
	}
	const size_t page_size = test_system_page_size();
#if defined(__linux__)
	pid_t pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL: fork failed\n");
		return 1;
	}
	if (!pid) {
		const size_t size = 4 * 1024 * 1024;
		size_t good_size = rpmalloc_good_size(size);
		if ((good_size < size) || !rpmalloc_config()->page_size) {
			fprintf(stderr, "FAIL: first call malloc_good_size returned %u for %u bytes\n", (unsigned int)good_size,
			        (unsigned int)size);
			_exit(1);
		}
		_exit(0);
	}
	int status = 0;
	if ((waitpid(pid, &status, 0) != pid) || !WIFEXITED(status) || WEXITSTATUS(status)) {
		fprintf(stderr, "FAIL: first call malloc_good_size did not return\n");
		return 1;
	}
	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL: fork failed\n");
		return 1;
	}
	if (!pid) {
		const size_t size = 4 * 1024 * 1024;
		void* block = rpvalloc(size);
		_exit(test_page_aligned("valloc", block, size, page_size));
	}
	if ((waitpid(pid, &status, 0) != pid) || !WIFEXITED(status) || WEXITSTATUS(status))
		return 1;
#endif
	void* block = rppvalloc(100);
	if (test_page_aligned("pvalloc", block, page_size, page_size))
		return 1;
	rpfree(block);
	printf("First call valloc, pvalloc and malloc_good_size tests passed\n");
	return 0;
}
