// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared review list implementation for task views (Rename, Import, Sync, Batch, Tags).

#include "view_list.h"

#include "app.h"
#include "app_command_ids.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/ui/command.h"

#include <stdio.h>

/* ---- Collision policy helpers -------------------------------------------------------------------------------- */

df_collision_policy df_collision_policy_clamp(df_collision_policy value, bool allow_auto_rename,
                                              bool allow_block_and_skip)
{
	if (!allow_auto_rename && value == DF_COLLISION_AUTO_RENAME)
	{
		value = DF_COLLISION_SKIP;
	}
	if (!allow_block_and_skip && (value == DF_COLLISION_BLOCK_RUN || value == DF_COLLISION_SKIP))
	{
		value = allow_auto_rename ? DF_COLLISION_AUTO_RENAME : DF_COLLISION_REPLACE;
	}
	return value;
}

uint32_t df_collision_policy_to_radio(df_collision_policy policy)
{
	switch (policy)
	{
	case DF_COLLISION_BLOCK_RUN: return DF_COLLISION_RADIO_BLOCK;
	case DF_COLLISION_SKIP: return DF_COLLISION_RADIO_SKIP;
	case DF_COLLISION_REPLACE: return DF_COLLISION_RADIO_REPLACE;
	case DF_COLLISION_AUTO_RENAME: return DF_COLLISION_RADIO_AUTO_RENAME;
	}
	return DF_COLLISION_RADIO_BLOCK;
}

df_collision_policy df_collision_policy_from_radio(uint32_t radio_id, bool allow_block_and_skip)
{
	switch (radio_id)
	{
	case DF_COLLISION_RADIO_SKIP: return DF_COLLISION_SKIP;
	case DF_COLLISION_RADIO_REPLACE: return DF_COLLISION_REPLACE;
	case DF_COLLISION_RADIO_AUTO_RENAME: return DF_COLLISION_AUTO_RENAME;
	case DF_COLLISION_RADIO_BLOCK:
	default: return allow_block_and_skip ? DF_COLLISION_BLOCK_RUN : DF_COLLISION_AUTO_RENAME;
	}
}

/* ---- Field table setup --------------------------------------------------------------------------------------- */

static void rebuild_fields(df_view_list* list)
{
	memset(list->fields, 0, sizeof list->fields);

	list->fields[0].use = UI_USE_KEY;
	list->fields[0].type = UI_TYPE_U64;
	list->fields[0].at = (uint32_t)offsetof(df_list_row, key);

	list->fields[1].use = UI_USE_STATE;
	list->fields[1].type = UI_TYPE_U8;
	list->fields[1].at = (uint32_t)offsetof(df_list_row, ui_state);

	const uint32_t shown_cols = df_view_list_column_count(list);

	for (uint32_t c = 0; c < DF_LIST_MAX_COLS; ++c)
	{
		ui_field* f = &list->fields[2 + c];
		f->use = UI_USE_COLUMN;
		f->type = UI_TYPE_CHARS;
		f->at = (uint32_t)(offsetof(df_list_row, col) + c * DF_LINE_CAP);
		f->size = DF_LINE_CAP;

		if (c < list->col_count)
		{
			f->label = (uint32_t)list->col_titles[c];
			f->flags |= UI_FIELD_SORT;
		}
		else if (c == list->col_count && list->showing_results)
		{
			f->label = (uint32_t)DF_T_STATUS;
			f->flags |= UI_FIELD_SORT;
		}

		if (c >= shown_cols)
		{
			f->flags |= UI_FIELD_HIDDEN;
		}
	}

	ui_field* icon = &list->fields[DF_LIST_MAX_COLS + 2];
	icon->use = UI_USE_ICON;
	icon->type = UI_TYPE_U32;
	icon->at = (uint32_t)offsetof(df_list_row, icon);
}

/* ---- Lifecycle ----------------------------------------------------------------------------------------------- */

void df_view_list_init(df_view_list* list, ui_view* view, uint32_t table_id, uint32_t col_count)
{
	memset(list, 0, sizeof *list);
	list->view = view;
	list->table_id = table_id;
	list->col_count = (col_count > 0 && col_count < DF_LIST_MAX_COLS) ? col_count : 4u;
	list->sort_col = -1;
	list->active_work_index = -1;

	for (uint32_t i = 0; i < DF_LIST_MAX_COLS; ++i)
	{
		list->col_first_ascending[i] = true;
	}

	df_array_init(&list->rows, sizeof(df_list_row));
	df_array_init(&list->order, sizeof(uint32_t));
	memset(&list->processing_cancel, 0, sizeof list->processing_cancel);
	rebuild_fields(list);
}

