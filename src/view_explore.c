// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Explore view: its globe of the collection's places, zoomed to street level over map
// tiles, or its calendar of every year in the globe's place, beside its timeline of the collection read
// from today back, each pointed at marking the other, and each part opening its items in Items. Scoped to
// a person, a person's years: their name, a face for each year and the people most often with them in the
// left half, and their items on the timeline. The model behind it is model_explore.c's; the globe's
// pixels are render_globe.c's.

#include "view_explore.h"

#include "app.h"
#include "app_colors.h"
#include "app_command_ids.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_text.h"
#include "files.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_locations.h"
#include "model_search.h"

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/theme.h"
#include "libdesktop/ui/types.h"
#include "libdesktop/ui/window.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	EXPLORE_CANVAS_ID = 1,
	EXPLORE_TIMER_TICK = 1,
	EXPLORE_TICK_MS = 50,
	EXPLORE_TURN_TICK_MS = 16,
	/* The most map tiles the globe keeps decoded: a little more than a large window shows at once. */
	EXPLORE_TILE_CAPACITY = 320,
	/* How many pictures off the timeline's window - its bubbles' among them - are held before they are let go. */
	EXPLORE_MAX_SPARE_THUMBNAILS = 64,
	EXPLORE_TOOLTIP_CAP = 512
};

/* The globe is zoomed in steps of a third of a tile level a wheel notch, so three notches show the next
   level's streets. */
static const double EXPLORE_ZOOM_PER_NOTCH = 1.2599210498948732;
/* The colour a time pointed at marks its places in, and the places it does not hold fade to. */
static const draw_color EXPLORE_MARK_COLOR = {0.98f, 0.74f, 0.22f, 1.0f};

typedef struct df_explore_world_vec
{
	double v[3];
} df_explore_world_vec;

typedef struct df_explore_cluster_area_entry
{
	uint32_t cluster;
	df_map_location_area area;
} df_explore_cluster_area_entry;

typedef struct df_explore_trip_label
{
	uint32_t trip;
	ld_rect bounds; /* content pixels */
	int32_t piece_y;
} df_explore_trip_label;

typedef struct df_explore_year_chip
{
	uint32_t year_place;
	ld_rect bounds; /* relative to header top-left */
} df_explore_year_chip;

typedef struct df_explore_year_chips_entry
{
	int32_t year;
	df_array chips; /* df_explore_year_chip */
} df_explore_year_chips_entry;

typedef struct df_explore_mark_label
{
	int32_t column;
	ld_rect bounds;
	char text[128];
} df_explore_mark_label;

typedef struct df_explore_calendar_geometry
{
	ld_rect months;
	ld_rect grid;
	ld_rect marks;
	ld_rect fold;
	ld_rect fold_toggle;
	int32_t first_year;
	int32_t last_year;
	int32_t label_width;
} df_explore_calendar_geometry;

typedef struct df_explore_person_face_rect
{
	int32_t year;
	ld_rect bounds;
} df_explore_person_face_rect;

typedef struct df_explore_person_geometry
{
	ld_rect name;
	ld_rect facts;
	char facts_text[DF_LINE_CAP];
	bool explains;
	ld_rect review;
	char review_text[DF_LINE_CAP];
	df_array faces; /* df_explore_person_face_rect */
	int32_t year_label_height;
	ld_rect companions_heading;
	df_array companions; /* ld_rect */
} df_explore_person_geometry;

typedef struct df_explore_face_tile
{
	const df_image* surface;
	bool cut;
	draw_texture_ref texture;
	const df_image* uploaded;
} df_explore_face_tile;

typedef struct df_explore_thumbnail
{
	df_preview_key key;
	const df_image* surface;
	uint64_t request;
	bool wanted;
	draw_texture_ref texture;
	const df_image* uploaded;
} df_explore_thumbnail;

typedef struct df_explore_timeline_left
{
	uint32_t day;
	int32_t below_top;
	bool tail_unfolded;
} df_explore_timeline_left;

typedef struct df_explore_globe_key
{
	df_gps view;
	double radius;
	ld_size extent;
	uint32_t tile_revision;
} df_explore_globe_key;

typedef struct df_explore_link
{
	df_explore_target target;
	ld_rect bounds;
} df_explore_link;

typedef struct df_explore_view_block
{
	ui_view view;
	ui_canvas_state canvas;
} df_explore_view_block;

static const ui_def explore_def[] = {
	{.kind = UI_ROW, .children = 1},
	{.kind = UI_CANVAS,
     .id = EXPLORE_CANVAS_ID,
     .grow = 1,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(df_explore_view_block, canvas),
     .text = DD_STR("Explore"),
     .flags = UI_FOCUSABLE | UI_TOOLTIP},
};

typedef struct df_view_explore_state
{
	df_explore_view_block block;
	df_view_state* view_state;
	ld_size extent;
	float scale;
	ui_theme theme;
	bool theme_valid;
	char title_buf[DF_LINE_CAP];
	char status_buf[DF_LINE_CAP];

	/* Model & async build */
	const df_explore_model* model;
	const df_explore_model* arrived;
	uint32_t model_generation;
	struct df_explore_model_job* building;
	bool build_again;
	bool stale;
	bool model_due;
	int64_t model_requested_ms;

	/* Globe */
	ld_rect globe_bounds;
	df_globe_renderer globe;
	df_map_tile_cache tiles;
	bool tiles_inited;
	df_gps view;
	double zoom;
	bool view_is_user_set;
	uint32_t globe_turns_seen;
	uint8_t* globe_pixels;
	size_t globe_pixels_size;
	ld_size globe_surface_extent;
	draw_texture_ref globe_texture;
	bool globe_invalid;
	uint32_t tile_revision;
	bool tiles_drawn;
	int64_t globe_rendered_ms;
	bool tiles_waiting;
	df_explore_globe_key rendered;

	/* Globe drag & animated turn */
	bool turning;
	bool animating_turn;
	df_gps grabbed;
	df_gps drag_start_view;
	bool drag_start_view_is_user_set;
	df_gps turn_from;
	df_gps turn_to;
	int64_t turn_start_ms;

	/* Clusters */
	df_explore_clusters clusters;
	bool has_clusters;
	const df_explore_model* clusters_of;
	df_array cluster_vectors; /* df_explore_world_vec */
	uint32_t cluster_generation;
	int32_t cluster_level_asked;
	int64_t cluster_retry_ms;
	df_array cluster_areas;       /* df_explore_cluster_area_entry */
	df_array cluster_areas_asked; /* uint32_t */

	/* Timeline */
	ld_rect timeline_bounds;
	ld_rect timeline_content;
	ld_rect timeline_info_bounds;
	bool show_timeline_info;
	df_explore_timeline_layout layout;
	int32_t scroll_y;
	int32_t scroll_max_y;
	ld_rect scroll_bounds;
	ld_rect scroll_track_bounds;
	bool scroll_dragging;
	int32_t scroll_grab_y;
	int32_t scroll_grab_offset;
	int32_t pad;
	int32_t gutter_width;
	int32_t bars_left;
	int32_t bars_width;
	int32_t lane_left;
	int32_t line_height;
	int32_t title_height;
	int32_t thumbnail_height;
	int32_t rail_width;
	bool tail_unfolded;
	ld_rect tail_toggle;
	ld_rect tail_text;
	df_array trip_labels; /* df_explore_trip_label */
	df_array year_chips;  /* df_explore_year_chips_entry */
	uint32_t busiest_day;

	/* Calendar */
	df_explore_lens lens;
	df_explore_calendar_geometry calendar;
	df_array columns;     /* df_explore_column */
	df_array mark_labels; /* df_explore_mark_label */
	uint32_t calendar_busiest;
	uint8_t* calendar_pixels;
	size_t calendar_pixels_size;
	ld_size calendar_surface_extent;
	draw_texture_ref calendar_texture;
	ld_size calendar_extent;
	float calendar_scale;
	int32_t calendar_line_height;
	uint32_t calendar_layouts;
	bool calendar_invalid;
	bool calendar_pixels_dirty;
	uint32_t calendar_ground;

	/* Person's years */
	char person_buf[DF_NAME_CAP];
	dd_string person;
	df_explore_person_geometry person_pane;
	df_array face_tiles; /* df_explore_face_tile */
	const df_explore_model* face_tiles_of;
	uint32_t face_tile_generation;

	/* Saved timeline position */
	bool has_collection_left;
	df_explore_timeline_left collection_left;
	bool has_stand_at;
	uint32_t stand_day;
	int32_t stand_below_top;

	/* Hover, drag & marks */
	df_explore_target hover;
	df_explore_pane hover_pane;
	ld_point hover_dwell_loc;
	int64_t hover_dwell_since_ms;
	bool hover_dwell_active;
	bool hover_turn_done;
	df_explore_target pressed;
	bool pointer_down;
	bool pointer_moved;
	ld_point press_start_loc;
	ld_point last_pointer_loc;
	bool choosing_weeks;
	uint32_t weeks_anchor;
	uint32_t weeks_end;
	ld_point weeks_loc;
	int64_t weeks_scroll_last_ms;
	df_array cluster_marks; /* uint32_t */
	df_array marked_days;   /* uint32_t */
	uint32_t marked_first_day;
	uint32_t marked_last_day;

	/* Keyboard */
	df_array links; /* df_explore_link */
	bool navigating_links;
	size_t link_index;
	uint32_t keyboard_week;
	bool keyboard_used;
	df_explore_pane keyboard_pane;
	uint32_t keyboard_day;
	bool has_show_day;
	uint32_t show_day;

	/* Thumbnails */
	df_array thumbnails; /* df_explore_thumbnail */
	dd_string tooltip_path;
	size_t visible_thumbnails;

	/* Cached bars */
	df_view_bars bars_cache;
	bool initialized;
} df_view_explore_state;

static df_view_explore_state state = {
	.block = {.view = {.def = explore_def,
                       .count = (uint32_t)(sizeof explore_def / sizeof explore_def[0]),
                       .size = (uint32_t)sizeof(df_explore_view_block),
                       .name = DD_STR("explore")}},
};

/* ---- Forward declarations ------------------------------------------------------------------------------------ */

static void request_model(void);
static void adopt_arrived_model(void);
static void request_clusters(void);
static void request_face_tiles(void);
static void prepare_thumbnails(void);
static void update_status(void);
static void clear_marks(void);
static void set_hover(df_explore_target target);
static void open_target(df_explore_target target);
static df_explore_pane pane_at(ld_point loc);
static void layout_all(draw_text_cache* text_cache, dd_arena* scratch);
static void invalidate_canvas(void);

/* ---- Utility helpers ----------------------------------------------------------------------------------------- */

static int64_t now_ms(void)
{
	return (int64_t)(sys_monotonic_ns() / UINT64_C(1000000));
}

static int32_t i32_min(int32_t a, int32_t b)
{
	return a < b ? a : b;
}

static int32_t i32_max(int32_t a, int32_t b)
{
	return a > b ? a : b;
}

static int32_t i32_clamp(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static double f64_clamp(double v, double lo, double hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static int32_t round_i32(double v)
{
	return (int32_t)llround(v);
}

static int32_t mul_div_i32(int32_t n, int32_t num, int32_t den)
{
	if (den == 0)
	{
		return 0;
	}
	return (int32_t)(((int64_t)n * (int64_t)num) / (int64_t)den);
}

static ld_rect rect_offset(ld_rect r, int32_t dx, int32_t dy)
{
	ld_rect out = {r.left + dx, r.top + dy, r.right + dx, r.bottom + dy};
	return out;
}

static ld_rect rect_inflate(ld_rect r, int32_t dx, int32_t dy)
{
	ld_rect out = {r.left - dx, r.top - dy, r.right + dx, r.bottom + dy};
	return out;
}

static bool rect_is_empty(ld_rect r)
{
	return r.right <= r.left || r.bottom <= r.top;
}

static bool rect_contains(ld_rect r, ld_point pt)
{
	return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

static bool rect_intersects(ld_rect a, ld_rect b)
{
	return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

static ld_rect rect_intersect(ld_rect a, ld_rect b)
{
	ld_rect out = {i32_max(a.left, b.left), i32_max(a.top, b.top), i32_min(a.right, b.right),
	               i32_min(a.bottom, b.bottom)};
	return out;
}

static ld_rectf dip_rect(ld_rect px, float scale)
{
	const float s = scale > 0.0f ? scale : 1.0f;
	ld_rectf out = {(float)px.left / s, (float)px.top / s, (float)(px.right - px.left) / s,
	                (float)(px.bottom - px.top) / s};
	return out;
}

static void ensure_theme(void)
{
	if (state.theme_valid)
	{
		return;
	}
	ui_theme_defaults(true, &state.theme);
	state.theme_valid = true;
}

static draw_color color_alpha(uint32_t color32, float alpha)
{
	return draw_color_with_alpha(draw_color_from_color32(color32), alpha);
}

static uint32_t to_bgra(uint32_t aabbggrr)
{
	const uint32_t r = aabbggrr & 0xffu;
	const uint32_t g = (aabbggrr >> 8) & 0xffu;
	const uint32_t b = (aabbggrr >> 16) & 0xffu;
	return b | (g << 8) | (r << 16) | (0xffu << 24);
}

static uint32_t mix_color32(uint32_t from, uint32_t to, float t)
{
	const uint32_t r0 = from & 0xffu;
	const uint32_t g0 = (from >> 8) & 0xffu;
	const uint32_t b0 = (from >> 16) & 0xffu;
	const uint32_t r1 = to & 0xffu;
	const uint32_t g1 = (to >> 8) & 0xffu;
	const uint32_t b1 = (to >> 16) & 0xffu;
	const uint32_t r = (uint32_t)llround((double)r0 + ((double)r1 - (double)r0) * (double)t);
	const uint32_t g = (uint32_t)llround((double)g0 + ((double)g1 - (double)g0) * (double)t);
	const uint32_t b = (uint32_t)llround((double)b0 + ((double)b1 - (double)b0) * (double)t);
	return (r & 0xffu) | ((g & 0xffu) << 8) | ((b & 0xffu) << 16) | (0xffu << 24);
}

static uint32_t lens_background(void)
{
	ensure_theme();
	return draw_color32_darken(state.theme.ground, 0.45f);
}

/* One hue for each place, the same every time it is drawn. */
static draw_color place_color(const df_explore_place* place)
{
	uint32_t hash = UINT32_C(2166136261);
	for (size_t i = 0; i < place->country.len; ++i)
	{
		const uint8_t c = place->country.p[i];
		const uint8_t lo = (c >= 'A' && c <= 'Z') ? (uint8_t)(c - 'A' + 'a') : c;
		hash = (hash ^ lo) * UINT32_C(16777619);
	}
	for (size_t i = 0; i < place->state.len; ++i)
	{
		const uint8_t c = place->state.p[i];
		const uint8_t lo = (c >= 'A' && c <= 'Z') ? (uint8_t)(c - 'A' + 'a') : c;
		hash = (hash ^ lo) * UINT32_C(16777619);
	}

	const float hue = (float)(hash % 360u) / 60.0f;
	const int32_t sector = (int32_t)hue;
	const float f = hue - (float)sector;
	const float v = 0.88f;
	const float s = 0.55f;
	const float p = v * (1.0f - s);
	const float q = v * (1.0f - s * f);
	const float t = v * (1.0f - s * (1.0f - f));

	switch (sector % 6)
	{
	case 0: return (draw_color){v, t, p, 1.0f};
	case 1: return (draw_color){q, v, p, 1.0f};
	case 2: return (draw_color){p, v, t, 1.0f};
	case 3: return (draw_color){p, q, v, 1.0f};
	case 4: return (draw_color){t, p, v, 1.0f};
	default: return (draw_color){v, p, q, 1.0f};
	}
}

static dd_string abbreviated_count(uint32_t count, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}
	int n = 0;
	if (count >= 100000u)
	{
		n = snprintf((char*)out.p, out.len, "%uk", count / 1000u);
	}
	else if (count >= 1000u)
	{
		n = snprintf((char*)out.p, out.len, "%.1fk", (double)count / 1000.0);
	}
	else
	{
		n = snprintf((char*)out.p, out.len, "%u", count);
	}
	if (n <= 0)
	{
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : out.len - 1;
	return dd_string_make(out.p, len);
}

static dd_string format_grouped_u32(uint32_t count, dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_count((int64_t)count);
	return df_format(df_cs("{}"), (df_fmt_args){&arg, 1}, out);
}

static int32_t marker_radius(uint32_t count, double scale)
{
	const double r = 8.0 + 2.2 * log2((double)(count > 1u ? count : 1u) + 1.0);
	return round_i32((r < 22.0 ? r : 22.0) * scale);
}

static dd_string format_day(uint32_t day, bool with_year, dd_slice_u8 out)
{
	const txt_day d = df_explore_date(day);
	const dd_string mon = txt_month_name(NULL, d.month, true);
	if (with_year)
	{
		const int n = snprintf((char*)out.p, out.len, "%d %.*s %d", d.day, (int)mon.len, (const char*)mon.p, d.year);
		return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
	}
	const int n = snprintf((char*)out.p, out.len, "%d %.*s", d.day, (int)mon.len, (const char*)mon.p);
	return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
}

static dd_string format_days(uint32_t first, uint32_t last, dd_slice_u8 out)
{
	if (first == last)
	{
		return format_day(first, true, out);
	}
	const bool same_year = df_explore_date(first).year == df_explore_date(last).year;
	uint8_t b1[96];
	uint8_t b2[96];
	const dd_string s1 = format_day(first, !same_year, dd_slice_of(b1, sizeof b1));
	const dd_string s2 = format_day(last, true, dd_slice_of(b2, sizeof b2));
	return df_format2(df_tt(DF_T_EXPLORE_RANGE_FMT), s1, s2, out);
}

static dd_string format_days_in_year(uint32_t first, uint32_t last, dd_slice_u8 out)
{
	const bool same_year = df_explore_date(first).year == df_explore_date(last).year;
	if (first == last)
	{
		return format_day(first, !same_year, out);
	}
	uint8_t b1[96];
	uint8_t b2[96];
	const dd_string s1 = format_day(first, !same_year, dd_slice_of(b1, sizeof b1));
	const dd_string s2 = format_day(last, !same_year, dd_slice_of(b2, sizeof b2));
	return df_format2(df_tt(DF_T_EXPLORE_RANGE_FMT), s1, s2, out);
}

static dd_string format_month_year(int32_t year, int32_t month, dd_slice_u8 out)
{
	const dd_string mon = txt_month_name(NULL, month, true);
	const int n = snprintf((char*)out.p, out.len, "%.*s %d", (int)mon.len, (const char*)mon.p, year);
	return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
}

static dd_string format_months(uint32_t first_day, uint32_t last_day, dd_slice_u8 out)
{
	const txt_day first = df_explore_date(first_day);
	const txt_day last = df_explore_date(last_day);
	const dd_string m1 = txt_month_name(NULL, first.month, true);
	if (first.month == last.month)
	{
		return df_text_copy(out, m1);
	}
	const dd_string m2 = txt_month_name(NULL, last.month, true);
	return df_format2(df_tt(DF_T_EXPLORE_RANGE_FMT), m1, m2, out);
}

static dd_string format_years(int32_t newest, int32_t oldest, dd_slice_u8 out)
{
	if (newest == oldest)
	{
		const int n = snprintf((char*)out.p, out.len, "%d", newest);
		return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
	}
	uint8_t b1[32];
	uint8_t b2[32];
	const int n1 = snprintf((char*)b1, sizeof b1, "%d", oldest);
	const int n2 = snprintf((char*)b2, sizeof b2, "%d", newest);
	const dd_string s1 = n1 > 0 ? dd_string_make(b1, (size_t)n1) : df_string_empty();
	const dd_string s2 = n2 > 0 ? dd_string_make(b2, (size_t)n2) : df_string_empty();
	return df_format2(df_tt(DF_T_EXPLORE_RANGE_FMT), s1, s2, out);
}

static dd_string tail_label(const df_explore_model* model, dd_slice_u8 out)
{
	uint8_t ybuf[64];
	uint8_t cbuf[64];
	const dd_string yrs = format_years(model->tail_last_year, model->first_year, dd_slice_of(ybuf, sizeof ybuf));
	const dd_string cnt = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)df_explore_counts_total(&model->tail), 0,
	                                       dd_slice_of(cbuf, sizeof cbuf));
	const int n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s", (int)yrs.len, (const char*)yrs.p, (int)cnt.len,
	                       (const char*)cnt.p);
	return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
}

static dd_string item_count_text(uint32_t total, uint32_t suggested, dd_slice_u8 out)
{
	const dd_string count = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, total, 0, out);
	if (suggested == 0)
	{
		return count;
	}
	uint8_t sbuf[128];
	const dd_string extra = df_format_plural(DF_P_FACES_SUGGESTED_COUNT_FMT, suggested, 0,
	                                         dd_slice_of(sbuf, sizeof sbuf));
	(void)df_text_append(out, df_cs(" \xC2\xB7 "));
	return df_text_append(out, extra);
}

static dd_string year_count_text(const df_explore_year* year, dd_slice_u8 out)
{
	uint8_t cbuf[64];
	const dd_string cnt = format_grouped_u32(df_explore_counts_total(&year->counts), dd_slice_of(cbuf, sizeof cbuf));
	if (year->suggested == 0)
	{
		return df_text_copy(out, cnt);
	}
	uint8_t sbuf[64];
	const dd_string sug = df_format_plural(DF_P_FACES_SUGGESTED_COUNT_FMT, (int64_t)year->suggested, 0,
	                                       dd_slice_of(sbuf, sizeof sbuf));
	const int n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s", (int)cnt.len, (const char*)cnt.p, (int)sug.len,
	                       (const char*)sug.p);
	return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
}

static dd_string format_date_col(int32_t column, dd_slice_u8 out)
{
	int32_t month = 1;
	int32_t day = 1;
	df_explore_column_date(column, &month, &day);
	const dd_string mon = txt_month_short_name(NULL, month, true);
	const int n = snprintf((char*)out.p, out.len, "%d %.*s", day, (int)mon.len, (const char*)mon.p);
	return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
}

static dd_string format_years_of(const df_explore_column* column, dd_slice_u8 out)
{
	return df_format_plural(DF_P_EXPLORE_YEARS_OF_FMT, (int64_t)column->years, (int64_t)column->possible, out);
}

static dd_string occasion_of(int32_t column)
{
	static const df_occasion_type occasions[] = {
		DF_OCCASION_CHRISTMAS_EVE,
		DF_OCCASION_CHRISTMAS,
		DF_OCCASION_NEW_YEAR,
	};
	int32_t month = 1;
	int32_t day = 1;
	df_explore_column_date(column, &month, &day);
	const txt_day date = {2024, month, day, 0, 0, 0};
	const dd_string lang = df_text_of(dd_view_of(df_setting()->language, sizeof df_setting()->language));

	for (size_t i = 0; i < sizeof occasions / sizeof occasions[0]; ++i)
	{
		if (df_is_occasion_day(occasions[i], date))
		{
			return df_occasion_display_name(occasions[i], lang);
		}
	}
	return df_string_empty();
}

static dd_string format_column(int32_t column, const df_explore_column* c, dd_slice_u8 out)
{
	uint8_t dbuf[64];
	uint8_t ybuf[64];
	const dd_string d = format_date_col(column, dd_slice_of(dbuf, sizeof dbuf));
	const dd_string y = format_years_of(c, dd_slice_of(ybuf, sizeof ybuf));
	const dd_string occ = occasion_of(column);
	int n = 0;
	if (occ.len == 0)
	{
		n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s", (int)d.len, (const char*)d.p, (int)y.len,
		             (const char*)y.p);
	}
	else
	{
		n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s \xC2\xB7 %.*s", (int)d.len, (const char*)d.p,
		             (int)occ.len, (const char*)occ.p, (int)y.len, (const char*)y.p);
	}
	return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
}

/* ---- Text measurement and drawing helpers -------------------------------------------------------------------- */

static draw_font make_font(draw_text_cache* tc, float scale, float dip_size, int32_t weight)
{
	if (tc == NULL)
	{
		return 0;
	}
	draw_font font = 0;
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("Segoe UI");
	desc.size = dip_size * (scale > 0.0f ? scale : 1.0f);
	desc.weight = weight;
	(void)draw_font_make(tc, &desc, &font);
	return font;
}

static draw_font dialog_font(draw_text_cache* tc, float scale)
{
	const float sz = df_setting()->large_font ? 14.5f : 12.5f;
	return make_font(tc, scale, sz, 400);
}

static draw_font title_font(draw_text_cache* tc, float scale)
{
	const float sz = df_setting()->large_font ? 18.0f : 16.0f;
	return make_font(tc, scale, sz, 600);
}

static draw_font icon_font(draw_text_cache* tc, float scale, float dip_size)
{
	if (tc == NULL)
	{
		return 0;
	}
	draw_font font = 0;
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("FluentSystemIcons-Resizable");
	desc.size = dip_size * (scale > 0.0f ? scale : 1.0f);
	desc.weight = 400;
	(void)draw_font_make(tc, &desc, &font);
	return font;
}

static ld_size measure_text(draw_text_cache* tc, draw_font font, draw_text_style style, dd_string text, int32_t width)
{
	ld_size sz = {0, 0};
	if (tc == NULL || font == 0 || text.len == 0)
	{
		return sz;
	}
	(void)draw_text_measure(tc, font, style, text, width > 0 ? width : INT32_MAX, 0, &sz);
	return sz;
}

static int32_t font_line_height(draw_text_cache* tc, draw_font font, int32_t fallback)
{
	if (tc == NULL || font == 0)
	{
		return fallback;
	}
	draw_font_info info;
	if (draw_font_metrics(tc, font, &info) == DD_OK && info.height > 0)
	{
		return info.height;
	}
	return fallback;
}

static dd_string fit_text_ellipsis(draw_text_cache* tc, draw_font font, dd_string text, int32_t max_width,
                                   dd_slice_u8 out)
{
	if (max_width <= 0 || text.len == 0)
	{
		return df_string_empty();
	}
	const ld_size full = measure_text(tc, font, DRAW_TEXT_SINGLE_LINE, text, INT32_MAX);
	if (full.width <= max_width)
	{
		return df_text_copy(out, text);
	}
	size_t lo = 0;
	size_t hi = text.len;
	while (lo < hi)
	{
		size_t mid = lo + (hi - lo + 1) / 2;
		while (mid > lo && (text.p[mid] & 0xc0u) == 0x80u)
		{
			--mid;
		}
		if (mid == lo)
		{
			break;
		}
		uint8_t tmp[DF_LINE_CAP];
		const dd_string sub = dd_string_make(text.p, mid);
		const dd_string prefix = df_text_copy(dd_slice_of(tmp, sizeof tmp), sub);
		(void)df_text_append(dd_slice_of(tmp, sizeof tmp), df_cs("\xE2\x80\xA6"));
		const dd_string cand = df_text_of(dd_view_of(tmp, sizeof tmp));
		if (measure_text(tc, font, DRAW_TEXT_SINGLE_LINE, cand, INT32_MAX).width <= max_width)
		{
			lo = prefix.len;
		}
		else
		{
			hi = mid - 1;
		}
	}
	const dd_string best = df_text_copy(out, dd_string_make(text.p, lo));
	(void)best;
	return df_text_append(out, df_cs("\xE2\x80\xA6"));
}

static void draw_text_in_rect(const ui_paint_event* p, draw_font font, draw_text_style style, dd_string text,
                              ld_rect bounds, draw_color colour)
{
	if (p == NULL || font == 0 || text.len == 0 || rect_is_empty(bounds))
	{
		return;
	}
	const int32_t w = bounds.right - bounds.left;
	const bool multiline = style == DRAW_TEXT_MULTILINE || style == DRAW_TEXT_MULTILINE_CENTRE;
	const int32_t h = multiline ? 0 : bounds.bottom - bounds.top;
	const draw_text_layout* layout = NULL;
	if (draw_text_layout_build(p->text, p->scratch, font, style, text, w, h, &layout) != DD_OK || layout == NULL)
	{
		return;
	}
	draw_list_clip_push(p->rec, bounds);
	draw_list_text(p->rec, layout, (ld_point){bounds.left, bounds.top}, colour, (draw_highlight_view){NULL, 0});
	draw_list_clip_pop(p->rec);
}

static void draw_icon_in_rect(const ui_paint_event* p, df_icon icon, ld_rect bounds, draw_color colour)
{
	if (p == NULL || icon == 0 || rect_is_empty(bounds))
	{
		return;
	}
	uint8_t utf8[8];
	const size_t len = txt_utf8_encode((uint32_t)icon, dd_slice_of(utf8, sizeof utf8));
	if (len == 0)
	{
		return;
	}
	const draw_font f = icon_font(p->text, p->scale, 16.0f);
	draw_text_in_rect(p, f, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_make(utf8, len), bounds, colour);
}

static void draw_empty_message(const ui_paint_event* p, ld_rect bounds, dd_string msg)
{
	if (rect_is_empty(bounds) || msg.len == 0)
	{
		return;
	}
	ensure_theme();
	const draw_font f = dialog_font(p->text, p->scale);
	const draw_color faint = color_alpha(state.theme.text, 0.55f);
	const ld_size sz = measure_text(p->text, f, DRAW_TEXT_MULTILINE_CENTRE, msg, bounds.right - bounds.left);
	const int32_t top = bounds.top + i32_max(0, ((bounds.bottom - bounds.top) - sz.height) / 2);
	draw_text_in_rect(p, f, DRAW_TEXT_MULTILINE_CENTRE, msg, (ld_rect){bounds.left, top, bounds.right, bounds.bottom},
	                  faint);
}

static void upload_bgra_texture(draw_texture_ref* tex, const uint8_t* pixels, ld_size extent)
{
	draw_textures* table = pf_textures();
	if (table == NULL || pixels == NULL || extent.width <= 0 || extent.height <= 0)
	{
		return;
	}
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.format = DD_PIXEL_BGRA8;
	view.width = extent.width;
	view.height = extent.height;
	view.pixels = pixels;
	view.stride = (ptrdiff_t)extent.width * 4;
	if (tex->generation != 0 && draw_textures_replace(table, *tex, view) == DD_OK)
	{
		return;
	}
	if (tex->generation != 0)
	{
		draw_textures_remove(table, *tex);
		*tex = (draw_texture_ref){0, 0};
	}
	(void)draw_textures_put(table, view, tex);
}

static void upload_image_texture(draw_texture_ref* tex, const df_image* img)
{
	draw_textures* table = pf_textures();
	if (table == NULL || img == NULL)
	{
		return;
	}
	const dd_image_view iv = df_image_view(img);
	if (tex->generation != 0 && draw_textures_replace(table, *tex, iv) == DD_OK)
	{
		return;
	}
	if (tex->generation != 0)
	{
		draw_textures_remove(table, *tex);
		*tex = (draw_texture_ref){0, 0};
	}
	(void)draw_textures_put(table, iv, tex);
}

/* ---- Timeline geometry --------------------------------------------------------------------------------------- */

void df_explore_timeline_layout_init(df_explore_timeline_layout* layout)
{
	memset(layout, 0, sizeof *layout);
	layout->day_height = 3;
	df_array_init(&layout->rows, sizeof(df_explore_timeline_row));
	df_array_init(&layout->months, sizeof(df_explore_timeline_span));
	df_array_init(&layout->weeks, sizeof(df_explore_timeline_span));
	df_array_init(&layout->trips, sizeof(df_explore_timeline_span));
}

void df_explore_timeline_layout_free(df_explore_timeline_layout* layout)
{
	df_array_free(&layout->rows);
	df_array_free(&layout->months);
	df_array_free(&layout->weeks);
	df_array_free(&layout->trips);
	layout->height = 0;
}

const df_explore_timeline_row* df_explore_timeline_row_at(const df_explore_timeline_layout* layout, int32_t y)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	size_t lo = 0;
	size_t hi = layout->rows.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (rows[mid].top <= y)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo == 0 ? NULL : &rows[lo - 1];
}

bool df_explore_timeline_day_at(const df_explore_timeline_layout* layout, int32_t y, uint32_t* out_day)
{
	const df_explore_timeline_row* r = df_explore_timeline_row_at(layout, y);
	if (r == NULL || r->kind != DF_EXPLORE_ROW_DAYS || y >= r->bottom)
	{
		return false;
	}
	const int32_t dh = layout->day_height > 1 ? layout->day_height : 1;
	const uint32_t back = (uint32_t)((y - r->top) / dh);
	if (back > r->last_day - r->first_day)
	{
		return false;
	}
	*out_day = r->last_day - back;
	return true;
}

bool df_explore_timeline_top_of(const df_explore_timeline_layout* layout, uint32_t day, int32_t* out_top)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	for (size_t i = 0; i < layout->rows.count; ++i)
	{
		const df_explore_timeline_row* r = &rows[i];
		if (r->kind == DF_EXPLORE_ROW_DAYS && day >= r->first_day && day <= r->last_day)
		{
			*out_top = r->top + (int32_t)(r->last_day - day) * layout->day_height;
			return true;
		}
	}
	return false;
}

