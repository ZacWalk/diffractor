// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite database layer. Manages persistent storage of indexed file metadata,
// thumbnails, and application state using SQLite database.

#include "model_db.h"

#include "app_perf.h"
#include "app_resources.h"
#include "app_settings.h"
#include "av_tracker.h"
#include "crypto_sha.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "app.h"
#include "model_db_pack.h"
#include "model_faces_search.h"
#include "model_index.h"

#include <sqlite3.h>
#include <stdio.h>

/* ---- Constants and shared atomics ---------------------------------------------------------------------------- */

enum
{
	DF_DB_METADATA_VERSION = 9,
	DF_IMPORT_HISTORY_BUSY_MS = 10000,
	DF_FOLDER_THUMBNAIL_VISIT_BUDGET = 100,
	DF_FACE_DELETE_BATCH = 1000
};

/* Memory-mapped reads replace a syscall and a page copy with a page fault. 32-bit builds get none:
   their 2 GB address space is already the scarce resource next to decoded images. */
static const int64_t DF_DB_MMAP_SIZE = sizeof(void*) >= 8 ? (int64_t)(64u << 20) : 0;

static uint32_t g_db_fails = 0;
static uint32_t g_fail_next_journal_probe_step_result = 0; /* SQLITE_OK */

typedef struct df_metadata_change
{
	int32_t version;
	bool (*admits)(dd_string name);
} df_metadata_change;

static const df_metadata_change g_metadata_changes[6] = {
	{4, df_database_is_audio_or_video_metadata}, {5, df_database_is_audio_or_video_metadata},
	{6, df_database_is_audio_or_video_metadata}, {7, df_database_is_tracker_module},
	{8, df_database_is_picture_or_video},        {9, df_database_is_picture},
};

/* ---- SQLite helpers ------------------------------------------------------------------------------------------ */

static uint32_t current_days(void)
{
	const txt_date d = {(uint64_t)sys_utc_now()};
	return txt_date_to_days(d);
}

static void db_trace_error(sqlite3* db, dd_string sql)
{
	const int code = sqlite3_errcode(db);
	const char* errmsg = sqlite3_errmsg(db);
	char msg[DF_MESSAGE_CAP];
	snprintf(msg, sizeof msg, "Database error: %s [%.*s]", errmsg != NULL ? errmsg : "", (int)sql.len,
	         sql.p != NULL ? (const char*)sql.p : "");
	df_log(df_cs("db_trace_error"), df_cs(msg));

	/* Only count faults that say the database itself is unhealthy. Contention and cancellation
	   are normal under load, and counting them left has_errors() permanently true, which
	   recommends deleting a database that is perfectly good. */
	switch (code)
	{
	case SQLITE_BUSY:
	case SQLITE_LOCKED:
	case SQLITE_INTERRUPT:
	case SQLITE_CONSTRAINT: break;
	default: sys_atomic_add_u32(&g_db_fails, 1); break;
	}
}

static int db_exec(sqlite3* db, const char* sql)
{
	const int result = sqlite3_exec(db, sql, NULL, NULL, NULL);
	if (result != SQLITE_OK)
	{
		db_trace_error(db, df_cs(sql));
	}
	return result;
}

static void db_close_connection(sqlite3** db)
{
	if (*db != NULL)
	{
		if (sqlite3_close_v2(*db) != SQLITE_OK)
		{
			db_trace_error(*db, df_cs("sqlite3_close_v2"));
		}
		*db = NULL;
	}
}

static sqlite3_stmt* stmt_prepare(sqlite3* db, dd_string sql)
{
	sqlite3_stmt* handle = NULL;
	const int ret = sqlite3_prepare_v2(db, sql.p != NULL ? (const char*)sql.p : "", (int)sql.len, &handle, NULL);
	if (ret != SQLITE_OK)
	{
		if (handle != NULL)
		{
			sqlite3_finalize(handle);
			handle = NULL;
		}
		db_trace_error(db, df_cs("sqlite3_prepare_v2"));
	}
	return handle;
}

static void stmt_finalize(sqlite3* db, sqlite3_stmt** handle)
{
	if (*handle != NULL)
	{
		const int ret = sqlite3_finalize(*handle);
		*handle = NULL;
		if (ret != SQLITE_OK)
		{
			db_trace_error(db, df_cs("sqlite3_finalize"));
		}
	}
}

static void stmt_bind_str(sqlite3* db, sqlite3_stmt* handle, int i, dd_string v)
{
	if (handle == NULL)
	{
		return;
	}
	const char* ptr = v.p != NULL ? (const char*)v.p : "";
	const int ret = sqlite3_bind_text(handle, i, ptr, (int)v.len, SQLITE_STATIC);
	if (ret != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_bind_text"));
	}
}

static void stmt_bind_i32(sqlite3* db, sqlite3_stmt* handle, int i, int32_t n)
{
	if (handle == NULL)
	{
		return;
	}
	const int ret = sqlite3_bind_int(handle, i, n);
	if (ret != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_bind_int"));
	}
}

static void stmt_bind_u32(sqlite3* db, sqlite3_stmt* handle, int i, uint32_t n)
{
	if (handle == NULL)
	{
		return;
	}
	if (n > (uint32_t)INT32_MAX)
	{
		db_trace_error(db, df_cs("sqlite3_bind_int overflow"));
		return;
	}
	const int ret = sqlite3_bind_int(handle, i, (int)n);
	if (ret != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_bind_int"));
	}
}

static void stmt_bind_i64(sqlite3* db, sqlite3_stmt* handle, int i, int64_t n)
{
	if (handle == NULL)
	{
		return;
	}
	const int ret = sqlite3_bind_int64(handle, i, (sqlite3_int64)n);
	if (ret != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_bind_int64"));
	}
}

static void stmt_bind_blob(sqlite3* db, sqlite3_stmt* handle, int i, dd_view_u8 cs)
{
	if (handle == NULL || cs.len == 0)
	{
		return;
	}
	const int ret = sqlite3_bind_blob(handle, i, cs.p, (int)cs.len, SQLITE_STATIC);
	if (ret != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_bind_blob"));
	}
}

static void stmt_bind_null(sqlite3* db, sqlite3_stmt* handle, int i)
{
	if (handle == NULL)
	{
		return;
	}
	if (sqlite3_bind_null(handle, i) != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_bind_null"));
	}
}

static void stmt_reset(sqlite3* db, sqlite3_stmt* handle)
{
	if (handle == NULL)
	{
		return;
	}
	if (sqlite3_reset(handle) != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_reset"));
	}
	if (sqlite3_clear_bindings(handle) != SQLITE_OK)
	{
		db_trace_error(db, df_cs("sqlite3_clear_bindings"));
	}
}

static bool stmt_read(sqlite3* db, sqlite3_stmt* handle, bool* ok)
{
	if (ok != NULL)
	{
		*ok = true;
	}
	if (handle == NULL)
	{
		if (ok != NULL)
		{
			*ok = false;
		}
		return false;
	}
	const int result = sqlite3_step(handle);
	switch (result)
	{
	case SQLITE_ROW: return true;
	case SQLITE_DONE: return false;
	default:
		db_trace_error(db, df_cs("sqlite3_step"));
		if (ok != NULL)
		{
			*ok = false;
		}
		return false;
	}
}

static void stmt_exec(sqlite3* db, sqlite3_stmt* handle)
{
	while (stmt_read(db, handle, NULL))
	{
	}
}

static dd_string stmt_col_text(sqlite3_stmt* handle, int i)
{
	if (handle == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	const uint8_t* ptr = sqlite3_column_text(handle, i);
	if (ptr == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	const int len = sqlite3_column_bytes(handle, i);
	return dd_string_make(ptr, len > 0 ? (size_t)len : 0);
}

static dd_view_u8 stmt_col_blob(sqlite3* db, sqlite3_stmt* handle, int i, bool* ok)
{
	if (ok != NULL)
	{
		*ok = true;
	}
	if (handle == NULL)
	{
		if (ok != NULL)
		{
			*ok = false;
		}
		return dd_view_u8_make(NULL, 0);
	}
	/* sqlite3_column_blob answers null for a null column, for a zero-length blob, and for an
	   allocation failure - and only the last of those still reports a length. */
	const uint8_t* ptr = (const uint8_t*)sqlite3_column_blob(handle, i);
	if (ptr == NULL)
	{
		if (ok != NULL && sqlite3_errcode(db) == SQLITE_NOMEM)
		{
			db_trace_error(db, df_cs("sqlite3_column_blob"));
			*ok = false;
		}
		return dd_view_u8_make(NULL, 0);
	}
	const int len = sqlite3_column_bytes(handle, i);
	return dd_view_u8_make(ptr, len > 0 ? (size_t)len : 0);
}

static bool db_begin(sqlite3* db)
{
	return db_exec(db, "BEGIN TRANSACTION") == SQLITE_OK;
}

static bool db_commit(sqlite3* db)
{
	if (db_exec(db, "COMMIT") == SQLITE_OK)
	{
		return true;
	}
	db_exec(db, "ROLLBACK");
	return false;
}

static dd_string path_combine(dd_string folder, dd_string name, dd_string ext, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	dd_string res = df_text_copy(out, folder);
	if (folder.len != 0)
	{
		const uint8_t last = folder.p[folder.len - 1];
		if (last != '/' && last != '\\')
		{
			const char sep = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS ? '\\' : '/';
			res = df_text_append(out, dd_string_make((const uint8_t*)&sep, 1));
		}
	}
	res = df_text_append(out, name);
	if (ext.len != 0)
	{
		res = df_text_append(out, ext);
	}
	return res;
}

static dd_status load_create_sql_cstr(df_array* out_cstr)
{
	const dd_view_u8 sql = df_resource_sql();
	df_array_init(out_cstr, sizeof(uint8_t));
	dd_status st = df_array_reserve(out_cstr, sql.len + 1);
	if (st == DD_OK && sql.len != 0)
	{
		st = df_array_append(out_cstr, sql);
	}
	if (st == DD_OK)
	{
		const uint8_t nul = 0;
		st = df_array_append(out_cstr, dd_view_u8_make(&nul, 1));
	}
	if (st != DD_OK)
	{
		df_array_free(out_cstr);
	}
	return st;
}

/* ---- Test seams ---------------------------------------------------------------------------------------------- */

static bool is_unusable_db_file(int32_t result)
{
	switch (result & 0xff)
	{
	case SQLITE_CORRUPT:
	case SQLITE_NOTADB:
	case SQLITE_FORMAT: return true;
	default: return false;
	}
}

bool df_database_test_schema_failure_allows_replacement(int32_t sqlite_result)
{
	return sqlite_result == SQLITE_ERROR || is_unusable_db_file(sqlite_result);
}

int32_t df_database_test_set_journal_mode(sqlite3* db, dd_string requested)
{
	char sql[128];
	const int n = snprintf(sql, sizeof sql, "PRAGMA journal_mode = %.*s", (int)requested.len,
	                       requested.p != NULL ? (const char*)requested.p : "");
	if (n <= 0 || (size_t)n >= sizeof sql)
	{
		return SQLITE_ERROR;
	}

	sqlite3_stmt* handle = NULL;
	const int prepare_result = sqlite3_prepare_v2(db, sql, n, &handle, NULL);
	if (prepare_result != SQLITE_OK)
	{
		if (handle != NULL)
		{
			sqlite3_finalize(handle);
		}
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to prepare journal mode: %s", sqlite3_errmsg(db));
		df_log(df_cs("df_database_test_set_journal_mode"), df_cs(msg));
		return (int32_t)sqlite3_extended_errcode(db);
	}

	const int step_result = sqlite3_step(handle);
	if (step_result != SQLITE_ROW)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to set journal mode: %s", sqlite3_errmsg(db));
		df_log(df_cs("df_database_test_set_journal_mode"), df_cs(msg));
		const int32_t rc = (int32_t)sqlite3_extended_errcode(db);
		sqlite3_finalize(handle);
		return rc;
	}

	const dd_string actual = stmt_col_text(handle, 0);
	const bool matches = df_text_ieq(actual, requested);
	if (!matches)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Requested journal mode '%.*s' but SQLite selected '%.*s'", (int)requested.len,
		         requested.p != NULL ? (const char*)requested.p : "", (int)actual.len,
		         actual.p != NULL ? (const char*)actual.p : "");
		df_log(df_cs("df_database_test_set_journal_mode"), df_cs(msg));
		sqlite3_finalize(handle);
		return SQLITE_CANTOPEN;
	}

	sqlite3_finalize(handle);
	return SQLITE_OK;
}

