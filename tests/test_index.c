// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Index and database tests (part 1). Verifies the SQLite cache schema and storage,
// item property and metadata caching, SID tune length, collection roots and exclusions,
// thumbnail reload/write suppression, face record restamping, and duplicate/presence detection.

#include "app.h"
#include "app_perf.h"
#include "app_resources.h"
#include "app_util.h"
#include "av_sid.h"
#include "crypto.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "metadata.h"
#include "model.h"
#include "model_dates.h"
#include "model_db.h"
#include "model_db_pack.h"
#include "model_display.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_index_duplicates.h"
#include "model_index_internal.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_related.h"
#include "model_search.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_view.h"

#include <math.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

/* ---- Shared helpers ------------------------------------------------------------------------------------------ */

static int64_t make_date(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	const txt_day d = {year, month, day, hour, minute, second};
	return (int64_t)txt_date_from_day(d).intervals;
}

static int64_t make_date_ymd(int32_t year, int32_t month, int32_t day)
{
	return make_date(year, month, day, 0, 0, 0);
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string replace_ext(dd_string path, dd_string new_ext, dd_slice_u8 out)
{
	const dd_string old_ext = sys_path_extension(path);
	const size_t stem_len = path.len - old_ext.len;
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s%.*s", (int)stem_len, (const char*)path.p, (int)new_ext.len,
	                       (const char*)new_ext.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string make_db_path_for(dd_string index_path, dd_slice_u8 out)
{
	return replace_ext(index_path, df_cs(".db"), out);
}

static bool copy_file_test(dd_string src, dd_string dst)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result res;
	memset(&res, 0, sizeof res);
	const dd_status s = sys_copy_file(src, dst, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return s == DD_OK && !res.cancelled;
}

static bool move_file_test(dd_string src, dd_string dst)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result res;
	memset(&res, 0, sizeof res);
	const dd_status s = sys_move_item(src, dst, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return s == DD_OK && !res.cancelled;
}

static bool delete_path_test(dd_string path)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result res;
	memset(&res, 0, sizeof res);
	const dd_view_string paths = {&path, 1};
	const dd_status s = sys_delete_items(paths, SYS_DELETE_PERMANENT, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return s == DD_OK && !res.cancelled;
}

static bool path_exists_test(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static uint32_t file_crc32_test(dd_string path)
{
	df_array bytes;
	df_array_init(&bytes, 1);
	uint32_t crc = 0;
	if (df_test_read_file(path, &bytes) == DD_OK)
	{
		crc = df_crc32c(df_array_bytes(&bytes));
	}
	df_array_free(&bytes);
	return crc;
}

static bool load_item_test(df_index_state* index, dd_string path, bool load_thumb, df_item* out_item)
{
	memset(out_item, 0, sizeof *out_item);
	const dd_string folder_path = sys_path_folder(path);
	const dd_string file_name = sys_path_file_name(path);
	const df_validate_folder_result node = df_index_state_validate_folder(index, folder_path, true, sys_utc_now());
	if (node.folder == NULL)
	{
		return false;
	}
	const df_file_type_ref ft = df_files_file_type_from_name(file_name);
	df_index_state_scan_item(index, node.folder, path, load_thumb, load_thumb, false, false, df_item_key(path), false,
	                         ft, false, false, false, NULL, 0);
	df_index_folder_release(node.folder);

	const df_index_folder* updated = df_index_items_find(&index->items, folder_path);
	if (updated == NULL)
	{
		return false;
	}
	const df_index_file* file = df_index_folder_find_file(updated, file_name);
	if (file == NULL)
	{
		df_index_folder_release(updated);
		return false;
	}
	df_item_init_file(out_item, updated, file);
	/* Keep updated retained in out_item->folder; caller releases with df_index_folder_release(out_item->folder). */
	return true;
}

static df_db_item make_cached_db_item(dd_string name, int64_t scanned, int64_t taken, dd_string person)
{
	df_db_item item;
	memset(&item, 0, sizeof item);
	item.path = df_intern(name);
	item.metadata_scanned = scanned;
	item.has_metadata = true;
	item.metadata = df_item_metadata_empty();
	item.metadata.file_name = df_interned_of(item.path);
	if (taken != 0)
	{
		df_date_pack_add(&item.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, taken, DF_DATE_PACK_NO_OFFSET);
	}
	if (person.len > 0)
	{
		char quoted[DF_LINE_CAP];
		const dd_string q = df_quote_term_value(person, dd_slice_of((uint8_t*)quoted, sizeof quoted));
		item.metadata.people = df_interned_of(q);
	}
	return item;
}

static bool query_schema_text(dd_test* t, sqlite3* db, const char* sql, dd_slice_u8 out, dd_string* out_text)
{
	sqlite3_stmt* stmt = NULL;
	const int prep = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
	if (prep != SQLITE_OK || sqlite3_step(stmt) != SQLITE_ROW)
	{
		if (stmt != NULL)
		{
			sqlite3_finalize(stmt);
		}
		dd_test_failed_at(t, __FILE__, __LINE__, sqlite3_errmsg(db));
		return false;
	}
	const unsigned char* text = sqlite3_column_text(stmt, 0);
	const dd_string view = text == NULL ? df_string_empty() : df_cs((const char*)text);
	*out_text = df_text_copy(out, view);
	sqlite3_finalize(stmt);
	return true;
}

static bool read_test_cached_properties(dd_test* t, sqlite3* db, dd_string path, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	sqlite3_stmt* handle = NULL;
	const int prepared = sqlite3_prepare_v2(db, "select properties from item_properties where folder=? and name=?", -1,
	                                        &handle, NULL);
	const dd_string folder = sys_path_folder(path);
	const dd_string name = sys_path_file_name(path);
	if (prepared != SQLITE_OK ||
	    sqlite3_bind_text(handle, 1, (const char*)folder.p, (int)folder.len, SQLITE_TRANSIENT) != SQLITE_OK ||
	    sqlite3_bind_text(handle, 2, (const char*)name.p, (int)name.len, SQLITE_TRANSIENT) != SQLITE_OK ||
	    sqlite3_step(handle) != SQLITE_ROW)
	{
		if (handle != NULL)
		{
			sqlite3_finalize(handle);
		}
		dd_test_failed_at(t, __FILE__, __LINE__, sqlite3_errmsg(db));
		return false;
	}
	const int size = sqlite3_column_bytes(handle, 0);
	const uint8_t* bytes = (const uint8_t*)sqlite3_column_blob(handle, 0);
	if (size > 0 && bytes != NULL)
	{
		(void)df_array_append(out_bytes, dd_view_u8_make(bytes, (size_t)size));
	}
	sqlite3_finalize(handle);
	return true;
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

// Issue #87 - an index maintenance reader owns a copy of the size and path for the same publication.
static void should_keep_a_database_stats_snapshot_after_the_index_changes(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	char path[] = "first-index.db";
	df_index_state_set_database_stats(&index, UINT64_C(5000000000), df_cs(path));
	path[0] = 'X';
	df_index_database_stats snapshot;
	df_index_state_get_database_stats(&index, &snapshot);
	df_index_state_set_database_stats(&index, 3, df_cs("second-index.db"));

	df_expect_u64_eq(t, UINT64_C(5000000000), snapshot.size, "the old size is still held", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("first-index.db"), df_cs(snapshot.path), "and so is its matching path", __FILE__,
	                  __LINE__);
	df_index_state_get_database_stats(&index, &snapshot);
	df_expect_u64_eq(t, 3, snapshot.size, "the new size is visible", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("second-index.db"), df_cs(snapshot.path), "with its new path", __FILE__, __LINE__);

	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

static void should_create_database_schema(dd_test* t)
{
	sqlite3_initialize();

	uint8_t db_buf[DF_PATH_CAP];
	const dd_string database_path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
	char db_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), database_path);

	sqlite3* raw_db = NULL;
	const int open_result = sqlite3_open(db_cstr, &raw_db);
	if (!DD_EXPECT(t, open_result == SQLITE_OK && raw_db != NULL))
	{
		if (raw_db != NULL)
		{
			sqlite3_close(raw_db);
		}
		return;
	}

	const dd_view_u8 resource = df_load_app_resource(DF_RESOURCE_SQL);
	df_array schema_buf;
	df_array_init(&schema_buf, 1);
	if (!DD_EXPECT(t, df_array_append(&schema_buf, resource) == DD_OK))
	{
		df_array_free(&schema_buf);
		sqlite3_close(raw_db);
		return;
	}
	const uint8_t nul = 0;
	(void)df_array_append(&schema_buf, dd_view_u8_make(&nul, 1));
	const int exec_rc = sqlite3_exec(raw_db, (const char*)schema_buf.p, NULL, NULL, NULL);
	df_array_free(&schema_buf);
	if (!DD_EXPECT(t, exec_rc == SQLITE_OK))
	{
		sqlite3_close(raw_db);
		return;
	}

	uint8_t qbuf[2048];
	dd_string qres = df_string_empty();

	if (query_schema_text(t, raw_db, "PRAGMA journal_mode", dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_bool_eq(t, true, qres.len > 0, "schema leaves journal mode to the database owner", __FILE__,
		                  __LINE__);
	}
	if (query_schema_text(t, raw_db, "PRAGMA synchronous", dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("1"), qres, "schema synchronous mode", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db,
	                      "SELECT group_concat(name, ',') FROM (SELECT name FROM sqlite_schema "
	                      "WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name)",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("item_imports,item_properties,item_thumbnails,web_service_cache"), qres,
		                   "schema tables", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db, "SELECT group_concat(name, ',') FROM pragma_table_info('item_properties')",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("folder,name,properties,hash,media_position,flag,crc,last_scanned,last_indexed"),
		                   qres, "item_properties columns", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db, "SELECT group_concat(name, ',') FROM pragma_table_info('item_thumbnails')",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("folder,name,bitmap,cover_art,last_scanned"), qres, "item_thumbnails columns",
		                   __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db, "SELECT group_concat(name, ',') FROM pragma_table_info('web_service_cache')",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("key,created_date,value"), qres, "web_service_cache columns", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db, "SELECT group_concat(name, ',') FROM pragma_table_info('item_imports')",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("name,modified,size,imported"), qres, "item_imports columns", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db,
	                      "SELECT group_concat(name, ',') FROM "
	                      "(SELECT name FROM pragma_table_info('item_properties') WHERE pk > 0 ORDER BY pk)",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("folder,name"), qres, "item_properties primary key", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db,
	                      "SELECT group_concat(name, ',') FROM "
	                      "(SELECT name FROM pragma_table_info('item_thumbnails') WHERE pk > 0 ORDER BY pk)",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("folder,name"), qres, "item_thumbnails primary key", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db,
	                      "SELECT group_concat(name, ',') FROM "
	                      "(SELECT name FROM pragma_table_info('web_service_cache') WHERE pk > 0 ORDER BY pk)",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("key"), qres, "web_service_cache primary key", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db,
	                      "SELECT group_concat(name, ',') FROM "
	                      "(SELECT name FROM pragma_table_info('item_imports') WHERE pk > 0 ORDER BY pk)",
	                      dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("name,modified,size"), qres, "item_imports primary key", __FILE__, __LINE__);
	}
	if (query_schema_text(t, raw_db, "PRAGMA integrity_check", dd_slice_of(qbuf, sizeof qbuf), &qres))
	{
		df_expect_text_ieq(t, df_cs("ok"), qres, "schema integrity", __FILE__, __LINE__);
	}

	sqlite3_close(raw_db);
}

static void should_open_database_in_wal_mode(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t idx_buf[DF_PATH_CAP];
	uint8_t db_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(db_buf, sizeof db_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	const dd_string idx_folder = sys_path_folder(index_path);
	const dd_string idx_stem = df_index_path_stem(sys_path_file_name(index_path));
	(void)df_database_open(&db, idx_folder, idx_stem, NULL);
	df_database_close(&db);
	df_database_destroy(&db);

	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);

	char db_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
	sqlite3* raw = NULL;
	if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
	{
		if (raw != NULL)
		{
			sqlite3_close(raw);
		}
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	sqlite3_stmt* stmt = NULL;
	if (!DD_EXPECT(t, sqlite3_prepare_v2(raw, "PRAGMA journal_mode", -1, &stmt, NULL) == SQLITE_OK))
	{
		sqlite3_close(raw);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_expect_i32_eq(t, SQLITE_ROW, sqlite3_step(stmt), "journal mode row", __FILE__, __LINE__);
	const unsigned char* text = sqlite3_column_text(stmt, 0);
	df_expect_text_ieq(t, df_cs("wal"), text != NULL ? df_cs((const char*)text) : df_string_empty(),
	                   "database owner selects WAL", __FILE__, __LINE__);
	sqlite3_finalize(stmt);
	sqlite3_close(raw);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void assert_fallback_open_helper(dd_test* t, dd_string index_path, const char* label)
{
	struct
	{
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state_init(&storage->index, &locations);

	df_database_test_fail_next_journal_probe(SQLITE_IOERR_SHMOPEN);
	df_database db;
	df_database_init(&db, &storage->index);
	const dd_string idx_folder = sys_path_folder(index_path);
	const dd_string idx_stem = df_index_path_stem(sys_path_file_name(index_path));
	(void)df_database_open(&db, idx_folder, idx_stem, NULL);
	char msg[256];
	(void)snprintf(msg, sizeof msg, "%s opens after shared-memory failure", label);
	df_expect_bool_eq(t, true, df_database_is_open(&db), msg, __FILE__, __LINE__);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);

	uint8_t db_buf[DF_PATH_CAP];
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(db_buf, sizeof db_buf));
	char db_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);

	sqlite3* raw = NULL;
	if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
	{
		if (raw != NULL)
		{
			sqlite3_close(raw);
		}
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	sqlite3_stmt* mode = NULL;
	if (DD_EXPECT(t, sqlite3_prepare_v2(raw, "PRAGMA journal_mode", -1, &mode, NULL) == SQLITE_OK))
	{
		df_expect_i32_eq(t, SQLITE_ROW, sqlite3_step(mode), "journal mode row", __FILE__, __LINE__);
		const unsigned char* text = sqlite3_column_text(mode, 0);
		(void)snprintf(msg, sizeof msg, "%s stays in rollback journal mode", label);
		df_expect_text_ieq(t, df_cs("delete"), text != NULL ? df_cs((const char*)text) : df_string_empty(), msg,
		                   __FILE__, __LINE__);
		sqlite3_finalize(mode);
	}

	const int write_rc = sqlite3_exec(
		raw, "BEGIN; INSERT OR REPLACE INTO web_service_cache VALUES ('probe', 1, 'ok'); COMMIT;", NULL, NULL, NULL);
	df_expect_i32_eq(t, SQLITE_OK, write_rc, "fallback database writable", __FILE__, __LINE__);
	sqlite3_close(raw);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_keep_rollback_journal_schema_initialization(dd_test* t)
{
	struct
	{
		uint8_t db_buf[DF_PATH_CAP];
		char db_cstr[DF_PATH_CAP];
		uint8_t fresh_buf[DF_PATH_CAP];
		uint8_t rb_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	sqlite3_initialize();

	const dd_string database_path = df_test_temps_next_path(df_cs(".db"),
	                                                        dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	(void)df_text_copy(dd_slice_of((uint8_t*)storage->db_cstr, sizeof storage->db_cstr), database_path);

	sqlite3* raw_db = NULL;
	if (!DD_EXPECT(t, sqlite3_open(storage->db_cstr, &raw_db) == SQLITE_OK && raw_db != NULL))
	{
		if (raw_db != NULL)
		{
			sqlite3_close(raw_db);
		}
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_expect_i32_eq(t, SQLITE_OK, df_database_test_set_journal_mode(raw_db, df_cs("DELETE")),
	                 "rollback journal can be selected", __FILE__, __LINE__);

	const dd_view_u8 resource = df_load_app_resource(DF_RESOURCE_SQL);
	df_array schema_buf;
	df_array_init(&schema_buf, 1);
	(void)df_array_append(&schema_buf, resource);
	const uint8_t nul = 0;
	(void)df_array_append(&schema_buf, dd_view_u8_make(&nul, 1));
	const int exec_rc = sqlite3_exec(raw_db, (const char*)schema_buf.p, NULL, NULL, NULL);
	df_expect_i32_eq(t, SQLITE_OK, exec_rc, "execute schema after rollback selection", __FILE__, __LINE__);

	uint8_t qbuf[128];
	dd_string retained_mode = df_string_empty();
	if (query_schema_text(t, raw_db, "PRAGMA journal_mode", dd_slice_of(qbuf, sizeof qbuf), &retained_mode))
	{
		df_expect_bool_eq(t, true, retained_mode.len > 0, "schema creation keeps a journal mode selected by SQLite",
		                  __FILE__, __LINE__);
	}
	sqlite3_close(raw_db);

	sqlite3* memory = NULL;
	if (DD_EXPECT(t, sqlite3_open(":memory:", &memory) == SQLITE_OK && memory != NULL))
	{
		df_expect_bool_eq(t, true, df_database_test_set_journal_mode(memory, df_cs("WAL")) != SQLITE_OK,
		                  "failure to establish the requested mode is reported", __FILE__, __LINE__);
		sqlite3_close(memory);
	}

	const dd_string fresh_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->fresh_buf, sizeof storage->fresh_buf));
	assert_fallback_open_helper(t, fresh_path, "fresh database");

	uint8_t rb_db_buf[DF_PATH_CAP];
	const dd_string rollback_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                        dd_slice_of(storage->rb_buf, sizeof storage->rb_buf));
	const dd_string rollback_db_path = make_db_path_for(rollback_path, dd_slice_of(rb_db_buf, sizeof rb_db_buf));
	char rb_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)rb_cstr, sizeof rb_cstr), rollback_db_path);
	sqlite3* rb_raw = NULL;
	if (DD_EXPECT(t, sqlite3_open(rb_cstr, &rb_raw) == SQLITE_OK && rb_raw != NULL))
	{
		df_expect_i32_eq(t, SQLITE_OK, df_database_test_set_journal_mode(rb_raw, df_cs("DELETE")),
		                 "seed rollback journal", __FILE__, __LINE__);
		const int seed_rc = sqlite3_exec(rb_raw, (const char*)schema_buf.p, NULL, NULL, NULL);
		df_expect_i32_eq(t, SQLITE_OK, seed_rc, "seed rollback schema", __FILE__, __LINE__);
		sqlite3_close(rb_raw);
	}
	df_array_free(&schema_buf);
	assert_fallback_open_helper(t, rollback_path, "rollback database");

	uint8_t wal_buf[DF_PATH_CAP];
	const dd_string wal_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(wal_buf, sizeof wal_buf));
	{
		const df_async_mode prev_mode = df_async_mode_now();
		df_async_set_mode(DF_ASYNC_INLINE);
		df_location_cache_init(&storage->locations);
		df_index_state_init(&storage->index, &storage->locations);
		df_database db;
		df_database_init(&db, &storage->index);
		(void)df_database_open(&db, sys_path_folder(wal_path), df_index_path_stem(sys_path_file_name(wal_path)), NULL);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
	}
	assert_fallback_open_helper(t, wal_path, "existing WAL database");
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_classify_schema_check_failures_before_replacement(dd_test* t)
{
	df_expect_bool_eq(t, false, df_database_test_schema_failure_allows_replacement(SQLITE_BUSY),
	                  "busy is environmental, not replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_database_test_schema_failure_allows_replacement(SQLITE_LOCKED),
	                  "locked is environmental, not replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_database_test_schema_failure_allows_replacement(SQLITE_IOERR),
	                  "I/O is environmental, not replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_database_test_schema_failure_allows_replacement(SQLITE_ERROR),
	                  "incompatible schema is replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_database_test_schema_failure_allows_replacement(SQLITE_CORRUPT),
	                  "corrupt bytes are replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_database_test_schema_failure_allows_replacement(SQLITE_NOTADB),
	                  "non-database bytes are replaceable", __FILE__, __LINE__);
}

static void should_store_thumbnails(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t idx_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_item item;
	if (DD_EXPECT(t, load_item_test(&storage->index, file_path, true, &item)))
	{
		df_database_perform_writes(&db);
		df_db_thumbnail thumb = df_database_load_thumbnail(&db, file_path);
		df_expect_bool_eq(t, true, df_encoded_image_is_valid(thumb.thumb), "local loaded thumb", __FILE__, __LINE__);
		df_db_thumbnail_free(&thumb);
		df_index_folder_release(item.folder);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_store_cover_art(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t idx_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("indy.mp4"), dd_slice_of(file_buf, sizeof file_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_item item;
	if (DD_EXPECT(t, load_item_test(&storage->index, file_path, true, &item)))
	{
		df_database_perform_writes(&db);
		df_db_thumbnail thumb = df_database_load_thumbnail(&db, file_path);
		df_expect_bool_eq(t, true, df_encoded_image_is_valid(thumb.cover_art), "local loaded cover art", __FILE__,
		                  __LINE__);
		df_db_thumbnail_free(&thumb);
		df_index_folder_release(item.folder);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_store_item_properties(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t idx_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	const uint32_t crc32c_expected = file_crc32_test(file_path);

	df_item_metadata md = df_item_metadata_empty();
	df_test_set_detail(&md, album, df_interned_of(df_cs("test")));
	md.orientation = DD_ORIENTATION_BOTTOM_RIGHT;

	const double media_pos = 111.1;
	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
	if (w != NULL)
	{
		df_item_db_write_init(w, df_intern(file_path));
		w->has_crc32c = true;
		w->crc32c = crc32c_expected;
		w->has_md = true;
		w->md = md;
		w->has_media_position = true;
		w->media_position = media_pos;
	}

	df_database_perform_writes_batch(&db, &writes);
	df_array_free(&writes);
	(void)df_database_load_index_values(&db, NULL);

	df_index_file item;
	if (DD_EXPECT(t, df_index_state_find_item(&storage->index, file_path, &item)))
	{
		df_expect_metadata(t, &md, &item.metadata, "index", __FILE__, __LINE__);
		df_expect_u32_eq(t, crc32c_expected, item.crc32c, "index crc32", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)media_pos, (int32_t)item.metadata.media_position, "index media position", __FILE__,
		                 __LINE__);
		df_expect_orientation_eq(t, md.orientation, item.metadata.orientation, "index orientation", __FILE__, __LINE__);

		const uint32_t reloaded_crc = file_crc32_test(file_path);
		df_expect_u32_eq(t, reloaded_crc, item.crc32c, "platform::file_crc32 crc32", __FILE__, __LINE__);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A rescan carries the position the index holds into the database row. A position saved only to the
// row was written back over by the next rescan of the file, so the next session resumed from wherever
// the index had been loaded.
static void should_round_trip_opaque_cache_properties(dd_test* t)
{
	df_expect_bool_eq(t, true, df_prop_from_id(DF_CACHE_FACES)->id == DF_PROP_NONE,
	                  "the face cache is not a public media property", __FILE__, __LINE__);

	df_item_metadata md = df_item_metadata_empty();
	df_test_set_detail(&md, album, df_interned_of(df_cs("public metadata")));

	const size_t sizes[6] = {0, 253, 254, 65534, 65535, 65536};
	for (size_t si = 0; si < 6; ++si)
	{
		const size_t size = sizes[si];
		df_array payload;
		df_array_init(&payload, 1);
		(void)df_array_reserve(&payload, size);
		payload.count = size;
		for (size_t i = 0; i < size; ++i)
		{
			payload.p[i] = (uint8_t)(i * 17);
		}

		df_metadata_packer metadata;
		(void)df_metadata_packer_init(&metadata);
		(void)df_metadata_packer_pack(&metadata, &md);

		df_metadata_packer packer;
		(void)df_metadata_packer_init(&packer);
		(void)df_metadata_packer_write_blob(&packer, DF_CACHE_FACES, df_array_bytes(&payload));
		if (metadata.data.count > 2)
		{
			(void)df_array_append(&packer.data, dd_view_u8_make(metadata.data.p + 2, metadata.data.count - 2));
		}

		dd_view_u8 found = {NULL, 0};
		bool has_found = false;
		const dd_status fs = df_metadata_find_blob_property(df_metadata_packer_cdata(&packer), DF_CACHE_FACES, &found,
		                                                    &has_found);
		df_expect_bool_eq(t, true, fs == DD_OK && has_found, "an empty value differs from an absent property", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, size, found.len, "binary lengths round trip at both framing boundaries", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, size == 0 || memcmp(found.p, payload.p, size) == 0, "binary bytes round trip",
		                  __FILE__, __LINE__);

		df_item_metadata loaded = df_item_metadata_empty();
		df_metadata_unpacker reader;
		df_metadata_unpacker_init(&reader, df_metadata_packer_cdata(&packer));
		df_metadata_unpacker_unpack(&reader, &loaded);
		df_expect_text_ieq(t, df_interned_text(df_item_details_of(&md)->album),
		                   df_interned_text(df_item_details_of(&loaded)->album),
		                   "unknown binary values do not hide following metadata", __FILE__, __LINE__);

		df_array stripped;
		df_array_init(&stripped, 1);
		(void)df_metadata_replace_blob_property(df_metadata_packer_cdata(&packer), DF_CACHE_FACES, false,
		                                        dd_view_u8_make(NULL, 0), &stripped);
		bool after_strip = false;
		dd_view_u8 dummy = {NULL, 0};
		(void)df_metadata_find_blob_property(df_array_bytes(&stripped), DF_CACHE_FACES, &dummy, &after_strip);
		df_expect_bool_eq(t, false, after_strip, "removal leaves no cache value", __FILE__, __LINE__);

		df_metadata_packer expected;
		(void)df_metadata_packer_init(&expected);
		(void)df_metadata_packer_pack(&expected, &md);
		df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&stripped), df_metadata_packer_cdata(&expected)),
		                  "removal preserves every other property byte", __FILE__, __LINE__);

		df_metadata_packer_free(&expected);
		df_array_free(&stripped);
		df_metadata_packer_free(&packer);
		df_metadata_packer_free(&metadata);
		df_array_free(&payload);
	}

	df_metadata_packer alias;
	(void)df_metadata_packer_init(&alias);
	df_array original;
	df_array_init(&original, 1);
	(void)df_array_copy(&original, &alias.data);
	(void)df_metadata_packer_write_blob(&alias, DF_CACHE_FACES, df_metadata_packer_cdata(&alias));
	dd_view_u8 found = {NULL, 0};
	bool has_found = false;
	(void)df_metadata_find_blob_property(df_metadata_packer_cdata(&alias), DF_CACHE_FACES, &found, &has_found);
	df_expect_bool_eq(t, true,
	                  has_found && found.len == original.count && memcmp(found.p, original.p, original.count) == 0,
	                  "a borrowed value may refer to the packer's own buffer", __FILE__, __LINE__);
	df_array_free(&original);
	df_metadata_packer_free(&alias);

	static const uint8_t inv0[] = {0xff};
	static const uint8_t inv1[] = {0xff, 1, 1};
	static const uint8_t inv2[] = {0xff, 1, 1, 0, 0xfe, 1};
	static const uint8_t inv3[] = {0xff, 1, 1, 0, 4, 0};
	const dd_view_u8 invalids[4] = {
		{inv0, sizeof inv0},
		{inv1, sizeof inv1},
		{inv2, sizeof inv2},
		{inv3, sizeof inv3},
	};
	for (size_t i = 0; i < 4; ++i)
	{
		df_array out;
		df_array_init(&out, 1);
		const dd_status rs = df_metadata_replace_blob_property(invalids[i], DF_CACHE_FACES, false,
		                                                       dd_view_u8_make(NULL, 0), &out);
		df_expect_bool_eq(t, true, rs != DD_OK, "malformed property storage is not rewritten as success", __FILE__,
		                  __LINE__);
		df_array_free(&out);
	}
}

// A metadata-only rescan used to erase opaque cache records. Exercise the actual database writer.
static void should_preserve_opaque_properties_when_metadata_is_rewritten(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t empty_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string path = combine_path(test_files, df_cs("Test.jpg"),
	                                    dd_slice_of(storage->path_buf, sizeof storage->path_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_item_metadata md = df_item_metadata_empty();
	df_test_set_detail(&md, album, df_interned_of(df_cs("before")));

	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	{
		df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
		df_item_db_write_init(w, df_intern(path));
		w->has_md = true;
		w->md = md;
		w->has_crc32c = true;
		w->crc32c = 0x1234u;
		w->has_media_position = true;
		w->media_position = 17.0;
		w->has_phash = true;
		w->phash = (df_phash_rotations){{11, 22, 33, 44}};
		df_database_perform_writes_batch(&db, &writes);
	}

	char db_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
	sqlite3* handle = NULL;
	if (!DD_EXPECT(t, sqlite3_open(db_cstr, &handle) == SQLITE_OK && handle != NULL))
	{
		if (handle != NULL)
		{
			sqlite3_close(handle);
		}
		df_array_free(&writes);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_array payload;
	df_array_init(&payload, 1);
	(void)df_array_reserve(&payload, 65536);
	payload.count = 65536;
	memset(payload.p, 0x5a, 65536);
	static const uint8_t other[3] = {1, 2, 3};

	df_array cur_props;
	df_array_init(&cur_props, 1);
	if (read_test_cached_properties(t, handle, path, &cur_props))
	{
		df_array stored1;
		df_array_init(&stored1, 1);
		(void)df_metadata_replace_blob_property(df_array_bytes(&cur_props), DF_CACHE_FACES, true,
		                                        df_array_bytes(&payload), &stored1);
		df_array stored2;
		df_array_init(&stored2, 1);
		(void)df_metadata_replace_blob_property(df_array_bytes(&stored1), 0xfffd, true,
		                                        dd_view_u8_make(other, sizeof other), &stored2);

		sqlite3_stmt* update_handle = NULL;
		const int prepared = sqlite3_prepare_v2(handle,
		                                        "update item_properties set properties=? where folder=? and name=?", -1,
		                                        &update_handle, NULL);
		const dd_string folder = sys_path_folder(path);
		const dd_string name = sys_path_file_name(path);
		const bool seeded = prepared == SQLITE_OK &&
		                    sqlite3_bind_blob(update_handle, 1, stored2.p, (int)stored2.count, SQLITE_TRANSIENT) ==
		                        SQLITE_OK &&
		                    sqlite3_bind_text(update_handle, 2, (const char*)folder.p, (int)folder.len,
		                                      SQLITE_TRANSIENT) == SQLITE_OK &&
		                    sqlite3_bind_text(update_handle, 3, (const char*)name.p, (int)name.len, SQLITE_TRANSIENT) ==
		                        SQLITE_OK &&
		                    sqlite3_step(update_handle) == SQLITE_DONE;
		df_expect_bool_eq(t, true, seeded, "seed test cache properties", __FILE__, __LINE__);
		if (update_handle != NULL)
		{
			sqlite3_finalize(update_handle);
		}
		df_array_free(&stored2);
		df_array_free(&stored1);
	}
	df_array_free(&cur_props);

	df_item_metadata changed = md;
	df_test_set_detail(&changed, album, df_interned_of(df_cs("after")));
	{
		df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
		df_item_db_write_init(w, df_intern(path));
		w->has_md = true;
		w->md = changed;
		df_database_perform_writes_batch(&db, &writes);
	}

	df_array reloaded;
	df_array_init(&reloaded, 1);
	if (read_test_cached_properties(t, handle, path, &reloaded))
	{
		dd_view_u8 found = {NULL, 0};
		bool has_found = false;
		(void)df_metadata_find_blob_property(df_array_bytes(&reloaded), DF_CACHE_FACES, &found, &has_found);
		df_expect_bool_eq(t, true,
		                  has_found && found.len == payload.count && memcmp(found.p, payload.p, payload.count) == 0,
		                  "ordinary metadata writes preserve the opaque face-cache value", __FILE__, __LINE__);

		dd_view_u8 retained = {NULL, 0};
		bool has_retained = false;
		(void)df_metadata_find_blob_property(df_array_bytes(&reloaded), 0xfffd, &retained, &has_retained);
		df_expect_bool_eq(t, true,
		                  has_retained && retained.len == sizeof other && memcmp(retained.p, other, sizeof other) == 0,
		                  "other unknown properties survive too", __FILE__, __LINE__);
	}
	df_array_free(&reloaded);

	(void)df_database_load_index_values(&db, NULL);
	df_index_file item;
	if (DD_EXPECT(t, df_index_state_find_item(&storage->index, path, &item)))
	{
		df_expect_text_ieq(t, df_interned_text(df_item_details_of(&changed)->album),
		                   df_interned_text(df_item_details_of(&item.metadata)->album), "known metadata still changes",
		                   __FILE__, __LINE__);
		df_expect_u32_eq(t, 0x1234u, item.crc32c, "CRC is retained", __FILE__, __LINE__);
		const df_phash_rotations item_hashes = df_index_file_phash(&item);
		df_expect_i32_eq(t, 17, (int32_t)item.metadata.media_position, "playback state is retained", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, item.has_phash && item_hashes.h[0] == 11, "perceptual hashes are retained", __FILE__,
		                  __LINE__);
	}

	const dd_string empty_path = combine_path(test_files, df_cs("empty-cache.jpg"),
	                                          dd_slice_of(empty_buf, sizeof empty_buf));
	{
		df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
		df_item_db_write_init(w, df_intern(empty_path));
		w->clear_md = true;
		df_database_perform_writes_batch(&db, &writes);
	}
	df_array empty_props;
	df_array_init(&empty_props, 1);
	if (read_test_cached_properties(t, handle, empty_path, &empty_props))
	{
		dd_view_u8 dummy = {NULL, 0};
		bool has_leaked = false;
		(void)df_metadata_find_blob_property(df_array_bytes(&empty_props), DF_CACHE_FACES, &dummy, &has_leaked);
		df_expect_bool_eq(t, false, has_leaked, "a cache value never leaks from the previous item", __FILE__, __LINE__);
	}
	df_array_free(&empty_props);

	sqlite3_close(handle);
	df_array_free(&payload);
	df_array_free(&writes);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_hold_a_saved_playback_position_in_the_index(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("saved-playback-position"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string path = combine_path(root, df_cs("played.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	(void)copy_file_test(src, path);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_interned = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_interned, sizeof root_interned));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_index_file found;
	df_expect_bool_eq(t, true, df_index_state_find_item(&storage->index, path, &found) && found.has_metadata,
	                  "the file was scanned", __FILE__, __LINE__);

	df_index_state_save_media_position(&storage->index, path, 42.0);

	const bool got = df_index_state_find_item(&storage->index, path, &found);
	df_expect_bool_eq(t, true, got && found.has_metadata && (int32_t)found.metadata.media_position == 42,
	                  "the index holds the saved position, so a rescan carries it rather than the old one", __FILE__,
	                  __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static int32_t sid_duration_of(df_index_state* index, dd_string path)
{
	df_index_file f;
	if (!df_index_state_find_item(index, path, &f) || !f.has_metadata)
	{
		return -1;
	}
	return (int32_t)f.metadata.duration;
}

static dd_string sid_shortest_in_group(df_listing* listing, const df_view_state* vs, const df_group_key* key)
{
	const df_detail_group_choice* choice = df_view_state_detail_choice(vs, key);
	(void)df_item_group_sort(listing, 0, DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_NAME, false, false, choice);
	const df_item* front = df_listing_at_order(listing, 0);
	return front != NULL ? front->name : df_string_empty();
}

// docs/product.md#selection-and-viewing: a SID file does not say how long its tunes play, so its scan gives the
// span every tune is given, and the player opening a tune finds how long it lasts. That length reaches the item's
// duration - for the tune the file starts on, which the duration describes - where duration: searches and a sort by
// duration find it, and the index keeps it: saved and loaded, and through a scan of the same bytes.
static void should_keep_a_sid_tunes_measured_length_in_the_index(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_view_state s;
		df_index_state reloaded;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t db_buf[DF_PATH_CAP];
	uint8_t min_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("sid-tune-length"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string path = combine_path(root, df_cs("tune.sid"),
	                                    dd_slice_of(storage->path_buf, sizeof storage->path_buf));

	// One note, let go after a hundred frames, which has died away within three seconds.
	static const uint8_t play_code[] = {
		// clang-format off
		0xE6, 0xFB, 0xA5, 0xFB, 0xC9, 0x64, 0xD0, 0x0A, // INC $FB, LDA $FB, CMP #100, BNE +10
		0xA9, 0xF9, 0x8D, 0x06, 0xD4, // LDA #$F9, STA $D406: sustain 15, release 9
		0xA9, 0x20, 0x8D, 0x04, 0xD4, 0x60, // LDA #$20, STA $D404: sawtooth, gate off; RTS
		// clang-format on
	};
	df_array tune;
	df_array_init(&tune, 1);
	(void)df_make_test_sid_tune_playing(dd_view_u8_make(play_code, sizeof play_code), &tune);
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&tune)), "the tune is written", __FILE__,
	                  __LINE__);
	df_array_free(&tune);

	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(db_buf, sizeof db_buf));
	const dd_string db_folder = sys_path_folder(db_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(db_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	int32_t heard = 0;

	{
		df_index_state_init(&storage->index, &storage->locations);
		df_database db;
		df_database_init(&db, &storage->index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_index_roots roots;
		df_index_roots_init(&roots);
		const dd_string root_interned = df_intern(root);
		(void)df_array_append(&roots.folders, dd_view_of(&root_interned, sizeof root_interned));
		const dd_view_string empty_without = {NULL, 0};
		df_index_state_index_roots(&storage->index, &roots, empty_without);
		df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
		df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
		df_expect_i32_eq(t, 180, sid_duration_of(&storage->index, path),
		                 "its scan gives the tune the span every tune is given", __FILE__, __LINE__);

		df_av_player* player = df_make_test_player();
		df_view_state_init(&storage->s, &storage->index, player);
		df_common_display_state common;
		df_common_display_state_init(&common);
		df_display_state* d = df_display_state_create(&common);

		const df_index_folder* root_folder = df_index_items_find(&storage->index.items, root);
		const df_index_file* sid_file = root_folder != NULL ? df_index_folder_find_file(root_folder, df_cs("tune.sid"))
		                                                    : NULL;
		if (DD_EXPECT(t, root_folder != NULL && sid_file != NULL))
		{
			df_item item;
			df_item_init_file(&item, root_folder, sid_file);
			d->item1_key = item.key;

			// Beside a track of a minute, listed in details and sorted by its Duration heading.
			df_index_folder* min_folder = df_index_folder_make(1, 0);
			min_folder->path = df_intern(root);
			df_index_file* min_files = df_index_folder_files_to_fill(min_folder);
			min_files[0].name = df_interned_of(df_cs("minute.mp3"));
			min_files[0].ft = df_files_file_type_from_name(df_interned_text(min_files[0].name));
			min_files[0].has_metadata = true;
			min_files[0].metadata = df_item_metadata_empty();
			min_files[0].metadata.duration = 60;
			df_item min_item;
			df_item_init_file(&min_item, min_folder, &min_files[0]);
			(void)combine_path(root, df_cs("minute.mp3"), dd_slice_of(min_buf, sizeof min_buf));

			df_listing listing;
			df_listing_init(&listing);
			(void)df_listing_add(&listing, &item);
			(void)df_listing_add(&listing, &min_item);
			const uint32_t o0 = 0;
			const uint32_t o1 = 1;
			(void)df_array_append(&listing.order, dd_view_of(&o0, sizeof o0));
			(void)df_array_append(&listing.order, dd_view_of(&o1, sizeof o1));

			df_group_key key;
			memset(&key, 0, sizeof key);
			key.type = DF_GROUP_KEY_AUDIO;
			df_item_group* grp = (df_item_group*)df_array_push(&listing.groups);
			grp->key = key;
			grp->first = 0;
			grp->count = 2;
			grp->display = DF_ITEM_GROUP_DISPLAY_DETAIL;

			df_view_state_sort_detail_group(&storage->s, &key, DF_DETAIL_COLUMN_DURATION, true);
			df_expect_text_ieq(t, df_cs("minute.mp3"), sid_shortest_in_group(&listing, &storage->s, &key),
			                   "three minutes sort after a minute", __FILE__, __LINE__);

			// Opened as Items opens it, its length found on a worker - which runs here at once.
			d->sid_song = 1;
			df_view_state_open_av_session(&storage->s, d, &item, false, -1, -1, false, NULL, false, 0.0);
			df_expect_bool_eq(t, true, d->sid != NULL && c64_sid_render_end_found(df_av_sid_render_handle(d->sid)),
			                  "opening the file's first tune finds how long it lasts", __FILE__, __LINE__);
			df_expect_i32_eq(t, 180, sid_duration_of(&storage->index, path),
			                 "which is not the tune the duration describes", __FILE__, __LINE__);

			d->sid_song = 0;
			df_view_state_open_av_session(&storage->s, d, &item, false, -1, -1, false, NULL, false, 0.0);
			df_expect_bool_eq(t, true, d->sid != NULL && c64_sid_render_end_found(df_av_sid_render_handle(d->sid)),
			                  "opening the tune the file starts on finds its length", __FILE__, __LINE__);
			heard = d->sid != NULL ? (int32_t)lround(c64_sid_render_end_seconds(df_av_sid_render_handle(d->sid))) : 0;
			df_expect_bool_eq(t, true, heard > 0 && heard < 10, "a few seconds", __FILE__, __LINE__);
			df_expect_i32_eq(t, heard, sid_duration_of(&storage->index, path), "which the index takes as its duration",
			                 __FILE__, __LINE__);

			char dur_q[64];
			(void)snprintf(dur_q, sizeof dur_q, "duration:%d", heard);
			df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs(dur_q)),
			                 "duration: finds it by it", __FILE__, __LINE__);
			df_expect_i32_eq(t, 0, df_count_search_results_query(&storage->index, df_cs("duration:3:00")),
			                 "and not by the span it was given", __FILE__, __LINE__);

			// Refresh item metadata from index before re-sorting.
			const df_index_folder* refreshed_folder = df_index_items_find(&storage->index.items, root);
			const df_index_file* refreshed_file = refreshed_folder != NULL
			                                          ? df_index_folder_find_file(refreshed_folder, df_cs("tune.sid"))
			                                          : NULL;
			df_expect_i32_eq(t, heard,
			                 refreshed_file != NULL && refreshed_file->has_metadata
			                     ? (int32_t)refreshed_file->metadata.duration
			                     : -1,
			                 "and the item shows", __FILE__, __LINE__);
			if (refreshed_file != NULL)
			{
				df_item* listed_sid = df_listing_find(&listing, item.key);
				if (listed_sid != NULL)
				{
					df_expect_bool_eq(t, true, listed_sid->file == refreshed_file,
					                  "the listed item reads the index's own record", __FILE__, __LINE__);
					(void)df_item_update(listed_sid, refreshed_folder, refreshed_file);
				}
			}
			if (refreshed_folder != NULL)
			{
				df_index_folder_release(refreshed_folder);
			}
			df_expect_text_ieq(t, df_cs("tune.sid"), sid_shortest_in_group(&listing, &storage->s, &key),
			                   "and a sort by duration places it by it", __FILE__, __LINE__);

			df_listing_free(&listing);
			df_index_folder_release(min_folder);
		}
		if (root_folder != NULL)
		{
			df_index_folder_release(root_folder);
		}

		df_display_state_release(d);
		df_common_display_state_free(&common);
		df_view_state_free(&storage->s);
		df_av_player_destroy(player);
		df_database_perform_writes(&db);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_roots_free(&roots);
		df_index_state_free(&storage->index);
	}

	df_index_state_init(&storage->reloaded, &storage->locations);
	df_database db;
	df_database_init(&db, &storage->reloaded);
	(void)df_database_open(&db, db_folder, db_stem, NULL);
	df_expect_i32_eq(t, heard, sid_duration_of(&storage->reloaded, path), "the index keeps it once saved and loaded",
	                 __FILE__, __LINE__);

	const df_validate_folder_result node = df_index_state_validate_folder(&storage->reloaded, root, true,
	                                                                      sys_utc_now());
	df_index_file before_rescan;
	(void)df_index_state_find_item(&storage->reloaded, path, &before_rescan);
	const uint64_t prev_scanned = (uint64_t)before_rescan.metadata_scanned;
	if (node.folder != NULL)
	{
		df_index_state_scan_item(&storage->reloaded, node.folder, path, false, false, false, false, df_item_key(path),
		                         false, df_files_file_type_from_name(path), true, false, false, NULL, 0);
		df_index_folder_release(node.folder);
	}
	df_index_file after_rescan;
	(void)df_index_state_find_item(&storage->reloaded, path, &after_rescan);
	df_expect_bool_eq(t, true, (uint64_t)after_rescan.metadata_scanned >= prev_scanned, "the same bytes are read again",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, heard, sid_duration_of(&storage->reloaded, path), "and keep it", __FILE__, __LINE__);

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->reloaded);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A database written before db_metadata_version records place text that cannot be told apart from
// text the file itself carried, so opening it must drop the cached metadata and force a rescan.
// Everything a rescan does not replace is kept, or the upgrade would cost a full thumbnail rebuild.
static void should_invalidate_cached_metadata_written_by_an_older_build(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));
	const dd_string db_folder = sys_path_folder(index_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(index_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state index;
		df_index_state_init(&index, &storage->locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_item_metadata md = df_item_metadata_empty();
		df_test_set_detail(&md, album, df_interned_of(df_cs("test")));
		md.location_place = df_interned_of(df_cs("Somewhere"));

		df_array writes;
		df_array_init(&writes, sizeof(df_item_db_write));
		df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
		df_item_db_write_init(w, df_intern(file_path));
		w->has_md = true;
		w->md = md;
		w->has_crc32c = true;
		w->crc32c = 0x1234u;
		w->has_media_position = true;
		w->media_position = 111.1;
		w->has_metadata_scanned = true;
		w->metadata_scanned = make_date(2020, 1, 1, 0, 0, 0);

		df_database_perform_writes_batch(&db, &writes);
		df_array_free(&writes);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	// Stamp the file as one an older build left behind.
	{
		char db_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
		sqlite3* raw = NULL;
		if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
		{
			if (raw != NULL)
			{
				sqlite3_close(raw);
			}
			df_location_cache_free(&storage->locations);
			df_async_set_mode(prev_mode);
			dd_free(t->alloc, storage, sizeof *storage);
			return;
		}
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, "PRAGMA user_version = 0;", NULL, NULL, NULL),
		                 "reset user_version", __FILE__, __LINE__);
		sqlite3_close(raw);
	}

	df_index_state index;
	df_index_state_init(&index, &storage->locations);
	df_database db;
	df_database_init(&db, &index);
	(void)df_database_open(&db, db_folder, db_stem, NULL);

	df_index_file item;
	if (DD_EXPECT(t, df_index_state_find_item(&index, file_path, &item)))
	{
		df_expect_i64_eq(t, 0, item.metadata_scanned, "scan state cleared", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, !item.has_metadata || df_interned_text(item.metadata.location_place).len == 0,
		                  "stale place cleared", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0x1234u, item.crc32c, "crc retained", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, item.has_metadata && (int32_t)item.metadata.media_position == 111,
		                  "media position retained", __FILE__, __LINE__);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Moving to the date pack asks for a re-read, but a pre-pack row still answers in the meantime. So
// this upgrade clears only the scan stamp and keeps the cached properties, or every search, group
// and timeline would go blank until the background re-index caught up.
static void should_keep_answering_while_upgrading_to_the_date_pack(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));
	const dd_string db_folder = sys_path_folder(index_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(index_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state index;
		df_index_state_init(&index, &storage->locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_item_metadata md = df_item_metadata_empty();
		df_test_set_detail(&md, album, df_interned_of(df_cs("test")));
		df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2012, 9, 14, 19, 21, 14),
		                 DF_DATE_PACK_NO_OFFSET);

		df_array writes;
		df_array_init(&writes, sizeof(df_item_db_write));
		df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
		df_item_db_write_init(w, df_intern(file_path));
		w->has_md = true;
		w->md = md;
		w->has_crc32c = true;
		w->crc32c = 0x1234u;
		w->has_metadata_scanned = true;
		w->metadata_scanned = make_date(2020, 1, 1, 0, 0, 0);

		df_database_perform_writes_batch(&db, &writes);
		df_array_free(&writes);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	// A database written by the build before the pack, rather than one from before version 1.
	{
		char db_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
		sqlite3* raw = NULL;
		if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
		{
			if (raw != NULL)
			{
				sqlite3_close(raw);
			}
			df_location_cache_free(&storage->locations);
			df_async_set_mode(prev_mode);
			dd_free(t->alloc, storage, sizeof *storage);
			return;
		}
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, "PRAGMA user_version = 1;", NULL, NULL, NULL),
		                 "set user_version = 1", __FILE__, __LINE__);
		sqlite3_close(raw);
	}

	df_index_state index;
	df_index_state_init(&index, &storage->locations);
	df_database db;
	df_database_init(&db, &index);
	(void)df_database_open(&db, db_folder, db_stem, NULL);

	df_index_file item;
	if (DD_EXPECT(t, df_index_state_find_item(&index, file_path, &item)))
	{
		df_expect_i64_eq(t, 0, item.metadata_scanned, "a re-scan is requested", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, item.has_metadata, "the cached properties are kept", __FILE__, __LINE__);
		df_expect_date_eq(t, make_date(2012, 9, 14, 19, 21, 14), df_date_pack_original(&item.metadata.dates),
		                  "and still answer with the date they held", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("test"), df_interned_text(df_item_details_of(&item.metadata)->album),
		                   "the rest of the cached metadata is untouched", __FILE__, __LINE__);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Versions 3, 4 and 5 each changed only what an audio or video scan records, 7 what a picture or a video is coded
// as, and 8 whom a picture names, so each upgrade asks those items alone to be re-scanned, and every row keeps
// answering meanwhile. A Commodore disk is a kind no upgrade since 3 changed.
static void should_keep_answering_while_upgrading_metadata(dd_test* t, int32_t stored_version)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t audio_buf[DF_PATH_CAP];
		uint8_t retro_buf[DF_PATH_CAP];
		uint8_t disk_buf[DF_PATH_CAP];
		df_location_cache locations;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string photo_path = combine_path(test_files, df_cs("Test.jpg"),
	                                          dd_slice_of(storage->photo_buf, sizeof storage->photo_buf));
	const dd_string audio_path = combine_path(test_files, df_cs("Colorblind.mp3"),
	                                          dd_slice_of(storage->audio_buf, sizeof storage->audio_buf));
	const dd_string retro_dir = combine_path(test_files, df_cs("retro"),
	                                         dd_slice_of(storage->retro_buf, sizeof storage->retro_buf));
	const dd_string disk_path = combine_path(retro_dir, df_cs("Ace of Aces (Europe).D64"),
	                                         dd_slice_of(storage->disk_buf, sizeof storage->disk_buf));
	const int64_t scanned = make_date(2020, 1, 1, 0, 0, 0);
	const dd_string db_folder = sys_path_folder(index_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(index_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state index;
		df_index_state_init(&index, &storage->locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_array writes;
		df_array_init(&writes, sizeof(df_item_db_write));

		const dd_string paths[3] = {photo_path, audio_path, disk_path};
		const char* albums[3] = {"photo", "audio", "disk"};
		for (int i = 0; i < 3; ++i)
		{
			df_item_metadata md = df_item_metadata_empty();
			df_test_set_detail(&md, album, df_interned_of(df_cs(albums[i])));
			if (i == 1)
			{
				df_test_set_detail(&md, audio_sample_rate, 65535);
			}
			df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
			df_item_db_write_init(w, df_intern(paths[i]));
			w->has_md = true;
			w->md = md;
			w->has_metadata_scanned = true;
			w->metadata_scanned = scanned;
		}

		df_database_perform_writes_batch(&db, &writes);
		df_array_free(&writes);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	{
		char db_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
		sqlite3* raw = NULL;
		if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
		{
			if (raw != NULL)
			{
				sqlite3_close(raw);
			}
			df_location_cache_free(&storage->locations);
			df_async_set_mode(prev_mode);
			dd_free(t->alloc, storage, sizeof *storage);
			return;
		}
		char sql[64];
		(void)snprintf(sql, sizeof sql, "PRAGMA user_version = %d;", (int)stored_version);
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, sql, NULL, NULL, NULL), "set metadata version", __FILE__,
		                 __LINE__);
		sqlite3_close(raw);
	}

	df_index_state index;
	df_index_state_init(&index, &storage->locations);
	df_database db;
	df_database_init(&db, &index);
	(void)df_database_open(&db, db_folder, db_stem, NULL);

	df_index_file photo_item = {0};
	df_index_file audio_item = {0};
	df_index_file disk_item = {0};
	const bool got_all = df_index_state_find_item(&index, photo_path, &photo_item) &&
	                     df_index_state_find_item(&index, audio_path, &audio_item) &&
	                     df_index_state_find_item(&index, disk_path, &disk_item);
	if (DD_EXPECT(t, got_all))
	{
		df_expect_i64_eq(t, scanned, disk_item.metadata_scanned, "a disk is not read again", __FILE__, __LINE__);
		df_expect_i64_eq(t, stored_version <= 5 ? 0 : scanned, audio_item.metadata_scanned,
		                 "audio is read again for an audio upgrade alone", __FILE__, __LINE__);
		df_expect_i64_eq(t, 0, photo_item.metadata_scanned, "a photo is read again for how it is coded", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, photo_item.has_metadata && audio_item.has_metadata && disk_item.has_metadata,
		                  "cached metadata is kept", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("photo"), df_interned_text(df_item_details_of(&photo_item.metadata)->album),
		                   "photo metadata still answers", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("audio"), df_interned_text(df_item_details_of(&audio_item.metadata)->album),
		                   "audio metadata still answers", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("disk"), df_interned_text(df_item_details_of(&disk_item.metadata)->album),
		                   "disk metadata still answers", __FILE__, __LINE__);
		df_expect_u32_eq(t, 65535u, df_item_details_of(&audio_item.metadata)->audio_sample_rate,
		                 "legacy saturated sample rate remains readable meanwhile", __FILE__, __LINE__);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_keep_answering_while_upgrading_audio_metadata(dd_test* t)
{
	should_keep_answering_while_upgrading_metadata(t, 3);
}

static void should_keep_answering_while_upgrading_to_libfiles_media_scans(dd_test* t)
{
	should_keep_answering_while_upgrading_metadata(t, 4);
}

static void should_keep_answering_while_upgrading_to_names_read_on_load(dd_test* t)
{
	should_keep_answering_while_upgrading_metadata(t, 5);
}

static void should_keep_answering_while_upgrading_to_picture_coding(dd_test* t)
{
	should_keep_answering_while_upgrading_metadata(t, 7);
}

static void should_keep_answering_while_upgrading_to_people_named_in_pictures(dd_test* t)
{
	should_keep_answering_while_upgrading_metadata(t, 8);
}

// Every version of the cached record since 3 says which files it changed, so an upgrade reads only those again and a
// release that corrects how something is read never reads the whole collection again. A version added without its
// row fails here rather than becoming a full re-index, and so does a gap between versions.
static void should_know_what_every_version_of_the_cached_record_changed(dd_test* t)
{
	df_array versions;
	df_array_init(&versions, sizeof(int32_t));
	(void)df_database_test_metadata_change_versions(&versions);
	if (!df_expect_bool_eq(t, false, versions.count == 0, "versions say what they changed", __FILE__, __LINE__))
	{
		df_array_free(&versions);
		return;
	}
	const int32_t* v = (const int32_t*)versions.p;
	df_expect_i32_eq(t, 4, v[0], "from the first after 3", __FILE__, __LINE__);
	df_expect_i32_eq(t, df_database_test_metadata_version(), v[versions.count - 1], "to the current one", __FILE__,
	                 __LINE__);
	for (size_t i = 1; i < versions.count; ++i)
	{
		char msg[128];
		(void)snprintf(msg, sizeof msg, "with none left out after %d", (int)v[i - 1]);
		df_expect_i32_eq(t, v[i - 1] + 1, v[i], msg, __FILE__, __LINE__);
	}
	df_array_free(&versions);
}

// Version 6 recorded libopenmpt's stand-in for a missing song message - the module's sample and instrument
// names - as its comment. Only tracker modules are read again for it, and they keep answering meanwhile.
static void should_keep_answering_while_upgrading_tracker_comments(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t audio_buf[DF_PATH_CAP];
		uint8_t retro_buf[DF_PATH_CAP];
		uint8_t mod_buf[DF_PATH_CAP];
		df_location_cache locations;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string audio_path = combine_path(test_files, df_cs("Colorblind.mp3"),
	                                          dd_slice_of(storage->audio_buf, sizeof storage->audio_buf));
	const dd_string retro_dir = combine_path(test_files, df_cs("retro"),
	                                         dd_slice_of(storage->retro_buf, sizeof storage->retro_buf));
	const dd_string module_path = combine_path(retro_dir, df_cs("giana.mod"),
	                                           dd_slice_of(storage->mod_buf, sizeof storage->mod_buf));
	const int64_t scanned = make_date(2020, 1, 1, 0, 0, 0);
	const dd_string db_folder = sys_path_folder(index_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(index_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state index;
		df_index_state_init(&index, &storage->locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_array writes;
		df_array_init(&writes, sizeof(df_item_db_write));
		const dd_string paths[2] = {audio_path, module_path};
		for (int i = 0; i < 2; ++i)
		{
			df_item_metadata md = df_item_metadata_empty();
			df_test_set_detail(&md, comment, df_interned_of(df_cs("Triangle")));
			df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
			df_item_db_write_init(w, df_intern(paths[i]));
			w->has_md = true;
			w->md = md;
			w->has_metadata_scanned = true;
			w->metadata_scanned = scanned;
		}
		df_database_perform_writes_batch(&db, &writes);
		df_array_free(&writes);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	{
		char db_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
		sqlite3* raw = NULL;
		if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
		{
			if (raw != NULL)
			{
				sqlite3_close(raw);
			}
			df_location_cache_free(&storage->locations);
			df_async_set_mode(prev_mode);
			dd_free(t->alloc, storage, sizeof *storage);
			return;
		}
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, "PRAGMA user_version = 6;", NULL, NULL, NULL),
		                 "set tracker metadata version", __FILE__, __LINE__);
		sqlite3_close(raw);
	}

	df_index_state index;
	df_index_state_init(&index, &storage->locations);
	df_database db;
	df_database_init(&db, &index);
	(void)df_database_open(&db, db_folder, db_stem, NULL);

	df_index_file audio = {0};
	df_index_file module = {0};
	if (DD_EXPECT(t, df_index_state_find_item(&index, audio_path, &audio) &&
	                     df_index_state_find_item(&index, module_path, &module)))
	{
		df_expect_i64_eq(t, scanned, audio.metadata_scanned, "other audio is not read again", __FILE__, __LINE__);
		df_expect_i64_eq(t, 0, module.metadata_scanned, "a tracker module is", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  module.has_metadata &&
		                      dd_string_eq(df_interned_text(df_item_details_of(&module.metadata)->comment),
		                                   df_cs("Triangle")),
		                  "and answers meanwhile", __FILE__, __LINE__);
	}

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Rolling a release back is ordinary, and the cache file is shared with whatever build the user
// goes back to. The rows stay readable, but the version stamp must come back down: left above this
// build's own, going forward again would find a version already satisfied and skip the upgrade it
// owed, trusting rows written in an older shape in the meantime.
static void should_reclaim_a_cache_written_by_a_newer_build(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));
	const dd_string db_folder = sys_path_folder(index_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(index_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state index;
		df_index_state_init(&index, &storage->locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_item_metadata md = df_item_metadata_empty();
		df_test_set_detail(&md, album, df_interned_of(df_cs("test")));
		df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2012, 9, 14, 19, 21, 14),
		                 DF_DATE_PACK_NO_OFFSET);

		df_array writes;
		df_array_init(&writes, sizeof(df_item_db_write));
		df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
		df_item_db_write_init(w, df_intern(file_path));
		w->has_md = true;
		w->md = md;
		w->has_metadata_scanned = true;
		w->metadata_scanned = make_date(2020, 1, 1, 0, 0, 0);

		df_database_perform_writes_batch(&db, &writes);
		df_array_free(&writes);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	// Stamped by a release that does not exist yet.
	{
		char db_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
		sqlite3* raw = NULL;
		if (!DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
		{
			if (raw != NULL)
			{
				sqlite3_close(raw);
			}
			df_location_cache_free(&storage->locations);
			df_async_set_mode(prev_mode);
			dd_free(t->alloc, storage, sizeof *storage);
			return;
		}
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, "PRAGMA user_version = 99;", NULL, NULL, NULL),
		                 "set user_version = 99", __FILE__, __LINE__);
		sqlite3_close(raw);
	}

	{
		df_index_state index;
		df_index_state_init(&index, &storage->locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_index_file item;
		if (DD_EXPECT(t, df_index_state_find_item(&index, file_path, &item)))
		{
			df_expect_bool_eq(t, true, item.has_metadata, "the rows a newer build wrote are kept", __FILE__, __LINE__);
			df_expect_date_eq(t, make_date(2012, 9, 14, 19, 21, 14), df_date_pack_original(&item.metadata.dates),
			                  "and still answer", __FILE__, __LINE__);
			df_expect_i64_eq(t, make_date(2020, 1, 1, 0, 0, 0), item.metadata_scanned,
			                 "and are not needlessly re-scanned", __FILE__, __LINE__);
		}

		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	char db_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_path);
	sqlite3* raw = NULL;
	int32_t stamped = -1;
	if (sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL)
	{
		sqlite3_stmt* stmt = NULL;
		if (sqlite3_prepare_v2(raw, "PRAGMA user_version", -1, &stmt, NULL) == SQLITE_OK)
		{
			if (sqlite3_step(stmt) == SQLITE_ROW)
			{
				stamped = (int32_t)sqlite3_column_int(stmt, 0);
			}
			sqlite3_finalize(stmt);
		}
		sqlite3_close(raw);
	}
	df_expect_i32_eq(t, 9, stamped, "the stamp comes back down to what this build writes", __FILE__, __LINE__);

	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A cache file this build cannot read must be replaced, not refused. Everything it holds can be
// rebuilt by re-indexing, while failing to open it closes the app before the user can reach the
// reset that would repair it.
static void should_replace_an_unreadable_database(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t db_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string db_path = make_db_path_for(index_path, dd_slice_of(db_buf, sizeof db_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));
	const dd_string db_folder = sys_path_folder(index_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(index_path));

	static const uint8_t corrupt_bytes[] = "SQLite format 3\0not a database at all";
	(void)df_test_write_file(db_path, dd_view_u8_make(corrupt_bytes, sizeof corrupt_bytes - 1));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, db_folder, db_stem, NULL);

	df_expect_bool_eq(t, true, df_database_is_open(&db), "replaced database open", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_database_has_errors(&db), "faults from the replaced file cleared", __FILE__,
	                  __LINE__);

	df_item_metadata md = df_item_metadata_empty();
	df_test_set_detail(&md, album, df_interned_of(df_cs("replaced")));

	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	df_item_db_write* w = (df_item_db_write*)df_array_push(&writes);
	df_item_db_write_init(w, df_intern(file_path));
	w->has_md = true;
	w->md = md;
	w->has_crc32c = true;
	w->crc32c = 0x4321u;

	df_database_perform_writes_batch(&db, &writes);
	df_array_free(&writes);
	(void)df_database_load_index_values(&db, NULL);

	df_index_file found;
	df_expect_bool_eq(t, true, df_index_state_find_item(&storage->index, file_path, &found), "find replaced item",
	                  __FILE__, __LINE__);
	df_expect_u32_eq(t, 0x4321u, found.crc32c, "replaced database usable", __FILE__, __LINE__);

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Without a database the app still has to run. Every operation must complete rather than strand
// its caller, and the write queue must keep draining or the index would hoard encoded thumbnails
// for a whole session against a database that can never accept them.
static void should_run_without_a_database(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t missing_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t file_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string missing_folder = combine_path(sys_path_folder(index_path), df_cs("missing-cache-folder"),
	                                              dd_slice_of(missing_buf, sizeof missing_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, missing_folder, df_cs("diffractor-cache"), NULL);

	df_expect_bool_eq(t, false, df_database_is_open(&db), "database not open", __FILE__, __LINE__);

	df_item_db_write w;
	df_item_db_write_init(&w, df_intern(file_path));
	w.has_md = true;
	w.md = df_item_metadata_empty();
	df_index_state_enqueue_db_write(&storage->index, &w);

	df_database_perform_writes(&db);
	df_array drained;
	df_array_init(&drained, sizeof(df_item_db_write));
	df_handoff_queue_take_all(&storage->index.db_writes, &drained);
	df_expect_bool_eq(t, true, drained.count == 0, "write queue drained", __FILE__, __LINE__);
	df_array_free(&drained);

	df_item_import_set imports;
	df_item_import_set_init(&imports);
	df_database_load_item_imports(&db, &imports);
	df_expect_bool_eq(t, true, imports.items.count == 0, "no import history", __FILE__, __LINE__);
	df_database_write_item_imports(&db, &imports);
	df_item_import_set_free(&imports);

	df_database_web_service_cache_put(&db, df_cs("key"), df_cs("value"));
	df_array web_val;
	df_array_init(&web_val, 1);
	(void)df_database_web_service_cache_get(&db, df_cs("key"), &web_val);
	df_expect_bool_eq(t, true, web_val.count == 0, "no web cache", __FILE__, __LINE__);
	df_array_free(&web_val);

	const dd_string fp_interned = df_intern(file_path);
	df_database_clean(&db, (dd_view_string){&fp_interned, 1});
	df_db_thumbnail thumb = df_database_load_thumbnail(&db, file_path);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(thumb.thumb), "no thumbnail", __FILE__, __LINE__);
	df_db_thumbnail_free(&thumb);

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A failed read used to advance last_scanned on disk, making old metadata look current after a restart.
static void should_retry_a_changed_photo_after_a_failed_scan(dd_test* t)
{
	df_index_state* index = dd_alloc(t->alloc, sizeof *index);
	if (!DD_EXPECT(t, index != NULL))
	{
		return;
	}
	df_index_items_init(&index->items);
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (DD_EXPECT(t, folder != NULL))
	{
		const dd_string path = df_cs("photos/changed.jpg");
		df_index_file* file = df_index_folder_files_to_fill(folder);
		file->name = df_interned_of(sys_path_file_name(path));
		file->ft = df_files_file_type_from_name(df_interned_text(file->name));
		file->has_metadata = true;
		file->metadata_scanned = 100;
		file->file_modified = 200;
		df_index_items_replace(&index->items, sys_path_folder(path), folder);

		df_db_write_batch batch;
		df_db_write_batch_init(&batch, index);
		df_file_scan_result failed;
		df_file_scan_result_init(&failed);
		df_index_state_apply_scan_result(index, folder, path, &failed, 300, 200, false, false, false, 0, false, false,
		                                 false, &batch, false, 0, DF_SURFACE_HANDOFF_NONE);
		DD_EXPECT_EQ_U64(t, 0, batch.writes.count);
		DD_EXPECT(t, df_needs_scan_impl(folder, file, false, false));
		failed.thumbnail_surface = df_image_create(DD_PIXEL_BGRX8, 2, 2);
		df_index_state_apply_scan_result(index, folder, path, &failed, 300, 199, true, true, false, 0, false, false,
		                                 false, &batch, false, 0, DF_SURFACE_HANDOFF_NONE);
		DD_EXPECT_EQ_U64(t, 0, batch.writes.count);
		df_index_state_apply_scan_result(index, folder, path, &failed, 300, 200, true, true, false, 0, false, false,
		                                 false, &batch, true, 0, DF_SURFACE_HANDOFF_NONE);
		if (DD_EXPECT_EQ_U64(t, 1, batch.writes.count))
		{
			const df_item_db_write* write = df_array_at(&batch.writes, 0);
			DD_EXPECT(t, write->thumb != NULL && write->has_thumb_scanned && write->thumb_scanned == 200);
			DD_EXPECT(t, !write->has_md && !write->has_metadata_scanned && !write->clear_hashes);
		}
		const df_index_folder* current = df_index_items_find(&index->items, sys_path_folder(path));
		if (DD_EXPECT(t, current != NULL))
		{
			DD_EXPECT_EQ_I64(t, 100, current->files[0].metadata_scanned);
			DD_EXPECT(t, df_needs_scan_impl(current, &current->files[0], false, false));
			df_index_folder_release(current);
		}
		df_file_scan_result_free(&failed);
		for (size_t i = 0; i < batch.writes.count; ++i)
		{
			df_item_db_write_free(df_array_at(&batch.writes, i));
		}
		df_array_free(&batch.writes);
		df_index_folder_release(folder);
	}
	df_index_items_free(&index->items);
	dd_free(t->alloc, index, sizeof *index);
}

// Cleanup must not discard the first thumbnail just because the file has no readable properties.
static void should_keep_artwork_without_properties_after_cleanup(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	uint8_t buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(buf, sizeof buf));
	df_database db;
	df_database_init(&db, &storage->index);
	DD_EXPECT_OK(t, df_database_open(&db, sys_path_folder(path), df_index_path_stem(sys_path_file_name(path)), NULL));
	df_files ff;
	DD_EXPECT_OK(t, df_files_init(&ff));
	df_image* image = df_image_create(DD_PIXEL_BGRX8, 2, 2);
	if (DD_EXPECT(t, image != NULL))
	{
		const df_encoded_image* thumb = df_files_surface_to_thumbnail(&ff, image);
		df_index_state_save_thumbnail(&storage->index, path, thumb, NULL, 200);
		df_database_perform_writes(&db);
		df_database_clean(&db, (dd_view_string){&path, 1});
		df_database_close(&db);
		DD_EXPECT_OK(t, df_database_reopen(&db, NULL));
		df_db_thumbnail loaded = df_database_load_thumbnail(&db, path);
		DD_EXPECT(t, df_encoded_image_is_valid(loaded.thumb));
		df_db_thumbnail_free(&loaded);
		df_encoded_image_release(thumb);
		df_image_release(image);
	}
	df_files_free(&ff);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(previous);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The scan loops hand their rows to the database in groups. One row at a time found the write queue
// empty every time, so it woke the database thread - and opened a transaction - once per file.
static void should_hand_scan_results_to_the_database_in_groups(dd_test* t)
{
	struct
	{
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state_init(&storage->index, &locations);

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t excl_buf[DF_PATH_CAP];
	const dd_string test_files = df_test_files_folder(dd_slice_of(root_buf, sizeof root_buf));
	const dd_string excl1 = combine_path(test_files, df_cs("excluded1"), dd_slice_of(excl_buf, sizeof excl_buf));

	df_index_roots paths;
	df_index_roots_init(&paths);
	const dd_string root_interned = df_intern(test_files);
	const dd_string excl1_interned = df_intern(excl1);
	const dd_string excl_wild = df_intern(df_cs("exclud*2"));
	(void)df_array_append(&paths.folders, dd_view_of(&root_interned, sizeof root_interned));
	(void)df_array_append(&paths.excludes, dd_view_of(&excl1_interned, sizeof excl1_interned));
	(void)df_array_append(&paths.exclude_wildcards, dd_view_of(&excl_wild, sizeof excl_wild));

	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &paths, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	const size_t drains = df_async_waiting(DF_QUEUE_DATABASE);
	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	df_handoff_queue_take_all(&storage->index.db_writes, &writes);
	const size_t rows = writes.count;
	for (size_t i = 0; i < writes.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&writes, i));
	}
	df_array_free(&writes);

	// Without the fixtures actually being scanned the comparison below would pass vacuously.
	df_expect_i32_eq(t, DF_TEST_EXPECTED_CACHED_ITEM_COUNT, storage->index.stats.media_item_count, "cached item count",
	                 __FILE__, __LINE__);
	char msg[128];
	(void)snprintf(msg, sizeof msg, "rows written: %zu", rows);
	df_expect_bool_eq(t, true, rows >= 40, msg, __FILE__, __LINE__);

	// One drain per row is the defect. Grouping cannot need more than one per 64-row group.
	(void)snprintf(msg, sizeof msg, "database drains %zu for %zu rows", drains, rows);
	df_expect_bool_eq(t, true, drains <= rows / 8, msg, __FILE__, __LINE__);

	(void)df_async_drain(256);
	df_index_roots_free(&paths);
	df_index_state_free(&storage->index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void read_stated_colour(df_item_metadata* md)
{
	df_item_details details = *df_item_details_of(md);
	df_item_metadata_read_colour(md, &details);
	df_item_metadata_set_details(md, &details);
}

/* Files of one album, camera or codec hold one details record between them, so two that say the same are the same
   record, and changing one file's leaves the other's alone. */
static void should_share_equal_item_details(dd_test* t)
{
	df_item_metadata first = df_item_metadata_empty();
	df_item_metadata second = df_item_metadata_empty();
	df_expect_bool_eq(t, true, df_item_details_of(NULL) != NULL && df_item_details_of(&first)->season == 0,
	                  "no details read as empty ones", __FILE__, __LINE__);

	df_item_details details = {0};
	details.album = df_interned_of(df_cs("Shared details album"));
	details.track = (df_xy16){3, 12};
	details.gps_speed = 1.5f;
	df_item_metadata_set_details(&first, &details);
	df_item_metadata_set_details(&second, &details);
	df_expect_bool_eq(t, true, df_item_details_of(&first) == df_item_details_of(&second),
	                  "equal details are one record", __FILE__, __LINE__);

	details.season = 4;
	df_item_metadata_set_details(&second, &details);
	df_expect_i32_eq(t, 0, (int32_t)df_item_details_of(&first)->season, "the first keeps its own", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, (int32_t)df_item_details_of(&second)->season, "the second is changed", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Shared details album"), df_interned_text(df_item_details_of(&second)->album),
	                  "and keeps the rest", __FILE__, __LINE__);

	const df_item_details none = {0};
	df_item_metadata_set_details(&second, &none);
	df_expect_bool_eq(t, true, df_interned_is_empty(second.details), "details with nothing in them take no record",
	                  __FILE__, __LINE__);
}

static void should_hold_picture_hashes_only_where_a_file_has_them(dd_test* t)
{
	df_index_file file = {0};
	const df_phash_rotations none = df_index_file_phash(&file);
	df_expect_bool_eq(t, true, none.h[3] == 0, "none read as zero", __FILE__, __LINE__);
	df_index_file_set_phash(&file, (df_phash_rotations){{1, 2, 3, UINT64_MAX}});
	const df_phash_rotations held = df_index_file_phash(&file);
	df_expect_bool_eq(t, true, file.has_phash && held.h[0] == 1 && held.h[2] == 3 && held.h[3] == UINT64_MAX,
	                  "every rotation reads back", __FILE__, __LINE__);
	df_index_file_clear_phash(&file);
	const df_phash_rotations cleared = df_index_file_phash(&file);
	df_expect_bool_eq(t, false, file.has_phash || cleared.h[0] != 0, "and clears", __FILE__, __LINE__);
}

static void should_pack_item_properties(dd_test* t)
{
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t file_buf[DF_PATH_CAP];
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string file_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(file_buf, sizeof file_buf));

	df_item_metadata md = df_extract_properties(file_path, DF_TEST_META_ALL);
	df_test_set_detail(&md, album, df_interned_of(df_cs("test")));
	md.orientation = DD_ORIENTATION_BOTTOM_RIGHT;
	md.people = df_interned_of(df_cs("\"Jane Doe\" Ann"));
	df_faces_stored_region sr;
	memset(&sr, 0, sizeof sr);
	sr.name = df_intern(df_cs("Jane Doe"));
	sr.has_area = true;
	sr.area = (df_rectd){0.25, 0.5, 0.125, 0.25};
	md.face_regions = df_interned_of(
		df_faces_pack_regions((df_faces_stored_region_view){&sr, 1}, (ld_size){4000, 3000}));

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);
	(void)df_metadata_packer_pack(&packer, &md);

	df_item_metadata unpacked = df_item_metadata_empty();
	df_metadata_unpacker unpacker;
	df_metadata_unpacker_init(&unpacker, df_metadata_packer_cdata(&packer));
	df_metadata_unpacker_unpack(&unpacker, &unpacked);

	df_expect_metadata(t, &md, &unpacked, "index", __FILE__, __LINE__);
	df_expect_orientation_eq(t, md.orientation, unpacked.orientation, "index orientation", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(md.people), df_interned_text(unpacked.people), "whom the picture names",
	                   __FILE__, __LINE__);
	df_expect_text_eq(t, df_interned_text(md.face_regions), df_interned_text(unpacked.face_regions), "and where",
	                  __FILE__, __LINE__);
	df_metadata_packer_free(&packer);

	df_test_set_detail(&md, audio_sample_rate, 192000);
	df_test_set_detail(&md, audio_channels, 6);

	df_metadata_packer audio_packer;
	(void)df_metadata_packer_init(&audio_packer);
	(void)df_metadata_packer_pack(&audio_packer, &md);

	df_item_metadata audio_unpacked = df_item_metadata_empty();
	df_metadata_unpacker audio_unpacker;
	df_metadata_unpacker_init(&audio_unpacker, df_metadata_packer_cdata(&audio_packer));
	df_metadata_unpacker_unpack(&audio_unpacker, &audio_unpacked);

	df_expect_i32_eq(t, 6, (int32_t)df_item_details_of(&audio_unpacked)->audio_channels, "audio channels round trip",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, 192000u, df_item_details_of(&audio_unpacked)->audio_sample_rate,
	                 "high audio sample rate round trips", __FILE__, __LINE__);
	df_metadata_packer_free(&audio_packer);

	df_metadata_packer legacy_audio;
	(void)df_metadata_packer_init(&legacy_audio);
	legacy_audio.data.p[1] = 1;
	(void)df_metadata_packer_write_u16(&legacy_audio, DF_PROP_AUDIO_SAMPLE_RATE, 65535);

	df_item_metadata legacy_unpacked = df_item_metadata_empty();
	df_metadata_unpacker legacy_unpacker;
	df_metadata_unpacker_init(&legacy_unpacker, df_metadata_packer_cdata(&legacy_audio));
	df_metadata_unpacker_unpack(&legacy_unpacker, &legacy_unpacked);
	df_expect_u32_eq(t, 65535u, df_item_details_of(&legacy_unpacked)->audio_sample_rate,
	                 "legacy 16-bit sample rate remains readable", __FILE__, __LINE__);
	df_metadata_packer_free(&legacy_audio);

	const int16_t bad_ratings[3] = {-32768, -2, 6};
	for (size_t i = 0; i < 3; ++i)
	{
		df_metadata_packer bad_rating;
		(void)df_metadata_packer_init(&bad_rating);
		(void)df_metadata_packer_write_i16(&bad_rating, DF_PROP_RATING, bad_ratings[i]);
		df_item_metadata bad_unpacked = df_item_metadata_empty();
		df_metadata_unpacker bad_unpacker;
		df_metadata_unpacker_init(&bad_unpacker, df_metadata_packer_cdata(&bad_rating));
		df_metadata_unpacker_unpack(&bad_unpacker, &bad_unpacked);
		df_expect_i32_eq(t, 0, (int32_t)bad_unpacked.rating, "out-of-range cached rating is ignored", __FILE__,
		                 __LINE__);
		df_metadata_packer_free(&bad_rating);
	}

	const int16_t good_ratings[7] = {-1, 0, 1, 2, 3, 4, 5};
	for (size_t i = 0; i < 7; ++i)
	{
		df_metadata_packer good_rating;
		(void)df_metadata_packer_init(&good_rating);
		(void)df_metadata_packer_write_i16(&good_rating, DF_PROP_RATING, good_ratings[i]);
		df_item_metadata good_unpacked = df_item_metadata_empty();
		df_metadata_unpacker good_unpacker;
		df_metadata_unpacker_init(&good_unpacker, df_metadata_packer_cdata(&good_rating));
		df_metadata_unpacker_unpack(&good_unpacker, &good_unpacked);
		df_expect_i32_eq(t, (int32_t)good_ratings[i], (int32_t)good_unpacked.rating, "valid cached rating survives",
		                 __FILE__, __LINE__);
		df_metadata_packer_free(&good_rating);
	}

	// The panorama flag is only useful if it survives the re-index that fills it, and it is written
	// after the properties an older build stops unpacking at, so its round trip is asserted here.
	md.panorama = DF_PANORAMA_EQUIRECTANGULAR;

	df_metadata_packer pano_packer;
	(void)df_metadata_packer_init(&pano_packer);
	(void)df_metadata_packer_pack(&pano_packer, &md);

	df_item_metadata pano_unpacked = df_item_metadata_empty();
	df_metadata_unpacker pano_unpacker;
	df_metadata_unpacker_init(&pano_unpacker, df_metadata_packer_cdata(&pano_packer));
	df_metadata_unpacker_unpack(&pano_unpacker, &pano_unpacked);

	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_EQUIRECTANGULAR, (int32_t)pano_unpacked.panorama,
	                 "index panorama projection", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_metadata_is_panorama(&pano_unpacked), "and it reads back as a panorama",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_metadata_is_panorama(&unpacked), "while a file that declared none stays none",
	                  __FILE__, __LINE__);
	df_metadata_packer_free(&pano_packer);

	// How a picture is coded, and what a disk holds, are written after them, for the same reason. A record from before
	// colour was kept as the file states it holds the names read from it, and they still read.
	df_test_set_detail(&md, icc_profile, df_interned_empty());
	df_test_set_detail(&md, colour_primaries, 0);
	df_test_set_detail(&md, colour_transfer, 0);
	df_test_set_detail(&md, color_profile, df_interned_of(df_cs("Display P3")));
	md.hdr = DF_HDR_HLG;
	md.bit_depth = 10;
	md.frame_rate = 29.97f;
	md.picture_flags = DF_PICTURE_ANIMATED | DF_PICTURE_ALPHA;
	df_test_set_detail(&md, contents, df_interned_of(df_cs("ACE OF ACES+\nA1")));

	df_metadata_packer coding_packer;
	(void)df_metadata_packer_init(&coding_packer);
	(void)df_metadata_packer_pack(&coding_packer, &md);

	df_item_metadata coding = df_item_metadata_empty();
	df_metadata_unpacker coding_unpacker;
	df_metadata_unpacker_init(&coding_unpacker, df_metadata_packer_cdata(&coding_packer));
	df_metadata_unpacker_unpack(&coding_unpacker, &coding);

	df_expect_text_ieq(t, df_cs("Display P3"), df_interned_text(df_item_details_of(&coding)->color_profile),
	                   "color profile round trips", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_HDR_HLG, (int32_t)coding.hdr, "HDR round trips", __FILE__, __LINE__);
	df_expect_i32_eq(t, 10, (int32_t)coding.bit_depth, "bit depth round trips", __FILE__, __LINE__);
	df_expect_near(t, 29.97, (double)coding.frame_rate, 0.001, "frame rate round trips", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_metadata_is_animated(&coding) && df_item_metadata_has_alpha(&coding),
	                  "animation and transparency round trip", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("ACE OF ACES+\nA1"), df_interned_text(df_item_details_of(&coding)->contents),
	                   "contents round trip", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_item_metadata_is_hdr(&unpacked) || df_item_metadata_is_animated(&unpacked) ||
	                      df_item_metadata_has_alpha(&unpacked),
	                  "while a file that says none of these reads back none", __FILE__, __LINE__);
	df_metadata_packer_free(&coding_packer);

	// The colour a file states is kept as it states it, and what it is called read as the record is, so naming it
	// better later needs no file read again.
	df_item_metadata stated = df_item_metadata_empty();
	df_test_set_detail(&stated, colour_primaries, 12);
	df_test_set_detail(&stated, colour_transfer, 18);
	stated.picture_flags = DF_PICTURE_GAIN_MAP;
	read_stated_colour(&stated);
	df_expect_text_ieq(t, df_cs("Display P3"), df_interned_text(df_item_details_of(&stated)->color_profile),
	                   "primaries named", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_HDR_HLG, (int32_t)stated.hdr, "and HDR by its transfer", __FILE__, __LINE__);

	df_metadata_packer stated_packer;
	(void)df_metadata_packer_init(&stated_packer);
	(void)df_metadata_packer_pack(&stated_packer, &stated);
	df_item_metadata stated_read = df_item_metadata_empty();
	df_metadata_unpacker stated_unpacker;
	df_metadata_unpacker_init(&stated_unpacker, df_metadata_packer_cdata(&stated_packer));
	df_metadata_unpacker_unpack(&stated_unpacker, &stated_read);
	df_expect_i32_eq(t, 12, (int32_t)df_item_details_of(&stated_read)->colour_primaries, "the primaries as stated",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 18, (int32_t)df_item_details_of(&stated_read)->colour_transfer, "the transfer as stated",
	                 __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Display P3"), df_interned_text(df_item_details_of(&stated_read)->color_profile),
	                   "named as it is read", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_HDR_HLG, (int32_t)stated_read.hdr, "HDR as it is read", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (stated_read.picture_flags & DF_PICTURE_GAIN_MAP) != 0,
	                  "with the gain map an HLG transfer outranks still kept", __FILE__, __LINE__);
	df_metadata_packer_free(&stated_packer);

	df_test_set_detail(&stated, icc_profile, df_interned_of(df_cs("Adobe RGB (1998)")));
	df_test_set_detail(&stated, colour_primaries, 1);
	df_test_set_detail(&stated, colour_transfer, 0);
	stated.picture_flags = DF_PICTURE_VIDEO;
	read_stated_colour(&stated);
	df_expect_text_ieq(t, df_cs("Adobe RGB (1998)"), df_interned_text(df_item_details_of(&stated)->color_profile),
	                   "an ICC profile is named by its own name", __FILE__, __LINE__);
	df_test_set_detail(&stated, icc_profile, df_interned_empty());
	read_stated_colour(&stated);
	df_expect_text_ieq(t, df_cs("BT.709"), df_interned_text(df_item_details_of(&stated)->color_profile),
	                   "and a video's sRGB primaries as BT.709", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_HDR_NONE, (int32_t)stated.hdr, "standard range", __FILE__, __LINE__);
}

static size_t read_pack_len(const uint8_t* bytes, size_t* pos)
{
	size_t result = bytes[(*pos)++];
	if (result == 0xff)
	{
		result = (size_t)bytes[(*pos)++];
		result |= (size_t)bytes[(*pos)++] << 8;
	}
	else if (result == 0xfe)
	{
		result = (size_t)bytes[(*pos)++];
		result |= (size_t)bytes[(*pos)++] << 8;
		result |= (size_t)bytes[(*pos)++] << 16;
		result |= (size_t)bytes[(*pos)++] << 24;
	}
	return result;
}

static void should_write_pack_rows_a_rollback_build_can_read(dd_test* t)
{
	df_item_metadata md = df_item_metadata_empty();
	df_test_set_detail(&md, album, df_interned_of(df_cs("rollback")));
	md.rating = 4;
	md.width = 640;
	md.height = 480;
	df_test_set_detail(&md, audio_sample_rate, 192000);
	df_test_set_detail(&md, audio_channels, 2);

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);
	(void)df_metadata_packer_pack(&packer, &md);

	const dd_view_u8 data = df_metadata_packer_cdata(&packer);
	df_expect_i32_eq(t, 1, (int32_t)data.p[1], "outer pack version remains rollback-readable", __FILE__, __LINE__);

	size_t pos = 2;
	bool album_seen = false;
	bool rating_seen = false;
	bool dimensions_seen = false;
	bool channels_seen = false;
	bool sample_rate_seen = false;
	bool full_sample_rate_stops_old_reader = false;

	while (pos + 2 <= data.len)
	{
		uint16_t id = (uint16_t)data.p[pos++];
		id |= (uint16_t)((uint16_t)data.p[pos++] << 8);
		const size_t len = read_pack_len(data.p, &pos);
		const uint8_t* value = data.p + pos;

		if (id == DF_PROP_ALBUM)
		{
			album_seen = dd_string_eq(dd_string_make(value, len), df_cs("rollback"));
		}
		else if (id == DF_PROP_RATING && len == sizeof(int16_t))
		{
			int16_t rating = 0;
			memcpy(&rating, value, sizeof rating);
			rating_seen = rating == 4;
		}
		else if (id == DF_PROP_DIMENSIONS && len == sizeof(df_xy32))
		{
			df_xy32 dimensions;
			memcpy(&dimensions, value, sizeof dimensions);
			dimensions_seen = dimensions.x == 640 && dimensions.y == 480;
		}
		else if (id == DF_PROP_AUDIO_CHANNELS && len == sizeof(uint16_t))
		{
			uint16_t channels = 0;
			memcpy(&channels, value, sizeof channels);
			channels_seen = channels == 2;
		}
		else if (id == DF_PROP_AUDIO_SAMPLE_RATE)
		{
			uint16_t sample_rate = 0;
			memcpy(&sample_rate, value, sizeof sample_rate);
			sample_rate_seen = len == sizeof(uint16_t) && sample_rate == UINT16_MAX;
		}
		else if (id == DF_PROP_AUDIO_SAMPLE_RATE_FULL)
		{
			full_sample_rate_stops_old_reader = true;
			break;
		}

		pos += len;
	}

	df_expect_bool_eq(t, true, album_seen, "rollback reader keeps text fields", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rating_seen, "rollback reader keeps rating fields", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, dimensions_seen, "rollback reader keeps dimensions fields", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, channels_seen, "rollback reader keeps newly added channels", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sample_rate_seen, "rollback reader sees the saturated legacy sample rate", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, full_sample_rate_stops_old_reader,
	                  "full sample rate is written only after rollback fields", __FILE__, __LINE__);
	df_metadata_packer_free(&packer);

	df_test_set_detail(&md, audio_sample_rate, 48000);
	df_metadata_packer ordinary_packer;
	(void)df_metadata_packer_init(&ordinary_packer);
	(void)df_metadata_packer_pack(&ordinary_packer, &md);
	const dd_view_u8 ordinary_data = df_metadata_packer_cdata(&ordinary_packer);
	pos = 2;
	bool ordinary_rate_seen = false;

	while (pos + 2 <= ordinary_data.len)
	{
		uint16_t id = (uint16_t)ordinary_data.p[pos++];
		id |= (uint16_t)((uint16_t)ordinary_data.p[pos++] << 8);
		const size_t len = read_pack_len(ordinary_data.p, &pos);
		const uint8_t* value = ordinary_data.p + pos;
		if (id == DF_PROP_AUDIO_SAMPLE_RATE)
		{
			uint16_t sample_rate = 0;
			memcpy(&sample_rate, value, sizeof sample_rate);
			ordinary_rate_seen = len == sizeof(uint16_t) && sample_rate == 48000;
			break;
		}
		pos += len;
	}

	df_expect_bool_eq(t, true, ordinary_rate_seen, "rollback reader sees ordinary sample rates exactly", __FILE__,
	                  __LINE__);
	df_metadata_packer_free(&ordinary_packer);
}

// The cache file carries one name across every version, and a build older than the date pack sees a
// user_version above its own and therefore trusts the rows without re-reading them. So a row this
// build writes has to carry the two date properties that build knows, or reinstalling an earlier
// Diffractor dates every file from the filesystem with nothing that would ever repair it.
static void should_write_dates_an_older_build_can_read(dd_test* t)
{
	df_item_metadata md = df_item_metadata_empty();
	df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2019, 5, 4, 9, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add_utc(&md.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2026, 8, 19, 7, 0, 0));
	// Present so the ordering assertion below is not vacuous: these are the first records v1.26.4
	// cannot name, and it stops at them.
	md.altitude = 120.0f;
	df_test_set_detail(&md, gps_speed, 3.0f);

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);
	(void)df_metadata_packer_pack(&packer, &md);

	int32_t original_at = -1;
	int32_t created_at = -1;
	int32_t pack_at = -1;
	int32_t oldest_reader_stops_at = -1;
	int32_t record = 0;

	// Walked by id and length, which is all an older build does: it names what it knows and steps
	// over the rest. v1.26.4 is stricter still - it stops dead at the first id it cannot name - so
	// where the two date records sit matters as much as that they are written.
	df_metadata_unpacker reader;
	df_metadata_unpacker_init(&reader, df_metadata_packer_cdata(&packer));

	while (!df_metadata_unpacker_at_end(&reader))
	{
		const df_prop_id pt = df_metadata_unpacker_read_type(&reader);

		if (pt == DF_PROP_CREATED_EXIF)
		{
			original_at = record;
		}
		else if (pt == DF_PROP_CREATED_UTC)
		{
			created_at = record;
		}
		else if (pt == DF_PROP_DATES_PACKED)
		{
			pack_at = record;
		}

		if (oldest_reader_stops_at < 0 && (pt == DF_PROP_ALTITUDE || pt == DF_PROP_GPS_SPEED))
		{
			oldest_reader_stops_at = record;
		}

		df_metadata_unpacker_skip_val(&reader);
		++record;
	}

	df_expect_bool_eq(t, true, pack_at >= 0, "the pack is written", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, original_at >= 0, "and the Original date an older build reads", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, created_at >= 0, "and the Created instant an older build reads", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, oldest_reader_stops_at >= 0, "the record the oldest reader stops at is present",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, original_at < oldest_reader_stops_at, "the Original date precedes it", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, created_at < oldest_reader_stops_at, "and so does the Created instant", __FILE__,
	                  __LINE__);

	// This build must not read its own compatibility copy back as a source, or every re-loaded row
	// would claim a legacy reading it never had - and the copies precede the pack, so with four
	// groups they could evict a real one.
	df_item_metadata unpacked = df_item_metadata_empty();
	df_metadata_unpacker unpacker;
	df_metadata_unpacker_init(&unpacker, df_metadata_packer_cdata(&packer));
	df_metadata_unpacker_unpack(&unpacker, &unpacked);

	df_expect_date_eq(t, make_date(2019, 5, 4, 9, 0, 0), df_date_pack_original(&unpacked.dates),
	                  "the pack answers Original", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_date_pack_has_source(&unpacked.dates, DF_DATE_SOURCE_LEGACY_ORIGINAL),
	                  "and the copy written for an older build is not read back as a source", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_date_pack_has_source(&unpacked.dates, DF_DATE_SOURCE_LEGACY_CREATED),
	                  "for either date", __FILE__, __LINE__);
	df_metadata_packer_free(&packer);

	// A row written before the pack existed has no pack, and those same records are then the only
	// dates there are.
	df_metadata_packer legacy_only;
	(void)df_metadata_packer_init(&legacy_only);
	(void)df_metadata_packer_write_i64(&legacy_only, DF_PROP_CREATED_EXIF, make_date_ymd(2011, 2, 3));

	df_item_metadata from_legacy = df_item_metadata_empty();
	df_metadata_unpacker legacy_reader;
	df_metadata_unpacker_init(&legacy_reader, df_metadata_packer_cdata(&legacy_only));
	df_metadata_unpacker_unpack(&legacy_reader, &from_legacy);

	df_expect_date_eq(t, make_date_ymd(2011, 2, 3), df_date_pack_original(&from_legacy.dates),
	                  "a pre-pack row still answers", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&from_legacy.dates, DF_DATE_SOURCE_LEGACY_ORIGINAL),
	                  "at legacy authority, so the re-scan replaces it", __FILE__, __LINE__);
	df_metadata_packer_free(&legacy_only);
}

static void push_bytes_val(df_array* body, const void* v, size_t sz)
{
	(void)df_array_append(body, dd_view_u8_make((const uint8_t*)v, sz));
}

// A later release may append a field to a group record or to the pack's trailer. The stored body
// states how long each is, so this build steps over what it does not know and keeps the dates.
// Without that, a format change would cost every user a full re-index.
static void should_read_a_date_pack_written_by_a_later_release(dd_test* t)
{
	const uint8_t extra = 4;
	const uint8_t stride = (uint8_t)(18 + extra);
	const uint8_t trailer = (uint8_t)(8 + extra);

	df_array body;
	df_array_init(&body, 1);
	const uint8_t hdr[4] = {9, 1, stride, trailer};
	push_bytes_val(&body, hdr, sizeof hdr);

	const uint64_t src = DF_DATE_SOURCE_EXIF_ORIGINAL;
	const int64_t dt = make_date(2019, 5, 4, 9, 0, 0);
	const int16_t off = DF_DATE_PACK_NO_OFFSET;
	push_bytes_val(&body, &src, sizeof src);
	push_bytes_val(&body, &dt, sizeof dt);
	push_bytes_val(&body, &off, sizeof off);
	const uint8_t pad[4] = {0x5a, 0x5a, 0x5a, 0x5a};
	push_bytes_val(&body, pad, extra);

	const uint64_t ov = DF_DATE_SOURCE_RIP_DATE;
	push_bytes_val(&body, &ov, sizeof ov);
	push_bytes_val(&body, pad, extra);

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);
	(void)df_metadata_packer_write_prop_id(&packer, DF_PROP_DATES_PACKED);
	(void)df_metadata_packer_write_len(&packer, body.count);
	(void)df_array_append(&packer.data, df_array_bytes(&body));
	(void)df_metadata_packer_write_i16(&packer, DF_PROP_RATING, 3);
	df_array_free(&body);

	df_item_metadata unpacked = df_item_metadata_empty();
	df_metadata_unpacker unpacker;
	df_metadata_unpacker_init(&unpacker, df_metadata_packer_cdata(&packer));
	df_metadata_unpacker_unpack(&unpacker, &unpacked);
	df_metadata_packer_free(&packer);

	df_expect_date_eq(t, make_date(2019, 5, 4, 9, 0, 0), df_date_pack_original(&unpacked.dates),
	                  "a longer group record still yields its date", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&unpacked.dates, DF_DATE_SOURCE_RIP_DATE),
	                  "and a longer trailer still yields the overflow mask", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)unpacked.rating, "and the record after it is not knocked out of alignment",
	                 __FILE__, __LINE__);
}

// A pack can be structurally perfect and still restore nothing: a later release may name a date
// source this build has no member for, and every group in the body may carry only that. Recording
// "a pack was read" rather than "a date was restored" would then discard the plain date records
// written beside the pack for exactly this case, and the row would answer with no date at all -
// the same defect as a refused pack, one level further down.
static void should_fall_back_when_a_pack_names_no_source_this_build_knows(dd_test* t)
{
	const uint64_t unknown_source = UINT64_C(1) << 40;

	df_array body;
	df_array_init(&body, 1);
	const uint8_t hdr[4] = {2, 1, 18, 8};
	push_bytes_val(&body, hdr, sizeof hdr);

	const int64_t dt = make_date(2031, 7, 1, 12, 0, 0);
	const int16_t off = DF_DATE_PACK_NO_OFFSET;
	const uint64_t ov = 0;
	push_bytes_val(&body, &unknown_source, sizeof unknown_source);
	push_bytes_val(&body, &dt, sizeof dt);
	push_bytes_val(&body, &off, sizeof off);
	push_bytes_val(&body, &ov, sizeof ov);

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);
	// Production order: the copies an older build reads are written before the pack.
	(void)df_metadata_packer_write_i64(&packer, DF_PROP_CREATED_EXIF, make_date_ymd(2011, 2, 3));
	(void)df_metadata_packer_write_prop_id(&packer, DF_PROP_DATES_PACKED);
	(void)df_metadata_packer_write_len(&packer, body.count);
	(void)df_array_append(&packer.data, df_array_bytes(&body));
	df_array_free(&body);

	df_item_metadata unpacked = df_item_metadata_empty();
	df_metadata_unpacker unpacker;
	df_metadata_unpacker_init(&unpacker, df_metadata_packer_cdata(&packer));
	df_metadata_unpacker_unpack(&unpacker, &unpacked);
	df_metadata_packer_free(&packer);

	df_expect_date_eq(t, make_date_ymd(2011, 2, 3), df_date_pack_original(&unpacked.dates),
	                  "the row answers from the record written beside the pack", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&unpacked.dates, DF_DATE_SOURCE_LEGACY_ORIGINAL),
	                  "at legacy authority, so a re-scan still replaces it", __FILE__, __LINE__);
}

static void should_store_webservice_results(dd_test* t)
{
	uint8_t idx_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);
	df_database db;
	df_database_init(&db, &index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	const dd_string key = df_cs("key   xxxxxxxxxx");
	const dd_string value = df_cs(DF_TEST_LONG_TEXT);
	df_database_web_service_cache_put(&db, key, value);

	df_array result;
	df_array_init(&result, 1);
	(void)df_database_web_service_cache_get(&db, key, &result);
	df_expect_text_ieq(t, value, dd_string_make(result.p, result.count), "web_service_cache", __FILE__, __LINE__);
	df_array_free(&result);

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
}

static void should_bound_webservice_cache(dd_test* t)
{
	uint8_t idx_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);
	df_database db;
	df_database_init(&db, &index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	for (int32_t i = 0; i <= 1000; ++i)
	{
		char key[32];
		(void)snprintf(key, sizeof key, "key%d", (int)i);
		df_database_web_service_cache_put(&db, df_cs(key), df_cs("value"));
	}

	df_array res0;
	df_array_init(&res0, 1);
	(void)df_database_web_service_cache_get(&db, df_cs("key0"), &res0);
	df_expect_bool_eq(t, true, res0.count == 0, "oldest web cache entry evicted", __FILE__, __LINE__);
	df_array_free(&res0);

	df_array res1000;
	df_array_init(&res1000, 1);
	(void)df_database_web_service_cache_get(&db, df_cs("key1000"), &res1000);
	df_expect_text_ieq(t, df_cs("value"), dd_string_make(res1000.p, res1000.count), "newest web cache entry retained",
	                   __FILE__, __LINE__);
	df_array_free(&res1000);

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
}

static void should_index(dd_test* t)
{
	df_test_shared_context* stc = df_test_shared_context_get(t);
	if (!DD_EXPECT(t, stc != NULL))
	{
		return;
	}

	df_expect_i32_eq(t, DF_TEST_EXPECTED_CACHED_ITEM_COUNT, stc->test_index.stats.media_item_count, "cached item count",
	                 __FILE__, __LINE__);

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t test_buf[DF_PATH_CAP];
	uint8_t cr2_buf[DF_PATH_CAP];
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string test_jpg = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(test_buf, sizeof test_buf));
	const dd_string cr2_path = combine_path(test_files, df_cs("Gherkin.CR2"), dd_slice_of(cr2_buf, sizeof cr2_buf));

	df_item_metadata expected_md = df_expected_test_jpg();
	expected_md.file_name = df_interned_of(df_cs("Test.jpg"));
	df_item_metadata actual_test = df_item_metadata_empty();
	if (DD_EXPECT(t, df_metadata_from_cache(&stc->test_index, test_jpg, &actual_test)))
	{
		df_expect_metadata(t, &expected_md, &actual_test, "Test.jpg", __FILE__, __LINE__);
	}

	df_item_metadata actual_cr2 = df_item_metadata_empty();
	if (DD_EXPECT(t, df_metadata_from_cache(&stc->test_index, cr2_path, &actual_cr2)))
	{
		df_expect_text_ieq(t, df_cs("Canon"), df_interned_text(actual_cr2.camera_manufacturer), "camera_manufacturer",
		                   __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("United Kingdom"), df_interned_text(actual_cr2.location_country),
		                   "location_country", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("\xC2\xA9 Mark Ridgwell"),
		                   df_interned_text(df_item_details_of(&actual_cr2)->copyright_notice), "copyright_notice",
		                   __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("\"Mark Ridgwell\""),
		                   df_interned_text(df_item_details_of(&actual_cr2)->copyright_creator), "copyright_creator",
		                   __FILE__, __LINE__);
	}
}

static void should_parse_roots(dd_test* t)
{
	struct
	{
		char text2[DF_PATH_CAP * 2];
		char text3[DF_PATH_CAP * 2];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t excl_buf[DF_PATH_CAP];
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string exclude_files_folder = combine_path(test_files, df_cs("excluded1"),
	                                                    dd_slice_of(excl_buf, sizeof excl_buf));

	df_index_roots roots1;
	df_index_roots_init(&roots1);
	df_parse_more_folders(&roots1, test_files);
	df_expect_size_eq(t, 0, roots1.files.count, "parsed files", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, roots1.excludes.count, "parsed excludes", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, roots1.folders.count, "parsed folder", __FILE__, __LINE__);
	if (roots1.folders.count >= 1)
	{
		df_expect_text_ieq(t, test_files, *(const dd_string*)df_array_at(&roots1.folders, 0), "parsed folder", __FILE__,
		                   __LINE__);
	}
	df_index_roots_free(&roots1);

	(void)snprintf(storage->text2, sizeof storage->text2, " - %.*s\n%.*s", (int)exclude_files_folder.len,
	               (const char*)exclude_files_folder.p, (int)test_files.len, (const char*)test_files.p);
	df_index_roots roots2;
	df_index_roots_init(&roots2);
	df_parse_more_folders(&roots2, df_cs(storage->text2));
	df_expect_size_eq(t, 0, roots2.files.count, "parsed files", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, roots2.excludes.count, "parsed excludes", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, roots2.folders.count, "parsed folder", __FILE__, __LINE__);
	if (roots2.folders.count >= 1)
	{
		df_expect_text_ieq(t, test_files, *(const dd_string*)df_array_at(&roots2.folders, 0), "parsed folder", __FILE__,
		                   __LINE__);
	}
	if (roots2.excludes.count >= 1)
	{
		df_expect_text_ieq(t, exclude_files_folder, *(const dd_string*)df_array_at(&roots2.excludes, 0),
		                   "parsed exclude", __FILE__, __LINE__);
	}
	df_index_roots_free(&roots2);

	(void)snprintf(storage->text3, sizeof storage->text3, "- secret\n%.*s\n -exclude*", (int)test_files.len,
	               (const char*)test_files.p);
	df_index_roots roots3;
	df_index_roots_init(&roots3);
	df_parse_more_folders(&roots3, df_cs(storage->text3));
	df_expect_size_eq(t, 0, roots3.files.count, "parsed files", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, roots3.excludes.count, "parsed excludes", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, roots3.folders.count, "parsed folder", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, roots3.exclude_wildcards.count, "parsed exclude wildcards", __FILE__, __LINE__);
	if (roots3.folders.count >= 1)
	{
		df_expect_text_ieq(t, test_files, *(const dd_string*)df_array_at(&roots3.folders, 0), "parsed folder", __FILE__,
		                   __LINE__);
	}
	if (roots3.exclude_wildcards.count >= 2)
	{
		const dd_string w0 = *(const dd_string*)df_array_at(&roots3.exclude_wildcards, 0);
		const dd_string w1 = *(const dd_string*)df_array_at(&roots3.exclude_wildcards, 1);
		const bool has_exclude = df_text_ieq(w0, df_cs("exclude*")) || df_text_ieq(w1, df_cs("exclude*"));
		const bool has_secret = df_text_ieq(w0, df_cs("secret")) || df_text_ieq(w1, df_cs("secret"));
		df_expect_bool_eq(t, true, has_exclude, "parsed exclude*", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_secret, "parsed secret", __FILE__, __LINE__);
	}
	df_index_roots_free(&roots3);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_parse_drive_label_roots(dd_test* t)
{
	// A device label (volume name) entered in the collection list should resolve
	// to the matching drive by its volume label - not by its drive letter.
	//
	// What a mounted volume is called differs by platform; that it is found by its label does not.
	const bool win_paths = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const dd_string drive_path = win_paths ? df_cs("X:\\") : df_cs("/mnt/diffractor-test");

	df_array drives;
	df_array_init(&drives, sizeof(df_drive_label));
	df_drive_label* dl = (df_drive_label*)df_array_push(&drives);
	if (dl != NULL)
	{
		dl->path = drive_path;
		dl->label = df_cs("DiffractorTestLabel");
	}

	// A label matching the drive's volume name resolves to that drive's path
	// (rather than being stored as the bare label text).
	df_index_roots roots;
	df_index_roots_init(&roots);
	df_parse_more_folders_with_drives(&roots, df_cs("DiffractorTestLabel"), &drives);
	df_expect_size_eq(t, 1, roots.folders.count, "matching label count", __FILE__, __LINE__);
	if (roots.folders.count >= 1)
	{
		df_expect_text_ieq(t, drive_path, *(const dd_string*)df_array_at(&roots.folders, 0),
		                   "device label resolved to drive path", __FILE__, __LINE__);
	}
	df_index_roots_free(&roots);
	df_array_free(&drives);
}

static void should_apply_collection_exclusions_before_membership_shortcuts(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t excl_buf[DF_PATH_CAP];
		uint8_t sib_buf[DF_PATH_CAP];
		uint8_t leaf_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst1_buf[DF_PATH_CAP];
	uint8_t dst2_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("excluded-membership"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string excluded = combine_path(root, df_cs("secret"),
	                                        dd_slice_of(storage->excl_buf, sizeof storage->excl_buf));
	const dd_string sibling = combine_path(root, df_cs("public"),
	                                       dd_slice_of(storage->sib_buf, sizeof storage->sib_buf));
	(void)sys_dir_create_chain(excluded, NULL);
	(void)sys_dir_create_chain(sibling, NULL);

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	(void)copy_file_test(src, combine_path(excluded, df_cs("hidden.jpg"), dd_slice_of(dst1_buf, sizeof dst1_buf)));
	(void)copy_file_test(src, combine_path(sibling, df_cs("shown.jpg"), dd_slice_of(dst2_buf, sizeof dst2_buf)));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	const dd_string excl_i = df_intern(excluded);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	(void)df_array_append(&roots.excludes, dd_view_of(&excl_i, sizeof excl_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);

	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, excluded),
	                  "excluded immediate child is not a member", __FILE__, __LINE__);
	const dd_string leaf = combine_path(excluded, df_cs("leaf"),
	                                    dd_slice_of(storage->leaf_buf, sizeof storage->leaf_buf));
	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, leaf),
	                  "excluded descendants are not members", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, sibling),
	                  "included siblings still use the root shortcut", __FILE__, __LINE__);

	const dd_string excl_photos = combine_path(excluded, df_cs("photos"),
	                                           dd_slice_of(storage->photos_buf, sizeof storage->photos_buf));
	df_index_roots nested_roots;
	df_index_roots_init(&nested_roots);
	const dd_string ep_i = df_intern(excl_photos);
	(void)df_array_append(&nested_roots.folders, dd_view_of(&root_i, sizeof root_i));
	(void)df_array_append(&nested_roots.folders, dd_view_of(&ep_i, sizeof ep_i));
	(void)df_array_append(&nested_roots.excludes, dd_view_of(&excl_i, sizeof excl_i));
	df_index_state_index_roots(&storage->index, &nested_roots, empty_without);
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, excl_photos),
	                  "a nested declared root is not hidden by an ancestor exclude", __FILE__, __LINE__);
	df_index_roots_free(&nested_roots);

	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "recursive indexing does not re-enrol an excluded child", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_restore_cached_offline_collection_descendant_membership(dd_test* t)
{
	struct
	{
		uint8_t base_buf[DF_PATH_CAP];
		uint8_t mp_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t fl_buf[DF_PATH_CAP];
		uint8_t leaf_buf[DF_PATH_CAP];
		uint8_t sec_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t excl_buf[DF_PATH_CAP];
	uint8_t ea_buf[DF_PATH_CAP];
	uint8_t wexcl_buf[DF_PATH_CAP];

	const dd_string base = df_test_temps_next_folder(df_cs("offline-cache-base"),
	                                                 dd_slice_of(storage->base_buf, sizeof storage->base_buf));
	const dd_string missing_parent = combine_path(base, df_cs("missing-parent"),
	                                              dd_slice_of(storage->mp_buf, sizeof storage->mp_buf));
	const dd_string root = combine_path(missing_parent, df_cs("offline-cache-root"),
	                                    dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string fileless = combine_path(root, df_cs("fileless"),
	                                        dd_slice_of(storage->fl_buf, sizeof storage->fl_buf));
	const dd_string leaf = combine_path(fileless, df_cs("leaf"),
	                                    dd_slice_of(storage->leaf_buf, sizeof storage->leaf_buf));
	const dd_string secret = combine_path(root, df_cs("secret"),
	                                      dd_slice_of(storage->sec_buf, sizeof storage->sec_buf));
	const dd_string excluded = combine_path(secret, df_cs("leaf"), dd_slice_of(excl_buf, sizeof excl_buf));
	const dd_string eadir = combine_path(root, df_cs("@eaDir"), dd_slice_of(ea_buf, sizeof ea_buf));
	const dd_string wildcard_excluded = combine_path(eadir, df_cs("leaf"), dd_slice_of(wexcl_buf, sizeof wexcl_buf));

	const int64_t scanned = make_date_ymd(2026, 1, 1);
	const df_db_item member = make_cached_db_item(df_cs("cached.jpg"), scanned, 0, df_string_empty());
	const df_db_item hidden = make_cached_db_item(df_cs("hidden.jpg"), scanned, 0, df_string_empty());

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_state_merge_folder(&storage->index, root, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&storage->index, leaf, (df_db_item_view){&member, 1});
	df_index_state_merge_folder(&storage->index, excluded, (df_db_item_view){&hidden, 1});
	df_index_state_merge_folder(&storage->index, wildcard_excluded, (df_db_item_view){&hidden, 1});
	df_index_state_cache_load_complete(&storage->index);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	const dd_string sec_i = df_intern(secret);
	const dd_string ea_i = df_intern(df_cs("@eaDir"));
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	(void)df_array_append(&roots.excludes, dd_view_of(&sec_i, sizeof sec_i));
	(void)df_array_append(&roots.exclude_wildcards, dd_view_of(&ea_i, sizeof ea_i));

	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "cached descendants below fileless offline ancestors stay in the collection", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_index_state_is_init_complete(&storage->index),
	                  "retaining offline descendants does not make discovery incomplete", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_not_restore_deleted_cached_collection_folders(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t del_buf[DF_PATH_CAP];
		uint8_t kept_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("deleted-cache-root"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string deleted = combine_path(root, df_cs("deleted"),
	                                       dd_slice_of(storage->del_buf, sizeof storage->del_buf));
	const dd_string kept = combine_path(root, df_cs("kept"), dd_slice_of(storage->kept_buf, sizeof storage->kept_buf));
	(void)sys_dir_create_chain(kept, NULL);

	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	(void)copy_file_test(src, combine_path(kept, df_cs("kept.jpg"), dd_slice_of(dst_buf, sizeof dst_buf)));

	const df_db_item cached = make_cached_db_item(df_cs("stale.jpg"), make_date_ymd(2026, 1, 1), 0, df_string_empty());

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_index_state_merge_folder(&storage->index, deleted, (df_db_item_view){&cached, 1});
	df_index_state_cache_load_complete(&storage->index);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "cached descendants are restored only below folders whose enumeration failed", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string format_years_array(const df_array* years, dd_slice_u8 out)
{
	char buf[256];
	buf[0] = '\0';
	size_t pos = 0;
	for (size_t i = 0; i < years->count; ++i)
	{
		const int32_t y = *(const int32_t*)df_array_at(years, i);
		const int n = snprintf(buf + pos, sizeof buf - pos, "%s%d", pos > 0 ? " " : "", (int)y);
		if (n > 0 && pos + (size_t)n < sizeof buf)
		{
			pos += (size_t)n;
		}
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, pos));
}

// docs/product.md#selection-and-viewing: On this day's link counts the years its search lists, so what Options leaves
// out - a folder with the folders in it, a person - is left out of the count and of the items it opens alike.
static void should_count_the_years_on_this_day_finds(dd_test* t)
{
	struct
	{
		uint8_t base_buf[DF_PATH_CAP];
		uint8_t miss_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t kept_buf[DF_PATH_CAP];
		uint8_t lo_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search every_year;
		df_search search;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t deep_buf[DF_PATH_CAP];

	const dd_string base = df_test_temps_next_folder(df_cs("otd-base"),
	                                                 dd_slice_of(storage->base_buf, sizeof storage->base_buf));
	const dd_string missing = combine_path(base, df_cs("on-this-day-missing"),
	                                       dd_slice_of(storage->miss_buf, sizeof storage->miss_buf));
	const dd_string root = combine_path(missing, df_cs("collection"),
	                                    dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string kept = combine_path(root, df_cs("kept"), dd_slice_of(storage->kept_buf, sizeof storage->kept_buf));
	const dd_string left_out = combine_path(root, df_cs("left out"),
	                                        dd_slice_of(storage->lo_buf, sizeof storage->lo_buf));
	const dd_string deeper = combine_path(left_out, df_cs("deeper"), dd_slice_of(deep_buf, sizeof deep_buf));

	const int64_t scanned = make_date_ymd(2026, 1, 1);
	const df_db_item kept_items[6] = {
		make_cached_db_item(df_cs("2010.jpg"), scanned, make_date(2010, 12, 24, 9, 0, 0), df_string_empty()),
		make_cached_db_item(df_cs("2015-evening.jpg"), scanned, make_date(2015, 12, 24, 19, 0, 0), df_string_empty()),
		make_cached_db_item(df_cs("2015-morning.jpg"), scanned, make_date(2015, 12, 24, 9, 0, 0), df_string_empty()),
		make_cached_db_item(df_cs("2019.jpg"), scanned, make_date(2019, 12, 24, 12, 0, 0), df_string_empty()),
		make_cached_db_item(df_cs("ann.jpg"), scanned, make_date(2003, 12, 24, 12, 0, 0), df_cs("Ann Lee")),
		make_cached_db_item(df_cs("boxing-day.jpg"), scanned, make_date(2012, 12, 25, 12, 0, 0), df_string_empty()),
	};
	const df_db_item left_out_item = make_cached_db_item(df_cs("2001.jpg"), scanned, make_date(2001, 12, 24, 12, 0, 0),
	                                                     df_string_empty());
	const df_db_item deeper_item = make_cached_db_item(df_cs("2002.jpg"), scanned, make_date(2002, 12, 24, 12, 0, 0),
	                                                   df_string_empty());

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_state_merge_folder(&storage->index, root, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&storage->index, kept, (df_db_item_view){kept_items, 6});
	df_index_state_merge_folder(&storage->index, left_out, (df_db_item_view){&left_out_item, 1});
	df_index_state_merge_folder(&storage->index, deeper, (df_db_item_view){&deeper_item, 1});
	df_index_state_cache_load_complete(&storage->index);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_search_init(&storage->every_year);
	(void)df_on_this_day_search(12, 24, NULL, &storage->every_year);

	df_array years;
	df_array_init(&years, sizeof(int32_t));
	uint8_t ybuf[256];
	(void)df_index_state_years_of_matches(&storage->index, &storage->every_year, &df_test_cancel, df_test_cancel_gen,
	                                      &years);
	df_expect_text_ieq(t, df_cs("2001 2002 2003 2010 2015 2019"),
	                   format_years_array(&years, dd_slice_of(ybuf, sizeof ybuf)),
	                   "each year with an item on the day, once", __FILE__, __LINE__);
	const df_file_group_histogram every_hist = df_index_state_count_matches(&storage->index, &storage->every_year,
	                                                                        &df_test_cancel, df_test_cancel_gen,
	                                                                        DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_i32_eq(t, 7, (int32_t)df_file_group_histogram_total_items(&every_hist).count,
	                 "and its search lists every item that day", __FILE__, __LINE__);

	df_set_on_this_day_exclusions((dd_view_string){&left_out, 1},
	                              (dd_view_string){(const dd_string[]){df_cs("Ann Lee")}, 1});
	const df_on_this_day_exclusions* exclusions = df_current_on_this_day_exclusions();
	df_search_init(&storage->search);
	(void)df_on_this_day_search(12, 24, exclusions, &storage->search);

	df_array_clear(&years);
	(void)df_index_state_years_of_matches(&storage->index, &storage->search, &df_test_cancel, df_test_cancel_gen,
	                                      &years);
	df_expect_text_ieq(t, df_cs("2010 2015 2019"), format_years_array(&years, dd_slice_of(ybuf, sizeof ybuf)),
	                   "what Options leaves out is left out of the count", __FILE__, __LINE__);
	const df_file_group_histogram filtered_hist = df_index_state_count_matches(&storage->index, &storage->search,
	                                                                           &df_test_cancel, df_test_cancel_gen,
	                                                                           DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_i32_eq(t, 4, (int32_t)df_file_group_histogram_total_items(&filtered_hist).count,
	                 "and of the items the link opens", __FILE__, __LINE__);

	if (exclusions != NULL)
	{
		df_shared_release(&exclusions->shared);
	}
	df_set_on_this_day_exclusions((dd_view_string){NULL, 0}, (dd_view_string){NULL, 0});
	df_array_free(&years);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The startup query validates the folder on screen before the database cache reaches it, so the cache
// merges into a node that already holds each file's modified time. A row scanned before the file last
// changed holds hashes of bytes that are gone: adopting them reported an edited picture as identical to
// an untouched copy, and the row kept them for every launch after.
static void should_not_adopt_cached_hashes_older_than_the_file(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t chg_buf[DF_PATH_CAP];
		uint8_t unchg_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_index_state reloaded;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t db_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("merge-after-validation"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string changed = combine_path(root, df_cs("changed.jpg"),
	                                       dd_slice_of(storage->chg_buf, sizeof storage->chg_buf));
	const dd_string unchanged = combine_path(root, df_cs("unchanged.jpg"),
	                                         dd_slice_of(storage->unchg_buf, sizeof storage->unchg_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	(void)copy_file_test(src, changed);
	(void)copy_file_test(src, unchanged);

	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(db_buf, sizeof db_buf));
	const dd_string db_folder = sys_path_folder(db_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(db_path));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state_init(&storage->index, &storage->locations);
		df_database db;
		df_database_init(&db, &storage->index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		df_array rows;
		df_array_init(&rows, sizeof(df_item_db_write));
		{
			df_item_db_write* r = (df_item_db_write*)df_array_push(&rows);
			df_item_db_write_init(r, df_intern(changed));
			r->has_md = true;
			r->md = df_item_metadata_empty();
			r->has_crc32c = true;
			r->crc32c = 0x1111u;
			r->has_metadata_scanned = true;
			r->metadata_scanned = make_date(2000, 1, 1, 0, 0, 0);
		}
		{
			df_item_db_write* r = (df_item_db_write*)df_array_push(&rows);
			df_item_db_write_init(r, df_intern(unchanged));
			r->has_md = true;
			r->md = df_item_metadata_empty();
			r->has_crc32c = true;
			r->crc32c = 0x2222u;
			r->has_metadata_scanned = true;
			r->metadata_scanned = make_date(2100, 1, 1, 0, 0, 0);
		}
		df_database_perform_writes_batch(&db, &rows);
		df_array_free(&rows);

		// The query for the folder on screen gets there first; the cache load arrives after it.
		const df_validate_folder_result v = df_index_state_validate_folder(&storage->index, root, true, sys_utc_now());
		if (v.folder != NULL)
		{
			df_index_folder_release(v.folder);
		}
		(void)df_database_load_index_values(&db, NULL);

		df_index_file f_chg;
		df_index_file f_unchg;
		(void)df_index_state_find_item(&storage->index, changed, &f_chg);
		(void)df_index_state_find_item(&storage->index, unchanged, &f_unchg);
		df_expect_u32_eq(t, 0u, f_chg.crc32c, "a row scanned before the file changed lends it no checksum", __FILE__,
		                 __LINE__);
		df_expect_u32_eq(t, 0x2222u, f_unchg.crc32c, "a row scanned since the file changed keeps its checksum",
		                 __FILE__, __LINE__);

		df_database_perform_writes(&db);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->index);
	}

	df_index_state_init(&storage->reloaded, &storage->locations);
	df_database db;
	df_database_init(&db, &storage->reloaded);
	(void)df_database_open(&db, db_folder, db_stem, NULL);

	df_index_file f_chg;
	df_index_file f_unchg;
	(void)df_index_state_find_item(&storage->reloaded, changed, &f_chg);
	(void)df_index_state_find_item(&storage->reloaded, unchanged, &f_unchg);
	df_expect_u32_eq(t, 0u, f_chg.crc32c, "the stale checksum is cleared from the row", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0x2222u, f_unchg.crc32c, "the current checksum is kept", __FILE__, __LINE__);

	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->reloaded);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_drop_deleted_declared_root_cache(dd_test* t)
{
	struct
	{
		uint8_t parent_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t leaf_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t db_file_buf[DF_PATH_CAP];
		df_index_state writer_index;
		uint8_t lp_buf[DF_PATH_CAP];
		uint8_t lr_buf[DF_PATH_CAP];
		uint8_t ll_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		df_index_state reloaded_index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string parent = df_test_temps_next_folder(df_cs("deleted-root-parent"),
	                                                   dd_slice_of(storage->parent_buf, sizeof storage->parent_buf));
	const dd_string root = combine_path(parent, df_cs("deleted-root"),
	                                    dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string leaf = combine_path(root, df_cs("leaf"), dd_slice_of(storage->leaf_buf, sizeof storage->leaf_buf));

	const df_db_item cached = make_cached_db_item(df_cs("stale.jpg"), make_date_ymd(2026, 1, 1), 0, df_string_empty());

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);

	{
		df_index_state_init(&storage->index, &storage->locations);
		df_index_state_merge_folder(&storage->index, root, (df_db_item_view){NULL, 0});
		df_index_state_merge_folder(&storage->index, leaf, (df_db_item_view){&cached, 1});
		df_index_state_cache_load_complete(&storage->index);

		df_index_roots roots;
		df_index_roots_init(&roots);
		const dd_string root_i = df_intern(root);
		(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
		const dd_view_string empty_without = {NULL, 0};
		df_index_state_index_roots(&storage->index, &roots, empty_without);
		df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
		df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

		df_expect_i32_eq(t, 0, df_count_search_results_query(&storage->index, df_cs("@photo")),
		                 "a deleted online root does not keep cached descendants searchable", __FILE__, __LINE__);

		df_index_roots_free(&roots);
		df_index_state_free(&storage->index);
	}

	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string db_folder = sys_path_folder(db_path);
	const dd_string db_stem = df_index_path_stem(sys_path_file_name(db_path));
	const dd_string db_file = make_db_path_for(db_path, dd_slice_of(storage->db_file_buf, sizeof storage->db_file_buf));

	{
		df_index_state_init(&storage->writer_index, &storage->locations);
		df_database db;
		df_database_init(&db, &storage->writer_index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);

		uint8_t dst_buf[DF_PATH_CAP];
		const dd_string live_parent = df_test_temps_next_folder(df_cs("deleted-root-db-parent"),
		                                                        dd_slice_of(storage->lp_buf, sizeof storage->lp_buf));
		const dd_string live_root = combine_path(live_parent, df_cs("deleted-root-db"),
		                                         dd_slice_of(storage->lr_buf, sizeof storage->lr_buf));
		const dd_string live_leaf = combine_path(live_root, df_cs("leaf"),
		                                         dd_slice_of(storage->ll_buf, sizeof storage->ll_buf));
		(void)sys_dir_create_chain(live_leaf, NULL);
		const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
		const dd_string src = combine_path(test_files, df_cs("Test.jpg"),
		                                   dd_slice_of(storage->src_buf, sizeof storage->src_buf));
		(void)copy_file_test(src, combine_path(live_leaf, df_cs("stale.jpg"), dd_slice_of(dst_buf, sizeof dst_buf)));

		df_index_roots live_roots;
		df_index_roots_init(&live_roots);
		const dd_string lr_i = df_intern(live_root);
		(void)df_array_append(&live_roots.folders, dd_view_of(&lr_i, sizeof lr_i));
		const dd_view_string empty_without = {NULL, 0};
		df_index_state_index_roots(&storage->writer_index, &live_roots, empty_without);
		df_index_state_index_folders(&storage->writer_index, &df_test_cancel, df_test_cancel_gen, true);
		df_index_state_scan_uncached(&storage->writer_index, &df_test_cancel, df_test_cancel_gen);
		df_database_perform_writes(&db);
		df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->writer_index, df_cs("@photo")),
		                 "database cleanup setup indexed one row", __FILE__, __LINE__);
		df_database_close(&db);

		char db_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)db_cstr, sizeof db_cstr), db_file);
		sqlite3* raw = NULL;
		if (DD_EXPECT(t, sqlite3_open(db_cstr, &raw) == SQLITE_OK && raw != NULL))
		{
			df_expect_i32_eq(t, SQLITE_OK,
			                 sqlite3_exec(raw, "UPDATE item_properties SET last_indexed = 0", NULL, NULL, NULL),
			                 "age deleted root database row", __FILE__, __LINE__);
			sqlite3_close(raw);
		}

		(void)df_database_open(&db, db_folder, db_stem, NULL);
		(void)delete_path_test(live_root);
		df_index_state_index_folders(&storage->writer_index, &df_test_cancel, df_test_cancel_gen, true);
		df_index_state_scan_uncached(&storage->writer_index, &df_test_cancel, df_test_cancel_gen);

		df_array all_items;
		df_array_init(&all_items, sizeof(dd_string));
		(void)df_index_state_all_indexed_items(&storage->writer_index, &all_items);
		df_database_clean(&db, (dd_view_string){(const dd_string*)all_items.p, all_items.count});
		df_array_free(&all_items);

		df_database_close(&db);
		df_database_destroy(&db);
		df_index_roots_free(&live_roots);
		df_index_state_free(&storage->writer_index);
	}

	{
		df_index_state_init(&storage->reloaded_index, &storage->locations);
		df_database db;
		df_database_init(&db, &storage->reloaded_index);
		(void)df_database_open(&db, db_folder, db_stem, NULL);
		(void)df_database_load_index_values(&db, NULL);
		df_array all_items;
		df_array_init(&all_items, sizeof(dd_string));
		(void)df_index_state_all_indexed_items(&storage->reloaded_index, &all_items);
		df_expect_size_eq(t, 0, all_items.count, "cleaned deleted-root rows do not reload next launch", __FILE__,
		                  __LINE__);
		df_array_free(&all_items);
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->reloaded_index);
	}

	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_report_incomplete_collection_discovery(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t child_buf[DF_PATH_CAP];
		uint8_t abs_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_index_state paused;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("incomplete-discovery"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	(void)sys_dir_create_chain(combine_path(root, df_cs("child"),
	                                        dd_slice_of(storage->child_buf, sizeof storage->child_buf)),
	                           NULL);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_index_state_cache_load_complete(&storage->index);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);

	df_cancel scan_cancel = {0};
	const uint32_t canceled_gen = df_cancel_begin(&scan_cancel);
	(void)df_cancel_begin(&scan_cancel);
	df_index_state_index_folders(&storage->index, &scan_cancel, canceled_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_bool_eq(t, true, df_index_state_is_init_complete(&storage->index),
	                  "workers may start after an incomplete discovery", __FILE__, __LINE__);

	const dd_string abs_path = combine_path(root, df_cs("absent.jpg"),
	                                        dd_slice_of(storage->abs_buf, sizeof storage->abs_buf));
	df_index_folder* abs_folder = df_index_folder_make(1, 0);
	abs_folder->path = df_intern(root);
	df_index_file* abs_files = df_index_folder_files_to_fill(abs_folder);
	abs_files[0] = df_make_index_file_info(0);
	abs_files[0].name = df_interned_of(df_cs("absent.jpg"));
	df_item outside;
	df_item_init_file(&outside, abs_folder, &abs_files[0]);
	(void)abs_path;

	df_item_set outside_set;
	df_item_set_init(&outside_set);
	(void)df_item_set_add(&outside_set, &outside);
	df_index_state_queue_update_presence(&storage->index, &outside_set);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)df_item_set_at(&outside_set, 0)->presence,
	                 "incomplete discovery does not publish an absence", __FILE__, __LINE__);

	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	(void)copy_file_test(src, combine_path(root, df_cs("photo.jpg"), dd_slice_of(dst_buf, sizeof dst_buf)));

	df_index_state_init(&storage->paused, &storage->locations);
	df_index_state_cache_load_complete(&storage->paused);
	df_index_state_index_roots(&storage->paused, &roots, empty_without);
	df_index_state_index_folders(&storage->paused, &df_test_cancel, df_test_cancel_gen, false);
	df_expect_bool_eq(t, true, df_index_state_is_init_complete(&storage->paused),
	                  "skipped collection discovery releases on-demand workers", __FILE__, __LINE__);

	df_array paused_items;
	df_array_init(&paused_items, sizeof(dd_string));
	(void)df_index_state_all_indexed_items(&storage->paused, &paused_items);
	df_expect_size_eq(t, 0, paused_items.count, "disabled discovery does not enumerate collection files", __FILE__,
	                  __LINE__);

	df_index_state_queue_update_presence(&storage->paused, &outside_set);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)df_item_set_at(&outside_set, 0)->presence,
	                 "skipped discovery does not claim fresh absence evidence", __FILE__, __LINE__);

	df_index_state_index_folders(&storage->paused, &df_test_cancel, df_test_cancel_gen, true);
	df_array_clear(&paused_items);
	(void)df_index_state_all_indexed_items(&storage->paused, &paused_items);
	df_expect_size_eq(t, 1, paused_items.count, "normal discovery still enumerates the collection", __FILE__, __LINE__);

	df_array_free(&paused_items);
	df_index_state_free(&storage->paused);
	df_item_set_free(&outside_set);
	df_index_folder_release(abs_folder);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A folder made inside the collection after the walk - created, copied in or renamed - got a node
// that was not a member, and is_in_collection trusted that node over its parent, so the folder stayed
// out of every collection search, count and duplicate set until the next walk.
static void should_admit_a_folder_made_inside_the_collection_after_the_walk(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t year_buf[DF_PATH_CAP];
		uint8_t trip_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t day_buf[DF_PATH_CAP];
	uint8_t ren_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string root = df_test_temps_next_folder(df_cs("late-folder"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string year = combine_path(root, df_cs("2026"), dd_slice_of(storage->year_buf, sizeof storage->year_buf));
	(void)sys_dir_create_chain(year, NULL);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(year, df_cs("before.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy the walked photo", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "the walk indexed the photo it found", __FILE__, __LINE__);

	// Two levels below the root, so the root shortcut in is_in_collection cannot answer for them.
	const dd_string trip = combine_path(year, df_cs("trip"), dd_slice_of(storage->trip_buf, sizeof storage->trip_buf));
	const dd_string day = combine_path(trip, df_cs("day1"), dd_slice_of(day_buf, sizeof day_buf));
	(void)sys_dir_create_chain(day, NULL);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(trip, df_cs("trip.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy trip", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source, combine_path(day, df_cs("day.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy day", __FILE__, __LINE__);

	// What the folder watcher does for the folder on screen, then what opening the new folder does.
	const df_validate_folder_result v1 = df_index_state_validate_folder(&storage->index, year, true, sys_utc_now());
	if (v1.folder != NULL)
	{
		df_index_folder_release(v1.folder);
	}
	const df_validate_folder_result v2 = df_index_state_validate_folder(&storage->index, trip, true, sys_utc_now());
	if (v2.folder != NULL)
	{
		df_index_folder_release(v2.folder);
	}
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, trip),
	                  "a folder made after the walk is a member", __FILE__, __LINE__);

	// What an in-app copy into it does. The null strategy runs the subfolder scans inline.
	(void)df_index_state_scan_folder_path(&storage->index, trip, df_index_state_is_in_collection(&storage->index, trip),
	                                      sys_utc_now());
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, day), "and so is its subfolder",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "their photos are found collection-wide", __FILE__, __LINE__);

	const dd_string renamed = combine_path(year, df_cs("italy"), dd_slice_of(ren_buf, sizeof ren_buf));
	df_expect_bool_eq(t, true, move_file_test(trip, renamed), "rename the folder", __FILE__, __LINE__);
	const df_validate_folder_result v3 = df_index_state_validate_folder(&storage->index, year, true, sys_utc_now());
	if (v3.folder != NULL)
	{
		df_index_folder_release(v3.folder);
	}
	const df_validate_folder_result v4 = df_index_state_validate_folder(&storage->index, renamed, true, sys_utc_now());
	if (v4.folder != NULL)
	{
		df_index_folder_release(v4.folder);
	}
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, renamed),
	                  "a renamed folder stays a member", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "and its photo is still found", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct re_walk_hook_ctx
{
	df_index_state* index;
	dd_string root;
	int32_t found_during;
	int32_t total_during;
} re_walk_hook_ctx;

static void re_walk_snapshot_hook(void* ctx, dd_string folder, int32_t attempt)
{
	re_walk_hook_ctx* h = (re_walk_hook_ctx*)ctx;
	if (h->found_during >= 0 || dd_string_eq(folder, h->root) || attempt != 0)
	{
		return;
	}
	h->found_during = df_count_search_results_query(h->index, df_cs("@photo"));
	const df_file_group_histogram ft = df_index_state_file_types(h->index);
	h->total_during = (int32_t)df_file_group_histogram_total_items(&ft).count;
}

// A re-walk - Refresh, a device change, resume, a collection or import change - cleared every folder's
// membership before earning it back folder by folder, and restarted the totals from zero, so whatever
// read the index while it ran saw part of the collection: searches and counts came back short, and a
// duplicate or summary pass that landed in the window published a partial answer.
static void should_keep_collection_membership_during_a_re_walk(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dir_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("re-walk-membership"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));

	const char* names[2] = {"a", "b"};
	for (int i = 0; i < 2; ++i)
	{
		const dd_string folder = combine_path(root, df_cs(names[i]), dd_slice_of(dir_buf, sizeof dir_buf));
		(void)sys_dir_create_chain(folder, NULL);
		df_expect_bool_eq(t, true,
		                  copy_file_test(src, combine_path(folder, df_cs("photo.jpg"),
		                                                   dd_slice_of(dst_buf, sizeof dst_buf))),
		                  "copy fixture", __FILE__, __LINE__);
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_expect_i32_eq(t, 2, df_count_search_results_query(&storage->index, df_cs("@photo")), "both photos are members",
	                 __FILE__, __LINE__);

	re_walk_hook_ctx hook_ctx = {&storage->index, root, -1, -1};
	df_index_set_test_after_validate_folder_snapshot(re_walk_snapshot_hook, &hook_ctx);

	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_i32_eq(t, 2, hook_ctx.found_during, "a search during a re-walk finds the members it has not reached yet",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, hook_ctx.total_during, "and the collection totals do not restart from zero", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 2, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "the walk ends with both members", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct autocomplete_worker_ctx
{
	df_index_state* index;
	df_array* found;
} autocomplete_worker_ctx;

static void autocomplete_worker_fn(void* ctx)
{
	autocomplete_worker_ctx* c = (autocomplete_worker_ctx*)ctx;
	(void)df_index_state_auto_complete_folders(c->index, df_cs("alpha-one"), 32, c->found);
}

// A re-walk found every collection folder unchanged and added each one to the other-folders
// completion set, copying the whole set once per folder - quadratic in the folders - though
// completion already offers them as collection folders, and then listed each one twice.
static void should_not_offer_a_collection_folder_twice_after_a_re_walk(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("re-walk-completion"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string first = combine_path(root, df_cs("alpha-one"),
	                                     dd_slice_of(storage->first_buf, sizeof storage->first_buf));
	const dd_string second = combine_path(root, df_cs("alpha-two"),
	                                      dd_slice_of(storage->second_buf, sizeof storage->second_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));

	const dd_string folders[2] = {first, second};
	for (int i = 0; i < 2; ++i)
	{
		(void)sys_dir_create_chain(folders[i], NULL);
		df_expect_bool_eq(t, true,
		                  copy_file_test(src, combine_path(folders[i], df_cs("photo.jpg"),
		                                                   dd_slice_of(dst_buf, sizeof dst_buf))),
		                  "copy fixture", __FILE__, __LINE__);
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);

	df_array found;
	df_array_init(&found, sizeof(df_auto_complete_folder));
	autocomplete_worker_ctx wctx = {&storage->index, &found};
	sys_thread worker;
	memset(&worker, 0, sizeof worker);
	(void)sys_thread_start(&worker, autocomplete_worker_fn, &wctx, NULL);
	sys_thread_join(&worker);

	int32_t match_count = 0;
	for (size_t i = 0; i < found.count; ++i)
	{
		const df_auto_complete_folder* ac = (const df_auto_complete_folder*)df_array_at(&found, i);
		if (df_text_ieq(ac->path, first))
		{
			match_count += 1;
		}
	}
	df_expect_i32_eq(t, 1, match_count, "a re-walk does not offer a collection folder a second time", __FILE__,
	                 __LINE__);

	df_array_free(&found);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A collection folder taken without its subfolders holds its own files alone: the folders below it are not members,
// nor is one made below it after the walk, which is_in_collection once answered from its root shortcut.
static void should_take_a_collection_folder_without_its_subfolders(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t below_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t later_buf[DF_PATH_CAP];
	uint8_t deeper_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string root = df_test_temps_next_folder(df_cs("without-subfolders"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string below = combine_path(root, df_cs("below"),
	                                     dd_slice_of(storage->below_buf, sizeof storage->below_buf));
	(void)sys_dir_create_chain(below, NULL);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(root, df_cs("own.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy own", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(below, df_cs("below.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy below", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	df_index_state_index_roots(&storage->index, &roots, (dd_view_string){&root_i, 1});
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "only the folder's own photo is in the collection", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, root), "the folder is a member",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, below), "the folder below it is not",
	                  __FILE__, __LINE__);

	// What the folder watcher does for a folder made below it after the walk.
	const dd_string later = combine_path(root, df_cs("later"), dd_slice_of(later_buf, sizeof later_buf));
	(void)sys_dir_create_chain(later, NULL);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(later, df_cs("later.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy later", __FILE__, __LINE__);
	const df_validate_folder_result v = df_index_state_validate_folder(&storage->index, root, true, sys_utc_now());
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, later),
	                  "nor is a folder made below it later", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_index_state_is_in_collection(&storage->index,
	                                                  combine_path(later, df_cs("deeper"),
	                                                               dd_slice_of(deeper_buf, sizeof deeper_buf))),
	                  "or anything below that", __FILE__, __LINE__);

	// Taking its subfolders again is a walk away, as any change to the collection is.
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, below),
	                  "taken with its subfolders, the folder below it is a member", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "and every photo is in the collection", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Membership is the union of the collection folders, each by its own setting, less the exclusions: a folder taken
// without its subfolders still passes them on where another collection folder reaches it, and a collection folder
// below one taken without them takes its own as it is set to.
static void should_take_the_union_of_collection_folders(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t outer_buf[DF_PATH_CAP];
		uint8_t inner_buf[DF_PATH_CAP];
		uint8_t ib_buf[DF_PATH_CAP];
		uint8_t other_buf[DF_PATH_CAP];
		uint8_t ok_buf[DF_PATH_CAP];
		uint8_t okb_buf[DF_PATH_CAP];
		uint8_t ol_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t p_buf[DF_PATH_CAP];
		uint8_t s_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string root = df_test_temps_next_folder(df_cs("union-of-folders"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string outer = combine_path(root, df_cs("outer"),
	                                     dd_slice_of(storage->outer_buf, sizeof storage->outer_buf));
	const dd_string inner = combine_path(outer, df_cs("inner"),
	                                     dd_slice_of(storage->inner_buf, sizeof storage->inner_buf));
	const dd_string inner_below = combine_path(inner, df_cs("below"),
	                                           dd_slice_of(storage->ib_buf, sizeof storage->ib_buf));
	const dd_string other = combine_path(root, df_cs("other"),
	                                     dd_slice_of(storage->other_buf, sizeof storage->other_buf));
	const dd_string other_kept = combine_path(other, df_cs("kept"),
	                                          dd_slice_of(storage->ok_buf, sizeof storage->ok_buf));
	const dd_string other_kept_below = combine_path(other_kept, df_cs("below"),
	                                                dd_slice_of(storage->okb_buf, sizeof storage->okb_buf));
	const dd_string other_left = combine_path(other, df_cs("left"),
	                                          dd_slice_of(storage->ol_buf, sizeof storage->ol_buf));

	const dd_string leaf_folders[3] = {inner_below, other_kept_below, other_left};
	for (int i = 0; i < 3; ++i)
	{
		(void)sys_dir_create_chain(leaf_folders[i], NULL);
		df_expect_bool_eq(t, true,
		                  copy_file_test(source, combine_path(leaf_folders[i], df_cs("photo.jpg"),
		                                                      dd_slice_of(storage->dst_buf, sizeof storage->dst_buf))),
		                  "copy fixture", __FILE__, __LINE__);
	}

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string outer_i = df_intern(outer);
	const dd_string inner_i = df_intern(inner);
	const dd_string other_i = df_intern(other);
	const dd_string ok_i = df_intern(other_kept);
	(void)df_array_append(&roots.folders, dd_view_of(&outer_i, sizeof outer_i));
	(void)df_array_append(&roots.folders, dd_view_of(&inner_i, sizeof inner_i));
	(void)df_array_append(&roots.folders, dd_view_of(&other_i, sizeof other_i));
	(void)df_array_append(&roots.folders, dd_view_of(&ok_i, sizeof ok_i));
	const dd_string without_arr[2] = {inner_i, other_i};

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_index_state_index_roots(&storage->index, &roots, (dd_view_string){without_arr, 2});
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, inner_below),
	                  "a folder taken without its subfolders passes them on where another collection folder reaches it",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&storage->index, other_kept_below),
	                  "a collection folder below one taken without them takes its own", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, other_left),
	                  "and the other folders below are left out", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "the collection holds the photos its folders reach", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);

	// The same rule read from the declaration alone. A full-path exclusion holds a folder out until a collection
	// folder inside it brings it back, and then only as far as that folder's own setting.
	const bool win_paths = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const dd_string base = win_paths ? df_cs("C:\\union") : df_cs("/union");
	uint8_t sh_buf[DF_PATH_CAP];
	uint8_t t_buf[DF_PATH_CAP];
	uint8_t u_buf[DF_PATH_CAP];
	const dd_string photos = combine_path(base, df_cs("photos"), dd_slice_of(storage->p_buf, sizeof storage->p_buf));
	const dd_string secret = combine_path(photos, df_cs("secret"), dd_slice_of(storage->s_buf, sizeof storage->s_buf));
	const dd_string shared = combine_path(secret, df_cs("shared"), dd_slice_of(sh_buf, sizeof sh_buf));

	df_index_roots declared;
	df_index_roots_init(&declared);
	const dd_string ph_i = df_intern(photos);
	const dd_string sh_i = df_intern(shared);
	const dd_string se_i = df_intern(secret);
	const dd_string cw_i = df_intern(df_cs("cache*"));
	(void)df_array_append(&declared.folders, dd_view_of(&ph_i, sizeof ph_i));
	(void)df_array_append(&declared.folders, dd_view_of(&sh_i, sizeof sh_i));
	(void)df_array_append(&declared.excludes, dd_view_of(&se_i, sizeof se_i));
	(void)df_array_append(&declared.exclude_wildcards, dd_view_of(&cw_i, sizeof cw_i));

	df_array shared_alone;
	df_array_init(&shared_alone, sizeof(dd_string));
	(void)df_array_append(&shared_alone, dd_view_of(&sh_i, sizeof sh_i));
	df_array empty_arr;
	df_array_init(&empty_arr, sizeof(dd_string));

	df_expect_bool_eq(t, true,
	                  df_collection_includes_folder(&declared, &shared_alone,
	                                                combine_path(photos, df_cs("2024"),
	                                                             dd_slice_of(t_buf, sizeof t_buf))),
	                  "a folder below one that takes its subfolders is in", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_collection_includes_folder(&declared, &shared_alone,
	                                                combine_path(secret, df_cs("notes"),
	                                                             dd_slice_of(t_buf, sizeof t_buf))),
	                  "a folder an exclusion holds is out", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_collection_includes_folder(&declared, &shared_alone, shared),
	                  "a collection folder inside the exclusion is in", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_collection_includes_folder(&declared, &shared_alone,
	                                                combine_path(shared, df_cs("drafts"),
	                                                             dd_slice_of(t_buf, sizeof t_buf))),
	                  "but not its subfolders, taken without them", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_collection_includes_folder(&declared, &empty_arr,
	                                                combine_path(shared, df_cs("drafts"),
	                                                             dd_slice_of(t_buf, sizeof t_buf))),
	                  "which taking its subfolders brings in", __FILE__, __LINE__);
	const dd_string cache1 = combine_path(photos, df_cs("cache1"), dd_slice_of(t_buf, sizeof t_buf));
	df_expect_bool_eq(t, false,
	                  df_collection_includes_folder(&declared, &empty_arr,
	                                                combine_path(cache1, df_cs("thumbs"),
	                                                             dd_slice_of(u_buf, sizeof u_buf))),
	                  "while a wildcard exclusion holds out what is below the folder it names", __FILE__, __LINE__);

	df_array_free(&empty_arr);
	df_array_free(&shared_alone);
	df_index_roots_free(&declared);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A collection folder taken without its subfolders that cannot be listed - its drive away - keeps its own cached
// files in the collection, and does not bring back the cached folders below it, as a folder taking them would.
static void should_not_restore_a_left_out_collection_subfolder_from_the_cache(dd_test* t)
{
	struct
	{
		uint8_t base_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t mp_buf[DF_PATH_CAP];
	uint8_t root_buf[DF_PATH_CAP];
	uint8_t below_buf[DF_PATH_CAP];

	const dd_string base = df_test_temps_next_folder(df_cs("offline-wo-base"),
	                                                 dd_slice_of(storage->base_buf, sizeof storage->base_buf));
	const dd_string missing = combine_path(base, df_cs("missing-parent"), dd_slice_of(mp_buf, sizeof mp_buf));
	const dd_string root = combine_path(missing, df_cs("offline-without-subfolders"),
	                                    dd_slice_of(root_buf, sizeof root_buf));
	const dd_string below = combine_path(root, df_cs("below"), dd_slice_of(below_buf, sizeof below_buf));

	const int64_t scanned = make_date_ymd(2026, 1, 1);
	const df_db_item own_item = make_cached_db_item(df_cs("own.jpg"), scanned, 0, df_string_empty());
	const df_db_item below_item = make_cached_db_item(df_cs("below.jpg"), scanned, 0, df_string_empty());

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_index_state_merge_folder(&storage->index, root, (df_db_item_view){&own_item, 1});
	df_index_state_merge_folder(&storage->index, below, (df_db_item_view){&below_item, 1});
	df_index_state_cache_load_complete(&storage->index);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	df_index_state_index_roots(&storage->index, &roots, (dd_view_string){&root_i, 1});
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_expect_i32_eq(t, 1, df_count_search_results_query(&storage->index, df_cs("@photo")),
	                 "an offline folder taken without its subfolders keeps only its own files", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, below),
	                  "the cached folder below it stays out", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_invalidate_metadata_when_sidecar_identity_changes(dd_test* t)
{
	struct
	{
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("sidecar-identity"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string file_path = combine_path(temp_folder, df_cs("photo.jpg"),
	                                         dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string src_path = combine_path(test_files, df_cs("Test.jpg"),
	                                        dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	(void)copy_file_test(src_path, file_path);
	const dd_string xmp_path = replace_ext(file_path, df_cs(".xmp"),
	                                       dd_slice_of(storage->xmp_buf, sizeof storage->xmp_buf));
	static const char xmp_packet[] =
		"<?xpacket begin=\"\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
		"xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description/></rdf:RDF>"
		"</x:xmpmeta><?xpacket end=\"w\"?>";

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	const df_validate_folder_result v1 = df_index_state_validate_folder(&storage->index, temp_folder, true,
	                                                                    sys_utc_now());
	if (v1.folder != NULL)
	{
		df_index_folder_release(v1.folder);
	}

	(void)df_test_write_file(xmp_path, dd_view_u8_make((const uint8_t*)xmp_packet, sizeof xmp_packet - 1));
	const df_validate_folder_result v2 = df_index_state_validate_folder(&storage->index, temp_folder, true,
	                                                                    sys_utc_now());
	if (v2.folder != NULL)
	{
		df_index_folder_release(v2.folder);
	}
	df_index_file with_sidecar;
	if (DD_EXPECT(t, df_index_state_find_item(&storage->index, file_path, &with_sidecar)))
	{
		df_expect_bool_eq(t, true, with_sidecar.has_metadata, "sidecar association metadata exists", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, sys_path_file_name(xmp_path), df_interned_text(with_sidecar.metadata.xmp),
		                   "xmp sidecar is selected", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_date_is_valid(with_sidecar.metadata_scanned),
		                  "adding a sidecar invalidates effective metadata", __FILE__, __LINE__);
	}

	(void)delete_path_test(xmp_path);
	const df_validate_folder_result v3 = df_index_state_validate_folder(&storage->index, temp_folder, true,
	                                                                    sys_utc_now());
	if (v3.folder != NULL)
	{
		df_index_folder_release(v3.folder);
	}
	df_index_file without_sidecar;
	if (DD_EXPECT(t, df_index_state_find_item(&storage->index, file_path, &without_sidecar)))
	{
		df_expect_bool_eq(t, true, without_sidecar.has_metadata, "sidecar removal keeps metadata packet", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_string_empty(), df_interned_text(without_sidecar.metadata.sidecars),
		                   "last sidecar association is cleared", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_string_empty(), df_interned_text(without_sidecar.metadata.xmp),
		                   "last xmp association is cleared", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_date_is_valid(without_sidecar.metadata_scanned),
		                  "removing a sidecar invalidates effective metadata", __FILE__, __LINE__);
	}

	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_not_cancel_replacement_collection_walk_when_scan_starts(dd_test* t)
{
	const uint32_t cancelled_walk = df_make_index_update_token_for_worker_tests();
	const uint32_t replacement_walk = df_make_index_update_token_for_worker_tests();
	df_expect_bool_eq(t, true, df_cancelled(df_index_worker_cancel_for_tests(), cancelled_walk),
	                  "replacement walk superseded the prior walk", __FILE__, __LINE__);

	const uint32_t scan_token = df_make_scan_uncached_token_for_index_workers();
	(void)scan_token;

	df_expect_bool_eq(t, false, df_cancelled(df_index_worker_cancel_for_tests(), replacement_walk),
	                  "starting scan_uncached must not cancel the replacement collection walk", __FILE__, __LINE__);
}

// Verifies the item-level reload predicate independently of the scanner and database. Thumbnail
// loading is deferred until the DB lookup completes; after that, a missing/unstamped thumbnail is
// eligible, a thumbnail stamped at the file modification time is current, and a later file change
// makes that same thumbnail stale.
static void should_not_reload_thumb_when_valid(dd_test* t)
{
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string load_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	const int64_t date = make_date_ymd(1972, 5, 25);
	const int64_t date2 = make_date_ymd(1972, 5, 26);
	const int64_t date_prev = make_date_ymd(1972, 5, 24);

	df_index_folder* folder = df_index_folder_make(1, 0);
	folder->path = df_intern(test_files);
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0] = df_make_index_file_info(date);
	files[0].name = df_interned_of(df_cs("Test.jpg"));

	df_item i_local;
	df_item_init_file(&i_local, folder, &files[0]);

	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&i_local, false), "should not load by default", __FILE__,
	                  __LINE__);

	(void)df_item_begin_db_thumbnail_query(&i_local);
	df_expect_bool_eq(t, true, df_item_should_load_thumbnail(&i_local, false), "should load after db load", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, df_item_should_load_thumbnail(&i_local, true), "should load without timestamp", __FILE__,
	                  __LINE__);

	i_local.thumbnail_timestamp = date;
	i_local.flags |= DF_ITEM_HAS_THUMBNAIL;
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&i_local, true),
	                  "should not load a current timestamped thumbnail", __FILE__, __LINE__);

	files[0].file_modified = date2;
	(void)df_item_update(&i_local, folder, &files[0]);
	df_expect_bool_eq(t, true, df_item_should_load_thumbnail(&i_local, true), "should if date changes", __FILE__,
	                  __LINE__);

	files[0].file_modified = date_prev;
	(void)df_item_update(&i_local, folder, &files[0]);
	df_expect_bool_eq(t, true, df_item_should_load_thumbnail(&i_local, true), "should if date changes backward",
	                  __FILE__, __LINE__);

	(void)load_path;
	df_index_folder_release(folder);
}

static void should_reuse_persisted_hover_thumbnail_until_video_changes(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t img_buf[DF_PATH_CAP];
	uint8_t vid_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string image_path = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(img_buf, sizeof img_buf));
	const dd_string video_path = combine_path(test_files, df_cs("hover-preview.mp4"),
	                                          dd_slice_of(vid_buf, sizeof vid_buf));
	const int64_t modified = make_date_ymd(2026, 7, 31);
	const int64_t modified_next = make_date_ymd(2026, 8, 1);
	const int64_t modified_prev = make_date_ymd(2026, 7, 30);

	df_files ff;
	(void)df_files_init(&ff);
	df_file_load_result loaded = df_files_load(&ff, image_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(loaded.i), "hover thumbnail test image", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_index_state_save_thumbnail(&storage->index, video_path, loaded.i, NULL, modified);
	df_database_perform_writes(&db);

	df_index_folder* folder = df_index_folder_make(1, 0);
	folder->path = df_intern(test_files);
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0] = df_make_index_file_info(modified);
	files[0].name = df_interned_of(df_cs("hover-preview.mp4"));

	df_item reloaded_item;
	df_item_init_file(&reloaded_item, folder, &files[0]);
	(void)df_item_begin_db_thumbnail_query(&reloaded_item);

	df_item_set items;
	df_item_set_init(&items);
	(void)df_item_set_add(&items, &reloaded_item);
	df_array reqs;
	df_array_init(&reqs, sizeof(df_thumbnail_request));
	(void)df_database_make_thumbnail_requests(&items, &reqs);
	df_database_load_thumbnails(&db, &storage->index, &reqs);
	df_array_free(&reqs);

	df_db_thumbnail loaded_thumb = df_database_load_thumbnail(&db, video_path);
	const bool has_thumb = df_encoded_image_is_valid(loaded_thumb.thumb);
	df_expect_bool_eq(t, true, has_thumb, "hover thumbnail survives database round trip", __FILE__, __LINE__);
	if (has_thumb)
	{
		reloaded_item.thumbnail_timestamp = loaded_thumb.last_indexed;
		reloaded_item.flags |= DF_ITEM_HAS_THUMBNAIL;
	}
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&reloaded_item, has_thumb),
	                  "unchanged video reuses hovered thumbnail", __FILE__, __LINE__);

	files[0].file_modified = modified_next;
	(void)df_item_update(&reloaded_item, folder, &files[0]);
	df_expect_bool_eq(t, true, df_item_should_load_thumbnail(&reloaded_item, has_thumb),
	                  "modified video invalidates hovered thumbnail", __FILE__, __LINE__);

	files[0].file_modified = modified_prev;
	(void)df_item_update(&reloaded_item, folder, &files[0]);
	df_expect_bool_eq(t, true, df_item_should_load_thumbnail(&reloaded_item, has_thumb),
	                  "older modified date invalidates hovered thumbnail", __FILE__, __LINE__);

	df_db_thumbnail_free(&loaded_thumb);
	df_item_set_free(&items);
	df_index_folder_release(folder);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Exercises the complete two-stage thumbnail lifecycle. The metadata scan may cache a provisional
// embedded thumbnail without a current thumbnail timestamp. The visible-item scan then generates
// the full thumbnail, stores it with its scan timestamp, and a fresh item must reuse that DB row
// without opening the source again. The final stale control proves the test detects a required
// regeneration when the source modification time advances.
static void should_reload_thumb_after_scan(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t test_buf[DF_PATH_CAP];
	uint8_t sony_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string path_test = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(test_buf, sizeof test_buf));
	const dd_string path_sony = combine_path(test_files, df_cs("Sony.JPG"), dd_slice_of(sony_buf, sizeof sony_buf));

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);
	df_build_index(t, &storage->index, &db);

	df_item test_item;
	df_item sony_item;
	const bool loaded_both = load_item_test(&storage->index, path_test, false, &test_item) &&
	                         load_item_test(&storage->index, path_sony, false, &sony_item);
	if (!DD_EXPECT(t, loaded_both))
	{
		if (test_item.folder != NULL)
		{
			df_index_folder_release(test_item.folder);
		}
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&test_item, false), "should_load_thumbnail for test.jpg",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&sony_item, false), "should_load_thumbnail for sony.jpg",
	                  __FILE__, __LINE__);

	df_item_set items;
	df_item_set_init(&items);
	(void)df_item_set_add(&items, &test_item);
	(void)df_item_set_add(&items, &sony_item);

	// A scan is told by the time it stamps, and utc_now moves by the system tick - 15.6 ms on Windows - so the forced
	// scan waits for the tick after the one build_index stamped.
	const int64_t stamped = sys_utc_now();
	while (sys_utc_now() == stamped)
	{
		sys_sleep_ms(1);
	}

	// Stage 1: a metadata refresh persists no thumbnail at all, so the item is still waiting on the
	// visible-item pass for one.
	const bool metadata_refreshed_initially = df_index_state_scan_items(&storage->index, &items, false, false, false,
	                                                                    false, &df_test_cancel, df_test_cancel_gen,
	                                                                    true);
	df_database_perform_writes(&db);
	df_expect_bool_eq(t, true, metadata_refreshed_initially,
	                  "forced metadata refresh should require regrouping after scan", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&test_item, false), "should_load_thumbnail for test.jpg",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&sony_item, false), "should_load_thumbnail for sony.jpg",
	                  __FILE__, __LINE__);

	for (size_t i = 0; i < items.items.count; ++i)
	{
		df_item* it = (df_item*)df_array_at(&items.items, i);
		(void)df_item_begin_db_thumbnail_query(it);
		(void)df_item_begin_db_thumbnail_query(it);
	}
	df_array reqs;
	df_array_init(&reqs, sizeof(df_thumbnail_request));
	(void)df_database_make_thumbnail_requests(&items, &reqs);
	df_database_load_thumbnails(&db, &storage->index, &reqs);
	df_array_free(&reqs);

	df_expect_bool_eq(t, true, df_item_should_load_thumbnail((const df_item*)df_array_at(&items.items, 0), false),
	                  "should_load_thumbnail for test.jpg after db load_thumbnails", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_should_load_thumbnail((const df_item*)df_array_at(&items.items, 1), false),
	                  "should_load_thumbnail for sony.jpg after db load_thumbnails", __FILE__, __LINE__);

	// Stage 2: loading thumbnails from the full files is what generates and stores the images, with
	// scan timestamps that are current relative to the source modification times.
	df_items_set_live_set_for_test(&items);
	const bool metadata_refreshed_for_thumbnails = df_index_state_scan_items(&storage->index, &items, true, false,
	                                                                         false, false, &df_test_cancel,
	                                                                         df_test_cancel_gen, false);
	df_items_set_live_set_for_test(NULL);
	df_database_perform_writes(&db);
	df_expect_bool_eq(t, false, metadata_refreshed_for_thumbnails,
	                  "current metadata should not force regrouping after thumbnail generation", __FILE__, __LINE__);

	const df_item* item0 = (const df_item*)df_array_at(&items.items, 0);
	const df_item* item1 = (const df_item*)df_array_at(&items.items, 1);
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(item0, (item0->flags & DF_ITEM_HAS_THUMBNAIL) != 0),
	                  "should_load_thumbnail for test.jpg after index load_thumbnails", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(item1, (item1->flags & DF_ITEM_HAS_THUMBNAIL) != 0),
	                  "should_load_thumbnail for sony.jpg after index load_thumbnails", __FILE__, __LINE__);

	df_db_thumbnail t_test = df_database_load_thumbnail(&db, path_test);
	df_db_thumbnail t_sony = df_database_load_thumbnail(&db, path_sony);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(t_test.thumb), "generated thumbnail for test.jpg", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(t_sony.thumb), "generated thumbnail for sony.jpg", __FILE__,
	                  __LINE__);
	df_db_thumbnail_free(&t_sony);
	df_db_thumbnail_free(&t_test);

	df_index_folder* rel_folder = df_index_folder_make(1, 0);
	rel_folder->path = df_intern(test_files);
	df_index_file* rel_files = df_index_folder_files_to_fill(rel_folder);
	rel_files[0] = df_make_index_file_info(test_item.modified);
	rel_files[0].name = df_interned_of(df_cs("Test.jpg"));

	df_item reloaded_item;
	df_item_init_file(&reloaded_item, rel_folder, &rel_files[0]);
	(void)df_item_begin_db_thumbnail_query(&reloaded_item);

	df_item_set reloaded_items;
	df_item_set_init(&reloaded_items);
	(void)df_item_set_add(&reloaded_items, &reloaded_item);
	df_array rel_reqs;
	df_array_init(&rel_reqs, sizeof(df_thumbnail_request));
	(void)df_database_make_thumbnail_requests(&reloaded_items, &rel_reqs);
	df_items_set_live_set_for_test(&reloaded_items);
	df_database_load_thumbnails(&db, &storage->index, &rel_reqs);
	df_items_set_live_set_for_test(NULL);
	df_array_free(&rel_reqs);

	const df_item* reloaded_ptr = df_item_set_at(&reloaded_items, 0);
	df_expect_bool_eq(t, true, (reloaded_ptr->flags & DF_ITEM_HAS_THUMBNAIL) != 0,
	                  "generated thumbnail should survive database round trip", __FILE__, __LINE__);
	df_db_thumbnail_free(&t_test);

	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(reloaded_ptr, true),
	                  "generated database thumbnail should not reload from full file", __FILE__, __LINE__);

	const int32_t thumbs_saved_before_valid_scan = storage->index.stats.thumbs_saved;
	(void)df_index_state_scan_items(&storage->index, &reloaded_items, true, false, true, false, &df_test_cancel,
	                                df_test_cancel_gen, false);
	df_database_perform_writes(&db);
	df_expect_i32_eq(t, thumbs_saved_before_valid_scan, storage->index.stats.thumbs_saved,
	                 "valid database thumbnail should skip full-file thumbnail generation", __FILE__, __LINE__);

	// Sensitivity control: advancing the source timestamp must make the cache stale and produce
	// exactly one replacement thumbnail through the same conditional scan path.
	rel_files[0].file_modified = reloaded_item.thumbnail_timestamp + (int64_t)TXT_DATE_INTERVALS_PER_DAY;
	(void)df_item_update((df_item*)df_array_at(&reloaded_items.items, 0), rel_folder, &rel_files[0]);
	df_expect_bool_eq(t, true,
	                  df_item_should_load_thumbnail((const df_item*)df_array_at(&reloaded_items.items, 0), true),
	                  "modified file should make database thumbnail stale", __FILE__, __LINE__);
	const bool metadata_refreshed_after_modify = df_index_state_scan_items(&storage->index, &reloaded_items, true,
	                                                                       false, true, false, &df_test_cancel,
	                                                                       df_test_cancel_gen, false);
	df_database_perform_writes(&db);
	df_expect_bool_eq(t, false, metadata_refreshed_after_modify,
	                  "thumbnail staleness alone should not force regrouping after regeneration", __FILE__, __LINE__);
	df_expect_i32_eq(t, thumbs_saved_before_valid_scan + 1, storage->index.stats.thumbs_saved,
	                 "stale database thumbnail should regenerate from the full file", __FILE__, __LINE__);

	df_item_set_free(&reloaded_items);
	df_index_folder_release(rel_folder);
	df_item_set_free(&items);
	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(test_item.folder);
	df_index_folder_release(sony_item.folder);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The cost assertion behind the write-suppression design: a metadata-only edit must read the file
// exactly once, through the write's own coherent handle, and must leave the cached index record
// current. Asserting on the cached record matters more than asserting on the item: the background
// safety net refreshes the folder from the filesystem, so a stale record is masked whenever that
// refresh happens to run, and costs a re-read and a re-decode whenever it does not.
static void should_not_reread_after_metadata_write(dd_test* t)
{
	struct
	{
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_metadata_edits edits;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("write-suppression"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string file_path = combine_path(temp_folder, df_cs("photo.jpg"),
	                                         dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"),
	                                  dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     file_path);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_item item;
	if (!DD_EXPECT(t, load_item_test(&storage->index, file_path, true, &item)))
	{
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	item.flags |= DF_ITEM_HAS_THUMBNAIL;
	item.thumbnail_timestamp = item.modified;
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&item, true), "thumbnail is current before the write",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_index_state_needs_scan(&storage->index, &item), "record is current before the write",
	                  __FILE__, __LINE__);

	const int64_t modified_before = item.modified;
	df_item_retain_thumbnail_across_next_write(&item);

	const df_item_scan_request request = df_index_state_make_scan_request(&item, true);
	const dd_string xmp = df_detect_xmp_sidecar(file_path, dd_slice_of(storage->xmp_buf, sizeof storage->xmp_buf));

	df_metadata_edits_init(&storage->edits);
	storage->edits.has_rating = true;
	storage->edits.rating = 3;

	df_files ff;
	(void)df_files_init(&ff);
	const uint64_t scans_before = df_file_perf()->scans;
	const df_rescan_spec rescan = df_index_state_make_rescan_spec(&request, xmp, false, false);
	df_file_update_result result = df_files_update_in_place(&ff, file_path, &storage->edits, NULL, NULL, false, xmp,
	                                                        &rescan);

	df_expect_bool_eq(t, true, df_file_op_result_success(&result.op), "the write succeeds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, result.scanned, "the write scans back through its own handle", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, result.coherent, "the write-back scan is coherent", __FILE__, __LINE__);
	df_expect_u64_eq(t, scans_before + 1, df_file_perf()->scans, "the write reads the file exactly once", __FILE__,
	                 __LINE__);

	const bool force = df_index_state_apply_write_scan(&storage->index, &request, &result, false);
	df_expect_bool_eq(t, false, force, "a coherent write does not force a rescan", __FILE__, __LINE__);

	const int64_t written_modified = result.op.modified;
	df_index_file cached;
	if (DD_EXPECT(t, df_index_state_find_item(&storage->index, file_path, &cached)))
	{
		df_expect_i64_eq(t, written_modified, cached.file_modified,
		                 "the cached index record carries the written modified time", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, modified_before <= written_modified, "the item carries the written modified time",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_should_load_thumbnail(&item, false),
	                  "the written item does not re-request its thumbnail", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_index_state_needs_scan(&storage->index, &item),
	                  "the cached record does not report needing a scan", __FILE__, __LINE__);
	df_expect_u64_eq(t, scans_before + 1, df_file_perf()->scans, "publishing the write costs no extra read", __FILE__,
	                 __LINE__);

	df_file_update_result_free(&result);
	df_files_free(&ff);
	df_metadata_edits_free(&storage->edits);
	df_index_folder_release(item.folder);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A write of metadata alone leaves the pixels a face record was measured on as they were, so the record is
// stamped with the file's new time rather than read again - and turned, where the write turned the picture's
// declared orientation - in the store and in the index alike.
static void should_stamp_a_face_record_afresh_across_a_metadata_write(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_metadata_edits edits;
		df_index_state reloaded;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("face-restamp"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string file_path = combine_path(temp_folder, df_cs("photo.jpg"),
	                                         dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"),
	                                  dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     file_path);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_face_search_configure(storage->index.faces, true, true, false);
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_item item;
	if (!DD_EXPECT(t, load_item_test(&storage->index, file_path, false, &item)))
	{
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const int64_t read_at = item.modified;

	df_faces_record record;
	df_faces_record_init(&record);
	record.model = df_faces_model_id();
	record.stamp = read_at;
	record.extent = (ld_size){400, 300};
	df_faces_found_face* face = (df_faces_found_face*)df_array_push(&record.faces);
	df_faces_found_face_init(face);
	face->box = (df_rectd){0.1, 0.2, 0.3, 0.4};
	face->marks.points[0] = (df_pointd){0.15, 0.3};

	df_array packed;
	df_array_init(&packed, 1);
	(void)df_faces_pack_record(&record, &packed);
	df_index_state_save_face_record(&storage->index, file_path, df_array_bytes(&packed),
	                                df_face_search_session(storage->index.faces));
	df_array_free(&packed);
	df_database_perform_writes(&db);
	df_database_load_face_records(&db, storage->index.faces);
	df_face_search_loaded(storage->index.faces);

	const df_face_store* store1 = df_face_search_store(storage->index.faces);
	df_faces_record loaded_rec;
	df_faces_record_init(&loaded_rec);
	df_expect_bool_eq(t, true, store1 != NULL && df_face_store_record(store1, file_path, &loaded_rec),
	                  "the record is loaded", __FILE__, __LINE__);
	df_faces_record_free(&loaded_rec);
	df_face_store_release(store1);

	const df_item_scan_request request = df_index_state_make_scan_request(&item, false);
	const dd_string xmp = df_detect_xmp_sidecar(file_path, dd_slice_of(storage->xmp_buf, sizeof storage->xmp_buf));
	df_metadata_edits_init(&storage->edits);
	storage->edits.has_orientation = true;
	storage->edits.orientation = DD_ORIENTATION_RIGHT_TOP;

	df_files ff;
	(void)df_files_init(&ff);
	const df_rescan_spec rescan = df_index_state_make_rescan_spec(&request, xmp, false, false);
	df_file_update_result result = df_files_update_in_place(&ff, file_path, &storage->edits, NULL, NULL, false, xmp,
	                                                        &rescan);
	df_expect_bool_eq(t, true, df_file_op_result_success(&result.op) && result.scanned,
	                  "the write succeeds and scans back", __FILE__, __LINE__);
	(void)df_index_state_apply_write_scan(&storage->index, &request, &result, true);
	df_file_update_result_free(&result);
	df_files_free(&ff);
	df_metadata_edits_free(&storage->edits);

	// The JPEG is patched in place, so the file's new time is learned by the scan that follows the write.
	df_item_set written;
	df_item_set_init(&written);
	(void)df_item_set_add(&written, &item);
	(void)df_index_state_scan_items(&storage->index, &written, false, true, false, false, &df_test_cancel,
	                                df_test_cancel_gen, false);
	df_item_set_free(&written);
	df_database_perform_writes(&db);

	df_index_file updated_f;
	(void)df_index_state_find_item(&storage->index, file_path, &updated_f);
	const int64_t written_at = updated_f.file_modified;
	df_expect_bool_eq(t, true, written_at != read_at, "the write gave the file a new time", __FILE__, __LINE__);

	df_faces_record turned;
	df_faces_record_init(&turned);
	(void)df_faces_record_copy(&turned, &record);
	df_faces_turn_record(&turned, DD_ORIENTATION_TOP_LEFT, DD_ORIENTATION_RIGHT_TOP);
	const df_faces_found_face* turned_face = (const df_faces_found_face*)df_array_at(&turned.faces, 0);

	const df_face_store* store2 = df_face_search_store(storage->index.faces);
	df_faces_record stored;
	df_faces_record_init(&stored);
	const bool got_stored = store2 != NULL && df_face_store_record(store2, file_path, &stored);
	df_expect_bool_eq(t, true, got_stored && stored.stamp == written_at, "the store's record has the new time",
	                  __FILE__, __LINE__);
	if (got_stored && stored.faces.count > 0)
	{
		const df_faces_found_face* sf = (const df_faces_found_face*)df_array_at(&stored.faces, 0);
		df_expect_near(t, turned_face->box.x, sf->box.x, 1e-4, "and is turned with the picture (left)", __FILE__,
		               __LINE__);
		df_expect_near(t, turned_face->box.y, sf->box.y, 1e-4, "and is turned with the picture (top)", __FILE__,
		               __LINE__);
	}
	df_faces_record_free(&stored);
	df_face_store_release(store2);

	{
		df_index_state_init(&storage->reloaded, &storage->locations);
		df_face_search_configure(storage->reloaded.faces, true, true, false);
		df_database db2;
		df_database_init(&db2, &storage->reloaded);
		(void)df_database_open(&db2, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)),
		                       NULL);
		(void)df_database_load_index_values(&db2, NULL);
		const df_face_store* store3 = df_face_search_store(storage->reloaded.faces);
		df_faces_record saved;
		df_faces_record_init(&saved);
		const bool got_saved = store3 != NULL && df_face_store_record(store3, file_path, &saved);
		df_expect_bool_eq(t, true, got_saved && saved.stamp == written_at, "so has the index's", __FILE__, __LINE__);
		if (got_saved && saved.faces.count > 0)
		{
			const df_faces_found_face* sf = (const df_faces_found_face*)df_array_at(&saved.faces, 0);
			df_expect_near(t, turned_face->box.x, sf->box.x, 1e-4, "turned alike (left)", __FILE__, __LINE__);
			df_expect_near(t, turned_face->box.y, sf->box.y, 1e-4, "turned alike (top)", __FILE__, __LINE__);
		}
		df_faces_record_free(&saved);
		df_face_store_release(store3);
		df_database_close(&db2);
		df_database_destroy(&db2);
		df_index_state_free(&storage->reloaded);
	}

	// A write that changes pixels leaves the record as it was, for the scan to read again.
	df_file_scan_result sr;
	df_file_scan_result_init(&sr);
	sr.success = true;
	df_index_state_apply_scan_now(&storage->index, &request, &sr, true,
	                              written_at + (int64_t)TXT_DATE_INTERVALS_PER_DAY, false);
	df_file_scan_result_free(&sr);
	df_database_perform_writes(&db);

	const df_face_store* store4 = df_face_search_store(storage->index.faces);
	df_faces_record after_px;
	df_faces_record_init(&after_px);
	const bool got_after = store4 != NULL && df_face_store_record(store4, file_path, &after_px);
	df_expect_bool_eq(t, true, got_after && after_px.stamp == written_at, "a pixel write stamps nothing", __FILE__,
	                  __LINE__);
	df_faces_record_free(&after_px);
	df_face_store_release(store4);

	df_faces_record_free(&turned);
	df_faces_record_free(&record);
	df_index_folder_release(item.folder);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A face record queued by a scan that turning face search off - as deleting its data does - has since ended is not
// written, so a delete is never undone by work queued before it.
static void should_not_write_a_face_record_from_a_session_since_ended(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t temp_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t file_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("face-session"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string file_path = combine_path(temp_folder, df_cs("photo.jpg"), dd_slice_of(file_buf, sizeof file_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), file_path);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_face_search_configure(storage->index.faces, true, true, false);
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_item item;
	if (load_item_test(&storage->index, file_path, false, &item))
	{
		df_index_folder_release(item.folder);
	}
	df_database_perform_writes(&db);

	df_faces_record record;
	df_faces_record_init(&record);
	record.model = df_faces_model_id();
	record.extent = (ld_size){400, 300};
	df_faces_found_face* face = (df_faces_found_face*)df_array_push(&record.faces);
	df_faces_found_face_init(face);
	face->box = (df_rectd){0.1, 0.2, 0.3, 0.4};

	df_array packed;
	df_array_init(&packed, 1);
	(void)df_faces_pack_record(&record, &packed);

	const uint64_t ended = df_face_search_session(storage->index.faces);
	df_index_state_save_face_record(&storage->index, file_path, df_array_bytes(&packed), ended);
	df_face_search_turn_off(storage->index.faces);
	df_database_perform_writes(&db);

	df_face_search_configure(storage->index.faces, true, true, false);
	df_database_load_face_records(&db, storage->index.faces);
	df_face_search_loaded(storage->index.faces);

	const df_face_store* store1 = df_face_search_store(storage->index.faces);
	df_faces_record tmp;
	df_faces_record_init(&tmp);
	df_expect_bool_eq(t, false, store1 != NULL && df_face_store_record(store1, file_path, &tmp),
	                  "a record from a session since ended is not written", __FILE__, __LINE__);
	df_faces_record_free(&tmp);
	df_face_store_release(store1);

	df_index_state_save_face_record(&storage->index, file_path, df_array_bytes(&packed),
	                                df_face_search_session(storage->index.faces));
	df_database_perform_writes(&db);
	df_database_load_face_records(&db, storage->index.faces);
	df_face_search_loaded(storage->index.faces);

	const df_face_store* store2 = df_face_search_store(storage->index.faces);
	df_faces_record tmp2;
	df_faces_record_init(&tmp2);
	df_expect_bool_eq(t, true, store2 != NULL && df_face_store_record(store2, file_path, &tmp2),
	                  "while one from the session is", __FILE__, __LINE__);
	df_faces_record_free(&tmp2);
	df_face_store_release(store2);

	df_array_free(&packed);
	df_faces_record_free(&record);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void empty_regions_cb(void* ctx, dd_string path, df_picture_evidence* out)
{
	(void)ctx;
	(void)path;
	df_picture_evidence_init(out);
}

static bool never_cancel_cb(void* ctx)
{
	(void)ctx;
	return false;
}

// A metadata change can affect the next person search without the Faces view ever opening.
static void should_suggest_faces_from_an_import_without_the_source_picture(dd_test* t)
{
	df_faces_vector original;
	memset(&original, 0, sizeof original);
	original.v[0] = 1.0f;
	df_faces_vector near_v;
	memset(&near_v, 0, sizeof near_v);
	near_v.v[0] = 0.8f;
	near_v.v[1] = 0.6f;

	df_face_book source;
	df_face_book imported;
	df_face_book_init(&source);
	df_face_book_init(&imported);

	uint8_t p1_buf[DF_PATH_CAP];
	uint8_t p2_buf[DF_PATH_CAP];
	const dd_string p1 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p1_buf, sizeof p1_buf));
	const dd_string p2 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p2_buf, sizeof p2_buf));

	const df_face_signature sig = {df_faces_model_id(), df_faces_quantize(&original)};
	df_face_ref ref;
	memset(&ref, 0, sizeof ref);
	ref.path = df_intern(p1);
	ref.box = (df_rectd){0.1, 0.1, 0.2, 0.2};
	ref.position = 0;
	ref.has_signature = true;
	ref.signature = sig;

	df_placement_batch batch;
	memset(&batch, 0, sizeof batch);
	batch.person = 0;
	batch.name = df_cs("Ann");
	df_array_init(&batch.faces, sizeof(df_face_ref));
	(void)df_array_append(&batch.faces, dd_view_of(&ref, sizeof ref));

	df_placed_faces placed;
	df_placed_faces_init(&placed);
	(void)df_face_book_place(&source, (df_placement_batch_view){&batch, 1}, DF_FACE_ACTION_ASSIGN,
	                         df_face_book_generation(&source), &placed);
	df_placed_faces_free(&placed);
	df_array_free(&batch.faces);

	df_array csv_bytes;
	df_array_init(&csv_bytes, 1);
	(void)df_face_book_to_csv(&source, &csv_bytes, NULL);
	const df_face_import_result ir = df_face_book_import_csv(&imported, dd_string_make(csv_bytes.p, csv_bytes.count));
	df_expect_bool_eq(t, true, ir.ok, "portable sample imports", __FILE__, __LINE__);
	df_array_free(&csv_bytes);

	df_face_store* store = df_face_store_create();
	df_faces_record record;
	df_faces_record_init(&record);
	record.model = df_faces_model_id();
	df_faces_found_face* detected = (df_faces_found_face*)df_array_push(&record.faces);
	df_faces_found_face_init(detected);
	detected->box = ref.box;
	detected->hash = df_faces_quantize(&near_v);
	(void)df_face_store_add(store, df_intern(p2), &record);
	df_face_store_publish(store);
	df_faces_record_free(&record);

	const df_overview* o = df_faces_make_overview(store, empty_regions_cb, NULL, &imported, never_cancel_cb, NULL,
	                                              df_faces_defaults(), NULL, NULL);
	const df_face_person* ann = NULL;
	if (o != NULL)
	{
		for (size_t i = 0; i < o->people.count; ++i)
		{
			const df_face_person* person = (const df_face_person*)df_array_at(&o->people, i);
			if (df_text_ieq(person->name, df_cs("Ann")))
			{
				ann = person;
				break;
			}
		}
	}
	df_expect_bool_eq(t, true,
	                  ann != NULL && ann->confirmed.count == 0 && ann->suggested.count == 1 &&
	                      ((const df_person_member*)df_array_at(&ann->suggested, 0))->face == 0,
	                  "a similar but nonidentical photo is a suggestion with no matching original in the library",
	                  __FILE__, __LINE__);

	df_overview_release(o);
	df_face_store_release(store);
	df_face_book_free(&imported);
	df_face_book_free(&source);
}

static void should_group_faces_again_only_when_something_changed(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);
	df_face_search_configure(index.faces, true, true, false);
	df_face_search_loaded(index.faces);

	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_FACES_OVERVIEW), "the loaded store is compared", __FILE__,
	                  __LINE__);
	(void)df_async_drain(1);
	const df_overview* ov1 = df_face_search_current_overview(index.faces);
	df_expect_bool_eq(t, true, ov1 != NULL, "and the people published", __FILE__, __LINE__);
	df_overview_release(ov1);

	df_face_search_queue_overview_if_stale(index.faces);
	df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_FACES_OVERVIEW), "with nothing changed, it is not grouped again",
	                  __FILE__, __LINE__);

	df_face_search_names_may_have_changed(index.faces);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_FACES_OVERVIEW),
	                  "index changes trigger comparison without a view", __FILE__, __LINE__);
	(void)df_async_drain(1);

	df_face_search_queue_overview_if_stale(index.faces);
	df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_FACES_OVERVIEW), "and then not again", __FILE__, __LINE__);

	(void)df_async_drain(64);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
}

static void should_clear_hashes_after_coherent_content_change(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_index_state reloaded;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->idx_buf, sizeof storage->idx_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("coherent-hashes"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string file_path = combine_path(temp_folder, df_cs("photo.jpg"),
	                                         dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), file_path);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)), NULL);

	df_item item;
	if (!DD_EXPECT(t, load_item_test(&storage->index, file_path, false, &item)))
	{
		df_database_close(&db);
		df_database_destroy(&db);
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const int64_t old_modified = item.modified;
	const df_index_file_revision old_revision = {old_modified, item.size};
	const uint32_t old_crc = 0x12345678u;
	const df_phash_rotations old_phash = {{UINT64_C(0x1111), UINT64_C(0x2222), UINT64_C(0x3333), UINT64_C(0x4444)}};
	df_index_state_save_crc(&storage->index, file_path, old_revision, old_crc);
	df_index_state_save_phash(&storage->index, file_path, old_revision, old_phash, true);
	df_database_perform_writes(&db);

	const df_item_scan_request request = df_index_state_make_scan_request(&item, false);
	df_file_scan_result sr;
	df_file_scan_result_init(&sr);
	sr.success = true;

	df_index_state_apply_scan_now(&storage->index, &request, &sr, true,
	                              old_modified + (int64_t)TXT_DATE_INTERVALS_PER_DAY, false);
	df_file_scan_result_free(&sr);
	df_database_perform_writes(&db);

	df_index_file changed;
	(void)df_index_state_find_item(&storage->index, file_path, &changed);
	df_expect_u32_eq(t, 0u, changed.crc32c, "same-size coherent write clears stale CRC", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, changed.has_phash, "same-size coherent write clears stale phash", __FILE__, __LINE__);

	{
		df_index_state_init(&storage->reloaded, &storage->locations);
		df_database db2;
		df_database_init(&db2, &storage->reloaded);
		(void)df_database_open(&db2, sys_path_folder(index_path), df_index_path_stem(sys_path_file_name(index_path)),
		                       NULL);
		(void)df_database_load_index_values(&db2, NULL);
		df_index_file persisted;
		(void)df_index_state_find_item(&storage->reloaded, file_path, &persisted);
		df_expect_u32_eq(t, 0u, persisted.crc32c, "cleared CRC persists", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, persisted.has_phash, "cleared phash persists", __FILE__, __LINE__);
		df_database_close(&db2);
		df_database_destroy(&db2);
		df_index_state_free(&storage->reloaded);
	}

	df_file_scan_result fresh;
	df_file_scan_result_init(&fresh);
	fresh.success = true;
	fresh.crc32c = 0x87654321u;
	df_index_state_apply_scan_now(&storage->index, &request, &fresh, true,
	                              old_modified + (int64_t)(2 * TXT_DATE_INTERVALS_PER_DAY), false);
	df_file_scan_result_free(&fresh);
	df_database_perform_writes(&db);

	df_index_file restored;
	(void)df_index_state_find_item(&storage->index, file_path, &restored);
	df_expect_u32_eq(t, 0x87654321u, restored.crc32c, "fresh CRC evidence is restored", __FILE__, __LINE__);

	df_index_folder_release(item.folder);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Two batches can hold one path at once, so a claim is counted rather than a set membership. The
// first release must not open the file up while the second batch's write is still queued.
static void should_count_overlapping_write_claims(dd_test* t)
{
	struct
	{
		uint8_t temp_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t file_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("write-claims"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string file_path = combine_path(temp_folder, df_cs("photo.jpg"), dd_slice_of(file_buf, sizeof file_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), file_path);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_item item;
	if (!DD_EXPECT(t, load_item_test(&storage->index, file_path, true, &item)))
	{
		df_index_state_free(&storage->index);
		df_location_cache_free(&storage->locations);
		df_async_set_mode(prev_mode);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_item_set items;
	df_item_set_init(&items);
	(void)df_item_set_add(&items, &item);

	const dd_string fp_i = df_intern(file_path);
	const dd_view_string claimed = {&fp_i, 1};
	df_index_state_claim_for_write(&storage->index, claimed);
	df_index_state_claim_for_write(&storage->index, claimed);

	df_index_state_release_write_claim(&storage->index, claimed);

	const uint64_t scans_after_first_release = df_file_perf()->scans;
	df_index_state_queue_scan_modified_items(&storage->index, &items, true);
	df_expect_u64_eq(t, scans_after_first_release, df_file_perf()->scans,
	                 "a still-claimed path must stay deferred after an overlapping batch releases", __FILE__, __LINE__);

	df_index_state_release_write_claim(&storage->index, claimed);
	df_expect_bool_eq(t, true, scans_after_first_release < df_file_perf()->scans,
	                  "the deferred scan runs once the last claim is released", __FILE__, __LINE__);

	df_item_set_free(&items);
	df_index_folder_release(item.folder);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Only selector folders are live-watched, so a search that names no folder - related items,
// duplicates, a tag, a date - has nothing watching it. Deleting from one of those views has to tell
// the index itself, or the view keeps listing a file that is gone.
// The index is a cache, so an in-app change has to both correct it and ask for the search to be run
// again. Asking unconditionally would re-open the search on every folder walked, so the request is
// tied to a folder actually differing.
static void should_request_a_re_query_only_when_a_folder_changed(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t temp_buf[DF_PATH_CAP];
	uint8_t rem_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("requery"), dd_slice_of(temp_buf, sizeof temp_buf));
	const dd_string removed = combine_path(temp_folder, df_cs("removed.jpg"), dd_slice_of(rem_buf, sizeof rem_buf));
	(void)copy_file_test(source, removed);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string tf_i = df_intern(temp_folder);
	(void)df_array_append(&roots.folders, dd_view_of(&tf_i, sizeof tf_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	(void)df_async_drain(64);

	// Nothing has changed on disk, so nothing needs re-running.
	df_view_test_clear_invalidated();
	df_index_state_queue_validate_changed_folders(&storage->index, (dd_view_string){&tf_i, 1});
	df_expect_bool_eq(t, true, df_async_drain(1) > 0, "validate ran", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_REFRESH_ITEMS),
	                  "an unchanged folder asks for nothing", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, delete_path_test(removed), "delete", __FILE__, __LINE__);

	df_view_test_clear_invalidated();
	df_index_state_queue_validate_changed_folders(&storage->index, (dd_view_string){&tf_i, 1});
	df_expect_bool_eq(t, true, df_async_drain(1) > 0, "validate ran", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_REFRESH_ITEMS),
	                  "a changed folder asks for the re-query", __FILE__, __LINE__);

	(void)df_async_drain(64);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The scan of an item a listing shows validates its folder too, and can publish a deletion before the pass Delete asked
// for does - which then finds nothing left to change, while that scan asks for no re-query. The folder's node was
// replaced since the change was reported all the same, so the pass asks for the re-query, and the deleted file leaves
// a search that no folder watch covers.
static void should_request_a_re_query_when_another_pass_published_the_change(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t temp_buf[DF_PATH_CAP];
	uint8_t rem_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("requery-raced"),
	                                                        dd_slice_of(temp_buf, sizeof temp_buf));
	const dd_string removed = combine_path(temp_folder, df_cs("removed.jpg"), dd_slice_of(rem_buf, sizeof rem_buf));
	(void)copy_file_test(source, removed);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string tf_i = df_intern(temp_folder);
	(void)df_array_append(&roots.folders, dd_view_of(&tf_i, sizeof tf_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	(void)df_async_drain(64);

	df_expect_bool_eq(t, true, delete_path_test(removed), "delete", __FILE__, __LINE__);

	df_index_state_queue_validate_changed_folders(&storage->index, (dd_view_string){&tf_i, 1});

	// The scan of an item shown gets there first.
	const df_validate_folder_result vr = df_index_state_validate_folder(&storage->index, temp_folder, true,
	                                                                    sys_utc_now());
	df_expect_bool_eq(t, true, vr.was_updated, "another pass publishes the deletion", __FILE__, __LINE__);
	if (vr.folder != NULL)
	{
		df_index_folder_release(vr.folder);
	}
	df_view_test_clear_invalidated();

	df_expect_bool_eq(t, true, df_async_drain(1) > 0, "validate ran", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_REFRESH_ITEMS),
	                  "and the re-query is asked for", __FILE__, __LINE__);

	(void)df_async_drain(64);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_drop_deleted_items_from_a_search_with_no_folder(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t temp_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search search;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t kept_buf[DF_PATH_CAP];
	uint8_t rem_buf[DF_PATH_CAP];
	uint8_t cache_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("deleted"),
	                                                        dd_slice_of(storage->temp_buf, sizeof storage->temp_buf));
	const dd_string kept = combine_path(temp_folder, df_cs("kept.jpg"), dd_slice_of(kept_buf, sizeof kept_buf));
	const dd_string removed = combine_path(temp_folder, df_cs("removed.jpg"), dd_slice_of(rem_buf, sizeof rem_buf));
	(void)copy_file_test(source, kept);
	(void)copy_file_test(source, removed);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	const dd_string cache_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(cache_buf, sizeof cache_buf));
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(cache_path), df_index_path_stem(sys_path_file_name(cache_path)), NULL);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string tf_i = df_intern(temp_folder);
	(void)df_array_append(&roots.folders, dd_view_of(&tf_i, sizeof tf_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_search_init(&storage->search);
	(void)df_search_parse(df_cs("@photo"), &storage->search);
	df_expect_i32_eq(t, 2, df_count_search_results(&storage->index, &storage->search), "both copies are listed",
	                 __FILE__, __LINE__);

	df_expect_bool_eq(t, true, delete_path_test(removed), "delete", __FILE__, __LINE__);

	const dd_string rf_i = df_intern(sys_path_folder(removed));
	df_index_state_queue_validate_changed_folders(&storage->index, (dd_view_string){&rf_i, 1});

	df_expect_i32_eq(t, 1, df_count_search_results(&storage->index, &storage->search),
	                 "the deleted copy is gone from the list", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The index is flat and keyed by folder path, so erasing a removed folder left everything beneath
// it indexed: the files of a deleted subtree stayed searchable and counted for the whole session.
static void should_drop_descendants_of_a_deleted_folder(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t br_buf[DF_PATH_CAP];
		uint8_t leaf_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search search;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t p2_buf[DF_PATH_CAP];
	uint8_t p3_buf[DF_PATH_CAP];
	uint8_t cache_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string root = df_test_temps_next_folder(df_cs("deleted-tree"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string branch = combine_path(root, df_cs("branch"), dd_slice_of(storage->br_buf, sizeof storage->br_buf));
	const dd_string leaf = combine_path(branch, df_cs("leaf"),
	                                    dd_slice_of(storage->leaf_buf, sizeof storage->leaf_buf));
	(void)sys_dir_create_chain(leaf, NULL);

	const dd_string paths[3] = {
		combine_path(root, df_cs("root.jpg"), dd_slice_of(storage->p1_buf, sizeof storage->p1_buf)),
		combine_path(branch, df_cs("branch.jpg"), dd_slice_of(p2_buf, sizeof p2_buf)),
		combine_path(leaf, df_cs("leaf.jpg"), dd_slice_of(p3_buf, sizeof p3_buf)),
	};
	for (int i = 0; i < 3; ++i)
	{
		df_expect_bool_eq(t, true, copy_file_test(source, paths[i]), "copy fixture", __FILE__, __LINE__);
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	const dd_string cache_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(cache_buf, sizeof cache_buf));
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(cache_path), df_index_path_stem(sys_path_file_name(cache_path)), NULL);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_search_init(&storage->search);
	(void)df_search_parse(df_cs("@photo"), &storage->search);
	df_expect_i32_eq(t, 3, df_count_search_results(&storage->index, &storage->search),
	                 "every copy in the tree is listed", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, delete_path_test(branch), "delete the branch", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists_test(branch), "the branch is gone from disk", __FILE__, __LINE__);

	df_index_state_queue_validate_changed_folders(&storage->index, (dd_view_string){&root_i, 1});

	df_expect_i32_eq(t, 1, df_count_search_results(&storage->index, &storage->search),
	                 "only the file outside the deleted branch survives", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The wildcard names the files being looked for, not the folders they are under. Gating the descent
// on it left a recursive "*.jpg" searching only folders that were themselves called *.jpg, so every
// nested match was missed.
static void should_search_a_recursive_wildcard_through_subfolders(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search recursive;
		df_search shallow;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t nest_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source = combine_path(test_files, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string root = df_test_temps_next_folder(df_cs("recursive-wildcard"),
	                                                 dd_slice_of(root_buf, sizeof root_buf));
	const dd_string nested = combine_path(root, df_cs("pictures"), dd_slice_of(nest_buf, sizeof nest_buf));
	(void)sys_dir_create_chain(nested, NULL);

	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(root, df_cs("top.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy top", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(nested, df_cs("nested.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy nested", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source,
	                                 combine_path(nested, df_cs("nested.png"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy other extension", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);

	df_search_init(&storage->recursive);
	const df_item_selector rec_sel = df_item_selector_make(root, true, df_cs("*.jpg"));
	(void)df_search_add_selector(&storage->recursive, &rec_sel);
	df_expect_i32_eq(t, 2, df_count_search_results(&storage->index, &storage->recursive),
	                 "a recursive wildcard reaches nested folders", __FILE__, __LINE__);

	df_search_init(&storage->shallow);
	const df_item_selector sh_sel = df_item_selector_make(root, false, df_cs("*.jpg"));
	(void)df_search_add_selector(&storage->shallow, &sh_sel);
	df_expect_i32_eq(t, 1, df_count_search_results(&storage->index, &storage->shallow),
	                 "a shallow wildcard stays in its folder", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_search_a_recursive_wildcard_without_following_directory_symlinks(dd_test* t)
{
	struct
	{
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search recursive;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		dd_test_skip(t, "POSIX directory symlink test");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	uint8_t real_buf[DF_PATH_CAP];
	uint8_t link_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string source_file = combine_path(test_files, df_cs("Test.jpg"),
	                                           dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string root = df_test_temps_next_folder(df_cs("recursive-wildcard-symlink"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string real_dir = combine_path(root, df_cs("real"), dd_slice_of(real_buf, sizeof real_buf));
	const dd_string link_dir = combine_path(root, df_cs("link"), dd_slice_of(link_buf, sizeof link_buf));
	(void)sys_dir_create_chain(real_dir, NULL);

	df_expect_bool_eq(t, true,
	                  copy_file_test(source_file,
	                                 combine_path(real_dir, df_cs("nested.jpg"), dd_slice_of(dst_buf, sizeof dst_buf))),
	                  "copy nested", __FILE__, __LINE__);

	(void)df_test_create_directory_symlink(real_dir, link_dir);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);

	df_search_init(&storage->recursive);
	const df_item_selector rec_sel = df_item_selector_make(root, true, df_cs("*.jpg"));
	(void)df_search_add_selector(&storage->recursive, &rec_sel);
	df_expect_i32_eq(t, 1, df_count_search_results(&storage->index, &storage->recursive),
	                 "a recursive wildcard does not descend a directory symlink", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct related_axis_query_ctx
{
	dd_string target_path;
	bool found;
	bool is_duplicate;
} related_axis_query_ctx;

static void related_axis_query_cb(void* ctx, df_array* results, bool complete)
{
	(void)complete;
	related_axis_query_ctx* q = (related_axis_query_ctx*)ctx;
	for (size_t i = 0; i < results->count; ++i)
	{
		const df_query_item* qi = (const df_query_item*)df_array_at(results, i);
		if (df_text_ieq(qi->path, q->target_path))
		{
			q->found = true;
			q->is_duplicate = df_related_axis_of(qi->match.type) == DF_RELATED_AXIS_DUPLICATE;
		}
	}
}

static void should_detect_duplicates(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		uint8_t cache_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
		uint8_t p3_buf[DF_PATH_CAP];
		uint8_t p4_buf[DF_PATH_CAP];
		df_search rel_search;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	const dd_string cache_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->cache_buf, sizeof storage->cache_buf));
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(cache_path), df_index_path_stem(sys_path_file_name(cache_path)), NULL);
	df_build_index(t, &storage->index, &db);

	uint8_t p5_buf[DF_PATH_CAP];
	uint8_t ps_buf[DF_PATH_CAP];
	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string paths[6] = {
		combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(storage->p1_buf, sizeof storage->p1_buf)),
		combine_path(test_files, df_cs("Test90.jpg"), dd_slice_of(storage->p2_buf, sizeof storage->p2_buf)),
		combine_path(test_files, df_cs("Test180.jpg"), dd_slice_of(storage->p3_buf, sizeof storage->p3_buf)),
		combine_path(test_files, df_cs("Test270.jpg"), dd_slice_of(storage->p4_buf, sizeof storage->p4_buf)),
		combine_path(test_files, df_cs("Small.jpg"), dd_slice_of(p5_buf, sizeof p5_buf)),
		combine_path(test_files, df_cs("Sony.JPG"), dd_slice_of(ps_buf, sizeof ps_buf)),
	};

	df_item loaded[6];
	df_item_set items;
	df_item_set_init(&items);
	for (int i = 0; i < 6; ++i)
	{
		if (load_item_test(&storage->index, paths[i], true, &loaded[i]))
		{
			(void)df_item_begin_db_thumbnail_query(&loaded[i]);
			(void)df_item_set_add(&items, &loaded[i]);
		}
		else
		{
			memset(&loaded[i], 0, sizeof loaded[i]);
		}
	}

	df_array reqs;
	df_array_init(&reqs, sizeof(df_thumbnail_request));
	(void)df_database_make_thumbnail_requests(&items, &reqs);
	df_database_load_thumbnails(&db, &storage->index, &reqs);
	df_array_free(&reqs);

	for (int i = 0; i < 6; ++i)
	{
		if (loaded[i].folder != NULL)
		{
			df_index_state_scan_listed_item(&storage->index, &loaded[i], true, false);
		}
	}
	df_index_state_update_predictions(&storage->index);

	// Small.jpg is Test.jpg resized, and Test90/180/270 are the same picture turned. None share a
	// name, size or CRC with the original, so the perceptual stage is the only thing that can see
	// them. A quarter turn is a common grading step, so a turned copy is claimed as a copy.
	df_index_file f1;
	df_index_file f2;
	df_index_file f3;
	df_index_file f5;
	df_index_file fs;
	(void)df_index_state_find_item(&storage->index, paths[0], &f1);
	(void)df_index_state_find_item(&storage->index, paths[1], &f2);
	(void)df_index_state_find_item(&storage->index, paths[2], &f3);
	(void)df_index_state_find_item(&storage->index, paths[4], &f5);
	(void)df_index_state_find_item(&storage->index, paths[5], &fs);

	df_expect_u32_eq(t, 5u, f1.duplicates.count, "a resized copy and three turns are duplicates", __FILE__, __LINE__);
	df_expect_u32_eq(t, 5u, f5.duplicates.count, "and so is the original", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, f1.duplicates.group != 0 && f1.duplicates.group == f5.duplicates.group,
	                  "one duplicate group", __FILE__, __LINE__);

	// The grade is the claim. A re-encode is only ever "possible", and saying so is what separates it
	// from a byte-identical copy on a surface the user deletes from.
	df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_SAME_PICTURE, (int32_t)f1.duplicates.grade,
	                 "a resized copy is graded as the same picture", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_SAME_PICTURE, (int32_t)f5.duplicates.grade, "and so is the original",
	                 __FILE__, __LINE__);

	// A turned copy joins the set; an unrelated photo taken at the same second still does not.
	df_expect_u32_eq(t, 5u, f2.duplicates.count, "a quarter turn is a copy", __FILE__, __LINE__);
	df_expect_u32_eq(t, 5u, f3.duplicates.count, "a half turn is a copy", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1u, fs.duplicates.count, "an unrelated photo is not", __FILE__, __LINE__);

	// Parity: `@duplicates` and a related search read the one duplicate group, so a picture found by
	// the perceptual stage is reported by both rather than only by the feature that computed it.
	df_expect_i32_eq(t, 5, df_count_search_results_query(&storage->index, df_cs("@duplicates")),
	                 "@duplicates lists the set", __FILE__, __LINE__);

	df_related_info r;
	memset(&r, 0, sizeof r);
	df_related_info_load(&r, &loaded[0]);

	df_search_init(&storage->rel_search);
	df_search_set_related(&storage->rel_search, &r);
	related_axis_query_ctx qctx = {paths[4], false, false};
	df_index_state_query_items(&storage->index, &storage->rel_search, related_axis_query_cb, &qctx, &df_test_cancel,
	                           df_test_cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_bool_eq(t, true, qctx.found && qctx.is_duplicate,
	                  "related reports the resized copy as a possible copy, not a coincidence of time", __FILE__,
	                  __LINE__);

	df_item_set_free(&items);
	for (int i = 0; i < 6; ++i)
	{
		if (loaded[i].folder != NULL)
		{
			df_index_folder_release(loaded[i].folder);
		}
	}
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Presence, duplicate search and related items are one relation asked at three scales, so none of
// them may see a copy the others deny. The perceptual grade is the one that was visible to duplicate
// search and related items while presence was blind to it.
static void should_report_a_re_encoded_copy_to_presence(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		uint8_t cache_buf[DF_PATH_CAP];
		uint8_t col_buf[DF_PATH_CAP];
		uint8_t out_buf[DF_PATH_CAP];
		uint8_t mem_buf[DF_PATH_CAP];
		uint8_t ext_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t s1_buf[DF_PATH_CAP];
	uint8_t s2_buf[DF_PATH_CAP];

	const dd_string cache_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->cache_buf, sizeof storage->cache_buf));
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(cache_path), df_index_path_stem(sys_path_file_name(cache_path)), NULL);

	const dd_string collection_folder = df_test_temps_next_folder(df_cs("re-encode-collection"),
	                                                              dd_slice_of(storage->col_buf,
	                                                                          sizeof storage->col_buf));
	const dd_string outside_folder = df_test_temps_next_folder(df_cs("re-encode-outside"),
	                                                           dd_slice_of(storage->out_buf, sizeof storage->out_buf));

	const dd_string member_path = combine_path(collection_folder, df_cs("original.jpg"),
	                                           dd_slice_of(storage->mem_buf, sizeof storage->mem_buf));
	const dd_string outside_path = combine_path(outside_folder, df_cs("resized-elsewhere.jpg"),
	                                            dd_slice_of(storage->ext_buf, sizeof storage->ext_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(s1_buf, sizeof s1_buf)), member_path);
	(void)copy_file_test(combine_path(test_files, df_cs("Small.jpg"), dd_slice_of(s2_buf, sizeof s2_buf)),
	                     outside_path);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string col_i = df_intern(collection_folder);
	(void)df_array_append(&roots.folders, dd_view_of(&col_i, sizeof col_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	df_item outside_item;
	if (DD_EXPECT(t, load_item_test(&storage->index, outside_path, true, &outside_item)))
	{
		df_item_set outside_set;
		df_item_set_init(&outside_set);
		(void)df_item_set_add(&outside_set, &outside_item);
		df_index_state_set_test_presence_target(&outside_set);
		df_index_state_queue_update_presence(&storage->index, &outside_set);
		df_index_state_set_test_presence_target(NULL);

		const df_item* updated_out = df_item_set_at(&outside_set, 0);
		const df_item_presence presence = (df_item_presence)updated_out->presence;
		df_expect_bool_eq(t, true,
		                  presence == DF_ITEM_PRESENCE_SIMILAR_IN || presence == DF_ITEM_PRESENCE_NEWER_IN ||
		                      presence == DF_ITEM_PRESENCE_OLDER_IN,
		                  "presence reports a possible copy of a re-encode rather than an absence", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_SAME_PICTURE, (int32_t)updated_out->duplicates.grade,
		                 "presence grades it the same way duplicate search would", __FILE__, __LINE__);

		df_item_set_free(&outside_set);
		df_index_folder_release(outside_item.folder);
	}

	df_index_roots_free(&roots);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Presence and duplicate search are one relation asked at two scales, so a quarter turn has to read
// the same from both. This is the surface that was blind to the perceptual grade before.
static void should_report_a_rotated_copy_to_presence(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		uint8_t cache_buf[DF_PATH_CAP];
		uint8_t col_buf[DF_PATH_CAP];
		uint8_t out_buf[DF_PATH_CAP];
		uint8_t mem_buf[DF_PATH_CAP];
		uint8_t ext_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t s1_buf[DF_PATH_CAP];
	uint8_t s2_buf[DF_PATH_CAP];

	const dd_string cache_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(storage->cache_buf, sizeof storage->cache_buf));
	df_database db;
	df_database_init(&db, &storage->index);
	(void)df_database_open(&db, sys_path_folder(cache_path), df_index_path_stem(sys_path_file_name(cache_path)), NULL);

	const dd_string collection_folder = df_test_temps_next_folder(df_cs("rotate-collection"),
	                                                              dd_slice_of(storage->col_buf,
	                                                                          sizeof storage->col_buf));
	const dd_string outside_folder = df_test_temps_next_folder(df_cs("rotate-outside"),
	                                                           dd_slice_of(storage->out_buf, sizeof storage->out_buf));

	const dd_string member_path = combine_path(collection_folder, df_cs("upright.jpg"),
	                                           dd_slice_of(storage->mem_buf, sizeof storage->mem_buf));
	const dd_string outside_path = combine_path(outside_folder, df_cs("turned-elsewhere.jpg"),
	                                            dd_slice_of(storage->ext_buf, sizeof storage->ext_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)copy_file_test(combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(s1_buf, sizeof s1_buf)), member_path);
	(void)copy_file_test(combine_path(test_files, df_cs("Test90.jpg"), dd_slice_of(s2_buf, sizeof s2_buf)),
	                     outside_path);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string col_i = df_intern(collection_folder);
	(void)df_array_append(&roots.folders, dd_view_of(&col_i, sizeof col_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	df_item outside_item;
	if (DD_EXPECT(t, load_item_test(&storage->index, outside_path, true, &outside_item)))
	{
		df_item_set outside_set;
		df_item_set_init(&outside_set);
		(void)df_item_set_add(&outside_set, &outside_item);
		df_index_state_set_test_presence_target(&outside_set);
		df_index_state_queue_update_presence(&storage->index, &outside_set);
		df_index_state_set_test_presence_target(NULL);

		const df_item* updated_out = df_item_set_at(&outside_set, 0);
		const df_item_presence presence = (df_item_presence)updated_out->presence;
		df_expect_bool_eq(t, true,
		                  presence == DF_ITEM_PRESENCE_SIMILAR_IN || presence == DF_ITEM_PRESENCE_NEWER_IN ||
		                      presence == DF_ITEM_PRESENCE_OLDER_IN,
		                  "presence reports a possible copy of a rotation rather than an absence", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_SAME_PICTURE, (int32_t)updated_out->duplicates.grade,
		                 "presence grades a turned copy the same way duplicate search would", __FILE__, __LINE__);

		df_item_set_free(&outside_set);
		df_index_folder_release(outside_item.folder);
	}

	df_index_roots_free(&roots);
	df_database_close(&db);
	df_database_destroy(&db);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_require_equal_size_for_duplicate_crc(dd_test* t)
{
	df_index_file first;
	memset(&first, 0, sizeof first);
	first.ft = df_files_file_type_from_name(df_cs("first.jpg"));
	first.name = df_interned_of(df_cs("first.jpg"));
	first.size = 100;
	first.crc32c = 1234;

	df_index_file second;
	memset(&second, 0, sizeof second);
	second.ft = df_files_file_type_from_name(df_cs("second.jpg"));
	second.name = df_interned_of(df_cs("second.jpg"));
	second.size = 200;
	second.crc32c = 1234;

	df_expect_bool_eq(t, false, df_is_dup_match(&first, &second), "same CRC with different sizes", __FILE__, __LINE__);
	second.size = first.size;
	df_expect_bool_eq(t, true, df_is_dup_match(&first, &second), "same CRC and size", __FILE__, __LINE__);
}

// Issue #8 - copies on a network share carried the duplicate badge, but the list the badge opens was
// empty. `dd bean` puts the scratch folder on a NAS, so this makes a collection folder of
// byte-identical copies there and asks for them every way the user can: the badge's count,
// @duplicates, and the related search a click on the badge opens.
static void should_list_duplicates_wherever_the_collection_is(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search rel_search;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t p2_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("listed-duplicates"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string first = combine_path(root, df_cs("first.jpg"),
	                                     dd_slice_of(storage->p1_buf, sizeof storage->p1_buf));
	const dd_string second = combine_path(root, df_cs("second.jpg"), dd_slice_of(p2_buf, sizeof p2_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	df_expect_bool_eq(t, true, copy_file_test(src, first), "the first copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(src, second), "and the second", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	df_index_file first_f;
	(void)df_index_state_find_item(&storage->index, first, &first_f);
	df_expect_u32_eq(t, 2u, first_f.duplicates.count, "the copies are badged as a pair", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_count_search_results_query(&storage->index, df_cs("@duplicates")),
	                 "@duplicates lists them both", __FILE__, __LINE__);

	const df_index_folder* root_folder = df_index_items_find(&storage->index.items, root);
	const df_index_file* first_in_folder = root_folder != NULL
	                                           ? df_index_folder_find_file(root_folder, df_cs("first.jpg"))
	                                           : NULL;
	if (DD_EXPECT(t, root_folder != NULL && first_in_folder != NULL))
	{
		df_item first_item;
		df_item_init_file(&first_item, root_folder, first_in_folder);
		df_related_info related;
		memset(&related, 0, sizeof related);
		df_related_info_load(&related, &first_item);

		df_search_init(&storage->rel_search);
		df_search_set_related(&storage->rel_search, &related);
		related_axis_query_ctx qctx = {second, false, false};
		df_index_state_query_items(&storage->index, &storage->rel_search, related_axis_query_cb, &qctx, &df_test_cancel,
		                           df_test_cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);
		df_expect_bool_eq(t, true, qctx.found && qctx.is_duplicate,
		                  "and the search the badge opens lists the other copy as a duplicate", __FILE__, __LINE__);
	}
	if (root_folder != NULL)
	{
		df_index_folder_release(root_folder);
	}

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #265 and #276 - a folder's copies are found from it, or from any folder above it, and listed whole: the copies
// in other folders beside them, and the folder's copies of each other too. The line its listing gives still counts the
// items with copies in other folders alone.
static int32_t count_folder_copies(df_index_state* index, dd_string path)
{
	const df_search search = df_copies_elsewhere_search(path);
	return df_count_search_results(index, &search);
}

static void should_list_a_folders_copies_whole(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t here_buf[DF_PATH_CAP];
		uint8_t there_buf[DF_PATH_CAP];
		uint8_t files_buf[DF_PATH_CAP];
		uint8_t s1_buf[DF_PATH_CAP];
		uint8_t s2_buf[DF_PATH_CAP];
		uint8_t s3_buf[DF_PATH_CAP];
		uint8_t f_buf[DF_PATH_CAP];
		uint8_t c_buf[DF_PATH_CAP];
		uint8_t t1_buf[DF_PATH_CAP];
		uint8_t t2_buf[DF_PATH_CAP];
		uint8_t cb_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_index_file f_first;
		df_index_file f_tune1;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("folder-copies"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string here = combine_path(root, df_cs("here"), dd_slice_of(storage->here_buf, sizeof storage->here_buf));
	const dd_string there = combine_path(root, df_cs("there"),
	                                     dd_slice_of(storage->there_buf, sizeof storage->there_buf));
	(void)sys_dir_create_chain(here, NULL);
	(void)sys_dir_create_chain(there, NULL);

	const dd_string test_files = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	const dd_string jpg = combine_path(test_files, df_cs("Test.jpg"),
	                                   dd_slice_of(storage->s1_buf, sizeof storage->s1_buf));
	const dd_string mp3 = combine_path(test_files, df_cs("Colorblind.mp3"),
	                                   dd_slice_of(storage->s2_buf, sizeof storage->s2_buf));
	const dd_string png = combine_path(test_files, df_cs("Cube.png"),
	                                   dd_slice_of(storage->s3_buf, sizeof storage->s3_buf));

	const dd_string first = combine_path(here, df_cs("first.jpg"), dd_slice_of(storage->f_buf, sizeof storage->f_buf));
	const dd_string copy_jpg = combine_path(there, df_cs("copy.jpg"),
	                                        dd_slice_of(storage->c_buf, sizeof storage->c_buf));
	const dd_string tune1 = combine_path(here, df_cs("tune1.mp3"),
	                                     dd_slice_of(storage->t1_buf, sizeof storage->t1_buf));
	const dd_string tune2 = combine_path(here, df_cs("tune2.mp3"),
	                                     dd_slice_of(storage->t2_buf, sizeof storage->t2_buf));
	const dd_string cube = combine_path(here, df_cs("cube.png"), dd_slice_of(storage->cb_buf, sizeof storage->cb_buf));

	df_expect_bool_eq(t, true, copy_file_test(jpg, first), "a copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(jpg, copy_jpg), "a copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(mp3, tune1), "a copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(mp3, tune2), "a copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(png, cube), "a copy is made", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	(void)df_index_state_find_item(&storage->index, first, &storage->f_first);
	(void)df_index_state_find_item(&storage->index, tune1, &storage->f_tune1);
	df_expect_u32_eq(t, 2u, storage->f_first.duplicates.count, "the picture has a copy in the other folder", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, 2u, storage->f_tune1.duplicates.count, "and the tunes are copies of each other", __FILE__,
	                 __LINE__);

	const df_index_folder* here_folder = df_index_items_find(&storage->index.items, here);
	df_item_set listed;
	df_item_set_init(&listed);
	if (here_folder != NULL)
	{
		const char* names[4] = {"first.jpg", "tune1.mp3", "tune2.mp3", "cube.png"};
		for (int i = 0; i < 4; ++i)
		{
			const df_index_file* fl = df_index_folder_find_file(here_folder, df_cs(names[i]));
			if (fl != NULL)
			{
				df_item it;
				df_item_init_file(&it, here_folder, fl);
				(void)df_item_set_add(&listed, &it);
			}
		}
		df_index_folder_release(here_folder);
	}

	const df_copies_elsewhere copies = df_count_copies_elsewhere(&listed);
	df_expect_u32_eq(t, 1u, copies.here, "one item here has a copy in another folder", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2u, copies.total, "and its set holds two", __FILE__, __LINE__);

	df_expect_i32_eq(t, 4, count_folder_copies(&storage->index, here),
	                 "the folder's copies list that set whole, and its own copies of each other", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, count_folder_copies(&storage->index, there),
	                 "the other folder's, the one set it holds a member of", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, count_folder_copies(&storage->index, root),
	                 "and the folder above both, holding no item itself, the copies its subfolders hold", __FILE__,
	                 __LINE__);

	df_item_set_free(&listed);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #276 - a search of the collection's copies is not told there are none while they are still being worked out:
// until a duplicate pass is made to its end, and the hashing it asks for, the index says it is still finding them, and
// the pass that finds them all asks a listing of copies to look again.
static void should_say_copies_are_still_being_found_until_a_pass_is_made(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t p2_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("finding-copies"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	df_expect_bool_eq(t, true,
	                  copy_file_test(src, combine_path(root, df_cs("first.jpg"),
	                                                   dd_slice_of(storage->p1_buf, sizeof storage->p1_buf))),
	                  "the first copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  copy_file_test(src, combine_path(root, df_cs("second.jpg"), dd_slice_of(p2_buf, sizeof p2_buf))),
	                  "and the second", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_expect_bool_eq(t, true, df_index_state_finding_duplicates(&storage->index),
	                  "before a pass is made the copies are still being found", __FILE__, __LINE__);

	df_view_test_clear_invalidated();
	df_index_state_queue_update_predictions(&storage->index);
	df_expect_bool_eq(t, false, df_index_state_finding_duplicates(&storage->index),
	                  "a pass made to its end has found them", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_DUPLICATE_COUNTS),
	                  "and asks a listing of copies to look again", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_count_search_results_query(&storage->index, df_cs("@duplicates")),
	                 "which then lists the pair", __FILE__, __LINE__);

	// Another pass that changes no set has nothing to tell a listing already told - but one that listed none, and so
	// said the copies were still being found while the pass was waiting to run, is asked to look again.
	df_index_state_queue_update_predictions(&storage->index);
	df_view_test_clear_invalidated();
	df_index_state_queue_update_predictions(&storage->index);
	df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_DUPLICATE_COUNTS),
	                  "a pass that changes nothing asks nothing of a listing already told", __FILE__, __LINE__);
	df_index_state_duplicates_listed_empty(&storage->index);
	df_view_test_clear_invalidated();
	df_index_state_queue_update_predictions(&storage->index);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_DUPLICATE_COUNTS),
	                  "but asks one that said they were still being found to look again", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Deleting one copy of a pair re-queried the listing but never asked for duplicates or the summary
// again, so the survivor stayed listed and badged as a duplicate, and every total still counted the
// deleted file, until something unrelated asked for a pass.
static void should_recount_duplicates_when_a_copy_is_deleted(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t p2_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("deleted-copy"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string first = combine_path(root, df_cs("first.jpg"),
	                                     dd_slice_of(storage->p1_buf, sizeof storage->p1_buf));
	const dd_string second = combine_path(root, df_cs("second.jpg"), dd_slice_of(p2_buf, sizeof p2_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	df_expect_bool_eq(t, true, copy_file_test(src, first), "the first copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(src, second), "and the second", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	df_index_file f_first;
	(void)df_index_state_find_item(&storage->index, first, &f_first);
	df_expect_u32_eq(t, 2u, f_first.duplicates.count, "the copies are a pair", __FILE__, __LINE__);

	// As a listing of copies holds the survivor.
	df_item_set listed_set;
	df_item_set_init(&listed_set);
	const df_index_folder* root_folder = df_index_items_find(&storage->index.items, root);
	if (root_folder != NULL)
	{
		const df_index_file* fl = df_index_folder_find_file(root_folder, df_cs("first.jpg"));
		if (fl != NULL)
		{
			df_item it;
			df_item_init_file(&it, root_folder, fl);
			(void)df_item_set_add(&listed_set, &it);
		}
		df_index_folder_release(root_folder);
	}

	df_expect_bool_eq(t, true, delete_path_test(second), "delete one copy", __FILE__, __LINE__);
	df_view_test_clear_invalidated();
	df_index_state_queue_validate_changed_folders(&storage->index, (dd_view_string){&root_i, 1});

	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_REFRESH_ITEMS), "the listing is re-queried",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_INDEX_SUMMARY),
	                  "and duplicates and the summary are asked for again", __FILE__, __LINE__);

	// What the application does with that request.
	df_view_test_clear_invalidated();
	df_index_state_update_predictions(&storage->index);
	(void)df_index_state_find_item(&storage->index, first, &f_first);
	df_expect_u32_eq(t, 1u, f_first.duplicates.count, "the survivor is no longer a duplicate", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_count_search_results_query(&storage->index, df_cs("@duplicates")),
	                 "and @duplicates no longer lists it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_PRESENCE),
	                  "and the items on screen are handed the new count", __FILE__, __LINE__);

	// #265: what the application does with that - and the listing of copies is told the count changed, so it lists
	// again without the survivor rather than leaving it to be deleted as a copy.
	df_view_test_clear_invalidated();
	df_index_state_set_test_presence_target(&listed_set);
	df_index_state_queue_update_presence(&storage->index, &listed_set);
	df_index_state_set_test_presence_target(NULL);
	df_expect_u32_eq(t, 1u, df_item_set_at(&listed_set, 0)->duplicates.count,
	                 "the listed survivor is handed its new count", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_DUPLICATE_COUNTS),
	                  "and a listing of copies is asked to look again", __FILE__, __LINE__);

	df_item_set_free(&listed_set);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Every pass gave every set a new id, so the id an item had already taken - the one its title tooltip
// lists copies by - matched nothing after the next pass, and every grouped record was rewritten.
static void should_keep_duplicate_group_ids_across_passes(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t p2_buf[DF_PATH_CAP];
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("stable-duplicate-ids"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string first = combine_path(root, df_cs("first.jpg"),
	                                     dd_slice_of(storage->p1_buf, sizeof storage->p1_buf));
	const dd_string second = combine_path(root, df_cs("second.jpg"), dd_slice_of(p2_buf, sizeof p2_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string src = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	df_expect_bool_eq(t, true, copy_file_test(src, first), "the first copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(src, second), "and the second", __FILE__, __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_i = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_of(&root_i, sizeof root_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	df_index_file f1;
	(void)df_index_state_find_item(&storage->index, first, &f1);
	const uint32_t group = f1.duplicates.group;
	const uint32_t exact_group = f1.exact_duplicate_group;
	df_expect_bool_eq(t, true, group != 0 && exact_group != 0, "the copies form a set", __FILE__, __LINE__);

	df_index_state_update_predictions(&storage->index);
	(void)df_index_state_find_item(&storage->index, first, &f1);
	df_expect_u32_eq(t, group, f1.duplicates.group, "an unchanged set keeps its id", __FILE__, __LINE__);
	df_expect_u32_eq(t, exact_group, f1.exact_duplicate_group, "and so does its exact subgroup", __FILE__, __LINE__);

	df_array dup_list;
	df_array_init(&dup_list, sizeof(df_duplicate_item_entry));
	(void)df_index_state_duplicate_list(&storage->index, group, &dup_list);
	df_expect_size_eq(t, 2, dup_list.count, "an id taken before the pass still lists the set", __FILE__, __LINE__);
	df_array_free(&dup_list);

	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The title tooltip asks duplicate_list for an item's copies on the UI thread, and it cleared the
// exact duplicate id of every file outside the collection on the way - an index write that
// update_predictions already makes.
static void should_list_duplicates_without_rewriting_the_index(dd_test* t)
{
	struct
	{
		uint8_t r1_buf[DF_PATH_CAP];
		uint8_t r2_buf[DF_PATH_CAP];
		uint8_t a_buf[DF_PATH_CAP];
		uint8_t b_buf[DF_PATH_CAP];
		uint8_t o_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t s1_buf[DF_PATH_CAP];
	uint8_t s2_buf[DF_PATH_CAP];

	const dd_string first_root = df_test_temps_next_folder(df_cs("listing-first"),
	                                                       dd_slice_of(storage->r1_buf, sizeof storage->r1_buf));
	const dd_string second_root = df_test_temps_next_folder(df_cs("listing-second"),
	                                                        dd_slice_of(storage->r2_buf, sizeof storage->r2_buf));
	const dd_string first_a = combine_path(first_root, df_cs("first-a.jpg"),
	                                       dd_slice_of(storage->a_buf, sizeof storage->a_buf));
	const dd_string first_b = combine_path(first_root, df_cs("first-b.jpg"),
	                                       dd_slice_of(storage->b_buf, sizeof storage->b_buf));
	const dd_string other = combine_path(second_root, df_cs("other.jpg"),
	                                     dd_slice_of(storage->o_buf, sizeof storage->o_buf));
	const dd_string test_files = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const dd_string test_jpg = combine_path(test_files, df_cs("Test.jpg"), dd_slice_of(s1_buf, sizeof s1_buf));
	const dd_string small_jpg = combine_path(test_files, df_cs("Small.jpg"), dd_slice_of(s2_buf, sizeof s2_buf));

	df_expect_bool_eq(t, true, copy_file_test(test_jpg, first_a), "the first copy is made", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(test_jpg, first_b), "and the second", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, copy_file_test(small_jpg, other), "and a photo for the second collection", __FILE__,
	                  __LINE__);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache_init(&storage->locations);
	df_index_state_init(&storage->index, &storage->locations);

	df_index_roots first_roots;
	df_index_roots_init(&first_roots);
	const dd_string r1_i = df_intern(first_root);
	(void)df_array_append(&first_roots.folders, dd_view_of(&r1_i, sizeof r1_i));
	const dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(&storage->index, &first_roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);

	// The pair leaves the collection, and no predictions pass has run since.
	df_index_roots second_roots;
	df_index_roots_init(&second_roots);
	const dd_string r2_i = df_intern(second_root);
	(void)df_array_append(&second_roots.folders, dd_view_of(&r2_i, sizeof r2_i));
	df_index_state_index_roots(&storage->index, &second_roots, empty_without);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);

	df_index_file fa;
	(void)df_index_state_find_item(&storage->index, first_a, &fa);
	const uint32_t exact_group = fa.exact_duplicate_group;
	df_expect_bool_eq(t, true, exact_group != 0, "the pair still carries the id it was given as members", __FILE__,
	                  __LINE__);

	df_array dup_list;
	df_array_init(&dup_list, sizeof(df_duplicate_item_entry));
	(void)df_index_state_duplicate_list(&storage->index, fa.duplicates.group, &dup_list);
	df_array_free(&dup_list);

	(void)df_index_state_find_item(&storage->index, first_a, &fa);
	df_expect_u32_eq(t, exact_group, fa.exact_duplicate_group, "listing duplicates leaves the index as it found it",
	                 __FILE__, __LINE__);

	df_index_roots_free(&second_roots);
	df_index_roots_free(&first_roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case cases[] = {
	{"Should index", should_index},
	{"Should create database schema", should_create_database_schema},
	{"Should keep a database stats snapshot after the index changes",
     should_keep_a_database_stats_snapshot_after_the_index_changes},
	{"Should round trip opaque cache properties", should_round_trip_opaque_cache_properties},
	{"Should preserve opaque properties when metadata is rewritten",
     should_preserve_opaque_properties_when_metadata_is_rewritten},
	// SRC-036 - rollback fallback must survive schema creation.
	{"Should keep database rollback journal schema initialization", should_keep_rollback_journal_schema_initialization},
	// SRC-037 - environmental schema-check failures must not replace healthy database bytes.
	{"Should classify database schema check failures before replacement",
     should_classify_schema_check_failures_before_replacement},
	{"Should open database in WAL mode", should_open_database_in_wal_mode},
	{"Should store thumbnails", should_store_thumbnails},
	{"Should store cover art", should_store_cover_art},
	{"Should store item properties", should_store_item_properties},
	// Concurrency review #11 - a rescan wrote the position loaded at startup over a saved one.
	{"Should hold a saved playback position in the index", should_hold_a_saved_playback_position_in_the_index},
	{"Should keep a SID tune's measured length in the index", should_keep_a_sid_tunes_measured_length_in_the_index},
	{"Should invalidate cached metadata from an older build",
     should_invalidate_cached_metadata_written_by_an_older_build},
	{"Should keep answering while upgrading to the date pack", should_keep_answering_while_upgrading_to_the_date_pack},
	{"Should keep answering while upgrading audio metadata", should_keep_answering_while_upgrading_audio_metadata},
	{"Should keep answering while upgrading to libfiles media scans",
     should_keep_answering_while_upgrading_to_libfiles_media_scans},
	{"Should keep answering while upgrading to names read on load",
     should_keep_answering_while_upgrading_to_names_read_on_load},
	{"Should keep answering while upgrading tracker comments", should_keep_answering_while_upgrading_tracker_comments},
	{"Should keep answering while upgrading to picture coding",
     should_keep_answering_while_upgrading_to_picture_coding},
	{"Should keep answering while upgrading to people named in pictures",
     should_keep_answering_while_upgrading_to_people_named_in_pictures},
	{"Should know what every version of the cached record changed",
     should_know_what_every_version_of_the_cached_record_changed},
	{"Should reclaim a cache written by a newer build", should_reclaim_a_cache_written_by_a_newer_build},
	{"Should replace an unreadable database", should_replace_an_unreadable_database},
	{"Should run without a database", should_run_without_a_database},
	{"Should hand scan results to the database in groups", should_hand_scan_results_to_the_database_in_groups},
	{"Should retry a changed photo after a failed scan", should_retry_a_changed_photo_after_a_failed_scan},
	{"Should keep artwork without properties after cleanup", should_keep_artwork_without_properties_after_cleanup},
	// SRC-038/MOD-013/SRC-054 - cache serialization keeps channels, high rates, and bounded ratings.
	{"Should store pack properties", should_pack_item_properties},
	{"Should share equal item details", should_share_equal_item_details},
	{"Should hold picture hashes only where a file has them", should_hold_picture_hashes_only_where_a_file_has_them},
	// MOD-013 - rollback builds must still read fields around widened sample-rate records.
	{"Should write pack rows a rollback build can read", should_write_pack_rows_a_rollback_build_can_read},
	{"Should write dates an older build can read", should_write_dates_an_older_build_can_read},
	{"Should read a date pack written by a later release", should_read_a_date_pack_written_by_a_later_release},
	{"Should fall back when a date pack names no source this build knows",
     should_fall_back_when_a_pack_names_no_source_this_build_knows},
	{"Should store webservice results", should_store_webservice_results},
	{"Should bound webservice cache", should_bound_webservice_cache},
	{"Should detect duplicates", should_detect_duplicates},
	{"Should drop deleted items from a search with no folder", should_drop_deleted_items_from_a_search_with_no_folder},
	{"Should drop descendants of a deleted folder", should_drop_descendants_of_a_deleted_folder},
	{"Should search a recursive wildcard through subfolders", should_search_a_recursive_wildcard_through_subfolders},
	{"Should search a recursive wildcard without following directory symlinks",
     should_search_a_recursive_wildcard_without_following_directory_symlinks},
	{"Should request a re-query only when a folder changed", should_request_a_re_query_only_when_a_folder_changed},
	{"Should request a re-query when another pass published the change",
     should_request_a_re_query_when_another_pass_published_the_change},
	{"Should require equal size for duplicate CRC", should_require_equal_size_for_duplicate_crc},
	// Issue #8 - duplicates on a network share were badged but not listed; `dd bean` runs this on a NAS
	{"Should list duplicates wherever the collection is", should_list_duplicates_wherever_the_collection_is},
	// Issue #265 - copies side by side, wherever they are
	{"Should list a folder's copies whole", should_list_a_folders_copies_whole},
	{"Issue #276: Should say copies are still being found until a pass is made",
     should_say_copies_are_still_being_found_until_a_pass_is_made},
	// Index review #56 - a deleted copy left its partner a duplicate until an unrelated pass.
	{"Should recount duplicates when a copy is deleted", should_recount_duplicates_when_a_copy_is_deleted},
	// Index review #60 - set ids were renumbered every pass, emptying the copies tooltip.
	{"Should keep duplicate group ids across passes", should_keep_duplicate_group_ids_across_passes},
	// Index review #61 - the copies tooltip rewrote exact ids from the UI thread.
	{"Should list duplicates without rewriting the index", should_list_duplicates_without_rewriting_the_index},
	{"Should report a re-encoded copy to presence", should_report_a_re_encoded_copy_to_presence},
	{"Should report a rotated copy to presence", should_report_a_rotated_copy_to_presence},
	{"Should not reload thumb when valid", should_not_reload_thumb_when_valid},
	{"Should reuse persisted hover thumbnail until video changes",
     should_reuse_persisted_hover_thumbnail_until_video_changes},
	{"Should reload thumb after scan", should_reload_thumb_after_scan},
	{"Should not reread after metadata write", should_not_reread_after_metadata_write},
	// SRC-051 - coherent post-write scans must invalidate revision-dependent hashes.
	{"Should clear hashes after coherent content change", should_clear_hashes_after_coherent_content_change},
	{"Should stamp a face record afresh across a metadata write",
     should_stamp_a_face_record_afresh_across_a_metadata_write},
	{"Should not write a face record from a session since ended",
     should_not_write_a_face_record_from_a_session_since_ended},
	{"Should group faces again only when something changed", should_group_faces_again_only_when_something_changed},
	{"Should suggest faces from an import without the source picture",
     should_suggest_faces_from_an_import_without_the_source_picture},
	{"Should count overlapping write claims", should_count_overlapping_write_claims},
	{"Should parse roots", should_parse_roots},
	{"Should parse drive label roots", should_parse_drive_label_roots},
	{"Should apply collection exclusions before membership shortcuts",
     should_apply_collection_exclusions_before_membership_shortcuts},
	{"Should restore cached offline collection descendant membership",
     should_restore_cached_offline_collection_descendant_membership},
	{"Should not restore deleted cached collection folders", should_not_restore_deleted_cached_collection_folders},
	{"Should count the years On this day finds", should_count_the_years_on_this_day_finds},
	// Concurrency review #9 - the startup query validated a folder before the cache merged into it.
	{"Should not adopt cached hashes older than the file", should_not_adopt_cached_hashes_older_than_the_file},
	{"Should drop deleted declared root cache", should_drop_deleted_declared_root_cache},
	{"Should report incomplete collection discovery", should_report_incomplete_collection_discovery},
	// Index review #55 - folders made after the walk stayed outside the collection until the next walk.
	{"Should admit a folder made inside the collection after the walk",
     should_admit_a_folder_made_inside_the_collection_after_the_walk},
	// Index review #57 - a re-walk hid the collection from everything that read it while it ran.
	{"Should keep collection membership during a re-walk", should_keep_collection_membership_during_a_re_walk},
	// Index review #59 - a re-walk copied the completion set once per folder.
	{"Should not offer a collection folder twice after a re-walk",
     should_not_offer_a_collection_folder_twice_after_a_re_walk},
	{"Should not cancel replacement collection walk when scan starts",
     should_not_cancel_replacement_collection_walk_when_scan_starts},
	// Issue #235 - a collection folder can be taken without its subfolders.
	{"Should take a collection folder without its subfolders", should_take_a_collection_folder_without_its_subfolders},
	{"Should take the union of collection folders", should_take_the_union_of_collection_folders},
	{"Should not restore a left-out collection subfolder from the cache",
     should_not_restore_a_left_out_collection_subfolder_from_the_cache},
	// SRC-047 - changing the selected sidecar set invalidates effective metadata.
	{"Should invalidate metadata when sidecar identity changes",
     should_invalidate_metadata_when_sidecar_identity_changes},
};

const dd_test_suite df_test_index_suite = {"index", cases, sizeof cases / sizeof cases[0]};
