// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Folder synchronization view. Compares local folders against a remote folder, reviews
// every copy and delete, and runs the reviewed plan.

#include "view_sync.h"
#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_text.h"
#include "model.h"
#include "model_index.h"
#include "ui_dialog.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/controls.h"

#include <stdio.h>

enum
{
	ID_SYNC_SPLIT = 10,
	ID_SYNC_SCROLL,
	ID_SYNC_INFO_TEXT,
	ID_SYNC_SCOPE_COLLECTION,
	ID_SYNC_SCOPE_OTHER,
	ID_SYNC_LOCAL_ROW,
	ID_SYNC_LOCAL_EDIT,
	ID_SYNC_LOCAL_BROWSE,
	ID_SYNC_REMOTE_EDIT,
	ID_SYNC_REMOTE_BROWSE,
	ID_SYNC_LOCAL_REMOTE,
	ID_SYNC_REMOTE_LOCAL,
	ID_SYNC_DELETE_LOCAL,
	ID_SYNC_DELETE_REMOTE,
	ID_SYNC_TABLE,
	ID_SYNC_ICON,
	DF_SYNC_BROWSE_LOCAL_TOKEN = 0x53594E31,
	DF_SYNC_BROWSE_REMOTE_TOKEN = 0x53594E32
};

typedef struct df_sync_view_block
{
	ui_view view;
	ui_split_state split;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_label_state info_title;
	ui_scroll_state scroll;
	ui_label_state info_text;
	char info_buf[DF_MESSAGE_CAP];
	ui_label_state local_heading;
	ui_radio_state scope_radio;
	ui_box_state local_row;
	ui_edit_state local_edit;
	char local_buf[DF_PATH_CAP];
	ui_button_state local_browse;
	ui_control sep1;
	ui_label_state remote_heading;
	ui_edit_state remote_edit;
	char remote_buf[DF_PATH_CAP];
	ui_button_state remote_browse;
	ui_control sep2;
	ui_check_state local_remote;
	ui_check_state remote_local;
	ui_control sep3;
	ui_check_state delete_local;
	ui_check_state delete_remote;
	ui_table_state table;
	df_list_message list_message;
} df_sync_view_block;

static const ui_def sync_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = ID_SYNC_SPLIT,
     .state = offsetof(df_sync_view_block, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	DF_LIST_TABLE_ROWS(ID_SYNC_TABLE, offsetof(df_sync_view_block, table), offsetof(df_sync_view_block, list_message)),
	{.kind = UI_SCROLL,
     .children = 1,
     .id = ID_SYNC_SCROLL,
     .state = offsetof(df_sync_view_block, scroll),
     .style = UI_SCROLL_VERTICAL},
	{.kind = UI_COLUMN, .children = 13, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_sync_view_block, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_SYNC_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_SYNC,
     .state = offsetof(df_sync_view_block, info_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_SYNC,
     .state = offsetof(df_sync_view_block, info_title)},
	{.kind = UI_LABEL,
     .id = ID_SYNC_INFO_TEXT,
     .state = offsetof(df_sync_view_block, info_text),
     .buffer = offsetof(df_sync_view_block, info_buf),
     .capacity = sizeof(((df_sync_view_block*)0)->info_buf),
     .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .label = DF_T_SYNC_LOCAL,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_sync_view_block, local_heading)},
	{.kind = UI_RADIO,
     .children = 2,
     .id = ID_SYNC_SCOPE_COLLECTION,
     .state = offsetof(df_sync_view_block, scope_radio),
     .style = UI_RADIO_COLUMN},
	{.kind = UI_LABEL, .id = 1, .label = DF_T_SYNC_COLLECTION},
	{.kind = UI_LABEL, .id = 2, .label = DF_T_SYNC_OTHER_FOLDER},
	{.kind = UI_ROW,
     .children = 2,
     .gap = 4,
     .id = ID_SYNC_LOCAL_ROW,
     .state = offsetof(df_sync_view_block, local_row)},
	{.kind = UI_EDIT,
     .id = ID_SYNC_LOCAL_EDIT,
     .label = DF_T_SYNC_LOCAL,
     .grow = 1,
     .state = offsetof(df_sync_view_block, local_edit),
     .buffer = offsetof(df_sync_view_block, local_buf),
     .capacity = sizeof(((df_sync_view_block*)0)->local_buf),
     .style = UI_EDIT_PATH},
	{.kind = UI_BUTTON,
     .id = ID_SYNC_LOCAL_BROWSE,
     .label = DF_T_BROWSE_FOR_FOLDER,
     .icon = DF_ICON_FOLDER,
     .state = offsetof(df_sync_view_block, local_browse),
     .style = UI_BUTTON_ICON,
     .flags = UI_TOOLTIP},
	{.kind = UI_SEPARATOR, .state = offsetof(df_sync_view_block, sep1)},
	{.kind = UI_LABEL,
     .label = DF_T_SYNC_REMOTE,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_sync_view_block, remote_heading)},
	{.kind = UI_ROW, .children = 2, .gap = 4},
	{.kind = UI_EDIT,
     .id = ID_SYNC_REMOTE_EDIT,
     .label = DF_T_SYNC_REMOTE,
     .grow = 1,
     .state = offsetof(df_sync_view_block, remote_edit),
     .buffer = offsetof(df_sync_view_block, remote_buf),
     .capacity = sizeof(((df_sync_view_block*)0)->remote_buf),
     .style = UI_EDIT_PATH},
	{.kind = UI_BUTTON,
     .id = ID_SYNC_REMOTE_BROWSE,
     .label = DF_T_BROWSE_FOR_FOLDER,
     .icon = DF_ICON_FOLDER,
     .state = offsetof(df_sync_view_block, remote_browse),
     .style = UI_BUTTON_ICON,
     .flags = UI_TOOLTIP},
	{.kind = UI_SEPARATOR, .state = offsetof(df_sync_view_block, sep2)},
	{.kind = UI_CHECK,
     .id = ID_SYNC_LOCAL_REMOTE,
     .label = DF_T_SYNC_LOCAL_REMOTE,
     .state = offsetof(df_sync_view_block, local_remote)},
	{.kind = UI_CHECK,
     .id = ID_SYNC_REMOTE_LOCAL,
     .label = DF_T_SYNC_REMOTE_LOCAL,
     .state = offsetof(df_sync_view_block, remote_local)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_sync_view_block, sep3)},
	{.kind = UI_CHECK,
     .id = ID_SYNC_DELETE_LOCAL,
     .label = DF_T_SYNC_DELETE_LOCAL,
     .state = offsetof(df_sync_view_block, delete_local)},
	{.kind = UI_CHECK,
     .id = ID_SYNC_DELETE_REMOTE,
     .label = DF_T_SYNC_DELETE_REMOTE,
     .state = offsetof(df_sync_view_block, delete_remote)},
};

