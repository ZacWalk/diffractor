// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Background execution behind df_async.h. Starts the scheduler, strands, and dedicated
// database threads, routes each queue's tasks, delivers UI posts via pf_post, supports inline
// and deferred test modes, and tracks per-queue timing statistics for the performance summary.

#include "df_async.h"

#include "model_faces_search.h"
#include "model_tile_cache.h"
#include "util_interfaces.h"

#include "libdesktop/platform/app.h"
#include "libdesktop/platform/post.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/tasks.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"

#include <string.h>

enum
{
	DF_QUEUE_RING_CAP = 512,
	DF_DEFERRED_CAP = 2048,
	DF_SCHEDULER_MAX_STRANDS = 32,
	DF_POST_FN_BYTES = 8,
	DF_POST_LEN_BYTES = 8,
	DF_POST_HEADER_BYTES = DF_POST_FN_BYTES + DF_POST_LEN_BYTES
};

_Static_assert(sizeof(df_task_fn*) <= DF_POST_FN_BYTES, "function pointer must fit in 8 bytes");
_Static_assert(DF_POST_HEADER_BYTES + DF_TASK_PAYLOAD <= PF_POST_PAYLOAD, "UI post must fit in PF_POST_PAYLOAD");
_Static_assert((size_t)DF_TASK_PAYLOAD == SYS_TASK_PAYLOAD, "task payload size must match sys_tasks");

typedef struct df_db_worker
{
	sys_thread thread;
	sys_event wake;
	sys_mutex lock;
	sys_task ring[DF_QUEUE_RING_CAP];
	size_t head;
	size_t count;
	bool closed;
	bool stopping;
	bool started;
	bool serving;                         /* under lock: df_async_serve_database has let the thread run */
	const df_async_database_hooks* hooks; /* under lock; set with serving */
	const char* name;
	df_queue queue;
} df_db_worker;

typedef struct df_deferred_task
{
	bool is_ui;
	df_queue queue;
	df_task_fn* fn;
	df_task_discard_fn* discard;
	uint32_t len;
	uint8_t payload[DF_TASK_PAYLOAD];
} df_deferred_task;

typedef struct df_workers_state
{
	sys_tasks* scheduler;
	sys_queue queues[DF_QUEUE_COUNT];
	sys_task rings[DF_QUEUE_COUNT][DF_QUEUE_RING_CAP];

	sys_strand disk_scan_strand;
	sys_strand index_compute_strand;
	sys_strand single_strands[DF_QUEUE_COUNT];
	sys_queue* disk_queue_ptrs[4];
	sys_queue* compute_queue_ptrs[4];
	sys_queue* single_queue_ptrs[DF_QUEUE_COUNT];

	df_db_worker db_worker;
	df_db_worker tile_db_worker;

	sys_mutex stats_lock;
	df_queue_stats stats[DF_QUEUE_COUNT];

	uintptr_t mailbox;      /* struct ui_view*, atomic */
	uint32_t mode;          /* df_async_mode, atomic */
	uint32_t stopping_pool; /* atomic */
	uint32_t stopping;      /* atomic */
	sys_cancel web_cancel;  /* requested while the pool stops, so no request holds up the close */
	/* A post that has seen the pool open finishes before the pool is destroyed, and none enters it after it closes.
	   Replacing queues carry no discard callbacks; destruction invokes these outside this gate. */
	sys_mutex pool_gate;
	bool started;                          /* under pool_gate */
	struct df_database* test_database;     /* df_async_set_test_database */
	struct df_tile_cache_db* test_tile_db; /* df_async_set_test_tile_db */
	bool defer_in_inline[DF_QUEUE_COUNT];
	bool refuse_in_tests[DF_QUEUE_COUNT]; /* df_async_refuse_queue_for_tests */
	bool refuse_ui_in_tests;              /* df_async_refuse_ui_for_tests */

	/* Parcels the UI post refused, oldest first, for df_ui_deliver_parked. */
	sys_mutex parked_lock;
	df_ui_parcel* parked_first; /* under parked_lock */
	df_ui_parcel* parked_last;  /* under parked_lock */

	sys_mutex deferred_lock;
	uint64_t test_ui_thread_id;
	uint32_t test_worker_depth; /* atomic */
	df_deferred_task deferred[DF_DEFERRED_CAP];
	size_t deferred_head;
	size_t deferred_count;
} df_workers_state;

static df_workers_state state;

static const dd_string queue_names[DF_QUEUE_COUNT] = {
	DD_STR("crc"),                  /* DF_QUEUE_CRC */
	DD_STR("scan_folder"),          /* DF_QUEUE_SCAN_FOLDER */
	DD_STR("scan_modified_items"),  /* DF_QUEUE_SCAN_MODIFIED_ITEMS */
	DD_STR("scan_displayed_items"), /* DF_QUEUE_SCAN_DISPLAYED_ITEMS */
	DD_STR("thumbnail_decode"),     /* DF_QUEUE_THUMBNAIL_DECODE */
	DD_STR("thumbnail_stage"),      /* DF_QUEUE_THUMBNAIL_STAGE */
	DD_STR("work"),                 /* DF_QUEUE_WORK */
	DD_STR("auto_complete"),        /* DF_QUEUE_AUTO_COMPLETE */
	DD_STR("cloud"),                /* DF_QUEUE_CLOUD */
	DD_STR("load"),                 /* DF_QUEUE_LOAD */
	DD_STR("load_raw"),             /* DF_QUEUE_LOAD_RAW */
	DD_STR("render"),               /* DF_QUEUE_RENDER */
	DD_STR("render_display"),       /* DF_QUEUE_RENDER_DISPLAY */
	DD_STR("query"),                /* DF_QUEUE_QUERY */
	DD_STR("sidebar"),              /* DF_QUEUE_SIDEBAR */
	DD_STR("index"),                /* DF_QUEUE_INDEX */
	DD_STR("predictions"),          /* DF_QUEUE_INDEX_PREDICTIONS_SINGLE */
	DD_STR("summary"),              /* DF_QUEUE_INDEX_SUMMARY_SINGLE */
	DD_STR("presence"),             /* DF_QUEUE_INDEX_PRESENCE_SINGLE */
	DD_STR("search_index"),         /* DF_QUEUE_INDEX_SEARCH_SINGLE */
	DD_STR("web"),                  /* DF_QUEUE_WEB */
	DD_STR("map_tile"),             /* DF_QUEUE_MAP_TILE */
	DD_STR("agent"),                /* DF_QUEUE_AGENT */
	DD_STR("faces"),                /* DF_QUEUE_FACES */
	DD_STR("faces_work"),           /* DF_QUEUE_FACES_WORK */
	DD_STR("faces_overview"),       /* DF_QUEUE_FACES_OVERVIEW */
	DD_STR("locations"),            /* DF_QUEUE_LOCATION */
	DD_STR("database"),             /* DF_QUEUE_DATABASE */
	DD_STR("map_tile_db"),          /* DF_QUEUE_TILE_DB */
	DD_STR("media_preview"),        /* DF_QUEUE_MEDIA_PREVIEW */
	DD_STR("crash_reports")         /* DF_QUEUE_CRASH_REPORTS */
};

