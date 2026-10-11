// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent tools over the engine and the library (app_mcp.h): Movie projects checked and rendered, a folder
// imported as Import would import it, the developer's tools - the test suite, the translations, the documentation and
// the duplicate report - and the library's search, its items, and places for those taken without one from those taken
// nearest them in time. Long work runs as a job on worker threads, in a session and in -tool:, where the call waits for
// it; the test suite and the translations run in a copy of the program, whose output they report.

#include "app_mcp.h"

#include "app.h"
#include "app_dup_report.h"
#include "app_gen_docs.h"
#include "app_import_batch.h"
#include "app_movie_batch.h"
#include "app_settings.h"
#include "app_text.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/platform/agent.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/process.h"
#include "libdesktop/sys/program.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "model.h"
#include "model_db.h"
#include "model_index.h"
#include "model_index_summary.h"
#include "model_location.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_search.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Jobs: long work on the workers, answered on the UI thread ------------------------------------------------ */

/* A tool's long work runs as a job, in stages on the pool's strands, in a session and under -tool: alike. The job owns
   its context from df_mcp_start_job until the UI thread retires it. The worker side reports through messages the UI
   thread drains, and hands the context back with its RETIRE message - from the last stage, or from the release where a
   strand refuses a stage - after which it never touches the context. A strand that drops a stage at the close releases
   nothing, so df_mcp_end_jobs retires what is left once the workers are joined. Only the UI thread touches the agent,
   and the agent holds no pointer to a context it may outlive: the cancel hook is cleared at retire, and a -tool: call
   names its job by key. */

enum
{
	DF_MCP_RESULT_CAP = 256 * 1024,
	DF_MCP_TOOL_CAP = 64
};

typedef enum df_mcp_job_msg_kind
{
	DF_MCP_JOB_MSG_COMPLETE = 0,
	DF_MCP_JOB_MSG_PROGRESS,
	DF_MCP_JOB_MSG_OUTPUT,
	DF_MCP_JOB_MSG_RETIRE
} df_mcp_job_msg_kind;

/* One block from the job's allocator: the message, then its text and its JSON, each followed by a zero. RETIRE's is
   the context's own, never freed apart from it. */
typedef struct df_mcp_job_msg
{
	df_mcp_job_msg_kind kind;
	struct df_mcp_job_msg* next;
	df_mcp_job_ctx* ctx;
	size_t bytes;
	bool is_error;
	bool structured;
	double fraction;
	const char* text;
	size_t text_len;
	const char* json;
	size_t json_len;
} df_mcp_job_msg;

struct df_mcp_job_ctx
{
	const dd_allocator* alloc;
	ui_agent* agent;
	ui_agent_job_id job;
	uint32_t key;
	bool console;
	char tool[DF_MCP_TOOL_CAP];
	size_t tool_len;
	df_cancel cancel;
	uint32_t cancel_gen;
	df_mcp_job_free_fn* free_extra;
	void* extra;
	/* The worker side's: the stage to run next, and its strand. */
	df_mcp_job_stage_fn* stage;
	df_queue queue;
	/* Written by the worker side, and read by the UI thread once RETIRE's queue lock, or the pool's join, publishes
	   them. */
	bool ran;
	bool answer_lost;
	/* The UI thread's. */
	df_mcp_job_msg* answer; /* -tool:'s answer, kept for its call */
	const char* failure;    /* why -tool: has no answer */
	bool retired;
	bool answer_waits; /* -tool:'s call has yet to take its answer: the context outlives its retirement */
	df_mcp_job_ctx* live_prev;
	df_mcp_job_ctx* live_next;
	df_mcp_job_msg retire;
};

static sys_mutex mcp_job_msg_lock;
static df_mcp_job_msg* mcp_job_msg_head;
static df_mcp_job_msg* mcp_job_msg_tail;
/* A drain is posted to the UI thread and has yet to begin: one nudge waits at a time. */
static uint32_t mcp_job_nudged;
/* The UI thread's: every context not yet freed, and the last key given. */
static df_mcp_job_ctx* mcp_jobs_live;
static uint32_t mcp_job_last_key;

static dd_string job_msg_text(const df_mcp_job_msg* msg)
{
	return dd_string_make((const uint8_t*)msg->text, msg->text_len);
}

static dd_string job_msg_json(const df_mcp_job_msg* msg)
{
	return dd_string_make((const uint8_t*)msg->json, msg->json_len);
}

static void free_job_msg(df_mcp_job_msg* msg)
{
	if (msg->kind != DF_MCP_JOB_MSG_RETIRE)
	{
		dd_free(msg->ctx->alloc, msg, msg->bytes);
	}
}

static df_mcp_job_ctx* live_job(uint32_t key)
{
	df_mcp_job_ctx* ctx = mcp_jobs_live;
	while (ctx != NULL && ctx->key != key)
	{
		ctx = ctx->live_next;
	}
	return ctx;
}

static void free_job_extra(df_mcp_job_ctx* ctx)
{
	df_mcp_job_free_fn* free_extra = ctx->free_extra;
	void* extra = ctx->extra;
	ctx->free_extra = NULL;
	ctx->extra = NULL;
	if (free_extra != NULL)
	{
		free_extra(extra);
	}
}

static void free_job_ctx(df_mcp_job_ctx* ctx)
{
	if (ctx->live_prev != NULL)
	{
		ctx->live_prev->live_next = ctx->live_next;
	}
	else
	{
		mcp_jobs_live = ctx->live_next;
	}
	if (ctx->live_next != NULL)
	{
		ctx->live_next->live_prev = ctx->live_prev;
	}
	if (ctx->answer != NULL)
	{
		free_job_msg(ctx->answer);
		ctx->answer = NULL;
	}
	free_job_extra(ctx);
	dd_free(ctx->alloc, ctx, sizeof *ctx);
}

/* Completes the job with an error; nothing where it is done already. */
static void fail_job(df_mcp_job_ctx* ctx, const char* why)
{
	uint8_t text[256];
	uint8_t json[16];
	ui_agent_result result;
	ui_agent_result_init(&result, dd_slice_u8_make(text, sizeof text), dd_slice_u8_make(json, sizeof json));
	ui_agent_result_fail(&result, df_cs(why));
	ui_agent_job_complete(ctx->agent, ctx->job, &result);
}

static void complete_job(df_mcp_job_ctx* ctx, df_mcp_job_msg* msg)
{
	if (!ui_agent_job_is_done(ctx->agent, ctx->job))
	{
		/* The result's own buffers, the JSON's with room for the writer's framing. */
		const size_t text_cap = msg->text_len + 1;
		const size_t json_cap = msg->structured ? msg->json_len + 64 : 0;
		uint8_t* text = dd_alloc(ctx->alloc, text_cap);
		uint8_t* json = json_cap != 0 ? dd_alloc(ctx->alloc, json_cap) : NULL;
		if (text == NULL || (json_cap != 0 && json == NULL))
		{
			fail_job(ctx, "The job finished, but its answer did not fit in memory");
		}
		else
		{
			ui_agent_result result;
			ui_agent_result_init(&result, dd_slice_u8_make(text, text_cap), dd_slice_u8_make(json, json_cap));
			ui_agent_result_say(&result, job_msg_text(msg));
			if (msg->structured)
			{
				txt_json_writer_raw(ui_agent_result_json(&result), job_msg_json(msg));
			}
			result.is_error = msg->is_error;
			ui_agent_job_complete(ctx->agent, ctx->job, &result);
		}
		if (text != NULL)
		{
			dd_free(ctx->alloc, text, text_cap);
		}
		if (json != NULL)
		{
			dd_free(ctx->alloc, json, json_cap);
		}
	}
	if (ctx->console && ctx->answer == NULL)
	{
		ctx->answer = msg;
		return;
	}
	free_job_msg(msg);
}

/* The job is over: it fails where it has no answer, its extra is freed, and its context too unless -tool:'s call has
   yet to take its answer. */
static void retire_job(df_mcp_job_ctx* ctx)
{
	if (ctx->retired)
	{
		return;
	}
	ui_agent_job_on_cancel(ctx->agent, ctx->job, NULL, NULL);
	const char* why = !ctx->ran          ? "The job could not start: Diffractor is closing, or could not queue it"
	                  : ctx->answer_lost ? "The job finished, but its answer did not fit in memory"
	                                     : "The job stopped without an answer: Diffractor may be closing";
	if (!ui_agent_job_is_done(ctx->agent, ctx->job))
	{
		fail_job(ctx, why);
	}
	if (ctx->console && ctx->answer == NULL)
	{
		ctx->failure = why;
	}
	free_job_extra(ctx);
	ctx->retired = true;
	if (!ctx->answer_waits)
	{
		free_job_ctx(ctx);
	}
}

static void dispatch_job_msg(df_mcp_job_msg* msg)
{
	df_mcp_job_ctx* ctx = msg->ctx;
	switch (msg->kind)
	{
	case DF_MCP_JOB_MSG_RETIRE: retire_job(ctx); return;
	case DF_MCP_JOB_MSG_COMPLETE: complete_job(ctx, msg); return;
	case DF_MCP_JOB_MSG_PROGRESS: ui_agent_job_progress(ctx->agent, ctx->job, msg->fraction, job_msg_text(msg)); break;
	case DF_MCP_JOB_MSG_OUTPUT: ui_agent_job_output(ctx->agent, ctx->job, job_msg_text(msg)); break;
	}
	free_job_msg(msg);
}

void df_mcp_drain_jobs(void)
{
	for (;;)
	{
		/* Cleared first: a message queued from here on posts a nudge of its own. */
		sys_atomic_store_u32(&mcp_job_nudged, 0u);
		sys_mutex_lock_exclusive(&mcp_job_msg_lock);
		df_mcp_job_msg* head = mcp_job_msg_head;
		mcp_job_msg_head = NULL;
		mcp_job_msg_tail = NULL;
		sys_mutex_unlock_exclusive(&mcp_job_msg_lock);
		if (head == NULL)
		{
			return;
		}
		while (head != NULL)
		{
			df_mcp_job_msg* next = head->next;
			dispatch_job_msg(head);
			head = next;
		}
	}
}

static void ui_drain_jobs_cb(dd_view_u8 payload)
{
	(void)payload;
	df_mcp_drain_jobs();
}

/* Queues msg for the UI thread. Neither msg nor its context is touched once it is queued: a RETIRE may be dispatched,
   and its context freed, at once. */
static void enqueue_job_msg(df_mcp_job_msg* msg)
{
	msg->next = NULL;
	sys_mutex_lock_exclusive(&mcp_job_msg_lock);
	if (mcp_job_msg_tail != NULL)
	{
		mcp_job_msg_tail->next = msg;
	}
	else
	{
		mcp_job_msg_head = msg;
	}
	mcp_job_msg_tail = msg;
	sys_mutex_unlock_exclusive(&mcp_job_msg_lock);

	/* Refused, the message stays queued for the app step, or the close, to drain. */
	if (sys_atomic_exchange_u32(&mcp_job_nudged, 1u) == 0u &&
	    df_ui_post(ui_drain_jobs_cb, dd_view_u8_make(NULL, 0)) != DD_OK)
	{
		sys_atomic_store_u32(&mcp_job_nudged, 0u);
	}
}

/* A message of text and json, copied; null where memory runs out. */
static df_mcp_job_msg* new_job_msg(df_mcp_job_ctx* ctx, df_mcp_job_msg_kind kind, dd_string text, dd_string json)
{
	if (text.len > SIZE_MAX / 4 || json.len > SIZE_MAX / 4)
	{
		return NULL;
	}
	const size_t bytes = sizeof(df_mcp_job_msg) + text.len + 1 + (json.len != 0 ? json.len + 1 : 0);
	df_mcp_job_msg* msg = dd_alloc(ctx->alloc, bytes);
	if (msg == NULL)
	{
		return NULL;
	}
	memset(msg, 0, sizeof *msg);
	msg->kind = kind;
	msg->ctx = ctx;
	msg->bytes = bytes;
	char* p = (char*)(msg + 1);
	if (text.len != 0)
	{
		memcpy(p, text.p, text.len);
	}
	p[text.len] = '\0';
	msg->text = p;
	msg->text_len = text.len;
	if (json.len != 0)
	{
		p += text.len + 1;
		memcpy(p, json.p, json.len);
		p[json.len] = '\0';
		msg->json = p;
		msg->json_len = json.len;
		msg->structured = true;
	}
	return msg;
}

void* df_mcp_job_extra(const df_mcp_job_ctx* job)
{
	return job->extra;
}

bool df_mcp_job_console(const df_mcp_job_ctx* job)
{
	return job->console;
}

dd_string df_mcp_job_tool(const df_mcp_job_ctx* job)
{
	return dd_string_make((const uint8_t*)job->tool, job->tool_len);
}

bool df_mcp_job_cancelled(const df_mcp_job_ctx* job)
{
	return df_cancelled(&job->cancel, job->cancel_gen) || df_app_is_closing();
}

const df_cancel* df_mcp_job_cancel_token(const df_mcp_job_ctx* job)
{
	return &job->cancel;
}

uint32_t df_mcp_job_cancel_gen(const df_mcp_job_ctx* job)
{
	return job->cancel_gen;
}

void df_mcp_job_progress(df_mcp_job_ctx* job, double fraction, dd_string message)
{
	if (job->console)
	{
		return;
	}
	df_mcp_job_msg* msg = new_job_msg(job, DF_MCP_JOB_MSG_PROGRESS, message, df_string_empty());
	if (msg != NULL)
	{
		msg->fraction = fraction;
		enqueue_job_msg(msg);
	}
}

