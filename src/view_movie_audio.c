// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Draws Movie's audio clips. A SID tune or a tracker module is its monitor, drawn from a display of its own
// whose clock is the frame's moment; any other audio file is the visualizer's bars, fed from its decoded sound,
// beside its cover art. Each frame is laid out under the file's title, on a landscape frame or a Short's upright one,
// and drawn by the software renderer, whose text engine belongs to the worker drawing. SID tunes are shared, one
// render per tune of a file, by every reader of their pictures and sound.

#include "view_movie_audio.h"

#include "app.h"
#include "app_commands.h"
#include "app_text.h"
#include "av_sid.h"
#include "av_tracker.h"
#include "av_visualizer.h"
#include "files.h"
#include "model_display.h"
#include "ui_elements.h"
#include "ui_music.h"
#include "ui_sid.h"
#include "ui_tracker.h"

#include "lib64/roms.h"
#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* How large a frame's text and panels are on a 1080-line frame, against a window at 100%: a movie is watched
   from further away than a window is read. */
static const double UI_SCALE_AT_1080 = 1.5;

/* The smallest frame drawn. One asked for smaller - a tile of the strip - is drawn at this size and shrunk,
   because panels and text drawn a tenth of their size are not a picture of anything. */
static const ld_size LEAST_DRAWN_EXTENT = {640, 360};

/* An upright frame is a Short's, which fills a phone's screen, and so does its picture: inside a margin this part of
   the frame's width all round, with a SID monitor drawn as large as that holds, its voices stacked beside its register
   grid. YouTube lays its title and buttons over it as over a video's picture; only the movie's words keep clear of
   them. */
static const double UPRIGHT_MARGIN = 0.025;

/* A Short is watched on a phone, so the title and byline over its picture are this much larger than a movie's. */
static const double UPRIGHT_CAPTION_SCALE = 1.3;

/* The rate a clip's pictures move at in a Short: a SID tune's play routine runs once a frame of the machine it was
   written for - 312 lines of 63 cycles at the PAL clock, 263 of 65 at the NTSC one - and a tracker module steps at
   the 50 a second of the Amiga it came from. */
static const double SID_PAL_PICTURE_RATE = 985248.0 / (63.0 * 312.0);
static const double SID_NTSC_PICTURE_RATE = 1022727.0 / (65.0 * 263.0);
static const double TRACKER_PICTURE_RATE = 50.0;

/* The bars hear this much of the sound before a frame that does not follow the last, so they stand where
   playing would have left them. */
static const double BARS_WARM_UP_SECONDS = 0.5;
/* The steps the bars move in between two frames, as the display steps them for every present. */
static const double BARS_STEP_SECONDS = 1.0 / 60.0;
/* The sound the bars hear, decoded this much at a time. */
static const double BARS_WINDOW_SECONDS = 12.0;
/* How far past a frame the bars must have heard: the visualizer looks a little ahead of the moment it shows. */
static const double BARS_LEAD_SECONDS = 0.05;

enum
{
	BARS_SAMPLE_RATE = 48000,
	DEFAULT_FONT_SIZE = 13,
	AUDIO_TITLE_CAP = 512,
	AUDIO_BYLINE_CAP = 1024
};

static const dd_string PART_SEPARATOR = DD_STR(" \xC2\xB7 ");

typedef enum movie_audio_kind
{
	MOVIE_AUDIO_KIND_OTHER = 0,
	MOVIE_AUDIO_KIND_SID = 1,
	MOVIE_AUDIO_KIND_TRACKER = 2
} movie_audio_kind;

/* ---- Shared SID renders -------------------------------------------------------------------------------------- */

typedef struct sid_render_entry
{
	dd_string path; /* interned */
	uint64_t size;
	int64_t modified;
	int32_t song;
	df_av_sid_render* render; /* retained */
} sid_render_entry;

static sys_mutex g_sid_renders_mutex;
static df_array g_sid_renders;
static bool g_sid_renders_init = false;

static bool is_sid_tune(dd_string path)
{
	const df_file_type* type = df_files_file_type_from_name(path);
	return type != NULL && df_file_type_has_trait(type, DF_FILE_TRAIT_SID_TUNE);
}

static dd_string path_extension_no_dot(dd_string path)
{
	dd_string ext = sys_path_extension(path);
	if (ext.len > 0 && ext.p[0] == '.')
	{
		ext.p += 1;
		ext.len -= 1;
	}
	return ext;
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

static bool sid_find_length_file(dd_string path, int32_t song, c64_sid_length* out)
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
		return false;
	}

	const dd_file_reader reader = sys_file_reader(&file);
	const c64_roms roms = c64_roms_builtin();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 256u * 1024u);
	const uint32_t u_song = song > 0 ? (uint32_t)song : 0u;

	const dd_status st = c64_sid_find_length(NULL, &reader, u_song, &roms, NULL, &scratch, out);
	dd_arena_free(&scratch);
	sys_file_close(&file);
	return st == DD_OK;
}

static bool sid_load_render_file(df_av_sid_render* render, dd_string path)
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
		return false;
	}

	const dd_file_reader reader = sys_file_reader(&file);
	const dd_status st = c64_sid_render_load(df_av_sid_render_handle(render), &reader);
	sys_file_close(&file);
	return st == DD_OK;
}

/* The SID tunes Movie has open, one render for each tune of each file as it is. A tune only plays forward, so
   every reader of a clip - its pictures, the preview's sound and the render's - shares one, and a reader behind
   the others copies what they have played rather than playing the tune again from its start. Held until no
   external reader holds a reference (pruned when refs == 1). */
