// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Checking and rendering Movie projects without the window: what a render would find in each .dfv, reported
// as lines a person reads and as a report a tool returns, and the render itself. docs/movie.md owns the rules; the
// movie_check and movie_render tools (app_mcp_tools.c) are how it is asked for.

#ifndef DF_APP_MOVIE_BATCH_H
#define DF_APP_MOVIE_BATCH_H

#include "df_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_movie_batch_mode
{
	DF_MOVIE_BATCH_CHECK = 0,
	DF_MOVIE_BATCH_RENDER = 1,
} df_movie_batch_mode;

typedef struct df_movie_batch_options
{
	/* A .dfv project, or a folder holding them. */
	dd_string projects;
	/* Where rendered movies go. Empty puts each beside the project it came from. */
	dd_string output;
	df_movie_batch_mode mode;
	bool overwrite;
	/* Leaves out clips whose source cannot be used instead of refusing the project. */
	bool skip_missing;
} df_movie_batch_options;

typedef struct df_movie_line_problem
{
	int32_t line;
	dd_string reason; /* owned by df_movie_batch_report.arena */
} df_movie_line_problem;

/* What one project came to. Strings live in the owning df_movie_batch_report's arena or are interned. */
typedef struct df_movie_project_report
{
	dd_string project;
	/* "ready", "rendered", "skipped" or "failed". */
	dd_string outcome;
	/* Why it was skipped or failed, or why it is not ready (df_array of dd_string). */
	df_array reasons;
	/* df_array of df_movie_line_problem. */
	df_array unreadable_lines;
	size_t videos;
	size_t photos;
	size_t audio;
	size_t text_screens;
	size_t captions;
	size_t stabilize;
	/* A YouTube Short: upright, and three minutes at most. */
	bool youtube_short;
	double seconds;
	ld_size size;
	int32_t frame_rate;
	/* df_array of dd_string. */
	df_array missing;
	df_array unreadable;
	df_array sounds_missing;
	df_array sounds_unreadable;
	/* Clips that play nothing, and sound files their clips cut short, as the report words them (df_array of dd_string). */
	df_array warnings;
	/* The movie written, or the one a render would write. */
	dd_string movie;
} df_movie_project_report;

typedef struct df_movie_batch_report
{
	df_array projects; /* df_movie_project_report */
	/* Every project ended ready to render, or rendered; a movie skipped because it is already there aside. */
	bool succeeded;
	/* Why no project was attempted. */
	dd_string failure;
	dd_arena arena; /* owns strings and report text */
} df_movie_batch_report;

void df_movie_batch_report_init(df_movie_batch_report* self);
void df_movie_batch_report_free(df_movie_batch_report* self);

typedef void df_movie_batch_print_fn(void* ctx, dd_string line);
typedef void df_movie_batch_progress_fn(void* ctx, double fraction);

/* Reports each line to print as it goes, and how far a render has got to progress, from 0 to 1 across every project.
   A render stops at cancel, leaving nothing behind. Writes *out (initialized by this call; caller frees with
   df_movie_batch_report_free). Runs on the calling thread. */
dd_status df_run_movie_batch(const df_movie_batch_options* options, df_movie_batch_print_fn* print, void* print_ctx,
                             const df_cancel* cancel, uint32_t cancel_gen, df_movie_batch_progress_fn* progress,
                             void* progress_ctx, df_movie_batch_report* out);

/* The report as a JSON object, for a tool's structured result, written into arena and returned as *out. */
dd_status df_format_movie_batch_report(const df_movie_batch_report* report, dd_arena* arena, dd_string* out);

/* Test seams: exercise the per-project worker without process initialization. */
bool df_movie_batch_test_project_is_skipped(dd_string project, const df_movie_batch_options* options);
bool df_movie_batch_test_project_is_ready(dd_string project, bool skip_missing);

#ifdef __cplusplus
}
#endif

#endif
