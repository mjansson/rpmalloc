#!/usr/bin/env python3
# Build the mimalloc-bench benchmarks natively on Windows, once per allocator.
#
# mimalloc-bench's own scripts only run on Linux and macOS, where every allocator is
# preloaded into the same benchmark binaries. On Windows each benchmark is instead
# linked once per allocator against the static C runtime, with the allocator taking
# over the C runtime's allocation entry points (see shim/alloc-shim.h), so all the
# allocations of the process go to the allocator under test.
#
#   python build.py --workdir DIR --setup   fetch and build mimalloc-bench and the allocators
#   python build.py --workdir DIR           build the benchmarks for every allocator
#
# Run it from a Visual Studio x64 developer environment (cl, link and lib on PATH),
# with LLVM's clang-cl installed, and with Git for Windows' usr\bin (sh, patch) on
# PATH for the setup step. The C benchmarks are compiled with clang-cl, which accepts the GNU C
# extensions and old C they use, the C++ benchmarks, the shims and the POSIX layer
# with MSVC, and the allocators with MSVC using their own release settings.

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

harnessdir = os.path.dirname(os.path.abspath(__file__))
repodir = os.path.dirname(os.path.dirname(harnessdir))

MIMALLOC_BENCH = ("https://github.com/daanx/mimalloc-bench", "79054440fe3de71e812dd53fbdae2d294cc96c67")

SHBENCH = [
    ("http://www.microquill.com/smartheap/shbench/bench.zip",
     "506354d66b9eebef105d757e055bc55e8d4aea1e7b51faab3da35b0466c923a1",
     "sh6bench.c", "sh6bench.patch", "sh6bench-new.c"),
    ("http://www.microquill.com/smartheap/SH8BENCH.zip",
     "12a8e75248c9dcbfee28245c12bc937a16ef56ec9cbfab88d0e348271667726f",
     "SH8BENCH.C", "sh8bench.patch", "sh8bench-new.c"),
]

# The versions mimalloc-bench pins, except rpmalloc which is built from this checkout
GIT_ALLOCATORS = {
    "mi": ("https://github.com/microsoft/mimalloc", "v1.8.2"),
    "mi2": ("https://github.com/microsoft/mimalloc", "v2.1.2"),
    "mi3": ("https://github.com/microsoft/mimalloc", "v3.7.0"),
    "tbb": ("https://github.com/oneapi-src/oneTBB", "v2023.1.0"),
    "tc": ("https://github.com/gperftools/gperftools", "gperftools-2.18"),
}
JEMALLOC = ("https://github.com/jemalloc/jemalloc/releases/download/5.4.0/jemalloc-5.4.0.tar.bz2", "jemalloc-5.4.0")

# snmalloc is not included: as the C runtime's allocator it crashes on the first allocation of the process, made by
# the C runtime's startup, as its own initialization registers an atexit handler which allocates through the not yet
# initialized C runtime exit table and so calls back into snmalloc before it is set up
ALLOCATORS = ["sys", "rp", "mi", "mi2", "mi3", "je", "tc", "tbb"]

CMAKE_COMMON = [
    "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
    "-DCMAKE_POLICY_DEFAULT_CMP0091=NEW",
]
STATIC_RUNTIME = ["-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"]

# Benchmark sources relative to mimalloc-bench/bench, with the defines of mimalloc-bench's
# bench/CMakeLists.txt, include directories and any extra compiler flags
CFRAC = ["cfrac.c", "pops.c", "pconst.c", "pio.c", "pabs.c", "pneg.c", "pcmp.c", "podd.c", "phalf.c",
         "padd.c", "psub.c", "pmul.c", "pdivmod.c", "psqrt.c", "ppowmod.c", "atop.c", "ptoa.c", "itop.c",
         "utop.c", "ptou.c", "errorp.c", "pfloat.c", "pidiv.c", "pimod.c", "picmp.c", "primes.c",
         "pcfrac.c", "pgcd.c"]
