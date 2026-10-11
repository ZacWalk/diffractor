// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's own tools over the window (app_mcp.h): where it is and what is selected, input acted out as a
// tutorial script's steps, tutorials played and filmed, recordings, and the task views' panels and reviews. The host
// (libdesktop/ui/agent.h) answers what any window answers - what it shows, its controls, commands, dialogs, menus and
// screenshots. Input that can change files needs -mcp-allow:write; pictures need capture.

#include "app_mcp.h"

#include "app.h"
#include "app_commands.h"
#include "app_record.h"
#include "app_toolbar.h"
#include "app_tutorial.h"
#include "app_version.h"
#include "av_player.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json.h"
#include "libdesktop/ui/snapshot.h"
#include "model.h"
#include "model_display.h"
#include "model_faces.h"
#include "model_index.h"
#include "model_items.h"
#include "model_search.h"
#include "ui_dialog.h"
#include "ui_view.h"
#include "view_edit.h"
#include "view_media.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_CAUGHT_UP_QUIET_MS = 50,
	DF_CAUGHT_UP_TIMEOUT_MS = 5000
};

static const char DF_TASK_COMMANDS[] = "tool_sync, tool_import, tool_locate, tool_tag, tool_rename, "
									   "tool_convert, tool_edit_metadata, tool_adjust_date, tool_edit, "
									   "tool_movie or options";

static bool is_task_view(df_view_type v)
{
	switch (v)
	{
	case DF_VIEW_TYPE_EDIT:
	case DF_VIEW_TYPE_MOVIE:
	case DF_VIEW_TYPE_RENAME:
	case DF_VIEW_TYPE_BATCH:
	case DF_VIEW_TYPE_IMPORT:
	case DF_VIEW_TYPE_SYNC:
	case DF_VIEW_TYPE_LOCATE:
	case DF_VIEW_TYPE_TAGS:
	case DF_VIEW_TYPE_OPTIONS: return true;
	case DF_VIEW_TYPE_NONE:
	case DF_VIEW_TYPE_ITEMS:
	case DF_VIEW_TYPE_MEDIA:
	case DF_VIEW_TYPE_EXPLORE:
	case DF_VIEW_TYPE_FACES: break;
	}
	return false;
}

static bool is_full_path(dd_string text)
{
	if (text.len >= 3 && text.p[1] == ':' && (text.p[2] == '\\' || text.p[2] == '/'))
	{
		return true;
	}
	if (text.len >= 2 && text.p[0] == '\\' && text.p[1] == '\\')
	{
		return true;
	}
	if (text.len >= 1 && text.p[0] == '/')
	{
		return true;
	}
	return false;
}

static bool path_exists(dd_string path)
{
	sys_file_info info;
	dd_error err = {0};
	return sys_path_info(path, &info, &err) == DD_OK;
}

/* ---- What the window shows ----------------------------------------------------------------------------------- */

void df_mcp_write_view(ui_agent_out* out, size_t listed)
{
	const df_view_state* vs = df_view_state_instance();
	txt_json_writer* json = out->json;
	uint8_t search_buf[DF_PATH_CAP];
	const dd_string search_str = df_search_text(&vs->search, dd_slice_of(search_buf, sizeof search_buf));
	const bool opening = vs->has_unpublished_open || sys_atomic_load_u32(&vs->item_index->searching) != 0;

	txt_json_writer_member_text(json, df_cs("view"), df_mcp_view_name(vs->view_mode));
	txt_json_writer_member_boolean(json, df_cs("full_screen"), vs->is_full_screen);
	txt_json_writer_member_boolean(json, df_cs("task"), is_task_view(vs->view_mode));
	txt_json_writer_member_text(json, df_cs("search"), search_str);
	txt_json_writer_member_boolean(json, df_cs("opening"), opening);
	txt_json_writer_member_integer(json, df_cs("found"), (int64_t)vs->search_items.items.count);
	txt_json_writer_member_integer(json, df_cs("shown"), (int64_t)vs->display_items.items.count);
	txt_json_writer_member_integer(json, df_cs("groups"), (int64_t)vs->listing.groups.count);
	txt_json_writer_member_integer(json, df_cs("selected"), (int64_t)vs->selected.items.count);

	txt_json_writer_key(json, df_cs("items"));
	txt_json_writer_array(json);
	const size_t order_count = vs->listing.order.count;
	const size_t shown_limit = listed < order_count ? listed : order_count;
	for (size_t i = 0; i < shown_limit; ++i)
	{
		const df_item* item = df_listing_at_order(&vs->listing, i);
		if (item != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			txt_json_writer_text(json, df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
		}
	}
	txt_json_writer_end_array(json);

	txt_json_writer_key(json, df_cs("selection"));
	txt_json_writer_array(json);
	const size_t sel_count = vs->selected.items.count;
	const size_t sel_limit = listed < sel_count ? listed : sel_count;
	for (size_t i = 0; i < sel_limit; ++i)
	{
		const df_item* item = df_item_set_at(&vs->selected, i);
		uint8_t pbuf[DF_PATH_CAP];
		txt_json_writer_text(json, df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
	}
	txt_json_writer_end_array(json);

	const df_display_state* display = vs->display;
	if (display != NULL && df_display_state_is_one(display))
	{
		const df_item* item1 = df_display_state_item1(display);
		if (item1 != NULL && item1->ft != NULL && df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_AV))
		{
			uint8_t pbuf[DF_PATH_CAP];
			const dd_string path = df_item_path(item1, dd_slice_of(pbuf, sizeof pbuf));
			txt_json_writer_key(json, df_cs("media"));
			txt_json_writer_object(json);
			txt_json_writer_member_number(json, df_cs("position"),
			                              round(df_display_state_playback_position(display, df_av_now()) * 1000.0) /
			                                  1000.0);
			txt_json_writer_member_boolean(json, df_cs("playing"), df_display_state_is_playing_media(display));
			txt_json_writer_key(json, df_cs("found"));
			txt_json_writer_array(json);
			df_array spans;
			df_array_init(&spans, sizeof(df_faces_time_span));
			if (df_face_spans_found(&vs->search, path, &spans) == DD_OK)
			{
				for (size_t i = 0; i < spans.count; ++i)
				{
					const df_faces_time_span* s = (const df_faces_time_span*)df_array_at(&spans, i);
					txt_json_writer_array(json);
					txt_json_writer_number(json, (double)s->start / 1000.0);
					txt_json_writer_number(json, (double)s->end / 1000.0);
					txt_json_writer_end_array(json);
				}
			}
			df_array_free(&spans);
			txt_json_writer_end_array(json);
			txt_json_writer_end_object(json);
		}
	}

	if (display != NULL && df_display_state_can_zoom(display))
	{
		txt_json_writer_key(json, df_cs("zoom"));
		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, df_cs("percent"), (int64_t)df_display_state_zoom_scale_percent(display));
		txt_json_writer_member_boolean(json, df_cs("magnified"), df_display_state_zoom(display));
		txt_json_writer_member_boolean(json, df_cs("frames_other_screen"),
		                               !ld_rectf_is_empty(df_display_state_other_shown_source(display)));
		txt_json_writer_end_object(json);
	}

	if (df_frame_other_screen_shown())
	{
		txt_json_writer_key(json, df_cs("other_screen"));
		txt_json_writer_object(json);
		txt_json_writer_member_boolean(json, df_cs("shown"), true);
		if (display != NULL && df_display_state_other_screen_zooms(display))
		{
			txt_json_writer_member_integer(json, df_cs("zoom_percent"),
			                               (int64_t)df_display_state_other_zoom_percent(display));
			txt_json_writer_member_boolean(json, df_cs("magnified"), df_display_state_other_zoom_magnified(display));
			txt_json_writer_member_boolean(json, df_cs("frames_window"),
			                               !ld_rectf_is_empty(df_display_state_window_shown_source(display)));
		}
		df_pointd close_pt = {0};
		if (df_view_presentation_close_at(&close_pt))
		{
			txt_json_writer_key(json, df_cs("close_at"));
			txt_json_writer_array(json);
			txt_json_writer_number(json, round(close_pt.x * 1000.0) / 1000.0);
			txt_json_writer_number(json, round(close_pt.y * 1000.0) / 1000.0);
			txt_json_writer_end_array(json);
		}
		txt_json_writer_end_object(json);
	}

	if (out->text != NULL)
	{
		uint8_t tbuf[8192];
		ld_string_buf_add(out->text, df_mcp_view_text(dd_slice_of(tbuf, sizeof tbuf), listed));
	}
}

