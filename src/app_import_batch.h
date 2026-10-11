// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Importing a folder without the window, as Import's Analyze and Run would: read by the index's scan, planned
// by df_import_analysis and copied by df_import_copy, with Import's settings where the call gives none. Copies only
// what no import has taken before, by the history the window's Import keeps as well, and nothing where the window
// would ask. Reported as lines a person reads and as a report a tool returns. docs/product.md#guided-operations owns the
// rules; the import_files tool (app_mcp_tools.c) is how it is asked for.

#ifndef DF_APP_IMPORT_BATCH_H
#define DF_APP_IMPORT_BATCH_H

#include "app_util.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_state;

typedef struct df_import_batch_options
{
	/* Import's settings, as its view would plan with them now (df_make_import_options). */
	df_import_options import;
	/* The folder imported from, with its subfolders. */
	dd_string source;
	/* Each of these replaces Import's own where it is given. */
	dd_string destination;
	dd_string structure;
	bool has_move;
	bool move;
	bool has_collision;
	df_collision_policy collision;
	/* The database the import history is kept in, which the window's Import reads and adds to as well. */
	dd_string history;
} df_import_batch_options;

typedef struct df_import_batch_folder_count
{
	dd_string folder; /* interned */
	size_t count;
} df_import_batch_folder_count;

typedef struct df_import_batch_failure
{
	dd_string path;   /* interned */
	dd_string reason; /* interned */
} df_import_batch_failure;

typedef struct df_import_batch_report
{
	/* The import as it was made: what the call gave, and Import's settings for the rest. */
	dd_string source;      /* interned */
	dd_string destination; /* interned */
	dd_string structure;   /* interned */
	bool move;
	df_collision_policy collision;

	/* The files the source holds, and what became of them. */
	size_t found;
	size_t imported;
	/* Left alone: taken by an earlier import, with a file of their name at the destination already, or neither photo,
	   video nor audio where Import skips those. */
	size_t previously_imported;
	size_t exists;
	size_t not_media;
	/* Imported, but without the created date asked for, which the file system refused. */
	size_t dates_not_set;
	/* Each folder imported into, and how many files arrived in it. */
	df_array folders; /* df_import_batch_folder_count */

	/* Each file that was to be imported and was not, and each folder whose files could not be listed - by its path, a
	   folder's name left empty - and why. */
	df_array failures; /* df_import_batch_failure */
	/* Why nothing was imported: no source or destination, a source whose files could not be listed, a history that
	   could not be read, or what the window would have asked about first. */
	char failure[DF_MESSAGE_CAP];
	/* Why the copying stopped before the end, where it did: a folder that could not be made, or a cancel. */
	char stopped[DF_MESSAGE_CAP];
	/* Why what was imported could not be added to the history, so that the next import would take it again. */
	char history_error[DF_MESSAGE_CAP];
	/* Where each imported file now is, and what a move took from where: the window's recent changes. */
	df_array created; /* dd_string (interned) */
	df_array moved;   /* df_import_path_move */
	/* Everything that was to be imported was, and is recorded as imported. */
	bool succeeded;
} df_import_batch_report;

/* Initializes an empty report. Writes r. Any thread. */
void df_import_batch_report_init(df_import_batch_report* r);

/* Frees all arrays owned by r. Writes r. Any thread. */
void df_import_batch_report_free(df_import_batch_report* r);

typedef void df_import_batch_print_fn(void* ctx, dd_string line);
typedef void df_import_batch_progress_fn(void* ctx, double fraction);

/* Runs a headless folder import. Reports each line to print as it goes, and how far the copying has got to progress,
   from 0 to 1. Stops at cancel, copying no more. Caller initializes *out with df_import_batch_report_init and frees
   with df_import_batch_report_free. Worker or UI thread. */
dd_status df_run_import_batch(struct df_index_state* index, const df_import_batch_options* options,
                              df_import_batch_print_fn* print, void* print_ctx, const df_cancel* cancel,
                              uint32_t cancel_gen, df_import_batch_progress_fn* progress, void* progress_ctx,
                              df_import_batch_report* out);

/* The report in words: what was imported and where to, what was left alone and why, and each failure.
   Writes into out and returns a view of it. Any thread. */
dd_string df_describe_import_batch(const df_import_batch_report* report, dd_slice_u8 out);

/* The report as a JSON object, for a tool's structured result. Writes into out and sets *out_json. Any thread. */
dd_status df_format_import_batch_report(const df_import_batch_report* report, dd_slice_u8 out, dd_string* out_json);

/* A collision policy as a tool names it - skip, auto_rename, replace or block_run - and the policy a name names.
   Any thread. */
dd_string df_collision_policy_name(df_collision_policy policy);
bool df_collision_policy_named(dd_string name, df_collision_policy* out);

#ifdef __cplusplus
}
#endif

#endif
