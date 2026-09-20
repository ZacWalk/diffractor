// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Checks and renders .dfv Movie projects without the window (app_movie_batch.h). Render makes a movie from
// each project with the Movie render; check reports what the render would find and writes nothing. Both report the
// project's lines that could not be read, its text screens and captions, which sources and sound files are missing
// or unreadable, and sound files their clips cut short - as lines, and as a report a tool returns - so an agent that
// wrote the project can see what it made. Never modifies a source or a project. docs/movie.md owns the rules.

#include "app_movie_batch.h"

#include "app_text.h"
#include "av_movie_writer.h"
#include "files.h"
#include "model_movie.h"
#include "view_movie.h"

#include "libdesktop/sys/console.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json_write.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* A project file is a document, not a stream. Mirrors the limit the view's Open applies. */
static const uint64_t MAX_PROJECT_BYTES = UINT64_C(32) * 1024 * 1024;

enum
{
	/* Past a screenful a list stops being feedback, so longer ones are counted rather than printed. */
	MAX_LISTED_PATHS = 25,
	/* Probing a large project takes long enough that silence would read as a hang. */
	PROBE_REPORT_INTERVAL = 250,
	BATCH_DIR_BATCH = 64
};

typedef enum project_outcome
{
	OUTCOME_READY = 0,
	OUTCOME_RENDERED = 1,
	OUTCOME_SKIPPED = 2,
	OUTCOME_FAILED = 3
} project_outcome;

typedef struct batch_ctx
{
	df_movie_batch_print_fn* print;
	void* print_ctx;
	df_movie_project_report* report;
	dd_arena* arena;
} batch_ctx;

/* ---- String and arena helpers -------------------------------------------------------------------------------- */

static dd_string arena_copy_str(dd_arena* arena, dd_string s)
{
	if (s.len == 0)
	{
		return df_string_empty();
	}
	uint8_t* p = (uint8_t*)dd_arena_alloc(arena, s.len + 1u, 1u);
	if (p == NULL)
	{
		return df_string_empty();
	}
	memcpy(p, s.p, s.len);
	p[s.len] = '\0';
	return dd_string_make(p, s.len);
}

static void push_report_str(batch_ctx* ctx, df_array* arr, dd_string s)
{
	if (ctx == NULL || ctx->report == NULL)
	{
		return;
	}
	dd_string* slot = (dd_string*)df_array_push(arr);
	if (slot != NULL)
	{
		*slot = arena_copy_str(ctx->arena, s);
	}
}

static void print_line(const batch_ctx* ctx, dd_string text)
{
	if (ctx != NULL && ctx->print != NULL)
	{
		ctx->print(ctx->print_ctx, text);
		return;
	}

	if (text.len > 0)
	{
		(void)sys_console_write_text(SYS_STREAM_OUT, text, NULL);
	}
	(void)sys_console_write_text(SYS_STREAM_OUT, df_cs("\n"), NULL);
}

static void print_cstr(const batch_ctx* ctx, const char* text)
{
	print_line(ctx, df_cs(text));
}

static dd_string format_duration(double seconds, dd_slice_u8 out)
{
	const double clamped = seconds > 0.0 ? seconds : 0.0;
	const int64_t total = (int64_t)llround(clamped);
	const int64_t hours = total / 3600;
	const int64_t minutes = (total / 60) % 60;
	const int64_t rest = total % 60;

	int n = 0;
	if (hours > 0)
	{
		n = snprintf((char*)out.p, out.len, "%" PRId64 ":%02" PRId64 ":%02" PRId64, hours, minutes, rest);
	}
	else
	{
		n = snprintf((char*)out.p, out.len, "%" PRId64 ":%02" PRId64, minutes, rest);
	}

	if (n < 0)
	{
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : (out.len > 0 ? out.len - 1u : 0u);
	return dd_string_make(out.p, len);
}

static bool has_extension(dd_string path, const char* ext)
{
	return txt_icmp(sys_path_extension(path), df_cs(ext)) == 0;
}

static bool is_full_path(dd_string s)
{
	if (s.len >= 3 && s.p[1] == ':' && ((s.p[0] >= 'A' && s.p[0] <= 'Z') || (s.p[0] >= 'a' && s.p[0] <= 'z')) &&
	    (s.p[2] == '\\' || s.p[2] == '/'))
	{
		return true;
	}
	return s.len >= 1 && (s.p[0] == '/' || s.p[0] == '\\');
}

static bool path_exists(dd_string path)
{
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK;
}

static bool folder_exists(dd_string path)
{
	return df_path_is_folder(path);
}

static dd_string path_stem(dd_string path)
{
	const dd_string name = sys_path_file_name(path);
	const dd_string ext = sys_path_extension(path);
	if (ext.len > 0 && name.len >= ext.len)
	{
		return dd_string_make(name.p, name.len - ext.len);
	}
	return name;
}

static dd_string combine_path(dd_slice_u8 out, dd_string folder, dd_string name, const char* ext)
{
	const bool needs_sep = folder.len > 0 && folder.p[folder.len - 1u] != '\\' && folder.p[folder.len - 1u] != '/';
	char sep_buf[2] = {(char)df_path_separator(), '\0'};
	const int n = snprintf((char*)out.p, out.len, "%.*s%s%.*s%s", (int)folder.len, (const char*)folder.p,
	                       needs_sep ? sep_buf : "", (int)name.len, (const char*)name.p, ext != NULL ? ext : "");
	if (n < 0 || (size_t)n >= out.len)
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, (size_t)n);
}

static dd_status create_folder_recursive(dd_string path, dd_error* error)
{
	if (folder_exists(path))
	{
		return DD_OK;
	}

	const dd_string parent = sys_path_folder(path);
	if (parent.len > 0 && parent.len < path.len)
	{
		const dd_status pst = create_folder_recursive(parent, error);
		if (pst != DD_OK)
		{
			return pst;
		}
	}

	const dd_status st = sys_dir_create(path, error);
	return st == DD_EXISTS ? DD_OK : st;
}

static dd_string read_project_text(dd_string path, dd_arena* scratch)
{
	sys_file file;
	memset(&file, 0, sizeof file);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;

	if (sys_file_open(path, mode, &file, NULL) != DD_OK)
	{
		return df_string_empty();
	}

	uint64_t size = 0;
	if (sys_file_size(&file, &size, NULL) != DD_OK || size == 0 || size > MAX_PROJECT_BYTES)
	{
		sys_file_close(&file);
		return df_string_empty();
	}

	uint8_t* buf = (uint8_t*)dd_arena_alloc(scratch, (size_t)size + 1u, 1u);
	if (buf == NULL)
	{
		sys_file_close(&file);
		return df_string_empty();
	}

	uint64_t total = 0;
	while (total < size)
	{
		size_t got = 0;
		const dd_status st = sys_file_read_at(&file, total, dd_slice_u8_make(buf + total, (size_t)(size - total)), &got,
		                                      NULL);
		if (st != DD_OK || got == 0)
		{
			break;
		}
		total += (uint64_t)got;
	}
	sys_file_close(&file);

	buf[total] = '\0';
	return dd_string_make(buf, (size_t)total);
}