int32_t df_database_test_probe_journal_mode(sqlite3* db)
{
	static const char sql[] = "SELECT count(*) FROM sqlite_schema";
	sqlite3_stmt* handle = NULL;
	const int prepare_result = sqlite3_prepare_v2(db, sql, (int)(sizeof sql - 1), &handle, NULL);
	if (prepare_result != SQLITE_OK)
	{
		if (handle != NULL)
		{
			sqlite3_finalize(handle);
		}
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to prepare journal probe: %s", sqlite3_errmsg(db));
		df_log(df_cs("df_database_test_probe_journal_mode"), df_cs(msg));
		return (int32_t)sqlite3_extended_errcode(db);
	}

	int32_t step_result = (int32_t)sys_atomic_exchange_u32(&g_fail_next_journal_probe_step_result, SQLITE_OK);
	if (step_result == SQLITE_OK)
	{
		step_result = (int32_t)sqlite3_step(handle);
	}
	if (step_result == SQLITE_ROW)
	{
		sqlite3_finalize(handle);
		return SQLITE_OK;
	}

	char msg[DF_MESSAGE_CAP];
	snprintf(msg, sizeof msg, "Journal probe failed: %s", sqlite3_errmsg(db));
	df_log(df_cs("df_database_test_probe_journal_mode"), df_cs(msg));
	sqlite3_finalize(handle);
	return step_result == SQLITE_DONE ? SQLITE_ERROR : step_result;
}

void df_database_test_fail_next_journal_probe(int32_t sqlite_result)
{
	sys_atomic_store_u32(&g_fail_next_journal_probe_step_result, (uint32_t)sqlite_result);
}

size_t df_database_test_folder_thumbnail_visit_budget(void)
{
	return (size_t)DF_FOLDER_THUMBNAIL_VISIT_BUDGET;
}

void df_database_test_visit_folder_thumbnail_candidates(dd_string root, df_folder_visit_fn* visit, void* visit_ctx,
                                                        df_folder_enumerate_fn* enumerate, void* enumerate_ctx)
{
	df_array folders;
	df_array_init(&folders, sizeof(dd_string));
	dd_string* first = (dd_string*)df_array_push(&folders);
	if (first == NULL)
	{
		df_array_free(&folders);
		return;
	}
	*first = df_intern(root);

	const size_t budget = df_database_test_folder_thumbnail_visit_budget();

	for (size_t idx = 0; idx < folders.count; idx++)
	{
		const dd_string folder = *(const dd_string*)df_array_at(&folders, idx);
		if (!visit(visit_ctx, folder))
		{
			break;
		}

		if (folders.count < budget)
		{
			df_array children;
			df_array_init(&children, sizeof(dd_string));
			if (enumerate(enumerate_ctx, folder, &children) == DD_OK)
			{
				for (size_t c = 0; c < children.count && folders.count < budget; c++)
				{
					const dd_string child = *(const dd_string*)df_array_at(&children, c);
					dd_string* dst = (dd_string*)df_array_push(&folders);
					if (dst == NULL)
					{
						break;
					}
					*dst = df_intern(child);
				}
			}
			df_array_free(&children);
		}
	}

	df_array_free(&folders);
}

dd_status df_database_test_metadata_change_versions(df_array* out_versions)
{
	const size_t n = sizeof g_metadata_changes / sizeof g_metadata_changes[0];
	dd_status st = df_array_reserve(out_versions, out_versions->count + n);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < n; i++)
	{
		int32_t* slot = (int32_t*)df_array_push(out_versions);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = g_metadata_changes[i].version;
	}
	return DD_OK;
}

int32_t df_database_test_metadata_version(void)
{
	return (int32_t)DF_DB_METADATA_VERSION;
}

/* ---- Import history ------------------------------------------------------------------------------------------ */

int32_t df_item_import_cmp(const df_item_import* a, const df_item_import* b)
{
	const int32_t name_diff = txt_icmp(a->name, b->name);
	if (name_diff != 0)
	{
		return name_diff;
	}
	if (a->modified < b->modified)
	{
		return -1;
	}
	if (a->modified > b->modified)
	{
		return 1;
	}
	if (a->size < b->size)
	{
		return -1;
	}
	if (a->size > b->size)
	{
		return 1;
	}
	return 0;
}

uint64_t df_item_import_hash(const df_item_import* i)
{
	uint64_t h = df_hash_string_nocase(i->name);
	h = df_hash_combine(h, df_hash_bytes(dd_view_u8_make((const uint8_t*)&i->modified, sizeof i->modified)));
	h = df_hash_combine(h, df_hash_bytes(dd_view_u8_make((const uint8_t*)&i->size, sizeof i->size)));
	return h;
}

void df_item_import_set_init(df_item_import_set* set)
{
	df_array_init(&set->items, sizeof(df_item_import));
	df_hash_init(&set->by_key);
}

void df_item_import_set_free(df_item_import_set* set)
{
	df_array_free(&set->items);
	df_hash_free(&set->by_key);
}

void df_item_import_set_clear(df_item_import_set* set)
{
	df_array_clear(&set->items);
	df_hash_clear(&set->by_key);
}

dd_status df_item_import_set_add(df_item_import_set* set, const df_item_import* item)
{
	const uint64_t key = df_item_import_hash(item);
	uint64_t existing_idx = 0;
	if (df_hash_get(&set->by_key, key, &existing_idx))
	{
		return DD_OK;
	}
	const size_t idx = set->items.count;
	df_item_import* slot = (df_item_import*)df_array_push(&set->items);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = *item;
	slot->name = df_intern(item->name);
	const dd_status st = df_hash_put(&set->by_key, key, (uint64_t)idx);
	if (st != DD_OK)
	{
		set->items.count = idx;
		return st;
	}
	return DD_OK;
}

bool df_item_import_set_contains(const df_item_import_set* set, const df_item_import* item)
{
	const uint64_t key = df_item_import_hash(item);
	uint64_t idx = 0;
	if (!df_hash_get(&set->by_key, key, &idx))
	{
		return false;
	}
	const df_item_import* found = (const df_item_import*)df_array_at(&set->items, (size_t)idx);
	return df_item_import_cmp(found, item) == 0;
}

static bool read_item_imports(sqlite3* db, df_item_import_set* results)
{
	sqlite3_stmt* items = stmt_prepare(db, df_cs("select name, modified, size, imported from item_imports"));
	if (items == NULL)
	{
		return false;
	}

	while (stmt_read(db, items, NULL) && !df_app_is_closing())
	{
		df_item_import i;
		i.name = df_intern(stmt_col_text(items, 0));
		i.modified = sqlite3_column_int64(items, 1);
		i.size = (uint64_t)sqlite3_column_int64(items, 2);
		i.imported = sqlite3_column_int64(items, 3);
		(void)df_item_import_set_add(results, &i);
	}

	stmt_finalize(db, &items);
	return true;
}

static size_t insert_item_imports(sqlite3* db, const df_item_import_set* imports)
{
	const int before = sqlite3_total_changes(db);
	sqlite3_stmt* insert_props = stmt_prepare(
		db, df_cs("insert or replace into item_imports (name, modified, size, imported) values (?, ?, ?, ?)"));
	if (insert_props == NULL)
	{
		return 0;
	}

	for (size_t idx = 0; idx < imports->items.count; idx++)
	{
		const df_item_import* i = (const df_item_import*)df_array_at(&imports->items, idx);
		stmt_bind_str(db, insert_props, 1, i->name);
		stmt_bind_i64(db, insert_props, 2, i->modified);
		stmt_bind_i64(db, insert_props, 3, (int64_t)i->size);
		stmt_bind_i64(db, insert_props, 4, i->imported);
		stmt_exec(db, insert_props);
		stmt_reset(db, insert_props);
	}

	stmt_finalize(db, &insert_props);
	const int after = sqlite3_total_changes(db);
	return after > before ? (size_t)(after - before) : 0;
}

static void set_db_error(sqlite3* db, dd_error* error)
{
	if (error == NULL)
	{
		return;
	}
	const char* msg = db == NULL ? "the database is not open" : sqlite3_errmsg(db);
	snprintf(error->text, sizeof error->text, "%s", msg != NULL ? msg : "database error");
}

void df_import_history_init(df_import_history* self)
{
	self->db = NULL;
}

dd_status df_import_history_open(df_import_history* self, dd_string path, dd_error* error)
{
	df_import_history_close(self);
	sqlite3_initialize();

	const dd_string folder = sys_path_folder(path);
	if (folder.len != 0)
	{
		/* A profile no window has used yet may have no folder for its cache; ignore if it already exists. */
		(void)sys_dir_create(folder, NULL);
	}

	char path_buf[DF_PATH_CAP];
	const dd_string path_cstr = df_path_copy(dd_slice_u8_make((uint8_t*)path_buf, sizeof path_buf), path);
	if (path_cstr.len != path.len)
	{
		return dd_fail(error, DD_TOO_LARGE, df_cs("Database path too long"));
	}

	sqlite3* opened = NULL;
	const int rc = sqlite3_open(path_buf, &opened);
	self->db = opened;

	if (rc != SQLITE_OK)
	{
		set_db_error(self->db, error);
		df_import_history_close(self);
		return DD_IO;
	}

	sqlite3_busy_timeout(self->db, DF_IMPORT_HISTORY_BUSY_MS);

	df_array sql_cstr;
	const dd_status sql_st = load_create_sql_cstr(&sql_cstr);
	if (sql_st != DD_OK)
	{
		df_import_history_close(self);
		return sql_st;
	}

	const int exec_rc = db_exec(self->db, (const char*)sql_cstr.p);
	df_array_free(&sql_cstr);

	if (exec_rc != SQLITE_OK)
	{
		set_db_error(self->db, error);
		df_import_history_close(self);
		return DD_IO;
	}

	return DD_OK;
}

void df_import_history_close(df_import_history* self)
{
	db_close_connection(&self->db);
}

dd_status df_import_history_load(const df_import_history* self, df_item_import_set* imports, dd_error* error)
{
	if (self->db == NULL || !read_item_imports(self->db, imports))
	{
		set_db_error(self->db, error);
		return DD_IO;
	}
	return DD_OK;
}

dd_status df_import_history_add(const df_import_history* self, const df_item_import_set* imports, dd_error* error)
{
	if (imports->items.count == 0)
	{
		return DD_OK;
	}
	if (self->db == NULL)
	{
		set_db_error(self->db, error);
		return DD_INVALID_ARGUMENT;
	}
	if (!db_begin(self->db))
	{
		set_db_error(self->db, error);
		return DD_IO;
	}

	const size_t added = insert_item_imports(self->db, imports);
	const bool all_added = added == imports->items.count;
	if (!all_added)
	{
		set_db_error(self->db, error);
	}
	if (!db_commit(self->db))
	{
		return dd_fail(error, DD_IO, df_cs("the history could not be committed"));
	}
	return all_added ? DD_OK : DD_IO;
}

