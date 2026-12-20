// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Animated plasma backdrop. Generates the cycling colour field drawn behind the
// application mark, fading between colour and the sidebar tone as background work starts or stops,
// and drifting slowly once faded.

#include "ui_plasma.h"

#include <math.h>
#include <string.h>

static const double DF_PLASMA_PI = 3.14159265358979323846;

static inline uint8_t plasma_phase_to_u8(double v)
{
	return (uint8_t)((int32_t)v & 0xff);
}

static inline int32_t plasma_round_i32(double v)
{
	return (int32_t)llround(v);
}

static inline uint32_t plasma_average_bgrx(uint32_t c1, uint32_t c2)
{
	const uint32_t b = ((c1 & 0xFFu) + (c2 & 0xFFu)) >> 1;
	const uint32_t g = (((c1 >> 8) & 0xFFu) + ((c2 >> 8) & 0xFFu)) >> 1;
	const uint32_t r = (((c1 >> 16) & 0xFFu) + ((c2 >> 16) & 0xFFu)) >> 1;
	return b | (g << 8) | (r << 16) | UINT32_C(0xFF000000);
}

static void plasma_step_pixels(df_plasma* self)
{
	uint8_t t1 = plasma_phase_to_u8(self->phase * DF_PLASMA_T1_PER_SECOND);
	uint8_t t2 = plasma_phase_to_u8(-self->phase * DF_PLASMA_T1_PER_SECOND);
	const uint8_t t3_start = plasma_phase_to_u8(self->phase * DF_PLASMA_T3_PER_SECOND);
	const uint8_t t4_start = plasma_phase_to_u8(-self->phase * DF_PLASMA_T3_PER_SECOND);

	for (int32_t y = 0; y < DF_PLASMA_HEIGHT; ++y)
	{
		uint8_t t3 = t3_start;
		uint8_t t4 = t4_start;

		const int32_t t = self->cosinus[t1] + self->cosinus[t2];
		uint32_t* d = (uint32_t*)(self->pixels + (size_t)y * DF_PLASMA_STRIDE);

		for (int32_t x = 0; x < DF_PLASMA_WIDTH; ++x)
		{
			const uint32_t idx = (uint32_t)((t + self->cosinus[t3++] + self->cosinus[t4]) >> 2) & 0xffu;
			*d++ = self->palette[idx];
			t4 += 2;
		}

		t1 += 2;
		t2 += 1;
	}
}

static void plasma_init_palette(df_plasma* self)
{
	const double fc = (double)DF_PLASMA_FADE_MAX - self->fade;

	/* Palette entries are stored blue first because they upload as DD_PIXEL_BGRX8.
	   Tone the faded colour to be blue like the app. */
	const double fb = self->fade * (double)0x24;
	const double fg = self->fade * (double)0x22;
	const double fr = self->fade * (double)0x20;
	const double cd = (double)DF_PLASMA_FADE_MAX * 3.0 * (double)0x24;

	for (int32_t i = 0; i < 256; ++i)
	{
		const int32_t b = self->cosinus[i];
		const int32_t g = self->cosinus[(i + 32) & 0xff];
		const int32_t r = self->cosinus[(i + 64) & 0xff];

		const double c = (double)(b + g + r);
		const uint32_t bb = (uint32_t)
			df_clamp_i32(plasma_round_i32((double)b * fc / (double)DF_PLASMA_FADE_MAX + c * fb / cd), 0, 255);
		const uint32_t gg = (uint32_t)
			df_clamp_i32(plasma_round_i32((double)g * fc / (double)DF_PLASMA_FADE_MAX + c * fg / cd), 0, 255);
		const uint32_t rr = (uint32_t)
			df_clamp_i32(plasma_round_i32((double)r * fc / (double)DF_PLASMA_FADE_MAX + c * fr / cd), 0, 255);

		const uint32_t bgrx = bb | (gg << 8) | (rr << 16) | UINT32_C(0xFF000000);
		self->palette[i] = plasma_average_bgrx(self->sidebar_background_bgrx, bgrx);
	}
}

void df_plasma_init(df_plasma* self, uint32_t sidebar_background_bgrx)
{
	memset(self, 0, sizeof *self);
	self->sidebar_background_bgrx = sidebar_background_bgrx;

	for (int32_t i = 0; i < 256; ++i)
	{
		self->cosinus[i] = (int32_t)(127.0 * cos((double)i * DF_PLASMA_PI / 64.0) + 128.0);
	}

	plasma_init_palette(self);
	plasma_step_pixels(self);
}

bool df_plasma_step(df_plasma* self, double time_now, bool busy, bool drift)
{
	const double step_interval = 1.0 / (double)DF_PLASMA_FPS;

	if (self->last_step_time > 0.0 && (time_now - self->last_step_time) < step_interval)
	{
		return false;
	}

	const double elapsed = self->last_step_time > 0.0
	                           ? df_clamp_f64(time_now - self->last_step_time, 0.0, DF_PLASMA_MAX_STEP_SECONDS)
	                           : 0.0;
	self->last_step_time = time_now;

	const bool was_active = df_plasma_is_active(self);
	self->show_color = busy || self->hover;

	const double fade_delta = elapsed * ((double)DF_PLASMA_FADE_MAX / DF_PLASMA_FADE_SECONDS);
	const double fade = df_clamp_f64(self->show_color ? self->fade - fade_delta : self->fade + fade_delta, 0.0,
	                                 (double)DF_PLASMA_FADE_MAX);

	if (fade != self->fade)
	{
		self->fade = fade;
		plasma_init_palette(self);
	}

	if (!was_active && !df_plasma_is_active(self))
	{
		if (!drift)
		{
			return false;
		}
		const int32_t before = (int32_t)(self->phase * DF_PLASMA_T3_PER_SECOND);
		self->phase = fmod(self->phase + elapsed * DF_PLASMA_IDLE_SPEED, DF_PLASMA_PHASE_PERIOD);
		const int32_t after = (int32_t)(self->phase * DF_PLASMA_T3_PER_SECOND);
		if (after == before)
		{
			return false;
		}
	}
	else
	{
		self->phase = fmod(self->phase + elapsed, DF_PLASMA_PHASE_PERIOD);
	}

	plasma_step_pixels(self);
	return true;
}

dd_image_view df_plasma_pixels(const df_plasma* self)
{
	dd_image_view v;
	memset(&v, 0, sizeof v);
	v.pixels = self->pixels;
	v.stride = DF_PLASMA_STRIDE;
	v.width = DF_PLASMA_WIDTH;
	v.height = DF_PLASMA_HEIGHT;
	v.format = DD_PIXEL_BGRX8;
	v.orientation = DD_ORIENTATION_TOP_LEFT;
	return v;
}

dd_status df_plasma_render_to(const df_plasma* self, draw_textures* textures, draw_texture_ref tex)
{
	return draw_textures_replace(textures, tex, df_plasma_pixels(self));
}

void df_plasma_draw(draw_recorder* rec, draw_texture_ref tex, ld_rect dst, float alpha)
{
	const ld_rect empty_src = {0, 0, 0, 0};
	draw_list_image(rec, tex, dst, empty_src, 0, alpha, DRAW_SAMPLER_BILINEAR);
}
