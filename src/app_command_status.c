// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Progress dialog and status tracking for long-running operations.

#include "app_command_status.h"

#include "app.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "df_async.h"
#include "ui_dialog.h"

#include <stdio.h>
#include <string.h>

/* Producers enqueue one retained entry per pending status; the UI takes the list for delivery or shutdown. */
static struct
{
	sys_mutex lock;
	df_command_status* first;
	df_command_status* last;
} pending_drains;

static void status_release_fn(df_shared* s)
{
	(void)s;
}

static void on_status_cancel(void* ctx, uint32_t button)
{
	(void)button;
	df_command_status* st = (df_command_status*)ctx;
	if (st == NULL)
	{
		return;
	}
	df_cancel_begin(&st->cancel);
	sys_mutex_lock_exclusive(&st->lock);
	st->dialog_cancelled = true;
	const bool held = st->status_dialog_held;
	st->status_dialog_held = false;
	sys_mutex_unlock_exclusive(&st->lock);
	if (held)
	{
		df_command_status_release(st);
	}
}

static void on_result_dialog_close(void* ctx, uint32_t button)
{
	(void)button;
	df_command_status* st = (df_command_status*)ctx;
	if (st == NULL)
	{
		return;
	}
	st->closed = true;
	if (st->on_done != NULL)
	{
		st->on_done(st->on_done_ctx);
	}
	df_command_status_release(st);
}

static void append_text_buf(char* buf, size_t cap, dd_string s)
{
	if (s.len == 0)
	{
		return;
	}
	const size_t cur = strlen(buf);
	if (cur + 1 >= cap)
	{
		return;
	}
	df_text_copy(dd_slice_of((uint8_t*)buf + cur, cap - cur), s);
}

static dd_string format_processed_message(df_command_status* st, dd_slice_u8 out)
{
	int64_t total = 0;
	int64_t processed_count = 0;
	int64_t failed_count = 0;
	int64_t ignore_count = 0;
	int64_t canceled_count = 0;
	bool cancelled = false;
	char processed_first[DF_NAME_CAP];
	char failed_first[DF_NAME_CAP];
	char ignore_first[DF_NAME_CAP];
	char canceled_first[DF_NAME_CAP];

	sys_mutex_lock_exclusive(&st->lock);
	total = st->total;
	processed_count = st->processed_count;
	failed_count = st->failed_count;
	ignore_count = st->ignore_count;
	canceled_count = st->canceled_count;
	cancelled = st->dialog_cancelled;
	df_text_copy(dd_slice_of((uint8_t*)processed_first, sizeof processed_first),
	             df_text_of(dd_view_of((const uint8_t*)st->processed_first_name, sizeof st->processed_first_name)));
	df_text_copy(dd_slice_of((uint8_t*)failed_first, sizeof failed_first),
	             df_text_of(dd_view_of((const uint8_t*)st->failed_first_name, sizeof st->failed_first_name)));
	df_text_copy(dd_slice_of((uint8_t*)ignore_first, sizeof ignore_first),
	             df_text_of(dd_view_of((const uint8_t*)st->ignore_first_name, sizeof st->ignore_first_name)));
	df_text_copy(dd_slice_of((uint8_t*)canceled_first, sizeof canceled_first),
	             df_text_of(dd_view_of((const uint8_t*)st->canceled_first_name, sizeof st->canceled_first_name)));
	sys_mutex_unlock_exclusive(&st->lock);

	char processed_buf[DF_LINE_CAP];
	const dd_string p_first = dd_string_cstr(processed_first);
	const dd_string processed_status = total != 0 ? df_format_plural_named(DF_P_PROCESSED_X_OF_X_FMT, p_first,
	                                                                       processed_count, 0, total,
	                                                                       dd_slice_of((uint8_t*)processed_buf,
	                                                                                   sizeof processed_buf))
	                                              : df_format_plural_named(DF_P_PROCESSED_FMT, p_first, processed_count,
	                                                                       0, total,
	                                                                       dd_slice_of((uint8_t*)processed_buf,
	                                                                                   sizeof processed_buf));

	/* The text is built in out itself, so no second message-sized buffer is held in the frame. */
	if (out.len == 0)
	{
		return df_string_empty();
	}
	char* result_buf = (char*)out.p;
	const size_t result_cap = out.len;
	result_buf[0] = '\0';

	if (cancelled)
	{
		(void)df_format1(df_tt(DF_T_CANCEL_WAS_PRESSED_AFTER), processed_status,
		                 dd_slice_of((uint8_t*)result_buf, result_cap));
	}
	else
	{
		df_text_copy(dd_slice_of((uint8_t*)result_buf, result_cap), processed_status);
	}

	if (failed_count > 0)
	{
		char tmp[DF_LINE_CAP];
		const dd_string s = df_format_plural_named(DF_P_FAILED_ITEMS_FMT, dd_string_cstr(failed_first), failed_count, 0,
		                                           total, dd_slice_of((uint8_t*)tmp, sizeof tmp));
		append_text_buf(result_buf, result_cap, df_cs(" "));
		append_text_buf(result_buf, result_cap, s);
	}

	if (ignore_count > 0)
	{
		char tmp[DF_LINE_CAP];
		const dd_string s = df_format_plural_named(DF_P_IGNORED_FMT, dd_string_cstr(ignore_first), ignore_count, 0,
		                                           total, dd_slice_of((uint8_t*)tmp, sizeof tmp));
		append_text_buf(result_buf, result_cap, df_cs(" "));
		append_text_buf(result_buf, result_cap, s);
	}

	if (canceled_count > 0)
	{
		char tmp[DF_LINE_CAP];
		const dd_string s = df_format_plural_named(DF_P_CANCELED_ITEMS_FMT, dd_string_cstr(canceled_first),
		                                           canceled_count, 0, total, dd_slice_of((uint8_t*)tmp, sizeof tmp));
		append_text_buf(result_buf, result_cap, df_cs(" "));
		append_text_buf(result_buf, result_cap, s);
	}

	return dd_string_cstr(result_buf);
}