dd_string df_mcp_view_text(dd_slice_u8 storage, size_t listed)
{
	const df_view_state* vs = df_view_state_instance();
	uint8_t search_buf[DF_PATH_CAP];
	const dd_string search_str = df_search_text(&vs->search, dd_slice_of(search_buf, sizeof search_buf));
	const bool opening = vs->has_unpublished_open || sys_atomic_load_u32(&vs->item_index->searching) != 0;

	ld_string_buf sb = ld_string_buf_make(storage);
	ld_string_buf_add(&sb, df_mcp_view_name(vs->view_mode));
	ld_string_buf_add(&sb, df_cs(" view"));
	if (vs->is_full_screen)
	{
		ld_string_buf_add(&sb, df_cs(" (full screen)"));
	}
	ld_string_buf_add(&sb, df_cs(", '"));
	ld_string_buf_add(&sb, search_str);
	ld_string_buf_add(&sb, df_cs("': "));
	df_mcp_buf_add_u64(&sb, (uint64_t)vs->display_items.items.count);
	ld_string_buf_add(&sb, df_cs(" items shown, "));
	df_mcp_buf_add_u64(&sb, (uint64_t)vs->selected.items.count);
	ld_string_buf_add(&sb, df_cs(" selected"));
	if (opening)
	{
		ld_string_buf_add(&sb, df_cs(" - still loading"));
	}
	if (is_task_view(vs->view_mode))
	{
		ld_string_buf_add(&sb, df_cs(" - a task: task_state reads its panel and review"));
	}
	const size_t order_count = vs->listing.order.count;
	const size_t limit = listed < order_count ? listed : order_count;
	for (size_t i = 0; i < limit; ++i)
	{
		const df_item* item = df_listing_at_order(&vs->listing, i);
		if (item != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			ld_string_buf_add(&sb, df_cs("\n  "));
			ld_string_buf_add(&sb, df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
		}
	}
	return ld_string_buf_text(&sb);
}

/* ---- navigate & select --------------------------------------------------------------------------------------- */

static bool navigate_ready(void* ctx)
{
	(void)ctx;
	const df_view_state* vs = df_view_state_instance();
	return !vs->has_unpublished_open && sys_atomic_load_u32(&vs->item_index->searching) == 0;
}

static void navigate_answer(void* ctx, bool ready, ui_agent_result* result)
{
	const size_t listed = (size_t)(uintptr_t)ctx;
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	ui_agent_out out = {.json = json, .text = &result->text};
	df_mcp_write_view(&out, listed);
	txt_json_writer_member_boolean(json, df_cs("settled"), ready);
	txt_json_writer_end_object(json);
}

static void tool_navigate(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	const dd_string to = ui_agent_arg_text(call, df_cs("to"), df_string_empty());
	double list_val = 20.0;
	(void)ui_agent_arg_number(call, df_cs("list"), &list_val);
	const size_t listed = (size_t)df_clamp_i32((int32_t)list_val, 0, 500);

	if (txt_str_trim(to).len == 0)
	{
		ui_agent_result_fail(ui_agent_call_result(call), df_cs("Say where: a folder's full path, or a search"));
		return;
	}
	if (df_mcp_refused_while_modal(call))
	{
		return;
	}

	df_view_state_open_text(df_view_state_instance(), to);
	const uint32_t timeout_ms = (uint32_t)(df_mcp_wait_seconds(call) * 1000.0);
	ui_agent_call_answer_when(call, navigate_ready, NULL, 300, timeout_ms, true, navigate_answer,
	                          (void*)(uintptr_t)listed);
}

typedef struct df_select_wait
{
	df_array missing; /* dd_string interned */
} df_select_wait;

static bool select_ready(void* ctx)
{
	(void)ctx;
	return df_mcp_window_caught_up();
}

static void select_answer(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	df_select_wait* w = ctx;
	const df_view_state* vs = df_view_state_instance();
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	ui_agent_out out = {.json = json, .text = NULL};
	df_mcp_write_view(&out, 50);
	txt_json_writer_key(json, df_cs("not_shown"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < w->missing.count; ++i)
	{
		const dd_string* name = (const dd_string*)df_array_at(&w->missing, i);
		txt_json_writer_text(json, *name);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);

	df_mcp_buf_add_u64(&result->text, (uint64_t)vs->selected.items.count);
	ld_string_buf_add(&result->text, df_cs(" selected"));
	if (w->missing.count > 0)
	{
		ld_string_buf_add(&result->text, df_cs("; not shown in the window: "));
		for (size_t i = 0; i < w->missing.count; ++i)
		{
			if (i > 0)
			{
				ld_string_buf_add(&result->text, df_cs(", "));
			}
			const dd_string* name = (const dd_string*)df_array_at(&w->missing, i);
			ld_string_buf_add(&result->text, *name);
		}
	}
	result->is_error = vs->selected.items.count == 0 && w->missing.count > 0;
	df_array_free(&w->missing);
	dd_free(df_alloc(), w, sizeof *w);
}

static void tool_select(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (df_mcp_refused_while_modal(call))
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	df_select_wait* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	df_array_init(&w->missing, sizeof(dd_string));

	if (ui_agent_arg_flag(call, df_cs("all"), false))
	{
		df_view_state_select_all(vs);
	}
	else if (ui_agent_arg_flag(call, df_cs("none"), false))
	{
		df_view_state_select_nothing(vs);
	}
	else if (ui_agent_arg_flag(call, df_cs("invert"), false))
	{
		df_view_state_select_inverse(vs);
	}
	else
	{
		dd_string names[256];
		const size_t ncount = ui_agent_arg_texts(call, df_cs("names"), (dd_slice_string){names, 256});
		if (ncount == 0)
		{
			df_array_free(&w->missing);
			dd_free(df_alloc(), w, sizeof *w);
			ui_agent_result_fail(ui_agent_call_result(call),
			                     df_cs("Name the items to select, or ask for all, none or invert"));
			return;
		}
		bool replace = !ui_agent_arg_flag(call, df_cs("add"), false);
		df_hash seen;
		df_hash_init(&seen);
		const size_t limit = ncount < 256 ? ncount : 256;
		for (size_t i = 0; i < limit; ++i)
		{
			const dd_string name = names[i];
			const uint64_t k = df_hash_string(name);
			if (df_hash_get(&seen, k, NULL))
			{
				continue;
			}
			(void)df_hash_put(&seen, k, 1);

			const df_item* item = is_full_path(name) ? df_view_state_find_displayed_item_by_path(vs, name)
			                                         : df_view_state_find_displayed_item_by_name(vs, name);
			if (item == NULL)
			{
				dd_string* slot = df_array_push(&w->missing);
				if (slot != NULL)
				{
					*slot = df_intern(name);
				}
			}
			else if (replace || !df_item_is_selected(item))
			{
				df_view_state_select_item(vs, item->key, !replace, false, false);
				replace = false;
			}
		}
		df_hash_free(&seen);
	}

	ui_agent_call_answer_when(call, select_ready, NULL, DF_CAUGHT_UP_QUIET_MS, DF_CAUGHT_UP_TIMEOUT_MS, false,
	                          select_answer, w);
}

/* ---- Task views: task_state & task_set ----------------------------------------------------------------------- */

typedef struct df_rows_wanted
{
	dd_string contains;
	dd_string column;
	size_t offset;
	size_t limit;
} df_rows_wanted;

static size_t extract_row_cells(const ui_snapshot* snapshot, const ui_snapshot_node_list* nodes, size_t ri,
                                const dd_string* col_names, size_t col_count, dd_string* out_cells, size_t max_cells)
{
	const size_t rend = ri + 1 + nodes->p[ri].children;
	size_t ci = 0;
	for (size_t k = ri + 1; k < rend && k < nodes->len && ci < max_cells; ++k)
	{
		if (nodes->p[k].role == UI_ROLE_CELL)
		{
			out_cells[ci++] = ui_snapshot_string(snapshot, nodes->p[k].text);
		}
	}
	if (ci > 0)
	{
		return ci;
	}
	const dd_string row_text = ui_snapshot_string(snapshot, nodes->p[ri].text);
	if (row_text.len == 0 || col_count == 0)
	{
		return 0;
	}
	size_t val_starts[16];
	size_t val_ends[16];
	size_t column_indices[16];
	size_t found = 0;
	size_t search_from = 0;
	const size_t columns = df_min_size(df_min_size(col_count, max_cells), 16);
	for (size_t c = 0; c < columns; ++c)
	{
		out_cells[c] = df_string_empty();
		const dd_string cn = col_names[c];
		if (cn.len == 0)
		{
			continue;
		}
		for (size_t p = search_from; p + cn.len + 2 <= row_text.len; ++p)
		{
			const bool at_start = p == 0;
			const bool after_sep = p >= 2 && row_text.p[p - 2] == ',' && row_text.p[p - 1] == ' ';
			if ((at_start || after_sep) && memcmp(row_text.p + p, cn.p, cn.len) == 0 && row_text.p[p + cn.len] == ':' &&
			    row_text.p[p + cn.len + 1] == ' ')
			{
				column_indices[found] = c;
				val_starts[found] = p + cn.len + 2;
				val_ends[found] = row_text.len;
				if (found > 0)
				{
					val_ends[found - 1] = p >= 2 ? p - 2 : p;
				}
				search_from = val_starts[found];
				found += 1;
				break;
			}
		}
	}
	for (size_t i = 0; i < found; ++i)
	{
		out_cells[column_indices[i]] = dd_string_make(row_text.p + val_starts[i], val_ends[i] - val_starts[i]);
	}
	return found != 0 ? columns : 0;
}

static void write_task_snapshot(ui_agent_result* result, const df_rows_wanted* wanted)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_type mode = vs->view_mode;
	const df_view_ops* ops = df_frame_view_ops(mode);
	txt_json_writer* json = ui_agent_result_json(result);

	txt_json_writer_object(json);
	txt_json_writer_member_text(json, df_cs("view"), df_mcp_view_name(mode));

	if (!is_task_view(mode) || ops == NULL)
	{
		txt_json_writer_member_boolean(json, df_cs("task"), false);
		txt_json_writer_end_object(json);
		ld_string_buf_add(&result->text, df_cs("The window shows the "));
		ld_string_buf_add(&result->text, df_mcp_view_name(mode));
		ld_string_buf_add(&result->text, df_cs(" view, which is no task: command_run opens one with "));
		ld_string_buf_add(&result->text, df_cs(DF_TASK_COMMANDS));
		ld_string_buf_add(&result->text, df_cs("."));
		return;
	}

	const df_view_progress progress = ops->progress != NULL ? ops->progress(vs) : (df_view_progress){0, 0, false};
	const dd_string title = ops->title != NULL ? ops->title(vs) : df_string_empty();
	const dd_string status = ops->status != NULL ? ops->status(vs) : df_string_empty();

	txt_json_writer_member_boolean(json, df_cs("task"), true);
	txt_json_writer_member_text(json, df_cs("title"), title);
	txt_json_writer_member_text(json, df_cs("status"), status);
	txt_json_writer_member_boolean(json, df_cs("running"), progress.shown);
	if (progress.shown)
	{
		txt_json_writer_key(json, df_cs("progress"));
		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, df_cs("done"), progress.done);
		txt_json_writer_member_integer(json, df_cs("total"), progress.total);
		txt_json_writer_end_object(json);
	}

	ld_string_buf_add(&result->text, title);
	ld_string_buf_add(&result->text, df_cs(" ("));
	ld_string_buf_add(&result->text, df_mcp_view_name(mode));
	ld_string_buf_add(&result->text, df_cs(" view)"));
	if (progress.shown)
	{
		ld_string_buf_add(&result->text, df_cs(" - running"));
		if (progress.total > 0)
		{
			ld_string_buf_add(&result->text, df_cs(", "));
			df_mcp_buf_add_i64(&result->text, progress.done);
			ld_string_buf_add(&result->text, df_cs(" of "));
			df_mcp_buf_add_i64(&result->text, progress.total);
			ld_string_buf_add(&result->text, df_cs(" done"));
		}
	}
	if (status.len != 0)
	{
		ld_string_buf_add(&result->text, df_cs("\nStatus: "));
		ld_string_buf_add(&result->text, status);
	}

	df_commands_update_state();
	const df_view_bars* bars = ops->bars != NULL ? ops->bars(vs) : NULL;
	txt_json_writer_key(json, df_cs("commands"));
	txt_json_writer_array(json);
	char cmd_text_buf[2048];
	ld_string_buf cmd_sb = ld_string_buf_make(dd_slice_of((uint8_t*)cmd_text_buf, sizeof cmd_text_buf));

	if (bars != NULL)
	{
		const df_bar_entry* lists[2] = {bars->bottom_leading, bars->bottom};
		const uint32_t counts[2] = {bars->bottom_leading_count, bars->bottom_count};
		for (size_t li = 0; li < 2; ++li)
		{
			for (uint32_t ei = 0; ei < counts[li]; ++ei)
			{
				const df_command id = (df_command)lists[li][ei].command;
				if (id == DF_CMD_NONE || !df_command_visible(id))
				{
					continue;
				}
				const dd_string cname = df_command_name(id);
				const dd_string ctext = df_command_text(id);
				const bool enabled = df_command_enabled(id);
				const dd_string why_disabled = df_command_disabled_reason(id);
				const ui_agent_tier need = df_mcp_command_tier(id, NULL);
				const dd_string need_name = ui_agent_tier_name((uint32_t)need);

				uint8_t mbuf[DF_LINE_CAP];
				const ui_mnemonic mn = ui_mnemonic_parse(ctext, dd_slice_of(mbuf, sizeof mbuf));

				txt_json_writer_object(json);
				txt_json_writer_member_text(json, df_cs("name"), cname);
				txt_json_writer_member_text(json, df_cs("text"), mn.text);
				txt_json_writer_member_boolean(json, df_cs("enabled"), enabled);
				if (!enabled && why_disabled.len != 0)
				{
					txt_json_writer_member_text(json, df_cs("why_disabled"), why_disabled);
				}
				if (need_name.len != 0)
				{
					txt_json_writer_member_text(json, df_cs("needs"), need_name);
				}
				txt_json_writer_end_object(json);

				ld_string_buf_add(&cmd_sb, df_cs(" "));
				ld_string_buf_add(&cmd_sb, cname);
				if (need_name.len != 0)
				{
					ld_string_buf_add(&cmd_sb, df_cs(" ["));
					ld_string_buf_add(&cmd_sb, need_name);
					ld_string_buf_add(&cmd_sb, df_cs("]"));
				}
				if (!enabled)
				{
					ld_string_buf_add(&cmd_sb, df_cs(" (disabled)"));
				}
			}
		}
	}
	txt_json_writer_end_array(json);
	if (cmd_sb.len > 0)
	{
		ld_string_buf_add(&result->text, df_cs("\nCommands:"));
		ld_string_buf_add(&result->text, ld_string_buf_text(&cmd_sb));
	}

	/* Read panel controls and review table from the window's semantic snapshot. */
	ui_window* window = df_frame_window();
	const ui_snapshot* snapshot = NULL;
	dd_pack pack = dd_pack_alloc(df_alloc());
	if (window != NULL && ui_window_snapshot(window, &pack, &snapshot) == DD_OK && snapshot != NULL)
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		const ui_view* panel = mode == DF_VIEW_TYPE_EDIT ? df_edit_panel_view() : ops->view();
		const uint32_t client_view_idx = panel->index;

		txt_json_writer_key(json, df_cs("panel"));
		txt_json_writer_object(json);
		txt_json_writer_key(json, df_cs("text"));
		txt_json_writer_array(json);
		ld_string_buf_add(&result->text, df_cs("\nPanel:"));
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->view != client_view_idx)
			{
				continue;
			}
			if (n->role == UI_ROLE_HEADING || n->role == UI_ROLE_TEXT)
			{
				const dd_string t = ui_snapshot_string(snapshot, n->text.len != 0 ? n->text : n->name);
				if (t.len != 0)
				{
					txt_json_writer_text(json, t);
					ld_string_buf_add(&result->text, df_cs("\n  "));
					ld_string_buf_add(&result->text, t);
				}
			}
		}
		txt_json_writer_end_array(json);

		txt_json_writer_key(json, df_cs("checks"));
		txt_json_writer_array(json);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->view != client_view_idx)
			{
				continue;
			}
			if (n->role == UI_ROLE_CHECK_BOX || n->role == UI_ROLE_RADIO || n->role == UI_ROLE_SWITCH)
			{
				const dd_string cname = ui_snapshot_string(snapshot, n->name);
				const bool checked = (n->state & UI_STATE_CHECKED) != 0;
				const bool enabled = (n->state & UI_STATE_DISABLED) == 0;
				txt_json_writer_object(json);
				txt_json_writer_member_text(json, df_cs("text"), cname);
				txt_json_writer_member_boolean(json, df_cs("checked"), checked);
				txt_json_writer_member_boolean(json, df_cs("enabled"), enabled);
				txt_json_writer_end_object(json);
				ld_string_buf_add(&result->text, df_cs(checked ? "\n  [x] " : "\n  [ ] "));
				ld_string_buf_add(&result->text, cname);
			}
		}
		txt_json_writer_end_array(json);

		txt_json_writer_key(json, df_cs("fields"));
		txt_json_writer_array(json);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->view != client_view_idx)
			{
				continue;
			}
			if (n->role == UI_ROLE_EDIT || n->role == UI_ROLE_COMBO_BOX || n->role == UI_ROLE_SPIN_BOX ||
			    n->role == UI_ROLE_SLIDER)
			{
				dd_string fname = ui_snapshot_string(snapshot, n->name);
				if (fname.len == 0)
				{
					for (size_t k = i; k > 0; --k)
					{
						const ui_snapshot_node* prev = &nodes.p[k - 1];
						if (prev->view != client_view_idx)
						{
							break;
						}
						if (prev->role == UI_ROLE_TEXT || prev->role == UI_ROLE_HEADING ||
						    prev->role == UI_ROLE_CHECK_BOX)
						{
							const dd_string pt = ui_snapshot_string(snapshot,
							                                        prev->name.len != 0 ? prev->name : prev->text);
							if (pt.len != 0)
							{
								fname = pt;
								break;
							}
						}
					}
				}
				const dd_string fval = ui_snapshot_string(snapshot, n->text);
				const bool enabled = (n->state & UI_STATE_DISABLED) == 0;
				dd_string fkind = n->role == UI_ROLE_SLIDER ? df_cs("slider") : df_cs("edit");
				size_t at = 0;
				if (n->role == UI_ROLE_EDIT &&
				    (txt_ifind(fname, df_cs("date"), &at) ||
				     (fval.len == 19 && fval.p[4] == '-' && fval.p[7] == '-' && fval.p[10] == ' ')))
				{
					fkind = df_cs("date");
				}
				txt_json_writer_object(json);
				txt_json_writer_member_text(json, df_cs("label"), fname);
				txt_json_writer_member_text(json, df_cs("kind"), fkind);
				txt_json_writer_member_text(json, df_cs("text"), fval);
				txt_json_writer_member_boolean(json, df_cs("enabled"), enabled);
				txt_json_writer_end_object(json);
				ld_string_buf_add(&result->text, df_cs("\n  "));
				ld_string_buf_add(&result->text, fname);
				ld_string_buf_add(&result->text, df_cs(": "));
				ld_string_buf_add(&result->text, fval);
			}
		}
		txt_json_writer_end_array(json);
		txt_json_writer_end_object(json);

		/* Check if the view has a UI_ROLE_TABLE for review rows. */
		size_t table_idx = SIZE_MAX;
		for (size_t i = 0; i < nodes.len; ++i)
		{
			if (nodes.p[i].view == client_view_idx && nodes.p[i].role == UI_ROLE_TABLE)
			{
				table_idx = i;
				break;
			}
		}
		if (table_idx != SIZE_MAX)
		{
			const size_t table_end = table_idx + 1 + nodes.p[table_idx].children;
			dd_string col_names[16];
			size_t col_count = 0;
			size_t row_indices[1024];
			size_t total_rows = 0;
			size_t match_count = 0;

			for (size_t i = table_idx + 1; i < table_end && i < nodes.len; ++i)
			{
				if (nodes.p[i].role == UI_ROLE_COLUMN_HEADER && col_count < 16)
				{
					col_names[col_count++] = ui_snapshot_string(snapshot, nodes.p[i].name);
				}
				else if (nodes.p[i].role == UI_ROLE_ROW && total_rows < 1024)
				{
					row_indices[total_rows++] = i;
				}
			}

			for (size_t r = 0; r < total_rows; ++r)
			{
				const size_t ri = row_indices[r];
				dd_string cells[16];
				const size_t ncells = extract_row_cells(snapshot, &nodes, ri, col_names, col_count, cells, 16);
				bool ok = wanted->contains.len == 0;
				for (size_t ci = 0; ci < ncells && !ok; ++ci)
				{
					if (wanted->column.len == 0 || (ci < col_count && txt_icmp(col_names[ci], wanted->column) == 0))
					{
						size_t at = 0;
						if (txt_ifind(cells[ci], wanted->contains, &at))
						{
							ok = true;
						}
					}
				}
				if (ok && match_count < 1024)
				{
					/* The matching prefix never reaches past the row just read. */
					row_indices[match_count++] = ri;
				}
			}

			const size_t first = wanted->offset < match_count ? wanted->offset : match_count;
			const size_t last = (first + wanted->limit) < match_count ? (first + wanted->limit) : match_count;

			txt_json_writer_key(json, df_cs("review"));
			txt_json_writer_object(json);
			txt_json_writer_key(json, df_cs("columns"));
			txt_json_writer_array(json);
			for (size_t c = 0; c < col_count; ++c)
			{
				txt_json_writer_text(json, col_names[c]);
			}
			txt_json_writer_end_array(json);
			txt_json_writer_member_boolean(json, df_cs("results"), false);
			txt_json_writer_member_integer(json, df_cs("rows"), (int64_t)total_rows);
			txt_json_writer_member_integer(json, df_cs("matching"), (int64_t)match_count);
			txt_json_writer_member_integer(json, df_cs("offset"), (int64_t)first);
			txt_json_writer_member_boolean(json, df_cs("more"), last < match_count);
			txt_json_writer_key(json, df_cs("items"));
			txt_json_writer_array(json);
			for (size_t i = first; i < last; ++i)
			{
				const size_t ri = row_indices[i];
				dd_string cells[16];
				const size_t ncells = extract_row_cells(snapshot, &nodes, ri, col_names, col_count, cells, 16);
				txt_json_writer_array(json);
				ld_string_buf_add(&result->text, df_cs("\n  "));
				for (size_t ci = 0; ci < ncells; ++ci)
				{
					txt_json_writer_text(json, cells[ci]);
					if (ci > 0)
					{
						ld_string_buf_add(&result->text, df_cs(" | "));
					}
					ld_string_buf_add(&result->text, cells[ci]);
				}
				txt_json_writer_end_array(json);
			}
			txt_json_writer_end_array(json);
			txt_json_writer_end_object(json);
		}
	}
	if (pack.allocated && snapshot != NULL)
	{
		dd_block_free(&snapshot->block, df_alloc());
	}

	txt_json_writer_end_object(json);
}

