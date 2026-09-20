// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Bar controls and shared control helpers. Provides state structs and event/sync functions
// for the title/navigation bar and status bar controls (address box with completions, item and face
// filter boxes, item size and face size sliders, totals label, and title command bars), plus C
// helpers for orientation text, rating cells, and media scrubber geometry/trim.

#ifndef DF_UI_CONTROLS_H
#define DF_UI_CONTROLS_H

#include "app_icons.h"
#include "app_match.h"
#include "app_settings.h"
#include "df_base.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model.h"
#include "model_items.h"
#include "model_search.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Limits -------------------------------------------------------------------------------------------------- */

enum
{
	DF_ITEM_SIZE_SLIDER_MIN = 0,
	DF_ITEM_SIZE_SLIDER_MAX = DF_ITEM_SCALE_POSITION_MAX,
	DF_FACE_SIZE_SLIDER_MIN = DF_FACES_MIN_TILE_SIZE,
	DF_FACE_SIZE_SLIDER_MAX = DF_FACES_MAX_TILE_SIZE,
	DF_RATING_STAR_COUNT = 5,
	DF_RATING_EDIT_CELL_COUNT = 6,
	DF_SCRUBBER_MIN_KEPT_MS = 100
};

/* ---- Address / search box (title bar) ------------------------------------------------------------------------ */

typedef struct df_address_box_state
{
	ui_edit_state edit;
	char text[DF_PATH_CAP];
	char undo[DF_PATH_CAP];
	char original_text[DF_PATH_CAP];
	char typed_text[DF_PATH_CAP];
	bool editing;
	bool previewing;
} df_address_box_state;

typedef struct df_address_escape_result
{
	bool handled;
	bool select_first_completion;
	bool close_popup;
	bool focus_view;
} df_address_escape_result;

typedef struct df_address_end_result
{
	bool set_edit_text;
} df_address_end_result;

/* Initializes an address box state to empty. Writes s. UI thread. */
void df_address_box_init(df_address_box_state* s);

/* Writes text into the address box buffer and updates control id on view. Writes s, view. UI thread. */
void df_address_box_set_text(df_address_box_state* s, ui_view* view, uint32_t id, dd_string text);

/* Records current_text as the original text when the address box gains focus or begins editing. Writes s. UI thread. */
void df_address_box_begin_edit(df_address_box_state* s, dd_string current_text);

/* Handles UI_EV_CHANGE from the address box. Writes s. UI thread. */
void df_address_box_on_change(df_address_box_state* s, dd_string text);

/* Handles UI_EV_COMMIT (Enter) from the address box: opens the search on vs and returns focus to the active view.
   Writes s, vs. UI thread. */
void df_address_box_on_commit(df_address_box_state* s, df_view_state* vs, ui_view* view, uint32_t id, dd_string text);

/* Handles UI_EV_CANCEL (Escape): restores original_text into control id on view and returns focus to the active view.
   Returns true if handled. Writes s, view. UI thread. */
bool df_address_box_on_cancel(df_address_box_state* s, ui_view* view, uint32_t id);

df_address_escape_result df_address_box_escape(df_address_box_state* s, ui_view* view, uint32_t id);
df_address_end_result df_address_box_end(df_address_box_state* s, ui_view* view, uint32_t id);
void df_address_box_accept(df_address_box_state* s, dd_string text);

/* Answers UI_Q_COMPLETIONS into reply from app_match candidates. Returns DD_OK or DD_TOO_SMALL when reply is full.
   Reads candidates, writes reply. UI thread. */
dd_status df_address_box_fill_completions(df_match_candidate_view candidates, ui_reply* reply);

/* Returns the address bar scope icon for search (recursive, folder, first term icon, or search). Reads search.
   Any thread. */
df_icon df_address_icon(const df_search* search);

/* ---- Filter box (status bar: item filter and face filter) ---------------------------------------------------- */

typedef struct df_filter_box_state
{
	ui_edit_state edit;
	char text[DF_LINE_CAP];
	char undo[DF_LINE_CAP];
	char original_text[DF_LINE_CAP];
	bool focused;
} df_filter_box_state;

/* Initializes a filter box state with initial_text. Writes s. UI thread. */
void df_filter_box_init(df_filter_box_state* s, dd_string initial_text);

/* Tracks focus gain/loss and snapshots current_filter on focus gain for Escape rollback. Writes s. UI thread. */
void df_filter_box_focus(df_filter_box_state* s, bool has_focus, dd_string current_filter);

/* Handles UI_EV_CHANGE: updates item filter (when !is_faces) or face filter (when is_faces) and invalidates layout
   and redraw. Writes s, vs. UI thread. */
void df_filter_box_on_change(df_filter_box_state* s, df_view_state* vs, dd_string text, bool is_faces);

/* Handles UI_EV_COMMIT (Enter): returns focus to the active view. Returns true. UI thread. */
bool df_filter_box_on_commit(df_filter_box_state* s);

/* Handles UI_EV_CANCEL (Escape): restores original_text, updates the filter and control id, and focuses the active view.
   Returns true. Writes s, vs, view. UI thread. */
