// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared UI element mappings and canvas drawing functions over ui_paint_event*.
//
// Mapping from C++ elements to libdesktop control kinds (for views):
//   view_info_element   -> UI_COLUMN with UI_PANEL (UI_ICON + UI_LABEL UI_TEXT_HEADING + UI_LABEL UI_WRAP)
//   action_element      -> UI_LABEL with state.color = theme->accent
//   surface_element     -> UI_PICTURE (or df_draw_surface_in_bounds on a canvas)
//   selectable_text     -> UI_LABEL with UI_SELECTABLE
//   link_element        -> UI_BUTTON (UI_BUTTON_LINK) or UI_LABEL (UI_TEXT_LINK)
//   divider_element     -> UI_SEPARATOR
//   progress_control    -> UI_PROGRESS
//   rating_control      -> UI_USE_RATING in collection templates (or df_draw_rating on a canvas)
//
// Canvas drawing functions below take const ui_paint_event* and draw in the canvas's dips scaled to pixels.

#ifndef DF_UI_ELEMENTS_H
#define DF_UI_ELEMENTS_H

#include "df_base.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"
#include "model.h"
#include "model_faces.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_texture_state df_texture_state;

/* ---- View slices --------------------------------------------------------------------------------------------- */

typedef struct df_size_view
{
	const ld_size* p;
	size_t len;
} df_size_view;

typedef struct df_rect_slice
{
	ld_rect* p;
	size_t len;
} df_rect_slice;

enum
{
	DF_PANEL_SPACING = 8
};

/* ---- Rate / label definitions -------------------------------------------------------------------------------- */

/* The grading vocabulary - df_rate_label_def, df_rate_label_defs and df_find_rate_label_def - is model.h's. */

/* ---- Panel, icon, text and badge drawing --------------------------------------------------------------------- */

/* Draws the common stack panel background (theme->panel with theme->metrics.radius rounded corners).
   bounds is in canvas dips. */
void df_draw_stack_panel(const ui_paint_event* p, const ui_theme* theme, ld_rectf bounds);

/* Draws a single Fluent icon glyph with its ink centred in bounds (in canvas dips). Optional bg if bg.a > 0. */
void df_draw_icon(const ui_paint_event* p, const ui_theme* theme, draw_font icon_font, uint32_t icon, ld_rectf bounds,
                  draw_color fg, draw_color bg);

/* Where to draw a one-glyph layout in the icon font so the glyph is centred in box (pixels). The font centres each
   glyph in its em square, as wide as its advance, and its ascent is the em, so the square's top is the layout's top on
   every host: DirectWrite places a raster at the line's top, its line gap included. Centring the line box instead
   would leave the icon high by half that gap. */
ld_point df_icon_origin(ld_rect box, const draw_text_layout* layout);

/* Draws the 5 rating stars (or rejected state when rating < 0) into bounds (in canvas dips).
   hover_rating is 1..5 when hovering, 0 otherwise. */
void df_draw_rating(const ui_paint_event* p, const ui_theme* theme, draw_font icon_font, ld_rectf bounds,
                    int32_t rating, int32_t hover_rating, bool can_edit);

/* Returns the 1-based star (1..5) at point at within bounds (in canvas dips), or 0 if outside. */
int32_t df_rating_hit(ld_rectf bounds, ld_pointf at);

/* Draws the rate/label badge for an item's label and rating in bounds (in canvas dips) at alpha [0..1]. */
void df_paint_rate_label_badge(const ui_paint_event* p, const ui_theme* theme, draw_font icon_font, ld_rectf bounds,
                               dd_string label, int32_t rating, float alpha);

/* Draws a rounded badge with optional icon and text in bounds (in canvas dips).
   bg_color / fg_color == 0 fall back to theme->badge / theme->badge_text. */
void df_draw_badge(const ui_paint_event* p, const ui_theme* theme, draw_font text_font, draw_font icon_font,
                   ld_rectf bounds, dd_string text, uint32_t icon, ui_color bg_color, ui_color fg_color);

/* Draws a progress bar into bounds (in canvas dips) for fraction in [0, 1]. */
void df_draw_progress_bar(const ui_paint_event* p, const ui_theme* theme, ld_rectf bounds, double fraction, bool paused,
                          bool failed);

/* Draws a media scrubber track, filled progress, and thumb into bounds (in canvas dips).
   hover_fraction < 0 when not hovered. */
void df_draw_scrubber(const ui_paint_event* p, const ui_theme* theme, ld_rectf bounds, double position, double duration,
                      double hover_fraction, bool tracking);