bool df_explore_timeline_day_near(const df_explore_timeline_layout* layout, int32_t y, uint32_t* out_day)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	const df_explore_timeline_row* at = df_explore_timeline_row_at(layout, y);
	const size_t first = at != NULL ? (size_t)(at - rows) : 0;
	const int32_t dh = layout->day_height > 1 ? layout->day_height : 1;

	for (size_t i = first; i < layout->rows.count; ++i)
	{
		const df_explore_timeline_row* r = &rows[i];
		if (r->kind != DF_EXPLORE_ROW_DAYS)
		{
			continue;
		}
		if (r->top > y)
		{
			*out_day = r->last_day;
			return true;
		}
		const int32_t dy = y > r->top ? y - r->top : 0;
		const uint32_t back = (uint32_t)(dy / dh);
		if (back <= r->last_day - r->first_day)
		{
			*out_day = r->last_day - back;
			return true;
		}
	}
	return false;
}

bool df_explore_timeline_top_of_or_older(const df_explore_timeline_layout* layout, uint32_t day, int32_t* out_top)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	for (size_t i = 0; i < layout->rows.count; ++i)
	{
		const df_explore_timeline_row* r = &rows[i];
		if (r->kind != DF_EXPLORE_ROW_DAYS)
		{
			continue;
		}
		if (day >= r->first_day && day <= r->last_day)
		{
			*out_top = r->top + (int32_t)(r->last_day - day) * layout->day_height;
			return true;
		}
		if (r->last_day < day)
		{
			*out_top = r->top;
			return true;
		}
	}
	return false;
}

const df_explore_timeline_row* df_explore_timeline_year_row_at(const df_explore_timeline_layout* layout, int32_t y)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	const df_explore_timeline_row* r = df_explore_timeline_row_at(layout, y);
	if (r == NULL || r->kind == DF_EXPLORE_ROW_EMPTY_YEARS || r->kind == DF_EXPLORE_ROW_TAIL)
	{
		return NULL;
	}
	ptrdiff_t idx = r - rows;
	while (idx >= 0)
	{
		if (rows[idx].kind == DF_EXPLORE_ROW_YEAR)
		{
			return &rows[idx];
		}
		--idx;
	}
	return NULL;
}

const df_explore_timeline_row* df_explore_timeline_year_row(const df_explore_timeline_layout* layout, int32_t year)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	for (size_t i = 0; i < layout->rows.count; ++i)
	{
		if (rows[i].kind == DF_EXPLORE_ROW_YEAR && rows[i].year == year)
		{
			return &rows[i];
		}
	}
	return NULL;
}

const df_explore_timeline_row* df_explore_timeline_tail_row(const df_explore_timeline_layout* layout)
{
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)layout->rows.p;
	for (size_t i = 0; i < layout->rows.count; ++i)
	{
		if (rows[i].kind == DF_EXPLORE_ROW_TAIL)
		{
			return &rows[i];
		}
	}
	return NULL;
}

const df_explore_timeline_span* df_explore_timeline_span_at(const df_array* spans, int32_t y)
{
	const df_explore_timeline_span* p = (const df_explore_timeline_span*)spans->p;
	size_t lo = 0;
	size_t hi = spans->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (p[mid].top <= y)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo == 0)
	{
		return NULL;
	}
	const df_explore_timeline_span* s = &p[lo - 1];
	return y < s->bottom ? s : NULL;
}

void df_layout_explore_timeline(const df_explore_model* model, const df_explore_timeline_metrics* metrics,
                                bool tail_unfolded, df_explore_timeline_layout* out)
{
	df_array_clear(&out->rows);
	df_array_clear(&out->months);
	df_array_clear(&out->weeks);
	df_array_clear(&out->trips);

	out->day_height = metrics->day_height > 1 ? metrics->day_height : 1;
	out->year_height = metrics->year_height;
	const int32_t day_height = out->day_height;
	int32_t y = metrics->top;

	int32_t empty_newest = 0;
	int32_t empty_oldest = 0;
	bool has_days = false;
	df_explore_timeline_row days_row = {0};
	bool has_gap = false;
	df_explore_timeline_row gap_row = {0};

	size_t month = 0;
	bool in_tail = false;

	const df_explore_year* years = (const df_explore_year*)model->years.p;
	const df_explore_month* months = (const df_explore_month*)model->months.p;

	for (size_t yi = 0; yi < model->years.count; ++yi)
	{
		const df_explore_year* year = &years[yi];
		const size_t first_month = month;
		while (month < model->months.count && months[month].year == year->year)
		{
			++month;
		}

		if (df_explore_model_has_tail(model) && year->year <= model->tail_last_year)
		{
			if (!in_tail)
			{
				in_tail = true;
				if (empty_newest != 0)
				{
					df_explore_timeline_row* er = (df_explore_timeline_row*)df_array_push(&out->rows);
					if (er != NULL)
					{
						*er = (df_explore_timeline_row){
							DF_EXPLORE_ROW_EMPTY_YEARS, y, y + metrics->gap_height, empty_newest, empty_oldest, 0, 0};
					}
					y += metrics->gap_height;
					empty_newest = 0;
				}
				df_explore_timeline_row* tr = (df_explore_timeline_row*)df_array_push(&out->rows);
				if (tr != NULL)
				{
					*tr = (df_explore_timeline_row){DF_EXPLORE_ROW_TAIL,
					                                y,
					                                y + metrics->gap_height,
					                                model->tail_last_year,
					                                model->first_year,
					                                model->first_day,
					                                df_explore_day(model->tail_last_year, 12, 31)};
				}
				y += metrics->gap_height;
			}
			if (!tail_unfolded)
			{
				continue;
			}
		}

		if (df_explore_counts_is_empty(&year->counts) && year->suggested == 0)
		{
			if (empty_newest == 0)
			{
				empty_newest = year->year;
			}
			empty_oldest = year->year;
			continue;
		}

		if (empty_newest != 0)
		{
			df_explore_timeline_row* er = (df_explore_timeline_row*)df_array_push(&out->rows);
			if (er != NULL)
			{
				*er = (df_explore_timeline_row){
					DF_EXPLORE_ROW_EMPTY_YEARS, y, y + metrics->gap_height, empty_newest, empty_oldest, 0, 0};
			}
			y += metrics->gap_height;
			empty_newest = 0;
		}

		df_explore_timeline_row* yr = (df_explore_timeline_row*)df_array_push(&out->rows);
		if (yr != NULL)
		{
			*yr = (df_explore_timeline_row){DF_EXPLORE_ROW_YEAR, y,          y + metrics->year_height,
			                                year->year,          year->year, year->first_day,
			                                year->last_day};
		}
		y += metrics->year_height;

		for (size_t i = first_month; i < month; ++i)
		{
			const df_explore_month* m = &months[i];
			if (df_explore_counts_is_empty(&m->counts) && m->suggested == 0)
			{
				if (has_days)
				{
					days_row.bottom = y;
					df_explore_timeline_row* dr = (df_explore_timeline_row*)df_array_push(&out->rows);
					if (dr != NULL)
					{
						*dr = days_row;
					}
					has_days = false;
				}
				if (has_gap)
				{
					gap_row.first_day = m->first_day;
				}
				else
				{
					has_gap = true;
					gap_row = (df_explore_timeline_row){DF_EXPLORE_ROW_GAP, 0,          0, year->year, year->year,
					                                    m->first_day,       m->last_day};
				}
				continue;
			}

			if (has_gap)
			{
				gap_row.top = y;
				gap_row.bottom = y + metrics->gap_height;
				y = gap_row.bottom;
				df_explore_timeline_row* gr = (df_explore_timeline_row*)df_array_push(&out->rows);
				if (gr != NULL)
				{
					*gr = gap_row;
				}
				has_gap = false;
			}

			if (has_days)
			{
				days_row.first_day = m->first_day;
			}
			else
			{
				has_days = true;
				days_row = (df_explore_timeline_row){DF_EXPLORE_ROW_DAYS, y,          0, year->year, year->year,
				                                     m->first_day,        m->last_day};
			}

			const int32_t height = (int32_t)(m->last_day - m->first_day + 1u) * day_height;
			df_explore_timeline_span* ms = (df_explore_timeline_span*)df_array_push(&out->months);
			if (ms != NULL)
			{
				*ms = (df_explore_timeline_span){(uint32_t)i, y, y + height};
			}
			y += height;
		}

		if (has_days)
		{
			days_row.bottom = y;
			df_explore_timeline_row* dr = (df_explore_timeline_row*)df_array_push(&out->rows);
			if (dr != NULL)
			{
				*dr = days_row;
			}
			has_days = false;
		}
		if (has_gap)
		{
			gap_row.top = y;
			gap_row.bottom = y + metrics->gap_height;
			y = gap_row.bottom;
			df_explore_timeline_row* gr = (df_explore_timeline_row*)df_array_push(&out->rows);
			if (gr != NULL)
			{
				*gr = gap_row;
			}
			has_gap = false;
		}
	}

	if (empty_newest != 0)
	{
		df_explore_timeline_row* er = (df_explore_timeline_row*)df_array_push(&out->rows);
		if (er != NULL)
		{
			*er = (df_explore_timeline_row){
				DF_EXPLORE_ROW_EMPTY_YEARS, y, y + metrics->gap_height, empty_newest, empty_oldest, 0, 0};
		}
		y += metrics->gap_height;
	}
	out->height = y + metrics->bottom;

	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)out->rows.p;
	const df_explore_week* weeks = (const df_explore_week*)model->weeks.p;
	for (uint32_t w = 0; w < (uint32_t)model->weeks.count; ++w)
	{
		int32_t top = INT32_MAX;
		int32_t bottom = INT32_MIN;
		for (size_t ri = 0; ri < out->rows.count; ++ri)
		{
			const df_explore_timeline_row* r = &rows[ri];
			if (r->kind != DF_EXPLORE_ROW_DAYS)
			{
				continue;
			}
			const uint32_t newest = weeks[w].last_day < r->last_day ? weeks[w].last_day : r->last_day;
			const uint32_t oldest = weeks[w].first_day > r->first_day ? weeks[w].first_day : r->first_day;
			if (newest < oldest)
			{
				continue;
			}
			const int32_t t = r->top + (int32_t)(r->last_day - newest) * day_height;
			const int32_t b = r->top + (int32_t)(r->last_day - oldest + 1u) * day_height;
			if (t < top)
			{
				top = t;
			}
			if (b > bottom)
			{
				bottom = b;
			}
		}
		if (top < bottom)
		{
			df_explore_timeline_span* ws = (df_explore_timeline_span*)df_array_push(&out->weeks);
			if (ws != NULL)
			{
				*ws = (df_explore_timeline_span){w, top, bottom};
			}
		}
	}

	const df_explore_trip* trips = (const df_explore_trip*)model->trips.p;
	for (uint32_t t = 0; t < (uint32_t)model->trips.count; ++t)
	{
		for (size_t ri = 0; ri < out->rows.count; ++ri)
		{
			const df_explore_timeline_row* r = &rows[ri];
			if (r->kind != DF_EXPLORE_ROW_DAYS)
			{
				continue;
			}
			const uint32_t newest = trips[t].last_day < r->last_day ? trips[t].last_day : r->last_day;
			const uint32_t oldest = trips[t].first_day > r->first_day ? trips[t].first_day : r->first_day;
			if (newest < oldest)
			{
				continue;
			}
			df_explore_timeline_span* ts = (df_explore_timeline_span*)df_array_push(&out->trips);
			if (ts != NULL)
			{
				*ts = (df_explore_timeline_span){t, r->top + (int32_t)(r->last_day - newest) * day_height,
				                                 r->top + (int32_t)(r->last_day - oldest + 1u) * day_height};
			}
		}
	}
}

/* ---- State lifecycle & graphics cleanup ---------------------------------------------------------------------- */

static void free_texture(draw_texture_ref* tex)
{
	if (tex->generation != 0)
	{
		draw_textures* table = pf_textures();
		if (table != NULL)
		{
			draw_textures_remove(table, *tex);
		}
		*tex = (draw_texture_ref){0, 0};
	}
}

static void clear_year_chips(void)
{
	df_explore_year_chips_entry* entries = (df_explore_year_chips_entry*)state.year_chips.p;
	for (size_t i = 0; i < state.year_chips.count; ++i)
	{
		df_array_free(&entries[i].chips);
	}
	df_array_clear(&state.year_chips);
}

static const df_array* find_year_chips(int32_t year)
{
	const df_explore_year_chips_entry* entries = (const df_explore_year_chips_entry*)state.year_chips.p;
	for (size_t i = 0; i < state.year_chips.count; ++i)
	{
		if (entries[i].year == year)
		{
			return &entries[i].chips;
		}
	}
	return NULL;
}

static df_array* get_or_add_year_chips(int32_t year)
{
	df_explore_year_chips_entry* entries = (df_explore_year_chips_entry*)state.year_chips.p;
	for (size_t i = 0; i < state.year_chips.count; ++i)
	{
		if (entries[i].year == year)
		{
			return &entries[i].chips;
		}
	}
	df_explore_year_chips_entry* e = (df_explore_year_chips_entry*)df_array_push(&state.year_chips);
	if (e == NULL)
	{
		return NULL;
	}
	e->year = year;
	df_array_init(&e->chips, sizeof(df_explore_year_chip));
	return &e->chips;
}

static void clear_face_tiles(void)
{
	df_explore_face_tile* tiles = (df_explore_face_tile*)state.face_tiles.p;
	for (size_t i = 0; i < state.face_tiles.count; ++i)
	{
		df_image_release(tiles[i].surface);
		free_texture(&tiles[i].texture);
	}
	df_array_clear(&state.face_tiles);
	df_explore_model_release(state.face_tiles_of);
	state.face_tiles_of = NULL;
	++state.face_tile_generation;
}

static void clear_thumbnails(void)
{
	df_explore_thumbnail* thumbs = (df_explore_thumbnail*)state.thumbnails.p;
	for (size_t i = 0; i < state.thumbnails.count; ++i)
	{
		df_image_release(thumbs[i].surface);
		free_texture(&thumbs[i].texture);
	}
	df_array_clear(&state.thumbnails);
	state.tooltip_path = df_string_empty();
}

static void free_graphics_resources(void)
{
	free_texture(&state.globe_texture);
	free_texture(&state.calendar_texture);
	df_explore_thumbnail* thumbs = (df_explore_thumbnail*)state.thumbnails.p;
	for (size_t i = 0; i < state.thumbnails.count; ++i)
	{
		free_texture(&thumbs[i].texture);
		thumbs[i].uploaded = NULL;
	}
	df_explore_face_tile* tiles = (df_explore_face_tile*)state.face_tiles.p;
	for (size_t i = 0; i < state.face_tiles.count; ++i)
	{
		free_texture(&tiles[i].texture);
		tiles[i].uploaded = NULL;
	}
}

static void on_tiles_arrived(void* ctx)
{
	(void)ctx;
	++state.tile_revision;
	invalidate_canvas();
}

static void ensure_initialized(void)
{
	if (state.initialized)
	{
		return;
	}
	state.initialized = true;
	state.scale = 1.0f;
	state.zoom = 1.0;
	state.view = df_gps_empty();
	state.grabbed = df_gps_empty();
	state.drag_start_view = df_gps_empty();
	state.turn_from = df_gps_empty();
	state.turn_to = df_gps_empty();
	state.stale = true;
	state.globe_invalid = true;
	state.calendar_invalid = true;
	state.cluster_level_asked = -1;
	state.busiest_day = 1;
	state.calendar_busiest = 1;
	state.lens = df_setting()->explore.calendar ? DF_EXPLORE_LENS_CALENDAR : DF_EXPLORE_LENS_PLACES;
	state.hover_pane = DF_EXPLORE_PANE_TIMELINE;
	state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;

	df_globe_renderer_init(&state.globe);
	df_map_tile_cache_init(&state.tiles, on_tiles_arrived, NULL, EXPLORE_TILE_CAPACITY);
	state.tiles_inited = true;

	df_explore_timeline_layout_init(&state.layout);
	df_explore_clusters_init(&state.clusters);
	df_array_init(&state.cluster_vectors, sizeof(df_explore_world_vec));
	df_array_init(&state.cluster_areas, sizeof(df_explore_cluster_area_entry));
	df_array_init(&state.cluster_areas_asked, sizeof(uint32_t));
	df_array_init(&state.trip_labels, sizeof(df_explore_trip_label));
	df_array_init(&state.year_chips, sizeof(df_explore_year_chips_entry));
	df_array_init(&state.columns, sizeof(df_explore_column));
	df_array_init(&state.mark_labels, sizeof(df_explore_mark_label));
	df_array_init(&state.person_pane.faces, sizeof(df_explore_person_face_rect));
	df_array_init(&state.person_pane.companions, sizeof(ld_rect));
	df_array_init(&state.face_tiles, sizeof(df_explore_face_tile));
	df_array_init(&state.cluster_marks, sizeof(uint32_t));
	df_array_init(&state.marked_days, sizeof(uint32_t));
	df_array_init(&state.thumbnails, sizeof(df_explore_thumbnail));
	df_array_init(&state.links, sizeof(df_explore_link));
}

static void invalidate_canvas(void)
{
	if (ui_view_shown(&state.block.view))
	{
		++state.block.canvas.updates;
		ui_update(&state.block.view, EXPLORE_CANVAS_ID);
	}
}

static bool is_explore_active(void)
{
	return state.view_state != NULL && state.view_state->view_mode == DF_VIEW_TYPE_EXPLORE;
}

static void stop_turn(void)
{
	state.animating_turn = false;
	state.turn_to = df_gps_empty();
}

/* ---- Background workers -------------------------------------------------------------------------------------- */

typedef struct df_explore_model_job
{
	df_ui_parcel parcel;
	df_view_state* view_state;
	df_explore_request req;
	const df_explore_model* model;
	uint32_t generation;
} df_explore_model_job;

static void explore_model_job_free(df_explore_model_job* job)
{
	df_explore_model_release(job->model);
	dd_free(df_alloc(), job, sizeof *job);
}

/* Ends the build under way with the model it made, or with none when it was lost on its way, which the tick asks
   again for. */
static void finish_model_build(const df_explore_model* model, uint32_t generation)
{
	state.building = NULL;
	if (model == NULL)
	{
		state.model_due = true;
	}
	else if (generation == state.model_generation)
	{
		df_explore_model_release(state.arrived);
		state.arrived = model;
		if (is_explore_active())
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
			invalidate_canvas();
		}
	}
	else
	{
		df_explore_model_release(model);
	}

	if (state.build_again)
	{
		state.build_again = false;
		request_model();
	}
	else if (state.view_state != NULL)
	{
		df_explore_tick_model(state.view_state);
	}
}

static void on_model_built_ui(df_ui_parcel* parcel)
{
	df_explore_model_job* job = (df_explore_model_job*)parcel;
	/* A scope change invalidates the result, not the build that must release the queue. */
	if (state.building != job)
	{
		explore_model_job_free(job);
		return;
	}
	const df_explore_model* model = job->model;
	const uint32_t generation = job->generation;
	job->model = NULL;
	explore_model_job_free(job);
	finish_model_build(model, generation);
}

static void return_model_job(void* block)
{
	df_explore_model_job* job = (df_explore_model_job*)block;
	df_explore_request_free(&job->req);
	df_ui_post_parcel(&job->parcel, on_model_built_ui);
}

static void on_model_location_worker(void* block)
{
	df_explore_model_job* job = (df_explore_model_job*)block;
	df_location_cache* locations = (job->view_state != NULL && job->view_state->item_index != NULL)
	                                   ? job->view_state->item_index->locations
	                                   : NULL;
	job->model = df_build_explore_model(&job->req, locations);
	return_model_job(job);
}

static void on_model_query_worker(void* block)
{
	df_explore_model_job* job = (df_explore_model_job*)block;
	if (job->view_state != NULL && job->view_state->item_index != NULL)
	{
		const dd_status status = df_index_state_explore_samples(job->view_state->item_index, &job->req.samples);
		if (status != DD_OK)
		{
			df_log(df_cs("Explore samples"), dd_status_name(status));
			return_model_job(job);
			return;
		}
		if (job->req.person.len > 0)
		{
			df_index_state_scope_explore_request(job->view_state->item_index, &job->req, NULL, 0);
		}
	}
	/* A refused post returns the same job to the UI. */
	(void)df_async_post_owned(DF_QUEUE_LOCATION, on_model_location_worker, job, return_model_job);
}

static void request_model(void)
{
	ensure_initialized();
	if (state.building)
	{
		state.build_again = true;
		return;
	}
	if (state.view_state == NULL)
	{
		return;
	}

	state.stale = false;
	state.model_due = false;
	state.model_requested_ms = now_ms();

	df_explore_model_job* job = (df_explore_model_job*)df_alloc()->alloc(df_alloc()->ctx, sizeof *job);
	if (job == NULL)
	{
		state.model_due = true;
		return;
	}
	memset(job, 0, sizeof *job);
	df_explore_request_init(&job->req);

	int64_t local_now = sys_utc_now();
	(void)sys_utc_to_local(local_now, &local_now);
	job->req.today = txt_date_to_days((txt_date){(uint64_t)local_now});
	job->req.start_year = df_setting()->sidebar.history_start_year;
	job->req.person = state.person;
	job->view_state = state.view_state;
	job->generation = ++state.model_generation;
	state.building = job;
	/* Refusal and success settle the same outstanding build. */
	(void)df_async_post_owned(DF_QUEUE_QUERY, on_model_query_worker, job, return_model_job);
}

typedef struct df_explore_cluster_job
{
	df_ui_parcel parcel;
	dd_status status;
	const df_explore_model* model;
	df_explore_clusters clusters;
	uint32_t generation;
	int32_t level;
} df_explore_cluster_job;

static void explore_cluster_job_free(df_explore_cluster_job* job)
{
	df_explore_clusters_free(&job->clusters);
	df_explore_model_release(job->model);
	dd_free(df_alloc(), job, sizeof *job);
}

static void on_clusters_ui(df_ui_parcel* parcel)
{
	df_explore_cluster_job* job = (df_explore_cluster_job*)parcel;

	if (job->generation == state.cluster_generation && job->model == state.model)
	{
		if (job->status == DD_OK)
		{
			job->status = df_array_reserve(&state.cluster_vectors, job->clusters.clusters.count);
		}
		if (job->status != DD_OK)
		{
			df_log(df_cs("Explore clusters"), dd_status_name(job->status));
			state.cluster_level_asked = -1;
			state.cluster_retry_ms = now_ms() + 1000;
			explore_cluster_job_free(job);
			return;
		}
		df_explore_clusters_free(&state.clusters);
		state.clusters = job->clusters;
		df_explore_clusters_init(&job->clusters);
		state.has_clusters = true;
		df_explore_model_release(state.clusters_of);
		state.clusters_of = df_explore_model_retain(job->model);
		/* Areas asked of the clusters these replace answer for indices they no longer name. */
		++state.cluster_generation;

		df_array_clear(&state.cluster_vectors);
		const df_explore_cluster* cs = (const df_explore_cluster*)state.clusters.clusters.p;
		for (size_t i = 0; i < state.clusters.clusters.count; ++i)
		{
			df_explore_world_vec* wv = (df_explore_world_vec*)df_array_push(&state.cluster_vectors);
			if (wv != NULL)
			{
				df_globe_world_vector(cs[i].centre, wv->v);
			}
		}
		df_array_clear(&state.cluster_areas);
		df_array_clear(&state.cluster_areas_asked);
		state.hover = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
		clear_marks();
		invalidate_canvas();
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
	}

	explore_cluster_job_free(job);
}

static void return_cluster_job(void* block)
{
	df_explore_cluster_job* job = (df_explore_cluster_job*)block;
	df_ui_post_parcel(&job->parcel, on_clusters_ui);
}

static void on_clusters_worker(void* block)
{
	df_explore_cluster_job* job = (df_explore_cluster_job*)block;
	job->status = df_cluster_explore_model(job->model, job->level, &job->clusters);
	return_cluster_job(job);
}

typedef struct df_explore_area_job
{
	df_ui_parcel parcel;
	df_view_state* view_state;
	uint32_t cluster;
	uint32_t generation;
	df_map_location_area area;
} df_explore_area_job;

static void forget_area_asked(uint32_t cluster);