static void tool_task_state(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	double off_val = 0.0;
	double lim_val = 20.0;
	(void)ui_agent_arg_number(call, df_cs("offset"), &off_val);
	(void)ui_agent_arg_number(call, df_cs("limit"), &lim_val);
	const df_rows_wanted wanted = {
		.contains = ui_agent_arg_text(call, df_cs("contains"), df_string_empty()),
		.column = ui_agent_arg_text(call, df_cs("column"), df_string_empty()),
		.offset = off_val > 0.0 ? (size_t)off_val : 0,
		.limit = (size_t)df_clamp_i32((int32_t)lim_val, 0, 1000),
	};
	write_task_snapshot(ui_agent_call_result(call), &wanted);
}

typedef struct df_task_set_wait
{
	ui_agent_call* call;
	char fields_json[16384];
	size_t fields_len;
	bool has_fields;
	bool checks_changed;
} df_task_set_wait;

static bool task_set_ready(void* ctx)
{
	(void)ctx;
	return df_mcp_window_caught_up();
}

static void task_set_final_answer(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	df_task_set_wait* w = ctx;
	dd_free(df_alloc(), w, sizeof *w);
	const df_rows_wanted wanted = {.limit = 10};
	write_task_snapshot(result, &wanted);
}

static void apply_task_fields(df_task_set_wait* w, ui_agent_result* result, bool* ok)
{
	*ok = true;
	if (!w->has_fields)
	{
		return;
	}
	dd_arena* scratch = df_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_pack jpack = dd_pack_alloc(df_alloc());
	const txt_json* jdoc = NULL;
	dd_error err = {0};
	if (txt_json_parse(dd_string_make((const uint8_t*)w->fields_json, w->fields_len), scratch, &jpack, &jdoc, &err) !=
	        DD_OK ||
	    jdoc == NULL || txt_json_kind_of(jdoc, txt_json_root(jdoc)) != TXT_JSON_OBJECT)
	{
		dd_arena_restore(scratch, mark);
		ui_agent_result_fail(result, df_cs("fields must be a JSON object"));
		*ok = false;
		return;
	}

	ui_window* window = df_frame_window();
	dd_pack spack = dd_pack_alloc(df_alloc());
	const ui_snapshot* snapshot = NULL;
	if (window == NULL || ui_window_snapshot(window, &spack, &snapshot) != DD_OK || snapshot == NULL)
	{
		if (jpack.allocated)
		{
			dd_block_free(&jdoc->block, df_alloc());
		}
		dd_arena_restore(scratch, mark);
		ui_agent_result_fail(result, df_cs("Could not read window snapshot"));
		*ok = false;
		return;
	}

	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
	const txt_json_node root = txt_json_root(jdoc);
	const size_t mcount = txt_json_member_count(jdoc, root);
	for (size_t i = 0; i < mcount; ++i)
	{
		const dd_string key = txt_json_member_key(jdoc, root, i);
		const txt_json_node val_node = txt_json_member_value(jdoc, root, i);
		if (txt_json_kind_of(jdoc, val_node) != TXT_JSON_STRING)
		{
			continue;
		}
		const dd_string val = txt_json_string(jdoc, val_node);
		bool found = false;
		for (size_t ni = 0; ni < nodes.len; ++ni)
		{
			const ui_snapshot_node* n = &nodes.p[ni];
			if (n->role == UI_ROLE_EDIT || n->role == UI_ROLE_COMBO_BOX || n->role == UI_ROLE_SPIN_BOX)
			{
				dd_string fname = ui_snapshot_string(snapshot, n->name);
				if (fname.len == 0)
				{
					for (size_t k = ni; k > 0; --k)
					{
						const ui_snapshot_node* prev = &nodes.p[k - 1];
						if (prev->view != n->view)
						{
							break;
						}
						if (prev->role == UI_ROLE_TEXT || prev->role == UI_ROLE_HEADING ||
						    prev->role == UI_ROLE_CHECK_BOX)
						{
							const dd_string pt = ui_snapshot_string(snapshot,
							                                        prev->name.len != 0 ? prev->name : prev->text);
							if (pt.len != 0)
							{
								fname = pt;
								break;
							}
						}
					}
				}
				dd_string fname_trimmed = fname;
				while (fname_trimmed.len > 0 &&
				       (fname_trimmed.p[fname_trimmed.len - 1] == ':' || fname_trimmed.p[fname_trimmed.len - 1] == '.'))
				{
					fname_trimmed.len -= 1;
				}
				if (txt_icmp(fname, key) == 0 || txt_icmp(fname_trimmed, key) == 0)
				{
					found = true;
					ui_action act;
					memset(&act, 0, sizeof act);
					act.kind = UI_DO_SET_TEXT;
					act.via = UI_VIA_AGENT;
					act.view = n->view;
					act.id = n->id;
					act.text = val;
					const dd_status as = ui_window_act(window, &act);
					if (as != DD_OK)
					{
						ui_agent_result_fail(result, dd_status_name(as));
						*ok = false;
					}
					break;
				}
			}
		}
		if (!found)
		{
			ui_agent_result_fail(result, df_cs("Nothing was changed: field not found in task panel"));
			*ok = false;
			break;
		}
		if (!*ok)
		{
			break;
		}
	}

	if (spack.allocated)
	{
		dd_block_free(&snapshot->block, df_alloc());
	}
	if (jpack.allocated)
	{
		dd_block_free(&jdoc->block, df_alloc());
	}
	dd_arena_restore(scratch, mark);
}

static void task_set_after_checks(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	df_task_set_wait* w = ctx;
	if (df_dialog_is_open() || !is_task_view(df_view_state_instance()->view_mode))
	{
		dd_free(df_alloc(), w, sizeof *w);
		ui_agent_result_fail(
			result,
			df_cs(
				"The check boxes were set, but the panel was gone before any field was filled: ui_state shows what is in front"));
		return;
	}
	bool ok = true;
	apply_task_fields(w, result, &ok);
	dd_free(df_alloc(), w, sizeof *w);
	if (ok)
	{
		const df_rows_wanted wanted = {.limit = 10};
		write_task_snapshot(result, &wanted);
	}
}

static void tool_task_set(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const df_view_type mode = df_view_state_instance()->view_mode;
	if (!is_task_view(mode))
	{
		ui_agent_result_fail(result, df_cs("The window does not show a task view"));
		return;
	}
	if (df_mcp_refused_while_modal(call))
	{
		return;
	}
	if (df_frame_view_ops(mode) != NULL && df_frame_view_ops(mode)->progress != NULL &&
	    df_frame_view_ops(mode)->progress(df_view_state_instance()).shown)
	{
		ui_agent_result_fail(
			result,
			df_cs("The task is running, and its panel takes no input until it ends: wait_until_idle waits for it"));
		return;
	}

	const dd_string checks_json = ui_agent_arg_json(call, df_cs("checks"));
	const dd_string fields_json = ui_agent_arg_json(call, df_cs("fields"));
	if (checks_json.len == 0 && fields_json.len == 0)
	{
		ui_agent_result_fail(result, df_cs("Say what to set: check boxes, fields or both"));
		return;
	}

	df_task_set_wait* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	w->call = call;
	if (fields_json.len > 0)
	{
		const dd_string copied = df_text_copy(dd_slice_of((uint8_t*)w->fields_json, sizeof w->fields_json),
		                                      fields_json);
		w->fields_len = copied.len;
		w->has_fields = true;
	}

	if (checks_json.len > 0)
	{
		dd_arena* scratch = df_mcp_scratch();
		const dd_arena_mark mark = dd_arena_save(scratch);
		dd_pack jpack = dd_pack_alloc(df_alloc());
		const txt_json* jdoc = NULL;
		dd_error err = {0};
		if (txt_json_parse(checks_json, scratch, &jpack, &jdoc, &err) != DD_OK || jdoc == NULL ||
		    txt_json_kind_of(jdoc, txt_json_root(jdoc)) != TXT_JSON_OBJECT)
		{
			dd_arena_restore(scratch, mark);
			dd_free(df_alloc(), w, sizeof *w);
			ui_agent_result_fail(result, df_cs("checks must be a JSON object"));
			return;
		}
		ui_window* window = df_frame_window();
		dd_pack spack = dd_pack_alloc(df_alloc());
		const ui_snapshot* snapshot = NULL;
		if (window != NULL && ui_window_snapshot(window, &spack, &snapshot) == DD_OK && snapshot != NULL)
		{
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
			const txt_json_node root = txt_json_root(jdoc);
			const size_t mcount = txt_json_member_count(jdoc, root);
			for (size_t i = 0; i < mcount; ++i)
			{
				const dd_string key = txt_json_member_key(jdoc, root, i);
				const txt_json_kind vk = txt_json_kind_of(jdoc, txt_json_member_value(jdoc, root, i));
				const bool want = vk == TXT_JSON_TRUE;
				for (size_t ni = 0; ni < nodes.len; ++ni)
				{
					const ui_snapshot_node* n = &nodes.p[ni];
					if (n->role == UI_ROLE_CHECK_BOX || n->role == UI_ROLE_RADIO || n->role == UI_ROLE_SWITCH)
					{
						if (txt_icmp(ui_snapshot_string(snapshot, n->name), key) == 0)
						{
							const bool cur = (n->state & UI_STATE_CHECKED) != 0;
							/* A UI_RADIO's choice is selected by its key, and goes off only when another is chosen. */
							const bool choice = (n->actions & UI_CAN_TOGGLE) == 0;
							if (cur != want && (want || !choice))
							{
								ui_action act;
								memset(&act, 0, sizeof act);
								act.kind = choice ? UI_DO_SELECT : UI_DO_TOGGLE;
								act.via = UI_VIA_AGENT;
								act.view = n->view;
								act.id = n->id;
								act.key = n->key;
								act.number = want ? 1.0 : 0.0;
								(void)ui_window_act(window, &act);
								w->checks_changed = true;
							}
							break;
						}
					}
				}
			}
		}
		if (spack.allocated && snapshot != NULL)
		{
			dd_block_free(&snapshot->block, df_alloc());
		}
		if (jpack.allocated)
		{
			dd_block_free(&jdoc->block, df_alloc());
		}
		dd_arena_restore(scratch, mark);
	}

	if (w->checks_changed && w->has_fields)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
		ui_agent_call_answer_when(call, task_set_ready, NULL, DF_CAUGHT_UP_QUIET_MS, DF_CAUGHT_UP_TIMEOUT_MS, false,
		                          task_set_after_checks, w);
		return;
	}

	bool ok = true;
	apply_task_fields(w, result, &ok);
	if (!ok)
	{
		dd_free(df_alloc(), w, sizeof *w);
		return;
	}
	ui_agent_call_answer_when(call, task_set_ready, NULL, DF_CAUGHT_UP_QUIET_MS, DF_CAUGHT_UP_TIMEOUT_MS, false,
	                          task_set_final_answer, w);
}

/* ---- Tutorials and ui_input ---------------------------------------------------------------------------------- */

typedef struct df_mcp_tutorial_ctx
{
	ui_agent* agent;
	ui_agent_job_id job;
	char said_buf[16384];
	ld_string_buf said;
} df_mcp_tutorial_ctx;

static dd_string tutorial_refusal_cb(void* ctx, df_command id, dd_slice_u8 out)
{
	const ui_agent* agent = ctx;
	const ui_agent_options* opts = ui_agent_get_options(agent);
	dd_string why = df_string_empty();
	const ui_agent_tier need = df_mcp_command_tier(id, &why);
	if (ui_agent_allows(&opts->allow, (uint32_t)need))
	{
		return df_string_empty();
	}
	const dd_string msg = why.len != 0 ? why : ui_agent_tier_name((uint32_t)need);
	return df_text_copy(out, msg);
}

static void tutorial_said_cb(void* ctx, dd_string line)
{
	df_mcp_tutorial_ctx* tc = ctx;
	if (tc->said.len > 0)
	{
		ld_string_buf_add(&tc->said, df_cs("\n"));
	}
	ld_string_buf_add(&tc->said, line);
	ui_agent_job_output(tc->agent, tc->job, line);
	ui_agent_job_progress(tc->agent, tc->job, -1.0, line);
}

