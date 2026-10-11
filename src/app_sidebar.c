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

#include "app_sidebar.h"

#include "app.h"
#include "app_colors.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_resources.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_util.h"
#include "files.h"
#include "ui_elements.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/theme.h"
#include "model.h"
#include "model_explore.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "model_location.h"
#include "model_property.h"
#include "model_search.h"
#include "render_globe.h"
#include "ui_plasma.h"
#include "ui_view.h"
#include "view_faces.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Constants & IDs ----------------------------------------------------------------------------------------- */

enum
{
	ID_SIDE_SCROLL = 1,
	ID_SIDE_COL,
	ID_SIDE_INDEXING,
	ID_SIDE_PIE,
	ID_SIDE_GLOBE,
	ID_SIDE_HISTORY,
	ID_SIDE_FACE_ROW_OFF,
	ID_SIDE_FACE_SWITCH,
	ID_SIDE_FACE_BTN,
	ID_SIDE_FACE_INDEXING,
	ID_SIDE_FACE_ROW,
	ID_SIDE_LINK_FAV_TAGS,
	ID_SIDE_LINK_EDIT_TAGS,
	ID_SIDE_LINK_CUSTOMISE,
	ID_SIDE_HEAD
};

enum
{
	SIDE_SEARCHES,
	SIDE_DRIVES,
	SIDE_RATINGS,
	SIDE_LABELS,
	SIDE_ARTISTS,
	SIDE_ALBUMS,
	SIDE_GENRES,
	SIDE_SHOWS,
	SIDE_TAGS,
	SIDE_GROUPS,
	ID_SIDE_TITLE = ID_SIDE_HEAD + SIDE_GROUPS,
	ID_SIDE_ROWS = ID_SIDE_TITLE + SIDE_GROUPS,
	ID_SIDE_GROUP = ID_SIDE_ROWS + SIDE_GROUPS,
	ID_SIDE_INDEX_BANNER = ID_SIDE_GROUP + SIDE_GROUPS,
	ID_SIDE_INDEX_GROUND,
	ID_SIDE_FACE_BANNER,
	ID_SIDE_FACE_GROUND
};

enum
{
	DF_SIDEBAR_VIS_SIZE = 220,
	DF_SIDEBAR_VISUAL_MARGIN = 7,
	DF_SIDEBAR_TEXT_ROW_H = 24,
	DF_SIDEBAR_FACE_H = 30,
	DF_SIDEBAR_DRIVE_ROW_H = 32,
	DF_SIDEBAR_HISTORY_H = 124,
	DF_HIST_COLS = 12,
	DF_HIST_ROWS = 12,
	DF_HIST_MONTH_BASE = 1,
	DF_HIST_BASE_ROW_H = 8,
	DF_HIST_BASE_DEPTH_X = 2,
	DF_HIST_BASE_GAP = 2,
	DF_HIST_BASE_LIFT = 2,
	DF_HIST_BASE_RECEDE_X = 1,
	DF_HIST_BASE_SKEW_PAD = 2,
	DF_HIST_BASE_YEAR_W = 16,
	DF_FACE_ROW_CAP = 12,
	DF_FACE_TILE_EDGE = 112
};

static const uint32_t DF_HISTORY_BACKGROUND = UINT32_C(0xFF333333);
static const uint32_t DF_HISTORY_TEXT = UINT32_C(0xFFEEEEEE);

enum
{
	DF_SIDE_MENU_OPEN = 0x10000,
	DF_SIDE_MENU_REVIEW_FACES,
	DF_SIDE_MENU_SHOW_IN_BROWSER,
	DF_SIDE_MENU_COPY_PATH,
	DF_SIDE_MENU_PROPERTIES,
	DF_SIDE_MENU_TAG_RENAME,
	DF_SIDE_MENU_TAG_REMOVE
};

#define DF_PIE_SQUASH 0.72
#define DF_PIE_RIM 0.14
#define DF_PIE_LIFT 0.055
#define DF_PIE_ASPECT (DF_PIE_SQUASH + (DF_PIE_RIM + DF_PIE_LIFT) / 2.0)

/* ---- Colour & formatting helpers ----------------------------------------------------------------------------- */

static uint32_t bgra_from_ui_color(uint32_t aabbggrr)
{
	const uint32_t r = aabbggrr & 0xFFu;
	const uint32_t g = (aabbggrr >> 8) & 0xFFu;
	const uint32_t b = (aabbggrr >> 16) & 0xFFu;
	const uint32_t a = (aabbggrr >> 24) & 0xFFu;
	return b | (g << 8) | (r << 16) | (a << 24);
}

static uint32_t bgra_lerp(uint32_t a, uint32_t b, float t)
{
	if (t <= 0.0f)
	{
		return a;
	}
	if (t >= 1.0f)
	{
		return b;
	}
	const uint32_t ab = a & 0xFFu;
	const uint32_t ag = (a >> 8) & 0xFFu;
	const uint32_t ar = (a >> 16) & 0xFFu;
	const uint32_t aa = (a >> 24) & 0xFFu;
	const uint32_t bb = b & 0xFFu;
	const uint32_t bg = (b >> 8) & 0xFFu;
	const uint32_t br = (b >> 16) & 0xFFu;
	const uint32_t ba = (b >> 24) & 0xFFu;
	const uint32_t ob = (uint32_t)((float)ab + ((float)bb - (float)ab) * t + 0.5f);
	const uint32_t og = (uint32_t)((float)ag + ((float)bg - (float)ag) * t + 0.5f);
	const uint32_t or_ = (uint32_t)((float)ar + ((float)br - (float)ar) * t + 0.5f);
	const uint32_t oa = (uint32_t)((float)aa + ((float)ba - (float)aa) * t + 0.5f);
	return ob | (og << 8) | (or_ << 16) | (oa << 24);
}

static uint32_t bgra_lighten(uint32_t bgra, float amount)
{
	return bgra_lerp(bgra, UINT32_C(0xFFFFFFFF), amount);
}

static uint32_t bgra_darken(uint32_t bgra, float amount)
{
	return bgra_lerp(bgra, UINT32_C(0xFF000000), amount);
}

static uint32_t sidebar_bg_ui_color(void)
{
	ui_theme th;
	ui_theme_defaults(true, &th);
	return th.ground;
}

static uint32_t sidebar_fg_ui_color(void)
{
	ui_theme th;
	ui_theme_defaults(true, &th);
	return th.text;
}

static uint32_t sidebar_accent_ui_color(void)
{
	ui_theme th;
	ui_theme_defaults(true, &th);
	return th.accent;
}

static dd_string sidebar_format_count(int64_t value, dd_slice_u8 out)
{
	size_t len = 0;
	if (txt_str_format_count((uint64_t)(value > 0 ? value : 0), true, out, &len) == DD_OK)
	{
		return dd_string_make(out.p, len);
	}
	return df_string_empty();
}

static dd_string sidebar_format_bytes(uint64_t bytes, dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_size(bytes);
	return df_format(df_cs("{0}"), (df_fmt_args){&arg, 1}, out);
}

static dd_string format_total_text(df_count_and_size total, bool multi_line, dd_slice_u8 out)
{
	char count_buf[64];
	char size_buf[64];
	dd_string count_str = {NULL, 0};
	dd_string size_str = {NULL, 0};

	if (total.count > 0)
	{
		count_str = sidebar_format_count((int64_t)total.count, dd_slice_of(count_buf, sizeof count_buf));
	}

	if (multi_line && total.size > 0)
	{
		size_str = sidebar_format_bytes(total.size, dd_slice_of(size_buf, sizeof size_buf));
	}

	if (count_str.len == 0 && size_str.len == 0)
	{
		return df_text_copy(out, df_string_empty());
	}

	if (multi_line && size_str.len > 0)
	{
		df_text_copy(out, count_str);
		df_text_append(out, df_cs("\n"));
		return df_text_append(out, size_str);
	}

	return df_text_copy(out, count_str);
}

static int32_t calc_indexing_perc(df_index_progress stats)
{
	const int32_t total = stats.index_item_count;
	if (total <= 0)
	{
		return 0;
	}
	const int32_t processed = df_clamp_i32(total - stats.index_item_remaining, 0, total);
	const int32_t result = (int32_t)df_mul_div(processed, 100, total);
	return df_clamp_i32(result, 1, 100);
}

static draw_font make_font(draw_text_cache* tc, float scale, float dips, int32_t weight)
{
	draw_font f = 0;
	if (tc == NULL)
	{
		return 0;
	}
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("sans-serif");
	desc.size = dips * scale;
	desc.weight = weight;
	(void)draw_font_make(tc, &desc, &f);
	return f;
}

static draw_font make_icon_font(draw_text_cache* tc, float scale, float dips)
{
	draw_font f = 0;
	if (tc == NULL)
	{
		return 0;
	}
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("FluentSystemIcons-Resizable");
	desc.size = dips * scale;
	desc.weight = 400;
	(void)draw_font_make(tc, &desc, &f);
	return f;
}

static dd_string icon_utf8(uint32_t cp, dd_slice_u8 out)
{
	if (cp == 0 || out.len < 5)
	{
		return df_string_empty();
	}
	size_t n = 0;
	if (cp < 0x80u)
	{
		out.p[n++] = (uint8_t)cp;
	}
	else if (cp < 0x800u)
	{
		out.p[n++] = (uint8_t)(0xC0u | (cp >> 6));
		out.p[n++] = (uint8_t)(0x80u | (cp & 0x3Fu));
	}
	else if (cp < 0x10000u)
	{
		out.p[n++] = (uint8_t)(0xE0u | (cp >> 12));
		out.p[n++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
		out.p[n++] = (uint8_t)(0x80u | (cp & 0x3Fu));
	}
	else
	{
		out.p[n++] = (uint8_t)(0xF0u | (cp >> 18));
		out.p[n++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
		out.p[n++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
		out.p[n++] = (uint8_t)(0x80u | (cp & 0x3Fu));
	}
	out.p[n] = 0;
	dd_string s = {out.p, n};
	return s;
}

/* ---- Row records & View block -------------------------------------------------------------------------------- */

typedef enum df_sidebar_sum_kind
{
	DF_SUM_NONE = 0,
	DF_SUM_COUNT_MATCHES,
	DF_SUM_TAG,
	DF_SUM_RATING,
	DF_SUM_LABEL,
	DF_SUM_MEDIA
} df_sidebar_sum_kind;

typedef struct df_sidebar_row
{
	uint64_t key;
	dd_string row_key;      /* interned */
	dd_string title;        /* interned */
	dd_string subtitle;     /* interned */
	dd_string badge;        /* interned */
	dd_string tooltip_text; /* interned */
	uint32_t icon;
	uint32_t tooltip_icon;
	uint32_t color;
	uint8_t rating;
	uint8_t ui_state;
	uint8_t template_index;
	bool is_drive;
	bool summary_known;
	bool sum_is_cheap;
	bool has_scoped_count;
	uint64_t scoped_count;
	df_sidebar_sum_kind sum_kind;
	dd_string sum_arg; /* interned */
	int32_t sum_rating;
	df_index_media_kind sum_media;
	const df_packed_search* search; /* retained */
	df_file_group_histogram summary;
	dd_string drive_name; /* interned */
	dd_string drive_vol;  /* interned */
	dd_string drive_fs;   /* interned */
	uint64_t drive_used;
	uint64_t drive_free;
	uint64_t drive_capacity;
	double bar_fraction;
	uint32_t drive_type;
} df_sidebar_row;

typedef struct df_sidebar_view_block
{
	ui_view view;
	ui_scroll_state scroll;
	ui_box_state index_banner;
	ui_canvas_state index_ground;
	ui_button_state indexing;
	char indexing_buf[128];
	ui_canvas_state pie;
	ui_canvas_state globe;
	ui_canvas_state history;
	ui_box_state face_row_off;
	ui_check_state face_switch;
	ui_button_state face_btn;
	ui_box_state face_banner;
	ui_canvas_state face_ground;
	ui_button_state face_indexing;
	char face_indexing_buf[128];
	ui_canvas_state face_row;
	ui_button_state headings[SIDE_GROUPS];
	ui_label_state titles[SIDE_GROUPS];
	ui_box_state groups[SIDE_GROUPS];
	ui_list_state rows[SIDE_GROUPS];
	bool collapsed[SIDE_GROUPS];
	ui_button_state link_fav_tags;
	ui_button_state link_edit_tags;
	ui_button_state link_customise;
} df_sidebar_view_block;

// clang-format off
/* A heading that folds the list below it. */
#define SIDE_PLAIN_GROUP(group, text_id) \
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE, .id = ID_SIDE_GROUP + (group), \
	 .state = (uint32_t)offsetof(df_sidebar_view_block, groups[group])}, \
	{.kind = UI_ROW, .children = 2}, \
	{.kind = UI_BUTTON, .id = ID_SIDE_HEAD + (group), .style = UI_BUTTON_ICON, .icon = DF_ICON_DOWN, \
	 .flags = UI_NO_FOCUS | UI_DECORATIVE, .width = 24, .state = (uint32_t)offsetof(df_sidebar_view_block, headings[group])}, \
	{.kind = UI_LABEL, .id = ID_SIDE_TITLE + (group), .style = UI_TEXT_LINK, .grow = 1, .align = UI_ALIGN_STRETCH, \
	 .flags = UI_FOCUSABLE, .label = (text_id), .state = (uint32_t)offsetof(df_sidebar_view_block, titles[group])}, \
	{.kind = UI_LIST, .id = ID_SIDE_ROWS + (group), .tooltip_delay = 150, \
	 .flags = UI_TOOLTIP | UI_LIST_LINKS | UI_SCROLL_CONTENT, .state = (uint32_t)offsetof(df_sidebar_view_block, rows[group])}

static const ui_def sidebar_def[] = {
	{.kind = UI_SCROLL, .children = 1, .id = ID_SIDE_SCROLL, .style = UI_SCROLL_VERTICAL,
	 .flags = UI_SCROLL_SPLIT_RAIL,
	 .state = offsetof(df_sidebar_view_block, scroll)},
	{.kind = UI_COLUMN, .children = 8, .pad_x = 4, .pad_y = 4, .gap = DF_GAP_COMPACT},
	{.kind = UI_DOCK, .children = 2, .id = ID_SIDE_INDEX_BANNER, .flags = UI_HIDDEN,
	 .state = offsetof(df_sidebar_view_block, index_banner)},
	{.kind = UI_CANVAS, .id = ID_SIDE_INDEX_GROUND, .dock = UI_OVER,
	 .state = offsetof(df_sidebar_view_block, index_ground)},
	{.kind = UI_BUTTON, .id = ID_SIDE_INDEXING, .dock = UI_FILL, .style = UI_BUTTON_FLAT, .flags = UI_TOOLTIP,
	 .state = offsetof(df_sidebar_view_block, indexing),
	 .buffer = offsetof(df_sidebar_view_block, indexing_buf), .capacity = sizeof(((df_sidebar_view_block*)0)->indexing_buf)},
	{.kind = UI_CANVAS, .id = ID_SIDE_PIE, .max_width = DF_SIDEBAR_VIS_SIZE, .tooltip_delay = -1,
	 .align = UI_ALIGN_CENTRE, .flags = UI_TOOLTIP, .text = DD_STR("types"),
	 .state = offsetof(df_sidebar_view_block, pie)},
	{.kind = UI_CANVAS, .id = ID_SIDE_GLOBE, .max_width = DF_SIDEBAR_VIS_SIZE, .tooltip_delay = -1,
	 .align = UI_ALIGN_CENTRE, .flags = UI_TOOLTIP | UI_FOCUSABLE, .text = DD_STR("map"),
	 .state = offsetof(df_sidebar_view_block, globe)},
	{.kind = UI_CANVAS, .id = ID_SIDE_HISTORY, .height = DF_SIDEBAR_HISTORY_H, .tooltip_delay = -1,
	 .flags = UI_TOOLTIP | UI_FOCUSABLE,
	 .text = DD_STR("calendar"),
	 .state = offsetof(df_sidebar_view_block, history)},
	{.kind = UI_ROW, .children = 2, .id = ID_SIDE_FACE_ROW_OFF, .gap = 4, .align = UI_ALIGN_CENTRE,
	 .state = offsetof(df_sidebar_view_block, face_row_off)},
	{.kind = UI_CHECK, .id = ID_SIDE_FACE_SWITCH, .style = UI_CHECK_SWITCH, .grow = 1, .label = DF_T_FACE_SCAN, .flags = UI_TOOLTIP,
	 .state = offsetof(df_sidebar_view_block, face_switch)},
	{.kind = UI_BUTTON, .id = ID_SIDE_FACE_BTN, .style = UI_BUTTON_ICON, .icon = DF_ICON_ALBUM_ARTIST,
	 .command = DF_CMD_FACES, .flags = UI_TOOLTIP,
	 .state = offsetof(df_sidebar_view_block, face_btn)},
	{.kind = UI_DOCK, .children = 2, .id = ID_SIDE_FACE_BANNER, .flags = UI_HIDDEN,
	 .state = offsetof(df_sidebar_view_block, face_banner)},
	{.kind = UI_CANVAS, .id = ID_SIDE_FACE_GROUND, .dock = UI_OVER,
	 .state = offsetof(df_sidebar_view_block, face_ground)},
	{.kind = UI_BUTTON, .id = ID_SIDE_FACE_INDEXING, .dock = UI_FILL, .style = UI_BUTTON_FLAT, .flags = UI_TOOLTIP,
	 .state = offsetof(df_sidebar_view_block, face_indexing),
	 .buffer = offsetof(df_sidebar_view_block, face_indexing_buf), .capacity = sizeof(((df_sidebar_view_block*)0)->face_indexing_buf)},
	{.kind = UI_CANVAS, .id = ID_SIDE_FACE_ROW, .height = DF_SIDEBAR_FACE_H, .tooltip_delay = -1,
	 .flags = UI_HIDDEN | UI_TOOLTIP | UI_FOCUSABLE,
	 .text = DD_STR("faces"),
	 .state = offsetof(df_sidebar_view_block, face_row)},
	{.kind = UI_COLUMN, .children = SIDE_GROUPS, .gap = DF_GAP_SECTION},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE, .id = ID_SIDE_GROUP + SIDE_SEARCHES,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, groups[SIDE_SEARCHES])},
	{.kind = UI_ROW, .children = 3},
	{.kind = UI_BUTTON, .id = ID_SIDE_HEAD + SIDE_SEARCHES, .style = UI_BUTTON_ICON, .icon = DF_ICON_DOWN,
	 .flags = UI_NO_FOCUS | UI_DECORATIVE, .width = 24, .state = (uint32_t)offsetof(df_sidebar_view_block, headings[SIDE_SEARCHES])},
	{.kind = UI_LABEL, .id = ID_SIDE_TITLE + SIDE_SEARCHES, .style = UI_TEXT_LINK, .grow = 1, .align = UI_ALIGN_STRETCH,
	 .flags = UI_FOCUSABLE, .label = DF_T_CUSTOMISE_SEARCHES_TITLE, .state = (uint32_t)offsetof(df_sidebar_view_block, titles[SIDE_SEARCHES])},
	{.kind = UI_BUTTON, .id = ID_SIDE_LINK_CUSTOMISE, .style = UI_BUTTON_ICON, .flags = UI_TOOLTIP,
	 .command = DF_CMD_OPTIONS_SIDEBAR, .icon = DF_ICON_SETTINGS,
	 .state = offsetof(df_sidebar_view_block, link_customise)},
	{.kind = UI_LIST, .id = ID_SIDE_ROWS + SIDE_SEARCHES, .tooltip_delay = 150, .flags = UI_TOOLTIP | UI_LIST_LINKS | UI_SCROLL_CONTENT,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, rows[SIDE_SEARCHES])},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE, .id = ID_SIDE_GROUP + SIDE_DRIVES,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, groups[SIDE_DRIVES])},
	{.kind = UI_ROW, .children = 2},
	{.kind = UI_BUTTON, .id = ID_SIDE_HEAD + SIDE_DRIVES, .style = UI_BUTTON_ICON, .icon = DF_ICON_DOWN,
	 .flags = UI_NO_FOCUS | UI_DECORATIVE, .width = 24, .state = (uint32_t)offsetof(df_sidebar_view_block, headings[SIDE_DRIVES])},
	{.kind = UI_LABEL, .id = ID_SIDE_TITLE + SIDE_DRIVES, .style = UI_TEXT_LINK, .grow = 1, .align = UI_ALIGN_STRETCH,
	 .flags = UI_FOCUSABLE, .label = DF_T_SIDEBAR_DRIVES, .state = (uint32_t)offsetof(df_sidebar_view_block, titles[SIDE_DRIVES])},
	{.kind = UI_LIST, .id = ID_SIDE_ROWS + SIDE_DRIVES, .tooltip_delay = 150, .flags = UI_TOOLTIP | UI_LIST_LINKS | UI_SCROLL_CONTENT,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, rows[SIDE_DRIVES])},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE, .id = ID_SIDE_GROUP + SIDE_RATINGS,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, groups[SIDE_RATINGS])},
	{.kind = UI_ROW, .children = 2},
	{.kind = UI_BUTTON, .id = ID_SIDE_HEAD + SIDE_RATINGS, .style = UI_BUTTON_ICON, .icon = DF_ICON_DOWN,
	 .flags = UI_NO_FOCUS | UI_DECORATIVE, .width = 24, .state = (uint32_t)offsetof(df_sidebar_view_block, headings[SIDE_RATINGS])},
	{.kind = UI_LABEL, .id = ID_SIDE_TITLE + SIDE_RATINGS, .style = UI_TEXT_LINK, .grow = 1, .align = UI_ALIGN_STRETCH,
	 .flags = UI_FOCUSABLE, .label = DF_T_SIDEBAR_RATINGS, .state = (uint32_t)offsetof(df_sidebar_view_block, titles[SIDE_RATINGS])},
	{.kind = UI_LIST, .id = ID_SIDE_ROWS + SIDE_RATINGS, .tooltip_delay = 150, .flags = UI_TOOLTIP | UI_LIST_LINKS | UI_SCROLL_CONTENT,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, rows[SIDE_RATINGS])},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE, .id = ID_SIDE_GROUP + SIDE_LABELS,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, groups[SIDE_LABELS])},
	{.kind = UI_ROW, .children = 2},
	{.kind = UI_BUTTON, .id = ID_SIDE_HEAD + SIDE_LABELS, .style = UI_BUTTON_ICON, .icon = DF_ICON_DOWN,
	 .flags = UI_NO_FOCUS | UI_DECORATIVE, .width = 24, .state = (uint32_t)offsetof(df_sidebar_view_block, headings[SIDE_LABELS])},
	{.kind = UI_LABEL, .id = ID_SIDE_TITLE + SIDE_LABELS, .style = UI_TEXT_LINK, .grow = 1, .align = UI_ALIGN_STRETCH,
	 .flags = UI_FOCUSABLE, .label = DF_T_SIDEBAR_LABELS, .state = (uint32_t)offsetof(df_sidebar_view_block, titles[SIDE_LABELS])},
	{.kind = UI_LIST, .id = ID_SIDE_ROWS + SIDE_LABELS, .tooltip_delay = 150, .flags = UI_TOOLTIP | UI_LIST_LINKS | UI_SCROLL_CONTENT,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, rows[SIDE_LABELS])},
	SIDE_PLAIN_GROUP(SIDE_ARTISTS, DF_T_SIDEBAR_ARTISTS),
	SIDE_PLAIN_GROUP(SIDE_ALBUMS, DF_T_SIDEBAR_ALBUMS),
	SIDE_PLAIN_GROUP(SIDE_GENRES, DF_T_SIDEBAR_GENRES),
	SIDE_PLAIN_GROUP(SIDE_SHOWS, DF_T_SIDEBAR_SHOWS),
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE, .id = ID_SIDE_GROUP + SIDE_TAGS,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, groups[SIDE_TAGS])},
	{.kind = UI_ROW, .children = 4},
	{.kind = UI_BUTTON, .id = ID_SIDE_HEAD + SIDE_TAGS, .style = UI_BUTTON_ICON, .icon = DF_ICON_DOWN,
	 .flags = UI_NO_FOCUS | UI_DECORATIVE, .width = 24, .state = (uint32_t)offsetof(df_sidebar_view_block, headings[SIDE_TAGS])},
	{.kind = UI_LABEL, .id = ID_SIDE_TITLE + SIDE_TAGS, .style = UI_TEXT_LINK, .grow = 1, .align = UI_ALIGN_STRETCH,
	 .flags = UI_FOCUSABLE, .label = DF_T_TAGS_TITLE, .state = (uint32_t)offsetof(df_sidebar_view_block, titles[SIDE_TAGS])},
	{.kind = UI_BUTTON, .id = ID_SIDE_LINK_FAV_TAGS, .style = UI_BUTTON_ICON, .flags = UI_TOOLTIP,
	 .command = DF_CMD_VIEW_FAVORITE_TAGS, .icon = DF_ICON_STAR, .state = offsetof(df_sidebar_view_block, link_fav_tags)},
	{.kind = UI_BUTTON, .id = ID_SIDE_LINK_EDIT_TAGS, .style = UI_BUTTON_ICON, .flags = UI_TOOLTIP,
	 .command = DF_CMD_FAVORITE_TAGS, .icon = DF_ICON_EDIT, .state = offsetof(df_sidebar_view_block, link_edit_tags)},
	{.kind = UI_LIST, .id = ID_SIDE_ROWS + SIDE_TAGS, .tooltip_delay = 150, .flags = UI_TOOLTIP | UI_LIST_LINKS | UI_SCROLL_CONTENT,
	 .state = (uint32_t)offsetof(df_sidebar_view_block, rows[SIDE_TAGS])},
};

enum { ROW_TITLE = 2, ROW_BADGE = 4, ROW_ICON = 5, ROW_FRACTION = 10 };
static const ui_field row_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_sidebar_row, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_sidebar_row, title)},
	{.use = UI_USE_SUBTITLE, .type = UI_TYPE_STRING, .at = offsetof(df_sidebar_row, subtitle)},
	{.use = UI_USE_BADGE, .type = UI_TYPE_STRING, .at = offsetof(df_sidebar_row, badge)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(df_sidebar_row, icon)},
	{.use = UI_USE_COLOR, .type = UI_TYPE_U32, .at = offsetof(df_sidebar_row, color)},
	{.use = UI_USE_RATING, .type = UI_TYPE_U8, .at = offsetof(df_sidebar_row, rating)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_sidebar_row, ui_state)},
	{.use = UI_USE_TEMPLATE, .type = UI_TYPE_U8, .at = offsetof(df_sidebar_row, template_index)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(df_sidebar_row, bar_fraction)},
};

static const ui_def sidebar_row_def[] = {
	{.kind = UI_ROW, .children = 3, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .style = UI_ICON_RECORD, .field = ROW_ICON},
	{.kind = UI_LABEL, .grow = 1, .field = ROW_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .align = UI_JUSTIFY_END, .field = ROW_BADGE},
};
static const ui_def sidebar_drive_def[] = {
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE},
	{.kind = UI_ROW, .children = 3, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .field = ROW_ICON},
	{.kind = UI_LABEL, .grow = 1, .field = ROW_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .align = UI_JUSTIFY_END, .field = ROW_BADGE},
	{.kind = UI_PROGRESS, .height = 4, .field = ROW_FRACTION},
};
static const ui_def sidebar_rating_def[] = {
	{.kind = UI_ROW, .children = 3, .align = UI_ALIGN_CENTRE, .gap = 6},
	{.kind = UI_ICON, .style = UI_ICON_RECORD, .field = ROW_ICON},
	{.kind = UI_PROGRESS, .height = 3, .grow = 1, .field = ROW_FRACTION},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .align = UI_JUSTIFY_END, .field = ROW_BADGE},
};
static const ui_def sidebar_tag_def[] = {
	{.kind = UI_ROW, .children = 2, .gap = 6, .pad_x = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL, .grow = 1, .field = ROW_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .align = UI_JUSTIFY_END, .field = ROW_BADGE},
};
static const ui_template sidebar_templates[] = {
	{.def = sidebar_row_def, .count = sizeof sidebar_row_def / sizeof sidebar_row_def[0],
	 .height = DF_SIDEBAR_TEXT_ROW_H},
	{.def = sidebar_drive_def, .count = sizeof sidebar_drive_def / sizeof sidebar_drive_def[0],
	 .height = DF_SIDEBAR_DRIVE_ROW_H},
	{.def = sidebar_tag_def, .count = sizeof sidebar_tag_def / sizeof sidebar_tag_def[0],
	 .height = DF_SIDEBAR_TEXT_ROW_H},
	{.def = sidebar_rating_def, .count = sizeof sidebar_rating_def / sizeof sidebar_rating_def[0],
	 .height = DF_SIDEBAR_TEXT_ROW_H},
};
// clang-format on

/* ---- Chart & widget state structs ---------------------------------------------------------------------------- */

typedef struct df_pie_entry
{
	int32_t id;
	uint64_t count;
	uint64_t size;
	df_file_group_ref group;
	dd_string picture;
	bool focus;
} df_pie_entry;

typedef struct df_pie_state
{
	bool center_hover;
	bool pie_invalid;
	uint16_t pressed;
	char text[64];
	df_pie_entry entries[DF_PIE_CHART_SEGMENT_COUNT];
	uint32_t generation;
	draw_texture_ref tex;
	const df_image* surface;
	uint16_t* ids;
	ld_size id_extent;
	ld_size rendered_extent;
	uint32_t rendered_hole;
	uint32_t rendered_gen;
	df_file_group_ref rendered_raised;
	bool rendered_center;
} df_pie_state;

typedef struct df_history_state_ui
{
	df_date_counts counts[DF_HIST_COLS * DF_MAX_HISTORY_YEARS];
	dd_string rep_paths[DF_HIST_COLS * DF_MAX_HISTORY_YEARS];
	df_history_range offered;
	bool start_is_typed;
	df_history_range range;
	double pan_years;
	double pan_origin;
	bool pan_origin_user_set;
	bool window_is_user_set;
	bool tracking;
	bool dragged;
	float drag_start_x;
	int32_t hover_month;
	int32_t current_year;
	int32_t current_month;
	uint32_t generation;
	int32_t shown_year;
	int32_t shown_month;
	int32_t row_height;
	int32_t top_pad;
	int32_t skew_pad;
	int32_t year_width;
	int32_t label_height;
	int32_t row_travel;
	int32_t depth_x;
	int32_t depth_y;
	int32_t gap;
	int32_t lift;
	draw_texture_ref tex;
	df_chart_surface chart;
	bool chart_invalid;
	bool retest_hover;
	ld_size rendered_extent;
	uint32_t rendered_gen;
	int32_t rendered_hover;
	int32_t rendered_shown_year;
	int32_t rendered_shown_month;
	int32_t rendered_pan_px;
	int32_t rendered_row_h;
	int32_t rendered_top_pad;
	int32_t rendered_depth;
	int32_t kbd_index;
} df_history_state_ui;

typedef struct df_globe_rep
{
	uint32_t area_key;
	dd_string path; /* interned */
} df_globe_rep;

typedef struct df_globe_resolved
{
	uint32_t area_key;
	df_map_location_area area;
} df_globe_resolved;

