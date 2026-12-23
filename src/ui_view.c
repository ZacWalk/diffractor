// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared view bars, shared media context menus, link menu actions, and canvas keyboard-part
// navigation helpers.

#include "ui_view.h"

#include "app_command_ids.h"
#include "app_icons.h"
#include "app_text.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/launch.h"

#include <float.h>
#include <math.h>
#include <string.h>

df_view_bars df_task_view_bars(df_bar_entry_view bottom)
{
	df_view_bars result;
	memset(&result, 0, sizeof result);

	result.top[0] = df_bar_cmd(DF_CMD_VIEW_MAXIMIZE);
	result.top[1] = df_bar_cmd(DF_CMD_VIEW_RESTORE);
	result.top[2] = df_bar_cmd(DF_CMD_VIEW_CLOSE);
	result.top_count = 3;

	const size_t n = bottom.len < DF_VIEW_BAR_CAP ? bottom.len : DF_VIEW_BAR_CAP;
	for (size_t i = 0; i < n; ++i)
	{
		result.bottom[i] = bottom.p[i];
	}
	result.bottom_count = (uint32_t)n;
	return result;
}

const df_view_menu* df_media_view_menu(void)
{
	static const df_view_menu menu = {
		.row = {DF_CMD_EDIT_CUT, DF_CMD_EDIT_COPY, DF_CMD_TOOL_RENAME, DF_CMD_TOOL_DELETE},
		.row_count = 4,
		.list =
			{
				DF_CMD_PLAY,
				DF_CMD_SLIDESHOW,
				DF_CMD_VIEW_FULLSCREEN,
				DF_CMD_VIEW_OTHER_SCREEN,
				DF_CMD_NONE,
				DF_CMD_BROWSE_PREVIOUS_ITEM,
				DF_CMD_BROWSE_NEXT_ITEM,
				DF_CMD_BROWSE_PREVIOUS_GROUP,
				DF_CMD_BROWSE_NEXT_GROUP,
				DF_CMD_EXPLORE_ITEM,
				DF_CMD_FACE_NAME_PICTURE,
				DF_CMD_NONE,
				DF_CMD_MENU_ZOOM,
				DF_CMD_MENU_OPEN,
				DF_CMD_MENU_TOOLS,
				DF_CMD_MENU_RATE_OR_LABEL,
				DF_CMD_PLAYBACK_MENU,
				DF_CMD_MENU_DISPLAY_OPTIONS,
				DF_CMD_NONE,
				DF_CMD_TOOL_COPY_TO_FOLDER,
				DF_CMD_TOOL_MOVE_TO_FOLDER,
				DF_CMD_EDIT_COPY_ITEM_PATH,
			},
		.list_count = 22,
	};
	return &menu;
}

const df_view_menu* df_media_details_menu(void)
{
	static const df_view_menu menu = {
		.row = {DF_CMD_EDIT_CUT, DF_CMD_EDIT_COPY, DF_CMD_TOOL_RENAME, DF_CMD_TOOL_DELETE},
		.row_count = 4,
		.list =
			{
				DF_CMD_TOOL_EDIT_METADATA,
				DF_CMD_MENU_RATE_OR_LABEL,
				DF_CMD_VERBOSE_METADATA,
				DF_CMD_EXPLORE_ITEM,
				DF_CMD_NONE,
				DF_CMD_MENU_OPEN,
				DF_CMD_MENU_TOOLS,
				DF_CMD_NONE,
				DF_CMD_TOOL_COPY_TO_FOLDER,
				DF_CMD_TOOL_MOVE_TO_FOLDER,
				DF_CMD_EDIT_COPY_ITEM_PATH,
				DF_CMD_TOOL_FILE_PROPERTIES,
			},
		.list_count = 12,
	};
	return &menu;
}

static void append_bar_commands(df_view_menu* menu, const df_bar_entry* entries, uint32_t count)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		if (entries[i].command != 0 && menu->list_count < DF_VIEW_MENU_LIST_CAP)
		{
			menu->list[menu->list_count++] = entries[i].command;
		}
	}
}

