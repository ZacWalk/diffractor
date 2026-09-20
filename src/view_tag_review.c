// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tags reviewing a tag renamed or removed across the collection, and the undo of the last bulk change: finding
// the items that hold the tag, what the change does to each, the run and its Undo, the panel, and completing a new
// name from the collection's tags. docs/product.md#a-tag-everywhere and docs/product.md#undoing-a-bulk-change.

#include "view_tag_review.h"
#include "app.h"
#include "app_command_ids.h"
#include "app_text.h"
#include "app_util.h"
#include "libdesktop/ui/messages.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_index.h"
#include "model_search.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/controls.h"

#include <stdio.h>

enum
{
	ID_TR_SPLIT = 1,
	ID_TR_SCROLL,
	ID_TR_INFO_HEADING,
	ID_TR_INFO_TEXT,
	ID_TR_COUNT,
	ID_TR_NAME_EDIT,
	ID_TR_BULK_INFO,
	ID_TR_TABLE,
	ID_TR_ICON
};

typedef enum df_tag_review_subject
{
	DF_TAG_REVIEW_NONE = 0,
	DF_TAG_REVIEW_CHANGE,
	DF_TAG_REVIEW_UNDO
} df_tag_review_subject;

typedef struct df_tag_review_plan_entry
{
	df_item item;
	df_tag_review_edit edit;
} df_tag_review_plan_entry;

typedef struct df_tag_review_view_block
{
	ui_view view;
	ui_split_state split;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_scroll_state scroll;
	ui_label_state info_heading;
	char info_heading_buf[DF_LINE_CAP];
	ui_label_state info_text;
	char info_text_buf[DF_MESSAGE_CAP];
	ui_label_state count_label;
	char count_buf[DF_LINE_CAP];
	ui_edit_state name_edit;
	char new_name_buf[DF_NAME_CAP];
	char new_name_undo[DF_NAME_CAP];
	ui_separator_state sep;
	ui_table_state table;
} df_tag_review_view_block;

static const ui_def tag_review_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = ID_TR_SPLIT,
     .state = offsetof(df_tag_review_view_block, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	{.kind = UI_TABLE,
     .id = ID_TR_TABLE,
     .grow = 1,
     .flags = UI_SCROLL_SPLIT_RAIL,
     .state = offsetof(df_tag_review_view_block, table)},
	{.kind = UI_SCROLL,
     .children = 1,
     .id = ID_TR_SCROLL,
     .state = offsetof(df_tag_review_view_block, scroll),
     .style = UI_SCROLL_VERTICAL},
	{.kind = UI_COLUMN, .children = 5, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_tag_review_view_block, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_TR_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_TAG,
     .state = offsetof(df_tag_review_view_block, info_icon)},
	{.kind = UI_LABEL,
     .id = ID_TR_INFO_HEADING,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .state = offsetof(df_tag_review_view_block, info_heading),
     .buffer = offsetof(df_tag_review_view_block, info_heading_buf),
     .capacity = sizeof(((df_tag_review_view_block*)0)->info_heading_buf)},
	{.kind = UI_LABEL,
     .id = ID_TR_INFO_TEXT,
     .state = offsetof(df_tag_review_view_block, info_text),
     .buffer = offsetof(df_tag_review_view_block, info_text_buf),
     .capacity = sizeof(((df_tag_review_view_block*)0)->info_text_buf),
     .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .id = ID_TR_COUNT,
     .state = offsetof(df_tag_review_view_block, count_label),
     .buffer = offsetof(df_tag_review_view_block, count_buf),
     .capacity = sizeof(((df_tag_review_view_block*)0)->count_buf),
     .flags = UI_WRAP},
	{.kind = UI_EDIT,
     .id = ID_TR_NAME_EDIT,
     .label = DF_T_TAG_NEW_NAME,
     .state = offsetof(df_tag_review_view_block, name_edit),
     .buffer = offsetof(df_tag_review_view_block, new_name_buf),
     .capacity = sizeof(((df_tag_review_view_block*)0)->new_name_buf),
     .extra = offsetof(df_tag_review_view_block, new_name_undo),
     .extra_capacity = sizeof(((df_tag_review_view_block*)0)->new_name_undo)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_tag_review_view_block, sep)},
	{.kind = UI_LABEL, .id = ID_TR_BULK_INFO, .label = DF_T_BULK_UNDO_INFO, .flags = UI_WRAP},
};

