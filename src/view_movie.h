// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Movie task view. Assembles photos, videos, audio files and text screens into one video: the
// timeline strip, the composed preview and its transport, and the panel that edits the selected item, plus
// the source and sound-file probes, the project file's staged write and the render, which the headless
// command line shares. docs/movie.md owns the behaviour; model_movie.h owns the document and every rule
// about it.

#ifndef DF_VIEW_MOVIE_H
#define DF_VIEW_MOVIE_H

#include "df_base.h"
#include "libdesktop/platform/dialogs.h"
#include "model.h"
#include "model_items.h"
#include "model_movie.h"
#include "ui_view.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- View operations table ----------------------------------------------------------------------------------- */

/* The Movie view's operations table for DF_VIEW_TYPE_MOVIE (ui_view.h). */
extern const df_view_ops df_view_movie_ops;

/* ---- File dialog filters ------------------------------------------------------------------------------------- */

/* Fills out[0] with the .dfv project filter using pattern_buf. Any thread. */
void df_movie_project_filters(pf_file_filter out[1], char pattern_buf[16]);

/* ---- Probing sources and sound files ------------------------------------------------------------------------- */

/* What probing one source found. A detached value, produced on a worker and applied on the UI
   thread by matching on path, and for a SID file the tune, so nothing the view owns crosses a queue. */
typedef struct df_movie_probe_result
{
	dd_string path; /* interned */
	int32_t song;
	bool found;
	bool changed_during_probe;
	bool is_photo;
	bool is_audio;
	ld_size extent;
	double duration;
	double frame_rate;
	int32_t songs;
	int32_t first_song;
	double loop_end;
} df_movie_probe_result;

/* Opens one source and measures it - a SID file for one of its tunes. File I/O and decoding; runs off the UI
   thread (worker or command line). Reads path. */
df_movie_probe_result df_probe_movie_source(dd_string path, int32_t song);

/* What a probe makes of the clip it measured. One rule for the view and the command line, so a
   project renders the same clips from both. */
static inline df_movie_clip df_apply_movie_probe(df_movie_clip clip, const df_movie_probe_result* probe)
{
	clip.is_probed = true;

	/* A source probed afresh may not be the one heard before -- a relinked file, or another of a SID
	   file's tunes -- so whether it opens quietly is heard again. */
	clip.sound_checked_at = -1.0;
	clip.sound_is_quiet = false;

	if (!probe->found)
	{
		clip.is_missing = true;
		return clip;
	}

	clip.is_missing = false;
	clip.is_photo = probe->is_photo;
	clip.is_audio = probe->is_audio;
	clip.extent = probe->extent;
	clip.frame_rate = probe->frame_rate;
	clip.songs = probe->songs;
	clip.loop_end = probe->is_audio ? probe->loop_end : 0.0;
	if (clip.song == 0 && probe->songs > 1)
	{
		clip.song = probe->first_song;
	}

	if (probe->is_photo)
	{
		clip.start = 0.0;
		if (df_movie_clip_duration(&clip) <= 0.0)
		{
			clip.end = DF_MOVIE_PHOTO_SECONDS;
		}
	}
	else
	{
		clip.source_duration = probe->duration;
		if (df_movie_clip_duration(&clip) <= 0.0)
		{
			clip.end = probe->duration;
		}
		if (clip.end > probe->duration)
		{
			clip.end = probe->duration;
		}
		clip.start = df_clamp_f64(clip.start, 0.0, clip.end);
	}

	return clip;
}

/* What probing a clip's sound file found: whether it is there with sound to play, and for how long it plays. */
typedef struct df_movie_sound_probe
{
	dd_string path; /* interned */
	bool found;
	double duration;
} df_movie_sound_probe;

/* Opens a sound file - an audio file, or a video for its sound - and measures it. I/O and decoding;
   runs off the UI thread. Reads path. */
df_movie_sound_probe df_probe_movie_sound(dd_string path);

/* What a sound file's probe makes of a clip that names it. One rule for the view and the command line. */
static inline df_movie_clip df_apply_movie_sound_probe(df_movie_clip clip, const df_movie_sound_probe* probe)
{
	clip.sound_file_is_probed = true;
	clip.sound_file_is_missing = !probe->found;
	clip.sound_file_duration = probe->found ? probe->duration : 0.0;
	clip.sound_checked_at = -1.0;
	clip.sound_is_quiet = false;
	return clip;
}

/* Whether a clip is nearly silent where a crossfade brings it in, judged from interleaved stereo
   16-bit samples at sample_rate beginning at the clip's in point. Any thread. */
