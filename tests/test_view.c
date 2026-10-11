// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: View-geometry tests. Covers the zoom model (fit, stepping, anchoring, panning and the
// navigator), the item selector / view scroller widgets, the hosts' pointer gestures - the items
// view's drag and the task lists' column dividers among them - the parts the keyboard reaches among
// drawn elements, the Edit view's drafts and where a save of one goes, and the Movie view's pure
// decisions (clip stepping, session retirement, stale completions).

#include "app.h"
#include "app_settings.h"
#include "app_text.h"
#include "av_format.h"
#include "av_player.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/panorama.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "model.h"
#include "model_db.h"
#include "model_display.h"
#include "model_index.h"
#include "model_items.h"
#include "model_movie.h"
#include "model_property.h"
#include "model_zoom.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_controls.h"
#include "ui_elements.h"
#include "ui_panorama.h"
#include "ui_view.h"
#include "view_edit.h"
#include "view_items.h"
#include "view_media.h"
#include "view_movie.h"
#include "view_selector.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Static helpers ------------------------------------------------------------------------------------------ */

static bool expect_zoom_near(dd_test* t, double expected, double actual, const char* message, const char* file,
                             int line)
{
	return df_expect_near(t, expected, actual, 0.000001, message, file, line);
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s/%.*s", (int)folder.len, (const char*)folder.p, (int)name.len,
	                       (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string test_file_path(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return combine_path(folder, name, out);
}

static bool is_windows_os(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static int64_t make_utc_date(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	txt_day fields;
	memset(&fields, 0, sizeof fields);
	fields.year = year;
	fields.month = month;
	fields.day = day;
	fields.hour = hour;
	fields.minute = minute;
	fields.second = second;
	const txt_date d = txt_date_from_day(fields);
	return (int64_t)d.intervals;
}

static df_index_folder* make_single_file_folder(dd_string path, int64_t file_modified, df_item* out_item)
{
	const dd_string folder_path = sys_path_folder(path);
	const dd_string file_name = sys_path_file_name(path);
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (folder == NULL)
	{
		return NULL;
	}
	folder->path = df_intern(folder_path);
	folder->name = df_intern(sys_path_file_name(folder_path));
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0].name = df_interned_of(file_name);
	files[0].ft = df_files_file_type_from_name(df_interned_text(files[0].name));
	files[0].file_created = file_modified;
	files[0].file_modified = file_modified;
	df_item_init_file(out_item, folder, &files[0]);
	return folder;
}

static df_image* make_test_surface(ld_size dimensions, dd_orientation orientation)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRA8, dimensions.width, dimensions.height);
	if (surface != NULL)
	{
		surface->orientation = orientation;
	}
	return surface;
}

static const df_encoded_image* make_valid_test_image(void)
{
	df_files ff;
	(void)df_files_init(&ff);
	df_image* surface = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
	const df_encoded_image* img = surface != NULL ? df_files_surface_to_thumbnail(&ff, surface) : NULL;
	df_image_release(surface);
	df_files_free(&ff);
	return img;
}

static const df_encoded_image* make_corrupt_test_image(void)
{
	static const uint8_t bytes[] = {0xff, 0xd8, 0xff, 0xd9};
	return df_encoded_image_make(dd_view_u8_make(bytes, sizeof bytes), (ld_size){32, 32}, DF_IMAGE_FORMAT_JPEG,
	                             DD_ORIENTATION_TOP_LEFT);
}

/* ---- Movie pure-decision tests ------------------------------------------------------------------------------- */

static void should_decide_when_movie_clip_sessions_are_retired(dd_test* t)
{
	df_expect_bool_eq(t, false, df_should_retire_movie_clip_session_for_stop(DF_MOVIE_PLAYING_NOTHING),
	                  "stopping nothing leaves the clip session alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_retire_movie_clip_session_for_stop(DF_MOVIE_PLAYING_CLIP),
	                  "stopping clip playback retires its session", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_retire_movie_clip_session_for_stop(DF_MOVIE_PLAYING_MOVIE),
	                  "stopping movie playback also releases the clip-player slot", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, df_should_retire_movie_clip_session_for_document_focus_change(false),
	                  "a document operation that cannot change focus need not close the clip session", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_should_retire_movie_clip_session_for_document_focus_change(true),
	                  "removing or replacing the focused clip must close the clip session first", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_rewind_movie_clip_after_document_focus_change(true),
	                  "and then park the new focused clip at its in point", __FILE__, __LINE__);

	const dd_string path = df_intern(is_windows_os() ? df_cs("c:\\movie\\b.mp4") : df_cs("/movie/b.mp4"));
	df_movie_clip clip = df_make_movie_clip(path);
	clip.start = 12.0;
	df_expect_f64_eq(t, 12.0, df_rewound_movie_clip_playhead(&clip), "rewind parks at the focused clip's in point",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_rewound_movie_clip_playhead(NULL), "an empty timeline rewinds to zero", __FILE__,
	                 __LINE__);
}

// A playing movie's preview is composed at the movie's frames, as the render composes them, so its view is
// repainted when the playhead reaches another one rather than on every tick of the display.
static void should_repaint_a_playing_movie_once_a_movie_frame(dd_test* t)
{
	int32_t repaints = 0;
	int64_t painted = -1;

	for (int32_t tick = 0; tick < 60; ++tick)
	{
		const int64_t frame = df_movie_frame_at((double)tick / 60.0, 30);
		if (frame != painted)
		{
			++repaints;
		}
		painted = frame;
	}

	df_expect_i32_eq(t, 30, repaints, "a second of a 60 Hz display repaints a 30 fps movie thirty times", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, df_movie_frame_at(1.0 / 30.0 * 0.999, 30) == 0,
	                  "a playhead short of the next frame is on this one", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_frame_at(1.0 / 30.0 * 1.001, 30) == 1, "and past it is on the next", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_movie_frame_at(-1.0, 30) == 0, "a playhead before the start is on the first frame",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_frame_at(2.5, 0) == 2, "and a rate the project never set counts whole seconds",
	                  __FILE__, __LINE__);
}

// The duration beside the slider was a label. Editing it must change only the focused item, in seconds.
static void should_type_a_movie_duration(dd_test* t)
{
	ui_view* view = df_view_movie_ops.view();
	uint32_t id = 0;
	for (size_t i = 0; i < view->count; ++i)
	{
		if (view->def[i].kind == UI_NUMBER)
		{
			id = view->def[i].id;
		}
	}
	if (!df_expect_bool_eq(t, true, id != 0, "the panel accepts a typed duration", __FILE__, __LINE__))
	{
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_movie_view_state* mvs = df_app_movie_view_state();
	const df_movie_view_state saved = *mvs;
	df_movie_view_state_init(mvs);
	const df_movie_clip screens[] = {df_make_movie_text(df_cs("Title"), 4.25), df_make_movie_text(df_cs("End"), 2.0)};
	if (mvs->project && DD_EXPECT_OK(t, df_movie_project_reset(mvs->project, (df_movie_clip_view){screens, 2},
	                                                           df_string_empty(), DF_MOVIE_KIND_MOVIE)))
	{
		df_movie_view_state_read_from_project(mvs);
		df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MOVIE);
		ui_event e = {.type = UI_EV_CHANGE, .id = id};
		e.in.number = 7.3;
		(void)df_view_movie_ops.fn(&fx->state, view, &e, NULL);
		e.type = UI_EV_COMMIT;
		(void)df_view_movie_ops.fn(&fx->state, view, &e, NULL);
		df_expect_f64_eq(t, 7.3, df_movie_project_current_clip(mvs->project)->end, "typed seconds", __FILE__, __LINE__);
		df_movie_view_undo();
		df_expect_f64_eq(t, 4.25, df_movie_project_current_clip(mvs->project)->end, "undo restores exact length",
		                 __FILE__, __LINE__);
		mvs->playing = DF_MOVIE_PLAYING_MOVIE;
		ui_event key = {.type = UI_EV_KEY,
		                .in.input = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_END, .mods = UI_MOD_CTRL}};
		(void)df_view_movie_ops.fn(&fx->state, view, &key, NULL);
		df_expect_bool_eq(t, true, mvs->playing == DF_MOVIE_PLAYING_NOTHING && mvs->hold_tenths == 20,
		                  "Ctrl+End parks playback without moving the selection", __FILE__, __LINE__);
		df_movie_view_send_selection_to_end();
		df_expect_text_eq(t, screens[0].text, df_cs(mvs->item_text), "the panel follows the moved selection", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, mvs->playhead > 0.0, "the playhead follows the moved title", __FILE__, __LINE__);
		key.in.input.key = UI_KEY_DELETE;
		key.in.input.mods = 0;
		(void)df_view_movie_ops.fn(&fx->state, view, &key, NULL);
		df_expect_size_eq(t, 1, df_movie_project_size(mvs->project), "Delete removes the selection", __FILE__,
		                  __LINE__);
		key.in.input.key = 'Z';
		key.in.input.mods = UI_MOD_CTRL;
		(void)df_view_movie_ops.fn(&fx->state, view, &key, NULL);
		df_expect_size_eq(t, 2, df_movie_project_size(mvs->project), "Ctrl+Z restores it", __FILE__, __LINE__);
		df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	}
	df_movie_view_reset();
	df_movie_view_state_free(mvs);
	*mvs = saved;
	df_test_fixture_destroy(fx);
}

static void should_step_movie_clips_from_the_playhead_while_playing(dd_test* t)
{
	df_movie_clip clips[9];
	const dd_string path = df_intern(is_windows_os() ? df_cs("c:\\movie\\c.mp4") : df_cs("/movie/c.mp4"));

	for (size_t i = 0; i < 9; ++i)
	{
		clips[i] = df_make_movie_clip(path);
		clips[i].start = 0.0;
		clips[i].end = 10.0;
	}

	// Clip i starts at 9i and its crossfade into clip i + 1 runs from 9(i + 1) to 9(i + 1) + 1.
	const df_movie_clip_view clip_view = {clips, 9};
	df_movie_timing timing;
	df_movie_timing_init(&timing);
	(void)df_calc_movie_timing(clip_view, DF_MOVIE_KIND_MOVIE, &timing);
	const dd_view_f64 starts = {(const double*)timing.starts.p, timing.starts.count};
	const size_t focus = 0;

	// Counting from the focus, as the transport used to, makes the first answer 1.
	df_expect_size_eq(t, 7, df_movie_step_target(starts, focus, true, 58.0, true),
	                  "Next while clip 6 plays goes to clip 7, whatever is focused", __FILE__, __LINE__);
	df_expect_size_eq(t, 5, df_movie_step_target(starts, focus, true, 58.0, false), "and Previous to clip 5", __FILE__,
	                  __LINE__);

	// Counting from the clip that dominates the picture -- the outgoing one -- makes these 7: the
	// incoming clip's start is still the outgoing clip at full weight, so Next would land there again.
	df_expect_size_eq(t, 8, df_movie_step_target(starts, focus, true, starts.p[7], true),
	                  "a second Next from the start Next landed on moves on", __FILE__, __LINE__);
	df_expect_size_eq(t, 8, df_movie_step_target(starts, focus, true, starts.p[7] + 0.5, true),
	                  "inside a crossfade the incoming clip is the one playing", __FILE__, __LINE__);

	df_expect_size_eq(t, 8, df_movie_step_target(starts, focus, true, 80.0, true), "Next stops at the last clip",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_movie_step_target(starts, focus, true, 1.0, false), "and Previous at the first",
	                  __FILE__, __LINE__);

	df_expect_size_eq(t, 1, df_movie_step_target(starts, focus, false, 58.0, true),
	                  "stopped, stepping counts from the focus", __FILE__, __LINE__);
	df_expect_size_eq(t, 3, df_movie_step_target(starts, 4, false, 58.0, false), "in both directions", __FILE__,
	                  __LINE__);
	const dd_view_f64 empty = {NULL, 0};
	df_expect_size_eq(t, 4, df_movie_step_target(empty, 4, true, 58.0, true), "an empty timeline leaves the focus",
	                  __FILE__, __LINE__);

	df_movie_timing_free(&timing);
}

static void should_reject_stale_movie_cache_completions_before_state_changes(dd_test* t)
{
	const df_movie_frame_cache_completion_decision stale_frame = df_decide_movie_frame_cache_completion(2, 1, true);
	df_expect_bool_eq(t, false, stale_frame.accept, "a stale frame answer is rejected", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, stale_frame.clear_in_flight, "before it clears the current in-flight latch", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, stale_frame.dispatch_next, "and before it dispatches a current queued request",
	                  __FILE__, __LINE__);

	const df_movie_frame_cache_completion_decision current_frame = df_decide_movie_frame_cache_completion(2, 2, true);
	df_expect_bool_eq(t, true, current_frame.accept, "a current frame answer is accepted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, current_frame.clear_in_flight, "clears its own in-flight latch", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, current_frame.dispatch_next, "and then dispatches the next queued request", __FILE__,
	                  __LINE__);

	const df_movie_frame_cache_completion_decision current_last_frame = df_decide_movie_frame_cache_completion(2, 2,
	                                                                                                           false);
	df_expect_bool_eq(t, true, current_last_frame.clear_in_flight, "a current final answer still clears the latch",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, current_last_frame.dispatch_next, "but has no queue to dispatch", __FILE__, __LINE__);

	const df_movie_peak_completion_decision stale_peak = df_decide_movie_peak_completion(4, 3, true, true);
	df_expect_bool_eq(t, false, stale_peak.accept, "a stale peak answer is rejected", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, stale_peak.clear_pending, "before it releases the new generation's pending scan",
	                  __FILE__, __LINE__);

	const df_movie_peak_completion_decision current_peak = df_decide_movie_peak_completion(4, 4, true, true);
	df_expect_bool_eq(t, true, current_peak.accept, "a current peak answer is accepted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, current_peak.clear_pending, "releases its own pending scan", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, current_peak.store, "and is kept", __FILE__, __LINE__);

	// The level track is drawn for one clip, so moving focus cancels the scan for the last. What a
	// cancelled scan measured is part of a file, and kept it would read as a file with no sound.
	const df_movie_peak_completion_decision cancelled_peak = df_decide_movie_peak_completion(4, 4, true, false);
	df_expect_bool_eq(t, true, cancelled_peak.clear_pending, "a cancelled scan releases the request it answered",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cancelled_peak.store, "but what it measured is not kept", __FILE__, __LINE__);

	const df_movie_peak_completion_decision superseded_peak = df_decide_movie_peak_completion(4, 4, false, true);
	df_expect_bool_eq(t, false, superseded_peak.clear_pending,
	                  "a scan finishing after another was asked for leaves that one", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, superseded_peak.store, "and is kept, having read the whole file", __FILE__, __LINE__);
}

// A paused preview was left on the frame the movie had played on to: the session had once been sent to
// the clip's in point, and that was still remembered, so parking there again sent nothing.
static void should_seek_a_movie_preview_back_to_where_it_was(dd_test* t)
{
	bool has_sought = true;
	double sought = 2.0;

	df_expect_bool_eq(t, false, df_decide_movie_preview_seek(2.0, 2.0, 0.01, &has_sought, &sought),
	                  "a session where it is wanted stays", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, has_sought, "and where it was sent is forgotten once it is there", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_preview_seek(7.0, 2.0, 0.01, &has_sought, &sought),
	                  "parked back at the in point after playing on, it is sent there again", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_decide_movie_preview_seek(7.0, 2.0, 0.01, &has_sought, &sought),
	                  "once, while it is on its way", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_preview_seek(7.0, 4.0, 0.01, &has_sought, &sought),
	                  "a new destination is sought at once", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_decide_movie_preview_seek(4.3, 4.0, 0.5, &has_sought, &sought),
	                  "and while playing, a session a little off its mark walks there rather than seeking", __FILE__,
	                  __LINE__);
}

// The out point is the first instant not kept, so the frame shown for it is the last one before it --
// one of the clip's own frames. A fixed 40 ms step back showed one two frames early at 60 fps.
static void should_show_the_movie_frame_at_a_trim_handle(dd_test* t)
{
	df_movie_clip clip;
	memset(&clip, 0, sizeof clip);
	clip.frame_rate = 60.0;

	df_expect_i32_eq(t, 119, (int32_t)llround(df_movie_last_kept_frame_time(&clip, 0.0, 2.0) * 60.0),
	                 "an out point on a frame's start shows the frame before it", __FILE__, __LINE__);
	df_expect_i32_eq(t, 120, (int32_t)llround(df_movie_last_kept_frame_time(&clip, 0.0, 2.005) * 60.0),
	                 "one inside a frame shows that frame, which the movie keeps part of", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.995, df_movie_last_kept_frame_time(&clip, 1.995, 2.0), "and never one before the in point",
	                 __FILE__, __LINE__);
	df_expect_near(t, 1.0 / 120.0, df_movie_frame_period(&clip) / 2.0, 1e-12,
	               "it is decoded to the nearest frame of the clip's own", __FILE__, __LINE__);

	clip.frame_rate = 0.0;
	df_expect_near(t, 0.04, df_movie_frame_period(&clip), 1e-12, "a clip not yet measured uses the preview's step",
	               __FILE__, __LINE__);
}

// Dragging the out handle to the start of a long clip leaves both handles on one pixel. The in handle
// won every tie, and against an in point of zero it cannot move, so the trim could not be dragged out.
static void should_let_either_movie_trim_handle_be_taken(dd_test* t)
{
	df_expect_i32_eq(t, 0, df_pick_movie_trim_handle(2, 5, false, 1.0, 9.0, 10.0), "the nearer handle is taken",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_pick_movie_trim_handle(5, 2, true, 1.0, 9.0, 10.0), "whichever it is", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1, df_pick_movie_trim_handle(3, 3, true, 0.0, 0.1, 600.0),
	                 "trimmed to the start, the out handle is the one that can move", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_pick_movie_trim_handle(3, 3, false, 599.9, 600.0, 600.0),
	                 "trimmed to the end, the in handle is", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_pick_movie_trim_handle(3, 3, true, 300.0, 300.1, 600.0),
	                 "between, the side of the pointer decides", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_pick_movie_trim_handle(3, 3, false, 300.0, 300.1, 600.0), "either way", __FILE__,
	                 __LINE__);
}

// Play, Pause and Play again before the file had opened adopted the first session and then overwrote it
// without closing it; a clip whose file failed to open left the player "playing" for ever.
static void should_adopt_only_the_movie_clip_session_asked_for(dd_test* t)
{
	df_expect_bool_eq(t, true, df_decide_movie_clip_session(true, true, true) == DF_MOVIE_CLIP_SESSION_ADOPT,
	                  "the session for the latest Play is adopted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_clip_session(true, false, true) == DF_MOVIE_CLIP_SESSION_CLOSE,
	                  "one a later Play replaced is closed, not adopted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_clip_session(true, true, false) == DF_MOVIE_CLIP_SESSION_CLOSE,
	                  "as is one the player stopped wanting", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_clip_session(false, true, true) == DF_MOVIE_CLIP_SESSION_STOP_PLAYING,
	                  "a latest Play that could not open stops the player", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_clip_session(false, false, true) == DF_MOVIE_CLIP_SESSION_IGNORE,
	                  "but a failure nobody is waiting on changes nothing", __FILE__, __LINE__);
}

static void should_bound_movie_probe_retries_for_moving_sources(dd_test* t)
{
	df_expect_bool_eq(t, true, df_decide_movie_changed_probe_action(1, 2) == DF_MOVIE_PROBE_RETRY,
	                  "the first changed-during-probe result is retried", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_changed_probe_action(2, 2) == DF_MOVIE_PROBE_RETRY,
	                  "the last budgeted retry is still retryable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_changed_probe_action(3, 2) == DF_MOVIE_PROBE_MARK_MISSING,
	                  "past the retry budget the clip reaches an explicit unresolved state", __FILE__, __LINE__);

	const dd_string shared = df_intern(is_windows_os() ? df_cs("c:\\movie\\shared.mp4") : df_cs("/movie/shared.mp4"));
	df_movie_probe_result results[3];
	memset(results, 0, sizeof results);
	for (size_t i = 0; i < 3; ++i)
	{
		results[i].path = shared;
		results[i].changed_during_probe = true;
	}

	df_hash retries;
	df_hash_init(&retries);
	const uint64_t shared_key = df_hash_string_nocase(shared);

	df_movie_probe_retry_decision first = df_decide_movie_changed_probe_retries((df_movie_probe_result_view){results,
	                                                                                                         3},
	                                                                            &retries, 2);
	df_expect_size_eq(t, 1, first.retry_paths.count, "one changed source costs one retry, even with several clips",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 0, first.missing_paths.count, "so no shared clip is marked missing on the first movement",
	                  __FILE__, __LINE__);
	uint64_t count = 0;
	df_hash_get(&retries, shared_key, &count);
	df_expect_i32_eq(t, 1, (int32_t)count, "the retry counter is per source probe, not per clip", __FILE__, __LINE__);
	df_movie_probe_retry_decision_free(&first);

	df_movie_probe_retry_decision second = df_decide_movie_changed_probe_retries((df_movie_probe_result_view){results,
	                                                                                                          3},
	                                                                             &retries, 2);
	df_expect_size_eq(t, 1, second.retry_paths.count, "the second source movement is still retryable", __FILE__,
	                  __LINE__);
	df_movie_probe_retry_decision_free(&second);

	df_movie_probe_retry_decision third = df_decide_movie_changed_probe_retries((df_movie_probe_result_view){results,
	                                                                                                         3},
	                                                                            &retries, 2);
	df_expect_size_eq(t, 0, third.retry_paths.count, "the third movement exhausts the budget", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, third.missing_paths.count,
	                  "and records one missing source decision for every matching clip", __FILE__, __LINE__);
	df_movie_probe_retry_decision_free(&third);

	df_expect_bool_eq(t, true, df_should_erase_movie_probe_retry_after_missing(true),
	                  "an exhausted retry entry is erased once the source is recorded missing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_clear_movie_probe_retries_after_document_replace(true),
	                  "a replaced Movie document starts with a fresh probe retry budget", __FILE__, __LINE__);
	df_hash_free(&retries);
}

// A project's clip that runs to the end of its source -- written "-" or "2.5-" -- arrives with no end of
// its own. The probe is what measures its source, so the probe is what must give it the rest of that
// source -- the same rule as a video just added, shared by the view and the command line.
static void should_apply_a_movie_probe_to_the_clip_it_measured(dd_test* t)
{
	const dd_string path = df_intern(is_windows_os() ? df_cs("c:\\movie\\clip.mp4") : df_cs("/movie/clip.mp4"));

	df_movie_probe_result measured;
	memset(&measured, 0, sizeof measured);
	measured.path = path;
	measured.found = true;
	measured.duration = 30.0;
	measured.extent = (ld_size){640, 480};
	measured.frame_rate = 25.0;

	df_movie_clip untrimmed = df_make_movie_clip(path);
	const df_movie_clip whole = df_apply_movie_probe(untrimmed, &measured);
	df_expect_bool_eq(t, true, whole.is_probed && !whole.is_missing, "a measured source is present", __FILE__,
	                  __LINE__);
	df_expect_f64_eq(t, 30.0, whole.end, "a clip with no end runs to the end of its source", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_clip_is_trimmed(&whole), "and is not shown as trimmed", __FILE__, __LINE__);
	df_expect_f64_eq(t, 25.0, whole.frame_rate, "and takes the measured rate", __FILE__, __LINE__);

	df_movie_clip start_only = df_make_movie_clip(path);
	start_only.start = 4.5;
	const df_movie_clip rest = df_apply_movie_probe(start_only, &measured);
	df_expect_f64_eq(t, 4.5, rest.start, "a clip trimmed only at its start keeps its in point", __FILE__, __LINE__);
	df_expect_f64_eq(t, 30.0, rest.end, "and runs to the end of its source", __FILE__, __LINE__);

	df_movie_clip overlong = df_make_movie_clip(path);
	overlong.start = 2.0;
	overlong.end = 50.0;
	const df_movie_clip clamped = df_apply_movie_probe(overlong, &measured);
	df_expect_f64_eq(t, 2.0, clamped.start, "a stored trim keeps its in point", __FILE__, __LINE__);
	df_expect_f64_eq(t, 30.0, clamped.end, "and is clamped to the source it measured", __FILE__, __LINE__);

	df_movie_probe_result gone = measured;
	gone.found = false;
	const df_movie_clip lost = df_apply_movie_probe(overlong, &gone);
	df_expect_bool_eq(t, true, df_movie_clip_is_lost(&lost),
	                  "a source that is not there is lost rather than unexamined", __FILE__, __LINE__);
	df_expect_f64_eq(t, 50.0, lost.end, "and keeps its stored times for a relink", __FILE__, __LINE__);

	df_movie_probe_result still = measured;
	still.is_photo = true;
	still.duration = 0.0;
	df_movie_clip photo = df_make_movie_clip(path);
	const df_movie_clip held = df_apply_movie_probe(photo, &still);
	df_expect_bool_eq(t, true, held.is_photo, "a measured photo is a photo", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, held.end, "and a photo with no hold takes the default one", __FILE__, __LINE__);

	// A source probed afresh -- a relinked file, another of a SID file's tunes -- is heard again rather
	// than judged by what the one before it sounded like.
	df_movie_clip heard = untrimmed;
	heard.sound_checked_at = 0.0;
	heard.sound_is_quiet = true;
	const df_movie_clip afresh = df_apply_movie_probe(heard, &measured);
	df_expect_f64_eq(t, -1.0, afresh.sound_checked_at, "a source probed afresh is heard again", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_clip_has_no_sound(&afresh),
	                  "so a verdict about another source keeps no sound up over it", __FILE__, __LINE__);
}

// Two requests for one frame can both complete. Counting the second store without releasing the
// first leaked bytes until the cache sat permanently over budget, evicted every frame it stored, and
// the strip and preview decoded the same photo in a loop, holding a core at full load.
static void should_count_movie_cache_bytes_once_per_frame(dd_test* t)
{
	const size_t frame = 4000000;
	size_t bytes = df_movie_cache_bytes_after_store(0, 0, frame);
	df_expect_size_eq(t, frame, bytes, "a new frame adds its bytes", __FILE__, __LINE__);

	bytes = df_movie_cache_bytes_after_store(bytes, frame, frame);
	df_expect_size_eq(t, frame, bytes, "storing the same frame again replaces it rather than adding to it", __FILE__,
	                  __LINE__);

	bytes = df_movie_cache_bytes_after_store(bytes, frame, frame / 2);
	df_expect_size_eq(t, frame / 2, bytes, "a smaller replacement releases the difference", __FILE__, __LINE__);

	df_expect_size_eq(t, 10, df_movie_cache_bytes_after_store(5, 20, 10), "a stale replaced size cannot underflow",
	                  __FILE__, __LINE__);
}

static uint32_t movie_test_bgrx8_pixel(const df_image* image, int32_t x, int32_t y)
{
	uint32_t pixel;
	memcpy(&pixel, image->pixels.pixels + (ptrdiff_t)y * image->pixels.stride + (ptrdiff_t)x * 4, sizeof pixel);
	return pixel;
}

// Movie drew and rendered the stored pixels of an Exif-rotated photo or a portrait phone video, so
// those clips came out sideways in the strip, the preview and the rendered file.
static void should_turn_movie_frames_upright(dd_test* t)
{
	const ld_size q_extent = df_upright_movie_extent((ld_size){1800, 1200}, DD_ORIENTATION_RIGHT_TOP);
	df_expect_bool_eq(t, true, q_extent.width == 1200 && q_extent.height == 1800,
	                  "a quarter-turned source is measured upright", __FILE__, __LINE__);
	const ld_size h_extent = df_upright_movie_extent((ld_size){1800, 1200}, DD_ORIENTATION_BOTTOM_RIGHT);
	df_expect_bool_eq(t, true, h_extent.width == 1800 && h_extent.height == 1200,
	                  "a half-turned source keeps its shape", __FILE__, __LINE__);

	df_image* source = df_image_create(DD_PIXEL_BGRX8, 3, 2);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}
	source->orientation = DD_ORIENTATION_RIGHT_TOP;
	for (int32_t y = 0; y < 2; ++y)
	{
		uint8_t* row = source->pixels.pixels + (ptrdiff_t)y * source->pixels.stride;
		for (int32_t x = 0; x < 3; ++x)
		{
			row[x * 4 + 0] = 0;
			row[x * 4 + 1] = 0;
			row[x * 4 + 2] = (uint8_t)(10 + x + y * 3);
			row[x * 4 + 3] = 255;
		}
	}

	const df_image* turned = df_upright_movie_frame(source);
	if (!DD_EXPECT(t, turned != NULL))
	{
		df_image_release(source);
		return;
	}
	df_expect_bool_eq(t, true, turned->pixels.width == 2 && turned->pixels.height == 3, "the frame is turned upright",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_TOP_LEFT, (int32_t)turned->orientation,
	                 "and no longer asks to be turned again", __FILE__, __LINE__);

	// Orientation 6 stores the visual top as column 0 and the visual right as row 0, so each displayed
	// corner is a known stored pixel - an expectation that does not borrow the transform under test.
	df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, 0, 1), movie_test_bgrx8_pixel(turned, 0, 0),
	                 "top left is the stored bottom of column 0", __FILE__, __LINE__);
	df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, 0, 0), movie_test_bgrx8_pixel(turned, 1, 0),
	                 "top right is the stored top of column 0", __FILE__, __LINE__);
	df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, 2, 1), movie_test_bgrx8_pixel(turned, 0, 2),
	                 "bottom left is the stored bottom of column 2", __FILE__, __LINE__);
	df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, 2, 0), movie_test_bgrx8_pixel(turned, 1, 2),
	                 "bottom right is the stored top of column 2", __FILE__, __LINE__);
	df_image_release(turned);

	df_image* upright = df_image_create(DD_PIXEL_BGRX8, 3, 2);
	if (DD_EXPECT(t, upright != NULL))
	{
		upright->orientation = DD_ORIENTATION_TOP_LEFT;
		const df_image* same = df_upright_movie_frame(upright);
		df_expect_bool_eq(t, true, same == upright, "an upright frame is used as it is", __FILE__, __LINE__);
		df_image_release(same);
		df_image_release(upright);
	}

	// The mirrored orientations were left as stored: unmirrored, and sideways for 5 and 7, though the
	// extent measured them upright. Each displayed corner against the stored pixel EXIF puts there.
	typedef struct mirrored_case
	{
		dd_orientation orientation;
		ld_size extent;
		ld_point top_left;
		ld_point top_right;
		ld_point bottom_left;
	} mirrored_case;

	static const mirrored_case cases[] = {
		{DD_ORIENTATION_TOP_RIGHT, {3, 2}, {2, 0}, {0, 0}, {2, 1}},
		{DD_ORIENTATION_BOTTOM_LEFT, {3, 2}, {0, 1}, {2, 1}, {0, 0}},
		{DD_ORIENTATION_LEFT_TOP, {2, 3}, {0, 0}, {0, 1}, {2, 0}},
		{DD_ORIENTATION_RIGHT_BOTTOM, {2, 3}, {2, 1}, {2, 0}, {0, 1}},
	};

	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const mirrored_case* m = &cases[i];
		char label[64];
		(void)snprintf(label, sizeof label, "orientation %d", (int)m->orientation);
		source->orientation = m->orientation;
		const df_image* shown = df_upright_movie_frame(source);
		if (!DD_EXPECT(t, shown != NULL))
		{
			continue;
		}
		df_expect_bool_eq(t, true, shown->pixels.width == m->extent.width && shown->pixels.height == m->extent.height,
		                  label, __FILE__, __LINE__);
		const ld_size ext = df_upright_movie_extent((ld_size){3, 2}, m->orientation);
		df_expect_bool_eq(t, true, ext.width == m->extent.width && ext.height == m->extent.height, label, __FILE__,
		                  __LINE__);
		df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_TOP_LEFT, (int32_t)shown->orientation, label, __FILE__, __LINE__);

		df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, m->top_left.x, m->top_left.y),
		                 movie_test_bgrx8_pixel(shown, 0, 0), label, __FILE__, __LINE__);
		df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, m->top_right.x, m->top_right.y),
		                 movie_test_bgrx8_pixel(shown, m->extent.width - 1, 0), label, __FILE__, __LINE__);
		df_expect_u32_eq(t, movie_test_bgrx8_pixel(source, m->bottom_left.x, m->bottom_left.y),
		                 movie_test_bgrx8_pixel(shown, 0, m->extent.height - 1), label, __FILE__, __LINE__);
		df_image_release(shown);
	}

	df_image_release(source);

	const ld_rect target = {0, 0, 20, 30};
	const df_quadd upright_quad = df_upright_movie_destination(target, DD_ORIENTATION_TOP_LEFT);
	const df_quadd target_quad = {{{0, 0}, {20, 0}, {20, 30}, {0, 30}}};
	df_expect_bool_eq(t, true, df_quadd_eq(upright_quad, target_quad),
	                  "an upright texture draws into its target unchanged", __FILE__, __LINE__);
	const df_quadd turned_quad = df_upright_movie_destination(target, DD_ORIENTATION_RIGHT_TOP);
	df_expect_bool_eq(t, false, df_quadd_eq(turned_quad, target_quad),
	                  "a turned texture is drawn through a turned quad", __FILE__, __LINE__);
}

static void should_retire_movie_source_caches_only_after_successful_replacement(dd_test* t)
{
	df_expect_bool_eq(t, false, df_should_retire_movie_sources_after_project_change(false),
	                  "a cancelled or failed Open leaves the current source generation alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_retire_movie_sources_after_project_change(true),
	                  "a successful reload or relink retires source caches and preview sessions", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_clear_movie_preview_audio_after_source_retire(true),
	                  "retiring source caches also clears same-path preview PCM windows", __FILE__, __LINE__);

	const uint64_t old_generation = 7;
	const uint64_t new_generation = df_next_movie_preview_audio_source_generation(old_generation);
	df_expect_bool_eq(t, false, df_should_accept_movie_preview_pcm_loaded(new_generation, old_generation),
	                  "a PCM read that started before source retirement cannot refill the same key", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_should_accept_movie_preview_pcm_loaded(new_generation, new_generation),
	                  "a read from the current source generation can fill the window", __FILE__, __LINE__);
}

/* ---- Texture, sampler, wheel, and zoom model tests ----------------------------------------------------------- */

// MOD-016 - display freshness compares the source file stamp for inequality, not a monotone maximum
// or the late-arriving thumbnail stamp.
static void should_reload_displayed_photo_when_source_version_moves_backward(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string path = df_intern(df_cs("c:\\source-version.jpg"));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder1 = make_single_file_folder(path, 200, &item);
	item.thumbnail_timestamp = 200;

	df_texture_state* texture = df_texture_state_create(&item);
	if (!DD_EXPECT(t, texture != NULL))
	{
		df_index_folder_release(folder1);
		df_async_set_mode(prev_mode);
		return;
	}

	df_texture_state_load_image(texture, &item);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_LOAD), "the initial load is queued", __FILE__, __LINE__);

	df_index_folder* folder2 = make_single_file_folder(path, 100, &item);
	item.thumbnail_timestamp = 200;
	df_texture_state_refresh(texture, &item);
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_LOAD),
	                  "a changed file stamp reloads even when the maximum timestamp is unchanged", __FILE__, __LINE__);
	df_texture_state_refresh(texture, &item);
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_LOAD), "the same tuple does not reload again", __FILE__,
	                  __LINE__);

	df_index_folder* folder3 = make_single_file_folder(path, 100, &item);
	item.thumbnail_timestamp = 100;
	df_texture_state_refresh(texture, &item);
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_LOAD),
	                  "thumbnail stamp changes alone do not full-decode the displayed photo again", __FILE__, __LINE__);

	df_texture_state_mark_visuals_current(texture);
	df_index_folder* folder4 = make_single_file_folder(path, 50, &item);
	item.thumbnail_timestamp = 100;
	df_texture_state_refresh(texture, &item);
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_LOAD),
	                  "a metadata-only write keeps the current visual across its new stamp", __FILE__, __LINE__);
	df_texture_state_refresh(texture, &item);
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_LOAD),
	                  "the retained metadata-only version is adopted rather than reloading later", __FILE__, __LINE__);

	df_file_load_result written;
	df_file_load_result_init(&written);
	written.success = true;
	const int64_t written_stamp = make_utc_date(2026, 1, 5, 12, 0, 0);
	df_texture_state_publish_written_image(texture, path, &written, written_stamp);
	df_file_load_result_free(&written);
	df_index_folder* folder5 = make_single_file_folder(path, written_stamp, &item);
	item.thumbnail_timestamp = 0;
	df_texture_state_refresh(texture, &item);
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_LOAD),
	                  "a written image adopted from the save is not read back again", __FILE__, __LINE__);

	df_texture_state_release(texture);
	df_index_folder_release(folder5);
	df_index_folder_release(folder4);
	df_index_folder_release(folder3);
	df_index_folder_release(folder2);
	df_index_folder_release(folder1);
	(void)df_async_drain(1024);
	df_async_set_mode(prev_mode);
}

// MOD-017 - texture-budget eviction skips displayed entries and keeps looking for eligible offscreen
// entries rather than stopping at a displayed tail.
static void should_skip_displayed_textures_when_evicting_retained_texture_budget(dd_test* t)
{
	static const df_retained_texture_budget_entry entries[] = {
		{false, 10},
		{false, 20},
		{false, 30},
		{true, 0},
	};

	df_array evicted;
	df_array_init(&evicted, sizeof(size_t));
	if (DD_EXPECT_OK(t, df_retained_texture_eviction_indexes((df_retained_texture_budget_entry_view){entries, 4}, 30,
	                                                         &evicted)))
	{
		df_expect_size_eq(t, 1, evicted.count, "only enough offscreen entries are evicted", __FILE__, __LINE__);
		if (evicted.count > 0)
		{
			df_expect_size_eq(t, 2, *(const size_t*)df_array_at(&evicted, 0),
			                  "the oldest displayed tail is skipped for the next eligible entry", __FILE__, __LINE__);
		}
	}
	df_array_free(&evicted);

	static const df_retained_texture_budget_entry two_displayed[] = {
		{false, 10},
		{true, 0},
		{false, 30},
		{true, 0},
	};

	df_array evicted_two;
	df_array_init(&evicted_two, sizeof(size_t));
	if (DD_EXPECT_OK(t, df_retained_texture_eviction_indexes((df_retained_texture_budget_entry_view){two_displayed, 4},
	                                                         10, &evicted_two)))
	{
		df_expect_size_eq(t, 1, evicted_two.count, "displayed entries do not count against the budget", __FILE__,
		                  __LINE__);
		if (evicted_two.count > 0)
		{
			df_expect_size_eq(t, 2, *(const size_t*)df_array_at(&evicted_two, 0),
			                  "the active entries survive while offscreen cache shrinks", __FILE__, __LINE__);
		}
	}
	df_array_free(&evicted_two);
}