typedef struct df_sync_state
{
	df_sync_view_block block;
	df_view_list list;
	bool select_other_folder;
	char title[DF_LINE_CAP];
	df_sync_analysis_result analysis;
	uint32_t replacements;
	bool analysis_valid;
	uint64_t run_generation;
	df_view_bars bars;
	df_view_menu context_menu;
} df_sync_state;

static df_sync_state state = {
	.block = {.view = {.def = sync_view_def,
                       .count = (uint32_t)(sizeof sync_view_def / sizeof sync_view_def[0]),
                       .size = sizeof(df_sync_view_block),
                       .name = DD_STR("sync")}},
};

static void sync_bind_columns(void)
{
	static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_LOCAL, DF_T_REMOTE};
	df_view_list_set_columns(&state.list, titles, NULL, DF_T_VIEW_EMPTY_MESSAGE);
	df_view_list_bind(&state.list);
}

static void sync_invalidate_analysis(df_view_state* s)
{
	if (state.list.processing_active)
	{
		if (state.list.processing_generation == state.run_generation)
		{
			return;
		}
		df_view_list_abandon_processing(&state.list);
	}
	df_sync_analysis_result_free(&state.analysis);
	df_sync_analysis_result_init(&state.analysis);
	state.analysis_valid = false;
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	state.list.status[0] = 0;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
	(void)s;
}

static void sync_delete_controls(void)
{
	df_settings* cfg = df_setting();
	if (cfg->sync.sync_local_remote)
	{
		cfg->sync.sync_delete_local = false;
	}
	if (cfg->sync.sync_remote_local)
	{
		cfg->sync.sync_delete_remote = false;
	}
	state.block.delete_local.value = cfg->sync.sync_delete_local ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.delete_remote.value = cfg->sync.sync_delete_remote ? UI_CHECK_ON : UI_CHECK_OFF;
	ui_enable(&state.block.view, ID_SYNC_DELETE_LOCAL, !cfg->sync.sync_local_remote);
	ui_enable(&state.block.view, ID_SYNC_DELETE_REMOTE, !cfg->sync.sync_remote_local);
}

static void sync_controls_from_settings(void)
{
	df_settings* cfg = df_setting();
	state.select_other_folder = !cfg->sync.sync_collection;
	state.block.scope_radio.value = cfg->sync.sync_collection ? 1u : 2u;
	ui_enable(&state.block.view, ID_SYNC_LOCAL_ROW, state.select_other_folder);
	(void)df_text_copy(dd_slice_of(state.block.local_buf, sizeof state.block.local_buf), df_cs(cfg->sync.local_path));
	(void)df_text_copy(dd_slice_of(state.block.remote_buf, sizeof state.block.remote_buf),
	                   df_cs(cfg->sync.remote_path));
	state.block.local_remote.value = cfg->sync.sync_local_remote ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.remote_local.value = cfg->sync.sync_remote_local ? UI_CHECK_ON : UI_CHECK_OFF;
	sync_delete_controls();

	dd_string s1 = df_tt(DF_T_SYNC_INFO_1);
	dd_string ex = df_tt(DF_T_FOR_EXAMPLE);
	dd_string s2 = df_tt(DF_T_SYNC_INFO_2);
	snprintf(state.block.info_buf, sizeof state.block.info_buf, "%.*s %.*s %.*s", (int)s1.len, (const char*)s1.p,
	         (int)ex.len, (const char*)ex.p, (int)s2.len, (const char*)s2.p);
	(void)df_text_append(dd_slice_of(state.block.info_buf, sizeof state.block.info_buf), df_cs(" "));
	(void)df_text_append(dd_slice_of(state.block.info_buf, sizeof state.block.info_buf),
	                     df_tt(DF_T_REVIEW_ALL_ACTIONS));
}