/* A tutorial's whole answer: its outcome and the view as JSON; its summary, the view and what it said as text. */
static void write_tutorial_answer(ui_agent_result* res, const df_mcp_tutorial_ctx* tc,
                                  const df_tutorial_outcome* outcome)
{
	txt_json_writer* json = ui_agent_result_json(res);
	txt_json_writer_object(json);
	txt_json_writer_member_boolean(json, df_cs("ok"), outcome->ok);
	txt_json_writer_member_text(json, df_cs("summary"), df_cs(outcome->summary));
	txt_json_writer_member_integer(json, df_cs("missed"), (int64_t)outcome->missed);
	if (outcome->movie[0] != '\0')
	{
		txt_json_writer_member_text(json, df_cs("movie"), df_cs(outcome->movie));
	}
	if (outcome->markers[0] != '\0')
	{
		txt_json_writer_member_text(json, df_cs("markers"), df_cs(outcome->markers));
	}
	if (outcome->film_seconds > 0.0)
	{
		txt_json_writer_member_number(json, df_cs("film_seconds"), outcome->film_seconds);
	}
	txt_json_writer_key(json, df_cs("beats"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < outcome->beats.count; ++i)
	{
		const df_tutorial_beat_time* b = (const df_tutorial_beat_time*)df_array_at(&outcome->beats, i);
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, df_cs("id"), df_cs(b->id));
		txt_json_writer_member_number(json, df_cs("at_s"), b->seconds);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	ui_agent_out out = {.json = json, .text = NULL};
	df_mcp_write_view(&out, 0);
	txt_json_writer_end_object(json);

	ld_string_buf_add(&res->text, df_cs(outcome->summary));
	ld_string_buf_add(&res->text, df_cs("\n"));
	uint8_t vbuf[2048];
	ld_string_buf_add(&res->text, df_mcp_view_text(dd_slice_of(vbuf, sizeof vbuf), 0));
	if (tc->said.len > 0)
	{
		ld_string_buf_add(&res->text, df_cs("\n\n"));
		ld_string_buf_add(&res->text, ld_string_buf_text(&tc->said));
	}
}

static void tutorial_finished_cb(void* ctx, const df_tutorial_outcome* outcome)
{
	df_mcp_tutorial_ctx* tc = ctx;
	if (!ui_agent_job_is_done(tc->agent, tc->job))
	{
		dd_arena* scratch = df_mcp_scratch();
		const dd_arena_mark mark = dd_arena_save(scratch);
		uint8_t* tbuf = dd_arena_alloc_uninit(scratch, 32768, 1);
		uint8_t* jbuf = dd_arena_alloc_uninit(scratch, 65536, 1);
		uint8_t summary_buf[DF_LINE_CAP];
		uint8_t no_json[16];
		ui_agent_result res;
		if (tbuf != NULL && jbuf != NULL)
		{
			ui_agent_result_init(&res, dd_slice_of(tbuf, 32768), dd_slice_of(jbuf, 65536));
			res.is_error = !outcome->ok;
			write_tutorial_answer(&res, tc, outcome);
		}
		else
		{
			/* Short of memory, the job still answers, with its summary alone. */
			ui_agent_result_init(&res, dd_slice_of(summary_buf, sizeof summary_buf),
			                     dd_slice_of(no_json, sizeof no_json));
			res.is_error = !outcome->ok;
			ld_string_buf_add(&res.text, df_cs(outcome->summary));
		}
		ui_agent_job_complete(tc->agent, tc->job, &res);
		dd_arena_restore(scratch, mark);
	}
	dd_free(df_alloc(), tc, sizeof *tc);
}

static void tutorial_cancel_cb(void* ctx)
{
	(void)ctx;
	df_tutorial_cancel();
}

static void start_tutorial_play(ui_agent_call* call, dd_string tool, const df_tutorial_options* opts,
                                bool interruptible)
{
	ui_agent* agent = ui_agent_call_agent(call);
	df_mcp_tutorial_ctx* tc = dd_alloc(df_alloc(), sizeof *tc);
	if (tc == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(tc, 0, sizeof *tc);
	const ui_agent_job_id job = ui_agent_job_start(agent, tool);
	if (job == 0)
	{
		dd_free(df_alloc(), tc, sizeof *tc);
		ui_agent_result_fail(ui_agent_call_result(call), df_cs("Too many jobs are running"));
		return;
	}
	tc->agent = agent;
	tc->job = job;
	tc->said = ld_string_buf_make(dd_slice_of((uint8_t*)tc->said_buf, sizeof tc->said_buf));

	df_tutorial_options copy = *opts;
	copy.refusal = tutorial_refusal_cb;
	copy.refusal_ctx = agent;
	copy.said = tutorial_said_cb;
	copy.said_ctx = tc;
	copy.finished = tutorial_finished_cb;
	copy.finished_ctx = tc;

	/* From here the player answers the job, and frees tc, through finished - but for one that could not be made. */
	ui_agent_job_on_cancel(agent, job, tutorial_cancel_cb, NULL);
	if (!df_tutorial_start(&copy))
	{
		uint8_t tbuf[64];
		uint8_t jbuf[16];
		ui_agent_result res;
		ui_agent_result_init(&res, dd_slice_of(tbuf, sizeof tbuf), dd_slice_of(jbuf, sizeof jbuf));
		ui_agent_result_fail(&res, dd_status_name(DD_NO_MEMORY));
		ui_agent_job_complete(agent, job, &res);
		dd_free(df_alloc(), tc, sizeof *tc);
	}
	ui_agent_call_wait(call, job, interruptible);
}

static void tool_ui_input(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (df_mcp_refused_while_modal(call))
	{
		return;
	}
	if (df_tutorial_is_running())
	{
		ui_agent_result_fail(ui_agent_call_result(call),
		                     df_cs("Steps are being acted out already: wait for their job, or job_cancel it"));
		return;
	}
	df_tutorial_options opts;
	memset(&opts, 0, sizeof opts);
	opts.text = ui_agent_arg_text(call, df_cs("steps"), df_string_empty());
	opts.steps_only = true;
	start_tutorial_play(call, df_cs("ui_input"), &opts, true);
}

static void tool_tutorial_run(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const ui_agent* agent = ui_agent_call_agent(call);
	const ui_agent_options* aopts = ui_agent_get_options(agent);
	if (!aopts->allow.write)
	{
		ui_agent_result_fail(
			result,
			df_cs(
				"tutorial_run acts on the window as a user would, which can change files: it needs -mcp-allow:write as well as capture"));
		return;
	}

	const dd_string script = ui_agent_arg_text(call, df_cs("script"), df_string_empty());
	const dd_string text = ui_agent_arg_text(call, df_cs("text"), df_string_empty());
	const dd_string record = ui_agent_arg_text(call, df_cs("record"), df_string_empty());

	if ((script.len == 0) == (text.len == 0))
	{
		ui_agent_result_fail(result, df_cs("Give the script's full path, or its text: one of them"));
		return;
	}
	if (script.len != 0 && !is_full_path(script))
	{
		ui_agent_result_fail(result, df_cs("Give the script's full path"));
		return;
	}
	if (record.len != 0)
	{
		if (!is_full_path(record))
		{
			ui_agent_result_fail(result, df_cs("Give the movie's full path"));
			return;
		}
		if (aopts->presence != UI_AGENT_PRESENCE_VISIBLE)
		{
			ui_agent_result_fail(
				result,
				df_cs(
					"A recording films the window as the screen shows it, so the window must be on the desktop: start the session with -mcp-ui:visible, or leave out record to rehearse"));
			return;
		}
	}
	if (df_frame_recording() != NULL && !df_screen_recording_is_finished(df_frame_recording()))
	{
		ui_agent_result_fail(result, df_cs("The window is being recorded already: record_stop ends that first"));
		return;
	}
	if (df_mcp_refused_while_modal(call))
	{
		return;
	}
	if (df_tutorial_is_running())
	{
		ui_agent_result_fail(result, df_cs("Steps are being acted out already: wait for their job, or job_cancel it"));
		return;
	}

	df_tutorial_options opts;
	memset(&opts, 0, sizeof opts);
	opts.script = script;
	opts.text = text;
	opts.record = record;
	start_tutorial_play(call, df_cs("tutorial_run"), &opts, false);
}

/* ---- Recording tools ----------------------------------------------------------------------------------------- */

static void tool_record_start(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const ui_agent_options* aopts = ui_agent_get_options(ui_agent_call_agent(call));
	if (aopts->presence != UI_AGENT_PRESENCE_VISIBLE)
	{
		ui_agent_result_fail(
			result,
			df_cs(
				"A recording films the window as the screen shows it, so the window must be on the desktop: start the session with -mcp-ui:visible"));
		return;
	}
	if (df_tutorial_is_running())
	{
		ui_agent_result_fail(result, df_cs("Steps are being acted out, and a tutorial records itself"));
		return;
	}
	const dd_string path = ui_agent_arg_text(call, df_cs("path"), df_string_empty());
	if (!is_full_path(path))
	{
		ui_agent_result_fail(result, df_cs("Give the movie's full path"));
		return;
	}
	if (!aopts->allow.write)
	{
		uint8_t mbuf[DF_PATH_CAP];
		const dd_string markers = df_screen_recording_markers_path(path, dd_slice_of(mbuf, sizeof mbuf));
		if (path_exists(path) || path_exists(markers))
		{
			ui_agent_result_fail(result, df_cs("File is there already, and replacing it needs -mcp-allow:write"));
			return;
		}
	}

	double seconds = 0.0;
	(void)ui_agent_arg_number(call, df_cs("seconds"), &seconds);

	df_screen_recording_request req;
	memset(&req, 0, sizeof req);
	req.window = DF_WINDOW_MAIN;
	req.path = path;
	req.seconds = seconds;
	req.draw_pointer = ui_agent_arg_flag(call, df_cs("pointer"), true);
	req.present_window = ui_agent_arg_flag(call, df_cs("present"), true);

	uint8_t err_buf[DF_LINE_CAP];
	const dd_string why = df_frame_start_recording(&req, dd_slice_of(err_buf, sizeof err_buf));
	if (why.len != 0)
	{
		/* Format "Not recording: <why>" into result directly. */
		ui_agent_result_fail(result, why);
		return;
	}
	ld_string_buf_add(&result->text, df_cs("Recording "));
	ld_string_buf_add(&result->text, path);
	ld_string_buf_add(&result->text, df_cs(": record_mark names a moment in it, record_stop ends it"));
}

static void tool_record_mark(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	df_screen_recording* rec = df_frame_recording();
	if (rec == NULL || df_screen_recording_is_finished(rec))
	{
		ui_agent_result_fail(result, df_cs("Nothing is being recorded"));
		return;
	}
	const dd_string name = ui_agent_arg_text(call, df_cs("name"), df_string_empty());
	df_screen_recording_mark(rec, name);
	char tbuf[64];
	const int tn = snprintf(tbuf, sizeof tbuf, " at %.2f s", df_screen_recording_elapsed(rec));
	ld_string_buf_add(&result->text, name);
	if (tn > 0)
	{
		ld_string_buf_add(&result->text, dd_string_make((const uint8_t*)tbuf, (size_t)tn));
	}
}

static void tool_record_stop(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	uint8_t sbuf[DF_MESSAGE_CAP];
	df_screen_recording* rec = df_frame_recording();
	if (rec != NULL)
	{
		const bool already_finished = df_screen_recording_is_finished(rec);
		const dd_string summary = df_frame_finish_recording(dd_slice_of(sbuf, sizeof sbuf));
		if (summary.len == 0)
		{
			ui_agent_result_fail(result, df_cs("Nothing is being recorded"));
			return;
		}
		if (already_finished)
		{
			ld_string_buf_add(&result->text, df_cs("It had ended already: "));
		}
		ld_string_buf_add(&result->text, summary);
	}
	else
	{
		ui_agent_result_fail(result, df_cs("Nothing is being recorded"));
	}
}

/* ---- debug_action (Debug builds only via df_debug_build()) --------------------------------------------------- */

static void ui_run_debug_action(dd_view_u8 payload)
{
	char action[DF_TASK_PAYLOAD + 1];
	const size_t n = payload.len < sizeof action - 1 ? payload.len : sizeof action - 1;
	if (n > 0)
	{
		memcpy(action, payload.p, n);
	}
	action[n] = '\0';
	df_frame_run_test_action(df_cs(action));
}

static void tool_debug_action(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	const dd_string action = ui_agent_arg_text(call, df_cs("action"), df_string_empty());
	ui_agent_result* result = ui_agent_call_result(call);
	/* The name travels as the post's payload, which holds DF_TASK_PAYLOAD bytes. */
	if (action.len > DF_TASK_PAYLOAD)
	{
		ui_agent_result_fail(result, df_cs("The action name is too long"));
		return;
	}
	const dd_status st = df_ui_post(ui_run_debug_action, dd_view_of(action.p, action.len));
	if (st != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(st));
		return;
	}
	ld_string_buf_add(&result->text, action);
	ld_string_buf_add(&result->text, df_cs(" is under way"));
}

/* ---- Snapshot-based UI state, controls, commands, menus, dialogs, coverage & window ------------------------- */

static uint32_t mcp_cmd_run_count[DF_COMMAND_COUNT];
static uint32_t mcp_cmd_menu_count[DF_COMMAND_COUNT];

static const ui_snapshot* take_main_snapshot(dd_pack* pack)
{
	ui_window* w = df_frame_window();
	if (w == NULL)
	{
		return NULL;
	}
	*pack = dd_pack_alloc(df_alloc());
	const ui_snapshot* snap = NULL;
	if (ui_window_snapshot(w, pack, &snap) != DD_OK)
	{
		return NULL;
	}
	return snap;
}

static void free_main_snapshot(const dd_pack* pack, const ui_snapshot* snap)
{
	if (pack->allocated && snap != NULL)
	{
		dd_block_free(&snap->block, df_alloc());
	}
}

static dd_string role_kind_name(uint32_t role)
{
	switch (role)
	{
	case UI_ROLE_BUTTON:
	case UI_ROLE_TOGGLE_BUTTON:
	case UI_ROLE_SPLIT_BUTTON:
	case UI_ROLE_MENU_BUTTON: return df_cs("button");
	case UI_ROLE_EDIT:
	case UI_ROLE_SPIN_BOX: return df_cs("edit");
	case UI_ROLE_CHECK_BOX:
	case UI_ROLE_SWITCH: return df_cs("check");
	case UI_ROLE_RADIO: return df_cs("radio");
	case UI_ROLE_SLIDER: return df_cs("slider");
	case UI_ROLE_COMBO_BOX: return df_cs("combo");
	case UI_ROLE_LINK: return df_cs("link");
	case UI_ROLE_MENU_ITEM: return df_cs("item");
	case UI_ROLE_TEXT:
	case UI_ROLE_HEADING: return df_cs("label");
	case UI_ROLE_LIST_ITEM:
	case UI_ROLE_ROW: return df_cs("row");
	case UI_ROLE_CANVAS: return df_cs("canvas");
	case UI_ROLE_TAB: return df_cs("tab");
	default: return df_cs("control");
	}
}

static bool is_interactive_role(uint32_t role)
{
	switch (role)
	{
	case UI_ROLE_BUTTON:
	case UI_ROLE_TOGGLE_BUTTON:
	case UI_ROLE_SPLIT_BUTTON:
	case UI_ROLE_MENU_BUTTON:
	case UI_ROLE_EDIT:
	case UI_ROLE_SPIN_BOX:
	case UI_ROLE_CHECK_BOX:
	case UI_ROLE_SWITCH:
	case UI_ROLE_RADIO:
	case UI_ROLE_SLIDER:
	case UI_ROLE_COMBO_BOX:
	case UI_ROLE_LINK:
	case UI_ROLE_MENU_ITEM:
	case UI_ROLE_TAB: return true;
	default: return false;
	}
}

static dd_string node_scope(const ui_snapshot* snap, const ui_snapshot_node_list* nodes, size_t idx)
{
	const ui_snapshot_node* n = &nodes->p[idx];
	if (n->surface > 0)
	{
		if (n->role == UI_ROLE_MENU_ITEM || n->role == UI_ROLE_MENU)
		{
			return df_cs("menu");
		}
		if ((n->state & UI_STATE_MODAL) != 0)
		{
			return df_cs("dialog");
		}
		uint32_t p = n->parent;
		while (p != UINT32_MAX && p < nodes->len)
		{
			if (nodes->p[p].role == UI_ROLE_MENU)
			{
				return df_cs("menu");
			}
			if ((nodes->p[p].state & UI_STATE_MODAL) != 0)
			{
				return df_cs("dialog");
			}
			p = nodes->p[p].parent;
		}
		return df_cs("popup");
	}
	uint32_t p = (uint32_t)idx;
	while (p != UINT32_MAX && p < nodes->len)
	{
		if (nodes->p[p].role == UI_ROLE_PANE)
		{
			const dd_string vname = ui_snapshot_string(snap, nodes->p[p].name);
			if (vname.len > 0)
			{
				if (dd_string_eq(vname, df_cs("title")) || dd_string_eq(vname, df_cs("status")) ||
				    dd_string_eq(vname, df_cs("sidebar")))
				{
					return vname;
				}
				if (dd_string_eq(vname, df_cs("batch")) || dd_string_eq(vname, df_cs("sync")) ||
				    dd_string_eq(vname, df_cs("rename")) || dd_string_eq(vname, df_cs("import")) ||
				    dd_string_eq(vname, df_cs("locate")) || dd_string_eq(vname, df_cs("tags")) ||
				    dd_string_eq(vname, df_cs("edit")) || dd_string_eq(vname, df_cs("movie")) ||
				    dd_string_eq(vname, df_cs("options")) || dd_string_eq(vname, df_cs("faces_panel")))
				{
					return df_cs("panel");
				}
				return df_cs("view");
			}
		}
		p = nodes->p[p].parent;
	}
	return df_cs("view");
}

static bool control_is_emitted(const ui_snapshot* snap, const ui_snapshot_node_list* nodes, size_t idx)
{
	const ui_snapshot_node* n = &nodes->p[idx];
	const dd_string scope = node_scope(snap, nodes, idx);
	const dd_string name = ui_snapshot_string(snap, n->name);
	const bool sidebar_part = dd_string_eq(scope, df_cs("sidebar")) && name.len > 0 &&
	                          (n->role == UI_ROLE_LIST_ITEM ||
	                           (n->role == UI_ROLE_CANVAS && (n->actions & UI_CAN_PRESS) != 0));
	if (!is_interactive_role(n->role) && !sidebar_part)
	{
		return false;
	}
	const bool scrolled_away = (n->state & UI_STATE_OFFSCREEN) != 0;
	return scrolled_away || (n->width > 0 && n->height > 0);
}

static dd_string build_control_id_with_key(const ui_snapshot* snap, const ui_snapshot_node_list* nodes, size_t idx,
                                           bool disambiguate, dd_slice_u8 buf)
{
	const ui_snapshot_node* n = &nodes->p[idx];
	const dd_string scope = node_scope(snap, nodes, idx);
	const dd_string kind = role_kind_name(n->role);
	dd_string name = ui_snapshot_string(snap, n->name);
	if (name.len == 0 && n->command != 0)
	{
		name = df_command_text((df_command)n->command);
		if (name.len == 0)
		{
			name = df_command_name((df_command)n->command);
		}
	}
	if (dd_string_eq(scope, df_cs("title")) && n->role == UI_ROLE_EDIT && n->id == DF_TITLE_ADDRESS)
	{
		name = df_cs("address");
	}
	ld_string_buf sb = ld_string_buf_make(buf);
	ld_string_buf_add(&sb, scope);
	ld_string_buf_add(&sb, df_cs("/"));
	if (kind.p != NULL)
	{
		ld_string_buf_add(&sb, kind);
	}
	const bool section_key = (n->role == UI_ROLE_BUTTON || n->role == UI_ROLE_LINK) && n->parent < nodes->len &&
	                         nodes->p[n->parent].role == UI_ROLE_SECTION && n->key != 0;
	if (section_key)
	{
		ld_string_buf_add(&sb, df_cs("/"));
		ld_string_buf_add_u64(&sb, n->key);
	}
	else if (disambiguate)
	{
		ld_string_buf_add(&sb, df_cs("/"));
		if (n->key != 0)
		{
			ld_string_buf_add_u64(&sb, n->key);
		}
		else if (n->id != 0)
		{
			ld_string_buf_add_u64(&sb, n->id);
		}
		else
		{
			ld_string_buf_add_u64(&sb, (uint64_t)idx);
		}
	}
	if (name.len > 0)
	{
		ld_string_buf_add(&sb, df_cs("/"));
		ld_string_buf_add(&sb, name);
	}
	return ld_string_buf_text(&sb);
}

static dd_string build_control_id(const ui_snapshot* snap, const ui_snapshot_node_list* nodes, size_t idx,
                                  dd_slice_u8 buf)
{
	uint8_t base_buf[256];
	const dd_string base = build_control_id_with_key(snap, nodes, idx, false, dd_slice_of(base_buf, sizeof base_buf));
	bool duplicate = false;
	for (size_t j = 0; j < nodes->len; ++j)
	{
		if (j == idx || !control_is_emitted(snap, nodes, j))
		{
			continue;
		}
		uint8_t other_buf[256];
		const dd_string other = build_control_id_with_key(snap, nodes, j, false,
		                                                  dd_slice_of(other_buf, sizeof other_buf));
		if (dd_string_eq(base, other))
		{
			duplicate = true;
			break;
		}
	}
	if (!duplicate)
	{
		ld_string_buf sb = ld_string_buf_make(buf);
		ld_string_buf_add(&sb, base);
		return ld_string_buf_text(&sb);
	}
	return build_control_id_with_key(snap, nodes, idx, true, buf);
}

static void write_snapshot_dialogs_and_menu(txt_json_writer* jw, const ui_snapshot* snap, bool* has_popup_out)
{
	bool has_dialog = false;
	bool has_menu = false;
	const ui_snapshot_node_list nodes = snap != NULL ? ui_snapshot_nodes(snap) : (ui_snapshot_node_list){NULL, 0};

	txt_json_writer_key(jw, df_cs("dialogs"));
	txt_json_writer_array(jw);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		if ((n->state & UI_STATE_MODAL) != 0 && n->parent == UINT32_MAX)
		{
			has_dialog = true;
			txt_json_writer_object(jw);
			const dd_string dlg_title = ui_snapshot_string(snap, n->name);
			txt_json_writer_member_text(jw, df_cs("title"), dlg_title);
			dd_string dlg_body = df_string_empty();
			for (size_t j = i + 1; j < nodes.len && nodes.p[j].surface == n->surface; ++j)
			{
				if (nodes.p[j].role == UI_ROLE_DOCUMENT)
				{
					const dd_string t = ui_snapshot_string(snap, nodes.p[j].text);
					if (t.len > 0)
					{
						dlg_body = t;
						break;
					}
				}
				else if (nodes.p[j].role == UI_ROLE_TEXT && dlg_body.len == 0)
				{
					const dd_string t = ui_snapshot_string(snap, nodes.p[j].name);
					if (t.len > 0 && !dd_string_eq(t, dlg_title))
					{
						dlg_body = t;
					}
				}
			}
			if (dlg_body.len > 0)
			{
				txt_json_writer_member_text(jw, df_cs("text"), dlg_body);
			}
			txt_json_writer_key(jw, df_cs("buttons"));
			txt_json_writer_array(jw);
			for (size_t j = i + 1; j < nodes.len && nodes.p[j].surface == n->surface; ++j)
			{
				if (nodes.p[j].role == UI_ROLE_BUTTON)
				{
					txt_json_writer_text(jw, ui_snapshot_string(snap, nodes.p[j].name));
				}
			}
			txt_json_writer_end_array(jw);
			txt_json_writer_key(jw, df_cs("rows"));
			txt_json_writer_array(jw);
			for (size_t j = i + 1; j < nodes.len && nodes.p[j].surface == n->surface; ++j)
			{
				if (nodes.p[j].role == UI_ROLE_LIST_ITEM || nodes.p[j].role == UI_ROLE_ROW)
				{
					txt_json_writer_object(jw);
					txt_json_writer_member_text(jw, df_cs("text"), ui_snapshot_string(snap, nodes.p[j].name));
					txt_json_writer_member_boolean(jw, df_cs("selected"), (nodes.p[j].state & UI_STATE_SELECTED) != 0);
					txt_json_writer_end_object(jw);
				}
			}
			txt_json_writer_end_array(jw);
			txt_json_writer_end_object(jw);
		}
	}
	const pf_system_prompts_block* sys_prompts = NULL;
	if (pf_system_prompts(df_alloc(), &sys_prompts) == DD_OK && sys_prompts != NULL)
	{
		const size_t prompt_count = pf_system_prompts_count(sys_prompts);
		for (size_t i = 0; i < prompt_count; ++i)
		{
			has_dialog = true;
			txt_json_writer_object(jw);
			txt_json_writer_member_boolean(jw, df_cs("system"), true);
			txt_json_writer_member_text(jw, df_cs("title"), pf_system_prompt_title(sys_prompts, i));
			if (pf_system_prompt_text_count(sys_prompts, i) > 0)
			{
				txt_json_writer_member_text(jw, df_cs("text"), pf_system_prompt_text(sys_prompts, i, 0));
			}
			txt_json_writer_key(jw, df_cs("buttons"));
			txt_json_writer_array(jw);
			const size_t button_count = pf_system_prompt_button_count(sys_prompts, i);
			for (size_t b = 0; b < button_count; ++b)
			{
				txt_json_writer_text(jw, pf_system_prompt_button(sys_prompts, i, b));
			}
			txt_json_writer_end_array(jw);
			txt_json_writer_end_object(jw);
		}
		dd_block_free(&sys_prompts->header, df_alloc());
	}
	txt_json_writer_end_array(jw);

	for (size_t i = 0; i < nodes.len; ++i)
	{
		if (nodes.p[i].surface > 0 && nodes.p[i].role == UI_ROLE_MENU_ITEM)
		{
			has_menu = true;
			break;
		}
	}
	txt_json_writer_key(jw, df_cs("menu"));
	if (!has_menu)
	{
		txt_json_writer_null(jw);
	}
	else
	{
		txt_json_writer_object(jw);
		txt_json_writer_key(jw, df_cs("levels"));
		txt_json_writer_array(jw);
		txt_json_writer_object(jw);
		txt_json_writer_key(jw, df_cs("rows"));
		txt_json_writer_array(jw);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->surface > 0 && n->role == UI_ROLE_MENU_ITEM)
			{
				txt_json_writer_object(jw);
				txt_json_writer_member_text(jw, df_cs("text"), ui_snapshot_string(snap, n->name));
				if (n->command != 0)
				{
					txt_json_writer_member_text(jw, df_cs("command"), df_command_name((df_command)n->command));
				}
				txt_json_writer_member_boolean(jw, df_cs("enabled"), (n->state & UI_STATE_DISABLED) == 0);
				txt_json_writer_end_object(jw);
			}
		}
		txt_json_writer_end_array(jw);
		txt_json_writer_end_object(jw);
		txt_json_writer_end_array(jw);
		txt_json_writer_end_object(jw);
	}
	if (has_popup_out != NULL)
	{
		*has_popup_out = has_dialog || has_menu;
	}
}

