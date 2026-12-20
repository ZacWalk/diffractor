// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Animated plasma backdrop. Generates the cycling colour field drawn behind the
// application mark, fading between colour and the sidebar tone as background work starts or stops,
// and drifting slowly once faded.

#ifndef DF_UI_PLASMA_H
#define DF_UI_PLASMA_H

#include "df_base.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/textures.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_PLASMA_FADE_MAX = 40,
	DF_PLASMA_WIDTH = 96,
	DF_PLASMA_HEIGHT = 96,
	/* The field is redrawn at this rate and no faster. Both phase terms below are truncated to an
	   integer cosine index, so a frame that does not advance that index regenerates an identical
	   image - which is what made a display-rate plasma cost full-rate repaints for nothing. */
	DF_PLASMA_FPS = 20,
	DF_PLASMA_STRIDE = DF_PLASMA_WIDTH * 4
};

static const double DF_PLASMA_FADE_SECONDS = 8.0;
static const double DF_PLASMA_T1_PER_SECOND = (double)DF_PLASMA_FPS / 2.0;
static const double DF_PLASMA_T3_PER_SECOND = (double)DF_PLASMA_FPS;
static const double DF_PLASMA_PHASE_PERIOD = 256.0 / ((double)DF_PLASMA_FPS / 2.0);
static const double DF_PLASMA_MAX_STEP_SECONDS = 0.25;
/* Faded, the field keeps drifting at this fraction of its busy speed, and is redrawn only when that
   moves the faster term a cosine index: two or three times a second, on ticks that come anyway. */
static const double DF_PLASMA_IDLE_SPEED = 1.0 / 8.0;

typedef struct df_plasma
{
	uint32_t palette[256];
	uint8_t pixels[DF_PLASMA_HEIGHT * DF_PLASMA_STRIDE];
	uint32_t sidebar_background_bgrx;
	double fade;
	bool show_color;
	bool hover;
	int32_t cosinus[256];
	/* Animation phase in seconds. Per-instance so a second plasma cannot advance this one's frame,
	   and continuous so the frame rate sets smoothness rather than speed. */
	double phase;
	double last_step_time;
} df_plasma;

/* Converts a packed 0xAABBGGRR ui_color (red in the low byte) to BGRX8 (blue in the low byte). */
static inline uint32_t df_plasma_bgrx_from_ui_color(uint32_t aabbggrr)
{
	const uint32_t r = aabbggrr & 0xFFu;
	const uint32_t g = (aabbggrr >> 8) & 0xFFu;
	const uint32_t b = (aabbggrr >> 16) & 0xFFu;
	return b | (g << 8) | (r << 16) | UINT32_C(0xFF000000);
}

/* Initializes self with sidebar_background_bgrx (0xFFRRGGBB, blue in low byte), builds the cosine
   table and initial palette, and renders the initial frame. */
void df_plasma_init(df_plasma* self, uint32_t sidebar_background_bgrx);

/* time_now is monotonic seconds. Elapsed time, not call count, drives the animation, so a dropped
   frame costs smoothness rather than speed. Busy shows the colour; faded, the field drifts only where
   drift is wanted. Returns whether the field changed, which is the caller's cue to invalidate. */
bool df_plasma_step(df_plasma* self, double time_now, bool busy, bool drift);

/* Whether the plasma is currently showing colour or still fading toward sidebar_background_bgrx. */
static inline bool df_plasma_is_active(const df_plasma* self)
{
	return self->show_color || self->fade < (double)DF_PLASMA_FADE_MAX;
}

static inline void df_plasma_set_hover(df_plasma* self, bool hover)
{
	self->hover = hover;
}

/* Returns a read-only view of self's 96x96 BGRX8 pixels, valid as long as self is alive. */
dd_image_view df_plasma_pixels(const df_plasma* self);

/* Uploads self's pixels into tex in textures. */
dd_status df_plasma_render_to(const df_plasma* self, draw_textures* textures, draw_texture_ref tex);

/* Records a draw command for tex into dst at alpha through rec. */
void df_plasma_draw(draw_recorder* rec, draw_texture_ref tex, ld_rect dst, float alpha);

#ifdef __cplusplus
}
#endif

#endif