bool df_sync_can_analyze(const df_view_state* s)
{
	const df_settings* cfg = df_setting();
	if (cfg->sync.remote_path[0] == 0)
	{
		return false;
	}
	return state.select_other_folder ? (cfg->sync.local_path[0] != 0) : df_index_state_has_index_roots(s->item_index);
}

bool df_sync_can_run(void)
{
	return !state.list.processing_active && state.analysis_valid && df_count_sync_actions(&state.analysis) > 0;
}

void df_sync_update_rows(df_view_state* s, const df_sync_analysis_result* analysis_result)
{
	static const uint32_t blue_color = UINT32_C(0xFFD47800);
	static const uint32_t gray_color = UINT32_C(0xFF888888);
	static const uint32_t orange_color = UINT32_C(0xFF1166CC);

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));

	uint32_t ignore = 0;
	uint32_t conflicts = 0;
	bool complete = true;
	uint32_t copy_local = 0;
	uint32_t copy_remote = 0;
	uint32_t replace_count = 0;
	uint32_t delete_local_count = 0;
	uint32_t delete_remote_count = 0;
	int32_t work_index = 0;

	for (size_t g = 0; g < analysis_result->groups.count; ++g)
	{
		const df_sync_analysis_group* grp = (const df_sync_analysis_group*)df_array_at(&analysis_result->groups, g);
		for (size_t r = 0; r < grp->items.count; ++r)
		{
			const df_sync_analysis_item* item = (const df_sync_analysis_item*)df_array_at(&grp->items, r);
			df_list_row* row = (df_list_row*)df_array_push(&rows);
			if (row == NULL)
			{
				complete = false;
				break;
			}
			memset(row, 0, sizeof *row);
			row->work_index = -1;

			switch (item->action)
			{
			case DF_SYNC_CONFLICT:
				row->text_color[0] = orange_color;
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_SYNC_CONFLICT));
				(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), item->local_path);
				(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), item->remote_path);
				row->sort_keys[0] = 0;
				row->has_sort_key[0] = true;
				++conflicts;
				break;
			case DF_SYNC_NONE:
				row->text_color[0] = gray_color;
				row->text_color[1] = gray_color;
				row->text_color[2] = gray_color;
				if (item->local_path.len > 0)
				{
					(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), item->local_path);
				}
				(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), item->remote_path);
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_IGNORE));
				row->sort_keys[0] = 100;
				row->has_sort_key[0] = true;
				++ignore;
				break;

			case DF_SYNC_COPY_LOCAL:
				row->text_color[0] = blue_color;
				row->text_color[1] = blue_color;
				if (item->local_exists)
				{
					dd_string act = df_tt(DF_T_SYNC_COPY_LOCAL_ACTION);
					dd_string rep = df_tt(DF_T_COLLISION_REPLACE);
					snprintf(row->col[0], sizeof row->col[0], "%.*s (%.*s)", (int)act.len, (const char*)act.p,
					         (int)rep.len, (const char*)rep.p);
					++replace_count;
				}
				else
				{
					(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]),
					                   df_tt(DF_T_SYNC_COPY_LOCAL_ACTION));
				}
				(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), item->local_path);
				row->icon = DF_ICON_BACK;
				(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), item->remote_path);
				row->sort_keys[0] = 1;
				row->has_sort_key[0] = true;
				++copy_local;
				break;

			case DF_SYNC_COPY_REMOTE:
				row->text_color[0] = blue_color;
				row->text_color[2] = blue_color;
				if (item->remote_exists)
				{
					dd_string act = df_tt(DF_T_SYNC_COPY_REMOTE_ACTION);
					dd_string rep = df_tt(DF_T_COLLISION_REPLACE);
					snprintf(row->col[0], sizeof row->col[0], "%.*s (%.*s)", (int)act.len, (const char*)act.p,
					         (int)rep.len, (const char*)rep.p);
					++replace_count;
				}
				else
				{
					(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]),
					                   df_tt(DF_T_SYNC_COPY_REMOTE_ACTION));
				}
				(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), item->local_path);
				row->icon = DF_ICON_NEXT;
				(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), item->remote_path);
				row->sort_keys[0] = 2;
				row->has_sort_key[0] = true;
				++copy_remote;
				break;

			case DF_SYNC_DELETE_LOCAL:
				row->text_color[0] = orange_color;
				row->text_color[1] = orange_color;
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_SYNC_DELETE_LOCAL_ACTION));
				(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), item->local_path);
				row->sort_keys[0] = 3;
				row->has_sort_key[0] = true;
				++delete_local_count;
				break;

			case DF_SYNC_DELETE_REMOTE:
				row->text_color[0] = orange_color;
				row->text_color[2] = orange_color;
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_SYNC_DELETE_REMOTE_ACTION));
				(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), item->remote_path);
				row->sort_keys[0] = 4;
				row->has_sort_key[0] = true;
				++delete_remote_count;
				break;
			}

			if (item->action != DF_SYNC_NONE && item->action != DF_SYNC_CONFLICT)
			{
				row->work_index = work_index++;
			}
		}
	}

	sync_bind_columns();
	const dd_status review = df_view_list_review_rows(&state.list,
	                                                  (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);

	if (&state.analysis != analysis_result)
	{
		df_sync_analysis_result_free(&state.analysis);
		state.analysis = *analysis_result;
	}
	state.replacements = replace_count;
	state.analysis_valid = complete && review == DD_OK && state.analysis.valid;
	if (!state.analysis_valid)
	{
		sync_invalidate_analysis(s);
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), dd_status_name(DD_NO_MEMORY));
		return;
	}

	dd_string cl = df_tt(DF_T_SYNC_COPY_LOCAL_ACTION);
	dd_string cr = df_tt(DF_T_SYNC_COPY_REMOTE_ACTION);
	dd_string dl = df_tt(DF_T_SYNC_DELETE_LOCAL_ACTION);
	dd_string dr = df_tt(DF_T_SYNC_DELETE_REMOTE_ACTION);
	dd_string ig = df_tt(DF_T_IGNORE);

	snprintf(state.list.status, sizeof state.list.status,
	         "%" PRIu32 " %.*s   %" PRIu32 " %.*s   %" PRIu32 " %.*s   %" PRIu32 " %.*s   %" PRIu32 " %.*s", copy_local,
	         (int)cl.len, (const char*)cl.p, copy_remote, (int)cr.len, (const char*)cr.p, delete_local_count,
	         (int)dl.len, (const char*)dl.p, delete_remote_count, (int)dr.len, (const char*)dr.p, ignore, (int)ig.len,
	         (const char*)ig.p);

	if (conflicts > 0)
	{
		char count[32];
		snprintf(count, sizeof count, "   %" PRIu32 " ", conflicts);
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs(count));
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_SYNC_CONFLICT));
	}
	if (replace_count > 0)
	{
		char sum_buf[256];
		dd_string sum = df_format_collision_summary(DF_COLLISION_REPLACE, (int32_t)replace_count,
		                                            dd_slice_of(sum_buf, sizeof sum_buf));
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs("   "));
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), sum);
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
	(void)s;
}