typedef struct df_tag_review_state
{
	df_tag_review_view_block block;
	df_view_list list;
	df_tag_review_subject subject;
	char tag[DF_NAME_CAP];
	bool rename;
	bool has_holders;
	/* The holders' query will not answer - refused, or dropped where a test's mode change drops it - so the review
	   shows it failed rather than searching on. Cleared with has_holders wherever a review starts. */
	bool query_lost;
	df_item_set holders;
	uint64_t generation;
	df_cancel query_cancel;
	df_array plan;  /* df_tag_review_plan_entry */
	df_array vocab; /* df_tag_vocab_entry */
	uint64_t made;
	char title[DF_LINE_CAP];
	df_view_bars bars;
} df_tag_review_state;

static df_tag_review_state state = {
	.block = {.view = {.def = tag_review_view_def,
                       .count = (uint32_t)(sizeof tag_review_view_def / sizeof tag_review_view_def[0]),
                       .size = sizeof(df_tag_review_view_block),
                       .name = DD_STR("tag_review")}},
};

static bool state_initialized = false;

static void ensure_init(void)
{
	if (state_initialized)
	{
		return;
	}
	state_initialized = true;
	df_view_list_init(&state.list, &state.block.view, ID_TR_TABLE, 3);
	static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_TAGS_COLUMN_ITEM, DF_TEXT_EMPTY, DF_T_TAGS_COLUMN_RESULT,
	                                                    DF_TEXT_EMPTY, DF_TEXT_EMPTY};
	df_view_list_set_columns(&state.list, titles, NULL, DF_T_TAGS_VIEW_EMPTY_MESSAGE);
	df_array_init(&state.plan, sizeof(df_tag_review_plan_entry));
	df_array_init(&state.vocab, sizeof(df_tag_vocab_entry));
}

/* ---- Completion & Planning ----------------------------------------------------------------------------------- */

dd_status df_complete_tag_name(dd_string text, size_t caret, df_tag_vocab_view known, size_t* out_start,
                               df_array* out_offers)
{
	*out_start = 0;
	if (caret != text.len)
	{
		return DD_OK;
	}
	size_t start = 0;
	while (start < text.len && text.p[start] == ' ')
	{
		++start;
	}
	if (start == text.len)
	{
		return DD_OK;
	}
	*out_start = start;
	return df_tags_completing((dd_string){text.p + start, text.len - start}, known, out_offers);
}

void df_tag_review_edit_init(df_tag_review_edit* e)
{
	df_metadata_edits_init(&e->written);
	df_metadata_edits_init(&e->undo);
	e->after[0] = 0;
}

void df_tag_review_edit_free(df_tag_review_edit* e)
{
	df_metadata_edits_free(&e->written);
	df_metadata_edits_free(&e->undo);
}

bool df_plan_tag_review(dd_string item_tags, dd_string tag, dd_string new_name, df_tag_review_edit* out)
{
	df_tag_set held;
	df_tag_set_init(&held);
	(void)df_tag_set_parse(&held, item_tags);

	dd_string name = txt_str_trim(new_name);
	df_array spellings;
	df_array_init(&spellings, sizeof(dd_string));
	bool holds_name = false;

	for (size_t i = 0; i < df_tag_set_size(&held); ++i)
	{
		dd_string t = df_tag_set_at(&held, i);
		if (df_same_tag(t, tag))
		{
			dd_string* slot = (dd_string*)df_array_push(&spellings);
			if (slot != NULL)
			{
				*slot = t;
			}
		}
		else if (name.len > 0 && df_same_tag(t, name))
		{
			holds_name = true;
		}
	}

	if (spellings.count == 0)
	{
		df_array_free(&spellings);
		df_tag_set_free(&held);
		return false;
	}

	df_tag_review_edit_init(out);
	(void)df_tag_set_append(&out->written.remove_tags,
	                        (dd_view_string){(const dd_string*)spellings.p, spellings.count});
	(void)df_tag_set_append(&out->undo.add_tags, (dd_view_string){(const dd_string*)spellings.p, spellings.count});
	df_array_free(&spellings);

	if (name.len > 0 && !holds_name)
	{
		(void)df_tag_set_add_one(&out->written.add_tags, name);
		(void)df_tag_set_add_one(&out->undo.remove_tags, name);
	}

	df_tag_set after;
	df_tag_set_init(&after);
	(void)df_tag_set_copy(&after, &held);
	(void)df_tag_set_remove(&after, &out->written.remove_tags);
	(void)df_tag_set_add(&after, &out->written.add_tags);
	(void)df_tag_set_make_unique(&after);

	char held_buf[DF_TAGS_TEXT_CAP];
	dd_string held_str = df_tag_set_to_string(&held, df_cs(" "), false, dd_slice_of(held_buf, sizeof held_buf));
	dd_string after_str = df_tag_set_to_string(&after, df_cs(" "), false, dd_slice_of(out->after, sizeof out->after));

	df_tag_set_free(&after);
	df_tag_set_free(&held);

	if (dd_string_eq(after_str, held_str))
	{
		df_tag_review_edit_free(out);
		return false;
	}

	return true;
}