bool df_filter_box_on_cancel(df_filter_box_state* s, df_view_state* vs, ui_view* view, uint32_t id, bool is_faces);

/* Writes text into the filter box buffer and updates control id on view. Writes s, view. UI thread. */
void df_filter_box_set_text(df_filter_box_state* s, ui_view* view, uint32_t id, dd_string text);

/* ---- Item size and face size sliders (status bar) ------------------------------------------------------------- */

typedef struct df_item_size_slider_state
{
	ui_slider_state slider;
	bool dragging;
} df_item_size_slider_state;

/* Initializes the item size slider from df_setting(). Writes s. UI thread. */
void df_item_size_slider_init(df_item_size_slider_state* s);

/* Handles UI_EV_CHANGE (tracking == true) and UI_EV_COMMIT (tracking == false) for the item size slider. Updates
   df_setting(), invalidates view layout, and returns focus to the view when a drag ends. Writes s. UI thread. */
void df_item_size_slider_on_change(df_item_size_slider_state* s, double value, bool tracking);

/* Syncs the slider value from df_setting() when not currently dragging, updating control id on view if changed.
   Writes s, view. UI thread. */
void df_item_size_slider_sync(df_item_size_slider_state* s, ui_view* view, uint32_t id);

typedef struct df_face_size_slider_state
{
	ui_slider_state slider;
	bool dragging;
} df_face_size_slider_state;

/* Initializes the face size slider from df_setting()->faces.tile_size. Writes s. UI thread. */
void df_face_size_slider_init(df_face_size_slider_state* s);

/* Handles UI_EV_CHANGE (tracking == true) and UI_EV_COMMIT (tracking == false) for the face size slider. Updates
   df_setting()->faces.tile_size, invalidates layout (and options_save when !tracking), and returns focus on drag end.
   Writes s. UI thread. */
void df_face_size_slider_on_change(df_face_size_slider_state* s, double value, bool tracking);

/* Syncs the face size slider from df_setting()->faces.tile_size when not dragging. Writes s, view. UI thread. */
void df_face_size_slider_sync(df_face_size_slider_state* s, ui_view* view, uint32_t id);

/* ---- Totals label (status bar) ------------------------------------------------------------------------------- */

typedef struct df_totals_state
{
	ui_label_state label;
	char text[DF_LINE_CAP];
} df_totals_state;

/* Initializes a totals label state. Writes s. UI thread. */
void df_totals_init(df_totals_state* s);

/* Formats summary into s->text using df_format_items_totals and updates control id on view. Reads summary, writes s,
   view. UI thread. */
void df_totals_update(df_totals_state* s, ui_view* view, uint32_t id, const df_file_group_histogram* summary,
                      bool is_init_complete);

/* ---- Title controls (title bar) ------------------------------------------------------------------------------ */

typedef struct df_title_controls_state
{
	ui_commands_state nav_left;
	ui_commands_state nav_right;
	ui_commands_state caption;
} df_title_controls_state;

/* Initializes the title controls state. Writes s. UI thread. */
void df_title_controls_init(df_title_controls_state* s);

/* Returns the speaker icon for media_volume (0..2000). Any thread. */
df_icon df_volume_icon(int32_t media_volume);

/* ---- Shared control helpers (ratings, orientation, scrubber) ---------------------------------------- */

/* Returns the localized display string for orientation o, or empty for unknown. Any thread. */
dd_string df_orientation_to_string(dd_orientation o);

/* Maps a pointer x coordinate inside rating_bounds to a 1..5 star rating. Any thread. */
int32_t df_rating_from_point(ld_rectf rating_bounds, ld_pointf loc);

/* Maps a cell index (0..5) in the 6-cell rating editor (Reject + 5 stars) to -1 or 1..5. Any thread. */
int32_t df_rating_edit_cell_to_rating(int32_t cell);

/* Computes the scrubber track bounds inside logical_bounds, reserving time_width on each side when wide enough.
   Any thread. */
ld_rectf df_scrubber_track_bounds(ld_rectf logical_bounds, float time_width);

/* Maps timeline time t (seconds) within [media_start, media_end] to an x coordinate inside track. Any thread. */
float df_scrubber_x_of_time(ld_rectf track, double t, double media_start, double media_end);

/* Moves time t by horizontal pointer delta dx in dips at track_width scale, clamped to [media_start, media_end].
   Any thread. */
double df_scrubber_time_moved(double t, float dx, float track_width, double media_start, double media_end);

/* Computes the kept [start, end] trim range in seconds, clamped to [media_start, media_end]. Any thread. */
void df_scrubber_kept_range(double trim_start, double trim_end, double media_start, double media_end, double* out_start,
                            double* out_end);

/* Handles a mouse wheel event over the scrubber bounds, accumulating 60-unit notches and seeking when possible. */
struct df_display_state;
struct df_av_player;
bool df_scrubber_wheel(ld_rect bounds, ld_point loc, int32_t delta, int32_t* wheel_pending,
                       const struct df_display_state* display, struct df_av_player* player);

#ifdef __cplusplus
}
#endif

#endif