static void show_results_or_close(df_command_status* st)
{
	bool has_item_failures = false;
	bool cancelled = false;

	sys_mutex_lock_exclusive(&st->lock);
	has_item_failures = st->failed_count > 0 || st->canceled_count > 0;
	cancelled = st->dialog_cancelled;
	sys_mutex_unlock_exclusive(&st->lock);

	df_dialog_status_close();
	sys_mutex_lock_exclusive(&st->lock);
	const bool held = st->status_dialog_held;
	st->status_dialog_held = false;
	sys_mutex_unlock_exclusive(&st->lock);
	if (held)
	{
		df_command_status_release(st);
	}

	if (st->closed)
	{
		return;
	}

	const dd_string title = dd_string_cstr(st->title);
	const dd_string msg = dd_string_cstr(st->message);
	const dd_string err = dd_string_cstr(st->error_message);

	if (cancelled || has_item_failures || err.len > 0)
	{
		/* On the heap, not in the frame. Refused, the result cannot be shown, so the run closes as one whose dialog
		   did not open. */
		char* body = (char*)dd_alloc(df_alloc(), DF_MESSAGE_CAP);
		if (body == NULL)
		{
			st->closed = true;
			if (st->on_done != NULL)
			{
				st->on_done(st->on_done_ctx);
			}
			return;
		}
		(void)format_processed_message(st, dd_slice_of((uint8_t*)body, DF_MESSAGE_CAP));
		if (msg.len > 0)
		{
			append_text_buf(body, DF_MESSAGE_CAP, df_cs("\n\n"));
			append_text_buf(body, DF_MESSAGE_CAP, msg);
		}
		if (err.len > 0)
		{
			append_text_buf(body, DF_MESSAGE_CAP, df_cs("\n\n"));
			append_text_buf(body, DF_MESSAGE_CAP, err);
		}
		df_command_status_retain(st);
		const dd_status shown = df_dialog_message((uint32_t)st->icon, title, dd_string_cstr(body),
		                                          on_result_dialog_close, st);
		dd_free(df_alloc(), body, DF_MESSAGE_CAP);
		if (shown != DD_OK)
		{
			st->closed = true;
			if (st->on_done != NULL)
			{
				st->on_done(st->on_done_ctx);
			}
			df_command_status_release(st);
		}
	}
	else if (msg.len > 0)
	{
		df_command_status_retain(st);
		if (df_dialog_message((uint32_t)st->icon, title, msg, on_result_dialog_close, st) != DD_OK)
		{
			st->closed = true;
			if (st->on_done != NULL)
			{
				st->on_done(st->on_done_ctx);
			}
			df_command_status_release(st);
		}
	}
	else
	{
		st->closed = true;
		if (st->on_done != NULL)
		{
			st->on_done(st->on_done_ctx);
		}
	}
}

