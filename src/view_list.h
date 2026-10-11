// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The row list the task views share (Rename, Import, Sync, Convert/Metadata/Date, Tags).
// df_view_list binds fixed df_list_row records in a df_array to a libdesktop UI_TABLE with a
// static ui_field table, handles heading sorting (ascending -> descending -> review order),
// selection, clipboard copy, and tracks a run's progress and per-row Status column;
// df_view_command_status is the df_status_sink a run reports through; and the collision policy
// helpers are defined once here for every operation that writes to a destination.

#ifndef DF_VIEW_LIST_H
#define DF_VIEW_LIST_H

#include "app_icons.h"
#include "app_text.h"
#include "df_async.h"
#include "df_base.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model.h"
#include "ui_dialog.h"
#include "ui_view.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_LIST_MAX_COLS = 5
};

/* ---- Operation result & row records -------------------------------------------------------------------------- */

typedef struct df_view_operation_result
{
	dd_string name; /* interned */
	df_item_status status;
} df_view_operation_result;

typedef struct df_view_operation_result_view
{
	const df_view_operation_result* p;
	size_t len;
} df_view_operation_result_view;

typedef struct df_item_status_view
{
	const df_item_status* p;
	size_t len;
} df_item_status_view;

/* One row of a task view's review table. Plain fixed-size record stored in df_view_list.rows and bound to UI_TABLE. */
typedef struct df_list_row
{
	uint64_t key;     /* 1-based stable key for UI_TABLE; never 0 */
	uint8_t ui_state; /* UI_USE_STATE: UI_ITEM_* */
	uint8_t reserved[7];
	char col[DF_LIST_MAX_COLS][DF_LINE_CAP];
	int64_t sort_keys[DF_LIST_MAX_COLS]; /* numeric sort keys when has_sort_key[c] is true */
	bool has_sort_key[DF_LIST_MAX_COLS];
	df_icon icon;                          /* drawn before the first column, where the list has row_icons */
	uint32_t text_color[DF_LIST_MAX_COLS]; /* 0: theme default */
	int32_t work_index;                    /* index into the run's work/plan array, or -1 */
	int32_t result_index;                  /* 0-based review order index */
} df_list_row;

typedef struct df_list_row_view
{
	const df_list_row* p;
	size_t len;
} df_list_row_view;

/* ---- Collision policy helpers -------------------------------------------------------------------------------- */

/* Radio choice IDs for UI_RADIO (1-based since id 0 is unnamed in ui_def). */
enum
{
	DF_COLLISION_RADIO_BLOCK = 1,
	DF_COLLISION_RADIO_SKIP = 2,
	DF_COLLISION_RADIO_AUTO_RENAME = 3,
	DF_COLLISION_RADIO_REPLACE = 4
};

/* Clamps policy to the choices offered by an operation (auto_rename, block_run/skip). Pure. */
df_collision_policy df_collision_policy_clamp(df_collision_policy value, bool allow_auto_rename,
                                              bool allow_block_and_skip);

/* Converts between df_collision_policy and 1-based UI_RADIO choice IDs. Pure. */
uint32_t df_collision_policy_to_radio(df_collision_policy policy);
df_collision_policy df_collision_policy_from_radio(uint32_t radio_id, bool allow_block_and_skip);

/* ---- Shared review list -------------------------------------------------------------------------------------- */

typedef struct df_view_list
{
	ui_view* view;     /* owning view block */
	uint32_t table_id; /* UI_TABLE control id in view */
	uint32_t col_count;
	df_text_id col_titles[DF_LIST_MAX_COLS];
	bool col_first_ascending[DF_LIST_MAX_COLS];
	df_text_id empty_message;

	df_array rows;  /* df_list_row */
	df_array order; /* uint32_t indexes into rows */
	ui_field fields[DF_LIST_MAX_COLS + 3];

	int32_t sort_col; /* -1: review order */
	bool sort_descending;
	bool showing_results;
	bool row_icons; /* the first column leaves room for a row's icon: the view's, set after df_view_list_init */
	bool refresh_requested;

	bool processing_active;
	int64_t progress_done;
	int64_t progress_total;
	size_t processing_generation;
	df_cancel processing_cancel;
	uint32_t processing_cancel_gen;
	int32_t active_work_index;

	char status[DF_LINE_CAP];
	char review_status[DF_LINE_CAP];
} df_view_list;