void df_view_list_free(df_view_list* list)
{
	/* The table lets go of the rows before they are freed, so it never draws from freed records. */
	if (list->view != NULL)
	{
		ui_unbind(list->view, list->table_id);
	}
	df_array_free(&list->rows);
	df_array_free(&list->order);
}

void df_view_list_set_columns(df_view_list* list, const df_text_id titles[DF_LIST_MAX_COLS],
                              const bool first_ascending[DF_LIST_MAX_COLS], df_text_id empty_message)
{
	for (uint32_t i = 0; i < DF_LIST_MAX_COLS; ++i)
	{
		list->col_titles[i] = titles != NULL ? titles[i] : DF_TEXT_EMPTY;
		list->col_first_ascending[i] = first_ascending != NULL ? first_ascending[i] : true;
	}
	list->empty_message = empty_message;
	rebuild_fields(list);
}

void df_view_list_activate(df_view_list* list)
{
	list->sort_col = -1;
	list->sort_descending = false;
	list->showing_results = false;
	list->refresh_requested = false;
	list->active_work_index = -1;
	if (df_frame_is_open())
	{
		df_view_state_stop(df_view_state_instance());
	}
	rebuild_fields(list);
}

void df_view_list_deactivate(df_view_list* list)
{
	df_view_list_abandon_processing(list);
	if (list->view != NULL)
	{
		ui_unbind(list->view, list->table_id);
	}
	df_array_free(&list->rows);
	df_array_init(&list->rows, sizeof(df_list_row));
	df_array_free(&list->order);
	df_array_init(&list->order, sizeof(uint32_t));
	list->status[0] = '\0';
	list->review_status[0] = '\0';
	list->showing_results = false;
	list->refresh_requested = false;
}

uint32_t df_view_list_column_count(const df_view_list* list)
{
	const uint32_t total = list->col_count + (list->showing_results ? 1u : 0u);
	return total <= DF_LIST_MAX_COLS ? total : DF_LIST_MAX_COLS;
}

/* ---- Sorting & binding --------------------------------------------------------------------------------------- */

typedef struct list_sort_ctx
{
	int32_t col;
	bool descending;
	bool keyed;
} list_sort_ctx;

static int32_t compare_rows(void* ctx_ptr, const void* a_ptr, const void* b_ptr)
{
	const list_sort_ctx* ctx = (const list_sort_ctx*)ctx_ptr;
	const df_list_row* a = (const df_list_row*)a_ptr;
	const df_list_row* b = (const df_list_row*)b_ptr;

	if (ctx->col < 0 || (uint32_t)ctx->col >= DF_LIST_MAX_COLS)
	{
		if (a->result_index < b->result_index)
		{
			return -1;
		}
		if (a->result_index > b->result_index)
		{
			return 1;
		}
		return 0;
	}

	const uint32_t c = (uint32_t)ctx->col;

	if (ctx->keyed)
	{
		const bool has_a = a->has_sort_key[c];
		const bool has_b = b->has_sort_key[c];
		if (!has_a && !has_b)
		{
			return 0;
		}
		if (!has_a)
		{
			return 1; /* empty/missing always last */
		}
		if (!has_b)
		{
			return -1;
		}
		int32_t cmp = 0;
		if (a->sort_keys[c] < b->sort_keys[c])
		{
			cmp = -1;
		}
		else if (a->sort_keys[c] > b->sort_keys[c])
		{
			cmp = 1;
		}
		return ctx->descending ? -cmp : cmp;
	}

	const dd_string ta = dd_string_cstr(a->col[c]);
	const dd_string tb = dd_string_cstr(b->col[c]);
	if (ta.len == 0 && tb.len == 0)
	{
		return 0;
	}
	if (ta.len == 0)
	{
		return 1;
	}
	if (tb.len == 0)
	{
		return -1;
	}
	const int32_t cmp = txt_natural_cmp(ta, tb);
	return ctx->descending ? -cmp : cmp;
}

