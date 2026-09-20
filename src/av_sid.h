// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SID tunes as audio the player plays like any other file. lib64's render emulates a tune, keeps each
// frame's SID registers beside its samples for the SID monitor, and finds how long a tune lasts by running it apart
// (lib64/sid_render.h); here the samples reach FFmpeg as a WAV stream, so the session's clock, pause, seeking
// and end need nothing of their own, and the stream is described as the index describes the file.

#ifndef DF_AV_SID_H
#define DF_AV_SID_H

#include "av_pcm.h"
#include "lib64/sid_render.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Refcounted wrapper around lib64's c64_sid_render and its sys_mutex locks. */
typedef struct df_av_sid_render df_av_sid_render;

/* Creates a new SID render for path, song (0 for the tune's own start song), and declared stream length seconds
   (e.g. C64_SID_STREAM_SECONDS). Returns NULL on failure. Caller holds 1 reference; release with
   df_av_sid_render_release. */
df_av_sid_render* df_own_sid_render(dd_string path, int32_t song, double seconds);

const df_av_sid_render* df_av_sid_render_retain(const df_av_sid_render* render);
void df_av_sid_render_release(const df_av_sid_render* render);

/* Whether a retained render has another holder. Callers guard publication of new references separately. */
bool df_av_sid_render_is_shared(const df_av_sid_render* render);

/* Returns the underlying lib64 c64_sid_render* for monitor queries. Valid while render is retained. */
c64_sid_render* df_av_sid_render_handle(df_av_sid_render* render);

/* Scans the tune's duration in the background and publishes it to render via c64_sid_render_set_length.
   Stops early if cancel advances past generation. Returns true if a finite end was found. */
bool df_finish_sid_length(df_av_sid_render* render, const df_cancel* cancel, uint32_t generation);

/* Opens a WAV-framed df_rendered_audio_stream reading from render (retaining render for the stream's lifetime).
   Returns NULL if render is NULL or allocation fails. */
df_rendered_audio_stream* df_open_sid_audio_stream(df_av_sid_render* render);

#ifdef __cplusplus
}
#endif

#endif