ESPRESSO = ["cofactor.c", "cols.c", "compl.c", "contain.c", "cubestr.c", "cvrin.c", "cvrm.c", "cvrmisc.c",
            "cvrout.c", "dominate.c", "equiv.c", "espresso.c", "essen.c", "exact.c", "expand.c", "gasp.c",
            "getopt.c", "gimpel.c", "globals.c", "hack.c", "indep.c", "irred.c", "main.c", "map.c",
            "matrix.c", "mincov.c", "opo.c", "pair.c", "part.c", "primes.c", "reduce.c", "rows.c", "set.c",
            "setc.c", "sharp.c", "sminterf.c", "solution.c", "sparse.c", "unate.c", "utility.c", "verify.c"]
BARNES = ["code.c", "code_io.c", "load.c", "grav.c", "getparam.c", "util.c"]

BENCHMARKS = {
    "cfrac": (["cfrac/" + s for s in CFRAC], ["NOMEMOPT=1"], []),
    "espresso": (["espresso/" + s for s in ESPRESSO], [], []),
    "barnes": (["barnes/" + s for s in BARNES], [], []),
    # larson includes <atomic> only on its non-Windows path
    "larson": (["larson/larson.cpp"], ["CPP=1"], [], ["/FIatomic"]),
    "larson-sized": (["larson/larson.cpp"], ["CPP=1", "SIZED=1"], [], ["/FIatomic"]),
    "alloc-test": (["alloc-test/test_common.cpp", "alloc-test/allocator_tester.cpp"], ["BENCH=4"], [],
                   ["/FIalloc-test-timestamp.h"]),
    # PROCS is the default of the CPU count prompt on Windows, which BENCH skips, 0 keeps the affinity unchanged
    "sh6bench": (["shbench/sh6bench-new.c"], ["BENCH=1", "SYS_MULTI_THREAD=1", "PROCS=0"], []),
    "sh8bench": (["shbench/sh8bench-new.c"], ["BENCH=1", "SYS_MULTI_THREAD=1", "PROCS=0"], []),
    "cache-scratch": (["cache-scratch/cache-scratch.cpp"], [], []),
    "cache-thrash": (["cache-thrash/cache-thrash.cpp"], [], []),
    "xmalloc-test": (["xmalloc-test/xmalloc-test.c"], [], []),
    "malloc-large": (["malloc-large/malloc-large.cpp"], [], []),
    "mstress": (["mstress/mstress.c"], [], []),
    "mleak": (["mleak/mleak.c"], [], []),
    "rptest": (["rptest/rptest.c", "rptest/thread.c", "rptest/timer.c"], [], ["rptest"]),
    "glibc-simple": (["glibc-bench/bench-malloc-simple.c"], [], []),
    "glibc-thread": (["glibc-bench/bench-malloc-thread.c"], [], []),
}

COMPAT_SOURCES = ["pthread.c", "posix.c", "getopt.c"]

# Source changes the Windows build needs, as (file, original text, replacement)
SOURCE_PATCHES = [
    # barnes declares time() as returning long in a block where a local variable hides the declaration in time.h,
    # which conflicts with the 64-bit time_t of the C runtime. Call the C runtime's _time64 instead.
    ("barnes/code.c", "{long time(); ", "{"),
    ("barnes/code.c", "time(0)", "_time64(0)"),
    # The SmartHeap benchmarks start their threads with _beginthread, which closes the thread handle when the thread
    # exits, so the handles they later wait on can be closed already. Start them with _beginthreadex instead.
    ("shbench/sh6bench-new.c", "(ThreadID)_beginthread(fn, 8192, arg)",
     "(ThreadID)_beginthreadex(NULL, 8192, (unsigned (__stdcall *)(void *))fn, arg, 0, NULL)"),
    ("shbench/sh8bench-new.c", "(ThreadID)_beginthread(fn, 8192, arg)",
     "(ThreadID)_beginthreadex(NULL, 8192, (unsigned (__stdcall *)(void *))fn, arg, 0, NULL)"),
    # cache-thrash leaves out the return of its pthread thread function on Windows
    ("cache-thrash/cache-thrash.cpp", "#if !defined(_WIN32)\n  return NULL;\n#endif\n", "  return NULL;\n"),
    # xmalloc-test counts the frees in long, which is 32 bits on Windows, and the total overflows
    ("xmalloc-test/xmalloc-test.c", "  long c\n", "  long long c\n"),
    ("xmalloc-test/xmalloc-test.c", "\tlong total = 0;", "\tlong long total = 0;"),
]