bool df_movie_opening_is_quiet(dd_view_i16 pcm, int32_t sample_rate);

/* Writes text to a staged file beside path and replaces path only once all of it is written.
   Returns empty dd_string on success, or a view of err_out with the failure message. Any thread. */
dd_string df_write_movie_project_file(dd_string path, dd_string text, bool fail_if_exists, dd_slice_u8 err_out);

/* ---- Rendering ----------------------------------------------------------------------------------------------- */

typedef enum df_movie_render_error
{
	DF_MOVIE_RENDER_ERR_NONE = 0,
	DF_MOVIE_RENDER_ERR_NO_LENGTH,
	DF_MOVIE_RENDER_ERR_NO_ENCODER,
	DF_MOVIE_RENDER_ERR_NO_MEMORY,
	DF_MOVIE_RENDER_ERR_UNDECODABLE,
	DF_MOVIE_RENDER_ERR_ENCODER_FAILED,
	DF_MOVIE_RENDER_ERR_OUTPUT_IS_SOURCE
} df_movie_render_error;

/* A render's cancel flag and one-shot publication claim, shared by the view and its worker. */
typedef struct df_movie_render_control
{
	uint32_t cancelled; /* atomic: 0 or 1 */
	uint32_t claim;     /* atomic: 0 running, 1 cancelled, 2 claimed for publication */
} df_movie_render_control;

void df_movie_render_control_init(df_movie_render_control* c);
void df_movie_render_control_cancel(df_movie_render_control* c);
bool df_movie_render_control_claim_publication(df_movie_render_control* c);
bool df_movie_render_control_is_cancelled(const df_movie_render_control* c);

typedef struct df_movie_render_request
{
	df_movie_clip_view clips;
	df_movie_output output;
	df_movie_kind kind;
	dd_string path; /* interned */
	bool fail_if_exists;
} df_movie_render_request;

typedef struct df_movie_render_result
{
	bool ok;
	bool cancelled;
	df_movie_render_error reason;
	char message[DF_LINE_CAP];
	dd_string source; /* interned */
	double source_time;
} df_movie_render_result;

typedef void df_movie_progress_fn(void* ctx, double fraction);

/* Renders a resolved timeline to request->path, staged beside it and moved into place only on success.
   Decodes and encodes on the calling thread with no display device. control may be NULL (treated as non-cancelled
   unless token is cancelled). Reads request, calls report(report_ctx, fraction). Any thread. */
df_movie_render_result df_render_movie_to_file(const df_movie_render_request* request, df_movie_progress_fn* report,
                                               void* report_ctx, const df_cancel* token, uint32_t token_gen,
                                               df_movie_render_control* control);

typedef struct df_movie_shorts_result
{
	df_array made; /* dd_string (interned) */
	df_movie_render_result last;
	char failed_name[DF_NAME_CAP];
} df_movie_shorts_result;

void df_movie_shorts_result_init(df_movie_shorts_result* r);
void df_movie_shorts_result_free(df_movie_shorts_result* r);

typedef void df_movie_shorts_progress_fn(void* ctx, size_t index, size_t count, double fraction);

/* Renders each non-text clip as a YouTube Short of its own into folder. Caller owns the returned result and
   must free it with df_movie_shorts_result_free. Any thread. */
df_movie_shorts_result df_render_movie_shorts(df_movie_clip_view clips, dd_string folder,
                                              df_movie_shorts_progress_fn* report, void* report_ctx,
                                              const df_cancel* token, uint32_t token_gen);

/* ---- Text screens, captions, and Short backdrops ------------------------------------------------------------- */

static const uint32_t DF_MOVIE_SCREEN_BACKGROUND = UINT32_C(0xff1a1a1a);

typedef struct df_movie_text_layer
{
	df_image* surface; /* caller owns 1 ref; release with df_image_release */
	ld_point at;
	ld_rect letters;
} df_movie_text_layer;

void df_movie_text_layer_free(df_movie_text_layer* layer);

/* Renders a text screen's words or a caption over a soft black shadow at frame dimensions.
   Caller owns layer.surface (release with df_image_release). Any thread. */
df_movie_text_layer df_draw_movie_text(dd_string text, df_movie_text_kind kind, ld_size frame, df_movie_kind movie);

/* Renders a whole text screen (words on near black) at frame dimensions.
   Caller owns returned df_image* (release with df_image_release). Any thread. */
df_image* df_draw_movie_screen(dd_string text, ld_size frame, df_movie_kind movie);

/* Creates a small blurred, darkened backdrop from source for a Short.
   Caller owns returned df_image* (release with df_image_release). Any thread. */