df_view_menu df_view_default_context_menu(const df_view_bars* declared)
{
	df_view_menu result;
	memset(&result, 0, sizeof result);

	if (declared != NULL)
	{
		append_bar_commands(&result, declared->bottom_leading, declared->bottom_leading_count);
		append_bar_commands(&result, declared->bottom, declared->bottom_count);
	}

	if (result.list_count > 0 && result.list_count < DF_VIEW_MENU_LIST_CAP)
	{
		result.list[result.list_count++] = DF_CMD_NONE;
	}
	if (result.list_count < DF_VIEW_MENU_LIST_CAP)
	{
		result.list[result.list_count++] = DF_CMD_VIEW_CLOSE;
	}
	return result;
}

dd_status df_link_reply_menu(ui_reply* reply)
{
	ui_choice open_choice;
	memset(&open_choice, 0, sizeof open_choice);
	open_choice.text = df_tt(DF_T_OPEN_LINK);
	open_choice.icon = DF_ICON_LINK;
	open_choice.item = DF_LINK_CHOICE_OPEN;
	dd_status st = ui_reply_choice(reply, &open_choice);
	if (st != DD_OK)
	{
		return st;
	}

	ui_choice copy_choice;
	memset(&copy_choice, 0, sizeof copy_choice);
	copy_choice.text = df_tt(DF_T_COPY_LINK_ADDRESS);
	copy_choice.icon = DF_ICON_EDIT_COPY;
	copy_choice.item = DF_LINK_CHOICE_COPY;
	return ui_reply_choice(reply, &copy_choice);
}

void df_link_handle_choice(uint64_t choice_item, dd_string url)
{
	if (url.len == 0)
	{
		return;
	}
	if (choice_item == DF_LINK_CHOICE_OPEN)
	{
		dd_status st = sys_open_url(url, NULL);
		(void)st; /* best-effort external launch */
	}
	else if (choice_item == DF_LINK_CHOICE_COPY)
	{
		pf_clip_data clip;
		memset(&clip, 0, sizeof clip);
		clip.text = url;
		dd_status st = pf_clipboard_set(&clip);
		(void)st; /* best-effort clipboard write */
	}
}

int32_t df_step_keyboard_part(df_keyboard_part_view parts, int32_t from, uint16_t key)
{
	if (parts.len == 0)
	{
		return -1;
	}
	const int32_t count = (int32_t)parts.len;

	if (key == UI_KEY_HOME)
	{
		return 0;
	}
	if (key == UI_KEY_END)
	{
		return count - 1;
	}

	const bool vertical = key == UI_KEY_UP || key == UI_KEY_DOWN;
	if (!vertical && key != UI_KEY_LEFT && key != UI_KEY_RIGHT)
	{
		return -1;
	}
	if (from < 0 || from >= count)
	{
		return 0;
	}
	if (key == UI_KEY_LEFT)
	{
		return from > 0 ? from - 1 : 0;
	}
	if (key == UI_KEY_RIGHT)
	{
		return from + 1 < count ? from + 1 : count - 1;
	}

	const bool down = key == UI_KEY_DOWN;
	const ld_rectf here = parts.p[from].bounds;
	const float here_h = here.height;
	const float here_cx = here.x + here.width * 0.5f;

	float nearest_gap = FLT_MAX;
	for (int32_t i = 0; i < count; ++i)
	{
		const ld_rectf there = parts.p[i].bounds;
		const float gap = down ? (there.y - (here.y + here.height)) : (here.y - (there.y + there.height));
		if (gap >= 0.0f && gap < nearest_gap)
		{
			nearest_gap = gap;
		}
	}

	if (nearest_gap == FLT_MAX)
	{
		return from;
	}

	int32_t result = from;
	float nearest_across = FLT_MAX;

	for (int32_t i = 0; i < count; ++i)
	{
		const ld_rectf there = parts.p[i].bounds;
		const float gap = down ? (there.y - (here.y + here.height)) : (here.y - (there.y + there.height));
		if (gap < 0.0f || gap > nearest_gap + here_h * 0.5f)
		{
			continue;
		}

		const float there_cx = there.x + there.width * 0.5f;
		const float across = fabsf(there_cx - here_cx);
		if (across < nearest_across)
		{
			nearest_across = across;
			result = i;
		}
	}

	return result;
}

