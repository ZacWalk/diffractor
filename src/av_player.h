// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Media playback session and player management. Coordinates audio/video decoding threads,
// handles play/pause/seek operations, synchronizes audio-video timing, and keeps the subtitles a session
// shows: the track it chose and the events near the playhead.

#ifndef DF_AV_PLAYER_H
#define DF_AV_PLAYER_H

#include "av_format.h"
#include "av_host.h"
#include "av_sound.h"
#include "av_subtitle.h"
#include "av_visualizer.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "model_items.h"

#include <float.h>
#include <math.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* How many sessions the player will decode frames for beside the one it is playing. Two, because
	   the only caller is Movie's preview and a crossfade mixes exactly two clips. */
	DF_AV_MAX_FRAME_SESSIONS = 2
};

typedef enum df_av_play_state
{
	DF_AV_PLAY_CLOSED = 0,
	DF_AV_PLAY_PLAYING,
	DF_AV_PLAY_PAUSED,
	DF_AV_PLAY_DETACHED
} df_av_play_state;

typedef enum df_render_valid
{
	DF_RENDER_INVALID = 0,
	DF_RENDER_PRESENT,
	DF_RENDER_VALID
} df_render_valid;

typedef struct df_av_texture_upload_state
{
	double time;
	draw_texture_ref destination;
} df_av_texture_upload_state;

static inline bool df_av_equiv(double a, double b)
{
	return fabs(a - b) <= 1e-6;
}

static inline bool df_should_upload_video_frame(const df_av_texture_upload_state* state, draw_texture_ref destination,
                                                bool destination_valid, double time)
{
	return destination.generation != 0 &&
	       (!destination_valid || state->destination.index != destination.index ||
	        state->destination.generation != destination.generation || !df_av_equiv(state->time, time));
}

/* product.md: resume "applies to media longer than ten seconds only when the saved position is more
   than two seconds from the start and five seconds from the end, avoiding a surprising resume for
   barely started or effectively completed media". */
static inline bool df_should_resume_at(double start_time, double end_time, double saved_position)
{
	return end_time - start_time > 10.0 && saved_position > start_time + 2.0 && saved_position < end_time - 5.0;
}

/* product.md: closing "saves the last presented position ...; if a seek or resume is still
   synchronizing, it saves the accepted target instead, so closing before the first resumed frame
   arrives does not replace that position with zero". */
static inline double df_position_to_save(bool is_synchronizing, double accepted_seek, double last_frame_time)
{
	return is_synchronizing ? accepted_seek : last_frame_time;
}

static inline bool df_should_drain_audio_while_output_unavailable(bool has_audio, bool output_available)
{
	return has_audio && !output_available;
}

typedef enum df_video_queue_front_action
{
	DF_VIDEO_QUEUE_PRESENT = 0,
	DF_VIDEO_QUEUE_DISCARD,
	DF_VIDEO_QUEUE_MARK_EOF
} df_video_queue_front_action;

static inline df_video_queue_front_action df_classify_video_queue_front(int32_t frame_gen, int32_t seek_gen, bool eof)
{
	if (frame_gen != seek_gen)
	{
		return DF_VIDEO_QUEUE_DISCARD;
	}
	return eof ? DF_VIDEO_QUEUE_MARK_EOF : DF_VIDEO_QUEUE_PRESENT;
}

static inline bool df_should_finish_video_settle(bool has_current_frame_candidate, bool reached, double best_frame_time,
                                                 double target_time, bool current_eof_handled)
{
	return current_eof_handled || (has_current_frame_candidate && (reached || best_frame_time >= target_time));
}

/* A scrub request near the position already asked for is merged rather than sought: the demuxer and
   the decoder stay where the earlier request put them, and seek() only moves the target the
   presenter settles onto. Frames ahead of the one shown are usually decoded already, so a merged step
   forward lands with no decoder restart at all; a step behind frames already shown is caught by
   df_should_correct_settled_seek, which asks for one real seek. Outside a scrub, only a request that
   arrives before the previous one has settled is merged. */
static inline bool df_should_coalesce_seek_request(double last_seek, double pos, bool pending_time_sync,
                                                   bool was_scrubbing, bool scrubbing, bool force)
{
	if (force)
	{
		return false;
	}
	const bool near_existing = fabs(last_seek - pos) <= 0.1 && pos >= 0.1;
	return near_existing && (pending_time_sync || (was_scrubbing && scrubbing));
}

/* A merged seek moves the target without moving the decoder, and the presenter only walks forward,
   so a target behind the frame it has already reached cannot be shown from this generation. When the
   settled frame is past the target by more than half a frame, a nearer frame exists that only a real
   seek can decode. Asked once per target: one before the stream's first key frame lands after it
   however often it is sought. */