df_image* df_make_movie_backdrop(const df_image* source, ld_size frame);

/* Whether a picture of source's shape, fitted into frame, leaves any of it uncovered. Any thread. */
bool df_movie_needs_backdrop(ld_size source, ld_size frame);

/* Writes the name a Short made of clip is saved under (without extension) into out and returns a view.
   Any thread. */
dd_string df_movie_short_name(const df_movie_clip* clip, dd_slice_u8 out);

/* ---- Pure decision and geometry helpers ---------------------------------------------------------------------- */

static const double DF_MOVIE_FRAME_STEP_SECONDS = 0.04;

typedef struct df_movie_frame_cache_completion_decision
{
	bool accept;
	bool clear_in_flight;
	bool dispatch_next;
} df_movie_frame_cache_completion_decision;

static inline df_movie_frame_cache_completion_decision df_decide_movie_frame_cache_completion(
	uint64_t current_generation, uint64_t result_generation, bool has_queued_request)
{
	df_movie_frame_cache_completion_decision d = {0};
	if (current_generation != result_generation)
	{
		return d;
	}
	d.accept = true;
	d.clear_in_flight = true;
	d.dispatch_next = has_queued_request;
	return d;
}

static inline size_t df_movie_cache_bytes_after_store(size_t bytes, size_t replaced_bytes, size_t stored_bytes)
{
	const size_t sub = bytes < replaced_bytes ? bytes : replaced_bytes;
	return bytes - sub + stored_bytes;
}

typedef struct df_movie_peak_completion_decision
{
	bool accept;
	bool clear_pending;
	bool store;
} df_movie_peak_completion_decision;

static inline df_movie_peak_completion_decision df_decide_movie_peak_completion(uint64_t current_generation,
                                                                                uint64_t result_generation,
                                                                                bool is_pending_request, bool completed)
{
	df_movie_peak_completion_decision d = {0};
	if (current_generation != result_generation)
	{
		return d;
	}
	d.accept = true;
	d.clear_pending = is_pending_request;
	d.store = completed;
	return d;
}

static inline double df_movie_frame_period(const df_movie_clip* clip)
{
	return clip->frame_rate > 0.0 ? 1.0 / clip->frame_rate : DF_MOVIE_FRAME_STEP_SECONDS;
}

static inline double df_movie_last_kept_frame_time(const df_movie_clip* clip, double start, double end)
{
	const double t = end - df_movie_frame_period(clip) / 2.0 - 1e-6;
	return t > start ? t : start;
}

static inline bool df_decide_movie_preview_seek(double position, double target, double tolerance, bool* has_sought,
                                                double* sought)
{
	if (fabs(position - target) <= tolerance)
	{
		*has_sought = false;
		return false;
	}
	if (*has_sought && fabs(*sought - target) <= tolerance)
	{
		return false;
	}
	*has_sought = true;
	*sought = target;
	return true;
}

typedef enum df_movie_probe_changed_action
{
	DF_MOVIE_PROBE_RETRY = 0,
	DF_MOVIE_PROBE_MARK_MISSING = 1
} df_movie_probe_changed_action;

static inline df_movie_probe_changed_action df_decide_movie_changed_probe_action(int32_t retry_count_after_increment,
                                                                                 int32_t max_retries)
{
	return retry_count_after_increment <= max_retries ? DF_MOVIE_PROBE_RETRY : DF_MOVIE_PROBE_MARK_MISSING;
}

static inline int64_t df_movie_frame_at(double playhead, int32_t frame_rate)
{
	const double p = playhead > 0.0 ? playhead : 0.0;
	const int32_t r = frame_rate > 1 ? frame_rate : 1;
	return (int64_t)floor(p * (double)r);
}

static inline size_t df_movie_step_origin(dd_view_f64 starts, size_t focus, bool playing, double playhead)
{
	if (!playing || starts.len == 0)
	{
		return focus;
	}
	size_t lo = 0;
	size_t hi = starts.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (starts.p[mid] <= playhead)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo == 0 ? 0 : lo - 1;
}

static inline size_t df_movie_step_target(dd_view_f64 starts, size_t focus, bool playing, double playhead, bool forward)
{
	if (starts.len == 0)
	{
		return focus;
	}
	const size_t origin = df_movie_step_origin(starts, focus, playing, playhead);
	if (forward)
	{
		return origin + 1 < starts.len ? origin + 1 : starts.len - 1;
	}
	return origin == 0 ? 0 : origin - 1;
}

