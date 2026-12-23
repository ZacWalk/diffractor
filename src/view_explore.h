// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Explore view: the collection on a globe, or as a calendar of every year, beside its
// timeline, for finding items by where and when they were taken. The globe turns and zooms to street
// level, map tiles draped over it and its places clustered at the scale it is seen at; the calendar has
// a row for each year and a column for each date, marking the dates that come back; the timeline reads
// from today back - years, months with a picture each, the photos and videos of each day as bars, weeks,
// and the trips away from home beside them - to the older years folded into one row. Pointing at a time
// marks where it was spent, and pointing at a place or a date marks when.
// Clicking a week, a run of weeks, a month, a year, a trip, a place visited in a year, a day or a date
// opens its items in Items, and clicking a place on the globe searches the area around it. Scoped to a
// person named in Faces - their years - the left half shows their name, a face for each year and the
// people most often with them, and the timeline their items, each part opening its search narrowed to
// them. Also the timeline's geometry, which is laid out apart from the view so it can be tested.

#ifndef DF_VIEW_EXPLORE_H
#define DF_VIEW_EXPLORE_H

#include "df_base.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "model.h"
#include "model_explore.h"
#include "render_globe.h"
#include "ui_map_common.h"
#include "ui_view.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Timeline geometry --------------------------------------------------------------------------------------- */

/* The timeline's vertical geometry at a scale: from the top, each year with anything in it starts with a
   header, its months with items are drawn a line a day, newest at the top, and runs of months or years
   with nothing fold into one short row. The older years, before those the collection lives in, fold into
   one row at the foot, unless unfolded. */
typedef struct df_explore_timeline_metrics
{
	int32_t day_height;
	int32_t year_height;
	int32_t gap_height;
	int32_t top;
	int32_t bottom;
} df_explore_timeline_metrics;

static inline df_explore_timeline_metrics df_explore_timeline_metrics_defaults(void)
{
	df_explore_timeline_metrics m = {3, 46, 24, 4, 24};
	return m;
}

typedef enum df_explore_row_kind
{
	DF_EXPLORE_ROW_YEAR = 0,
	DF_EXPLORE_ROW_DAYS,
	DF_EXPLORE_ROW_GAP,
	DF_EXPLORE_ROW_EMPTY_YEARS,
	/* The older years, which a chevron folds and unfolds: when unfolded, they follow it. */
	DF_EXPLORE_ROW_TAIL
} df_explore_row_kind;

typedef struct df_explore_timeline_row
{
	df_explore_row_kind kind;
	int32_t top;
	int32_t bottom;
	/* A year's header, or the year of a gap; for empty years and the older years, the newest of them. */
	int32_t year;
	/* For empty years and the older years, the oldest of them. */
	int32_t oldest_year;
	/* Days drawn, or folded away by a gap, oldest first and newest last. Days rows draw the newest at top. */
	uint32_t first_day;
	uint32_t last_day;
} df_explore_timeline_row;

/* A month, week or piece of a trip, where it is drawn. */
typedef struct df_explore_timeline_span
{
	uint32_t index; /* into the model's months, weeks or trips */
	int32_t top;
	int32_t bottom;
} df_explore_timeline_span;

typedef struct df_explore_timeline_layout
{
	int32_t day_height;
	/* A year's header, and so how much of the top the header held there while its year scrolls covers. */
	int32_t year_height;
	int32_t height;
	df_array rows;   /* df_explore_timeline_row */
	df_array months; /* df_explore_timeline_span */
	df_array weeks;  /* df_explore_timeline_span */
	df_array trips;  /* df_explore_timeline_span */
} df_explore_timeline_layout;

/* Initialises layout's arrays. Must be freed with df_explore_timeline_layout_free. Any thread. */
void df_explore_timeline_layout_init(df_explore_timeline_layout* layout);

/* Frees layout's arrays. Any thread. */
void df_explore_timeline_layout_free(df_explore_timeline_layout* layout);

/* Computes the timeline geometry of model at metrics into *out (reusing its arrays). Pure, any thread. */
void df_layout_explore_timeline(const df_explore_model* model, const df_explore_timeline_metrics* metrics,
                                bool tail_unfolded, df_explore_timeline_layout* out);