static void write_ui_state_payload(ui_agent_result* result, size_t listed, bool* has_popup_out)
{
	txt_json_writer* jw = ui_agent_result_json(result);
	txt_json_writer_object(jw);
	ui_agent_out out = {.json = jw, .text = &result->text};
	df_mcp_write_view(&out, listed);

	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	write_snapshot_dialogs_and_menu(jw, snap, has_popup_out);
	free_main_snapshot(&pack, snap);
	txt_json_writer_end_object(jw);
}

static bool mcp_idle_ready(void* ctx)
{
	(void)ctx;
	if (df_dialog_is_open() || pf_system_prompt_shown(0))
	{
		return true;
	}
	const df_view_state* vs = df_view_state_instance();
	return !vs->has_unpublished_open && !df_mcp_busy_reasons(NULL, NULL);
}

static void mcp_idle_answer(void* ctx, bool ready, ui_agent_result* result)
{
	const uint64_t started_ms = (uint64_t)(uintptr_t)ctx;
	const double waited_s = started_ms > 0 ? (double)(df_now_ms() - started_ms) / 1000.0 : 0.0;
	const bool sys_dlg = pf_system_prompt_shown(0);
	const bool dlg = df_dialog_is_open() || sys_dlg;
	const bool is_idle = ready && !dlg;
	txt_json_writer* jw = ui_agent_result_json(result);
	txt_json_writer_object(jw);
	txt_json_writer_member_boolean(jw, df_cs("idle"), is_idle);
	txt_json_writer_member_number(jw, df_cs("waited_s"), round(waited_s * 1000.0) / 1000.0);
	txt_json_writer_key(jw, df_cs("busy"));
	txt_json_writer_array(jw);
	(void)df_mcp_busy_reasons(NULL, jw);
	if (sys_dlg) txt_json_writer_text(jw, df_cs("waiting on a dialog the system shows"));
	txt_json_writer_end_array(jw);

	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	write_snapshot_dialogs_and_menu(jw, snap, NULL);
	free_main_snapshot(&pack, snap);
	txt_json_writer_end_object(jw);

	ui_agent_result_say(result, is_idle ? df_cs("idle") : df_cs("busy"));
}

static void tool_wait_until_idle(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	double timeout_s = 50.0;
	double timeout_ms = 0.0;
	double quiet_ms = 50.0;
	if (ui_agent_arg_number(call, df_cs("timeout_s"), &timeout_s))
	{
		timeout_ms = df_clamp_f64(timeout_s, 0.0, 600.0) * 1000.0;
	}
	else if (ui_agent_arg_number(call, df_cs("timeout_ms"), &timeout_ms))
	{
		timeout_ms = df_clamp_f64(timeout_ms, 0.0, 600000.0);
	}
	else
	{
		timeout_ms = 50000.0;
	}
	if (ui_agent_arg_number(call, df_cs("quiet_ms"), &quiet_ms))
	{
		quiet_ms = df_clamp_f64(quiet_ms, 0.0, 60000.0);
	}
	ui_agent_call_answer_when(call, mcp_idle_ready, NULL, (uint32_t)quiet_ms, (uint32_t)timeout_ms, true,
	                          mcp_idle_answer, (void*)(uintptr_t)df_now_ms());
}

static void tool_ui_state(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	double list_val = 20.0;
	(void)ui_agent_arg_number(call, df_cs("list"), &list_val);
	const size_t listed = (size_t)df_clamp_f64(list_val, 0.0, 500.0);
	write_ui_state_payload(ui_agent_call_result(call), listed, NULL);
}