static void drain_publication_ui(df_command_status* st)
{
	bool has_progress = false;
	char progress_msg[DF_LINE_CAP];
	int64_t progress_pos = 0;
	int64_t progress_total = 0;
	df_completion_type completion = DF_COMPLETION_NONE;

	sys_mutex_lock_exclusive(&st->lock);
	has_progress = st->has_progress;
	df_text_copy(dd_slice_of((uint8_t*)progress_msg, sizeof progress_msg), dd_string_cstr(st->progress_message));
	progress_pos = st->progress_pos;
	progress_total = st->progress_total;
	completion = st->completion;
	/* The result text is taken under the lock into the field the UI reads it from, so no message-sized copy is held. */
	if (completion == DF_COMPLETION_ABORT)
	{
		df_text_copy(dd_slice_of((uint8_t*)st->error_message, sizeof st->error_message),
		             dd_string_cstr(st->completion_message));
	}
	else if (completion == DF_COMPLETION_COMPLETE)
	{
		df_text_copy(dd_slice_of((uint8_t*)st->message, sizeof st->message), dd_string_cstr(st->completion_message));
	}
	st->has_progress = false;
	st->completion = DF_COMPLETION_NONE;
	st->ui_callback_pending = false;
	sys_mutex_unlock_exclusive(&st->lock);

	if (!st->closed && has_progress)
	{
		df_dialog_status_update(dd_string_cstr(progress_msg), progress_pos, progress_total);
		df_frame_work_progress(st, progress_pos, progress_total);
	}

	if (completion != DF_COMPLETION_NONE)
	{
		sys_mutex_lock_exclusive(&st->lock);
		st->completed = true;
		sys_mutex_unlock_exclusive(&st->lock);
		df_frame_work_finished(st);
		show_results_or_close(st);
	}

	df_command_status_release(st);
}

static df_command_status* take_pending_drains(void)
{
	sys_mutex_lock_exclusive(&pending_drains.lock);
	df_command_status* first = pending_drains.first;
	pending_drains.first = NULL;
	pending_drains.last = NULL;
	sys_mutex_unlock_exclusive(&pending_drains.lock);
	return first;
}

size_t df_command_status_drain_pending(void)
{
	LD_CHECK(df_is_ui_thread());
	if (df_app_is_closing())
	{
		return 0;
	}
	size_t count = 0;
	for (df_command_status* st = take_pending_drains(); st != NULL;)
	{
		df_command_status* next = st->drain_next;
		st->drain_next = NULL;
		drain_publication_ui(st);
		st = next;
		++count;
	}
	return count;
}

void df_command_status_discard_at_shutdown(void)
{
	LD_CHECK(df_is_ui_thread());
	for (df_command_status* st = take_pending_drains(); st != NULL;)
	{
		df_command_status* next = st->drain_next;
		st->drain_next = NULL;
		sys_mutex_lock_exclusive(&st->lock);
		st->ui_callback_pending = false;
		st->has_progress = false;
		st->completion = DF_COMPLETION_NONE;
		const bool held = st->status_dialog_held;
		st->status_dialog_held = false;
		sys_mutex_unlock_exclusive(&st->lock);
		st->closed = true;
		if (held)
		{
			df_dialog_status_forget_context(st);
			df_command_status_release(st);
		}
		df_command_status_release(st);
		st = next;
	}
}

static void wake_pending_drains(dd_view_u8 payload)
{
	(void)payload;
	(void)df_command_status_drain_pending();
}

/* A refused or undelivered wake owns nothing. The frame tick drains the list if the wake cannot reach it. */
static void schedule_drain(df_command_status* st)
{
	df_command_status_retain(st);
	sys_mutex_lock_exclusive(&pending_drains.lock);
	const bool wake = pending_drains.first == NULL;
	if (wake)
	{
		pending_drains.first = st;
	}
	else
	{
		pending_drains.last->drain_next = st;
	}
	pending_drains.last = st;
	sys_mutex_unlock_exclusive(&pending_drains.lock);
	if (wake)
	{
		(void)df_ui_post(wake_pending_drains, (dd_view_u8){0});
	}
}

