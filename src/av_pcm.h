// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Native music renderers presented to the existing player as short, seekable PCM WAV reads.

#ifndef DF_AV_PCM_H
#define DF_AV_PCM_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_av_media_info;

enum
{
	DF_RENDERED_AUDIO_PACKET_BYTES = 1024,
	DF_RENDERED_AUDIO_WAV_HEADER_BYTES = 44,
	DF_RENDERED_AUDIO_MAX_READ_BYTES = 8192
};

typedef struct df_rendered_audio_format
{
	int32_t sample_rate;
	int32_t channels;
} df_rendered_audio_format;

typedef enum df_pcm_sample_type
{
	DF_PCM_SAMPLE_I16 = 0,
	DF_PCM_SAMPLE_F32 = 1
} df_pcm_sample_type;

/* Operations for a native music renderer (SID or tracker). Counts are sample frames; stereo output is interleaved. */
typedef struct df_pcm_render_ops
{
	bool (*load)(void* ctx);
	df_rendered_audio_format (*format)(const void* ctx);
	uint64_t (*sample_count)(void* ctx);
	size_t (*read)(void* ctx, uint64_t first, dd_slice_u8 out);
	dd_string (*path)(const void* ctx);
	void (*describe)(void* ctx, struct df_av_media_info* info);
	void (*release)(void* ctx);
} df_pcm_render_ops;

typedef struct df_rendered_audio_stream df_rendered_audio_stream;

/* Creates a WAV-framed stream over ops and ctx. Returns NULL on allocation failure or invalid arguments.
   Caller owns the returned stream and must free it with df_rendered_audio_stream_destroy. */
df_rendered_audio_stream* df_rendered_audio_stream_create(const df_pcm_render_ops* ops, void* ctx,
                                                          df_pcm_sample_type sample_type);

/* Destroys the stream, calling ops->release(ctx) if non-NULL. NULL is ignored. */
void df_rendered_audio_stream_destroy(df_rendered_audio_stream* stream);

/* Returns a dd_file_reader whose ctx is stream (valid until stream is destroyed). */
dd_file_reader df_rendered_audio_stream_reader(df_rendered_audio_stream* stream);

/* Total byte size of the WAV stream (44-byte header + PCM data), or 0 if loading fails. */
uint64_t df_rendered_audio_stream_size(df_rendered_audio_stream* stream);

/* Reads up to out.len bytes starting at byte offset into out. Returns bytes read. */
size_t df_rendered_audio_stream_read_at(df_rendered_audio_stream* stream, uint64_t offset, dd_slice_u8 out);

/* Returns the underlying file path from the renderer. */
dd_string df_rendered_audio_stream_path(const df_rendered_audio_stream* stream);

/* Populates info with the renderer's native metadata and codec description. */
void df_rendered_audio_stream_describe(const df_rendered_audio_stream* stream, struct df_av_media_info* info);

/* Returns true if reader_ctx is an active df_rendered_audio_stream. Thread-safe. */
bool df_is_rendered_audio_stream(const void* reader_ctx);

/* Calls describe on reader_ctx if it is an active df_rendered_audio_stream. Thread-safe. */
void df_describe_rendered_audio_stream(const void* reader_ctx, struct df_av_media_info* info);

#ifdef __cplusplus
}
#endif

#endif
