# rpmalloc - General Purpose Memory Allocator
This library provides a public domain cross platform thread caching 16-byte aligned memory allocator implemented in C, lock free in its common allocation and free paths. The latest source code is always available at https://github.com/mjansson/rpmalloc

Created by Mattias Jansson ([@maniccoder](https://twitter.com/maniccoder)) - Discord server for discussions at https://discord.gg/M8BwTQrt6c 

Platforms currently supported:

- Windows
- Linux
- MacOS
- iOS
- Android

The code should be easily portable to any platform with C11 atomic operations and an mmap-style virtual memory management API. The API used to map, commit, decommit and unmap memory pages can be configured in runtime to a custom implementation, as can the memory page size used with it.

This library is put in the public domain; you can redistribute it and/or modify it without any restrictions. Or, if you choose, you can use it under the MIT license. The license is declared as the SPDX expression `Unlicense OR MIT`.

# Performance
We believe rpmalloc is faster than most popular memory allocators like tcmalloc, hoard, ptmalloc3 and others without causing extra allocated memory overhead in the thread caches compared to these allocators. We also believe the implementation to be easier to read and modify compared to these allocators, as it is a single source file of ~7500 lines of C code. All allocations have a natural 16-byte alignment.

The chart below shows throughput, in memory operations per CPU second, on the `rptest` benchmark, allocating randomly sized blocks in the `[16, 8000]` bytes range with a linear falloff distribution and cross-thread frees, as the number of threads scales from 1 to 16. Higher is better.

![rptest throughput, random [16,8000] bytes, 1-16 threads](benchmark/images/rptest-perf.png)

Peak resident memory for the same benchmark, lower is better:

![rptest peak memory, random [16,8000] bytes, 1-16 threads](benchmark/images/rptest-memory.png)

The rptest numbers were collected on an AMD Ryzen AI MAX+ 395 (Zen 5, 16 cores / 32 threads on two CCDs of 8 cores) running Ubuntu 26.04.1 LTS with Linux 7.0, glibc 2.43 and transparent huge pages in mode `madvise`, comparing rpmalloc (develop 186cead) against several popular allocators, each loaded with `LD_PRELOAD`, and the glibc allocator, each point being the median of three runs. rpmalloc has the highest throughput from 5 threads up, and most allocators show a step at 9 threads, where the threads no longer fit on one CCD. The actual numbers are not to be interpreted as absolute performance figures, but rather as relative comparisons between the different allocators. The command, the allocator versions and builds, the captured results and the script that produces these graphs live in the [benchmark](benchmark) directory. For a full allocator comparison across the mimalloc-bench benchmark suite, including peak memory usage, see the [BENCHMARKS](BENCHMARKS.md) file, a separate run on the same machine and a native Windows run on another, with the allocator versions listed there. To measure rpmalloc in your own program, see [benchmarking your use case](#benchmarking-your-use-case).

# Required functions

The allocator is initialized automatically with default configuration on the first allocation request, so no explicit initialization is required. If you want to provide a custom memory interface or configuration you __MUST__ call the initialization function, either __rpmalloc_initialize__ or __rpmalloc_initialize_config__, before any other call into the allocator. A call made after the allocator is initialized applies neither: __rpmalloc_initialize_config__ then returns `RPMALLOC_ALREADY_INITIALIZED` (1), and __rpmalloc_initialize__ returns 0.

Before terminating your use of the allocator, you __SHOULD__ call __rpmalloc_finalize__ in order to release the heap of the calling thread and the cached huge block mappings, as well as prepare the allocator for global scope cleanup at process exit or dynamic library unload depending on your use case. The rest of the mapped memory, every block still allocated included (except the huge blocks a thread heap or a released first class heap allocated in an earlier initialization without `unmap_on_finalize`, which stay mapped), is only unmapped if `unmap_on_finalize` is set in the configuration (ignored when building with __ENABLE_OVERRIDE__), which a dynamic library with rpmalloc compiled in needs to return its memory before it is unloaded. The configuration stays in effect after a finalize for the next initialization made without one, including the implicit initialization of an allocation.

# Using
The easiest way to use the library is simply adding __rpmalloc.[h|c]__ to your project and compile them along with your sources, keeping __malloc.c__ next to __rpmalloc.c__, which includes it. The allocator is completely self contained, you are not required to call the init/fini functions from your own code, but can do so in order to initialize and finalize the allocator in specific places or provide your own memory interface and/or configuration:

__rpmalloc_initialize__ : Call at process start to initialize the allocator, optionally passing a custom memory interface with functions to map, commit, decommit and unmap memory pages (pass null to use the default OS backed implementation)

__rpmalloc_initialize_config__ : Optional entry point to call at process start to initialize the allocator with a custom memory interface and/or a configuration of memory page size, huge page or transparent huge page usage, decommit behaviour, reserve-only mapping, page naming and unmap-on-finalize behaviour. The configuration in effect is copied back to the passed configuration

__rpmalloc_finalize__: Call at process exit to finalize the allocator

__rpmalloc_thread_initialize__: Call at each thread start to initialize the thread local data for the allocator (done automatically on the first allocation in a thread)

__rpmalloc_thread_finalize__: Call at each thread exit to finalize and release the thread heap for reuse by other threads (done automatically at thread exit on platforms supporting thread destructors)

__rpmalloc_thread_collect_unused__: Optionally call to collect all of the memory the calling thread heap holds without using it and right away decommit its free pages beyond the few small and medium-small pages it keeps for reuse, as a thread about to stop allocating for a while can, instead of when the thread next allocates and frees through the decommit delay. __rpmalloc_thread_collect__ is the cheaper collect of what other threads freed into the full pages of the heap, which leaves the heap what it keeps for its next allocations

__rpmalloc_thread_trim__: Optionally call to release the memory of every free page of the calling thread heap and of the cached huge block mappings of all threads at a moment the program chooses, as between phases of work, whatever the decommit configuration. With `disable_decommit` set the pages stay committed and only their physical memory is released (default memory interface without huge pages only)

__rpmalloc_thread_set_decommit_policy__: Optionally set how the free pages of the calling thread heap beyond the few it keeps for reuse are decommitted until the thread is finalized: `RPMALLOC_DECOMMIT_DEFAULT` (after the decommit delay), `RPMALLOC_DECOMMIT_OFF` (kept committed until a collect or trim call, for a latency sensitive thread) or `RPMALLOC_DECOMMIT_IMMEDIATE` (as they are freed)

__rpmalloc_thread_idle_begin__ / __rpmalloc_thread_idle_end__: Optionally call as a thread begins and ends waiting for work, as a worker of a thread pool does. A heap holds memory its thread does not use, freed by other threads or kept for its next allocations, and collects it as its thread allocates, which a waiting thread does not do. While the thread waits, __rpmalloc_reap_idle_heaps__ called periodically from any other thread collects that memory for it. The thread gets the same heap back at __rpmalloc_thread_idle_end__ or its first allocation, so the calls cost about an atomic operation each. See [collecting unused memory](#collecting-unused-memory) for an example

__rpmalloc_config__: Get the current runtime configuration of the allocator

__rpmalloc_is_thread_initialized__: Query if the calling thread has a heap

__rpmalloc_global_statistics__ / __rpmalloc_thread_statistics__ / __rpmalloc_dump_statistics__: Get global or per-thread statistics, or print them in human readable form, when built with __ENABLE_STATISTICS__

Then simply use the __rpmalloc__/__rpfree__ and the other malloc style replacement functions (__rpcalloc__, __rprealloc__, __rpzalloc__, __rpmalloc_usable_size__ and the aligned variants). __rpcalloc__, __rpzalloc__ and the zeroing aligned functions zero the requested size, not the bytes beyond it up to the usable size of the block. Remember all allocations are 16-byte aligned, so no need to call the explicit rpmemalign/rpaligned_alloc/rpposix_memalign functions unless you need greater alignment, which must be a power of two below `RPMALLOC_MAX_ALIGNMENT` (256KiB), an alignment of zero being no alignment: for an alignment that is not a power of two or is 256KiB or more __rpmemalign__, __rpaligned_alloc__ and the other aligned functions return null and set `errno` to `EINVAL`, also with a size above `PTRDIFF_MAX`. __rpposix_memalign__ returns `EINVAL` for an alignment that is not a power of two multiple of `sizeof(void*)`, zero included, as POSIX requires, and `ENOMEM` for an alignment of 256KiB or more, setting `errno` to the error it returns. __rpaligned_realloc__ takes the flags `RPMALLOC_NO_PRESERVE`, to not copy the content, and `RPMALLOC_GROW_OR_FAIL`, to return null instead of allocating a new block, in which case the block stays valid. A huge block at its block start still grows in place within its mapping. With no alignment or one of up to 256 bytes a huge block is kept for any size up to its capacity, its usable size from its block start: a huge block realigned within its mapping, as __rpaligned_alloc__ returns for a larger alignment, may come back at its block start, at a different address with its content moved there, so always use the returned pointer. A larger alignment keeps only a block aligned to it, for a size up to its usable size. A huge block kept for less than half its size is shrunk in place, decommitting its tail. The library version is in `RPMALLOC_VERSION` and `RPMALLOC_VERSION_NUMBER` in `rpmalloc.h`.

If you wish to override the standard library malloc family of functions, define __ENABLE_OVERRIDE__ to non-zero (default is 1), which enables the overrides in the `malloc.c` file included at the end of __rpmalloc.c__, and then rebuild the library or your project where you added the rpmalloc source. If you compile rpmalloc as a separate static library and use only the overridden libc entry points (you call plain `malloc`/`free` but never any `rp*` function directly), the linker may not pull the rpmalloc object out of the archive, and the overrides will silently not take effect. To force its inclusion you must reference at least one symbol from the library: the easiest way is to include `rpmalloc.h` in at least one source file and call `rpmalloc_linker_reference` somewhere - it's a dummy empty function provided for exactly this purpose. This is not needed if you call `rpmalloc`/`rpfree` (or any other `rp*` function) directly, link the dynamic library, or use `LD_PRELOAD`/`DYLD_INSERT_LIBRARIES`. For C++ operator overrides the behaviour is platform specific. On Windows you must `#include <rpnew.h>` in exactly one source file (it defines the `new`/`delete` operators with external linkage and has no include guard, so including it in more than one translation unit causes duplicate symbol errors). On other platforms the `new`/`delete` operators are overridden automatically by the library - do not include `rpnew.h` there, as it will conflict with the operators already provided. The `reallocf` of the override frees the block and returns null when the reallocation fails, as on the BSDs and macOS, and otherwise reallocates as `realloc` does. Its `malloc_good_size` returns the size an allocation of the given size rounds up to, the usable size of a new block of that size, also with transparent huge pages, and the size itself above `PTRDIFF_MAX`, which every allocation fails. The list of libc entry points replaced may not be complete, use libc/stdc++ replacement only as a convenience for testing the library on an existing code base, not a final solution.

For explicit first class heaps, see the __rpmalloc_heap_*__ API under [first class heaps](#first-class-heaps) section, requiring __RPMALLOC_FIRST_CLASS_HEAPS__ to be defined to 1 both when compiling __rpmalloc.c__ and in the code including `rpmalloc.h`, which declares the heap API only then - default is 0, as it imposes a very slight performance hit in deallocation path from an extra conditional instruction.

# Building
To build the libraries run the `configure.py` python script, which generates a Ninja build script (`build.ninja`), then build using ninja. The ninja build produces both a static and a dynamic library named `rpmalloc`, in debug and release configurations unless others are selected with `-c`, along with the test programs. The dynamic library and the test programs are not built for Android and iOS targets, and the dynamic library is compiled with __ENABLE_DYNAMIC_LINK__ defined to 1.

By default the dynamic library can be used with `LD_PRELOAD`/`DYLD_INSERT_LIBRARIES` to inject in a preexisting binary, replacing any malloc/free family of function calls (when __ENABLE_OVERRIDE__ is defined to 1). This is only implemented for Linux and macOS targets. The list of libc entry points replaced may not be complete, use preloading as a convenience for testing the library on an existing binary, not a final solution.

The latest stable release is available in the main branch. For latest development code, use the develop branch.

# Configuration options
Detailed statistics are available if __ENABLE_STATISTICS__ is defined to 1 (default is 0, or disabled), either on compile command line or by setting the value in `rpmalloc.c`. This will cause a slight overhead in runtime to collect statistics for memory page, huge block and per size class operations.

Statistics of first class heaps, returned by __rpmalloc_heap_statistics__, are gathered if __RPMALLOC_HEAP_STATISTICS__ is defined to 1 (default is 0) when compiling `rpmalloc.c`.

Detection of allocations still outstanding at `rpmalloc_finalize` is enabled if __ENABLE_LEAK_DETECTION__ is defined to 1. It requires __ENABLE_STATISTICS__ for the allocation counters and follows it by default, except when building with __ENABLE_OVERRIDE__ where it defaults to 0: with the standard library override rpmalloc is the backing store for the C runtime's own allocations (such as per-thread TLS), which are still live at finalize and indistinguishable from application leaks. With leak detection `rpmalloc_dump_statistics` reports the outstanding block count, and when __ENABLE_ASSERTS__ is also enabled a leak detected at finalize triggers an assert.

Arguments are checked in every build. An alignment that is not a power of two fails with null and `errno` set to `EINVAL`, also for the `aligned_alloc`, `memalign` and `_aligned_malloc` of the standard library override, where zero is no alignment as for the `rp*` functions, and only `posix_memalign` returns `EINVAL` for it. A size above `PTRDIFF_MAX` fails with null and `errno` set to `ENOMEM`, as with glibc, leaving the block of a reallocation valid (`reallocf` frees it), and the size multiplication of the calloc style functions is checked for overflow.

Asserts are enabled if __ENABLE_ASSERTS__ is defined to 1 (default is 0, or disabled), either on compile command line or by setting the value in `rpmalloc.c`. A failed assert calls the `error_callback` of the memory interface passed at initialization if it is set, with the assert message, the failed condition and the source file and line, and otherwise the standard `assert()`. The callback can be called inside the allocator with locks held, so it must not call into rpmalloc (with the standard library override, nothing that allocates), and if it returns, execution continues past the failed check.

The overrides of standard library malloc entry points in __malloc.c__ are enabled if __ENABLE_OVERRIDE__ is defined to 1 (this is the default). With the override the `unmap_on_finalize` configuration option is ignored, as rpmalloc then backs memory the C runtime still uses after finalize. With glibc the override needs GCC, Clang or TinyCC: glibc defines `__attribute__` away for other compilers, which drops the aliases the override is made of, and the program keeps the glibc allocator.

On POSIX platforms rpmalloc registers handlers with `pthread_atfork` that make it usable in the child of a `fork` of a multithreaded program, which has only the forking thread. They take no lock, so they cannot deadlock the program. The memory in the heaps in use at the fork, those of the other threads and first class heaps, stays allocated in the child and is not unmapped by `rpmalloc_finalize`. On Linux and Android the child keeps the heap of its thread and the free memory the heaps share. Other platforms copy the memory of the program while its other threads run, and the child starts with a new heap and reuses no free memory from before the fork. There the child must not free blocks from before the fork that were allocated by threads that have exited, as another thread can have been taking their pages over, and not allocate from first class heaps with their own memory interface or mapping name. None of this applies to a program that never had another thread, which macOS, FreeBSD, DragonFly and glibc from version 2.32 tell. A fork handler registered before the ones of rpmalloc must not start threads that use rpmalloc in the child, and on platforms other than Linux and Android must not use it itself. The child must not use rpmalloc either if memory is pinned for a device, as the registered buffers of io_uring, in a memory page or huge page with other blocks of rpmalloc, which Linux copies while other threads write it. Define __ENABLE_FORK_HANDLER__ to 0 to not register the handlers (default is 1).

To enable support for first class heaps, define __RPMALLOC_FIRST_CLASS_HEAPS__ to 1 (default is 0, or disabled).

To use transparent huge pages for small page spans too by default in system mode `madvise`, define __ENABLE_THP__ to 1 (default is 0, huge blocks only), see [transparent huge pages](#transparent-huge-pages).

When building rpmalloc as a Windows DLL define __ENABLE_DYNAMIC_LINK__ to 1 (default is 0), the DLL then initializes the allocator when loaded, finalizes it when unloaded (not at process termination), and initializes and finalizes threads as they attach and detach.

To never decommit or never unmap memory, define __ENABLE_DECOMMIT__ or __ENABLE_UNMAP__ to 0 (default is 1). With __ENABLE_DECOMMIT__ at 0 the `disable_decommit` configuration option is set at initialization.

Medium pages (blocks of 4KiB to 256KiB) start their blocks a cache color offset of up to 4032 bytes past the page start, taken from a hash of the page address, so the blocks of different pages do not all start in the same few cache sets. Blocks in medium pages are then aligned to 64 bytes, and aligned allocations above that are over-allocated and realigned within the block. Define __ENABLE_CACHE_COLORING__ to 0 to start the blocks at the page start (default is 1).

Tuning values can be overridden on the compile command line, among them __PAGE_DECOMMIT_DELAY_MS__ (default 250), the delay before a heap gives up the free pages it has not reused beyond the few it keeps, __PAGE_SHARE_DELAY_MS__ (1000), the time the free pages a thread heap gave up stay committed for any thread heap to take before they are decommitted, 0 to decommit them right away, __PAGE_SHARE_USED_PERCENT__ (20), __PAGE_SHARE_MIN_SIZE__ (64MiB) and __PAGE_SHARE_MAX_SIZE__ (1GiB), the most memory these pages hold, in percent of the memory committed in the other pages of the thread heaps and between the two sizes in bytes, __HEAP_ORPHAN_DELAY_MS__ (1000), the time a released heap keeps its pages before handing them to the orphan lists, __THREAD_FREE_CHAIN_LIMIT_BYTES__ (256KiB), the blocks a thread chains for a page of another heap before handing them over, and __HUGE_CACHE_SLOT_COUNT__ (32), the number of huge block cache entries, 0 to disable the cache.

The thread heap is a thread local variable declared with the TLS model in __TLS_MODEL__. It defaults to the initial-exec model on most platforms, to the local-dynamic model in shared objects on Linux with a C library other than glibc, such as musl, which cannot load a library using initial-exec TLS with `dlopen`, and on Android from API level 29 when built with NDK 26 or clang 17 or later, and to the compiler default with MSVC and in other Android builds. Define __TLS_MODEL__ to override it, for example to `__attribute__((tls_model("initial-exec")))` in a shared object that is only loaded at program start, to `__attribute__((tls_model("local-dynamic")))` if loading a library fails because the static TLS space is exhausted, or to nothing to use the compiler default.

# Huge pages
The allocator has support for huge/large pages on Windows, Linux and MacOS (x86-64 only, Apple silicon has no huge page support). To enable it, pass a non-zero value in the config value `enable_huge_pages` when initializing the allocator with `rpmalloc_initialize_config`. Explicit huge pages require system configuration (a preallocated or overcommitted huge page pool on Linux, the `SeLockMemoryPrivilege` on Windows). At initialization rpmalloc checks whether huge pages are actually available (on Linux by probing a real huge page mapping, not just reading the configured huge page size). If huge pages were requested but are not available on the system, `rpmalloc_initialize_config` returns -1 and leaves the allocator uninitialized (the effective `enable_huge_pages` is cleared), so you can detect this and re-initialize without huge pages if desired. A finalize keeps the configuration, so an initialization after it requests huge pages again, also the implicit initialization of an allocation. If huge pages are no longer available, that allocation returns null and the next one initializes on normal pages. A call made while the allocator is already initialized returns `RPMALLOC_ALREADY_INITIALIZED` (1) and leaves the configuration in use unchanged, so check for a negative value rather than any non-zero value when retrying without huge pages. With huge pages the memory page size is the huge page size, and the page types smaller than it (64KiB and 1MiB pages with 2MiB huge pages) are not decommitted. On Linux, if an individual huge page backed mapping cannot later be served from the pool the allocator falls back to a normal mapping promoted to transparent huge pages, and on macOS and Windows a failed superpage or large page mapping falls back to normal pages. On Windows, large pages cannot be decommitted, so unused memory ranges are kept committed until unmapped when huge pages are enabled - on Linux unused memory ranges are decommitted if the kernel supports it (5.18 or later for huge page backed mappings).

On Linux and Android the allocator can instead use transparent huge pages, which need no system configuration or preallocated huge page pool, see [transparent huge pages](#transparent-huge-pages). The two are mutually exclusive, with `enable_huge_pages` taking precedence.

# Transparent huge pages
On Linux and Android the kernel can back memory by transparent huge pages (usually 2MiB). They mean fewer page faults and TLB misses, but a huge page is resident as soon as any part of it is used, so partly used memory costs more. rpmalloc follows the system mode in `/sys/kernel/mm/transparent_hugepage/enabled` (or in the `hugepages-<size>kB/enabled` file of the huge page size when that is not `inherit`, and off for a process with transparent huge pages disabled):

| System mode | Default | `enable_thp` = 1 | `disable_thp` = 1 |
|---|---|---|---|
| `always` | managed by rpmalloc | managed by rpmalloc | off for the process |
| `madvise` | huge blocks | managed by rpmalloc | off for the process |
| `never` | off | off | off |

When rpmalloc manages huge pages, it uses them for huge blocks (with huge pages of at most 2MiB) and for the small page spans of heaps using more than one huge page of them (with huge pages smaller than the 256MiB span, so not the 512MiB huge pages of systems with 64KiB base pages). It keeps the spans of the larger page types in normal pages, as their partly used pages would each hold a whole huge page. A huge block mapping is rounded up to whole huge pages when that adds at most an eighth of its size. By default in mode `madvise` only huge blocks use huge pages, which costs little memory, while the small page spans can keep a huge page resident per thread heap.

Set `enable_thp` or `disable_thp` in the configuration passed to __rpmalloc_initialize_config__. Afterwards `enable_thp` tells whether transparent huge pages are in use for small page spans. `disable_thp` turns them off for the whole process, including other libraries and child processes. With the standard library override, including `LD_PRELOAD`, rpmalloc is usually initialized before `main`, so instead define __ENABLE_THP__ to 1 when building to turn `enable_thp` on by default. To keep huge blocks out of huge pages in mode `madvise`, set `disable_thp` or the huge page mode of a heap to `RPMALLOC_HUGE_PAGES_OFF`. With first class heaps, __rpmalloc_heap_set_huge_pages__ requests (`RPMALLOC_HUGE_PAGES_ON`) or refuses (`RPMALLOC_HUGE_PAGES_OFF`) transparent huge pages for the huge blocks of one heap instead of following the process configuration, unless the system mode is `never`, `disable_thp` is set, explicit huge pages are in use or a custom memory interface is used.

To check or change the system mode (the selected mode is in brackets; changing it requires root and lasts until reboot, add `transparent_hugepage=madvise` to the kernel command line to keep it):

```
cat /sys/kernel/mm/transparent_hugepage/enabled
echo madvise | sudo tee /sys/kernel/mm/transparent_hugepage/enabled
```

`AnonHugePages` in `/proc/<pid>/smaps_rollup` shows how much of a process is in huge pages. In mimalloc-bench in mode `madvise`, huge pages for huge blocks were 3% faster on average than none for 1% more peak memory, and `enable_thp` was another 1% faster for 19% more peak memory, costing most in programs with many threads using little memory each.

# Benchmarking your use case
Allocator performance depends on the allocation pattern, the thread count and the system configuration, so measure your own program with its real workload. On Linux, build rpmalloc as a dynamic library and preload it, with no need to relink (`DYLD_INSERT_LIBRARIES` on macOS):

```
cc -O2 -fPIC -shared -pthread -o librpmalloc.so rpmalloc/rpmalloc.c
LD_PRELOAD=$PWD/librpmalloc.so /usr/bin/time -f "%e s, %M KiB peak" ./program arguments
```

- Use the compiler flags, defines and transparent huge page mode of production. In mode `madvise`, compare with a build with `-DENABLE_THP=1`.
- Run on an idle machine, pinned to the cores and thread count of production (for example `taskset -c 0-7`), at least three times per configuration.
- On machines with many cores the peak reported by `time` can miss memory of multi-threaded programs; sampling `Rss` in `/proc/<pid>/smaps_rollup`, which is exact, gives a better peak.
- When comparing with other allocators, check whether they use huge pages by default, as mimalloc does (`MIMALLOC_ALLOW_THP=0` turns it off).
- To see where memory goes, build with __ENABLE_STATISTICS__ defined to 1 and call `rpmalloc_dump_statistics(stdout)` before exit (not for timing runs).

# Quick overview
The allocator uses separate heaps for each thread and partitions memory blocks according to a preconfigured set of size classes, up to 2MiB. Huge blocks above this limit are mapped directly, and when freed their mappings are kept in a bounded huge block cache for reuse. Blocks are allocated from a `page` of multiple blocks, all of the same size class. Each `page` is one of four page types, small, medium-small, medium-large or large, depending on the size class. Each `page` belongs to an even larger `span` of pages, each of the same page type.

# Implementation details
The allocator is based on a fixed span alignment of 256MiB, a fixed page alignment per page type, and 16 byte block alignment within the page. The span alignment is achieved by oversizing the memory mapping and aligning the returned virtual memory address to the required boundary (on POSIX systems the excess address range is immediately unmapped, on Windows versions providing `VirtualAlloc2` the mapping is aligned directly). A span starts with a slot table mapping each 64KiB slot of the span to the page holding it, followed by the page structures, so the free operation locates the span by masking out the low bits of the block address and the page with a single load from the slot table, without a global lookup table.

Memory blocks are divided into the four page types. Small pages have blocks in [0, 4096] bytes, medium-small pages blocks in (4096, 32768] bytes, medium-large pages blocks in (32768, 262144] bytes, and large pages blocks in (262144, 2097152] bytes. The page types use page sizes of 64KiB, 1MiB, 4MiB and 16MiB respectively, and are further divided in block size classes, where the block sizes up to 1024 bytes have a fixed granularity and interval of 16 bytes, and larger blocks have four size classes per power of two to limit overhead to a fixed ratio. Unless decommit is disabled, spans commit their pages on demand, and a page commits its memory in parts as its blocks are initialized.

Each span is mapped by a single heap, and each page is owned by one heap at a time, which allocates its blocks without locks. All cross-thread deallocations are deferred to the owning heap through a separate atomic free list per page, or per heap for blocks freed into pages that are full. The heap of an exiting thread is released for reuse by the next thread that needs a heap. A thread heap left released for a second hands its partly used and free pages to orphan lists at a later heap release, collect, trim or reap, and the other thread heaps take pages from these lists before taking new pages from their spans.

Each huge block has a span aligned mapping of its own and is freed directly by any thread. Freed huge block mappings are kept for reuse in a huge block cache shared by all threads, of up to 32 mappings, which keeps cached and live huge block memory within the peak live huge block memory of the last one to two seconds plus a fifth (at least 64MiB), caches at most 1GiB and unmaps mappings unused for a second. On 64-bit platforms with the default memory interface a huge block mapping reserves the address range up to the next span size multiple and commits only the block, so cached mappings serve more request sizes and realloc can grow a block in place (not with `disable_decommit`, huge pages, strict overcommit accounting, or a limit on the address space or data size of the process, `RLIMIT_AS` and, on Linux, Apple platforms and OpenBSD without `reserve_only`, `RLIMIT_DATA`, which are read with `getrlimit` for each such mapping). Blocks allocated before a program sets a limit keep their range, so set it before allocating huge blocks. On Linux realloc can move a growing huge block with `mremap` instead of copying it.

# Memory mapping
By default the allocator uses OS APIs to map virtual memory pages as needed, either `VirtualAlloc` on Windows or `mmap` on POSIX systems, and decommits unused pages with `MEM_DECOMMIT` on Windows, `MADV_DONTNEED` on Linux and `MADV_FREE_REUSABLE` on Apple platforms. If you want to use your own custom memory mapping provider you can use __rpmalloc_initialize__ or __rpmalloc_initialize_config__ and pass a memory interface with function pointers to map, commit, decommit and unmap virtual memory. The map function should reserve the requested number of bytes, the commit and decommit functions control whether a range of the mapping is backed by physical memory, and the unmap function should release the entire mapped range. The map and unmap functions are required, if you provide only one of them the default implementation will be used for all functions. Without both a commit and a decommit function the memory is used as mapped and never decommitted. The allocator copies the interface when it initializes, so the interface can be const or short-lived and changing it afterwards has no effect. Memory mapped through the global memory interface, the default one or one passed to an initialization, that a finalize keeps (heap memory without `unmap_on_finalize`, huge blocks still allocated) is unmapped through the interface of the latest initialization, so initializing again with a different interface while such memory is live is not supported. The spans and huge blocks that the default implementation mapped for a first class heap acquired with only a mapping name are excepted, they are unmapped through the default implementation. A custom decommit function may keep the content of the pages, the zeroing allocations then clear the recommitted memory. The optional `map_fail_callback` is called when the default implementation fails to map or commit memory, which is retried if the callback returns non-zero.

The returned memory address from the memory map function MUST be aligned to the requested alignment, which is either zero or the span size (256MiB). The map function can store an alignment offset in the provided output parameter, and MUST store the size of the mapped region, which starts offset bytes before the returned address and covers at least the offset plus the requested size; both are passed back to the unmap function when the entire mapped range is released. The whole region must be usable, and the mapped memory must read as zero.

Memory mapping requests are always done in multiples of the memory page size. You can specify a custom page size, which MUST be a power of two, when initializing rpmalloc with __rpmalloc_initialize_config__ and a memory interface, also one that only sets `map_fail_callback` and so uses the default functions. Without a memory interface, or for a page size of 0 or smaller than the system memory page size, rpmalloc uses the system memory page size determined using OS APIs (the huge page size when huge pages are enabled).

On macOS mmap requests are tagged with tag 240 for easy identification with the vmmap tool. On Linux and Android mappings are named with the `page_name` (or `huge_page_name` with huge pages) of the configuration when set, as shown in `/proc/<pid>/maps`, if the kernel supports anonymous mapping names.

On Linux, where a writable private mapping is charged to the commit limit when it is mapped, set `reserve_only` in the configuration under strict overcommit accounting (`vm.overcommit_memory = 2`) to map spans and huge blocks without access and commit their pages by changing their protection, which keeps the never used part of spans out of the commit charge at the cost of a system call per commit. Decommitted pages keep their commit charge until their span is unmapped. Set it also in a program that locks its future mappings with `mlockall(MCL_FUTURE)`, which otherwise makes every span and huge block mapping resident in full, 256MiB each. A limit on locked memory (`RLIMIT_MEMLOCK`) still counts the whole mappings, and locked pages are not decommitted. It is ignored with `disable_decommit`, huge pages or a custom memory interface, and tells after initialization whether the mode is in use.

# Memory fragmentation
There is no memory fragmentation by the allocator in the sense that it will not leave unallocated and unusable "holes" in the memory pages by calls to allocate and free blocks of different sizes. This is due to the fact that the memory pages allocated for each size class is split up in perfectly aligned blocks which are not reused for a request of a different size. A block freed by its owning thread with `rpfree` is immediately available for an allocation request within the same size class, and a block freed by another thread once the owning heap collects it.

However, there is memory fragmentation in the meaning that a request for x bytes followed by a request of y bytes where x and y are at least one size class different in size will return blocks that are at least one memory page apart in virtual address space. Only blocks of the same size will potentially be within the same memory page.

rpmalloc keeps a list of pages with free blocks and a free list for each size class. This means back-to-back allocations will most likely be served from within the same memory page (unless the page runs out of free blocks). The rpmalloc implementation will also use any "holes" in semi-filled memory pages before initializing blocks in a new page.

# First class heaps
rpmalloc provides a first class heap type with explicit heap control API. Heaps are maintained with calls to __rpmalloc_heap_acquire__ and __rpmalloc_heap_release__ and allocations/frees are done with __rpmalloc_heap_alloc__ and __rpmalloc_heap_free__. See the `rpmalloc.h` documentation for the full list of functions in the heap API. The main use case of explicit heap control is to scope allocations in a heap and release everything with a single call to __rpmalloc_heap_free_all__ without having to maintain ownership of memory blocks. Releasing a heap does not free its blocks, call __rpmalloc_heap_free_all__ before releasing it to free them.

__rpmalloc_heap_reset__ frees every block of a heap but keeps the memory of its pages mapped and committed, so a scratch heap allocates its next working set without mapping memory or page faults (with the default decommit policy free pages left unused through a decommit window are still decommitted, with `RPMALLOC_DECOMMIT_OFF` they stay committed and with `RPMALLOC_DECOMMIT_IMMEDIATE` those beyond the few kept for reuse are decommitted at the reset). __rpmalloc_heap_trim__ and __rpmalloc_heap_set_decommit_policy__ work as their thread heap counterparts, __rpmalloc_heap_set_huge_pages__ sets the transparent huge page mode of the huge blocks of a heap, and __rpmalloc_heap_statistics__ returns the allocated, committed and mapped bytes of a heap when built with __RPMALLOC_HEAP_STATISTICS__.

__rpmalloc_heap_acquire_ex__ acquires a heap with its own memory interface or mapping name, or both, so a heap can be backed by memory the program provides while the other heaps use the global interface. The interface needs map and unmap functions, without commit and decommit functions its memory is used as mapped. Such a heap is never handed to a thread, no other heap takes its pages and its huge blocks bypass the huge block cache. Released without live blocks it unmaps its memory through its interface. Released with live blocks it is retired until other threads have freed them, and unless it has the `RPMALLOC_DECOMMIT_OFF` policy it keeps no free page committed: the release decommits the free pages it holds through its interface. Every heap release, by __rpmalloc_heap_release__, __rpmalloc_heap_thread_set_current__, __rpmalloc_thread_finalize__ or a thread exit, sweeps one retired heap, round robin, collecting the blocks other threads freed into it under the global heap lock. A sweep decommits the pages they leave free the same way after dropping the lock, and once every block is freed it unmaps the heap memory through its interface and makes the heap reusable. __rpmalloc_thread_collect__, __rpmalloc_thread_collect_unused__ and __rpmalloc_thread_trim__ sweep too, but only try the global heap lock and skip the sweep if another thread holds it. Only a trim then waits for the lock, a few milliseconds at most, for the memory of exited threads. While a heap is retired each call tries the lock, and one that gets it sweeps a retired heap, holding the lock for a time that grows with the blocks other threads freed into that heap since its last sweep, then decommits or unmaps memory through the interface of the heap after dropping the lock.

Note that the heap API is not thread-safe, the caller must make sure that each heap is only used in a single thread at any given time, including frees of its blocks. Builds with __ENABLE_ASSERTS__ assert when a first class heap is used by two threads at once. Once a heap is released, the blocks it still holds can be freed by any thread.

# Producer-consumer scenario
Compared to some other allocators, rpmalloc does not suffer as much from a producer-consumer thread scenario where one thread allocates memory blocks and another thread frees the blocks. In some allocators the free blocks need to traverse both the thread cache of the thread doing the free operations as well as the global cache before being reused in the allocating thread. In rpmalloc the freed blocks are deferred to the owning thread and will be reused as soon as that thread needs more blocks. A thread freeing several blocks of up to 32KiB in a row into the same page of another thread heap chains them and hands them over with a single atomic operation, when it frees into another page, holds 256KiB of chained blocks or reaches a flush point such as its allocation slow path, a collect call or thread exit. A page whose blocks were all freed by other threads is retired by its owner when it next needs a page. This enables faster release of completely freed memory pages as blocks in a memory page will not be aliased between different owning threads.

# Collecting unused memory
A thread heap holds memory its thread does not use: blocks other threads freed into it, and free blocks and pages kept for its next allocations. The heap collects this memory as its thread allocates, so a thread that stops allocating keeps it. These calls give it back:

- __rpmalloc_thread_collect_unused__ collects it right away, on the calling thread. Call it when a thread is about to stop allocating for a while, for example a loader thread that has finished and sleeps until the next load.
- __rpmalloc_thread_idle_begin__ and __rpmalloc_thread_idle_end__ around the wait of a thread pool worker leave the collection to another thread calling __rpmalloc_reap_idle_heaps__. Only heaps idle for the given time are reaped, so a worker that gets work again soon pays only for the two calls, about an atomic operation each.
- __rpmalloc_thread_trim__ releases the memory of every free page of the calling thread heap and of the cached huge block mappings at a moment the program chooses, for example between phases of work.

Each of these calls, and __rpmalloc_thread_collect__, also gives back memory that belongs to no heap: the free pages thread heaps gave up for others to take, and the pages of exited threads whose blocks have all been freed. A trim does so right away, the others once the memory was unused for a second.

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

Threads whose free page count stays within the free pages a heap keeps committed for reuse (4 small, 2 medium-small, 1 medium-large and 1 large page) settle without decommitting or recommitting memory pages and have optimal performance, and threads reusing their free pages within the decommit delay (250ms by default) rarely do, unless they free more memory at a time than the threads share, 64MiB by default with little else in use.

# Worst case scenarios
Since each heap maps a span of memory pages per page type, a thread that allocates just a few blocks of each size class (16, 32, ...) for many size classes will use a memory page for each used size class, while only using a small fraction of the page memory. However, memory pages are committed on demand and blocks are initialized only as needed, so the actual amount of touched physical memory is far lower than the mapped address space. Free memory pages are reused by all size classes of the same page type. The last page of a size class stays with it when its blocks are all freed, until the heap commits memory for another size class of the page type while such pages take more than a page of memory (for blocks of more than 32KiB only), or until __rpmalloc_thread_collect_unused__ or __rpmalloc_thread_trim__ collects it.

Threads that perform a lot of allocations and deallocations in a pattern that have a large difference in high and low water marks, with phases longer than the decommit and share delays, or shorter phases freeing more memory than the threads share, will cause memory pages to be repeatedly decommitted and recommitted. This can be mitigated for long phases by a longer __PAGE_DECOMMIT_DELAY_MS__ or __PAGE_SHARE_DELAY_MS__, for short phases freeing much memory by a higher __PAGE_SHARE_MIN_SIZE__ or __PAGE_SHARE_USED_PERCENT__, by setting the decommit policy of the thread to `RPMALLOC_DECOMMIT_OFF` with __rpmalloc_thread_set_decommit_policy__, or by setting `disable_decommit` in the configuration (at the cost of higher average memory overhead).

# Caveats
To guarantee the fixed span alignment the implementation oversizes the memory mapping and aligns the returned address to the span size boundary. On POSIX systems the excess address range is immediately unmapped. On Windows versions providing `VirtualAlloc2` the mapping is aligned directly, while on older Windows versions the entire mapping is retained as the OS does not support partial release. Since the extra memory pages are never touched the oversized mapping will not result in extra physical memory usage, but rather only increase virtual memory address space.

All entry points assume the passed values are valid, for example passing an invalid pointer to free would most likely result in a segmentation fault. __The library does not try to guard against errors!__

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