df_command_status* df_command_status_create(df_icon icon, dd_string title, size_t total, dd_string preparing,
                                            df_command_status_done_fn* on_done, void* on_done_ctx)
{
	df_command_status* st = (df_command_status*)df_shared_alloc(sizeof(df_command_status), DF_SHARED_COMMAND_STATUS,
	                                                            status_release_fn);
	if (st == NULL)
	{
		return NULL;
	}
	st->icon = icon;
	df_text_copy(dd_slice_of((uint8_t*)st->title, sizeof st->title), title);
	st->total = (int64_t)total;
	st->cancel_gen = df_cancel_current(&st->cancel);
	st->on_done = on_done;
	st->on_done_ctx = on_done_ctx;

	const dd_string initial_text = preparing.len > 0 ? preparing : title;
	st->status_dialog_held = true;
	df_command_status_retain(st);
	const dd_status dlg_status = df_dialog_status_show((uint32_t)icon, initial_text, true, on_status_cancel, st);
	if (dlg_status != DD_OK)
	{
		st->status_dialog_held = false;
		df_command_status_release(st);
	}
	return st;
}

const df_command_status* df_command_status_retain(const df_command_status* st)
{
	if (st == NULL)
	{
		return NULL;
	}
	return (const df_command_status*)df_shared_retain(&st->shared);
}

void df_command_status_release(const df_command_status* st)
{
	if (st == NULL)
	{
		return;
	}
	df_shared_release(&st->shared);
}

void df_command_status_set_total(df_command_status* st, size_t total)
{
	if (st == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&st->lock);
	st->total = (int64_t)total;
	sys_mutex_unlock_exclusive(&st->lock);
}

void df_command_status_show_message(df_command_status* st, dd_string message)
{
	if (st == NULL || st->closed)
	{
		return;
	}
	(void)df_dialog_message((uint32_t)st->icon, dd_string_cstr(st->title), message, NULL, NULL);
}

void df_command_status_message(df_command_status* st, dd_string message, int64_t pos, int64_t total)
{
	if (st == NULL)
	{
		return;
	}
	bool queue = false;
	sys_mutex_lock_exclusive(&st->lock);
	st->has_progress = true;
	df_text_copy(dd_slice_of((uint8_t*)st->progress_message, sizeof st->progress_message), message);
	st->progress_pos = pos;
	st->progress_total = total;
	if (!st->ui_callback_pending)
	{
		st->ui_callback_pending = true;
		queue = true;
	}
	sys_mutex_unlock_exclusive(&st->lock);
	if (queue)
	{
		schedule_drain(st);
	}
}

bool df_command_status_is_canceled(df_command_status* st)
{
	if (st == NULL)
	{
		return true;
	}
	if (df_cancelled(&st->cancel, st->cancel_gen))
	{
		return true;
	}
	sys_mutex_lock_exclusive(&st->lock);
	const bool cancelled = st->dialog_cancelled;
	sys_mutex_unlock_exclusive(&st->lock);
	return cancelled;
}

bool df_command_status_has_failures(df_command_status* st)
{
	if (st == NULL)
	{
		return false;
	}
	sys_mutex_lock_exclusive(&st->lock);
	const bool failed = st->failed_count > 0;
	sys_mutex_unlock_exclusive(&st->lock);
	return failed;
}

void df_command_status_start_item(df_command_status* st, dd_string name)
{
	if (st == NULL)
	{
		return;
	}
	bool queue = false;
	sys_mutex_lock_exclusive(&st->lock);
	st->has_progress = true;
	df_text_copy(dd_slice_of((uint8_t*)st->progress_message, sizeof st->progress_message), name);
	st->pos += 1;
	st->progress_pos = st->pos;
	st->progress_total = st->total;
	if (!st->ui_callback_pending)
	{
		st->ui_callback_pending = true;
		queue = true;
	}
	sys_mutex_unlock_exclusive(&st->lock);
	if (queue)
	{
		schedule_drain(st);
	}
}

void df_command_status_end_item(df_command_status* st, dd_string name, df_item_status status)
{
	if (st == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&st->lock);
	switch (status)
	{
	case DF_ITEM_SUCCESS:
		if (st->processed_first_name[0] == '\0')
		{
			df_text_copy(dd_slice_of((uint8_t*)st->processed_first_name, sizeof st->processed_first_name), name);
		}
		st->processed_count += 1;
		break;
	case DF_ITEM_FAIL:
		if (st->failed_first_name[0] == '\0')
		{
			df_text_copy(dd_slice_of((uint8_t*)st->failed_first_name, sizeof st->failed_first_name), name);
		}
		st->failed_count += 1;
		break;
	case DF_ITEM_IGNORE:
		if (st->ignore_first_name[0] == '\0')
		{
			df_text_copy(dd_slice_of((uint8_t*)st->ignore_first_name, sizeof st->ignore_first_name), name);
		}
		st->ignore_count += 1;
		break;
	case DF_ITEM_CANCEL:
		if (st->canceled_first_name[0] == '\0')
		{
			df_text_copy(dd_slice_of((uint8_t*)st->canceled_first_name, sizeof st->canceled_first_name), name);
		}
		st->canceled_count += 1;
		break;
	}
	sys_mutex_unlock_exclusive(&st->lock);
}

