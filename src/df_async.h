// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: work off the UI thread and back to it - what C++'s async_strategy and async_queue were. A task is a function
// and a payload of at most DF_TASK_PAYLOAD bytes, copied at the post, so a post allocates nothing: pass keys, numbers
// and interned strings, and a heap block through an owned post, which gives the block to its task and releases it when
// the task will not run. Each queue is served in order by a strand of libdesktop's scheduler (sys/tasks.h) - the
// database's and the tile database's by a thread of their own, which owns their SQLite connections - as app_workers.c
// configures them from the C++'s app_workers.cpp. df_ui_post brings a result back to the UI thread. Tests run tasks
// inline or deferred. Implemented in app_workers.c.

#ifndef DF_ASYNC_H
#define DF_ASYNC_H

#include "df_base.h"

/* The queues: C++'s async_queue, and the four it served through queue_location, queue_database, queue_tile_db and
   queue_media_preview. */
typedef enum df_queue
{
	DF_QUEUE_CRC,
	DF_QUEUE_SCAN_FOLDER,
	DF_QUEUE_SCAN_MODIFIED_ITEMS,
	DF_QUEUE_SCAN_DISPLAYED_ITEMS,
	/* Decodes, scales and encodes the stills scan_displayed_items has read, on several threads. */
	DF_QUEUE_THUMBNAIL_DECODE,
	/* Decodes the thumbnails items hold into the pictures they are drawn from, on several threads. */
	DF_QUEUE_THUMBNAIL_STAGE,
	DF_QUEUE_WORK,
	DF_QUEUE_AUTO_COMPLETE,
	DF_QUEUE_CLOUD,
	DF_QUEUE_LOAD,
	DF_QUEUE_LOAD_RAW,
	DF_QUEUE_RENDER,
	DF_QUEUE_RENDER_DISPLAY,
	DF_QUEUE_QUERY,
	DF_QUEUE_SIDEBAR,
	DF_QUEUE_INDEX,
	DF_QUEUE_INDEX_PREDICTIONS_SINGLE,
	DF_QUEUE_INDEX_SUMMARY_SINGLE,
	DF_QUEUE_INDEX_PRESENCE_SINGLE,
	/* Reads the collection into the search index: its own strand, so a build never waits behind indexing. */
	DF_QUEUE_INDEX_SEARCH_SINGLE,
	DF_QUEUE_WEB,
	DF_QUEUE_MAP_TILE,
	/* An agent's long work - a Movie render, the duplicate report, the documentation. */
	DF_QUEUE_AGENT,
	/* Face search's scan, the decoding and embedding it hands on, and the overview of people. */
	DF_QUEUE_FACES,
	DF_QUEUE_FACES_WORK,
	DF_QUEUE_FACES_OVERVIEW,
	/* C++'s queue_location: the location cache's work. */
	DF_QUEUE_LOCATION,
	/* C++'s queue_database: a thread of its own, which opens, uses and closes the index's and the face book's SQLite
	   connections. A task here may call model_db.h's functions on the connection. */
	DF_QUEUE_DATABASE,
	/* C++'s queue_tile_db: a thread of its own, owning map-tiles-cache.db's connection. */
	DF_QUEUE_TILE_DB,
	/* C++'s queue_media_preview: the media preview's decoding. */
	DF_QUEUE_MEDIA_PREVIEW,
	/* Sends crash reports: its own strand, so a slow upload never holds up an update check. */
	DF_QUEUE_CRASH_REPORTS
} df_queue;

enum
{
	DF_QUEUE_COUNT = 31,
	/* The bytes a task's payload holds, copied at the post: sys's SYS_TASK_PAYLOAD. */
	DF_TASK_PAYLOAD = 48
};

/* A task sees the posted bytes for the duration of the call. Copy them into a typed local with memcpy before
   reading fields or pointers: neither a task nor its discard callback is promised aligned storage. */
typedef void df_task_fn(dd_view_u8 payload);
typedef void df_task_discard_fn(void* ctx, dd_view_u8 payload);

/* A task that takes a block: it frees the block, or hands it on, before it returns. */
typedef void df_block_task_fn(void* block);

/* Frees a block whose task will not run, and undoes whatever its post set up - a hold, a counter, a batch - so a
   dropped task leaves nothing behind that its run would have settled. It runs on whichever thread finds that out - the
   poster's for a refusal - so it must be safe on any thread. It may make a plain df_ui_post whose payload owns nothing
   (to wake the UI thread), but never an owned post, so a release cannot start a chain of them. */
