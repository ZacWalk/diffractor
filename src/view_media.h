// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Fullscreen media viewing and playback, and the secondary-screen presentation view. A
// photo, a video, a running Commodore 64 or a comparison has the screen, with the compact selection
// panel floating over it; anything else - a monitor, the visualizer, a collage, a cartridge, a
// folder - is the items view's stack of panels, centred. The same presentation without the panel is
// what the window shows on another screen, with a caption under a picture there where the user asks
// for one.

#ifndef DF_VIEW_MEDIA_H
#define DF_VIEW_MEDIA_H

#include "df_base.h"
#include "model.h"
#include "ui_view.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* The widest fullscreen's stack of panels grows, in dips: wide enough for a monitor's three
	   voices and a tracker's channels side by side, and no wider than a line is comfortably read
	   across. */
	DF_MEDIA_STACK_MAX_WIDTH = 1120,
	/* The tallest a description grows in fullscreen's stack, in dips, before its panel clips it. */
	DF_STACK_DESCRIPTION_MAX_HEIGHT = 240
};

/* product.md: the media overlay identifies rather than summarises. Never more than a quarter of the
   media's height, truncated rather than grown. The floor keeps a small window showing the
   identification rather than nothing at all. Where the panel is part of the presentation (e.g. a
   running C64), it may take half. Any thread. */
static inline int32_t df_calc_media_overlay_height(int32_t measured, int32_t media_height, int32_t min_height,
                                                   bool panel_is_the_presentation)
{
	const int32_t limit = panel_is_the_presentation ? media_height / 2 : media_height / 4;
	const int32_t floor_limit = df_max_i32(min_height, limit);
	return df_min_i32(measured, floor_limit);
}

/* Operations table for the Fullscreen media view (DF_VIEW_TYPE_MEDIA). Defined in view_media.c. */
extern const df_view_ops df_view_media_ops;

/* Operations table for the secondary-screen presentation view. Defined in view_media.c. */
extern const df_view_ops df_view_presentation_ops;

/* Advances secondary-screen presentation timers (close button fade-out and caption visibility).
   UI thread. */
void df_view_presentation_tick(df_view_state* state, double time_now);
/* A view state about to be freed: the media and presentation views stop reading it. UI thread. */
void df_view_media_forget_model(const df_view_state* s);
void df_view_media_unbind_listing(const df_view_state* s);
void df_view_media_video_frame_changed(const struct df_display_state* display, bool fullscreen, bool presentation);
void df_view_media_c64_frame_changed(const df_view_state* state);
bool df_view_presentation_close_at(df_pointd* out_at);
void df_media_view_stack_bounds_for_tests(ld_rectf* out_monitor, ld_rectf* out_props);
/* Fullscreen's photo viewer and the info row under it, in dips. */
void df_media_view_picture_bounds_for_tests(ld_rectf* out_viewer, ld_rectf* out_row);
/* The other screen's picture viewer, in dips. */
void df_presentation_view_viewer_bounds_for_tests(ld_rectf* out_viewer);
/* The room the other screen's picture, video or monitor fills, in dips. */
void df_presentation_view_content_bounds_for_tests(ld_rectf* out_content);
/* Fullscreen's photo viewer and the other screen's, as each was last synced. */
const ui_viewer_state* df_media_view_viewer_for_tests(void);
const ui_viewer_state* df_presentation_view_viewer_for_tests(void);
struct df_zoom_nav;
/* The navigator over fullscreen's photo viewer, or over the other screen's. */
const struct df_zoom_nav* df_media_view_zoom_nav_for_tests(bool presentation);
/* The view state the media view keeps to read, NULL when it keeps none. */
const df_view_state* df_view_media_model_for_tests(void);
uint32_t df_presentation_view_monitor_id_for_tests(void);
void df_presentation_view_close_for_tests(bool* out_shown, ld_rectf* out_bounds);
uint32_t df_presentation_view_caption_id_for_tests(void);
void df_presentation_view_caption_for_tests(bool* out_shown, ld_rectf* out_bounds);

#ifdef __cplusplus
}
#endif

#endif