/* What a list with no rows says in their place: a member of the view's block, laid over its table by
   DF_LIST_TABLE_ROWS. */
typedef struct df_list_message
{
	ui_box_state box;
	ui_label_state label;
	char text[DF_LINE_CAP];
} df_list_message;

enum
{
	DF_LIST_ID_MESSAGE = 0xFE01,
	DF_LIST_ID_MESSAGE_TEXT = 0xFE02
};

/* The rows of a split's leading pane: a review table sharing the split's rail, under the list's message. message is
   the offset of the block's df_list_message. */
#define DF_LIST_TABLE_ROWS(table_id, table_state, message)                                                             \
	{.kind = UI_DOCK, .children = 2, .grow = 1},                                                                       \
		{.kind = UI_TABLE, .id = (table_id), .dock = UI_FILL, .flags = UI_SCROLL_SPLIT_RAIL, .state = (table_state)},  \
		{.kind = UI_COLUMN,                                                                                            \
	     .children = 3,                                                                                                \
	     .id = DF_LIST_ID_MESSAGE,                                                                                     \
	     .dock = UI_OVER,                                                                                              \
	     .pad = 24,                                                                                                    \
	     .flags = UI_HIDDEN,                                                                                           \
	     .state = (message) + offsetof(df_list_message, box)},                                                         \
		{.kind = UI_SPACER, .grow = 1},                                                                                \
		{.kind = UI_LABEL,                                                                                             \
	     .id = DF_LIST_ID_MESSAGE_TEXT,                                                                                \
	     .flags = UI_WRAP,                                                                                             \
	     .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,                                                                 \
	     .state = (message) + offsetof(df_list_message, label),                                                        \
	     .buffer = (message) + offsetof(df_list_message, text),                                                        \
	     .capacity = DF_LINE_CAP},                                                                                     \
		{.kind = UI_SPACER, .grow = 1}

/* Shows the list's message while it has no rows: status during a run whose total is not known yet, else the list's
   empty message. Reads status. UI thread. */
void df_view_list_sync_message(df_view_list* list, dd_string status);

/* Initializes list for view's UI_TABLE control table_id with col_count review columns (1..DF_LIST_MAX_COLS-1).
   UI thread. */
void df_view_list_init(df_view_list* list, ui_view* view, uint32_t table_id, uint32_t col_count);

/* Frees list's row and order arrays. UI thread. */
void df_view_list_free(df_view_list* list);

/* Configures column heading text ids, initial sort directions (true = ascending first), and empty message.
   Reads titles and first_ascending (may be NULL for all-ascending). UI thread. */
void df_view_list_set_columns(df_view_list* list, const df_text_id titles[DF_LIST_MAX_COLS],
                              const bool first_ascending[DF_LIST_MAX_COLS], df_text_id empty_message);

/* Resets sort state on view activation. UI thread. */
void df_view_list_activate(df_view_list* list);

/* Clears transient state on view deactivation. UI thread. */
void df_view_list_deactivate(df_view_list* list);

/* Number of columns currently displayed (col_count + 1 when showing_results). UI thread. */
uint32_t df_view_list_column_count(const df_view_list* list);

/* Replaces list->rows with a copy of rows, assigns result_index/key, applies current sort, and binds UI_TABLE.
   UI thread. */
dd_status df_view_list_review_rows(df_view_list* list, df_list_row_view rows);

/* Binds list->rows and list->order to list->table_id using list->fields. UI thread. */
void df_view_list_bind(df_view_list* list);

/* Sorts list->order by col (-1 for review order) and descending, then rebinds UI_TABLE. UI thread. */
void df_view_list_sort(df_view_list* list, int32_t col, bool descending);

/* Handles a heading click for ui_field index field_index: cycles first_ascending -> opposite -> review order.
   UI thread. */
void df_view_list_click_heading(df_view_list* list, uint32_t field_index);

/* Recomputes list->order according to sort_col and sort_descending without rebinding. UI thread. */
void df_view_list_apply_sort(df_view_list* list);

