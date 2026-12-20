// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's agent session (-mcp) and single tool call (-tool:), served by libdesktop's agent host
// (libdesktop/ui/agent.h), which owns the session, its switches and tiers, its jobs and waits, and the tools any window
// answers. Here is what Diffractor tells the host of itself - its window, made when a tool first needs it, its
// commands and what each needs, what keeps it busy, what its window shows and offers, its dialogs and the picture
// types it saves - and its own tools: the library's, the Movie and developer's tools, the window's navigation,
// selection and task panels, its input acted out as a tutorial's steps, tutorials and recordings, and faces.
// docs/mcp.md owns Diffractor's part of the session.

#ifndef DF_APP_MCP_H
#define DF_APP_MCP_H

#include "app_command_ids.h"
#include "df_async.h"
#include "df_base.h"
#include "libdesktop/ui/agent.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Returns Diffractor's static ui_agent_app table for pf_config.agent. Valid for the process. Any thread. */
const ui_agent_app* df_mcp_app(void);

/* Returns Diffractor's own tool table and its count in *count. Valid for the process. Any thread. */
const ui_agent_tool* df_mcp_tools(size_t* count);

/* Returns the agent-facing name of view v ("items", "media", ..., "none"). Static storage. Any thread. */
dd_string df_mcp_view_name(df_view_type v);

/* Returns the agent permission tier required to run command id, and optionally a static reason string in *why
   (which may be NULL). Any thread. */
ui_agent_tier df_mcp_command_tier(df_command id, dd_string* why);

/* Whether the window has caught up with what was done (no pending task review). UI thread. */
bool df_mcp_window_caught_up(void);

/* Reports whether the window is busy and appends its reasons to either optional output. UI thread. */
bool df_mcp_busy_reasons(ui_agent_list* list, txt_json_writer* json);

/* Writes the current view, search, items, selection, media, zoom and other-screen state into out->json (an open
   object) and out->text, naming at most `listed` items and selected items. UI thread. */
void df_mcp_write_view(ui_agent_out* out, size_t listed);

/* Formats the one-line-plus-items view summary into storage and returns a view of it. UI thread. */
dd_string df_mcp_view_text(dd_slice_u8 storage, size_t listed);

/* Drains the jobs' messages - progress, output, answers and retirements - on the loop's thread: each app step, and
   the nudge a message posts. UI thread. */
void df_mcp_drain_jobs(void);

/* ---- Jobs ---------------------------------------------------------------------------------------------------- */

/* A tool's long work runs as a job, which its call waits for: stages on the pool's strands, in a session and under
   -tool: alike. The job owns its context, and the extra it is given, from df_mcp_start_job until the UI thread
   retires it, which frees extra with free_extra. Each stage reports through the df_mcp_job_* calls below, and either
   names the next stage or returns to end the job. A job that ends without an answer - refused, dropped at the close,
   or out of memory - fails, saying why. */
typedef struct df_mcp_job_ctx df_mcp_job_ctx;
typedef void df_mcp_job_stage_fn(df_mcp_job_ctx* job);
/* Frees a job's extra: on the UI thread when the job retires, or before df_mcp_start_job returns where it cannot
   start. */
typedef void df_mcp_job_free_fn(void* extra);

/* Starts tool's job, whose first stage runs on queue, and makes call wait for it. The job owns extra from here, even
   where it cannot start. UI thread. */
void df_mcp_start_job(ui_agent_call* call, dd_string tool, df_queue queue, df_mcp_job_stage_fn* stage,
                      df_mcp_job_free_fn* free_extra, void* extra);
/* df_mcp_start_job as a session's call (console false) or -tool:'s (console true). Tests only. UI thread. */
void df_mcp_start_job_for_test(ui_agent_call* call, bool console, dd_string tool, df_queue queue,
                               df_mcp_job_stage_fn* stage, df_mcp_job_free_fn* free_extra, void* extra);

/* The job's extra, whether it answers -tool:, and its tool's name. The job's stages. */
void* df_mcp_job_extra(const df_mcp_job_ctx* job);
bool df_mcp_job_console(const df_mcp_job_ctx* job);
dd_string df_mcp_job_tool(const df_mcp_job_ctx* job);
/* Whether the job should stop: job_cancel cancelled it, or Diffractor is closing. The token and its generation, for
   work that takes a df_cancel: both cancel it. The job's stages. */
bool df_mcp_job_cancelled(const df_mcp_job_ctx* job);
const df_cancel* df_mcp_job_cancel_token(const df_mcp_job_ctx* job);
uint32_t df_mcp_job_cancel_gen(const df_mcp_job_ctx* job);
/* How far the job has got, from 0 to 1 or below 0 for unknown, and what it is doing: dropped under -tool:. A line it
   reports: a session shows the latest, -tool: writes each to its notes. Either is dropped where memory runs out. The
   job's stages. */
void df_mcp_job_progress(df_mcp_job_ctx* job, double fraction, dd_string message);
void df_mcp_job_output(df_mcp_job_ctx* job, dd_string line);
/* The job's answer, copied: its text, and its JSON where json is not empty. Only the first counts. The job's
   stages. */
void df_mcp_job_complete(df_mcp_job_ctx* job, dd_string text, dd_string json, bool is_error);
/* Runs stage on queue once the current stage returns. The job's stages. */
void df_mcp_job_next(df_mcp_job_ctx* job, df_queue queue, df_mcp_job_stage_fn* stage);

/* Cancels every job, as the close begins. UI thread. */
void df_mcp_cancel_jobs(void);
/* Retires and frees every job, once df_async_stop has joined the workers. UI thread. */
void df_mcp_end_jobs(void);

/* ---- Shared helpers for app_mcp_*.c -------------------------------------------------------------------------- */

/* Whether the current process is running a single -tool: invocation rather than an -mcp session. Any thread. */
bool df_mcp_is_console(void);

/* Checks whether a modal dialog or menu is currently holding the main window; if so, fails `call` with the standard
   refusal message and returns true. UI thread. */
bool df_mcp_refused_while_modal(ui_agent_call* call);

/* Returns the wait_s argument clamped to [0, 600], defaulting to 50.0 when absent. UI thread. */
double df_mcp_wait_seconds(const ui_agent_call* call);

/* Shared scratch arena for formatting tool results on the UI thread. UI thread only. */
dd_arena* df_mcp_scratch(void);

/* Appends a signed 64-bit integer to b. Any thread. */
void df_mcp_buf_add_i64(ld_string_buf* b, int64_t value);

/* Appends a uint64_t integer to b. Any thread. */
void df_mcp_buf_add_u64(ld_string_buf* b, uint64_t value);

/* Writes a date as XMP "YYYY-MM-DDThh:mm:ss" into json under key when valid. Any thread. */
void df_mcp_write_date(txt_json_writer* json, dd_string key, int64_t date);

/* Writes text into json under key when non-empty. Any thread. */
void df_mcp_write_text_if(txt_json_writer* json, dd_string key, dd_string value);

/* Tool tables from each area (called once by df_mcp_tools / df_mcp_app). */
const ui_agent_tool* df_mcp_engine_tools(size_t* count);
const ui_agent_tool* df_mcp_library_tools(size_t* count);
const ui_agent_tool* df_mcp_ui_tools(size_t* count);
const ui_agent_tool* df_mcp_face_tools(size_t* count);

#ifdef __cplusplus
}
#endif

#endif
