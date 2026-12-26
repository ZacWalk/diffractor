// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Batch file rename view. Provides template-based renaming with preview,
// sequential numbering, metadata-driven naming patterns, and grouped sidecar recovery.

#include "view_rename.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_text.h"
#include "df_async.h"
#include "libdesktop/platform/shell.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "model_index.h"

#include <stdio.h>

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	RENAME_ID_TABLE = DF_COLLISION_RADIO_REPLACE + 1,
	RENAME_ID_PANEL,
	RENAME_ID_INFO_ICON,
	RENAME_ID_INFO_TITLE,
	RENAME_ID_INFO_DESC,
	RENAME_ID_SUMMARY,
	RENAME_ID_TEMPLATE_LABEL,
	RENAME_ID_TEMPLATE_EDIT,
	RENAME_ID_START_LABEL,
	RENAME_ID_START_EDIT,
	RENAME_ID_COLLISION_LABEL,
	RENAME_ID_COLLISION_RADIO,
	RENAME_ID_HELP_1,
	RENAME_ID_HELP_2,
	RENAME_ID_HELP_3,
	RENAME_ID_EXAMPLE_TITLE,
	RENAME_ID_EXAMPLE_2,
	RENAME_ID_EXAMPLE_3,
	RENAME_ID_EXAMPLE_4,
	RENAME_ID_MORE_LINK,
	RENAME_ID_SPLIT
};

/* ---- Static module state ------------------------------------------------------------------------------------- */

typedef struct df_view_rename_state
{
	ui_view view;
	ui_table_state table;
	ui_scroll_state panel_scroll;
	ui_split_state split;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_label_state info_title;
	ui_label_state info_desc;
	ui_label_state summary_label;
	char summary_buf[DF_LINE_CAP];
	ui_label_state template_label;
	ui_edit_state template_edit;
	char template_buf[DF_LINE_CAP];
	char template_undo[DF_LINE_CAP];
	ui_label_state start_label;
	ui_edit_state start_edit;
	char start_buf[DF_SHORT_TEXT_CAP];
	char start_undo[DF_SHORT_TEXT_CAP];
	ui_label_state collision_label;
	ui_radio_state collision_radio;
	ui_label_state help_1;
	ui_label_state help_2;
	ui_label_state help_3;
	ui_label_state example_title;
	ui_label_state example_2;
	ui_label_state example_3;
	ui_label_state example_4;
	ui_button_state more_link;
	ui_separator_state sep1;
	ui_separator_state sep2;

	df_view_list list;
	df_view_state* vs;
	df_array renames; /* df_rename_item */
	uint64_t analysis_generation;
	bool analysis_valid;
	bool reviewing;
	char title_buf[DF_LINE_CAP];
	void (*after_move_for_test)(dd_string source, dd_string destination);
} df_view_rename_state;

static uint32_t rename_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

static const ui_def rename_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = RENAME_ID_SPLIT,
     .state = offsetof(df_view_rename_state, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	{.kind = UI_TABLE,
     .id = RENAME_ID_TABLE,
     .flags = UI_SCROLL_SPLIT_RAIL,
     .state = offsetof(df_view_rename_state, table)},
	{.kind = UI_SCROLL,
     .id = RENAME_ID_PANEL,
     .pad = 8,
     .state = offsetof(df_view_rename_state, panel_scroll),
     .children = 1},
	{.kind = UI_COLUMN, .children = 18, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_view_rename_state, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = RENAME_ID_INFO_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_RENAME,
     .state = offsetof(df_view_rename_state, info_icon)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_INFO_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_RENAME_FILES,
     .state = offsetof(df_view_rename_state, info_title)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_INFO_DESC,
     .label = DF_T_RENAME_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, info_desc)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_SUMMARY,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, summary_label),
     .buffer = offsetof(df_view_rename_state, summary_buf),
     .capacity = sizeof(((df_view_rename_state*)0)->summary_buf)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_view_rename_state, sep1)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_TEMPLATE_LABEL,
     .label = DF_T_RENAME_TEMPLATE_LABEL,
     .state = offsetof(df_view_rename_state, template_label)},
	{.kind = UI_EDIT,
     .id = RENAME_ID_TEMPLATE_EDIT,
     .style = UI_EDIT_PATH,
     .state = offsetof(df_view_rename_state, template_edit),
     .buffer = offsetof(df_view_rename_state, template_buf),
     .capacity = sizeof(((df_view_rename_state*)0)->template_buf),
     .extra = offsetof(df_view_rename_state, template_undo),
     .extra_capacity = sizeof(((df_view_rename_state*)0)->template_undo)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_START_LABEL,
     .label = DF_T_RENAME_TEMPLATE_START_LABEL,
     .state = offsetof(df_view_rename_state, start_label)},
	{.kind = UI_EDIT,
     .id = RENAME_ID_START_EDIT,
     .state = offsetof(df_view_rename_state, start_edit),
     .buffer = offsetof(df_view_rename_state, start_buf),
     .capacity = sizeof(((df_view_rename_state*)0)->start_buf),
     .extra = offsetof(df_view_rename_state, start_undo),
     .extra_capacity = sizeof(((df_view_rename_state*)0)->start_undo)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_COLLISION_LABEL,
     .label = DF_T_COLLISION_POLICY_LABEL,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, collision_label)},
	{.kind = UI_RADIO,
     .id = RENAME_ID_COLLISION_RADIO,
     .style = UI_RADIO_COLUMN,
     .children = 4,
     .state = offsetof(df_view_rename_state, collision_radio)},
	{.kind = UI_LABEL, .id = DF_COLLISION_RADIO_BLOCK, .label = DF_T_COLLISION_BLOCK},
	{.kind = UI_LABEL, .id = DF_COLLISION_RADIO_SKIP, .label = DF_T_COLLISION_SKIP},
	{.kind = UI_LABEL, .id = DF_COLLISION_RADIO_AUTO_RENAME, .label = DF_T_COLLISION_RENAME},
	{.kind = UI_LABEL, .id = DF_COLLISION_RADIO_REPLACE, .label = DF_T_COLLISION_REPLACE},
	{.kind = UI_SEPARATOR, .state = offsetof(df_view_rename_state, sep2)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_HELP_1,
     .label = DF_T_RENAME_HELP_TEMPLATE_1,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, help_1)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_HELP_2,
     .label = DF_T_RENAME_HELP_TEMPLATE_2,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, help_2)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_HELP_3,
     .label = DF_T_RENAME_HELP_TEMPLATE_3,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, help_3)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_EXAMPLE_TITLE,
     .label = DF_T_FOR_EXAMPLE,
     .state = offsetof(df_view_rename_state, example_title)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_EXAMPLE_2,
     .label = DF_T_RENAME_HELP_TEMPLATE_EXAMPLE_2,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, example_2)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_EXAMPLE_3,
     .label = DF_T_RENAME_HELP_TEMPLATE_EXAMPLE_3,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, example_3)},
	{.kind = UI_LABEL,
     .id = RENAME_ID_EXAMPLE_4,
     .label = DF_T_RENAME_HELP_TEMPLATE_EXAMPLE_4,
     .flags = UI_WRAP,
     .state = offsetof(df_view_rename_state, example_4)},
	{.kind = UI_BUTTON,
     .id = RENAME_ID_MORE_LINK,
     .style = UI_BUTTON_LINK,
     .label = DF_T_MORE_TEMPLATE_INFORMATION,
     .state = offsetof(df_view_rename_state, more_link)},
};

