// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The bubble the application's mark shows while the pointer rests on it: a table of how the application is
// running, short at first and complete once the pointer has stayed.

#include "app_info_bubble.h"
#include "app.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "df_base.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/window.h"

#include <stddef.h>
#include <string.h>
enum
{
	INFO_ROWS = 1,
	INFO_KEY,
	INFO_VALUE,
	INFO_LOGO,
	INFO_TITLE,
	INFO_LOGO_SIZE = 40,
	INFO_ROW_CAP = 24,
	INFO_KEY_CAP = 48,
	INFO_VALUE_CAP = 160,
	INFO_KEY_WIDTH = 120,
	INFO_VALUE_WIDTH = 340,
	INFO_OPEN_MS = 500,
	INFO_FULL_MS = 5000,
	INFO_REFRESH_MS = 1000
};

typedef struct info_row
{
	ui_label_state key;
	ui_label_state value;
	char key_text[INFO_KEY_CAP];
	char value_text[INFO_VALUE_CAP];
} info_row;

typedef struct info_view
{
	ui_view view;
	ui_canvas_state logo;
	ui_label_state title;
	ui_repeat_state rows;
	info_row items[INFO_ROW_CAP];
} info_view;

// clang-format off
static const ui_def info_def[] = {
	{.kind = UI_COLUMN, .children = 2, .gap = 10, .pad_x = 12, .pad_y = 10},
	{.kind = UI_ROW, .children = 2, .gap = 12, .align = UI_ALIGN_CENTRE},
	{.kind = UI_CANVAS, .id = INFO_LOGO, .width = INFO_LOGO_SIZE, .height = INFO_LOGO_SIZE,
	 .state = offsetof(info_view, logo)},
	{.kind = UI_LABEL, .id = INFO_TITLE, .text = DD_STR("Diffractor"), .style = UI_TEXT_HEADING,
	 .state = offsetof(info_view, title)},
	{.kind = UI_REPEAT, .children = 1, .id = INFO_ROWS, .gap = 4, .style = UI_REPEAT_COLUMN,
	 .state = offsetof(info_view, rows), .extra = offsetof(info_view, items),
	 .extra_capacity = sizeof(((info_view*)0)->items), .stride = sizeof(info_row)},
	{.kind = UI_ROW, .children = 2, .gap = 12},
	{.kind = UI_LABEL, .id = INFO_KEY, .width = INFO_KEY_WIDTH, .style = UI_TEXT_MUTED,
	 .state = offsetof(info_view, items) + offsetof(info_row, key),
	 .buffer = offsetof(info_view, items) + offsetof(info_row, key_text), .capacity = INFO_KEY_CAP},
	{.kind = UI_LABEL, .id = INFO_VALUE, .max_width = INFO_VALUE_WIDTH, .style = UI_TEXT_BODY,
	 .state = offsetof(info_view, items) + offsetof(info_row, value),
	 .buffer = offsetof(info_view, items) + offsetof(info_row, value_text), .capacity = INFO_VALUE_CAP}
};
// clang-format on

#define INFO_VIEW(v, n)                                                                                                \
	{                                                                                                                  \
		.view =                                                                                                        \
		{.def = info_def,                                                                                              \
		 .count = (uint32_t)(sizeof info_def / sizeof info_def[0]),                                                    \
		 .size = (uint32_t)sizeof(v),                                                                                  \
		 .name = DD_STR(n) }                                                                                           \
	}

/* A bubble keeps the size it opened with, so the complete table is a view of its own, opened over the short one. */
static info_view brief_view = INFO_VIEW(brief_view, "app_info_brief");
static info_view full_view = INFO_VIEW(full_view, "app_info");

typedef struct info_bubble_state
{
	ui_view* anchor;
	uint32_t anchor_id;
	bool hovering;
	df_info_stage stage;
	uint64_t since_ms;   /* when the pointer came; 0: not yet seen by a tick */
	uint64_t refresh_ms; /* when the values were last read */
} info_bubble_state;

static info_bubble_state state;
static df_app_logo logo; /* shared by both tables; its texture goes when the bubble closes */
static bool logo_ready;