typedef struct df_globe_state_ui
{
	const df_image* surface_original;
	const df_image* surface;
	df_globe_renderer renderer;
	draw_texture_ref tex;
	df_image* globe_surface;
	draw_texture_ref marker_tex;
	int32_t marker_size;
	uint32_t marker_color;
	bool tex_invalid;
	ld_size rendered_extent;
	df_location_heat_map summary;
	df_gps view;
	df_gps drag_start_view;
	bool view_is_user_set;
	bool drag_start_view_is_user_set;
	uint32_t globe_turns_seen;
	df_array locations;      /* df_map_location_area */
	df_array resolved_areas; /* df_globe_resolved */
	df_array resolving_keys; /* uint32_t */
	df_array reps;           /* df_globe_rep */
	int32_t hover_location;
	bool expand_hovered;
	bool tracking;
	bool turned;
	bool expand_pressed;
	ld_pointf drag_start;
	uint32_t resolved_generation;
	int32_t resolved_lang_bit;
} df_globe_state_ui;

typedef struct df_face_row_source
{
	dd_string path; /* interned */
	df_rectd area;
	bool has_frame_ms;
	uint32_t frame_ms;
	dd_string name; /* interned */
	uint32_t pictures;
	uint32_t suggested;
	dd_string search; /* interned */
} df_face_row_source;

typedef struct df_face_row_state_ui
{
	df_array sources; /* df_face_row_source */
	const df_image* surfaces[DF_FACE_ROW_CAP];
	draw_texture_ref textures[DF_FACE_ROW_CAP];
	uint64_t generation;
	int32_t hover;
	int32_t kbd_index;
	uint32_t pressed; /* part + 1 */
} df_face_row_state_ui;

typedef struct df_sidebar_drive
{
	dd_string name;        /* interned */
	dd_string vol_name;    /* interned */
	dd_string file_system; /* interned */
	uint64_t used;
	uint64_t available;
	uint64_t capacity;
	uint32_t type;
} df_sidebar_drive;

typedef struct df_sidebar_state
{
	df_view_state* vs;
	df_sidebar_view_block view;
	bool initialized;

	bool show_indexing_control;
	bool show_face_indexing_control;
	bool show_face_switch;
	bool is_detecting;
	int32_t last_indexing_perc;

	const df_overview* face_overview; /* retained */
	uint64_t face_book_generation;
	bool face_row_from_overview;
	df_array top_people; /* df_face_row_source */

	df_array rows;        /* df_sidebar_row */
	df_array sections;    /* ui_section */
	df_array drives;      /* df_sidebar_drive */
	df_array root_totals; /* df_folder_total */
	uint64_t folder_count;

	df_preview_key preview_key;
	df_preview_key wanted_preview;
	uint64_t preview_pending;
	const df_image* preview;
	draw_texture_ref preview_texture;

	uint64_t structural_request_id;
	/* The rows' counts went stale while a count was out: they are counted again when it reports. */
	bool counts_dirty;

	df_pie_state pie;
	df_history_state_ui history;
	df_globe_state_ui globe;
	df_face_row_state_ui face_row;
} df_sidebar_state;

static uint64_t preview_request;
/* The rows are counted one job at a time: counts_pending holds the request out, zero when none is. Atomic. */
static uint32_t counts_request;
static uint32_t counts_pending;
static void sidebar_faces_changed(df_view_state* s, bool sources_changed);

/* The view's rows are its own from the start: its controls take updates before any window shows it. */
static df_sidebar_state state = {
	.view = {.view = {.def = sidebar_def,
                      .count = (uint32_t)(sizeof sidebar_def / sizeof sidebar_def[0]),
                      .size = (uint32_t)sizeof(df_sidebar_view_block),
                      .name = DD_STR("sidebar")}},
};

/* Clears the module's state but for its view's definition. */
static void clear_state(void)
{
	const ui_view view = state.view.view;
	memset(&state, 0, sizeof state);
	state.view.view = view;
}

/* ---- Pixel & ID buffer helpers ------------------------------------------------------------------------------- */

static bool ensure_image_and_ids(const df_image** img, uint16_t** ids, ld_size* id_extent, ld_size want)
{
	if (want.width <= 0 || want.height <= 0)
	{
		return false;
	}
	if (*img != NULL && (*img)->pixels.width == want.width && (*img)->pixels.height == want.height && *ids != NULL &&
	    id_extent->width == want.width && id_extent->height == want.height)
	{
		return true;
	}
	if (*img != NULL)
	{
		df_image_release(*img);
		*img = NULL;
	}
	if (*ids != NULL)
	{
		const size_t old_bytes = (size_t)id_extent->width * (size_t)id_extent->height * sizeof(uint16_t);
		dd_free(df_alloc(), *ids, old_bytes);
		*ids = NULL;
		id_extent->width = 0;
		id_extent->height = 0;
	}

	df_image* created = df_image_create(DD_PIXEL_BGRA8, want.width, want.height);
	if (created == NULL)
	{
		return false;
	}
	const size_t id_bytes = (size_t)want.width * (size_t)want.height * sizeof(uint16_t);
	uint16_t* id_mem = (uint16_t*)dd_alloc(df_alloc(), id_bytes);
	if (id_mem == NULL)
	{
		df_image_release(created);
		return false;
	}
	memset(id_mem, 0, id_bytes);
	*img = created;
	*ids = id_mem;
	*id_extent = want;
	return true;
}

static void free_image_and_ids(const df_image** img, uint16_t** ids, ld_size* id_extent)
{
	if (*img != NULL)
	{
		df_image_release(*img);
		*img = NULL;
	}
	if (*ids != NULL)
	{
		const size_t bytes = (size_t)id_extent->width * (size_t)id_extent->height * sizeof(uint16_t);
		dd_free(df_alloc(), *ids, bytes);
		*ids = NULL;
		id_extent->width = 0;
		id_extent->height = 0;
	}
}

static void upload_image_to_tex(draw_textures* textures, draw_texture_ref* tex, const df_image* img)
{
	if (textures == NULL || img == NULL)
	{
		return;
	}
	dd_image_view iv = df_image_view(img);
	if (tex->generation != 0)
	{
		const dd_image_view* existing = draw_textures_get(textures, *tex);
		if (existing != NULL && existing->width == iv.width && existing->height == iv.height &&
		    existing->format == iv.format)
		{
			(void)draw_textures_replace(textures, *tex, iv);
			return;
		}
		draw_textures_remove(textures, *tex);
		tex->index = 0;
		tex->generation = 0;
	}
	(void)draw_textures_put(textures, iv, tex);
}

static uint16_t id_at_buf(const uint16_t* ids, ld_size extent, int32_t x, int32_t y)
{
	if (ids == NULL || x < 0 || y < 0 || x >= extent.width || y >= extent.height)
	{
		return 0;
	}
	return ids[(size_t)y * (size_t)extent.width + (size_t)x];
}

/* ---- 3D Tilted Pie Chart ------------------------------------------------------------------------------------ */

static void pie_populate(const df_index_histograms* histograms)
{
	const df_file_group_histogram* summary = &histograms->file_types;
	typedef struct group_count
	{
		int64_t weight;
		uint64_t count;
		uint64_t size;
		df_file_group_ref group;
	} group_count;

	group_count counts[DF_FILE_GROUP_MAX_COUNT];
	size_t count_n = 0;

	for (int32_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; ++i)
	{
		const df_count_and_size c = summary->counts[i];
		if (c.count == 0)
		{
			continue;
		}
		const int64_t w = (int64_t)llround(cbrt((double)c.count));
		counts[count_n].weight = w < 1 ? 1 : w;
		counts[count_n].count = c.count;
		counts[count_n].size = c.size;
		counts[count_n].group = df_file_group_from_index(i);
		++count_n;
	}

	/* Sort largest weight first. */
	for (size_t i = 0; i < count_n; ++i)
	{
		for (size_t j = i + 1; j < count_n; ++j)
		{
			if (counts[j].weight > counts[i].weight)
			{
				const group_count tmp = counts[i];
				counts[i] = counts[j];
				counts[j] = tmp;
			}
		}
	}

	memset(state.pie.entries, 0, sizeof state.pie.entries);
	const size_t shown = count_n < (size_t)DF_PIE_CHART_SEGMENT_COUNT ? count_n : (size_t)DF_PIE_CHART_SEGMENT_COUNT;

	if (shown > 0)
	{
		int64_t total_weight = 0;
		for (size_t i = 0; i < shown; ++i)
		{
			total_weight += counts[i].weight;
		}

		int32_t shares[DF_PIE_CHART_SEGMENT_COUNT];
		double remainders[DF_PIE_CHART_SEGMENT_COUNT];
		int32_t assigned = (int32_t)shown;

		for (size_t i = 0; i < shown; ++i)
		{
			shares[i] = 1;
			remainders[i] = 0.0;
		}

		for (size_t i = 0; i < shown && assigned < DF_PIE_CHART_SEGMENT_COUNT; ++i)
		{
			const double exact = (double)(DF_PIE_CHART_SEGMENT_COUNT - (int32_t)shown) * (double)counts[i].weight /
			                     (double)total_weight;
			const int32_t whole = (int32_t)exact;
			shares[i] += whole;
			remainders[i] = exact - (double)whole;
			assigned += whole;
		}

		while (assigned < DF_PIE_CHART_SEGMENT_COUNT)
		{
			size_t best = 0;
			for (size_t i = 1; i < shown; ++i)
			{
				if (remainders[i] > remainders[best])
				{
					best = i;
				}
			}
			shares[best] += 1;
			remainders[best] = -1.0;
			assigned += 1;
		}

		int32_t seg = 0;
		for (size_t i = 0; i < shown; ++i)
		{
			for (int32_t k = 0; k < shares[i] && seg < DF_PIE_CHART_SEGMENT_COUNT; ++k, ++seg)
			{
				state.pie.entries[seg].id = seg;
				state.pie.entries[seg].group = counts[i].group;
				state.pie.entries[seg].picture = histograms->group_pictures[counts[i].group->id];
				state.pie.entries[seg].count = counts[i].count;
				state.pie.entries[seg].size = counts[i].size;
			}
		}

		while (seg < DF_PIE_CHART_SEGMENT_COUNT)
		{
			state.pie.entries[seg] = state.pie.entries[seg - 1];
			state.pie.entries[seg].id = seg;
			++seg;
		}
	}

	const df_count_and_size total = df_file_group_histogram_total_items(summary);
	(void)format_total_text(total, true, dd_slice_of(state.pie.text, sizeof state.pie.text));
	state.pie.generation += 1;
	state.pie.pie_invalid = true;
}

static df_file_group_ref pie_focused_group(void)
{
	for (int32_t i = 0; i < DF_PIE_CHART_SEGMENT_COUNT; ++i)
	{
		if (state.pie.entries[i].focus)
		{
			return state.pie.entries[i].group;
		}
	}
	return NULL;
}

static bool pie_hover_segment(int32_t segment)
{
	df_file_group_ref group = NULL;
	if (segment >= 0 && segment < DF_PIE_CHART_SEGMENT_COUNT)
	{
		group = state.pie.entries[segment].group;
	}
	bool changed = false;
	for (int32_t i = 0; i < DF_PIE_CHART_SEGMENT_COUNT; ++i)
	{
		const bool focus = group != NULL && state.pie.entries[i].group == group && state.pie.entries[i].count > 0;
		if (state.pie.entries[i].focus != focus)
		{
			state.pie.entries[i].focus = focus;
			changed = true;
		}
	}
	return changed;
}

static double pie_radius(ld_size extent)
{
	return fmin(((double)extent.width - 2.0) / 2.0, ((double)extent.height - 2.0) / (2.0 * DF_PIE_ASPECT));
}

static double pie_face_centre_y(ld_size extent, double radius)
{
	return (double)extent.height * 0.5 + radius * (DF_PIE_LIFT - DF_PIE_RIM) * 0.5;
}

static bool pie_rasterize(ld_size extent, uint32_t hole_color)
{
	if (!ensure_image_and_ids(&state.pie.surface, &state.pie.ids, &state.pie.id_extent, extent))
	{
		return false;
	}
	df_pie_chart_scene scene = {.hole_color = hole_color};
	const uint32_t empty_bgra = bgra_lighten(bgra_from_ui_color(sidebar_bg_ui_color()), 0.25f);
	for (int32_t i = 0; i < DF_PIE_CHART_SEGMENT_COUNT; ++i)
	{
		const df_pie_entry* e = &state.pie.entries[i];
		const uint32_t color = e->count > 0 && e->group != NULL ? bgra_from_ui_color(e->group->color) : empty_bgra;
		scene.wedges[i] = (df_pie_chart_wedge){e->focus ? bgra_lighten(color, 0.14f) : color,
		                                       (uint16_t)(DF_PIE_CHART_WEDGE_ID_BASE + i), e->focus};
	}
	df_chart_surface chart = {.pixels = state.pie.surface, .ids = state.pie.ids, .extent = state.pie.id_extent};
	df_render_pie_chart(&chart, &scene);
	return true;
}

static void pie_paint(const ui_paint_event* p)
{
	const int32_t w = p->pixels.right - p->pixels.left;
	const int32_t h = p->pixels.bottom - p->pixels.top;
	if (w < 8 || h < 8)
	{
		return;
	}
	const ld_size extent = {w, h};

	uint32_t hole_color = bgra_darken(bgra_from_ui_color(sidebar_bg_ui_color()), 0.35f);
	if (state.pie.center_hover)
	{
		hole_color = bgra_from_ui_color(sidebar_accent_ui_color());
	}
	if (state.vs != NULL && state.vs->item_index != NULL && state.vs->item_index->detecting > 0)
	{
		hole_color = bgra_from_ui_color(sidebar_accent_ui_color());
	}

	const df_file_group_ref raised = pie_focused_group();
	if (state.pie.pie_invalid || state.pie.rendered_extent.width != extent.width ||
	    state.pie.rendered_extent.height != extent.height || state.pie.rendered_hole != hole_color ||
	    state.pie.rendered_gen != state.pie.generation || state.pie.rendered_raised != raised ||
	    state.pie.rendered_center != state.pie.center_hover)
	{
		if (!pie_rasterize(extent, hole_color))
		{
			return;
		}
		upload_image_to_tex(pf_textures(), &state.pie.tex, state.pie.surface);
		state.pie.rendered_extent = extent;
		state.pie.rendered_hole = hole_color;
		state.pie.rendered_gen = state.pie.generation;
		state.pie.rendered_raised = raised;
		state.pie.rendered_center = state.pie.center_hover;
		state.pie.pie_invalid = false;
	}

	if (state.pie.tex.generation != 0)
	{
		ld_rect src = {0, 0, extent.width, extent.height};
		draw_list_image(p->rec, state.pie.tex, p->pixels, src, 0, 1.0f, DRAW_SAMPLER_POINT);
	}

	if (state.pie.text[0] != 0)
	{
		const draw_font font = make_font(p->text, p->scale, 12.0f, 400);
		const dd_string txt = df_text_of(dd_view_of((const uint8_t*)state.pie.text, sizeof state.pie.text));
		const draw_text_layout* tl = NULL;
		if (font != 0 &&
		    draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_MULTILINE_CENTRE, txt, w, 0, &tl) == DD_OK &&
		    tl != NULL)
		{
			/* Lay out from the top so the text host does not also centre it vertically. */
			const double face_y = pie_face_centre_y(extent, pie_radius(extent));
			const int32_t oy = p->pixels.top + (int32_t)lround(face_y - tl->extent.height * 0.5);
			ld_point origin = {p->pixels.left, oy};
			draw_list_text(p->rec, tl, origin, draw_color_from_color32(sidebar_fg_ui_color()),
			               (draw_highlight_view){NULL, 0});
		}
	}
}

/* ---- 3D Skewed History Calendar ------------------------------------------------------------------------------ */

static float history_scale(void)
{
	return state.view.view.scale > 0.0f ? state.view.view.scale : 1.0f;
}

static ld_size history_pixel_extent(void)
{
	const ld_rectf bounds = state.view.history.control.bounds;
	const float scale = history_scale();
	return (ld_size){(int32_t)lroundf(bounds.width * scale), (int32_t)lroundf(bounds.height * scale)};
}

static void history_measure(float scale)
{
	state.history.row_height = df_max_i32(1, (int32_t)llround((double)scale * DF_HIST_BASE_ROW_H));
	state.history.skew_pad = (int32_t)llround((double)scale * DF_HIST_BASE_SKEW_PAD);
	state.history.year_width = df_max_i32(1, (int32_t)llround((double)scale * DF_HIST_BASE_YEAR_W));
	state.history.row_travel = (int32_t)llround((double)scale * 12.0);
	state.history.depth_x = DF_HIST_BASE_RECEDE_X *
	                        df_clamp_i32(state.history.year_width / 4, 1,
	                                     (int32_t)llround((double)scale * DF_HIST_BASE_DEPTH_X));
	state.history.depth_y = df_max_i32(2, (int32_t)llround(fabs((double)state.history.depth_x) * 1.3));
	state.history.gap = df_max_i32(1, (int32_t)llround((double)scale * DF_HIST_BASE_GAP));
	state.history.lift = df_max_i32(1, (int32_t)llround((double)scale * DF_HIST_BASE_LIFT));
}

static double history_visible_years(int32_t width)
{
	const int32_t viewport = df_max_i32(1, width - 2 * state.history.skew_pad);
	return (double)df_max_i32(1, viewport - state.history.row_travel) / (double)df_max_i32(1, state.history.year_width);
}

static double history_max_pan_years(int32_t width)
{
	const double avail = (double)df_history_range_year_count(state.history.range) - history_visible_years(width);
	return avail > 0.0 ? avail : 0.0;
}

static bool history_offers(int32_t year)
{
	const int32_t first = state.history.start_is_typed ? state.history.offered.first_year
	                                                   : state.history.range.first_year;
	return year >= first && year <= state.history.range.last_year;
}

static int32_t history_offset_of_year(int32_t year)
{
	return state.history.current_year - year;
}

static bool history_is_future(int32_t year, int32_t month)
{
	return year > state.history.current_year ||
	       (year == state.history.current_year && month >= state.history.current_month);
}

static ld_rect history_month_bounds(ld_rect logical_bounds, int32_t year, int32_t month)
{
	const int32_t left = logical_bounds.left + state.history.skew_pad +
	                     (year - state.history.range.first_year) * state.history.year_width +
	                     (int32_t)df_mul_div(month, state.history.row_travel, 11) -
	                     (int32_t)llround(state.history.pan_years * (double)state.history.year_width);
	const int32_t top = logical_bounds.top + state.history.top_pad + (11 - month) * state.history.row_height;
	ld_rect r = {left, top, left + state.history.year_width, top + state.history.row_height};
	return r;
}

static ld_rect history_year_label_bounds(ld_rect logical_bounds, int32_t year)
{
	if (state.history.label_height == 0 || (year % 5) != 0)
	{
		ld_rect empty = {0, 0, 0, 0};
		return empty;
	}
	const ld_rect mb = history_month_bounds(logical_bounds, year, 11);
	const int32_t cx = (mb.left + mb.right) / 2;
	ld_rect r = {cx - state.history.year_width * 2, logical_bounds.top, cx + state.history.year_width * 2,
	             logical_bounds.top + state.history.label_height};
	return r;
}

static void history_fit_range(int32_t width)
{
	const double left_year = (double)state.history.range.first_year + state.history.pan_years;
	const int32_t fill = (int32_t)ceil(history_visible_years(width));
	const int32_t earliest = state.history.current_year - DF_MAX_HISTORY_YEARS + 1;
	const int32_t auto_first = df_max_i32(earliest, state.history.offered.last_year - fill + 1);
	state.history.range.first_year = df_min_i32(state.history.offered.first_year, auto_first);
	state.history.range.last_year = state.history.offered.last_year;

	const double max_pan = history_max_pan_years(width);
	state.history.pan_years = state.history.window_is_user_set
	                              ? df_clamp_f64(left_year - (double)state.history.range.first_year, 0.0, max_pan)
	                              : max_pan;
}

static bool history_pan_to(double years)
{
	const int32_t w = history_pixel_extent().width;
	const double value = df_clamp_f64(years, 0.0, history_max_pan_years(w));
	state.history.window_is_user_set = true;
	if (state.history.pan_years == value)
	{
		return false;
	}
	state.history.pan_years = value;
	state.history.hover_month = -1;
	state.history.chart_invalid = true;
	state.history.retest_hover = true;
	ui_update(&state.view.view, ID_SIDE_HISTORY);
	return true;
}

static bool history_show_year(int32_t year)
{
	const ld_size size = history_pixel_extent();
	if (!history_offers(year) || size.width <= 0)
	{
		return false;
	}
	const ld_rect b = {0, 0, size.width, size.height};
	const ld_rect front = history_month_bounds(b, year, 0);
	const ld_rect back = history_month_bounds(b, year, 11);
	const int32_t left = b.left + state.history.skew_pad;
	if (front.left < left)
	{
		return history_pan_to((double)(year - state.history.range.first_year));
	}
	if (back.right > b.right - state.history.skew_pad)
	{
		return history_pan_to(state.history.pan_years + (double)(back.right - b.right + state.history.skew_pad) /
		                                                    (double)state.history.year_width);
	}
	return false;
}

static bool history_set_current_search(const df_search* search)
{
	const df_date_parts parts = df_search_find_date_parts(search);
	const bool named = parts.year != 0 && parts.month != 0;
	const int32_t year = named ? parts.year : 0;
	const int32_t month = named ? parts.month : 0;
	bool changed = false;

	if (state.history.shown_year != year || state.history.shown_month != month)
	{
		state.history.shown_year = year;
		state.history.shown_month = month;
		changed = true;
	}
	if (changed && named)
	{
		changed = changed || history_show_year(year);
	}
	if (changed)
	{
		state.history.chart_invalid = true;
	}
	return changed;
}

static void history_populate(const df_date_histogram* summary)
{
	const txt_date now = {(uint64_t)sys_utc_now()};
	const txt_day today = txt_date_to_day(now);
	state.history.current_year = today.year;
	state.history.current_month = today.month;
	if (summary != NULL)
	{
		memcpy(state.history.counts, summary->dates, sizeof state.history.counts);
		memcpy(state.history.rep_paths, summary->representative_paths, sizeof state.history.rep_paths);
	}
	else
	{
		memset(state.history.counts, 0, sizeof state.history.counts);
		memset(state.history.rep_paths, 0, sizeof state.history.rep_paths);
	}

	const int32_t start_year = df_setting()->sidebar.history_start_year;
	state.history.start_is_typed = start_year > 0;
	if (state.history.start_is_typed)
	{
		state.history.offered = df_history_range_from_start_year(start_year, state.history.current_year);
	}
	else if (summary != NULL)
	{
		state.history.offered = df_history_auto_range(summary, state.history.current_year);
	}
	else
	{
		state.history.offered.first_year = state.history.current_year - DF_HISTORY_WINDOW_YEARS + 1;
		state.history.offered.last_year = state.history.current_year;
	}

	const float scale = history_scale();
	history_measure(scale);
	const int32_t w = history_pixel_extent().width;
	history_fit_range(w > 0 ? w : (int32_t)lroundf(DF_SIDEBAR_VIS_SIZE * scale));
	state.history.hover_month = -1;
	state.history.generation += 1;
	state.history.chart_invalid = true;
	state.history.retest_hover = true;
}

static bool calendar_chart_begin(df_chart_surface* chart);
static void calendar_chart_draw_cell(df_chart_surface* chart, const df_calendar_chart_cell* cell,
                                     const df_calendar_chart_style* style);
static void calendar_chart_finish(df_chart_surface* chart);

static bool history_rasterize(ld_size extent)
{
	df_chart_surface* chart = &state.history.chart;
	if (!df_chart_surface_prepare(chart, extent) || !calendar_chart_begin(chart))
	{
		return false;
	}

	const ld_rect local = {0, 0, extent.width, extent.height};
	uint64_t window_max = 0;

	for (int32_t year = state.history.range.first_year; year <= state.history.range.last_year; ++year)
	{
		if (!history_offers(year))
		{
			continue;
		}
		const ld_rect back = history_month_bounds(local, year, 11);
		const ld_rect front = history_month_bounds(local, year, 0);
		if (back.right < 0 || front.left >= extent.width)
		{
			continue;
		}
		const int32_t offset = history_offset_of_year(year);
		if (offset < 0 || offset >= DF_MAX_HISTORY_YEARS)
		{
			continue;
		}
		for (int32_t m = 0; m < DF_HIST_COLS; ++m)
		{
			const uint64_t c = (uint64_t)state.history.counts[offset * DF_HIST_COLS + m].created;
			if (c > window_max)
			{
				window_max = c;
			}
		}
	}

	int32_t previous_top[DF_MAX_HISTORY_YEARS];
	for (int32_t i = 0; i < DF_MAX_HISTORY_YEARS; ++i)
	{
		previous_top[i] = INT32_MIN;
	}

	const int32_t ceiling = df_max_i32(1, 2 * state.history.row_height - state.history.depth_y - 2);
	const int32_t min_exposed = df_max_i32(3, state.history.depth_y + 2);
	const uint32_t bg_bgra = bgra_from_ui_color(DF_HISTORY_BACKGROUND);
	const uint32_t fg_bgra = bgra_from_ui_color(DF_HISTORY_TEXT);
	const uint32_t accent_bgra = bgra_from_ui_color(DF_COLOR_COLLECTION_ORANGE);
	const df_calendar_chart_style style = {state.history.depth_x, state.history.depth_y, state.history.gap,
	                                       state.history.lift};

	for (int32_t m = DF_HIST_COLS - 1; m >= 0; --m)
	{
		for (int32_t year = state.history.range.first_year; year <= state.history.range.last_year; ++year)
		{
			const int32_t offset = history_offset_of_year(year);
			const int32_t column = year - state.history.range.first_year;
			if (column < 0 || column >= DF_MAX_HISTORY_YEARS)
			{
				continue;
			}
			const ld_rect cell = history_month_bounds(local, year, m);
			if (cell.bottom > extent.height || cell.right < 0 || cell.left >= extent.width)
			{
				continue;
			}

			const bool known = offset >= 0 && offset < DF_MAX_HISTORY_YEARS;
			const int32_t index = known ? offset * DF_HIST_COLS + m : 0;
			const bool future = !known || !history_offers(year) || history_is_future(year, m);
			const uint64_t count = future ? 0u : (uint64_t)state.history.counts[index].created;
			const double share = df_chart_log_height(count, window_max);
			const bool hovered = !future && state.history.hover_month == index;
			const bool shown = !future && year == state.history.shown_year && (m + 1) == state.history.shown_month;

			const int32_t floor_y = cell.bottom - 1;
			int32_t h_px = share <= 0.0 ? 0 : df_max_i32(1, (int32_t)llround(share * (double)ceiling));

			if (previous_top[column] == INT32_MIN)
			{
				h_px = df_min_i32(h_px, floor_y - state.history.depth_y);
			}
			else
			{
				h_px = df_min_i32(h_px, floor_y - state.history.depth_y - previous_top[column] - min_exposed);
			}
			h_px = df_clamp_i32(h_px, 0, ceiling);
			previous_top[column] = floor_y - h_px - state.history.depth_y;

			uint32_t col = accent_bgra;
			if (!hovered)
			{
				const int32_t tint = future ? 16 : (count > 0 ? 55 + (int32_t)llround(share * 90.0) : 32);
				col = shown ? bgra_lerp(bg_bgra, accent_bgra, 200.0f / 255.0f)
				            : bgra_lerp(bg_bgra, fg_bgra, (float)tint / 255.0f);
			}

			const uint16_t id = future ? DF_CHART_SURFACE_NO_ID : (uint16_t)(DF_HIST_MONTH_BASE + index);
			const df_calendar_chart_cell month = {cell, h_px, col, id, hovered || shown};
			calendar_chart_draw_cell(chart, &month, &style);
		}
	}
	calendar_chart_finish(chart);
	return true;
}

static int32_t history_month_at(ld_pointf at, float scale);

static bool history_rebuild(ld_size extent, float scale)
{
	if (!history_rasterize(extent))
	{
		return false;
	}
	state.history.chart_invalid = false;
	if (state.history.retest_hover && state.view.history.inside && !state.history.tracking)
	{
		const int32_t month = history_month_at(state.view.history.pointer, scale);
		if (month != state.history.hover_month)
		{
			state.history.hover_month = month;
			if (!history_rasterize(extent))
			{
				state.history.chart_invalid = true;
				return false;
			}
		}
		ui_tooltip_refresh(&state.view.view, ID_SIDE_HISTORY);
	}
	state.history.retest_hover = false;
	return true;
}

static void history_paint(const ui_paint_event* p)
{
	const int32_t w = p->pixels.right - p->pixels.left;
	const int32_t h = p->pixels.bottom - p->pixels.top;
	if (w < 8 || h < 4)
	{
		return;
	}

	history_measure(p->scale);
	history_fit_range(w);

	const draw_font font = make_font(p->text, p->scale, 16.0f, 400);
	ld_size lbl_sz = {0, 0};
	if (font != 0)
	{
		char ybuf[16];
		snprintf(ybuf, sizeof ybuf, "%d", state.history.current_year);
		(void)draw_text_measure(p->text, font, DRAW_TEXT_SINGLE_LINE, df_cs(ybuf), 10000, 0, &lbl_sz);
	}
	state.history.label_height = lbl_sz.width <= state.history.year_width * 4 ? lbl_sz.height : 0;
	state.history.top_pad = state.history.label_height + df_max_i32(0, state.history.row_height - 1);

	const ld_size extent = {w, h};
	const int32_t pan_px = (int32_t)llround(state.history.pan_years * (double)state.history.year_width);

	if (state.history.chart_invalid || state.history.rendered_extent.width != extent.width ||
	    state.history.rendered_extent.height != extent.height ||
	    state.history.rendered_gen != state.history.generation ||
	    state.history.rendered_hover != state.history.hover_month ||
	    state.history.rendered_shown_year != state.history.shown_year ||
	    state.history.rendered_shown_month != state.history.shown_month || state.history.rendered_pan_px != pan_px ||
	    state.history.rendered_row_h != state.history.row_height ||
	    state.history.rendered_top_pad != state.history.top_pad ||
	    state.history.rendered_depth != state.history.depth_x)
	{
		if (!history_rebuild(extent, p->scale))
		{
			return;
		}
		upload_image_to_tex(pf_textures(), &state.history.tex, state.history.chart.pixels);
		state.history.rendered_extent = extent;
		state.history.rendered_gen = state.history.generation;
		state.history.rendered_hover = state.history.hover_month;
		state.history.rendered_shown_year = state.history.shown_year;
		state.history.rendered_shown_month = state.history.shown_month;
		state.history.rendered_pan_px = pan_px;
		state.history.rendered_row_h = state.history.row_height;
		state.history.rendered_top_pad = state.history.top_pad;
		state.history.rendered_depth = state.history.depth_x;
	}

	if (state.history.tex.generation != 0)
	{
		ld_rect src = {0, 0, extent.width, extent.height};
		draw_list_image(p->rec, state.history.tex, p->pixels, src, 0, 1.0f, DRAW_SAMPLER_POINT);
	}

	if (state.history.label_height > 0 && font != 0)
	{
		ld_rect hclip = {p->pixels.left, p->pixels.top, p->pixels.right, p->pixels.top + state.history.label_height};
		draw_list_clip_push(p->rec, hclip);
		const draw_color ycol = draw_color_with_alpha(draw_color_from_color32(DF_HISTORY_TEXT), 0.65f);
		for (int32_t year = state.history.range.first_year; year <= state.history.range.last_year; ++year)
		{
			const ld_rect lbl = history_year_label_bounds(p->pixels, year);
			if (lbl.right <= lbl.left || lbl.right < p->pixels.left || lbl.left >= p->pixels.right)
			{
				continue;
			}
			char ybuf[16];
			const int n = snprintf(ybuf, sizeof ybuf, "%d", year);
			if (n > 0)
			{
				const dd_string ys = {(const uint8_t*)ybuf, (size_t)n};
				const draw_text_layout* tl = NULL;
				if (draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, ys,
				                           lbl.right - lbl.left, lbl.bottom - lbl.top, &tl) == DD_OK &&
				    tl != NULL)
				{
					ld_point org = {lbl.left, lbl.top};
					draw_list_text(p->rec, tl, org, ycol, (draw_highlight_view){NULL, 0});
				}
			}
		}
		draw_list_clip_pop(p->rec);
	}
}

