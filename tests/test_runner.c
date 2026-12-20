// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Console test runner over dd_test.h suites, installing each test's tally via df_alloc_use
// and running in DF_ASYNC_DEFERRED mode.

#include "test_runner.h"

#include "app_command_line.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/wildcard.h"
#include "model_items.h"
#include "test_fixtures.h"

#include <stdio.h>
#include <stdlib.h>

static void tally_lock(void* ctx)
{
	sys_mutex_lock_exclusive((sys_mutex*)ctx);
}

static void tally_unlock(void* ctx)
{
	sys_mutex_unlock_exclusive((sys_mutex*)ctx);
}

static void write_console(dd_string s)
{
	(void)sys_console_write_text(SYS_STREAM_OUT, s, NULL);
}

static bool case_matches_args(dd_view_string args, const char* full, const char* name)
{
	if (args.len == 0)
	{
		return true;
	}
	bool any_pattern = false;
	for (size_t i = 0; i < args.len; ++i)
	{
		const dd_string a = args.p[i];
		if (a.len == 0)
		{
			continue;
		}
		any_pattern = true;
		char pat[512];
		df_text_copy(dd_slice_of((uint8_t*)pat, sizeof pat), a);
		if (dd_test_matches(pat, full) || dd_test_matches(pat, name))
		{
			return true;
		}
	}
	return !any_pattern;
}

typedef struct df_selected_case
{
	const dd_test_suite* suite;
	const dd_test_case* tc;
} df_selected_case;

int df_test_run_isolated(dd_string name)
{
	/* These cases work without the platform and use only synthetic input or private fixtures. */
	static const char* const allowed[] = {
		"Should not load a movie project when an allocation is refused",
		"Should round trip a movie project",
		"Should read a movie project written by hand",
		"Should report movie project lines it cannot read",
		"Should keep a database stats snapshot after the index changes",
		"Should not use a search index for a recreated folder",
		"Should release folders when collection is refused",
		"Should scan all folders when search index setup is refused",
		"Should read switches from a long command line",
		"Should leave other test fixture folders alone",
		"Should parse command line",
		"Should round trip numeric GPS properties",
		"Should refuse an incomplete explore calendar",
		"Should keep every mark of a version 4 face database and let it mark not faces",
		"Should limit subtitle offers from a long sidecar list",
		"Should choose subtitles by language and mode",
		"Should finish only the current run after a refused list post",
		"Should finish a run whose completion post was refused",
		"Should release command status after its mailbox is removed",
		"Should refuse file operations on a long sidecar list",
		"Should rollback rename when sidecar fails",
		"Should rename file case",
		"Should rename subtitles with their language",
		"Should find a day and month in every year with On this day",
		"Should save only what the options view edits",
		"Should discard async selection strip after clear",
		"Should discard pending work when the pool stops",
		"Should release an owned block whose task will not run",
		"Should run database tasks only between its hooks",
		"Should download only the map tiles still shown",
		"Should download the most wanted map tile first",
		"Should not ask again at once for a map tile that failed",
		"Should not strand tiles when the download worker is refused",
		"Should retry a texture load after its delivery is refused",
		"Should retry a texture decode after its delivery is refused",
		"Should ignore refused deliveries from replaced texture work",
		"Should turn a raw preview as its raw data",
		"Should release a thumbnail replaced by EXIF",
		"Should validate frame view definitions on first show",
		"Should fit the Fullscreen monitor stack to the window",
		"Should route monitor controls in Items and Fullscreen",
		"Should fit the Items monitors and separate the playback times",
		"Should not scrub a replacement Fullscreen selection",
		"Should keep single video Fullscreen when controls fade",
		"Should draw published C64 frames in Items and Fullscreen",
		"Should draw the just selected photo when E opens Edit",
		"Should compare two photos while the gap is held",
		"Should open the selected search result's folder from its properties",
		"Should show collection loading notices on an inset panel in both themes",
		"Should compare an edit with the original by its handle",
		"Should fit Photo Edit controls beside the filmstrip",
		"Should save a photo turned in Edit over itself",
		"Should close Photo Edit only after its current save",
		"Should close Photo Edit only after a confirmed copy",
		"Should show a file icon until Details can paint its thumbnail",
		"Should show commands in the Items context menu",
		"Should sort and resize each Details group independently",
		"Should show the current date group and thumbnail on the minimap",
		"Should rename one item inline and open the pattern for several",
		"Should keep the original extension on inline rename",
		"Should unwind one layer at a time on Escape",
		"Should answer Escape as a dialog's Cancel",
		"Should not close the view behind a dialog",
		"Should dismiss drawn dialogs from an inset Close",
		"Should title the keyboard reference columns and show static category icons",
		"Should place the About logo beside the title and align headings",
		"Should show the add or remove tags editor below its label",
		"Should open favorite tags in a wrapping editor with a blinking caret",
		"Should show and apply each multiline metadata field independently",
		"Should keep window and view close separate in the chrome",
		"Should show one Close action in each history view toolbar",
		"Should keep a short status bar's last command",
		"Should fit Options sections and keep folder choices independent",
	};
	for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; ++i)
	{
		if (df_text_ieq(name, df_cs(allowed[i])))
		{
			return df_test_run((dd_view_string){&name, 1});
		}
	}
	(void)sys_console_write_text(SYS_STREAM_ERR,
	                             df_cs("Use -test-isolated:<exact audited test name> as the only argument.\n"), NULL);
	return 2;
}