void df_scroll_into_view(ui_scroller* scroller, ld_rectf bounds)
{
	if (scroller == NULL)
	{
		return;
	}

	const float view_top = (float)scroller->offset.y;
	const float view_bottom = view_top + scroller->viewport.height;
	float y = view_top;

	const float bounds_top = bounds.y;
	const float bounds_bottom = bounds.y + bounds.height;

	if (bounds_top < view_top)
	{
		y -= view_top - bounds_top;
	}
	else if (bounds_bottom > view_bottom)
	{
		const float delta_bottom = bounds_bottom - view_bottom;
		const float delta_top = bounds_top - view_top;
		y += delta_bottom < delta_top ? delta_bottom : delta_top;
	}

	const float max_y = scroller->content.height > (double)scroller->viewport.height
	                        ? (float)(scroller->content.height - (double)scroller->viewport.height)
	                        : 0.0f;
	if (y < 0.0f)
	{
		y = 0.0f;
	}
	if (y > max_y)
	{
		y = max_y;
	}
	scroller->offset.y = y;
}

/* ---- Keyboard parts ------------------------------------------------------------------------------------------ */

void df_keyboard_to(df_keyboard_part_state* state, df_keyboard_area area, const df_keyboard_part* part)
{
	if (state == NULL)
	{
		return;
	}
	if (part != NULL && area != DF_KEYBOARD_AREA_NONE)
	{
		state->area = area;
		state->index = (int32_t)part->key;
	}
	else
	{
		state->area = DF_KEYBOARD_AREA_NONE;
		state->index = 0;
	}
}

const df_keyboard_part* df_keyboard_focused_part(const df_keyboard_part_state* state, df_keyboard_part_view parts)
{
	if (state == NULL || state->area == DF_KEYBOARD_AREA_NONE || parts.p == NULL || parts.len == 0)
	{
		return NULL;
	}
	if (state->index >= 0 && (size_t)state->index < parts.len)
	{
		return &parts.p[state->index];
	}
	return NULL;
}

bool df_keyboard_part_key_down(df_keyboard_part_state* state, df_keyboard_part_view parts, uint16_t key, uint32_t mods,
                               int32_t* out_rating)
{
	if (state == NULL || state->area == DF_KEYBOARD_AREA_NONE || (mods & PF_MOD_ALT) != 0)
	{
		return false;
	}

	const df_keyboard_part* focused = df_keyboard_focused_part(state, parts);
	if (focused == NULL)
	{
		df_keyboard_to(state, DF_KEYBOARD_AREA_NONE, NULL);
		return false;
	}

	if (key == PF_KEY_ESCAPE)
	{
		if (state->area != DF_KEYBOARD_AREA_PANEL)
		{
			df_keyboard_to(state, DF_KEYBOARD_AREA_NONE, NULL);
			return true;
		}
		return false;
	}

	if (key == PF_KEY_ENTER || key == PF_KEY_SPACE)
	{
		if (out_rating != NULL)
		{
			*out_rating = (int32_t)focused->key;
		}
		return true;
	}

	if ((mods & (PF_MOD_CTRL | PF_MOD_META)) != 0)
	{
		return false;
	}

	const int32_t from = (int32_t)(focused - parts.p);
	const int32_t to = df_step_keyboard_part(parts, from, key);
	if (to < 0)
	{
		return false;
	}
	if (to != from)
	{
		state->index = to;
	}
	return true;
}

