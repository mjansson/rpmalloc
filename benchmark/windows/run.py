#!/usr/bin/env python3
# Run the mimalloc-bench 'allt' benchmarks that build on Windows (see build.py) for every
# allocator, measuring each run as mimalloc-bench's bench.sh does with GNU time.
#
#   python run.py --workdir DIR --output results.csv [--runs-output runs.csv] [--passes 5]
#   python run.py --from-runs runs.csv --output results.csv
#
# The commands and arguments are those of bench.sh, with N the number of logical processors.
# For each run the elapsed wall clock time, the peak working set, the user and kernel CPU time
# and the page fault count of the process are taken from the Windows process accounting. As in
# bench.sh, the time of larson, rptest, xmalloc-test and glibc-thread is derived from the
# benchmark's own throughput figure.
#
# Each pass runs every benchmark once per allocator, the allocators in turn for each benchmark,
# with the allocator order rotated between passes. The results file holds, per benchmark and
# allocator, each measure as the mean of the runs without its lowest and highest value (with
# five passes, the mean of the middle three), in the mimalloc-bench benchres.csv format; the
# runs file holds every run. With --from-runs the results file is written from an earlier runs
# file, without running anything.

import argparse
import csv
import ctypes
import ctypes.wintypes as wt
import os
import platform
import re
import subprocess
import sys
import time
import winreg

ALLOCATORS = ["sys", "rp", "mi", "mi2", "mi3", "je", "tc", "tbb"]


class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD),
        ("PageFaultCount", wt.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
    ]


kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.GetProcessTimes.argtypes = [wt.HANDLE] + [ctypes.POINTER(wt.FILETIME)] * 4
kernel32.K32GetProcessMemoryInfo.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS), wt.DWORD]


