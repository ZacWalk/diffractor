// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: File import workflow. Scans sources, previews every copy or move into a folder structure
// built from metadata, and runs the reviewed plan.

#include "view_import.h"
#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_text.h"
#include "model.h"
#include "model_db.h"
#include "model_index.h"
#include "platform_devices.h"
#include "ui_dialog.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/shell.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/process.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/controls.h"

#include <stdio.h>

enum
{
	DF_IMPORT_MAX_SOURCES = 16,
	ID_IMPORT_SPLIT = DF_COLLISION_AUTO_RENAME + 2,
	ID_IMPORT_SCROLL,
	ID_IMPORT_INFO,
	ID_IMPORT_SOURCES_REPEAT,
	ID_IMPORT_SOURCE_CHECK,
	ID_IMPORT_SOURCE_NOTE,
	ID_IMPORT_OTHER_CHECK,
	ID_IMPORT_OTHER_ROW,
	ID_IMPORT_SOURCE_EDIT,
	ID_IMPORT_SOURCE_BROWSE,
	ID_IMPORT_DEST_EDIT,
	ID_IMPORT_DEST_BROWSE,
	ID_IMPORT_STRUCTURE_EDIT,
	ID_IMPORT_TEMPLATE_LINK,
	ID_IMPORT_IGNORE_PREV,
	ID_IMPORT_SKIP_NON_MEDIA,
	ID_IMPORT_COLLISION_RADIO,
	ID_IMPORT_MOVE,
	ID_IMPORT_SET_CREATED,
	ID_IMPORT_TABLE,
	ID_IMPORT_ICON,
	DF_IMPORT_BROWSE_SRC_TOKEN = 0x494D5031,
	DF_IMPORT_BROWSE_DST_TOKEN = 0x494D5032
};

typedef struct df_import_source_row
{
	ui_check_state check;
	char label[DF_LINE_CAP];
	ui_label_state note;
	char note_buf[DF_LINE_CAP];
} df_import_source_row;

typedef struct df_import_view_block
{
	ui_view view;
	ui_split_state split;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_label_state info_title;
	ui_scroll_state scroll;
	ui_label_state info_label;
	char info_buf[DF_MESSAGE_CAP];
	ui_label_state from_label;
	ui_repeat_state sources_repeat;
	df_import_source_row source_rows[DF_IMPORT_MAX_SOURCES];
	ui_check_state other_check;
	ui_box_state other_row;
	ui_edit_state source_edit;
	char source_buf[DF_PATH_CAP];
	ui_button_state source_browse;
	ui_label_state dest_label;
	ui_edit_state dest_edit;
	char dest_buf[DF_PATH_CAP];
	ui_button_state dest_browse;
	ui_label_state structure_label;
	ui_edit_state structure_edit;
	char structure_buf[DF_LINE_CAP];
	ui_button_state template_link;
	ui_check_state ignore_prev;
	ui_check_state skip_non_media;
	ui_radio_state collision_radio;
	ui_check_state move_check;
	ui_check_state set_created_check;
	ui_separator_state sep1;
	ui_separator_state sep2;
	ui_separator_state sep3;
	ui_table_state table;
	df_list_message list_message;
} df_import_view_block;

static const ui_def import_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = ID_IMPORT_SPLIT,
     .state = offsetof(df_import_view_block, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	DF_LIST_TABLE_ROWS(ID_IMPORT_TABLE, offsetof(df_import_view_block, table),
                       offsetof(df_import_view_block, list_message)),
	{.kind = UI_SCROLL,
     .children = 1,
     .id = ID_IMPORT_SCROLL,
     .state = offsetof(df_import_view_block, scroll),
     .style = UI_SCROLL_VERTICAL},
	{.kind = UI_COLUMN, .children = 18, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_import_view_block, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_IMPORT_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_IMPORT,
     .state = offsetof(df_import_view_block, info_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_IMPORT,
     .state = offsetof(df_import_view_block, info_title)},
	{.kind = UI_LABEL,
     .id = ID_IMPORT_INFO,
     .state = offsetof(df_import_view_block, info_label),
     .buffer = offsetof(df_import_view_block, info_buf),
     .capacity = sizeof(((df_import_view_block*)0)->info_buf),
     .flags = UI_WRAP},
	{.kind = UI_SEPARATOR, .state = offsetof(df_import_view_block, sep1)},
	{.kind = UI_LABEL,
     .label = DF_T_IMPORT_FROM,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_import_view_block, from_label)},
	{.kind = UI_REPEAT,
     .children = 1,
     .id = ID_IMPORT_SOURCES_REPEAT,
     .gap = DF_GAP_CONTROL,
     .state = offsetof(df_import_view_block, sources_repeat),
     .extra = offsetof(df_import_view_block, source_rows),
     .extra_capacity = sizeof(((df_import_view_block*)0)->source_rows),
     .stride = sizeof(df_import_source_row),
     .style = UI_REPEAT_COLUMN},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_NOTE},
	{.kind = UI_CHECK,
     .id = ID_IMPORT_SOURCE_CHECK,
     .style = UI_CHECK_RADIO,
     .state = offsetof(df_import_view_block, source_rows) + offsetof(df_import_source_row, check),
     .buffer = offsetof(df_import_view_block, source_rows) + offsetof(df_import_source_row, label),
     .capacity = sizeof(((df_import_source_row*)0)->label)},
	{.kind = UI_LABEL,
     .id = ID_IMPORT_SOURCE_NOTE,
     .state = offsetof(df_import_view_block, source_rows) + offsetof(df_import_source_row, note),
     .buffer = offsetof(df_import_view_block, source_rows) + offsetof(df_import_source_row, note_buf),
     .capacity = sizeof(((df_import_source_row*)0)->note_buf),
     .flags = UI_WRAP},
	{.kind = UI_CHECK,
     .id = ID_IMPORT_OTHER_CHECK,
     .style = UI_CHECK_RADIO,
     .label = DF_T_IMPORT_OTHER_FOLDER,
     .state = offsetof(df_import_view_block, other_check)},
	{.kind = UI_ROW,
     .children = 2,
     .gap = 4,
     .id = ID_IMPORT_OTHER_ROW,
     .state = offsetof(df_import_view_block, other_row)},
	{.kind = UI_EDIT,
     .id = ID_IMPORT_SOURCE_EDIT,
     .grow = 1,
     .state = offsetof(df_import_view_block, source_edit),
     .buffer = offsetof(df_import_view_block, source_buf),
     .capacity = sizeof(((df_import_view_block*)0)->source_buf),
     .style = UI_EDIT_PATH},
	{.kind = UI_BUTTON,
     .id = ID_IMPORT_SOURCE_BROWSE,
     .label = DF_T_BROWSE_FOR_FOLDER,
     .icon = DF_ICON_FOLDER,
     .state = offsetof(df_import_view_block, source_browse),
     .style = UI_BUTTON_ICON,
     .flags = UI_TOOLTIP},
	{.kind = UI_SEPARATOR, .state = offsetof(df_import_view_block, sep2)},
	{.kind = UI_LABEL,
     .label = DF_T_IMPORT_DEST_FOLDER,
     .flags = UI_WRAP,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_import_view_block, dest_label)},
	{.kind = UI_ROW, .children = 2, .gap = 4},
	{.kind = UI_EDIT,
     .id = ID_IMPORT_DEST_EDIT,
     .grow = 1,
     .state = offsetof(df_import_view_block, dest_edit),
     .buffer = offsetof(df_import_view_block, dest_buf),
     .capacity = sizeof(((df_import_view_block*)0)->dest_buf),
     .style = UI_EDIT_PATH},
	{.kind = UI_BUTTON,
     .id = ID_IMPORT_DEST_BROWSE,
     .label = DF_T_BROWSE_FOR_FOLDER,
     .icon = DF_ICON_FOLDER,
     .state = offsetof(df_import_view_block, dest_browse),
     .style = UI_BUTTON_ICON,
     .flags = UI_TOOLTIP},
	{.kind = UI_LABEL,
     .label = DF_T_IMPORT_DEST_FOLDER_STRUCTURE,
     .flags = UI_WRAP,
     .state = offsetof(df_import_view_block, structure_label)},
	{.kind = UI_EDIT,
     .id = ID_IMPORT_STRUCTURE_EDIT,
     .state = offsetof(df_import_view_block, structure_edit),
     .buffer = offsetof(df_import_view_block, structure_buf),
     .capacity = sizeof(((df_import_view_block*)0)->structure_buf)},
	{.kind = UI_BUTTON,
     .id = ID_IMPORT_TEMPLATE_LINK,
     .label = DF_T_MORE_TEMPLATE_INFORMATION,
     .state = offsetof(df_import_view_block, template_link),
     .style = UI_BUTTON_LINK},
	{.kind = UI_SEPARATOR, .state = offsetof(df_import_view_block, sep3)},
	{.kind = UI_CHECK,
     .id = ID_IMPORT_IGNORE_PREV,
     .label = DF_T_IMPORT_IGNORE_PREVIOUS,
     .state = offsetof(df_import_view_block, ignore_prev)},
	{.kind = UI_CHECK,
     .id = ID_IMPORT_SKIP_NON_MEDIA,
     .label = DF_T_IMPORT_SKIP_NON_MEDIA,
     .state = offsetof(df_import_view_block, skip_non_media)},
	{.kind = UI_RADIO,
     .children = 4,
     .id = ID_IMPORT_COLLISION_RADIO,
     .state = offsetof(df_import_view_block, collision_radio),
     .style = UI_RADIO_COLUMN,
     .label = DF_T_COLLISION_POLICY_LABEL},
	{.kind = UI_LABEL, .id = DF_COLLISION_BLOCK_RUN + 1, .label = DF_T_COLLISION_BLOCK},
	{.kind = UI_LABEL, .id = DF_COLLISION_SKIP + 1, .label = DF_T_COLLISION_SKIP},
	{.kind = UI_LABEL, .id = DF_COLLISION_AUTO_RENAME + 1, .label = DF_T_COLLISION_RENAME},
	{.kind = UI_LABEL, .id = DF_COLLISION_REPLACE + 1, .label = DF_T_COLLISION_REPLACE},
	{.kind = UI_CHECK,
     .id = ID_IMPORT_MOVE,
     .label = DF_T_MOVE_ITEMS,
     .state = offsetof(df_import_view_block, move_check)},
	{.kind = UI_CHECK,
     .id = ID_IMPORT_SET_CREATED,
     .label = DF_T_IMPORT_SET_CREATED_DATE,
     .state = offsetof(df_import_view_block, set_created_check)},
};