static dd_string render_failure(const df_movie_render_result* result)
{
	switch (result->reason)
	{
	case DF_MOVIE_RENDER_ERR_NO_LENGTH: return df_tt(DF_T_MOVIE_ERROR_NO_LENGTH);
	case DF_MOVIE_RENDER_ERR_NO_ENCODER: return df_tt(DF_T_MOVIE_ERROR_NO_ENCODER);
	case DF_MOVIE_RENDER_ERR_NO_MEMORY: return df_tt(DF_T_MOVIE_ERROR_NO_MEMORY);
	case DF_MOVIE_RENDER_ERR_UNDECODABLE: return df_tt(DF_T_MOVIE_ERROR_UNDECODABLE);
	case DF_MOVIE_RENDER_ERR_ENCODER_FAILED: return df_tt(DF_T_MOVIE_ERROR_ENCODER_FAILED);
	case DF_MOVIE_RENDER_ERR_OUTPUT_IS_SOURCE: return df_tt(DF_T_MOVIE_ERROR_OUTPUT_IS_SOURCE);
	case DF_MOVIE_RENDER_ERR_NONE: break;
	}

	return result->message[0] != '\0' ? dd_string_cstr(result->message) : df_tt(DF_T_UNKNOWN);
}

/* What the render can use, by the rule the Movie view's Render follows: a usable source, and a sound file
   that plays, where the clip names one. */
static bool has_usable_source(const df_movie_clip* clip)
{
	if (clip->is_text)
	{
		return df_movie_clip_duration(clip) > 0.0;
	}
	return clip->is_probed && !clip->is_missing && df_movie_clip_duration(clip) > 0.0 && clip->extent.width > 0 &&
	       clip->extent.height > 0;
}

static bool has_usable_sound(const df_movie_clip* clip)
{
	return !df_movie_clip_has_sound_file(clip) || (clip->sound_file_is_probed && !clip->sound_file_is_missing);
}

static bool is_usable_clip(const df_movie_clip* clip)
{
	return has_usable_source(clip) && has_usable_sound(clip);
}

static bool path_list_contains(const df_array* paths, dd_string path)
{
	for (size_t i = 0; i < paths->count; ++i)
	{
		const dd_string* item = (const dd_string*)df_array_at(paths, i);
		if (df_text_ieq(*item, path))
		{
			return true;
		}
	}
	return false;
}

static int32_t cmp_strings_ci(void* unused, const void* a, const void* b)
{
	(void)unused;
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	return txt_icmp(*sa, *sb);
}

static void print_paths(const batch_ctx* ctx, const char* label, const df_array* paths)
{
	if (paths->count == 0)
	{
		return;
	}

	df_array sorted;
	df_array_init(&sorted, sizeof(dd_string));
	if (df_array_copy(&sorted, paths) == DD_OK)
	{
		(void)df_array_sort(&sorted, cmp_strings_ci, NULL);
	}

	char line[DF_PATH_CAP + 32];
	for (size_t i = 0; i < sorted.count && i < MAX_LISTED_PATHS; ++i)
	{
		const dd_string* p = (const dd_string*)df_array_at(&sorted, i);
		(void)snprintf(line, sizeof line, "  %-10s%.*s", label, (int)p->len, (const char*)p->p);
		print_cstr(ctx, line);
	}

	if (sorted.count > MAX_LISTED_PATHS)
	{
		(void)snprintf(line, sizeof line, "  %-10sand %zu more", label, sorted.count - MAX_LISTED_PATHS);
		print_cstr(ctx, line);
	}

	df_array_free(&sorted);
}

/* A screen's words as one line of a report: its lines joined, and cut short where they run long. */
static dd_string report_text(dd_string text, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}

	size_t w = 0;
	const size_t longest = 60;
	bool truncated = false;

	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\n')
		{
			if (w + 3u > longest || w + 3u >= out.len)
			{
				truncated = true;
				break;
			}
			out.p[w++] = ' ';
			out.p[w++] = '/';
			out.p[w++] = ' ';
		}
		else
		{
			if (w + 1u > longest || w + 1u >= out.len)
			{
				truncated = true;
				break;
			}
			out.p[w++] = text.p[i];
		}
	}

	if (truncated)
	{
		while (w > 0 && (out.p[w] & 0xC0u) == 0x80u)
		{
			--w;
		}
		if (w + 3u < out.len)
		{
			out.p[w++] = '.';
			out.p[w++] = '.';
			out.p[w++] = '.';
		}
	}

	out.p[w] = '\0';
	return dd_string_make(out.p, w);
}

/* The text a movie shows: each text screen where it starts, and how many clips carry a caption. And how
   many clips are marked to stabilize, which a render does not do yet. */
static void print_text(batch_ctx* ctx, df_movie_clip_view clips, const df_movie_timing* timing)
{
	size_t screens = 0;
	size_t captions = 0;
	size_t marked = 0;

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* c = &clips.p[i];
		if (c->is_text)
		{
			++screens;
		}
		else if (c->text.len > 0)
		{
			++captions;
		}
		if (c->stabilize)
		{
			++marked;
		}
	}

	if (ctx->report != NULL)
	{
		ctx->report->captions = captions;
	}

	char line[DF_LINE_CAP];
	if (screens > 0 || captions > 0)
	{
		(void)snprintf(line, sizeof line, "  text      %zu screen%s and %zu caption%s", screens,
		               screens == 1 ? "" : "s", captions, captions == 1 ? "" : "s");
		print_cstr(ctx, line);
	}

	size_t listed = 0;
	// cppcheck-suppress invalidPointerCast ; the storage is a df_array of doubles, so this reads its own type
	const double* starts = (const double*)timing->starts.p;
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (!clips.p[i].is_text)
		{
			continue;
		}
		if (listed++ == MAX_LISTED_PATHS)
		{
			(void)snprintf(line, sizeof line, "  screen    and %zu more", screens - MAX_LISTED_PATHS);
			print_cstr(ctx, line);
			break;
		}

		char dur_buf[32];
		char txt_buf[128];
		const dd_string dur = format_duration(starts != NULL ? starts[i] : 0.0,
		                                      dd_slice_u8_make((uint8_t*)dur_buf, sizeof dur_buf));
		const dd_string rtxt = report_text(clips.p[i].text, dd_slice_u8_make((uint8_t*)txt_buf, sizeof txt_buf));
		(void)snprintf(line, sizeof line, "  screen    %.*s \"%.*s\" for %.1f s", (int)dur.len, (const char*)dur.p,
		               (int)rtxt.len, (const char*)rtxt.p, df_movie_clip_duration(&clips.p[i]));
		print_cstr(ctx, line);
	}

	if (marked > 0)
	{
		if (ctx->report != NULL)
		{
			ctx->report->stabilize = marked;
		}
		(void)snprintf(line, sizeof line, "  stabilize %zu clip%s marked; the render does not stabilize yet", marked,
		               marked == 1 ? " is" : "s are");
		print_cstr(ctx, line);
	}
}

typedef struct prepared_movie
{
	df_array clips; /* df_movie_clip */
	df_movie_output output;
	df_movie_kind kind;
	double duration;
	bool ready;
} prepared_movie;

static void not_ready(batch_ctx* ctx, const char* reason)
{
	if (ctx->report != NULL)
	{
		push_report_str(ctx, &ctx->report->reasons, df_cs(reason));
	}
	char line[DF_LINE_CAP];
	(void)snprintf(line, sizeof line, "  not ready %s", reason);
	print_cstr(ctx, line);
}

/* What a render of these clips would make and whether it can. With `skip_missing`, a clip whose source
   cannot be used is left out rather than refusing the movie, and the report says how many. */