/* ---- Write and thumbnail record helpers ---------------------------------------------------------------------- */

void df_item_db_write_init(df_item_db_write* w, dd_string path)
{
	memset(w, 0, sizeof *w);
	w->path = df_intern(path);
	w->md = df_item_metadata_empty();
	w->restamp_faces.orientation_from = DD_ORIENTATION_TOP_LEFT;
	w->restamp_faces.orientation_to = DD_ORIENTATION_TOP_LEFT;
}

void df_item_db_write_free(df_item_db_write* w)
{
	df_encoded_image_release(w->thumb);
	df_encoded_image_release(w->cover_art);
	df_bytes_release(w->faces);
	memset(w, 0, sizeof *w);
}

void df_db_thumbnail_free(df_db_thumbnail* t)
{
	df_encoded_image_release(t->thumb);
	df_encoded_image_release(t->cover_art);
	memset(t, 0, sizeof *t);
}

void df_thumbnail_result_free(df_thumbnail_result* r)
{
	df_encoded_image_release(r->thumb);
	df_encoded_image_release(r->cover_art);
	memset(r, 0, sizeof *r);
}

/* ---- Database internals -------------------------------------------------------------------------------------- */

static bool is_db_thread(const df_database* self)
{
	return self->db_thread_id == sys_thread_id();
}

static bool db_connect(df_database* self)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path_cstr = df_path_copy(dd_slice_u8_make((uint8_t*)path_buf, sizeof path_buf), self->db_path);
	if (path_cstr.len != self->db_path.len)
	{
		df_log(df_cs("db_connect"), df_cs("Database path too long"));
		return false;
	}

	sqlite3* opened = NULL;
	const int rc = sqlite3_open(path_buf, &opened);
	/* Held even where the open failed: what failed is still a connection to close. */
	self->db = opened;

	if (rc != SQLITE_OK)
	{
		const char* errmsg = self->db != NULL ? sqlite3_errmsg(self->db) : "Failed to allocate database connection";
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to open database: %s", errmsg != NULL ? errmsg : "");
		db_close_connection(&self->db);
		df_log(df_cs("db_connect"), df_cs(msg));
		return false;
	}

	sqlite3_busy_timeout(self->db, 1000);
	return true;
}

static dd_status delete_database_files(const df_database* self, dd_error* error)
{
	sys_file_info info;
	if (sys_path_info(self->db_path, &info, NULL) == DD_NOT_FOUND)
	{
		return DD_OK;
	}

	const dd_status result = sys_path_delete(self->db_path, error);
	if (result == DD_OK)
	{
		static const char* const suffixes[2] = {"-wal", "-shm"};
		for (size_t i = 0; i < 2; i++)
		{
			char sibling_buf[DF_PATH_CAP];
			dd_slice_u8 slice = dd_slice_u8_make((uint8_t*)sibling_buf, sizeof sibling_buf);
			df_text_copy(slice, self->db_path);
			const dd_string sibling = df_text_append(slice, df_cs(suffixes[i]));

			if (sys_path_info(sibling, &info, NULL) == DD_OK)
			{
				dd_error sib_err;
				const dd_status sib_st = sys_path_delete(sibling, &sib_err);
				if (sib_st != DD_OK)
				{
					char msg[DF_MESSAGE_CAP];
					snprintf(msg, sizeof msg, "Failed to delete %.*s: %s", (int)sibling.len, (const char*)sibling.p,
					         sib_err.text);
					df_log(df_cs("delete_database_files"), df_cs(msg));
				}
			}
		}
	}

	return result;
}

typedef enum df_schema_check_result
{
	DF_SCHEMA_USABLE = 0,
	DF_SCHEMA_INCOMPATIBLE,
	DF_SCHEMA_ENVIRONMENTAL_FAILURE
} df_schema_check_result;

static bool is_shared_memory_failure_result(int32_t result)
{
	switch (result)
	{
	case SQLITE_CANTOPEN:
	case SQLITE_IOERR_SHMOPEN:
	case SQLITE_IOERR_SHMSIZE:
	case SQLITE_IOERR_SHMLOCK:
	case SQLITE_IOERR_SHMMAP: return true;
	default: return false;
	}
}

static df_schema_check_result schema_is_usable(sqlite3* db)
{
	static const char* const statements[5] = {
		"select folder, name, properties, hash, media_position, flag, crc, last_scanned, last_indexed from item_properties",
		"select phash, phash90, phash180, phash270 from item_properties",
		"select folder, name, bitmap, cover_art, last_scanned from item_thumbnails",
		"select key, created_date, value from web_service_cache",
		"select name, modified, size, imported from item_imports",
	};

	for (size_t i = 0; i < 5; i++)
	{
		sqlite3_stmt* handle = NULL;
		const int result = sqlite3_prepare_v2(db, statements[i], -1, &handle, NULL);
		sqlite3_finalize(handle);

		if (result != SQLITE_OK)
		{
			char msg[DF_MESSAGE_CAP];
			snprintf(msg, sizeof msg, "Schema check failed: %s [%s]", sqlite3_errmsg(db), statements[i]);
			df_log(df_cs("schema_is_usable"), df_cs(msg));
			return df_database_test_schema_failure_allows_replacement((int32_t)result)
			           ? DF_SCHEMA_INCOMPATIBLE
			           : DF_SCHEMA_ENVIRONMENTAL_FAILURE;
		}
	}

	return DF_SCHEMA_USABLE;
}

/* Returns DD_OK when ready; DD_MALFORMED when unusable and can_replace is true; other error status on failure. */
static dd_status prepare_database(df_database* self, bool can_replace, dd_error* error)
{
	int32_t journal_result = df_database_test_set_journal_mode(self->db, df_cs("WAL"));
	if (journal_result == SQLITE_OK)
	{
		journal_result = df_database_test_probe_journal_mode(self->db);
	}
	bool using_rollback_journal = false;

	if (is_shared_memory_failure_result(journal_result))
	{
		df_log(df_cs("prepare_database"), df_cs("Shared memory unavailable - using a rollback journal"));
		db_close_connection(&self->db);

		if (!db_connect(self))
		{
			return dd_fail(error, DD_IO, df_cs("Failed to reopen database for rollback journal"));
		}

		db_exec(self->db, "PRAGMA locking_mode=EXCLUSIVE;");
		journal_result = df_database_test_set_journal_mode(self->db, df_cs("DELETE"));
		db_exec(self->db, "PRAGMA locking_mode=NORMAL;");
		if (journal_result == SQLITE_OK)
		{
			sys_atomic_store_u32(&g_db_fails, 0);
		}
		using_rollback_journal = (journal_result == SQLITE_OK);
	}

	if (journal_result != SQLITE_OK)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to select database journal mode: %s\n\nPath: %.*s", sqlite3_errmsg(self->db),
		         (int)self->db_path.len, (const char*)self->db_path.p);
		df_log(df_cs("prepare_database"), df_cs(msg));

		if (can_replace && is_unusable_db_file(journal_result))
		{
			return DD_MALFORMED;
		}

		return dd_fail(error, DD_IO, df_cs(msg));
	}

	const int configure_result = db_exec(self->db, "PRAGMA cache_size=-8192; PRAGMA trusted_schema=OFF;");
	if (configure_result != SQLITE_OK)
	{
		if (can_replace && is_unusable_db_file((int32_t)configure_result))
		{
			return DD_MALFORMED;
		}
		return dd_fail(error, DD_IO, df_cs("Failed to configure database connection"));
	}

	if (DF_DB_MMAP_SIZE > 0)
	{
		char mmap_sql[64];
		snprintf(mmap_sql, sizeof mmap_sql, "PRAGMA mmap_size=%" PRId64 ";", DF_DB_MMAP_SIZE);
		db_exec(self->db, mmap_sql);
	}

	df_array sql_cstr;
	const dd_status sql_st = load_create_sql_cstr(&sql_cstr);
	if (sql_st != DD_OK)
	{
		return dd_fail(error, sql_st, df_cs("Failed to load database schema"));
	}

	const int create_result = db_exec(self->db, (const char*)sql_cstr.p);
	df_array_free(&sql_cstr);

	if (create_result != SQLITE_OK)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to create database: %s\n\nPath: %.*s", sqlite3_errmsg(self->db),
		         (int)self->db_path.len, (const char*)self->db_path.p);
		df_log(df_cs("prepare_database"), df_cs(msg));

		if (can_replace && is_unusable_db_file((int32_t)create_result))
		{
			return DD_MALFORMED;
		}

		return dd_fail(error, DD_IO, df_cs(msg));
	}

	if (using_rollback_journal)
	{
		journal_result = df_database_test_set_journal_mode(self->db, df_cs("DELETE"));
		if (journal_result != SQLITE_OK)
		{
			return dd_fail(error, DD_IO, df_cs("Failed to retain rollback journal mode"));
		}
	}

	{
		sqlite3_stmt* journal_mode = stmt_prepare(self->db, df_cs("PRAGMA journal_mode"));
		const dd_string mode = stmt_read(self->db, journal_mode, NULL) ? stmt_col_text(journal_mode, 0)
		                                                               : dd_string_make(NULL, 0);
		if (!dd_string_eq(mode, df_cs("wal")))
		{
			char msg[DF_LINE_CAP];
			snprintf(msg, sizeof msg, "Journal mode is '%.*s' rather than wal", (int)mode.len,
			         mode.p != NULL ? (const char*)mode.p : "");
			df_log(df_cs("prepare_database"), df_cs(msg));
		}
		stmt_finalize(self->db, &journal_mode);
	}

	db_exec(self->db, "PRAGMA optimize=0x10002;");
	self->optimized_day = current_days();

	/* Schema upgrades must run before the index load, which selects the columns they add. */
	sqlite3_exec(self->db, "ALTER TABLE item_properties ADD COLUMN crc INTEGER;", NULL, NULL, NULL);
	sqlite3_exec(self->db, "ALTER TABLE item_properties ADD COLUMN phash INTEGER;", NULL, NULL, NULL);
	sqlite3_exec(self->db, "ALTER TABLE item_properties ADD COLUMN phash90 INTEGER;", NULL, NULL, NULL);
	sqlite3_exec(self->db, "ALTER TABLE item_properties ADD COLUMN phash180 INTEGER;", NULL, NULL, NULL);
	sqlite3_exec(self->db, "ALTER TABLE item_properties ADD COLUMN phash270 INTEGER;", NULL, NULL, NULL);
	sqlite3_exec(self->db, "ALTER TABLE item_thumbnails ADD COLUMN cover_art BLOB NULL;", NULL, NULL, NULL);

	switch (schema_is_usable(self->db))
	{
	case DF_SCHEMA_USABLE: break;
	case DF_SCHEMA_INCOMPATIBLE:
		if (can_replace)
		{
			return DD_MALFORMED;
		}
		return dd_fail(error, DD_MALFORMED, df_cs("Database schema cannot be used by this build"));
	case DF_SCHEMA_ENVIRONMENTAL_FAILURE: return dd_fail(error, DD_IO, df_cs("Database schema could not be checked"));
	}

	df_database_upgrade_cached_metadata(self);

	const dd_status load_st = df_database_load_index_values(self, error);
	if (load_st != DD_OK)
	{
		return load_st;
	}

	self->find_web_request = stmt_prepare(self->db, df_cs("select value from web_service_cache where key=?"));
	self->find_folder_thumbnail =
		stmt_prepare(self->db, df_cs("select bitmap, cover_art, last_scanned from item_thumbnails where folder=?"));
	self->find_thumbnail = stmt_prepare(
		self->db, df_cs("select bitmap, cover_art, last_scanned from item_thumbnails where folder=? AND name=?"));

	sys_file_info db_info;
	uint64_t db_size = 0;
	if (sys_path_info(self->db_path, &db_info, NULL) == DD_OK)
	{
		db_size = db_info.size;
	}
	df_index_state_set_database_stats(self->state, db_size, self->db_path);

	char open_msg[128];
	snprintf(open_msg, sizeof open_msg, "Index open %" PRIu64, db_size);
	df_log(df_cs("prepare_database"), df_cs(open_msg));

	return DD_OK;
}

