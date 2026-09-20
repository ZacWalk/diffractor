// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Common interfaces and abstract types. Defines shared enums, process-wide counters,
// locked handoff queues, metadata rows, status sinks, and small helpers shared across modules.

#ifndef DF_UTIL_INTERFACES_H
#define DF_UTIL_INTERFACES_H

#include "df_base.h"
#include "libdesktop/sys/sync.h"

/* ---- Process-wide atomic counters and flags ------------------------------------------------------------------ */

uint32_t df_file_handles_detached_inc(void);
uint32_t df_file_handles_detached_dec(void);
uint32_t df_file_handles_detached_read(void);

uint32_t df_jobs_running_inc(void);
uint32_t df_jobs_running_dec(void);
uint32_t df_jobs_running_read(void);

uint32_t df_loading_media_inc(void);
uint32_t df_loading_media_dec(void);
uint32_t df_loading_media_read(void);

/* Counts in loading_media while a hold is kept: taken when work is queued, released when the result
   reaches the UI thread or is dropped. */
void df_loading_media_hold(void);
void df_loading_media_release(void);

uint32_t df_dragging_items_inc(void);
uint32_t df_dragging_items_dec(void);
uint32_t df_dragging_items_read(void);

uint32_t df_handling_crash_inc(void);
uint32_t df_handling_crash_dec(void);
uint32_t df_handling_crash_read(void);

/* The type of the file last loaded - the first bytes of its extension that fit a word, not cut in the middle of a
   character - for a crash's log. get writes ".jpg" into out, or nothing before the first load. Any thread, and a crash
   handler. */
dd_string df_last_loaded_type_get(dd_slice_u8 out);
void df_last_loaded_type_set(dd_string path);

/* Whether work on the user's behalf may reach the network: an update check, a crash report, a map's tiles.
   An agent session clears it unless it was started with -mcp-allow:network. Any thread. */
bool df_network_allowed(void);
void df_set_network_allowed(bool allowed);

/* ---- Handoff queue ------------------------------------------------------------------------------------------- */

/* What threads hand to one that takes it all at once - the database's writes, the face book's, the window's
   callbacks. push answers whether the queue was empty, so a producer wakes its consumer once for a run of values
   rather than once a value. */
typedef struct df_handoff_queue
{
	sys_mutex lock;
	df_array values;
} df_handoff_queue;

void df_handoff_queue_init(df_handoff_queue* q, size_t stride);
void df_handoff_queue_free(df_handoff_queue* q);

/* Appends one record of q->values.stride bytes. Sets *was_empty (if non-NULL) to whether the queue was empty
   before the push. */
dd_status df_handoff_queue_push(df_handoff_queue* q, const void* value, bool* was_empty);

/* Appends records.len / stride records under one lock. Sets *was_empty (if non-NULL) to whether the queue was
   empty before and non-empty after. */
dd_status df_handoff_queue_push_all(df_handoff_queue* q, dd_view_u8 records, bool* was_empty);

/* Moves every waiting record into *out (which must be initialized with the same stride and empty). The caller
   processes and frees *out outside the lock. */
void df_handoff_queue_take_all(df_handoff_queue* q, df_array* out);

/* ---- Folder move path helper --------------------------------------------------------------------------------- */

typedef struct df_folder_move
{
	dd_string from;
	dd_string to;
} df_folder_move;

typedef struct df_folder_move_view
{
	const df_folder_move* p;
	size_t len;
} df_folder_move_view;

/* Where a path is once folders have moved: beneath one of them, by the platform's rule for when two paths name
   one place, it moves with the first that holds it and writes the new path into out (setting *moved); otherwise
   returns false. */
bool df_moved_with_folder(dd_string path, df_folder_move_view moves, dd_slice_u8 out, dd_string* moved);

/* ---- Shared enums -------------------------------------------------------------------------------------------- */

typedef enum df_command_group
{
	DF_CMD_GROUP_NONE = 0,
	DF_CMD_GROUP_NAVIGATION,
	DF_CMD_GROUP_SELECTION,
	DF_CMD_GROUP_OPEN,
	DF_CMD_GROUP_TOOLS,
	DF_CMD_GROUP_RATE_FLAG,
	DF_CMD_GROUP_OPTIONS,
	DF_CMD_GROUP_MEDIA_PLAYBACK,
	DF_CMD_GROUP_HELP,
	DF_CMD_GROUP_FILE_MANAGEMENT,
	DF_CMD_GROUP_GROUP_BY,
	DF_CMD_GROUP_SORT_BY,
	DF_CMD_GROUP_EDIT_ITEM
} df_command_group;

typedef enum df_view_type
{
	DF_VIEW_TYPE_NONE = 0,
	DF_VIEW_TYPE_ITEMS,
	DF_VIEW_TYPE_MEDIA,
	DF_VIEW_TYPE_EDIT,
	DF_VIEW_TYPE_MOVIE,
	DF_VIEW_TYPE_RENAME,
	DF_VIEW_TYPE_BATCH,
	DF_VIEW_TYPE_IMPORT,
	DF_VIEW_TYPE_SYNC,
	DF_VIEW_TYPE_LOCATE,
	DF_VIEW_TYPE_TAGS,
	DF_VIEW_TYPE_EXPLORE,
	DF_VIEW_TYPE_FACES,
	DF_VIEW_TYPE_OPTIONS
} df_view_type;