/* ---- Sync Run Worker ----------------------------------------------------------------------------------------- */

typedef struct df_sync_run_payload
{
	df_view_state* s;
	df_sync_analysis_result* analysis;
	df_view_command_status* run_status;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_detach_file_handles* detach;
	uint64_t generation;
} df_sync_run_payload;

static void sync_detach_release(void* block)
{
	df_detach_file_handles* detach = (df_detach_file_handles*)block;
	df_detach_file_handles_end(detach);
	dd_free(df_alloc(), detach, sizeof *detach);
}

static void sync_run_payload_release(void* block)
{
	df_sync_run_payload* p = (df_sync_run_payload*)block;
	df_view_command_status_release(p->run_status);
	df_sync_analysis_result_free(p->analysis);
	dd_free(df_alloc(), p->analysis, sizeof *p->analysis);
	if (p->detach != NULL)
	{
		sync_detach_release(p->detach);
	}
	dd_free(df_alloc(), p, sizeof *p);
}

static void sync_run_done_ui(void* block)
{
	sync_detach_release(block);
}

static void sync_run_worker(void* block)
{
	df_sync_run_payload* pp = (df_sync_run_payload*)block;
	df_sync_run_payload p = *pp;
	dd_free(df_alloc(), pp, sizeof *pp);

	df_sync_run_result run_result;
	df_sync_run_result_init(&run_result);

	const df_status_sink sink = df_view_command_status_sink(p.run_status);
	(void)df_sync_copy(&sink, p.analysis, p.cancel, p.cancel_gen, &run_result);
	if (run_result.folders_changed.count > 0)
	{
		df_index_state_queue_scan_folders(p.s->item_index,
		                                  (dd_view_string){(const dd_string*)run_result.folders_changed.p,
		                                                   run_result.folders_changed.count});
	}

	dd_string msg = run_result.refused > 0 ? df_tt(DF_T_SYNC_ANALYSIS_CHANGED) : (dd_string){NULL, 0};
	sink.complete(sink.ctx, msg);

	df_view_command_status_release(p.run_status);
	df_sync_run_result_free(&run_result);
	df_sync_analysis_result_free(p.analysis);
	dd_free(df_alloc(), p.analysis, sizeof *p.analysis);

	if (p.detach != NULL)
	{
		/* Refused, the detach ends on this thread, which hands the reattach to the UI thread itself. */
		(void)df_ui_post_owned(sync_run_done_ui, p.detach, sync_detach_release);
	}
}