// MOD-018 - comparison preview carries UI-owned texture identity through success, stale rejection,
// and dropped worker-task exits, so final texture release is posted back to the UI queue.
static void should_release_comparison_preview_textures_on_ui_after_worker_exit(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string path1 = df_intern(df_cs("c:\\compare-a.jpg"));
	const dd_string path2 = df_intern(df_cs("c:\\compare-b.jpg"));
	const int64_t stamp = 1;

	static const struct
	{
		bool run_preview;
		bool keep_current_until_ui;
		const char* label;
	} cases[] = {
		{false, false, "early return"},
		{true, false, "stale rejection"},
		{true, true, "success"},
	};

	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		df_common_display_state common;
		df_common_display_state_init(&common);
		df_display_state* display = df_display_state_create(&common);
		if (!DD_EXPECT(t, display != NULL))
		{
			df_common_display_state_free(&common);
			continue;
		}

		df_item item1;
		df_item item2;
		memset(&item1, 0, sizeof item1);
		memset(&item2, 0, sizeof item2);
		df_index_folder* f1 = make_single_file_folder(path1, stamp, &item1);
		df_index_folder* f2 = make_single_file_folder(path2, stamp, &item2);

		display->selected_texture1 = df_texture_state_create(&item1);
		display->selected_texture2 = df_texture_state_create(&item2);
		df_display_state_calc_pixel_difference(display);

		if (!cases[i].keep_current_until_ui)
		{
			df_texture_state_release(display->selected_texture1);
			display->selected_texture1 = NULL;
			df_texture_state_release(display->selected_texture2);
			display->selected_texture2 = NULL;
		}

		if (cases[i].run_preview)
		{
			(void)df_async_drain(1);
		}
		else
		{
			/* Drop pending worker tasks and drain UI hand-back. */
			(void)df_async_drain(1024);
		}

		(void)df_async_drain(1024);

		if (cases[i].keep_current_until_ui)
		{
			df_expect_bool_eq(t, true, display->selected_texture1 != NULL && display->selected_texture2 != NULL,
			                  cases[i].label, __FILE__, __LINE__);
			df_texture_state_release(display->selected_texture1);
			display->selected_texture1 = NULL;
			df_texture_state_release(display->selected_texture2);
			display->selected_texture2 = NULL;
		}

		df_expect_bool_eq(t, true, display->selected_texture1 == NULL && display->selected_texture2 == NULL,
		                  cases[i].label, __FILE__, __LINE__);

		df_display_state_release(display);
		df_index_folder_release(f2);
		df_index_folder_release(f1);
		df_common_display_state_free(&common);
	}

	df_async_set_mode(prev_mode);
}

// While the pointer moves, a decoded frame can be shown without replacing the poster or writing to SQLite.
static void should_show_hover_frames_while_the_pointer_moves(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(test_file_path(df_cs("tvp.mp4"), dd_slice_of(path_buf, sizeof path_buf)));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 1, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	if (!DD_EXPECT(t, listed != NULL))
	{
		df_index_folder_release(folder);
		df_test_fixture_destroy(fx);
		return;
	}

	draw_textures* textures = NULL;
	if (!DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){4, df_alloc()}, df_alloc(), &textures)))
	{
		df_index_folder_release(folder);
		df_test_fixture_destroy(fx);
		return;
	}
	fx->state.textures = textures;

	df_view_state_load_hover_thumb(&fx->state, listed, 10.0, 100.0);
	(void)df_async_drain(1);
	df_view_state_load_hover_thumb(&fx->state, listed, 35.0, 100.0);
	df_view_state_load_hover_thumb(&fx->state, listed, 60.0, 100.0);
	(void)df_async_drain(1);

	df_expect_size_eq(t, 1, draw_textures_count(textures), "the frame already decoded is shown while moving", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_MEDIA_PREVIEW), "only the newest waiting position is queued",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (listed->flags & DF_ITEM_HAS_THUMBNAIL) != 0,
	                  "an intermediate frame does not replace the poster", __FILE__, __LINE__);

	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	df_index_state_take_db_writes(&fx->index, &writes);
	df_expect_bool_eq(t, true, writes.count == 0, "but not saved, since the pointer moved on", __FILE__, __LINE__);
	for (size_t i = 0; i < writes.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&writes, i));
	}
	df_array_clear(&writes);

	(void)df_async_drain(1024);
	const df_image* thumb2 = df_item_thumbnail_surface(listed);
	const uint64_t rested_time = thumb2 != NULL ? thumb2->timestamp : 0;
	df_expect_bool_eq(t, true, rested_time > 0 && (listed->flags & DF_ITEM_HAS_THUMBNAIL) != 0,
	                  "the frame the pointer rests on becomes the poster", __FILE__, __LINE__);
	df_index_state_take_db_writes(&fx->index, &writes);
	df_expect_size_eq(t, 1, writes.count, "and is saved", __FILE__, __LINE__);
	for (size_t i = 0; i < writes.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&writes, i));
	}
	df_array_clear(&writes);

	df_view_state_load_hover_thumb(&fx->state, listed, 60.0, 100.0);
	df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_MEDIA_PREVIEW),
	                  "moving along the tile's height does not ask for that frame again", __FILE__, __LINE__);

	df_view_state_load_hover_thumb(&fx->state, listed, 90.0, 100.0);
	(void)df_async_drain(1);
	df_media_preview_supersede();
	(void)df_async_drain(1024);
	const df_image* thumb3 = df_item_thumbnail_surface(listed);
	df_expect_u64_eq(t, rested_time, thumb3 != NULL ? thumb3->timestamp : 0,
	                 "a frame decoded before the file's handles were released is not shown", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, draw_textures_count(textures), "superseding the preview clears its temporary texture",
	                  __FILE__, __LINE__);
	df_index_state_take_db_writes(&fx->index, &writes);
	df_expect_bool_eq(t, true, writes.count == 0, "nor saved", __FILE__, __LINE__);
	for (size_t i = 0; i < writes.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&writes, i));
	}
	df_array_free(&writes);

	df_view_state_clear_hover_codec(&fx->state);
	fx->state.textures = NULL;
	draw_textures_destroy(textures, df_alloc());
	df_index_folder_release(folder);
	df_test_fixture_destroy(fx);
}

// Review finding - a hover frame decoded while the UI mailbox refused its completion was dropped, leaving
// hover_thumbnail_pending set so the tile asked for no other frame.
static void should_deliver_a_hover_frame_the_mailbox_refused(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(test_file_path(df_cs("tvp.mp4"), dd_slice_of(path_buf, sizeof path_buf)));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 1, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	if (!DD_EXPECT(t, listed != NULL))
	{
		df_index_folder_release(folder);
		df_test_fixture_destroy(fx);
		return;
	}

	df_async_refuse_ui_for_tests(true);
	df_view_state_load_hover_thumb(&fx->state, listed, 60.0, 100.0);
	(void)df_async_drain(1024);
	df_async_refuse_ui_for_tests(false);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, false, fx->state.hover_thumbnail_pending, "its delivery settles the request", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, (listed->flags & DF_ITEM_HAS_THUMBNAIL) != 0, "and the frame becomes the poster",
	                  __FILE__, __LINE__);

	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	df_index_state_take_db_writes(&fx->index, &writes);
	for (size_t i = 0; i < writes.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&writes, i));
	}
	df_array_free(&writes);
	df_view_state_clear_hover_codec(&fx->state);
	df_index_folder_release(folder);
	df_test_fixture_destroy(fx);
}

static void should_select_settled_zoom_sampler(dd_test* t)
{
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){1000, 500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  false) == DRAW_SAMPLER_POINT,
	                  "one-to-one is exact", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){1003, 500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  false) == DRAW_SAMPLER_BICUBIC,
	                  "just above one-to-one is settled smooth", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){1500, 750}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  false) == DRAW_SAMPLER_BICUBIC,
	                  "one and a half times is settled smooth", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){3000, 1500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  false) == DRAW_SAMPLER_BICUBIC,
	                  "three times remains smooth", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){3001, 1500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  false) == DRAW_SAMPLER_POINT,
	                  "above three times keeps source pixels exact", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){3001, 1500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  true) == DRAW_SAMPLER_BICUBIC,
	                  "a magnified stand-in stays smooth rather than blocky", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){1000, 500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, false,
	                                  true) == DRAW_SAMPLER_POINT,
	                  "a stand-in at one-to-one is still exact", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){1003, 500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, true,
	                                  false) == DRAW_SAMPLER_BILINEAR,
	                  "interactive magnification just above one-to-one uses fast sampler", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){1500, 750}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, true,
	                                  false) == DRAW_SAMPLER_BILINEAR,
	                  "interactive magnification uses fast sampler", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_sampler((ld_size){3001, 1500}, (ld_size){1000, 500}, DD_ORIENTATION_TOP_LEFT, true,
	                                  false) == DRAW_SAMPLER_POINT,
	                  "interactive magnification above three times keeps source pixels exact", __FILE__, __LINE__);
}

// A video frame is drawn at the size it was decoded, so a picture smaller than it is minified by the sampler
// on every frame, where Catmull-Rom aliases as bilinear does at five times the texture reads. The picture's
// own extent decides, not the pane it is fitted into.
static void should_select_video_sampler_by_picture_size(dd_test* t)
{
	df_expect_bool_eq(t, true,
	                  df_calc_video_sampler((df_sized){960.0, 540.0}, (ld_size){3840, 2160}, DD_ORIENTATION_TOP_LEFT,
	                                        false) == DRAW_SAMPLER_BILINEAR,
	                  "a 4K frame drawn at a quarter of its size is bilinear", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_video_sampler((df_sized){1400.0, 787.0}, (ld_size){1920, 1080}, DD_ORIENTATION_TOP_LEFT,
	                                        false) == DRAW_SAMPLER_BILINEAR,
	                  "below three quarters is bilinear", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_video_sampler((df_sized){1500.0, 844.0}, (ld_size){1920, 1080}, DD_ORIENTATION_TOP_LEFT,
	                                        false) == DRAW_SAMPLER_BICUBIC,
	                  "just below one-to-one keeps its edges", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_video_sampler((df_sized){1920.0, 1080.0}, (ld_size){1920, 1080}, DD_ORIENTATION_TOP_LEFT,
	                                        false) == DRAW_SAMPLER_POINT,
	                  "a picture at its decoded size is exact, whatever pane it is fitted into", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_video_sampler((df_sized){2880.0, 1620.0}, (ld_size){1920, 1080}, DD_ORIENTATION_TOP_LEFT,
	                                        false) == DRAW_SAMPLER_BICUBIC,
	                  "a magnified picture is smooth", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_calc_video_sampler((df_sized){2880.0, 1620.0}, (ld_size){1920, 1080}, DD_ORIENTATION_TOP_LEFT,
	                                        true) == DRAW_SAMPLER_BILINEAR,
	                  "and fast while interacting", __FILE__, __LINE__);
}

static int32_t accumulate_wheel_steps(double* pending, double delta, double detent)
{
	*pending += delta;
	const int32_t steps = (int32_t)(*pending / detent);
	*pending -= (double)steps * detent;
	return steps;
}

static void should_accumulate_precision_wheel_deltas(dd_test* t)
{
	// The frame boundary accumulates the raw platform delta, one detent being 120.
	double pending = 0.0;
	df_expect_i32_eq(t, 0, accumulate_wheel_steps(&pending, 40.0, 120.0), "first partial detent", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, accumulate_wheel_steps(&pending, 40.0, 120.0), "second partial detent", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, accumulate_wheel_steps(&pending, 39.0, 120.0), "detent not rounded early", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1, accumulate_wheel_steps(&pending, 1.0, 120.0), "exact detent steps once", __FILE__, __LINE__);
	expect_zoom_near(t, 0.0, pending, "positive detent consumed exactly", __FILE__, __LINE__);
	df_expect_i32_eq(t, -2, accumulate_wheel_steps(&pending, -240.0, 120.0), "multiple reverse detents", __FILE__,
	                 __LINE__);
	expect_zoom_near(t, 0.0, pending, "negative detents consumed exactly", __FILE__, __LINE__);

	// The scroll answer is quantised to whole logical units by the same carry, so a device reporting
	// a single raw unit at a time scrolls rather than halving to nothing on every event.
	double scroll = 0.0;
	df_expect_i32_eq(t, 0, accumulate_wheel_steps(&scroll, 1.0 / 2.0, 1.0), "half a unit is carried, not dropped",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, accumulate_wheel_steps(&scroll, 1.0 / 2.0, 1.0), "two halves make a unit", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 60, accumulate_wheel_steps(&scroll, 120.0 / 2.0, 1.0), "a whole detent scrolls its full amount",
	                 __FILE__, __LINE__);
}

static void should_validate_zoom_navigator_mode(dd_test* t)
{
	df_expect_bool_eq(t, true, df_is_valid_zoom_navigator_mode((uint32_t)DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE),
	                  "auto-hide is valid", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_valid_zoom_navigator_mode((uint32_t)DF_ZOOM_NAVIGATOR_MODE_PINNED),
	                  "pinned is valid", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_valid_zoom_navigator_mode((uint32_t)DF_ZOOM_NAVIGATOR_MODE_OFF), "off is valid",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_valid_zoom_navigator_mode(3), "unknown mode is rejected", __FILE__, __LINE__);
}

static void should_keep_comparison_zoom_panes_matched(dd_test* t)
{
	df_comparison_zoom_state zoom;
	df_comparison_zoom_state_init(&zoom);
	df_zoom_view_state_set_explicit(df_comparison_zoom_active_state(&zoom), 2.0, (df_pointd){0.25, 0.75});
	df_comparison_zoom_sync_inactive(&zoom);
	expect_zoom_near(t, 2.0,
	                 df_zoom_view_state_explicit_scale(df_comparison_zoom_state_of(&zoom, DF_ZOOM_PANE_PRIMARY)),
	                 "primary scale changes", __FILE__, __LINE__);
	expect_zoom_near(t, 2.0,
	                 df_zoom_view_state_explicit_scale(df_comparison_zoom_state_of(&zoom, DF_ZOOM_PANE_SECONDARY)),
	                 "secondary follows", __FILE__, __LINE__);
	expect_zoom_near(t, 0.25, df_zoom_view_state_center(df_comparison_zoom_state_of(&zoom, DF_ZOOM_PANE_SECONDARY)).x,
	                 "secondary adopts center", __FILE__, __LINE__);

	df_comparison_zoom_set_active(&zoom, DF_ZOOM_PANE_SECONDARY);
	df_expect_bool_eq(t, true, zoom.active == DF_ZOOM_PANE_SECONDARY, "active pane switches", __FILE__, __LINE__);
	df_zoom_view_state_set_explicit(df_comparison_zoom_active_state(&zoom), 4.0, (df_pointd){0.75, 0.25});
	df_comparison_zoom_sync_inactive(&zoom);
	expect_zoom_near(t, 4.0,
	                 df_zoom_view_state_explicit_scale(df_comparison_zoom_state_of(&zoom, DF_ZOOM_PANE_PRIMARY)),
	                 "primary follows the active pane", __FILE__, __LINE__);
	expect_zoom_near(t, 0.75, df_zoom_view_state_center(df_comparison_zoom_state_of(&zoom, DF_ZOOM_PANE_PRIMARY)).x,
	                 "primary adopts center", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_comparison_zoom_other(DF_ZOOM_PANE_PRIMARY) == DF_ZOOM_PANE_SECONDARY,
	                  "flip target from primary", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_comparison_zoom_other(DF_ZOOM_PANE_SECONDARY) == DF_ZOOM_PANE_PRIMARY,
	                  "flip target from secondary", __FILE__, __LINE__);
}

static void should_calculate_zoom_fit_without_enlarging(dd_test* t)
{
	expect_zoom_near(t, 0.5, df_zoom_fit_scale((ld_sizef){4000.0f, 2000.0f}, (ld_sizef){2000.0f, 1200.0f}, false),
	                 "large image fit", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0, df_zoom_fit_scale((ld_sizef){200.0f, 100.0f}, (ld_sizef){2000.0f, 1200.0f}, false),
	                 "small image fit", __FILE__, __LINE__);
	expect_zoom_near(t, 10.0, df_zoom_fit_scale((ld_sizef){200.0f, 100.0f}, (ld_sizef){2000.0f, 1200.0f}, true),
	                 "fit and enlarge", __FILE__, __LINE__);
}

static void should_recalculate_zoom_fit_variants(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};
	df_zoom_view_state_fit_width(&zoom, source, (ld_sizef){1000.0f, 500.0f});
	df_expect_bool_eq(t, true, df_zoom_view_state_mode(&zoom) == DF_ZOOM_SCALE_FIT_WIDTH, "fit width mode", __FILE__,
	                  __LINE__);
	expect_zoom_near(t, 0.25, df_zoom_view_state_effective_scale(&zoom, 0.125), "fit width scale", __FILE__, __LINE__);
	df_zoom_view_state_update_fit_variant(&zoom, source, (ld_sizef){2000.0f, 500.0f}, false);
	expect_zoom_near(t, 0.5, df_zoom_view_state_effective_scale(&zoom, 0.1666666667), "fit width follows viewport",
	                 __FILE__, __LINE__);

	df_zoom_view_state_fill(&zoom, source, (ld_sizef){1000.0f, 1000.0f});
	df_expect_bool_eq(t, true, df_zoom_view_state_mode(&zoom) == DF_ZOOM_SCALE_FILL, "fill mode", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0 / 3.0, df_zoom_view_state_effective_scale(&zoom, 0.25), "fill covers viewport", __FILE__,
	                 __LINE__);
	const df_zoom_geometry geometry = df_zoom_view_state_geometry(&zoom, source, (ld_sizef){1000.0f, 1000.0f}, 0.25);
	expect_zoom_near(t, 1000.0, geometry.destination.height, "fill height", __FILE__, __LINE__);
	expect_zoom_near(t, 4000.0 / 3.0, geometry.destination.width, "fill crops width", __FILE__, __LINE__);
}

// update_fit_variant runs on every layout - a resize, a panel opening, a sidebar toggle. It has to
// follow the viewport with the scale, but where the user panned to is theirs: recentring here threw
// a Fit width or Fill pan away every time the window changed shape. Choosing the command still
// recentres, because that is what the command says it does.
static void should_keep_the_pan_when_a_fit_variant_refits(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};

	df_zoom_view_state_fit_width(&zoom, source, (ld_sizef){1000.0f, 500.0f});
	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&zoom).x, "the command centres the picture", __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&zoom).y, "on both axes", __FILE__, __LINE__);

	df_zoom_view_state_set_center(&zoom, (df_pointd){0.5, 0.8});
	expect_zoom_near(t, 0.8, df_zoom_view_state_center(&zoom).y, "the user pans down", __FILE__, __LINE__);

	df_zoom_view_state_update_fit_variant(&zoom, source, (ld_sizef){2000.0f, 500.0f}, false);
	expect_zoom_near(t, 0.5, df_zoom_view_state_effective_scale(&zoom, 0.1666666667),
	                 "the scale follows the new viewport", __FILE__, __LINE__);
	expect_zoom_near(t, 0.8, df_zoom_view_state_center(&zoom).y, "and the pan survives the relayout", __FILE__,
	                 __LINE__);

	// The command itself still recentres.
	df_zoom_view_state_fit_width(&zoom, source, (ld_sizef){2000.0f, 500.0f});
	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&zoom).y, "choosing fit width again recentres", __FILE__,
	                 __LINE__);

	// Fill behaves the same way.
	df_zoom_view_state_fill(&zoom, source, (ld_sizef){1000.0f, 1000.0f});
	df_zoom_view_state_set_center(&zoom, (df_pointd){0.3, 0.5});
	df_zoom_view_state_update_fit_variant(&zoom, source, (ld_sizef){1200.0f, 1000.0f}, false);
	expect_zoom_near(t, 0.3, df_zoom_view_state_center(&zoom).x, "a fill pan survives a relayout too", __FILE__,
	                 __LINE__);
}

static void should_step_zoom_reversibly_through_fit(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 2000.0f};
	const ld_sizef viewport = {1600.0f, 1000.0f};
	const double fit = df_zoom_fit_scale(source, viewport, false);
	const ld_pointf anchor = {800.0f, 500.0f};

	df_zoom_view_state_step(&zoom, 1, fit, source, viewport, anchor);
	expect_zoom_near(t, 0.5, df_zoom_view_state_effective_scale(&zoom, fit), "first step above inserted fit", __FILE__,
	                 __LINE__);
	df_zoom_view_state_step(&zoom, 1, fit, source, viewport, anchor);
	expect_zoom_near(t, 0.67, df_zoom_view_state_effective_scale(&zoom, fit), "second ladder step", __FILE__, __LINE__);
	df_zoom_view_state_step(&zoom, -1, fit, source, viewport, anchor);
	df_zoom_view_state_step(&zoom, -1, fit, source, viewport, anchor);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&zoom), "step out returns to fit", __FILE__, __LINE__);
	expect_zoom_near(t, fit, df_zoom_view_state_effective_scale(&zoom, fit), "fit scale restored", __FILE__, __LINE__);
}

static void should_keep_zoom_anchor_still(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};
	const ld_sizef viewport = {1000.0f, 800.0f};
	const ld_pointf anchor = {750.0f, 600.0f};
	const double fit = df_zoom_fit_scale(source, viewport, false);
	const ld_pointf old_center = {0.5f, 0.5f};
	const double half_w = (double)viewport.width / 2.0;
	const double half_h = (double)viewport.height / 2.0;
	const double src_x = (double)old_center.x * (double)source.width + ((double)anchor.x - half_w) / fit;
	const double src_y = (double)old_center.y * (double)source.height + ((double)anchor.y - half_h) / fit;

	df_zoom_view_state_set_anchored(&zoom, 1.0, fit, source, viewport, anchor);
	const df_pointd center = df_zoom_view_state_center(&zoom);
	const double proj_x = half_w + (src_x - center.x * (double)source.width);
	const double proj_y = half_h + (src_y - center.y * (double)source.height);
	expect_zoom_near(t, anchor.x, proj_x, "anchor x", __FILE__, __LINE__);
	expect_zoom_near(t, anchor.y, proj_y, "anchor y", __FILE__, __LINE__);
}

static void should_step_zoom_at_pointer_anchor(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};
	const ld_sizef viewport = {1000.0f, 800.0f};
	const ld_pointf anchor = {750.0f, 600.0f};
	const double fit = df_zoom_fit_scale(source, viewport, false);
	const double half_w = (double)viewport.width / 2.0;
	const double half_h = (double)viewport.height / 2.0;
	const df_pointd old_center = df_zoom_view_state_center(&zoom);
	const double src_x = old_center.x * (double)source.width + ((double)anchor.x - half_w) / fit;
	const double src_y = old_center.y * (double)source.height + ((double)anchor.y - half_h) / fit;

	df_zoom_view_state_step(&zoom, 1, fit, source, viewport, anchor);
	const double scale = df_zoom_view_state_effective_scale(&zoom, fit);
	const df_pointd center = df_zoom_view_state_center(&zoom);
	const double proj_x = half_w + (src_x - center.x * (double)source.width) * scale;
	const double proj_y = half_h + (src_y - center.y * (double)source.height) * scale;
	expect_zoom_near(t, anchor.x, proj_x, "stepped anchor x", __FILE__, __LINE__);
	expect_zoom_near(t, anchor.y, proj_y, "stepped anchor y", __FILE__, __LINE__);
}

static void should_preserve_zoom_center_across_dimensions(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	df_zoom_view_state_set_explicit(&zoom, 4.0, (df_pointd){0.25, 0.75});
	const df_zoom_geometry first = df_zoom_view_state_geometry(&zoom, (ld_sizef){6000.0f, 4000.0f},
	                                                           (ld_sizef){1200.0f, 800.0f}, 0.2);
	const df_zoom_geometry second = df_zoom_view_state_geometry(&zoom, (ld_sizef){3000.0f, 2000.0f},
	                                                            (ld_sizef){1200.0f, 800.0f}, 0.4);

	expect_zoom_near(t, first.center.x, second.center.x, "normalized center x", __FILE__, __LINE__);
	expect_zoom_near(t, first.center.y, second.center.y, "normalized center y", __FILE__, __LINE__);
}

static void should_suspend_carried_zoom_below_fit(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	df_zoom_view_state_update_source(&zoom, (ld_sizef){6000.0f, 4000.0f}, 0.2);
	df_zoom_view_state_set_explicit(&zoom, 0.5, (df_pointd){0.25, 0.75});

	df_zoom_view_state_update_source(&zoom, (ld_sizef){1000.0f, 800.0f}, 1.0);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_carried_fit(&zoom), "smaller image is temporarily fitted",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_zoom_view_state_is_magnified(&zoom, 1.0), "carried fit does not permit pan",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zoom_view_state_mode(&zoom) == DF_ZOOM_SCALE_EXPLICIT,
	                  "carried fit remains durable Zoom mode", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0, df_zoom_view_state_effective_scale(&zoom, 1.0), "fit is displayed", __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_view_state_explicit_scale(&zoom), "carried scale is retained", __FILE__, __LINE__);

	df_zoom_view_state_update_source(&zoom, (ld_sizef){6000.0f, 4000.0f}, 0.2);
	df_expect_bool_eq(t, false, df_zoom_view_state_is_carried_fit(&zoom), "carried scale resumes on a large image",
	                  __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_view_state_effective_scale(&zoom, 0.2), "carried scale is restored", __FILE__,
	                 __LINE__);
	expect_zoom_near(t, 0.25, df_zoom_view_state_center(&zoom).x, "source center x is retained", __FILE__, __LINE__);
	expect_zoom_near(t, 0.75, df_zoom_view_state_center(&zoom).y, "source center y is retained", __FILE__, __LINE__);
}

static void should_clamp_zoom_model_pan_to_edges(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};
	const ld_sizef viewport = {1000.0f, 800.0f};
	const double clamp_x = (double)viewport.width / (2.0 * (double)source.width * 2.0);
	const double clamp_y = (double)viewport.height / (2.0 * (double)source.height * 2.0);
	df_zoom_view_state_set_explicit(&zoom, 2.0, (df_pointd){0.5, 0.5});
	df_zoom_view_state_pan_source(&zoom, (ld_pointf){-source.width, -source.height}, source, viewport, 0.25);
	expect_zoom_near(t, clamp_x, df_zoom_view_state_center(&zoom).x,
	                 "stored source center clamps to the visible left edge", __FILE__, __LINE__);
	expect_zoom_near(t, clamp_y, df_zoom_view_state_center(&zoom).y,
	                 "stored source center clamps to the visible top edge", __FILE__, __LINE__);
	const df_zoom_geometry first = df_zoom_view_state_geometry(&zoom, source, viewport, 0.25);
	expect_zoom_near(t, clamp_x, first.center.x, "draw center clamps left", __FILE__, __LINE__);
	expect_zoom_near(t, clamp_y, first.center.y, "draw center clamps top", __FILE__, __LINE__);
	df_zoom_view_state_pan_source(&zoom, (ld_pointf){0.5f, 0.0f}, source, viewport, 0.25);
	expect_zoom_near(t, first.center.x + 1.0 / (2.0 * (double)source.width), df_zoom_view_state_center(&zoom).x,
	                 "one displayed pixel of reversal moves immediately", __FILE__, __LINE__);

	df_zoom_view_state_pan_source(&zoom, (ld_pointf){source.width * 2.0f, source.height * 2.0f}, source, viewport,
	                              0.25);
	expect_zoom_near(t, 1.0 - clamp_x, df_zoom_view_state_center(&zoom).x,
	                 "stored source center clamps to the visible right edge", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0 - clamp_y, df_zoom_view_state_center(&zoom).y,
	                 "stored source center clamps to the visible bottom edge", __FILE__, __LINE__);
	const df_zoom_geometry second = df_zoom_view_state_geometry(&zoom, source, viewport, 0.25);
	expect_zoom_near(t, 1.0 - clamp_x, second.center.x, "draw center clamps right", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0 - clamp_y, second.center.y, "draw center clamps bottom", __FILE__, __LINE__);

	df_zoom_view_state narrow;
	df_zoom_view_state_init(&narrow);
	df_zoom_view_state_set_explicit(&narrow, 1.0, (df_pointd){0.5, 0.5});
	df_zoom_view_state_pan_source(&narrow, (ld_pointf){source.width, source.height}, (ld_sizef){100.0f, 100.0f},
	                              viewport, 1.0);
	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&narrow).x, "an axis smaller than the viewport remains centred",
	                 __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&narrow).y, "both small axes remain centred", __FILE__,
	                 __LINE__);
}

static void should_toggle_fit_to_last_explicit_zoom(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	df_zoom_view_state_set_explicit(&zoom, 4.0, (df_pointd){0.25, 0.75});
	df_zoom_view_state_toggle_fit(&zoom);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&zoom), "first toggle fits", __FILE__, __LINE__);
	df_zoom_view_state_toggle_fit(&zoom);
	df_expect_bool_eq(t, false, df_zoom_view_state_is_fit(&zoom), "second toggle restores explicit mode", __FILE__,
	                  __LINE__);
	expect_zoom_near(t, 4.0, df_zoom_view_state_explicit_scale(&zoom), "last explicit scale restored", __FILE__,
	                 __LINE__);
	expect_zoom_near(t, 0.25, df_zoom_view_state_center(&zoom).x, "last explicit center x restored", __FILE__,
	                 __LINE__);
	expect_zoom_near(t, 0.75, df_zoom_view_state_center(&zoom).y, "last explicit center y restored", __FILE__,
	                 __LINE__);
}

// Toggling Fit and back returned a Fit width or Fill as the fixed scale it had last computed, so the
// restored view stopped following the window. The variant is what comes back, not its number.
static void should_toggle_fit_back_to_a_fit_variant(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};

	df_zoom_view_state_fit_width(&zoom, source, (ld_sizef){1000.0f, 500.0f});
	df_zoom_view_state_toggle_fit(&zoom);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&zoom), "the first toggle fits", __FILE__, __LINE__);

	df_zoom_view_state_toggle_fit(&zoom);
	df_expect_bool_eq(t, true, df_zoom_view_state_mode(&zoom) == DF_ZOOM_SCALE_FIT_WIDTH,
	                  "the second toggle restores fit width", __FILE__, __LINE__);

	df_zoom_view_state_update_fit_variant(&zoom, source, (ld_sizef){2000.0f, 500.0f}, false);
	expect_zoom_near(t, 0.5, df_zoom_view_state_effective_scale(&zoom, 0.1666666667),
	                 "which still follows the viewport", __FILE__, __LINE__);
}

// The five cells are whole divisions of the width, so a width that is not a multiple of five left a
// few pixels past the last cell, and the inclusive right edge sits past it too. Both divided out to a
// sixth star, which is a rating nothing can hold.
static void should_hit_test_ratings_within_five_stars(dd_test* t)
{
	const ld_rectf bounds = {0.0f, 0.0f, 104.0f, 20.0f};
	df_expect_i32_eq(t, 1, df_rating_from_point(bounds, (ld_pointf){0.0f, 10.0f}), "the left edge is one star",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, df_rating_from_point(bounds, (ld_pointf){99.0f, 10.0f}), "the last cell is five stars",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, df_rating_from_point(bounds, (ld_pointf){103.0f, 10.0f}), "and so are the pixels past it",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, df_rating_from_point(bounds, (ld_pointf){104.0f, 10.0f}), "and the inclusive right edge",
	                 __FILE__, __LINE__);
}

static void should_keep_zoom_anchor_through_layout_change(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};
	const ld_sizef old_viewport = {1000.0f, 800.0f};
	const ld_sizef new_viewport = {1800.0f, 1000.0f};
	const ld_pointf old_origin = {700.0f, 100.0f};
	const ld_pointf new_origin = {100.0f, 100.0f};
	const ld_pointf old_anchor = {750.0f, 600.0f};
	const ld_pointf absolute_anchor = {old_origin.x + old_anchor.x, old_origin.y + old_anchor.y};
	const double old_fit = df_zoom_fit_scale(source, old_viewport, false);
	const ld_pointf source_anchor = df_zoom_view_state_source_point_at(&zoom, source, old_viewport, old_fit,
	                                                                   old_anchor);

	df_zoom_view_state_set_anchored(&zoom, 1.0, old_fit, source, old_viewport, old_anchor);
	const double new_fit = df_zoom_fit_scale(source, new_viewport, false);
	df_zoom_view_state_center_source_point_at(&zoom, source_anchor, source, new_viewport, new_fit,
	                                          (ld_pointf){absolute_anchor.x - new_origin.x,
	                                                      absolute_anchor.y - new_origin.y});
	const double scale = df_zoom_view_state_effective_scale(&zoom, new_fit);
	const df_pointd center = df_zoom_view_state_center(&zoom);
	const double proj_x = (double)new_origin.x + (double)new_viewport.width / 2.0 +
	                      ((double)source_anchor.x - center.x * (double)source.width) * scale;
	const double proj_y = (double)new_origin.y + (double)new_viewport.height / 2.0 +
	                      ((double)source_anchor.y - center.y * (double)source.height) * scale;
	expect_zoom_near(t, absolute_anchor.x, proj_x, "relayout anchor x", __FILE__, __LINE__);
	expect_zoom_near(t, absolute_anchor.y, proj_y, "relayout anchor y", __FILE__, __LINE__);
}

static void should_zoom_model_region_to_viewport(dd_test* t)
{
	df_zoom_view_state zoom;
	df_zoom_view_state_init(&zoom);
	const ld_sizef source = {4000.0f, 3000.0f};
	const ld_sizef viewport = {1000.0f, 800.0f};
	const double fit = df_zoom_fit_scale(source, viewport, false);
	df_zoom_view_state_zoom_region(&zoom, (ld_rectf){250.0f, 200.0f, 500.0f, 400.0f}, source, viewport, fit);

	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&zoom).x, "region center x", __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_view_state_center(&zoom).y, "region center y", __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_view_state_effective_scale(&zoom, fit), "region scale fills viewport", __FILE__,
	                 __LINE__);
}

/* ---- Panorama tests ------------------------------------------------------------------------------------------ */

