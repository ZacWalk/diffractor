// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Audio spectrum FFT, logarithmic frequency binning, and refresh-rate-independent
// attack/decay smoothing for the audio visualiser.

#include "av_visualizer.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/sync.h"

#include <math.h>
#include <string.h>

static sys_mutex g_freq_scale_mutex;
static uint32_t g_freq_scale_ready = 0;
static uint32_t g_freq_scale_init_count = 0;
static int32_t g_freq_scale[DF_AV_VISUALIZER_BAR_COUNT + 1];

static void ensure_frequency_scale(void)
{
	if (sys_atomic_load_u32(&g_freq_scale_ready) != 0)
	{
		return;
	}

	sys_mutex_lock_exclusive(&g_freq_scale_mutex);
	if (g_freq_scale_ready == 0)
	{
		const double min_bin = 1.0;
		const double max_bin = (double)(DF_AV_FFT_BUFFER_SIZE / 2);
		const double ratio = max_bin / min_bin;

		g_freq_scale[0] = 1;
		for (size_t i = 1; i <= DF_AV_VISUALIZER_BAR_COUNT; ++i)
		{
			const double t = (double)i / (double)DF_AV_VISUALIZER_BAR_COUNT;
			int32_t bin = (int32_t)llround(min_bin * pow(ratio, t));
			if (bin <= g_freq_scale[i - 1])
			{
				bin = g_freq_scale[i - 1] + 1;
			}
			if (bin > DF_AV_FFT_BUFFER_SIZE / 2)
			{
				bin = DF_AV_FFT_BUFFER_SIZE / 2;
			}
			g_freq_scale[i] = bin;
		}

		sys_atomic_add_u32(&g_freq_scale_init_count, 1);
		sys_atomic_store_u32(&g_freq_scale_ready, 1);
	}
	sys_mutex_unlock_exclusive(&g_freq_scale_mutex);
}

const int32_t* df_av_visualizer_frequency_scale(void)
{
	ensure_frequency_scale();
	return g_freq_scale;
}

uint32_t df_av_visualizer_frequency_scale_init_count(void)
{
	return sys_atomic_load_u32(&g_freq_scale_init_count);
}

/* In-place radix-2 Cooley-Tukey FFT on DF_AV_FFT_BUFFER_SIZE complex samples. */
static void fft_radix2(float* real, float* imag)
{
	const size_t n = DF_AV_FFT_BUFFER_SIZE;
	size_t j = 0;

	for (size_t i = 0; i < n; ++i)
	{
		if (i < j)
		{
			const float tr = real[i];
			const float ti = imag[i];
			real[i] = real[j];
			imag[i] = imag[j];
			real[j] = tr;
			imag[j] = ti;
		}
		size_t bit = n >> 1;
		while (bit > 0 && (j & bit) != 0)
		{
			j ^= bit;
			bit >>= 1;
		}
		j |= bit;
	}

	const double two_pi = 6.28318530717958647692;
	for (size_t len = 2; len <= n; len <<= 1)
	{
		const double angle = -two_pi / (double)len;
		const float wlen_r = (float)cos(angle);
		const float wlen_i = (float)sin(angle);
		const size_t half = len >> 1;

		for (size_t i = 0; i < n; i += len)
		{
			float wr = 1.0f;
			float wi = 0.0f;

			for (size_t k = 0; k < half; ++k)
			{
				const size_t even = i + k;
				const size_t odd = even + half;
				const float tr = wr * real[odd] - wi * imag[odd];
				const float ti = wr * imag[odd] + wi * real[odd];

				real[odd] = real[even] - tr;
				imag[odd] = imag[even] - ti;
				real[even] += tr;
				imag[even] += ti;

				const float next_wr = wr * wlen_r - wi * wlen_i;
				wi = wr * wlen_i + wi * wlen_r;
				wr = next_wr;
			}
		}
	}
}

static void push_frame(df_av_visualizer* self, const df_av_visualizer_frame* frame)
{
	if (self->count == DF_AV_VISUALIZER_QUEUE_CAP)
	{
		self->head = (self->head + 1) % DF_AV_VISUALIZER_QUEUE_CAP;
		--self->count;
	}
	const size_t tail = (self->head + self->count) % DF_AV_VISUALIZER_QUEUE_CAP;
	self->queue[tail] = *frame;
	++self->count;
}

void df_av_visualizer_init(df_av_visualizer* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof(*self));
	ensure_frequency_scale();
}

void df_av_visualizer_clear(df_av_visualizer* self)
{
	LD_CHECK(self != NULL);
	self->head = 0;
	self->count = 0;
	memset(&self->current, 0, sizeof(self->current));
	memset(&self->target, 0, sizeof(self->target));
	memset(self->levels, 0, sizeof self->levels);
	self->last_step_time = 0.0;
	self->has_stepped = false;
}

