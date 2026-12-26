// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Media playback session and player management. Coordinates audio/video decoding threads,
// handles play/pause/seek operations, synchronizes audio-video timing, and keeps the subtitles a session
// shows: the track it chose and the events near the playhead.

#include "av_player.h"

#include "app_settings.h"
#include "av_format_internal.h"
#include "df_shared_slot_internal.h"
#include "libdesktop/platform/image.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/time.h"
#include "model.h"
#include "util_interfaces.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_AV_MAX_LOOP_ITERATION = 256,
	DF_AV_SESSION_POLL_MS = 50,
	DF_AV_FAULT_BACKOFF_MS = 100,
	DF_AV_DEVICE_RETRY_MS = 1000
};

/* A gap between presents longer than this is a stall - the process suspended, the machine
   slept, a long modal operation - not playback. Well above the 200ms idle present rate. */
static const double DF_AV_PRESENT_STALL_SECONDS = 1.0;

double df_av_now(void)
{
	return (double)sys_monotonic_ns() / 1000000000.0;
}

static double df_av_time_distance(double l, double r)
{
	return l < r ? r - l : l - r;
}

/* ---- Snapshot shared blocks ---------------------------------------------------------------------------------- */

typedef struct df_av_info_snapshot
{
	df_shared shared; /* DF_SHARED_AV_INFO_SNAPSHOT */
	df_av_media_info info;
} df_av_info_snapshot;

static void info_snapshot_release(df_shared* s)
{
	df_av_info_snapshot* snap = (df_av_info_snapshot*)s;
	df_av_media_info_free(&snap->info);
}

typedef struct df_av_subtitle_snapshot
{
	df_shared shared; /* DF_SHARED_AV_SUBTITLE_SNAPSHOT */
	df_subtitle_state state;
} df_av_subtitle_snapshot;

static void subtitle_snapshot_release(df_shared* s)
{
	df_av_subtitle_snapshot* snap = (df_av_subtitle_snapshot*)s;
	df_array_free(&snap->state.offers);
}

/* ---- df_av_session ------------------------------------------------------------------------------------------- */

struct df_av_session
{
	df_shared shared; /* DF_SHARED_AV_SESSION */

	df_av_visualizer visualizer;

	/* Read by the audio thread and the UI thread, written when the session opens and closes.
	   Atomic so the null check and the dereference cannot straddle a close. */
	uintptr_t mt; /* df_file_type_ref, atomic via sys_atomic_*_uptr */

	df_av_queue audio_packets;
	df_av_queue video_packets;
	df_av_queue audio_frames;
	df_av_queue video_frames;

	sys_mutex decoder_rw;
	df_av_format_decoder* decoder;

	/* Cached copies of the decoder's stream presence, set under decoder_rw when the
	   session opens. */
	uint32_t has_video; /* atomic bool */
	uint32_t has_audio; /* atomic bool */

	/* Open-time snapshots. */
	uint32_t video_stream_id; /* atomic int32_t */
	uint32_t audio_stream_id; /* atomic int32_t */
	df_shared_slot info_slot; /* df_av_info_snapshot */

	/* Subtitles */
	df_subtitle_events subtitles;
	uint32_t subtitle_stream_id;        /* atomic int32_t */
	df_shared_slot subtitle_state_slot; /* df_av_subtitle_snapshot */

	uint32_t seek_gen;  /* atomic int32_t */
	uint32_t state;     /* atomic df_av_play_state */
	uint32_t scrubbing; /* atomic bool */

	uint32_t reset_time_offset;  /* atomic bool */
	uint32_t pending_time_sync;  /* atomic bool */
	uint32_t settling;           /* atomic bool */
	uint32_t audio_eof_handled;  /* atomic bool */
	uint32_t video_eof_handled;  /* atomic bool */
	uint32_t audio_unavailable;  /* atomic bool */
	uint32_t volume;             /* atomic int32_t */
	uint32_t mute;               /* atomic bool */
	uint32_t remembers_position; /* atomic bool */

	/* Shared 64-bit timing / counter fields protected by timing_mutex (portable to x86 and x64). */
	sys_mutex timing_mutex;
	double end_time;
	double last_frame_decoded;
	double start_time;
	double last_seek;
	double time_offset;
	double audio_data_end;
	double audio_clock;
	double last_frame_time;
	uint64_t queued_seeks;

	/* Forced seek */
	sys_mutex forced_seek_mutex;
	double forced_seek;
	int32_t forced_seek_gen;
	bool forced_seek_is_correction;

	/* Presentation */
	sys_mutex presentation_mutex;
	dd_string path; /* interned */
	df_av_texture_upload_state last_texture;
	double last_present_time;
	double correction_target;
	const df_av_frame* frame; /* retained */
	uint32_t frame_gen;

	/* Resamplers */
	sys_mutex resampler_mutex;
	df_audio_resampler* playback_resampler;
	df_audio_resampler* vis_resampler;

	df_av_host host;
	df_save_media_position_fn save_media_position;
	void* save_media_position_ctx;
	df_av_wake_fn decode_wake;
	void* decode_wake_ctx;
};

static void session_release_fn(df_shared* s)
{
	df_av_session* ses = (df_av_session*)s;
	df_av_session_close(ses, false);

	if (ses->decoder != NULL)
	{
		df_av_format_decoder_destroy(ses->decoder);
		ses->decoder = NULL;
	}

	df_av_queue_free(&ses->audio_packets);
	df_av_queue_free(&ses->video_packets);
	df_av_queue_free(&ses->audio_frames);
	df_av_queue_free(&ses->video_frames);
	df_subtitle_events_free(&ses->subtitles);

	df_shared_slot_store(&ses->info_slot, NULL);
	df_shared_slot_store(&ses->subtitle_state_slot, NULL);

	if (ses->frame != NULL)
	{
		df_av_frame_release(ses->frame);
		ses->frame = NULL;
	}
	if (ses->playback_resampler != NULL)
	{
		df_audio_resampler_destroy(ses->playback_resampler);
		ses->playback_resampler = NULL;
	}
	if (ses->vis_resampler != NULL)
	{
		df_audio_resampler_destroy(ses->vis_resampler);
		ses->vis_resampler = NULL;
	}
}

df_av_session* df_av_session_create(df_av_host host, df_save_media_position_fn save_fn, void* save_ctx,
                                    df_av_wake_fn decode_wake, void* decode_wake_ctx)
{
	df_av_session* ses = (df_av_session*)df_shared_alloc(sizeof(df_av_session), DF_SHARED_AV_SESSION,
	                                                     session_release_fn);
	if (ses == NULL)
	{
		return NULL;
	}

	ses->decoder = df_av_format_decoder_create();
	if (ses->decoder == NULL)
	{
		df_shared_release(&ses->shared);
		return NULL;
	}

	df_av_visualizer_init(&ses->visualizer);
	df_av_packet_queue_init(&ses->audio_packets);
	df_av_packet_queue_init(&ses->video_packets);
	df_av_frame_queue_init(&ses->audio_frames);
	df_av_frame_queue_init(&ses->video_frames);
	df_subtitle_events_init(&ses->subtitles);

	sys_atomic_store_u32(&ses->video_stream_id, (uint32_t)-1);
	sys_atomic_store_u32(&ses->audio_stream_id, (uint32_t)-1);
	sys_atomic_store_u32(&ses->subtitle_stream_id, (uint32_t)-1);
	sys_atomic_store_u32(&ses->seek_gen, 1);
	sys_atomic_store_u32(&ses->state, (uint32_t)DF_AV_PLAY_DETACHED);
	/* An opening session can autoplay before the UI applies its volume, including offscreen mute. */
	sys_atomic_store_u32(&ses->volume, 0);
	sys_atomic_store_u32(&ses->remembers_position, 1);

	ses->last_frame_time = -1.0;
	ses->last_texture.time = -1.0;
	ses->correction_target = -1.0;
	ses->forced_seek = -1.0;

	ses->host = host;
	ses->save_media_position = save_fn;
	ses->save_media_position_ctx = save_ctx;
	ses->decode_wake = decode_wake;
	ses->decode_wake_ctx = decode_wake_ctx;

	return ses;
}

const df_av_session* df_av_session_retain(const df_av_session* ses)
{
	if (ses == NULL)
	{
		return NULL;
	}
	return (const df_av_session*)df_shared_retain(&ses->shared);
}

static df_av_session* session_retain_mutable(df_av_session* ses)
{
	(void)df_av_session_retain(ses);
	return ses;
}

void df_av_session_release(const df_av_session* ses)
{
	if (ses != NULL)
	{
		df_shared_release(&ses->shared);
	}
}

int32_t df_av_session_video_stream_id(const df_av_session* ses)
{
	return (int32_t)sys_atomic_load_u32(&ses->video_stream_id);
}

int32_t df_av_session_audio_stream_id(const df_av_session* ses)
{
	return (int32_t)sys_atomic_load_u32(&ses->audio_stream_id);
}

int32_t df_av_session_subtitle_stream_id(const df_av_session* ses)
{
	return (int32_t)sys_atomic_load_u32(&ses->subtitle_stream_id);
}

bool df_av_session_has_video(const df_av_session* ses)
{
	return sys_atomic_load_u32(&ses->has_video) != 0;
}

bool df_av_session_has_audio(const df_av_session* ses)
{
	return sys_atomic_load_u32(&ses->has_audio) != 0;
}

bool df_av_session_has_audio_clock(const df_av_session* ses)
{
	return sys_atomic_load_u32(&ses->has_audio) != 0 && sys_atomic_load_u32(&ses->audio_unavailable) == 0;
}

int32_t df_av_session_seek_generation(const df_av_session* ses)
{
	return (int32_t)sys_atomic_load_u32(&ses->seek_gen);
}

df_av_play_state df_av_session_state(const df_av_session* ses)
{
	return (df_av_play_state)sys_atomic_load_u32(&ses->state);
}

bool df_av_session_is_open(const df_av_session* ses)
{
	const df_av_play_state st = df_av_session_state(ses);
	return st == DF_AV_PLAY_PLAYING || st == DF_AV_PLAY_PAUSED;
}

bool df_av_session_is_playing(const df_av_session* ses)
{
	return df_av_session_state(ses) == DF_AV_PLAY_PLAYING;
}

bool df_av_session_visualize_audio(const df_av_session* ses)
{
	const df_file_type_ref mt = (df_file_type_ref)sys_atomic_load_uptr(&ses->mt);
	return mt != NULL && df_file_group_has_trait(mt->group, DF_FILE_TRAIT_VISUALIZE_AUDIO);
}

double df_av_session_pos(df_av_session* ses, double time_now)
{
	const bool is_scrubbing = sys_atomic_load_u32(&ses->scrubbing) != 0;
	const bool is_pending = sys_atomic_load_u32(&ses->pending_time_sync) != 0;
	const df_av_play_state st = df_av_session_state(ses);

	sys_mutex_lock_shared(&ses->timing_mutex);
	double result;
	if (is_scrubbing || is_pending)
	{
		result = ses->last_seek;
	}
	else if (st != DF_AV_PLAY_PLAYING)
	{
		result = ses->last_frame_time;
	}
	else
	{
		result = time_now - ses->time_offset;
	}
	sys_mutex_unlock_shared(&ses->timing_mutex);
	return result;
}

double df_av_session_start_time(df_av_session* ses)
{
	sys_mutex_lock_shared(&ses->timing_mutex);
	const double v = ses->start_time;
	sys_mutex_unlock_shared(&ses->timing_mutex);
	return v;
}

double df_av_session_end_time(df_av_session* ses)
{
	sys_mutex_lock_shared(&ses->timing_mutex);
	const double v = ses->end_time;
	sys_mutex_unlock_shared(&ses->timing_mutex);
	return v;
}

double df_av_session_last_frame_time(df_av_session* ses)
{
	sys_mutex_lock_shared(&ses->timing_mutex);
	const double v = ses->last_frame_time;
	sys_mutex_unlock_shared(&ses->timing_mutex);
	return v;
}

void df_av_session_raise_end_time(df_av_session* ses, double t)
{
	sys_mutex_lock_exclusive(&ses->timing_mutex);
	if (ses->end_time < t)
	{
		ses->end_time = t;
	}
	sys_mutex_unlock_exclusive(&ses->timing_mutex);
}

void df_av_session_adjust_volume(df_av_session* ses)
{
	const bool is_scrubbing = sys_atomic_load_u32(&ses->scrubbing) != 0;
	const bool is_muted = sys_atomic_load_u32(&ses->mute) != 0;
	const int32_t vol = (is_scrubbing || is_muted) ? 0 : df_setting()->media_volume;
	sys_atomic_store_u32(&ses->volume, (uint32_t)vol);
}

void df_av_session_mute(df_av_session* ses, bool x)
{
	sys_atomic_store_u32(&ses->mute, x ? 1u : 0u);
}

void df_av_session_remembers_position(df_av_session* ses, bool x)
{
	sys_atomic_store_u32(&ses->remembers_position, x ? 1u : 0u);
}

void df_av_session_set_state(df_av_session* ses, df_av_play_state new_state)
{
	if ((df_av_play_state)sys_atomic_exchange_u32(&ses->state, (uint32_t)new_state) != new_state)
	{
		df_av_host_invalidate_view(&ses->host, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_SCREEN_SAVER |
		                                           DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_MEDIA_ELEMENTS |
		                                           DF_VIEW_INVALID_COMMAND_STATE);
	}
}

void df_av_session_mark_audio_output_unavailable(df_av_session* ses, double time_now)
{
	if (sys_atomic_exchange_u32(&ses->audio_unavailable, 1u) != 0)
	{
		return;
	}
	if (sys_atomic_exchange_u32(&ses->pending_time_sync, 0u) != 0)
	{
		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->time_offset = time_now - ses->last_seek;
		sys_mutex_unlock_exclusive(&ses->timing_mutex);
	}
}