static int32_t history_month_at(ld_pointf at, float scale)
{
	const ld_rectf bounds = state.view.history.control.bounds;
	if (state.history.chart_invalid || !ld_rectf_contains((ld_rectf){0, 0, bounds.width, bounds.height}, at))
	{
		return -1;
	}
	const uint16_t id = df_chart_surface_id_at(&state.history.chart,
	                                           (ld_point){(int32_t)(at.x * scale), (int32_t)(at.y * scale)});
	return id >= DF_HIST_MONTH_BASE && id < DF_HIST_MONTH_BASE + DF_HIST_COLS * DF_MAX_HISTORY_YEARS
	           ? (int32_t)(id - DF_HIST_MONTH_BASE)
	           : -1;
}

static void history_set_hover(ui_view* view, int32_t month)
{
	if (state.history.hover_month != month)
	{
		state.history.hover_month = month;
		ui_update(view, ID_SIDE_HISTORY);
		ui_tooltip_refresh(view, ID_SIDE_HISTORY);
	}
}

static void history_open_month(int32_t year, int32_t month, uint16_t mods)
{
	if (state.vs == NULL)
	{
		return;
	}
	const df_date_parts_prop target = (mods & UI_MOD_CTRL) != 0 ? DF_DATE_PARTS_MODIFIED : DF_DATE_PARTS_ORIGINAL;
	df_search s;
	df_search_init(&s);
	(void)df_search_add_day(&s, 0, month + 1, year, target);
	df_view_state_open(state.vs, &s, (dd_view_string){NULL, 0});
}

typedef struct df_hist_month_item
{
	int32_t year;
	int32_t month;
} df_hist_month_item;

static size_t history_keyboard_months(df_hist_month_item* out, size_t cap)
{
	const ld_size size = history_pixel_extent();
	const ld_rect b = {0, 0, size.width, size.height};
	size_t n = 0;
	for (int32_t year = state.history.range.first_year; year <= state.history.range.last_year; ++year)
	{
		const int32_t offset = history_offset_of_year(year);
		if (!history_offers(year) || offset < 0 || offset >= DF_MAX_HISTORY_YEARS)
		{
			continue;
		}
		for (int32_t m = 0; m < DF_HIST_COLS; ++m)
		{
			const ld_rect cell = history_month_bounds(b, year, m);
			if (!history_is_future(year, m) && cell.left >= b.left && cell.right <= b.right && n < cap)
			{
				out[n].year = year;
				out[n].month = m;
				++n;
			}
		}
	}
	return n;
}

/* ---- Globe & Heat Map ---------------------------------------------------------------------------------------- */

static uint32_t globe_area_key(const df_map_location_area* area)
{
	const uint32_t span = (uint32_t)df_max_i32(1, area->cell_span);
	uint32_t tz = 0;
	while ((span >> tz) > 1u && tz < 16u)
	{
		++tz;
	}
	return (uint32_t)area->cell.x | ((uint32_t)area->cell.y << 8) | (tz << 16);
}

static uint32_t globe_area_key_cell(ld_point cell, int32_t cell_span)
{
	const uint32_t span = (uint32_t)df_max_i32(1, cell_span);
	uint32_t tz = 0;
	while ((span >> tz) > 1u && tz < 16u)
	{
		++tz;
	}
	return (uint32_t)cell.x | ((uint32_t)cell.y << 8) | (tz << 16);
}

static df_globe_projection globe_projection(ld_rect logical_bounds)
{
	const int32_t w = logical_bounds.right - logical_bounds.left;
	const int32_t h = logical_bounds.bottom - logical_bounds.top;
	const int32_t radius = df_max_i32(df_min_i32(w, h) / 2 - 1, 1);
	const ld_point center = {(logical_bounds.left + logical_bounds.right) / 2,
	                         (logical_bounds.top + logical_bounds.bottom) / 2};
	return df_globe_projection_make(state.globe.view, center, (double)radius);
}

static ld_rectf globe_expand_bounds(ld_rectf b)
{
	const float w = b.width;
	const float h = b.height;
	const float radius = (w < h ? w : h) * 0.5f;
	float size = radius * 0.25f;
	if (size < 12.0f)
	{
		size = 12.0f;
	}
	if (size > 48.0f)
	{
		size = 48.0f;
	}
	float pad = size / 8.0f;
	if (pad < 1.0f)
	{
		pad = 1.0f;
	}
	ld_rectf r = {b.x + w - size - pad, b.y + h - size - pad, size, size};
	return r;
}

/* The expand button in pixels: one rounded side, so its hover circle is round. */
static ld_rect globe_expand_pixels(ld_rectf exp, ld_rectf bounds, ld_rect pixels, float scale)
{
	const int32_t left = pixels.left + (int32_t)llround((double)(exp.x - bounds.x) * (double)scale);
	const int32_t top = pixels.top + (int32_t)llround((double)(exp.y - bounds.y) * (double)scale);
	const int32_t side = df_max_i32(1, (int32_t)llround((double)exp.width * (double)scale));
	return (ld_rect){left, top, left + side, top + side};
}

static int32_t globe_grab_radius(ld_rectf b)
{
	return df_max_i32((int32_t)(b.height / 8.0f), 4);
}

static int32_t globe_cell_span(void)
{
	const int32_t w = (int32_t)state.view.globe.control.bounds.width;
	return df_map_location_cell_span(DF_HEAT_MAP_WIDTH / 2, w > 0 ? w : DF_SIDEBAR_VIS_SIZE);
}

static void globe_frame_on_collection(void)
{
	if (state.globe.view_is_user_set)
	{
		return;
	}
	df_globe_framer framer;
	df_globe_framer_init(&framer);
	for (size_t i = 0; i < state.globe.locations.count; ++i)
	{
		const df_map_location_area* loc = (const df_map_location_area*)df_array_at(&state.globe.locations, i);
		df_globe_framer_add(&framer, loc->position, (double)loc->count);
	}
	const df_gps framed = df_globe_framer_view(&framer);
	if (!df_gps_is_valid(framed) || df_gps_equal(framed, state.globe.view))
	{
		return;
	}
	state.globe.view = framed;
	state.globe.tex_invalid = true;
}

static void globe_invalidate_stale_language(void)
{
	if (state.vs == NULL || state.vs->item_index == NULL)
	{
		return;
	}
	const int32_t lang_bit = df_location_cache_display_language_bit(state.vs->item_index->locations);
	if (lang_bit == state.globe.resolved_lang_bit)
	{
		return;
	}
	state.globe.resolved_lang_bit = lang_bit;
	df_array_clear(&state.globe.resolved_areas);
	df_array_clear(&state.globe.resolving_keys);
	state.globe.resolved_generation += 1;
	for (size_t i = 0; i < state.globe.locations.count; ++i)
	{
		df_map_location_area* loc = (df_map_location_area*)df_array_at(&state.globe.locations, i);
		loc->name[0] = 0;
	}
}

typedef struct df_globe_resolve_payload
{
	df_map_location_area request;
	uint32_t key;
	uint32_t generation;
	struct df_location_cache* locations;
} df_globe_resolve_payload;

static void globe_resolve_payload_release(void* block)
{
	df_globe_resolve_payload* p = (df_globe_resolve_payload*)block;
	dd_free(df_alloc(), p, sizeof *p);
}

static void globe_resolve_done_ui(void* block)
{
	df_globe_resolve_payload* p = (df_globe_resolve_payload*)block;

	if (p->generation == state.globe.resolved_generation)
	{
		for (size_t i = 0; i < state.globe.resolving_keys.count; ++i)
		{
			const uint32_t k = *(const uint32_t*)df_array_at(&state.globe.resolving_keys, i);
			if (k == p->key)
			{
				df_array_remove(&state.globe.resolving_keys, i);
				break;
			}
		}

		bool updated_memo = false;
		for (size_t i = 0; i < state.globe.resolved_areas.count; ++i)
		{
			df_globe_resolved* res = (df_globe_resolved*)df_array_at(&state.globe.resolved_areas, i);
			if (res->area_key == p->key)
			{
				res->area = p->request;
				updated_memo = true;
				break;
			}
		}
		if (!updated_memo)
		{
			df_globe_resolved* res = (df_globe_resolved*)df_array_push(&state.globe.resolved_areas);
			if (res != NULL)
			{
				res->area_key = p->key;
				res->area = p->request;
			}
		}

		for (size_t i = 0; i < state.globe.locations.count; ++i)
		{
			df_map_location_area* loc = (df_map_location_area*)df_array_at(&state.globe.locations, i);
			if (globe_area_key(loc) == p->key && df_map_location_area_has_same_photo_bounds(loc, &p->request))
			{
				const uint32_t count = loc->count;
				*loc = p->request;
				loc->count = count;
			}
		}

		if (state.vs != NULL)
		{
			(void)df_array_copy(&state.vs->map_locations, &state.globe.locations);
		}
		ui_tooltip_refresh(&state.view.view, ID_SIDE_GLOBE);
	}

	globe_resolve_payload_release(p);
}

static void globe_resolve_worker(void* block)
{
	df_globe_resolve_payload* p = (df_globe_resolve_payload*)block;

	const df_location selected = df_name_map_area(p->locations, &p->request);
	if (selected.id == 0)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)p->request.name, sizeof p->request.name), df_tt(DF_T_LOCATION_REMOTE));
		p->request.place_position = df_gps_empty();
	}
	else
	{
		char qbuf[DF_NAME_CAP];
		const dd_string qn = df_qualified_name(&selected, dd_slice_of((uint8_t*)qbuf, sizeof qbuf));
		(void)df_text_copy(dd_slice_of((uint8_t*)p->request.name, sizeof p->request.name), qn);
		p->request.place_position = selected.position;
	}
	p->request.state = selected.state;
	p->request.country = selected.country;
	p->request.population = selected.population;

	/* Refused, the result is released and the area stays unresolved. */
	(void)df_ui_post_owned(globe_resolve_done_ui, p, globe_resolve_payload_release);
}

static void globe_resolve_area(df_map_location_area* area)
{
	globe_invalidate_stale_language();
	if (area->name[0] != 0 || state.vs == NULL || state.vs->item_index == NULL)
	{
		return;
	}
	const uint32_t key = globe_area_key(area);
	for (size_t i = 0; i < state.globe.resolved_areas.count; ++i)
	{
		const df_globe_resolved* res = (const df_globe_resolved*)df_array_at(&state.globe.resolved_areas, i);
		if (res->area_key == key && df_map_location_area_has_same_photo_bounds(&res->area, area))
		{
			const uint32_t count = area->count;
			*area = res->area;
			area->count = count;
			return;
		}
	}
	for (size_t i = 0; i < state.globe.resolving_keys.count; ++i)
	{
		if (*(const uint32_t*)df_array_at(&state.globe.resolving_keys, i) == key)
		{
			return;
		}
	}

	df_globe_resolve_payload* p = (df_globe_resolve_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (p == NULL)
	{
		return;
	}
	p->request = *area;
	p->key = key;
	p->generation = state.globe.resolved_generation;
	p->locations = state.vs->item_index->locations;

	uint32_t* rk = (uint32_t*)df_array_push(&state.globe.resolving_keys);
	if (rk == NULL)
	{
		dd_free(df_alloc(), p, sizeof *p);
		return;
	}
	*rk = key;

	if (df_async_post_owned(DF_QUEUE_LOCATION, globe_resolve_worker, p, globe_resolve_payload_release) != DD_OK)
	{
		df_array_remove(&state.globe.resolving_keys, state.globe.resolving_keys.count - 1);
	}
}

static bool globe_populate(const df_location_heat_map* summary, const df_array* locations_in)
{
	if (state.globe.surface_original == NULL)
	{
		return false;
	}
	globe_invalidate_stale_language();

	df_array locs;
	df_array_init(&locs, sizeof(df_map_location_area));
	if (locations_in != NULL)
	{
		(void)df_array_copy(&locs, locations_in);
	}

	for (size_t i = 0; i < locs.count; ++i)
	{
		df_map_location_area* loc = (df_map_location_area*)df_array_at(&locs, i);
		const uint32_t key = globe_area_key(loc);
		for (size_t j = 0; j < state.globe.resolved_areas.count; ++j)
		{
			const df_globe_resolved* res = (const df_globe_resolved*)df_array_at(&state.globe.resolved_areas, j);
			if (res->area_key == key && df_map_location_area_has_same_photo_bounds(&res->area, loc))
			{
				const uint32_t count = loc->count;
				*loc = res->area;
				loc->count = count;
				break;
			}
		}
	}

	if (state.vs != NULL)
	{
		(void)df_array_copy(&state.vs->map_locations, &locs);
	}

	const bool locs_changed = locs.count != state.globe.locations.count ||
	                          (locs.count > 0 &&
	                           memcmp(locs.p, state.globe.locations.p, locs.count * sizeof(df_map_location_area)) != 0);
	const bool sum_changed = summary != NULL && memcmp(state.globe.summary.coordinates, summary->coordinates,
	                                                   sizeof state.globe.summary.coordinates) != 0;

	if (!locs_changed && !sum_changed)
	{
		df_array_free(&locs);
		return false;
	}

	if (locs_changed)
	{
		df_array_free(&state.globe.locations);
		state.globe.locations = locs;
		state.globe.hover_location = -1;
		globe_frame_on_collection();
	}
	else
	{
		df_array_free(&locs);
	}

	if (sum_changed)
	{
		state.globe.summary = *summary;
		uint32_t max_coord = 0;
		const size_t heat_len = (size_t)DF_HEAT_MAP_WIDTH * (size_t)DF_HEAT_MAP_HEIGHT;
		for (size_t i = 0; i < heat_len; ++i)
		{
			if (summary->coordinates[i] > max_coord)
			{
				max_coord = summary->coordinates[i];
			}
		}

		if (max_coord == 0)
		{
			if (state.globe.surface != NULL && state.globe.surface != state.globe.surface_original)
			{
				df_image_release(state.globe.surface);
			}
			state.globe.surface = state.globe.surface_original;
		}
		else
		{
			float* heat_strength = (float*)dd_alloc(df_alloc(), heat_len * sizeof(float));
			const ld_size dims = {state.globe.surface_original->pixels.width,
			                      state.globe.surface_original->pixels.height};
			df_image* surf = df_image_create(DD_PIXEL_BGRA8, dims.width, dims.height);

			if (heat_strength != NULL && surf != NULL)
			{
				memset(heat_strength, 0, heat_len * sizeof(float));
				const double denom = log1p((double)(max_coord * 16u > 1u ? max_coord * 16u : 1u));

				for (uint32_t hy = 1; hy < DF_HEAT_MAP_HEIGHT - 1; ++hy)
				{
					for (uint32_t hx = 1; hx < DF_HEAT_MAP_WIDTH - 1; ++hx)
					{
						const size_t ym1 = (size_t)(hy - 1) * DF_HEAT_MAP_WIDTH;
						const size_t y0 = (size_t)hy * DF_HEAT_MAP_WIDTH;
						const size_t yp1 = (size_t)(hy + 1) * DF_HEAT_MAP_WIDTH;
						const uint32_t val = summary->coordinates[ym1 + hx - 1] + summary->coordinates[ym1 + hx] * 2u +
						                     summary->coordinates[ym1 + hx + 1] +
						                     summary->coordinates[y0 + hx - 1] * 2u +
						                     summary->coordinates[y0 + hx] * 4u +
						                     summary->coordinates[y0 + hx + 1] * 2u +
						                     summary->coordinates[yp1 + hx - 1] + summary->coordinates[yp1 + hx] * 2u +
						                     summary->coordinates[yp1 + hx + 1];
						heat_strength[y0 + hx] = val == 0
						                             ? 0.0f
						                             : df_clamp_f32((float)(log1p((double)val) / denom), 0.0f, 1.0f);
					}
				}

				const uint32_t heat_col = bgra_from_ui_color(DF_COLOR_COLLECTION_ORANGE);
				for (int32_t y = 0; y < dims.height; ++y)
				{
					const uint32_t* map_line = (const uint32_t*)(state.globe.surface_original->pixels.pixels +
					                                             (ptrdiff_t)y *
					                                                 state.globe.surface_original->pixels.stride);
					uint32_t* surf_line = (uint32_t*)(surf->pixels.pixels + (ptrdiff_t)y * surf->pixels.stride);
					const size_t hy = (size_t)y * DF_HEAT_MAP_HEIGHT / (size_t)dims.height;
					for (int32_t x = 0; x < dims.width; ++x)
					{
						const size_t hx = (size_t)x * DF_HEAT_MAP_WIDTH / (size_t)dims.width;
						const float str = heat_strength[hy * DF_HEAT_MAP_WIDTH + hx];
						surf_line[x] = str == 0.0f ? map_line[x] : bgra_lerp(map_line[x], heat_col, str);
					}
				}

				if (state.globe.surface != NULL && state.globe.surface != state.globe.surface_original)
				{
					df_image_release(state.globe.surface);
				}
				state.globe.surface = surf;
			}
			else
			{
				if (surf != NULL)
				{
					df_image_release(surf);
				}
			}
			if (heat_strength != NULL)
			{
				dd_free(df_alloc(), heat_strength, heat_len * sizeof(float));
			}
		}

		df_globe_renderer_set_source(&state.globe.renderer, state.globe.surface);
		state.globe.tex_invalid = true;
	}

	return true;
}

static void globe_update_marker(draw_textures* textures, int32_t diameter)
{
	const uint32_t clr = bgra_from_ui_color(DF_COLOR_COLLECTION_ORANGE) & UINT32_C(0x00FFFFFF);
	if (state.globe.marker_tex.generation != 0 && state.globe.marker_size == diameter &&
	    state.globe.marker_color == clr)
	{
		return;
	}
	df_image* surf = df_image_create(DD_PIXEL_BGRA8, diameter, diameter);
	if (surf == NULL)
	{
		return;
	}
	const double centre = (double)(diameter - 1) * 0.5;
	const double radius = (double)diameter * 0.5;
	for (int32_t y = 0; y < diameter; ++y)
	{
		uint32_t* line = (uint32_t*)(surf->pixels.pixels + (ptrdiff_t)y * surf->pixels.stride);
		for (int32_t x = 0; x < diameter; ++x)
		{
			const double dx = (double)x - centre;
			const double dy = (double)y - centre;
			const double dist = sqrt(dx * dx + dy * dy);
			const double edge = df_clamp_f64(radius - dist + 0.5, 0.0, 1.0);
			const double ring = (dist / radius - 0.82) / 0.13;
			const double alpha = df_clamp_f64((0.20 + 0.68 * exp(-0.5 * ring * ring)) * edge, 0.0, 1.0);
			const uint32_t scale = (uint32_t)(alpha * 256.0);
			const uint32_t rb = (((clr & UINT32_C(0x00FF00FF)) * scale) >> 8) & UINT32_C(0x00FF00FF);
			const uint32_t g = (((clr & UINT32_C(0x0000FF00)) * scale) >> 8) & UINT32_C(0x0000FF00);
			line[x] = ((uint32_t)llround(alpha * 255.0) << 24) | rb | g;
		}
	}
	upload_image_to_tex(textures, &state.globe.marker_tex, surf);
	df_image_release(surf);
	state.globe.marker_size = diameter;
	state.globe.marker_color = clr;
}

static void globe_paint(const ui_paint_event* p)
{
	const int32_t w = p->pixels.right - p->pixels.left;
	const int32_t h = p->pixels.bottom - p->pixels.top;
	if (w < 4 || h < 4)
	{
		return;
	}
	const ld_size extent = {w, h};
	draw_textures* textures = pf_textures();

	if (df_globe_renderer_is_ready(&state.globe.renderer))
	{
		if (state.globe.tex_invalid || state.globe.rendered_extent.width != extent.width ||
		    state.globe.rendered_extent.height != extent.height)
		{
			if (state.globe.globe_surface == NULL || state.globe.globe_surface->pixels.width != extent.width ||
			    state.globe.globe_surface->pixels.height != extent.height)
			{
				if (state.globe.globe_surface != NULL)
				{
					df_image_release(state.globe.globe_surface);
				}
				state.globe.globe_surface = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
			}
			if (state.globe.globe_surface != NULL)
			{
				const ld_rect local_r = {0, 0, extent.width, extent.height};
				const df_globe_projection proj = globe_projection(local_r);
				if (df_globe_renderer_render(&state.globe.renderer, state.globe.globe_surface->pixels, &proj, NULL,
				                             NULL))
				{
					upload_image_to_tex(textures, &state.globe.tex, state.globe.globe_surface);
					state.globe.rendered_extent = extent;
					state.globe.tex_invalid = false;
				}
			}
		}

		if (state.globe.tex.generation != 0)
		{
			ld_rect src = {0, 0, extent.width, extent.height};
			draw_list_image(p->rec, state.globe.tex, p->pixels, src, 0, 1.0f, DRAW_SAMPLER_POINT);
		}

		if (state.globe.hover_location >= 0 && (size_t)state.globe.hover_location < state.globe.locations.count)
		{
			const df_map_location_area* loc = (const df_map_location_area*)
				df_array_at(&state.globe.locations, (size_t)state.globe.hover_location);
			const df_globe_projection proj = globe_projection(p->pixels);
			ld_point at;
			if (df_globe_projection_project(&proj, loc->position, &at, NULL))
			{
				const int32_t diam = globe_grab_radius(state.view.globe.control.bounds);
				const int32_t diam_px = df_max_i32(4, (int32_t)llround((double)diam * (double)p->scale));
				globe_update_marker(textures, diam_px);
				if (state.globe.marker_tex.generation != 0)
				{
					ld_rect dst = {at.x - diam_px / 2, at.y - diam_px / 2, at.x - diam_px / 2 + diam_px,
					               at.y - diam_px / 2 + diam_px};
					ld_rect src = {0, 0, diam_px, diam_px};
					draw_list_image(p->rec, state.globe.marker_tex, dst, src, 0, 1.0f, DRAW_SAMPLER_BILINEAR);
				}
			}
		}
	}

	const ld_rectf exp_f = globe_expand_bounds(state.view.globe.control.bounds);
	const ld_rectf bf = state.view.globe.control.bounds;
	const ld_rect exp_px = globe_expand_pixels(exp_f, bf, p->pixels, p->scale);
	if (state.globe.expand_hovered)
	{
		draw_list_fill_ellipse(p->rec, exp_px, draw_color_from_color32(sidebar_accent_ui_color()));
	}
	const draw_font icon_f = make_icon_font(p->text, p->scale, exp_f.width * 0.6f);
	if (icon_f != 0)
	{
		uint8_t ibuf[8];
		const dd_string is = icon_utf8(DF_ICON_WORLD, dd_slice_of(ibuf, sizeof ibuf));
		const draw_text_layout* tl = NULL;
		if (draw_text_layout_build(p->text, p->scratch, icon_f, DRAW_TEXT_SINGLE_LINE, is, INT32_MAX, 0, &tl) ==
		        DD_OK &&
		    tl != NULL)
		{
			draw_list_text(p->rec, tl, df_icon_origin(exp_px, tl), draw_color_from_color32(sidebar_fg_ui_color()),
			               (draw_highlight_view){NULL, 0});
		}
	}
}

/* ---- Face Row ------------------------------------------------------------------------------------------------ */

static int32_t face_row_shown_count(ld_rectf r, float gap)
{
	const float edge = r.height;
	const float room = r.width - edge - gap;
	const float denom = edge + gap > 1.0f ? edge + gap : 1.0f;
	const int32_t fit = (int32_t)((room + gap) / denom);
	return df_clamp_i32(fit, 0, (int32_t)state.face_row.sources.count);
}

static size_t face_row_parts(ld_rectf r, float gap, ld_rectf* out, size_t cap)
{
	const float edge = r.height;
	const int32_t count = face_row_shown_count(r, gap);
	size_t n = 0;
	for (int32_t i = 0; i < count && n < cap; ++i)
	{
		const float x = r.x + (float)i * (edge + gap);
		out[n++] = (ld_rectf){x, r.y, edge, edge};
	}
	if (n < cap)
	{
		out[n++] = (ld_rectf){r.x + r.width - edge, r.y, edge, edge};
	}
	return n;
}

static int32_t face_row_part_at(ld_pointf loc, ld_rectf r, float gap)
{
	ld_rectf parts[DF_FACE_ROW_CAP + 1];
	const size_t n = face_row_parts(r, gap, parts, DF_FACE_ROW_CAP + 1);
	for (size_t i = 0; i < n; ++i)
	{
		if (loc.x >= parts[i].x && loc.x < parts[i].x + parts[i].width && loc.y >= parts[i].y &&
		    loc.y < parts[i].y + parts[i].height)
		{
			return (int32_t)i;
		}
	}
	return -1;
}

static void face_row_act(int32_t part)
{
	if (part < 0)
	{
		return;
	}
	const int32_t shown = face_row_shown_count(state.view.face_row.control.bounds, 4.0f);
	if (part == shown)
	{
		df_frame_invoke(DF_CMD_FACES);
	}
	else if ((size_t)part < state.face_row.sources.count && state.vs != NULL)
	{
		const df_face_row_source* src = (const df_face_row_source*)df_array_at(&state.face_row.sources, (size_t)part);
		df_search s;
		df_search_init(&s);
		if (df_search_parse(src->search, &s) == DD_OK)
		{
			df_view_state_open(state.vs, &s, (dd_view_string){NULL, 0});
		}
	}
}

typedef struct df_face_tile_job
{
	df_index_state* index;
	uint64_t generation;
	df_face_row_source sources[DF_FACE_ROW_CAP];
	size_t count;
	const df_image* tiles[DF_FACE_ROW_CAP];
} df_face_tile_job;

static void face_tile_job_release(void* block)
{
	df_face_tile_job* job = (df_face_tile_job*)block;
	for (size_t i = 0; i < DF_FACE_ROW_CAP; ++i)
	{
		if (job->tiles[i] != NULL)
		{
			df_image_release(job->tiles[i]);
		}
	}
	dd_free(df_alloc(), job, sizeof *job);
}

static void face_row_tiles_done_ui(void* block)
{
	df_face_tile_job* job = (df_face_tile_job*)block;

	if (job->generation == state.face_row.generation)
	{
		draw_textures* textures = pf_textures();
		for (size_t i = 0; i < DF_FACE_ROW_CAP; ++i)
		{
			if (state.face_row.surfaces[i] != NULL)
			{
				df_image_release(state.face_row.surfaces[i]);
				state.face_row.surfaces[i] = NULL;
			}
			if (state.face_row.textures[i].generation != 0 && textures != NULL)
			{
				draw_textures_remove(textures, state.face_row.textures[i]);
				state.face_row.textures[i].index = 0;
				state.face_row.textures[i].generation = 0;
			}
			if (i < job->count)
			{
				state.face_row.surfaces[i] = job->tiles[i];
				job->tiles[i] = NULL; /* moved out: the release skips it */
			}
		}
		ui_update(&state.view.view, ID_SIDE_FACE_ROW);
		ui_tooltip_refresh(&state.view.view, ID_SIDE_FACE_ROW);
	}

	face_tile_job_release(job);
}

static void face_row_tiles_worker(void* block)
{
	df_face_tile_job* job = (df_face_tile_job*)block;

	df_files ff;
	df_files_init(&ff);
	for (size_t i = 0; i < job->count; ++i)
	{
		const df_face_row_source* s = &job->sources[i];
		df_index_file item;
		memset(&item, 0, sizeof item);
		if (!df_index_state_find_item(job->index, s->path, &item) || item.ft == NULL)
		{
			continue;
		}
		if (item.ft->group != &df_file_group_photo && !s->has_frame_ms)
		{
			continue;
		}
		const double scale = df_rectd_has_area(s->area)
		                         ? (s->area.width > s->area.height ? s->area.width : s->area.height) * 1.6
		                         : 1.0;
		const double raw_bound = ceil((double)DF_FACE_TILE_EDGE / (scale > 0.001 ? scale : 0.001));
		const int32_t bound = (int32_t)df_clamp_f64(raw_bound, (double)DF_FACE_TILE_EDGE,
		                                            (double)df_faces_defaults()->decode_edge);
		const ld_size bound_sz = {bound, bound};
		const df_image* decoded = df_decode_face_source(&ff, s->path, item.ft, s->has_frame_ms,
		                                                s->has_frame_ms ? s->frame_ms : 0u, bound_sz);
		if (decoded != NULL)
		{
			job->tiles[i] = df_faces_cut_tile(decoded, s->area, DF_FACE_TILE_EDGE);
			df_image_release(decoded);
		}
	}
	df_files_free(&ff);

	/* Refused, the tiles are released: no window is open to show them. */
	(void)df_ui_post_owned(face_row_tiles_done_ui, job, face_tile_job_release);
}

static void face_row_populate(const df_array* sources_in)
{
	const size_t new_n = sources_in->count < DF_FACE_ROW_CAP ? sources_in->count : DF_FACE_ROW_CAP;
	bool exact_same = (new_n == state.face_row.sources.count);
	bool same_faces = exact_same;

	for (size_t i = 0; i < new_n && (exact_same || same_faces); ++i)
	{
		const df_face_row_source* a = (const df_face_row_source*)df_array_at(sources_in, i);
		const df_face_row_source* b = (const df_face_row_source*)df_array_at(&state.face_row.sources, i);
		if (!dd_string_eq(a->path, b->path) || a->area.x != b->area.x || a->area.y != b->area.y ||
		    a->area.width != b->area.width || a->area.height != b->area.height || a->has_frame_ms != b->has_frame_ms ||
		    a->frame_ms != b->frame_ms)
		{
			same_faces = false;
			exact_same = false;
		}
		else if (!dd_string_eq(a->name, b->name) || a->pictures != b->pictures || a->suggested != b->suggested ||
		         !dd_string_eq(a->search, b->search))
		{
			exact_same = false;
		}
	}

	if (exact_same)
	{
		return;
	}

	state.face_row.pressed = 0;
	df_array_clear(&state.face_row.sources);
	for (size_t i = 0; i < new_n; ++i)
	{
		const df_face_row_source* src = (const df_face_row_source*)df_array_at(sources_in, i);
		df_face_row_source* dst = (df_face_row_source*)df_array_push(&state.face_row.sources);
		if (dst != NULL)
		{
			*dst = *src;
		}
	}
	ui_update(&state.view.view, ID_SIDE_FACE_ROW);

	if (same_faces)
	{
		return;
	}

	state.face_row.generation += 1;
	draw_textures* textures = pf_textures();
	for (size_t i = 0; i < DF_FACE_ROW_CAP; ++i)
	{
		if (state.face_row.surfaces[i] != NULL)
		{
			df_image_release(state.face_row.surfaces[i]);
			state.face_row.surfaces[i] = NULL;
		}
		if (state.face_row.textures[i].generation != 0 && textures != NULL)
		{
			draw_textures_remove(textures, state.face_row.textures[i]);
			state.face_row.textures[i].index = 0;
			state.face_row.textures[i].generation = 0;
		}
	}

	if (new_n == 0 || state.vs == NULL || state.vs->item_index == NULL)
	{
		return;
	}

	df_face_tile_job* job = (df_face_tile_job*)dd_alloc(df_alloc(), sizeof *job);
	if (job == NULL)
	{
		return;
	}
	memset(job, 0, sizeof *job);
	job->index = state.vs->item_index;
	job->generation = state.face_row.generation;
	job->count = new_n;
	for (size_t i = 0; i < new_n; ++i)
	{
		job->sources[i] = *(const df_face_row_source*)df_array_at(&state.face_row.sources, i);
	}

	/* Refused, the job is released: no tiles are cut for this row. */
	(void)df_async_post_owned(DF_QUEUE_THUMBNAIL_DECODE, face_row_tiles_worker, job, face_tile_job_release);
}

static void face_row_paint(const ui_paint_event* p)
{
	const ld_rectf bf = state.view.face_row.control.bounds;
	ld_rectf parts[DF_FACE_ROW_CAP + 1];
	const size_t n = face_row_parts(bf, 4.0f, parts, DF_FACE_ROW_CAP + 1);
	const int32_t shown = face_row_shown_count(bf, 4.0f);
	const int32_t radius = df_max_i32(2, (int32_t)llround(4.0 * (double)p->scale));
	const uint32_t fg = sidebar_fg_ui_color();
	const uint32_t dim = (fg & UINT32_C(0x00FFFFFF)) | UINT32_C(0x99000000);
	draw_textures* textures = pf_textures();
	const draw_font icon_f = make_icon_font(p->text, p->scale, 16.0f);

	for (size_t i = 0; i < n; ++i)
	{
		const ld_rect sq = {
			p->pixels.left + (int32_t)llround((double)(parts[i].x - bf.x) * (double)p->scale),
			p->pixels.top + (int32_t)llround((double)(parts[i].y - bf.y) * (double)p->scale),
			p->pixels.left + (int32_t)llround((double)(parts[i].x + parts[i].width - bf.x) * (double)p->scale),
			p->pixels.top + (int32_t)llround((double)(parts[i].y + parts[i].height - bf.y) * (double)p->scale),
		};
		const bool hov = ((int32_t)i == state.face_row.hover || (int32_t)i == state.face_row.kbd_index);

		if ((int32_t)i == shown)
		{
			const uint32_t bg = (fg & UINT32_C(0x00FFFFFF)) | (hov ? UINT32_C(0x33000000) : UINT32_C(0x1A000000));
			draw_list_fill_rounded_rect(p->rec, sq, radius, draw_color_from_color32(bg));
			if (icon_f != 0)
			{
				uint8_t ibuf[8];
				const dd_string is = icon_utf8(DF_ICON_ALBUM_ARTIST, dd_slice_of(ibuf, sizeof ibuf));
				const draw_text_layout* tl = NULL;
				if (draw_text_layout_build(p->text, p->scratch, icon_f, DRAW_TEXT_SINGLE_LINE_CENTRE, is,
				                           sq.right - sq.left, sq.bottom - sq.top, &tl) == DD_OK &&
				    tl != NULL)
				{
					ld_point org = {sq.left, sq.top};
					draw_list_text(p->rec, tl, org, draw_color_from_color32(fg), (draw_highlight_view){NULL, 0});
				}
			}
			continue;
		}

		if (state.face_row.surfaces[i] != NULL && state.face_row.textures[i].generation == 0 && textures != NULL)
		{
			upload_image_to_tex(textures, &state.face_row.textures[i], state.face_row.surfaces[i]);
		}

		if (state.face_row.textures[i].generation != 0 && state.face_row.surfaces[i] != NULL)
		{
			const ld_rect src = {0, 0, state.face_row.surfaces[i]->pixels.width,
			                     state.face_row.surfaces[i]->pixels.height};
			draw_list_image(p->rec, state.face_row.textures[i], sq, src, radius, 1.0f, DRAW_SAMPLER_BILINEAR);
		}
		else if (icon_f != 0)
		{
			uint8_t ibuf[8];
			const dd_string is = icon_utf8(DF_ICON_PERSON, dd_slice_of(ibuf, sizeof ibuf));
			const draw_text_layout* tl = NULL;
			if (draw_text_layout_build(p->text, p->scratch, icon_f, DRAW_TEXT_SINGLE_LINE_CENTRE, is,
			                           sq.right - sq.left, sq.bottom - sq.top, &tl) == DD_OK &&
			    tl != NULL)
			{
				ld_point org = {sq.left, sq.top};
				draw_list_text(p->rec, tl, org, draw_color_from_color32(dim), (draw_highlight_view){NULL, 0});
			}
		}

		if (hov)
		{
			const int32_t ring = df_max_i32(1, (int32_t)llround(2.0 * (double)p->scale));
			const ld_rect outer = {sq.left - ring, sq.top - ring, sq.right + ring, sq.bottom + ring};
			const draw_color rcol = draw_color_from_color32((fg & UINT32_C(0x00FFFFFF)) | UINT32_C(0xCC000000));
			draw_list_fill_border(p->rec, sq, outer, rcol, rcol);
		}
	}
}

/* ---- Application Logo Lockup --------------------------------------------------------------------------------- */

void df_app_logo_init(df_app_logo* self, bool interactive, bool show_plasma, double logo_scale)
{
	memset(self, 0, sizeof *self);
	(void)df_text_copy(dd_slice_of((uint8_t*)self->text, sizeof self->text), df_cs("Diffractor"));
	self->interactive = interactive;
	self->show_plasma = show_plasma;
	self->logo_scale = logo_scale > 0.0 ? logo_scale : 1.0;
	self->plasma_dirty = true;
	df_plasma_init(&self->plasma, df_plasma_bgrx_from_ui_color(sidebar_bg_ui_color()));
}

void df_app_logo_set_text(df_app_logo* self, dd_string text)
{
	(void)df_text_copy(dd_slice_of((uint8_t*)self->text, sizeof self->text), text);
}

ld_sizef df_app_logo_measure(draw_text_cache* text, float scale, const df_app_logo* self, float width_limit)
{
	const draw_font font = make_font(text, scale, 14.0f, 600);
	draw_font_info fi;
	memset(&fi, 0, sizeof fi);
	if (font != 0)
	{
		(void)draw_font_metrics(text, font, &fi);
	}
	const float line_h = fi.height > 0 ? (float)fi.height / scale : 20.0f;
	const float pad2 = 8.0f;
	const float logo_box = (float)llround(((double)line_h + (double)pad2) * self->logo_scale);
	const dd_string txt = df_text_of(dd_view_of((const uint8_t*)self->text, sizeof self->text));
	if (txt.len == 0)
	{
		const float sz = width_limit < logo_box ? width_limit : logo_box;
		return (ld_sizef){sz, sz};
	}
	ld_size tsz = {0, 0};
	if (font != 0)
	{
		const int32_t avail_px = df_max_i32(0, (int32_t)((width_limit - logo_box - pad2) * scale));
		(void)draw_text_measure(text, font, DRAW_TEXT_SINGLE_LINE, txt, avail_px, 0, &tsz);
	}
	const float tw = (float)tsz.width / scale;
	const float th = (float)tsz.height / scale;
	const float w = logo_box + pad2 + tw;
	return (ld_sizef){w < width_limit ? w : width_limit, logo_box > th ? logo_box : th};
}

void df_app_logo_paint(df_app_logo* self, const ui_paint_event* p, ld_rectf bounds, draw_color fg, float alpha)
{
	(void)bounds;
	const int32_t w = p->pixels.right - p->pixels.left;
	const int32_t h = p->pixels.bottom - p->pixels.top;
	if (w <= 0 || h <= 0)
	{
		return;
	}
	if (self->background_color.a > 0.0f)
	{
		draw_list_fill_rounded_rect(p->rec, p->pixels, (int32_t)(4.0f * p->scale), self->background_color);
	}

	const ld_rect logo_bounds = {p->pixels.left, p->pixels.top, p->pixels.left + h, p->pixels.bottom};
	draw_textures* textures = pf_textures();

	if (self->show_plasma && textures != NULL)
	{
		self->plasma_extent = (ld_size){logo_bounds.right - logo_bounds.left, logo_bounds.bottom - logo_bounds.top};
		if (self->plasma_tex.generation == 0 || self->plasma_dirty)
		{
			upload_image_to_tex(textures, &self->plasma_tex, NULL);
			const dd_image_view pv = df_plasma_pixels(&self->plasma);
			if (self->plasma_tex.generation == 0)
			{
				(void)draw_textures_put(textures, pv, &self->plasma_tex);
			}
			else
			{
				(void)df_plasma_render_to(&self->plasma, textures, self->plasma_tex);
			}
			self->plasma_dirty = false;
		}
		if (self->plasma_tex.generation != 0)
		{
			df_plasma_draw(p->rec, self->plasma_tex, logo_bounds, alpha);
		}
	}

	const int32_t logo_box = df_min_i32(logo_bounds.right - logo_bounds.left, logo_bounds.bottom - logo_bounds.top);
	const int32_t logo_size = self->show_plasma ? (int32_t)llround((double)logo_box * 0.8) : logo_box;
	if (logo_size > 0 && (self->logo_tex.generation == 0 || self->logo_size != logo_size) && textures != NULL)
	{
		df_image* logo_surf = df_image_create(DD_PIXEL_BGRA8, logo_size, logo_size);
		if (logo_surf != NULL)
		{
			df_fill_app_logo(logo_surf->pixels);
			upload_image_to_tex(textures, &self->logo_tex, logo_surf);
			df_image_release(logo_surf);
			self->logo_size = logo_size;
		}
	}
	if (self->logo_tex.generation != 0)
	{
		const int32_t lx = logo_bounds.left + ((logo_bounds.right - logo_bounds.left) - self->logo_size) / 2;
		const int32_t ly = logo_bounds.top + ((logo_bounds.bottom - logo_bounds.top) - self->logo_size) / 2;
		const ld_rect dst = {lx, ly, lx + self->logo_size, ly + self->logo_size};
		const ld_rect src = {0, 0, self->logo_size, self->logo_size};
		draw_list_image(p->rec, self->logo_tex, dst, src, 0, alpha, DRAW_SAMPLER_BILINEAR);
	}

	if (self->show_plasma)
	{
		const int32_t pad = df_max_i32(1, (int32_t)llround(1.0 * (double)p->scale));
		const ld_rect outer = {logo_bounds.left - pad, logo_bounds.top - pad, logo_bounds.right + pad,
		                       logo_bounds.bottom + pad};
		const draw_color bcol = draw_color_from_color32(UINT32_C(0xFF404040));
		draw_list_fill_border(p->rec, logo_bounds, outer, bcol, bcol);
	}

	const dd_string txt = df_text_of(dd_view_of((const uint8_t*)self->text, sizeof self->text));
	if (txt.len > 0)
	{
		const int32_t pad2 = (int32_t)llround(8.0 * (double)p->scale);
		const int32_t tx = logo_bounds.right + pad2;
		const int32_t tw = p->pixels.right - tx;
		const draw_font font = make_font(p->text, p->scale, 14.0f, 600);
		if (tw > 0 && font != 0)
		{
			const draw_text_layout* tl = NULL;
			if (draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE, txt, tw, h, &tl) == DD_OK &&
			    tl != NULL)
			{
				const ld_point org = {tx, p->pixels.top};
				draw_list_text(p->rec, tl, org, fg, (draw_highlight_view){NULL, 0});
			}
		}
	}
}