size_t df_av_visualizer_update(df_av_visualizer* self, dd_view_i16 stereo, int32_t sample_rate, double time)
{
	LD_CHECK(self != NULL);
	ensure_frequency_scale();

	const size_t frames = stereo.len / 2u;
	if (stereo.p == NULL || frames < DF_AV_FFT_BUFFER_SIZE || sample_rate <= 0)
	{
		return 0;
	}

	const double two_pi = 6.28318530717958647692;
	size_t consumed = 0;

	while (consumed + DF_AV_FFT_BUFFER_SIZE <= frames)
	{
		df_av_visualizer_frame frame;
		memset(&frame, 0, sizeof(frame));
		frame.time = time + ((double)consumed + DF_AV_FFT_BUFFER_SIZE / 2.0) / (double)sample_rate;

		for (size_t ch = 0; ch < 2; ++ch)
		{
			float real[DF_AV_FFT_BUFFER_SIZE];
			float imag[DF_AV_FFT_BUFFER_SIZE];

			for (size_t i = 0; i < DF_AV_FFT_BUFFER_SIZE; ++i)
			{
				const float window = 0.5f *
				                     (1.0f - (float)cos(two_pi * (double)i / (double)(DF_AV_FFT_BUFFER_SIZE - 1)));
				const float sample = (float)stereo.p[(consumed + i) * 2 + ch] / 32768.0f;
				real[i] = sample * window;
				imag[i] = 0.0f;
			}

			fft_radix2(real, imag);

			for (size_t b = 0; b < DF_AV_VISUALIZER_BAR_COUNT; ++b)
			{
				const int32_t bin_start = g_freq_scale[b];
				const int32_t bin_end = g_freq_scale[b + 1];
				float peak = 0.0f;

				for (int32_t k = bin_start; k < bin_end; ++k)
				{
					const float mag = sqrtf(real[k] * real[k] + imag[k] * imag[k]) / (float)(DF_AV_FFT_BUFFER_SIZE / 2);
					if (mag > peak)
					{
						peak = mag;
					}
				}

				const int32_t scaled = df_clamp_i32((int32_t)lroundf(peak * 1000.0f), 0, 1000);
				frame.data[ch][b] = scaled;
			}
		}

		push_frame(self, &frame);
		consumed += DF_AV_FFT_BUFFER_SIZE;
	}

	return consumed;
}

bool df_av_visualizer_step(df_av_visualizer* self, double time)
{
	LD_CHECK(self != NULL);
	ensure_frequency_scale();

	double dt = 0.016;
	if (self->has_stepped)
	{
		dt = df_clamp_f64(time - self->last_step_time, 0.0, 0.25);
	}
	self->last_step_time = time;
	self->has_stepped = true;

	df_av_visualizer_frame target;
	memset(&target, 0, sizeof(target));
	bool have_target = false;

	/* Decode runs ahead of the speakers. Keep future windows queued even on a second paint. */
	while (self->count > 0)
	{
		const df_av_visualizer_frame* front = &self->queue[self->head];
		if (front->time > time)
		{
			break;
		}
		/* Preserve short transients between paints, not peaks from before a UI stall. */
		if (!have_target || time - self->target.time > 0.050)
		{
			target = *front;
		}
		else
		{
			for (size_t ch = 0; ch < 2; ++ch)
			{
				for (size_t b = 0; b < DF_AV_VISUALIZER_BAR_COUNT; ++b)
				{
					target.data[ch][b] = df_max_i32(target.data[ch][b], front->data[ch][b]);
				}
			}
		}
		self->target = *front;
		have_target = true;
		self->head = (self->head + 1) % DF_AV_VISUALIZER_QUEUE_CAP;
		--self->count;
	}

	if (!have_target && self->count != 0 && time - self->target.time <= 0.050)
	{
		target = self->target;
	}

	/* Exponential attack/decay independent of refresh rate. */
	const double attack_alpha = 1.0 - exp(-dt / 0.020);
	const double decay_alpha = 1.0 - exp(-dt / 0.120);
	bool any_active = have_target;

	for (size_t ch = 0; ch < 2; ++ch)
	{
		for (size_t b = 0; b < DF_AV_VISUALIZER_BAR_COUNT; ++b)
		{
			const double cur = self->levels[ch][b];
			const double tgt = (double)target.data[ch][b];
			const double alpha = tgt > cur ? attack_alpha : decay_alpha;
			self->levels[ch][b] = cur + (tgt - cur) * alpha;
			const int32_t next = df_clamp_i32((int32_t)llround(self->levels[ch][b]), 0, 1000);
			any_active = any_active || self->current.data[ch][b] != 0 || next > 0;
			self->current.data[ch][b] = next;
		}
	}

	self->current.time = time;
	return any_active;
}

void df_av_visualizer_test_push_frame(df_av_visualizer* self, const df_av_visualizer_frame* frame)
{
	LD_CHECK(self != NULL);
	LD_CHECK(frame != NULL);
	push_frame(self, frame);
}

df_av_visualizer_frame df_av_visualizer_test_current_frame(const df_av_visualizer* self)
{
	LD_CHECK(self != NULL);
	return self->current;
}