void df_view_list_apply_sort(df_view_list* list)
{
	const size_t n = list->rows.count;
	if (df_array_reserve(&list->order, n) != DD_OK)
	{
		/* No order to match the rows: the table shows them as they came (df_view_list_bind). */
		list->order.count = 0;
		return;
	}
	list->order.count = n;
	uint32_t* ord = (uint32_t*)list->order.p;
	for (size_t i = 0; i < n; ++i)
	{
		ord[i] = (uint32_t)i;
	}

	if (n == 0)
	{
		return;
	}

	const uint32_t shown = df_view_list_column_count(list);
	if (list->sort_col < 0 || (uint32_t)list->sort_col >= shown)
	{
		list->sort_col = -1;
		list->sort_descending = false;
	}

	list_sort_ctx ctx;
	ctx.col = list->sort_col;
	ctx.descending = list->sort_descending;
	ctx.keyed = false;

	if (ctx.col >= 0)
	{
		const df_list_row* rows = (const df_list_row*)list->rows.p;
		for (size_t i = 0; i < n; ++i)
		{
			if (rows[i].has_sort_key[ctx.col])
			{
				ctx.keyed = true;
				break;
			}
		}
	}

	(void)df_sort_indexes(dd_slice_u32_make(ord, n), df_array_bytes(&list->rows), sizeof(df_list_row), compare_rows,
	                      &ctx);
}

void df_view_list_bind(df_view_list* list)
{
	/* Bound whether or not the view is shown: rows and order may have moved, and the table must never keep the
	   records it held before. */
	if (list->view == NULL)
	{
		return;
	}

	rebuild_fields(list);

	ui_table_state* ts = (ui_table_state*)ui_state(list->view, list->table_id);
	if (ts != NULL)
	{
		ts->sorted_by = list->sort_col >= 0 ? list->fields[2 + list->sort_col].at + 1u : 0u;
		ts->descending = list->sort_descending ? 1u : 0u;
	}

	const bool ordered = list->order.count == list->rows.count;
	ui_binding b;
	memset(&b, 0, sizeof b);
	b.fields = list->fields;
	b.field_count = DF_LIST_MAX_COLS + 2 + (list->row_icons ? 1u : 0u);
	b.records = list->rows.p;
	b.count = (uint32_t)list->rows.count;
	b.stride = (uint32_t)sizeof(df_list_row);
	b.order = ordered ? (const uint32_t*)list->order.p : NULL;
	b.order_count = ordered ? (uint32_t)list->order.count : 0u;
	b.tags[0] = df_array_tag(&list->rows);
	b.tags[1] = ordered ? df_array_tag(&list->order) : (ui_binding_tag){NULL, 0};
	const dd_status st = ui_bind(list->view, list->table_id, b);
	if (st != DD_OK)
	{
		df_log_once(df_cs("list binding"), dd_status_name(st));
	}
}

dd_status df_view_list_review_rows(df_view_list* list, df_list_row_view rows)
{
	if (list->rows.stride == 0)
	{
		df_array_init(&list->rows, sizeof(df_list_row));
	}
	if (list->order.stride == 0)
	{
		df_array_init(&list->order, sizeof(uint32_t));
	}
	df_array_clear(&list->rows);
	dd_status st = DD_OK;
	if (rows.len > 0)
	{
		st = df_array_append(&list->rows, (dd_view_u8){(const uint8_t*)rows.p, rows.len * sizeof(df_list_row)});
		if (st == DD_OK)
		{
			df_list_row* dst = (df_list_row*)list->rows.p;
			for (size_t i = 0; i < list->rows.count; ++i)
			{
				dst[i].result_index = (int32_t)i;
				if (dst[i].key == 0)
				{
					dst[i].key = (uint64_t)(i + 1);
				}
				dst[i].ui_state = 0;
			}
		}
	}

	/* Rebound even when the rows could not be kept, so the table lets go of the ones cleared. */
	df_view_list_apply_sort(list);
	df_view_list_bind(list);
	return st;
}

void df_view_list_sort(df_view_list* list, int32_t col, bool descending)
{
	list->sort_col = col;
	list->sort_descending = descending;
	df_view_list_apply_sort(list);
	df_view_list_bind(list);
}