static df_av_sid_render* shared_sid_render(dd_string path, int32_t song)
{
	const dd_string interned = df_intern(path);
	sys_file_info info;
	memset(&info, 0, sizeof info);
	(void)sys_path_info(interned, &info, NULL);

	sys_mutex_lock_shared(&g_sid_renders_mutex);
	if (g_sid_renders_init)
	{
		for (size_t i = 0; i < g_sid_renders.count; ++i)
		{
			const sid_render_entry* e = (const sid_render_entry*)df_array_at(&g_sid_renders, i);
			if (e->size == info.size && e->modified == info.modified && e->song == song &&
			    dd_string_eq(e->path, interned))
			{
				df_av_sid_render* retained = e->render;
				(void)df_av_sid_render_retain(retained);
				sys_mutex_unlock_shared(&g_sid_renders_mutex);
				return retained;
			}
		}
	}
	sys_mutex_unlock_shared(&g_sid_renders_mutex);

	/* Scanned and loaded outside the lock: both read the file, and the scan runs the tune. */
	c64_sid_length length;
	memset(&length, 0, sizeof length);
	if (!sid_find_length_file(interned, song, &length))
	{
		return NULL;
	}

	df_av_sid_render* render = df_own_sid_render(interned, song, c64_sid_heard_seconds(length));
	if (render == NULL || !sid_load_render_file(render, interned))
	{
		df_av_sid_render_release(render);
		return NULL;
	}
	c64_sid_render_set_length(df_av_sid_render_handle(render), length);

	sys_mutex_lock_exclusive(&g_sid_renders_mutex);
	if (!g_sid_renders_init)
	{
		df_array_init(&g_sid_renders, sizeof(sid_render_entry));
		g_sid_renders_init = true;
	}

	/* Drop entries no external reader still holds (refs == 1 means only the map retains it). */
	for (size_t i = g_sid_renders.count; i > 0; --i)
	{
		sid_render_entry* e = (sid_render_entry*)df_array_at(&g_sid_renders, i - 1);
		if (!df_av_sid_render_is_shared(e->render))
		{
			df_av_sid_render_release(e->render);
			df_array_remove(&g_sid_renders, i - 1);
		}
	}

	for (size_t i = 0; i < g_sid_renders.count; ++i)
	{
		const sid_render_entry* e = (const sid_render_entry*)df_array_at(&g_sid_renders, i);
		if (e->size == info.size && e->modified == info.modified && e->song == song && dd_string_eq(e->path, interned))
		{
			df_av_sid_render* existing = e->render;
			(void)df_av_sid_render_retain(existing);
			sys_mutex_unlock_exclusive(&g_sid_renders_mutex);
			df_av_sid_render_release(render);
			return existing;
		}
	}

	sid_render_entry* added = (sid_render_entry*)df_array_push(&g_sid_renders);
	if (added != NULL)
	{
		added->path = interned;
		added->size = info.size;
		added->modified = info.modified;
		added->song = song;
		(void)df_av_sid_render_retain(render);
		added->render = render;
	}
	sys_mutex_unlock_exclusive(&g_sid_renders_mutex);
	return render;
}

void df_movie_audio_shutdown(void)
{
	sys_mutex_lock_exclusive(&g_sid_renders_mutex);
	if (g_sid_renders_init)
	{
		for (size_t i = 0; i < g_sid_renders.count; ++i)
		{
			sid_render_entry* e = (sid_render_entry*)df_array_at(&g_sid_renders, i);
			df_av_sid_render_release(e->render);
		}
		df_array_free(&g_sid_renders);
		g_sid_renders_init = false;
	}
	sys_mutex_unlock_exclusive(&g_sid_renders_mutex);
}

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

static dd_string join_parts(dd_slice_u8 out, dd_view_string parts)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	out.p[0] = '\0';
	bool first = true;

	for (size_t i = 0; i < parts.len; ++i)
	{
		const dd_string part = parts.p[i];
		if (part.len == 0)
		{
			continue;
		}
		if (!first)
		{
			(void)df_text_append(out, PART_SEPARATOR);
		}
		(void)df_text_append(out, part);
		first = false;
	}

	return df_text_of(dd_view_u8_make(out.p, out.len));
}

/* Cover art over the frame drawn beneath it: an opaque picture replaces what is there, one with an alpha
   channel is laid over it. */
static void blend_over(dd_image_slice canvas, dd_image_view art, ld_point at)
{
	const bool has_alpha = art.format == DD_PIXEL_BGRA8;
	const int32_t canvas_w = canvas.width;
	const int32_t canvas_h = canvas.height;
	const int32_t art_w = art.width;
	const int32_t art_h = art.height;

	for (int32_t y = 0; y < art_h; ++y)
	{
		const int32_t dst_y = at.y + y;
		if (dst_y < 0 || dst_y >= canvas_h)
		{
			continue;
		}

		const uint8_t* src_row = art.pixels + (size_t)y * (size_t)art.stride;
		uint8_t* dst_row = canvas.pixels + (size_t)dst_y * (size_t)canvas.stride;
		const int32_t x_start = at.x < 0 ? -at.x : 0;

		for (int32_t x = x_start; x < art_w && at.x + x < canvas_w; ++x)
		{
			uint32_t in = 0;
			memcpy(&in, src_row + (size_t)x * 4u, sizeof in);
			const uint32_t a = has_alpha ? (in >> 24u) : 255u;
			if (a == 0u)
			{
				continue;
			}

			const int32_t dst_x = at.x + x;
			uint32_t out = 0;
			memcpy(&out, dst_row + (size_t)dst_x * 4u, sizeof out);
			uint32_t result = UINT32_C(0xFF000000);

			for (uint32_t shift = 0; shift < 24u; shift += 8u)
			{
				const uint32_t s = (in >> shift) & 0xFFu;
				const uint32_t d = (out >> shift) & 0xFFu;
				result |= ((s * a + d * (255u - a) + 127u) / 255u) << shift;
			}

			memcpy(dst_row + (size_t)dst_x * 4u, &result, sizeof result);
		}
	}
}

/* ---- Audio frame generator ----------------------------------------------------------------------------------- */

struct df_movie_audio_frames
{
	dd_string path; /* interned */
	int32_t song;
	movie_audio_kind kind;
	bool opened;
	bool ok;

	char title[AUDIO_TITLE_CAP];
	char byline[AUDIO_BYLINE_CAP];

	/* A monitor's display, which no view shares, owned by this frame generator. */
	df_display_state* display;
	df_sid_monitor_state sid_monitor;
	df_tracker_monitor_state tracker_monitor;
	ld_rect monitor_bounds;

	df_av_sid_render* sid; /* retained */
	/* How far into the tune it has been played for this clip's frames. */
	uint64_t sid_reached;

	df_tracker_tune_render* tracker; /* retained */
	uint64_t tracker_next;
	bool tracker_placed;
	df_array tracker_scratch; /* float */

	/* Any other audio file: its cover art, at the size last drawn, and the bars with the sound they hear. */
	const df_encoded_image* art_image; /* retained */
	df_image* art;                     /* retained */
	ld_rect art_bounds;
	df_av_visualizer bars;
	df_array sound; /* int16_t */
	double sound_start;
	bool sound_read;
	bool sound_ends;
	/* How far the bars have heard, and the moment they stand at. */
	double heard;
	double shown;

	/* Software renderer state for this clip's worker. */
	draw_text_host text_host;
	bool has_text_host;
	draw_text_cache* text_cache;
	draw_atlas* atlas;
	dd_arena draw_arena;
	dd_arena_mark draw_arena_base;
	dd_arena scratch_arena;
	dd_arena_mark scratch_arena_base;
	dd_arena raster_scratch;
	df_image* canvas;
	df_av_scaler* scaler;

	/* The scale an upright frame of this size draws its SID monitor at, once searched for. */
	ld_size fill_extent;
	double fill_scale;
};