static void tool_ui_controls(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	const dd_string scope_filter = ui_agent_arg_text(call, df_cs("scope"), df_string_empty());
	const dd_string contains_filter = ui_agent_arg_text(call, df_cs("contains"), df_string_empty());
	double limit_val = 0.0;
	const bool has_limit = ui_agent_arg_number(call, df_cs("limit"), &limit_val) && limit_val > 0.0;
	const size_t limit = has_limit ? (size_t)limit_val : SIZE_MAX;
	size_t emitted = 0;
	ui_agent_result* result = ui_agent_call_result(call);
	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	if (snap == NULL)
	{
		ui_agent_result_fail(result, df_cs("Could not snapshot window"));
		return;
	}
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	txt_json_writer* jw = ui_agent_result_json(result);
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, df_cs("controls"));
	txt_json_writer_array(jw);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		const dd_string scope = node_scope(snap, &nodes, i);
		const dd_string name = ui_snapshot_string(snap, n->name);
		const bool sidebar_part = dd_string_eq(scope, df_cs("sidebar")) && name.len > 0 &&
		                          (n->role == UI_ROLE_LIST_ITEM ||
		                           (n->role == UI_ROLE_CANVAS && (n->actions & UI_CAN_PRESS) != 0));
		if (!is_interactive_role(n->role) && !sidebar_part)
		{
			continue;
		}
		const bool scrolled_away = (n->state & UI_STATE_OFFSCREEN) != 0;
		if (!scrolled_away && (n->width <= 0 || n->height <= 0))
		{
			continue;
		}
		if (scope_filter.len > 0 && !dd_string_eq(scope, scope_filter))
		{
			continue;
		}
		if (emitted >= limit)
		{
			break;
		}
		uint8_t id_buf[256];
		const dd_string cid = build_control_id(snap, &nodes, i, dd_slice_of(id_buf, sizeof id_buf));
		const dd_string kind = role_kind_name(n->role);
		const dd_string text = ui_snapshot_string(snap, n->text);
		const dd_string cmd_name = n->command != 0 ? df_command_name((df_command)n->command) : df_string_empty();
		if (contains_filter.len > 0)
		{
			size_t at = 0;
			if (!txt_ifind(cid, contains_filter, &at) && !txt_ifind(name, contains_filter, &at) &&
			    !txt_ifind(text, contains_filter, &at) && !txt_ifind(cmd_name, contains_filter, &at))
			{
				continue;
			}
		}

		txt_json_writer_object(jw);
		txt_json_writer_member_text(jw, df_cs("id"), cid);
		txt_json_writer_member_text(jw, df_cs("scope"), scope);
		txt_json_writer_member_text(jw, df_cs("kind"), kind);
		txt_json_writer_member_text(jw, df_cs("label"), name);
		if (text.len > 0) txt_json_writer_member_text(jw, df_cs("text"), text);
		if (dd_string_eq(scope, df_cs("title")))
		{
			if (n->id == DF_TITLE_MENU)
			{
				txt_json_writer_member_text(jw, df_cs("command"), df_cs("menu_main"));
			}
			else if (n->id == DF_TITLE_MINIMISE)
			{
				txt_json_writer_member_text(jw, df_cs("command"), df_cs("view_minimize"));
			}
			else if (n->id == DF_TITLE_MAXIMISE)
			{
				pf_window_info info;
				const bool maximised = pf_window_get(DF_WINDOW_MAIN, &info) == DD_OK && info.maximised;
				txt_json_writer_member_text(jw, df_cs("command"), df_cs(maximised ? "view_restore" : "view_maximize"));
			}
			else if (n->id == DF_TITLE_CLOSE)
			{
				txt_json_writer_member_text(jw, df_cs("command"), df_cs("exit"));
			}
			else if (n->command != 0)
			{
				txt_json_writer_member_text(jw, df_cs("command"), df_command_name((df_command)n->command));
			}
		}
		else if (n->command != 0)
		{
			txt_json_writer_member_text(jw, df_cs("command"), df_command_name((df_command)n->command));
		}
		txt_json_writer_member_boolean(jw, df_cs("enabled"), (n->state & UI_STATE_DISABLED) == 0);
		if (sidebar_part && n->role == UI_ROLE_LIST_ITEM)
		{
			txt_json_writer_member_boolean(jw, df_cs("selected"), (n->state & UI_STATE_SELECTED) != 0);
		}
		if ((n->state & UI_STATE_CHECKABLE) != 0)
		{
			txt_json_writer_member_boolean(jw, df_cs("checked"), (n->state & UI_STATE_CHECKED) != 0);
		}
		if (scrolled_away)
		{
			txt_json_writer_member_boolean(jw, df_cs("scrolled_away"), true);
		}
		++emitted;
		txt_json_writer_key(jw, df_cs("bounds"));
		txt_json_writer_array(jw);
		txt_json_writer_integer(jw, n->x);
		txt_json_writer_integer(jw, n->y);
		txt_json_writer_integer(jw, n->width);
		txt_json_writer_integer(jw, n->height);
		txt_json_writer_end_array(jw);
		txt_json_writer_end_object(jw);
	}
	{
		const df_view_state* vs = df_view_state_instance();
		if (vs != NULL)
		{
			const dd_string vname = df_mcp_view_name(vs->view_mode);
			const df_view_ops* ops = df_frame_view_ops(vs->view_mode);
			const ui_view* cv = ops != NULL && ops->view != NULL ? ops->view() : NULL;
			if (cv != NULL && vname.len > 0 && emitted < limit &&
			    (scope_filter.len == 0 || dd_string_eq(scope_filter, df_cs("view"))))
			{
				char cid_buf[96];
				const int cn = snprintf(cid_buf, sizeof cid_buf, "view/content/%.*s", (int)vname.len,
				                        (const char*)vname.p);
				const dd_string cid = cn > 0 ? dd_string_make((const uint8_t*)cid_buf, (size_t)cn) : df_string_empty();
				bool match = cid.len > 0;
				if (match && contains_filter.len > 0)
				{
					size_t at = 0;
					match = txt_ifind(cid, contains_filter, &at) || txt_ifind(vname, contains_filter, &at);
				}
				if (match)
				{
					txt_json_writer_object(jw);
					txt_json_writer_member_text(jw, df_cs("id"), cid);
					txt_json_writer_member_text(jw, df_cs("scope"), df_cs("view"));
					txt_json_writer_member_text(jw, df_cs("kind"), df_cs("content"));
					txt_json_writer_member_text(jw, df_cs("label"), vname);
					txt_json_writer_member_boolean(jw, df_cs("enabled"), true);
					++emitted;
					txt_json_writer_key(jw, df_cs("bounds"));
					txt_json_writer_array(jw);
					txt_json_writer_integer(jw, (int64_t)cv->bounds.x);
					txt_json_writer_integer(jw, (int64_t)cv->bounds.y);
					txt_json_writer_integer(jw, (int64_t)cv->bounds.width);
					txt_json_writer_integer(jw, (int64_t)cv->bounds.height);
					txt_json_writer_end_array(jw);
					txt_json_writer_end_object(jw);
				}
			}
		}
		if (vs != NULL && vs->view_mode == DF_VIEW_TYPE_MEDIA && vs->display != NULL &&
		    df_display_state_is_one(vs->display))
		{
			const df_item* item = vs->display->item1_key != 0 ? df_listing_find(&vs->listing, vs->display->item1_key)
			                                                  : NULL;
			if (item != NULL && (scope_filter.len == 0 || dd_string_eq(scope_filter, df_cs("media"))))
			{
				ld_rectf mbounds = {0};
				ld_rectf pbounds = {0};
				df_media_view_stack_bounds_for_tests(&mbounds, &pbounds);
				const ld_rectf b = pbounds.width > 0.0f ? pbounds : mbounds;
				const int32_t bx = b.width > 0.0f ? (int32_t)b.x : 16;
				const int32_t by = b.height > 0.0f ? (int32_t)b.y : 16;
				const int32_t bw = b.width > 0.0f ? (int32_t)b.width : 120;
				const int32_t bh = b.height > 0.0f ? (int32_t)b.height : 24;
				const char* part_ids[2] = {"media/part/rating_control 1", "media/part/items_dates_control"};
				const char* part_labels[2] = {"rating_control 1", "items_dates_control"};
				const bool show_part[2] = {df_file_type_has_trait(item->ft, DF_FILE_TRAIT_EDIT), true};
				for (size_t pi = 0; pi < 2; ++pi)
				{
					if (!show_part[pi] || emitted >= limit)
					{
						continue;
					}
					const dd_string pid = df_cs(part_ids[pi]);
					const dd_string plab = df_cs(part_labels[pi]);
					if (contains_filter.len > 0)
					{
						size_t at = 0;
						if (!txt_ifind(pid, contains_filter, &at) && !txt_ifind(plab, contains_filter, &at))
						{
							continue;
						}
					}
					txt_json_writer_object(jw);
					txt_json_writer_member_text(jw, df_cs("id"), pid);
					txt_json_writer_member_text(jw, df_cs("scope"), df_cs("media"));
					txt_json_writer_member_text(jw, df_cs("kind"), df_cs("part"));
					txt_json_writer_member_text(jw, df_cs("label"), plab);
					txt_json_writer_member_boolean(jw, df_cs("enabled"), true);
					++emitted;
					txt_json_writer_key(jw, df_cs("bounds"));
					txt_json_writer_array(jw);
					txt_json_writer_integer(jw, bx);
					txt_json_writer_integer(jw, by);
					txt_json_writer_integer(jw, bw);
					txt_json_writer_integer(jw, bh);
					txt_json_writer_end_array(jw);
					txt_json_writer_end_object(jw);
				}
			}
		}
	}
	txt_json_writer_end_array(jw);
	txt_json_writer_end_object(jw);
	free_main_snapshot(&pack, snap);
}

static void tool_command_run(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const dd_string cmd_name = ui_agent_arg_text(call, df_cs("command"), df_string_empty());
	const df_command cmd = df_command_from_name(cmd_name);
	if (cmd == DF_CMD_NONE)
	{
		ui_agent_result_fail(result, df_cs("Unknown command"));
		return;
	}
	dd_string why = df_string_empty();
	const ui_agent_tier need = df_mcp_command_tier(cmd, &why);
	const ui_agent_options* opts = ui_agent_get_options(ui_agent_call_agent(call));
	if (!ui_agent_allows(&opts->allow, need))
	{
		const dd_string tier_name = ui_agent_tier_name(need);
		ld_string_buf_add(&result->text, cmd_name);
		ld_string_buf_add(&result->text, df_cs(" needs "));
		ld_string_buf_add(&result->text, tier_name);
		if (why.len > 0)
		{
			ld_string_buf_add(&result->text, df_cs(": "));
			ld_string_buf_add(&result->text, why);
		}
		ld_string_buf_add(&result->text, df_cs(" (-mcp-allow:"));
		ld_string_buf_add(&result->text, tier_name);
		ld_string_buf_add(&result->text, df_cs(")"));
		result->is_error = true;
		return;
	}
	df_commands_update_state();
	if (!df_command_enabled(cmd))
	{
		const dd_string reason = df_command_disabled_reason(cmd);
		ui_agent_result_fail(result, reason.len > 0 ? reason : df_cs("Command is disabled"));
		return;
	}
	if ((size_t)cmd < DF_COMMAND_COUNT)
	{
		mcp_cmd_run_count[cmd] += 1;
	}
	if (cmd == DF_CMD_MENU_MAIN)
	{
		(void)ui_menu_show(df_toolbar_title_view(), DF_MENU_MAIN, DF_TITLE_MENU, 0, (ld_pointf){0.0f, 40.0f});
	}
	else
	{
		(void)df_commands_run(cmd, 0);
	}
	df_commands_update_state();

	bool has_popup = false;
	txt_json_writer* jw = ui_agent_result_json(result);
	txt_json_writer_object(jw);
	ui_agent_out out = {.json = jw, .text = &result->text};
	df_mcp_write_view(&out, 20);
	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	write_snapshot_dialogs_and_menu(jw, snap, &has_popup);
	if (has_popup && snap != NULL)
	{
		const ui_snapshot_node_list snodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < snodes.len; ++i)
		{
			if ((snodes.p[i].state & UI_STATE_MODAL) != 0 && snodes.p[i].parent == UINT32_MAX)
			{
				const dd_string title = ui_snapshot_string(snap, snodes.p[i].name);
				if (title.len > 0)
				{
					ld_string_buf_add(&result->text, df_cs("\nDialog: "));
					ld_string_buf_add(&result->text, title);
				}
			}
		}
	}
	free_main_snapshot(&pack, snap);
	if (has_popup && (size_t)cmd < DF_COMMAND_COUNT)
	{
		mcp_cmd_menu_count[cmd] += 1;
	}
	txt_json_writer_member_text(jw, df_cs("state"), has_popup ? df_cs("waiting_for_dialog") : df_cs("done"));
	txt_json_writer_end_object(jw);
}

static void send_escape_key(void)
{
	ui_window* w = df_frame_window();
	if (w == NULL)
	{
		return;
	}
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_KEY_DOWN;
	in.via = (uint16_t)UI_VIA_AGENT;
	in.key = UI_KEY_ESCAPE;
	(void)ui_window_input(w, &in);
	in.kind = (uint16_t)UI_IN_KEY_UP;
	(void)ui_window_input(w, &in);
}

static void tool_menu_respond(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const bool cancel = ui_agent_arg_flag(call, df_cs("cancel"), false);
	if (cancel)
	{
		send_escape_key();
		write_ui_state_payload(result, 20, NULL);
		return;
	}
	const dd_string cmd_name = ui_agent_arg_text(call, df_cs("command"), df_string_empty());
	const dd_string row_name = ui_agent_arg_text(call, df_cs("row"), df_string_empty());
	ui_window* w = df_frame_window();
	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	bool acted = false;
	if (w != NULL && snap != NULL)
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->surface > 0 && n->role == UI_ROLE_MENU_ITEM)
			{
				const dd_string text = ui_snapshot_string(snap, n->name);
				const dd_string cname = n->command != 0 ? df_command_name((df_command)n->command) : df_string_empty();
				if ((cmd_name.len > 0 && dd_string_eq(cname, cmd_name)) ||
				    (row_name.len > 0 && txt_icmp(text, row_name) == 0))
				{
					ui_action act;
					memset(&act, 0, sizeof act);
					act.kind = UI_DO_PRESS;
					act.via = UI_VIA_AGENT;
					act.view = n->view;
					act.id = n->id;
					act.key = n->key;
					acted = ui_window_act(w, &act) == DD_OK;
					break;
				}
			}
		}
	}
	free_main_snapshot(&pack, snap);
	if (!acted)
	{
		ui_agent_result_fail(result, df_cs("No matching menu item"));
		return;
	}
	write_ui_state_payload(result, 20, NULL);
}

static bool sys_prompt_gone_ready(void* ctx)
{
	return !pf_system_prompt_shown((uint64_t)(uintptr_t)ctx);
}

static bool app_dialog_answered_ready(void* ctx)
{
	if (pf_system_prompt_shown(0))
	{
		return true;
	}
	if (!df_dialog_is_open())
	{
		return !df_frame_file_op_pending();
	}
	const uint64_t prev_gen = (uint64_t)(uintptr_t)ctx;
	return prev_gen != 0 && df_dialog_generation() != prev_gen;
}

static void dialog_respond_answer(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ctx;
	(void)ready;
	write_ui_state_payload(result, 20, NULL);
	if (df_dialog_is_open())
	{
		dd_pack pack = {0};
		const ui_snapshot* snap = take_main_snapshot(&pack);
		if (snap != NULL)
		{
			const ui_snapshot_node_list snodes = ui_snapshot_nodes(snap);
			for (size_t i = 0; i < snodes.len; ++i)
			{
				const ui_snapshot_node* n = &snodes.p[i];
				if ((n->state & UI_STATE_MODAL) != 0 && n->parent == UINT32_MAX)
				{
					const dd_string title = ui_snapshot_string(snap, n->name);
					if (title.len > 0)
					{
						ld_string_buf_add(&result->text, df_cs("\nDialog: "));
						ld_string_buf_add(&result->text, title);
					}
					for (size_t j = i + 1; j < snodes.len && snodes.p[j].surface == n->surface; ++j)
					{
						if (snodes.p[j].role == UI_ROLE_DOCUMENT)
						{
							const dd_string t = ui_snapshot_string(snap, snodes.p[j].text);
							if (t.len > 0)
							{
								ld_string_buf_add(&result->text, df_cs("\n"));
								ld_string_buf_add(&result->text, t);
							}
						}
						else if (snodes.p[j].role == UI_ROLE_TEXT)
						{
							const dd_string t = ui_snapshot_string(snap, snodes.p[j].name);
							if (t.len > 0 && !dd_string_eq(t, title))
							{
								ld_string_buf_add(&result->text, df_cs("\n"));
								ld_string_buf_add(&result->text, t);
							}
						}
					}
				}
			}
		}
		free_main_snapshot(&pack, snap);
	}
}