static df_view_rename_state state = {
	.view = {.def = rename_def,
             .count = (uint32_t)(sizeof rename_def / sizeof rename_def[0]),
             .size = (uint32_t)sizeof(df_view_rename_state),
             .name = DD_STR("rename")},
};

static bool state_initialized = false;
static uint32_t temp_seq = 0;

static void ensure_init(void)
{
	if (state_initialized)
	{
		return;
	}
	state_initialized = true;
	df_view_list_init(&state.list, &state.view, RENAME_ID_TABLE, 3);
	const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_OLD_NAME, DF_TEXT_EMPTY, DF_T_NEW_NAME, DF_TEXT_EMPTY,
	                                             DF_TEXT_EMPTY};
	df_view_list_set_columns(&state.list, titles, NULL, DF_T_NO_ITEMS_SELECTED_MESSAGE);
	df_array_init(&state.renames, sizeof(df_rename_item));
}

/* ---- Move & recovery helpers --------------------------------------------------------------------------------- */

static void notify_rename_after_move(dd_string source, dd_string destination)
{
	if (state.after_move_for_test != NULL)
	{
		state.after_move_for_test(source, destination);
	}
}

static dd_status move_file_op(dd_string from, dd_string to, bool fail_if_exists, dd_error* err)
{
	sys_transfer_options opts;
	memset(&opts, 0, sizeof opts);
	opts.fail_if_exists = fail_if_exists;
	sys_transfer_result tr;
	memset(&tr, 0, sizeof tr);
	uint8_t scratch_buf[8192];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf));
	const dd_status st = sys_move_item(from, to, &opts, &scratch, &tr, err);
	dd_arena_free(&scratch);
	return st;
}

static dd_string make_temp_path(dd_string ext, dd_string folder, dd_slice_u8 out)
{
	const uint32_t seq = sys_atomic_add_u32(&temp_seq, 1u);
	char name[128];
	const int n = snprintf(name, sizeof name, "df_ren_%u%.*s", seq, (int)ext.len, (const char*)ext.p);
	const dd_string name_str = n > 0 ? dd_string_make((const uint8_t*)name, (size_t)n) : df_cs("df_ren_tmp");
	const dd_string combined = df_path_combine(folder, name_str, out);
	if (combined.len > 0)
	{
		if (combined.len < out.len)
		{
			out.p[combined.len] = '\0';
		}
		return combined;
	}
	return df_text_copy(out, name_str);
}

static void log_recovery_failed(dd_string expected_path, dd_string surviving_path, dd_status err_status,
                                const dd_error* err, dd_slice_u8 out_msg)
{
	char buf[DF_MESSAGE_CAP];
	const int n = snprintf(buf, sizeof buf, "Could not restore %.*s; surviving path is %.*s. (%d: %s)",
	                       (int)expected_path.len, (const char*)expected_path.p, (int)surviving_path.len,
	                       (const char*)surviving_path.p, (int)err_status, err != NULL ? err->text : "");
	const dd_string msg = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : df_string_empty();
	df_log(df_cs("move_rename_path"), msg);
	if (out_msg.p != NULL && out_msg.len > 0)
	{
		df_text_copy(out_msg, msg);
	}
}

static dd_status move_rename_path(dd_string source, dd_string destination, bool fail_if_exists, bool is_folder,
                                  dd_slice_u8 out_err)
{
	dd_error err;
	memset(&err, 0, sizeof err);

	if (is_folder)
	{
		if (dd_string_eq(source, destination))
		{
			return DD_OK;
		}
		if (txt_icmp(source, destination) != 0)
		{
			const dd_status st = move_file_op(source, destination, false, &err);
			if (st != DD_OK && out_err.len > 0)
			{
				df_text_copy(out_err, dd_string_cstr(err.text));
			}
			return st;
		}

		const dd_string parent = sys_path_folder(destination);
		char tmp_buf[DF_PATH_CAP];
		const dd_string temporary = make_temp_path(df_string_empty(), parent, dd_slice_of(tmp_buf, sizeof tmp_buf));
		dd_status st = move_file_op(source, temporary, true, &err);
		if (st == DD_OK)
		{
			notify_rename_after_move(source, temporary);
			st = move_file_op(temporary, destination, false, &err);
			if (st == DD_OK)
			{
				notify_rename_after_move(temporary, destination);
			}
			else
			{
				dd_error rb_err;
				memset(&rb_err, 0, sizeof rb_err);
				const dd_status rb = move_file_op(temporary, source, true, &rb_err);
				if (rb == DD_OK)
				{
					notify_rename_after_move(temporary, source);
					if (out_err.len > 0)
					{
						df_text_copy(out_err, dd_string_cstr(err.text));
					}
				}
				else
				{
					log_recovery_failed(source, temporary, rb, &rb_err, out_err);
					return rb;
				}
			}
		}
		else if (out_err.len > 0)
		{
			df_text_copy(out_err, dd_string_cstr(err.text));
		}
		return st;
	}

	if (txt_icmp(source, destination) != 0 || dd_string_eq(source, destination))
	{
		const dd_status st = move_file_op(source, destination, fail_if_exists, &err);
		if (st == DD_OK)
		{
			notify_rename_after_move(source, destination);
		}
		else if (out_err.len > 0)
		{
			df_text_copy(out_err, dd_string_cstr(err.text));
		}
		return st;
	}

	const dd_string ext = sys_path_extension(source);
	const dd_string folder = sys_path_folder(source);
	char tmp_buf[DF_PATH_CAP];
	const dd_string temporary = make_temp_path(ext, folder, dd_slice_of(tmp_buf, sizeof tmp_buf));
	dd_status st = move_file_op(source, temporary, true, &err);
	if (st == DD_OK)
	{
		notify_rename_after_move(source, temporary);
		st = move_file_op(temporary, destination, fail_if_exists, &err);
		if (st == DD_OK)
		{
			notify_rename_after_move(temporary, destination);
		}
		else
		{
			dd_error rb_err;
			memset(&rb_err, 0, sizeof rb_err);
			const dd_status rb = move_file_op(temporary, source, true, &rb_err);
			if (rb == DD_OK)
			{
				notify_rename_after_move(temporary, source);
				if (out_err.len > 0)
				{
					df_text_copy(out_err, dd_string_cstr(err.text));
				}
			}
			else
			{
				log_recovery_failed(source, temporary, rb, &rb_err, out_err);
				return rb;
			}
		}
	}
	else if (out_err.len > 0)
	{
		df_text_copy(out_err, dd_string_cstr(err.text));
	}
	return st;
}

/* ---- Analysis worker ----------------------------------------------------------------------------------------- */