bool df_control_takes_key(ui_kind kind, uint16_t key, uint32_t mods)
{
	const bool typing = kind == UI_EDIT || kind == UI_TEXT_AREA || kind == UI_NUMBER || kind == UI_CODE ||
	                    kind == UI_DIFF || kind == UI_HEX || kind == UI_BREADCRUMB;
	if (typing || (mods & (PF_MOD_CTRL | PF_MOD_ALT | PF_MOD_META)) != 0)
	{
		return false;
	}
	if (key == PF_KEY_ENTER)
	{
		return kind == UI_BUTTON || kind == UI_COMMANDS;
	}
	return key == PF_KEY_SPACE || key == PF_KEY_LEFT || key == PF_KEY_RIGHT || key == PF_KEY_UP || key == PF_KEY_DOWN ||
	       key == PF_KEY_HOME || key == PF_KEY_END || key == PF_KEY_PAGE_UP || key == PF_KEY_PAGE_DOWN;
}

/* ---- View scroller & scroll drag ----------------------------------------------------------------------------- */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	if (v < lo)
	{
		return lo;
	}
	if (v > hi)
	{
		return hi;
	}
	return v;
}

static int32_t scroller_max_x(const df_view_scroller* scroller)
{
	const int32_t client_w = scroller->client_bounds.right - scroller->client_bounds.left;
	return scroller->content.width > client_w ? scroller->content.width - client_w : 0;
}

static int32_t scroller_max_y(const df_view_scroller* scroller)
{
	const int32_t client_h = scroller->client_bounds.bottom - scroller->client_bounds.top;
	return scroller->content.height > client_h ? scroller->content.height - client_h : 0;
}

void df_view_scroller_init(df_view_scroller* scroller)
{
	if (scroller != NULL)
	{
		memset(scroller, 0, sizeof *scroller);
	}
}

void df_view_scroller_layout(df_view_scroller* scroller, ld_size content, ld_rect client_bounds, ld_rect scroll_bounds)
{
	if (scroller == NULL)
	{
		return;
	}
	scroller->content = content;
	scroller->client_bounds = client_bounds;
	scroller->scroll_bounds = scroll_bounds;
	scroller->offset.x = clamp_i32(scroller->offset.x, 0, scroller_max_x(scroller));
	scroller->offset.y = clamp_i32(scroller->offset.y, 0, scroller_max_y(scroller));
}

void df_view_scroller_set_offset(df_view_scroller* scroller, ld_point offset)
{
	if (scroller == NULL)
	{
		return;
	}
	scroller->offset.x = clamp_i32(offset.x, 0, scroller_max_x(scroller));
	scroller->offset.y = clamp_i32(offset.y, 0, scroller_max_y(scroller));
}

df_scroll_anchor df_view_scroller_capture_anchor(const df_view_scroller* scroller, uint64_t key, ld_rect element_bounds)
{
	df_scroll_anchor anchor;
	memset(&anchor, 0, sizeof anchor);
	if (scroller == NULL)
	{
		return anchor;
	}
	const int32_t max_y = scroller_max_y(scroller);
	anchor.device_top = element_bounds.top - scroller->offset.y;
	anchor.ratio = max_y > 0 ? (double)scroller->offset.y / (double)max_y : 0.0;
	anchor.key = key;
	return anchor;
}

int32_t df_view_scroller_anchor_offset(const df_view_scroller* scroller, const df_scroll_anchor* anchor, uint64_t key,
                                       ld_rect element_bounds)
{
	if (scroller == NULL || anchor == NULL)
	{
		return 0;
	}
	if (anchor->ratio == 0.0)
	{
		return 0;
	}
	const int32_t max_y = scroller_max_y(scroller);
	if (key != 0 && key == anchor->key)
	{
		return clamp_i32(element_bounds.top - anchor->device_top, 0, max_y);
	}
	return clamp_i32((int32_t)llround(anchor->ratio * (double)max_y), 0, max_y);
}