bool df_app_logo_step_plasma(df_app_logo* self, double time_now, bool jobs_active, bool drift)
{
	if (!df_plasma_step(&self->plasma, time_now, jobs_active, drift))
	{
		return false;
	}
	draw_textures* textures = pf_textures();
	if (self->plasma_tex.generation != 0 && self->plasma_extent.width > 0 && self->plasma_extent.height > 0 &&
	    textures != NULL)
	{
		(void)df_plasma_render_to(&self->plasma, textures, self->plasma_tex);
		self->plasma_dirty = false;
	}
	else
	{
		self->plasma_dirty = true;
	}
	return true;
}

bool df_app_logo_can_redraw_plasma(const df_app_logo* self)
{
	return self->plasma_tex.generation != 0 && self->plasma_extent.width > 0 && self->plasma_extent.height > 0 &&
	       !self->plasma_dirty;
}

bool df_app_logo_plasma_is_active(const df_app_logo* self)
{
	return df_plasma_is_active(&self->plasma);
}

bool df_app_logo_hover(df_app_logo* self, bool value)
{
	const bool changed = self->hover != value;
	self->hover = value;
	df_plasma_set_hover(&self->plasma, value);
	if (!changed)
	{
		return false;
	}
	self->background_target = value ? draw_color_from_color32(UINT32_C(0x28FFFFFF))
	                                : (draw_color){0.0f, 0.0f, 0.0f, 0.0f};
	return true;
}

bool df_app_logo_step_background(df_app_logo* self)
{
	const uint32_t cur_col = draw_color_to_color32(self->background_color);
	const uint32_t tgt_col = draw_color_to_color32(self->background_target);
	if (cur_col == tgt_col)
	{
		return false;
	}
	if (!df_render_animations_enabled())
	{
		self->background_color = self->background_target;
		return true;
	}
	const uint32_t cur_a = (cur_col >> 24) & 0xFFu;
	const uint32_t tgt_a = (tgt_col >> 24) & 0xFFu;
	uint32_t next_a = tgt_a;
	if (cur_a < tgt_a)
	{
		next_a = cur_a + 8u < tgt_a ? cur_a + 8u : tgt_a;
	}
	else if (cur_a > tgt_a)
	{
		next_a = cur_a > tgt_a + 8u ? cur_a - 8u : tgt_a;
	}
	self->background_color = draw_color_from_color32((next_a << 24) | UINT32_C(0x00FFFFFF));
	return true;
}

void df_app_logo_free_graphics_resources(df_app_logo* self)
{
	draw_textures* textures = pf_textures();
	if (textures != NULL)
	{
		if (self->plasma_tex.generation != 0)
		{
			draw_textures_remove(textures, self->plasma_tex);
		}
		if (self->logo_tex.generation != 0)
		{
			draw_textures_remove(textures, self->logo_tex);
		}
	}
	self->plasma_tex.index = 0;
	self->plasma_tex.generation = 0;
	self->logo_tex.index = 0;
	self->logo_tex.generation = 0;
	self->plasma_extent = (ld_size){0, 0};
	self->plasma_dirty = true;
	self->logo_size = 0;
}

/* ---- Row Factory, Building & Counting ------------------------------------------------------------------------ */

static void row_refresh_badge(df_sidebar_row* r)
{
	if (r->is_drive)
	{
		char ubuf[64];
		char cbuf[64];
		char sbuf[160];
		const dd_string us = sidebar_format_bytes(r->drive_used, dd_slice_of(ubuf, sizeof ubuf));
		const dd_string cs = sidebar_format_bytes(r->drive_capacity, dd_slice_of(cbuf, sizeof cbuf));
		const int n = snprintf(sbuf, sizeof sbuf, "%.*s / %.*s", (int)us.len, (const char*)us.p, (int)cs.len,
		                       (const char*)cs.p);
		if (n > 0)
		{
			r->badge = df_intern((dd_string){(const uint8_t*)sbuf, (size_t)n});
		}
		return;
	}
	if (!r->summary_known)
	{
		r->badge = df_tt(DF_T_LOADING);
		return;
	}
	char buf[64];
	const dd_string s = format_total_text(df_file_group_histogram_total_items(&r->summary), false,
	                                      dd_slice_of(buf, sizeof buf));
	r->badge = df_intern(s);
}

static df_file_group_histogram eval_row_sum(df_index_state* index, const df_sidebar_row* r, const df_search* search,
                                            const df_cancel* cancel, uint32_t cancel_gen)
{
	switch (r->sum_kind)
	{
	case DF_SUM_COUNT_MATCHES:
		return df_index_state_count_matches(index, search, cancel, cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);
	case DF_SUM_TAG: return df_index_state_tag_summary(index, r->sum_arg);
	case DF_SUM_RATING: return df_index_state_rating_summary(index, r->sum_rating);
	case DF_SUM_LABEL: return df_index_state_label_summary(index, r->sum_arg);
	case DF_SUM_MEDIA: return df_index_state_media_summary(index, r->sum_media, r->sum_arg);
	case DF_SUM_NONE: break;
	}
	df_file_group_histogram empty;
	memset(&empty, 0, sizeof empty);
	return empty;
}

static void count_one_row(df_index_state* index, df_search_counter* counter, df_sidebar_row* r, const df_search* search,
                          const df_cancel* cancel, uint32_t cancel_gen, bool indexed)
{
	if (indexed && !df_search_has_selector(search) && !df_search_has_related(search))
	{
		r->summary = df_search_counter_count(counter, search, cancel, cancel_gen);
		r->summary_known = true;
	}
	else if (!indexed && r->sum_is_cheap && r->sum_kind != DF_SUM_NONE)
	{
		r->summary = eval_row_sum(index, r, search, cancel, cancel_gen);
		r->summary_known = true;
	}
}

typedef struct df_existing_summary
{
	uint64_t hash; /* the row's key */
	dd_string key; /* interned */
	df_file_group_histogram counts;
	bool known;
} df_existing_summary;

static void apply_existing_summary(df_sidebar_row* r, const df_array* existing)
{
	for (size_t i = 0; i < existing->count; ++i)
	{
		const df_existing_summary* ex = (const df_existing_summary*)df_array_at(existing, i);
		if (ex->hash == r->key && df_text_ieq(ex->key, r->row_key))
		{
			r->summary = ex->counts;
			r->summary_known = ex->known;
			return;
		}
	}
}

/* Starts a row and the search it will open; push_row packs the search into the row. */
static void init_sidebar_row(df_sidebar_row* r, df_search* search, dd_string key_str, const df_array* existing)
{
	memset(r, 0, sizeof *r);
	df_search_init(search);
	r->row_key = df_intern(key_str);
	r->key = df_hash_string_nocase(r->row_key);
	apply_existing_summary(r, existing);
}

/* Appends r, opening search, to rows. Refused, the row is left out. */
static void push_row(df_array* rows, const df_sidebar_row* r, const df_search* search)
{
	const df_packed_search* packed = df_packed_search_create(df_alloc_for(DF_MEMORY_SIDEBAR), search);
	df_sidebar_row* pushed = packed != NULL ? (df_sidebar_row*)df_array_push(rows) : NULL;
	if (pushed == NULL)
	{
		df_packed_search_release(packed);
		return;
	}
	*pushed = *r;
	pushed->search = packed;
}

static void free_rows(df_array* rows)
{
	for (size_t i = 0; i < rows->count; ++i)
	{
		df_packed_search_release(((const df_sidebar_row*)df_array_at(rows, i))->search);
	}
	df_array_free(rows);
}

typedef struct df_sidebar_rebuild_job
{
	uint32_t first[SIDE_GROUPS + 1];
	df_index_state* index;
	uint64_t request_id;
	df_settings_sidebar cfg;
	df_array favorite_searches; /* df_favorite_search */
	char favorite_tags[DF_TAGS_TEXT_CAP];
	df_array existing;    /* df_existing_summary */
	df_array drives;      /* df_sidebar_drive */
	df_array rows;        /* df_sidebar_row */
	df_array sections;    /* ui_section */
	df_array top_people;  /* df_face_row_source */
	df_array root_totals; /* df_folder_total */
	df_array globe_reps;  /* df_globe_rep */
	int32_t globe_span;
	uint64_t folder_count;
} df_sidebar_rebuild_job;

static void free_rebuild_job(df_sidebar_rebuild_job* job)
{
	if (job == NULL)
	{
		return;
	}
	df_array_free(&job->favorite_searches);
	df_array_free(&job->existing);
	df_array_free(&job->drives);
	free_rows(&job->rows);
	df_array_free(&job->sections);
	df_array_free(&job->top_people);
	df_array_free(&job->root_totals);
	df_array_free(&job->globe_reps);
	dd_free(df_alloc(), job, sizeof *job);
}

static void sidebar_compose_chrome(void)
{
	const df_settings* st = df_setting();
	ui_show(&state.view.view, ID_SIDE_INDEX_BANNER, state.show_indexing_control);
	ui_show(&state.view.view, ID_SIDE_PIE, st->sidebar.show_total_items);
	ui_show(&state.view.view, ID_SIDE_GLOBE, st->sidebar.show_world_map);
	ui_show(&state.view.view, ID_SIDE_HISTORY, st->sidebar.show_history);
	ui_show(&state.view.view, ID_SIDE_FACE_ROW_OFF, state.show_face_switch);
	ui_show(&state.view.view, ID_SIDE_FACE_BANNER, state.show_face_indexing_control);
	ui_show(&state.view.view, ID_SIDE_FACE_ROW, !state.show_face_switch);
}

static bool sidebar_list_id(uint32_t id)
{
	return id >= ID_SIDE_ROWS && id < ID_SIDE_ROWS + SIDE_GROUPS;
}

static void sidebar_rating_bars(void)
{
	const ui_binding* ratings = &state.view.rows[SIDE_RATINGS].items.binding;
	df_sidebar_row* rows = ratings->records;
	uint64_t peak = 0;
	for (uint32_t i = 0; i < ratings->count; ++i)
	{
		const uint64_t count = df_file_group_histogram_total_items(&rows[i].summary).count;
		if (rows[i].rating != 0 && count > peak)
		{
			peak = count;
		}
	}
	for (uint32_t i = 0; i < ratings->count; ++i)
	{
		const uint64_t count = df_file_group_histogram_total_items(&rows[i].summary).count;
		rows[i].bar_fraction = peak != 0 && rows[i].rating != 0 ? (double)count / (double)peak : 0.0;
	}
}

static void sidebar_rows_changed(void)
{
	for (uint32_t i = 0; i < SIDE_GROUPS; ++i)
	{
		ui_changed(&state.view.view, ID_SIDE_ROWS + i, 0);
	}
}

static void sidebar_show_group(uint32_t group)
{
	const bool closed = state.view.collapsed[group];
	state.view.headings[group].icon = closed ? DF_ICON_RIGHT : DF_ICON_DOWN;
	state.view.titles[group].color = bgra_darken(sidebar_fg_ui_color(), 0.16f);
	ui_show(&state.view.view, ID_SIDE_ROWS + group, !closed && state.view.rows[group].items.binding.count != 0);
	ui_update(&state.view.view, ID_SIDE_HEAD + group);
}

static void sidebar_bind_rows(const df_sidebar_rebuild_job* job)
{
	ui_binding b;
	memset(&b, 0, sizeof b);
	b.fields = row_fields;
	b.field_count = (uint32_t)(sizeof row_fields / sizeof row_fields[0]);
	b.stride = (uint32_t)sizeof(df_sidebar_row);
	b.templates = sidebar_templates;
	b.template_count = sizeof sidebar_templates / sizeof sidebar_templates[0];
	b.tags[0] = df_array_tag(&state.rows);
	for (uint32_t i = 0; i < SIDE_GROUPS; ++i)
	{
		b.count = job->first[i + 1] - job->first[i];
		b.records = b.count != 0 ? df_array_at(&state.rows, job->first[i]) : NULL;
		b.sections = i == SIDE_SEARCHES ? (const ui_section*)state.sections.p : NULL;
		b.section_count = i == SIDE_SEARCHES ? (uint32_t)state.sections.count : 0;
		b.tags[2] = df_array_tag(&state.sections);
		const dd_status bind_st = ui_bind(&state.view.view, ID_SIDE_ROWS + i, b);
		if (bind_st != DD_OK)
		{
			ui_unbind(&state.view.view, ID_SIDE_ROWS + i);
			df_log(df_cs("sidebar binding"), dd_status_name(bind_st));
		}
		const bool visible = i == SIDE_TAGS ? job->cfg.show_tags : b.count != 0;
		ui_show(&state.view.view, ID_SIDE_GROUP + i, visible || i == SIDE_SEARCHES);
		if (i == SIDE_SEARCHES)
		{
			ui_show(&state.view.view, ID_SIDE_HEAD + i, visible);
			ui_show(&state.view.view, ID_SIDE_TITLE + i, visible);
		}
		sidebar_show_group(i);
	}
	state.view.link_fav_tags.icon = job->cfg.show_favorite_tags_only ? DF_ICON_STAR_SOLID : DF_ICON_STAR;
	sidebar_rating_bars();
}

static void sidebar_rebuild_job_release(void* block)
{
	free_rebuild_job((df_sidebar_rebuild_job*)block);
}

static void sidebar_rebuild_done_ui(void* block)
{
	df_sidebar_rebuild_job* job = (df_sidebar_rebuild_job*)block;

	if (df_sidebar_should_publish_structural_request(state.structural_request_id, job->request_id))
	{
		/* The old rows stay readable until the new ones are bound: a binding lasts until it is bound again. */
		df_array old_rows = state.rows;
		df_array old_sections = state.sections;
		df_array old_people = state.top_people;
		state.rows = job->rows;
		state.sections = job->sections;
		state.top_people = job->top_people;
		const df_array old_totals = state.root_totals;
		const df_array old_reps = state.globe.reps;
		state.root_totals = job->root_totals;
		state.globe.reps = job->globe_reps;
		job->root_totals = old_totals;
		job->globe_reps = old_reps;
		state.folder_count = job->folder_count;
		df_array_init(&job->rows, sizeof(df_sidebar_row));
		df_array_init(&job->sections, sizeof(ui_section));
		df_array_init(&job->top_people, sizeof(df_face_row_source));

		for (size_t i = 0; i < state.rows.count; ++i)
		{
			row_refresh_badge((df_sidebar_row*)df_array_at(&state.rows, i));
		}

		sidebar_faces_changed(state.vs, true);
		sidebar_compose_chrome();
		sidebar_bind_rows(job);
		free_rows(&old_rows);
		df_array_free(&old_sections);
		df_array_free(&old_people);
		df_sidebar_update_current_search(state.vs);
		df_sidebar_counts_changed(state.vs);
		ui_update_view(&state.view.view);
		ui_tooltip_refresh(&state.view.view, 0);
	}

	sidebar_rebuild_job_release(job);
}

static void add_section_range(df_array* sections, uint32_t first, uint32_t count, dd_string title, uint32_t flags)
{
	if (count == 0 && (flags & UI_SECTION_NO_HEADING) != 0)
	{
		return;
	}
	ui_section* sec = (ui_section*)df_array_push(sections);
	if (sec == NULL)
	{
		return;
	}
	memset(sec, 0, sizeof *sec);
	sec->first = first;
	sec->count = count;
	sec->title = title;
	sec->flags = flags;
}

static void add_row_section(df_sidebar_rebuild_job* job, uint32_t first)
{
	const uint32_t count = (uint32_t)job->rows.count - first;
	if (count > 0)
	{
		add_section_range(&job->sections, first, count, df_string_empty(), first == 0 ? UI_SECTION_NO_HEADING : 0);
	}
}

static void compact_text_summaries(df_array* entries)
{
	/* entries is df_prop_text_summary_entry, sorted case-insensitively */
	for (size_t i = 0; i < entries->count; ++i)
	{
		for (size_t j = i + 1; j < entries->count; ++j)
		{
			df_prop_text_summary_entry* a = (df_prop_text_summary_entry*)df_array_at(entries, i);
			df_prop_text_summary_entry* b = (df_prop_text_summary_entry*)df_array_at(entries, j);
			if (txt_icmp(b->text, a->text) < 0)
			{
				const df_prop_text_summary_entry tmp = *a;
				*a = *b;
				*b = tmp;
			}
		}
	}
	if (entries->count <= 1)
	{
		return;
	}
	size_t dst = 0;
	for (size_t i = 1; i < entries->count; ++i)
	{
		df_prop_text_summary_entry* d = (df_prop_text_summary_entry*)df_array_at(entries, dst);
		const df_prop_text_summary_entry* s = (const df_prop_text_summary_entry*)df_array_at(entries, i);
		if (txt_icmp(s->text, d->text) == 0)
		{
			df_file_group_histogram_add(&d->counts, &s->counts);
		}
		else
		{
			++dst;
			if (dst != i)
			{
				*(df_prop_text_summary_entry*)df_array_at(entries, dst) = *s;
			}
		}
	}
	entries->count = dst + 1;
}

/* Each row is counted again on every search, so a section keeps the names holding the most items. */
enum
{
	SIDE_MEDIA_ROWS = 200
};

static void sidebar_add_media_rows(df_sidebar_rebuild_job* job, df_search_counter* counter, df_index_media_kind kind,
                                   bool counted, bool indexed)
{
	static const struct
	{
		df_prop_id prop;
		df_icon icon;
		char prefix;
	} media[DF_INDEX_MEDIA_KINDS] = {
		[DF_INDEX_ARTISTS] = {DF_PROP_ARTIST, DF_ICON_PERSON, 'a'},
		[DF_INDEX_ALBUMS] = {DF_PROP_ALBUM, DF_ICON_MUSIC_NOTE, 'b'},
		[DF_INDEX_GENRES] = {DF_PROP_GENRE, DF_ICON_STAR, 'g'},
		[DF_INDEX_SHOWS] = {DF_PROP_SHOW, DF_ICON_VIDEO, 'v'},
	};
	const df_cancel no_cancel = {0};
	df_search search;
	df_array entries;
	df_array_init(&entries, sizeof(df_prop_text_summary_entry));
	if (df_index_state_distinct_media(job->index, kind, SIDE_MEDIA_ROWS, &entries) != DD_OK)
	{
		df_log_once(df_cs("sidebar"), df_cs("Could not list artists, albums, genres or shows"));
		entries.count = 0;
	}
	for (size_t i = 0; i < entries.count; ++i)
	{
		const df_prop_text_summary_entry* e = (const df_prop_text_summary_entry*)df_array_at(&entries, i);
		char key[DF_NAME_CAP];
		const int n = snprintf(key, sizeof key, "%c:%.*s", media[kind].prefix, (int)e->text.len,
		                       (const char*)e->text.p);
		if (n <= 0 || (size_t)n >= sizeof key)
		{
			continue;
		}
		df_sidebar_row r;
		init_sidebar_row(&r, &search, (dd_string){(const uint8_t*)key, (size_t)n}, &job->existing);
		if (df_search_add_prop_text(&search, media[kind].prop, e->text) != DD_OK)
		{
			continue;
		}
		r.icon = media[kind].icon;
		r.tooltip_icon = r.icon;
		r.title = e->text;
		r.sum_kind = DF_SUM_MEDIA;
		r.sum_media = kind;
		r.sum_arg = e->text;
		r.sum_is_cheap = true;
		r.summary = e->counts;
		if (counted)
		{
			count_one_row(job->index, counter, &r, &search, &no_cancel, 0, indexed);
			if (r.summary_known && df_file_group_histogram_total_items(&r.summary).count == 0)
			{
				continue;
			}
		}
		push_row(&job->rows, &r, &search);
	}
	df_array_free(&entries);
}