static bool is_valid_queue(df_queue queue)
{
	return (uint32_t)queue < (uint32_t)DF_QUEUE_COUNT;
}

static bool is_background_queue(df_queue queue)
{
	return queue != DF_QUEUE_AGENT && queue != DF_QUEUE_FACES && queue != DF_QUEUE_FACES_WORK &&
	       queue != DF_QUEUE_FACES_OVERVIEW;
}

static bool is_single_replace_queue(df_queue queue)
{
	return queue == DF_QUEUE_LOAD_RAW || queue == DF_QUEUE_INDEX_PREDICTIONS_SINGLE ||
	       queue == DF_QUEUE_INDEX_SUMMARY_SINGLE || queue == DF_QUEUE_INDEX_PRESENCE_SINGLE ||
	       queue == DF_QUEUE_INDEX_SEARCH_SINGLE || queue == DF_QUEUE_AUTO_COMPLETE;
}

static bool is_coalescing_queue(df_queue queue)
{
	return queue == DF_QUEUE_INDEX_PREDICTIONS_SINGLE || queue == DF_QUEUE_INDEX_SUMMARY_SINGLE ||
	       queue == DF_QUEUE_INDEX_SEARCH_SINGLE;
}

static void record_queue_time(df_queue queue, uint64_t elapsed_ns)
{
	sys_mutex_lock_exclusive(&state.stats_lock);
	df_queue_stats* st = &state.stats[queue];
	st->tasks += 1;
	st->total_ns += elapsed_ns;
	if (elapsed_ns > st->max_ns)
	{
		st->max_ns = elapsed_ns;
	}
	sys_mutex_unlock_exclusive(&state.stats_lock);
}

static void run_queue_task(df_queue queue, void* ctx, dd_view_u8 payload)
{
	df_task_fn* fn = (df_task_fn*)(uintptr_t)ctx;
	if (fn == NULL)
	{
		return;
	}

	const bool bg = is_background_queue(queue);
	if (bg)
	{
		df_jobs_running_inc();
	}

	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	const bool in_test_mode = (mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED);
	if (in_test_mode)
	{
		sys_atomic_add_u32(&state.test_worker_depth, 1u);
	}

	const uint64_t start_ns = sys_monotonic_ns();
	fn(payload);
	const uint64_t elapsed_ns = sys_monotonic_ns() - start_ns;

	if (in_test_mode)
	{
		sys_atomic_add_u32(&state.test_worker_depth, 0u - 1u);
	}

	record_queue_time(queue, elapsed_ns);

	if (bg)
	{
		df_jobs_running_dec();
	}
}

static void trampoline_0(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_CRC, ctx, p);
}
static void trampoline_1(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_SCAN_FOLDER, ctx, p);
}
static void trampoline_2(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_SCAN_MODIFIED_ITEMS, ctx, p);
}
static void trampoline_3(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_SCAN_DISPLAYED_ITEMS, ctx, p);
}
static void trampoline_4(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_THUMBNAIL_DECODE, ctx, p);
}
static void trampoline_5(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_THUMBNAIL_STAGE, ctx, p);
}
static void trampoline_6(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_WORK, ctx, p);
}
static void trampoline_7(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_AUTO_COMPLETE, ctx, p);
}
static void trampoline_8(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_CLOUD, ctx, p);
}
static void trampoline_9(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_LOAD, ctx, p);
}
static void trampoline_10(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_LOAD_RAW, ctx, p);
}
static void trampoline_11(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_RENDER, ctx, p);
}
static void trampoline_12(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_RENDER_DISPLAY, ctx, p);
}
static void trampoline_13(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_QUERY, ctx, p);
}
static void trampoline_14(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_SIDEBAR, ctx, p);
}
static void trampoline_15(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_INDEX, ctx, p);
}
static void trampoline_16(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_INDEX_PREDICTIONS_SINGLE, ctx, p);
}
static void trampoline_17(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_INDEX_SUMMARY_SINGLE, ctx, p);
}
static void trampoline_18(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_INDEX_PRESENCE_SINGLE, ctx, p);
}
static void trampoline_19(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_INDEX_SEARCH_SINGLE, ctx, p);
}
static void trampoline_20(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_WEB, ctx, p);
}
static void trampoline_21(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_MAP_TILE, ctx, p);
}
static void trampoline_22(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_AGENT, ctx, p);
}
static void trampoline_23(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_FACES, ctx, p);
}
static void trampoline_24(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_FACES_WORK, ctx, p);
}
static void trampoline_25(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_FACES_OVERVIEW, ctx, p);
}
static void trampoline_26(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_LOCATION, ctx, p);
}
static void trampoline_27(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_DATABASE, ctx, p);
}
static void trampoline_28(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_TILE_DB, ctx, p);
}
static void trampoline_29(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_MEDIA_PREVIEW, ctx, p);
}
static void trampoline_30(void* ctx, dd_view_u8 p)
{
	run_queue_task(DF_QUEUE_CRASH_REPORTS, ctx, p);
}

static const sys_task_fn queue_trampolines[DF_QUEUE_COUNT] =
	{trampoline_0,  trampoline_1,  trampoline_2,  trampoline_3,  trampoline_4,  trampoline_5,  trampoline_6,
     trampoline_7,  trampoline_8,  trampoline_9,  trampoline_10, trampoline_11, trampoline_12, trampoline_13,
     trampoline_14, trampoline_15, trampoline_16, trampoline_17, trampoline_18, trampoline_19, trampoline_20,
     trampoline_21, trampoline_22, trampoline_23, trampoline_24, trampoline_25, trampoline_26, trampoline_27,
     trampoline_28, trampoline_29, trampoline_30};

/* ---- Owned posts --------------------------------------------------------------------------------------------- */

/* What an owned post's task carries: its function, the block it takes, and what frees the block if it never runs. */
typedef struct df_owned_post
{
	df_block_task_fn* fn;
	void* block;
	df_block_release_fn* release;
} df_owned_post;

/* The task of every owned post: gives the block to its function. */
static void run_owned(dd_view_u8 payload)
{
	df_owned_post post;
	memcpy(&post, payload.p, sizeof post);
	post.fn(post.block);
}

static void discard_owned(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_owned_post post;
	memcpy(&post, payload.p, sizeof post);
	post.release(post.block);
}

/* ---- Parcels ------------------------------------------------------------------------------------------------- */

