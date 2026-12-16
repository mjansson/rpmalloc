# Benchmarks

These results come from the `allt` set of the
[mimalloc-bench](https://github.com/daanx/mimalloc-bench) allocator benchmark suite, run on
Linux with 27 allocators and on Windows with 8, on two different machines. The numbers are
specific to each machine and workload mix, so read them as comparisons between allocators, not
as absolute performance. The captured results and the plotting script are in the
[benchmark](benchmark) directory.

## Linux

- AMD Ryzen AI MAX+ 395 (Zen 5), 16 cores / 32 threads on two CCDs, 128 GB RAM
- Ubuntu 26.04.1 LTS, Linux 7.0.0, glibc 2.43, transparent huge pages in mode `madvise`, CPU
  governor `performance` with boost on
- mimalloc-bench at `79054440`, the allocators built by its own build script (which compiles
  tcmalloc, hardened_malloc, scudo and ltalloc with `-march=native`)
- rpmalloc from `develop` at `135082e`, a default `configure.py` release build with clang
  21.1.8, so decommit is on and transparent huge pages are used only for huge blocks, those
  above 2 MiB

Each allocator ran all 29 benchmarks five times, in five passes over the allocators on an
otherwise idle machine, with a 600 second limit per benchmark and a 24 GiB memory limit. An
allocator's pass that other load disturbed was run again. Each result is the mean of the five
runs, or of those that completed. Across benchmark and allocator pairs, the slowest of the
five runs takes 2% longer than the fastest at the median, and more than 9% longer for one pair
in ten, mostly runs under a second.

### Results

- rpmalloc is the fastest of the 27 allocators by more than 2% on 5 of the 29 benchmarks: both
  larson runs (8% and 9% ahead of mimalloc 1), glibc-thread (4% ahead of snmalloc), redis (3%
  ahead of snmalloc) and sh8bench (3% ahead of mimalloc 1).
- It is the fastest or within 2% of the fastest on 15 more: cfrac, espresso, barnes, gs,
  alloc-test1, alloc-testN, xmalloc-test, cache-scratch1, cache-thrash1, glibc-simple, lean,
  malloc-large and rbstressN, and the short cache-scratchN and cache-thrashN runs, where most
  allocators tie at 0.050 seconds.
- It is 3% to 5% behind the fastest on lua, mleak100, rbstress1 and rocksdb, and further behind
  on mstress (26% longer than mimalloc 3), rptest (7% longer than mimalloc 2), linux (7%
  longer than glibc) and the short sh6bench and mleak10 runs (0.060 seconds on each, against
  0.052 for mimalloc 3 on sh6bench and 0.056 for SlimGuard on mleak10).
- By the geometric mean of elapsed time, every other allocator takes longer than rpmalloc over
  the benchmarks it completed: mimalloc 1 3%, snmalloc 6%, mimalloc 2 10%, mimalloc 3 16%,
  jemalloc 19%, glibc 34%, tbbmalloc 43% and tcmalloc 56%, tcmalloc mostly from sh8bench and
  xmalloc-test (44 and about 500 times rpmalloc's time).
- By the geometric mean of peak memory, glibc uses 10% less than rpmalloc and mimalloc 1 8%
  less; tbbmalloc, mimalloc 2 and jemalloc are within 3% of it; snmalloc uses 4% more,
  tcmalloc 6% more and mimalloc 3 27% more.
- On the single-threaded benchmarks (cfrac, espresso, barnes, gs, glibc-simple, malloc-large
  and the runs whose names end in 1) rpmalloc's peak memory is within 5% of the smallest,
  except on alloc-test1, barnes, rbstress1 and malloc-large at 8%, 14%, 19% and 26% above it.
  On the multithreaded stress tests it uses more than the leanest allocators but never more
  than the largest of mimalloc, snmalloc and jemalloc: 1.1 GiB on mstress, against 0.6 GiB for
  mimalloc 3 and 1.2 GiB for mimalloc 1, and 363 MiB on larson, against 231 to 438 MiB for the
  mimalloc versions and 182 MiB for tcmalloc.

Elapsed wall-clock time per benchmark, lower is better (for redis, larson, rptest, xmalloc-test
and glibc-thread, mimalloc-bench derives the time from the benchmark's own throughput figure).
Each benchmark's charts leave out the allocators more than 4x slower than rpmalloc on it.

![mimalloc-bench allt time](benchmark/images/allt-time.png)

Peak resident memory per benchmark, lower is better, for the same allocators as the time chart.

![mimalloc-bench allt rss](benchmark/images/allt-rss.png)

### Benchmarks

In the graphs a name ending in 1 is a run on one thread, and a name ending in N a run on many
threads or processes.

- **cfrac, espresso, barnes, lean, gs (ghostscript)** - real programs, single or lightly
  threaded.
- **lua, linux** - builds of the Lua interpreter and of a small Linux kernel configuration
  (`tinyconfig`) with `make -j 32`.
- **rbstress** - a Ruby allocation stress script, on one thread and on 32.
- **redis, rocksdb** - servers driven by their own benchmark clients.
- **larson, mstress, rptest, xmalloc-test, alloc-test, sh6bench, sh8bench, cache-scratch,
  cache-thrash** - multithreaded stress tests of hand-off between threads, cross-thread frees,
  contention and cache locality; alloc-test, cache-scratch and cache-thrash also run on one
  thread. rptest is also the benchmark of the thread sweep in the [README](README.md), a
  separate run described in [benchmark/README.md](benchmark/README.md).
- **malloc-large, mleak** - allocations of several MiB, and memory left behind by threads that
  exit.
- **glibc-simple, glibc-thread** - the glibc malloc microbenchmarks.

### Allocators

The `Key` column is mimalloc-bench's short name, used in the result files. The versions are
those mimalloc-bench pins, with its patches, except rpmalloc's:

| Key | Allocator | Version |
|-----|-----------|---------|
| rp | rpmalloc | develop `135082e` |
| mi, mi2, mi3 | mimalloc | 1.8.2, 2.1.2, 3.7.0 |
| je | jemalloc | 5.4.0 |
| tc | tcmalloc (gperftools minimal) | 2.18 |
| sn, sn-sec | snmalloc, snmalloc-checks | 0.7.6 |
| hd | Hoard | master `cbcf5f0` |
| tbb | Intel TBB malloc | 2023.1.0 |
| sm | SuperMalloc | master `709663f` |
| scudo | scudo (LLVM standalone) | main `2026b46` |
| lt | ltalloc | master `d31b0c9` |
| mng | musl mallocng | master `2ed5881` |
| iso | isoalloc | 1.2.5 |
| hm, hml | hardened_malloc, hardened_malloc-light | 11 |
| sg | SlimGuard | master `6d7d065` |
| ff, gd | ffmalloc, Guarder | master `2f24ecf`, `9e85978` |
| mesh, nomesh | mesh, mesh (no-mesh) | master `3957e05` |
| lf | lockfree-malloc | master `915f51b` |
| lp | libpas (WebKit bmalloc) | main `dd7a9ead` |
| yal | yalloc | main `d077646` |
| rmalloc | rmalloc | master `3498679` |
| sys | system glibc malloc | 2.43 |

The graphs treat a failed run as a missing result, not as an instant one, and leave out the
allocators that failed more than two benchmarks in every pass: Guarder (8), lockfree-malloc
(4) and rmalloc (3). Guarder on sh8bench and xmalloc-test and rmalloc on both larson runs hit
the 24 GiB memory limit. A benchmark that failed in only some passes is the mean of the runs
that completed: isoalloc on alloc-testN, SuperMalloc on linux, ltalloc on lean and Guarder on
rocksdb. In the SuperMalloc linux builds that completed, some build processes abort on a
SuperMalloc assertion.

### Reproducing

The results are in [benchmark/results](benchmark/results):

- `mimalloc-bench-allt.csv` - the mean of each benchmark's runs, in mimalloc-bench's
  `benchres.csv` format (`benchmark allocator elapsed rss user sys page-faults
  page-reclaims`), with a row holding only the benchmark and allocator for a benchmark that
  failed in every pass.
- `mimalloc-bench-allt-runs.csv` - every run behind the means, with its pass, and empty fields
  for a failed run.

Build the allocators and benchmarks with mimalloc-bench's `build-bench-env.sh`, which checks
out its pinned rpmalloc, then check out `develop` in `extern/rp` and build it there with
`python3 configure.py` and `ninja`. Run each allocator in each pass from `out/bench`, in a
cgroup with a 24 GiB memory limit and no swap (for example with `systemd-run --user --scope -p
MemoryMax=24G -p MemorySwapMax=0`):

```
../../bench.sh -T=600 <key> allt
```

A benchmark killed at the memory limit ends `bench.sh` without its list of failed tests, so
the `allt` benchmarks after it run in a new invocation that names them. On Ubuntu 26.04
AppArmor stops the preload into `/usr/bin/gs`, so an unconfined copy of `gs` goes first in
`PATH`. `python3 benchmark/plot.py` redraws the graphs from the result files; it needs only
`matplotlib`.

## Windows

mimalloc-bench builds and runs only on Linux and macOS, so on Windows the 21 `allt` benchmarks
that are portable C and C++ are built natively and run by the scripts in
[benchmark/windows](benchmark/windows), whose [README](benchmark/windows/README.md) describes
the build. The larger programs and the servers (lean, gs, lua, linux, rbstress, redis and
rocksdb) are left out. Each benchmark is linked once per allocator against the static C
runtime, with the allocator taking over all of the C runtime's allocation entry points, and
the system allocator is the Windows heap.

- Amazon EC2 `g6.8xlarge` virtual machine, AMD EPYC 7R13 (Zen 3), 16 cores / 32 threads,
  128 GB RAM
- Windows 11 Enterprise 10.0.26200, power plan Ultimate Performance
- MSVC 14.44.35207 (Visual Studio 2022 17.14), Windows SDK 10.0.28000.0, LLVM clang-cl 18.1.8
- mimalloc-bench at `79054440`, as on Linux
- rpmalloc from `develop` at `135082e`, as on Linux, a default `configure.py` release build with
  MSVC

Each allocator ran all 21 benchmarks five times, in five passes with the allocator order
rotated between them and a 600 second limit per run, and all runs completed. Each result is the
mean of the middle three runs: for elapsed time without the fastest and slowest of the five,
for peak working set without the smallest and largest. Across benchmark and allocator pairs,
the slowest of the five runs takes 3.6% longer than the fastest at the median, and more than
13% longer for one pair in ten, mostly runs under a second.

### Results on Windows

- rpmalloc is the fastest of the 8 allocators by more than 2% on 9 of the 21 benchmarks:
  sh8bench (41% ahead of mimalloc 1), glibc-thread and sh6bench (15% and 14% ahead of mimalloc
  2), both larson runs (13% and 12% ahead of mimalloc 1), glibc-simple (10% ahead of mimalloc 3),
  xmalloc-test (7% ahead of mimalloc 3), cfrac (3% ahead of mimalloc 1) and espresso (2.4% ahead
  of mimalloc 3).
- It is the fastest or within 2% of the fastest on 5 more: barnes, alloc-test1, alloc-testN,
  cache-scratch1 and cache-thrash1, the last two with all eight allocators within 0.4%.
- It is 2% to 4% behind the fastest on malloc-large (mimalloc 1), rptest (mimalloc 2) and the
  short cache-scratchN run (tbbmalloc), and further behind on mstress (8% longer than mimalloc
  3), mleak10 and mleak100 (9% to 10% longer than the Windows heap) and the short cache-thrashN
  run (0.169 seconds, against 0.154 for mimalloc 3 and jemalloc).
- By the geometric mean of elapsed time the other allocators take longer than rpmalloc: the
  mimalloc versions 8% to 9%, tbbmalloc 34%, jemalloc 1.9 times as long, tcmalloc 2.1 times and
  the Windows heap 2.3 times, with its largest gaps on the multithreaded alloc-testN, sh8bench
  and glibc-thread (8.8, 7.0 and 7.0 times rpmalloc's time).
- By the geometric mean of peak working set, the Windows heap uses 22% less than rpmalloc and
  tbbmalloc 4% less; the mimalloc versions and tcmalloc are within 3% of it, and jemalloc uses
  7% more.
- On the single-threaded benchmarks the Windows heap has the smallest peak working set, except
  on espresso and alloc-test1. Of the other allocators rpmalloc is within 2% of the smallest
  except on glibc-simple, alloc-test1 and espresso, at 5%, 8% and 12% above it, and on
  malloc-large it peaks 14% below mimalloc 1, the next smallest. On the multithreaded stress
  tests it peaks higher than most: 1.1 GiB on mstress, against 0.6 GiB for mimalloc 3, 1.2 GiB
  for mimalloc 1 and 0.5 GiB for the Windows heap; 296 MiB on larson, against 287 and 298 MiB
  for mimalloc 1 and tbbmalloc and 115 MiB for tcmalloc; 88 MiB on xmalloc-test, against 27 and
  28 MiB for the Windows heap and tcmalloc; and the most of all on alloc-testN, 23.5 MiB against
  16.8 to 20.2 MiB.

Elapsed wall-clock time per benchmark on Windows, lower is better, with the same derived times
and omissions as on Linux.

![mimalloc-bench allt time on Windows](benchmark/images/allt-windows-time.png)

Peak working set per benchmark on Windows, lower is better, for the same allocators as the time
chart.

![mimalloc-bench allt peak working set on Windows](benchmark/images/allt-windows-rss.png)

### Allocators on Windows

These are seven of the Linux run's allocators, at the same versions, built with MSVC and their
own release settings, and the Windows heap. snmalloc is not included: as the C runtime's
allocator it crashes on the first allocation of the process, as
[benchmark/windows/README.md](benchmark/windows/README.md) describes.

| Key | Allocator | Version | Build |
|-----|-----------|---------|-------|
| sys | Windows heap | Windows 11 10.0.26200 | the static C runtime's `malloc`, `HeapAlloc` on the process heap |
| rp | rpmalloc | develop `135082e` | `configure.py` release static library with its own override |
| mi, mi2, mi3 | mimalloc | 1.8.2, 2.1.2, 3.7.0 | CMake release static library |
| je | jemalloc | 5.4.0 | release archive, the release-static settings of its Visual Studio project |
| tc | tcmalloc (gperftools minimal) | 2.18 | CMake release static library |
| tbb | Intel TBB malloc | 2023.1.0 | CMake release DLL, as oneTBB supports it |

### Reproducing on Windows

The results are in [benchmark/results](benchmark/results):

- `mimalloc-bench-allt-windows.csv` - the mean of the middle three of each benchmark's five
  runs, in the same format as on Linux, with the peak working set in `rss` and the Windows page
  fault count in `page-reclaims`.
- `mimalloc-bench-allt-windows-runs.csv` - every run behind the means, with its pass.

From a Visual Studio x64 developer command prompt, with LLVM, Python 3, CMake, Ninja and Git
for Windows (including its `usr\bin` directory, for `sh` and `patch`) on `PATH`:

```
python benchmark\windows\build.py --workdir C:\bench --setup
python benchmark\windows\run.py --workdir C:\bench --output benchmark\results\mimalloc-bench-allt-windows.csv ^
    --runs-output benchmark\results\mimalloc-bench-allt-windows-runs.csv
python benchmark\plot.py
```

`run.py --from-runs` writes the results file again from a runs file, without running anything.