ld_rect df_view_scroller_track_bounds(const df_view_scroller* scroller)
{
	if (scroller == NULL)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	const int32_t inset = 2;
	ld_rect r = scroller->scroll_bounds;
	r.top += inset;
	r.bottom -= inset;
	if (r.bottom < r.top)
	{
		r.bottom = r.top;
	}
	return r;
}

int32_t df_view_scroller_logical_to_scrollbar_pos(const df_view_scroller* scroller, int32_t logical)
{
	if (scroller == NULL || scroller->content.height <= 0)
	{
		return 0;
	}
	const ld_rect track = df_view_scroller_track_bounds(scroller);
	const int32_t track_h = track.bottom - track.top;
	if (track_h <= 0)
	{
		return 0;
	}
	return clamp_i32((int32_t)llround((double)logical * (double)track_h / (double)scroller->content.height), 0,
	                 track_h);
}

int32_t df_view_scroller_scrollbar_pos_to_logical(const df_view_scroller* scroller, int32_t pos)
{
	if (scroller == NULL || scroller->content.height <= 0)
	{
		return 0;
	}
	const ld_rect track = df_view_scroller_track_bounds(scroller);
	const int32_t track_h = track.bottom - track.top;
	if (track_h <= 0)
	{
		return 0;
	}
	return clamp_i32((int32_t)llround((double)(pos - track.top) * (double)scroller->content.height / (double)track_h),
	                 0, scroller->content.height);
}

int32_t df_view_scroller_thumb_origin(const df_view_scroller* scroller)
{
	if (scroller == NULL)
	{
		return 0;
	}
	const ld_rect track = df_view_scroller_track_bounds(scroller);
	return track.top + df_view_scroller_logical_to_scrollbar_pos(scroller, scroller->offset.y);
}

ld_rect df_view_scroller_thumb_bounds(const df_view_scroller* scroller)
{
	if (scroller == NULL)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	const ld_rect track = df_view_scroller_track_bounds(scroller);
	const int32_t track_h = track.bottom - track.top;
	const int32_t client_h = scroller->client_bounds.bottom - scroller->client_bounds.top;
	int32_t thumb_h = scroller->content.height > 0
	                      ? (int32_t)llround((double)client_h * (double)track_h / (double)scroller->content.height)
	                      : track_h;
	thumb_h = clamp_i32(thumb_h, track_h < 16 ? track_h : 16, track_h);
	int32_t origin = df_view_scroller_thumb_origin(scroller);
	if (origin + thumb_h > track.bottom)
	{
		origin = track.bottom - thumb_h;
	}
	return (ld_rect){track.left, origin, track.right, origin + thumb_h};
}

void df_scroll_drag_begin(df_scroll_drag_state* drag, df_view_scroller* scroller, ld_point pt)
{
	if (drag == NULL || scroller == NULL)
	{
		return;
	}
	const ld_rect thumb = df_view_scroller_thumb_bounds(scroller);
	const int32_t thumb_origin = df_view_scroller_thumb_origin(scroller);
	if (pt.y >= thumb.top && pt.y < thumb.bottom)
	{
		drag->grab_offset = pt.y - thumb_origin;
	}
	else
	{
		drag->grab_offset = (thumb.bottom - thumb.top) / 2;
		const int32_t logical = df_view_scroller_scrollbar_pos_to_logical(scroller, pt.y - drag->grab_offset);
		df_view_scroller_set_offset(scroller, (ld_point){scroller->offset.x, logical});
	}
	drag->start_y = pt.y;
	drag->last_y = pt.y;
	drag->active = true;
}

void df_scroll_drag_move(df_scroll_drag_state* drag, df_view_scroller* scroller, ld_point pt)
{
	if (drag == NULL || scroller == NULL || !drag->active || pt.y == drag->last_y)
	{
		return;
	}
	const int32_t new_origin = pt.y - drag->grab_offset;
	const int32_t logical = df_view_scroller_scrollbar_pos_to_logical(scroller, new_origin);
	df_view_scroller_set_offset(scroller, (ld_point){scroller->offset.x, logical});
	drag->last_y = pt.y;
}