/* The task of every parcel's post: runs the parcel its payload names. */
static void run_parcel(dd_view_u8 payload)
{
	df_ui_parcel* parcel = NULL;
	memcpy(&parcel, payload.p, sizeof parcel);
	parcel->fn(parcel);
}

/* Keeps a parcel the UI post would not take for df_ui_deliver_parked, after those parked before it. Any thread. */
static void park_parcel(df_ui_parcel* parcel)
{
	parcel->parked_next = NULL;
	sys_mutex_lock_exclusive(&state.parked_lock);
	if (state.parked_last != NULL)
	{
		state.parked_last->parked_next = parcel;
	}
	else
	{
		state.parked_first = parcel;
	}
	state.parked_last = parcel;
	sys_mutex_unlock_exclusive(&state.parked_lock);
}

/* For a task that will never run: releases the block an owned post's task carried, and parks a parcel's, which must
   still arrive. A plain task's payload owns nothing. */
static void release_dropped(df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard)
{
	if (discard != NULL)
	{
		discard((void*)(uintptr_t)fn, payload);
		return;
	}
	if (fn == run_parcel && payload.p != NULL && payload.len == sizeof(df_ui_parcel*))
	{
		df_ui_parcel* parcel = NULL;
		memcpy(&parcel, payload.p, sizeof parcel);
		park_parcel(parcel);
		return;
	}
	if (fn != run_owned || payload.p == NULL || payload.len != sizeof(df_owned_post))
	{
		return;
	}
	discard_owned(NULL, payload);
}

/* ---- Dedicated DB worker threads ----------------------------------------------------------------------------- */

/* Runs one waiting task, if the ring still holds one: db_worker_stop empties it under the lock. */
static bool db_worker_run_one(df_db_worker* w)
{
	sys_task task = {0};
	sys_mutex_lock_exclusive(&w->lock);
	if (w->count == 0)
	{
		sys_mutex_unlock_exclusive(&w->lock);
		return false;
	}
	task = w->ring[w->head];
	w->head = (w->head + 1) % DF_QUEUE_RING_CAP;
	w->count -= 1;
	sys_mutex_unlock_exclusive(&w->lock);

	const dd_view_u8 payload = {task.len > 0 ? task.payload : NULL, task.len};
	task.fn(task.ctx, payload);
	return true;
}

/* The worker C++'s platform::start_worker made for a database: it waits to be served, opens its connection in
   hooks->starting, runs what waited, and after each batch - the tasks waiting when it began - lets after_batch make
   the writes queued meanwhile. Once stopped it runs no more tasks, and stopping closes the connection. */
static void db_worker_thread_main(void* ctx)
{
	df_db_worker* w = (df_db_worker*)ctx;
	sys_thread_set_name(dd_string_cstr(w->name));

	const df_async_database_hooks* hooks = NULL;
	for (;;)
	{
		sys_mutex_lock_exclusive(&w->lock);
		const bool stopping = w->stopping;
		const bool serving = w->serving;
		hooks = w->hooks;
		sys_mutex_unlock_exclusive(&w->lock);

		if (stopping)
		{
			/* Never served, or stopped before it began: no connection was opened, so there is none to close. */
			return;
		}
		if (serving)
		{
			break;
		}
		(void)sys_event_wait(&w->wake, SYS_WAIT_INFINITE);
	}

	if (hooks != NULL && hooks->starting != NULL)
	{
		hooks->starting();
	}

	for (;;)
	{
		sys_mutex_lock_exclusive(&w->lock);
		size_t batch = w->count;
		const bool stopping = w->stopping;
		sys_mutex_unlock_exclusive(&w->lock);

		if (batch == 0)
		{
			if (stopping)
			{
				break;
			}
			(void)sys_event_wait(&w->wake, SYS_WAIT_INFINITE);
			continue;
		}

		while (batch > 0 && db_worker_run_one(w))
		{
			batch -= 1;
		}

		if (hooks != NULL && hooks->after_batch != NULL)
		{
			hooks->after_batch();
		}
	}

	if (hooks != NULL && hooks->stopping != NULL)
	{
		hooks->stopping();
	}
}

static dd_status db_worker_start(df_db_worker* w, df_queue queue, const char* name, dd_error* error)
{
	memset(w, 0, sizeof *w);
	w->queue = queue;
	w->name = name;

	const dd_status ev = sys_event_init(&w->wake, false, false, error);
	if (ev != DD_OK)
	{
		return ev;
	}

	const dd_status th = sys_thread_start(&w->thread, db_worker_thread_main, w, error);
	if (th != DD_OK)
	{
		sys_event_destroy(&w->wake);
		return th;
	}

	/* Under the lock: df_async_serve_database reads it there. A zeroed sys_mutex is unlocked, so it needs no setup. */
	sys_mutex_lock_exclusive(&w->lock);
	w->started = true;
	sys_mutex_unlock_exclusive(&w->lock);
	return DD_OK;
}

static void db_worker_stop(df_db_worker* w)
{
	if (!w->started)
	{
		return;
	}

	sys_mutex_lock_exclusive(&w->lock);
	w->closed = true;
	w->stopping = true;
	const size_t dropped_head = w->head;
	const size_t dropped = w->count;
	w->head = 0;
	w->count = 0;
	sys_mutex_unlock_exclusive(&w->lock);

	sys_event_set(&w->wake);
	sys_thread_join(&w->thread);
	sys_event_destroy(&w->wake);
	w->started = false;

	/* What waited will never run. The worker is closed, so no post has written over it since. */
	for (size_t i = 0; i < dropped; i++)
	{
		const sys_task* task = &w->ring[(dropped_head + i) % DF_QUEUE_RING_CAP];
		const dd_view_u8 payload = {task->len > 0 ? task->payload : NULL, task->len};
		release_dropped((df_task_fn*)(uintptr_t)task->ctx, payload, task->discard);
	}
}

static dd_status db_worker_post(df_db_worker* w, df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard)
{
	sys_mutex_lock_exclusive(&w->lock);
	if (w->closed)
	{
		sys_mutex_unlock_exclusive(&w->lock);
		return DD_CANCELLED;
	}

	if (w->count >= DF_QUEUE_RING_CAP)
	{
		sys_mutex_unlock_exclusive(&w->lock);
		return DD_LIMIT;
	}

	const size_t tail = (w->head + w->count) % DF_QUEUE_RING_CAP;
	sys_task* slot = &w->ring[tail];
	slot->fn = queue_trampolines[w->queue];
	slot->ctx = (void*)(uintptr_t)fn;
	slot->discard = discard;
	slot->len = (uint32_t)payload.len;
	if (payload.len > 0)
	{
		memcpy(slot->payload, payload.p, payload.len);
	}
	w->count += 1;

	/* Set under the lock: db_worker_stop closes the worker under it before destroying the event. */
	sys_event_set(&w->wake);
	sys_mutex_unlock_exclusive(&w->lock);
	return DD_OK;
}

