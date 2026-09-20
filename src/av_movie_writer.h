// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: How Diffractor writes a movie. df_create_movie_writer is the seam every caller uses: on Windows it is
// the system's, Media Foundation's H.264 and AAC, and on Linux, where the system has no encoder to ask, it is
// FFmpeg's own writer - AV1 by libaom and AAC by FFmpeg's encoder, in an MP4 - which av_movie_writer.c implements.

#ifndef DF_AV_MOVIE_WRITER_H
#define DF_AV_MOVIE_WRITER_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_movie_writer_request
{
	dd_string path;
	ld_size extent;
	int32_t frame_rate;
	int32_t video_bitrate;
	bool with_audio;
	int32_t channels;
	int32_t sample_rate;
	int32_t audio_bitrate;
} df_movie_writer_request;

typedef struct df_movie_writer df_movie_writer;

typedef struct df_movie_writer_ops
{
	void (*destroy)(df_movie_writer* writer);
	bool (*write_frame)(df_movie_writer* writer, const df_image* image, double time);
	bool (*write_audio)(df_movie_writer* writer, dd_view_i16 samples, double time);
	bool (*close)(df_movie_writer* writer);
	void (*abandon)(df_movie_writer* writer);
	dd_string (*last_error)(df_movie_writer* writer, dd_slice_u8 out);
} df_movie_writer_ops;

struct df_movie_writer
{
	const df_movie_writer_ops* ops;
};

/* Whether this system can write a movie (implemented per platform). */
bool df_can_write_movies(void);

/* Creates a movie writer for request, or NULL on failure (implemented per platform). */
df_movie_writer* df_create_movie_writer(const df_movie_writer_request* request);

void df_movie_writer_destroy(df_movie_writer* writer);
bool df_movie_writer_write_frame(df_movie_writer* writer, const df_image* image, double time);
bool df_movie_writer_write_audio(df_movie_writer* writer, dd_view_i16 samples, double time);
bool df_movie_writer_close(df_movie_writer* writer);
void df_movie_writer_abandon(df_movie_writer* writer);
dd_string df_movie_writer_last_error(df_movie_writer* writer, dd_slice_u8 out);

/* FFmpeg's writer, whose encoders are those of the FFmpeg the build configured. */
bool df_av_can_write_movies(void);
df_movie_writer* df_av_create_movie_writer(const df_movie_writer_request* request);

/* The video bitrate a request that gives none is written at. */
int32_t df_av_default_movie_bitrate(ld_size extent, int32_t frame_rate);

#ifdef __cplusplus
}
#endif

#endif