static bool ensure_renderer(df_movie_audio_frames* s)
{
	if (!s->has_text_host)
	{
		if (pf_native_text_host(&s->text_host) != DD_OK)
		{
			return false;
		}
		s->has_text_host = true;
	}

	if (s->text_cache == NULL)
	{
		draw_text_cache_config tcfg;
		memset(&tcfg, 0, sizeof tcfg);
		tcfg.fonts = 256;
		tcfg.entries = 1024;
		tcfg.arena_bytes = 256u * 1024u;
		tcfg.scratch_glyphs = 4096;
		tcfg.scratch_lines = 256;
		if (draw_text_cache_create(&s->text_host, &tcfg, df_alloc(), &s->text_cache) != DD_OK)
		{
			return false;
		}
	}

	if (s->atlas == NULL)
	{
		draw_atlas_config acfg;
		memset(&acfg, 0, sizeof acfg);
		acfg.initial_side = 512;
		acfg.max_side = 2048;
		acfg.colour_max_side = 512;
		acfg.max_glyph_side = 256;
		acfg.entries = 4096;
		if (draw_atlas_create(&s->text_host, &acfg, df_alloc(), &s->atlas) != DD_OK)
		{
			return false;
		}
	}

	if (s->scaler == NULL)
	{
		s->scaler = df_av_scaler_create();
		if (s->scaler == NULL)
		{
			return false;
		}
	}

	return true;
}

static bool frames_open(df_movie_audio_frames* s)
{
	if (s->opened)
	{
		return s->ok;
	}
	s->opened = true;

	switch (s->kind)
	{
	case MOVIE_AUDIO_KIND_SID:
	{
		s->sid = shared_sid_render(s->path, s->song);
		if (s->sid == NULL)
		{
			return false;
		}

		/* Which of the file's tunes it is, where it has more than one: the monitor shows no selector of its own. */
		const c64_sid_details details = c64_sid_render_details(df_av_sid_render_handle(s->sid));
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)s->title, sizeof s->title), df_cs(details.title));

		char track_buf[128];
		dd_string track_str = df_string_empty();
		if (details.songs > 1)
		{
			const dd_string track_label = df_tt(DF_T_PROP_NAME_TRACK);
			const int n = snprintf(track_buf, sizeof track_buf, "%.*s %u/%u", (int)track_label.len,
			                       (const char*)track_label.p, details.song, details.songs);
			if (n > 0)
			{
				track_str = dd_string_make((const uint8_t*)track_buf,
				                           (size_t)df_min_i32(n, (int32_t)(sizeof track_buf - 1)));
			}
		}

		const dd_string parts[3] = {df_cs(details.author), df_cs(details.released), track_str};
		(void)join_parts(dd_slice_u8_make((uint8_t*)s->byline, sizeof s->byline), (dd_view_string){parts, 3});

		s->display = (df_display_state*)dd_alloc(df_alloc(), sizeof *s->display);
		if (s->display == NULL)
		{
			return false;
		}
		memset(s->display, 0, sizeof *s->display);
		s->display->sid = s->sid;
		s->display->sid_mix.solo = -1;
		s->display->has_position_override = true;
		df_sid_monitor_init(&s->sid_monitor, s->display, false, false);
		break;
	}
	case MOVIE_AUDIO_KIND_TRACKER:
	{
		s->tracker = df_tracker_tune_render_create(s->path, NULL);
		if (s->tracker == NULL || !df_tracker_tune_render_load(s->tracker))
		{
			return false;
		}

		const df_tracker_tune_details* details = df_tracker_tune_render_details(s->tracker);
		if (details != NULL)
		{
			(void)df_text_copy(dd_slice_u8_make((uint8_t*)s->title, sizeof s->title), details->title);
			(void)df_text_copy(dd_slice_u8_make((uint8_t*)s->byline, sizeof s->byline), details->artist);
			df_tracker_tune_details_release(details);
		}

		s->display = (df_display_state*)dd_alloc(df_alloc(), sizeof *s->display);
		if (s->display == NULL)
		{
			return false;
		}
		memset(s->display, 0, sizeof *s->display);
		s->display->tracker = s->tracker;
		s->display->tracker_mix.solo = -1;
		s->display->tracker_follow = true;
		s->display->has_position_override = true;
		df_tracker_monitor_init(&s->tracker_monitor, s->display, false);
		break;
	}
	case MOVIE_AUDIO_KIND_OTHER:
	{
		df_av_format_decoder* decoder = df_av_format_decoder_create();
		if (decoder == NULL)
		{
			return false;
		}
		const bool opened = df_open_movie_audio(decoder, s->path, DF_MEDIA_INTENT_METADATA, 0);
		bool has_audio = false;
		if (opened)
		{
			df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
			has_audio = df_av_format_decoder_has_audio(decoder);
		}
		df_av_format_decoder_destroy(decoder);
		if (!opened || !has_audio)
		{
			return false;
		}

		/* The file's tags and cover, as the Items view shows them. */
		df_files ff;
		if (df_files_init(&ff) == DD_OK)
		{
			df_file_scan_result scanned = df_files_scan_file(&ff, s->path, true, df_files_file_type_from_name(s->path),
			                                                 df_string_empty(), (ld_size){512, 512},
			                                                 LF_SCAN_INTENT_INSPECT, true);
			if (scanned.success)
			{
				df_item_metadata md;
				memset(&md, 0, sizeof md);
				df_file_scan_result_to_props(&scanned, &md);

				const dd_string artist = df_interned_text(df_item_details_of(&md)->artist).len > 0
				                             ? df_interned_text(df_item_details_of(&md)->artist)
				                             : df_interned_text(df_item_details_of(&md)->album_artist);
				char year_buf[32];
				dd_string year_str = df_string_empty();
				if (md.year > 0)
				{
					const int yn = snprintf(year_buf, sizeof year_buf, "%" PRId32, md.year);
					if (yn > 0)
					{
						year_str = dd_string_make((const uint8_t*)year_buf, (size_t)yn);
					}
				}

				(void)df_text_copy(dd_slice_u8_make((uint8_t*)s->title, sizeof s->title), df_interned_text(md.title));
				const dd_string parts[3] = {artist, df_interned_text(df_item_details_of(&md)->album), year_str};
				(void)join_parts(dd_slice_u8_make((uint8_t*)s->byline, sizeof s->byline), (dd_view_string){parts, 3});

				if (scanned.cover_art != NULL)
				{
					s->art_image = df_encoded_image_retain(scanned.cover_art);
				}
			}
			df_file_scan_result_free(&scanned);
			df_files_free(&ff);
		}

		df_av_visualizer_init(&s->bars);
		break;
	}
	}

	if (s->title[0] == '\0')
	{
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)s->title, sizeof s->title), path_stem(s->path));
	}

	s->ok = true;
	return true;
}