void df_view_list_click_heading(df_view_list* list, uint32_t field_index)
{
	if (field_index < 2)
	{
		return;
	}
	const int32_t col = (int32_t)(field_index - 2);
	if ((uint32_t)col >= df_view_list_column_count(list))
	{
		return;
	}

	const bool first_asc = (uint32_t)col < list->col_count ? list->col_first_ascending[col] : true;

	if (list->sort_col != col)
	{
		df_view_list_sort(list, col, !first_asc);
	}
	else if (list->sort_descending == !first_asc)
	{
		df_view_list_sort(list, col, first_asc);
	}
	else
	{
		df_view_list_sort(list, -1, false);
	}
}

/* ---- Processing & progress ----------------------------------------------------------------------------------- */

void df_view_list_begin_processing(df_view_list* list, size_t total)
{
	df_cancel_begin(&list->processing_cancel);
	list->processing_cancel_gen = df_cancel_current(&list->processing_cancel);
	++list->processing_generation;
	list->processing_active = true;
	list->progress_done = 0;
	list->progress_total = (int64_t)total;
	list->active_work_index = -1;
	list->showing_results = false;
	df_frame_work_progress(list, 0, (int64_t)total);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
}

int32_t df_view_list_row_for_work_index(const df_view_list* list, size_t work_index)
{
	if (work_index > (size_t)INT32_MAX)
	{
		return -1;
	}
	const int32_t wanted = (int32_t)work_index;
	const df_list_row* rows = (const df_list_row*)list->rows.p;
	if (work_index < list->rows.count && rows[work_index].work_index == wanted)
	{
		return (int32_t)work_index;
	}
	for (size_t i = 0; i < list->rows.count; ++i)
	{
		if (rows[i].work_index == wanted)
		{
			return (int32_t)i;
		}
	}
	return -1;
}

void df_view_list_processing_work_item(df_view_list* list, size_t work_index, size_t work_position)
{
	if (!list->processing_active)
	{
		return;
	}
	const int32_t row_index = df_view_list_row_for_work_index(list, work_index);
	if (row_index < 0 || (size_t)row_index >= list->rows.count)
	{
		return;
	}

	list->active_work_index = (int32_t)work_index;
	list->progress_done = (int64_t)work_position;
	df_frame_work_progress(list, list->progress_done, list->progress_total);

	if (list->view != NULL && ui_view_shown(list->view))
	{
		const df_list_row* row = (const df_list_row*)df_array_at(&list->rows, (size_t)row_index);
		ui_reveal(list->view, list->table_id, row->key);
		ui_changed(list->view, list->table_id, row->key);
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_STATUS);
}

void df_view_list_sync_message(df_view_list* list, dd_string status)
{
	df_list_message* message = list->view != NULL ? (df_list_message*)ui_state(list->view, DF_LIST_ID_MESSAGE) : NULL;
	if (message == NULL)
	{
		return;
	}
	const bool reading = list->processing_active && list->progress_total == 0;
	const dd_string text = reading ? status : df_tt(list->empty_message);
	if (!dd_string_eq(text, df_cs(message->text)))
	{
		(void)df_text_copy(dd_slice_of(message->text, sizeof message->text), text);
		ui_update(list->view, DF_LIST_ID_MESSAGE);
	}
	ui_show(list->view, DF_LIST_ID_MESSAGE, list->rows.count == 0 && text.len > 0);
}

void df_view_list_end_processing(df_view_list* list)
{
	list->processing_active = false;
	list->progress_done = 0;
	list->progress_total = 0;
	list->active_work_index = -1;
	df_frame_work_finished(list);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
}

bool df_view_list_cancel_processing(df_view_list* list)
{
	if (!list->processing_active)
	{
		return false;
	}
	df_cancel_begin(&list->processing_cancel);
	return true;
}

void df_view_list_abandon_processing(df_view_list* list)
{
	++list->processing_generation;
	df_cancel_begin(&list->processing_cancel);
	list->processing_active = false;
	list->progress_done = 0;
	list->progress_total = 0;
	list->active_work_index = -1;
	df_frame_work_finished(list);
}

df_view_progress df_view_list_progress(const df_view_list* list)
{
	df_view_progress p;
	p.done = list->progress_done;
	p.total = list->progress_total;
	p.shown = list->processing_active;
	return p;
}

void df_view_list_reload(df_view_list* list)
{
	list->refresh_requested = true;
}

