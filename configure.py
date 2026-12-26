#!/usr/bin/env python3

"""Ninja build configurator for rpmalloc library"""

import sys
import os

sys.path.insert(0, os.path.join('build', 'ninja'))

import generator

generator = generator.Generator(project = 'rpmalloc', variables = [('bundleidentifier', 'com.maniccoder.rpmalloc.$(binname)')])

rpmalloc_lib = generator.lib(module = 'rpmalloc', libname = 'rpmalloc', sources = ['rpmalloc.c'])
rpmalloc_test_lib = generator.lib(module = 'rpmalloc', libname = 'rpmalloc-test', sources = ['rpmalloc.c'], variables = {'defines': ['ENABLE_OVERRIDE=1', 'ENABLE_ASSERTS=1', 'ENABLE_STATISTICS=1', 'RPMALLOC_FIRST_CLASS_HEAPS=1', 'RPMALLOC_TEST_YIELD_POINTS=7']})
# Library variant without the standard library override, used by the no-override test binary which
# exercises unmap_on_finalize (a no-op under the override, see rpmalloc.h).
rpmalloc_test_nooverride_lib = generator.lib(module = 'rpmalloc', libname = 'rpmalloc-test-nooverride', sources = ['rpmalloc.c'], variables = {'defines': ['ENABLE_OVERRIDE=0', 'ENABLE_ASSERTS=1', 'ENABLE_STATISTICS=1', 'RPMALLOC_FIRST_CLASS_HEAPS=1', 'RPMALLOC_TEST_YIELD_POINTS=7']})
# Library variant without leak detection for the finalize test, which finalizes with blocks still allocated, where the
# leak detection of the no-override variant asserts.
rpmalloc_test_finalize_lib = generator.lib(module = 'rpmalloc', libname = 'rpmalloc-test-finalize', sources = ['rpmalloc.c'], variables = {'defines': ['ENABLE_OVERRIDE=0', 'ENABLE_ASSERTS=1', 'ENABLE_STATISTICS=1', 'ENABLE_LEAK_DETECTION=0', 'RPMALLOC_FIRST_CLASS_HEAPS=1']})

if not generator.target.is_android() and not generator.target.is_ios():
	rpmalloc_so = generator.sharedlib(module = 'rpmalloc', libname = 'rpmalloc', sources = ['rpmalloc.c'], variables = {'defines': ['ENABLE_DYNAMIC_LINK=1']})

	generator.bin(module = 'test', sources = ['thread.c', 'main.c', 'main-override.cc'], binname = 'rpmalloc-test', implicit_deps = [rpmalloc_test_lib], libs = ['rpmalloc-test'], includepaths = ['rpmalloc', 'test'], variables = {'defines': ['ENABLE_ASSERTS=1', 'ENABLE_STATISTICS=1', 'RPMALLOC_FIRST_CLASS_HEAPS=1', 'RPMALLOC_TEST_OVERRIDE=1', 'RPMALLOC_TEST_YIELD_POINTS=7']})

	# No-override test binary: runs the unmap_on_finalize tests (test_finalize_unmap, test_heap_packing)
	# against a library built without the override, where unmap_on_finalize is actually honored. It does
	# not link main-override.cc and leaves RPMALLOC_TEST_OVERRIDE at its default 0 so the override tests
	# are skipped and the unmap tests run.
	generator.bin(module = 'test', sources = ['thread.c', 'main.c'], binname = 'rpmalloc-test-nooverride', implicit_deps = [rpmalloc_test_nooverride_lib], libs = ['rpmalloc-test-nooverride'], includepaths = ['rpmalloc', 'test'], variables = {'defines': ['ENABLE_ASSERTS=1', 'ENABLE_STATISTICS=1', 'RPMALLOC_FIRST_CLASS_HEAPS=1', 'RPMALLOC_TEST_YIELD_POINTS=7']})

	# Finalize test: unmap_on_finalize unmaps the huge blocks still allocated
	generator.bin(module = 'test', sources = ['thread.c', 'finalize.c'], binname = 'rpmalloc-test-finalize', implicit_deps = [rpmalloc_test_finalize_lib], libs = ['rpmalloc-test-finalize'], includepaths = ['rpmalloc', 'test'], variables = {'defines': ['RPMALLOC_FIRST_CLASS_HEAPS=1']})

	# Thread exit key order test, the test binary loads the library built next to it
	rpmalloc_test_keyorder_module = generator.sharedlib(module = 'test', libname = 'rpmalloc-test-keyorder-module', sources = ['keyorder-module.c'], includepaths = ['rpmalloc'])
	generator.bin(module = 'test', sources = ['thread.c', 'keyorder.c'], binname = 'rpmalloc-test-keyorder', implicit_deps = [rpmalloc_test_keyorder_module], includepaths = ['test'])

	# Long-running multithreaded stress harness. Built here so it keeps compiling, but it is meant
	# to be run manually (ideally under a sanitizer), not as part of CI - see test/stress.c.
	generator.bin(module = 'test', sources = ['thread.c', 'stress.c'], binname = 'rpmalloc-stress', implicit_deps = [rpmalloc_test_nooverride_lib], libs = ['rpmalloc-test-nooverride'], includepaths = ['rpmalloc', 'test'], variables = {'defines': ['ENABLE_ASSERTS=1', 'ENABLE_STATISTICS=1', 'RPMALLOC_FIRST_CLASS_HEAPS=1']})

	# First call test, the test binary makes valloc, pvalloc and malloc_good_size the first call of a process
	generator.bin(module = 'test', sources = ['valloc.c'], binname = 'rpmalloc-test-valloc', implicit_deps = [rpmalloc_test_lib], libs = ['rpmalloc-test'], includepaths = ['rpmalloc', 'test'])

	# CreateThread test, the first allocation of a thread the C runtime has no data for
	if generator.target.is_windows():
		generator.bin(module = 'test', sources = ['createthread.c'], binname = 'rpmalloc-test-createthread', implicit_deps = [rpmalloc_test_lib], libs = ['rpmalloc-test'], includepaths = ['rpmalloc'])

	# Module unload test, the test binary loads the library built next to it
	rpmalloc_test_unload_module = generator.sharedlib(module = 'test', libname = 'rpmalloc-test-unload-module', sources = ['unload-module.c'], includepaths = ['rpmalloc'])
	generator.bin(module = 'test', sources = ['thread.c', 'unload.c'], binname = 'rpmalloc-test-unload', implicit_deps = [rpmalloc_test_unload_module], includepaths = ['test'])