static prepared_movie prepare_movie(batch_ctx* ctx, df_array* clips, dd_string project_path, df_movie_kind kind,
                                    bool skip_missing)
{
	prepared_movie result;
	memset(&result, 0, sizeof result);
	df_array_init(&result.clips, sizeof(df_movie_clip));
	result.kind = kind;

	size_t sourced = 0;
	for (size_t i = 0; i < clips->count; ++i)
	{
		const df_movie_clip* c = (const df_movie_clip*)df_array_at(clips, i);
		if (!c->is_text)
		{
			++sourced;
		}
	}

	bool no_clip_left = false;
	if (skip_missing)
	{
		const size_t before = clips->count;
		for (size_t i = clips->count; i > 0; --i)
		{
			const df_movie_clip* c = (const df_movie_clip*)df_array_at(clips, i - 1);
			if (!is_usable_clip(c))
			{
				df_array_remove(clips, i - 1);
			}
		}

		if (clips->count < before)
		{
			char msg[256];
			(void)snprintf(msg, sizeof msg, "skipping %zu of %zu clips with no usable source or sound file",
			               before - clips->count, sourced);
			if (ctx->report != NULL)
			{
				push_report_str(ctx, &ctx->report->warnings, df_cs(msg));
			}
			char line[300];
			(void)snprintf(line, sizeof line, "  %s", msg);
			print_cstr(ctx, line);
		}

		bool any_sourced = false;
		for (size_t i = 0; i < clips->count; ++i)
		{
			const df_movie_clip* c = (const df_movie_clip*)df_array_at(clips, i);
			if (!c->is_text)
			{
				any_sourced = true;
				break;
			}
		}
		no_clip_left = sourced > 0 && !any_sourced;
	}

	const df_movie_clip_view view = {(const df_movie_clip*)clips->p, clips->count};

	df_movie_project* project = NULL;
	if (df_movie_project_create(&project) != DD_OK || project == NULL)
	{
		return result;
	}
	(void)df_movie_project_reset(project, view, project_path, kind);

	result.output = df_movie_project_output(project);
	df_movie_timing timing;
	df_movie_timing_init(&timing);
	(void)df_movie_project_timing(project, &timing);
	result.duration = timing.duration;
	result.ready = df_movie_project_is_ready_to_render(project) && !no_clip_left;

	size_t photos = 0;
	size_t audio = 0;
	size_t screens = 0;
	for (size_t i = 0; i < view.len; ++i)
	{
		if (view.p[i].is_photo)
		{
			++photos;
		}
		if (view.p[i].is_audio)
		{
			++audio;
		}
		if (view.p[i].is_text)
		{
			++screens;
		}
	}
	const size_t videos = view.len - photos - audio - screens;

	if (ctx->report != NULL)
	{
		ctx->report->videos = videos;
		ctx->report->photos = photos;
		ctx->report->audio = audio;
		ctx->report->text_screens = screens;
		ctx->report->seconds = result.duration;
		ctx->report->size = result.output.extent;
		ctx->report->frame_rate = result.output.frame_rate;
		ctx->report->youtube_short = kind == DF_MOVIE_KIND_YOUTUBE_SHORT;
	}

	char dur_buf[32];
	const dd_string dur = format_duration(result.duration, dd_slice_u8_make((uint8_t*)dur_buf, sizeof dur_buf));
	char line[DF_LINE_CAP];
	(void)snprintf(line, sizeof line,
	               "  movie     %zu videos, %zu photos, %zu audio files and %zu text screens, %.*s long; "
	               "%" PRId32 "x%" PRId32 " at %" PRId32 " fps, %.1f Mbit/s%s",
	               videos, photos, audio, screens, (int)dur.len, (const char*)dur.p, result.output.extent.width,
	               result.output.extent.height, result.output.frame_rate,
	               (double)result.output.video_bitrate / 1000000.0,
	               kind == DF_MOVIE_KIND_YOUTUBE_SHORT ? "; a YouTube Short" : "");
	print_cstr(ctx, line);

	/* A Short ends by three minutes: one whose items run longer is cut there, and the report says so. */
	if (timing.cut)
	{
		char whole_buf[32];
		char cut_dur_buf[32];
		const dd_string whole = format_duration(timing.whole, dd_slice_u8_make((uint8_t*)whole_buf, sizeof whole_buf));
		const dd_string cut_dur = format_duration(timing.duration,
		                                          dd_slice_u8_make((uint8_t*)cut_dur_buf, sizeof cut_dur_buf));
		char cut_msg[256];
		(void)snprintf(cut_msg, sizeof cut_msg, "its items run %.*s, so the Short fades out at %.*s", (int)whole.len,
		               (const char*)whole.p, (int)cut_dur.len, (const char*)cut_dur.p);
		if (ctx->report != NULL)
		{
			char warn[280];
			(void)snprintf(warn, sizeof warn, "cut short: %s", cut_msg);
			push_report_str(ctx, &ctx->report->warnings, df_cs(warn));
		}
		(void)snprintf(line, sizeof line, "  cut       %s", cut_msg);
		print_cstr(ctx, line);
	}

	print_text(ctx, view, &timing);

	if (!result.ready)
	{
		if (no_clip_left)
		{
			not_ready(ctx, "no clip has a usable source");
		}
		else if (view.len == 0)
		{
			not_ready(ctx, "the project holds nothing to show");
		}
		else
		{
			const char* hint = skip_missing ? "" : "; skip_missing renders without them";
			size_t empty = 0;
			size_t unusable = 0;
			size_t unheard = 0;

			for (size_t i = 0; i < view.len; ++i)
			{
				const df_movie_clip* c = &view.p[i];
				const bool is_empty = !c->is_text && c->is_probed && !c->is_missing && c->extent.width > 0 &&
				                      c->extent.height > 0 && df_movie_clip_duration(c) <= 0.0;
				if (is_empty)
				{
					++empty;
				}
				else if (!has_usable_source(c))
				{
					++unusable;
				}
				else if (!has_usable_sound(c))
				{
					++unheard;
				}
			}

			char reason[256];
			if (unusable > 0)
			{
				(void)snprintf(reason, sizeof reason, "%zu of %zu clips have no usable source%s", unusable, sourced,
				               hint);
				not_ready(ctx, reason);
			}
			if (empty > 0)
			{
				(void)snprintf(reason, sizeof reason,
				               "%zu of %zu clips play nothing: their part starts at or past the end of their source%s",
				               empty, sourced, hint);
				not_ready(ctx, reason);
			}
			if (unheard > 0)
			{
				(void)snprintf(reason, sizeof reason, "%zu of %zu clips name a sound file that cannot be played%s",
				               unheard, sourced, hint);
				not_ready(ctx, reason);
			}
		}
	}

	df_movie_timing_free(&timing);
	df_movie_project_destroy(project);
	(void)df_array_copy(&result.clips, clips);
	return result;
}

/* Where this run writes `project_path`'s movie, refusing what would replace a file it should not: one
   written earlier in this run, or one already there that nobody asked to replace. */
static bool choose_destination(batch_ctx* ctx, dd_string project_path, dd_string output_folder, bool overwrite,
                               const df_array* written, dd_slice_u8 dest_buf, dd_string* out_dest, bool* skipped)
{
	const dd_string folder = output_folder.len == 0 ? sys_path_folder(project_path) : output_folder;
	const dd_string stem = path_stem(project_path);
	const dd_string destination = combine_path(dest_buf, folder, stem, ".mp4");

	if (ctx->report != NULL)
	{
		ctx->report->movie = arena_copy_str(ctx->arena, destination);
	}

	if (path_list_contains(written, destination))
	{
		char msg[DF_PATH_CAP + 64];
		(void)snprintf(msg, sizeof msg, "%.*s was written by an earlier project in this run", (int)destination.len,
		               (const char*)destination.p);
		if (ctx->report != NULL)
		{
			push_report_str(ctx, &ctx->report->reasons, df_cs(msg));
		}
		char line[DF_PATH_CAP + 80];
		(void)snprintf(line, sizeof line, "  skipped   %s", msg);
		print_cstr(ctx, line);
		return false;
	}

	if (path_exists(destination) && !overwrite)
	{
		char msg[DF_PATH_CAP + 64];
		(void)snprintf(msg, sizeof msg, "%.*s exists; overwrite replaces it", (int)destination.len,
		               (const char*)destination.p);
		if (ctx->report != NULL)
		{
			push_report_str(ctx, &ctx->report->reasons, df_cs(msg));
		}
		char line[DF_PATH_CAP + 80];
		(void)snprintf(line, sizeof line, "  skipped   %s", msg);
		print_cstr(ctx, line);
		*skipped = true;
		return false;
	}

	*out_dest = destination;
	return true;
}