/* Plays the tune up to the frame, for the monitor shows the chip, or the pattern, as it was at that moment - which
   is known only once it has been played that far. Played forward in steps, so a long way in can be abandoned. */
static bool frames_reach(df_movie_audio_frames* s, double seconds, const df_cancel* abandon, uint32_t abandon_gen)
{
	if (s->sid != NULL)
	{
		const uint64_t rate = (uint64_t)C64_SID_SAMPLE_RATE;
		const uint64_t wanted = (uint64_t)(seconds * (double)C64_SID_SAMPLE_RATE) + UINT64_C(1);
		int16_t sample = 0;

		while (s->sid_reached < wanted)
		{
			if (abandon != NULL && df_cancelled(abandon, abandon_gen))
			{
				return false;
			}
			const uint64_t step_end = s->sid_reached + rate;
			const uint64_t next = wanted < step_end ? wanted : step_end;
			size_t got = 0;
			const dd_status st = c64_sid_render_read(df_av_sid_render_handle(s->sid), next - UINT64_C(1),
			                                         dd_slice_i16_make(&sample, 1), &got);
			if (st != DD_OK)
			{
				df_log(df_cs("frames_reach"), dd_status_name(st));
				break;
			}
			s->sid_reached = next;
		}
	}
	else if (s->tracker != NULL)
	{
		const uint64_t step = (uint64_t)DF_TRACKER_SAMPLE_RATE / UINT64_C(10);
		/* Played this far past the frame as well, so the monitor knows when the row it shows ends. */
		const uint64_t ahead = (uint64_t)DF_TRACKER_SAMPLE_RATE / UINT64_C(2);
		const uint64_t wanted = (uint64_t)(seconds * (double)DF_TRACKER_SAMPLE_RATE) + UINT64_C(1);

		/* Back past what has been played, or further on than playing there is worth: the module is placed just
		   before the frame instead. */
		if (!s->tracker_placed || wanted + ahead < s->tracker_next ||
		    wanted > s->tracker_next + UINT64_C(2) * (uint64_t)DF_TRACKER_SAMPLE_RATE)
		{
			s->tracker_next = wanted > step ? wanted - step : UINT64_C(0);
			s->tracker_placed = true;
		}

		if (df_array_reserve(&s->tracker_scratch, (size_t)(step * UINT64_C(2))) != DD_OK)
		{
			return false;
		}
		s->tracker_scratch.count = (size_t)(step * UINT64_C(2));

		while (s->tracker_next < wanted + ahead)
		{
			if (abandon != NULL && df_cancelled(abandon, abandon_gen))
			{
				return false;
			}
			const uint64_t rem = wanted + ahead - s->tracker_next;
			const size_t chunk = (size_t)(step < rem ? step : rem);
			const size_t read = df_tracker_tune_render_read(s->tracker, s->tracker_next,
			                                                dd_slice_f32_make((float*)s->tracker_scratch.p,
			                                                                  chunk * 2u));
			if (read == 0)
			{
				break;
			}
			s->tracker_next += (uint64_t)read;
		}
	}

	return true;
}

static void frames_read_sound(df_movie_audio_frames* s, double from)
{
	s->sound_read = true;
	s->sound_start = from;
	df_array_clear(&s->sound);
	s->sound_ends = true;

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (decoder == NULL)
	{
		return;
	}

	if (df_open_movie_audio(decoder, s->path, DF_MEDIA_INTENT_PLAYBACK, 0))
	{
		df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
		df_av_format_decoder_extract_audio_pcm_range(decoder, BARS_SAMPLE_RATE, from, BARS_WINDOW_SECONDS, NULL, 0u,
		                                             &s->sound);

		const size_t expected_frames = (size_t)(BARS_WINDOW_SECONDS * (double)BARS_SAMPLE_RATE) -
		                               (size_t)DF_AV_FFT_BUFFER_SIZE;
		/* A window that came back short reached the end of the file, and asking again would only read the same end. */
		s->sound_ends = (s->sound.count / 2u) < expected_frames;
	}

	df_av_format_decoder_destroy(decoder);
}

/* The bars as they stand at a moment, having heard the sound before it as playing would have: frames in order
   carry them on, and anything else starts them again from a little before. */
static void frames_hear(df_movie_audio_frames* s, double seconds)
{
	const bool follows = s->shown >= 0.0 && seconds >= s->shown && seconds - s->shown <= BARS_WARM_UP_SECONDS;

	if (!follows)
	{
		df_av_visualizer_clear(&s->bars);
		s->heard = seconds - BARS_WARM_UP_SECONDS;
		if (s->heard < 0.0)
		{
			s->heard = 0.0;
		}
		s->shown = s->heard;
	}

	const double rate = (double)BARS_SAMPLE_RATE;
	const double until = seconds + BARS_LEAD_SECONDS;
	const double window_end = s->sound_start + (double)(s->sound.count / 2u) / rate;
	const double fft_seconds = (double)DF_AV_FFT_BUFFER_SIZE / rate;

	if (!s->sound_read || s->heard < s->sound_start || (until + fft_seconds > window_end && !s->sound_ends))
	{
		frames_read_sound(s, s->heard);
	}

	const size_t frames = s->sound.count / 2u;
	const double first_d = round((s->heard - s->sound_start) * rate);
	const size_t first = first_d > 0.0 ? (size_t)first_d : 0u;
	const double last_d = ceil((until - s->sound_start) * rate);
	const size_t last_raw = (last_d > 0.0 ? (size_t)last_d : 0u) + (size_t)DF_AV_FFT_BUFFER_SIZE;
	const size_t last = last_raw < frames ? last_raw : frames;

	if (first < last)
	{
		const int16_t* pcm = (const int16_t*)s->sound.p;
		const dd_view_i16 slice = {pcm + first * 2u, (last - first) * 2u};
		const size_t used = df_av_visualizer_update(&s->bars, slice, BARS_SAMPLE_RATE,
		                                            s->sound_start + (double)first / rate);
		s->heard = s->sound_start + (double)(first + used) / rate;
	}

	for (double at = s->shown + BARS_STEP_SECONDS; at < seconds; at += BARS_STEP_SECONDS)
	{
		(void)df_av_visualizer_step(&s->bars, at);
	}
	(void)df_av_visualizer_step(&s->bars, seconds);
	s->shown = seconds;
}