typedef enum df_repeat_mode
{
	DF_REPEAT_NONE = 0,
	DF_REPEAT_ALL,
	DF_REPEAT_ONE
} df_repeat_mode;

static inline bool df_is_valid_repeat_mode(uint32_t value)
{
	return value <= (uint32_t)DF_REPEAT_ONE;
}

typedef enum df_playback_advance
{
	DF_PLAYBACK_NONE = 0,
	DF_PLAYBACK_STOP,
	DF_PLAYBACK_HOLD,
	DF_PLAYBACK_ADVANCE
} df_playback_advance;

typedef struct df_playback_tick
{
	bool is_slideshow;
	bool is_photo;
	bool is_av;
	bool media_ended;
	bool photo_delay_elapsed;
	bool can_next;
	bool has_next;
	bool next_is_current;
	bool has_wrapped_next;
	bool wrapped_is_current;
	df_repeat_mode repeat;
	bool auto_advance;
} df_playback_tick;

df_playback_advance df_calc_playback_advance(const df_playback_tick* t);

typedef enum df_collision_policy
{
	DF_COLLISION_BLOCK_RUN = 0,
	DF_COLLISION_SKIP,
	DF_COLLISION_REPLACE,
	DF_COLLISION_AUTO_RENAME
} df_collision_policy;

typedef enum df_item_status
{
	DF_ITEM_SUCCESS = 0,
	DF_ITEM_FAIL,
	DF_ITEM_IGNORE,
	DF_ITEM_CANCEL
} df_item_status;

enum
{
	DF_THUMBNAIL_QUALITY = 85,
	DF_THUMBNAIL_WEBP_QUALITY = 80
};

/* ---- Metadata key-value rows --------------------------------------------------------------------------------- */

typedef enum df_metadata_detail_kind
{
	DF_META_DETAIL_NONE = 0,
	DF_META_DETAIL_TEXT,
	DF_META_DETAIL_BINARY,
	DF_META_DETAIL_NUMERIC,
	DF_META_DETAIL_IMAGE
} df_metadata_detail_kind;

typedef struct df_metadata_kv
{
	dd_string key;
	dd_string value;
	dd_string shape;
	dd_string id;
	int32_t depth;
	bool container;
	bool open_by_default;
	bool prose;
	df_metadata_detail_kind detail_kind;
	union
	{
		dd_string text;
		struct
		{
			dd_view_u8 bytes;
			bool is_image;
		} binary;
		struct
		{
			dd_view_u16 values;
			int32_t columns;
		} numeric;
		const df_image* image; /* retained; released by df_metadata_kv_list_free */
	} detail;
} df_metadata_kv;

typedef struct df_metadata_kv_list
{
	df_array items; /* df_metadata_kv */
	dd_arena arena; /* owns copied strings and binary/numeric payloads */
} df_metadata_kv_list;

void df_metadata_kv_list_init(df_metadata_kv_list* list);
void df_metadata_kv_list_free(df_metadata_kv_list* list);
void df_metadata_kv_list_clear(df_metadata_kv_list* list);

/* Appends a copy of row, copying its strings and detail bytes/values into list->arena and retaining row->detail.image
   if DF_META_DETAIL_IMAGE. */
dd_status df_metadata_kv_list_add(df_metadata_kv_list* list, const df_metadata_kv* row);

/* ---- Status sink (replaces C++ status_i) --------------------------------------------------------------------- */

typedef struct df_status_sink
{
	void* ctx;
	void (*start_item)(void* ctx, dd_string name);
	void (*end_item)(void* ctx, dd_string name, df_item_status status);
	bool (*has_failures)(void* ctx);
	void (*abort)(void* ctx, dd_string error_message);
	void (*complete)(void* ctx, dd_string message);
	void (*show_errors)(void* ctx);
	void (*message)(void* ctx, dd_string message, int64_t pos, int64_t total);
	void (*show_message)(void* ctx, dd_string message);
	bool (*is_canceled)(void* ctx);
	void (*wait_for_complete)(void* ctx);
} df_status_sink;

/* What a batch reports to: the sink it calls, and the shared block that owns the sink's ctx - a command status - which
   the batch holds a reference to for as long as it runs, so its maker may let go as soon as the batch is started. hold
   may be null when ctx outlives the batch anyway (a test's recorder). A zeroed df_results reports nowhere. */
typedef struct df_results
{
	df_status_sink sink;
	const df_shared* hold;
} df_results;

/* A copy of results for a batch that outlives the call, its hold retained; a null results gives a zeroed copy. */
df_results df_results_retain(const df_results* results);

/* Gives back what df_results_retain took, and zeroes results. */
void df_results_release(df_results* results);

/* Calls results' complete, with no message, when it has one. Null is ignored. */
void df_results_complete(const df_results* results);

#endif
