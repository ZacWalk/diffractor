// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared monitor palette, canvas drawing helpers, and the audio spectrum visualiser canvas.

#ifndef DF_UI_MUSIC_H
#define DF_UI_MUSIC_H

#include "av_visualizer.h"
#include "df_base.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_display_state;

/* ---- Monitor palette ----------------------------------------------------------------------------------------- */

typedef struct df_monitor_shade
{
	uint32_t rgb; /* 0x00RRGGBB */
	float alpha;
} df_monitor_shade;

static const df_monitor_shade DF_MONITOR_SUNKEN = {UINT32_C(0x000000), 0.30f};
static const df_monitor_shade DF_MONITOR_RAISED = {UINT32_C(0xFFFFFF), 0.12f};
static const df_monitor_shade DF_MONITOR_LINE = {UINT32_C(0xFFFFFF), 0.10f};

/* Resolved monitor colours derived from the active ui_theme. */
typedef struct df_monitor_colors
{
	draw_color panel;
	draw_color text;
	draw_color text_muted;
	draw_color text_faint;
	draw_color accent;
	draw_color accent_light;
	draw_color information;
	draw_color green;
	draw_color orange;
	draw_color red;
} df_monitor_colors;

/* Fills *out from theme (or dark theme defaults when theme is NULL). UI thread. */
void df_monitor_colors_resolve(const ui_theme* theme, df_monitor_colors* out);

/* Converts an 0x00RRGGBB shade with alpha into a draw_color. */
static inline draw_color df_monitor_shade_color(df_monitor_shade shade, float alpha)
{
	return draw_color_rgba8((shade.rgb >> 16) & 0xFFu, (shade.rgb >> 8) & 0xFFu, shade.rgb & 0xFFu,
	                        draw_to_byte(shade.alpha * alpha));
}

/* Converts a 0x00RRGGBB literal into a draw_color with alpha. */
static inline draw_color df_monitor_rgb(uint32_t r, uint32_t g, uint32_t b, float alpha)
{
	return draw_color_rgba8(r, g, b, draw_to_byte(alpha));
}

/* ---- Canvas geometry and text helpers ------------------------------------------------------------------------ */

enum
{
	DF_MONITOR_PANEL_PADDING = 8, /* dips: matches ui::panel_element::content_padding */
	DF_MONITOR_PANEL_SPACING = 8  /* dips: matches ui::panel_element::spacing */
};

/* Rounds a double to the nearest int32_t (halves away from zero). */
static inline int32_t df_round_i32(double v)
{
	return (int32_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

/* Converts dips to pixels at scale, at least 1. */
static inline int32_t df_px(double dips, double scale)
{
	const int32_t r = df_round_i32(dips * scale);
	return r > 1 ? r : 1;
}

/* Returns a font handle from cache for body/dialog, fixed-pitch code, title, or icons at pixel_size.
   Returns 0 on failure. UI thread (during paint/measure). */
draw_font df_monitor_font_dialog(draw_text_cache* cache, float scale);
draw_font df_monitor_font_title(draw_text_cache* cache, float scale);
draw_font df_monitor_font_code(draw_text_cache* cache, float scale);
draw_font df_monitor_font_icon(draw_text_cache* cache, float scale);

/* Measures single-line or multiline text in cache. Returns {0, 0} on failure. UI thread. */
ld_size df_monitor_measure_text(draw_text_cache* cache, draw_font font, draw_text_style style, dd_string text,
                                int32_t width_limit);

/* Returns the line height of font in pixels. UI thread. */
int32_t df_monitor_line_height(draw_text_cache* cache, draw_font font);

/* Draws a rounded panel background matching Diffractor's stack panel. UI thread (paint). */
void df_monitor_draw_panel(const ui_paint_event* p, ld_rect bounds, const df_monitor_colors* colors, float alpha);

/* Builds a layout in p->scratch and records DRAW_OP_TEXT into p->rec. UI thread (paint). */
void df_monitor_draw_text(const ui_paint_event* p, draw_font font, draw_text_style style, dd_string text,
                          ld_rect bounds, draw_color colour, draw_highlight_view highlights);

/* Draws a single icon glyph centred in bounds using the icon font. UI thread (paint). */
void df_monitor_draw_icon(const ui_paint_event* p, draw_font icon_font, uint32_t icon_codepoint, ld_rect bounds,
                          draw_color colour);

/* ---- Music visualiser canvas --------------------------------------------------------------------------------- */

typedef struct df_music_visualizer_state
{
	ui_canvas_state canvas;
	struct df_display_state* display; /* borrowed from media view */
	bool fullscreen;
	bool other_screen;
	double last_step_time;
} df_music_visualizer_state;

/* Initializes *s for display. Does not allocate. UI thread. */
void df_music_visualizer_init(df_music_visualizer_state* s, struct df_display_state* display, bool fullscreen,
                              bool other_screen);

/* The centred spectrum inside the available preview, in device pixels. */
ld_rect df_music_visualizer_band(ld_rect bounds);

/* Maps the FFT peak to a fraction of the available bar height. */
float df_music_visualizer_level(int32_t peak, int32_t bar);

/* Paints the resting line and 32-bar stereo spectrum into p. UI thread (paint). */
void df_music_visualizer_paint(df_music_visualizer_state* s, const ui_paint_event* p);

/* Handles UI_EV_POINTER (click toggles play/pause). Returns UI_DONE or UI_DEFAULT. UI thread. */
uint32_t df_music_visualizer_pointer(df_music_visualizer_state* s, ui_view* view, const ui_input* in);

/* Handles UI_EV_STEP: advances visualizer smoothing and marks canvas dirty if active. UI thread. */
uint32_t df_music_visualizer_step(df_music_visualizer_state* s, ui_view* view, const ui_step* step);

/* Answers UI_Q_SNAPSHOT for the visualiser canvas. UI thread. */
uint32_t df_music_visualizer_snapshot(const df_music_visualizer_state* s, ui_reply* reply);

#ifdef __cplusplus
}
#endif

#endif
