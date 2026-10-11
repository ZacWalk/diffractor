// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Sidebar navigation panel. Contains collection overview charts, folder list,
// favorite searches, tags, ratings, labels, and drive information displays, and the commands a
// right-click on one of its rows offers. Also holds the application logo lockup shared by the top bar
// and the About box.

#ifndef DF_APP_SIDEBAR_H
#define DF_APP_SIDEBAR_H

#include "df_base.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "ui_plasma.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

/* ---- Sidebar view (DF_SLOT_SIDEBAR) -------------------------------------------------------------------------- */

/* Returns the singleton sidebar view block for DF_SLOT_SIDEBAR. UI thread. */
ui_view* df_sidebar_view(void);

/* The sidebar view's callback (ui_view_fn). UI thread. */
uint32_t df_sidebar_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* Binds the sidebar to s (stored in static state; s must outlive the window). UI thread. */
void df_sidebar_init(struct df_view_state* s);

/* Releases all allocations, textures, and cached data held by the sidebar. Call on shutdown or between tests. */
void df_sidebar_reset(void);

/* Drops the sidebar's pointer to a view state about to be freed. UI thread. */
void df_sidebar_forget_view_state(const struct df_view_state* s);

/* Dispatches DF_VIEW_INVALID_* bits to the appropriate sidebar refresh tier. UI thread. */
void df_sidebar_refresh(struct df_view_state* s, uint32_t invalid);

/* Re-computes per-row item counts on DF_QUEUE_SIDEBAR and posts them back to the UI thread. One count is out at a time:
   a change while one is out is counted again when it reports. UI thread. */
void df_sidebar_counts_changed(struct df_view_state* s);

/* Rebuilds the sidebar's structure (rows, sections, charts) off the UI thread. UI thread. */
void df_sidebar_populate(struct df_view_state* s);

/* Scans mounted drives on DF_QUEUE_SIDEBAR and then rebuilds the sidebar. UI thread. */
void df_sidebar_populate_drives(struct df_view_state* s);

/* Refreshes the file-type pie chart and history calendar directly from the index histograms. UI thread. */
void df_sidebar_populate_file_types_and_dates(struct df_view_state* s);

/* Updates row selection state and history-chart highlight for s->search. UI thread. */
void df_sidebar_update_current_search(struct df_view_state* s);

/* Updates face switch, face indexing banner, and top-people portrait row. UI thread. */
void df_sidebar_faces_changed(struct df_view_state* s);

/* Aligns the sidebar globe to any turn made on Explore's globe. UI thread. */
void df_sidebar_follow_globe_turns(struct df_view_state* s);

/* Periodic tick: updates indexing progress banner and detecting highlight. UI thread. */
void df_sidebar_tick(struct df_view_state* s);

/* Releases cached GPU/CPU textures and surfaces held by the sidebar charts and face row. UI thread. */
void df_sidebar_free_graphics_resources(void);

/* Preferred sidebar width in dips for the given text cache and scale. UI thread. */
int32_t df_sidebar_preferred_width(draw_text_cache* text, float scale);

/* Pure helpers matching C++'s exposed free functions. Any thread. */
static inline bool df_sidebar_should_publish_structural_request(uint64_t current_request, uint64_t packet_request)
{
	return current_request == packet_request;
}

static inline bool df_sidebar_should_invoke_globe_release(bool was_pressed, bool was_turning, bool release_in_bounds)
{
	return was_pressed && !was_turning && release_in_bounds;
}

/* ---- Shared application logo lockup (top bar and About box) -------------------------------------------------- */

typedef struct df_app_logo
{
	char text[DF_LINE_CAP];
	bool interactive;
	bool show_plasma;
	double logo_scale;

	df_plasma plasma;
	draw_texture_ref plasma_tex;
	draw_texture_ref logo_tex;
	ld_size plasma_extent;
	int32_t logo_size;
	bool plasma_dirty;
	bool hover;
	draw_color background_color;
	draw_color background_target;
} df_app_logo;

/* Initializes self with default app name text and theme background color. UI thread. */
void df_app_logo_init(df_app_logo* self, bool interactive, bool show_plasma, double logo_scale);

/* Sets the text shown beside the mark. Copies into self->text. UI thread. */
void df_app_logo_set_text(df_app_logo* self, dd_string text);

/* Measures the logo lockup in dips within width_limit. UI thread. */
ld_sizef df_app_logo_measure(draw_text_cache* text, float scale, const df_app_logo* self, float width_limit);

/* Paints the logo lockup into bounds (in dips) on p->rec. UI thread. */
void df_app_logo_paint(df_app_logo* self, const ui_paint_event* p, ld_rectf bounds, draw_color fg, float alpha);

/* Advances the plasma animation at time_now (seconds). Returns true if the texture needs redrawing. UI thread. */
bool df_app_logo_step_plasma(df_app_logo* self, double time_now, bool jobs_active, bool drift);

