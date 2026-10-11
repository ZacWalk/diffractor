// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Imports a folder without the window (app_import_batch.h): the index's scan reads it, df_import_analysis
// plans it with Import's settings and the history of what earlier imports took, and df_import_copy does what the plan
// says, as Import's Run does. Where the window would ask before it ran - a file to be replaced - or would not run -
// Block run finding a name taken - nothing is copied, and the report says why. What is imported is added to the
// history. Reports what was imported and where to, what was left alone, and each failure with why. docs/product.md owns
// the rules.

#include "app_import_batch.h"
#include "files.h"
#include "model_db.h"
#include "model_index.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json_write.h"
#include "libdesktop/text/strings.h"

#include <stdio.h>

enum
{
	/* Past a screenful a list stops being feedback, so a longer one is counted rather than listed. */
	DF_IMPORT_BATCH_MAX_LISTED = 25,
	/* A card's worth takes long enough to copy that silence would read as a hang. */
	DF_IMPORT_BATCH_REPORT_INTERVAL = 100
};

static dd_string counted_str(size_t n, const char* one, const char* many, dd_slice_u8 out)
{
	int written = snprintf((char*)out.p, out.len, "%zu %s", n, n == 1 ? one : many);
	if (written < 0)
	{
		if (out.len > 0)
		{
			out.p[0] = 0;
		}
		return (dd_string){out.p, 0};
	}
	return df_text_of((dd_view_u8){out.p, out.len});
}

/* The system's words for a failure can run to several lines, where a report gives each failure one. */
static dd_string one_line_str(dd_string text, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return (dd_string){NULL, 0};
	}
	out.p[0] = 0;

	size_t i = 0;
	bool first = true;

	while (i < text.len)
	{
		while (i < text.len && (text.p[i] == '\r' || text.p[i] == '\n'))
		{
			++i;
		}
		size_t start = i;
		while (i < text.len && text.p[i] != '\r' && text.p[i] != '\n')
		{
			++i;
		}
		dd_string part = txt_str_trim((dd_string){text.p + start, i - start});
		if (part.len == 0)
		{
			continue;
		}
		if (!first)
		{
			(void)df_text_append(out, df_cs(" "));
		}
		(void)df_text_append(out, part);
		first = false;
	}

	return df_text_of((dd_view_u8){out.p, out.len});
}

