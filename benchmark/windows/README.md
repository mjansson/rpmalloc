# mimalloc-bench on Windows

[mimalloc-bench](https://github.com/daanx/mimalloc-bench) builds and runs only on Linux and
macOS: its scripts preload each allocator into the same benchmark binaries with `LD_PRELOAD`,
measure them with GNU `time`, and build the allocators and the larger programs with their
Unix build systems. This directory builds the benchmarks of its `allt` set that are portable
C and C++ natively on Windows, and runs them the way `bench.sh` does. The results are in
[../results/mimalloc-bench-allt-windows.csv](../results/mimalloc-bench-allt-windows.csv) and
the Windows section of [BENCHMARKS.md](../../BENCHMARKS.md).

- `build.py` - fetches mimalloc-bench and the allocators at pinned versions, builds the
  allocators, and builds every benchmark once per allocator.
- `run.py` - runs the benchmarks for every allocator and writes the results in the
  mimalloc-bench `benchres.csv` format, plus a file with every individual run.
- `shim/` - the allocation entry points that route the process's allocations to each
  allocator.
- `compat/` - the small part of POSIX the benchmarks use (threads, `gettimeofday`,
  `getrusage`, `getopt`, `alarm`), on top of the Windows API.

## How the allocators are linked

Windows has no equivalent of `LD_PRELOAD`, so each benchmark is linked once per allocator,
against the static C runtime (`/MT`). The executable defines the C runtime's allocation
entry points, `malloc`, `calloc`, `realloc`, `free`, `_msize` and the internal
`_malloc_base`, `_calloc_base`, `_realloc_base`, `_free_base` and `_msize_base`, plus
`memalign`, `aligned_alloc`, `posix_memalign` and the C++ `operator new` and `operator delete`.
The linker then never pulls in the C runtime's own heap functions, so every allocation in
the process, including those the C runtime makes for itself, goes to the allocator under
test. For rpmalloc these are its own override in `rpmalloc/malloc.c` and `rpmalloc/rpnew.h`,
the static library of a default `configure.py` release build. For the other allocators
`shim/alloc-shim.c` and `shim/alloc-shim-new.cpp` forward the same set of entry points to the
allocator's own API (`mi_malloc`, `je_malloc`, `tc_malloc`, `scalable_malloc`, ...). The
build checks nothing of this at run time; the linker map shows where `malloc` comes from.

The Windows heap (`sys`) is the plain C runtime with no shim: the C runtime's `malloc` is
`HeapAlloc` on the process heap, with the low fragmentation heap front end. Its only addition
is a `memalign` for rptest, which allocates at alignments of 8 and 16 bytes, which `malloc`
already guarantees on Windows.

The allocators are built with MSVC and their own release settings, as static libraries with
the static C runtime, except tbbmalloc, which oneTBB supports only as a DLL and which keeps
its default dynamic runtime. The C benchmarks are compiled with clang-cl, which accepts the
GNU C extensions and the pre-ANSI C they use, the C++ benchmarks with MSVC (the MSVC standard
library needs a newer clang than the installed one). All are linked with MSVC's linker with an
8 MiB stack reserve, the Linux default for the main thread and new threads.

snmalloc is not included. As the C runtime's allocator it crashes on the first allocation of
the process: the C runtime's startup allocates through it, and snmalloc's first-use
initialization registers an `atexit` handler, which allocates through the not yet
initialized exit table of the C runtime and so calls back into snmalloc before it is set up.

## Benchmarks

The benchmarks and their arguments are those of `bench.sh`, with N the number of logical
processors: cfrac, espresso, barnes, larson and larson-sized, mstress, rptest, alloc-test,
sh6bench, sh8bench, xmalloc-test, cache-scratch, cache-thrash, glibc-simple, glibc-thread,
malloc-large and mleak. The ones `allt` runs as real programs or servers (lean, gs, lua,
linux, rbstress, redis and rocksdb) are not built.

Where a benchmark has its own Windows code (larson, mstress, mleak, rptest, alloc-test, the
SmartHeap benchmarks and the Hoard cache benchmarks), that code is used. A few changes were
needed, made by `build.py` to the fetched sources:

- barnes declares `time()` as returning `long`, which conflicts with the 64-bit `time_t` of
  the C runtime, so it calls `_time64` instead.
- sh6bench and sh8bench start their threads with `_beginthread`, which closes the thread
  handle when the thread exits, before the handles are waited on; they use `_beginthreadex`.
- cache-thrash leaves out the return value of its thread function on Windows.
- xmalloc-test counts frees in `long`, 32 bits on Windows, and the total overflowed.
- larson includes `<atomic>` and alloc-test defines its `rdtsc` timestamp only on their
  non-Windows paths, both are added with a forced include.

## Measurement

`run.py` starts each benchmark as its own process and takes the elapsed wall clock time
around it, and from the Windows process accounting the peak working set (the closest
equivalent of the peak resident set size Linux reports), the user and kernel CPU time and
the page fault count. As in `bench.sh`, the time of larson, rptest, xmalloc-test and
glibc-thread is derived from the benchmark's own throughput figure. Five passes run every
benchmark once per allocator, the allocators in turn for each benchmark, rotating the
allocator order between passes. The results file holds, per benchmark and allocator, each
measure as the mean of the middle three runs, without the lowest and highest of the five; a
benchmark that failed in any pass is recorded as failed. `run.py --from-runs` writes the
results file again from a runs file, without running anything.

## Reproducing

From a Visual Studio 2022 x64 developer command prompt, with LLVM (clang-cl), Python 3,
CMake, Ninja and Git for Windows on `PATH`, including Git's `usr\bin` directory for `sh` and
`patch`:

```
python benchmark\windows\build.py --workdir C:\bench --setup
python benchmark\windows\run.py --workdir C:\bench --output benchmark\results\mimalloc-bench-allt-windows.csv ^
    --runs-output benchmark\results\mimalloc-bench-allt-windows-runs.csv
python benchmark\plot.py
```

The setup step builds rpmalloc from the commit checked out in this repository.