typedef struct df_import_state
{
	df_import_view_block block;
	df_view_list list;
	bool select_other_folder;
	df_array sources; /* df_import_source */
	uint64_t sources_generation;
	char title[DF_LINE_CAP];
	df_import_analysis_result analysis;
	df_import_options analysis_options;
	char analysis_dest_buf[DF_PATH_CAP];
	char analysis_filter_buf[DF_LINE_CAP];
	char analysis_struct_buf[DF_LINE_CAP];
	bool analysis_valid;
	char device_warning[DF_LINE_CAP];
	size_t run_generation;
	char staging[DF_PATH_CAP];
	size_t left_on_device;
	sys_instance_lock staging_lock;
	bool has_staging_lock;
	df_view_bars bars;
	df_view_menu context_menu;
} df_import_state;

static df_import_state state = {
	.block = {.view = {.def = import_view_def,
                       .count = (uint32_t)(sizeof import_view_def / sizeof import_view_def[0]),
                       .size = sizeof(df_import_view_block),
                       .name = DD_STR("import")}},
};

static void import_free_sources(df_array* sources)
{
	for (size_t i = 0; i < sources->count; ++i)
	{
		df_import_source* src = (df_import_source*)df_array_at(sources, i);
		df_item_set_free(&src->items);
	}
	df_array_free(sources);
}

static void import_invalidate_analysis(df_view_state* s)
{
	(void)s;
	if (state.list.processing_active)
	{
		if (state.list.processing_generation == state.run_generation)
		{
			return;
		}
		df_view_list_abandon_processing(&state.list);
	}
	df_import_analysis_result_free(&state.analysis);
	df_import_analysis_result_init(&state.analysis);
	state.analysis_valid = false;
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	state.list.status[0] = 0;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

static bool import_selected_device(df_portable_device* out);

static void import_move_control(void)
{
	const bool can_move = !import_selected_device(NULL);
	state.block.move_check.value = can_move && df_setting()->import.is_move ? UI_CHECK_ON : UI_CHECK_OFF;
	ui_enable(&state.block.view, ID_IMPORT_MOVE, can_move);
}

static void import_controls_from_settings(void)
{
	const df_settings* cfg = df_setting();
	(void)df_text_copy(dd_slice_of(state.block.source_buf, sizeof state.block.source_buf),
	                   df_cs(cfg->import.source_path));
	(void)df_path_copy(dd_slice_of(state.block.dest_buf, sizeof state.block.dest_buf),
	                   df_cs(cfg->import.destination_path));
	(void)df_text_copy(dd_slice_of(state.block.structure_buf, sizeof state.block.structure_buf),
	                   df_cs(cfg->import.dest_folder_structure));
	state.block.ignore_prev.value = cfg->import.ignore_previous ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.skip_non_media.value = cfg->import.skip_non_media ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.collision_radio.value = (uint32_t)cfg->import.collision + 1u;
	import_move_control();
	state.block.set_created_check.value = cfg->import.set_created_date ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.other_check.value = state.select_other_folder ? UI_CHECK_ON : UI_CHECK_OFF;
	ui_enable(&state.block.view, ID_IMPORT_OTHER_ROW, state.select_other_folder);
}

static void import_sync_sources_ui(void)
{
	import_move_control();
	size_t count = state.sources.count;
	if (count > DF_IMPORT_MAX_SOURCES)
	{
		count = DF_IMPORT_MAX_SOURCES;
	}
	state.block.sources_repeat.count = (uint32_t)count;

	for (size_t i = 0; i < count; ++i)
	{
		const df_import_source* src = (const df_import_source*)df_array_at(&state.sources, i);
		df_import_source_row* row = &state.block.source_rows[i];
		row->check.value = src->selected ? UI_CHECK_ON : UI_CHECK_OFF;
		(void)df_text_copy(dd_slice_of(row->label, sizeof row->label), df_cs(src->text));
		row->note_buf[0] = 0;
		if (src->device.id.len > 0)
		{
			(void)df_text_copy(dd_slice_of(row->note_buf, sizeof row->note_buf), df_tt(DF_T_IMPORT_DEVICE_COPIES));
		}
		if (src->device.unavailable.len > 0)
		{
			if (row->note_buf[0] != 0)
			{
				(void)df_text_append(dd_slice_of(row->note_buf, sizeof row->note_buf), df_cs("  "));
			}
			(void)df_text_append(dd_slice_of(row->note_buf, sizeof row->note_buf), src->device.unavailable);
		}
		if (src->selected)
		{
			row->note.control.flags &= ~(uint32_t)UI_DISABLED;
		}
		else
		{
			row->note.control.flags |= UI_DISABLED;
		}
		if (row->note_buf[0] != 0)
		{
			row->note.control.flags &= ~(uint32_t)UI_HIDDEN;
		}
		else
		{
			row->note.control.flags |= UI_HIDDEN;
		}
	}

	state.block.other_check.value = state.select_other_folder ? UI_CHECK_ON : UI_CHECK_OFF;
	ui_enable(&state.block.view, ID_IMPORT_OTHER_ROW, state.select_other_folder);
}

static void import_bind_columns(void)
{
	static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_SOURCE, DF_T_DESTINATION};
	df_view_list_set_columns(&state.list, titles, NULL, DF_T_VIEW_EMPTY_MESSAGE);
	df_view_list_bind(&state.list);
}

/* ---- Clear staging worker ------------------------------------------------------------------------------------ */

typedef struct df_clear_staging_payload
{
	dd_string path; /* interned */
} df_clear_staging_payload;

static void clear_staging_worker(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_clear_staging_payload))
	{
		return;
	}
	df_clear_staging_payload p;
	memcpy(&p, payload.p, sizeof p);
	uint8_t scratch_buf[4096];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 4096);
	sys_transfer_result out;
	(void)sys_delete_items(dd_view_string_make(&p.path, 1), SYS_DELETE_PERMANENT, NULL, &scratch, &out, NULL);
	dd_arena_free(&scratch);
}

static void clear_abandoned_worker(dd_view_u8 payload)
{
	(void)payload;
	char root_buf[DF_PATH_CAP];
	dd_string root = df_device_staging_root(dd_slice_of(root_buf, sizeof root_buf));
	df_clear_abandoned_device_staging(root);
}

static void import_clear_staging(void)
{
	if (state.staging[0] == 0)
	{
		return;
	}
	df_clear_staging_payload p = {.path = df_intern(df_cs(state.staging))};
	state.staging[0] = 0;
	state.left_on_device = 0;
	/* plain data (an interned path): a staging folder left behind is cleared, once this process has ended, by a later
	   session's import activation */
	(void)df_async_post(DF_QUEUE_WORK, clear_staging_worker, DF_PAYLOAD(p));
}