static inline bool df_should_correct_settled_seek(bool scrubbing, bool has_current_frame, double frame_time,
                                                  double target, double frame_interval, double corrected_target)
{
	if (!scrubbing || !has_current_frame || frame_interval <= 0.0)
	{
		return false;
	}
	return frame_time - target > frame_interval / 2.0 && !df_av_equiv(corrected_target, target);
}

/* Current monotonic clock in seconds. Any thread. */
double df_av_now(void);

/* ---- Callbacks ----------------------------------------------------------------------------------------------- */

typedef void (*df_save_media_position_fn)(void* ctx, dd_string path, double position);
typedef void (*df_av_wake_fn)(void* ctx);

typedef struct df_av_session df_av_session;
typedef struct df_av_player df_av_player;

typedef void (*df_av_session_cb)(void* ctx, df_av_session* ses);
typedef void (*df_av_void_cb)(void* ctx);
typedef void (*df_av_capture_cb)(void* ctx, const df_file_load_result* result);

/* ---- df_av_session ------------------------------------------------------------------------------------------- */

/* Allocates a refcounted media session (refs = 1). Caller releases with df_av_session_release. Any thread. */
df_av_session* df_av_session_create(df_av_host host, df_save_media_position_fn save_fn, void* save_ctx,
                                    df_av_wake_fn decode_wake, void* decode_wake_ctx);
const df_av_session* df_av_session_retain(const df_av_session* ses);
void df_av_session_release(const df_av_session* ses);

/* Opens path (or optional_reader / rendered_stream when non-NULL; rendered_stream ownership transfers to decoder on
   success). Returns true on success. Read thread (or test). */
bool df_av_session_open(df_av_session* ses, dd_string path, df_file_type_ref file_type, double starting_position,
                        bool auto_play, int32_t video_track, int32_t audio_track, bool can_use_hw,
                        bool use_last_played_pos, bool can_use_threads, bool video_only,
                        const dd_file_reader* optional_reader, struct df_rendered_audio_stream* rendered_stream,
                        const df_subtitle_request* subtitles);

/* Closes the session, optionally saving the playback position. Safe to call multiple times or from any thread. */
void df_av_session_close(df_av_session* ses, bool save_position);

void df_av_session_seek(df_av_session* ses, double pos, bool scrubbing, bool force);
void df_av_session_set_state(df_av_session* ses, df_av_play_state new_state);
df_av_play_state df_av_session_state(const df_av_session* ses);

bool df_av_session_is_open(const df_av_session* ses);
bool df_av_session_is_playing(const df_av_session* ses);
int32_t df_av_session_video_stream_id(const df_av_session* ses);
int32_t df_av_session_audio_stream_id(const df_av_session* ses);
int32_t df_av_session_subtitle_stream_id(const df_av_session* ses);
bool df_av_session_has_video(const df_av_session* ses);
bool df_av_session_has_audio(const df_av_session* ses);
bool df_av_session_has_audio_clock(const df_av_session* ses);
bool df_av_session_visualize_audio(const df_av_session* ses);
int32_t df_av_session_seek_generation(const df_av_session* ses);

void df_av_session_mark_audio_output_unavailable(df_av_session* ses, double time_now);
void df_av_session_request_audio_recovery_seek(df_av_session* ses, double time_now);
bool df_av_session_process_pending_forced_seek(df_av_session* ses);

double df_av_session_pos(df_av_session* ses, double time_now);
double df_av_session_start_time(df_av_session* ses);
double df_av_session_end_time(df_av_session* ses);
double df_av_session_last_frame_time(df_av_session* ses);
void df_av_session_raise_end_time(df_av_session* ses, double t);

void df_av_session_adjust_volume(df_av_session* ses);
void df_av_session_mute(df_av_session* ses, bool x);
void df_av_session_remembers_position(df_av_session* ses, bool x);

/* Copies the open-time media info snapshot into *out (caller must init/free out). Any thread. */
void df_av_session_info(df_av_session* ses, df_av_media_info* out);

/* Appends matching df_subtitle_event copies into out_shown (df_array of df_subtitle_event). Any thread. */
void df_av_session_subtitles(df_av_session* ses, double time_now, df_array* out_shown);
uint64_t df_av_session_subtitles_key(df_av_session* ses, double time_now);
void df_av_session_subtitles_layout(df_av_session* ses, ld_size video);
/* Copies the subtitle state snapshot into *out (caller must init out->offers before and free after). Returns false if
   none. Any thread. */
bool df_av_session_subtitle_info(df_av_session* ses, df_subtitle_state* out);

bool df_av_session_process_video(df_av_session* ses, df_av_wake_fn wake_reader, void* wake_ctx, int32_t max_packets);
void df_av_session_process_audio(df_av_session* ses, df_audio_buffer* playback_buffer, df_audio_buffer* vis_buffer,
                                 df_av_wake_fn wake_reader, void* wake_ctx);