static size_t db_worker_waiting(df_db_worker* w)
{
	sys_mutex_lock_shared(&w->lock);
	const size_t n = w->count;
	sys_mutex_unlock_shared(&w->lock);
	return n;
}

/* ---- Deferred test queue ------------------------------------------------------------------------------------- */

static dd_view_u8 deferred_payload(const df_deferred_task* item)
{
	const dd_view_u8 payload = {item->len > 0 ? item->payload : NULL, item->len};
	return payload;
}

/* Takes the oldest waiting task, of any queue or the UI, into out. */
static bool deferred_pop(df_deferred_task* out)
{
	bool found = false;
	sys_mutex_lock_exclusive(&state.deferred_lock);
	if (state.deferred_count > 0)
	{
		*out = state.deferred[state.deferred_head];
		state.deferred_head = (state.deferred_head + 1) % DF_DEFERRED_CAP;
		state.deferred_count -= 1;
		found = true;
	}
	sys_mutex_unlock_exclusive(&state.deferred_lock);
	return found;
}

/* Takes the oldest task waiting for queue into out, keeping the others in order. */
static bool deferred_take_queued(df_queue queue, df_deferred_task* out)
{
	bool found = false;
	sys_mutex_lock_exclusive(&state.deferred_lock);
	for (size_t i = 0; i < state.deferred_count; i++)
	{
		const size_t idx = (state.deferred_head + i) % DF_DEFERRED_CAP;
		if (!state.deferred[idx].is_ui && state.deferred[idx].queue == queue)
		{
			*out = state.deferred[idx];
			for (size_t k = i; k + 1 < state.deferred_count; k++)
			{
				const size_t dst = (state.deferred_head + k) % DF_DEFERRED_CAP;
				const size_t src = (state.deferred_head + k + 1) % DF_DEFERRED_CAP;
				state.deferred[dst] = state.deferred[src];
			}
			state.deferred_count -= 1;
			found = true;
			break;
		}
	}
	sys_mutex_unlock_exclusive(&state.deferred_lock);
	return found;
}

static dd_status deferred_push(bool is_ui, df_queue queue, df_task_fn* fn, dd_view_u8 payload,
                               df_task_discard_fn* discard, bool replace_queue)
{
	if (replace_queue && !is_ui)
	{
		/* Drops what waits for this queue, keeping other queues and UI posts in order: one task at a time, its block
		   released outside the lock, which df_is_ui_thread takes. */
		df_deferred_task dropped;
		while (deferred_take_queued(queue, &dropped))
		{
			release_dropped(dropped.fn, deferred_payload(&dropped), dropped.discard);
		}
	}

	sys_mutex_lock_exclusive(&state.deferred_lock);

	if (state.deferred_count >= DF_DEFERRED_CAP)
	{
		sys_mutex_unlock_exclusive(&state.deferred_lock);
		return DD_LIMIT;
	}

	const size_t tail = (state.deferred_head + state.deferred_count) % DF_DEFERRED_CAP;
	df_deferred_task* slot = &state.deferred[tail];
	slot->is_ui = is_ui;
	slot->queue = queue;
	slot->fn = fn;
	slot->discard = discard;
	slot->len = (uint32_t)payload.len;
	if (payload.len > 0)
	{
		memcpy(slot->payload, payload.p, payload.len);
	}
	state.deferred_count += 1;

	sys_mutex_unlock_exclusive(&state.deferred_lock);
	return DD_OK;
}

static size_t deferred_waiting(df_queue queue)
{
	size_t n = 0;
	sys_mutex_lock_shared(&state.deferred_lock);
	for (size_t i = 0; i < state.deferred_count; i++)
	{
		const size_t idx = (state.deferred_head + i) % DF_DEFERRED_CAP;
		if (!state.deferred[idx].is_ui && state.deferred[idx].queue == queue)
		{
			n += 1;
		}
	}
	sys_mutex_unlock_shared(&state.deferred_lock);
	return n;
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

/* Whether queue takes posts now, asked under pool_gate. The database queues stay open while the pool stops, so the
   database can still be closed on its own thread. */
static bool pool_open(df_queue queue)
{
	if (!state.started || sys_atomic_load_u32(&state.stopping) != 0)
	{
		return false;
	}
	return queue == DF_QUEUE_DATABASE || queue == DF_QUEUE_TILE_DB || sys_atomic_load_u32(&state.stopping_pool) == 0;
}

static dd_status post_internal(df_queue queue, df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard,
                               bool replace)
{
	if (!is_valid_queue(queue) || fn == NULL || payload.len > DF_TASK_PAYLOAD)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (payload.len > 0 && payload.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (sys_atomic_load_u32(&state.stopping) != 0 ||
	    (queue != DF_QUEUE_DATABASE && queue != DF_QUEUE_TILE_DB && sys_atomic_load_u32(&state.stopping_pool) != 0))
	{
		return DD_CANCELLED;
	}

	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && state.refuse_in_tests[queue])
	{
		return DD_LIMIT;
	}
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && queue == DF_QUEUE_DATABASE &&
	    state.test_database == NULL)
	{
		release_dropped(fn, payload, discard);
		return DD_OK;
	}
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && queue == DF_QUEUE_TILE_DB)
	{
		if (state.test_tile_db == NULL)
		{
			release_dropped(fn, payload, discard);
			return DD_OK;
		}
		if (mode == DF_ASYNC_DEFERRED)
		{
			run_queue_task(queue, (void*)(uintptr_t)fn, payload);
			return DD_OK;
		}
	}
	if (mode == DF_ASYNC_INLINE)
	{
		if (state.defer_in_inline[queue])
		{
			return deferred_push(false, queue, fn, payload, discard, replace);
		}
		run_queue_task(queue, (void*)(uintptr_t)fn, payload);
		return DD_OK;
	}
	if (mode == DF_ASYNC_DEFERRED)
	{
		return deferred_push(false, queue, fn, payload, discard, replace);
	}

	dd_status st = DD_CANCELLED;
	sys_mutex_lock_shared(&state.pool_gate);
	if (pool_open(queue))
	{
		if (queue == DF_QUEUE_DATABASE)
		{
			st = db_worker_post(&state.db_worker, fn, payload, discard);
		}
		else if (queue == DF_QUEUE_TILE_DB)
		{
			st = db_worker_post(&state.tile_db_worker, fn, payload, discard);
		}
		else if (replace)
		{
			st = sys_queue_replace(&state.queues[queue], queue_trampolines[queue], (void*)(uintptr_t)fn, payload);
		}
		else
		{
			st = discard != NULL
			         ? sys_queue_post_owned(&state.queues[queue], queue_trampolines[queue], (void*)(uintptr_t)fn,
			                                payload, discard)
			         : sys_queue_post(&state.queues[queue], queue_trampolines[queue], (void*)(uintptr_t)fn, payload);
		}
	}
	sys_mutex_unlock_shared(&state.pool_gate);
	return st;
}

