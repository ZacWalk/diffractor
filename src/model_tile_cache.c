// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite-backed store for downloaded map tiles. Owns map-tiles-cache.db, its schema,
// batched writes and the bounded prune that keeps the file from growing without limit.

#include "model_tile_cache.h"

#include "app_settings.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/strings.h"

#include <sqlite3.h>
#include <stdio.h>

enum
{
	/* One pass evicts at most this many rows so a prune cannot hold the tile thread for seconds. */
	TILE_PRUNE_BATCH_ROWS = 512,
	TILE_PRUNE_MAX_BATCHES = 8,
	TILE_VACUUM_BATCH_PAGES = 512
};

static const int64_t TILE_INTERVALS_PER_DAY = INT64_C(24) * 60 * 60 * 10000000;

static const char TILE_SCHEMA_SQL[] = "CREATE TABLE IF NOT EXISTS tiles ("
									  "id INTEGER PRIMARY KEY,"
									  "fetched INTEGER NOT NULL,"
									  "accessed INTEGER NOT NULL,"
									  "bytes BLOB NOT NULL);"
									  "CREATE INDEX IF NOT EXISTS idx_tiles_accessed ON tiles (accessed);";

static uint32_t fail_next_commit_flag;

/* Faults are logged and swallowed: a tile cache that misbehaves must cost a redraw, never the map.
   The index database keeps its own fault count, and nothing here is allowed to reach it. */
static void tile_db_error(sqlite3* db, dd_string sql)
{
	char msg[DF_MESSAGE_CAP];
	const char* errmsg = db != NULL ? sqlite3_errmsg(db) : "no database";
	snprintf(msg, sizeof msg, "Tile cache error: %s [%.*s]", errmsg != NULL ? errmsg : "", (int)sql.len,
	         sql.p != NULL ? (const char*)sql.p : "");
	df_log(df_cs("tile_db_error"), df_text_of(dd_view_u8_make((const uint8_t*)msg, sizeof msg)));
}

static bool tile_failure_allows_replacement(int32_t result)
{
	switch (result & 0xff)
	{
	case SQLITE_CORRUPT:
	case SQLITE_NOTADB:
	case SQLITE_FORMAT:
	case SQLITE_ERROR: return true;
	default: return false;
	}
}

static sqlite3_stmt* tile_stmt_prepare(sqlite3* db, dd_string sql)
{
	sqlite3_stmt* handle = NULL;
	if (sqlite3_prepare_v2(db, (const char*)sql.p, (int)sql.len, &handle, NULL) != SQLITE_OK)
	{
		tile_db_error(db, sql);
		return NULL;
	}
	return handle;
}

static void tile_stmt_release(sqlite3_stmt* handle, bool owned)
{
	if (handle == NULL)
	{
		return;
	}
	if (owned)
	{
		sqlite3_finalize(handle);
	}
	else
	{
		sqlite3_reset(handle);
		sqlite3_clear_bindings(handle);
	}
}

static void tile_stmt_bind_i64(sqlite3* db, sqlite3_stmt* handle, int32_t i, int64_t n)
{
	if (handle != NULL && sqlite3_bind_int64(handle, (int)i, n) != SQLITE_OK)
	{
		tile_db_error(db, df_cs("sqlite3_bind_int64"));
	}
}

static void tile_stmt_bind_blob(sqlite3* db, sqlite3_stmt* handle, int32_t i, dd_view_u8 data)
{
	if (handle != NULL && sqlite3_bind_blob(handle, (int)i, data.p, (int)data.len, SQLITE_STATIC) != SQLITE_OK)
	{
		tile_db_error(db, df_cs("sqlite3_bind_blob"));
	}
}

static bool tile_stmt_read(sqlite3* db, sqlite3_stmt* handle)
{
	if (handle == NULL)
	{
		return false;
	}
	const int result = sqlite3_step(handle);
	if (result == SQLITE_ROW)
	{
		return true;
	}
	if (result != SQLITE_DONE)
	{
		tile_db_error(db, df_cs("sqlite3_step"));
	}
	return false;
}

static void tile_stmt_exec(sqlite3* db, sqlite3_stmt* handle)
{
	while (tile_stmt_read(db, handle))
	{
	}
}

static const df_bytes* tile_stmt_blob(sqlite3_stmt* handle, int32_t i)
{
	if (handle == NULL)
	{
		return NULL;
	}
	const uint8_t* data = (const uint8_t*)sqlite3_column_blob(handle, (int)i);
	const int len = sqlite3_column_bytes(handle, (int)i);
	if (data == NULL || len <= 0)
	{
		return NULL;
	}
	return df_bytes_make(dd_view_u8_make(data, (size_t)len));
}

