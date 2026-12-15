# Benchmarks

These results are produced with the [mimalloc-bench](https://github.com/daanx/mimalloc-bench)
allocator benchmark suite, running its `allt` set of benchmarks across a wide range of
allocators. The raw captured results and the plotting script live in the [benchmark](benchmark)
directory, so the graphs below can be regenerated and extended (see
[Reproducing](#reproducing) below). The [Windows](#windows) section at the end has the results
of the same benchmarks built and run natively on Windows, on a different machine.

All Linux numbers in this file were collected on a single machine:

- AMD Ryzen AI MAX+ 395 (Zen 5), 16 cores / 32 threads on two CCDs
- 128 GB RAM
- Ubuntu 26.04.1 LTS, Linux 7.0.0, glibc 2.43, transparent huge pages in mode `madvise`, CPU
  governor `performance` with boost on
- mimalloc-bench at commit `79054440`, with the allocators built by its own build script
  (which compiles tcmalloc, hardened_malloc, scudo and ltalloc with `-march=native`)
- rpmalloc from `develop` at `7e53a77`, a default `configure.py` release build with clang 21.1.8

Each allocator ran the suite in its own `bench.sh` invocation with a 600 second limit per
benchmark (`-T=600`), one allocator after another on an otherwise idle machine, in a cgroup
with a 24 GiB memory limit. Guarder and rmalloc each went over that limit on two benchmarks,
which ends the invocation, so their remaining benchmarks ran in follow-up invocations.
rpmalloc ran in a separate session from the other allocators, on the same machine. In that
session glibc, mimalloc 1, mimalloc 3, snmalloc and jemalloc also ran the suite as a check: over
the 29 benchmarks the geometric means of the check runs' elapsed times and peak memory were
within 0.5% and 2% of those of the results in this file, and single benchmarks within 12% in
elapsed time (20% on the runs of 0.05 to 0.07 seconds, timed to 0.01 seconds) and 23% in peak
memory. Each result is a single run of the benchmark. As with any allocator benchmark, the
absolute numbers are specific to this machine and workload mix and should be read as relative
comparisons, not absolute performance figures.

## Per-benchmark results

The `allt` benchmarks are deliberately diverse - real programs, servers and synthetic stress
tests - so they are best read per benchmark rather than reduced to a single aggregate number.
On this run rpmalloc is the fastest of the 28 allocators on 7 of the 29 benchmarks (cfrac,
espresso, both larson runs, sh8bench, glibc-simple and glibc-thread) and ties for fastest with
one other allocator on alloc-test1, xmalloc-test and malloc-large. Its leads on cfrac, espresso
and glibc-simple are within the variation between the two sessions. Its largest gaps are on
mstress, where it takes about 29% longer than mimalloc 3, on rptest, about 13% longer than
snmalloc, and on the very short sh6bench run (0.06 against 0.05 seconds). On the
single-threaded benchmarks (cfrac, espresso, barnes, gs, alloc-test1, cache-scratch1,
cache-thrash1, glibc-simple, rbstress1 and malloc-large) it is within 3% of the fastest. By the
geometric mean of elapsed time over the 29 benchmarks, among the allocators that completed all
of them, mimalloc 1 (3% slower) and snmalloc (6%) come closest to it, followed by mimalloc 2
(9%), mimalloc 3 (16%) and jemalloc (19%). tcmalloc is further behind (56%), mostly because of
its sh8bench and xmalloc-test runs (44 and about 500 times longer).

On those benchmarks rpmalloc's peak memory is within 6% of the smallest of the 28 allocators,
except on alloc-test1, barnes, malloc-large and rbstress1 at about 12%, 14%, 26% and 31% above.
On the multithreaded stress tests it uses more than the leanest allocators but stays within the
range of the other fast ones: on mstress it peaks at 1.1 GiB, between mimalloc 3 at 0.6 GiB and
mimalloc 1 at 1.2 GiB, and on larson at 370 MiB, where the other fast allocators use 180 to
460 MiB. The run uses the default configuration, in which decommit is enabled and unused pages
are returned to the OS, and in mode `madvise` only huge blocks, those above 2 MiB, use
transparent huge pages.

Elapsed wall-clock time per benchmark, lower is better (for redis, larson, rptest, xmalloc-test
and glibc-thread, mimalloc-bench derives the time from the benchmark's own throughput figure).
Allocators more than 4x slower than rpmalloc on a given benchmark are omitted from that
benchmark's chart for readability (the captured result files contain the complete data).

![mimalloc-bench allt time](benchmark/images/allt-time.png)

Peak resident memory per benchmark, lower is better.

![mimalloc-bench allt rss](benchmark/images/allt-rss.png)

## Benchmarks

The `allt` set exercises a mix of real programs and synthetic stress tests:

- **cfrac, espresso, barnes, lean, gs (ghostscript)** - real single and lightly threaded
  programs, dominated by realistic allocation patterns.
- **lua, linux** - builds of the Lua interpreter and of a small Linux kernel configuration
  (`tinyconfig`) with `make -j 32`, every compiler process running on the allocator.
- **rbstress** - a Ruby allocation stress script, on one thread and on 32.
- **redis, rocksdb** - real servers driven by their own benchmark clients.
- **larson, mstress, rptest, xmalloc-test, alloc-test, sh6bench, sh8bench, cache-scratch,
  cache-thrash** - multithreaded synthetic stress tests covering producer/consumer hand-off,
  cross-thread frees, sharing, contention and cache locality.
- **malloc-large, mleak** - large allocations of several MiB, and memory left behind by
  threads that exit.
- **glibc-simple, glibc-thread** - the glibc malloc microbenchmarks.

rptest is the same benchmark used for the throughput-versus-threads graph in the
[README](README.md); the suite runs it at a single fixed configuration. The README graph comes
from a separate sweep on the same machine, see [benchmark/README.md](benchmark/README.md).

## Allocators

The following allocators were built and run. The `Key` column is the short name used by
mimalloc-bench and in the captured CSV files (the graphs spell out the full names). Versions
are those pinned by mimalloc-bench at the time of the run, with its patches applied, except
rpmalloc, built from `develop` at `7e53a77` instead of the pinned `b4dce42`:

| Key | Allocator | Version |
|-----|-----------|---------|
| rp | rpmalloc | develop `7e53a77` |
| mi, mi2, mi3 | mimalloc | 1.8.2, 2.1.2, 3.7.0 |
| je | jemalloc | 5.4.0 |
| tc | tcmalloc (gperftools minimal) | 2.18 |
| sn, sn-sec | snmalloc | 0.7.6 |
| hd | Hoard | master `cbcf5f0` |
| tbb | Intel TBB malloc | 2023.1.0 |
| sm | SuperMalloc | master `709663f` |
| scudo | scudo (LLVM standalone) | main `2026b46` |
| lt | ltalloc | master `d31b0c9` |
| mng | musl mallocng | master `2ed5881` |
| iso | isoalloc | 1.2.5 |
| hm, hml | hardened_malloc, light | 11 |
| sg | SlimGuard | master `6d7d065` |
| ff, fg, gd | ffmalloc, FreeGuard, Guarder | master `2f24ecf`, `bfdf6d9`, `9e85978` |
| mesh, nomesh | Mesh | master `3957e05` |
| lf | lockfree-malloc | master `915f51b` |
| lp | libpas (WebKit bmalloc) | main `dd7a9ead` |
| yal | yalloc | main `d077646` |
| rmalloc | rmalloc | master `3498679` |
| sys | system glibc malloc | 2.43 |

## Reproducing

The graphs are generated from the captured result files in
[benchmark/results](benchmark/results):

- `mimalloc-bench-allt.csv` - the merged `allt` suite results, in the mimalloc-bench
  `benchres.csv` format (`benchmark allocator elapsed rss user sys page-faults page-reclaims`),
  with a row holding only the benchmark and allocator for each run that failed.
- `rptest-threads.csv` - the rptest thread sweep used by the README graph, a separate run on
  the same machine; [benchmark/README.md](benchmark/README.md) describes that sweep, and
  `rptest-threads-runs.csv` holds its individual runs.

To regenerate the `allt` data, build the allocators and benchmarks in a mimalloc-bench
checkout and run the suite from `out/bench`:

```
../../bench.sh -T=600 sys rp mi mi2 mi3 je tc sn sn-sec hd sm tbb lt iso scudo \
    ff gd hm hml lf lp mesh nomesh mng sg fg yal rmalloc allt
```

This run differed in a few ways. rpmalloc was built from `develop` at `7e53a77` in `extern/rp`
with mimalloc-bench's own recipe for it, instead of the pinned commit. On Ubuntu 26.04 AppArmor
stops the preload into `/usr/bin/gs`, so an unconfined copy of `gs` was put first in `PATH`
(mimalloc-bench's README describes the problem and unloads the AppArmor profile instead). Each
allocator had its own invocation, in its own cgroup with the 24 GiB memory limit.

Each invocation writes the measured rows to `benchres.csv` and lists the runs that failed under
"Failed tests:". A run killed at the memory limit ends the invocation without that list, so
it was recorded as failed, the rows finished before it were taken from the invocation's
output, and the remaining benchmarks were run in a new invocation. The invocations' results
were merged in `bench.sh`'s order, with a row holding only the benchmark and allocator for each
failed run, into `benchmark/results/mimalloc-bench-allt.csv`; rpmalloc's rows come from its
separate session, whose check runs are not in the file. Then regenerate the graphs:

```
python3 benchmark/plot.py
```

`plot.py` requires only `matplotlib`. The graph filtering (the 4x omission rule and dropping
allocators that failed many benchmarks) is applied in the plotting step; the captured CSV
files are always complete and unfiltered.

`plot.py` treats a failed run as a missing result rather than as an instant (fastest or
smallest) one. An allocator that failed more than two benchmarks is dropped from the graphs
entirely: on this run FreeGuard (23 failures), Guarder (9), lockfree-malloc (4), ltalloc (3)
and rmalloc (3). Guarder on sh8bench and xmalloc-test and rmalloc on both larson benchmarks
were stopped by the 24 GiB memory limit. Isolated failures, most of them on sh8bench, simply
leave a missing data point.

## Windows

mimalloc-bench builds and runs only on Linux and macOS, so on Windows the benchmarks of the
`allt` set that are portable C and C++ were built natively and run by the scripts in
[benchmark/windows](benchmark/windows), which follow `bench.sh`.
[benchmark/windows/README.md](benchmark/windows/README.md) describes the build, how the
allocators are linked, and the few source changes the Windows build needed. These numbers
come from a different machine than the Linux numbers above, so the two sets can't be compared
with each other, only the allocators within each set.

The machine:

- Amazon EC2 `g6.8xlarge` virtual machine, AMD EPYC 7R13 (Zen 3), 16 cores / 32 threads,
  128 GB RAM
- Windows 11 Enterprise 10.0.26200, power plan Ultimate Performance, with the usual desktop
  applications open but idle
- MSVC 14.44.35207 (Visual Studio 2022 17.14), Windows SDK 10.0.28000.0, LLVM clang-cl 18.1.8
- mimalloc-bench at commit `79054440`, the same as the Linux run
- rpmalloc at `e275b53`, `develop` at `7e53a77` with the cache colored medium pages (see below),
  a default `configure.py` release build with MSVC

21 of the 29 `allt` benchmarks ran. The real programs and servers (lean, gs, lua, linux, both
rbstress runs, redis and rocksdb) can't reasonably be built on Windows and are left out.
Windows has no `LD_PRELOAD`, so each benchmark was linked once per allocator against the static
C runtime, with the allocator taking over all of the C runtime's allocation entry points. Every
allocation of the process, the C runtime's own included, goes to the allocator under test. The
system allocator is the Windows heap, the C runtime's `malloc` on the process heap.

Each benchmark ran three times per allocator, in three passes over all benchmarks with the
allocator order rotated between passes, and the results are the run with the median elapsed
time. The fastest and slowest of the three runs differ by 2% at the median, and by more only on
runs well under a second. All runs completed, with a 600 second limit per run and no memory
limit.

A first Windows run, with rpmalloc from `develop` at `7e53a77` and the Balanced power plan, had
rpmalloc 18% behind mimalloc 2 on rptest, and with more than 16 threads its rptest times varied
between two levels from run to run. The cause was the layout of medium pages: their blocks all
started at one of four offsets within a memory page, so the block starts of all medium pages and
threads competed for four of the 64 sets of the L1 data cache, which the two hardware threads of
a core share. rpmalloc now starts the blocks of each medium page a cache color offset past the
page start (see the CHANGELOG). Over 30 runs of rptest each, its time at 24 threads went from
0.597 to 0.484 at the median, against 0.543 for mimalloc 2 and 0.545 for tbbmalloc, and at 32
threads from 1.118 to 1.037, against 1.059 and 1.024. The power plan made no measurable
difference: rerunning the multithreaded rptest, larson, xmalloc-test and glibc-thread under
Ultimate Performance moved the times of all allocators by -7% to +4%, in no consistent
direction.

### Results on Windows

rpmalloc is the fastest of the 8 allocators on 8 of the 21 benchmarks (cfrac, both larson runs,
sh6bench, sh8bench, xmalloc-test, glibc-simple and glibc-thread). On 7 more it is the fastest or
within 2% of the fastest (espresso, barnes, alloc-test1, alloc-testN, cache-scratch1,
cache-thrash1 and cache-thrashN). Its largest gap is on mstress, where it takes 12% longer than
mimalloc 3 (1.08 against 0.96 seconds, with tbbmalloc, mimalloc 1 and mimalloc 2 at 1.04 to
1.07). On rptest it is 4% behind tbbmalloc and 2% behind mimalloc 2 (0.98 against 0.95 and
0.97), on malloc-large 5% behind mimalloc 1, and on cache-scratchN, a 0.15 second run, 5% behind
mimalloc 3. On mleak10 and mleak100, where many threads exit and leave memory behind, it takes 7
to 8% longer than the Windows heap. Over all 21 benchmarks the other allocators take on average
(geometric mean) 9% longer than rpmalloc for the three mimalloc versions, 33% longer for
tbbmalloc, 2.0 times as long for jemalloc, 2.1 times for tcmalloc and 2.3 times for the Windows
heap.

The Windows results differ from Linux in a few places:

- On larson rpmalloc takes 1.9 seconds against 2.1 to 2.3 for the mimalloc versions, 2.5 to 3.6
  for tcmalloc, tbbmalloc and jemalloc, and 7.2 for the Windows heap.
- On the single-threaded cfrac, where glibc, rpmalloc, mimalloc, jemalloc and tcmalloc are
  within 4% of each other on Linux, rpmalloc (3.8 seconds) leads mimalloc 1 by 3% and tcmalloc
  by 8%. jemalloc takes 41% longer than rpmalloc and the Windows heap 76% longer.
- The Windows heap is slowest by far on the multithreaded benchmarks: 9.0 times rpmalloc's time
  on alloc-testN, 7.1 times on glibc-thread, 6.8 times on sh8bench and about 5 times on sh6bench
  and mstress.
- jemalloc takes 5.4 times as long as rpmalloc on mstress and 21 times on cache-scratchN. On
  malloc-large it peaks at 2.0 GiB, four times rpmalloc's working set.
- tcmalloc takes more than 20 times as long as rpmalloc on sh8bench, xmalloc-test,
  cache-scratchN and cache-thrashN (on Linux sh8bench and xmalloc-test are its weak spots too).

rpmalloc's peak working set is about the same as the mimalloc versions' (geometric mean within
3%). jemalloc peaks 6% and tcmalloc 3% higher on average, tbbmalloc 4% lower and the Windows
heap 21% lower. Its working set is furthest above the leanest allocator's on xmalloc-test,
larson and mstress. On larson it peaks at 290 MiB, about the same as mimalloc 1 and tbbmalloc,
while mimalloc 3 uses 246 MiB and tcmalloc 115 MiB. On mstress it peaks at 1.1 GiB, between
mimalloc 2 at 1.0 GiB and mimalloc 1 at 1.2 GiB, where mimalloc 3, tbbmalloc, tcmalloc and the
Windows heap stay under 0.6 GiB. On xmalloc-test it uses 92 MiB, the same as mimalloc 2, against
81 MiB for mimalloc 3, 60 MiB for tbbmalloc and 27 to 28 MiB for tcmalloc and the Windows heap.

Elapsed wall-clock time per benchmark on Windows, lower is better (for larson, rptest,
xmalloc-test and glibc-thread the time is derived from the benchmark's own throughput figure,
as on Linux). As in the Linux graphs, allocators more than 4x slower than rpmalloc on a
benchmark are omitted from that benchmark's chart.

![mimalloc-bench allt time on Windows](benchmark/images/allt-windows-time.png)

Peak working set per benchmark on Windows, lower is better.

![mimalloc-bench allt peak working set on Windows](benchmark/images/allt-windows-rss.png)

### Allocators on Windows

The allocators are those of the Linux run that support Windows, at the same versions, built
with MSVC using their own release settings. snmalloc is not included: as the C runtime's
allocator it crashes on the first allocation of the process, as described in
[benchmark/windows/README.md](benchmark/windows/README.md).

| Key | Allocator | Version | Build |
|-----|-----------|---------|-------|
| sys | Windows heap | Windows 11 10.0.26200 | the static C runtime's `malloc`, `HeapAlloc` on the process heap |
| rp | rpmalloc | `e275b53` | `configure.py` release static library with its own override |
| mi, mi2, mi3 | mimalloc | 1.8.2, 2.1.2, 3.7.0 | CMake release static library |
| je | jemalloc | 5.4.0 | release archive, the release-static settings of its Visual Studio project |
| tc | tcmalloc (gperftools minimal) | 2.18 | CMake release static library |
| tbb | Intel TBB malloc | 2023.1.0 | CMake release DLL, as oneTBB supports it |

### Reproducing on Windows

The results are in [benchmark/results](benchmark/results):
`mimalloc-bench-allt-windows.csv` in the same format as the Linux results (the `rss` column
holds the peak working set, and `page-reclaims` the Windows page fault count), and
`mimalloc-bench-allt-windows-runs.csv` with every individual run. From a Visual Studio x64
developer command prompt, with LLVM, Python 3, CMake, Ninja and Git for Windows (including its
`usr\bin` directory, for `sh` and `patch`) on `PATH`:

```
python benchmark\windows\build.py --workdir C:\bench --setup
python benchmark\windows\run.py --workdir C:\bench --output benchmark\results\mimalloc-bench-allt-windows.csv ^
    --runs-output benchmark\results\mimalloc-bench-allt-windows-runs.csv
python benchmark\plot.py
```