static void tool_dialog_respond(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const bool cancel = ui_agent_arg_flag(call, df_cs("cancel"), false);
	const dd_string btn_name = ui_agent_arg_text(call, df_cs("button"), df_string_empty());
	const dd_string choose_name = ui_agent_arg_text(call, df_cs("choose"), df_string_empty());
	const dd_string fields_json = ui_agent_arg_json(call, df_cs("fields"));
	const dd_string checks_json = ui_agent_arg_json(call, df_cs("checks"));
	const uint32_t timeout_ms = (uint32_t)(df_mcp_wait_seconds(call) * 1000.0);

	if (!df_dialog_is_open() && pf_system_prompt_shown(0))
	{
		const pf_system_prompts_block* sys_prompts = NULL;
		const size_t prompt_count = (pf_system_prompts(df_alloc(), &sys_prompts) == DD_OK && sys_prompts != NULL)
		                                ? pf_system_prompts_count(sys_prompts)
		                                : 0;
		if (prompt_count == 0)
		{
			if (sys_prompts != NULL)
			{
				dd_block_free(&sys_prompts->header, df_alloc());
			}
			ui_agent_result_fail(result, df_cs("No system dialog open"));
			return;
		}
		const size_t last = prompt_count - 1u;
		const uint64_t prompt_id = pf_system_prompt_id(sys_prompts, last);
		bool btn_ok = cancel || btn_name.len == 0;
		const size_t button_count = pf_system_prompt_button_count(sys_prompts, last);
		for (size_t bi = 0; bi < button_count && !btn_ok; ++bi)
		{
			if (txt_icmp(pf_system_prompt_button(sys_prompts, last, bi), btn_name) == 0)
			{
				btn_ok = true;
			}
		}
		dd_block_free(&sys_prompts->header, df_alloc());
		if (!btn_ok)
		{
			ui_agent_result_fail(result, df_cs("No matching dialog button"));
			return;
		}
		(void)pf_answer_system_prompt(prompt_id, cancel ? df_string_empty() : btn_name);
		ui_agent_call_answer_when(call, sys_prompt_gone_ready, (void*)(uintptr_t)prompt_id, 200, timeout_ms, false,
		                          dialog_respond_answer, NULL);
		return;
	}

	const uint64_t prev_gen = df_dialog_generation();
	if (cancel)
	{
		send_escape_key();
		ui_agent_call_answer_when(call, app_dialog_answered_ready, (void*)(uintptr_t)prev_gen, 200, timeout_ms, false,
		                          dialog_respond_answer, NULL);
		return;
	}
	ui_window* w = df_frame_window();
	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	bool acted = false;
	bool has_dialog = false;
	if (w != NULL && snap != NULL)
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		size_t dlg_idx = SIZE_MAX;
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if ((n->state & UI_STATE_MODAL) != 0 && n->parent == UINT32_MAX)
			{
				dlg_idx = i;
				has_dialog = true;
				break;
			}
		}
		if (has_dialog)
		{
			const uint32_t dlg_surface = nodes.p[dlg_idx].surface;
			const dd_string dlg_title = ui_snapshot_string(snap, nodes.p[dlg_idx].name);

			if (fields_json.len > 0)
			{
				dd_arena* scratch = df_mcp_scratch();
				const dd_arena_mark mark = dd_arena_save(scratch);
				dd_pack jpack = dd_pack_alloc(df_alloc());
				const txt_json* jdoc = NULL;
				dd_error err = {0};
				if (txt_json_parse(fields_json, scratch, &jpack, &jdoc, &err) == DD_OK && jdoc != NULL &&
				    txt_json_kind_of(jdoc, txt_json_root(jdoc)) == TXT_JSON_OBJECT)
				{
					const txt_json_node root = txt_json_root(jdoc);
					const size_t mcount = txt_json_member_count(jdoc, root);
					size_t edit_count = 0;
					size_t single_edit_idx = SIZE_MAX;
					for (size_t j = dlg_idx + 1; j < nodes.len && nodes.p[j].surface == dlg_surface; ++j)
					{
						if (nodes.p[j].role == UI_ROLE_EDIT || nodes.p[j].role == UI_ROLE_SPIN_BOX)
						{
							++edit_count;
							single_edit_idx = j;
						}
					}
					for (size_t fi = 0; fi < mcount; ++fi)
					{
						const dd_string key = txt_json_member_key(jdoc, root, fi);
						const txt_json_node val_node = txt_json_member_value(jdoc, root, fi);
						const dd_string val = txt_json_string(jdoc, val_node);
						size_t target_idx = SIZE_MAX;
						for (size_t j = dlg_idx + 1; j < nodes.len && nodes.p[j].surface == dlg_surface; ++j)
						{
							if (nodes.p[j].role == UI_ROLE_EDIT || nodes.p[j].role == UI_ROLE_SPIN_BOX)
							{
								if (txt_icmp(ui_snapshot_string(snap, nodes.p[j].name), key) == 0)
								{
									target_idx = j;
									break;
								}
							}
						}
						if (target_idx == SIZE_MAX && edit_count == 1 && txt_icmp(dlg_title, key) == 0)
						{
							target_idx = single_edit_idx;
						}
						if (target_idx != SIZE_MAX)
						{
							ui_action act;
							memset(&act, 0, sizeof act);
							act.kind = UI_DO_SET_TEXT;
							act.via = UI_VIA_AGENT;
							act.view = nodes.p[target_idx].view;
							act.id = nodes.p[target_idx].id;
							act.key = nodes.p[target_idx].key;
							act.text = val;
							if (ui_window_act(w, &act) == DD_OK)
							{
								acted = true;
							}
						}
					}
				}
				if (jpack.allocated && jdoc != NULL)
				{
					dd_block_free(&jdoc->block, df_alloc());
				}
				dd_arena_restore(scratch, mark);
			}

			if (checks_json.len > 0)
			{
				dd_arena* scratch = df_mcp_scratch();
				const dd_arena_mark mark = dd_arena_save(scratch);
				dd_pack jpack = dd_pack_alloc(df_alloc());
				const txt_json* jdoc = NULL;
				dd_error err = {0};
				if (txt_json_parse(checks_json, scratch, &jpack, &jdoc, &err) == DD_OK && jdoc != NULL &&
				    txt_json_kind_of(jdoc, txt_json_root(jdoc)) == TXT_JSON_OBJECT)
				{
					const txt_json_node root = txt_json_root(jdoc);
					const size_t mcount = txt_json_member_count(jdoc, root);
					for (size_t ci = 0; ci < mcount; ++ci)
					{
						const dd_string key = txt_json_member_key(jdoc, root, ci);
						const bool want = txt_json_kind_of(jdoc, txt_json_member_value(jdoc, root, ci)) ==
						                  TXT_JSON_TRUE;
						for (size_t j = dlg_idx + 1; j < nodes.len && nodes.p[j].surface == dlg_surface; ++j)
						{
							if (nodes.p[j].role == UI_ROLE_CHECK_BOX || nodes.p[j].role == UI_ROLE_SWITCH)
							{
								if (txt_icmp(ui_snapshot_string(snap, nodes.p[j].name), key) == 0)
								{
									ui_action act;
									memset(&act, 0, sizeof act);
									act.kind = UI_DO_TOGGLE;
									act.via = UI_VIA_AGENT;
									act.view = nodes.p[j].view;
									act.id = nodes.p[j].id;
									act.key = nodes.p[j].key;
									act.number = want ? 1.0 : 0.0;
									if (ui_window_act(w, &act) == DD_OK)
									{
										acted = true;
									}
									break;
								}
							}
						}
					}
				}
				if (jpack.allocated && jdoc != NULL)
				{
					dd_block_free(&jdoc->block, df_alloc());
				}
				dd_arena_restore(scratch, mark);
			}

			if (choose_name.len > 0)
			{
				for (size_t j = dlg_idx + 1; j < nodes.len && nodes.p[j].surface == dlg_surface; ++j)
				{
					if ((nodes.p[j].role == UI_ROLE_LIST_ITEM || nodes.p[j].role == UI_ROLE_ROW) &&
					    txt_icmp(ui_snapshot_string(snap, nodes.p[j].name), choose_name) == 0)
					{
						ui_action act;
						memset(&act, 0, sizeof act);
						act.kind = UI_DO_SELECT;
						act.via = UI_VIA_AGENT;
						act.view = nodes.p[j].view;
						act.id = nodes.p[j].id;
						act.key = nodes.p[j].key;
						if (ui_window_act(w, &act) == DD_OK)
						{
							acted = true;
							if (btn_name.len == 0)
							{
								act.kind = UI_DO_OPEN;
								(void)ui_window_act(w, &act);
							}
						}
						break;
					}
				}
			}

			if (btn_name.len > 0)
			{
				bool pressed_btn = false;
				for (size_t j = dlg_idx + 1; j < nodes.len && nodes.p[j].surface == dlg_surface; ++j)
				{
					if (nodes.p[j].role == UI_ROLE_BUTTON &&
					    txt_icmp(ui_snapshot_string(snap, nodes.p[j].name), btn_name) == 0)
					{
						ui_action act;
						memset(&act, 0, sizeof act);
						act.kind = UI_DO_PRESS;
						act.via = UI_VIA_AGENT;
						act.view = nodes.p[j].view;
						act.id = nodes.p[j].id;
						pressed_btn = ui_window_act(w, &act) == DD_OK;
						acted = acted || pressed_btn;
						break;
					}
				}
				if (!pressed_btn)
				{
					acted = false;
				}
			}
		}
	}
	free_main_snapshot(&pack, snap);
	if (!acted)
	{
		ui_agent_result_fail(result, df_cs("No matching dialog button"));
		return;
	}
	ui_agent_call_answer_when(call, app_dialog_answered_ready, (void*)(uintptr_t)prev_gen, 200, timeout_ms, false,
	                          dialog_respond_answer, NULL);
}

static uint32_t mcp_controls_used = 0;

static void tool_ui_act(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const dd_string target_id = ui_agent_arg_text(call, df_cs("id"), df_string_empty());
	const dd_string action_str = ui_agent_arg_text(call, df_cs("action"), df_cs("press"));
	const dd_string text = ui_agent_arg_text(call, df_cs("text"), df_string_empty());
	const dd_string key_str = ui_agent_arg_text(call, df_cs("key"), df_string_empty());
	double number = 0.0;
	const bool has_number = ui_agent_arg_number(call, df_cs("value"), &number);

	if (target_id.len > 13 && memcmp(target_id.p, "view/content/", 13) == 0)
	{
		const df_view_state* vs = df_view_state_instance();
		const dd_string vname = vs != NULL ? df_mcp_view_name(vs->view_mode) : df_string_empty();
		const dd_string want = dd_string_make(target_id.p + 13u, target_id.len - 13u);
		if (vname.len > 0 && dd_string_eq(want, vname))
		{
			df_frame_focus_view();
			if (dd_string_eq(action_str, df_cs("key")))
			{
				uint16_t k = 0;
				uint16_t mods = 0;
				if (!ui_agent_parse_key_chord(key_str, &k, &mods))
				{
					ui_agent_result_fail(result, dd_status_name(DD_INVALID_ARGUMENT));
					return;
				}
				pf_input in;
				memset(&in, 0, sizeof in);
				in.kind = PF_IN_KEY_DOWN;
				in.key = k;
				in.mods = mods;
				(void)pf_window_input(DF_WINDOW_MAIN, &in, NULL);
				in.kind = PF_IN_KEY_UP;
				(void)pf_window_input(DF_WINDOW_MAIN, &in, NULL);
			}
			mcp_controls_used += 1;
			write_ui_state_payload(result, 20, NULL);
			return;
		}
		ui_agent_result_fail(result, df_cs("Control not found"));
		return;
	}

	if (dd_string_eq(target_id, df_cs("media/part/rating_control 1")) ||
	    dd_string_eq(target_id, df_cs("media/part/items_dates_control")))
	{
		df_view_state* vs = df_view_state_instance();
		if (vs != NULL && vs->view_mode == DF_VIEW_TYPE_MEDIA && vs->display != NULL &&
		    df_display_state_is_one(vs->display))
		{
			if (dd_string_eq(target_id, df_cs("media/part/rating_control 1")))
			{
				df_commands_update_state();
				if (df_command_enabled(DF_CMD_RATE_1))
				{
					(void)df_commands_run(DF_CMD_RATE_1, 0);
					mcp_controls_used += 1;
					write_ui_state_payload(result, 20, NULL);
					return;
				}
			}
			else
			{
				const df_item* item = vs->display->item1_key != 0
				                          ? df_listing_find(&vs->listing, vs->display->item1_key)
				                          : NULL;
				if (item != NULL)
				{
					const uint64_t ts = (uint64_t)(item->media_created != 0 ? item->media_created : item->modified);
					const txt_day day = txt_date_to_day((txt_date){ts});
					df_search link;
					df_search_init(&link);
					if (day.year != 0 && day.month != 0 && day.day != 0 &&
					    df_search_add_day(&link, day.day, day.month, day.year, DF_DATE_PARTS_CREATED) == DD_OK)
					{
						df_view_state_open(vs, &link, (dd_view_string){NULL, 0});
						mcp_controls_used += 1;
						write_ui_state_payload(result, 20, NULL);
						return;
					}
				}
			}
		}
		ui_agent_result_fail(result, df_cs("Control not found"));
		return;
	}

	ui_window* w = df_frame_window();
	dd_pack pack = {0};
	const ui_snapshot* snap = take_main_snapshot(&pack);
	bool found = false;
	dd_status st = DD_NOT_FOUND;
	if (w != NULL && snap != NULL)
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		size_t match_idx = nodes.len;
		for (size_t i = 0; i < nodes.len; ++i)
		{
			if (!control_is_emitted(snap, &nodes, i))
			{
				continue;
			}
			uint8_t id_buf[256];
			const dd_string cid = build_control_id(snap, &nodes, i, dd_slice_of(id_buf, sizeof id_buf));
			if (dd_string_eq(cid, target_id))
			{
				match_idx = i;
				break;
			}
		}
		if (match_idx == nodes.len)
		{
			for (size_t i = 0; i < nodes.len; ++i)
			{
				if (!control_is_emitted(snap, &nodes, i))
				{
					continue;
				}
				uint8_t id_buf[256];
				const dd_string base = build_control_id_with_key(snap, &nodes, i, false,
				                                                 dd_slice_of(id_buf, sizeof id_buf));
				if (dd_string_eq(base, target_id))
				{
					match_idx = i;
					break;
				}
			}
		}
		if (match_idx < nodes.len)
		{
			const ui_snapshot_node* n = &nodes.p[match_idx];
			found = true;
			ui_action act;
			memset(&act, 0, sizeof act);
			act.via = UI_VIA_AGENT;
			act.view = n->view;
			act.id = n->id;
			act.key = n->key;
			if ((n->state & UI_STATE_OFFSCREEN) != 0)
			{
				ui_action scroll_act = act;
				scroll_act.kind = UI_DO_SCROLL;
				(void)ui_window_act(w, &scroll_act);
			}
			if (dd_string_eq(action_str, df_cs("set")) || dd_string_eq(action_str, df_cs("set_text")))
			{
				act.kind = UI_DO_SET_TEXT;
				act.text = text;
				st = ui_window_act(w, &act);
			}
			else if (dd_string_eq(action_str, df_cs("set_value")) && has_number)
			{
				act.kind = UI_DO_SET_VALUE;
				act.number = number;
				st = ui_window_act(w, &act);
			}
			else if (dd_string_eq(action_str, df_cs("toggle")))
			{
				act.kind = UI_DO_TOGGLE;
				st = ui_window_act(w, &act);
			}
			else if (dd_string_eq(action_str, df_cs("type")))
			{
				act.kind = UI_DO_FOCUS;
				st = ui_window_act(w, &act);
				if (st == DD_OK && text.len > 0)
				{
					pf_input sel;
					memset(&sel, 0, sizeof sel);
					sel.kind = PF_IN_KEY_DOWN;
					sel.key = 'A';
					sel.mods = PF_MOD_CTRL;
					(void)pf_window_input(DF_WINDOW_MAIN, &sel, NULL);
					sel.kind = PF_IN_KEY_UP;
					(void)pf_window_input(DF_WINDOW_MAIN, &sel, NULL);
					pf_input in;
					memset(&in, 0, sizeof in);
					in.kind = PF_IN_TEXT;
					in.text = text;
					st = pf_window_input(DF_WINDOW_MAIN, &in, NULL);
				}
			}
			else if (dd_string_eq(action_str, df_cs("key")))
			{
				uint16_t k = 0;
				uint16_t mods = 0;
				if (!ui_agent_parse_key_chord(key_str, &k, &mods))
				{
					st = DD_INVALID_ARGUMENT;
				}
				else
				{
					act.kind = UI_DO_FOCUS;
					st = ui_window_act(w, &act);
					if (st == DD_OK)
					{
						pf_input in;
						memset(&in, 0, sizeof in);
						in.kind = PF_IN_KEY_DOWN;
						in.key = k;
						in.mods = mods;
						st = pf_window_input(DF_WINDOW_MAIN, &in, NULL);
						in.kind = PF_IN_KEY_UP;
						(void)pf_window_input(DF_WINDOW_MAIN, &in, NULL);
					}
				}
			}
			else
			{
				act.kind = n->role == UI_ROLE_LIST_ITEM && (n->actions & UI_CAN_SELECT) != 0 &&
				                   dd_string_eq(node_scope(snap, &nodes, match_idx), df_cs("sidebar"))
				               ? UI_DO_SELECT
				               : UI_DO_PRESS;
				st = ui_window_act(w, &act);
			}
		}
	}
	free_main_snapshot(&pack, snap);
	if (!found || st != DD_OK)
	{
		ui_agent_result_fail(result, found ? dd_status_name(st) : df_cs("Control not found"));
		return;
	}
	mcp_controls_used += 1;
	write_ui_state_payload(result, 20, NULL);
}