/* ---- Source discovery worker --------------------------------------------------------------------------------- */

typedef struct df_import_sources_task
{
	df_import_source selected_source;
	bool has_selected;
	uint64_t generation;
	df_array sources; /* df_import_source */
	dd_status status;
	char error[DF_LINE_CAP];
} df_import_sources_task;

static void import_sources_task_free(df_import_sources_task* t)
{
	if (t->has_selected)
	{
		df_item_set_free(&t->selected_source.items);
	}
	import_free_sources(&t->sources);
	dd_free(df_alloc(), t, sizeof *t);
}

/* A discovery that will not be shown. Any thread. */
static void import_sources_task_release(void* block)
{
	import_sources_task_free((df_import_sources_task*)block);
}

static void import_sources_done_ui(void* block)
{
	df_import_sources_task* t = (df_import_sources_task*)block;

	if (t->generation != state.sources_generation)
	{
		import_sources_task_free(t);
		return;
	}

	if (t->status != DD_OK)
	{
		(void)df_text_copy(dd_slice_of(state.block.info_buf, sizeof state.block.info_buf), df_cs(t->error));
		ui_update(&state.block.view, ID_IMPORT_INFO);
		import_sources_task_free(t);
		return;
	}

	import_free_sources(&state.sources);
	state.sources = t->sources;
	df_array_init(&t->sources, sizeof(df_import_source));

	for (size_t i = 0; i < state.sources.count; ++i)
	{
		df_import_source* src = (df_import_source*)df_array_at(&state.sources, i);
		src->selected = (i == 0);
	}
	state.select_other_folder = (state.sources.count == 0);

	(void)df_text_copy(dd_slice_of(state.block.info_buf, sizeof state.block.info_buf), df_tt(DF_T_IMPORT_INFO));
	const dd_slice_u8 info = dd_slice_of(state.block.info_buf, sizeof state.block.info_buf);
	(void)df_text_append(info, df_cs(" "));
	(void)df_text_append(info, df_tt(DF_T_REVIEW_ALL_ACTIONS));
	(void)df_text_append(info, df_cs(" "));
	(void)df_text_append(info, df_tt(DF_T_IMPORT_HISTORY_NOTE));
	import_sync_sources_ui();
	ui_update_view(&state.block.view);
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

	import_sources_task_free(t);
}

static void import_sources_worker(void* block)
{
	df_import_sources_task* t = (df_import_sources_task*)block;

	t->status = df_calc_import_sources(t->has_selected ? &t->selected_source : NULL, &t->sources);
	if (t->status != DD_OK)
	{
		snprintf(t->error, sizeof t->error, "failed to enumerate import sources");
	}

	const dd_status st = df_ui_post_owned(import_sources_done_ui, t, import_sources_task_release);
	if (st != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("import sources"), dd_status_name(st));
	}
}

static void import_begin_discover_sources(df_view_state* s)
{
	(void)df_text_copy(dd_slice_of(state.block.info_buf, sizeof state.block.info_buf), df_tt(DF_T_IMPORT_PREPARING));
	ui_update(&state.block.view, ID_IMPORT_INFO);

	df_import_sources_task* t = (df_import_sources_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		return;
	}
	memset(t, 0, sizeof *t);
	df_item_set_init(&t->selected_source.items);
	df_array_init(&t->sources, sizeof(df_import_source));
	t->has_selected = df_calc_import_selected_source(s, &t->selected_source);
	t->generation = ++state.sources_generation;

	const dd_status st = df_async_post_owned(DF_QUEUE_WORK, import_sources_worker, t, import_sources_task_release);
	if (st != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("import sources"), dd_status_name(st));
	}
}

/* ---- Public queries ------------------------------------------------------------------------------------------ */

bool df_import_can_analyze(void)
{
	const df_settings* cfg = df_setting();
	if (cfg->import.destination_path[0] == 0)
	{
		return false;
	}
	if (state.select_other_folder)
	{
		return cfg->import.source_path[0] != 0;
	}

	for (size_t i = 0; i < state.sources.count; ++i)
	{
		const df_import_source* src = (const df_import_source*)df_array_at(&state.sources, i);
		if (src->selected && (src->path.len > 0 || src->items.items.count > 0 || src->device.id.len > 0))
		{
			return true;
		}
	}
	return false;
}

bool df_import_can_run(void)
{
	return !state.list.processing_active && state.analysis_valid && df_count_imports(&state.analysis) > 0 &&
	       !(state.analysis_options.collision == DF_COLLISION_BLOCK_RUN &&
	         df_count_import_collisions(&state.analysis) > 0);
}

static bool import_selected_device(df_portable_device* out)
{
	if (state.select_other_folder)
	{
		return false;
	}
	for (size_t i = 0; i < state.sources.count; ++i)
	{
		const df_import_source* src = (const df_import_source*)df_array_at(&state.sources, i);
		if (src->selected && src->device.id.len > 0)
		{
			if (out != NULL)
			{
				*out = src->device;
			}
			return true;
		}
	}
	return false;
}

void df_import_show_progress(uint64_t generation, dd_string text)
{
	if (!state.list.processing_active || state.list.processing_generation != generation)
	{
		return;
	}
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), text);
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
}

static void import_append_count(dd_slice_u8 status, size_t count, df_text_id what)
{
	if (count > 0)
	{
		const dd_string text = df_tt(what);
		char part[256];
		snprintf(part, sizeof part, "   %zu %.*s", count, (int)text.len, (const char*)text.p);
		(void)df_text_append(status, df_cs(part));
	}
}