///////////////////////////////////////////////////////////////////////////////////////////////////
// zoom.md: fitted to a browsing window a 12000x1000 stitch is a bright line. What qualifies for the
// look-around treatment is a wider question than what the file declares, and the shape half of it
// must not claim every wide screenshot - which is what the size floor is for.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_qualify_a_panorama_by_declaration_or_shape(dd_test* t)
{
	df_item_metadata md;

	// The declaration qualifies a file outright, whatever it looks like.
	md = df_item_metadata_empty();
	md.width = 1024;
	md.height = 768;
	md.panorama = DF_PANORAMA_EQUIRECTANGULAR;
	df_expect_bool_eq(t, true, df_item_metadata_is_panorama(&md), "the file says so", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_metadata_displays_as_panorama(&md), "so it is drawn as one", __FILE__, __LINE__);

	// A stitch that declares nothing still qualifies on its shape.
	md = df_item_metadata_empty();
	md.width = 12000;
	md.height = 1000;
	df_expect_bool_eq(t, false, df_item_metadata_is_panorama(&md), "an undeclared stitch is not a declaration",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_metadata_displays_as_panorama(&md), "but it is one to look at", __FILE__,
	                  __LINE__);

	md = df_item_metadata_empty();
	md.width = 1000;
	md.height = 12000;
	df_expect_bool_eq(t, true, df_item_metadata_displays_as_panorama(&md), "and a vertical stitch is too", __FILE__,
	                  __LINE__);

	// A wide screenshot is exactly what aspect alone would have claimed. The size floor is the whole
	// reason it does not.
	md = df_item_metadata_empty();
	md.width = 3840;
	md.height = 1080;
	df_expect_bool_eq(t, false, df_item_metadata_displays_as_panorama(&md), "an ultrawide screenshot is not a panorama",
	                  __FILE__, __LINE__);

	md = df_item_metadata_empty();
	md.width = 5000;
	md.height = 3000;
	df_expect_bool_eq(t, false, df_item_metadata_displays_as_panorama(&md), "nor is a large ordinary photograph",
	                  __FILE__, __LINE__);

	// The boundary itself, both ways round, so a retune is a visible change rather than a silent one.
	md = df_item_metadata_empty();
	md.width = 4000;
	md.height = 2000;
	df_expect_bool_eq(t, true, df_item_metadata_displays_as_panorama(&md), "2:1 at the floor qualifies", __FILE__,
	                  __LINE__);

	md = df_item_metadata_empty();
	md.width = 3999;
	md.height = 1999;
	df_expect_bool_eq(t, false, df_item_metadata_displays_as_panorama(&md), "one pixel short of the floor does not",
	                  __FILE__, __LINE__);

	md = df_item_metadata_empty();
	md.width = 4000;
	md.height = 2001;
	df_expect_bool_eq(t, false, df_item_metadata_displays_as_panorama(&md), "wide enough but not 2:1 does not",
	                  __FILE__, __LINE__);

	// Dimensions the scan never established say nothing either way.
	md = df_item_metadata_empty();
	df_expect_bool_eq(t, false, df_item_metadata_displays_as_panorama(&md), "an unmeasured image claims nothing",
	                  __FILE__, __LINE__);

	md = df_item_metadata_empty();
	md.width = 12000;
	md.height = 0;
	df_expect_bool_eq(t, false, df_item_metadata_displays_as_panorama(&md), "and neither does half a measurement",
	                  __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// zoom.md: a file that declares equirectangular describes a sphere, so the viewer puts the user
// inside it. The camera is the whole model - which way it faces and how much it takes in - and
// these are the properties every other part of the feature is built on.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_look_around_inside_a_projected_panorama(dd_test* t)
{
	// A complete sphere: the file is the whole panorama, so the camera opens facing its middle.
	const df_panorama_geometry sphere = {4000, 2000, 0, 0, 4000, 2000};
	df_expect_bool_eq(t, true, df_panorama_geometry_is_valid(&sphere), "a full sphere is a valid declaration", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_panorama_wraps_longitude(&sphere), "and it closes the circle", __FILE__, __LINE__);

	df_panorama_view view;
	df_panorama_view_init(&view);
	df_panorama_view_reset(&view, &sphere);
	df_expect_f64_eq(t, 0.0, df_panorama_view_yaw(&view), "a full sphere opens facing its centre", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_panorama_view_pitch(&view), "and level", __FILE__, __LINE__);

	const ld_sizef viewport = {800.0f, 600.0f};
	double u = 0.0;
	double v = 0.0;

	// The pixel under the middle of the viewport is the pixel the camera is pointed at. This is the
	// property that makes every other one meaningful: if the centre drifts, nothing else is aimed.
	df_expect_bool_eq(t, true, df_panorama_view_texel_at(&view, 400.0, 300.0, viewport, &sphere, &u, &v),
	                  "the centre samples the sphere", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2000, (int32_t)llround(u), "and lands on the middle column", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1000, (int32_t)llround(v), "and on the middle row", __FILE__, __LINE__);

	// Off centre it must not merely be "somewhere else": a pixel to the right of centre is east of
	// it, and one above is north. A symmetric check would pass for a mirrored projection too.
	double right_u = 0.0;
	double right_v = 0.0;
	df_expect_bool_eq(t, true, df_panorama_view_texel_at(&view, 700.0, 300.0, viewport, &sphere, &right_u, &right_v),
	                  "so does one to its right", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, right_u > u, "which is further east", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1000, (int32_t)llround(right_v), "on the same row", __FILE__, __LINE__);

	double above_u = 0.0;
	double above_v = 0.0;
	df_expect_bool_eq(t, true, df_panorama_view_texel_at(&view, 400.0, 100.0, viewport, &sphere, &above_u, &above_v),
	                  "and one above it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, above_v < v, "which is further north", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2000, (int32_t)llround(above_u), "in the same column", __FILE__, __LINE__);

	// Crossing the viewport turns by exactly one field of view, which is what "grab the world and
	// drag it" means. Dragging right brings what was to the west into view, so the camera turns west.
	const df_panorama_view start = view;
	df_panorama_view_drag(&view, (ld_pointf){viewport.width, 0.0f}, viewport, &start);
	df_expect_i32_eq(t, (int32_t)llround(-df_panorama_view_fov_degrees(&start) * 1000.0),
	                 (int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI * 1000.0),
	                 "a drag of one viewport width turns by one field of view", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_panorama_view_pitch(&view), "and does not tilt", __FILE__, __LINE__);

	// The drag is recomputed from its origin, so re-applying the same total delta is idempotent -
	// a coalesced or dropped move message cannot change where it ends up.
	const double after_first = df_panorama_view_yaw(&view);
	df_panorama_view_drag(&view, (ld_pointf){viewport.width, 0.0f}, viewport, &start);
	df_expect_i32_eq(t, (int32_t)llround(after_first * 1e6), (int32_t)llround(df_panorama_view_yaw(&view) * 1e6),
	                 "and repeats to the same place", __FILE__, __LINE__);

	// A vertical drag turns by the same amount per pixel, and straight up and straight down are both
	// reachable without rolling past. Two viewport widths is 170 degrees of turn, so the clamp is
	// what stops it rather than the drag running out.
	df_panorama_view_drag(&view, (ld_pointf){0.0f, viewport.width}, viewport, &start);
	df_expect_i32_eq(t, (int32_t)llround(df_panorama_view_fov_degrees(&start)),
	                 (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "dragging down one width looks up by one field of view", __FILE__, __LINE__);
	df_panorama_view_drag(&view, (ld_pointf){0.0f, viewport.width * 2.0f}, viewport, &start);
	df_expect_i32_eq(t, 90, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "and further looks straight up, no more", __FILE__, __LINE__);
	df_panorama_view_drag(&view, (ld_pointf){0.0f, -viewport.width * 2.0f}, viewport, &start);
	df_expect_i32_eq(t, -90, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "dragging up looks straight down, no more", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// zoom.md: inside a sphere there is no pixel to be one-to-one with, so the ladder is a field of
// view. Its wide end is the floor, the same shape as L2 stepping out to Fit.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_step_the_panorama_field_of_view_ladder(dd_test* t)
{
	df_panorama_view view;
	df_panorama_view_init(&view);
	df_expect_i32_eq(t, (int32_t)llround(DF_PANORAMA_DEFAULT_FOV_DEG),
	                 (int32_t)llround(df_panorama_view_fov_degrees(&view)), "a new view opens at the default", __FILE__,
	                 __LINE__);

	df_expect_bool_eq(t, true, df_panorama_view_step_fov(&view, 1), "stepping in is a step", __FILE__, __LINE__);
	df_expect_i32_eq(t, 70, (int32_t)llround(df_panorama_view_fov_degrees(&view)), "and narrows to the next stop",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_panorama_view_step_fov(&view, -1), "stepping out is a step", __FILE__, __LINE__);
	df_expect_i32_eq(t, 85, (int32_t)llround(df_panorama_view_fov_degrees(&view)),
	                 "and returns to the one it came from", __FILE__, __LINE__);

	// n steps in and n steps out returns exactly, as the zoom ladder's steps do (docs/zoom.md#scale-and-pan).
	for (int32_t i = 0; i < 4; ++i)
	{
		(void)df_panorama_view_step_fov(&view, 1);
	}
	for (int32_t i = 0; i < 4; ++i)
	{
		(void)df_panorama_view_step_fov(&view, -1);
	}
	df_expect_i32_eq(t, 85, (int32_t)llround(df_panorama_view_fov_degrees(&view)),
	                 "four in and four out is where it started", __FILE__, __LINE__);

	// The narrow end holds rather than stepping past; the wide end reports that there is nowhere
	// wider, which is what makes the caller leave the projection instead of pretending.
	for (int32_t i = 0; i < 20; ++i)
	{
		(void)df_panorama_view_step_fov(&view, 1);
	}
	df_expect_i32_eq(t, (int32_t)llround(DF_PANORAMA_MIN_FOV_DEG),
	                 (int32_t)llround(df_panorama_view_fov_degrees(&view)), "the narrow end holds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_panorama_view_step_fov(&view, 1), "and reports a step it did not need to take",
	                  __FILE__, __LINE__);

	for (int32_t i = 0; i < 20; ++i)
	{
		(void)df_panorama_view_step_fov(&view, -1);
	}
	df_expect_i32_eq(t, (int32_t)llround(DF_PANORAMA_MAX_FOV_DEG),
	                 (int32_t)llround(df_panorama_view_fov_degrees(&view)), "the wide end is the floor", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_panorama_view_step_fov(&view, -1), "and stepping out from it leaves the projection",
	                  __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// zoom.md: under a held button the viewport maps the whole file and the pointer picks the direction.
// This is the gesture press-and-hold has always had, applied to a sphere rather than a rectangle.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_aim_a_projected_panorama_with_a_held_pointer(dd_test* t)
{
	const df_panorama_geometry sphere = {4000, 2000, 0, 0, 4000, 2000};
	const ld_sizef viewport = {800.0f, 600.0f};

	df_panorama_view view;
	df_panorama_view_init(&view);
	df_panorama_view_reset(&view, &sphere);

	// The middle of the viewport is the middle of the file, and the ends are its ends. A press
	// anywhere therefore looks at what was under the pointer, which is what makes the gesture
	// positional rather than relative.
	df_panorama_view_aim(&view, (ld_pointf){400.0f, 300.0f}, viewport, &sphere);
	df_expect_i32_eq(t, 0, (int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI),
	                 "the middle aims at the middle", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI), "and level",
	                 __FILE__, __LINE__);

	df_panorama_view_aim(&view, (ld_pointf){800.0f, 300.0f}, viewport, &sphere);
	df_expect_i32_eq(t, 180, abs((int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI)),
	                 "the right edge aims at the far side", __FILE__, __LINE__);

	df_panorama_view_aim(&view, (ld_pointf){0.0f, 300.0f}, viewport, &sphere);
	df_expect_i32_eq(t, 180, abs((int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI)),
	                 "and so does the left, from the other way", __FILE__, __LINE__);

	// Asymmetric probes: a quarter across is a quarter round, east of centre and not west.
	df_panorama_view_aim(&view, (ld_pointf){600.0f, 300.0f}, viewport, &sphere);
	df_expect_i32_eq(t, 90, (int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI),
	                 "a quarter to the right is a quarter turn east", __FILE__, __LINE__);
	df_panorama_view_aim(&view, (ld_pointf){200.0f, 300.0f}, viewport, &sphere);
	df_expect_i32_eq(t, -90, (int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI),
	                 "and a quarter to the left is a quarter west", __FILE__, __LINE__);

	df_panorama_view_aim(&view, (ld_pointf){400.0f, 0.0f}, viewport, &sphere);
	df_expect_i32_eq(t, 90, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "the top aims straight up", __FILE__, __LINE__);
	df_panorama_view_aim(&view, (ld_pointf){400.0f, 600.0f}, viewport, &sphere);
	df_expect_i32_eq(t, -90, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "and the bottom straight down", __FILE__, __LINE__);

	// A partial panorama maps its own coverage, not the whole sphere: crossing the viewport must
	// reach the ends of what the file holds and no further, or most of the gesture would aim at
	// nothing.
	const df_panorama_geometry strip = df_panorama_geometry_assumed((ld_size){4000, 400});
	df_panorama_view_aim(&view, (ld_pointf){400.0f, 0.0f}, viewport, &strip);
	df_expect_i32_eq(t, 18, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "the top of a strip aims at the top of the strip", __FILE__, __LINE__);
	df_panorama_view_aim(&view, (ld_pointf){400.0f, 600.0f}, viewport, &strip);
	df_expect_i32_eq(t, -18, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "and the bottom at its bottom", __FILE__, __LINE__);

	// Off the edge is clamped rather than wrapped: a pointer dragged outside the element must not
	// spin the view round.
	df_panorama_view_aim(&view, (ld_pointf){-500.0f, -500.0f}, viewport, &sphere);
	df_expect_i32_eq(t, 180, abs((int32_t)llround(df_panorama_view_yaw(&view) * 180.0 / DF_PANORAMA_PI)),
	                 "a pointer off the left clamps to the edge", __FILE__, __LINE__);
	df_expect_i32_eq(t, 90, (int32_t)llround(df_panorama_view_pitch(&view) * 180.0 / DF_PANORAMA_PI),
	                 "and off the top clamps to straight up", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// metadata.md: a phone panorama is almost never a whole sphere. Treating a strip as one bends its
// horizon, which is the visible defect this arithmetic exists to prevent.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_place_a_partial_panorama_on_the_sphere(dd_test* t)
{
	// 360 degrees round, 36 degrees tall, sitting on the horizon.
	const df_panorama_geometry strip = df_panorama_geometry_assumed((ld_size){4000, 400});
	df_expect_i32_eq(t, 4000, strip.full_width, "the pixels span the full circle", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2000, strip.full_height, "so the notional sphere is 2:1", __FILE__, __LINE__);
	df_expect_i32_eq(t, 800, strip.cropped_top, "and the strip sits on the horizon", __FILE__, __LINE__);
	df_expect_i32_eq(t, 18, (int32_t)llround(df_panorama_latitude_at_top(&strip) * 180.0 / DF_PANORAMA_PI),
	                 "18 north at its top", __FILE__, __LINE__);
	df_expect_i32_eq(t, 36, (int32_t)llround(df_panorama_latitude_span(&strip) * 180.0 / DF_PANORAMA_PI),
	                 "36 degrees of sky in all", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)llround(df_panorama_center_latitude(&strip) * 180.0 / DF_PANORAMA_PI),
	                 "centred on the horizon", __FILE__, __LINE__);

	// A true 2:1 sphere is the identity, so the assumption costs nothing where it is not needed.
	const df_panorama_geometry whole = df_panorama_geometry_assumed((ld_size){4000, 2000});
	df_expect_i32_eq(t, 2000, whole.full_height, "a 2:1 image is taken as the whole sphere", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, whole.cropped_top, "with nothing missing above it", __FILE__, __LINE__);

	// Sphere the file does not hold is not sampled: it reads as absence, not as the nearest pixel.
	double u = 0.0;
	double v = 0.0;
	df_expect_bool_eq(t, false, df_panorama_texel_at(&strip, 0.0, 60.0 * DF_PANORAMA_PI / 180.0, &u, &v),
	                  "60 north is not in the strip", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_panorama_texel_at(&strip, 0.0, 0.0, &u, &v), "the horizon is", __FILE__, __LINE__);
	df_expect_i32_eq(t, 200, (int32_t)llround(v), "half way down it", __FILE__, __LINE__);

	// A declaration that contradicts the pixels describes a different file, so it is refused rather
	// than drawn: this is what stops a stale or copied GPano block bending the picture.
	const df_panorama_geometry lying = {4000, 2000, 0, 800, 4000, 400};
	df_expect_bool_eq(t, true, df_panorama_geometry_is_valid(&lying), "the declaration is self-consistent", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 400, df_panorama_geometry_resolve(&lying, (ld_size){4000, 400}).cropped_height,
	                 "and is kept when it matches the pixels", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2000, df_panorama_geometry_resolve(&lying, (ld_size){4000, 2000}).cropped_height,
	                 "but replaced when it does not", __FILE__, __LINE__);

	// A crop that runs off the full panorama is not a declaration at all.
	const df_panorama_geometry impossible = {4000, 2000, 3900, 0, 400, 2000};
	df_expect_bool_eq(t, false, df_panorama_geometry_is_valid(&impossible), "a crop past the edge declares nothing",
	                  __FILE__, __LINE__);

	// A file that closes the circle covers all of it. Writers round these numbers, so one a pixel
	// short of the full turn is still seamless - and it has to be *covered* to the full turn, not
	// merely blended across, or the join shows a hairline of background instead of a picture.
	const df_panorama_geometry rounded = {4000, 2000, 0, 800, 3999, 400};
	df_expect_bool_eq(t, true, df_panorama_wraps_longitude(&rounded), "a pixel short of the turn still closes it",
	                  __FILE__, __LINE__);

	const ld_sizef square = {600.0f, 600.0f};
	df_panorama_view seam_view;
	df_panorama_view_init(&seam_view);
	df_panorama_view_reset(&seam_view, &rounded);

	const draw_panorama_params wrapped = df_panorama_shader_params(&rounded, &seam_view, square);
	df_expect_near(t, 1.0, (double)wrapped.u_scale, 1e-6, "so its coverage is the whole turn", __FILE__, __LINE__);

	// And a genuinely partial file is still scaled by its own crop, or half a sphere would be
	// stretched across all of it.
	const df_panorama_geometry strip_half = {4000, 2000, 0, 800, 2000, 400};
	df_expect_bool_eq(t, false, df_panorama_wraps_longitude(&strip_half), "half a turn does not close the circle",
	                  __FILE__, __LINE__);
	df_expect_near(t, 2.0, (double)df_panorama_shader_params(&strip_half, &seam_view, square).u_scale, 1e-6,
	               "and it covers half of what a full file would", __FILE__, __LINE__);
}

static void should_refresh_same_path_panorama_declaration_without_resetting_view(dd_test* t)
{
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	if (!DD_EXPECT(t, display != NULL))
	{
		df_common_display_state_free(&common);
		return;
	}

	const dd_string path = df_intern(df_cs("c:\\same-path-panorama.jpg"));
	const dd_string other_path = df_intern(df_cs("c:\\other-panorama.jpg"));
	const df_panorama_geometry old_decl = {4000, 2000, 0, 0, 4000, 2000};
	const df_panorama_geometry stale_decl = {4000, 2000, 100, 0, 2000, 1000};
	const df_panorama_geometry new_decl = {8000, 5000, 0, 500, 8000, 4000};
	const df_panorama_geometry same_size_decl = {8000, 5000, 0, 750, 8000, 4000};

	df_display_state_panorama_item(display, path, (ld_size){4000, 2000}, 1);
	df_display_state_panorama_geometry(display, path, &old_decl, (ld_size){4000, 2000}, 1);
	df_expect_bool_eq(t, true, common.panorama.resolved, "the first declaration resolves", __FILE__, __LINE__);

	const df_panorama_view start = common.panorama.view;
	df_panorama_view_drag(&common.panorama.view, (ld_pointf){400.0f, 0.0f}, (ld_sizef){800.0f, 600.0f}, &start);
	const double yaw = df_panorama_view_yaw(&common.panorama.view);
	common.panorama.flat = true;

	df_display_state_panorama_item(display, path, (ld_size){8000, 4000}, 2);
	df_expect_bool_eq(t, false, common.panorama.resolved, "changed same-path dimensions need a new declaration",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, common.panorama.flat, "the user's flat choice is retained for the same path", __FILE__,
	                  __LINE__);
	expect_zoom_near(t, yaw, df_panorama_view_yaw(&common.panorama.view), "the camera is retained for the same path",
	                 __FILE__, __LINE__);

	df_display_state_panorama_geometry(display, path, &stale_decl, (ld_size){4000, 2000}, 1);
	df_expect_bool_eq(t, false, common.panorama.resolved, "a stale declaration for the old source cannot win", __FILE__,
	                  __LINE__);

	df_display_state_panorama_geometry(display, path, &new_decl, (ld_size){8000, 4000}, 2);
	df_expect_bool_eq(t, true, common.panorama.resolved, "the latest declaration resolves", __FILE__, __LINE__);
	df_expect_i32_eq(t, new_decl.cropped_top, common.panorama.geometry.cropped_top, "the latest crop is applied",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, common.panorama.flat, "the declaration does not reset the flat choice", __FILE__,
	                  __LINE__);
	expect_zoom_near(t, yaw, df_panorama_view_yaw(&common.panorama.view), "the declaration does not reset the camera",
	                 __FILE__, __LINE__);

	df_display_state_panorama_item(display, path, (ld_size){8000, 4000}, 3);
	df_expect_bool_eq(t, false, common.panorama.resolved, "same-size source revision needs a new declaration", __FILE__,
	                  __LINE__);
	df_display_state_panorama_geometry(display, path, &same_size_decl, (ld_size){8000, 4000}, 3);
	df_expect_i32_eq(t, same_size_decl.cropped_top, common.panorama.geometry.cropped_top,
	                 "same-size declaration edits are applied", __FILE__, __LINE__);
	expect_zoom_near(t, yaw, df_panorama_view_yaw(&common.panorama.view),
	                 "same-path declaration edits still keep the camera", __FILE__, __LINE__);

	df_display_state_panorama_item(display, other_path, (ld_size){8000, 4000}, 4);
	const df_panorama_view other_start = common.panorama.view;
	df_panorama_view_drag(&common.panorama.view, (ld_pointf){400.0f, 0.0f}, (ld_sizef){800.0f, 600.0f}, &other_start);
	df_display_state_panorama_geometry(display, other_path, &same_size_decl, (ld_size){8000, 4000}, 4);
	expect_zoom_near(t, 0.0, df_panorama_view_yaw(&common.panorama.view),
	                 "a new panorama recentres when its declaration arrives", __FILE__, __LINE__);

	df_display_state_release(display);
	df_common_display_state_free(&common);
}

/* ---- Source space, stand-in, crop mapping, and selector tests ------------------------------------------------ */

///////////////////////////////////////////////////////////////////////////////////////////////////
// product.md: a rectangle drawn on the picture belongs to the picture, not to the window. Held in
// source space it survives a resize, a layout change and a zoom; held in client space it would slide
// off the subject the moment any of the three happened, which would be worse than having none.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_hold_a_drawn_region_in_source_space(dd_test* t)
{
	const ld_sizef source = {4000.0f, 3000.0f};

	// The picture fitted into a small window, and the same picture after the window was resized and
	// the layout moved it. Nothing about the rectangle the user drew has changed.
	const ld_rectf fitted = {100.0f, 50.0f, 400.0f, 300.0f};
	const ld_rectf resized = {0.0f, 120.0f, 1200.0f, 900.0f};

	const ld_rectf drawn = df_client_rect_to_source((ld_rectf){200.0f, 125.0f, 100.0f, 75.0f}, fitted, source);

	expect_zoom_near(t, 1000.0, drawn.x, "region left in source pixels", __FILE__, __LINE__);
	expect_zoom_near(t, 750.0, drawn.y, "region top in source pixels", __FILE__, __LINE__);
	expect_zoom_near(t, 1000.0, drawn.width, "region width in source pixels", __FILE__, __LINE__);
	expect_zoom_near(t, 750.0, drawn.height, "region height in source pixels", __FILE__, __LINE__);

	// Round trip through the layout it was drawn in.
	const ld_rectf back = df_source_rect_to_client(drawn, fitted, source);
	expect_zoom_near(t, 200.0, back.x, "round trip left", __FILE__, __LINE__);
	expect_zoom_near(t, 125.0, back.y, "round trip top", __FILE__, __LINE__);
	expect_zoom_near(t, 100.0, back.width, "round trip width", __FILE__, __LINE__);
	expect_zoom_near(t, 75.0, back.height, "round trip height", __FILE__, __LINE__);

	// The layout changes and the rectangle still covers the same quarter of the same picture, which
	// is the whole point of storing it in source space.
	const ld_rectf after = df_source_rect_to_client(drawn, resized, source);
	expect_zoom_near(t, 300.0, after.x, "the same pixels after a resize", __FILE__, __LINE__);
	expect_zoom_near(t, 345.0, after.y, "the same pixels after a resize", __FILE__, __LINE__);
	expect_zoom_near(t, 300.0, after.width, "the same pixels after a resize", __FILE__, __LINE__);
	expect_zoom_near(t, 225.0, after.height, "the same pixels after a resize", __FILE__, __LINE__);

	// A drag runs in whichever direction the pointer went, and it is clamped to the picture rather
	// than naming pixels that are not there.
	const ld_rectf backwards = df_client_rect_to_source((ld_rectf){300.0f, 200.0f, -100.0f, -75.0f}, fitted, source);
	expect_zoom_near(t, 1000.0, backwards.x, "a backwards drag is still a rectangle", __FILE__, __LINE__);
	expect_zoom_near(t, 1000.0, backwards.width, "a backwards drag is still a rectangle", __FILE__, __LINE__);

	const ld_rectf overhanging = df_client_rect_to_source((ld_rectf){50.0f, 25.0f, 600.0f, 450.0f}, fitted, source);
	expect_zoom_near(t, 0.0, overhanging.x, "clamped to the left edge", __FILE__, __LINE__);
	expect_zoom_near(t, 0.0, overhanging.y, "clamped to the top edge", __FILE__, __LINE__);
	expect_zoom_near(t, source.width, overhanging.width, "clamped to the right edge", __FILE__, __LINE__);
	expect_zoom_near(t, source.height, overhanging.height, "clamped to the bottom edge", __FILE__, __LINE__);

	// Moving it stops at the edge rather than carrying it off the picture.
	const ld_rectf moved = df_offset_source_rect(drawn, (ld_pointf){5000.0f, 5000.0f}, source);
	expect_zoom_near(t, 3000.0, moved.x, "a move stops at the right edge", __FILE__, __LINE__);
	expect_zoom_near(t, 2250.0, moved.y, "a move stops at the bottom edge", __FILE__, __LINE__);
	expect_zoom_near(t, drawn.width, moved.width, "a move does not resize it", __FILE__, __LINE__);
	expect_zoom_near(t, drawn.height, moved.height, "a move does not resize it", __FILE__, __LINE__);

	const ld_rectf moved_back = df_offset_source_rect(drawn, (ld_pointf){-5000.0f, -5000.0f}, source);
	expect_zoom_near(t, 0.0, moved_back.x, "and at the left edge", __FILE__, __LINE__);
	expect_zoom_near(t, 0.0, moved_back.y, "and at the top edge", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The destination a pane is laid out for is shaped by what the item is; the surface drawn into it is
// whatever has arrived so far. A stand-in staged before the decode need not be that shape - an
// embedded thumbnail is stored verbatim and cameras routinely write a padded 4:3 for a 3:2 frame -
// and stretching it distorted the picture until the decode landed. That read as a compare-mode
// defect because the carried pane is the one with a picture to distort, but nothing here is about
// comparing, so nothing here may be made compare-specific.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_fit_a_stand_in_rather_than_stretch_it(dd_test* t)
{
	// The pane, laid out from the indexed dimensions of a 3:2 photograph.
	const ld_rectf pane = {100.0f, 50.0f, 900.0f, 600.0f};

	// The real decode has the shape the pane was laid out for, so nothing moves. A fit that
	// letterboxed here would put bars around every correctly shaped image ever drawn.
	const ld_rectf real_fit = df_fit_preserving_aspect(pane, (ld_sizef){3000.0f, 2000.0f});
	df_expect_bool_eq(t, true,
	                  real_fit.x == pane.x && real_fit.y == pane.y && real_fit.width == pane.width &&
	                      real_fit.height == pane.height,
	                  "the real image fills its pane", __FILE__, __LINE__);

	// A scaled-down decode is the same shape, and integer division makes it a fraction off. One
	// device pixel of disagreement is rounding, not a different shape.
	const ld_rectf rounded_fit = df_fit_preserving_aspect(pane, (ld_sizef){1000.0f, 667.0f});
	df_expect_bool_eq(t, true,
	                  rounded_fit.x == pane.x && rounded_fit.y == pane.y && rounded_fit.width == pane.width &&
	                      rounded_fit.height == pane.height,
	                  "a rounded decode still fills it", __FILE__, __LINE__);

	// The padded embedded thumbnail. Stretched it was a 12 per cent distortion; fitted it keeps the
	// subject's shape and gives back the height it does not fill.
	const ld_rectf stand_in = df_fit_preserving_aspect(pane, (ld_sizef){160.0f, 120.0f});
	expect_zoom_near(t, 800.0, stand_in.width, "the stand-in keeps its own aspect", __FILE__, __LINE__);
	expect_zoom_near(t, 600.0, stand_in.height, "and takes the height it can", __FILE__, __LINE__);
	expect_zoom_near(t, 150.0, stand_in.x, "centred in the pane it was given", __FILE__, __LINE__);
	expect_zoom_near(t, 50.0, stand_in.y, "centred in the pane it was given", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, stand_in.width / stand_in.height > 1.3f && stand_in.width / stand_in.height < 1.34f,
	                  "which is 4:3, not the 3:2 the pane was laid out for", __FILE__, __LINE__);

	// The other way round: a stand-in taller than the destination is bounded by the width.
	const ld_rectf tall = df_fit_preserving_aspect(pane, (ld_sizef){600.0f, 800.0f});
	expect_zoom_near(t, 450.0, tall.width, "a tall stand-in is bounded by the height", __FILE__, __LINE__);
	expect_zoom_near(t, 600.0, tall.height, "a tall stand-in is bounded by the height", __FILE__, __LINE__);
	expect_zoom_near(t, 325.0, tall.x, "and is centred", __FILE__, __LINE__);

	// Nothing to fit says nothing about the destination, so the destination is what is used.
	const ld_rectf unmeasured = df_fit_preserving_aspect(pane, (ld_sizef){0.0f, 0.0f});
	df_expect_bool_eq(t, true,
	                  unmeasured.x == pane.x && unmeasured.y == pane.y && unmeasured.width == pane.width &&
	                      unmeasured.height == pane.height,
	                  "an unmeasured surface changes nothing", __FILE__, __LINE__);
	const ld_rectf empty_pane = df_fit_preserving_aspect((ld_rectf){0.0f, 0.0f, 0.0f, 0.0f},
	                                                     (ld_sizef){160.0f, 120.0f});
	df_expect_bool_eq(t, true, empty_pane.width <= 0.0f || empty_pane.height <= 0.0f, "an empty pane draws nothing",
	                  __FILE__, __LINE__);
}

static bool expect_rectd_near(dd_test* t, df_rectd actual, double x, double y, double w, double h, const char* message,
                              const char* file, int line)
{
	if (!expect_zoom_near(t, x, actual.x, message, file, line))
	{
		return false;
	}
	if (!expect_zoom_near(t, y, actual.y, message, file, line))
	{
		return false;
	}
	if (!expect_zoom_near(t, w, actual.width, message, file, line))
	{
		return false;
	}
	return expect_zoom_near(t, h, actual.height, message, file, line);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// A crop quad's positions are stored pixels; its corner order carries the orientation. A region the
// user drew is in the space the picture was drawn in, which with show_rotated on is the upright one.
// Permuting the corners reorders points and cannot move them between two spaces, so a rotated
// capture would crop pixels the user never selected - and Edit's preview would be the first place
// anyone found out.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_map_a_drawn_region_onto_stored_pixels(dd_test* t)
{
	// A portrait phone photograph: stored 4000x3000 landscape, displayed 3000x4000 upright.
	const ld_size stored = {4000, 3000};

	// The unrotated case must be left exactly where it was, or every ordinary photograph moves.
	const df_quadd unrot = df_edit_view_state_crop_from_displayed_rect((df_rectd){0.25, 0.5, 0.25, 0.25}, stored,
	                                                                   DD_ORIENTATION_TOP_LEFT, true);
	expect_rectd_near(t, df_quadd_bounding_rect(unrot), 1000.0, 1500.0, 1000.0, 750.0,
	                  "an unrotated capture is not moved", __FILE__, __LINE__);

	// With show_rotated off the picture is drawn in its stored orientation, so the fractions are
	// already fractions of the stored picture and only the corner order carries the rotation.
	const df_quadd not_turned = df_edit_view_state_crop_from_displayed_rect((df_rectd){0.25, 0.5, 0.25, 0.25}, stored,
	                                                                        DD_ORIENTATION_RIGHT_TOP, false);
	expect_rectd_near(t, df_quadd_bounding_rect(not_turned), 1000.0, 1500.0, 1000.0, 750.0,
	                  "already stored space when the picture is not turned", __FILE__, __LINE__);

	// One asymmetric probe per orientation, mapped by hand from the EXIF definition. A symmetric
	// probe would pass under any orientation's formula, so it would pin nothing: the quarter chosen
	// here lands in a different corner of the stored picture for every one of the seven.
	// Displayed rect is the top-left quarter-ish block {0.0, 0.0, 0.25, 0.5} of the displayed extent.
	typedef struct probe
	{
		dd_orientation orientation;
		double x;
		double y;
		double w;
		double h;
	} probe;

	// Non-flipping: displayed extent is 4000x3000, so the block is 1000x1500 at the displayed origin.
	static const probe upright_probes[] = {
		{DD_ORIENTATION_TOP_RIGHT, 3000.0, 0.0, 1000.0, 1500.0},
		{DD_ORIENTATION_BOTTOM_RIGHT, 3000.0, 1500.0, 1000.0, 1500.0},
		{DD_ORIENTATION_BOTTOM_LEFT, 0.0, 1500.0, 1000.0, 1500.0},
	};

	for (size_t i = 0; i < sizeof upright_probes / sizeof upright_probes[0]; ++i)
	{
		const probe* p = &upright_probes[i];
		const df_quadd q = df_edit_view_state_crop_from_displayed_rect((df_rectd){0.0, 0.0, 0.25, 0.5}, stored,
		                                                               p->orientation, true);
		expect_rectd_near(t, df_quadd_bounding_rect(q), p->x, p->y, p->w, p->h,
		                  "the displayed top-left block lands where the orientation says", __FILE__, __LINE__);
	}

	// Flipping: displayed extent is 3000x4000, so the block is 750x2000 and the axes swap on the way
	// back, giving a 2000x750 rectangle in stored space.
	static const probe turned_probes[] = {
		{DD_ORIENTATION_LEFT_TOP, 0.0, 0.0, 2000.0, 750.0},
		{DD_ORIENTATION_RIGHT_TOP, 0.0, 2250.0, 2000.0, 750.0},
		{DD_ORIENTATION_RIGHT_BOTTOM, 2000.0, 2250.0, 2000.0, 750.0},
		{DD_ORIENTATION_LEFT_BOTTOM, 2000.0, 0.0, 2000.0, 750.0},
	};

	for (size_t i = 0; i < sizeof turned_probes / sizeof turned_probes[0]; ++i)
	{
		const probe* p = &turned_probes[i];
		const df_quadd q = df_edit_view_state_crop_from_displayed_rect((df_rectd){0.0, 0.0, 0.25, 0.5}, stored,
		                                                               p->orientation, true);
		expect_rectd_near(t, df_quadd_bounding_rect(q), p->x, p->y, p->w, p->h,
		                  "the displayed top-left block lands where the orientation says", __FILE__, __LINE__);
	}

	// Whatever the orientation, the whole displayed picture is the whole stored picture. That is the
	// invariant every one of the seven maps has to satisfy on top of landing in the right corner.
	for (size_t i = 0; i < sizeof upright_probes / sizeof upright_probes[0]; ++i)
	{
		const df_quadd q = df_edit_view_state_crop_from_displayed_rect((df_rectd){0.0, 0.0, 1.0, 1.0}, stored,
		                                                               upright_probes[i].orientation, true);
		expect_rectd_near(t, df_quadd_bounding_rect(q), 0.0, 0.0, (double)stored.width, (double)stored.height,
		                  "all of it is all of it", __FILE__, __LINE__);
	}

	for (size_t i = 0; i < sizeof turned_probes / sizeof turned_probes[0]; ++i)
	{
		const df_quadd q = df_edit_view_state_crop_from_displayed_rect((df_rectd){0.0, 0.0, 1.0, 1.0}, stored,
		                                                               turned_probes[i].orientation, true);
		expect_rectd_near(t, df_quadd_bounding_rect(q), 0.0, 0.0, (double)stored.width, (double)stored.height,
		                  "all of it is all of it", __FILE__, __LINE__);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// zoom.md: looking around a panorama moves what is centred and nothing else. No button was pressed,
// so the sweep must not answer the question of scale on the user's behalf: setting an explicit scale
// would silently discard a chosen Fit width or Fill, which then stops re-fitting on every later
// resize.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_look_around_without_choosing_a_scale(dd_test* t)
{
	const ld_sizef wide = {12000.0f, 1000.0f};
	const ld_sizef viewport = {1600.0f, 900.0f};

	// Crossing the viewport sweeps the whole width, and the ends are the ends.
	const ld_pointf middle = df_zoom_look_around_center((ld_pointf){800.0f, 450.0f}, wide, viewport, 1.0);
	expect_zoom_near(t, 0.5, middle.x, "the middle of the viewport is the middle of the picture", __FILE__, __LINE__);

	const ld_pointf right = df_zoom_look_around_center((ld_pointf){1600.0f, 450.0f}, wide, viewport, 1.0);
	expect_zoom_near(t, 1.0, right.x, "the right edge reaches the right end", __FILE__, __LINE__);

	const ld_pointf past = df_zoom_look_around_center((ld_pointf){2400.0f, -100.0f}, wide, viewport, 1.0);
	expect_zoom_near(t, 1.0, past.x, "and a pointer past it goes no further", __FILE__, __LINE__);

	// Scale decides the vertical axis, not the stored size. The same strip is 1000 tall at 100% in a
	// 900 viewport, so the pointer drives it; fitted to half that there is nothing to see above or
	// below, and following the pointer would only be jitter.
	expect_zoom_near(t, 0.0, df_zoom_look_around_center((ld_pointf){800.0f, 0.0f}, wide, viewport, 1.0).y,
	                 "a strip taller than the viewport follows the pointer up", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0, df_zoom_look_around_center((ld_pointf){800.0f, 900.0f}, wide, viewport, 1.0).y, "and down",
	                 __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_look_around_center((ld_pointf){800.0f, 0.0f}, wide, viewport, 0.5).y,
	                 "the same strip scaled to fit is pinned", __FILE__, __LINE__);
	expect_zoom_near(t, 0.5, df_zoom_look_around_center((ld_pointf){800.0f, 900.0f}, wide, viewport, 0.5).y,
	                 "wherever the pointer is", __FILE__, __LINE__);

	// And the sweep itself never chooses a scale, or a chosen Fit width stops re-fitting on resize.
	df_zoom_view_state state;
	df_zoom_view_state_init(&state);
	df_zoom_view_state_fit_width(&state, wide, viewport);
	const double fit_width_scale = df_zoom_view_state_explicit_scale(&state);

	df_zoom_view_state_set_center(&state, (df_pointd){0.75, 0.5});
	df_expect_bool_eq(t, true, df_zoom_view_state_mode(&state) == DF_ZOOM_SCALE_FIT_WIDTH,
	                  "a sweep does not choose a scale", __FILE__, __LINE__);
	expect_zoom_near(t, fit_width_scale, df_zoom_view_state_explicit_scale(&state),
	                 "and does not change the one in force", __FILE__, __LINE__);
	expect_zoom_near(t, 0.75, df_zoom_view_state_center(&state).x, "but it does move the centre", __FILE__, __LINE__);

	df_zoom_view_state_set_explicit(&state, 1.0, (df_pointd){0.5, 0.5});
	df_zoom_view_state_set_center(&state, (df_pointd){1.4, -0.2});
	df_expect_bool_eq(t, true, df_zoom_view_state_mode(&state) == DF_ZOOM_SCALE_EXPLICIT,
	                  "an explicit scale stays explicit", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0, df_zoom_view_state_explicit_scale(&state), "at the scale it already had", __FILE__,
	                 __LINE__);
	expect_zoom_near(t, 1.0, df_zoom_view_state_center(&state).x, "with the centre clamped to the end of the picture",
	                 __FILE__, __LINE__);
	expect_zoom_near(t, 0.0, df_zoom_view_state_center(&state).y, "and to the top", __FILE__, __LINE__);
}

static void should_accelerate_pan_from_drag_origin(dd_test* t)
{
	const ld_pointf accelerated = df_zoom_accelerate_pan((ld_pointf){3.0f, 4.0f}, 10.0);
	expect_zoom_near(t, 4.5, accelerated.x, "accelerated pan x", __FILE__, __LINE__);
	expect_zoom_near(t, 6.0, accelerated.y, "accelerated pan y", __FILE__, __LINE__);

	const ld_pointf dpi_scaled = df_zoom_accelerate_pan((ld_pointf){3.0f, 4.0f}, 20.0);
	expect_zoom_near(t, 3.75, dpi_scaled.x, "DPI-scaled ramp x", __FILE__, __LINE__);
	expect_zoom_near(t, 5.0, dpi_scaled.y, "DPI-scaled ramp y", __FILE__, __LINE__);
}

static void should_bound_auto_pan_velocity(dd_test* t)
{
	const df_pointd stopped = df_zoom_auto_pan_velocity((df_pointd){6.0, 8.0}, 12.0, 1200.0);
	expect_zoom_near(t, 0.0, stopped.x, "auto-pan dead zone x", __FILE__, __LINE__);
	expect_zoom_near(t, 0.0, stopped.y, "auto-pan dead zone y", __FILE__, __LINE__);
	const df_pointd moving = df_zoom_auto_pan_velocity((df_pointd){15.0, 20.0}, 12.0, 1200.0);
	expect_zoom_near(t, 62.4, moving.x, "auto-pan velocity x", __FILE__, __LINE__);
	expect_zoom_near(t, 83.2, moving.y, "auto-pan velocity y", __FILE__, __LINE__);
	const df_pointd capped = df_zoom_auto_pan_velocity((df_pointd){300.0, 400.0}, 12.0, 1200.0);
	expect_zoom_near(t, 720.0, capped.x, "auto-pan capped x", __FILE__, __LINE__);
	expect_zoom_near(t, 960.0, capped.y, "auto-pan capped y", __FILE__, __LINE__);
}

static void should_map_zoom_navigator_to_source_center(dd_test* t)
{
	const ld_pointf center = df_zoom_navigator_center((ld_pointf){50.0f, 25.0f}, (ld_sizef){200.0f, 100.0f});
	expect_zoom_near(t, 0.25, center.x, "navigator center x", __FILE__, __LINE__);
	expect_zoom_near(t, 0.25, center.y, "navigator center y", __FILE__, __LINE__);

	const ld_pointf clamped = df_zoom_navigator_center((ld_pointf){-10.0f, 120.0f}, (ld_sizef){200.0f, 100.0f});
	expect_zoom_near(t, 0.0, clamped.x, "navigator clamps left", __FILE__, __LINE__);
	expect_zoom_near(t, 1.0, clamped.y, "navigator clamps bottom", __FILE__, __LINE__);
}

static void should_orient_selector_thumbnails(dd_test* t)
{
	const ld_rect image_bounds = {0, 0, 100, 100};
	const ld_rect rotated = df_view_selector_thumbnail_destination((ld_size){4, 3}, image_bounds,
	                                                               DD_ORIENTATION_RIGHT_TOP, true);
	const ld_rect unrotated = df_view_selector_thumbnail_destination((ld_size){4, 3}, image_bounds,
	                                                                 DD_ORIENTATION_RIGHT_TOP, false);

	df_expect_bool_eq(t, true, (rotated.right - rotated.left) == 75 && (rotated.bottom - rotated.top) == 100,
	                  "oriented selector thumbnail fits as portrait", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (unrotated.right - unrotated.left) == 100 && (unrotated.bottom - unrotated.top) == 75,
	                  "unrotated selector thumbnail fits as landscape", __FILE__, __LINE__);
}

static bool is_file_item_filter(void* ctx, const df_item* i)
{
	(void)ctx;
	return !df_item_is_folder(i);
}

static void should_range_select_across_selector(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	uint64_t shown_keys[8];
	size_t shown_count = 0;
	uint64_t hidden_key = 0;

	for (size_t i = 0; i < fx->state.listing.order.count; ++i)
	{
		const df_item* item = df_listing_at_order(&fx->state.listing, i);
		if (!df_item_is_folder(item))
		{
			if (shown_count < 8)
			{
				shown_keys[shown_count++] = item->key;
			}
		}
		else if (hidden_key == 0)
		{
			hidden_key = item->key;
		}
	}

	if (!df_expect_bool_eq(t, true, shown_count > 4, "test folder has enough items for a range", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_view_selector_set_filter(is_file_item_filter, NULL);
	df_view_selector_activate((ld_size){800, 100});

	df_view_selector_set_selection_anchor(shown_keys[1]);
	df_item_set forward;
	df_item_set_init(&forward);
	if (DD_EXPECT_OK(t, df_view_selector_selection_range(shown_keys[4], &forward)))
	{
		df_expect_size_eq(t, 4, df_item_set_count(&forward), "range spans the anchor to the clicked item", __FILE__,
		                  __LINE__);
		if (df_item_set_count(&forward) > 0)
		{
			df_expect_u64_eq(t, shown_keys[4], df_item_set_at(&forward, 0)->key,
			                 "clicked item leads so focus follows the pointer", __FILE__, __LINE__);
		}
	}
	df_item_set_free(&forward);

	// A second shift click measures from the same anchor rather than pivoting on the previous click.
	df_item_set shortened;
	df_item_set_init(&shortened);
	if (DD_EXPECT_OK(t, df_view_selector_selection_range(shown_keys[2], &shortened)))
	{
		df_expect_size_eq(t, 2, df_item_set_count(&shortened), "a shift click does not move the anchor", __FILE__,
		                  __LINE__);
		if (df_item_set_count(&shortened) > 0)
		{
			df_expect_u64_eq(t, shown_keys[2], df_item_set_at(&shortened, 0)->key, "clicked item still leads", __FILE__,
			                 __LINE__);
		}
	}
	df_item_set_free(&shortened);

	df_item_set backward;
	df_item_set_init(&backward);
	if (DD_EXPECT_OK(t, df_view_selector_selection_range(shown_keys[0], &backward)))
	{
		df_expect_size_eq(t, 2, df_item_set_count(&backward), "range is measured backwards from the anchor", __FILE__,
		                  __LINE__);
		if (df_item_set_count(&backward) > 0)
		{
			df_expect_u64_eq(t, shown_keys[0], df_item_set_at(&backward, 0)->key,
			                 "clicked item leads when the range runs backwards", __FILE__, __LINE__);
		}
	}
	df_item_set_free(&backward);

	// An item the strip filtered out cannot be reached, so a task is never handed one it cannot write.
	if (hidden_key != 0)
	{
		df_item_set filtered;
		df_item_set_init(&filtered);
		(void)df_view_selector_selection_range(hidden_key, &filtered);
		df_expect_size_eq(t, 0, df_item_set_count(&filtered), "filtered items are not selectable", __FILE__, __LINE__);
		df_item_set_free(&filtered);
	}

	// A strip that is not on screen holds no items, so it neither claims item visibility nor queues
	// thumbnails for the view that is.
	df_view_selector_deactivate();
	df_item_set inactive;
	df_item_set_init(&inactive);
	(void)df_view_selector_selection_range(shown_keys[0], &inactive);
	df_expect_size_eq(t, 0, df_item_set_count(&inactive), "an inactive strip selects nothing", __FILE__, __LINE__);
	df_item_set_free(&inactive);

	df_view_selector_set_filter(NULL, NULL);
	df_test_fixture_destroy(fx);
}

static void should_reuse_selector_entries_with_one_lookup(dd_test* t)
{
	const size_t retained_count = 512;
	const df_selector_rebuild_stats stats = df_view_selector_test_rebuild_reuse(retained_count);

	df_expect_size_eq(t, retained_count, stats.lookup_entries, "each old entry is indexed once", __FILE__, __LINE__);
	df_expect_size_eq(t, retained_count + 1, stats.probes, "each incoming item is probed once", __FILE__, __LINE__);
	df_expect_size_eq(t, retained_count, stats.reused, "all retained entries are reused", __FILE__, __LINE__);
	df_expect_size_eq(t, retained_count, stats.preserved_markers, "reused entries keep their per-entry state", __FILE__,
	                  __LINE__);
}

static void should_bound_selector_retained_resources_to_visible_band(dd_test* t)
{
	const size_t item_count = 100;
	const ld_size extent = {100, 40};
	const int32_t item_width = 10;
	const int32_t scroll_x = 500;
	const size_t max_band_entries = (size_t)extent.width * 2 / (size_t)item_width + 4;

	const df_selector_resource_stats stats = df_view_selector_test_resource_retirement(item_count, extent, item_width,
	                                                                                   scroll_x);

	df_expect_size_eq(t, item_count, stats.before, "the test starts with one retained resource per visited entry",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, stats.after_retire <= max_band_entries, "scrolling retires resources outside the band",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, stats.after_retire, stats.after_stale_publish, "an off-band completion is rejected", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, stats.after_reentry_publish <= max_band_entries,
	                  "re-entering keeps retention bounded to the new band", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, stats.after_reentry_publish > 0, "the re-entered item can publish again", __FILE__,
	                  __LINE__);
}

/* ---- Display, media column, scroller, and hit-test controller tests ------------------------------------------ */

// Selecting an item the browser has already drawn must fill the panel from what the item already
// holds - its staged thumbnail surface and its indexed dimensions - rather than decoding again. No
// draw runs here, and nothing else in the selection path produces a surface, so a panel that has
// something to show can only have taken it from the item on the selecting thread.
static void should_show_selected_thumbnail_without_waiting(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	uint64_t photo_keys[4];
	size_t photo_count = 0;

	for (size_t i = 0; i < fx->state.listing.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&fx->state.listing.items, i);
		if (!df_item_is_folder(item) && df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP))
		{
			if (photo_count < 4)
			{
				photo_keys[photo_count++] = item->key;
			}
		}
	}

	if (!df_expect_bool_eq(t, true, photo_count >= 2, "test folder has photos to step between", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	// What the browser leaves on an item whose tile is on screen.
	df_item* target = df_listing_find(&fx->state.listing, photo_keys[0]);
	if (!DD_EXPECT(t, target != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	uint8_t target_path_buf[DF_PATH_CAP];
	const dd_string target_path = df_item_path(target, dd_slice_of(target_path_buf, sizeof target_path_buf));
	df_index_state_scan_item(&fx->index, target->folder, target_path, true, true, false, false, target->key, true,
	                         target->ft, false, true, false, NULL, 0);
	(void)df_async_drain(1024);
	df_item_stage_thumbnail_surface(target, false);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, true, (target->flags & DF_ITEM_HAS_THUMBNAIL) != 0, "the tile has its encoded thumbnail",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (target->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "the tile has its decoded thumbnail surface", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_metadata_of(target) != NULL, "the tile has its indexed metadata", __FILE__,
	                  __LINE__);

	df_view_state_select_item(&fx->state, target->key, false, false, false);
	df_view_state_update_selection(&fx->state);

	const df_display_state* d = fx->state.display;
	df_expect_bool_eq(t, true, d != NULL && d->selected_texture1 != NULL, "selecting built a display texture", __FILE__,
	                  __LINE__);
	if (d != NULL && d->selected_texture1 != NULL)
	{
		df_expect_bool_eq(t, true, df_texture_state_has_visual(d->selected_texture1),
		                  "the panel can draw the tile's thumbnail at once", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  d->selected_texture1->display_dimensions.width == 0 ||
		                      d->selected_texture1->display_dimensions.height == 0,
		                  "the panel knows the image's shape at once", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_texture_state_is_provisional(d->selected_texture1, fx->state.textures),
		                  "what it draws is still marked provisional", __FILE__, __LINE__);
	}

	df_item_clear_thumb_cache_for_tests();
	df_item_clear_thumb_cache_for_tests();
	df_test_fixture_destroy(fx);
}

// Issue #78 - a decoded video frame can carry non-square pixels, so the stored frame is not the
// shape the media box should be filled at. The reporter's file stores 528x560 and declares 4:3:
// fitting the destination to the texture letterboxed a correctly shaped box with a squeezed
// picture, which is why the thumbnail (whose aspect is baked into the bitmap) looked right while
// playback did not. A photo keeps its texture's shape, because a stand-in staged before the decode
// may not match the item's declared dimensions yet.
static void should_shape_video_by_its_display_dimensions(dd_test* t)
{
	const ld_size stored = {528, 560};   // what the frame decodes to
	const ld_size declared = {528, 396}; // 4:3, what the container declares

	char buf[64];
	ld_size r = df_calc_draw_shape(stored, declared, true);
	(void)snprintf(buf, sizeof buf, "%dx%d", r.width, r.height);
	df_expect_text_ieq(t, df_cs("528x396"), df_cs(buf), "video takes the declared shape", __FILE__, __LINE__);

	r = df_calc_draw_shape(stored, declared, false);
	(void)snprintf(buf, sizeof buf, "%dx%d", r.width, r.height);
	df_expect_text_ieq(t, df_cs("528x560"), df_cs(buf), "a photo keeps its texture's shape", __FILE__, __LINE__);

	// Before the container's dimensions are known there is nothing better than the texture, and a
	// zero shape would collapse the destination rather than letterbox it.
	r = df_calc_draw_shape(stored, (ld_size){0, 0}, true);
	(void)snprintf(buf, sizeof buf, "%dx%d", r.width, r.height);
	df_expect_text_ieq(t, df_cs("528x560"), df_cs(buf), "unknown display dimensions fall back", __FILE__, __LINE__);

	r = df_calc_draw_shape((ld_size){0, 0}, declared, true);
	(void)snprintf(buf, sizeof buf, "%dx%d", r.width, r.height);
	df_expect_text_ieq(t, df_cs("0x0"), df_cs(buf), "an empty texture stays empty", __FILE__, __LINE__);

	// Square pixels are the common case and must be left exactly alone.
	r = df_calc_draw_shape((ld_size){1920, 1080}, (ld_size){1920, 1080}, true);
	(void)snprintf(buf, sizeof buf, "%dx%d", r.width, r.height);
	df_expect_text_ieq(t, df_cs("1920x1080"), df_cs(buf), "square-pixel video is unchanged", __FILE__, __LINE__);
}

static void should_stage_neighbour_stand_ins(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MEDIA);
	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	uint64_t middle_key = 0;
	for (size_t n = 1; n + 1 < fx->state.listing.order.count; ++n)
	{
		const df_item* prev = df_listing_at_order(&fx->state.listing, n - 1);
		const df_item* curr = df_listing_at_order(&fx->state.listing, n);
		const df_item* next = df_listing_at_order(&fx->state.listing, n + 1);
		if (prev != NULL && curr != NULL && next != NULL && !df_item_is_folder(prev) && !df_item_is_folder(curr) &&
		    !df_item_is_folder(next))
		{
			middle_key = curr->key;
			break;
		}
	}

	if (!df_expect_bool_eq(t, true, middle_key != 0, "test folder has a file with file neighbours", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	// Nothing here has a thumbnail: the browser's batched database query is what normally supplies
	// them, and there is no browser in this view. Retiring the query leaves the display facing the
	// case that matters - an item with no encoded thumbnail to stand in for it.
	for (size_t i = 0; i < fx->state.listing.items.count; ++i)
	{
		df_item* item = (df_item*)df_array_at(&fx->state.listing.items, i);
		(void)df_item_begin_db_thumbnail_query(item);
	}

	df_view_state_select_item(&fx->state, middle_key, false, false, false);
	df_view_state_update_selection(&fx->state);
	(void)df_async_drain(1024);

	const df_item* previous = df_view_state_next_item(&fx->state, false);
	const df_item* next = df_view_state_next_item(&fx->state, true);

	df_expect_bool_eq(t, true, previous != NULL && next != NULL, "there are items to reach either side", __FILE__,
	                  __LINE__);
	if (previous != NULL && next != NULL)
	{
		df_expect_bool_eq(t, true, (previous->flags & DF_ITEM_HAS_THUMBNAIL) != 0,
		                  "the previous item's thumbnail was requested", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (next->flags & DF_ITEM_HAS_THUMBNAIL) != 0,
		                  "the next item's thumbnail was requested", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (previous->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
		                  "the previous item's stand-in is staged", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (next->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
		                  "the next item's stand-in is staged", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

// The items preview fills in as the file is read: the metadata blocks, and any property whose value
// was not in the index, are emitted long after the panel is laid out. Once the column is taller than
// the pane, none of that may move or resize what is already on screen - which is the shape of every
// jump reported against 1.27.1, where the media pane was the column's shrink target so each late row
// was paid for by shrinking the picture. While the column still fits, the composition stays centred,
// so a late row moves the media by half its own height and no more.
static void should_hold_media_column_still_as_detail_arrives(dd_test* t)
{
	df_media_column_item media = {(ld_size){200, 400}, true, {0, 0, 0, 0}};
	df_media_column_item group = {(ld_size){200, 20}, false, {0, 0, 0, 0}};
	df_media_column_item* priority[2] = {&media, &group};
	const ld_rect pane = {0, 0, 200, 600};

	// Enough detail to take the column past the pane, which is where a late row could have cost the
	// picture its height.
	df_media_column_item r1 = {(ld_size){200, 300}, false, {0, 0, 0, 0}};
	df_media_column_item r2 = {(ld_size){200, 300}, false, {0, 0, 0, 0}};
	df_media_column_item r3 = {(ld_size){200, 300}, false, {0, 0, 0, 0}};
	df_media_column_item* many_rows[2] = {&r1, &r2};

	const int32_t height_with_many = df_layout_media_column(priority, 2, many_rows, 2, priority, 2, pane, &media);
	const ld_rect overflowing_bounds = media.bounds;

	df_expect_i32_eq(t, pane.top, overflowing_bounds.top, "an overflowing column starts at the top of the pane",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 400, overflowing_bounds.bottom - overflowing_bounds.top, "the media keeps its own height",
	                 __FILE__, __LINE__);

	df_media_column_item* more_rows[3] = {&r1, &r2, &r3};
	const int32_t height_with_more = df_layout_media_column(priority, 2, more_rows, 3, priority, 2, pane, &media);

	df_expect_bool_eq(t, true,
	                  media.bounds.left == overflowing_bounds.left && media.bounds.top == overflowing_bounds.top &&
	                      media.bounds.right == overflowing_bounds.right &&
	                      media.bounds.bottom == overflowing_bounds.bottom,
	                  "detail past the pane height never moves the media", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, height_with_more > height_with_many, "detail grows the scrollable height instead",
	                  __FILE__, __LINE__);

	// While the column fits, it is centred as one composition, so the media gives up exactly half of
	// what the new row took and never any of its own height.
	(void)df_layout_media_column(priority, 2, NULL, 0, priority, 2, pane, &media);
	const ld_rect centred_bounds = media.bounds;

	df_expect_bool_eq(t, true, centred_bounds.top > pane.top, "a column that fits does not sit against the top",
	                  __FILE__, __LINE__);

	df_media_column_item small_row = {(ld_size){200, 40}, false, {0, 0, 0, 0}};
	df_media_column_item* one_row[1] = {&small_row};
	(void)df_layout_media_column(priority, 2, one_row, 1, priority, 2, pane, &media);

	df_expect_i32_eq(t, centred_bounds.bottom - centred_bounds.top, media.bounds.bottom - media.bounds.top,
	                 "a detail row never resizes the media", __FILE__, __LINE__);
	df_expect_i32_eq(t, centred_bounds.top - (40 + DF_PANEL_SPACING) / 2, media.bounds.top,
	                 "it moves the composition by half the row and its standard gap", __FILE__, __LINE__);
}

// The media shrinks to keep the first information group visible - a portrait image that took the
// whole pane pushed that group off the bottom, where nothing said it was there - and it stops at the
// half-pane floor rather than being centred off the top of an overflowing column.
static void should_fit_the_whole_primary_block_in_the_media_column(dd_test* t)
{
	const ld_rect pane = {0, 0, 200, 300};

	// Portrait: taller than the pane on its own, so the media must give way.
	df_media_column_item tall_media = {(ld_size){200, 400}, true, {0, 0, 0, 0}};
	df_media_column_item tall_middle = {(ld_size){200, 20}, false, {0, 0, 0, 0}};
	df_media_column_item tall_toggle = {(ld_size){200, 20}, false, {0, 0, 0, 0}};
	df_media_column_item* tall_priority[3] = {&tall_media, &tall_middle, &tall_toggle};
	(void)df_layout_media_column(tall_priority, 3, NULL, 0, tall_priority, 3, pane, &tall_media);

	df_expect_bool_eq(t, true, tall_media.bounds.top >= pane.top, "a portrait image starts inside the pane", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, tall_toggle.bounds.bottom <= pane.bottom, "the verbose toggle stays inside the pane",
	                  __FILE__, __LINE__);

	// Landscape: everything fits, so the block centres rather than sitting at the top.
	df_media_column_item short_media = {(ld_size){200, 100}, true, {0, 0, 0, 0}};
	df_media_column_item short_middle = {(ld_size){200, 20}, false, {0, 0, 0, 0}};
	df_media_column_item short_toggle = {(ld_size){200, 20}, false, {0, 0, 0, 0}};
	df_media_column_item* short_priority[3] = {&short_media, &short_middle, &short_toggle};
	(void)df_layout_media_column(short_priority, 3, NULL, 0, short_priority, 3, pane, &short_media);
	const int32_t above = short_media.bounds.top - pane.top;
	const int32_t below = pane.bottom - short_toggle.bounds.bottom;

	df_expect_bool_eq(t, true, above > 0, "a block that fits does not sit against the top", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, abs(above - below) <= 1, "it is centred vertically", __FILE__, __LINE__);

	// Shorter than the block can be made even with the media at its floor. Centring the overflow would
	// push the top of the image above the pane, where the scroller cannot reach it.
	const ld_rect short_pane = {0, 0, 200, 150};
	df_media_column_item squeezed = {(ld_size){200, 400}, true, {0, 0, 0, 0}};
	df_media_column_item big_group = {(ld_size){200, 120}, false, {0, 0, 0, 0}};
	df_media_column_item* cramped[2] = {&squeezed, &big_group};
	(void)df_layout_media_column(cramped, 2, NULL, 0, cramped, 2, short_pane, &squeezed);

	df_expect_bool_eq(t, true, squeezed.bounds.top >= short_pane.top,
	                  "an overflowing block is never clipped off the top", __FILE__, __LINE__);
}

// A description is placed under the block it belongs to rather than at the bottom edge of the pane.
// Anchoring it to the pane spent the free space the centring created on nothing and put the text a
// whole pane-height of scrolling away, with nothing on screen saying it was there - and the panel
// drops its own Description line precisely because the section below is supposed to carry it.
static void should_follow_a_centred_block_with_its_detail(dd_test* t)
{
	const ld_rect pane = {0, 0, 200, 600};

	df_media_column_item media = {(ld_size){200, 200}, true, {0, 0, 0, 0}};
	df_media_column_item group = {(ld_size){200, 40}, false, {0, 0, 0, 0}};
	df_media_column_item description = {(ld_size){200, 60}, false, {0, 0, 0, 0}};

	df_media_column_item* priority[2] = {&media, &group};
	df_media_column_item* detail[1] = {&description};
	df_media_column_item* all[3] = {&media, &group, &description};

	(void)df_layout_media_column(priority, 2, detail, 1, all, 3, pane, &media);

	df_expect_i32_eq(t, group.bounds.bottom + DF_PANEL_SPACING, description.bounds.top,
	                 "the detail follows with the same gap as the primary panels", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, description.bounds.bottom <= pane.bottom,
	                  "a short description is read without scrolling", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, media.bounds.top > pane.top, "the block is still centred rather than held at the top",
	                  __FILE__, __LINE__);
}

// The information in the block was unbounded while the media was the only thing that ever gave way,
// down to the 64-unit floor of flex_item::media, so a container carrying several streams could
// reduce the picture to a strip. Full screen bounds its overlay against the media; this is the same
// bound read from the other side.
static void should_keep_half_the_pane_for_the_media(dd_test* t)
{
	const ld_rect pane = {0, 0, 200, 400};

	df_media_column_item media = {(ld_size){200, 400}, true, {0, 0, 0, 0}};
	// More information than the whole pane can hold: a panel plus a stream table.
	df_media_column_item group = {(ld_size){200, 500}, false, {0, 0, 0, 0}};

	df_media_column_item* priority[2] = {&media, &group};
	const int32_t content_height = df_layout_media_column(priority, 2, NULL, 0, priority, 2, pane, &media);

	df_expect_i32_eq(t, (pane.bottom - pane.top) / 2, media.bounds.bottom - media.bounds.top,
	                 "the media keeps half the pane", __FILE__, __LINE__);
	df_expect_i32_eq(t, media.bounds.bottom + DF_PANEL_SPACING, group.bounds.top,
	                 "the information follows with the standard gap", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, content_height > (pane.bottom - pane.top),
	                  "what does not fit scrolls rather than crushing the media", __FILE__, __LINE__);

	// A media pane that never wanted the half keeps its own height; the budget is a floor on shrinking,
	// never a reservation that pads a small picture out.
	df_media_column_item small = {(ld_size){200, 80}, true, {0, 0, 0, 0}};
	df_media_column_item* small_priority[2] = {&small, &group};
	(void)df_layout_media_column(small_priority, 2, NULL, 0, small_priority, 2, pane, &small);

	df_expect_i32_eq(t, 80, small.bounds.bottom - small.bounds.top,
	                 "a picture shorter than the budget is not grown to it", __FILE__, __LINE__);
}

// Verbose metadata open. More of it than the pane can hold is the normal case, and the column then
// starts at the top so none of the pane is spent on nothing. A file carrying only a little metadata
// is the case that read as a picture pinned to the ceiling over an empty pane, so a column that fits
// centres instead - and because the offset is the free space halved, it slides to the top as the
// metadata grows rather than snapping there.
static void should_follow_the_primary_block_when_verbose_is_open(dd_test* t)
{
	const ld_rect pane = {0, 0, 200, 300};

	df_media_column_item media = {(ld_size){200, 100}, true, {0, 0, 0, 0}};
	df_media_column_item group = {(ld_size){200, 20}, false, {0, 0, 0, 0}};
	df_media_column_item verbose = {(ld_size){200, 50}, false, {0, 0, 0, 0}};

	df_media_column_item* priority[2] = {&media, &group};
	df_media_column_item* detail[1] = {&verbose};
	df_media_column_item* all[3] = {&media, &group, &verbose};

	const int32_t content_height = df_layout_media_column(priority, 2, detail, 1, all, 3, pane, &media);

	const int32_t above = media.bounds.top - pane.top;
	const int32_t below = pane.bottom - verbose.bounds.bottom;

	df_expect_bool_eq(t, true, above > 0, "a little metadata does not pin the picture to the top", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, abs(above - below) <= 1, "the column centres as one composition", __FILE__, __LINE__);
	df_expect_i32_eq(t, group.bounds.bottom + DF_PANEL_SPACING, verbose.bounds.top,
	                 "verbose metadata follows with the standard panel gap", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, content_height >= verbose.bounds.bottom - pane.top, "the scroll extent reaches it",
	                  __FILE__, __LINE__);

	// More metadata than the pane can hold: there is nothing to centre in, so the column starts at the
	// top and the rest scrolls.
	df_media_column_item long_verbose = {(ld_size){200, 400}, false, {0, 0, 0, 0}};
	df_media_column_item* long_detail[1] = {&long_verbose};
	df_media_column_item* long_all[3] = {&media, &group, &long_verbose};
	const int32_t long_height = df_layout_media_column(priority, 2, long_detail, 1, long_all, 3, pane, &media);

	df_expect_i32_eq(t, pane.top, media.bounds.top, "an overflowing column is aligned to the top", __FILE__, __LINE__);
	df_expect_i32_eq(t, group.bounds.bottom + DF_PANEL_SPACING, long_verbose.bounds.top,
	                 "and preserves the same gap when the column scrolls", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, long_height > (pane.bottom - pane.top), "what does not fit scrolls", __FILE__, __LINE__);
}

// A column that is all primary content and has no detail form at all - every multiple selection, and
// a comparison - centres by the same rule as one that has.
static void should_centre_a_media_column_with_no_detail(dd_test* t)
{
	const ld_rect pane = {0, 0, 200, 300};

	df_media_column_item collage = {(ld_size){200, 100}, false, {0, 0, 0, 0}};
	df_media_column_item controls = {(ld_size){200, 40}, false, {0, 0, 0, 0}};

	df_media_column_item* priority[2] = {&collage, &controls};
	(void)df_layout_media_column(priority, 2, NULL, 0, priority, 2, pane, NULL);

	const int32_t above = collage.bounds.top - pane.top;
	const int32_t below = pane.bottom - controls.bounds.bottom;

	df_expect_bool_eq(t, true, above > 0, "a selection panel with no detail does not sit against the top", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, abs(above - below) <= 1, "it is centred vertically", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// product.md: the media overlay identifies, it does not summarise. It used to grow with whatever
// metadata it found and overflow the picture, competing with the only thing the Media view exists
// for. The bound is a measurement rather than a matter of taste, and it holds at every scaling
// because it is a fraction of the media rather than a number of pixels.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_bound_the_media_overlay_to_a_quarter(dd_test* t)
{
	// A file carrying every property it can: the overlay asks for far more than it may have.
	const int32_t everything = 4000;
	static const int32_t scales[] = {100, 125, 150, 200, 300};
	static const int32_t heights[] = {480, 800, 1200, 2160};

	for (size_t s = 0; s < sizeof scales / sizeof scales[0]; ++s)
	{
		const int32_t scale = scales[s];
		const int32_t floor_height = 32 * scale / 100;

		for (size_t h = 0; h < sizeof heights / sizeof heights[0]; ++h)
		{
			const int32_t media_height = heights[h];
			const int32_t height = df_calc_media_overlay_height(everything, media_height, floor_height, false);
			char msg[96];

			(void)snprintf(msg, sizeof msg, "at %d%% over %dpx the overlay stays within a quarter", scale,
			               media_height);
			df_expect_bool_eq(t, true, height <= df_max_i32(media_height / 4, floor_height), msg, __FILE__, __LINE__);

			(void)snprintf(msg, sizeof msg, "at %d%% over %dpx it truncates rather than growing", scale, media_height);
			df_expect_bool_eq(t, true, height < everything, msg, __FILE__, __LINE__);
		}
	}

	// An overlay that asks for less than the bound is not padded out to it.
	df_expect_i32_eq(t, 40, df_calc_media_overlay_height(40, 1200, 64, false), "a short overlay keeps its own height",
	                 __FILE__, __LINE__);

	// A window too small for a quarter to hold anything still identifies the item rather than
	// showing an empty strip.
	df_expect_i32_eq(t, 64, df_calc_media_overlay_height(400, 120, 64, false),
	                 "the floor keeps the identification visible", __FILE__, __LINE__);

	// An audio file or an archive has no picture the panel could compete with - the panel is what the
	// view is showing - so it is allowed twice as much before it truncates.
	df_expect_i32_eq(t, 600, df_calc_media_overlay_height(everything, 1200, 64, true),
	                 "a panel that is the presentation takes half", __FILE__, __LINE__);
	df_expect_i32_eq(t, 300, df_calc_media_overlay_height(everything, 1200, 64, false),
	                 "a panel over a picture still takes a quarter", __FILE__, __LINE__);
}

static void should_leave_full_screen_for_task_views(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	const uint32_t toggles0 = df_frame_full_screen_toggles();
	fx->state.is_full_screen = true;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MEDIA);
	df_expect_u32_eq(t, toggles0, df_frame_full_screen_toggles(), "media is the full screen view", __FILE__, __LINE__);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_EDIT);
	df_expect_u32_eq(t, toggles0 + 1u, df_frame_full_screen_toggles(), "a task view entered from full screen leaves it",
	                 __FILE__, __LINE__);

	// Windowed task view does not toggle full screen.
	fx->state.is_full_screen = false;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_TAGS);
	df_expect_u32_eq(t, toggles0 + 1u, df_frame_full_screen_toggles(),
	                 "a windowed task view does not toggle full screen", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

static void should_preserve_view_scroller_anchor_across_layout(dd_test* t)
{
	df_view_scroller scroller;
	df_view_scroller_init(&scroller);
	const ld_rect client_bounds = {0, 0, 100, 200};
	const ld_rect scroll_bounds = {90, 0, 100, 200};
	const uint64_t anchor_key = 42;
	ld_rect element_bounds = {0, 350, 100, 450};

	df_view_scroller_layout(&scroller, (ld_size){100, 1000}, client_bounds, scroll_bounds);
	df_view_scroller_set_offset(&scroller, (ld_point){0, 300});
	const df_scroll_anchor anchor = df_view_scroller_capture_anchor(&scroller, anchor_key, element_bounds);
	df_expect_i32_eq(t, 50, anchor.device_top, "scroll anchor captures device position", __FILE__, __LINE__);

	element_bounds = (ld_rect){0, 500, 100, 600};
	df_view_scroller_layout(&scroller, (ld_size){100, 1200}, client_bounds, scroll_bounds);
	df_expect_i32_eq(t, 450, df_view_scroller_anchor_offset(&scroller, &anchor, anchor_key, element_bounds),
	                 "current element preserves device position", __FILE__, __LINE__);
	df_expect_i32_eq(t, 375, df_view_scroller_anchor_offset(&scroller, &anchor, 0, (ld_rect){0, 0, 0, 0}),
	                 "replaced element preserves scroll ratio", __FILE__, __LINE__);

	df_view_scroller_set_offset(&scroller, (ld_point){0, 0});
	const df_scroll_anchor top_anchor = df_view_scroller_capture_anchor(&scroller, anchor_key, element_bounds);
	element_bounds = (ld_rect){0, 700, 100, 800};
	df_expect_i32_eq(t, 0, df_view_scroller_anchor_offset(&scroller, &top_anchor, anchor_key, element_bounds),
	                 "top remains top after layout", __FILE__, __LINE__);
}

static void should_map_the_view_scroller_track_to_the_list(dd_test* t)
{
	df_view_scroller scroller;
	df_view_scroller_init(&scroller);
	const ld_rect client_bounds = {0, 0, 100, 200};
	const ld_rect scroll_bounds = {90, 0, 100, 200};
	df_view_scroller_layout(&scroller, (ld_size){100, 1000}, client_bounds, scroll_bounds);

	// The section bands are placed with logical_to_scrollbar_pos, so it must land on the track the
	// thumb actually travels rather than on the client height.
	const ld_rect track = df_view_scroller_track_bounds(&scroller);
	df_expect_bool_eq(t, true,
	                  track.left == 90 && track.top == 2 && (track.right - track.left) == 10 &&
	                      (track.bottom - track.top) == 196,
	                  "scroll track excludes its own edge inset", __FILE__, __LINE__);
	df_expect_i32_eq(t, track.bottom - track.top, df_view_scroller_logical_to_scrollbar_pos(&scroller, 1000),
	                 "list end maps to track end", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1000, df_view_scroller_scrollbar_pos_to_logical(&scroller, track.bottom),
	                 "track end maps to list end", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_view_scroller_scrollbar_pos_to_logical(&scroller, track.top),
	                 "track start maps to list start", __FILE__, __LINE__);
}

static void should_drag_view_scroller_thumb_from_grab_point(dd_test* t)
{
	df_view_scroller scroller;
	df_view_scroller_init(&scroller);
	df_view_scroller_layout(&scroller, (ld_size){100, 1000}, (ld_rect){0, 0, 100, 200}, (ld_rect){90, 0, 100, 200});
	df_view_scroller_set_offset(&scroller, (ld_point){0, 400});

	const ld_rect track = df_view_scroller_track_bounds(&scroller);
	const ld_rect thumb = df_view_scroller_thumb_bounds(&scroller);
	const int32_t thumb_origin = df_view_scroller_thumb_origin(&scroller);

	df_expect_i32_eq(t, track.top + df_view_scroller_logical_to_scrollbar_pos(&scroller, 400), thumb_origin,
	                 "thumb origin follows the scroll position", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, thumb.top <= thumb_origin && thumb.bottom > thumb_origin,
	                  "painted thumb covers its origin", __FILE__, __LINE__);

	// A drag holds the point it grabbed: releasing without moving must leave the thumb where it
	// was, rather than re-centring it on the cursor as an unheld press on bare track does.
	const int32_t grab = thumb_origin + 3;
	df_scroll_drag_state drag;
	df_scroll_drag_begin(&drag, &scroller, (ld_point){95, grab});
	df_scroll_drag_end(&drag, &scroller, (ld_point){95, grab});
	df_expect_i32_eq(t, 400, scroller.offset.y, "grabbing the thumb does not move it", __FILE__, __LINE__);

	const int32_t expected = df_view_scroller_scrollbar_pos_to_logical(&scroller, thumb_origin + 10);
	df_scroll_drag_begin(&drag, &scroller, (ld_point){95, grab});
	df_scroll_drag_move(&drag, &scroller, (ld_point){95, grab + 10});
	df_scroll_drag_end(&drag, &scroller, (ld_point){95, grab + 10});
	df_expect_i32_eq(t, expected, scroller.offset.y, "grab offset is preserved while dragging", __FILE__, __LINE__);
}

static void should_close_view_scroller_bands_over_track(dd_test* t)
{
	df_view_scroller scroller;
	df_view_scroller_init(&scroller);
	df_view_scroller_layout(&scroller, (ld_size){100, 1000}, (ld_rect){0, 0, 100, 200}, (ld_rect){90, 0, 100, 200});
	const df_view_scroller_section sections[] = {
		{DD_STR("a"), DF_ICON_NONE, 400},
		{DD_STR("b"), DF_ICON_NONE, 700},
	};
	df_view_scroller_set_sections(&scroller, sections, 2);

	const ld_rect track = df_view_scroller_track_bounds(&scroller);
	const int32_t track_height = track.bottom - track.top;
	df_view_scroller_band bands[8];
	const size_t count = df_view_scroller_bands(&scroller, bands, 8);
	int32_t labelled = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (bands[i].section != NULL)
		{
			++labelled;
		}
	}

	df_expect_size_eq(t, 3, count, "sections plus a closing band", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, labelled, "only the sections carry labels", __FILE__, __LINE__);
	if (count > 0)
	{
		df_expect_i32_eq(t, 0, bands[0].top, "bands start at the track", __FILE__, __LINE__);
		df_expect_i32_eq(t, track_height, bands[count - 1].bottom, "bands close off the track", __FILE__, __LINE__);
	}
}

static void should_survive_a_host_with_no_window(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	// Headless view ops must survive calls with no window open.
	df_view_items_ops.activate(&fx->state, (ld_size){200, 400});
	df_view_items_ops.refresh(&fx->state);
	df_expect_bool_eq(t, false, df_view_items_ops.escape(&fx->state), "nothing to escape without a controller",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_items_ops.key_down(&fx->state, 'A', 0), "no controller claims a key", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_hit_test_click_in_bounds((ld_rect){0, 0, 200, 400}, (ld_point){10, 10}),
	                  "hit testing still ran", __FILE__, __LINE__);

	ui_scroller scroller;
	memset(&scroller, 0, sizeof scroller);
	scroller.viewport = (ld_sizef){190.0f, 400.0f};
	scroller.content = (ui_scroll_size){200.0, 4000.0};
	df_scroll_into_view(&scroller, (ld_rectf){0.0f, 500.0f, 100.0f, 50.0f});
	df_expect_bool_eq(t, true, scroller.offset.y > 0.0, "the scroller still tracks its position", __FILE__, __LINE__);

	df_view_items_ops.deactivate(&fx->state);
	df_test_fixture_destroy(fx);
}

// Escape cancels a gesture the button is still holding, so the release belongs to the controller
// that was cancelled. Replacing it at the moment of the cancel handed the release to a fresh one
// with no memory of it, which then performed the gesture Escape had just refused.
static void should_not_perform_a_cancelled_gesture_on_release(dd_test* t)
{
	df_controller_host host;
	df_controller_host_init(&host, (ld_size){200, 400});

	df_controller_host_pointer_move(&host, (ld_point){10, 10});
	df_controller_host_pointer_down(&host, (ld_point){10, 10}, PF_BUTTON_LEFT);
	df_expect_i32_eq(t, 1, host.built_count, "the press latched one controller", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_controller_host_escape(&host), "escape cancelled the gesture", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, host.built_count, "the cancelled controller was not replaced", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, host.cancelled, "the cancel reached the controller holding the button", __FILE__,
	                  __LINE__);

	df_controller_host_pointer_up(&host, (ld_point){12, 12}, PF_BUTTON_LEFT);
	df_expect_i32_eq(t, 0, host.performed, "the release did not perform the cancelled gesture", __FILE__, __LINE__);
}

static void should_offer_escape_to_an_idle_controller(dd_test* t)
{
	df_controller_host host;
	df_controller_host_init(&host, (ld_size){200, 400});
	df_controller_host_pointer_move(&host, (ld_point){10, 10});
	df_controller_host_pointer_move(&host, (ld_point){10, 10});
	df_expect_bool_eq(t, true, df_controller_host_escape(&host), "escape reaches the active controller", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, host.escaped, "controller consumed escape", __FILE__, __LINE__);
}

// A drag first lets go of the displayed media, and that wait handles input. A move handled there
// started a nested drag; once it dropped, the outer one began with the button already up and dropped
// wherever the next click landed, so an editor received the clip twice. A release or Escape handled
// in the same wait ends the gesture before any drag has begun.
static void should_start_one_drag_per_press_on_a_selected_item(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Test.jpg"));
	if (!df_expect_bool_eq(t, true, item != NULL, "the fixture photo is listed", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_view_state_select_item(&fx->state, item->key, false, false, false);
	df_view_state_update_selection(&fx->state);

	df_expect_i32_eq(t, 1, df_view_items_test_drag_for(&fx->state, 0),
	                 "a press that leaves the tile drags the selection once", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_view_items_test_drag_for(&fx->state, 1),
	                 "a move handled while the media is released starts no second drag", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_view_items_test_drag_for(&fx->state, 2),
	                 "a release handled meanwhile ends the gesture before any drag", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_view_items_test_drag_for(&fx->state, 3), "and so does Escape", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// The press of a click that closes a menu is the menu's own, and the release that follows lands on whatever is under
// the pointer. Alone it is no click: it selects nothing, and leaves the selection as it was.
static void should_select_nothing_on_a_release_without_its_press(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_item* selected = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Test.jpg"));
	const df_item* other = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("gizmo.mp4"));
	if (!df_expect_bool_eq(t, true, selected != NULL && other != NULL, "the fixture photo and video are listed",
	                       __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	const uint64_t selected_key = selected->key;
	const uint64_t other_key = other->key;

	df_view_state_select_item(&fx->state, selected_key, false, false, false);
	df_view_state_update_selection(&fx->state);

	df_view_items_test_pointer_release(&fx->state, other_key, false);
	df_expect_bool_eq(t, true,
	                  df_item_is_selected(df_listing_find(&fx->state.listing, selected_key)) &&
	                      !df_item_is_selected(df_listing_find(&fx->state.listing, other_key)),
	                  "a release alone selects nothing", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, other_key, true, false, false);
	df_view_state_update_selection(&fx->state);
	df_view_items_test_pointer_release(&fx->state, selected_key, false);
	df_expect_bool_eq(t, true,
	                  df_item_is_selected(df_listing_find(&fx->state.listing, selected_key)) &&
	                      df_item_is_selected(df_listing_find(&fx->state.listing, other_key)),
	                  "nor makes one of a selection the only one", __FILE__, __LINE__);

	df_view_items_test_pointer_release(&fx->state, other_key, true);
	df_expect_bool_eq(t, true,
	                  df_item_is_selected(df_listing_find(&fx->state.listing, other_key)) &&
	                      !df_item_is_selected(df_listing_find(&fx->state.listing, selected_key)),
	                  "as a whole click does", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// A controller is cached for its own region narrowed by everything the hit test passed over on the
// way to it. Neither half of that is the controller's to decide, and a tool the walk stepped over
// stays reachable only because the pointer reaching it forces a fresh test.
static bool hit_test_rect_contains(ld_rect r, ld_point pt)
{
	return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

static void should_bound_a_reused_controller_by_what_it_passed_over(dd_test* t)
{
	const ld_rect view_bounds = {0, 0, 200, 400};
	const ld_rect occluder = {120, 0, 160, 400};
	int32_t builds = 0;
	ld_rect stability = {0, 0, 0, 0};

	const ld_point move1 = {40, 40};
	if (!hit_test_rect_contains(stability, move1))
	{
		df_hit_test_context ctx;
		df_hit_test_context_init(&ctx, move1, view_bounds);
		(void)df_hit_test_context_occluded(&ctx, occluder);
		stability = df_hit_test_context_stability(&ctx);
		++builds;
	}
	df_expect_i32_eq(t, 1, builds, "the first move ran one hit test", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, hit_test_rect_contains(stability, move1), "the cached region covers the pointer",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 120, stability.right, "the cached region stops at what was passed over", __FILE__, __LINE__);

	const ld_point move2 = {60, 60};
	if (!hit_test_rect_contains(stability, move2))
	{
		df_hit_test_context ctx;
		df_hit_test_context_init(&ctx, move2, view_bounds);
		(void)df_hit_test_context_occluded(&ctx, occluder);
		stability = df_hit_test_context_stability(&ctx);
		++builds;
	}
	df_expect_i32_eq(t, 1, builds, "moving inside the cached region reused the controller", __FILE__, __LINE__);

	const ld_point move3 = {130, 60};
	if (!hit_test_rect_contains(stability, move3))
	{
		df_hit_test_context ctx;
		df_hit_test_context_init(&ctx, move3, view_bounds);
		(void)df_hit_test_context_occluded(&ctx, occluder);
		stability = df_hit_test_context_stability(&ctx);
		++builds;
	}
	df_expect_i32_eq(t, 2, builds, "moving onto the passed-over region forced a fresh test", __FILE__, __LINE__);
}

// The controller's own region is never narrowed to describe what covers it: an element wider than
// the answer it is cached for still owns all of itself.
static void should_not_clip_a_controller_to_what_covers_it(dd_test* t)
{
	df_hit_test_context ctx;
	df_hit_test_context_init(&ctx, (ld_point){40, 40}, (ld_rect){0, 0, 200, 400});
	(void)df_hit_test_context_occluded(&ctx, (ld_rect){120, 0, 160, 400});

	const ld_rect answer_bounds = {0, 0, 200, 400};
	const ld_rect stability = df_hit_test_context_stability(&ctx);
	df_expect_i32_eq(t, 200, answer_bounds.right, "the controller kept its own region", __FILE__, __LINE__);
	df_expect_i32_eq(t, 120, stability.right, "only the cached region was narrowed", __FILE__, __LINE__);
}

// The regression the hit-test split fixes: the covering rect used to be subtracted from the
// control's own bounds, and a release is only a click when it lands inside those. Clicking the
// covered half of a control therefore did nothing at all.
static void should_keep_a_partly_covered_control_clickable(dd_test* t)
{
	df_hit_test_context ctx;
	df_hit_test_context_init(&ctx, (ld_point){20, 20}, (ld_rect){0, 0, 200, 400});
	const ld_rect control_bounds = {0, 0, 100, 100};
	const bool answered = !df_hit_test_context_occluded(&ctx, (ld_rect){60, 0, 100, 100}) &&
	                      df_hit_test_click_in_bounds(control_bounds, ctx.pointer);
	df_expect_bool_eq(t, true, answered, "the control answered", __FILE__, __LINE__);

	const ld_rect stability = df_hit_test_context_stability(&ctx);
	df_expect_i32_eq(t, 100, control_bounds.right, "the controller kept the whole control", __FILE__, __LINE__);
	df_expect_i32_eq(t, 60, stability.right, "the cover narrowed only what the answer is reused for", __FILE__,
	                 __LINE__);

	const bool clicked = df_hit_test_click_in_bounds(control_bounds, (ld_point){70, 50});
	df_expect_bool_eq(t, true, clicked, "a click on the covered half still invoked", __FILE__, __LINE__);
}

// An ordinary clickable control had no escape of its own, so a press the user backed out of still
// invoked on release - and Escape is exactly the key that may have changed the view the click was
// made in, so the action landed somewhere the user was no longer looking.
static void should_not_invoke_an_escaped_click(dd_test* t)
{
	df_click_controller click;
	df_click_controller_init(&click, (ld_rect){0, 0, 100, 100});

	df_click_controller_down(&click, (ld_point){20, 20});
	df_expect_bool_eq(t, true, df_click_controller_escape(&click), "escape claimed the held press", __FILE__, __LINE__);
	df_click_controller_up(&click, (ld_point){20, 20});
	df_expect_i32_eq(t, 0, click.invokes, "the release did not invoke the escaped click", __FILE__, __LINE__);

	// The control is not left dead: the next press works as it always did.
	df_click_controller_down(&click, (ld_point){20, 20});
	df_click_controller_up(&click, (ld_point){20, 20});
	df_expect_i32_eq(t, 1, click.invokes, "a fresh press still invokes", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_click_controller_escape(&click), "escape claims nothing when no button is held",
	                  __FILE__, __LINE__);
}

// A region containing the pointer stops the walk; one that does not is cut away instead. Confining
// is neither: it narrows to a region already chosen, whichever side of the pointer it lies.
static void should_separate_occlusion_from_exclusion(dd_test* t)
{
	df_hit_test_context ctx;
	df_hit_test_context_init(&ctx, (ld_point){50, 50}, (ld_rect){0, 0, 200, 400});

	df_expect_bool_eq(t, false, df_hit_test_context_occluded(&ctx, (ld_rect){0, 0, 0, 0}),
	                  "an empty region is not in the way", __FILE__, __LINE__);
	ld_rect s = df_hit_test_context_stability(&ctx);
	df_expect_i32_eq(t, 200, s.right, "an empty region cuts nothing", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, df_hit_test_context_occluded(&ctx, (ld_rect){120, 0, 160, 400}),
	                  "a region beside the pointer is not in the way", __FILE__, __LINE__);
	s = df_hit_test_context_stability(&ctx);
	df_expect_i32_eq(t, 120, s.right, "a region beside the pointer is cut away", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_hit_test_context_occluded(&ctx, (ld_rect){40, 40, 60, 60}),
	                  "a region under the pointer is in the way", __FILE__, __LINE__);
	s = df_hit_test_context_stability(&ctx);
	df_expect_i32_eq(t, 120, s.right, "a region under the pointer cuts nothing, having stopped the walk", __FILE__,
	                 __LINE__);

	df_hit_test_context_confine(&ctx, (ld_rect){0, 0, 80, 400});
	s = df_hit_test_context_stability(&ctx);
	df_expect_i32_eq(t, 80, s.right, "confining narrows to the chosen region", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s.left <= 50 && 50 < s.right && s.top <= 50 && 50 < s.bottom,
	                  "and never cuts the pointer out", __FILE__, __LINE__);
}

/* ---- Edit view, scrubber, and tooltip tests ------------------------------------------------------------------ */

static void should_keep_edit_load_failure_separate_from_placeholder_pixels(dd_test* t)
{
	df_file_load_result loaded;
	df_file_load_result_init(&loaded);
	loaded.success = true;
	loaded.s = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);

	df_file_load_result unreadable;
	df_file_load_result_init(&unreadable);
	unreadable.reason = DF_LOAD_FAILURE_UNREADABLE;

	df_file_load_result placeholder_for_unreadable;
	df_file_load_result_init(&placeholder_for_unreadable);
	placeholder_for_unreadable.success = true;
	placeholder_for_unreadable.reason = DF_LOAD_FAILURE_UNREADABLE;
	placeholder_for_unreadable.s = make_test_surface((ld_size){16, 16}, DD_ORIENTATION_TOP_LEFT);

	df_file_load_result too_large;
	df_file_load_result_init(&too_large);
	too_large.reason = DF_LOAD_FAILURE_TOO_LARGE;
	too_large.source_dimensions = (ld_size){40000, 30000};

	df_expect_bool_eq(t, true, df_edit_load_has_source_pixels(&loaded), "decoded source pixels are editable", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_edit_load_has_source_pixels(&unreadable),
	                  "an unreadable source has no editable pixels", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_load_has_source_pixels(&placeholder_for_unreadable),
	                  "a placeholder for an unreadable source is not editable pixels", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_load_has_source_pixels(&too_large),
	                  "a too-large refusal has no editable pixels", __FILE__, __LINE__);

	df_file_load_result empty_load;
	df_file_load_result_init(&empty_load);
	df_expect_text_eq(t, df_tt(DF_T_LOADING), df_edit_load_status_text(&empty_load, true),
	                  "pending source load is reported as loading", __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_IMAGE_DISPLAY_FAILED), df_edit_load_status_text(&unreadable, false),
	                  "unreadable source keeps its bounded error", __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_IMAGE_TOO_LARGE), df_edit_load_status_text(&too_large, false),
	                  "too-large source keeps its bounded error", __FILE__, __LINE__);

	df_file_load_result_free(&empty_load);
	df_file_load_result_free(&too_large);
	df_file_load_result_free(&placeholder_for_unreadable);
	df_file_load_result_free(&unreadable);
	df_file_load_result_free(&loaded);
}

static void should_reject_stale_edit_load_preview_and_analysis_results(dd_test* t)
{
	df_expect_bool_eq(t, true, df_should_accept_edit_async_result(4, 4), "current source load is accepted", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_should_accept_edit_async_result(5, 4), "old source load is rejected", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true,
	                  df_should_accept_edit_preview_result(3, 3, 7, 7, (ld_size){640, 480}, (ld_size){640, 480}),
	                  "current same-size preview is accepted", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_should_accept_edit_preview_result(4, 3, 7, 7, (ld_size){640, 480}, (ld_size){640, 480}),
	                  "preview for an old display is rejected", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_should_accept_edit_preview_result(3, 3, 8, 7, (ld_size){640, 480}, (ld_size){640, 480}),
	                  "preview for an old request is rejected", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_should_accept_edit_preview_result(3, 3, 7, 7, (ld_size){800, 600}, (ld_size){640, 480}),
	                  "preview for an old size is rejected", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_should_accept_edit_analysis(9, 9, 2, 2), "current analysis is accepted", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_should_accept_edit_analysis(10, 9, 2, 2), "analysis for an old display is rejected",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_accept_edit_analysis(9, 9, 3, 2),
	                  "analysis captured before a crop gesture is rejected", __FILE__, __LINE__);
}

// The preview decode treats the size Edit asks for as a ceiling. It can return a pixel short of it,
// or the native size of a picture smaller than the view. Judging the preview by its own extent threw
// those away on every repaint and left Edit on "Loading" for good: under that rule this test fails at
// 101 x 300, where Test.jpg is asked for 101 x 67 and decodes at 100 x 67, and at 1100 x 800, where
// it is asked for 1100 x 734 and is not enlarged.
static void should_draw_edit_preview_decoded_short_of_its_request(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_EDIT);
	if (!df_expect_bool_eq(t, true, df_edit_load_has_source_pixels(&loaded), "the fixture loads", __FILE__, __LINE__))
	{
		df_file_load_result_free(&loaded);
		df_files_free(&ff);
		return;
	}

	const df_image* last_preview = NULL;
	ld_size last_request = {0, 0};
	static const ld_size extents[] = {{101, 300}, {1100, 800}, {512, 512}};

	for (size_t i = 0; i < sizeof extents / sizeof extents[0]; ++i)
	{
		const ld_size extent = extents[i];
		char label[64];
		(void)snprintf(label, sizeof label, "%d x %d", extent.width, extent.height);
		const ld_size request = draw_scale_dimensions_to_size(df_file_load_result_dimensions(&loaded), extent, true);
		const df_image* preview = df_file_load_result_to_surface(&loaded, request, false, NULL, 0,
		                                                         DF_DECODE_INTENT_EDIT);

		df_expect_bool_eq(t, true, preview != NULL, label, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_edit_preview_is_current(preview, request, request), label, __FILE__, __LINE__);

		if (last_preview != NULL)
		{
			df_expect_bool_eq(t, false, df_edit_preview_is_current(last_preview, last_request, request), label,
			                  __FILE__, __LINE__);
			df_image_release(last_preview);
		}

		last_preview = preview;
		last_request = request;
	}

	df_image_release(last_preview);
	df_expect_bool_eq(t, false, df_edit_preview_is_current(NULL, (ld_size){640, 480}, (ld_size){640, 480}),
	                  "an absent preview is never current", __FILE__, __LINE__);

	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

static void should_show_an_edit_adjustment_that_rounds_to_zero_without_a_sign(dd_test* t)
{
	uint8_t buf[32];
	df_expect_text_eq(t, df_cs("0.00"), df_format_edit_adjustment(-0.0, dd_slice_of(buf, sizeof buf)),
	                  "a perspective a quarter turn negated", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("0.00"), df_format_edit_adjustment(-0.004, dd_slice_of(buf, sizeof buf)),
	                  "a negative value that rounds to zero", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("-0.01"), df_format_edit_adjustment(-0.006, dd_slice_of(buf, sizeof buf)),
	                  "a negative value that does not", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("0.25"), df_format_edit_adjustment(0.25, dd_slice_of(buf, sizeof buf)),
	                  "a positive value", __FILE__, __LINE__);
}

static bool edit_suggestion_taken_cb(void* ctx, dd_string path)
{
	(void)ctx;
	const dd_string name = sys_path_file_name(path);
	return df_text_ieq(name, df_cs("IMG_1.jpg")) || df_text_ieq(name, df_cs("IMG_1-edit.jpg"));
}

static bool edit_suggestion_none_cb(void* ctx, dd_string path)
{
	(void)ctx;
	(void)path;
	return false;
}

static void should_suggest_an_edit_a_name_of_its_own_beside_its_source(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t out_buf[DF_PATH_CAP];
	dd_string out;

	out = df_edit_save_suggestion(test_file_path(df_cs("IMG_1.CR2"), dd_slice_of(src_buf, sizeof src_buf)),
	                              edit_suggestion_taken_cb, NULL, false, dd_slice_of(out_buf, sizeof out_buf));
	df_expect_text_eq(t, df_cs("IMG_1-edit 2.jpg"), sys_path_file_name(out),
	                  "a RAW is saved as a JPEG of its own, past the edits already there", __FILE__, __LINE__);

	out = df_edit_save_suggestion(test_file_path(df_cs("IMG_1.CR2"), dd_slice_of(src_buf, sizeof src_buf)),
	                              edit_suggestion_none_cb, NULL, false, dd_slice_of(out_buf, sizeof out_buf));
	df_expect_text_eq(t, df_cs("IMG_1-edit.jpg"), sys_path_file_name(out), "never as the camera's JPEG beside it",
	                  __FILE__, __LINE__);

	out = df_edit_save_suggestion(test_file_path(df_cs("a.png"), dd_slice_of(src_buf, sizeof src_buf)),
	                              edit_suggestion_none_cb, NULL, false, dd_slice_of(out_buf, sizeof out_buf));
	df_expect_text_eq(t, df_cs("a-edit.png"), sys_path_file_name(out), "a format Diffractor writes keeps its own",
	                  __FILE__, __LINE__);

	out = df_edit_save_suggestion(test_file_path(df_cs("clip.mp4"), dd_slice_of(src_buf, sizeof src_buf)),
	                              edit_suggestion_none_cb, NULL, false, dd_slice_of(out_buf, sizeof out_buf));
	df_expect_text_eq(t, df_cs("clip-edit.mp4"), sys_path_file_name(out), "a video's lossless copy keeps its format",
	                  __FILE__, __LINE__);

	out = df_edit_save_suggestion(test_file_path(df_cs("clip.mpg"), dd_slice_of(src_buf, sizeof src_buf)),
	                              edit_suggestion_none_cb, NULL, false, dd_slice_of(out_buf, sizeof out_buf));
	df_expect_text_eq(t, df_cs("clip-edit.mp4"), sys_path_file_name(out),
	                  "and one in a format Edit does not write is an MP4", __FILE__, __LINE__);
}

static void should_offer_an_avif_for_a_deep_heic_and_say_what_a_copy_loses(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t out_buf[DF_PATH_CAP];
	uint8_t loss_buf[DF_LINE_CAP];

	const df_image* eight = df_image_create(DD_PIXEL_BGRX8, 4, 4);
	const df_image* sixteen = df_image_create(DD_PIXEL_RGBX16, 4, 4);
	if (!DD_EXPECT(t, eight != NULL && sixteen != NULL))
	{
		df_image_release(eight);
		df_image_release(sixteen);
		return;
	}

	df_file_load_result plain;
	df_file_load_result_init(&plain);
	plain.success = true;
	plain.s = eight;

	df_file_load_result deep;
	df_file_load_result_init(&deep);
	deep.success = true;
	deep.s = sixteen;

	df_file_load_result with_gain_map;
	df_file_load_result_init(&with_gain_map);
	with_gain_map.success = true;
	with_gain_map.s = eight;
	with_gain_map.signal.gain_map = true;

	df_expect_bool_eq(t, true,
	                  df_edit_offers_avif(test_file_path(df_cs("IMG_1.HEIC"), dd_slice_of(src_buf, sizeof src_buf)),
	                                      &deep),
	                  "a HEIC of more than eight bits", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_edit_offers_avif(test_file_path(df_cs("IMG_1.heic"), dd_slice_of(src_buf, sizeof src_buf)),
	                                      &with_gain_map),
	                  "one with a gain map", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_edit_offers_avif(test_file_path(df_cs("IMG_1.heic"), dd_slice_of(src_buf, sizeof src_buf)),
	                                      &plain),
	                  "not one a JPEG holds whole", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_edit_offers_avif(test_file_path(df_cs("IMG_1.avif"), dd_slice_of(src_buf, sizeof src_buf)),
	                                      &deep),
	                  "an AVIF is saved as itself", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_edit_offers_avif(test_file_path(df_cs("IMG_1.CR2"), dd_slice_of(src_buf, sizeof src_buf)),
	                                      &deep),
	                  "a raw file as a JPEG", __FILE__, __LINE__);

	const dd_string avif_sug = df_edit_save_suggestion(test_file_path(df_cs("IMG_1.heic"),
	                                                                  dd_slice_of(src_buf, sizeof src_buf)),
	                                                   edit_suggestion_none_cb, NULL, true,
	                                                   dd_slice_of(out_buf, sizeof out_buf));
	df_expect_text_eq(t, df_cs("IMG_1-edit.avif"), sys_path_file_name(avif_sug), "offered as an AVIF of its own",
	                  __FILE__, __LINE__);

	df_image_release(eight);
	df_image_release(sixteen);

	df_picture_signal hdr;
	df_picture_signal_init(&hdr);
	hdr.has_hdr = true;
	hdr.hdr = lf_hdr_description_default();

	df_picture_signal gain_map;
	df_picture_signal_init(&gain_map);
	gain_map.gain_map = true;

	static const char* const hdr_keepers[] = {"a.avif", "a.jxl", "a.png", "a.jpg"};
	for (size_t i = 0; i < sizeof hdr_keepers / sizeof hdr_keepers[0]; ++i)
	{
		const dd_string loss = df_edit_save_loss(&hdr,
		                                         test_file_path(df_cs(hdr_keepers[i]),
		                                                        dd_slice_of(src_buf, sizeof src_buf)),
		                                         false, dd_slice_of(loss_buf, sizeof loss_buf));
		df_expect_bool_eq(t, true, loss.len == 0, "holds an HDR picture", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, false,
	                  df_edit_save_loss(&hdr, test_file_path(df_cs("a.webp"), dd_slice_of(src_buf, sizeof src_buf)),
	                                    false, dd_slice_of(loss_buf, sizeof loss_buf))
	                          .len == 0,
	                  "a WebP does not", __FILE__, __LINE__);

	static const char* const gm_keepers[] = {"a.avif", "a.jpeg"};
	for (size_t i = 0; i < sizeof gm_keepers / sizeof gm_keepers[0]; ++i)
	{
		const dd_string loss = df_edit_save_loss(&gain_map,
		                                         test_file_path(df_cs(gm_keepers[i]),
		                                                        dd_slice_of(src_buf, sizeof src_buf)),
		                                         false, dd_slice_of(loss_buf, sizeof loss_buf));
		df_expect_bool_eq(t, true, loss.len == 0, "keeps a gain map", __FILE__, __LINE__);
	}
	static const char* const gm_droppers[] = {"a.png", "a.webp", "a.jxl"};
	for (size_t i = 0; i < sizeof gm_droppers / sizeof gm_droppers[0]; ++i)
	{
		const dd_string loss = df_edit_save_loss(&gain_map,
		                                         test_file_path(df_cs(gm_droppers[i]),
		                                                        dd_slice_of(src_buf, sizeof src_buf)),
		                                         false, dd_slice_of(loss_buf, sizeof loss_buf));
		df_expect_bool_eq(t, false, loss.len == 0, "leaves it out", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true,
	                  df_edit_save_loss(&gain_map, test_file_path(df_cs("a.jxl"), dd_slice_of(src_buf, sizeof src_buf)),
	                                    true, dd_slice_of(loss_buf, sizeof loss_buf))
	                          .len == 0,
	                  "a JPEG repacked whole keeps it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_edit_save_loss(&gain_map,
	                                    test_file_path(df_cs("IMG_1.HEIC"), dd_slice_of(src_buf, sizeof src_buf)),
	                                    false, dd_slice_of(loss_buf, sizeof loss_buf))
	                              .len == 0 &&
	                      df_edit_save_loss(&hdr,
	                                        test_file_path(df_cs("IMG_1.HEIC"), dd_slice_of(src_buf, sizeof src_buf)),
	                                        false, dd_slice_of(loss_buf, sizeof loss_buf))
	                              .len == 0,
	                  "a HEIC is only ever turned or copied, which keeps all it holds", __FILE__, __LINE__);

	df_picture_signal empty_sig;
	df_picture_signal_init(&empty_sig);
	df_picture_signal narrowed;
	df_picture_signal_init(&narrowed);
	narrowed.narrowed = true;
	df_picture_signal tone_mapped = narrowed;
	tone_mapped.tone_mapped = true;

	df_expect_bool_eq(t, true, df_edit_photo_note(&empty_sig).len == 0, "a photo edited as it is goes unremarked",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EDIT_TOO_LARGE_FOR_DEPTH), df_edit_photo_note(&narrowed), "too large for its depth",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EDIT_HDR_TOO_LARGE), df_edit_photo_note(&tone_mapped), "too large for HDR",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EDIT_HDR), df_edit_photo_note(&hdr), "HDR, and edited so", __FILE__, __LINE__);
}

static void should_offer_save_as_a_video_s_own_format_and_mp4(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	pf_file_filter filters[2];
	char pat_bufs[2][128];

	const size_t vn = df_edit_save_filters(test_file_path(df_cs("clip.M4V"), dd_slice_of(src_buf, sizeof src_buf)),
	                                       true, filters, pat_bufs);
	df_expect_bool_eq(t, true, vn == 1, "an MP4 is offered its own format", __FILE__, __LINE__);
	if (vn >= 1)
	{
		df_expect_text_eq(t, df_cs("MP4"), filters[0].name, "named as itself", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("*.m4v;*.mp4;*.mp4v"), filters[0].patterns,
		                  "under each of its extensions, its own first", __FILE__, __LINE__);
	}

	const size_t qn = df_edit_save_filters(test_file_path(df_cs("clip.mov"), dd_slice_of(src_buf, sizeof src_buf)),
	                                       true, filters, pat_bufs);
	df_expect_bool_eq(t, true, qn == 2, "another format is offered as itself and as an MP4", __FILE__, __LINE__);
	if (qn >= 2)
	{
		df_expect_text_eq(t, df_cs("QuickTime"), filters[0].name, "its own first", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("*.mp4;*.m4v;*.mp4v"), filters[1].patterns, "then MP4's", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true,
	                  df_edit_save_filters(test_file_path(df_cs("clip.mov"), dd_slice_of(src_buf, sizeof src_buf)),
	                                       false, filters, pat_bufs) == 1,
	                  "and not as an MP4 that would hold none of it", __FILE__, __LINE__);

	const size_t pn = df_edit_save_filters(test_file_path(df_cs("clip.mpg"), dd_slice_of(src_buf, sizeof src_buf)),
	                                       true, filters, pat_bufs);
	df_expect_bool_eq(t, true, pn == 1 && dd_string_eq(filters[0].name, df_cs("MP4")),
	                  "a format Edit does not write is offered as an MP4 alone", __FILE__, __LINE__);

	const size_t an = df_edit_save_filters(test_file_path(df_cs("song.m4a"), dd_slice_of(src_buf, sizeof src_buf)),
	                                       true, filters, pat_bufs);
	df_expect_bool_eq(t, true, an >= 1, "sound file has filter", __FILE__, __LINE__);
	if (an >= 1)
	{
		df_expect_text_eq(t, df_cs("*.m4a;*.m4b;*.m4r;*.mp4a"), filters[0].patterns,
		                  "a sound file in an MP4 is offered the extensions sound is kept under", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true,
	                  df_edit_save_filters(test_file_path(df_cs("photo.jpg"), dd_slice_of(src_buf, sizeof src_buf)),
	                                       false, filters, pat_bufs) == 0,
	                  "a photo is offered the formats Diffractor writes", __FILE__, __LINE__);
}

// A file whose header reads but whose pixels do not decode left Edit on Loading for good, with the
// pixel controls live over a picture that never came. Edit now reports it as the load failure it is;
// keeping the header-only load as the state after the failure fails the "no editable pixels" check.
static void should_report_edit_preview_that_cannot_decode_as_a_load_failure(dd_test* t)
{
	// Half a PNG, read the way files::load reads one: the header parses, the image data is cut off.
	uint8_t png_path_buf[DF_PATH_CAP];
	const dd_string png_path = test_file_path(df_cs("engine.png"), dd_slice_of(png_path_buf, sizeof png_path_buf));
	df_array png;
	df_array_init(&png, sizeof(uint8_t));
	if (!DD_EXPECT_OK(t, df_test_read_file(png_path, &png)))
	{
		df_array_free(&png);
		return;
	}

	df_file_load_result truncated;
	df_file_load_result_init(&truncated);
	truncated.i = df_load_image_file(dd_view_u8_make(png.p, png.count / 2));
	truncated.success = df_encoded_image_is_valid(truncated.i);
	df_expect_bool_eq(t, true, df_edit_load_has_source_pixels(&truncated), "a header-only load is offered as editable",
	                  __FILE__, __LINE__);

	const ld_size request = draw_scale_dimensions_to_size(df_file_load_result_dimensions(&truncated),
	                                                      (ld_size){640, 480}, true);
	const df_image* trunc_preview = df_file_load_result_to_surface(&truncated, request, false, NULL, 0,
	                                                               DF_DECODE_INTENT_EDIT);
	const df_file_load_failure unreadable = df_edit_preview_failure(trunc_preview, &truncated, request);
	df_image_release(trunc_preview);
	df_expect_bool_eq(t, true, unreadable == DF_LOAD_FAILURE_UNREADABLE, "an undecodable preview is unreadable",
	                  __FILE__, __LINE__);

	df_file_load_result failed = df_edit_load_without_preview(&truncated, unreadable);
	df_expect_bool_eq(t, false, df_edit_load_has_source_pixels(&failed), "an undecodable file has no editable pixels",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_IMAGE_DISPLAY_FAILED), df_edit_load_status_text(&failed, false),
	                  "an undecodable file says it failed rather than loading", __FILE__, __LINE__);

	df_files ff;
	if (DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		uint8_t jpg_path_buf[DF_PATH_CAP];
		const dd_string jpg_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(jpg_path_buf, sizeof jpg_path_buf));
		df_file_load_result loaded = df_files_load(&ff, jpg_path, false, DF_DECODE_INTENT_EDIT);
		const ld_size fitted = draw_scale_dimensions_to_size(df_file_load_result_dimensions(&loaded),
		                                                     (ld_size){640, 480}, true);
		const df_image* ok_preview = df_file_load_result_to_surface(&loaded, fitted, false, NULL, 0,
		                                                            DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true, df_edit_preview_failure(ok_preview, &loaded, fitted) == DF_LOAD_FAILURE_NONE,
		                  "a decoded preview is not a failure", __FILE__, __LINE__);
		df_image_release(ok_preview);

		const int64_t restore_budget = df_render_max_decode_bytes();
		df_render_set_max_decode_bytes(64 * 1024);
		const df_image* refused_preview = df_file_load_result_to_surface(&loaded, fitted, false, NULL, 0,
		                                                                 DF_DECODE_INTENT_EDIT);
		const df_file_load_failure refused = df_edit_preview_failure(refused_preview, &loaded, fitted);
		df_image_release(refused_preview);
		df_render_set_max_decode_bytes(restore_budget);

		df_expect_bool_eq(t, true, refused == DF_LOAD_FAILURE_TOO_LARGE, "a budget refusal is too large", __FILE__,
		                  __LINE__);
		const df_file_load_result too_large_state = df_edit_load_without_preview(&loaded, refused);
		df_expect_text_eq(t, df_tt(DF_T_IMAGE_TOO_LARGE), df_edit_load_status_text(&too_large_state, false),
		                  "a budget refusal says the image is too large", __FILE__, __LINE__);

		df_file_load_result_free(&loaded);
		df_files_free(&ff);
	}

	df_file_load_result_free(&truncated);
	df_array_free(&png);
}

static void should_apply_pending_edit_crop_after_async_load(dd_test* t)
{
	df_file_load_result loaded;
	df_file_load_result_init(&loaded);
	loaded.success = true;
	loaded.s = make_test_surface((ld_size){200, 100}, DD_ORIENTATION_TOP_LEFT);

	const df_rectd pending = {0.25, 0.25, 0.5, 0.5};
	df_quadd crop;
	memset(&crop, 0, sizeof crop);
	const bool has_crop = df_edit_pending_crop_for_loaded_photo(true, pending, &loaded, false, &crop);

	df_expect_bool_eq(t, true, has_crop, "async bitmap load keeps the crop that opened Edit", __FILE__, __LINE__);
	const df_rectd bounds = has_crop ? df_quadd_bounding_rect(crop) : (df_rectd){0.0, 0.0, 0.0, 0.0};
	df_expect_i32_eq(t, 50, (int32_t)llround(bounds.x), "pending crop maps left to source pixels", __FILE__, __LINE__);
	df_expect_i32_eq(t, 25, (int32_t)llround(bounds.y), "pending crop maps top to source pixels", __FILE__, __LINE__);
	df_expect_i32_eq(t, 150, (int32_t)llround(bounds.x + bounds.width), "pending crop maps right to source pixels",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 75, (int32_t)llround(bounds.y + bounds.height), "pending crop maps bottom to source pixels",
	                 __FILE__, __LINE__);

	df_file_load_result empty;
	df_file_load_result_init(&empty);
	df_quadd empty_crop;
	memset(&empty_crop, 0, sizeof empty_crop);
	df_expect_bool_eq(t, false, df_edit_pending_crop_for_loaded_photo(true, pending, &empty, false, &empty_crop),
	                  "failed load does not fabricate an editable crop", __FILE__, __LINE__);

	df_file_load_result_free(&empty);
	df_file_load_result_free(&loaded);
}

static void should_draw_retained_edit_preview_while_replacement_is_pending(dd_test* t)
{
	const df_edit_preview_render_decision retained = df_decide_edit_preview_render(true, false, true);
	df_expect_bool_eq(t, true, retained.draw_texture,
	                  "a retained texture remains visible while the next preview decodes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, retained.crop_interactive, "visible retained pixels keep the crop handles live",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, retained.show_loading, "loading text does not replace a visible retained preview",
	                  __FILE__, __LINE__);

	const df_edit_preview_render_decision empty = df_decide_edit_preview_render(false, false, true);
	df_expect_bool_eq(t, false, empty.draw_texture, "no texture means nothing pixel-backed can be drawn", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, empty.crop_interactive, "crop handles are cleared while no picture is visible",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, empty.show_loading, "no retained texture shows the bounded loading state", __FILE__,
	                  __LINE__);
}

static void should_coalesce_edit_load_and_preview_requests_to_the_latest(dd_test* t)
{
	const df_edit_request_coalescing_decision first = df_decide_edit_request_coalescing(false);
	df_expect_bool_eq(t, true, first.start_now, "the first request starts immediately", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, first.remember_latest, "with no in-flight request there is nothing to coalesce",
	                  __FILE__, __LINE__);

	const df_edit_request_coalescing_decision second = df_decide_edit_request_coalescing(true);
	const df_edit_request_coalescing_decision third = df_decide_edit_request_coalescing(true);
	df_expect_bool_eq(t, false, second.start_now, "an in-flight request blocks immediate duplicate work", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, second.remember_latest, "the blocked request becomes the latest wanted work", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, third.start_now, "a later in-flight request is also coalesced", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, third.remember_latest, "and replaces the previous latest wanted work", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_should_start_edit_follow_up_request(true), "completion starts one follow-up",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_start_edit_follow_up_request(false),
	                  "with no latest request, completion starts none", __FILE__, __LINE__);
}

static void should_withhold_edit_pixel_controls_until_source_pixels_are_loaded(dd_test* t)
{
	df_expect_bool_eq(t, false, df_edit_pixel_controls_visible(true, false),
	                  "bitmap controls are withheld until source pixels exist", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_edit_pixel_controls_visible(true, true),
	                  "bitmap controls appear once pixels are loaded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_pixel_controls_visible(false, true), "non-bitmaps never show pixel controls",
	                  __FILE__, __LINE__);
}

// Issue #268 - Edit opens a video or a sound file in a format it copies back, as well as a photo.
static void should_open_in_edit_the_videos_and_sound_files_it_copies_back(dd_test* t)
{
	static const struct
	{
		const char* name;
		bool expected;
		const char* msg;
	} cases[] = {
		{"Test.jpg", true, "a photo"},
		{"clip.mp4", true, "a video in a format Edit writes back"},
		{"song.flac", true, "a sound file in one"},
		{"clip.mpg", true, "one in a format it does not write, saved as an MP4"},
		{"tune.xm", false, "not a tune played from what is drawn of it"},
	};

	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = test_file_path(df_cs(cases[i].name), dd_slice_of(path_buf, sizeof path_buf));
		df_item item;
		memset(&item, 0, sizeof item);
		df_index_folder* folder = make_single_file_folder(path, 0, &item);
		if (DD_EXPECT(t, folder != NULL))
		{
			df_expect_bool_eq(t, cases[i].expected, df_can_edit_in_edit_view(&item), cases[i].msg, __FILE__, __LINE__);
			df_index_folder_release(folder);
		}
	}
}

// A file whose folder had no path was named by its own name alone, which the current folder resolves: an edit, a move
// or a delete of the item reached a file of that name wherever the program was started.
static void should_give_no_path_for_a_file_whose_folder_has_none(dd_test* t)
{
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(df_cs("Test.jpg"), 0, &item);
	if (DD_EXPECT(t, folder != NULL))
	{
		uint8_t buf[DF_PATH_CAP];
		memcpy(buf, "stale", 6);
		df_expect_size_eq(t, 0, df_item_path(&item, dd_slice_of(buf, sizeof buf)).len,
		                  "a file in a folder with no path has no path", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, buf[0] == 0, "and leaves the buffer empty", __FILE__, __LINE__);
		df_index_folder_release(folder);
	}
}

// A HEIF is edited as any photo is, though Diffractor encodes no HEIC: Edit's own turn, which the file keeps in its
// images' rotations, is saved over it, and anything more is saved as a JPEG of its own. An AVIF, which Diffractor
// encodes, is saved over itself whatever the edit.
static void should_save_a_heif_turned_in_edit_over_itself(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(test_file_path(df_cs("melnik.heic"), dd_slice_of(path_buf, sizeof path_buf)));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT(t, listed != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_expect_bool_eq(t, true, df_can_edit_in_edit_view(listed), "a HEIF opens in Edit", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, listed->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_view_edit_ops.activate(&fx->state, (ld_size){800, 600});
	(void)df_async_drain(1024);

	df_files ff;
	if (DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_EDIT);
		const ld_size dimensions = df_file_load_result_dimensions(&loaded);
		df_file_load_result_free(&loaded);
		df_expect_bool_eq(t, true, df_edit_view_can_edit_pixels(), "its picture is loaded to edit", __FILE__, __LINE__);

		df_edit_view_rotate_clockwise();
		df_image_edits turned_edits;
		df_image_edits_init(&turned_edits);
		turned_edits.crop = df_quadd_transform(df_quadd_from_size(dimensions), DRAW_SIMPLE_ROT_90);
		df_expect_bool_eq(t, true, df_files_saves_in_place(path, &turned_edits, dimensions),
		                  "turned, it is saved over itself", __FILE__, __LINE__);

		df_image_edits cropped_edits;
		df_image_edits_init(&cropped_edits);
		cropped_edits.crop = df_quadd_crop(df_quadd_from_size(dimensions),
		                                   (df_rectd){0.0, 0.0, dimensions.width / 2.0, dimensions.height / 2.0});
		df_expect_bool_eq(t, false, df_files_saves_in_place(path, &cropped_edits, dimensions),
		                  "cropped, it is saved as a JPEG", __FILE__, __LINE__);

		uint8_t jpg_buf[DF_PATH_CAP];
		const dd_string jpg_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(jpg_buf, sizeof jpg_buf));
		df_expect_bool_eq(t, true, df_files_saves_in_place(jpg_path, &cropped_edits, dimensions),
		                  "as a JPEG cropped is saved over itself", __FILE__, __LINE__);

		uint8_t avif_buf[DF_PATH_CAP];
		const dd_string avif_path = test_file_path(df_cs("hato.profile0.10bpc.yuv420.avif"),
		                                           dd_slice_of(avif_buf, sizeof avif_buf));
		df_expect_bool_eq(t, true, df_files_saves_in_place(avif_path, &cropped_edits, dimensions), "and so is an AVIF",
		                  __FILE__, __LINE__);
		df_files_free(&ff);
	}

	df_view_edit_ops.deactivate(&fx->state);
	df_edit_view_reset();
	df_test_fixture_destroy(fx);
}

// Edit keeps its own copy of the item it edits, holding the item's folder block, so the copy stays whole when the
// listing lets the item go - as a save over the file does when the index lists the file again - and gives the block
// back once the item is forgotten.
static void should_hold_the_folder_of_the_item_edit_edits(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(test_file_path(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf)));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	const df_item* listed = folder != NULL ? df_listing_add(&fx->state.listing, &item) : NULL;
	if (!DD_EXPECT(t, listed != NULL) || listed == NULL)
	{
		df_index_folder_release(folder);
		df_test_fixture_destroy(fx);
		return;
	}
	{
		const uint64_t key = listed->key;
		char listed_buf[DF_PATH_CAP];
		const dd_string listed_path = df_intern(df_item_path(listed, dd_slice_of(listed_buf, sizeof listed_buf)));
		const uint32_t listed_refs = sys_atomic_load_u32(&folder->shared.refs);
		df_view_state_set_edit_item(&fx->state, listed);
		df_expect_u32_eq(t, listed_refs + 1u, sys_atomic_load_u32(&folder->shared.refs),
		                 "the item edited holds its folder", __FILE__, __LINE__);

		df_listing_clear(&fx->state.listing);
		const uint32_t unlisted_refs = sys_atomic_load_u32(&folder->shared.refs);
		const df_item* edited = df_view_state_edit_item(&fx->state);
		df_expect_bool_eq(t, true, edited != NULL && edited->key == key && edited->folder == folder,
		                  "and is still the item edited once the listing lets it go", __FILE__, __LINE__);
		if (edited != NULL)
		{
			char buf[DF_PATH_CAP];
			df_expect_text_eq(t, listed_path, df_item_path(edited, dd_slice_of(buf, sizeof buf)),
			                  "read whole from the folder it holds", __FILE__, __LINE__);
		}

		df_view_state_set_edit_item(&fx->state, edited);
		df_expect_u32_eq(t, unlisted_refs, sys_atomic_load_u32(&folder->shared.refs),
		                 "set to itself, it keeps one reference", __FILE__, __LINE__);
		df_view_state_set_edit_item(&fx->state, NULL);
		df_expect_u32_eq(t, unlisted_refs - 1u, sys_atomic_load_u32(&folder->shared.refs),
		                 "and forgotten, gives it back", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_view_state_edit_item(&fx->state) == NULL, "leaving nothing to edit", __FILE__,
		                  __LINE__);
	}
	df_index_folder_release(folder);
	df_test_fixture_destroy(fx);
}

static dd_string make_edit_photo_copy(dd_test* t)
{
	uint8_t temp_buf[DF_PATH_CAP];
	const dd_string path = df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(temp_buf, sizeof temp_buf)));
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src = test_file_path(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	sys_transfer_result tr;
	const dd_status copy_status = sys_copy_file(src, path, NULL, &scratch, &tr, NULL);
	dd_arena_free(&scratch);
	return DD_EXPECT_OK(t, copy_status) ? path : df_string_empty();
}

// A save over the file Edit shows is written on a worker that reads no view state. The display lets the file go while
// it is written and has it back once the save is shown, and the item edited is the one saved, as the index lists it
// again.
static void should_save_a_photo_turned_in_edit_over_itself(dd_test* t)
{
	const dd_string path = make_edit_photo_copy(t);
	if (path.len == 0)
	{
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT(t, listed != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	const uint64_t key = listed->key;
	fx->state.view_mode = DF_VIEW_TYPE_EDIT;
	df_view_state_select_item(&fx->state, key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_view_edit_ops.activate(&fx->state, (ld_size){800, 600});
	(void)df_async_drain(1024);
	df_expect_bool_eq(t, true, df_edit_view_can_edit_pixels(), "its picture is loaded to edit", __FILE__, __LINE__);

	df_array before;
	df_array_init(&before, sizeof(uint8_t));
	(void)DD_EXPECT_OK(t, df_test_read_file(path, &before));

	const uint32_t detached = df_file_handles_detached_read();
	df_edit_view_rotate_clockwise();
	df_edit_view_save_current();
	df_expect_u32_eq(t, detached + 1u, df_file_handles_detached_read(),
	                 "the display lets the file go while it is written", __FILE__, __LINE__);

	(void)df_async_drain(1024);
	(void)df_async_drain(1024);
	df_expect_u32_eq(t, detached, df_file_handles_detached_read(), "and has it back once the save is shown", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 0, fx->state.file_handle_detach_count, "the display holds no detach", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_view_has_changes(), "the turn is saved", __FILE__, __LINE__);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	(void)DD_EXPECT_OK(t, df_test_read_file(path, &after));
	df_expect_bool_eq(t, true,
	                  before.count != after.count ||
	                      (before.count > 0 &&
	                       memcmp(df_array_at(&before, 0), df_array_at(&after, 0), before.count) != 0),
	                  "over the file", __FILE__, __LINE__);
	df_array_free(&after);
	df_array_free(&before);

	const df_item* edited = df_view_state_edit_item(&fx->state);
	char buf[DF_PATH_CAP];
	df_expect_bool_eq(t, true,
	                  edited != NULL && edited->key == key &&
	                      df_text_ieq(df_item_path(edited, dd_slice_of(buf, sizeof buf)), path),
	                  "and the item edited is the one saved", __FILE__, __LINE__);

	df_view_edit_ops.deactivate(&fx->state);
	df_edit_view_reset();
	df_test_fixture_destroy(fx);
}

// Save & close settles the current draft, not a request or a completion from an older draft.
static void should_close_photo_edit_only_after_its_current_save(dd_test* t)
{
	const dd_string path = make_edit_photo_copy(t);
	if (path.len == 0)
	{
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_item item = {0};
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	df_index_folder_release(folder);
	if (DD_EXPECT(t, listed != NULL))
	{
		df_view_state* vs = &fx->state;
		vs->view_mode = DF_VIEW_TYPE_EDIT;
		df_view_state_select_item(vs, listed->key, false, false, false);
		df_view_state_update_selection(vs);
		df_view_edit_ops.activate(vs, (ld_size){800, 600});
		(void)df_async_drain(1024);
		(void)DD_EXPECT(t, df_edit_view_can_edit_pixels());
		df_edit_view_rotate_clockwise();
		const uint32_t detached = df_file_handles_detached_read();

		df_async_refuse_queue_for_tests(DF_QUEUE_WORK, true);
		df_edit_view_save_and_close();
		df_async_refuse_queue_for_tests(DF_QUEUE_WORK, false);
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes());
		(void)DD_EXPECT(t, df_file_handles_detached_read() == detached);

		df_array original;
		df_array_init(&original, sizeof(uint8_t));
		(void)DD_EXPECT_OK(t, df_test_read_file(path, &original));
		const dd_string bad = df_cs("Not a photo");
		(void)DD_EXPECT(t, df_test_write_file(path, (dd_view_u8){bad.p, bad.len}));
		df_edit_view_save_and_close();
		(void)df_async_drain(1024);
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes());
		(void)DD_EXPECT(t, df_file_handles_detached_read() == detached);
		// A decodable replacement must not inherit the draft for the photo we opened.
		uint8_t* extra = df_array_push(&original);
		if (DD_EXPECT(t, extra != NULL))
		{
			*extra = 1;
		}
		(void)DD_EXPECT(t, df_test_write_file(path, df_array_bytes(&original)));
		df_edit_view_save_current();
		(void)df_async_drain(1024);
		sys_file_info replaced;
		(void)DD_EXPECT(t, sys_path_info(path, &replaced, NULL) == DD_OK && replaced.size == original.count);
		(void)DD_EXPECT(t, df_edit_view_has_changes());
		df_array_free(&original);
		df_view_edit_ops.deactivate(vs);
		df_view_edit_ops.activate(vs, (ld_size){800, 600});
		(void)df_async_drain(1024);
		df_edit_view_rotate_clockwise();

		// A writer can preserve the length and dates while changing the bytes.
		df_array same_size;
		df_array_init(&same_size, sizeof(uint8_t));
		(void)DD_EXPECT_OK(t, df_test_read_file(path, &same_size));
		if (DD_EXPECT(t, same_size.count > 0))
		{
			uint8_t* last = df_array_at(&same_size, same_size.count - 1);
			*last = 2;
			(void)DD_EXPECT(t, df_test_write_file(path, df_array_bytes(&same_size)));
			(void)DD_EXPECT_OK(t, sys_path_set_times(path, SYS_TIME_UNSET, replaced.modified, replaced.accessed, NULL));
			df_edit_view_save_current();
			(void)df_async_drain(1024);
			(void)DD_EXPECT(t, df_edit_view_has_changes());
			*last = 1;
			(void)DD_EXPECT(t, df_test_write_file(path, df_array_bytes(&same_size)));
			(void)DD_EXPECT_OK(t, sys_path_set_times(path, SYS_TIME_UNSET, replaced.modified, replaced.accessed, NULL));
		}
		df_array_free(&same_size);

		df_edit_view_save_current();
		df_edit_view_set_brightness_for_tests(0.1);
		(void)df_async_drain(1024);
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes());

		df_edit_view_save_and_close();
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_file_handles_detached_read() == detached + 1u);
		df_edit_view_set_brightness_for_tests(0.2);
		(void)df_async_drain(1024);
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes());
		(void)DD_EXPECT(t, df_file_handles_detached_read() == detached);

		df_edit_view_save_and_close();
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT);
		(void)df_async_drain(1024);
		(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_ITEMS);
		(void)DD_EXPECT(t, df_file_handles_detached_read() == detached);
		df_view_edit_ops.deactivate(vs);
		df_edit_view_reset();
	}
	df_test_fixture_destroy(fx);
}

static void should_count_the_edit_histogram_as_the_colour_is_graded(dd_test* t)
{
	draw_grade* grading = dd_alloc(t->alloc, sizeof *grading);
	if (!DD_EXPECT(t, grading != NULL))
	{
		return;
	}
	df_array samples;
	df_array_init(&samples, sizeof(df_edit_rgb_sample));
	for (int32_t i = 0; i < 100; ++i)
	{
		df_edit_rgb_sample* s = (df_edit_rgb_sample*)df_array_push(&samples);
		if (s != NULL)
		{
			s->c[0] = 0.0f;
			s->c[1] = 0.0f;
			s->c[2] = 0.0f;
		}
	}
	for (int32_t i = 0; i < 100; ++i)
	{
		df_edit_rgb_sample* s = (df_edit_rgb_sample*)df_array_push(&samples);
		if (s != NULL)
		{
			s->c[0] = 1.0f;
			s->c[1] = 1.0f;
			s->c[2] = 1.0f;
		}
	}
	for (int32_t i = 0; i < 200; ++i)
	{
		df_edit_rgb_sample* s = (df_edit_rgb_sample*)df_array_push(&samples);
		if (s != NULL)
		{
			s->c[0] = 0.5f;
			s->c[1] = 0.25f;
			s->c[2] = 0.75f;
		}
	}

	const df_edit_rgb_sample_view sample_view = {(const df_edit_rgb_sample*)samples.p, samples.count};
	const df_edit_histogram as_is = df_count_edit_histogram(sample_view, NULL);
	df_expect_u32_eq(t, 400u, as_is.samples, "every sample is counted", __FILE__, __LINE__);
	df_expect_u32_eq(t, 100u, as_is.counts[0][0], "black at the bottom level", __FILE__, __LINE__);
	df_expect_u32_eq(t, 100u, as_is.counts[2][DF_EDIT_HISTOGRAM_LEVELS - 1], "white at the top", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, as_is.counts[0][32] == 200 && as_is.counts[1][16] == 200 && as_is.counts[2][48] == 200,
	                  "each channel of a colour at its own level", __FILE__, __LINE__);
	df_expect_u32_eq(t, 200u, df_edit_histogram_peak(&as_is), "scaled to the fullest level short of black and white",
	                 __FILE__, __LINE__);

	draw_transform grade;
	draw_grade_set(grading, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.5, 0.0, 0.0);
	draw_transform_identity(&grade);
	draw_grade_transform(grading, &grade);
	const df_edit_histogram graded = df_count_edit_histogram(sample_view, &grade);
	int32_t red_level = -1;
	for (int32_t level = 0; level < DF_EDIT_HISTOGRAM_LEVELS; ++level)
	{
		if (graded.counts[0][level] == 200u)
		{
			red_level = level;
			break;
		}
	}
	char msg[96];
	(void)snprintf(msg, sizeof msg, "graded brighter, a colour moves up the levels (%d)", red_level);
	df_expect_bool_eq(t, true, red_level > 32 && red_level < DF_EDIT_HISTOGRAM_LEVELS - 1, msg, __FILE__, __LINE__);
	df_expect_u32_eq(t, 100u, graded.counts[0][0], "and black stays black", __FILE__, __LINE__);
	df_array_free(&samples);

	// Red, green and blue whichever way round a picture keeps them; a wholly transparent pixel is no colour.
	df_image* packed = df_image_create(DD_PIXEL_BGRA8, 2, 1);
	if (DD_EXPECT(t, packed != NULL))
	{
		static const uint8_t blue_first[8] = {0, 0, 255, 255, 255, 0, 0, 0};
		memcpy(packed->pixels.pixels, blue_first, sizeof blue_first);
		df_array read;
		df_array_init(&read, sizeof(df_edit_rgb_sample));
		if (DD_EXPECT_OK(t, df_edit_histogram_samples(packed, 16384, &read)))
		{
			df_expect_size_eq(t, 1, read.count, "a transparent pixel is left out", __FILE__, __LINE__);
			if (read.count > 0)
			{
				const df_edit_rgb_sample* s = (const df_edit_rgb_sample*)df_array_at(&read, 0);
				df_expect_bool_eq(t, true,
				                  s->c[0] > 254.4f / 255.0f && s->c[1] < 0.6f / 255.0f && s->c[2] < 0.6f / 255.0f,
				                  "a packed pixel's red read as red, within its byte's step", __FILE__, __LINE__);
			}
		}
		df_array_free(&read);
		df_image_release(packed);
	}

	df_image* wide = df_image_create(DD_PIXEL_RGBX16, 1, 1);
	if (DD_EXPECT(t, wide != NULL))
	{
		static const uint16_t red_first[4] = {65535, 0, 0, 65535};
		memcpy(wide->pixels.pixels, red_first, sizeof red_first);
		df_array read;
		df_array_init(&read, sizeof(df_edit_rgb_sample));
		if (DD_EXPECT_OK(t, df_edit_histogram_samples(wide, 16384, &read)) && read.count > 0)
		{
			const df_edit_rgb_sample* s = (const df_edit_rgb_sample*)df_array_at(&read, 0);
			df_expect_bool_eq(t, true, s->c[0] == 1.0f && s->c[1] == 0.0f && s->c[2] == 0.0f,
			                  "and a sixteen-bit pixel's", __FILE__, __LINE__);
		}
		df_array_free(&read);
		df_image_release(wide);
	}

	df_image* large = df_image_create(DD_PIXEL_BGRX8, 400, 300);
	if (DD_EXPECT(t, large != NULL))
	{
		df_array read;
		df_array_init(&read, sizeof(df_edit_rgb_sample));
		(void)df_edit_histogram_samples(large, 1000, &read);
		(void)snprintf(msg, sizeof msg, "about as many as asked for (%zu)", read.count);
		df_expect_bool_eq(t, true, read.count > 500 && read.count <= 1100, msg, __FILE__, __LINE__);
		df_array_free(&read);
		df_image_release(large);
	}

	// The darks of a byte-deep photo, brightened: each byte read within its step, they spread over the levels they
	// are stretched to as smoothly as they shade, with no level of a run short of its neighbours, as a comb's teeth.
	df_image* dark = df_image_create(DD_PIXEL_BGRX8, 192, 64);
	if (DD_EXPECT(t, dark != NULL))
	{
		for (int32_t y = 0; y < 64; ++y)
		{
			uint8_t* row = dark->pixels.pixels + (ptrdiff_t)y * dark->pixels.stride;
			for (int32_t x = 0; x < 192; ++x)
			{
				const uint8_t v = (uint8_t)((y * 192 + x) % 48);
				row[x * 4 + 0] = v;
				row[x * 4 + 1] = v;
				row[x * 4 + 2] = v;
				row[x * 4 + 3] = 255;
			}
		}
		df_array dark_samples;
		df_array_init(&dark_samples, sizeof(df_edit_rgb_sample));
		if (DD_EXPECT_OK(t, df_edit_histogram_samples(dark, 192 * 64, &dark_samples)))
		{
			draw_transform lift;
			draw_grade_set(grading, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0);
			draw_transform_identity(&lift);
			draw_grade_transform(grading, &lift);
			const df_edit_histogram lifted = df_count_edit_histogram(
				(df_edit_rgb_sample_view){(const df_edit_rgb_sample*)dark_samples.p, dark_samples.count}, &lift);
			int32_t teeth = 0;
			for (int32_t level = 2; level < 24; ++level)
			{
				const uint32_t nbr = lifted.counts[1][level - 1] < lifted.counts[1][level + 1]
				                         ? lifted.counts[1][level - 1]
				                         : lifted.counts[1][level + 1];
				if (lifted.counts[1][level] * 4 < nbr * 3)
				{
					++teeth;
				}
			}
			df_expect_i32_eq(t, 0, teeth, "brightened darks count with no comb", __FILE__, __LINE__);
		}
		df_array_free(&dark_samples);
		df_image_release(dark);
	}
	dd_free(t->alloc, grading, sizeof *grading);

	// The handles under it stand where their sliders move the tone curve's points.
	df_expect_f64_eq(t, 0.2, df_edit_tone_handle_position(0, 0.0), "the darks' at a fifth", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.6, df_edit_tone_handle_position(1, 1.0), "the midtones' a tenth further at the most",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.7, df_edit_tone_handle_position(2, -2.0), "the lights' no further than that", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 0.5, df_edit_tone_handle_value(0, 0.25), "and a handle dragged sets its slider", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 1.0, df_edit_tone_handle_value(2, 1.0), "no further than its slider goes", __FILE__, __LINE__);
}

static void should_move_a_tone_slider_by_its_histogram_handle(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(test_file_path(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf)));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT(t, listed != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_view_state_select_item(&fx->state, listed->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	// The preview is decoded to fit the canvas, so it is given the bounds a layout pass would give it.
	df_edit_view_canvas_for_tests()->control.bounds = (ld_rectf){0.0f, 0.0f, 800.0f, 600.0f};
	df_view_edit_ops.activate(&fx->state, (ld_size){800, 600});
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, true, df_edit_view_can_edit_pixels(), "the photo is loaded to edit", __FILE__, __LINE__);
	const df_edit_histogram* hist = df_edit_view_histogram();
	df_expect_bool_eq(t, true, hist != NULL && hist->samples > 0, "and its preview counted", __FILE__, __LINE__);

	ui_canvas_state* hc = df_edit_view_histogram_canvas_for_tests();
	const uint32_t hist_id = df_edit_view_histogram_id_for_tests();
	hc->control.bounds = (ld_rectf){0.0f, 0.0f, 380.0f, 120.0f};

	draw_text_host text_host = draw_test_host();
	draw_text_cache_config tc_cfg;
	memset(&tc_cfg, 0, sizeof tc_cfg);
	tc_cfg.fonts = 16;
	tc_cfg.entries = 64;
	tc_cfg.arena_bytes = 65536;
	tc_cfg.scratch_glyphs = 1024;
	tc_cfg.scratch_lines = 128;
	draw_text_cache* tc = NULL;
	(void)draw_text_cache_create(&text_host, &tc_cfg, t->alloc, &tc);

	draw_list list;
	memset(&list, 0, sizeof list);
	dd_arena draw_arena;
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	dd_arena paint_scratch;
	dd_arena_init_growable(&paint_scratch, t->alloc, 4096);
	draw_recorder rec = draw_list_begin(&list, &draw_arena);
	ui_event paint_ev;
	memset(&paint_ev, 0, sizeof paint_ev);
	paint_ev.type = UI_EV_PAINT;
	paint_ev.id = hist_id;
	paint_ev.in.paint.rec = &rec;
	paint_ev.in.paint.text = tc;
	paint_ev.in.paint.scratch = &paint_scratch;
	paint_ev.in.paint.pixels = (ld_rect){0, 0, 380, 120};
	paint_ev.in.paint.scale = 1.0f;
	(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &paint_ev, NULL);
	(void)draw_list_end(&rec);
	dd_arena_free(&paint_scratch);
	if (tc != NULL)
	{
		draw_text_cache_destroy(tc, t->alloc);
	}

	ld_pointf apexes[8];
	size_t apex_count = 0;
	int32_t hist_polys = 0;
	const draw_cmd_view cmds = draw_list_commands(&list);
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* cmd = &cmds.p[i];
		if (cmd->op == DRAW_OP_POLYGON)
		{
			const draw_pointf_view pts = draw_list_points(&list, cmd);
			if (pts.len == 3 && apex_count < 8)
			{
				apexes[apex_count++] = pts.p[0];
			}
			else if (pts.len > 3)
			{
				++hist_polys;
			}
		}
	}
	dd_arena_free(&draw_arena);

	df_expect_size_eq(t, 3, apex_count, "a handle each for the darks, the midtones and the lights", __FILE__, __LINE__);
	if (apex_count == 3)
	{
		df_expect_bool_eq(t, true, apexes[0].x < apexes[1].x && apexes[1].x < apexes[2].x, "left to right", __FILE__,
		                  __LINE__);
	}
	df_expect_i32_eq(t, 4, hist_polys,
	                 "over a histogram: grey where all three channels reach, and each channel above that", __FILE__,
	                 __LINE__);

	if (apex_count == 3)
	{
		const double width = (double)(apexes[2].x - apexes[0].x) / 0.6;
		const ld_point grab = {(int32_t)llround((double)apexes[0].x), (int32_t)llround((double)apexes[0].y) + 2};

		ui_event ev;
		memset(&ev, 0, sizeof ev);
		ev.type = UI_EV_POINTER;
		ev.id = hist_id;
		ev.in.input.kind = UI_IN_POINTER_MOVE;
		ev.in.input.at = (ld_pointf){(float)grab.x, (float)grab.y};
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);
		df_expect_bool_eq(t, true, hc->cursor != UI_CURSOR_ARROW, "the darks' handle is under the pointer", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, hc->cursor == UI_CURSOR_SIZE_H, "and is dragged sideways", __FILE__, __LINE__);

		const ld_point dragged = {grab.x + (int32_t)llround(width * 0.05), grab.y};
		ev.in.input.kind = UI_IN_POINTER_DOWN;
		ev.in.input.button = UI_POINTER_LEFT;
		ev.in.input.clicks = 1;
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);

		ev.in.input.kind = UI_IN_POINTER_MOVE;
		ev.in.input.at = (ld_pointf){(float)dragged.x, (float)dragged.y};
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);

		ev.in.input.kind = UI_IN_POINTER_UP;
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);

		const double darks_after = df_edit_view_darks_for_tests();
		df_expect_bool_eq(t, true, fabs(darks_after - 0.5) < 0.05,
		                  "half its reach to the right raises the darks half way", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(df_edit_view_edits_darks_for_tests() - darks_after) < 1e-6,
		                  "which the edit takes", __FILE__, __LINE__);

		const double kept = darks_after;
		ev.in.input.kind = UI_IN_POINTER_DOWN;
		ev.in.input.button = UI_POINTER_LEFT;
		ev.in.input.clicks = 1;
		ev.in.input.at = (ld_pointf){(float)dragged.x, (float)dragged.y};
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);

		ev.in.input.kind = UI_IN_POINTER_MOVE;
		ev.in.input.at = (ld_pointf){(float)(dragged.x - (int32_t)llround(width * 0.1)), (float)dragged.y};
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);
		df_expect_bool_eq(t, true, df_edit_view_darks_for_tests() < kept, "dragged back, they fall", __FILE__,
		                  __LINE__);

		memset(&ev, 0, sizeof ev);
		ev.type = UI_EV_KEY;
		ev.id = hist_id;
		ev.in.input.kind = UI_IN_KEY_DOWN;
		ev.in.input.key = UI_KEY_ESCAPE;
		const uint32_t esc_res = df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);
		df_expect_bool_eq(t, true, esc_res == UI_DONE, "Escape takes the drag back", __FILE__, __LINE__);
		df_expect_f64_eq(t, kept, df_edit_view_darks_for_tests(), "to where it started", __FILE__, __LINE__);

		memset(&ev, 0, sizeof ev);
		ev.type = UI_EV_POINTER;
		ev.id = hist_id;
		ev.in.input.kind = UI_IN_POINTER_DOWN;
		ev.in.input.button = UI_POINTER_LEFT;
		ev.in.input.clicks = 2;
		ev.in.input.at = (ld_pointf){(float)dragged.x, (float)dragged.y};
		(void)df_view_edit_ops.fn(&fx->state, df_view_edit_ops.view(), &ev, NULL);
		df_expect_f64_eq(t, 0.0, df_edit_view_darks_for_tests(), "and a double click puts the handle back at 0",
		                 __FILE__, __LINE__);
	}

	df_view_edit_ops.deactivate(&fx->state);
	df_edit_view_reset();
	df_test_fixture_destroy(fx);
}

static ld_rect quad_bounding_rect(const draw_quad* q)
{
	float min_x = q->a.x;
	float max_x = q->a.x;
	float min_y = q->a.y;
	float max_y = q->a.y;
	const ld_pointf pts[3] = {q->b, q->c, q->d};
	for (size_t i = 0; i < 3; ++i)
	{
		if (pts[i].x < min_x) min_x = pts[i].x;
		if (pts[i].x > max_x) max_x = pts[i].x;
		if (pts[i].y < min_y) min_y = pts[i].y;
		if (pts[i].y > max_y) max_y = pts[i].y;
	}
	return (ld_rect){(int32_t)min_x, (int32_t)min_y, (int32_t)max_x, (int32_t)max_y};
}

/* The text layouts the list names live in scratch. */
static void paint_edit_canvas_in(df_view_state* s, draw_text_cache* tc, draw_list* list, dd_arena* draw_arena,
                                 dd_arena* scratch)
{
	memset(list, 0, sizeof *list);
	draw_recorder rec = draw_list_begin(list, draw_arena);
	ui_event paint_ev;
	memset(&paint_ev, 0, sizeof paint_ev);
	paint_ev.type = UI_EV_PAINT;
	paint_ev.id = df_edit_view_canvas_id_for_tests();
	paint_ev.in.paint.rec = &rec;
	paint_ev.in.paint.pixels = (ld_rect){0, 0, 800, 600};
	paint_ev.in.paint.scale = 1.0f;
	paint_ev.in.paint.text = tc;
	paint_ev.in.paint.scratch = scratch;
	(void)df_view_edit_ops.fn(s, df_view_edit_ops.view(), &paint_ev, NULL);
	(void)draw_list_end(&rec);
}

static void paint_edit_canvas_for_test(dd_test* t, df_view_state* s, draw_text_cache* tc, draw_list* list,
                                       dd_arena* draw_arena)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	paint_edit_canvas_in(s, tc, list, draw_arena, &scratch);
	dd_arena_free(&scratch);
}

static uint64_t make_edit_shortcut_photo(dd_test* t, df_view_state* s, bool green)
{
	df_image* image = make_test_surface((ld_size){40, 24}, DD_ORIENTATION_TOP_LEFT);
	if (!DD_EXPECT(t, image != NULL))
	{
		return 0;
	}
	const uint8_t color[4] = {0, green ? 255u : 0u, green ? 0u : 255u, 255};
	for (int32_t y = 0; y < image->pixels.height; ++y)
	{
		uint8_t* row = image->pixels.pixels + (ptrdiff_t)y * image->pixels.stride;
		for (int32_t x = 0; x < image->pixels.width; ++x)
		{
			memcpy(row + (size_t)x * sizeof color, color, sizeof color);
		}
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".png"), dd_slice_of(path_buf, sizeof path_buf));
	df_encoded_image* png = df_save_png(image, NULL, NULL, NULL);
	df_image_release(image);
	const bool written = png != NULL && df_test_write_file(path, df_encoded_image_data(png));
	df_encoded_image_release(png);
	if (!DD_EXPECT(t, written))
	{
		return 0;
	}
	df_item item;
	df_index_folder* folder = make_single_file_folder(path, 1, &item);
	bool added = false;
	if (folder != NULL)
	{
		/* Treat the photos as already indexed; only the image workers are needed. */
		item.flags |= DF_ITEM_HAS_COVER_ART;
		item.crc32c = 1;
		added = df_listing_add(&s->listing, &item) != NULL;
	}
	df_index_folder_release(folder);
	return DD_EXPECT(t, added) ? item.key : 0;
}

static draw_texture_ref recorded_edit_photo(dd_test* t, df_view_state* s, draw_text_cache* tc)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	draw_list list;
	paint_edit_canvas_for_test(t, s, tc, &list, &arena);
	draw_texture_ref ref = {0};
	const draw_cmd_view cmds = draw_list_commands(&list);
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* cmd = &cmds.p[i];
		if (cmd->op == DRAW_OP_IMAGE_QUAD || cmd->op == DRAW_OP_IMAGE_GRADED)
		{
			DD_EXPECT(t, ref.generation == 0);
			ref = cmd->p.quad.texture;
		}
		else if (cmd->op == DRAW_OP_IMAGE)
		{
			DD_EXPECT(t, ref.generation == 0);
			ref = cmd->p.image.texture;
		}
	}
	dd_arena_free(&arena);
	return ref;
}

static void should_draw_the_just_selected_photo_when_e_opens_edit(dd_test* t)
{
	df_view_state* s = dd_alloc(t->alloc, sizeof *s);
	if (!DD_EXPECT(t, s != NULL))
	{
		return;
	}
	df_settings* settings = dd_alloc(t->alloc, sizeof *settings);
	if (!DD_EXPECT(t, settings != NULL))
	{
		dd_free(t->alloc, s, sizeof *s);
		return;
	}
	memset(settings, 0, sizeof *settings);
	df_view_state_init(s, NULL, NULL);
	df_settings_set_test_instance(settings);
	df_view_state_set_test_instance(s);
	draw_text_cache* tc = NULL;
	draw_text_host th = draw_test_host();
	const draw_text_cache_config tc_cfg = {16, 64, 65536, 1024, 128};
	const bool ready = DD_EXPECT_OK(t, draw_text_cache_create(&th, &tc_cfg, t->alloc, &tc)) &&
	                   DD_EXPECT_OK(t,
	                                draw_textures_create(&(draw_textures_config){8, t->alloc}, t->alloc, &s->textures));
	if (ready)
	{
		const uint64_t keys[] = {make_edit_shortcut_photo(t, s, false), make_edit_shortcut_photo(t, s, true)};
		draw_texture_ref old = {0};
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
		for (size_t i = 0; i < sizeof keys / sizeof keys[0] && keys[i] != 0; ++i)
		{
			df_view_state_select_item(s, keys[i], false, false, false);
			if (i == 0)
			{
				DD_EXPECT(t, df_view_state_update_selection(s));
			}
			else
			{
				DD_EXPECT(t, s->display->item1_key == keys[0]);
			}
			DD_EXPECT(t, df_frame_test_shortcut('E', 0));
			if (!DD_EXPECT(t, s->view_mode == DF_VIEW_TYPE_EDIT))
			{
				break;
			}
			/* The detached window routes the shortcut; the real Edit view is activated and painted separately. */
			df_edit_view_canvas_for_tests()->control.bounds = (ld_rectf){0, 0, 800, 600};
			df_view_edit_ops.activate(s, (ld_size){800, 600});
			const df_item* edited = df_view_state_edit_item(s);
			df_expect_u64_eq(t, keys[i], edited != NULL ? edited->key : 0,
			                 "Edit opens the selected file, not the previous display", __FILE__, __LINE__);
			DD_EXPECT(t, recorded_edit_photo(t, s, tc).generation == 0);
			(void)df_async_drain(64);
			const draw_texture_ref ref = recorded_edit_photo(t, s, tc);
			const dd_image_view* drawn = draw_textures_get(s->textures, ref);
			if (DD_EXPECT(t, drawn != NULL && drawn->width == 40 && drawn->height == 24))
			{
				DD_EXPECT(t, drawn->pixels[0] == 0 && drawn->pixels[1] == (i == 0 ? 0 : 255) &&
				                 drawn->pixels[2] == (i == 0 ? 255 : 0));
			}
			DD_EXPECT(t, old.generation == 0 || draw_textures_get(s->textures, old) == NULL);
			old = ref;
			df_view_edit_ops.deactivate(s);
			df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
		}
	}
	(void)df_async_drain(64);
	df_edit_view_reset();
	draw_textures* textures = s->textures;
	df_view_state_free(s);
	if (textures != NULL)
	{
		draw_textures_destroy(textures, t->alloc);
	}
	if (tc != NULL)
	{
		draw_text_cache_destroy(tc, t->alloc);
	}
	df_view_state_set_test_instance(NULL);
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, settings, sizeof *settings);
	dd_free(t->alloc, s, sizeof *s);
}

static void should_compare_an_edit_with_the_original_by_its_handle(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	draw_textures* textures = NULL;
	(void)DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){4, df_alloc()}, df_alloc(), &textures));
	fx->state.textures = textures;

	draw_text_host th = draw_test_host();
	draw_text_cache_config tc_cfg;
	memset(&tc_cfg, 0, sizeof tc_cfg);
	tc_cfg.fonts = 16;
	tc_cfg.entries = 64;
	tc_cfg.arena_bytes = 65536;
	tc_cfg.scratch_glyphs = 1024;
	tc_cfg.scratch_lines = 128;
	draw_text_cache* tc = NULL;
	(void)DD_EXPECT_OK(t, draw_text_cache_create(&th, &tc_cfg, df_alloc(), &tc));

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(test_file_path(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf)));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT(t, listed != NULL))
	{
		draw_text_cache_destroy(tc, df_alloc());
		draw_textures_destroy(textures, df_alloc());
		fx->state.textures = NULL;
		df_test_fixture_destroy(fx);
		return;
	}

	df_view_state_select_item(&fx->state, listed->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	// The preview is decoded to fit the canvas, so it is given the bounds a layout pass would give it.
	df_edit_view_canvas_for_tests()->control.bounds = (ld_rectf){0.0f, 0.0f, 800.0f, 600.0f};
	df_view_edit_ops.activate(&fx->state, (ld_size){800, 600});
	(void)df_async_drain(1024);

	df_edit_view_set_brightness_for_tests(0.6);
	df_edit_view_rotate_clockwise();
	(void)df_async_drain(1024);

	dd_arena draw_arena;
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	draw_list list;
	paint_edit_canvas_for_test(t, &fx->state, tc, &list, &draw_arena);
	(void)df_async_drain(1024);
	dd_arena_free(&draw_arena);
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	paint_edit_canvas_for_test(t, &fx->state, tc, &list, &draw_arena);

	size_t pic_count = 0;
	bool first_graded = false;
	ld_rect shown = {0, 0, 0, 0};
	bool has_knob = false;
	ld_rect knob_bounds = {0, 0, 0, 0};
	const draw_cmd_view cmds = draw_list_commands(&list);
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* cmd = &cmds.p[i];
		if (cmd->op == DRAW_OP_IMAGE_GRADED || cmd->op == DRAW_OP_IMAGE_QUAD)
		{
			if (pic_count == 0)
			{
				first_graded = (cmd->op == DRAW_OP_IMAGE_GRADED);
				const draw_quad* q = draw_list_quad(&list, cmd);
				if (q != NULL)
				{
					shown = quad_bounding_rect(q);
				}
			}
			++pic_count;
		}
		else if (cmd->op == DRAW_OP_FILL_ELLIPSE && !has_knob)
		{
			has_knob = true;
			knob_bounds = cmd->p.rect.rect;
		}
	}

	df_expect_size_eq(t, 1, pic_count, "at rest the photo is drawn once", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, first_graded, "as edited", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (shown.bottom - shown.top) > (shown.right - shown.left), "turned as the edit turns it",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, has_knob, "with the before-and-after handle beside it", __FILE__, __LINE__);
	if (has_knob)
	{
		df_expect_bool_eq(t, true, knob_bounds.right <= shown.left,
		                  "resting clear of the picture where the view has room, so it covers none of it", __FILE__,
		                  __LINE__);
	}

	const ld_pointf at = {(float)(knob_bounds.left + knob_bounds.right) * 0.5f,
	                      (float)(knob_bounds.top + knob_bounds.bottom) * 0.5f};
	const ui_canvas_state* canvas = df_edit_view_canvas_for_tests();
	const uint32_t cid = df_edit_view_canvas_id_for_tests();
	ui_view* ev = df_view_edit_ops.view();

	ui_event mv_hover = {.type = UI_EV_POINTER,
	                     .id = cid,
	                     .in.input = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = at}};
	(void)df_view_edit_ops.fn(&fx->state, ev, &mv_hover, NULL);
	df_expect_bool_eq(t, true, canvas->cursor == UI_CURSOR_SIZE_H, "which the pointer finds, to drag sideways",
	                  __FILE__, __LINE__);

	const ld_pointf middle = {400.0f, at.y};
	ui_event pdown = {.type = UI_EV_POINTER,
	                  .id = cid,
	                  .in.input = {.kind = UI_IN_POINTER_DOWN,
	                               .via = UI_VIA_POINTER,
	                               .button = UI_POINTER_LEFT,
	                               .clicks = 1,
	                               .at = at}};
	ui_event pmove = {.type = UI_EV_POINTER,
	                  .id = cid,
	                  .in.input = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = middle}};
	(void)df_view_edit_ops.fn(&fx->state, ev, &pdown, NULL);
	(void)df_view_edit_ops.fn(&fx->state, ev, &pmove, NULL);

	dd_arena_free(&draw_arena);
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	paint_edit_canvas_for_test(t, &fx->state, tc, &list, &draw_arena);

	size_t cmp_pics = 0;
	bool before_graded = true;
	bool after_graded = false;
	ld_rect before_at = {0, 0, 0, 0};
	ld_rect after_at = {0, 0, 0, 0};
	ld_rect before_clip = {0, 0, 0, 0};
	ld_rect after_clip = {0, 0, 0, 0};
	ld_rect cur_clip = {0, 0, 0, 0};
	size_t text_count = 0;
	const draw_cmd_view cmp_cmds = draw_list_commands(&list);
	for (size_t i = 0; i < cmp_cmds.len; ++i)
	{
		const draw_cmd* cmd = &cmp_cmds.p[i];
		if (cmd->op == DRAW_OP_CLIP_PUSH)
		{
			cur_clip = cmd->p.clip.rect;
		}
		else if (cmd->op == DRAW_OP_IMAGE_GRADED || cmd->op == DRAW_OP_IMAGE_QUAD)
		{
			const draw_quad* q = draw_list_quad(&list, cmd);
			const ld_rect r = q != NULL ? quad_bounding_rect(q) : (ld_rect){0, 0, 0, 0};
			if (cmp_pics == 0)
			{
				before_graded = (cmd->op == DRAW_OP_IMAGE_GRADED);
				before_at = r;
				before_clip = cur_clip;
			}
			else if (cmp_pics == 1)
			{
				after_graded = (cmd->op == DRAW_OP_IMAGE_GRADED);
				after_at = r;
				after_clip = cur_clip;
			}
			++cmp_pics;
		}
		else if (cmd->op == DRAW_OP_TEXT)
		{
			++text_count;
		}
	}

	df_expect_size_eq(t, 2, cmp_pics, "the photo is drawn either side of the line", __FILE__, __LINE__);
	if (cmp_pics == 2)
	{
		df_expect_bool_eq(t, false, before_graded, "left of it as it was", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (before_at.right - before_at.left) > (before_at.bottom - before_at.top),
		                  "before its turn, as the file shows it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, after_graded, "right of it as edited", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (after_at.bottom - after_at.top) > (after_at.right - after_at.left),
		                  "and turned, as the edit will save it", __FILE__, __LINE__);
		df_expect_i32_eq(t, before_clip.right, after_clip.left, "the two meeting", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, abs(before_clip.right - (int32_t)middle.x) <= 1, "under the pointer", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, text_count >= 2, "each side named", __FILE__, __LINE__);
	}

	ui_event pup =
		{.type = UI_EV_POINTER,
	     .id = cid,
	     .in.input = {.kind = UI_IN_POINTER_UP, .via = UI_VIA_POINTER, .button = UI_POINTER_LEFT, .at = middle}};
	(void)df_view_edit_ops.fn(&fx->state, ev, &pup, NULL);
	df_edit_view_settle_compare_for_tests();
	df_expect_f64_eq(t, 0.0, (double)df_edit_view_compare_position(), "let go, it slides back to where it rests",
	                 __FILE__, __LINE__);

	dd_arena_free(&draw_arena);
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	paint_edit_canvas_for_test(t, &fx->state, tc, &list, &draw_arena);
	size_t rest_pics = 0;
	const draw_cmd_view rest_cmds = draw_list_commands(&list);
	for (size_t i = 0; i < rest_cmds.len; ++i)
	{
		if (rest_cmds.p[i].op == DRAW_OP_IMAGE_GRADED || rest_cmds.p[i].op == DRAW_OP_IMAGE_QUAD)
		{
			++rest_pics;
		}
	}
	df_expect_size_eq(t, 1, rest_pics, "and the edit shows whole again", __FILE__, __LINE__);

	(void)df_view_edit_ops.fn(&fx->state, ev, &pdown, NULL);
	(void)df_view_edit_ops.fn(&fx->state, ev, &pmove, NULL);
	ui_event esc = {.type = UI_EV_KEY,
	                .id = cid,
	                .in.input = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE}};
	const uint32_t esc_res = df_view_edit_ops.fn(&fx->state, ev, &esc, NULL);
	df_expect_bool_eq(t, true, esc_res == UI_DONE, "Escape lets go of it too", __FILE__, __LINE__);
	df_edit_view_settle_compare_for_tests();
	df_expect_f64_eq(t, 0.0, (double)df_edit_view_compare_position(), "and it slides back", __FILE__, __LINE__);

	// Preview is a pair of fitted pictures, not the split comparison with its handle held in the middle.
	df_edit_view_toggle_preview();
	dd_arena_free(&draw_arena);
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	paint_edit_canvas_for_test(t, &fx->state, tc, &list, &draw_arena);
	size_t preview_pics = 0;
	const draw_cmd_view preview_cmds = draw_list_commands(&list);
	for (size_t i = 0; i < preview_cmds.len; ++i)
	{
		const draw_cmd* cmd = &preview_cmds.p[i];
		if (cmd->op == DRAW_OP_IMAGE_GRADED || cmd->op == DRAW_OP_IMAGE_QUAD)
		{
			const draw_quad* q = draw_list_quad(&list, cmd);
			if (DD_EXPECT(t, q != NULL))
			{
				const ld_rect r = quad_bounding_rect(q);
				if (preview_pics == 0)
				{
					(void)DD_EXPECT(t, cmd->op == DRAW_OP_IMAGE_QUAD && r.left >= 0 && r.right <= 400);
					(void)DD_EXPECT(t, r.right - r.left > r.bottom - r.top);
				}
				else
				{
					(void)DD_EXPECT(t, cmd->op == DRAW_OP_IMAGE_GRADED && r.left >= 400 && r.right <= 800);
					(void)DD_EXPECT(t, r.bottom - r.top > r.right - r.left);
				}
			}
			++preview_pics;
		}
		(void)DD_EXPECT(t, cmd->op != DRAW_OP_FILL_ELLIPSE);
	}
	df_expect_size_eq(t, 2, preview_pics, "Preview shows the complete original beside the edit", __FILE__, __LINE__);

	// With no room beside the picture, it rests as far left as the whole handle shows.
	df_expect_i32_eq(t, 22, df_edit_compare_rest_x(4, 36, 8, 4), "an edge picture leaves the handle at the edge",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 174, df_edit_compare_rest_x(200, 36, 8, 4), "a narrow one has it beside the picture", __FILE__,
	                 __LINE__);

	dd_arena_free(&draw_arena);
	df_view_edit_ops.deactivate(&fx->state);
	df_edit_view_reset();
	draw_text_cache_destroy(tc, df_alloc());
	draw_textures_destroy(textures, df_alloc());
	fx->state.textures = NULL;
	df_test_fixture_destroy(fx);
}