/* Whether the plasma texture is already allocated and ready for an in-place redraw. UI thread. */
bool df_app_logo_can_redraw_plasma(const df_app_logo* self);

/* Whether the plasma is currently showing colour or still fading. UI thread. */
bool df_app_logo_plasma_is_active(const df_app_logo* self);

/* Updates hover state and target background alpha. Returns true if hover changed. UI thread. */
bool df_app_logo_hover(df_app_logo* self, bool value);

/* Steps background alpha toward target. Returns true while still animating. UI thread. */
bool df_app_logo_step_background(df_app_logo* self);

/* Releases textures owned by self. UI thread. */
void df_app_logo_free_graphics_resources(df_app_logo* self);

/* ---- Sidebar charts ------------------------------------------------------------------------------------------ */

enum
{
	DF_CHART_SURFACE_NO_ID = 0,
	DF_PIE_CHART_HOLE_ID = 1,
	DF_PIE_CHART_WEDGE_ID_BASE = 2,
	DF_PIE_CHART_SEGMENT_COUNT = 64
};

typedef struct df_chart_surface
{
	const df_image* pixels;
	df_image* samples; /* calendar's reusable 2x buffer */
	uint16_t* ids;
	ld_size extent;
} df_chart_surface;

typedef struct df_pie_chart_wedge
{
	uint32_t color;
	uint16_t id;
	bool raised;
} df_pie_chart_wedge;

typedef struct df_pie_chart_scene
{
	df_pie_chart_wedge wedges[DF_PIE_CHART_SEGMENT_COUNT];
	uint32_t hole_color;
} df_pie_chart_scene;

typedef struct df_calendar_chart_style
{
	int32_t depth_x;
	int32_t depth_y;
	int32_t gap;
	int32_t lift;
} df_calendar_chart_style;

typedef struct df_calendar_chart_cell
{
	ld_rect cell;
	int32_t height;
	uint32_t color;
	uint16_t id;
	bool raised;
} df_calendar_chart_cell;

double df_chart_log_height(uint64_t count, uint64_t max_count);
void df_chart_surface_init(df_chart_surface* self);
void df_chart_surface_free(df_chart_surface* self);
bool df_chart_surface_prepare(df_chart_surface* self, ld_size extent);
ld_size df_chart_surface_extent(const df_chart_surface* self);
uint16_t df_chart_surface_id_at(const df_chart_surface* self, ld_point pt);
const df_image* df_chart_surface_pixels(const df_chart_surface* self);
void df_render_pie_chart(df_chart_surface* chart, const df_pie_chart_scene* scene);
bool df_render_calendar_chart(df_chart_surface* chart, const df_calendar_chart_cell* cells, size_t count,
                              const df_calendar_chart_style* style);
void df_sidebar_dpi_changed(void);

struct dd_test;
bool df_sidebar_test_globe_button_hover_and_press(struct dd_test* t);
bool df_sidebar_test_faces_switch_layout(struct df_view_state* s);
bool df_sidebar_test_faces_row_layout(struct df_view_state* s);
bool df_sidebar_test_calendar_pan(struct dd_test* t, struct df_view_state* s, int32_t scale);
bool df_sidebar_test_calendar_hover(int32_t scale);
typedef struct df_calendar_fill_result
{
	int32_t measured_width;
	bool earlier_fills[2];
	bool ends_at_this_year[2];
	bool no_empty_width[2];
	bool offered_matches[2];
} df_calendar_fill_result;

bool df_sidebar_test_calendar_fill_years(struct dd_test* t, struct df_view_state* s);
df_calendar_fill_result df_sidebar_test_calendar_fill_years_detail(struct df_view_state* s);
bool df_sidebar_test_calendar_keyboard_month(struct dd_test* t, struct df_view_state* s);
dd_string df_sidebar_globe_hint_for_test(ld_rectf bounds, ld_pointf pt, dd_slice_u8 out);
ld_pointf df_sidebar_globe_expand_center_for_test(ld_rectf bounds);
dd_string df_sidebar_face_row_hint_for_test(ld_rectf bounds, ld_pointf pt, dd_slice_u8 out);
size_t df_sidebar_row_count_for_test(void);
dd_string df_sidebar_preview_for_test(dd_string path);
dd_string df_sidebar_row_key_for_test(size_t i);
struct df_search;
/* Writes the search row i opens to out. False past the rows. */
bool df_sidebar_row_search_for_test(size_t i, struct df_search* out);
/* Whether row i holds a count of the items shown, and that count in *scoped. */
bool df_sidebar_row_scoped_count_for_test(size_t i, uint64_t* scoped);
size_t df_sidebar_section_count_for_test(void);
dd_string df_sidebar_section_title_for_test(size_t i);
uint32_t df_sidebar_section_first_for_test(size_t i);
uint32_t df_sidebar_section_len_for_test(size_t i);
struct df_index_state;
size_t df_sidebar_rating_row_count_for_test(struct df_index_state* idx);

#ifdef __cplusplus
}
#endif

#endif