typedef void df_block_release_fn(void* block);

/* The bytes of x as a payload, refusing to compile when x is longer than DF_TASK_PAYLOAD: every post names its payload
   this way, so a message that outgrows the payload fails the build rather than every post at run time. */
#define DF_PAYLOAD(x) dd_view_of(&(x), sizeof(x) + 0u * sizeof(char[sizeof(x) <= DF_TASK_PAYLOAD ? 1 : -1]))

/* Runs fn(payload) on queue's strand, after what was posted there before. payload is at most DF_TASK_PAYLOAD bytes,
   copied now. DD_INVALID_ARGUMENT for a longer payload or a null fn; DD_LIMIT when the queue is full; DD_CANCELLED once
   df_async_stop has begun (the task does not run: a block it was to take is still the caller's). Any thread.
   The single-request queues (DF_QUEUE_LOAD_RAW, the four DF_QUEUE_INDEX_*_SINGLE and DF_QUEUE_AUTO_COMPLETE) drop
   what waits there: a payload posted to them owns nothing, and a block goes through
   df_async_post_latest instead. A heap block goes through df_async_post_owned. */
dd_status df_async_post(df_queue queue, df_task_fn* fn, dd_view_u8 payload);

/* Like df_async_post on a non-replacing queue. An accepted task that will not run invokes discard instead, with the
   copied payload, on any thread. Ignore ctx; do not wait for queue progress or stop a worker from discard.
   A refusal leaves cleanup to the caller. */
dd_status df_async_post_with_discard(df_queue queue, df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard);

/* Runs fn(block) on queue's strand and gives it the block: whatever the answer, block is no longer the caller's, and
   the caller does not touch it after the call - what a refusal needs, it reads first. When the task will not run,
   release(block) runs instead: on this thread before the call returns when the post is refused, or on the thread
   that discards the accepted task. The answers are df_async_post's, and DD_INVALID_ARGUMENT for a null fn, block
   or release, or a single-request queue (which takes df_async_post_latest). Any thread. */
dd_status df_async_post_owned(df_queue queue, df_block_task_fn* fn, void* block, df_block_release_fn* release);

/* Drops what waits on queue, then posts fn(payload) to run no sooner than delay_ms from now unless a newer
   df_async_post_after on the same queue replaces it: C++'s queue_async_after, for the coalescing queues. A dropped
   task never runs, so its payload owns nothing. */
dd_status df_async_post_after(df_queue queue, uint32_t delay_ms, df_task_fn* fn, dd_view_u8 payload);

/* The newest request's block for a queue that keeps only the newest request, where a dropped task cannot free what it
   carried. df_async_post_latest leaves the block here, releasing the one an older post left waiting, and posts a task;
   the task takes the block with df_latest_take, and returns when it finds none, because an older task, still waiting
   when the newer post came, already ran the newest request. Zero is empty. */
typedef struct df_latest
{
	uintptr_t block; /* atomic */
} df_latest;

/* Takes block - whatever the answer, it is the slot's to run or release - and posts fn(payload) to queue to take it,
   releasing on this thread the older block it replaces. When the post fails the block is released, unless a task
   already took it. Any thread. */
dd_status df_async_post_latest(df_queue queue, df_latest* latest, void* block, df_block_release_fn* release,
                               df_task_fn* fn, dd_view_u8 payload);

/* The block waiting in latest, now the caller's; NULL when none waits. */
void* df_latest_take(df_latest* latest);

/* Releases the block waiting in latest, if one does: for its owner's teardown, once nothing will take it. */
void df_latest_clear(df_latest* latest, df_block_release_fn* release);

/* The tasks waiting on queue, not counting the one running. */
size_t df_async_waiting(df_queue queue);

/* Runs fn(payload) on the UI thread, from the loop, after the callback that is running returns: C++'s queue_ui. The
   payload is at most DF_TASK_PAYLOAD bytes, copied now. On the UI thread with no run going (a test), it runs at the next
   df_async_drain. Any thread. When it fails the result is dropped: DD_NOT_FOUND when the main window is not open to
   receive it and no test mode is set, DD_LIMIT or DD_NO_MEMORY when the window's mailbox cannot take more. A block the
   payload carried is then the caller's to free, and state the UI completion would have reset - a pending flag, a
   count - is the caller's to settle. A heap block goes through df_ui_post_owned. */
