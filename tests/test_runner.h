// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Embedded test suite declarations and command-line test runner.

#ifndef DF_TEST_RUNNER_H
#define DF_TEST_RUNNER_H

#include "test.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* One suite per subject file (docs/testing.md). */
extern const dd_test_suite df_test_text_suite;
extern const dd_test_suite df_test_util_suite;
extern const dd_test_suite df_test_view_suite;
extern const dd_test_suite df_test_view_2_suite;
extern const dd_test_suite df_test_view_3_suite;
extern const dd_test_suite df_test_app_suite;
extern const dd_test_suite df_test_app_2_suite;
extern const dd_test_suite df_test_app_3_suite;
extern const dd_test_suite df_test_files_suite;
extern const dd_test_suite df_test_files_2_suite;
extern const dd_test_suite df_test_index_suite;
extern const dd_test_suite df_test_index_2_suite;
extern const dd_test_suite df_test_av_suite;
extern const dd_test_suite df_test_av_2_suite;
extern const dd_test_suite df_test_movie_suite;
extern const dd_test_suite df_test_faces_suite;
extern const dd_test_suite df_test_faces_2_suite;
extern const dd_test_suite df_test_metadata_suite;
extern const dd_test_suite df_test_render_suite;
extern const dd_test_suite df_test_media_edit_suite;
extern const dd_test_suite df_test_search_suite;
extern const dd_test_suite df_test_locations_suite;
extern const dd_test_suite df_test_platform_win_suite;
extern const dd_test_suite df_test_platform_linux_suite;
extern const dd_test_suite df_test_platform_linux_mtp_suite;

typedef struct df_test_suite_list
{
	const dd_test_suite* const* p;
	size_t len;
} df_test_suite_list;

/* Platform-specific suites, defined by test_runner_win.c or test_runner_linux.c. */
df_test_suite_list df_test_platform_suites(void);

/* The return addresses of the calling thread's stack, innermost first, from the caller's caller (test_runner_win.c,
   test_runner_linux.c), each printed with dd_test_crash_print_frame. */
size_t df_test_platform_capture_stack(void** frames, size_t max);

/* With DF_TEST_LEAKS set, a test's allocations go through an allocator in front of its tally that keeps each one's
   stack, and what the test leaked is printed with where it was allocated (test_leaks.c). */
const dd_allocator* df_test_leaks_begin(const dd_allocator* inner);
void df_test_leaks_end(void);

/* Runs the test cases selected by args (name patterns with * and ?, case-insensitive, matching "suite.case" or
   case name; empty runs all). Installs each test's tally via df_alloc_use, runs in DF_ASYNC_DEFERRED mode,
   prints one line per test to stdout via sys_console_write_text, and returns 0 when all selected tests pass
   and temporary fixtures clean up cleanly. */
int df_test_run(dd_view_string args);
int df_test_run_isolated(dd_string name);
int df_test_run_tracker_fixture(dd_string path);

/* Convenience wrapper for a single filter string (such as cl->test_filter). */
int df_test_run_filter(dd_string filter);

#ifdef __cplusplus
}
#endif

#endif