typedef struct edit_photo_fixture
{
	df_test_fixture* fx;
	draw_textures* textures;
	draw_text_host host;
	draw_text_cache* text;
	dd_arena arena;
	dd_arena scratch;
	draw_list list;
} edit_photo_fixture;

static void close_edit_photo(dd_test* t, edit_photo_fixture* f)
{
	df_view_edit_ops.deactivate(&f->fx->state);
	df_edit_view_reset();
	dd_arena_free(&f->scratch);
	dd_arena_free(&f->arena);
	draw_text_cache_destroy(f->text, t->alloc);
	f->fx->state.textures = NULL;
	draw_textures_destroy(f->textures, t->alloc);
	df_test_fixture_destroy(f->fx);
}

/* Opens path in Edit, its photo still to be read: painted_edit_photo reads and draws it. */
static bool open_edit_photo(dd_test* t, edit_photo_fixture* f, dd_string path)
{
	memset(f, 0, sizeof *f);
	f->fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, f->fx != NULL))
	{
		return false;
	}
	(void)DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){4, t->alloc}, t->alloc, &f->textures));
	f->fx->state.textures = f->textures;
	f->host = draw_test_host();
	const draw_text_cache_config config = {.fonts = 16,
	                                       .entries = 64,
	                                       .arena_bytes = 65536,
	                                       .scratch_glyphs = 1024,
	                                       .scratch_lines = 128};
	(void)DD_EXPECT_OK(t, draw_text_cache_create(&f->host, &config, t->alloc, &f->text));
	dd_arena_init_growable(&f->arena, t->alloc, 4096);
	dd_arena_init_growable(&f->scratch, t->alloc, 4096);

	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&f->fx->state.listing, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT(t, listed != NULL && f->textures != NULL && f->text != NULL))
	{
		close_edit_photo(t, f);
		return false;
	}
	df_view_state_select_item(&f->fx->state, listed->key, false, false, false);
	df_view_state_update_selection(&f->fx->state);
	df_edit_view_canvas_for_tests()->control.bounds = (ld_rectf){0.0f, 0.0f, 800.0f, 600.0f};
	df_view_edit_ops.activate(&f->fx->state, (ld_size){800, 600});
	return true;
}