typedef struct source_probe_entry
{
	dd_string path; /* interned */
	int32_t song;
	df_movie_probe_result probe;
} source_probe_entry;

typedef struct sound_probe_entry
{
	dd_string path; /* interned */
	df_movie_sound_probe probe;
} sound_probe_entry;

typedef struct batch_render_progress_ctx
{
	batch_ctx* bctx;
	df_movie_batch_progress_fn* progress;
	void* progress_ctx;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_movie_render_control* control;
	uint64_t started_ms;
	int32_t reported;
} batch_render_progress_ctx;

static void on_batch_render_progress(void* raw_ctx, double fraction)
{
	batch_render_progress_ctx* p = (batch_render_progress_ctx*)raw_ctx;
	if (p->cancel != NULL && df_cancelled(p->cancel, p->cancel_gen))
	{
		df_movie_render_control_cancel(p->control);
	}
	if (p->progress != NULL)
	{
		p->progress(p->progress_ctx, fraction);
	}

	const int32_t tenth = (int32_t)(fraction * 10.0);
	if (tenth <= p->reported || tenth >= 10)
	{
		return;
	}
	p->reported = tenth;

	const double elapsed = (double)(df_now_ms() - p->started_ms) / 1000.0;
	char dur_buf[32];
	const dd_string dur = format_duration(elapsed, dd_slice_u8_make((uint8_t*)dur_buf, sizeof dur_buf));
	char line[128];
	(void)snprintf(line, sizeof line, "            %" PRId32 "%% after %.*s", tenth * 10, (int)dur.len,
	               (const char*)dur.p);
	print_cstr(p->bctx, line);
}

static project_outcome report_failed(batch_ctx* ctx, dd_string reason)
{
	if (ctx->report != NULL)
	{
		push_report_str(ctx, &ctx->report->reasons, reason);
	}
	char line[DF_MESSAGE_CAP];
	(void)snprintf(line, sizeof line, "  failed    %.*s", (int)reason.len, (const char*)reason.p);
	print_cstr(ctx, line);
	return OUTCOME_FAILED;
}

static void print_clip_warnings(batch_ctx* ctx, const df_array* clips, const df_array* loaded_clips, char* line,
                                size_t line_cap)
{
	/* A part that starts at or past the end of its source plays nothing. Named with where it starts,
	   as the project wrote it, so whoever wrote the line can put it right. */
	for (size_t i = 0; i < clips->count; ++i)
	{
		const df_movie_clip* clip = (const df_movie_clip*)df_array_at(clips, i);
		const df_movie_clip* orig = (const df_movie_clip*)df_array_at(loaded_clips, i);

		if (!clip->is_text && clip->is_probed && !clip->is_missing && df_movie_clip_duration(clip) <= 0.0)
		{
			char empty[DF_PATH_CAP + 128];
			(void)snprintf(empty, sizeof empty, "%.*s from %.3f s, but it ends at %.3f s", (int)clip->path.len,
			               (const char*)clip->path.p, orig->start, clip->source_duration);
			if (ctx->report != NULL)
			{
				char warn[DF_PATH_CAP + 160];
				(void)snprintf(warn, sizeof warn, "plays nothing: %s", empty);
				push_report_str(ctx, &ctx->report->warnings, df_cs(warn));
			}
			(void)snprintf(line, line_cap, "  empty     %s", empty);
			print_cstr(ctx, line);
		}

		/* A sound file plays only while its clip shows, so a longer one is cut where the clip ends. Named,
		   since words cut off are rarely what the writer meant. */
		if (has_usable_source(clip) && has_usable_sound(clip) && df_movie_clip_has_sound_file(clip) &&
		    clip->sound_file_duration > df_movie_clip_duration(clip) + 0.05)
		{
			char cut[DF_PATH_CAP + 128];
			(void)snprintf(cut, sizeof cut, "%.*s plays %.2f s, but its clip shows %.2f s", (int)clip->sound_file.len,
			               (const char*)clip->sound_file.p, clip->sound_file_duration, df_movie_clip_duration(clip));
			if (ctx->report != NULL)
			{
				char warn[DF_PATH_CAP + 160];
				(void)snprintf(warn, sizeof warn, "cut short: %s", cut);
				push_report_str(ctx, &ctx->report->warnings, df_cs(warn));
			}
			(void)snprintf(line, line_cap, "  cut       %s", cut);
			print_cstr(ctx, line);
		}
	}
}

static void print_frame_failure(batch_ctx* ctx, const df_movie_render_result* res, char* line, size_t line_cap)
{
	if (res->source.len > 0)
	{
		char frame_msg[DF_PATH_CAP + 64];
		(void)snprintf(frame_msg, sizeof frame_msg, "no frame from %.*s at %.2f s", (int)res->source.len,
		               (const char*)res->source.p, res->source_time);
		if (ctx->report != NULL)
		{
			push_report_str(ctx, &ctx->report->reasons, df_cs(frame_msg));
		}
		(void)snprintf(line, line_cap, "            %s", frame_msg);
		print_cstr(ctx, line);
	}
}

typedef struct project_scratch
{
	char dest_buf[DF_PATH_CAP];
	char line[DF_MESSAGE_CAP];
} project_scratch;

