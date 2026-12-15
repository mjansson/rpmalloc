# Benchmarks

These results are produced with the [mimalloc-bench](https://github.com/daanx/mimalloc-bench)
allocator benchmark suite, running its `allt` set of benchmarks across a wide range of
allocators. The raw captured results and the plotting script live in the [benchmark](benchmark)
directory, so the graphs below can be regenerated and extended (see
[Reproducing](#reproducing) below).

All numbers in this file were collected on a single machine:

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
rpmalloc's results come from a later session, after `develop` began backing huge blocks, those
above 2 MiB, by transparent huge pages by default in mode `madvise`. In that session glibc,
mimalloc 1, mimalloc 3, snmalloc and jemalloc ran the suite again as a check: over the 29
benchmarks the geometric means of their elapsed times and peak memory were within 0.5% and 2%
of the first session's, so the other allocators' results are those of the first session.
Single benchmarks differed between the sessions by up to 12% in elapsed time (20% on the runs
of 0.05 to 0.07 seconds, timed to 0.01 seconds) and by up to 23% in peak memory. Each result
is a single run of the benchmark. As with any allocator benchmark, the absolute numbers are
specific to this machine and workload mix and should be read as relative comparisons, not
absolute performance figures.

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
are returned to the OS, and in mode `madvise` only huge blocks use transparent huge pages.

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
output, and the remaining benchmarks were run in a new invocation. The results of the first
session's invocations were merged in `bench.sh`'s order, with a row holding only the benchmark
and allocator for each failed run, into `benchmark/results/mimalloc-bench-allt.csv`, and
rpmalloc's rows were then replaced by those of its later invocation (the rows of the check
invocations are not in the file). Then regenerate the graphs:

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