static void on_area_named_ui(df_ui_parcel* block)
{
	df_explore_area_job* job = (df_explore_area_job*)block;

	if (job->generation == state.cluster_generation && state.has_clusters &&
	    job->cluster < (uint32_t)state.clusters.clusters.count)
	{
		df_explore_cluster_area_entry* entries = (df_explore_cluster_area_entry*)state.cluster_areas.p;
		bool found = false;
		for (size_t i = 0; i < state.cluster_areas.count; ++i)
		{
			if (entries[i].cluster == job->cluster)
			{
				entries[i].area = job->area;
				found = true;
				break;
			}
		}
		if (!found)
		{
			df_explore_cluster_area_entry* e = (df_explore_cluster_area_entry*)df_array_push(&state.cluster_areas);
			if (e != NULL)
			{
				e->cluster = job->cluster;
				e->area = job->area;
			}
			else
			{
				forget_area_asked(job->cluster);
			}
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
	}

	dd_free(df_alloc(), job, sizeof *job);
}

static void forget_area_asked(uint32_t cluster)
{
	const uint32_t* asked = (const uint32_t*)state.cluster_areas_asked.p;
	for (size_t i = 0; i < state.cluster_areas_asked.count; ++i)
	{
		if (asked[i] == cluster)
		{
			df_array_remove(&state.cluster_areas_asked, i);
			return;
		}
	}
}

/* An area that was never named is asked for again by the next hover. */
static void on_area_lost_ui(df_ui_parcel* parcel)
{
	df_explore_area_job* job = (df_explore_area_job*)parcel;
	if (job->generation == state.cluster_generation)
	{
		forget_area_asked(job->cluster);
	}
	dd_free(df_alloc(), job, sizeof *job);
}

static void explore_area_job_release(void* block)
{
	df_explore_area_job* job = (df_explore_area_job*)block;
	df_ui_post_parcel(&job->parcel, on_area_lost_ui);
}

static void on_area_name_worker(void* block)
{
	df_explore_area_job* job = (df_explore_area_job*)block;
	df_location_cache* locations = (job->view_state != NULL && job->view_state->item_index != NULL)
	                                   ? job->view_state->item_index->locations
	                                   : NULL;
	if (locations != NULL)
	{
		const df_location selected = df_name_map_area(locations, &job->area);
		if (selected.id == 0)
		{
			(void)df_text_copy(dd_slice_of(job->area.name, sizeof job->area.name), df_tt(DF_T_LOCATION_REMOTE));
			job->area.place_position = df_gps_empty();
		}
		else
		{
			(void)df_qualified_name(&selected, dd_slice_of(job->area.name, sizeof job->area.name));
			job->area.place_position = selected.position;
		}
		job->area.state = selected.state;
		job->area.country = selected.country;
		job->area.population = selected.population;
	}
	df_ui_post_parcel(&job->parcel, on_area_named_ui);
}

typedef struct df_explore_faces_job
{
	df_ui_parcel parcel;
	df_view_state* view_state;
	const df_explore_model* model;
	uint32_t generation;
	df_array surfaces; /* const df_image* */
} df_explore_faces_job;

static void explore_faces_job_free(df_explore_faces_job* job)
{
	const df_image** imgs = (const df_image**)job->surfaces.p;
	for (size_t i = 0; i < job->surfaces.count; ++i)
	{
		df_image_release(imgs[i]);
	}
	df_array_free(&job->surfaces);
	df_explore_model_release(job->model);
	dd_free(df_alloc(), job, sizeof *job);
}

static void on_face_tiles_ui(df_ui_parcel* block)
{
	df_explore_faces_job* job = (df_explore_faces_job*)block;

	const df_image** imgs = (const df_image**)job->surfaces.p;
	if (job->generation == state.face_tile_generation && job->model == state.model)
	{
		df_explore_face_tile* tiles = (df_explore_face_tile*)state.face_tiles.p;
		for (size_t i = 0; i < job->surfaces.count && i < state.face_tiles.count; ++i)
		{
			df_image_release(tiles[i].surface);
			tiles[i].surface = imgs[i];
			tiles[i].cut = true;
			imgs[i] = NULL;
		}
		invalidate_canvas();
	}
	explore_faces_job_free(job);
}

/* Tiles that were never cut are asked for again by the next refresh. */
static void on_face_tiles_lost_ui(df_ui_parcel* parcel)
{
	df_explore_faces_job* job = (df_explore_faces_job*)parcel;
	if (job->generation == state.face_tile_generation && job->model == state.model)
	{
		df_explore_model_release(state.face_tiles_of);
		state.face_tiles_of = NULL;
	}
	explore_faces_job_free(job);
}

static void explore_faces_job_release(void* block)
{
	df_explore_faces_job* job = (df_explore_faces_job*)block;
	df_ui_post_parcel(&job->parcel, on_face_tiles_lost_ui);
}

static void on_face_tiles_worker(void* block)
{
	df_explore_faces_job* job = (df_explore_faces_job*)block;

	const int32_t edge = 128;
	df_files ff;
	const bool ff_ok = df_files_init(&ff) == DD_OK;
	const df_explore_face* faces = (const df_explore_face*)job->model->faces.p;
	const double decode_edge = (double)df_faces_defaults()->decode_edge;

	for (size_t i = 0; i < job->model->faces.count; ++i)
	{
		const df_image** slot = (const df_image**)df_array_push(&job->surfaces);
		if (slot == NULL)
		{
			continue;
		}
		*slot = NULL;
		if (!ff_ok || !df_explore_face_has_area(&faces[i]) || job->view_state == NULL ||
		    job->view_state->item_index == NULL)
		{
			continue;
		}
		df_index_file file;
		if (!df_index_state_find_item(job->view_state->item_index, faces[i].path, &file) || file.ft == NULL)
		{
			continue;
		}
		const bool from_video = faces[i].has_frame_ms;
		if (file.ft->group != &df_file_group_photo && !from_video)
		{
			continue;
		}
		const double scale = faces[i].area.width > faces[i].area.height ? faces[i].area.width * 1.6
		                                                                : faces[i].area.height * 1.6;
		double bound_d = ceil((double)edge / (scale > 1e-6 ? scale : 1e-6));
		bound_d = f64_clamp(bound_d, (double)edge, decode_edge);
		const int32_t bound = (int32_t)bound_d;
		const df_image* src = df_decode_face_source(&ff, faces[i].path, file.ft, from_video,
		                                            from_video ? faces[i].frame_ms : 0u, (ld_size){bound, bound});
		if (src != NULL)
		{
			*slot = df_faces_cut_tile(src, faces[i].area, edge);
			df_image_release(src);
		}
	}

	if (ff_ok)
	{
		df_files_free(&ff);
	}
	df_ui_post_parcel(&job->parcel, on_face_tiles_ui);
}

static void request_face_tiles(void)
{
	clear_face_tiles();
	state.face_tiles_of = df_explore_model_retain(state.model);
	if (state.model == NULL || state.model->faces.count == 0)
	{
		return;
	}
	const dd_status status = df_array_reserve(&state.face_tiles, state.model->faces.count);
	if (status != DD_OK)
	{
		df_log(df_cs("Explore face tiles"), dd_status_name(status));
		df_explore_model_release(state.face_tiles_of);
		state.face_tiles_of = NULL;
		return;
	}
	for (size_t i = 0; i < state.model->faces.count; ++i)
	{
		(void)df_array_push(&state.face_tiles);
	}

	df_explore_faces_job* job = (df_explore_faces_job*)df_alloc()->alloc(df_alloc()->ctx, sizeof *job);
	if (job == NULL)
	{
		df_explore_model_release(state.face_tiles_of);
		state.face_tiles_of = NULL;
		return;
	}
	job->view_state = state.view_state;
	job->model = df_explore_model_retain(state.model);
	job->generation = state.face_tile_generation;
	df_array_init(&job->surfaces, sizeof(const df_image*));

	const dd_status reserved = df_array_reserve(&job->surfaces, state.model->faces.count);
	if (reserved != DD_OK)
	{
		df_log(df_cs("Explore face surfaces"), dd_status_name(reserved));
		on_face_tiles_lost_ui(&job->parcel);
		return;
	}
	(void)df_async_post_owned(DF_QUEUE_THUMBNAIL_DECODE, on_face_tiles_worker, job, explore_faces_job_release);
}

/* Kept across resets so a late reply cannot match a new entry for the same path. */
static uint64_t thumb_request;

static df_explore_thumbnail* find_thumbnail(dd_string path)
{
	df_explore_thumbnail* thumbs = (df_explore_thumbnail*)state.thumbnails.p;
	for (size_t i = 0; i < state.thumbnails.count; ++i)
	{
		if (dd_string_eq(thumbs[i].key.path, path))
		{
			return &thumbs[i];
		}
	}
	return NULL;
}

static void on_thumb_ui(uint64_t request, df_preview_key key, const df_image* image)
{
	df_explore_thumbnail* t = find_thumbnail(key.path);
	if (t == NULL || t->request != request || state.view_state == NULL)
	{
		return;
	}
	t->request = 0;
	if (image != NULL && df_preview_key_eq(key, df_index_preview_key(state.view_state->item_index, key.path)))
	{
		t->surface = df_image_retain(image);
		if (dd_string_eq(state.tooltip_path, key.path))
		{
			ui_tooltip_refresh(&state.block.view, EXPLORE_CANVAS_ID);
		}
		invalidate_canvas();
	}
}

static df_explore_thumbnail* request_thumbnail(dd_string path)
{
	if (path.len == 0 || state.view_state == NULL)
	{
		return NULL;
	}
	const df_preview_key key = df_index_preview_key(state.view_state->item_index, path);
	if (key.path.len == 0)
	{
		return NULL;
	}
	df_explore_thumbnail* t = find_thumbnail(path);
	if (t == NULL)
	{
		t = (df_explore_thumbnail*)df_array_push(&state.thumbnails);
		if (t == NULL)
		{
			return NULL;
		}
	}
	else if (!df_preview_key_eq(t->key, key))
	{
		df_image_release(t->surface);
		free_texture(&t->texture);
		*t = (df_explore_thumbnail){0};
	}
	t->key = key;
	t->wanted = true;
	if (t->surface == NULL && t->request == 0)
	{
		if (++thumb_request == 0)
		{
			++thumb_request;
		}
		t->request = thumb_request;
		df_index_request_preview(key, thumb_request, on_thumb_ui);
	}
	return t;
}

/* ---- Globe --------------------------------------------------------------------------------------------------- */

static double globe_radius(void)
{
	const int32_t margin = round_i32(28.0 * (double)state.scale);
	const int32_t w = state.globe_bounds.right - state.globe_bounds.left;
	const int32_t h = state.globe_bounds.bottom - state.globe_bounds.top;
	const int32_t half = (w < h ? w : h) / 2 - margin;
	const int32_t fit = half > 16 ? half : 16;
	return (double)fit * state.zoom;
}

static df_globe_projection current_projection(void)
{
	const ld_point centre = {(state.globe_bounds.left + state.globe_bounds.right) / 2,
	                         (state.globe_bounds.top + state.globe_bounds.bottom) / 2};
	return df_globe_projection_make(state.view, centre, globe_radius());
}

static void follow_globe_turns(void)
{
	if (state.view_state == NULL || state.globe_turns_seen == state.view_state->globe_turns)
	{
		return;
	}
	state.globe_turns_seen = state.view_state->globe_turns;
	if (!df_gps_is_valid(state.view_state->globe_facing))
	{
		return;
	}
	stop_turn();
	state.view = state.view_state->globe_facing;
	state.zoom = 1.0;
	state.view_is_user_set = true;
	state.globe_invalid = true;
}

static void publish_globe_turn(void)
{
	if (state.view_state == NULL)
	{
		return;
	}
	df_view_state_turn_globes(state.view_state, state.view);
	state.globe_turns_seen = state.view_state->globe_turns;
}

static void frame_on_collection(void)
{
	if (state.view_is_user_set || state.model == NULL)
	{
		return;
	}
	df_globe_framer framer;
	df_globe_framer_init(&framer);
	const df_explore_located* located = (const df_explore_located*)state.model->located.p;
	for (size_t i = 0; i < state.model->located.count; ++i)
	{
		df_globe_framer_add(&framer, located[i].coordinate, 1.0);
	}
	const df_gps framed = df_globe_framer_view(&framer);
	if (df_gps_is_valid(framed))
	{
		state.view = framed;
		state.globe_invalid = true;
	}
}

static bool step_turn(void)
{
	if (!state.animating_turn || !df_gps_is_valid(state.turn_to))
	{
		state.animating_turn = false;
		return false;
	}
	const double duration_ms = 650.0;
	const double t = f64_clamp((double)(now_ms() - state.turn_start_ms) / duration_ms, 0.0, 1.0);
	const double eased = t * t * (3.0 - 2.0 * t);

	double from[3];
	double to[3];
	df_globe_world_vector(state.turn_from, from);
	df_globe_world_vector(state.turn_to, to);
	const double cosine = f64_clamp(from[0] * to[0] + from[1] * to[1] + from[2] * to[2], -1.0, 1.0);
	const double angle = acos(cosine);
	double along[3] = {to[0], to[1], to[2]};
	if (angle > 1e-6)
	{
		const double sin_a = sin(angle);
		const double a = sin((1.0 - eased) * angle) / sin_a;
		const double b = sin(eased * angle) / sin_a;
		for (int i = 0; i < 3; ++i)
		{
			along[i] = a * from[i] + b * to[i];
		}
	}

	state.view = df_gps_make(df_rad2deg(asin(f64_clamp(along[1], -1.0, 1.0))),
	                         df_globe_safe_longitude(df_rad2deg(atan2(along[0], along[2]))));
	state.globe_invalid = true;
	invalidate_canvas();

	if (t < 1.0)
	{
		return true;
	}
	state.animating_turn = false;
	state.turn_to = df_gps_empty();
	return false;
}

static void show_marked_places(void)
{
	if (state.cluster_marks.count == 0 || !state.has_clusters ||
	    state.cluster_vectors.count != state.cluster_marks.count || state.turning || state.zoom > 4.0)
	{
		return;
	}

	const df_globe_projection sphere = current_projection();
	df_globe_framer framer;
	df_globe_framer_init(&framer);
	bool marked = false;

	const uint32_t* marks = (const uint32_t*)state.cluster_marks.p;
	const df_explore_world_vec* vecs = (const df_explore_world_vec*)state.cluster_vectors.p;
	const df_explore_cluster* cs = (const df_explore_cluster*)state.clusters.clusters.p;

	for (size_t i = 0; i < state.cluster_marks.count; ++i)
	{
		if (marks[i] == 0)
		{
			continue;
		}
		marked = true;
		ld_point at = {0, 0};
		if (df_globe_projection_project_world(&sphere, vecs[i].v, &at, NULL) && rect_contains(state.globe_bounds, at))
		{
			return;
		}
		df_globe_framer_add(&framer, cs[i].centre, (double)marks[i]);
	}

	const df_gps target = df_globe_framer_view(&framer);
	if (!marked || !df_gps_is_valid(target) || df_gps_equal(target, state.turn_to))
	{
		return;
	}

	state.view_is_user_set = true;
	state.turn_from = state.view;
	state.turn_to = target;
	state.turn_start_ms = now_ms();
	state.animating_turn = true;
	if (ui_view_shown(&state.block.view))
	{
		(void)ui_view_timer(&state.block.view, EXPLORE_TIMER_TICK, EXPLORE_TURN_TICK_MS);
	}
}

static void request_clusters(void)
{
	if (state.model == NULL || state.person.len != 0 || now_ms() < state.cluster_retry_ms)
	{
		return;
	}
	const double s = (double)state.scale > 0.25 ? (double)state.scale : 0.25;
	const int32_t level = df_explore_cluster_level(globe_radius() / s);
	if (level == state.cluster_level_asked)
	{
		return;
	}
	state.cluster_level_asked = level;
	state.cluster_retry_ms = 0;

	df_explore_cluster_job* job = (df_explore_cluster_job*)df_alloc()->alloc(df_alloc()->ctx, sizeof *job);
	if (job == NULL)
	{
		state.cluster_level_asked = -1;
		state.cluster_retry_ms = now_ms() + 1000;
		return;
	}
	job->status = DD_CANCELLED;
	job->model = df_explore_model_retain(state.model);
	df_explore_clusters_init(&job->clusters);
	job->generation = ++state.cluster_generation;
	job->level = level;

	/* Refusal returns the cancelled job for a delayed retry. */
	(void)df_async_post_owned(DF_QUEUE_QUERY, on_clusters_worker, job, return_cluster_job);
}

static void zoom_globe(double factor, bool has_about, ld_point about)
{
	stop_turn();
	const df_globe_projection before = current_projection();
	df_gps anchor = df_gps_empty();
	const bool has_anchor = has_about && df_globe_projection_unproject(&before, about, &anchor);
	const double fit = before.radius / state.zoom > 1.0 ? before.radius / state.zoom : 1.0;
	const double max_z = 256.0 * pow(2.0, (double)DF_GLOBE_MAX_TILE_LEVEL) / (2.0 * DF_GLOBE_PI) / fit;
	const double max_zoom = max_z > 1.0 ? max_z : 1.0;
	const double zoom = f64_clamp(state.zoom * factor, 1.0, max_zoom);
	if (zoom == state.zoom)
	{
		return;
	}
	state.zoom = zoom;

	if (has_anchor && has_about)
	{
		const df_globe_projection after = current_projection();
		const double unit_x = (double)(about.x - after.center.x) / after.radius;
		const double unit_y = (double)(after.center.y - about.y) / after.radius;
		df_gps placed = df_gps_empty();
		if (df_globe_view_placing(anchor, unit_x, unit_y, state.view, &placed))
		{
			state.view = placed;
			publish_globe_turn();
		}
	}

	state.view_is_user_set = true;
	state.globe_invalid = true;
	request_clusters();
	invalidate_canvas();
}

static df_map_location_area cluster_area(uint32_t cluster)
{
	const df_explore_cluster_area_entry* entries = (const df_explore_cluster_area_entry*)state.cluster_areas.p;
	for (size_t i = 0; i < state.cluster_areas.count; ++i)
	{
		if (entries[i].cluster == cluster)
		{
			return entries[i].area;
		}
	}
	const df_explore_cluster* cs = (const df_explore_cluster*)state.clusters.clusters.p;
	const df_explore_cluster* c = &cs[cluster];
	df_map_location_area area;
	memset(&area, 0, sizeof area);
	area.count = c->count;
	area.position = c->centre;
	area.place_position = df_gps_empty();
	area.min_latitude = c->min_latitude;
	area.min_longitude = c->min_longitude;
	area.max_latitude = c->max_latitude;
	area.max_longitude = c->max_longitude;
	return area;
}

static void resolve_cluster(uint32_t cluster)
{
	if (!state.has_clusters || cluster >= (uint32_t)state.clusters.clusters.count)
	{
		return;
	}
	const uint32_t* asked = (const uint32_t*)state.cluster_areas_asked.p;
	for (size_t i = 0; i < state.cluster_areas_asked.count; ++i)
	{
		if (asked[i] == cluster)
		{
			return;
		}
	}
	uint32_t* slot = (uint32_t*)df_array_push(&state.cluster_areas_asked);
	if (slot == NULL)
	{
		return;
	}
	*slot = cluster;

	df_explore_area_job* job = (df_explore_area_job*)df_alloc()->alloc(df_alloc()->ctx, sizeof *job);
	if (job == NULL)
	{
		forget_area_asked(cluster);
		return;
	}
	job->view_state = state.view_state;
	job->cluster = cluster;
	job->generation = state.cluster_generation;
	job->area = cluster_area(cluster);

	(void)df_async_post_owned(DF_QUEUE_LOCATION, on_area_name_worker, job, explore_area_job_release);
}

typedef struct df_explore_tile_ctx
{
	int32_t max_level;
	df_array wanted; /* df_map_tile_id */
	bool drawn;
} df_explore_tile_ctx;

static int32_t tile_src_max_level(void* ctx)
{
	const df_explore_tile_ctx* tc = (const df_explore_tile_ctx*)ctx;
	return tc->max_level;
}

static const df_image* tile_src_tile(void* ctx, int32_t z, int32_t x, int32_t y)
{
	df_explore_tile_ctx* tc = (df_explore_tile_ctx*)ctx;
	const df_image* img = df_map_tile_cache_surface(&state.tiles, (df_map_tile_id){x, y, z});
	if (img != NULL)
	{
		tc->drawn = true;
	}
	return img;
}

static void tile_src_want(void* ctx, int32_t z, int32_t x, int32_t y)
{
	df_explore_tile_ctx* tc = (df_explore_tile_ctx*)ctx;
	const df_map_tile_id* existing = (const df_map_tile_id*)tc->wanted.p;
	for (size_t i = 0; i < tc->wanted.count; ++i)
	{
		if (existing[i].z == z && existing[i].x == x && existing[i].y == y)
		{
			return;
		}
	}
	df_map_tile_id* id = (df_map_tile_id*)df_array_push(&tc->wanted);
	if (id != NULL)
	{
		*id = (df_map_tile_id){x, y, z};
	}
}

static df_explore_target globe_target_at(ld_point loc)
{
	if (!state.has_clusters || state.cluster_vectors.count != state.clusters.clusters.count ||
	    !rect_contains(state.globe_bounds, loc))
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	const df_globe_projection sphere = current_projection();
	const df_explore_cluster* clusters = (const df_explore_cluster*)state.clusters.clusters.p;
	const df_explore_world_vec* vecs = (const df_explore_world_vec*)state.cluster_vectors.p;

	for (size_t i = state.clusters.clusters.count; i-- > 0;)
	{
		ld_point at = {0, 0};
		if (!df_globe_projection_project_world(&sphere, vecs[i].v, &at, NULL))
		{
			continue;
		}
		const int32_t r = marker_radius(clusters[i].count, (double)state.scale);
		const int64_t dx = (int64_t)(at.x - loc.x);
		const int64_t dy = (int64_t)(at.y - loc.y);
		if (dx * dx + dy * dy <= (int64_t)r * (int64_t)r)
		{
			return (df_explore_target){DF_EXPLORE_TARGET_CLUSTER, (uint32_t)i, 0};
		}
	}
	return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
}

static void render_clusters(const ui_paint_event* p, const df_globe_projection* sphere)
{
	if (!state.has_clusters || state.cluster_vectors.count != state.clusters.clusters.count)
	{
		return;
	}
	ensure_theme();
	const df_explore_cluster* clusters = (const df_explore_cluster*)state.clusters.clusters.p;
	const df_explore_world_vec* vecs = (const df_explore_world_vec*)state.cluster_vectors.p;
	const bool marking = state.cluster_marks.count > 0;
	const uint32_t* marks = (const uint32_t*)state.cluster_marks.p;
	const int32_t hovered = state.hover.kind == DF_EXPLORE_TARGET_CLUSTER ? (int32_t)state.hover.index : -1;
	const ld_rect visible = rect_inflate(state.globe_bounds, round_i32(32.0 * (double)state.scale),
	                                     round_i32(32.0 * (double)state.scale));
	const float ring = state.scale > 1.0f ? 1.5f * state.scale : 1.5f;
	const draw_font f = dialog_font(p->text, p->scale);
	const draw_color orange = draw_color_from_color32(DF_COLOR_COLLECTION_ORANGE);

	for (size_t i = 0; i < state.clusters.clusters.count; ++i)
	{
		ld_point at = {0, 0};
		double depth = 0.0;
		if (!df_globe_projection_project_world(sphere, vecs[i].v, &at, &depth) || !rect_contains(visible, at))
		{
			continue;
		}
		const uint32_t marked = marking && i < state.cluster_marks.count ? marks[i] : 0u;
		const int32_t r = marker_radius(marking && marked != 0 ? marked : clusters[i].count, (double)state.scale);
		const ld_rect circle = {at.x - r, at.y - r, at.x + r, at.y + r};

		const float limb = (float)f64_clamp((depth - DF_GLOBE_MIN_VISIBLE_Z) / 0.25, 0.0, 1.0);
		const float alpha = limb * (marking && marked == 0 ? 0.28f : 1.0f);
		const draw_color fill = marking && marked != 0 ? EXPLORE_MARK_COLOR : orange;

		draw_list_fill_ellipse(p->rec, circle, draw_color_with_alpha(fill, 0.72f * alpha));
		draw_list_ellipse(p->rec, circle, ring, (draw_color){1.0f, 1.0f, 1.0f, 0.55f * alpha});

		if (r >= round_i32(10.0 * (double)state.scale))
		{
			uint8_t cbuf[32];
			const uint32_t count = marking && marked != 0 ? marked : clusters[i].count;
			const dd_string txt = abbreviated_count(count, dd_slice_of(cbuf, sizeof cbuf));
			draw_text_in_rect(p, f, DRAW_TEXT_SINGLE_LINE_CENTRE, txt, circle,
			                  (draw_color){1.0f, 1.0f, 1.0f, 0.95f * alpha});
		}

		if ((int32_t)i == hovered)
		{
			const int32_t pad = round_i32(3.0 * (double)state.scale);
			const ld_rect outer = rect_inflate(circle, pad, pad);
			draw_list_ellipse(p->rec, outer, ring * 1.6f, (draw_color){1.0f, 1.0f, 1.0f, 0.9f});
		}
	}
}

static void render_globe(const ui_paint_event* p)
{
	const ld_rect bounds = state.globe_bounds;
	if (rect_is_empty(bounds))
	{
		return;
	}
	ensure_theme();
	draw_list_clip_push(p->rec, bounds);
	draw_list_fill_rect(p->rec, bounds, draw_color_from_color32(lens_background()));

	const df_globe_projection sphere = current_projection();
	const double radius = sphere.radius;
	const ld_point centre = sphere.center;
	const int32_t bw = bounds.right - bounds.left;
	const int32_t bh = bounds.bottom - bounds.top;

	if (radius < (double)(bw + bh))
	{
		const draw_color glow = {0.35f, 0.6f, 1.0f, 0.05f};
		for (int32_t i = 6; i >= 1; --i)
		{
			const int32_t r = round_i32(radius + (double)i * 3.0 * (double)state.scale);
			draw_list_fill_ellipse(p->rec, (ld_rect){centre.x - r, centre.y - r, centre.x + r, centre.y + r}, glow);
		}
	}

	const ld_size extent = {bw, bh};
	const bool key_same = df_gps_equal(state.view, state.rendered.view) && radius == state.rendered.radius &&
	                      extent.width == state.rendered.extent.width && extent.height == state.rendered.extent.height;
	const bool tiles_only = !state.globe_invalid && state.globe_texture.generation != 0 && key_same &&
	                        state.tile_revision != state.rendered.tile_revision;
	state.tiles_waiting = tiles_only && now_ms() - state.globe_rendered_ms < 100;

	if (!state.tiles_waiting &&
	    (state.globe_invalid || !key_same || state.tile_revision != state.rendered.tile_revision ||
	     state.globe_texture.generation == 0))
	{
		const size_t needed = (size_t)extent.width * (size_t)extent.height * 4u;
		if (state.globe_pixels == NULL || state.globe_surface_extent.width != extent.width ||
		    state.globe_surface_extent.height != extent.height)
		{
			if (state.globe_pixels != NULL)
			{
				dd_free(df_alloc(), state.globe_pixels, state.globe_pixels_size);
				state.globe_pixels = NULL;
				state.globe_pixels_size = 0;
			}
			state.globe_pixels = (uint8_t*)df_alloc()->alloc(df_alloc()->ctx, needed);
			if (state.globe_pixels != NULL)
			{
				state.globe_pixels_size = needed;
				state.globe_surface_extent = extent;
			}
		}

		if (state.globe_pixels != NULL)
		{
			dd_image_slice dst;
			memset(&dst, 0, sizeof dst);
			dst.format = DD_PIXEL_BGRA8;
			dst.width = extent.width;
			dst.height = extent.height;
			dst.pixels = state.globe_pixels;
			dst.stride = (ptrdiff_t)extent.width * 4;

			const int32_t level = i32_clamp((int32_t)ceil(df_globe_tile_level(radius)), 0, DF_GLOBE_MAX_TILE_LEVEL);
			df_explore_tile_ctx tc;
			tc.max_level = level;
			tc.drawn = false;
			df_array_init(&tc.wanted, sizeof(df_map_tile_id));

			df_globe_tile_source tile_src = {&tc, tile_src_max_level, tile_src_tile, tile_src_want};
			const df_globe_projection local = df_globe_projection_make(state.view,
			                                                           (ld_point){centre.x - bounds.left,
			                                                                      centre.y - bounds.top},
			                                                           radius);

			if (df_globe_renderer_render(&state.globe, dst, &local, &tile_src, NULL))
			{
				upload_bgra_texture(&state.globe_texture, state.globe_pixels, extent);
				state.rendered.view = state.view;
				state.rendered.radius = radius;
				state.rendered.extent = extent;
				state.rendered.tile_revision = state.tile_revision;
				state.globe_invalid = false;
				state.tiles_drawn = tc.drawn;
				state.globe_rendered_ms = now_ms();
			}

			df_order_tiles_from((df_map_tile_id_slice){(df_map_tile_id*)tc.wanted.p, tc.wanted.count}, state.view);
			df_map_tile_cache_show(&state.tiles,
			                       (df_map_tile_id_view){(const df_map_tile_id*)tc.wanted.p, tc.wanted.count});
			df_array_free(&tc.wanted);
		}
	}

	if (state.globe_texture.generation != 0)
	{
		draw_list_image(p->rec, state.globe_texture, bounds, (ld_rect){0, 0, extent.width, extent.height}, 0, 1.0f,
		                DRAW_SAMPLER_POINT);
	}

	render_clusters(p, &sphere);

	const draw_color hint_clr = color_alpha(state.theme.text, 0.55f);
	const int32_t pad = round_i32(8.0 * (double)state.scale);
	if (state.model != NULL && !df_explore_model_is_empty(state.model) && state.zoom < 1.3)
	{
		const ld_rect hint = {bounds.left + pad, bounds.top + pad, bounds.right - pad,
		                      bounds.top + pad + state.line_height};
		draw_text_in_rect(p, dialog_font(p->text, p->scale), DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_EXPLORE_HINT), hint,
		                  hint_clr);
	}

	if (state.tiles_drawn)
	{
		df_draw_map_attribution(p, bounds);
	}
	draw_list_clip_pop(p->rec);
}

/* ---- Timeline, Calendar, Person layout ----------------------------------------------------------------------- */

static ld_point timeline_offset(void)
{
	return (ld_point){state.timeline_content.left, state.timeline_content.top - state.scroll_y};
}

static void clamp_scroll(void)
{
	state.scroll_y = i32_clamp(state.scroll_y, 0, state.scroll_max_y > 0 ? state.scroll_max_y : 0);
}

static void set_scroll_y(int32_t y)
{
	const int32_t prev = state.scroll_y;
	state.scroll_y = y;
	clamp_scroll();
	if (state.scroll_y != prev)
	{
		prepare_thumbnails();
		invalidate_canvas();
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
	}
}

static void scroll_to_week(uint32_t week)
{
	const df_explore_timeline_span* weeks = (const df_explore_timeline_span*)state.layout.weeks.p;
	for (size_t i = 0; i < state.layout.weeks.count; ++i)
	{
		if (weeks[i].index != week)
		{
			continue;
		}
		const int32_t top = state.scroll_y;
		const int32_t height = state.timeline_content.bottom - state.timeline_content.top;
		const int32_t header = state.layout.year_height;
		if (weeks[i].top - header < top)
		{
			set_scroll_y(weeks[i].top - header);
		}
		else if (weeks[i].bottom > top + height)
		{
			set_scroll_y(weeks[i].bottom - height);
		}
		return;
	}
}

static void prepare_thumbnails(void)
{
	if (state.model == NULL)
	{
		return;
	}
	df_explore_thumbnail* thumbs = (df_explore_thumbnail*)state.thumbnails.p;
	for (size_t i = 0; i < state.thumbnails.count; ++i)
	{
		thumbs[i].wanted = false;
	}

	const int32_t ch = state.timeline_content.bottom - state.timeline_content.top;
	const int32_t view_top = state.scroll_y - ch;
	const int32_t view_bottom = state.scroll_y + ch * 2;
	size_t wanted_count = 0;

	const df_explore_timeline_span* mspans = (const df_explore_timeline_span*)state.layout.months.p;
	const df_explore_month* months = (const df_explore_month*)state.model->months.p;
	for (size_t i = 0; i < state.layout.months.count; ++i)
	{
		if (mspans[i].bottom >= view_top && mspans[i].top <= view_bottom)
		{
			const dd_string path = months[mspans[i].index].representative.path;
			if (path.len > 0)
			{
				request_thumbnail(path);
				++wanted_count;
			}
		}
	}

	const df_explore_trip_label* tlabels = (const df_explore_trip_label*)state.trip_labels.p;
	const df_explore_trip* trips = (const df_explore_trip*)state.model->trips.p;
	for (size_t i = 0; i < state.trip_labels.count; ++i)
	{
		if (tlabels[i].bounds.bottom >= view_top && tlabels[i].bounds.top <= view_bottom)
		{
			const dd_string path = trips[tlabels[i].trip].representative.path;
			if (path.len > 0)
			{
				request_thumbnail(path);
				++wanted_count;
			}
		}
	}

	const df_explore_face* faces = (const df_explore_face*)state.model->faces.p;
	for (size_t i = 0; i < state.model->faces.count; ++i)
	{
		if (faces[i].path.len > 0)
		{
			request_thumbnail(faces[i].path);
			++wanted_count;
		}
	}

	state.visible_thumbnails = wanted_count;
	if (state.thumbnails.count > wanted_count + EXPLORE_MAX_SPARE_THUMBNAILS)
	{
		thumbs = (df_explore_thumbnail*)state.thumbnails.p;
		for (size_t i = state.thumbnails.count; i-- > 0;)
		{
			if (!thumbs[i].wanted && !dd_string_eq(thumbs[i].key.path, state.tooltip_path))
			{
				df_image_release(thumbs[i].surface);
				free_texture(&thumbs[i].texture);
				df_array_remove(&state.thumbnails, i);
			}
		}
	}
}

static void adopt_arrived_model(void)
{
	if (state.arrived == NULL || state.turning || state.choosing_weeks || !df_explore_target_is_none(state.pressed))
	{
		return;
	}
	df_explore_model_release(state.model);
	state.model = state.arrived;
	state.arrived = NULL;
	state.navigating_links = false;
	state.hover = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.pressed = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.choosing_weeks = false;
	state.calendar_invalid = true;
	clear_marks();
	if (state.person.len == 0)
	{
		frame_on_collection();
	}
	else
	{
		request_face_tiles();
	}
	state.cluster_level_asked = -1;
	update_status();
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_TOOLTIP);
}

static void layout_timeline(draw_text_cache* tc)
{
	bool has_standing = false;
	uint32_t standing_day = 0;
	int32_t standing_below = 0;
	if (state.scroll_y > 0 && state.layout.rows.count > 0)
	{
		uint32_t day = 0;
		int32_t top = 0;
		if (df_explore_timeline_day_near(&state.layout, state.scroll_y + state.layout.year_height, &day) &&
		    df_explore_timeline_top_of(&state.layout, day, &top))
		{
			has_standing = true;
			standing_day = day;
			standing_below = top - state.scroll_y;
		}
	}

	const double scale = (double)state.scale;
	const draw_font dlg_f = dialog_font(tc, state.scale);
	const draw_font ttl_f = title_font(tc, state.scale);
	state.line_height = font_line_height(tc, dlg_f, round_i32(16.0 * scale));
	state.title_height = font_line_height(tc, ttl_f, round_i32(22.0 * scale));
	state.pad = round_i32(10.0 * scale);

	uint8_t ybuf[32];
	const int32_t last_yr = state.model != NULL ? state.model->last_year : 2000;
	const int yn = snprintf((char*)ybuf, sizeof ybuf, "%d", last_yr);
	const dd_string widest_year = yn > 0 ? dd_string_make(ybuf, (size_t)yn) : df_cs("2000");
	const int32_t scroll_w = round_i32((double)state.theme.metrics.scroll_bar * scale);
	const int32_t yw = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, widest_year, 1000).width;
	state.rail_width = i32_max(scroll_w, yw + round_i32(12.0 * scale));

	state.timeline_content = state.timeline_bounds;
	state.timeline_content.right -= state.rail_width;
	const int32_t width = i32_max(1, state.timeline_content.right - state.timeline_content.left);

	const int32_t info_w = i32_max(1, width - 2 * state.pad);
	const int32_t hint_h = measure_text(tc, dlg_f, DRAW_TEXT_MULTILINE, df_tt(DF_T_EXPLORE_TIMELINE_HINT),
	                                    i32_max(1, info_w - round_i32(36.0 * scale)))
	                           .height;
	const int32_t info_h = state.title_height + hint_h + round_i32(16.0 * scale);
	const int32_t tb_h = state.timeline_bounds.bottom - state.timeline_bounds.top;
	state.show_timeline_info = info_h + 2 * state.pad < tb_h / 3;
	if (state.show_timeline_info)
	{
		state.timeline_info_bounds = (ld_rect){state.pad, state.pad, state.pad + info_w, state.pad + info_h};
	}
	else
	{
		state.timeline_info_bounds = (ld_rect){0, 0, 0, 0};
	}

	state.gutter_width = round_i32(104.0 * scale);
	state.bars_left = state.pad + state.gutter_width + state.pad;
	state.bars_width = i32_clamp((width - state.bars_left) * 2 / 5, round_i32(72.0 * scale), round_i32(200.0 * scale));
	state.lane_left = state.bars_left + state.bars_width + round_i32(16.0 * scale);
	state.thumbnail_height = round_i32(70.0 * scale);

	df_explore_timeline_metrics metrics;
	metrics.day_height = i32_max(2, round_i32(3.0 * scale));
	metrics.year_height = i32_max(state.title_height, state.line_height + round_i32(8.0 * scale)) + 2 * state.pad;
	metrics.gap_height = state.line_height + round_i32(10.0 * scale);
	metrics.top = (state.show_timeline_info ? state.timeline_info_bounds.bottom + state.pad : 0) +
	              round_i32(4.0 * scale);
	metrics.bottom = round_i32(24.0 * scale);

	if (state.model != NULL)
	{
		if (state.has_show_day && df_explore_model_has_tail(state.model) &&
		    df_explore_date(state.show_day).year <= state.model->tail_last_year && !state.tail_unfolded)
		{
			state.tail_unfolded = true;
			state.calendar_invalid = true;
		}
		df_layout_explore_timeline(state.model, &metrics, state.tail_unfolded, &state.layout);
	}
	else
	{
		df_array_clear(&state.layout.rows);
		df_array_clear(&state.layout.months);
		df_array_clear(&state.layout.weeks);
		df_array_clear(&state.layout.trips);
		state.layout.height = 0;
		state.layout.day_height = metrics.day_height;
		state.layout.year_height = metrics.year_height;
	}

	state.busiest_day = 1;
	clear_year_chips();
	df_array_clear(&state.trip_labels);
	state.tail_toggle = (ld_rect){0, 0, 0, 0};
	state.tail_text = (ld_rect){0, 0, 0, 0};

	const df_explore_timeline_row* tail = df_explore_timeline_tail_row(&state.layout);
	if (tail != NULL && state.model != NULL)
	{
		const int32_t chevron_left = state.bars_left - round_i32(4.0 * scale);
		state.tail_toggle = (ld_rect){chevron_left, tail->top,
		                              chevron_left + state.line_height + round_i32(8.0 * scale), tail->bottom};
		uint8_t tbuf[128];
		const dd_string tstr = tail_label(state.model, dd_slice_of(tbuf, sizeof tbuf));
		const int32_t words = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, tstr, width).width;
		state.tail_text = (ld_rect){state.tail_toggle.right, tail->top,
		                            i32_min(width - state.pad,
		                                    state.tail_toggle.right + words + round_i32(8.0 * scale)),
		                            tail->bottom};
	}

	if (state.model != NULL)
	{
		const df_explore_counts* days = (const df_explore_counts*)state.model->days.p;
		const uint32_t* sug_days = (const uint32_t*)state.model->suggested_days.p;
		for (size_t i = 0; i < state.model->days.count; ++i)
		{
			const uint32_t sug = i < state.model->suggested_days.count ? sug_days[i] : 0u;
			const uint32_t tot = df_explore_counts_total(&days[i]) + sug;
			if (tot > state.busiest_day)
			{
				state.busiest_day = tot;
			}
		}

		const int32_t chip_height = state.line_height + round_i32(6.0 * scale);
		const int32_t chip_pad = round_i32(8.0 * scale);
		const df_explore_year_place* yps = (const df_explore_year_place*)state.model->year_places.p;
		const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;

		for (uint32_t i = 0; i < (uint32_t)state.model->year_places.count; ++i)
		{
			const df_explore_year_place* yp = &yps[i];
			const df_explore_year* yr = NULL;
			for (size_t yi = 0; yi < state.model->years.count; ++yi)
			{
				if (yrs[yi].year == yp->year)
				{
					yr = &yrs[yi];
					break;
				}
			}
			if (yr == NULL)
			{
				continue;
			}
			df_array* chips = get_or_add_year_chips(yp->year);
			if (chips == NULL)
			{
				continue;
			}
			int32_t x = state.pad;
			if (chips->count == 0)
			{
				uint8_t yb[32];
				const int n = snprintf((char*)yb, sizeof yb, "%d", yp->year);
				const dd_string ys = n > 0 ? dd_string_make(yb, (size_t)n) : df_string_empty();
				x += measure_text(tc, ttl_f, DRAW_TEXT_SINGLE_LINE, ys, width).width;
				x += chip_pad;
				uint8_t ycb[96];
				const dd_string ycs = year_count_text(yr, dd_slice_of(ycb, sizeof ycb));
				x += measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, ycs, width).width;
				x += chip_pad * 2;
			}
			else
			{
				const df_explore_year_chip* last_chip = (const df_explore_year_chip*)df_array_last(chips);
				x = last_chip->bounds.right + chip_pad / 2;
			}

			const dd_string pname = df_text_of(dd_view_of(yp->place.name, sizeof yp->place.name));
			const int32_t tw = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, pname, width).width;
			const ld_rect chip = {x, (metrics.year_height - chip_height) / 2, x + tw + chip_pad * 2,
			                      (metrics.year_height + chip_height) / 2};
			if (chip.right <= width - state.pad)
			{
				df_explore_year_chip* c = (df_explore_year_chip*)df_array_push(chips);
				if (c != NULL)
				{
					c->year_place = i;
					c->bounds = chip;
				}
			}
		}

		const int32_t label_h = state.line_height * 2 + round_i32(4.0 * scale);
		int32_t next_free = INT32_MIN;
		uint32_t last_trip = UINT32_MAX;
		const df_explore_timeline_span* tspans = (const df_explore_timeline_span*)state.layout.trips.p;
		for (size_t i = 0; i < state.layout.trips.count; ++i)
		{
			if (tspans[i].index == last_trip)
			{
				continue;
			}
			last_trip = tspans[i].index;
			const int32_t middle = (tspans[i].top + tspans[i].bottom) / 2;
			const int32_t top = i32_max(middle - label_h / 2, next_free);
			const ld_rect b = {state.lane_left + round_i32(12.0 * scale), top, width - state.pad, top + label_h};
			df_explore_trip_label* tl = (df_explore_trip_label*)df_array_push(&state.trip_labels);
			if (tl != NULL)
			{
				tl->trip = tspans[i].index;
				tl->bounds = b;
				tl->piece_y = middle;
			}
			next_free = b.bottom + round_i32(4.0 * scale);
		}
	}

	const df_explore_trip_label* last_tl = (const df_explore_trip_label*)df_array_last(&state.trip_labels);
	const int32_t content_h = i32_max(state.layout.height, last_tl != NULL ? last_tl->bounds.bottom : 0);
	const int32_t view_h = state.timeline_content.bottom - state.timeline_content.top;
	state.scroll_max_y = i32_max(0, content_h - view_h);
	state.scroll_bounds = (ld_rect){state.timeline_content.right, state.timeline_content.top,
	                                state.timeline_bounds.right, state.timeline_bounds.bottom};
	state.scroll_track_bounds = state.scroll_bounds;
	clamp_scroll();

	if (has_standing)
	{
		int32_t top = 0;
		if (df_explore_timeline_top_of_or_older(&state.layout, standing_day, &top))
		{
			state.scroll_y = top - standing_below;
			clamp_scroll();
		}
	}
	if (state.has_stand_at && state.model != NULL)
	{
		state.has_stand_at = false;
		int32_t top = 0;
		if (df_explore_timeline_top_of_or_older(&state.layout, state.stand_day, &top))
		{
			state.scroll_y = top - state.stand_below_top;
			clamp_scroll();
		}
	}
	if (state.has_show_day && state.model != NULL)
	{
		const uint32_t day = state.show_day;
		const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
		const df_explore_week* weeks = (const df_explore_week*)state.model->weeks.p;
		for (uint32_t i = 0; i < (uint32_t)state.layout.weeks.count; ++i)
		{
			const df_explore_week* wk = &weeks[wspans[i].index];
			if (day >= wk->first_day && day <= wk->last_day)
			{
				state.has_show_day = false;
				state.keyboard_week = i;
				state.keyboard_used = true;
				state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
				state.scroll_y = (wspans[i].top + wspans[i].bottom - view_h) / 2;
				clamp_scroll();
				break;
			}
		}
		if (state.building == NULL && !state.model_due)
		{
			state.has_show_day = false;
		}
	}

	prepare_thumbnails();
}

