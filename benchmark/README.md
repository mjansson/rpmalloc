# Benchmark results and graphs

This directory holds the captured benchmark results and the script that turns them into the
graphs shown in the [README](../README.md) and [BENCHMARKS](../BENCHMARKS.md) documents.

- `results/rptest-threads.csv` - rptest throughput sweep (random `[16, 8000]` bytes, linear
  falloff, cross-thread frees) for 1 to 16 threads, one row per allocator and thread count:
  the median throughput in memory operations per CPU second and the median peak resident
  memory in MiB of three runs, each taken separately. The exact rptest command is recorded as
  a comment on the first line.
- `results/rptest-threads-runs.csv` - every individual rptest run behind
  `rptest-threads.csv`, with its pass, wall time and exit code. The crashed (exit code -11) and
  hung and killed (exit code -9) ltalloc runs are recorded without results, followed by the
  repeated runs.
- `results/mimalloc-bench-allt.csv` - the [mimalloc-bench](https://github.com/daanx/mimalloc-bench)
  `allt` suite results on Linux, each the mean of the runs that completed in five passes, in
  the mimalloc-bench `benchres.csv` format (`benchmark allocator elapsed rss user sys
  page-faults page-reclaims`), and `results/mimalloc-bench-allt-runs.csv` with every individual
  run behind it.
- `results/mimalloc-bench-allt-windows.csv` - the `allt` benchmarks that build natively on
  Windows, run on Windows, each the mean of the middle three of five runs, in the same format,
  and `results/mimalloc-bench-allt-windows-runs.csv`
  with every individual run behind it. [windows/README.md](windows/README.md) describes how they
  are built and run.
- `images/` - the generated PNG graphs.
- `plot.py` - regenerates the graphs from the result files. Requires `matplotlib`.
- `windows/` - the scripts that build and run the mimalloc-bench benchmarks on Windows.

All result files are complete and unfiltered. For readability the graphs omit allocators
that are more than 4x slower than rpmalloc on a given benchmark (for the rptest sweep, on
average across the thread counts), and drop allocators that failed many benchmarks entirely;
this filtering happens in `plot.py`, not in the data. In the `allt` result files a row with
only the benchmark and allocator is a benchmark that failed, on Linux in every pass and on
Windows in any pass, and in `results/mimalloc-bench-allt-runs.csv` a failed run has empty
fields; `plot.py` treats a failure as a missing result rather than an instant one.

```
python3 plot.py
```

## rptest thread sweep

The rptest graphs (`images/rptest-perf.png` and `images/rptest-memory.png`) come from the
`rptest` binary of mimalloc-bench, run as

```
rptest <threads> 0 1 2 2000 30000 3000 16 8000
```

that is random sizes in `[16, 8000]` bytes with a linear falloff, a cross-thread free rate
of 2, 2000 loops, 30000 allocations and 3000 operations, for 1 to 16 threads. The threads
were not pinned (default scheduler). Each allocator was loaded with `LD_PRELOAD`, and glibc is
the system allocator with nothing preloaded. Three passes ran over all allocators and thread
counts, in rotating allocator order, and the graphs show for each allocator and thread count
the median of its three runs, for throughput and for peak memory separately. Runs disturbed
by other processes would have been repeated; none were.

Machine: AMD Ryzen AI MAX+ 395 (Zen 5, 16 cores / 32 threads on two CCDs of 8 cores, one
NUMA node), Ubuntu 26.04.1 LTS, Linux 7.0.0-48-generic, glibc 2.43, transparent huge pages in
mode `madvise`, CPU governor `performance` with boost on.

The allocators, built with gcc 15.2.0 unless stated:

| Key | Allocator | Version and build |
|-----|-----------|-------------------|
| rp | rpmalloc | develop 186cead, `configure.py` default release build with clang 21.1.8, `librpmalloc.so` with the malloc override |
| mi, mi2, mi3 | mimalloc | 1.8.2, 2.5.2, 3.5.4 |
| je | jemalloc | 5.3.1 |
| tc | tcmalloc | gperftools 2.18 (`tcmalloc_minimal`) |
| sn | snmalloc | 0.7.6 (`libsnmallocshim`, clang++ 21) |
| hd | Hoard | commit 6577c22b (2025-03-30) with Heap-Layers 0df48633 |
| tbb | tbbmalloc | oneTBB 2023.1.0 (`tbbmalloc_proxy`) |
| lt | ltalloc | master d31b0c9, built with its own makefile (`-O3 -march=native`) |
| sys | glibc | 2.43, the system allocator |

ltalloc crashed (SIGSEGV) in 23 runs and hung in 1 run of the 552 runs, at 2 to 16 threads.
Those runs were repeated, and are recorded with their exit codes in
`results/rptest-threads-runs.csv`.

## mimalloc-bench allt

The `allt` graphs (`images/allt-time.png` and `images/allt-rss.png`) come from
`results/mimalloc-bench-allt.csv`, a separate run on the same machine as the rptest sweep. See
[BENCHMARKS.md](../BENCHMARKS.md) for the `allt` run, its machine configuration, the
allocator list and versions, and instructions for regenerating the underlying data.

The Windows graphs (`images/allt-windows-time.png` and `images/allt-windows-rss.png`) come
from `results/mimalloc-bench-allt-windows.csv`, a run on a different machine, described in the
Windows section of [BENCHMARKS.md](../BENCHMARKS.md).