void df_av_session_request_audio_recovery_seek(df_av_session* ses, double time_now)
{
	const int32_t gen = df_av_session_seek_generation(ses);
	const double recovery_pos = df_av_session_pos(ses, time_now);
	sys_mutex_lock_exclusive(&ses->forced_seek_mutex);
	ses->forced_seek_gen = gen;
	ses->forced_seek = recovery_pos > 0.0 ? recovery_pos : 0.0;
	ses->forced_seek_is_correction = false;
	sys_mutex_unlock_exclusive(&ses->forced_seek_mutex);
}

static void session_request_settle_correction_seek(df_av_session* ses, double target)
{
	const int32_t gen = df_av_session_seek_generation(ses);
	sys_mutex_lock_exclusive(&ses->forced_seek_mutex);
	ses->forced_seek_gen = gen;
	ses->forced_seek = target > 0.0 ? target : 0.0;
	ses->forced_seek_is_correction = true;
	sys_mutex_unlock_exclusive(&ses->forced_seek_mutex);
}

bool df_av_session_process_pending_forced_seek(df_av_session* ses)
{
	double target = -1.0;
	int32_t gen = 0;
	bool is_correction = false;

	sys_mutex_lock_exclusive(&ses->forced_seek_mutex);
	target = ses->forced_seek;
	gen = ses->forced_seek_gen;
	is_correction = ses->forced_seek_is_correction;
	ses->forced_seek = -1.0;
	sys_mutex_unlock_exclusive(&ses->forced_seek_mutex);

	if (target < 0.0 || gen != df_av_session_seek_generation(ses))
	{
		return false;
	}

	if (is_correction)
	{
		sys_mutex_lock_shared(&ses->timing_mutex);
		const double last_seek = ses->last_seek;
		sys_mutex_unlock_shared(&ses->timing_mutex);
		if (!df_av_equiv(target, last_seek))
		{
			return false;
		}
	}

	df_av_session_seek(ses, target, sys_atomic_load_u32(&ses->scrubbing) != 0, true);
	return true;
}

void df_av_session_info(df_av_session* ses, df_av_media_info* out)
{
	const df_av_info_snapshot* snap = (const df_av_info_snapshot*)df_shared_slot_load(&ses->info_slot);
	if (snap == NULL)
	{
		return;
	}

	out->pixel_format = snap->info.pixel_format;
	out->video_codec = snap->info.video_codec;
	out->audio_codec = snap->info.audio_codec;
	out->audio_sample_rate = snap->info.audio_sample_rate;
	out->audio_channels = snap->info.audio_channels;
	out->bitrate = snap->info.bitrate;
	out->start = snap->info.start;
	out->end = snap->info.end;
	out->video_frame_rate = snap->info.video_frame_rate;
	out->display_dimensions = snap->info.display_dimensions;
	out->render_dimensions = snap->info.render_dimensions;
	out->display_orientation = snap->info.display_orientation;
	out->audio_sample_type = snap->info.audio_sample_type;
	out->has_audio = snap->info.has_audio;
	out->has_video = snap->info.has_video;
	out->has_multiple_audio_streams = snap->info.has_multiple_audio_streams;
	out->windows = snap->info.windows;
	if (snap->info.cover_art != NULL)
	{
		df_image_release(out->cover_art);
		out->cover_art = df_image_retain(snap->info.cover_art);
	}
	for (size_t i = 0; i < snap->info.streams.count; ++i)
	{
		const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&snap->info.streams, i);
		df_av_stream_info* dst = (df_av_stream_info*)df_array_push(&out->streams);
		if (dst != NULL)
		{
			df_av_stream_info_init(dst);
			(void)df_av_stream_info_copy(dst, s);
		}
	}
	for (size_t i = 0; i < snap->info.metadata.count; ++i)
	{
		const df_metadata_block* b = (const df_metadata_block*)df_array_at(&snap->info.metadata, i);
		df_metadata_block* dst = (df_metadata_block*)df_array_push(&out->metadata);
		if (dst != NULL)
		{
			df_metadata_block_init(dst, b->standard);
			(void)df_metadata_block_copy(dst, b);
		}
	}

	df_shared_release(&snap->shared);
}

void df_av_session_subtitles(df_av_session* ses, double time_now, df_array* out_shown)
{
	df_subtitle_events_at(&ses->subtitles, df_av_session_pos(ses, time_now), df_av_session_seek_generation(ses), false,
	                      out_shown);
}

uint64_t df_av_session_subtitles_key(df_av_session* ses, double time_now)
{
	return df_subtitle_events_shown_key(&ses->subtitles, df_av_session_pos(ses, time_now),
	                                    df_av_session_seek_generation(ses), false);
}

void df_av_session_subtitles_layout(df_av_session* ses, ld_size video)
{
	df_subtitle_events_set_layout(&ses->subtitles, video);
}

bool df_av_session_subtitle_info(df_av_session* ses, df_subtitle_state* out)
{
	const df_av_subtitle_snapshot* snap = (const df_av_subtitle_snapshot*)df_shared_slot_load(
		&ses->subtitle_state_slot);
	if (snap == NULL)
	{
		return false;
	}

	out->choice = snap->state.choice;
	(void)df_array_copy(&out->offers, &snap->state.offers);
	df_shared_release(&snap->shared);
	return true;
}

/* Caller must hold decoder_rw exclusively; only open() does. */
static void session_open_subtitles(df_av_session* ses, const df_subtitle_request* request)
{
	const ld_size empty_video = {0, 0};
	df_subtitle_events_reset(&ses->subtitles, NULL, empty_video);
	sys_atomic_store_u32(&ses->subtitle_stream_id, (uint32_t)-1);
	df_shared_slot_store(&ses->subtitle_state_slot, NULL);

	if (!df_av_format_decoder_has_video(ses->decoder))
	{
		return;
	}

	const ld_size video = df_av_format_decoder_video_information(ses->decoder).display_dimensions;
	df_array offers;
	df_array_init(&offers, sizeof(df_subtitle_offer));
	dd_string audio_language = df_string_empty();

	for (size_t i = 0; i < ses->decoder->streams.count; ++i)
	{
		const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&ses->decoder->streams, i);
		if (s->type == DF_AV_STREAM_SUBTITLE)
		{
			df_subtitle_offer* offer = (df_subtitle_offer*)df_array_push(&offers);
			if (offer != NULL)
			{
				offer->choice.stream = s->index;
				offer->choice.sidecar = df_string_empty();
				offer->language = s->language;
				offer->title = s->title;
				offer->forced = s->is_forced;
			}
		}
		else if (s->type == DF_AV_STREAM_AUDIO && s->is_playing)
		{
			audio_language = s->language;
		}
	}

	if (request != NULL && request->sidecars.count > 0)
	{
		(void)df_array_append(&offers, df_array_bytes(&request->sidecars));
	}

	const df_subtitle_mode mode = request != NULL ? request->mode : DF_SUBTITLE_MODE_OFF;
	const dd_string lang = request != NULL ? request->language : df_string_empty();
	const df_subtitle_choice choice = (request != NULL && request->has_chosen)
	                                      ? request->chosen
	                                      : df_choose_subtitles(&offers, mode, lang, audio_language);

	if (choice.stream >= 0 && df_av_format_decoder_open_subtitle_stream(ses->decoder, choice.stream))
	{
		sys_atomic_store_u32(&ses->subtitle_stream_id, (uint32_t)choice.stream);
		df_subtitle_events_reset(&ses->subtitles, df_av_format_decoder_subtitle_script_info(ses->decoder), video);
	}
	else if (choice.sidecar.len > 0)
	{
		/* Read whole here, on the player's thread: a sidecar is small, and its events are all needed again
		   after a seek back. */
		df_subtitle_file file;
		df_subtitle_file_init(&file);
		df_decode_subtitle_file(choice.sidecar, &file);
		df_subtitle_events_reset(&ses->subtitles, &file.script, video);
		df_subtitle_events_add_all(&ses->subtitles, &file.events);
		df_subtitle_file_free(&file);
	}

	df_av_subtitle_snapshot* snap = (df_av_subtitle_snapshot*)df_shared_alloc(sizeof(df_av_subtitle_snapshot),
	                                                                          DF_SHARED_AV_SUBTITLE_SNAPSHOT,
	                                                                          subtitle_snapshot_release);
	if (snap != NULL)
	{
		df_array_init(&snap->state.offers, sizeof(df_subtitle_offer));
		(void)df_array_copy(&snap->state.offers, &offers);
		snap->state.choice = choice;
		df_shared_slot_store(&ses->subtitle_state_slot, &snap->shared);
		df_shared_release(&snap->shared);
	}

	df_array_free(&offers);
}

static void session_create_resampler(df_av_session* ses)
{
	sys_mutex_lock_exclusive(&ses->resampler_mutex);
	if (ses->playback_resampler == NULL)
	{
		ses->playback_resampler = df_av_format_decoder_make_audio_resampler(ses->decoder);
	}
	if (ses->vis_resampler == NULL)
	{
		ses->vis_resampler = df_av_format_decoder_make_audio_resampler(ses->decoder);
	}
	sys_mutex_unlock_exclusive(&ses->resampler_mutex);
}

static bool session_open(df_av_session* ses, dd_string path, df_file_type_ref file_type, double starting_position,
                         bool auto_play, int32_t video_track, int32_t audio_track, bool can_use_hw,
                         bool use_last_played_pos, bool can_use_threads, bool video_only, sys_file* owned_file,
                         const dd_file_reader* optional_reader, struct df_rendered_audio_stream* rendered_stream,
                         const df_subtitle_request* subtitles)
{
	LD_CHECK(df_av_session_state(ses) == DF_AV_PLAY_DETACHED);

	sys_mutex_lock_exclusive(&ses->decoder_rw);

	bool result = false;
	if (rendered_stream != NULL)
	{
		const dd_file_reader r = df_rendered_audio_stream_reader(rendered_stream);
		result = df_av_format_decoder_open_reader(ses->decoder, r, rendered_stream, path, DF_MEDIA_INTENT_PLAYBACK);
	}
	else if (owned_file != NULL && owned_file->native != 0)
	{
		result = df_av_format_decoder_open_owned_file(ses->decoder, owned_file, path, DF_MEDIA_INTENT_PLAYBACK);
	}
	else if (optional_reader != NULL && optional_reader->read_at != NULL)
	{
		result = df_av_format_decoder_open_reader(ses->decoder, *optional_reader, NULL, path, DF_MEDIA_INTENT_PLAYBACK);
	}
	else
	{
		result = df_av_format_decoder_open_path(ses->decoder, path, DF_MEDIA_INTENT_PLAYBACK);
	}

	if (result)
	{
		df_av_format_decoder_init_streams(ses->decoder, video_track, audio_track, can_use_hw, video_only,
		                                  can_use_threads);
		if (!video_only)
		{
			session_open_subtitles(ses, subtitles);
		}

		const bool has_video = df_av_format_decoder_has_video(ses->decoder);
		const bool has_audio = df_av_format_decoder_has_audio(ses->decoder);
		sys_atomic_store_u32(&ses->has_video, has_video ? 1u : 0u);
		sys_atomic_store_u32(&ses->has_audio, has_audio ? 1u : 0u);
		sys_atomic_store_u32(&ses->video_stream_id, (uint32_t)df_av_format_decoder_video_stream_id(ses->decoder));
		sys_atomic_store_u32(&ses->audio_stream_id, (uint32_t)df_av_format_decoder_audio_stream_id(ses->decoder));

		df_av_info_snapshot* info_snap = (df_av_info_snapshot*)df_shared_alloc(sizeof(df_av_info_snapshot),
		                                                                       DF_SHARED_AV_INFO_SNAPSHOT,
		                                                                       info_snapshot_release);
		if (info_snap != NULL)
		{
			df_av_media_info_init(&info_snap->info);
			df_av_format_decoder_info(ses->decoder, &info_snap->info);
			df_shared_slot_store(&ses->info_slot, &info_snap->shared);
			df_shared_release(&info_snap->shared);
		}

		const double start_time = df_av_format_decoder_start_time(ses->decoder);
		const double end_time = df_av_format_decoder_end_time(ses->decoder);

		sys_mutex_lock_exclusive(&ses->presentation_mutex);
		if (ses->frame != NULL)
		{
			df_av_frame_release(ses->frame);
			ses->frame = NULL;
		}
		ses->path = df_intern(path);
		sys_mutex_unlock_exclusive(&ses->presentation_mutex);

		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->end_time = end_time;
		ses->last_frame_time = 0.0;
		ses->last_seek = 0.0;
		ses->start_time = start_time;
		ses->time_offset = df_av_now();
		sys_mutex_unlock_exclusive(&ses->timing_mutex);

		sys_atomic_store_uptr(&ses->mt, (uintptr_t)file_type);
		sys_atomic_store_u32(&ses->scrubbing, 0u);
		sys_atomic_store_u32(&ses->state, (uint32_t)(auto_play ? DF_AV_PLAY_PLAYING : DF_AV_PLAY_PAUSED));
		sys_atomic_store_u32(&ses->pending_time_sync, 1u);
		sys_atomic_store_u32(&ses->reset_time_offset, !has_audio ? 1u : 0u);
		sys_atomic_store_u32(&ses->settling, 1u);
		sys_atomic_store_u32(&ses->audio_eof_handled, 0u);
		sys_atomic_store_u32(&ses->video_eof_handled, 0u);
		sys_atomic_store_u32(&ses->audio_unavailable, 0u);
		sys_atomic_store_u32(&ses->seek_gen, 1u);

		sys_mutex_lock_exclusive(&ses->resampler_mutex);
		if (ses->playback_resampler != NULL)
		{
			df_audio_resampler_destroy(ses->playback_resampler);
			ses->playback_resampler = NULL;
		}
		if (ses->vis_resampler != NULL)
		{
			df_audio_resampler_destroy(ses->vis_resampler);
			ses->vis_resampler = NULL;
		}
		sys_mutex_unlock_exclusive(&ses->resampler_mutex);

		session_create_resampler(ses);

		if (use_last_played_pos && df_should_resume_at(start_time, end_time, starting_position))
		{
			(void)df_av_format_decoder_seek(ses->decoder, starting_position);
			sys_mutex_lock_exclusive(&ses->timing_mutex);
			ses->last_seek = starting_position;
			sys_mutex_unlock_exclusive(&ses->timing_mutex);
		}
	}

	df_av_queue_clear(&ses->video_packets);
	df_av_queue_clear(&ses->audio_packets);
	df_av_queue_clear(&ses->video_frames);
	df_av_queue_clear(&ses->audio_frames);

	sys_mutex_unlock_exclusive(&ses->decoder_rw);
	return result;
}