static bool path_exists_on_disk(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static bool is_valid_full_path(dd_string path)
{
	if (path.len >= 3 && ((path.p[0] >= 'A' && path.p[0] <= 'Z') || (path.p[0] >= 'a' && path.p[0] <= 'z')) &&
	    path.p[1] == ':' && (path.p[2] == '\\' || path.p[2] == '/'))
	{
		return true;
	}
	if (path.len >= 2 && path.p[0] == '\\' && path.p[1] == '\\')
	{
		return true;
	}
	if (path.len >= 1 && path.p[0] == '/')
	{
		return true;
	}
	return false;
}

/* ---- Status sink for headless batch import ------------------------------------------------------------------- */

typedef struct df_batch_status_ctx
{
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_import_batch_print_fn* print;
	void* print_ctx;
	df_import_batch_progress_fn* progress;
	void* progress_ctx;
	size_t total;
	const char* verb;
	size_t done;
	bool failed;
	char stopped[DF_MESSAGE_CAP];
} df_batch_status_ctx;

static void batch_status_start_item(void* ctx, dd_string name)
{
	(void)ctx;
	(void)name;
}

static void batch_status_end_item(void* ctx, dd_string name, df_item_status status)
{
	(void)name;
	df_batch_status_ctx* s = (df_batch_status_ctx*)ctx;
	/* Every row of the plan ends, those it leaves alone as ignored: only those it imports are counted. */
	if (status == DF_ITEM_IGNORE)
	{
		return;
	}
	if (status == DF_ITEM_FAIL)
	{
		s->failed = true;
	}
	++s->done;

	if (s->progress != NULL && s->total > 0)
	{
		s->progress(s->progress_ctx, (double)s->done / (double)s->total);
	}
	if (s->print != NULL && (s->done % DF_IMPORT_BATCH_REPORT_INTERVAL) == 0 && s->done < s->total)
	{
		char line[DF_LINE_CAP];
		snprintf(line, sizeof line, "  %-10s%zu of %zu", s->verb, s->done, s->total);
		s->print(s->print_ctx, df_cs(line));
	}
}

static bool batch_status_has_failures(void* ctx)
{
	const df_batch_status_ctx* s = (const df_batch_status_ctx*)ctx;
	return s->failed;
}

static void batch_status_abort(void* ctx, dd_string message)
{
	df_batch_status_ctx* s = (df_batch_status_ctx*)ctx;
	(void)df_text_copy(dd_slice_of(s->stopped, sizeof s->stopped), message);
}

static void batch_status_complete(void* ctx, dd_string message)
{
	(void)ctx;
	(void)message;
}

static void batch_status_show_errors(void* ctx)
{
	(void)ctx;
}

static void batch_status_message(void* ctx, dd_string message, int64_t pos, int64_t total)
{
	(void)ctx;
	(void)message;
	(void)pos;
	(void)total;
}

static void batch_status_show_message(void* ctx, dd_string message)
{
	(void)ctx;
	(void)message;
}

static bool batch_status_is_canceled(void* ctx)
{
	const df_batch_status_ctx* s = (const df_batch_status_ctx*)ctx;
	return s->cancel != NULL && df_cancelled(s->cancel, s->cancel_gen);
}

static void batch_status_wait_for_complete(void* ctx)
{
	(void)ctx;
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

void df_import_batch_report_init(df_import_batch_report* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->folders, sizeof(df_import_batch_folder_count));
	df_array_init(&r->failures, sizeof(df_import_batch_failure));
	df_array_init(&r->created, sizeof(dd_string));
	df_array_init(&r->moved, sizeof(df_import_path_move));
	r->collision = DF_COLLISION_SKIP;
}

void df_import_batch_report_free(df_import_batch_report* r)
{
	df_array_free(&r->folders);
	df_array_free(&r->failures);
	df_array_free(&r->created);
	df_array_free(&r->moved);
}

dd_string df_collision_policy_name(df_collision_policy policy)
{
	switch (policy)
	{
	case DF_COLLISION_SKIP: return df_cs("skip");
	case DF_COLLISION_AUTO_RENAME: return df_cs("auto_rename");
	case DF_COLLISION_REPLACE: return df_cs("replace");
	case DF_COLLISION_BLOCK_RUN: return df_cs("block_run");
	}
	return df_cs("block_run");
}

bool df_collision_policy_named(dd_string name, df_collision_policy* out)
{
	static const df_collision_policy policies[4] = {
		DF_COLLISION_SKIP,
		DF_COLLISION_AUTO_RENAME,
		DF_COLLISION_REPLACE,
		DF_COLLISION_BLOCK_RUN,
	};

	for (size_t i = 0; i < 4; ++i)
	{
		if (txt_icmp(name, df_collision_policy_name(policies[i])) == 0)
		{
			if (out != NULL)
			{
				*out = policies[i];
			}
			return true;
		}
	}

	return false;
}

dd_string df_describe_import_batch(const df_import_batch_report* report, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return (dd_string){NULL, 0};
	}
	out.p[0] = 0;

	if (report->failure[0] != 0)
	{
		(void)df_text_copy(out, df_cs("Nothing was imported: "));
		return df_text_append(out, df_cs(report->failure));
	}

	char count_buf[128];
	char line[DF_LINE_CAP];

	if (report->found == 0)
	{
		snprintf(line, sizeof line, "%.*s holds nothing to import", (int)report->source.len,
		         (const char*)report->source.p);
	}
	else
	{
		dd_string found_str = counted_str(report->found, "file", "files", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(line, sizeof line, "%s %zu of %.*s from %.*s into %.*s", report->move ? "Moved" : "Imported",
		         report->imported, (int)found_str.len, (const char*)found_str.p, (int)report->source.len,
		         (const char*)report->source.p, (int)report->destination.len, (const char*)report->destination.p);
	}

	/* A folder whose files could not be listed fails by its path alone, and may hold what was not found. */
	size_t unlisted = 0;
	for (size_t i = 0; i < report->failures.count; ++i)
	{
		const df_import_batch_failure* f = (const df_import_batch_failure*)df_array_at(&report->failures, i);
		if (dd_string_eq(f->reason, df_cs("the files in it could not be listed")))
		{
			++unlisted;
		}
	}

	if (report->found == 0 && unlisted > 0)
	{
		snprintf(line, sizeof line, "Found nothing to import in %.*s", (int)report->source.len,
		         (const char*)report->source.p);
	}

	(void)df_text_copy(out, df_cs(line));

	bool has_left = false;
	char part[256];

	if (report->previously_imported > 0)
	{
		dd_string c = counted_str(report->previously_imported, "was", "were", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(part, sizeof part, "%.*s imported before", (int)c.len, (const char*)c.p);
		(void)df_text_append(out, df_cs(has_left ? ", " : ": "));
		(void)df_text_append(out, df_cs(part));
		has_left = true;
	}
	if (report->exists > 0)
	{
		dd_string c = counted_str(report->exists, "was", "were", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(part, sizeof part, "%.*s at the destination already", (int)c.len, (const char*)c.p);
		(void)df_text_append(out, df_cs(has_left ? ", " : ": "));
		(void)df_text_append(out, df_cs(part));
		has_left = true;
	}
	if (report->not_media > 0)
	{
		dd_string c = counted_str(report->not_media, "was", "were", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(part, sizeof part, "%.*s not media", (int)c.len, (const char*)c.p);
		(void)df_text_append(out, df_cs(has_left ? ", " : ": "));
		(void)df_text_append(out, df_cs(part));
		has_left = true;
	}
	if (report->failures.count > unlisted)
	{
		snprintf(part, sizeof part, "%zu failed", report->failures.count - unlisted);
		(void)df_text_append(out, df_cs(has_left ? ", " : ": "));
		(void)df_text_append(out, df_cs(part));
		has_left = true;
	}
	if (unlisted > 0)
	{
		dd_string c = counted_str(unlisted, "folder", "folders", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(part, sizeof part, "%.*s could not be listed", (int)c.len, (const char*)c.p);
		(void)df_text_append(out, df_cs(has_left ? ", " : ": "));
		(void)df_text_append(out, df_cs(part));
		has_left = true;
	}
	if (report->dates_not_set > 0)
	{
		dd_string c = counted_str(report->dates_not_set, "file", "files", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(part, sizeof part, "the created date of %.*s could not be set", (int)c.len, (const char*)c.p);
		(void)df_text_append(out, df_cs(has_left ? ", " : ": "));
		(void)df_text_append(out, df_cs(part));
		has_left = true;
	}

	(void)df_text_append(out, df_cs("."));

	for (size_t i = 0; i < report->folders.count && i < DF_IMPORT_BATCH_MAX_LISTED; ++i)
	{
		const df_import_batch_folder_count* fc = (const df_import_batch_folder_count*)df_array_at(&report->folders, i);
		snprintf(line, sizeof line, "\n  %-10s%.*s: %zu", "into", (int)fc->folder.len, (const char*)fc->folder.p,
		         fc->count);
		(void)df_text_append(out, df_cs(line));
	}
	if (report->folders.count > DF_IMPORT_BATCH_MAX_LISTED)
	{
		snprintf(line, sizeof line, "\n  %-10sand %zu more folders", "into",
		         report->folders.count - DF_IMPORT_BATCH_MAX_LISTED);
		(void)df_text_append(out, df_cs(line));
	}

	for (size_t i = 0; i < report->failures.count && i < DF_IMPORT_BATCH_MAX_LISTED; ++i)
	{
		const df_import_batch_failure* f = (const df_import_batch_failure*)df_array_at(&report->failures, i);
		snprintf(line, sizeof line, "\n  %-10s%.*s: %.*s", "failed", (int)f->path.len, (const char*)f->path.p,
		         (int)f->reason.len, (const char*)f->reason.p);
		(void)df_text_append(out, df_cs(line));
	}
	if (report->failures.count > DF_IMPORT_BATCH_MAX_LISTED)
	{
		snprintf(line, sizeof line, "\n  %-10sand %zu more", "failed",
		         report->failures.count - DF_IMPORT_BATCH_MAX_LISTED);
		(void)df_text_append(out, df_cs(line));
	}

	const dd_slice_u8 line_out = dd_slice_of(line, sizeof line);
	if (report->stopped[0] != 0)
	{
		(void)df_text_copy(line_out, df_cs("\n  stopped   "));
		(void)df_text_append(out, df_text_append(line_out, df_cs(report->stopped)));
	}
	if (report->history_error[0] != 0)
	{
		(void)df_text_copy(line_out, df_cs("\n  history   "));
		(void)df_text_append(out, df_text_append(line_out, df_cs(report->history_error)));
	}

	return df_text_of((dd_view_u8){out.p, out.len});
}

dd_status df_format_import_batch_report(const df_import_batch_report* report, dd_slice_u8 out, dd_string* out_json)
{
	txt_json_writer w;
	txt_json_writer_init(&w, out);

	txt_json_writer_object(&w);
	txt_json_writer_member_boolean(&w, df_cs("succeeded"), report->succeeded);
	if (report->failure[0] != 0)
	{
		txt_json_writer_member_text(&w, df_cs("failure"), df_cs(report->failure));
	}
	txt_json_writer_member_text(&w, df_cs("source"), report->source);
	txt_json_writer_member_text(&w, df_cs("destination"), report->destination);
	txt_json_writer_member_text(&w, df_cs("structure"), report->structure);
	txt_json_writer_member_boolean(&w, df_cs("move"), report->move);
	txt_json_writer_member_text(&w, df_cs("collision"), df_collision_policy_name(report->collision));
	txt_json_writer_member_integer(&w, df_cs("found"), (int64_t)report->found);
	txt_json_writer_member_integer(&w, df_cs("imported"), (int64_t)report->imported);
	txt_json_writer_member_integer(&w, df_cs("previously_imported"), (int64_t)report->previously_imported);
	txt_json_writer_member_integer(&w, df_cs("exists"), (int64_t)report->exists);
	txt_json_writer_member_integer(&w, df_cs("not_media"), (int64_t)report->not_media);
	txt_json_writer_member_integer(&w, df_cs("failed"), (int64_t)report->failures.count);
	if (report->dates_not_set > 0)
	{
		txt_json_writer_member_integer(&w, df_cs("dates_not_set"), (int64_t)report->dates_not_set);
	}
	if (report->stopped[0] != 0)
	{
		txt_json_writer_member_text(&w, df_cs("stopped"), df_cs(report->stopped));
	}
	if (report->history_error[0] != 0)
	{
		txt_json_writer_member_text(&w, df_cs("history_error"), df_cs(report->history_error));
	}

	txt_json_writer_key(&w, df_cs("folders"));
	txt_json_writer_array(&w);
	for (size_t i = 0; i < report->folders.count; ++i)
	{
		const df_import_batch_folder_count* fc = (const df_import_batch_folder_count*)df_array_at(&report->folders, i);
		txt_json_writer_object(&w);
		txt_json_writer_member_text(&w, df_cs("path"), fc->folder);
		txt_json_writer_member_integer(&w, df_cs("imported"), (int64_t)fc->count);
		txt_json_writer_end_object(&w);
	}
	txt_json_writer_end_array(&w);

	txt_json_writer_key(&w, df_cs("failures"));
	txt_json_writer_array(&w);
	for (size_t i = 0; i < report->failures.count; ++i)
	{
		const df_import_batch_failure* f = (const df_import_batch_failure*)df_array_at(&report->failures, i);
		txt_json_writer_object(&w);
		txt_json_writer_member_text(&w, df_cs("path"), f->path);
		txt_json_writer_member_text(&w, df_cs("reason"), f->reason);
		txt_json_writer_end_object(&w);
	}
	txt_json_writer_end_array(&w);

	txt_json_writer_end_object(&w);
	return txt_json_writer_finish(&w, out_json);
}

static void finish_batch_report(df_import_batch_report* report, df_import_batch_print_fn* print, void* print_ctx)
{
	report->succeeded = report->failure[0] == 0 && report->failures.count == 0 && report->history_error[0] == 0;

	if (print == NULL)
	{
		return;
	}

	const dd_allocator* alloc = df_alloc();
	const size_t text_cap = DF_MESSAGE_CAP * 2;
	uint8_t* text_buf = dd_alloc(alloc, text_cap);
	if (text_buf == NULL)
	{
		df_log(df_cs("Import batch"), df_cs("could not allocate report text"));
		return;
	}
	const dd_string text = df_describe_import_batch(report, dd_slice_of(text_buf, text_cap));

	size_t i = 0;
	while (i < text.len)
	{
		size_t start = i;
		while (i < text.len && text.p[i] != '\n')
		{
			++i;
		}
		if (i > start)
		{
			print(print_ctx, (dd_string){text.p + start, i - start});
		}
		if (i < text.len && text.p[i] == '\n')
		{
			++i;
		}
	}
	dd_free(alloc, text_buf, text_cap);
}

static int32_t cmp_folder_count(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_import_batch_folder_count* fa = (const df_import_batch_folder_count*)a;
	const df_import_batch_folder_count* fb = (const df_import_batch_folder_count*)b;
	return txt_icmp(fa->folder, fb->folder);
}

dd_status df_run_import_batch(struct df_index_state* index, const df_import_batch_options* options,
                              df_import_batch_print_fn* print, void* print_ctx, const df_cancel* cancel,
                              uint32_t cancel_gen, df_import_batch_progress_fn* progress, void* progress_ctx,
                              df_import_batch_report* out)
{
	df_load_file_types();

	df_import_options import = options->import;
	if (options->structure.len > 0)
	{
		import.dest_structure = options->structure;
	}
	if (options->has_move)
	{
		import.is_move = options->move;
	}
	if (options->has_collision)
	{
		import.collision = options->collision;
	}

	df_import_batch_report_init(out);
	out->structure = df_intern(import.dest_structure);
	out->move = import.is_move;
	out->collision = import.collision;

	if (!is_valid_full_path(options->source))
	{
		snprintf(out->failure, sizeof out->failure, "give the full path of the folder to import from, not %.*s",
		         (int)options->source.len, (const char*)options->source.p);
		finish_batch_report(out, print, print_ctx);
		return DD_INVALID_ARGUMENT;
	}
	out->source = df_intern(options->source);

	if (options->destination.len > 0)
	{
		if (!is_valid_full_path(options->destination))
		{
			snprintf(out->failure, sizeof out->failure, "give the full path of the folder to import into, not %.*s",
			         (int)options->destination.len, (const char*)options->destination.p);
			finish_batch_report(out, print, print_ctx);
			return DD_INVALID_ARGUMENT;
		}
		import.dest_folder = df_intern(options->destination);
	}

	out->destination = df_intern(import.dest_folder);

	if (!path_exists_on_disk(out->source))
	{
		snprintf(out->failure, sizeof out->failure, "there is no folder %.*s", (int)out->source.len,
		         (const char*)out->source.p);
		finish_batch_report(out, print, print_ctx);
		return DD_NOT_FOUND;
	}
	if (import.dest_folder.len == 0)
	{
		snprintf(out->failure, sizeof out->failure, "Import has no destination folder: give destination");
		finish_batch_report(out, print, print_ctx);
		return DD_INVALID_ARGUMENT;
	}

	df_import_history history;
	df_import_history_init(&history);
	df_item_import_set previous;
	df_item_import_set_init(&previous);

	dd_error err = {0};
	dd_status st = df_import_history_open(&history, options->history, &err);
	if (st == DD_OK)
	{
		st = df_import_history_load(&history, &previous, &err);
	}
	if (st != DD_OK)
	{
		char one[DF_LINE_CAP];
		dd_string one_msg = one_line_str(df_cs(err.text), dd_slice_of(one, sizeof one));
		snprintf(out->failure, sizeof out->failure, "the import history in %.*s could not be read: %.*s",
		         (int)options->history.len, (const char*)options->history.p, (int)one_msg.len, (const char*)one_msg.p);
		df_item_import_set_free(&previous);
		df_import_history_close(&history);
		finish_batch_report(out, print, print_ctx);
		return st;
	}

	if (print != NULL)
	{
		char line[DF_LINE_CAP];
		dd_string pol = df_collision_policy_name(import.collision);
		snprintf(line, sizeof line, "import_files: %s %.*s into %.*s, in folders %.*s, collision=%.*s",
		         import.is_move ? "moving" : "copying", (int)out->source.len, (const char*)out->source.p,
		         (int)import.dest_folder.len, (const char*)import.dest_folder.p, (int)import.dest_structure.len,
		         (const char*)import.dest_structure.p, (int)pol.len, (const char*)pol.p);
		print(print_ctx, df_cs(line));
	}

	df_index_roots roots;
	memset(&roots, 0, sizeof roots);
	df_array_init(&roots.folders, sizeof(dd_string));
	df_array_init(&roots.files, sizeof(dd_string));
	df_array_init(&roots.excludes, sizeof(dd_string));
	dd_string* root_slot = (dd_string*)df_array_push(&roots.folders);
	if (root_slot != NULL)
	{
		*root_slot = out->source;
	}

	df_array scan_items;
	df_array_init(&scan_items, sizeof(df_folder_scan_item));
	df_array unlisted;
	df_array_init(&unlisted, sizeof(dd_string));

	st = df_index_state_scan_roots(index, &roots, true, true, cancel, cancel_gen, &scan_items, &unlisted);
	df_array_free(&roots.folders);
	df_array_free(&roots.files);
	df_array_free(&roots.excludes);

	if (st != DD_OK)
	{
		df_array_free(&scan_items);
		df_array_free(&unlisted);
		df_item_import_set_free(&previous);
		df_import_history_close(&history);
		snprintf(out->failure, sizeof out->failure, "%.*s could not be read", (int)out->source.len,
		         (const char*)out->source.p);
		finish_batch_report(out, print, print_ctx);
		return st;
	}

	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	st = df_import_analysis((df_folder_scan_item_view){(const df_folder_scan_item*)scan_items.p, scan_items.count},
	                        &import, &previous, cancel, cancel_gen, &analysis);
	df_array_free(&scan_items);

	if (cancel != NULL && df_cancelled(cancel, cancel_gen))
	{
		df_import_analysis_result_free(&analysis);
		df_array_free(&unlisted);
		df_item_import_set_free(&previous);
		df_import_history_close(&history);
		snprintf(out->failure, sizeof out->failure, "cancelled before anything was imported");
		finish_batch_report(out, print, print_ctx);
		return DD_CANCELLED;
	}

	/* A folder whose files cannot be listed - a card that cannot be read, a share that dropped, access refused - gives
	   nothing to import, which is not holding nothing: the source itself stops the import, and a folder in it fails. */
	for (size_t i = 0; i < unlisted.count; ++i)
	{
		dd_string folder = *(const dd_string*)df_array_at(&unlisted, i);
		if (df_text_ieq(folder, out->source))
		{
			df_import_analysis_result_free(&analysis);
			df_array_free(&unlisted);
			df_item_import_set_free(&previous);
			df_import_history_close(&history);
			snprintf(out->failure, sizeof out->failure, "the files in %.*s could not be listed", (int)out->source.len,
			         (const char*)out->source.p);
			finish_batch_report(out, print, print_ctx);
			return DD_IO;
		}
		df_import_batch_failure* fail_rec = (df_import_batch_failure*)df_array_push(&out->failures);
		if (fail_rec != NULL)
		{
			fail_rec->path = folder;
			fail_rec->reason = df_intern(df_cs("the files in it could not be listed"));
		}
	}
	df_array_free(&unlisted);

	size_t to_import = 0;

	for (size_t g = 0; g < analysis.groups.count; ++g)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&analysis.groups, g);
		for (size_t r = 0; r < grp->items.count; ++r)
		{
			const df_import_analysis_item* row = (const df_import_analysis_item*)df_array_at(&grp->items, r);
			++out->found;

			switch (row->action)
			{
			case DF_IMPORT_ACTION_IMPORT: ++to_import; break;
			case DF_IMPORT_ACTION_ALREADY_EXISTS: ++out->exists; break;
			case DF_IMPORT_ACTION_ALREADY_IMPORTED: ++out->previously_imported; break;
			case DF_IMPORT_ACTION_NOT_MEDIA: ++out->not_media; break;
			}
		}
	}

	if (print != NULL)
	{
		char count_buf[128];
		char line[DF_LINE_CAP];
		dd_string found_str = counted_str(out->found, "file", "files", dd_slice_of(count_buf, sizeof count_buf));
		snprintf(line, sizeof line,
		         "  %-10s%.*s: %zu to import, %zu imported before, %zu at the destination already, %zu not media",
		         "read", (int)found_str.len, (const char*)found_str.p, to_import, out->previously_imported, out->exists,
		         out->not_media);
		print(print_ctx, df_cs(line));
	}

	/* The window does not run Block run past a name the destination has taken, and asks before Replace writes over a
	   file. Nobody is here to answer, so nothing is copied. */
	if (import.collision == DF_COLLISION_BLOCK_RUN)
	{
		size_t taken = df_count_import_collisions(&analysis);
		if (taken > 0)
		{
			char count_buf[128];
			dd_string c = counted_str(taken, "name is taken", "names are taken",
			                          dd_slice_of(count_buf, sizeof count_buf));
			snprintf(out->failure, sizeof out->failure,
			         "%.*s at the destination already, and Block run then imports nothing: give collision=skip, "
			         "auto_rename or replace",
			         (int)c.len, (const char*)c.p);
			df_import_analysis_result_free(&analysis);
			df_item_import_set_free(&previous);
			df_import_history_close(&history);
			finish_batch_report(out, print, print_ctx);
			return DD_EXISTS;
		}
	}

	if (import.collision == DF_COLLISION_REPLACE)
	{
		size_t replaced = df_count_import_colliding_writes(&analysis);
		if (replaced > 0)
		{
			char count_buf[128];
			dd_string c = counted_str(replaced, "file at the destination", "files at the destination",
			                          dd_slice_of(count_buf, sizeof count_buf));
			snprintf(out->failure, sizeof out->failure,
			         "%.*s would be replaced, which Import asks about first: replace %s with Import in the window, or "
			         "give collision=skip or auto_rename",
			         (int)c.len, (const char*)c.p, replaced == 1 ? "it" : "them");
			df_import_analysis_result_free(&analysis);
			df_item_import_set_free(&previous);
			df_import_history_close(&history);
			finish_batch_report(out, print, print_ctx);
			return DD_EXISTS;
		}
	}

	if (to_import == 0)
	{
		df_import_analysis_result_free(&analysis);
		df_item_import_set_free(&previous);
		df_import_history_close(&history);
		finish_batch_report(out, print, print_ctx);
		return DD_OK;
	}

	df_batch_status_ctx status_ctx;
	memset(&status_ctx, 0, sizeof status_ctx);
	status_ctx.cancel = cancel;
	status_ctx.cancel_gen = cancel_gen;
	status_ctx.print = print;
	status_ctx.print_ctx = print_ctx;
	status_ctx.progress = progress;
	status_ctx.progress_ctx = progress_ctx;
	status_ctx.total = to_import;
	status_ctx.verb = import.is_move ? "moved" : "copied";

	df_status_sink sink = {
		.ctx = &status_ctx,
		.start_item = batch_status_start_item,
		.end_item = batch_status_end_item,
		.has_failures = batch_status_has_failures,
		.abort = batch_status_abort,
		.complete = batch_status_complete,
		.show_errors = batch_status_show_errors,
		.message = batch_status_message,
		.show_message = batch_status_show_message,
		.is_canceled = batch_status_is_canceled,
		.wait_for_complete = batch_status_wait_for_complete,
	};

	df_import_result copied;
	df_import_result_init(&copied);
	dd_status copy_st = df_import_copy(index, &sink, &analysis, &import, cancel, cancel_gen, &copied);
	if (copy_st != DD_OK && status_ctx.stopped[0] == 0)
	{
		snprintf(status_ctx.stopped, sizeof status_ctx.stopped, "copy stopped");
	}

	out->imported = copied.created.count;
	out->dates_not_set = copied.dates_unset;
	if (copied.sidecars_left > 0)
	{
		snprintf(out->failure, sizeof out->failure,
		         "Files moved, but %u original sidecar(s) could not be removed: %.*s", copied.sidecars_left,
		         (int)copied.retained_sidecar.len, (const char*)copied.retained_sidecar.p);
	}
	(void)one_line_str(df_cs(status_ctx.stopped), dd_slice_of(out->stopped, sizeof out->stopped));
	(void)df_array_copy(&out->created, &copied.created);
	(void)df_array_copy(&out->moved, &copied.moved);

	/* Group created files by destination folder. */
	df_hash folder_map;
	df_hash_init(&folder_map);
	for (size_t i = 0; i < copied.created.count; ++i)
	{
		dd_string path = *(const dd_string*)df_array_at(&copied.created, i);
		dd_string folder = df_intern(sys_path_folder(path));
		uint64_t key = df_hash_string_nocase(folder);
		uint64_t idx_plus_one = 0;
		if (df_hash_get(&folder_map, key, &idx_plus_one) && idx_plus_one > 0)
		{
			df_import_batch_folder_count* fc = (df_import_batch_folder_count*)df_array_at(&out->folders,
			                                                                              (size_t)(idx_plus_one - 1));
			++fc->count;
		}
		else
		{
			df_import_batch_folder_count* fc = (df_import_batch_folder_count*)df_array_push(&out->folders);
			if (fc != NULL)
			{
				fc->folder = folder;
				fc->count = 1;
				(void)df_hash_put(&folder_map, key, (uint64_t)out->folders.count);
			}
		}
	}
	df_hash_free(&folder_map);
	(void)df_array_sort(&out->folders, cmp_folder_count, NULL);

	df_hash failed_set;
	df_hash_init(&failed_set);
	for (size_t i = 0; i < copied.failures.count; ++i)
	{
		const df_import_failure* f = (const df_import_failure*)df_array_at(&copied.failures, i);
		(void)df_hash_put(&failed_set, df_hash_string_nocase(f->source), 1);

		df_import_batch_failure* out_f = (df_import_batch_failure*)df_array_push(&out->failures);
		if (out_f != NULL)
		{
			out_f->path = f->source;
			if (f->message.len == 0)
			{
				out_f->reason = df_intern(df_cs("it changed after it was read, so it was left alone"));
			}
			else
			{
				char one[DF_LINE_CAP];
				out_f->reason = df_intern(one_line_str(f->message, dd_slice_of(one, sizeof one)));
			}
		}
	}

	/* What the copying stopped before, or a cancel kept it from, was not imported either. */
	df_hash done_set;
	df_hash_init(&done_set);
	for (size_t i = 0; i < copied.created.count; ++i)
	{
		dd_string p = *(const dd_string*)df_array_at(&copied.created, i);
		(void)df_hash_put(&done_set, df_hash_string_nocase(p), 1);
	}

	dd_string not_reached = out->stopped[0] != 0 ? df_intern(df_cs(out->stopped))
	                                             : ((cancel != NULL && df_cancelled(cancel, cancel_gen))
	                                                    ? df_intern(df_cs("cancelled before it was imported"))
	                                                    : df_intern(df_cs("not imported")));

	for (size_t g = 0; g < analysis.groups.count; ++g)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&analysis.groups, g);
		for (size_t r = 0; r < grp->items.count; ++r)
		{
			const df_import_analysis_item* row = (const df_import_analysis_item*)df_array_at(&grp->items, r);
			if (row->action == DF_IMPORT_ACTION_IMPORT &&
			    !df_hash_get(&done_set, df_hash_string_nocase(row->destination), NULL) &&
			    !df_hash_get(&failed_set, df_hash_string_nocase(row->source), NULL))
			{
				df_import_batch_failure* out_f = (df_import_batch_failure*)df_array_push(&out->failures);
				if (out_f != NULL)
				{
					out_f->path = row->source;
					out_f->reason = not_reached;
				}
			}
		}
	}

	df_hash_free(&done_set);
	df_hash_free(&failed_set);

	dd_error hist_err = {0};
	if (df_import_history_add(&history, &copied.imports, &hist_err) != DD_OK)
	{
		char one[DF_LINE_CAP];
		dd_string one_msg = one_line_str(df_cs(hist_err.text), dd_slice_of(one, sizeof one));
		snprintf(out->history_error, sizeof out->history_error,
		         "what was imported could not be added to the import history in %.*s, so the next import may take it "
		         "again: %.*s",
		         (int)options->history.len, (const char*)options->history.p, (int)one_msg.len, (const char*)one_msg.p);
	}

	df_import_result_free(&copied);
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&previous);
	df_import_history_close(&history);

	finish_batch_report(out, print, print_ctx);
	return DD_OK;
}