typedef struct rename_analyze_work
{
	df_array sources; /* df_rename_source */
	char name_template[DF_LINE_CAP];
	int32_t start_seq;
	df_collision_policy policy;
	uint64_t generation;
	char completion_status[DF_LINE_CAP];
} rename_analyze_work;

typedef struct rename_analyze_done
{
	df_array* renames; /* heap-allocated df_array of df_rename_item */
	uint64_t generation;
	char completion_status[DF_LINE_CAP];
} rename_analyze_done;

static void rename_analyze_done_release(void* block)
{
	rename_analyze_done* done = (rename_analyze_done*)block;
	if (done->renames != NULL)
	{
		df_rename_items_free(done->renames);
		dd_free(df_alloc(), done->renames, sizeof(df_array));
	}
	dd_free(df_alloc(), done, sizeof(rename_analyze_done));
}

static void rename_analyze_work_release(void* block)
{
	rename_analyze_work* work = (rename_analyze_work*)block;
	df_rename_sources_free(&work->sources);
	dd_free(df_alloc(), work, sizeof(rename_analyze_work));
}

static void on_analyze_ui(void* block)
{
	rename_analyze_done* done = (rename_analyze_done*)block;

	if (done->generation == state.analysis_generation)
	{
		static const uint32_t error_text_color = UINT32_C(0xFF2B1CE0);
		static const uint32_t rename_text_color = UINT32_C(0xFFD47800);

		df_array rows;
		df_array_init(&rows, sizeof(df_list_row));
		(void)df_array_reserve(&rows, done->renames->count);

		const df_rename_item* items = (const df_rename_item*)done->renames->p;
		for (size_t i = 0; i < done->renames->count; ++i)
		{
			df_list_row* r = (df_list_row*)df_array_push(&rows);
			if (r == NULL)
			{
				break;
			}
			df_text_copy(dd_slice_of(r->col[0], DF_LINE_CAP), items[i].original_name);
			df_text_copy(dd_slice_of(r->col[2], DF_LINE_CAP), items[i].new_name);
			r->text_color[2] = items[i].valid ? rename_text_color : error_text_color;
			if (items[i].valid && !items[i].noop)
			{
				r->icons[1] = DF_ICON_NEXT;
			}
			r->work_index = (int32_t)i;
		}

		(void)df_view_list_review_rows(&state.list, (df_list_row_view){(const df_list_row*)rows.p, rows.count});
		df_array_free(&rows);

		df_rename_items_free(&state.renames);
		state.renames = *done->renames;
		dd_free(df_alloc(), done->renames, sizeof(df_array));
		done->renames = NULL;

		state.analysis_valid = true;
		state.reviewing = false;
		df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), dd_string_cstr(done->completion_status));

		const df_rename_item_view rv = {(const df_rename_item*)state.renames.p, state.renames.count};
		const int32_t collisions = df_count_rename_collisions(rv, df_setting()->rename.collision);
		char sum_buf[DF_LINE_CAP];
		const dd_string summary = df_format_collision_summary(df_setting()->rename.collision, collisions,
		                                                      dd_slice_of(sum_buf, sizeof sum_buf));
		if (summary.len > 0)
		{
			df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs("   "));
			df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), summary);
		}
		else
		{
			char blk_buf[DF_LINE_CAP];
			const dd_string blocked = df_view_rename_run_blocked_reason(dd_slice_of(blk_buf, sizeof blk_buf));
			if (blocked.len > 0)
			{
				df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs("   "));
				df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), blocked);
			}
		}

		df_text_copy(dd_slice_of(state.list.review_status, sizeof state.list.review_status),
		             dd_string_cstr(state.list.status));
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER |
		                         DF_VIEW_INVALID_COMMAND_STATE);
	}

	rename_analyze_done_release(done);
}

static void on_analyze_worker(void* block)
{
	rename_analyze_work* work = (rename_analyze_work*)block;

	df_array* renames = (df_array*)dd_alloc(df_alloc(), sizeof(df_array));
	if (renames != NULL)
	{
		df_array_init(renames, sizeof(df_rename_item));
		(void)df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)work->sources.p,
		                                                                work->sources.count},
		                                        dd_string_cstr(work->name_template), work->start_seq, work->policy,
		                                        renames);

		rename_analyze_done* done = (rename_analyze_done*)dd_alloc(df_alloc(), sizeof(rename_analyze_done));
		if (done != NULL)
		{
			done->renames = renames;
			done->generation = work->generation;
			df_text_copy(dd_slice_of(done->completion_status, sizeof done->completion_status),
			             dd_string_cstr(work->completion_status));

			/* Refused, the analysis is released: no window is open to show it. */
			(void)df_ui_post_owned(on_analyze_ui, done, rename_analyze_done_release);
		}
		else
		{
			df_rename_items_free(renames);
			dd_free(df_alloc(), renames, sizeof(df_array));
		}
	}

	rename_analyze_work_release(work);
}

/* ---- Execution worker ---------------------------------------------------------------------------------------- */

typedef struct rename_run_work
{
	df_array renames; /* df_rename_item (cloned with sidecars) */
	df_view_command_status* status;
	char first_recovery_error[DF_MESSAGE_CAP];
	char item_error[DF_MESSAGE_CAP];
	char retry_error[DF_MESSAGE_CAP];
} rename_run_work;

typedef struct parked_path
{
	dd_string original;  /* interned */
	dd_string temporary; /* interned */
	bool is_folder;
} parked_path;

typedef struct moved_sidecar
{
	dd_string source;      /* interned */
	dd_string destination; /* interned */
} moved_sidecar;

typedef struct recovery_member
{
	dd_string original; /* interned */
	dd_string current;  /* interned */
	dd_string reviewed; /* interned */
	bool is_folder;
} recovery_member;

typedef struct rename_ui_finish_payload
{
	df_array* renamed_from;
	df_array* renamed_to;
	df_array* folder_moves;
} rename_ui_finish_payload;

static void rename_moves_free(df_array* renamed_from, df_array* renamed_to, df_array* folder_moves)
{
	df_array_free(renamed_from);
	df_array_free(renamed_to);
	df_array_free(folder_moves);
	dd_free(df_alloc(), renamed_from, sizeof(df_array));
	dd_free(df_alloc(), renamed_to, sizeof(df_array));
	dd_free(df_alloc(), folder_moves, sizeof(df_array));
}

static void rename_ui_finish_release(void* block)
{
	rename_ui_finish_payload* p = (rename_ui_finish_payload*)block;
	rename_moves_free(p->renamed_from, p->renamed_to, p->folder_moves);
	dd_free(df_alloc(), p, sizeof(rename_ui_finish_payload));
}

static void on_rename_finish_ui(void* block)
{
	rename_ui_finish_payload* p = (rename_ui_finish_payload*)block;

	df_view_state* vs = state.vs != NULL ? state.vs : df_view_state_instance();
	if (p->folder_moves->count > 0)
	{
		df_view_state_move_changed_folders(vs, (df_folder_move_view){(const df_folder_move*)p->folder_moves->p,
		                                                             p->folder_moves->count});
	}
	if (p->renamed_from->count > 0)
	{
		df_view_state_move_changed_files(vs,
		                                 (dd_view_string){(const dd_string*)p->renamed_from->p, p->renamed_from->count},
		                                 (dd_view_string){(const dd_string*)p->renamed_to->p, p->renamed_to->count});
	}
	df_view_state_record_change(vs, DF_ICON_RENAME, df_tt(DF_T_COMMAND_RENAME),
	                            (dd_view_string){(const dd_string*)p->renamed_to->p, p->renamed_to->count});

	rename_ui_finish_release(p);
}