bool df_view_list_should_refresh_from_source(df_view_list* list)
{
	const bool requested = list->refresh_requested;
	list->refresh_requested = false;
	return requested || !list->showing_results;
}

/* ---- Results & summaries ------------------------------------------------------------------------------------- */

dd_string df_view_list_format_operation_summary(df_view_operation_result_view results, dd_slice_u8 out)
{
	size_t succeeded = 0;
	size_t failed = 0;
	size_t skipped = 0;
	size_t canceled = 0;
	dd_string first_succeeded = df_string_empty();
	dd_string first_failed = df_string_empty();
	dd_string first_skipped = df_string_empty();
	dd_string first_canceled = df_string_empty();

	for (size_t i = 0; i < results.len; ++i)
	{
		const df_view_operation_result* r = &results.p[i];
		switch (r->status)
		{
		case DF_ITEM_SUCCESS:
			if (first_succeeded.len == 0)
			{
				first_succeeded = r->name;
			}
			++succeeded;
			break;
		case DF_ITEM_FAIL:
			if (first_failed.len == 0)
			{
				first_failed = r->name;
			}
			++failed;
			break;
		case DF_ITEM_IGNORE:
			if (first_skipped.len == 0)
			{
				first_skipped = r->name;
			}
			++skipped;
			break;
		case DF_ITEM_CANCEL:
			if (first_canceled.len == 0)
			{
				first_canceled = r->name;
			}
			++canceled;
			break;
		}
	}

	if (out.len > 0)
	{
		out.p[0] = '\0';
	}

	const int64_t total = (int64_t)results.len;
	char part[DF_LINE_CAP];
	bool first_part = true;

	const struct
	{
		size_t count;
		dd_string first_name;
		df_plural_id id;
	} parts[4] = {
		{succeeded, first_succeeded, DF_P_PROCESSED_FMT},
		{failed, first_failed, DF_P_FAILED_ITEMS_FMT},
		{skipped, first_skipped, DF_P_IGNORED_FMT},
		{canceled, first_canceled, DF_P_CANCELED_ITEMS_FMT},
	};

	for (size_t i = 0; i < 4; ++i)
	{
		if (parts[i].count == 0)
		{
			continue;
		}
		const dd_string formatted = df_format_plural_named(parts[i].id, parts[i].first_name, (int64_t)parts[i].count, 0,
		                                                   total, dd_slice_of(part, sizeof part));
		if (!first_part)
		{
			df_text_append(out, df_cs(" "));
		}
		df_text_append(out, formatted);
		first_part = false;
	}

	return df_text_of(dd_view_of(out.p, out.len));
}

dd_string df_view_list_conclude_run(dd_string summary, dd_string message, dd_string review_status, dd_slice_u8 out)
{
	if (summary.len == 0)
	{
		return df_text_copy(out, message.len > 0 ? message : review_status);
	}
	if (message.len == 0)
	{
		return df_text_copy(out, summary);
	}
	df_text_copy(out, summary);
	df_text_append(out, df_cs("  "));
	return df_text_append(out, message);
}

void df_view_list_show_statuses(df_view_list* list, df_item_status_view statuses)
{
	/* Semantic tone colors in 0xAABBGGRR matching model.h / UI theme. */
	static const uint32_t color_success = UINT32_C(0xFF58C96F);
	static const uint32_t color_fail = UINT32_C(0xFF2B1CE0);
	static const uint32_t color_muted = UINT32_C(0xFF888888);

	const uint32_t status_col = list->col_count;
	list->col_titles[status_col] = DF_T_STATUS;
	df_list_row* rows = (df_list_row*)list->rows.p;

	for (size_t i = 0; i < list->rows.count; ++i)
	{
		df_list_row* row = &rows[i];
		const int32_t idx = row->result_index;
		const df_item_status st = (idx >= 0 && (size_t)idx < statuses.len) ? statuses.p[(size_t)idx] : DF_ITEM_CANCEL;

		switch (st)
		{
		case DF_ITEM_SUCCESS:
			df_text_copy(dd_slice_of(row->col[status_col], DF_LINE_CAP), df_tt(DF_T_RESULT_SUCCESS));
			row->text_color[status_col] = color_success;
			break;
		case DF_ITEM_FAIL:
			df_text_copy(dd_slice_of(row->col[status_col], DF_LINE_CAP), df_tt(DF_T_RESULT_FAILED));
			row->text_color[status_col] = color_fail;
			break;
		case DF_ITEM_IGNORE:
			df_text_copy(dd_slice_of(row->col[status_col], DF_LINE_CAP), df_tt(DF_T_RESULT_SKIPPED));
			row->text_color[status_col] = color_muted;
			break;
		case DF_ITEM_CANCEL:
			df_text_copy(dd_slice_of(row->col[status_col], DF_LINE_CAP), df_tt(DF_T_RESULT_NOT_RUN));
			row->text_color[status_col] = color_muted;
			break;
		}

		if (st == DF_ITEM_IGNORE || st == DF_ITEM_CANCEL)
		{
			for (uint32_t c = 0; c < list->col_count; ++c)
			{
				row->text_color[c] = color_muted;
			}
		}
	}

	list->showing_results = true;
	df_view_list_bind(list);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_COMMAND_STATE);
}