static dd_string cannot_change_item(const df_item* item, dd_slice_u8 err_buf)
{
	df_item_set single;
	df_item_set_init(&single);
	(void)df_item_set_add(&single, item);
	df_process_result checked = df_item_set_can_process(&single, DF_PROCESS_CAN_SAVE_METADATA, false, NULL);
	df_item_set_free(&single);

	if (checked.code == DF_PROCESS_RESULT_OK)
	{
		return (dd_string){NULL, 0};
	}

	switch (checked.code)
	{
	case DF_PROCESS_RESULT_READ_ONLY: return df_text_copy(err_buf, df_tt(DF_T_NOT_SUPPORTED_READONLY));
	case DF_PROCESS_RESULT_CANNOT_EMBED_XMP: return df_text_copy(err_buf, df_tt(DF_T_NOT_SUPPORTED_READONLY_METADATA));
	case DF_PROCESS_RESULT_CANNOT_EDIT:
		return df_format1(df_tt(DF_T_CANNOT_EDIT_FMT), df_cs(checked.first_file_extension), err_buf);
	case DF_PROCESS_RESULT_OK:
	case DF_PROCESS_RESULT_NOTHING_SELECTED:
	case DF_PROCESS_RESULT_CLOUD_ITEM:
	case DF_PROCESS_RESULT_NOT_PHOTO:
	case DF_PROCESS_RESULT_CANNOT_SAVE_PIXELS:
	case DF_PROCESS_RESULT_FOLDER:
	default: return df_process_result_to_string(&checked, err_buf);
	}
}

static void tag_review_clear_plan(void)
{
	for (size_t i = 0; i < state.plan.count; ++i)
	{
		df_tag_review_plan_entry* e = (df_tag_review_plan_entry*)df_array_at(&state.plan, i);
		df_index_folder_release(e->item.folder);
		e->item.folder = NULL;
		df_tag_review_edit_free(&e->edit);
	}
	df_array_clear(&state.plan);
}

static void tag_review_show_target(const df_view_state* s)
{
	if (state.subject == DF_TAG_REVIEW_UNDO)
	{
		const df_bulk_change* change = s->bulk_change;
		(void)df_text_copy(dd_slice_of(state.block.info_heading_buf, sizeof state.block.info_heading_buf),
		                   ui_messages_text()->menu_undo);
		(void)df_text_copy(dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf),
		                   change != NULL ? df_cs(change->what) : df_string_empty());
	}
	else
	{
		(void)df_text_copy(dd_slice_of(state.block.info_heading_buf, sizeof state.block.info_heading_buf),
		                   df_tt(DF_T_TAGS_TITLE));
		(void)df_format1(df_tt(state.rename ? DF_T_TAG_RENAME_INFO_FMT : DF_T_TAG_REMOVE_INFO_FMT), df_cs(state.tag),
		                 dd_slice_of(state.block.info_text_buf, sizeof state.block.info_text_buf));
	}

	if (state.subject == DF_TAG_REVIEW_UNDO)
	{
		if (s->bulk_change != NULL)
		{
			(void)df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)s->bulk_change->items.count, 0,
			                       dd_slice_of(state.block.count_buf, sizeof state.block.count_buf));
		}
		else
		{
			(void)df_text_copy(dd_slice_of(state.block.count_buf, sizeof state.block.count_buf),
			                   df_tt(DF_T_SEARCHING_TEXT));
		}
	}
	else if (state.has_holders)
	{
		(void)df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)state.holders.items.count, 0,
		                       dd_slice_of(state.block.count_buf, sizeof state.block.count_buf));
	}
	else
	{
		(void)df_text_copy(dd_slice_of(state.block.count_buf, sizeof state.block.count_buf),
		                   df_tt(state.query_lost ? DF_T_RESULT_FAILED : DF_T_SEARCHING_TEXT));
	}

	ui_show(&state.block.view, ID_TR_NAME_EDIT, state.subject == DF_TAG_REVIEW_CHANGE && state.rename);
	ui_update_view(&state.block.view);
}

