// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements the Movie task view -- the timeline strip, the composed preview and its
// transport, the panel that edits the selected item, source frames and text screens, the measure of
// each clip's sound where a crossfade brings it in, and the project I/O and render workers shared with
// the command line. The document's rules live in model_movie.

#include "view_movie.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_util.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "av_player.h"
#include "av_sid.h"
#include "av_sound.h"
#include "files.h"
#include "model_index.h"
#include "ui_controllers.h"
#include "ui_dialog.h"
#include "ui_elements.h"
#include "view_movie_audio.h"

#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/audio.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/platform/data.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/theme.h"
#include "libdesktop/ui/types.h"
#include "libdesktop/ui/window.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Constants ----------------------------------------------------------------------------------------------- */

enum
{
	DF_TIMELINE_TILE_CX = 96,
	DF_TIMELINE_TILE_CY = 72,
	DF_TRIM_FRAME_CY = 120,
	DF_MAX_CACHED_BYTES = 64 * 1024 * 1024,
	DF_MAX_QUEUED_REQUESTS = 64,
	DF_SLOT_FRAME_A = 0,
	DF_SLOT_FRAME_B = 1,
	DF_SLOT_TRIM_IN = 2,
	DF_SLOT_TRIM_OUT = 3,
	DF_SLOT_COUNT = 4,
	DF_AUDIO_PEAK_BUCKETS = 1024,
	DF_BACKDROP_SOURCE_DIM = 256,
	DF_PREVIEW_AUDIO_WINDOWS = 6,
	DF_RENDER_SLOT_COUNT = 2,
	DF_MAX_SONG_CHIPS = 64,
	DF_MAX_PROBE_RETRIES = 2,
	DF_MOVIE_TEXT_CAP = DF_MOVIE_MAX_TEXT_BYTES + 1
};

static const size_t DF_NO_SLOT = SIZE_MAX;
static const uint64_t DF_MAX_PROJECT_BYTES = UINT64_C(32) * 1024 * 1024;
static const double DF_PREVIEW_SEEK_TOLERANCE = 0.5;
static const double DF_PREVIEW_PREOPEN_SECONDS = 1.5;
static const double DF_PREVIEW_AUDIO_LEAD = 0.5;
static const double DF_PREVIEW_AUDIO_CHUNK = 0.05;
static const double DF_PREVIEW_AUDIO_RING_SECONDS = 1.0;
static const double DF_PREVIEW_AUDIO_MAX_PRIMING = 1.5;
static const double DF_PREVIEW_AUDIO_WINDOW_SECONDS = 10.0;
static const double DF_PREVIEW_AUDIO_WINDOW_OVERLAP = 1.0;
static const double DF_PREVIEW_AUDIO_PREFETCH_NEAR = 1.5;
static const double DF_PREVIEW_AUDIO_PREFETCH_FAR = 3.0;
static const double DF_AUDIO_CACHE_SECONDS = 30.0;
static const double DF_AUDIO_OVERLAP_SECONDS = 2.0;

static const double DF_MOVIE_SCREEN_TEXT_SIZE = 1.0 / 12.0;
static const double DF_MOVIE_CAPTION_TEXT_SIZE = 1.0 / 20.0;
static const double DF_MOVIE_MIN_TEXT_PX = 8.0;
static const double DF_MOVIE_CAPTION_MARGIN = 0.06;
static const double DF_MOVIE_SHORT_CAPTION_GAP = 0.03;
static const double DF_MOVIE_TEXT_WIDTH = 0.84;
static const double DF_MOVIE_TEXT_HEIGHT = 0.9;
static const double DF_MOVIE_SHADOW_SIGMA = 0.22;
static const float DF_MOVIE_SHADOW_GAIN = 3.4f;
static const float DF_MOVIE_SHADOW_OPACITY = 0.88f;
static const int32_t DF_MOVIE_BACKDROP_SCALE = 16;
static const int32_t DF_MOVIE_BACKDROP_BLUR_RADIUS = 2;
static const float DF_MOVIE_BACKDROP_BRIGHTNESS = 0.45f;

/* ---- Control & dialog tokens --------------------------------------------------------------------------------- */

enum
{
	ID_MOVIE_CANVAS = 100,
	ID_PANEL_SCROLL = 101,
	ID_INFO_HEADING = 102,
	ID_INFO_TEXT = 103,
	ID_MOVIE_TITLE = 104,
	ID_SHORT_CHECK = 105,
	ID_OUTPUT_TEXT = 106,
	ID_SHORTS_BUTTON = 107,
	ID_CLIP_DIVIDER = 108,
	ID_CLIP_TITLE = 109,
	ID_CLIP_TEXT = 110,
	ID_TRIM_CANVAS = 111,
	ID_SONG_CANVAS = 112,
	ID_HOLD_ROW = 113,
	ID_HOLD_SLIDER = 114,
	ID_HOLD_VALUE = 115,
	ID_TEXT_LABEL = 116,
	ID_TEXT_EDIT = 117,
	ID_STABILIZE_CHECK = 118,
	ID_INFO_PANEL = 119,
	ID_HOLD_LABEL = 120,
	ID_MOVIE_SPLIT,
	ID_MOVIE_INFO_ICON
};

enum
{
	DF_MOVIE_DLG_ADD_FILES = 0x4D560001,
	DF_MOVIE_DLG_OPEN_PROJECT = 0x4D560002,
	DF_MOVIE_DLG_SAVE_PROJECT = 0x4D560003,
	DF_MOVIE_DLG_RELINK = 0x4D560004,
	DF_MOVIE_DLG_RENDER_MOVIE = 0x4D560005,
	DF_MOVIE_DLG_RENDER_SHORTS = 0x4D560006
};

/* ---- View block & definition --------------------------------------------------------------------------------- */

typedef struct df_movie_view_block
{
	ui_view view;
	ui_canvas_state movie_canvas;
	ui_split_state split;
	ui_canvas_state info_icon;
	ui_scroll_state panel_scroll;
	ui_box_state info_panel;
	ui_label_state info_heading;
	ui_label_state info_text;
	char info_text_buf[DF_MESSAGE_CAP];
	ui_label_state movie_title;
	ui_check_state short_check;
	ui_label_state output_text;
	char output_text_buf[DF_LINE_CAP];
	ui_button_state shorts_button;
	ui_separator_state clip_divider;
	ui_label_state clip_title;
	char clip_title_buf[DF_NAME_CAP];
	ui_label_state clip_text;
	char clip_text_buf[DF_LINE_CAP];
	ui_canvas_state trim_canvas;
	ui_canvas_state song_canvas;
	ui_box_state hold_row;
	ui_label_state hold_label;
	ui_slider_state hold_slider;
	ui_number_state hold_value;
	ui_label_state text_label;
	char text_label_buf[DF_NAME_CAP];
	ui_edit_state text_edit;
	char text_edit_buf[DF_MOVIE_TEXT_CAP];
	char text_edit_undo[4096];
	ui_check_state stabilize_check;
} df_movie_view_block;

static const ui_def movie_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = ID_MOVIE_SPLIT,
     .state = offsetof(df_movie_view_block, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	{.kind = UI_CANVAS,
     .id = ID_MOVIE_CANVAS,
     .grow = 1,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(df_movie_view_block, movie_canvas),
     .flags = UI_FOCUSABLE | UI_DROP},
	{.kind = UI_SCROLL,
     .id = ID_PANEL_SCROLL,
     .state = offsetof(df_movie_view_block, panel_scroll),
     .style = UI_SCROLL_VERTICAL,
     .children = 1},
	{.kind = UI_COLUMN, .pad = 10, .gap = DF_GAP_CONTROL, .children = 15},
	{.kind = UI_COLUMN,
     .id = ID_INFO_PANEL,
     .pad = 8,
     .gap = DF_GAP_COMPACT,
     .flags = UI_PANEL,
     .state = offsetof(df_movie_view_block, info_panel),
     .children = 2},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_MOVIE_INFO_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_MOVIES,
     .state = offsetof(df_movie_view_block, info_icon)},
	{.kind = UI_LABEL,
     .id = ID_INFO_HEADING,
     .grow = 1,
     .flags = UI_WRAP,
     .label = DF_T_MOVIE_TITLE,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_movie_view_block, info_heading)},
	{.kind = UI_LABEL,
     .id = ID_INFO_TEXT,
     .flags = UI_WRAP,
     .state = offsetof(df_movie_view_block, info_text),
     .buffer = offsetof(df_movie_view_block, info_text_buf),
     .capacity = sizeof(((df_movie_view_block*)0)->info_text_buf)},
	{.kind = UI_LABEL,
     .id = ID_MOVIE_TITLE,
     .label = DF_T_MOVIE_SETTINGS_TITLE,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_movie_view_block, movie_title)},
	{.kind = UI_CHECK,
     .id = ID_SHORT_CHECK,
     .label = DF_T_MOVIE_SHORT,
     .state = offsetof(df_movie_view_block, short_check)},
	{.kind = UI_LABEL,
     .id = ID_OUTPUT_TEXT,
     .flags = UI_WRAP,
     .state = offsetof(df_movie_view_block, output_text),
     .buffer = offsetof(df_movie_view_block, output_text_buf),
     .capacity = sizeof(((df_movie_view_block*)0)->output_text_buf)},
	{.kind = UI_BUTTON,
     .id = ID_SHORTS_BUTTON,
     .label = DF_T_MOVIE_RENDER_SHORTS,
     .icon = DF_ICON_VIDEO,
     .state = offsetof(df_movie_view_block, shorts_button)},
	{.kind = UI_SEPARATOR, .id = ID_CLIP_DIVIDER, .state = offsetof(df_movie_view_block, clip_divider)},
	{.kind = UI_LABEL,
     .id = ID_CLIP_TITLE,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_movie_view_block, clip_title),
     .buffer = offsetof(df_movie_view_block, clip_title_buf),
     .capacity = sizeof(((df_movie_view_block*)0)->clip_title_buf)},
	{.kind = UI_LABEL,
     .id = ID_CLIP_TEXT,
     .flags = UI_WRAP,
     .state = offsetof(df_movie_view_block, clip_text),
     .buffer = offsetof(df_movie_view_block, clip_text_buf),
     .capacity = sizeof(((df_movie_view_block*)0)->clip_text_buf)},
	{.kind = UI_CANVAS, .id = ID_TRIM_CANVAS, .height = 175, .state = offsetof(df_movie_view_block, trim_canvas)},
	{.kind = UI_CANVAS, .id = ID_SONG_CANVAS, .height = 36, .state = offsetof(df_movie_view_block, song_canvas)},
	{.kind = UI_LABEL,
     .id = ID_HOLD_LABEL,
     .label = DF_T_MOVIE_TEXT_LENGTH,
     .flags = UI_WRAP,
     .state = offsetof(df_movie_view_block, hold_label)},
	{.kind = UI_ROW, .id = ID_HOLD_ROW, .gap = 6, .state = offsetof(df_movie_view_block, hold_row), .children = 2},
	{.kind = UI_SLIDER,
     .id = ID_HOLD_SLIDER,
     .label = DF_T_MOVIE_TEXT_LENGTH,
     .grow = 1,
     .min = 1.0,
     .max = 600.0,
     .step = 1.0,
     .state = offsetof(df_movie_view_block, hold_slider)},
	{.kind = UI_NUMBER,
     .id = ID_HOLD_VALUE,
     .label = DF_T_MOVIE_TEXT_LENGTH,
     .width = 64,
     .style = UI_NUMBER_PLAIN,
     .min = 0.1,
     .max = 60.0,
     .step = 0.1,
     .state = offsetof(df_movie_view_block, hold_value)},
	{.kind = UI_LABEL,
     .id = ID_TEXT_LABEL,
     .state = offsetof(df_movie_view_block, text_label),
     .buffer = offsetof(df_movie_view_block, text_label_buf),
     .capacity = sizeof(((df_movie_view_block*)0)->text_label_buf)},
	{.kind = UI_EDIT,
     .id = ID_TEXT_EDIT,
     .style = UI_EDIT_MULTILINE,
     .label = DF_T_MOVIE_SCREEN_TEXT,
     .height = 76,
     .flags = UI_WRAP,
     .state = offsetof(df_movie_view_block, text_edit),
     .buffer = offsetof(df_movie_view_block, text_edit_buf),
     .capacity = sizeof(((df_movie_view_block*)0)->text_edit_buf),
     .extra = offsetof(df_movie_view_block, text_edit_undo),
     .extra_capacity = sizeof(((df_movie_view_block*)0)->text_edit_undo)},
	{.kind = UI_CHECK,
     .id = ID_STABILIZE_CHECK,
     .label = DF_T_MOVIE_STABILIZE,
     .state = offsetof(df_movie_view_block, stabilize_check)},
};

/* ---- Internal data structures -------------------------------------------------------------------------------- */

typedef struct df_movie_frame_key
{
	dd_string path; /* interned */
	int32_t time_ms;
	int32_t max_dim;
	int32_t song;
	bool upright;
} df_movie_frame_key;

static inline bool df_movie_frame_key_eq(const df_movie_frame_key* a, const df_movie_frame_key* b)
{
	return a->time_ms == b->time_ms && a->max_dim == b->max_dim && a->song == b->song && a->upright == b->upright &&
	       dd_string_eq(a->path, b->path);
}

typedef struct df_movie_cache_entry
{
	df_movie_frame_key key;
	const df_image* surface; /* retained */
	uint64_t lru_stamp;
} df_movie_cache_entry;

typedef struct df_movie_peaks_entry
{
	df_movie_frame_key source;
	df_array peaks; /* uint8_t */
} df_movie_peaks_entry;

typedef struct df_movie_frame_req
{
	df_movie_frame_key key;
	bool is_photo;
	size_t slot;
	double tolerance;
	bool urgent;
} df_movie_frame_req;

typedef struct df_movie_slot_state
{
	dd_string path;
	int32_t song;
	df_movie_frame_key shown;
	const df_image* surface; /* retained */
} df_movie_slot_state;

typedef struct df_movie_slot_decoders
{
	df_av_format_decoder* decoders[DF_SLOT_COUNT];
	df_movie_audio_frames* audio[DF_SLOT_COUNT];
} df_movie_slot_decoders;

typedef struct df_movie_source_cache
{
	df_movie_slot_decoders decoders;
	df_array cache;  /* df_movie_cache_entry */
	df_array failed; /* df_movie_frame_key */
	df_array peaks;  /* df_movie_peaks_entry */
	df_movie_frame_key peaks_source;
	df_cancel peaks_cancel;
	uint32_t peaks_cancel_gen;
	bool peaks_pending;
	df_movie_slot_state slots[DF_SLOT_COUNT];
	df_array queue; /* df_movie_frame_req */
	size_t bytes;
	uint64_t generation;
	uint64_t lru_counter;
	bool in_flight;
} df_movie_source_cache;

typedef struct df_movie_strip_tex
{
	df_movie_frame_key key;
	const df_image* surface; /* retained */
	draw_texture_ref texture;
} df_movie_strip_tex;

typedef struct df_movie_held_frame
{
	const df_image* surface; /* retained */
	draw_texture_ref texture;
} df_movie_held_frame;

typedef struct df_movie_preview_text
{
	char text[DF_MOVIE_TEXT_CAP];
	ld_size frame;
	df_movie_kind kind;
	df_movie_text_layer drawn;
	draw_texture_ref texture;
} df_movie_preview_text;

typedef struct df_movie_preview_screen
{
	char text[DF_MOVIE_TEXT_CAP];
	ld_size frame;
	df_movie_kind kind;
	df_image* surface; /* retained */
	draw_texture_ref texture;
	uint64_t drawn;
} df_movie_preview_screen;

typedef struct df_movie_preview_backdrop
{
	const df_image* source; /* retained */
	draw_texture_ref texture;
} df_movie_preview_backdrop;

typedef struct df_movie_preview_source
{
	df_av_session* session; /* retained */
	dd_string path;
	int32_t index;
	bool opening;
	bool has_sought;
	double sought;
	draw_texture_ref texture;
} df_movie_preview_source;

typedef struct df_movie_preview_audio
{
	dd_string path;
	int32_t song;
	double start;
	double end;
	int32_t sample_rate;
	const df_bytes* pcm; /* retained; holds int16_t array */
	uint64_t wanted;
	uint64_t source_generation;
	bool loading;
} df_movie_preview_audio;

typedef struct df_movie_song_parts
{
	ld_rectf label;
	ld_rectf chips[DF_MAX_SONG_CHIPS];
	size_t chip_count;
	ld_rectf previous;
	ld_rectf counter;
	ld_rectf next;
	float height;
} df_movie_song_parts;

typedef void df_movie_save_complete_fn(void* ctx, bool saved);

typedef enum df_movie_after_save_kind
{
	DF_AFTER_SAVE_NONE = 0,
	DF_AFTER_SAVE_EXIT_VIEW,
	DF_AFTER_SAVE_QUIT_WINDOW,
	DF_AFTER_SAVE_LOAD_PROJECT
} df_movie_after_save_kind;

typedef struct df_view_movie_state
{
	df_movie_view_block block;
	df_movie_source_cache sources;

	/* Timeline strip state (in dips) */
	ld_rectf timeline_bounds;
	float timeline_scroll;
	float timeline_tile_cx;
	float timeline_tile_cy;
	float timeline_pad;
	float timeline_scrollbar_cy;
	float timeline_scale;
	bool has_pending_reveal;
	size_t pending_reveal;
	int32_t drag_from;
	int32_t drag_to;
	bool has_external_drop;
	int32_t external_drop_to;
	ld_pointf drag_loc;
	double edge_scroll_last;
	df_array strip_textures; /* df_movie_strip_tex */
	df_array strip_drawn;    /* df_movie_frame_key */
	bool timeline_held;
	bool timeline_collapse_on_release;
	int32_t timeline_pressed_index;
	ld_pointf timeline_drag_start;
	bool scrollbar_tracking;
	float scrollbar_grab_offset;

	/* Trim control state (in dips) */
	ld_rectf trim_bounds;
	double trim_start;
	double trim_end;
	double trim_limit;
	int32_t trim_tracking;
	int32_t trim_last_handle;
	bool trim_held;
	float trim_press_x;
	double trim_press_time;
	size_t trim_clip_index;
	dd_string trim_clip_path;
	df_movie_held_frame trim_in_frame;
	df_movie_held_frame trim_out_frame;
	int32_t trim_btn_pressed; /* 0 none, 1 play, 2 reset */

	/* Song control state (in dips) */
	ld_rectf song_bounds;
	df_movie_song_parts song_parts;
	int32_t song_pressed_target;

	/* Preview & transport layout (in dips) */
	ld_sizef extent;
	ld_rectf preview_bounds;
	ld_rectf transport_bounds;
	ld_rectf scrubber_bounds;
	ld_rectf play_bounds;
	ld_rectf prev_bounds;
	ld_rectf next_bounds;
	int32_t transport_btn_pressed; /* 0 none, 1 prev, 2 play, 3 next */

	/* Strip splitter */
	ld_rectf splitter_bounds;
	float splitter_height;
	float splitter_min_strip;
	float splitter_min_above;
	float splitter_outer_bottom;
	bool splitter_tracking;
	bool splitter_hot;

	/* Scrubber drag */
	bool scrubber_held;
	double scrubber_press_playhead;

	/* Preview textures & caches */
	draw_texture_ref texture_a;
	draw_texture_ref texture_b;
	const df_image* drawn_a; /* retained */
	const df_image* drawn_b; /* retained */
	df_movie_preview_text caption_layer;
	df_movie_preview_screen screens[2];
	uint64_t screens_drawn;
	df_movie_preview_backdrop backdrops[2];
	df_movie_preview_source preview_sources[DF_AV_MAX_FRAME_SESSIONS];

	/* Preview audio */
	df_movie_preview_audio preview_audio[DF_PREVIEW_AUDIO_WINDOWS];
	uint64_t preview_audio_wanted;
	pf_audio_output preview_device;
	df_audio_buffer preview_audio_buffer;
	double preview_audio_time;
	int32_t preview_audio_generation;
	int32_t preview_audio_rate;
	uint64_t preview_audio_source_generation;
	bool preview_audio_priming;
	uint64_t preview_audio_priming_since;

	/* Playback */
	double last_tick;
	int64_t painted_frame;
	df_av_session* clip_session; /* retained */
	dd_string clip_session_path;
	uint64_t clip_session_request;
	draw_texture_ref clip_texture;
	bool has_preview_override;
	double preview_override;
	bool show_focus_frame;

	/* Render & I/O. A render and the project's I/O belong to this state, which outlives each showing of the view, so
	   their results are matched by their own generations alone. */
	df_view_progress progress;
	struct movie_render_control_ref* render_control; /* the view's reference while it shows a movie render */
	df_cancel render_cancel;
	uint32_t render_cancel_gen;
	size_t render_generation;
	char status[DF_LINE_CAP];
	char title[DF_NAME_CAP];
	bool project_io_active;
	size_t project_io_generation;
	size_t probe_generation;
	df_hash probe_retries; /* df_hash_string_nocase(path) -> retry count */

	/* Save/confirm continuation */
	df_movie_after_save_kind after_save_kind;
	dd_string after_save_load_path;
	bool suppress_text_change;
	int32_t shown_songs;
	bool shown_text_item;
	df_view_bars cached_bars;
	df_view_menu cached_menu;
} df_view_movie_state;

static df_view_movie_state state = {
	.block = {.view = {.def = movie_view_def,
                       .count = sizeof(movie_view_def) / sizeof(movie_view_def[0]),
                       .size = sizeof(df_movie_view_block),
                       .name = DD_STR("movie")}},
	.sources =
		{
			.cache = {.stride = sizeof(df_movie_cache_entry)},
			.failed = {.stride = sizeof(df_movie_frame_key)},
			.peaks = {.stride = sizeof(df_movie_peaks_entry)},
			.queue = {.stride = sizeof(df_movie_frame_req)},
		},
	.strip_textures = {.stride = sizeof(df_movie_strip_tex)},
	.strip_drawn = {.stride = sizeof(df_movie_frame_key)},
	.probe_retries = {0},
	.preview_sources = {{.index = -1}, {.index = -1}},
	.drag_from = -1,
	.drag_to = -1,
	.trim_tracking = -1,
	.painted_frame = -1,
};

/* Forward declarations */
static void movie_view_changed(bool relayout);
static void movie_view_read_document(void);
static void movie_view_probe_clips(void);
static void movie_view_stop_playback(void);
static void movie_view_rewind_clip_player(void);
static void movie_view_show_focused_clip(void);
static void movie_view_seek(double time);
static void movie_view_retire_source_state(void);
static void movie_view_close_clip_session(void);
static void movie_view_close_preview_sources(void);
static void movie_view_stop_preview_audio(void);
static void movie_view_start_preview_audio(void);
static void movie_view_reset_preview_audio(void);
static void movie_view_pump_preview_audio(void);
static void movie_view_load_project(dd_string path, bool confirmed);
static void movie_view_save_project_with_after(df_movie_after_save_kind after_kind, dd_string load_path);
static bool movie_view_confirm_render_cancel(df_movie_after_save_kind after_kind, dd_string load_path);
static bool movie_view_confirm_save_or_discard(df_movie_after_save_kind after_kind, dd_string load_path);
static void movie_view_discard_timeline(void);
static void movie_view_invalidate_canvas(void);
static void movie_view_invalidate_controls(void);
static void movie_view_sources_clear(void);

/* ---- Small helpers ------------------------------------------------------------------------------------------- */

static inline ld_rectf rectf_edges(float l, float t, float r, float b)
{
	return (ld_rectf){l, t, r - l, b - t};
}

static inline bool rectf_contains(ld_rectf r, ld_pointf p)
{
	return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

static dd_string movie_videos_folder(dd_slice_u8 buf)
{
	dd_string out = {0};
	dd_error err = {0};
	if (sys_known_folder_path(SYS_KNOWN_VIDEO, buf, &out, &err) != DD_OK)
	{
		return df_string_empty();
	}
	return out;
}

static double movie_quantize(double time)
{
	return round(time / DF_MOVIE_FRAME_STEP_SECONDS) * DF_MOVIE_FRAME_STEP_SECONDS;
}

static dd_string movie_format_clock(double seconds, dd_slice_u8 out)
{
	const double clamped = seconds > 0.0 ? (seconds < (double)INT32_MAX ? seconds : (double)INT32_MAX) : 0.0;
	const int32_t total = (int32_t)clamped;
	char buf[32];
	const int n = snprintf(buf, sizeof buf, "%d:%02d", total / 60, total % 60);
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, n > 0 ? (size_t)n : 0));
}

static double movie_duration_now(void)
{
	const df_movie_view_state* mvs = df_app_movie_view_state();
	df_movie_timing timing;
	df_movie_timing_init(&timing);
	if (df_movie_project_timing(mvs->project, &timing) != DD_OK)
	{
		df_movie_timing_free(&timing);
		return 0.0;
	}
	const double d = timing.duration;
	df_movie_timing_free(&timing);
	return d;
}

static void movie_collect_media_paths(const df_item_set* items, df_array* out_paths)
{
	df_array_init(out_paths, sizeof(dd_string));
	if (!items)
	{
		return;
	}
	const size_t count = df_item_set_count(items);
	for (size_t i = 0; i < count; ++i)
	{
		const df_item* item = df_item_set_at(items, i);
		if (!df_is_movie_source(item->ft))
		{
			continue;
		}
		char path_buf[DF_PATH_CAP];
		const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
		dd_string* slot = (dd_string*)df_array_push(out_paths);
		const dd_status st = slot ? df_intern_checked(path, slot) : DD_NO_MEMORY;
		if (st != DD_OK)
		{
			df_array_clear(out_paths);
			df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(st), NULL, NULL);
			return;
		}
	}
}

static dd_string movie_source_patterns(dd_slice_u8 out)
{
	size_t used = 0;
	const df_file_type_ref_view types = df_all_file_types();
	for (size_t i = 0; i < types.len; ++i)
	{
		const df_file_type* ft = types.p[i];
		if (!df_is_movie_source(ft))
		{
			continue;
		}
		dd_string ext = ft->extension;
		size_t pos = 0;
		while (pos < ext.len)
		{
			size_t comma = pos;
			while (comma < ext.len && ext.p[comma] != ',')
			{
				comma++;
			}
			dd_string part = txt_str_trim(dd_string_make(ext.p + pos, comma - pos));
			if (part.len > 0)
			{
				if (used > 0 && used + 1 < out.len)
				{
					out.p[used++] = ';';
				}
				if (used + 2 + part.len < out.len)
				{
					out.p[used++] = '*';
					out.p[used++] = '.';
					memcpy(out.p + used, part.p, part.len);
					used += part.len;
				}
			}
			pos = comma + 1;
		}
	}
	if (used < out.len)
	{
		out.p[used] = '\0';
	}
	return dd_string_make(out.p, used);
}

/* A movie render's control, held by the view while it shows the render and by the worker's payload while that lives,
   so a Cancel never writes into a control the other has freed. Its fields are atomics, the one thing holders write. */
typedef struct movie_render_control_ref
{
	df_shared shared;
	df_movie_render_control control;
} movie_render_control_ref;

static movie_render_control_ref* movie_render_control_ref_make(void)
{
	movie_render_control_ref* ref = (movie_render_control_ref*)df_shared_alloc(sizeof *ref,
	                                                                           DF_SHARED_MOVIE_RENDER_CONTROL, NULL);
	if (ref != NULL)
	{
		df_movie_render_control_init(&ref->control);
	}
	return ref;
}

static void movie_render_control_ref_drop(movie_render_control_ref** ref)
{
	if (*ref != NULL)
	{
		df_shared_release(&(*ref)->shared);
		*ref = NULL;
	}
}

void df_movie_render_control_init(df_movie_render_control* c)
{
	if (!c)
	{
		return;
	}
	c->cancelled = 0;
	c->claim = 0;
}

void df_movie_render_control_cancel(df_movie_render_control* c)
{
	if (!c)
	{
		return;
	}
	sys_atomic_store_u32(&c->cancelled, 1);
	uint32_t expected = 0;
	sys_atomic_compare_exchange_u32(&c->claim, &expected, 1);
}

bool df_movie_render_control_claim_publication(df_movie_render_control* c)
{
	if (!c)
	{
		return false;
	}
	uint32_t expected = 0;
	return sys_atomic_compare_exchange_u32(&c->claim, &expected, 2);
}

bool df_movie_render_control_is_cancelled(const df_movie_render_control* c)
{
	if (!c)
	{
		return false;
	}
	return sys_atomic_load_u32(&c->cancelled) != 0;
}

void df_movie_shorts_result_init(df_movie_shorts_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->made, sizeof(dd_string));
}

void df_movie_shorts_result_free(df_movie_shorts_result* r)
{
	if (!r)
	{
		return;
	}
	df_array_free(&r->made);
}

void df_movie_text_layer_free(df_movie_text_layer* layer)
{
	if (!layer)
	{
		return;
	}
	if (layer->surface)
	{
		df_image_release(layer->surface);
		layer->surface = NULL;
	}
}

const df_image* df_upright_movie_frame(const df_image* surface)
{
	if (!surface)
	{
		return NULL;
	}
	const dd_orientation o = surface->orientation;
	if (o == DD_ORIENTATION_TOP_LEFT || o == DD_ORIENTATION_NONE)
	{
		return df_image_retain(surface);
	}

	const draw_simple_transform tr = draw_orientation_transform(o);
	const ld_size src_dim = {surface->pixels.width, surface->pixels.height};
	const ld_size dst_dim = df_upright_movie_extent(src_dim, o);
	df_image* turned = df_image_create(surface->pixels.format, dst_dim.width, dst_dim.height);
	if (!turned)
	{
		return df_image_retain(surface);
	}
	if (draw_surface_transform(df_image_view(surface), tr, turned->pixels) != DD_OK)
	{
		df_image_release(turned);
		return df_image_retain(surface);
	}
	turned->orientation = DD_ORIENTATION_TOP_LEFT;
	return turned;
}

void df_movie_project_filters(pf_file_filter out[1], char pattern_buf[16])
{
	df_text_copy(dd_slice_of(pattern_buf, 16), df_cs("*.dfv"));
	out[0].name = df_tt(DF_T_MOVIE_PROJECT_FILES);
	out[0].patterns = df_cs(pattern_buf);
}

dd_string df_write_movie_project_file(dd_string path, dd_string text, bool fail_if_exists, dd_slice_u8 err_out)
{
	return df_save_file_replacing(path, (dd_view_u8){(const uint8_t*)text.p, text.len}, fail_if_exists, err_out);
}

bool df_movie_opening_is_quiet(dd_view_i16 pcm, int32_t sample_rate)
{
	const int32_t rate = sample_rate > 0 ? sample_rate : 0;
	const size_t heard = (size_t)llround(DF_MOVIE_CROSSFADE_SECONDS * (double)rate) * 2;
	const size_t n = pcm.len < heard ? pcm.len : heard;
	return df_movie_sound_is_quiet((dd_view_i16){pcm.p, n});
}

static bool movie_path_list_contains(const df_array* paths, dd_string path)
{
	for (size_t i = 0; i < paths->count; ++i)
	{
		const dd_string* p = (const dd_string*)df_array_at(paths, i);
		if (df_text_ieq(*p, path))
		{
			return true;
		}
	}
	return false;
}

static ld_rect movie_fit_into(ld_size source, ld_size canvas)
{
	const ld_size fitted = draw_scale_dimensions_to_size(source, canvas, false);
	const int32_t x = (canvas.width - fitted.width) / 2;
	const int32_t y = (canvas.height - fitted.height) / 2;
	return (ld_rect){x, y, x + fitted.width, y + fitted.height};
}

static ld_rectf movie_fit_into_f(ld_size source, ld_rectf bounds)
{
	if (source.width <= 0 || source.height <= 0 || bounds.width <= 0.0f || bounds.height <= 0.0f)
	{
		return (ld_rectf){0, 0, 0, 0};
	}
	const ld_size limit = {(int32_t)lroundf(bounds.width), (int32_t)lroundf(bounds.height)};
	const ld_size fitted = draw_scale_dimensions_to_size(source, limit, false);
	const float cx = bounds.x + bounds.width * 0.5f;
	const float cy = bounds.y + bounds.height * 0.5f;
	const float hw = (float)fitted.width * 0.5f;
	const float hh = (float)fitted.height * 0.5f;
	return rectf_edges(cx - hw, cy - hh, cx + hw, cy + hh);
}

static void movie_write_device_samples(uint8_t* dest, const int32_t* mixed, size_t mixed_len, uint32_t channels,
                                       uint32_t sample_format)
{
	const size_t frames = mixed_len / 2;
	for (size_t f = 0; f < frames; ++f)
	{
		for (uint32_t ch = 0; ch < channels; ++ch)
		{
			const size_t index = f * channels + ch;
			const int32_t value = ch < 2 ? df_clamp_i32(mixed[f * 2 + ch], -32768, 32767) : 0;
			if (sample_format == PF_SAMPLE_F32)
			{
				((float*)dest)[index] = (float)value / 32768.0f;
			}
			else if (sample_format == PF_SAMPLE_S16)
			{
				((int16_t*)dest)[index] = (int16_t)value;
			}
			else if (sample_format == PF_SAMPLE_S32)
			{
				((int32_t*)dest)[index] = value << 16;
			}
		}
	}
}

/* ---- Text screens, captions, and Short backdrops ------------------------------------------------------------- */

static void movie_shadow_box_widths(double sigma, int32_t out[3])
{
	const double passes = 3.0;
	const double ideal = sqrt(12.0 * sigma * sigma / passes + 1.0);
	int32_t lower = (int32_t)floor(ideal);
	if (lower < 1)
	{
		lower = 1;
	}
	if (lower % 2 == 0)
	{
		lower--;
	}
	const int32_t upper = lower + 2;
	const long narrow = lround((12.0 * sigma * sigma - passes * lower * lower - 4.0 * passes * lower - 3.0 * passes) /
	                           (-4.0 * lower - 4.0));
	for (int32_t i = 0; i < 3; ++i)
	{
		out[i] = (int32_t)i < narrow ? lower : upper;
	}
}

static void movie_blur_rows(const float* in, float* out, int32_t width, int32_t height, int32_t radius)
{
	const float scale = 1.0f / (float)(radius * 2 + 1);
	for (int32_t y = 0; y < height; ++y)
	{
		const float* row = in + (size_t)y * (size_t)width;
		float* dst = out + (size_t)y * (size_t)width;
		float sum = 0.0f;
		for (int32_t x = 0; x < radius && x < width; ++x)
		{
			sum += row[x];
		}
		for (int32_t x = 0; x < width; ++x)
		{
			if (x + radius < width)
			{
				sum += row[x + radius];
			}
			dst[x] = sum * scale;
			if (x >= radius)
			{
				sum -= row[x - radius];
			}
		}
	}
}

static void movie_blur_columns(const float* in, float* out, int32_t width, int32_t height, int32_t radius, float* sums)
{
	const float scale = 1.0f / (float)(radius * 2 + 1);
	memset(sums, 0, (size_t)width * sizeof(float));
	for (int32_t y = 0; y < radius && y < height; ++y)
	{
		const float* r = in + (size_t)y * (size_t)width;
		for (int32_t x = 0; x < width; ++x)
		{
			sums[x] += r[x];
		}
	}
	for (int32_t y = 0; y < height; ++y)
	{
		if (y + radius < height)
		{
			const float* r = in + (size_t)(y + radius) * (size_t)width;
			for (int32_t x = 0; x < width; ++x)
			{
				sums[x] += r[x];
			}
		}
		float* dst = out + (size_t)y * (size_t)width;
		for (int32_t x = 0; x < width; ++x)
		{
			dst[x] = sums[x] * scale;
		}
		if (y >= radius)
		{
			const float* r = in + (size_t)(y - radius) * (size_t)width;
			for (int32_t x = 0; x < width; ++x)
			{
				sums[x] -= r[x];
			}
		}
	}
}

static df_movie_text_layer movie_shadow_text(df_image* letters, ld_point at, ld_size frame, double font_px)
{
	const double sigma = font_px * DF_MOVIE_SHADOW_SIGMA > 1.0 ? font_px * DF_MOVIE_SHADOW_SIGMA : 1.0;
	const int32_t spread = (int32_t)ceil(sigma * 3.0);
	const int32_t size_cx = letters->pixels.width;
	const int32_t size_cy = letters->pixels.height;
	const int32_t left = df_clamp_i32(at.x, 0, spread);
	const int32_t top = df_clamp_i32(at.y, 0, spread);
	const int32_t right = df_clamp_i32(frame.width - (at.x + size_cx), 0, spread);
	const int32_t bottom = df_clamp_i32(frame.height - (at.y + size_cy), 0, spread);
	const int32_t width = size_cx + left + right;
	const int32_t height = size_cy + top + bottom;

	const dd_allocator* alloc = df_alloc();
	const size_t plane_count = (size_t)width * (size_t)height;
	const size_t plane_bytes = plane_count * sizeof(float);
	float* plane = (float*)dd_alloc(alloc, plane_bytes);
	float* across = (float*)dd_alloc(alloc, plane_bytes);
	float* sums = (float*)dd_alloc(alloc, (size_t)width * sizeof(float));

	if (!plane || !across || !sums)
	{
		if (plane)
		{
			dd_free(alloc, plane, plane_bytes);
		}
		if (across)
		{
			dd_free(alloc, across, plane_bytes);
		}
		if (sums)
		{
			dd_free(alloc, sums, (size_t)width * sizeof(float));
		}
		df_movie_text_layer fallback = {letters, at, {0, 0, size_cx, size_cy}};
		return fallback;
	}

	memset(plane, 0, plane_bytes);
	for (int32_t y = 0; y < size_cy; ++y)
	{
		const uint8_t* src = letters->pixels.pixels + (ptrdiff_t)y * letters->pixels.stride;
		float* dst = plane + (size_t)(y + top) * (size_t)width + (size_t)left;
		for (int32_t x = 0; x < size_cx; ++x)
		{
			dst[x] = (float)src[(size_t)x * 4 + 3] / 255.0f;
		}
	}

	int32_t boxes[3] = {1, 1, 1};
	movie_shadow_box_widths(sigma, boxes);
	for (int32_t i = 0; i < 3; ++i)
	{
		const int32_t radius = boxes[i] / 2;
		movie_blur_rows(plane, across, width, height, radius);
		movie_blur_columns(across, plane, width, height, radius, sums);
	}

	df_image* surface = df_image_create(DD_PIXEL_BGRA8, width, height);
	if (!surface)
	{
		dd_free(alloc, plane, plane_bytes);
		dd_free(alloc, across, plane_bytes);
		dd_free(alloc, sums, (size_t)width * sizeof(float));
		df_movie_text_layer fallback = {letters, at, {0, 0, size_cx, size_cy}};
		return fallback;
	}

	for (int32_t y = 0; y < height; ++y)
	{
		uint8_t* dst = surface->pixels.pixels + (ptrdiff_t)y * surface->pixels.stride;
		const float* shadow = plane + (size_t)y * (size_t)width;
		const int32_t letter_y = y - top;
		const uint8_t* src = (letter_y >= 0 && letter_y < size_cy)
		                         ? letters->pixels.pixels + (ptrdiff_t)letter_y * letters->pixels.stride
		                         : NULL;

		for (int32_t x = 0; x < width; ++x)
		{
			const float sv = shadow[x] * DF_MOVIE_SHADOW_GAIN;
			const float s = (sv < 1.0f ? sv : 1.0f) * DF_MOVIE_SHADOW_OPACITY;
			const int32_t letter_x = x - left;
			const uint8_t* letter = (src && letter_x >= 0 && letter_x < size_cx) ? src + (size_t)letter_x * 4 : NULL;
			const float t = letter ? (float)letter[3] / 255.0f : 0.0f;
			const float a = t + s * (1.0f - t);
			uint8_t* p = dst + (size_t)x * 4;

			if (a <= 0.0f)
			{
				p[0] = 0;
				p[1] = 0;
				p[2] = 0;
				p[3] = 0;
				continue;
			}

			const float share = t / a;
			for (int32_t c = 0; c < 3; ++c)
			{
				p[c] = letter ? (uint8_t)lroundf((float)letter[c] * share) : 0;
			}
			const long ia = lroundf(a * 255.0f);
			p[3] = (uint8_t)(ia < 0 ? 0 : (ia > 255 ? 255 : ia));
		}
	}

	dd_free(alloc, plane, plane_bytes);
	dd_free(alloc, across, plane_bytes);
	dd_free(alloc, sums, (size_t)width * sizeof(float));
	df_image_release(letters);

	df_movie_text_layer result = {
		surface,
		{at.x - left, at.y - top},
		{left, top, left + size_cx, top + size_cy},
	};
	return result;
}

static bool movie_text_has_non_ws(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
		{
			return true;
		}
	}
	return false;
}

df_movie_text_layer df_draw_movie_text(dd_string text, df_movie_text_kind kind, ld_size frame, df_movie_kind movie)
{
	df_movie_text_layer result = {0};
	if (!movie_text_has_non_ws(text) || kind == DF_MOVIE_TEXT_NONE || frame.width <= 0 || frame.height <= 0)
	{
		return result;
	}

	const bool is_short = movie == DF_MOVIE_KIND_YOUTUBE_SHORT;
	const double width_frac = is_short ? 1.0 - 2.0 * DF_MOVIE_SHORT_SIDE_RESERVE : DF_MOVIE_TEXT_WIDTH;
	const int32_t usable_cy = is_short ? (int32_t)((double)frame.height * (1.0 - DF_MOVIE_SHORT_BOTTOM_RESERVE))
	                                   : frame.height;
	const double caption_margin = is_short ? DF_MOVIE_SHORT_BOTTOM_RESERVE + DF_MOVIE_SHORT_CAPTION_GAP
	                                       : DF_MOVIE_CAPTION_MARGIN;

	const bool is_caption = kind == DF_MOVIE_TEXT_CAPTION;
	const int32_t side = frame.width < frame.height ? frame.width : frame.height;
	const int32_t room_cx = df_max_i32(1, (int32_t)((double)frame.width * width_frac));
	const int32_t room_cy = df_max_i32(1, (int32_t)((double)usable_cy * DF_MOVIE_TEXT_HEIGHT));
	double font_px = (double)side * (is_caption ? DF_MOVIE_CAPTION_TEXT_SIZE : DF_MOVIE_SCREEN_TEXT_SIZE);
	if (font_px < DF_MOVIE_MIN_TEXT_PX)
	{
		font_px = DF_MOVIE_MIN_TEXT_PX;
	}

	const dd_allocator* alloc = df_alloc();
	draw_text_host host = {0};
	if (pf_native_text_host(&host) != DD_OK)
	{
		return result;
	}

	draw_text_cache* tc = NULL;
	const draw_text_cache_config tc_cfg = {.fonts = 16,
	                                       .entries = 64,
	                                       .arena_bytes = 64 * 1024,
	                                       .scratch_glyphs = 16384,
	                                       .scratch_lines = 1024};
	if (draw_text_cache_create(&host, &tc_cfg, alloc, &tc) != DD_OK)
	{
		pf_native_text_host_free(&host);
		return result;
	}

	draw_atlas* atlas = NULL;
	const draw_atlas_config atlas_cfg = {.initial_side = 512,
	                                     .max_side = 1024,
	                                     .colour_max_side = 0,
	                                     .max_glyph_side = 512,
	                                     .entries = 1024};
	if (draw_atlas_create(&host, &atlas_cfg, alloc, &atlas) != DD_OK)
	{
		draw_text_cache_destroy(tc, alloc);
		pf_native_text_host_free(&host);
		return result;
	}

	dd_arena scratch = {0};
	dd_arena_init_growable(&scratch, alloc, 128 * 1024);
	const dd_arena_mark scratch_mark = dd_arena_save(&scratch);

	const draw_text_layout* layout = NULL;
	draw_font chosen_font = 0;
	ld_size extent = {0, 0};

	for (int32_t attempt = 0; attempt < 8; ++attempt)
	{
		dd_arena_restore(&scratch, scratch_mark);
		layout = NULL;
		draw_font font = 0;
		const draw_font_desc desc = {
			.family = df_cs("Segoe UI"),
			.size = (float)font_px,
			.weight = is_caption ? 400 : 700,
			.italic = false,
		};
		if (draw_font_make(tc, &desc, &font) != DD_OK ||
		    draw_text_layout_build(tc, &scratch, font, DRAW_TEXT_MULTILINE_CENTRE, text, room_cx, 0, &layout) !=
		        DD_OK ||
		    !layout)
		{
			if (font_px <= DF_MOVIE_MIN_TEXT_PX)
			{
				break;
			}
			font_px = font_px * 0.5;
			if (font_px < DF_MOVIE_MIN_TEXT_PX)
			{
				font_px = DF_MOVIE_MIN_TEXT_PX;
			}
			continue;
		}

		chosen_font = font;
		extent = layout->extent;
		if (extent.height <= room_cy && extent.width <= frame.width)
		{
			break;
		}

		const double floor_px = extent.width > frame.width ? 1.0 : DF_MOVIE_MIN_TEXT_PX;
		if (font_px <= floor_px)
		{
			break;
		}

		const double ry = extent.height > 0 ? (double)room_cy / (double)extent.height : 1.0;
		const double rx = extent.width > 0 ? (double)room_cx / (double)extent.width : 1.0;
		double fit = ry < rx ? ry : rx;
		if (fit > 1.0)
		{
			fit = 1.0;
		}
		font_px = font_px * fit * 0.98;
		if (font_px < floor_px)
		{
			font_px = floor_px;
		}
	}

	df_image* letters = NULL;
	if (layout && extent.width > 0 && extent.height > 0)
	{
		const draw_text_layout* tight = NULL;
		if (chosen_font != 0 &&
		    draw_text_layout_build(tc, &scratch, chosen_font, DRAW_TEXT_MULTILINE_CENTRE, text, extent.width, 0,
		                           &tight) == DD_OK &&
		    tight != NULL)
		{
			layout = tight;
		}
		letters = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
		if (letters)
		{
			draw_list list = {0};
			draw_recorder rec = draw_list_begin(&list, &scratch);
			draw_list_clear(&rec, (ld_rect){0, 0, extent.width, extent.height}, draw_color_rgba8(0, 0, 0, 0));
			draw_list_text(&rec, layout, (ld_point){0, 0}, draw_color_rgba8(255, 255, 255, 255),
			               (draw_highlight_view){NULL, 0});
			draw_list_end(&rec);

			draw_atlas_frame_begin(atlas);
			const draw_frame df = {
				.target = letters->pixels,
				.damage = {0, 0, extent.width, extent.height},
				.list = &list,
				.atlas = atlas,
			};
			if (draw_raster(&df, &scratch, NULL) != DD_OK)
			{
				df_image_release(letters);
				letters = NULL;
			}
		}
	}

	dd_arena_free(&scratch);
	draw_atlas_destroy(atlas, alloc);
	draw_text_cache_destroy(tc, alloc);
	pf_native_text_host_free(&host);

	if (!letters)
	{
		return result;
	}

	const int32_t top = is_caption
	                        ? frame.height - (int32_t)lround((double)frame.height * caption_margin) - extent.height
	                        : (usable_cy - extent.height) / 2;
	const ld_point at = {df_max_i32(0, (frame.width - extent.width) / 2), df_max_i32(0, top)};
	return movie_shadow_text(letters, at, frame, font_px);
}

df_image* df_draw_movie_screen(dd_string text, ld_size frame, df_movie_kind movie)
{
	if (frame.width <= 0 || frame.height <= 0)
	{
		return NULL;
	}
	df_image* screen = df_image_create(DD_PIXEL_BGRX8, frame.width, frame.height);
	if (!screen)
	{
		return NULL;
	}

	const bool has_words = movie_text_has_non_ws(text);
	const uint32_t bg = has_words ? DF_MOVIE_SCREEN_BACKGROUND : UINT32_C(0xff000000);
	for (int32_t y = 0; y < frame.height; ++y)
	{
		uint32_t* row = (uint32_t*)(screen->pixels.pixels + (ptrdiff_t)y * screen->pixels.stride);
		for (int32_t x = 0; x < frame.width; ++x)
		{
			row[x] = bg;
		}
	}

	df_movie_text_layer layer = df_draw_movie_text(text, DF_MOVIE_TEXT_SCREEN, frame, movie);
	if (layer.surface)
	{
		const int32_t cx = screen->pixels.width;
		const int32_t cy = screen->pixels.height;
		const int32_t sx = layer.surface->pixels.width;
		const int32_t sy = layer.surface->pixels.height;
		for (int32_t y = 0; y < sy; ++y)
		{
			const int32_t dy = layer.at.y + y;
			if (dy < 0 || dy >= cy)
			{
				continue;
			}
			const uint32_t* s = (const uint32_t*)(layer.surface->pixels.pixels +
			                                      (ptrdiff_t)y * layer.surface->pixels.stride);
			uint32_t* d = (uint32_t*)(screen->pixels.pixels + (ptrdiff_t)dy * screen->pixels.stride);
			const int32_t first = df_max_i32(0, -layer.at.x);
			const int32_t last = df_min_i32(sx, cx - layer.at.x);
			for (int32_t x = first; x < last; ++x)
			{
				const uint32_t in = s[x];
				const uint32_t a = in >> 24;
				if (a == 0)
				{
					continue;
				}
				const uint32_t out = d[layer.at.x + x];
				uint32_t res = UINT32_C(0xff000000);
				for (int32_t shift = 0; shift < 24; shift += 8)
				{
					const uint32_t sv = (in >> shift) & 0xffu;
					const uint32_t dv = (out >> shift) & 0xffu;
					res |= ((sv * a + dv * (255u - a) + 127u) / 255u) << shift;
				}
				d[layer.at.x + x] = res;
			}
		}
		df_movie_text_layer_free(&layer);
	}
	return screen;
}

bool df_movie_needs_backdrop(ld_size source, ld_size frame)
{
	if (source.width <= 0 || source.height <= 0 || frame.width <= 0 || frame.height <= 0)
	{
		return false;
	}
	const ld_size fitted = draw_scale_dimensions_to_size(source, frame, false);
	return fitted.width < frame.width - 1 || fitted.height < frame.height - 1;
}

df_image* df_make_movie_backdrop(const df_image* source, ld_size frame)
{
	if (!source || frame.width <= 0 || frame.height <= 0)
	{
		return NULL;
	}
	if (source->pixels.format != DD_PIXEL_BGRX8 && source->pixels.format != DD_PIXEL_BGRA8)
	{
		return NULL;
	}

	const int32_t src_cx = source->pixels.width;
	const int32_t src_cy = source->pixels.height;
	const ld_size small = {df_max_i32(4, frame.width / DF_MOVIE_BACKDROP_SCALE),
	                       df_max_i32(4, frame.height / DF_MOVIE_BACKDROP_SCALE)};
	const double cover_x = (double)small.width / (double)src_cx;
	const double cover_y = (double)small.height / (double)src_cy;
	const double cover = cover_x > cover_y ? cover_x : cover_y;
	const double crop_cx = (double)small.width / cover;
	const double crop_cy = (double)small.height / cover;
	const double left = ((double)src_cx - crop_cx) * 0.5;
	const double top = ((double)src_cy - crop_cy) * 0.5;

	const dd_allocator* alloc = df_alloc();
	const size_t plane_size = (size_t)small.width * (size_t)small.height;
	const size_t plane_bytes = plane_size * sizeof(float);
	float* planes[3] = {NULL, NULL, NULL};
	float* across = (float*)dd_alloc(alloc, plane_bytes);
	float* sums = (float*)dd_alloc(alloc, (size_t)small.width * sizeof(float));
	for (int32_t c = 0; c < 3; ++c)
	{
		planes[c] = (float*)dd_alloc(alloc, plane_bytes);
	}

	if (!across || !sums || !planes[0] || !planes[1] || !planes[2])
	{
		for (int32_t c = 0; c < 3; ++c)
		{
			if (planes[c])
			{
				dd_free(alloc, planes[c], plane_bytes);
			}
		}
		if (across)
		{
			dd_free(alloc, across, plane_bytes);
		}
		if (sums)
		{
			dd_free(alloc, sums, (size_t)small.width * sizeof(float));
		}
		return NULL;
	}

	for (int32_t y = 0; y < small.height; ++y)
	{
		const int32_t y0 = df_clamp_i32((int32_t)(top + (double)y * crop_cy / (double)small.height), 0, src_cy - 1);
		const int32_t y1 = df_clamp_i32((int32_t)(top + (double)(y + 1) * crop_cy / (double)small.height), y0 + 1,
		                                src_cy);
		for (int32_t x = 0; x < small.width; ++x)
		{
			const int32_t x0 = df_clamp_i32((int32_t)(left + (double)x * crop_cx / (double)small.width), 0, src_cx - 1);
			const int32_t x1 = df_clamp_i32((int32_t)(left + (double)(x + 1) * crop_cx / (double)small.width), x0 + 1,
			                                src_cx);
			uint64_t sum[3] = {0, 0, 0};
			for (int32_t sy = y0; sy < y1; ++sy)
			{
				const uint8_t* row = source->pixels.pixels + (ptrdiff_t)sy * source->pixels.stride + (size_t)x0 * 4;
				for (int32_t sx = 0; sx < x1 - x0; ++sx)
				{
					const uint8_t* pixel = row + (size_t)sx * 4;
					const uint32_t alpha = source->pixels.format == DD_PIXEL_BGRA8 ? pixel[3] : 255u;
					for (int32_t c = 0; c < 3; ++c)
					{
						sum[c] += pixel[c] * alpha;
					}
				}
			}
			const float count = (float)((y1 - y0) * (x1 - x0));
			const size_t at = (size_t)y * (size_t)small.width + (size_t)x;
			for (int32_t c = 0; c < 3; ++c)
			{
				planes[c][at] = (float)sum[c] / (count * 255.0f);
			}
		}
	}

	for (int32_t c = 0; c < 3; ++c)
	{
		movie_blur_rows(planes[c], across, small.width, small.height, DF_MOVIE_BACKDROP_BLUR_RADIUS);
		movie_blur_columns(across, planes[c], small.width, small.height, DF_MOVIE_BACKDROP_BLUR_RADIUS, sums);
	}

	df_image* result = df_image_create(DD_PIXEL_BGRX8, small.width, small.height);
	if (result)
	{
		for (int32_t y = 0; y < small.height; ++y)
		{
			uint8_t* d = result->pixels.pixels + (ptrdiff_t)y * result->pixels.stride;
			for (int32_t x = 0; x < small.width; ++x)
			{
				const size_t at = (size_t)y * (size_t)small.width + (size_t)x;
				for (int32_t c = 0; c < 3; ++c)
				{
					const float v = df_clamp_f32(planes[c][at] * DF_MOVIE_BACKDROP_BRIGHTNESS, 0.0f, 255.0f);
					d[(size_t)x * 4 + (size_t)c] = (uint8_t)v;
				}
				d[(size_t)x * 4 + 3] = 0xff;
			}
		}
	}

	for (int32_t c = 0; c < 3; ++c)
	{
		dd_free(alloc, planes[c], plane_bytes);
	}
	dd_free(alloc, across, plane_bytes);
	dd_free(alloc, sums, (size_t)small.width * sizeof(float));
	return result;
}

dd_string df_movie_short_name(const df_movie_clip* clip, dd_slice_u8 out)
{
	char title_buf[DF_NAME_CAP] = {0};
	char by_buf[DF_NAME_CAP] = {0};
	dd_string title = {0};
	dd_string by = {0};
	const df_file_type* ft = df_files_file_type_from_name(clip->path);

	if (ft && df_file_type_has_trait(ft, DF_FILE_TRAIT_SID_TUNE))
	{
		uint8_t head_buf[0x80];
		size_t read_len = 0;
		sys_file hf = {0};
		dd_error err = {0};
		const sys_open_mode read_mode = {.access = SYS_ACCESS_READ,
		                                 .disposition = SYS_OPEN_EXISTING,
		                                 .share = SYS_SHARE_ALL};
		if (sys_file_open(clip->path, read_mode, &hf, &err) == DD_OK)
		{
			sys_file_read_at(&hf, 0, dd_slice_of(head_buf, sizeof head_buf), &read_len, &err);
			sys_file_close(&hf);
		}
		if (read_len > 0)
		{
			const c64_sid_header_texts texts = c64_sid_read_header_texts((dd_view_u8){head_buf, read_len});
			title = df_text_copy(dd_slice_of(title_buf, sizeof title_buf), df_cs(texts.title));
			by = df_text_copy(dd_slice_of(by_buf, sizeof by_buf), df_cs(texts.author));
			if (clip->songs > 1 && clip->song > 0 && title.len > 0)
			{
				char num[16];
				const int n = snprintf(num, sizeof num, " #%d", (int)clip->song);
				if (n > 0)
				{
					title = df_text_append(dd_slice_of(title_buf, sizeof title_buf),
					                       dd_string_make((const uint8_t*)num, (size_t)n));
				}
			}
		}
	}
	else if (!clip->is_text)
	{
		df_file_scan_result sr = df_files_scan_file(NULL, clip->path, false, ft, df_string_empty(), (ld_size){0, 0},
		                                            LF_SCAN_INTENT_INSPECT, false);
		if (sr.success)
		{
			df_item_metadata md = {0};
			df_file_scan_result_to_props(&sr, &md);
			title = df_text_copy(dd_slice_of(title_buf, sizeof title_buf), md.title);
			by = df_text_copy(dd_slice_of(by_buf, sizeof by_buf), md.artist.len > 0 ? md.artist : md.album_artist);
		}
		df_file_scan_result_free(&sr);
	}

	if (title.len == 0)
	{
		return df_text_copy(out, df_path_stem(clip->path));
	}

	char name_buf[DF_NAME_CAP] = {0};
	df_text_copy(dd_slice_of(name_buf, sizeof name_buf), title);
	if (by.len > 0)
	{
		df_text_append(dd_slice_of(name_buf, sizeof name_buf), df_cs(" - "));
		df_text_append(dd_slice_of(name_buf, sizeof name_buf), by);
	}

	size_t len = strlen(name_buf);
	for (size_t i = 0; i < len; ++i)
	{
		const char c = name_buf[i];
		if ((uint8_t)c < 0x20 || strchr("\\/:*?\"<>|", c) != NULL)
		{
			name_buf[i] = ' ';
		}
	}
	while (len > 0 && (name_buf[len - 1] == ' ' || name_buf[len - 1] == '.'))
	{
		name_buf[--len] = '\0';
	}
	if (len == 0)
	{
		return df_text_copy(out, df_path_stem(clip->path));
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)name_buf, len));
}

/* ---- Probing sources and sound files ------------------------------------------------------------------------- */

df_movie_probe_result df_probe_movie_source(dd_string path, int32_t song)
{
	const dd_string ipath = df_intern(path);
	sys_file_info attrs_before = {0};
	dd_error info_err = {0};
	const bool exists_before = sys_path_info(ipath, &attrs_before, &info_err) == DD_OK;

	df_movie_probe_result probe = {0};
	probe.path = ipath;
	probe.song = song;
	probe.songs = 1;
	probe.first_song = 1;

	const df_file_type* mt = df_files_file_type_from_name(ipath);
	probe.is_photo = mt && mt->group == &df_file_group_photo;
	probe.is_audio = mt && mt->group == &df_file_group_audio;

	if (probe.is_photo)
	{
		df_file_load_result loaded = df_files_load(NULL, ipath, true, DF_DECODE_INTENT_DISPLAY);
		probe.found = loaded.success;
		probe.extent = df_upright_movie_extent(df_file_load_result_dimensions(&loaded),
		                                       df_file_load_result_orientation(&loaded));
		df_file_load_result_free(&loaded);
	}
	else if (probe.is_audio)
	{
		const df_movie_audio_tunes tunes = df_movie_audio_songs(ipath);
		probe.songs = tunes.count > 1 ? tunes.count : 1;
		probe.first_song = tunes.start;
		probe.duration = df_movie_audio_seconds(ipath, song);
		probe.loop_end = df_movie_audio_loop_seconds(ipath, song);
		probe.found = probe.duration > 0.0;
		probe.extent = (ld_size){DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};
		probe.frame_rate = tunes.picture_rate;
	}
	else
	{
		df_av_format_decoder* decoder = df_av_format_decoder_create();
		if (decoder)
		{
			if (df_av_format_decoder_open_path(decoder, ipath, DF_MEDIA_INTENT_METADATA))
			{
				df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);
				df_av_media_info info;
				df_av_media_info_init(&info);
				df_av_format_decoder_info(decoder, &info);
				probe.found = info.has_video;
				probe.extent = df_upright_movie_extent(info.display_dimensions, info.display_orientation);
				const double dur = info.end - info.start;
				probe.duration = dur > 0.0 ? dur : 0.0;
				probe.frame_rate = df_movie_source_frame_rate(info.video_frame_rate,
				                                              df_av_format_decoder_video_average_frame_rate(decoder));
				df_av_media_info_free(&info);
			}
			df_av_format_decoder_destroy(decoder);
		}
	}

	sys_file_info attrs_after = {0};
	const bool exists_after = sys_path_info(ipath, &attrs_after, &info_err) == DD_OK;
	probe.changed_during_probe = exists_before != exists_after || attrs_before.modified != attrs_after.modified ||
	                             attrs_before.size != attrs_after.size;
	return probe;
}

df_movie_sound_probe df_probe_movie_sound(dd_string path)
{
	df_movie_sound_probe probe = {0};
	probe.path = df_intern(path);
	probe.duration = df_movie_audio_seconds(probe.path, 0);
	probe.found = probe.duration > 0.0;
	return probe;
}

/* ---- Render worker ------------------------------------------------------------------------------------------- */

typedef struct df_render_sound_state
{
	dd_string path;
	int32_t song;
	df_array pcm; /* int16_t */
	bool read;
	double start;
	double end;
} df_render_sound_state;

typedef struct df_render_slot_state
{
	dd_string path;
	int32_t song;
	df_av_format_decoder* decoder;
	df_movie_audio_frames* audio_frames;
	const df_image* photo; /* retained */
	df_render_sound_state sound;
} df_render_slot_state;

typedef struct df_movie_render_sources
{
	df_render_slot_state slots[DF_RENDER_SLOT_COUNT];
	const df_cancel* abandon;
	uint32_t abandon_gen;
	int32_t frame_rate;
} df_movie_render_sources;

static void render_sources_init(df_movie_render_sources* rs, int32_t frame_rate, const df_cancel* abandon,
                                uint32_t abandon_gen)
{
	memset(rs, 0, sizeof *rs);
	for (size_t i = 0; i < DF_RENDER_SLOT_COUNT; ++i)
	{
		df_array_init(&rs->slots[i].sound.pcm, sizeof(int16_t));
	}
	rs->abandon = abandon;
	rs->abandon_gen = abandon_gen;
	rs->frame_rate = frame_rate > 1 ? frame_rate : 1;
}

static void render_sources_free(df_movie_render_sources* rs)
{
	for (size_t i = 0; i < DF_RENDER_SLOT_COUNT; ++i)
	{
		df_render_slot_state* st = &rs->slots[i];
		if (st->decoder)
		{
			df_av_format_decoder_destroy(st->decoder);
			st->decoder = NULL;
		}
		if (st->audio_frames)
		{
			df_movie_audio_frames_destroy(st->audio_frames);
			st->audio_frames = NULL;
		}
		if (st->photo)
		{
			df_image_release(st->photo);
			st->photo = NULL;
		}
		df_array_free(&st->sound.pcm);
	}
}

static void render_sources_open(df_render_slot_state* st, const df_movie_clip* clip, ld_size max_dim)
{
	if (st->decoder)
	{
		df_av_format_decoder_destroy(st->decoder);
		st->decoder = NULL;
	}
	if (st->audio_frames)
	{
		df_movie_audio_frames_destroy(st->audio_frames);
		st->audio_frames = NULL;
	}
	if (st->photo)
	{
		df_image_release(st->photo);
		st->photo = NULL;
	}

	st->path = clip->path;
	st->song = clip->song;

	if (clip->is_photo)
	{
		if (max_dim.width <= 0)
		{
			return;
		}
		df_file_load_result loaded = df_files_load(NULL, clip->path, false, DF_DECODE_INTENT_DISPLAY);
		if (loaded.success)
		{
			const df_image* raw = df_file_load_result_to_surface(&loaded, max_dim, false, NULL, 0,
			                                                     DF_DECODE_INTENT_DISPLAY);
			if (raw)
			{
				st->photo = df_upright_movie_frame(raw);
				df_image_release(raw);
			}
		}
		df_file_load_result_free(&loaded);
		return;
	}

	if (clip->is_audio)
	{
		st->audio_frames = df_movie_audio_frames_create(clip->path, clip->song);
		return;
	}

	df_av_format_decoder* opened = df_av_format_decoder_create();
	if (!opened)
	{
		return;
	}
	if (!df_av_format_decoder_open_path(opened, clip->path, DF_MEDIA_INTENT_THUMBNAIL))
	{
		df_av_format_decoder_destroy(opened);
		return;
	}
	df_av_format_decoder_init_streams(opened, -1, -1, false, true, true);
	if (df_av_format_decoder_has_video(opened))
	{
		st->decoder = opened;
	}
	else
	{
		df_av_format_decoder_destroy(opened);
	}
}

static const df_image* render_sources_frame(df_movie_render_sources* rs, size_t slot, const df_movie_clip* clip,
                                            double source_time, ld_size max_dim, ld_size shape)
{
	if (slot >= DF_RENDER_SLOT_COUNT)
	{
		return NULL;
	}
	df_render_slot_state* st = &rs->slots[slot];
	if (!dd_string_eq(st->path, clip->path) || st->song != clip->song)
	{
		render_sources_open(st, clip, max_dim);
	}

	if (clip->is_photo)
	{
		return st->photo ? df_image_retain(st->photo) : NULL;
	}
	if (st->audio_frames)
	{
		return df_movie_audio_frames_frame(st->audio_frames, source_time, max_dim, rs->abandon, rs->abandon_gen, shape);
	}
	if (!st->decoder)
	{
		return NULL;
	}

	df_image* raw = NULL;
	if (!df_av_format_decoder_extract_frame_at(st->decoder, &raw, max_dim, source_time, 0.5 / (double)rs->frame_rate,
	                                           rs->abandon, rs->abandon_gen))
	{
		return NULL;
	}
	const df_image* upright = df_upright_movie_frame(raw);
	df_image_release(raw);
	return upright;
}

static dd_view_i16 render_sources_audio(df_movie_render_sources* rs, size_t slot, const df_movie_clip* clip,
                                        int32_t sample_rate, double sound_time, double* buffer_start)
{
	dd_view_i16 empty = {NULL, 0};
	if (slot >= DF_RENDER_SLOT_COUNT)
	{
		return empty;
	}

	df_render_slot_state* st = &rs->slots[slot];
	df_render_sound_state* heard = &st->sound;
	const df_movie_sound sound = df_movie_clip_sound(clip);

	if (!dd_string_eq(heard->path, sound.path) || heard->song != sound.song)
	{
		df_array_clear(&heard->pcm);
		heard->read = false;
		heard->start = 0.0;
		heard->end = 0.0;
		heard->path = sound.path;
		heard->song = sound.song;
	}

	const double offset = sound_time > sound.start ? sound_time - sound.start : 0.0;
	const double start = sound.start + floor(offset / DF_AUDIO_CACHE_SECONDS) * DF_AUDIO_CACHE_SECONDS;
	const double raw_end = start + DF_AUDIO_CACHE_SECONDS + DF_AUDIO_OVERLAP_SECONDS;
	const double end = raw_end < sound.end ? raw_end : sound.end;
	*buffer_start = start;

	if (!heard->read || heard->start != start || heard->end != end)
	{
		heard->read = true;
		heard->start = start;
		heard->end = end;
		df_array_clear(&heard->pcm);

		if (!df_movie_sound_is_empty(&sound) && end > start)
		{
			df_av_format_decoder* decoder = df_av_format_decoder_create();
			if (decoder)
			{
				if (df_open_movie_audio(decoder, sound.path, DF_MEDIA_INTENT_PLAYBACK, sound.song))
				{
					df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
					df_av_format_decoder_extract_audio_pcm_range(decoder, sample_rate, start, end - start, rs->abandon,
					                                             rs->abandon_gen, &heard->pcm);
				}
				df_av_format_decoder_destroy(decoder);
			}
		}
	}

	return (dd_view_i16){(const int16_t*)heard->pcm.p, heard->pcm.count};
}

static void render_add_weighted(df_image* canvas, const df_image* src, ld_point at, double weight)
{
	const uint32_t scaled = (uint32_t)llround(df_clamp_f64(weight, 0.0, 1.0) * 256.0);
	if (scaled == 0)
	{
		return;
	}
	const int32_t canvas_cx = canvas->pixels.width;
	const int32_t canvas_cy = canvas->pixels.height;
	const int32_t src_cx = src->pixels.width;
	const int32_t src_cy = src->pixels.height;

	for (int32_t y = 0; y < src_cy; ++y)
	{
		const int32_t dst_y = at.y + y;
		if (dst_y < 0 || dst_y >= canvas_cy)
		{
			continue;
		}
		const uint32_t* s = (const uint32_t*)(src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride);
		uint32_t* d = (uint32_t*)(canvas->pixels.pixels + (ptrdiff_t)dst_y * canvas->pixels.stride);
		const int32_t first = df_max_i32(0, -at.x);
		const int32_t last = df_min_i32(src_cx, canvas_cx - at.x);
		for (int32_t x = first; x < last; ++x)
		{
			const uint32_t in = s[x];
			const uint32_t out = d[at.x + x];
			uint32_t res = UINT32_C(0xff000000);
			for (int32_t shift = 0; shift < 24; shift += 8)
			{
				const uint32_t v = ((out >> shift) & 0xffu) + ((((in >> shift) & 0xffu) * scaled) >> 8);
				res |= (v < 255u ? v : 255u) << shift;
			}
			d[at.x + x] = res;
		}
	}
}

static void render_darken(df_image* canvas, double fade)
{
	const uint32_t keep = (uint32_t)llround(df_clamp_f64(1.0 - fade, 0.0, 1.0) * 256.0);
	if (keep >= 256)
	{
		return;
	}
	const int32_t cx = canvas->pixels.width;
	const int32_t cy = canvas->pixels.height;
	for (int32_t y = 0; y < cy; ++y)
	{
		uint32_t* d = (uint32_t*)(canvas->pixels.pixels + (ptrdiff_t)y * canvas->pixels.stride);
		for (int32_t x = 0; x < cx; ++x)
		{
			const uint32_t in = d[x];
			uint32_t res = UINT32_C(0xff000000);
			for (int32_t shift = 0; shift < 24; shift += 8)
			{
				res |= ((((in >> shift) & 0xffu) * keep) >> 8) << shift;
			}
			d[x] = res;
		}
	}
}

static void render_blend_text(df_image* canvas, const df_movie_text_layer* layer, double opacity)
{
	const uint32_t scaled = (uint32_t)llround(df_clamp_f64(opacity, 0.0, 1.0) * 256.0);
	if (!layer->surface || scaled == 0)
	{
		return;
	}
	const df_image* src = layer->surface;
	const int32_t canvas_cx = canvas->pixels.width;
	const int32_t canvas_cy = canvas->pixels.height;
	const int32_t src_cx = src->pixels.width;
	const int32_t src_cy = src->pixels.height;
	for (int32_t y = 0; y < src_cy; ++y)
	{
		const int32_t dst_y = layer->at.y + y;
		if (dst_y < 0 || dst_y >= canvas_cy)
		{
			continue;
		}
		const uint32_t* s = (const uint32_t*)(src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride);
		uint32_t* d = (uint32_t*)(canvas->pixels.pixels + (ptrdiff_t)dst_y * canvas->pixels.stride);
		const int32_t first = df_max_i32(0, -layer->at.x);
		const int32_t last = df_min_i32(src_cx, canvas_cx - layer->at.x);
		for (int32_t x = first; x < last; ++x)
		{
			const uint32_t in = s[x];
			const uint32_t a = ((in >> 24) * scaled) >> 8;
			if (a == 0)
			{
				continue;
			}
			const uint32_t out = d[layer->at.x + x];
			uint32_t res = UINT32_C(0xff000000);
			for (int32_t shift = 0; shift < 24; shift += 8)
			{
				const uint32_t sv = (in >> shift) & 0xffu;
				const uint32_t dv = (out >> shift) & 0xffu;
				res |= ((sv * a + dv * (255u - a) + 127u) / 255u) << shift;
			}
			d[layer->at.x + x] = res;
		}
	}
}

static void render_add_weighted_audio(int16_t* chunk, size_t chunk_len, dd_view_i16 pcm, double source_time,
                                      int32_t sample_rate, double from, double to)
{
	if (pcm.len == 0 || (from <= 0.0 && to <= 0.0))
	{
		return;
	}
	const int64_t first = llround(source_time * (double)sample_rate) * 2;
	const size_t frames = chunk_len / 2 > 0 ? chunk_len / 2 : 1;
	for (size_t i = 0; i < chunk_len; ++i)
	{
		const int64_t at = first + (int64_t)i;
		if (at < 0 || (size_t)at >= pcm.len)
		{
			continue;
		}
		const double weight = from + (to - from) * (double)(i / 2) / (double)frames;
		const int32_t mixed = (int32_t)chunk[i] + (int32_t)llround((double)pcm.p[at] * weight);
		chunk[i] = (int16_t)df_clamp_i32(mixed, -32768, 32767);
	}
}

// Return premultiplied colours for the weighted mix over black or the Short's backdrop.
// Premultiply before interpolation so hidden colours cannot bleed into neighbouring pixels.
static df_image* render_scale_surface(const df_image* src, ld_size target_size)
{
	if (!src || target_size.width <= 0 || target_size.height <= 0 ||
	    (src->pixels.format != DD_PIXEL_BGRX8 && src->pixels.format != DD_PIXEL_BGRA8))
	{
		return NULL;
	}
	df_image* premultiplied = NULL;
	if (src->pixels.format == DD_PIXEL_BGRA8)
	{
		premultiplied = df_image_copy(df_image_view(src));
		if (!premultiplied || draw_surface_premultiply(premultiplied->pixels) != DD_OK)
		{
			df_image_release(premultiplied);
			return NULL;
		}
		src = premultiplied;
	}
	if (src->pixels.width == target_size.width && src->pixels.height == target_size.height)
	{
		return premultiplied ? premultiplied : df_image_copy(df_image_view(src));
	}
	// The resizer requires matching formats. PNGs can carry alpha even when every pixel is opaque.
	df_image* dst = df_image_create(src->pixels.format, target_size.width, target_size.height);
	if (!dst)
	{
		df_image_release(premultiplied);
		return NULL;
	}
	dd_arena scratch = {0};
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	const dd_status st = draw_surface_bilinear_resize(df_image_view(src), &scratch, dst->pixels);
	df_image_release(premultiplied);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_image_release(dst);
		return NULL;
	}
	return dst;
}

static df_image* render_compose_on_backdrop(const df_image* source, ld_size frame)
{
	df_image* backdrop = df_make_movie_backdrop(source, frame);
	if (!backdrop)
	{
		return NULL;
	}
	df_image* result = render_scale_surface(backdrop, frame);
	df_image_release(backdrop);
	if (!result)
	{
		return NULL;
	}

	const ld_rect target = movie_fit_into((ld_size){source->pixels.width, source->pixels.height}, frame);
	const ld_size target_size = {target.right - target.left, target.bottom - target.top};
	df_image* fitted = render_scale_surface(source, target_size);
	if (!fitted)
	{
		df_image_release(result);
		return NULL;
	}

	const int32_t rows = df_min_i32(fitted->pixels.height, frame.height - target.top);
	const int32_t cols = df_min_i32(fitted->pixels.width, frame.width - target.left);
	for (int32_t y = 0; y < rows; ++y)
	{
		const uint32_t* s = (const uint32_t*)(fitted->pixels.pixels + (ptrdiff_t)y * fitted->pixels.stride);
		uint32_t* d = (uint32_t*)(result->pixels.pixels + (ptrdiff_t)(target.top + y) * result->pixels.stride) +
		              target.left;
		for (int32_t x = 0; x < cols; ++x)
		{
			const uint32_t alpha = fitted->pixels.format == DD_PIXEL_BGRA8 ? s[x] >> 24 : 255u;
			uint32_t pixel = s[x] | UINT32_C(0xff000000);
			if (alpha < 255u)
			{
				for (int32_t shift = 0; shift < 24; shift += 8)
				{
					const uint32_t background = (d[x] >> shift) & 0xffu;
					pixel += ((background * (255u - alpha) + 127u) / 255u) << shift;
				}
			}
			d[x] = pixel;
		}
	}
	df_image_release(fitted);
	return result;
}

typedef struct movie_render_buffers
{
	df_movie_render_sources sources;
	df_array chunk;
	int32_t caption_index;
	df_movie_text_layer caption_layer;
	int32_t screen_indices[DF_RENDER_SLOT_COUNT];
	df_image* screen_surfaces[DF_RENDER_SLOT_COUNT];
	const df_image* back_src[DF_RENDER_SLOT_COUNT];
	df_image* back_pic[DF_RENDER_SLOT_COUNT];
} movie_render_buffers;

static void movie_render_buffers_init(movie_render_buffers* bufs, int32_t frame_rate, const df_cancel* token,
                                      uint32_t token_gen)
{
	memset(bufs, 0, sizeof *bufs);
	render_sources_init(&bufs->sources, frame_rate, token, token_gen);
	df_array_init(&bufs->chunk, sizeof(int16_t));
	bufs->caption_index = -1;
	for (size_t s = 0; s < DF_RENDER_SLOT_COUNT; ++s)
	{
		bufs->screen_indices[s] = -1;
	}
}

static void movie_render_buffers_close(movie_render_buffers* bufs)
{
	for (size_t s = 0; s < DF_RENDER_SLOT_COUNT; ++s)
	{
		if (bufs->screen_surfaces[s])
		{
			df_image_release(bufs->screen_surfaces[s]);
		}
		if (bufs->back_src[s])
		{
			df_image_release(bufs->back_src[s]);
		}
		if (bufs->back_pic[s])
		{
			df_image_release(bufs->back_pic[s]);
		}
	}
	df_movie_text_layer_free(&bufs->caption_layer);
	df_array_free(&bufs->chunk);
	render_sources_free(&bufs->sources);
}

static df_movie_render_result render_movie_frames(df_movie_writer* writer, df_image* canvas, movie_render_buffers* bufs,
                                                  const df_movie_render_request* request, df_movie_clip_view clips_view,
                                                  df_movie_clip* clips, const df_movie_timing* timing,
                                                  int32_t frame_rate, int32_t sample_rate, bool is_short,
                                                  ld_size audio_shape, dd_string staged, bool with_audio,
                                                  int64_t frame_count, df_movie_progress_fn* report, void* report_ctx,
                                                  const df_cancel* token, uint32_t token_gen,
                                                  df_movie_render_control* control)
{
	df_movie_render_result result = {0};
	int64_t samples_written = 0;

	for (int64_t i = 0; i < frame_count; ++i)
	{
		const bool is_cancelled = (token && df_cancelled(token, token_gen)) ||
		                          df_movie_render_control_is_cancelled(control);
		if (is_cancelled)
		{
			df_movie_writer_abandon(writer);
			result.cancelled = true;
			return result;
		}

		const double time = (double)i / (double)frame_rate;
		df_movie_frame frame = df_calc_movie_frame_with_timing(clips_view, timing, time);

		if (with_audio && frame.b.index >= 0)
		{
			df_movie_clip* incoming = &clips[frame.b.index];
			if (!df_movie_clip_has_no_sound(incoming) && incoming->sound_checked_at != incoming->start)
			{
				const double opening = df_movie_clip_sound(incoming).start;
				double buf_start = opening;
				const dd_view_i16 pcm = render_sources_audio(&bufs->sources, 1, incoming, sample_rate, opening,
				                                             &buf_start);
				incoming->sound_checked_at = incoming->start;
				incoming->sound_is_quiet = df_movie_opening_is_quiet(pcm, sample_rate);
				frame = df_calc_movie_frame_with_timing(clips_view, timing, time);
			}
		}

		for (int32_t y = 0; y < canvas->pixels.height; ++y)
		{
			memset(canvas->pixels.pixels + (ptrdiff_t)y * canvas->pixels.stride, 0, (size_t)canvas->pixels.width * 4);
		}

		const df_movie_frame_source* srcs[2] = {&frame.a, &frame.b};
		const int32_t others[2] = {frame.b.index, frame.a.index};
		const df_movie_frame_source* failed = NULL;

		for (size_t slot = 0; slot < 2; ++slot)
		{
			const df_movie_frame_source* src = srcs[slot];
			if (src->index < 0 || src->weight <= 0.0)
			{
				continue;
			}
			const df_movie_clip* clip = &clips[src->index];
			if (clip->is_text)
			{
				df_image* scr = NULL;
				for (size_t s = 0; s < DF_RENDER_SLOT_COUNT; ++s)
				{
					if (bufs->screen_indices[s] == src->index && bufs->screen_surfaces[s])
					{
						scr = bufs->screen_surfaces[s];
						break;
					}
				}
				if (!scr)
				{
					const size_t free_idx = (bufs->screen_indices[0] == others[slot]) ? 1 : 0;
					if (bufs->screen_surfaces[free_idx])
					{
						df_image_release(bufs->screen_surfaces[free_idx]);
					}
					bufs->screen_indices[free_idx] = src->index;
					bufs->screen_surfaces[free_idx] = df_draw_movie_screen(clip->text, request->output.extent,
					                                                       request->kind);
					scr = bufs->screen_surfaces[free_idx];
				}
				if (!scr)
				{
					failed = src;
					break;
				}
				render_add_weighted(canvas, scr, (ld_point){0, 0}, src->weight);
				continue;
			}

			if (clip->is_missing)
			{
				failed = src;
				break;
			}

			const int32_t decode_side = df_max_i32(request->output.extent.width, request->output.extent.height);
			const df_image* surface = render_sources_frame(&bufs->sources, slot, clip, src->source_time,
			                                               (ld_size){decode_side, decode_side}, audio_shape);
			if (!surface)
			{
				failed = src;
				break;
			}

			if (is_short && df_movie_needs_backdrop((ld_size){surface->pixels.width, surface->pixels.height},
			                                        request->output.extent))
			{
				if (bufs->back_src[slot] != surface)
				{
					if (bufs->back_src[slot])
					{
						df_image_release(bufs->back_src[slot]);
					}
					if (bufs->back_pic[slot])
					{
						df_image_release(bufs->back_pic[slot]);
					}
					bufs->back_src[slot] = df_image_retain(surface);
					bufs->back_pic[slot] = render_compose_on_backdrop(surface, request->output.extent);
				}
				df_image_release(surface);
				if (!bufs->back_pic[slot])
				{
					failed = src;
					break;
				}
				render_add_weighted(canvas, bufs->back_pic[slot], (ld_point){0, 0}, src->weight);
				continue;
			}

			const ld_rect target = movie_fit_into((ld_size){surface->pixels.width, surface->pixels.height},
			                                      request->output.extent);
			const ld_size target_size = {target.right - target.left, target.bottom - target.top};
			df_image* fitted = render_scale_surface(surface, target_size);
			df_image_release(surface);
			if (!fitted)
			{
				failed = src;
				break;
			}
			render_add_weighted(canvas, fitted, (ld_point){target.left, target.top}, src->weight);
			df_image_release(fitted);
		}

		if (failed)
		{
			df_movie_writer_abandon(writer);
			if ((token && df_cancelled(token, token_gen)) || df_movie_render_control_is_cancelled(control))
			{
				result.cancelled = true;
			}
			else
			{
				result.reason = DF_MOVIE_RENDER_ERR_UNDECODABLE;
				result.source = clips[failed->index].path;
				result.source_time = failed->source_time;
				char log_buf[DF_LINE_CAP];
				snprintf(log_buf, sizeof log_buf, "no frame from %.*s at %.3fs", (int)result.source.len,
				         result.source.p ? (const char*)result.source.p : "", result.source_time);
				df_log(df_cs("df_render_movie_to_file"), df_cs(log_buf));
			}
			return result;
		}

		if (df_movie_frame_text_is_shown(&frame.caption))
		{
			if (bufs->caption_index != frame.caption.index)
			{
				df_movie_text_layer_free(&bufs->caption_layer);
				bufs->caption_index = frame.caption.index;
				bufs->caption_layer = df_draw_movie_text(clips[frame.caption.index].text, DF_MOVIE_TEXT_CAPTION,
				                                         request->output.extent, request->kind);
			}
			render_blend_text(canvas, &bufs->caption_layer, frame.caption.opacity);
		}

		if (frame.fade_to_black > 0.0)
		{
			render_darken(canvas, frame.fade_to_black);
		}

		if (!df_movie_writer_write_frame(writer, canvas, time))
		{
			char err_buf[DF_LINE_CAP];
			df_log(df_cs("df_render_movie_to_file"),
			       df_movie_writer_last_error(writer, dd_slice_of(err_buf, sizeof err_buf)));
			result.reason = DF_MOVIE_RENDER_ERR_ENCODER_FAILED;
			df_movie_writer_abandon(writer);
			return result;
		}

		if (with_audio)
		{
			const int64_t next = llround((double)(i + 1) / (double)frame_rate * (double)sample_rate);
			const int64_t chunk_frames = next > samples_written ? next - samples_written : 0;
			const size_t chunk_samples = (size_t)chunk_frames * 2;
			df_array_clear(&bufs->chunk);
			if (chunk_samples > 0 && df_array_reserve(&bufs->chunk, chunk_samples) == DD_OK)
			{
				bufs->chunk.count = chunk_samples;
				memset(bufs->chunk.p, 0, chunk_samples * sizeof(int16_t));
				const df_movie_frame after = df_calc_movie_frame_with_timing(clips_view, timing,
				                                                             (double)(i + 1) / (double)frame_rate);

				for (size_t slot = 0; slot < 2; ++slot)
				{
					const df_movie_frame_source* src = srcs[slot];
					const double from = src->sound * (1.0 - frame.fade_to_black);
					const double to = df_movie_sound_level(&after, src->index);
					if (src->index < 0 || (from <= 0.0 && to <= 0.0))
					{
						continue;
					}
					const df_movie_clip* clip = &clips[src->index];
					const df_movie_sound snd = df_movie_clip_sound(clip);
					if (clip->is_missing || df_movie_sound_is_empty(&snd))
					{
						continue;
					}
					double buf_start = src->sound_time;
					const dd_view_i16 pcm = render_sources_audio(&bufs->sources, slot, clip, sample_rate,
					                                             src->sound_time, &buf_start);
					render_add_weighted_audio((int16_t*)bufs->chunk.p, bufs->chunk.count, pcm,
					                          src->sound_time - buf_start, sample_rate, from, to);
				}

				if (!df_movie_writer_write_audio(writer,
				                                 (dd_view_i16){(const int16_t*)bufs->chunk.p, bufs->chunk.count},
				                                 (double)samples_written / (double)sample_rate))
				{
					char err_buf[DF_LINE_CAP];
					df_log(df_cs("df_render_movie_to_file"),
					       df_movie_writer_last_error(writer, dd_slice_of(err_buf, sizeof err_buf)));
					result.reason = DF_MOVIE_RENDER_ERR_ENCODER_FAILED;
					df_movie_writer_abandon(writer);
					return result;
				}
			}
			samples_written = next;
		}

		if (report)
		{
			report(report_ctx, (double)(i + 1) / (double)frame_count);
		}
	}

	if (!df_movie_writer_close(writer))
	{
		char err_buf[DF_LINE_CAP];
		df_log(df_cs("df_render_movie_to_file"),
		       df_movie_writer_last_error(writer, dd_slice_of(err_buf, sizeof err_buf)));
		result.reason = DF_MOVIE_RENDER_ERR_ENCODER_FAILED;
		df_movie_writer_abandon(writer);
		return result;
	}

	if ((token && df_cancelled(token, token_gen)) || (control && !df_movie_render_control_claim_publication(control)))
	{
		(void)sys_path_delete(staged, NULL);
		result.cancelled = true;
		return result;
	}

	const dd_status move_st = request->fail_if_exists ? sys_path_rename(staged, request->path, NULL)
	                                                  : sys_path_replace(staged, request->path, NULL);
	if (move_st != DD_OK)
	{
		(void)sys_path_delete(staged, NULL);
		df_text_copy(dd_slice_of(result.message, sizeof result.message), df_tt(DF_T_MOVIE_ERROR_ENCODER_FAILED));
		return result;
	}

	result.ok = true;
	return result;
}

df_movie_render_result df_render_movie_to_file(const df_movie_render_request* request, df_movie_progress_fn* report,
                                               void* report_ctx, const df_cancel* token, uint32_t token_gen,
                                               df_movie_render_control* control)
{
	df_movie_render_result result = {0};
	if (!request)
	{
		result.reason = DF_MOVIE_RENDER_ERR_NO_LENGTH;
		return result;
	}

	df_array clips_arr;
	df_array_init(&clips_arr, sizeof(df_movie_clip));
	if (request->clips.len > 0 &&
	    df_array_append(&clips_arr, (dd_view_u8){(const uint8_t*)request->clips.p,
	                                             request->clips.len * sizeof(df_movie_clip)}) != DD_OK)
	{
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_NO_MEMORY;
		return result;
	}

	df_movie_clip* clips = (df_movie_clip*)clips_arr.p;
	for (size_t i = 0; i < clips_arr.count; ++i)
	{
		clips[i].sound_checked_at = -1.0;
	}

	df_movie_timing timing;
	df_movie_timing_init(&timing);
	const df_movie_clip_view clips_view = {clips, clips_arr.count};
	if (df_calc_movie_timing(clips_view, request->kind, &timing) != DD_OK)
	{
		df_movie_timing_free(&timing);
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_NO_MEMORY;
		return result;
	}

	const int32_t frame_rate = request->output.frame_rate > 1 ? request->output.frame_rate : 1;
	const int32_t sample_rate = request->output.sample_rate > 8000 ? request->output.sample_rate : 8000;
	const bool is_short = request->kind == DF_MOVIE_KIND_YOUTUBE_SHORT;
	const ld_size audio_shape = is_short ? request->output.extent
	                                     : (ld_size){DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};

	if (timing.duration <= 0.0 || request->output.extent.width <= 0 || request->output.extent.height <= 0)
	{
		df_movie_timing_free(&timing);
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_NO_LENGTH;
		return result;
	}

	if (df_movie_output_names_a_clip(clips_view, request->path))
	{
		df_movie_timing_free(&timing);
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_OUTPUT_IS_SOURCE;
		return result;
	}

	char staged_buf[DF_PATH_CAP];
	const dd_string folder = sys_path_folder(request->path);
	char tmp_name[64];
	snprintf(tmp_name, sizeof tmp_name, ".movie-%llu.mp4", (unsigned long long)sys_monotonic_ns());
	const dd_string staged = df_path_combine(folder, df_cs(tmp_name), dd_slice_of(staged_buf, sizeof staged_buf));

	bool with_audio = false;
	for (size_t i = 0; i < clips_arr.count; ++i)
	{
		if (df_movie_clip_has_sound_file(&clips[i]) ||
		    (!clips[i].is_photo && !clips[i].is_text && !clips[i].is_missing))
		{
			with_audio = true;
			break;
		}
	}

	const df_movie_writer_request writer_req = {
		.path = staged,
		.extent = request->output.extent,
		.frame_rate = frame_rate,
		.video_bitrate = request->output.video_bitrate,
		.with_audio = with_audio,
		.channels = request->output.channels,
		.sample_rate = sample_rate,
		.audio_bitrate = request->output.audio_bitrate,
	};
	df_movie_writer* writer = df_create_movie_writer(&writer_req);
	if (!writer)
	{
		df_movie_timing_free(&timing);
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_NO_ENCODER;
		return result;
	}

	df_image* canvas = df_image_create(DD_PIXEL_BGRX8, request->output.extent.width, request->output.extent.height);
	if (!canvas)
	{
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		df_movie_timing_free(&timing);
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_NO_MEMORY;
		return result;
	}

	const double frames_d = ceil(timing.duration * (double)frame_rate);
	if (!isfinite(frames_d) || frames_d > (double)DF_MOVIE_MAX_FRAMES)
	{
		df_image_release(canvas);
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		df_movie_timing_free(&timing);
		df_array_free(&clips_arr);
		result.reason = DF_MOVIE_RENDER_ERR_NO_LENGTH;
		return result;
	}

	const int64_t frame_count = (int64_t)frames_d > 1 ? (int64_t)frames_d : 1;

	movie_render_buffers bufs;
	movie_render_buffers_init(&bufs, frame_rate, token, token_gen);
	result = render_movie_frames(writer, canvas, &bufs, request, clips_view, clips, &timing, frame_rate, sample_rate,
	                             is_short, audio_shape, staged, with_audio, frame_count, report, report_ctx, token,
	                             token_gen, control);
	movie_render_buffers_close(&bufs);
	df_image_release(canvas);
	df_movie_writer_destroy(writer);
	df_movie_timing_free(&timing);
	df_array_free(&clips_arr);
	return result;
}

typedef struct df_shorts_one_report_ctx
{
	df_movie_shorts_progress_fn* report;
	void* report_ctx;
	size_t index;
	size_t count;
} df_shorts_one_report_ctx;

static void shorts_one_progress(void* ctx, double fraction)
{
	df_shorts_one_report_ctx* c = (df_shorts_one_report_ctx*)ctx;
	if (c->report)
	{
		c->report(c->report_ctx, c->index, c->count, fraction);
	}
}

df_movie_shorts_result df_render_movie_shorts(df_movie_clip_view clips, dd_string folder,
                                              df_movie_shorts_progress_fn* report, void* report_ctx,
                                              const df_cancel* token, uint32_t token_gen)
{
	df_movie_shorts_result result;
	df_movie_shorts_result_init(&result);
	result.last.ok = true;

	size_t count = 0;
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (!clips.p[i].is_text)
		{
			++count;
		}
	}
	if (df_array_reserve(&result.made, count) != DD_OK)
	{
		result.last.ok = false;
		result.last.reason = DF_MOVIE_RENDER_ERR_NO_MEMORY;
		return result;
	}

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* one = &clips.p[i];
		if (one->is_text)
		{
			continue;
		}
		if (token && df_cancelled(token, token_gen))
		{
			memset(&result.last, 0, sizeof result.last);
			result.last.cancelled = true;
			break;
		}

		const df_movie_clip_view one_view = {one, 1};

		char base_buf[DF_NAME_CAP];
		const dd_string name = df_movie_short_name(one, dd_slice_of(base_buf, sizeof base_buf));

		/* Leave space for the extension and counter even when the title filled its buffer. */
		char candidate_name[DF_NAME_CAP + 32];
		char path_buf[DF_PATH_CAP];
		snprintf(candidate_name, sizeof candidate_name, "%.*s.mp4", (int)name.len, name.p ? (const char*)name.p : "");
		dd_string dest = df_path_combine(folder, df_cs(candidate_name), dd_slice_of(path_buf, sizeof path_buf));

		for (int32_t n = 2;; ++n)
		{
			sys_path_state st_path = {0};
			dd_error st_err = {0};
			const bool exists = sys_path_state_get(dest, &st_path, &st_err) == DD_OK &&
			                    st_path.presence == SYS_PRESENCE_FOUND;
			if (!exists && !movie_path_list_contains(&result.made, dest))
			{
				break;
			}
			snprintf(candidate_name, sizeof candidate_name, "%.*s (%d).mp4", (int)name.len,
			         name.p ? (const char*)name.p : "", (int)n);
			dest = df_path_combine(folder, df_cs(candidate_name), dd_slice_of(path_buf, sizeof path_buf));
		}

		df_movie_render_request req = {
			.clips = one_view,
			.output = df_derive_movie_output(one_view, DF_MOVIE_KIND_YOUTUBE_SHORT),
			.kind = DF_MOVIE_KIND_YOUTUBE_SHORT,
			.path = df_intern(dest),
			.fail_if_exists = true,
		};

		df_movie_render_control local_ctrl;
		df_movie_render_control_init(&local_ctrl);
		df_shorts_one_report_ctx rctx = {report, report_ctx, result.made.count, count};

		result.last = df_render_movie_to_file(&req, shorts_one_progress, &rctx, token, token_gen, &local_ctrl);
		if (!result.last.ok)
		{
			if (!result.last.cancelled)
			{
				df_text_copy(dd_slice_of(result.failed_name, sizeof result.failed_name), sys_path_file_name(req.path));
			}
			break;
		}

		dd_string* made_slot = (dd_string*)df_array_push(&result.made);
		*made_slot = req.path;
	}

	return result;
}

/* ---- Source frame cache and audio peaks ---------------------------------------------------------------------- */

static void slot_decoders_close(df_movie_slot_decoders* d)
{
	for (size_t i = 0; i < DF_SLOT_COUNT; ++i)
	{
		if (d->decoders[i])
		{
			df_av_format_decoder_destroy(d->decoders[i]);
			d->decoders[i] = NULL;
		}
		if (d->audio[i])
		{
			df_movie_audio_frames_destroy(d->audio[i]);
			d->audio[i] = NULL;
		}
	}
}

static void slot_decoders_close_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_movie_slot_decoders*))
	{
		return;
	}
	df_movie_slot_decoders* d = NULL;
	memcpy(&d, payload.p, sizeof d);
	if (d)
	{
		slot_decoders_close(d);
	}
}

static const df_image* slot_decoders_frame(df_movie_slot_decoders* d, size_t slot, dd_string path, int32_t song,
                                           double time, int32_t max_dim, double tolerance, bool upright)
{
	if (slot >= DF_SLOT_COUNT)
	{
		return NULL;
	}
	if (df_is_movie_audio(path))
	{
		if (d->decoders[slot])
		{
			df_av_format_decoder_destroy(d->decoders[slot]);
			d->decoders[slot] = NULL;
		}
		df_movie_audio_frames* af = d->audio[slot];
		if (!af || !dd_string_eq(df_movie_audio_frames_path(af), path) || df_movie_audio_frames_song(af) != song)
		{
			if (af)
			{
				df_movie_audio_frames_destroy(af);
			}
			af = df_movie_audio_frames_create(path, song);
			d->audio[slot] = af;
		}
		if (!af)
		{
			return NULL;
		}
		const ld_size shape = upright ? (ld_size){DF_MOVIE_SHORT_EXTENT_CX, DF_MOVIE_SHORT_EXTENT_CY}
		                              : (ld_size){DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};
		return df_movie_audio_frames_frame(af, time, (ld_size){max_dim, max_dim}, NULL, 0, shape);
	}

	if (d->audio[slot])
	{
		df_movie_audio_frames_destroy(d->audio[slot]);
		d->audio[slot] = NULL;
	}

	df_av_format_decoder* decoder = d->decoders[slot];
	if (!decoder || !dd_string_eq(df_av_format_decoder_path(decoder), path))
	{
		if (decoder)
		{
			df_av_format_decoder_destroy(decoder);
			d->decoders[slot] = NULL;
		}
		df_av_format_decoder* opened = df_av_format_decoder_create();
		if (!opened)
		{
			return NULL;
		}
		if (!df_av_format_decoder_open_path(opened, path, DF_MEDIA_INTENT_THUMBNAIL))
		{
			df_av_format_decoder_destroy(opened);
			return NULL;
		}
		df_av_format_decoder_init_streams(opened, -1, -1, false, true, true);
		if (!df_av_format_decoder_has_video(opened))
		{
			df_av_format_decoder_destroy(opened);
			return NULL;
		}
		d->decoders[slot] = opened;
		decoder = opened;
	}

	df_image* raw = NULL;
	if (!df_av_format_decoder_extract_frame_at(decoder, &raw, (ld_size){max_dim, max_dim}, time, tolerance, NULL, 0))
	{
		return NULL;
	}
	const df_image* upright_img = df_upright_movie_frame(raw);
	df_image_release(raw);
	return upright_img;
}

static const df_image* sources_decode_one(const df_movie_frame_key* key, bool is_photo)
{
	const ld_size max_dim = {key->max_dim, key->max_dim};
	if (is_photo)
	{
		df_file_load_result loaded = df_files_load(NULL, key->path, true, DF_DECODE_INTENT_DISPLAY);
		const df_image* res = NULL;
		if (loaded.success)
		{
			const df_image* raw = df_file_load_result_to_surface(&loaded, max_dim, false, NULL, 0,
			                                                     DF_DECODE_INTENT_DISPLAY);
			if (raw)
			{
				res = df_upright_movie_frame(raw);
				df_image_release(raw);
			}
		}
		df_file_load_result_free(&loaded);
		return res;
	}

	if (df_is_movie_audio(key->path))
	{
		df_movie_audio_frames* af = df_movie_audio_frames_create(key->path, key->song);
		if (!af)
		{
			return NULL;
		}
		const df_image* img = df_movie_audio_frames_frame(af, (double)key->time_ms / 1000.0, max_dim, NULL, 0,
		                                                  (ld_size){DF_MOVIE_AUDIO_EXTENT_CX,
		                                                            DF_MOVIE_AUDIO_EXTENT_CY});
		df_movie_audio_frames_destroy(af);
		return img;
	}

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!decoder)
	{
		return NULL;
	}
	const df_image* res = NULL;
	if (df_av_format_decoder_open_path(decoder, key->path, DF_MEDIA_INTENT_THUMBNAIL))
	{
		df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);
		const double dur = df_av_format_decoder_end_time(decoder) - df_av_format_decoder_start_time(decoder);
		if (dur > 0.0)
		{
			const double wanted = df_clamp_f64((double)key->time_ms / 1000.0, 0.0, dur);
			df_image* raw = NULL;
			if (df_av_format_decoder_extract_thumbnail(decoder, &raw, max_dim, wanted, dur, true, 0.0, NULL, 0))
			{
				res = df_upright_movie_frame(raw);
				df_image_release(raw);
			}
		}
	}
	df_av_format_decoder_destroy(decoder);
	return res;
}

typedef struct df_source_decode_payload
{
	df_movie_frame_req req;
	df_movie_slot_decoders* decoders;
	uint64_t generation;
	const df_image* surface;
} df_source_decode_payload;

static void sources_start(const df_movie_frame_req* req);

static void df_source_decode_payload_release(void* block)
{
	df_source_decode_payload* p = (df_source_decode_payload*)block;
	if (p->surface)
	{
		df_image_release(p->surface);
	}
	dd_free(df_alloc(), p, sizeof *p);
}

static void sources_publish_ui(void* block)
{
	df_source_decode_payload* p = (df_source_decode_payload*)block;

	df_movie_source_cache* sc = &state.sources;
	const df_movie_frame_cache_completion_decision dec = df_decide_movie_frame_cache_completion(sc->generation,
	                                                                                            p->generation,
	                                                                                            sc->queue.count > 0);

	if (!dec.accept)
	{
		df_source_decode_payload_release(p);
		return;
	}

	if (dec.clear_in_flight)
	{
		sc->in_flight = false;
	}

	if (p->surface)
	{
		if (p->req.slot < DF_SLOT_COUNT)
		{
			df_movie_slot_state* ss = &sc->slots[p->req.slot];
			if (dd_string_eq(ss->path, p->req.key.path) && ss->song == p->req.key.song)
			{
				ss->shown = p->req.key;
				if (ss->surface)
				{
					df_image_release(ss->surface);
				}
				ss->surface = p->surface;
				p->surface = NULL; /* moved out: the release skips it */
			}
		}
		else
		{
			df_movie_cache_entry* found = NULL;
			for (size_t i = 0; i < sc->cache.count; ++i)
			{
				df_movie_cache_entry* e = (df_movie_cache_entry*)df_array_at(&sc->cache, i);
				if (df_movie_frame_key_eq(&e->key, &p->req.key))
				{
					found = e;
					break;
				}
			}
			const size_t replaced = (found && found->surface) ? found->surface->shared.size : 0;
			const size_t stored = p->surface->shared.size;
			sc->bytes = df_movie_cache_bytes_after_store(sc->bytes, replaced, stored);
			if (found)
			{
				if (found->surface)
				{
					df_image_release(found->surface);
				}
				found->surface = p->surface;
				found->lru_stamp = ++sc->lru_counter;
				p->surface = NULL; /* moved out: the release skips it */
			}
			else
			{
				df_movie_cache_entry* e = (df_movie_cache_entry*)df_array_push(&sc->cache);
				if (e)
				{
					e->key = p->req.key;
					e->surface = p->surface;
					e->lru_stamp = ++sc->lru_counter;
					p->surface = NULL; /* moved out: the release skips it */
				}
			}

			while (sc->bytes > DF_MAX_CACHED_BYTES && sc->cache.count > 1)
			{
				size_t oldest_idx = 0;
				uint64_t oldest_stamp = UINT64_MAX;
				for (size_t i = 0; i < sc->cache.count; ++i)
				{
					const df_movie_cache_entry* e = (const df_movie_cache_entry*)df_array_at(&sc->cache, i);
					if (e->lru_stamp < oldest_stamp)
					{
						oldest_stamp = e->lru_stamp;
						oldest_idx = i;
					}
				}
				df_movie_cache_entry* victim = (df_movie_cache_entry*)df_array_at(&sc->cache, oldest_idx);
				if (victim->surface)
				{
					const size_t sz = victim->surface->shared.size;
					sc->bytes -= sc->bytes < sz ? sc->bytes : sz;
					df_image_release(victim->surface);
				}
				df_array_remove(&sc->cache, oldest_idx);
			}
		}

		movie_view_invalidate_canvas();
		movie_view_invalidate_controls();
	}
	else
	{
		df_movie_frame_key* f = (df_movie_frame_key*)df_array_push(&sc->failed);
		if (f)
		{
			*f = p->req.key;
		}
	}

	df_source_decode_payload_release(p);

	if (dec.dispatch_next && sc->queue.count > 0)
	{
		const df_movie_frame_req next = *(const df_movie_frame_req*)df_array_at(&sc->queue, 0);
		df_array_remove(&sc->queue, 0);
		sources_start(&next);
	}
}

static void sources_decode_worker(void* block)
{
	df_source_decode_payload* p = (df_source_decode_payload*)block;

	if (p->req.slot == DF_NO_SLOT)
	{
		p->surface = sources_decode_one(&p->req.key, p->req.is_photo);
	}
	else
	{
		p->surface = slot_decoders_frame(p->decoders, p->req.slot, p->req.key.path, p->req.key.song,
		                                 (double)p->req.key.time_ms / 1000.0, p->req.key.max_dim, p->req.tolerance,
		                                 p->req.key.upright);
	}

	/* Refused, the frame is released: the UI cannot take it. */
	(void)df_ui_post_owned(sources_publish_ui, p, df_source_decode_payload_release);
}

static void sources_start(const df_movie_frame_req* req)
{
	df_movie_source_cache* sc = &state.sources;
	sc->in_flight = true;

	df_source_decode_payload* p = (df_source_decode_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (!p)
	{
		sc->in_flight = false;
		return;
	}
	memset(p, 0, sizeof *p);
	p->req = *req;
	p->decoders = &sc->decoders;
	p->generation = sc->generation;

	if (df_async_post_owned(DF_QUEUE_RENDER, sources_decode_worker, p, df_source_decode_payload_release) != DD_OK)
	{
		sc->in_flight = false;
	}
}

static void sources_request(df_movie_frame_req req, bool urgent)
{
	df_movie_source_cache* sc = &state.sources;
	req.urgent = urgent;

	if (req.slot != DF_NO_SLOT)
	{
		for (size_t i = sc->queue.count; i > 0; --i)
		{
			const df_movie_frame_req* q = (const df_movie_frame_req*)df_array_at(&sc->queue, i - 1);
			if (q->slot == req.slot)
			{
				df_array_remove(&sc->queue, i - 1);
			}
		}
	}

	if (!sc->in_flight)
	{
		sources_start(&req);
		return;
	}

	if (req.slot == DF_NO_SLOT)
	{
		for (size_t i = 0; i < sc->queue.count; ++i)
		{
			const df_movie_frame_req* q = (const df_movie_frame_req*)df_array_at(&sc->queue, i);
			if (df_movie_frame_key_eq(&q->key, &req.key))
			{
				return;
			}
		}
	}

	if (urgent)
	{
		df_movie_frame_req* slot = (df_movie_frame_req*)df_array_insert(&sc->queue, 0);
		if (slot)
		{
			*slot = req;
		}
	}
	else
	{
		df_movie_frame_req* slot = (df_movie_frame_req*)df_array_push(&sc->queue);
		if (slot)
		{
			*slot = req;
		}
	}

	if (sc->queue.count > DF_MAX_QUEUED_REQUESTS)
	{
		size_t drop_idx = sc->queue.count - 1;
		for (size_t i = 0; i < sc->queue.count; ++i)
		{
			const df_movie_frame_req* q = (const df_movie_frame_req*)df_array_at(&sc->queue, i);
			if (!q->urgent)
			{
				drop_idx = i;
				break;
			}
		}
		df_array_remove(&sc->queue, drop_idx);
	}
}

static bool sources_is_failed(const df_movie_source_cache* sc, const df_movie_frame_key* key)
{
	for (size_t i = 0; i < sc->failed.count; ++i)
	{
		const df_movie_frame_key* f = (const df_movie_frame_key*)df_array_at(&sc->failed, i);
		if (df_movie_frame_key_eq(f, key))
		{
			return true;
		}
	}
	return false;
}

/* Returns a borrowed ref valid while cache is not cleared (UI thread only). */
static const df_image* sources_fetch(dd_string path, int32_t song, bool is_photo, double time, int32_t max_dim,
                                     bool urgent)
{
	if (path.len == 0 || max_dim <= 0)
	{
		return NULL;
	}
	df_movie_source_cache* sc = &state.sources;
	const df_movie_frame_key key = {
		.path = path,
		.time_ms = is_photo ? 0 : (int32_t)llround(movie_quantize(time) * 1000.0),
		.max_dim = max_dim,
		.song = song,
		.upright = false,
	};

	for (size_t i = 0; i < sc->cache.count; ++i)
	{
		df_movie_cache_entry* e = (df_movie_cache_entry*)df_array_at(&sc->cache, i);
		if (df_movie_frame_key_eq(&e->key, &key))
		{
			e->lru_stamp = ++sc->lru_counter;
			return e->surface;
		}
	}

	if (sources_is_failed(sc, &key))
	{
		return NULL;
	}

	const df_movie_frame_req req = {.key = key, .is_photo = is_photo, .slot = DF_NO_SLOT, .tolerance = 0.0};
	sources_request(req, urgent);
	return NULL;
}

static const df_image* sources_slot_frame(size_t slot, dd_string path, int32_t song, bool is_photo, double time,
                                          int32_t max_dim, double period, bool upright)
{
	if (slot >= DF_SLOT_COUNT || path.len == 0 || max_dim <= 0)
	{
		return NULL;
	}
	df_movie_source_cache* sc = &state.sources;
	df_movie_slot_state* ss = &sc->slots[slot];

	if (!dd_string_eq(ss->path, path) || ss->song != song)
	{
		ss->path = path;
		ss->song = song;
		memset(&ss->shown, 0, sizeof ss->shown);
		if (ss->surface)
		{
			df_image_release(ss->surface);
			ss->surface = NULL;
		}
	}

	if (is_photo)
	{
		const df_movie_frame_key key = {.path = path, .max_dim = max_dim};
		if (df_movie_frame_key_eq(&ss->shown, &key) && ss->surface)
		{
			return ss->surface;
		}
		const df_image* surface = sources_fetch(path, 0, true, 0.0, max_dim, true);
		if (surface)
		{
			ss->shown = key;
			if (ss->surface)
			{
				df_image_release(ss->surface);
			}
			ss->surface = df_image_retain(surface);
		}
		return ss->surface;
	}

	const df_movie_frame_key key = {
		.path = path,
		.time_ms = (int32_t)llround(time * 1000.0),
		.max_dim = max_dim,
		.song = song,
		.upright = upright && df_is_movie_audio(path),
	};
	if (df_movie_frame_key_eq(&ss->shown, &key) && ss->surface)
	{
		return ss->surface;
	}
	if (sources_is_failed(sc, &key))
	{
		return ss->surface;
	}
	const df_movie_frame_req req = {.key = key, .is_photo = false, .slot = slot, .tolerance = period * 0.5};
	sources_request(req, true);
	return ss->surface;
}

typedef struct df_peaks_payload
{
	df_movie_frame_key source;
	uint64_t generation;
	uint32_t cancel_gen;
	df_array peaks; /* uint8_t */
	bool completed;
} df_peaks_payload;

static void sources_cancel_peaks(void)
{
	df_movie_source_cache* sc = &state.sources;
	if (sc->peaks_pending)
	{
		df_cancel_begin(&sc->peaks_cancel);
		sc->peaks_pending = false;
	}
	memset(&sc->peaks_source, 0, sizeof sc->peaks_source);
}

static void df_peaks_payload_release(void* block)
{
	df_peaks_payload* p = (df_peaks_payload*)block;
	df_array_free(&p->peaks);
	dd_free(df_alloc(), p, sizeof *p);
}

static void sources_publish_peaks_ui(void* block)
{
	df_peaks_payload* p = (df_peaks_payload*)block;

	df_movie_source_cache* sc = &state.sources;
	const bool is_pending = sc->peaks_pending && p->cancel_gen == sc->peaks_cancel_gen;
	const df_movie_peak_completion_decision dec = df_decide_movie_peak_completion(sc->generation, p->generation,
	                                                                              is_pending, p->completed);

	if (!dec.accept)
	{
		df_peaks_payload_release(p);
		return;
	}

	if (dec.clear_pending)
	{
		sc->peaks_pending = false;
		memset(&sc->peaks_source, 0, sizeof sc->peaks_source);
	}

	if (dec.store)
	{
		df_movie_peaks_entry* found = NULL;
		for (size_t i = 0; i < sc->peaks.count; ++i)
		{
			df_movie_peaks_entry* e = (df_movie_peaks_entry*)df_array_at(&sc->peaks, i);
			if (df_movie_frame_key_eq(&e->source, &p->source))
			{
				found = e;
				break;
			}
		}
		if (found)
		{
			df_array_free(&found->peaks);
			found->peaks = p->peaks;
			df_array_init(&p->peaks, sizeof(uint8_t)); /* moved out: the release skips it */
		}
		else
		{
			df_movie_peaks_entry* e = (df_movie_peaks_entry*)df_array_push(&sc->peaks);
			if (e)
			{
				e->source = p->source;
				e->peaks = p->peaks;
				df_array_init(&p->peaks, sizeof(uint8_t)); /* moved out: the release skips it */
			}
		}
		movie_view_invalidate_canvas();
		movie_view_invalidate_controls();
	}

	df_peaks_payload_release(p);
}

static void sources_peaks_worker(void* block)
{
	df_peaks_payload* p = (df_peaks_payload*)block;

	df_movie_source_cache* sc = &state.sources;
	if (!df_cancelled(&sc->peaks_cancel, p->cancel_gen))
	{
		df_av_format_decoder* decoder = df_av_format_decoder_create();
		if (decoder)
		{
			if (df_open_movie_audio(decoder, p->source.path, DF_MEDIA_INTENT_PLAYBACK, p->source.song))
			{
				df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
				df_av_format_decoder_extract_audio_peaks(decoder, DF_AUDIO_PEAK_BUCKETS, &sc->peaks_cancel,
				                                         p->cancel_gen, &p->peaks);
			}
			df_av_format_decoder_destroy(decoder);
		}
	}
	p->completed = !df_cancelled(&sc->peaks_cancel, p->cancel_gen);

	/* Refused, the peaks are released: the UI cannot take them. */
	(void)df_ui_post_owned(sources_publish_peaks_ui, p, df_peaks_payload_release);
}

static dd_view_u8 sources_audio_peaks(dd_string path, int32_t song)
{
	dd_view_u8 none = {NULL, 0};
	if (path.len == 0)
	{
		return none;
	}
	df_movie_source_cache* sc = &state.sources;
	const df_movie_frame_key source = {.path = path, .song = song};
	for (size_t i = 0; i < sc->peaks.count; ++i)
	{
		const df_movie_peaks_entry* e = (const df_movie_peaks_entry*)df_array_at(&sc->peaks, i);
		if (df_movie_frame_key_eq(&e->source, &source))
		{
			return (dd_view_u8){e->peaks.p, e->peaks.count};
		}
	}

	if (!sc->peaks_pending || !df_movie_frame_key_eq(&sc->peaks_source, &source))
	{
		sources_cancel_peaks();
		sc->peaks_source = source;
		sc->peaks_cancel_gen = df_cancel_begin(&sc->peaks_cancel);
		sc->peaks_pending = true;

		df_peaks_payload* p = (df_peaks_payload*)dd_alloc(df_alloc(), sizeof *p);
		if (!p)
		{
			/* Never started: the next paint asks again. */
			sc->peaks_pending = false;
			return none;
		}
		memset(p, 0, sizeof *p);
		p->source = source;
		p->generation = sc->generation;
		p->cancel_gen = sc->peaks_cancel_gen;
		df_array_init(&p->peaks, sizeof(uint8_t));
		if (df_async_post_owned(DF_QUEUE_WORK, sources_peaks_worker, p, df_peaks_payload_release) != DD_OK)
		{
			sc->peaks_pending = false;
		}
	}
	return none;
}

static void movie_view_sources_clear(void)
{
	df_movie_source_cache* sc = &state.sources;
	sc->generation++;
	for (size_t i = 0; i < sc->cache.count; ++i)
	{
		df_movie_cache_entry* e = (df_movie_cache_entry*)df_array_at(&sc->cache, i);
		if (e->surface)
		{
			df_image_release(e->surface);
		}
	}
	df_array_clear(&sc->cache);
	df_array_clear(&sc->failed);
	for (size_t i = 0; i < sc->peaks.count; ++i)
	{
		df_movie_peaks_entry* e = (df_movie_peaks_entry*)df_array_at(&sc->peaks, i);
		df_array_free(&e->peaks);
	}
	df_array_clear(&sc->peaks);
	df_array_clear(&sc->queue);
	sc->bytes = 0;
	sc->in_flight = false;
	sources_cancel_peaks();
	for (size_t i = 0; i < DF_SLOT_COUNT; ++i)
	{
		if (sc->slots[i].surface)
		{
			df_image_release(sc->slots[i].surface);
		}
		memset(&sc->slots[i], 0, sizeof sc->slots[i]);
	}
	df_movie_slot_decoders* decs = &sc->decoders;
	const dd_status status = df_async_post(DF_QUEUE_RENDER, slot_decoders_close_task, DF_PAYLOAD(decs));
	if (status != DD_OK)
	{
		/* Not closed here, where a render task may still be using them: the next clear closes them. */
		df_log(df_cs("close movie decoders"), dd_status_name(status));
	}
}

/* ---- Canvas drawing & geometry helpers ------------------------------------------------------------------------- */

static ld_rect dip_to_px_rect(ld_rectf r, float scale, ld_rect origin)
{
	return (ld_rect){
		origin.left + (int32_t)lroundf(r.x * scale),
		origin.top + (int32_t)lroundf(r.y * scale),
		origin.left + (int32_t)lroundf((r.x + r.width) * scale),
		origin.top + (int32_t)lroundf((r.y + r.height) * scale),
	};
}

static draw_font movie_ui_font(const ui_paint_event* p, const ui_theme* theme, bool bold)
{
	(void)theme;
	draw_font font = 0;
	const draw_font_desc desc = {
		.family = df_cs("Segoe UI"),
		.size = 13.0f * p->scale,
		.weight = bold ? 700 : 400,
	};
	draw_font_make(p->text, &desc, &font);
	return font;
}

static draw_font movie_icon_font(const ui_paint_event* p, const ui_theme* theme, float size_dip)
{
	(void)theme;
	draw_font font = 0;
	const draw_font_desc desc = {
		.family = df_cs("FluentSystemIcons-Resizable"),
		.size = size_dip * p->scale,
		.weight = 400,
	};
	draw_font_make(p->text, &desc, &font);
	return font;
}

static void movie_draw_text_px(const ui_paint_event* p, draw_font font, draw_text_style style, dd_string text,
                               ld_rect box, draw_color colour)
{
	if (!font || text.len == 0 || box.right <= box.left || box.bottom <= box.top)
	{
		return;
	}
	const draw_text_layout* layout = NULL;
	const int32_t w = box.right - box.left;
	const int32_t h = box.bottom - box.top;
	if (draw_text_layout_build(p->text, p->scratch, font, style, text, w, h, &layout) != DD_OK || !layout)
	{
		return;
	}
	draw_list_text(p->rec, layout, (ld_point){box.left, box.top}, colour, (draw_highlight_view){NULL, 0});
}

static void movie_draw_icon_px(const ui_paint_event* p, draw_font icon_font, uint32_t codepoint, ld_rect box,
                               draw_color colour)
{
	if (!icon_font || codepoint == 0)
	{
		return;
	}
	char utf8[8];
	const size_t n = txt_utf8_encode(codepoint, dd_slice_of((uint8_t*)utf8, sizeof utf8));
	if (n == 0)
	{
		return;
	}
	movie_draw_text_px(p, icon_font, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_make((const uint8_t*)utf8, n), box,
	                   colour);
}

static void movie_ensure_texture(draw_texture_ref* tex_ref, const df_image* surface)
{
	draw_textures* textures = pf_textures();
	if (!textures || !surface)
	{
		return;
	}
	const dd_image_view view = df_image_view(surface);
	if (tex_ref->generation != 0)
	{
		const dd_image_view* existing = draw_textures_info(textures, *tex_ref);
		if (existing && existing->width == view.width && existing->height == view.height &&
		    existing->format == view.format)
		{
			if (draw_textures_replace(textures, *tex_ref, view) == DD_OK)
			{
				return;
			}
		}
		draw_textures_remove(textures, *tex_ref);
		memset(tex_ref, 0, sizeof *tex_ref);
	}
	draw_textures_put(textures, view, tex_ref);
}

static void movie_release_texture(draw_texture_ref* tex_ref)
{
	if (tex_ref->generation != 0)
	{
		draw_textures* textures = pf_textures();
		if (textures)
		{
			draw_textures_remove(textures, *tex_ref);
		}
		memset(tex_ref, 0, sizeof *tex_ref);
	}
}

/* ---- Timeline strip ------------------------------------------------------------------------------------------ */

static float timeline_content_width(void)
{
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const size_t n = df_movie_project_size(mvs->project);
	return (float)n * (state.timeline_tile_cx + state.timeline_pad) + state.timeline_pad;
}

static float timeline_max_scroll(void)
{
	const float w = state.timeline_bounds.width;
	const float cw = timeline_content_width();
	return cw > w ? cw - w : 0.0f;
}

static bool timeline_can_scroll(void)
{
	const float w = state.timeline_bounds.width;
	return w > 0.0f && timeline_content_width() > w;
}

static float timeline_tiles_bottom(void)
{
	const float bottom = state.timeline_bounds.y + state.timeline_bounds.height;
	return timeline_can_scroll() ? bottom - state.timeline_scrollbar_cy : bottom;
}

static ld_rectf timeline_scrollbar_row(void)
{
	return (ld_rectf){state.timeline_bounds.x,
	                  state.timeline_bounds.y + state.timeline_bounds.height - state.timeline_scrollbar_cy,
	                  state.timeline_bounds.width, state.timeline_scrollbar_cy};
}

static ld_rectf timeline_scrollbar_bounds(void)
{
	const ld_rectf row = timeline_scrollbar_row();
	const float inset = state.timeline_scrollbar_cy * 0.25f > 2.0f ? state.timeline_scrollbar_cy * 0.25f : 2.0f;
	return (ld_rectf){row.x + state.timeline_pad, row.y + inset, row.width - 2.0f * state.timeline_pad,
	                  row.height - 2.0f * inset};
}

static ld_rectf timeline_scrollbar_thumb_bounds(void)
{
	const ld_rectf track = timeline_scrollbar_bounds();
	const float track_w = track.width;
	const float view_w = state.timeline_bounds.width;
	const float content = timeline_content_width() > 1.0f ? timeline_content_width() : 1.0f;
	float thumb_cx = track_w * (view_w / content);
	const float min_thumb = state.timeline_scrollbar_cy * 3.0f;
	if (thumb_cx < min_thumb)
	{
		thumb_cx = min_thumb;
	}
	if (thumb_cx > track_w)
	{
		thumb_cx = track_w;
	}
	const float travel = track_w > thumb_cx ? track_w - thumb_cx : 0.0f;
	const float max_scr = timeline_max_scroll() > 1.0f ? timeline_max_scroll() : 1.0f;
	const float left = track.x + (state.timeline_scroll / max_scr) * travel;
	return (ld_rectf){left, track.y, thumb_cx, track.height};
}

static void timeline_set_scroll(float scroll)
{
	const float max_s = timeline_max_scroll();
	const float clamped = df_clamp_f32(scroll, 0.0f, max_s);
	if (clamped == state.timeline_scroll)
	{
		return;
	}
	state.timeline_scroll = clamped;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_CONTROLLER);
}

static void timeline_scrollbar_to(float x)
{
	const ld_rectf track = timeline_scrollbar_bounds();
	const ld_rectf thumb = timeline_scrollbar_thumb_bounds();
	const float travel = track.width - thumb.width;
	if (travel <= 0.0f)
	{
		timeline_set_scroll(0.0f);
		return;
	}
	const float pos = df_clamp_f32(x - track.x, 0.0f, travel);
	timeline_set_scroll((pos / travel) * timeline_max_scroll());
}

static void timeline_reveal(size_t index)
{
	const float w = state.timeline_bounds.width;
	if (w <= 0.0f)
	{
		state.has_pending_reveal = true;
		state.pending_reveal = index;
		return;
	}
	const float left = state.timeline_pad + (float)index * (state.timeline_tile_cx + state.timeline_pad);
	const float right = left + state.timeline_tile_cx;
	if (left - state.timeline_pad < state.timeline_scroll)
	{
		timeline_set_scroll(left - state.timeline_pad);
	}
	else if (right + state.timeline_pad > state.timeline_scroll + w)
	{
		timeline_set_scroll(right + state.timeline_pad - w);
	}
}

static ld_rectf timeline_tile_bounds(size_t index, ld_rectf r)
{
	const float x = r.x + state.timeline_pad + (float)index * (state.timeline_tile_cx + state.timeline_pad) -
	                state.timeline_scroll;
	return (ld_rectf){x, r.y + state.timeline_pad, state.timeline_tile_cx, state.timeline_tile_cy};
}

static int32_t timeline_hit(ld_pointf loc)
{
	if (loc.x < state.timeline_bounds.x || loc.x >= state.timeline_bounds.x + state.timeline_bounds.width ||
	    loc.y < state.timeline_bounds.y || loc.y >= state.timeline_bounds.y + state.timeline_bounds.height)
	{
		return -1;
	}
	if (timeline_can_scroll() && loc.y >= timeline_tiles_bottom())
	{
		return -1;
	}
	const float offset = loc.x - (state.timeline_bounds.x + state.timeline_pad) + state.timeline_scroll;
	if (offset < 0.0f)
	{
		return -1;
	}
	const float step = (state.timeline_tile_cx + state.timeline_pad) > 1.0f
	                       ? (state.timeline_tile_cx + state.timeline_pad)
	                       : 1.0f;
	const int32_t idx = (int32_t)(offset / step);
	const size_t n = df_movie_project_size(df_app_movie_view_state()->project);
	return (idx >= 0 && (size_t)idx < n) ? idx : -1;
}

static int32_t timeline_drop_index(ld_pointf loc)
{
	const float step = (state.timeline_tile_cx + state.timeline_pad) > 1.0f
	                       ? (state.timeline_tile_cx + state.timeline_pad)
	                       : 1.0f;
	const float offset = loc.x - (state.timeline_bounds.x + state.timeline_pad) + state.timeline_scroll;
	const int32_t n = (int32_t)df_movie_project_size(df_app_movie_view_state()->project);
	return df_clamp_i32((int32_t)((offset + step * 0.5f) / step), 0, n);
}

static int32_t timeline_clips_in_view(void)
{
	const float w = state.timeline_bounds.width;
	const float step = (state.timeline_tile_cx + state.timeline_pad) > 1.0f
	                       ? (state.timeline_tile_cx + state.timeline_pad)
	                       : 1.0f;
	const int32_t c = (int32_t)(w / step);
	return c > 1 ? c : 1;
}

static bool timeline_is_dragging(void)
{
	return state.drag_from >= 0 && state.drag_to >= 0;
}

static bool timeline_edge_scroll(void)
{
	if (!timeline_is_dragging())
	{
		state.edge_scroll_last = 0.0;
		return false;
	}
	const double now = df_av_now();
	const double dt = state.edge_scroll_last > 0.0 && now > state.edge_scroll_last ? now - state.edge_scroll_last
	                                                                               : 0.016;
	state.edge_scroll_last = now;
	const ld_pointf delta = df_edge_scroll_step(state.timeline_bounds, state.drag_loc, 32.0f, 360.0f, dt);
	if (delta.x == 0.0f)
	{
		return false;
	}
	const float before = state.timeline_scroll;
	timeline_set_scroll(state.timeline_scroll + delta.x);
	if (state.timeline_scroll == before)
	{
		return false;
	}
	state.drag_to = timeline_drop_index(state.drag_loc);
	return true;
}

static void timeline_end_drag(void)
{
	state.drag_from = -1;
	state.drag_to = -1;
	state.edge_scroll_last = 0.0;
}

static void timeline_prune_textures(void)
{
	if (state.strip_textures.count <= state.strip_drawn.count)
	{
		return;
	}
	for (size_t i = state.strip_textures.count; i > 0; --i)
	{
		df_movie_strip_tex* st = (df_movie_strip_tex*)df_array_at(&state.strip_textures, i - 1);
		bool keep = false;
		for (size_t j = 0; j < state.strip_drawn.count; ++j)
		{
			const df_movie_frame_key* dk = (const df_movie_frame_key*)df_array_at(&state.strip_drawn, j);
			if (df_movie_frame_key_eq(&st->key, dk))
			{
				keep = true;
				break;
			}
		}
		if (!keep)
		{
			if (st->surface)
			{
				df_image_release(st->surface);
			}
			movie_release_texture(&st->texture);
			df_array_remove(&state.strip_textures, i - 1);
		}
	}
}

static void timeline_clear_textures(void)
{
	for (size_t i = 0; i < state.strip_textures.count; ++i)
	{
		df_movie_strip_tex* st = (df_movie_strip_tex*)df_array_at(&state.strip_textures, i);
		if (st->surface)
		{
			df_image_release(st->surface);
		}
		movie_release_texture(&st->texture);
	}
	df_array_clear(&state.strip_textures);
}

static void timeline_paint(const ui_paint_event* p, const ui_theme* theme, draw_font font, draw_font icon_font)
{
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip_view clips = df_movie_project_clips(mvs->project);
	const ld_rect r = dip_to_px_rect(state.timeline_bounds, p->scale, p->pixels);
	const float pad_px = 4.0f * p->scale;
	const int32_t pad1 = df_max_i32(1, (int32_t)lroundf(2.0f * p->scale));

	draw_font_info fi = {0};
	draw_font_metrics(p->text, font, &fi);
	const int32_t text_cy = fi.height > 0 ? fi.height : (int32_t)lroundf(16.0f * p->scale);

	draw_list_fill_rect(p->rec, r, draw_color_from_color32(theme->panel));

	int32_t playing_index = -1;
	if (clips.len > 0)
	{
		df_movie_timing timing;
		df_movie_timing_init(&timing);
		if (df_movie_project_timing(mvs->project, &timing) == DD_OK && timing.starts.count > 0)
		{
			playing_index = (int32_t)df_movie_step_origin((dd_view_f64){(const double*)timing.starts.p,
			                                                            timing.starts.count},
			                                              0, true, mvs->playhead);
		}
		df_movie_timing_free(&timing);
	}

	const bool dragging = timeline_is_dragging();
	df_array_clear(&state.strip_drawn);

	draw_list_clip_push(p->rec, r);

	const size_t current = df_movie_project_current(mvs->project);
	const bool has_focus = ui_window_focus(df_frame_window()) == &state.block.view;

	for (size_t i = 0; i < clips.len; ++i)
	{
		const ld_rectf tile_f = timeline_tile_bounds(i, state.timeline_bounds);
		if (tile_f.x + tile_f.width < state.timeline_bounds.x ||
		    tile_f.x > state.timeline_bounds.x + state.timeline_bounds.width)
		{
			continue;
		}
		const ld_rect tile = dip_to_px_rect(tile_f, p->scale, p->pixels);
		const df_movie_clip* clip = &clips.p[i];
		const bool is_focus = i == current;
		const bool is_selected = df_movie_project_is_selected(mvs->project, i);
		const float tile_alpha = (dragging && is_selected) ? 0.5f : 1.0f;

		draw_color bg = is_selected ? draw_color_from_color32(has_focus ? theme->selection : theme->raised)
		                            : draw_color_from_color32(theme->raised);
		bg = draw_color_with_alpha(bg, bg.a * tile_alpha);
		draw_list_fill_rect(p->rec, tile, bg);

		const ld_rect target = {tile.left + pad1, tile.top + pad1, tile.right - pad1, tile.bottom - pad1};

		if (clip->is_text)
		{
			const bool empty = clip->text.len == 0;
			const uint32_t scr_bg = empty ? UINT32_C(0xff000000) : DF_MOVIE_SCREEN_BACKGROUND;
			draw_list_fill_rect(p->rec, target, draw_color_from_color32(scr_bg));
			const ld_rect tbox = {target.left + pad1, target.top + pad1, target.right - pad1, target.bottom - pad1};
			const dd_string words = empty ? df_tt(DF_T_MOVIE_SCREEN_TITLE) : clip->text;
			movie_draw_text_px(p, font, DRAW_TEXT_MULTILINE_CENTRE, words, tbox,
			                   draw_color_rgba8(255, 255, 255, empty ? 115 : 255));
		}
		else if (df_movie_clip_is_lost(clip))
		{
			const draw_color warn = draw_color_from_color32(theme->warning);
			const ld_rect icon_box = {target.left, target.top, target.right, target.bottom - text_cy};
			movie_draw_icon_px(p, icon_font, DF_ICON_ERROR, icon_box, warn);
			const ld_rect name_box = {target.left, icon_box.bottom, target.right, target.bottom};
			movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, sys_path_file_name(clip->path), name_box, warn);
		}
		else
		{
			const int32_t raw_dim = df_max_i32(target.right - target.left, target.bottom - target.top);
			const int32_t max_dim = df_clamp_i32(((raw_dim + 63) / 64) * 64, 128, 320);
			const df_image* surface = sources_fetch(clip->path, clip->song, clip->is_photo, clip->start, max_dim,
			                                        false);
			if (!surface)
			{
				movie_draw_text_px(p, font, DRAW_TEXT_MULTILINE_CENTRE, sys_path_file_name(clip->path), target,
				                   draw_color_with_alpha(draw_color_from_color32(theme->text), 0.5f));
			}
			else
			{
				const df_movie_frame_key key = {
					.path = clip->path,
					.time_ms = clip->is_photo ? 0 : (int32_t)llround(clip->start * 1000.0),
					.max_dim = max_dim,
					.song = clip->song,
				};
				df_movie_frame_key* dk = (df_movie_frame_key*)df_array_push(&state.strip_drawn);
				if (dk)
				{
					*dk = key;
				}
				df_movie_strip_tex* entry = NULL;
				for (size_t j = 0; j < state.strip_textures.count; ++j)
				{
					df_movie_strip_tex* cand = (df_movie_strip_tex*)df_array_at(&state.strip_textures, j);
					if (df_movie_frame_key_eq(&cand->key, &key))
					{
						entry = cand;
						break;
					}
				}
				if (!entry)
				{
					entry = (df_movie_strip_tex*)df_array_push(&state.strip_textures);
					if (entry)
					{
						memset(entry, 0, sizeof *entry);
						entry->key = key;
					}
				}
				if (entry)
				{
					if (entry->texture.generation == 0 || entry->surface != surface)
					{
						if (entry->surface)
						{
							df_image_release(entry->surface);
						}
						entry->surface = df_image_retain(surface);
						movie_ensure_texture(&entry->texture, surface);
					}
					if (entry->texture.generation != 0)
					{
						const ld_size dst_ext = {target.right - target.left, target.bottom - target.top};
						const ld_size fitted = draw_scale_dimensions_to_size((ld_size){surface->pixels.width,
						                                                               surface->pixels.height},
						                                                     dst_ext, false);
						const int32_t cx = (target.left + target.right) / 2;
						const int32_t cy = (target.top + target.bottom) / 2;
						const ld_rect dst = {cx - fitted.width / 2, cy - fitted.height / 2,
						                     cx - fitted.width / 2 + fitted.width,
						                     cy - fitted.height / 2 + fitted.height};
						draw_list_image(p->rec, entry->texture, dst, (ld_rect){0, 0, 0, 0}, 0, 1.0f,
						                DRAW_SAMPLER_BILINEAR);
					}
				}
			}
		}

		if (!clip->is_text && clip->text.len > 0)
		{
			const ld_rect band = {target.left, df_max_i32(target.top, target.bottom - text_cy), target.right,
			                      target.bottom};
			const uint8_t* nl = (const uint8_t*)memchr(clip->text.p, '\n', clip->text.len);
			const dd_string line = {clip->text.p, nl ? (size_t)(nl - clip->text.p) : clip->text.len};
			draw_list_fill_rect(p->rec, band, draw_color_rgba8(0, 0, 0, 153));
			const ld_rect lbox = {band.left + pad1, band.top, band.right - pad1, band.bottom};
			movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, line, lbox, draw_color_rgba8(255, 255, 255, 255));
		}

		if (is_focus)
		{
			draw_list_stroke_rect(p->rec, tile, df_max_i32(1, pad1), draw_color_from_color32(theme->accent));
		}

		if ((int32_t)i == playing_index)
		{
			const ld_rect bar = {tile.left, tile.bottom - pad1, tile.right, tile.bottom};
			draw_list_fill_rect(p->rec, bar, draw_color_from_color32(theme->accent));
		}

		const ld_rect label = {tile.left, tile.bottom, tile.right, tile.bottom + text_cy};
		char dur_buf[32];
		const dd_string dur_str = movie_format_clock(df_movie_clip_duration(clip),
		                                             dd_slice_of(dur_buf, sizeof dur_buf));
		char lbl_buf[40];
		if (df_movie_clip_is_trimmed(clip))
		{
			snprintf(lbl_buf, sizeof lbl_buf, "%.*s *", (int)dur_str.len, dur_str.p);
		}
		else
		{
			snprintf(lbl_buf, sizeof lbl_buf, "%.*s", (int)dur_str.len, dur_str.p);
		}
		movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(lbl_buf), label,
		                   draw_color_from_color32(theme->text));
	}

	if (dragging || state.has_external_drop)
	{
		const int32_t marker = dragging ? state.drag_to : state.external_drop_to;
		const float mx = state.timeline_bounds.x + state.timeline_pad +
		                 (float)marker * (state.timeline_tile_cx + state.timeline_pad) - state.timeline_pad * 0.5f -
		                 state.timeline_scroll;
		const ld_rect mrect = {
			p->pixels.left + (int32_t)lroundf(mx * p->scale) - 1,
			r.top + (int32_t)lroundf(pad_px),
			p->pixels.left + (int32_t)lroundf(mx * p->scale) + 2,
			r.top + (int32_t)lroundf((state.timeline_pad + state.timeline_tile_cy) * p->scale),
		};
		draw_list_fill_rect(p->rec, mrect, draw_color_from_color32(theme->text));
	}

	draw_list_clip_pop(p->rec);

	if (timeline_can_scroll())
	{
		const ld_rect track = dip_to_px_rect(timeline_scrollbar_bounds(), p->scale, p->pixels);
		const ld_rect thumb = dip_to_px_rect(timeline_scrollbar_thumb_bounds(), p->scale, p->pixels);
		const draw_color fg = draw_color_from_color32(theme->text);
		draw_list_fill_rounded_rect(p->rec, track, (track.bottom - track.top) / 2, draw_color_with_alpha(fg, 0.15f));
		draw_list_fill_rounded_rect(p->rec, thumb, (thumb.bottom - thumb.top) / 2, draw_color_with_alpha(fg, 0.55f));

		const float cw = timeline_content_width() > 1.0f ? timeline_content_width() : 1.0f;
		const float track_w = (float)(track.right - track.left);
		const int32_t mark_w = df_max_i32(2, (int32_t)lroundf(2.0f * p->scale));
		const draw_color mark_clr = draw_color_from_color32(theme->accent);
		for (size_t i = 0; i < clips.len; ++i)
		{
			if (!df_movie_project_is_selected(mvs->project, i))
			{
				continue;
			}
			const float centre = state.timeline_pad + (float)i * (state.timeline_tile_cx + state.timeline_pad) +
			                     state.timeline_tile_cx * 0.5f;
			const int32_t mx = track.left + (int32_t)lroundf((centre / cw) * track_w);
			const ld_rect m = {mx - mark_w / 2, track.top, mx + (mark_w + 1) / 2, track.bottom};
			draw_list_fill_rect(p->rec, m, mark_clr);
		}
	}

	timeline_prune_textures();
}

/* ---- Trim control -------------------------------------------------------------------------------------------- */

static float trim_level_track_cy(void)
{
	return 18.0f;
}

static ld_rectf trim_track_bounds(ld_rectf r)
{
	const float top = r.y + (float)DF_TRIM_FRAME_CY + 4.0f;
	return (ld_rectf){r.x + 8.0f, top, r.width - 16.0f, trim_level_track_cy()};
}

static ld_rectf trim_play_bounds(ld_rectf r)
{
	const ld_rectf track = trim_track_bounds(r);
	const float track_bottom = track.y + track.height;
	const float cy = (r.y + r.height) - track_bottom;
	return (ld_rectf){r.x, track_bottom, cy, cy};
}

static ld_rectf trim_reset_bounds(ld_rectf r)
{
	const ld_rectf track = trim_track_bounds(r);
	const float track_bottom = track.y + track.height;
	const float cy = (r.y + r.height) - track_bottom;
	return (ld_rectf){r.x + r.width - cy, track_bottom, cy, cy};
}

static float trim_to_x(ld_rectf track, double time)
{
	if (state.trim_limit <= 0.0)
	{
		return track.x;
	}
	const float frac = (float)df_clamp_f64(time / state.trim_limit, 0.0, 1.0);
	return track.x + track.width * frac;
}

static bool trim_can_play(void)
{
	const df_movie_clip* clip = df_movie_project_current_clip(df_app_movie_view_state()->project);
	return clip && !clip->is_photo && !clip->is_text && !clip->is_missing && df_movie_clip_duration(clip) > 0.0;
}

static bool trim_can_reset(void)
{
	const df_movie_clip* clip = df_movie_project_current_clip(df_app_movie_view_state()->project);
	return clip && !clip->is_photo && !clip->is_text && !clip->is_missing && df_movie_clip_is_trimmed(clip);
}

static int32_t trim_hit_handle(ld_pointf loc, ld_rectf bounds)
{
	if (state.trim_limit <= 0.0 || loc.x < bounds.x || loc.x >= bounds.x + bounds.width || loc.y < bounds.y ||
	    loc.y >= bounds.y + bounds.height)
	{
		return -1;
	}
	const ld_rectf track = trim_track_bounds(bounds);
	const float grab = 12.0f;
	if (loc.y < track.y - grab || loc.y > track.y + track.height + grab)
	{
		return -1;
	}
	const float xs = trim_to_x(track, state.trim_start);
	const float xe = trim_to_x(track, state.trim_end);
	const int32_t dx_start = (int32_t)lroundf(fabsf(loc.x - xs));
	const int32_t dx_end = (int32_t)lroundf(fabsf(loc.x - xe));
	if (df_min_i32(dx_start, dx_end) > (int32_t)grab)
	{
		return -1;
	}
	return df_pick_movie_trim_handle(dx_start, dx_end, loc.x < xs, state.trim_start, state.trim_end, state.trim_limit);
}

static void trim_paint(const ui_paint_event* p, const ui_theme* theme, draw_font font, draw_font icon_font)
{
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	const ld_rectf bounds = {0.0f, 0.0f, (float)(p->pixels.right - p->pixels.left) / p->scale,
	                         (float)(p->pixels.bottom - p->pixels.top) / p->scale};
	state.trim_bounds = bounds;

	const ld_rectf frame_f = {bounds.x, bounds.y, bounds.width, (float)DF_TRIM_FRAME_CY};
	const ld_rect target = dip_to_px_rect(frame_f, p->scale, p->pixels);
	draw_list_fill_rect(p->rec, target, draw_color_from_color32(theme->panel));

	if (clip && !clip->is_missing && !clip->is_text)
	{
		const int32_t max_dim = df_max_i32(target.right - target.left, target.bottom - target.top);
		if (clip->is_photo)
		{
			const df_image* surface = sources_fetch(clip->path, 0, true, 0.0, max_dim, true);
			if (surface)
			{
				if (state.trim_in_frame.surface != surface)
				{
					if (state.trim_in_frame.surface)
					{
						df_image_release(state.trim_in_frame.surface);
					}
					state.trim_in_frame.surface = df_image_retain(surface);
					movie_ensure_texture(&state.trim_in_frame.texture, surface);
				}
				if (state.trim_in_frame.texture.generation != 0)
				{
					const ld_rect dst = dip_to_px_rect(movie_fit_into_f((ld_size){surface->pixels.width,
					                                                              surface->pixels.height},
					                                                    frame_f),
					                                   p->scale, p->pixels);
					draw_list_image(p->rec, state.trim_in_frame.texture, dst, (ld_rect){0, 0, 0, 0}, 0, 1.0f,
					                DRAW_SAMPLER_BILINEAR);
				}
			}
		}
		else if (state.trim_limit > 0.0)
		{
			const bool playing = mvs->playing == DF_MOVIE_PLAYING_CLIP;
			bool drew_session = false;
			if (playing && !clip->is_audio && clip->extent.width > 0 && clip->extent.height > 0 && state.clip_session)
			{
				draw_textures* textures = pf_textures();
				if (textures && df_av_session_update_texture(state.clip_session, textures, &state.clip_texture) !=
				                    DF_RENDER_INVALID)
				{
					if (state.clip_texture.generation != 0)
					{
						const ld_rect dst = dip_to_px_rect(movie_fit_into_f(clip->extent, frame_f), p->scale,
						                                   p->pixels);
						draw_list_image(p->rec, state.clip_texture, dst, (ld_rect){0, 0, 0, 0}, 0, 1.0f,
						                DRAW_SAMPLER_BILINEAR);
						drew_session = true;
					}
				}
			}

			if (!drew_session)
			{
				const bool at_end = !playing &&
				                    (state.trim_tracking < 0 ? state.trim_last_handle : state.trim_tracking) == 1;
				const double time = playing
				                        ? mvs->clip_playhead
				                        : (at_end
				                               ? df_movie_last_kept_frame_time(clip, state.trim_start, state.trim_end)
				                               : state.trim_start);
				const size_t slot = at_end ? DF_SLOT_TRIM_OUT : DF_SLOT_TRIM_IN;
				df_movie_held_frame* held = at_end ? &state.trim_out_frame : &state.trim_in_frame;
				const df_image* surface = sources_slot_frame(slot, clip->path, clip->song, false, time, max_dim,
				                                             df_movie_frame_period(clip), false);
				if (surface)
				{
					if (held->surface != surface)
					{
						if (held->surface)
						{
							df_image_release(held->surface);
						}
						held->surface = df_image_retain(surface);
						movie_ensure_texture(&held->texture, surface);
					}
					if (held->texture.generation != 0)
					{
						const ld_rect dst = dip_to_px_rect(movie_fit_into_f((ld_size){surface->pixels.width,
						                                                              surface->pixels.height},
						                                                    frame_f),
						                                   p->scale, p->pixels);
						draw_list_image(p->rec, held->texture, dst, (ld_rect){0, 0, 0, 0}, 0, 1.0f,
						                DRAW_SAMPLER_BILINEAR);
					}
				}
			}
		}
	}

	if (!clip || clip->is_photo || clip->is_text)
	{
		return;
	}

	const ld_rectf track_f = trim_track_bounds(bounds);
	const ld_rect track = dip_to_px_rect(track_f, p->scale, p->pixels);
	draw_list_fill_rect(p->rec, track, draw_color_from_color32(theme->raised));

	if (state.trim_limit <= 0.0)
	{
		return;
	}

	const ld_rectf sel_f = rectf_edges(trim_to_x(track_f, state.trim_start), track_f.y,
	                                   trim_to_x(track_f, state.trim_end), track_f.y + track_f.height);
	const ld_rect sel = dip_to_px_rect(sel_f, p->scale, p->pixels);
	draw_list_fill_rect(p->rec, sel, draw_color_from_color32(theme->selection));

	const dd_view_u8 peaks = sources_audio_peaks(clip->path, clip->song);
	const int32_t track_cx = track.right - track.left;
	if (peaks.len > 0 && track_cx > 0)
	{
		const int32_t bar_cx = df_max_i32(1, (int32_t)lroundf(p->scale));
		const int32_t step = bar_cx + 1;
		const int32_t mid = (track.top + track.bottom) / 2;
		const int32_t half_cy = df_max_i32(1, (track.bottom - track.top - 2) / 2);
		const draw_color inside = draw_color_from_color32(theme->text);
		const draw_color outside = draw_color_with_alpha(inside, 0.35f);
		for (int32_t x = track.left; x < track.right; x += step)
		{
			const size_t bucket = (size_t)(((int64_t)(x - track.left) * (int64_t)peaks.len) / track_cx);
			const double level = (double)peaks.p[bucket < peaks.len ? bucket : peaks.len - 1] / 255.0;
			const int32_t cy = (int32_t)llround((double)half_cy * level);
			if (cy <= 0)
			{
				continue;
			}
			const ld_rect bar = {x, mid - cy, df_min_i32(x + bar_cx, track.right), mid + cy};
			draw_list_fill_rect(p->rec, bar, (x >= sel.left && x < sel.right) ? inside : outside);
		}
	}

	if (mvs->playing == DF_MOVIE_PLAYING_CLIP)
	{
		const float px_f = trim_to_x(track_f, mvs->clip_playhead);
		const int32_t px = p->pixels.left + (int32_t)lroundf(px_f * p->scale);
		draw_list_fill_rect(p->rec, (ld_rect){px, track.top, px + 2, track.bottom},
		                    draw_color_from_color32(theme->accent));
	}

	const draw_color fg = draw_color_from_color32(theme->text);
	const int32_t half = df_max_i32(3, (int32_t)lroundf(3.0f * p->scale));
	const double handle_times[2] = {state.trim_start, state.trim_end};
	for (int32_t h = 0; h < 2; ++h)
	{
		const int32_t hx = p->pixels.left + (int32_t)lroundf(trim_to_x(track_f, handle_times[h]) * p->scale);
		const ld_rect hbox = {hx - half, track.top - half, hx + half, track.bottom + half};
		draw_list_fill_rounded_rect(p->rec, hbox, half, fg);
	}

	char sb[32];
	char eb[32];
	const dd_string sstr = movie_format_clock(state.trim_start, dd_slice_of(sb, sizeof sb));
	const dd_string estr = movie_format_clock(state.trim_end, dd_slice_of(eb, sizeof eb));
	char lbl[72];
	snprintf(lbl, sizeof lbl, "%.*s - %.*s", (int)sstr.len, sstr.p, (int)estr.len, estr.p);
	const ld_rect lbl_px = {p->pixels.left, track.bottom, p->pixels.right, p->pixels.bottom};
	movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(lbl), lbl_px, fg);

	if (trim_can_play())
	{
		const uint32_t ic = mvs->playing == DF_MOVIE_PLAYING_CLIP ? DF_ICON_PAUSE : DF_ICON_PLAY;
		movie_draw_icon_px(p, icon_font, ic, dip_to_px_rect(trim_play_bounds(bounds), p->scale, p->pixels), fg);
	}
	if (trim_can_reset())
	{
		movie_draw_icon_px(p, icon_font, DF_ICON_UNDO, dip_to_px_rect(trim_reset_bounds(bounds), p->scale, p->pixels),
		                   fg);
	}
}

/* ---- Song control -------------------------------------------------------------------------------------------- */

static void song_arrange(const ui_paint_event* p, draw_font font, ld_rectf r)
{
	df_movie_song_parts* parts = &state.song_parts;
	memset(parts, 0, sizeof *parts);
	const df_movie_clip* clip = df_movie_project_current_clip(df_app_movie_view_state()->project);
	const int32_t songs = clip ? clip->songs : 1;

	draw_font_info fi = {0};
	draw_font_metrics(p->text, font, &fi);
	const float line = fi.height > 0 ? (float)fi.height / p->scale : 16.0f;
	const float chip_h = line + 6.0f;
	const float chip_w = line * 2.0f > 30.0f ? line * 2.0f : 30.0f;
	const float gap = 4.0f;
	const float pitch = chip_w + gap;

	ld_size lbl_sz = {0, 0};
	draw_text_measure(p->text, font, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_PROP_NAME_TRACK), (int32_t)(r.width * p->scale),
	                  0, &lbl_sz);
	const float label_w = (float)lbl_sz.width / p->scale + 8.0f;

	parts->label = (ld_rectf){r.x, r.y, label_w, chip_h};
	const float left = parts->label.x + parts->label.width + gap;
	const float avail = (r.x + r.width) - left + gap;
	const int32_t per_row = (int32_t)(avail / pitch) > 1 ? (int32_t)(avail / pitch) : 1;
	const int32_t rows = (songs + per_row - 1) / per_row;

	if (rows <= 3 && songs <= DF_MAX_SONG_CHIPS)
	{
		for (int32_t i = 0; i < songs; ++i)
		{
			const float x = left + (float)(i % per_row) * pitch;
			const float y = r.y + (float)(i / per_row) * (chip_h + gap);
			parts->chips[parts->chip_count++] = (ld_rectf){x, y, chip_w, chip_h};
		}
		parts->height = (float)rows * chip_h + (float)(rows - 1) * gap;
	}
	else
	{
		parts->previous = (ld_rectf){left, r.y, chip_w, chip_h};
		parts->counter = (ld_rectf){parts->previous.x + parts->previous.width + gap, r.y, chip_w * 3.0f, chip_h};
		parts->next = (ld_rectf){parts->counter.x + parts->counter.width + gap, r.y, chip_w, chip_h};
		parts->height = chip_h;
	}
}

static void song_paint(const ui_paint_event* p, const ui_theme* theme, draw_font font)
{
	const df_movie_clip* clip = df_movie_project_current_clip(df_app_movie_view_state()->project);
	if (!clip)
	{
		return;
	}
	const ld_rectf bounds = {0.0f, 0.0f, (float)(p->pixels.right - p->pixels.left) / p->scale,
	                         (float)(p->pixels.bottom - p->pixels.top) / p->scale};
	state.song_bounds = bounds;
	song_arrange(p, font, bounds);

	const draw_color fg = draw_color_from_color32(theme->text);
	const int32_t radius = df_max_i32(1, (int32_t)lroundf(3.0f * p->scale));
	movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_PROP_NAME_TRACK),
	                   dip_to_px_rect(state.song_parts.label, p->scale, p->pixels), fg);

	for (size_t i = 0; i < state.song_parts.chip_count; ++i)
	{
		const bool lit = (int32_t)i + 1 == clip->song;
		const ld_rect box = dip_to_px_rect(state.song_parts.chips[i], p->scale, p->pixels);
		const draw_color bg = draw_color_from_color32(lit ? theme->selection : theme->raised);
		draw_list_fill_rounded_rect(p->rec, box, radius, bg);
		char num[16];
		snprintf(num, sizeof num, "%zu", i + 1);
		movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(num), box,
		                   lit ? draw_color_from_color32(theme->selection_text) : fg);
	}

	if (state.song_parts.counter.width > 0.0f)
	{
		const draw_color bg = draw_color_from_color32(theme->raised);
		const ld_rect prev_box = dip_to_px_rect(state.song_parts.previous, p->scale, p->pixels);
		const ld_rect next_box = dip_to_px_rect(state.song_parts.next, p->scale, p->pixels);
		const ld_rect cnt_box = dip_to_px_rect(state.song_parts.counter, p->scale, p->pixels);
		draw_list_fill_rounded_rect(p->rec, prev_box, radius, bg);
		movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs("<"), prev_box, fg);
		draw_list_fill_rounded_rect(p->rec, next_box, radius, bg);
		movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(">"), next_box, fg);
		char cnt[32];
		snprintf(cnt, sizeof cnt, "%d / %d", (int)clip->song, (int)clip->songs);
		movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(cnt), cnt_box, fg);
	}
}

/* ---- Preview layout & rendering ------------------------------------------------------------------------------ */

static void movie_view_layout_canvas(float w, float h, float scale)
{
	state.extent = (ld_sizef){w, h};
	const float pad1 = 4.0f;
	const float pad2 = 8.0f;
	const ld_rectf outer = rectf_edges(pad2, pad2, w > pad2 ? w - pad2 : pad2, h > pad2 ? h - pad2 : pad2);

	const float default_strip_cy = (float)DF_TIMELINE_TILE_CY + pad2 * 3.0f + 18.0f + 10.0f;
	const float transport_cy = 18.0f + pad2 * 2.0f;
	const float splitter_cy = 8.0f;
	const float available = h > splitter_cy ? h - splitter_cy : 0.0f;
	const float min_strip = 96.0f;
	const float min_above = 120.0f + transport_cy + pad2 * 3.0f;
	const float lo = min_strip < available / 3.0f ? min_strip : available / 3.0f;
	float hi = available * 0.6f < available - min_above ? available * 0.6f : available - min_above;
	if (hi < lo)
	{
		hi = lo;
	}
	const int32_t s_pos = df_setting()->strip_splitter_pos;
	const float preferred = s_pos > 0 ? available * ((float)s_pos / (float)DF_VIEW_SPLITTER_MAX) : default_strip_cy;
	const float strip_cy = df_clamp_f32(preferred, lo, hi);

	const float outer_bottom = outer.y + outer.height;
	const float outer_right = outer.x + outer.width;
	const float strip_top = outer_bottom - strip_cy > outer.y ? outer_bottom - strip_cy : outer.y;
	const ld_rectf strip = rectf_edges(outer.x, strip_top, outer_right, outer_bottom);

	const float splitter_top = strip.y - splitter_cy > outer.y ? strip.y - splitter_cy : outer.y;
	state.splitter_bounds = rectf_edges(outer.x, splitter_top, outer_right, strip.y);
	state.splitter_height = splitter_cy;
	state.splitter_min_strip = min_strip;
	state.splitter_min_above = min_above;
	state.splitter_outer_bottom = outer_bottom;

	const float transport_bottom = splitter_top - pad1 > outer.y ? splitter_top - pad1 : outer.y;
	const float transport_top = transport_bottom - transport_cy > outer.y ? transport_bottom - transport_cy : outer.y;
	state.transport_bounds = rectf_edges(outer.x, transport_top, outer_right, transport_bottom);

	const float play_cx = 36.0f;
	state.prev_bounds = (ld_rectf){state.transport_bounds.x, state.transport_bounds.y, play_cx,
	                               state.transport_bounds.height};
	state.play_bounds = (ld_rectf){state.prev_bounds.x + state.prev_bounds.width, state.transport_bounds.y, play_cx,
	                               state.transport_bounds.height};
	state.next_bounds = (ld_rectf){state.play_bounds.x + state.play_bounds.width, state.transport_bounds.y, play_cx,
	                               state.transport_bounds.height};

	const float clock_cx = 104.0f;
	const float scrub_left = state.next_bounds.x + state.next_bounds.width + pad2;
	const float tb_right = state.transport_bounds.x + state.transport_bounds.width;
	const float scrub_right = tb_right - clock_cx - pad2 > scrub_left ? tb_right - clock_cx - pad2 : scrub_left;
	state.scrubber_bounds = rectf_edges(scrub_left, state.transport_bounds.y, scrub_right,
	                                    state.transport_bounds.y + state.transport_bounds.height);

	const float prev_bottom = state.transport_bounds.y - pad2 > outer.y ? state.transport_bounds.y - pad2 : outer.y;
	state.preview_bounds = rectf_edges(outer.x, outer.y, outer_right, prev_bottom);

	state.timeline_bounds = strip;
	const float chrome_cy = pad2 * 3.0f + 18.0f + 10.0f;
	const float strip_h = strip.height;
	state.timeline_tile_cy = (strip_h - chrome_cy) > 40.0f ? (strip_h - chrome_cy) : 40.0f;
	state.timeline_tile_cx = state.timeline_tile_cy * ((float)DF_TIMELINE_TILE_CX / (float)DF_TIMELINE_TILE_CY);
	state.timeline_pad = pad2;
	state.timeline_scrollbar_cy = 10.0f;
	state.timeline_scale = scale;

	if (state.has_pending_reveal)
	{
		const size_t idx = state.pending_reveal;
		state.has_pending_reveal = false;
		timeline_reveal(idx);
	}
	timeline_set_scroll(state.timeline_scroll);
}

static ld_rectf calc_preview_target_f(ld_size source)
{
	return movie_fit_into_f(source, state.preview_bounds);
}

static ld_rectf calc_preview_picture_f(ld_size source)
{
	const df_movie_output out = df_movie_project_output(df_app_movie_view_state()->project);
	const ld_rectf frame = calc_preview_target_f(out.extent);
	return movie_fit_into_f(source, frame);
}

static void draw_preview_caption(const ui_paint_event* p, const df_movie_frame_text* shown)
{
	if (!df_movie_frame_text_is_shown(shown))
	{
		return;
	}
	const df_movie_project* project = df_app_movie_view_state()->project;
	const df_movie_clip_view clips = df_movie_project_clips(project);
	if ((size_t)shown->index >= clips.len)
	{
		return;
	}
	const dd_string text = clips.p[shown->index].text;
	const df_movie_output out = df_movie_project_output(project);
	const ld_rectf frame_f = calc_preview_target_f(out.extent);
	if (text.len == 0 || frame_f.width <= 0.0f || frame_f.height <= 0.0f)
	{
		return;
	}
	const ld_rect frame_px = dip_to_px_rect(frame_f, p->scale, p->pixels);
	const ld_size frame_ext = {frame_px.right - frame_px.left, frame_px.bottom - frame_px.top};
	const df_movie_kind kind = df_movie_project_kind(project);

	df_movie_preview_text* layer = &state.caption_layer;
	if (!dd_string_eq(df_cs(layer->text), text) || layer->frame.width != frame_ext.width ||
	    layer->frame.height != frame_ext.height || layer->kind != kind)
	{
		df_text_copy(dd_slice_of(layer->text, sizeof layer->text), text);
		layer->frame = frame_ext;
		layer->kind = kind;
		df_movie_text_layer_free(&layer->drawn);
		layer->drawn = df_draw_movie_text(text, DF_MOVIE_TEXT_CAPTION, frame_ext, kind);
		movie_release_texture(&layer->texture);
	}

	if (!layer->drawn.surface)
	{
		return;
	}
	if (layer->texture.generation == 0)
	{
		movie_ensure_texture(&layer->texture, layer->drawn.surface);
		if (layer->texture.generation == 0)
		{
			return;
		}
	}

	const ld_rect dst = {
		frame_px.left + layer->drawn.at.x,
		frame_px.top + layer->drawn.at.y,
		frame_px.left + layer->drawn.at.x + layer->drawn.surface->pixels.width,
		frame_px.top + layer->drawn.at.y + layer->drawn.surface->pixels.height,
	};
	draw_list_image(p->rec, layer->texture, dst, (ld_rect){0, 0, 0, 0}, 0, (float)shown->opacity,
	                DRAW_SAMPLER_BILINEAR);
}

static draw_texture_ref preview_screen_texture(const df_movie_clip* clip, ld_size frame_ext)
{
	if (frame_ext.width <= 0 || frame_ext.height <= 0)
	{
		return (draw_texture_ref){0, 0};
	}
	const uint64_t stamp = ++state.screens_drawn;
	const df_movie_kind kind = df_movie_project_kind(df_app_movie_view_state()->project);
	df_movie_preview_screen* oldest = &state.screens[0];

	for (size_t i = 0; i < 2; ++i)
	{
		df_movie_preview_screen* scr = &state.screens[i];
		if (scr->surface && dd_string_eq(df_cs(scr->text), clip->text) && scr->frame.width == frame_ext.width &&
		    scr->frame.height == frame_ext.height && scr->kind == kind)
		{
			scr->drawn = stamp;
			if (scr->texture.generation == 0)
			{
				movie_ensure_texture(&scr->texture, scr->surface);
			}
			return scr->texture;
		}
		if (scr->drawn < oldest->drawn)
		{
			oldest = scr;
		}
	}

	if (oldest->surface)
	{
		df_image_release(oldest->surface);
		oldest->surface = NULL;
	}
	movie_release_texture(&oldest->texture);
	df_text_copy(dd_slice_of(oldest->text, sizeof oldest->text), clip->text);
	oldest->frame = frame_ext;
	oldest->kind = kind;
	oldest->drawn = stamp;
	oldest->surface = df_draw_movie_screen(clip->text, frame_ext, kind);
	if (!oldest->surface)
	{
		return (draw_texture_ref){0, 0};
	}
	movie_ensure_texture(&oldest->texture, oldest->surface);
	return oldest->texture;
}

static bool draw_preview_backdrop(const ui_paint_event* p, size_t which, const df_image* source, float alpha)
{
	if (which >= 2 || !source)
	{
		return false;
	}
	const df_movie_output out = df_movie_project_output(df_app_movie_view_state()->project);
	const ld_rectf frame_f = calc_preview_target_f(out.extent);
	if (frame_f.width <= 0.0f || frame_f.height <= 0.0f)
	{
		return false;
	}
	df_movie_preview_backdrop* bd = &state.backdrops[which];
	if (bd->source != source || bd->texture.generation == 0)
	{
		if (bd->source)
		{
			df_image_release(bd->source);
		}
		bd->source = df_image_retain(source);
		movie_release_texture(&bd->texture);
		df_image* made = df_make_movie_backdrop(source, out.extent);
		if (made)
		{
			movie_ensure_texture(&bd->texture, made);
			df_image_release(made);
		}
	}
	if (bd->texture.generation == 0)
	{
		return false;
	}
	const ld_rect dst = dip_to_px_rect(frame_f, p->scale, p->pixels);
	draw_list_image(p->rec, bd->texture, dst, (ld_rect){0, 0, 0, 0}, 0, alpha, DRAW_SAMPLER_BILINEAR);
	return true;
}

/* ---- Preview sessions ---------------------------------------------------------------------------------------- */

static void movie_view_close_preview_source(size_t slot)
{
	if (slot >= DF_AV_MAX_FRAME_SESSIONS)
	{
		return;
	}
	df_movie_preview_source* ps = &state.preview_sources[slot];
	if (ps->index < 0 && !ps->session && !ps->opening)
	{
		return;
	}
	df_av_player* player = df_app_player();
	if (player && ps->session)
	{
		df_av_player_close_frames(player, slot, ps->session);
	}
	if (ps->session)
	{
		df_av_session_release(ps->session);
	}
	movie_release_texture(&ps->texture);
	memset(ps, 0, sizeof *ps);
	ps->index = -1;
}

static void movie_view_close_preview_sources(void)
{
	for (size_t i = 0; i < DF_AV_MAX_FRAME_SESSIONS; ++i)
	{
		movie_view_close_preview_source(i);
	}
}

typedef struct df_preview_open_ctx
{
	size_t slot;
	int32_t clip_index;
	dd_string path;
	uint64_t view_gen;
} df_preview_open_ctx;

static void preview_source_opened_cb(void* ctx, df_av_session* ses)
{
	df_preview_open_ctx* c = (df_preview_open_ctx*)ctx;
	if (!c)
	{
		/* The session is the deliverer's to release. */
		return;
	}
	const size_t slot = c->slot;
	const int32_t clip_index = c->clip_index;
	const dd_string path = c->path;
	const uint64_t view_gen = c->view_gen;
	dd_free(df_alloc(), c, sizeof *c);

	if (view_gen != state.block.view.generation || slot >= DF_AV_MAX_FRAME_SESSIONS)
	{
		df_av_player* player = df_app_player();
		if (player && ses)
		{
			df_av_player_close_frames(player, slot, ses);
		}
		return;
	}

	df_movie_preview_source* ps = &state.preview_sources[slot];
	ps->opening = false;
	if (!ses || ps->index != clip_index || !dd_string_eq(ps->path, path))
	{
		df_av_player* player = df_app_player();
		if (player && ses)
		{
			df_av_player_close_frames(player, slot, ses);
		}
		return;
	}
	(void)df_av_session_retain(ses);
	ps->session = ses;
	movie_release_texture(&ps->texture);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

static size_t preview_slot_for(const df_movie_frame_source* source, df_movie_clip_view clips, size_t avoid)
{
	if (source->index < 0 || source->weight <= 0.0 || (size_t)source->index >= clips.len)
	{
		return DF_AV_MAX_FRAME_SESSIONS;
	}
	const df_movie_clip* clip = &clips.p[source->index];
	if (clip->is_photo || clip->is_text || clip->is_audio || clip->is_missing)
	{
		return DF_AV_MAX_FRAME_SESSIONS;
	}
	for (size_t slot = 0; slot < DF_AV_MAX_FRAME_SESSIONS; ++slot)
	{
		if (slot == avoid)
		{
			continue;
		}
		if (state.preview_sources[slot].index == source->index &&
		    dd_string_eq(state.preview_sources[slot].path, clip->path))
		{
			return slot;
		}
	}
	for (size_t slot = 0; slot < DF_AV_MAX_FRAME_SESSIONS; ++slot)
	{
		if (slot == avoid)
		{
			continue;
		}
		if (state.preview_sources[slot].index < 0)
		{
			return slot;
		}
	}
	return avoid == 0 ? 1 : 0;
}

static bool ensure_preview_source(size_t slot, int32_t clip_index, const df_movie_clip* clip, double source_time)
{
	df_av_player* player = df_app_player();
	if (slot >= DF_AV_MAX_FRAME_SESSIONS || !player)
	{
		return false;
	}
	df_movie_preview_source* ps = &state.preview_sources[slot];
	if (ps->index == clip_index && dd_string_eq(ps->path, clip->path))
	{
		return ps->session != NULL;
	}
	movie_view_close_preview_source(slot);

	const df_file_type* ft = df_files_file_type_from_name(clip->path);
	if (!ft)
	{
		return false;
	}

	ps->index = clip_index;
	ps->path = clip->path;
	ps->opening = true;
	ps->has_sought = true;
	ps->sought = source_time;

	df_preview_open_ctx* c = (df_preview_open_ctx*)dd_alloc(df_alloc(), sizeof *c);
	if (!c)
	{
		ps->opening = false;
		ps->index = -1;
		return false;
	}
	c->slot = slot;
	c->clip_index = clip_index;
	c->path = clip->path;
	c->view_gen = state.block.view.generation;

	df_av_player_open_frames(player, slot, clip->path, ft, source_time, preview_source_opened_cb, c);
	return false;
}

static void preopen_preview_source(size_t used_slot)
{
	const df_movie_view_state* mvs = df_app_movie_view_state();
	if (mvs->playing != DF_MOVIE_PLAYING_MOVIE)
	{
		return;
	}
	const df_movie_frame ahead = df_movie_project_frame(mvs->project, mvs->playhead + DF_PREVIEW_PREOPEN_SECONDS);
	const df_movie_frame_source* next = ahead.b.index >= 0 ? &ahead.b : &ahead.a;
	if (next->index < 0)
	{
		return;
	}
	if (used_slot < DF_AV_MAX_FRAME_SESSIONS && next->index == state.preview_sources[used_slot].index)
	{
		return;
	}
	const df_movie_clip_view clips = df_movie_project_clips(mvs->project);
	const size_t slot = preview_slot_for(next, clips, used_slot);
	if (slot >= DF_AV_MAX_FRAME_SESSIONS)
	{
		return;
	}
	const df_movie_clip* clip = &clips.p[next->index];
	if (!ensure_preview_source(slot, next->index, clip, clip->start))
	{
		return;
	}
	df_av_session_update_for_present(state.preview_sources[slot].session, df_av_now(), NULL);
}

static void update_preview_source(size_t slot, int32_t clip_index, const df_movie_clip* clip, double source_time)
{
	if (!ensure_preview_source(slot, clip_index, clip, source_time))
	{
		return;
	}
	df_movie_preview_source* ps = &state.preview_sources[slot];
	df_av_player* player = df_app_player();
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const bool playing = mvs->playing == DF_MOVIE_PLAYING_MOVIE && !state.preview_audio_priming &&
	                     !state.has_preview_override;

	if (playing != df_av_session_is_playing(ps->session))
	{
		if (playing)
		{
			df_av_player_play(player, ps->session);
		}
		else
		{
			df_av_player_pause(player, ps->session);
		}
		ps->has_sought = false;
	}

	const double position = df_av_session_pos(ps->session, df_av_now());
	const double tolerance = playing ? DF_PREVIEW_SEEK_TOLERANCE : df_movie_frame_period(clip) * 0.5;
	if (df_decide_movie_preview_seek(position, source_time, tolerance, &ps->has_sought, &ps->sought))
	{
		df_av_player_seek(player, ps->session, source_time, !playing);
	}
}

static ld_rectf paint_preview_source(const ui_paint_event* p, const df_movie_frame_source* source, size_t cache_slot,
                                     size_t session_slot, draw_texture_ref* tex_ref, const df_image** drawn_ref,
                                     float weight, int32_t max_dim, bool is_short)
{
	const df_movie_project* project = df_app_movie_view_state()->project;
	const df_movie_clip_view clips = df_movie_project_clips(project);
	if (source->index < 0 || weight <= 0.0f || (size_t)source->index >= clips.len)
	{
		return (ld_rectf){0, 0, 0, 0};
	}
	const df_movie_clip* clip = &clips.p[source->index];
	const df_movie_output out = df_movie_project_output(project);
	const ld_rectf movie_frame = calc_preview_target_f(out.extent);
	const ld_rect movie_frame_px = dip_to_px_rect(movie_frame, p->scale, p->pixels);

	if (clip->is_text)
	{
		const ld_size ext = {movie_frame_px.right - movie_frame_px.left, movie_frame_px.bottom - movie_frame_px.top};
		const draw_texture_ref scr_tex = preview_screen_texture(clip, ext);
		if (scr_tex.generation == 0)
		{
			return (ld_rectf){0, 0, 0, 0};
		}
		draw_list_image(p->rec, scr_tex, movie_frame_px, (ld_rect){0, 0, 0, 0}, 0, weight, DRAW_SAMPLER_BILINEAR);
		return movie_frame;
	}

	if (session_slot < DF_AV_MAX_FRAME_SESSIONS)
	{
		update_preview_source(session_slot, source->index, clip, source->source_time);
		df_movie_preview_source* ps = &state.preview_sources[session_slot];
		if (ps->session)
		{
			df_av_session_update_for_present(ps->session, df_av_now(), NULL);
			draw_textures* textures = pf_textures();
			if (textures && df_av_session_update_texture(ps->session, textures, &ps->texture) != DF_RENDER_INVALID &&
			    ps->texture.generation != 0)
			{
				const dd_image_view* iv = draw_textures_info(textures, ps->texture);
				const ld_size extent = clip->extent.width > 0
				                           ? clip->extent
				                           : (iv ? df_upright_movie_extent((ld_size){iv->width, iv->height},
				                                                           iv->orientation)
				                                 : (ld_size){0, 0});
				ld_rectf covered = {0, 0, 0, 0};
				if (is_short && df_movie_needs_backdrop(extent, out.extent))
				{
					const df_image* small = sources_fetch(clip->path, clip->song, false, floor(source->source_time),
					                                      DF_BACKDROP_SOURCE_DIM, false);
					if (draw_preview_backdrop(p, cache_slot, small, weight))
					{
						covered = movie_frame;
					}
				}
				const ld_rectf target = calc_preview_picture_f(extent);
				draw_list_image(p->rec, ps->texture, dip_to_px_rect(target, p->scale, p->pixels), (ld_rect){0, 0, 0, 0},
				                0, weight, DRAW_SAMPLER_BILINEAR);
				return covered.width > 0.0f ? covered : target;
			}
		}
	}

	const df_image* surface = sources_slot_frame(cache_slot, clip->path, clip->song, clip->is_photo,
	                                             source->source_time, max_dim, df_movie_frame_period(clip), is_short);
	if (!surface)
	{
		return (ld_rectf){0, 0, 0, 0};
	}
	if (*drawn_ref != surface)
	{
		if (*drawn_ref)
		{
			df_image_release(*drawn_ref);
		}
		*drawn_ref = df_image_retain(surface);
		movie_ensure_texture(tex_ref, surface);
	}
	if (tex_ref->generation == 0)
	{
		return (ld_rectf){0, 0, 0, 0};
	}

	const ld_size sdim = {surface->pixels.width, surface->pixels.height};
	ld_rectf covered = {0, 0, 0, 0};
	if (is_short && df_movie_needs_backdrop(sdim, out.extent) && draw_preview_backdrop(p, cache_slot, surface, weight))
	{
		covered = movie_frame;
	}
	const ld_rectf target = calc_preview_picture_f(sdim);
	draw_list_image(p->rec, *tex_ref, dip_to_px_rect(target, p->scale, p->pixels), (ld_rect){0, 0, 0, 0}, 0, weight,
	                DRAW_SAMPLER_BILINEAR);
	return covered.width > 0.0f ? covered : target;
}

static void movie_view_paint_canvas(const ui_paint_event* p, const ui_theme* theme)
{
	const float w = (float)(p->pixels.right - p->pixels.left) / p->scale;
	const float h = (float)(p->pixels.bottom - p->pixels.top) / p->scale;
	movie_view_layout_canvas(w, h, p->scale);
	draw_list_fill_rect(p->rec, p->pixels, draw_color_from_color32(theme->panel));

	const draw_font font = movie_ui_font(p, theme, false);
	const draw_font icon_font = movie_icon_font(p, theme, 16.0f);
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_project* project = mvs->project;
	const df_movie_clip_view clips = df_movie_project_clips(project);

	const ld_rect prev_px = dip_to_px_rect(state.preview_bounds, p->scale, p->pixels);
	draw_list_fill_rect(p->rec, prev_px, draw_color_rgba8(0, 0, 0, 255));

	if (df_movie_project_is_empty(project))
	{
		movie_draw_text_px(p, font, DRAW_TEXT_MULTILINE_CENTRE, df_tt(DF_T_MOVIE_EMPTY), prev_px,
		                   draw_color_rgba8(255, 255, 255, 255));
	}
	else
	{
		df_movie_frame frame = df_movie_project_frame(project, mvs->playhead);
		if (state.has_preview_override)
		{
			memset(&frame, 0, sizeof frame);
			frame.a.index = (int32_t)df_movie_project_current(project);
			frame.a.source_time = state.preview_override;
			frame.a.weight = 1.0;
			frame.caption.index = -1;
			frame.b.index = -1;
		}
		else if (state.show_focus_frame)
		{
			const df_movie_clip* clip = df_movie_project_current_clip(project);
			if (clip)
			{
				memset(&frame, 0, sizeof frame);
				frame.a.index = (int32_t)df_movie_project_current(project);
				frame.a.source_time = (clip->is_photo || clip->is_text) ? 0.0 : clip->start;
				frame.a.weight = 1.0;
				frame.b.index = -1;
				frame.caption.index = (!clip->is_text && clip->text.len > 0) ? frame.a.index : -1;
				frame.caption.opacity = 1.0;
			}
		}

		const int32_t max_dim = df_max_i32(prev_px.right - prev_px.left, prev_px.bottom - prev_px.top);
		const bool is_short = df_movie_project_kind(project) == DF_MOVIE_KIND_YOUTUBE_SHORT;
		const size_t session_a = preview_slot_for(&frame.a, clips, DF_AV_MAX_FRAME_SESSIONS);
		const size_t session_b = preview_slot_for(&frame.b, clips, session_a);
		if (session_b >= DF_AV_MAX_FRAME_SESSIONS)
		{
			preopen_preview_source(session_a);
		}

		const bool has_mix = frame.b.index >= 0 && frame.b.weight > 0.0;
		paint_preview_source(p, &frame.a, DF_SLOT_FRAME_A, session_a, &state.texture_a, &state.drawn_a,
		                     has_mix ? 1.0f : (float)frame.a.weight, max_dim, is_short);
		const ld_rectf target_b = paint_preview_source(p, &frame.b, DF_SLOT_FRAME_B, session_b, &state.texture_b,
		                                               &state.drawn_b, (float)frame.b.weight, max_dim, is_short);

		if (has_mix)
		{
			const draw_color att = draw_color_with_alpha(draw_color_rgba8(0, 0, 0, 255), (float)frame.b.weight);
			if (target_b.width <= 0.0f || target_b.height <= 0.0f)
			{
				draw_list_fill_rect(p->rec, prev_px, att);
			}
			else
			{
				const ld_rect tb = dip_to_px_rect(target_b, p->scale, p->pixels);
				draw_list_fill_rect(p->rec, (ld_rect){prev_px.left, prev_px.top, prev_px.right, tb.top}, att);
				draw_list_fill_rect(p->rec, (ld_rect){prev_px.left, tb.bottom, prev_px.right, prev_px.bottom}, att);
				draw_list_fill_rect(p->rec, (ld_rect){prev_px.left, tb.top, tb.left, tb.bottom}, att);
				draw_list_fill_rect(p->rec, (ld_rect){tb.right, tb.top, prev_px.right, tb.bottom}, att);
			}
		}

		draw_preview_caption(p, &frame.caption);

		if (frame.fade_to_black > 0.0)
		{
			draw_list_fill_rect(p->rec, prev_px,
			                    draw_color_with_alpha(draw_color_rgba8(0, 0, 0, 255), (float)frame.fade_to_black));
		}
	}

	const draw_color fg = draw_color_from_color32(theme->text);
	const draw_color step_clr = draw_color_with_alpha(fg, clips.len > 1 ? 1.0f : 0.35f);
	const double total = movie_duration_now();

	movie_draw_icon_px(p, icon_font, DF_ICON_SMALL_LEFT, dip_to_px_rect(state.prev_bounds, p->scale, p->pixels),
	                   step_clr);
	movie_draw_icon_px(p, icon_font, mvs->playing == DF_MOVIE_PLAYING_MOVIE ? DF_ICON_PAUSE : DF_ICON_PLAY,
	                   dip_to_px_rect(state.play_bounds, p->scale, p->pixels), fg);
	movie_draw_icon_px(p, icon_font, DF_ICON_SMALL_RIGHT, dip_to_px_rect(state.next_bounds, p->scale, p->pixels),
	                   step_clr);

	const ld_rect scrub_px = dip_to_px_rect(state.scrubber_bounds, p->scale, p->pixels);
	draw_list_fill_rect(p->rec, scrub_px, draw_color_from_color32(theme->raised));
	if (total > 0.0)
	{
		const float frac = (float)df_clamp_f64(mvs->playhead / total, 0.0, 1.0);
		const int32_t sx = scrub_px.left + (int32_t)lroundf((float)(scrub_px.right - scrub_px.left) * frac);
		draw_list_fill_rect(p->rec, (ld_rect){scrub_px.left, scrub_px.top, sx, scrub_px.bottom},
		                    draw_color_from_color32(theme->selection));
	}

	char cur_buf[32];
	char tot_buf[32];
	const dd_string cur_s = movie_format_clock(mvs->playhead, dd_slice_of(cur_buf, sizeof cur_buf));
	const dd_string tot_s = movie_format_clock(total, dd_slice_of(tot_buf, sizeof tot_buf));
	char clk_buf[72];
	snprintf(clk_buf, sizeof clk_buf, "%.*s / %.*s", (int)cur_s.len, cur_s.p, (int)tot_s.len, tot_s.p);
	const ld_rect clk_px = {scrub_px.right + (int32_t)lroundf(8.0f * p->scale),
	                        dip_to_px_rect(state.transport_bounds, p->scale, p->pixels).top,
	                        dip_to_px_rect(state.transport_bounds, p->scale, p->pixels).right,
	                        dip_to_px_rect(state.transport_bounds, p->scale, p->pixels).bottom};
	movie_draw_text_px(p, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(clk_buf), clk_px, fg);

	const ld_rect spl_px = dip_to_px_rect(state.splitter_bounds, p->scale, p->pixels);
	const int32_t spl_mid = (spl_px.top + spl_px.bottom) / 2;
	const int32_t spl_cx = (spl_px.left + spl_px.right) / 2;
	const bool hot = state.splitter_tracking || state.splitter_hot;
	const int32_t step = df_max_i32(1, (int32_t)lroundf(6.0f * p->scale));
	const int32_t half = df_max_i32(1, (int32_t)((hot ? 4.5f : 3.0f) * p->scale * 0.5f));
	const int32_t gap = (int32_t)lroundf((float)(spl_px.right - spl_px.left) * 0.03f);
	const draw_color line = draw_color_from_color32(theme->divider);
	const draw_color dots = draw_color_from_color32(hot ? theme->scroll_thumb_hover : theme->scroll_thumb);
	if (spl_cx - 2 * step > spl_px.left + gap)
	{
		draw_list_fill_rect(p->rec, (ld_rect){spl_px.left + gap, spl_mid, spl_cx - 2 * step, spl_mid + 1}, line);
		draw_list_fill_rect(p->rec, (ld_rect){spl_cx + 2 * step, spl_mid, spl_px.right - gap, spl_mid + 1}, line);
	}
	for (int32_t i = -1; i <= 1; ++i)
	{
		const int32_t x = spl_cx + i * step;
		draw_list_fill_rounded_rect(p->rec, (ld_rect){x - half, spl_mid - half, x + half + 1, spl_mid + half + 1},
		                            half + 1, dots);
	}

	timeline_paint(p, theme, font, icon_font);
}

/* ---- Preview audio & clip session ---------------------------------------------------------------------------- */

static void movie_view_drop_preview_device(void)
{
	if (state.preview_device.native != 0)
	{
		pf_audio_output_close(&state.preview_device);
	}
	df_audio_buffer_clear(&state.preview_audio_buffer);
	state.preview_audio_priming = false;
}

static void movie_view_stop_preview_audio(void)
{
	state.preview_audio_priming = false;
	if (state.preview_device.native == 0)
	{
		return;
	}
	pf_audio_output_stop(&state.preview_device);
	df_audio_buffer_clear(&state.preview_audio_buffer);
}

static void movie_view_reset_preview_audio(void)
{
	if (state.preview_device.native == 0)
	{
		return;
	}
	state.preview_audio_generation++;
	df_audio_buffer_clear(&state.preview_audio_buffer);
	state.preview_audio_time = df_app_movie_view_state()->playhead;
	pf_audio_output_reset(&state.preview_device);
	state.preview_audio_priming = true;
	state.preview_audio_priming_since = df_now_ms();
}

static void movie_view_start_preview_audio(void)
{
	state.preview_audio_priming = false;
	if (state.preview_device.native == 0)
	{
		if (pf_audio_output_open(df_cs(""), DF_PREVIEW_AUDIO_RING_SECONDS, df_alloc(), &state.preview_device) != DD_OK)
		{
			return;
		}
		const pf_audio_format pf_fmt = pf_audio_output_format(&state.preview_device);
		df_audio_info fmt = df_av_audio_info(pf_fmt);
		if (fmt.sample_rate == 0 || df_audio_info_channel_count(&fmt) == 0 ||
		    df_audio_info_bytes_per_sample(&fmt) == 0 || fmt.sample_fmt == DF_AUDIO_SAMPLE_NONE)
		{
			df_audio_info_free(&fmt);
			pf_audio_output_close(&state.preview_device);
			return;
		}
		df_audio_buffer_init(&state.preview_audio_buffer, &fmt);
		const int32_t rate = (int32_t)fmt.sample_rate;
		df_audio_info_free(&fmt);
		if (rate != state.preview_audio_rate)
		{
			for (size_t i = 0; i < DF_PREVIEW_AUDIO_WINDOWS; ++i)
			{
				if (state.preview_audio[i].pcm)
				{
					df_bytes_release(state.preview_audio[i].pcm);
				}
				memset(&state.preview_audio[i], 0, sizeof state.preview_audio[i]);
			}
			state.preview_audio_rate = rate;
		}
	}
	movie_view_reset_preview_audio();
}

static void judge_opening_sound(dd_string path, int32_t song, double start, dd_view_i16 pcm)
{
	df_movie_project* project = df_app_movie_view_state()->project;
	const df_movie_clip_view clips = df_movie_project_clips(project);
	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* clip = &clips.p[i];
		if (clip->sound_checked_at == clip->start)
		{
			continue;
		}
		const df_movie_sound sound = df_movie_clip_sound(clip);
		if (df_movie_sound_is_empty(&sound) || !dd_string_eq(sound.path, path) || sound.song != song ||
		    sound.start != start)
		{
			continue;
		}
		df_movie_clip measured = *clip;
		measured.sound_checked_at = clip->start;
		measured.sound_is_quiet = df_movie_opening_is_quiet(pcm, state.preview_audio_rate);
		df_movie_project_replace_quietly(project, i, &measured);
	}
}

typedef struct df_preview_pcm_payload
{
	dd_string path;
	int32_t song;
	double start;
	double end;
	int32_t sample_rate;
	uint64_t source_generation;
	uint64_t view_gen;
	const df_bytes* pcm; /* retained */
} df_preview_pcm_payload;

static void df_preview_pcm_payload_release(void* block)
{
	df_preview_pcm_payload* p = (df_preview_pcm_payload*)block;
	if (p->pcm)
	{
		df_bytes_release(p->pcm);
	}
	dd_free(df_alloc(), p, sizeof *p);
}

static void preview_pcm_loaded_ui(void* block)
{
	df_preview_pcm_payload* p = (df_preview_pcm_payload*)block;

	if (p->view_gen == state.block.view.generation &&
	    df_should_accept_movie_preview_pcm_loaded(state.preview_audio_source_generation, p->source_generation))
	{
		for (size_t i = 0; i < DF_PREVIEW_AUDIO_WINDOWS; ++i)
		{
			df_movie_preview_audio* e = &state.preview_audio[i];
			if (e->loading && !e->pcm && dd_string_eq(e->path, p->path) && e->song == p->song && e->start == p->start &&
			    e->end == p->end && e->sample_rate == p->sample_rate && e->source_generation == p->source_generation)
			{
				e->loading = false;
				e->pcm = p->pcm;
				p->pcm = NULL; /* moved out: the release skips it */
				const dd_view_u8 bytes = e->pcm ? df_bytes_view(e->pcm) : (dd_view_u8){NULL, 0};
				const dd_view_i16 samples = {(const int16_t*)bytes.p, bytes.len / sizeof(int16_t)};
				judge_opening_sound(e->path, e->song, e->start, samples);
				break;
			}
		}
	}

	df_preview_pcm_payload_release(p);
}

static void preview_pcm_worker(void* block)
{
	df_preview_pcm_payload* p = (df_preview_pcm_payload*)block;

	df_array pcm;
	df_array_init(&pcm, sizeof(int16_t));
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (decoder)
	{
		if (df_open_movie_audio(decoder, p->path, DF_MEDIA_INTENT_PLAYBACK, p->song))
		{
			df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
			df_av_format_decoder_extract_audio_pcm_range(decoder, p->sample_rate, p->start, p->end - p->start, NULL, 0,
			                                             &pcm);
		}
		df_av_format_decoder_destroy(decoder);
	}
	p->pcm = df_bytes_make(df_array_bytes(&pcm));
	df_array_free(&pcm);

	/* Refused, the audio is released: the UI cannot take it. */
	(void)df_ui_post_owned(preview_pcm_loaded_ui, p, df_preview_pcm_payload_release);
}

static bool preview_pcm_lookup(const df_movie_sound* sound, double sound_time, double* window_start,
                               dd_view_i16* out_samples, bool* out_empty_window)
{
	*out_samples = (dd_view_i16){NULL, 0};
	*out_empty_window = false;
	if (state.preview_audio_rate <= 0)
	{
		return false;
	}

	const double offset = sound_time > sound->start ? sound_time - sound->start : 0.0;
	const double start = sound->start +
	                     floor(offset / DF_PREVIEW_AUDIO_WINDOW_SECONDS) * DF_PREVIEW_AUDIO_WINDOW_SECONDS;
	const double raw_end = start + DF_PREVIEW_AUDIO_WINDOW_SECONDS + DF_PREVIEW_AUDIO_WINDOW_OVERLAP;
	const double end = raw_end < sound->end ? raw_end : sound->end;
	*window_start = start;

	if (end <= start)
	{
		*out_empty_window = true;
		return true;
	}

	const uint64_t stamp = ++state.preview_audio_wanted;
	df_movie_preview_audio* oldest = &state.preview_audio[0];
	for (size_t i = 0; i < DF_PREVIEW_AUDIO_WINDOWS; ++i)
	{
		df_movie_preview_audio* e = &state.preview_audio[i];
		if (dd_string_eq(e->path, sound->path) && e->song == sound->song && e->start == start && e->end == end &&
		    e->sample_rate == state.preview_audio_rate)
		{
			e->wanted = stamp;
			if (e->pcm)
			{
				const dd_view_u8 bytes = df_bytes_view(e->pcm);
				*out_samples = (dd_view_i16){(const int16_t*)bytes.p, bytes.len / sizeof(int16_t)};
				if (start == sound->start)
				{
					judge_opening_sound(sound->path, sound->song, sound->start, *out_samples);
				}
				return true;
			}
			return false;
		}
		if (e->wanted < oldest->wanted)
		{
			oldest = e;
		}
	}

	if (oldest->pcm)
	{
		df_bytes_release(oldest->pcm);
	}
	memset(oldest, 0, sizeof *oldest);
	oldest->path = sound->path;
	oldest->song = sound->song;
	oldest->start = start;
	oldest->end = end;
	oldest->sample_rate = state.preview_audio_rate;
	oldest->wanted = stamp;
	oldest->source_generation = state.preview_audio_source_generation;
	oldest->loading = true;

	df_preview_pcm_payload* p = (df_preview_pcm_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (p == NULL)
	{
		/* Never started, the window is emptied: kept, it would match every later ask and never load. */
		memset(oldest, 0, sizeof *oldest);
		return false;
	}
	p->path = sound->path;
	p->song = sound->song;
	p->start = start;
	p->end = end;
	p->sample_rate = state.preview_audio_rate;
	p->source_generation = state.preview_audio_source_generation;
	p->view_gen = state.block.view.generation;
	p->pcm = NULL;
	if (df_async_post_owned(DF_QUEUE_LOAD, preview_pcm_worker, p, df_preview_pcm_payload_release) != DD_OK)
	{
		memset(oldest, 0, sizeof *oldest);
	}
	return false;
}

static void prefetch_preview_audio(void)
{
	const df_movie_project* project = df_app_movie_view_state()->project;
	const df_movie_clip_view clips = df_movie_project_clips(project);
	const double total = movie_duration_now();
	const double reaches[2] = {DF_PREVIEW_AUDIO_PREFETCH_NEAR, DF_PREVIEW_AUDIO_PREFETCH_FAR};
	for (size_t r = 0; r < 2; ++r)
	{
		const double ahead = state.preview_audio_time + reaches[r];
		if (ahead >= total)
		{
			break;
		}
		const df_movie_frame frame = df_movie_project_frame(project, ahead);
		const df_movie_frame_source* srcs[2] = {&frame.a, &frame.b};
		for (size_t s = 0; s < 2; ++s)
		{
			if (srcs[s]->index < 0 || (size_t)srcs[s]->index >= clips.len)
			{
				continue;
			}
			const df_movie_clip* clip = &clips.p[srcs[s]->index];
			const df_movie_sound sound = df_movie_clip_sound(clip);
			if (clip->is_missing || df_movie_sound_is_empty(&sound))
			{
				continue;
			}
			double ws = 0.0;
			dd_view_i16 samples = {NULL, 0};
			bool empty_w = false;
			preview_pcm_lookup(&sound, srcs[s]->sound_time, &ws, &samples, &empty_w);
		}
	}
}

static void movie_view_pump_preview_audio(void)
{
	if (state.preview_device.native == 0 || state.preview_audio_rate <= 0)
	{
		return;
	}
	if (pf_audio_output_lost(&state.preview_device))
	{
		movie_view_drop_preview_device();
		return;
	}

	const pf_audio_format pf_fmt = pf_audio_output_format(&state.preview_device);
	df_audio_info fmt = df_av_audio_info(pf_fmt);
	const uint32_t channels = df_audio_info_channel_count(&fmt);
	const uint32_t sample_bytes = df_audio_info_bytes_per_sample(&fmt);
	if (channels == 0 || sample_bytes == 0)
	{
		df_audio_info_free(&fmt);
		movie_view_drop_preview_device();
		return;
	}

	df_movie_view_state* mvs = df_app_movie_view_state();
	if (!state.preview_audio_priming && (state.preview_audio_time < mvs->playhead ||
	                                     state.preview_audio_time > mvs->playhead + DF_PREVIEW_AUDIO_LEAD * 2.0 ||
	                                     df_audio_buffer_seconds(&state.preview_audio_buffer) > DF_PREVIEW_AUDIO_LEAD))
	{
		movie_view_reset_preview_audio();
	}

	const double waited = (double)(df_now_ms() - state.preview_audio_priming_since) / 1000.0;
	const bool may_wait = state.preview_audio_priming && waited < DF_PREVIEW_AUDIO_MAX_PRIMING;
	const double total = movie_duration_now();
	const double raw_target = mvs->playhead + DF_PREVIEW_AUDIO_LEAD;
	const double target = raw_target < total ? raw_target : total;

	const df_movie_clip_view clips = df_movie_project_clips(mvs->project);
	df_array mixed_arr;
	df_array chunk_arr;
	df_array_init(&mixed_arr, sizeof(int32_t));
	df_array_init(&chunk_arr, sizeof(uint8_t));

	while (state.preview_audio_time < target)
	{
		const double rem = target - state.preview_audio_time;
		const double seconds = rem < DF_PREVIEW_AUDIO_CHUNK ? rem : DF_PREVIEW_AUDIO_CHUNK;
		const size_t frames = (size_t)llround(seconds * (double)state.preview_audio_rate);
		if (frames == 0)
		{
			break;
		}

		df_array_clear(&mixed_arr);
		if (df_array_reserve(&mixed_arr, frames * 2) != DD_OK)
		{
			break;
		}
		mixed_arr.count = frames * 2;
		int32_t* mixed = (int32_t*)mixed_arr.p;
		memset(mixed, 0, mixed_arr.count * sizeof(int32_t));

		const df_movie_frame frame = df_movie_project_frame(mvs->project, state.preview_audio_time);
		const df_movie_frame next = df_movie_project_frame(mvs->project,
		                                                   state.preview_audio_time +
		                                                       (double)frames / (double)state.preview_audio_rate);
		bool unread = false;

		const df_movie_frame_source* srcs[2] = {&frame.a, &frame.b};
		for (size_t s = 0; s < 2; ++s)
		{
			const df_movie_frame_source* src = srcs[s];
			const double from = src->sound * (1.0 - frame.fade_to_black);
			const double to = df_movie_sound_level(&next, src->index);
			if (src->index < 0 || (from <= 0.0 && to <= 0.0) || (size_t)src->index >= clips.len)
			{
				continue;
			}
			const df_movie_clip* clip = &clips.p[src->index];
			const df_movie_sound sound = df_movie_clip_sound(clip);
			if (clip->is_missing || df_movie_sound_is_empty(&sound))
			{
				continue;
			}
			double ws = 0.0;
			dd_view_i16 pcm = {NULL, 0};
			bool empty_w = false;
			if (!preview_pcm_lookup(&sound, src->sound_time, &ws, &pcm, &empty_w))
			{
				unread = true;
				continue;
			}
			const int64_t first = llround((src->sound_time - ws) * (double)state.preview_audio_rate) * 2;
			for (size_t i = 0; i < mixed_arr.count; ++i)
			{
				const int64_t at = first + (int64_t)i;
				if (at < 0 || (size_t)at >= pcm.len)
				{
					continue;
				}
				const double weight = from + (to - from) * (double)(i / 2) / (double)frames;
				mixed[i] += (int32_t)llround((double)pcm.p[at] * weight);
			}
		}

		if (unread && may_wait)
		{
			break;
		}

		const size_t chunk_bytes = frames * channels * sample_bytes;
		df_array_clear(&chunk_arr);
		if (df_array_reserve(&chunk_arr, chunk_bytes) != DD_OK)
		{
			break;
		}
		chunk_arr.count = chunk_bytes;
		memset(chunk_arr.p, 0, chunk_bytes);
		movie_write_device_samples(chunk_arr.p, mixed, mixed_arr.count, channels, pf_fmt.sample_format);
		df_audio_buffer_append(&state.preview_audio_buffer, (dd_view_u8){chunk_arr.p, chunk_arr.count},
		                       state.preview_audio_time, state.preview_audio_generation);
		state.preview_audio_time += (double)frames / (double)state.preview_audio_rate;
	}

	df_array_free(&mixed_arr);
	df_array_free(&chunk_arr);

	prefetch_preview_audio();

	const float vol = (float)df_clamp_i32(df_setting()->media_volume, 0, 1000) / 1000.0f;
	pf_audio_output_set_volume(&state.preview_device, vol);

	if (!df_audio_buffer_is_empty(&state.preview_audio_buffer))
	{
		df_audio_buffer_write_to(&state.preview_audio_buffer, &state.preview_device);
	}

	if (state.preview_audio_priming && (state.preview_audio_time >= target - 0.001 || !may_wait))
	{
		state.preview_audio_priming = false;
		pf_audio_output_start(&state.preview_device);
	}
}

static void movie_view_close_clip_session(void)
{
	state.clip_session_path = (dd_string){0};
	movie_release_texture(&state.clip_texture);
	if (state.clip_session)
	{
		df_av_player* player = df_app_player();
		if (player)
		{
			df_av_player_close(player, state.clip_session, NULL, NULL);
		}
		df_av_session_release(state.clip_session);
		state.clip_session = NULL;
	}
}

typedef struct df_clip_open_ctx
{
	dd_string path;
	uint64_t request;
	uint64_t view_gen;
} df_clip_open_ctx;

static void clip_session_opened_cb(void* ctx, df_av_session* ses)
{
	df_clip_open_ctx* c = (df_clip_open_ctx*)ctx;
	if (!c)
	{
		return;
	}
	const dd_string path = c->path;
	const uint64_t request = c->request;
	const uint64_t view_gen = c->view_gen;
	dd_free(df_alloc(), c, sizeof *c);

	df_av_player* player = df_app_player();
	if (view_gen != state.block.view.generation)
	{
		if (player && ses)
		{
			df_av_player_close(player, ses, NULL, NULL);
		}
		return;
	}

	df_movie_view_state* mvs = df_app_movie_view_state();
	const bool still_wanted = mvs->playing == DF_MOVIE_PLAYING_CLIP && dd_string_eq(state.clip_session_path, path);

	switch (df_decide_movie_clip_session(ses != NULL, request == state.clip_session_request, still_wanted))
	{
	case DF_MOVIE_CLIP_SESSION_ADOPT:
		(void)df_av_session_retain(ses);
		state.clip_session = ses;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_ANIMATIONS);
		movie_view_invalidate_controls();
		break;
	case DF_MOVIE_CLIP_SESSION_CLOSE:
		if (player && ses)
		{
			df_av_player_close(player, ses, NULL, NULL);
		}
		break;
	case DF_MOVIE_CLIP_SESSION_STOP_PLAYING:
		mvs->playing = DF_MOVIE_PLAYING_NOTHING;
		state.clip_session_path = (dd_string){0};
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE);
		movie_view_invalidate_controls();
		break;
	case DF_MOVIE_CLIP_SESSION_IGNORE: break;
	}
}

static void sid_finish_length_release(void* block)
{
	df_av_sid_render_release((df_av_sid_render*)block);
}

static void sid_finish_length_worker(void* block)
{
	df_av_sid_render* r = (df_av_sid_render*)block;
	df_finish_sid_length(r, NULL, 0);
	sid_finish_length_release(r);
}

static void open_clip_session(const df_movie_clip* clip, double at)
{
	movie_view_close_clip_session();
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_av_player* player = df_app_player();
	const df_file_type* ft = df_files_file_type_from_name(clip->path);

	if (!player || !ft)
	{
		mvs->playing = DF_MOVIE_PLAYING_NOTHING;
		return;
	}

	state.clip_session_path = clip->path;
	df_rendered_audio_stream* stream = NULL;

	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_SID_TUNE))
	{
		const double dur = clip->source_duration > 0.0 ? clip->source_duration : (double)C64_SID_TUNE_SECONDS;
		df_av_sid_render* render = df_own_sid_render(clip->path, clip->song, dur);
		if (!render)
		{
			df_log(df_cs("open_clip_session"), df_cs("Could not create the SID render"));
			mvs->playing = DF_MOVIE_PLAYING_NOTHING;
			return;
		}
		stream = df_open_sid_audio_stream(render);
		df_av_sid_render_retain(render);
		/* Refused, the retained render is released: its length is not finished. */
		(void)df_async_post_owned(DF_QUEUE_WORK, sid_finish_length_worker, render, sid_finish_length_release);
	}

	const uint64_t req = ++state.clip_session_request;
	df_clip_open_ctx* c = (df_clip_open_ctx*)dd_alloc(df_alloc(), sizeof *c);
	if (!c)
	{
		if (stream)
		{
			df_rendered_audio_stream_destroy(stream);
		}
		mvs->playing = DF_MOVIE_PLAYING_NOTHING;
		return;
	}
	c->path = clip->path;
	c->request = req;
	c->view_gen = state.block.view.generation;

	df_av_player_open_detached(player, clip->path, ft, at, true, clip_session_opened_cb, c, NULL, stream);
}

bool df_should_retire_movie_clip_session_for_stop(df_movie_playing playing)
{
	return playing != DF_MOVIE_PLAYING_NOTHING;
}

bool df_should_retire_movie_clip_session_for_document_focus_change(bool may_change_focus)
{
	return may_change_focus;
}

bool df_should_rewind_movie_clip_after_document_focus_change(bool may_change_focus)
{
	return may_change_focus;
}

double df_rewound_movie_clip_playhead(const df_movie_clip* clip)
{
	return clip ? clip->start : 0.0;
}

df_movie_probe_retry_decision df_decide_movie_changed_probe_retries(df_movie_probe_result_view results,
                                                                    df_hash* retries, int32_t max_retries)
{
	df_movie_probe_retry_decision d;
	df_array_init(&d.retry_paths, sizeof(dd_string));
	df_array_init(&d.missing_paths, sizeof(dd_string));

	for (size_t i = 0; i < results.len; ++i)
	{
		const df_movie_probe_result* r = &results.p[i];
		if (!r->changed_during_probe || movie_path_list_contains(&d.retry_paths, r->path) ||
		    movie_path_list_contains(&d.missing_paths, r->path))
		{
			continue;
		}
		uint64_t count = 0;
		const uint64_t key = df_hash_string_nocase(r->path);
		if (retries)
		{
			df_hash_get(retries, key, &count);
			++count;
			(void)df_hash_put(retries, key, count);
		}
		else
		{
			count = (uint64_t)max_retries + 1;
		}
		df_array* target_arr = df_decide_movie_changed_probe_action((int32_t)count, max_retries) == DF_MOVIE_PROBE_RETRY
		                           ? &d.retry_paths
		                           : &d.missing_paths;
		dd_string* ps = (dd_string*)df_array_push(target_arr);
		if (ps)
		{
			*ps = r->path;
		}
	}

	return d;
}

void df_movie_probe_retry_decision_free(df_movie_probe_retry_decision* d)
{
	if (!d)
	{
		return;
	}
	df_array_free(&d->retry_paths);
	df_array_free(&d->missing_paths);
}

bool df_should_erase_movie_probe_retry_after_missing(bool marked_missing)
{
	return marked_missing;
}

bool df_should_clear_movie_probe_retries_after_document_replace(bool replaced)
{
	return replaced;
}

df_quadd df_upright_movie_destination(ld_rect target, dd_orientation orientation)
{
	const df_quadd q = {{{(double)target.left, (double)target.top},
	                     {(double)target.right, (double)target.top},
	                     {(double)target.right, (double)target.bottom},
	                     {(double)target.left, (double)target.bottom}}};
	if (orientation == DD_ORIENTATION_NONE)
	{
		return q;
	}
	return df_quadd_transform(q, draw_orientation_transform(orientation));
}

bool df_should_retire_movie_sources_after_project_change(bool succeeded)
{
	return succeeded;
}

bool df_should_clear_movie_preview_audio_after_source_retire(bool retired)
{
	return retired;
}

uint64_t df_next_movie_preview_audio_source_generation(uint64_t current)
{
	return current + 1;
}

bool df_should_accept_movie_preview_pcm_loaded(uint64_t current_generation, uint64_t result_generation)
{
	return current_generation == result_generation;
}

static void movie_view_retire_source_state(void)
{
	movie_view_close_clip_session();
	movie_view_close_preview_sources();
	movie_view_stop_preview_audio();
	state.preview_audio_source_generation = df_next_movie_preview_audio_source_generation(
		state.preview_audio_source_generation);
	if (df_should_clear_movie_preview_audio_after_source_retire(true))
	{
		for (size_t i = 0; i < DF_PREVIEW_AUDIO_WINDOWS; ++i)
		{
			if (state.preview_audio[i].pcm)
			{
				df_bytes_release(state.preview_audio[i].pcm);
			}
			memset(&state.preview_audio[i], 0, sizeof state.preview_audio[i]);
		}
	}
	movie_view_sources_clear();
	movie_release_texture(&state.texture_a);
	movie_release_texture(&state.texture_b);
	if (state.drawn_a)
	{
		df_image_release(state.drawn_a);
		state.drawn_a = NULL;
	}
	if (state.drawn_b)
	{
		df_image_release(state.drawn_b);
		state.drawn_b = NULL;
	}
}

/* ---- Playback, seeking, and selection ------------------------------------------------------------------------ */

static void movie_view_invalidate_canvas(void)
{
	if (ui_view_shown(&state.block.view))
	{
		ui_update(&state.block.view, ID_MOVIE_CANVAS);
	}
}

static void movie_view_invalidate_controls(void)
{
	if (ui_view_shown(&state.block.view))
	{
		ui_update(&state.block.view, ID_TRIM_CANVAS);
		ui_update(&state.block.view, ID_SONG_CANVAS);
	}
}

static void movie_view_rewind_clip_player(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	if (mvs->playing == DF_MOVIE_PLAYING_CLIP)
	{
		mvs->playing = DF_MOVIE_PLAYING_NOTHING;
	}
	movie_view_close_clip_session();
	mvs->clip_playhead = df_rewound_movie_clip_playhead(clip);
}

static void movie_view_stop_playback(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (!df_should_retire_movie_clip_session_for_stop(mvs->playing))
	{
		return;
	}
	mvs->playing = DF_MOVIE_PLAYING_NOTHING;
	movie_view_close_clip_session();
	movie_view_stop_preview_audio();
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE);
}

static void movie_view_seek(double time)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	mvs->playhead = df_clamp_f64(time, 0.0, movie_duration_now());
	state.show_focus_frame = false;
	movie_view_reset_preview_audio();
	if (mvs->playing == DF_MOVIE_PLAYING_CLIP)
	{
		mvs->playing = DF_MOVIE_PLAYING_NOTHING;
		movie_view_close_clip_session();
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

static void movie_view_show_focused_clip(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (df_movie_project_is_empty(mvs->project))
	{
		return;
	}
	df_movie_timing timing;
	df_movie_timing_init(&timing);
	if (df_movie_project_timing(mvs->project, &timing) == DD_OK)
	{
		const size_t idx = df_movie_project_current(mvs->project);
		if (idx < timing.starts.count)
		{
			state.has_preview_override = false;
			state.show_focus_frame = true;
			mvs->playhead = ((const double*)timing.starts.p)[idx];
		}
	}
	df_movie_timing_free(&timing);
}

static void movie_view_select_clip(size_t index, bool extend, bool toggle)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_movie_project_select(mvs->project, index, extend, toggle);
	timeline_reveal(df_movie_project_current(mvs->project));
	movie_view_rewind_clip_player();
	movie_view_show_focused_clip();
	movie_view_read_document();
	movie_view_changed(false);
}

static void movie_view_set_focus(size_t index)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_movie_project_focus(mvs->project, index);
	timeline_reveal(index);
	movie_view_rewind_clip_player();
	movie_view_show_focused_clip();
	movie_view_read_document();
	movie_view_changed(false);
}

static void movie_view_step_clip(bool forward)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (df_movie_project_is_empty(mvs->project))
	{
		return;
	}
	df_movie_timing timing;
	df_movie_timing_init(&timing);
	if (df_movie_project_timing(mvs->project, &timing) == DD_OK)
	{
		const bool playing = mvs->playing == DF_MOVIE_PLAYING_MOVIE;
		const dd_view_f64 starts = {(const double*)timing.starts.p, timing.starts.count};
		const size_t next = df_movie_step_target(starts, df_movie_project_current(mvs->project), playing, mvs->playhead,
		                                         forward);
		movie_view_select_clip(next, false, false);
		if (playing && next < starts.len)
		{
			movie_view_seek(starts.p[next]);
		}
	}
	df_movie_timing_free(&timing);
}

static void movie_view_toggle_play_internal(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (df_movie_project_is_empty(mvs->project))
	{
		return;
	}
	const bool was_playing_movie = mvs->playing == DF_MOVIE_PLAYING_MOVIE;
	mvs->playing = was_playing_movie ? DF_MOVIE_PLAYING_NOTHING : DF_MOVIE_PLAYING_MOVIE;
	state.last_tick = df_av_now();
	state.painted_frame = -1;
	state.show_focus_frame = false;
	movie_view_close_clip_session();

	if (!was_playing_movie && mvs->playhead >= movie_duration_now())
	{
		mvs->playhead = 0.0;
	}
	if (was_playing_movie)
	{
		movie_view_stop_preview_audio();
	}
	else
	{
		movie_view_start_preview_audio();
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_ANIMATIONS);
}

static void movie_view_toggle_play_clip(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	if (!clip || clip->is_photo || clip->is_text || clip->is_missing || df_movie_clip_duration(clip) <= 0.0)
	{
		return;
	}
	if (mvs->playing == DF_MOVIE_PLAYING_CLIP)
	{
		mvs->playing = DF_MOVIE_PLAYING_NOTHING;
		movie_view_close_clip_session();
	}
	else
	{
		state.has_preview_override = false;
		movie_view_stop_preview_audio();
		mvs->playing = DF_MOVIE_PLAYING_CLIP;
		if (mvs->clip_playhead < clip->start || mvs->clip_playhead >= clip->end - 0.05)
		{
			mvs->clip_playhead = clip->start;
		}
		open_clip_session(clip, mvs->clip_playhead);
	}
	state.last_tick = df_av_now();
	state.painted_frame = -1;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_ANIMATIONS);
}

static bool movie_view_tick(void)
{
	if (timeline_is_dragging())
	{
		timeline_edge_scroll();
	}

	df_movie_view_state* mvs = df_app_movie_view_state();
	if (mvs->playing == DF_MOVIE_PLAYING_NOTHING)
	{
		return false;
	}

	const double now = df_av_now();
	const double elapsed = state.last_tick == 0.0 ? 0.0 : (now > state.last_tick ? now - state.last_tick : 0.0);
	state.last_tick = now;

	const int32_t frame_rate = df_movie_project_output(mvs->project).frame_rate;
	bool repaint = false;

	if (mvs->playing == DF_MOVIE_PLAYING_MOVIE)
	{
		const double total = movie_duration_now();
		if (!state.preview_audio_priming)
		{
			mvs->playhead += elapsed;
		}
		if (mvs->playhead >= total)
		{
			mvs->playhead = total;
			mvs->playing = DF_MOVIE_PLAYING_NOTHING;
			movie_view_stop_preview_audio();
			repaint = true;
		}
		else
		{
			movie_view_pump_preview_audio();
		}

		const int64_t frame = df_movie_frame_at(mvs->playhead, frame_rate);
		if (frame != state.painted_frame)
		{
			repaint = true;
		}
		state.painted_frame = frame;
	}
	else
	{
		const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
		if (!clip || clip->is_photo || clip->is_text || clip->is_missing)
		{
			mvs->playing = DF_MOVIE_PLAYING_NOTHING;
			movie_view_close_clip_session();
			repaint = true;
		}
		else if (state.clip_session)
		{
			const double media_now = df_av_now();
			if (df_av_session_update_for_present(state.clip_session, media_now, NULL))
			{
				repaint = true;
			}
			mvs->clip_playhead = df_clamp_f64(df_av_session_pos(state.clip_session, media_now), clip->start, clip->end);
			if (mvs->clip_playhead >= clip->end - 0.001 || df_av_session_has_ended(state.clip_session, media_now))
			{
				mvs->clip_playhead = clip->end;
				mvs->playing = DF_MOVIE_PLAYING_NOTHING;
				movie_view_close_clip_session();
				repaint = true;
			}
		}

		const int64_t frame = df_movie_frame_at(mvs->clip_playhead, frame_rate);
		if (frame != state.painted_frame)
		{
			repaint = true;
		}
		state.painted_frame = frame;
		if (repaint)
		{
			movie_view_invalidate_controls();
		}
	}

	if (repaint)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
	}
	return repaint;
}

/* ---- Panel document binding & updates ------------------------------------------------------------------------ */

static void movie_view_update_controls(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_project* project = mvs->project;
	const df_movie_clip* clip = df_movie_project_current_clip(project);
	const df_movie_clip_view clips = df_movie_project_clips(project);
	const df_movie_output output = df_movie_project_output(project);
	const df_movie_kind kind = df_movie_project_kind(project);
	const bool is_short = kind == DF_MOVIE_KIND_YOUTUBE_SHORT;

	df_movie_timing timing;
	df_movie_timing_init(&timing);
	df_movie_project_timing(project, &timing);

	char dur_buf[32];
	const dd_string dur_str = movie_format_clock(timing.duration, dd_slice_of(dur_buf, sizeof dur_buf));
	const df_fmt_arg out_args[4] = {
		df_arg_int(output.extent.width),
		df_arg_int(output.extent.height),
		df_arg_int(output.frame_rate),
		df_arg_text(dur_str),
	};
	df_format(df_tt(DF_T_MOVIE_OUTPUT_FMT), (df_fmt_args){out_args, 4},
	          dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf));

	if (is_short && timing.cut)
	{
		char whole_buf[32];
		const dd_string whole_str = movie_format_clock(timing.whole, dd_slice_of(whole_buf, sizeof whole_buf));
		char cut_buf[256];
		df_text_append(dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf), df_cs("\n"));
		df_text_append(dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf),
		               df_format1(df_tt(DF_T_MOVIE_SHORT_CUT_FMT), whole_str, dd_slice_of(cut_buf, sizeof cut_buf)));
	}
	else if (df_movie_loops_seamlessly(clips, kind))
	{
		df_text_append(dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf), df_cs("\n"));
		df_text_append(dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf),
		               df_tt(DF_T_MOVIE_SHORT_LOOPS));
	}

	if (timing.duration > 0.0)
	{
		const uint64_t est_bytes = (uint64_t)(((double)(output.video_bitrate + output.audio_bitrate) / 8.0) *
		                                      timing.duration);
		char sz_buf[64];
		const df_fmt_arg sz_arg = df_arg_size(est_bytes);
		df_text_append(dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf), df_cs("\n~ "));
		df_text_append(dd_slice_of(state.block.output_text_buf, sizeof state.block.output_text_buf),
		               df_format(df_cs("{}"), (df_fmt_args){&sz_arg, 1}, dd_slice_of(sz_buf, sizeof sz_buf)));
	}

	df_text_copy(dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf),
	             clips.len == 0 ? df_tt(DF_T_MOVIE_INFO) : df_string_empty());
	if (mvs->load_problems > 0)
	{
		char sk_buf[256];
		if (state.block.info_text_buf[0])
		{
			df_text_append(dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf), df_cs("\n\n"));
		}
		df_text_append(dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf),
		               df_format_plural(DF_P_MOVIE_SKIPPED_LINES_FMT, mvs->load_problems, 0,
		                                dd_slice_of(sk_buf, sizeof sk_buf)));
	}

	int64_t missing = 0;
	int64_t non_text = 0;
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (df_movie_clip_is_lost(&clips.p[i]) || df_movie_clip_is_sound_file_lost(&clips.p[i]))
		{
			missing++;
		}
		if (!clips.p[i].is_text)
		{
			non_text++;
		}
	}
	if (missing > 0)
	{
		char ms_buf[256];
		if (state.block.info_text_buf[0])
		{
			df_text_append(dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf), df_cs("\n\n"));
		}
		df_text_append(dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf),
		               df_format_plural(DF_P_MOVIE_MISSING_FMT, missing, 0, dd_slice_of(ms_buf, sizeof ms_buf)));
	}

	const bool has_clip = clip != NULL;
	const bool is_text = has_clip && clip->is_text;
	const bool is_photo = has_clip && clip->is_photo;
	const bool is_video = has_clip && !clip->is_text && !clip->is_photo && !clip->is_audio;

	state.shown_text_item = is_text;
	state.shown_songs = has_clip ? clip->songs : 0;

	df_text_copy(dd_slice_of(state.block.clip_title_buf, sizeof state.block.clip_title_buf),
	             df_tt(is_text ? DF_T_MOVIE_SCREEN_TITLE : DF_T_MOVIE_CLIP_TITLE));
	df_text_copy(dd_slice_of(state.block.text_label_buf, sizeof state.block.text_label_buf),
	             df_tt(is_text ? DF_T_MOVIE_SCREEN_TEXT : DF_T_MOVIE_CAPTION_TITLE));

	if (has_clip)
	{
		const size_t cur_idx = df_movie_project_current(project);
		const int32_t index_1 = (int32_t)cur_idx + 1;
		const int32_t count = (int32_t)clips.len;
		char st_buf[32];
		const double st_sec = cur_idx < timing.starts.count ? ((const double*)timing.starts.p)[cur_idx] : 0.0;
		const dd_string starts = movie_format_clock(st_sec, dd_slice_of(st_buf, sizeof st_buf));

		if (is_text)
		{
			const df_fmt_arg args[3] = {df_arg_int(index_1), df_arg_int(count), df_arg_text(starts)};
			df_format(df_tt(DF_T_MOVIE_SCREEN_FMT), (df_fmt_args){args, 3},
			          dd_slice_of(state.block.clip_text_buf, sizeof state.block.clip_text_buf));
		}
		else
		{
			const df_fmt_arg args[4] = {df_arg_text(sys_path_file_name(clip->path)), df_arg_int(index_1),
			                            df_arg_int(count), df_arg_text(starts)};
			df_format(df_tt(DF_T_MOVIE_CLIP_FMT), (df_fmt_args){args, 4},
			          dd_slice_of(state.block.clip_text_buf, sizeof state.block.clip_text_buf));
		}

		const ld_size shape = (clip->is_audio && is_short) ? output.extent : clip->extent;
		if (shape.width > 0 && shape.height > 0)
		{
			char dim_buf[64];
			snprintf(dim_buf, sizeof dim_buf, "\n%d x %d", (int)shape.width, (int)shape.height);
			df_text_append(dd_slice_of(state.block.clip_text_buf, sizeof state.block.clip_text_buf), df_cs(dim_buf));
		}

		if (state.trim_tracking < 0)
		{
			state.trim_start = clip->start;
			state.trim_end = clip->end;
			state.trim_limit = (is_photo || is_text)
			                       ? 0.0
			                       : (clip->source_duration > 0.0 ? clip->source_duration : clip->end);
		}
	}
	else
	{
		state.block.clip_text_buf[0] = '\0';
	}

	df_movie_timing_free(&timing);

	state.block.short_check.value = mvs->youtube_short ? 1 : 0;
	state.block.stabilize_check.value = mvs->stabilize ? 1 : 0;
	state.block.hold_slider.value = (double)mvs->hold_tenths;
	const bool duration_changed = llround(state.block.hold_value.value * 10.0) != mvs->hold_tenths;
	state.block.hold_value.value = (double)mvs->hold_tenths / 10.0;

	if (!dd_string_eq(df_cs(state.block.text_edit_buf), df_cs(mvs->item_text)))
	{
		state.suppress_text_change = true;
		df_text_copy(dd_slice_of(state.block.text_edit_buf, sizeof state.block.text_edit_buf), df_cs(mvs->item_text));
		state.block.text_edit.line.len = (uint32_t)strlen(state.block.text_edit_buf);
		state.block.text_edit.line.caret = state.block.text_edit.line.len;
		state.block.text_edit.line.anchor = state.block.text_edit.line.len;
		state.suppress_text_change = false;
	}

	if (ui_view_shown(&state.block.view))
	{
		ui_view* v = &state.block.view;
		const bool editable = !state.progress.shown;
		ui_enable(v, ID_SHORT_CHECK, editable);
		ui_enable(v, ID_STABILIZE_CHECK, editable);
		ui_enable(v, ID_HOLD_SLIDER, editable);
		ui_enable(v, ID_HOLD_VALUE, editable);
		ui_enable(v, ID_TEXT_EDIT, editable);
		ui_enable(v, ID_TRIM_CANVAS, editable);
		ui_enable(v, ID_SONG_CANVAS, editable);
		ui_show(v, ID_INFO_PANEL, state.block.info_text_buf[0] != '\0');
		ui_show(v, ID_SHORTS_BUTTON, is_short && non_text > 1 && df_frame_can_write_movies());
		ui_enable(v, ID_SHORTS_BUTTON, df_movie_view_can_render_shorts());
		ui_show(v, ID_CLIP_DIVIDER, has_clip);
		ui_show(v, ID_CLIP_TITLE, has_clip);
		ui_show(v, ID_CLIP_TEXT, has_clip);
		ui_show(v, ID_TRIM_CANVAS, has_clip && !is_text);
		ui_show(v, ID_SONG_CANVAS, has_clip && clip->is_audio && clip->songs > 1);
		ui_show(v, ID_HOLD_LABEL, is_photo || is_text);
		ui_show(v, ID_HOLD_ROW, is_photo || is_text);
		ui_show(v, ID_TEXT_LABEL, has_clip);
		ui_show(v, ID_TEXT_EDIT, has_clip);
		ui_show(v, ID_STABILIZE_CHECK, is_video);
		/* A probe can arrive while a length is half typed. Updating a number resets its edit buffer. */
		if (duration_changed || !state.block.hold_value.editing)
		{
			ui_update_view(v);
		}
		else
		{
			ui_update(v, ID_INFO_TEXT);
			ui_update(v, ID_OUTPUT_TEXT);
			ui_update(v, ID_CLIP_TEXT);
			movie_view_invalidate_controls();
			movie_view_invalidate_canvas();
		}
	}
}

static void movie_view_read_document(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_movie_view_state_read_from_project(mvs);
	movie_view_update_controls();
}

static void movie_view_changed(bool relayout)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	mvs->playhead = df_clamp_f64(mvs->playhead, 0.0, movie_duration_now());
	movie_view_update_controls();
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE |
	                         (relayout ? DF_VIEW_INVALID_VIEW_LAYOUT : DF_VIEW_INVALID_NONE));
}

/* ---- Document edits ------------------------------------------------------------------------------------------ */

static void movie_view_text_changed(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (!df_movie_project_current_clip(mvs->project))
	{
		return;
	}
	char clean[DF_MOVIE_TEXT_CAP];
	size_t out = 0;
	for (size_t i = 0; mvs->item_text[i] != '\0' && out + 1 < sizeof clean; ++i)
	{
		if (mvs->item_text[i] != '\r')
		{
			clean[out++] = mvs->item_text[i];
		}
	}
	clean[out] = '\0';
	df_movie_project_text(mvs->project, df_movie_project_current(mvs->project),
	                      dd_string_make((const uint8_t*)clean, out), DF_MOVIE_EDIT_TEXT);
	if (!df_movie_view_state_is_playing(mvs))
	{
		movie_view_show_focused_clip();
	}
	movie_view_changed(false);
}

static void movie_view_stabilize_changed(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	if (!clip || clip->stabilize == mvs->stabilize)
	{
		return;
	}
	df_movie_clip updated = *clip;
	updated.stabilize = mvs->stabilize;
	df_movie_project_replace(mvs->project, df_movie_project_current(mvs->project), &updated);
	movie_view_changed(false);
}

static void movie_view_short_changed(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_kind kind = mvs->youtube_short ? DF_MOVIE_KIND_YOUTUBE_SHORT : DF_MOVIE_KIND_MOVIE;
	if (df_movie_project_kind(mvs->project) == kind)
	{
		return;
	}
	movie_view_stop_playback();
	df_movie_project_set_kind(mvs->project, kind);
	for (size_t i = 0; i < 2; ++i)
	{
		if (state.backdrops[i].source)
		{
			df_image_release(state.backdrops[i].source);
			state.backdrops[i].source = NULL;
		}
		movie_release_texture(&state.backdrops[i].texture);
	}
	const double d = movie_duration_now();
	if (mvs->playhead > d)
	{
		mvs->playhead = d;
	}
	movie_view_changed(true);
}

static void movie_view_hold_changed(df_movie_edit_group group)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	if (!clip || !(clip->is_photo || clip->is_text))
	{
		return;
	}
	const int32_t rounded = (int32_t)llround(df_movie_clip_duration(clip) * 10.0);
	const double seconds = rounded == mvs->hold_tenths ? df_movie_clip_duration(clip) : (double)mvs->hold_tenths / 10.0;
	df_movie_project_trim(mvs->project, df_movie_project_current(mvs->project), 0.0, seconds, group);
	movie_view_changed(true);
}

static void movie_view_trim_current(double start, double end)
{
	state.has_preview_override = false;
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_movie_project_trim(mvs->project, df_movie_project_current(mvs->project), start, end, DF_MOVIE_EDIT_NONE);
	movie_view_changed(true);
}

static void movie_view_reset_trim(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	if (!clip || clip->is_photo || clip->is_text)
	{
		return;
	}
	state.has_preview_override = false;
	df_movie_project_trim(mvs->project, df_movie_project_current(mvs->project), 0.0,
	                      clip->source_duration > 0.0 ? clip->source_duration : clip->end, DF_MOVIE_EDIT_NONE);
	movie_view_changed(true);
}

static void movie_view_choose_song(int32_t song)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip* clip = df_movie_project_current_clip(mvs->project);
	if (!clip || !clip->is_audio || song < 1 || song > clip->songs || song == clip->song)
	{
		return;
	}
	df_movie_clip chosen = *clip;
	chosen.song = song;
	chosen.start = 0.0;
	chosen.end = 0.0;
	chosen.source_duration = 0.0;
	chosen.is_probed = false;

	movie_view_stop_playback();
	state.has_preview_override = false;
	df_movie_project_replace(mvs->project, df_movie_project_current(mvs->project), &chosen);
	movie_view_probe_clips();
	movie_view_changed(true);
}

static bool movie_view_apply_paths(dd_view_string paths, size_t at, bool seed)
{
	if ((!seed && paths.len == 0) || state.progress.shown)
	{
		return false;
	}
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_array clips;
	df_array_init(&clips, sizeof(df_movie_clip));
	for (size_t i = 0; i < paths.len; ++i)
	{
		if (!df_is_movie_source(df_files_file_type_from_name(paths.p[i])))
		{
			continue;
		}
		df_movie_clip* slot = (df_movie_clip*)df_array_push(&clips);
		dd_string path = {0};
		const dd_status status = slot ? df_intern_checked(paths.p[i], &path) : DD_NO_MEMORY;
		if (status != DD_OK)
		{
			df_array_free(&clips);
			df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(status), NULL, NULL);
			return false;
		}
		*slot = df_make_movie_clip(path);
	}
	if (!seed && clips.count == 0)
	{
		df_array_free(&clips);
		return false;
	}
	movie_view_stop_playback();
	const df_movie_clip_view batch = {(const df_movie_clip*)clips.p, clips.count};
	const dd_status st = seed ? df_movie_project_reset(mvs->project, batch, (dd_string){0}, DF_MOVIE_KIND_MOVIE)
	                          : df_movie_project_insert_many(mvs->project, at, batch);
	df_array_free(&clips);
	if (st != DD_OK)
	{
		df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(st), NULL, NULL);
		return false;
	}

	if (seed)
	{
		if (df_should_clear_movie_probe_retries_after_document_replace(true))
		{
			df_hash_clear(&state.probe_retries);
		}
		mvs->load_problems = 0;
		df_movie_project_mark_seeded(mvs->project);
		movie_view_seek(0.0);
		return true;
	}
	timeline_reveal(df_movie_project_current(mvs->project));
	movie_view_probe_clips();
	movie_view_read_document();
	movie_view_rewind_clip_player();
	movie_view_show_focused_clip();
	movie_view_changed(true);
	return true;
}

/* ---- Clip and sound-file probing ----------------------------------------------------------------------------- */

typedef struct df_probe_wanted_item
{
	dd_string path;
	int32_t song;
} df_probe_wanted_item;

typedef struct df_probe_batch_payload
{
	size_t generation;
	uint64_t edit_revision;
	uint64_t view_gen;
	df_array wanted;  /* df_probe_wanted_item */
	df_array sounds;  /* dd_string */
	df_array results; /* df_movie_probe_result */
	df_array heard;   /* df_movie_sound_probe */
} df_probe_batch_payload;

static void movie_view_apply_probe(const df_array* results, const df_array* sounds)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	df_movie_project* project = mvs->project;
	bool changed_any = false;
	bool retry_any = false;

	df_movie_probe_retry_decision decision = df_decide_movie_changed_probe_retries(
		(df_movie_probe_result_view){(const df_movie_probe_result*)results->p, results->count}, &state.probe_retries,
		DF_MAX_PROBE_RETRIES);

	const df_movie_clip_view clips = df_movie_project_clips(project);
	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* clip = &clips.p[i];
		if (clip->is_probed)
		{
			continue;
		}
		const df_movie_probe_result* found = NULL;
		for (size_t j = 0; j < results->count; ++j)
		{
			const df_movie_probe_result* r = (const df_movie_probe_result*)df_array_at(results, j);
			if (df_text_ieq(r->path, clip->path) && r->song == clip->song)
			{
				found = r;
				break;
			}
		}
		if (!found)
		{
			continue;
		}
		if (found->changed_during_probe)
		{
			if (movie_path_list_contains(&decision.retry_paths, clip->path))
			{
				retry_any = true;
				continue;
			}
			if (!movie_path_list_contains(&decision.missing_paths, clip->path))
			{
				continue;
			}
			df_movie_clip updated = *clip;
			updated.is_probed = true;
			updated.is_missing = true;
			df_movie_project_replace_quietly(project, i, &updated);
			changed_any = true;
			continue;
		}

		df_hash_remove(&state.probe_retries, df_hash_string_nocase(clip->path));
		const df_movie_clip applied = df_apply_movie_probe(*clip, found);
		df_movie_project_replace_quietly(project, i, &applied);
		changed_any = true;
	}

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* clip = &clips.p[i];
		if (!df_movie_clip_has_sound_file(clip) || clip->sound_file_is_probed)
		{
			continue;
		}
		const df_movie_sound_probe* found = NULL;
		for (size_t j = 0; j < sounds->count; ++j)
		{
			const df_movie_sound_probe* r = (const df_movie_sound_probe*)df_array_at(sounds, j);
			if (df_text_ieq(r->path, clip->sound_file))
			{
				found = r;
				break;
			}
		}
		if (!found)
		{
			continue;
		}
		const df_movie_clip applied = df_apply_movie_sound_probe(*clip, found);
		df_movie_project_replace_quietly(project, i, &applied);
		changed_any = true;
	}

	if (df_should_erase_movie_probe_retry_after_missing(true))
	{
		for (size_t i = 0; i < decision.missing_paths.count; ++i)
		{
			const dd_string* mp = (const dd_string*)df_array_at(&decision.missing_paths, i);
			df_hash_remove(&state.probe_retries, df_hash_string_nocase(*mp));
		}
	}

	df_movie_probe_retry_decision_free(&decision);

	if (changed_any)
	{
		movie_view_read_document();
		movie_view_changed(true);
	}
	if (retry_any)
	{
		movie_view_probe_clips();
	}
}

static void df_probe_batch_payload_release(void* block)
{
	df_probe_batch_payload* p = (df_probe_batch_payload*)block;
	df_array_free(&p->wanted);
	df_array_free(&p->sounds);
	df_array_free(&p->results);
	df_array_free(&p->heard);
	dd_free(df_alloc(), p, sizeof *p);
}

static void probe_batch_done_ui(void* block)
{
	df_probe_batch_payload* p = (df_probe_batch_payload*)block;

	if (p->view_gen == state.block.view.generation && p->generation == state.probe_generation)
	{
		if (p->edit_revision != df_movie_project_edit_revision(df_app_movie_view_state()->project))
		{
			movie_view_probe_clips();
		}
		else
		{
			movie_view_apply_probe(&p->results, &p->heard);
		}
	}

	df_probe_batch_payload_release(p);
}

static void probe_batch_worker(void* block)
{
	df_probe_batch_payload* p = (df_probe_batch_payload*)block;

	for (size_t i = 0; i < p->wanted.count; ++i)
	{
		const df_probe_wanted_item* w = (const df_probe_wanted_item*)df_array_at(&p->wanted, i);
		df_movie_probe_result* r = (df_movie_probe_result*)df_array_push(&p->results);
		if (r)
		{
			*r = df_probe_movie_source(w->path, w->song);
		}
	}
	for (size_t i = 0; i < p->sounds.count; ++i)
	{
		const dd_string* s = (const dd_string*)df_array_at(&p->sounds, i);
		df_movie_sound_probe* r = (df_movie_sound_probe*)df_array_push(&p->heard);
		if (r)
		{
			*r = df_probe_movie_sound(*s);
		}
	}

	/* Refused, the batch is released: the clips stay unprobed, and the next probe asks again. */
	(void)df_ui_post_owned(probe_batch_done_ui, p, df_probe_batch_payload_release);
}

static void movie_view_probe_clips(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip_view clips = df_movie_project_clips(mvs->project);

	df_probe_batch_payload* p = (df_probe_batch_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (!p)
	{
		return;
	}
	memset(p, 0, sizeof *p);
	df_array_init(&p->wanted, sizeof(df_probe_wanted_item));
	df_array_init(&p->sounds, sizeof(dd_string));
	df_array_init(&p->results, sizeof(df_movie_probe_result));
	df_array_init(&p->heard, sizeof(df_movie_sound_probe));

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* clip = &clips.p[i];
		if (df_movie_clip_has_sound_file(clip) && !clip->sound_file_is_probed &&
		    !movie_path_list_contains(&p->sounds, clip->sound_file))
		{
			dd_string* s = (dd_string*)df_array_push(&p->sounds);
			if (s)
			{
				*s = clip->sound_file;
			}
		}
		if (clip->is_probed)
		{
			continue;
		}
		bool dup = false;
		for (size_t j = 0; j < p->wanted.count; ++j)
		{
			const df_probe_wanted_item* w = (const df_probe_wanted_item*)df_array_at(&p->wanted, j);
			if (df_text_ieq(w->path, clip->path) && w->song == clip->song)
			{
				dup = true;
				break;
			}
		}
		if (!dup)
		{
			df_probe_wanted_item* w = (df_probe_wanted_item*)df_array_push(&p->wanted);
			if (w)
			{
				w->path = clip->path;
				w->song = clip->song;
			}
		}
	}

	if (p->wanted.count == 0 && p->sounds.count == 0)
	{
		df_array_free(&p->wanted);
		df_array_free(&p->sounds);
		df_array_free(&p->results);
		df_array_free(&p->heard);
		dd_free(df_alloc(), p, sizeof *p);
		return;
	}

	p->generation = ++state.probe_generation;
	p->edit_revision = df_movie_project_edit_revision(mvs->project);
	p->view_gen = state.block.view.generation;

	/* Refused, the batch is released: the clips stay unprobed, and the next probe asks again. */
	(void)df_async_post_owned(DF_QUEUE_LOAD, probe_batch_worker, p, df_probe_batch_payload_release);
}

/* ---- Project Open / Save / Relink and Render UI workflows ---------------------------------------------------- */

static dd_string movie_render_reason(df_movie_render_error reason, const char* message)
{
	switch (reason)
	{
	case DF_MOVIE_RENDER_ERR_NO_LENGTH: return df_tt(DF_T_MOVIE_ERROR_NO_LENGTH);
	case DF_MOVIE_RENDER_ERR_NO_ENCODER: return df_tt(DF_T_MOVIE_ERROR_NO_ENCODER);
	case DF_MOVIE_RENDER_ERR_NO_MEMORY: return df_tt(DF_T_MOVIE_ERROR_NO_MEMORY);
	case DF_MOVIE_RENDER_ERR_UNDECODABLE: return df_tt(DF_T_MOVIE_ERROR_UNDECODABLE);
	case DF_MOVIE_RENDER_ERR_ENCODER_FAILED: return df_tt(DF_T_MOVIE_ERROR_ENCODER_FAILED);
	case DF_MOVIE_RENDER_ERR_OUTPUT_IS_SOURCE: return df_tt(DF_T_MOVIE_ERROR_OUTPUT_IS_SOURCE);
	case DF_MOVIE_RENDER_ERR_NONE: break;
	}
	return (message && message[0] != '\0') ? df_cs(message) : df_tt(DF_T_UNKNOWN);
}

static void movie_run_after_save(df_movie_after_save_kind kind, dd_string load_path)
{
	switch (kind)
	{
	case DF_AFTER_SAVE_NONE: break;
	case DF_AFTER_SAVE_EXIT_VIEW:
		if (df_view_state_instance()->view_mode == DF_VIEW_TYPE_MOVIE)
		{
			df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
		}
		break;
	case DF_AFTER_SAVE_QUIT_WINDOW:
		if (df_frame_window())
		{
			pf_window_close(DF_WINDOW_MAIN);
		}
		break;
	case DF_AFTER_SAVE_LOAD_PROJECT:
		if (load_path.len > 0)
		{
			movie_view_load_project(load_path, true);
		}
		break;
	}
}

/* An open or a save that never started is said, as its failure would be: the user asked for it, and without a word
   a refused save looks like one done. */
static void movie_report_project_io_not_started(df_text_id fmt, dd_string path, dd_status st)
{
	if (df_app_is_closing())
	{
		return;
	}
	df_log(df_cs("movie project"), dd_status_name(st));
	char msg_buf[DF_LINE_CAP];
	const dd_string msg = df_format1(df_tt(fmt), sys_path_file_name(path), dd_slice_of(msg_buf, sizeof msg_buf));
	(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), msg, NULL, NULL);
}

typedef struct df_load_project_payload
{
	dd_string path;
	size_t generation;
	uint64_t revision;
	bool ok;
	df_movie_load_result loaded;
} df_load_project_payload;

static void df_load_project_payload_release(void* block)
{
	df_load_project_payload* p = (df_load_project_payload*)block;
	df_movie_load_result_free(&p->loaded);
	dd_free(df_alloc(), p, sizeof *p);
}

static void load_project_done_ui(void* block)
{
	df_load_project_payload* p = (df_load_project_payload*)block;

	if (p->generation == state.project_io_generation)
	{
		state.project_io_active = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

		if (!p->ok || p->loaded.status != DF_MOVIE_LOAD_OK)
		{
			char msg_buf[DF_LINE_CAP];
			const dd_string msg = df_format1(df_tt(DF_T_MOVIE_OPEN_FAILED_FMT), sys_path_file_name(p->path),
			                                 dd_slice_of(msg_buf, sizeof msg_buf));
			df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), msg, NULL, NULL);
		}
		else if (p->revision != df_movie_project_edit_revision(df_app_movie_view_state()->project))
		{
			movie_view_load_project(p->path, false);
		}
		else
		{
			df_movie_view_state* mvs = df_app_movie_view_state();
			const df_movie_clip_view clips = {(const df_movie_clip*)p->loaded.clips.p, p->loaded.clips.count};
			const dd_status st = df_movie_project_reset(mvs->project, clips, p->path, p->loaded.kind);
			if (st != DD_OK)
			{
				movie_report_project_io_not_started(DF_T_MOVIE_OPEN_FAILED_FMT, p->path, st);
				df_load_project_payload_release(p);
				return;
			}
			if (df_should_retire_movie_sources_after_project_change(true))
			{
				movie_view_stop_playback();
				movie_view_retire_source_state();
			}
			mvs->load_problems = (int32_t)p->loaded.problems.count;
			if (df_should_clear_movie_probe_retries_after_document_replace(true))
			{
				df_hash_clear(&state.probe_retries);
			}
			movie_view_read_document();
			movie_view_probe_clips();
			timeline_reveal(0);
			if (df_should_rewind_movie_clip_after_document_focus_change(true))
			{
				movie_view_rewind_clip_player();
			}
			movie_view_seek(0.0);
			movie_view_show_focused_clip();
			movie_view_changed(true);
		}
	}

	df_load_project_payload_release(p);
}

static void load_project_worker(void* block)
{
	df_load_project_payload* p = (df_load_project_payload*)block;

	dd_arena scratch = {0};
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	sys_file f = {0};
	dd_error err = {0};
	const sys_open_mode read_mode = {.access = SYS_ACCESS_READ,
	                                 .disposition = SYS_OPEN_EXISTING,
	                                 .share = SYS_SHARE_ALL};
	if (sys_file_open(p->path, read_mode, &f, &err) == DD_OK)
	{
		uint64_t fsize = 0;
		if (sys_file_size(&f, &fsize, &err) == DD_OK && fsize > 0 && fsize <= DF_MAX_PROJECT_BYTES)
		{
			uint8_t* buf = (uint8_t*)dd_arena_alloc(&scratch, (size_t)fsize, 1);
			size_t done = 0;
			if (buf && sys_file_read_at(&f, 0, dd_slice_u8_make(buf, (size_t)fsize), &done, &err) == DD_OK &&
			    done == fsize)
			{
				const dd_string text = dd_string_make(buf, done);
				if (df_read_dfv(text, sys_path_folder(p->path), &p->loaded) == DD_OK)
				{
					p->ok = true;
				}
			}
		}
		sys_file_close(&f);
	}
	dd_arena_free(&scratch);

	/* Refused, the loaded project is released: the UI cannot take it. */
	(void)df_ui_post_owned(load_project_done_ui, p, df_load_project_payload_release);
}

static void movie_view_load_project(dd_string path, bool confirmed)
{
	if (state.project_io_active || state.progress.shown)
	{
		return;
	}
	if (!confirmed && !movie_view_confirm_save_or_discard(DF_AFTER_SAVE_LOAD_PROJECT, df_intern(path)))
	{
		return;
	}

	state.project_io_active = true;
	const size_t gen = ++state.project_io_generation;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

	df_load_project_payload* p = (df_load_project_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (!p)
	{
		state.project_io_active = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		movie_report_project_io_not_started(DF_T_MOVIE_OPEN_FAILED_FMT, path, DD_NO_MEMORY);
		return;
	}
	memset(p, 0, sizeof *p);
	df_movie_load_result_init(&p->loaded);
	p->path = df_intern(path);
	p->generation = gen;
	p->revision = df_movie_project_edit_revision(df_app_movie_view_state()->project);

	const dd_status st = df_async_post_owned(DF_QUEUE_LOAD, load_project_worker, p, df_load_project_payload_release);
	if (st != DD_OK)
	{
		state.project_io_active = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		movie_report_project_io_not_started(DF_T_MOVIE_OPEN_FAILED_FMT, path, st);
	}
}

typedef struct df_save_project_payload
{
	dd_string path;
	size_t generation;
	uint64_t revision;
	dd_arena text_arena;
	dd_string text;
	char error[DF_LINE_CAP];
} df_save_project_payload;

static void df_save_project_payload_release(void* block)
{
	df_save_project_payload* p = (df_save_project_payload*)block;
	dd_arena_free(&p->text_arena);
	dd_free(df_alloc(), p, sizeof *p);
}

static void save_project_done_ui(void* block)
{
	df_save_project_payload* p = (df_save_project_payload*)block;

	if (p->generation == state.project_io_generation)
	{
		state.project_io_active = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

		const bool saved = p->error[0] == '\0';
		bool document_clean = false;
		df_movie_view_state* mvs = df_app_movie_view_state();

		if (saved)
		{
			df_movie_project_mark_saved(mvs->project, p->path, p->revision);
			mvs->load_problems = 0;
			document_clean = !df_movie_project_is_modified(mvs->project);
			movie_view_changed(false);
		}
		else
		{
			char msg_buf[DF_LINE_CAP];
			const dd_string msg = df_format1(df_tt(DF_T_MOVIE_SAVE_FAILED_FMT), sys_path_file_name(p->path),
			                                 dd_slice_of(msg_buf, sizeof msg_buf));
			df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), msg, NULL, NULL);
		}

		const df_movie_after_save_kind after = state.after_save_kind;
		const dd_string load_path = state.after_save_load_path;
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		state.after_save_load_path = (dd_string){0};
		if (saved && document_clean)
		{
			movie_run_after_save(after, load_path);
		}
	}

	df_save_project_payload_release(p);
}

static void save_project_worker(void* block)
{
	df_save_project_payload* p = (df_save_project_payload*)block;

	df_write_movie_project_file(p->path, p->text, false, dd_slice_of(p->error, sizeof p->error));

	/* Refused, the result is released: the UI cannot take it. */
	(void)df_ui_post_owned(save_project_done_ui, p, df_save_project_payload_release);
}

static void save_project_start_to(dd_string path)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (df_movie_output_names_a_clip(df_movie_project_clips(mvs->project), path))
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		state.after_save_load_path = (dd_string){0};
		df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), df_tt(DF_T_MOVIE_ERROR_OUTPUT_IS_SOURCE), NULL, NULL);
		return;
	}
	df_save_project_payload* p = (df_save_project_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (!p)
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		movie_report_project_io_not_started(DF_T_MOVIE_SAVE_FAILED_FMT, path, DD_NO_MEMORY);
		return;
	}
	memset(p, 0, sizeof *p);
	dd_arena_init_growable(&p->text_arena, df_alloc(), 16 * 1024);
	p->path = df_intern(path);
	p->revision = df_movie_project_edit_revision(mvs->project);
	p->generation = ++state.project_io_generation;

	const dd_status written = df_write_dfv(df_movie_project_clips(mvs->project), sys_path_folder(p->path),
	                                       df_movie_project_kind(mvs->project), &p->text_arena, &p->text);
	if (written != DD_OK)
	{
		dd_arena_free(&p->text_arena);
		dd_free(df_alloc(), p, sizeof *p);
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		movie_report_project_io_not_started(DF_T_MOVIE_SAVE_FAILED_FMT, path, written);
		return;
	}

	state.project_io_active = true;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

	const dd_status st = df_async_post_owned(DF_QUEUE_LOAD, save_project_worker, p, df_save_project_payload_release);
	if (st != DD_OK)
	{
		state.project_io_active = false;
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		movie_report_project_io_not_started(DF_T_MOVIE_SAVE_FAILED_FMT, path, st);
	}
}

static void movie_view_save_project_with_after(df_movie_after_save_kind after_kind, dd_string load_path)
{
	if (state.project_io_active)
	{
		return;
	}
	state.after_save_kind = after_kind;
	state.after_save_load_path = load_path;

	const df_movie_view_state* mvs = df_app_movie_view_state();
	dd_string cur = df_movie_project_path(mvs->project);
	char folder_buf[DF_PATH_CAP];
	char name_buf[DF_NAME_CAP];
	dd_string folder = {0};
	dd_string name = {0};

	if (cur.len > 0)
	{
		folder = sys_path_folder(cur);
		name = sys_path_file_name(cur);
	}
	else
	{
		folder = movie_videos_folder(dd_slice_of(folder_buf, sizeof folder_buf));
		snprintf(name_buf, sizeof name_buf, "%.*s.dfv", (int)df_tt(DF_T_MOVIE_TITLE).len, df_tt(DF_T_MOVIE_TITLE).p);
		name = df_cs(name_buf);
	}

	pf_file_filter filters[1];
	char pat_buf[16];
	df_movie_project_filters(filters, pat_buf);

	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_SAVE,
		.flags = PF_DIALOG_OVERWRITE_PROMPT,
		.window = DF_WINDOW_MAIN,
		.view = &state.block.view,
		.token = DF_MOVIE_DLG_SAVE_PROJECT,
		.generation = state.block.view.generation,
		.title = df_tt(DF_T_COMMAND_MOVIE_SAVE),
		.folder = folder,
		.name = name,
		.filters = {filters, 1},
		.extension = df_cs("dfv"),
	};
	if (pf_file_dialog_show(&dlg) != DD_OK)
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
	}
}

typedef struct df_relink_cand
{
	size_t index;
	dd_string original;
	dd_string candidate;
} df_relink_cand;

typedef struct df_relink_payload
{
	size_t generation;
	df_array candidates; /* df_relink_cand */
	bool failed;
} df_relink_payload;

static void df_relink_payload_release(void* block)
{
	df_relink_payload* p = (df_relink_payload*)block;
	df_array_free(&p->candidates);
	dd_free(df_alloc(), p, sizeof *p);
}

static void relink_done_ui(void* block)
{
	df_relink_payload* p = (df_relink_payload*)block;

	if (p->generation == state.project_io_generation)
	{
		state.project_io_active = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

		if (p->failed)
		{
			df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), df_tt(DF_T_UNKNOWN), NULL, NULL);
		}
		else
		{
			df_movie_view_state* mvs = df_app_movie_view_state();
			df_movie_project* project = mvs->project;
			const df_movie_clip_view clips = df_movie_project_clips(project);
			df_array reps;
			df_array_init(&reps, sizeof(df_movie_replacement));

			for (size_t i = 0; i < p->candidates.count; ++i)
			{
				const df_relink_cand* cand = (const df_relink_cand*)df_array_at(&p->candidates, i);
				if (cand->index >= clips.len)
				{
					continue;
				}
				const df_movie_clip* clip = &clips.p[cand->index];
				if (!df_movie_clip_is_lost(clip) || !df_text_ieq(clip->path, cand->original))
				{
					continue;
				}
				df_movie_replacement* r = (df_movie_replacement*)df_array_push(&reps);
				if (r)
				{
					r->index = cand->index;
					r->clip = *clip;
					r->clip.path = cand->candidate;
					r->clip.is_probed = false;
				}
			}

			if (reps.count == 0)
			{
				df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), df_tt(DF_T_MOVIE_RELINK_NONE), NULL, NULL);
			}
			else
			{
				df_movie_project_replace_many(project, (df_movie_replacement_view){(const df_movie_replacement*)reps.p,
				                                                                   reps.count});
				if (df_should_retire_movie_sources_after_project_change(true))
				{
					movie_view_stop_playback();
					movie_view_retire_source_state();
				}
				if (df_should_clear_movie_probe_retries_after_document_replace(true))
				{
					df_hash_clear(&state.probe_retries);
				}
				movie_view_probe_clips();
				movie_view_read_document();
				if (df_should_rewind_movie_clip_after_document_focus_change(true))
				{
					movie_view_rewind_clip_player();
				}
				movie_view_changed(true);
			}
			df_array_free(&reps);
		}
	}

	df_relink_payload_release(p);
}

static void relink_worker(void* block)
{
	df_relink_payload* p = (df_relink_payload*)block;

	for (size_t i = p->candidates.count; i > 0; --i)
	{
		const df_relink_cand* cand = (const df_relink_cand*)df_array_at(&p->candidates, i - 1);
		sys_path_state ps = {0};
		dd_error err = {0};
		if (sys_path_state_get(cand->candidate, &ps, &err) != DD_OK || ps.presence != SYS_PRESENCE_FOUND ||
		    (ps.flags & SYS_STATE_DIRECTORY) != 0)
		{
			df_array_remove(&p->candidates, i - 1);
		}
	}

	/* Refused, the result is released: the UI cannot take it. */
	(void)df_ui_post_owned(relink_done_ui, p, df_relink_payload_release);
}

static void relink_start_in_folder(dd_string folder)
{
	if (folder.len == 0 || state.project_io_active || state.progress.shown)
	{
		return;
	}
	df_relink_payload* p = (df_relink_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (!p)
	{
		return;
	}
	memset(p, 0, sizeof *p);
	df_array_init(&p->candidates, sizeof(df_relink_cand));

	const df_movie_clip_view clips = df_movie_project_clips(df_app_movie_view_state()->project);
	char cand_buf[DF_PATH_CAP];
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (!df_movie_clip_is_lost(&clips.p[i]))
		{
			continue;
		}
		const dd_string joined = df_path_combine(folder, sys_path_file_name(clips.p[i].path),
		                                         dd_slice_of(cand_buf, sizeof cand_buf));
		df_relink_cand* c = (df_relink_cand*)df_array_push(&p->candidates);
		if (c)
		{
			c->index = i;
			c->original = clips.p[i].path;
			c->candidate = df_intern(joined);
		}
	}

	state.project_io_active = true;
	p->generation = ++state.project_io_generation;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

	/* Refused, nothing is lost: the clips stay as they were, and the folder may be chosen again. */
	const dd_status st = df_async_post_owned(DF_QUEUE_LOAD, relink_worker, p, df_relink_payload_release);
	if (st != DD_OK)
	{
		state.project_io_active = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		if (!df_app_is_closing())
		{
			df_log(df_cs("movie relink"), dd_status_name(st));
		}
	}
}

/* ---- Async Render UI workflows ------------------------------------------------------------------------------- */

typedef struct df_render_progress_payload
{
	size_t generation;
	size_t index;
	size_t count;
	int32_t percent;
	bool is_shorts;
} df_render_progress_payload;

static void render_progress_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_render_progress_payload))
	{
		return;
	}
	df_render_progress_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (p.generation != state.render_generation || !state.progress.shown)
	{
		return;
	}
	state.progress.done = p.percent;
	if (p.is_shorts)
	{
		const df_fmt_arg args[2] = {df_arg_int((int64_t)p.index + 1), df_arg_int((int64_t)p.count)};
		df_format(df_tt(DF_T_MOVIE_RENDERING_SHORTS_FMT), (df_fmt_args){args, 2},
		          dd_slice_of(state.status, sizeof state.status));
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
}

/* Paths are interned, but the project's text arena can disappear before a cancelled worker stops. */
static dd_status movie_render_snapshot(df_movie_clip_view clips, bool shorts, dd_arena* arena, df_movie_clip_view* out)
{
	dd_arena_init_growable(arena, df_alloc(), 4096);
	df_movie_clip* copy = dd_arena_array(arena, clips.len, sizeof *copy, _Alignof(df_movie_clip));
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t count = 0;
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (shorts && clips.p[i].is_text)
		{
			continue;
		}
		copy[count] = clips.p[i];
		if (copy[count].text.len > 0)
		{
			copy[count].text = dd_arena_string(arena, clips.p[i].text);
			if (copy[count].text.p == NULL)
			{
				return DD_NO_MEMORY;
			}
		}
		++count;
	}
	*out = (df_movie_clip_view){copy, count};
	return DD_OK;
}

typedef struct df_render_worker_payload
{
	size_t generation;
	dd_arena arena;
	df_movie_clip_view clips;
	df_movie_output output;
	df_movie_kind kind;
	dd_string path;
	movie_render_control_ref* control; /* the payload's reference */
	uint32_t cancel_gen;
	int32_t last_percent;
	df_movie_render_result result;
} df_render_worker_payload;

static void render_movie_progress_cb(void* ctx, double fraction)
{
	df_render_worker_payload* p = (df_render_worker_payload*)ctx;
	const int32_t pct = df_clamp_i32((int32_t)(fraction * 100.0), 0, 100);
	if (pct == p->last_percent)
	{
		return;
	}
	p->last_percent = pct;
	const df_render_progress_payload msg = {.generation = p->generation, .percent = pct, .is_shorts = false};
	(void)df_ui_post(render_progress_ui, DF_PAYLOAD(msg)); /* plain data: the next update or the result follows */
}

static void df_render_worker_payload_release(void* block)
{
	df_render_worker_payload* p = (df_render_worker_payload*)block;
	movie_render_control_ref_drop(&p->control);
	dd_arena_free(&p->arena);
	dd_free(df_alloc(), p, sizeof *p);
}

static void render_movie_done_ui(void* block)
{
	df_render_worker_payload* p = (df_render_worker_payload*)block;

	if (p->result.ok)
	{
		df_view_state_record_change(df_view_state_instance(), DF_ICON_VIDEO, df_tt(DF_T_COMMAND_MOVIE),
		                            (dd_view_string){&p->path, 1});
	}

	if (p->generation == state.render_generation)
	{
		memset(&state.progress, 0, sizeof state.progress);
		movie_render_control_ref_drop(&state.render_control);

		if (p->result.cancelled)
		{
			df_text_copy(dd_slice_of(state.status, sizeof state.status), df_tt(DF_T_MOVIE_RENDER_CANCELLED));
		}
		else if (p->result.ok)
		{
			df_format1(df_tt(DF_T_MOVIE_RENDERED_FMT), sys_path_file_name(p->path),
			           dd_slice_of(state.status, sizeof state.status));
		}
		else
		{
			df_format1(df_tt(DF_T_MOVIE_RENDER_FAILED_FMT), movie_render_reason(p->result.reason, p->result.message),
			           dd_slice_of(state.status, sizeof state.status));
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
		movie_view_update_controls();
	}

	df_render_worker_payload_release(p);
}

static void render_movie_worker(void* block)
{
	df_render_worker_payload* p = (df_render_worker_payload*)block;

	const df_movie_render_request req = {
		.clips = p->clips,
		.output = p->output,
		.kind = p->kind,
		.path = p->path,
	};
	p->result = df_render_movie_to_file(&req, render_movie_progress_cb, p, &state.render_cancel, p->cancel_gen,
	                                    &p->control->control);

	/* Refused, the result is released: the UI cannot take it. */
	(void)df_ui_post_owned(render_movie_done_ui, p, df_render_worker_payload_release);
}

/* A render that never started leaves no progress behind, and says so where its result would have. */
static void movie_render_not_started(dd_status st)
{
	memset(&state.progress, 0, sizeof state.progress);
	state.status[0] = '\0';
	if (df_app_is_closing())
	{
		return;
	}
	df_log(df_cs("movie render"), dd_status_name(st));
	df_format1(df_tt(DF_T_MOVIE_RENDER_FAILED_FMT), dd_status_name(st), dd_slice_of(state.status, sizeof state.status));
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
	movie_view_update_controls();
}

static void render_movie_start_to(dd_string path)
{
	if (!df_movie_view_can_render() || path.len == 0)
	{
		return;
	}
	movie_view_stop_playback();

	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_clip_view clips = df_movie_project_clips(mvs->project);

	df_render_worker_payload* p = (df_render_worker_payload*)dd_alloc(df_alloc(), sizeof *p);
	movie_render_control_ref* ctrl = movie_render_control_ref_make();
	if (!p || !ctrl)
	{
		if (p)
		{
			dd_free(df_alloc(), p, sizeof *p);
		}
		movie_render_control_ref_drop(&ctrl);
		movie_render_not_started(DD_NO_MEMORY);
		return;
	}
	memset(p, 0, sizeof *p);
	if (movie_render_snapshot(clips, false, &p->arena, &p->clips) != DD_OK)
	{
		dd_arena_free(&p->arena);
		movie_render_control_ref_drop(&ctrl);
		dd_free(df_alloc(), p, sizeof *p);
		movie_render_not_started(DD_NO_MEMORY);
		return;
	}

	p->generation = ++state.render_generation;
	p->output = df_movie_project_output(mvs->project);
	p->kind = df_movie_project_kind(mvs->project);
	p->path = df_intern(path);
	(void)df_shared_retain(&ctrl->shared);
	p->control = ctrl;
	p->cancel_gen = df_cancel_begin(&state.render_cancel);
	p->last_percent = -1;

	state.render_control = ctrl;
	state.progress = (df_view_progress){.done = 0, .total = 100, .shown = true};
	df_text_copy(dd_slice_of(state.status, sizeof state.status), df_tt(DF_T_MOVIE_RENDERING));
	movie_view_update_controls();
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);

	const dd_status st = df_async_post_owned(DF_QUEUE_WORK, render_movie_worker, p, df_render_worker_payload_release);
	if (st != DD_OK)
	{
		movie_render_control_ref_drop(&state.render_control);
		movie_render_not_started(st);
	}
}

typedef struct df_shorts_worker_payload
{
	size_t generation;
	dd_arena arena;
	df_movie_clip_view items;
	dd_string folder;
	uint32_t cancel_gen;
	int32_t last_percent;
	df_movie_shorts_result result;
} df_shorts_worker_payload;

static void render_shorts_progress_cb(void* ctx, size_t index, size_t count, double fraction)
{
	df_shorts_worker_payload* p = (df_shorts_worker_payload*)ctx;
	const int32_t pct = df_clamp_i32((int32_t)(((double)index + fraction) * 100.0 / (double)(count > 0 ? count : 1)), 0,
	                                 100);
	if (pct == p->last_percent)
	{
		return;
	}
	p->last_percent = pct;
	const df_render_progress_payload msg = {
		.generation = p->generation,
		.index = index,
		.count = count,
		.percent = pct,
		.is_shorts = true,
	};
	(void)df_ui_post(render_progress_ui, DF_PAYLOAD(msg)); /* plain data: the next update or the result follows */
}

static void df_shorts_worker_payload_release(void* block)
{
	df_shorts_worker_payload* p = (df_shorts_worker_payload*)block;
	df_movie_shorts_result_free(&p->result);
	dd_arena_free(&p->arena);
	dd_free(df_alloc(), p, sizeof *p);
}

static void render_shorts_done_ui(void* block)
{
	df_shorts_worker_payload* p = (df_shorts_worker_payload*)block;

	if (p->result.made.count > 0)
	{
		df_view_state_record_change(df_view_state_instance(), DF_ICON_VIDEO, df_tt(DF_T_COMMAND_MOVIE),
		                            (dd_view_string){(const dd_string*)p->result.made.p, p->result.made.count});
	}

	if (p->generation == state.render_generation)
	{
		memset(&state.progress, 0, sizeof state.progress);
		movie_render_control_ref_drop(&state.render_control);

		if (p->result.last.ok)
		{
			df_format_plural(DF_P_MOVIE_RENDERED_SHORTS_FMT, (int64_t)p->result.made.count, 0,
			                 dd_slice_of(state.status, sizeof state.status));
		}
		else if (p->result.last.cancelled)
		{
			if (p->result.made.count > 0)
			{
				df_format_plural(DF_P_MOVIE_SHORTS_CANCELLED_FMT, (int64_t)p->result.made.count, 0,
				                 dd_slice_of(state.status, sizeof state.status));
			}
			else
			{
				df_text_copy(dd_slice_of(state.status, sizeof state.status), df_tt(DF_T_MOVIE_RENDER_CANCELLED));
			}
		}
		else if (p->result.failed_name[0] == '\0')
		{
			df_format1(df_tt(DF_T_MOVIE_RENDER_FAILED_FMT),
			           movie_render_reason(p->result.last.reason, p->result.last.message),
			           dd_slice_of(state.status, sizeof state.status));
		}
		else
		{
			df_format2(df_tt(DF_T_MOVIE_SHORT_FAILED_FMT), df_cs(p->result.failed_name),
			           movie_render_reason(p->result.last.reason, p->result.last.message),
			           dd_slice_of(state.status, sizeof state.status));
		}

		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
		movie_view_update_controls();
	}

	df_shorts_worker_payload_release(p);
}

static void render_shorts_worker(void* block)
{
	df_shorts_worker_payload* p = (df_shorts_worker_payload*)block;

	p->result = df_render_movie_shorts(p->items, p->folder, render_shorts_progress_cb, p, &state.render_cancel,
	                                   p->cancel_gen);

	/* Refused, the result is released: the UI cannot take it. */
	(void)df_ui_post_owned(render_shorts_done_ui, p, df_shorts_worker_payload_release);
}

static void render_shorts_start_in_folder(dd_string folder)
{
	if (!df_movie_view_can_render_shorts() || folder.len == 0)
	{
		return;
	}
	movie_view_stop_playback();

	df_shorts_worker_payload* p = (df_shorts_worker_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (!p)
	{
		movie_render_not_started(DD_NO_MEMORY);
		return;
	}
	memset(p, 0, sizeof *p);
	df_movie_shorts_result_init(&p->result);
	const df_movie_clip_view clips = df_movie_project_clips(df_app_movie_view_state()->project);
	if (movie_render_snapshot(clips, true, &p->arena, &p->items) != DD_OK)
	{
		df_shorts_worker_payload_release(p);
		movie_render_not_started(DD_NO_MEMORY);
		return;
	}

	/* Each Short renders with a control of its own, and a Cancel reaches the run through render_cancel. */
	p->generation = ++state.render_generation;
	p->folder = df_intern(folder);
	p->cancel_gen = df_cancel_begin(&state.render_cancel);
	p->last_percent = -1;

	state.progress = (df_view_progress){.done = 0, .total = 100, .shown = true};
	const df_fmt_arg args[2] = {df_arg_int(1), df_arg_int((int64_t)p->items.len)};
	df_format(df_tt(DF_T_MOVIE_RENDERING_SHORTS_FMT), (df_fmt_args){args, 2},
	          dd_slice_of(state.status, sizeof state.status));
	movie_view_update_controls();
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);

	const dd_status st = df_async_post_owned(DF_QUEUE_WORK, render_shorts_worker, p, df_shorts_worker_payload_release);
	if (st != DD_OK)
	{
		movie_render_not_started(st);
	}
}

/* ---- Confirmation dialogs (non-blocking) --------------------------------------------------------------------- */

static void movie_view_discard_timeline(void)
{
	movie_view_stop_playback();
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (df_should_clear_movie_probe_retries_after_document_replace(true))
	{
		df_hash_clear(&state.probe_retries);
	}
	df_movie_project_reset(mvs->project, (df_movie_clip_view){NULL, 0}, (dd_string){0}, DF_MOVIE_KIND_MOVIE);
	mvs->load_problems = 0;
	mvs->playhead = 0.0;
	state.has_preview_override = false;
	state.show_focus_frame = false;
	movie_view_read_document();
	movie_view_changed(true);
}

static void save_or_discard_dialog_cb(void* ctx, uint32_t button)
{
	(void)ctx;
	const df_movie_after_save_kind after = state.after_save_kind;
	const dd_string load_path = state.after_save_load_path;
	if (button == DF_DIALOG_CUSTOM1)
	{
		movie_view_save_project_with_after(after, load_path);
	}
	else if (button == DF_DIALOG_CUSTOM2)
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		state.after_save_load_path = (dd_string){0};
		if (after != DF_AFTER_SAVE_LOAD_PROJECT)
		{
			movie_view_discard_timeline();
		}
		movie_run_after_save(after, load_path);
	}
	else
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		state.after_save_load_path = (dd_string){0};
	}
}

static bool movie_view_confirm_save_or_discard(df_movie_after_save_kind after_kind, dd_string load_path)
{
	if (!df_movie_view_has_unsaved_changes())
	{
		return true;
	}
	state.after_save_kind = after_kind;
	state.after_save_load_path = load_path;
	const df_dialog_spec spec = {
		.title = df_tt(DF_T_MOVIE_TITLE),
		.icon = DF_ICON_VIDEO,
		.text = df_tt(DF_T_MOVIE_UNSAVED_PROMPT),
		.buttons = {DF_DIALOG_CUSTOM1, DF_DIALOG_CUSTOM2, DF_DIALOG_CANCEL, 0},
		.button_text = {df_tt(DF_T_COMMAND_MOVIE_SAVE), df_tt(DF_T_CLOSE_WITHOUT_SAVING), {0}},
		.default_button = DF_DIALOG_CUSTOM1,
	};
	df_dialog_show(&spec, save_or_discard_dialog_cb, NULL);
	return false;
}

static void render_cancel_dialog_cb(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		state.after_save_load_path = (dd_string){0};
		return;
	}
	if (state.render_control)
	{
		df_movie_render_control_cancel(&state.render_control->control);
	}
	df_cancel_begin(&state.render_cancel);
	const df_movie_after_save_kind after = state.after_save_kind;
	const dd_string load_path = state.after_save_load_path;
	if (movie_view_confirm_save_or_discard(after, load_path))
	{
		state.after_save_kind = DF_AFTER_SAVE_NONE;
		state.after_save_load_path = (dd_string){0};
		movie_run_after_save(after, load_path);
	}
}

static bool movie_view_confirm_render_cancel(df_movie_after_save_kind after_kind, dd_string load_path)
{
	if (!state.progress.shown)
	{
		return true;
	}
	state.after_save_kind = after_kind;
	state.after_save_load_path = load_path;
	char msg_buf[DF_LINE_CAP];
	const dd_string msg = df_format1(df_tt(DF_T_CANCEL_OPERATION_FMT), df_tt(DF_T_COMMAND_MOVIE_RENDER),
	                                 dd_slice_of(msg_buf, sizeof msg_buf));
	df_dialog_confirm(DF_ICON_QUESTION, df_tt(DF_T_CANCEL_OPERATION_TITLE), msg, df_tt(DF_T_BUTTON_CANCEL_OPERATION),
	                  render_cancel_dialog_cb, NULL);
	return false;
}

/* ---- View ops & event callback ------------------------------------------------------------------------------- */

static ui_view* ops_view(void)
{
	return &state.block.view;
}

static void ops_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	df_view_state_stop(s);
	df_movie_view_state* mvs = df_app_movie_view_state();
	mvs->playing = DF_MOVIE_PLAYING_NOTHING;

	df_array sel_paths;
	movie_collect_media_paths(&s->selected, &sel_paths);
	const dd_view_string sel_view = {(const dd_string*)sel_paths.p, sel_paths.count};
	const dd_view_string built_view = {(const dd_string*)mvs->built_from.p, mvs->built_from.count};

	if (df_decide_movie_entry(mvs->project, sel_view, built_view) == DF_MOVIE_ENTRY_SEED &&
	    movie_view_apply_paths(sel_view, 0, true))
	{
		df_array_free(&mvs->built_from);
		mvs->built_from = sel_paths;
		sel_paths = (df_array){0};
		timeline_reveal(0);
		movie_view_rewind_clip_player();
	}
	df_array_free(&sel_paths);
	movie_view_probe_clips();

	movie_view_read_document();
	movie_view_changed(true);
	if (mvs->playhead <= 0.0)
	{
		movie_view_show_focused_clip();
	}
}

static void ops_deactivate(df_view_state* s)
{
	(void)s;
	df_movie_view_state* mvs = df_app_movie_view_state();
	mvs->playing = DF_MOVIE_PLAYING_NOTHING;
	movie_view_retire_source_state();
	movie_view_drop_preview_device();
	state.preview_audio_rate = 0;
}

static void ops_refresh(df_view_state* s)
{
	(void)s;
	movie_view_invalidate_canvas();
	movie_view_update_controls();
}

static bool ops_can_exit(df_view_state* s)
{
	(void)s;
	return !state.progress.shown;
}

static bool ops_confirm_exit(df_view_state* s)
{
	(void)s;
	if (!movie_view_confirm_render_cancel(DF_AFTER_SAVE_QUIT_WINDOW, (dd_string){0}))
	{
		return false;
	}
	return movie_view_confirm_save_or_discard(DF_AFTER_SAVE_QUIT_WINDOW, (dd_string){0});
}

static bool ops_escape(df_view_state* s)
{
	(void)s;
	if (!df_movie_view_state_is_playing(df_app_movie_view_state()))
	{
		return false;
	}
	movie_view_stop_playback();
	return true;
}

static void ops_exit(df_view_state* s)
{
	if (state.project_io_active)
	{
		return;
	}
	if (!movie_view_confirm_render_cancel(DF_AFTER_SAVE_EXIT_VIEW, (dd_string){0}))
	{
		return;
	}
	if (!movie_view_confirm_save_or_discard(DF_AFTER_SAVE_EXIT_VIEW, (dd_string){0}))
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static void ops_cancel_operation(df_view_state* s)
{
	(void)s;
	if (state.render_control)
	{
		df_movie_render_control_cancel(&state.render_control->control);
	}
	df_cancel_begin(&state.render_cancel);
}

static dd_string ops_operation_name(df_view_state* s)
{
	(void)s;
	return df_tt(DF_T_COMMAND_MOVIE_RENDER);
}

static dd_string ops_title(df_view_state* s)
{
	(void)s;
	const dd_string app_name = df_cs("Diffractor");
	const dd_string mov = df_tt(DF_T_MOVIE_TITLE);
	snprintf(state.title, sizeof state.title, "%.*s: %.*s", (int)app_name.len,
	         app_name.p ? (const char*)app_name.p : "", (int)mov.len, mov.p ? (const char*)mov.p : "");
	return df_cs(state.title);
}

static dd_string ops_status(df_view_state* s)
{
	(void)s;
	return df_cs(state.status);
}

static df_view_progress ops_progress(df_view_state* s)
{
	(void)s;
	return state.progress;
}

static bool ops_drop_paths(df_view_state* s, dd_view_string paths, ld_pointf at)
{
	(void)s;
	const bool over_strip = rectf_contains(state.timeline_bounds, at);
	const size_t insert_at = over_strip ? (size_t)timeline_drop_index(at)
	                                    : df_movie_project_size(df_app_movie_view_state()->project);
	return movie_view_apply_paths(paths, insert_at, false);
}

static const df_view_bars* ops_bars(df_view_state* s)
{
	(void)s;
	const df_bar_entry bottom[7] = {
		df_bar_cmd(DF_CMD_TOOL_MOVIE_ADD),    df_bar_cmd(DF_CMD_TOOL_MOVIE_ADD_TEXT),
		df_bar_cmd(DF_CMD_TOOL_MOVIE_REMOVE), df_bar_cmd(DF_CMD_TOOL_MOVIE_RELINK),
		df_bar_cmd(DF_CMD_TOOL_MOVIE_OPEN),   df_bar_cmd(DF_CMD_TOOL_MOVIE_SAVE),
		df_bar_cmd(DF_CMD_TOOL_MOVIE_RENDER),
	};
	state.cached_bars = df_task_view_bars((df_bar_entry_view){bottom, 7});
	return &state.cached_bars;
}

static const df_view_menu* ops_context_menu(df_view_state* s, ld_pointf at)
{
	(void)s;
	if (rectf_contains(state.timeline_bounds, at))
	{
		const int32_t idx = timeline_hit(at);
		if (idx >= 0 && !df_movie_project_is_selected(df_app_movie_view_state()->project, (size_t)idx))
		{
			movie_view_stop_playback();
			movie_view_select_clip((size_t)idx, false, false);
		}
		memset(&state.cached_menu, 0, sizeof state.cached_menu);
		const uint32_t list[7] = {
			DF_CMD_TOOL_MOVIE_SEND_TO_END, DF_CMD_TOOL_MOVIE_REMOVE, DF_CMD_TOOL_MOVIE_RELINK,   0,
			DF_CMD_TOOL_MOVIE_SELECT_ALL,  DF_CMD_TOOL_MOVIE_ADD,    DF_CMD_TOOL_MOVIE_ADD_TEXT,
		};
		memcpy(state.cached_menu.list, list, sizeof list);
		state.cached_menu.list_count = 7;
		return &state.cached_menu;
	}
	state.cached_menu = df_view_default_context_menu(ops_bars(s));
	return &state.cached_menu;
}

static bool ops_key_down(df_view_state* s, uint16_t key, uint16_t mods)
{
	(void)s;
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_project* project = mvs->project;
	const bool primary = (mods & UI_MOD_CTRL) != 0;
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	if (key == UI_KEY_SPACE && primary && !shift)
	{
		if (project != NULL && !df_movie_project_is_empty(project))
		{
			movie_view_stop_playback();
			movie_view_select_clip(df_movie_project_current(project), false, true);
		}
		return true;
	}
	if (key == UI_KEY_SPACE)
	{
		movie_view_toggle_play_internal();
		return true;
	}
	if (key == UI_KEY_DELETE)
	{
		df_movie_view_remove_current();
		return true;
	}
	if ((key == UI_KEY_LEFT || key == UI_KEY_RIGHT) && !primary && !shift && (mods & UI_MOD_ALT) == 0)
	{
		movie_view_step_clip(key == UI_KEY_RIGHT);
		return true;
	}
	if (project != NULL && !df_movie_project_is_empty(project))
	{
		const int32_t cur = (int32_t)df_movie_project_current(project);
		const int32_t total = (int32_t)df_movie_project_size(project);
		const int32_t page = timeline_clips_in_view() - 1 > 1 ? timeline_clips_in_view() - 1 : 1;
		int32_t to = -1;
		if (key == UI_KEY_LEFT)
		{
			to = cur > 0 ? cur - 1 : 0;
		}
		else if (key == UI_KEY_RIGHT)
		{
			to = cur + 1 < total ? cur + 1 : total - 1;
		}
		else if (key == UI_KEY_PAGE_UP)
		{
			to = cur - page > 0 ? cur - page : 0;
		}
		else if (key == UI_KEY_PAGE_DOWN)
		{
			to = cur + page < total ? cur + page : total - 1;
		}
		else if (key == UI_KEY_HOME)
		{
			to = 0;
		}
		else if (key == UI_KEY_END)
		{
			to = total - 1;
		}
		if (to >= 0)
		{
			movie_view_stop_playback();
			if (primary && !shift)
			{
				movie_view_set_focus((size_t)to);
			}
			else
			{
				movie_view_select_clip((size_t)to, shift, primary);
			}
			return true;
		}
	}
	if (key == 'Z' && primary)
	{
		df_movie_view_undo();
		return true;
	}
	return false;
}

static void movie_view_move_selection(size_t to)
{
	if (state.progress.shown)
	{
		return;
	}
	df_movie_project* project = df_app_movie_view_state()->project;
	const uint64_t before = df_movie_project_edit_revision(project);
	const dd_status st = df_movie_project_move_selection(project, to);
	if (st != DD_OK)
	{
		df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(st), NULL, NULL);
		return;
	}
	if (before != df_movie_project_edit_revision(project))
	{
		movie_view_stop_playback();
		timeline_reveal(df_movie_project_current(project));
		movie_view_read_document();
		movie_view_rewind_clip_player();
		movie_view_show_focused_clip();
		movie_view_changed(true);
	}
}

static uint32_t handle_main_canvas_pointer(const ui_input* in)
{
	const ld_pointf at = in->at;
	if (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_LEAVE || in->kind == UI_IN_CAPTURE_LOST ||
	    in->kind == UI_IN_POINTER_UP)
	{
		const bool hot = (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_UP) &&
		                 rectf_contains(state.splitter_bounds, at);
		if (state.splitter_hot != hot)
		{
			state.splitter_hot = hot;
			movie_view_invalidate_canvas();
		}
		state.block.movie_canvas.cursor = hot || (state.splitter_tracking && in->kind == UI_IN_POINTER_MOVE)
		                                      ? UI_CURSOR_SIZE_V
		                                      : UI_CURSOR_ARROW;
	}
	if (in->kind == UI_IN_WHEEL)
	{
		if (rectf_contains(state.timeline_bounds, at))
		{
			const float delta = in->delta.y != 0.0f ? in->delta.y : in->delta.x;
			timeline_set_scroll(state.timeline_scroll +
			                    delta * 40.0f * (state.timeline_tile_cx / (float)DF_TIMELINE_TILE_CX));
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
	{
		if (rectf_contains(state.splitter_bounds, at))
		{
			state.splitter_tracking = true;
			return UI_DONE;
		}
		if (rectf_contains(state.prev_bounds, at))
		{
			state.transport_btn_pressed = 1;
			return UI_DONE;
		}
		if (rectf_contains(state.play_bounds, at))
		{
			state.transport_btn_pressed = 2;
			return UI_DONE;
		}
		if (rectf_contains(state.next_bounds, at))
		{
			state.transport_btn_pressed = 3;
			return UI_DONE;
		}
		if (rectf_contains(state.scrubber_bounds, at) && movie_duration_now() > 0.0)
		{
			state.scrubber_held = true;
			state.scrubber_press_playhead = df_app_movie_view_state()->playhead;
			const float w = state.scrubber_bounds.width;
			const double frac = w > 0.0f ? df_clamp_f64((double)(at.x - state.scrubber_bounds.x) / (double)w, 0.0, 1.0)
			                             : 0.0;
			movie_view_seek(frac * movie_duration_now());
			return UI_DONE;
		}
		if (timeline_can_scroll() && rectf_contains(timeline_scrollbar_row(), at))
		{
			state.scrollbar_tracking = true;
			const ld_rectf thumb = timeline_scrollbar_thumb_bounds();
			state.scrollbar_grab_offset = (at.x >= thumb.x && at.x <= thumb.x + thumb.width) ? (at.x - thumb.x)
			                                                                                 : (thumb.width * 0.5f);
			timeline_scrollbar_to(at.x - state.scrollbar_grab_offset);
			return UI_DONE;
		}
		if (rectf_contains(state.timeline_bounds, at))
		{
			const int32_t idx = timeline_hit(at);
			state.timeline_held = true;
			state.timeline_pressed_index = idx;
			state.timeline_drag_start = at;
			state.timeline_collapse_on_release = false;
			if (idx >= 0)
			{
				movie_view_stop_playback();
				const df_movie_project* project = df_app_movie_view_state()->project;
				const bool primary = (in->mods & UI_MOD_CTRL) != 0;
				const bool shift = (in->mods & UI_MOD_SHIFT) != 0;
				if (!primary && !shift && df_movie_project_is_selected(project, (size_t)idx) &&
				    df_movie_project_selected(project).len > 1)
				{
					state.timeline_collapse_on_release = true;
					movie_view_set_focus((size_t)idx);
				}
				else
				{
					movie_view_select_clip((size_t)idx, shift, primary);
				}
			}
			return UI_DONE;
		}
	}
	else if (in->kind == UI_IN_POINTER_MOVE)
	{
		if (state.splitter_tracking)
		{
			const float avail = state.extent.height > state.splitter_height
			                        ? state.extent.height - state.splitter_height
			                        : 0.0f;
			if (avail > 0.0f)
			{
				const float lo = state.splitter_min_strip < avail / 3.0f ? state.splitter_min_strip : avail / 3.0f;
				float hi = avail * 0.6f < avail - state.splitter_min_above ? avail * 0.6f
				                                                           : avail - state.splitter_min_above;
				if (hi < lo)
				{
					hi = lo;
				}
				const float strip_cy = df_clamp_f32(state.splitter_outer_bottom - at.y - state.splitter_height * 0.5f,
				                                    lo, hi);
				const int32_t pos = df_max_i32(1, (int32_t)lroundf(strip_cy * (float)DF_VIEW_SPLITTER_MAX / avail));
				if (df_setting()->strip_splitter_pos != pos)
				{
					df_setting()->strip_splitter_pos = pos;
					movie_view_invalidate_canvas();
				}
			}
			return UI_DONE;
		}
		if (state.scrubber_held)
		{
			const float w = state.scrubber_bounds.width;
			const double frac = w > 0.0f ? df_clamp_f64((double)(at.x - state.scrubber_bounds.x) / (double)w, 0.0, 1.0)
			                             : 0.0;
			movie_view_seek(frac * movie_duration_now());
			return UI_DONE;
		}
		if (state.scrollbar_tracking)
		{
			timeline_scrollbar_to(at.x - state.scrollbar_grab_offset);
			return UI_DONE;
		}
		if (state.timeline_held && state.timeline_pressed_index >= 0 && !state.progress.shown)
		{
			if (state.drag_from >= 0 || fabsf(at.x - state.timeline_drag_start.x) >= 6.0f)
			{
				state.timeline_collapse_on_release = false;
				state.drag_from = state.timeline_pressed_index;
				state.drag_loc = at;
				timeline_edge_scroll();
				state.drag_to = timeline_drop_index(at);
				movie_view_invalidate_canvas();
			}
			return UI_DONE;
		}
	}
	else if ((in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT) || in->kind == UI_IN_CAPTURE_LOST)
	{
		if (state.splitter_tracking)
		{
			state.splitter_tracking = false;
			df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
			movie_view_invalidate_canvas();
			return UI_DONE;
		}
		if (state.transport_btn_pressed != 0)
		{
			const int32_t btn = state.transport_btn_pressed;
			state.transport_btn_pressed = 0;
			if (in->kind == UI_IN_POINTER_UP)
			{
				if (btn == 1 && rectf_contains(state.prev_bounds, at))
				{
					movie_view_step_clip(false);
				}
				else if (btn == 2 && rectf_contains(state.play_bounds, at))
				{
					movie_view_toggle_play_internal();
				}
				else if (btn == 3 && rectf_contains(state.next_bounds, at))
				{
					movie_view_step_clip(true);
				}
			}
			return UI_DONE;
		}
		if (state.scrubber_held)
		{
			state.scrubber_held = false;
			return UI_DONE;
		}
		if (state.scrollbar_tracking)
		{
			state.scrollbar_tracking = false;
			return UI_DONE;
		}
		if (state.timeline_held)
		{
			if (in->kind == UI_IN_POINTER_UP && timeline_is_dragging())
			{
				movie_view_move_selection((size_t)state.drag_to);
			}
			else if (in->kind == UI_IN_POINTER_UP && state.timeline_collapse_on_release &&
			         state.timeline_pressed_index >= 0)
			{
				movie_view_select_clip((size_t)state.timeline_pressed_index, false, false);
			}
			timeline_end_drag();
			state.timeline_held = false;
			state.timeline_collapse_on_release = false;
			state.timeline_pressed_index = -1;
			movie_view_invalidate_canvas();
			return UI_DONE;
		}
	}
	return UI_DEFAULT;
}

static uint32_t handle_trim_canvas_pointer(const ui_input* in)
{
	const ld_pointf at = in->at;
	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
	{
		if (trim_can_play() && rectf_contains(trim_play_bounds(state.trim_bounds), at))
		{
			state.trim_btn_pressed = 1;
			return UI_DONE;
		}
		if (trim_can_reset() && rectf_contains(trim_reset_bounds(state.trim_bounds), at))
		{
			state.trim_btn_pressed = 2;
			return UI_DONE;
		}
		const int32_t h = trim_hit_handle(at, state.trim_bounds);
		if (h >= 0)
		{
			const df_movie_project* project = df_app_movie_view_state()->project;
			const df_movie_clip* clip = df_movie_project_current_clip(project);
			if (clip)
			{
				state.trim_last_handle = h;
				state.trim_tracking = h;
				state.trim_held = true;
				state.trim_clip_index = df_movie_project_current(project);
				state.trim_clip_path = clip->path;
				state.trim_press_x = at.x;
				state.trim_press_time = h == 0 ? state.trim_start : state.trim_end;
				movie_view_stop_playback();
				state.has_preview_override = true;
				state.preview_override = h == 0 ? state.trim_start
				                                : df_movie_last_kept_frame_time(clip, state.trim_start, state.trim_end);
				movie_view_invalidate_canvas();
				movie_view_invalidate_controls();
				return UI_DONE;
			}
		}
	}
	else if (in->kind == UI_IN_POINTER_MOVE && state.trim_held)
	{
		const ld_rectf track = trim_track_bounds(state.trim_bounds);
		const float tw = track.width;
		if (tw > 0.0f && state.trim_limit > 0.0)
		{
			const double t = df_clamp_f64(state.trim_press_time +
			                                  ((double)(at.x - state.trim_press_x) / (double)tw) * state.trim_limit,
			                              0.0, state.trim_limit);
			if (state.trim_tracking == 0)
			{
				state.trim_start = t < state.trim_end - 0.1 ? t : state.trim_end - 0.1;
			}
			else
			{
				state.trim_end = t > state.trim_start + 0.1 ? t : state.trim_start + 0.1;
			}
			const df_movie_clip* clip = df_movie_project_current_clip(df_app_movie_view_state()->project);
			if (clip)
			{
				state.has_preview_override = true;
				state.preview_override = state.trim_tracking == 0
				                             ? state.trim_start
				                             : df_movie_last_kept_frame_time(clip, state.trim_start, state.trim_end);
				movie_view_invalidate_canvas();
				movie_view_invalidate_controls();
			}
		}
		return UI_DONE;
	}
	else if ((in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT) || in->kind == UI_IN_CAPTURE_LOST)
	{
		if (state.trim_btn_pressed != 0)
		{
			const int32_t btn = state.trim_btn_pressed;
			state.trim_btn_pressed = 0;
			if (in->kind == UI_IN_POINTER_UP)
			{
				if (btn == 1 && rectf_contains(trim_play_bounds(state.trim_bounds), at))
				{
					movie_view_toggle_play_clip();
				}
				else if (btn == 2 && rectf_contains(trim_reset_bounds(state.trim_bounds), at))
				{
					movie_view_reset_trim();
				}
			}
			return UI_DONE;
		}
		if (state.trim_held)
		{
			state.trim_held = false;
			state.trim_tracking = -1;
			const df_movie_project* project = df_app_movie_view_state()->project;
			const df_movie_clip* clip = df_movie_project_current_clip(project);
			if (in->kind == UI_IN_POINTER_UP && clip && df_movie_project_current(project) == state.trim_clip_index &&
			    dd_string_eq(clip->path, state.trim_clip_path))
			{
				movie_view_trim_current(state.trim_start, state.trim_end);
			}
			else
			{
				state.has_preview_override = false;
				movie_view_changed(false);
			}
			return UI_DONE;
		}
	}
	return UI_DEFAULT;
}

static uint32_t handle_song_canvas_pointer(const ui_input* in)
{
	const df_movie_clip* clip = df_movie_project_current_clip(df_app_movie_view_state()->project);
	if (!clip)
	{
		return UI_DEFAULT;
	}
	const ld_pointf at = in->at;
	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
	{
		state.song_pressed_target = 0;
		for (size_t i = 0; i < state.song_parts.chip_count; ++i)
		{
			if (rectf_contains(state.song_parts.chips[i], at))
			{
				state.song_pressed_target = (int32_t)i + 1;
				return UI_DONE;
			}
		}
		if (rectf_contains(state.song_parts.previous, at))
		{
			state.song_pressed_target = clip->song > 1 ? clip->song - 1 : 1;
			return UI_DONE;
		}
		if (rectf_contains(state.song_parts.next, at))
		{
			state.song_pressed_target = clip->song < clip->songs ? clip->song + 1 : clip->songs;
			return UI_DONE;
		}
	}
	else if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT && state.song_pressed_target > 0)
	{
		const int32_t song = state.song_pressed_target;
		state.song_pressed_target = 0;
		movie_view_choose_song(song);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static uint32_t handle_movie_posted(const ui_posted* posted)
{
	if (posted->generation != state.block.view.generation || posted->payload.len < sizeof(pf_paths_block))
	{
		return UI_DEFAULT;
	}
	const pf_paths_block* blk = (const pf_paths_block*)posted->payload.p;
	if ((blk->flags & PF_PATHS_CANCELLED) != 0 || blk->kind != PF_PATHS_FILES || blk->items.count == 0)
	{
		if (posted->token == DF_MOVIE_DLG_SAVE_PROJECT)
		{
			state.after_save_kind = DF_AFTER_SAVE_NONE;
			state.after_save_load_path = (dd_string){0};
		}
		return UI_DONE;
	}

	const dd_string first = pf_paths_at(blk, 0);
	if (first.len == 0)
	{
		return UI_DONE;
	}

	if (posted->token == DF_MOVIE_DLG_ADD_FILES)
	{
		df_array paths;
		df_array_init(&paths, sizeof(dd_string));
		const dd_status st = df_array_reserve(&paths, blk->items.count);
		if (st != DD_OK)
		{
			df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(st), NULL, NULL);
			return UI_DONE;
		}
		for (uint32_t i = 0; i < blk->items.count; ++i)
		{
			const dd_string p = pf_paths_at(blk, i);
			if (p.len > 0)
			{
				dd_string* slot = (dd_string*)df_array_push(&paths);
				*slot = p;
			}
		}
		movie_view_apply_paths((dd_view_string){(const dd_string*)paths.p, paths.count},
		                       df_movie_project_size(df_app_movie_view_state()->project), false);
		df_array_free(&paths);
		return UI_DONE;
	}
	if (posted->token == DF_MOVIE_DLG_OPEN_PROJECT)
	{
		movie_view_load_project(first, false);
		return UI_DONE;
	}
	if (posted->token == DF_MOVIE_DLG_SAVE_PROJECT)
	{
		save_project_start_to(first);
		return UI_DONE;
	}
	if (posted->token == DF_MOVIE_DLG_RELINK)
	{
		relink_start_in_folder(first);
		return UI_DONE;
	}
	if (posted->token == DF_MOVIE_DLG_RENDER_MOVIE)
	{
		render_movie_start_to(first);
		return UI_DONE;
	}
	if (posted->token == DF_MOVIE_DLG_RENDER_SHORTS)
	{
		render_shorts_start_in_folder(first);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static uint32_t movie_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_MOVIE))
	{
		return UI_DONE;
	}
	(void)app;
	(void)view;
	if (state.progress.shown && (e->type == UI_EV_CHANGE || e->type == UI_EV_TOGGLE || e->type == UI_EV_COMMIT ||
	                             (e->type == UI_EV_POINTER && (e->id == ID_TRIM_CANVAS || e->id == ID_SONG_CANVAS))))
	{
		return UI_DONE;
	}

	switch ((ui_event_type)e->type)
	{
	case UI_EV_OPENED:
		state.block.movie_canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_STEP |
		                                 UI_CANVAS_SNAPSHOT;
		state.block.trim_canvas.wants = UI_CANVAS_POINTER;
		state.block.song_canvas.wants = UI_CANVAS_POINTER;
		return UI_DONE;

	case UI_EV_CLOSED: ops_deactivate(df_view_state_instance()); return UI_DONE;

	case UI_EV_PAINT:
	{
		const ui_theme* wt = df_frame_window() ? ui_window_tables(df_frame_window())->theme : NULL;
		ui_theme theme;
		if (wt)
		{
			theme = *wt;
		}
		else
		{
			ui_theme_defaults(true, &theme);
		}
		if (e->id == ID_MOVIE_CANVAS)
		{
			movie_view_paint_canvas(&e->in.paint, &theme);
			return UI_DONE;
		}
		if (e->id == ID_TRIM_CANVAS)
		{
			const draw_font font = movie_ui_font(&e->in.paint, &theme, false);
			const draw_font icon_font = movie_icon_font(&e->in.paint, &theme, 14.0f);
			trim_paint(&e->in.paint, &theme, font, icon_font);
			return UI_DONE;
		}
		if (e->id == ID_SONG_CANVAS)
		{
			const draw_font font = movie_ui_font(&e->in.paint, &theme, false);
			song_paint(&e->in.paint, &theme, font);
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	case UI_EV_POINTER:
		if (e->id == ID_MOVIE_CANVAS)
		{
			return handle_main_canvas_pointer(&e->in.input);
		}
		if (e->id == ID_TRIM_CANVAS)
		{
			return handle_trim_canvas_pointer(&e->in.input);
		}
		if (e->id == ID_SONG_CANVAS)
		{
			return handle_song_canvas_pointer(&e->in.input);
		}
		return UI_DEFAULT;

	case UI_EV_STEP:
		if (e->id == ID_MOVIE_CANVAS)
		{
			movie_view_tick();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_TOGGLE:
		if (e->id == ID_SHORT_CHECK)
		{
			df_app_movie_view_state()->youtube_short = e->in.value != 0;
			movie_view_short_changed();
			return UI_DONE;
		}
		if (e->id == ID_STABILIZE_CHECK)
		{
			df_app_movie_view_state()->stabilize = e->in.value != 0;
			movie_view_stabilize_changed();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CHANGE:
		if (e->id == ID_HOLD_SLIDER || e->id == ID_HOLD_VALUE)
		{
			const double tenths = e->id == ID_HOLD_VALUE ? e->in.number * 10.0 : e->in.number;
			df_app_movie_view_state()->hold_tenths = df_clamp_i32((int32_t)llround(tenths), 1, 600);
			movie_view_hold_changed(DF_MOVIE_EDIT_HOLD);
			return UI_DONE;
		}
		if (e->id == ID_TEXT_EDIT && !state.suppress_text_change)
		{
			df_text_copy(dd_slice_of(df_app_movie_view_state()->item_text, sizeof df_app_movie_view_state()->item_text),
			             e->in.text);
			movie_view_text_changed();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_COMMIT:
		if (e->id == ID_HOLD_SLIDER || e->id == ID_HOLD_VALUE)
		{
			df_movie_project_end_edit_group(df_app_movie_view_state()->project);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PRESS:
		if (e->id == ID_SHORTS_BUTTON)
		{
			df_movie_view_render_shorts();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_POSTED: return handle_movie_posted(&e->in.posted);

	case UI_EV_KEY:
		if (e->in.input.kind == UI_IN_KEY_DOWN && e->in.input.key == UI_KEY_ESCAPE)
		{
			if (state.scrubber_held)
			{
				state.scrubber_held = false;
				movie_view_seek(state.scrubber_press_playhead);
				return UI_DONE;
			}
			if (state.trim_held)
			{
				state.trim_held = false;
				state.trim_tracking = -1;
				state.has_preview_override = false;
				movie_view_changed(false);
				return UI_DONE;
			}
			if (timeline_is_dragging())
			{
				timeline_end_drag();
				state.timeline_held = false;
				state.timeline_collapse_on_release = false;
				movie_view_invalidate_canvas();
				return UI_DONE;
			}
		}
		return df_frame_common_event(view, e, reply);

	case UI_Q_DROP:
		if (e->id == ID_MOVIE_CANVAS)
		{
			bool any = false;
			for (size_t i = 0; i < e->in.drop.paths.len; ++i)
			{
				if (df_is_movie_source(df_files_file_type_from_name(e->in.drop.paths.p[i])))
				{
					any = true;
					break;
				}
			}
			const bool accepted = any && !state.progress.shown;
			const bool over_strip = accepted && rectf_contains(state.timeline_bounds, e->in.drop.at);
			if (over_strip)
			{
				state.has_external_drop = true;
				state.external_drop_to = timeline_drop_index(e->in.drop.at);
				movie_view_invalidate_canvas();
			}
			else if (state.has_external_drop)
			{
				state.has_external_drop = false;
				movie_view_invalidate_canvas();
			}
			ui_reply_effect(reply, accepted ? UI_EFFECT_COPY : UI_EFFECT_NONE);
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_EV_DROP:
		if (e->id == ID_MOVIE_CANVAS)
		{
			state.has_external_drop = false;
			const bool ok = ops_drop_paths(df_view_state_instance(), e->in.drop.paths, e->in.drop.at);
			ui_reply_effect(reply, ok ? UI_EFFECT_COPY : UI_EFFECT_NONE);
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_Q_SNAPSHOT:
		if (e->id == ID_MOVIE_CANVAS)
		{
			const df_movie_clip_view clips = df_movie_project_clips(df_app_movie_view_state()->project);
			const ui_access_node prev_node = {.key = 1,
			                                  .role = UI_ROLE_BUTTON,
			                                  .name = df_cs("Previous"),
			                                  .bounds = state.prev_bounds,
			                                  .parent = UINT32_MAX};
			const ui_access_node play_node = {.key = 2,
			                                  .role = UI_ROLE_BUTTON,
			                                  .name = df_cs("Play"),
			                                  .bounds = state.play_bounds,
			                                  .parent = UINT32_MAX};
			const ui_access_node next_node = {.key = 3,
			                                  .role = UI_ROLE_BUTTON,
			                                  .name = df_cs("Next"),
			                                  .bounds = state.next_bounds,
			                                  .parent = UINT32_MAX};
			ui_reply_node(reply, &prev_node);
			ui_reply_node(reply, &play_node);
			ui_reply_node(reply, &next_node);
			for (size_t i = 0; i < clips.len; ++i)
			{
				const ld_rectf tile = timeline_tile_bounds(i, state.timeline_bounds);
				const uint64_t st = df_movie_project_is_selected(df_app_movie_view_state()->project, i)
				                        ? UI_STATE_SELECTED
				                        : 0;
				const dd_string name = clips.p[i].is_text ? df_tt(DF_T_MOVIE_SCREEN_TITLE)
				                                          : sys_path_file_name(clips.p[i].path);
				const ui_access_node n = {.key = 100 + (uint64_t)i,
				                          .state = st,
				                          .name = name,
				                          .bounds = tile,
				                          .role = UI_ROLE_LIST_ITEM,
				                          .parent = UINT32_MAX};
				ui_reply_node(reply, &n);
			}
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_EV_COMMAND:
	case UI_EV_SELECT:
	case UI_EV_OPEN:
	case UI_EV_EXPAND:
	case UI_EV_COLLAPSE:
	case UI_EV_RENAME:
	case UI_EV_CONTEXT:
	case UI_EV_RANGE:
	case UI_EV_CLOSE:
	case UI_EV_MOVE:
	case UI_EV_SORT:
	case UI_EV_COLUMN_RESIZE:
	case UI_EV_LINK:
	case UI_EV_VIEW:
	case UI_Q_PICTURE:
	case UI_Q_TOOLTIP:
	case UI_Q_MENU:
	case UI_Q_COMPLETIONS:
	case UI_Q_WHY:
	case UI_Q_DRAG:
	case UI_Q_CLOSE:
	case UI_Q_LINE:
	case UI_Q_VALIDATE:
	case UI_Q_CELL:
	case UI_EV_TEXT:
	case UI_EV_RESIZED:
	case UI_EV_FOCUS:
	case UI_EV_THEME:
	case UI_EV_SCALE:
	case UI_EV_TIMER:
	case UI_Q_CODE_LINK:
	case UI_EV_CODE_LINK_HOVER:
	case UI_EV_CANCEL: break;
	}

	return df_frame_common_event(view, e, reply);
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

const df_view_ops df_view_movie_ops = {
	.type = DF_VIEW_TYPE_MOVIE,
	.view = ops_view,
	.fn = movie_view_fn,
	.activate = ops_activate,
	.deactivate = ops_deactivate,
	.refresh = ops_refresh,
	.can_exit = ops_can_exit,
	.confirm_exit = ops_confirm_exit,
	.escape = ops_escape,
	.exit = ops_exit,
	.cancel_operation = ops_cancel_operation,
	.operation_name = ops_operation_name,
	.title = ops_title,
	.status = ops_status,
	.progress = ops_progress,
	.drop_paths = ops_drop_paths,
	.bars = ops_bars,
	.context_menu = ops_context_menu,
	.key_down = ops_key_down,
};

void df_movie_view_focus_timeline(void)
{
	ui_focus(&state.block.view, ID_MOVIE_CANVAS);
}

void df_movie_view_add_items(const df_item_set* items)
{
	df_array paths;
	movie_collect_media_paths(items, &paths);
	movie_view_apply_paths((dd_view_string){(const dd_string*)paths.p, paths.count},
	                       df_movie_project_size(df_app_movie_view_state()->project), false);
	df_array_free(&paths);
}

void df_movie_view_add_files(void)
{
	if (state.progress.shown)
	{
		return;
	}
	char pat_buf[DF_MESSAGE_CAP];
	const dd_string pats = movie_source_patterns(dd_slice_of(pat_buf, sizeof pat_buf));
	const pf_file_filter filters[1] = {{df_tt(DF_T_MOVIE_MEDIA_FILES), pats}};
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_OPEN,
		.flags = PF_DIALOG_MULTIPLE,
		.window = DF_WINDOW_MAIN,
		.view = &state.block.view,
		.token = DF_MOVIE_DLG_ADD_FILES,
		.generation = state.block.view.generation,
		.title = df_tt(DF_T_COMMAND_MOVIE_ADD),
		.filters = {filters, 1},
	};
	pf_file_dialog_show(&dlg);
}

void df_movie_view_add_text_screen(void)
{
	if (state.progress.shown)
	{
		return;
	}
	df_movie_view_state* mvs = df_app_movie_view_state();
	const size_t at = df_movie_project_is_empty(mvs->project) ? 0 : df_movie_project_current(mvs->project) + 1;
	movie_view_stop_playback();
	const df_movie_clip scr = df_make_movie_text((dd_string){0}, DF_MOVIE_SCREEN_SECONDS);
	const dd_status st = df_movie_project_insert(mvs->project, at, &scr);
	if (st != DD_OK)
	{
		df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(st), NULL, NULL);
		return;
	}
	timeline_reveal(df_movie_project_current(mvs->project));
	movie_view_read_document();
	movie_view_rewind_clip_player();
	movie_view_show_focused_clip();
	movie_view_changed(true);
	if (ui_view_shown(&state.block.view))
	{
		ui_focus(&state.block.view, ID_TEXT_EDIT);
	}
}

void df_movie_view_remove_current(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (state.progress.shown || df_movie_project_is_empty(mvs->project))
	{
		return;
	}
	movie_view_stop_playback();
	const dd_status st = df_movie_project_remove_selection(mvs->project);
	if (st != DD_OK)
	{
		df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_MOVIE_TITLE), dd_status_name(st), NULL, NULL);
		return;
	}
	timeline_reveal(df_movie_project_current(mvs->project));
	movie_view_read_document();
	movie_view_rewind_clip_player();
	movie_view_show_focused_clip();
	movie_view_changed(true);
}

void df_movie_view_select_all(void)
{
	df_movie_project_select_all(df_app_movie_view_state()->project);
	movie_view_changed(false);
}

void df_movie_view_send_selection_to_end(void)
{
	movie_view_move_selection(df_movie_project_size(df_app_movie_view_state()->project));
}

void df_movie_view_undo(void)
{
	df_movie_view_state* mvs = df_app_movie_view_state();
	if (state.progress.shown || !df_movie_project_can_undo(mvs->project))
	{
		return;
	}
	movie_view_stop_playback();
	df_movie_project_undo(mvs->project);
	timeline_reveal(df_movie_project_current(mvs->project));
	movie_view_probe_clips();
	movie_view_read_document();
	movie_view_rewind_clip_player();
	movie_view_show_focused_clip();
	movie_view_changed(true);
}

void df_movie_view_open_project(void)
{
	if (state.progress.shown || state.project_io_active)
	{
		return;
	}
	pf_file_filter filters[1];
	char pat_buf[16];
	df_movie_project_filters(filters, pat_buf);
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_OPEN,
		.window = DF_WINDOW_MAIN,
		.view = &state.block.view,
		.token = DF_MOVIE_DLG_OPEN_PROJECT,
		.generation = state.block.view.generation,
		.title = df_tt(DF_T_COMMAND_MOVIE_OPEN),
		.filters = {filters, 1},
	};
	pf_file_dialog_show(&dlg);
}

void df_movie_view_save_project(void)
{
	movie_view_save_project_with_after(DF_AFTER_SAVE_NONE, (dd_string){0});
}

void df_movie_view_relink_missing(void)
{
	if (state.progress.shown || state.project_io_active || !df_movie_view_has_missing_clips())
	{
		return;
	}
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_FOLDER,
		.window = DF_WINDOW_MAIN,
		.view = &state.block.view,
		.token = DF_MOVIE_DLG_RELINK,
		.generation = state.block.view.generation,
		.title = df_tt(DF_T_COMMAND_MOVIE_RELINK),
	};
	pf_file_dialog_show(&dlg);
}

void df_movie_view_render_movie(void)
{
	if (!df_movie_view_can_render())
	{
		return;
	}
	const df_movie_view_state* mvs = df_app_movie_view_state();
	const dd_string cur = df_movie_project_path(mvs->project);
	char folder_buf[DF_PATH_CAP];
	char name_buf[DF_NAME_CAP];
	dd_string folder = {0};
	dd_string name = {0};
	if (cur.len > 0)
	{
		folder = sys_path_folder(cur);
		const dd_string stem = df_path_stem(cur);
		snprintf(name_buf, sizeof name_buf, "%.*s.mp4", (int)stem.len, stem.p ? (const char*)stem.p : "");
		name = df_cs(name_buf);
	}
	else
	{
		folder = movie_videos_folder(dd_slice_of(folder_buf, sizeof folder_buf));
		snprintf(name_buf, sizeof name_buf, "%.*s.mp4", (int)df_tt(DF_T_MOVIE_TITLE).len, df_tt(DF_T_MOVIE_TITLE).p);
		name = df_cs(name_buf);
	}
	const pf_file_filter filters[1] = {{df_tt(DF_T_MOVIE_VIDEO_FILES), df_cs("*.mp4")}};
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_SAVE,
		.flags = PF_DIALOG_OVERWRITE_PROMPT,
		.window = DF_WINDOW_MAIN,
		.view = &state.block.view,
		.token = DF_MOVIE_DLG_RENDER_MOVIE,
		.generation = state.block.view.generation,
		.title = df_tt(DF_T_COMMAND_MOVIE_RENDER),
		.folder = folder,
		.name = name,
		.filters = {filters, 1},
		.extension = df_cs("mp4"),
	};
	pf_file_dialog_show(&dlg);
}

void df_movie_view_render_shorts(void)
{
	if (!df_movie_view_can_render_shorts())
	{
		return;
	}
	const dd_string cur = df_movie_project_path(df_app_movie_view_state()->project);
	char folder_buf[DF_PATH_CAP];
	const dd_string folder = cur.len > 0 ? sys_path_folder(cur)
	                                     : movie_videos_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_FOLDER,
		.window = DF_WINDOW_MAIN,
		.view = &state.block.view,
		.token = DF_MOVIE_DLG_RENDER_SHORTS,
		.generation = state.block.view.generation,
		.title = df_tt(DF_T_MOVIE_RENDER_SHORTS),
		.folder = folder,
	};
	pf_file_dialog_show(&dlg);
}

void df_movie_view_toggle_play(void)
{
	movie_view_toggle_play_internal();
}

void df_movie_view_stop_playback(void)
{
	movie_view_stop_playback();
}

bool df_movie_view_has_clips(void)
{
	return !df_movie_project_is_empty(df_app_movie_view_state()->project);
}

bool df_movie_view_has_unsaved_changes(void)
{
	return df_movie_project_is_modified(df_app_movie_view_state()->project);
}

bool df_movie_view_can_save_project(void)
{
	return df_movie_view_has_clips() || df_movie_view_has_unsaved_changes();
}

bool df_movie_view_has_missing_clips(void)
{
	const df_movie_clip_view clips = df_movie_project_clips(df_app_movie_view_state()->project);
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (df_movie_clip_is_lost(&clips.p[i]))
		{
			return true;
		}
	}
	return false;
}

bool df_movie_view_can_undo(void)
{
	return df_movie_project_can_undo(df_app_movie_view_state()->project);
}

bool df_movie_view_can_render(void)
{
	return !state.project_io_active && !state.progress.shown &&
	       df_movie_project_is_ready_to_render(df_app_movie_view_state()->project);
}

bool df_movie_view_can_render_shorts(void)
{
	const df_movie_project* project = df_app_movie_view_state()->project;
	if (df_movie_project_kind(project) != DF_MOVIE_KIND_YOUTUBE_SHORT || !df_movie_view_can_render())
	{
		return false;
	}
	const df_movie_clip_view clips = df_movie_project_clips(project);
	size_t count = 0;
	for (size_t i = 0; i < clips.len; ++i)
	{
		if (!clips.p[i].is_text)
		{
			count++;
			if (count > 1)
			{
				return true;
			}
		}
	}
	return false;
}

bool df_movie_view_project_io_active(void)
{
	return state.project_io_active;
}

bool df_movie_view_is_playing(void)
{
	return df_movie_view_state_is_playing(df_app_movie_view_state());
}

void df_movie_view_reset(void)
{
	movie_view_retire_source_state();
	movie_view_drop_preview_device();
	df_audio_buffer_free(&state.preview_audio_buffer);
	timeline_clear_textures();
	if (state.trim_in_frame.surface)
	{
		df_image_release(state.trim_in_frame.surface);
	}
	movie_release_texture(&state.trim_in_frame.texture);
	if (state.trim_out_frame.surface)
	{
		df_image_release(state.trim_out_frame.surface);
	}
	movie_release_texture(&state.trim_out_frame.texture);
	df_movie_text_layer_free(&state.caption_layer.drawn);
	movie_release_texture(&state.caption_layer.texture);
	for (size_t i = 0; i < 2; ++i)
	{
		if (state.screens[i].surface)
		{
			df_image_release(state.screens[i].surface);
		}
		movie_release_texture(&state.screens[i].texture);
		if (state.backdrops[i].source)
		{
			df_image_release(state.backdrops[i].source);
		}
		movie_release_texture(&state.backdrops[i].texture);
	}
	df_array_free(&state.sources.cache);
	df_array_free(&state.sources.failed);
	df_array_free(&state.sources.peaks);
	df_array_free(&state.sources.queue);
	df_array_free(&state.strip_textures);
	df_array_free(&state.strip_drawn);
	df_hash_free(&state.probe_retries);

	/* What is in flight is cancelled, and the generations its results carry are left behind, so none lands here. */
	if (state.render_control)
	{
		df_movie_render_control_cancel(&state.render_control->control);
	}
	(void)df_cancel_begin(&state.render_cancel);
	movie_render_control_ref_drop(&state.render_control);
	const df_cancel render_cancel = state.render_cancel;
	const size_t render_generation = state.render_generation + 1;
	const size_t project_io_generation = state.project_io_generation + 1;
	const size_t probe_generation = state.probe_generation + 1;
	const uint64_t view_generation = state.block.view.generation + 1;

	memset(&state, 0, sizeof state);
	state.render_cancel = render_cancel;
	state.render_generation = render_generation;
	state.project_io_generation = project_io_generation;
	state.probe_generation = probe_generation;
	state.block.view.generation = view_generation;
	state.block.view.def = movie_view_def;
	state.block.view.count = sizeof(movie_view_def) / sizeof(movie_view_def[0]);
	state.block.view.size = sizeof(df_movie_view_block);
	state.block.view.name = df_cs("movie");
	state.drag_from = -1;
	state.drag_to = -1;
	state.trim_tracking = -1;
	state.painted_frame = -1;
	for (size_t i = 0; i < DF_AV_MAX_FRAME_SESSIONS; ++i)
	{
		state.preview_sources[i].index = -1;
	}
	df_array_init(&state.sources.cache, sizeof(df_movie_cache_entry));
	df_array_init(&state.sources.failed, sizeof(df_movie_frame_key));
	df_array_init(&state.sources.peaks, sizeof(df_movie_peaks_entry));
	df_array_init(&state.sources.queue, sizeof(df_movie_frame_req));
	df_array_init(&state.strip_textures, sizeof(df_movie_strip_tex));
	df_array_init(&state.strip_drawn, sizeof(df_movie_frame_key));
	df_hash_init(&state.probe_retries);
}

void df_movie_view_render_to_for_tests(dd_string path)
{
	render_movie_start_to(path);
}

void df_view_movie_tick(void)
{
	(void)movie_view_tick();
}
