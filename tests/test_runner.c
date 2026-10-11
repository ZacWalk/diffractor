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
		"Should compare versions",
		"Should paste a bitmap without overwriting",
		"Should scroll the sidebar as one pane",
		"Should run a Commodore disk from its listing",
		"Should open the Commodore files in an archive",
		"Should find the Commodore file an archive holds",
		"Should fail an import without the window over a folder it cannot list",
		"Should decode PSDs as load_psd did",
		"Should time visualizer independently of refresh rate",
		"Should time visualizer to MP3 playback",
		"Should tone map HDR video for an SDR display",
		"Should play streams the hardware path cannot decode",
		"Should prepare decoded pictures for upload",
		"Should reuse a prepared picture once it is let go",
		"Should key video uploads by destination texture",
		"Should fit visualizer and keep quiet sounds low",
		"Should select sync actions",
		"Should revalidate sync rows",
		"Should revalidate sync deletes",
		"Should preserve a sidecar edited during import rollback",
		"Should record a completed import move after sidecar cleanup fails",
		"Should detect duplicate import destinations",
		"Should reject missing sync folder",
		"Should reject overlapping sync folders",
		"Should limit only converted images over the limit",
		"Should convert a JPEG at the quality asked",
		"Should not plan a convert output over a source",
		"Should keep a convert source through a folder alias",
		"Should plan no convert output without a folder",
		"Should fetch the installer for the Windows it runs on",
		"Should not load a movie project when an allocation is refused",
		"Should round trip a movie project",
		"Should read a movie project written by hand",
		"Should report movie project lines it cannot read",
		"Should type a movie duration",
		"Should refuse a movie output that names a clip",
		"Should not treat a movie probe result as an edit during save",
		"Should step Movie clips from the playhead while playing",
		"Should select and move movie clips",
		"Should add several movie clips as one edit",
		"Should undo back to an unmodified movie timeline",
		"Should merge one movie gesture into one undo step",
		"Should offer only native Movie project dialogs",
		"Should cancel a Movie after its last frame",
		"Should refuse a Movie output claimed during render",
		"Should cancel a Movie render whose result never came back",
		"Should say a Movie render that never started",
		"Should render Movie transparency",
		"Should render a Movie clip's sound file",
		"Should render each Movie item as a Short",
		"Should show the Movie frame at a trim handle",
		"Should let either Movie trim handle be taken",
		"Should seek a Movie preview back to where it was",
		"Should reject stale Movie cache completions before state changes",
		"Should turn Movie frames upright",
		"Should apply a Movie probe to the clip it measured",
		"Should time movie crossfades",
		"Should trim movie clips",
		"Should compose a movie frame",
		"Should keep a database stats snapshot after the index changes",
		"Should retry a changed photo after a failed scan",
		"Should keep artwork without properties after cleanup",
		"Should send a crash report once and remove it",
		"Should not use a search index for a recreated folder",
		"Should release folders when collection is refused",
		"Should scan all folders when search index setup is refused",
		"Should read switches from a long command line",
		"Should leave other test fixture folders alone",
		"Should parse command line",
		"Should round trip numeric GPS properties",
		"Should update location Gherkin.CR2",
		"Should finish a partial nearby placement before offering Undo",
		"Should place items from a nearby photo and undo it IMG_9340.JPG",
		"Should place items from a nearby photo and undo it engine.png",
		"Should place items from a nearby photo and undo it gizmo.mp4",
		"Should place items from a nearby photo and undo it Gherkin.CR2",
		"Should keep placement on the crosshair after capture loss",
		"Should place only offered photos and step after success",
		"Should refuse an incomplete explore calendar",
		"Should count explore parts as their searches list",
		"Should count explore calendar dates as their searches list",
		"Should fold the older years on the explore timeline",
		"Should show an explore model only once laid out",
		"Should build explore again after a build is lost",
		"Should show an item in explore",
		"Should fold the older years on explore's timeline",
		"Should show a person's years in explore",
		"Should end explore trip labels in an ellipsis",
		"Should map explore's timeline on its rail",
		"Should open the days and dates of explore's calendar",
		"Should preview only the current sidebar rating",
		"Should follow sidebar search in the address bar",
		"Should cluster explore places by scale",
		"Should scan archive",
		"Should keep archive entries after warnings",
		"Should convert archive Unix timestamps",
		"Should lay out the explore timeline",
		"Should keep explore where it was left",
		"Should point explore at what its timeline draws",
		"Should show Explore timeline bubbles before turning the globe",
		"Should keep every mark of a version 4 face database and let it mark not faces",
		"Should roll back incomplete face data deletion and allow retry",
		"Should refuse changes to a read-only face book",
		"Should keep the face book in its own database",
		"Should list hidden faces and not faces apart, and mark not faces with N",
		"Should reject hide and reassign an unmatched file metadata face region",
		"Should list each person a picture names, each shown by their face region",
		"Should keep face scanning paused when narrowing the scan",
		"Should recover a refused face scan",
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
		"Should cancel web requests when the pool stops",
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
		"Should hold thumbnail scans until the database answers",
		"Should deliver thumbnail after mailbox refusal",
		"Should decode past late frames while the presenter is busy",
		"Should validate frame view definitions on first show",
		"Should reach every month block in the calendar chart",
		"Should retest calendar hover after refresh and pan",
		"Should fit the Fullscreen monitor stack to the window",
		"Should fit the SID monitor to its space",
		"Should present pictures alone and the rest as a stack",
		"Should route monitor controls in Items and Fullscreen",
		"Should keep tracker channel headers in view",
		"Should fit the Items monitors and separate the playback times",
		"Should not scrub a replacement Fullscreen selection",
		"Should keep single video Fullscreen when controls fade",
		"Should draw published C64 frames in Items and Fullscreen",
		"Should draw the just selected photo when E opens Edit",
		"Should compare two photos while the gap is held",
		"Should open the selected search result's folder from its properties",
		"Should centre collection loading notices in both themes",
		"Should clear filters above results and in an empty pane",
		"Should compare an edit with the original by its handle",
		"Should keep the shape of a crop dragged past the photo",
		"Should show the original the way up the edit is",
		"Should say why Edit has no photo to show",
		"Should keep an adjustment as it is typed until it is committed",
		"Should move a tone slider by its histogram handle",
		"Should trim at the Edit playhead",
		"Should fit Photo Edit controls beside the filmstrip",
		"Should save a photo turned in Edit over itself",
		"Should close Photo Edit only after its current save",
		"Should close Photo Edit only after a confirmed copy",
		"Should repair a copy of a damaged file",
		"Should show only file icons in Details",
		"Should stack a title above the file name in Details",
		"Should sort and size a detail group from its headings",
		"Should hide a details column from its headings",
		"Should run a task on Enter",
		"Should report a task as it goes",
		"Should list artists, albums, genres and shows when asked",
		"Should resize bound thumbnails from the status bar",
		"Should apply display commands to current groups",
		"Should refresh the search and its favorite row",
		"Should apply the Faces status controls",
		"Should warn only about unambiguous grading replacements",
		"Should name or hide a whole unknown group from its heading",
		"Should list Unknown faces like one marked not a face apart as probably not faces",
		"Should review, name and undo selected faces without naming neighbours",
		"Should select an installed language from the menu",
		"Should color gallery names by kind",
		"Should show commands in the Items context menu",
		"Should sort and resize each Details group independently",
		"Should choose Sidecars from Details headings",
		"Should offer Copy title separately from Copy link address",
		"Should show the current date group and thumbnail on the minimap",
		"Should rename one item inline and open the pattern for several",
		"Should keep the original extension on inline rename",
		"Should unwind one layer at a time on Escape",
		"Should move through Items by the common keys",
		"Should answer Escape as a dialog's Cancel",
		"Should not close the view behind a dialog",
		"Should dismiss drawn dialogs from an inset Close",
		"Should close choosers at top right",
		"Should step and filter Open With from its edit",
		"Should open the selection with the first application listed",
		"Should close the folder picker on Escape",
		"Should filter keyboard shortcuts across categories",
		"Should show app information over the logo",
		"Should place About links below the logo",
		"Should cancel an update check or a diagnostics report",
		"Should show the add or remove tags editor below its label",
		"Should open favorite tags in a wrapping editor with a blinking caret",
		"Should show and apply each multiline metadata field independently",
		"Issue #275: Should open Edit metadata with what the selection holds",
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