void df_av_session_discard_audio_while_output_unavailable(df_av_session* ses, df_av_wake_fn wake_reader,
                                                          void* wake_ctx);
void df_av_session_process_io(df_av_session* ses, df_av_wake_fn wake_video, void* video_ctx, df_av_wake_fn wake_audio,
                              void* audio_ctx);

bool df_av_session_has_ended(df_av_session* ses, double time_now);
bool df_av_session_update_for_present(df_av_session* ses, double time_now, df_av_visualizer_frame* spectrum);
df_file_load_result df_av_session_capture_first_frame(df_av_session* ses);
double df_av_session_time(df_av_session* ses);

/* Advances the audio visualizer to pos(time_now), records last_frame_time, and writes the current smoothed bar
   snapshot into *out_frame. Returns true if active/updated. UI thread. */
bool df_av_session_visualizer_step(df_av_session* ses, double time_now, df_av_visualizer_frame* out_frame);
void df_av_session_mark_presented(df_av_session* ses, double time_now);

/* Updates *tex_ref in textures with the current video frame if needed. If the frame is a D3D11 hardware frame that
   draw_textures cannot upload directly, requests CPU download on the decode thread. UI thread. */
df_render_valid df_av_session_update_texture(df_av_session* ses, draw_textures* textures, draw_texture_ref* tex_ref);

/* Returns a retained df_image* for the current frame (or NULL) and its presentation generation in *out_gen (may be
   NULL). Caller must release with df_image_release. UI thread. */
const df_image* df_av_session_frame_surface(df_av_session* ses, uint32_t* out_gen);

/* ---- df_av_player -------------------------------------------------------------------------------------------- */

df_av_player* df_av_player_create(df_av_host host, df_save_media_position_fn save_fn, void* save_ctx);
void df_av_player_destroy(df_av_player* player);

void df_av_player_start(df_av_player* player);
void df_av_player_stop(df_av_player* player);

void df_av_player_seek(df_av_player* player, df_av_session* ses, double pos, bool scrubbing);

/* The opens - df_av_player_open, df_av_player_open_detached and df_av_player_open_frames - and df_av_player_capture
   are called on the UI thread, and their callback, where given, runs there exactly once, even when the UI thread's
   mailbox refuses it. An open's hears the session, retained for the callback's turn, or NULL when it could not be
   opened or the command was dropped; a capture's hears the frame, or an empty result. The callback runs before the
   call returns when the call cannot be queued - no player, or no memory - and on the thread destroying the player for
   a command still queued then. A non-NULL optional_file transfers its handle before any callback. */
void df_av_player_open(df_av_player* player, const df_item* item, bool auto_play, int32_t video_track,
                       int32_t audio_track, bool can_use_hw, bool use_last_played_pos, df_av_session_cb cb,
                       void* cb_ctx, sys_file* optional_file, struct df_rendered_audio_stream* rendered_stream,
                       const df_subtitle_request* subtitles, bool has_start_at, double start_at);

void df_av_player_open_detached(df_av_player* player, dd_string path, df_file_type_ref file_type, double start_position,
                                bool auto_play, df_av_session_cb cb, void* cb_ctx,
                                const dd_file_reader* optional_reader,
                                struct df_rendered_audio_stream* rendered_stream);

/* Closes ses on the player's thread. cb, where given, runs exactly once and on no thread in particular: on the
   player's thread once the session is closed, or wherever the close is dropped - at once with no player or no memory
   for the command, on the thread destroying the player. It must be safe on any thread: it signals a UI thread that
   waits for the close, which a turn of the UI thread could never reach. */
void df_av_player_close(df_av_player* player, df_av_session* ses, df_av_void_cb cb, void* cb_ctx);

void df_av_player_open_frames(df_av_player* player, size_t slot, dd_string path, df_file_type_ref file_type,
                              double start_position, df_av_session_cb cb, void* cb_ctx);

void df_av_player_close_frames(df_av_player* player, size_t slot, df_av_session* ses);

void df_av_player_play(df_av_player* player, df_av_session* ses);
void df_av_player_pause(df_av_player* player, df_av_session* ses);
void df_av_player_capture(df_av_player* player, df_av_session* ses, df_av_capture_cb cb, void* cb_ctx);

void df_av_player_set_audio_device_id(df_av_player* player, dd_string id);
dd_string df_av_player_audio_device_id(df_av_player* player, dd_slice_u8 out);
dd_string df_av_player_play_audio_device_id(df_av_player* player, dd_slice_u8 out);

bool df_av_player_has_open_sessions(df_av_player* player);
/* Runs what has been queued for the read thread, in order. False once the application is closing, which leaves the
   rest queued for df_av_player_destroy: a command dropped there hears so on the thread that destroys the player, never
   on the read thread. */
bool df_av_player_run_queued_commands(df_av_player* player);

#ifdef __cplusplus
}
#endif

#endif