static int32_t calendar_column_left(int32_t column)
{
	const ld_rect grid = state.calendar.grid;
	return grid.left + mul_div_i32(column, grid.right - grid.left, DF_EXPLORE_CALENDAR_COLUMNS);
}

static int32_t calendar_row_top(int32_t year)
{
	const ld_rect grid = state.calendar.grid;
	const int32_t rows = i32_max(1, state.calendar.last_year - state.calendar.first_year + 1);
	return grid.top + mul_div_i32(state.calendar.last_year - year, grid.bottom - grid.top, rows);
}

ld_rect df_explore_calendar_day_bounds(uint32_t day)
{
	if (state.model == NULL || rect_is_empty(state.calendar.grid))
	{
		return (ld_rect){0, 0, 0, 0};
	}
	const txt_day taken = df_explore_date(day);
	if (taken.year < state.calendar.first_year || taken.year > state.calendar.last_year)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	const int32_t col = df_explore_column_of(taken.month, taken.day);
	const int32_t left = calendar_column_left(col);
	const int32_t right = i32_max(left + 1, calendar_column_left(col + 1));
	return (ld_rect){left, calendar_row_top(taken.year), right, calendar_row_top(taken.year - 1)};
}

ld_rect df_explore_calendar_column_bounds(int32_t column)
{
	if (rect_is_empty(state.calendar.grid) || column < 0 || column >= DF_EXPLORE_CALENDAR_COLUMNS)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	const int32_t left = calendar_column_left(column);
	const int32_t right = i32_max(left + 1, calendar_column_left(column + 1));
	return (ld_rect){left, state.calendar.months.top, right, state.calendar.marks.bottom};
}

static void layout_calendar(draw_text_cache* tc)
{
	if (!state.calendar_invalid && state.calendar_extent.width == state.extent.width &&
	    state.calendar_extent.height == state.extent.height && state.calendar_scale == state.scale &&
	    state.calendar_line_height == state.line_height)
	{
		return;
	}
	state.calendar_extent = state.extent;
	state.calendar_scale = state.scale;
	state.calendar_line_height = state.line_height;
	++state.calendar_layouts;
	state.calendar_invalid = false;
	state.calendar_pixels_dirty = true;
	memset(&state.calendar, 0, sizeof state.calendar);
	df_array_clear(&state.mark_labels);

	const double scale = (double)state.scale;
	const ld_rect area = rect_inflate(state.globe_bounds, -state.pad, -state.pad);
	if (state.model == NULL || df_explore_model_is_empty(state.model) || rect_is_empty(area))
	{
		df_array_clear(&state.columns);
		return;
	}

	state.calendar.last_year = state.model->last_year;
	state.calendar.first_year = state.tail_unfolded ? state.model->first_year
	                                                : df_explore_model_busy_first_year(state.model);
	const dd_status status = df_explore_columns(state.model, state.calendar.first_year, &state.columns);
	if (status != DD_OK)
	{
		df_log(df_cs("Explore calendar"), dd_status_name(status));
		state.calendar_invalid = true;
		return;
	}

	state.calendar_busiest = 1;
	for (uint32_t day = df_explore_day(state.calendar.first_year, 1, 1); day <= state.model->today; ++day)
	{
		const df_explore_counts dc = df_explore_model_day_counts(state.model, day);
		const uint32_t t = df_explore_counts_total(&dc);
		if (t > state.calendar_busiest)
		{
			state.calendar_busiest = t;
		}
	}

	const draw_font dlg_f = dialog_font(tc, state.scale);
	uint8_t yb[32];
	const int yn = snprintf((char*)yb, sizeof yb, "%d", state.calendar.last_year);
	const dd_string ys = yn > 0 ? dd_string_make(yb, (size_t)yn) : df_cs("2000");
	state.calendar.label_width = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, ys, area.right - area.left).width +
	                             state.pad;
	const int32_t left = area.left + state.calendar.label_width;
	if (left >= area.right)
	{
		return;
	}

	const int32_t tick = round_i32(6.0 * scale);
	const int32_t marks_height = tick + round_i32(4.0 * scale) + 2 * state.line_height;
	const int32_t fold_height = df_explore_model_has_tail(state.model) && !state.tail_unfolded
	                                ? state.line_height + round_i32(10.0 * scale)
	                                : 0;
	const int32_t years = state.calendar.last_year - state.calendar.first_year + 1;

	state.calendar.months = (ld_rect){left, area.top, area.right, area.top + state.line_height};
	const int32_t grid_top = state.calendar.months.bottom + round_i32(4.0 * scale);
	const int32_t room = area.bottom - grid_top - marks_height - fold_height - round_i32(6.0 * scale);
	const int32_t grid_h = i32_max(1, i32_min(years * round_i32(22.0 * scale), room));
	state.calendar.grid = (ld_rect){left, grid_top, area.right, grid_top + grid_h};
	state.calendar.marks = (ld_rect){left, state.calendar.grid.bottom, area.right,
	                                 state.calendar.grid.bottom + marks_height};

	if (fold_height > 0)
	{
		const int32_t top = state.calendar.marks.bottom + round_i32(6.0 * scale);
		state.calendar.fold = (ld_rect){area.left, top, area.right, top + fold_height};
		state.calendar.fold_toggle = (ld_rect){area.left, top, area.left + state.line_height + round_i32(8.0 * scale),
		                                       top + fold_height};
	}

	int32_t marked[DF_EXPLORE_CALENDAR_COLUMNS];
	size_t marked_count = 0;
	const df_explore_column* cols = (const df_explore_column*)state.columns.p;
	for (int32_t col = 0; col < DF_EXPLORE_CALENDAR_COLUMNS && (size_t)col < state.columns.count; ++col)
	{
		if (df_explore_column_comes_back(&cols[col]))
		{
			marked[marked_count++] = col;
		}
	}

	for (size_t i = 1; i < marked_count; ++i)
	{
		const int32_t key = marked[i];
		size_t j = i;
		while (j > 0 && (uint64_t)cols[marked[j - 1]].years * (uint64_t)cols[key].possible <
		                    (uint64_t)cols[key].years * (uint64_t)cols[marked[j - 1]].possible)
		{
			marked[j] = marked[j - 1];
			--j;
		}
		marked[j] = key;
	}

	ld_rect line_rects[2][64];
	size_t line_counts[2] = {0, 0};
	const int32_t apart = round_i32(8.0 * scale);

	for (size_t i = 0; i < marked_count; ++i)
	{
		const int32_t col = marked[i];
		const dd_string occ = occasion_of(col);
		uint8_t dbuf[64];
		uint8_t yof[64];
		const dd_string head = occ.len > 0 ? occ : format_date_col(col, dd_slice_of(dbuf, sizeof dbuf));
		const dd_string ystr = format_years_of(&cols[col], dd_slice_of(yof, sizeof yof));

		char label_buf[128];
		const int ln = snprintf(label_buf, sizeof label_buf, "%.*s \xC2\xB7 %.*s", (int)head.len, (const char*)head.p,
		                        (int)ystr.len, (const char*)ystr.p);
		if (ln <= 0)
		{
			continue;
		}
		const dd_string lstr = df_text_of(dd_view_of(label_buf, sizeof label_buf));
		const int32_t w = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, lstr, area.right - area.left).width;
		const int32_t centre = (calendar_column_left(col) + calendar_column_left(col + 1)) / 2;
		const int32_t x = i32_clamp(centre - w / 2, area.left, i32_max(area.left, area.right - w));

		for (size_t line = 0; line < 2; ++line)
		{
			const int32_t top = state.calendar.marks.top + tick + round_i32(4.0 * scale) +
			                    (int32_t)line * state.line_height;
			const ld_rect b = {x, top, x + w, top + state.line_height};
			bool overlaps = false;
			for (size_t k = 0; k < line_counts[line]; ++k)
			{
				if (rect_intersects(rect_inflate(line_rects[line][k], apart, 0), b))
				{
					overlaps = true;
					break;
				}
			}
			if (overlaps)
			{
				continue;
			}
			if (line_counts[line] < 64)
			{
				line_rects[line][line_counts[line]++] = b;
			}
			df_explore_mark_label* ml = (df_explore_mark_label*)df_array_push(&state.mark_labels);
			if (ml != NULL)
			{
				ml->column = col;
				ml->bounds = b;
				(void)df_text_copy(dd_slice_of(ml->text, sizeof ml->text), lstr);
			}
			break;
		}
	}
}

static bool may_say_nothing_names(void)
{
	if (state.view_state == NULL || state.view_state->item_index == NULL)
	{
		return true;
	}
	if (!df_index_state_is_fully_loaded(state.view_state->item_index))
	{
		return false;
	}
	const df_face_search* fs = state.view_state->item_index->faces;
	if (fs != NULL && df_face_search_is_enabled(fs))
	{
		const df_overview* ov = df_faces_active_overview();
		if (ov == NULL)
		{
			return false;
		}
		df_overview_release(ov);
	}
	return true;
}

static dd_string empty_message(dd_slice_u8 out)
{
	if (state.model == NULL)
	{
		return df_text_copy(out, df_tt(DF_T_EXPLORE_READING));
	}
	if (state.person.len == 0)
	{
		return df_text_copy(out, df_tt(DF_T_EXPLORE_EMPTY));
	}
	if (state.view_state != NULL && state.view_state->item_index != NULL &&
	    !df_index_state_is_fully_loaded(state.view_state->item_index))
	{
		return df_text_copy(out, df_tt(DF_T_EXPLORE_READING));
	}
	if (!may_say_nothing_names())
	{
		return df_text_copy(out, df_tt(DF_T_FACES_FINDING));
	}
	return df_format1(df_tt(DF_T_EXPLORE_PERSON_UNNAMED_FMT), state.person, out);
}

static void layout_person(draw_text_cache* tc)
{
	df_array_clear(&state.person_pane.faces);
	df_array_clear(&state.person_pane.companions);
	state.person_pane.name = (ld_rect){0, 0, 0, 0};
	state.person_pane.facts = (ld_rect){0, 0, 0, 0};
	state.person_pane.facts_text[0] = 0;
	state.person_pane.explains = false;
	state.person_pane.review = (ld_rect){0, 0, 0, 0};
	state.person_pane.review_text[0] = 0;
	state.person_pane.year_label_height = 0;
	state.person_pane.companions_heading = (ld_rect){0, 0, 0, 0};

	const double scale = (double)state.scale;
	const ld_rect area = rect_inflate(state.globe_bounds, -state.pad * 2, -state.pad * 2);
	if (rect_is_empty(area))
	{
		return;
	}
	const int32_t area_w = area.right - area.left;
	const int32_t spacing = round_i32(4.0 * scale);
	int32_t y = area.top;
	state.person_pane.name = (ld_rect){area.left, y, area.right, y + state.title_height};
	y += state.title_height + spacing;

	if (state.model == NULL || df_explore_model_is_empty(state.model))
	{
		return;
	}

	const draw_font dlg_f = dialog_font(tc, state.scale);
	const uint32_t theirs = df_explore_counts_total(&state.model->total);
	if (theirs > 0)
	{
		uint8_t fbuf[128];
		dd_string fstr = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)theirs, 0,
		                                  dd_slice_of(fbuf, sizeof fbuf));
		(void)df_text_copy(dd_slice_of(state.person_pane.facts_text, sizeof state.person_pane.facts_text), fstr);

		int32_t newest = 0;
		int32_t oldest = 0;
		const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
		for (size_t i = 0; i < state.model->years.count; ++i)
		{
			if (df_explore_counts_is_empty(&yrs[i].counts))
			{
				continue;
			}
			if (newest == 0)
			{
				newest = yrs[i].year;
			}
			oldest = yrs[i].year;
		}
		if (newest != 0)
		{
			uint8_t ybuf[64];
			const dd_string ystr = format_years(newest, oldest, dd_slice_of(ybuf, sizeof ybuf));
			(void)df_text_append(dd_slice_of(state.person_pane.facts_text, sizeof state.person_pane.facts_text),
			                     df_cs(" \xC2\xB7 "));
			(void)df_text_append(dd_slice_of(state.person_pane.facts_text, sizeof state.person_pane.facts_text), ystr);
		}
		if (state.model->trips.count > 0)
		{
			uint8_t tbuf[64];
			const dd_string tstr = df_format_plural(DF_P_EXPLORE_TRIPS_FMT, (int64_t)state.model->trips.count, 0,
			                                        dd_slice_of(tbuf, sizeof tbuf));
			(void)df_text_append(dd_slice_of(state.person_pane.facts_text, sizeof state.person_pane.facts_text),
			                     df_cs(" \xC2\xB7 "));
			(void)df_text_append(dd_slice_of(state.person_pane.facts_text, sizeof state.person_pane.facts_text), tstr);
		}
		state.person_pane.facts = (ld_rect){area.left, y, area.right, y + state.line_height};
	}
	else if (may_say_nothing_names())
	{
		state.person_pane.explains = true;
		const dd_string msg = df_format1(df_tt(DF_T_EXPLORE_PERSON_UNNAMED_FMT), state.person,
		                                 dd_slice_of(state.person_pane.facts_text,
		                                             sizeof state.person_pane.facts_text));
		const int32_t h = measure_text(tc, dlg_f, DRAW_TEXT_MULTILINE, msg, area_w).height;
		state.person_pane.facts = (ld_rect){area.left, y, area.right, y + h};
	}
	else
	{
		state.person_pane.facts = (ld_rect){area.left, y, area.right, y};
	}

	y = state.person_pane.facts.bottom + spacing;

	if (state.model->suggested_faces > 0)
	{
		const dd_string rev = df_format_plural(DF_P_EXPLORE_REVIEW_SUGGESTED_FMT, (int64_t)state.model->suggested_faces,
		                                       0,
		                                       dd_slice_of(state.person_pane.review_text,
		                                                   sizeof state.person_pane.review_text));
		const int32_t w = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, rev, area_w).width;
		state.person_pane.review = (ld_rect){area.left, y, i32_min(area.right, area.left + w), y + state.line_height};
		y = state.person_pane.review.bottom + spacing;
	}

	y += state.pad;

	const int32_t line = state.line_height + spacing;
	const size_t companions = state.model->companions.count;
	const int32_t companions_height = companions > 0 ? (int32_t)(companions + 1) * line + state.pad : 0;

	if (state.model->faces.count > 0)
	{
		const size_t nfaces = state.model->faces.count;
		const int32_t gap = round_i32(8.0 * scale);
		const int32_t label = state.line_height;
		const int32_t least = round_i32(40.0 * scale);
		const int32_t room = i32_max(0, area.bottom - companions_height - y);
		int32_t side = round_i32(96.0 * scale);
		int32_t columns = 1;

		for (;;)
		{
			columns = i32_max(1, (area_w + gap) / (side + gap));
			const int32_t rows = (int32_t)((nfaces + (size_t)columns - 1u) / (size_t)columns);
			if (rows * (side + label + gap) <= room || side <= least)
			{
				break;
			}
			side = i32_max(least, side - round_i32(8.0 * scale));
		}

		state.person_pane.year_label_height = label;
		int32_t bottom = y;
		const int32_t limit = i32_max(area.bottom - companions_height, y + side + label);
		const df_explore_face* faces = (const df_explore_face*)state.model->faces.p;

		for (size_t i = 0; i < nfaces; ++i)
		{
			const int32_t col = (int32_t)(i % (size_t)columns);
			const int32_t row = (int32_t)(i / (size_t)columns);
			const int32_t left = area.left + col * (side + gap);
			const int32_t top = y + row * (side + label + gap);
			if (top + side + label > limit)
			{
				break;
			}
			df_explore_person_face_rect* fr = (df_explore_person_face_rect*)df_array_push(&state.person_pane.faces);
			if (fr != NULL)
			{
				fr->year = faces[i].year;
				fr->bounds = (ld_rect){left, top, left + side, top + side};
			}
			bottom = top + side + label + gap;
		}
		y = bottom;
	}

	if (companions > 0 && y + 2 * line <= area.bottom)
	{
		y += spacing;
		state.person_pane.companions_heading = (ld_rect){area.left, y, area.right, y + state.line_height};
		y += line;

		const df_explore_companion* comps = (const df_explore_companion*)state.model->companions.p;
		for (size_t i = 0; i < companions; ++i)
		{
			if (y + state.line_height > area.bottom)
			{
				break;
			}
			uint8_t cbuf[32];
			const dd_string cnt = format_grouped_u32(comps[i].items, dd_slice_of(cbuf, sizeof cbuf));
			char tbuf[DF_LINE_CAP];
			const int tn = snprintf(tbuf, sizeof tbuf, "%.*s \xC2\xB7 %.*s", (int)comps[i].name.len,
			                        (const char*)comps[i].name.p, (int)cnt.len, (const char*)cnt.p);
			const dd_string txt = tn > 0 ? df_text_of(dd_view_of(tbuf, sizeof tbuf)) : df_string_empty();
			const int32_t w = measure_text(tc, dlg_f, DRAW_TEXT_SINGLE_LINE, txt, area_w).width;
			ld_rect* cr = (ld_rect*)df_array_push(&state.person_pane.companions);
			if (cr != NULL)
			{
				*cr = (ld_rect){area.left, y, i32_min(area.right, area.left + w), y + state.line_height};
			}
			y += line;
		}
	}
}

static void layout_all(draw_text_cache* tc, dd_arena* scratch)
{
	(void)scratch;
	ensure_initialized();
	ensure_theme();
	adopt_arrived_model();

	if (state.extent.width <= 0 || state.extent.height <= 0)
	{
		return;
	}
	const double scale = (double)(state.scale > 0.0f ? state.scale : 1.0f);
	const int32_t min_timeline = round_i32(320.0 * scale);
	const int32_t timeline_width = i32_min(state.extent.width, i32_clamp(state.extent.width * 2 / 5, min_timeline,
	                                                                     round_i32(560.0 * scale)));

	state.timeline_bounds = (ld_rect){state.extent.width - timeline_width, 0, state.extent.width, state.extent.height};
	state.globe_bounds = (ld_rect){0, 0, state.timeline_bounds.left, state.extent.height};

	layout_timeline(tc);

	if (state.person.len == 0)
	{
		df_array_clear(&state.person_pane.faces);
		df_array_clear(&state.person_pane.companions);
		if (state.lens == DF_EXPLORE_LENS_CALENDAR)
		{
			layout_calendar(tc);
		}
		else
		{
			request_clusters();
		}
	}
	else
	{
		memset(&state.calendar, 0, sizeof state.calendar);
		df_array_clear(&state.columns);
		df_array_clear(&state.mark_labels);
		layout_person(tc);
	}
}

/* ---- Rendering helpers --------------------------------------------------------------------------------------- */

static bool ensure_thumbnail_texture(df_explore_thumbnail* t)
{
	if (t == NULL || t->surface == NULL)
	{
		return false;
	}
	if (t->uploaded != t->surface || t->texture.generation == 0)
	{
		upload_image_texture(&t->texture, t->surface);
		t->uploaded = t->surface;
	}
	return t->texture.generation != 0;
}

static void render_thumbnail(const ui_paint_event* p, dd_string path, ld_rect bounds, int32_t radius)
{
	ensure_theme();
	const draw_color placeholder = color_alpha(state.theme.text, 0.08f);
	df_explore_thumbnail* t = find_thumbnail(path);
	if (!ensure_thumbnail_texture(t))
	{
		draw_list_fill_rounded_rect(p->rec, bounds, radius, placeholder);
		return;
	}

	const int32_t bw = bounds.right - bounds.left;
	const int32_t bh = bounds.bottom - bounds.top;
	const int32_t dw = t->surface->pixels.width;
	const int32_t dh = t->surface->pixels.height;
	const int32_t want_cx = bw;
	const int32_t want_cy = bh;

	ld_rect src = {0, 0, dw, dh};
	if ((int64_t)dw * (int64_t)want_cy > (int64_t)dh * (int64_t)want_cx)
	{
		const int32_t cx = mul_div_i32(dh, want_cx, i32_max(1, want_cy));
		src = (ld_rect){(dw - cx) / 2, 0, (dw + cx) / 2, dh};
	}
	else
	{
		const int32_t cy = mul_div_i32(dw, want_cy, i32_max(1, want_cx));
		src = (ld_rect){0, (dh - cy) / 2, dw, (dh + cy) / 2};
	}

	draw_list_image(p->rec, t->texture, bounds, src, radius, 1.0f, DRAW_SAMPLER_BILINEAR);
}

static void render_tail(const ui_paint_event* p, ld_rect row, ld_rect toggle, bool hovered, bool toggle_hovered)
{
	if (state.model == NULL || !df_explore_model_has_tail(state.model))
	{
		return;
	}
	ensure_theme();
	const draw_color text = draw_color_from_color32(state.theme.text);
	const draw_color faint = color_alpha(state.theme.text, 0.62f);
	const int32_t inset = round_i32(2.0 * (double)state.scale);
	const int32_t rad = round_i32(4.0 * (double)state.scale);
	const draw_color lit = color_alpha(state.theme.accent, toggle_hovered ? 0.30f : 0.18f);

	draw_list_fill_rounded_rect(p->rec, rect_inflate(row, 0, -inset), rad, (draw_color){0.0f, 0.0f, 0.0f, 0.12f});
	if (hovered)
	{
		draw_list_fill_rounded_rect(p->rec, rect_inflate(row, 0, -inset), rad, lit);
	}
	if (toggle_hovered)
	{
		draw_list_fill_rounded_rect(p->rec, rect_inflate(toggle, 0, -inset), rad, lit);
	}

	draw_icon_in_rect(p, state.tail_unfolded ? DF_ICON_SMALL_DOWN : DF_ICON_SMALL_RIGHT, toggle,
	                  toggle_hovered ? text : faint);

	uint8_t tbuf[128];
	uint8_t fbuf[128];
	const ld_rect words = {toggle.right, row.top, i32_max(toggle.right, row.right - state.pad / 2), row.bottom};
	const draw_font dlg_f = dialog_font(p->text, p->scale);
	const dd_string tstr = tail_label(state.model, dd_slice_of(tbuf, sizeof tbuf));
	const dd_string fit = fit_text_ellipsis(p->text, dlg_f, tstr, words.right - words.left,
	                                        dd_slice_of(fbuf, sizeof fbuf));
	draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, fit, words, text);
}

static void render_year_header(const ui_paint_event* p, const df_explore_timeline_row* row, int32_t top)
{
	ensure_theme();
	const int32_t height = row->bottom - row->top;
	const ld_rect band = {state.timeline_content.left, top, state.timeline_content.right, top + height};
	const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
	const df_explore_year* year = NULL;
	for (size_t i = 0; i < state.model->years.count; ++i)
	{
		if (yrs[i].year == row->year)
		{
			year = &yrs[i];
			break;
		}
	}
	if (year == NULL)
	{
		return;
	}
	const bool hovered_year = state.hover.kind == DF_EXPLORE_TARGET_YEAR && yrs[state.hover.index].year == row->year;

	draw_list_fill_rect(p->rec, band, draw_color_from_color32(state.theme.panel));
	draw_list_fill_rounded_rect(p->rec, band, round_i32(4.0 * (double)state.scale),
	                            (draw_color){0.0f, 0.0f, 0.0f, 0.222f});
	if (hovered_year)
	{
		draw_list_fill_rect(p->rec, band, color_alpha(state.theme.accent, 0.18f));
	}

	const draw_color text = draw_color_from_color32(state.theme.text);
	const draw_color faint = color_alpha(state.theme.text, 0.6f);
	const draw_font ttl_f = title_font(p->text, p->scale);
	const draw_font dlg_f = dialog_font(p->text, p->scale);

	uint8_t yb[32];
	const int yn = snprintf((char*)yb, sizeof yb, "%d", row->year);
	const dd_string ystr = yn > 0 ? dd_string_make(yb, (size_t)yn) : df_string_empty();
	const int32_t yw = measure_text(p->text, ttl_f, DRAW_TEXT_SINGLE_LINE, ystr, band.right - band.left).width;
	const ld_rect ybounds = {band.left + state.pad, band.top, band.left + state.pad + yw, band.bottom};
	draw_text_in_rect(p, ttl_f, DRAW_TEXT_SINGLE_LINE, ystr, ybounds, text);

	const int32_t chip_pad = round_i32(8.0 * (double)state.scale);
	uint8_t cbuf[96];
	const dd_string cstr = year_count_text(year, dd_slice_of(cbuf, sizeof cbuf));
	draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, cstr,
	                  (ld_rect){ybounds.right + chip_pad, band.top, band.right, band.bottom}, faint);

	const df_array* chips = find_year_chips(row->year);
	if (chips != NULL)
	{
		const df_explore_year_chip* cp = (const df_explore_year_chip*)chips->p;
		const df_explore_year_place* yps = (const df_explore_year_place*)state.model->year_places.p;
		for (size_t i = 0; i < chips->count; ++i)
		{
			const df_explore_year_place* yp = &yps[cp[i].year_place];
			const ld_rect b = rect_offset(cp[i].bounds, band.left, band.top);
			const bool hov = state.hover.kind == DF_EXPLORE_TARGET_YEAR_PLACE && state.hover.index == cp[i].year_place;
			const draw_color clr = place_color(&yp->place);
			draw_list_fill_rounded_rect(p->rec, b, (b.bottom - b.top) / 2,
			                            draw_color_with_alpha(clr, hov ? 0.65f : 0.32f));
			draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE_CENTRE,
			                  df_text_of(dd_view_of(yp->place.name, sizeof yp->place.name)), b, text);
		}
	}
}

static bool binary_search_u32(const df_array* arr, uint32_t val)
{
	const uint32_t* p = (const uint32_t*)arr->p;
	size_t lo = 0;
	size_t hi = arr->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (p[mid] < val)
		{
			lo = mid + 1;
		}
		else if (p[mid] > val)
		{
			hi = mid;
		}
		else
		{
			return true;
		}
	}
	return false;
}

static void render_days(const ui_paint_event* p, const df_explore_timeline_row* row, ld_point offset)
{
	const int32_t day_height = state.layout.day_height;
	const int32_t bar_height = day_height >= 4 ? day_height - 1 : day_height;
	const int32_t view_top = state.scroll_y;
	const int32_t view_bottom = view_top + (state.timeline_content.bottom - state.timeline_content.top);
	const bool marking = state.marked_days.count > 0;
	const float dim = marking ? 0.3f : 1.0f;
	const double scale = log1p((double)state.busiest_day);

	const draw_color photo = color_alpha(df_file_group_photo.color, dim);
	const draw_color video = color_alpha(df_file_group_video.color, dim);
	const draw_color other = color_alpha(df_file_group_other.color, dim);
	const draw_color photo_marked = draw_color_from_color32(df_file_group_photo.color);
	const draw_color video_marked = draw_color_from_color32(df_file_group_video.color);
	const draw_color other_marked = draw_color_from_color32(df_file_group_other.color);
	const draw_color suggested_faint = color_alpha(df_file_group_photo.color, 0.3f * dim);
	const draw_color suggested_marked = color_alpha(df_file_group_photo.color, 0.3f);

	const int32_t first_visible = i32_max(row->top, view_top);
	const int32_t last_visible = i32_min(row->bottom, view_bottom);
	if (first_visible >= last_visible)
	{
		return;
	}

	const uint32_t newest = row->last_day - (uint32_t)((first_visible - row->top) / day_height);
	const uint32_t oldest_back = (uint32_t)((last_visible - row->top - 1) / day_height);
	const uint32_t span_days = row->last_day - row->first_day;
	const uint32_t oldest = row->last_day - (oldest_back < span_days ? oldest_back : span_days);

	for (uint32_t day = newest + 1u; day-- > oldest;)
	{
		const df_explore_counts counts = df_explore_model_day_counts(state.model, day);
		const uint32_t total = df_explore_counts_total(&counts);
		const uint32_t suggested = df_explore_model_day_suggested(state.model, day);
		if (total == 0 && suggested == 0)
		{
			continue;
		}
		const int32_t y = row->top + (int32_t)(row->last_day - day) * day_height + offset.y;
		const int32_t x = offset.x + state.bars_left;
		const bool marked = marking && binary_search_u32(&state.marked_days, day);
		int32_t width = 0;

		if (total > 0)
		{
			width = i32_max(2, round_i32((double)state.bars_width * log1p((double)total) / scale));
			const int32_t photos = mul_div_i32(width, (int32_t)counts.photos, (int32_t)total);
			const int32_t videos = mul_div_i32(width, (int32_t)counts.videos, (int32_t)total);
			draw_list_fill_rect(p->rec, (ld_rect){x, y, x + photos, y + bar_height}, marked ? photo_marked : photo);
			draw_list_fill_rect(p->rec, (ld_rect){x + photos, y, x + photos + videos, y + bar_height},
			                    marked ? video_marked : video);
			draw_list_fill_rect(p->rec, (ld_rect){x + photos + videos, y, x + width, y + bar_height},
			                    marked ? other_marked : other);
		}
		if (suggested > 0)
		{
			const int32_t reach = i32_max(width + 2, round_i32((double)state.bars_width *
			                                                   log1p((double)(total + suggested)) / scale));
			draw_list_fill_rect(p->rec, (ld_rect){x + width, y, x + reach, y + bar_height},
			                    marked ? suggested_marked : suggested_faint);
		}
		if (marked)
		{
			const int32_t tick = round_i32(4.0 * (double)state.scale);
			const int32_t gap = round_i32(3.0 * (double)state.scale);
			draw_list_fill_rect(p->rec, (ld_rect){x - tick - gap, y, x - gap, y + bar_height}, EXPLORE_MARK_COLOR);
		}
	}
}

