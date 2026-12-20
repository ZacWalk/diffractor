// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash-loop protection database implementation.

#include "util_crash_files_db.h"

#include "app_version.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <stdio.h>

/* The process's list: made once, on its first use, under the lock; ready says it is made, so a use after that reads
   it with no lock. */
static df_crash_files_db g_crash_files_db;
static uint32_t g_crash_files_ready = 0;
static sys_mutex g_crash_files_init_lock;

enum
{
	/* How long a crash handler waits for a lock: other threads hold one for moments, and the thread that crashed may
	   hold it for ever. */
	CRASH_LOCK_WAIT_NS = 500 * 1000 * 1000
};

static bool crash_try_lock(sys_mutex* mtx)
{
	const uint64_t give_up = sys_monotonic_ns() + (uint64_t)CRASH_LOCK_WAIT_NS;
	for (;;)
	{
		if (sys_mutex_try_lock_exclusive(mtx))
		{
			return true;
		}
		if (sys_monotonic_ns() >= give_up)
		{
			return false;
		}
		sys_sleep_ms(1);
	}
}

static void log_file_type(dd_string context, dd_string path)
{
	const dd_string ext = sys_path_extension(path);
	char msg[128];
	const int n = snprintf(msg, sizeof msg, "Add file type to crash list %.*s", (int)ext.len, (const char*)ext.p);
	if (n > 0)
	{
		const size_t len = (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1u;
		df_log(context, (dd_string){(const uint8_t*)msg, len});
	}
}

dd_string df_crash_files_release_tag(dd_string app_version, dd_slice_u8 out)
{
	const df_app_version v = df_app_version_parse(app_version);
	char buf[32];
	const int n = snprintf(buf, sizeof buf, "%" PRId32, df_app_version_line(v));
	if (n <= 0)
	{
		return df_text_copy(out, df_string_empty());
	}
	const size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1u;
	return df_text_copy(out, (dd_string){(const uint8_t*)buf, len});
}

static void load_crash_files(df_crash_files_db* db)
{
	const dd_string path = df_text_of(dd_view_of(db->path, sizeof db->path));
	if (path.len == 0)
	{
		return;
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return;
	}

	uint64_t size = 0;
	if (sys_file_size(&f, &size, NULL) != DD_OK || size == 0 || size > UINT32_C(1024) * UINT32_C(1024))
	{
		sys_file_close(&f);
		return;
	}

	const dd_allocator* alloc = db->crash_files.alloc != NULL ? db->crash_files.alloc : df_alloc();
	uint8_t* buf = (uint8_t*)alloc->alloc(alloc->ctx, (size_t)size);
	if (buf == NULL)
	{
		sys_file_close(&f);
		return;
	}

	size_t got = 0;
	const dd_status st = sys_file_read_at(&f, 0, dd_slice_of(buf, (size_t)size), &got, NULL);
	sys_file_close(&f);

	if (st == DD_OK && got > 0)
	{
		const dd_string tag = df_text_of(dd_view_of(db->release_tag, sizeof db->release_tag));
		size_t pos = 0;
		while (pos < got && db->lines_on_disk < DF_CRASH_FILES_MAX_ENTRIES)
		{
			size_t line_end = pos;
			while (line_end < got && buf[line_end] != '\n')
			{
				line_end++;
			}
			size_t len = line_end - pos;
			if (len > 0 && buf[pos + len - 1u] == '\r')
			{
				len--;
			}
			db->lines_on_disk++;

			const dd_string entry = {buf + pos, len};
			size_t tab = SIZE_MAX;
			for (size_t i = 0; i < entry.len; i++)
			{
				if (entry.p[i] == '\t')
				{
					tab = i;
					break;
				}
			}

			if (tab != SIZE_MAX)
			{
				const dd_string entry_tag = {entry.p, tab};
				const dd_string entry_path = {entry.p + tab + 1u, entry.len - tab - 1u};
				if (dd_string_eq(entry_tag, tag) && entry_path.len > 0)
				{
					(void)df_hash_put(&db->crash_files, df_hash_string_nocase(entry_path), 1u);
				}
			}

			pos = line_end + 1u;
		}
	}

	alloc->free(alloc->ctx, buf, (size_t)size);
}

static dd_status append_to_file(dd_string path, dd_string text)
{
	if (path.len == 0 || text.len == 0)
	{
		return DD_OK;
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_OPEN_OR_CREATE, SYS_SHARE_ALL, 0, false};
	dd_status st = sys_file_open(path, mode, &f, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	uint64_t size = 0;
	st = sys_file_size(&f, &size, NULL);
	if (st == DD_OK)
	{
		size_t done = 0;
		st = sys_file_write_at(&f, size, dd_string_bytes(text), &done, NULL);
		if (st == DD_OK && done != text.len)
		{
			st = DD_IO;
		}
	}

	sys_file_close(&f);
	return st;
}

/* The allocator is set before the list is read, which is the first allocation, so what is made is given back to the
   allocator that made it. Null: df_alloc's. */
static void crash_files_db_init(df_crash_files_db* db, dd_string path, dd_string release_tag, bool publish_open_files,
                                const dd_allocator* alloc)
{
	LD_CHECK(db != NULL);
	memset(db, 0, sizeof *db);
	(void)df_path_copy(dd_slice_of(db->path, sizeof db->path), path);
	(void)df_text_copy(dd_slice_of(db->release_tag, sizeof db->release_tag), release_tag);
	db->publish_open_files = publish_open_files;
	df_hash_init(&db->crash_files);
	df_array_init(&db->open_files, sizeof(df_crash_open_file));
	db->crash_files.alloc = alloc;
	db->open_files.alloc = alloc;
	db->next_open_file_id = 1u;
	load_crash_files(db);
}

void df_crash_files_db_init(df_crash_files_db* db, dd_string path, dd_string release_tag, bool publish_open_files)
{
	crash_files_db_init(db, path, release_tag, publish_open_files, NULL);
}

void df_crash_files_db_free(df_crash_files_db* db)
{
	LD_CHECK(db != NULL);
	df_hash_free(&db->crash_files);
	df_array_free(&db->open_files);
	memset(db, 0, sizeof *db);
}

bool df_crash_files_is_known(const df_crash_files_db* db, dd_string path)
{
	LD_CHECK(db != NULL);
	if (path.len == 0)
	{
		return false;
	}
	return df_hash_get(&db->crash_files, df_hash_string_nocase(path), NULL);
}

size_t df_crash_files_skipped_count(const df_crash_files_db* db)
{
	LD_CHECK(db != NULL);
	return db->crash_files.count;
}

bool df_crash_files_is_full(const df_crash_files_db* db)
{
	LD_CHECK(db != NULL);
	return db->lines_on_disk >= DF_CRASH_FILES_MAX_ENTRIES;
}

uint64_t df_crash_files_add_open(df_crash_files_db* db, dd_string path, dd_string context)
{
	LD_CHECK(db != NULL);

	uint32_t work = 0;
	if (db->publish_open_files && sys_crash_reporting())
	{
		char work_buf[SYS_CRASH_MAX_WORK_TEXT];
		const int wn = snprintf(work_buf, sizeof work_buf, "%.*s\t%.*s", (int)context.len, (const char*)context.p,
		                        (int)path.len, (const char*)path.p);
		if (wn > 0)
		{
			const size_t wlen = (size_t)wn < sizeof work_buf ? (size_t)wn : sizeof work_buf - 1u;
			work = sys_crash_add_work((dd_string){(const uint8_t*)work_buf, wlen});
		}
	}

	/* Interned before the lock is taken, so no thread waits on the intern pool while holding the list. */
	const dd_string kept_path = df_intern(path);
	const dd_string kept_context = df_intern(context);

	sys_mutex_lock_exclusive(&db->mtx);
	const uint64_t id = db->next_open_file_id++;
	df_crash_open_file* slot = (df_crash_open_file*)df_array_push(&db->open_files);
	const bool added = slot != NULL;
	if (added)
	{
		slot->id = id;
		slot->path = kept_path;
		slot->context = kept_context;
		slot->thread_id = (uint32_t)sys_thread_id();
		slot->work = work;
	}
	sys_mutex_unlock_exclusive(&db->mtx);

	if (!added)
	{
		sys_crash_remove_work(work);
		return 0;
	}
	return id;
}

void df_crash_files_remove_open(df_crash_files_db* db, uint64_t id)
{
	LD_CHECK(db != NULL);
	if (id == 0)
	{
		return;
	}

	sys_mutex_lock_exclusive(&db->mtx);
	for (size_t i = 0; i < db->open_files.count; i++)
	{
		const df_crash_open_file* item = (const df_crash_open_file*)df_array_at(&db->open_files, i);
		if (item->id == id)
		{
			sys_crash_remove_work(item->work);
			df_array_remove(&db->open_files, i);
			break;
		}
	}
	sys_mutex_unlock_exclusive(&db->mtx);
}

static bool key_listed(const uint64_t* keys, size_t count, uint64_t key)
{
	for (size_t i = 0; i < count; i++)
	{
		if (keys[i] == key)
		{
			return true;
		}
	}
	return false;
}

void df_crash_files_flush_open(df_crash_files_db* db, uint32_t crashed_thread, df_crash_files_scratch* scratch)
{
	LD_CHECK(db != NULL);
	if (df_crash_files_is_full(db))
	{
		return;
	}

	if (!crash_try_lock(&db->mtx))
	{
		df_log(df_cs("df_crash_files_flush_open"), df_cs("open files busy - crash list not updated"));
		return;
	}

	if (db->open_files.count == 0)
	{
		sys_mutex_unlock_exclusive(&db->mtx);
		return;
	}

	bool attributed = false;
	for (size_t i = 0; i < db->open_files.count; i++)
	{
		const df_crash_open_file* item = (const df_crash_open_file*)df_array_at(&db->open_files, i);
		if (item->thread_id == crashed_thread)
		{
			attributed = true;
			break;
		}
	}

	size_t room = DF_CRASH_FILES_MAX_ENTRIES - db->lines_on_disk;
	const dd_string tag = df_text_of(dd_view_of(db->release_tag, sizeof db->release_tag));

	/* Nothing is allocated here: the heap may be what broke. */
	uint64_t appended[DF_CRASH_FILES_MAX_ENTRIES];
	size_t appended_count = 0;
	uint8_t* const out_buf = scratch->bytes;
	size_t out_len = 0;

	for (size_t i = 0; i < db->open_files.count && room > 0; i++)
	{
		const df_crash_open_file* item = (const df_crash_open_file*)df_array_at(&db->open_files, i);
		if (attributed && item->thread_id != crashed_thread)
		{
			continue;
		}
		if (item->path.len == 0)
		{
			continue;
		}
		const uint64_t key = df_hash_string_nocase(item->path);
		if (df_hash_get(&db->crash_files, key, NULL) || key_listed(appended, appended_count, key))
		{
			continue;
		}

		const size_t needed = tag.len + 1u + item->path.len + 1u;
		if (out_len + needed > sizeof scratch->bytes)
		{
			break;
		}

		log_file_type(df_cs("df_crash_files_flush_open"), item->path);
		memcpy(out_buf + out_len, tag.p, tag.len);
		out_len += tag.len;
		out_buf[out_len++] = '\t';
		memcpy(out_buf + out_len, item->path.p, item->path.len);
		out_len += item->path.len;
		out_buf[out_len++] = '\n';

		appended[appended_count++] = key;
		--room;
	}

	sys_mutex_unlock_exclusive(&db->mtx);

	if (out_len > 0)
	{
		const dd_string db_path = df_text_of(dd_view_of(db->path, sizeof db->path));
		if (append_to_file(db_path, (dd_string){out_buf, out_len}) != DD_OK)
		{
			df_log(df_cs("df_crash_files_flush_open"), df_cs("could not write crash files list"));
		}
	}
}

void df_crash_files_log_open(df_crash_files_db* db, uint32_t crashed_thread)
{
	LD_CHECK(db != NULL);
	if (!crash_try_lock(&db->mtx))
	{
		df_log(df_cs("df_crash_files_log_open"), df_cs("open files busy - not listed"));
		return;
	}

	for (size_t i = 0; i < db->open_files.count; i++)
	{
		const df_crash_open_file* item = (const df_crash_open_file*)df_array_at(&db->open_files, i);
		const dd_string ext = sys_path_extension(item->path);
		char msg[512];
		const int n = snprintf(msg, sizeof msg, "Open file %.*s in %.*s%s", (int)ext.len, (const char*)ext.p,
		                       (int)item->context.len, (const char*)item->context.p,
		                       item->thread_id == crashed_thread ? " (faulting thread)" : "");
		if (n > 0)
		{
			const size_t len = (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1u;
			df_log(df_cs("df_crash_files_log_open"), (dd_string){(const uint8_t*)msg, len});
		}
	}

	sys_mutex_unlock_exclusive(&db->mtx);
}

size_t df_crash_files_record_reported(df_crash_files_db* db, const df_array* files, uint32_t faulting_thread,
                                      df_crash_files_scratch* scratch)
{
	LD_CHECK(db != NULL);
	LD_CHECK(files != NULL);
	LD_CHECK(files->stride == sizeof(df_crash_reported_open_file));

	if (df_crash_files_is_full(db) || files->count == 0)
	{
		return 0;
	}

	bool attributed = false;
	for (size_t i = 0; i < files->count; i++)
	{
		const df_crash_reported_open_file* item = (const df_crash_reported_open_file*)df_array_at(files, i);
		if (item->thread_id == faulting_thread)
		{
			attributed = true;
			break;
		}
	}

	size_t room = DF_CRASH_FILES_MAX_ENTRIES - db->lines_on_disk;
	const dd_string tag = df_text_of(dd_view_of(db->release_tag, sizeof db->release_tag));
	size_t recorded = 0;

	uint8_t* const out_buf = scratch->bytes;
	size_t out_len = 0;

	for (size_t i = 0; i < files->count && room > 0; i++)
	{
		const df_crash_reported_open_file* item = (const df_crash_reported_open_file*)df_array_at(files, i);
		if (attributed && item->thread_id != faulting_thread)
		{
			continue;
		}
		if (item->path.len == 0)
		{
			continue;
		}
		const uint64_t key = df_hash_string_nocase(item->path);
		if (df_hash_get(&db->crash_files, key, NULL))
		{
			continue;
		}

		const size_t needed = tag.len + 1u + item->path.len + 1u;
		if (out_len + needed > sizeof scratch->bytes)
		{
			break;
		}

		log_file_type(df_cs("df_crash_files_record_reported"), item->path);
		memcpy(out_buf + out_len, tag.p, tag.len);
		out_len += tag.len;
		out_buf[out_len++] = '\t';
		memcpy(out_buf + out_len, item->path.p, item->path.len);
		out_len += item->path.len;
		out_buf[out_len++] = '\n';

		(void)df_hash_put(&db->crash_files, key, 1u);
		--room;
		++recorded;
	}

	if (out_len > 0)
	{
		const dd_string db_path = df_text_of(dd_view_of(db->path, sizeof db->path));
		if (append_to_file(db_path, (dd_string){out_buf, out_len}) == DD_OK)
		{
			db->lines_on_disk += recorded;
		}
		else
		{
			df_log(df_cs("df_crash_files_record_reported"), df_cs("could not write crash files list"));
		}
	}

	return recorded;
}

df_crash_files_db* df_crash_files(void)
{
	if (sys_atomic_load_u32(&g_crash_files_ready) != 0u)
	{
		return &g_crash_files_db;
	}

	sys_mutex_lock_exclusive(&g_crash_files_init_lock);
	if (sys_atomic_load_u32(&g_crash_files_ready) == 0u)
	{
		char path_buf[DF_PATH_CAP];
		const dd_string db_path = df_probe_data_file(df_cs("diffractor-files-that-crash.txt"),
		                                             dd_slice_of(path_buf, sizeof path_buf));
		char tag_buf[32];
		const dd_string tag = df_crash_files_release_tag(df_app_version_text(), dd_slice_of(tag_buf, sizeof tag_buf));
		crash_files_db_init(&g_crash_files_db, db_path, tag, true, df_alloc_process());
		sys_atomic_store_u32(&g_crash_files_ready, 1u);
	}
	sys_mutex_unlock_exclusive(&g_crash_files_init_lock);
	return &g_crash_files_db;
}

void df_crash_files_shutdown(void)
{
	sys_mutex_lock_exclusive(&g_crash_files_init_lock);
	if (sys_atomic_load_u32(&g_crash_files_ready) != 0u)
	{
		sys_atomic_store_u32(&g_crash_files_ready, 0u);
		df_crash_files_db_free(&g_crash_files_db);
	}
	sys_mutex_unlock_exclusive(&g_crash_files_init_lock);
}

/* The crash handler's way in: the list as made, held against shutdown, or null - never made here, since a crash before
   it is made has nothing open to record. Released by crash_files_end. */
static df_crash_files_db* crash_files_begin(void)
{
	if (sys_atomic_load_u32(&g_crash_files_ready) == 0u || !crash_try_lock(&g_crash_files_init_lock))
	{
		return NULL;
	}
	if (sys_atomic_load_u32(&g_crash_files_ready) == 0u)
	{
		sys_mutex_unlock_exclusive(&g_crash_files_init_lock);
		return NULL;
	}
	return &g_crash_files_db;
}

static void crash_files_end(void)
{
	sys_mutex_unlock_exclusive(&g_crash_files_init_lock);
}

void df_flush_open_files_to_crash_files_list(uint32_t crashed_thread)
{
	df_crash_files_db* db = crash_files_begin();
	if (db != NULL)
	{
		// The outer lock owns this scratch even after the database mutex is released for the append.
		static df_crash_files_scratch scratch;
		df_crash_files_flush_open(db, crashed_thread, &scratch);
		crash_files_end();
	}
}

void df_log_open_files_to_crash_files_list(uint32_t crashed_thread)
{
	df_crash_files_db* db = crash_files_begin();
	if (db != NULL)
	{
		df_crash_files_log_open(db, crashed_thread);
		crash_files_end();
	}
}