static void sync_execute_run(df_view_state* s)
{
	df_settings* cfg = df_setting();
	if (cfg->sync.remote_path[0] != 0)
	{
		df_recent_state_add(&s->recent_folders, df_cs(cfg->sync.remote_path));
	}

	df_sync_analysis_result* moved_analysis = (df_sync_analysis_result*)dd_alloc(df_alloc(), sizeof *moved_analysis);
	if (moved_analysis == NULL)
	{
		return;
	}
	*moved_analysis = state.analysis;
	df_sync_analysis_result_init(&state.analysis);
	state.analysis_valid = false;

	(void)df_text_copy(dd_slice_of(state.list.review_status, sizeof state.list.review_status),
	                   df_cs(state.list.status));

	uint32_t total = df_count_sync_actions(moved_analysis);
	df_view_list_begin_processing(&state.list, total);
	size_t gen = state.list.processing_generation;
	state.run_generation = gen;
	const df_cancel* cancel = &state.list.processing_cancel;
	uint32_t cancel_gen = state.list.processing_cancel_gen;
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	df_detach_file_handles* detach = (df_detach_file_handles*)dd_alloc(df_alloc(), sizeof *detach);
	if (detach != NULL)
	{
		df_detach_file_handles_begin(detach, s);
	}

	df_view_command_status* run_status = df_view_list_make_run_status(&state.list, gen, NULL, NULL);
	if (run_status == NULL)
	{
		df_sync_analysis_result_free(moved_analysis);
		dd_free(df_alloc(), moved_analysis, sizeof *moved_analysis);
		if (detach != NULL)
		{
			df_detach_file_handles_end(detach);
			dd_free(df_alloc(), detach, sizeof *detach);
		}
		df_view_list_end_processing(&state.list);
		return;
	}

	df_sync_run_payload* payload = (df_sync_run_payload*)dd_alloc(df_alloc(), sizeof *payload);
	if (payload == NULL)
	{
		df_view_command_status_release(run_status);
		df_sync_analysis_result_free(moved_analysis);
		dd_free(df_alloc(), moved_analysis, sizeof *moved_analysis);
		if (detach != NULL)
		{
			df_detach_file_handles_end(detach);
			dd_free(df_alloc(), detach, sizeof *detach);
		}
		df_view_list_end_processing(&state.list);
		return;
	}
	*payload = (df_sync_run_payload){
		.s = s,
		.analysis = moved_analysis,
		.run_status = run_status,
		.cancel = cancel,
		.cancel_gen = cancel_gen,
		.detach = detach,
		.generation = gen,
	};

	/* Refused, the payload is released, which ends the detach. */
	if (df_async_post_owned(DF_QUEUE_WORK, sync_run_worker, payload, sync_run_payload_release) != DD_OK)
	{
		df_view_list_end_processing(&state.list);
	}
}

static void sync_confirm_run_cb(void* ctx, uint32_t button)
{
	df_view_state* s = (df_view_state*)ctx;
	if (button == DF_DIALOG_OK && df_sync_can_run())
	{
		sync_execute_run(s);
	}
}

void df_sync_run(df_view_state* s)
{
	if (!df_sync_can_run())
	{
		return;
	}

	uint32_t delete_local_count = df_count_sync_actions_of(&state.analysis, DF_SYNC_DELETE_LOCAL);
	uint32_t delete_remote_count = df_count_sync_actions_of(&state.analysis, DF_SYNC_DELETE_REMOTE);

	const bool deleting = delete_local_count > 0 || delete_remote_count > 0;
	if (deleting || state.replacements > 0)
	{
		df_text_id warn_id = df_wastebasket_text(DF_T_SYNC_DELETE_WARNING, DF_T_SYNC_DELETE_WARNING_TRASH);
		dd_string warn = df_tt(warn_id);
		char count_buf[DF_LINE_CAP];
		const df_fmt_arg args[2] = {df_arg_int((int64_t)delete_local_count), df_arg_int((int64_t)delete_remote_count)};
		dd_string count_text = df_format(df_tt(DF_T_SYNC_DELETE_COUNT_FMT), (df_fmt_args){args, 2},
		                                 dd_slice_of(count_buf, sizeof count_buf));

		char body[DF_MESSAGE_CAP] = {0};
		const dd_slice_u8 text = dd_slice_of(body, sizeof body);
		if (deleting)
		{
			(void)df_text_copy(text, count_text);
			(void)df_text_append(text, df_cs("\n"));
			(void)df_text_append(text, warn);
		}
		if (state.replacements > 0)
		{
			if (deleting)
			{
				(void)df_text_append(text, df_cs("\n\n"));
			}
			(void)df_text_append(text, df_format_collision_summary(DF_COLLISION_REPLACE, (int32_t)state.replacements,
			                                                       dd_slice_of(count_buf, sizeof count_buf)));
			(void)df_text_append(text, df_cs("\n"));
			(void)df_text_append(text, df_tt(df_wastebasket_text(DF_T_IMPORT_REPLACE_WARNING,
			                                                     DF_T_IMPORT_REPLACE_WARNING_TRASH)));
		}

		df_dialog_spec spec = {
			.title = df_tt(DF_T_COMMAND_SYNC),
			.icon = DF_ICON_SYNC,
			.text = df_cs(body),
			.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
			.button_text = {df_tt(DF_T_BUTTON_SYNC), {NULL, 0}, {NULL, 0}, {NULL, 0}},
			.default_button = DF_DIALOG_CANCEL,
		};
		(void)df_dialog_show(&spec, sync_confirm_run_cb, s);
		return;
	}

	sync_execute_run(s);
}