/* Begins a run of total items, cancelling any prior run and bumping processing_generation. UI thread. */
void df_view_list_begin_processing(df_view_list* list, size_t total);

/* Marks work_index (at 1-based work_position) as currently processing and reveals it in UI_TABLE. UI thread. */
void df_view_list_processing_work_item(df_view_list* list, size_t work_index, size_t work_position);

/* Returns the index in list->rows matching work_index, or -1 if not found. UI thread. */
int32_t df_view_list_row_for_work_index(const df_view_list* list, size_t work_index);

/* Ends the active run, clearing progress and active row. UI thread. */
void df_view_list_end_processing(df_view_list* list);

/* Requests cancellation of the active run. Returns true if a run was active. UI thread. */
bool df_view_list_cancel_processing(df_view_list* list);

/* Abandons any pending analysis or run when leaving the view. UI thread. */
void df_view_list_abandon_processing(df_view_list* list);

/* Returns current progress for df_view_ops.progress. UI thread. */
df_view_progress df_view_list_progress(const df_view_list* list);

/* Records a reload request (from file notifications) and returns whether refresh_from_source should refresh.
   UI thread. */
void df_view_list_reload(df_view_list* list);
bool df_view_list_should_refresh_from_source(df_view_list* list);

/* Updates the Status column from statuses (in result_index order), sets showing_results, and rebinds UI_TABLE.
   UI thread. */
void df_view_list_show_statuses(df_view_list* list, df_item_status_view statuses);

/* Updates Status column from results and writes the formatted summary into out_summary (view of out_summary).
   UI thread. */
dd_string df_view_list_show_results(df_view_list* list, df_view_operation_result_view results, dd_slice_u8 out_summary);

/* Formats a one-sentence summary of results into out and returns a view of it. Any thread. */
dd_string df_view_list_format_operation_summary(df_view_operation_result_view results, dd_slice_u8 out);

/* Combines summary, message, and review_status into out and returns a view of it. Any thread. */
dd_string df_view_list_conclude_run(dd_string summary, dd_string message, dd_string review_status, dd_slice_u8 out);

/* Copies selected rows (or all if none) as tab-separated lines to the clipboard. Returns true if copied.
   UI thread. */
bool df_view_list_copy_rows(const df_view_list* list);

/* Clears table selection if any; returns true if anything was cleared. UI thread. */
bool df_view_list_escape(df_view_list* list);

/* Handles shared UI_TABLE events (UI_EV_SORT, UI_CMD_COPY / DF_CMD_EDIT_COPY, UI_Q_CELL).
   Returns UI_DONE / UI_ANSWERED when handled, UI_DEFAULT otherwise. UI thread. */
uint32_t df_view_list_handle_event(df_view_list* list, const ui_event* e, ui_reply* reply);

/* Shows a confirmation dialog if a run is active before exiting; calls on_done(ctx, DF_DIALOG_OK) if confirmed
   or if no run is active. UI thread. */
void df_view_list_confirm_exit_while_processing(df_view_list* list, dd_string operation_title, df_dialog_fn* on_done,
                                                void* ctx);

/* ---- Run status sink (replaces C++ view_command_status) ------------------------------------------------------ */

typedef struct df_view_command_status df_view_command_status;

/* Creates a retained df_view_command_status for list at generation. hold (may be NULL) is passed to release_hold
   when the run completes or the status is released. Caller releases with df_view_command_status_release after
   handing it to the worker (or worker releases when done). UI thread. */
df_view_command_status* df_view_list_make_run_status(df_view_list* list, size_t generation, void* hold,
                                                     void (*release_hold)(void* hold));

/* Returns the df_status_sink interface for status. Valid while status is retained. Any thread. */
df_status_sink df_view_command_status_sink(df_view_command_status* status);

/* status's sink with status as its hold, for a batch that keeps it alive while it runs. Null gives a zeroed
   df_results. */
df_results df_view_command_status_results(df_view_command_status* status);

/* Retains / releases status. Any thread. */
const df_view_command_status* df_view_command_status_retain(const df_view_command_status* status);
void df_view_command_status_release(const df_view_command_status* status);

#ifdef __cplusplus
}
#endif

#endif