COMMON_FLAGS = ["/nologo", "/c", "/O2", "/MT", "/DNDEBUG", "/w", "/D_CRT_SECURE_NO_WARNINGS",
                "/D_CRT_NONSTDC_NO_WARNINGS"]
# As mimalloc-bench builds them with clang, the old C sources need these
CLANG_FLAGS = ["-Wno-implicit-function-declaration", "-Wno-implicit-int", "-Wno-int-conversion",
               "-Wno-incompatible-pointer-types", "-Wno-return-type"]
CXX_FLAGS = ["/EHsc", "/std:c++17", "/Zc:__cplusplus"]

# Linux gives every thread an 8 MiB stack by default, reserve the same here (only touched pages are committed)
LINK_FLAGS = ["/nologo", "/SUBSYSTEM:CONSOLE", "/OPT:REF", "/OPT:ICF", "/INCREMENTAL:NO", "/STACK:8388608", "/DEBUG"]
# The allocators whose libraries are built with whole program optimization (/GL)
LTCG_ALLOCATORS = ["rp", "je"]
SYSTEM_LIBS = ["kernel32.lib", "advapi32.lib", "psapi.lib", "synchronization.lib", "shlwapi.lib", "mincore.lib",
               "ntdll.lib"]


def run(cmd, cwd=None, log=None, env=None):
    print("+ " + " ".join(cmd), flush=True)
    if log:
        with open(log, "a") as f:
            f.write("+ " + " ".join(cmd) + "\n")
            f.flush()
            result = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, env=env)
    else:
        result = subprocess.run(cmd, cwd=cwd, env=env)
    if result.returncode != 0:
        sys.exit("command failed with exit code {}{}".format(result.returncode, ", see " + log if log else ""))


def download(url, path, sha256=None):
    if not os.path.exists(path):
        print("download " + url, flush=True)
        with urllib.request.urlopen(url) as response, open(path + ".tmp", "wb") as f:
            shutil.copyfileobj(response, f)
        os.replace(path + ".tmp", path)
    if sha256:
        digest = hashlib.sha256(open(path, "rb").read()).hexdigest()
        if digest != sha256:
            sys.exit("checksum mismatch for {}: {}".format(path, digest))


def git_checkout(url, ref, path, commit=None):
    if os.path.isdir(path):
        return
    if commit:
        run(["git", "clone", "-q", url, path])
        run(["git", "-c", "advice.detachedHead=false", "checkout", "-q", commit], cwd=path)
    else:
        run(["git", "-c", "advice.detachedHead=false", "clone", "-q", "--depth", "1", "--branch", ref, url, path])


def to_lf(path):
    data = open(path, "rb").read().replace(b"\r\n", b"\n")
    open(path, "wb").write(data)


