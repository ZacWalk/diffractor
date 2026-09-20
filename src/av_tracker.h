// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Direct libopenmpt playback with bounded PCM and immutable pattern/sample monitor snapshots - how far
// through its row each is, and the patterns either side - how the patterns use the module's samples and
// instruments, and which channels they leave empty.

#ifndef DF_AV_TRACKER_H
#define DF_AV_TRACKER_H

#include "av_pcm.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_TRACKER_SAMPLE_RATE = 48000,
	/* libopenmpt numbers notes from 1, C-0, to 128; the values above them are commands such as note off and cut. */
	DF_TRACKER_HIGHEST_NOTE = 128
};

bool df_is_tracker_extension(dd_string extension);

/* How the patterns play one sample or instrument: how many notes start it, the lowest and highest of them, and
   on how many channels. A sample no note plays has none of these. */
typedef struct df_tracker_bank_use
{
	int32_t notes;
	int32_t lowest;
	int32_t highest;
	int32_t channels;
} df_tracker_bank_use;

typedef struct df_tracker_tune_details
{
	df_shared shared; /* kind DF_SHARED_TRACKER_DETAILS */
	dd_string title;
	dd_string artist;
	dd_string type;
	dd_string tracker;
	dd_string message;
	dd_string date;
	/* One of the module's pattern cells as the decoder writes it - note, instrument, volume and effect - which it
	   writes at one width for the whole module, so this is what the pattern grid is sized by. */
	dd_string cell;
	df_array channels;       /* dd_string */
	df_array empty_channels; /* uint8_t (0 or 1); empty when too large */
	df_array samples;        /* dd_string */
	df_array instruments;    /* dd_string */
	df_array sample_use;     /* df_tracker_bank_use */
	df_array instrument_use; /* df_tracker_bank_use */
	df_array orders;         /* int32_t */
	double duration;
	int32_t patterns;
	dd_arena arena; /* owns strings */
} df_tracker_tune_details;

const df_tracker_tune_details* df_tracker_tune_details_retain(const df_tracker_tune_details* d);
void df_tracker_tune_details_release(const df_tracker_tune_details* d);

typedef struct df_tracker_channel_mix
{
	df_array muted; /* uint8_t (0 or 1) */
	int32_t solo;   /* -1: no solo */
} df_tracker_channel_mix;

void df_tracker_channel_mix_init(df_tracker_channel_mix* mix);
void df_tracker_channel_mix_free(df_tracker_channel_mix* mix);
dd_status df_tracker_channel_mix_copy(df_tracker_channel_mix* dst, const df_tracker_channel_mix* src);
bool df_tracker_channel_mix_equal(const df_tracker_channel_mix* a, const df_tracker_channel_mix* b);
bool df_tracker_channel_mix_is_silent(const df_tracker_channel_mix* mix, int32_t channel);

typedef struct df_tracker_pattern_cell
{
	dd_string text;
	dd_string highlight;
	int32_t instrument;
} df_tracker_pattern_cell;

typedef struct df_tracker_pattern
{
	df_shared shared; /* kind DF_SHARED_TRACKER_PATTERN */
	int32_t index;
	int32_t rows;
	int32_t channels;
	df_array cells; /* df_tracker_pattern_cell */
	dd_arena text_arena;
} df_tracker_pattern;

const df_tracker_pattern* df_tracker_pattern_retain(const df_tracker_pattern* p);
void df_tracker_pattern_release(const df_tracker_pattern* p);

typedef struct df_tracker_frame_state
{
	int32_t order;
	int32_t row;
	/* How far through the row the moment is, from 0 as it starts towards 1 as the next does. */
	double row_progress;
	int32_t speed;
	double tempo;
	df_array levels; /* float */
	const df_tracker_pattern* pattern;
	/* The pattern played before this one, and the last of its rows played; and the pattern the order list plays
	   after it. NULL where there is none. */
	const df_tracker_pattern* previous_pattern;
	int32_t previous_row;
	const df_tracker_pattern* next_pattern;
} df_tracker_frame_state;

void df_tracker_frame_state_init(df_tracker_frame_state* state);
void df_tracker_frame_state_free(df_tracker_frame_state* state);
dd_status df_tracker_frame_state_copy(df_tracker_frame_state* dst, const df_tracker_frame_state* src);

typedef struct df_tracker_tune_render df_tracker_tune_render;

/* Creates a tracker render for path. optional_file may be NULL (in which case load() reads path from disk).
   If non-NULL, optional_file is borrowed during load() (caller must keep it valid until load() completes).
   Returns NULL on allocation failure. Caller holds 1 reference; release with df_tracker_tune_render_release. */
df_tracker_tune_render* df_tracker_tune_render_create(dd_string path, const dd_file_reader* optional_file);
const df_tracker_tune_render* df_tracker_tune_render_retain(const df_tracker_tune_render* render);
void df_tracker_tune_render_release(const df_tracker_tune_render* render);

bool df_tracker_tune_render_load(df_tracker_tune_render* render);
df_rendered_audio_format df_tracker_tune_render_format(const df_tracker_tune_render* render);
uint64_t df_tracker_tune_render_sample_count(df_tracker_tune_render* render);
size_t df_tracker_tune_render_read(df_tracker_tune_render* render, uint64_t first, dd_slice_f32 out);
dd_string df_tracker_tune_render_path(const df_tracker_tune_render* render);
void df_tracker_tune_render_describe(df_tracker_tune_render* render, struct df_av_media_info* info);

/* Returns a retained reference to the tune details, or NULL if not yet loaded. Caller must release. */
const df_tracker_tune_details* df_tracker_tune_render_details(df_tracker_tune_render* render);

/* Populates out (caller must have initialized or will overwrite via df_tracker_frame_state_free/init) with the
   snapshot at seconds. Returns false if unavailable. Caller must call df_tracker_frame_state_free(out). */
bool df_tracker_tune_render_frame_at(df_tracker_tune_render* render, double seconds, df_tracker_frame_state* out);

uint64_t df_tracker_tune_render_revision(df_tracker_tune_render* render);
void df_tracker_tune_render_mix(df_tracker_tune_render* render, const df_tracker_channel_mix* mix);

/* Opens a WAV-framed df_rendered_audio_stream reading from render (retaining render for the stream's lifetime). */
df_rendered_audio_stream* df_open_tracker_audio_stream(df_tracker_tune_render* render);

#ifdef __cplusplus
}
#endif

#endif