bool df_av_session_open(df_av_session* ses, dd_string path, df_file_type_ref file_type, double starting_position,
                        bool auto_play, int32_t video_track, int32_t audio_track, bool can_use_hw,
                        bool use_last_played_pos, bool can_use_threads, bool video_only,
                        const dd_file_reader* optional_reader, struct df_rendered_audio_stream* rendered_stream,
                        const df_subtitle_request* subtitles)
{
	return session_open(ses, path, file_type, starting_position, auto_play, video_track, audio_track, can_use_hw,
	                    use_last_played_pos, can_use_threads, video_only, NULL, optional_reader, rendered_stream,
	                    subtitles);
}

void df_av_session_close(df_av_session* ses, bool save_position)
{
	const bool is_sync = sys_atomic_load_u32(&ses->scrubbing) != 0 || sys_atomic_load_u32(&ses->pending_time_sync) != 0;
	sys_mutex_lock_shared(&ses->timing_mutex);
	const double position = df_position_to_save(is_sync, ses->last_seek, ses->last_frame_time);
	sys_mutex_unlock_shared(&ses->timing_mutex);

	const df_av_play_state previous = (df_av_play_state)sys_atomic_exchange_u32(&ses->state,
	                                                                            (uint32_t)DF_AV_PLAY_CLOSED);
	if (previous == DF_AV_PLAY_CLOSED)
	{
		return;
	}

	if (previous != DF_AV_PLAY_DETACHED)
	{
		df_av_host_invalidate_view(&ses->host, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_SCREEN_SAVER |
		                                           DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_MEDIA_ELEMENTS |
		                                           DF_VIEW_INVALID_COMMAND_STATE);
	}

	sys_mutex_lock_exclusive(&ses->decoder_rw);

	sys_mutex_lock_exclusive(&ses->presentation_mutex);
	const dd_string path = ses->path;
	ses->path = df_string_empty();
	if (ses->frame != NULL)
	{
		df_av_frame_release(ses->frame);
		ses->frame = NULL;
	}
	sys_mutex_unlock_exclusive(&ses->presentation_mutex);

	sys_atomic_store_uptr(&ses->mt, 0);

	if (save_position && sys_atomic_load_u32(&ses->remembers_position) != 0 && path.len > 0 &&
	    ses->save_media_position != NULL)
	{
		ses->save_media_position(ses->save_media_position_ctx, path, position);
	}

	if (ses->decoder != NULL)
	{
		df_av_format_decoder_close(ses->decoder);
	}

	df_av_queue_clear(&ses->audio_packets);
	df_av_queue_clear(&ses->video_packets);
	df_av_queue_clear(&ses->video_frames);
	df_av_queue_clear(&ses->audio_frames);

	sys_mutex_lock_exclusive(&ses->timing_mutex);
	ses->end_time = 0.0;
	ses->last_frame_decoded = 0.0;
	ses->start_time = 0.0;
	sys_mutex_unlock_exclusive(&ses->timing_mutex);

	sys_mutex_lock_exclusive(&ses->resampler_mutex);
	if (ses->playback_resampler != NULL)
	{
		df_audio_resampler_destroy(ses->playback_resampler);
		ses->playback_resampler = NULL;
	}
	if (ses->vis_resampler != NULL)
	{
		df_audio_resampler_destroy(ses->vis_resampler);
		ses->vis_resampler = NULL;
	}
	sys_mutex_unlock_exclusive(&ses->resampler_mutex);

	sys_mutex_unlock_exclusive(&ses->decoder_rw);
}

void df_av_session_seek(df_av_session* ses, double pos, bool scrubbing, bool force)
{
	const bool was_scrubbing = sys_atomic_exchange_u32(&ses->scrubbing, scrubbing ? 1u : 0u) != 0;
	const bool pending = sys_atomic_load_u32(&ses->pending_time_sync) != 0;

	sys_mutex_lock_shared(&ses->timing_mutex);
	const double last_seek = ses->last_seek;
	sys_mutex_unlock_shared(&ses->timing_mutex);

	if (df_should_coalesce_seek_request(last_seek, pos, pending, was_scrubbing, scrubbing, force))
	{
		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->last_seek = pos;
		sys_mutex_unlock_exclusive(&ses->timing_mutex);
		return;
	}

	sys_mutex_lock_shared(&ses->decoder_rw);

	if (df_av_format_decoder_seek(ses->decoder, pos))
	{
		df_av_queue_clear(&ses->video_packets);
		df_av_queue_clear(&ses->audio_packets);
		df_av_queue_clear(&ses->video_frames);
		df_av_queue_clear(&ses->audio_frames);

		if (df_av_format_decoder_has_video(ses->decoder))
		{
			df_av_packet* packet = df_av_packet_create();
			if (packet != NULL)
			{
				df_av_packet_set_stream_index(packet, df_av_format_decoder_video_stream_id(ses->decoder));
				(void)df_av_queue_push_packet(&ses->video_packets, packet);
				df_av_packet_release(packet);
			}
		}

		if (df_av_format_decoder_has_audio(ses->decoder))
		{
			df_av_packet* packet = df_av_packet_create();
			if (packet != NULL)
			{
				df_av_packet_set_stream_index(packet, df_av_format_decoder_audio_stream_id(ses->decoder));
				(void)df_av_queue_push_packet(&ses->audio_packets, packet);
				df_av_packet_release(packet);
			}
		}

		const int32_t new_gen = (int32_t)(sys_atomic_add_u32(&ses->seek_gen, 1u) + 1u);
		df_av_format_decoder_flush_subtitles(ses->decoder);
		df_subtitle_events_drop_older_than(&ses->subtitles, new_gen);

		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->last_seek = pos;
		sys_mutex_unlock_exclusive(&ses->timing_mutex);

		sys_atomic_store_u32(&ses->pending_time_sync, 1u);
		sys_atomic_store_u32(&ses->reset_time_offset, !df_av_format_decoder_has_audio(ses->decoder) ? 1u : 0u);
		sys_atomic_store_u32(&ses->settling, 1u);
		sys_atomic_store_u32(&ses->audio_eof_handled, 0u);
		sys_atomic_store_u32(&ses->video_eof_handled, 0u);
	}

	sys_mutex_unlock_shared(&ses->decoder_rw);
}

static bool session_can_drop_late_video_frames(const df_av_session* ses)
{
	return df_av_session_is_playing(ses) && sys_atomic_load_u32(&ses->scrubbing) == 0 &&
	       (sys_atomic_load_u32(&ses->settling) == 0 || df_av_session_has_audio_clock(ses)) &&
	       sys_atomic_load_u32(&ses->pending_time_sync) == 0 && sys_atomic_load_u32(&ses->reset_time_offset) == 0;
}

static void session_drop_late_video_frames(df_av_session* ses, double time)
{
	sys_mutex_lock_exclusive(&ses->presentation_mutex);
	df_av_queue* q = &ses->video_frames;
	const int32_t generation = df_av_session_seek_generation(ses);
	for (;;)
	{
		const df_av_frame* dropped = NULL;
		sys_mutex_lock_exclusive(&q->mutex);
		if (q->items.count > 1)
		{
			const df_av_frame* first = *(const df_av_frame**)df_array_at(&q->items, 0);
			const df_av_frame* next = *(const df_av_frame**)df_array_at(&q->items, 1);
			if (df_av_frame_seek_gen(first) == generation && df_av_frame_seek_gen(next) == generation &&
			    !df_av_frame_is_eof(first) && !df_av_frame_is_eof(next) && df_av_frame_time(next) <= time)
			{
				dropped = first;
				df_array_remove(&q->items, 0);
				const size_t bytes = df_av_frame_queued_bytes(first);
				q->bytes -= bytes < q->bytes ? bytes : q->bytes;
			}
		}
		sys_mutex_unlock_exclusive(&q->mutex);
		if (dropped == NULL)
		{
			break;
		}
		df_av_frame_release(dropped);
	}
	sys_mutex_unlock_exclusive(&ses->presentation_mutex);
}

static uint32_t session_video_wait_ms(df_av_session* ses, uint32_t fallback)
{
	if (!session_can_drop_late_video_frames(ses) || df_av_queue_is_empty(&ses->video_packets))
	{
		return fallback;
	}
	df_av_queue* q = &ses->video_frames;
	double next_time = 0.0;
	bool due = false;
	const int32_t generation = df_av_session_seek_generation(ses);
	sys_mutex_lock_shared(&q->mutex);
	if (q->items.count > 1)
	{
		const df_av_frame* next = *(const df_av_frame**)df_array_at(&q->items, 1);
		due = df_av_frame_seek_gen(next) == generation && !df_av_frame_is_eof(next);
		next_time = df_av_frame_time(next);
	}
	sys_mutex_unlock_shared(&q->mutex);
	if (due)
	{
		const double delay = (next_time - df_av_session_pos(ses, df_av_now())) * 1000.0;
		if (delay <= 1.0)
		{
			return 1;
		}
		if (delay < (double)fallback)
		{
			return (uint32_t)ceil(delay);
		}
	}
	return fallback;
}

bool df_av_session_process_video(df_av_session* ses, df_av_wake_fn wake_reader, void* wake_ctx, int32_t max_packets)
{
	if (!df_av_session_has_video(ses))
	{
		return false;
	}

	int32_t decoded = 0;
	bool asked_for_packets = false;
	bool work_left = false;

	while (!df_av_queue_is_empty(&ses->video_packets))
	{
		if (df_av_session_state(ses) == DF_AV_PLAY_CLOSED || df_av_is_closing())
		{
			break;
		}

		if (session_can_drop_late_video_frames(ses))
		{
			/* Keep the last picture reached by the clock, but do not let older queued pictures throttle decoding
			   to the UI's refresh rate. A 4K queue can hold only three pictures. */
			session_drop_late_video_frames(ses, df_av_session_pos(ses, df_av_now()));
		}
		if (!df_av_queue_should_receive(&ses->video_frames))
		{
			break;
		}

		if (decoded >= max_packets)
		{
			work_left = true;
			break;
		}

		/* While playing, pictures already late leave the decoder before they are copied or converted, so a decode
		   that falls behind catches up rather than showing every picture late. */
		double deadline = NAN;
		if (session_can_drop_late_video_frames(ses))
		{
			deadline = df_av_session_pos(ses, df_av_now());
		}
		sys_mutex_lock_shared(&ses->decoder_rw);
		df_av_format_decoder_set_video_deadline(ses->decoder, deadline, df_av_session_seek_generation(ses));
		df_av_format_decoder_receive_frames(ses->decoder, &ses->video_packets, &ses->video_frames);
		sys_mutex_unlock_shared(&ses->decoder_rw);

		++decoded;

		if (!asked_for_packets && df_av_queue_should_receive(&ses->video_packets))
		{
			if (wake_reader != NULL)
			{
				wake_reader(wake_ctx);
			}
			asked_for_packets = true;
		}
	}

	if (!asked_for_packets && df_av_queue_should_receive(&ses->video_packets))
	{
		if (wake_reader != NULL)
		{
			wake_reader(wake_ctx);
		}
	}

	return work_left;
}