/* ---- Public df_database API ---------------------------------------------------------------------------------- */

void df_database_init(df_database* self, struct df_index_state* state)
{
	memset(self, 0, sizeof *self);
	self->state = state;
	df_face_database_init(&self->face_db);
}

void df_database_serve(df_database* self)
{
	sqlite3_initialize();
	self->db_thread_id = sys_thread_id();
}

void df_database_destroy(df_database* self)
{
	df_database_close(self);
	df_database_close_faces(self);
}

bool df_database_is_open(const df_database* self)
{
	return self->db != NULL;
}

bool df_database_has_errors(const df_database* self)
{
	return sys_atomic_load_u32(&g_db_fails) > 0 && !df_index_state_is_indexing(self->state);
}

dd_status df_database_open(df_database* self, dd_string folder, dd_string file_name, dd_error* error)
{
	sqlite3_initialize();

	df_index_state_searching_inc(self->state);
	self->db_thread_id = sys_thread_id();

	char path_buf[DF_PATH_CAP];
	const dd_string full = path_combine(folder, file_name, df_cs(".db"),
	                                    dd_slice_u8_make((uint8_t*)path_buf, sizeof path_buf));
	self->db_path = df_intern(full);

	const dd_status st = df_database_reopen(self, error);
	df_index_state_searching_dec(self->state);
	return st;
}

dd_status df_database_reopen(df_database* self, dd_error* error)
{
	LD_CHECK(is_db_thread(self));

	df_jobs_running_inc();

	char msg[DF_PATH_CAP + 32];
	snprintf(msg, sizeof msg, "Open database: %.*s", (int)self->db_path.len,
	         self->db_path.p != NULL ? (const char*)self->db_path.p : "");
	df_log(df_cs("df_database_reopen"), df_cs(msg));

	if (!db_connect(self))
	{
		/* No cached values can arrive, so the load is finished in the only sense readers care about. */
		df_index_state_cache_load_complete(self->state);
		df_jobs_running_dec();
		return DD_OK;
	}

	dd_status st = prepare_database(self, true, error);
	if (st == DD_MALFORMED)
	{
		snprintf(msg, sizeof msg, "Replacing unusable database: %.*s", (int)self->db_path.len,
		         (const char*)self->db_path.p);
		df_log(df_cs("df_database_reopen"), df_cs(msg));

		df_database_close(self);

		const dd_status del_st = delete_database_files(self, error);
		if (del_st != DD_OK)
		{
			df_jobs_running_dec();
			return del_st;
		}

		if (!db_connect(self))
		{
			df_jobs_running_dec();
			return dd_fail(error, DD_IO, df_cs("Failed to create database"));
		}

		st = prepare_database(self, false, error);
		sys_atomic_store_u32(&g_db_fails, 0);
	}

	df_jobs_running_dec();
	return st;
}

void df_database_close(df_database* self)
{
	if (self->db != NULL)
	{
		LD_CHECK(is_db_thread(self));
	}
	stmt_finalize(self->db, &self->find_web_request);
	stmt_finalize(self->db, &self->find_folder_thumbnail);
	stmt_finalize(self->db, &self->find_thumbnail);

	if (self->db != NULL)
	{
		db_exec(self->db, "PRAGMA optimize;");
		db_close_connection(&self->db);
	}
}

/* ---- Metadata upgrades and rescans --------------------------------------------------------------------------- */

bool df_database_invalidate_cached_metadata(const df_database* self)
{
	LD_CHECK(is_db_thread(self));
	return db_exec(self->db, "UPDATE item_properties SET properties = NULL, last_scanned = NULL;") == SQLITE_OK;
}

bool df_database_request_date_pack_rescan(const df_database* self)
{
	LD_CHECK(is_db_thread(self));
	return db_exec(self->db, "UPDATE item_properties SET last_scanned = NULL;") == SQLITE_OK;
}

typedef struct df_rescan_row
{
	dd_string folder; /* interned */
	dd_string name;   /* interned */
} df_rescan_row;

bool df_database_request_rescan(const df_database* self, df_rescan_admits_fn* admits, void* ctx)
{
	LD_CHECK(is_db_thread(self));

	df_array rows;
	df_array_init(&rows, sizeof(df_rescan_row));

	{
		sqlite3_stmt* items =
			stmt_prepare(self->db, df_cs("select folder, name from item_properties where properties IS NOT NULL"));
		if (items == NULL)
		{
			df_array_free(&rows);
			return false;
		}

		while (stmt_read(self->db, items, NULL))
		{
			const dd_string name = df_intern(stmt_col_text(items, 1));
			if (admits(ctx, name))
			{
				df_rescan_row* row = (df_rescan_row*)df_array_push(&rows);
				if (row == NULL)
				{
					stmt_finalize(self->db, &items);
					df_array_free(&rows);
					return false;
				}
				row->folder = df_intern(stmt_col_text(items, 0));
				row->name = name;
			}
		}

		stmt_finalize(self->db, &items);
	}

	if (!db_begin(self->db))
	{
		df_array_free(&rows);
		return false;
	}

	sqlite3_stmt* update =
		stmt_prepare(self->db, df_cs("UPDATE item_properties SET last_scanned = NULL where folder=? and name=?"));
	if (update == NULL)
	{
		db_exec(self->db, "ROLLBACK");
		df_array_free(&rows);
		return false;
	}

	for (size_t i = 0; i < rows.count; i++)
	{
		const df_rescan_row* row = (const df_rescan_row*)df_array_at(&rows, i);
		stmt_bind_str(self->db, update, 1, row->folder);
		stmt_bind_str(self->db, update, 2, row->name);
		stmt_exec(self->db, update);
		stmt_reset(self->db, update);
	}

	stmt_finalize(self->db, &update);
	df_array_free(&rows);
	return db_commit(self->db);
}

static bool rescan_since_admits(void* ctx, dd_string name)
{
	const int32_t stored_version = *(const int32_t*)ctx;
	const size_t n = sizeof g_metadata_changes / sizeof g_metadata_changes[0];
	for (size_t i = 0; i < n; i++)
	{
		if (g_metadata_changes[i].version > stored_version && g_metadata_changes[i].admits(name))
		{
			return true;
		}
	}
	return false;
}

bool df_database_request_rescan_since(const df_database* self, int32_t stored_version)
{
	return df_database_request_rescan(self, rescan_since_admits, &stored_version);
}

bool df_database_is_audio_or_video_metadata(dd_string name)
{
	const df_file_type_ref ft = df_files_file_type_from_name(name);
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_MUSIC_METADATA) ||
	       df_file_type_has_trait(ft, DF_FILE_TRAIT_VIDEO_METADATA) || df_file_type_has_trait(ft, DF_FILE_TRAIT_AV);
}

bool df_database_is_tracker_module(dd_string name)
{
	return df_is_tracker_extension(sys_path_extension(name));
}

bool df_database_is_picture_or_video(dd_string name)
{
	const df_file_type_ref ft = df_files_file_type_from_name(name);
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP) || df_file_type_has_trait(ft, DF_FILE_TRAIT_VIDEO_METADATA);
}

bool df_database_is_picture(dd_string name)
{
	return df_file_type_has_trait(df_files_file_type_from_name(name), DF_FILE_TRAIT_BITMAP);
}

void df_database_upgrade_cached_metadata(const df_database* self)
{
	LD_CHECK(is_db_thread(self));

	int32_t stored_version = 0;
	{
		sqlite3_stmt* uv = stmt_prepare(self->db, df_cs("PRAGMA user_version"));
		if (stmt_read(self->db, uv, NULL))
		{
			stored_version = (int32_t)sqlite3_column_int(uv, 0);
		}
		stmt_finalize(self->db, &uv);
	}

	if (stored_version > (int32_t)DF_DB_METADATA_VERSION)
	{
		char sql[64];
		snprintf(sql, sizeof sql, "PRAGMA user_version = %d;", (int)DF_DB_METADATA_VERSION);
		db_exec(self->db, sql);

		char msg[160];
		snprintf(msg, sizeof msg, "Cached metadata was written by a newer build: version %d -> %d", (int)stored_version,
		         (int)DF_DB_METADATA_VERSION);
		df_log(df_cs("df_database_upgrade_cached_metadata"), df_cs(msg));
		return;
	}

	if (stored_version == (int32_t)DF_DB_METADATA_VERSION)
	{
		return;
	}

	bool upgraded = false;
	if (stored_version == 1)
	{
		upgraded = df_database_request_date_pack_rescan(self);
	}
	else if (stored_version >= 3 && stored_version < (int32_t)DF_DB_METADATA_VERSION)
	{
		upgraded = df_database_request_rescan_since(self, stored_version);
	}
	else
	{
		upgraded = df_database_invalidate_cached_metadata(self);
	}

	if (!upgraded)
	{
		char msg[128];
		snprintf(msg, sizeof msg, "Failed to invalidate cached metadata written by version %d", (int)stored_version);
		df_log(df_cs("df_database_upgrade_cached_metadata"), df_cs(msg));
		return;
	}

	char sql[64];
	snprintf(sql, sizeof sql, "PRAGMA user_version = %d;", (int)DF_DB_METADATA_VERSION);
	db_exec(self->db, sql);

	char msg[128];
	snprintf(msg, sizeof msg, "Cached metadata invalidated: version %d -> %d", (int)stored_version,
	         (int)DF_DB_METADATA_VERSION);
	df_log(df_cs("df_database_upgrade_cached_metadata"), df_cs(msg));
}

/* ---- Index load and clean ------------------------------------------------------------------------------------ */

static int32_t cmp_db_item_path(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_db_item* left = (const df_db_item*)a;
	const df_db_item* right = (const df_db_item*)b;
	return txt_icmp(left->path, right->path);
}