static project_outcome render_project_with_scratch(batch_ctx* ctx, dd_string project_path,
                                                   const df_movie_batch_options* options, dd_string output_folder,
                                                   df_array* written, const df_cancel* cancel, uint32_t cancel_gen,
                                                   df_movie_batch_progress_fn* progress, void* progress_ctx,
                                                   project_scratch* work)
{
	dd_string destination = df_string_empty();
	bool has_dest = false;

	if (options->mode != DF_MOVIE_BATCH_CHECK)
	{
		bool skipped = false;
		if (!choose_destination(ctx, project_path, output_folder, options->overwrite, written,
		                        dd_slice_of(work->dest_buf, sizeof work->dest_buf), &destination, &skipped))
		{
			return skipped ? OUTCOME_SKIPPED : OUTCOME_FAILED;
		}
		has_dest = true;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 64u * 1024u);
	const dd_string text = read_project_text(project_path, &scratch);
	if (text.len == 0)
	{
		dd_arena_free(&scratch);
		return report_failed(ctx, df_cs("the project file could not be read"));
	}

	df_movie_load_result loaded;
	df_movie_load_result_init(&loaded);
	const dd_status load_status = df_read_dfv(text, sys_path_folder(project_path), &loaded);
	dd_arena_free(&scratch);
	if (load_status != DD_OK)
	{
		df_movie_load_result_free(&loaded);
		return report_failed(ctx, dd_status_name(load_status));
	}

	char* const line = work->line;
	const size_t line_cap = sizeof work->line;
	(void)snprintf(line, line_cap, "  read      %zu items", loaded.clips.count);
	print_cstr(ctx, line);

	/* A line that could not be read is a line of the movie its writer meant, so the movie is not made
	   without it: each is named, with its number, for whoever wrote it to put right. */
	for (size_t i = 0; i < loaded.problems.count; ++i)
	{
		const df_movie_load_problem* prob = (const df_movie_load_problem*)df_array_at(&loaded.problems, i);
		if (ctx->report != NULL)
		{
			df_movie_line_problem* dst = (df_movie_line_problem*)df_array_push(&ctx->report->unreadable_lines);
			if (dst != NULL)
			{
				dst->line = prob->line;
				dst->reason = arena_copy_str(ctx->arena, prob->reason);
			}
		}
		if (i < MAX_LISTED_PATHS)
		{
			(void)snprintf(line, line_cap, "  line %-5" PRId32 "%.*s", prob->line, (int)prob->reason.len,
			               (const char*)prob->reason.p);
			print_cstr(ctx, line);
		}
	}

	if (loaded.problems.count > MAX_LISTED_PATHS)
	{
		(void)snprintf(line, line_cap, "  line      and %zu more", loaded.problems.count - MAX_LISTED_PATHS);
		print_cstr(ctx, line);
	}

	if (loaded.status != DF_MOVIE_LOAD_OK || loaded.problems.count > 0)
	{
		char msg[128];
		if (loaded.status != DF_MOVIE_LOAD_OK)
		{
			(void)snprintf(msg, sizeof msg, "this is not a project Movie can read");
		}
		else
		{
			(void)snprintf(msg, sizeof msg, "%zu line%s of the project could not be read", loaded.problems.count,
			               loaded.problems.count == 1 ? "" : "s");
		}
		df_movie_load_result_free(&loaded);
		return report_failed(ctx, df_cs(msg));
	}

	df_array probes;
	df_array missing;
	df_array unreadable;
	df_array unique_files;
	df_array clips;
	df_array_init(&probes, sizeof(source_probe_entry));
	df_array_init(&missing, sizeof(dd_string));
	df_array_init(&unreadable, sizeof(dd_string));
	df_array_init(&unique_files, sizeof(dd_string));
	df_array_init(&clips, sizeof(df_movie_clip));
	(void)df_array_copy(&clips, &loaded.clips);

	for (size_t i = 0; i < clips.count; ++i)
	{
		df_movie_clip* clip = (df_movie_clip*)df_array_at(&clips, i);
		if (clip->is_text)
		{
			continue;
		}

		if (!path_list_contains(&unique_files, clip->path))
		{
			dd_string* slot = (dd_string*)df_array_push(&unique_files);
			if (slot != NULL)
			{
				*slot = clip->path;
			}
		}

		const source_probe_entry* found = NULL;
		for (size_t j = 0; j < probes.count; ++j)
		{
			const source_probe_entry* e = (const source_probe_entry*)df_array_at(&probes, j);
			if (e->song == clip->song && df_text_ieq(e->path, clip->path))
			{
				found = e;
				break;
			}
		}

		if (found == NULL)
		{
			const df_movie_probe_result probe = df_probe_movie_source(clip->path, clip->song);
			if (!probe.found && !path_list_contains(&missing, clip->path) &&
			    !path_list_contains(&unreadable, clip->path))
			{
				df_array* target = path_exists(clip->path) ? &unreadable : &missing;
				dd_string* slot = (dd_string*)df_array_push(target);
				if (slot != NULL)
				{
					*slot = clip->path;
				}
			}

			source_probe_entry* added = (source_probe_entry*)df_array_push(&probes);
			if (added != NULL)
			{
				added->path = clip->path;
				added->song = clip->song;
				added->probe = probe;
				found = added;
			}

			if (probes.count % PROBE_REPORT_INTERVAL == 0)
			{
				(void)snprintf(line, line_cap, "  probing   %zu sources", probes.count);
				print_cstr(ctx, line);
			}
		}

		if (found != NULL)
		{
			*clip = df_apply_movie_probe(*clip, &found->probe);
		}
	}

	const size_t file_count = unique_files.count;
	(void)snprintf(line, line_cap, "  sources   %zu files: %zu usable, %zu missing, %zu unreadable", file_count,
	               file_count - missing.count - unreadable.count, missing.count, unreadable.count);
	print_cstr(ctx, line);
	print_paths(ctx, "missing", &missing);
	print_paths(ctx, "unreadable", &unreadable);
	if (ctx->report != NULL)
	{
		for (size_t i = 0; i < missing.count; ++i)
		{
			push_report_str(ctx, &ctx->report->missing, *(const dd_string*)df_array_at(&missing, i));
		}
		for (size_t i = 0; i < unreadable.count; ++i)
		{
			push_report_str(ctx, &ctx->report->unreadable, *(const dd_string*)df_array_at(&unreadable, i));
		}
	}

	/* Each sound file once, and by the rule the view's probe follows. */
	df_array sounds;
	df_array sounds_missing;
	df_array sounds_unreadable;
	df_array_init(&sounds, sizeof(sound_probe_entry));
	df_array_init(&sounds_missing, sizeof(dd_string));
	df_array_init(&sounds_unreadable, sizeof(dd_string));

	for (size_t i = 0; i < clips.count; ++i)
	{
		df_movie_clip* clip = (df_movie_clip*)df_array_at(&clips, i);
		if (!df_movie_clip_has_sound_file(clip))
		{
			continue;
		}

		const sound_probe_entry* found = NULL;
		for (size_t j = 0; j < sounds.count; ++j)
		{
			const sound_probe_entry* e = (const sound_probe_entry*)df_array_at(&sounds, j);
			if (df_text_ieq(e->path, clip->sound_file))
			{
				found = e;
				break;
			}
		}

		if (found == NULL)
		{
			const df_movie_sound_probe probe = df_probe_movie_sound(clip->sound_file);
			if (!probe.found)
			{
				df_array* target = path_exists(clip->sound_file) ? &sounds_unreadable : &sounds_missing;
				if (!path_list_contains(target, clip->sound_file))
				{
					dd_string* slot = (dd_string*)df_array_push(target);
					if (slot != NULL)
					{
						*slot = clip->sound_file;
					}
				}
			}

			sound_probe_entry* added = (sound_probe_entry*)df_array_push(&sounds);
			if (added != NULL)
			{
				added->path = clip->sound_file;
				added->probe = probe;
				found = added;
			}
		}

		if (found != NULL)
		{
			*clip = df_apply_movie_sound_probe(*clip, &found->probe);
		}
	}

	if (sounds.count > 0)
	{
		(void)snprintf(line, line_cap, "  sounds    %zu files: %zu usable, %zu missing, %zu unreadable", sounds.count,
		               sounds.count - sounds_missing.count - sounds_unreadable.count, sounds_missing.count,
		               sounds_unreadable.count);
		print_cstr(ctx, line);
		print_paths(ctx, "missing", &sounds_missing);
		print_paths(ctx, "unreadable", &sounds_unreadable);
		if (ctx->report != NULL)
		{
			for (size_t i = 0; i < sounds_missing.count; ++i)
			{
				push_report_str(ctx, &ctx->report->sounds_missing, *(const dd_string*)df_array_at(&sounds_missing, i));
			}
			for (size_t i = 0; i < sounds_unreadable.count; ++i)
			{
				push_report_str(ctx, &ctx->report->sounds_unreadable,
				                *(const dd_string*)df_array_at(&sounds_unreadable, i));
			}
		}
	}

	print_clip_warnings(ctx, &clips, &loaded.clips, line, line_cap);

	prepared_movie movie = prepare_movie(ctx, &clips, project_path, loaded.kind, options->skip_missing);

	df_array_free(&sounds);
	df_array_free(&sounds_missing);
	df_array_free(&sounds_unreadable);
	df_array_free(&probes);
	df_array_free(&missing);
	df_array_free(&unreadable);
	df_array_free(&unique_files);
	df_array_free(&clips);

	if (!movie.ready)
	{
		df_array_free(&movie.clips);
		df_movie_load_result_free(&loaded);
		return OUTCOME_FAILED;
	}

	if (options->mode == DF_MOVIE_BATCH_CHECK || !has_dest)
	{
		df_array_free(&movie.clips);
		df_movie_load_result_free(&loaded);
		print_cstr(ctx, "  ready     every clip has a usable source");
		return OUTCOME_READY;
	}

	df_movie_render_request request;
	memset(&request, 0, sizeof request);
	request.clips = (df_movie_clip_view){(const df_movie_clip*)movie.clips.p, movie.clips.count};
	request.output = movie.output;
	request.kind = movie.kind;
	request.path = destination;
	request.fail_if_exists = !options->overwrite;

	df_movie_render_control control;
	df_movie_render_control_init(&control);
	const uint64_t started_ms = df_now_ms();

	(void)snprintf(line, line_cap, "  render    %.*s", (int)destination.len, (const char*)destination.p);
	print_cstr(ctx, line);

	batch_render_progress_ctx pctx;
	memset(&pctx, 0, sizeof pctx);
	pctx.bctx = ctx;
	pctx.progress = progress;
	pctx.progress_ctx = progress_ctx;
	pctx.cancel = cancel;
	pctx.cancel_gen = cancel_gen;
	pctx.control = &control;
	pctx.started_ms = started_ms;
	pctx.reported = 0;

	const df_movie_render_result res = df_render_movie_to_file(&request, on_batch_render_progress, &pctx, cancel,
	                                                           cancel_gen, &control);
	df_array_free(&movie.clips);
	/* The clips' text still refers to the loaded project's arena. */
	df_movie_load_result_free(&loaded);

	if (!res.ok)
	{
		const bool cancelled = cancel != NULL && df_cancelled(cancel, cancel_gen);
		const dd_string reason = cancelled ? df_cs("the render was cancelled") : render_failure(&res);
		(void)report_failed(ctx, reason);

		print_frame_failure(ctx, &res, line, line_cap);
		return OUTCOME_FAILED;
	}

	const dd_string saved_dest = df_intern(destination);
	dd_string* wslot = (dd_string*)df_array_push(written);
	if (wslot != NULL)
	{
		*wslot = saved_dest;
	}
	if (ctx->report != NULL)
	{
		ctx->report->movie = arena_copy_str(ctx->arena, destination);
	}

	const double took = (double)(df_now_ms() - started_ms) / 1000.0;
	char mov_dur_buf[32];
	char took_buf[32];
	const dd_string mov_dur = format_duration(movie.duration,
	                                          dd_slice_u8_make((uint8_t*)mov_dur_buf, sizeof mov_dur_buf));
	const dd_string took_dur = format_duration(took, dd_slice_u8_make((uint8_t*)took_buf, sizeof took_buf));
	(void)snprintf(line, line_cap, "  rendered  %.*s of movie in %.*s (%.1fx real time)", (int)mov_dur.len,
	               (const char*)mov_dur.p, (int)took_dur.len, (const char*)took_dur.p,
	               took > 0.0 ? movie.duration / took : 0.0);
	print_cstr(ctx, line);
	return OUTCOME_RENDERED;
}