void df_import_update_rows(df_view_state* s, const df_import_analysis_result* analysis_result,
                           const df_import_options* options)
{
	static const uint32_t gray_color = UINT32_C(0xFF888888);
	static const uint32_t blue_color = UINT32_C(0xFFD47800);
	static const uint32_t orange_color = UINT32_C(0xFF0080E0);

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));

	int32_t imports = 0;
	int32_t exists = 0;
	int32_t already_imported = 0;
	int32_t not_media = 0;
	bool complete = true;
	int32_t work_index = 0;

	for (size_t g = 0; g < analysis_result->groups.count; ++g)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&analysis_result->groups, g);
		for (size_t r = 0; r < grp->items.count; ++r)
		{
			const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&grp->items, r);
			df_list_row* row = (df_list_row*)df_array_push(&rows);
			if (row == NULL)
			{
				complete = false;
				break;
			}
			memset(row, 0, sizeof *row);
			row->work_index = -1;

			(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), item->source);
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), item->destination);

			switch (item->action)
			{
			case DF_IMPORT_ACTION_IMPORT:
			{
				dd_string verb = df_tt(options->is_move ? DF_T_MENU_MOVE : DF_T_COMMAND_COPY);
				if (item->already_exists)
				{
					if (options->collision == DF_COLLISION_REPLACE)
					{
						dd_string rep = df_tt(DF_T_COLLISION_REPLACE);
						snprintf(row->col[0], sizeof row->col[0], "%.*s (%.*s)", (int)verb.len, (const char*)verb.p,
						         (int)rep.len, (const char*)rep.p);
						row->text_color[0] = orange_color;
					}
					else if (options->collision == DF_COLLISION_AUTO_RENAME)
					{
						dd_string ren = df_tt(DF_T_COLLISION_RENAME);
						snprintf(row->col[0], sizeof row->col[0], "%.*s (%.*s)", (int)verb.len, (const char*)verb.p,
						         (int)ren.len, (const char*)ren.p);
						row->text_color[0] = blue_color;
					}
					else
					{
						(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), verb);
						row->text_color[0] = blue_color;
					}
				}
				else
				{
					(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), verb);
					row->text_color[0] = blue_color;
				}
				if (item->in_collection)
				{
					(void)df_text_append(dd_slice_of(row->col[0], sizeof row->col[0]), df_cs(" - "));
					(void)df_text_append(dd_slice_of(row->col[0], sizeof row->col[0]),
					                     df_tt(DF_T_IMPORT_IN_COLLECTION));
					row->text_color[0] = orange_color;
				}
				row->icon = DF_ICON_NEXT;
				row->sort_keys[0] = 1;
				row->has_sort_key[0] = true;
				row->work_index = work_index++;
				++imports;
				break;
			}

			case DF_IMPORT_ACTION_ALREADY_EXISTS:
				row->text_color[1] = gray_color;
				row->text_color[2] = gray_color;
				row->sort_keys[0] = 2;
				row->has_sort_key[0] = true;
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_RESULT_SKIPPED));
				(void)df_text_append(dd_slice_of(row->col[0], sizeof row->col[0]), df_cs(" - "));
				(void)df_text_append(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_EXISTS));
				++exists;
				break;

			case DF_IMPORT_ACTION_ALREADY_IMPORTED:
				row->text_color[1] = gray_color;
				row->text_color[2] = gray_color;
				row->text_color[0] = orange_color;
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_PREVIOUSLY_IMPORTED));
				row->sort_keys[0] = 3;
				row->has_sort_key[0] = true;
				++already_imported;
				break;

			case DF_IMPORT_ACTION_NOT_MEDIA:
				row->text_color[1] = gray_color;
				row->text_color[2] = gray_color;
				(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_RESULT_SKIPPED));
				(void)df_text_append(dd_slice_of(row->col[0], sizeof row->col[0]), df_cs(" - "));
				(void)df_text_append(dd_slice_of(row->col[0], sizeof row->col[0]), df_tt(DF_T_IMPORT_NOT_MEDIA));
				row->sort_keys[0] = 4;
				row->has_sort_key[0] = true;
				++not_media;
				break;
			}
		}
	}

	import_bind_columns();
	const dd_status review = df_view_list_review_rows(&state.list,
	                                                  (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);

	if (&state.analysis != analysis_result)
	{
		df_import_analysis_result_free(&state.analysis);
		state.analysis = *analysis_result;
	}

	if (!complete || review != DD_OK)
	{
		import_invalidate_analysis(s);
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), dd_status_name(DD_NO_MEMORY));
		return;
	}
	state.analysis_options = *options;
	state.device_warning[0] = 0;
	state.analysis_options.dest_folder = df_intern(options->dest_folder);
	state.analysis_options.source_filter = df_intern(options->source_filter);
	state.analysis_options.dest_structure = df_intern(options->dest_structure);
	state.analysis_valid = true;

	const dd_slice_u8 status = dd_slice_of(state.list.status, sizeof state.list.status);
	if (imports > 0)
	{
		const bool in_collection = df_index_state_is_in_collection(s->item_index, options->dest_folder);
		(void)df_format1(df_tt(in_collection ? DF_T_IMPORT_TO_FMT : DF_T_IMPORT_TO_OUTSIDE_FMT), options->dest_folder,
		                 status);
		(void)df_text_append(status, df_cs("   "));
	}
	else
	{
		state.list.status[0] = 0;
	}

	dd_string imp_str = df_tt(DF_T_IMPORT);
	dd_string ex_str = df_tt(DF_T_EXISTS);
	dd_string prev_str = df_tt(DF_T_PREVIOUSLY_IMPORTED);
	char counts[DF_LINE_CAP];
	snprintf(counts, sizeof counts, "%d %.*s   %d %.*s   %zu %.*s", imports, (int)imp_str.len, (const char*)imp_str.p,
	         exists, (int)ex_str.len, (const char*)ex_str.p, (size_t)already_imported + state.left_on_device,
	         (int)prev_str.len, (const char*)prev_str.p);
	(void)df_text_append(status, df_cs(counts));
	import_append_count(status, (size_t)not_media, DF_T_IMPORT_NOT_MEDIA);
	import_append_count(status, df_count_imports_in_collection(&state.analysis), DF_T_IMPORT_IN_COLLECTION);

	size_t col_count = (options->collision == DF_COLLISION_REPLACE || options->collision == DF_COLLISION_AUTO_RENAME)
	                       ? df_count_import_colliding_writes(&state.analysis)
	                       : df_count_import_collisions(&state.analysis);
	char col_buf[256];
	dd_string col_sum = df_format_collision_summary(options->collision, (int32_t)col_count,
	                                                dd_slice_of(col_buf, sizeof col_buf));
	if (col_sum.len > 0)
	{
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs("   "));
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), col_sum);
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

/* ---- Import Run Worker --------------------------------------------------------------------------------------- */

/* One run, handed from the UI thread to a worker and back as owned posts: refused or dropped on either leg, its release
   still lets the files go and has the list leave processing. */
typedef struct df_import_run_task
{
	df_view_state* s;
	df_import_analysis_result analysis;
	df_import_options options;
	df_view_command_status* cmd_status;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	uint64_t generation;
	df_detach_file_handles detach;
	bool detached; /* until the detach is ended */
	df_import_result result;
} df_import_run_task;

/* A run or analysis of generation will report no more: its list leaves processing. Plain data, so a release may post
   it. */
typedef struct df_import_lost_msg
{
	uint64_t generation;
} df_import_lost_msg;

/* Work that will report nothing: the list leaves processing and drops its status. UI thread. */
static void import_leave_processing(void)
{
	df_view_list_end_processing(&state.list);
	state.list.status[0] = 0;
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
}

static void import_lost_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_import_lost_msg))
	{
		return;
	}
	df_import_lost_msg msg;
	memcpy(&msg, payload.p, sizeof msg);
	if (state.list.processing_active && state.list.processing_generation == msg.generation)
	{
		import_leave_processing();
	}
}

/* Any thread. */
static void import_post_lost(uint64_t generation)
{
	const df_import_lost_msg msg = {.generation = generation};
	(void)df_ui_post(import_lost_ui, DF_PAYLOAD(msg));
}

static void import_run_task_free(df_import_run_task* t)
{
	if (t->cmd_status != NULL)
	{
		df_view_command_status_release(t->cmd_status);
	}
	df_import_analysis_result_free(&t->analysis);
	df_import_result_free(&t->result);
	dd_free(df_alloc(), t, sizeof *t);
}

static void import_run_end_detach(df_import_run_task* t)
{
	if (t->detached)
	{
		t->detached = false;
		df_detach_file_handles_end(&t->detach);
	}
}

/* A run that will not be shown: its files are let go and its list leaves processing. Any thread. */
static void import_run_task_release(void* block)
{
	df_import_run_task* t = (df_import_run_task*)block;
	import_run_end_detach(t);
	import_post_lost(t->generation);
	import_run_task_free(t);
}

static void import_db_set_release(void* block)
{
	df_item_import_set* set = (df_item_import_set*)block;
	df_item_import_set_free(set);
	dd_free(df_alloc(), set, sizeof *set);
}

static void import_run_db_worker(void* block)
{
	const df_item_import_set* set = (const df_item_import_set*)block;
	const df_database* db = df_app_database();
	if (db != NULL)
	{
		df_database_write_item_imports(db, set);
	}
	import_db_set_release(block);
}

/* Records what the run imported, so a later run does not import it again. A database ring full for a moment, as a
   flood of thumbnail reads can leave it, is waited out a while: a record lost here imports its file twice. Worker
   thread. */
static void import_record_imports(const df_import_result* result)
{
	if (result->imports.items.count == 0)
	{
		return;
	}
	for (uint32_t attempt = 0;; ++attempt)
	{
		df_item_import_set* set = (df_item_import_set*)df_alloc()->alloc(df_alloc()->ctx, sizeof *set);
		if (set == NULL)
		{
			df_log(df_cs("record imports"), dd_status_name(DD_NO_MEMORY));
			return;
		}
		df_item_import_set_init(set);
		for (size_t i = 0; i < result->imports.items.count; ++i)
		{
			(void)df_item_import_set_add(set, (const df_item_import*)df_array_at(&result->imports.items, i));
		}
		const dd_status st = df_async_post_owned(DF_QUEUE_DATABASE, import_run_db_worker, set, import_db_set_release);
		if (st == DD_OK)
		{
			return;
		}
		if (st != DD_LIMIT || attempt >= 100u)
		{
			if (!df_app_is_closing())
			{
				df_log(df_cs("record imports"), dd_status_name(st));
			}
			return;
		}
		sys_sleep_ms(20);
	}
}