dd_status df_database_load_index_values(const df_database* self, dd_error* error)
{
	LD_CHECK(is_db_thread(self));

	const uint64_t t0 = sys_monotonic_ns();
	dd_string last_group_name = dd_string_make(NULL, 0);

	df_array cached_items;
	df_array_init(&cached_items, sizeof(df_db_item));
	(void)df_array_reserve(&cached_items, 1000);

	struct df_face_search* faces = df_index_state_faces(self->state);
	const bool load_faces = faces != NULL && df_face_search_is_enabled(faces);

	sqlite3_stmt* items = stmt_prepare(
		self->db,
		df_cs("select folder, name, properties, crc, media_position, last_scanned, phash, phash90, phash180, phash270 "
	          "from item_properties order by folder"));

	if (items == NULL)
	{
		df_array_free(&cached_items);
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Failed to read the index: %s", sqlite3_errmsg(self->db));
		return dd_fail(error, DD_IO, df_cs(msg));
	}

	while (stmt_read(self->db, items, NULL) && !df_app_is_closing())
	{
		const dd_string folder = df_intern(stmt_col_text(items, 0));
		const dd_string name = df_intern(stmt_col_text(items, 1));
		const dd_view_u8 properties = stmt_col_blob(self->db, items, 2, NULL);
		const uint32_t crc = (uint32_t)sqlite3_column_int(items, 3);
		const int32_t media_position = (int32_t)sqlite3_column_int(items, 4);
		const int64_t last_scanned = sqlite3_column_int64(items, 5);
		df_phash_rotations rotations;
		rotations.h[0] = (uint64_t)sqlite3_column_int64(items, 6);
		rotations.h[1] = (uint64_t)sqlite3_column_int64(items, 7);
		rotations.h[2] = (uint64_t)sqlite3_column_int64(items, 8);
		rotations.h[3] = (uint64_t)sqlite3_column_int64(items, 9);

		if (!dd_string_eq(last_group_name, folder))
		{
			if (cached_items.count != 0)
			{
				(void)df_array_sort(&cached_items, cmp_db_item_path, NULL);
				df_index_state_merge_folder(self->state, last_group_name,
				                            (df_db_item_view){(const df_db_item*)cached_items.p, cached_items.count});
			}
			df_array_clear(&cached_items);
			last_group_name = folder;
		}

		const df_file_type_ref ft = df_files_file_type_from_name(name);
		if (df_file_type_can_cache(ft))
		{
			df_db_item* item = (df_db_item*)df_array_push(&cached_items);
			if (item == NULL)
			{
				stmt_finalize(self->db, &items);
				df_array_free(&cached_items);
				return DD_NO_MEMORY;
			}
			memset(item, 0, sizeof *item);
			item->path = name;
			item->metadata_scanned = last_scanned;
			item->crc32c = crc;
			item->phash = rotations;

			const bool has_properties = properties.len > 0;
			const bool has_med_pos = media_position != 0;

			if (has_properties || has_med_pos)
			{
				item->has_metadata = true;
				item->metadata = df_item_metadata_empty();
				if (has_properties)
				{
					df_metadata_unpacker unpacker;
					df_metadata_unpacker_init(&unpacker, properties);
					df_metadata_unpacker_unpack(&unpacker, &item->metadata);
				}
				if (has_med_pos)
				{
					item->metadata.media_position = (double)media_position;
				}
			}

			if (load_faces && has_properties)
			{
				dd_view_u8 record;
				bool found = false;
				const dd_status fst = df_metadata_find_blob_property(properties, (uint16_t)DF_CACHE_FACES, &record,
				                                                     &found);
				if (fst != DD_OK)
				{
					df_log(df_cs("df_database_load_index_values"), df_cs("Invalid cached face property"));
				}
				else if (found)
				{
					char full_buf[DF_PATH_CAP];
					const dd_string full = path_combine(folder, name, dd_string_make(NULL, 0),
					                                    dd_slice_u8_make((uint8_t*)full_buf, sizeof full_buf));
					df_face_search_load(faces, df_intern(full), record);
				}
			}
		}
	}

	if (cached_items.count != 0)
	{
		(void)df_array_sort(&cached_items, cmp_db_item_path, NULL);
		df_index_state_merge_folder(self->state, last_group_name,
		                            (df_db_item_view){(const df_db_item*)cached_items.p, cached_items.count});
	}

	stmt_finalize(self->db, &items);
	df_array_free(&cached_items);

	if (load_faces)
	{
		df_face_search_loaded(faces);
	}
	df_index_state_cache_load_complete(self->state);
	sqlite3_db_release_memory(self->db);

	const int32_t ms = (int32_t)((sys_monotonic_ns() - t0) / UINT64_C(1000000));
	df_index_state_set_load_ms(self->state, ms);

	char msg[64];
	snprintf(msg, sizeof msg, "Loaded index in %d ms", (int)ms);
	df_log(df_cs("df_database_load_index_values"), df_cs(msg));

	return DD_OK;
}

void df_database_clean(const df_database* self, dd_view_string indexed_items)
{
	if (!df_database_is_open(self))
	{
		return;
	}

	LD_CHECK(is_db_thread(self));

	const uint32_t today = current_days();
	if (!db_begin(self->db))
	{
		return;
	}

	sqlite3_stmt* update_props =
		stmt_prepare(self->db, df_cs("update item_properties set last_indexed = ? where folder=? and name=?"));
	if (update_props != NULL)
	{
		for (size_t idx = 0; idx < indexed_items.len; idx++)
		{
			const dd_string path = indexed_items.p[idx];
			stmt_bind_u32(self->db, update_props, 1, today);
			stmt_bind_str(self->db, update_props, 2, sys_path_folder(path));
			stmt_bind_str(self->db, update_props, 3, sys_path_file_name(path));
			stmt_exec(self->db, update_props);
			stmt_reset(self->db, update_props);
		}
		stmt_finalize(self->db, &update_props);
	}

	sqlite3_stmt* delete_old_props = stmt_prepare(self->db,
	                                              df_cs("DELETE FROM item_properties where last_indexed < ?"));
	if (delete_old_props != NULL)
	{
		stmt_bind_i32(self->db, delete_old_props, 1, (int32_t)today - 30);
		stmt_exec(self->db, delete_old_props);
		stmt_finalize(self->db, &delete_old_props);
	}

	sqlite3_stmt* delete_old_cache = stmt_prepare(self->db,
	                                              df_cs("DELETE FROM web_service_cache where created_date < ?"));
	if (delete_old_cache != NULL)
	{
		stmt_bind_i32(self->db, delete_old_cache, 1, (int32_t)today - 7);
		stmt_exec(self->db, delete_old_cache);
		stmt_finalize(self->db, &delete_old_cache);
	}

	db_exec(
		self->db,
		"DELETE FROM item_thumbnails WHERE NOT EXISTS (SELECT 1 FROM item_properties WHERE item_properties.name = item_thumbnails.name AND item_properties.folder = item_thumbnails.folder);");

	(void)db_commit(self->db);
}

/* ---- Face records and face database -------------------------------------------------------------------------- */

void df_database_load_face_records(const df_database* self, struct df_face_search* faces)
{
	LD_CHECK(is_db_thread(self));
	if (!df_database_is_open(self))
	{
		return;
	}

	sqlite3_stmt* items = stmt_prepare(
		self->db, df_cs("select folder, name, properties from item_properties where properties IS NOT NULL"));
	if (items == NULL)
	{
		return;
	}

	while (stmt_read(self->db, items, NULL) && !df_app_is_closing())
	{
		const dd_view_u8 properties = stmt_col_blob(self->db, items, 2, NULL);
		dd_view_u8 record;
		bool found = false;
		if (df_metadata_find_blob_property(properties, (uint16_t)DF_CACHE_FACES, &record, &found) != DD_OK)
		{
			df_log(df_cs("df_database_load_face_records"), df_cs("Invalid cached face property"));
		}
		else if (found)
		{
			char full_buf[DF_PATH_CAP];
			const dd_string full = path_combine(stmt_col_text(items, 0), stmt_col_text(items, 1),
			                                    dd_string_make(NULL, 0),
			                                    dd_slice_u8_make((uint8_t*)full_buf, sizeof full_buf));
			df_face_search_load(faces, df_intern(full), record);
		}
	}

	stmt_finalize(self->db, &items);
	sqlite3_db_release_memory(self->db);
}

typedef struct df_rowid_blob
{
	int64_t rowid;
	df_array bytes; /* uint8_t */
} df_rowid_blob;

static bool stage_face_deletion(df_array* rewritten, int64_t rowid, dd_view_u8 properties)
{
	dd_view_u8 unused;
	bool found = false;
	if (df_metadata_find_blob_property(properties, (uint16_t)DF_CACHE_FACES, &unused, &found) != DD_OK)
	{
		return false;
	}
	if (!found)
	{
		return true;
	}

	df_rowid_blob* entry = (df_rowid_blob*)df_array_push(rewritten);
	if (entry == NULL)
	{
		return false;
	}
	entry->rowid = rowid;
	df_array_init(&entry->bytes, sizeof(uint8_t));
	return df_metadata_replace_blob_property(properties, (uint16_t)DF_CACHE_FACES, false, df_bytes_empty(),
	                                         &entry->bytes) == DD_OK;
}

static bool rewrite_face_rows(sqlite3* db, sqlite3_stmt* items, sqlite3_stmt* update)
{
	int64_t first = INT64_MIN;
	for (;;)
	{
		df_array rewritten;
		df_array_init(&rewritten, sizeof(df_rowid_blob));
		int32_t read = 0;
		int64_t last = first;
		bool ok = sqlite3_bind_int64(items, 1, first) == SQLITE_OK;
		while (ok && stmt_read(db, items, &ok))
		{
			read++;
			last = sqlite3_column_int64(items, 0);
			const dd_view_u8 properties = stmt_col_blob(db, items, 1, &ok);
			ok = ok && stage_face_deletion(&rewritten, last, properties);
		}
		stmt_reset(db, items);

		/* Finish the read before changing its table. Even on failure release the whole batch. */
		for (size_t i = 0; i < rewritten.count; ++i)
		{
			df_rowid_blob* entry = (df_rowid_blob*)df_array_at(&rewritten, i);
			if (ok)
			{
				const dd_view_u8 bytes = df_array_bytes(&entry->bytes);
				ok = sqlite3_bind_blob64(update, 1, bytes.p, bytes.len, SQLITE_STATIC) == SQLITE_OK &&
				     sqlite3_bind_int64(update, 2, entry->rowid) == SQLITE_OK && sqlite3_step(update) == SQLITE_DONE &&
				     sqlite3_changes(db) == 1;
				stmt_reset(db, update);
			}
			df_array_free(&entry->bytes);
		}
		df_array_free(&rewritten);
		if (!ok || read < DF_FACE_DELETE_BATCH || last == INT64_MAX)
		{
			return ok;
		}
		first = last + 1;
	}
}

bool df_database_delete_face_records(const df_database* self)
{
	LD_CHECK(is_db_thread(self));
	if (!df_database_is_open(self))
	{
		return false;
	}

	char select_sql[160];
	snprintf(
		select_sql, sizeof select_sql,
		"select rowid, properties from item_properties where rowid >= ? and properties IS NOT NULL order by rowid limit %d",
		(int)DF_FACE_DELETE_BATCH);
	sqlite3_stmt* items = stmt_prepare(self->db, df_cs(select_sql));
	sqlite3_stmt* update = stmt_prepare(self->db, df_cs("update item_properties set properties = ? where rowid = ?"));
	if (items == NULL || update == NULL)
	{
		stmt_finalize(self->db, &items);
		stmt_finalize(self->db, &update);
		return false;
	}

	bool ok = db_exec(self->db, "PRAGMA secure_delete = ON;") == SQLITE_OK && db_begin(self->db);
	if (ok)
	{
		ok = rewrite_face_rows(self->db, items, update);
		if (ok)
		{
			ok = db_commit(self->db);
		}
		else if (!sqlite3_get_autocommit(self->db))
		{
			db_exec(self->db, "ROLLBACK");
		}
	}

	stmt_finalize(self->db, &items);
	stmt_finalize(self->db, &update);
	db_exec(self->db, "PRAGMA secure_delete = OFF;");
	if (ok && sqlite3_wal_checkpoint_v2(self->db, "main", SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL) != SQLITE_OK)
	{
		db_trace_error(self->db, df_cs("sqlite3_wal_checkpoint_v2"));
		return false;
	}
	return ok;
}