/* One project: rendered, or checked as the render would find it. */
static project_outcome render_project(batch_ctx* ctx, dd_string project_path, const df_movie_batch_options* options,
                                      dd_string output_folder, df_array* written, const df_cancel* cancel,
                                      uint32_t cancel_gen, df_movie_batch_progress_fn* progress, void* progress_ctx)
{
	const dd_allocator* alloc = df_alloc();
	project_scratch* const work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		return report_failed(ctx, df_cs("no memory for the project workspace"));
	}
	const project_outcome outcome = render_project_with_scratch(ctx, project_path, options, output_folder, written,
	                                                            cancel, cancel_gen, progress, progress_ctx, work);
	dd_free(alloc, work, sizeof *work);
	return outcome;
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

void df_movie_batch_report_init(df_movie_batch_report* self)
{
	memset(self, 0, sizeof *self);
	df_array_init(&self->projects, sizeof(df_movie_project_report));
	dd_arena_init_growable(&self->arena, df_alloc(), 16u * 1024u);
}

void df_movie_batch_report_free(df_movie_batch_report* self)
{
	if (self == NULL)
	{
		return;
	}
	for (size_t i = 0; i < self->projects.count; ++i)
	{
		df_movie_project_report* p = (df_movie_project_report*)df_array_at(&self->projects, i);
		df_array_free(&p->reasons);
		df_array_free(&p->unreadable_lines);
		df_array_free(&p->missing);
		df_array_free(&p->unreadable);
		df_array_free(&p->sounds_missing);
		df_array_free(&p->sounds_unreadable);
		df_array_free(&p->warnings);
	}
	df_array_free(&self->projects);
	dd_arena_free(&self->arena);
	memset(self, 0, sizeof *self);
}

static void write_json_report(const df_movie_batch_report* report, dd_slice_u8 storage, txt_json_writer* w)
{
	txt_json_writer_init(w, storage);
	txt_json_writer_object(w);
	txt_json_writer_member_boolean(w, df_cs("succeeded"), report->succeeded);
	if (report->failure.len > 0)
	{
		txt_json_writer_member_text(w, df_cs("failure"), report->failure);
	}
	txt_json_writer_key(w, df_cs("projects"));
	txt_json_writer_array(w);

	for (size_t i = 0; i < report->projects.count; ++i)
	{
		const df_movie_project_report* p = (const df_movie_project_report*)df_array_at(&report->projects, i);
		txt_json_writer_object(w);
		txt_json_writer_member_text(w, df_cs("project"), p->project);
		txt_json_writer_member_text(w, df_cs("outcome"), p->outcome);

		txt_json_writer_key(w, df_cs("reasons"));
		txt_json_writer_array(w);
		for (size_t j = 0; j < p->reasons.count; ++j)
		{
			txt_json_writer_text(w, *(const dd_string*)df_array_at(&p->reasons, j));
		}
		txt_json_writer_end_array(w);

		txt_json_writer_key(w, df_cs("unreadable_lines"));
		txt_json_writer_array(w);
		for (size_t j = 0; j < p->unreadable_lines.count; ++j)
		{
			const df_movie_line_problem* lp = (const df_movie_line_problem*)df_array_at(&p->unreadable_lines, j);
			txt_json_writer_object(w);
			txt_json_writer_member_integer(w, df_cs("line"), (int64_t)lp->line);
			txt_json_writer_member_text(w, df_cs("reason"), lp->reason);
			txt_json_writer_end_object(w);
		}
		txt_json_writer_end_array(w);

		txt_json_writer_member_integer(w, df_cs("videos"), (int64_t)p->videos);
		txt_json_writer_member_integer(w, df_cs("photos"), (int64_t)p->photos);
		txt_json_writer_member_integer(w, df_cs("audio"), (int64_t)p->audio);
		txt_json_writer_member_integer(w, df_cs("text_screens"), (int64_t)p->text_screens);
		txt_json_writer_member_integer(w, df_cs("captions"), (int64_t)p->captions);
		txt_json_writer_member_integer(w, df_cs("stabilize"), (int64_t)p->stabilize);
		txt_json_writer_member_boolean(w, df_cs("youtube_short"), p->youtube_short);
		txt_json_writer_member_number(w, df_cs("seconds"), p->seconds);
		txt_json_writer_member_integer(w, df_cs("width"), (int64_t)p->size.width);
		txt_json_writer_member_integer(w, df_cs("height"), (int64_t)p->size.height);
		txt_json_writer_member_integer(w, df_cs("frame_rate"), (int64_t)p->frame_rate);

		const dd_string path_keys[4] = {df_cs("missing"), df_cs("unreadable"), df_cs("sounds_missing"),
		                                df_cs("sounds_unreadable")};
		const df_array* path_arrs[4] = {&p->missing, &p->unreadable, &p->sounds_missing, &p->sounds_unreadable};
		for (size_t k = 0; k < 4; ++k)
		{
			txt_json_writer_key(w, path_keys[k]);
			txt_json_writer_array(w);
			for (size_t j = 0; j < path_arrs[k]->count; ++j)
			{
				txt_json_writer_text(w, *(const dd_string*)df_array_at(path_arrs[k], j));
			}
			txt_json_writer_end_array(w);
		}

		txt_json_writer_key(w, df_cs("warnings"));
		txt_json_writer_array(w);
		for (size_t j = 0; j < p->warnings.count; ++j)
		{
			txt_json_writer_text(w, *(const dd_string*)df_array_at(&p->warnings, j));
		}
		txt_json_writer_end_array(w);

		if (p->movie.len > 0)
		{
			txt_json_writer_member_text(w, df_cs("movie"), p->movie);
		}
		txt_json_writer_end_object(w);
	}

	txt_json_writer_end_array(w);
	txt_json_writer_end_object(w);
}