dd_status df_async_post(df_queue queue, df_task_fn* fn, dd_view_u8 payload)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	return post_internal(queue, fn, payload, NULL, mode != DF_ASYNC_DEFERRED && is_single_replace_queue(queue));
}

dd_status df_async_post_with_discard(df_queue queue, df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard)
{
	if (discard == NULL || is_single_replace_queue(queue))
	{
		return DD_INVALID_ARGUMENT;
	}
	return post_internal(queue, fn, payload, discard, false);
}

dd_status df_async_post_owned(df_queue queue, df_block_task_fn* fn, void* block, df_block_release_fn* release)
{
	if (!is_valid_queue(queue) || is_single_replace_queue(queue) || fn == NULL || block == NULL || release == NULL)
	{
		if (block != NULL && release != NULL)
		{
			release(block);
		}
		return DD_INVALID_ARGUMENT;
	}

	const df_owned_post post = {fn, block, release};
	const dd_status st = post_internal(queue, run_owned, DF_PAYLOAD(post), discard_owned, false);
	if (st != DD_OK)
	{
		release(block);
	}
	return st;
}

dd_status df_async_post_after(df_queue queue, uint32_t delay_ms, df_task_fn* fn, dd_view_u8 payload)
{
	if (!is_valid_queue(queue) || fn == NULL || payload.len > DF_TASK_PAYLOAD)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (payload.len > 0 && payload.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (sys_atomic_load_u32(&state.stopping) != 0 ||
	    (queue != DF_QUEUE_DATABASE && queue != DF_QUEUE_TILE_DB && sys_atomic_load_u32(&state.stopping_pool) != 0))
	{
		return DD_CANCELLED;
	}

	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && state.refuse_in_tests[queue])
	{
		return DD_LIMIT;
	}
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && queue == DF_QUEUE_DATABASE &&
	    state.test_database == NULL)
	{
		release_dropped(fn, payload, NULL);
		return DD_OK;
	}
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && queue == DF_QUEUE_TILE_DB &&
	    state.test_tile_db == NULL)
	{
		release_dropped(fn, payload, NULL);
		return DD_OK;
	}
	if (mode == DF_ASYNC_INLINE)
	{
		run_queue_task(queue, (void*)(uintptr_t)fn, payload);
		return DD_OK;
	}
	if (mode == DF_ASYNC_DEFERRED)
	{
		return deferred_push(false, queue, fn, payload, NULL, is_single_replace_queue(queue));
	}

	if (!is_coalescing_queue(queue))
	{
		return post_internal(queue, fn, payload, NULL, is_single_replace_queue(queue));
	}

	dd_status st = DD_CANCELLED;
	sys_mutex_lock_shared(&state.pool_gate);
	if (pool_open(queue))
	{
		st = sys_queue_replace_after(&state.queues[queue], delay_ms, queue_trampolines[queue], (void*)(uintptr_t)fn,
		                             payload);
	}
	sys_mutex_unlock_shared(&state.pool_gate);
	return st;
}

dd_status df_async_post_latest(df_queue queue, df_latest* latest, void* block, df_block_release_fn* release,
                               df_task_fn* fn, dd_view_u8 payload)
{
	if (latest == NULL || block == NULL || release == NULL)
	{
		if (block != NULL && release != NULL)
		{
			release(block);
		}
		return DD_INVALID_ARGUMENT;
	}

	void* older = (void*)sys_atomic_exchange_uptr(&latest->block, (uintptr_t)block);
	if (older != NULL)
	{
		release(older);
	}

	const dd_status st = df_async_post(queue, fn, payload);
	if (st != DD_OK)
	{
		/* No task will come for the block, unless one posted earlier is still to run and takes it. */
		uintptr_t expected = (uintptr_t)block;
		if (sys_atomic_compare_exchange_uptr(&latest->block, &expected, 0))
		{
			release(block);
		}
	}
	return st;
}

void* df_latest_take(df_latest* latest)
{
	return (void*)sys_atomic_exchange_uptr(&latest->block, 0);
}

void df_latest_clear(df_latest* latest, df_block_release_fn* release)
{
	void* block = df_latest_take(latest);
	if (block != NULL)
	{
		release(block);
	}
}

size_t df_async_waiting(df_queue queue)
{
	if (!is_valid_queue(queue))
	{
		return 0;
	}

	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if (mode == DF_ASYNC_INLINE)
	{
		return 0;
	}
	if (mode == DF_ASYNC_DEFERRED)
	{
		return deferred_waiting(queue);
	}

	size_t n = 0;
	sys_mutex_lock_shared(&state.pool_gate);
	if (pool_open(queue))
	{
		if (queue == DF_QUEUE_DATABASE)
		{
			n = db_worker_waiting(&state.db_worker);
		}
		else if (queue == DF_QUEUE_TILE_DB)
		{
			n = db_worker_waiting(&state.tile_db_worker);
		}
		else
		{
			n = sys_queue_size(&state.queues[queue]);
		}
	}
	sys_mutex_unlock_shared(&state.pool_gate);
	return n;
}

/* A UI post the mailbox accepted but never handed over - its view not shown, or the run ending: an owned block goes
   back, a parcel is parked, and a post with a discard runs it (ctx), as release_dropped does for a task that will never
   run. The loop's thread. */
static void discard_ui_post(void* ctx, uint64_t token, dd_view_u8 posted)
{
	(void)token;
	if (posted.len < DF_POST_HEADER_BYTES || posted.p == NULL)
	{
		return;
	}
	df_task_fn* fn = NULL;
	uint64_t len = 0;
	memcpy(&fn, posted.p, sizeof fn);
	memcpy(&len, posted.p + DF_POST_FN_BYTES, sizeof len);
	if (fn == NULL || len > DF_TASK_PAYLOAD || posted.len < DF_POST_HEADER_BYTES + (size_t)len)
	{
		return;
	}
	const dd_view_u8 payload = {len > 0 ? posted.p + DF_POST_HEADER_BYTES : NULL, (size_t)len};
	release_dropped(fn, payload, (df_task_discard_fn*)(uintptr_t)ctx);
}