static bool reviewed_file_unchanged(dd_string path, const sys_file_info* reviewed, bool existed)
{
	if (existed)
	{
		return df_unchanged_since_analysis(path, reviewed->modified, reviewed->size);
	}
	sys_file_info info;
	return sys_path_info(path, &info, NULL) != DD_OK;
}

static uint64_t path_key_hash(dd_string path, bool is_folder)
{
	uint8_t scratch_buf[DF_PATH_CAP];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_of(scratch_buf, sizeof scratch_buf));
	const dd_string k = df_rename_path_key(path, is_folder, &arena);
	const uint64_t h = df_hash_string_nocase(k);
	dd_arena_free(&arena);
	return h;
}

static void add_unique_folder(df_array* folders, df_hash* seen, dd_string folder)
{
	if (folder.len == 0)
	{
		return;
	}
	const uint64_t h = df_hash_string_nocase(folder);
	if (df_hash_get(seen, h, NULL))
	{
		return;
	}
	(void)df_hash_put(seen, h, 1u);
	dd_string* slot = (dd_string*)df_array_push(folders);
	if (slot != NULL)
	{
		*slot = df_intern(folder);
	}
}

static dd_string current_parked_path(const df_array* parked, const df_hash* parked_map, dd_string path, bool is_folder)
{
	uint64_t idx_plus_1 = 0;
	if (df_hash_get(parked_map, path_key_hash(path, is_folder), &idx_plus_1) && idx_plus_1 > 0)
	{
		const parked_path* pp = (const parked_path*)df_array_at(parked, (size_t)(idx_plus_1 - 1));
		return pp->temporary;
	}
	return path;
}

static dd_status free_destination(const df_hash* vacating, df_array* parked, df_hash* parked_map, dd_string destination,
                                  bool is_folder, dd_slice_u8 err_buf)
{
	const uint64_t key = path_key_hash(destination, is_folder);
	if (!df_hash_get(vacating, key, NULL) || df_hash_get(parked_map, key, NULL))
	{
		return DD_OK;
	}
	if (!df_rename_path_exists(destination, is_folder))
	{
		return DD_OK;
	}

	const dd_string ext = is_folder ? df_string_empty() : sys_path_extension(destination);
	const dd_string folder = sys_path_folder(destination);
	char tmp_buf[DF_PATH_CAP];
	const dd_string temporary = make_temp_path(ext, folder, dd_slice_of(tmp_buf, sizeof tmp_buf));
	const dd_status st = move_rename_path(destination, temporary, true, is_folder, err_buf);
	if (st == DD_OK)
	{
		parked_path* pp = (parked_path*)df_array_push(parked);
		if (pp != NULL)
		{
			pp->original = df_intern(destination);
			pp->temporary = df_intern(temporary);
			pp->is_folder = is_folder;
			(void)df_hash_put(parked_map, key, (uint64_t)parked->count);
		}
	}
	return st;
}

static void format_rollback_error(dd_slice_u8 out, const moved_sidecar* sidecar, dd_string detail)
{
	(void)df_text_copy(out, df_cs("Could not restore "));
	(void)df_text_append(out, sidecar->source);
	(void)df_text_append(out, df_cs("; surviving path is "));
	(void)df_text_append(out, sidecar->destination);
	(void)df_text_append(out, df_cs(". "));
	(void)df_text_append(out, detail);
}