static void render_trips(const ui_paint_event* p, ld_point offset, ld_rect clip)
{
	ensure_theme();
	const draw_color text = draw_color_from_color32(state.theme.text);
	const draw_color faint = color_alpha(state.theme.text, 0.62f);
	const int32_t pill_width = round_i32(5.0 * (double)state.scale);
	const int32_t min_height = round_i32(5.0 * (double)state.scale);
	const bool on_trip = state.hover.kind == DF_EXPLORE_TARGET_TRIP;
	const int64_t hovered_trip = on_trip ? (int64_t)state.hover.index : -1;
	const draw_font dlg_f = dialog_font(p->text, p->scale);

	const df_explore_timeline_span* tspans = (const df_explore_timeline_span*)state.layout.trips.p;
	const df_explore_trip* trips = (const df_explore_trip*)state.model->trips.p;

	for (size_t i = 0; i < state.layout.trips.count; ++i)
	{
		const df_explore_trip* trip = &trips[tspans[i].index];
		const draw_color color = place_color(&trip->place);
		const bool hovered = (int64_t)tspans[i].index == hovered_trip;
		const int32_t top = tspans[i].top + offset.y;
		const int32_t bottom = i32_max(tspans[i].bottom, tspans[i].top + min_height) + offset.y;
		if (bottom < clip.top || top > clip.bottom)
		{
			continue;
		}
		const ld_rect pill = {offset.x + state.lane_left, top, offset.x + state.lane_left + pill_width, bottom};
		draw_list_fill_rounded_rect(p->rec, rect_inflate(pill, hovered ? round_i32(2.0 * (double)state.scale) : 0, 0),
		                            pill_width / 2, draw_color_with_alpha(color, hovered ? 1.0f : 0.85f));
	}

	const df_explore_trip_label* labels = (const df_explore_trip_label*)state.trip_labels.p;
	for (size_t i = 0; i < state.trip_labels.count; ++i)
	{
		const ld_rect bounds = rect_offset(labels[i].bounds, offset.x, offset.y);
		if (bounds.bottom < clip.top || bounds.top > clip.bottom)
		{
			continue;
		}
		const df_explore_trip* trip = &trips[labels[i].trip];
		const draw_color color = place_color(&trip->place);
		const bool hovered = (int64_t)labels[i].trip == hovered_trip;

		const int32_t piece_y = labels[i].piece_y + offset.y;
		const int32_t label_y = bounds.top + state.line_height / 2 + round_i32(2.0 * (double)state.scale);
		if (abs(piece_y - label_y) > state.line_height / 2)
		{
			draw_list_line(p->rec, (ld_pointf){(float)(offset.x + state.lane_left + pill_width), (float)piece_y},
			               (ld_pointf){(float)(bounds.left - 2), (float)label_y},
			               state.scale > 1.0f ? state.scale : 1.0f, draw_color_with_alpha(color, 0.6f));
		}

		if (hovered)
		{
			draw_list_fill_rounded_rect(p->rec,
			                            rect_inflate(bounds, round_i32(3.0 * (double)state.scale),
			                                         round_i32(2.0 * (double)state.scale)),
			                            round_i32(4.0 * (double)state.scale), draw_color_with_alpha(color, 0.22f));
		}

		int32_t text_left = bounds.left;
		const int32_t picture = bounds.bottom - bounds.top;
		if (bounds.right - bounds.left > picture * 3 && trip->representative.path.len > 0)
		{
			render_thumbnail(p, trip->representative.path,
			                 (ld_rect){bounds.left, bounds.top, bounds.left + picture, bounds.bottom},
			                 round_i32(4.0 * (double)state.scale));
			text_left += picture + round_i32(6.0 * (double)state.scale);
		}

		const ld_rect name_bounds = {text_left, bounds.top, i32_max(text_left, bounds.right),
		                             bounds.top + state.line_height + 2};
		uint8_t cbuf[32];
		const dd_string cnt_num = format_grouped_u32(trip->count, dd_slice_of(cbuf, sizeof cbuf));
		char count_buf[48];
		const int cn = snprintf(count_buf, sizeof count_buf, " \xC2\xB7 %.*s", (int)cnt_num.len,
		                        (const char*)cnt_num.p);
		const dd_string count_str = cn > 0 ? df_text_of(dd_view_of(count_buf, sizeof count_buf)) : df_string_empty();
		const int32_t count_w = measure_text(p->text, dlg_f, DRAW_TEXT_SINGLE_LINE, count_str, INT32_MAX).width;
		const int32_t room = name_bounds.right - name_bounds.left;
		const dd_string pname = df_text_of(dd_view_of(trip->place.name, sizeof trip->place.name));
		const int32_t pname_w = measure_text(p->text, dlg_f, DRAW_TEXT_SINGLE_LINE, pname, INT32_MAX).width;
		const bool keep_count = pname_w + count_w <= room || room - count_w >= 3 * state.line_height;

		uint8_t nbuf[DF_NAME_CAP];
		const dd_string fit_name = fit_text_ellipsis(p->text, dlg_f, pname, keep_count ? room - count_w : room,
		                                             dd_slice_of(nbuf, sizeof nbuf));
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, fit_name, name_bounds, text);

		if (keep_count)
		{
			const int32_t count_left = name_bounds.left +
			                           measure_text(p->text, dlg_f, DRAW_TEXT_SINGLE_LINE, fit_name, INT32_MAX).width;
			draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, count_str,
			                  (ld_rect){count_left, name_bounds.top, name_bounds.right, name_bounds.bottom}, faint);
		}

		const ld_rect detail_bounds = {text_left, name_bounds.bottom, bounds.right, bounds.bottom};
		uint8_t dbuf[128];
		uint8_t dfbuf[128];
		const dd_string dstr = format_days_in_year(trip->first_day, trip->last_day, dd_slice_of(dbuf, sizeof dbuf));
		const dd_string dfit = fit_text_ellipsis(p->text, dlg_f, dstr, detail_bounds.right - detail_bounds.left,
		                                         dd_slice_of(dfbuf, sizeof dfbuf));
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, dfit, detail_bounds, faint);
	}
}

static bool weeks_extent(uint32_t newer, uint32_t older, int32_t* out_top, int32_t* out_bottom)
{
	const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
	const df_explore_timeline_span* n = NULL;
	const df_explore_timeline_span* o = NULL;
	for (size_t i = 0; i < state.layout.weeks.count; ++i)
	{
		if (wspans[i].index == newer)
		{
			n = &wspans[i];
		}
		if (wspans[i].index == older)
		{
			o = &wspans[i];
		}
	}
	if (n == NULL || o == NULL)
	{
		return false;
	}
	*out_top = n->top;
	*out_bottom = o->bottom;
	return true;
}

static void render_minimap(const ui_paint_event* p)
{
	const ld_rect track = state.scroll_track_bounds;
	if (rect_is_empty(track) || state.model == NULL)
	{
		return;
	}
	ensure_theme();
	const int32_t tw = track.right - track.left;
	const int32_t th = track.bottom - track.top;
	const df_explore_trip_label* last_tl = (const df_explore_trip_label*)df_array_last(&state.trip_labels);
	const int32_t content_h = i32_max(1, i32_max(state.layout.height, last_tl != NULL ? last_tl->bounds.bottom : 0));
	const int32_t content_w = i32_max(1, state.timeline_content.right - state.timeline_content.left);

	draw_list_fill_rect(p->rec, track, draw_color_from_color32(state.theme.scroll_track));
	const draw_color ink = color_alpha(state.theme.text, 0.25f);

	const df_explore_timeline_span* mspans = (const df_explore_timeline_span*)state.layout.months.p;
	const df_explore_month* months = (const df_explore_month*)state.model->months.p;
	for (size_t i = 0; i < state.layout.months.count; ++i)
	{
		const int32_t top = mspans[i].top + 2 + state.line_height + 3;
		const int32_t h = i32_min(state.thumbnail_height, mspans[i].bottom - mspans[i].top - state.line_height - 8);
		if (h >= round_i32(24.0 * (double)state.scale) && months[mspans[i].index].representative.path.len > 0)
		{
			const int32_t x0 = track.left + mul_div_i32(state.pad, tw, content_w);
			const int32_t x1 = track.left + mul_div_i32(state.pad + state.gutter_width, tw, content_w);
			const int32_t y0 = track.top + mul_div_i32(top, th, content_h);
			const int32_t y1 = track.top + mul_div_i32(top + h, th, content_h);
			draw_list_fill_rect(p->rec, (ld_rect){x0, y0, i32_max(x0 + 1, x1), i32_max(y0 + 1, y1)}, ink);
		}
	}

	const double scale = log1p((double)state.busiest_day);
	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)state.layout.rows.p;
	for (size_t ri = 0; ri < state.layout.rows.count; ++ri)
	{
		const df_explore_timeline_row* r = &rows[ri];
		if (r->kind != DF_EXPLORE_ROW_DAYS)
		{
			continue;
		}
		for (uint32_t day = r->first_day; day <= r->last_day; ++day)
		{
			const df_explore_counts dc = df_explore_model_day_counts(state.model, day);
			const uint32_t total = df_explore_counts_total(&dc);
			if (total == 0)
			{
				continue;
			}
			const int32_t y = r->top + (int32_t)(r->last_day - day) * state.layout.day_height;
			const int32_t w = i32_max(2, round_i32((double)state.bars_width * log1p((double)total) / scale));
			const int32_t x0 = track.left + mul_div_i32(state.bars_left, tw, content_w);
			const int32_t x1 = track.left + mul_div_i32(state.bars_left + w, tw, content_w);
			const int32_t y0 = track.top + mul_div_i32(y, th, content_h);
			const int32_t y1 = track.top + mul_div_i32(y + state.layout.day_height, th, content_h);
			draw_list_fill_rect(p->rec, (ld_rect){x0, y0, i32_max(x0 + 1, x1), i32_max(y0 + 1, y1)}, ink);
		}
	}

	const uint32_t* m_days = (const uint32_t*)state.marked_days.p;
	for (size_t i = 0; i < state.marked_days.count; ++i)
	{
		int32_t top = 0;
		if (df_explore_timeline_top_of(&state.layout, m_days[i], &top))
		{
			const int32_t my = track.top + mul_div_i32(top, th, content_h);
			draw_list_fill_rect(p->rec, (ld_rect){track.left, my, track.right, my + 2}, EXPLORE_MARK_COLOR);
		}
	}

	const draw_font dlg_f = dialog_font(p->text, p->scale);
	const draw_color lbl_clr = color_alpha(state.theme.text, 0.7f);
	for (size_t ri = 0; ri < state.layout.rows.count; ++ri)
	{
		const df_explore_timeline_row* r = &rows[ri];
		if (r->kind != DF_EXPLORE_ROW_YEAR && r->kind != DF_EXPLORE_ROW_TAIL)
		{
			continue;
		}
		const int32_t y0 = track.top + mul_div_i32(r->top, th, content_h);
		uint8_t yb[64];
		dd_string lbl = df_string_empty();
		if (r->kind == DF_EXPLORE_ROW_TAIL)
		{
			lbl = format_years(r->year, r->oldest_year, dd_slice_of(yb, sizeof yb));
		}
		else
		{
			const int n = snprintf((char*)yb, sizeof yb, "%d", r->year);
			lbl = n > 0 ? dd_string_make(yb, (size_t)n) : df_string_empty();
		}
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE_CENTRE, lbl,
		                  (ld_rect){track.left, y0, track.right, y0 + state.line_height}, lbl_clr);
	}

	if (state.scroll_max_y > 0)
	{
		const int32_t view_h = state.timeline_content.bottom - state.timeline_content.top;
		const int32_t vy0 = track.top + mul_div_i32(state.scroll_y, th, content_h);
		const int32_t vy1 = i32_max(vy0 + 8, track.top + mul_div_i32(state.scroll_y + view_h, th, content_h));
		const ld_rect thumb = {track.left, vy0, track.right, i32_min(track.bottom, vy1)};
		draw_list_fill_rect(p->rec, thumb, color_alpha(state.theme.minimap_view, 0.25f));
		draw_list_stroke_rect(p->rec, thumb, 1, color_alpha(state.theme.text, 0.4f));
	}
}

static void render_timeline(const ui_paint_event* p)
{
	const ld_rect bounds = state.timeline_bounds;
	if (rect_is_empty(bounds))
	{
		return;
	}
	ensure_theme();
	draw_list_clip_push(p->rec, bounds);
	draw_list_fill_rect(p->rec, bounds, draw_color_from_color32(state.theme.panel));

	const ld_point offset = timeline_offset();
	const ld_rect content = state.timeline_content;
	ld_rect message_bounds = content;

	if (state.show_timeline_info)
	{
		const ld_rect info = rect_offset(state.timeline_info_bounds, offset.x, offset.y);
		if (rect_intersects(info, content))
		{
			const int32_t rad = round_i32(6.0 * (double)state.scale);
			const int32_t pad = round_i32(8.0 * (double)state.scale);
			const int32_t icon_sz = round_i32(20.0 * (double)state.scale);
			draw_list_fill_rounded_rect(p->rec, info, rad, color_alpha(state.theme.text, 0.05f));
			draw_icon_in_rect(p, DF_ICON_TIME,
			                  (ld_rect){info.left + pad, info.top + pad, info.left + pad + icon_sz,
			                            info.top + pad + icon_sz},
			                  color_alpha(state.theme.text, 0.7f));
			const int32_t tx = info.left + pad + icon_sz + pad;
			draw_text_in_rect(p, title_font(p->text, p->scale), DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_TIMELINE_TITLE),
			                  (ld_rect){tx, info.top + pad / 2, info.right - pad,
			                            info.top + pad / 2 + state.title_height},
			                  draw_color_from_color32(state.theme.text));
			draw_text_in_rect(p, dialog_font(p->text, p->scale), DRAW_TEXT_MULTILINE, df_tt(DF_T_EXPLORE_TIMELINE_HINT),
			                  (ld_rect){tx, info.top + pad / 2 + state.title_height, info.right - pad,
			                            info.bottom - pad / 2},
			                  color_alpha(state.theme.text, 0.7f));
			message_bounds.top = info.bottom + state.pad;
		}
	}

	if (state.model == NULL || df_explore_model_is_empty(state.model))
	{
		uint8_t mbuf[DF_LINE_CAP];
		const dd_string msg = empty_message(dd_slice_of(mbuf, sizeof mbuf));
		draw_empty_message(p, rect_inflate(message_bounds, -state.pad, -state.pad), msg);
		draw_list_clip_pop(p->rec);
		return;
	}

	const draw_color text = draw_color_from_color32(state.theme.text);
	const draw_color faint = color_alpha(state.theme.text, 0.55f);
	const int32_t view_top = state.scroll_y;
	const int32_t view_bottom = view_top + (content.bottom - content.top);
	const draw_color zebra = color_alpha(state.theme.text, 0.035f);
	const draw_color highlight = color_alpha(state.theme.accent, 0.28f);
	const int32_t band_left = offset.x + state.bars_left - round_i32(4.0 * (double)state.scale);
	const int32_t band_right = offset.x + state.lane_left - round_i32(6.0 * (double)state.scale);
	const draw_font dlg_f = dialog_font(p->text, p->scale);

	draw_list_clip_push(p->rec, content);

	const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
	for (size_t i = 0; i < state.layout.weeks.count; ++i)
	{
		if (wspans[i].bottom < view_top || wspans[i].top > view_bottom)
		{
			continue;
		}
		if ((wspans[i].index % 2u) == 1u)
		{
			draw_list_fill_rect(p->rec,
			                    (ld_rect){band_left, wspans[i].top + offset.y, band_right, wspans[i].bottom + offset.y},
			                    zebra);
		}
	}

	if (state.hover.kind == DF_EXPLORE_TARGET_WEEK || state.hover.kind == DF_EXPLORE_TARGET_WEEKS)
	{
		const uint32_t older = state.hover.kind == DF_EXPLORE_TARGET_WEEKS ? state.hover.other : state.hover.index;
		int32_t ht = 0;
		int32_t hb = 0;
		if (weeks_extent(state.hover.index, older, &ht, &hb))
		{
			draw_list_fill_rect(p->rec, (ld_rect){band_left, ht + offset.y, band_right, hb + offset.y}, highlight);
		}
	}
	else if (state.hover.kind == DF_EXPLORE_TARGET_MONTH)
	{
		const df_explore_timeline_span* mspans = (const df_explore_timeline_span*)state.layout.months.p;
		for (size_t i = 0; i < state.layout.months.count; ++i)
		{
			if (mspans[i].index == state.hover.index)
			{
				draw_list_fill_rect(p->rec,
				                    (ld_rect){offset.x + state.pad / 2, mspans[i].top + offset.y, band_right,
				                              mspans[i].bottom + offset.y},
				                    highlight);
				break;
			}
		}
	}
	else if (state.hover.kind == DF_EXPLORE_TARGET_TRIP)
	{
		const df_explore_timeline_span* tspans = (const df_explore_timeline_span*)state.layout.trips.p;
		for (size_t i = 0; i < state.layout.trips.count; ++i)
		{
			if (tspans[i].index == state.hover.index)
			{
				draw_list_fill_rect(p->rec,
				                    (ld_rect){band_left, tspans[i].top + offset.y, band_right,
				                              tspans[i].bottom + offset.y},
				                    highlight);
			}
		}
	}

	if (state.keyboard_used && state.keyboard_pane == DF_EXPLORE_PANE_TIMELINE &&
	    state.keyboard_week < (uint32_t)state.layout.weeks.count)
	{
		const df_explore_timeline_span* wk = &wspans[state.keyboard_week];
		draw_list_fill_rect(p->rec, (ld_rect){band_left, wk->top + offset.y, band_right, wk->bottom + offset.y},
		                    color_alpha(state.theme.accent, 0.14f));
	}

	const df_explore_timeline_row* rows = (const df_explore_timeline_row*)state.layout.rows.p;
	for (size_t i = 0; i < state.layout.rows.count; ++i)
	{
		const df_explore_timeline_row* r = &rows[i];
		if (r->bottom < view_top || r->top > view_bottom)
		{
			continue;
		}
		switch (r->kind)
		{
		case DF_EXPLORE_ROW_YEAR: render_year_header(p, r, r->top + offset.y); break;
		case DF_EXPLORE_ROW_DAYS: render_days(p, r, offset); break;
		case DF_EXPLORE_ROW_GAP:
		case DF_EXPLORE_ROW_EMPTY_YEARS:
		{
			const bool current = r->kind == DF_EXPLORE_ROW_GAP && r->last_day >= state.model->today;
			uint8_t wbuf[128];
			uint8_t mbuf[256];
			const dd_string what = r->kind == DF_EXPLORE_ROW_GAP
			                           ? format_months(r->first_day, r->last_day, dd_slice_of(wbuf, sizeof wbuf))
			                           : format_years(r->year, r->oldest_year, dd_slice_of(wbuf, sizeof wbuf));
			const dd_string msg = df_format1(df_tt(current ? DF_T_EXPLORE_NOTHING_YET_IN_FMT
			                                               : DF_T_EXPLORE_NOTHING_IN_FMT),
			                                 what, dd_slice_of(mbuf, sizeof mbuf));
			draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, msg,
			                  (ld_rect){offset.x + state.bars_left, r->top + offset.y, content.right - state.pad,
			                            r->bottom + offset.y},
			                  faint);
			break;
		}
		case DF_EXPLORE_ROW_TAIL:
			render_tail(p,
			            (ld_rect){offset.x + state.pad / 2, r->top + offset.y, content.right - state.pad,
			                      r->bottom + offset.y},
			            rect_offset(state.tail_toggle, offset.x, offset.y), state.hover.kind == DF_EXPLORE_TARGET_TAIL,
			            state.hover.kind == DF_EXPLORE_TARGET_TAIL_TOGGLE);
			break;
		}
	}

	const draw_color rule = color_alpha(state.theme.text, 0.12f);
	const df_explore_timeline_span* mspans = (const df_explore_timeline_span*)state.layout.months.p;
	const df_explore_month* months = (const df_explore_month*)state.model->months.p;
	for (size_t i = 0; i < state.layout.months.count; ++i)
	{
		if (mspans[i].bottom < view_top - state.thumbnail_height || mspans[i].top > view_bottom)
		{
			continue;
		}
		const df_explore_month* m = &months[mspans[i].index];
		const int32_t top = mspans[i].top + offset.y;
		const bool hovered = state.hover.kind == DF_EXPLORE_TARGET_MONTH && state.hover.index == mspans[i].index;

		draw_list_fill_rect(p->rec, (ld_rect){offset.x + state.pad, top, band_right, top + 1}, rule);
		const ld_rect label = {offset.x + state.pad, top + 2, offset.x + state.pad + state.gutter_width,
		                       top + 2 + state.line_height};
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, txt_month_name(NULL, m->month, true), label,
		                  hovered ? text : color_alpha(state.theme.text, 0.8f));

		const int32_t pic_h = i32_min(state.thumbnail_height, mspans[i].bottom - mspans[i].top - state.line_height - 8);
		if (pic_h >= round_i32(24.0 * (double)state.scale) && m->representative.path.len > 0)
		{
			const ld_rect picture = {label.left, label.bottom + 3, label.right, label.bottom + 3 + pic_h};
			render_thumbnail(p, m->representative.path, picture, round_i32(4.0 * (double)state.scale));
			if (hovered)
			{
				draw_list_fill_rect(p->rec, picture, color_alpha(state.theme.accent, 0.2f));
			}
		}
	}

	const df_explore_week* weeks = (const df_explore_week*)state.model->weeks.p;
	for (size_t i = 0; i < state.layout.weeks.count; ++i)
	{
		if (wspans[i].bottom < view_top || wspans[i].top > view_bottom ||
		    wspans[i].bottom - wspans[i].top < state.line_height)
		{
			continue;
		}
		const uint32_t total = df_explore_counts_total(&weeks[wspans[i].index].counts);
		if (total == 0)
		{
			continue;
		}
		uint8_t cbuf[32];
		const dd_string cstr = abbreviated_count(total, dd_slice_of(cbuf, sizeof cbuf));
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE_FAR, cstr,
		                  (ld_rect){band_left, wspans[i].top + offset.y,
		                            band_right - round_i32(4.0 * (double)state.scale), wspans[i].bottom + offset.y},
		                  color_alpha(state.theme.text, 0.38f));
	}

	render_trips(p, offset, content);

	if (state.choosing_weeks && state.hover.kind == DF_EXPLORE_TARGET_WEEKS)
	{
		const df_explore_week* newer = &weeks[state.hover.index];
		const df_explore_week* older = &weeks[state.hover.other];
		const df_explore_counts counts = df_explore_model_span_counts(state.model, older->first_day, newer->last_day);
		uint8_t dbuf[128];
		uint8_t cbuf[128];
		const dd_string dstr = format_days(older->first_day, newer->last_day, dd_slice_of(dbuf, sizeof dbuf));
		const uint32_t suggested = df_explore_model_span_suggested(state.model, older->first_day, newer->last_day);
		const dd_string cstr = item_count_text(df_explore_counts_total(&counts), suggested,
		                                       dd_slice_of(cbuf, sizeof cbuf));
		char lbuf[256];
		const int ln = snprintf(lbuf, sizeof lbuf, "%.*s \xC2\xB7 %.*s", (int)dstr.len, (const char*)dstr.p,
		                        (int)cstr.len, (const char*)cstr.p);
		const dd_string label = ln > 0 ? df_text_of(dd_view_of(lbuf, sizeof lbuf)) : df_string_empty();
		int32_t dt = 0;
		int32_t db = 0;
		if (weeks_extent(state.hover.index, state.hover.other, &dt, &db))
		{
			const int32_t top = dt + offset.y;
			const ld_size ext = measure_text(p->text, dlg_f, DRAW_TEXT_SINGLE_LINE, label,
			                                 content.right - content.left);
			const int32_t pad = round_i32(6.0 * (double)state.scale);
			ld_rect box = {band_left, top - ext.height - pad * 2, band_left + ext.width + pad * 2, top};
			if (box.top < content.top)
			{
				box = rect_offset(box, 0, content.top - box.top);
			}
			draw_list_fill_rounded_rect(p->rec, box, pad, color_alpha(state.theme.tooltip, 0.95f));
			draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, label, rect_inflate(box, -pad, 0), text);
		}
	}

	const df_explore_timeline_row* sticky = df_explore_timeline_year_row_at(&state.layout, view_top);
	if (sticky != NULL && sticky->top < view_top)
	{
		render_year_header(p, sticky, content.top);
		const int32_t h = sticky->bottom - sticky->top;
		draw_list_fill_rect(p->rec, (ld_rect){content.left, content.top + h, content.right, content.top + h + 1},
		                    (draw_color){0.0f, 0.0f, 0.0f, 0.25f});
	}

	draw_list_clip_pop(p->rec);
	render_minimap(p);
	draw_list_clip_pop(p->rec);
}

static void paint_calendar_days(void)
{
	state.calendar_ground = lens_background();

	const ld_rect grid = state.calendar.grid;
	if (state.model == NULL || rect_is_empty(grid))
	{
		return;
	}
	const ld_size extent = {grid.right - grid.left, grid.bottom - grid.top};
	const size_t needed = (size_t)extent.width * (size_t)extent.height * 4u;
	if (state.calendar_pixels == NULL || state.calendar_surface_extent.width != extent.width ||
	    state.calendar_surface_extent.height != extent.height)
	{
		if (state.calendar_pixels != NULL)
		{
			dd_free(df_alloc(), state.calendar_pixels, state.calendar_pixels_size);
			state.calendar_pixels = NULL;
			state.calendar_pixels_size = 0;
		}
		state.calendar_pixels = (uint8_t*)df_alloc()->alloc(df_alloc()->ctx, needed);
		if (state.calendar_pixels == NULL)
		{
			return;
		}
		state.calendar_pixels_size = needed;
		state.calendar_surface_extent = extent;
	}

	ensure_theme();
	const uint32_t ground = to_bgra(state.calendar_ground);
	const uint32_t empty = to_bgra(mix_color32(state.calendar_ground, state.theme.text, 0.08f));
	const uint32_t ink = df_file_group_photo.color;
	const double scale = log1p((double)state.calendar_busiest);

	uint32_t shades[17];
	shades[0] = empty;
	for (size_t i = 1; i < 17; ++i)
	{
		shades[i] = to_bgra(mix_color32(state.calendar_ground, ink, 0.3f + 0.7f * (float)i / 16.0f));
	}

	uint32_t* px = (uint32_t*)state.calendar_pixels;
	const size_t total_px = (size_t)extent.width * (size_t)extent.height;
	for (size_t i = 0; i < total_px; ++i)
	{
		px[i] = ground;
	}

	const int32_t leap_col = df_explore_column_of(2, 29);
	const ld_rect local_bounds = {0, 0, extent.width, extent.height};

	for (int32_t year = state.calendar.first_year; year <= state.calendar.last_year; ++year)
	{
		const int32_t top = calendar_row_top(year);
		int32_t bottom = calendar_row_top(year - 1);
		if (bottom - top >= 4)
		{
			--bottom;
		}
		bottom = i32_max(bottom, top + 1);
		uint32_t dummy_leap = 0;
		const bool leap = df_explore_column_day(year, leap_col, &dummy_leap);
		uint32_t day = df_explore_day(year, 1, 1);

		for (int32_t col = 0; col < DF_EXPLORE_CALENDAR_COLUMNS && day <= state.model->today; ++col)
		{
			if (col == leap_col && !leap)
			{
				continue;
			}
			const df_explore_counts dc = df_explore_model_day_counts(state.model, day++);
			const uint32_t n = df_explore_counts_total(&dc);
			const int32_t left = calendar_column_left(col);
			const ld_rect cell = {left, top, i32_max(left + 1, calendar_column_left(col + 1)), bottom};
			const ld_rect r = rect_intersect(rect_offset(cell, -grid.left, -grid.top), local_bounds);

			uint32_t val = empty;
			if (n > 0)
			{
				const double depth = log1p((double)n) / (scale > 1e-9 ? scale : 1e-9);
				size_t idx = (size_t)ceil(depth * 16.0);
				if (idx < 1u)
				{
					idx = 1u;
				}
				if (idx > 16u)
				{
					idx = 16u;
				}
				val = shades[idx];
			}

			for (int32_t y = r.top; y < r.bottom; ++y)
			{
				uint32_t* row = px + (size_t)y * (size_t)extent.width;
				for (int32_t x = r.left; x < r.right; ++x)
				{
					row[x] = val;
				}
			}
		}
	}
}

static bool days_of_target(df_explore_target target, uint32_t* out_first, uint32_t* out_last)
{
	if (state.model == NULL)
	{
		return false;
	}
	switch (target.kind)
	{
	case DF_EXPLORE_TARGET_YEAR:
	{
		const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
		*out_first = yrs[target.index].first_day;
		*out_last = yrs[target.index].last_day;
		return true;
	}
	case DF_EXPLORE_TARGET_YEAR_PLACE:
	{
		const df_explore_year_place* yps = (const df_explore_year_place*)state.model->year_places.p;
		const int32_t yr = yps[target.index].year;
		*out_first = df_explore_day(yr, 1, 1);
		*out_last = df_explore_day(yr, 12, 31);
		return true;
	}
	case DF_EXPLORE_TARGET_MONTH:
	{
		const df_explore_month* ms = (const df_explore_month*)state.model->months.p;
		*out_first = ms[target.index].first_day;
		*out_last = ms[target.index].last_day;
		return true;
	}
	case DF_EXPLORE_TARGET_WEEK:
	{
		const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
		*out_first = ws[target.index].first_day;
		*out_last = ws[target.index].last_day;
		return true;
	}
	case DF_EXPLORE_TARGET_WEEKS:
	{
		const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
		*out_first = ws[target.other].first_day;
		*out_last = ws[target.index].last_day;
		return true;
	}
	case DF_EXPLORE_TARGET_TRIP:
	{
		const df_explore_trip* ts = (const df_explore_trip*)state.model->trips.p;
		*out_first = ts[target.index].first_day;
		*out_last = ts[target.index].last_day;
		return true;
	}
	case DF_EXPLORE_TARGET_TAIL:
	case DF_EXPLORE_TARGET_TAIL_TOGGLE:
		if (!df_explore_model_has_tail(state.model))
		{
			return false;
		}
		*out_first = state.model->first_day;
		*out_last = df_explore_day(state.model->tail_last_year, 12, 31);
		return true;
	case DF_EXPLORE_TARGET_NONE:
	case DF_EXPLORE_TARGET_CLUSTER:
	case DF_EXPLORE_TARGET_CALENDAR_DAY:
	case DF_EXPLORE_TARGET_CALENDAR_COLUMN:
	case DF_EXPLORE_TARGET_PERSON_YEAR:
	case DF_EXPLORE_TARGET_COMPANION:
	case DF_EXPLORE_TARGET_PERSON_REVIEW: return false;
	}
	return false;
}