void df_mcp_job_output(df_mcp_job_ctx* job, dd_string line)
{
	if (job->console)
	{
		pf_agent_note(line);
		return;
	}
	df_mcp_job_msg* msg = new_job_msg(job, DF_MCP_JOB_MSG_OUTPUT, line, df_string_empty());
	if (msg != NULL)
	{
		enqueue_job_msg(msg);
	}
}

void df_mcp_job_complete(df_mcp_job_ctx* job, dd_string text, dd_string json, bool is_error)
{
	df_mcp_job_msg* msg = new_job_msg(job, DF_MCP_JOB_MSG_COMPLETE, text, json);
	if (msg == NULL)
	{
		job->answer_lost = true;
		return;
	}
	msg->is_error = is_error;
	enqueue_job_msg(msg);
}

void df_mcp_job_next(df_mcp_job_ctx* job, df_queue queue, df_mcp_job_stage_fn* stage)
{
	job->queue = queue;
	job->stage = stage;
}

/* The release of a stage's task, and the last stage's end: the worker side hands the context back. */
static void job_ctx_release(void* block)
{
	df_mcp_job_ctx* ctx = (df_mcp_job_ctx*)block;
	enqueue_job_msg(&ctx->retire);
}

static void job_stage_task(void* block)
{
	df_mcp_job_ctx* ctx = (df_mcp_job_ctx*)block;
	if (!ctx->ran)
	{
		ctx->ran = true;
		df_mcp_job_progress(ctx, -1.0, df_cs("running"));
	}
	df_mcp_job_stage_fn* stage = ctx->stage;
	ctx->stage = NULL;
	/* A job cancelled before its stage runs skips it, and every stage after. */
	if (stage != NULL && !df_mcp_job_cancelled(ctx))
	{
		stage(ctx);
	}
	if (ctx->stage != NULL)
	{
		/* Refused, the release retires the job; ctx is not touched after the post. */
		(void)df_async_post_owned(ctx->queue, job_stage_task, ctx, job_ctx_release);
		return;
	}
	job_ctx_release(ctx);
}

static void cancel_job_cb(void* ctx)
{
	df_mcp_job_ctx* job = (df_mcp_job_ctx*)ctx;
	(void)df_cancel_begin(&job->cancel);
}

/* -tool:'s call waits for its job by key: ready once the job is retired, or gone at the close. */
static bool console_job_ready(void* key)
{
	df_mcp_drain_jobs();
	const df_mcp_job_ctx* ctx = live_job((uint32_t)(uintptr_t)key);
	return ctx == NULL || ctx->retired;
}

static void console_job_answer(void* key, bool ready, ui_agent_result* result)
{
	(void)ready;
	df_mcp_job_ctx* ctx = live_job((uint32_t)(uintptr_t)key);
	if (ctx == NULL)
	{
		ui_agent_result_fail(result, df_cs("The job stopped without an answer: Diffractor is closing"));
		return;
	}
	ctx->answer_waits = false;
	if (!ctx->retired)
	{
		/* The wait ran out: the job frees its context when it retires. */
		ui_agent_result_fail(result, df_cs("The job did not finish"));
		return;
	}
	if (ctx->answer != NULL)
	{
		ui_agent_result_say(result, job_msg_text(ctx->answer));
		if (ctx->answer->structured)
		{
			txt_json_writer_raw(ui_agent_result_json(result), job_msg_json(ctx->answer));
		}
		result->is_error = ctx->answer->is_error;
	}
	else
	{
		ui_agent_result_fail(result, df_cs(ctx->failure != NULL ? ctx->failure : "The job stopped without an answer"));
	}
	free_job_ctx(ctx);
}

static void refuse_job(ui_agent_call* call, df_mcp_job_free_fn* free_extra, void* extra, const char* refusal)
{
	if (free_extra != NULL)
	{
		free_extra(extra);
	}
	ui_agent_result_fail(ui_agent_call_result(call), df_cs(refusal));
}

static void start_job(ui_agent_call* call, bool console, dd_string tool, df_queue queue, df_mcp_job_stage_fn* stage,
                      df_mcp_job_free_fn* free_extra, void* extra)
{
	ui_agent* agent = ui_agent_call_agent(call);
	const dd_allocator* alloc = df_alloc();
	if (df_app_is_closing())
	{
		refuse_job(call, free_extra, extra, "Diffractor is closing");
		return;
	}
	df_mcp_job_ctx* ctx = dd_alloc(alloc, sizeof *ctx);
	if (ctx == NULL)
	{
		refuse_job(call, free_extra, extra, "Out of memory");
		return;
	}
	const ui_agent_job_id job = ui_agent_job_start(agent, tool);
	if (job == 0)
	{
		dd_free(alloc, ctx, sizeof *ctx);
		refuse_job(call, free_extra, extra, "Too many jobs are running: wait for one to finish or job_cancel it");
		return;
	}

	memset(ctx, 0, sizeof *ctx);
	ctx->alloc = alloc;
	ctx->agent = agent;
	ctx->job = job;
	mcp_job_last_key = mcp_job_last_key + 1u != 0u ? mcp_job_last_key + 1u : 1u;
	ctx->key = mcp_job_last_key;
	ctx->console = console;
	ctx->tool_len = df_text_copy(dd_slice_u8_make((uint8_t*)ctx->tool, sizeof ctx->tool), tool).len;
	ctx->cancel_gen = df_cancel_current(&ctx->cancel);
	ctx->free_extra = free_extra;
	ctx->extra = extra;
	ctx->stage = stage;
	ctx->queue = queue;
	ctx->retire.kind = DF_MCP_JOB_MSG_RETIRE;
	ctx->retire.ctx = ctx;
	ctx->live_next = mcp_jobs_live;
	if (mcp_jobs_live != NULL)
	{
		mcp_jobs_live->live_prev = ctx;
	}
	mcp_jobs_live = ctx;

	ui_agent_job_on_cancel(agent, job, cancel_job_cb, ctx);
	if (console)
	{
		void* key = (void*)(uintptr_t)ctx->key;
		ctx->answer_waits = true;
		ui_agent_call_answer_when(call, console_job_ready, key, 0, UINT32_MAX, false, console_job_answer, key);
	}
	else
	{
		ui_agent_job_progress(agent, job, -1.0, df_cs("waiting to start"));
		ui_agent_call_wait(call, job, false);
	}
	/* The job owns ctx from here: refused, the release retires it. */
	(void)df_async_post_owned(queue, job_stage_task, ctx, job_ctx_release);
}

void df_mcp_start_job(ui_agent_call* call, dd_string tool, df_queue queue, df_mcp_job_stage_fn* stage,
                      df_mcp_job_free_fn* free_extra, void* extra)
{
	start_job(call, df_mcp_is_console(), tool, queue, stage, free_extra, extra);
}

void df_mcp_start_job_for_test(ui_agent_call* call, bool console, dd_string tool, df_queue queue,
                               df_mcp_job_stage_fn* stage, df_mcp_job_free_fn* free_extra, void* extra)
{
	start_job(call, console, tool, queue, stage, free_extra, extra);
}

void df_mcp_cancel_jobs(void)
{
	for (df_mcp_job_ctx* ctx = mcp_jobs_live; ctx != NULL; ctx = ctx->live_next)
	{
		if (!ctx->retired)
		{
			(void)df_cancel_begin(&ctx->cancel);
		}
	}
}

void df_mcp_end_jobs(void)
{
	df_mcp_drain_jobs();
	df_mcp_job_ctx* ctx = mcp_jobs_live;
	while (ctx != NULL)
	{
		df_mcp_job_ctx* next = ctx->live_next;
		retire_job(ctx);
		ctx = next;
	}
	while (mcp_jobs_live != NULL)
	{
		free_job_ctx(mcp_jobs_live);
	}
	sys_atomic_store_u32(&mcp_job_nudged, 0u);
}

/* ---- Movie tools --------------------------------------------------------------------------------------------- */

typedef struct df_mcp_movie_work
{
	char projects[DF_PATH_CAP];
	char output[DF_PATH_CAP];
	bool overwrite;
	bool skip_missing;
	df_movie_batch_mode mode;
	df_mcp_job_ctx* job; /* while its stage runs */
	ld_string_buf printed;
	char printed_buf[64 * 1024];
} df_mcp_movie_work;

static void movie_print_cb(void* ctx, dd_string line)
{
	df_mcp_movie_work* w = ctx;
	df_mcp_job_output(w->job, line);
	ld_string_buf_add(&w->printed, line);
	ld_string_buf_add(&w->printed, df_cs("\n"));
}

static void movie_progress_cb(void* ctx, double fraction)
{
	df_mcp_movie_work* w = ctx;
	df_mcp_job_progress(w->job, fraction, df_string_empty());
}

static void movie_stage(df_mcp_job_ctx* job)
{
	enum
	{
		TEXT_CAP = 80 * 1024
	};
	df_mcp_movie_work* w = df_mcp_job_extra(job);
	w->job = job;
	w->printed = ld_string_buf_make(dd_slice_of((uint8_t*)w->printed_buf, sizeof w->printed_buf));

	df_movie_batch_options options;
	memset(&options, 0, sizeof options);
	options.projects = df_cs(w->projects);
	options.output = df_cs(w->output);
	options.overwrite = w->overwrite;
	options.skip_missing = w->skip_missing;
	options.mode = w->mode;

	df_movie_batch_report report;
	df_movie_batch_report_init(&report);
	(void)df_run_movie_batch(&options, movie_print_cb, w, df_mcp_job_cancel_token(job), df_mcp_job_cancel_gen(job),
	                         movie_progress_cb, w, &report);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	uint8_t* text_buf = dd_arena_alloc_uninit(&scratch, TEXT_CAP, 1);
	if (text_buf == NULL)
	{
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
	}
	else
	{
		ld_string_buf text = ld_string_buf_make(dd_slice_of(text_buf, TEXT_CAP));
		ld_string_buf_add(&text, df_mcp_job_tool(job));
		ld_string_buf_add(&text, df_cs(": "));
		if (report.failure.len > 0)
		{
			ld_string_buf_add(&text, report.failure);
		}
		else
		{
			df_mcp_buf_add_u64(&text, (uint64_t)report.projects.count);
			ld_string_buf_add(&text, df_cs(report.projects.count == 1 ? " project" : " projects"));
		}
		ld_string_buf_add(&text, df_cs("\n\n"));
		ld_string_buf_add(&text, ld_string_buf_text(&w->printed));

		dd_string json_text = df_string_empty();
		(void)df_format_movie_batch_report(&report, &scratch, &json_text);
		df_mcp_job_complete(job, ld_string_buf_text(&text), json_text, !report.succeeded);
	}
	dd_arena_free(&scratch);
	df_movie_batch_report_free(&report);
	w->job = NULL;
}

static void movie_work_free(void* extra)
{
	dd_free(df_alloc(), extra, sizeof(df_mcp_movie_work));
}

static void start_movie_job(ui_agent_call* call, dd_string tool, df_movie_batch_mode mode)
{
	df_mcp_movie_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	df_text_copy(dd_slice_of((uint8_t*)w->projects, sizeof w->projects),
	             ui_agent_arg_text(call, df_cs("projects"), df_string_empty()));
	if (mode == DF_MOVIE_BATCH_RENDER)
	{
		df_text_copy(dd_slice_of((uint8_t*)w->output, sizeof w->output),
		             ui_agent_arg_text(call, df_cs("output"), df_string_empty()));
		w->overwrite = ui_agent_arg_flag(call, df_cs("overwrite"), false);
	}
	w->skip_missing = ui_agent_arg_flag(call, df_cs("skip_missing"), false);
	w->mode = mode;
	df_mcp_start_job(call, tool, DF_QUEUE_AGENT, movie_stage, movie_work_free, w);
}

static void tool_movie_check(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	start_movie_job(call, df_cs("movie_check"), DF_MOVIE_BATCH_CHECK);
}

static void tool_movie_render(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	start_movie_job(call, df_cs("movie_render"), DF_MOVIE_BATCH_RENDER);
}

/* ---- Import tool --------------------------------------------------------------------------------------------- */

typedef struct df_mcp_import_work
{
	df_import_options import_opts;
	char source[DF_PATH_CAP];
	char destination[DF_PATH_CAP];
	char structure[DF_LINE_CAP];
	char dest_structure_buf[DF_LINE_CAP];
	char history[DF_PATH_CAP];
	bool has_move;
	bool move;
	bool has_collision;
	df_collision_policy collision;
	df_mcp_job_ctx* job; /* while its stage runs */
} df_mcp_import_work;

typedef struct df_mcp_import_ui_msg
{
	df_array created; /* dd_string interned */
	df_array moved;   /* df_import_path_move */
} df_mcp_import_ui_msg;