static void execute_rename_work(rename_run_work* work)
{
	const df_status_sink sink = df_view_command_status_sink(work->status);
	const df_rename_item* renames = (const df_rename_item*)work->renames.p;
	const size_t rename_count = work->renames.count;

	for (size_t i = 0; i < rename_count; ++i)
	{
		const df_rename_item* r = &renames[i];
		if (!df_rename_path_exists(r->source, r->is_folder) ||
		    df_rename_path_exists(r->destination, r->is_folder) != r->destination_exists)
		{
			sink.complete(sink.ctx, df_tt(DF_T_SYNC_ANALYSIS_CHANGED));
			return;
		}
		if (!r->is_folder)
		{
			const bool src_existed = r->source_attributes.size != 0 || r->source_attributes.modified != 0;
			const bool dst_existed = r->destination_exists;
			if (!reviewed_file_unchanged(r->source, &r->source_attributes, src_existed) ||
			    !reviewed_file_unchanged(r->destination, &r->destination_attributes, dst_existed))
			{
				sink.complete(sink.ctx, df_tt(DF_T_SYNC_ANALYSIS_CHANGED));
				return;
			}
		}
		const df_rename_sidecar* scs = (const df_rename_sidecar*)r->sidecars.p;
		for (size_t si = 0; si < r->sidecars.count; ++si)
		{
			if (!df_rename_path_exists(scs[si].source, false) ||
			    df_rename_path_exists(scs[si].destination, false) != scs[si].destination_exists ||
			    !reviewed_file_unchanged(scs[si].source, &scs[si].source_attributes, true) ||
			    !reviewed_file_unchanged(scs[si].destination, &scs[si].destination_attributes,
			                             scs[si].destination_exists))
			{
				sink.complete(sink.ctx, df_tt(DF_T_SYNC_ANALYSIS_CHANGED));
				return;
			}
		}
	}

	{
		df_hash vacating;
		df_hash_init(&vacating);
		for (size_t i = 0; i < rename_count; ++i)
		{
			const df_rename_item* r = &renames[i];
			const uint64_t src_key = path_key_hash(r->source, r->is_folder);
			const uint64_t dst_key = path_key_hash(r->destination, r->is_folder);
			if (r->noop || src_key == dst_key)
			{
				continue;
			}
			(void)df_hash_put(&vacating, src_key, 1u);
			const df_rename_sidecar* scs = (const df_rename_sidecar*)r->sidecars.p;
			for (size_t si = 0; si < r->sidecars.count; ++si)
			{
				if (txt_icmp(scs[si].source, scs[si].destination) != 0)
				{
					(void)df_hash_put(&vacating, path_key_hash(scs[si].source, false), 1u);
				}
			}
		}

		df_array parked;
		df_array_init(&parked, sizeof(parked_path));
		df_hash parked_map;
		df_hash_init(&parked_map);

		df_array scan_folders;
		df_array_init(&scan_folders, sizeof(dd_string));
		df_hash scan_seen;
		df_hash_init(&scan_seen);

		df_array* renamed_from = (df_array*)dd_alloc(df_alloc(), sizeof(df_array));
		df_array* renamed_to = (df_array*)dd_alloc(df_alloc(), sizeof(df_array));
		df_array* folder_moves = (df_array*)dd_alloc(df_alloc(), sizeof(df_array));
		df_array_init(renamed_from, sizeof(dd_string));
		df_array_init(renamed_to, sizeof(dd_string));
		df_array_init(folder_moves, sizeof(df_folder_move));

		const dd_slice_u8 first_error = dd_slice_of(work->first_recovery_error, sizeof work->first_recovery_error);
		const dd_slice_u8 move_error = dd_slice_of(work->item_error, sizeof work->item_error);
		const dd_slice_u8 retry_error = dd_slice_of(work->retry_error, sizeof work->retry_error);
		work->first_recovery_error[0] = '\0';

		for (size_t i = 0; i < rename_count; ++i)
		{
			const df_rename_item* r = &renames[i];
			sink.start_item(sink.ctx, r->original_name);
			if (sink.is_canceled(sink.ctx))
			{
				sink.end_item(sink.ctx, r->original_name, DF_ITEM_CANCEL);
				continue;
			}
			if (r->noop)
			{
				sink.end_item(sink.ctx, r->original_name, DF_ITEM_IGNORE);
				continue;
			}

			df_array moved_sidecars;
			df_array_init(&moved_sidecars, sizeof(moved_sidecar));
			dd_status st = DD_OK;
			work->item_error[0] = '\0';

			df_array touched;
			df_array_init(&touched, sizeof(dd_string));
			df_hash touched_seen;
			df_hash_init(&touched_seen);
			add_unique_folder(&touched, &touched_seen, sys_path_folder(r->source));
			add_unique_folder(&touched, &touched_seen, sys_path_folder(r->destination));

			const df_rename_sidecar* scs = (const df_rename_sidecar*)r->sidecars.p;
			for (size_t si = 0; si < r->sidecars.count; ++si)
			{
				add_unique_folder(&touched, &touched_seen, sys_path_folder(scs[si].source));
				add_unique_folder(&touched, &touched_seen, sys_path_folder(scs[si].destination));

				st = free_destination(&vacating, &parked, &parked_map, scs[si].destination, false, move_error);
				if (st != DD_OK)
				{
					break;
				}
				const dd_string cur = current_parked_path(&parked, &parked_map, scs[si].source, false);
				st = move_rename_path(cur, scs[si].destination, r->policy != DF_COLLISION_REPLACE, false, move_error);
				if (st != DD_OK)
				{
					break;
				}
				(void)df_hash_remove(&parked_map, path_key_hash(scs[si].source, false));
				moved_sidecar* ms = (moved_sidecar*)df_array_push(&moved_sidecars);
				if (ms != NULL)
				{
					ms->source = scs[si].source;
					ms->destination = scs[si].destination;
				}
			}

			if (st == DD_OK)
			{
				st = free_destination(&vacating, &parked, &parked_map, r->destination, r->is_folder, move_error);
			}
			if (st == DD_OK)
			{
				const dd_string cur = current_parked_path(&parked, &parked_map, r->source, r->is_folder);
				st = move_rename_path(cur, r->destination, r->policy != DF_COLLISION_REPLACE, r->is_folder, move_error);
				if (st == DD_OK)
				{
					(void)df_hash_remove(&parked_map, path_key_hash(r->source, r->is_folder));
				}
			}

			if (st != DD_OK)
			{
				const moved_sidecar* msc = (const moved_sidecar*)moved_sidecars.p;
				for (size_t mi = moved_sidecars.count; mi > 0; --mi)
				{
					const moved_sidecar* sidecar = &msc[mi - 1];
					work->retry_error[0] = '\0';
					const dd_status rb = move_rename_path(sidecar->destination, sidecar->source, true, false,
					                                      retry_error);
					if (rb != DD_OK && work->first_recovery_error[0] == '\0')
					{
						format_rollback_error(first_error, sidecar, df_cs(work->retry_error));
					}
				}
				if (work->first_recovery_error[0] == '\0')
				{
					(void)df_text_copy(first_error, df_cs(work->item_error));
				}
				const dd_string* tf = (const dd_string*)touched.p;
				for (size_t ti = 0; ti < touched.count; ++ti)
				{
					add_unique_folder(&scan_folders, &scan_seen, tf[ti]);
				}
				sink.end_item(sink.ctx, r->original_name, DF_ITEM_FAIL);
			}
			else
			{
				add_unique_folder(&scan_folders, &scan_seen, sys_path_folder(r->source));
				add_unique_folder(&scan_folders, &scan_seen, sys_path_folder(r->destination));
				if (r->is_folder)
				{
					df_folder_move* fm = (df_folder_move*)df_array_push(folder_moves);
					if (fm != NULL)
					{
						fm->from = r->source;
						fm->to = r->destination;
					}
				}
				else
				{
					dd_string* f = (dd_string*)df_array_push(renamed_from);
					dd_string* t = (dd_string*)df_array_push(renamed_to);
					if (f != NULL)
					{
						*f = r->source;
					}
					if (t != NULL)
					{
						*t = r->destination;
					}
				}
				sink.end_item(sink.ctx, r->original_name, DF_ITEM_SUCCESS);
			}

			df_array_free(&touched);
			df_hash_free(&touched_seen);
			df_array_free(&moved_sidecars);
		}

		/* Recover any parked paths whole-group. */
		for (size_t i = 0; i < rename_count; ++i)
		{
			const df_rename_item* r = &renames[i];
			bool any_parked = df_hash_get(&parked_map, path_key_hash(r->source, r->is_folder), NULL);
			const df_rename_sidecar* scs = (const df_rename_sidecar*)r->sidecars.p;
			if (!any_parked)
			{
				for (size_t si = 0; si < r->sidecars.count; ++si)
				{
					if (df_hash_get(&parked_map, path_key_hash(scs[si].source, false), NULL))
					{
						any_parked = true;
						break;
					}
				}
			}
			if (!any_parked)
			{
				continue;
			}

			df_array group;
			df_array_init(&group, sizeof(recovery_member));
			recovery_member* prim = (recovery_member*)df_array_push(&group);
			if (prim != NULL)
			{
				prim->original = r->source;
				prim->current = current_parked_path(&parked, &parked_map, r->source, r->is_folder);
				prim->reviewed = r->destination;
				prim->is_folder = r->is_folder;
			}
			for (size_t si = 0; si < r->sidecars.count; ++si)
			{
				recovery_member* gm = (recovery_member*)df_array_push(&group);
				if (gm != NULL)
				{
					gm->original = scs[si].source;
					gm->current = current_parked_path(&parked, &parked_map, scs[si].source, false);
					gm->reviewed = scs[si].destination;
					gm->is_folder = false;
				}
			}

			recovery_member* members = (recovery_member*)group.p;
			bool recovered = false;
			for (int32_t attempt = 0; attempt < 2 && !recovered; ++attempt)
			{
				bool free_ok = true;
				for (size_t gi = 0; gi < group.count; ++gi)
				{
					const dd_string target = attempt == 0 ? members[gi].original : members[gi].reviewed;
					if (path_key_hash(members[gi].current, members[gi].is_folder) !=
					        path_key_hash(target, members[gi].is_folder) &&
					    df_rename_path_exists(target, members[gi].is_folder))
					{
						free_ok = false;
						break;
					}
				}
				if (!free_ok)
				{
					continue;
				}
				bool all_ok = true;
				for (size_t gi = 0; gi < group.count; ++gi)
				{
					const dd_string target = attempt == 0 ? members[gi].original : members[gi].reviewed;
					add_unique_folder(&scan_folders, &scan_seen, sys_path_folder(members[gi].current));
					add_unique_folder(&scan_folders, &scan_seen, sys_path_folder(target));
					if (path_key_hash(members[gi].current, members[gi].is_folder) ==
					    path_key_hash(target, members[gi].is_folder))
					{
						continue;
					}
					if (move_rename_path(members[gi].current, target, true, members[gi].is_folder, retry_error) !=
					    DD_OK)
					{
						all_ok = false;
						break;
					}
					members[gi].current = target;
				}
				recovered = all_ok;
			}

			if (!recovered)
			{
				const dd_string prim_folder = sys_path_folder(members[0].original);
				const dd_string prim_name = sys_path_file_name(members[0].original);
				const dd_string base = members[0].is_folder ? prim_name : df_path_stem(members[0].original);
				const dd_string ext = members[0].is_folder ? df_string_empty()
				                                           : sys_path_extension(members[0].original);

				df_array cand_targets;
				df_array_init(&cand_targets, sizeof(dd_string));
				for (size_t gi = 0; gi < group.count; ++gi)
				{
					dd_string* slot = (dd_string*)df_array_push(&cand_targets);
					if (slot != NULL)
					{
						*slot = df_string_empty();
					}
				}

				for (int32_t suffix = 2; suffix < 10000 && !recovered && cand_targets.count == group.count; ++suffix)
				{
					char cand0_name[DF_NAME_CAP];
					const int n0 = snprintf(cand0_name, sizeof cand0_name, "%.*s (%" PRId32 ")%.*s", (int)base.len,
					                        (const char*)base.p, suffix, (int)ext.len,
					                        ext.p != NULL ? (const char*)ext.p : "");
					if (n0 <= 0 || (size_t)n0 >= sizeof cand0_name)
					{
						break;
					}
					uint8_t cand0_buf[DF_PATH_CAP];
					const dd_string cand0 = df_path_combine(prim_folder,
					                                        dd_string_make((const uint8_t*)cand0_name, (size_t)n0),
					                                        dd_slice_of(cand0_buf, sizeof cand0_buf));
					if (cand0.len == 0)
					{
						break;
					}
					dd_string* targets = (dd_string*)cand_targets.p;
					targets[0] = df_intern(cand0);
					for (size_t gi = 1; gi < group.count; ++gi)
					{
						const dd_string g_ext = sys_path_extension(members[gi].original);
						char cand_sc[DF_PATH_CAP];
						const int ns = snprintf(cand_sc, sizeof cand_sc, "%.*s (%" PRId32 ")%.*s", (int)base.len,
						                        (const char*)base.p, suffix, (int)g_ext.len,
						                        g_ext.p != NULL ? (const char*)g_ext.p : "");
						if (ns <= 0 || (size_t)ns >= sizeof cand_sc)
						{
							targets[gi] = df_string_empty();
							continue;
						}
						uint8_t sc_buf[DF_PATH_CAP];
						targets[gi] = df_intern(df_path_combine(prim_folder,
						                                        dd_string_make((const uint8_t*)cand_sc, (size_t)ns),
						                                        dd_slice_of(sc_buf, sizeof sc_buf)));
					}

					bool free_ok = true;
					for (size_t gi = 0; gi < group.count; ++gi)
					{
						if (targets[gi].len == 0 || (path_key_hash(members[gi].current, members[gi].is_folder) !=
						                                 path_key_hash(targets[gi], members[gi].is_folder) &&
						                             df_rename_path_exists(targets[gi], members[gi].is_folder)))
						{
							free_ok = false;
							break;
						}
					}
					if (!free_ok)
					{
						continue;
					}

					bool all_ok = true;
					for (size_t gi = 0; gi < group.count; ++gi)
					{
						add_unique_folder(&scan_folders, &scan_seen, sys_path_folder(members[gi].current));
						add_unique_folder(&scan_folders, &scan_seen, sys_path_folder(targets[gi]));
						if (path_key_hash(members[gi].current, members[gi].is_folder) ==
						    path_key_hash(targets[gi], members[gi].is_folder))
						{
							continue;
						}
						if (move_rename_path(members[gi].current, targets[gi], true, members[gi].is_folder,
						                     retry_error) != DD_OK)
						{
							all_ok = false;
							break;
						}
						members[gi].current = targets[gi];
					}
					if (all_ok)
					{
						recovered = true;
						(void)snprintf(work->retry_error, sizeof work->retry_error, "Recovered %.*s as %.*s",
						               (int)members[0].original.len, (const char*)members[0].original.p,
						               (int)targets[0].len, (const char*)targets[0].p);
						df_log(df_cs("rename"), df_cs(work->retry_error));
						if (work->first_recovery_error[0] == '\0')
						{
							(void)df_text_copy(first_error, df_cs(work->retry_error));
						}
					}
				}
				df_array_free(&cand_targets);
			}

			if (recovered)
			{
				for (size_t gi = 0; gi < group.count; ++gi)
				{
					(void)df_hash_remove(&parked_map, path_key_hash(members[gi].original, members[gi].is_folder));
				}
			}
			df_array_free(&group);
		}

		df_index_state* idx = df_view_state_instance()->item_index;
		if (idx != NULL)
		{
			df_index_state_queue_scan_folders(idx,
			                                  (dd_view_string){(const dd_string*)scan_folders.p, scan_folders.count});
			if (folder_moves->count > 0)
			{
				df_index_state_paths_moved_folders(idx, (df_folder_move_view){(const df_folder_move*)folder_moves->p,
				                                                              folder_moves->count});
			}
			if (renamed_from->count > 0 && renamed_from->count == renamed_to->count)
			{
				df_array file_moves;
				df_array_init(&file_moves, sizeof(df_folder_move));
				(void)df_array_reserve(&file_moves, renamed_from->count);
				for (size_t i = 0; i < renamed_from->count; ++i)
				{
					df_folder_move* mv = (df_folder_move*)df_array_push(&file_moves);
					if (mv != NULL)
					{
						mv->from = ((const dd_string*)renamed_from->p)[i];
						mv->to = ((const dd_string*)renamed_to->p)[i];
					}
				}
				df_index_state_paths_moved_files(idx, (df_folder_move_view){(const df_folder_move*)file_moves.p,
				                                                            file_moves.count});
				df_array_free(&file_moves);
			}
		}

		rename_ui_finish_payload* ui_p = (rename_ui_finish_payload*)dd_alloc(df_alloc(),
		                                                                     sizeof(rename_ui_finish_payload));
		if (ui_p != NULL)
		{
			ui_p->renamed_from = renamed_from;
			ui_p->renamed_to = renamed_to;
			ui_p->folder_moves = folder_moves;
			/* Refused, the moves are released: no window is open to record them. */
			(void)df_ui_post_owned(on_rename_finish_ui, ui_p, rename_ui_finish_release);
		}
		else
		{
			rename_moves_free(renamed_from, renamed_to, folder_moves);
		}

		sink.complete(sink.ctx, df_cs(work->first_recovery_error));

		df_array_free(&scan_folders);
		df_hash_free(&scan_seen);
		df_array_free(&parked);
		df_hash_free(&parked_map);
		df_hash_free(&vacating);
	}
}