static void sidebar_add_favorite_rows(df_sidebar_rebuild_job* job, df_search_counter* counter, bool init_done,
                                      bool indexed)
{
	df_index_state* idx = job->index;
	df_search search;
	const df_cancel dummy_cancel = {0};
	dd_string cur_heading = df_string_empty();
	bool has_heading = false;
	uint32_t sec_first = (uint32_t)job->rows.count;

	for (size_t i = 0; i < job->favorite_searches.count; ++i)
	{
		const df_favorite_search* fav = (const df_favorite_search*)df_array_at(&job->favorite_searches, i);
		if (fav->heading)
		{
			const uint32_t cur_n = (uint32_t)job->rows.count - sec_first;
			add_section_range(&job->sections, sec_first, cur_n, cur_heading, has_heading ? 0 : UI_SECTION_NO_HEADING);
			has_heading = true;
			sec_first = (uint32_t)job->rows.count;
			char tbuf[DF_LINE_CAP];
			const dd_string tr = df_translate_text(fav->title, df_string_empty(), dd_slice_of(tbuf, sizeof tbuf));
			cur_heading = df_intern(tr);
		}
		else if (fav->title.len > 0 && fav->path.len > 0)
		{
			char kbuf[DF_PATH_CAP];
			const int kn = snprintf(kbuf, sizeof kbuf, "s:%.*s", (int)fav->path.len, (const char*)fav->path.p);
			if (kn <= 0)
			{
				continue;
			}
			df_sidebar_row r;
			init_sidebar_row(&r, &search, (dd_string){(const uint8_t*)kbuf, (size_t)kn}, &job->existing);
			(void)df_search_parse(fav->path, &search);
			r.icon = df_search_has_selector(&search) ? DF_ICON_FOLDER : DF_ICON_SEARCH;
			r.tooltip_icon = r.icon;
			char tbuf[DF_LINE_CAP];
			r.title = df_intern(df_translate_text(fav->title, df_string_empty(), dd_slice_of(tbuf, sizeof tbuf)));
			r.sum_kind = DF_SUM_COUNT_MATCHES;
			if (init_done)
			{
				count_one_row(idx, counter, &r, &search, &dummy_cancel, 0, indexed);
			}
			push_row(&job->rows, &r, &search);
		}
	}

	if (has_heading)
	{
		add_section_range(&job->sections, sec_first, (uint32_t)job->rows.count - sec_first, cur_heading, 0);
	}

	/* @duplicates */
	{
		const uint32_t dup_first = (uint32_t)job->rows.count;
		df_sidebar_row r;
		init_sidebar_row(&r, &search, df_cs("@duplicates"), &job->existing);
		(void)df_search_parse(df_cs("@duplicates"), &search);
		r.icon = DF_ICON_COMPARE;
		r.tooltip_icon = DF_ICON_COMPARE;
		r.title = df_tt(DF_T_DUPLICATES);
		r.tooltip_text = df_tt(DF_T_DUPLICATES_TOOLTIP);
		r.sum_kind = DF_SUM_COUNT_MATCHES;
		if (init_done)
		{
			count_one_row(idx, counter, &r, &search, &dummy_cancel, 0, indexed);
		}
		push_row(&job->rows, &r, &search);
		if (has_heading)
		{
			add_section_range(&job->sections, dup_first, (uint32_t)job->rows.count - dup_first, df_string_empty(), 0);
		}
		else
		{
			add_row_section(job, sec_first);
		}
	}
}

static void sidebar_add_drive_rows(df_sidebar_rebuild_job* job)
{
	df_search search;
	for (size_t i = 0; i < job->drives.count; ++i)
	{
		const df_sidebar_drive* d = (const df_sidebar_drive*)df_array_at(&job->drives, i);
		char kbuf[DF_PATH_CAP];
		const int kn = snprintf(kbuf, sizeof kbuf, "d:%.*s", (int)d->name.len, (const char*)d->name.p);
		if (kn <= 0)
		{
			continue;
		}
		df_sidebar_row r;
		init_sidebar_row(&r, &search, (dd_string){(const uint8_t*)kbuf, (size_t)kn}, &job->existing);
		r.is_drive = true;
		r.template_index = 1;
		r.drive_name = d->name;
		r.drive_vol = d->vol_name;
		r.drive_fs = d->file_system;
		r.drive_used = d->used;
		r.drive_free = d->available;
		r.drive_capacity = d->capacity;
		r.bar_fraction = d->capacity != 0 ? (double)d->used / (double)d->capacity : 0.0;
		r.drive_type = d->type;
		r.icon = df_drive_icon((sys_drive_type)d->type);
		r.tooltip_icon = r.icon;
		if (d->vol_name.len > 0)
		{
			char tbuf[DF_NAME_CAP];
			const int tn = snprintf(tbuf, sizeof tbuf, "%.*s (%.*s)", (int)d->name.len, (const char*)d->name.p,
			                        (int)d->vol_name.len, (const char*)d->vol_name.p);
			r.title = tn > 0 ? df_intern((dd_string){(const uint8_t*)tbuf, (size_t)tn}) : d->name;
		}
		else
		{
			r.title = d->name;
		}
		(void)df_search_parse(d->name, &search);
		push_row(&job->rows, &r, &search);
	}
}

static void sidebar_add_rating_rows(df_sidebar_rebuild_job* job, df_search_counter* counter, bool init_done,
                                    bool indexed)
{
	df_index_state* idx = job->index;
	df_search search;
	const df_cancel dummy_cancel = {0};
	for (int32_t rating = 5; rating >= 1; --rating)
	{
		char kbuf[32];
		const int kn = snprintf(kbuf, sizeof kbuf, "rating:%d", rating);
		df_sidebar_row r;
		init_sidebar_row(&r, &search, (dd_string){(const uint8_t*)kbuf, (size_t)kn}, &job->existing);
		(void)df_search_parse(r.row_key, &search);
		df_search_set_raw_text(&search, r.row_key);
		r.icon = DF_ICON_STAR_SOLID;
		r.tooltip_icon = DF_ICON_STAR_SOLID;
		r.rating = (uint8_t)rating;
		r.template_index = 3;
		r.color = UINT32_C(0xFF46BCFF);
		r.sum_kind = DF_SUM_RATING;
		r.sum_rating = rating;
		r.sum_is_cheap = true;
		r.summary = df_index_state_rating_summary(idx, rating);
		if (init_done)
		{
			count_one_row(idx, counter, &r, &search, &dummy_cancel, 0, indexed);
		}
		push_row(&job->rows, &r, &search);
	}
	/* Rejected */
	{
		df_sidebar_row r;
		init_sidebar_row(&r, &search, df_cs("rating:-1"), &job->existing);
		(void)df_search_parse(r.row_key, &search);
		df_search_set_raw_text(&search, r.row_key);
		r.icon = DF_ICON_CANCEL;
		r.tooltip_icon = DF_ICON_CANCEL;
		r.color = DF_COLOR_RATE_REJECTED;
		r.title = df_tt(DF_T_COMMAND_RATE_REJECTED);
		r.sum_kind = DF_SUM_RATING;
		r.sum_rating = -1;
		r.sum_is_cheap = true;
		r.summary = df_index_state_rating_summary(idx, -1);
		if (init_done)
		{
			count_one_row(idx, counter, &r, &search, &dummy_cancel, 0, indexed);
		}
		push_row(&job->rows, &r, &search);
	}
}

static void sidebar_add_label_rows(df_sidebar_rebuild_job* job, df_search_counter* counter, bool init_done,
                                   bool indexed)
{
	df_index_state* idx = job->index;
	df_search search;
	const df_cancel dummy_cancel = {0};
	df_array labels;
	df_array_init(&labels, sizeof(df_prop_text_summary_entry));
	(void)df_index_state_distinct_labels(idx, &labels);
	static const char* const def_labels[] = {"select", "second", "approved", "review", "to do"};
	for (size_t i = 0; i < 5; ++i)
	{
		df_prop_text_summary_entry* e = (df_prop_text_summary_entry*)df_array_push(&labels);
		if (e != NULL)
		{
			memset(e, 0, sizeof *e);
			e->text = df_intern(df_cs(def_labels[i]));
		}
	}
	compact_text_summaries(&labels);

	for (size_t i = 0; i < labels.count; ++i)
	{
		const df_prop_text_summary_entry* lab = (const df_prop_text_summary_entry*)df_array_at(&labels, i);
		if (lab->text.len == 0)
		{
			continue;
		}
		char kbuf[DF_NAME_CAP];
		const int kn = snprintf(kbuf, sizeof kbuf, "l:%.*s", (int)lab->text.len, (const char*)lab->text.p);
		if (kn <= 0)
		{
			continue;
		}
		df_sidebar_row r;
		init_sidebar_row(&r, &search, (dd_string){(const uint8_t*)kbuf, (size_t)kn}, &job->existing);
		(void)df_search_add_prop_text(&search, DF_PROP_LABEL, lab->text);
		const df_rate_label_def* def = df_find_rate_label_def(lab->text);
		r.icon = def != NULL ? def->icon : DF_ICON_FLAG;
		r.tooltip_icon = r.icon;
		r.color = def != NULL ? def->clr : 0;
		r.title = df_intern(df_format_label(lab->text));
		r.sum_kind = DF_SUM_LABEL;
		r.sum_arg = lab->text;
		r.sum_is_cheap = true;
		r.summary = lab->counts;
		if (init_done)
		{
			count_one_row(idx, counter, &r, &search, &dummy_cancel, 0, indexed);
			if (r.summary_known && df_file_group_histogram_total_items(&r.summary).count == 0)
			{
				continue;
			}
		}
		push_row(&job->rows, &r, &search);
	}
	df_array_free(&labels);
}

static void sidebar_add_tag_rows(df_sidebar_rebuild_job* job, df_search_counter* counter, bool init_done, bool indexed)
{
	df_index_state* idx = job->index;
	df_search search;
	const df_cancel dummy_cancel = {0};
	df_array tags;
	df_array_init(&tags, sizeof(df_prop_text_summary_entry));
	if (!job->cfg.show_favorite_tags_only)
	{
		(void)df_index_state_distinct_tags(idx, &tags);
	}
	df_tag_set fav_set;
	df_tag_set_init(&fav_set);
	(void)df_tag_set_parse(&fav_set,
	                       df_text_of(dd_view_of((const uint8_t*)job->favorite_tags, sizeof job->favorite_tags)));
	for (size_t i = 0; i < df_tag_set_size(&fav_set); ++i)
	{
		df_prop_text_summary_entry* e = (df_prop_text_summary_entry*)df_array_push(&tags);
		if (e != NULL)
		{
			memset(e, 0, sizeof *e);
			e->text = df_tag_set_at(&fav_set, i);
		}
	}
	df_tag_set_free(&fav_set);
	compact_text_summaries(&tags);

	for (size_t i = 0; i < tags.count; ++i)
	{
		const df_prop_text_summary_entry* t = (const df_prop_text_summary_entry*)df_array_at(&tags, i);
		if (t->text.len == 0)
		{
			continue;
		}
		char kbuf[DF_NAME_CAP];
		const int kn = snprintf(kbuf, sizeof kbuf, "t:%.*s", (int)t->text.len, (const char*)t->text.p);
		if (kn <= 0)
		{
			continue;
		}
		df_sidebar_row r;
		init_sidebar_row(&r, &search, (dd_string){(const uint8_t*)kbuf, (size_t)kn}, &job->existing);
		(void)df_search_add_prop_text(&search, DF_PROP_TAG, t->text);
		r.icon = DF_ICON_TAG;
		r.template_index = 2;
		r.tooltip_icon = DF_ICON_TAG;
		r.title = t->text;
		r.sum_kind = DF_SUM_TAG;
		r.sum_arg = t->text;
		r.sum_is_cheap = true;
		r.summary = t->counts;
		if (init_done)
		{
			count_one_row(idx, counter, &r, &search, &dummy_cancel, 0, indexed);
			if (r.summary_known && df_file_group_histogram_total_items(&r.summary).count == 0)
			{
				continue;
			}
		}
		push_row(&job->rows, &r, &search);
	}
	df_array_free(&tags);
}

static void sidebar_collect_people(df_sidebar_rebuild_job* job)
{
	df_index_state* idx = job->index;
	df_array people;
	df_array_init(&people, sizeof(df_prop_text_summary_entry));
	(void)df_index_state_distinct_people(idx, &people);

	for (size_t i = 0; i < people.count && job->top_people.count < DF_FACE_ROW_CAP; ++i)
	{
		const df_prop_text_summary_entry* pe = (const df_prop_text_summary_entry*)df_array_at(&people, i);
		if (pe->text.len == 0)
		{
			continue;
		}
		const uint64_t pictures = df_file_group_histogram_total_items(&pe->counts).count;
		if (pictures != 0)
		{
			df_face_row_source* tp = (df_face_row_source*)df_array_push(&job->top_people);
			if (tp != NULL)
			{
				memset(tp, 0, sizeof *tp);
				tp->path = pe->counts.representative_path;
				tp->name = pe->text;
				tp->pictures = (uint32_t)pictures;
				df_index_file item;
				memset(&item, 0, sizeof item);
				if (tp->path.len > 0 && df_index_state_find_item(idx, tp->path, &item) && item.has_metadata)
				{
					df_array regs;
					df_array_init(&regs, sizeof(df_faces_named_region));
					const ld_size dims = df_item_metadata_dimensions(&item.metadata);
					if (df_faces_unpack_regions(df_interned_text(item.metadata.face_regions), dims,
					                            item.metadata.orientation, &regs) == DD_OK)
					{
						for (size_t ri = 0; ri < regs.count; ++ri)
						{
							const df_faces_named_region* reg = (const df_faces_named_region*)df_array_at(&regs, ri);
							if (reg->area.width > 0.0 && df_text_ieq(reg->name, tp->name) &&
							    reg->area.width * reg->area.height > tp->area.width * tp->area.height)
							{
								tp->area = reg->area;
							}
						}
					}
					df_array_free(&regs);
				}
			}
		}
	}
	df_array_free(&people);
}

static void sidebar_rebuild_worker(void* block)
{
	df_sidebar_rebuild_job* job = (df_sidebar_rebuild_job*)block;
	if (job->index == NULL)
	{
		sidebar_rebuild_job_release(job);
		return;
	}

	df_index_state* idx = job->index;
	if (job->cfg.show_total_items)
	{
		if (df_index_state_includes_with_totals(idx, &job->root_totals) != DD_OK)
		{
			df_log_once(df_cs("sidebar"), df_cs("Could not calculate collection folder totals"));
		}
		job->folder_count = (uint64_t)df_max_i32(0, idx->stats.index_folder_count);
	}
	if (job->globe_span > 0)
	{
		df_location_matrix_params params = df_location_matrix_params_default();
		params.projection = DF_LOCATION_MATRIX_HEAT_MAP;
		params.area_cell_span = job->globe_span;
		df_location_matrix matrix;
		df_location_matrix_init(&matrix, &params);
		if (df_index_state_build_location_matrix(idx, &params, NULL, &matrix) == DD_OK)
		{
			for (size_t i = 0; i < matrix.cells.count; ++i)
			{
				const df_location_matrix_cell* cell = df_array_at(&matrix.cells, i);
				df_globe_rep* rep = df_array_push(&job->globe_reps);
				if (rep == NULL)
				{
					df_log_once(df_cs("sidebar"), df_cs("Could not keep map previews"));
					break;
				}
				*rep = (df_globe_rep){globe_area_key_cell(cell->index, params.area_cell_span),
				                      cell->representative_path};
			}
		}
		else
		{
			df_log_once(df_cs("sidebar"), df_cs("Could not find map previews"));
		}
		df_location_matrix_free(&matrix);
	}
	df_search_counter counter;
	df_search_counter_init(&counter, idx);
	const bool init_done = df_index_state_is_init_complete(idx);
	const bool indexed = df_search_counter_is_indexed(&counter);

	if (job->cfg.show_favorite_searches)
	{
		sidebar_add_favorite_rows(job, &counter, init_done, indexed);
	}

	job->first[SIDE_DRIVES] = (uint32_t)job->rows.count;
	if (job->cfg.show_drives && job->drives.count > 0)
	{
		sidebar_add_drive_rows(job);
	}

	job->first[SIDE_RATINGS] = (uint32_t)job->rows.count;
	if (job->cfg.show_ratings)
	{
		sidebar_add_rating_rows(job, &counter, init_done, indexed);
	}

	job->first[SIDE_LABELS] = (uint32_t)job->rows.count;
	if (job->cfg.show_labels)
	{
		sidebar_add_label_rows(job, &counter, init_done, indexed);
	}

	const bool show_media[DF_INDEX_MEDIA_KINDS] = {
		[DF_INDEX_ARTISTS] = job->cfg.show_artists,
		[DF_INDEX_ALBUMS] = job->cfg.show_albums,
		[DF_INDEX_GENRES] = job->cfg.show_genres,
		[DF_INDEX_SHOWS] = job->cfg.show_shows,
	};
	for (uint32_t kind = 0; kind < DF_INDEX_MEDIA_KINDS; ++kind)
	{
		job->first[SIDE_ARTISTS + kind] = (uint32_t)job->rows.count;
		if (show_media[kind])
		{
			sidebar_add_media_rows(job, &counter, (df_index_media_kind)kind, init_done, indexed);
		}
	}

	job->first[SIDE_TAGS] = (uint32_t)job->rows.count;
	if (job->cfg.show_tags)
	{
		sidebar_add_tag_rows(job, &counter, init_done, indexed);
	}
	job->first[SIDE_GROUPS] = (uint32_t)job->rows.count;

	sidebar_collect_people(job);

	df_search_counter_free(&counter);

	/* Refused, the job is released: the sidebar keeps its rows until the next change. */
	(void)df_ui_post_owned(sidebar_rebuild_done_ui, job, sidebar_rebuild_job_release);
}

/* ---- Counts Pass --------------------------------------------------------------------------------------------- */

typedef struct df_row_query_item
{
	uint64_t hash;                  /* the row's key */
	dd_string key;                  /* interned */
	const df_packed_search* search; /* retained */
	df_sidebar_sum_kind sum_kind;
	dd_string sum_arg; /* interned */
	int32_t sum_rating;
} df_row_query_item;

typedef struct df_row_count_result
{
	uint64_t hash; /* the row's key */
	dd_string key; /* interned */
	df_file_group_histogram sum;
	bool has_kept;
	uint64_t kept;
} df_row_count_result;

typedef struct df_counts_job
{
	df_index_state* index;
	uint32_t request;
	df_search current_search;
	df_array queries; /* df_row_query_item */
	df_array shown;   /* dd_string (interned) */
	df_array results; /* df_row_count_result */
} df_counts_job;

static void free_counts_job(df_counts_job* job)
{
	if (job == NULL)
	{
		return;
	}
	for (size_t i = 0; i < job->queries.count; ++i)
	{
		df_packed_search_release(((const df_row_query_item*)df_array_at(&job->queries, i))->search);
	}
	df_array_free(&job->queries);
	df_array_free(&job->shown);
	df_array_free(&job->results);
	dd_free(df_alloc(), job, sizeof *job);
}

/* The row a count was made for, looking first where the last one was found: rows keep the order they were counted in
   unless a rebuild came between. */
static df_sidebar_row* find_counted_row(const df_row_count_result* res, size_t* next)
{
	const size_t n = state.rows.count;
	for (size_t k = 0; k < n; ++k)
	{
		const size_t ri = (*next + k) % n;
		df_sidebar_row* row = (df_sidebar_row*)df_array_at(&state.rows, ri);
		if (row->key == res->hash && df_text_ieq(row->row_key, res->key))
		{
			*next = ri + 1;
			return row;
		}
	}
	return NULL;
}

static void counts_job_release(void* block)
{
	free_counts_job((df_counts_job*)block);
}

static void counts_done_ui(void* block)
{
	df_counts_job* job = (df_counts_job*)block;

	if (sys_atomic_load_u32(&counts_pending) == job->request)
	{
		sys_atomic_store_u32(&counts_pending, 0);
		size_t next = 0;
		for (size_t i = 0; i < job->results.count; ++i)
		{
			const df_row_count_result* res = (const df_row_count_result*)df_array_at(&job->results, i);
			df_sidebar_row* row = find_counted_row(res, &next);
			if (row != NULL)
			{
				row->summary_known = true;
				row->summary = res->sum;
				row->has_scoped_count = res->has_kept;
				row->scoped_count = res->kept;
				row_refresh_badge(row);
			}
		}
		sidebar_rating_bars();
		sidebar_rows_changed();
		ui_tooltip_refresh(&state.view.view, 0);
	}

	counts_job_release(job);

	if (state.counts_dirty && sys_atomic_load_u32(&counts_pending) == 0)
	{
		state.counts_dirty = false;
		df_sidebar_counts_changed(state.vs);
	}
}

static void counts_worker(void* block)
{
	df_counts_job* job = (df_counts_job*)block;

	df_index_state* idx = job->index;
	df_search search;
	df_search_counter counter;
	df_search_counter_init(&counter, idx);
	const df_cancel dummy_cancel = {0};

	if (df_search_counter_is_indexed(&counter))
	{
		df_search_kept_items kept_items;
		const bool have_shown = job->shown.count > 0;
		if (have_shown)
		{
			kept_items = df_search_counter_make_kept_items(&counter, (dd_view_string){(const dd_string*)job->shown.p,
			                                                                          job->shown.count});
		}

		for (size_t i = 0; i < job->queries.count; ++i)
		{
			const df_row_query_item* q = (const df_row_query_item*)df_array_at(&job->queries, i);
			df_row_count_result* res = (df_row_count_result*)df_array_push(&job->results);
			if (res == NULL)
			{
				continue;
			}
			memset(res, 0, sizeof *res);
			res->hash = q->hash;
			res->key = q->key;
			df_packed_search_read(q->search, &search);
			res->sum = df_search_counter_count(&counter, &search, &dummy_cancel, 0);
			if (have_shown && !df_search_eq(&search, &job->current_search))
			{
				uint64_t k = 0;
				if (df_search_counter_count_kept(&counter, &search, &kept_items, &dummy_cancel, 0, &k))
				{
					res->has_kept = true;
					res->kept = k;
				}
			}
		}

		if (have_shown)
		{
			df_search_kept_items_free(&kept_items);
		}
	}
	else
	{
		for (size_t i = 0; i < job->queries.count; ++i)
		{
			const df_row_query_item* q = (const df_row_query_item*)df_array_at(&job->queries, i);
			if (q->sum_kind == DF_SUM_NONE)
			{
				continue;
			}
			df_sidebar_row tmp;
			memset(&tmp, 0, sizeof tmp);
			tmp.sum_kind = q->sum_kind;
			tmp.sum_arg = q->sum_arg;
			tmp.sum_rating = q->sum_rating;

			df_row_count_result* res = (df_row_count_result*)df_array_push(&job->results);
			if (res != NULL)
			{
				memset(res, 0, sizeof *res);
				res->hash = q->hash;
				res->key = q->key;
				df_packed_search_read(q->search, &search);
				res->sum = eval_row_sum(idx, &tmp, &search, &dummy_cancel, 0);
			}
		}
	}

	df_search_counter_free(&counter);

	const uint32_t request = job->request;
	if (df_ui_post_owned(counts_done_ui, job, counts_job_release) != DD_OK)
	{
		uint32_t expected = request;
		(void)sys_atomic_compare_exchange_u32(&counts_pending, &expected, 0);
		df_log_once(df_cs("sidebar"), df_cs("Could not deliver the sidebar counts"));
	}
}

/* ---- Drives Scan --------------------------------------------------------------------------------------------- */

typedef struct df_drives_job
{
	df_array drives; /* df_sidebar_drive */
} df_drives_job;

static void drives_job_release(void* block)
{
	df_drives_job* job = (df_drives_job*)block;
	df_array_free(&job->drives);
	dd_free(df_alloc(), job, sizeof *job);
}

static void drives_done_ui(void* block)
{
	df_drives_job* job = (df_drives_job*)block;
	df_array_free(&state.drives);
	state.drives = job->drives;
	df_array_init(&job->drives, sizeof(df_sidebar_drive));
	drives_job_release(job);
	df_sidebar_populate(state.vs);
}

static void drives_worker(void* job_block)
{
	df_drives_job* job = (df_drives_job*)job_block;

	uint8_t scratch_buf[8192];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf));
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const dd_block* block = NULL;
	if (sys_drives_scan(&scratch, &pack, &block, NULL) == DD_OK && block != NULL)
	{
		size_t count = 0;
		const sys_drive* entries = sys_drives_entries(block, &count);
		for (size_t i = 0; i < count; ++i)
		{
			df_sidebar_drive* d = (df_sidebar_drive*)df_array_push(&job->drives);
			if (d != NULL)
			{
				d->name = df_intern(dd_block_string(block, entries[i].name));
				d->vol_name = df_intern(dd_block_string(block, entries[i].vol_name));
				d->file_system = df_intern(dd_block_string(block, entries[i].file_system));
				d->used = entries[i].used;
				d->available = entries[i].available;
				d->capacity = entries[i].capacity;
				d->type = entries[i].type;
			}
		}
		if (pack.allocated)
		{
			dd_block_free(block, df_alloc());
		}
	}

	/* Refused, the scan is released: the drive list keeps what it had. */
	(void)df_ui_post_owned(drives_done_ui, job, drives_job_release);
}

/* ---- View Callback (df_sidebar_fn) --------------------------------------------------------------------------- */

/* Opens the row's search. Its own copy: opening may rebuild the rows. */
static void open_row(const df_sidebar_row* r)
{
	df_search search;
	df_packed_search_read(r->search, &search);
	df_view_state_open(state.vs, &search, (dd_view_string){NULL, 0});
}

static dd_string row_search_text(const df_sidebar_row* r, dd_slice_u8 out)
{
	df_search search;
	df_packed_search_read(r->search, &search);
	return df_search_text(&search, out);
}

static const df_sidebar_row* find_row_by_key(uint64_t key)
{
	for (size_t i = 0; i < state.rows.count; ++i)
	{
		const df_sidebar_row* r = (const df_sidebar_row*)df_array_at(&state.rows, i);
		if (r->key == key)
		{
			return r;
		}
	}
	return NULL;
}

static void sidebar_preview_done(uint64_t request, df_preview_key key, const df_image* image)
{
	if (state.preview_pending != request || state.vs == NULL)
	{
		return;
	}
	state.preview_pending = 0;
	if (!df_preview_key_eq(state.wanted_preview, key) ||
	    !df_preview_key_eq(df_index_preview_key(state.vs->item_index, key.path), key))
	{
		/* The pointer moved during a read. Ask again for the current target, not every row crossed. */
		ui_tooltip_refresh(&state.view.view, 0);
	}
	else if (image != NULL)
	{
		df_image_release(state.preview);
		if (state.preview_texture.generation != 0 && pf_textures() != NULL)
		{
			draw_textures_remove(pf_textures(), state.preview_texture);
		}
		state.preview_texture = (draw_texture_ref){0};
		state.preview_key = key;
		state.preview = df_image_retain(image);
		ui_tooltip_refresh(&state.view.view, 0);
	}
}

static void reply_preview(ui_reply* reply, const df_image* image, draw_texture_ref* texture)
{
	draw_textures* textures = pf_textures();
	if (image != NULL && textures != NULL)
	{
		if (texture->generation == 0)
		{
			upload_image_to_tex(textures, texture, image);
		}
		if (texture->generation != 0)
		{
			ui_reply_picture(reply, *texture, (ld_size){image->pixels.width, image->pixels.height});
		}
	}
}

static const df_image* request_sidebar_preview(dd_string path)
{
	state.wanted_preview = (df_preview_key){0};
	if (path.len == 0 || state.vs == NULL || state.vs->item_index == NULL)
	{
		return NULL;
	}
	state.wanted_preview = df_index_preview_key(state.vs->item_index, path);
	if (state.wanted_preview.path.len == 0)
	{
		return NULL;
	}
	if (df_preview_key_eq(state.preview_key, state.wanted_preview))
	{
		return state.preview;
	}
	else if (state.preview_pending == 0)
	{
		if (++preview_request == 0)
		{
			++preview_request;
		}
		state.preview_pending = preview_request;
		df_index_request_preview(state.wanted_preview, preview_request, sidebar_preview_done);
	}
	return NULL;
}

static void sidebar_preview(ui_reply* reply, dd_string path)
{
	reply_preview(reply, request_sidebar_preview(path), &state.preview_texture);
}

static void tooltip_line(ui_reply* reply, dd_string line)
{
	(void)ui_reply_detail(reply, df_cs("\n"));
	(void)ui_reply_detail(reply, line);
}

static void tooltip_total(ui_reply* reply, dd_string label, df_count_and_size total)
{
	char buf[64];
	tooltip_line(reply, label);
	(void)ui_reply_detail(reply, df_cs("\t"));
	(void)ui_reply_detail(reply, sidebar_format_count((int64_t)total.count, dd_slice_of(buf, sizeof buf)));
	(void)ui_reply_detail(reply, df_cs("\t"));
	(void)ui_reply_detail(reply, sidebar_format_bytes(total.size, dd_slice_of(buf, sizeof buf)));
}

static void tooltip_breakdown(ui_reply* reply, const df_file_group_histogram* summary)
{
	for (int32_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; ++i)
	{
		const df_count_and_size total = summary->counts[i];
		if (total.count > 0)
		{
			char name[128];
			tooltip_total(reply,
			              df_file_group_display_name(df_file_group_from_index(i), total.count != 1,
			                                         dd_slice_of(name, sizeof name)),
			              total);
		}
	}
}

static uint32_t handle_row_tooltip(uint64_t item_key, ui_reply* reply)
{
	const df_sidebar_row* r = find_row_by_key(item_key);
	if (r == NULL)
	{
		return UI_DEFAULT;
	}
	if (r->is_drive)
	{
		char cap_b[64];
		char free_b[64];
		char used_b[64];
		const dd_string cs = sidebar_format_bytes(r->drive_capacity, dd_slice_of(cap_b, sizeof cap_b));
		const dd_string fs = sidebar_format_bytes(r->drive_free, dd_slice_of(free_b, sizeof free_b));
		const dd_string us = sidebar_format_bytes(r->drive_used, dd_slice_of(used_b, sizeof used_b));
		const dd_string lbl_free = df_tt_prep(df_tt(DF_T_DISK_FREE));
		(void)ui_reply_text(reply, r->drive_name);
		const dd_string labels[] = {df_tt(DF_T_DISK_LABEL), df_tt(DF_T_DISK_CAPACITY), lbl_free, df_tt(DF_T_DISK_USED),
		                            df_tt(DF_T_DISK_SYSTEM)};
		const dd_string values[] = {r->drive_vol, cs, fs, us, r->drive_fs};
		bool first = true;
		for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i)
		{
			if (values[i].len > 0)
			{
				if (!first)
				{
					(void)ui_reply_detail(reply, df_cs("\n"));
				}
				(void)ui_reply_detail(reply, labels[i]);
				(void)ui_reply_detail(reply, df_cs("\t"));
				(void)ui_reply_detail(reply, values[i]);
				first = false;
			}
		}
		return UI_ANSWERED;
	}

	char title_b[DF_LINE_CAP];
	if (r->title.len > 0)
	{
		(void)ui_reply_text(reply, r->title);
	}
	else
	{
		(void)ui_reply_text(reply, row_search_text(r, dd_slice_of((uint8_t*)title_b, sizeof title_b)));
	}

	char detail_b[DF_LINE_CAP];
	(void)ui_reply_detail(reply, r->tooltip_text.len > 0 ? r->tooltip_text
	                                                     : row_search_text(r, dd_slice_of(detail_b, sizeof detail_b)));
	tooltip_breakdown(reply, &r->summary);

	if (r->has_scoped_count)
	{
		char kept_b[128];
		const dd_string ks = df_format_plural(DF_P_SIDEBAR_KEPT_FMT, (int64_t)r->scoped_count, 0,
		                                      dd_slice_of(kept_b, sizeof kept_b));
		if (ks.len > 0)
		{
			tooltip_line(reply, ks);
		}
	}
	sidebar_preview(reply, r->summary.representative_path);
	return UI_ANSWERED;
}

static dd_string sidebar_command_hint(df_command cmd_id, dd_slice_u8 out);