void df_av_session_process_audio(df_av_session* ses, df_audio_buffer* playback_buffer, df_audio_buffer* vis_buffer,
                                 df_av_wake_fn wake_reader, void* wake_ctx)
{
	int32_t loop_iteration = 0;
	if (!df_av_session_has_audio(ses))
	{
		return;
	}

	while (df_av_queue_should_receive(&ses->audio_frames) || df_audio_buffer_should_fill(playback_buffer) ||
	       df_av_session_seek_generation(ses) != df_audio_buffer_generation(playback_buffer))
	{
		if (df_av_queue_should_receive(&ses->audio_frames))
		{
			sys_mutex_lock_shared(&ses->decoder_rw);
			df_av_format_decoder_receive_frames(ses->decoder, &ses->audio_packets, &ses->audio_frames);
			sys_mutex_unlock_shared(&ses->decoder_rw);
		}

		const int32_t seek_gen = df_av_session_seek_generation(ses);
		if (df_audio_buffer_should_fill(playback_buffer) || seek_gen != df_audio_buffer_generation(playback_buffer))
		{
			const df_av_frame* frame = NULL;
			if (df_av_queue_pop_frame(&ses->audio_frames, &frame))
			{
				const int32_t sv = df_av_frame_seek_gen(frame);
				const bool is_current = sv == df_av_session_seek_generation(ses);
				const bool eof = df_av_frame_is_eof(frame);

				if (is_current && eof)
				{
					if (sys_atomic_load_u32(&ses->audio_eof_handled) == 0)
					{
						sys_mutex_lock_exclusive(&ses->resampler_mutex);
						if (ses->playback_resampler != NULL)
						{
							df_audio_resampler_drain(ses->playback_resampler, playback_buffer,
							                         df_av_session_seek_generation(ses));
						}
						if (ses->vis_resampler != NULL)
						{
							df_audio_resampler_drain(ses->vis_resampler, vis_buffer,
							                         df_av_session_seek_generation(ses));
						}
						sys_mutex_unlock_exclusive(&ses->resampler_mutex);

						sys_mutex_lock_exclusive(&ses->timing_mutex);
						ses->audio_data_end = df_audio_buffer_end_time(playback_buffer);
						sys_mutex_unlock_exclusive(&ses->timing_mutex);

						df_audio_buffer_apply_fade_out(playback_buffer, 0.005);
						df_audio_buffer_append_blank_second(playback_buffer);
						df_audio_buffer_append_blank_second(vis_buffer);

						sys_atomic_store_u32(&ses->audio_eof_handled, 1u);
					}
				}
				else if (is_current)
				{
					const bool epoch_started = df_audio_buffer_generation(playback_buffer) == sv;
					const double frame_end = df_av_frame_time(frame) + df_av_audio_frame_duration(frame);

					sys_mutex_lock_shared(&ses->timing_mutex);
					const double last_seek = ses->last_seek;
					sys_mutex_unlock_shared(&ses->timing_mutex);

					const bool before_target = !epoch_started && frame_end <= last_seek;

					sys_mutex_lock_exclusive(&ses->resampler_mutex);
					df_audio_resampler* pr = ses->playback_resampler;
					df_audio_resampler* vr = ses->vis_resampler;

					if (pr != NULL && vr != NULL && !before_target)
					{
						if (sv != df_audio_buffer_generation(playback_buffer))
						{
							df_audio_resampler_flush(pr);
							df_audio_resampler_flush(vr);
						}

						const int32_t raw_vol = (int32_t)sys_atomic_load_u32(&ses->volume);
						const int32_t boost = df_clamp_i32(raw_vol, 1000, DF_MEDIA_VOLUME_BOOST);
						df_audio_resampler_set_gain(pr, 1.0 + (double)(boost - 1000) / 1000.0 *
						                                          (DF_MEDIA_VOLUME_BOOST_GAIN - 1.0));

						df_audio_resampler_resample_frame(pr, frame, playback_buffer);

						if (df_av_session_visualize_audio(ses))
						{
							df_audio_resampler_resample_frame(vr, frame, vis_buffer);
						}
					}
					sys_mutex_unlock_exclusive(&ses->resampler_mutex);

					df_av_session_raise_end_time(ses, df_audio_buffer_end_time(playback_buffer));
				}

				df_av_frame_release(frame);
			}
		}

		if (df_av_queue_should_receive(&ses->audio_packets))
		{
			if (wake_reader != NULL)
			{
				wake_reader(wake_ctx);
			}
			break;
		}

		if (df_av_session_state(ses) == DF_AV_PLAY_CLOSED || df_av_is_closing() ||
		    ++loop_iteration > DF_AV_MAX_LOOP_ITERATION)
		{
			break;
		}
	}
}

void df_av_session_discard_audio_while_output_unavailable(df_av_session* ses, df_av_wake_fn wake_reader, void* wake_ctx)
{
	int32_t loop_iteration = 0;

	if (df_should_drain_audio_while_output_unavailable(df_av_session_has_audio(ses), false))
	{
		while (df_av_queue_should_receive(&ses->audio_frames))
		{
			sys_mutex_lock_shared(&ses->decoder_rw);
			df_av_format_decoder_receive_frames(ses->decoder, &ses->audio_packets, &ses->audio_frames);
			sys_mutex_unlock_shared(&ses->decoder_rw);

			const df_av_frame* frame = NULL;
			while (df_av_queue_pop_frame(&ses->audio_frames, &frame))
			{
				const bool is_current = df_av_frame_seek_gen(frame) == df_av_session_seek_generation(ses);
				if (is_current && df_av_frame_is_eof(frame))
				{
					sys_atomic_store_u32(&ses->audio_eof_handled, 1u);
				}
				df_av_frame_release(frame);
			}

			if (df_av_queue_should_receive(&ses->audio_packets) && wake_reader != NULL)
			{
				wake_reader(wake_ctx);
			}

			if (df_av_session_state(ses) == DF_AV_PLAY_CLOSED || df_av_is_closing() ||
			    ++loop_iteration > DF_AV_MAX_LOOP_ITERATION)
			{
				break;
			}
		}
	}
}

void df_av_session_process_io(df_av_session* ses, df_av_wake_fn wake_video, void* video_ctx, df_av_wake_fn wake_audio,
                              void* audio_ctx)
{
	const bool has_audio = df_av_session_has_audio(ses);
	const bool has_video = df_av_session_has_video(ses);
	const int32_t video_stream = df_av_session_video_stream_id(ses);
	const int32_t audio_stream = df_av_session_audio_stream_id(ses);
	const int32_t subtitle_stream = df_av_session_subtitle_stream_id(ses);
	int32_t loop_iteration = 0;

	while ((has_audio && df_av_queue_should_receive(&ses->audio_packets)) ||
	       (has_video && df_av_queue_should_receive(&ses->video_packets)))
	{
		if ((has_video && df_av_queue_is_full(&ses->video_packets)) ||
		    (has_audio && df_av_queue_is_full(&ses->audio_packets)))
		{
			break;
		}

		sys_mutex_lock_shared(&ses->decoder_rw);
		df_av_packet* packet = df_av_format_decoder_read_packet(ses->decoder);

		if (packet != NULL)
		{
			const int32_t seek_gen = df_av_session_seek_generation(ses);

			if (df_av_packet_is_eof(packet))
			{
				if (has_video)
				{
					df_av_packet* vp = df_av_packet_create();
					if (vp != NULL)
					{
						df_av_packet_set_eof(vp, true);
						df_av_packet_set_seek_ver(vp, seek_gen);
						df_av_packet_set_stream_index(vp, video_stream);
						(void)df_av_queue_push_packet(&ses->video_packets, vp);
						df_av_packet_release(vp);
					}
				}

				if (has_audio)
				{
					df_av_packet* ap = df_av_packet_create();
					if (ap != NULL)
					{
						df_av_packet_set_eof(ap, true);
						df_av_packet_set_seek_ver(ap, seek_gen);
						df_av_packet_set_stream_index(ap, audio_stream);
						(void)df_av_queue_push_packet(&ses->audio_packets, ap);
						df_av_packet_release(ap);
					}
				}

				df_av_packet_release(packet);
				sys_mutex_unlock_shared(&ses->decoder_rw);

				if (wake_audio != NULL)
				{
					wake_audio(audio_ctx);
				}
				if (wake_video != NULL)
				{
					wake_video(video_ctx);
				}
				break;
			}

			const int32_t si = df_av_packet_stream_index(packet);
			if (has_video && si == video_stream)
			{
				df_av_packet_set_seek_ver(packet, seek_gen);
				(void)df_av_queue_push_packet(&ses->video_packets, packet);
				if (wake_video != NULL)
				{
					wake_video(video_ctx);
				}
			}
			else if (has_audio && si == audio_stream)
			{
				df_av_packet_set_seek_ver(packet, seek_gen);
				(void)df_av_queue_push_packet(&ses->audio_packets, packet);
				if (wake_audio != NULL)
				{
					wake_audio(audio_ctx);
				}
			}
			else if (subtitle_stream >= 0 && si == subtitle_stream)
			{
				df_array events;
				df_array_init(&events, sizeof(df_subtitle_event));
				df_av_format_decoder_decode_subtitle(ses->decoder, packet, seek_gen, &events);
				for (size_t i = 0; i < events.count; ++i)
				{
					df_subtitle_event* e = (df_subtitle_event*)df_array_at(&events, i);
					if (!e->has_text && e->images.count == 0)
					{
						df_subtitle_events_end_open(&ses->subtitles, e->start);
						df_subtitle_event_free(e);
					}
					else
					{
						df_subtitle_events_add(&ses->subtitles, e);
					}
				}
				df_array_free(&events);
			}

			df_av_packet_release(packet);
			sys_mutex_unlock_shared(&ses->decoder_rw);
		}
		else
		{
			sys_mutex_unlock_shared(&ses->decoder_rw);
			break;
		}

		if (df_av_session_state(ses) == DF_AV_PLAY_CLOSED || df_av_is_closing() ||
		    ++loop_iteration > DF_AV_MAX_LOOP_ITERATION)
		{
			break;
		}
	}

	df_subtitle_events_prepare(&ses->subtitles, df_av_session_pos(ses, df_av_now()));
}

bool df_av_session_has_ended(df_av_session* ses, double time_now)
{
	if (!df_av_session_is_playing(ses))
	{
		return false;
	}

	const double p = df_av_session_pos(ses, time_now);
	sys_mutex_lock_shared(&ses->timing_mutex);
	const double end_time = ses->end_time;
	const double audio_clock = ses->audio_clock;
	const double audio_data_end = ses->audio_data_end;
	sys_mutex_unlock_shared(&ses->timing_mutex);

	const bool audio_clock_active = df_av_session_has_audio_clock(ses);
	const bool audio_eof = sys_atomic_load_u32(&ses->audio_eof_handled) != 0;

	if (audio_clock_active && !audio_eof)
	{
		return p >= end_time + 2.0;
	}

	if (audio_clock_active)
	{
		const bool audio_played_out = audio_clock >= audio_data_end;
		const bool media_played_out = p >= end_time;
		return (audio_played_out && media_played_out) || p >= end_time + 2.0;
	}

	if (df_av_session_has_video(ses))
	{
		const bool video_eof = sys_atomic_load_u32(&ses->video_eof_handled) != 0;
		return (p >= end_time && video_eof) || p >= end_time + 2.0;
	}

	return p >= end_time;
}

static double session_video_frame_interval(df_av_session* ses)
{
	double rate = 0.0;
	const df_av_info_snapshot* snap = (const df_av_info_snapshot*)df_shared_slot_load(&ses->info_slot);
	if (snap != NULL)
	{
		rate = snap->info.video_frame_rate;
		df_shared_release(&snap->shared);
	}
	return rate > 0.0 ? 1.0 / rate : 1.0 / 25.0;
}

static const df_av_frame* session_video_queue_front(df_av_queue* q)
{
	const df_av_frame* front = NULL;
	sys_mutex_lock_shared(&q->mutex);
	if (q->items.count > 0)
	{
		const df_av_frame** p = (const df_av_frame**)df_array_at(&q->items, 0);
		front = df_av_frame_retain(*p);
	}
	sys_mutex_unlock_shared(&q->mutex);
	return front;
}