static void import_run_done_ui(void* block)
{
	df_import_run_task* t = (df_import_run_task*)block;

	/* Move changed files and record session change regardless of whether the view is still open. */
	if (t->result.moved.count > 0)
	{
		df_array froms;
		df_array tos;
		df_array_init(&froms, sizeof(dd_string));
		df_array_init(&tos, sizeof(dd_string));
		for (size_t i = 0; i < t->result.moved.count; ++i)
		{
			const df_import_path_move* m = (const df_import_path_move*)df_array_at(&t->result.moved, i);
			dd_string* fp = (dd_string*)df_array_push(&froms);
			dd_string* tp = (dd_string*)df_array_push(&tos);
			if (fp != NULL && tp != NULL)
			{
				*fp = m->from;
				*tp = m->to;
			}
		}
		df_view_state_move_changed_files(t->s, (dd_view_string){(const dd_string*)froms.p, froms.count},
		                                 (dd_view_string){(const dd_string*)tos.p, tos.count});
		df_array_free(&froms);
		df_array_free(&tos);
	}

	if (t->result.created.count > 0)
	{
		df_view_state_record_change(t->s, DF_ICON_IMPORT, df_tt(DF_T_COMMAND_IMPORT),
		                            (dd_view_string){(const dd_string*)t->result.created.p, t->result.created.count});
	}

	/* The run's own report reached the list first and ended its processing, so the generation alone says whether the
	   view is still on this run. One it has moved on from leaves the staging alone: leaving Import cleared it, and a
	   later analysis of the same device may be staging into it again. */
	if (state.list.processing_generation == t->generation)
	{
		import_clear_staging();
		if (state.list.processing_active)
		{
			/* the run's report was lost */
			import_leave_processing();
		}
		if (state.device_warning[0] != 0)
		{
			const dd_slice_u8 status = dd_slice_of(state.list.status, sizeof state.list.status);
			(void)df_text_append(status, df_cs("   "));
			(void)df_text_append(status, df_cs(state.device_warning));
			df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
		}
		else if (!df_cancelled(t->cancel, t->cancel_gen) && t->result.folder.len > 0 &&
		         t->result.created.count == df_count_imports(&t->analysis) && t->result.failures.count == 0 &&
		         df_count_import_collisions(&t->analysis) == df_count_import_colliding_writes(&t->analysis) &&
		         t->result.sidecars_left == 0 && t->result.dates_unset == 0)
		{
			if (t->detached)
			{
				df_detach_file_handles_keep_display_closed(&t->detach);
			}
			df_search search;
			df_search_init(&search);
			const df_item_selector sel = df_item_selector_make(t->result.folder, false, df_string_empty());
			df_search_add_selector(&search, &sel);
			(void)df_view_state_open(t->s, &search, (dd_view_string){NULL, 0});
			df_frame_invalidate_view(DF_VIEW_INVALID_INDEX);
		}
	}

	import_run_end_detach(t);
	import_run_task_free(t);
}

static void import_run_worker(void* block)
{
	df_import_run_task* t = (df_import_run_task*)block;

	const df_status_sink sink = df_view_command_status_sink(t->cmd_status);
	(void)df_import_copy(t->s->item_index, &sink, &t->analysis, &t->options, t->cancel, t->cancel_gen, &t->result);
	import_record_imports(&t->result);

	const dd_status st = df_ui_post_owned(import_run_done_ui, t, import_run_task_release);
	if (st != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("import run"), dd_status_name(st));
	}
}

static void import_execute_run(df_view_state* s)
{
	df_settings* cfg = df_setting();
	df_recent_state_add(&s->recent_folders, df_cs(cfg->import.destination_path));

	df_import_run_task* t = (df_import_run_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		df_log(df_cs("import run"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(t, 0, sizeof *t);
	t->s = s;
	t->analysis = state.analysis;
	df_import_analysis_result_init(&state.analysis);
	t->options = state.analysis_options;
	df_import_result_init(&t->result);
	state.analysis_valid = false;

	char completion_status[DF_LINE_CAP];
	(void)df_text_copy(dd_slice_of(completion_status, sizeof completion_status), df_cs(state.list.status));

	size_t total = df_count_imports(&t->analysis);
	df_view_list_begin_processing(&state.list, total);
	t->generation = state.list.processing_generation;
	state.run_generation = state.list.processing_generation;
	t->cancel = &state.list.processing_cancel;
	t->cancel_gen = state.list.processing_cancel_gen;
	(void)df_text_copy(dd_slice_of(state.list.review_status, sizeof state.list.review_status),
	                   df_cs(completion_status));
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	t->cmd_status = df_view_list_make_run_status(&state.list, state.list.processing_generation, NULL, NULL);
	if (t->cmd_status == NULL)
	{
		/* Nothing to report through: the analysis goes back to the view, still ready to run. */
		df_import_analysis_result_free(&state.analysis);
		state.analysis = t->analysis;
		df_import_analysis_result_init(&t->analysis);
		state.analysis_valid = true;
		df_view_list_end_processing(&state.list);
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_cs(completion_status));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
		import_run_task_free(t);
		df_log(df_cs("import run"), dd_status_name(DD_NO_MEMORY));
		return;
	}

	/* Only a run that will start lets the files go. */
	df_detach_file_handles_begin(&t->detach, s);
	t->detached = true;

	const uint64_t generation = t->generation;
	const dd_status st = df_async_post_owned(DF_QUEUE_WORK, import_run_worker, t, import_run_task_release);
	if (st != DD_OK)
	{
		/* The release let the files go and reported the run lost; the list need not wait for that. */
		if (state.list.processing_active && state.list.processing_generation == generation)
		{
			import_leave_processing();
		}
		if (!df_app_is_closing())
		{
			df_log(df_cs("import run"), dd_status_name(st));
		}
	}
}

static void import_confirm_replace_cb(void* ctx, uint32_t button)
{
	df_view_state* s = (df_view_state*)ctx;
	if (button == DF_DIALOG_OK && df_import_can_run())
	{
		import_execute_run(s);
	}
}

void df_import_run(df_view_state* s)
{
	if (!df_import_can_run())
	{
		return;
	}

	if (state.analysis_options.collision == DF_COLLISION_REPLACE)
	{
		size_t replace_count = df_count_import_colliding_writes(&state.analysis);
		if (replace_count > 0)
		{
			char sum_buf[256];
			dd_string sum = df_format_collision_summary(DF_COLLISION_REPLACE, (int32_t)replace_count,
			                                            dd_slice_of(sum_buf, sizeof sum_buf));
			dd_string warn = df_tt(df_wastebasket_text(DF_T_IMPORT_REPLACE_WARNING, DF_T_IMPORT_REPLACE_WARNING_TRASH));

			char body[DF_MESSAGE_CAP];
			snprintf(body, sizeof body, "%.*s\n\n%.*s", (int)sum.len, (const char*)sum.p, (int)warn.len,
			         (const char*)warn.p);

			df_dialog_spec spec = {
				.title = df_tt(DF_T_COMMAND_IMPORT),
				.icon = DF_ICON_IMPORT,
				.text = df_cs(body),
				.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
				.button_text = {df_tt(DF_T_COLLISION_REPLACE), {NULL, 0}, {NULL, 0}, {NULL, 0}},
				.default_button = DF_DIALOG_CANCEL,
			};
			(void)df_dialog_show(&spec, import_confirm_replace_cb, s);
			return;
		}
	}

	import_execute_run(s);
}

/* ---- Import Analyze Workers ---------------------------------------------------------------------------------- */

typedef struct df_import_analyze_task
{
	df_view_state* s;
	df_index_roots import_root;
	bool has_device;
	df_portable_device device;
	dd_string staging; /* interned */
	df_import_options options;
	bool ignore_previous;
	df_item_import_set previous_imported;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	uint64_t generation;
	df_import_analysis_result analysis_result;
	size_t left_on_device;
	df_array unreadable; /* dd_string (interned) */
	dd_status status;
	char error[DF_LINE_CAP];
} df_import_analyze_task;

static void import_analyze_task_free(df_import_analyze_task* t)
{
	df_array_free(&t->import_root.folders);
	df_array_free(&t->import_root.files);
	df_array_free(&t->import_root.excludes);
	df_item_import_set_free(&t->previous_imported);
	df_import_analysis_result_free(&t->analysis_result);
	df_array_free(&t->unreadable);
	dd_free(df_alloc(), t, sizeof *t);
}

/* An analysis that will not be shown: its list leaves processing. Any thread. */
static void import_analyze_task_release(void* block)
{
	df_import_analyze_task* t = (df_import_analyze_task*)block;
	import_post_lost(t->generation);
	import_analyze_task_free(t);
}

/* The latest progress text, posted to the UI one notice at a time: a worker overwrites the text and posts only when no
   notice is waiting, so a fast copy cannot flood the mailbox. */
static struct
{
	sys_mutex lock;
	uint64_t generation;
	char text[DF_LINE_CAP];
	uint32_t posted; /* atomic: a notice is in the mailbox */
} import_progress_slot;

static void import_progress_ui(dd_view_u8 payload)
{
	(void)payload;
	sys_atomic_store_u32(&import_progress_slot.posted, 0);
	char text[DF_LINE_CAP];
	sys_mutex_lock_exclusive(&import_progress_slot.lock);
	const uint64_t generation = import_progress_slot.generation;
	memcpy(text, import_progress_slot.text, sizeof text);
	sys_mutex_unlock_exclusive(&import_progress_slot.lock);
	df_import_show_progress(generation, df_text_of(dd_view_of(text, sizeof text)));
}

static void import_post_progress(uint64_t generation, dd_string text)
{
	sys_mutex_lock_exclusive(&import_progress_slot.lock);
	import_progress_slot.generation = generation;
	(void)df_text_copy(dd_slice_of(import_progress_slot.text, sizeof import_progress_slot.text), text);
	sys_mutex_unlock_exclusive(&import_progress_slot.lock);
	if (sys_atomic_exchange_u32(&import_progress_slot.posted, 1) == 0 &&
	    df_ui_post(import_progress_ui, (dd_view_u8){NULL, 0}) != DD_OK)
	{
		sys_atomic_store_u32(&import_progress_slot.posted, 0);
	}
}

typedef struct df_device_copy_ctx
{
	dd_string device_id;
	dd_string device_name;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	uint64_t generation;
	size_t total;
} df_device_copy_ctx;

static void device_copy_progress_cb(void* ctx, size_t tried)
{
	const df_device_copy_ctx* dc = (const df_device_copy_ctx*)ctx;
	char buf[DF_LINE_CAP];
	const df_fmt_arg args[3] = {
		df_arg_text(dc->device_name),
		df_arg_int((int64_t)tried),
		df_arg_int((int64_t)dc->total),
	};
	dd_string msg = df_format(df_tt(DF_T_IMPORT_COPYING_DEVICE_FMT), (df_fmt_args){args, 3},
	                          dd_slice_of(buf, sizeof buf));
	import_post_progress(dc->generation, msg);
}

static df_portable_copy_result device_copier_fn(void* ctx, df_portable_copy_view copies)
{
	df_device_copy_ctx* dc = (df_device_copy_ctx*)ctx;
	dc->total = copies.len;

	char buf[DF_LINE_CAP];
	const df_fmt_arg args[3] = {
		df_arg_text(dc->device_name),
		df_arg_int(0),
		df_arg_int((int64_t)copies.len),
	};
	dd_string msg = df_format(df_tt(DF_T_IMPORT_COPYING_DEVICE_FMT), (df_fmt_args){args, 3},
	                          dd_slice_of(buf, sizeof buf));
	import_post_progress(dc->generation, msg);

	df_portable_copy_result plat_res;
	df_portable_copy_result_init(&plat_res);
	dd_status st = df_copy_from_portable_device(dc->device_id, copies, dc->cancel, dc->cancel_gen,
	                                            device_copy_progress_cb, dc, &plat_res);
	if (st != DD_OK && !df_file_op_result_failed(&plat_res.stopped))
	{
		plat_res.stopped.code = DF_FILE_OP_FAILED;
	}
	return plat_res;
}

static void import_analyze_done_ui(void* block)
{
	df_import_analyze_task* t = (df_import_analyze_task*)block;

	if (!state.list.processing_active || state.list.processing_generation != t->generation)
	{
		import_analyze_task_free(t);
		return;
	}

	df_view_list_end_processing(&state.list);

	if (t->status != DD_OK)
	{
		df_import_analysis_result_free(&state.analysis);
		df_import_analysis_result_init(&state.analysis);
		state.analysis_valid = false;
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_cs(t->error));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
	}
	else if (df_cancelled(t->cancel, t->cancel_gen))
	{
		df_import_analysis_result_free(&state.analysis);
		df_import_analysis_result_init(&state.analysis);
		state.analysis_valid = false;
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status),
		                   df_tt(DF_T_ERROR_ANALYSIS_CANCELLED));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
	}
	else
	{
		state.left_on_device = t->left_on_device;
		df_import_analysis_result transferred = t->analysis_result;
		df_import_analysis_result_init(&t->analysis_result);
		df_import_update_rows(t->s, &transferred, &t->options);

		if (state.analysis_valid && t->unreadable.count > 0)
		{
			const dd_string* first = (const dd_string*)df_array_at(&t->unreadable, 0);
			dd_string un_msg = df_format_plural_named(DF_P_IMPORT_DEVICE_UNREADABLE_FMT, *first,
			                                          (int64_t)t->unreadable.count, 0, 0,
			                                          dd_slice_of(state.device_warning, sizeof state.device_warning));
			(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs("   "));
			(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), un_msg);
			df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
		}
	}

	import_analyze_task_free(t);
}