static dd_status ui_post_internal(df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard)
{
	if (fn == NULL || payload.len > DF_TASK_PAYLOAD)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (payload.len > 0 && payload.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && state.refuse_ui_in_tests)
	{
		return DD_LIMIT;
	}
	if (mode == DF_ASYNC_INLINE)
	{
		const uint32_t saved_depth = sys_atomic_exchange_u32(&state.test_worker_depth, 0u);
		fn(payload);
		sys_atomic_store_u32(&state.test_worker_depth, saved_depth);
		return DD_OK;
	}
	if (mode == DF_ASYNC_DEFERRED)
	{
		return deferred_push(true, DF_QUEUE_WORK, fn, payload, discard, false);
	}

	struct ui_view* view = (struct ui_view*)sys_atomic_load_uptr(&state.mailbox);
	if (view == NULL)
	{
		return DD_NOT_FOUND;
	}

	uint8_t packed[PF_POST_PAYLOAD];
	const uint64_t len = (uint64_t)payload.len;
	memcpy(packed, &fn, sizeof fn);
	memcpy(packed + DF_POST_FN_BYTES, &len, sizeof len);
	if (payload.len > 0)
	{
		memcpy(packed + DF_POST_HEADER_BYTES, payload.p, payload.len);
	}

	const dd_view_u8 posted = {packed, DF_POST_HEADER_BYTES + payload.len};
	return pf_post_owned(view, DF_POST_TOKEN_CALL, 0, posted, discard_ui_post, (void*)(uintptr_t)discard);
}

dd_status df_ui_post(df_task_fn* fn, dd_view_u8 payload)
{
	return ui_post_internal(fn, payload, NULL);
}

dd_status df_ui_post_with_discard(df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard)
{
	if (discard == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	return ui_post_internal(fn, payload, discard);
}

dd_status df_ui_post_owned(df_block_task_fn* fn, void* block, df_block_release_fn* release)
{
	if (fn == NULL || block == NULL || release == NULL)
	{
		if (block != NULL && release != NULL)
		{
			release(block);
		}
		return DD_INVALID_ARGUMENT;
	}

	const df_owned_post post = {fn, block, release};
	const dd_status st = df_ui_post(run_owned, DF_PAYLOAD(post));
	if (st != DD_OK)
	{
		release(block);
	}
	return st;
}

void df_ui_post_parcel(df_ui_parcel* parcel, df_ui_parcel_fn* fn)
{
	if (parcel == NULL || fn == NULL)
	{
		return;
	}
	parcel->fn = fn;
	parcel->parked_next = NULL;
	if (df_ui_post(run_parcel, DF_PAYLOAD(parcel)) != DD_OK)
	{
		park_parcel(parcel);
	}
}

size_t df_ui_deliver_parked(void)
{
	sys_mutex_lock_exclusive(&state.parked_lock);
	df_ui_parcel* parcel = state.parked_first;
	state.parked_first = NULL;
	state.parked_last = NULL;
	sys_mutex_unlock_exclusive(&state.parked_lock);

	size_t ran = 0;
	while (parcel != NULL)
	{
		/* Read before the run: from then on the parcel is its function's, and may be posted again. */
		df_ui_parcel* next = parcel->parked_next;
		parcel->parked_next = NULL;
		parcel->fn(parcel);
		parcel = next;
		ran += 1;
	}
	return ran;
}

void df_async_set_mailbox(struct ui_view* view)
{
	sys_atomic_store_uptr(&state.mailbox, (uintptr_t)view);
}

void df_async_deliver(dd_view_u8 posted_payload)
{
	if (posted_payload.len < DF_POST_HEADER_BYTES || posted_payload.p == NULL)
	{
		return;
	}

	df_task_fn* fn = NULL;
	uint64_t len = 0;
	memcpy(&fn, posted_payload.p, sizeof fn);
	memcpy(&len, posted_payload.p + DF_POST_FN_BYTES, sizeof len);

	if (fn == NULL || len > DF_TASK_PAYLOAD || posted_payload.len < DF_POST_HEADER_BYTES + (size_t)len)
	{
		return;
	}

	const dd_view_u8 payload = {len > 0 ? posted_payload.p + DF_POST_HEADER_BYTES : NULL, (size_t)len};
	fn(payload);
}

bool df_is_ui_thread(void)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if (mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED)
	{
		if (sys_atomic_load_u32(&state.test_worker_depth) > 0u)
		{
			return false;
		}
		sys_mutex_lock_shared(&state.deferred_lock);
		const uint64_t ui_id = state.test_ui_thread_id;
		sys_mutex_unlock_shared(&state.deferred_lock);
		return sys_thread_id() == ui_id;
	}
	return pf_is_ui_thread();
}

struct draw_textures* df_ui_textures(void)
{
	return df_is_ui_thread() ? pf_textures() : NULL;
}

/* ---- Releases handed to the UI thread ------------------------------------------------------------------------ */

/* A worker's last release of a texture or display state waits for the UI thread (df_shared_release): its release
   function removes textures, and the texture table is the UI thread's alone. A test mode has no UI thread to wait for,
   and neither has a run without the platform's loop. */
static bool shared_release_must_defer(void)
{
	return (df_async_mode)sys_atomic_load_u32(&state.mode) == DF_ASYNC_THREADS && pf_is_running() && !pf_is_ui_thread();
}

static void shared_release_drain_ui(dd_view_u8 payload)
{
	(void)payload;
	(void)df_shared_release_deferred();
}

static bool shared_release_wake(void)
{
	return df_ui_post(shared_release_drain_ui, (dd_view_u8){NULL, 0}) == DD_OK;
}

static const df_shared_ui_release_hooks shared_release_hooks = {shared_release_must_defer, shared_release_wake};

void df_async_set_mode(df_async_mode mode)
{
	sys_mutex_lock_exclusive(&state.deferred_lock);
	state.test_ui_thread_id = sys_thread_id();
	sys_atomic_store_u32(&state.test_worker_depth, 0u);
	sys_mutex_unlock_exclusive(&state.deferred_lock);

	if (mode != DF_ASYNC_DEFERRED)
	{
		/* What waits will never run: one task at a time, its block released outside the lock, which
		   df_is_ui_thread takes. */
		df_deferred_task dropped;
		while (deferred_pop(&dropped))
		{
			release_dropped(dropped.fn, deferred_payload(&dropped), dropped.discard);
		}
	}
	/* A test that refused a queue and stopped early leaves the next test none refused. */
	memset(state.refuse_in_tests, 0, sizeof state.refuse_in_tests);
	state.refuse_ui_in_tests = false;
	sys_atomic_store_u32(&state.mode, (uint32_t)mode);
}

df_async_mode df_async_mode_now(void)
{
	return (df_async_mode)sys_atomic_load_u32(&state.mode);
}

void df_async_set_test_database(struct df_database* db)
{
	state.test_database = db;
}

struct df_database* df_async_test_database(void)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	return mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED ? state.test_database : NULL;
}