/* Returns the fraction [0, 1] along bounds for point at (in canvas dips). */
double df_scrubber_fraction_at(ld_rectf bounds, ld_pointf at);

/* Draws text with syntax/highlight runs into bounds (in canvas dips). Uses p->scratch. */
void df_draw_text_runs(const ui_paint_event* p, draw_font font, draw_text_style style, dd_string text, ld_rectf bounds,
                       draw_color base_colour, draw_highlight_view highlights);

/* Draws a link text run in theme->link with an underline when hovered (bounds in canvas dips). */
void df_draw_link_run(const ui_paint_event* p, const ui_theme* theme, draw_font font, dd_string text, ld_rectf bounds,
                      bool hovered);

/* Draws the view_info_element look (shaded panel, tinted icon badge, heading, detail) in bounds (canvas dips). */
void df_draw_view_info(const ui_paint_event* p, const ui_theme* theme, draw_font heading_font, draw_font body_font,
                       draw_font icon_font, ld_rectf bounds, uint32_t icon, dd_string heading, dd_string detail);

/* Draws the multi-ring frame around the region shown on another screen (bounds in canvas dips). */
void df_draw_shown_elsewhere(const ui_paint_event* p, ld_rectf bounds, float alpha);

/* The corners a stored picture's top left, top right, bottom right and bottom left land on when it is shown by o in
   px, as libdesktop's viewer draws it: the quad for draw_list_image_quad, whose texture is marked upright. */
draw_quad df_oriented_quad(ld_rect px, dd_orientation o);

/* ---- Collage layout ------------------------------------------------------------------------------------------ */

/* Partitions draw_bounds (pixels) among up to 24 cells by their aspect ratios using golden-ratio weighting.
   Writes min(dimensions.len, out_rects.len, 24) rects into out_rects and returns the count written. */
size_t df_layout_collage(ld_rect draw_bounds, df_size_view dimensions, df_rect_slice out_rects);

/* ---- Zoom navigator (docs/zoom.md#the-navigator) ------------------------------------------------------------- */

/* What of the navigator the pointer is over. */
typedef enum df_zoom_part
{
	DF_ZOOM_PART_NONE = 0,
	DF_ZOOM_PART_THUMB,
	DF_ZOOM_PART_FIT,
	DF_ZOOM_PART_OUT,
	DF_ZOOM_PART_ACTUAL,
	DF_ZOOM_PART_IN,
	DF_ZOOM_PART_PROJECTION,
	DF_ZOOM_PART_MORE
} df_zoom_part;

typedef struct df_zoom_overlay_params
{
	int32_t scale_percent;
	double fov_degrees;
	bool is_panorama_projected;
	bool is_provisional;
	bool has_projection_toggle;
	bool readout_only;                   /* an inspect, or the other screen: the scale without the buttons */
	float alpha;                         /* 0 draws nothing, though the layout is still written */
	ld_rectf shown_fraction;             /* what the viewer shows, as fractions of the picture as shown; empty: all */
	draw_texture_ref zoom_texture;       /* the picture, small; generation 0: no navigator */
	ld_size zoom_tex_dims;               /* its pixels, as stored */
	dd_orientation zoom_tex_orientation; /* how they are shown */
	int32_t navigator_dip;               /* the thumbnail's longer side; 0: DF_ZOOM_NAVIGATOR_DIP */
	uint8_t hover;                       /* the df_zoom_part under the pointer */
	uint8_t pressed;                     /* the df_zoom_part a held press began on */
	dd_string preview_text;              /* after the scale while the picture shown is a preview; empty: none */
} df_zoom_overlay_params;

/* Where the navigator's parts are, in the dips of the bounds it was laid out in; all empty when it is not shown. */
typedef struct df_zoom_overlay_layout
{
	ld_rectf label;     /* the readout, and the buttons along it */
	ld_rectf panel;     /* under the label, holding the thumbnail */
	ld_rectf navigator; /* the thumbnail */
	ld_rectf fit;
	ld_rectf out;
	ld_rectf actual;
	ld_rectf in;
	ld_rectf options;
	ld_rectf projection;
} df_zoom_overlay_layout;

/* Lays the navigator out at the top right of bounds (canvas dips) and draws it: the scale, the buttons unless
   readout_only, and the picture with what is shown outlined. Writes its parts into *out_layout. */
void df_draw_zoom_overlay(const ui_paint_event* p, const ui_theme* theme, draw_font text_font, draw_font icon_font,
                          ld_rectf bounds, const df_zoom_overlay_params* params, df_zoom_overlay_layout* out_layout);

/* The part of the navigator at `at`, in the layout's dips. */
df_zoom_part df_zoom_overlay_hit(const df_zoom_overlay_layout* layout, ld_pointf at);