/* Hands the analysis back to the UI thread; t is not touched after. Worker thread. */
static void import_analyze_post_done(df_import_analyze_task* t)
{
	const dd_status st = df_ui_post_owned(import_analyze_done_ui, t, import_analyze_task_release);
	if (st != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("import analysis"), dd_status_name(st));
	}
}

static void import_analyze_work_worker(void* block)
{
	df_import_analyze_task* t = (df_import_analyze_task*)block;

	if (t->has_device)
	{
		dd_string dev_name = t->device.name.len > 0 ? t->device.name : df_tt(DF_T_IMPORT_DEVICE);
		char buf[DF_LINE_CAP];
		dd_string reading_msg = df_format1(df_tt(DF_T_IMPORT_READING_DEVICE_FMT), dev_name,
		                                   dd_slice_of(buf, sizeof buf));
		import_post_progress(t->generation, reading_msg);

		static const dd_string media_folders[3] = {DD_STR("DCIM"), DD_STR("Pictures"), DD_STR("Videos")};
		df_array files;
		df_array_init(&files, sizeof(df_portable_file));
		(void)df_portable_device_files(t->device.id, (dd_view_string){media_folders, 3}, t->cancel, t->cancel_gen,
		                               &files);

		if (!df_cancelled(t->cancel, t->cancel_gen))
		{
			if (files.count == 0)
			{
				df_array_free(&files);
				t->status = DD_NOT_FOUND;
				if (t->device.unavailable.len == 0)
				{
					dd_string empty_msg = df_format1(df_tt(DF_T_IMPORT_DEVICE_EMPTY_FMT), dev_name,
					                                 dd_slice_of(t->error, sizeof t->error));
					(void)empty_msg;
				}
				else
				{
					dd_string unavail_msg = df_format2(df_tt(DF_T_IMPORT_DEVICE_UNAVAILABLE_FMT), dev_name,
					                                   t->device.unavailable, dd_slice_of(t->error, sizeof t->error));
					(void)unavail_msg;
				}
				import_analyze_post_done(t);
				return;
			}

			df_device_copy_ctx dc = {
				.device_id = t->device.id,
				.device_name = dev_name,
				.cancel = t->cancel,
				.cancel_gen = t->cancel_gen,
				.generation = t->generation,
			};

			df_device_staging staged = df_stage_device_files((df_portable_file_view){(const df_portable_file*)files.p,
			                                                                         files.count},
			                                                 &t->previous_imported, t->staging, device_copier_fn, &dc);
			df_array_free(&files);

			if (staged.short_of_space > 0)
			{
				t->status = DD_NO_MEMORY;
				const df_fmt_arg args[2] = {df_arg_text(dev_name), df_arg_size(staged.short_of_space)};
				(void)df_format(df_tt(DF_T_IMPORT_DEVICE_NO_SPACE_FMT), (df_fmt_args){args, 2},
				                dd_slice_of(t->error, sizeof t->error));
				df_device_staging_free(&staged);
				import_analyze_post_done(t);
				return;
			}

			if (staged.stopped != DD_OK && !df_cancelled(t->cancel, t->cancel_gen))
			{
				t->status = staged.stopped;
				snprintf(t->error, sizeof t->error, "device copy failed");
				df_device_staging_free(&staged);
				import_analyze_post_done(t);
				return;
			}

			t->left_on_device = staged.previously_imported;
			t->status = df_array_copy(&t->unreadable, &staged.unreadable);
			df_device_staging_free(&staged);
			if (t->status != DD_OK)
			{
				(void)df_text_copy(dd_slice_of(t->error, sizeof t->error), dd_status_name(t->status));
				import_analyze_post_done(t);
				return;
			}
			(void)sys_dir_create(t->staging, NULL);
			dd_string* stg_slot = (dd_string*)df_array_push(&t->import_root.folders);
			if (stg_slot != NULL)
			{
				*stg_slot = t->staging;
			}
			import_post_progress(t->generation, df_tt(DF_T_ANALYZING));
		}
		else
		{
			df_array_free(&files);
		}
	}

	df_array unlisted;
	df_array_init(&unlisted, sizeof(dd_string));
	df_array scan_items;
	df_array_init(&scan_items, sizeof(df_folder_scan_item));
	t->status = df_index_state_scan_roots(t->s->item_index, &t->import_root, true, true, t->cancel, t->cancel_gen,
	                                      &scan_items, &unlisted);
	if (unlisted.count > 0)
	{
		t->status = DD_IO;
		(void)df_format1(df_tt(DF_T_SCAN_INCOMPLETE_FMT), *(const dd_string*)df_array_at(&unlisted, 0),
		                 dd_slice_of(t->error, sizeof t->error));
	}
	else if (t->status == DD_OK)
	{
		t->status = df_import_analysis((df_folder_scan_item_view){(const df_folder_scan_item*)scan_items.p,
		                                                          scan_items.count},
		                               &t->options, &t->previous_imported, t->cancel, t->cancel_gen,
		                               &t->analysis_result);
		if (t->status == DD_OK)
		{
			t->status = df_import_mark_in_collection(t->s->item_index, &t->analysis_result, t->cancel, t->cancel_gen);
		}
	}
	if (t->status != DD_OK && t->error[0] == 0)
	{
		(void)df_text_copy(dd_slice_of(t->error, sizeof t->error), dd_status_name(t->status));
	}
	df_array_free(&unlisted);
	df_array_free(&scan_items);

	import_analyze_post_done(t);
}