void df_command_status_show_errors(df_command_status* st)
{
	if (st == NULL)
	{
		return;
	}
	bool queue = false;
	sys_mutex_lock_exclusive(&st->lock);
	st->completion = DF_COMPLETION_SHOW_ERRORS;
	if (!st->ui_callback_pending)
	{
		st->ui_callback_pending = true;
		queue = true;
	}
	sys_mutex_unlock_exclusive(&st->lock);
	if (queue)
	{
		schedule_drain(st);
	}
}

void df_command_status_abort(df_command_status* st, dd_string error_message)
{
	if (st == NULL)
	{
		return;
	}
	bool queue = false;
	sys_mutex_lock_exclusive(&st->lock);
	st->completion = DF_COMPLETION_ABORT;
	df_text_copy(dd_slice_of((uint8_t*)st->completion_message, sizeof st->completion_message), error_message);
	if (!st->ui_callback_pending)
	{
		st->ui_callback_pending = true;
		queue = true;
	}
	sys_mutex_unlock_exclusive(&st->lock);
	if (queue)
	{
		schedule_drain(st);
	}
}

void df_command_status_complete(df_command_status* st, dd_string message)
{
	if (st == NULL)
	{
		return;
	}
	bool queue = false;
	sys_mutex_lock_exclusive(&st->lock);
	st->completion = DF_COMPLETION_COMPLETE;
	df_text_copy(dd_slice_of((uint8_t*)st->completion_message, sizeof st->completion_message), message);
	if (!st->ui_callback_pending)
	{
		st->ui_callback_pending = true;
		queue = true;
	}
	sys_mutex_unlock_exclusive(&st->lock);
	if (queue)
	{
		schedule_drain(st);
	}
}

static void sink_start_item(void* ctx, dd_string name)
{
	df_command_status_start_item((df_command_status*)ctx, name);
}

static void sink_end_item(void* ctx, dd_string name, df_item_status status)
{
	df_command_status_end_item((df_command_status*)ctx, name, status);
}

static bool sink_has_failures(void* ctx)
{
	return df_command_status_has_failures((df_command_status*)ctx);
}

static void sink_abort(void* ctx, dd_string error_message)
{
	df_command_status_abort((df_command_status*)ctx, error_message);
}

static void sink_complete(void* ctx, dd_string message)
{
	df_command_status_complete((df_command_status*)ctx, message);
}

static void sink_show_errors(void* ctx)
{
	df_command_status_show_errors((df_command_status*)ctx);
}

static void sink_message(void* ctx, dd_string message, int64_t pos, int64_t total)
{
	df_command_status_message((df_command_status*)ctx, message, pos, total);
}

static void sink_show_message(void* ctx, dd_string message)
{
	df_command_status_show_message((df_command_status*)ctx, message);
}

static bool sink_is_canceled(void* ctx)
{
	return df_command_status_is_canceled((df_command_status*)ctx);
}

static void sink_wait_for_complete(void* ctx)
{
	(void)ctx;
	/* Non-blocking in C: completion arrives via df_ui_post. */
}

df_status_sink df_command_status_sink(df_command_status* st)
{
	df_status_sink s;
	memset(&s, 0, sizeof s);
	s.ctx = st;
	s.start_item = sink_start_item;
	s.end_item = sink_end_item;
	s.has_failures = sink_has_failures;
	s.abort = sink_abort;
	s.complete = sink_complete;
	s.show_errors = sink_show_errors;
	s.message = sink_message;
	s.show_message = sink_show_message;
	s.is_canceled = sink_is_canceled;
	s.wait_for_complete = sink_wait_for_complete;
	return s;
}

df_results df_command_status_results(df_command_status* st)
{
	df_results r;
	memset(&r, 0, sizeof r);
	if (st != NULL)
	{
		r.sink = df_command_status_sink(st);
		r.hold = &st->shared;
	}
	return r;
}

df_item_status df_to_item_status(df_file_op_status code)
{
	switch (code)
	{
	case DF_FILE_OP_OK: return DF_ITEM_SUCCESS;
	case DF_FILE_OP_CANCELLED: return DF_ITEM_CANCEL;
	case DF_FILE_OP_FAILED: return DF_ITEM_FAIL;
	}
	return DF_ITEM_SUCCESS;
}