def setup_bench(workdir):
    benchdir = os.path.join(workdir, "mimalloc-bench")
    git_checkout(MIMALLOC_BENCH[0], None, benchdir, commit=MIMALLOC_BENCH[1])
    shdir = os.path.join(benchdir, "bench", "shbench")
    for url, sha256, source, patch, output in SHBENCH:
        if os.path.exists(os.path.join(shdir, output)):
            continue
        archive = os.path.join(workdir, "dl", os.path.basename(url))
        os.makedirs(os.path.dirname(archive), exist_ok=True)
        download(url, archive, sha256)
        with zipfile.ZipFile(archive) as z:
            z.extract(source, shdir)
        to_lf(os.path.join(shdir, source))
        to_lf(os.path.join(shdir, patch))
        run(["patch", "-p1", "-o", output, source, patch], cwd=shdir)
    for source, original, replacement in SOURCE_PATCHES:
        path = os.path.join(benchdir, "bench", source)
        text = open(path, newline="").read()
        if original in text:
            open(path, "w", newline="").write(text.replace(original, replacement))


def setup_allocators(workdir, allocs):
    allocdir = os.path.join(workdir, "alloc")
    os.makedirs(allocdir, exist_ok=True)
    for name in allocs:
        path = os.path.join(allocdir, name)
        log = os.path.join(allocdir, name + ".log")
        if name in GIT_ALLOCATORS:
            git_checkout(GIT_ALLOCATORS[name][0], GIT_ALLOCATORS[name][1], path)
        out = os.path.join(path, "out")
        if name in ("mi", "mi2", "mi3"):
            if not os.path.isdir(out):
                run(["cmake", "-S", path, "-B", out] + CMAKE_COMMON + STATIC_RUNTIME +
                    ["-DMI_BUILD_SHARED=OFF", "-DMI_BUILD_OBJECT=OFF", "-DMI_BUILD_TESTS=OFF", "-DMI_OVERRIDE=OFF"],
                    log=log)
            run(["cmake", "--build", out], log=log)
        elif name == "tc":
            if not os.path.isdir(out):
                run(["cmake", "-S", path, "-B", out] + CMAKE_COMMON + STATIC_RUNTIME +
                    ["-DBUILD_SHARED_LIBS=OFF", "-DBUILD_TESTING=OFF"], log=log)
            run(["cmake", "--build", out, "--target", "tcmalloc_minimal"], log=log)
        elif name == "tbb":
            # tbbmalloc is only supported as a DLL, built with its default dynamic runtime
            if not os.path.isdir(out):
                run(["cmake", "-S", path, "-B", out] + CMAKE_COMMON +
                    ["-DTBB_TEST=OFF", "-DTBB_EXAMPLES=OFF", "-DTBBMALLOC_BUILD=ON", "-DTBBMALLOC_PROXY_BUILD=OFF",
                     "-DTBB_STRICT=OFF"], log=log)
            run(["cmake", "--build", out, "--target", "tbbmalloc"], log=log)
        elif name == "je":
            setup_jemalloc(allocdir, path, log)
        elif name == "rp":
            setup_rpmalloc(path, log)


def setup_jemalloc(allocdir, path, log):
    if not os.path.isdir(path):
        archive = os.path.join(allocdir, os.path.basename(JEMALLOC[0]))
        download(JEMALLOC[0], archive)
        with tarfile.open(archive) as t:
            t.extractall(allocdir, filter="data")
        os.replace(os.path.join(allocdir, JEMALLOC[1]), path)
    out = os.path.join(path, "out")
    if os.path.exists(os.path.join(out, "jemalloc.lib")):
        return
    # The release archive carries a generated configure script, which runs in the Git for Windows shell. Then
    # build the sources of the jemalloc Visual Studio project with the flags of its Release-static configuration.
    if not os.path.exists(os.path.join(path, "include", "jemalloc", "jemalloc.h")):
        env = dict(os.environ, CC="cl", CXX="cl")
        run(["sh", "-c", "./configure"], cwd=path, log=log, env=env)
    project = open(os.path.join(path, "msvc", "projects", "vc2022", "jemalloc", "jemalloc.vcxproj")).read()
    sources = []
    for line in project.splitlines():
        line = line.strip()
        if line.startswith("<ClCompile Include="):
            sources.append(os.path.join(path, "src", line.split('"')[1].split("\\")[-1]))
    os.makedirs(out, exist_ok=True)
    run(["cl", "/nologo", "/c", "/O2", "/Oi", "/Gy", "/GL", "/MT", "/W3", "/wd4090", "/wd4146", "/wd4267", "/wd4334",
         "/DJEMALLOC_NO_PRIVATE_NAMESPACE", "/D_REENTRANT", "/DJEMALLOC_EXPORT=", "/DNDEBUG", "/D_LIB",
         "/I" + os.path.join(path, "include"), "/I" + os.path.join(path, "include", "msvc_compat")] + sources,
        cwd=out, log=log)
    objs = sorted(f for f in os.listdir(out) if f.endswith(".obj"))
    run(["lib", "/nologo", "/LTCG", "/OUT:jemalloc.lib"] + objs, cwd=out, log=log)


