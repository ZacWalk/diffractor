// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Audio spectrum data and its FFT/bar computation for the audio visualiser.
// Drawing is handled by libdesktop's UI_CHART spectrum style or a UI canvas.

#ifndef DF_AV_VISUALIZER_H
#define DF_AV_VISUALIZER_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_AV_FFT_BUFFER_SIZE_LOG = 10,
	DF_AV_FFT_BUFFER_SIZE = 1024,
	DF_AV_VISUALIZER_BAR_COUNT = 32,
	/* The player buffers a second of PCM plus device lead and a final second of silence. */
	DF_AV_VISUALIZER_QUEUE_CAP = 128,
	DF_AV_VISUALIZER_MIN_SAMPLE_BYTES = DF_AV_FFT_BUFFER_SIZE * 4
};

/* One spectrum snapshot at a presentation time: stereo bar levels in [0, 1000]. */
typedef struct df_av_visualizer_frame
{
	double time;
	int32_t data[2][DF_AV_VISUALIZER_BAR_COUNT];
} df_av_visualizer_frame;

/* Spectrum analyser state. Zero-initialized or initialized with df_av_visualizer_init.
   Not thread-safe; call from the owning player/UI context. */
typedef struct df_av_visualizer
{
	df_av_visualizer_frame queue[DF_AV_VISUALIZER_QUEUE_CAP];
	size_t head;
	size_t count;
	df_av_visualizer_frame current;
	df_av_visualizer_frame target;
	double levels[2][DF_AV_VISUALIZER_BAR_COUNT];
	double last_step_time;
	bool has_stepped;
} df_av_visualizer;

/* Resets the visualizer state to empty. */
void df_av_visualizer_init(df_av_visualizer* self);

/* Clears all queued frames and resets the current bars to zero. */
void df_av_visualizer_clear(df_av_visualizer* self);

/* Analyses interleaved 16-bit stereo PCM samples (2 samples per frame) at sample_rate and queues spectrum frames
   timestamped from time. Returns the number of stereo sample frames consumed. */
size_t df_av_visualizer_update(df_av_visualizer* self, dd_view_i16 stereo, int32_t sample_rate, double time);

/* Advances the smoothed bar levels toward the queued frames up to time.
   Returns true if the current frame is non-zero or updated. */
bool df_av_visualizer_step(df_av_visualizer* self, double time);

/* Returns the immutable logarithmic frequency bin edge table of length DF_AV_VISUALIZER_BAR_COUNT + 1.
   Initialized once on first call, thread-safe. */
const int32_t* df_av_visualizer_frequency_scale(void);

/* Returns how many times the frequency scale table has been initialized (at most 1). */
uint32_t df_av_visualizer_frequency_scale_init_count(void);

/* Pushes a synthetic frame into the queue for testing. */
void df_av_visualizer_test_push_frame(df_av_visualizer* self, const df_av_visualizer_frame* frame);

/* Returns the current smoothed frame. */
df_av_visualizer_frame df_av_visualizer_test_current_frame(const df_av_visualizer* self);

#ifdef __cplusplus
}
#endif

#endif