static uint32_t handle_pie_tooltip(ui_reply* reply)
{
	ui_reply_tooltip_anchor(reply, state.view.pie.control.bounds);
	if (state.pie.center_hover && state.vs != NULL && state.vs->item_index != NULL)
	{
		const df_file_group_histogram ft = df_index_state_file_types(state.vs->item_index);
		const df_count_and_size total = df_file_group_histogram_total_items(&ft);
		char num_b[64];
		char fld_b[64];
		char sz_b[64];
		const dd_string num = sidebar_format_count((int64_t)total.count, dd_slice_of(num_b, sizeof num_b));
		const dd_string fld = sidebar_format_count((int64_t)state.folder_count, dd_slice_of(fld_b, sizeof fld_b));
		const dd_string sz = sidebar_format_bytes(total.size, dd_slice_of(sz_b, sizeof sz_b));
		const df_fmt_arg args[3] = {df_arg_text(num), df_arg_text(sz), df_arg_text(fld)};
		char out_b[DF_LINE_CAP];
		const dd_string txt = df_format(df_tt(DF_T_TOTAL_TITLE), (df_fmt_args){args, 3},
		                                dd_slice_of((uint8_t*)out_b, sizeof out_b));
		(void)ui_reply_text(reply, df_tt(DF_T_COLLECTION_TITLE));
		(void)ui_reply_detail(reply, txt);
		tooltip_breakdown(reply, &ft);
		for (size_t i = 0; i < state.root_totals.count; ++i)
		{
			const df_folder_total* root = df_array_at(&state.root_totals, i);
			tooltip_total(reply, root->folder, (df_count_and_size){.count = root->count, .size = root->size});
		}
		tooltip_line(reply, df_tt(DF_T_OPTIONS_TITLE));
		uint8_t hint[128];
		tooltip_line(reply, sidebar_command_hint(DF_CMD_OPTIONS, dd_slice_of(hint, sizeof hint)));
		sidebar_preview(reply, ft.representative_path);
		return UI_ANSWERED;
	}

	for (int32_t i = 0; i < DF_PIE_CHART_SEGMENT_COUNT; ++i)
	{
		const df_pie_entry* e = &state.pie.entries[i];
		if (e->focus && e->group != NULL)
		{
			char dn_b[128];
			char num_b[64];
			char sz_b[64];
			char out_b[DF_LINE_CAP];
			const dd_string dn = df_file_group_display_name(e->group, e->count > 1, dd_slice_of(dn_b, sizeof dn_b));
			const dd_string num = sidebar_format_count((int64_t)e->count, dd_slice_of(num_b, sizeof num_b));
			const dd_string sz = sidebar_format_bytes(e->size, dd_slice_of(sz_b, sizeof sz_b));
			const df_fmt_arg args[3] = {df_arg_text(num), df_arg_text(dn), df_arg_text(sz)};
			const dd_string txt = df_format(df_tt(DF_T_COLLECTION_CONTAINS), (df_fmt_args){args, 3},
			                                dd_slice_of((uint8_t*)out_b, sizeof out_b));
			(void)ui_reply_text(reply, dn);
			(void)ui_reply_detail(reply, txt);
			sidebar_preview(reply, e->picture);
			return UI_ANSWERED;
		}
	}
	return UI_DEFAULT;
}