static void rename_run_work_release(void* block)
{
	rename_run_work* work = (rename_run_work*)block;
	df_view_command_status_release(work->status);
	df_rename_items_free(&work->renames);
	dd_free(df_alloc(), work, sizeof(rename_run_work));
}

static void on_rename_worker(void* block)
{
	rename_run_work* work = (rename_run_work*)block;
	execute_rename_work(work);
	rename_run_work_release(work);
}

/* ---- Public functions ---------------------------------------------------------------------------------------- */

bool df_view_rename_can_run(void)
{
	return state.analysis_valid &&
	       df_can_rename_items((df_rename_item_view){(const df_rename_item*)state.renames.p, state.renames.count});
}

dd_string df_view_rename_run_blocked_reason(dd_slice_u8 out)
{
	if (state.list.processing_active || !state.analysis_valid || state.renames.count == 0)
	{
		return df_string_empty();
	}

	const df_rename_item* items = (const df_rename_item*)state.renames.p;
	for (size_t i = 0; i < state.renames.count; ++i)
	{
		if (!items[i].valid && !items[i].collides)
		{
			return df_format1(df_tt(DF_T_ERROR_INVALID_PATH_FMT), items[i].new_name, out);
		}
	}

	const df_rename_item_view rv = {items, state.renames.count};
	const int32_t unresolved = df_count_rename_collisions(rv, DF_COLLISION_BLOCK_RUN);
	if (unresolved > 0 && !df_can_rename_items(rv))
	{
		return df_format_collision_summary(DF_COLLISION_BLOCK_RUN, unresolved, out);
	}

	return df_string_empty();
}