void df_scroll_drag_end(df_scroll_drag_state* drag, df_view_scroller* scroller, ld_point pt)
{
	if (drag == NULL || scroller == NULL)
	{
		return;
	}
	if (drag->active)
	{
		df_scroll_drag_move(drag, scroller, pt);
		drag->active = false;
	}
}

void df_view_scroller_set_sections(df_view_scroller* scroller, const df_view_scroller_section* sections, size_t count)
{
	if (scroller == NULL)
	{
		return;
	}
	scroller->sections = sections;
	scroller->section_count = count;
}

size_t df_view_scroller_bands(const df_view_scroller* scroller, df_view_scroller_band* out, size_t cap)
{
	if (scroller == NULL || out == NULL || cap == 0 || scroller->sections == NULL || scroller->section_count == 0)
	{
		return 0;
	}
	const ld_rect track = df_view_scroller_track_bounds(scroller);
	const int32_t track_h = track.bottom - track.top;
	size_t count = 0;
	int32_t prev_top = 0;

	for (size_t i = 0; i < scroller->section_count && count < cap; ++i)
	{
		const int32_t pos = df_view_scroller_logical_to_scrollbar_pos(scroller, scroller->sections[i].logical_pos);
		out[count].section = &scroller->sections[i];
		out[count].top = prev_top;
		out[count].bottom = pos > prev_top ? pos : prev_top;
		prev_top = out[count].bottom;
		++count;
	}

	if (count < cap)
	{
		out[count].section = NULL;
		out[count].top = prev_top;
		out[count].bottom = track_h > prev_top ? track_h : prev_top;
		++count;
	}
	return count;
}

/* ---- Controller host ----------------------------------------------------------------------------------------- */

static bool point_in_extent(ld_size extent, ld_point pt)
{
	return pt.x >= 0 && pt.x < extent.width && pt.y >= 0 && pt.y < extent.height;
}

void df_controller_host_init(df_controller_host* host, ld_size extent)
{
	if (host == NULL)
	{
		return;
	}
	memset(host, 0, sizeof *host);
	host->extent = extent;
}

void df_controller_host_pointer_move(df_controller_host* host, ld_point pt)
{
	if (host == NULL)
	{
		return;
	}
	if (!host->has_controller && !host->pressed && point_in_extent(host->extent, pt))
	{
		host->has_controller = true;
		host->built_count += 1;
	}
}

void df_controller_host_pointer_down(df_controller_host* host, ld_point pt, uint32_t button)
{
	(void)button;
	if (host == NULL)
	{
		return;
	}
	if (!host->has_controller && point_in_extent(host->extent, pt))
	{
		host->has_controller = true;
		host->built_count += 1;
	}
	if (host->has_controller)
	{
		host->pressed = true;
		host->cancelled = false;
		host->escaped = false;
	}
}

void df_controller_host_pointer_up(df_controller_host* host, ld_point pt, uint32_t button)
{
	(void)pt;
	(void)button;
	if (host == NULL)
	{
		return;
	}
	if (host->pressed)
	{
		if (!host->cancelled)
		{
			host->performed += 1;
		}
		host->pressed = false;
	}
}

bool df_controller_host_escape(df_controller_host* host)
{
	if (host == NULL || !host->has_controller)
	{
		return false;
	}
	if (host->pressed)
	{
		host->cancelled = true;
		return true;
	}
	host->escaped = true;
	return true;
}

/* ---- Hit-test context & click controller --------------------------------------------------------------------- */

bool df_hit_test_click_in_bounds(ld_rect bounds, ld_point pt)
{
	return pt.x >= bounds.left && pt.x < bounds.right && pt.y >= bounds.top && pt.y < bounds.bottom;
}