dd_string df_view_list_show_results(df_view_list* list, df_view_operation_result_view results, dd_slice_u8 out_summary)
{
	df_array statuses;
	df_array_init(&statuses, sizeof(df_item_status));
	if (df_array_reserve(&statuses, results.len) == DD_OK)
	{
		for (size_t i = 0; i < results.len; ++i)
		{
			df_item_status* s = (df_item_status*)df_array_push(&statuses);
			if (s != NULL)
			{
				*s = results.p[i].status;
			}
		}
	}
	df_view_list_show_statuses(list, (df_item_status_view){(const df_item_status*)statuses.p, statuses.count});
	df_array_free(&statuses);
	return df_view_list_format_operation_summary(results, out_summary);
}

/* ---- Clipboard copy & escape & shared events ----------------------------------------------------------------- */

bool df_view_list_copy_rows(const df_view_list* list)
{
	if (list->rows.count == 0)
	{
		return false;
	}

	df_array text;
	df_array_init(&text, sizeof(uint8_t));
	const uint32_t columns = df_view_list_column_count(list);
	const df_list_row* rows = (const df_list_row*)list->rows.p;
	const uint32_t* ord = (const uint32_t*)list->order.p;
	const size_t ord_count = list->order.count;

	for (size_t pos = 0; pos < ord_count; ++pos)
	{
		const df_list_row* row = &rows[ord[pos]];
		if ((row->ui_state & UI_ITEM_SELECTED) == 0)
		{
			continue;
		}

		if (text.count > 0)
		{
			const uint8_t crlf[2] = {'\r', '\n'};
			(void)df_array_append(&text, (dd_view_u8){crlf, 2});
		}

		for (uint32_t c = 0; c < columns; ++c)
		{
			if (c > 0)
			{
				const uint8_t tab = '\t';
				(void)df_array_append(&text, (dd_view_u8){&tab, 1});
			}
			const dd_string s = dd_string_cstr(row->col[c]);
			if (s.len > 0)
			{
				(void)df_array_append(&text, (dd_view_u8){s.p, s.len});
			}
		}
	}

	const bool copied = text.count > 0;
	if (copied)
	{
		pf_clip_data clip;
		memset(&clip, 0, sizeof clip);
		clip.text = (dd_string){text.p, text.count};
		(void)pf_clipboard_set(&clip);
	}
	df_array_free(&text);
	return copied;
}

bool df_view_list_escape(df_view_list* list)
{
	bool any = false;
	df_list_row* rows = (df_list_row*)list->rows.p;
	for (size_t i = 0; i < list->rows.count; ++i)
	{
		if ((rows[i].ui_state & (UI_ITEM_SELECTED | UI_ITEM_FOCUSED)) != 0)
		{
			rows[i].ui_state &= (uint8_t)~(UI_ITEM_SELECTED | UI_ITEM_FOCUSED);
			any = true;
		}
	}
	if (any)
	{
		if (list->view != NULL && ui_view_shown(list->view))
		{
			ui_table_state* ts = (ui_table_state*)ui_state(list->view, list->table_id);
			if (ts != NULL)
			{
				ts->items.focus = 0;
				ts->items.anchor = 0;
			}
		}
		df_view_list_bind(list);
	}
	return any;
}