static dd_string sidebar_command_hint(df_command cmd_id, dd_slice_u8 out)
{
	const ui_command* cmd = ui_app_command(df_ui_app(), (uint32_t)cmd_id);
	if (cmd == NULL || out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	uint8_t kbuf[64];
	const dd_string key = ui_command_keys_text(cmd, dd_slice_of(kbuf, sizeof kbuf));
	if (key.len == 0)
	{
		return df_string_empty();
	}
	const dd_string press = df_tt(DF_T_KEYBOARD_ACCELERATOR_PRESS);
	const int n = snprintf((char*)out.p, out.len, "%.*s %.*s", (int)press.len, (const char*)press.p, (int)key.len,
	                       (const char*)key.p);
	if (n <= 0)
	{
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : out.len - 1;
	return dd_string_make(out.p, len);
}

static int32_t globe_location_at(ld_rectf bounds, ld_pointf at)
{
	if (!ld_rectf_contains(bounds, at) || !df_globe_renderer_is_ready(&state.globe.renderer))
	{
		return -1;
	}
	const ld_rect pixels = {0, 0, (int32_t)bounds.width, (int32_t)bounds.height};
	const df_globe_projection proj = globe_projection(pixels);
	const int64_t grab = globe_grab_radius(bounds);
	int64_t best_d = grab * grab + 1;
	int32_t hit = -1;
	for (size_t i = 0; i < state.globe.locations.count; ++i)
	{
		const df_map_location_area* loc = (const df_map_location_area*)df_array_at(&state.globe.locations, i);
		ld_point pt;
		if (df_globe_projection_project(&proj, loc->position, &pt, NULL))
		{
			const int64_t dx = pt.x - (int64_t)at.x;
			const int64_t dy = pt.y - (int64_t)at.y;
			const int64_t dist = dx * dx + dy * dy;
			if (dist < best_d)
			{
				best_d = dist;
				hit = (int32_t)i;
			}
		}
	}
	return hit;
}

static void globe_set_hover(ui_view* view, int32_t location, bool expand)
{
	if (state.globe.hover_location != location || state.globe.expand_hovered != expand)
	{
		const bool command_changed = state.globe.expand_hovered != expand;
		state.globe.hover_location = location;
		state.globe.expand_hovered = expand;
		if (location >= 0)
		{
			globe_resolve_area((df_map_location_area*)df_array_at(&state.globe.locations, (size_t)location));
		}
		ui_update(view, ID_SIDE_GLOBE);
		if (command_changed)
		{
			ui_tooltip_retarget(view, ID_SIDE_GLOBE, expand ? 0 : -1);
		}
		else
		{
			ui_tooltip_refresh(view, ID_SIDE_GLOBE);
		}
	}
}

static void sidebar_publish_globe_turn(void)
{
	if (state.vs != NULL)
	{
		df_view_state_turn_globes(state.vs, state.globe.view);
		state.globe.globe_turns_seen = state.vs->globe_turns;
	}
}

static uint32_t handle_globe_tooltip(ui_reply* reply)
{
	const ld_rectf b = state.view.globe.control.bounds;
	const ld_rectf exp = globe_expand_bounds((ld_rectf){0, 0, b.width, b.height});
	if (state.globe.expand_hovered)
	{
		ui_reply_tooltip_anchor(reply, (ld_rectf){b.x + exp.x, b.y + exp.y, exp.width, exp.height});
		(void)ui_reply_text(reply, df_tt(DF_T_COMMAND_EXPLORE));
		uint8_t hbuf[128];
		const dd_string hint = sidebar_command_hint(DF_CMD_EXPLORE, dd_slice_of(hbuf, sizeof hbuf));
		if (hint.len > 0)
		{
			char det[DF_LINE_CAP];
			const dd_string base = df_tt(DF_T_SIDEBAR_EXPAND_GLOBE);
			const int n = snprintf(det, sizeof det, "%.*s\n%.*s", (int)base.len, (const char*)base.p, (int)hint.len,
			                       (const char*)hint.p);
			(void)ui_reply_detail(reply, n > 0 ? df_cs(det) : base);
		}
		else
		{
			(void)ui_reply_detail(reply, df_tt(DF_T_SIDEBAR_EXPAND_GLOBE));
		}
		return UI_ANSWERED;
	}
	if (state.globe.hover_location >= 0 && (size_t)state.globe.hover_location < state.globe.locations.count)
	{
		const df_map_location_area* loc = (const df_map_location_area*)df_array_at(&state.globe.locations,
		                                                                           (size_t)state.globe.hover_location);
		ui_reply_tooltip_anchor(reply, b);
		const uint32_t key = globe_area_key(loc);
		for (size_t i = 0; i < state.globe.reps.count; ++i)
		{
			const df_globe_rep* rep = df_array_at(&state.globe.reps, i);
			if (rep->area_key == key)
			{
				sidebar_preview(reply, rep->path);
				break;
			}
		}
		const dd_string name = df_text_of(dd_view_of((const uint8_t*)loc->name, sizeof loc->name));
		if (name.len > 0)
		{
			char out_b[DF_LINE_CAP];
			const df_fmt_arg args[2] = {df_arg_count((int64_t)loc->count), df_arg_text(name)};
			const dd_string txt = df_format(df_tt(DF_T_CLICK_ITEMS_FROM_FMT), (df_fmt_args){args, 2},
			                                dd_slice_of((uint8_t*)out_b, sizeof out_b));
			(void)ui_reply_text(reply, name);
			(void)ui_reply_detail(reply, txt);
			char distance[64];
			const dd_string radius = df_format_distance_km(df_map_location_area_search_radius_km(loc),
			                                               dd_slice_of(distance, sizeof distance));
			tooltip_line(reply,
			             df_format2(df_tt(DF_T_SEARCH_WITHIN_FMT), radius, name, dd_slice_of(out_b, sizeof out_b)));
		}
		else
		{
			char out_b[DF_LINE_CAP];
			(void)ui_reply_text(reply, df_format_plural(DF_P_MAP_ITEMS_HERE_FMT, (int64_t)loc->count, 0,
			                                            dd_slice_of((uint8_t*)out_b, sizeof out_b)));
		}
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static uint32_t handle_history_tooltip(ui_reply* reply)
{
	if (state.history.hover_month < 0 || state.history.hover_month >= DF_HIST_COLS * DF_MAX_HISTORY_YEARS)
	{
		return UI_DEFAULT;
	}
	const int32_t m = state.history.hover_month % DF_HIST_COLS;
	const int32_t year_num = state.history.current_year - state.history.hover_month / DF_HIST_COLS;
	const df_date_counts dc = state.history.counts[state.history.hover_month];
	const dd_string mname = txt_month_name(NULL, m + 1, false);
	char ybuf[16];
	snprintf(ybuf, sizeof ybuf, "%d", year_num);
	const ld_size size = history_pixel_extent();
	const ld_rect month = history_month_bounds((ld_rect){0, 0, size.width, size.height}, year_num, m);
	const ld_rectf history = state.view.history.control.bounds;
	const float scale = history_scale();
	const int32_t left = month.left + df_max_i32(0, -state.history.depth_x);
	const int32_t right = month.right - df_max_i32(1, state.history.gap) - df_max_i32(0, state.history.depth_x);
	ui_reply_tooltip_anchor(reply, (ld_rectf){history.x + (float)left / scale, history.y + (float)month.top / scale,
	                                          (float)df_max_i32(1, right - left) / scale,
	                                          (float)(month.bottom - month.top) / scale});
	char line[256];
	const dd_slice_u8 buf = dd_slice_of(line, sizeof line);
	(void)ui_reply_text(reply, df_tt(DF_T_COLLECTION_TITLE));

	char c1[64];
	char c2[64];
	const dd_string n1 = sidebar_format_count(dc.created, dd_slice_of(c1, sizeof c1));
	const dd_string n2 = sidebar_format_count(dc.modified, dd_slice_of(c2, sizeof c2));
	(void)ui_reply_detail(reply, df_format2(df_tt(DF_T_ITEMS_CREATED_FMT), mname, df_cs(ybuf), buf));
	(void)ui_reply_detail(reply, df_cs("\t"));
	(void)ui_reply_detail(reply, n1);
	tooltip_line(reply, df_format2(df_tt(DF_T_ITEMS_MODIFIED_FMT), mname, df_cs(ybuf), buf));
	(void)ui_reply_detail(reply, df_cs("\t"));
	(void)ui_reply_detail(reply, n2);
	tooltip_line(reply, df_tt(DF_T_OPEN_CREATED_MODIFIED));
	sidebar_preview(reply, state.history.rep_paths[state.history.hover_month]);
	return UI_ANSWERED;
}

static uint32_t handle_face_row_tooltip(ui_reply* reply)
{
	const ld_rectf b = state.view.face_row.control.bounds;
	const int32_t part = state.view.face_row.inside
	                         ? face_row_part_at(state.view.face_row.pointer, (ld_rectf){0, 0, b.width, b.height}, 4.0f)
	                         : -1;
	if (part < 0)
	{
		return UI_DEFAULT;
	}
	const int32_t shown = face_row_shown_count(state.view.face_row.control.bounds, 4.0f);
	ld_rectf parts[DF_FACE_ROW_CAP + 1];
	const size_t count = face_row_parts(b, 4.0f, parts, DF_FACE_ROW_CAP + 1);
	if ((size_t)part < count)
	{
		ui_reply_tooltip_anchor(reply, parts[part]);
	}
	if (part == shown)
	{
		(void)ui_reply_text(reply, df_tt(DF_T_COMMAND_FACES));
		uint8_t hbuf[128];
		const dd_string hint = sidebar_command_hint(DF_CMD_FACES, dd_slice_of(hbuf, sizeof hbuf));
		if (hint.len > 0)
		{
			(void)ui_reply_detail(reply, hint);
		}
		return UI_ANSWERED;
	}
	if ((size_t)part >= state.face_row.sources.count)
	{
		return UI_DEFAULT;
	}
	const df_face_row_source* s = (const df_face_row_source*)df_array_at(&state.face_row.sources, (size_t)part);
	(void)ui_reply_text(reply, s->name.len > 0 ? s->name : df_tt(DF_T_UNKNOWN));
	char pb[128];
	const dd_string pics = df_format_plural(DF_P_FACES_PICTURES_FMT, (int64_t)s->pictures, 0,
	                                        dd_slice_of(pb, sizeof pb));
	(void)ui_reply_detail(reply, pics);
	if (s->suggested > 0)
	{
		tooltip_line(reply, df_format_plural(DF_P_FACES_SUGGESTED_COUNT_FMT, (int64_t)s->suggested, 0,
		                                     dd_slice_of(pb, sizeof pb)));
	}
	tooltip_line(reply, df_tt(DF_T_FACES_CLICK_TO_SEARCH));
	reply_preview(reply, state.face_row.surfaces[part], &state.face_row.textures[part]);
	return UI_ANSWERED;
}

uint32_t df_sidebar_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;

	switch (e->type)
	{
	case UI_EV_OPENED:
		ui_view_set_tooltips_enabled(view, df_setting()->show_help_tooltips);
		if (state.vs != NULL)
		{
			df_sidebar_populate_drives(state.vs);
		}
		return UI_DONE;

	case UI_EV_CLOSED: df_sidebar_free_graphics_resources(); return UI_DONE;

	case UI_EV_PRESS:
		if (e->id >= ID_SIDE_HEAD && e->id < ID_SIDE_ROWS)
		{
			const uint32_t group = e->id >= ID_SIDE_TITLE ? e->id - ID_SIDE_TITLE : e->id - ID_SIDE_HEAD;
			state.view.collapsed[group] = !state.view.collapsed[group];
			sidebar_show_group(group);
			return UI_DONE;
		}
		if (e->id == ID_SIDE_INDEXING)
		{
			df_frame_invoke(DF_CMD_OPTIONS);
			return UI_DONE;
		}
		if (e->id == ID_SIDE_FACE_INDEXING)
		{
			df_frame_invoke(DF_CMD_FACES);
			return UI_DONE;
		}
		break;

	case UI_EV_TOGGLE:
		if (e->id == ID_SIDE_FACE_SWITCH && state.vs != NULL)
		{
			df_turn_on_face_search(state.vs, true, true, NULL, NULL);
			return UI_DONE;
		}
		break;

	case UI_EV_OPEN:
		if (sidebar_list_id(e->id) && e->item != 0 && state.vs != NULL)
		{
			const df_sidebar_row* r = find_row_by_key(e->item);
			if (r != NULL)
			{
				open_row(r);
				return UI_DONE;
			}
		}
		break;

	case UI_EV_CONTEXT:
		(void)ui_menu_show(view, DF_MENU_SIDEBAR, e->id, sidebar_list_id(e->id) ? e->item : 0, e->in.point);
		return UI_DONE;

	case UI_Q_MENU:
		if (e->id == DF_MENU_SIDEBAR && e->in.value == DF_DYN_MENU_SIDEBAR_ROWS)
		{
			const df_sidebar_row* r = find_row_by_key(e->item);
			if (r == NULL)
			{
				return UI_DEFAULT;
			}
			ui_choice c;
			memset(&c, 0, sizeof c);
			c.text = df_tt(DF_T_COMMAND_OPEN);
			c.icon = DF_ICON_OPEN_ONE;
			c.command = DF_SIDE_MENU_OPEN;
			c.item = r->key;
			(void)ui_reply_choice(reply, &c);

			dd_string folder = df_string_empty();
			if (r->is_drive)
			{
				folder = r->drive_name;
			}
			else
			{
				folder = df_packed_search_single_folder(r->search);
			}

			if (folder.len > 0)
			{
				memset(&c, 0, sizeof c);
				c.text = df_tt(DF_T_COMMAND_REVIEW_FACES);
				c.icon = DF_ICON_ALBUM_ARTIST;
				c.command = DF_SIDE_MENU_REVIEW_FACES;
				c.item = r->key;
				(void)ui_reply_choice(reply, &c);

				memset(&c, 0, sizeof c);
				c.text = df_tt(DF_T_COMMAND_SHOW_IN_FILE_BROWSER);
				c.command = DF_SIDE_MENU_SHOW_IN_BROWSER;
				c.item = r->key;
				(void)ui_reply_choice(reply, &c);

				memset(&c, 0, sizeof c);
				c.text = df_tt(DF_T_COMMAND_EDIT_COPY_ITEM_PATH);
				c.icon = DF_ICON_EDIT_COPY;
				c.command = DF_SIDE_MENU_COPY_PATH;
				c.item = r->key;
				(void)ui_reply_choice(reply, &c);

				memset(&c, 0, sizeof c);
				c.text = df_tt(DF_T_COMMAND_FILE_PROPERTIES);
				c.icon = DF_ICON_DOCUMENT_INFORMATION;
				c.command = DF_SIDE_MENU_PROPERTIES;
				c.item = r->key;
				(void)ui_reply_choice(reply, &c);
			}

			if (r->row_key.len > 2 && r->row_key.p[0] == 't' && r->row_key.p[1] == ':' &&
			    (!r->summary_known || df_file_group_histogram_total_items(&r->summary).count > 0))
			{
				memset(&c, 0, sizeof c);
				c.text = df_tt(DF_T_TAG_RENAME_EVERYWHERE);
				c.icon = DF_ICON_RENAME;
				c.command = DF_SIDE_MENU_TAG_RENAME;
				c.item = r->key;
				(void)ui_reply_choice(reply, &c);

				if (r->summary_known)
				{
					char rmbuf[128];
					const uint64_t tc = df_file_group_histogram_total_items(&r->summary).count;
					memset(&c, 0, sizeof c);
					c.text = df_format_plural(DF_P_TAG_REMOVE_FROM_FMT, (int64_t)tc, 0,
					                          dd_slice_of((uint8_t*)rmbuf, sizeof rmbuf));
					c.icon = DF_ICON_REMOVE2;
					c.command = DF_SIDE_MENU_TAG_REMOVE;
					c.item = r->key;
					(void)ui_reply_choice(reply, &c);
				}
			}
			(void)ui_reply_choice(reply, &(ui_choice){.flags = UI_CHOICE_SEPARATOR});
			return UI_ANSWERED;
		}
		break;

	case UI_EV_COMMAND:
		if (e->id >= DF_SIDE_MENU_OPEN && e->id <= DF_SIDE_MENU_TAG_REMOVE)
		{
			const df_sidebar_row* r = find_row_by_key(e->item);
			if (r == NULL)
			{
				return UI_DONE;
			}
			dd_string folder = r->is_drive ? r->drive_name : df_packed_search_single_folder(r->search);
			switch (e->id)
			{
			case DF_SIDE_MENU_OPEN:
				if (state.vs != NULL)
				{
					open_row(r);
				}
				break;
			case DF_SIDE_MENU_REVIEW_FACES:
				if (state.vs != NULL && folder.len > 0)
				{
					df_view_faces_review_folder(state.vs, folder);
				}
				break;
			case DF_SIDE_MENU_SHOW_IN_BROWSER:
				if (folder.len > 0)
				{
					(void)sys_reveal_path(folder, NULL);
				}
				break;
			case DF_SIDE_MENU_COPY_PATH:
				if (folder.len > 0)
				{
					pf_clip_data clip;
					memset(&clip, 0, sizeof clip);
					clip.text = folder;
					(void)pf_clipboard_set(&clip);
				}
				break;
			case DF_SIDE_MENU_PROPERTIES:
				if (folder.len > 0)
				{
					const dd_view_string paths = {&folder, 1};
					df_show_file_properties(df_frame_window(), paths);
				}
				break;
			case DF_SIDE_MENU_TAG_RENAME:
			case DF_SIDE_MENU_TAG_REMOVE:
				if (r->row_key.len > 2 && r->row_key.p[0] == 't' && r->row_key.p[1] == ':')
				{
					const dd_string tag = {r->row_key.p + 2, r->row_key.len - 2};
					df_frame_open_tag_review(tag, e->id == DF_SIDE_MENU_TAG_RENAME);
				}
				break;
			default: break;
			}
			return UI_DONE;
		}
		break;

	case UI_Q_TOOLTIP:
		state.wanted_preview = (df_preview_key){0};
		if (sidebar_list_id(e->id))
		{
			return handle_row_tooltip(e->item, reply);
		}
		if (e->id == ID_SIDE_LINK_FAV_TAGS || e->id == ID_SIDE_LINK_EDIT_TAGS || e->id == ID_SIDE_LINK_CUSTOMISE)
		{
			const uint32_t label = e->id == ID_SIDE_LINK_CUSTOMISE                 ? DF_T_COMMAND_CUSTOMISE
			                       : e->id == ID_SIDE_LINK_EDIT_TAGS               ? DF_T_CUSTOMISE_TAGS_TITLE
			                       : df_setting()->sidebar.show_favorite_tags_only ? DF_T_COMMAND_ALL_TAGS
			                                                                       : DF_T_COMMAND_FAVORITE_TAGS;
			(void)ui_reply_text(reply, df_tt(label));
			return UI_ANSWERED;
		}
		if (e->id == ID_SIDE_PIE)
		{
			return handle_pie_tooltip(reply);
		}
		if (e->id == ID_SIDE_GLOBE)
		{
			return handle_globe_tooltip(reply);
		}
		if (e->id == ID_SIDE_HISTORY)
		{
			return handle_history_tooltip(reply);
		}
		if (e->id == ID_SIDE_FACE_ROW)
		{
			return handle_face_row_tooltip(reply);
		}
		if (e->id == ID_SIDE_FACE_SWITCH)
		{
			ui_reply_tooltip_anchor(reply, state.view.face_switch.control.bounds);
			(void)ui_reply_text(reply, df_tt(DF_T_FACE_SCAN));
			(void)ui_reply_detail(reply, df_tt(DF_T_FACE_SEARCH_LOCAL));
			return UI_ANSWERED;
		}
		if (e->id == ID_SIDE_INDEXING)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_OPTIONS_TITLE));
			(void)ui_reply_detail(reply, df_tt(DF_T_INDEXING_MESSAGE));
			return UI_ANSWERED;
		}
		if (e->id == ID_SIDE_FACE_INDEXING)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_INDEXING_FACES));
			(void)ui_reply_detail(reply, df_tt(DF_T_FACE_SEARCH_LOCAL));
			return UI_ANSWERED;
		}
		break;

	case UI_EV_PAINT:
		if (e->id == ID_SIDE_INDEX_GROUND || e->id == ID_SIDE_FACE_GROUND)
		{
			const ui_paint_event* p = &e->in.paint;
			/* Tint the theme ground so the flat button keeps its usual light or dark text. */
			draw_list_fill_rounded_rect(p->rec, p->pixels, (int32_t)lroundf(5.0f * p->scale),
			                            draw_color_rgba8(210, 89, 0, 153));
			return UI_DONE;
		}
		if (e->id == ID_SIDE_PIE)
		{
			pie_paint(&e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_SIDE_GLOBE)
		{
			globe_paint(&e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_SIDE_HISTORY)
		{
			history_paint(&e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_SIDE_FACE_ROW)
		{
			face_row_paint(&e->in.paint);
			return UI_DONE;
		}
		break;

	case UI_EV_POINTER:
	{
		const ui_input* in = &e->in.input;
		if (in->button == UI_POINTER_RIGHT && (in->kind == UI_IN_POINTER_DOWN || in->kind == UI_IN_POINTER_UP))
		{
			return UI_DEFAULT;
		}
		if (e->id == ID_SIDE_PIE)
		{
			const float scale = view->scale > 0.0f ? view->scale : 1.0f;
			const ld_rectf b = state.view.pie.control.bounds;
			const uint16_t id = in->at.x >= 0.0f && in->at.y >= 0.0f && in->at.x < b.width && in->at.y < b.height
			                        ? id_at_buf(state.pie.ids, state.pie.id_extent, (int32_t)(in->at.x * scale),
			                                    (int32_t)(in->at.y * scale))
			                        : 0;
			if (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_LEAVE)
			{
				const uint16_t hot = in->kind == UI_IN_POINTER_LEAVE ? 0 : id;
				const bool center = hot == DF_PIE_CHART_HOLE_ID;
				const bool ch = state.pie.center_hover != center;
				const int32_t seg = hot >= DF_PIE_CHART_WEDGE_ID_BASE ? (int32_t)(hot - DF_PIE_CHART_WEDGE_ID_BASE)
				                                                      : -1;
				state.pie.center_hover = center;
				if (pie_hover_segment(seg) || ch)
				{
					ui_update(view, ID_SIDE_PIE);
					ui_tooltip_refresh(view, ID_SIDE_PIE);
				}
			}
			else if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
			{
				state.pie.pressed = id;
			}
			else if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
			{
				const bool clicked = id != 0 && state.pie.pressed == id;
				state.pie.pressed = 0;
				if (clicked && id == DF_PIE_CHART_HOLE_ID)
				{
					df_frame_invoke(DF_CMD_OPTIONS);
				}
				else if (clicked && id >= DF_PIE_CHART_WEDGE_ID_BASE &&
				         id < DF_PIE_CHART_WEDGE_ID_BASE + DF_PIE_CHART_SEGMENT_COUNT && state.vs != NULL)
				{
					const df_file_group_ref fg = state.pie.entries[id - DF_PIE_CHART_WEDGE_ID_BASE].group;
					if (fg != NULL)
					{
						df_search s;
						df_search_init(&s);
						(void)df_search_add_media_type(&s, fg);
						df_view_state_open(state.vs, &s, (dd_view_string){NULL, 0});
					}
				}
			}
			else if (in->kind == UI_IN_CAPTURE_LOST)
			{
				state.pie.pressed = 0;
			}
			return UI_DONE;
		}
		if (e->id == ID_SIDE_GLOBE)
		{
			const ld_rectf bounds = state.view.globe.control.bounds;
			const ld_rectf b = {0, 0, bounds.width, bounds.height};
			const ld_rectf exp = globe_expand_bounds(b);
			const bool in_exp = ld_rectf_contains(exp, in->at);
			if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
			{
				globe_set_hover(view, in_exp ? -1 : globe_location_at(b, in->at), in_exp);
				if (in_exp)
				{
					state.globe.expand_pressed = true;
				}
				else
				{
					state.globe.tracking = true;
					state.globe.turned = false;
					state.globe.drag_start = in->at;
					state.globe.drag_start_view = state.globe.view;
					state.globe.drag_start_view_is_user_set = state.globe.view_is_user_set;
					state.view.globe.cursor = UI_CURSOR_GRABBING;
				}
			}
			else if (in->kind == UI_IN_POINTER_MOVE)
			{
				if (state.globe.tracking)
				{
					const ld_point drag = {(int32_t)(in->at.x - state.globe.drag_start.x),
					                       (int32_t)(in->at.y - state.globe.drag_start.y)};
					if (abs(drag.x) > 2 || abs(drag.y) > 2)
					{
						state.globe.turned = true;
					}
					const ld_rect br = {0, 0, (int32_t)b.width, (int32_t)b.height};
					const df_gps turned = df_globe_view_from_drag(state.globe.drag_start_view, drag,
					                                              globe_projection(br).radius);
					if (!df_gps_equal(turned, state.globe.view))
					{
						state.globe.view = turned;
						state.globe.view_is_user_set = true;
						state.globe.tex_invalid = true;
						globe_set_hover(view, -1, false);
						sidebar_publish_globe_turn();
						ui_update(view, ID_SIDE_GLOBE);
					}
				}
				else
				{
					const int32_t loc = in_exp || state.globe.expand_pressed ? -1 : globe_location_at(b, in->at);
					globe_set_hover(view, loc, in_exp);
					state.view.globe.cursor = in_exp ? UI_CURSOR_ARROW : UI_CURSOR_GRAB;
				}
			}
			else if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
			{
				const int32_t loc = in_exp ? -1 : globe_location_at(b, in->at);
				globe_set_hover(view, loc, in_exp);
				state.view.globe.cursor = in_exp ? UI_CURSOR_ARROW : UI_CURSOR_GRAB;
				if (state.globe.expand_pressed)
				{
					state.globe.expand_pressed = false;
					if (in_exp)
					{
						df_frame_invoke(DF_CMD_EXPLORE);
					}
				}
				else
				{
					const bool was_pressed = state.globe.tracking;
					const bool was_turning = state.globe.turned;
					state.globe.tracking = false;
					if (df_sidebar_should_invoke_globe_release(was_pressed, was_turning,
					                                           ld_rectf_contains(b, in->at)) &&
					    loc >= 0 && state.vs != NULL)
					{
						const df_map_location_area* area = (const df_map_location_area*)
							df_array_at(&state.globe.locations, (size_t)loc);
						const df_search s = df_map_area_search(area);
						df_view_state_open(state.vs, &s, (dd_view_string){NULL, 0});
					}
				}
			}
			else if (in->kind == UI_IN_POINTER_LEAVE || in->kind == UI_IN_CAPTURE_LOST)
			{
				if (in->kind == UI_IN_CAPTURE_LOST)
				{
					state.globe.tracking = false;
					state.globe.expand_pressed = false;
					state.view.globe.cursor = UI_CURSOR_GRAB;
				}
				globe_set_hover(view, -1, false);
			}
			return UI_DONE;
		}
		if (e->id == ID_SIDE_HISTORY)
		{
			const float scale = view->scale > 0.0f ? view->scale : 1.0f;
			if (in->kind == UI_IN_WHEEL)
			{
				(void)history_pan_to(state.history.pan_years - (double)(in->delta.y * scale) / 120.0);
			}
			else if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
			{
				state.history.tracking = true;
				state.history.dragged = false;
				state.history.drag_start_x = in->at.x;
				state.history.pan_origin = state.history.pan_years;
				state.history.pan_origin_user_set = state.history.window_is_user_set;
			}
			else if (in->kind == UI_IN_POINTER_MOVE)
			{
				if (state.history.tracking)
				{
					const float delta = in->at.x - state.history.drag_start_x;
					if (fabsf(delta) > 3.0f)
					{
						state.history.dragged = true;
					}
					if (state.history.dragged)
					{
						(void)history_pan_to(state.history.pan_origin -
						                     (double)(delta * scale) / (double)df_max_i32(1, state.history.year_width));
					}
				}
				else
				{
					history_set_hover(view, history_month_at(in->at, scale));
				}
			}
			else if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT && state.history.tracking)
			{
				state.history.tracking = false;
				const int32_t month = history_month_at(in->at, scale);
				history_set_hover(view, month);
				if (!state.history.dragged && month >= 0)
				{
					history_open_month(state.history.current_year - month / DF_HIST_COLS, month % DF_HIST_COLS,
					                   in->mods);
				}
			}
			else if (in->kind == UI_IN_CAPTURE_LOST)
			{
				state.history.tracking = false;
				history_set_hover(view, -1);
			}
			else if (in->kind == UI_IN_POINTER_LEAVE)
			{
				history_set_hover(view, -1);
			}
			return UI_DONE;
		}
		if (e->id == ID_SIDE_FACE_ROW)
		{
			const ld_rectf bounds = state.view.face_row.control.bounds;
			const ld_rectf b = {0, 0, bounds.width, bounds.height};
			if (in->kind == UI_IN_POINTER_MOVE)
			{
				const int32_t p = face_row_part_at(in->at, b, 4.0f);
				if (p != state.face_row.hover)
				{
					const int32_t command = face_row_shown_count(b, 4.0f);
					const bool command_changed = p == command || state.face_row.hover == command;
					state.face_row.hover = p;
					ui_update(view, ID_SIDE_FACE_ROW);
					if (command_changed)
					{
						ui_tooltip_retarget(view, ID_SIDE_FACE_ROW, p == command ? 0 : -1);
					}
					else
					{
						ui_tooltip_refresh(view, ID_SIDE_FACE_ROW);
					}
				}
			}
			else if (in->kind == UI_IN_POINTER_LEAVE && state.face_row.hover != -1)
			{
				state.face_row.hover = -1;
				ui_update(view, ID_SIDE_FACE_ROW);
			}
			else if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
			{
				state.face_row.pressed = (uint32_t)(face_row_part_at(in->at, b, 4.0f) + 1);
			}
			else if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
			{
				const int32_t part = face_row_part_at(in->at, b, 4.0f);
				const bool clicked = part >= 0 && state.face_row.pressed == (uint32_t)(part + 1);
				state.face_row.pressed = 0;
				if (clicked)
				{
					face_row_act(part);
				}
			}
			else if (in->kind == UI_IN_CAPTURE_LOST)
			{
				state.face_row.pressed = 0;
			}
			return UI_DONE;
		}
		break;
	}

	case UI_EV_KEY:
		if (e->in.input.kind == UI_IN_KEY_DOWN)
		{
			const uint16_t key = e->in.input.key;
			if (e->id == ID_SIDE_GLOBE)
			{
				if (key == UI_KEY_ESCAPE && state.globe.tracking)
				{
					const bool changed = !df_gps_equal(state.globe.drag_start_view, state.globe.view);
					state.globe.tracking = false;
					state.globe.turned = false;
					state.globe.view = state.globe.drag_start_view;
					state.globe.view_is_user_set = state.globe.drag_start_view_is_user_set;
					state.globe.tex_invalid = true;
					state.view.globe.cursor = UI_CURSOR_GRAB;
					if (changed)
					{
						sidebar_publish_globe_turn();
					}
					ui_update(view, ID_SIDE_GLOBE);
					return UI_DONE;
				}
				if (key == UI_KEY_ENTER || key == UI_KEY_SPACE)
				{
					df_frame_invoke(DF_CMD_EXPLORE);
					return UI_DONE;
				}
			}
			else if (e->id == ID_SIDE_HISTORY)
			{
				if (key == UI_KEY_ESCAPE && state.history.tracking)
				{
					state.history.tracking = false;
					state.history.dragged = true;
					(void)history_pan_to(state.history.pan_origin);
					state.history.window_is_user_set = state.history.pan_origin_user_set;
					return UI_DONE;
				}
				/* Only this UI callback uses the list, before it opens a month or updates the view. */
				static df_hist_month_item months[DF_HIST_COLS * DF_MAX_HISTORY_YEARS];
				const size_t mn = history_keyboard_months(months, DF_HIST_COLS * DF_MAX_HISTORY_YEARS);
				if (mn > 0)
				{
					if (key == UI_KEY_ENTER || key == UI_KEY_SPACE)
					{
						const int32_t idx = df_clamp_i32(state.history.kbd_index, 0, (int32_t)mn - 1);
						history_open_month(months[idx].year, months[idx].month, e->in.input.mods);
						return UI_DONE;
					}
					static df_keyboard_part parts[DF_HIST_COLS * DF_MAX_HISTORY_YEARS];
					const ld_size size = history_pixel_extent();
					const ld_rect b = {0, 0, size.width, size.height};
					for (size_t i = 0; i < mn; ++i)
					{
						const ld_rect mb = history_month_bounds(b, months[i].year, months[i].month);
						parts[i].key = (uint64_t)i + 1u;
						parts[i].bounds = (ld_rectf){(float)mb.left, (float)mb.top, (float)(mb.right - mb.left),
						                             (float)(mb.bottom - mb.top)};
					}
					const int32_t next = df_step_keyboard_part((df_keyboard_part_view){parts, mn},
					                                           state.history.kbd_index, key);
					if (next >= 0)
					{
						state.history.kbd_index = next;
						state.history.hover_month = history_offset_of_year(months[next].year) * DF_HIST_COLS +
						                            months[next].month;
						ui_update(view, ID_SIDE_HISTORY);
						return UI_DONE;
					}
				}
			}
			else if (e->id == ID_SIDE_FACE_ROW)
			{
				ld_rectf pbounds[DF_FACE_ROW_CAP + 1];
				const size_t pn = face_row_parts(state.view.face_row.control.bounds, 4.0f, pbounds,
				                                 DF_FACE_ROW_CAP + 1);
				if (pn > 0)
				{
					if (key == UI_KEY_ENTER || key == UI_KEY_SPACE)
					{
						face_row_act(df_clamp_i32(state.face_row.kbd_index, 0, (int32_t)pn - 1));
						return UI_DONE;
					}
					df_keyboard_part parts[DF_FACE_ROW_CAP + 1];
					for (size_t i = 0; i < pn; ++i)
					{
						parts[i].key = (uint64_t)i + 1u;
						parts[i].bounds = pbounds[i];
					}
					const int32_t next = df_step_keyboard_part((df_keyboard_part_view){parts, pn},
					                                           state.face_row.kbd_index, key);
					if (next >= 0)
					{
						state.face_row.kbd_index = next;
						ui_update(view, ID_SIDE_FACE_ROW);
						return UI_DONE;
					}
				}
			}
		}
		break;

	default: break;
	}

	return df_frame_common_event(view, e, reply);
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

ui_view* df_sidebar_view(void)
{
	return &state.view.view;
}

void df_sidebar_init(df_view_state* s)
{
	if (!state.initialized)
	{
		clear_state();
		state.view.pie.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER;
		state.view.pie.height_per_width = (float)DF_PIE_ASPECT;
		state.view.pie.height_extra = 2.0f;
		state.view.globe.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS;
		state.view.globe.height_per_width = 1.0f;
		state.view.globe.cursor = UI_CURSOR_GRAB;
		state.view.history.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_KEYS;
		state.view.face_row.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS;
		df_array_init(&state.rows, sizeof(df_sidebar_row));
		df_array_init(&state.sections, sizeof(ui_section));
		df_array_init(&state.drives, sizeof(df_sidebar_drive));
		df_array_init(&state.root_totals, sizeof(df_folder_total));
		df_array_init(&state.top_people, sizeof(df_face_row_source));
		df_array_init(&state.globe.locations, sizeof(df_map_location_area));
		df_array_init(&state.globe.resolved_areas, sizeof(df_globe_resolved));
		df_array_init(&state.globe.resolving_keys, sizeof(uint32_t));
		df_array_init(&state.globe.reps, sizeof(df_globe_rep));
		df_array_init(&state.face_row.sources, sizeof(df_face_row_source));

		state.show_face_switch = true;
		state.last_indexing_perc = -1;
		state.pie.pie_invalid = true;
		state.history.hover_month = -1;
		state.history.chart_invalid = true;
		state.globe.hover_location = -1;
		state.globe.resolved_lang_bit = -1;
		state.globe.view = df_gps_empty();
		state.globe.drag_start_view = df_gps_empty();
		df_globe_renderer_init(&state.globe.renderer);
		state.globe.surface_original = df_globe_load_world_map();
		state.globe.surface = state.globe.surface_original;
		if (state.globe.surface != NULL)
		{
			df_globe_renderer_set_source(&state.globe.renderer, state.globe.surface);
		}
		state.globe.tex_invalid = true;
		state.face_row.hover = -1;
		state.initialized = true;
	}
	state.vs = s;
	history_populate(NULL);
}

void df_sidebar_reset(void)
{
	if (!state.initialized)
	{
		return;
	}
	state.preview_pending = 0;
	sys_atomic_store_u32(&counts_pending, 0);
	df_sidebar_free_graphics_resources();
	if (state.face_overview != NULL)
	{
		df_overview_release(state.face_overview);
		state.face_overview = NULL;
	}
	df_globe_renderer_free(&state.globe.renderer);
	if (state.globe.surface != NULL && state.globe.surface != state.globe.surface_original)
	{
		df_image_release(state.globe.surface);
	}
	if (state.globe.surface_original != NULL)
	{
		df_image_release(state.globe.surface_original);
	}
	for (uint32_t i = 0; i < SIDE_GROUPS; ++i)
	{
		ui_unbind(&state.view.view, ID_SIDE_ROWS + i);
	}
	free_rows(&state.rows);
	df_array_free(&state.sections);
	df_array_free(&state.drives);
	df_array_free(&state.root_totals);
	df_array_free(&state.top_people);
	df_array_free(&state.globe.locations);
	df_array_free(&state.globe.resolved_areas);
	df_array_free(&state.globe.resolving_keys);
	df_array_free(&state.globe.reps);
	df_array_free(&state.face_row.sources);
	for (size_t i = 0; i < DF_FACE_ROW_CAP; ++i)
	{
		df_image_release(state.face_row.surfaces[i]);
	}
	df_image_release(state.preview);
	clear_state();
}

void df_sidebar_free_graphics_resources(void)
{
	draw_textures* textures = pf_textures();
	if (textures != NULL)
	{
		if (state.preview_texture.generation != 0)
		{
			draw_textures_remove(textures, state.preview_texture);
		}
		if (state.pie.tex.generation != 0)
		{
			draw_textures_remove(textures, state.pie.tex);
		}
		state.preview_texture = (draw_texture_ref){0};
		if (state.history.tex.generation != 0)
		{
			draw_textures_remove(textures, state.history.tex);
		}
		if (state.globe.tex.generation != 0)
		{
			draw_textures_remove(textures, state.globe.tex);
		}
		if (state.globe.marker_tex.generation != 0)
		{
			draw_textures_remove(textures, state.globe.marker_tex);
		}
		for (size_t i = 0; i < DF_FACE_ROW_CAP; ++i)
		{
			if (state.face_row.textures[i].generation != 0)
			{
				draw_textures_remove(textures, state.face_row.textures[i]);
			}
		}
	}
	state.pie.tex.index = 0;
	state.pie.tex.generation = 0;
	state.pie.pie_invalid = true;
	free_image_and_ids(&state.pie.surface, &state.pie.ids, &state.pie.id_extent);

	state.history.tex.index = 0;
	state.history.tex.generation = 0;
	state.history.chart_invalid = true;
	df_chart_surface_free(&state.history.chart);

	state.globe.tex.index = 0;
	state.globe.tex.generation = 0;
	state.globe.marker_tex.index = 0;
	state.globe.marker_tex.generation = 0;
	if (state.globe.globe_surface != NULL)
	{
		df_image_release(state.globe.globe_surface);
		state.globe.globe_surface = NULL;
	}
	state.globe.rendered_extent = (ld_size){0, 0};
	state.globe.tex_invalid = true;

	for (size_t i = 0; i < DF_FACE_ROW_CAP; ++i)
	{
		state.face_row.textures[i].index = 0;
		state.face_row.textures[i].generation = 0;
	}
}

void df_sidebar_populate_file_types_and_dates(df_view_state* s)
{
	if (s == NULL || s->item_index == NULL)
	{
		return;
	}
	const df_index_histograms* histograms = df_index_state_histograms(s->item_index);
	if (histograms != NULL)
	{
		pie_populate(histograms);
		history_populate(&histograms->dates);
		df_index_histograms_release(histograms);
	}
	ui_update(&state.view.view, ID_SIDE_PIE);
	ui_update(&state.view.view, ID_SIDE_HISTORY);
}

void df_sidebar_populate(df_view_state* s)
{
	if (s == NULL || s->item_index == NULL)
	{
		return;
	}
	if (!state.initialized)
	{
		df_sidebar_init(s);
	}
	state.vs = s;
	const df_index_histograms* histograms = df_index_state_histograms(s->item_index);
	if (histograms != NULL)
	{
		pie_populate(histograms);
		history_populate(&histograms->dates);
		df_array map_locs;
		df_array_init(&map_locs, sizeof(df_map_location_area));
		(void)df_index_histograms_map_locations(histograms, globe_cell_span(), &map_locs);
		(void)globe_populate(&histograms->locations, &map_locs);
		df_array_free(&map_locs);
		df_index_histograms_release(histograms);
	}

	df_sidebar_rebuild_job* job = (df_sidebar_rebuild_job*)dd_alloc(df_alloc(), sizeof *job);
	if (job == NULL)
	{
		return;
	}
	memset(job, 0, sizeof *job);
	job->index = s->item_index;
	job->request_id = ++state.structural_request_id;
	const df_settings* st = df_setting();
	job->cfg = st->sidebar;
	memcpy(job->favorite_tags, st->favorite_tags, sizeof job->favorite_tags);
	df_array_init(&job->favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&job->favorite_searches, &st->favorite_searches);
	df_array_init(&job->existing, sizeof(df_existing_summary));
	for (size_t i = 0; i < state.rows.count; ++i)
	{
		const df_sidebar_row* r = (const df_sidebar_row*)df_array_at(&state.rows, i);
		df_existing_summary* ex = (df_existing_summary*)df_array_push(&job->existing);
		if (ex != NULL)
		{
			ex->hash = r->key;
			ex->key = r->row_key;
			ex->counts = r->summary;
			ex->known = r->summary_known;
		}
	}
	df_array_init(&job->drives, sizeof(df_sidebar_drive));
	(void)df_array_copy(&job->drives, &state.drives);
	df_array_init(&job->rows, sizeof(df_sidebar_row));
	job->rows.alloc = df_alloc_for(DF_MEMORY_SIDEBAR);
	df_array_init(&job->sections, sizeof(ui_section));
	df_array_init(&job->top_people, sizeof(df_face_row_source));
	df_array_init(&job->root_totals, sizeof(df_folder_total));
	df_array_init(&job->globe_reps, sizeof(df_globe_rep));
	job->globe_span = job->cfg.show_world_map && state.globe.locations.count != 0 ? globe_cell_span() : 0;

	/* Refused, the job is released: the sidebar keeps its rows until the next change. */
	(void)df_async_post_owned(DF_QUEUE_SIDEBAR, sidebar_rebuild_worker, job, sidebar_rebuild_job_release);
}

void df_sidebar_populate_drives(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	state.vs = s;
	df_drives_job* job = (df_drives_job*)dd_alloc(df_alloc(), sizeof *job);
	if (job == NULL)
	{
		return;
	}
	df_array_init(&job->drives, sizeof(df_sidebar_drive));
	/* Refused, the job is released: the drive list keeps what it had. */
	(void)df_async_post_owned(DF_QUEUE_SIDEBAR, drives_worker, job, drives_job_release);
}

void df_sidebar_counts_changed(df_view_state* s)
{
	if (s == NULL || s->item_index == NULL || !df_index_state_is_init_complete(s->item_index))
	{
		return;
	}
	state.vs = s;
	/* One count at a time: a change while one is out is counted again when it reports, so a run of changes costs at
	   most two passes. */
	if (sys_atomic_load_u32(&counts_pending) != 0)
	{
		state.counts_dirty = true;
		return;
	}
	df_counts_job* job = (df_counts_job*)dd_alloc(df_alloc(), sizeof *job);
	if (job == NULL)
	{
		return;
	}
	memset(job, 0, sizeof *job);
	job->index = s->item_index;
	if (++counts_request == 0)
	{
		++counts_request;
	}
	job->request = counts_request;
	job->current_search = s->search;
	df_array_init(&job->queries, sizeof(df_row_query_item));
	job->queries.alloc = df_alloc_for(DF_MEMORY_SIDEBAR);
	(void)df_array_reserve(&job->queries, state.rows.count);
	df_array_init(&job->shown, sizeof(dd_string));
	df_array_init(&job->results, sizeof(df_row_count_result));

	for (size_t i = 0; i < state.rows.count; ++i)
	{
		const df_sidebar_row* r = (const df_sidebar_row*)df_array_at(&state.rows, i);
		df_row_query_item* q = (df_row_query_item*)df_array_push(&job->queries);
		if (q != NULL)
		{
			q->hash = r->key;
			q->key = r->row_key;
			q->search = df_packed_search_retain(r->search);
			q->sum_kind = r->sum_kind;
			q->sum_arg = r->sum_arg;
			q->sum_rating = r->sum_rating;
		}
	}

	for (size_t i = 0; i < df_item_set_count(&s->display_items); ++i)
	{
		const df_item* item = df_item_set_at(&s->display_items, i);
		if (!df_item_is_folder(item))
		{
			dd_string* p = (dd_string*)df_array_push(&job->shown);
			if (p != NULL)
			{
				char pbuf[DF_PATH_CAP];
				*p = df_intern(df_item_path(item, dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
			}
		}
	}

	sys_atomic_store_u32(&counts_pending, job->request);
	if (df_async_post_owned(DF_QUEUE_SIDEBAR, counts_worker, job, counts_job_release) != DD_OK)
	{
		sys_atomic_store_u32(&counts_pending, 0);
		df_log_once(df_cs("sidebar"), df_cs("Could not queue the sidebar counts"));
	}
}

void df_sidebar_forget_view_state(const df_view_state* s)
{
	if (state.vs == s)
	{
		state.vs = NULL;
	}
}

void df_sidebar_update_current_search(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	bool changed = false;
	for (size_t i = 0; i < state.rows.count; ++i)
	{
		df_sidebar_row* r = (df_sidebar_row*)df_array_at(&state.rows, i);
		const bool sel = df_packed_search_eq(r->search, &s->search);
		const uint8_t next = sel ? (uint8_t)(r->ui_state | UI_ITEM_SELECTED)
		                         : (uint8_t)(r->ui_state & (uint8_t)~UI_ITEM_SELECTED);
		if (next != r->ui_state)
		{
			r->ui_state = next;
			changed = true;
		}
	}
	if (changed)
	{
		sidebar_rows_changed();
	}
	if (history_set_current_search(&s->search))
	{
		ui_update(&state.view.view, ID_SIDE_HISTORY);
	}
}

static void refresh_face_row_internal(df_view_state* s)
{
	if (s == NULL || s->item_index == NULL)
	{
		return;
	}
	df_face_search* fs = s->item_index->faces;
	const bool enabled = fs != NULL && df_face_search_is_enabled(fs);
	const df_overview* ov = enabled ? df_face_search_current_overview(fs) : NULL;
	if (state.face_overview != NULL)
	{
		df_overview_release(state.face_overview);
	}
	state.face_overview = ov;
	state.face_book_generation = fs != NULL ? df_face_book_generation(&fs->book) : 0;

	df_array sources;
	df_array_init(&sources, sizeof(df_face_row_source));

	if (ov != NULL && ov->store != NULL)
	{
		const df_roster* roster = df_face_book_people(&fs->book);
		for (size_t i = 0; i < ov->people.count && sources.count < DF_FACE_ROW_CAP; ++i)
		{
			const df_face_person* person = (const df_face_person*)df_array_at(&ov->people, i);
			if (person->samples.count == 0)
			{
				continue;
			}
			dd_string name = person->name;
			const df_kept_person* kept = roster != NULL ? df_roster_person(roster, person->id) : NULL;
			if (kept != NULL)
			{
				name = kept->name;
			}
			const uint32_t face = *(const uint32_t*)df_array_at(&person->samples, 0);
			const df_picture_run* run = df_face_store_run_of_face(ov->store, face);
			const df_face_entry* fe = df_face_store_entry(ov->store, face);
			df_search ps;
			df_search_init(&ps);
			(void)df_search_add_prop_text(&ps, DF_PROP_PERSON, name);
			char sbuf[DF_NAME_CAP];
			df_face_row_source* dst = (df_face_row_source*)df_array_push(&sources);
			if (dst != NULL)
			{
				dst->path = df_interned_text(run->path);
				dst->area = df_face_entry_bounds(fe);
				dst->has_frame_ms = run->video;
				dst->frame_ms = fe->time_ms;
				dst->name = name;
				dst->pictures = person->confirmed_pictures;
				dst->suggested = (uint32_t)person->suggested.count;
				dst->search = df_intern(df_search_format_terms(&ps, dd_slice_of((uint8_t*)sbuf, sizeof sbuf)));
			}
		}
		if (roster != NULL)
		{
			df_roster_release(roster);
		}
	}

	state.face_row_from_overview = sources.count != 0;
	if (!state.face_row_from_overview && enabled)
	{
		const df_roster* roster = df_face_book_people(&fs->book);
		for (size_t i = 0; i < state.top_people.count && sources.count < DF_FACE_ROW_CAP; ++i)
		{
			const df_face_row_source* tp = (const df_face_row_source*)df_array_at(&state.top_people, i);
			if (ov != NULL && df_overview_file_name_contradicted(ov, tp->path, tp->name))
			{
				continue;
			}
			const dd_string name = roster != NULL ? df_roster_canonical_name(roster, tp->name) : tp->name;
			bool dup = false;
			for (size_t j = 0; j < sources.count; ++j)
			{
				const df_face_row_source* ex = (const df_face_row_source*)df_array_at(&sources, j);
				if (df_text_ieq(ex->name, name))
				{
					dup = true;
					break;
				}
			}
			if (dup)
			{
				continue;
			}
			df_search ps;
			df_search_init(&ps);
			(void)df_search_add_prop_text(&ps, DF_PROP_PERSON, name);
			char sbuf[DF_NAME_CAP];
			df_face_row_source* dst = (df_face_row_source*)df_array_push(&sources);
			if (dst != NULL)
			{
				*dst = *tp;
				dst->name = name;
				dst->search = df_intern(df_search_format_terms(&ps, dd_slice_of((uint8_t*)sbuf, sizeof sbuf)));
			}
		}
		if (roster != NULL)
		{
			df_roster_release(roster);
		}
	}

	face_row_populate(&sources);
	df_array_free(&sources);
}

static void sidebar_faces_changed(df_view_state* s, bool sources_changed)
{
	if (s == NULL || s->item_index == NULL)
	{
		return;
	}
	df_face_search* fs = s->item_index->faces;
	const bool show_switch = fs == NULL || !df_face_search_is_enabled(fs);
	const df_scan_progress prog = df_face_search_progress(fs);
	const bool show_progress = !show_switch && df_scan_progress_left(&prog) > 0;
	const df_overview* ov = show_switch ? NULL : df_face_search_current_overview(fs);
	const uint64_t generation = fs != NULL ? df_face_book_generation(&fs->book) : 0;

	if (show_switch != state.show_face_switch || ov != state.face_overview ||
	    state.face_book_generation != generation || (sources_changed && !show_switch && !state.face_row_from_overview))
	{
		refresh_face_row_internal(s);
	}
	if (ov != NULL)
	{
		df_overview_release(ov);
	}

	if (show_progress)
	{
		const uint64_t pct = prog.eligible > 0
		                         ? (UINT64_C(100) * (uint64_t)(prog.eligible - df_scan_progress_left(&prog))) /
		                               (uint64_t)prog.eligible
		                         : 0;
		const dd_string hdr = df_tt(DF_T_INDEXING_FACES);
		if (df_face_search_is_paused(fs))
		{
			const dd_string ps = df_tt(DF_T_FACE_SEARCH_PAUSED_SHORT);
			snprintf(state.view.face_indexing_buf, sizeof state.view.face_indexing_buf, "%.*s %" PRIu64 "%% - %.*s",
			         (int)hdr.len, (const char*)hdr.p, pct, (int)ps.len, (const char*)ps.p);
		}
		else
		{
			snprintf(state.view.face_indexing_buf, sizeof state.view.face_indexing_buf, "%.*s %" PRIu64 "%%",
			         (int)hdr.len, (const char*)hdr.p, pct);
		}
		ui_update(&state.view.view, ID_SIDE_FACE_INDEXING);
	}

	if (state.show_face_indexing_control != show_progress || state.show_face_switch != show_switch)
	{
		state.show_face_indexing_control = show_progress;
		state.show_face_switch = show_switch;
		sidebar_compose_chrome();
	}
}

void df_sidebar_faces_changed(df_view_state* s)
{
	sidebar_faces_changed(s, false);
}

void df_sidebar_follow_globe_turns(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	if (state.globe.globe_turns_seen == s->globe_turns)
	{
		return;
	}
	state.globe.globe_turns_seen = s->globe_turns;
	if (!df_gps_is_valid(s->globe_facing) || df_gps_equal(s->globe_facing, state.globe.view))
	{
		return;
	}
	state.globe.view = s->globe_facing;
	state.globe.view_is_user_set = true;
	state.globe.tex_invalid = true;
	state.globe.hover_location = -1;
	ui_update(&state.view.view, ID_SIDE_GLOBE);
}

void df_sidebar_tick(df_view_state* s)
{
	if (s == NULL || s->item_index == NULL || state.vs != s || state.view.view.window == NULL)
	{
		return;
	}
	const bool is_indexing = df_index_state_is_indexing(s->item_index);
	const bool is_detecting = sys_atomic_load_u32(&s->item_index->detecting) != 0;

	if (state.show_indexing_control != is_indexing)
	{
		state.show_indexing_control = is_indexing;
		sidebar_compose_chrome();
	}
	if (state.is_detecting != is_detecting)
	{
		state.is_detecting = is_detecting;
		ui_update(&state.view.view, ID_SIDE_PIE);
	}
	if (state.show_indexing_control)
	{
		const int32_t perc = calc_indexing_perc(df_index_state_indexing_progress(s->item_index));
		if (state.last_indexing_perc != perc)
		{
			state.last_indexing_perc = perc;
			const dd_string hdr = df_tt(DF_T_INDEXING);
			if (perc == 0)
			{
				df_text_copy(dd_slice_of(state.view.indexing_buf, sizeof state.view.indexing_buf), hdr);
			}
			else
			{
				snprintf(state.view.indexing_buf, sizeof state.view.indexing_buf, "%.*s %d%%", (int)hdr.len,
				         (const char*)hdr.p, perc);
			}
			ui_update(&state.view.view, ID_SIDE_INDEXING);
		}
	}
	else
	{
		state.last_indexing_perc = -1;
	}
}

void df_sidebar_refresh(df_view_state* s, uint32_t invalid)
{
	if (s == NULL)
	{
		return;
	}
	state.vs = s;
	if ((invalid & DF_VIEW_INVALID_SIDEBAR_DRIVES) != 0)
	{
		df_sidebar_populate_drives(s);
	}
	else if ((invalid & DF_VIEW_INVALID_SIDEBAR) != 0)
	{
		df_sidebar_populate(s);
	}
	else
	{
		if ((invalid & DF_VIEW_INVALID_SIDEBAR_FILE_TYPES_AND_DATES) != 0)
		{
			df_sidebar_populate_file_types_and_dates(s);
		}
		if ((invalid & DF_VIEW_INVALID_SIDEBAR_COUNTS) != 0)
		{
			df_sidebar_counts_changed(s);
		}
	}
	if ((invalid & DF_VIEW_INVALID_FACES) != 0)
	{
		df_sidebar_faces_changed(s);
	}
	if ((invalid & DF_VIEW_INVALID_ADDRESS) != 0)
	{
		df_sidebar_update_current_search(s);
	}
}

int32_t df_sidebar_preferred_width(draw_text_cache* text, float scale)
{
	const float size = df_setting()->large_font ? 21.0f : 16.0f;
	const float dpi_scale = scale > 0.0f ? scale : 1.0f;
	const draw_font font = make_font(text, dpi_scale, size, 400);
	if (font == 0)
	{
		return 240;
	}
	ld_size sz = {0, 0};
	if (draw_text_measure(text, font, DRAW_TEXT_SINGLE_LINE, df_cs("Documents"), 200, 0, &sz) != DD_OK)
	{
		return 240;
	}
	return (int32_t)lroundf((float)sz.width * 2.5f / dpi_scale);
}

void df_sidebar_dpi_changed(void)
{
	state.pie.pie_invalid = true;
	state.history.chart_invalid = true;
	state.globe.tex_invalid = true;
	if (state.vs != NULL)
	{
		ui_update_view(&state.view.view);
	}
}

/* ---- Standalone Chart Surface & Rendering -------------------------------------------------------------------- */

double df_chart_log_height(uint64_t count, uint64_t max_count)
{
	if (count == 0 || max_count == 0)
	{
		return 0.0;
	}
	if (count >= max_count)
	{
		return 1.0;
	}
	const double num = log1p((double)count);
	const double den = log1p((double)max_count);
	return den > 0.0 ? df_clamp_f64(num / den, 0.0, 1.0) : 0.0;
}

void df_chart_surface_init(df_chart_surface* self)
{
	if (self != NULL)
	{
		memset(self, 0, sizeof *self);
	}
}

void df_chart_surface_free(df_chart_surface* self)
{
	if (self == NULL)
	{
		return;
	}
	free_image_and_ids(&self->pixels, &self->ids, &self->extent);
	df_image_release(self->samples);
	self->samples = NULL;
}

bool df_chart_surface_prepare(df_chart_surface* self, ld_size extent)
{
	if (self == NULL)
	{
		return false;
	}
	if (!ensure_image_and_ids(&self->pixels, &self->ids, &self->extent, extent))
	{
		return false;
	}
	const dd_image_slice pixels = self->pixels->pixels;
	memset(pixels.pixels, 0, (size_t)extent.height * (size_t)pixels.stride);
	memset(self->ids, 0, (size_t)extent.width * (size_t)extent.height * sizeof(uint16_t));
	return true;
}

ld_size df_chart_surface_extent(const df_chart_surface* self)
{
	if (self == NULL)
	{
		return (ld_size){0, 0};
	}
	return self->extent;
}

uint16_t df_chart_surface_id_at(const df_chart_surface* self, ld_point pt)
{
	if (self == NULL)
	{
		return DF_CHART_SURFACE_NO_ID;
	}
	return id_at_buf(self->ids, self->extent, pt.x, pt.y);
}

const df_image* df_chart_surface_pixels(const df_chart_surface* self)
{
	return self != NULL ? self->pixels : NULL;
}

static const df_pie_chart_wedge* pie_wedge_at(const df_pie_chart_scene* scene, double x, double z)
{
	const double ax = fabs(x);
	const double az = fabs(z);
	const double span = fmax(ax, az);
	double angle = 0.0;
	if (span > 0.0)
	{
		/* Approximate atan2 on one octant so a hover repaint stays cheap. */
		const double slope = fmin(ax, az) / span;
		const double s = slope * slope;
		angle = slope * (1.0 + s * (-0.327622764 + s * (0.15931422 - 0.0464964749 * s)));
		if (az > ax)
		{
			angle = DF_GLOBE_PI * 0.5 - angle;
		}
		if (x < 0.0)
		{
			angle = DF_GLOBE_PI - angle;
		}
		if (z < 0.0)
		{
			angle = -angle;
		}
	}
	const double segment = (angle + DF_GLOBE_PI) * (DF_PIE_CHART_SEGMENT_COUNT / (2.0 * DF_GLOBE_PI));
	return &scene->wedges[df_clamp_i32((int32_t)segment, 0, DF_PIE_CHART_SEGMENT_COUNT - 1)];
}

static uint32_t pie_shade(const df_pie_chart_wedge* wedge, double factor, uint16_t* id)
{
	*id = wedge->id;
	return bgra_darken(wedge->color | UINT32_C(0xFF000000), (float)(1.0 - factor));
}

static uint32_t pie_sample(const df_pie_chart_scene* scene, double x, double y, double radius, uint16_t* id)
{
	const double hole = radius * 0.56;
	const double rim = radius * DF_PIE_RIM;
	const double lift = radius * DF_PIE_LIFT;
	const double x2 = x * x;
	const double radius2 = radius * radius;
	const double hole2 = hole * hole;
	for (int pass = 0; pass < 2; ++pass)
	{
		const bool raised = pass == 0;
		const double z = (y + (raised ? lift : 0.0)) / DF_PIE_SQUASH;
		const double dist2 = x2 + z * z;
		if (dist2 >= hole2 && dist2 <= radius2)
		{
			const df_pie_chart_wedge* wedge = pie_wedge_at(scene, x, z);
			if (wedge->raised == raised)
			{
				const double light = (-0.55 * x - 0.65 * z * DF_PIE_SQUASH) / radius;
				return pie_shade(wedge, fmin(1.0, 0.9 + 0.14 * light), id);
			}
		}
	}
	if (x2 <= radius2)
	{
		const double z = sqrt(radius2 - x2);
		const df_pie_chart_wedge* wedge = pie_wedge_at(scene, x, z);
		const double edge = z * DF_PIE_SQUASH;
		if (y >= edge - (wedge->raised ? lift : 0.0) && y <= edge + rim)
		{
			const double light = (-0.55 * x - 0.65 * z) / radius;
			return pie_shade(wedge, fmax(0.26, fmin(0.95, 0.62 + 0.30 * light)), id);
		}
	}
	if (x2 <= hole2)
	{
		const double z = -sqrt(hole2 - x2);
		const df_pie_chart_wedge* wedge = pie_wedge_at(scene, x, z);
		const double edge = z * DF_PIE_SQUASH;
		if (y >= edge - (wedge->raised ? lift : 0.0) && y <= edge + rim)
		{
			return pie_shade(wedge, 0.34, id);
		}
	}
	const double z = y / DF_PIE_SQUASH;
	const double dist2 = x2 + z * z;
	if (dist2 >= hole2 && dist2 <= radius2)
	{
		const df_pie_chart_wedge* wedge = pie_wedge_at(scene, x, z);
		if (wedge->raised)
		{
			return pie_shade(wedge, 0.48, id);
		}
	}
	const double floor_z = (y - rim) / DF_PIE_SQUASH;
	if (x2 + floor_z * floor_z <= hole2)
	{
		*id = DF_PIE_CHART_HOLE_ID;
		return scene->hole_color | UINT32_C(0xFF000000);
	}
	*id = DF_CHART_SURFACE_NO_ID;
	return 0;
}

void df_render_pie_chart(df_chart_surface* chart, const df_pie_chart_scene* scene)
{
	if (chart == NULL || scene == NULL || chart->pixels == NULL || chart->ids == NULL || chart->extent.width <= 0 ||
	    chart->extent.height <= 0)
	{
		return;
	}

	const int32_t w = chart->extent.width;
	const int32_t h = chart->extent.height;
	uint8_t* base = chart->pixels->pixels.pixels;
	const ptrdiff_t stride = chart->pixels->pixels.stride;
	memset(base, 0, (size_t)h * (size_t)stride);
	memset(chart->ids, 0, (size_t)w * (size_t)h * sizeof(uint16_t));

	const double radius = pie_radius(chart->extent);
	if (radius < 2.0)
	{
		return;
	}
	const double cx = (double)w * 0.5;
	const double cy = pie_face_centre_y(chart->extent, radius);
	const int32_t left = (int32_t)floor(cx - radius);
	const int32_t right = (int32_t)ceil(cx + radius);
	const int32_t top = (int32_t)floor(cy - radius * (DF_PIE_SQUASH + DF_PIE_LIFT));
	const int32_t bottom = (int32_t)ceil(cy + radius * (DF_PIE_SQUASH + DF_PIE_RIM));

	for (int32_t y = top; y < bottom; ++y)
	{
		uint32_t* row = (uint32_t*)(base + (ptrdiff_t)y * stride);
		uint16_t* id_row = chart->ids + (size_t)y * (size_t)w;
		for (int32_t x = left; x < right; ++x)
		{
			const double px = (double)x + 0.25 - cx;
			const double py = (double)y + 0.25 - cy;
			uint16_t unused_id;
			const uint32_t a = pie_sample(scene, px, py, radius, &id_row[x]);
			const uint32_t b = pie_sample(scene, px + 0.5, py, radius, &unused_id);
			const uint32_t c = pie_sample(scene, px, py + 0.5, radius, &unused_id);
			const uint32_t d = pie_sample(scene, px + 0.5, py + 0.5, radius, &unused_id);
			const uint32_t mask = UINT32_C(0x00FF00FF);
			const uint32_t rb = (a & mask) + (b & mask) + (c & mask) + (d & mask);
			const uint32_t ga = ((a >> 8) & mask) + ((b >> 8) & mask) + ((c >> 8) & mask) + ((d >> 8) & mask);
			row[x] = ((rb >> 2) & mask) | (((ga >> 2) & mask) << 8);
		}
	}
}

static bool calendar_chart_begin(df_chart_surface* chart)
{
	if (chart->pixels == NULL || chart->ids == NULL || chart->extent.width > INT32_MAX / 2 ||
	    chart->extent.height > INT32_MAX / 2)
	{
		return false;
	}

	const ld_size size = {chart->extent.width * 2, chart->extent.height * 2};
	if (chart->samples == NULL || chart->samples->pixels.width != size.width ||
	    chart->samples->pixels.height != size.height)
	{
		df_image_release(chart->samples);
		chart->samples = df_image_create(DD_PIXEL_BGRA8, size.width, size.height);
		if (chart->samples == NULL)
		{
			return false;
		}
	}
	memset(chart->samples->pixels.pixels, 0, (size_t)size.height * (size_t)chart->samples->pixels.stride);
	memset(chart->ids, 0, (size_t)chart->extent.width * (size_t)chart->extent.height * sizeof(uint16_t));
	return true;
}

static void calendar_fill_face(df_chart_surface* chart, const ld_point pts[4], uint32_t color, uint16_t id,
                               int32_t lift)
{
	const df_image* samples = chart->samples;
	int32_t first_y = pts[0].y;
	int32_t last_y = pts[0].y;
	for (int32_t i = 1; i < 4; ++i)
	{
		first_y = df_min_i32(first_y, pts[i].y);
		last_y = df_max_i32(last_y, pts[i].y);
	}
	const int32_t end_y = df_min_i32(last_y, samples->pixels.height + lift);
	for (int32_t y = df_max_i32(0, first_y); y < end_y; ++y)
	{
		const double mid = (double)y + 0.5;
		double lo = (double)samples->pixels.width;
		double hi = -1.0;
		for (int32_t i = 0; i < 4; ++i)
		{
			const ld_point a = pts[i];
			const ld_point b = pts[(i + 1) % 4];
			if (y >= df_min_i32(a.y, b.y) && y < df_max_i32(a.y, b.y))
			{
				const double x = (double)a.x + (mid - (double)a.y) * (double)(b.x - a.x) / (double)(b.y - a.y);
				lo = x < lo ? x : lo;
				hi = x > hi ? x : hi;
			}
		}
		const int32_t first_x = df_max_i32(0, (int32_t)ceil(lo - 0.5));
		const int32_t last_x = df_min_i32(samples->pixels.width - 1, (int32_t)floor(hi - 0.5));
		// Lift only the paint. The resting faces own the hits even where the highlight overlaps another month.
		if (y >= lift)
		{
			uint32_t* line = (uint32_t*)(samples->pixels.pixels + (ptrdiff_t)(y - lift) * samples->pixels.stride);
			for (int32_t x = first_x; x <= last_x; ++x)
			{
				line[x] = color;
			}
		}
		// The upper-left subpixel owns the hit, not the blended fringe of a face.
		if (y < samples->pixels.height && (y % 2) == 0 && id != DF_CHART_SURFACE_NO_ID)
		{
			uint16_t* hits = chart->ids + (size_t)(y / 2) * (size_t)chart->extent.width;
			for (int32_t x = first_x + first_x % 2; x <= last_x; x += 2)
			{
				hits[x / 2] = id;
			}
		}
	}
}

static void calendar_chart_draw_cell(df_chart_surface* chart, const df_calendar_chart_cell* cell,
                                     const df_calendar_chart_style* style)
{
	const int32_t dx = (style->depth_x == 0 ? 1 : style->depth_x) * 2;
	const int32_t dy = df_max_i32(1, style->depth_y) * 2;
	const int32_t left = cell->cell.left * 2 + df_max_i32(0, -dx);
	const int32_t right = (cell->cell.right - df_max_i32(1, style->gap)) * 2 - df_max_i32(0, dx);
	if (right - left < 2)
	{
		return;
	}
	const int32_t lift = cell->raised ? df_max_i32(0, style->lift) * 2 : 0;
	const int32_t bottom = (cell->cell.bottom - 1) * 2;
	const int32_t top = bottom - df_max_i32(0, cell->height) * 2;
	const uint32_t base = cell->color | UINT32_C(0xFF000000);
	const ld_point cap[] = {{left, top}, {left + dx, top - dy}, {right + dx, top - dy}, {right, top}};
	calendar_fill_face(chart, cap, bgra_lighten(base, 0.34f), cell->id, lift);
	if (top < bottom)
	{
		const int32_t edge = dx > 0 ? right : left;
		const ld_point side[] = {{edge, top}, {edge + dx, top - dy}, {edge + dx, bottom - dy}, {edge, bottom}};
		const ld_point front[] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
		calendar_fill_face(chart, side, dx > 0 ? bgra_darken(base, 0.52f) : bgra_lighten(base, 0.18f), cell->id, lift);
		calendar_fill_face(chart, front, bgra_darken(base, 0.10f), cell->id, lift);
	}
}

static void calendar_chart_finish(df_chart_surface* chart)
{
	const df_image* src = chart->samples;
	const df_image* dst = chart->pixels;
	for (int32_t y = 0; y < chart->extent.height; ++y)
	{
		const uint32_t* upper = (const uint32_t*)(src->pixels.pixels + (ptrdiff_t)(2 * y) * src->pixels.stride);
		const uint32_t* lower = (const uint32_t*)((const uint8_t*)upper + src->pixels.stride);
		uint32_t* out = (uint32_t*)(dst->pixels.pixels + (ptrdiff_t)y * dst->pixels.stride);
		for (int32_t x = 0; x < chart->extent.width; ++x)
		{
			const int32_t sx = x * 2;
			const uint32_t mask = UINT32_C(0x00FF00FF);
			const uint32_t a = upper[sx], b = upper[sx + 1], c = lower[sx], d = lower[sx + 1];
			const uint32_t rb = (a & mask) + (b & mask) + (c & mask) + (d & mask);
			const uint32_t ga = ((a >> 8) & mask) + ((b >> 8) & mask) + ((c >> 8) & mask) + ((d >> 8) & mask);
			out[x] = ((rb >> 2) & mask) | (((ga >> 2) & mask) << 8);
		}
	}
}

bool df_render_calendar_chart(df_chart_surface* chart, const df_calendar_chart_cell* cells, size_t count,
                              const df_calendar_chart_style* style)
{
	if (chart == NULL || cells == NULL || style == NULL || !calendar_chart_begin(chart))
	{
		return false;
	}
	for (size_t i = 0; i < count; ++i)
	{
		calendar_chart_draw_cell(chart, &cells[i], style);
	}
	calendar_chart_finish(chart);
	return true;
}

/* ---- Test Hooks ---------------------------------------------------------------------------------------------- */

static void sidebar_send_pointer(uint32_t id, ui_input_kind kind, ui_pointer_button btn, ld_pointf at, ld_pointf delta)
{
	const ui_canvas_state* canvas = ui_state(&state.view.view, id);
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_POINTER;
	e.id = id;
	e.in.input.kind = kind;
	e.in.input.button = btn;
	e.in.input.at = (ld_pointf){at.x - canvas->control.bounds.x, at.y - canvas->control.bounds.y};
	e.in.input.delta = delta;
	(void)df_sidebar_fn(NULL, &state.view.view, &e, NULL);
}

static void sidebar_setup_history_geometry(int32_t scale, int32_t w)
{
	history_measure((float)scale);
	state.history.label_height = 14 * scale;
	state.history.top_pad = state.history.label_height + df_max_i32(0, state.history.row_height - 1);
	state.view.view.scale = (float)scale;
	const int32_t h = state.history.top_pad + 12 * state.history.row_height + 1;
	state.view.history.control.bounds = (ld_rectf){10.0f, 20.0f, (float)w / (float)scale, (float)h / (float)scale};
}

bool df_sidebar_test_globe_button_hover_and_press(struct dd_test* t)
{
	(void)t;
	state.view.globe.control.bounds = (ld_rectf){0.0f, 0.0f, (float)DF_SIDEBAR_VIS_SIZE, (float)DF_SIDEBAR_VIS_SIZE};
	const ld_rectf b = state.view.globe.control.bounds;
	const ld_rectf exp = globe_expand_bounds(b);
	const ld_pointf on_globe = {b.x + b.width * 0.5f, b.y + b.height * 0.5f};
	const ld_pointf on_button = {exp.x + exp.width * 0.5f, exp.y + exp.height * 0.5f};

	if (state.globe.expand_hovered || state.globe.expand_pressed)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, on_globe, (ld_pointf){0, 0});
	if (state.globe.expand_hovered)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, on_button, (ld_pointf){0, 0});
	if (!state.globe.expand_hovered)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_DOWN, UI_POINTER_LEFT, on_button, (ld_pointf){0, 0});
	if (!state.globe.expand_pressed)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, on_globe, (ld_pointf){0, 0});
	if (state.globe.expand_hovered)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_UP, UI_POINTER_LEFT, on_globe, (ld_pointf){0, 0});
	if (state.globe.expand_pressed)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, on_button, (ld_pointf){0, 0});
	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_LEAVE, UI_POINTER_LEFT, (ld_pointf){-1.0f, -1.0f},
	                     (ld_pointf){0, 0});
	if (state.globe.expand_hovered)
	{
		return false;
	}

	const df_gps initial = df_gps_make(20.0, 30.0);
	state.globe.view = initial;
	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_DOWN, UI_POINTER_LEFT, on_globe, (ld_pointf){0, 0});
	const ld_pointf turned = {on_globe.x + 30.0f, on_globe.y};
	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, turned, (ld_pointf){0, 0});
	if (!state.globe.turned || df_gps_equal(state.vs->globe_facing, initial))
	{
		return false;
	}
	const uint32_t turns = state.vs->globe_turns;
	ui_event esc = {.type = UI_EV_KEY, .id = ID_SIDE_GLOBE, .in.input = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE}};
	(void)df_sidebar_fn(NULL, &state.view.view, &esc, NULL);
	sidebar_send_pointer(ID_SIDE_GLOBE, UI_IN_POINTER_UP, UI_POINTER_LEFT, turned, (ld_pointf){0, 0});
	return !state.globe.tracking && state.vs->globe_turns == turns + 1 && df_gps_equal(state.globe.view, initial) &&
	       df_gps_equal(state.vs->globe_facing, initial);
}

