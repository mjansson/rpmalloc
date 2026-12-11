# rpmalloc - General Purpose Memory Allocator
This library provides a public domain cross platform lock free thread caching 16-byte aligned memory allocator implemented in C. The latest source code is always available at https://github.com/mjansson/rpmalloc

Created by Mattias Jansson ([@maniccoder](https://twitter.com/maniccoder)) - Discord server for discussions at https://discord.gg/M8BwTQrt6c 

Platforms currently supported:

- Windows
- Linux
- MacOS
- iOS
- Android

The code should be easily portable to any platform with atomic operations and an mmap-style virtual memory management API. The API used to map/unmap memory pages can be configured in runtime to a custom implementation, as can the memory page size.

This library is put in the public domain; you can redistribute it and/or modify it without any restrictions. Or, if you choose, you can use it under the MIT license. The license is declared as the SPDX expression `Unlicense OR MIT`.

# Performance
We believe rpmalloc is faster than most popular memory allocators like tcmalloc, hoard, ptmalloc3 and others without causing extra allocated memory overhead in the thread caches compared to these allocators. We also believe the implementation to be easier to read and modify compared to these allocators, as it is a single source file of ~5900 lines of C code. All allocations have a natural 16-byte alignment.

The chart below shows throughput on the `rptest` benchmark, allocating randomly sized blocks in the `[16, 8000]` bytes range with a linear falloff distribution and cross-thread frees, as the number of threads scales from 1 to 16. Higher is better.

![rptest throughput, random [16,8000] bytes, 1-16 threads](benchmark/images/rptest-perf.png)

Peak resident memory for the same benchmark, lower is better:

![rptest peak memory, random [16,8000] bytes, 1-16 threads](benchmark/images/rptest-memory.png)

The numbers were collected on a 13th Gen Intel Core i7-13800H (14 cores / 20 threads) running Ubuntu 26.04, comparing rpmalloc against the current releases of several popular allocators. The actual numbers are not to be interpreted as absolute performance figures, but rather as relative comparisons between the different allocators. For a full allocator comparison across the mimalloc-bench benchmark suite, including peak memory usage, see the [BENCHMARKS](BENCHMARKS.md) file. The captured results and the script that produces these graphs live in the [benchmark](benchmark) directory. To measure rpmalloc in your own program, see [benchmarking your use case](#benchmarking-your-use-case).

# Required functions

The allocator is initialized automatically with default configuration on the first allocation request, so no explicit initialization is required. If you want to provide a custom memory interface or configuration you __MUST__ call the initialization function, either __rpmalloc_initialize__ or __rpmalloc_initialize_config__, before any other call into the allocator.

Before terminating your use of the allocator, you __SHOULD__ call __rpmalloc_finalize__ in order to release caches and unmap virtual memory, as well as prepare the allocator for global scope cleanup at process exit or dynamic library unload depending on your use case.

# Using
The easiest way to use the library is simply adding __rpmalloc.[h|c]__ to your project and compile them along with your sources. The allocator is completely self contained, you are not required to call the init/fini functions from your own code, but can do so in order to initialize and finalize the allocator in specific places or provide your own memory interface and/or configuration:

__rpmalloc_initialize__ : Call at process start to initialize the allocator, optionally passing a custom memory interface with functions to map, commit, decommit and unmap memory pages (pass null to use the default OS backed implementation)

__rpmalloc_initialize_config__ : Optional entry point to call at process start to initialize the allocator with a custom memory interface and/or a configuration of memory page size, huge page or transparent huge page usage, decommit behaviour, page naming and unmap-on-finalize behaviour

__rpmalloc_finalize__: Call at process exit to finalize the allocator

__rpmalloc_thread_initialize__: Call at each thread start to initialize the thread local data for the allocator (done automatically on the first allocation in a thread)

__rpmalloc_thread_finalize__: Call at each thread exit to finalize and release the thread heap for reuse by other threads (done automatically at thread exit on platforms supporting thread destructors)

__rpmalloc_thread_collect_unused__: Optionally call to collect all of the memory the calling thread heap holds without using it and decommit its free pages right away, as a thread about to stop allocating for a while can, instead of when the thread next allocates and frees through the decommit delay. __rpmalloc_thread_collect__ is the cheaper collect of what other threads freed into the heap, which leaves the heap what it keeps for its next allocations

__rpmalloc_thread_idle_begin__ / __rpmalloc_thread_idle_end__: Optionally call as a thread begins and ends waiting for work, as a worker of a thread pool does. A heap holds memory its thread does not use, freed by other threads or kept for its next allocations, and collects it as its thread allocates, which a waiting thread does not do. While the thread waits, __rpmalloc_reap_idle_heaps__ called periodically from any other thread collects that memory for it. The thread gets the same heap back at __rpmalloc_thread_idle_end__ or its first allocation, so the calls cost about an atomic operation each. See [collecting unused memory](#collecting-unused-memory) for an example

__rpmalloc_config__: Get the current runtime configuration of the allocator

Then simply use the __rpmalloc__/__rpfree__ and the other malloc style replacement functions. Remember all allocations are 16-byte aligned, so no need to call the explicit rpmemalign/rpaligned_alloc/rpposix_memalign functions unless you need greater alignment, they are simply wrappers to make it easier to replace in existing code.

If you wish to override the standard library malloc family of functions and have automatic initialization/finalization of process and threads, define __ENABLE_OVERRIDE__ to non-zero (default is 1) which will include the `malloc.c` file in compilation of __rpmalloc.c__, and then rebuild the library or your project where you added the rpmalloc source. If you compile rpmalloc as a separate static library and use only the overridden libc entry points (you call plain `malloc`/`free` but never any `rp*` function directly), the linker may not pull the rpmalloc object out of the archive, and the overrides will silently not take effect. To force its inclusion you must reference at least one symbol from the library: the easiest way is to include `rpmalloc.h` in at least one source file and call `rpmalloc_linker_reference` somewhere - it's a dummy empty function provided for exactly this purpose. This is not needed if you call `rpmalloc`/`rpfree` (or any other `rp*` function) directly, link the dynamic library, or use `LD_PRELOAD`/`DYLD_INSERT_LIBRARIES`. For C++ operator overrides the behaviour is platform specific. On Windows you must `#include <rpnew.h>` in exactly one source file (it defines the `new`/`delete` operators with external linkage and has no include guard, so including it in more than one translation unit causes duplicate symbol errors). On other platforms the `new`/`delete` operators are overridden automatically by the library - do not include `rpnew.h` there, as it will conflict with the operators already provided. The list of libc entry points replaced may not be complete, use libc/stdc++ replacement only as a convenience for testing the library on an existing code base, not a final solution.

For explicit first class heaps, see the __rpmalloc_heap_*__ API under [first class heaps](#first-class-heaps) section, requiring __RPMALLOC_FIRST_CLASS_HEAPS__ to be defined to 1 - default is 0, as it imposes a very slight performance hit in deallocation path from an extra conditinal instruction.

# Building
To compile as a static library run the configure python script which generates a Ninja build script, then build using ninja. The ninja build produces both a static and a dynamic library named `rpmalloc`.

By default the dynamic library can be used with `LD_PRELOAD`/`DYLD_INSERT_LIBRARIES` to inject in a preexisting binary, replacing any malloc/free family of function calls (when __ENABLE_OVERRIDE__ is defined to 1). This is only implemented for Linux and macOS targets. The list of libc entry points replaced may not be complete, use preloading as a convenience for testing the library on an existing binary, not a final solution.

The latest stable release is available in the main branch. For latest development code, use the develop branch.

# Configuration options
Detailed statistics are available if __ENABLE_STATISTICS__ is defined to 1 (default is 0, or disabled), either on compile command line or by setting the value in `rpmalloc.c`. This will cause a slight overhead in runtime to collect statistics for memory page and huge block operations.

Detection of allocations still outstanding at `rpmalloc_finalize` is enabled if __ENABLE_LEAK_DETECTION__ is defined to 1. It requires __ENABLE_STATISTICS__ for the allocation counters and follows it by default, except when building with __ENABLE_OVERRIDE__ where it defaults to 0: with the standard library override rpmalloc is the backing store for the C runtime's own allocations (such as per-thread TLS), which are still live at finalize and indistinguishable from application leaks. When __ENABLE_ASSERTS__ is also enabled a detected leak triggers an assert.

Integer safety checks on all calls are enabled if __ENABLE_VALIDATE_ARGS__ is defined to 1 (default is 0, or disabled), either on compile command line or by setting the value in `rpmalloc.c`. If enabled, size arguments to the global entry points are verified not to cause integer overflows in calculations.

Asserts are enabled if __ENABLE_ASSERTS__ is defined to 1 (default is 0, or disabled), either on compile command line or by setting the value in `rpmalloc.c`.

To include __malloc.c__ in compilation and provide overrides of standard library malloc entry points define __ENABLE_OVERRIDE__ to 1 (this is the default).

To enable support for first class heaps, define __RPMALLOC_FIRST_CLASS_HEAPS__ to 1 (default is 0, or disabled).

To use transparent huge pages by default in system mode `madvise`, define __ENABLE_THP__ to 1 (default is 0), see [transparent huge pages](#transparent-huge-pages).

The thread heap is a thread local variable declared with the TLS model in __TLS_MODEL__. It defaults to the initial-exec model on most platforms, and to the local-dynamic model in shared objects on Linux with a C library other than glibc, such as musl, which cannot load a library using initial-exec TLS with `dlopen`. Define __TLS_MODEL__ to override it, for example to `__attribute__((tls_model("initial-exec")))` in a shared object that is only loaded at program start, to `__attribute__((tls_model("local-dynamic")))` if loading a library fails because the static TLS space is exhausted, or to nothing to use the compiler default.

# Huge pages
The allocator has support for huge/large pages on Windows, Linux and MacOS. To enable it, pass a non-zero value in the config value `enable_huge_pages` when initializing the allocator with `rpmalloc_initialize_config`. Explicit huge pages require system configuration (a preallocated huge page pool on Linux, the `SeLockMemoryPrivilege` on Windows). At initialization rpmalloc checks whether huge pages are actually available (on Linux by probing a real huge page mapping, not just reading the configured huge page size). If huge pages were requested but are not available on the system, `rpmalloc_initialize`/`rpmalloc_initialize_config` returns -1 and leaves the allocator uninitialized (the effective `enable_huge_pages` is cleared), so you can detect this and re-initialize without huge pages if desired. A call made while the allocator is already initialized returns `RPMALLOC_ALREADY_INITIALIZED` (1) and leaves the configuration in use unchanged, so check for a negative value rather than any non-zero value when retrying without huge pages. On Linux, if an individual huge page backed mapping cannot later be served from the pool the allocator falls back to a normal mapping promoted to transparent huge pages. On Windows, large pages cannot be decommitted, so unused memory ranges are kept committed until unmapped when huge pages are enabled - on Linux unused memory ranges are decommitted if the kernel supports it (5.18 or later for huge page backed mappings).

On Linux and Android the allocator can instead use transparent huge pages, which need no system configuration or preallocated huge page pool, see [transparent huge pages](#transparent-huge-pages). The two are mutually exclusive, with `enable_huge_pages` taking precedence.

# Transparent huge pages
On Linux and Android the kernel can back memory by transparent huge pages (usually 2MiB). They mean fewer page faults and TLB misses, but a huge page is resident as soon as any part of it is used, so partly used memory costs more. rpmalloc follows the system mode in `/sys/kernel/mm/transparent_hugepage/enabled`:

| System mode | Default | `enable_thp` = 1 | `disable_thp` = 1 |
|---|---|---|---|
| `always` | managed by rpmalloc | managed by rpmalloc | off for the process |
| `madvise` | off | managed by rpmalloc | off for the process |
| `never` | off | off | off |

When rpmalloc manages huge pages, it uses them for huge blocks and for the small page spans of heaps using more than one huge page of them. It keeps the spans of the larger page types in normal pages, as their partly used pages would each hold a whole huge page.

Set `enable_thp` or `disable_thp` in the configuration passed to __rpmalloc_initialize_config__. Afterwards `enable_thp` tells whether transparent huge pages are in use. `disable_thp` turns them off for the whole process, including other libraries and child processes. With the standard library override, including `LD_PRELOAD`, rpmalloc is usually initialized before `main`, so instead define __ENABLE_THP__ to 1 when building to turn `enable_thp` on by default.

To check or change the system mode (the selected mode is in brackets; changing it requires root and lasts until reboot, add `transparent_hugepage=madvise` to the kernel command line to keep it):

```
cat /sys/kernel/mm/transparent_hugepage/enabled
echo madvise | sudo tee /sys/kernel/mm/transparent_hugepage/enabled
```

`AnonHugePages` in `/proc/<pid>/smaps_rollup` shows how much of a process is in huge pages. In mimalloc-bench, `enable_thp` in mode `madvise` was 1-3% faster on average for 17-18% more peak memory, and it costs most in programs with many threads using little memory each.

# Benchmarking your use case
Allocator performance depends on the allocation pattern, the thread count and the system configuration, so measure your own program with its real workload. On Linux, build rpmalloc as a dynamic library and preload it, with no need to relink (`DYLD_INSERT_LIBRARIES` on macOS):

```
cc -O2 -fPIC -shared -pthread -o librpmalloc.so rpmalloc/rpmalloc.c
LD_PRELOAD=$PWD/librpmalloc.so /usr/bin/time -f "%e s, %M KiB peak" ./program arguments
```

- Use the compiler flags, defines and transparent huge page mode of production. In mode `madvise`, compare with a build with `-DENABLE_THP=1`.
- Run on an idle machine, pinned to the cores and thread count of production (for example `taskset -c 0-7`), at least three times per configuration.
- On machines with many cores the peak reported by `time` can miss memory of multi-threaded programs; sampling `Rss` in `/proc/<pid>/smaps_rollup` gives the exact peak.
- When comparing with other allocators, check whether they use huge pages by default, as mimalloc does (`MIMALLOC_ALLOW_THP=0` turns it off).
- To see where memory goes, build with __ENABLE_STATISTICS__ defined to 1 and call `rpmalloc_dump_statistics(stdout)` before exit (not for timing runs).

# Quick overview
The allocator uses separate heaps for each thread and partitions memory blocks according to a preconfigured set of size classes, up to 2MiB. Huge blocks above this limit are mapped and unmapped directly. Blocks are allocated from a `page` of multiple blocks, all of the same size class. Each `page` is one of four page types, small, medium-small, medium-large or large, depending on the size class. Each `page` belongs to an even larger `span` of pages, each of the same page type.

# Implementation details
The allocator is based on a fixed span alignment of 256MiB, a fixed page alignment per page type, and 16 byte block alignment within the page. The span alignment is achieved by oversizing the memory mapping and aligning the returned virtual memory address to the required boundary (on POSIX systems the excess address range is immediately unmapped). By aligning to fixed sizes the free operation can locate the span and page headers without having to do a table lookup by simply masking out the low bits of the block address.

Memory blocks are divided into the four page types. Small pages have blocks in [0, 4096] bytes, medium-small pages blocks in (4096, 32768] bytes, medium-large pages blocks in (32768, 262144] bytes, and large pages blocks in (262144, 2097152] bytes. The page types use page sizes of 64KiB, 1MiB, 4MiB and 16MiB respectively, and are further divided in block size classes, where the smallest block sizes have a fixed granularity and interval of 16 bytes, and larger blocks have a variable interval to limit overhead to a fixed ratio.

Each span belongs to a single heap that owns all contained pages and blocks. To avoid locks, each page is completely owned by the allocating thread, and all cross-thread deallocations will be deferred to the owner thread through a separate atomic free list per page.

# Memory mapping
By default the allocator uses OS APIs to map virtual memory pages as needed, either `VirtualAlloc` on Windows or `mmap` on POSIX systems. If you want to use your own custom memory mapping provider you can use __rpmalloc_initialize__ or __rpmalloc_initialize_config__ and pass a memory interface with function pointers to map, commit, decommit and unmap virtual memory. The map function should reserve the requested number of bytes, the commit and decommit functions control whether a range of the mapping is backed by physical memory, and the unmap function should release the entire mapped range. If you provide either a map or unmap function you must provide both, or the default implementation will be used for all functions.

The returned memory address from the memory map function MUST be aligned to the requested alignment, which is either zero or the span size. The map function can store an alignment offset and the actual mapped size in the provided output parameters, which will be passed back to the unmap function when the entire mapped range is released.

Memory mapping requests are always done in multiples of the memory page size. You can specify a custom page size when initializing rpmalloc with __rpmalloc_initialize_config__, or pass 0 to let rpmalloc determine the system memory page size using OS APIs. The page size MUST be a power of two.

On macOS mmap requests are tagged with tag 240 for easy identification with the vmmap tool.

# Memory fragmentation
There is no memory fragmentation by the allocator in the sense that it will not leave unallocated and unusable "holes" in the memory pages by calls to allocate and free blocks of different sizes. This is due to the fact that the memory pages allocated for each size class is split up in perfectly aligned blocks which are not reused for a request of a different size. The block freed by a call to `rpfree` will always be immediately available for an allocation request within the same size class.

However, there is memory fragmentation in the meaning that a request for x bytes followed by a request of y bytes where x and y are at least one size class different in size will return blocks that are at least one memory page apart in virtual address space. Only blocks of the same size will potentially be within the same memory page span.

rpmalloc keeps an "active page" and free list for each size class. This means back-to-back allocations will most likely be served from within the same memory page (unless the page runs out of free blocks). The rpmalloc implementation will also use any "holes" in semi-filled memory pages before initializing blocks in a new page.

# First class heaps
rpmalloc provides a first class heap type with explicit heap control API. Heaps are maintained with calls to __rpmalloc_heap_acquire__ and __rpmalloc_heap_release__ and allocations/frees are done with __rpmalloc_heap_alloc__ and __rpmalloc_heap_free__. See the `rpmalloc.h` documentation for the full list of functions in the heap API. The main use case of explicit heap control is to scope allocations in a heap and release everything with a single call to __rpmalloc_heap_free_all__ without having to maintain ownership of memory blocks. Note that the heap API is not thread-safe, the caller must make sure that each heap is only used in a single thread at any given time.

# Producer-consumer scenario
Compared to the some other allocators, rpmalloc does not suffer as much from a producer-consumer thread scenario where one thread allocates memory blocks and another thread frees the blocks. In some allocators the free blocks need to traverse both the thread cache of the thread doing the free operations as well as the global cache before being reused in the allocating thread. In rpmalloc the freed blocks are deferred to the owning thread and will be reused as soon as that thread needs more blocks. This enables faster release of completely freed memory pages as blocks in a memory page will not be aliased between different owning threads.

# Collecting unused memory
A thread heap holds memory its thread does not use: blocks other threads freed into it, and free blocks and pages kept for its next allocations. The heap collects this memory as its thread allocates, so a thread that stops allocating keeps it. Two calls give it back:

- __rpmalloc_thread_collect_unused__ collects it right away, on the calling thread. Call it when a thread is about to stop allocating for a while, for example a loader thread that has finished and sleeps until the next load.
- __rpmalloc_thread_idle_begin__ and __rpmalloc_thread_idle_end__ around the wait of a thread pool worker leave the collection to another thread calling __rpmalloc_reap_idle_heaps__. Only heaps idle for the given time are reaped, so a worker that gets work again soon pays only for the two calls, about an atomic operation each.

As an example, a server runs 32 worker threads. A burst of requests leaves each worker heap holding blocks freed by the other workers and pages emptied at the end of the burst, and then the server is idle for an hour. With the idle calls around the wait and a reap every second, most of that memory is decommitted within a couple of seconds of the workers going idle, rather than staying committed until the next burst.

```
static void
worker_thread(work_queue_t* queue) {
	for (;;) {
		job_t* job = work_queue_try_pop(queue);
		if (!job) {
			rpmalloc_thread_idle_begin();
			job = work_queue_wait_pop(queue);  // Blocks until work arrives, without allocating
			rpmalloc_thread_idle_end();
		}
		job_run(job);
	}
}

static void
reap_thread(void) {
	for (;;) {
		thread_sleep_ms(1000);
		// Heaps idle for at least 1000ms, until a call reaps fewer than its limit of 64
		while (rpmalloc_reap_idle_heaps(1000, 0) == 64)
			;
	}
}
```

Allocating and freeing between the two calls is safe. An allocation takes the heap back as __rpmalloc_thread_idle_end__ does, waiting for a reap of the heap to finish if one is running, and the __rpmalloc_thread_idle_end__ call after it does nothing. The heap is then not idle for the rest of the wait, and reaps skip it until the thread calls __rpmalloc_thread_idle_begin__ again, so the wait itself should not allocate. A free leaves the heap idle, and is handled as a free by another thread. Calling either function twice in a row does nothing more. Threads using first class heaps are not left idle.

# Best case scenarios
Threads that keep ownership of allocated memory blocks within the thread and free the blocks from the same thread will have optimal performance.

Threads that have allocation patterns where the difference in memory usage high and low water marks fit within the free page retention thresholds in the allocator will never decommit or recommit memory pages and have optimal performance.

# Worst case scenarios
Since each heap maps a span of memory pages per page type, a thread that allocates just a few blocks of each size class (16, 32, ...) for many size classes will commit a memory page for each used size class, while only using a small fraction of the committed memory. However, memory pages are committed on demand and blocks are initialized only as needed, so the actual amount of touched physical memory is far lower than the mapped address space. Free memory pages are reused by all size classes of the same page type.

Threads that perform a lot of allocations and deallocations in a pattern that have a large difference in high and low water marks, and that difference is larger than the free page retention thresholds, will cause memory pages to be repeatedly decommitted and recommitted. This can be mitigated by setting `disable_decommit` in the configuration (at the cost of higher average memory overhead).

# Caveats
To guarantee the fixed span alignment the implementation oversizes the memory mapping and aligns the returned address to the span size boundary. On POSIX systems the excess address range is immediately unmapped, while on Windows the entire mapping is retained as the OS does not support partial release. Since the extra memory pages are never touched the oversized mapping will not result in extra physical memory usage, but rather only increase virtual memory address space.

All entry points assume the passed values are valid, for example passing an invalid pointer to free would most likely result in a segmentation fault. __The library does not try to guard against errors!__.

# Other languages

[Johan Andersson](https://github.com/repi) at Embark has created a Rust wrapper available at [rpmalloc-rs](https://github.com/EmbarkStudios/rpmalloc-rs)

[Stas Denisov](https://github.com/nxrighthere) has created a C# wrapper available at [Rpmalloc-CSharp](https://github.com/nxrighthere/Rpmalloc-CSharp)

# License

This project is licensed under the SPDX expression:

```
SPDX-License-Identifier: Unlicense OR MIT
```

You may choose to use it either as public domain software under
[The Unlicense](LICENSES/Unlicense.txt), or under the [MIT License](LICENSES/MIT.txt),
at your option. The full license texts are available in the [`LICENSES/`](LICENSES)
directory.