static draw_cmd_view repaint_edit_photo(dd_test* t, edit_photo_fixture* f)
{
	dd_arena_free(&f->arena);
	dd_arena_init_growable(&f->arena, t->alloc, 4096);
	dd_arena_free(&f->scratch);
	dd_arena_init_growable(&f->scratch, t->alloc, 4096);
	paint_edit_canvas_in(&f->fx->state, f->text, &f->list, &f->arena, &f->scratch);
	return draw_list_commands(&f->list);
}

/* The first paint asks for a picture of the size drawn, and the second draws it. */
static draw_cmd_view painted_edit_photo(dd_test* t, edit_photo_fixture* f)
{
	(void)df_async_drain(1024);
	(void)repaint_edit_photo(t, f);
	(void)df_async_drain(1024);
	return repaint_edit_photo(t, f);
}

static uint32_t send_edit_pointer(edit_photo_fixture* f, ui_input_kind kind, double x, double y)
{
	const ui_event e = {.type = UI_EV_POINTER,
	                    .id = df_edit_view_canvas_id_for_tests(),
	                    .in.input = {.kind = kind,
	                                 .via = UI_VIA_POINTER,
	                                 .button = kind == UI_IN_POINTER_MOVE ? 0 : UI_POINTER_LEFT,
	                                 .clicks = kind == UI_IN_POINTER_DOWN,
	                                 .at = {(float)x, (float)y}}};
	return df_view_edit_ops.fn(&f->fx->state, df_view_edit_ops.view(), &e, NULL);
}