static void import_analyze_db_worker(void* block)
{
	df_import_analyze_task* t = (df_import_analyze_task*)block;

	if (t->ignore_previous)
	{
		const df_database* db = df_app_database();
		if (db != NULL)
		{
			df_database_load_item_imports(db, &t->previous_imported);
		}
	}

	const dd_status st = df_async_post_owned(DF_QUEUE_WORK, import_analyze_work_worker, t, import_analyze_task_release);
	if (st != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("import analysis"), dd_status_name(st));
	}
}

void df_import_analyze(df_view_state* s)
{
	const df_settings* cfg = df_setting();
	char struct_buf[DF_LINE_CAP];
	df_import_options options = df_make_import_options(dd_slice_of(struct_buf, sizeof struct_buf));
	options.dest_folder = df_intern(options.dest_folder);
	options.source_filter = df_intern(options.source_filter);
	options.dest_structure = df_intern(options.dest_structure);

	df_portable_device device;
	memset(&device, 0, sizeof device);
	bool has_device = import_selected_device(&device);
	if (has_device)
	{
		options.is_move = false;
	}

	if (options.dest_folder.len == 0)
	{
		df_import_analysis_result_free(&state.analysis);
		df_import_analysis_result_init(&state.analysis);
		state.analysis_valid = false;
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_ERROR_INVALID_PATH));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
		return;
	}

	import_invalidate_analysis(s);

	char new_staging_buf[DF_PATH_CAP];
	dd_string new_staging = has_device ? df_device_staging_folder(&device,
	                                                              dd_slice_of(new_staging_buf, sizeof new_staging_buf))
	                                   : (dd_string){NULL, 0};
	if (!df_text_ieq(new_staging, df_cs(state.staging)))
	{
		import_clear_staging();
		(void)df_path_copy(dd_slice_of(state.staging, sizeof state.staging), new_staging);
	}
	state.left_on_device = 0;

	df_import_analyze_task* t = (df_import_analyze_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		df_log(df_cs("import analysis"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(t, 0, sizeof *t);
	t->s = s;
	df_array_init(&t->import_root.folders, sizeof(dd_string));
	df_array_init(&t->import_root.files, sizeof(dd_string));
	df_array_init(&t->import_root.excludes, sizeof(dd_string));
	df_item_import_set_init(&t->previous_imported);
	df_import_analysis_result_init(&t->analysis_result);
	df_array_init(&t->unreadable, sizeof(dd_string));

	if (state.select_other_folder)
	{
		dd_string* slot = (dd_string*)df_array_push(&t->import_root.folders);
		if (slot != NULL)
		{
			*slot = df_intern(df_cs(cfg->import.source_path));
		}
	}
	else
	{
		for (size_t i = 0; i < state.sources.count; ++i)
		{
			const df_import_source* src = (const df_import_source*)df_array_at(&state.sources, i);
			if (!src->selected)
			{
				continue;
			}
			if (src->path.len > 0)
			{
				dd_string* slot = (dd_string*)df_array_push(&t->import_root.folders);
				if (slot != NULL)
				{
					*slot = src->path;
				}
			}
			for (size_t j = 0; j < src->items.items.count; ++j)
			{
				const df_item* item = (const df_item*)df_array_at(&src->items.items, j);
				char path_buf[DF_PATH_CAP];
				dd_string p = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
				df_array* target = df_item_is_folder(item) ? &t->import_root.folders : &t->import_root.files;
				dd_string* slot = (dd_string*)df_array_push(target);
				if (slot != NULL)
				{
					*slot = p;
				}
			}
		}
	}

	t->has_device = has_device;
	t->device = device;
	t->staging = df_intern(df_cs(state.staging));
	t->options = options;
	t->ignore_previous = cfg->import.ignore_previous;

	df_view_list_begin_processing(&state.list, 0);
	t->generation = state.list.processing_generation;
	t->cancel = &state.list.processing_cancel;
	t->cancel_gen = state.list.processing_cancel_gen;
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_ANALYZING));

	const uint64_t generation = t->generation;
	const dd_status st = df_async_post_owned(DF_QUEUE_DATABASE, import_analyze_db_worker, t,
	                                         import_analyze_task_release);
	if (st != DD_OK)
	{
		if (state.list.processing_active && state.list.processing_generation == generation)
		{
			import_leave_processing();
		}
		if (!df_app_is_closing())
		{
			df_log(df_cs("import analysis"), dd_status_name(st));
		}
	}
}

/* ---- View Callbacks & Ops ------------------------------------------------------------------------------------ */

/* A commit of the text already set, as Enter and leaving the field send, keeps the analysis made for it. */
static bool import_edit_unchanged(const ui_event* e)
{
	const df_settings* cfg = df_setting();
	const char* const held = e->id == ID_IMPORT_SOURCE_EDIT      ? cfg->import.source_path
	                         : e->id == ID_IMPORT_DEST_EDIT      ? cfg->import.destination_path
	                         : e->id == ID_IMPORT_STRUCTURE_EDIT ? cfg->import.dest_folder_structure
	                                                             : NULL;
	return e->type == UI_EV_COMMIT && held != NULL && dd_string_eq(e->in.text, dd_string_cstr(held));
}