static inline int32_t df_pick_movie_trim_handle(int32_t dx_start, int32_t dx_end, bool pointer_left_of_handles,
                                                double start, double end, double limit)
{
	if (dx_start != dx_end)
	{
		return dx_start < dx_end ? 0 : 1;
	}
	if (start <= 0.0)
	{
		return 1;
	}
	if (end >= limit)
	{
		return 0;
	}
	return pointer_left_of_handles ? 0 : 1;
}

typedef enum df_movie_clip_session_answer
{
	DF_MOVIE_CLIP_SESSION_ADOPT = 0,
	DF_MOVIE_CLIP_SESSION_CLOSE,
	DF_MOVIE_CLIP_SESSION_STOP_PLAYING,
	DF_MOVIE_CLIP_SESSION_IGNORE
} df_movie_clip_session_answer;

static inline df_movie_clip_session_answer df_decide_movie_clip_session(bool opened, bool is_latest_request,
                                                                        bool still_wanted)
{
	const bool current = is_latest_request && still_wanted;
	if (opened)
	{
		return current ? DF_MOVIE_CLIP_SESSION_ADOPT : DF_MOVIE_CLIP_SESSION_CLOSE;
	}
	return current ? DF_MOVIE_CLIP_SESSION_STOP_PLAYING : DF_MOVIE_CLIP_SESSION_IGNORE;
}

static inline ld_size df_upright_movie_extent(ld_size stored, dd_orientation orientation)
{
	if (dd_orientation_swaps_axes(orientation))
	{
		ld_size s = {stored.height, stored.width};
		return s;
	}
	return stored;
}

/* Returns a retained upright df_image* (caller releases with df_image_release). Any thread. */
const df_image* df_upright_movie_frame(const df_image* surface);

typedef struct df_movie_probe_result_view
{
	const df_movie_probe_result* p;
	size_t len;
} df_movie_probe_result_view;

typedef struct df_movie_probe_retry_decision
{
	df_array retry_paths;   /* dd_string */
	df_array missing_paths; /* dd_string */
} df_movie_probe_retry_decision;

bool df_should_retire_movie_clip_session_for_stop(df_movie_playing playing);
bool df_should_retire_movie_clip_session_for_document_focus_change(bool may_change_focus);
bool df_should_rewind_movie_clip_after_document_focus_change(bool may_change_focus);
double df_rewound_movie_clip_playhead(const df_movie_clip* clip);
df_movie_probe_retry_decision df_decide_movie_changed_probe_retries(df_movie_probe_result_view results,
                                                                    df_hash* retries, int32_t max_retries);
void df_movie_probe_retry_decision_free(df_movie_probe_retry_decision* d);
bool df_should_erase_movie_probe_retry_after_missing(bool marked_missing);
bool df_should_clear_movie_probe_retries_after_document_replace(bool replaced);
df_quadd df_upright_movie_destination(ld_rect target, dd_orientation orientation);
bool df_should_retire_movie_sources_after_project_change(bool succeeded);
bool df_should_clear_movie_preview_audio_after_source_retire(bool retired);
uint64_t df_next_movie_preview_audio_source_generation(uint64_t current);
bool df_should_accept_movie_preview_pcm_loaded(uint64_t current_generation, uint64_t result_generation);

/* ---- Movie view commands & state queries (UI thread) --------------------------------------------------------- */

void df_movie_view_focus_timeline(void);
void df_movie_view_add_items(const df_item_set* items);
void df_movie_view_add_files(void);
void df_movie_view_add_text_screen(void);
void df_movie_view_remove_current(void);
void df_movie_view_select_all(void);
void df_movie_view_send_selection_to_end(void);
void df_movie_view_undo(void);
void df_movie_view_open_project(void);
void df_movie_view_save_project(void);
void df_movie_view_relink_missing(void);
void df_movie_view_render_movie(void);
void df_movie_view_render_shorts(void);
void df_movie_view_toggle_play(void);
void df_movie_view_stop_playback(void);

bool df_movie_view_has_clips(void);
bool df_movie_view_has_unsaved_changes(void);
bool df_movie_view_can_save_project(void);
bool df_movie_view_has_missing_clips(void);
bool df_movie_view_can_undo(void);
bool df_movie_view_can_render(void);
bool df_movie_view_can_render_shorts(void);
bool df_movie_view_project_io_active(void);
bool df_movie_view_is_playing(void);

/* Resets module state for tests. UI thread. */
void df_movie_view_reset(void);
/* Starts rendering the timeline to path, as the Render command does once its dialog names one. Tests. UI thread. */
void df_movie_view_render_to_for_tests(dd_string path);
void df_view_movie_tick(void);

#ifdef __cplusplus
}
#endif

#endif