uint32_t df_view_list_handle_event(df_view_list* list, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	if (e->type == UI_EV_SORT && e->id == list->table_id)
	{
		df_view_list_click_heading(list, e->in.sort.field);
		return UI_DONE;
	}
	if (e->type == UI_EV_COMMAND && (e->id == UI_CMD_COPY || e->id == DF_CMD_EDIT_COPY))
	{
		if (df_view_list_copy_rows(list))
		{
			return UI_DONE;
		}
	}
	return df_frame_common_event(list != NULL ? list->view : NULL, e, reply);
}

void df_view_list_confirm_exit_while_processing(df_view_list* list, dd_string operation_title, df_dialog_fn* on_done,
                                                void* ctx)
{
	if (!list->processing_active)
	{
		if (on_done != NULL)
		{
			on_done(ctx, DF_DIALOG_OK);
		}
		return;
	}

	df_dialog_confirm_cancel(operation_title, on_done, ctx);
}

/* ---- df_view_command_status ---------------------------------------------------------------------------------- */

struct df_view_command_status
{
	df_shared shared;
	df_view_list* list;
	size_t generation;
	const df_cancel* cancel;
	uint32_t cancel_gen;

	sys_mutex progress_lock;
	size_t pending_position;
	uint32_t callback_pending;

	uint32_t position;
	uint32_t has_failures;
	uint32_t is_complete;

	df_ui_parcel completion;
	sys_mutex results_lock;
	df_array results; /* df_view_operation_result */

	/* What the run ended with: written once, by the sink_finish that marks it complete, before its post. */
	char final_message[DF_MESSAGE_CAP];

	void* hold;
	void (*release_hold)(void* hold);
};

static void status_release(df_shared* s)
{
	df_view_command_status* st = (df_view_command_status*)s;
	if (st->hold != NULL && st->release_hold != NULL)
	{
		st->release_hold(st->hold);
		st->hold = NULL;
	}
	df_array_free(&st->results);
}

static void on_status_progress_ui(void* block)
{
	df_view_command_status* st = (df_view_command_status*)block;

	sys_mutex_lock_exclusive(&st->progress_lock);
	const size_t pos = st->pending_position;
	st->callback_pending = 0;
	sys_mutex_unlock_exclusive(&st->progress_lock);

	if (st->list != NULL && st->list->processing_generation == st->generation)
	{
		df_view_list_processing_work_item(st->list, pos, pos + 1);
	}
	df_view_command_status_release(st);
}

/* A progress post that will not run gives up its claim, so the next item posts again. Any thread. */
static void status_progress_release(void* block)
{
	df_view_command_status* st = (df_view_command_status*)block;
	sys_mutex_lock_exclusive(&st->progress_lock);
	st->callback_pending = 0;
	sys_mutex_unlock_exclusive(&st->progress_lock);
	df_view_command_status_release(st);
}

static void on_status_complete_ui(df_ui_parcel* parcel)
{
	df_view_command_status* st = (df_view_command_status*)((uint8_t*)parcel -
	                                                       offsetof(df_view_command_status, completion));
	const dd_string msg = dd_string_cstr(st->final_message);

	if (st->list != NULL && st->list->processing_generation == st->generation)
	{
		df_view_list_end_processing(st->list);

		sys_mutex_lock_exclusive(&st->results_lock);
		const df_view_operation_result_view rv = {(const df_view_operation_result*)st->results.p, st->results.count};
		char summary_buf[DF_LINE_CAP];
		const dd_string summary = df_view_list_show_results(st->list, rv, dd_slice_of(summary_buf, sizeof summary_buf));
		sys_mutex_unlock_exclusive(&st->results_lock);

		(void)df_view_list_conclude_run(summary, msg, dd_string_cstr(st->list->review_status),
		                                dd_slice_of(st->list->status, sizeof st->list->status));
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}

	df_view_command_status_release(st);
}

static void sink_start_item(void* ctx, dd_string name)
{
	(void)name;
	df_view_command_status* st = (df_view_command_status*)ctx;
	const uint32_t pos = sys_atomic_add_u32(&st->position, 1u);

	sys_mutex_lock_exclusive(&st->progress_lock);
	st->pending_position = (size_t)pos;
	const bool should_post = st->callback_pending == 0;
	if (should_post)
	{
		st->callback_pending = 1u;
	}
	sys_mutex_unlock_exclusive(&st->progress_lock);

	if (should_post)
	{
		(void)df_view_command_status_retain(st);
		(void)df_ui_post_owned(on_status_progress_ui, st, status_progress_release);
	}
}