static uint32_t import_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_IMPORT))
	{
		return UI_DONE;
	}
	df_view_state* s = (df_view_state*)app;
	df_settings* cfg = df_setting();

	switch (e->type)
	{
	case UI_EV_OPENED:
		import_controls_from_settings();
		import_bind_columns();
		import_begin_discover_sources(s);
		return UI_DONE;

	case UI_EV_TOGGLE:
		if (e->id == ID_IMPORT_SOURCE_CHECK)
		{
			size_t idx = (size_t)e->item;
			if (idx < state.sources.count)
			{
				for (size_t i = 0; i < state.sources.count; ++i)
				{
					df_import_source* src = (df_import_source*)df_array_at(&state.sources, i);
					src->selected = (i == idx);
				}
				state.select_other_folder = false;
				import_sync_sources_ui();
				ui_update_view(view);
				import_invalidate_analysis(s);
			}
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_OTHER_CHECK)
		{
			state.select_other_folder = true;
			for (size_t i = 0; i < state.sources.count; ++i)
			{
				df_import_source* src = (df_import_source*)df_array_at(&state.sources, i);
				src->selected = false;
			}
			import_sync_sources_ui();
			ui_update_view(view);
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_IGNORE_PREV)
		{
			cfg->import.ignore_previous = e->in.value != 0;
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_SKIP_NON_MEDIA)
		{
			cfg->import.skip_non_media = e->in.value != 0;
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_MOVE)
		{
			cfg->import.is_move = e->in.value != 0;
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_SET_CREATED)
		{
			cfg->import.set_created_date = e->in.value != 0;
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		break;

	case UI_EV_SELECT:
		if (e->id == ID_IMPORT_COLLISION_RADIO && e->in.value >= 1 && e->in.value <= 4)
		{
			cfg->import.collision = (df_collision_policy)(e->in.value - 1);
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		break;

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (import_edit_unchanged(e))
		{
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_SOURCE_EDIT)
		{
			(void)df_path_copy(dd_slice_of(cfg->import.source_path, sizeof cfg->import.source_path), e->in.text);
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_DEST_EDIT)
		{
			(void)df_path_copy(dd_slice_of(cfg->import.destination_path, sizeof cfg->import.destination_path),
			                   e->in.text);
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_STRUCTURE_EDIT)
		{
			(void)df_text_copy(dd_slice_of(cfg->import.dest_folder_structure, sizeof cfg->import.dest_folder_structure),
			                   e->in.text);
			import_invalidate_analysis(s);
			return UI_DONE;
		}
		break;

	case UI_EV_PRESS:
		if (e->id == ID_IMPORT_SOURCE_BROWSE)
		{
			const pf_file_dialog dlg = {
				.kind = PF_DIALOG_FOLDER,
				.window = DF_WINDOW_MAIN,
				.view = view,
				.token = DF_IMPORT_BROWSE_SRC_TOKEN,
				.generation = view->generation,
				.title = df_tt(DF_T_IMPORT_OTHER_FOLDER),
				.folder = df_cs(cfg->import.source_path),
			};
			(void)pf_file_dialog_show(&dlg);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_DEST_BROWSE)
		{
			const pf_file_dialog dlg = {
				.kind = PF_DIALOG_FOLDER,
				.window = DF_WINDOW_MAIN,
				.view = view,
				.token = DF_IMPORT_BROWSE_DST_TOKEN,
				.generation = view->generation,
				.title = df_tt(DF_T_IMPORT_DEST_FOLDER),
				.folder = df_cs(cfg->import.destination_path),
			};
			(void)pf_file_dialog_show(&dlg);
			return UI_DONE;
		}
		if (e->id == ID_IMPORT_TEMPLATE_LINK)
		{
			(void)sys_open_url(DF_DOC_TEMPLATE_URL, NULL);
			return UI_DONE;
		}
		break;

	case UI_Q_COMPLETIONS:
		if (e->id == ID_IMPORT_STRUCTURE_EDIT)
		{
			static const char* templates[5] = {
				DF_DEFAULT_CUSTOM_FOLDER_STRUCTURE,
				"{artist}\\{album}",
				"{show}\\Season {season}",
				"{year}\\{created}",
				"{year}\\{country}",
			};
			for (size_t i = 0; i < 5; ++i)
			{
				ui_choice c = {.text = df_cs(templates[i]), .item = i + 1, .flags = UI_CHOICE_WHOLE};
				(void)ui_reply_choice(reply, &c);
			}
			return UI_ANSWERED;
		}
		break;

	case UI_EV_POSTED:
	{
		const pf_paths_block* blk = pf_paths_check(e->in.posted.payload);
		if (blk != NULL && !(blk->flags & PF_PATHS_CANCELLED) && blk->kind == PF_PATHS_FILES && pf_paths_count(blk) > 0)
		{
			dd_string picked = pf_paths_at(blk, 0);
			if (e->in.posted.token == DF_IMPORT_BROWSE_SRC_TOKEN)
			{
				(void)df_path_copy(dd_slice_of(cfg->import.source_path, sizeof cfg->import.source_path), picked);
				(void)df_text_copy(dd_slice_of(state.block.source_buf, sizeof state.block.source_buf), picked);
				ui_update(view, ID_IMPORT_SOURCE_EDIT);
				import_invalidate_analysis(s);
				return UI_DONE;
			}
			if (e->in.posted.token == DF_IMPORT_BROWSE_DST_TOKEN)
			{
				(void)df_path_copy(dd_slice_of(cfg->import.destination_path, sizeof cfg->import.destination_path),
				                   picked);
				(void)df_path_copy(dd_slice_of(state.block.dest_buf, sizeof state.block.dest_buf), picked);
				ui_update(view, ID_IMPORT_DEST_EDIT);
				import_invalidate_analysis(s);
				return UI_DONE;
			}
		}
		break;
	}

	default: break;
	}

	return df_view_list_handle_event(&state.list, e, reply);
}

static ui_view* import_view_get(void)
{
	return &state.block.view;
}

static void import_activate(df_view_state* s, ld_size extent)
{
	(void)s;
	(void)extent;
	df_view_list_init(&state.list, &state.block.view, ID_IMPORT_TABLE, 3);
	state.list.row_icons = true;
	df_view_list_activate(&state.list);

	if (!state.has_staging_lock)
	{
		char lock_buf[DF_NAME_CAP];
		dd_string lock_name = df_device_staging_lock_name(sys_process_id(), dd_slice_of(lock_buf, sizeof lock_buf));
		bool already_running = false;
		if (sys_instance_lock_acquire(lock_name, &state.staging_lock, &already_running, NULL) == DD_OK &&
		    !already_running)
		{
			state.has_staging_lock = true;
		}
	}

	/* plain data: what is left is cleared on the next activation */
	(void)df_async_post(DF_QUEUE_WORK, clear_abandoned_worker, (dd_view_u8){NULL, 0});
	import_controls_from_settings();
	import_bind_columns();
}

static void import_deactivate(df_view_state* s)
{
	(void)s;
	++state.sources_generation;
	df_view_list_abandon_processing(&state.list);
	df_view_list_deactivate(&state.list);
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	import_free_sources(&state.sources);
	df_array_init(&state.sources, sizeof(df_import_source));
	state.list.status[0] = 0;
	df_import_analysis_result_free(&state.analysis);
	df_import_analysis_result_init(&state.analysis);
	state.analysis_valid = false;
	import_clear_staging();
}

static void import_refresh(df_view_state* s)
{
	(void)s;
	import_controls_from_settings();
	ui_update_view(&state.block.view);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_COMMAND_STATE);
}

static void import_refresh_from_source(df_view_state* s)
{
	if (df_view_list_should_refresh_from_source(&state.list))
	{
		import_refresh(s);
	}
}

static void import_reload(df_view_state* s)
{
	if (state.list.processing_active && state.list.processing_generation == state.run_generation)
	{
		return;
	}
	df_import_analyze(s);
}

static bool import_can_exit(df_view_state* s)
{
	(void)s;
	return !state.list.processing_active;
}

static void import_on_confirm_exit_done(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK)
	{
		(void)df_view_list_cancel_processing(&state.list);
		df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
	}
}

static bool import_confirm_exit(df_view_state* s)
{
	(void)s;
	if (!state.list.processing_active)
	{
		return true;
	}
	df_view_list_confirm_exit_while_processing(&state.list, df_tt(DF_T_COMMAND_IMPORT), import_on_confirm_exit_done,
	                                           NULL);
	return false;
}

static void import_exit(df_view_state* s)
{
	if (!import_confirm_exit(s))
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static void import_cancel_operation(df_view_state* s)
{
	(void)s;
	(void)df_view_list_cancel_processing(&state.list);
}

static dd_string import_operation_name(df_view_state* s)
{
	(void)s;
	return df_tt(DF_T_COMMAND_IMPORT);
}

static dd_string import_title(df_view_state* s)
{
	(void)s;
	dd_string cmd = df_tt(DF_T_COMMAND_IMPORT);
	snprintf(state.title, sizeof state.title, "Diffractor: %.*s", (int)cmd.len, (const char*)cmd.p);
	return df_cs(state.title);
}

static dd_string import_status(df_view_state* s)
{
	(void)s;
	if (!state.analysis_valid && !state.list.processing_active && !state.list.showing_results &&
	    !state.list.rows.count && !state.list.status[0])
		return df_tt(state.list.empty_message);
	return df_cs(state.list.status);
}

static df_view_list* import_list(void)
{
	return &state.list;
}

static df_view_progress import_progress(df_view_state* s)
{
	(void)s;
	return df_view_list_progress(&state.list);
}

static const df_view_bars* import_bars(df_view_state* s)
{
	(void)s;
	const df_bar_entry bottom[2] = {df_bar_cmd(DF_CMD_IMPORT_ANALYZE), df_bar_cmd(DF_CMD_IMPORT_RUN)};
	state.bars = df_task_view_bars((df_bar_entry_view){bottom, 2});
	return &state.bars;
}

static const df_view_menu* import_context_menu(df_view_state* s, ld_pointf at)
{
	(void)at;
	state.context_menu = df_view_default_context_menu(import_bars(s));
	return &state.context_menu;
}

const df_view_ops df_view_import_ops = {
	.type = DF_VIEW_TYPE_IMPORT,
	.view = import_view_get,
	.fn = import_view_fn,
	.activate = import_activate,
	.deactivate = import_deactivate,
	.refresh = import_refresh,
	.refresh_from_source = import_refresh_from_source,
	.reload = import_reload,
	.can_exit = import_can_exit,
	.confirm_exit = import_confirm_exit,
	.exit = import_exit,
	.cancel_operation = import_cancel_operation,
	.operation_name = import_operation_name,
	.title = import_title,
	.status = import_status,
	.progress = import_progress,
	.list = import_list,
	.bars = import_bars,
	.context_menu = import_context_menu,
};

void df_import_reset(void)
{
	df_import_analysis_result_free(&state.analysis);
	df_import_analysis_result_init(&state.analysis);
	import_free_sources(&state.sources);
	df_array_init(&state.sources, sizeof(df_import_source));
	df_view_list_free(&state.list);
	if (state.has_staging_lock)
	{
		sys_instance_unlock(&state.staging_lock);
		state.has_staging_lock = false;
	}
	state.select_other_folder = false;
	state.analysis_valid = false;
	state.sources_generation = 0;
	state.run_generation = 0;
	state.staging[0] = 0;
	state.left_on_device = 0;
	state.title[0] = 0;
}