bool df_av_session_update_for_present(df_av_session* ses, double time_now, df_av_visualizer_frame* spectrum)
{
	sys_mutex_lock_exclusive(&ses->presentation_mutex);

	const bool audio_clock = df_av_session_has_audio_clock(ses);
	const bool is_playing_state = df_av_session_state(ses) == DF_AV_PLAY_PLAYING;

	if (!audio_clock && !df_av_session_has_video(ses) && is_playing_state && ses->last_present_time > 0.0)
	{
		const double elapsed = time_now - ses->last_present_time;
		if (elapsed > DF_AV_PRESENT_STALL_SECONDS || elapsed < 0.0)
		{
			sys_mutex_lock_exclusive(&ses->timing_mutex);
			ses->time_offset += elapsed;
			sys_mutex_unlock_exclusive(&ses->timing_mutex);
		}
	}

	ses->last_present_time = time_now;

	if (is_playing_state && !audio_clock && sys_atomic_load_u32(&ses->reset_time_offset) == 0 &&
	    sys_atomic_load_u32(&ses->pending_time_sync) != 0)
	{
		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->time_offset = time_now - ses->last_seek;
		sys_mutex_unlock_exclusive(&ses->timing_mutex);
		sys_atomic_store_u32(&ses->pending_time_sync, 0u);
	}

	bool result = false;
	const double time = df_av_session_pos(ses, time_now);

	if (df_av_session_visualize_audio(ses))
	{
		result = df_av_visualizer_step(&ses->visualizer, time);
		if (!df_av_session_has_video(ses))
		{
			sys_mutex_lock_exclusive(&ses->timing_mutex);
			ses->last_frame_time = time;
			sys_mutex_unlock_exclusive(&ses->timing_mutex);
		}
	}
	if (spectrum != NULL)
	{
		*spectrum = ses->visualizer.current;
	}

	const df_av_frame* f = NULL;
	bool frame_popped = false;
	bool taken = false;
	const int32_t seek_gen = df_av_session_seek_generation(ses);

	for (;;)
	{
		const df_av_frame* front = session_video_queue_front(&ses->video_frames);
		if (front == NULL)
		{
			break;
		}

		const df_video_queue_front_action action = df_classify_video_queue_front(df_av_frame_seek_gen(front), seek_gen,
		                                                                         df_av_frame_is_eof(front));
		df_av_frame_release(front);

		if (action == DF_VIDEO_QUEUE_PRESENT)
		{
			break;
		}
		if (action == DF_VIDEO_QUEUE_MARK_EOF)
		{
			sys_atomic_store_u32(&ses->video_eof_handled, 1u);
		}

		const df_av_frame* discarded = NULL;
		if (!df_av_queue_pop_frame(&ses->video_frames, &discarded))
		{
			break;
		}
		taken = true;
		df_av_frame_release(discarded);
	}

	const bool seek_ver_invalid = (ses->frame == NULL) || (df_av_frame_seek_gen(ses->frame) != seek_gen);
	const double current_ft = ses->frame != NULL ? df_av_frame_time(ses->frame) : 0.0;
	const bool is_scrubbing = sys_atomic_load_u32(&ses->scrubbing) != 0;
	const bool is_settling = sys_atomic_load_u32(&ses->settling) != 0;
	const bool settling = is_scrubbing || (is_settling && !audio_clock);

	if (seek_ver_invalid)
	{
		if (df_av_queue_pop_frame(&ses->video_frames, &f))
		{
			frame_popped = true;
			taken = true;
		}
	}

	if (settling)
	{
		double best_ft = frame_popped ? df_av_frame_time(f) : current_ft;
		bool has_best = !seek_ver_invalid || (frame_popped && !df_av_frame_is_empty(f));
		bool reached = false;

		while (!df_av_queue_is_empty(&ses->video_frames))
		{
			const double front_time = df_av_queue_front_time(&ses->video_frames);

			if (has_best && df_av_time_distance(best_ft, time) <= df_av_time_distance(front_time, time) &&
			    !df_av_equiv(best_ft, front_time))
			{
				reached = true;
				break;
			}

			const df_av_frame* next = NULL;
			if (!df_av_queue_pop_frame(&ses->video_frames, &next))
			{
				break;
			}
			taken = true;

			const df_video_queue_front_action next_action = df_classify_video_queue_front(df_av_frame_seek_gen(next),
			                                                                              seek_gen,
			                                                                              df_av_frame_is_eof(next));

			if (next_action == DF_VIDEO_QUEUE_MARK_EOF)
			{
				df_av_frame_release(next);
				reached = true;
				break;
			}

			if (next_action == DF_VIDEO_QUEUE_DISCARD)
			{
				df_av_frame_release(next);
				continue;
			}

			if (!df_av_frame_is_empty(next))
			{
				if (f != NULL)
				{
					df_av_frame_release(f);
				}
				f = next;
				best_ft = df_av_frame_time(f);
				has_best = true;
				frame_popped = true;
			}
			else
			{
				df_av_frame_release(next);
			}
		}

		if (df_should_finish_video_settle(has_best, reached, best_ft, time,
		                                  sys_atomic_load_u32(&ses->video_eof_handled) != 0))
		{
			sys_atomic_store_u32(&ses->settling, 0u);
		}

		if (!df_av_equiv(ses->correction_target, time))
		{
			ses->correction_target = -1.0;
		}

		if (df_should_correct_settled_seek(is_scrubbing, has_best, best_ft, time, session_video_frame_interval(ses),
		                                   ses->correction_target))
		{
			ses->correction_target = time;
			session_request_settle_correction_seek(ses, time);
		}
	}
	else if (!seek_ver_invalid && is_playing_state && sys_atomic_load_u32(&ses->pending_time_sync) == 0 &&
	         sys_atomic_load_u32(&ses->reset_time_offset) == 0)
	{
		double nearest_ft = current_ft;
		bool first = true;

		for (;;)
		{
			const df_av_frame* front = session_video_queue_front(&ses->video_frames);
			if (front == NULL)
			{
				break;
			}

			const df_video_queue_front_action front_action = df_classify_video_queue_front(df_av_frame_seek_gen(front),
			                                                                               seek_gen,
			                                                                               df_av_frame_is_eof(front));
			const double front_time = df_av_frame_time(front);
			df_av_frame_release(front);

			if (front_action == DF_VIDEO_QUEUE_PRESENT)
			{
				const bool nearer = df_av_time_distance(nearest_ft, time) > df_av_time_distance(front_time, time);
				if (!nearer && !(first && df_av_equiv(nearest_ft, front_time)))
				{
					break;
				}
			}

			const df_av_frame* next = NULL;
			if (!df_av_queue_pop_frame(&ses->video_frames, &next))
			{
				break;
			}
			taken = true;

			const df_video_queue_front_action action = df_classify_video_queue_front(df_av_frame_seek_gen(next),
			                                                                         seek_gen,
			                                                                         df_av_frame_is_eof(next));

			if (action == DF_VIDEO_QUEUE_MARK_EOF)
			{
				sys_atomic_store_u32(&ses->video_eof_handled, 1u);
			}
			if (action != DF_VIDEO_QUEUE_PRESENT || df_av_frame_is_empty(next))
			{
				df_av_frame_release(next);
				continue;
			}

			if (f != NULL)
			{
				df_av_frame_release(f);
			}
			f = next;
			nearest_ft = df_av_frame_time(f);
			frame_popped = true;
			first = false;
		}
	}

	if (frame_popped && f != NULL && !df_av_frame_is_empty(f))
	{
		result = true;

		if (ses->frame != NULL)
		{
			df_av_frame_release(ses->frame);
		}
		ses->frame = f;
		f = NULL;
		ses->frame_gen += 1;

		const double frame_time = df_av_frame_time(ses->frame);
		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->last_frame_decoded = frame_time;
		if (ses->end_time < frame_time)
		{
			ses->end_time = frame_time;
		}
		sys_mutex_unlock_exclusive(&ses->timing_mutex);
	}
	else if (f != NULL)
	{
		df_av_frame_release(f);
	}

	if (sys_atomic_load_u32(&ses->reset_time_offset) != 0 && ses->frame != NULL &&
	    df_av_frame_seek_gen(ses->frame) == seek_gen && sys_atomic_load_u32(&ses->settling) == 0)
	{
		sys_mutex_lock_exclusive(&ses->timing_mutex);
		ses->time_offset = time_now - ses->last_frame_decoded;
		sys_mutex_unlock_exclusive(&ses->timing_mutex);
		sys_atomic_store_u32(&ses->pending_time_sync, 0u);
		sys_atomic_store_u32(&ses->reset_time_offset, 0u);
	}

	sys_mutex_unlock_exclusive(&ses->presentation_mutex);

	if (taken && ses->decode_wake != NULL)
	{
		ses->decode_wake(ses->decode_wake_ctx);
	}

	return result;
}

df_file_load_result df_av_session_capture_first_frame(df_av_session* ses)
{
	df_file_load_result lr;
	df_file_load_result_init(&lr);

	sys_mutex_lock_shared(&ses->decoder_rw);
	sys_mutex_lock_shared(&ses->presentation_mutex);

	if (ses->frame != NULL)
	{
		lr = df_av_format_decoder_render_frame(ses->decoder, ses->frame);
	}

	sys_mutex_unlock_shared(&ses->presentation_mutex);
	sys_mutex_unlock_shared(&ses->decoder_rw);

	return lr;
}

double df_av_session_time(df_av_session* ses)
{
	sys_mutex_lock_shared(&ses->presentation_mutex);
	const double t = ses->frame != NULL ? df_av_frame_time(ses->frame) : 0.0;
	sys_mutex_unlock_shared(&ses->presentation_mutex);
	return t;
}

bool df_av_session_visualizer_step(df_av_session* ses, double time_now, df_av_visualizer_frame* out_frame)
{
	const double time = df_av_session_pos(ses, time_now);
	sys_mutex_lock_exclusive(&ses->timing_mutex);
	ses->last_frame_time = time;
	sys_mutex_unlock_exclusive(&ses->timing_mutex);

	sys_mutex_lock_exclusive(&ses->presentation_mutex);
	const bool active = df_av_visualizer_step(&ses->visualizer, time);
	if (out_frame != NULL)
	{
		*out_frame = ses->visualizer.current;
	}
	sys_mutex_unlock_exclusive(&ses->presentation_mutex);
	return active;
}

void df_av_session_mark_presented(df_av_session* ses, double time_now)
{
	const double p = df_av_session_pos(ses, time_now);
	sys_mutex_lock_exclusive(&ses->timing_mutex);
	ses->last_frame_time = p;
	sys_mutex_unlock_exclusive(&ses->timing_mutex);
}

static void release_texture_frame(const void* owner)
{
	df_image_release(owner);
}

df_render_valid df_av_session_update_texture(df_av_session* ses, draw_textures* textures, draw_texture_ref* tex_ref)
{
	if (textures == NULL || tex_ref == NULL)
	{
		return DF_RENDER_VALID;
	}

	const bool exists = draw_textures_info(textures, *tex_ref) != NULL;
	sys_mutex_lock_shared(&ses->presentation_mutex);
	const df_av_frame* vf = ses->frame;
	const df_image* picture = df_av_frame_surface(vf);
	if (picture == NULL || (tex_ref->generation != 0 &&
	                        !df_should_upload_video_frame(&ses->last_texture, *tex_ref, exists, df_av_frame_time(vf))))
	{
		sys_mutex_unlock_shared(&ses->presentation_mutex);
		return DF_RENDER_VALID;
	}
	const double time = df_av_frame_time(vf);
	dd_image_view view = picture->video == NULL ? df_av_frame_image_view(vf) : (dd_image_view){0};
	(void)df_image_retain(picture);
	sys_mutex_unlock_shared(&ses->presentation_mutex);

	const draw_texture_ref previous = *tex_ref;
	dd_status status = DD_UNSUPPORTED;
	if (picture->video != NULL)
	{
		status = pf_video_surface_set_frame(textures, picture->video, picture->pixels.width, picture->pixels.height,
		                                    picture, release_texture_frame, tex_ref);
		if (status != DD_OK)
		{
			view = df_image_view(picture);
		}
	}
	if (status != DD_OK && draw_textures_set_frame(textures, view, picture, release_texture_frame, tex_ref) != DD_OK)
	{
		df_image_release(picture);
		df_log(df_cs("video"), df_cs("could not set the video texture"));
		return DF_RENDER_VALID;
	}
	sys_mutex_lock_exclusive(&ses->timing_mutex);
	ses->last_frame_time = time;
	sys_mutex_unlock_exclusive(&ses->timing_mutex);
	ses->last_texture.time = time;
	ses->last_texture.destination = *tex_ref;
	return exists && previous.generation == tex_ref->generation ? DF_RENDER_PRESENT : DF_RENDER_INVALID;
}

const df_image* df_av_session_frame_surface(df_av_session* ses, uint32_t* out_gen)
{
	sys_mutex_lock_shared(&ses->presentation_mutex);
	const df_image* img = NULL;
	if (ses->frame != NULL)
	{
		const df_image* surf = df_av_frame_surface(ses->frame);
		if (surf != NULL)
		{
			img = df_image_retain(surf);
		}
		if (out_gen != NULL)
		{
			*out_gen = ses->frame_gen;
		}
	}
	else if (out_gen != NULL)
	{
		*out_gen = 0;
	}
	sys_mutex_unlock_shared(&ses->presentation_mutex);
	return img;
}

/* ---- df_av_player -------------------------------------------------------------------------------------------- */

typedef enum df_av_cmd_kind
{
	DF_AV_CMD_SEEK = 0,
	DF_AV_CMD_OPEN,
	DF_AV_CMD_OPEN_DETACHED,
	DF_AV_CMD_CLOSE,
	DF_AV_CMD_OPEN_FRAMES,
	DF_AV_CMD_CLOSE_FRAMES,
	DF_AV_CMD_PLAY,
	DF_AV_CMD_PAUSE,
	DF_AV_CMD_CAPTURE
} df_av_cmd_kind;

/* What an open or a capture brings back to the UI thread. The calling thread makes it with the command, so the read
   thread hands its result over without allocating, and it travels as a parcel, which arrives even when the UI post
   refuses it: a callback lost would strand what waits for it - a display that never hears of its video, a clip never
   adopted, a preview opening for good - and leak the context it was given. */
typedef struct df_av_delivery
{
	df_ui_parcel parcel;
	df_av_session_cb session_cb;
	df_av_capture_cb capture_cb;
	void* cb_ctx;
	df_av_session* ses;     /* an open's, retained when non-NULL */
	df_file_load_result lr; /* a capture's, empty when nothing was captured */
} df_av_delivery;

typedef struct df_av_player_cmd
{
	df_av_cmd_kind kind;
	df_av_session* ses; /* retained when non-NULL */
	dd_string path;     /* interned */
	df_file_type_ref file_type;
	double pos;
	bool scrubbing;
	bool auto_play;
	int32_t video_track;
	int32_t audio_track;
	bool can_use_hw;
	bool gpu_presentation;
	bool use_last_played_pos;
	bool has_start_at;
	double start_at;
	size_t slot;
	uint64_t ticket;
	bool has_reader;
	dd_file_reader reader;
	sys_file owned_file;
	struct df_rendered_audio_stream* rendered_stream;
	df_subtitle_request* subtitles; /* heap-allocated copy, freed on run or drain */
	df_av_void_cb void_cb;          /* a close's */
	void* cb_ctx;                   /* void_cb's */
	df_av_delivery* delivery;       /* an open's or a capture's, until the read thread hands it over */
} df_av_player_cmd;

typedef struct df_av_player_session_slot
{
	df_av_session* p;
} df_av_player_session_slot;

_Static_assert(sizeof(df_av_player_session_slot) == sizeof(df_shared_slot) &&
                   _Alignof(df_av_player_session_slot) == _Alignof(df_shared_slot) &&
                   offsetof(df_av_player_session_slot, p) == offsetof(df_shared_slot, p),
               "Player session slots keep the shared-slot layout");

static df_av_session* player_session_slot_load(df_av_player_session_slot* slot)
{
	uint32_t* lock = df_shared_slot_lock(slot);
	df_av_session* ses = session_retain_mutable(slot->p);
	df_shared_slot_unlock(lock);
	return ses;
}

static void player_session_slot_store(df_av_player_session_slot* slot, df_av_session* ses)
{
	(void)df_av_session_retain(ses);
	uint32_t* lock = df_shared_slot_lock(slot);
	df_av_session* old = slot->p;
	slot->p = ses;
	df_shared_slot_unlock(lock);
	df_av_session_release(old);
}