def setup_rpmalloc(path, log):
    # Export this checkout and build it with its own configure.py default (release) settings
    if not os.path.isdir(path):
        os.makedirs(path)
        archive = subprocess.run(["git", "archive", "HEAD"], cwd=repodir, stdout=subprocess.PIPE, check=True).stdout
        tarpath = path + ".tar"
        open(tarpath, "wb").write(archive)
        with tarfile.open(tarpath) as t:
            t.extractall(path, filter="data")
        os.remove(tarpath)
        commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=repodir, stdout=subprocess.PIPE, check=True,
                                text=True).stdout.strip()
        open(os.path.join(path, "COMMIT"), "w").write(commit + "\n")
    run([sys.executable, "configure.py"], cwd=path, log=log)
    run(["ninja", "lib\\windows\\release\\x86-64\\rpmalloc.lib"], cwd=path, log=log)


def allocator_inputs(workdir, name):
    """Libraries, shim defines and runtime DLLs for linking an allocator"""
    alloc = os.path.join(workdir, "alloc", name)
    if name == "sys":
        return [], None, []
    if name == "rp":
        return [os.path.join(alloc, "lib", "windows", "release", "x86-64", "rpmalloc.lib")], None, []
    if name == "mi" or name == "mi2":
        return [os.path.join(alloc, "out", "mimalloc-static.lib")], "SHIM_MI", []
    if name == "mi3":
        return [os.path.join(alloc, "out", "mimalloc.lib")], "SHIM_MI", []
    if name == "je":
        return [os.path.join(alloc, "out", "jemalloc.lib")], "SHIM_JE", []
    if name == "tc":
        return [os.path.join(alloc, "out", "tcmalloc_minimal.lib"), os.path.join(alloc, "out", "common.lib")], \
            "SHIM_TC", []
    if name == "tbb":
        tbbdir = None
        for entry in os.listdir(os.path.join(alloc, "out")):
            if entry.endswith("_release") and os.path.isdir(os.path.join(alloc, "out", entry)):
                tbbdir = os.path.join(alloc, "out", entry)
        return [os.path.join(tbbdir, "tbbmalloc.lib")], "SHIM_TBB", [os.path.join(tbbdir, "tbbmalloc.dll")]
    sys.exit("unknown allocator " + name)


def compile_sources(sources, objdir, defines, includes, log, clang=None, extra_flags=()):
    """Compile with MSVC, or the C sources with clang-cl when given"""
    os.makedirs(objdir, exist_ok=True)
    objs = []
    for source in sources:
        obj = os.path.join(objdir, os.path.splitext(os.path.basename(source))[0] + ".obj")
        flags = list(COMMON_FLAGS)
        if source.endswith(".cpp") or source.endswith(".cc"):
            compiler = "cl"
            flags += CXX_FLAGS
        elif clang:
            compiler = clang
            flags += CLANG_FLAGS
        else:
            compiler = "cl"
        flags += ["/D" + d for d in defines] + ["/I" + i for i in includes] + list(extra_flags)
        run([compiler] + flags + ["/Fo" + obj, source], log=log)
        objs.append(obj)
    return objs