/* ---- Sync Analyze Worker ------------------------------------------------------------------------------------- */

typedef struct df_sync_analyze_task
{
	df_view_state* s;
	df_index_roots local_roots;
	df_array without_subfolders; /* dd_string */
	dd_string remote_path;
	bool local_remote;
	bool remote_local;
	bool delete_local;
	bool delete_remote;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	uint64_t generation;
	df_sync_analysis_result result;
	dd_status status;
	char error[DF_LINE_CAP];
} df_sync_analyze_task;

static void sync_analyze_task_release(void* block)
{
	df_sync_analyze_task* t = (df_sync_analyze_task*)block;
	df_array_free(&t->local_roots.folders);
	df_array_free(&t->local_roots.files);
	df_array_free(&t->local_roots.excludes);
	df_array_free(&t->without_subfolders);
	df_sync_analysis_result_free(&t->result);
	dd_free(df_alloc(), t, sizeof *t);
}

static void sync_analyze_done_ui(void* block)
{
	df_sync_analyze_task* t = (df_sync_analyze_task*)block;

	if (!state.list.processing_active || state.list.processing_generation != t->generation)
	{
		sync_analyze_task_release(t);
		return;
	}

	df_view_list_end_processing(&state.list);

	if (t->status != DD_OK)
	{
		df_sync_analysis_result_free(&state.analysis);
		df_sync_analysis_result_init(&state.analysis);
		state.analysis_valid = false;
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_cs(t->error));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
	}
	else if (df_cancelled(t->cancel, t->cancel_gen))
	{
		df_sync_analysis_result_free(&state.analysis);
		df_sync_analysis_result_init(&state.analysis);
		state.analysis_valid = false;
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status),
		                   df_tt(DF_T_ERROR_ANALYSIS_CANCELLED));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
	}
	else if (!t->result.valid)
	{
		df_sync_analysis_result_free(&state.analysis);
		df_sync_analysis_result_init(&state.analysis);
		state.analysis_valid = false;
		(void)df_sync_invalid_message(&t->result, dd_slice_of(state.list.status, sizeof state.list.status));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
	}
	else
	{
		df_sync_analysis_result transferred = t->result;
		df_sync_analysis_result_init(&t->result);
		df_sync_update_rows(t->s, &transferred);
	}

	sync_analyze_task_release(t);
}

static void sync_analyze_worker(void* block)
{
	df_sync_analyze_task* t = (df_sync_analyze_task*)block;

	t->status = df_sync_analysis(&t->local_roots, t->remote_path, t->local_remote, t->remote_local, t->delete_local,
	                             t->delete_remote, t->cancel, t->cancel_gen,
	                             (dd_view_string){(const dd_string*)t->without_subfolders.p,
	                                              t->without_subfolders.count},
	                             &t->result);
	if (t->status != DD_OK)
	{
		snprintf(t->error, sizeof t->error, "sync analysis failed");
	}

	/* Refused, the analysis is released: no window is open to show it. */
	(void)df_ui_post_owned(sync_analyze_done_ui, t, sync_analyze_task_release);
}

void df_sync_analyze(df_view_state* s)
{
	df_settings* cfg = df_setting();
	df_sync_analyze_task* t = (df_sync_analyze_task*)dd_alloc(df_alloc(), sizeof *t);
	if (t == NULL)
	{
		return;
	}
	memset(t, 0, sizeof *t);
	t->s = s;
	df_array_init(&t->local_roots.folders, sizeof(dd_string));
	df_array_init(&t->local_roots.files, sizeof(dd_string));
	df_array_init(&t->local_roots.excludes, sizeof(dd_string));
	df_array_init(&t->without_subfolders, sizeof(dd_string));
	df_sync_analysis_result_init(&t->result);

	if (state.select_other_folder)
	{
		dd_string* slot = (dd_string*)df_array_push(&t->local_roots.folders);
		if (slot != NULL)
		{
			*slot = df_intern(df_cs(cfg->sync.local_path));
		}
	}
	else
	{
		df_index_state_index_roots_get(s->item_index, &t->local_roots);
		(void)df_index_state_roots_without_subfolders(s->item_index, &t->without_subfolders);
	}

	t->remote_path = df_intern(df_cs(cfg->sync.remote_path));
	t->local_remote = cfg->sync.sync_local_remote;
	t->remote_local = cfg->sync.sync_remote_local;
	t->delete_local = cfg->sync.sync_delete_local;
	t->delete_remote = cfg->sync.sync_delete_remote;

	sync_invalidate_analysis(s);
	df_view_list_begin_processing(&state.list, 0);
	t->generation = state.list.processing_generation;
	t->cancel = &state.list.processing_cancel;
	t->cancel_gen = state.list.processing_cancel_gen;
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_ANALYZING));

	if (df_async_post_owned(DF_QUEUE_WORK, sync_analyze_worker, t, sync_analyze_task_release) != DD_OK)
	{
		df_view_list_end_processing(&state.list);
	}
}