static draw_font make_calibri_or_fallback(draw_text_cache* cache, draw_font fallback, double size, dd_string text,
                                          int32_t width)
{
	char resolved_buf[256];
	size_t resolved_len = 0;
	dd_string family = df_cs("Calibri, Segoe UI, sans-serif");
	if (draw_font_family_resolve(cache, family, dd_slice_u8_make((uint8_t*)resolved_buf, sizeof resolved_buf),
	                             &resolved_len) == DD_OK &&
	    resolved_len > 0)
	{
		family = dd_string_make((const uint8_t*)resolved_buf, resolved_len);
	}

	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = family;
	const int32_t sz = df_max_i32(1, df_round_i32(size * UPRIGHT_CAPTION_SCALE));
	desc.size = (float)sz;
	desc.weight = 400;

	draw_font font = 0;
	if (draw_font_make(cache, &desc, &font) != DD_OK || font == 0)
	{
		return fallback;
	}

	if (text.len == 0)
	{
		return font;
	}
	const ld_size measured = df_monitor_measure_text(cache, font, DRAW_TEXT_SINGLE_LINE, text, 100000);
	return measured.width <= width ? font : fallback;
}

static void caption_faces(const df_movie_audio_frames* s, double scale, bool upright, int32_t width,
                          draw_font* out_title, draw_font* out_byline)
{
	const draw_font title_base = df_monitor_font_title(s->text_cache, (float)scale);
	const draw_font byline_base = df_monitor_font_dialog(s->text_cache, (float)scale);

	if (!upright)
	{
		*out_title = title_base;
		*out_byline = byline_base;
		return;
	}

	const int32_t base = df_max_i32(1, df_round_i32((double)DEFAULT_FONT_SIZE * scale));
	*out_title = make_calibri_or_fallback(s->text_cache, title_base, (double)base * 1.5, df_cs(s->title), width);
	*out_byline = make_calibri_or_fallback(s->text_cache, byline_base, (double)base, df_cs(s->byline), width);
}

static int32_t measure_monitor_height(df_movie_audio_frames* s, double scale, int32_t width)
{
	if (s->kind == MOVIE_AUDIO_KIND_SID)
	{
		return df_sid_monitor_measure_height(&s->sid_monitor, s->text_cache, (float)scale, width);
	}
	if (s->kind == MOVIE_AUDIO_KIND_TRACKER)
	{
		return df_tracker_monitor_measure_height(&s->tracker_monitor, s->text_cache, (float)scale, width);
	}
	return 0;
}

/* The scale an upright frame's SID monitor fills it at, the title over it: as large as the frame's height holds,
   across its width. Laid out at `base` across `base / s` of the width, the monitor is the one drawn at `s` made
   `s / base` times larger - its text and its panels grow together - so each step of the search is a layout rather
   than a drawing, and the scale found is then checked with its text at that size, which comes in whole points.
   Searched once for each size of frame. */
static double calc_fill_scale(df_movie_audio_frames* s, ld_size extent, double base, ld_rect frame)
{
	const int32_t frame_w = frame.right - frame.left;
	const int32_t frame_h = frame.bottom - frame.top;
	if (s->kind != MOVIE_AUDIO_KIND_SID || frame_w <= 0 || frame_h <= 0)
	{
		return base;
	}
	if (s->fill_extent.width == extent.width && s->fill_extent.height == extent.height && s->fill_scale > 0.0)
	{
		return s->fill_scale;
	}

	double fits = base;

	const int32_t base_gap = df_round_i32((double)DF_MONITOR_PANEL_SPACING * base);
	draw_font base_title_f = 0;
	draw_font base_byline_f = 0;
	caption_faces(s, base, true, frame_w, &base_title_f, &base_byline_f);
	const int32_t base_cap_cy = df_monitor_line_height(s->text_cache, base_title_f) +
	                            (s->byline[0] != '\0' ? df_monitor_line_height(s->text_cache, base_byline_f) : 0) +
	                            base_gap * 3;
	const int32_t base_mon_h = measure_monitor_height(s, base, frame_w);

	if ((double)(base_cap_cy + base_mon_h) <= (double)frame_h)
	{
		double overflows = base * 4.0;

		for (int i = 0; i < 12; ++i)
		{
			const double mid = (fits + overflows) / 2.0;
			const int32_t w = df_max_i32(1, df_round_i32((double)frame_w * base / mid));
			draw_font tf = 0;
			draw_font bf = 0;
			caption_faces(s, base, true, w, &tf, &bf);
			const int32_t cap_cy = df_monitor_line_height(s->text_cache, tf) +
			                       (s->byline[0] != '\0' ? df_monitor_line_height(s->text_cache, bf) : 0) +
			                       base_gap * 3;
			const double h = (double)(cap_cy + measure_monitor_height(s, base, w)) * mid / base;
			if (h <= (double)frame_h)
			{
				fits = mid;
			}
			else
			{
				overflows = mid;
			}
		}

		for (int i = 0; i < 8 && fits > base; ++i)
		{
			const int32_t gap = df_round_i32((double)DF_MONITOR_PANEL_SPACING * fits);
			draw_font tf = 0;
			draw_font bf = 0;
			caption_faces(s, fits, true, frame_w, &tf, &bf);
			const int32_t cap_cy = df_monitor_line_height(s->text_cache, tf) +
			                       (s->byline[0] != '\0' ? df_monitor_line_height(s->text_cache, bf) : 0) + gap * 3;
			const int32_t mon_h = measure_monitor_height(s, fits, frame_w);
			if (cap_cy + mon_h <= frame_h)
			{
				break;
			}
			const double next_fits = fits * 0.98;
			fits = next_fits > base ? next_fits : base;
		}
	}

	s->fill_extent = extent;
	s->fill_scale = fits;
	return fits;
}

static ld_rect arrange_monitor(df_movie_audio_frames* s, ld_rect below, double scale)
{
	ld_rect column = below;
	const int32_t below_w = below.right - below.left;

	if (s->kind == MOVIE_AUDIO_KIND_TRACKER)
	{
		const int32_t pad = df_round_i32((double)DF_MONITOR_PANEL_PADDING * scale);
		int32_t wanted = below_w;
		if (s->tracker_monitor.header.right > s->tracker_monitor.header.left)
		{
			wanted = (s->tracker_monitor.header.right - s->tracker_monitor.header.left) + pad * 4;
		}
		const int32_t min_w = (int32_t)df_mul_div(below_w, 2, 3);
		const int32_t width = df_clamp_i32(wanted, min_w, below_w);
		column.left = below.left + (below_w - width) / 2;
		column.right = column.left + width;
	}

	const int32_t col_w = column.right - column.left;
	const int32_t measured_h = measure_monitor_height(s, scale, col_w);
	const int32_t below_h = below.bottom - below.top;
	const int32_t h = measured_h > 0 && measured_h < below_h ? measured_h : below_h;
	s->monitor_bounds = (ld_rect){column.left, column.top, column.right, column.top + h};
	return s->monitor_bounds;
}

