// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite-backed store for downloaded map tiles. Keeps every tile in one
// map-tiles-cache.db rather than one file per tile, and prunes it by age and size.
// The connection is owned by the map-tile database thread; no other thread may touch it.

#ifndef DF_MODEL_TILE_CACHE_H
#define DF_MODEL_TILE_CACHE_H

#include "df_base.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;

enum
{
	/* The most tiles downloaded at once, and the map workers: twice as many, so a tile read from the store is
	   decoded while every download waits on the network. */
	DF_MAP_TILE_DOWNLOADS = 2,
	DF_MAP_TILE_WORKERS = DF_MAP_TILE_DOWNLOADS * 2,

	/* The OpenStreetMap tile usage policy requires clients to keep what they download; nothing
	   fetched inside this window is ever evicted, whatever the cache is costing. */
	DF_TILE_CACHE_MIN_RETENTION_DAYS = 7,
	DF_TILE_CACHE_MAX_UNUSED_DAYS = 30,
	DF_TILE_CACHE_PRUNE_WRITE_INTERVAL = 256
};

static const int64_t DF_TILE_CACHE_MAX_BYTES = (int64_t)256 * 1024 * 1024;

/* Packs a slippy-map tile address into the rowid the tile store is keyed by. Zoom never exceeds 18,
   so x and y stay below 2^20 and the whole address fits in a positive 64-bit integer - which makes
   the lookup a rowid seek and keeps the PNG in the table leaf. */
static inline int64_t df_map_tile_db_key(int32_t z, int32_t x, int32_t y)
{
	return ((int64_t)z << 40) | ((int64_t)x << 20) | (int64_t)y;
}

/* Where the tile database lives: the app cache-data folder, the same place the index database
   (diffractor-cache.db) is opened from, so both rebuildable caches sit together. Writes into out
   (at least DF_PATH_CAP bytes) and returns a view of it; empty when there is no cache folder. */
dd_string df_resolve_tile_cache_db_path(dd_slice_u8 out);

/* SQLite tile cache instance. Owned by the DF_QUEUE_TILE_DB thread once opened. */
typedef struct df_tile_cache_db
{
	char path_buf[DF_PATH_CAP];
	dd_string db_path;
	uint64_t db_thread_id;
	sqlite3* db;

	sqlite3_stmt* stmt_load;
	sqlite3_stmt* stmt_store;
	sqlite3_stmt* stmt_touch;
	int32_t last_open_result;

	/* Reads are the common case and must not each cost a commit, so the accessed stamps they earn
	   are collected here and written with the batch the worker thread is already draining. */
	df_array touched; /* int64_t keys */

	bool in_transaction;
	uint32_t writes_since_prune;
} df_tile_cache_db;

/* Initializes a zeroed or uninitialized tile cache struct. Does not open any file. */
void df_tile_cache_db_init(df_tile_cache_db* self);

/* Whether the calling thread is the thread that opened self. */
bool df_tile_cache_db_is_db_thread(const df_tile_cache_db* self);

/* Whether the SQLite connection is currently open. */
bool df_tile_cache_db_is_open(const df_tile_cache_db* self);

/* The path passed to df_tile_cache_db_open. Valid as long as self lives. */
dd_string df_tile_cache_db_path(const df_tile_cache_db* self);

/* Opens, or replaces and reopens a file this build cannot use. A cache that cannot be opened at
   all leaves every call below a no-op, so the map falls back to fetching each session.
   Must be called on the DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_open(df_tile_cache_db* self, dd_string path);

/* Flushes pending writes/touches, finalizes statements, closes the connection and frees touched keys.
   Must be called on the DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_close(df_tile_cache_db* self);

/* Returns the cached tile bytes as a retained df_bytes block (caller releases with df_bytes_release),
   or NULL when absent or not open. A hit stamps the tile as used. DF_QUEUE_TILE_DB thread. */
const df_bytes* df_tile_cache_db_load(df_tile_cache_db* self, int64_t key);

/* Stores tile bytes with the current UTC timestamp. DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_store(df_tile_cache_db* self, int64_t key, dd_view_u8 data);

/* Stores tile bytes with an explicit UTC timestamp (100ns intervals since 1601). DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_store_at(df_tile_cache_db* self, int64_t key, dd_view_u8 data, int64_t when);

/* Commits the batch the worker just drained and runs a prune when writes have earned one.
   DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_flush(df_tile_cache_db* self);

/* Prunes with default limits (DF_TILE_CACHE_MAX_UNUSED_DAYS, DF_TILE_CACHE_MAX_BYTES).
   DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_prune(df_tile_cache_db* self);

/* Prunes tiles older than unused_days or exceeding max_size_bytes, respecting min retention.
   DF_QUEUE_TILE_DB thread. */
void df_tile_cache_db_prune_limits(df_tile_cache_db* self, uint32_t unused_days, int64_t max_size_bytes);

/* Number of tiles in the cache. DF_QUEUE_TILE_DB thread. */
int64_t df_tile_cache_db_count(const df_tile_cache_db* self);

/* Bytes occupied by content pages (excluding freelist). DF_QUEUE_TILE_DB thread. */
int64_t df_tile_cache_db_used_bytes(const df_tile_cache_db* self);

/* ---- Test seams ---------------------------------------------------------------------------------------------- */

bool df_tile_cache_failure_allows_replacement(int32_t sqlite_result);
void df_tile_cache_fail_next_commit(void);
bool df_tile_cache_wrapper_transaction_active(const df_tile_cache_db* db);
bool df_tile_cache_sqlite_transaction_active(const df_tile_cache_db* db);
uint32_t df_tile_cache_writes_since_prune(const df_tile_cache_db* db);

#ifdef __cplusplus
}
#endif

#endif