dd_status df_ui_post(df_task_fn* fn, dd_view_u8 payload);

/* Like df_ui_post, for a payload that carries what a dropped post must release - a heap result, a retained
   reference. An accepted post that will not run - a deferred one a test's mode change drops, or one the main window's
   mailbox never handed over - invokes discard instead, with the copied payload, on whichever thread drops it: it
   releases what the payload carries without touching views or UI state. A refusal leaves cleanup to the caller, as
   df_ui_post's does; DD_INVALID_ARGUMENT for a null discard. Any thread. */
dd_status df_ui_post_with_discard(df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard);

/* Runs fn(block) on the UI thread and gives it the block, as df_async_post_owned does: when the post fails,
   release(block) runs on this thread before the call returns, and state the completion would have settled is still the
   caller's to settle. A deferred post a test's mode change drops is released, and so is one the main window's mailbox
   accepted but never handed over, on the loop's thread. The answers are df_ui_post's, and DD_INVALID_ARGUMENT for a null fn,
   block or release. Any thread. */
dd_status df_ui_post_owned(df_block_task_fn* fn, void* block, df_block_release_fn* release);

/* A completion the UI thread must hear - the result of something the user asked for, or a block handed back to its
   owner - where a refused post would strand whatever waits for it. The parcel is part of the block it delivers, which
   its function recovers from the parcel's address, so posting one allocates nothing and cannot fail. */
typedef struct df_ui_parcel df_ui_parcel;
typedef void df_ui_parcel_fn(df_ui_parcel* parcel);
struct df_ui_parcel
{
	df_ui_parcel_fn* fn;
	df_ui_parcel* parked_next; /* while it waits for df_ui_deliver_parked */
};

/* Runs fn(parcel) on the UI thread, exactly once: posted as df_ui_post posts, or, when the main window's mailbox
   refuses it - full, out of memory, or no window yet - parked for df_ui_deliver_parked, which the frame's tick calls.
   From the call on, the parcel and its block are fn's, and the parcel is not posted again before fn has begun. A parked
   parcel can arrive after posts made later, so fn checks that what it completes is still wanted, as any post's task
   does. A test mode's change parks a deferred parcel it drops, and the mailbox parks one it accepted but never handed
   over. What is still parked when the main window closes is not
   run: the process is ending. Any thread. */
void df_ui_post_parcel(df_ui_parcel* parcel, df_ui_parcel_fn* fn);

/* Runs the parcels parked when it is called, oldest first; one parked while they run waits for the next call. Answers
   how many ran. The frame's tick calls it, and so do df_async_drain and df_async_drain_ui. UI thread. */
size_t df_ui_deliver_parked(void);

/* How a UI post reaches the UI thread: df_ui_post hands libdesktop's mailbox (pf_post) a post of token
   DF_POST_TOKEN_CALL - its payload the function and the caller's bytes - for the mailbox view, which app.c names when
   its main window opens (and clears, with null, when the window closes). That view's callback passes every
   UI_EV_POSTED of that token to df_async_deliver, which runs the function. */
enum
{
	DF_POST_TOKEN_CALL = 0x44465543
};

struct ui_view;
void df_async_set_mailbox(struct ui_view* view);
void df_async_deliver(dd_view_u8 posted_payload);

/* Whether the calling thread is the UI thread: the one that runs the loop (pf_is_ui_thread), or in a test the one that
   called df_async_set_mode. */
bool df_is_ui_thread(void);

/* The window's texture table where the calling thread may change it: on the UI thread while the window runs. Null
   elsewhere - before the run, after it, in a headless test, and on a worker - where a texture's owner forgets its ref
   instead, and the table, which owns every texture put in it, gives the texture back when it is destroyed. */
struct draw_textures;
struct draw_textures* df_ui_textures(void);

/* How tasks run. THREADS is the application's. A test chooses INLINE - df_async_post runs the task at once on the
   caller's thread, df_ui_post likewise - or DEFERRED - both queue it until df_async_drain. */
typedef enum df_async_mode
{
	DF_ASYNC_THREADS,
	DF_ASYNC_INLINE,
	DF_ASYNC_DEFERRED
} df_async_mode;

/* Sets the mode; the calling thread becomes the UI thread for df_is_ui_thread while it is INLINE or DEFERRED. Any mode
   but DEFERRED drops what waits deferred, releasing the blocks owned posts gave their tasks and parking the parcels. */
void df_async_set_mode(df_async_mode mode);
df_async_mode df_async_mode_now(void);