static void player_session_slot_clear(df_av_player_session_slot* slot, const df_av_session* expected)
{
	uint32_t* lock = df_shared_slot_lock(slot);
	const bool match = slot->p == expected;
	if (match)
	{
		slot->p = NULL;
	}
	df_shared_slot_unlock(lock);
	if (match)
	{
		df_av_session_release(expected);
	}
}

struct df_av_player
{
	const dd_allocator* alloc;

	sys_mutex queue_mutex;
	sys_mutex thread_mutex;
	df_array q; /* df_av_player_cmd */

	df_av_player_session_slot thread_session;
	df_av_player_session_slot frame_sessions[DF_AV_MAX_FRAME_SESSIONS];

	char audio_device_id[DF_LINE_CAP];
	char play_audio_device_id[DF_LINE_CAP];

	df_av_host host;
	df_save_media_position_fn save_media_position;
	void* save_media_position_ctx;

	uint32_t stop_requested; /* atomic bool */
	uint32_t threads_started;

	sys_event read_wake;
	sys_event video_wake;
	sys_event audio_wake;

	sys_mutex audio_output_mutex;
	pf_audio_output* active_audio_output;

	sys_thread read_thread;
	sys_thread video_thread;
	sys_thread audio_thread;
};

/* ---- Deliveries to the UI thread ----------------------------------------------------------------------------- */

/* Returns a delivery for whichever callback is given, holding an empty result, or NULL when there is no callback or no
   memory. Any thread. */
static df_av_delivery* delivery_create(df_av_session_cb session_cb, df_av_capture_cb capture_cb, void* cb_ctx)
{
	if (session_cb == NULL && capture_cb == NULL)
	{
		return NULL;
	}
	df_av_delivery* d = (df_av_delivery*)dd_alloc(df_alloc(), sizeof *d);
	if (d == NULL)
	{
		return NULL;
	}
	memset(d, 0, sizeof *d);
	d->session_cb = session_cb;
	d->capture_cb = capture_cb;
	d->cb_ctx = cb_ctx;
	df_file_load_result_init(&d->lr);
	return d;
}

/* Runs the callback, once, with what the delivery holds - the session or NULL, the frame or an empty result - then
   frees the delivery and lets go of what it held. */
static void delivery_run(df_av_delivery* d)
{
	if (d->session_cb != NULL)
	{
		d->session_cb(d->cb_ctx, d->ses);
	}
	if (d->capture_cb != NULL)
	{
		d->capture_cb(d->cb_ctx, &d->lr);
	}
	if (d->ses != NULL)
	{
		df_av_session_release(d->ses);
	}
	df_file_load_result_free(&d->lr);
	dd_free(df_alloc(), d, sizeof *d);
}

static void deliver_ui(df_ui_parcel* parcel)
{
	delivery_run((df_av_delivery*)((uint8_t*)parcel - offsetof(df_av_delivery, parcel)));
}

/* Hands the delivery to the UI thread with ses, which it retains: the UI thread owns it from here. Any thread. */
static void deliver_session(const df_av_host* host, df_av_delivery* d, df_av_session* ses)
{
	d->ses = ses != NULL ? session_retain_mutable(ses) : NULL;
	df_av_host_post_ui(host, &d->parcel, deliver_ui);
}

/* Hands the delivery to the UI thread with lr, which it takes. Any thread. */
static void deliver_capture(const df_av_host* host, df_av_delivery* d, df_file_load_result lr)
{
	df_file_load_result_free(&d->lr);
	d->lr = lr;
	df_av_host_post_ui(host, &d->parcel, deliver_ui);
}

static void cmd_free(df_av_player_cmd* cmd)
{
	if (cmd->ses != NULL)
	{
		df_av_session_release(cmd->ses);
		cmd->ses = NULL;
	}
	if (cmd->owned_file.native != 0)
	{
		sys_file_close(&cmd->owned_file);
	}
	if (cmd->rendered_stream != NULL)
	{
		df_rendered_audio_stream_destroy(cmd->rendered_stream);
		cmd->rendered_stream = NULL;
	}
	if (cmd->subtitles != NULL)
	{
		df_array_free(&cmd->subtitles->sidecars);
		dd_free(df_alloc(), cmd->subtitles, sizeof(df_subtitle_request));
		cmd->subtitles = NULL;
	}
	if (cmd->delivery != NULL)
	{
		/* A command dropped before it ran: its callback hears so here, with no session or an empty result. */
		delivery_run(cmd->delivery);
		cmd->delivery = NULL;
	}
	if (cmd->void_cb != NULL)
	{
		cmd->void_cb(cmd->cb_ctx);
		cmd->void_cb = NULL;
		cmd->cb_ctx = NULL;
	}
}

static void wake_reader(void* ctx)
{
	df_av_player* p = (df_av_player*)ctx;
	if (p != NULL)
	{
		sys_event_set(&p->read_wake);
	}
}

static void wake_video(void* ctx)
{
	df_av_player* p = (df_av_player*)ctx;
	if (p != NULL)
	{
		sys_event_set(&p->video_wake);
	}
}

static void wake_audio(void* ctx)
{
	df_av_player* p = (df_av_player*)ctx;
	if (p != NULL)
	{
		sys_event_set(&p->audio_wake);
		sys_mutex_lock_shared(&p->audio_output_mutex);
		if (p->active_audio_output != NULL)
		{
			pf_audio_output_wake(p->active_audio_output);
		}
		sys_mutex_unlock_shared(&p->audio_output_mutex);
	}
}

static bool player_stopping(const df_av_player* p)
{
	return sys_atomic_load_u32(&p->stop_requested) != 0;
}

static uint32_t player_thread_wait_ms(df_av_player* p)
{
	return df_av_player_has_open_sessions(p) ? DF_AV_SESSION_POLL_MS : SYS_WAIT_INFINITE;
}

/* ---- Internal player operations ------------------------------------------------------------------------------ */

static void player_seek_impl(df_av_player* p, df_av_session* ses, double pos, bool scrubbing)
{
	df_av_session_seek(ses, pos, scrubbing, false);
	wake_reader(p);
	wake_video(p);
	wake_audio(p);
}

static df_av_session* player_open_impl(df_av_player* p, dd_string path, df_file_type_ref file_type,
                                       double starting_position, bool auto_play, int32_t video_track,
                                       int32_t audio_track, bool can_use_hw, bool gpu_presentation,
                                       bool use_last_played_pos, bool video_only, sys_file* owned_file,
                                       const dd_file_reader* optional_reader,
                                       struct df_rendered_audio_stream* rendered_stream,
                                       const df_subtitle_request* subtitles)
{
	df_av_session* result = NULL;
	df_av_session* ses = df_av_session_create(p->host, p->save_media_position, p->save_media_position_ctx, wake_video,
	                                          p);

	if (ses != NULL)
	{
		if (session_open(ses, path, file_type, starting_position, auto_play, video_track, audio_track, can_use_hw,
		                 use_last_played_pos, true, video_only, owned_file, optional_reader, rendered_stream,
		                 subtitles))
		{
			result = ses;
		}
		else
		{
			df_av_session_release(ses);
		}
	}
	else if (rendered_stream != NULL)
	{
		df_rendered_audio_stream_destroy(rendered_stream);
	}

	if (owned_file != NULL && owned_file->native != 0)
	{
		sys_file_close(owned_file);
	}

	if (result != NULL)
	{
		result->decoder->gpu_presentation = gpu_presentation;
		player_session_slot_store(&p->thread_session, result);
	}

	wake_reader(p);
	wake_audio(p);
	wake_video(p);

	return result;
}

static void player_close_impl(df_av_player* p, df_av_session* ses, df_av_void_cb cb, void* cb_ctx)
{
	if (ses != NULL)
	{
		df_av_session_close(ses, true);
		player_session_slot_clear(&p->thread_session, ses);
	}

	wake_reader(p);
	wake_audio(p);
	wake_video(p);

	if (cb != NULL)
	{
		cb(cb_ctx);
	}
}

static df_av_session* player_open_frames_impl(df_av_player* p, size_t slot, dd_string path, df_file_type_ref file_type,
                                              double start_position)
{
	df_av_session* prev = player_session_slot_load(&p->frame_sessions[slot]);
	if (prev != NULL)
	{
		player_session_slot_clear(&p->frame_sessions[slot], prev);
		df_av_session_close(prev, false);
		df_av_session_release(prev);
	}

	df_av_session* ses = df_av_session_create(p->host, p->save_media_position, p->save_media_position_ctx, wake_video,
	                                          p);
	if (ses == NULL)
	{
		return NULL;
	}

	if (!df_av_session_open(ses, path, file_type, start_position, false, -1, -1, false, false, true, true, NULL, NULL,
	                        NULL))
	{
		df_av_session_release(ses);
		return NULL;
	}

	df_av_session_remembers_position(ses, false);
	if (start_position > 0.0)
	{
		df_av_session_seek(ses, start_position, true, false);
	}

	player_session_slot_store(&p->frame_sessions[slot], ses);

	wake_reader(p);
	wake_video(p);

	return ses;
}

static void player_play_impl(df_av_player* p, df_av_session* ses)
{
	sys_atomic_store_u32(&ses->pending_time_sync, 1u);
	sys_atomic_store_u32(&ses->reset_time_offset, !df_av_session_has_audio(ses) ? 1u : 0u);
	df_av_session_set_state(ses, DF_AV_PLAY_PLAYING);
	wake_audio(p);
	wake_video(p);
}

static void player_pause_impl(df_av_player* p, df_av_session* ses)
{
	if (df_av_session_state(ses) == DF_AV_PLAY_PLAYING)
	{
		df_av_session_set_state(ses, DF_AV_PLAY_PAUSED);
		wake_audio(p);
		wake_video(p);
	}
}

/* ---- Thread loops -------------------------------------------------------------------------------------------- */

static uint32_t video_thread_wait_ms(df_av_player* p)
{
	uint32_t wait_ms = player_thread_wait_ms(p);
	for (size_t i = 0; i <= DF_AV_MAX_FRAME_SESSIONS; ++i)
	{
		df_av_session* ses = player_session_slot_load(i == 0 ? &p->thread_session : &p->frame_sessions[i - 1]);
		if (ses != NULL)
		{
			wait_ms = session_video_wait_ms(ses, wait_ms);
			df_av_session_release(ses);
		}
	}
	return wait_ms;
}

static void video_thread_fn(void* ctx)
{
	df_av_player* p = (df_av_player*)ctx;
	sys_thread_set_name(df_cs("media decode_video"));
	sys_event_set(&p->video_wake);

	enum
	{
		PACKETS_PER_TURN = 4
	};
	bool work_left = false;

	while (!player_stopping(p))
	{
		if (!work_left)
		{
			(void)sys_event_wait(&p->video_wake, video_thread_wait_ms(p));
		}
		if (player_stopping(p))
		{
			break;
		}

		work_left = false;

		df_av_session* ses = player_session_slot_load(&p->thread_session);
		if (ses != NULL)
		{
			work_left |= df_av_session_process_video(ses, wake_reader, p, PACKETS_PER_TURN);
			df_av_session_release(ses);
		}

		for (size_t i = 0; i < DF_AV_MAX_FRAME_SESSIONS; ++i)
		{
			df_av_session* fses = player_session_slot_load(&p->frame_sessions[i]);
			if (fses != NULL)
			{
				work_left |= df_av_session_process_video(fses, wake_reader, p, PACKETS_PER_TURN);
				df_av_session_release(fses);
			}
		}
	}
}