static void tool_coverage(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	txt_json_writer* jw = ui_agent_result_json(result);
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, df_cs("commands"));
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, df_cs("run"));
	txt_json_writer_array(jw);
	for (size_t i = 1; i < DF_COMMAND_COUNT; ++i)
	{
		if (mcp_cmd_run_count[i] > 0 || mcp_cmd_menu_count[i] > 0)
		{
			txt_json_writer_object(jw);
			txt_json_writer_member_text(jw, df_cs("name"), df_command_name((df_command)i));
			txt_json_writer_member_integer(jw, df_cs("count"), (int64_t)mcp_cmd_run_count[i]);
			txt_json_writer_member_integer(jw, df_cs("menus"), (int64_t)mcp_cmd_menu_count[i]);
			txt_json_writer_end_object(jw);
		}
	}
	txt_json_writer_end_array(jw);
	txt_json_writer_end_object(jw);
	txt_json_writer_key(jw, df_cs("controls"));
	txt_json_writer_object(jw);
	txt_json_writer_member_integer(jw, df_cs("used"), (int64_t)mcp_controls_used);
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
}

static void tool_window(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	double w_val = 0.0;
	double h_val = 0.0;
	const bool has_w = ui_agent_arg_number(call, df_cs("width"), &w_val);
	const bool has_h = ui_agent_arg_number(call, df_cs("height"), &h_val);
	if (has_w && has_h && w_val > 0.0 && h_val > 0.0)
	{
		(void)pf_window_set_size(DF_WINDOW_MAIN, (ld_size){(int32_t)w_val, (int32_t)h_val});
	}
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(DF_WINDOW_MAIN, &info) != DD_OK)
	{
		ui_agent_result_fail(result, df_cs("Window is not open"));
		return;
	}
	txt_json_writer* jw = ui_agent_result_json(result);
	txt_json_writer_object(jw);
	txt_json_writer_member_integer(jw, df_cs("width"), info.size.width);
	txt_json_writer_member_integer(jw, df_cs("height"), info.size.height);
	txt_json_writer_member_boolean(jw, df_cs("maximised"), info.maximised);
	txt_json_writer_member_boolean(jw, df_cs("visible"), info.visible);
	txt_json_writer_end_object(jw);
}

/* ---- Tool table ---------------------------------------------------------------------------------------------- */

static const ui_agent_tool base_ui_tools[] = {
	{
		.name = DD_STR("navigate"),
		.title = DD_STR("Open a folder or a search"),
		.description = DD_STR(
			"Shows a folder or a search in the window, as typing it in the address box does - a folder's "
			"full path, one ending in ** for its subfolders too, or a search (help with topic search) - "
			"and answers once it has loaded, with how many items it shows and the first of them."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"to\":{\"type\":\"string\","
			"\"description\":\"A folder's full path, or a search\"},"
			"\"list\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":500,\"description\":\"How many items to name; 20 "
			"by default\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"to\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_navigate,
	},
	{
		.name = DD_STR("select"),
		.title = DD_STR("Select items"),
		.description = DD_STR(
			"Selects items the window shows, by file name or full path - in place of the selection, or "
			"added to it - or all of them, none, or the inverse. What is selected is what commands act on."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"names\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},"
			"\"description\":\"File names, as the window shows them, or full paths, which tell apart files of one "
			"name in different folders\"},\"add\":{\"type\":\"boolean\",\"description\":\"Add to the selection "
			"rather than replace it\"},\"all\":{\"type\":\"boolean\"},\"none\":{\"type\":\"boolean\"},"
			"\"invert\":{\"type\":\"boolean\"}},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_select,
	},
	{
		.name = DD_STR("task_state"),
		.title = DD_STR("What a task view shows"),
		.description = DD_STR(
			"The task view the window shows - Sync, Import, Locate, Tags, Rename, Convert, Metadata, Adjust Date, "
			"Edit, Movie or Options, which command_run opens with tool_sync, tool_import, tool_locate, tool_tag, "
			"tool_rename, tool_convert, tool_edit_metadata, tool_adjust_date, tool_edit, tool_movie or options: its "
			"commands and whether each can run now, its status line and progress, its panel's text, check boxes and "
			"fields, which task_set fills in, and for a task reviewed before it runs, the review - each row as its "
			"columns show it, a page at a time and narrowed by contains - or after a run, what the run did to each "
			"row."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{"
			"\"contains\":{\"type\":\"string\",\"description\":\"Only the review's rows with a cell holding this\"},"
			"\"column\":{\"type\":\"string\",\"description\":\"The column contains looks in, by its heading; every "
			"column by default\"},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"How many rows to "
			"pass over first, to read on\"},\"limit\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":1000,"
			"\"description\":\"How many rows to name; 20 by default\"}"
			"},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_task_state,
	},
	{
		.name = DD_STR("task_set"),
		.title = DD_STR("Fill in a task's panel"),
		.description = DD_STR(
			"Fills in the panel of the task view shown, as task_state shows it: sets check boxes and radio buttons "
			"by their text first, which can show or enable the fields under them, then fields by their label - a "
			"date as yyyy-mm-dd hh:mm:ss. Changes no files: the task's own commands run it, through command_run - "
			"analyzing needs nothing more, running needs -mcp-allow:write. Answers with the task as it then stands."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"checks\":{\"type\":\"object\",\"additionalProperties\":{\"type\":"
			"\"boolean\"},\"description\":\"Check boxes and radio buttons, by their text\"},\"fields\":{\"type\":"
			"\"object\",\"additionalProperties\":{\"type\":\"string\"},\"description\":\"Fields, by their "
			"label\"}},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_task_set,
	},
	{
		.name = DD_STR("ui_input"),
		.title = DD_STR("Act out input"),
		.description = DD_STR(
			"Acts out steps in the window as a user would - pointing, clicking, dragging, the wheel, typing, keys "
			"and commands - one step a line, in the language of a tutorial script's scene (help with topic dft): "
			"point tile 'IMG_1.jpg', double-click, right-click, drag at 0.5 0.5, wheel down 3, key escape, type "
			"'beach', text 'a caption', command view_fullscreen. The pointer and keys are given to the window as "
			"its own input, so they reach what a user's would - a control, a toolbar's button, a link, the view - "
			"and the drawn pointer shows where, in a recording too; the user's own pointer and keyboard are not "
			"used. Each call starts with the pointer hidden, so a click follows a point in the same call. Answers "
			"once the steps are done, naming any that found nothing to act on; a dialog or menu that opens ends "
			"them, and ui_state shows it."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"steps\":{\"type\":\"string\","
			"\"description\":\"One step a line\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"steps\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_WRITE,
		.flags = UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_ui_input,
	},
	{
		.name = DD_STR("tutorial_run"),
		.title = DD_STR("Play a tutorial script"),
		.description = DD_STR(
			"Plays a tutorial script (.dft) in the window - its scene, then each beat acted out while its "
			"narration would be spoken, timed by the narration's .timing files where they are - given as "
			"the script's full path, or its text. With record, films the window to that MP4 and writes "
			"where each beat starts beside it (<movie>.markers.txt), for the narration to be laid under; "
			"without, it rehearses. Recording needs the window on the desktop (-mcp-ui:visible). help with "
			"topic dft has the language."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"script\":{\"type\":\"string\","
			"\"description\":\"The .dft script's full path\"},\"text\":{\"type\":\"string\","
			"\"description\":\"The script itself, in place of a file\"},\"record\":{\"type\":"
			"\"string\",\"description\":\"The full path of the MP4 to film it to\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_CAPTURE,
		.flags = UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_tutorial_run,
	},
	{
		.name = DD_STR("record_start"),
		.title = DD_STR("Start recording the window"),
		.description = DD_STR(
			"Films the window to an MP4 at 30 frames a second, as the screen shows it - menus, bubbles "
			"and the pointer with it - until record_stop, or for seconds. record_mark names moments "
			"in it. Needs the window on the desktop: -mcp-ui:visible. While it records, the window is "
			"held above others unless present is false. On Linux it films the window's own pixels, so "
			"a menu or bubble is not in it and the window is not held."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"The full path of "
			"the MP4\"},\"seconds\":{\"type\":\"number\",\"minimum\":0},\"pointer\":{\"type\":\"boolean\","
			"\"description\":\"Draw the system pointer; true by default\"},\"present\":{\"type\":\"boolean\"}},"
			"\"required\":[\"path\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_CAPTURE,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_record_start,
	},
	{
		.name = DD_STR("record_mark"),
		.title = DD_STR("Name a moment in the recording"),
		.description = DD_STR("Names this moment of the recording. The names are written beside the movie, one "
                              "\"<seconds><TAB><name>\" a line, in <movie>.markers.txt, once it is finished."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\","
                               "\"minLength\":1}},\"required\":[\"name\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_CAPTURE,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_record_mark,
	},
	{
		.name = DD_STR("record_stop"),
		.title = DD_STR("Stop recording"),
		.description = DD_STR("Ends the recording and finishes its file: says what was written - its length and size - "
                              "or why nothing was."),
		.input_schema = DD_STR(""),
		.tier = UI_AGENT_TIER_CAPTURE,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_record_stop,
	},
	{
		.name = DD_STR("wait_until_idle"),
		.title = DD_STR("Wait until idle"),
		.description = DD_STR("Waits until the index has loaded and nothing is busy."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			",\"timeout_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600},"
			"\"timeout_ms\":{\"type\":\"number\",\"minimum\":0},"
			"\"quiet_ms\":{\"type\":\"number\",\"minimum\":0}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY,
		.run = tool_wait_until_idle,
	},
	{
		.name = DD_STR("ui_state"),
		.title = DD_STR("What the window shows"),
		.description = DD_STR("Reads the active view, search, selection, dialogs and open menu."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{"
			"\"list\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":500,\"description\":\"How many items to name; 20 "
			"by default\"}"
			"},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_ui_state,
	},
	{
		.name = DD_STR("ui_controls"),
		.title = DD_STR("List the window's controls"),
		.description = DD_STR("Lists buttons, boxes, sliders, links and menu rows."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"scope\":{\"type\":\"string\"},"
                               "\"contains\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\",\"minimum\":1}},"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_ui_controls,
	},
	{
		.name = DD_STR("command_run"),
		.title = DD_STR("Run a command"),
		.description = DD_STR("Runs a Diffractor command by name."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\"}},"
                               "\"required\":[\"command\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_command_run,
	},
	{
		.name = DD_STR("menu_respond"),
		.title = DD_STR("Choose or cancel a menu"),
		.description = DD_STR("Chooses a row from the open menu or cancels it."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"cancel\":{\"type\":\"boolean\"},"
                               "\"command\":{\"type\":\"string\"},\"row\":{\"type\":\"string\"}},"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_menu_respond,
	},
	{
		.name = DD_STR("dialog_respond"),
		.title = DD_STR("Answer or cancel a dialog"),
		.description = DD_STR(
			"Fills fields/checks, chooses a row, presses a button on the open dialog, or cancels it."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"cancel\":{\"type\":\"boolean\"},"
                               "\"button\":{\"type\":\"string\"},\"choose\":{\"type\":\"string\"},"
                               "\"fields\":{\"type\":\"object\",\"additionalProperties\":{\"type\":\"string\"}},"
                               "\"checks\":{\"type\":\"object\",\"additionalProperties\":{\"type\":\"boolean\"}}},"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_dialog_respond,
	},
	{
		.name = DD_STR("ui_act"),
		.title = DD_STR("Act on a control"),
		.description = DD_STR("Presses, toggles or sets text/value on a control by id."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"},"
                               "\"action\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"},"
                               "\"key\":{\"type\":\"string\"},"
                               "\"value\":{\"type\":\"number\"}},\"required\":[\"id\"],"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_WRITE,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_ui_act,
	},
	{
		.name = DD_STR("coverage"),
		.title = DD_STR("Session command coverage"),
		.description = DD_STR("Reports commands run during the session."),
		.input_schema = DD_STR(""),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY,
		.run = tool_coverage,
	},
	{
		.name = DD_STR("window"),
		.title = DD_STR("Read or resize the window"),
		.description = DD_STR("Reads the window's size or resizes it."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"width\":{\"type\":\"integer\","
                               "\"minimum\":100},\"height\":{\"type\":\"integer\",\"minimum\":100}},"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_window,
	},
};

static const ui_agent_tool debug_action_tool = {
	.name = DD_STR("debug_action"),
	.title = DD_STR("Force a rare event"),
	.description = DD_STR(
		"Debug builds only: forces what is hard to reach by hand - reset-graphics (what the application does when "
		"its graphics device is lost), new-version (the offer of an update shown), send-crash-report (a "
		"crash report made for a test file), crash (the process crashes, ending the session)."),
	.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"reset-"
                           "graphics\",\"new-version\",\"send-crash-report\",\"crash\"]}},\"required\":[\"action\"],"
                           "\"additionalProperties\":false}"),
	.tier = UI_AGENT_TIER_DEV,
	.flags = UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW,
	.run = tool_debug_action,
};

static ui_agent_tool all_ui_tools[32];
static size_t all_ui_tool_count;

const ui_agent_tool* df_mcp_ui_tools(size_t* count)
{
	if (all_ui_tool_count == 0)
	{
		const size_t base_n = sizeof base_ui_tools / sizeof base_ui_tools[0];
		for (size_t i = 0; i < base_n; ++i)
		{
			all_ui_tools[all_ui_tool_count++] = base_ui_tools[i];
		}
		if (df_debug_build())
		{
			all_ui_tools[all_ui_tool_count++] = debug_action_tool;
		}
	}
	*count = all_ui_tool_count;
	return all_ui_tools;
}