/* The database the database queue's tasks run against in a test mode, which df_app_database answers while it is set.
   With none, INLINE and DEFERRED drop those tasks, as the C++ tests' async strategies did; NULL clears it. */
struct df_database;
void df_async_set_test_database(struct df_database* db);
struct df_database* df_async_test_database(void);

struct df_tile_cache_db;
void df_async_set_test_tile_db(struct df_tile_cache_db* db);
struct df_tile_cache_db* df_async_test_tile_db(void);

/* In INLINE mode, defers posts to a specific queue (e.g. DF_QUEUE_FACES) so they wait until df_async_drain. */
void df_async_defer_queue_for_tests(df_queue queue, bool defer);

/* In INLINE and DEFERRED modes, refuses posts to a queue with DD_LIMIT, as a full ring does, so a test can see what a
   refused post leaves behind; df_async_set_mode clears every refusal. */
void df_async_refuse_queue_for_tests(df_queue queue, bool refuse);

/* Likewise refuses UI posts, as a full mailbox does. */
void df_async_refuse_ui_for_tests(bool refuse);

/* In DEFERRED mode, runs what waits - queues' tasks and UI posts, in the order posted, including what they post - until
   none is left or max have run, then the parked parcels; answers how many ran. df_async_drain_ui runs the UI posts
   alone, then the parked parcels. In THREADS mode, on the UI thread, both run the UI posts waiting and the parked
   parcels. Tests and the agent's waits call them. */
size_t df_async_drain(size_t max);
size_t df_async_drain_ui(size_t max);

/* Starts the scheduler, the strands and the database threads, as app_workers.cpp configured them. Called once by app.c
   before anything posts. The database threads take posts at once but run nothing until df_async_serve_database. */
dd_status df_async_start(dd_error* error);

/* What a database thread does around its tasks, as C++'s worker options did: starting once, before its first task -
   where the thread opens its connection; after_batch after each run of the tasks that were waiting when it began,
   which is where a write queued by any thread is made; stopping once, after its last task, where the connection is
   flushed and closed. Each runs on the database thread; any may be null. */
typedef struct df_async_database_hooks
{
	void (*starting)(void);
	void (*after_batch)(void);
	void (*stopping)(void);
} df_async_database_hooks;

/* Lets DF_QUEUE_DATABASE's or DF_QUEUE_TILE_DB's thread run: hooks->starting first, then what was posted before and
   after. Until then its posts wait, up to the queue's capacity, so no task runs before the connection it uses has been
   opened. hooks must outlive df_async_stop. DD_INVALID_ARGUMENT for another queue, DD_EXISTS once served, DD_CANCELLED
   when the thread is not running or is stopping. Any thread. */
dd_status df_async_serve_database(df_queue queue, const df_async_database_hooks* hooks);

struct sys_cancel;

/* Requested once df_async_stop_pool begins and clear again after df_async_stop: a web request nobody waits for takes it
   as its cancel, so closing does not wait for the server. Any thread. */
const struct sys_cancel* df_async_web_cancel(void);

/* Stops the scheduler pool and face workers while keeping the database threads alive, so what the pool's last tasks
   posted to them is still run. UI thread. */
void df_async_stop_pool(void);

/* Stops everything df_async_start started: no new posts are taken, what waits is dropped, what runs is waited for, and
   each database thread that was served runs its stopping hook, which closes its connection. A database thread never
   served drops what waits and runs no hook. Then the last releases of shared blocks that workers handed to the UI
   thread (df_shared_set_ui_release_hooks) are run, and later ones run where they are made. Called once by app.c's
   stop, on the UI thread. */
void df_async_stop(void);

/* How long each queue's tasks have taken, for the performance summary (app_perf.h). */
typedef struct df_queue_stats
{
	uint64_t tasks;
	uint64_t total_ns;
	uint64_t max_ns;
} df_queue_stats;

df_queue_stats df_async_stats(df_queue queue);

/* The queue's name as C++'s async_queue spelled it ("scan_displayed_items"), for logs and the performance summary. */
dd_string df_queue_name(df_queue queue);

/* In DEFERRED mode, runs the next waiting task on queue (ignoring UI posts and other queues) and returns true, or
   returns false if none is waiting or not in DEFERRED mode. */
bool df_async_run_next(df_queue queue);

/* In DEFERRED mode, returns the number of waiting UI posts. */
size_t df_async_pending_ui_count(void);

#endif