static bool tag_review_build_change_rows(df_array* out_rows)
{
	if (!state.has_holders)
	{
		return true;
	}

	const dd_allocator* alloc = df_alloc();
	df_tag_review_edit* edit = dd_alloc(alloc, sizeof *edit);
	if (edit == NULL)
	{
		df_log(df_cs("Tag review"), df_cs("could not allocate plan scratch"));
		return false;
	}

	static const uint32_t changed_color = UINT32_C(0xFFD47800);
	static const uint32_t unchanged_color = UINT32_C(0xFF888888);
	dd_string name = state.rename ? txt_str_trim(df_cs(state.block.new_name_buf)) : (dd_string){NULL, 0};
	bool named = !state.rename || name.len > 0;

	df_array unchanged;
	df_array_init(&unchanged, sizeof(df_list_row));

	char reason_buf[DF_LINE_CAP];

	for (size_t i = 0; i < state.holders.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&state.holders.items, i);
		dd_string reason = cannot_change_item(item, dd_slice_of(reason_buf, sizeof reason_buf));
		const df_item_metadata* md = df_item_metadata_of(item);

		bool has_edit = named && reason.len == 0 && md != NULL &&
		                df_plan_tag_review(md->tags, df_cs(state.tag), name, edit);

		df_list_row row;
		memset(&row, 0, sizeof row);
		row.work_index = -1;
		(void)df_text_copy(dd_slice_of(row.col[0], sizeof row.col[0]), item->name);

		if (has_edit)
		{
			(void)df_text_copy(dd_slice_of(row.col[2], sizeof row.col[2]), df_cs(edit->after));
			row.text_color[2] = changed_color;
			row.icons[1] = DF_ICON_NEXT;
			row.work_index = (int32_t)state.plan.count;

			df_tag_review_plan_entry* pe = (df_tag_review_plan_entry*)df_array_push(&state.plan);
			if (pe != NULL)
			{
				pe->item = *item;
				df_index_folder_retain(item->folder);
				pe->edit = *edit;
			}
			else
			{
				df_tag_review_edit_free(edit);
			}
			(void)df_array_append(out_rows, (dd_view_u8){(const uint8_t*)&row, sizeof row});
		}
		else
		{
			(void)df_text_copy(dd_slice_of(row.col[2], sizeof row.col[2]),
			                   reason.len == 0 ? df_tt(DF_T_TAGS_UNCHANGED) : reason);
			row.text_color[2] = unchanged_color;
			(void)df_array_append(&unchanged, (dd_view_u8){(const uint8_t*)&row, sizeof row});
		}
	}

	if (unchanged.count > 0)
	{
		(void)df_array_append(out_rows, df_array_bytes(&unchanged));
	}
	df_array_free(&unchanged);
	dd_free(alloc, edit, sizeof *edit);
	return true;
}

static void tag_review_build_undo_rows(const df_view_state* s, df_array* out_rows)
{
	const df_bulk_change* change = s->bulk_change;
	if (change == NULL)
	{
		return;
	}

	static const uint32_t changed_color = UINT32_C(0xFFD47800);
	df_item_set items;
	df_item_set_init(&items);
	(void)df_view_state_bulk_change_items(s, change, &items);

	char after_buf[DF_TAGS_TEXT_CAP];

	for (size_t n = 0; n < items.items.count && n < change->items.count; ++n)
	{
		const df_item* item = (const df_item*)df_array_at(&items.items, n);
		const df_bulk_change_item* bci = (const df_bulk_change_item*)df_array_at(&change->items, n);
		const df_item_metadata* md = df_item_metadata_of(item);

		df_tag_set after;
		df_tag_set_init(&after);
		if (md != NULL && md->tags.len > 0)
		{
			(void)df_tag_set_parse(&after, md->tags);
		}
		(void)df_tag_set_remove(&after, &bci->undo->edits.remove_tags);
		(void)df_tag_set_add(&after, &bci->undo->edits.add_tags);
		(void)df_tag_set_make_unique(&after);

		dd_string after_str = df_tag_set_to_string(&after, df_cs(" "), false, dd_slice_of(after_buf, sizeof after_buf));

		df_list_row* row = (df_list_row*)df_array_push(out_rows);
		if (row != NULL)
		{
			memset(row, 0, sizeof *row);
			(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), item->name);
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), after_str);
			row->text_color[2] = changed_color;
			row->icons[1] = DF_ICON_NEXT;
			row->work_index = (int32_t)n;
		}
		df_tag_set_free(&after);
	}

	df_item_set_free(&items);
}