/* The audio panel laid across the frame as large as it fits: the band of bars twice as wide as it is tall, with the
   cover beside it as tall as the band. Answers the panel, centred across the frame at the top of where it may go. */
static ld_rect arrange_bars(const df_movie_audio_frames* s, ld_rect below, double scale)
{
	const int32_t pad = df_round_i32((double)DF_MONITOR_PANEL_PADDING * scale) * 2;
	const int32_t heights_across = s->art_image != NULL ? 3 : 2;
	const int32_t gaps_across = s->art_image != NULL ? pad * 3 : pad * 2;
	const int32_t below_w = below.right - below.left;
	const int32_t below_h = below.bottom - below.top;
	const int32_t by_w = (below_w - gaps_across) / heights_across;
	const int32_t by_h = below_h - pad * 2;
	const int32_t band_cy = df_max_i32(0, df_min_i32(by_w, by_h));
	const int32_t panel_cx = band_cy * heights_across + gaps_across;
	const int32_t left = below.left + (below_w - panel_cx) / 2;
	return (ld_rect){left, below.top, left + panel_cx, below.top + band_cy + pad * 2};
}

static void draw_bars(df_movie_audio_frames* s, const ui_paint_event* p, const df_monitor_colors* colors, ld_rect panel,
                      double scale)
{
	df_monitor_draw_panel(p, panel, colors, 1.0f);

	const int32_t pad = df_round_i32((double)DF_MONITOR_PANEL_PADDING * scale) * 2;
	const ld_rect inside = {panel.left + pad, panel.top + pad, panel.right - pad, panel.bottom - pad};
	ld_rect band = inside;

	if (s->art_image != NULL)
	{
		const int32_t inside_h = inside.bottom - inside.top;
		const ld_rect square = {inside.left, inside.top, inside.left + inside_h, inside.bottom};
		s->art_bounds = draw_scale_dimensions_to_rect(s->art_image->dimensions, square, false);
		band.left = square.right + pad;
	}

	if (band.right <= band.left || band.bottom <= band.top)
	{
		return;
	}

	/* The band's resting line, which the bars rise from and fall to, as the audio panel draws it. */
	const int32_t middle = (band.top + band.bottom) / 2;
	const int32_t line_h = df_max_i32(1, df_round_i32(scale));
	const ld_rect rest_line = {band.left, middle, band.right, middle + line_h};
	draw_list_fill_rect(p->rec, rest_line, draw_color_with_alpha(colors->text, 0.12f));

	const df_av_visualizer_frame frame = df_av_visualizer_test_current_frame(&s->bars);
	const int32_t v_inset = df_max_i32(4, (band.bottom - band.top) / 10);
	const ld_rect spectrum = {band.left, band.top + v_inset, band.right, band.bottom - v_inset};
	const int32_t band_w = spectrum.right - spectrum.left;
	const int32_t half_h = (spectrum.bottom - spectrum.top) / 2;

	if (band_w > 0 && half_h > 0)
	{
		const int32_t count = DF_AV_VISUALIZER_BAR_COUNT;
		const int32_t gap = df_max_i32(1, df_px(2.0, scale));
		const int32_t total_gap = gap * (count - 1);
		const int32_t bar_w = df_max_i32(1, (band_w - total_gap) / count);
		const int32_t used_w = bar_w * count + total_gap;
		const int32_t start_x = spectrum.left + (band_w - used_w) / 2;
		const int32_t radius = df_max_i32(1, df_min_i32(bar_w / 3, df_px(2.0, scale)));

		for (int32_t i = 0; i < count; ++i)
		{
			const int32_t x = start_x + i * (bar_w + gap);
			const int32_t lv = df_clamp_i32(frame.data[0][i], 0, 1000);
			const int32_t rv = df_clamp_i32(frame.data[1][i], 0, 1000);
			const int32_t lh = (lv * half_h) / 1000;
			const int32_t rh = (rv * half_h) / 1000;

			if (lh > 0)
			{
				const ld_rect top_bar = {x, middle - lh, x + bar_w, middle};
				draw_list_fill_rounded_rect(p->rec, top_bar, radius, colors->accent_light);
			}
			if (rh > 0)
			{
				const ld_rect bot_bar = {x, middle + line_h, x + bar_w, middle + line_h + rh};
				draw_list_fill_rounded_rect(p->rec, bot_bar, radius, colors->accent);
			}
		}
	}
}