void df_hit_test_context_init(df_hit_test_context* ctx, ld_point pointer, ld_rect bounds)
{
	if (ctx == NULL)
	{
		return;
	}
	ctx->pointer = pointer;
	ctx->stability = bounds;
}

bool df_hit_test_context_occluded(df_hit_test_context* ctx, ld_rect bounds)
{
	if (ctx == NULL || bounds.right <= bounds.left || bounds.bottom <= bounds.top)
	{
		return false;
	}
	if (df_hit_test_click_in_bounds(bounds, ctx->pointer))
	{
		return true;
	}
	if (bounds.right <= ctx->stability.left || bounds.left >= ctx->stability.right ||
	    bounds.bottom <= ctx->stability.top || bounds.top >= ctx->stability.bottom)
	{
		return false;
	}
	if (bounds.left > ctx->pointer.x && bounds.left < ctx->stability.right)
	{
		ctx->stability.right = bounds.left;
	}
	else if (bounds.right <= ctx->pointer.x && bounds.right > ctx->stability.left)
	{
		ctx->stability.left = bounds.right;
	}
	else if (bounds.top > ctx->pointer.y && bounds.top < ctx->stability.bottom)
	{
		ctx->stability.bottom = bounds.top;
	}
	else if (bounds.bottom <= ctx->pointer.y && bounds.bottom > ctx->stability.top)
	{
		ctx->stability.top = bounds.bottom;
	}
	return false;
}

void df_hit_test_context_confine(df_hit_test_context* ctx, ld_rect bounds)
{
	if (ctx == NULL)
	{
		return;
	}
	ld_rect confined = {
		ctx->stability.left > bounds.left ? ctx->stability.left : bounds.left,
		ctx->stability.top > bounds.top ? ctx->stability.top : bounds.top,
		ctx->stability.right < bounds.right ? ctx->stability.right : bounds.right,
		ctx->stability.bottom < bounds.bottom ? ctx->stability.bottom : bounds.bottom,
	};
	if (df_hit_test_click_in_bounds(confined, ctx->pointer))
	{
		ctx->stability = confined;
	}
}

ld_rect df_hit_test_context_stability(const df_hit_test_context* ctx)
{
	if (ctx == NULL)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	return ctx->stability;
}

void df_click_controller_init(df_click_controller* click, ld_rect bounds)
{
	if (click == NULL)
	{
		return;
	}
	memset(click, 0, sizeof *click);
	click->bounds = bounds;
}

void df_click_controller_down(df_click_controller* click, ld_point pt)
{
	if (click == NULL)
	{
		return;
	}
	if (df_hit_test_click_in_bounds(click->bounds, pt))
	{
		click->pressed = true;
		click->escaped = false;
	}
}

void df_click_controller_up(df_click_controller* click, ld_point pt)
{
	if (click == NULL)
	{
		return;
	}
	if (click->pressed && !click->escaped && df_hit_test_click_in_bounds(click->bounds, pt))
	{
		click->invokes += 1;
	}
	click->pressed = false;
	click->escaped = false;
}

bool df_click_controller_escape(df_click_controller* click)
{
	if (click == NULL || !click->pressed)
	{
		return false;
	}
	click->escaped = true;
	return true;
}

/* ---- View invalidation test latch ---------------------------------------------------------------------------- */

static uint32_t view_test_invalids; /* atomic */

void df_view_test_record_invalidated(uint32_t invalid)
{
	uint32_t expected = sys_atomic_load_u32(&view_test_invalids);
	for (;;)
	{
		const uint32_t updated = expected | invalid;
		if (sys_atomic_compare_exchange_u32(&view_test_invalids, &expected, updated))
		{
			break;
		}
	}
}

bool df_view_test_was_invalidated(uint32_t flag)
{
	return (sys_atomic_load_u32(&view_test_invalids) & flag) != 0;
}

void df_view_test_clear_invalidated(void)
{
	sys_atomic_store_u32(&view_test_invalids, 0u);
}