static void import_msg_release(void* block)
{
	df_mcp_import_ui_msg* msg = (df_mcp_import_ui_msg*)block;
	df_array_free(&msg->created);
	df_array_free(&msg->moved);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void ui_import_record_changes(void* block)
{
	df_mcp_import_ui_msg* msg = (df_mcp_import_ui_msg*)block;
	df_view_state* vs = df_view_state_instance();
	if (msg->moved.count > 0)
	{
		const dd_allocator* alloc = df_alloc();
		dd_string* from = dd_alloc(alloc, msg->moved.count * sizeof(dd_string));
		dd_string* to = dd_alloc(alloc, msg->moved.count * sizeof(dd_string));
		if (from != NULL && to != NULL)
		{
			for (size_t i = 0; i < msg->moved.count; ++i)
			{
				const df_import_path_move* m = (const df_import_path_move*)df_array_at(&msg->moved, i);
				from[i] = m->from;
				to[i] = m->to;
			}
			df_view_state_move_changed_files(vs, (dd_view_string){from, msg->moved.count},
			                                 (dd_view_string){to, msg->moved.count});
		}
		if (from != NULL)
		{
			dd_free(alloc, from, msg->moved.count * sizeof(dd_string));
		}
		if (to != NULL)
		{
			dd_free(alloc, to, msg->moved.count * sizeof(dd_string));
		}
	}
	df_view_state_record_change(vs, DF_ICON_IMPORT, df_tt(DF_T_COMMAND_IMPORT),
	                            (dd_view_string){(const dd_string*)msg->created.p, msg->created.count});
	import_msg_release(msg);
}

/* Hands the window what the import made and moved, for it to record as its own Import does. */
static void post_import_changes(const df_import_batch_report* report)
{
	df_mcp_import_ui_msg* msg = dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	df_array_init(&msg->created, sizeof(dd_string));
	df_array_init(&msg->moved, sizeof(df_import_path_move));
	if (df_array_copy(&msg->created, &report->created) != DD_OK || df_array_copy(&msg->moved, &report->moved) != DD_OK)
	{
		import_msg_release(msg);
		return;
	}
	/* Refused, the changes are released: no window is open to record them. */
	(void)df_ui_post_owned(ui_import_record_changes, msg, import_msg_release);
}

static void import_print_cb(void* ctx, dd_string line)
{
	df_mcp_import_work* w = ctx;
	df_mcp_job_output(w->job, line);
}

static void import_progress_cb(void* ctx, double fraction)
{
	df_mcp_import_work* w = ctx;
	df_mcp_job_progress(w->job, fraction, df_string_empty());
}

static void import_stage(df_mcp_job_ctx* job)
{
	enum
	{
		TEXT_CAP = 64 * 1024,
		JSON_CAP = 128 * 1024
	};
	df_mcp_import_work* w = df_mcp_job_extra(job);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	df_import_batch_report* report = dd_arena_alloc_uninit(&scratch, sizeof *report, _Alignof(df_import_batch_report));
	if (report == NULL)
	{
		dd_arena_free(&scratch);
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
		return;
	}

	w->job = job;

	df_import_batch_options opts;
	memset(&opts, 0, sizeof opts);
	opts.import = w->import_opts;
	opts.source = df_cs(w->source);
	opts.destination = df_cs(w->destination);
	opts.structure = df_cs(w->structure);
	opts.has_move = w->has_move;
	opts.move = w->move;
	opts.has_collision = w->has_collision;
	opts.collision = w->collision;
	opts.history = df_cs(w->history);

	df_import_batch_report_init(report);
	(void)df_run_import_batch(df_app_index(), &opts, import_print_cb, w, df_mcp_job_cancel_token(job),
	                          df_mcp_job_cancel_gen(job), import_progress_cb, w, report);

	if (!df_mcp_job_console(job) && report->created.count != 0)
	{
		post_import_changes(report);
	}

	uint8_t* text_buf = dd_arena_alloc_uninit(&scratch, TEXT_CAP, 1);
	uint8_t* json_buf = dd_arena_alloc_uninit(&scratch, JSON_CAP, 1);
	if (text_buf == NULL || json_buf == NULL)
	{
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
	}
	else
	{
		const dd_string text = df_describe_import_batch(report, dd_slice_of(text_buf, TEXT_CAP));
		dd_string json_text = df_string_empty();
		(void)df_format_import_batch_report(report, dd_slice_of(json_buf, JSON_CAP), &json_text);
		df_mcp_job_complete(job, text, json_text, !report->succeeded);
	}
	df_import_batch_report_free(report);
	dd_arena_free(&scratch);
	w->job = NULL;
}

static void import_work_free(void* extra)
{
	dd_free(df_alloc(), extra, sizeof(df_mcp_import_work));
}

static void tool_import_files(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (df_mcp_is_console())
	{
		df_load_file_types();
		df_settings_read();
		df_load_setting_language();
	}

	df_mcp_import_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	w->import_opts = df_make_import_options(dd_slice_of((uint8_t*)w->dest_structure_buf, sizeof w->dest_structure_buf));
	df_text_copy(dd_slice_of((uint8_t*)w->source, sizeof w->source),
	             ui_agent_arg_text(call, df_cs("source"), df_string_empty()));
	df_path_copy(dd_slice_of((uint8_t*)w->destination, sizeof w->destination),
	             ui_agent_arg_text(call, df_cs("destination"), df_string_empty()));
	df_text_copy(dd_slice_of((uint8_t*)w->structure, sizeof w->structure),
	             ui_agent_arg_text(call, df_cs("structure"), df_string_empty()));
	if (ui_agent_arg_has(call, df_cs("move")))
	{
		w->has_move = true;
		w->move = ui_agent_arg_flag(call, df_cs("move"), false);
	}
	if (ui_agent_arg_has(call, df_cs("collision")))
	{
		w->has_collision = true;
		(void)df_collision_policy_named(ui_agent_arg_text(call, df_cs("collision"), df_string_empty()), &w->collision);
	}

	uint8_t cache_buf[DF_PATH_CAP];
	dd_string cache_folder = df_string_empty();
	if (df_app_cache_folder(dd_slice_of(cache_buf, sizeof cache_buf), &cache_folder) == DD_OK)
	{
		snprintf(w->history, sizeof w->history, "%.*s%c%.*s.db", (int)cache_folder.len, (const char*)cache_folder.p,
		         (char)df_path_separator(), (int)DF_INDEX_DATABASE_NAME.len, (const char*)DF_INDEX_DATABASE_NAME.p);
	}
	df_mcp_start_job(call, df_cs("import_files"), DF_QUEUE_AGENT, import_stage, import_work_free, w);
}

/* ---- Child process runner (run_tests, validate_translations) ------------------------------------------------- */

enum
{
	DF_MCP_CHILD_FAILURES = 64,
	DF_MCP_CHILD_LINE = 8 * 1024,     /* the longest line read; a longer one is skipped */
	DF_MCP_CHILD_KEEP = 96 * 1024,    /* the translations' output kept for their answer */
	DF_MCP_CHILD_TAIL = 4000,         /* the end of the tests' output, shown when a run stops before its results */
	DF_MCP_CHILD_AFTER_EXIT = 1 << 20 /* what is read once the program has ended */
};

typedef struct df_test_failure
{
	char test[256];
	char message[1024];
} df_test_failure;

/* A child's run. Its lines are taken as they arrive: the tests' tallied and their failures kept, the translations'
   kept whole up to DF_MCP_CHILD_KEEP. */
typedef struct df_mcp_child_work
{
	char arg[512];
	bool is_tests;
	df_mcp_job_ctx* job; /* while its stage runs */
	int64_t test_total;  /* the count "Running N tests..." gives */
	int64_t test_done;
	int64_t passed;
	int64_t failed;
	int64_t total;
	bool results_seen;
	size_t failure_count;
	df_test_failure failures[DF_MCP_CHILD_FAILURES];
	size_t kept_len;
	uint8_t kept[DF_MCP_CHILD_KEEP];
	sys_line_splitter splitter;
	uint8_t line[DF_MCP_CHILD_LINE];
	uint8_t read[4096];
} df_mcp_child_work;

/* Keeps a line of the output: the translations' first DF_MCP_CHILD_KEEP bytes, the tests' last DF_MCP_CHILD_TAIL. */
static void child_keep_line(df_mcp_child_work* w, dd_string line)
{
	if (!w->is_tests)
	{
		if (w->kept_len + line.len + 1 <= sizeof w->kept)
		{
			memcpy(w->kept + w->kept_len, line.p, line.len);
			w->kept[w->kept_len + line.len] = '\n';
			w->kept_len += line.len + 1;
		}
		return;
	}
	if (line.len >= DF_MCP_CHILD_TAIL)
	{
		line = dd_string_make(line.p + line.len - (DF_MCP_CHILD_TAIL - 1), DF_MCP_CHILD_TAIL - 1);
	}
	const size_t need = line.len + 1;
	if (w->kept_len + need > DF_MCP_CHILD_TAIL)
	{
		const size_t drop = w->kept_len + need - DF_MCP_CHILD_TAIL;
		memmove(w->kept, w->kept + drop, w->kept_len - drop);
		w->kept_len -= drop;
	}
	memcpy(w->kept + w->kept_len, line.p, line.len);
	w->kept[w->kept_len + line.len] = '\n';
	w->kept_len += need;
}

static void test_counted(df_mcp_child_work* w)
{
	++w->test_done;
	if (w->test_total > 0)
	{
		char pmsg[64];
		const int pn = snprintf(pmsg, sizeof pmsg, "%" PRId64 " of %" PRId64 " tests", w->test_done, w->test_total);
		df_mcp_job_progress(w->job, (double)w->test_done / (double)w->test_total,
		                    pn > 0 ? dd_string_make((const uint8_t*)pmsg, (size_t)pn) : df_string_empty());
	}
}

/* Tallies a line of the test program's report: its count, each PASS and FAIL with the indented message after a FAIL,
   and the closing "Results: passed, failed, total". */
static void test_take_line(df_mcp_child_work* w, dd_string line)
{
	const dd_string trimmed = txt_str_trim(line);
	if (txt_str_starts(line, df_cs("Running ")) && txt_str_ends(line, df_cs(" tests...")))
	{
		w->test_total = txt_to_int64(dd_string_make(line.p + 8, line.len - 8));
	}
	else if (txt_str_starts(line, df_cs("  PASS")))
	{
		++w->passed;
		test_counted(w);
	}
	else if (txt_str_starts(line, df_cs("  FAIL")))
	{
		++w->failed;
		dd_string name = txt_str_trim(dd_string_make(trimmed.p + 4, trimmed.len >= 4 ? trimmed.len - 4 : 0));
		for (size_t k = name.len; k >= 2; --k)
		{
			if (name.p[k - 2] == ' ' && name.p[k - 1] == '(')
			{
				name.len = k - 2;
				break;
			}
		}
		if (w->failure_count < DF_MCP_CHILD_FAILURES)
		{
			df_test_failure* f = &w->failures[w->failure_count++];
			memset(f, 0, sizeof *f);
			df_text_copy(dd_slice_of((uint8_t*)f->test, sizeof f->test), name);
		}
		test_counted(w);
	}
	else if (txt_str_starts(line, df_cs("        ")) && w->failure_count > 0 && trimmed.len > 0)
	{
		df_test_failure* f = &w->failures[w->failure_count - 1];
		if (f->message[0] != '\0')
		{
			df_text_append(dd_slice_of((uint8_t*)f->message, sizeof f->message), df_cs("\n"));
		}
		df_text_append(dd_slice_of((uint8_t*)f->message, sizeof f->message), trimmed);
	}
	else if (txt_str_starts(trimmed, df_cs("Results: ")))
	{
		w->results_seen = true;
		dd_string parts[4];
		size_t pcount = 0;
		const dd_string rest = dd_string_make(trimmed.p + 9, trimmed.len - 9);
		size_t start = 0;
		for (size_t i = 0; i <= rest.len && pcount < 4; ++i)
		{
			if (i == rest.len || rest.p[i] == ',')
			{
				parts[pcount++] = txt_str_trim(dd_string_make(rest.p + start, i - start));
				start = i + 1;
			}
		}
		if (pcount >= 3)
		{
			w->passed = txt_to_int64(parts[0]);
			w->failed = txt_to_int64(parts[1]);
			w->total = txt_to_int64(parts[2]);
		}
	}
}

static void child_line_cb(void* ctx, dd_view_u8 bytes)
{
	df_mcp_child_work* w = ctx;
	const dd_string line = dd_string_make(bytes.p, bytes.len);
	df_mcp_job_output(w->job, line);
	child_keep_line(w, line);
	if (w->is_tests)
	{
		test_take_line(w, line);
	}
}

static void format_test_report(const df_mcp_child_work* w, uint32_t exit_code, double seconds, ld_string_buf* text_out,
                               txt_json_writer* json, bool* is_error)
{
	if (!w->results_seen)
	{
		*is_error = true;
		ld_string_buf_add(text_out, df_cs("The test run ended with code "));
		df_mcp_buf_add_i64(text_out, (int64_t)exit_code);
		ld_string_buf_add(text_out, df_cs(" before it reported its results:\n"));
		ld_string_buf_add(text_out, dd_string_make(w->kept, w->kept_len));
		return;
	}

	*is_error = w->failed > 0 || exit_code != 0;
	txt_json_writer_object(json);
	txt_json_writer_member_integer(json, df_cs("passed"), w->passed);
	txt_json_writer_member_integer(json, df_cs("failed"), w->failed);
	txt_json_writer_member_integer(json, df_cs("total"), w->total);
	txt_json_writer_member_integer(json, df_cs("exit_code"), (int64_t)exit_code);
	txt_json_writer_member_number(json, df_cs("seconds"), seconds);
	txt_json_writer_key(json, df_cs("failures"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < w->failure_count; ++i)
	{
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, df_cs("test"), df_cs(w->failures[i].test));
		txt_json_writer_member_text(json, df_cs("message"), df_cs(w->failures[i].message));
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);

	char summary[256];
	const int sn = snprintf(summary, sizeof summary,
	                        "%" PRId64 " passed, %" PRId64 " failed, %" PRId64 " total, in %.0f s", w->passed,
	                        w->failed, w->total, seconds);
	if (sn > 0)
	{
		ld_string_buf_add(text_out, dd_string_make((const uint8_t*)summary, (size_t)sn));
	}
	for (size_t i = 0; i < w->failure_count; ++i)
	{
		ld_string_buf_add(text_out, df_cs("\n\nFAIL "));
		ld_string_buf_add(text_out, df_cs(w->failures[i].test));
		ld_string_buf_add(text_out, df_cs("\n"));
		ld_string_buf_add(text_out, df_cs(w->failures[i].message));
	}
}

/* The test program beside the running one: its name with -tests after the stem, before a build's -d or -asan-d and
   the extension (diffractor64-d.exe, diffractor64-tests-d.exe). Only a development tree has it: it is never
   packaged. */
static dd_string test_program_path(dd_string exe_path, dd_slice_u8 out)
{
	const dd_string name = sys_path_file_name(exe_path);
	const dd_string folder = sys_path_folder(exe_path);
	dd_string stem = name;
	dd_string ext = df_string_empty();
	if (txt_str_ends(stem, df_cs(".exe")))
	{
		ext = dd_string_make(stem.p + stem.len - 4, 4);
		stem.len -= 4;
	}
	dd_string suffix = df_string_empty();
	if (txt_str_ends(stem, df_cs("-asan-d")))
	{
		suffix = dd_string_make(stem.p + stem.len - 7, 7);
		stem.len -= 7;
	}
	else if (txt_str_ends(stem, df_cs("-d")))
	{
		suffix = dd_string_make(stem.p + stem.len - 2, 2);
		stem.len -= 2;
	}
	char test_name[256];
	const int n = snprintf(test_name, sizeof test_name, "%.*s-tests%.*s%.*s", (int)stem.len, (const char*)stem.p,
	                       (int)suffix.len, (const char*)suffix.p, (int)ext.len, (const char*)ext.p);
	if (n <= 0 || (size_t)n >= sizeof test_name)
	{
		return df_string_empty();
	}
	return df_path_combine(folder, dd_string_make((const uint8_t*)test_name, (size_t)n), out);
}

/* Takes a finished read: its bytes, or at the end of the pipe the last line. */
static void child_take(df_mcp_child_work* w, const sys_read* read, bool ended, size_t* after_exit, bool* open)
{
	if (read->done == 0)
	{
		*open = false;
		sys_line_flush(&w->splitter, child_line_cb, w);
		return;
	}
	if (ended)
	{
		*after_exit += read->done;
	}
	sys_line_feed(&w->splitter, (dd_view_u8){w->read, read->done}, child_line_cb, w);
}

/* Reads the child's output until its pipe ends, it is cancelled, or it has ended and DF_MCP_CHILD_AFTER_EXIT more has
   been read; then waits for the child, ending it when the job was cancelled or reading stopped early. Answers the
   child's exit code, or 1 when none is known. */
static uint32_t child_read_to_end(df_mcp_child_work* w, sys_process* proc)
{
	dd_error err = {0};
	sys_read read;
	memset(&read, 0, sizeof read);
	sys_line_splitter_init(&w->splitter, dd_slice_of(w->line, sizeof w->line));
	bool open = sys_read_init(&read, &proc->out, dd_slice_of(w->read, sizeof w->read), &err) == DD_OK;
	bool stopped = !open;
	bool ended = false;
	size_t after_exit = 0;
	while (open)
	{
		if (df_mcp_job_cancelled(w->job) || (ended && after_exit >= DF_MCP_CHILD_AFTER_EXIT))
		{
			stopped = true;
			break;
		}
		if (!read.pending)
		{
			if (sys_read_start(&read, &err) != DD_OK)
			{
				stopped = true;
				break;
			}
			if (!read.pending)
			{
				child_take(w, &read, ended, &after_exit, &open);
				continue;
			}
		}
		sys_read* reads[1] = {&read};
		size_t index = 0;
		/* The wait is short so that a cancel is seen; once the child has ended, what its pipe holds is taken at once. */
		const dd_status status = sys_read_wait((sys_read_list){reads, 1}, ended ? NULL : proc, ended ? 0 : 200, &index,
		                                       &err);
		if (status == DD_TIMEOUT)
		{
			if (ended)
			{
				/* A read still waiting after the child ended has no more to give, unless a descendant writes. */
				(void)sys_read_cancel(&read, &err);
				child_take(w, &read, ended, &after_exit, &open);
			}
			continue;
		}
		if (status != DD_OK)
		{
			stopped = true;
			break;
		}
		if (index == 1)
		{
			ended = true;
			continue;
		}
		const dd_status finished = sys_read_finish(&read, &err);
		if (finished == DD_TIMEOUT)
		{
			continue;
		}
		if (finished != DD_OK)
		{
			stopped = true;
			break;
		}
		child_take(w, &read, ended, &after_exit, &open);
	}

	/* The pipe can end a moment before the child does: it is waited for, not ended, unless the job is cancelled. */
	while (!stopped && !proc->finished)
	{
		uint32_t code = 0;
		const dd_status status = sys_process_wait(proc, 200, &code, &err);
		if ((status != DD_OK && status != DD_TIMEOUT) || df_mcp_job_cancelled(w->job))
		{
			stopped = true;
		}
	}
	if (!proc->finished)
	{
		/* Ends the child and its tree. */
		(void)sys_process_kill(proc, &err);
		uint32_t code = 0;
		(void)sys_process_wait(proc, 10000, &code, &err);
	}
	sys_read_destroy(&read);
	return proc->finished ? proc->exit_code : 1u;
}

static void child_stage(df_mcp_job_ctx* job)
{
	enum
	{
		TEXT_CAP = 128 * 1024,
		JSON_CAP = 64 * 1024
	};
	df_mcp_child_work* w = df_mcp_job_extra(job);
	w->job = job;
	const uint64_t started_ms = df_now_ms();

	uint8_t exe_buf[DF_PATH_CAP];
	dd_string exe_path = df_string_empty();
	dd_error err = {0};
	if (sys_executable_path(dd_slice_of(exe_buf, sizeof exe_buf), &exe_path, &err) != DD_OK)
	{
		df_mcp_job_complete(job, df_cs("Could not locate running executable"), df_string_empty(), true);
		w->job = NULL;
		return;
	}

	/* The tests are a program of their own; translations are checked by Diffractor itself. */
	uint8_t tests_buf[DF_PATH_CAP];
	if (w->is_tests)
	{
		exe_path = test_program_path(exe_path, dd_slice_of(tests_buf, sizeof tests_buf));
		sys_path_state tests_state;
		memset(&tests_state, 0, sizeof tests_state);
		if (exe_path.len == 0 || sys_path_state_get(exe_path, &tests_state, NULL) != DD_OK ||
		    tests_state.presence != SYS_PRESENCE_FOUND)
		{
			df_mcp_job_complete(
				job, df_cs("The test program is not beside Diffractor: the tests run from a development build"),
				df_string_empty(), true);
			w->job = NULL;
			return;
		}
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	const dd_string argv[2] = {exe_path, df_cs(w->arg)};
	sys_process_options proc_opts;
	memset(&proc_opts, 0, sizeof proc_opts);
	proc_opts.argv = (dd_view_string){argv, 2};
	proc_opts.in = SYS_STDIO_NULL;
	proc_opts.out = SYS_STDIO_PIPE;
	proc_opts.err = SYS_STDIO_NULL;
	proc_opts.async_output = true;
	proc_opts.no_window = true;
	proc_opts.kill_tree = true;

	sys_process proc;
	memset(&proc, 0, sizeof proc);
	if (sys_process_spawn(proc_opts, &scratch, &proc, &err) != DD_OK)
	{
		dd_arena_free(&scratch);
		df_mcp_job_complete(job, df_cs("Could not start child process"), df_string_empty(), true);
		w->job = NULL;
		return;
	}
	const uint32_t exit_code = child_read_to_end(w, &proc);
	sys_process_close(&proc);

	const double seconds = (double)(df_now_ms() - started_ms) / 1000.0;
	uint8_t* text_buf = dd_arena_alloc_uninit(&scratch, TEXT_CAP, 1);
	uint8_t* json_buf = dd_arena_alloc_uninit(&scratch, JSON_CAP, 1);
	if (text_buf == NULL || json_buf == NULL)
	{
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
	}
	else
	{
		ld_string_buf text_sb = ld_string_buf_make(dd_slice_of(text_buf, TEXT_CAP));
		txt_json_writer jw;
		txt_json_writer_init(&jw, dd_slice_of(json_buf, JSON_CAP));
		bool is_error = false;
		if (w->is_tests)
		{
			format_test_report(w, exit_code, seconds, &text_sb, &jw, &is_error);
		}
		else
		{
			is_error = exit_code != 0;
			txt_json_writer_object(&jw);
			txt_json_writer_member_boolean(&jw, df_cs("ok"), exit_code == 0);
			txt_json_writer_member_integer(&jw, df_cs("exit_code"), (int64_t)exit_code);
			txt_json_writer_end_object(&jw);
			if (w->kept_len == 0)
			{
				ld_string_buf_add(&text_sb, df_cs("Ended with code "));
				df_mcp_buf_add_i64(&text_sb, (int64_t)exit_code);
			}
			else
			{
				ld_string_buf_add(&text_sb, dd_string_make(w->kept, w->kept_len));
			}
		}
		dd_string json_str = df_string_empty();
		(void)txt_json_writer_finish(&jw, &json_str);
		df_mcp_job_complete(job, ld_string_buf_text(&text_sb), json_str, is_error);
	}
	dd_arena_free(&scratch);
	w->job = NULL;
}

static void child_work_free(void* extra)
{
	dd_free(df_alloc(), extra, sizeof(df_mcp_child_work));
}

static void start_child_job(ui_agent_call* call, dd_string tool, bool is_tests, dd_string arg)
{
	df_mcp_child_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	df_text_copy(dd_slice_of((uint8_t*)w->arg, sizeof w->arg), arg);
	w->is_tests = is_tests;
	df_mcp_start_job(call, tool, DF_QUEUE_AGENT, child_stage, child_work_free, w);
}

static void tool_run_tests(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	const dd_string filter = ui_agent_arg_text(call, df_cs("filter"), df_cs("*"));
	char arg[512];
	const int n = snprintf(arg, sizeof arg, "-test:%.*s", (int)filter.len, (const char*)filter.p);
	if (n <= 0 || (size_t)n >= sizeof arg)
	{
		ui_agent_result_fail(ui_agent_call_result(call), df_cs("The filter is too long"));
		return;
	}
	start_child_job(call, df_cs("run_tests"), true, dd_string_make((const uint8_t*)arg, (size_t)n));
}

static void tool_validate_translations(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	start_child_job(call, df_cs("validate_translations"), false, df_cs("-validate-po"));
}

/* ---- generate_docs & duplicate_report ------------------------------------------------------------------------ */

typedef struct df_mcp_text_work
{
	char folder[DF_PATH_CAP];
	char output[DF_PATH_CAP];
	bool is_dup;
	df_mcp_job_ctx* job; /* while its stage runs */
	ld_string_buf printed;
	char printed_buf[128 * 1024];
} df_mcp_text_work;

static void text_work_print_cb(void* ctx, dd_string line)
{
	df_mcp_text_work* w = ctx;
	df_mcp_job_output(w->job, line);
	ld_string_buf_add(&w->printed, line);
	ld_string_buf_add(&w->printed, df_cs("\n"));
}

static void text_stage(df_mcp_job_ctx* job)
{
	df_mcp_text_work* w = df_mcp_job_extra(job);
	w->job = job;
	w->printed = ld_string_buf_make(dd_slice_of((uint8_t*)w->printed_buf, sizeof w->printed_buf));
	const int32_t code = w->is_dup ? df_run_duplicate_report(df_cs(w->folder), df_cs(w->output), text_work_print_cb, w,
	                                                         df_mcp_job_cancel_token(job), df_mcp_job_cancel_gen(job))
	                               : df_generate_wiki_docs(df_cs(w->folder), text_work_print_cb, w);
	df_mcp_job_complete(job, ld_string_buf_text(&w->printed), df_string_empty(), code != 0);
	w->job = NULL;
}

static void text_work_free(void* extra)
{
	dd_free(df_alloc(), extra, sizeof(df_mcp_text_work));
}

static void start_text_job(ui_agent_call* call, dd_string tool, bool is_dup)
{
	df_mcp_text_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	df_path_copy(dd_slice_of((uint8_t*)w->folder, sizeof w->folder),
	             ui_agent_arg_text(call, df_cs("folder"), df_string_empty()));
	if (is_dup)
	{
		df_text_copy(dd_slice_of((uint8_t*)w->output, sizeof w->output),
		             ui_agent_arg_text(call, df_cs("output"), df_string_empty()));
	}
	w->is_dup = is_dup;
	df_mcp_start_job(call, tool, DF_QUEUE_AGENT, text_stage, text_work_free, w);
}

static void tool_generate_docs(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	start_text_job(call, df_cs("generate_docs"), false);
}

static void tool_duplicate_report(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	start_text_job(call, df_cs("duplicate_report"), true);
}

/* ---- Metadata and file JSON writers -------------------------------------------------------------------------- */

static void add_size_text(ld_string_buf* b, uint64_t bytes)
{
	const txt_number_size r = txt_number_round_size(bytes);
	df_mcp_buf_add_u64(b, r.n);
	if (r.dec != 0)
	{
		ld_string_buf_add(b, df_cs("."));
		df_mcp_buf_add_u64(b, r.dec);
	}
	ld_string_buf_add(b, df_cs(" "));
	ld_string_buf_add(b, r.short_unit);
}

static void write_file_summary(ld_string_buf* b, dd_string path, df_file_type_ref ft, uint64_t bytes,
                               const df_item_metadata* md)
{
	ld_string_buf_add(b, path);
	ld_string_buf_add(b, df_cs(": "));
	ld_string_buf_add(b, (ft != NULL && ft->group != NULL) ? ft->group->name : df_cs("file"));
	if (md != NULL && md->width != 0 && md->height != 0)
	{
		ld_string_buf_add(b, df_cs(", "));
		df_mcp_buf_add_i64(b, (int64_t)md->width);
		ld_string_buf_add(b, df_cs("x"));
		df_mcp_buf_add_i64(b, (int64_t)md->height);
	}
	if (md != NULL && md->duration != 0)
	{
		ld_string_buf_add(b, df_cs(", "));
		df_mcp_buf_add_i64(b, (int64_t)md->duration);
		ld_string_buf_add(b, df_cs(" s"));
	}
	ld_string_buf_add(b, df_cs(", "));
	add_size_text(b, bytes);
	if (md != NULL && df_date_is_valid(df_item_metadata_created(md)))
	{
		uint8_t dbuf[TXT_DATE_XMP_MAX];
		size_t dlen = 0;
		const txt_date td = {(uint64_t)df_item_metadata_created(md)};
		if (txt_date_to_xmp(td, dd_slice_of(dbuf, sizeof dbuf), &dlen) == DD_OK && dlen > 0)
		{
			ld_string_buf_add(b, df_cs(", created "));
			ld_string_buf_add(b, dd_string_make(dbuf, dlen));
		}
	}
}

static void write_metadata(txt_json_writer* json, const df_item_metadata* md)
{
	const df_item_details* details = df_item_details_of(md);
	txt_json_writer_key(json, df_cs("metadata"));
	txt_json_writer_object(json);
	df_mcp_write_text_if(json, df_cs("title"), df_interned_text(md->title));
	df_mcp_write_text_if(json, df_cs("description"), df_interned_text(md->description));
	df_mcp_write_text_if(json, df_cs("comment"), df_interned_text(details->comment));
	df_mcp_write_text_if(json, df_cs("tags"), df_interned_text(md->tags));
	df_mcp_write_text_if(json, df_cs("label"), df_interned_text(details->label));
	if (md->rating != 0)
	{
		txt_json_writer_member_integer(json, df_cs("rating"), (int64_t)md->rating);
	}
	df_mcp_write_date(json, df_cs("created"), df_item_metadata_created(md));
	if (md->width != 0 && md->height != 0)
	{
		txt_json_writer_member_integer(json, df_cs("width"), (int64_t)md->width);
		txt_json_writer_member_integer(json, df_cs("height"), (int64_t)md->height);
	}
	if (md->duration != 0)
	{
		txt_json_writer_member_integer(json, df_cs("duration_s"), (int64_t)md->duration);
	}
	if (md->orientation != DD_ORIENTATION_TOP_LEFT)
	{
		txt_json_writer_member_integer(json, df_cs("orientation"), (int64_t)md->orientation);
	}
	if (df_item_metadata_is_panorama(md))
	{
		txt_json_writer_member_boolean(json, df_cs("panorama"), true);
	}
	df_mcp_write_text_if(json, df_cs("camera_manufacturer"), df_interned_text(md->camera_manufacturer));
	df_mcp_write_text_if(json, df_cs("camera_model"), df_interned_text(md->camera_model));
	df_mcp_write_text_if(json, df_cs("lens"), df_interned_text(md->lens));
	if (md->iso_speed != 0)
	{
		txt_json_writer_member_integer(json, df_cs("iso"), (int64_t)md->iso_speed);
	}
	if (md->f_number > 0.0f)
	{
		txt_json_writer_member_number(json, df_cs("f_number"), (double)md->f_number);
	}
	if (md->exposure_time > 0.0f)
	{
		txt_json_writer_member_number(json, df_cs("exposure_time_s"), (double)md->exposure_time);
	}
	if (md->focal_length > 0.0f)
	{
		txt_json_writer_member_number(json, df_cs("focal_length_mm"), (double)md->focal_length);
	}
	df_mcp_write_text_if(json, df_cs("artist"), df_interned_text(details->artist));
	df_mcp_write_text_if(json, df_cs("album"), df_interned_text(details->album));
	df_mcp_write_text_if(json, df_cs("album_artist"), df_interned_text(details->album_artist));
	df_mcp_write_text_if(json, df_cs("genre"), df_interned_text(details->genre));
	df_mcp_write_text_if(json, df_cs("composer"), df_interned_text(details->composer));
	df_mcp_write_text_if(json, df_cs("show"), df_interned_text(details->show));
	if (md->year != 0)
	{
		txt_json_writer_member_integer(json, df_cs("year"), (int64_t)md->year);
	}
	df_mcp_write_text_if(json, df_cs("location_place"), df_interned_text(md->location_place));
	df_mcp_write_text_if(json, df_cs("location_state"), df_interned_text(md->location_state));
	df_mcp_write_text_if(json, df_cs("location_country"), df_interned_text(md->location_country));

	if (df_item_metadata_has_gps(md))
	{
		txt_json_writer_key(json, df_cs("gps"));
		txt_json_writer_object(json);
		txt_json_writer_member_number(json, df_cs("latitude"), md->coordinate.latitude);
		txt_json_writer_member_number(json, df_cs("longitude"), md->coordinate.longitude);
		if (md->altitude != 0.0f)
		{
			txt_json_writer_member_number(json, df_cs("altitude_m"), (double)md->altitude);
		}
		txt_json_writer_end_object(json);
	}

	df_mcp_write_text_if(json, df_cs("copyright_creator"), df_interned_text(details->copyright_creator));
	df_mcp_write_text_if(json, df_cs("copyright_notice"), df_interned_text(details->copyright_notice));
	df_mcp_write_text_if(json, df_cs("video_codec"), df_interned_text(details->video_codec));
	df_mcp_write_text_if(json, df_cs("audio_codec"), df_interned_text(details->audio_codec));
	if (details->audio_sample_rate != 0)
	{
		txt_json_writer_member_integer(json, df_cs("audio_sample_rate"), (int64_t)details->audio_sample_rate);
	}
	if (details->audio_channels != 0)
	{
		txt_json_writer_member_integer(json, df_cs("audio_channels"), (int64_t)details->audio_channels);
	}
	if (md->frame_rate > 0.0f)
	{
		txt_json_writer_member_number(json, df_cs("frame_rate"), (double)md->frame_rate);
	}
	if (md->bit_depth != 0)
	{
		txt_json_writer_member_integer(json, df_cs("bit_depth"), (int64_t)md->bit_depth);
	}
	df_mcp_write_text_if(json, df_cs("color_profile"), df_interned_text(details->color_profile));
	if (df_item_metadata_is_hdr(md))
	{
		txt_json_writer_member_text(json, df_cs("hdr"), df_format_hdr(md->hdr));
	}
	if (df_item_metadata_is_animated(md))
	{
		txt_json_writer_member_boolean(json, df_cs("animated"), true);
	}
	if (df_item_metadata_has_alpha(md))
	{
		txt_json_writer_member_boolean(json, df_cs("transparent"), true);
	}
	df_mcp_write_text_if(json, df_cs("game"), df_interned_text(details->game));
	df_mcp_write_text_if(json, df_cs("system"), df_interned_text(details->system));
	df_mcp_write_text_if(json, df_cs("contents"), df_interned_text(details->contents));
	txt_json_writer_end_object(json);
}

static dd_string match_name(df_copy_grade grade)
{
	switch (grade)
	{
	case DF_COPY_GRADE_IDENTICAL: return df_cs("identical");
	case DF_COPY_GRADE_SAME_FILE: return df_cs("same_file");
	case DF_COPY_GRADE_SAME_PICTURE: return df_cs("same_picture");
	case DF_COPY_GRADE_NONE: break;
	}
	return df_string_empty();
}

static bool copies_of(const df_index_file* file, df_duplicate_info* out)
{
	if (file->duplicates.group == 0 || file->duplicates.count < 2)
	{
		return false;
	}
	*out = file->duplicates;
	return true;
}

static void write_file_json(txt_json_writer* json, dd_string path, const df_index_file* file, bool with_metadata)
{
	txt_json_writer_member_text(json, df_cs("path"), path);
	txt_json_writer_member_text(json, df_cs("kind"), df_cs("file"));
	if (file->ft != NULL && file->ft->group != NULL)
	{
		txt_json_writer_member_text(json, df_cs("type"), file->ft->group->name);
	}
	txt_json_writer_member_integer(json, df_cs("size"), (int64_t)file->size);
	df_mcp_write_date(json, df_cs("modified"), file->file_modified);
	df_mcp_write_date(json, df_cs("file_created"), file->file_created);

	df_duplicate_info copies;
	if (copies_of(file, &copies))
	{
		txt_json_writer_key(json, df_cs("duplicates"));
		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, df_cs("group"), (int64_t)copies.group);
		txt_json_writer_member_integer(json, df_cs("count"), (int64_t)copies.count);
		const dd_string how = match_name((df_copy_grade)copies.grade);
		if (how.len != 0)
		{
			txt_json_writer_member_text(json, df_cs("match"), how);
		}
		txt_json_writer_end_object(json);
	}

	if (file->has_metadata)
	{
		const df_item_metadata* md = &file->metadata;
		df_mcp_write_date(json, df_cs("created"), df_item_metadata_created(md));
		if (md->width != 0 && md->height != 0)
		{
			txt_json_writer_member_integer(json, df_cs("width"), (int64_t)md->width);
			txt_json_writer_member_integer(json, df_cs("height"), (int64_t)md->height);
		}
		if (md->duration != 0)
		{
			txt_json_writer_member_integer(json, df_cs("duration_s"), (int64_t)md->duration);
		}
		if (md->rating != 0)
		{
			txt_json_writer_member_integer(json, df_cs("rating"), (int64_t)md->rating);
		}
		df_mcp_write_text_if(json, df_cs("label"), df_interned_text(df_item_details_of(md)->label));
		if (with_metadata)
		{
			write_metadata(json, md);
		}
	}
}

/* ---- search tool --------------------------------------------------------------------------------------------- */

typedef enum df_result_order
{
	DF_RESULT_ORDER_PATH = 0,
	DF_RESULT_ORDER_CREATED,
	DF_RESULT_ORDER_DUPLICATES
} df_result_order;

typedef struct df_mcp_search_work
{
	char query[DF_PATH_CAP];
	size_t limit;
	size_t offset;
	bool with_metadata;
	df_result_order order;
	double wait_s;
	bool index_busy;
	bool complete;
	df_search parsed;
	df_array results; /* df_query_item */
} df_mcp_search_work;

static dd_string query_item_path(const df_query_item* item)
{
	return item->kind == DF_QUERY_ITEM_FOLDER ? item->folder_path : item->path;
}

static int64_t query_item_created(const df_query_item* item)
{
	if (item->kind == DF_QUERY_ITEM_FILE && item->file.has_metadata)
	{
		return df_item_metadata_created(&item->file.metadata);
	}
	return 0;
}

static uint32_t query_item_dup_group(const df_query_item* item)
{
	if (item->kind != DF_QUERY_ITEM_FILE)
	{
		return 0;
	}
	df_duplicate_info copies;
	return copies_of(&item->file, &copies) ? copies.group : 0;
}

static int32_t compare_search_items(void* ctx, const void* a, const void* b)
{
	const df_result_order* order = ctx;
	const df_query_item* l = a;
	const df_query_item* r = b;

	if (*order == DF_RESULT_ORDER_CREATED)
	{
		const int64_t lc = query_item_created(l);
		const int64_t rc = query_item_created(r);
		const bool lv = df_date_is_valid(lc);
		const bool rv = df_date_is_valid(rc);
		if (lv != rv)
		{
			return lv ? -1 : 1;
		}
		if (lc != rc)
		{
			return lc < rc ? -1 : 1;
		}
	}
	else if (*order == DF_RESULT_ORDER_DUPLICATES)
	{
		const uint32_t lg = query_item_dup_group(l);
		const uint32_t rg = query_item_dup_group(r);
		if ((lg != 0) != (rg != 0))
		{
			return lg != 0 ? -1 : 1;
		}
		if (lg != rg)
		{
			return lg < rg ? -1 : 1;
		}
	}

	return txt_icmp(query_item_path(l), query_item_path(r));
}

static void search_query_cb(void* ctx, df_array* results, bool complete)
{
	df_mcp_search_work* w = ctx;
	df_query_item_array_free(&w->results);
	w->complete = complete;
	w->results = *results;
	/* The items are w's now: the caller's array is left empty, not freed. */
	df_array_init(results, sizeof(df_query_item));
}

static void search_query_stage(df_mcp_job_ctx* job)
{
	df_mcp_search_work* w = df_mcp_job_extra(job);
	df_index_state* index = df_app_index();

	(void)df_search_parse(df_cs(w->query), &w->parsed);
	df_index_state_query_items(index, &w->parsed, search_query_cb, w, df_mcp_job_cancel_token(job),
	                           df_mcp_job_cancel_gen(job), DF_SEARCH_EXECUTION_AUTOMATIC);

	(void)df_array_sort(&w->results, compare_search_items, &w->order);

	const size_t total = w->results.count;
	const size_t first = w->offset < total ? w->offset : total;
	const size_t last = (first + w->limit) < total ? (first + w->limit) : total;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	uint8_t* text_buf = dd_arena_alloc_uninit(&scratch, DF_MCP_RESULT_CAP, 1);
	uint8_t* json_buf = dd_arena_alloc_uninit(&scratch, DF_MCP_RESULT_CAP, 1);
	if (text_buf == NULL || json_buf == NULL)
	{
		dd_arena_free(&scratch);
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
		return;
	}
	ld_string_buf text = ld_string_buf_make(dd_slice_of(text_buf, DF_MCP_RESULT_CAP));
	txt_json_writer jw;
	txt_json_writer_init(&jw, dd_slice_of(json_buf, DF_MCP_RESULT_CAP));

	uint8_t search_str_buf[DF_PATH_CAP];
	const dd_string search_str = df_search_text(&w->parsed, dd_slice_of(search_str_buf, sizeof search_str_buf));

	txt_json_writer_object(&jw);
	txt_json_writer_member_text(&jw, df_cs("query"), df_cs(w->query));
	txt_json_writer_member_text(&jw, df_cs("search"), search_str);
	txt_json_writer_member_integer(&jw, df_cs("total"), (int64_t)total);
	txt_json_writer_member_integer(&jw, df_cs("offset"), (int64_t)first);
	txt_json_writer_member_boolean(&jw, df_cs("complete"), w->complete);
	txt_json_writer_member_boolean(&jw, df_cs("more"), last < total);
	txt_json_writer_member_boolean(&jw, df_cs("index_busy"), w->index_busy);
	txt_json_writer_key(&jw, df_cs("items"));
	txt_json_writer_array(&jw);

	df_mcp_buf_add_u64(&text, (uint64_t)total);
	ld_string_buf_add(&text, df_cs(total == 1 ? " item match " : " items match "));
	ld_string_buf_add(&text, df_cs(w->query));
	if (!w->complete)
	{
		ld_string_buf_add(&text, df_cs(" (the search was stopped before it finished)"));
	}
	if (w->index_busy)
	{
		ld_string_buf_add(
			&text,
			df_cs(
				". The index was still scanning folders or reading files, so this can change: wait_until_idle waits for it"));
	}
	if (first < last)
	{
		ld_string_buf_add(&text, df_cs("; "));
		df_mcp_buf_add_u64(&text, (uint64_t)(first + 1));
		ld_string_buf_add(&text, df_cs(" to "));
		df_mcp_buf_add_u64(&text, (uint64_t)last);
		ld_string_buf_add(&text, df_cs(":"));
	}

	for (size_t i = first; i < last; ++i)
	{
		const df_query_item* item = (const df_query_item*)df_array_at(&w->results, i);
		const dd_string p = query_item_path(item);
		txt_json_writer_object(&jw);
		if (item->kind == DF_QUERY_ITEM_FOLDER)
		{
			txt_json_writer_member_text(&jw, df_cs("path"), p);
			txt_json_writer_member_text(&jw, df_cs("kind"), df_cs("folder"));
		}
		else if (item->kind == DF_QUERY_ITEM_FILE)
		{
			write_file_json(&jw, p, &item->file, w->with_metadata);
		}
		else
		{
			txt_json_writer_member_text(&jw, df_cs("path"), p);
			txt_json_writer_member_text(&jw, df_cs("kind"), df_cs("file"));
		}
		txt_json_writer_end_object(&jw);

		ld_string_buf_add(&text, df_cs("\n"));
		ld_string_buf_add(&text, p);
		if (w->order == DF_RESULT_ORDER_CREATED)
		{
			const int64_t created = query_item_created(item);
			if (df_date_is_valid(created))
			{
				uint8_t dbuf[TXT_DATE_XMP_MAX];
				size_t dlen = 0;
				const txt_date td = {(uint64_t)created};
				if (txt_date_to_xmp(td, dd_slice_of(dbuf, sizeof dbuf), &dlen) == DD_OK && dlen > 0)
				{
					ld_string_buf_add(&text, df_cs("  "));
					ld_string_buf_add(&text, dd_string_make(dbuf, dlen));
				}
			}
		}
		else
		{
			const uint32_t group = query_item_dup_group(item);
			if (group != 0)
			{
				df_duplicate_info copies;
				(void)copies_of(&item->file, &copies);
				ld_string_buf_add(&text, df_cs("  (copies "));
				df_mcp_buf_add_u64(&text, group);
				ld_string_buf_add(&text, df_cs(": "));
				df_mcp_buf_add_u64(&text, copies.count);
				ld_string_buf_add(&text, df_cs(")"));
			}
		}
	}

	txt_json_writer_end_array(&jw);
	txt_json_writer_end_object(&jw);
	if (last < total)
	{
		ld_string_buf_add(&text, df_cs("\n... "));
		df_mcp_buf_add_u64(&text, (uint64_t)(total - last));
		ld_string_buf_add(&text, df_cs(" more: offset "));
		df_mcp_buf_add_u64(&text, (uint64_t)last);
		ld_string_buf_add(&text, df_cs(" reads on"));
	}

	dd_string json_str = df_string_empty();
	(void)txt_json_writer_finish(&jw, &json_str);
	df_mcp_job_complete(job, ld_string_buf_text(&text), json_str, false);
	dd_arena_free(&scratch);
}

static void search_wait_stage(df_mcp_job_ctx* job)
{
	df_mcp_search_work* w = df_mcp_job_extra(job);
	df_index_state* index = df_app_index();
	const uint64_t deadline = df_now_ms() + (uint64_t)(w->wait_s * 1000.0);

	df_mcp_job_progress(job, -1.0, df_cs("waiting for the index to load"));
	while (!df_index_state_is_init_complete(index))
	{
		if (df_mcp_job_cancelled(job) || df_now_ms() >= deadline)
		{
			df_mcp_job_complete(job,
			                    df_cs("The index is still loading: wait_until_idle waits for it, then search again"),
			                    df_string_empty(), true);
			return;
		}
		sys_sleep_ms(50);
	}

	df_mcp_job_progress(job, -1.0, df_cs("searching"));
	w->index_busy = sys_atomic_load_u32(&index->scanning_items) != 0 || sys_atomic_load_u32(&index->indexing) != 0;
	df_mcp_job_next(job, DF_QUEUE_QUERY, search_query_stage);
}

static void search_work_free(void* extra)
{
	df_mcp_search_work* w = extra;
	df_query_item_array_free(&w->results);
	dd_free(df_alloc(), w, sizeof *w);
}

static void tool_search(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	df_mcp_search_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	df_array_init(&w->results, sizeof(df_query_item));
	df_text_copy(dd_slice_of((uint8_t*)w->query, sizeof w->query),
	             ui_agent_arg_text(call, df_cs("query"), df_string_empty()));
	double limit_val = 100.0;
	double offset_val = 0.0;
	(void)ui_agent_arg_number(call, df_cs("limit"), &limit_val);
	(void)ui_agent_arg_number(call, df_cs("offset"), &offset_val);
	w->limit = (size_t)df_clamp_i32((int32_t)limit_val, 1, 1000);
	w->offset = offset_val > 0.0 ? (size_t)offset_val : 0;
	w->with_metadata = ui_agent_arg_flag(call, df_cs("metadata"), false);
	const dd_string sort = ui_agent_arg_text(call, df_cs("sort"), df_string_empty());
	w->order = dd_string_eq(sort, df_cs("created"))      ? DF_RESULT_ORDER_CREATED
	           : dd_string_eq(sort, df_cs("duplicates")) ? DF_RESULT_ORDER_DUPLICATES
	                                                     : DF_RESULT_ORDER_PATH;
	w->wait_s = df_mcp_wait_seconds(call);

	df_mcp_start_job(call, df_cs("search"), DF_QUEUE_AGENT, search_wait_stage, search_work_free, w);
}

/* ---- item_info tool ------------------------------------------------------------------------------------------ */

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

typedef struct df_mcp_item_info_work
{
	char path[DF_PATH_CAP];
} df_mcp_item_info_work;

static void item_info_stage(df_mcp_job_ctx* job)
{
	enum
	{
		TEXT_CAP = 8192,
		JSON_CAP = 65536
	};
	df_mcp_item_info_work* w = df_mcp_job_extra(job);
	const dd_string path = df_cs(w->path);
	sys_file_info info;
	dd_error err = {0};
	if (sys_path_info(path, &info, &err) != DD_OK)
	{
		char msg[DF_PATH_CAP + 64];
		const int n = snprintf(msg, sizeof msg, "There is no file %.*s", (int)path.len, (const char*)path.p);
		df_mcp_job_complete(job, n > 0 ? dd_string_make((const uint8_t*)msg, (size_t)n) : df_string_empty(),
		                    df_string_empty(), true);
		return;
	}

	const df_file_type_ref ft = df_files_file_type_from_name(path);
	df_files reader;
	df_file_scan_result scanned;
	df_file_scan_result_init(&scanned);
	if (df_files_init(&reader) == DD_OK)
	{
		const ld_size thumb_dim = df_setting()->thumbnail_max_dimension;
		scanned = df_files_scan_file(&reader, path, false, ft, df_string_empty(), thumb_dim, LF_SCAN_INTENT_INSPECT,
		                             false);
		df_files_free(&reader);
	}

	df_item_metadata md = df_item_metadata_empty();
	if (scanned.success)
	{
		df_file_scan_result_to_props(&scanned, &md);
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	uint8_t* text_buf = dd_arena_alloc_uninit(&scratch, TEXT_CAP, 1);
	uint8_t* json_buf = dd_arena_alloc_uninit(&scratch, JSON_CAP, 1);
	if (text_buf == NULL || json_buf == NULL)
	{
		dd_arena_free(&scratch);
		df_file_scan_result_free(&scanned);
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
		return;
	}
	ld_string_buf text = ld_string_buf_make(dd_slice_of(text_buf, TEXT_CAP));
	txt_json_writer jw;
	txt_json_writer_init(&jw, dd_slice_of(json_buf, JSON_CAP));

	txt_json_writer_object(&jw);
	txt_json_writer_member_boolean(&jw, df_cs("in_index"), false);
	txt_json_writer_member_text(&jw, df_cs("path"), path);
	txt_json_writer_member_text(&jw, df_cs("kind"), df_cs("file"));
	if (ft != NULL && ft->group != NULL)
	{
		txt_json_writer_member_text(&jw, df_cs("type"), ft->group->name);
	}
	txt_json_writer_member_integer(&jw, df_cs("size"), (int64_t)info.size);
	df_mcp_write_date(&jw, df_cs("modified"), info.modified);
	df_mcp_write_date(&jw, df_cs("file_created"), info.created);
	if (scanned.success)
	{
		write_metadata(&jw, &md);
	}
	txt_json_writer_end_object(&jw);

	write_file_summary(&text, path, ft, info.size, scanned.success ? &md : NULL);
	ld_string_buf_add(&text,
	                  df_cs(scanned.success ? "; read from the file" : "; Diffractor reads no metadata from it"));

	dd_string json_str = df_string_empty();
	(void)txt_json_writer_finish(&jw, &json_str);
	df_mcp_job_complete(job, ld_string_buf_text(&text), json_str, false);

	dd_arena_free(&scratch);
	df_file_scan_result_free(&scanned);
}

static void item_info_work_free(void* extra)
{
	dd_free(df_alloc(), extra, sizeof(df_mcp_item_info_work));
}

static void tool_item_info(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	const dd_string text = ui_agent_arg_text(call, df_cs("path"), df_string_empty());
	ui_agent_result* result = ui_agent_call_result(call);
	if (!is_full_path(text))
	{
		char msg[DF_PATH_CAP + 64];
		const int n = snprintf(msg, sizeof msg, "Give the file's full path, not %.*s", (int)text.len,
		                       (const char*)text.p);
		ui_agent_result_fail(result, n > 0 ? dd_string_make((const uint8_t*)msg, (size_t)n) : df_string_empty());
		return;
	}

	const dd_string path = df_intern(text);
	df_index_file indexed;
	memset(&indexed, 0, sizeof indexed);
	if (df_index_state_find_scanned_item(df_app_index(), path, &indexed) && indexed.ft != NULL)
	{
		txt_json_writer* json = ui_agent_result_json(result);
		txt_json_writer_object(json);
		txt_json_writer_member_boolean(json, df_cs("in_index"), true);
		write_file_json(json, path, &indexed, true);
		txt_json_writer_end_object(json);
		write_file_summary(&result->text, path, indexed.ft, indexed.size,
		                   indexed.has_metadata ? &indexed.metadata : NULL);
		ld_string_buf_add(&result->text, df_cs("; in the index"));
		return;
	}

	df_mcp_item_info_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	df_path_copy(dd_slice_of((uint8_t*)w->path, sizeof w->path), path);
	df_mcp_start_job(call, df_cs("item_info"), DF_QUEUE_WORK, item_info_stage, item_info_work_free, w);
}

/* ---- location_suggest tool ----------------------------------------------------------------------------------- */

typedef struct df_mcp_loc_work
{
	char query[DF_PATH_CAP];
	int64_t max_gap_minutes;
	size_t limit;
	size_t offset;
	double wait_s;
	size_t placed;
	size_t undated;
	size_t unplaced;
	size_t other;
	df_array groups; /* df_location_suggestion */
	size_t first;
	bool complete;
	bool index_busy;
	dd_status grouped; /* DD_NO_MEMORY when the groups could not all be made */
} df_mcp_loc_work;

static void free_loc_groups(df_mcp_loc_work* w)
{
	for (size_t i = 0; i < w->groups.count; ++i)
	{
		df_location_suggestion* g = (df_location_suggestion*)df_array_at(&w->groups, i);
		df_location_suggestion_free(g);
	}
	df_array_free(&w->groups);
	df_array_init(&w->groups, sizeof(df_location_suggestion));
}

static void loc_work_free(void* extra)
{
	df_mcp_loc_work* w = extra;
	free_loc_groups(w);
	dd_free(df_alloc(), w, sizeof *w);
}

static dd_string format_day_str(int64_t date, dd_slice_u8 out)
{
	const txt_day d = txt_date_to_day((txt_date){(uint64_t)date});
	const int n = snprintf((char*)out.p, out.len, "%04d-%02d-%02d", d.year, d.month, d.day);
	return n > 0 ? dd_string_make(out.p, (size_t)n) : df_string_empty();
}

static dd_string format_minute_str(int64_t date, dd_slice_u8 out)
{
	const txt_day d = txt_date_to_day((txt_date){(uint64_t)date});
	const int n = snprintf((char*)out.p, out.len, "%04d-%02d-%02d %02d:%02d", d.year, d.month, d.day, d.hour, d.minute);
	return n > 0 ? dd_string_make(out.p, (size_t)n) : df_string_empty();
}

static dd_string format_gap_str(int64_t seconds, dd_slice_u8 out)
{
	const int64_t s = seconds < 0 ? -seconds : seconds;
	int n = 0;
	if (s < 60)
	{
		n = snprintf((char*)out.p, out.len, "%" PRId64 " s", s);
	}
	else
	{
		const int64_t minutes = (s + 30) / 60;
		if (minutes < 60)
		{
			n = snprintf((char*)out.p, out.len, "%" PRId64 " min", minutes);
		}
		else
		{
			n = snprintf((char*)out.p, out.len, "%" PRId64 " h %" PRId64 " min", minutes / 60, minutes % 60);
		}
	}
	return n > 0 ? dd_string_make(out.p, (size_t)n) : df_string_empty();
}

static dd_string format_group_search(const df_location_suggestion* group, dd_slice_u8 out)
{
	uint32_t first = txt_date_to_days((txt_date){(uint64_t)group->located.created});
	uint32_t last = first;
	for (size_t i = 0; i < group->items.count; ++i)
	{
		const df_unplaced_item* item = (const df_unplaced_item*)df_array_at(&group->items, i);
		const uint32_t d = txt_date_to_days((txt_date){(uint64_t)item->created});
		if (d < first)
		{
			first = d;
		}
		if (d > last)
		{
			last = d;
		}
	}
	ld_string_buf sb = ld_string_buf_make(out);
	for (uint32_t day = first; day <= last; ++day)
	{
		if (day > first)
		{
			ld_string_buf_add(&sb, df_cs(" or "));
		}
		uint8_t dbuf[32];
		const txt_date td = txt_date_from_days(day);
		ld_string_buf_add(&sb, format_day_str((int64_t)td.intervals, dd_slice_of(dbuf, sizeof dbuf)));
	}
	return ld_string_buf_text(&sb);
}

static dd_string format_place_text(df_location_cache* locations, df_gps coord, dd_slice_u8 out)
{
	const df_located_place lp = df_location_cache_find_attributed(locations, coord.latitude, coord.longitude, NULL);
	uint8_t qbuf[DF_LINE_CAP];
	switch (lp.attribution)
	{
	case DF_LOCATION_ATTR_AT: return df_qualified_name(&lp.place, out);
	case DF_LOCATION_ATTR_NEAR:
	{
		const dd_string q = df_qualified_name(&lp.place, dd_slice_of(qbuf, sizeof qbuf));
		const int n = snprintf((char*)out.p, out.len, "near %.*s", (int)q.len, (const char*)q.p);
		return n > 0 ? dd_string_make(out.p, (size_t)n) : df_string_empty();
	}
	case DF_LOCATION_ATTR_REMOTE: return df_bearing_descriptor(&lp, out);
	case DF_LOCATION_ATTR_NONE: break;
	}
	return df_string_empty();
}

static void add_counted(ld_string_buf* b, size_t n, const char* one, const char* many)
{
	df_mcp_buf_add_u64(b, (uint64_t)n);
	ld_string_buf_add(b, df_cs(" "));
	ld_string_buf_add(b, df_cs(n == 1 ? one : many));
}

static void loc_location_stage(df_mcp_job_ctx* job)
{
	df_mcp_loc_work* w = df_mcp_job_extra(job);
	if (w->grouped != DD_OK)
	{
		df_mcp_job_complete(job, dd_status_name(w->grouped), df_string_empty(), true);
		return;
	}

	df_location_cache* locations = df_app_locations();
	const size_t total = w->groups.count;
	const size_t last = (w->first + w->limit) < total ? (w->first + w->limit) : total;
	size_t suggested = 0;
	for (size_t i = 0; i < total; ++i)
	{
		const df_location_suggestion* g = (const df_location_suggestion*)df_array_at(&w->groups, i);
		suggested += g->items.count;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	uint8_t* text_buf = dd_arena_alloc_uninit(&scratch, DF_MCP_RESULT_CAP, 1);
	uint8_t* json_buf = dd_arena_alloc_uninit(&scratch, DF_MCP_RESULT_CAP, 1);
	if (text_buf == NULL || json_buf == NULL)
	{
		dd_arena_free(&scratch);
		df_mcp_job_complete(job, dd_status_name(DD_NO_MEMORY), df_string_empty(), true);
		return;
	}
	ld_string_buf text = ld_string_buf_make(dd_slice_of(text_buf, DF_MCP_RESULT_CAP));
	txt_json_writer jw;
	txt_json_writer_init(&jw, dd_slice_of(json_buf, DF_MCP_RESULT_CAP));

	txt_json_writer_object(&jw);
	txt_json_writer_member_text(&jw, df_cs("query"), df_cs(w->query));
	txt_json_writer_member_integer(&jw, df_cs("max_gap_minutes"), w->max_gap_minutes);
	txt_json_writer_member_integer(&jw, df_cs("unplaced"), (int64_t)w->unplaced);
	txt_json_writer_member_integer(&jw, df_cs("suggested"), (int64_t)suggested);
	txt_json_writer_member_integer(&jw, df_cs("placed"), (int64_t)w->placed);
	txt_json_writer_member_integer(&jw, df_cs("undated"), (int64_t)w->undated);
	txt_json_writer_member_integer(&jw, df_cs("other"), (int64_t)w->other);
	txt_json_writer_member_integer(&jw, df_cs("groups_total"), (int64_t)total);
	txt_json_writer_member_integer(&jw, df_cs("offset"), (int64_t)w->first);
	txt_json_writer_member_boolean(&jw, df_cs("more"), last < total);
	txt_json_writer_member_boolean(&jw, df_cs("complete"), w->complete);
	txt_json_writer_member_boolean(&jw, df_cs("index_busy"), w->index_busy);
	txt_json_writer_key(&jw, df_cs("groups"));
	txt_json_writer_array(&jw);

	ld_string_buf_add(&text, df_cs("Of the items "));
	ld_string_buf_add(&text, df_cs(w->query));
	ld_string_buf_add(&text, df_cs(" finds"));
	if (!w->complete)
	{
		ld_string_buf_add(&text, df_cs(" (the search was stopped before it finished)"));
	}
	ld_string_buf_add(&text, df_cs(", "));
	add_counted(&text, w->unplaced, "says", "say");
	ld_string_buf_add(&text, df_cs(" when but not where they were taken"));
	if (w->placed != 0)
	{
		ld_string_buf_add(&text, df_cs(", "));
		add_counted(&text, w->placed, "has a place already", "have a place already");
	}
	if (w->undated != 0)
	{
		ld_string_buf_add(&text, df_cs(", "));
		add_counted(&text, w->undated, "says neither", "say neither");
	}
	if (w->other != 0)
	{
		ld_string_buf_add(&text, df_cs(", "));
		add_counted(&text, w->other, "is not a photo or video", "are not photos or videos");
	}
	if (suggested == 0)
	{
		ld_string_buf_add(&text, df_cs(". None was taken within "));
		df_mcp_buf_add_i64(&text, w->max_gap_minutes);
		ld_string_buf_add(&text, df_cs(" min of an item with a place"));
	}
	else
	{
		ld_string_buf_add(&text, df_cs(". "));
		df_mcp_buf_add_u64(&text, (uint64_t)suggested);
		ld_string_buf_add(&text, df_cs(suggested == 1 ? " of them was taken within " : " of them were taken within "));
		df_mcp_buf_add_i64(&text, w->max_gap_minutes);
		ld_string_buf_add(&text, df_cs(" min of an item with a place: "));
		add_counted(&text, total, "group", "groups");
		ld_string_buf_add(&text, df_cs(" by the item with a place taken nearest each"));
	}
	if (w->index_busy)
	{
		ld_string_buf_add(
			&text,
			df_cs(
				". The index was still scanning folders or reading files, so this can change: wait_until_idle waits for it"));
	}
	if (w->first < last)
	{
		ld_string_buf_add(&text, df_cs(". Groups "));
		df_mcp_buf_add_u64(&text, (uint64_t)(w->first + 1));
		ld_string_buf_add(&text, df_cs(" to "));
		df_mcp_buf_add_u64(&text, (uint64_t)last);
		ld_string_buf_add(&text, df_cs(":"));
	}

	for (size_t i = w->first; i < last; ++i)
	{
		const df_location_suggestion* group = (const df_location_suggestion*)df_array_at(&w->groups, i);
		uint8_t place_buf[DF_LINE_CAP];
		const dd_string place = format_place_text(locations, group->located.coordinate,
		                                          dd_slice_of(place_buf, sizeof place_buf));
		uint8_t search_buf[2048];
		const dd_string gsearch = format_group_search(group, dd_slice_of(search_buf, sizeof search_buf));
		int64_t widest = 0;
		for (size_t k = 0; k < group->items.count; ++k)
		{
			const df_unplaced_item* item = (const df_unplaced_item*)df_array_at(&group->items, k);
			const int64_t gabs = item->gap_s < 0 ? -item->gap_s : item->gap_s;
			if (gabs > widest)
			{
				widest = gabs;
			}
		}

		const df_unplaced_item* first_item = (const df_unplaced_item*)df_array_at(&group->items, 0);
		const df_unplaced_item* last_item = (const df_unplaced_item*)df_array_at(&group->items, group->items.count - 1);

		txt_json_writer_object(&jw);
		txt_json_writer_member_integer(&jw, df_cs("group"), (int64_t)(i + 1));
		txt_json_writer_member_integer(&jw, df_cs("count"), (int64_t)group->items.count);
		df_mcp_write_date(&jw, df_cs("first"), first_item->created);
		df_mcp_write_date(&jw, df_cs("last"), last_item->created);
		txt_json_writer_member_integer(&jw, df_cs("max_gap_s"), widest);
		txt_json_writer_member_text(&jw, df_cs("search"), gsearch);
		txt_json_writer_key(&jw, df_cs("located"));
		txt_json_writer_object(&jw);
		txt_json_writer_member_text(&jw, df_cs("path"), group->located.path);
		df_mcp_write_date(&jw, df_cs("created"), group->located.created);
		txt_json_writer_member_number(&jw, df_cs("latitude"), group->located.coordinate.latitude);
		txt_json_writer_member_number(&jw, df_cs("longitude"), group->located.coordinate.longitude);
		if (place.len != 0)
		{
			txt_json_writer_member_text(&jw, df_cs("place"), place);
		}
		txt_json_writer_end_object(&jw);
		txt_json_writer_key(&jw, df_cs("items"));
		txt_json_writer_array(&jw);

		uint8_t ft_buf[32], lt_buf[32], gap_buf[64], loc_t_buf[32];
		const dd_string ft = format_minute_str(first_item->created, dd_slice_of(ft_buf, sizeof ft_buf));
		const dd_string lt = format_minute_str(last_item->created, dd_slice_of(lt_buf, sizeof lt_buf));
		const dd_string gs = format_gap_str(widest, dd_slice_of(gap_buf, sizeof gap_buf));
		const dd_string loct = format_minute_str(group->located.created, dd_slice_of(loc_t_buf, sizeof loc_t_buf));

		char gline[DF_MESSAGE_CAP];
		const int gn = snprintf(
			gline, sizeof gline,
			"\n\nGroup %zu: %zu %s taken %.*s%s%.*s, within %.*s of %.*s, taken %.*s at %.5f %.5f%s%.*s. Search: %.*s",
			i + 1, group->items.count, group->items.count == 1 ? "item" : "items", (int)ft.len, (const char*)ft.p,
			dd_string_eq(ft, lt) ? "" : " to ", dd_string_eq(ft, lt) ? 0 : (int)lt.len, (const char*)lt.p, (int)gs.len,
			(const char*)gs.p, (int)group->located.path.len, (const char*)group->located.path.p, (int)loct.len,
			(const char*)loct.p, group->located.coordinate.latitude, group->located.coordinate.longitude,
			place.len == 0 ? "" : ", ", (int)place.len, (const char*)place.p, (int)gsearch.len, (const char*)gsearch.p);
		if (gn > 0)
		{
			ld_string_buf_add(&text, dd_string_make((const uint8_t*)gline, (size_t)gn));
		}

		for (size_t k = 0; k < group->items.count; ++k)
		{
			const df_unplaced_item* item = (const df_unplaced_item*)df_array_at(&group->items, k);
			txt_json_writer_object(&jw);
			txt_json_writer_member_text(&jw, df_cs("path"), item->path);
			df_mcp_write_date(&jw, df_cs("created"), item->created);
			txt_json_writer_member_integer(&jw, df_cs("gap_s"), item->gap_s);
			txt_json_writer_end_object(&jw);

			uint8_t it_buf[32];
			const dd_string it = format_minute_str(item->created, dd_slice_of(it_buf, sizeof it_buf));
			ld_string_buf_add(&text, df_cs("\n  "));
			ld_string_buf_add(&text, item->path);
			ld_string_buf_add(&text, df_cs("  "));
			ld_string_buf_add(&text, it);
		}

		txt_json_writer_end_array(&jw);
		txt_json_writer_end_object(&jw);
	}

	txt_json_writer_end_array(&jw);
	txt_json_writer_end_object(&jw);

	if (last < total)
	{
		ld_string_buf_add(&text, df_cs("\n\n... "));
		df_mcp_buf_add_u64(&text, (uint64_t)(total - last));
		ld_string_buf_add(&text, df_cs(" more groups: offset "));
		df_mcp_buf_add_u64(&text, (uint64_t)last);
		ld_string_buf_add(&text, df_cs(" reads on"));
	}
	if (w->first < last)
	{
		ld_string_buf_add(
			&text,
			df_cs("\n\nTo place a group: navigate to its search, select its items by path and command_run "
		          "tool_locate. Locate proposes the place of the item with one taken nearest in time to the last "
		          "item selected; task_state shows it. command_run locate_run, which needs -mcp-allow:write, "
		          "writes it."));
	}

	dd_string json_str = df_string_empty();
	(void)txt_json_writer_finish(&jw, &json_str);
	df_mcp_job_complete(job, ld_string_buf_text(&text), json_str, false);
	dd_arena_free(&scratch);
}

static void loc_query_cb(void* ctx, df_array* results, bool complete)
{
	df_mcp_loc_work* w = ctx;
	free_loc_groups(w);
	w->placed = 0;
	w->undated = 0;
	w->other = 0;
	w->grouped = DD_OK;

	df_array unplaced;
	df_array_init(&unplaced, sizeof(df_unplaced_item));
	for (size_t i = 0; i < results->count; ++i)
	{
		const df_query_item* item = (const df_query_item*)df_array_at(results, i);
		if (item->kind != DF_QUERY_ITEM_FILE)
		{
			continue;
		}
		const df_item_metadata* md = item->file.has_metadata ? &item->file.metadata : NULL;
		if (md != NULL && df_item_metadata_has_gps(md))
		{
			++w->placed;
		}
		else if (item->file.ft == NULL || !df_file_type_has_trait(item->file.ft, DF_FILE_TRAIT_EDIT))
		{
			++w->other;
		}
		else if (md == NULL || !df_date_is_valid(df_item_metadata_created(md)))
		{
			++w->undated;
		}
		else
		{
			df_unplaced_item* u = df_array_push(&unplaced);
			if (u == NULL)
			{
				w->grouped = DD_NO_MEMORY;
				break;
			}
			u->path = item->path;
			u->created = df_item_metadata_created(md);
			u->gap_s = 0;
		}
	}

	w->complete = complete;
	w->unplaced = unplaced.count;

	df_array dated;
	df_array_init(&dated, sizeof(df_dated_location));
	if (w->grouped == DD_OK)
	{
		w->grouped = df_index_state_dated_locations(df_app_index(), &dated);
	}
	if (w->grouped == DD_OK)
	{
		w->grouped = df_suggest_locations(&unplaced, &dated, w->max_gap_minutes * 60, &w->groups);
	}
	w->first = w->offset < w->groups.count ? w->offset : w->groups.count;

	df_array_free(&dated);
	df_array_free(&unplaced);
	df_query_item_array_free(results);
}

static void loc_query_stage(df_mcp_job_ctx* job)
{
	df_mcp_loc_work* w = df_mcp_job_extra(job);

	df_search parsed;
	(void)df_search_parse(df_cs(w->query), &parsed);
	df_index_state_query_items(df_app_index(), &parsed, loc_query_cb, w, df_mcp_job_cancel_token(job),
	                           df_mcp_job_cancel_gen(job), DF_SEARCH_EXECUTION_AUTOMATIC);
	df_mcp_job_next(job, DF_QUEUE_LOCATION, loc_location_stage);
}

static void loc_wait_stage(df_mcp_job_ctx* job)
{
	df_mcp_loc_work* w = df_mcp_job_extra(job);
	df_index_state* index = df_app_index();
	const uint64_t deadline = df_now_ms() + (uint64_t)(w->wait_s * 1000.0);

	df_mcp_job_progress(job, -1.0, df_cs("waiting for the index to load"));
	while (!df_index_state_is_init_complete(index))
	{
		if (df_mcp_job_cancelled(job) || df_now_ms() >= deadline)
		{
			df_mcp_job_complete(job, df_cs("The index is still loading: wait_until_idle waits for it, then ask again"),
			                    df_string_empty(), true);
			return;
		}
		sys_sleep_ms(50);
	}

	df_mcp_job_progress(job, -1.0, df_cs("finding the items taken nearest in time"));
	w->index_busy = sys_atomic_load_u32(&index->scanning_items) != 0 || sys_atomic_load_u32(&index->indexing) != 0;
	df_mcp_job_next(job, DF_QUEUE_QUERY, loc_query_stage);
}

static void tool_location_suggest(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	df_mcp_loc_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	df_array_init(&w->groups, sizeof(df_location_suggestion));
	df_text_copy(dd_slice_of((uint8_t*)w->query, sizeof w->query),
	             ui_agent_arg_text(call, df_cs("query"), df_string_empty()));
	double gap_val = 15.0;
	double limit_val = 20.0;
	double offset_val = 0.0;
	(void)ui_agent_arg_number(call, df_cs("max_gap_minutes"), &gap_val);
	(void)ui_agent_arg_number(call, df_cs("limit"), &limit_val);
	(void)ui_agent_arg_number(call, df_cs("offset"), &offset_val);
	w->max_gap_minutes = df_clamp_i32((int32_t)gap_val, 1, 1440);
	w->limit = (size_t)df_clamp_i32((int32_t)limit_val, 1, 500);
	w->offset = offset_val > 0.0 ? (size_t)offset_val : 0;
	w->wait_s = df_mcp_wait_seconds(call);

	df_mcp_start_job(call, df_cs("location_suggest"), DF_QUEUE_AGENT, loc_wait_stage, loc_work_free, w);
}

/* ---- Tool tables --------------------------------------------------------------------------------------------- */

static const ui_agent_tool engine_tools[] = {
	{
		.name = DD_STR("movie_check"),
		.title = DD_STR("Check Movie projects"),
		.description = DD_STR(
			"Checks Movie projects (.dfv) without rendering them: each line that cannot be read, each "
			"source that is missing or unreadable, what the movie would hold and how long it would run, "
			"and whether it is ready to render. projects is a .dfv file or a folder of them. help with "
			"topic dfv explains the format."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"projects\":{\"type\":\"string\","
			"\"description\":\"The full path of a .dfv project, or of a folder of them\"},"
			"\"skip_missing\":{\"type\":\"boolean\",\"description\":\"Leave out clips whose "
			"source cannot be used, rather than refusing the project\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"projects\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT,
		.run = tool_movie_check,
	},
	{
		.name = DD_STR("movie_render"),
		.title = DD_STR("Render Movie projects"),
		.description = DD_STR(
			"Renders Movie projects (.dfv) to MP4, as the Movie view's Render does: each project is checked "
			"first, and one that is not ready is not rendered. Each movie goes beside its project unless "
			"output names a folder; one already there is kept unless overwrite. A long render answers with "
			"a job: job_wait follows it, job_cancel stops it without leaving a movie behind."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"projects\":{\"type\":\"string\","
			"\"description\":\"The full path of a .dfv project, or of a folder of them\"},"
			"\"output\":{\"type\":\"string\",\"description\":\"The full path of the folder the "
			"movies go to\"},\"overwrite\":{\"type\":\"boolean\"},\"skip_missing\":{\"type\":"
			"\"boolean\",\"description\":\"Leave out clips whose source cannot be used, rather "
			"than refusing the project\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"projects\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_WRITE,
		.flags = UI_AGENT_TOOL_DESTRUCTIVE,
		.run = tool_movie_render,
	},
	{
		.name = DD_STR("import_files"),
		.title = DD_STR("Import a folder"),
		.description = DD_STR(
			"Imports the files a folder holds - a camera's card, a phone's synced folder, downloads - as the Import "
			"view's Analyze and Run would, without the window: into Import's destination and folder structure, named "
			"and dated as Import makes them, unless destination, structure, move or collision say otherwise. Leaves "
			"files that are not photos, videos or audio unless Import's setting takes them. Copies "
			"only what no import, the window's or this tool's, has taken before, so it can run on a schedule; and "
			"nothing where Import would ask first: a file it would replace, or a name Block run finds taken. Answers "
			"with how many files were imported and into which folders, how many were left as imported before, as "
			"at the destination already or as not media, and each file that failed or folder it could not list, with why."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"source\":{\"type\":\"string\","
			"\"description\":\"The full path of the folder to import from, with its subfolders\"},"
			"\"destination\":{\"type\":\"string\",\"description\":\"The full path of the folder "
			"to import into; Import's by default\"},\"structure\":{\"type\":\"string\","
			"\"description\":\"The folders made under it from each file's metadata, as Import's "
			"folder structure names them: {year}\\\\{created}; Import's by default\"},"
			"\"move\":{\"type\":\"boolean\",\"description\":\"Move the files rather than copy "
			"them; as Import's Move source items by default\"},\"collision\":{\"type\":\"string\","
			"\"enum\":[\"skip\",\"auto_rename\",\"replace\",\"block_run\"],\"description\":"
			"\"What happens to a file whose name the destination has taken; as Import's by "
			"default\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"source\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_WRITE,
		.flags = UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_IDEMPOTENT,
		.run = tool_import_files,
	},
	{
		.name = DD_STR("run_tests"),
		.title = DD_STR("Run the test suite"),
		.description = DD_STR(
			"Runs Diffractor's tests in its test program, which a development build puts beside it - all of "
			"them, or those whose names match filter, a wildcard such as movie* - and reports how many passed, "
			"and why each failure failed. The whole suite takes minutes: it answers with a job to wait on."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"filter\":{\"type\":\"string\","
			"\"description\":\"Which tests: a name, or a wildcard; all of them by default\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_DEV,
		.flags = UI_AGENT_TOOL_READ_ONLY,
		.run = tool_run_tests,
	},
	{
		.name = DD_STR("validate_translations"),
		.title = DD_STR("Check the translations"),
		.description = DD_STR("Checks every translation (languages/*.po) against the strings Diffractor shows: entries "
                              "missing, left over, or with placeholders that do not match."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_DEV,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT,
		.run = tool_validate_translations,
	},
	{
		.name = DD_STR("generate_docs"),
		.title = DD_STR("Generate the wiki pages"),
		.description = DD_STR(
			"Writes the wiki pages generated from Diffractor's own tables - the formats and codecs it "
			"reads - into folder, the program's folder by default."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"folder\":{\"type\":\"string\","
			"\"description\":\"The full path of the folder to write to\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_DEV,
		.flags = 0,
		.run = tool_generate_docs,
	},
	{
		.name = DD_STR("duplicate_report"),
		.title = DD_STR("Measure duplicate grouping"),
		.description = DD_STR(
			"Measures what grouping photos by their perceptual hash finds in a real library folder - "
			"the sets it makes and the capture times it declines - without changing anything. Writes the "
			"report to output as well, where a file is named."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"folder\":{\"type\":\"string\","
			"\"description\":\"The full path of the library folder\"},\"output\":{\"type\":"
			"\"string\",\"description\":\"The full path of a file to write the report to\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"folder\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_DEV,
		.flags = UI_AGENT_TOOL_READ_ONLY,
		.run = tool_duplicate_report,
	},
};

static const ui_agent_tool library_tools[] = {
	{
		.name = DD_STR("search"),
		.title = DD_STR("Search the library"),
		.description = DD_STR(
			"Searches the library as the address box does, without changing the window: words, "
			"scope:value, @photo, @duplicates, with:location and without:location, dates and ratings "
			"compared, folders - help with topic search has the language. Answers with how many items "
			"match and a page of them: each one's kind, size, dates, dimensions and rating, the set of "
			"copies it belongs to where the collection holds more than one, and with metadata everything "
			"the index knows of it. In order of path, of when each was taken (created), or of the sets "
			"of copies (duplicates). Waits for the index to load first."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\","
			"\"description\":\"What the address box would be given\"},\"limit\":{\"type\":"
			"\"integer\",\"minimum\":1,\"maximum\":1000,\"description\":\"How many items to "
			"list; 100 by default\"},\"offset\":{\"type\":\"integer\",\"minimum\":0,"
			"\"description\":\"How many to pass over first, to read on\"},\"metadata\":{\"type\":"
			"\"boolean\",\"description\":\"Each item's metadata too\"},\"sort\":{\"type\":"
			"\"string\",\"enum\":[\"path\",\"created\",\"duplicates\"],\"description\":\"The "
			"order: path by default\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"query\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_search,
	},
	{
		.name = DD_STR("item_info"),
		.title = DD_STR("What Diffractor knows of a file"),
		.description = DD_STR(
			"Everything Diffractor reads from one file: its kind, size and dates, and its metadata - "
			"title, description, tags, rating and label, camera and exposure, place and coordinates, "
			"dimensions, duration and codecs. From the index where it has read the file since it last "
			"changed, otherwise read from the file itself."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\","
                               "\"description\":\"The file's full path\"}},\"required\":[\"path\"],"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_item_info,
	},
	{
		.name = DD_STR("location_suggest"),
		.title = DD_STR("Places for items taken without one"),
		.description = DD_STR(
			"For the photos and videos a search finds that say when they were taken but not where, the "
			"item with a place taken nearest each in time, where one was taken within max_gap_minutes: in "
			"groups that share one, each with that item's path, coordinates and place, the items and when "
			"each was taken, and a search that shows them together. Locate proposes that place for the "
			"items when the window shows them with it, so a group is placed by navigating to its search, "
			"selecting its items by path and running tool_locate, then locate_run. Waits for the index to "
			"load first."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\","
			"\"description\":\"The items to find places for, as the address box would be given: a "
			"folder, a date, without:location\"},\"max_gap_minutes\":{\"type\":\"integer\","
			"\"minimum\":1,\"maximum\":1440,\"description\":\"How long before or after an item the "
			"one with a place may have been taken; 15 by default\"},\"limit\":{\"type\":\"integer\","
			"\"minimum\":1,\"maximum\":500,\"description\":\"How many groups to list; 20 by "
			"default\"},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"How many "
			"groups to pass over first, to read on\"},"
			"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":600,\"description\":\"How long to wait for the "
			"answer before replying with a job to wait on; 50 by default.\"}"
			"},\"required\":[\"query\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_location_suggest,
	},
};

const ui_agent_tool* df_mcp_engine_tools(size_t* count)
{
	*count = sizeof engine_tools / sizeof engine_tools[0];
	return engine_tools;
}

const ui_agent_tool* df_mcp_library_tools(size_t* count)
{
	*count = sizeof library_tools / sizeof library_tools[0];
	return library_tools;
}