static void render_calendar(const ui_paint_event* p)
{
	const ld_rect bounds = state.globe_bounds;
	if (rect_is_empty(bounds))
	{
		return;
	}
	ensure_theme();
	draw_list_clip_push(p->rec, bounds);
	draw_list_fill_rect(p->rec, bounds, draw_color_from_color32(lens_background()));

	if (state.model == NULL || df_explore_model_is_empty(state.model))
	{
		draw_empty_message(p, rect_inflate(bounds, -state.pad, -state.pad),
		                   df_tt(state.model != NULL ? DF_T_EXPLORE_EMPTY : DF_T_EXPLORE_READING));
		draw_list_clip_pop(p->rec);
		return;
	}

	const ld_rect grid = state.calendar.grid;
	if (rect_is_empty(grid))
	{
		draw_list_clip_pop(p->rec);
		return;
	}

	if (state.calendar_pixels_dirty || state.calendar_ground != lens_background() ||
	    state.calendar_texture.generation == 0)
	{
		paint_calendar_days();
		if (state.calendar_pixels != NULL)
		{
			upload_bgra_texture(&state.calendar_texture, state.calendar_pixels, state.calendar_surface_extent);
			state.calendar_pixels_dirty = state.calendar_texture.generation == 0;
		}
	}

	if (!state.calendar_pixels_dirty && state.calendar_texture.generation != 0)
	{
		draw_list_image(p->rec, state.calendar_texture, grid,
		                (ld_rect){0, 0, state.calendar_surface_extent.width, state.calendar_surface_extent.height}, 0,
		                1.0f, DRAW_SAMPLER_POINT);
	}

	const draw_color text = draw_color_from_color32(state.theme.text);
	const draw_color faint = color_alpha(state.theme.text, 0.55f);
	const draw_color rule = color_alpha(state.theme.text, 0.1f);
	const draw_color mark = EXPLORE_MARK_COLOR;
	const draw_color mark_faint = draw_color_with_alpha(EXPLORE_MARK_COLOR, 0.4f);
	const draw_font dlg_f = dialog_font(p->text, p->scale);

	for (int32_t month = 1; month <= 12; ++month)
	{
		const int32_t x = calendar_column_left(df_explore_column_of(month, 1));
		const int32_t next = month == 12 ? grid.right : calendar_column_left(df_explore_column_of(month + 1, 1));
		if (month > 1)
		{
			draw_list_fill_rect(p->rec, (ld_rect){x, grid.top, x + 1, grid.bottom}, rule);
		}
		const ld_rect name = {x + round_i32(2.0 * (double)state.scale), state.calendar.months.top, next,
		                      state.calendar.months.bottom};
		uint8_t mbuf[64];
		const dd_string fit = fit_text_ellipsis(p->text, dlg_f, txt_month_short_name(NULL, month, true),
		                                        i32_max(0, name.right - name.left), dd_slice_of(mbuf, sizeof mbuf));
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, fit, name, faint);
	}

	int32_t free_from = INT32_MIN;
	for (int32_t year = state.calendar.last_year; year >= state.calendar.first_year; --year)
	{
		const int32_t label_top = (calendar_row_top(year) + calendar_row_top(year - 1) - state.line_height) / 2;
		if (label_top < free_from)
		{
			continue;
		}
		uint8_t yb[32];
		const int yn = snprintf((char*)yb, sizeof yb, "%d", year);
		const ld_rect label = {bounds.left + state.pad, label_top, grid.left - round_i32(6.0 * (double)state.scale),
		                       label_top + state.line_height};
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE_FAR,
		                  yn > 0 ? dd_string_make(yb, (size_t)yn) : df_string_empty(), label, faint);
		free_from = label.bottom;
	}

	if (state.hover_pane == DF_EXPLORE_PANE_TIMELINE)
	{
		uint32_t sf = 0;
		uint32_t sl = 0;
		if (days_of_target(state.hover, &sf, &sl))
		{
			const txt_day first = df_explore_date(sf);
			const txt_day last = df_explore_date(sl);
			const int32_t y_from = i32_max(first.year, state.calendar.first_year);
			const int32_t y_to = i32_min(last.year, state.calendar.last_year);
			for (int32_t year = y_from; year <= y_to; ++year)
			{
				const int32_t from = year == first.year ? df_explore_column_of(first.month, first.day) : 0;
				const int32_t to = year == last.year ? df_explore_column_of(last.month, last.day)
				                                     : DF_EXPLORE_CALENDAR_COLUMNS - 1;
				const int32_t left = calendar_column_left(from);
				draw_list_fill_rect(p->rec,
				                    (ld_rect){left, calendar_row_top(year),
				                              i32_max(left + 1, calendar_column_left(to + 1)),
				                              calendar_row_top(year - 1)},
				                    draw_color_with_alpha(EXPLORE_MARK_COLOR, 0.45f));
			}
		}
	}

	const int32_t tick = round_i32(6.0 * (double)state.scale);
	const df_explore_column* cols = (const df_explore_column*)state.columns.p;
	for (int32_t col = 0; col < DF_EXPLORE_CALENDAR_COLUMNS && (size_t)col < state.columns.count; ++col)
	{
		if (!df_explore_column_comes_back(&cols[col]))
		{
			continue;
		}
		const int32_t x = (calendar_column_left(col) + calendar_column_left(col + 1)) / 2;
		draw_list_fill_rect(p->rec,
		                    (ld_rect){x - tick / 2, state.calendar.marks.top + 2, x + tick / 2 + 1,
		                              state.calendar.marks.top + 2 + tick},
		                    mark);
	}

	const df_explore_mark_label* mls = (const df_explore_mark_label*)state.mark_labels.p;
	for (size_t i = 0; i < state.mark_labels.count; ++i)
	{
		const int32_t x = (calendar_column_left(mls[i].column) + calendar_column_left(mls[i].column + 1)) / 2;
		draw_list_fill_rect(p->rec, (ld_rect){x, grid.top, x + 1, grid.bottom}, mark_faint);
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, df_text_of(dd_view_of(mls[i].text, sizeof mls[i].text)),
		                  mls[i].bounds, faint);
	}

	if (state.hover.kind == DF_EXPLORE_TARGET_CALENDAR_COLUMN)
	{
		draw_list_fill_rect(p->rec, df_explore_calendar_column_bounds((int32_t)state.hover.index),
		                    color_alpha(state.theme.accent, 0.35f));
	}
	else if (state.hover.kind == DF_EXPLORE_TARGET_CALENDAR_DAY)
	{
		const ld_rect cell = df_explore_calendar_day_bounds(state.hover.index);
		if (!rect_is_empty(cell))
		{
			const int32_t t = i32_max(1, round_i32((double)state.scale));
			draw_list_stroke_rect(p->rec, rect_inflate(cell, t + 1, t + 1), t, text);
		}
	}

	if (!rect_is_empty(state.calendar.fold))
	{
		render_tail(p, state.calendar.fold, state.calendar.fold_toggle, state.hover.kind == DF_EXPLORE_TARGET_TAIL,
		            state.hover.kind == DF_EXPLORE_TARGET_TAIL_TOGGLE);
	}
	draw_list_clip_pop(p->rec);
}

static void render_face(const ui_paint_event* p, size_t face, ld_rect bounds)
{
	const int32_t radius = round_i32(6.0 * (double)state.scale);
	const df_explore_face* faces = (const df_explore_face*)state.model->faces.p;
	df_explore_face_tile* tiles = (df_explore_face_tile*)state.face_tiles.p;
	df_explore_face_tile* tile = face < state.face_tiles.count ? &tiles[face] : NULL;

	if (tile != NULL && tile->surface != NULL)
	{
		if (tile->uploaded != tile->surface || tile->texture.generation == 0)
		{
			upload_image_texture(&tile->texture, tile->surface);
			tile->uploaded = tile->surface;
		}
		if (tile->texture.generation != 0)
		{
			draw_list_image(p->rec, tile->texture, bounds,
			                (ld_rect){0, 0, tile->surface->pixels.width, tile->surface->pixels.height}, radius, 1.0f,
			                DRAW_SAMPLER_BILINEAR);
			return;
		}
	}

	if (df_explore_face_has_area(&faces[face]) && (tile == NULL || !tile->cut))
	{
		ensure_theme();
		draw_list_fill_rounded_rect(p->rec, bounds, radius, color_alpha(state.theme.text, 0.08f));
		return;
	}

	render_thumbnail(p, faces[face].path, bounds, radius);
}

static void render_person(const ui_paint_event* p)
{
	const ld_rect bounds = state.globe_bounds;
	if (rect_is_empty(bounds))
	{
		return;
	}
	ensure_theme();
	draw_list_clip_push(p->rec, bounds);
	draw_list_fill_rect(p->rec, bounds, draw_color_from_color32(lens_background()));

	const draw_color text = draw_color_from_color32(state.theme.text);
	const draw_color faint = color_alpha(state.theme.text, 0.6f);
	const draw_color link = draw_color_from_color32(state.theme.link);
	const int32_t ring = i32_max(1, round_i32(2.0 * (double)state.scale));
	const draw_font ttl_f = title_font(p->text, p->scale);
	const draw_font dlg_f = dialog_font(p->text, p->scale);

	draw_text_in_rect(p, ttl_f, DRAW_TEXT_SINGLE_LINE, state.person, state.person_pane.name, text);
	if (state.model == NULL)
	{
		draw_list_clip_pop(p->rec);
		return;
	}

	if (!rect_is_empty(state.person_pane.facts))
	{
		draw_text_in_rect(p, dlg_f, state.person_pane.explains ? DRAW_TEXT_MULTILINE : DRAW_TEXT_SINGLE_LINE,
		                  df_text_of(dd_view_of(state.person_pane.facts_text, sizeof state.person_pane.facts_text)),
		                  state.person_pane.facts, faint);
	}

	if (!rect_is_empty(state.person_pane.review))
	{
		const ld_rect review = state.person_pane.review;
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE,
		                  df_text_of(dd_view_of(state.person_pane.review_text, sizeof state.person_pane.review_text)),
		                  review, link);
		if (state.hover.kind == DF_EXPLORE_TARGET_PERSON_REVIEW)
		{
			draw_list_fill_rect(p->rec, (ld_rect){review.left, review.bottom - 1, review.right, review.bottom}, link);
		}
	}

	int32_t mark_first = 0;
	int32_t mark_last = -1;
	if (state.hover_pane == DF_EXPLORE_PANE_TIMELINE)
	{
		uint32_t sf = 0;
		uint32_t sl = 0;
		if (days_of_target(state.hover, &sf, &sl))
		{
			mark_first = df_explore_date(sf).year;
			mark_last = df_explore_date(sl).year;
		}
	}

	const draw_color lit = draw_color_from_color32(state.theme.accent);
	const df_explore_person_face_rect* frs = (const df_explore_person_face_rect*)state.person_pane.faces.p;
	for (size_t i = 0; i < state.person_pane.faces.count; ++i)
	{
		const int32_t year = frs[i].year;
		const ld_rect tile = frs[i].bounds;
		const bool hovered = state.hover.kind == DF_EXPLORE_TARGET_PERSON_YEAR && (int32_t)state.hover.index == year;
		const bool marked = year >= mark_first && year <= mark_last;

		render_face(p, i, tile);
		if (hovered)
		{
			draw_list_stroke_rect(p->rec, rect_inflate(tile, ring + 1, ring + 1), ring, lit);
		}
		else if (marked)
		{
			draw_list_stroke_rect(p->rec, rect_inflate(tile, ring + 1, ring + 1), ring, EXPLORE_MARK_COLOR);
		}

		uint8_t yb[32];
		const int yn = snprintf((char*)yb, sizeof yb, "%d", year);
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE_CENTRE,
		                  yn > 0 ? dd_string_make(yb, (size_t)yn) : df_string_empty(),
		                  (ld_rect){tile.left, tile.bottom, tile.right,
		                            tile.bottom + state.person_pane.year_label_height},
		                  hovered ? text : faint);
	}

	if (!rect_is_empty(state.person_pane.companions_heading))
	{
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_EXPLORE_MOST_OFTEN_WITH),
		                  state.person_pane.companions_heading, text);
	}

	const ld_rect* crects = (const ld_rect*)state.person_pane.companions.p;
	const df_explore_companion* comps = (const df_explore_companion*)state.model->companions.p;
	for (size_t i = 0; i < state.person_pane.companions.count && i < state.model->companions.count; ++i)
	{
		const ld_rect where = crects[i];
		const bool hovered = state.hover.kind == DF_EXPLORE_TARGET_COMPANION && state.hover.index == (uint32_t)i;
		const int32_t nw = measure_text(p->text, dlg_f, DRAW_TEXT_SINGLE_LINE, comps[i].name, where.right - where.left)
		                       .width;
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE, comps[i].name, where, hovered ? link : text);
		uint8_t cbuf[32];
		const dd_string cnt = format_grouped_u32(comps[i].items, dd_slice_of(cbuf, sizeof cbuf));
		char rbuf[48];
		const int rn = snprintf(rbuf, sizeof rbuf, " \xC2\xB7 %.*s", (int)cnt.len, (const char*)cnt.p);
		draw_text_in_rect(p, dlg_f, DRAW_TEXT_SINGLE_LINE,
		                  rn > 0 ? df_text_of(dd_view_of(rbuf, sizeof rbuf)) : df_string_empty(),
		                  (ld_rect){i32_min(where.right, where.left + nw), where.top, where.right, where.bottom},
		                  faint);
	}

	draw_list_clip_pop(p->rec);
}

/* ---- Hit testing, marks, actions ----------------------------------------------------------------------------- */

static df_explore_target timeline_target_at(ld_point loc)
{
	if (state.model == NULL || !rect_contains(state.timeline_content, loc))
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	const ld_point offset = timeline_offset();
	const int32_t x = loc.x - offset.x;
	int32_t y = loc.y - offset.y;
	const df_explore_timeline_row* r = df_explore_timeline_row_at(&state.layout, y);
	bool under_sticky = false;

	if (loc.y < state.timeline_content.top + state.layout.year_height)
	{
		const df_explore_timeline_row* sticky = df_explore_timeline_year_row_at(&state.layout, state.scroll_y);
		if (sticky != NULL && sticky->top < state.scroll_y)
		{
			r = sticky;
			y = sticky->top + (loc.y - state.timeline_content.top);
			under_sticky = true;
		}
	}

	if (!under_sticky && x >= state.lane_left - round_i32(6.0 * (double)state.scale))
	{
		const df_explore_trip_label* labels = (const df_explore_trip_label*)state.trip_labels.p;
		for (size_t i = 0; i < state.trip_labels.count; ++i)
		{
			if (rect_contains(labels[i].bounds, (ld_point){x, y}))
			{
				return (df_explore_target){DF_EXPLORE_TARGET_TRIP, labels[i].trip, 0};
			}
		}
	}

	if (r == NULL || y >= r->bottom)
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	if (r->kind == DF_EXPLORE_ROW_TAIL)
	{
		return (df_explore_target){x < state.tail_toggle.right ? DF_EXPLORE_TARGET_TAIL_TOGGLE : DF_EXPLORE_TARGET_TAIL,
		                           0, 0};
	}
	if (r->kind == DF_EXPLORE_ROW_YEAR)
	{
		const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
		const df_array* chips = find_year_chips(r->year);
		if (chips != NULL)
		{
			const df_explore_year_chip* cp = (const df_explore_year_chip*)chips->p;
			for (size_t i = 0; i < chips->count; ++i)
			{
				if (rect_contains(cp[i].bounds, (ld_point){x, y - r->top}))
				{
					return (df_explore_target){DF_EXPLORE_TARGET_YEAR_PLACE, cp[i].year_place, 0};
				}
			}
		}
		for (uint32_t i = 0; i < (uint32_t)state.model->years.count; ++i)
		{
			if (yrs[i].year == r->year)
			{
				return (df_explore_target){DF_EXPLORE_TARGET_YEAR, i, 0};
			}
		}
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	if (r->kind != DF_EXPLORE_ROW_DAYS)
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	if (x >= state.lane_left - round_i32(6.0 * (double)state.scale))
	{
		const df_explore_timeline_span* piece = df_explore_timeline_span_at(&state.layout.trips, y);
		if (piece != NULL && x < state.lane_left + round_i32(14.0 * (double)state.scale))
		{
			return (df_explore_target){DF_EXPLORE_TARGET_TRIP, piece->index, 0};
		}
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	if (x < state.bars_left - state.pad / 2)
	{
		const df_explore_timeline_span* month = df_explore_timeline_span_at(&state.layout.months, y);
		return month != NULL ? (df_explore_target){DF_EXPLORE_TARGET_MONTH, month->index, 0}
		                     : (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	const df_explore_timeline_span* week = df_explore_timeline_span_at(&state.layout.weeks, y);
	return week != NULL ? (df_explore_target){DF_EXPLORE_TARGET_WEEK, week->index, 0}
	                    : (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
}

static df_explore_target calendar_target_at(ld_point loc)
{
	if (state.model == NULL || state.lens != DF_EXPLORE_LENS_CALENDAR)
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	if (rect_contains(state.calendar.fold, loc))
	{
		return (df_explore_target){loc.x < state.calendar.fold_toggle.right ? DF_EXPLORE_TARGET_TAIL_TOGGLE
		                                                                    : DF_EXPLORE_TARGET_TAIL,
		                           0, 0};
	}
	const ld_rect grid = state.calendar.grid;
	if (rect_is_empty(grid) || loc.x < grid.left || loc.x >= grid.right)
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	int32_t col = i32_clamp(mul_div_i32(loc.x - grid.left, DF_EXPLORE_CALENDAR_COLUMNS, grid.right - grid.left), 0,
	                        DF_EXPLORE_CALENDAR_COLUMNS - 1);
	while (col > 0 && calendar_column_left(col) > loc.x)
	{
		--col;
	}
	while (col + 1 < DF_EXPLORE_CALENDAR_COLUMNS && calendar_column_left(col + 1) <= loc.x)
	{
		++col;
	}
	if (rect_contains(state.calendar.months, loc) || rect_contains(state.calendar.marks, loc))
	{
		return (df_explore_target){DF_EXPLORE_TARGET_CALENDAR_COLUMN, (uint32_t)col, 0};
	}
	if (!rect_contains(grid, loc))
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	int32_t year = state.calendar.last_year;
	while (year > state.calendar.first_year && calendar_row_top(year - 1) <= loc.y)
	{
		--year;
	}
	uint32_t day = 0;
	if (!df_explore_column_day(year, col, &day) || day > state.model->today)
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	return (df_explore_target){DF_EXPLORE_TARGET_CALENDAR_DAY, day, 0};
}

static df_explore_target person_target_at(ld_point loc)
{
	if (state.model == NULL || state.person.len == 0)
	{
		return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	}
	if (rect_contains(state.person_pane.review, loc))
	{
		return (df_explore_target){DF_EXPLORE_TARGET_PERSON_REVIEW, 0, 0};
	}
	const df_explore_person_face_rect* frs = (const df_explore_person_face_rect*)state.person_pane.faces.p;
	for (size_t i = 0; i < state.person_pane.faces.count; ++i)
	{
		const ld_rect r = {frs[i].bounds.left, frs[i].bounds.top, frs[i].bounds.right,
		                   frs[i].bounds.bottom + state.person_pane.year_label_height};
		if (rect_contains(r, loc))
		{
			return (df_explore_target){DF_EXPLORE_TARGET_PERSON_YEAR, (uint32_t)frs[i].year, 0};
		}
	}
	const ld_rect* crects = (const ld_rect*)state.person_pane.companions.p;
	for (size_t i = 0; i < state.person_pane.companions.count; ++i)
	{
		if (rect_contains(crects[i], loc))
		{
			return (df_explore_target){DF_EXPLORE_TARGET_COMPANION, (uint32_t)i, 0};
		}
	}
	return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
}

static df_explore_target target_at(df_explore_pane pane, ld_point loc)
{
	switch (pane)
	{
	case DF_EXPLORE_PANE_GLOBE: return globe_target_at(loc);
	case DF_EXPLORE_PANE_CALENDAR: return calendar_target_at(loc);
	case DF_EXPLORE_PANE_TIMELINE: return timeline_target_at(loc);
	case DF_EXPLORE_PANE_PERSON: return person_target_at(loc);
	}
	return (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
}

static void clear_marks(void)
{
	df_array_clear(&state.cluster_marks);
	df_array_clear(&state.marked_days);
	state.marked_first_day = 0;
	state.marked_last_day = 0;
}

static int32_t cmp_u32(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t l = *(const uint32_t*)a;
	const uint32_t r = *(const uint32_t*)b;
	return l < r ? -1 : (l > r ? 1 : 0);
}

static void mark_days_slice(const uint32_t* days, size_t count)
{
	if (state.model == NULL)
	{
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const df_explore_counts dc = df_explore_model_day_counts(state.model, days[i]);
		if (!df_explore_counts_is_empty(&dc))
		{
			uint32_t* slot = (uint32_t*)df_array_push(&state.marked_days);
			if (slot != NULL)
			{
				*slot = days[i];
			}
		}
	}
	if (state.marked_days.count > 0)
	{
		(void)df_array_sort(&state.marked_days, cmp_u32, NULL);
		const uint32_t* p = (const uint32_t*)state.marked_days.p;
		state.marked_first_day = p[0];
		state.marked_last_day = p[state.marked_days.count - 1u];
	}
}

static void mark_from_time(uint32_t first_day, uint32_t last_day, const df_explore_place* place)
{
	if (!state.has_clusters || state.model == NULL || state.clusters_of != state.model)
	{
		return;
	}
	uint32_t country = DF_EXPLORE_NO_PLACE;
	uint32_t st = DF_EXPLORE_NO_PLACE;
	if (place != NULL)
	{
		const dd_string* places = (const dd_string*)state.model->places.p;
		for (uint32_t i = 0; i < (uint32_t)state.model->places.count; ++i)
		{
			if (df_text_ieq(places[i], place->country))
			{
				country = i;
			}
			if (place->level == DF_LOCATION_LEVEL_STATE && df_text_ieq(places[i], place->state))
			{
				st = i;
			}
		}
	}

	df_array_clear(&state.cluster_marks);
	for (size_t i = 0; i < state.clusters.clusters.count; ++i)
	{
		(void)df_array_push(&state.cluster_marks);
	}
	uint32_t* marks = (uint32_t*)state.cluster_marks.p;
	size_t begin = 0;
	size_t end = 0;
	df_explore_model_located_between(state.model, first_day, last_day, &begin, &end);

	const df_explore_located* located = (const df_explore_located*)state.model->located.p;
	const uint32_t* of_loc = (const uint32_t*)state.clusters.of_located.p;
	for (size_t i = begin; i < end; ++i)
	{
		if (place != NULL &&
		    (located[i].country != country || (place->level == DF_LOCATION_LEVEL_STATE && located[i].state != st)))
		{
			continue;
		}
		if (i < state.clusters.of_located.count)
		{
			++marks[of_loc[i]];
		}
	}
}

static void mark_from_cluster(uint32_t cluster)
{
	if (!state.has_clusters || state.model == NULL || state.clusters_of != state.model)
	{
		return;
	}
	const df_explore_located* located = (const df_explore_located*)state.model->located.p;
	const uint32_t* of_loc = (const uint32_t*)state.clusters.of_located.p;
	for (size_t i = 0; i < state.model->located.count && i < state.clusters.of_located.count; ++i)
	{
		if (of_loc[i] != cluster || located[i].day == 0)
		{
			continue;
		}
		const uint32_t* last = (const uint32_t*)df_array_last(&state.marked_days);
		if (last == NULL || *last != located[i].day)
		{
			uint32_t* slot = (uint32_t*)df_array_push(&state.marked_days);
			if (slot != NULL)
			{
				*slot = located[i].day;
			}
		}
	}
	if (state.marked_days.count > 0)
	{
		const uint32_t* p = (const uint32_t*)state.marked_days.p;
		state.marked_first_day = p[0];
		state.marked_last_day = p[state.marked_days.count - 1u];
	}
}

static void set_hover(df_explore_target target)
{
	if (df_explore_target_eq(target, state.hover))
	{
		return;
	}
	state.hover = target;
	state.tooltip_path = df_string_empty();
	state.hover_dwell_active = false;
	state.hover_turn_done = false;
	clear_marks();

	if (state.model != NULL)
	{
		switch (target.kind)
		{
		case DF_EXPLORE_TARGET_CLUSTER: mark_from_cluster(target.index); break;
		case DF_EXPLORE_TARGET_YEAR:
		{
			const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
			mark_from_time(yrs[target.index].first_day, yrs[target.index].last_day, NULL);
			break;
		}
		case DF_EXPLORE_TARGET_YEAR_PLACE:
		{
			const df_explore_year_place* yps = (const df_explore_year_place*)state.model->year_places.p;
			mark_from_time(df_explore_day(yps[target.index].year, 1, 1), df_explore_day(yps[target.index].year, 12, 31),
			               &yps[target.index].place);
			break;
		}
		case DF_EXPLORE_TARGET_MONTH:
		{
			const df_explore_month* ms = (const df_explore_month*)state.model->months.p;
			mark_from_time(ms[target.index].first_day, ms[target.index].last_day, NULL);
			break;
		}
		case DF_EXPLORE_TARGET_WEEK:
		{
			const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
			mark_from_time(ws[target.index].first_day, ws[target.index].last_day, NULL);
			break;
		}
		case DF_EXPLORE_TARGET_WEEKS:
		{
			const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
			mark_from_time(ws[target.other].first_day, ws[target.index].last_day, NULL);
			break;
		}
		case DF_EXPLORE_TARGET_TRIP:
		{
			const df_explore_trip* ts = (const df_explore_trip*)state.model->trips.p;
			mark_from_time(ts[target.index].first_day, ts[target.index].last_day, &ts[target.index].place);
			break;
		}
		case DF_EXPLORE_TARGET_TAIL:
		case DF_EXPLORE_TARGET_TAIL_TOGGLE:
			if (df_explore_model_has_tail(state.model))
			{
				mark_from_time(state.model->first_day, df_explore_day(state.model->tail_last_year, 12, 31), NULL);
			}
			break;
		case DF_EXPLORE_TARGET_CALENDAR_DAY: mark_days_slice(&target.index, 1); break;
		case DF_EXPLORE_TARGET_CALENDAR_COLUMN:
			for (int32_t yr = state.model->first_year; yr <= state.model->last_year; ++yr)
			{
				uint32_t day = 0;
				if (df_explore_column_day(yr, (int32_t)target.index, &day))
				{
					mark_days_slice(&day, 1);
				}
			}
			break;
		case DF_EXPLORE_TARGET_PERSON_YEAR:
		{
			const int32_t yr = (int32_t)target.index;
			const uint32_t d0 = df_explore_day(yr, 1, 1);
			const uint32_t d1 = df_explore_day(yr, 12, 31);
			for (uint32_t day = d0; day <= d1; ++day)
			{
				mark_days_slice(&day, 1);
			}
			break;
		}
		case DF_EXPLORE_TARGET_COMPANION:
			if (target.index < (uint32_t)state.model->companions.count)
			{
				const df_explore_companion* comps = (const df_explore_companion*)state.model->companions.p;
				mark_days_slice((const uint32_t*)comps[target.index].days.p, comps[target.index].days.count);
			}
			break;
		case DF_EXPLORE_TARGET_PERSON_REVIEW:
			for (uint32_t day = state.model->first_day; day <= state.model->today; ++day)
			{
				if (df_explore_model_day_suggested(state.model, day) > 0)
				{
					uint32_t* slot = (uint32_t*)df_array_push(&state.marked_days);
					if (slot != NULL)
					{
						*slot = day;
					}
				}
			}
			if (state.marked_days.count > 0)
			{
				const uint32_t* p = (const uint32_t*)state.marked_days.p;
				state.marked_first_day = p[0];
				state.marked_last_day = p[state.marked_days.count - 1u];
			}
			break;
		case DF_EXPLORE_TARGET_NONE: break;
		}
	}

	invalidate_canvas();
	ui_tooltip_refresh(&state.block.view, EXPLORE_CANVAS_ID);
	df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
}

static void open_search(const df_search* search)
{
	if (state.view_state == NULL)
	{
		return;
	}
	if (df_view_state_open(state.view_state, search, (dd_view_string){NULL, 0}))
	{
		state.view_state->view_mode = DF_VIEW_TYPE_ITEMS;
		df_frame_view_changed(DF_VIEW_TYPE_ITEMS);
	}
}

static void open_scoped_search(const df_search* base)
{
	const df_search search = df_explore_scoped_search(state.person, base);
	open_search(&search);
}

static void review_person(void)
{
	if (state.person.len == 0 || state.view_state == NULL)
	{
		return;
	}
	(void)df_text_copy(dd_slice_of(state.view_state->pending_faces_person,
	                               sizeof state.view_state->pending_faces_person),
	                   state.person);
	state.view_state->has_pending_faces_person = true;
	df_frame_invoke(DF_CMD_FACES);
	state.view_state->has_pending_faces_person = false;
}

static void open_target(df_explore_target target)
{
	if (state.model == NULL)
	{
		return;
	}

	switch (target.kind)
	{
	case DF_EXPLORE_TARGET_CLUSTER:
		if (state.has_clusters && target.index < (uint32_t)state.clusters.clusters.count)
		{
			const df_map_location_area area = cluster_area(target.index);
			const df_search base = df_map_area_search(&area);
			open_scoped_search(&base);
		}
		break;
	case DF_EXPLORE_TARGET_YEAR:
	{
		const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
		const df_search base = df_explore_year_search(yrs[target.index].year);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_YEAR_PLACE:
	{
		const df_explore_year_place* yps = (const df_explore_year_place*)state.model->year_places.p;
		const df_search base = df_explore_year_place_search(&yps[target.index]);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_MONTH:
	{
		const df_explore_month* ms = (const df_explore_month*)state.model->months.p;
		const df_search base = df_explore_month_search(&ms[target.index]);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_WEEK:
	{
		const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
		const df_search base = df_explore_days_search(ws[target.index].first_day, ws[target.index].last_day);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_WEEKS:
	{
		const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
		const df_search base = df_explore_days_search(ws[target.other].first_day, ws[target.index].last_day);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_TRIP:
	{
		const df_explore_trip* ts = (const df_explore_trip*)state.model->trips.p;
		const df_search base = df_explore_trip_search(&ts[target.index]);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_TAIL:
		if (df_explore_model_has_tail(state.model))
		{
			const df_search base = df_explore_tail_search(state.model);
			open_scoped_search(&base);
		}
		break;
	case DF_EXPLORE_TARGET_TAIL_TOGGLE: df_explore_unfold_tail(state.view_state, !state.tail_unfolded); break;
	case DF_EXPLORE_TARGET_CALENDAR_DAY:
	{
		const df_search base = df_explore_days_search(target.index, target.index);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_CALENDAR_COLUMN:
	{
		const df_search base = df_explore_column_search((int32_t)target.index);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_PERSON_YEAR:
	{
		const df_search base = df_explore_year_search((int32_t)target.index);
		open_scoped_search(&base);
		break;
	}
	case DF_EXPLORE_TARGET_COMPANION:
		if (target.index < (uint32_t)state.model->companions.count)
		{
			const df_explore_companion* comps = (const df_explore_companion*)state.model->companions.p;
			const df_search search = df_explore_companion_search(state.person, &comps[target.index]);
			open_search(&search);
		}
		break;
	case DF_EXPLORE_TARGET_PERSON_REVIEW: review_person(); break;
	case DF_EXPLORE_TARGET_NONE: break;
	}
}

/* ---- Tooltips, links and snapshot ---------------------------------------------------------------------------- */

static size_t collect_keyboard_links(df_explore_link* out, size_t cap)
{
	size_t n = 0;
	if (state.model == NULL || cap == 0)
	{
		return 0;
	}
	if (state.person.len > 0)
	{
		if (!rect_is_empty(state.person_pane.review) && n < cap)
		{
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_PERSON_REVIEW, 0, 0}, state.person_pane.review};
		}
		const df_explore_person_face_rect* frs = (const df_explore_person_face_rect*)state.person_pane.faces.p;
		for (size_t i = 0; i < state.person_pane.faces.count && n < cap; ++i)
		{
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_PERSON_YEAR, (uint32_t)frs[i].year, 0}, frs[i].bounds};
		}
		const ld_rect* crects = (const ld_rect*)state.person_pane.companions.p;
		for (size_t i = 0; i < state.person_pane.companions.count && n < cap; ++i)
		{
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_COMPANION, (uint32_t)i, 0}, crects[i]};
		}
	}
	else if (state.lens == DF_EXPLORE_LENS_CALENDAR)
	{
		const int32_t tick = round_i32(6.0 * (double)state.scale);
		const df_explore_column* cols = (const df_explore_column*)state.columns.p;
		for (int32_t col = 0; col < (int32_t)state.columns.count && n < cap; ++col)
		{
			if (!df_explore_column_comes_back(&cols[col]))
			{
				continue;
			}
			const int32_t x = (calendar_column_left(col) + calendar_column_left(col + 1)) / 2;
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_CALENDAR_COLUMN, (uint32_t)col, 0},
			                             {x - tick / 2, state.calendar.marks.top + 2, x + tick / 2 + 1,
			                              state.calendar.marks.top + 2 + tick}};
		}
	}

	const ld_point offset = timeline_offset();
	bool tail_added = false;
	const df_explore_trip_label* labels = (const df_explore_trip_label*)state.trip_labels.p;
	for (size_t i = 0; i < state.trip_labels.count && n < cap; ++i)
	{
		if (!tail_added && !rect_is_empty(state.tail_text) && labels[i].bounds.top >= state.tail_text.top)
		{
			if (n < cap)
			{
				out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_TAIL_TOGGLE, 0, 0},
				                             rect_offset(state.tail_toggle, offset.x, offset.y)};
			}
			if (n < cap)
			{
				out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_TAIL, 0, 0},
				                             rect_offset(state.tail_text, offset.x, offset.y)};
			}
			tail_added = true;
		}
		if (n < cap)
		{
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_TRIP, labels[i].trip, 0},
			                             rect_offset(labels[i].bounds, offset.x, offset.y)};
		}
	}
	if (!tail_added && !rect_is_empty(state.tail_text))
	{
		if (n < cap)
		{
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_TAIL_TOGGLE, 0, 0},
			                             rect_offset(state.tail_toggle, offset.x, offset.y)};
		}
		if (n < cap)
		{
			out[n++] = (df_explore_link){{DF_EXPLORE_TARGET_TAIL, 0, 0},
			                             rect_offset(state.tail_text, offset.x, offset.y)};
		}
	}
	return n;
}