/* ---- Faces on a picture -------------------------------------------------------------------------------------- */

typedef enum df_face_button_action
{
	DF_FACE_BTN_SHOW = 0,
	DF_FACE_BTN_CONFIRM,
	DF_FACE_BTN_REJECT,
	DF_FACE_BTN_NAME
} df_face_button_action;

typedef struct df_picture_face
{
	uint32_t face;
	df_rectd box;     /* fractions [0..1] of the upright picture */
	dd_string shown;  /* interned: name or "name?" when offered */
	dd_string person; /* interned: person name */
	bool offered;
	uint32_t pictures;
	uint32_t suggested;
	int64_t frame_ms;
} df_picture_face;

typedef struct df_picture_face_view
{
	const df_picture_face* p;
	size_t len;
} df_picture_face_view;

enum
{
	DF_PICTURE_FACE_BUTTON_CAP = 4
};

typedef struct df_picture_faces
{
	df_array faces; /* df_picture_face */
	int32_t hover_face;
	int32_t hover_button;
	int32_t buttons_face;
	ld_rectf buttons[DF_PICTURE_FACE_BUTTON_CAP];
	df_face_button_action button_actions[DF_PICTURE_FACE_BUTTON_CAP];
} df_picture_faces;

/* Returns true when faces can be placed upright on the displayed picture. */
bool df_can_place_faces(bool is_one, bool has_item1, bool is_panorama_projected, const df_texture_state* tex1,
                        bool show_rotated);

void df_picture_faces_init(df_picture_faces* self);
void df_picture_faces_free(df_picture_faces* self);

/* Replaces the displayed faces list, preserving hover_face/buttons_face by face id where still present. */
dd_status df_picture_faces_set_faces(df_picture_faces* self, df_picture_face_view faces);

/* Computes the face rectangle in canvas dips for face index given image_bounds (canvas dips). */
ld_rectf df_picture_faces_bounds(const df_picture_faces* self, size_t face, ld_rectf image_bounds);

/* Union of visible face action button rectangles (canvas dips). */
ld_rectf df_picture_faces_strip(const df_picture_faces* self);

/* Updates hover state; returns true if state changed and a redraw is needed. */
bool df_picture_faces_hover(df_picture_faces* self, int32_t face, int32_t button);

/* Hit tests at (canvas dips) against the button strip, face boxes, and bridge rect.
   Returns the face index >= 0, or -1 if none. Sets *out_button to button index >= 0 or -1. */
int32_t df_picture_faces_hit(const df_picture_faces* self, ld_rectf image_bounds, ld_rectf limit, ld_pointf at,
                             int32_t* out_button);

/* Draws the hovered face box and action strip (canvas dips) and updates self->buttons / self->buttons_face. */
void df_picture_faces_render(df_picture_faces* self, const ui_paint_event* p, const ui_theme* theme,
                             draw_font text_font, draw_font icon_font, ld_rectf image_bounds, ld_rectf limit,
                             bool can_change_book);

/* ---- Alpha animation helpers --------------------------------------------------------------------------------- */

static const double DF_ALPHA_FADE_RATE = 24.3;

typedef struct df_animate_alpha
{
	float val;
	float target;
} df_animate_alpha;

/* Returns whether UI animations are enabled (true by default; disabled under software rendering). */
bool df_render_animations_enabled(void);

/* Enables or disables UI animations globally. */
void df_render_enable_animations(bool enabled);

/* Advances the global animation step factor for a frame duration in seconds. */
void df_step_animations(double seconds);

/* Returns the current frame interpolation factor in [0, 1]. */
float df_animation_step(void);

/* Resets alpha to val (or target when animations are disabled) and sets target. */
void df_animate_alpha_reset(df_animate_alpha* self, float val, float target);

/* Returns the current alpha value. */
float df_animate_alpha_val(const df_animate_alpha* self);

/* Returns the target alpha value. */
float df_animate_alpha_target(const df_animate_alpha* self);

/* Steps alpha toward target; returns true if another frame is needed. */
bool df_animate_alpha_step(df_animate_alpha* self);

/* Sets a new target alpha, snapping immediately when animations are disabled. */
void df_animate_alpha_set_target(df_animate_alpha* self, float target);

/* Computes the upright fitted preview size and clipped face outline rectangle (for tests). */
ld_size df_surface_preview_outline_for_tests(const struct df_image* img, ld_size canvas_size, df_rectd area,
                                             ld_point hover, ld_rect* out_outline, uint32_t* out_color);

#ifdef __cplusplus
}
#endif

#endif
