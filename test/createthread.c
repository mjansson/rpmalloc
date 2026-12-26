/* SPDX-FileCopyrightText: 2026 Oleksandr Fedorov
 * SPDX-License-Identifier: Unlicense OR MIT
 */

// Allocates first thing in threads started with CreateThread, which the C runtime has no data for yet.
// errno is in that data, so reading it calls malloc, which is rpmalloc itself.
// The thread hangs if rpmalloc does that while creating the heap of the thread

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wnonportable-system-include-path"
#elif defined(_MSC_VER)
#pragma warning(disable : 5105)
#endif

#include <rpmalloc.h>

#include <stdio.h>
#include <windows.h>

// More than one, as a thread may get a spare heap
#define TEST_THREADS 8
#define TEST_TIMEOUT_MS 10000

static DWORD WINAPI
allocating_thread(void* allocated) {
	if (rpmalloc(1))
		SetEvent(allocated);
	// Stay alive, or the next thread reuses the heap of this one
	Sleep(INFINITE);
	return 0;
}

int
main(void) {
	// Each wait resets the event for the next thread
	HANDLE allocated = CreateEventA(0, FALSE, FALSE, 0);
	for (int ithread = 1; ithread <= TEST_THREADS; ++ithread) {
		CreateThread(0, 0, allocating_thread, allocated, 0, 0);
		if (WaitForSingleObject(allocated, TEST_TIMEOUT_MS) != WAIT_OBJECT_0) {
			fprintf(stderr, "CreateThread test failed: Thread %d of %d did not allocate\n", ithread, TEST_THREADS);
			return 1;
		}
	}
	printf("CreateThread test passed\n");
	return 0;
}