static void audio_thread_fn(void* ctx)
{
	df_av_player* p = (df_av_player*)ctx;
	sys_thread_set_name(df_cs("media decode_audio"));
	/* No media priority here: libdesktop's output thread, which feeds the device, joins the Pro Audio class, and this
	   thread only decodes ahead into its ring. */
	sys_event_set(&p->audio_wake);

	char device_id[DF_LINE_CAP] = {0};
	pf_audio_output ds = {0};
	df_audio_buffer playback_buffer;
	df_audio_buffer vis_buffer;
	df_audio_buffer_init_empty(&playback_buffer);
	df_audio_buffer_init_empty(&vis_buffer);

	df_audio_info vis_format;
	df_audio_info_init(&vis_format);
	vis_format.channel_layout = df_av_get_def_channel_layout(2);
	vis_format.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	vis_format.sample_rate = 48000;
	df_audio_buffer_init(&vis_buffer, &vis_format);
	df_audio_info_free(&vis_format);

	df_av_session* session = NULL;
	bool has_audio = false;
	double base_time = 0.0;
	int32_t playback_gen = 0;
	int32_t vis_gen = 0;
	bool pending_fade_in = false;
	bool need_create_device = false;

	while (!player_stopping(p))
	{
		const bool device_is_playing = ds.native != 0 && has_audio && session != NULL &&
		                               df_av_session_state(session) == DF_AV_PLAY_PLAYING &&
		                               sys_atomic_load_u32(&session->scrubbing) == 0 && !pf_audio_output_stopped(&ds);

		if (device_is_playing)
		{
			(void)pf_audio_output_wait(&ds, DF_AV_SESSION_POLL_MS);
			(void)sys_event_wait(&p->audio_wake, 0);
		}
		else
		{
			(void)sys_event_wait(&p->audio_wake, need_create_device ? DF_AV_DEVICE_RETRY_MS : SYS_WAIT_INFINITE);
		}

		if (player_stopping(p))
		{
			break;
		}

		char wanted_id[DF_LINE_CAP] = {0};
		const dd_string wanted = df_av_player_audio_device_id(p, dd_slice_of(wanted_id, sizeof wanted_id));
		const dd_string cur_id = df_text_of(dd_view_of(device_id, sizeof device_id));
		if (!dd_string_eq(wanted, cur_id))
		{
			df_text_copy(dd_slice_of(device_id, sizeof device_id), wanted);
			if (ds.native != 0)
			{
				df_audio_buffer_clear(&playback_buffer);
				df_audio_buffer_clear(&vis_buffer);
				need_create_device = true;
			}
		}

		df_av_session* thread_session = player_session_slot_load(&p->thread_session);
		if (session != thread_session)
		{
			df_audio_buffer_clear(&playback_buffer);
			df_audio_buffer_clear(&vis_buffer);

			if (session != NULL)
			{
				df_av_session_release(session);
			}
			session = thread_session;
			playback_gen = 0;
			vis_gen = 0;

			if (session != NULL)
			{
				has_audio = df_av_session_has_audio(session);
				if (has_audio && ds.native == 0)
				{
					need_create_device = true;
				}
				else if (ds.native != 0)
				{
					pf_audio_output_reset(&ds);
				}
			}
			else
			{
				has_audio = false;
				if (ds.native != 0)
				{
					sys_mutex_lock_exclusive(&p->audio_output_mutex);
					p->active_audio_output = NULL;
					sys_mutex_unlock_exclusive(&p->audio_output_mutex);
					pf_audio_output_close(&ds);
				}
			}
		}
		else if (thread_session != NULL)
		{
			df_av_session_release(thread_session);
		}

		if (need_create_device)
		{
			if (ds.native != 0)
			{
				sys_mutex_lock_exclusive(&p->audio_output_mutex);
				p->active_audio_output = NULL;
				sys_mutex_unlock_exclusive(&p->audio_output_mutex);
				pf_audio_output_reset(&ds);
				pf_audio_output_close(&ds);
			}

			const dd_string open_id = df_text_of(dd_view_of(device_id, sizeof device_id));
			if (pf_audio_output_open(open_id, 0.0, df_alloc(), &ds) == DD_OK && ds.native != 0)
			{
				sys_mutex_lock_exclusive(&p->audio_output_mutex);
				p->active_audio_output = &ds;
				sys_mutex_unlock_exclusive(&p->audio_output_mutex);

				const bool recovered = session != NULL && sys_atomic_exchange_u32(&session->audio_unavailable, 0u) != 0;

				sys_mutex_lock_exclusive(&p->thread_mutex);
				df_text_copy(dd_slice_of(p->play_audio_device_id, sizeof p->play_audio_device_id), open_id);
				sys_mutex_unlock_exclusive(&p->thread_mutex);

				df_audio_info fmt = df_av_audio_info(pf_audio_output_format(&ds));
				df_audio_buffer_init(&playback_buffer, &fmt);
				df_audio_info_free(&fmt);
				need_create_device = false;

				if (recovered)
				{
					df_av_session_request_audio_recovery_seek(session, df_av_now());
					wake_reader(p);
					df_audio_buffer_clear(&playback_buffer);
					df_audio_buffer_clear(&vis_buffer);
				}
			}
			else
			{
				ds.native = 0;
				df_audio_buffer_clear(&playback_buffer);
				need_create_device = has_audio && session != NULL;
				if (session != NULL)
				{
					df_av_session_mark_audio_output_unavailable(session, df_av_now());
				}
			}

			playback_gen = 0;
			vis_gen = 0;
		}

		if (has_audio && session != NULL)
		{
			if (ds.native != 0)
			{
				const bool ds_is_stopped = pf_audio_output_stopped(&ds);
				const bool is_playing_state = df_av_session_state(session) == DF_AV_PLAY_PLAYING;
				const bool should_be_stopped = !is_playing_state || sys_atomic_load_u32(&session->scrubbing) != 0;

				if (!ds_is_stopped && should_be_stopped)
				{
					pf_audio_output_stop(&ds);
				}

				df_av_session_process_audio(session, &playback_buffer, &vis_buffer, wake_reader, p);

				const bool should_play = df_av_session_state(session) == DF_AV_PLAY_PLAYING &&
				                         sys_atomic_load_u32(&session->scrubbing) == 0;

				if (!should_play && !pf_audio_output_stopped(&ds))
				{
					pf_audio_output_stop(&ds);
				}

				if (!df_audio_buffer_is_empty(&playback_buffer))
				{
					if (playback_gen != df_audio_buffer_generation(&playback_buffer))
					{
						base_time = df_audio_buffer_start_time(&playback_buffer);
						playback_gen = df_audio_buffer_generation(&playback_buffer);
						pf_audio_output_reset(&ds);
						sys_atomic_store_u32(&session->pending_time_sync, 1u);
						sys_mutex_lock_exclusive(&session->timing_mutex);
						session->time_offset = df_av_now() - base_time;
						sys_mutex_unlock_exclusive(&session->timing_mutex);
						pending_fade_in = true;
					}

					if (should_play)
					{
						const bool primed = !pf_audio_output_stopped(&ds) ||
						                    df_audio_buffer_seconds(&playback_buffer) >= 0.3 ||
						                    sys_atomic_load_u32(&session->audio_eof_handled) != 0;

						if (primed)
						{
							if (pending_fade_in)
							{
								df_audio_buffer_apply_fade_in(&playback_buffer, 0.010);
								pending_fade_in = false;
							}

							const int32_t vol = df_min_i32((int32_t)sys_atomic_load_u32(&session->volume), 1000);
							pf_audio_output_set_volume(&ds, (float)vol / 1000.0f);
							df_audio_buffer_write_to(&playback_buffer, &ds);

							if (pf_audio_output_stopped(&ds))
							{
								pf_audio_output_start(&ds);
							}

							if (sys_atomic_exchange_u32(&session->pending_time_sync, 0u) != 0)
							{
								const double t = base_time + pf_audio_output_time(&ds);
								sys_mutex_lock_exclusive(&session->timing_mutex);
								session->time_offset = df_av_now() - t;
								sys_mutex_unlock_exclusive(&session->timing_mutex);
							}
						}
					}
				}
				else if (should_play && !pf_audio_output_stopped(&ds))
				{
					pf_audio_output_silence(&ds);
				}

				if (df_av_session_visualize_audio(session) &&
				    df_audio_buffer_used_bytes(&vis_buffer) >= DF_AV_VISUALIZER_MIN_SAMPLE_BYTES)
				{
					if (vis_gen != df_audio_buffer_generation(&vis_buffer))
					{
						vis_gen = df_audio_buffer_generation(&vis_buffer);
						sys_mutex_lock_exclusive(&session->presentation_mutex);
						df_av_visualizer_clear(&session->visualizer);
						sys_mutex_unlock_exclusive(&session->presentation_mutex);
					}

					const dd_view_u8 vdata = df_audio_buffer_cdata(&vis_buffer);
					dd_view_i16 stereo;
					stereo.p = (const int16_t*)vdata.p;
					stereo.len = vdata.len / sizeof(int16_t);
					const double vstart = df_audio_buffer_start_time(&vis_buffer);

					sys_mutex_lock_exclusive(&session->presentation_mutex);
					const size_t consumed = df_av_visualizer_update(&session->visualizer, stereo,
					                                                (int32_t)vis_buffer.format.sample_rate, vstart);
					sys_mutex_unlock_exclusive(&session->presentation_mutex);

					if (consumed > 0)
					{
						df_audio_buffer_remove(&vis_buffer, (uint32_t)(consumed * 2 * sizeof(int16_t)));
					}
				}

				if (pf_audio_output_lost(&ds))
				{
					df_av_session_set_state(session, DF_AV_PLAY_PAUSED);
					df_av_player_set_audio_device_id(p, df_string_empty());
					need_create_device = true;
				}

				const double audio_time = base_time + pf_audio_output_time(&ds);
				sys_mutex_lock_exclusive(&session->timing_mutex);
				session->audio_clock = audio_time;
				if (!pf_audio_output_stopped(&ds) && sys_atomic_load_u32(&session->pending_time_sync) == 0)
				{
					session->time_offset = df_av_now() - audio_time;
				}
				sys_mutex_unlock_exclusive(&session->timing_mutex);
			}
			else
			{
				df_av_session_discard_audio_while_output_unavailable(session, wake_reader, p);
			}
		}
	}

	if (ds.native != 0)
	{
		sys_mutex_lock_exclusive(&p->audio_output_mutex);
		p->active_audio_output = NULL;
		sys_mutex_unlock_exclusive(&p->audio_output_mutex);
		pf_audio_output_close(&ds);
	}
	if (session != NULL)
	{
		df_av_session_release(session);
	}
	df_audio_buffer_free(&playback_buffer);
	df_audio_buffer_free(&vis_buffer);
}

static void read_thread_fn(void* ctx)
{
	df_av_player* p = (df_av_player*)ctx;
	sys_thread_set_name(df_cs("media read"));
	sys_event_set(&p->read_wake);

	while (!player_stopping(p))
	{
		(void)sys_event_wait(&p->read_wake, player_thread_wait_ms(p));
		if (player_stopping(p))
		{
			break;
		}

		if (!df_av_player_run_queued_commands(p))
		{
			break;
		}

		df_av_session* ses = player_session_slot_load(&p->thread_session);
		if (ses != NULL)
		{
			(void)df_av_session_process_pending_forced_seek(ses);
			df_av_session_process_io(ses, wake_video, p, wake_audio, p);
			df_av_session_release(ses);
		}

		for (size_t i = 0; i < DF_AV_MAX_FRAME_SESSIONS; ++i)
		{
			df_av_session* fses = player_session_slot_load(&p->frame_sessions[i]);
			if (fses != NULL)
			{
				(void)df_av_session_process_pending_forced_seek(fses);
				df_av_session_process_io(fses, wake_video, p, wake_audio, p);
				df_av_session_release(fses);
			}
		}
	}
}

/* ---- Public player API --------------------------------------------------------------------------------------- */

df_av_player* df_av_player_create(df_av_host host, df_save_media_position_fn save_fn, void* save_ctx)
{
	const dd_allocator* alloc = df_alloc();
	df_av_player* p = (df_av_player*)dd_alloc(alloc, sizeof(df_av_player));
	if (p == NULL)
	{
		return NULL;
	}

	memset(p, 0, sizeof *p);
	p->alloc = alloc;
	p->host = host;
	p->save_media_position = save_fn;
	p->save_media_position_ctx = save_ctx;
	df_array_init(&p->q, sizeof(df_av_player_cmd));

	if (sys_event_init(&p->read_wake, false, false, NULL) != DD_OK ||
	    sys_event_init(&p->video_wake, false, false, NULL) != DD_OK ||
	    sys_event_init(&p->audio_wake, false, false, NULL) != DD_OK)
	{
		sys_event_destroy(&p->read_wake);
		sys_event_destroy(&p->video_wake);
		sys_event_destroy(&p->audio_wake);
		df_array_free(&p->q);
		dd_free(alloc, p, sizeof(df_av_player));
		return NULL;
	}

	return p;
}

void df_av_player_start(df_av_player* player)
{
	if (player == NULL || player->threads_started != 0)
	{
		return;
	}

	sys_atomic_store_u32(&player->stop_requested, 0u);
	(void)sys_thread_start(&player->video_thread, video_thread_fn, player, NULL);
	(void)sys_thread_start(&player->audio_thread, audio_thread_fn, player, NULL);
	(void)sys_thread_start(&player->read_thread, read_thread_fn, player, NULL);
	player->threads_started = 1;
}

void df_av_player_stop(df_av_player* player)
{
	if (player == NULL || player->threads_started == 0)
	{
		return;
	}

	sys_atomic_store_u32(&player->stop_requested, 1u);
	wake_reader(player);
	wake_video(player);
	wake_audio(player);

	sys_thread_join(&player->read_thread);
	sys_thread_join(&player->video_thread);
	sys_thread_join(&player->audio_thread);
	player->threads_started = 0;
}

void df_av_player_destroy(df_av_player* player)
{
	if (player == NULL)
	{
		return;
	}

	df_av_player_stop(player);

	player_session_slot_store(&player->thread_session, NULL);
	for (size_t i = 0; i < DF_AV_MAX_FRAME_SESSIONS; ++i)
	{
		player_session_slot_store(&player->frame_sessions[i], NULL);
	}

	sys_mutex_lock_exclusive(&player->queue_mutex);
	df_array q = player->q;
	df_array_init(&player->q, sizeof(df_av_player_cmd));
	sys_mutex_unlock_exclusive(&player->queue_mutex);

	for (size_t i = 0; i < q.count; ++i)
	{
		df_av_player_cmd* cmd = (df_av_player_cmd*)df_array_at(&q, i);
		cmd_free(cmd);
	}
	df_array_free(&q);

	sys_event_destroy(&player->read_wake);
	sys_event_destroy(&player->video_wake);
	sys_event_destroy(&player->audio_wake);

	dd_free(player->alloc, player, sizeof(df_av_player));
}

static void enqueue_cmd(df_av_player* player, const df_av_player_cmd* cmd)
{
	sys_mutex_lock_exclusive(&player->queue_mutex);
	df_av_player_cmd* dst = (df_av_player_cmd*)df_array_push(&player->q);
	if (dst != NULL)
	{
		*dst = *cmd;
	}
	sys_mutex_unlock_exclusive(&player->queue_mutex);
	if (dst == NULL)
	{
		/* Outside the lock: a refused command's callback may queue another. */
		df_av_player_cmd copy = *cmd;
		cmd_free(&copy);
		return;
	}
	wake_reader(player);
}

void df_av_player_seek(df_av_player* player, df_av_session* ses, double pos, bool scrubbing)
{
	if (player == NULL || ses == NULL)
	{
		return;
	}

	sys_mutex_lock_exclusive(&ses->timing_mutex);
	const uint64_t ticket = ++ses->queued_seeks;
	sys_mutex_unlock_exclusive(&ses->timing_mutex);

	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_SEEK;
	cmd.ses = session_retain_mutable(ses);
	cmd.pos = pos;
	cmd.scrubbing = scrubbing;
	cmd.ticket = ticket;
	enqueue_cmd(player, &cmd);
}

