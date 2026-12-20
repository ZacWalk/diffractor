// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Audio output interface and buffer management. Defines audio format structures,
// sample buffering, and audio device format conversion over libdesktop's platform/audio.h.

#ifndef DF_AV_SOUND_H
#define DF_AV_SOUND_H

#include "df_base.h"
#include "libdesktop/platform/audio.h"
#include "model_property.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct AVChannelLayout;

/* Refcounted wrapper around FFmpeg's AVChannelLayout so audio format records can be copied by value
   without exposing FFmpeg's layout header. */
typedef struct df_channel_layout df_channel_layout;

const df_channel_layout* df_channel_layout_retain(const df_channel_layout* layout);
void df_channel_layout_release(const df_channel_layout* layout);

/* Returns the underlying FFmpeg AVChannelLayout* (valid while layout is retained), or NULL. */
const struct AVChannelLayout* df_channel_layout_handle(const df_channel_layout* layout);

/* Default channel layout for num_channels. Caller holds 1 reference; release with df_channel_layout_release. */
const df_channel_layout* df_av_get_def_channel_layout(int32_t num_channels);

/* An endpoint's layout: channels per frame, placed by its speaker mask where the two agree.
   Caller holds 1 reference; release with df_channel_layout_release. */
const df_channel_layout* df_av_get_channel_layout(uint64_t mask, int32_t channels);

/* Audio stream / endpoint format. channel_layout is retained when non-NULL. */
typedef struct df_audio_info
{
	uint32_t sample_rate;
	df_audio_sample_t sample_fmt;
	const df_channel_layout* channel_layout;
} df_audio_info;

void df_audio_info_init(df_audio_info* info);
void df_audio_info_free(df_audio_info* info);
df_audio_info df_audio_info_copy(const df_audio_info* src);
bool df_audio_info_eq(const df_audio_info* lhs, const df_audio_info* rhs);
uint32_t df_audio_info_bytes_per_second(const df_audio_info* info);
uint32_t df_audio_info_channel_count(const df_audio_info* info);
uint32_t df_audio_info_bytes_per_sample(const df_audio_info* info);

/* An endpoint's mix format as the buffers and the mixer take it. Caller must free with df_audio_info_free. */
df_audio_info df_av_audio_info(pf_audio_format format);

enum
{
	DF_AUDIO_BUFFER_ALIGNMENT = 16,
	DF_AUDIO_BUFFER_PADDING = 64
};

/* Ring-like linear PCM buffer used between the resampler and pf_audio_output. Single-owner; not thread-safe. */
typedef struct df_audio_buffer
{
	int32_t gen;
	uint8_t* raw_data;
	size_t raw_size;
	const dd_allocator* alloc;
	uint8_t* data;
	uint32_t size;
	uint32_t start_pos;
	uint32_t end_pos;
	double time;
	df_audio_info format;
} df_audio_buffer;

/* Initializes an empty buffer (zeroed, gen = -1). */
void df_audio_buffer_init_empty(df_audio_buffer* self);

/* Allocates or resizes the buffer for format_in (4 seconds of audio). Refused, holds nothing and plays silence. */
void df_audio_buffer_init(df_audio_buffer* self, const df_audio_info* format_in);

/* Releases the buffer's memory and format. */
void df_audio_buffer_free(df_audio_buffer* self);

bool df_audio_buffer_is_empty(const df_audio_buffer* self);
bool df_audio_buffer_should_fill(const df_audio_buffer* self);
uint32_t df_audio_buffer_used_bytes(const df_audio_buffer* self);
dd_view_u8 df_audio_buffer_cdata(const df_audio_buffer* self);

/* Hands the endpoint as many of the samples as it has room for; what it takes leaves the buffer. */
void df_audio_buffer_write_to(df_audio_buffer* self, pf_audio_output* device);

uint32_t df_audio_buffer_avail_bytes(const df_audio_buffer* self);
uint32_t df_audio_buffer_bytes_per_sample(const df_audio_buffer* self);
uint32_t df_audio_buffer_bytes_per_second(const df_audio_buffer* self);
int32_t df_audio_buffer_generation(const df_audio_buffer* self);

void df_audio_buffer_clear(df_audio_buffer* self);
void df_audio_buffer_remove(df_audio_buffer* self, uint32_t bytes_to_remove);
void df_audio_buffer_append(df_audio_buffer* self, dd_view_u8 data_in, double time_in, int32_t generation_in);
void df_audio_buffer_append_blank_second(df_audio_buffer* self);

/* Linearly ramps the last seconds of buffered audio down to silence so a clip that ends on a non-zero
   sample does not produce an audible click when the following silence (or stop) begins. */
void df_audio_buffer_apply_fade_out(df_audio_buffer* self, double seconds);

/* The same ramp at the head of the buffer: a device started on a non-zero sample steps the output away
   from silence, which the speaker reproduces as a pop. */
void df_audio_buffer_apply_fade_in(df_audio_buffer* self, double seconds);

double df_audio_buffer_end_time(const df_audio_buffer* self);
double df_audio_buffer_start_time(const df_audio_buffer* self);
double df_audio_buffer_seconds(const df_audio_buffer* self);

#ifdef __cplusplus
}
#endif

#endif