static dd_string link_name(df_explore_target target, dd_slice_u8 out)
{
	if (state.model == NULL)
	{
		return df_string_empty();
	}
	switch (target.kind)
	{
	case DF_EXPLORE_TARGET_TRIP:
		if (target.index < (uint32_t)state.model->trips.count)
		{
			const df_explore_trip* ts = (const df_explore_trip*)state.model->trips.p;
			return df_text_copy(out, df_text_of(
										 dd_view_of(ts[target.index].place.name, sizeof ts[target.index].place.name)));
		}
		return df_string_empty();
	case DF_EXPLORE_TARGET_TAIL:
		return df_explore_model_has_tail(state.model) ? tail_label(state.model, out) : df_string_empty();
	case DF_EXPLORE_TARGET_TAIL_TOGGLE:
		return df_text_copy(out, df_tt(state.tail_unfolded ? DF_T_EXPLORE_FOLD_YEARS : DF_T_EXPLORE_SHOW_YEARS));
	case DF_EXPLORE_TARGET_CALENDAR_COLUMN:
		if (target.index < (uint32_t)state.columns.count)
		{
			const df_explore_column* cols = (const df_explore_column*)state.columns.p;
			return format_column((int32_t)target.index, &cols[target.index], out);
		}
		return df_string_empty();
	case DF_EXPLORE_TARGET_PERSON_YEAR:
	{
		const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
		for (size_t i = 0; i < state.model->years.count; ++i)
		{
			if (yrs[i].year == (int32_t)target.index)
			{
				uint8_t cbuf[64];
				const dd_string cstr = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT,
				                                        (int64_t)df_explore_counts_total(&yrs[i].counts), 0,
				                                        dd_slice_of(cbuf, sizeof cbuf));
				const int n = snprintf((char*)out.p, out.len, "%d \xC2\xB7 %.*s", yrs[i].year, (int)cstr.len,
				                       (const char*)cstr.p);
				return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
			}
		}
		return df_string_empty();
	}
	case DF_EXPLORE_TARGET_COMPANION:
		if (target.index < (uint32_t)state.model->companions.count)
		{
			const df_explore_companion* comps = (const df_explore_companion*)state.model->companions.p;
			uint8_t cbuf[64];
			const dd_string cstr = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)comps[target.index].items, 0,
			                                        dd_slice_of(cbuf, sizeof cbuf));
			const int n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s", (int)comps[target.index].name.len,
			                       (const char*)comps[target.index].name.p, (int)cstr.len, (const char*)cstr.p);
			return n > 0 ? dd_string_make(out.p, (size_t)n < out.len ? (size_t)n : out.len - 1) : df_string_empty();
		}
		return df_string_empty();
	case DF_EXPLORE_TARGET_PERSON_REVIEW:
		return df_text_copy(out, df_text_of(
									 dd_view_of(state.person_pane.review_text, sizeof state.person_pane.review_text)));
	case DF_EXPLORE_TARGET_NONE:
	case DF_EXPLORE_TARGET_CLUSTER:
	case DF_EXPLORE_TARGET_YEAR:
	case DF_EXPLORE_TARGET_YEAR_PLACE:
	case DF_EXPLORE_TARGET_MONTH:
	case DF_EXPLORE_TARGET_WEEK:
	case DF_EXPLORE_TARGET_WEEKS:
	case DF_EXPLORE_TARGET_CALENDAR_DAY: return df_string_empty();
	}
	return df_string_empty();
}

static bool tooltip_text(uint8_t* title_buf, dd_slice_u8 detail_buf, dd_string* picture)
{
	*picture = df_string_empty();
	if (state.model == NULL || state.turning || state.choosing_weeks || df_explore_target_is_none(state.hover))
	{
		return false;
	}

	uint8_t tbuf[EXPLORE_TOOLTIP_CAP];
	uint8_t dbuf[EXPLORE_TOOLTIP_CAP];
	dd_string title = df_string_empty();
	dd_string detail = df_string_empty();

	if (state.hover.kind == DF_EXPLORE_TARGET_CLUSTER && state.has_clusters &&
	    state.hover.index < (uint32_t)state.clusters.clusters.count)
	{
		resolve_cluster(state.hover.index);
		const df_explore_cluster* cs = (const df_explore_cluster*)state.clusters.clusters.p;
		const df_explore_cluster* c = &cs[state.hover.index];
		*picture = c->representative.path;
		const df_map_location_area area = cluster_area(state.hover.index);
		const dd_string area_name = df_text_of(dd_view_of(area.name, sizeof area.name));
		const bool named = area_name.len > 0 && df_gps_is_valid(area.place_position);
		title = named ? df_format_plural_named(DF_P_EXPLORE_ITEMS_THERE_FMT, area_name, c->count, 0, 0,
		                                       dd_slice_of(tbuf, sizeof tbuf))
		              : df_format_plural(DF_P_MAP_ITEMS_HERE_FMT, (int64_t)c->count, 0, dd_slice_of(tbuf, sizeof tbuf));

		uint8_t rbuf[64];
		uint8_t pbuf[64];
		const dd_string dist = df_format_distance_km(df_map_location_area_search_radius_km(&area),
		                                             dd_slice_of(rbuf, sizeof rbuf));
		const dd_string loc_str = named ? area_name : df_gps_str(area.position, dd_slice_of(pbuf, sizeof pbuf));
		detail = df_format2(df_tt(DF_T_SEARCH_WITHIN_FMT), dist, loc_str, dd_slice_of(dbuf, sizeof dbuf));
		if (c->first_day != 0)
		{
			const int32_t first = df_explore_date(c->first_day).year;
			const int32_t last = df_explore_date(c->last_day).year;
			char from[16], to[16], span[128];
			(void)snprintf(from, sizeof from, "%d", first);
			(void)snprintf(to, sizeof to, "%d", last);
			const dd_slice_u8 buf = dd_slice_of(span, sizeof span);
			const dd_string taken = first == last
			                            ? df_format1(df_tt(DF_T_EXPLORE_TAKEN_IN_FMT), df_cs(from), buf)
			                            : df_format2(df_tt(DF_T_EXPLORE_TAKEN_FMT), df_cs(from), df_cs(to), buf);
			df_text_append(dd_slice_of(dbuf, sizeof dbuf), df_cs("\n"));
			detail = df_text_append(dd_slice_of(dbuf, sizeof dbuf), taken);
		}
	}
	else if (state.hover.kind == DF_EXPLORE_TARGET_TAIL_TOGGLE)
	{
		title = df_text_copy(dd_slice_of(tbuf, sizeof tbuf),
		                     df_tt(state.tail_unfolded ? DF_T_EXPLORE_FOLD_YEARS : DF_T_EXPLORE_SHOW_YEARS));
		detail = tail_label(state.model, dd_slice_of(dbuf, sizeof dbuf));
	}
	else if (state.hover.kind == DF_EXPLORE_TARGET_CALENDAR_COLUMN && state.hover.index < (uint32_t)state.columns.count)
	{
		const df_explore_column* cols = (const df_explore_column*)state.columns.p;
		title = format_date_col((int32_t)state.hover.index, dd_slice_of(tbuf, sizeof tbuf));
		detail = format_column((int32_t)state.hover.index, &cols[state.hover.index], dd_slice_of(dbuf, sizeof dbuf));
		*picture = cols[state.hover.index].representative.path;
	}
	else if (state.hover.kind == DF_EXPLORE_TARGET_COMPANION &&
	         state.hover.index < (uint32_t)state.model->companions.count)
	{
		const df_explore_companion* comps = (const df_explore_companion*)state.model->companions.p;
		title = df_text_copy(dd_slice_of(tbuf, sizeof tbuf), comps[state.hover.index].name);
		detail = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)comps[state.hover.index].items, 0,
		                          dd_slice_of(dbuf, sizeof dbuf));
	}
	else
	{
		df_explore_counts counts = {0, 0, 0};
		uint32_t suggested = 0;
		uint32_t first_day = 0;
		uint32_t last_day = 0;
		switch (state.hover.kind)
		{
		case DF_EXPLORE_TARGET_TAIL:
			title = format_years(state.model->tail_last_year, state.model->first_year, dd_slice_of(tbuf, sizeof tbuf));
			counts = state.model->tail;
			*picture = state.model->tail_picture.path;
			suggested = df_explore_model_span_suggested(state.model, state.model->first_day,
			                                            df_explore_day(state.model->tail_last_year, 12, 31));
			break;
		case DF_EXPLORE_TARGET_CALENDAR_DAY:
			title = format_day(state.hover.index, true, dd_slice_of(tbuf, sizeof tbuf));
			counts = df_explore_model_day_counts(state.model, state.hover.index);
			*picture = df_explore_model_day_picture(state.model, state.hover.index).path;
			break;
		case DF_EXPLORE_TARGET_YEAR:
		{
			const df_explore_year* yrs = (const df_explore_year*)state.model->years.p;
			const int yn = snprintf((char*)tbuf, sizeof tbuf, "%d", yrs[state.hover.index].year);
			title = yn > 0 ? dd_string_make(tbuf, (size_t)yn) : df_string_empty();
			counts = yrs[state.hover.index].counts;
			*picture = yrs[state.hover.index].representative.path;
			suggested = yrs[state.hover.index].suggested;
			break;
		}
		case DF_EXPLORE_TARGET_YEAR_PLACE:
		{
			const df_explore_year_place* yps = (const df_explore_year_place*)state.model->year_places.p;
			const int yn = snprintf((char*)tbuf, sizeof tbuf, "%s, %d", yps[state.hover.index].place.name,
			                        yps[state.hover.index].year);
			*picture = yps[state.hover.index].representative.path;
			title = yn > 0 ? dd_string_make(tbuf, (size_t)yn) : df_string_empty();
			detail = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)yps[state.hover.index].count, 0,
			                          dd_slice_of(dbuf, sizeof dbuf));
			break;
		}
		case DF_EXPLORE_TARGET_MONTH:
		{
			const df_explore_month* ms = (const df_explore_month*)state.model->months.p;
			title = format_month_year(ms[state.hover.index].year, ms[state.hover.index].month,
			                          dd_slice_of(tbuf, sizeof tbuf));
			counts = ms[state.hover.index].counts;
			*picture = ms[state.hover.index].representative.path;
			suggested = ms[state.hover.index].suggested;
			break;
		}
		case DF_EXPLORE_TARGET_WEEK:
		{
			const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
			first_day = ws[state.hover.index].first_day;
			last_day = ws[state.hover.index].last_day;
			title = format_days(first_day, last_day, dd_slice_of(tbuf, sizeof tbuf));
			counts = ws[state.hover.index].counts;
			*picture = ws[state.hover.index].representative.path;
			suggested = ws[state.hover.index].suggested;
			break;
		}
		case DF_EXPLORE_TARGET_WEEKS:
		{
			const df_explore_week* ws = (const df_explore_week*)state.model->weeks.p;
			first_day = ws[state.hover.other].first_day;
			last_day = ws[state.hover.index].last_day;
			df_explore_representative best = {0};
			for (size_t i = state.hover.index; i <= state.hover.other; ++i)
			{
				df_explore_representative_consider(&best, ws[i].representative.path, ws[i].representative.rank);
			}
			*picture = best.path;
			title = format_days(first_day, last_day, dd_slice_of(tbuf, sizeof tbuf));
			counts = df_explore_model_span_counts(state.model, first_day, last_day);
			suggested = df_explore_model_span_suggested(state.model, first_day, last_day);
			break;
		}
		case DF_EXPLORE_TARGET_TRIP:
		{
			const df_explore_trip* ts = (const df_explore_trip*)state.model->trips.p;
			*picture = ts[state.hover.index].representative.path;
			title = df_text_copy(dd_slice_of(tbuf, sizeof tbuf),
			                     df_text_of(dd_view_of(ts[state.hover.index].place.name,
			                                           sizeof ts[state.hover.index].place.name)));
			detail = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)ts[state.hover.index].count, 0,
			                          dd_slice_of(dbuf, sizeof dbuf));
			break;
		}
		case DF_EXPLORE_TARGET_PERSON_YEAR:
		{
			const int32_t year = (int32_t)state.hover.index;
			if (year >= state.model->first_year && year <= state.model->last_year)
			{
				const df_explore_year* years = (const df_explore_year*)state.model->years.p;
				*picture = years[state.model->last_year - year].representative.path;
			}
			first_day = df_explore_day(year, 1, 1);
			last_day = df_explore_day(year, 12, 31);
			title = format_years(year, year, dd_slice_of(tbuf, sizeof tbuf));
			counts = df_explore_model_span_counts(state.model, first_day, last_day);
			suggested = df_explore_model_span_suggested(state.model, first_day, last_day);
			break;
		}
		case DF_EXPLORE_TARGET_NONE:
		case DF_EXPLORE_TARGET_CLUSTER:
		case DF_EXPLORE_TARGET_TAIL_TOGGLE:
		case DF_EXPLORE_TARGET_CALENDAR_COLUMN:
		case DF_EXPLORE_TARGET_COMPANION:
		case DF_EXPLORE_TARGET_PERSON_REVIEW: return false;
		}

		if (detail.len == 0)
		{
			const uint32_t tot = df_explore_counts_total(&counts);
			detail = tot > 0 || suggested > 0
			             ? item_count_text(tot, suggested, dd_slice_of(dbuf, sizeof dbuf))
			             : df_text_copy(dd_slice_of(dbuf, sizeof dbuf), df_tt(DF_T_EXPLORE_NONE_TAKEN));
		}
	}

	(void)df_text_copy(dd_slice_of(title_buf, EXPLORE_TOOLTIP_CAP), title);
	(void)df_text_copy(detail_buf, detail);
	static const df_text_id hints[] = {
		[DF_EXPLORE_TARGET_TAIL] = DF_T_EXPLORE_CLICK_YEARS,
		[DF_EXPLORE_TARGET_CALENDAR_DAY] = DF_T_EXPLORE_CLICK_DAY,
		[DF_EXPLORE_TARGET_CALENDAR_COLUMN] = DF_T_EXPLORE_CLICK_DATE,
		[DF_EXPLORE_TARGET_YEAR] = DF_T_EXPLORE_CLICK_YEAR,
		[DF_EXPLORE_TARGET_PERSON_YEAR] = DF_T_EXPLORE_CLICK_YEAR,
		[DF_EXPLORE_TARGET_YEAR_PLACE] = DF_T_EXPLORE_CLICK_PLACE_YEAR,
		[DF_EXPLORE_TARGET_MONTH] = DF_T_EXPLORE_CLICK_MONTH,
		[DF_EXPLORE_TARGET_WEEK] = DF_T_EXPLORE_CLICK_WEEK,
		[DF_EXPLORE_TARGET_WEEKS] = DF_T_EXPLORE_CLICK_WEEKS,
		[DF_EXPLORE_TARGET_TRIP] = DF_T_EXPLORE_CLICK_TRIP,
	};
	const size_t kind = (size_t)state.hover.kind;
	if (kind < sizeof hints / sizeof hints[0] && hints[kind] && !dd_string_eq(detail, df_tt(DF_T_EXPLORE_NONE_TAKEN)))
	{
		if (detail.len) df_text_append(detail_buf, df_cs("\n"));
		df_text_append(detail_buf, df_tt(hints[kind]));
	}
	return title.len > 0;
}

static uint32_t answer_tooltip(ui_reply* reply)
{
	uint8_t title[EXPLORE_TOOLTIP_CAP];
	uint8_t dbuf[EXPLORE_TOOLTIP_CAP];
	if (!tooltip_text(title, dd_slice_of(dbuf, sizeof dbuf), &state.tooltip_path))
	{
		return UI_DEFAULT;
	}
	(void)ui_reply_text(reply, df_text_of(dd_view_of(title, sizeof title)));
	const dd_string detail = df_text_of(dd_view_of(dbuf, sizeof dbuf));
	if (detail.len > 0)
	{
		(void)ui_reply_detail(reply, detail);
	}
	if (state.tooltip_path.len != 0)
	{
		if (state.thumbnails.count > state.visible_thumbnails + EXPLORE_MAX_SPARE_THUMBNAILS)
		{
			prepare_thumbnails();
		}
		df_explore_thumbnail* t = request_thumbnail(state.tooltip_path);
		if (ensure_thumbnail_texture(t))
		{
			ui_reply_picture(reply, t->texture, (ld_size){t->surface->pixels.width, t->surface->pixels.height});
		}
	}
	return UI_ANSWERED;
}

static const df_explore_link* keyboard_links(void)
{
	const size_t capacity = state.trip_labels.count + state.columns.count + state.person_pane.faces.count +
	                        state.person_pane.companions.count + 3;
	const dd_status status = df_array_reserve(&state.links, capacity);
	if (status != DD_OK)
	{
		df_log(df_cs("Explore links"), dd_status_name(status));
		df_array_clear(&state.links);
		state.navigating_links = false;
		return NULL;
	}
	df_explore_link* links = (df_explore_link*)state.links.p;
	state.links.count = collect_keyboard_links(links, capacity);
	if (state.link_index >= state.links.count)
	{
		state.navigating_links = false;
	}
	return links;
}

static uint32_t answer_snapshot(ui_reply* reply)
{
	const df_explore_link* links = keyboard_links();
	for (size_t i = 0; i < state.links.count; ++i)
	{
		uint8_t nbuf[DF_LINE_CAP];
		const dd_string name = link_name(links[i].target, dd_slice_of(nbuf, sizeof nbuf));
		if (name.len == 0)
		{
			continue;
		}
		ui_access_node node;
		memset(&node, 0, sizeof node);
		node.key = ((uint64_t)links[i].target.kind << 32) | (uint64_t)links[i].target.index;
		node.state = UI_STATE_FOCUSABLE;
		if (state.navigating_links && state.link_index == i)
		{
			node.state |= UI_STATE_FOCUSED;
		}
		node.name = name;
		node.bounds = dip_rect(links[i].bounds, state.scale);
		node.role = UI_ROLE_LINK;
		node.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &node);
	}
	return UI_ANSWERED;
}

/* ---- Keyboard & pointer input -------------------------------------------------------------------------------- */

static void keyboard_to_calendar(uint32_t day)
{
	if (state.model == NULL || rect_is_empty(state.calendar.grid))
	{
		return;
	}
	const uint32_t first = df_explore_day(state.calendar.first_year, 1, 1);
	state.keyboard_day = day < first ? first : (day > state.model->today ? state.model->today : day);
	state.keyboard_pane = DF_EXPLORE_PANE_CALENDAR;
	state.keyboard_used = true;
	state.hover_pane = DF_EXPLORE_PANE_CALENDAR;
	set_hover((df_explore_target){DF_EXPLORE_TARGET_CALENDAR_DAY, state.keyboard_day, 0});
	invalidate_canvas();
}

static void keyboard_to_timeline(uint32_t day)
{
	state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
	set_hover((df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0});
	if (state.model == NULL || state.layout.weeks.count == 0)
	{
		state.keyboard_used = false;
		return;
	}
	const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
	const df_explore_week* weeks = (const df_explore_week*)state.model->weeks.p;
	size_t idx = state.layout.weeks.count - 1u;
	for (size_t i = 0; i < state.layout.weeks.count; ++i)
	{
		if (weeks[wspans[i].index].first_day <= day)
		{
			idx = i;
			break;
		}
	}
	state.keyboard_week = (uint32_t)idx;
	state.keyboard_used = true;
	scroll_to_week(wspans[idx].index);
	invalidate_canvas();
}

static bool calendar_key_down(uint16_t key)
{
	const txt_day taken = df_explore_date(state.keyboard_day);
	const int32_t column = df_explore_column_of(taken.month, taken.day);
	uint32_t to = 0;
	bool has_to = false;

	if (key == UI_KEY_ENTER || key == UI_KEY_SPACE)
	{
		open_target((df_explore_target){DF_EXPLORE_TARGET_CALENDAR_DAY, state.keyboard_day, 0});
		return true;
	}
	if (key == UI_KEY_LEFT)
	{
		for (int32_t c = column - 1; c >= 0; --c)
		{
			uint32_t d = 0;
			if (df_explore_column_day(taken.year, c, &d) && d <= state.model->today)
			{
				to = d;
				has_to = true;
				break;
			}
		}
	}
	else if (key == UI_KEY_RIGHT)
	{
		for (int32_t c = column + 1; c < DF_EXPLORE_CALENDAR_COLUMNS; ++c)
		{
			uint32_t d = 0;
			if (df_explore_column_day(taken.year, c, &d) && d <= state.model->today)
			{
				to = d;
				has_to = true;
				break;
			}
		}
		if (!has_to)
		{
			keyboard_to_timeline(state.keyboard_day);
			return true;
		}
	}
	else if (key == UI_KEY_HOME)
	{
		for (int32_t c = 0; c < DF_EXPLORE_CALENDAR_COLUMNS; ++c)
		{
			uint32_t d = 0;
			if (df_explore_column_day(taken.year, c, &d) && d <= state.model->today)
			{
				to = d;
				has_to = true;
				break;
			}
		}
	}
	else if (key == UI_KEY_END)
	{
		for (int32_t c = DF_EXPLORE_CALENDAR_COLUMNS - 1; c >= 0; --c)
		{
			uint32_t d = 0;
			if (df_explore_column_day(taken.year, c, &d) && d <= state.model->today)
			{
				to = d;
				has_to = true;
				break;
			}
		}
	}
	else if (key == UI_KEY_UP || key == UI_KEY_DOWN)
	{
		const int32_t step = key == UI_KEY_UP ? 1 : -1;
		for (int32_t yr = taken.year + step;
		     !has_to && yr >= state.calendar.first_year && yr <= state.calendar.last_year; yr += step)
		{
			uint32_t d = 0;
			if (df_explore_column_day(yr, column, &d) && d <= state.model->today)
			{
				to = d;
				has_to = true;
			}
		}
	}
	else
	{
		return false;
	}

	if (has_to)
	{
		keyboard_to_calendar(to);
	}
	return true;
}

static bool cancel_pointer(void)
{
	if (!state.pointer_down && !state.turning && !state.choosing_weeks && !state.scroll_dragging)
	{
		return false;
	}
	if (state.turning)
	{
		state.view = state.drag_start_view;
		state.view_is_user_set = state.drag_start_view_is_user_set;
		state.globe_invalid = true;
	}
	state.turning = false;
	state.grabbed = df_gps_empty();
	state.pointer_down = false;
	state.pointer_moved = false;
	state.scroll_dragging = false;
	state.choosing_weeks = false;
	state.pressed = (df_explore_target){0};
	set_hover((df_explore_target){0});
	invalidate_canvas();
	return true;
}

static bool link_key_down(uint16_t key, uint16_t mods)
{
	const df_explore_link* links = keyboard_links();
	const size_t n = state.links.count;
	if (n == 0)
	{
		return false;
	}
	if (key == UI_KEY_TAB)
	{
		if (state.navigating_links)
		{
			state.navigating_links = false;
			set_hover((df_explore_target){0});
			invalidate_canvas();
			return (mods & UI_MOD_SHIFT) != 0;
		}
		if ((mods & UI_MOD_SHIFT) != 0)
		{
			return false;
		}
		state.navigating_links = true;
		state.link_index = 0;
	}
	else if (!state.navigating_links)
	{
		return false;
	}
	else if (key == UI_KEY_ENTER || key == UI_KEY_SPACE)
	{
		open_target(links[state.link_index].target);
		return true;
	}
	else if (key == UI_KEY_HOME)
	{
		state.link_index = 0;
	}
	else if (key == UI_KEY_END)
	{
		state.link_index = n - 1;
	}
	else if (key == UI_KEY_LEFT || key == UI_KEY_UP)
	{
		state.link_index = state.link_index == 0 ? n - 1 : state.link_index - 1;
	}
	else if (key == UI_KEY_RIGHT || key == UI_KEY_DOWN)
	{
		state.link_index = (state.link_index + 1) % n;
	}
	else
	{
		return false;
	}
	const df_explore_link link = links[state.link_index];
	if (link.target.kind == DF_EXPLORE_TARGET_TRIP || link.target.kind == DF_EXPLORE_TARGET_TAIL ||
	    link.target.kind == DF_EXPLORE_TARGET_TAIL_TOGGLE)
	{
		const int32_t top = state.timeline_content.top + state.layout.year_height;
		if (link.bounds.top < top)
		{
			set_scroll_y(state.scroll_y + link.bounds.top - top);
		}
		else if (link.bounds.bottom > state.timeline_content.bottom)
		{
			set_scroll_y(state.scroll_y + link.bounds.bottom - state.timeline_content.bottom);
		}
	}
	state.hover_pane = pane_at((ld_point){link.bounds.left, link.bounds.top});
	set_hover(link.target);
	invalidate_canvas();
	return true;
}

static bool handle_key_down(uint16_t key, uint16_t mods)
{
	if ((mods & (UI_MOD_CTRL | UI_MOD_ALT)) != 0)
	{
		return false;
	}
	if (key == UI_KEY_ESCAPE && cancel_pointer())
	{
		return true;
	}
	if (key == UI_KEY_TAB || state.navigating_links)
	{
		return link_key_down(key, mods);
	}
	const bool globe_shown = state.lens == DF_EXPLORE_LENS_PLACES && state.person.len == 0;
	if (globe_shown && (key == UI_KEY_EQUALS || key == UI_KEY_ADD))
	{
		df_explore_step_globe_zoom(1);
		return true;
	}
	if (globe_shown && (key == UI_KEY_MINUS || key == UI_KEY_SUBTRACT))
	{
		df_explore_step_globe_zoom(-1);
		return true;
	}
	if (state.model == NULL)
	{
		return false;
	}

	const bool calendar_shown = state.person.len == 0 && state.lens == DF_EXPLORE_LENS_CALENDAR &&
	                            !rect_is_empty(state.calendar.grid);
	if (calendar_shown && state.keyboard_used && state.keyboard_pane == DF_EXPLORE_PANE_CALENDAR)
	{
		return calendar_key_down(key);
	}
	if (calendar_shown && (key == UI_KEY_LEFT || (!state.keyboard_used && key == UI_KEY_RIGHT)))
	{
		uint32_t day = state.model->today;
		if (state.keyboard_used && state.keyboard_week < (uint32_t)state.layout.weeks.count)
		{
			const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
			const df_explore_week* weeks = (const df_explore_week*)state.model->weeks.p;
			day = weeks[wspans[state.keyboard_week].index].last_day;
		}
		else
		{
			(void)df_explore_timeline_day_near(&state.layout, state.scroll_y + state.layout.year_height, &day);
		}
		keyboard_to_calendar(day);
		return true;
	}

	if (state.layout.weeks.count == 0)
	{
		return false;
	}
	const int32_t last = (int32_t)state.layout.weeks.count - 1;
	const int32_t page = i32_max(1, (state.timeline_content.bottom - state.timeline_content.top) /
	                                        i32_max(1, state.layout.day_height * 7) -
	                                    2);
	const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;

	if (key == UI_KEY_ENTER || key == UI_KEY_SPACE)
	{
		if (!state.keyboard_used)
		{
			return false;
		}
		const uint32_t idx = state.keyboard_week < (uint32_t)last ? state.keyboard_week : (uint32_t)last;
		open_target((df_explore_target){DF_EXPLORE_TARGET_WEEK, wspans[idx].index, 0});
		return true;
	}

	int32_t step = 0;
	if (key == UI_KEY_UP)
	{
		step = -1;
	}
	else if (key == UI_KEY_DOWN)
	{
		step = 1;
	}
	else if (key == UI_KEY_PAGE_UP)
	{
		step = -page;
	}
	else if (key == UI_KEY_PAGE_DOWN)
	{
		step = page;
	}
	else if (key != UI_KEY_HOME && key != UI_KEY_END)
	{
		return false;
	}

	int32_t week = (int32_t)state.keyboard_week + step;
	if (!state.keyboard_used)
	{
		const int32_t top = state.scroll_y + state.layout.year_height;
		week = last;
		for (int32_t i = 0; i <= last; ++i)
		{
			if (wspans[i].top >= top)
			{
				week = i;
				break;
			}
		}
	}
	if (key == UI_KEY_HOME)
	{
		week = 0;
	}
	else if (key == UI_KEY_END)
	{
		week = last;
	}

	state.keyboard_week = (uint32_t)i32_clamp(week, 0, last);
	state.keyboard_used = true;
	state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
	scroll_to_week(wspans[state.keyboard_week].index);
	invalidate_canvas();
	return true;
}

static void choose_weeks_at(ld_point loc)
{
	const int32_t zone = round_i32(28.0 * (double)state.scale);
	const int64_t now = now_ms();
	if (now - state.weeks_scroll_last_ms >= 30)
	{
		int32_t step = 0;
		if (loc.y < state.timeline_content.top + zone)
		{
			step = -round_i32(8.0 * (double)state.scale);
		}
		else if (loc.y > state.timeline_content.bottom - zone)
		{
			step = round_i32(8.0 * (double)state.scale);
		}
		if (step != 0)
		{
			state.weeks_scroll_last_ms = now;
			set_scroll_y(state.scroll_y + step);
		}
	}

	const int32_t y = loc.y - timeline_offset().y;
	const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
	const df_explore_timeline_span* nearest = NULL;
	int32_t nearest_dist = INT32_MAX;
	for (size_t i = 0; i < state.layout.weeks.count; ++i)
	{
		const int32_t d = y < wspans[i].top ? wspans[i].top - y
		                                    : (y >= wspans[i].bottom ? y - wspans[i].bottom + 1 : 0);
		if (d < nearest_dist)
		{
			nearest = &wspans[i];
			nearest_dist = d;
		}
		if (d == 0)
		{
			break;
		}
	}
	if (nearest == NULL)
	{
		return;
	}
	state.choosing_weeks = true;
	state.weeks_end = nearest->index;
	const uint32_t newer = state.weeks_anchor < state.weeks_end ? state.weeks_anchor : state.weeks_end;
	const uint32_t older = state.weeks_anchor > state.weeks_end ? state.weeks_anchor : state.weeks_end;
	set_hover((df_explore_target){DF_EXPLORE_TARGET_WEEKS, newer, older});
}

static df_explore_pane pane_at(ld_point loc)
{
	if (rect_contains(state.globe_bounds, loc))
	{
		if (state.person.len > 0)
		{
			return DF_EXPLORE_PANE_PERSON;
		}
		return state.lens == DF_EXPLORE_LENS_CALENDAR ? DF_EXPLORE_PANE_CALENDAR : DF_EXPLORE_PANE_GLOBE;
	}
	return DF_EXPLORE_PANE_TIMELINE;
}