int df_test_run(dd_view_string args)
{
	const df_command_line* cl = df_command_line_get();
	if (cl->test_temp_folder[0] != '\0')
	{
		df_test_temps_use_base(df_cs(cl->test_temp_folder));
	}

	df_load_file_types();

	static const dd_test_suite* const portable_suites[] = {
		&df_test_util_suite,    &df_test_text_suite,     &df_test_render_suite,     &df_test_files_suite,
		&df_test_files_2_suite, &df_test_metadata_suite, &df_test_media_edit_suite, &df_test_faces_suite,
		&df_test_faces_2_suite, &df_test_av_suite,       &df_test_av_2_suite,       &df_test_index_suite,
		&df_test_index_2_suite, &df_test_search_suite,   &df_test_locations_suite,  &df_test_movie_suite,
		&df_test_view_suite,    &df_test_view_2_suite,   &df_test_view_3_suite,     &df_test_app_suite,
		&df_test_app_2_suite,   &df_test_app_3_suite,
	};

	const df_test_suite_list platform_suites = df_test_platform_suites();
	const size_t portable_count = sizeof portable_suites / sizeof portable_suites[0];
	const size_t total_suites = portable_count + platform_suites.len;

	df_array suites_arr;
	df_array_init(&suites_arr, sizeof(const dd_test_suite*));
	(void)df_array_reserve(&suites_arr, total_suites);
	for (size_t i = 0; i < portable_count; ++i)
	{
		const dd_test_suite** slot = (const dd_test_suite**)df_array_push(&suites_arr);
		if (slot != NULL)
		{
			*slot = portable_suites[i];
		}
	}
	for (size_t i = 0; i < platform_suites.len; ++i)
	{
		const dd_test_suite** slot = (const dd_test_suite**)df_array_push(&suites_arr);
		if (slot != NULL)
		{
			*slot = platform_suites.p[i];
		}
	}

	df_array selected;
	df_array_init(&selected, sizeof(df_selected_case));

	const dd_test_suite* const* suites = (const dd_test_suite* const*)suites_arr.p;
	for (size_t s = 0; s < suites_arr.count; ++s)
	{
		const dd_test_suite* suite = suites[s];
		for (size_t c = 0; c < suite->count; ++c)
		{
			char full[512];
			(void)snprintf(full, sizeof full, "%s.%s", suite->name, suite->cases[c].name);
			if (case_matches_args(args, full, suite->cases[c].name))
			{
				df_selected_case* sc = (df_selected_case*)df_array_push(&selected);
				if (sc != NULL)
				{
					sc->suite = suite;
					sc->tc = &suite->cases[c];
				}
			}
		}
	}

	if (selected.count == 0)
	{
		char msg[512];
		const dd_string pat = args.len > 0 ? args.p[0] : df_cs("*");
		const int n = snprintf(msg, sizeof msg, "  FAIL  no test matched the filter '%.*s'\n", (int)pat.len,
		                       pat.p != NULL ? (const char*)pat.p : "");
		if (n > 0)
		{
			write_console(dd_string_make((const uint8_t*)msg, (size_t)n));
		}
		df_array_free(&selected);
		df_array_free(&suites_arr);
		return 1;
	}

	/* Check for duplicate test names (case-insensitive). */
	int32_t structural_failures = 0;
	df_hash seen;
	df_hash_init(&seen);
	for (size_t i = 0; i < selected.count; ++i)
	{
		const df_selected_case* sc = (const df_selected_case*)df_array_at(&selected, i);
		const uint64_t k = df_hash_string_nocase(df_cs(sc->tc->name));
		uint64_t count = 0;
		(void)df_hash_get(&seen, k, &count);
		count += 1;
		(void)df_hash_put(&seen, k, count);
		if (count == 2)
		{
			char msg[512];
			const int n = snprintf(msg, sizeof msg, "  FAIL  duplicate test name '%s'\n", sc->tc->name);
			if (n > 0)
			{
				write_console(dd_string_make((const uint8_t*)msg, (size_t)n));
			}
			structural_failures += 1;
		}
	}
	df_hash_free(&seen);

	{
		char hdr[128];
		const int n = snprintf(hdr, sizeof hdr, "Running %zu tests...\n\n", selected.count);
		if (n > 0)
		{
			write_console(dd_string_make((const uint8_t*)hdr, (size_t)n));
		}
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	uint64_t passed = 0;
	uint64_t failed = 0;
	uint64_t skipped = 0;

	for (size_t i = 0; i < selected.count; ++i)
	{
		const df_selected_case* sc = (const df_selected_case*)df_array_at(&selected, i);
		dd_test t;
		memset(&t, 0, sizeof t);
		t.suite = sc->suite->name;
		t.name = sc->tc->name;
		dd_tally_init(&t.tally);
		sys_mutex tally_mutex = {0};
		t.tally.lock = tally_lock;
		t.tally.unlock = tally_unlock;
		t.tally.lock_ctx = &tally_mutex;
		t.alloc = &t.tally.alloc;
		const bool trace_leaks = getenv("DF_TEST_LEAKS") != NULL;
		if (trace_leaks)
		{
			t.alloc = df_test_leaks_begin(&t.tally.alloc);
		}

		df_alloc_use(t.alloc);
		{
			/* Named first, so the last line of a run a crash ends, and its report, name the case. */
			char full[512];
			char run_line[600];
			(void)snprintf(full, sizeof full, "%s.%s", t.suite, t.name);
			const int rn = snprintf(run_line, sizeof run_line, "  RUN   %s\n", t.name);
			if (rn > 0)
			{
				const size_t len = (size_t)rn < sizeof run_line ? (size_t)rn : sizeof run_line - 1;
				write_console(dd_string_make((const uint8_t*)run_line, len));
			}
			dd_test_crash_case(full);
		}
		const uint64_t t0 = df_now_ms();
		sc->tc->run(&t);
		/* What a test lent died with its frame: no later completion may reach it. */
		df_items_set_live_for_test(NULL, 0);
		df_items_set_live_set_for_test(NULL);
		const uint64_t elapsed_ms = df_now_ms() - t0;
		df_alloc_use(NULL);

		dd_test_release_fixtures(&t);

		if (t.failures == 0)
		{
			char what[256];
			if (t.tally.live_count != 0)
			{
				(void)snprintf(what, sizeof what, "leaked %" PRIu64 " bytes in %" PRIu64 " allocations",
				               t.tally.live_bytes, t.tally.live_count);
				dd_test_failed_at(&t, __FILE__, __LINE__, what);
			}
			else if (t.tally.bad_frees != 0)
			{
				(void)snprintf(what, sizeof what, "%" PRIu64 " frees of memory the tally did not give",
				               t.tally.bad_frees);
				dd_test_failed_at(&t, __FILE__, __LINE__, what);
			}
			else if (t.checks == 0 && !t.skipped)
			{
				dd_test_failed_at(&t, __FILE__, __LINE__, "No assertions were made");
			}
		}
		if (trace_leaks)
		{
			df_test_leaks_end();
		}

		char line[1600];
		int n = 0;
		if (t.failures != 0)
		{
			failed += 1;
			n = snprintf(line, sizeof line, "  FAIL  %s (%" PRIu64 "ms)\n        %s\n", t.name, elapsed_ms, t.message);
		}
		else if (t.skipped)
		{
			skipped += 1;
			n = snprintf(line, sizeof line, "  SKIP  %s (%" PRIu64 "ms)\n        %s\n", t.name, elapsed_ms, t.message);
		}
		else
		{
			passed += 1;
			n = snprintf(line, sizeof line, "  PASS  %s (%" PRIu64 "ms)\n", t.name, elapsed_ms);
		}
		if (n > 0)
		{
			const size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
			write_console(dd_string_make((const uint8_t*)line, len));
		}

		df_async_set_mode(DF_ASYNC_DEFERRED);
		(void)df_async_drain(1024);
		dd_test_crash_case(NULL);
	}

	df_async_set_mode(prev_mode);

	df_test_shared_context_shutdown();
	df_test_locations_shutdown();

	const size_t cleanup_failures = df_test_temps_delete_all();

	{
		char summary[256];
		const uint64_t total_out = passed + failed + (uint64_t)cleanup_failures;
		const int n = snprintf(summary, sizeof summary,
		                       "\n========================================\n"
		                       "Results: %" PRIu64 " passed, %" PRIu64 " failed, %" PRIu64 " total (%" PRIu64
		                       " skipped)\n"
		                       "========================================\n",
		                       passed, failed + (uint64_t)cleanup_failures, total_out, skipped);
		if (n > 0)
		{
			write_console(dd_string_make((const uint8_t*)summary, (size_t)n));
		}
	}

	df_array_free(&selected);
	df_array_free(&suites_arr);

	return (failed > 0 || cleanup_failures > 0 || structural_failures > 0) ? 1 : 0;
}

int df_test_run_filter(dd_string filter)
{
	if (filter.len == 0)
	{
		dd_view_string empty = {NULL, 0};
		return df_test_run(empty);
	}
	dd_view_string args = {&filter, 1};
	return df_test_run(args);
}