static bool draw_scene(df_movie_audio_frames* s, ld_size extent, double seconds)
{
	/* Sized by the frame's shorter side, so a movie's text and panels are the Media view's on a 1080-line screen. */
	const double base = (double)df_min_i32(extent.width, extent.height) / 1080.0 * UI_SCALE_AT_1080;
	const bool upright = extent.height > extent.width;

	if (s->kind == MOVIE_AUDIO_KIND_SID)
	{
		df_sid_monitor_set_upright(&s->sid_monitor, upright);
	}

	const int32_t margin = upright ? df_round_i32((double)extent.width * UPRIGHT_MARGIN) : df_round_i32(40.0 * base);
	const ld_rect frame = {margin, margin, extent.width - margin, extent.height - margin};
	const double scale = upright ? calc_fill_scale(s, extent, base, frame) : base;

	ui_theme resolved_theme;
	const ui_app_def* app = df_ui_app();
	if (app != NULL && app->theme != NULL)
	{
		ui_theme_resolve(app->theme, &resolved_theme);
	}
	else
	{
		ui_theme_defaults(true, &resolved_theme);
	}

	df_monitor_colors colors;
	df_monitor_colors_resolve(&resolved_theme, &colors);

	dd_arena_restore(&s->draw_arena, s->draw_arena_base);
	dd_arena_restore(&s->scratch_arena, s->scratch_arena_base);
	draw_list list;
	memset(&list, 0, sizeof list);
	draw_recorder rec = draw_list_begin(&list, &s->draw_arena);

	const ld_rect whole = {0, 0, extent.width, extent.height};
	draw_list_clear(&rec, whole, ui_color_draw(resolved_theme.ground));

	const int32_t frame_w = frame.right - frame.left;
	const int32_t gap = df_round_i32((double)DF_MONITOR_PANEL_SPACING * scale);
	draw_font title_face = 0;
	draw_font byline_face = 0;
	caption_faces(s, scale, upright, frame_w, &title_face, &byline_face);

	const int32_t title_cy = df_monitor_line_height(s->text_cache, title_face);
	const int32_t byline_cy = s->byline[0] != '\0' ? df_monitor_line_height(s->text_cache, byline_face) : 0;
	const int32_t caption_cy = title_cy + byline_cy + gap * 3;

	/* The picture is laid out under the caption to learn how tall it is, and the two are then centred together. */
	const ld_rect below = {frame.left, frame.top + caption_cy, frame.right, frame.bottom};
	const ld_rect picture = (s->kind != MOVIE_AUDIO_KIND_OTHER) ? arrange_monitor(s, below, scale)
	                                                            : arrange_bars(s, below, scale);
	const int32_t below_h = below.bottom - below.top;
	const int32_t pic_h = picture.bottom - picture.top;
	const int32_t shift = df_max_i32(0, (below_h - pic_h) / 2);
	const int32_t top = frame.top + shift;

	ui_paint_event pe;
	memset(&pe, 0, sizeof pe);
	pe.rec = &rec;
	pe.pixels = whole;
	pe.scale = (float)scale;
	pe.now = seconds;
	pe.text = s->text_cache;
	pe.scratch = &s->scratch_arena;

	const draw_highlight_view no_hl = {NULL, 0};

	/* The file's title, and who made it, over the picture. */
	df_monitor_draw_text(&pe, title_face, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(s->title),
	                     (ld_rect){frame.left, top, frame.right, top + title_cy}, colors.text, no_hl);

	if (s->byline[0] != '\0')
	{
		df_monitor_draw_text(&pe, byline_face, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(s->byline),
		                     (ld_rect){frame.left, top + title_cy, frame.right, top + title_cy + byline_cy},
		                     colors.text_muted, no_hl);
	}

	s->art_bounds = (ld_rect){0, 0, 0, 0};

	if (s->kind == MOVIE_AUDIO_KIND_SID)
	{
		pe.pixels = (ld_rect){s->monitor_bounds.left, s->monitor_bounds.top + shift, s->monitor_bounds.right,
		                      s->monitor_bounds.bottom + shift};
		s->display->has_position_override = true;
		s->display->position_override = seconds;
		df_sid_monitor_paint(&s->sid_monitor, NULL, &pe);
	}
	else if (s->kind == MOVIE_AUDIO_KIND_TRACKER)
	{
		pe.pixels = (ld_rect){s->monitor_bounds.left, s->monitor_bounds.top + shift, s->monitor_bounds.right,
		                      s->monitor_bounds.bottom + shift};
		s->display->has_position_override = true;
		s->display->position_override = seconds;
		df_tracker_monitor_paint(&s->tracker_monitor, NULL, &pe);
	}
	else
	{
		const ld_rect shifted = {picture.left, picture.top + shift, picture.right, picture.bottom + shift};
		draw_bars(s, &pe, &colors, shifted, scale);
	}

	if (draw_list_end(&rec) != DD_OK)
	{
		return false;
	}

	draw_atlas_frame_begin(s->atlas);

	draw_frame rf;
	memset(&rf, 0, sizeof rf);
	rf.target = s->canvas->pixels;
	rf.damage = whole;
	rf.list = &list;
	rf.atlas = s->atlas;

	const uint32_t cpu = sys_cpu_features();
	if ((cpu & SYS_CPU_SSE2) != 0)
	{
		rf.cpu |= DRAW_CPU_SSE2;
	}
	if ((cpu & SYS_CPU_AVX2) != 0)
	{
		rf.cpu |= DRAW_CPU_AVX2;
	}
	if ((cpu & SYS_CPU_NEON) != 0)
	{
		rf.cpu |= DRAW_CPU_NEON;
	}

	const dd_status st = draw_raster(&rf, &s->raster_scratch, NULL);
	return st == DD_OK;
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

bool df_is_movie_audio(dd_string path)
{
	const df_file_type* type = df_files_file_type_from_name(path);
	return type != NULL && type->group == &df_file_group_audio;
}

df_movie_audio_tunes df_movie_audio_songs(dd_string path)
{
	const dd_string ext = path_extension_no_dot(path);
	if (df_is_tracker_extension(ext))
	{
		return (df_movie_audio_tunes){1, 1, TRACKER_PICTURE_RATE};
	}
	if (!is_sid_tune(path))
	{
		return (df_movie_audio_tunes){1, 1, (double)DF_MOVIE_AUDIO_FRAME_RATE};
	}

	df_av_sid_render* render = df_own_sid_render(path, 0, (double)C64_SID_TUNE_SECONDS);
	if (render == NULL || !sid_load_render_file(render, path))
	{
		df_av_sid_render_release(render);
		return (df_movie_audio_tunes){0, 0, (double)DF_MOVIE_AUDIO_FRAME_RATE};
	}

	/* The tune moves at the frame rate of the machine it was written for: its play routine is called once a frame. */
	const c64_sid_details details = c64_sid_render_details(df_av_sid_render_handle(render));
	const int32_t count = df_max_i32(1, (int32_t)details.songs);
	const int32_t start = df_clamp_i32((int32_t)details.song, 1, count);
	const double rate = details.ntsc ? SID_NTSC_PICTURE_RATE : SID_PAL_PICTURE_RATE;
	df_av_sid_render_release(render);
	return (df_movie_audio_tunes){count, start, rate};
}

double df_movie_audio_seconds(dd_string path, int32_t song)
{
	if (is_sid_tune(path))
	{
		/* A file lib64 cannot play is no tune of any length. */
		c64_sid_length length;
		memset(&length, 0, sizeof length);
		if (!sid_find_length_file(path, song, &length))
		{
			return 0.0;
		}
		return c64_sid_heard_seconds(length);
	}

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (decoder == NULL)
	{
		return 0.0;
	}

	double result = 0.0;
	if (df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_METADATA))
	{
		df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
		df_av_media_info info;
		df_av_media_info_init(&info);
		df_av_format_decoder_info(decoder, &info);
		if (info.has_audio)
		{
			const double d = info.end - info.start;
			result = d > 0.0 ? d : 0.0;
		}
		df_av_media_info_free(&info);
	}

	df_av_format_decoder_destroy(decoder);
	return result;
}

double df_movie_audio_loop_seconds(dd_string path, int32_t song)
{
	if (!is_sid_tune(path))
	{
		return 0.0;
	}

	c64_sid_length length;
	memset(&length, 0, sizeof length);
	if (!sid_find_length_file(path, song, &length))
	{
		return 0.0;
	}
	return length.how == C64_SID_END_REPEAT ? length.seconds : 0.0;
}

bool df_open_movie_audio(df_av_format_decoder* decoder, dd_string path, df_media_intent intent, int32_t song)
{
	if (decoder == NULL || path.len == 0)
	{
		return false;
	}

	if (is_sid_tune(path))
	{
		df_av_sid_render* render = shared_sid_render(path, song);
		if (render == NULL)
		{
			return false;
		}
		df_rendered_audio_stream* stream = df_open_sid_audio_stream(render);
		df_av_sid_render_release(render);
		if (stream == NULL)
		{
			return false;
		}
		const dd_file_reader reader = df_rendered_audio_stream_reader(stream);
		return df_av_format_decoder_open_reader(decoder, reader, stream, path, intent);
	}

	return df_av_format_decoder_open_path(decoder, path, intent);
}