void df_async_set_test_tile_db(struct df_tile_cache_db* db)
{
	state.test_tile_db = db;
}

struct df_tile_cache_db* df_async_test_tile_db(void)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	return mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED ? state.test_tile_db : NULL;
}

void df_async_defer_queue_for_tests(df_queue queue, bool defer)
{
	if (is_valid_queue(queue))
	{
		state.defer_in_inline[queue] = defer;
	}
}

void df_async_refuse_queue_for_tests(df_queue queue, bool refuse)
{
	if (is_valid_queue(queue))
	{
		state.refuse_in_tests[queue] = refuse;
	}
}

void df_async_refuse_ui_for_tests(bool refuse)
{
	state.refuse_ui_in_tests = refuse;
}

size_t df_async_drain(size_t max)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if (mode == DF_ASYNC_DEFERRED || mode == DF_ASYNC_INLINE)
	{
		size_t ran = 0;
		while (ran < max)
		{
			df_deferred_task item;
			if (!deferred_pop(&item))
			{
				break;
			}

			const dd_view_u8 payload = deferred_payload(&item);
			if (item.is_ui)
			{
				if (item.fn != NULL)
				{
					item.fn(payload);
				}
			}
			else
			{
				run_queue_task(item.queue, (void*)(uintptr_t)item.fn, payload);
			}
			ran += 1;
		}
		return ran + df_ui_deliver_parked();
	}

	if (mode == DF_ASYNC_THREADS && df_is_ui_thread() && pf_is_running())
	{
		(void)pf_pump(0);
		return df_ui_deliver_parked();
	}

	return 0;
}

size_t df_async_drain_ui(size_t max)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if (mode == DF_ASYNC_DEFERRED)
	{
		size_t ran = 0;
		while (ran < max)
		{
			df_deferred_task item = {0};
			bool found = false;

			sys_mutex_lock_exclusive(&state.deferred_lock);
			for (size_t k = 0; k < state.deferred_count; ++k)
			{
				const size_t idx = (state.deferred_head + k) % DF_DEFERRED_CAP;
				if (state.deferred[idx].is_ui)
				{
					item = state.deferred[idx];
					for (size_t m = k; m + 1 < state.deferred_count; ++m)
					{
						const size_t dst = (state.deferred_head + m) % DF_DEFERRED_CAP;
						const size_t src = (state.deferred_head + m + 1) % DF_DEFERRED_CAP;
						state.deferred[dst] = state.deferred[src];
					}
					state.deferred_count -= 1;
					found = true;
					break;
				}
			}
			sys_mutex_unlock_exclusive(&state.deferred_lock);

			if (!found)
			{
				break;
			}
			if (item.fn != NULL)
			{
				const dd_view_u8 payload = {item.len > 0 ? item.payload : NULL, item.len};
				item.fn(payload);
			}
			ran += 1;
		}
		return ran + df_ui_deliver_parked();
	}

	if (mode == DF_ASYNC_THREADS && df_is_ui_thread() && pf_is_running())
	{
		(void)pf_pump(0);
		return df_ui_deliver_parked();
	}
	return 0;
}

static dd_status start_single_strand(df_queue queue, sys_priority priority, uint32_t max_concurrency)
{
	state.single_queue_ptrs[queue] = &state.queues[queue];
	const sys_queue_list list = {&state.single_queue_ptrs[queue], 1};
	const sys_strand_options opts = {priority, max_concurrency, NULL, NULL};
	return sys_strand_start(state.scheduler, list, &opts, &state.single_strands[queue]);
}

dd_status df_async_start(dd_error* error)
{
	if (state.started)
	{
		return DD_EXISTS;
	}

	sys_atomic_store_u32(&state.stopping, 0);

	const uint32_t cpus = sys_cpu_count();
	const uint32_t pool_threads = (uint32_t)df_clamp_i32((int32_t)cpus * 2, 4, 32);
	const uint32_t decode_threads = (uint32_t)df_clamp_i32((int32_t)cpus / 2, 2, 8);
	const uint32_t face_threads = (uint32_t)df_clamp_i32((int32_t)cpus / 2, 1, 8);

	const sys_tasks_config cfg = {pool_threads, DF_SCHEDULER_MAX_STRANDS};
	dd_status st = sys_tasks_create(&cfg, df_alloc(), &state.scheduler, error);
	if (st != DD_OK)
	{
		return st;
	}

	for (size_t i = 0; i < DF_QUEUE_COUNT; i++)
	{
		if (i == DF_QUEUE_DATABASE || i == DF_QUEUE_TILE_DB)
		{
			continue;
		}
		const sys_task_slice slice = {state.rings[i], DF_QUEUE_RING_CAP};
		sys_queue_init(&state.queues[i], state.scheduler, slice);
	}

	/* One prioritized serial strand for background disk reads. */
	state.disk_queue_ptrs[0] = &state.queues[DF_QUEUE_SCAN_DISPLAYED_ITEMS];
	state.disk_queue_ptrs[1] = &state.queues[DF_QUEUE_SCAN_MODIFIED_ITEMS];
	state.disk_queue_ptrs[2] = &state.queues[DF_QUEUE_SCAN_FOLDER];
	state.disk_queue_ptrs[3] = &state.queues[DF_QUEUE_CRC];
	const sys_strand_options disk_opts = {SYS_PRIORITY_BACKGROUND, 1, NULL, NULL};
	st = sys_strand_start(state.scheduler, (sys_queue_list){state.disk_queue_ptrs, 4}, &disk_opts,
	                      &state.disk_scan_strand);
	if (st != DD_OK)
	{
		df_async_stop();
		return st;
	}

	/* One pooled strand for the four passes that read the index and publish to the sidebar. */
	state.compute_queue_ptrs[0] = &state.queues[DF_QUEUE_INDEX_PRESENCE_SINGLE];
	state.compute_queue_ptrs[1] = &state.queues[DF_QUEUE_SIDEBAR];
	state.compute_queue_ptrs[2] = &state.queues[DF_QUEUE_INDEX_PREDICTIONS_SINGLE];
	state.compute_queue_ptrs[3] = &state.queues[DF_QUEUE_INDEX_SUMMARY_SINGLE];
	const sys_strand_options compute_opts = {SYS_PRIORITY_NORMAL, 1, NULL, NULL};
	st = sys_strand_start(state.scheduler, (sys_queue_list){state.compute_queue_ptrs, 4}, &compute_opts,
	                      &state.index_compute_strand);
	if (st != DD_OK)
	{
		df_async_stop();
		return st;
	}

	/* Individual strands for the remaining queues. */
	struct
	{
		df_queue queue;
		sys_priority priority;
		uint32_t concurrency;
	} const strand_specs[] = {
		{DF_QUEUE_THUMBNAIL_DECODE, SYS_PRIORITY_NORMAL, decode_threads},
		{DF_QUEUE_THUMBNAIL_STAGE, SYS_PRIORITY_NORMAL, decode_threads},
		{DF_QUEUE_WORK, SYS_PRIORITY_NORMAL, 1},
		{DF_QUEUE_AUTO_COMPLETE, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_CLOUD, SYS_PRIORITY_BACKGROUND, 1},
		{DF_QUEUE_LOAD, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_LOAD_RAW, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_RENDER, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_RENDER_DISPLAY, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_QUERY, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_INDEX, SYS_PRIORITY_BACKGROUND, 1},
		{DF_QUEUE_INDEX_SEARCH_SINGLE, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_WEB, SYS_PRIORITY_BACKGROUND, 1},
		{DF_QUEUE_MAP_TILE, SYS_PRIORITY_NORMAL, DF_MAP_TILE_WORKERS},
		{DF_QUEUE_AGENT, SYS_PRIORITY_NORMAL, 1},
		{DF_QUEUE_FACES, SYS_PRIORITY_BULK, 1},
		{DF_QUEUE_FACES_WORK, SYS_PRIORITY_BULK, face_threads},
		{DF_QUEUE_FACES_OVERVIEW, SYS_PRIORITY_BACKGROUND, 1},
		{DF_QUEUE_LOCATION, SYS_PRIORITY_BACKGROUND, 1},
		{DF_QUEUE_MEDIA_PREVIEW, SYS_PRIORITY_INTERACTIVE, 1},
		{DF_QUEUE_CRASH_REPORTS, SYS_PRIORITY_BACKGROUND, 1},
	};

	for (size_t i = 0; i < sizeof(strand_specs) / sizeof(strand_specs[0]); i++)
	{
		st = start_single_strand(strand_specs[i].queue, strand_specs[i].priority, strand_specs[i].concurrency);
		if (st != DD_OK)
		{
			df_async_stop();
			return st;
		}
	}

	st = db_worker_start(&state.db_worker, DF_QUEUE_DATABASE, "database", error);
	if (st != DD_OK)
	{
		df_async_stop();
		return st;
	}

	st = db_worker_start(&state.tile_db_worker, DF_QUEUE_TILE_DB, "map tile database", error);
	if (st != DD_OK)
	{
		df_async_stop();
		return st;
	}

	sys_mutex_lock_exclusive(&state.pool_gate);
	state.started = true;
	sys_mutex_unlock_exclusive(&state.pool_gate);
	df_shared_set_ui_release_hooks(&shared_release_hooks);
	return DD_OK;
}