dd_status df_format_movie_batch_report(const df_movie_batch_report* report, dd_arena* arena, dd_string* out)
{
	if (report == NULL || arena == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	txt_json_writer w;
	write_json_report(report, dd_slice_u8_make(NULL, 0u), &w);
	const size_t needed = txt_json_writer_length(&w);

	uint8_t* buf = (uint8_t*)dd_arena_alloc(arena, needed + 1u, 1u);
	if (buf == NULL)
	{
		return DD_NO_MEMORY;
	}

	write_json_report(report, dd_slice_u8_make(buf, needed + 1u), &w);
	const dd_status st = txt_json_writer_finish(&w, out);
	if (st == DD_OK && out->len <= needed)
	{
		buf[out->len] = '\0';
	}
	return st;
}

bool df_movie_batch_test_project_is_skipped(dd_string project, const df_movie_batch_options* options)
{
	df_movie_batch_report rep;
	df_movie_batch_report_init(&rep);
	df_movie_project_report* pr = (df_movie_project_report*)df_array_push(&rep.projects);
	if (pr == NULL)
	{
		df_movie_batch_report_free(&rep);
		return false;
	}
	df_array_init(&pr->reasons, sizeof(dd_string));
	df_array_init(&pr->unreadable_lines, sizeof(df_movie_line_problem));
	df_array_init(&pr->missing, sizeof(dd_string));
	df_array_init(&pr->unreadable, sizeof(dd_string));
	df_array_init(&pr->sounds_missing, sizeof(dd_string));
	df_array_init(&pr->sounds_unreadable, sizeof(dd_string));
	df_array_init(&pr->warnings, sizeof(dd_string));

	batch_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.report = pr;
	ctx.arena = &rep.arena;

	df_array written;
	df_array_init(&written, sizeof(dd_string));
	const project_outcome out = render_project(&ctx, project, options, options->output, &written, NULL, 0u, NULL, NULL);
	df_array_free(&written);
	df_movie_batch_report_free(&rep);
	return out == OUTCOME_SKIPPED;
}

bool df_movie_batch_test_project_is_ready(dd_string project, bool skip_missing)
{
	df_movie_batch_report rep;
	df_movie_batch_report_init(&rep);
	df_movie_project_report* pr = (df_movie_project_report*)df_array_push(&rep.projects);
	if (pr == NULL)
	{
		df_movie_batch_report_free(&rep);
		return false;
	}
	df_array_init(&pr->reasons, sizeof(dd_string));
	df_array_init(&pr->unreadable_lines, sizeof(df_movie_line_problem));
	df_array_init(&pr->missing, sizeof(dd_string));
	df_array_init(&pr->unreadable, sizeof(dd_string));
	df_array_init(&pr->sounds_missing, sizeof(dd_string));
	df_array_init(&pr->sounds_unreadable, sizeof(dd_string));
	df_array_init(&pr->warnings, sizeof(dd_string));

	batch_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.report = pr;
	ctx.arena = &rep.arena;

	df_movie_batch_options options;
	memset(&options, 0, sizeof options);
	options.mode = DF_MOVIE_BATCH_CHECK;
	options.skip_missing = skip_missing;

	df_array written;
	df_array_init(&written, sizeof(dd_string));
	const project_outcome out = render_project(&ctx, project, &options, df_string_empty(), &written, NULL, 0u, NULL,
	                                           NULL);
	df_array_free(&written);
	df_movie_batch_report_free(&rep);
	return out == OUTCOME_READY;
}

typedef struct batch_step_ctx
{
	df_movie_batch_progress_fn* progress;
	void* progress_ctx;
	size_t index;
	double count;
} batch_step_ctx;

static void on_batch_step(void* raw_ctx, double fraction)
{
	const batch_step_ctx* s = (const batch_step_ctx*)raw_ctx;
	if (s->progress != NULL)
	{
		const double clamped = df_clamp_f64(fraction, 0.0, 1.0);
		s->progress(s->progress_ctx, ((double)s->index + clamped) / s->count);
	}
}

static int32_t cmp_project_names(void* unused, const void* a, const void* b)
{
	(void)unused;
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	return txt_icmp(sys_path_file_name(*sa), sys_path_file_name(*sb));
}

static dd_status refuse_batch(const batch_ctx* ctx, const char* tool, dd_string failure, df_movie_batch_report* out)
{
	out->failure = arena_copy_str(&out->arena, failure);
	char line[DF_MESSAGE_CAP];
	(void)snprintf(line, sizeof line, "%s: %.*s", tool, (int)failure.len, (const char*)failure.p);
	print_cstr(ctx, line);
	return DD_OK;
}

static dd_status gather_folder_projects(dd_string folder, df_array* projects, dd_arena* arena)
{
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(folder, &it, NULL) == DD_OK)
	{
		sys_dir_entry entries[BATCH_DIR_BATCH];
		uint8_t* names_buf = dd_alloc(df_alloc(), BATCH_DIR_BATCH * DF_NAME_CAP);
		if (names_buf == NULL)
		{
			sys_dir_close(&it);
			return DD_NO_MEMORY;
		}
		size_t count = 0;

		while (sys_dir_next(&it, (sys_dir_entries){entries, BATCH_DIR_BATCH},
		                    dd_slice_u8_make(names_buf, BATCH_DIR_BATCH * DF_NAME_CAP), &count, NULL) == DD_OK &&
		       count > 0)
		{
			for (size_t i = 0; i < count; ++i)
			{
				if (entries[i].info.kind != SYS_KIND_FILE)
				{
					continue;
				}
				char full_buf[DF_PATH_CAP];
				const dd_string full = combine_path(dd_slice_u8_make((uint8_t*)full_buf, sizeof full_buf), folder,
				                                    entries[i].name, NULL);
				if (full.len > 0 && has_extension(full, ".dfv"))
				{
					dd_string* slot = (dd_string*)df_array_push(projects);
					if (slot != NULL)
					{
						*slot = arena_copy_str(arena, full);
					}
				}
			}
		}
		dd_free(df_alloc(), names_buf, BATCH_DIR_BATCH * DF_NAME_CAP);
		sys_dir_close(&it);
	}
	return DD_OK;
}