void df_tag_review_refresh(df_view_state* s)
{
	ensure_init();
	if (state.list.processing_active)
	{
		return;
	}
	state.list.showing_results = false;
	tag_review_clear_plan();

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	bool built = true;
	if (state.subject == DF_TAG_REVIEW_UNDO)
	{
		tag_review_build_undo_rows(s, &rows);
	}
	else
	{
		built = tag_review_build_change_rows(&rows);
	}

	size_t changes = state.subject == DF_TAG_REVIEW_UNDO ? rows.count : state.plan.count;
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);

	if (!built)
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_RESULT_FAILED));
	}
	else if (df_tag_review_reviewing())
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_SEARCHING_TEXT));
	}
	else if (state.subject == DF_TAG_REVIEW_CHANGE && state.query_lost)
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_RESULT_FAILED));
	}
	else
	{
		dd_string ch = df_tt(DF_T_CHANGES);
		snprintf(state.list.status, sizeof state.list.status, "%zu %.*s", changes, (int)ch.len, (const char*)ch.p);
	}

	tag_review_show_target(s);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

/* ---- Tag Query Worker ---------------------------------------------------------------------------------------- */

typedef struct df_tag_review_query_task
{
	df_view_state* s;
	df_search search;
	dd_string tag; /* interned */
	uint64_t generation;
	uint32_t cancel_gen;
	df_array found; /* df_query_item */
} df_tag_review_query_task;

/* The review a lost query was for: its generation alone, as the task is gone. */
typedef struct df_tag_review_lost_msg
{
	uint64_t generation;
} df_tag_review_lost_msg;

static void tag_review_query_task_free(df_tag_review_query_task* t)
{
	df_query_item_array_free(&t->found);
	dd_free(df_alloc(), t, sizeof *t);
}

/* The review whose query will not answer shows it failed, unless a newer review has begun since. */
static void tag_review_lost_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_tag_review_lost_msg))
	{
		return;
	}
	df_tag_review_lost_msg msg;
	memcpy(&msg, payload.p, sizeof msg);
	if (msg.generation != state.generation || state.subject != DF_TAG_REVIEW_CHANGE || state.has_holders ||
	    state.query_lost)
	{
		return;
	}
	state.query_lost = true;
	df_tag_review_refresh(df_view_state_instance());
}

/* Frees a query whose worker or answer will not run, and tells the UI thread its review will get no holders. Any
   thread. */
static void tag_review_query_release(void* block)
{
	df_tag_review_query_task* t = (df_tag_review_query_task*)block;
	const df_tag_review_lost_msg msg = {.generation = t->generation};
	tag_review_query_task_free(t);
	(void)df_ui_post(tag_review_lost_ui, DF_PAYLOAD(msg));
}

static void tag_review_query_cb(void* ctx, df_array* results, bool complete)
{
	(void)complete;
	df_tag_review_query_task* t = (df_tag_review_query_task*)ctx;
	df_query_item_array_free(&t->found);
	t->found = *results;
	df_array_init(results, sizeof(df_query_item));
}

static void tag_review_query_done_ui(void* block)
{
	df_tag_review_query_task* t = (df_tag_review_query_task*)block;

	if (t->generation != state.generation || state.subject != DF_TAG_REVIEW_CHANGE)
	{
		tag_review_query_task_free(t);
		return;
	}

	df_item_set_free(&state.holders);
	df_item_set_init(&state.holders);
	(void)df_index_state_materialize_query_items(t->s->item_index, &t->found, &t->s->listing, &state.holders);
	state.has_holders = true;
	state.query_lost = false;

	tag_review_show_target(t->s);
	df_tag_review_refresh(t->s);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT);

	tag_review_query_task_free(t);
}