static void fill(info_view* v, bool brief_only)
{
	df_array pairs;
	df_array_init(&pairs, sizeof(df_app_info_pair));
	uint32_t count = 0;
	struct df_index_state* index = df_app_index();
	if (index != NULL && df_frame_calc_app_info(index, true, &pairs) == DD_OK)
	{
		for (size_t i = 0; i < pairs.count && count < (uint32_t)INFO_ROW_CAP; ++i)
		{
			const df_app_info_pair* pair = (const df_app_info_pair*)df_array_at(&pairs, i);
			if (brief_only && !pair->brief)
			{
				continue;
			}
			info_row* row = &v->items[count++];
			dd_string key = pair->key;
			if (key.len > 0 && key.p[key.len - 1] == ':')
			{
				key.len -= 1;
			}
			df_text_copy(dd_slice_of((uint8_t*)row->key_text, sizeof row->key_text), key);
			df_text_copy(dd_slice_of((uint8_t*)row->value_text, sizeof row->value_text), dd_string_cstr(pair->value));
		}
	}
	df_array_free(&pairs);
	v->rows.count = count;
}

static bool wanted(void)
{
	return df_setting()->show_help_tooltips;
}
static uint32_t info_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;
	(void)reply;
	if (e->type == UI_EV_PAINT && e->id == INFO_LOGO)
	{
		df_app_logo_paint(&logo, &e->in.paint, (ld_rectf){0}, (draw_color){0}, 1.0f);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

df_info_stage df_info_stage_at(uint64_t hovered_ms)
{
	if (hovered_ms < INFO_OPEN_MS)
	{
		return DF_INFO_NONE;
	}
	return hovered_ms < INFO_FULL_MS ? DF_INFO_BRIEF : DF_INFO_FULL;
}

static void close_view(info_view* v)
{
	if (ui_view_shown(&v->view))
	{
		ui_view_close(&v->view);
	}
}

void df_info_bubble_close(void)
{
	state.hovering = false;
	state.stage = DF_INFO_NONE;
	close_view(&brief_view);
	close_view(&full_view);
	if (logo_ready)
	{
		df_app_logo_free_graphics_resources(&logo);
	}
}

void df_info_bubble_hover(ui_view* anchor, uint32_t id, bool inside)
{
	if (!inside)
	{
		df_info_bubble_close();
		return;
	}
	if (state.hovering)
	{
		return;
	}
	state.anchor = anchor;
	state.anchor_id = id;
	state.hovering = true;
	state.since_ms = 0;
}

static void show(info_view* v, bool brief_only)
{
	fill(v, brief_only);
	if (!logo_ready)
	{
		df_app_logo_init(&logo, false, false, 1.0);
		logo_ready = true;
	}
	(void)ui_bubble_show(state.anchor, state.anchor_id, &v->view, info_fn, NULL);
}

void df_info_bubble_tick(uint64_t now_ms)
{
	if (!state.hovering || state.anchor == NULL || !wanted())
	{
		return;
	}
	if (state.since_ms == 0)
	{
		state.since_ms = now_ms;
	}
	const df_info_stage stage = df_info_stage_at(now_ms - state.since_ms);
	if (stage != state.stage)
	{
		/* A press elsewhere, or Escape, closed the short table: the complete one does not bring it back. */
		const bool dismissed = state.stage == DF_INFO_BRIEF && !ui_view_shown(&brief_view.view);
		state.stage = stage;
		state.refresh_ms = now_ms;
		if (dismissed)
		{
			return;
		}
		show(stage == DF_INFO_FULL ? &full_view : &brief_view, stage != DF_INFO_FULL);
		if (stage == DF_INFO_FULL)
		{
			close_view(&brief_view);
		}
		return;
	}
	info_view* v = stage == DF_INFO_FULL ? &full_view : &brief_view;
	if (stage != DF_INFO_NONE && now_ms - state.refresh_ms >= INFO_REFRESH_MS && ui_view_shown(&v->view))
	{
		state.refresh_ms = now_ms;
		const uint32_t opened_with = v->rows.count;
		fill(v, stage == DF_INFO_BRIEF);
		v->rows.count = v->rows.count < opened_with ? v->rows.count : opened_with;
		ui_update(&v->view, INFO_ROWS);
	}
}

ui_view* df_info_bubble_view_for_test(df_info_stage stage)
{
	info_view* v = stage == DF_INFO_FULL ? &full_view : &brief_view;
	fill(v, stage != DF_INFO_FULL);
	return &v->view;
}