static int64_t tile_stmt_i64(sqlite3_stmt* handle, int32_t i)
{
	return handle == NULL ? 0 : sqlite3_column_int64(handle, (int)i);
}

static int32_t tile_exec(const df_tile_cache_db* self, const char* sql)
{
	const int result = sqlite3_exec(self->db, sql, NULL, NULL, NULL);
	if (result != SQLITE_OK)
	{
		tile_db_error(self->db, df_cs(sql));
	}
	return (int32_t)result;
}

static int64_t tile_pragma_value(const df_tile_cache_db* self, dd_string pragma)
{
	if (self->db == NULL)
	{
		return 0;
	}
	sqlite3_stmt* stmt = tile_stmt_prepare(self->db, pragma);
	const int64_t val = tile_stmt_read(self->db, stmt) ? tile_stmt_i64(stmt, 0) : 0;
	tile_stmt_release(stmt, true);
	return val;
}

static bool tile_commit_transaction(df_tile_cache_db* self)
{
	if (!self->in_transaction)
	{
		return true;
	}

	if (sys_atomic_exchange_u32(&fail_next_commit_flag, 0) != 0)
	{
		tile_db_error(self->db, df_cs("COMMIT fault injection"));
		if (sqlite3_get_autocommit(self->db) == 0)
		{
			tile_exec(self, "ROLLBACK");
		}
		self->in_transaction = false;
		return false;
	}

	const int32_t result = tile_exec(self, "COMMIT");
	if (result == SQLITE_OK)
	{
		self->in_transaction = false;
		return true;
	}

	if (sqlite3_get_autocommit(self->db) == 0)
	{
		tile_exec(self, "ROLLBACK");
	}
	self->in_transaction = false;
	return false;
}

static bool tile_prepare(df_tile_cache_db* self, sqlite3_stmt** handle, dd_string sql)
{
	sqlite3_stmt* prepared = NULL;
	if (sqlite3_prepare_v2(self->db, (const char*)sql.p, (int)sql.len, &prepared, NULL) != SQLITE_OK)
	{
		self->last_open_result = (int32_t)sqlite3_errcode(self->db);
		tile_db_error(self->db, sql);
		if (*handle != NULL)
		{
			sqlite3_finalize(*handle);
			*handle = NULL;
		}
		return false;
	}
	if (*handle != NULL)
	{
		sqlite3_finalize(*handle);
	}
	*handle = prepared;
	return true;
}

static bool tile_connect_and_prepare(df_tile_cache_db* self)
{
	self->last_open_result = SQLITE_OK;

	sqlite3* opened = NULL;
	const int open_result = sqlite3_open(self->path_buf, &opened);
	/* Held even where the open failed, which close still closes. */
	self->db = opened;

	if (open_result != SQLITE_OK)
	{
		self->last_open_result = self->db == NULL ? SQLITE_NOMEM : (int32_t)sqlite3_errcode(self->db);
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to open tile cache: %s",
		         self->db != NULL ? sqlite3_errmsg(self->db) : "out of memory");
		df_log(df_cs("tile_connect_and_prepare"), df_text_of(dd_view_u8_make((const uint8_t*)msg, sizeof msg)));
		return false;
	}

	sqlite3_busy_timeout(self->db, 1000);

	/* auto_vacuum only takes hold on a database that has no schema yet, and it is what lets a prune
	   hand pages back to the filesystem instead of leaving a file that only ever grows. */
	self->last_open_result = tile_exec(self, "PRAGMA auto_vacuum=INCREMENTAL;");
	if (self->last_open_result != SQLITE_OK)
	{
		return false;
	}

	(void)tile_exec(self, "PRAGMA journal_mode=WAL;");

	self->last_open_result = tile_exec(self, "PRAGMA cache_size=-2048; PRAGMA trusted_schema=OFF;");
	if (self->last_open_result != SQLITE_OK)
	{
		return false;
	}

	self->last_open_result = tile_exec(self, TILE_SCHEMA_SQL);
	if (self->last_open_result != SQLITE_OK)
	{
		return false;
	}

	self->last_open_result = tile_exec(self, "PRAGMA user_version=1;");
	if (self->last_open_result != SQLITE_OK)
	{
		return false;
	}

	return tile_prepare(self, &self->stmt_load, df_cs("SELECT bytes FROM tiles WHERE id = ?1")) &&
	       tile_prepare(self, &self->stmt_store,
	                    df_cs("INSERT INTO tiles (id, fetched, accessed, bytes) VALUES (?1, ?2, ?2, ?3) "
	                          "ON CONFLICT(id) DO UPDATE SET fetched = ?2, accessed = ?2, bytes = ?3")) &&
	       tile_prepare(self, &self->stmt_touch, df_cs("UPDATE tiles SET accessed = ?2 WHERE id = ?1"));
}