/* The row under y, the last one above it when past them, or NULL. Valid while layout is unchanged. Any thread. */
const df_explore_timeline_row* df_explore_timeline_row_at(const df_explore_timeline_layout* layout, int32_t y);

/* The day drawn at y, or false where no day is. Writes *out_day on true. Any thread. */
bool df_explore_timeline_day_at(const df_explore_timeline_layout* layout, int32_t y, uint32_t* out_day);

/* The day drawn at y or, at a header or a fold, the newest drawn below it: where the timeline stands. Any thread. */
bool df_explore_timeline_day_near(const df_explore_timeline_layout* layout, int32_t y, uint32_t* out_day);

/* Where day's line is drawn, or false for a day that is not. Writes *out_top on true. Any thread. */
bool df_explore_timeline_top_of(const df_explore_timeline_layout* layout, uint32_t day, int32_t* out_top);

/* Where day's line is drawn or, for one not drawn, the newest older day's: where a time left stands now. Any thread. */
bool df_explore_timeline_top_of_or_older(const df_explore_timeline_layout* layout, uint32_t day, int32_t* out_top);

/* The header of the year y is in, or NULL. Valid while layout is unchanged. Any thread. */
const df_explore_timeline_row* df_explore_timeline_year_row_at(const df_explore_timeline_layout* layout, int32_t y);

/* The header of year, or NULL. Valid while layout is unchanged. Any thread. */
const df_explore_timeline_row* df_explore_timeline_year_row(const df_explore_timeline_layout* layout, int32_t year);

/* The row of the older years, folded or not, or NULL. Valid while layout is unchanged. Any thread. */
const df_explore_timeline_row* df_explore_timeline_tail_row(const df_explore_timeline_layout* layout);

/* The span of spans (df_array of df_explore_timeline_span) holding y, or NULL. Valid while spans is unchanged. */
const df_explore_timeline_span* df_explore_timeline_span_at(const df_array* spans, int32_t y);

/* ---- Targets, panes and lenses ------------------------------------------------------------------------------- */

/* What the pointer can be on in either half. */
typedef enum df_explore_target_kind
{
	DF_EXPLORE_TARGET_NONE = 0,
	DF_EXPLORE_TARGET_CLUSTER,
	DF_EXPLORE_TARGET_YEAR,
	DF_EXPLORE_TARGET_YEAR_PLACE,
	DF_EXPLORE_TARGET_MONTH,
	DF_EXPLORE_TARGET_WEEK,
	DF_EXPLORE_TARGET_WEEKS,
	DF_EXPLORE_TARGET_TRIP,
	/* The row of the older years, and the chevron that unfolds them. */
	DF_EXPLORE_TARGET_TAIL,
	DF_EXPLORE_TARGET_TAIL_TOGGLE,
	/* A day of the calendar, and a date: a column, every year's. */
	DF_EXPLORE_TARGET_CALENDAR_DAY,
	DF_EXPLORE_TARGET_CALENDAR_COLUMN,
	/* A person's years: the face standing for a year, someone most often with them, and the link to the faces
	   suggested as them, on their page in Faces. */
	DF_EXPLORE_TARGET_PERSON_YEAR,
	DF_EXPLORE_TARGET_COMPANION,
	DF_EXPLORE_TARGET_PERSON_REVIEW
} df_explore_target_kind;

typedef struct df_explore_target
{
	df_explore_target_kind kind;
	/* Into the clusters, model years, year places, months, weeks, trips or companions; the day of a calendar day,
	   the column of a calendar date, and the year a face stands for. For weeks, the newer end. */
	uint32_t index;
	/* For weeks, the older end. */
	uint32_t other;
} df_explore_target;

static inline bool df_explore_target_is_none(df_explore_target t)
{
	return t.kind == DF_EXPLORE_TARGET_NONE;
}

static inline bool df_explore_target_eq(df_explore_target a, df_explore_target b)
{
	return a.kind == b.kind && a.index == b.index && a.other == b.other;
}

typedef enum df_explore_pane
{
	DF_EXPLORE_PANE_GLOBE = 0,
	DF_EXPLORE_PANE_TIMELINE,
	DF_EXPLORE_PANE_CALENDAR,
	/* The left half of a person's years. */
	DF_EXPLORE_PANE_PERSON
} df_explore_pane;