static void release_detach_handles(void* ctx)
{
	df_detach_file_handles* detach = (df_detach_file_handles*)ctx;
	if (detach != NULL)
	{
		df_detach_file_handles_end(detach);
		dd_free(df_alloc(), detach, sizeof *detach);
	}
}

static void rename_run_not_started(size_t generation, dd_string reason)
{
	df_log(df_cs("rename"), reason);
	if (state.list.processing_generation == generation)
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_ERROR_RENAME_FAILED));
		df_view_list_end_processing(&state.list);
	}
}

void df_view_rename_run(void)
{
	ensure_init();
	if (!df_view_rename_can_run())
	{
		return;
	}

	state.analysis_valid = false;
	const size_t gen_before = state.list.processing_generation;
	df_detach_file_handles* detach = (df_detach_file_handles*)dd_alloc(df_alloc(), sizeof(df_detach_file_handles));
	if (detach == NULL)
	{
		return;
	}
	df_detach_file_handles_begin(detach, state.vs != NULL ? state.vs : df_view_state_instance());
	if (state.list.processing_generation != gen_before)
	{
		df_detach_file_handles_end(detach);
		dd_free(df_alloc(), detach, sizeof(df_detach_file_handles));
		return;
	}

	df_view_list_begin_processing(&state.list, state.renames.count);
	const size_t proc_gen = state.list.processing_generation;
	df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	df_view_command_status* run_status = df_view_list_make_run_status(&state.list, proc_gen, detach,
	                                                                  release_detach_handles);

	if (run_status == NULL)
	{
		rename_run_not_started(proc_gen, df_cs("no memory for rename status"));
		return;
	}

	rename_run_work* work = dd_alloc(df_alloc(), sizeof *work);
	if (work == NULL)
	{
		df_view_command_status_release(run_status);
		rename_run_not_started(proc_gen, df_cs("no memory for rename work"));
		return;
	}

	df_array_init(&work->renames, sizeof(df_rename_item));
	if (df_array_reserve(&work->renames, state.renames.count) == DD_OK)
	{
		const df_rename_item* src = (const df_rename_item*)state.renames.p;
		for (size_t i = 0; i < state.renames.count; ++i)
		{
			df_rename_item* dst = (df_rename_item*)df_array_push(&work->renames);
			if (dst == NULL)
			{
				break;
			}
			*dst = src[i];
			df_array_init(&dst->sidecars, sizeof(df_rename_sidecar));
			(void)df_array_copy(&dst->sidecars, &src[i].sidecars);
		}
	}
	work->status = run_status;

	/* Refused, the work is released, and with it the work's hold on the run's status. */
	if (df_async_post_owned(DF_QUEUE_WORK, on_rename_worker, work, rename_run_work_release) != DD_OK)
	{
		rename_run_not_started(proc_gen, df_cs("rename worker queue refused the run"));
	}
}

void df_view_rename_set_after_move_for_test(void (*fn)(dd_string source, dd_string destination))
{
	state.after_move_for_test = fn;
	df_items_set_after_move_for_test(fn);
}

/* ---- df_view_ops callbacks ----------------------------------------------------------------------------------- */

static ui_view* rename_view_ptr(void)
{
	ensure_init();
	return &state.view;
}

static void rename_refresh(df_view_state* s)
{
	ensure_init();
	if (state.list.processing_active)
	{
		return;
	}
	state.list.showing_results = false;

	const df_item_set* items = &s->selected;
	const df_settings* cfg = df_setting();

	df_text_copy(dd_slice_of(state.template_buf, sizeof state.template_buf), dd_string_cstr(cfg->rename.name_template));
	df_text_copy(dd_slice_of(state.start_buf, sizeof state.start_buf), dd_string_cstr(cfg->rename.start_seq));
	state.collision_radio.value = df_collision_policy_to_radio(cfg->rename.collision);

	(void)df_format_plural_named(DF_P_RENAME_FMT, df_item_set_first_name(items), (int64_t)df_item_set_count(items),
	                             df_item_set_file_size(items), 0,
	                             dd_slice_of(state.summary_buf, sizeof state.summary_buf));

	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, RENAME_ID_SUMMARY);
		ui_update(&state.view, RENAME_ID_TEMPLATE_EDIT);
		ui_update(&state.view, RENAME_ID_START_EDIT);
		ui_update(&state.view, RENAME_ID_COLLISION_RADIO);
	}

	int64_t parsed_seq = txt_to_int64(dd_string_cstr(cfg->rename.start_seq));
	if (parsed_seq < 0)
	{
		parsed_seq = 0;
	}
	else if (parsed_seq > 999999999)
	{
		parsed_seq = 999999999;
	}

	const uint64_t gen = ++state.analysis_generation;
	state.analysis_valid = false;
	state.reviewing = true;
	df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_ANALYZING));
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_COMMAND_STATE);

	rename_analyze_work* work = (rename_analyze_work*)dd_alloc(df_alloc(), sizeof(rename_analyze_work));
	if (work == NULL)
	{
		return;
	}
	df_array_init(&work->sources, sizeof(df_rename_source));
	(void)df_snapshot_rename_sources(items, &work->sources);
	df_text_copy(dd_slice_of(work->name_template, sizeof work->name_template),
	             dd_string_cstr(cfg->rename.name_template));
	work->start_seq = (int32_t)parsed_seq;
	work->policy = cfg->rename.collision;
	work->generation = gen;
	df_text_copy(dd_slice_of(work->completion_status, sizeof work->completion_status),
	             dd_string_cstr(state.summary_buf));

	/* Refused, the work is released and the view stays Analyzing until the next refresh, as no result comes. */
	(void)df_async_post_owned(DF_QUEUE_WORK, on_analyze_worker, work, rename_analyze_work_release);
}