def filetime_seconds(ft):
    return ((ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 1e7


def process_accounting(handle):
    creation, exit_time, kernel, user = wt.FILETIME(), wt.FILETIME(), wt.FILETIME(), wt.FILETIME()
    if not kernel32.GetProcessTimes(handle, ctypes.byref(creation), ctypes.byref(exit_time), ctypes.byref(kernel),
                                    ctypes.byref(user)):
        raise ctypes.WinError(ctypes.get_last_error())
    counters = PROCESS_MEMORY_COUNTERS()
    counters.cb = ctypes.sizeof(counters)
    if not kernel32.K32GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
        raise ctypes.WinError(ctypes.get_last_error())
    return {
        "user": filetime_seconds(user),
        "sys": filetime_seconds(kernel),
        "rss_kib": counters.PeakWorkingSetSize // 1024,
        "commit_kib": counters.PeakPagefileUsage // 1024,
        "faults": counters.PageFaultCount,
    }


def tests(benchdir, procs):
    """The allt tests that build on Windows, in bench.sh order: (name, binary, arguments, stdin file, time parser)"""
    def larson_time(out):
        m = re.search(r"relative time: ([0-9.]+)", out)
        return float(m.group(1)) if m else None

    def rptest_time(out):
        m = re.search(r"\.\.\.([0-9]+) memory ops", out)
        return 2000000.0 / int(m.group(1)) if m else None

    def xmalloc_time(out):
        m = re.search(r"rtime: ([0-9.]+)", out)
        return float(m.group(1)) if m else None

    def glibc_thread_time(out):
        m = re.search(r"^([0-9.]+) iterations", out, re.M)
        return 1000000000.0 / float(m.group(1)) if m else None

    largest = os.path.join(benchdir, "espresso", "largest.espresso")
    alloc_test_threads = min(procs, 16)  # 16 is the maximum of alloc-test
    return [
        ("cfrac", "cfrac", ["17545186520507317056371138836327483792789528"], None, None),
        ("espresso", "espresso", [largest], None, None),
        ("barnes", "barnes", [], os.path.join(benchdir, "barnes", "input"), None),
        ("larsonN", "larson", ["5", "8", "1000", "5000", "100", "4141", str(procs)], None, larson_time),
        ("larsonN-sized", "larson-sized", ["5", "8", "1000", "5000", "100", "4141", str(procs)], None, larson_time),
        ("mstressN", "mstress", [str(procs), "50", "25"], None, None),
        ("rptestN", "rptest", [str(procs), "0", "1", "2", "500", "1000", "100", "8", "16000"], None, rptest_time),
        ("alloc-test1", "alloc-test", ["1"], None, None),
        ("alloc-testN", "alloc-test", [str(alloc_test_threads)], None, None),
        ("sh6benchN", "sh6bench", [str(procs * 2)], None, None),
        ("sh8benchN", "sh8bench", [str(procs * 2)], None, None),
        ("xmalloc-testN", "xmalloc-test", ["-w", str(procs), "-t", "5", "-s", "64"], None, xmalloc_time),
        ("cache-scratch1", "cache-scratch", ["1", "1000", "1", "2000000", str(procs)], None, None),
        ("cache-scratchN", "cache-scratch", [str(procs), "1000", "1", "2000000", str(procs)], None, None),
        ("glibc-simple", "glibc-simple", [], None, None),
        ("glibc-thread", "glibc-thread", [str(procs)], None, glibc_thread_time),
        ("malloc-large", "malloc-large", [], None, None),
        ("mleak10", "mleak", ["5"], None, None),
        ("mleak100", "mleak", ["50"], None, None),
        ("cache-thrash1", "cache-thrash", ["1", "1000", "1", "2000000", str(procs)], None, None),
        ("cache-thrashN", "cache-thrash", [str(procs), "1000", "1", "2000000", str(procs)], None, None),
    ]


def run_one(exe, args, stdin_path, outfile, timeout):
    """Run a benchmark, returns (exit code or None on timeout, wall time, accounting, output)"""
    stdin = open(stdin_path, "rb") if stdin_path else subprocess.DEVNULL
    with open(outfile, "wb") as out:
        start = time.perf_counter()
        proc = subprocess.Popen([exe] + args, stdin=stdin, stdout=out, stderr=subprocess.STDOUT,
                                cwd=os.path.dirname(outfile))
        try:
            code = proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            code = None
        wall = time.perf_counter() - start
        accounting = process_accounting(int(proc._handle))
    if stdin_path:
        stdin.close()
    output = open(outfile, "rb").read().decode("latin-1")
    return code, wall, accounting, output


def processor_name():
    try:
        key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0")
        return winreg.QueryValueEx(key, "ProcessorNameString")[0].strip()
    except OSError:
        return platform.processor()


def trimmed_mean(values):
    """The mean without the lowest and highest value, once there are at least three"""
    ordered = sorted(values)
    if len(ordered) >= 3:
        ordered = ordered[1:-1]
    return sum(ordered) / len(ordered)


def read_runs(path):
    """The runs and failures recorded in a runs file, and the number of passes"""
    runs, failures, passes = {}, {}, 0
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            key = (row["benchmark"], row["allocator"])
            passes = max(passes, int(row["pass"]))
            if not row["elapsed_s"]:
                failures.setdefault(key, []).append("exit code {}".format(row["exit_code"] or "none, timed out"))
                continue
            runs.setdefault(key, []).append({
                "elapsed": float(row["elapsed_s"]), "wall": float(row["wall_s"]),
                "rss_kib": int(row["peak_working_set_kib"]), "commit_kib": int(row["peak_commit_kib"]),
                "user": float(row["user_s"]), "sys": float(row["sys_s"]), "faults": int(row["page_faults"]),
            })
    return runs, failures, passes


def write_results(path, selected, allocs, runs, failures, passes, timeout):
    procs = os.cpu_count()
    with open(path, "w") as f:
        f.write("# benchmark allocator elapsed rss user sys page-faults page-reclaims\n")
        f.write("# Windows {} on {} logical processors ({}), each measure the mean of the runs of {} passes without its "
                "lowest and highest value; rss is the peak working set in KiB, page-faults is 0 and page-reclaims is "
                "the Windows page fault count (soft and hard faults)\n".format(platform.version(), procs,
                                                                             processor_name(), passes))
        f.write("# a row with only the benchmark and allocator is a test that failed in at least one pass: it crashed "
                "or exited with an error, or hit the {:.0f} s time limit\n".format(timeout))
        for name, _, _, _, _ in selected:
            for alloc in allocs:
                key = (name, alloc)
                if key in failures or key not in runs:
                    f.write("{} {}\n".format(name, alloc))
                    continue
                mean = {field: trimmed_mean([r[field] for r in runs[key]])
                        for field in ("elapsed", "rss_kib", "user", "sys", "faults")}
                f.write("{} {} {:.3f} {:.0f} {:.2f} {:.2f} 0 {:.0f}\n".format(
                    name, alloc, mean["elapsed"], mean["rss_kib"], mean["user"], mean["sys"], mean["faults"]))


def main():
    parser = argparse.ArgumentParser(description="Run the mimalloc-bench benchmarks on Windows")
    parser.add_argument("--workdir", help="the build.py work directory")
    parser.add_argument("--from-runs", help="write the results file from this runs file instead of running")
    parser.add_argument("--output", required=True, help="results file in the benchres.csv format")
    parser.add_argument("--runs-output", help="file recording every run")
    parser.add_argument("--alloc", default=",".join(ALLOCATORS), help="comma separated allocators")
    parser.add_argument("--bench", default="", help="comma separated tests (default all)")
    parser.add_argument("--passes", type=int, default=5)
    parser.add_argument("--timeout", type=float, default=600.0, help="time limit per run in seconds")
    args = parser.parse_args()
    if not args.workdir and not args.from_runs:
        parser.error("--workdir or --from-runs is required")

    workdir = os.path.abspath(args.workdir or ".")
    benchdir = os.path.join(workdir, "mimalloc-bench", "bench")
    allocs = [a for a in args.alloc.split(",") if a]
    procs = os.cpu_count()
    selected = tests(benchdir, procs)
    if args.bench:
        wanted = args.bench.split(",")
        selected = [t for t in selected if t[0] in wanted]
    if args.from_runs:
        runs, failures, passes = read_runs(args.from_runs)
        write_results(args.output, selected, allocs, runs, failures, passes, args.timeout)
        return
    logdir = os.path.join(workdir, "runs")
    os.makedirs(logdir, exist_ok=True)

    runs = {}  # (test, alloc) -> list of run dicts
    failures = {}  # (test, alloc) -> list of reasons
    runs_file = open(args.runs_output, "w") if args.runs_output else None
    if runs_file:
        runs_file.write("pass,benchmark,allocator,exit_code,wall_s,elapsed_s,peak_working_set_kib,peak_commit_kib,"
                        "user_s,sys_s,page_faults\n")
    for npass in range(args.passes):
        rotation = npass % len(allocs)
        order = allocs[rotation:] + allocs[:rotation]
        for name, binary, bench_args, stdin_path, time_parser in selected:
            for alloc in order:
                exe = os.path.join(workdir, "out", alloc, binary + ".exe")
                outfile = os.path.join(logdir, "{}-{}-{}-out.txt".format(name, alloc, npass + 1))
                code, wall, acct, output = run_one(exe, bench_args, stdin_path, outfile, args.timeout)
                elapsed = wall
                reason = None
                if code is None:
                    reason = "timed out after {:.0f} s".format(args.timeout)
                elif code != 0:
                    reason = "exit code 0x{:08x}".format(code & 0xffffffff)
                elif time_parser:
                    elapsed = time_parser(output)
                    if elapsed is None:
                        reason = "no throughput figure in the output"
                key = (name, alloc)
                if reason:
                    failures.setdefault(key, []).append(reason)
                    print("pass {} {} {}: FAILED, {}".format(npass + 1, name, alloc, reason), flush=True)
                else:
                    run = dict(acct, elapsed=elapsed, wall=wall)
                    runs.setdefault(key, []).append(run)
                    print("pass {} {} {}: {:.3f} s, {} MiB".format(npass + 1, name, alloc, elapsed,
                                                                   acct["rss_kib"] // 1024), flush=True)
                if runs_file:
                    runs_file.write("{},{},{},{},{:.3f},{},{},{},{:.3f},{:.3f},{}\n".format(
                        npass + 1, name, alloc, "" if code is None else code, wall,
                        "" if reason else "{:.3f}".format(elapsed), acct["rss_kib"], acct["commit_kib"], acct["user"],
                        acct["sys"], acct["faults"]))
                    runs_file.flush()

    write_results(args.output, selected, allocs, runs, failures, args.passes, args.timeout)
    if failures:
        print("Failed tests: " + " ".join("{}:{}".format(t, a) for t, a in sorted(failures)))


if __name__ == "__main__":
    main()