static void tag_review_query_worker(void* block)
{
	df_tag_review_query_task* t = (df_tag_review_query_task*)block;

	df_index_state_query_items(t->s->item_index, &t->search, tag_review_query_cb, t, &state.query_cancel, t->cancel_gen,
	                           DF_SEARCH_EXECUTION_AUTOMATIC);

	/* Keep only file items that hold the exact tag. */
	size_t write_idx = 0;
	for (size_t i = 0; i < t->found.count; ++i)
	{
		df_query_item* qi = (df_query_item*)df_array_at(&t->found, i);
		bool keep = false;
		if (qi->kind == DF_QUERY_ITEM_FILE && qi->file.has_metadata)
		{
			df_tag_set held;
			df_tag_set_init(&held);
			(void)df_tag_set_parse(&held, qi->file.metadata.tags);
			for (size_t j = 0; j < df_tag_set_size(&held); ++j)
			{
				if (df_same_tag(df_tag_set_at(&held, j), t->tag))
				{
					keep = true;
					break;
				}
			}
			df_tag_set_free(&held);
		}
		if (keep)
		{
			if (write_idx != i)
			{
				df_query_item* dst = (df_query_item*)df_array_at(&t->found, write_idx);
				*dst = *qi;
			}
			++write_idx;
		}
		else if (qi->folder != NULL)
		{
			df_shared_release(&qi->folder->shared);
		}
	}
	t->found.count = write_idx;

	(void)df_ui_post_owned(tag_review_query_done_ui, t, tag_review_query_release);
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

bool df_tag_review_is_open(void)
{
	return state.subject != DF_TAG_REVIEW_NONE;
}

bool df_tag_review_reviews_undo(void)
{
	return state.subject == DF_TAG_REVIEW_UNDO && !state.list.showing_results;
}

bool df_tag_review_reviewing(void)
{
	return state.subject == DF_TAG_REVIEW_CHANGE && !state.has_holders && !state.query_lost;
}

void df_tag_review_tag(df_view_state* s, dd_string tag, bool rename)
{
	ensure_init();
	if (state.list.processing_active)
	{
		return;
	}

	state.subject = DF_TAG_REVIEW_CHANGE;
	(void)df_text_copy(dd_slice_of(state.tag, sizeof state.tag), tag);
	state.rename = rename;
	state.block.new_name_buf[0] = 0;
	state.block.new_name_undo[0] = 0;
	df_item_set_free(&state.holders);
	df_item_set_init(&state.holders);
	state.has_holders = false;
	state.query_lost = false;
	tag_review_clear_plan();
	state.made = 0;
	uint64_t gen = ++state.generation;
	uint32_t cancel_gen = df_cancel_begin(&state.query_cancel);

	df_array_clear(&state.vocab);
	(void)df_collection_tag_vocabulary(s, tag, &state.vocab);

	df_tag_review_query_task* t = (df_tag_review_query_task*)dd_alloc(df_alloc(), sizeof *t);
	if (t == NULL)
	{
		state.query_lost = true;
	}
	else
	{
		memset(t, 0, sizeof *t);
		t->s = s;
		df_search_init(&t->search);
		df_search_term term = df_search_term_make_prop_text(DF_PROP_TAG, tag, df_search_term_modifier_make(true));
		(void)df_search_add_term(&t->search, &term);
		t->tag = df_intern(tag);
		t->generation = gen;
		t->cancel_gen = cancel_gen;
		df_array_init(&t->found, sizeof(df_query_item));

		/* A review whose query never starts shows it failed rather than searching on; choosing the tag again asks
		   again. */
		const dd_status st = df_async_post_owned(DF_QUEUE_QUERY, tag_review_query_worker, t, tag_review_query_release);
		if (st != DD_OK)
		{
			state.query_lost = true;
			if (!df_app_is_closing())
			{
				df_log(df_cs("tag review"), dd_status_name(st));
			}
		}
	}

	df_tag_review_refresh(s);
}

void df_tag_review_undo(df_view_state* s)
{
	ensure_init();
	if (state.list.processing_active)
	{
		return;
	}

	state.subject = DF_TAG_REVIEW_UNDO;
	state.tag[0] = 0;
	state.rename = false;
	state.block.new_name_buf[0] = 0;
	state.block.new_name_undo[0] = 0;
	df_item_set_free(&state.holders);
	df_item_set_init(&state.holders);
	state.has_holders = false;
	state.query_lost = false;
	tag_review_clear_plan();
	state.made = 0;
	++state.generation;
	df_tag_review_refresh(s);
}

bool df_tag_review_can_run(void)
{
	return state.subject == DF_TAG_REVIEW_CHANGE && !state.list.showing_results && state.plan.count > 0;
}

void df_tag_review_run(df_view_state* s)
{
	if (!df_tag_review_can_run() || state.list.processing_active)
	{
		return;
	}

	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* named = dd_alloc(alloc, sizeof *named);
	if (named == NULL)
	{
		df_log(df_cs("Tag review"), df_cs("could not allocate metadata edits"));
		return;
	}

	dd_string name = state.rename ? txt_str_trim(df_cs(state.block.new_name_buf)) : (dd_string){NULL, 0};
	df_metadata_edits_init(named);
	(void)df_tag_set_add_one(&named->remove_tags, df_cs(state.tag));
	if (name.len > 0)
	{
		(void)df_tag_set_add_one(&named->add_tags, name);
	}

	char what_buf[DF_LINE_CAP];
	dd_string what = df_describe_edits(named, df_tt(DF_T_TAG_ADD_REMOVE), dd_slice_of(what_buf, sizeof what_buf));
	df_metadata_edits_free(named);
	dd_free(alloc, named, sizeof *named);

	df_bulk_change* change = df_bulk_change_make(DF_ICON_TAG, df_intern(what), DF_VIEW_TYPE_TAGS);
	if (change == NULL)
	{
		return;
	}

	df_item_set items;
	df_item_set_init(&items);

	for (size_t i = 0; i < state.plan.count; ++i)
	{
		const df_tag_review_plan_entry* pe = (const df_tag_review_plan_entry*)df_array_at(&state.plan, i);
		(void)df_item_set_add(&items, &pe->item);
		char path_buf[DF_PATH_CAP];
		dd_string item_path = df_intern(df_item_path(&pe->item, dd_slice_of(path_buf, sizeof path_buf)));
		df_shared_metadata_edits* sw = df_shared_metadata_edits_make(&pe->edit.written);
		df_shared_metadata_edits* su = df_shared_metadata_edits_make(&pe->edit.undo);
		if (sw != NULL && su != NULL)
		{
			(void)df_bulk_change_add_item(change, item_path, sw, su);
		}
		df_shared_metadata_edits_release(sw);
		df_shared_metadata_edits_release(su);
	}

	df_view_list_begin_processing(&state.list, items.items.count);
	(void)df_text_copy(dd_slice_of(state.list.review_status, sizeof state.list.review_status),
	                   df_cs(state.list.status));
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	df_view_command_status* run_status = df_view_list_make_run_status(&state.list, state.list.processing_generation,
	                                                                  NULL, NULL);
	const df_results results = df_view_command_status_results(run_status);
	state.made = df_view_state_run_bulk_change(s, &results, change, &items, (df_bulk_completion){0});
	df_view_command_status_release(run_status);
	df_bulk_change_release(change);
	df_item_set_free(&items);

	if (name.len > 0)
	{
		df_recent_state_add(&s->recent_tags, name);
	}
}

bool df_tag_review_can_undo(const df_view_state* s)
{
	const df_bulk_change* change = s->bulk_change;
	if (change == NULL || change->view != DF_VIEW_TYPE_TAGS || state.list.processing_active)
	{
		return false;
	}
	if (state.subject == DF_TAG_REVIEW_UNDO)
	{
		return !state.list.showing_results;
	}
	return state.subject == DF_TAG_REVIEW_CHANGE && state.list.showing_results && change->id == state.made;
}

void df_tag_review_do_undo(df_view_state* s)
{
	if (!df_tag_review_can_undo(s))
	{
		return;
	}

	state.subject = DF_TAG_REVIEW_UNDO;
	df_tag_review_refresh(s);

	const df_bulk_change* change = s->bulk_change;
	df_view_list_begin_processing(&state.list, change->items.count);
	(void)df_text_copy(dd_slice_of(state.list.review_status, sizeof state.list.review_status),
	                   df_cs(state.list.status));
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	df_view_command_status* run_status = df_view_list_make_run_status(&state.list, state.list.processing_generation,
	                                                                  NULL, NULL);
	const df_results results = df_view_command_status_results(run_status);
	df_view_state_undo_bulk_change(s, &results, (df_bulk_completion){0});
	df_view_command_status_release(run_status);
}

ui_view* df_tag_review_view(void)
{
	return &state.block.view;
}

uint32_t df_tag_review_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_TAGS))
	{
		return UI_DONE;
	}
	df_view_state* s = (df_view_state*)app;

	switch (e->type)
	{
	case UI_EV_OPENED:
		tag_review_show_target(s);
		if (state.subject == DF_TAG_REVIEW_CHANGE && state.rename)
		{
			(void)ui_focus(view, ID_TR_NAME_EDIT);
		}
		return UI_DONE;

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (e->id == ID_TR_NAME_EDIT)
		{
			df_tag_review_refresh(s);
			return UI_DONE;
		}
		break;

	case UI_Q_COMPLETIONS:
		if (e->id == ID_TR_NAME_EDIT)
		{
			size_t start = 0;
			df_array offers;
			df_array_init(&offers, sizeof(dd_string));
			size_t caret = state.block.name_edit.line.caret;
			if (caret > e->in.text.len)
			{
				caret = e->in.text.len;
			}
			(void)df_complete_tag_name(e->in.text, caret,
			                           (df_tag_vocab_view){(const df_tag_vocab_entry*)state.vocab.p, state.vocab.count},
			                           &start, &offers);
			for (size_t i = 0; i < offers.count; ++i)
			{
				ui_choice c = {.text = *(const dd_string*)df_array_at(&offers, i), .item = i + 1};
				(void)ui_reply_choice(reply, &c);
			}
			df_array_free(&offers);
			return UI_ANSWERED;
		}
		break;

	default: break;
	}

	return df_view_list_handle_event(&state.list, e, reply);
}