static void handle_pointer(const ui_input* in)
{
	if (in->kind == UI_IN_CAPTURE_LOST)
	{
		(void)cancel_pointer();
		return;
	}
	const float s = state.scale > 0.0f ? state.scale : 1.0f;
	const ld_point loc = {round_i32((double)in->at.x * (double)s), round_i32((double)in->at.y * (double)s)};

	if (in->kind == UI_IN_POINTER_LEAVE)
	{
		if (!state.turning && !state.choosing_weeks && !state.scroll_dragging)
		{
			set_hover((df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0});
		}
		return;
	}

	if (in->kind == UI_IN_WHEEL)
	{
		if (rect_contains(state.globe_bounds, loc))
		{
			if (state.lens == DF_EXPLORE_LENS_PLACES && state.person.len == 0)
			{
				zoom_globe(pow(EXPLORE_ZOOM_PER_NOTCH, (double)in->delta.y / 2.0), true, loc);
				state.hover_pane = DF_EXPLORE_PANE_GLOBE;
				set_hover(globe_target_at(loc));
			}
		}
		else if (rect_contains(state.timeline_bounds, loc))
		{
			set_scroll_y(state.scroll_y + round_i32((double)in->delta.y * 40.0 * (double)s));
			state.hover_pane = DF_EXPLORE_PANE_TIMELINE;
			set_hover(timeline_target_at(loc));
		}
		return;
	}

	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
	{
		state.navigating_links = false;
		state.pointer_down = true;
		state.pointer_moved = false;
		state.press_start_loc = loc;
		state.last_pointer_loc = loc;
		state.keyboard_used = false;
		state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
		state.hover_dwell_active = false;

		if (rect_contains(state.scroll_bounds, loc) && state.scroll_max_y > 0)
		{
			state.scroll_dragging = true;
			state.scroll_grab_y = loc.y;
			state.scroll_grab_offset = state.scroll_y;
			const int32_t th = i32_max(1, state.scroll_track_bounds.bottom - state.scroll_track_bounds.top);
			const df_explore_trip_label* last_tl = (const df_explore_trip_label*)df_array_last(&state.trip_labels);
			const int32_t content_h = i32_max(1, i32_max(state.layout.height,
			                                             last_tl != NULL ? last_tl->bounds.bottom : 0));
			const int32_t view_h = state.timeline_content.bottom - state.timeline_content.top;
			set_scroll_y(mul_div_i32(loc.y - state.scroll_track_bounds.top, content_h, th) - view_h / 2);
			return;
		}

		const df_explore_pane p = pane_at(loc);
		if (p == DF_EXPLORE_PANE_GLOBE)
		{
			stop_turn();
			state.pressed = globe_target_at(loc);
			state.drag_start_view = state.view;
			state.drag_start_view_is_user_set = state.view_is_user_set;
			const df_globe_projection sphere = current_projection();
			if (!df_globe_projection_unproject(&sphere, loc, &state.grabbed))
			{
				state.grabbed = df_gps_empty();
			}
			state.turning = true;
		}
		else if (p == DF_EXPLORE_PANE_CALENDAR || p == DF_EXPLORE_PANE_PERSON)
		{
			state.pressed = target_at(p, loc);
		}
		else
		{
			state.pressed = timeline_target_at(loc);
			state.choosing_weeks = false;
			if (state.pressed.kind == DF_EXPLORE_TARGET_WEEK)
			{
				state.weeks_anchor = state.weeks_end = state.pressed.index;
			}
		}
		return;
	}

	if (in->kind == UI_IN_POINTER_MOVE)
	{
		state.last_pointer_loc = loc;
		if (state.scroll_dragging)
		{
			const int32_t th = i32_max(1, state.scroll_track_bounds.bottom - state.scroll_track_bounds.top);
			const df_explore_trip_label* last_tl = (const df_explore_trip_label*)df_array_last(&state.trip_labels);
			const int32_t content_h = i32_max(1, i32_max(state.layout.height,
			                                             last_tl != NULL ? last_tl->bounds.bottom : 0));
			const int32_t view_h = state.timeline_content.bottom - state.timeline_content.top;
			set_scroll_y(mul_div_i32(loc.y - state.scroll_track_bounds.top, content_h, th) - view_h / 2);
			return;
		}

		if (state.pointer_down)
		{
			const int32_t drag_px = round_i32(4.0 * (double)s);
			if (abs(loc.x - state.press_start_loc.x) >= drag_px || abs(loc.y - state.press_start_loc.y) >= drag_px)
			{
				state.pointer_moved = true;
			}
			if (!state.pointer_moved)
			{
				return;
			}
			if (state.turning)
			{
				set_hover((df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0});
				const df_globe_projection sphere = current_projection();
				df_gps turned = df_gps_empty();
				bool has_turned = false;
				if (df_gps_is_valid(state.grabbed))
				{
					double ux = (double)(loc.x - sphere.center.x) / sphere.radius;
					double uy = (double)(sphere.center.y - loc.y) / sphere.radius;
					const double len = sqrt(ux * ux + uy * uy);
					if (len > 0.999)
					{
						ux *= 0.999 / len;
						uy *= 0.999 / len;
					}
					has_turned = df_globe_view_placing(state.grabbed, ux, uy, state.view, &turned);
				}
				else
				{
					const double deg = df_rad2deg(1.0 / sphere.radius);
					turned = df_gps_make(f64_clamp(state.drag_start_view.latitude +
					                                   (double)(loc.y - state.press_start_loc.y) * deg,
					                               -90.0, 90.0),
					                     df_globe_wrap_longitude(state.drag_start_view.longitude -
					                                             (double)(loc.x - state.press_start_loc.x) * deg));
					has_turned = true;
				}
				if (has_turned && !df_gps_equal(turned, state.view))
				{
					state.view = turned;
					state.view_is_user_set = true;
					state.globe_invalid = true;
					invalidate_canvas();
				}
			}
			else if (state.pressed.kind == DF_EXPLORE_TARGET_WEEK || state.choosing_weeks)
			{
				state.weeks_loc = loc;
				choose_weeks_at(loc);
			}
			return;
		}

		const df_explore_pane p = pane_at(loc);
		state.hover_pane = p;
		set_hover(target_at(p, loc));

		if (!state.hover_dwell_active || abs(loc.x - state.hover_dwell_loc.x) > 4 ||
		    abs(loc.y - state.hover_dwell_loc.y) > 4)
		{
			state.hover_dwell_loc = loc;
			state.hover_dwell_since_ms = now_ms();
			state.hover_dwell_active = true;
		}
		state.block.canvas.cursor = !df_explore_target_is_none(state.hover)
		                                ? UI_CURSOR_LINK
		                                : (p == DF_EXPLORE_PANE_GLOBE ? UI_CURSOR_GRAB : UI_CURSOR_ARROW);
		return;
	}

	if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
	{
		if (state.scroll_dragging)
		{
			state.scroll_dragging = false;
			state.pointer_down = false;
			return;
		}
		if (!state.pointer_down)
		{
			return;
		}
		state.pointer_down = false;
		const bool moved = state.pointer_moved;
		const df_explore_target pressed = state.pressed;
		state.pressed = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};

		if (state.turning)
		{
			state.turning = false;
			state.grabbed = df_gps_empty();
			if (moved)
			{
				publish_globe_turn();
			}
			if (!moved && pressed.kind == DF_EXPLORE_TARGET_CLUSTER &&
			    df_explore_target_eq(globe_target_at(loc), pressed))
			{
				open_target(pressed);
			}
			else
			{
				state.hover_pane = DF_EXPLORE_PANE_GLOBE;
				set_hover(globe_target_at(loc));
			}
		}
		else if (state.choosing_weeks)
		{
			state.choosing_weeks = false;
			const uint32_t newer = state.weeks_anchor < state.weeks_end ? state.weeks_anchor : state.weeks_end;
			const uint32_t older = state.weeks_anchor > state.weeks_end ? state.weeks_anchor : state.weeks_end;
			open_target(newer == older ? (df_explore_target){DF_EXPLORE_TARGET_WEEK, newer, 0}
			                           : (df_explore_target){DF_EXPLORE_TARGET_WEEKS, newer, older});
		}
		else if (!moved && !df_explore_target_is_none(pressed) &&
		         df_explore_target_eq(target_at(pane_at(loc), loc), pressed))
		{
			open_target(pressed);
		}

		if (state.arrived != NULL)
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
			invalidate_canvas();
		}
	}
}

/* ---- View callback and ops ----------------------------------------------------------------------------------- */

static ui_view* explore_view_block(void)
{
	ensure_initialized();
	return &state.block.view;
}

static uint32_t explore_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;

	if (e->type == UI_EV_POSTED && e->in.posted.token == DF_POST_TOKEN_CALL)
	{
		df_async_deliver(e->in.posted.payload);
		return UI_DONE;
	}
	if (e->type == UI_EV_TIMER && e->id == EXPLORE_TIMER_TICK)
	{
		if (state.animating_turn && !step_turn())
		{
			(void)ui_view_timer(&state.block.view, EXPLORE_TIMER_TICK, EXPLORE_TICK_MS);
		}
		if (state.view_state != NULL)
		{
			df_explore_tick_model(state.view_state);
		}
		if (state.lens == DF_EXPLORE_LENS_PLACES && state.person.len == 0 && !state.hover_turn_done &&
		    !df_explore_target_is_none(state.hover) && state.hover.kind != DF_EXPLORE_TARGET_CLUSTER &&
		    state.cluster_marks.count > 0 && state.hover_dwell_active && df_setting()->show_help_tooltips &&
		    now_ms() - state.hover_dwell_since_ms >= (int64_t)DF_BUBBLE_DELAY_HELP_MS)
		{
			state.hover_turn_done = true;
			show_marked_places();
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_RESIZED)
	{
		const float s = state.scale > 0.0f ? state.scale : 1.0f;
		state.extent = (ld_size){round_i32((double)e->in.size.width * (double)s),
		                         round_i32((double)e->in.size.height * (double)s)};
		return UI_DONE;
	}
	if (e->type == UI_EV_SCALE)
	{
		state.scale = (float)e->in.number;
		return UI_DONE;
	}
	if (e->type == UI_EV_THEME)
	{
		state.calendar_invalid = true;
		invalidate_canvas();
		return UI_DONE;
	}
	if (e->id == EXPLORE_CANVAS_ID)
	{
		if (e->type == UI_EV_PAINT)
		{
			const ui_paint_event* p = &e->in.paint;
			state.scale = p->scale > 0.0f ? p->scale : 1.0f;
			state.extent = (ld_size){p->pixels.right - p->pixels.left, p->pixels.bottom - p->pixels.top};
			layout_all(p->text, p->scratch);

			if (state.person.len > 0)
			{
				render_person(p);
			}
			else if (state.lens == DF_EXPLORE_LENS_CALENDAR)
			{
				render_calendar(p);
			}
			else
			{
				render_globe(p);
			}
			render_timeline(p);
			if (state.navigating_links)
			{
				const df_explore_link* links = keyboard_links();
				if (state.navigating_links)
				{
					const ld_rect b = links[state.link_index].bounds;
					const draw_color focus = draw_color_from_color32(state.theme.accent);
					draw_list_fill_border(p->rec, b, rect_inflate(b, 2, 2), focus, focus);
				}
			}
			draw_list_fill_rect(p->rec,
			                    (ld_rect){state.timeline_bounds.left, state.timeline_bounds.top,
			                              state.timeline_bounds.left + 1, state.timeline_bounds.bottom},
			                    (draw_color){0.0f, 0.0f, 0.0f, 0.35f});
			return UI_DONE;
		}
		if (e->type == UI_EV_POINTER)
		{
			if (e->id == 0)
			{
				return UI_DEFAULT;
			}
			handle_pointer(&e->in.input);
			return UI_DONE;
		}
		if (e->type == UI_EV_KEY && e->in.input.kind == UI_IN_KEY_DOWN)
		{
			if (e->in.input.key == UI_KEY_TAB && (e->in.input.mods & (UI_MOD_CTRL | UI_MOD_ALT)) == 0)
			{
				if (handle_key_down(UI_KEY_TAB, e->in.input.mods))
				{
					return UI_DONE;
				}
				/* UI_CANVAS_KEYS bypasses the window's normal Tab traversal. */
				const bool back = (e->in.input.mods & UI_MOD_SHIFT) != 0;
				ui_window* w = view->window;
				ui_view* next = w != NULL ? ui_window_view(w, back ? DF_SLOT_TITLE : DF_SLOT_STATUS) : NULL;
				if (next != NULL)
				{
					ui_window_set_focus(w, next);
					return UI_DONE;
				}
				return UI_DEFAULT;
			}
			return handle_key_down(e->in.input.key, e->in.input.mods) ? UI_DONE : df_frame_common_event(view, e, reply);
		}
		if (e->type == UI_EV_FOCUS && e->in.value == 0)
		{
			state.navigating_links = false;
			invalidate_canvas();
		}
		if (e->type == UI_Q_TOOLTIP)
		{
			return answer_tooltip(reply);
		}
		if (e->type == UI_Q_SNAPSHOT)
		{
			return answer_snapshot(reply);
		}
	}
	return df_frame_common_event(view, e, reply);
}

static void update_status(void)
{
	if (state.model == NULL)
	{
		(void)df_text_copy(dd_slice_of(state.status_buf, sizeof state.status_buf), df_tt(DF_T_EXPLORE_READING));
		return;
	}
	if (df_explore_model_is_empty(state.model))
	{
		if (state.person.len == 0)
		{
			(void)df_text_copy(dd_slice_of(state.status_buf, sizeof state.status_buf), df_tt(DF_T_EXPLORE_EMPTY));
		}
		else
		{
			(void)df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, 0, 0,
			                       dd_slice_of(state.status_buf, sizeof state.status_buf));
		}
		return;
	}
	(void)df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)df_explore_counts_total(&state.model->total), 0,
	                       dd_slice_of(state.status_buf, sizeof state.status_buf));
	if (state.model->first_year != 0)
	{
		uint8_t ybuf[64];
		const dd_string ystr = format_years(state.model->last_year, state.model->first_year,
		                                    dd_slice_of(ybuf, sizeof ybuf));
		(void)df_text_append(dd_slice_of(state.status_buf, sizeof state.status_buf), df_cs(" \xC2\xB7 "));
		(void)df_text_append(dd_slice_of(state.status_buf, sizeof state.status_buf), ystr);
	}
	if (state.model->trips.count > 0)
	{
		uint8_t tbuf[64];
		const dd_string tstr = df_format_plural(DF_P_EXPLORE_TRIPS_FMT, (int64_t)state.model->trips.count, 0,
		                                        dd_slice_of(tbuf, sizeof tbuf));
		(void)df_text_append(dd_slice_of(state.status_buf, sizeof state.status_buf), df_cs(" \xC2\xB7 "));
		(void)df_text_append(dd_slice_of(state.status_buf, sizeof state.status_buf), tstr);
	}
}

static void scope_to(df_view_state* s, dd_string person)
{
	state.view_state = s;
	if (dd_string_eq(person, state.person))
	{
		return;
	}
	if (state.person.len == 0 && state.model != NULL)
	{
		df_explore_timeline_left left = {0, 0, state.tail_unfolded};
		if (state.scroll_y > 0)
		{
			uint32_t day = 0;
			int32_t top = 0;
			if (df_explore_timeline_day_near(&state.layout, state.scroll_y + state.layout.year_height, &day) &&
			    df_explore_timeline_top_of(&state.layout, day, &top))
			{
				left.day = day;
				left.below_top = top - state.scroll_y;
			}
		}
		state.collection_left = left;
		state.has_collection_left = true;
	}

	(void)cancel_pointer();
	state.navigating_links = false;
	state.person = df_intern(person);
	(void)df_text_copy(dd_slice_of(state.person_buf, sizeof state.person_buf), state.person);
	state.has_stand_at = false;
	state.tail_unfolded = false;

	if (state.person.len == 0 && state.has_collection_left)
	{
		state.tail_unfolded = state.collection_left.tail_unfolded;
		if (state.collection_left.day != 0)
		{
			state.has_stand_at = true;
			state.stand_day = state.collection_left.day;
			state.stand_below_top = state.collection_left.below_top;
		}
	}

	++state.model_generation;
	df_explore_model_release(state.model);
	state.model = NULL;
	df_explore_model_release(state.arrived);
	state.arrived = NULL;
	state.stale = true;
	df_array_clear(&state.layout.rows);
	df_array_clear(&state.layout.months);
	df_array_clear(&state.layout.weeks);
	df_array_clear(&state.layout.trips);
	state.layout.height = 0;
	df_explore_clusters_free(&state.clusters);
	df_explore_clusters_init(&state.clusters);
	state.has_clusters = false;
	df_explore_model_release(state.clusters_of);
	state.clusters_of = NULL;
	df_array_clear(&state.cluster_vectors);
	state.cluster_level_asked = -1;
	df_array_clear(&state.cluster_areas);
	df_array_clear(&state.cluster_areas_asked);
	clear_face_tiles();
	state.hover = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.pressed = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.choosing_weeks = false;
	state.keyboard_used = false;
	state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
	clear_marks();
	state.calendar_invalid = true;
	state.scroll_y = 0;
	update_status();
	if (is_explore_active())
	{
		request_model();
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT |
	                         DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_TOOLTIP);
}

static void explore_activate(df_view_state* s, ld_size extent)
{
	ensure_initialized();
	state.view_state = s;
	state.extent = extent;
	state.block.canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_KEYS |
	                           UI_CANVAS_SNAPSHOT;

	if (!df_globe_renderer_is_ready(&state.globe))
	{
		const df_image* world = df_globe_load_world_map();
		df_globe_renderer_set_source(&state.globe, world);
		df_image_release(world);
	}

	if (s != NULL)
	{
		const df_history_entry* entry = NULL;
		if (df_history_state_entry_at(&s->history, 0, &entry) && entry != NULL && entry->view == DF_VIEW_TYPE_EXPLORE)
		{
			scope_to(s, df_explore_person_of(&entry->search));
		}
	}

	if (state.stale || (state.model == NULL && state.arrived == NULL))
	{
		request_model();
	}
	if (state.person.len > 0 && state.model != NULL && state.face_tiles_of != state.model)
	{
		request_face_tiles();
	}
	follow_globe_turns();
	state.globe_invalid = true;
	update_status();
	if (ui_view_shown(&state.block.view))
	{
		(void)ui_view_timer(&state.block.view, EXPLORE_TIMER_TICK, EXPLORE_TICK_MS);
	}
}

static void explore_deactivate(df_view_state* s)
{
	(void)s;
	(void)cancel_pointer();
	state.navigating_links = false;
	state.has_show_day = false;
	stop_turn();
	if (state.tiles_inited)
	{
		df_map_tile_cache_clear(&state.tiles);
	}
	free_graphics_resources();
	clear_thumbnails();
	clear_face_tiles();
	state.calendar_invalid = true;
	state.hover = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.pressed = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.choosing_weeks = false;
	state.scroll_dragging = false;
	state.grabbed = df_gps_empty();
	clear_marks();
}

static void explore_refresh(df_view_state* s)
{
	state.view_state = s;
	request_model();
}

static void explore_items_changed(df_view_state* s, bool path_changed)
{
	(void)path_changed;
	df_explore_collection_changed(s);
}

static void explore_display_changed(df_view_state* s)
{
	(void)s;
	df_array_clear(&state.cluster_areas);
	df_array_clear(&state.cluster_areas_asked);
}

static void explore_exit(df_view_state* s)
{
	if (s != NULL)
	{
		s->view_mode = DF_VIEW_TYPE_ITEMS;
	}
	df_frame_view_changed(DF_VIEW_TYPE_ITEMS);
}

static dd_string explore_title(df_view_state* s)
{
	(void)s;
	const dd_string exp = df_tt(DF_T_COMMAND_EXPLORE);
	if (state.person.len == 0)
	{
		const int n = snprintf(state.title_buf, sizeof state.title_buf, "Diffractor: %.*s", (int)exp.len,
		                       (const char*)exp.p);
		return n > 0 ? df_text_of(dd_view_of(state.title_buf, sizeof state.title_buf)) : exp;
	}
	const int n = snprintf(state.title_buf, sizeof state.title_buf, "Diffractor: %.*s \xC2\xB7 %.*s", (int)exp.len,
	                       (const char*)exp.p, (int)state.person.len, (const char*)state.person.p);
	return n > 0 ? df_text_of(dd_view_of(state.title_buf, sizeof state.title_buf)) : exp;
}

static dd_string explore_status(df_view_state* s)
{
	(void)s;
	return df_text_of(dd_view_of(state.status_buf, sizeof state.status_buf));
}

static const df_view_bars* explore_bars(df_view_state* s)
{
	(void)s;
	state.bars_cache = df_task_view_bars((df_bar_entry_view){NULL, 0});
	if (state.person.len == 0)
	{
		state.bars_cache.bottom_leading[0] = df_bar_cmd(DF_CMD_EXPLORE_PLACES);
		state.bars_cache.bottom_leading[1] = df_bar_cmd(DF_CMD_EXPLORE_CALENDAR);
		state.bars_cache.bottom_leading[2] = df_bar_cmd(DF_CMD_VIEW_ZOOM_OUT);
		state.bars_cache.bottom_leading[3] = df_bar_cmd(DF_CMD_VIEW_ZOOM_IN);
		state.bars_cache.bottom_leading_count = 4;
	}
	return &state.bars_cache;
}

static bool explore_key_down(df_view_state* s, uint16_t key, uint16_t mods)
{
	state.view_state = s;
	return handle_key_down(key, mods);
}

const df_view_ops df_view_explore_ops = {
	.type = DF_VIEW_TYPE_EXPLORE,
	.view = explore_view_block,
	.fn = explore_fn,
	.activate = explore_activate,
	.deactivate = explore_deactivate,
	.refresh = explore_refresh,
	.items_changed = explore_items_changed,
	.display_changed = explore_display_changed,
	.exit = explore_exit,
	.title = explore_title,
	.status = explore_status,
	.bars = explore_bars,
	.key_down = explore_key_down,
};

/* ---- Public entry points ------------------------------------------------------------------------------------- */

void df_explore_open(df_view_state* s)
{
	ensure_initialized();
	scope_to(s, df_string_empty());
	if (s != NULL)
	{
		df_view_state_open_in_history(s, DF_VIEW_TYPE_EXPLORE, NULL);
	}
}

void df_explore_show_item(df_view_state* s, dd_string path)
{
	ensure_initialized();
	state.view_state = s;
	if (s == NULL || s->item_index == NULL)
	{
		return;
	}
	df_index_file file;
	if (!df_index_state_find_item(s->item_index, path, &file) || file.ft == NULL)
	{
		return;
	}
	const df_item_metadata* md = file.has_metadata ? &file.metadata : NULL;
	state.has_show_day = false;
	if (md != NULL && df_gps_is_valid(md->coordinate))
	{
		df_explore_show_lens(s, DF_EXPLORE_LENS_PLACES);
		stop_turn();
		state.view = md->coordinate;
		state.view_is_user_set = true;
		if (rect_is_empty(state.globe_bounds))
		{
			state.zoom = 32.0;
		}
		else
		{
			const double fit = globe_radius() / state.zoom > 1.0 ? globe_radius() / state.zoom : 1.0;
			const double max_z = 256.0 * pow(2.0, (double)DF_GLOBE_MAX_TILE_LEVEL) / (2.0 * DF_GLOBE_PI) / fit;
			const double max_zoom = max_z > 1.0 ? max_z : 1.0;
			const double bw = (double)(state.globe_bounds.right - state.globe_bounds.left);
			state.zoom = f64_clamp(bw / 400.0 * 6371.0 / fit, 1.0, max_zoom);
		}
		state.globe_invalid = true;
		state.cluster_level_asked = -1;
		publish_globe_turn();
	}

	const df_date_term_keys keys = df_date_term_keys_of(DF_DATE_PARTS_ORIGINAL, &file, md);
	if (keys.original > 0)
	{
		state.has_show_day = true;
		state.show_day = txt_date_to_days((txt_date){(uint64_t)keys.original});
	}

	df_explore_open(s);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
	invalidate_canvas();
}

void df_explore_open_person(df_view_state* s, dd_string person)
{
	if (person.len == 0)
	{
		return;
	}
	ensure_initialized();
	scope_to(s, person);
	if (s != NULL)
	{
		const df_search ps = df_explore_person_search(state.person, false);
		df_view_state_open_in_history(s, DF_VIEW_TYPE_EXPLORE, &ps);
	}
}

dd_string df_explore_person(void)
{
	return state.person;
}

void df_explore_collection_changed(df_view_state* s)
{
	ensure_initialized();
	state.view_state = s;
	state.stale = true;
	if (!is_explore_active())
	{
		return;
	}
	state.model_due = true;
	df_explore_tick_model(s);
}

void df_explore_faces_changed(df_view_state* s)
{
	if (state.person.len > 0)
	{
		df_explore_collection_changed(s);
	}
}

void df_explore_tick_model(df_view_state* s)
{
	state.view_state = s;
	if (state.cluster_retry_ms != 0 && is_explore_active() && state.lens == DF_EXPLORE_LENS_PLACES)
	{
		request_clusters();
	}
	if (state.choosing_weeks)
	{
		choose_weeks_at(state.weeks_loc);
	}
	if (state.tiles_waiting && now_ms() - state.globe_rendered_ms >= 100)
	{
		state.tiles_waiting = false;
		invalidate_canvas();
	}
	if (!state.model_due || state.building || now_ms() - state.model_requested_ms < 1000)
	{
		return;
	}
	if (!is_explore_active())
	{
		state.model_due = false;
		return;
	}
	request_model();
}

df_explore_lens df_explore_current_lens(void)
{
	if (!state.initialized)
	{
		return df_setting()->explore.calendar ? DF_EXPLORE_LENS_CALENDAR : DF_EXPLORE_LENS_PLACES;
	}
	return state.lens;
}

void df_explore_show_lens(df_view_state* s, df_explore_lens lens)
{
	ensure_initialized();
	state.view_state = s;
	if (state.lens == lens)
	{
		return;
	}
	(void)cancel_pointer();
	state.navigating_links = false;
	state.lens = lens;
	df_setting()->explore.calendar = lens == DF_EXPLORE_LENS_CALENDAR;
	stop_turn();
	state.hover = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.pressed = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.turning = false;
	state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
	clear_marks();
	state.globe_invalid = true;
	state.calendar_invalid = true;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_CONTROLLER |
	                         DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_OPTIONS_SAVE);
	invalidate_canvas();
}

bool df_explore_tail_unfolded(void)
{
	return state.tail_unfolded;
}

void df_explore_unfold_tail(df_view_state* s, bool unfolded)
{
	ensure_initialized();
	state.view_state = s;
	if (state.tail_unfolded == unfolded)
	{
		return;
	}
	state.tail_unfolded = unfolded;
	state.hover = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	state.pressed = (df_explore_target){DF_EXPLORE_TARGET_NONE, 0, 0};
	if (state.keyboard_pane == DF_EXPLORE_PANE_CALENDAR)
	{
		state.keyboard_pane = DF_EXPLORE_PANE_TIMELINE;
	}
	clear_marks();
	state.calendar_invalid = true;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_TOOLTIP);
	invalidate_canvas();
}

void df_explore_step_globe_zoom(int32_t direction)
{
	ensure_initialized();
	zoom_globe(pow(EXPLORE_ZOOM_PER_NOTCH, (double)(2 * direction)), false, (ld_point){0, 0});
}

const df_explore_model* df_explore_current_model(void)
{
	return state.model;
}

const df_explore_timeline_layout* df_explore_timeline(void)
{
	return &state.layout;
}

const df_array* df_explore_calendar_columns_now(void)
{
	return &state.columns;
}

int32_t df_explore_calendar_first_year(void)
{
	if (state.model == NULL || state.person.len != 0)
	{
		return 0;
	}
	return state.tail_unfolded ? state.model->first_year : df_explore_model_busy_first_year(state.model);
}

df_gps df_explore_globe_view(void)
{
	return state.view;
}

double df_explore_globe_zoom(void)
{
	return state.zoom;
}

int32_t df_explore_timeline_scroll(void)
{
	return state.scroll_y;
}

uint32_t df_explore_calendar_layouts_for_tests(void)
{
	return state.calendar_layouts;
}

void df_explore_layout_for_tests(void)
{
	ensure_initialized();
	if (state.extent.width <= 0 || state.extent.height <= 0)
	{
		return;
	}
	draw_text_host thost = draw_test_host();
	draw_text_cache_config cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.fonts = 32;
	cfg.entries = 256;
	cfg.arena_bytes = 65536;
	cfg.scratch_glyphs = 1024;
	cfg.scratch_lines = 128;
	draw_text_cache* tc = NULL;
	if (draw_text_cache_create(&thost, &cfg, df_alloc(), &tc) == DD_OK && tc != NULL)
	{
		uint8_t scratch_buf[8192];
		dd_arena scratch;
		dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 16384);
		layout_all(tc, &scratch);
		dd_arena_free(&scratch);
		draw_text_cache_destroy(tc, df_alloc());
	}
}

void df_explore_model_arrived_for_tests(const df_explore_model* model)
{
	ensure_initialized();
	df_explore_model_release(state.arrived);
	state.arrived = df_explore_model_retain(model);
	adopt_arrived_model();
	df_explore_layout_for_tests();
}

void df_explore_queue_model_for_tests(const df_explore_model* model)
{
	ensure_initialized();
	df_explore_model_release(state.arrived);
	state.arrived = df_explore_model_retain(model);
}

ld_rect df_explore_keyboard_bounds_for_tests(void)
{
	if (!state.keyboard_used || state.keyboard_pane != DF_EXPLORE_PANE_TIMELINE || state.model == NULL ||
	    state.keyboard_week >= (uint32_t)state.layout.weeks.count)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	const df_explore_timeline_span* wspans = (const df_explore_timeline_span*)state.layout.weeks.p;
	const df_explore_timeline_span* sp = &wspans[state.keyboard_week];
	const int32_t top = state.timeline_bounds.top + sp->top - state.scroll_y;
	const int32_t bottom = state.timeline_bounds.top + sp->bottom - state.scroll_y;
	return (ld_rect){state.timeline_bounds.left, top, state.timeline_bounds.right, bottom};
}

ld_rect df_explore_timeline_bounds_for_tests(void)
{
	return state.timeline_bounds;
}

df_explore_target df_explore_target_at_for_tests(ld_point loc)
{
	return target_at(pane_at(loc), loc);
}

void df_explore_hover_for_tests(ld_point loc)
{
	set_hover(target_at(pane_at(loc), loc));
}

df_explore_target df_explore_hovered_for_tests(void)
{
	return state.hover;
}

dd_string df_explore_tooltip_detail_for_tests(dd_slice_u8 buf)
{
	uint8_t title[EXPLORE_TOOLTIP_CAP];
	dd_string picture;
	return tooltip_text(title, buf, &picture) ? df_text_of(dd_slice_u8_view(buf)) : df_string_empty();
}

dd_string df_explore_tooltip_picture_for_tests(void)
{
	uint8_t title[EXPLORE_TOOLTIP_CAP];
	uint8_t detail[EXPLORE_TOOLTIP_CAP];
	dd_string picture;
	(void)tooltip_text(title, dd_slice_of(detail, sizeof detail), &picture);
	return picture;
}

bool df_explore_has_tooltip_for_tests(void)
{
	if (state.model == NULL)
	{
		return false;
	}
	return state.hover.kind == DF_EXPLORE_TARGET_YEAR || state.hover.kind == DF_EXPLORE_TARGET_YEAR_PLACE ||
	       state.hover.kind == DF_EXPLORE_TARGET_MONTH || state.hover.kind == DF_EXPLORE_TARGET_WEEK ||
	       state.hover.kind == DF_EXPLORE_TARGET_WEEKS || state.hover.kind == DF_EXPLORE_TARGET_TRIP ||
	       state.hover.kind == DF_EXPLORE_TARGET_TAIL || state.hover.kind == DF_EXPLORE_TARGET_CALENDAR_DAY;
}

void df_explore_tick_hover_turn_for_tests(int64_t elapsed_ms)
{
	if (state.lens == DF_EXPLORE_LENS_PLACES && state.person.len == 0 && !state.hover_turn_done &&
	    !df_explore_target_is_none(state.hover) && state.hover.kind != DF_EXPLORE_TARGET_CLUSTER &&
	    state.cluster_marks.count > 0 && df_setting()->show_help_tooltips &&
	    elapsed_ms >= (int64_t)DF_BUBBLE_DELAY_HELP_MS)
	{
		state.hover_turn_done = true;
		show_marked_places();
		if (state.animating_turn)
		{
			state.view = state.turn_to;
			state.animating_turn = false;
		}
	}
}

ld_rect df_explore_link_bounds_for_tests(df_explore_target target)
{
	const df_explore_link* links = keyboard_links();
	for (size_t i = 0; i < state.links.count; ++i)
	{
		if (df_explore_target_eq(links[i].target, target))
		{
			return links[i].bounds;
		}
	}
	return (ld_rect){0, 0, 0, 0};
}

dd_string df_explore_link_name_for_tests(df_explore_target target, dd_slice_u8 buf)
{
	return link_name(target, buf);
}

void df_explore_click_for_tests(df_view_state* s, ld_point loc)
{
	state.view_state = s;
	const df_explore_target target = target_at(pane_at(loc), loc);
	open_target(target);
}

void df_explore_wheel_for_tests(ld_point loc, float delta_y)
{
	ensure_initialized();
	if (rect_contains(state.timeline_bounds, loc))
	{
		set_scroll_y(state.scroll_y +
		             round_i32((double)delta_y * 40.0 * (double)(state.scale > 0.0f ? state.scale : 1.0f)));
		state.hover_pane = DF_EXPLORE_PANE_TIMELINE;
		set_hover(timeline_target_at(loc));
	}
}

void df_explore_paint_minimap_for_tests(const ui_paint_event* p)
{
	ensure_initialized();
	render_minimap(p);
}

void df_explore_reset(void)
{
	if (!state.initialized)
	{
		return;
	}
	stop_turn();
	df_explore_model_release(state.model);
	state.model = NULL;
	df_explore_model_release(state.arrived);
	state.arrived = NULL;
	df_explore_model_release(state.clusters_of);
	state.clusters_of = NULL;
	df_explore_clusters_free(&state.clusters);
	df_explore_timeline_layout_free(&state.layout);
	df_array_free(&state.cluster_vectors);
	df_array_free(&state.cluster_areas);
	df_array_free(&state.cluster_areas_asked);
	df_array_free(&state.trip_labels);
	clear_year_chips();
	df_array_free(&state.year_chips);
	df_array_free(&state.columns);
	df_array_free(&state.mark_labels);
	df_array_free(&state.person_pane.faces);
	df_array_free(&state.person_pane.companions);
	clear_face_tiles();
	df_array_free(&state.face_tiles);
	df_array_free(&state.cluster_marks);
	df_array_free(&state.marked_days);
	clear_thumbnails();
	df_array_free(&state.thumbnails);
	df_array_free(&state.links);
	free_graphics_resources();
	if (state.globe_pixels != NULL)
	{
		dd_free(df_alloc(), state.globe_pixels, state.globe_pixels_size);
	}
	if (state.calendar_pixels != NULL)
	{
		dd_free(df_alloc(), state.calendar_pixels, state.calendar_pixels_size);
	}
	df_globe_renderer_free(&state.globe);
	if (state.tiles_inited)
	{
		df_map_tile_cache_free(&state.tiles);
	}
	memset(&state, 0, sizeof state);
	state.block.view.def = explore_def;
	state.block.view.count = (uint32_t)(sizeof explore_def / sizeof explore_def[0]);
	state.block.view.size = (uint32_t)sizeof(df_explore_view_block);
	state.block.view.name = df_cs("explore");
}