static bool tile_path_exists(dd_string path)
{
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK;
}

static void tile_delete_database_files(const df_tile_cache_db* self)
{
	if (!tile_path_exists(self->db_path))
	{
		return;
	}

	if (sys_path_delete(self->db_path, NULL) == DD_OK)
	{
		/* A leftover write-ahead log is replayed into whatever file appears next, which would restore
		   the very content that could not be read. */
		static const char* const suffixes[2] = {"-wal", "-shm"};
		for (int i = 0; i < 2; ++i)
		{
			char sibling_buf[DF_PATH_CAP];
			dd_slice_u8 slice = dd_slice_u8_make((uint8_t*)sibling_buf, sizeof sibling_buf);
			df_text_copy(slice, self->db_path);
			const dd_string sibling = df_text_append(slice, df_cs(suffixes[i]));
			if (tile_path_exists(sibling))
			{
				(void)sys_path_delete(sibling, NULL);
			}
		}
	}
}

static void tile_begin(df_tile_cache_db* self)
{
	if (self->db != NULL && !self->in_transaction)
	{
		self->in_transaction = tile_exec(self, "BEGIN TRANSACTION") == SQLITE_OK;
	}
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

dd_string df_resolve_tile_cache_db_path(dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char base_buf[DF_PATH_CAP];
	dd_string base = df_string_empty();
	if (df_app_cache_folder(dd_slice_of(base_buf, sizeof base_buf), &base) != DD_OK || base.len == 0)
	{
		/* Without the cache folder there is no store: a bare name would open one in whatever folder is current. */
		return df_string_empty();
	}

	if (!tile_path_exists(base))
	{
		(void)sys_dir_create(base, NULL); /* a folder that cannot be made fails the open, which says so */
	}

	dd_string sep = df_cs("/");
	for (size_t i = 0; i < base.len; ++i)
	{
		if (base.p[i] == '\\')
		{
			sep = df_cs("\\");
			break;
		}
	}

	df_text_copy(out, base);
	if (base.len > 0 && base.p[base.len - 1] != '/' && base.p[base.len - 1] != '\\')
	{
		df_text_append(out, sep);
	}
	return df_text_append(out, df_cs("map-tiles-cache.db"));
}

void df_tile_cache_db_init(df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_array_init(&self->touched, sizeof(int64_t));
}

bool df_tile_cache_db_is_db_thread(const df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	return self->db_thread_id == sys_thread_id();
}

bool df_tile_cache_db_is_open(const df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	return self->db != NULL;
}

dd_string df_tile_cache_db_path(const df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	return self->db_path;
}

void df_tile_cache_db_open(df_tile_cache_db* self, dd_string path)
{
	LD_CHECK(self != NULL);
	sqlite3_initialize();

	if (self->touched.stride == 0)
	{
		df_array_init(&self->touched, sizeof(int64_t));
	}

	self->db_thread_id = sys_thread_id();
	self->db_path = df_path_copy(dd_slice_u8_make((uint8_t*)self->path_buf, sizeof self->path_buf), path);

	if (tile_connect_and_prepare(self))
	{
		return;
	}

	/* Rebuildable tiles justify replacing bytes this build cannot use, but a transient prepare or
	   I/O failure is not evidence that the healthy cache should be deleted. */
	if (!tile_failure_allows_replacement(self->last_open_result))
	{
		df_tile_cache_db_close(self);
		df_log(df_cs("df_tile_cache_db_open"),
		       df_cs("Tile cache unavailable - map tiles will be fetched this session"));
		return;
	}

	df_tile_cache_db_close(self);
	tile_delete_database_files(self);

	if (tile_connect_and_prepare(self))
	{
		return;
	}

	df_tile_cache_db_close(self);
	df_log(df_cs("df_tile_cache_db_open"), df_cs("Tile cache unavailable - map tiles will be fetched each session"));
}

void df_tile_cache_db_close(df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	if (self->db == NULL)
	{
		df_array_free(&self->touched);
		return;
	}
	LD_CHECK(df_tile_cache_db_is_db_thread(self));

	df_tile_cache_db_flush(self);

	/* The statements go before the connection they were prepared on. */
	if (self->stmt_load != NULL)
	{
		sqlite3_finalize(self->stmt_load);
		self->stmt_load = NULL;
	}
	if (self->stmt_store != NULL)
	{
		sqlite3_finalize(self->stmt_store);
		self->stmt_store = NULL;
	}
	if (self->stmt_touch != NULL)
	{
		sqlite3_finalize(self->stmt_touch);
		self->stmt_touch = NULL;
	}
	if (sqlite3_close_v2(self->db) != SQLITE_OK)
	{
		tile_db_error(self->db, df_cs("sqlite3_close_v2"));
	}
	self->db = NULL;
	df_array_free(&self->touched);
	self->in_transaction = false;
}

const df_bytes* df_tile_cache_db_load(df_tile_cache_db* self, int64_t key)
{
	LD_CHECK(self != NULL);
	if (self->db == NULL)
	{
		return NULL;
	}
	LD_CHECK(df_tile_cache_db_is_db_thread(self));

	tile_stmt_bind_i64(self->db, self->stmt_load, 1, key);
	const df_bytes* result = tile_stmt_read(self->db, self->stmt_load) ? tile_stmt_blob(self->stmt_load, 0) : NULL;
	tile_stmt_release(self->stmt_load, false);

	if (result != NULL)
	{
		int64_t* slot = (int64_t*)df_array_push(&self->touched);
		if (slot != NULL)
		{
			*slot = key;
		}
	}

	return result;
}

void df_tile_cache_db_store(df_tile_cache_db* self, int64_t key, dd_view_u8 data)
{
	df_tile_cache_db_store_at(self, key, data, sys_utc_now());
}

void df_tile_cache_db_store_at(df_tile_cache_db* self, int64_t key, dd_view_u8 data, int64_t when)
{
	LD_CHECK(self != NULL);
	if (self->db == NULL || data.len == 0)
	{
		return;
	}
	LD_CHECK(df_tile_cache_db_is_db_thread(self));

	tile_begin(self);

	tile_stmt_bind_i64(self->db, self->stmt_store, 1, key);
	tile_stmt_bind_i64(self->db, self->stmt_store, 2, when);
	tile_stmt_bind_blob(self->db, self->stmt_store, 3, data);
	tile_stmt_exec(self->db, self->stmt_store);
	tile_stmt_release(self->stmt_store, false);

	++self->writes_since_prune;
}

void df_tile_cache_db_flush(df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	if (self->db == NULL)
	{
		return;
	}
	LD_CHECK(df_tile_cache_db_is_db_thread(self));

	if (self->touched.count > 0)
	{
		tile_begin(self);
		const int64_t now = sys_utc_now();

		for (size_t i = 0; i < self->touched.count; ++i)
		{
			const int64_t key = *(const int64_t*)df_array_at(&self->touched, i);
			tile_stmt_bind_i64(self->db, self->stmt_touch, 1, key);
			tile_stmt_bind_i64(self->db, self->stmt_touch, 2, now);
			tile_stmt_exec(self->db, self->stmt_touch);
			tile_stmt_release(self->stmt_touch, false);
		}

		df_array_clear(&self->touched);
	}

	if (!tile_commit_transaction(self))
	{
		return;
	}

	if (self->writes_since_prune >= DF_TILE_CACHE_PRUNE_WRITE_INTERVAL)
	{
		df_tile_cache_db_prune(self);
	}
}

void df_tile_cache_db_prune(df_tile_cache_db* self)
{
	df_tile_cache_db_prune_limits(self, DF_TILE_CACHE_MAX_UNUSED_DAYS, DF_TILE_CACHE_MAX_BYTES);
}

static int64_t tile_days_before(int64_t now, uint32_t count)
{
	const int64_t span = (int64_t)count * TILE_INTERVALS_PER_DAY;
	return now > span ? now - span : 0;
}

void df_tile_cache_db_prune_limits(df_tile_cache_db* self, uint32_t unused_days, int64_t max_size_bytes)
{
	LD_CHECK(self != NULL);
	if (self->db == NULL)
	{
		return;
	}
	LD_CHECK(df_tile_cache_db_is_db_thread(self));

	if (!tile_commit_transaction(self))
	{
		return;
	}

	const int64_t now = sys_utc_now();
	/* Everything fetched after this instant is inside the retention the tile policy asks for and is
	   off limits to both passes below, however large the cache has grown. */
	const int64_t protected_after = tile_days_before(now, DF_TILE_CACHE_MIN_RETENTION_DAYS);

	int32_t remaining_rows = TILE_PRUNE_BATCH_ROWS * TILE_PRUNE_MAX_BATCHES;

	{
		sqlite3_stmt* stmt = tile_stmt_prepare(
			self->db,
			df_cs(
				"DELETE FROM tiles WHERE id IN (SELECT id FROM tiles WHERE accessed < ?1 AND fetched < ?2 LIMIT ?3)"));
		tile_stmt_bind_i64(self->db, stmt, 1, tile_days_before(now, unused_days));
		tile_stmt_bind_i64(self->db, stmt, 2, protected_after);
		tile_stmt_bind_i64(self->db, stmt, 3, remaining_rows);
		tile_stmt_exec(self->db, stmt);
		tile_stmt_release(stmt, true);
		remaining_rows -= df_clamp_i32((int32_t)sqlite3_changes(self->db), 0, remaining_rows);
	}

	for (int32_t pass = 0;
	     pass < TILE_PRUNE_MAX_BATCHES && remaining_rows > 0 && df_tile_cache_db_used_bytes(self) > max_size_bytes;
	     ++pass)
	{
		const int32_t rows = df_min_i32(TILE_PRUNE_BATCH_ROWS, remaining_rows);
		sqlite3_stmt* stmt = tile_stmt_prepare(
			self->db,
			df_cs(
				"DELETE FROM tiles WHERE id IN (SELECT id FROM tiles WHERE fetched < ?1 ORDER BY accessed LIMIT ?2)"));
		tile_stmt_bind_i64(self->db, stmt, 1, protected_after);
		tile_stmt_bind_i64(self->db, stmt, 2, rows);
		tile_stmt_exec(self->db, stmt);
		tile_stmt_release(stmt, true);

		/* Nothing left to give: what remains is all inside the retention window. */
		const int32_t changed = (int32_t)sqlite3_changes(self->db);
		if (changed == 0)
		{
			break;
		}
		remaining_rows -= df_clamp_i32(changed, 0, remaining_rows);
	}

	char vacuum_sql[64];
	snprintf(vacuum_sql, sizeof vacuum_sql, "PRAGMA incremental_vacuum(%d);", (int)TILE_VACUUM_BATCH_PAGES);
	(void)tile_exec(self, vacuum_sql);
	self->writes_since_prune = remaining_rows == 0 ? DF_TILE_CACHE_PRUNE_WRITE_INTERVAL : 0;
}

int64_t df_tile_cache_db_count(const df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	if (self->db == NULL)
	{
		return 0;
	}
	sqlite3_stmt* stmt = tile_stmt_prepare(self->db, df_cs("SELECT count(*) FROM tiles"));
	const int64_t n = tile_stmt_read(self->db, stmt) ? tile_stmt_i64(stmt, 0) : 0;
	tile_stmt_release(stmt, true);
	return n;
}

/* Pages the content actually occupies. The free list is excluded because a prune only returns those
   pages at the incremental vacuum, and counting them would make each pass look like it achieved
   nothing. */
int64_t df_tile_cache_db_used_bytes(const df_tile_cache_db* self)
{
	LD_CHECK(self != NULL);
	const int64_t page_size = tile_pragma_value(self, df_cs("PRAGMA page_size"));
	const int64_t pages = tile_pragma_value(self, df_cs("PRAGMA page_count")) -
	                      tile_pragma_value(self, df_cs("PRAGMA freelist_count"));
	return pages > 0 ? pages * page_size : 0;
}

/* ---- Test seams ---------------------------------------------------------------------------------------------- */

bool df_tile_cache_failure_allows_replacement(int32_t sqlite_result)
{
	return tile_failure_allows_replacement(sqlite_result);
}

void df_tile_cache_fail_next_commit(void)
{
	sys_atomic_store_u32(&fail_next_commit_flag, 1);
}

bool df_tile_cache_wrapper_transaction_active(const df_tile_cache_db* db)
{
	LD_CHECK(db != NULL);
	return db->in_transaction;
}

bool df_tile_cache_sqlite_transaction_active(const df_tile_cache_db* db)
{
	LD_CHECK(db != NULL);
	return db->db != NULL && sqlite3_get_autocommit(db->db) == 0;
}

uint32_t df_tile_cache_writes_since_prune(const df_tile_cache_db* db)
{
	LD_CHECK(db != NULL);
	return db->writes_since_prune;
}