/* ---- View Callbacks & Ops ------------------------------------------------------------------------------------ */

/* A commit of the text already set, as Enter and leaving the field send, keeps the analysis made for it. */
static bool sync_edit_unchanged(const ui_event* e)
{
	const df_settings* cfg = df_setting();
	const char* const held = e->id == ID_SYNC_LOCAL_EDIT    ? cfg->sync.local_path
	                         : e->id == ID_SYNC_REMOTE_EDIT ? cfg->sync.remote_path
	                                                        : NULL;
	return e->type == UI_EV_COMMIT && held != NULL && dd_string_eq(e->in.text, dd_string_cstr(held));
}

static uint32_t sync_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_SYNC))
	{
		return UI_DONE;
	}
	df_view_state* s = (df_view_state*)app;
	df_settings* cfg = df_setting();

	switch (e->type)
	{
	case UI_EV_OPENED:
		sync_controls_from_settings();
		sync_bind_columns();
		return UI_DONE;

	case UI_EV_SELECT:
		if (e->id == ID_SYNC_SCOPE_COLLECTION)
		{
			cfg->sync.sync_collection = (e->in.value == 1);
			state.select_other_folder = !cfg->sync.sync_collection;
			ui_enable(view, ID_SYNC_LOCAL_ROW, state.select_other_folder);
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		break;

	case UI_EV_TOGGLE:
		if (e->id == ID_SYNC_LOCAL_REMOTE)
		{
			cfg->sync.sync_local_remote = e->in.value != 0;
			sync_delete_controls();
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_SYNC_REMOTE_LOCAL)
		{
			cfg->sync.sync_remote_local = e->in.value != 0;
			sync_delete_controls();
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_SYNC_DELETE_LOCAL)
		{
			cfg->sync.sync_delete_local = e->in.value != 0;
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_SYNC_DELETE_REMOTE)
		{
			cfg->sync.sync_delete_remote = e->in.value != 0;
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		break;

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (sync_edit_unchanged(e))
		{
			return UI_DONE;
		}
		if (e->id == ID_SYNC_LOCAL_EDIT)
		{
			(void)df_path_copy(dd_slice_of(cfg->sync.local_path, sizeof cfg->sync.local_path), e->in.text);
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_SYNC_REMOTE_EDIT)
		{
			(void)df_path_copy(dd_slice_of(cfg->sync.remote_path, sizeof cfg->sync.remote_path), e->in.text);
			sync_invalidate_analysis(s);
			return UI_DONE;
		}
		break;

	case UI_EV_PRESS:
		if (e->id == ID_SYNC_LOCAL_BROWSE || e->id == ID_SYNC_REMOTE_BROWSE)
		{
			const bool is_local = e->id == ID_SYNC_LOCAL_BROWSE;
			pf_file_dialog dlg;
			memset(&dlg, 0, sizeof dlg);
			dlg.kind = PF_DIALOG_FOLDER;
			dlg.window = DF_WINDOW_MAIN;
			dlg.view = view;
			dlg.token = is_local ? DF_SYNC_BROWSE_LOCAL_TOKEN : DF_SYNC_BROWSE_REMOTE_TOKEN;
			dlg.generation = view->generation;
			dlg.title = df_tt(is_local ? DF_T_SYNC_LOCAL : DF_T_SYNC_REMOTE);
			dlg.folder = df_cs(is_local ? cfg->sync.local_path : cfg->sync.remote_path);
			(void)pf_file_dialog_show(&dlg);
			return UI_DONE;
		}
		break;

	case UI_EV_POSTED:
		if (e->in.posted.token == DF_SYNC_BROWSE_LOCAL_TOKEN || e->in.posted.token == DF_SYNC_BROWSE_REMOTE_TOKEN)
		{
			const pf_paths_block* block = pf_paths_check(e->in.posted.payload);
			if (block != NULL && (block->flags & PF_PATHS_CANCELLED) == 0 && pf_paths_count(block) > 0)
			{
				dd_string picked = pf_paths_at(block, 0);
				if (e->in.posted.token == DF_SYNC_BROWSE_LOCAL_TOKEN)
				{
					(void)df_path_copy(dd_slice_of(cfg->sync.local_path, sizeof cfg->sync.local_path), picked);
					(void)df_text_copy(dd_slice_of(state.block.local_buf, sizeof state.block.local_buf), picked);
					ui_update(view, ID_SYNC_LOCAL_EDIT);
				}
				else
				{
					(void)df_path_copy(dd_slice_of(cfg->sync.remote_path, sizeof cfg->sync.remote_path), picked);
					(void)df_text_copy(dd_slice_of(state.block.remote_buf, sizeof state.block.remote_buf), picked);
					ui_update(view, ID_SYNC_REMOTE_EDIT);
				}
				sync_invalidate_analysis(s);
			}
			return UI_DONE;
		}
		break;

	default: break;
	}

	return df_view_list_handle_event(&state.list, e, reply);
}

static ui_view* sync_view_get(void)
{
	/* Patch buffer offsets for local/remote edits into the static block on first access. */
	return &state.block.view;
}

static void sync_activate(df_view_state* s, ld_size extent)
{
	(void)s;
	(void)extent;
	df_view_list_init(&state.list, &state.block.view, ID_SYNC_TABLE, 3);
	state.list.row_icons = true;
	df_view_list_activate(&state.list);
	sync_controls_from_settings();
	sync_bind_columns();
}

static void sync_deactivate(df_view_state* s)
{
	(void)s;
	df_view_list_abandon_processing(&state.list);
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	state.list.status[0] = 0;
	df_sync_analysis_result_free(&state.analysis);
	df_sync_analysis_result_init(&state.analysis);
	state.analysis_valid = false;
}

static void sync_refresh(df_view_state* s)
{
	(void)s;
	sync_controls_from_settings();
	ui_update_view(&state.block.view);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_COMMAND_STATE);
}