static void rename_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	ensure_init();
	state.vs = s;
	for (size_t i = 0; i < UI_TABLE_COLUMNS; ++i) state.table.columns[i].width = 0.0f;
	df_view_list_activate(&state.list);
	rename_refresh(s);
	if (ui_view_shown(&state.view))
	{
		(void)ui_focus(&state.view, RENAME_ID_TEMPLATE_EDIT);
	}
}

static void rename_deactivate(df_view_state* s)
{
	(void)s;
	ensure_init();
	df_view_list_deactivate(&state.list);
	df_rename_items_free(&state.renames);
	state.analysis_valid = false;
	state.reviewing = false;
	++state.analysis_generation;
}

static void rename_refresh_from_source(df_view_state* s)
{
	if (df_view_list_should_refresh_from_source(&state.list))
	{
		rename_refresh(s);
	}
}

static void rename_reload(df_view_state* s)
{
	(void)s;
	df_view_list_reload(&state.list);
}

static bool rename_can_exit(df_view_state* s)
{
	(void)s;
	return !state.list.processing_active;
}

static void on_confirm_exit_done(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK)
	{
		(void)df_view_list_cancel_processing(&state.list);
		df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
	}
}

static bool rename_confirm_exit(df_view_state* s)
{
	(void)s;
	if (!state.list.processing_active)
	{
		return true;
	}
	df_view_list_confirm_exit_while_processing(&state.list, df_tt(DF_T_COMMAND_RENAME), on_confirm_exit_done, NULL);
	return false;
}

static void rename_exit(df_view_state* s)
{
	if (!rename_confirm_exit(s))
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static bool rename_escape(df_view_state* s)
{
	(void)s;
	return df_view_list_escape(&state.list);
}

static void rename_cancel_operation(df_view_state* s)
{
	(void)s;
	(void)df_view_list_cancel_processing(&state.list);
}

static dd_string rename_operation_name(df_view_state* s)
{
	(void)s;
	return df_tt(DF_T_COMMAND_RENAME);
}

static dd_string rename_title(df_view_state* s)
{
	(void)s;
	const dd_string op = df_tt(DF_T_COMMAND_RENAME);
	const int n = snprintf(state.title_buf, sizeof state.title_buf, "Diffractor: %.*s", (int)op.len, (const char*)op.p);
	return n > 0 ? dd_string_make((const uint8_t*)state.title_buf, (size_t)n) : op;
}

static dd_string rename_status(df_view_state* s)
{
	(void)s;
	return dd_string_cstr(state.list.status);
}

static df_view_progress rename_progress(df_view_state* s)
{
	(void)s;
	return df_view_list_progress(&state.list);
}

static bool rename_reviewing(df_view_state* s)
{
	(void)s;
	return state.reviewing;
}

static const df_view_bars* rename_bars(df_view_state* s)
{
	(void)s;
	static df_view_bars bars;
	static const df_bar_entry bottom[] = {{.command = DF_CMD_TOOL_RUN}};
	bars = df_task_view_bars((df_bar_entry_view){bottom, 1});
	return &bars;
}

static uint32_t rename_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_RENAME))
	{
		return UI_DONE;
	}
	(void)app;
	(void)view;

	const uint32_t list_ans = df_view_list_handle_event(&state.list, e, reply);
	if (list_ans != UI_DEFAULT)
	{
		return list_ans;
	}

	if (e->type == UI_EV_CHANGE)
	{
		if (e->id == RENAME_ID_TEMPLATE_EDIT)
		{
			df_text_copy(dd_slice_of(df_setting()->rename.name_template, sizeof df_setting()->rename.name_template),
			             e->in.text);
			rename_refresh(df_view_state_instance());
			return UI_DONE;
		}
		if (e->id == RENAME_ID_START_EDIT)
		{
			df_text_copy(dd_slice_of(df_setting()->rename.start_seq, sizeof df_setting()->rename.start_seq),
			             e->in.text);
			rename_refresh(df_view_state_instance());
			return UI_DONE;
		}
	}
	else if (e->type == UI_EV_SELECT && e->id == RENAME_ID_COLLISION_RADIO)
	{
		df_setting()->rename.collision = df_collision_policy_from_radio((uint32_t)e->in.value, true);
		rename_refresh(df_view_state_instance());
		return UI_DONE;
	}
	else if (e->type == UI_EV_PRESS && e->id == RENAME_ID_MORE_LINK)
	{
		(void)sys_open_url(DF_DOC_TEMPLATE_URL, NULL);
		return UI_DONE;
	}
	else if (e->type == UI_Q_COMPLETIONS && e->id == RENAME_ID_TEMPLATE_EDIT)
	{
		static const char* const presets[] = {
			"file-###",
			"{created}-###",
			"{year}-{month}-###",
			"travel-{country}-###",
			"{artist}-{album}-{title}",
			"{show}.S{season}E{episode}.{title}",
			"{title} ({year})",
		};
		for (size_t i = 0; i < sizeof presets / sizeof presets[0]; ++i)
		{
			ui_choice ch;
			memset(&ch, 0, sizeof ch);
			ch.text = dd_string_cstr(presets[i]);
			ch.flags = UI_CHOICE_WHOLE;
			(void)ui_reply_choice(reply, &ch);
		}
		return UI_ANSWERED;
	}

	return UI_DEFAULT;
}

static const df_view_menu* rename_context_menu(df_view_state* s, ld_pointf at)
{
	(void)at;
	static df_view_menu menu;
	menu = df_view_default_context_menu(rename_bars(s));
	return &menu;
}

const df_view_ops df_view_rename_ops = {
	.type = DF_VIEW_TYPE_RENAME,
	.view = rename_view_ptr,
	.fn = rename_view_fn,
	.activate = rename_activate,
	.deactivate = rename_deactivate,
	.refresh = rename_refresh,
	.refresh_from_source = rename_refresh_from_source,
	.reload = rename_reload,
	.can_exit = rename_can_exit,
	.confirm_exit = rename_confirm_exit,
	.escape = rename_escape,
	.exit = rename_exit,
	.cancel_operation = rename_cancel_operation,
	.operation_name = rename_operation_name,
	.title = rename_title,
	.status = rename_status,
	.progress = rename_progress,
	.reviewing = rename_reviewing,
	.bars = rename_bars,
	.context_menu = rename_context_menu,
};

df_view_list* df_view_rename_list_for_test(void)
{
	return &state.list;
}

ui_table_state* df_view_rename_table_for_test(void)
{
	return &state.table;
}