bool df_sidebar_test_faces_switch_layout(struct df_view_state* s)
{
	if (state.vs != s || !state.show_face_switch)
	{
		return false;
	}
	bool has_switch = false;
	bool has_btn = false;
	const size_t n = sizeof sidebar_def / sizeof sidebar_def[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (sidebar_def[i].id == ID_SIDE_FACE_SWITCH)
		{
			has_switch = true;
		}
		if (sidebar_def[i].id == ID_SIDE_FACE_BTN && sidebar_def[i].command == DF_CMD_FACES)
		{
			has_btn = true;
		}
	}
	return has_switch && has_btn;
}

bool df_sidebar_test_faces_row_layout(struct df_view_state* s)
{
	if (state.vs != s || state.show_face_switch)
	{
		return false;
	}
	state.view.face_row.control.bounds = (ld_rectf){0.0f, 0.0f, 300.0f, DF_SIDEBAR_FACE_H};
	ld_rectf parts[DF_FACE_ROW_CAP + 1];
	const size_t n = face_row_parts(state.view.face_row.control.bounds, 4.0f, parts, DF_FACE_ROW_CAP + 1);
	if (state.face_row.sources.count == 0)
	{
		return n == 1 && parts[0].width > 0.0f && parts[0].height > 0.0f;
	}
	return n > 1 && parts[n - 1].width > 0.0f && parts[n - 1].height > 0.0f;
}

bool df_sidebar_test_calendar_hover(int32_t scale)
{
	// Keep the default eight-year range wider than the viewport so a full year can scroll.
	sidebar_setup_history_geometry(scale, 96 * scale);
	state.history.window_is_user_set = false;
	history_populate(NULL);
	const ld_size extent = history_pixel_extent();
	const int32_t year = state.history.current_year - 2;
	const ld_rect cell = history_month_bounds((ld_rect){0, 0, extent.width, extent.height}, year, 5);
	state.view.history.pointer = (ld_pointf){(float)(cell.left + cell.right) / (2.0f * (float)scale),
	                                         (float)(cell.bottom - 2) / (float)scale};
	state.view.history.inside = 1;
	const int32_t index = 2 * DF_HIST_COLS + 5;
	if (!history_rebuild(extent, (float)scale) || state.history.hover_month != index ||
	    history_month_at(state.view.history.pointer, (float)scale) != index)
	{
		return false;
	}
	history_populate(NULL);
	if (!history_rebuild(extent, (float)scale) || state.history.hover_month != index)
	{
		return false;
	}
	return history_pan_to(state.history.pan_years - 1.0) && history_rebuild(extent, (float)scale) &&
	       state.history.hover_month == index + DF_HIST_COLS && !state.history.retest_hover;
}

bool df_sidebar_test_calendar_pan(struct dd_test* t, struct df_view_state* s, int32_t scale)
{
	(void)t;
	(void)s;
	const int32_t w = 320 * scale;
	sidebar_setup_history_geometry(scale, w);
	state.history.offered.first_year = state.history.current_year - 40;
	state.history.offered.last_year = state.history.current_year;
	state.history.start_is_typed = false;
	state.history.window_is_user_set = false;
	state.history.shown_year = 0;
	state.history.shown_month = 0;
	history_fit_range(w);

	if (state.history.year_width != 16 * scale || state.history.row_height != 8 * scale)
	{
		return false;
	}
	const int32_t h = history_pixel_extent().height;
	if (h > 128 * scale)
	{
		return false;
	}

	const ld_rect local = {0, 0, w, h};
	for (int32_t year = state.history.range.first_year; year <= state.history.range.last_year; ++year)
	{
		const ld_rect lb = history_year_label_bounds(local, year);
		const bool empty = lb.right <= lb.left || lb.bottom <= lb.top;
		if ((year % 5 == 0) == empty)
		{
			return false;
		}
	}

	const ld_rect latest = history_month_bounds(local, state.history.range.last_year, 11);
	const ld_rect january = history_month_bounds(local, state.history.range.last_year, 0);
	const ld_rect preceding = history_month_bounds(local, state.history.range.last_year - 1, 11);
	if (january.top <= latest.bottom || january.left >= latest.left ||
	    latest.left - preceding.left != state.history.year_width)
	{
		return false;
	}
	const int32_t right_diff = latest.right - (w - state.history.skew_pad);
	if (right_diff < -1 || right_diff > 1)
	{
		return false;
	}

	const double newest_pan = state.history.pan_years;
	const ld_rectf bounds = state.view.history.control.bounds;
	const ld_pointf center = {bounds.x + bounds.width * 0.5f, bounds.y + bounds.height * 0.5f};
	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_WHEEL, UI_POINTER_LEFT, center,
	                     (ld_pointf){0.0f, 120.0f / (float)scale});
	if (fabs(state.history.pan_years - (newest_pan - 1.0)) > 0.001)
	{
		return false;
	}

	(void)history_pan_to(-100.0);
	if (state.history.pan_years != 0.0)
	{
		return false;
	}
	(void)history_pan_to(1000.0);
	if (fabs(state.history.pan_years - newest_pan) > 0.001)
	{
		return false;
	}

	state.history.window_is_user_set = false;
	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_DOWN, UI_POINTER_LEFT, center, (ld_pointf){0, 0});
	(void)history_pan_to(0.0);
	ui_event esc;
	memset(&esc, 0, sizeof esc);
	esc.type = UI_EV_KEY;
	esc.id = ID_SIDE_HISTORY;
	esc.in.input.kind = UI_IN_KEY_DOWN;
	esc.in.input.key = UI_KEY_ESCAPE;
	(void)df_sidebar_fn(NULL, &state.view.view, &esc, NULL);
	if (fabs(state.history.pan_years - newest_pan) > 0.001 || state.history.window_is_user_set)
	{
		return false;
	}

	(void)history_pan_to(3.0);
	const double left_year = (double)state.history.range.first_year + state.history.pan_years;
	state.view.history.control.bounds.width += 16.0f;
	history_fit_range(history_pixel_extent().width);
	if (fabs((double)state.history.range.first_year + state.history.pan_years - left_year) > 0.001)
	{
		return false;
	}
	state.view.history.control.bounds.width -= 16.0f;
	history_fit_range(w);

	df_search search;
	df_search_init(&search);
	(void)df_search_add_day(&search, 0, 6, state.history.range.first_year, DF_DATE_PARTS_ORIGINAL);
	if (!history_set_current_search(&search))
	{
		return false;
	}
	(void)history_pan_to(5.0);
	(void)history_set_current_search(&search);
	if (fabs(state.history.pan_years - 5.0) > 0.001)
	{
		return false;
	}

	(void)history_pan_to(newest_pan);
	const int32_t target_year = state.history.current_year - 2;
	const int32_t index = (state.history.current_year - target_year) * DF_HIST_COLS + 5;
	state.history.counts[index].created = 17;
	if (!history_rasterize((ld_size){w, h}))
	{
		return false;
	}
	state.history.chart_invalid = false;

	ld_point hit = {-1, -1};
	for (int32_t y = 0; y < h && hit.x < 0; ++y)
	{
		for (int32_t x = 0; x < w; ++x)
		{
			if (df_chart_surface_id_at(&state.history.chart, (ld_point){x, y}) ==
			    (uint16_t)(DF_HIST_MONTH_BASE + index))
			{
				hit = (ld_point){x, y};
				break;
			}
		}
	}
	if (hit.x < 0)
	{
		return false;
	}

	const ld_pointf loc = {state.view.history.control.bounds.x + (float)hit.x / (float)scale,
	                       state.view.history.control.bounds.y + (float)hit.y / (float)scale};
	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, loc, (ld_pointf){0, 0});
	if (state.history.hover_month != index)
	{
		return false;
	}

	ld_point next = {-1, -1};
	for (int32_t y = 0; y < h && next.x < 0; ++y)
	{
		for (int32_t x = 0; x < w; ++x)
		{
			if (df_chart_surface_id_at(&state.history.chart, (ld_point){x, y}) ==
			    (uint16_t)(DF_HIST_MONTH_BASE + index + 1))
			{
				next = (ld_point){x, y};
				break;
			}
		}
	}
	if (next.x < 0)
	{
		return false;
	}
	const ld_pointf next_loc = {state.view.history.control.bounds.x + (float)next.x / (float)scale,
	                            state.view.history.control.bounds.y + (float)next.y / (float)scale};
	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, next_loc, (ld_pointf){0, 0});
	if (state.history.hover_month != index + 1)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_DOWN, UI_POINTER_LEFT, loc, (ld_pointf){0, 0});
	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_UP, UI_POINTER_LEFT, loc, (ld_pointf){0, 0});
	const df_date_parts clicked = df_search_find_date_parts(&s->search);
	if (clicked.year != target_year || clicked.month != 6)
	{
		return false;
	}

	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_LEAVE, UI_POINTER_LEFT, (ld_pointf){-1.0f, -1.0f},
	                     (ld_pointf){0, 0});
	if (state.history.hover_month != -1 || !history_pan_to(newest_pan - 1.0))
	{
		return false;
	}
	sidebar_send_pointer(ID_SIDE_HISTORY, UI_IN_POINTER_MOVE, UI_POINTER_LEFT, loc, (ld_pointf){0, 0});
	return state.history.hover_month == -1;
}

df_calendar_fill_result df_sidebar_test_calendar_fill_years_detail(struct df_view_state* s)
{
	(void)s;
	df_calendar_fill_result res = {0};
	const int32_t w = 600;
	sidebar_setup_history_geometry(1, w);
	state.view.history.control.bounds.x = 0.0f;
	state.view.history.control.bounds.y = 0.0f;
	res.measured_width = (int32_t)state.view.history.control.bounds.width;

	const int32_t this_year = state.history.current_year;
	const int32_t earlier = this_year - 20;
	const int32_t earlier_june = (this_year - earlier) * DF_HIST_COLS + 5;
	state.history.counts[earlier_june].created = 9;

	const ld_rect local = {0, 0, w, (int32_t)state.view.history.control.bounds.height};
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const bool typed = pass == 1;
		state.history.offered.first_year = this_year - DF_HISTORY_WINDOW_YEARS + 1;
		state.history.offered.last_year = this_year;
		state.history.start_is_typed = typed;
		state.history.window_is_user_set = false;
		history_fit_range(w);

		res.earlier_fills[pass] = state.history.range.first_year <= earlier;
		const ld_rect newest = history_month_bounds(local, this_year, 11);
		res.ends_at_this_year[pass] = abs(newest.right - (w - state.history.skew_pad)) <= 1;
		const ld_rect oldest = history_month_bounds(local, state.history.range.first_year, 0);
		res.no_empty_width[pass] = oldest.left <= state.history.skew_pad;
		res.offered_matches[pass] = history_offers(earlier) == !typed;
	}
	return res;
}

bool df_sidebar_test_calendar_fill_years(struct dd_test* t, struct df_view_state* s)
{
	(void)t;
	const df_calendar_fill_result res = df_sidebar_test_calendar_fill_years_detail(s);
	return res.measured_width == 600 && res.earlier_fills[0] && res.earlier_fills[1] && res.ends_at_this_year[0] &&
	       res.ends_at_this_year[1] && res.no_empty_width[0] && res.no_empty_width[1] && res.offered_matches[0] &&
	       res.offered_matches[1];
}

bool df_sidebar_test_calendar_keyboard_month(struct dd_test* t, struct df_view_state* s)
{
	(void)t;
	const int32_t w = 600;
	sidebar_setup_history_geometry(1, w);
	state.view.history.control.bounds.x = 0.0f;
	state.view.history.control.bounds.y = 0.0f;
	state.history.offered.first_year = state.history.current_year - 2;
	state.history.offered.last_year = state.history.current_year;
	state.history.start_is_typed = false;
	state.history.window_is_user_set = false;
	history_fit_range(w);

	df_hist_month_item months[DF_HIST_COLS * DF_MAX_HISTORY_YEARS];
	const size_t mn = history_keyboard_months(months, DF_HIST_COLS * DF_MAX_HISTORY_YEARS);
	if (mn == 0)
	{
		return false;
	}

	const ld_rect local = {0, 0, w, (int32_t)state.view.history.control.bounds.height};
	for (size_t i = 0; i < mn; ++i)
	{
		if (history_is_future(months[i].year, months[i].month))
		{
			return false;
		}
		if (i > 0)
		{
			const bool earlier = months[i - 1].year < months[i].year ||
			                     (months[i - 1].year == months[i].year && months[i - 1].month < months[i].month);
			if (!earlier)
			{
				return false;
			}
		}
		const ld_rect r = history_month_bounds(local, months[i].year, months[i].month);
		const int32_t cx = (r.left + r.right) / 2;
		const int32_t cy = (r.top + r.bottom) / 2;
		if (cx < local.left || cx >= local.right || cy < local.top || cy >= local.bottom)
		{
			return false;
		}
	}

	state.history.kbd_index = (int32_t)mn - 1;
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_KEY;
	e.id = ID_SIDE_HISTORY;
	e.in.input.kind = UI_IN_KEY_DOWN;
	e.in.input.key = UI_KEY_ENTER;
	(void)df_sidebar_fn(NULL, &state.view.view, &e, NULL);

	const df_date_parts opened = df_search_find_date_parts(&s->search);
	const df_hist_month_item last = months[mn - 1];
	return opened.year == last.year && opened.month == last.month + 1;
}

dd_string df_sidebar_globe_hint_for_test(ld_rectf bounds, ld_pointf pt, dd_slice_u8 out)
{
	const ld_rectf exp = globe_expand_bounds(bounds);
	if (pt.x >= exp.x && pt.x < exp.x + exp.width && pt.y >= exp.y && pt.y < exp.y + exp.height)
	{
		return sidebar_command_hint(DF_CMD_EXPLORE, out);
	}
	return df_string_empty();
}

ld_pointf df_sidebar_globe_expand_center_for_test(ld_rectf bounds)
{
	const ld_rectf exp = globe_expand_bounds(bounds);
	return (ld_pointf){exp.x + exp.width * 0.5f, exp.y + exp.height * 0.5f};
}

dd_string df_sidebar_face_row_hint_for_test(ld_rectf bounds, ld_pointf pt, dd_slice_u8 out)
{
	const int32_t part = face_row_part_at(pt, bounds, 4.0f);
	if (part < 0)
	{
		return df_string_empty();
	}
	const int32_t shown = face_row_shown_count(bounds, 4.0f);
	if (part == shown)
	{
		return sidebar_command_hint(DF_CMD_FACES, out);
	}
	return df_string_empty();
}

size_t df_sidebar_row_count_for_test(void)
{
	return state.rows.count;
}

dd_string df_sidebar_preview_for_test(dd_string path)
{
	(void)request_sidebar_preview(path);
	return state.preview != NULL ? state.preview_key.path : df_string_empty();
}

dd_string df_sidebar_row_key_for_test(size_t i)
{
	if (i >= state.rows.count)
	{
		return df_string_empty();
	}
	const df_sidebar_row* r = (const df_sidebar_row*)df_array_at(&state.rows, i);
	return r->row_key;
}

bool df_sidebar_row_search_for_test(size_t i, struct df_search* out)
{
	if (i >= state.rows.count)
	{
		return false;
	}
	const df_sidebar_row* r = (const df_sidebar_row*)df_array_at(&state.rows, i);
	df_packed_search_read(r->search, out);
	return true;
}

bool df_sidebar_row_scoped_count_for_test(size_t i, uint64_t* scoped)
{
	*scoped = 0;
	if (i >= state.rows.count)
	{
		return false;
	}
	const df_sidebar_row* r = (const df_sidebar_row*)df_array_at(&state.rows, i);
	*scoped = r->scoped_count;
	return r->has_scoped_count;
}

size_t df_sidebar_section_count_for_test(void)
{
	return state.sections.count;
}

dd_string df_sidebar_section_title_for_test(size_t i)
{
	if (i >= state.sections.count)
	{
		return df_string_empty();
	}
	const ui_section* s = (const ui_section*)df_array_at(&state.sections, i);
	return s->title;
}

uint32_t df_sidebar_section_first_for_test(size_t i)
{
	if (i >= state.sections.count)
	{
		return 0;
	}
	const ui_section* s = (const ui_section*)df_array_at(&state.sections, i);
	return s->first;
}

uint32_t df_sidebar_section_len_for_test(size_t i)
{
	if (i >= state.sections.count)
	{
		return 0;
	}
	const ui_section* s = (const ui_section*)df_array_at(&state.sections, i);
	return s->count;
}

size_t df_sidebar_rating_row_count_for_test(struct df_index_state* idx)
{
	size_t count = 0;
	for (int32_t rating = 5; rating >= 1; --rating)
	{
		(void)df_index_state_rating_summary(idx, rating);
		++count;
	}
	++count; /* rating:-1 (Rejected) */
	return count;
}