static dd_string face_writer_lock_name(dd_string path, dd_slice_u8 out)
{
	df_array lower;
	df_array_init(&lower, sizeof(uint8_t));
	if (path.len != 0 && df_array_reserve(&lower, path.len) == DD_OK)
	{
		size_t out_len = 0;
		const dd_slice_u8 dst = dd_slice_u8_make(lower.p, lower.capacity);
		if (txt_lower_string(path, dst, &out_len) == DD_OK)
		{
			lower.count = out_len;
		}
	}

	uint8_t hex_buf[DF_SHA256_HEX_SIZE + 1];
	const dd_string hex = df_to_sha256(dd_string_make(lower.p, lower.count), dd_slice_u8_make(hex_buf, sizeof hex_buf));
	df_array_free(&lower);

	const int n = snprintf((char*)out.p, out.len, "Diffractor.Faces.%.*s", (int)hex.len,
	                       hex.p != NULL ? (const char*)hex.p : "");
	return n > 0 && (size_t)n < out.len ? dd_string_make(out.p, (size_t)n) : dd_string_make(NULL, 0);
}

void df_database_open_faces(df_database* self, dd_string path)
{
	/* The face book is opened before the index, on the thread that serves both. */
	self->db_thread_id = sys_thread_id();
	self->face_path = df_intern(path);

	struct df_face_search* faces = df_index_state_faces(self->state);
	df_face_book* book = df_face_search_book(faces);

	char lock_buf[SYS_INSTANCE_NAME_MAX];
	const dd_string lock_name = face_writer_lock_name(path, dd_slice_u8_make((uint8_t*)lock_buf, sizeof lock_buf));

	bool already_running = false;
	dd_error err = {0};
	const dd_status lock_st = sys_instance_lock_acquire(lock_name, &self->face_writer, &already_running, &err);

	if (self->face_writer.native == 0 && already_running)
	{
		const bool read = df_face_database_open(&self->face_db, path, DF_FACE_DB_READ) &&
		                  df_face_database_load(&self->face_db, book);
		if (!read)
		{
			df_face_database_close(&self->face_db);
		}
		df_face_search_book_opened(faces, path, DF_BOOK_KEEPING_SHARED);
		return;
	}

	if (lock_st != DD_OK || self->face_writer.native == 0)
	{
		const dd_string why = err.text[0] != '\0' ? dd_string_cstr(err.text) : dd_status_name(lock_st);
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "The face database's writer could not be claimed: %.*s", (int)why.len,
		         (const char*)why.p);
		df_log(df_cs("df_database_open_faces"), df_cs(msg));
	}

	const bool kept = df_face_database_open(&self->face_db, path, DF_FACE_DB_WRITE) &&
	                  df_face_database_load(&self->face_db, book);
	if (!kept)
	{
		df_face_database_close(&self->face_db);
	}
	self->face_unsaved = false;
	self->face_written = 0;
	df_face_search_book_opened(faces, path, kept ? DF_BOOK_KEEPING_KEPT : DF_BOOK_KEEPING_MEMORY);
}

static void write_faces_whole(df_database* self)
{
	LD_CHECK(is_db_thread(self));

	struct df_face_search* faces = df_index_state_faces(self->state);
	df_book_write whole;
	df_book_write_init(&whole);

	if (df_face_book_whole(df_face_search_book(faces), &whole) == DD_OK &&
	    df_face_database_write(&self->face_db, &whole))
	{
		if (self->face_unsaved)
		{
			df_log(df_cs("write_faces_whole"), df_cs("The face book was written whole after a failed write"));
		}
		self->face_unsaved = false;
		self->face_written = whole.generation;
		df_face_search_book_written(faces, true);
		df_book_write_free(&whole);
		return;
	}

	df_book_write_free(&whole);
	if (!self->face_unsaved)
	{
		df_log(df_cs("write_faces_whole"),
		       df_cs("A change to the face book could not be written to the face database"));
	}
	self->face_unsaved = true;
	df_face_search_book_written(faces, false);
}

bool df_database_forget_face_book(df_database* self, uint64_t expected_generation)
{
	LD_CHECK(is_db_thread(self));
	df_face_search* faces = df_index_state_faces(self->state);
	if (!df_face_database_is_open(&self->face_db) || df_face_database_is_read_only(&self->face_db) ||
	    !df_face_book_clear(&faces->book, expected_generation))
	{
		return false;
	}
	/* Commit before acknowledging Forget. The snapshot generation also supersedes queued older writes. */
	write_faces_whole(self);
	return !self->face_unsaved;
}

void df_database_write_faces(df_database* self, const df_book_write* write)
{
	LD_CHECK(is_db_thread(self));
	if (!df_face_database_is_open(&self->face_db) || df_face_database_is_read_only(&self->face_db))
	{
		return;
	}
	if (write->generation != 0 && write->generation <= self->face_written)
	{
		return;
	}
	if (!self->face_unsaved && df_face_database_write(&self->face_db, write))
	{
		return;
	}
	write_faces_whole(self);
}

void df_database_close_faces(df_database* self)
{
	if (!df_face_database_is_open(&self->face_db) && self->face_writer.native == 0 && self->face_writer.second == 0)
	{
		return;
	}
	LD_CHECK(is_db_thread(self));
	df_face_database_close(&self->face_db);
	sys_instance_unlock(&self->face_writer);
}

void df_database_poll_faces(df_database* self)
{
	LD_CHECK(is_db_thread(self));
	struct df_face_search* faces = df_index_state_faces(self->state);

	if (self->face_unsaved)
	{
		if (df_face_database_is_open(&self->face_db) && !df_face_database_is_read_only(&self->face_db))
		{
			write_faces_whole(self);
		}
		return;
	}

	if (df_face_search_book_state(faces) != DF_BOOK_KEEPING_SHARED)
	{
		return;
	}

	char lock_buf[SYS_INSTANCE_NAME_MAX];
	const dd_string lock_name = face_writer_lock_name(self->face_path,
	                                                  dd_slice_u8_make((uint8_t*)lock_buf, sizeof lock_buf));
	sys_instance_lock claim = {0, 0};
	bool already_running = false;
	if (sys_instance_lock_acquire(lock_name, &claim, &already_running, NULL) == DD_OK && claim.native != 0)
	{
		df_face_database_close(&self->face_db);
		self->face_writer = claim;
		df_face_book* book = df_face_search_book(faces);
		const bool kept = df_face_database_open(&self->face_db, self->face_path, DF_FACE_DB_WRITE) &&
		                  df_face_database_load(&self->face_db, book);
		if (!kept)
		{
			df_face_database_close(&self->face_db);
		}
		self->face_unsaved = false;
		self->face_written = 0;
		df_face_search_book_opened(faces, self->face_path, kept ? DF_BOOK_KEEPING_KEPT : DF_BOOK_KEEPING_MEMORY);
		return;
	}

	if (!df_face_database_is_open(&self->face_db) &&
	    !df_face_database_open(&self->face_db, self->face_path, DF_FACE_DB_READ))
	{
		return;
	}
	if (df_face_database_changed_elsewhere(&self->face_db) &&
	    df_face_database_load(&self->face_db, df_face_search_book(faces)))
	{
		df_face_search_book_opened(faces, self->face_path, DF_BOOK_KEEPING_SHARED);
	}
}

/* ---- Web service cache and import history on index connection ------------------------------------------------ */

dd_status df_database_web_service_cache_get(const df_database* self, dd_string key, df_array* out_value)
{
	LD_CHECK(is_db_thread(self));
	df_array_clear(out_value);

	if (self->find_web_request == NULL)
	{
		return DD_OK;
	}

	stmt_bind_str(self->db, self->find_web_request, 1, key);
	dd_status st = DD_OK;
	while (stmt_read(self->db, self->find_web_request, NULL))
	{
		df_array_clear(out_value);
		const dd_string val = stmt_col_text(self->find_web_request, 0);
		if (val.len != 0)
		{
			st = df_array_append(out_value, dd_view_u8_make(val.p, val.len));
		}
	}
	stmt_reset(self->db, self->find_web_request);
	return st;
}

void df_database_web_service_cache_put(df_database* self, dd_string key, dd_string value)
{
	LD_CHECK(is_db_thread(self));

	if (!df_database_is_open(self))
	{
		return;
	}

	const uint32_t today = current_days();
	if (!db_begin(self->db))
	{
		return;
	}

	sqlite3_stmt* insert_req = stmt_prepare(
		self->db, df_cs("insert or replace into web_service_cache (key, value, created_date) values (?, ?, ?)"));
	if (insert_req != NULL)
	{
		stmt_bind_str(self->db, insert_req, 1, key);
		stmt_bind_str(self->db, insert_req, 2, value);
		stmt_bind_u32(self->db, insert_req, 3, today);
		stmt_exec(self->db, insert_req);
		stmt_finalize(self->db, &insert_req);
	}

	if (self->web_cache_pruned_day != today)
	{
		self->web_cache_pruned_day = today;
		sqlite3_stmt* delete_old = stmt_prepare(self->db,
		                                        df_cs("DELETE FROM web_service_cache where created_date < ?"));
		if (delete_old != NULL)
		{
			stmt_bind_i32(self->db, delete_old, 1, (int32_t)today - 7);
			stmt_exec(self->db, delete_old);
			stmt_finalize(self->db, &delete_old);
		}
	}

	db_exec(
		self->db,
		"DELETE FROM web_service_cache WHERE rowid IN (SELECT rowid FROM web_service_cache ORDER BY created_date DESC, rowid DESC LIMIT -1 OFFSET 1000);");

	(void)db_commit(self->db);
}

void df_database_load_item_imports(const df_database* self, df_item_import_set* out_imports)
{
	LD_CHECK(is_db_thread(self));
	if (df_database_is_open(self))
	{
		read_item_imports(self->db, out_imports);
	}
}

void df_database_write_item_imports(const df_database* self, const df_item_import_set* items)
{
	LD_CHECK(is_db_thread(self));
	if (!df_database_is_open(self))
	{
		return;
	}
	if (db_begin(self->db))
	{
		(void)insert_item_imports(self->db, items);
		(void)db_commit(self->db);
	}
}

/* ---- Thumbnails ---------------------------------------------------------------------------------------------- */

df_db_thumbnail df_database_load_thumbnail(const df_database* self, dd_string id)
{
	LD_CHECK(is_db_thread(self));

	df_db_thumbnail result;
	memset(&result, 0, sizeof result);

	if (self->find_thumbnail == NULL)
	{
		return result;
	}

	stmt_bind_str(self->db, self->find_thumbnail, 1, sys_path_folder(id));
	stmt_bind_str(self->db, self->find_thumbnail, 2, sys_path_file_name(id));

	if (stmt_read(self->db, self->find_thumbnail, NULL))
	{
		const dd_view_u8 thumb_bytes = stmt_col_blob(self->db, self->find_thumbnail, 0, NULL);
		const dd_view_u8 art_bytes = stmt_col_blob(self->db, self->find_thumbnail, 1, NULL);
		if (thumb_bytes.len != 0)
		{
			result.thumb = df_load_image_file(thumb_bytes);
		}
		if (art_bytes.len != 0)
		{
			result.cover_art = df_load_image_file(art_bytes);
		}
		result.last_indexed = sqlite3_column_int64(self->find_thumbnail, 2);
	}

	stmt_reset(self->db, self->find_thumbnail);
	return result;
}