df_movie_audio_frames* df_movie_audio_frames_create(dd_string path, int32_t song)
{
	df_movie_audio_frames* self = (df_movie_audio_frames*)dd_alloc(df_alloc(), sizeof *self);
	if (self == NULL)
	{
		return NULL;
	}
	memset(self, 0, sizeof *self);

	self->path = df_intern(path);
	self->song = song;
	self->heard = -1.0;
	self->shown = -1.0;
	dd_arena_init_growable(&self->draw_arena, df_alloc(), 128u * 1024u);
	self->draw_arena_base = dd_arena_save(&self->draw_arena);
	dd_arena_init_growable(&self->scratch_arena, df_alloc(), 16u * 1024u);
	self->scratch_arena_base = dd_arena_save(&self->scratch_arena);
	dd_arena_init_growable(&self->raster_scratch, df_alloc(), 256u * 1024u);
	df_array_init(&self->tracker_scratch, sizeof(float));
	df_array_init(&self->sound, sizeof(int16_t));

	if (is_sid_tune(self->path))
	{
		self->kind = MOVIE_AUDIO_KIND_SID;
	}
	else if (df_is_tracker_extension(path_extension_no_dot(self->path)))
	{
		self->kind = MOVIE_AUDIO_KIND_TRACKER;
	}
	else
	{
		self->kind = MOVIE_AUDIO_KIND_OTHER;
	}

	return self;
}

void df_movie_audio_frames_destroy(df_movie_audio_frames* self)
{
	if (self == NULL)
	{
		return;
	}

	if (self->kind == MOVIE_AUDIO_KIND_TRACKER)
	{
		df_tracker_monitor_destroy(&self->tracker_monitor);
	}

	df_av_sid_render_release(self->sid);
	df_tracker_tune_render_release(self->tracker);
	df_encoded_image_release(self->art_image);
	df_image_release(self->art);
	df_image_release(self->canvas);

	if (self->display != NULL)
	{
		dd_free(df_alloc(), self->display, sizeof *self->display);
	}
	if (self->scaler != NULL)
	{
		df_av_scaler_destroy(self->scaler);
	}
	if (self->atlas != NULL)
	{
		draw_atlas_destroy(self->atlas, df_alloc());
	}
	if (self->text_cache != NULL)
	{
		draw_text_cache_destroy(self->text_cache, df_alloc());
	}
	if (self->has_text_host)
	{
		pf_native_text_host_free(&self->text_host);
	}

	df_array_free(&self->tracker_scratch);
	df_array_free(&self->sound);
	dd_arena_free(&self->draw_arena);
	dd_arena_free(&self->scratch_arena);
	dd_arena_free(&self->raster_scratch);
	dd_free(df_alloc(), self, sizeof *self);
}

dd_string df_movie_audio_frames_path(const df_movie_audio_frames* self)
{
	return self != NULL ? self->path : df_string_empty();
}

int32_t df_movie_audio_frames_song(const df_movie_audio_frames* self)
{
	return self != NULL ? self->song : 0;
}

const df_image* df_movie_audio_frames_frame(df_movie_audio_frames* self, double seconds, ld_size max_dim,
                                            const df_cancel* abandon, uint32_t abandon_gen, ld_size shape)
{
	if (self == NULL || (abandon != NULL && df_cancelled(abandon, abandon_gen)) || !frames_open(self) ||
	    !ensure_renderer(self))
	{
		return NULL;
	}

	const ld_size audio_extent = {DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};
	const ld_size src_shape = (shape.width > 0 && shape.height > 0) ? shape : audio_extent;
	const ld_size wanted = draw_scale_dimensions_to_size(src_shape, max_dim, false);
	if (wanted.width <= 0 || wanted.height <= 0)
	{
		return NULL;
	}

	/* Never drawn smaller than the least that reads, in the frame's own orientation. */
	const ld_size least = wanted.height > wanted.width ? (ld_size){LEAST_DRAWN_EXTENT.height, LEAST_DRAWN_EXTENT.width}
	                                                   : LEAST_DRAWN_EXTENT;
	const int32_t min_wanted = df_min_i32(wanted.width, wanted.height);
	const int32_t min_least = df_min_i32(least.width, least.height);
	const ld_size extent = min_wanted < min_least ? least : wanted;
	const double at = seconds > 0.0 ? seconds : 0.0;

	if (!frames_reach(self, at, abandon, abandon_gen))
	{
		return NULL;
	}
	if (self->kind == MOVIE_AUDIO_KIND_OTHER)
	{
		frames_hear(self, at);
	}

	if (self->canvas == NULL || self->canvas->pixels.width != extent.width ||
	    self->canvas->pixels.height != extent.height)
	{
		df_image_release(self->canvas);
		self->canvas = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
		if (self->canvas == NULL)
		{
			return NULL;
		}
	}

	if (!draw_scene(self, extent, at))
	{
		return NULL;
	}

	const int32_t art_w = self->art_bounds.right - self->art_bounds.left;
	const int32_t art_h = self->art_bounds.bottom - self->art_bounds.top;
	if (art_w > 0 && art_h > 0 && self->art_image != NULL)
	{
		const ld_size art_ext = {art_w, art_h};
		if (self->art == NULL || self->art->pixels.width != art_ext.width || self->art->pixels.height != art_ext.height)
		{
			df_files ff;
			df_image* decoded = NULL;
			if (df_files_init(&ff) == DD_OK)
			{
				decoded = df_files_image_to_surface(&ff, self->art_image, art_ext, false, NULL, 0,
				                                    DF_DECODE_INTENT_DISPLAY);
				df_files_free(&ff);
			}
			df_image_release(self->art);
			self->art = NULL;
			if (decoded != NULL)
			{
				(void)df_av_scaler_scale_surface(self->scaler, decoded, &self->art, art_ext, true);
				df_image_release(decoded);
			}
		}

		if (self->art != NULL)
		{
			blend_over(self->canvas->pixels, df_image_view(self->art),
			           (ld_point){self->art_bounds.left, self->art_bounds.top});
		}
	}

	df_image* result = df_image_copy(df_image_view(self->canvas));
	if (result == NULL)
	{
		return NULL;
	}

	if (extent.width == wanted.width && extent.height == wanted.height)
	{
		return result;
	}

	df_image* shrunk = NULL;
	const bool scaled = df_av_scaler_scale_surface(self->scaler, result, &shrunk, wanted, true);
	df_image_release(result);
	return scaled ? shrunk : NULL;
}