dd_status df_run_movie_batch(const df_movie_batch_options* options, df_movie_batch_print_fn* print, void* print_ctx,
                             const df_cancel* cancel, uint32_t cancel_gen, df_movie_batch_progress_fn* progress,
                             void* progress_ctx, df_movie_batch_report* out)
{
	if (options == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	df_load_file_types();
	df_movie_batch_report_init(out);

	batch_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.print = print;
	ctx.print_ctx = print_ctx;
	ctx.arena = &out->arena;

	const df_movie_batch_mode mode = options->mode;
	const char* tool = mode == DF_MOVIE_BATCH_RENDER ? "movie_render" : "movie_check";
	char line[DF_MESSAGE_CAP];

	if (!is_full_path(options->projects))
	{
		(void)snprintf(line, sizeof line, "give the full path of a project or of a folder of projects: %.*s",
		               (int)options->projects.len, (const char*)options->projects.p);
		return refuse_batch(&ctx, tool, df_cs(line), out);
	}

	df_array projects;
	df_array_init(&projects, sizeof(dd_string));

	if (folder_exists(options->projects))
	{
		const dd_status discovered = gather_folder_projects(options->projects, &projects, &out->arena);
		if (discovered != DD_OK)
		{
			df_array_free(&projects);
			return refuse_batch(&ctx, tool, dd_status_name(discovered), out);
		}

		(void)df_array_sort(&projects, cmp_project_names, NULL);
	}
	else
	{
		if (!path_exists(options->projects))
		{
			df_array_free(&projects);
			(void)snprintf(line, sizeof line, "no project or folder at %.*s", (int)options->projects.len,
			               (const char*)options->projects.p);
			return refuse_batch(&ctx, tool, df_cs(line), out);
		}
		if (!has_extension(options->projects, ".dfv"))
		{
			df_array_free(&projects);
			(void)snprintf(line, sizeof line, "%.*s is not a .dfv project", (int)options->projects.len,
			               (const char*)options->projects.p);
			return refuse_batch(&ctx, tool, df_cs(line), out);
		}
		dd_string* slot = (dd_string*)df_array_push(&projects);
		if (slot != NULL)
		{
			*slot = arena_copy_str(&out->arena, options->projects);
		}
	}

	if (projects.count == 0)
	{
		df_array_free(&projects);
		(void)snprintf(line, sizeof line, "no .dfv projects in %.*s", (int)options->projects.len,
		               (const char*)options->projects.p);
		return refuse_batch(&ctx, tool, df_cs(line), out);
	}

	dd_string output_folder = df_string_empty();
	if (options->output.len > 0)
	{
		if (!is_full_path(options->output))
		{
			df_array_free(&projects);
			(void)snprintf(line, sizeof line, "give the full path of the output folder: %.*s", (int)options->output.len,
			               (const char*)options->output.p);
			return refuse_batch(&ctx, tool, df_cs(line), out);
		}

		output_folder = arena_copy_str(&out->arena, options->output);
		if (mode != DF_MOVIE_BATCH_CHECK && !folder_exists(output_folder))
		{
			dd_error err;
			memset(&err, 0, sizeof err);
			if (create_folder_recursive(output_folder, &err) != DD_OK)
			{
				df_array_free(&projects);
				(void)snprintf(line, sizeof line, "could not create %.*s: %s", (int)output_folder.len,
				               (const char*)output_folder.p, err.text);
				return refuse_batch(&ctx, tool, df_cs(line), out);
			}
		}
	}

	/* Absent rather than failing per project: no project could render, so none is attempted. */
	if (mode == DF_MOVIE_BATCH_RENDER && !df_can_write_movies())
	{
		df_array_free(&projects);
		return refuse_batch(&ctx, tool, df_cs("this system has no movie encoder, so nothing can be rendered"), out);
	}

	(void)snprintf(line, sizeof line, "%s: %zu project%s", tool, projects.count, projects.count == 1 ? "" : "s");
	print_cstr(&ctx, line);

	if (mode != DF_MOVIE_BATCH_CHECK)
	{
		const char* dest_desc = output_folder.len == 0 ? "beside each project" : (const char*)output_folder.p;
		(void)snprintf(line, sizeof line, "  output    %s%s", dest_desc,
		               options->overwrite ? ", replacing what is there" : "");
		print_cstr(&ctx, line);
	}

	if (options->skip_missing)
	{
		print_cstr(&ctx, "  skipping  clips whose source cannot be used");
	}

	df_array written;
	df_array_init(&written, sizeof(dd_string));
	size_t outcomes[4] = {0, 0, 0, 0};
	const double count = (double)projects.count;

	for (size_t i = 0; i < projects.count; ++i)
	{
		const dd_string proj_path = *(const dd_string*)df_array_at(&projects, i);
		print_cstr(&ctx, "");
		(void)snprintf(line, sizeof line, "[%zu/%zu] %.*s", i + 1u, projects.count, (int)proj_path.len,
		               (const char*)proj_path.p);
		print_cstr(&ctx, line);

		df_movie_project_report* pr = (df_movie_project_report*)df_array_push(&out->projects);
		if (pr == NULL)
		{
			break;
		}
		memset(pr, 0, sizeof *pr);
		pr->project = proj_path;
		df_array_init(&pr->reasons, sizeof(dd_string));
		df_array_init(&pr->unreadable_lines, sizeof(df_movie_line_problem));
		df_array_init(&pr->missing, sizeof(dd_string));
		df_array_init(&pr->unreadable, sizeof(dd_string));
		df_array_init(&pr->sounds_missing, sizeof(dd_string));
		df_array_init(&pr->sounds_unreadable, sizeof(dd_string));
		df_array_init(&pr->warnings, sizeof(dd_string));

		ctx.report = pr;
		project_outcome outcome = OUTCOME_FAILED;

		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			push_report_str(&ctx, &pr->reasons, df_cs("the batch was cancelled before this project"));
		}
		else
		{
			batch_step_ctx step_ctx;
			step_ctx.progress = progress;
			step_ctx.progress_ctx = progress_ctx;
			step_ctx.index = i;
			step_ctx.count = count;

			outcome = render_project(&ctx, proj_path, options, output_folder, &written, cancel, cancel_gen,
			                         on_batch_step, &step_ctx);
		}

		ctx.report = NULL;
		switch (outcome)
		{
		case OUTCOME_READY: pr->outcome = arena_copy_str(&out->arena, df_cs("ready")); break;
		case OUTCOME_RENDERED: pr->outcome = arena_copy_str(&out->arena, df_cs("rendered")); break;
		case OUTCOME_SKIPPED: pr->outcome = arena_copy_str(&out->arena, df_cs("skipped")); break;
		case OUTCOME_FAILED: pr->outcome = arena_copy_str(&out->arena, df_cs("failed")); break;
		}
		outcomes[outcome] += 1u;

		if (progress != NULL)
		{
			progress(progress_ctx, (double)(i + 1u) / count);
		}
	}

	df_array_free(&written);
	df_array_free(&projects);

	print_cstr(&ctx, "");

	const size_t total = out->projects.count;
	const size_t failed = outcomes[OUTCOME_FAILED];

	if (mode == DF_MOVIE_BATCH_RENDER)
	{
		(void)snprintf(line, sizeof line, "%zu project%s: %zu rendered, %zu skipped, %zu failed", total,
		               total == 1 ? "" : "s", outcomes[OUTCOME_RENDERED], outcomes[OUTCOME_SKIPPED], failed);
	}
	else
	{
		(void)snprintf(line, sizeof line, "%zu project%s: %zu ready to render, %zu not", total, total == 1 ? "" : "s",
		               outcomes[OUTCOME_READY], failed);
	}
	print_cstr(&ctx, line);

	out->succeeded = failed == 0;
	return DD_OK;
}