df_db_thumbnail df_database_load_folder_thumbnail(const df_database* self, dd_string folder)
{
	LD_CHECK(is_db_thread(self));

	df_db_thumbnail result;
	memset(&result, 0, sizeof result);

	if (self->find_folder_thumbnail == NULL)
	{
		return result;
	}

	stmt_bind_str(self->db, self->find_folder_thumbnail, 1, folder);

	if (stmt_read(self->db, self->find_folder_thumbnail, NULL))
	{
		const dd_view_u8 thumb_bytes = stmt_col_blob(self->db, self->find_folder_thumbnail, 0, NULL);
		const dd_view_u8 art_bytes = stmt_col_blob(self->db, self->find_folder_thumbnail, 1, NULL);
		if (thumb_bytes.len != 0)
		{
			result.thumb = df_load_image_file(thumb_bytes);
		}
		if (art_bytes.len != 0)
		{
			result.cover_art = df_load_image_file(art_bytes);
		}
		result.last_indexed = sqlite3_column_int64(self->find_folder_thumbnail, 2);
	}

	stmt_reset(self->db, self->find_folder_thumbnail);
	return result;
}

df_thumbnail_request df_database_make_thumbnail_request(const df_item* item, uint64_t generation)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_u8_make((uint8_t*)path_buf, sizeof path_buf));

	df_thumbnail_request req;
	req.item_key = item->key;
	req.path = df_intern(path);
	req.folder = item->folder != NULL ? item->folder->path : dd_string_make(NULL, 0);
	req.generation = generation;
	req.is_folder = df_item_is_folder(item);
	req.has_thumbnail = (item->flags & DF_ITEM_HAS_THUMBNAIL) != 0;
	return req;
}

dd_status df_database_make_thumbnail_requests(const df_item_set* items, df_array* out_requests)
{
	LD_CHECK(df_is_ui_thread());
	const dd_status st = df_array_reserve(out_requests, out_requests->count + items->items.count);
	if (st != DD_OK)
	{
		return st;
	}

	for (size_t i = 0; i < items->items.count; i++)
	{
		const df_item* item = df_item_set_at(items, i);
		df_thumbnail_request* dst = (df_thumbnail_request*)df_array_push(out_requests);
		if (dst == NULL)
		{
			return DD_NO_MEMORY;
		}
		*dst = df_database_make_thumbnail_request(item, item->thumbnail_request_generation);
	}
	return DD_OK;
}

typedef struct df_folder_thumb_ctx
{
	const df_database* db;
	const df_thumbnail_request* request;
	df_array* results;
	bool* cover_art_loaded;
} df_folder_thumb_ctx;

static bool visit_folder_thumb(void* ctx, dd_string folder)
{
	df_folder_thumb_ctx* c = (df_folder_thumb_ctx*)ctx;
	df_db_thumbnail loaded = df_database_load_folder_thumbnail(c->db, folder);

	if (df_encoded_image_is_valid(loaded.thumb) || df_encoded_image_is_valid(loaded.cover_art))
	{
		if (df_encoded_image_is_valid(loaded.cover_art))
		{
			*c->cover_art_loaded = true;
		}
		df_thumbnail_result* r = (df_thumbnail_result*)df_array_push(c->results);
		if (r != NULL)
		{
			r->item_key = c->request->item_key;
			r->path = c->request->path;
			r->thumb = loaded.thumb;
			r->cover_art = loaded.cover_art;
			r->last_indexed = loaded.last_indexed;
			r->generation = c->request->generation;
		}
		else
		{
			df_db_thumbnail_free(&loaded);
		}
		return false;
	}

	df_db_thumbnail_free(&loaded);
	return !c->request->has_thumbnail;
}

static dd_status enumerate_folder_children(void* ctx, dd_string folder, df_array* out_folders)
{
	(void)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const dd_block* listing = NULL;
	const dd_status st = sys_listing_list(folder, df_setting()->show_hidden, &scratch, &pack, &listing, NULL);
	if (st == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; i++)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) != 0)
			{
				const dd_string name = sys_listing_name(listing, &entries[i]);
				char combined_buf[DF_PATH_CAP];
				const dd_string combined = path_combine(folder, name, dd_string_make(NULL, 0),
				                                        dd_slice_u8_make((uint8_t*)combined_buf, sizeof combined_buf));
				if (combined.len != 0)
				{
					dd_string* slot = (dd_string*)df_array_push(out_folders);
					if (slot != NULL)
					{
						*slot = df_intern(combined);
					}
				}
			}
		}
		if (pack.allocated)
		{
			dd_block_free(listing, df_alloc());
		}
	}

	dd_arena_free(&scratch);
	return DD_OK;
}

static sys_mutex g_db_perf_lock;

static inline void db_perf_add_u64(uint64_t* slot, uint64_t delta)
{
	sys_mutex_lock_exclusive(&g_db_perf_lock);
	*slot += delta;
	sys_mutex_unlock_exclusive(&g_db_perf_lock);
}

void df_database_load_thumbnails(const df_database* self, struct df_index_state* index, const df_array* requests)
{
	LD_CHECK(is_db_thread(self));

	df_db_counters* perf = df_db_perf();
	db_perf_add_u64(&perf->read_batches, 1);
	const uint64_t t0 = sys_monotonic_ns();

	bool cover_art_loaded = false;
	df_array results;
	df_array_init(&results, sizeof(df_thumbnail_result));
	(void)df_array_reserve(&results, requests->count);

	for (size_t i = 0; i < requests->count; i++)
	{
		if (df_app_is_closing())
		{
			break;
		}

		const df_thumbnail_request* request = (const df_thumbnail_request*)df_array_at(requests, i);
		if (request->is_folder)
		{
			df_folder_thumb_ctx ctx = {self, request, &results, &cover_art_loaded};
			df_database_test_visit_folder_thumbnail_candidates(request->folder, visit_folder_thumb, &ctx,
			                                                   enumerate_folder_children, NULL);
		}
		else
		{
			df_db_thumbnail loaded = df_database_load_thumbnail(self, request->path);
			if (df_encoded_image_is_valid(loaded.cover_art))
			{
				cover_art_loaded = true;
			}
			df_thumbnail_result* r = (df_thumbnail_result*)df_array_push(&results);
			if (r != NULL)
			{
				r->item_key = request->item_key;
				r->path = request->path;
				r->thumb = loaded.thumb;
				r->cover_art = loaded.cover_art;
				r->last_indexed = loaded.last_indexed;
				r->generation = request->generation;
			}
			else
			{
				df_db_thumbnail_free(&loaded);
			}
		}
	}

	const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / UINT64_C(1000);
	db_perf_add_u64(&perf->read_us, elapsed_us);
	df_perf_max_u32(&perf->read_max_us, (uint32_t)elapsed_us);
	db_perf_add_u64(&perf->thumbnails_read, results.count);

	df_index_state_publish_thumbnails(index, &results, cover_art_loaded);
}

/* ---- Batched writes ------------------------------------------------------------------------------------------ */

static void free_write_batch(df_array* writes)
{
	for (size_t i = 0; i < writes->count; i++)
	{
		df_item_db_write* w = (df_item_db_write*)df_array_at(writes, i);
		df_item_db_write_free(w);
	}
	df_array_free(writes);
}

void df_database_perform_writes(df_database* self)
{
	LD_CHECK(is_db_thread(self));

	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	df_index_state_take_db_writes(self->state, &writes);
	df_database_perform_writes_batch(self, &writes);

	struct df_face_search* faces = df_index_state_faces(self->state);
	if (faces != NULL)
	{
		df_array book_writes;
		df_array_init(&book_writes, sizeof(df_book_write));
		df_face_search_take_book_writes(faces, &book_writes);
		for (size_t i = 0; i < book_writes.count; i++)
		{
			df_book_write* bw = (df_book_write*)df_array_at(&book_writes, i);
			df_database_write_faces(self, bw);
			df_book_write_free(bw);
		}
		df_array_free(&book_writes);
	}

	if (df_database_is_open(self))
	{
		const uint32_t today = current_days();
		if (self->optimized_day != today)
		{
			self->optimized_day = today;
			db_exec(self->db, "PRAGMA optimize;");
		}
	}
}