static double point_distance(df_pointd a, df_pointd b)
{
	return hypot(a.x - b.x, a.y - b.y);
}

static bool crops_match(df_quadd a, df_quadd b)
{
	bool match = true;
	for (size_t i = 0; i < 4; ++i)
	{
		match = match && point_distance(a.points[i], b.points[i]) < 0.01;
	}
	return match;
}

/* Whether a crop is a rectangle, at whatever angle, with its corners on the photo. */
static bool crop_is_whole(df_quadd crop, ld_size photo)
{
	bool whole = fabs(point_distance(crop.points[0], crop.points[2]) - point_distance(crop.points[1], crop.points[3])) <
	                 0.01 &&
	             fabs(point_distance(crop.points[0], crop.points[1]) - point_distance(crop.points[2], crop.points[3])) <
	                 0.01;
	for (size_t i = 0; i < 4; ++i)
	{
		const df_pointd p = crop.points[i];
		whole = whole && p.x > -0.01 && p.y > -0.01 && p.x < photo.width + 0.01 && p.y < photo.height + 0.01;
	}
	return whole;
}

// Each corner of a dragged crop was held to the photo on its own: a crop moved past an edge was squashed against it,
// and one at an angle lost its shape. Escape did not take a crop drag back, and one whose capture was lost went on
// following the pointer.
static void should_keep_the_shape_of_a_crop_dragged_past_the_photo(dd_test* t)
{
	uint8_t buf[DF_PATH_CAP];
	edit_photo_fixture f;
	if (!open_edit_photo(t, &f, df_intern(test_file_path(df_cs("Test.jpg"), dd_slice_of(buf, sizeof buf)))))
	{
		return;
	}
	(void)painted_edit_photo(t, &f);
	const df_quadd full = df_edit_view_crop_for_tests();
	const ld_size photo = {(int32_t)lround(full.points[2].x), (int32_t)lround(full.points[2].y)};
	df_rectd b = df_edit_view_crop_bounds_for_tests();
	if (!DD_EXPECT(t, photo.width > 0 && photo.height > 0 && b.width > 100.0 && b.height > 100.0))
	{
		close_edit_photo(t, &f);
		return;
	}

	(void)send_edit_pointer(&f, UI_IN_POINTER_DOWN, b.x + b.width, b.y + b.height);
	(void)send_edit_pointer(&f, UI_IN_POINTER_MOVE, b.x + b.width * 0.6, b.y + b.height * 0.6);
	(void)send_edit_pointer(&f, UI_IN_POINTER_UP, b.x + b.width * 0.6, b.y + b.height * 0.6);
	const df_quadd small = df_edit_view_crop_for_tests();
	(void)DD_EXPECT(t, crop_is_whole(small, photo) && !crops_match(small, full));

	(void)repaint_edit_photo(t, &f);
	b = df_edit_view_crop_bounds_for_tests();
	const df_pointd middle = {b.x + b.width * 0.5, b.y + b.height * 0.5};
	(void)send_edit_pointer(&f, UI_IN_POINTER_DOWN, middle.x, middle.y);
	(void)send_edit_pointer(&f, UI_IN_POINTER_MOVE, middle.x + 5000.0, middle.y + 5000.0);
	const df_quadd moved = df_edit_view_crop_for_tests();
	df_expect_f64_eq(t, point_distance(small.points[0], small.points[1]),
	                 point_distance(moved.points[0], moved.points[1]), "a crop moved past the edge keeps its width",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, point_distance(small.points[1], small.points[2]),
	                 point_distance(moved.points[1], moved.points[2]), "and its height", __FILE__, __LINE__);
	(void)DD_EXPECT(t, point_distance(moved.points[2], full.points[2]) < 0.01);

	const ui_event escape = {.type = UI_EV_KEY,
	                         .id = df_edit_view_canvas_id_for_tests(),
	                         .in.input = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE}};
	(void)DD_EXPECT(t, df_view_edit_ops.fn(&f.fx->state, df_view_edit_ops.view(), &escape, NULL) == UI_DONE);
	(void)DD_EXPECT(t, crops_match(df_edit_view_crop_for_tests(), small));

	(void)repaint_edit_photo(t, &f);
	(void)send_edit_pointer(&f, UI_IN_POINTER_DOWN, middle.x, middle.y);
	(void)send_edit_pointer(&f, UI_IN_POINTER_MOVE, middle.x + 20.0, middle.y + 20.0);
	(void)DD_EXPECT(t, !crops_match(df_edit_view_crop_for_tests(), small));
	(void)send_edit_pointer(&f, UI_IN_CAPTURE_LOST, 0.0, 0.0);
	(void)DD_EXPECT(t, crops_match(df_edit_view_crop_for_tests(), small));
	(void)send_edit_pointer(&f, UI_IN_POINTER_MOVE, middle.x + 40.0, middle.y + 40.0);
	(void)DD_EXPECT(t, crops_match(df_edit_view_crop_for_tests(), small));

	df_edit_view_set_straighten_for_tests(10.0);
	(void)repaint_edit_photo(t, &f);
	b = df_edit_view_crop_bounds_for_tests();
	(void)send_edit_pointer(&f, UI_IN_POINTER_DOWN, b.x + b.width, b.y + b.height);
	(void)send_edit_pointer(&f, UI_IN_POINTER_MOVE, b.x + b.width * 0.7, b.y + b.height * 0.7);
	const df_quadd angled = df_edit_view_crop_for_tests();
	(void)DD_EXPECT(t, fabs(df_quadd_angle(angled)) > 5.0 && crop_is_whole(angled, photo));
	(void)send_edit_pointer(&f, UI_IN_POINTER_MOVE, b.x + b.width + 5000.0, b.y + b.height + 5000.0);
	(void)send_edit_pointer(&f, UI_IN_POINTER_UP, b.x + b.width + 5000.0, b.y + b.height + 5000.0);
	const df_quadd stretched = df_edit_view_crop_for_tests();
	(void)DD_EXPECT(t, crop_is_whole(stretched, photo));
	df_expect_f64_eq(t, df_quadd_angle(angled), df_quadd_angle(stretched), "a crop at an angle keeps it", __FILE__,
	                 __LINE__);
	(void)DD_EXPECT(t, point_distance(stretched.points[0], stretched.points[2]) >
	                       point_distance(angled.points[0], angled.points[2]));
	close_edit_photo(t, &f);
}