/* What the left half shows: where the collection was taken, on the globe, or when, as a calendar of every year. */
typedef enum df_explore_lens
{
	DF_EXPLORE_LENS_PLACES = 0,
	DF_EXPLORE_LENS_CALENDAR
} df_explore_lens;

/* ---- View operations and entry points ------------------------------------------------------------------------ */

extern const df_view_ops df_view_explore_ops;

/* Opens Explore on the whole collection in history. UI thread. */
void df_explore_open(df_view_state* s);

/* Opens Explore at an item: its globe facing where the item was taken and its timeline at the week it was taken.
   Reads path. UI thread. */
void df_explore_show_item(df_view_state* s, dd_string path);

/* Opens a person's years - Explore scoped to person (as Their years in Faces does). Reads person. UI thread. */
void df_explore_open_person(df_view_state* s, dd_string person);

/* Whom Explore is scoped to, or empty for the whole collection. Valid until the next scope change. UI thread. */
dd_string df_explore_person(void);

/* The collection changed; what is shown is worked out again if Explore is active, or marked stale. UI thread. */
void df_explore_collection_changed(df_view_state* s);

/* Face search published what it found, or the face book changed: a person's years are worked out again. UI thread. */
void df_explore_faces_changed(df_view_state* s);

/* Periodic tick while Explore is shown: edge scrolling, delayed tile redraw, and coalesced model rebuilds. UI thread. */
void df_explore_tick_model(df_view_state* s);

/* What the left half shows, which the next Explore opens on too. UI thread. */
df_explore_lens df_explore_current_lens(void);
void df_explore_show_lens(df_view_state* s, df_explore_lens lens);

/* The older years, unfolded on the timeline and the calendar alike, or folded into one row on each. UI thread. */
bool df_explore_tail_unfolded(void);
void df_explore_unfold_tail(df_view_state* s, bool unfolded);

/* Zooms the globe in (+1) or out (-1) about its centre. UI thread. */
void df_explore_step_globe_zoom(int32_t direction);

/* Current model (retained by view; NULL if none) and timeline layout, for tests. UI thread. */
const df_explore_model* df_explore_current_model(void);
const df_explore_timeline_layout* df_explore_timeline(void);
const df_array* df_explore_calendar_columns_now(void);
int32_t df_explore_calendar_first_year(void);
ld_rect df_explore_calendar_day_bounds(uint32_t day);
ld_rect df_explore_calendar_column_bounds(int32_t column);
df_gps df_explore_globe_view(void);
double df_explore_globe_zoom(void);
int32_t df_explore_timeline_scroll(void);

/* Hands a prebuilt model directly to the view for tests (retains model). UI thread. */
void df_explore_model_arrived_for_tests(const df_explore_model* model);
void df_explore_queue_model_for_tests(const df_explore_model* model);
void df_explore_layout_for_tests(void);
uint32_t df_explore_calendar_layouts_for_tests(void);
dd_string df_explore_tooltip_detail_for_tests(dd_slice_u8 buf);
dd_string df_explore_tooltip_picture_for_tests(void);
ld_rect df_explore_keyboard_bounds_for_tests(void);
ld_rect df_explore_timeline_bounds_for_tests(void);
df_explore_target df_explore_target_at_for_tests(ld_point loc);
void df_explore_hover_for_tests(ld_point loc);
df_explore_target df_explore_hovered_for_tests(void);
bool df_explore_has_tooltip_for_tests(void);
void df_explore_tick_hover_turn_for_tests(int64_t elapsed_ms);
ld_rect df_explore_link_bounds_for_tests(df_explore_target target);
dd_string df_explore_link_name_for_tests(df_explore_target target, dd_slice_u8 buf);
void df_explore_click_for_tests(df_view_state* s, ld_point loc);
void df_explore_wheel_for_tests(ld_point loc, float delta_y);
void df_explore_paint_minimap_for_tests(const ui_paint_event* p);

/* Resets static module state for tests. UI thread. */
void df_explore_reset(void);

#ifdef __cplusplus
}
#endif

#endif