def build(workdir, allocs, benches, clang):
    benchdir = os.path.join(workdir, "mimalloc-bench", "bench")
    objroot = os.path.join(workdir, "obj")
    outroot = os.path.join(workdir, "out")
    log = os.path.join(workdir, "build.log")
    open(log, "w").close()
    compat_include = os.path.join(harnessdir, "compat", "include")
    shimdir = os.path.join(harnessdir, "shim")

    compat_objs = compile_sources([os.path.join(harnessdir, "compat", "src", s) for s in COMPAT_SOURCES],
                                  os.path.join(objroot, "compat"), [], [compat_include], log, clang)
    compat_lib = os.path.join(objroot, "compat.lib")
    run(["lib", "/nologo", "/OUT:" + compat_lib] + compat_objs, log=log)

    bench_objs = {}
    for bench in benches:
        sources, defines, includes = BENCHMARKS[bench][:3]
        extra_flags = BENCHMARKS[bench][3] if len(BENCHMARKS[bench]) > 3 else []
        bench_objs[bench] = compile_sources(
            [os.path.join(benchdir, s) for s in sources], os.path.join(objroot, "bench", bench), defines,
            [os.path.join(benchdir, i) for i in includes] + [compat_include], log, clang, extra_flags)

    for alloc in allocs:
        libs, shim_define, dlls = allocator_inputs(workdir, alloc)
        shimobjdir = os.path.join(objroot, "shim", alloc)
        if alloc == "sys":
            shim_objs = compile_sources([os.path.join(shimdir, "sys-shim.c")], shimobjdir, [], [], log)
        elif alloc == "rp":
            shim_objs = compile_sources([os.path.join(shimdir, "rp-new.cpp")], shimobjdir, [],
                                        [os.path.join(workdir, "alloc", "rp", "rpmalloc")], log)
        else:
            shim_objs = compile_sources([os.path.join(shimdir, "alloc-shim.c"),
                                         os.path.join(shimdir, "alloc-shim-new.cpp")], shimobjdir, [shim_define], [],
                                        log)
        outdir = os.path.join(outroot, alloc)
        os.makedirs(outdir, exist_ok=True)
        for dll in dlls:
            shutil.copy2(dll, outdir)
        for bench in benches:
            exe = os.path.join(outdir, bench + ".exe")
            ltcg = ["/LTCG"] if alloc in LTCG_ALLOCATORS else []
            run(["link"] + LINK_FLAGS + ltcg + ["/OUT:" + exe] + shim_objs + bench_objs[bench] + libs + [compat_lib] +
                SYSTEM_LIBS, log=log)


def main():
    parser = argparse.ArgumentParser(description="Build the mimalloc-bench benchmarks on Windows")
    parser.add_argument("--workdir", required=True, help="directory for the sources, builds and benchmark binaries")
    parser.add_argument("--setup", action="store_true", help="fetch and build mimalloc-bench and the allocators")
    parser.add_argument("--alloc", default=",".join(ALLOCATORS), help="comma separated allocators")
    parser.add_argument("--bench", default=",".join(BENCHMARKS), help="comma separated benchmarks")
    parser.add_argument("--clang", default=shutil.which("clang-cl") or r"C:\Program Files\LLVM\bin\clang-cl.exe")
    args = parser.parse_args()
    workdir = os.path.abspath(args.workdir)
    allocs = [a for a in args.alloc.split(",") if a]
    benches = [b for b in args.bench.split(",") if b]
    os.makedirs(workdir, exist_ok=True)
    if args.setup:
        setup_bench(workdir)
        setup_allocators(workdir, [a for a in allocs if a != "sys"])
    build(workdir, allocs, benches, args.clang)


if __name__ == "__main__":
    main()