// Preview drew the original of a photo turned by its Exif orientation as its pixels are stored, on its side beside an
// upright edit.
static void should_show_the_original_the_way_up_the_edit_is(dd_test* t)
{
	uint8_t buf[DF_PATH_CAP];
	edit_photo_fixture f;
	if (!open_edit_photo(t, &f, df_intern(test_file_path(df_cs("exif-rotated.jpg"), dd_slice_of(buf, sizeof buf)))))
	{
		return;
	}
	(void)painted_edit_photo(t, &f);
	df_edit_view_toggle_preview();
	const draw_cmd_view cmds = repaint_edit_photo(t, &f);
	draw_quad sides[2] = {0};
	size_t count = 0;
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* cmd = &cmds.p[i];
		if (cmd->op == DRAW_OP_IMAGE_GRADED || cmd->op == DRAW_OP_IMAGE_QUAD)
		{
			const draw_quad* q = draw_list_quad(&f.list, cmd);
			if (q != NULL && count < 2)
			{
				sides[count] = *q;
			}
			++count;
		}
	}
	df_expect_size_eq(t, 2, count, "the original and the edit", __FILE__, __LINE__);
	const double across[2] = {(double)(sides[0].b.x - sides[0].a.x), (double)(sides[1].b.x - sides[1].a.x)};
	const double down[2] = {(double)(sides[0].b.y - sides[0].a.y), (double)(sides[1].b.y - sides[1].a.y)};
	(void)DD_EXPECT(t, hypot(across[1], down[1]) > 100.0 && fabs(down[1]) > fabs(across[1]));
	(void)DD_EXPECT(t, fabs(across[0] - across[1]) < 1.0 && fabs(down[0] - down[1]) < 1.0);
	close_edit_photo(t, &f);
}

/* The hash of the words the canvas shows where it has no photo, or 0. */
static uint64_t edit_notice_shown(const draw_list* list, draw_cmd_view cmds)
{
	uint64_t hash = 0;
	for (size_t i = 0; i < cmds.len; ++i)
	{
		if (cmds.p[i].op == DRAW_OP_IMAGE_GRADED || cmds.p[i].op == DRAW_OP_IMAGE_QUAD)
		{
			return 0;
		}
		if (cmds.p[i].op == DRAW_OP_TEXT)
		{
			const draw_text_layout* layout = draw_list_layout(list, &cmds.p[i]);
			hash = layout != NULL ? layout->hash : hash;
		}
	}
	return hash;
}

// Edit was blank while a photo was read, and stayed blank for one it could not read.
static void should_say_why_edit_has_no_photo_to_show(dd_test* t)
{
	const dd_string path = make_edit_photo_copy(t);
	edit_photo_fixture f;
	if (path.len == 0 || !DD_EXPECT(t, df_test_write_file(path, dd_string_bytes(df_cs("not a photo")))) ||
	    !open_edit_photo(t, &f, path))
	{
		return;
	}
	const uint64_t loading = edit_notice_shown(&f.list, repaint_edit_photo(t, &f));
	(void)DD_EXPECT(t, loading != 0);
	const uint64_t failed = edit_notice_shown(&f.list, painted_edit_photo(t, &f));
	(void)DD_EXPECT(t, failed != 0);
	(void)DD_EXPECT(t, failed != loading);
	(void)DD_EXPECT(t, !df_edit_view_can_edit_pixels());
	close_edit_photo(t, &f);
}

// Issue #268 - what a lossless copy of a video can do is read on a worker, and its draft is shown on the player
// as it will be saved: the trim on the scrubber, playback pausing where it ends, silence, the turn. Leaving Edit
// leaves none of it behind.
static void should_preview_a_video_draft_in_edit(dd_test* t)
{
	uint8_t temp_buf[DF_PATH_CAP];
	const dd_string path = df_intern(df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(temp_buf, sizeof temp_buf)));
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	sys_transfer_result tr;
	const dd_status copy_status = sys_copy_file(src, path, NULL, &scratch, &tr, NULL);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, copy_status))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	df_item* listed = df_listing_add(&fx->state.listing, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT(t, listed != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_view_state_select_item(&fx->state, listed->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_view_edit_ops.activate(&fx->state, (ld_size){800, 600});

	df_expect_bool_eq(t, true, !df_edit_view_is_photo() && df_edit_view_av_plan_pending(),
	                  "a video's plan is read on a worker", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_view_edits_av(), "nothing is editable before it arrives", __FILE__, __LINE__);

	(void)df_async_drain(1024);

	const df_av_edit_plan* plan = df_edit_view_av_plan();
	df_expect_bool_eq(t, true, df_edit_view_edits_av() && !df_edit_view_av_plan_pending(),
	                  "an MP4 is copied losslessly", __FILE__, __LINE__);
	if (plan != NULL)
	{
		df_expect_bool_eq(t, true, plan->readable && plan->has_video && plan->has_audio,
		                  "with its picture and its sound", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, plan->can_rotate && plan->exact_start,
		                  "turned by its track, and started where trimmed", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, false, df_edit_view_has_changes(), "nothing to save yet", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fx->state.display->trim_handles, "the scrubber offers its trim handles", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EDIT_STATUS_UNCHANGED), df_view_edit_ops.status(&fx->state),
	                  "and the status bar says Save As still writes a re-muxed copy", __FILE__, __LINE__);

	df_edit_view_trim(2.0, 4.0);
	df_edit_view_remove_sound(true);
	df_edit_view_rotate_clockwise();

	df_expect_bool_eq(t, true, df_edit_view_has_changes(), "the draft is a change to save", __FILE__, __LINE__);
	df_expect_f64_eq(t, 2.0, fx->state.display->trim_start, "the scrubber marks the start", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, fx->state.display->trim_end, "and the end", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, fx->state.playback_end, "where playback pauses", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fx->state.display->mute_preview, "the video plays silently", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, fx->state.display->selected_texture1->preview_quarter_turns, "and turned", __FILE__,
	                 __LINE__);
	df_expect_text_eq(t, df_cs("Start 0:02.0, end 0:04.0, length 0:02.0 \xC2\xB7 Sound removed \xC2\xB7 Rotated right"),
	                  df_view_edit_ops.status(&fx->state), "the status bar lists what a save would change", __FILE__,
	                  __LINE__);

	df_edit_view_trim(1.0, 4.0);
	const dd_string status_after = df_view_edit_ops.status(&fx->state);
	df_expect_bool_eq(t, true, txt_str_starts(status_after, df_cs("Start 0:01.0, end ")),
	                  "a handle moved on the scrubber shows there at once", __FILE__, __LINE__);

	const df_av_edits edits = df_edit_view_av_draft();
	df_expect_bool_eq(t, true, edits.start == 1.0 && edits.end > 4.0 && edits.end < 4.01,
	                  "the copy keeps the frame shown where the trim ends", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, edits.remove_audio && edits.quarter_turns == 1, "and has no sound, turned once",
	                  __FILE__, __LINE__);

	df_edit_view_rotate_anticlockwise();
	df_expect_i32_eq(t, 0, df_edit_view_av_draft().quarter_turns, "turning back leaves it as it was", __FILE__,
	                 __LINE__);

	df_view_edit_ops.deactivate(&fx->state);
	df_expect_f64_eq(t, 0.0, fx->state.display->trim_end, "leaving Edit clears the scrubber", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fx->state.display->trim_handles, "takes its handles away", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, fx->state.playback_end, "lets playback run on", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fx->state.display->mute_preview, "brings the sound back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_edit_ops.status(&fx->state).len == 0, "clears the status bar", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_edit_view_has_changes(), "and leaves nothing to save", __FILE__, __LINE__);

	df_edit_view_reset();
	df_test_fixture_destroy(fx);
}

// Issue #268 - Edit trims with a handle at each end of the scrubber. A handle moves as far as the pointer does from
// where it was pressed, never nearer the other than a tenth of a second, and back at its own end of the track trims
// nothing there; Escape puts the trim back as it was pressed. Outside Edit the scrubber only seeks.
static void should_drag_edit_trim_handles_along_the_scrubber(dd_test* t)
{
	const ld_rectf bounds = {0.0f, 0.0f, 1000.0f, 32.0f};
	const ld_rectf track = df_scrubber_track_bounds(bounds, 48.0f);
	double start = 0.0;
	double end = 0.0;

	const float x_start = df_scrubber_x_of_time(track, 0.0, 0.0, 10.0);
	const float x_end = df_scrubber_x_of_time(track, 10.0, 0.0, 10.0);
	df_expect_bool_eq(t, true, x_end > x_start, "track maps start before end", __FILE__, __LINE__);

	const double moved_start = df_scrubber_time_moved(0.0, track.width / 4.0f, track.width, 0.0, 10.0);
	df_expect_near(t, 2.5, moved_start, 0.02, "a handle reached along the track follows the pointer", __FILE__,
	               __LINE__);

	const double moved_end = df_scrubber_time_moved(10.0, -track.width / 2.0f, track.width, 0.0, 10.0);
	df_expect_near(t, 5.0, moved_end, 0.02, "the end follows it", __FILE__, __LINE__);

	df_scrubber_kept_range(4.9, 5.0, 0.0, 10.0, &start, &end);
	df_expect_near(t, 4.9, start, 0.02, "the handles never cross", __FILE__, __LINE__);
	df_expect_near(t, 5.0, end, 0.02, "kept range ends at trim_end", __FILE__, __LINE__);

	const double back_to_end = df_scrubber_time_moved(5.0, track.width, track.width, 0.0, 10.0);
	df_expect_near(t, 10.0, back_to_end, 0.02, "an end taken back to the end of the track keeps the rest", __FILE__,
	               __LINE__);

	const double back_to_start = df_scrubber_time_moved(4.9, -track.width, track.width, 0.0, 10.0);
	df_expect_near(t, 0.0, back_to_start, 0.02, "as a start taken back to its beginning keeps all before it", __FILE__,
	               __LINE__);
}

// Issue #268 - a held trim handle shows the frame it is on, and letting go puts the picture back where the playhead
// was: setting a trim is a look at another frame, not a move of the playhead. Playback the press stopped carries on;
// Escape goes back the same way, and a video paused before stays paused.
static void should_return_to_the_playhead_when_a_trim_handle_is_let_go(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* session = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, session != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true,
	                       df_av_session_open(session, path, df_files_file_type_from_name(path), 0.0, true, -1, -1,
	                                          false, false, false, false, NULL, NULL, NULL),
	                       "the video opens playing", __FILE__, __LINE__))
	{
		df_av_session_release(session);
		return;
	}
	df_view_state* state = dd_alloc(t->alloc, sizeof *state);
	if (!DD_EXPECT(t, state != NULL))
	{
		df_av_session_close(session, false);
		df_av_session_release(session);
		return;
	}
	df_av_session_mark_audio_output_unavailable(session, df_av_now());

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	df_av_player* player = df_make_test_player();
	df_view_state_init(state, NULL, player);
	df_display_state_update_av_session(display, state, session);
	display->trim_handles = true;

	const double playhead = 1.5;
	df_av_session_seek(session, playhead, false, false);
	df_av_session_mark_presented(session, df_av_now());
	df_expect_f64_eq(t, playhead, df_display_state_playback_position(display, df_av_now()),
	                 "the playhead is part way in", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, display->trim_handles, "a handle is taken", __FILE__, __LINE__);
	df_av_player_pause(player, session);
	df_av_player_run_queued_commands(player);
	df_expect_bool_eq(t, false, df_av_session_is_playing(session), "taking hold of a handle stops playback", __FILE__,
	                  __LINE__);

	display->trim_start = 2.5;
	df_av_session_seek(session, display->trim_start, true, false);
	df_av_player_run_queued_commands(player);
	df_expect_bool_eq(t, true, display->trim_start > playhead, "the handle is taken past the playhead", __FILE__,
	                  __LINE__);
	df_expect_f64_eq(t, display->trim_start, df_av_session_pos(session, df_av_now()),
	                 "and the picture shows the frame it is on", __FILE__, __LINE__);

	df_av_session_seek(session, playhead, false, false);
	df_av_player_play(player, session);
	df_av_player_run_queued_commands(player);
	df_expect_f64_eq(t, playhead, df_av_session_pos(session, df_av_now()),
	                 "letting go puts the picture back where the playhead was", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_session_is_playing(session), "and playback carries on", __FILE__, __LINE__);

	df_av_player_pause(player, session);
	df_av_player_run_queued_commands(player);
	display->trim_end = 2.8;
	df_av_session_seek(session, display->trim_end, true, false);
	df_av_player_run_queued_commands(player);
	df_expect_f64_eq(t, display->trim_end, df_av_session_pos(session, df_av_now()),
	                 "the end handle shows its frame too", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, display->trim_handles, "Escape lets go of it", __FILE__, __LINE__);
	display->trim_end = 0.0;
	df_av_session_seek(session, playhead, false, false);
	df_av_player_run_queued_commands(player);
	df_expect_f64_eq(t, 0.0, display->trim_end, "putting the trim back", __FILE__, __LINE__);
	df_expect_f64_eq(t, playhead, df_av_session_pos(session, df_av_now()),
	                 "and the picture back where the playhead was", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_session_is_playing(session), "a video paused before stays paused", __FILE__,
	                  __LINE__);

	df_av_session_close(session, false);
	df_view_state_free(state);
	dd_free(t->alloc, state, sizeof *state);
	df_av_player_destroy(player);
	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_av_session_release(session);
}

// Issue #274 - scrubbing two compared videos must decode against the fixed compare pane viewport
// (accounting for 90/270-degree display rotation) instead of feeding the previous display_bounds()
// back into extract_seek_frame, and must sync both videos to the same initial timestamp on open.
static void should_keep_video_compare_preview_size_stable_and_sync_at_start(dd_test* t)
{
	const ld_size upright = df_display_state_compare_preview_max_dim((ld_size){400, 711}, DD_ORIENTATION_TOP_LEFT,
	                                                                 true);
	df_expect_bool_eq(t, true, upright.width == 400 && upright.height == 711,
	                  "upright compare pane keeps viewport dimensions", __FILE__, __LINE__);

	const ld_size rot90 = df_display_state_compare_preview_max_dim((ld_size){400, 711}, DD_ORIENTATION_RIGHT_TOP, true);
	df_expect_bool_eq(t, true, rot90.width == 711 && rot90.height == 400,
	                  "90-degree rotated video swaps compare max_dim into coded orientation", __FILE__, __LINE__);

	const ld_size rot270 = df_display_state_compare_preview_max_dim((ld_size){400, 711}, DD_ORIENTATION_LEFT_BOTTOM,
	                                                                true);
	df_expect_bool_eq(t, true, rot270.width == 711 && rot270.height == 400,
	                  "270-degree rotated video swaps compare max_dim into coded orientation", __FILE__, __LINE__);

	const ld_size unswapped = df_display_state_compare_preview_max_dim((ld_size){400, 711}, DD_ORIENTATION_RIGHT_TOP,
	                                                                   false);
	df_expect_bool_eq(t, true, unswapped.width == 400 && unswapped.height == 711,
	                  "disabling show_rotated leaves compare max_dim unswapped", __FILE__, __LINE__);

	const ld_size fallback = df_display_state_compare_preview_max_dim((ld_size){0, 0}, DD_ORIENTATION_TOP_LEFT, true);
	df_expect_bool_eq(t, true, fallback.width == 256 && fallback.height == 256,
	                  "empty pane falls back to video_preview_size", __FILE__, __LINE__);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t p1_buf[DF_PATH_CAP];
	uint8_t p2_buf[DF_PATH_CAP];
	const dd_string path1 = df_intern(test_file_path(df_cs("test-video.mp4"), dd_slice_of(p1_buf, sizeof p1_buf)));
	const dd_string path2 = df_intern(test_file_path(df_cs("test-video.mp4"), dd_slice_of(p2_buf, sizeof p2_buf)));

	df_item item1;
	df_item item2;
	memset(&item1, 0, sizeof item1);
	memset(&item2, 0, sizeof item2);
	df_index_folder* f1 = make_single_file_folder(path1, 0, &item1);
	df_index_folder* f2 = make_single_file_folder(path2, 0, &item2);
	(void)df_listing_add(&fx->state.listing, &item1);
	(void)df_listing_add(&fx->state.listing, &item2);

	df_display_state* display = fx->state.display;
	display->is_two = true;
	display->is_compare_video = true;
	display->item1_key = item1.key;
	display->item2_key = item2.key;
	display->selected_texture1 = df_texture_state_create(&item1);
	display->selected_texture2 = df_texture_state_create(&item2);
	df_texture_state_set_display_dimensions(display->selected_texture1, (ld_size){120, 90});
	df_texture_state_set_display_dimensions(display->selected_texture2, (ld_size){120, 90});

	df_display_state_layout_compare_panes(display, &fx->state, (ld_rect){0, 0, 1000, 600});
	df_expect_bool_eq(t, true, display->compare_video_synced, "initial layout triggers synced compare preview load",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_MEDIA_PREVIEW),
	                  "exactly one initial synced preview load is queued", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  display->compare_pane_extents[0].width >= 490 && display->compare_pane_extents[0].height >= 500,
	                  "pane extent tracks the full compare viewport, not the small 120x90 texture", __FILE__, __LINE__);

	const ld_size first_pane = display->compare_pane_extents[0];
	df_display_state_layout_compare_panes(display, &fx->state, (ld_rect){0, 0, 1000, 600});
	df_expect_bool_eq(t, true,
	                  display->compare_pane_extents[0].width == first_pane.width &&
	                      display->compare_pane_extents[0].height == first_pane.height,
	                  "pane extent stays constant across layouts", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_MEDIA_PREVIEW),
	                  "subsequent layout does not re-queue initial sync", __FILE__, __LINE__);

	df_index_folder_release(f2);
	df_index_folder_release(f1);
	df_test_fixture_destroy(fx);
}

// I and O used to mark zero and half the duration regardless of the frame shown.
static void should_trim_at_the_edit_playhead(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const df_av_edit_plan plan = {.can_edit = true, .has_video = true, .duration = 10.0};
	df_edit_view_set_av_plan_for_tests(&plan);
	df_display_state* display = fx->state.display;
	display->player_media_info.start = 12.0;
	display->has_position_override = true;
	display->position_override = 14.25;
	DD_EXPECT(t, df_view_edit_ops.key_down(&fx->state, 'I', 0));
	display->position_override = 19.5;
	DD_EXPECT(t, df_view_edit_ops.key_down(&fx->state, 'O', 0));
	df_expect_f64_eq(t, 2.25, df_edit_view_av_draft().start, "I marks elapsed time", __FILE__, __LINE__);
	df_expect_f64_eq(t, 7.501, df_edit_view_av_draft().end, "O includes the marked frame", __FILE__, __LINE__);

	// The Edit canvas must show the paused frame, not a blank canvas or the item's thumbnail.
	df_texture_state texture = {.display_dimensions = {640, 360}, .vid_tex = {.generation = 7}};
	display->selected_texture1 = &texture;
	ui_view* view = df_view_edit_ops.view();
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	bool frame = false, source = false, kept = false, playhead = false;
	display->position_override = 17.0;
	for (uint32_t i = 0; i < view->count; ++i)
	{
		const ui_def* row = &view->def[i];
		if (row->kind != UI_CANVAS || row->id == df_edit_view_canvas_id_for_tests())
		{
			continue;
		}
		ui_canvas_state* canvas = ui_state(view, row->id);
		const int32_t height = row->height > 0 ? (int32_t)row->height : 400;
		canvas->control.bounds = (ld_rectf){10, 20, 432, (float)height};
		draw_list list = {0};
		draw_recorder rec = draw_list_begin(&list, &arena);
		ui_event event = {.type = UI_EV_PAINT, .id = row->id};
		event.in.paint = (ui_paint_event){.rec = &rec, .pixels = {10, 20, 442, 20 + height}, .scale = 1.0f};
		(void)df_view_edit_ops.fn(&fx->state, view, &event, NULL);
		(void)draw_list_end(&rec);
		const draw_cmd_view cmds = draw_list_commands(&list);
		for (size_t j = 0; j < cmds.len; ++j)
		{
			const draw_cmd* cmd = &cmds.p[j];
			if (cmd->op == DRAW_OP_IMAGE_QUAD && cmd->p.quad.texture.generation == 7)
			{
				const ld_rect bounds = quad_bounding_rect(draw_list_quad(&list, cmd));
				frame = bounds.left == 10 && bounds.right == 442 && bounds.bottom - bounds.top == 243;
			}
			if (row->height > 0 && cmd->op == DRAW_OP_FILL_RECT)
			{
				const ld_rect r = cmd->p.rect.rect;
				source |= r.left == 26 && r.right == 426;
				kept |= r.left == 116 && r.right == 326;
				playhead |= r.left < 226 && r.right > 226 && r.right - r.left <= 4;
			}
		}
		if (row->height > 0)
		{
			event.type = UI_EV_POINTER;
			event.in.input = (ui_input){.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {100, 20}};
			(void)df_view_edit_ops.fn(&fx->state, view, &event, NULL);
			event.in.input.kind = UI_IN_POINTER_MOVE;
			event.in.input.at.x += 40;
			(void)df_view_edit_ops.fn(&fx->state, view, &event, NULL);
			df_expect_f64_eq(t, 3.25, df_edit_view_av_draft().start, "drag preserves the grab offset", __FILE__,
			                 __LINE__);
			DD_EXPECT(t, df_view_edit_ops.escape(&fx->state));
			df_expect_f64_eq(t, 2.25, df_edit_view_av_draft().start, "Escape restores the clip", __FILE__, __LINE__);
		}
	}
	DD_EXPECT(t, frame);
	DD_EXPECT(t, source && kept && playhead);
	dd_arena_free(&arena);
	display->selected_texture1 = NULL;
	display->has_position_override = false;
	DD_EXPECT(t, df_view_edit_ops.key_down(&fx->state, 'I', 0));
	df_expect_f64_eq(t, 2.25, df_edit_view_av_draft().start, "no player preserves the trim", __FILE__, __LINE__);
	df_edit_view_reset();
	df_test_fixture_destroy(fx);
}