static void sync_refresh_from_source(df_view_state* s)
{
	if (df_view_list_should_refresh_from_source(&state.list))
	{
		sync_refresh(s);
	}
}

static void sync_reload(df_view_state* s)
{
	if (state.list.processing_active && state.list.processing_generation == state.run_generation)
	{
		return;
	}
	df_sync_analyze(s);
}

static bool sync_can_exit(df_view_state* s)
{
	(void)s;
	return !state.list.processing_active;
}

static void sync_confirm_exit_done(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK)
	{
		(void)df_view_list_cancel_processing(&state.list);
		df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
	}
}

static bool sync_confirm_exit(df_view_state* s)
{
	(void)s;
	if (!state.list.processing_active)
	{
		return true;
	}
	df_view_list_confirm_exit_while_processing(&state.list, df_tt(DF_T_COMMAND_SYNC), sync_confirm_exit_done, NULL);
	return false;
}

static void sync_exit(df_view_state* s)
{
	if (!sync_confirm_exit(s))
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static void sync_cancel_operation(df_view_state* s)
{
	(void)s;
	(void)df_view_list_cancel_processing(&state.list);
}

static dd_string sync_operation_name(df_view_state* s)
{
	(void)s;
	return df_tt(DF_T_COMMAND_SYNC);
}

static dd_string sync_title(df_view_state* s)
{
	(void)s;
	dd_string cmd = df_tt(DF_T_COMMAND_SYNC);
	snprintf(state.title, sizeof state.title, "Diffractor: %.*s", (int)cmd.len, (const char*)cmd.p);
	return df_cs(state.title);
}

static dd_string sync_status(df_view_state* s)
{
	(void)s;
	if (!state.analysis_valid && !state.list.processing_active && !state.list.showing_results &&
	    !state.list.rows.count && !state.list.status[0])
		return df_tt(state.list.empty_message);
	return df_cs(state.list.status);
}

static df_view_list* sync_list(void)
{
	return &state.list;
}

static df_view_progress sync_progress(df_view_state* s)
{
	(void)s;
	return df_view_list_progress(&state.list);
}

static const df_view_bars* sync_bars(df_view_state* s)
{
	(void)s;
	const df_bar_entry bottom[2] = {df_bar_cmd(DF_CMD_SYNC_ANALYZE), df_bar_cmd(DF_CMD_SYNC_RUN)};
	state.bars = df_task_view_bars((df_bar_entry_view){bottom, 2});
	return &state.bars;
}

static const df_view_menu* sync_context_menu(df_view_state* s, ld_pointf at)
{
	(void)at;
	state.context_menu = df_view_default_context_menu(sync_bars(s));
	return &state.context_menu;
}

const df_view_ops df_view_sync_ops = {
	.type = DF_VIEW_TYPE_SYNC,
	.view = sync_view_get,
	.fn = sync_view_fn,
	.activate = sync_activate,
	.deactivate = sync_deactivate,
	.refresh = sync_refresh,
	.refresh_from_source = sync_refresh_from_source,
	.reload = sync_reload,
	.can_exit = sync_can_exit,
	.confirm_exit = sync_confirm_exit,
	.exit = sync_exit,
	.cancel_operation = sync_cancel_operation,
	.operation_name = sync_operation_name,
	.title = sync_title,
	.status = sync_status,
	.progress = sync_progress,
	.list = sync_list,
	.bars = sync_bars,
	.context_menu = sync_context_menu,
};

void df_sync_reset(void)
{
	df_sync_analysis_result_free(&state.analysis);
	df_sync_analysis_result_init(&state.analysis);
	df_view_list_free(&state.list);
	state.select_other_folder = false;
	state.analysis_valid = false;
	state.run_generation = 0;
	state.title[0] = 0;
}