void df_database_perform_writes_batch(const df_database* self, df_array* writes)
{
	LD_CHECK(is_db_thread(self));

	if (!df_database_is_open(self) || writes->count == 0)
	{
		free_write_batch(writes);
		return;
	}

	const uint32_t today = current_days();
	df_db_counters* perf = df_db_perf();
	db_perf_add_u64(&perf->write_batches, 1);
	db_perf_add_u64(&perf->items_written, writes->count);
	const uint64_t t0 = sys_monotonic_ns();

	if (!db_begin(self->db))
	{
		free_write_batch(writes);
		return;
	}

	sqlite3_stmt* insert_props = stmt_prepare(
		self->db,
		df_cs("insert into item_properties (folder, name, properties, crc, media_position, last_scanned, last_indexed, "
	          "phash, phash90, phash180, phash270) values (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
	          "on conflict(folder, name) do update set properties = excluded.properties, "
	          "crc = coalesce(excluded.crc, item_properties.crc), "
	          "phash = coalesce(excluded.phash, item_properties.phash), "
	          "phash90 = coalesce(excluded.phash90, item_properties.phash90), "
	          "phash180 = coalesce(excluded.phash180, item_properties.phash180), "
	          "phash270 = coalesce(excluded.phash270, item_properties.phash270), "
	          "media_position = coalesce(excluded.media_position, item_properties.media_position), "
	          "last_scanned = excluded.last_scanned, last_indexed = excluded.last_indexed"));
	sqlite3_stmt* update_metadata_scanned = stmt_prepare(
		self->db, df_cs("update item_properties set last_scanned = ?, last_indexed = ? where folder = ? and name = ?"));
	sqlite3_stmt* previous_properties =
		stmt_prepare(self->db, df_cs("select properties from item_properties where folder=? and name=?"));
	sqlite3_stmt* update_crc = stmt_prepare(self->db,
	                                        df_cs("update item_properties set crc = ? where folder=? and name=?"));
	sqlite3_stmt* update_phash = stmt_prepare(
		self->db,
		df_cs(
			"update item_properties set phash = ?, phash90 = ?, phash180 = ?, phash270 = ? where folder=? and name=?"));
	sqlite3_stmt* clear_hashes = stmt_prepare(
		self->db,
		df_cs(
			"update item_properties set crc = null, phash = null, phash90 = null, phash180 = null, phash270 = null where folder=? and name=?"));
	sqlite3_stmt* update_media_position =
		stmt_prepare(self->db, df_cs("update item_properties set media_position = ? where folder=? and name=?"));
	sqlite3_stmt* ensure_thumbnail_owner =
		stmt_prepare(self->db, df_cs("insert into item_properties (folder, name, last_indexed) values (?, ?, ?) "
	                                 "on conflict(folder, name) do nothing"));
	sqlite3_stmt* insert_thumbnails = stmt_prepare(
		self->db,
		df_cs("insert into item_thumbnails (folder, name, bitmap, cover_art, last_scanned) values (?, ?, ?, ?, ?) "
	          "on conflict(folder, name) do update set bitmap = coalesce(excluded.bitmap, item_thumbnails.bitmap), "
	          "cover_art = excluded.cover_art, last_scanned = case when excluded.bitmap is null "
	          "then item_thumbnails.last_scanned else excluded.last_scanned end"));
	sqlite3_stmt* update_properties =
		stmt_prepare(self->db, df_cs("update item_properties set properties = ? where folder = ? and name = ?"));

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);

	struct df_face_search* faces = df_index_state_faces(self->state);
	const uint64_t current_faces_session = faces != NULL ? df_face_search_session(faces) : 0;

	for (size_t idx = 0; idx < writes->count; idx++)
	{
		df_item_db_write* write = (df_item_db_write*)df_array_at(writes, idx);
		const dd_string folder = sys_path_folder(write->path);
		const dd_string name = sys_path_file_name(write->path);

		if (write->clear_hashes)
		{
			stmt_bind_str(self->db, clear_hashes, 1, folder);
			stmt_bind_str(self->db, clear_hashes, 2, name);
			stmt_exec(self->db, clear_hashes);
			stmt_reset(self->db, clear_hashes);
		}

		if (write->has_md || write->clear_md)
		{
			(void)df_metadata_packer_reset_to_header(&packer);
			if (write->has_md)
			{
				(void)df_metadata_packer_pack(&packer, &write->md);
			}

			stmt_bind_str(self->db, previous_properties, 1, folder);
			stmt_bind_str(self->db, previous_properties, 2, name);
			bool read_ok = true;
			if (stmt_read(self->db, previous_properties, &read_ok))
			{
				const dd_view_u8 prev = stmt_col_blob(self->db, previous_properties, 0, &read_ok);
				if (read_ok)
				{
					df_metadata_preserve_unknown_properties(&packer, prev);
				}
			}
			stmt_reset(self->db, previous_properties);

			stmt_bind_str(self->db, insert_props, 1, folder);
			stmt_bind_str(self->db, insert_props, 2, name);
			stmt_bind_blob(self->db, insert_props, 3, df_metadata_packer_cdata(&packer));

			if (write->has_crc32c)
			{
				stmt_bind_i32(self->db, insert_props, 4, (int32_t)write->crc32c);
			}
			else
			{
				stmt_bind_null(self->db, insert_props, 4);
			}

			const bool has_med_pos = write->has_media_position || (write->has_md && write->md.media_position != 0.0);
			const double med_pos = write->has_media_position ? write->media_position : write->md.media_position;
			if (has_med_pos)
			{
				stmt_bind_i32(self->db, insert_props, 5, (int32_t)med_pos);
			}
			else
			{
				stmt_bind_null(self->db, insert_props, 5);
			}

			stmt_bind_i64(self->db, insert_props, 6, write->has_metadata_scanned ? write->metadata_scanned : 0);
			stmt_bind_u32(self->db, insert_props, 7, today);

			if (write->has_phash)
			{
				for (int turn = 0; turn < 4; turn++)
				{
					stmt_bind_i64(self->db, insert_props, 8 + turn, (int64_t)write->phash.h[turn]);
				}
			}
			else
			{
				for (int turn = 0; turn < 4; turn++)
				{
					stmt_bind_null(self->db, insert_props, 8 + turn);
				}
			}

			stmt_exec(self->db, insert_props);
			stmt_reset(self->db, insert_props);

			write->has_crc32c = false;
			write->has_phash = false;
			write->has_metadata_scanned = false;
			write->has_media_position = false;

			df_index_state_record_item_saved(self->state);
		}

		const bool write_faces = write->has_faces && write->faces_session == current_faces_session;
		if (write_faces || write->has_restamp_faces)
		{
			stmt_bind_str(self->db, previous_properties, 1, folder);
			stmt_bind_str(self->db, previous_properties, 2, name);
			df_array current;
			df_array_init(&current, sizeof(uint8_t));
			bool read_ok = true;
			if (stmt_read(self->db, previous_properties, &read_ok))
			{
				const dd_view_u8 data = stmt_col_blob(self->db, previous_properties, 0, &read_ok);
				if (read_ok && data.len != 0)
				{
					(void)df_array_append(&current, data);
				}
			}
			stmt_reset(self->db, previous_properties);

			if (current.count != 0)
			{
				df_array updated;
				df_array_init(&updated, sizeof(uint8_t));
				bool changed = false;

				if (write_faces)
				{
					const dd_view_u8 face_bytes = write->faces != NULL ? df_bytes_view(write->faces)
					                                                   : dd_view_u8_make(NULL, 0);
					if (df_metadata_replace_blob_property(df_array_bytes(&current), (uint16_t)DF_CACHE_FACES,
					                                      face_bytes.len != 0, face_bytes, &updated) == DD_OK)
					{
						df_array_free(&current);
						current = updated;
						df_array_init(&updated, sizeof(uint8_t));
						changed = true;
					}
				}

				if (write->has_restamp_faces)
				{
					dd_view_u8 found;
					bool has_found = false;
					if (df_metadata_find_blob_property(df_array_bytes(&current), (uint16_t)DF_CACHE_FACES, &found,
					                                   &has_found) == DD_OK &&
					    has_found)
					{
						df_faces_record record;
						df_faces_record_init(&record);
						if (df_faces_unpack_record(found, &record) == DD_OK &&
						    record.stamp == write->restamp_faces.from)
						{
							record.stamp = write->restamp_faces.to;
							if (write->restamp_faces.orientation_from != write->restamp_faces.orientation_to)
							{
								df_faces_turn_record(&record, write->restamp_faces.orientation_from,
								                     write->restamp_faces.orientation_to);
							}
							df_array repacked;
							df_array_init(&repacked, sizeof(uint8_t));
							if (df_faces_pack_record(&record, &repacked) == DD_OK &&
							    df_metadata_replace_blob_property(df_array_bytes(&current), (uint16_t)DF_CACHE_FACES,
							                                      true, df_array_bytes(&repacked), &updated) == DD_OK)
							{
								df_array_free(&current);
								current = updated;
								df_array_init(&updated, sizeof(uint8_t));
								changed = true;
							}
							df_array_free(&repacked);
						}
						df_faces_record_free(&record);
					}
				}

				if (changed)
				{
					stmt_bind_blob(self->db, update_properties, 1, df_array_bytes(&current));
					stmt_bind_str(self->db, update_properties, 2, folder);
					stmt_bind_str(self->db, update_properties, 3, name);
					stmt_exec(self->db, update_properties);
					stmt_reset(self->db, update_properties);
				}

				df_array_free(&updated);
			}

			df_array_free(&current);
		}

		if (write->has_metadata_scanned)
		{
			stmt_bind_i64(self->db, update_metadata_scanned, 1, write->metadata_scanned);
			stmt_bind_u32(self->db, update_metadata_scanned, 2, today);
			stmt_bind_str(self->db, update_metadata_scanned, 3, folder);
			stmt_bind_str(self->db, update_metadata_scanned, 4, name);
			stmt_exec(self->db, update_metadata_scanned);
			stmt_reset(self->db, update_metadata_scanned);
		}

		if (write->has_crc32c)
		{
			stmt_bind_i32(self->db, update_crc, 1, (int32_t)write->crc32c);
			stmt_bind_str(self->db, update_crc, 2, folder);
			stmt_bind_str(self->db, update_crc, 3, name);
			stmt_exec(self->db, update_crc);
			stmt_reset(self->db, update_crc);
		}

		if (write->has_phash)
		{
			for (int turn = 0; turn < 4; turn++)
			{
				stmt_bind_i64(self->db, update_phash, 1 + turn, (int64_t)write->phash.h[turn]);
			}
			stmt_bind_str(self->db, update_phash, 5, folder);
			stmt_bind_str(self->db, update_phash, 6, name);
			stmt_exec(self->db, update_phash);
			stmt_reset(self->db, update_phash);

			if (sqlite3_changes(self->db) == 0)
			{
				db_perf_add_u64(&df_index_perf()->phash_unwritten, 1);
			}
		}

		if (write->has_media_position)
		{
			stmt_bind_i32(self->db, update_media_position, 1, (int32_t)write->media_position);
			stmt_bind_str(self->db, update_media_position, 2, folder);
			stmt_bind_str(self->db, update_media_position, 3, name);
			stmt_exec(self->db, update_media_position);
			stmt_reset(self->db, update_media_position);
		}

		if (df_encoded_image_is_valid(write->thumb) || df_encoded_image_is_valid(write->cover_art))
		{
			/* Cleanup removes orphan thumbnails. A first decode can succeed without any readable properties. */
			if (!write->has_md && !write->clear_md)
			{
				stmt_bind_str(self->db, ensure_thumbnail_owner, 1, folder);
				stmt_bind_str(self->db, ensure_thumbnail_owner, 2, name);
				stmt_bind_u32(self->db, ensure_thumbnail_owner, 3, today);
				stmt_exec(self->db, ensure_thumbnail_owner);
				stmt_reset(self->db, ensure_thumbnail_owner);
			}
			stmt_bind_str(self->db, insert_thumbnails, 1, folder);
			stmt_bind_str(self->db, insert_thumbnails, 2, name);
			if (df_encoded_image_is_valid(write->thumb))
			{
				stmt_bind_blob(self->db, insert_thumbnails, 3, df_encoded_image_data(write->thumb));
			}
			else
			{
				stmt_bind_null(self->db, insert_thumbnails, 3);
			}
			if (df_encoded_image_is_valid(write->cover_art))
			{
				stmt_bind_blob(self->db, insert_thumbnails, 4, df_encoded_image_data(write->cover_art));
			}
			else
			{
				stmt_bind_null(self->db, insert_thumbnails, 4);
			}
			stmt_bind_i64(self->db, insert_thumbnails, 5, write->has_thumb_scanned ? write->thumb_scanned : 0);
			stmt_exec(self->db, insert_thumbnails);
			stmt_reset(self->db, insert_thumbnails);

			db_perf_add_u64(&perf->thumbs_written, 1);
			df_index_state_record_thumb_saved(self->state);
		}
	}

	df_metadata_packer_free(&packer);
	stmt_finalize(self->db, &insert_props);
	stmt_finalize(self->db, &update_metadata_scanned);
	stmt_finalize(self->db, &previous_properties);
	stmt_finalize(self->db, &update_crc);
	stmt_finalize(self->db, &update_phash);
	stmt_finalize(self->db, &clear_hashes);
	stmt_finalize(self->db, &update_media_position);
	stmt_finalize(self->db, &ensure_thumbnail_owner);
	stmt_finalize(self->db, &insert_thumbnails);
	stmt_finalize(self->db, &update_properties);

	(void)db_commit(self->db);
	free_write_batch(writes);

	const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / UINT64_C(1000);
	db_perf_add_u64(&perf->write_us, elapsed_us);
	df_perf_max_u32(&perf->write_max_us, (uint32_t)elapsed_us);

	sys_file_info db_info;
	if (sys_path_info(self->db_path, &db_info, NULL) == DD_OK)
	{
		df_index_state_set_database_stats(self->state, db_info.size, self->db_path);
	}
}

dd_status df_database_maintenance(df_database* self, bool is_reset, dd_error* error)
{
	LD_CHECK(is_db_thread(self));

	if (self->db_path.len == 0)
	{
		/* The database never opened, so there is no file to vacuum, delete or reopen. */
		return dd_fail(error, DD_NOT_FOUND, df_cs("Index database is not open"));
	}

	if (is_reset)
	{
		df_database_close(self);

		const dd_status del_st = delete_database_files(self, error);
		if (del_st != DD_OK)
		{
			/* Reopening the database that could not be deleted leaves the user where they started. */
			(void)df_database_reopen(self, NULL);
			return del_st;
		}

		sys_atomic_store_u32(&g_db_fails, 0);

		/* Discard writes queued against the old database. */
		df_array stale_writes;
		df_array_init(&stale_writes, sizeof(df_item_db_write));
		df_index_state_take_db_writes(self->state, &stale_writes);
		free_write_batch(&stale_writes);

		const dd_status open_st = df_database_reopen(self, error);
		if (open_st != DD_OK)
		{
			return open_st;
		}
	}

	if (self->db == NULL)
	{
		return dd_fail(error, DD_NOT_FOUND, df_cs("Index database is not open"));
	}

	db_exec(self->db, "vacuum;");

	sys_file_info db_info;
	if (sys_path_info(self->db_path, &db_info, NULL) == DD_OK)
	{
		df_index_state_set_database_stats(self->state, db_info.size, self->db_path);
	}

	df_database_close(self);
	return df_database_reopen(self, error);
}