static void sink_end_item(void* ctx, dd_string name, df_item_status item_status)
{
	df_view_command_status* st = (df_view_command_status*)ctx;
	if (item_status == DF_ITEM_FAIL)
	{
		sys_atomic_store_u32(&st->has_failures, 1u);
	}
	sys_mutex_lock_exclusive(&st->results_lock);
	df_view_operation_result* r = (df_view_operation_result*)df_array_push(&st->results);
	if (r != NULL)
	{
		r->name = df_intern(name);
		r->status = item_status;
	}
	sys_mutex_unlock_exclusive(&st->results_lock);
}

static bool sink_has_failures(void* ctx)
{
	const df_view_command_status* st = (const df_view_command_status*)ctx;
	return sys_atomic_load_u32(&st->has_failures) != 0;
}

static bool sink_is_canceled(void* ctx)
{
	const df_view_command_status* st = (const df_view_command_status*)ctx;
	return st->cancel != NULL && df_cancel_current(st->cancel) != st->cancel_gen;
}

static void sink_finish(df_view_command_status* st, dd_string message)
{
	if (sys_atomic_exchange_u32(&st->is_complete, 1u) != 0)
	{
		return;
	}

	(void)df_text_copy(dd_slice_of((uint8_t*)st->final_message, sizeof st->final_message), message);
	(void)df_view_command_status_retain(st);
	df_ui_post_parcel(&st->completion, on_status_complete_ui);
}

static void sink_abort(void* ctx, dd_string error_message)
{
	sink_finish((df_view_command_status*)ctx, error_message);
}

static void sink_complete(void* ctx, dd_string message)
{
	sink_finish((df_view_command_status*)ctx, message);
}

static void sink_show_errors(void* ctx)
{
	sink_finish((df_view_command_status*)ctx, df_string_empty());
}

static void sink_show_message(void* ctx, dd_string message)
{
	sink_finish((df_view_command_status*)ctx, message);
}

static void sink_message(void* ctx, dd_string message, int64_t pos, int64_t total)
{
	(void)ctx;
	(void)message;
	(void)pos;
	(void)total;
}

static void sink_wait_for_complete(void* ctx)
{
	(void)ctx;
}

df_view_command_status* df_view_list_make_run_status(df_view_list* list, size_t generation, void* hold,
                                                     void (*release_hold)(void* hold))
{
	df_view_command_status* st = (df_view_command_status*)df_shared_alloc(sizeof(df_view_command_status),
	                                                                      DF_SHARED_VIEW_COMMAND_STATUS,
	                                                                      status_release);
	if (st == NULL)
	{
		if (hold != NULL && release_hold != NULL)
		{
			release_hold(hold);
		}
		return NULL;
	}

	st->list = list;
	st->generation = generation;
	st->cancel = &list->processing_cancel;
	st->cancel_gen = list->processing_cancel_gen;
	df_array_init(&st->results, sizeof(df_view_operation_result));
	st->hold = hold;
	st->release_hold = release_hold;
	return st;
}

df_status_sink df_view_command_status_sink(df_view_command_status* status)
{
	df_status_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.ctx = status;
	sink.start_item = sink_start_item;
	sink.end_item = sink_end_item;
	sink.has_failures = sink_has_failures;
	sink.abort = sink_abort;
	sink.complete = sink_complete;
	sink.show_errors = sink_show_errors;
	sink.message = sink_message;
	sink.show_message = sink_show_message;
	sink.is_canceled = sink_is_canceled;
	sink.wait_for_complete = sink_wait_for_complete;
	return sink;
}

df_results df_view_command_status_results(df_view_command_status* status)
{
	df_results r;
	memset(&r, 0, sizeof r);
	if (status != NULL)
	{
		r.sink = df_view_command_status_sink(status);
		r.hold = &status->shared;
	}
	return r;
}

const df_view_command_status* df_view_command_status_retain(const df_view_command_status* status)
{
	return status != NULL ? (const df_view_command_status*)df_shared_retain(&status->shared) : NULL;
}

void df_view_command_status_release(const df_view_command_status* status)
{
	if (status != NULL)
	{
		df_shared_release(&status->shared);
	}
}