/* Tells an open's callback, now, that there is no session, and lets go of the stream it would have played. */
static void refuse_open(df_av_session_cb cb, void* cb_ctx, struct df_rendered_audio_stream* rendered_stream)
{
	if (rendered_stream != NULL)
	{
		df_rendered_audio_stream_destroy(rendered_stream);
	}
	if (cb != NULL)
	{
		cb(cb_ctx, NULL);
	}
}

void df_av_player_open(df_av_player* player, const df_item* item, bool auto_play, int32_t video_track,
                       int32_t audio_track, bool can_use_hw, bool use_last_played_pos, df_av_session_cb cb,
                       void* cb_ctx, sys_file* optional_file, struct df_rendered_audio_stream* rendered_stream,
                       const df_subtitle_request* subtitles, bool has_start_at, double start_at)
{
	sys_file file = {0};
	if (optional_file != NULL)
	{
		file = *optional_file;
		*optional_file = (sys_file){0};
	}
	if (player == NULL || item == NULL)
	{
		sys_file_close(&file);
		refuse_open(cb, cb_ctx, rendered_stream);
		return;
	}
	df_av_delivery* delivery = delivery_create(cb, NULL, cb_ctx);
	if (cb != NULL && delivery == NULL)
	{
		sys_file_close(&file);
		refuse_open(cb, cb_ctx, rendered_stream);
		return;
	}

	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));

	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_OPEN;
	cmd.path = df_intern(path);
	cmd.file_type = item->ft;
	cmd.pos = item->media_position;
	cmd.auto_play = auto_play;
	cmd.video_track = video_track;
	cmd.audio_track = audio_track;
	cmd.can_use_hw = can_use_hw;
	cmd.gpu_presentation = can_use_hw && pf_gpu_device() != NULL;
	cmd.use_last_played_pos = use_last_played_pos;
	cmd.has_start_at = has_start_at;
	cmd.start_at = start_at;
	cmd.rendered_stream = rendered_stream;
	cmd.owned_file = file;
	if (subtitles != NULL)
	{
		df_subtitle_request* sub_copy = (df_subtitle_request*)dd_alloc(df_alloc(), sizeof(df_subtitle_request));
		if (sub_copy != NULL)
		{
			sub_copy->has_chosen = subtitles->has_chosen;
			sub_copy->chosen = subtitles->chosen;
			sub_copy->mode = subtitles->mode;
			sub_copy->language = subtitles->language;
			df_array_init(&sub_copy->sidecars, sizeof(df_subtitle_offer));
			(void)df_array_copy(&sub_copy->sidecars, &subtitles->sidecars);
			cmd.subtitles = sub_copy;
		}
	}
	cmd.delivery = delivery;
	enqueue_cmd(player, &cmd);
}

void df_av_player_open_detached(df_av_player* player, dd_string path, df_file_type_ref file_type, double start_position,
                                bool auto_play, df_av_session_cb cb, void* cb_ctx,
                                const dd_file_reader* optional_reader, struct df_rendered_audio_stream* rendered_stream)
{
	if (player == NULL)
	{
		refuse_open(cb, cb_ctx, rendered_stream);
		return;
	}
	df_av_delivery* delivery = delivery_create(cb, NULL, cb_ctx);
	if (cb != NULL && delivery == NULL)
	{
		refuse_open(cb, cb_ctx, rendered_stream);
		return;
	}

	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_OPEN_DETACHED;
	cmd.path = df_intern(path);
	cmd.file_type = file_type;
	cmd.pos = start_position;
	cmd.auto_play = auto_play;
	cmd.rendered_stream = rendered_stream;
	if (optional_reader != NULL)
	{
		cmd.has_reader = true;
		cmd.reader = *optional_reader;
	}
	cmd.delivery = delivery;
	enqueue_cmd(player, &cmd);
}

void df_av_player_close(df_av_player* player, df_av_session* ses, df_av_void_cb cb, void* cb_ctx)
{
	if (player == NULL)
	{
		if (cb != NULL)
		{
			cb(cb_ctx);
		}
		return;
	}
	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_CLOSE;
	cmd.ses = ses != NULL ? session_retain_mutable(ses) : NULL;
	cmd.void_cb = cb;
	cmd.cb_ctx = cb_ctx;
	enqueue_cmd(player, &cmd);
}

void df_av_player_open_frames(df_av_player* player, size_t slot, dd_string path, df_file_type_ref file_type,
                              double start_position, df_av_session_cb cb, void* cb_ctx)
{
	if (player == NULL || slot >= DF_AV_MAX_FRAME_SESSIONS)
	{
		refuse_open(cb, cb_ctx, NULL);
		return;
	}
	df_av_delivery* delivery = delivery_create(cb, NULL, cb_ctx);
	if (cb != NULL && delivery == NULL)
	{
		refuse_open(cb, cb_ctx, NULL);
		return;
	}
	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_OPEN_FRAMES;
	cmd.slot = slot;
	cmd.path = df_intern(path);
	cmd.file_type = file_type;
	cmd.pos = start_position;
	cmd.delivery = delivery;
	enqueue_cmd(player, &cmd);
}

void df_av_player_close_frames(df_av_player* player, size_t slot, df_av_session* ses)
{
	if (player == NULL || slot >= DF_AV_MAX_FRAME_SESSIONS)
	{
		return;
	}
	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_CLOSE_FRAMES;
	cmd.slot = slot;
	cmd.ses = ses != NULL ? session_retain_mutable(ses) : NULL;
	enqueue_cmd(player, &cmd);
}

void df_av_player_play(df_av_player* player, df_av_session* ses)
{
	if (player == NULL || ses == NULL)
	{
		return;
	}
	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_PLAY;
	cmd.ses = session_retain_mutable(ses);
	enqueue_cmd(player, &cmd);
}

void df_av_player_pause(df_av_player* player, df_av_session* ses)
{
	if (player == NULL || ses == NULL)
	{
		return;
	}
	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_PAUSE;
	cmd.ses = session_retain_mutable(ses);
	enqueue_cmd(player, &cmd);
}

void df_av_player_capture(df_av_player* player, df_av_session* ses, df_av_capture_cb cb, void* cb_ctx)
{
	if (cb == NULL)
	{
		return;
	}
	df_av_delivery* delivery = player != NULL ? delivery_create(NULL, cb, cb_ctx) : NULL;
	if (delivery == NULL)
	{
		/* No player to capture with, or no memory to bring a frame back in: nothing is captured. */
		df_file_load_result empty;
		df_file_load_result_init(&empty);
		cb(cb_ctx, &empty);
		df_file_load_result_free(&empty);
		return;
	}
	if (ses == NULL)
	{
		df_av_host_post_ui(&player->host, &delivery->parcel, deliver_ui);
		return;
	}

	df_av_player_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.kind = DF_AV_CMD_CAPTURE;
	cmd.ses = session_retain_mutable(ses);
	cmd.delivery = delivery;
	enqueue_cmd(player, &cmd);
}

void df_av_player_set_audio_device_id(df_av_player* player, dd_string id)
{
	sys_mutex_lock_exclusive(&player->thread_mutex);
	df_text_copy(dd_slice_of(player->audio_device_id, sizeof player->audio_device_id), id);
	sys_mutex_unlock_exclusive(&player->thread_mutex);
	wake_audio(player);
}

dd_string df_av_player_audio_device_id(df_av_player* player, dd_slice_u8 out)
{
	sys_mutex_lock_shared(&player->thread_mutex);
	const dd_string s = df_text_copy(out,
	                                 df_text_of(dd_view_of(player->audio_device_id, sizeof player->audio_device_id)));
	sys_mutex_unlock_shared(&player->thread_mutex);
	return s;
}

dd_string df_av_player_play_audio_device_id(df_av_player* player, dd_slice_u8 out)
{
	sys_mutex_lock_shared(&player->thread_mutex);
	const dd_string dev = df_text_of(dd_view_of(player->audio_device_id, sizeof player->audio_device_id));
	const dd_string src = dev.len > 0 ? dev
	                                  : df_text_of(dd_view_of(player->play_audio_device_id,
	                                                          sizeof player->play_audio_device_id));
	const dd_string s = df_text_copy(out, src);
	sys_mutex_unlock_shared(&player->thread_mutex);
	return s;
}

bool df_av_player_has_open_sessions(df_av_player* player)
{
	const df_av_session* ts = player_session_slot_load(&player->thread_session);
	if (ts != NULL)
	{
		df_av_session_release(ts);
		return true;
	}
	for (size_t i = 0; i < DF_AV_MAX_FRAME_SESSIONS; ++i)
	{
		const df_av_session* fs = player_session_slot_load(&player->frame_sessions[i]);
		if (fs != NULL)
		{
			df_av_session_release(fs);
			return true;
		}
	}
	return false;
}

static bool dequeue_cmd(df_av_player* player, df_av_player_cmd* out)
{
	sys_mutex_lock_exclusive(&player->queue_mutex);
	if (player->q.count == 0)
	{
		sys_mutex_unlock_exclusive(&player->queue_mutex);
		return false;
	}
	*out = *(const df_av_player_cmd*)df_array_at(&player->q, 0);
	df_array_remove(&player->q, 0);
	sys_mutex_unlock_exclusive(&player->queue_mutex);
	return true;
}

bool df_av_player_run_queued_commands(df_av_player* player)
{
	df_av_player_cmd cmd;
	while (true)
	{
		/* Before taking one: what is left goes with the player, on the thread that destroys it, where a callback
		   hearing of the drop may touch what that thread owns. */
		if (df_av_is_closing())
		{
			return false;
		}
		if (!dequeue_cmd(player, &cmd))
		{
			break;
		}

		switch (cmd.kind)
		{
		case DF_AV_CMD_SEEK:
		{
			sys_mutex_lock_shared(&cmd.ses->timing_mutex);
			const uint64_t latest = cmd.ses->queued_seeks;
			sys_mutex_unlock_shared(&cmd.ses->timing_mutex);
			if (cmd.ticket == latest)
			{
				player_seek_impl(player, cmd.ses, cmd.pos, cmd.scrubbing);
			}
			break;
		}
		case DF_AV_CMD_OPEN:
		{
			(void)df_loading_media_inc();
			struct df_rendered_audio_stream* rs = cmd.rendered_stream;
			cmd.rendered_stream = NULL;
			df_av_session* ses = player_open_impl(player, cmd.path, cmd.file_type, cmd.pos, cmd.auto_play,
			                                      cmd.video_track, cmd.audio_track, cmd.can_use_hw,
			                                      cmd.gpu_presentation, cmd.use_last_played_pos && !cmd.has_start_at,
			                                      false, &cmd.owned_file, NULL, rs, cmd.subtitles);
			if (ses != NULL && cmd.has_start_at)
			{
				player_seek_impl(player, ses, cmd.start_at, false);
			}
			if (cmd.delivery != NULL)
			{
				deliver_session(&player->host, cmd.delivery, ses);
				cmd.delivery = NULL;
			}
			if (ses != NULL)
			{
				df_av_session_release(ses);
			}
			(void)df_loading_media_dec();
			break;
		}
		case DF_AV_CMD_OPEN_DETACHED:
		{
			(void)df_loading_media_inc();
			struct df_rendered_audio_stream* rs = cmd.rendered_stream;
			cmd.rendered_stream = NULL;
			df_av_session* ses = player_open_impl(player, cmd.path, cmd.file_type, cmd.pos, cmd.auto_play, -1, -1,
			                                      false, false, false, false, NULL, cmd.has_reader ? &cmd.reader : NULL,
			                                      rs, NULL);
			if (ses != NULL)
			{
				df_av_session_remembers_position(ses, false);
				if (cmd.pos > 0.0)
				{
					df_av_session_seek(ses, cmd.pos, false, false);
				}
			}
			if (cmd.delivery != NULL)
			{
				deliver_session(&player->host, cmd.delivery, ses);
				cmd.delivery = NULL;
			}
			if (ses != NULL)
			{
				df_av_session_release(ses);
			}
			(void)df_loading_media_dec();
			break;
		}
		case DF_AV_CMD_CLOSE:
		{
			player_close_impl(player, cmd.ses, cmd.void_cb, cmd.cb_ctx);
			cmd.void_cb = NULL;
			cmd.cb_ctx = NULL;
			break;
		}
		case DF_AV_CMD_OPEN_FRAMES:
		{
			(void)df_loading_media_inc();
			df_av_session* ses = player_open_frames_impl(player, cmd.slot, cmd.path, cmd.file_type, cmd.pos);
			if (cmd.delivery != NULL)
			{
				deliver_session(&player->host, cmd.delivery, ses);
				cmd.delivery = NULL;
			}
			if (ses != NULL)
			{
				df_av_session_release(ses);
			}
			(void)df_loading_media_dec();
			break;
		}
		case DF_AV_CMD_CLOSE_FRAMES:
		{
			if (cmd.ses != NULL)
			{
				df_av_session_close(cmd.ses, false);
				player_session_slot_clear(&player->frame_sessions[cmd.slot], cmd.ses);
			}
			wake_reader(player);
			wake_video(player);
			break;
		}
		case DF_AV_CMD_PLAY:
		{
			player_play_impl(player, cmd.ses);
			break;
		}
		case DF_AV_CMD_PAUSE:
		{
			player_pause_impl(player, cmd.ses);
			break;
		}
		case DF_AV_CMD_CAPTURE:
		{
			if (cmd.delivery != NULL)
			{
				deliver_capture(&player->host, cmd.delivery, df_av_session_capture_first_frame(cmd.ses));
				cmd.delivery = NULL;
			}
			break;
		}
		}

		cmd_free(&cmd);
	}

	return true;
}