void df_tag_review_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	ensure_init();
	df_view_list_activate(&state.list);
	df_tag_review_refresh(s);
}

void df_tag_review_deactivate(df_view_state* s)
{
	(void)s;
	df_view_list_abandon_processing(&state.list);
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	state.list.status[0] = 0;
	state.subject = DF_TAG_REVIEW_NONE;
	df_item_set_free(&state.holders);
	df_item_set_init(&state.holders);
	state.has_holders = false;
	state.query_lost = false;
	tag_review_clear_plan();
	state.made = 0;
	++state.generation;
	(void)df_cancel_begin(&state.query_cancel);
}

bool df_tag_review_can_exit(void)
{
	return !state.list.processing_active;
}

static void on_tag_review_confirm_exit_done(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK)
	{
		(void)df_view_list_cancel_processing(&state.list);
		df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
	}
}

bool df_tag_review_confirm_exit(void)
{
	if (!state.list.processing_active)
	{
		return true;
	}
	df_view_list_confirm_exit_while_processing(&state.list, df_tt(DF_T_TAG_ADD_REMOVE), on_tag_review_confirm_exit_done,
	                                           NULL);
	return false;
}

void df_tag_review_exit(df_view_state* s)
{
	if (!df_tag_review_confirm_exit())
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

void df_tag_review_cancel_operation(void)
{
	(void)df_view_list_cancel_processing(&state.list);
}

dd_string df_tag_review_operation_name(void)
{
	return df_tt(DF_T_TAG_ADD_REMOVE);
}

dd_string df_tag_review_title(void)
{
	const dd_string cmd = df_tt(DF_T_TAGS_TITLE);
	const int n = snprintf(state.title, sizeof state.title, "Diffractor: %.*s", (int)cmd.len, (const char*)cmd.p);
	return n > 0 ? dd_string_make((const uint8_t*)state.title, (size_t)n) : cmd;
}

dd_string df_tag_review_status(void)
{
	return df_cs(state.list.status);
}

df_view_progress df_tag_review_progress(void)
{
	return df_view_list_progress(&state.list);
}

const df_view_bars* df_tag_review_bars(df_view_state* s)
{
	if (df_tag_review_can_undo(s))
	{
		const df_bar_entry bottom[1] = {df_bar_cmd(DF_CMD_TAGS_UNDO)};
		state.bars = df_task_view_bars((df_bar_entry_view){bottom, 1});
		return &state.bars;
	}
	if (state.subject == DF_TAG_REVIEW_CHANGE && !state.list.showing_results)
	{
		const df_bar_entry bottom[1] = {df_bar_cmd(DF_CMD_TAGS_RUN)};
		state.bars = df_task_view_bars((df_bar_entry_view){bottom, 1});
		return &state.bars;
	}
	state.bars = df_task_view_bars((df_bar_entry_view){NULL, 0});
	return &state.bars;
}

void df_tag_review_reset(void)
{
	tag_review_clear_plan();
	df_array_free(&state.plan);
	df_array_init(&state.plan, sizeof(df_tag_review_plan_entry));
	df_array_free(&state.vocab);
	df_array_init(&state.vocab, sizeof(df_tag_vocab_entry));
	df_item_set_free(&state.holders);
	df_item_set_init(&state.holders);
	df_view_list_free(&state.list);
	state_initialized = false;
	state.subject = DF_TAG_REVIEW_NONE;
	state.tag[0] = 0;
	state.rename = false;
	state.has_holders = false;
	state.query_lost = false;
	state.generation = 0;
	state.made = 0;
	state.block.new_name_buf[0] = 0;
	state.block.new_name_undo[0] = 0;
	state.title[0] = 0;
}

size_t df_tag_review_row_count_for_test(void)
{
	return state.list.rows.count;
}
