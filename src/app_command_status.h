// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Progress dialog and status tracking for long-running operations. Displays progress,
// handles cancellation, and shows success/failure results for batch processing commands.

#ifndef DF_APP_COMMAND_STATUS_H
#define DF_APP_COMMAND_STATUS_H

#include "app_icons.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/sys/sync.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_completion_type
{
	DF_COMPLETION_NONE = 0,
	DF_COMPLETION_SHOW_ERRORS,
	DF_COMPLETION_ABORT,
	DF_COMPLETION_COMPLETE
} df_completion_type;

typedef void df_command_status_done_fn(void* ctx);

/* Thread-safe progress and result tracker for a background command. Held as a df_shared block
   so workers and UI callbacks can retain and release references safely across threads. */
typedef struct df_command_status
{
	df_shared shared; /* kind DF_SHARED_COMMAND_STATUS */
	df_icon icon;
	char title[DF_LINE_CAP];

	sys_mutex lock;
	df_cancel cancel;
	uint32_t cancel_gen;
	bool dialog_cancelled;
	bool completed;
	bool closed;
	bool ui_callback_pending;
	bool status_dialog_held;

	bool has_progress;
	char progress_message[DF_LINE_CAP];
	int64_t progress_pos;
	int64_t progress_total;
	df_completion_type completion;
	char completion_message[DF_MESSAGE_CAP];

	int64_t pos;
	int64_t total;
	int64_t processed_count;
	int64_t failed_count;
	int64_t ignore_count;
	int64_t canceled_count;

	char processed_first_name[DF_NAME_CAP];
	char failed_first_name[DF_NAME_CAP];
	char ignore_first_name[DF_NAME_CAP];
	char canceled_first_name[DF_NAME_CAP];

	char error_message[DF_MESSAGE_CAP];
	char message[DF_MESSAGE_CAP];

	df_command_status_done_fn* on_done;
	void* on_done_ctx;

	/* Pending publication link. The pending list owns a hold while the status is queued. */
	struct df_command_status* drain_next;
} df_command_status;

/* Creates a command status and opens the non-blocking status dialog. Returned block has refs == 1;
   caller releases with df_command_status_release. UI thread. */
df_command_status* df_command_status_create(df_icon icon, dd_string title, size_t total, dd_string preparing,
                                            df_command_status_done_fn* on_done, void* on_done_ctx);

const df_command_status* df_command_status_retain(const df_command_status* st);
void df_command_status_release(const df_command_status* st);

/* Applies pending publications. UI thread. */
size_t df_command_status_drain_pending(void);

/* Discards pending publications without UI callbacks. UI thread, after all producers have stopped. */
void df_command_status_discard_at_shutdown(void);

/* Returns a df_status_sink wired to st. Valid while st is retained. */
df_status_sink df_command_status_sink(df_command_status* st);

/* st's sink with st as its hold, for a batch that keeps st alive while it runs. Null gives a zeroed df_results. */
df_results df_command_status_results(df_command_status* st);

/* Updates total item count. Any thread. */
void df_command_status_set_total(df_command_status* st, size_t total);

/* Shows a modal message over the status dialog. UI thread. */
void df_command_status_show_message(df_command_status* st, dd_string message);

/* Direct progress/completion helpers (also called through df_status_sink). Any thread. */
void df_command_status_message(df_command_status* st, dd_string message, int64_t pos, int64_t total);
bool df_command_status_is_canceled(df_command_status* st);
bool df_command_status_has_failures(df_command_status* st);
void df_command_status_start_item(df_command_status* st, dd_string name);
void df_command_status_end_item(df_command_status* st, dd_string name, df_item_status status);
void df_command_status_show_errors(df_command_status* st);
void df_command_status_abort(df_command_status* st, dd_string error_message);
void df_command_status_complete(df_command_status* st, dd_string message);

/* Maps a file operation result code to df_item_status. */
df_item_status df_to_item_status(df_file_op_status code);

#ifdef __cplusplus
}
#endif

#endif