// Issue #268 - Video Edit should undo trim, mute, and rotate with Ctrl+Z, coalesce a dragged trim handle
// into a single undo step, and ignore Escape-cancelled drags.
static void should_undo_video_edit_changes_with_ctrl_z_and_coalesce_trim_drags(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_av_edit_plan plan;
	memset(&plan, 0, sizeof plan);
	plan.can_edit = true;
	plan.has_video = true;
	plan.has_audio = true;
	plan.can_rotate = true;
	plan.duration = 10.0;
	df_edit_view_set_av_plan_for_tests(&plan);

	df_expect_bool_eq(t, false, df_edit_view_can_undo_av(), "fresh video edit has nothing to undo", __FILE__, __LINE__);

	// Coalesce a multi-move trim drag into one undo step.
	df_edit_view_trim_drag(true);
	df_edit_view_trim(1.0, 0.0);
	df_edit_view_trim(2.0, 0.0);
	df_edit_view_trim(3.0, 8.0);
	df_edit_view_trim_drag(false);
	df_expect_f64_eq(t, 3.0, df_edit_view_av_draft().start, "trim start reflects dragged value", __FILE__, __LINE__);
	df_expect_f64_eq(t, 8.001, df_edit_view_av_draft().end, "trim end reflects dragged value", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_edit_view_can_undo_av(), "committed drag pushes one undo step", __FILE__, __LINE__);

	// A drag cancelled back to its starting trim pushes nothing.
	df_edit_view_trim_drag(true);
	df_edit_view_trim(4.5, 8.0);
	df_edit_view_trim(3.0, 8.0);
	df_edit_view_trim_drag(false);

	// Rotate and remove sound each add one undo step.
	df_edit_view_rotate_clockwise();
	df_expect_i32_eq(t, 1, df_edit_view_av_draft().quarter_turns, "rotate clockwise applied", __FILE__, __LINE__);

	df_edit_view_remove_sound(true);
	df_expect_bool_eq(t, true, df_edit_view_av_draft().remove_audio, "remove sound applied", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_edit_view_undo_av(), "first Ctrl+Z handled", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_view_av_draft().remove_audio, "first Ctrl+Z undoes remove sound", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, df_edit_view_av_draft().quarter_turns, "rotation still intact", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_edit_view_undo_av(), "second Ctrl+Z handled", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_edit_view_av_draft().quarter_turns, "second Ctrl+Z undoes rotation", __FILE__, __LINE__);
	df_expect_f64_eq(t, 3.0, df_edit_view_av_draft().start, "dragged trim still intact", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_edit_view_undo_av(), "third Ctrl+Z handled", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_edit_view_av_draft().start, "third Ctrl+Z undoes whole dragged trim at once", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 0.0, df_edit_view_av_draft().end, "trim end restored", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_edit_view_can_undo_av(), "undo stack is now empty", __FILE__, __LINE__);

	df_edit_view_reset();
	df_test_fixture_destroy(fx);
}

// docs/product.md#keyboard: the wheel turned over the scrubber jumps a step of Playback's for each notch - away from the
// user on, towards back - a touchpad's part of a notch carried until it makes one, playing or paused as it was. Beside
// the scrubber the wheel is not its, and where nothing can seek it jumps nothing.
static void should_jump_through_what_plays_with_the_wheel_over_the_scrubber(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* session = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, session != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true,
	                       df_av_session_open(session, path, df_files_file_type_from_name(path), 0.0, false, -1, -1,
	                                          false, false, false, false, NULL, NULL, NULL),
	                       "the video opens paused", __FILE__, __LINE__))
	{
		df_av_session_release(session);
		return;
	}
	df_view_state* state = dd_alloc(t->alloc, sizeof *state);
	if (!DD_EXPECT(t, state != NULL))
	{
		df_av_session_close(session, false);
		df_av_session_release(session);
		return;
	}
	df_av_session_mark_audio_output_unavailable(session, df_av_now());

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	df_av_player* player = df_make_test_player();
	df_view_state_init(state, NULL, player);
	df_display_state_update_av_session(display, state, session);
	display->is_one = true;

	const int32_t saved_step = df_setting()->seek_step;
	df_setting()->seek_step = 1;

	const ld_rect bounds = {0, 0, 1000, 32};
	const ld_point over = {500, 16};
	int32_t wheel_pending = 0;

	df_av_session_seek(session, 1.5, false, false);
	df_expect_bool_eq(t, true, df_scrubber_wheel(bounds, over, 60, &wheel_pending, display, player),
	                  "a notch turned away over the scrubber is its own", __FILE__, __LINE__);
	df_av_player_run_queued_commands(player);
	df_expect_near(t, 2.5, df_av_session_pos(session, df_av_now()), 0.01, "and jumps a step on", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_scrubber_wheel(bounds, over, -30, &wheel_pending, display, player) &&
	                      df_scrubber_wheel(bounds, over, -30, &wheel_pending, display, player),
	                  "as are a touchpad's halves of one turned back", __FILE__, __LINE__);
	df_av_player_run_queued_commands(player);
	df_expect_near(t, 1.5, df_av_session_pos(session, df_av_now()), 0.01, "which together jump a step back", __FILE__,
	               __LINE__);
	df_expect_bool_eq(t, false, df_av_session_is_playing(session), "a paused video stays paused", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_scrubber_wheel(bounds, (ld_point){bounds.right + 10, over.y}, 60, &wheel_pending, display,
	                                    player),
	                  "beside the scrubber it is not its", __FILE__, __LINE__);

	df_common_display_state still_common;
	df_common_display_state_init(&still_common);
	df_display_state* still = df_display_state_create(&still_common);
	still->is_one = true;
	still->player_media_info.has_video = true;
	still->player_media_info.end = 10.0;
	int32_t still_pending = 0;
	df_expect_bool_eq(t, false, df_display_state_can_seek_steps(still), "with no session open nothing can seek",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_scrubber_wheel(bounds, over, 60, &still_pending, still, player),
	                  "and the wheel over its scrubber is its own, jumping nothing", __FILE__, __LINE__);

	df_setting()->seek_step = saved_step;
	df_display_state_release(still);
	df_common_display_state_free(&still_common);
	df_av_session_close(session, false);
	df_view_state_free(state);
	dd_free(t->alloc, state, sizeof *state);
	df_av_player_destroy(player);
	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_av_session_release(session);
}

static void should_pan_items_touch_on_magnified_media_like_fullscreen(dd_test* t)
{
	df_common_display_state expected_common;
	df_common_display_state_init(&expected_common);
	df_display_state* expected = df_display_state_create(&expected_common);
	expected->is_one = true;
	expected->can_zoom = true;
	df_display_state_zoom_layout(expected, (ld_sizef){1000.0f, 800.0f}, (ld_sizef){500.0f, 400.0f},
	                             (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
	df_display_state_set_zoom(expected, true);
	const df_zoom_view_state start_zoom = *df_display_state_current_zoom_state(expected);
	df_display_state_pan_zoom(expected, (ld_pointf){80.0f, 40.0f}, &start_zoom);

	df_common_display_state items_common;
	df_common_display_state_init(&items_common);
	df_display_state* items_disp = df_display_state_create(&items_common);
	items_disp->is_one = true;
	items_disp->can_zoom = true;
	df_display_state_zoom_layout(items_disp, (ld_sizef){1000.0f, 800.0f}, (ld_sizef){500.0f, 400.0f},
	                             (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
	df_display_state_set_zoom(items_disp, true);
	df_display_state_pan_zoom(items_disp, (ld_pointf){80.0f, 40.0f}, &start_zoom);

	expect_zoom_near(t, df_display_state_current_zoom_state(expected)->center.x,
	                 df_display_state_current_zoom_state(items_disp)->center.x,
	                 "items touch pan uses the shared zoom center x", __FILE__, __LINE__);
	expect_zoom_near(t, df_display_state_current_zoom_state(expected)->center.y,
	                 df_display_state_current_zoom_state(items_disp)->center.y,
	                 "items touch pan uses the shared zoom center y", __FILE__, __LINE__);

	df_common_display_state fitted_common;
	df_common_display_state_init(&fitted_common);
	df_display_state* fitted = df_display_state_create(&fitted_common);
	fitted->is_one = true;
	fitted->can_zoom = true;
	df_display_state_zoom_layout(fitted, (ld_sizef){1000.0f, 800.0f}, (ld_sizef){500.0f, 400.0f},
	                             (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
	const df_pointd fitted_center = df_display_state_current_zoom_state(fitted)->center;
	expect_zoom_near(t, fitted_center.x, df_display_state_current_zoom_state(fitted)->center.x,
	                 "fitted media ignores touch pan x", __FILE__, __LINE__);
	expect_zoom_near(t, fitted_center.y, df_display_state_current_zoom_state(fitted)->center.y,
	                 "fitted media ignores touch pan y", __FILE__, __LINE__);

	df_display_state_release(fitted);
	df_common_display_state_free(&fitted_common);
	df_display_state_release(items_disp);
	df_common_display_state_free(&items_common);
	df_display_state_release(expected);
	df_common_display_state_free(&expected_common);
}

static void should_refresh_tooltip_when_staged_thumbnail_lands(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string path = df_intern(df_cs("c:\\tooltip.jpg"));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	const df_encoded_image* thumb = make_valid_test_image();
	df_item_set_thumbnail(&item, thumb, NULL, 0);
	df_encoded_image_release(thumb);
	df_item* lent[] = {&item};
	df_items_set_live_for_test(lent, 1);

	df_item_stage_thumbnail_surface(&item, true);
	df_item_stage_thumbnail_surface(&item, true);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE), "tooltip staging queues one decode", __FILE__,
	                  __LINE__);

	(void)df_frame_take_invalid_view();
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE), "decode runs", __FILE__, __LINE__);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0, "staging produced a surface",
	                  __FILE__, __LINE__);
	const uint32_t inv = df_frame_take_invalid_view();
	df_expect_bool_eq(t, true, (inv & DF_VIEW_INVALID_TOOLTIP) != 0, "tooltip is rebuilt when the surface lands",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (inv & DF_VIEW_INVALID_VIEW_REDRAW) != 0, "view redraw accompanies tooltip refresh",
	                  __FILE__, __LINE__);

	df_items_set_live_for_test(NULL, 0);
	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(folder);
	df_async_set_mode(prev_mode);
}

/* A staged surface lands on the item's live copies by key. The copy that asked for it may have been moved or freed
   since, as a listing's storage is when it grows, and is never written through. */
static void should_land_a_staged_surface_by_key_alone(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string path = df_intern(df_cs("c:\\moved.jpg"));
	df_item* stale = (df_item*)dd_alloc(df_alloc(), sizeof *stale);
	if (!DD_EXPECT(t, stale != NULL))
	{
		df_async_set_mode(prev_mode);
		return;
	}
	memset(stale, 0, sizeof *stale);
	df_index_folder* folder = make_single_file_folder(path, 0, stale);
	const df_encoded_image* thumb = make_valid_test_image();
	df_item_set_thumbnail(stale, thumb, NULL, 0);
	df_encoded_image_release(thumb);

	df_item_stage_thumbnail_surface(stale, false);
	const uint32_t stale_state = stale->thumbnail_state;
	df_item live = *stale;
	df_item* lent[] = {&live};
	df_items_set_live_for_test(lent, 1);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE), "decode runs", __FILE__, __LINE__);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, true, (live.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "the surface lands on the live copy", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (live.thumbnail_state & DF_THUMBNAIL_STAGING_SURFACE) != 0,
	                  "the live copy is no longer staging", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, stale->thumbnail_state == stale_state, "the copy that asked is not written through",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_thumbnail_surface(&live) != NULL, "the surface is cached by key", __FILE__,
	                  __LINE__);

	df_items_set_live_for_test(NULL, 0);
	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(folder);
	dd_free(df_alloc(), stale, sizeof *stale);
	df_async_set_mode(prev_mode);
}

static void should_not_refresh_tooltip_for_fresh_request_when_only_cover_art_is_cached(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string path = df_intern(df_cs("c:\\cover-only.jpg"));
	df_item item;
	memset(&item, 0, sizeof item);
	df_index_folder* folder = make_single_file_folder(path, 0, &item);
	const df_encoded_image* corrupt = make_corrupt_test_image();
	const df_encoded_image* cover = make_valid_test_image();
	df_item_set_thumbnail(&item, corrupt, cover, 0);
	df_encoded_image_release(cover);
	df_encoded_image_release(corrupt);
	df_item* lent[] = {&item};
	df_items_set_live_for_test(lent, 1);

	df_item_stage_thumbnail_surface(&item, false);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE), "cover-art decode runs", __FILE__,
	                  __LINE__);
	(void)df_async_drain(1024);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "cover art can cache even when the thumbnail failed", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_thumbnail_surface(&item) != NULL, "thumbnail surface is still absent", __FILE__,
	                  __LINE__);

	(void)df_frame_take_invalid_view();
	df_item_stage_thumbnail_surface(&item, true);
	const uint32_t inv = df_frame_take_invalid_view();

	df_expect_bool_eq(t, false, (inv & DF_VIEW_INVALID_TOOLTIP) != 0,
	                  "a fresh tooltip request must not endlessly rebuild against cover-art-only cache", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, (inv & DF_VIEW_INVALID_VIEW_REDRAW) != 0,
	                  "a fresh tooltip request against cover-art-only cache needs no redraw", __FILE__, __LINE__);

	df_items_set_live_for_test(NULL, 0);
	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(folder);
	df_async_set_mode(prev_mode);
}

static void should_retry_scroll_tooltip_after_failed_stage(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_item failed;
	df_item next;
	memset(&failed, 0, sizeof failed);
	memset(&next, 0, sizeof next);
	df_index_folder* f1 = make_single_file_folder(df_intern(df_cs("c:\\failed.jpg")), 0, &failed);
	df_index_folder* f2 = make_single_file_folder(df_intern(df_cs("c:\\next.jpg")), 0, &next);

	const df_encoded_image* corrupt = make_corrupt_test_image();
	const df_encoded_image* valid = make_valid_test_image();
	df_item_set_thumbnail(&failed, corrupt, NULL, 0);
	df_item_set_thumbnail(&next, valid, NULL, 0);
	df_encoded_image_release(valid);
	df_encoded_image_release(corrupt);

	df_item_stage_thumbnail_surface(&failed, true);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE), "failed decode runs", __FILE__, __LINE__);
	(void)df_async_drain(1024);

	df_item_stage_thumbnail_surface(&next, true);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE),
	                  "a failed previous stage does not block the new hover item", __FILE__, __LINE__);
	(void)df_async_drain(1024);

	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(f2);
	df_index_folder_release(f1);
	df_test_fixture_destroy(fx);
}

static void should_stage_one_scroll_tooltip_thumbnail(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	const df_encoded_image* thumbnail = make_valid_test_image();
	df_index_folder* folders[32];
	for (size_t i = 0; i < 32; ++i)
	{
		char path_buf[64];
		(void)snprintf(path_buf, sizeof path_buf, "c:\\scroll%zu.jpg", i);
		df_item item;
		memset(&item, 0, sizeof item);
		folders[i] = make_single_file_folder(df_intern(df_cs(path_buf)), 0, &item);
		df_item_set_thumbnail(&item, thumbnail, NULL, 0);
		(void)df_listing_add(&fx->state.listing, &item);
	}
	df_encoded_image_release(thumbnail);

	df_item_group group;
	memset(&group, 0, sizeof group);
	group.first = 0;
	group.count = 32;
	group.display = DF_ITEM_GROUP_DISPLAY_ICONS;

	df_item_group_scroll_tooltip(&group, &fx->state.listing, NULL);
	df_item_group_scroll_tooltip(&group, &fx->state.listing, NULL);

	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE),
	                  "one hover queues at most one fallback thumbnail stage", __FILE__, __LINE__);
	(void)df_async_drain(1024);

	df_item_clear_thumb_cache_for_tests();
	for (size_t i = 0; i < 32; ++i)
	{
		df_index_folder_release(folders[i]);
	}
	df_test_fixture_destroy(fx);
}

/* ---- The tiles' window --------------------------------------------------------------------------------------- */

enum
{
	WINDOW_ITEMS = 40
};

/* WINDOW_ITEMS files listed in Items, each with a thumbnail and nothing for the index to read, so that what is staged
   for them is what the tiles' window stages. */
static bool make_window_listing(df_test_fixture* fx, df_index_folder** folders)
{
	const df_encoded_image* thumbnail = make_valid_test_image();
	bool ok = thumbnail != NULL;
	for (size_t i = 0; i < WINDOW_ITEMS; ++i)
	{
		char path_buf[64];
		(void)snprintf(path_buf, sizeof path_buf, "c:\\window%zu.jpg", i);
		df_item item;
		memset(&item, 0, sizeof item);
		folders[i] = make_single_file_folder(df_intern(df_cs(path_buf)), 0, &item);
		if (folders[i] == NULL || thumbnail == NULL)
		{
			ok = false;
			continue;
		}
		df_item_set_thumbnail(&item, thumbnail, NULL, item.modified);
		df_item_set_thumbnail_state(&item, DF_THUMBNAIL_DB_QUERY_PENDING, false);
		ok = df_listing_add(&fx->state.listing, &item) != NULL && ok;
	}
	if (thumbnail != NULL)
	{
		df_encoded_image_release(thumbnail);
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_view_items_ops.items_changed(&fx->state, true);
	return ok;
}

static void free_window_listing(df_index_folder** folders)
{
	df_item_clear_thumb_cache_for_tests();
	for (size_t i = 0; i < WINDOW_ITEMS; ++i)
	{
		if (folders[i] != NULL)
		{
			df_index_folder_release(folders[i]);
		}
	}
}

/* Tells the items view that its tiles show positions [first, first + count) of the listing. */
static void send_window_range(df_view_state* s, uint32_t first, uint32_t count)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_RANGE;
	e.id = df_view_items_tiles_id_for_tests();
	e.in.range.first = first;
	e.in.range.count = count;
	e.in.range.total = WINDOW_ITEMS;
	(void)df_view_items_ops.fn(s, df_view_items_ops.view(), &e, NULL);
}

static size_t count_window_visible(const df_view_state* s, size_t lo, size_t hi)
{
	size_t n = 0;
	for (size_t pos = lo; pos < hi; ++pos)
	{
		const df_item* item = df_listing_at_order(&s->listing, pos);
		n += item != NULL && (item->flags & DF_ITEM_VISIBLE) != 0 ? 1u : 0u;
	}
	return n;
}

static size_t count_window_staging(const df_view_state* s, size_t lo, size_t hi)
{
	size_t n = 0;
	for (size_t pos = lo; pos < hi; ++pos)
	{
		n += df_item_tile_surface(df_listing_at_order(&s->listing, pos)).staging ? 1u : 0u;
	}
	return n;
}

static bool window_item_has_surface(const df_view_state* s, size_t pos)
{
	const df_item* item = df_listing_at_order(&s->listing, pos);
	return item != NULL && df_item_thumbnail_surface(item) != NULL;
}

static void adopt_window_surfaces(dd_test* t, const df_view_state* s, size_t lo, size_t hi)
{
	for (size_t pos = lo; pos < hi; ++pos)
	{
		df_image* surface = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
		df_expect_bool_eq(t, true, df_item_adopt_thumbnail_surface(df_listing_at_order(&s->listing, pos), surface),
		                  "the item takes a surface", __FILE__, __LINE__);
		df_image_release(surface);
	}
}

/* A time at which the items view's tick is due: past the real clock its timers pass, and past any it was given. */
static double window_test_clock(void)
{
	static double last = 0.0;
	const double now = (double)df_now_ms() / 1000.0;
	last = (now > last ? now : last) + 2.0;
	return last;
}

// A window that moved left its old marks behind: every item once scrolled past stayed VISIBLE, pinned in the
// thumbnail store, and was staged and kept as if it still showed.
static void should_mark_only_the_tiles_window_visible(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_index_folder* folders[WINDOW_ITEMS];
	memset(folders, 0, sizeof folders);
	df_view_state* s = &fx->state;
	if (DD_EXPECT(t, make_window_listing(fx, folders)))
	{
		send_window_range(s, 10, 10);
		df_expect_size_eq(t, 20, count_window_visible(s, 0, WINDOW_ITEMS),
		                  "the page and half a page either side of it are marked", __FILE__, __LINE__);
		df_expect_size_eq(t, 20, count_window_visible(s, 5, 25), "they are positions 5 to 24", __FILE__, __LINE__);

		send_window_range(s, 30, 10);
		df_expect_size_eq(t, 15, count_window_visible(s, 0, WINDOW_ITEMS),
		                  "the last page is marked with the half page before it", __FILE__, __LINE__);
		df_expect_size_eq(t, 0, count_window_visible(s, 0, 25), "and the marks of the window it left are gone",
		                  __FILE__, __LINE__);
	}
	(void)df_async_drain(1024);
	free_window_listing(folders);
	df_test_fixture_destroy(fx);
}

// The tiles' window staged none of its surfaces, so tiles scrolled in blank and decoded one paint at a time; staging
// the whole listing instead decodes what never shows.
static void should_stage_surfaces_only_for_the_window(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_index_folder* folders[WINDOW_ITEMS];
	memset(folders, 0, sizeof folders);
	df_view_state* s = &fx->state;
	if (DD_EXPECT(t, make_window_listing(fx, folders)))
	{
		send_window_range(s, 10, 10);
		df_expect_size_eq(t, 20, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE),
		                  "a decode is queued for each of the window", __FILE__, __LINE__);
		df_expect_size_eq(t, 20, count_window_staging(s, 5, 25), "every item in the window is staging", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, 0, count_window_staging(s, 0, 5) + count_window_staging(s, 25, WINDOW_ITEMS),
		                  "and none outside it", __FILE__, __LINE__);
	}
	(void)df_async_drain(1024);
	free_window_listing(folders);
	df_test_fixture_destroy(fx);
}

// A decode the queue refused was never asked for again: its tile stayed blank until it scrolled out and back.
static void should_retry_refused_window_stages(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_index_folder* folders[WINDOW_ITEMS];
	memset(folders, 0, sizeof folders);
	df_view_state* s = &fx->state;
	if (DD_EXPECT(t, make_window_listing(fx, folders)))
	{
		df_async_refuse_queue_for_tests(DF_QUEUE_THUMBNAIL_STAGE, true);
		send_window_range(s, 10, 10);
		df_async_refuse_queue_for_tests(DF_QUEUE_THUMBNAIL_STAGE, false);
		df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE), "the refused decodes are not queued",
		                  __FILE__, __LINE__);
		df_expect_size_eq(t, 0, count_window_staging(s, 0, WINDOW_ITEMS), "nor left staging", __FILE__, __LINE__);

		df_view_items_tick(s, window_test_clock());
		df_expect_size_eq(t, 20, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE), "the next tick asks for them again",
		                  __FILE__, __LINE__);
		df_expect_size_eq(t, 20, count_window_staging(s, 5, 25), "for every item in the window", __FILE__, __LINE__);
	}
	(void)df_async_drain(1024);
	free_window_listing(folders);
	df_test_fixture_destroy(fx);
}

// The surfaces of tiles scrolled past were never let go: each stayed decoded until the store's budget tripped. A trim
// on every small scroll would instead churn the window's own neighbours.
static void should_trim_surfaces_when_the_window_moves_far(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_index_folder* folders[WINDOW_ITEMS];
	memset(folders, 0, sizeof folders);
	df_view_state* s = &fx->state;
	if (DD_EXPECT(t, make_window_listing(fx, folders)))
	{
		/* Trimmed now, the next trim is due only to the window's moves. */
		df_view_items_trim_offscreen(s, true);
		adopt_window_surfaces(t, s, 0, WINDOW_ITEMS);

		send_window_range(s, 10, 10);
		df_view_items_trim_offscreen(s, false);
		df_expect_bool_eq(t, false, window_item_has_surface(s, 30), "a surface over a window's length after it goes",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, window_item_has_surface(s, 39), "as does the last", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, window_item_has_surface(s, 0), "one a window's length before it stays", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, window_item_has_surface(s, 15), "the window's own stay", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, window_item_has_surface(s, 29), "one a window's length after it stays", __FILE__,
		                  __LINE__);

		adopt_window_surfaces(t, s, 30, WINDOW_ITEMS);
		send_window_range(s, 12, 10);
		df_view_items_trim_offscreen(s, false);
		df_expect_bool_eq(t, true, window_item_has_surface(s, 39), "a small move trims nothing", __FILE__, __LINE__);

		send_window_range(s, 20, 10);
		df_view_items_trim_offscreen(s, false);
		df_expect_bool_eq(t, false, window_item_has_surface(s, 0), "a move of over half a page trims what it left",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, window_item_has_surface(s, 9), "up to a window's length from it", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, window_item_has_surface(s, 10), "and keeps what is within it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, window_item_has_surface(s, 39), "on either side", __FILE__, __LINE__);
	}
	(void)df_async_drain(1024);
	free_window_listing(folders);
	df_test_fixture_destroy(fx);
}

// A new listing kept the last one's window marks: items no longer shown stayed VISIBLE, pinned in the store, until
// the tiles reported a range.
static void should_clear_the_window_when_the_listing_changes(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_index_folder* folders[WINDOW_ITEMS];
	memset(folders, 0, sizeof folders);
	df_view_state* s = &fx->state;
	if (DD_EXPECT(t, make_window_listing(fx, folders)))
	{
		send_window_range(s, 10, 10);
		df_expect_size_eq(t, 20, count_window_visible(s, 0, WINDOW_ITEMS), "the window is marked", __FILE__, __LINE__);
		df_view_items_ops.items_changed(s, true);
		df_expect_size_eq(t, 0, count_window_visible(s, 0, WINDOW_ITEMS),
		                  "another listing shows nothing until its tiles say what", __FILE__, __LINE__);
	}
	(void)df_async_drain(1024);
	free_window_listing(folders);
	df_test_fixture_destroy(fx);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case view_cases[] = {
	{"Should decide when Movie clip sessions are retired", should_decide_when_movie_clip_sessions_are_retired},
	{"Should type a movie duration", should_type_a_movie_duration},
	{"Should step Movie clips from the playhead while playing",
     should_step_movie_clips_from_the_playhead_while_playing},
	{"Should repaint a playing Movie once a movie frame", should_repaint_a_playing_movie_once_a_movie_frame},
	{"Should reject stale Movie cache completions before state changes",
     should_reject_stale_movie_cache_completions_before_state_changes},
	{"Should bound Movie probe retries for moving sources", should_bound_movie_probe_retries_for_moving_sources},
	{"Should apply a Movie probe to the clip it measured", should_apply_a_movie_probe_to_the_clip_it_measured},
	{"Should retire Movie source caches only after successful replacement",
     should_retire_movie_source_caches_only_after_successful_replacement},
	{"Should turn Movie frames upright", should_turn_movie_frames_upright},
	{"Should count Movie cache bytes once per frame", should_count_movie_cache_bytes_once_per_frame},
	{"Should seek a Movie preview back to where it was", should_seek_a_movie_preview_back_to_where_it_was},
	{"Should show the Movie frame at a trim handle", should_show_the_movie_frame_at_a_trim_handle},
	{"Should let either Movie trim handle be taken", should_let_either_movie_trim_handle_be_taken},
	{"Should adopt only the Movie clip session asked for", should_adopt_only_the_movie_clip_session_asked_for},
	{"Should keep Edit view load failure separate from placeholder pixels",
     should_keep_edit_load_failure_separate_from_placeholder_pixels},
	{"Should reject stale Edit load preview and analysis results",
     should_reject_stale_edit_load_preview_and_analysis_results},
	{"Should draw Edit preview decoded short of its request", should_draw_edit_preview_decoded_short_of_its_request},
	{"Should draw the just selected photo when E opens Edit", should_draw_the_just_selected_photo_when_e_opens_edit},
	{"Should show an Edit adjustment that rounds to zero without a sign",
     should_show_an_edit_adjustment_that_rounds_to_zero_without_a_sign},
	{"Should suggest an edit a name of its own beside its source",
     should_suggest_an_edit_a_name_of_its_own_beside_its_source},
	{"Should offer an AVIF for a deep HEIC and say what a copy loses",
     should_offer_an_avif_for_a_deep_heic_and_say_what_a_copy_loses},
	{"Should offer Save As a video's own format and MP4", should_offer_save_as_a_video_s_own_format_and_mp4},
	{"Should report Edit preview that cannot decode as a load failure",
     should_report_edit_preview_that_cannot_decode_as_a_load_failure},
	{"Should apply pending Edit crop after async load", should_apply_pending_edit_crop_after_async_load},
	{"Should draw retained Edit preview while replacement is pending",
     should_draw_retained_edit_preview_while_replacement_is_pending},
	{"Should coalesce Edit load and preview requests to the latest",
     should_coalesce_edit_load_and_preview_requests_to_the_latest},
	{"Should withhold Edit pixel controls until source pixels are loaded",
     should_withhold_edit_pixel_controls_until_source_pixels_are_loaded},
	{"Should open in Edit the videos and sound files it copies back",
     should_open_in_edit_the_videos_and_sound_files_it_copies_back},
	{"Should give no path for a file whose folder has none", should_give_no_path_for_a_file_whose_folder_has_none},
	{"Should save a HEIF turned in Edit over itself", should_save_a_heif_turned_in_edit_over_itself},
	{"Should hold the folder of the item Edit edits", should_hold_the_folder_of_the_item_edit_edits},
	{"Should save a photo turned in Edit over itself", should_save_a_photo_turned_in_edit_over_itself},
	{"Should close Photo Edit only after its current save", should_close_photo_edit_only_after_its_current_save},
	{"Should count the edit histogram as the colour is graded",
     should_count_the_edit_histogram_as_the_colour_is_graded},
	{"Should move a tone slider by its histogram handle", should_move_a_tone_slider_by_its_histogram_handle},
	{"Should compare an edit with the original by its handle", should_compare_an_edit_with_the_original_by_its_handle},
	{"Should keep the shape of a crop dragged past the photo", should_keep_the_shape_of_a_crop_dragged_past_the_photo},
	{"Should show the original the way up the edit is", should_show_the_original_the_way_up_the_edit_is},
	{"Should say why Edit has no photo to show", should_say_why_edit_has_no_photo_to_show},
	{"Should preview a video draft in Edit", should_preview_a_video_draft_in_edit},
	{"Should trim at the Edit playhead", should_trim_at_the_edit_playhead},
	{"Should drag Edit trim handles along the scrubber", should_drag_edit_trim_handles_along_the_scrubber},
	{"Should keep video compare preview size stable and sync at start",
     should_keep_video_compare_preview_size_stable_and_sync_at_start},
	{"Should undo Video Edit changes with Ctrl+Z and coalesce trim drags",
     should_undo_video_edit_changes_with_ctrl_z_and_coalesce_trim_drags},
	{"Should return to the playhead when a trim handle is let go",
     should_return_to_the_playhead_when_a_trim_handle_is_let_go},
	{"Should jump through what plays with the wheel over the scrubber",
     should_jump_through_what_plays_with_the_wheel_over_the_scrubber},
	{"Should pan Items touch zoom on magnified media like Fullscreen",
     should_pan_items_touch_on_magnified_media_like_fullscreen},
	{"Should select settled zoom sampler", should_select_settled_zoom_sampler},
	{"Should select video sampler by picture size", should_select_video_sampler_by_picture_size},
	{"Should reload displayed photo when source version moves backward",
     should_reload_displayed_photo_when_source_version_moves_backward},
	{"Should skip displayed textures when evicting retained texture budget",
     should_skip_displayed_textures_when_evicting_retained_texture_budget},
	{"Should release comparison preview textures on UI after worker exit",
     should_release_comparison_preview_textures_on_ui_after_worker_exit},
	{"Should show hover frames while the pointer moves", should_show_hover_frames_while_the_pointer_moves},
	{"Should deliver a hover frame the mailbox refused", should_deliver_a_hover_frame_the_mailbox_refused},
	{"Should accumulate precision wheel deltas", should_accumulate_precision_wheel_deltas},
	{"Should validate zoom navigator mode", should_validate_zoom_navigator_mode},
	{"Should keep comparison zoom panes matched", should_keep_comparison_zoom_panes_matched},
	{"Should calculate zoom model fit without enlarging", should_calculate_zoom_fit_without_enlarging},
	{"Should recalculate zoom fit variants", should_recalculate_zoom_fit_variants},
	{"Should keep the pan when a fit variant refits", should_keep_the_pan_when_a_fit_variant_refits},
	{"Should step zoom model reversibly through fit", should_step_zoom_reversibly_through_fit},
	{"Should keep zoom model anchor still", should_keep_zoom_anchor_still},
	{"Should step zoom model at pointer anchor", should_step_zoom_at_pointer_anchor},
	{"Should preserve zoom model center across dimensions", should_preserve_zoom_center_across_dimensions},
	{"Should suspend carried zoom model below fit", should_suspend_carried_zoom_below_fit},
	{"Should clamp zoom model pan to edges", should_clamp_zoom_model_pan_to_edges},
	{"Should toggle zoom model fit to last explicit view", should_toggle_fit_to_last_explicit_zoom},
	{"Should toggle zoom model fit back to a fit variant", should_toggle_fit_back_to_a_fit_variant},
	{"Should hit test ratings within five stars", should_hit_test_ratings_within_five_stars},
	{"Should keep zoom model anchor through layout change", should_keep_zoom_anchor_through_layout_change},
	{"Should zoom model region to viewport", should_zoom_model_region_to_viewport},
	{"Should qualify a panorama by declaration or shape", should_qualify_a_panorama_by_declaration_or_shape},
	{"Should look around inside a projected panorama", should_look_around_inside_a_projected_panorama},
	{"Should step the panorama field of view ladder", should_step_the_panorama_field_of_view_ladder},
	{"Should aim a projected panorama with a held pointer", should_aim_a_projected_panorama_with_a_held_pointer},
	{"Should place a partial panorama on the sphere", should_place_a_partial_panorama_on_the_sphere},
	{"Should refresh same path panorama declaration without resetting view",
     should_refresh_same_path_panorama_declaration_without_resetting_view},
	{"Should hold a drawn region in source space", should_hold_a_drawn_region_in_source_space},
	{"Should map a drawn region onto stored pixels", should_map_a_drawn_region_onto_stored_pixels},
	{"Should look around without choosing a scale", should_look_around_without_choosing_a_scale},
	{"Should fit a stand in rather than stretch it", should_fit_a_stand_in_rather_than_stretch_it},
	{"Should accelerate zoom pan from drag origin", should_accelerate_pan_from_drag_origin},
	{"Should bound zoom auto-pan velocity", should_bound_auto_pan_velocity},
	{"Should map zoom navigator to source center", should_map_zoom_navigator_to_source_center},
	{"Should orient selector thumbnails", should_orient_selector_thumbnails},
	{"Should range select across selector", should_range_select_across_selector},
	{"Should reuse selector entries with one lookup", should_reuse_selector_entries_with_one_lookup},
	{"Should bound selector retained resources to visible band",
     should_bound_selector_retained_resources_to_visible_band},
	{"Should refresh tooltip when staged thumbnail lands", should_refresh_tooltip_when_staged_thumbnail_lands},
	{"Should land a staged surface by key alone", should_land_a_staged_surface_by_key_alone},
	{"Should not refresh tooltip for fresh request when only cover art is cached",
     should_not_refresh_tooltip_for_fresh_request_when_only_cover_art_is_cached},
	{"Should stage one scroll tooltip thumbnail", should_stage_one_scroll_tooltip_thumbnail},
	{"Should retry scroll tooltip after failed stage", should_retry_scroll_tooltip_after_failed_stage},
	{"Should mark only the tiles window visible", should_mark_only_the_tiles_window_visible},
	{"Should stage surfaces only for the window", should_stage_surfaces_only_for_the_window},
	{"Should retry refused window stages", should_retry_refused_window_stages},
	{"Should trim surfaces when the window moves far", should_trim_surfaces_when_the_window_moves_far},
	{"Should clear the window when the listing changes", should_clear_the_window_when_the_listing_changes},
	{"Should stage neighbour stand ins", should_stage_neighbour_stand_ins},
	{"Should shape video by its display dimensions", should_shape_video_by_its_display_dimensions},
	{"Should show selected thumbnail without waiting", should_show_selected_thumbnail_without_waiting},
	{"Should hold media column still as detail arrives", should_hold_media_column_still_as_detail_arrives},
	{"Should fit the whole primary block in the media column", should_fit_the_whole_primary_block_in_the_media_column},
	{"Should follow a centred media column block with its detail", should_follow_a_centred_block_with_its_detail},
	{"Should keep half the media column pane for the media", should_keep_half_the_pane_for_the_media},
	{"Should follow the primary block when verbose is open", should_follow_the_primary_block_when_verbose_is_open},
	{"Should centre a media column with no detail", should_centre_a_media_column_with_no_detail},
	{"Should bound the media overlay to a quarter", should_bound_the_media_overlay_to_a_quarter},
	{"Should leave full screen for task views", should_leave_full_screen_for_task_views},
	{"Should preserve view scroller anchor across layout", should_preserve_view_scroller_anchor_across_layout},
	{"Should map the view scroller track to the list", should_map_the_view_scroller_track_to_the_list},
	{"Should drag view scroller thumb from grab point", should_drag_view_scroller_thumb_from_grab_point},
	{"Should close view scroller bands over track", should_close_view_scroller_bands_over_track},
	{"Should survive a host with no window", should_survive_a_host_with_no_window},
	{"Should not perform a cancelled gesture on release", should_not_perform_a_cancelled_gesture_on_release},
	{"Should offer escape to an idle controller", should_offer_escape_to_an_idle_controller},
	{"Should start one drag per press on a selected item", should_start_one_drag_per_press_on_a_selected_item},
	{"Should select nothing on a release without its press", should_select_nothing_on_a_release_without_its_press},
	{"Should bound a reused hit test controller by what it passed over",
     should_bound_a_reused_controller_by_what_it_passed_over},
	{"Should not clip a hit test controller to what covers it", should_not_clip_a_controller_to_what_covers_it},
	{"Should keep a partly covered control clickable", should_keep_a_partly_covered_control_clickable},
	{"Should not invoke an escaped click", should_not_invoke_an_escaped_click},
	{"Should separate hit test occlusion from exclusion", should_separate_occlusion_from_exclusion},
};

const dd_test_suite df_test_view_suite = {"view", view_cases, sizeof view_cases / sizeof view_cases[0]};