dd_status df_async_serve_database(df_queue queue, const df_async_database_hooks* hooks)
{
	df_db_worker* w = queue == DF_QUEUE_DATABASE  ? &state.db_worker
	                  : queue == DF_QUEUE_TILE_DB ? &state.tile_db_worker
	                                              : NULL;
	if (w == NULL || hooks == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	dd_status st = DD_CANCELLED;
	sys_mutex_lock_exclusive(&w->lock);
	if (w->started && !w->closed)
	{
		if (w->serving)
		{
			st = DD_EXISTS;
		}
		else
		{
			w->serving = true;
			w->hooks = hooks;
			/* Set under the lock, as db_worker_post does: db_worker_stop closes the worker under it first. */
			sys_event_set(&w->wake);
			st = DD_OK;
		}
	}
	sys_mutex_unlock_exclusive(&w->lock);
	return st;
}

const sys_cancel* df_async_web_cancel(void)
{
	return &state.web_cancel;
}

void df_async_stop_pool(void)
{
	sys_mutex_lock_exclusive(&state.pool_gate);
	sys_atomic_store_u32(&state.stopping_pool, 1);
	sys_mutex_unlock_exclusive(&state.pool_gate);
	sys_cancel_request(&state.web_cancel);

	if (state.scheduler != NULL)
	{
		sys_tasks_destroy(state.scheduler, df_alloc());
		state.scheduler = NULL;
	}
	df_face_search_trim_idle_workers();

	memset(&state.disk_scan_strand, 0, sizeof state.disk_scan_strand);
	memset(&state.index_compute_strand, 0, sizeof state.index_compute_strand);
	memset(state.single_strands, 0, sizeof state.single_strands);
	memset(state.queues, 0, sizeof state.queues);
}

void df_async_stop(void)
{
	sys_mutex_lock_exclusive(&state.pool_gate);
	sys_atomic_store_u32(&state.stopping, 1);
	sys_mutex_unlock_exclusive(&state.pool_gate);
	df_async_stop_pool();

	db_worker_stop(&state.db_worker);
	db_worker_stop(&state.tile_db_worker);

	/* No worker runs now: what their last releases handed to the UI thread is released here, and later releases run
	   where they are made. */
	df_shared_set_ui_release_hooks(NULL);
	(void)df_shared_release_deferred();

	sys_mutex_lock_exclusive(&state.pool_gate);
	state.started = false;
	sys_atomic_store_u32(&state.stopping, 0);
	sys_atomic_store_u32(&state.stopping_pool, 0);
	sys_atomic_store_u32(&state.web_cancel.requested, 0);
	sys_mutex_unlock_exclusive(&state.pool_gate);
}

df_queue_stats df_async_stats(df_queue queue)
{
	df_queue_stats out = {0, 0, 0};
	if (!is_valid_queue(queue))
	{
		return out;
	}

	sys_mutex_lock_shared(&state.stats_lock);
	out = state.stats[queue];
	sys_mutex_unlock_shared(&state.stats_lock);
	return out;
}

dd_string df_queue_name(df_queue queue)
{
	if (!is_valid_queue(queue))
	{
		return df_cs("unknown");
	}
	return queue_names[queue];
}

bool df_async_run_next(df_queue queue)
{
	if (!is_valid_queue(queue))
	{
		return false;
	}
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if (mode != DF_ASYNC_DEFERRED)
	{
		return false;
	}

	df_deferred_task item;
	if (!deferred_take_queued(queue, &item))
	{
		return false;
	}

	run_queue_task(item.queue, (void*)(uintptr_t)item.fn, deferred_payload(&item));
	return true;
}

size_t df_async_pending_ui_count(void)
{
	const df_async_mode mode = (df_async_mode)sys_atomic_load_u32(&state.mode);
	if (mode != DF_ASYNC_DEFERRED)
	{
		return 0;
	}

	size_t n = 0;
	sys_mutex_lock_shared(&state.deferred_lock);
	for (size_t i = 0; i < state.deferred_count; i++)
	{
		const size_t idx = (state.deferred_head + i) % DF_DEFERRED_CAP;
		if (state.deferred[idx].is_ui)
		{
			n += 1;
		}
	}
	sys_mutex_unlock_shared(&state.deferred_lock);
	return n;
}
