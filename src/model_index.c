// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: File indexing engine. Scans folders, extracts metadata, keeps the in-memory item
// collection and answers queries over it - from the search index (model_search_index.c) where it is
// current, scanning only folders changed since it was read - and reads that index on its own queue.
// Duplicate prediction and presence live in model_index_duplicates.c; the summary and its
// vocabulary in model_index_summary.c; folder scans, saves and visible thumbnail planning in
// model_index_scan.c.

#include "model_index.h"
#include "model_index_internal.h"

#include "app.h"
#include "app_perf.h"
#include "app_settings.h"
#include "app_util.h"
#include "files.h"
#include "metadata.h"
#include "model.h"
#include "model_db.h"
#include "model_explore.h"
#include "model_faces_book.h"
#include "model_faces_search.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_search_index.h"
#include "platform_media_shell.h"
#include "util_crash_files_db.h"
#include "util_text.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"

#include <math.h>
#include <stdio.h>

enum
{
	DF_MAX_FOLDERS_TO_INDEX = 100000,
	DF_MAX_SEARCH_INDEX_BYTES = 1u << 30,
	DF_MIN_SEARCH_INDEX_BYTES_PER_DOC = 48,
	DF_SEARCH_INDEX_DEBOUNCE_MS = 1000,
	DF_MAX_PREDICTED_STALE_DOCS = 20000,
	DF_MAX_COUNTED_STALE_DOCS = 4096,
	DF_THUMBNAIL_MAX_BYTES = 256 * 1024
};

_Static_assert(sizeof(df_search_presence_mask) == 4, "df_search_presence_mask must be 32 bits");

static df_test_validate_snapshot_fn* g_test_after_validate_folder_snapshot = NULL;
static void* g_test_after_validate_folder_snapshot_ctx = NULL;
static df_offline_predicate_fn* g_test_offline_predicate = NULL;
static void* g_test_offline_predicate_ctx = NULL;
static df_cancel g_index_worker_cancel = {0};

void df_index_set_test_after_validate_folder_snapshot(df_test_validate_snapshot_fn* fn, void* ctx)
{
	g_test_after_validate_folder_snapshot = fn;
	g_test_after_validate_folder_snapshot_ctx = ctx;
}

void df_test_set_offline_predicate(df_offline_predicate_fn* fn, void* ctx)
{
	g_test_offline_predicate = fn;
	g_test_offline_predicate_ctx = ctx;
}

uint32_t df_make_index_update_token_for_worker_tests(void)
{
	return df_cancel_begin(&g_index_worker_cancel);
}

uint32_t df_make_scan_uncached_token_for_index_workers(void)
{
	return df_cancel_current(&g_index_worker_cancel);
}

const df_cancel* df_index_worker_cancel_for_tests(void)
{
	return &g_index_worker_cancel;
}

static bool text_istarts_with(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && df_text_ieq(dd_string_make(text.p, prefix.len), prefix);
}

/* ---- Small helpers ------------------------------------------------------------------------------------------- */

bool df_scan_storage_probe_seek_free(dd_string folder)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_storage st;
	memset(&st, 0, sizeof st);
	const dd_status err = sys_storage_of(folder, &scratch, &st, NULL);
	dd_arena_free(&scratch);
	if (err != DD_OK)
	{
		return false;
	}
	return st.seek_free;
}

dd_string df_index_combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}
	if (folder.len == 0)
	{
		return df_text_copy(out, name);
	}
	const uint8_t last = folder.p[folder.len - 1];
	const bool has_sep = (last == '\\' || last == '/');
	const size_t needed = folder.len + (has_sep ? 0u : 1u) + name.len + 1u;
	if (needed > out.len)
	{
		out.p[0] = '\0';
		return df_string_empty();
	}
	memcpy(out.p, folder.p, folder.len);
	size_t pos = folder.len;
	if (!has_sep)
	{
		out.p[pos++] = df_path_separator();
	}
	if (name.len > 0)
	{
		memcpy(out.p + pos, name.p, name.len);
		pos += name.len;
	}
	out.p[pos] = '\0';
	return dd_string_make(out.p, pos);
}

static dd_string combine_interned(dd_string folder, dd_string name)
{
	char buf[DF_PATH_CAP];
	const dd_string combined = df_index_combine_path(folder, name, dd_slice_of(buf, sizeof buf));
	return df_intern(combined);
}

static bool folder_contains_path(dd_string root, dd_string path)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 2048);
	bool contains = false;
	const dd_status st = sys_path_contains(root, path, &scratch, &contains);
	dd_arena_free(&scratch);
	return st == DD_OK && contains;
}

static dd_string path_stem(dd_string name)
{
	const dd_string ext = sys_path_extension(name);
	if (ext.len == 0 || ext.len > name.len)
	{
		return name;
	}
	return dd_string_make(name.p, name.len - ext.len);
}

dd_string df_index_combine_interned(dd_string folder, dd_string name)
{
	return combine_interned(folder, name);
}

bool df_index_folder_contains_path(dd_string root, dd_string path)
{
	return folder_contains_path(root, path);
}

dd_string df_index_path_stem(dd_string name)
{
	return path_stem(name);
}

bool df_picture_hashes_from_db(df_phash_rotations rotations, df_phash_rotations* out)
{
	if (rotations.h[0] == 0)
	{
		return false;
	}
	if (rotations.h[0] == DF_PHASH_DECLINED)
	{
		*out = rotations;
		return true;
	}
	for (size_t i = 0; i < 4; ++i)
	{
		if (!df_phash_is_usable(rotations.h[i]))
		{
			return false;
		}
	}
	*out = rotations;
	return true;
}

/* ---- df_db_write_batch -------------------------------------------------------------------------------------- */

void df_db_write_batch_init(df_db_write_batch* batch, df_index_state* index)
{
	batch->index = index;
	df_array_init(&batch->writes, sizeof(df_item_db_write));
}

void df_db_write_batch_add(df_db_write_batch* batch, df_item_db_write* write)
{
	df_item_db_write* slot = (df_item_db_write*)df_array_push(&batch->writes);
	if (slot != NULL)
	{
		*slot = *write;
		df_item_db_write_init(write, df_string_empty());
	}
	else
	{
		df_item_db_write_free(write);
	}
	if (batch->writes.count >= DF_DB_WRITE_BATCH_MAX_PENDING)
	{
		df_db_write_batch_flush(batch);
	}
}

void df_db_write_batch_flush(df_db_write_batch* batch)
{
	if (batch->writes.count == 0)
	{
		return;
	}
	df_index_state_enqueue_db_writes(batch->index, &batch->writes);
	df_array_clear(&batch->writes);
}

void df_db_write_batch_free(df_db_write_batch* batch)
{
	df_db_write_batch_flush(batch);
	df_array_free(&batch->writes);
}

/* ---- df_key_val ---------------------------------------------------------------------------------------------- */

int32_t df_key_val_cmp(const df_key_val* a, const df_key_val* b)
{
	const int32_t f = txt_icmp(a->key, b->key);
	return f == 0 ? txt_icmp(a->val, b->val) : f;
}

bool df_key_val_eq(const df_key_val* a, const df_key_val* b)
{
	return df_key_val_cmp(a, b) == 0;
}

uint64_t df_key_val_hash(const df_key_val* r)
{
	df_hash_gen h;
	df_hash_gen_init(&h);
	df_hash_gen_str(&h, r->key);
	df_hash_gen_str(&h, r->val);
	return (uint64_t)df_hash_gen_result(&h);
}

/* ---- df_folder_set ------------------------------------------------------------------------------------------- */

static void folder_set_release(df_shared* s)
{
	df_folder_set* set = (df_folder_set*)s;
	df_array_free(&set->folders);
	df_hash_free(&set->by_key);
}

df_folder_set* df_folder_set_make(dd_view_string folders)
{
	df_folder_set* set = (df_folder_set*)df_shared_alloc(sizeof(df_folder_set), DF_SHARED_FOLDER_SET,
	                                                     folder_set_release);
	if (set == NULL)
	{
		return NULL;
	}
	df_array_init(&set->folders, sizeof(dd_string));
	df_hash_init(&set->by_key);

	for (size_t i = 0; i < folders.len; ++i)
	{
		const dd_string f = df_intern(folders.p[i]);
		const uint64_t k = df_item_key(f);
		if (!df_hash_get(&set->by_key, k, NULL))
		{
			const size_t idx = set->folders.count;
			dd_string* dst = (dd_string*)df_array_push(&set->folders);
			if (dst != NULL)
			{
				*dst = f;
				(void)df_hash_put(&set->by_key, k, (uint64_t)idx);
			}
		}
	}
	return set;
}

const df_folder_set* df_folder_set_retain(const df_folder_set* s)
{
	return (const df_folder_set*)df_shared_retain(s != NULL ? &s->shared : NULL);
}

void df_folder_set_release(const df_folder_set* s)
{
	df_shared_release(s != NULL ? &s->shared : NULL);
}

bool df_folder_set_contains(const df_folder_set* s, dd_string folder)
{
	if (s == NULL || folder.len == 0)
	{
		return false;
	}
	return df_hash_get(&s->by_key, df_item_key(folder), NULL);
}

/* ---- df_index_items (chunked folder table) ------------------------------------------------------------------- */

void df_index_folder_pair_array_free(df_array* pairs)
{
	for (size_t i = 0; i < pairs->count; ++i)
	{
		df_index_folder_pair* p = (df_index_folder_pair*)df_array_at(pairs, i);
		df_index_folder_release(p->folder);
	}
	df_array_free(pairs);
}

static df_index_folder_entry* index_items_entry_at(const df_index_items* items, size_t idx)
{
	const size_t chunk_idx = idx / DF_INDEX_FOLDER_CHUNK_CAP;
	const size_t slot_idx = idx % DF_INDEX_FOLDER_CHUNK_CAP;
	df_index_folder_chunk* const* chunk_ptr = (df_index_folder_chunk* const*)df_array_at(&items->chunks, chunk_idx);
	return &(*chunk_ptr)->entries[slot_idx];
}

static df_index_folder_entry* index_items_alloc_entry(df_index_items* items, dd_string folder_path, uint64_t key)
{
	size_t idx = 0;
	if (items->free_indices.count > 0)
	{
		const uint64_t* last = (const uint64_t*)df_array_last(&items->free_indices);
		idx = (size_t)*last;
		df_array_remove(&items->free_indices, items->free_indices.count - 1);
	}
	else
	{
		idx = items->next_index;
		const size_t chunk_idx = idx / DF_INDEX_FOLDER_CHUNK_CAP;
		if (chunk_idx >= items->chunks.count)
		{
			df_index_folder_chunk* chunk = (df_index_folder_chunk*)dd_alloc(df_alloc(), sizeof(df_index_folder_chunk));
			if (chunk == NULL)
			{
				return NULL;
			}
			memset(chunk, 0, sizeof *chunk);
			df_index_folder_chunk** slot = (df_index_folder_chunk**)df_array_push(&items->chunks);
			if (slot == NULL)
			{
				dd_free(df_alloc(), chunk, sizeof(df_index_folder_chunk));
				return NULL;
			}
			*slot = chunk;
		}
		items->next_index++;
	}

	if (df_hash_put(&items->by_key, key, (uint64_t)idx) != DD_OK)
	{
		return NULL;
	}

	df_index_folder_entry* entry = index_items_entry_at(items, idx);
	entry->path = df_intern(folder_path);
	entry->slot.p = 0;
	entry->occupied = true;
	items->count++;
	return entry;
}

void df_index_items_init(df_index_items* items)
{
	memset(items, 0, sizeof *items);
	df_hash_init(&items->by_key);
	df_array_init(&items->chunks, sizeof(df_index_folder_chunk*));
	df_array_init(&items->free_indices, sizeof(uint64_t));
}

void df_index_items_clear(df_index_items* items)
{
	sys_mutex_lock_exclusive(&items->rw);
	size_t cursor = 0;
	uint64_t key = 0;
	uint64_t idx = 0;
	while (df_hash_next(&items->by_key, &cursor, &key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		df_shared_slot_store(&entry->slot, NULL);
		entry->occupied = false;
	}
	df_hash_clear(&items->by_key);
	df_array_clear(&items->free_indices);
	items->next_index = 0;
	items->count = 0;
	sys_mutex_unlock_exclusive(&items->rw);
}

void df_index_items_free(df_index_items* items)
{
	df_index_items_clear(items);
	for (size_t i = 0; i < items->chunks.count; ++i)
	{
		df_index_folder_chunk** chunk_ptr = (df_index_folder_chunk**)df_array_at(&items->chunks, i);
		dd_free(df_alloc(), *chunk_ptr, sizeof(df_index_folder_chunk));
	}
	df_array_free(&items->chunks);
	df_array_free(&items->free_indices);
	df_hash_free(&items->by_key);
}

df_index_folder_snapshot df_index_items_find_snapshot(df_index_items* items, dd_string folder)
{
	df_index_folder_snapshot snap = {NULL, 0};
	if (folder.len == 0)
	{
		return snap;
	}
	const uint64_t key = df_item_key(folder);
	sys_mutex_lock_shared(&items->rw);
	uint64_t idx = 0;
	if (df_hash_get(&items->by_key, key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		snap.folder = (const df_index_folder*)df_shared_slot_load(&entry->slot);
		if (snap.folder != NULL)
		{
			snap.content_revision = snap.folder->content_revision;
		}
	}
	sys_mutex_unlock_shared(&items->rw);
	return snap;
}

const df_index_folder* df_index_items_find(df_index_items* items, dd_string folder)
{
	return df_index_items_find_snapshot(items, folder).folder;
}

static void index_items_publish(df_index_items* items, df_index_folder_entry* entry, df_index_folder* folder,
                                bool searchable)
{
	if (folder != NULL && searchable)
	{
		folder->search_revision = ++items->last_search_revision;
		LD_CHECK(folder->search_revision != 0);
	}
	df_shared_slot_store(&entry->slot, folder != NULL ? &folder->shared : NULL);
}

void df_index_items_replace(df_index_items* items, dd_string folder_path, df_index_folder* i)
{
	const uint64_t key = df_item_key(folder_path);
	sys_mutex_lock_exclusive(&items->rw);
	uint64_t idx = 0;
	df_index_folder_entry* entry = NULL;
	if (df_hash_get(&items->by_key, key, &idx))
	{
		entry = index_items_entry_at(items, (size_t)idx);
	}
	else
	{
		entry = index_items_alloc_entry(items, folder_path, key);
	}
	if (entry != NULL)
	{
		index_items_publish(items, entry, i, true);
	}
	sys_mutex_unlock_exclusive(&items->rw);
}

const df_index_folder* df_index_items_replace_if(df_index_items* items, dd_string folder_path,
                                                 const df_index_folder* expected, uint64_t expected_content_revision,
                                                 df_index_folder* i)
{
	const uint64_t key = df_item_key(folder_path);
	const df_index_folder* result = NULL;

	sys_mutex_lock_exclusive(&items->rw);
	uint64_t idx = 0;
	if (df_hash_get(&items->by_key, key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		const df_index_folder* cur = (const df_index_folder*)df_shared_slot_load(&entry->slot);
		if (cur != expected || (cur != NULL && cur->content_revision != expected_content_revision))
		{
			result = cur;
		}
		else
		{
			index_items_publish(items, entry, i, true);
			df_index_folder_release(cur);
			result = df_index_folder_retain(i);
		}
	}
	else if (expected == NULL)
	{
		df_index_folder_entry* entry = index_items_alloc_entry(items, folder_path, key);
		if (entry != NULL)
		{
			index_items_publish(items, entry, i, true);
			result = df_index_folder_retain(i);
		}
	}
	sys_mutex_unlock_exclusive(&items->rw);
	return result;
}

static void folder_recompute_presence_summary(df_index_folder* folder)
{
	df_search_presence_mask mask = 0;
	for (size_t i = 0; i < folder->file_count; ++i)
	{
		mask |= folder->files[i].search_presence;
	}
	folder->search_presence_summary = mask;
}

void df_index_folder_recompute_presence_summary(df_index_folder* folder)
{
	folder_recompute_presence_summary(folder);
}

bool df_index_items_update_folder(df_index_items* items, dd_string folder_path, df_index_folder_update_fn* fn,
                                  void* ctx, bool searchable)
{
	const uint64_t key = df_item_key(folder_path);
	bool updated = false;

	sys_mutex_lock_exclusive(&items->rw);
	uint64_t idx = 0;
	if (df_hash_get(&items->by_key, key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		const df_index_folder* cur = (const df_index_folder*)df_shared_slot_load(&entry->slot);
		if (cur != NULL)
		{
			df_index_folder* clone = df_index_folder_clone(cur, cur->file_count, cur->child_count);
			if (clone != NULL)
			{
				if (fn(ctx, clone))
				{
					clone->content_revision = cur->content_revision + 1;
					folder_recompute_presence_summary(clone);
					index_items_publish(items, entry, clone, searchable);
					updated = true;
				}
				df_index_folder_release(clone);
			}
			df_index_folder_release(cur);
		}
	}
	sys_mutex_unlock_exclusive(&items->rw);
	return updated;
}

typedef struct file_update_ctx
{
	dd_string name;
	df_index_file_update_fn* fn;
	void* user_ctx;
} file_update_ctx;

static bool file_update_trampoline(void* ctx, df_index_folder* clone)
{
	const file_update_ctx* fu = (const file_update_ctx*)ctx;
	const size_t idx = df_index_folder_file_index(clone, fu->name);
	if (idx == SIZE_MAX)
	{
		return false;
	}
	df_index_file* files = df_index_folder_files_to_fill(clone);
	return fu->fn(fu->user_ctx, clone, &files[idx]);
}

bool df_index_items_update_file(df_index_items* items, dd_string path, df_index_file_update_fn* fn, void* ctx,
                                bool searchable)
{
	file_update_ctx fu;
	fu.name = sys_path_file_name(path);
	fu.fn = fn;
	fu.user_ctx = ctx;
	return df_index_items_update_folder(items, sys_path_folder(path), file_update_trampoline, &fu, searchable);
}

const df_index_folder* df_index_items_find_or_create(df_index_items* items, dd_string folder_path,
                                                     df_index_folder* candidate)
{
	const uint64_t key = df_item_key(folder_path);
	const df_index_folder* result = NULL;

	sys_mutex_lock_shared(&items->rw);
	uint64_t idx = 0;
	if (df_hash_get(&items->by_key, key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		result = (const df_index_folder*)df_shared_slot_load(&entry->slot);
	}
	sys_mutex_unlock_shared(&items->rw);

	if (result != NULL)
	{
		return result;
	}

	sys_mutex_lock_exclusive(&items->rw);
	if (df_hash_get(&items->by_key, key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		result = (const df_index_folder*)df_shared_slot_load(&entry->slot);
	}
	else
	{
		df_index_folder_entry* entry = index_items_alloc_entry(items, folder_path, key);
		if (entry != NULL)
		{
			index_items_publish(items, entry, candidate, true);
			result = df_index_folder_retain(candidate);
		}
	}
	sys_mutex_unlock_exclusive(&items->rw);
	return result;
}

void df_index_items_erase(df_index_items* items, dd_view_string folders)
{
	if (folders.len == 0)
	{
		return;
	}

	df_array to_remove;
	df_array_init(&to_remove, sizeof(uint64_t));

	sys_mutex_lock_exclusive(&items->rw);
	size_t cursor = 0;
	uint64_t key = 0;
	uint64_t idx = 0;
	while (df_hash_next(&items->by_key, &cursor, &key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		bool match = false;
		for (size_t i = 0; i < folders.len; ++i)
		{
			if (folder_contains_path(folders.p[i], entry->path))
			{
				match = true;
				break;
			}
		}
		if (match)
		{
			uint64_t* k = (uint64_t*)df_array_push(&to_remove);
			if (k != NULL)
			{
				*k = key;
			}
		}
	}

	for (size_t i = 0; i < to_remove.count; ++i)
	{
		const uint64_t k = *(const uint64_t*)df_array_at(&to_remove, i);
		if (df_hash_get(&items->by_key, k, &idx))
		{
			df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
			df_shared_slot_store(&entry->slot, NULL);
			entry->occupied = false;
			uint64_t* recycled = (uint64_t*)df_array_push(&items->free_indices);
			if (recycled != NULL)
			{
				*recycled = idx;
			}
			(void)df_hash_remove(&items->by_key, k);
			if (items->count > 0)
			{
				items->count--;
			}
		}
	}
	sys_mutex_unlock_exclusive(&items->rw);
	df_array_free(&to_remove);
}

dd_status df_index_items_all_folders(df_index_items* items, df_array* out_pairs)
{
	sys_mutex_lock_shared(&items->rw);
	const dd_status st = df_array_reserve(out_pairs, out_pairs->count + items->count);
	if (st != DD_OK)
	{
		sys_mutex_unlock_shared(&items->rw);
		return st;
	}

	size_t cursor = 0;
	uint64_t key = 0;
	uint64_t idx = 0;
	while (df_hash_next(&items->by_key, &cursor, &key, &idx))
	{
		df_index_folder_entry* entry = index_items_entry_at(items, (size_t)idx);
		const df_index_folder* f = (const df_index_folder*)df_shared_slot_load(&entry->slot);
		if (f != NULL)
		{
			df_index_folder_pair* pair = (df_index_folder_pair*)df_array_push(out_pairs);
			if (pair == NULL)
			{
				df_index_folder_release(f);
				sys_mutex_unlock_shared(&items->rw);
				return DD_NO_MEMORY;
			}
			pair->path = entry->path;
			pair->folder = f;
		}
	}
	sys_mutex_unlock_shared(&items->rw);
	return DD_OK;
}

void df_word_prefix_range(dd_view_string sorted_terms, dd_string query, size_t* out_lo, size_t* out_hi)
{
	if (query.len == 0)
	{
		*out_lo = 0;
		*out_hi = sorted_terms.len;
		return;
	}

	size_t lo = 0;
	size_t hi = sorted_terms.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (txt_icmp(sorted_terms.p[mid], query) < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}

	size_t end = lo;
	while (end < sorted_terms.len && text_istarts_with(sorted_terms.p[end], query))
	{
		end++;
	}

	*out_lo = lo;
	*out_hi = end;
}

/* ---- Query resolution and iteration -------------------------------------------------------------------------- */

static void load_related_index_facts(df_related_info* r, const df_index_file* found)
{
	r->name = found->name;
	r->size = found->size;
	r->file_created = found->file_created;
	r->ft = found->ft;
	r->crc32c = found->crc32c;
	r->group = found->duplicates.group;
	r->exact_group = found->exact_duplicate_group;
	r->duplicate_grade = found->duplicates.grade;
	r->duplicate_crowded = found->duplicates.same_picture_crowded != 0;

	if (found->has_phash)
	{
		r->phash = found->phash;
	}

	if (found->has_metadata)
	{
		const df_item_metadata* md = &found->metadata;
		r->gps = md->coordinate;
		r->metadata_created = df_item_metadata_created(md);
		r->dimensions = df_item_metadata_dimensions(md);
		r->album = md->album;
		r->album_artist = md->album_artist;
		r->show = md->show;
		r->season = md->season;
		r->episode = md->episode;
		r->disk = md->disk;
		r->track = md->track;
	}
}

static const df_search* resolve_related(const df_search* search, df_index_state* state, df_search* storage)
{
	if (!df_search_has_related(search))
	{
		return search;
	}

	const dd_string path = search->related.path;
	df_index_file found;
	const bool has_found = df_index_state_find_item(state, path, &found);

	if (search->related.is_loaded)
	{
		if (!has_found || found.ft == NULL)
		{
			return search;
		}

		df_related_info r = search->related;
		load_related_index_facts(&r, &found);
		*storage = *search;
		df_search_set_related(storage, &r);
		return storage;
	}

	df_related_info r;
	memset(&r, 0, sizeof r);
	r.gps = df_gps_empty();
	r.path = path;

	if (has_found && found.ft != NULL)
	{
		load_related_index_facts(&r, &found);
	}
	else
	{
		r.name = df_intern(sys_path_file_name(path));
		r.ft = df_files_file_type_from_name(path);
	}

	r.is_loaded = true;
	*storage = *search;
	df_search_set_related(storage, &r);
	return storage;
}

static void resolve_copy_groups(df_search_matcher* matcher, const df_search* search, df_index_items* index)
{
	for (size_t i = 0; i < search->term_count; ++i)
	{
		const df_search_term* term = &search->terms[i];
		if (term->type != DF_SEARCH_TERM_DUPLICATE || term->text.len == 0)
		{
			continue;
		}

		const dd_string root = term->text;
		df_array all_folders;
		df_array_init(&all_folders, sizeof(df_index_folder_pair));
		if (df_index_items_all_folders(index, &all_folders) == DD_OK)
		{
			df_array groups;
			df_array_init(&groups, sizeof(uint32_t));
			df_hash seen;
			df_hash_init(&seen);

			for (size_t fi = 0; fi < all_folders.count; ++fi)
			{
				const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&all_folders, fi);
				if (pair->folder == NULL || !pair->folder->is_in_collection || !folder_contains_path(root, pair->path))
				{
					continue;
				}
				for (size_t j = 0; j < pair->folder->file_count; ++j)
				{
					const df_duplicate_info dups = pair->folder->files[j].duplicates;
					if (dups.group != 0 && dups.count > 1)
					{
						const uint64_t gk = (uint64_t)dups.group;
						if (!df_hash_get(&seen, gk, NULL))
						{
							(void)df_hash_put(&seen, gk, 1);
							uint32_t* slot = (uint32_t*)df_array_push(&groups);
							if (slot != NULL)
							{
								*slot = dups.group;
							}
						}
					}
				}
			}

			dd_view_u32 view = {(const uint32_t*)groups.p, groups.count};
			(void)df_search_matcher_copy_groups(matcher, term->text, view);
			df_hash_free(&seen);
			df_array_free(&groups);
		}
		df_index_folder_pair_array_free(&all_folders);
	}
}

typedef struct df_iterate_sink
{
	bool lists_folders;
	void* ctx;
	void (*match_item)(void* ctx, dd_string id, const df_index_file* file, const df_search_result* match);
	void (*match_folder)(void* ctx, dd_string folder_path, const df_index_folder* folder);
	void (*match_doc)(void* ctx, const struct df_search_index* index, uint32_t doc, df_search_matcher* matcher);
} df_iterate_sink;

typedef struct df_related_payload
{
	df_index_file file;
	df_search_result match;
} df_related_payload;

typedef struct df_related_drain_ctx
{
	const df_iterate_sink* sink;
	const df_array* payloads; /* df_related_payload */
} df_related_drain_ctx;

static void related_drain_cb(void* ctx, dd_string path, uint64_t value)
{
	const df_related_drain_ctx* dc = (const df_related_drain_ctx*)ctx;
	const df_related_payload* p = (const df_related_payload*)df_array_at(dc->payloads, (size_t)value);
	dc->sink->match_item(dc->sink->ctx, path, &p->file, &p->match);
}

typedef struct df_doc_match_ctx
{
	const df_iterate_sink* sink;
	const struct df_search_index* snapshot;
	df_search_matcher* matcher;
} df_doc_match_ctx;

static void doc_match_cb(void* ctx, uint32_t doc)
{
	const df_doc_match_ctx* dc = (const df_doc_match_ctx*)ctx;
	dc->sink->match_doc(dc->sink->ctx, dc->snapshot, doc, dc->matcher);
}

static void iterate_items(const df_search* search_in, const df_iterate_sink* sink, df_index_state* state,
                          const df_cancel* cancel, uint32_t cancel_gen, df_index_items* index,
                          bool refresh_from_file_system, bool show_sidecars, df_index_search_context* context)
{
	const df_search* search = search_in;
	df_search* resolved_related = NULL;
	const dd_allocator* alloc = df_alloc();
	if (df_search_has_related(search_in))
	{
		resolved_related = dd_alloc(alloc, sizeof *resolved_related);
		if (resolved_related == NULL)
		{
			df_log(df_cs("index"), df_cs("Could not allocate a workspace to resolve the related search"));
			return;
		}
		search = resolve_related(search_in, state, resolved_related);
	}

	const int64_t now = sys_utc_now();
	const txt_date now_date = {(uint64_t)now};
	const uint32_t now_days = txt_date_to_days(now_date);
	const df_roster* roster = df_face_book_people(&state->faces->book);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, search, now_days, state->locations, roster);
	df_roster_release(roster);
	resolve_copy_groups(&matcher, search, index);

	const bool has_selector = search->selector_count > 0;
	const bool has_related = df_search_has_related(search);
	const bool selectors_can_overlap = search->selector_count > 1;

	df_related_collector related_slots;
	df_related_collector_init(&related_slots);
	df_array related_payloads;
	df_array_init(&related_payloads, sizeof(df_related_payload));

	df_hash emitted;
	df_hash_init(&emitted);
	df_hash emitted_folders;
	df_hash_init(&emitted_folders);

	if (has_selector)
	{
		for (size_t si = 0; si < search->selector_count; ++si)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}

			const df_item_selector* selector = &search->selectors[si];
			const bool recursive = selector->recursive;
			const dd_string wildcard = selector->wildcard;
			const bool has_wildcard = df_item_selector_has_wildcard(selector);

			df_array folders;
			df_array_init(&folders, sizeof(dd_string));
			dd_string* first = (dd_string*)df_array_push(&folders);
			if (first != NULL)
			{
				*first = selector->folder;
			}
			df_hash folders_scanned;
			df_hash_init(&folders_scanned);

			while (folders.count > 0)
			{
				if (df_cancelled(cancel, cancel_gen))
				{
					break;
				}

				const dd_string current_folder = *(const dd_string*)df_array_last(&folders);
				df_array_remove(&folders, folders.count - 1);

				if (df_search_matcher_leaves_out_tree(&matcher, current_folder))
				{
					continue;
				}

				const uint64_t folder_key = df_item_key(current_folder);
				if (df_hash_get(&folders_scanned, folder_key, NULL))
				{
					continue;
				}
				(void)df_hash_put(&folders_scanned, folder_key, 1);

				const df_validate_folder_result found_node = df_index_state_validate_folder(state, current_folder,
				                                                                            refresh_from_file_system,
				                                                                            now);

				if (found_node.folder != NULL)
				{
					const df_index_folder* f = found_node.folder;
					for (size_t ci = 0; ci < f->child_count; ++ci)
					{
						if (df_cancelled(cancel, cancel_gen))
						{
							break;
						}

						const dd_string child_name = f->children[ci];
						const dd_string child_path = combine_interned(current_folder, child_name);
						const df_index_folder* child_entry = df_index_items_find(index, child_path);

						if (child_entry != NULL && child_entry->is_excluded)
						{
							df_index_folder_release(child_entry);
							continue;
						}

						if (recursive && (child_entry == NULL || child_entry->can_recurse))
						{
							dd_string* pushed = (dd_string*)df_array_push(&folders);
							if (pushed != NULL)
							{
								*pushed = child_path;
							}
						}

						if (!has_wildcard || txt_wildcard_icmp(child_name, wildcard))
						{
							const df_search_result folder_match = df_search_matcher_match_folder(&matcher, child_path,
							                                                                     child_name);
							if ((!recursive && !matcher.has_terms) || df_search_result_is_match(&folder_match))
							{
								const uint64_t ck = df_item_key(child_path);
								if (!selectors_can_overlap || !df_hash_get(&emitted_folders, ck, NULL))
								{
									if (selectors_can_overlap)
									{
										(void)df_hash_put(&emitted_folders, ck, 1);
									}
									sink->match_folder(sink->ctx, child_path, child_entry);
								}
							}
						}

						df_index_folder_release(child_entry);
					}

					if (matcher.need_metadata)
					{
						for (size_t fi = 0; fi < f->file_count; ++fi)
						{
							if (df_cancelled(cancel, cancel_gen))
							{
								break;
							}
							const dd_string fpath = combine_interned(current_folder, f->files[fi].name);
							df_index_state_scan_item(state, f, fpath, false, false, false, false, 0, false,
							                         f->files[fi].ft, false, true, true, NULL, 0);
						}
						const df_index_folder* refreshed = df_index_items_find(index, current_folder);
						if (refreshed != NULL)
						{
							df_index_folder_release(f);
							f = refreshed;
						}
					}

					if (df_search_matcher_can_contain(&matcher, f->search_presence_summary))
					{
						for (size_t fi = 0; fi < f->file_count; ++fi)
						{
							if (df_cancelled(cancel, cancel_gen))
							{
								break;
							}
							const df_index_file* file = &f->files[fi];
							if (!has_wildcard || txt_wildcard_icmp(file->name, wildcard))
							{
								if ((file->flags & DF_INDEX_ITEM_IS_SIDECAR) == 0 || show_sidecars)
								{
									const dd_string id = combine_interned(current_folder, file->name);
									const df_search_result match = df_search_matcher_match_item(&matcher, id, file);
									if (df_search_result_is_match(&match))
									{
										const uint64_t ik = df_item_key(id);
										if (!selectors_can_overlap || !df_hash_get(&emitted, ik, NULL))
										{
											if (selectors_can_overlap)
											{
												(void)df_hash_put(&emitted, ik, 1);
											}
											if (has_related)
											{
												const size_t pidx = related_payloads.count;
												df_related_payload* pl = (df_related_payload*)df_array_push(
													&related_payloads);
												if (pl != NULL)
												{
													pl->file = *file;
													pl->match = match;
													df_related_match rm = {df_related_axis_of(match.type),
													                       match.distance};
													(void)df_related_collector_offer(&related_slots, rm, id,
													                                 (uint64_t)pidx);
												}
											}
											else
											{
												sink->match_item(sink->ctx, id, file, &match);
											}
										}
									}
								}
							}
						}
					}

					df_index_folder_release(f);
				}
			}

			df_hash_free(&folders_scanned);
			df_array_free(&folders);
		}
	}
	else
	{
		df_array listed;
		df_array_init(&listed, sizeof(df_index_folder_pair));
		const df_array* folders = NULL;
		if (context != NULL)
		{
			folders = &context->folders;
		}
		else
		{
			(void)df_index_items_all_folders(index, &listed);
			folders = &listed;
		}

		struct df_search_index_evaluator* evaluator = (context != NULL && context->has_evaluator && !has_related)
		                                                  ? context->evaluator
		                                                  : NULL;

		if (evaluator != NULL)
		{
			const df_search_index_view* view = df_search_index_evaluator_view(evaluator);
			const dd_view_u32 unclean = df_search_index_view_unclean_folders(view);
			for (size_t ui = 0; ui < unclean.len; ++ui)
			{
				if (df_cancelled(cancel, cancel_gen))
				{
					break;
				}
				const df_index_folder_pair* fn = (const df_index_folder_pair*)df_array_at(folders, unclean.p[ui]);
				if (fn->folder == NULL || !fn->folder->is_in_collection)
				{
					continue;
				}
				df_query_perf()->index_scanned_folders++;

				if (!has_related && !matcher.can_match_folder &&
				    !df_search_matcher_can_contain(&matcher, fn->folder->search_presence_summary))
				{
					continue;
				}
				if (df_search_matcher_leaves_out_tree(&matcher, fn->path))
				{
					continue;
				}

				for (size_t fi = 0; fi < fn->folder->file_count; ++fi)
				{
					if (df_cancelled(cancel, cancel_gen))
					{
						break;
					}
					const df_index_file* file = &fn->folder->files[fi];
					if ((file->flags & DF_INDEX_ITEM_IS_SIDECAR) == 0 || show_sidecars)
					{
						const dd_string path = combine_interned(fn->path, file->name);
						const df_search_result match = df_search_matcher_match_item(&matcher, path, file);
						if (df_search_result_is_match(&match))
						{
							if (has_related)
							{
								const size_t pidx = related_payloads.count;
								df_related_payload* pl = (df_related_payload*)df_array_push(&related_payloads);
								if (pl != NULL)
								{
									pl->file = *file;
									pl->match = match;
									df_related_match rm = {df_related_axis_of(match.type), match.distance};
									(void)df_related_collector_offer(&related_slots, rm, path, (uint64_t)pidx);
								}
							}
							else
							{
								sink->match_item(sink->ctx, path, file, &match);
							}
						}
					}
				}
			}
		}

		if (evaluator == NULL || sink->lists_folders)
		{
			for (size_t i = 0; i < folders->count; ++i)
			{
				if (df_cancelled(cancel, cancel_gen))
				{
					break;
				}
				const df_index_folder_pair* fn = (const df_index_folder_pair*)df_array_at(folders, i);
				if (fn->folder == NULL || !fn->folder->is_in_collection)
				{
					continue;
				}

				if (evaluator == NULL)
				{
					const bool skip = !has_related && !matcher.can_match_folder &&
					                  !df_search_matcher_can_contain(&matcher, fn->folder->search_presence_summary);
					if (!skip && !df_search_matcher_leaves_out_tree(&matcher, fn->path))
					{
						for (size_t fi = 0; fi < fn->folder->file_count; ++fi)
						{
							if (df_cancelled(cancel, cancel_gen))
							{
								break;
							}
							const df_index_file* file = &fn->folder->files[fi];
							if ((file->flags & DF_INDEX_ITEM_IS_SIDECAR) == 0 || show_sidecars)
							{
								const dd_string path = combine_interned(fn->path, file->name);
								const df_search_result match = df_search_matcher_match_item(&matcher, path, file);
								if (df_search_result_is_match(&match))
								{
									if (has_related)
									{
										const size_t pidx = related_payloads.count;
										df_related_payload* pl = (df_related_payload*)df_array_push(&related_payloads);
										if (pl != NULL)
										{
											pl->file = *file;
											pl->match = match;
											df_related_match rm = {df_related_axis_of(match.type), match.distance};
											(void)df_related_collector_offer(&related_slots, rm, path, (uint64_t)pidx);
										}
									}
									else
									{
										sink->match_item(sink->ctx, path, file, &match);
									}
								}
							}
						}
					}
				}

				if (sink->lists_folders)
				{
					const df_search_result fm = df_search_matcher_match_folder(&matcher, fn->path,
					                                                           sys_path_file_name(fn->path));
					if (df_search_result_is_match(&fm))
					{
						sink->match_folder(sink->ctx, fn->path, fn->folder);
					}
				}
			}
		}

		if (evaluator != NULL && matcher.has_terms && !df_cancelled(cancel, cancel_gen))
		{
			df_query_perf()->index_answers++;
			df_doc_set docs;
			df_doc_set_init(&docs);
			if (df_search_index_evaluator_evaluate(evaluator, &matcher, cancel, cancel_gen, &docs) == DD_OK &&
			    !df_cancelled(cancel, cancel_gen))
			{
				df_doc_match_ctx dc;
				dc.sink = sink;
				dc.snapshot = df_search_index_evaluator_index(evaluator);
				dc.matcher = &matcher;
				df_doc_set_for_each(&docs, doc_match_cb, &dc, UINT32_MAX);
			}
			df_doc_set_free(&docs);
		}

		df_index_folder_pair_array_free(&listed);
	}

	if (has_related && !df_cancelled(cancel, cancel_gen))
	{
		df_related_drain_ctx dc;
		dc.sink = sink;
		dc.payloads = &related_payloads;
		(void)df_related_collector_drain(&related_slots, related_drain_cb, &dc);
	}

	df_hash_free(&emitted_folders);
	df_hash_free(&emitted);
	df_array_free(&related_payloads);
	df_related_collector_free(&related_slots);
	df_search_matcher_free(&matcher);
	if (resolved_related != NULL)
	{
		dd_free(alloc, resolved_related, sizeof *resolved_related);
	}
}

/* ---- Iterate sinks ------------------------------------------------------------------------------------------- */

void df_query_item_array_free(df_array* items)
{
	for (size_t i = 0; i < items->count; ++i)
	{
		df_query_item* qi = (df_query_item*)df_array_at(items, i);
		df_index_folder_release(qi->folder);
	}
	df_array_free(items);
}

static void query_sink_match_item(void* ctx, dd_string id, const df_index_file* file, const df_search_result* match)
{
	df_array* results = (df_array*)ctx;
	df_query_item* qi = (df_query_item*)df_array_push(results);
	if (qi != NULL)
	{
		memset(qi, 0, sizeof *qi);
		qi->kind = DF_QUERY_ITEM_FILE;
		qi->path = id;
		qi->file = *file;
		qi->match = *match;
	}
}

static void query_sink_match_folder(void* ctx, dd_string folder_path, const df_index_folder* folder)
{
	df_array* results = (df_array*)ctx;
	df_query_item* qi = (df_query_item*)df_array_push(results);
	if (qi != NULL)
	{
		memset(qi, 0, sizeof *qi);
		qi->kind = DF_QUERY_ITEM_FOLDER;
		qi->folder_path = folder_path;
		qi->folder = df_index_folder_retain(folder);
	}
}

static void query_sink_match_doc(void* ctx, const struct df_search_index* index, uint32_t doc,
                                 df_search_matcher* matcher)
{
	df_array* results = (df_array*)ctx;
	const df_index_file* file = df_search_index_file(index, doc);
	const dd_string folder_path = df_search_index_folders(index).p[df_search_index_doc_folder(index, doc)].path;
	const df_search_result match = matcher->search.term_count == 1
	                                   ? df_search_matcher_match_term_md(matcher, folder_path, file,
	                                                                     df_search_index_metadata(index, doc),
	                                                                     &matcher->search.terms[0])
	                                   : df_search_result_make(DF_SEARCH_RESULT_MATCH_MULTIPLE, DF_PROP_NONE,
	                                                           df_string_empty());

	LD_CHECK(df_search_result_is_match(&match));
	if (df_search_result_is_match(&match))
	{
		df_query_item* qi = (df_query_item*)df_array_push(results);
		if (qi != NULL)
		{
			memset(qi, 0, sizeof *qi);
			qi->kind = DF_QUERY_ITEM_FILE;
			qi->path = combine_interned(folder_path, file->name);
			qi->file = *file;
			qi->match = match;
		}
	}
}

static void count_sink_match_item(void* ctx, dd_string id, const df_index_file* file, const df_search_result* match)
{
	(void)match;
	df_file_group_histogram* h = (df_file_group_histogram*)ctx;
	df_file_group_histogram_record_file(h, file, id,
	                                    df_thumbnail_representative_rank(file,
	                                                                     file->has_metadata ? &file->metadata : NULL));
}

static void noop_match_folder(void* ctx, dd_string folder_path, const df_index_folder* folder)
{
	(void)ctx;
	(void)folder_path;
	(void)folder;
}

static void count_sink_match_doc(void* ctx, const struct df_search_index* index, uint32_t doc,
                                 df_search_matcher* matcher)
{
	(void)matcher;
	df_file_group_histogram* h = (df_file_group_histogram*)ctx;
	const df_index_file* file = df_search_index_file(index, doc);
	const df_item_metadata* md = df_search_index_metadata(index, doc);
	char buf[DF_PATH_CAP];
	const dd_string path = df_search_index_path(index, doc, dd_slice_of(buf, sizeof buf));
	df_file_group_histogram_record_file(h, file, df_intern(path), df_thumbnail_representative_rank(file, md));
}

static void tally_sink_match_item(void* ctx, dd_string id, const df_index_file* file, const df_search_result* match)
{
	(void)id;
	(void)match;
	df_file_group_histogram* h = (df_file_group_histogram*)ctx;
	df_file_group_histogram_record_file(h, file, df_string_empty(), 0);
}

static void tally_sink_match_doc(void* ctx, const struct df_search_index* index, uint32_t doc,
                                 df_search_matcher* matcher)
{
	(void)matcher;
	df_file_group_histogram* h = (df_file_group_histogram*)ctx;
	df_file_group_histogram_record_file(h, df_search_index_file(index, doc), df_string_empty(), 0);
}

typedef struct df_years_sink_ctx
{
	df_array years; /* int32_t */
	df_hash seen;
} df_years_sink_ctx;

static void years_sink_add(df_years_sink_ctx* yc, const df_index_file* file, const df_item_metadata* md)
{
	const df_date_term_keys keys = df_date_term_keys_of(DF_DATE_PARTS_ORIGINAL, file, md);
	if (df_date_is_valid(keys.original))
	{
		const txt_date d = {(uint64_t)keys.original};
		const txt_day day = txt_date_to_day(d);
		const uint64_t yk = (uint64_t)(uint32_t)day.year + UINT64_C(1);
		if (!df_hash_get(&yc->seen, yk, NULL))
		{
			(void)df_hash_put(&yc->seen, yk, 1);
			int32_t* slot = (int32_t*)df_array_push(&yc->years);
			if (slot != NULL)
			{
				*slot = day.year;
			}
		}
	}
}

static void years_sink_match_item(void* ctx, dd_string id, const df_index_file* file, const df_search_result* match)
{
	(void)id;
	(void)match;
	df_years_sink_ctx* yc = (df_years_sink_ctx*)ctx;
	years_sink_add(yc, file, file->has_metadata ? &file->metadata : NULL);
}

static void years_sink_match_doc(void* ctx, const struct df_search_index* index, uint32_t doc,
                                 df_search_matcher* matcher)
{
	(void)matcher;
	df_years_sink_ctx* yc = (df_years_sink_ctx*)ctx;
	years_sink_add(yc, df_search_index_file(index, doc), df_search_index_metadata(index, doc));
}

static int32_t cmp_i32(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const int32_t va = *(const int32_t*)a;
	const int32_t vb = *(const int32_t*)b;
	return va < vb ? -1 : (va > vb ? 1 : 0);
}

typedef struct df_paths_sink_ctx
{
	df_array paths; /* dd_string (interned) */
	df_hash seen;
} df_paths_sink_ctx;

static void paths_sink_add(df_paths_sink_ctx* pc, dd_string path)
{
	const uint64_t k = df_item_key(path);
	if (!df_hash_get(&pc->seen, k, NULL))
	{
		(void)df_hash_put(&pc->seen, k, 1);
		dd_string* slot = (dd_string*)df_array_push(&pc->paths);
		if (slot != NULL)
		{
			*slot = path;
		}
	}
}

static void paths_sink_match_item(void* ctx, dd_string id, const df_index_file* file, const df_search_result* match)
{
	(void)file;
	(void)match;
	paths_sink_add((df_paths_sink_ctx*)ctx, id);
}

static void paths_sink_match_doc(void* ctx, const struct df_search_index* index, uint32_t doc,
                                 df_search_matcher* matcher)
{
	(void)matcher;
	char buf[DF_PATH_CAP];
	const dd_string path = df_search_index_path(index, doc, dd_slice_of(buf, sizeof buf));
	paths_sink_add((df_paths_sink_ctx*)ctx, df_intern(path));
}

/* ---- Public query methods on df_index_state ------------------------------------------------------------------ */

void df_index_state_query_items(df_index_state* self, const df_search* search, df_query_items_callback_fn* callback,
                                void* ctx, const df_cancel* cancel, uint32_t cancel_gen, df_search_execution execution)
{
	sys_atomic_add_u32(&self->searching, 1);
	df_index_state_invalidate_view(self, DF_VIEW_INVALID_VIEW_LAYOUT);

	const bool has_selector = search->selector_count > 0;
	df_array results;
	df_array_init(&results, sizeof(df_query_item));

	df_query_perf()->queries++;
	const uint64_t t0 = sys_monotonic_ns();

	df_index_search_context context;
	bool use_context = false;
	if (!has_selector && !df_search_has_related(search))
	{
		df_index_state_make_search_context(self, execution, &context);
		use_context = true;
	}

	df_iterate_sink sink;
	sink.lists_folders = true;
	sink.ctx = &results;
	sink.match_item = query_sink_match_item;
	sink.match_folder = query_sink_match_folder;
	sink.match_doc = query_sink_match_doc;

	iterate_items(search, &sink, self, cancel, cancel_gen, &self->items, true, df_search_has_related(search),
	              use_context ? &context : NULL);

	if (use_context)
	{
		df_index_search_context_free(&context);
	}

	const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / 1000u;
	df_query_perf()->query_us += elapsed_us;
	df_perf_max_u32(&df_query_perf()->query_max_us, (uint32_t)(elapsed_us > UINT32_MAX ? UINT32_MAX : elapsed_us));
	df_query_perf()->query_items += results.count;

	if (df_search_has_related(search))
	{
		const dd_string id = search->related.path;
		const df_index_folder* folder = df_index_items_find(&self->items, sys_path_folder(id));
		const bool in_col = (folder != NULL && folder->is_in_collection);
		df_index_folder_release(folder);

		if (!in_col)
		{
			df_query_item* qi = (df_query_item*)df_array_push(&results);
			if (qi != NULL)
			{
				memset(qi, 0, sizeof *qi);
				qi->kind = DF_QUERY_ITEM_EXISTING;
				qi->path = id;
				qi->match = df_search_result_make(DF_SEARCH_RESULT_SIMILAR, DF_PROP_NONE, df_string_empty());
				qi->match.distance = -1;
			}
		}
	}

	sys_atomic_add_u32(&self->searching, UINT32_MAX);
	callback(ctx, &results, !df_cancelled(cancel, cancel_gen));
	df_query_item_array_free(&results);
}

static void populate_df_item_from_file(df_item* item, uint64_t key, const df_index_folder* folder,
                                       const df_index_file* file, const df_item* existing)
{
	/* A listing record of another kind under the same key is stale (a folder replaced by a file of its name), and
	   is not carried into a file's record. */
	if (existing != NULL && !df_item_is_folder(existing))
	{
		*item = *existing;
	}
	else
	{
		df_item_init_blank(item, key);
	}

	if (folder != NULL)
	{
		/* The update a scan applies to a live record, so the snapshot agrees with the record it will replace. */
		(void)df_item_update(item, folder, file);
		item->key = key;
	}
	else
	{
		item->file = file;
		item->name = file->name;
		item->ft = file->ft != NULL ? file->ft : df_files_file_type_from_name(file->name);
		if (item->ft == NULL)
		{
			item->ft = &df_file_type_other;
		}
		item->size = file->size;
		item->file_created = file->file_created;
		item->modified = file->file_modified;
		item->media_created = df_index_file_created(file);
		item->crc32c = file->crc32c;
		item->duplicates = file->duplicates;
		item->online_status = (uint8_t)df_index_file_calc_online_status(file);
		if ((file->flags & DF_INDEX_ITEM_IS_READ_ONLY) != 0)
		{
			item->flags |= DF_ITEM_READ_ONLY;
		}
		else
		{
			item->flags &= ~(uint32_t)DF_ITEM_READ_ONLY;
		}
		item->flags &= ~(uint32_t)DF_ITEM_IN_COLLECTION;
		if (file->has_metadata)
		{
			item->rating = (int32_t)file->metadata.rating;
			item->duration_ms = (int64_t)file->metadata.duration * 1000;
			if ((item->flags & DF_ITEM_MEDIA_POSITION_CHANGED) == 0)
			{
				item->media_position = file->metadata.media_position;
			}
			item->title = df_library_caption(&file->metadata);
			if (file->metadata.width > 0 && file->metadata.height > 0)
			{
				item->width = file->metadata.width;
				item->height = file->metadata.height;
				item->orientation = (uint8_t)file->metadata.orientation;
				item->flags |= DF_ITEM_LAYOUT_ASPECT_KNOWN;
			}
		}
	}
	item->folder = df_index_folder_retain(folder);
}

dd_status df_index_state_materialize_query_items(df_index_state* self, const df_array* query_items,
                                                 const df_listing* existing, df_item_set* out_set)
{
	LD_CHECK(df_is_ui_thread());
	df_query_perf()->materializations++;
	df_query_perf()->materialize_items += query_items->count;
	const uint64_t t0 = sys_monotonic_ns();

	for (size_t i = 0; i < query_items->count; ++i)
	{
		const df_query_item* qi = (const df_query_item*)df_array_at(query_items, i);
		df_item item;
		memset(&item, 0, sizeof item);

		if (qi->kind == DF_QUERY_ITEM_FILE)
		{
			const uint64_t key = df_item_key(qi->path);
			const df_item* prev = existing != NULL ? df_listing_find(existing, key) : NULL;
			const df_index_folder* folder = df_index_items_find(&self->items, sys_path_folder(qi->path));
			const df_index_file* file_ptr = folder != NULL
			                                    ? df_index_folder_find_file(folder, sys_path_file_name(qi->path))
			                                    : NULL;
			const df_index_folder* use_folder = folder;
			const df_index_file* use_file = file_ptr;
			df_index_folder* detached = NULL;
			if (file_ptr == NULL)
			{
				detached = df_index_folder_make(1, 0);
				if (detached != NULL)
				{
					detached->path = df_intern(sys_path_folder(qi->path));
					detached->name = df_intern(sys_path_file_name(detached->path));
					df_index_folder_files_to_fill(detached)[0] = qi->file;
					use_folder = detached;
					use_file = &detached->files[0];
				}
			}
			populate_df_item_from_file(&item, key, use_folder, use_file != NULL ? use_file : &qi->file, prev);
			if (use_file == NULL)
			{
				item.file = NULL;
			}
			df_item_refresh_layout_dims(&item, NULL, NULL);
			df_index_folder_release(detached);
			df_index_folder_release(folder);
			const dd_status st = df_item_set_add(out_set, &item);
			df_index_folder_release(item.folder);
			if (st != DD_OK)
			{
				return st;
			}
		}
		else if (qi->kind == DF_QUERY_ITEM_FOLDER)
		{
			const uint64_t key = df_item_key(qi->folder_path);
			const df_item* prev = existing != NULL ? df_listing_find(existing, key) : NULL;
			if (prev != NULL && df_item_is_folder(prev))
			{
				item = *prev;
				item.folder = df_index_folder_retain(qi->folder != NULL ? qi->folder : prev->folder);
			}
			else
			{
				/* A folder the index has not yet listed still needs a block to name its path, as a file's detached
				   record does. */
				df_index_folder* detached = NULL;
				const df_index_folder* use_folder = qi->folder;
				if (use_folder == NULL)
				{
					detached = df_index_folder_make(0, 0);
					if (detached != NULL)
					{
						detached->path = df_intern(qi->folder_path);
						detached->name = df_intern(sys_path_file_name(qi->folder_path));
						use_folder = detached;
					}
				}
				df_item_init_blank(&item, key);
				item.thumbnail_state = 0;
				item.online_status = DF_ITEM_ONLINE_STATUS_DISK;
				item.folder = df_index_folder_retain(use_folder);
				df_index_folder_release(detached);
				item.name = sys_path_file_name(qi->folder_path);
				item.ft = &df_file_type_folder;
				item.flags = DF_ITEM_FOLDER;
				if (qi->folder != NULL)
				{
					item.file_created = qi->folder->created;
					item.modified = qi->folder->modified;
					item.media_created = df_item_calc_media_created(&item);
					if (qi->folder->is_read_only)
					{
						item.flags |= DF_ITEM_READ_ONLY;
					}
					if (qi->folder->is_in_collection)
					{
						item.flags |= DF_ITEM_IN_COLLECTION;
					}
				}
			}
			const dd_status st = df_item_set_add(out_set, &item);
			df_index_folder_release(item.folder);
			if (st != DD_OK)
			{
				return st;
			}
		}
		else
		{
			const uint64_t key = df_item_key(qi->path);
			const df_item* prev = existing != NULL ? df_listing_find(existing, key) : NULL;
			if (prev != NULL)
			{
				const dd_status st = df_item_set_add(out_set, prev);
				if (st != DD_OK)
				{
					return st;
				}
			}
		}
	}

	const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / 1000u;
	df_query_perf()->materialize_us += elapsed_us;
	df_perf_max_u32(&df_query_perf()->materialize_max_us,
	                (uint32_t)(elapsed_us > UINT32_MAX ? UINT32_MAX : elapsed_us));
	return DD_OK;
}

df_file_group_histogram df_index_state_count_matches(df_index_state* self, const df_search* search,
                                                     const df_cancel* cancel, uint32_t cancel_gen,
                                                     df_search_execution execution)
{
	df_file_group_histogram summary;
	memset(&summary, 0, sizeof summary);

	if (df_index_state_is_collection_search(self, search))
	{
		const uint64_t t0 = sys_monotonic_ns();
		df_query_perf()->counts++;

		df_index_search_context context;
		bool use_context = false;
		if (!df_search_has_selector(search) && !df_search_has_related(search))
		{
			df_index_state_make_search_context(self, execution, &context);
			use_context = true;
		}

		df_iterate_sink sink;
		sink.lists_folders = false;
		sink.ctx = &summary;
		sink.match_item = count_sink_match_item;
		sink.match_folder = noop_match_folder;
		sink.match_doc = count_sink_match_doc;

		iterate_items(search, &sink, self, cancel, cancel_gen, &self->items, false, df_search_has_related(search),
		              use_context ? &context : NULL);

		if (use_context)
		{
			df_index_search_context_free(&context);
		}

		const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / 1000u;
		df_query_perf()->count_us += elapsed_us;
		self->stats.count_matches_ms = (int32_t)(elapsed_us / 1000u);
	}

	return summary;
}

dd_status df_index_state_years_of_matches(df_index_state* self, const df_search* search, const df_cancel* cancel,
                                          uint32_t cancel_gen, df_array* out_years)
{
	df_years_sink_ctx yc;
	df_array_init(&yc.years, sizeof(int32_t));
	df_hash_init(&yc.seen);

	if (df_index_state_is_collection_search(self, search))
	{
		df_index_search_context context;
		bool use_context = false;
		if (!df_search_has_selector(search) && !df_search_has_related(search))
		{
			df_index_state_make_search_context(self, DF_SEARCH_EXECUTION_AUTOMATIC, &context);
			use_context = true;
		}

		df_iterate_sink sink;
		sink.lists_folders = false;
		sink.ctx = &yc;
		sink.match_item = years_sink_match_item;
		sink.match_folder = noop_match_folder;
		sink.match_doc = years_sink_match_doc;

		iterate_items(search, &sink, self, cancel, cancel_gen, &self->items, false, df_search_has_related(search),
		              use_context ? &context : NULL);

		if (use_context)
		{
			df_index_search_context_free(&context);
		}
	}

	dd_status st = DD_OK;
	if (!df_cancelled(cancel, cancel_gen))
	{
		(void)df_array_sort(&yc.years, cmp_i32, NULL);
		st = df_array_copy(out_years, &yc.years);
	}

	df_hash_free(&yc.seen);
	df_array_free(&yc.years);
	return st;
}

dd_status df_index_state_paths_of_matches(df_index_state* self, const df_search* search, const df_cancel* cancel,
                                          uint32_t cancel_gen, df_array* out_paths)
{
	df_paths_sink_ctx pc;
	df_array_init(&pc.paths, sizeof(dd_string));
	df_hash_init(&pc.seen);

	if (df_index_state_is_collection_search(self, search))
	{
		df_index_search_context context;
		bool use_context = false;
		if (!df_search_has_selector(search) && !df_search_has_related(search))
		{
			df_index_state_make_search_context(self, DF_SEARCH_EXECUTION_AUTOMATIC, &context);
			use_context = true;
		}

		df_iterate_sink sink;
		sink.lists_folders = false;
		sink.ctx = &pc;
		sink.match_item = paths_sink_match_item;
		sink.match_folder = noop_match_folder;
		sink.match_doc = paths_sink_match_doc;

		iterate_items(search, &sink, self, cancel, cancel_gen, &self->items, false, df_search_has_related(search),
		              use_context ? &context : NULL);

		if (use_context)
		{
			df_index_search_context_free(&context);
		}
	}

	const dd_status st = df_array_copy(out_paths, &pc.paths);
	df_hash_free(&pc.seen);
	df_array_free(&pc.paths);
	return st;
}

typedef struct df_chosen_face
{
	df_explore_face face;
	double rank;
	bool used;
} df_chosen_face;

static void record_chosen_face(df_array* list, int32_t year, df_explore_face face, double rank, bool tie_by_path)
{
	for (size_t i = 0; i < list->count; ++i)
	{
		df_chosen_face* cf = (df_chosen_face*)df_array_at(list, i);
		if (cf->face.year == year)
		{
			if (rank > cf->rank || (tie_by_path && rank == cf->rank && txt_icmp(face.path, cf->face.path) < 0))
			{
				cf->face = face;
				cf->rank = rank;
			}
			return;
		}
	}
	df_chosen_face* added = (df_chosen_face*)df_array_push(list);
	if (added != NULL)
	{
		added->face = face;
		added->rank = rank;
		added->used = true;
	}
}

static bool has_chosen_face_for_year(const df_array* list, int32_t year)
{
	for (size_t i = 0; i < list->count; ++i)
	{
		const df_chosen_face* cf = (const df_chosen_face*)df_array_at(list, i);
		if (cf->face.year == year)
		{
			return true;
		}
	}
	return false;
}

static int32_t cmp_chosen_face_year(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_chosen_face* ca = (const df_chosen_face*)a;
	const df_chosen_face* cb = (const df_chosen_face*)b;
	return ca->face.year < cb->face.year ? -1 : (ca->face.year > cb->face.year ? 1 : 0);
}

static const df_face_person* find_overview_person(const df_overview* o, dd_string name)
{
	for (size_t i = 0; i < o->people.count; ++i)
	{
		const df_face_person* p = (const df_face_person*)df_array_at(&o->people, i);
		if (df_text_ieq(p->name, name))
		{
			return p;
		}
	}
	return NULL;
}

typedef struct df_held_names
{
	uint32_t day;
	df_array names; /* dd_string */
} df_held_names;

static void collect_explore_person_paths(df_index_state* self, dd_string person, const df_cancel* cancel,
                                         uint32_t cancel_gen, df_array* theirs_paths, df_array* listed_paths)
{
	const df_search s_theirs = df_explore_person_search(person, false);
	const df_search s_listed = df_explore_person_search(person, true);
	df_array_init(theirs_paths, sizeof(dd_string));
	df_array_init(listed_paths, sizeof(dd_string));
	(void)df_index_state_paths_of_matches(self, &s_theirs, cancel, cancel_gen, theirs_paths);
	(void)df_index_state_paths_of_matches(self, &s_listed, cancel, cancel_gen, listed_paths);
}

void df_index_state_scope_explore_request(df_index_state* self, struct df_explore_request* request,
                                          const df_cancel* cancel, uint32_t cancel_gen)
{
	const dd_string person = request->person;
	if (person.len == 0)
	{
		return;
	}

	df_array theirs_paths;
	df_array listed_paths;
	collect_explore_person_paths(self, person, cancel, cancel_gen, &theirs_paths, &listed_paths);

	if (df_cancelled(cancel, cancel_gen))
	{
		df_array_free(&theirs_paths);
		df_array_free(&listed_paths);
		return;
	}

	df_hash theirs_set;
	df_hash_init(&theirs_set);
	for (size_t i = 0; i < theirs_paths.count; ++i)
	{
		const dd_string p = *(const dd_string*)df_array_at(&theirs_paths, i);
		(void)df_hash_put(&theirs_set, df_item_key(p), 1);
	}

	df_hash listed_set;
	df_hash_init(&listed_set);
	for (size_t i = 0; i < listed_paths.count; ++i)
	{
		const dd_string p = *(const dd_string*)df_array_at(&listed_paths, i);
		(void)df_hash_put(&listed_set, df_item_key(p), 1);
	}

	df_hash their_days;
	df_hash_init(&their_days);
	for (size_t i = 0; i < request->samples.count; ++i)
	{
		df_explore_sample* sample = (df_explore_sample*)df_array_at(&request->samples, i);
		const uint64_t pk = df_item_key(sample->path);
		if (df_hash_get(&theirs_set, pk, NULL))
		{
			sample->scope = DF_EXPLORE_SCOPE_THEIRS;
			if (sample->day != 0)
			{
				(void)df_hash_put(&their_days, pk, (uint64_t)sample->day);
			}
		}
		else if (df_hash_get(&listed_set, pk, NULL))
		{
			sample->scope = DF_EXPLORE_SCOPE_SUGGESTED;
		}
		else
		{
			sample->scope = DF_EXPLORE_SCOPE_OTHER;
		}
	}

	const df_overview* overview = df_faces_active_overview();
	const df_face_store* store = overview != NULL ? overview->store : NULL;
	const df_roster* roster = df_face_book_people(&self->faces->book);
	const df_face_person* found = overview != NULL ? find_overview_person(overview, person) : NULL;

	if (found != NULL)
	{
		request->suggested_faces = (uint32_t)found->suggested.count;
	}

	df_array faces_by_year;
	df_array_init(&faces_by_year, sizeof(df_chosen_face));

	if (found != NULL && store != NULL)
	{
		const size_t confirmed_count = found->confirmed.count;
		const size_t face_count = df_face_store_face_count(store);
		for (size_t mi = 0; mi < confirmed_count; ++mi)
		{
			const uint32_t face_idx = ((const df_person_member*)df_array_at(&found->confirmed, mi))->face;
			if (face_idx >= face_count)
			{
				continue;
			}
			const df_face_entry* entry = df_face_store_entry(store, face_idx);
			const df_picture_run* run = df_face_store_run_of_face(store, face_idx);
			if (entry == NULL || run == NULL)
			{
				continue;
			}
			const dd_string run_path = run->path;
			uint64_t day_val = 0;
			if (!df_hash_get(&their_days, df_item_key(run_path), &day_val))
			{
				continue;
			}
			const int32_t year = df_explore_date((uint32_t)day_val).year;
			const bool is_video = run->video;
			const bool is_good = df_face_entry_is_good(entry);
			const double rank = (is_good ? 2.0 : 0.0) + (is_video ? 0.0 : 1.0);

			df_explore_face ef;
			memset(&ef, 0, sizeof ef);
			ef.year = year;
			ef.path = run_path;
			ef.area = df_face_entry_bounds(entry);
			ef.has_frame_ms = is_video;
			ef.frame_ms = is_video ? entry->time_ms : 0;
			record_chosen_face(&faces_by_year, year, ef, rank, false);
		}
	}

	df_array held; /* df_held_names */
	df_array_init(&held, sizeof(df_held_names));
	df_array regions_by_year;
	df_array_init(&regions_by_year, sizeof(df_chosen_face));

	for (size_t si = 0; si < request->samples.count; ++si)
	{
		const df_explore_sample* sample = (const df_explore_sample*)df_array_at(&request->samples, si);
		if (sample->scope != DF_EXPLORE_SCOPE_THEIRS)
		{
			continue;
		}
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}

		const dd_string path = sample->path;
		df_index_file file;
		const bool has_file = df_index_state_find_item(self, path, &file);

		df_held_names* hn = (df_held_names*)df_array_push(&held);
		if (hn != NULL)
		{
			hn->day = sample->day;
			df_array_init(&hn->names, sizeof(dd_string));
		}

		if (has_file && file.has_metadata && file.metadata.people.len > 0 && hn != NULL)
		{
			dd_string stack_parts[64];
			dd_string* heap_parts = NULL;
			dd_string* parts = stack_parts;
			size_t count = 0;
			dd_status st = txt_str_split(file.metadata.people, true, txt_str_is_separator,
			                             dd_slice_string_make(stack_parts, 64), &count);
			if (st == DD_TOO_SMALL && count > 0)
			{
				heap_parts = (dd_string*)dd_alloc(df_alloc(), count * sizeof(dd_string));
				if (heap_parts != NULL)
				{
					parts = heap_parts;
					st = txt_str_split(file.metadata.people, true, txt_str_is_separator,
					                   dd_slice_string_make(heap_parts, count), &count);
				}
			}
			if (st == DD_OK)
			{
				for (size_t pi = 0; pi < count; ++pi)
				{
					const dd_string part = txt_str_trim(parts[pi]);
					if (part.len > 0 && (overview == NULL || !df_overview_file_name_contradicted(overview, path, part)))
					{
						const dd_string cname = roster != NULL ? df_roster_canonical_name(roster, part) : part;
						bool dup = false;
						for (size_t ni = 0; ni < hn->names.count; ++ni)
						{
							if (df_text_ieq(*(const dd_string*)df_array_at(&hn->names, ni), cname))
							{
								dup = true;
								break;
							}
						}
						if (!dup)
						{
							dd_string* ns = (dd_string*)df_array_push(&hn->names);
							if (ns != NULL)
							{
								*ns = df_intern(cname);
							}
						}
					}
				}
			}
			if (heap_parts != NULL)
			{
				dd_free(df_alloc(), heap_parts, count * sizeof(dd_string));
			}
		}

		if (overview != NULL && hn != NULL)
		{
			const df_array* pp = df_overview_find_picture_people(overview, path);
			if (pp != NULL)
			{
				for (size_t pi = 0; pi < pp->count; ++pi)
				{
					const df_picture_person* p = (const df_picture_person*)df_array_at(pp, pi);
					if (p->confirmed && p->person < overview->people.count)
					{
						const df_face_person* fp = (const df_face_person*)df_array_at(&overview->people, p->person);
						bool dup = false;
						for (size_t ni = 0; ni < hn->names.count; ++ni)
						{
							if (df_text_ieq(*(const dd_string*)df_array_at(&hn->names, ni), fp->name))
							{
								dup = true;
								break;
							}
						}
						if (!dup)
						{
							dd_string* ns = (dd_string*)df_array_push(&hn->names);
							if (ns != NULL)
							{
								*ns = fp->name;
							}
						}
					}
				}
			}
		}

		if (!has_file || !file.has_metadata || sample->day == 0)
		{
			continue;
		}
		const int32_t year = df_explore_date(sample->day).year;
		if (has_chosen_face_for_year(&faces_by_year, year))
		{
			continue;
		}

		df_array regions;
		df_array_init(&regions, sizeof(df_faces_named_region));
		if (df_faces_unpack_regions(file.metadata.face_regions, df_item_metadata_dimensions(&file.metadata),
		                            file.metadata.orientation, &regions) == DD_OK)
		{
			for (size_t ri = 0; ri < regions.count; ++ri)
			{
				const df_faces_named_region* reg = (const df_faces_named_region*)df_array_at(&regions, ri);
				if (!df_faces_named_region_has_area(reg))
				{
					continue;
				}
				const dd_string cname = roster != NULL ? df_roster_canonical_name(roster, reg->name) : reg->name;
				if (!df_text_ieq(cname, person))
				{
					continue;
				}
				if (overview != NULL && df_overview_file_name_contradicted(overview, path, reg->name))
				{
					continue;
				}
				const double size = reg->area.width * reg->area.height;
				df_explore_face ef;
				memset(&ef, 0, sizeof ef);
				ef.year = year;
				ef.path = path;
				ef.area = reg->area;
				record_chosen_face(&regions_by_year, year, ef, size, true);
			}
		}
		df_array_free(&regions);
	}

	if (!df_cancelled(cancel, cancel_gen))
	{
		df_array held_items;
		df_array_init(&held_items, sizeof(df_explore_held_people));
		for (size_t i = 0; i < held.count; ++i)
		{
			const df_held_names* hn = (const df_held_names*)df_array_at(&held, i);
			df_explore_held_people* hp = (df_explore_held_people*)df_array_push(&held_items);
			if (hp != NULL)
			{
				hp->day = hn->day;
				hp->people = dd_view_string_make((const dd_string*)hn->names.p, hn->names.count);
			}
		}
		const df_explore_held_people_view held_view = {(const df_explore_held_people*)held_items.p, held_items.count};
		(void)df_explore_companions(held_view, person, DF_EXPLORE_MAX_COMPANIONS, &request->companions);
		df_array_free(&held_items);
		(void)df_array_sort(&faces_by_year, cmp_chosen_face_year, NULL);
		(void)df_array_sort(&regions_by_year, cmp_chosen_face_year, NULL);
		for (size_t i = 0; i < faces_by_year.count; ++i)
		{
			const df_chosen_face* cf = (const df_chosen_face*)df_array_at(&faces_by_year, i);
			df_explore_face* dst = (df_explore_face*)df_array_push(&request->faces);
			if (dst != NULL)
			{
				*dst = cf->face;
			}
		}
		for (size_t i = 0; i < regions_by_year.count; ++i)
		{
			const df_chosen_face* cf = (const df_chosen_face*)df_array_at(&regions_by_year, i);
			df_explore_face* dst = (df_explore_face*)df_array_push(&request->faces);
			if (dst != NULL)
			{
				*dst = cf->face;
			}
		}
	}

	for (size_t i = 0; i < held.count; ++i)
	{
		df_held_names* hn = (df_held_names*)df_array_at(&held, i);
		df_array_free(&hn->names);
	}
	df_array_free(&held);
	df_array_free(&regions_by_year);
	df_array_free(&faces_by_year);
	df_roster_release(roster);
	df_overview_release(overview);
	df_hash_free(&their_days);
	df_hash_free(&listed_set);
	df_hash_free(&theirs_set);
	df_array_free(&listed_paths);
	df_array_free(&theirs_paths);
}

static dd_status make_search_index_folder_items(const df_array* folders, df_array* out)
{
	df_array_init(out, sizeof(df_search_index_folder_item));
	const dd_status st = df_array_reserve(out, folders->count);
	if (st != DD_OK)
	{
		return st;
	}

	const df_index_folder_pair* pairs = (const df_index_folder_pair*)folders->p;
	df_search_index_folder_item* items = (df_search_index_folder_item*)out->p;
	for (size_t i = 0; i < folders->count; ++i)
	{
		items[i] = (df_search_index_folder_item){pairs[i].path, pairs[i].folder};
	}
	out->count = folders->count;
	return DD_OK;
}

void df_index_state_make_search_context(df_index_state* self, df_search_execution execution,
                                        df_index_search_context* out)
{
	df_array_init(&out->folders, sizeof(df_index_folder_pair));
	out->has_evaluator = false;
	out->evaluator = NULL;

	if (df_index_items_all_folders(&self->items, &out->folders) != DD_OK)
	{
		df_log_once(df_cs("search"), df_cs("Could not collect folders for search"));
		return;
	}

	if (execution == DF_SEARCH_EXECUTION_AUTOMATIC)
	{
		const struct df_search_index* snapshot = df_index_state_search_index(self);
		if (snapshot != NULL &&
		    df_search_index_location_version(snapshot) == df_location_cache_search_names_version(self->locations))
		{
			df_array folder_items;
			if (make_search_index_folder_items(&out->folders, &folder_items) != DD_OK)
			{
				df_log_once(df_cs("search"), df_cs("Could not prepare search index folders; scanning instead"));
				df_shared_release((const df_shared*)snapshot);
				return;
			}
			const df_search_index_folder_list fview = {(const df_search_index_folder_item*)folder_items.p,
			                                           folder_items.count};
			df_search_index_evaluator* eval = (df_search_index_evaluator*)df_alloc()
			                                      ->alloc(df_alloc()->ctx, sizeof(df_search_index_evaluator));
			if (eval != NULL)
			{
				if (df_search_index_evaluator_init(eval, snapshot, fview) == DD_OK &&
				    df_search_index_evaluator_is_useful(eval))
				{
					out->evaluator = eval;
					out->has_evaluator = true;
				}
				else
				{
					df_search_index_evaluator_free(eval);
					df_alloc()->free(df_alloc()->ctx, eval, sizeof(df_search_index_evaluator));
				}
			}
			df_array_free(&folder_items);
		}
		df_shared_release((const df_shared*)snapshot);
	}
}

void df_index_search_context_free(df_index_search_context* ctx)
{
	if (ctx->has_evaluator && ctx->evaluator != NULL)
	{
		df_search_index_evaluator_free(ctx->evaluator);
		df_alloc()->free(df_alloc()->ctx, ctx->evaluator, sizeof(df_search_index_evaluator));
	}
	ctx->evaluator = NULL;
	ctx->has_evaluator = false;
	df_index_folder_pair_array_free(&ctx->folders);
}

const struct df_search_index* df_index_state_search_index(df_index_state* self)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const struct df_search_index* idx = (const struct df_search_index*)df_shared_retain(
		(const df_shared*)self->summary.search_index);
	sys_mutex_unlock_shared(&self->summary_rw);
	return idx;
}

bool df_index_state_matches_collection_search(df_index_state* self, df_search_matcher* matcher, dd_string path)
{
	const df_index_folder* folder = df_index_items_find(&self->items, sys_path_folder(path));
	if (folder == NULL || !folder->is_in_collection)
	{
		df_index_folder_release(folder);
		return false;
	}
	if (!matcher->can_match_folder && !df_search_matcher_can_contain(matcher, folder->search_presence_summary))
	{
		df_index_folder_release(folder);
		return false;
	}

	const df_index_file* found = df_index_folder_find_file(folder, sys_path_file_name(path));
	if (found == NULL || (found->flags & DF_INDEX_ITEM_IS_SIDECAR) != 0)
	{
		df_index_folder_release(folder);
		return false;
	}

	const df_search_result res = df_search_matcher_match_item(matcher, path, found);
	df_index_folder_release(folder);
	return df_search_result_is_match(&res);
}

static uint64_t search_index_stale_tolerance(uint64_t docs)
{
	return 1024u + docs / 32u;
}

static void publish_search_index(df_index_state* self, const struct df_search_index* index)
{
	const bool publishing = (index != NULL);
	const struct df_search_index* previous = NULL;

	sys_mutex_lock_exclusive(&self->summary_rw);
	previous = self->summary.search_index;
	self->summary.search_index = index;
	sys_mutex_unlock_exclusive(&self->summary_rw);

	if (publishing)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_SIDEBAR_COUNTS);
	}
	df_shared_release((const df_shared*)previous);
}

static bool search_index_cancel_probe(void* ctx)
{
	const df_index_state* self = (const df_index_state*)ctx;
	return df_app_is_closing() || sys_atomic_load_u32(&self->indexing) > 0 ||
	       sys_atomic_load_u32(&self->scanning_items) > 0;
}

void df_index_state_update_search_index(df_index_state* self)
{
	if (df_app_is_closing() || !df_index_state_is_init_complete(self))
	{
		return;
	}

	df_array folders;
	df_array_init(&folders, sizeof(df_index_folder_pair));
	if (df_index_items_all_folders(&self->items, &folders) != DD_OK)
	{
		df_log_once(df_cs("index"), df_cs("Could not collect folders for the search index"));
		df_index_folder_pair_array_free(&folders);
		return;
	}

	df_array folder_items;
	if (make_search_index_folder_items(&folders, &folder_items) != DD_OK)
	{
		df_log_once(df_cs("index"), df_cs("Could not prepare folders for the search index"));
		df_index_folder_pair_array_free(&folders);
		return;
	}
	const df_search_index_folder_list fview = {(const df_search_index_folder_item*)folder_items.p, folder_items.count};

	const struct df_search_index* current = df_index_state_search_index(self);
	if (current != NULL)
	{
		df_search_index_view view;
		const bool has_view = df_search_index_view_init(&view, current, fview) == DD_OK;
		char sig_buf[DF_SEARCH_INDEX_FORMAT_SIG_CAP];
		const txt_date now_date = {(uint64_t)sys_utc_now()};
		const bool formats_current = df_search_index_location_version(current) ==
		                                 df_location_cache_search_names_version(self->locations) &&
		                             dd_string_eq(df_search_index_format_signature(current),
		                                          df_search_index_current_format_signature(
													  dd_slice_of(sig_buf, sizeof sig_buf))) &&
		                             df_search_index_date_day(current) == txt_date_to_days(now_date);

		const bool useful = has_view && df_search_index_view_is_useful(&view);
		const uint64_t stale = has_view ? df_search_index_view_stale_doc_count(&view, current) : 0;
		const uint64_t col_docs = has_view ? df_search_index_view_collection_doc_count(&view) : 0;
		if (has_view)
		{
			df_search_index_view_free(&view);
		}
		df_shared_release((const df_shared*)current);

		if (formats_current && useful && stale <= search_index_stale_tolerance(col_docs))
		{
			df_array_free(&folder_items);
			df_index_folder_pair_array_free(&folders);
			return;
		}

		if (search_index_cancel_probe(self))
		{
			if (!useful)
			{
				publish_search_index(self, NULL);
			}
			df_array_free(&folder_items);
			df_index_folder_pair_array_free(&folders);
			return;
		}
	}
	else if (search_index_cancel_probe(self))
	{
		df_array_free(&folder_items);
		df_index_folder_pair_array_free(&folders);
		return;
	}

	size_t docs = 0;
	for (size_t i = 0; i < folders.count; ++i)
	{
		const df_index_folder_pair* p = (const df_index_folder_pair*)df_array_at(&folders, i);
		if (p->folder != NULL && p->folder->is_in_collection)
		{
			docs += p->folder->file_count;
		}
	}

	if (docs * DF_MIN_SEARCH_INDEX_BYTES_PER_DOC > DF_MAX_SEARCH_INDEX_BYTES)
	{
		publish_search_index(self, NULL);
		df_array_free(&folder_items);
		df_index_folder_pair_array_free(&folders);
		return;
	}

	const uint64_t start_ns = sys_monotonic_ns();
	const struct df_search_index* built = NULL;
	(void)df_search_index_build(fview, self->locations, ++self->search_index_generation, search_index_cancel_probe,
	                            self, &built);
	df_array_free(&folder_items);
	df_index_folder_pair_array_free(&folders);

	if (built == NULL)
	{
		return;
	}

	const size_t built_bytes = df_search_index_byte_size(built);
	if (built_bytes > DF_MAX_SEARCH_INDEX_BYTES)
	{
		df_shared_release((const df_shared*)built);
		publish_search_index(self, NULL);
		return;
	}

	const uint64_t elapsed_us = (sys_monotonic_ns() - start_ns) / 1000u;
	const uint32_t built_docs = df_search_index_doc_count(built);
	self->stats.search_index_docs = (int32_t)built_docs;
	self->stats.search_index_bytes = built_bytes;
	self->stats.search_index_build_ms = (int32_t)(elapsed_us / 1000u);
	df_index_perf()->search_index_builds++;
	df_index_perf()->search_index_build_us += elapsed_us;
	df_perf_max_u32(&df_index_perf()->search_index_build_max_us,
	                (uint32_t)(elapsed_us > UINT32_MAX ? UINT32_MAX : elapsed_us));
	df_index_perf()->search_index_docs = built_docs;
	df_index_perf()->search_index_bytes = built_bytes;

	publish_search_index(self, built);
}

typedef struct df_index_state_ptr_payload
{
	df_index_state* self;
} df_index_state_ptr_payload;

static void update_search_index_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_index_state_ptr_payload))
	{
		return;
	}
	df_index_state_ptr_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (!df_app_is_closing())
	{
		df_index_state_update_search_index(p.self);
	}
}

void df_index_state_queue_update_search_index(df_index_state* self)
{
	df_index_state_ptr_payload p = {self};
	/* plain data: a coalescing queue refuses only while closing */
	(void)df_async_post_after(DF_QUEUE_INDEX_SEARCH_SINGLE, DF_SEARCH_INDEX_DEBOUNCE_MS, update_search_index_task,
	                          DF_PAYLOAD(p));
}

/* ---- df_search_counter --------------------------------------------------------------------------------------- */

void df_search_kept_items_free(df_search_kept_items* items)
{
	if (items->docs != NULL)
	{
		df_doc_set_free(items->docs);
		df_alloc()->free(df_alloc()->ctx, items->docs, sizeof(df_doc_set));
		items->docs = NULL;
	}
	df_array_free(&items->loose);
}

void df_search_counter_init(df_search_counter* self, df_index_state* index)
{
	memset(self, 0, sizeof *self);
	self->index = index;
}

void df_search_counter_free(df_search_counter* self)
{
	if (self->has_context)
	{
		df_index_search_context_free(&self->context);
		self->has_context = false;
	}
	self->index = NULL;
}

static df_index_search_context* search_counter_context(df_search_counter* self)
{
	if (!self->has_context)
	{
		df_index_state_make_search_context(self->index, DF_SEARCH_EXECUTION_AUTOMATIC, &self->context);
		self->has_context = true;
	}
	return &self->context;
}

bool df_search_counter_is_indexed(df_search_counter* self)
{
	const df_index_search_context* ctx = search_counter_context(self);
	if (!ctx->has_evaluator || ctx->evaluator == NULL)
	{
		return false;
	}
	return df_search_index_view_stale_doc_count(df_search_index_evaluator_view(ctx->evaluator),
	                                            df_search_index_evaluator_index(ctx->evaluator)) <=
	       DF_MAX_COUNTED_STALE_DOCS;
}

df_file_group_histogram df_search_counter_count(df_search_counter* self, const df_search* search,
                                                const df_cancel* cancel, uint32_t cancel_gen)
{
	if (df_search_has_selector(search) || df_search_has_related(search))
	{
		return df_index_state_count_matches(self->index, search, cancel, cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);
	}

	df_file_group_histogram summary;
	memset(&summary, 0, sizeof summary);
	df_query_perf()->counts++;
	const uint64_t t0 = sys_monotonic_ns();

	df_iterate_sink sink;
	sink.lists_folders = false;
	sink.ctx = &summary;
	sink.match_item = count_sink_match_item;
	sink.match_folder = noop_match_folder;
	sink.match_doc = count_sink_match_doc;

	iterate_items(search, &sink, self->index, cancel, cancel_gen, &self->index->items, false, false,
	              search_counter_context(self));

	df_query_perf()->count_us += (sys_monotonic_ns() - t0) / 1000u;
	return summary;
}

bool df_search_counter_try_count_items(df_search_counter* self, const df_search* search, const df_cancel* cancel,
                                       uint32_t cancel_gen, uint64_t* out_count)
{
	if (df_search_is_empty(search) || df_search_has_related(search))
	{
		return false;
	}

	if (df_search_has_selector(search))
	{
		if (search->selector_count != 1 || search->selectors[0].recursive ||
		    !df_index_state_is_collection_search(self->index, search))
		{
			return false;
		}
		if (df_search_needs_metadata(search))
		{
			return false;
		}
		const df_index_folder* known = df_index_items_find(&self->index->items, search->selectors[0].folder);
		if (known == NULL)
		{
			return false;
		}
		df_index_folder_release(known);

		df_file_group_histogram summary;
		memset(&summary, 0, sizeof summary);
		df_iterate_sink sink;
		sink.lists_folders = false;
		sink.ctx = &summary;
		sink.match_item = tally_sink_match_item;
		sink.match_folder = noop_match_folder;
		sink.match_doc = tally_sink_match_doc;

		iterate_items(search, &sink, self->index, cancel, cancel_gen, &self->index->items, false, false, NULL);
		if (df_cancelled(cancel, cancel_gen))
		{
			return false;
		}
		*out_count = df_file_group_histogram_total_items(&summary).count;
		return true;
	}

	df_index_search_context* ctx = search_counter_context(self);
	if (!ctx->has_evaluator || ctx->evaluator == NULL)
	{
		return false;
	}
	if (df_search_index_view_stale_doc_count(df_search_index_evaluator_view(ctx->evaluator),
	                                         df_search_index_evaluator_index(ctx->evaluator)) >
	    DF_MAX_PREDICTED_STALE_DOCS)
	{
		return false;
	}

	df_file_group_histogram summary;
	memset(&summary, 0, sizeof summary);
	df_iterate_sink sink;
	sink.lists_folders = false;
	sink.ctx = &summary;
	sink.match_item = tally_sink_match_item;
	sink.match_folder = noop_match_folder;
	sink.match_doc = tally_sink_match_doc;

	iterate_items(search, &sink, self->index, cancel, cancel_gen, &self->index->items, false, false, ctx);
	if (df_cancelled(cancel, cancel_gen))
	{
		return false;
	}
	*out_count = df_file_group_histogram_total_items(&summary).count;
	return true;
}

bool df_search_counter_try_count_years(df_search_counter* self, const df_search* search, const df_cancel* cancel,
                                       uint32_t cancel_gen, uint32_t* out_years)
{
	if (df_search_is_empty(search) || df_search_has_related(search) || df_search_has_selector(search))
	{
		return false;
	}

	df_index_search_context* ctx = search_counter_context(self);
	if (!ctx->has_evaluator || ctx->evaluator == NULL)
	{
		return false;
	}
	if (df_search_index_view_stale_doc_count(df_search_index_evaluator_view(ctx->evaluator),
	                                         df_search_index_evaluator_index(ctx->evaluator)) >
	    DF_MAX_PREDICTED_STALE_DOCS)
	{
		return false;
	}

	df_years_sink_ctx yc;
	df_array_init(&yc.years, sizeof(int32_t));
	df_hash_init(&yc.seen);

	df_iterate_sink sink;
	sink.lists_folders = false;
	sink.ctx = &yc;
	sink.match_item = years_sink_match_item;
	sink.match_folder = noop_match_folder;
	sink.match_doc = years_sink_match_doc;

	iterate_items(search, &sink, self->index, cancel, cancel_gen, &self->index->items, false, false, ctx);

	const bool ok = !df_cancelled(cancel, cancel_gen);
	if (ok)
	{
		*out_years = (uint32_t)yc.years.count;
	}
	df_hash_free(&yc.seen);
	df_array_free(&yc.years);
	return ok;
}

typedef struct df_refinement_count
{
	char text[DF_LINE_CAP];
	int32_t count;
} df_refinement_count;

typedef struct df_refinement_ctx
{
	const df_search* search;
	const struct df_search_index* index;
	dd_string prefix;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_array counts; /* df_refinement_count */
	df_hash by_key;
} df_refinement_ctx;

static void refinement_add_term(df_refinement_ctx* rc, const df_search_term* t)
{
	for (size_t i = 0; i < rc->search->term_count; ++i)
	{
		const df_search_term* existing = &rc->search->terms[i];
		if (existing->type != t->type)
		{
			continue;
		}
		if (t->type == DF_SEARCH_TERM_MEDIA_TYPE)
		{
			return;
		}
		if (existing->key == t->key && (t->key != DF_PROP_TAG || df_text_ieq(existing->text, t->text)))
		{
			return;
		}
	}

	char raw_buf[DF_LINE_CAP];
	dd_string text = df_format_term(t, dd_slice_of(raw_buf, sizeof raw_buf));
	char norm_buf[DF_LINE_CAP];
	if (t->type == DF_SEARCH_TERM_VALUE && t->key != DF_PROP_TAG)
	{
		for (size_t i = 0; i + 1 < text.len; ++i)
		{
			if (text.p[i] == ':' && text.p[i + 1] == ' ')
			{
				const size_t prefix_len = i + 1;
				const size_t suffix_len = text.len - (i + 2);
				if (prefix_len + suffix_len < sizeof norm_buf)
				{
					memcpy(norm_buf, text.p, prefix_len);
					memcpy(norm_buf + prefix_len, text.p + i + 2, suffix_len);
					norm_buf[prefix_len + suffix_len] = '\0';
					text = dd_string_make((const uint8_t*)norm_buf, prefix_len + suffix_len);
				}
				break;
			}
		}
	}

	if (rc->prefix.len == 0 || text_istarts_with(text, rc->prefix) ||
	    (t->text.len > 0 && text_istarts_with(t->text, rc->prefix)))
	{
		const uint64_t k = df_hash_string_nocase(text);
		uint64_t idx = 0;
		if (df_hash_get(&rc->by_key, k, &idx))
		{
			df_refinement_count* entry = (df_refinement_count*)df_array_at(&rc->counts, (size_t)idx);
			entry->count++;
		}
		else
		{
			const size_t nidx = rc->counts.count;
			df_refinement_count* entry = (df_refinement_count*)df_array_push(&rc->counts);
			if (entry != NULL)
			{
				(void)df_text_copy(dd_slice_of(entry->text, sizeof entry->text), text);
				entry->count = 1;
				(void)df_hash_put(&rc->by_key, k, (uint64_t)nidx);
			}
		}
	}
}

static void refinement_record_doc(void* ctx, uint32_t doc)
{
	df_refinement_ctx* rc = (df_refinement_ctx*)ctx;
	if (df_cancelled(rc->cancel, rc->cancel_gen))
	{
		return;
	}

	const df_search_term_modifier positive = df_search_term_modifier_make(true);
	const df_index_file* file = df_search_index_file(rc->index, doc);
	const df_search_term media_term = df_search_term_make_media_type(file->ft->group, positive);
	refinement_add_term(rc, &media_term);

	const df_item_metadata* md = df_search_index_metadata(rc->index, doc);
	if (md != NULL)
	{
		if (md->camera_model.len > 0)
		{
			const df_search_term t = df_search_term_make_prop_text(DF_PROP_CAMERA_MODEL, md->camera_model, positive);
			refinement_add_term(rc, &t);
		}
		if (md->lens.len > 0)
		{
			const df_search_term t = df_search_term_make_prop_text(DF_PROP_LENS, md->lens, positive);
			refinement_add_term(rc, &t);
		}
		if (md->album.len > 0)
		{
			const df_search_term t = df_search_term_make_prop_text(DF_PROP_ALBUM, md->album, positive);
			refinement_add_term(rc, &t);
		}
		if (md->label.len > 0)
		{
			const df_search_term t = df_search_term_make_prop_text(DF_PROP_LABEL, md->label, positive);
			refinement_add_term(rc, &t);
		}
		if (md->rating != 0)
		{
			const df_search_term t = df_search_term_make_prop_int(DF_PROP_RATING, (int32_t)md->rating, positive);
			refinement_add_term(rc, &t);
		}
		uint32_t tags = 0;
		dd_string rest = md->tags;
		while (rest.len > 0 && tags < 8)
		{
			dd_string tag = rest;
			const uint8_t* sp = (const uint8_t*)memchr(rest.p, ' ', rest.len);
			if (sp != NULL)
			{
				tag = dd_string_make(rest.p, (size_t)(sp - rest.p));
				rest = dd_string_make(sp + 1, rest.len - (size_t)(sp + 1 - rest.p));
			}
			else
			{
				rest = df_string_empty();
			}
			tag = txt_str_trim(tag);
			if (tag.len > 0)
			{
				tags++;
				const df_search_term t = df_search_term_make_prop_text(DF_PROP_TAG, tag, positive);
				refinement_add_term(rc, &t);
			}
		}
	}
}

static int32_t cmp_refinement_count(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_refinement_count* la = (const df_refinement_count*)a;
	const df_refinement_count* rb = (const df_refinement_count*)b;
	if (la->count != rb->count)
	{
		return la->count > rb->count ? -1 : 1;
	}
	return txt_icmp(df_text_of(dd_view_of((const uint8_t*)la->text, sizeof la->text)),
	                df_text_of(dd_view_of((const uint8_t*)rb->text, sizeof rb->text)));
}

dd_status df_search_counter_refinements(df_search_counter* self, const df_search* search, dd_string prefix,
                                        const df_cancel* cancel, uint32_t cancel_gen, df_array* out_words)
{
	if (!df_search_has_terms(search) || df_search_has_related(search) || df_search_has_selector(search) ||
	    df_cancelled(cancel, cancel_gen))
	{
		return DD_OK;
	}

	for (size_t i = 0; i < search->term_count; ++i)
	{
		const df_search_term* t = &search->terms[i];
		if (t->modifiers.logical_op == DF_SEARCH_BOOL_OR || t->type == DF_SEARCH_TERM_VOLUME ||
		    t->type == DF_SEARCH_TERM_FACE || t->type == DF_SEARCH_TERM_LOCATION || t->type == DF_SEARCH_TERM_AREA ||
		    t->type == DF_SEARCH_TERM_REMOTE)
		{
			return DD_OK;
		}
	}

	df_index_search_context* ctx = search_counter_context(self);
	if (!ctx->has_evaluator || ctx->evaluator == NULL)
	{
		return DD_OK;
	}

	const struct df_search_index* index = df_search_index_evaluator_index(ctx->evaluator);
	const df_search_index_view* view = df_search_index_evaluator_view(ctx->evaluator);
	const txt_date now_date = {(uint64_t)sys_utc_now()};
	const uint32_t now_days = txt_date_to_days(now_date);
	const df_roster* roster = df_face_book_people(&self->index->faces->book);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, search, now_days, self->index->locations, roster);
	df_roster_release(roster);
	resolve_copy_groups(&matcher, search, &self->index->items);

	df_refinement_ctx rc;
	rc.search = search;
	rc.index = index;
	rc.prefix = prefix;
	rc.cancel = cancel;
	rc.cancel_gen = cancel_gen;
	df_array_init(&rc.counts, sizeof(df_refinement_count));
	df_hash_init(&rc.by_key);

	const uint32_t sample = 64;
	const uint32_t max_probes = 1024;
	const uint32_t doc_count = df_search_index_doc_count(index);

	bool all_indexed = true;
	for (size_t i = 0; i < search->term_count; ++i)
	{
		if (!df_search_index_is_indexed_term(index, &search->terms[i], false, false))
		{
			all_indexed = false;
			break;
		}
	}

	if (doc_count <= max_probes || all_indexed)
	{
		df_doc_set matches;
		df_doc_set_init(&matches);
		if (df_search_index_evaluator_evaluate(ctx->evaluator, &matcher, cancel, cancel_gen, &matches) == DD_OK &&
		    !df_cancelled(cancel, cancel_gen))
		{
			df_doc_set_for_each(&matches, refinement_record_doc, &rc, sample);
		}
		df_doc_set_free(&matches);
	}
	else
	{
		const struct df_doc_set* listed = df_search_index_listed_docs(index);
		uint32_t matched = 0;
		for (uint64_t i = 0; i < max_probes && matched < sample && !df_cancelled(cancel, cancel_gen); ++i)
		{
			const uint32_t doc = (uint32_t)(i * doc_count / max_probes);
			const uint32_t folder = df_search_index_doc_folder(index, doc);
			if (df_search_index_view_is_clean_entry(view, folder) && df_doc_set_test(listed, doc))
			{
				const df_search_result mr = df_search_matcher_match_all_terms_md(
					&matcher, df_search_index_folders(index).p[folder].path, df_search_index_file(index, doc),
					df_search_index_metadata(index, doc));
				if (df_search_result_is_match(&mr))
				{
					refinement_record_doc(&rc, doc);
					matched++;
				}
			}
		}
	}

	(void)df_array_sort(&rc.counts, cmp_refinement_count, NULL);
	const size_t limit = rc.counts.count > 12 ? 12 : rc.counts.count;
	for (size_t i = 0; i < limit; ++i)
	{
		const df_refinement_count* c = (const df_refinement_count*)df_array_at(&rc.counts, i);
		df_auto_complete_word* w = (df_auto_complete_word*)df_array_push(out_words);
		if (w != NULL)
		{
			memset(w, 0, sizeof *w);
			(void)df_text_copy(dd_slice_of(w->text, sizeof w->text),
			                   df_text_of(dd_view_of((const uint8_t*)c->text, sizeof c->text)));
			w->occurrences = c->count;
		}
	}

	df_hash_free(&rc.by_key);
	df_array_free(&rc.counts);
	df_search_matcher_free(&matcher);
	return DD_OK;
}

df_search_kept_items df_search_counter_make_kept_items(df_search_counter* self, dd_view_string paths)
{
	df_search_kept_items result;
	memset(&result, 0, sizeof result);
	df_array_init(&result.loose, sizeof(dd_string));

	df_index_search_context* ctx = search_counter_context(self);
	struct df_search_index_evaluator* evaluator = (ctx->has_evaluator && ctx->evaluator != NULL) ? ctx->evaluator
	                                                                                             : NULL;
	const struct df_search_index* snapshot = evaluator != NULL ? df_search_index_evaluator_index(evaluator) : NULL;
	const df_search_index_view* view = evaluator != NULL ? df_search_index_evaluator_view(evaluator) : NULL;
	if (snapshot != NULL)
	{
		result.docs = (df_doc_set*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_doc_set));
		if (result.docs != NULL)
		{
			df_doc_set_init(result.docs);
			if (df_doc_set_create(result.docs, df_search_index_doc_count(snapshot), false) != DD_OK)
			{
				df_doc_set_free(result.docs);
				df_alloc()->free(df_alloc()->ctx, result.docs, sizeof(df_doc_set));
				result.docs = NULL;
			}
		}
	}

	dd_string last_folder = df_string_empty();
	bool has_last_entry = false;
	uint32_t last_entry = 0;

	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_string path = paths.p[i];
		if (snapshot != NULL && result.docs != NULL)
		{
			const dd_string pf = sys_path_folder(path);
			if (last_folder.len == 0 || !df_text_ieq(pf, last_folder))
			{
				last_folder = pf;
				has_last_entry = df_search_index_find_folder(snapshot, last_folder, &last_entry) &&
				                 df_search_index_view_is_clean_entry(view, last_entry);
			}
			if (has_last_entry)
			{
				uint32_t doc = 0;
				if (df_search_index_find_doc(snapshot, last_entry, sys_path_file_name(path), &doc))
				{
					df_doc_set_set(result.docs, doc);
					continue;
				}
			}
		}

		dd_string* slot = (dd_string*)df_array_push(&result.loose);
		if (slot != NULL)
		{
			*slot = df_intern(path);
		}
	}

	return result;
}

bool df_search_counter_count_kept(df_search_counter* self, const df_search* search, const df_search_kept_items* items,
                                  const df_cancel* cancel, uint32_t cancel_gen, uint64_t* out_count)
{
	df_index_search_context* ctx = search_counter_context(self);
	if (df_search_has_selector(search) || df_search_has_related(search) || !ctx->has_evaluator ||
	    ctx->evaluator == NULL || items->docs == NULL)
	{
		return false;
	}

	const txt_date now_date = {(uint64_t)sys_utc_now()};
	const uint32_t now_days = txt_date_to_days(now_date);
	const df_roster* roster = df_face_book_people(&self->index->faces->book);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, search, now_days, self->index->locations, roster);
	df_roster_release(roster);
	resolve_copy_groups(&matcher, search, &self->index->items);

	df_doc_set docs;
	df_doc_set_init(&docs);
	if (df_search_index_evaluator_evaluate(ctx->evaluator, &matcher, cancel, cancel_gen, &docs) != DD_OK)
	{
		df_doc_set_free(&docs);
		df_search_matcher_free(&matcher);
		return false;
	}

	if (df_doc_set_size(items->docs) != df_doc_set_size(&docs))
	{
		df_doc_set_free(&docs);
		df_search_matcher_free(&matcher);
		return false;
	}

	uint64_t result = df_doc_set_count_and(&docs, items->docs);
	for (size_t i = 0; i < items->loose.count; ++i)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}
		const dd_string path = *(const dd_string*)df_array_at(&items->loose, i);
		if (df_index_state_matches_collection_search(self->index, &matcher, path))
		{
			result++;
		}
	}

	*out_count = result;
	df_doc_set_free(&docs);
	df_search_matcher_free(&matcher);
	return true;
}

/* ---- df_index_state lifecycle and DB handoff ----------------------------------------------------------------- */

void df_index_state_init(df_index_state* self, struct df_location_cache* locations)
{
	memset(self, 0, sizeof *self);
	self->locations = locations;
	self->predictions_made = UINT64_MAX;

	df_index_items_init(&self->items);
	df_index_roots_init(&self->summary.roots);
	df_array_init(&self->summary.roots_without_subfolders, sizeof(dd_string));
	df_array_init(&self->summary.library_kinds, sizeof(df_library_type_entry));
	self->summary.distinct_folders = df_folder_set_make((dd_view_string){NULL, 0});
	self->summary.distinct_other_folders = df_folder_set_make((dd_view_string){NULL, 0});
	self->summary.distinct_prime_folders = df_folder_set_make((dd_view_string){NULL, 0});
	self->summary.metadata = df_index_metadata_summary_make();
	self->summary.histograms = df_index_histograms_make();

	df_handoff_queue_init(&self->db_writes, sizeof(df_item_db_write));
	(void)sys_event_init(&self->cache_loaded_event, true, false, NULL);

	df_array_init(&self->write_claims, sizeof(df_write_claim));
	df_hash_init(&self->write_claims_by_key);
	df_item_set_init(&self->deferred_modified_scans);

	df_array_init(&self->face_restamps, sizeof(df_pending_face_restamp));
	df_hash_init(&self->face_restamps_by_key);
	df_array_init(&self->deferred_validations, sizeof(df_deferred_validation));
	df_hash_init(&self->deferred_validations_by_key);

	df_array_init(&self->visible_plan.pending, sizeof(df_item_scan_request));
	df_array_init(&self->visible_plan_order, sizeof(uint64_t));

	df_index_progress_snapshot* snap = (df_index_progress_snapshot*)df_shared_alloc(sizeof(df_index_progress_snapshot),
	                                                                                DF_SHARED_INDEX_PROGRESS_SNAPSHOT,
	                                                                                NULL);
	if (snap != NULL)
	{
		df_shared_slot_store(&self->indexing_progress, &snap->shared);
		df_shared_release(&snap->shared);
	}

	self->faces = (df_face_search*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_face_search));
	if (self->faces != NULL)
	{
		df_face_search_init(self->faces, self);
	}
}

void df_index_state_free(df_index_state* self)
{
	if (self->faces != NULL)
	{
		df_face_search_free(self->faces);
		df_alloc()->free(df_alloc()->ctx, self->faces, sizeof(df_face_search));
		self->faces = NULL;
	}

	df_shared_slot_store(&self->indexing_progress, NULL);
	df_index_state_clear_presence(self);

	df_array_free(&self->visible_plan.pending);
	df_array_free(&self->visible_plan_order);

	df_array_free(&self->deferred_validations);
	df_hash_free(&self->deferred_validations_by_key);
	df_array_free(&self->face_restamps);
	df_hash_free(&self->face_restamps_by_key);

	df_item_set_free(&self->deferred_modified_scans);
	df_array_free(&self->write_claims);
	df_hash_free(&self->write_claims_by_key);

	sys_event_destroy(&self->cache_loaded_event);

	df_array remaining_writes;
	df_array_init(&remaining_writes, sizeof(df_item_db_write));
	df_handoff_queue_take_all(&self->db_writes, &remaining_writes);
	for (size_t i = 0; i < remaining_writes.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&remaining_writes, i));
	}
	df_array_free(&remaining_writes);
	df_handoff_queue_free(&self->db_writes);

	df_folder_set_release(self->summary.distinct_folders);
	df_folder_set_release(self->summary.distinct_other_folders);
	df_folder_set_release(self->summary.distinct_prime_folders);
	df_index_metadata_summary_release(self->summary.metadata);
	df_index_histograms_release(self->summary.histograms);
	df_shared_release((const df_shared*)self->summary.search_index);
	df_array_free(&self->summary.library_kinds);
	df_array_free(&self->summary.roots_without_subfolders);
	df_index_roots_free(&self->summary.roots);

	df_index_items_free(&self->items);
}

void df_index_state_visit_collection_pictures(df_index_state* self, bool photos, bool videos,
                                              df_visit_picture_fn* visit, void* ctx)
{
	df_array folders;
	df_array_init(&folders, sizeof(df_index_folder_pair));
	(void)df_index_items_all_folders(&self->items, &folders);

	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		if (df_app_is_closing())
		{
			break;
		}
		const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&folders, fi);
		const df_index_folder* node = pair->folder;
		if (node == NULL || !node->is_in_collection)
		{
			continue;
		}
		for (size_t i = 0; i < node->file_count; ++i)
		{
			const df_index_file* file = &node->files[i];
			if (file->ft == NULL)
			{
				continue;
			}
			const bool video = (file->ft->group == &df_file_group_video);
			if (video ? !videos : (!photos || !df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP)))
			{
				continue;
			}
			if ((file->flags & (DF_INDEX_ITEM_IS_SIDECAR | DF_INDEX_ITEM_IS_OFFLINE)) != 0)
			{
				continue;
			}
			if (file->metadata_scanned == 0 || df_needs_scan_impl(node, file, false, false))
			{
				continue;
			}
			if (video && (!file->has_metadata || file->metadata.width == 0 || file->metadata.height == 0))
			{
				continue;
			}
			visit(ctx, combine_interned(pair->path, file->name), file, video);
		}
	}

	df_index_folder_pair_array_free(&folders);
}

void df_index_state_save_face_record(df_index_state* self, dd_string path, dd_view_u8 record, uint64_t session)
{
	df_item_db_write write;
	df_item_db_write_init(&write, path);
	write.has_faces = true;
	write.faces_session = session;
	if (record.len > 0)
	{
		write.faces = df_bytes_make(record);
	}
	df_index_state_enqueue_db_write(self, &write);
}

void df_index_state_paths_moved_files(df_index_state* self, df_folder_move_view files)
{
	if (files.len > 0)
	{
		df_face_book_moved_files(&self->faces->book, (df_file_move_view){(const df_file_move*)files.p, files.len});
	}
}

void df_index_state_paths_moved_folders(df_index_state* self, df_folder_move_view folders)
{
	if (folders.len > 0)
	{
		df_face_book_moved_folders(&self->faces->book, folders);
	}
}

int32_t df_index_state_face_threads(void)
{
	return df_index_state_thumbnail_decode_threads();
}

static void db_wake_task(dd_view_u8 payload)
{
	(void)payload;
}

void df_index_state_enqueue_db_write(df_index_state* self, df_item_db_write* write)
{
	bool was_empty = false;
	if (df_handoff_queue_push(&self->db_writes, write, &was_empty) == DD_OK)
	{
		df_item_db_write_init(write, df_string_empty());
		if (was_empty)
		{
			/* plain wake: refused only while closing, when the stopping hook writes what waits, or with the queue
			   full, when the after_batch of the tasks filling it does */
			(void)df_async_post(DF_QUEUE_DATABASE, db_wake_task, df_bytes_empty());
		}
	}
	else
	{
		df_item_db_write_free(write);
	}
}

void df_index_state_enqueue_db_writes(df_index_state* self, df_array* writes)
{
	if (writes->count == 0)
	{
		return;
	}
	bool was_empty = false;
	if (df_handoff_queue_push_all(&self->db_writes, df_array_bytes(writes), &was_empty) == DD_OK)
	{
		df_array_clear(writes);
		if (was_empty)
		{
			/* plain wake, as above */
			(void)df_async_post(DF_QUEUE_DATABASE, db_wake_task, df_bytes_empty());
		}
	}
	else
	{
		/* The callers only free the array: the records are lost, as the single write's are, but not leaked. */
		for (size_t i = 0; i < writes->count; ++i)
		{
			df_item_db_write_free((df_item_db_write*)df_array_at(writes, i));
		}
		df_array_clear(writes);
	}
}

void df_index_state_init_item_index(df_index_state* self)
{
	df_index_metadata_summary* summary = df_index_metadata_summary_make();
	if (summary == NULL)
	{
		return;
	}

	const df_file_group_ref_view groups = df_all_file_groups();
	for (size_t i = 0; i < groups.len; ++i)
	{
		char buf[DF_NAME_CAP];
		const int n1 = snprintf(buf, sizeof buf, "@%.*s", (int)groups.p[i]->name.len, (const char*)groups.p[i]->name.p);
		if (n1 > 0)
		{
			(void)df_text_count_ranges(&summary->distinct_words, dd_string_make((const uint8_t*)buf, (size_t)n1));
		}
		const int n2 = snprintf(buf, sizeof buf, "@%.*s", (int)groups.p[i]->plural_name.len,
		                        (const char*)groups.p[i]->plural_name.p);
		if (n2 > 0)
		{
			(void)df_text_count_ranges(&summary->distinct_words, dd_string_make((const uint8_t*)buf, (size_t)n2));
		}
	}

	static const char* const default_genres[] = {"Abstract",
	                                             "Action & Adventure",
	                                             "Action",
	                                             "Aerial",
	                                             "Alternative",
	                                             "Analog",
	                                             "Animation",
	                                             "Anime",
	                                             "Architectural",
	                                             "Aviation",
	                                             "Blues",
	                                             "Brazilian",
	                                             "Candid",
	                                             "Children's",
	                                             "Christian & Gospel",
	                                             "Classic",
	                                             "Classical",
	                                             "Close-up",
	                                             "Cloudscape",
	                                             "Comedy",
	                                             "Conceptual",
	                                             "Concert Films",
	                                             "Concert",
	                                             "Conservation",
	                                             "Country",
	                                             "Dance",
	                                             "Documentary",
	                                             "Drama",
	                                             "Easy Listening",
	                                             "Electronic",
	                                             "Family",
	                                             "Fashion",
	                                             "Film Noir",
	                                             "Film still",
	                                             "Fine-art",
	                                             "Fire",
	                                             "Fireworks",
	                                             "Fitness & Workout",
	                                             "Food",
	                                             "Foreign",
	                                             "Forensic",
	                                             "Geophotography",
	                                             "Glamour",
	                                             "High key",
	                                             "High-speed",
	                                             "Hip-Hop/Rap",
	                                             "Holiday",
	                                             "Horror",
	                                             "Independent",
	                                             "Instrumental",
	                                             "Jazz",
	                                             "Kids & Family",
	                                             "Kids",
	                                             "Kirlian",
	                                             "Landscape",
	                                             "Latin",
	                                             "Lifestyle",
	                                             "Lo-fi",
	                                             "Lomography",
	                                             "Long-exposure",
	                                             "Low key",
	                                             "Macro",
	                                             "Medical",
	                                             "Monochrome",
	                                             "Music Documentaries",
	                                             "Music Feature Films",
	                                             "Musicals",
	                                             "Narrative",
	                                             "New Age",
	                                             "Night",
	                                             "Nonfiction",
	                                             "Opera",
	                                             "Panorama",
	                                             "Panoramic",
	                                             "Photo op",
	                                             "Photobiography",
	                                             "Photojournalism",
	                                             "Photowalking",
	                                             "Podcast",
	                                             "Polaroid",
	                                             "Pop",
	                                             "Portrait",
	                                             "R&B",
	                                             "Reality TV",
	                                             "Reggae",
	                                             "Rock",
	                                             "Romance",
	                                             "Satellite",
	                                             "Sci-Fi & Fantasy",
	                                             "Short Films",
	                                             "Singer/Songwriter",
	                                             "Social",
	                                             "Soft focus",
	                                             "Soul",
	                                             "Soundtrack",
	                                             "Special Interest",
	                                             "Sports",
	                                             "Star trail",
	                                             "Still life",
	                                             "Stock",
	                                             "Street",
	                                             "Subminiature",
	                                             "Teens",
	                                             "Thriller",
	                                             "Time-lapse",
	                                             "Travel",
	                                             "Ultraviolet",
	                                             "Underwater",
	                                             "Urban",
	                                             "Vernacular",
	                                             "Vintage",
	                                             "Vocal",
	                                             "War",
	                                             "Western",
	                                             "World"};

	df_prop_strings_entry* genre_entry = (df_prop_strings_entry*)df_array_push(&summary->distinct_text);
	if (genre_entry != NULL)
	{
		genre_entry->key = DF_PROP_GENRE;
		df_array_init(&genre_entry->strings, sizeof(dd_string));
		df_hash_init(&genre_entry->by_key);
		const size_t gcount = sizeof(default_genres) / sizeof(default_genres[0]);
		for (size_t i = 0; i < gcount; ++i)
		{
			const dd_string gs = df_intern(df_cs(default_genres[i]));
			const uint64_t hk = df_hash_string_nocase(gs);
			if (!df_hash_get(&genre_entry->by_key, hk, NULL))
			{
				const size_t idx = genre_entry->strings.count;
				dd_string* slot = (dd_string*)df_array_push(&genre_entry->strings);
				if (slot != NULL)
				{
					*slot = gs;
					(void)df_hash_put(&genre_entry->by_key, hk, (uint64_t)idx);
				}
			}
		}
		(void)df_hash_put(&summary->distinct_text_by_id, (uint64_t)DF_PROP_GENRE,
		                  (uint64_t)(summary->distinct_text.count - 1));
	}

	(void)df_index_state_rebuild_sorted_words(self, summary, 0);

	sys_mutex_lock_exclusive(&self->summary_rw);
	const df_index_metadata_summary* prev = self->summary.metadata;
	self->summary.metadata = summary;
	sys_mutex_unlock_exclusive(&self->summary_rw);
	df_index_metadata_summary_release(prev);
}

void df_index_state_reset(df_index_state* self)
{
	df_index_items_clear(&self->items);
}

void df_index_state_add_distinct_other_folders(df_index_state* self, dd_view_string folders)
{
	for (;;)
	{
		sys_mutex_lock_shared(&self->summary_rw);
		const df_folder_set* current = df_folder_set_retain(self->summary.distinct_other_folders);
		const df_folder_set* collection = df_folder_set_retain(self->summary.distinct_folders);
		sys_mutex_unlock_shared(&self->summary_rw);

		df_array filtered;
		df_array_init(&filtered, sizeof(dd_string));
		for (size_t i = 0; i < folders.len; ++i)
		{
			const dd_string f = folders.p[i];
			if (!df_folder_set_contains(current, f) && !df_folder_set_contains(collection, f))
			{
				dd_string* slot = (dd_string*)df_array_push(&filtered);
				if (slot != NULL)
				{
					*slot = f;
				}
			}
		}
		df_folder_set_release(collection);

		if (filtered.count == 0)
		{
			df_array_free(&filtered);
			df_folder_set_release(current);
			return;
		}

		if (current != NULL)
		{
			for (size_t i = 0; i < current->folders.count; ++i)
			{
				dd_string* slot = (dd_string*)df_array_push(&filtered);
				if (slot != NULL)
				{
					*slot = *(const dd_string*)df_array_at(&current->folders, i);
				}
			}
		}

		df_folder_set* next = df_folder_set_make((dd_view_string){(const dd_string*)filtered.p, filtered.count});
		df_array_free(&filtered);

		sys_mutex_lock_exclusive(&self->summary_rw);
		if (self->summary.distinct_other_folders == current)
		{
			const df_folder_set* old = self->summary.distinct_other_folders;
			self->summary.distinct_other_folders = next;
			sys_mutex_unlock_exclusive(&self->summary_rw);
			df_folder_set_release(old);
			df_folder_set_release(current);
			return;
		}
		sys_mutex_unlock_exclusive(&self->summary_rw);

		df_folder_set_release(next);
		df_folder_set_release(current);
	}
}

void df_index_state_invalidate_view(const df_index_state* self, uint32_t invalid)
{
	(void)self;
	df_frame_invalidate_view(invalid);
}

/* ---- Collection membership rules ----------------------------------------------------------------------------- */

static bool string_array_contains_folder(const df_array* arr, dd_string folder)
{
	for (size_t i = 0; i < arr->count; ++i)
	{
		if (df_text_ieq(*(const dd_string*)df_array_at(arr, i), folder))
		{
			return true;
		}
	}
	return false;
}

bool df_collection_takes_subfolders(const df_index_roots* roots, const df_array* without_subfolders, dd_string folder)
{
	for (;;)
	{
		if (df_is_excluded(roots, folder))
		{
			return false;
		}
		if (string_array_contains_folder(&roots->folders, folder) &&
		    !string_array_contains_folder(without_subfolders, folder))
		{
			return true;
		}

		const dd_string parent = sys_path_folder(folder);
		if (parent.len == 0 || df_text_ieq(parent, folder))
		{
			return false;
		}
		folder = parent;
	}
}

bool df_collection_includes_folder(const df_index_roots* roots, const df_array* without_subfolders, dd_string folder)
{
	if (df_is_excluded(roots, folder))
	{
		return false;
	}
	if (string_array_contains_folder(&roots->folders, folder))
	{
		return true;
	}

	const dd_string parent = sys_path_folder(folder);
	return parent.len > 0 && !df_text_ieq(parent, folder) &&
	       df_collection_takes_subfolders(roots, without_subfolders, parent);
}

bool df_index_state_is_in_collection(df_index_state* self, dd_string folder)
{
	const dd_string parent = sys_path_folder(folder);

	sys_mutex_lock_shared(&self->summary_rw);
	const bool excluded = df_is_excluded(&self->summary.roots, folder);
	const bool direct_or_child = !excluded &&
	                             (string_array_contains_folder(&self->summary.roots.folders, folder) ||
	                              (parent.len > 0 &&
	                               string_array_contains_folder(&self->summary.roots.folders, parent) &&
	                               !string_array_contains_folder(&self->summary.roots_without_subfolders, parent)));
	sys_mutex_unlock_shared(&self->summary_rw);

	if (excluded)
	{
		return false;
	}
	if (direct_or_child)
	{
		return true;
	}

	const df_index_folder* found_folder = df_index_items_find(&self->items, folder);
	if (found_folder != NULL)
	{
		const bool in_col = found_folder->is_in_collection;
		df_index_folder_release(found_folder);
		return in_col;
	}

	dd_string ancestor = parent;
	for (;;)
	{
		if (ancestor.len == 0)
		{
			return false;
		}

		sys_mutex_lock_shared(&self->summary_rw);
		const bool anc_excluded = df_is_excluded(&self->summary.roots, ancestor);
		const bool anc_is_root = !anc_excluded && string_array_contains_folder(&self->summary.roots.folders, ancestor);
		const bool anc_takes = anc_is_root &&
		                       df_collection_takes_subfolders(&self->summary.roots,
		                                                      &self->summary.roots_without_subfolders, ancestor);
		sys_mutex_unlock_shared(&self->summary_rw);

		if (anc_excluded)
		{
			return false;
		}
		if (anc_is_root)
		{
			return anc_takes;
		}

		const df_index_folder* found_ancestor = df_index_items_find(&self->items, ancestor);
		if (found_ancestor != NULL)
		{
			const bool in_col = found_ancestor->is_in_collection;
			df_index_folder_release(found_ancestor);
			return in_col;
		}

		const dd_string next_parent = sys_path_folder(ancestor);
		if (next_parent.len == 0 || df_text_ieq(next_parent, ancestor))
		{
			return false;
		}
		ancestor = next_parent;
	}
}

bool df_index_state_is_excluded_from_collection(df_index_state* self, dd_string folder)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const bool excluded = df_is_excluded(&self->summary.roots, folder);
	sys_mutex_unlock_shared(&self->summary_rw);
	return excluded;
}

bool df_index_state_member_takes_subfolders(df_index_state* self, dd_string folder)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const bool takes = !string_array_contains_folder(&self->summary.roots_without_subfolders, folder) ||
	                   df_collection_takes_subfolders(&self->summary.roots, &self->summary.roots_without_subfolders,
	                                                  folder);
	sys_mutex_unlock_shared(&self->summary_rw);
	return takes;
}

/* ---- Folder validation --------------------------------------------------------------------------------------- */

static const df_index_folder* find_or_create_folder(df_index_items* items, dd_string path, const sys_entry* fd,
                                                    dd_string name, bool is_member)
{
	LD_CHECK(name.len > 0);
	df_index_folder* candidate = df_index_folder_make(0, 0);
	if (candidate == NULL)
	{
		return NULL;
	}
	candidate->path = df_intern(path);
	candidate->name = df_intern(name);
	candidate->modified = fd->modified;
	candidate->created = fd->created;
	candidate->is_read_only = (fd->flags & SYS_STATE_READ_ONLY) != 0;
	candidate->can_recurse = (fd->flags & SYS_STATE_CAN_RECURSE) != 0;
	candidate->is_in_collection = is_member;

	const df_index_folder* result = df_index_items_find_or_create(items, path, candidate);
	df_index_folder_release(candidate);
	return result;
}

void df_populate_file_info(df_index_file* file_node, const sys_entry* fd, dd_string name, bool cache_items_loaded,
                           const df_name_context* names)
{
	LD_CHECK(name.len > 0);
	file_node->file_modified = fd->modified;
	file_node->file_created = fd->created;

	if ((fd->flags & SYS_STATE_READ_ONLY) != 0)
	{
		file_node->flags |= DF_INDEX_ITEM_IS_READ_ONLY;
	}
	else
	{
		file_node->flags &= ~(uint32_t)DF_INDEX_ITEM_IS_READ_ONLY;
	}

	bool is_offline = (fd->flags & SYS_STATE_OFFLINE) != 0;
	if (!is_offline && g_test_offline_predicate != NULL && names != NULL)
	{
		char pbuf[DF_PATH_CAP];
		const dd_string base = names->folder_path.len > 0 ? names->folder_path : names->folder;
		const dd_string fpath = df_index_combine_path(base, name, dd_slice_of((uint8_t*)pbuf, sizeof pbuf));
		if (fpath.len > 0 && g_test_offline_predicate(g_test_offline_predicate_ctx, fpath))
		{
			is_offline = true;
		}
	}

	if (is_offline)
	{
		file_node->flags |= DF_INDEX_ITEM_IS_OFFLINE;
	}
	else
	{
		file_node->flags &= ~(uint32_t)DF_INDEX_ITEM_IS_OFFLINE;
	}

	file_node->size = fd->size;

	const dd_string interned_name = df_intern(name);
	if (!dd_string_eq(file_node->name, interned_name))
	{
		file_node->name = interned_name;
		file_node->ft = df_files_file_type_from_name(interned_name);

		if (cache_items_loaded && !file_node->has_metadata &&
		    df_file_type_has_trait(file_node->ft, DF_FILE_TRAIT_VIDEO_METADATA))
		{
			const dd_string stem = path_stem(interned_name);
			if (stem.len < interned_name.len)
			{
				file_node->metadata = df_item_metadata_empty();
				df_derive_name_values(&file_node->metadata, stem, names->folder, names->parent, names->library);
				file_node->metadata.file_name = interned_name;
				file_node->has_metadata = true;
			}
		}
	}

	if (file_node->has_metadata && !dd_string_eq(file_node->metadata.file_name, interned_name))
	{
		file_node->metadata.file_name = interned_name;
	}

	df_index_file_calc_search_presence(file_node);
}

typedef struct df_fs_entry
{
	dd_string name; /* view into listing block */
	sys_entry info;
} df_fs_entry;

static int32_t cmp_fs_entry(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_fs_entry* ea = (const df_fs_entry*)a;
	const df_fs_entry* eb = (const df_fs_entry*)b;
	return txt_icmp(ea->name, eb->name);
}

static int32_t cmp_dd_string_nocase(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return txt_icmp(*(const dd_string*)a, *(const dd_string*)b);
}

static int32_t cmp_index_file_name(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return txt_icmp(((const df_index_file*)a)->name, ((const df_index_file*)b)->name);
}

typedef struct df_sidecar_pair
{
	dd_string stem; /* interned */
	dd_string name; /* interned */
} df_sidecar_pair;

static void add_sidecar_pair(df_array* sidecars, dd_string stem, dd_string name)
{
	df_sidecar_pair* sp = (df_sidecar_pair*)df_array_push(sidecars);
	if (sp != NULL)
	{
		sp->stem = df_intern(stem);
		sp->name = df_intern(name);
	}
}

df_validate_folder_result df_index_state_validate_folder(df_index_state* self, dd_string folder_path,
                                                         bool refresh_from_file_system, int64_t timestamp)
{
	df_index_folder_snapshot existing_snapshot = df_index_items_find_snapshot(&self->items, folder_path);
	const df_index_folder* existing_folder = existing_snapshot.folder;

	if (!refresh_from_file_system && existing_folder != NULL)
	{
		df_index_state_add_distinct_other_folders(self, (dd_view_string){&folder_path, 1});
		return (df_validate_folder_result){existing_folder, false, false, false};
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const dd_block* listing_block = NULL;

	const dd_status list_st = sys_listing_list(folder_path, df_setting()->show_hidden, &scratch, &pack, &listing_block,
	                                           NULL);
	dd_arena_free(&scratch);

	if (list_st != DD_OK || listing_block == NULL)
	{
		bool deleted_online = false;
		if (list_st == DD_NOT_FOUND)
		{
			const dd_string parent = sys_path_folder(folder_path);
			if (parent.len > 0 && parent.len < folder_path.len)
			{
				sys_path_state pst;
				memset(&pst, 0, sizeof pst);
				if (sys_path_state_get(parent, &pst, NULL) == DD_OK && pst.presence == SYS_PRESENCE_FOUND)
				{
					deleted_online = true;
				}
			}
		}
		if (!deleted_online)
		{
			df_index_state_add_distinct_other_folders(self, (dd_view_string){&folder_path, 1});
			return (df_validate_folder_result){existing_folder, false, true, false};
		}
	}

	df_array fs_folders;
	df_array_init(&fs_folders, sizeof(df_fs_entry));
	df_array fs_files;
	df_array_init(&fs_files, sizeof(df_fs_entry));

	size_t entry_count = 0;
	const sys_entry* entries = listing_block != NULL ? sys_listing_entries(listing_block, &entry_count) : NULL;
	for (size_t i = 0; i < entry_count; ++i)
	{
		const dd_string ename = sys_listing_name(listing_block, &entries[i]);
		if (ename.len == 0)
		{
			continue;
		}
		df_array* target = (entries[i].flags & SYS_STATE_DIRECTORY) != 0 ? &fs_folders : &fs_files;
		df_fs_entry* fe = (df_fs_entry*)df_array_push(target);
		if (fe != NULL)
		{
			fe->name = ename;
			fe->info = entries[i];
		}
	}

	(void)df_array_sort(&fs_folders, cmp_fs_entry, NULL);
	(void)df_array_sort(&fs_files, cmp_fs_entry, NULL);

	df_name_context names;
	names.folder_path = folder_path;
	names.folder = sys_path_file_name(folder_path);
	names.parent = sys_path_file_name(sys_path_folder(folder_path));
	names.library = df_index_state_library_kind_of(self, folder_path);

	const bool cache_loaded = sys_atomic_load_u32(&self->cache_items_loaded) != 0;

	df_array updated_files;
	df_array_init(&updated_files, sizeof(df_index_file));
	df_array updated_children;
	df_array_init(&updated_children, sizeof(dd_string));
	df_array removed_folders;
	df_array_init(&removed_folders, sizeof(dd_string));
	df_array sidecars;
	df_array_init(&sidecars, sizeof(df_sidecar_pair));
	df_hash sidecar_exts;
	df_hash_init(&sidecar_exts);
	df_hash owner_stems;
	df_hash_init(&owner_stems);
	df_array stale_hashes;
	df_array_init(&stale_hashes, sizeof(dd_string));
	df_hash loaded_from_db;
	df_hash_init(&loaded_from_db);

	df_validate_folder_result final_result = {NULL, false, false, false};
	bool has_final_result = false;

	for (int32_t attempt = 0; attempt < 3; ++attempt)
	{
		df_index_folder_release(existing_folder);
		existing_snapshot = df_index_items_find_snapshot(&self->items, folder_path);
		existing_folder = existing_snapshot.folder;

		if (g_test_after_validate_folder_snapshot != NULL)
		{
			g_test_after_validate_folder_snapshot(g_test_after_validate_folder_snapshot_ctx, folder_path, attempt);
		}

		const bool is_member = existing_folder != NULL ? existing_folder->is_in_collection
		                                               : df_index_state_is_in_collection(self, folder_path);
		const bool children_are_members = is_member && df_index_state_member_takes_subfolders(self, folder_path);

		bool changes_detected = false;
		df_array_clear(&updated_files);
		df_array_clear(&updated_children);
		df_array_clear(&removed_folders);
		df_array_clear(&sidecars);
		df_hash_clear(&sidecar_exts);
		df_hash_clear(&owner_stems);
		df_array_clear(&stale_hashes);
		df_hash_clear(&loaded_from_db);

		size_t fi = 0;
		if (existing_folder != NULL)
		{
			if (fs_files.count != existing_folder->file_count || fs_folders.count != existing_folder->child_count)
			{
				changes_detected = true;
			}

			size_t oi = 0;
			while (fi < fs_folders.count && oi < existing_folder->child_count)
			{
				const df_fs_entry* fe = (const df_fs_entry*)df_array_at(&fs_folders, fi);
				const dd_string old_name = existing_folder->children[oi];
				const int32_t d = txt_icmp(fe->name, old_name);

				if (d < 0)
				{
					const dd_string child = combine_interned(folder_path, fe->name);
					const bool cm = children_are_members && !df_index_state_is_excluded_from_collection(self, child);
					const df_index_folder* cf = find_or_create_folder(&self->items, child, &fe->info, fe->name, cm);
					df_index_folder_release(cf);
					dd_string* slot = (dd_string*)df_array_push(&updated_children);
					if (slot != NULL)
					{
						*slot = df_intern(fe->name);
					}
					changes_detected = true;
					fi++;
				}
				else if (d > 0)
				{
					dd_string* rm = (dd_string*)df_array_push(&removed_folders);
					if (rm != NULL)
					{
						*rm = combine_interned(folder_path, old_name);
					}
					changes_detected = true;
					oi++;
				}
				else
				{
					const dd_string child = combine_interned(folder_path, fe->name);
					const bool cm = children_are_members && !df_index_state_is_excluded_from_collection(self, child);
					const df_index_folder* cf = find_or_create_folder(&self->items, child, &fe->info, fe->name, cm);
					df_index_folder_release(cf);
					dd_string* slot = (dd_string*)df_array_push(&updated_children);
					if (slot != NULL)
					{
						*slot = df_intern(fe->name);
					}
					fi++;
					oi++;
				}
			}

			while (oi < existing_folder->child_count)
			{
				dd_string* rm = (dd_string*)df_array_push(&removed_folders);
				if (rm != NULL)
				{
					*rm = combine_interned(folder_path, existing_folder->children[oi]);
				}
				changes_detected = true;
				oi++;
			}
		}
		else
		{
			changes_detected = true;
		}

		while (fi < fs_folders.count)
		{
			const df_fs_entry* fe = (const df_fs_entry*)df_array_at(&fs_folders, fi);
			const dd_string child = combine_interned(folder_path, fe->name);
			const bool cm = children_are_members && !df_index_state_is_excluded_from_collection(self, child);
			const df_index_folder* cf = find_or_create_folder(&self->items, child, &fe->info, fe->name, cm);
			df_index_folder_release(cf);
			dd_string* slot = (dd_string*)df_array_push(&updated_children);
			if (slot != NULL)
			{
				*slot = df_intern(fe->name);
			}
			changes_detected = true;
			fi++;
		}

		size_t file_i = 0;
		if (existing_folder != NULL)
		{
			size_t old_i = 0;
			while (file_i < fs_files.count && old_i < existing_folder->file_count)
			{
				const df_fs_entry* fe = (const df_fs_entry*)df_array_at(&fs_files, file_i);
				const df_index_file* old_f = &existing_folder->files[old_i];
				const int32_t d = txt_icmp(fe->name, old_f->name);

				if (d < 0)
				{
					df_index_file info;
					memset(&info, 0, sizeof info);
					df_populate_file_info(&info, &fe->info, fe->name, cache_loaded, &names);
					df_index_file* slot = (df_index_file*)df_array_push(&updated_files);
					if (slot != NULL)
					{
						*slot = info;
					}
					changes_detected = true;
					file_i++;
				}
				else if (d > 0)
				{
					changes_detected = true;
					old_i++;
				}
				else
				{
					if (old_f->file_modified != fe->info.modified)
					{
						changes_detected = true;
					}

					df_index_file info = *old_f;
					const bool was_loaded_from_db = (old_f->file_modified == 0);
					const int64_t fs_modified = fe->info.modified;
					const bool content_changed = (old_f->file_modified != 0) ? (old_f->file_modified != fs_modified ||
					                                                            old_f->size != fe->info.size)
					                                                         : (old_f->metadata_scanned < fs_modified);

					if (content_changed)
					{
						changes_detected = true;
						if (info.crc32c != 0 || info.has_phash)
						{
							dd_string* sh = (dd_string*)df_array_push(&stale_hashes);
							if (sh != NULL)
							{
								*sh = combine_interned(folder_path, info.name);
							}
						}
						info.crc32c = 0;
						info.has_phash = false;
						memset(&info.phash, 0, sizeof info.phash);
					}

					const bool was_offline = (old_f->flags & DF_INDEX_ITEM_IS_OFFLINE) != 0;
					df_populate_file_info(&info, &fe->info, fe->name, cache_loaded, &names);
					if (was_loaded_from_db)
					{
						(void)df_hash_put(&loaded_from_db, df_hash_string_nocase(info.name), 1);
					}
					const bool now_offline = (info.flags & DF_INDEX_ITEM_IS_OFFLINE) != 0;
					if (was_offline != now_offline)
					{
						changes_detected = true;
					}
					if (was_offline && !now_offline)
					{
						info.metadata_scanned = 0;
						if (info.crc32c != 0 || info.has_phash)
						{
							dd_string* sh = (dd_string*)df_array_push(&stale_hashes);
							if (sh != NULL)
							{
								*sh = combine_interned(folder_path, info.name);
							}
						}
						info.crc32c = 0;
						info.has_phash = false;
						memset(&info.phash, 0, sizeof info.phash);
					}

					df_index_file* slot = (df_index_file*)df_array_push(&updated_files);
					if (slot != NULL)
					{
						*slot = info;
					}
					file_i++;
					old_i++;
				}
			}
		}

		while (file_i < fs_files.count)
		{
			const df_fs_entry* fe = (const df_fs_entry*)df_array_at(&fs_files, file_i);
			df_index_file info;
			memset(&info, 0, sizeof info);
			df_populate_file_info(&info, &fe->info, fe->name, cache_loaded, &names);
			df_index_file* slot = (df_index_file*)df_array_push(&updated_files);
			if (slot != NULL)
			{
				*slot = info;
			}
			changes_detected = true;
			file_i++;
		}

		for (size_t i = 0; i < updated_files.count; ++i)
		{
			const df_index_file* f = (const df_index_file*)df_array_at(&updated_files, i);
			for (size_t si = 0; si < f->ft->sidecar_count; ++si)
			{
				(void)df_hash_put(&sidecar_exts, df_hash_string_nocase(f->ft->sidecars[si]), 1);
			}
			if (f->ft->sidecar_count > 0)
			{
				(void)df_hash_put(&owner_stems, df_hash_string_nocase(path_stem(f->name)), 1);
			}
		}

		for (size_t i = 0; i < updated_files.count; ++i)
		{
			df_index_file* f = (df_index_file*)df_array_at(&updated_files, i);
			if ((f->flags & DF_INDEX_ITEM_IS_OFFLINE) == 0 && f->name.len > 0 && f->name.p[0] != '.')
			{
				dd_string ext = sys_path_extension(f->name);
				if (ext.len > 0 && ext.p[0] == '.')
				{
					ext = dd_string_make(ext.p + 1, ext.len - 1);
				}
				if (ext.len > 0 && df_hash_get(&sidecar_exts, df_hash_string_nocase(ext), NULL))
				{
					const dd_string without_ext = path_stem(f->name);
					add_sidecar_pair(&sidecars, without_ext, f->name);

					if (df_is_subtitle_extension(ext))
					{
						dd_string stem = without_ext;
						for (int32_t k = 0; k < 2 && !df_hash_get(&owner_stems, df_hash_string_nocase(stem), NULL); ++k)
						{
							const dd_string sub_ext = sys_path_extension(stem);
							if (sub_ext.len <= 1 ||
							    !df_is_subtitle_suffix(dd_string_make(sub_ext.p + 1, sub_ext.len - 1)))
							{
								break;
							}
							stem = dd_string_make(stem.p, stem.len - sub_ext.len);
							add_sidecar_pair(&sidecars, stem, f->name);
						}
					}

					if (df_text_ieq(ext, df_cs("xmp")))
					{
						if (f->metadata_scanned < f->file_modified)
						{
							if (!f->has_metadata)
							{
								f->metadata = df_item_metadata_empty();
								f->has_metadata = true;
							}
							const dd_string path = combine_interned(folder_path, f->name);
							(void)df_metadata_xmp_parse(&f->metadata, path, NULL);
							f->metadata_scanned = timestamp;
							changes_detected = true;
						}
						if (f->has_metadata && f->metadata.raw_file_name.len > 0)
						{
							add_sidecar_pair(&sidecars, f->metadata.raw_file_name, f->name);
						}
					}
				}
			}
		}

		for (size_t i = 0; i < updated_files.count; ++i)
		{
			df_index_file* file = (df_index_file*)df_array_at(&updated_files, i);
			if (file->ft->sidecar_count == 0)
			{
				continue;
			}
			const dd_string without_ext = path_stem(file->name);

			df_array matched_sc;
			df_array_init(&matched_sc, sizeof(dd_string));
			for (size_t si = 0; si < sidecars.count; ++si)
			{
				const df_sidecar_pair* sp = (const df_sidecar_pair*)df_array_at(&sidecars, si);
				if (df_text_ieq(sp->stem, file->name) || df_text_ieq(sp->stem, without_ext))
				{
					bool dup = false;
					for (size_t mi = 0; mi < matched_sc.count; ++mi)
					{
						if (dd_string_eq(*(const dd_string*)df_array_at(&matched_sc, mi), sp->name))
						{
							dup = true;
							break;
						}
					}
					if (!dup)
					{
						dd_string* slot = (dd_string*)df_array_push(&matched_sc);
						if (slot != NULL)
						{
							*slot = sp->name;
						}
					}
				}
			}
			(void)df_array_sort(&matched_sc, cmp_dd_string_nocase, NULL);

			char combined_buf[DF_LINE_CAP];
			combined_buf[0] = '\0';
			dd_string xmp = df_string_empty();

			for (size_t mi = 0; mi < matched_sc.count; ++mi)
			{
				const dd_string sc_name = *(const dd_string*)df_array_at(&matched_sc, mi);
				if (mi > 0)
				{
					(void)df_text_append(dd_slice_of(combined_buf, sizeof combined_buf), df_cs(" "));
				}
				(void)df_text_append(dd_slice_of(combined_buf, sizeof combined_buf), sc_name);

				if (df_text_ieq(sys_path_extension(sc_name), df_cs(".xmp")))
				{
					xmp = sc_name;
				}

				for (size_t fi2 = 0; fi2 < updated_files.count; ++fi2)
				{
					df_index_file* sc_file = (df_index_file*)df_array_at(&updated_files, fi2);
					if (df_text_ieq(sc_file->name, sc_name))
					{
						sc_file->flags |= DF_INDEX_ITEM_IS_SIDECAR;
						break;
					}
				}
			}
			df_array_free(&matched_sc);

			const dd_string combined = df_text_of(dd_view_of((const uint8_t*)combined_buf, sizeof combined_buf));
			const bool differs = file->has_metadata ? (!df_text_ieq(file->metadata.sidecars, combined) ||
			                                           !df_text_ieq(file->metadata.xmp, xmp))
			                                        : (combined.len > 0 || xmp.len > 0);
			if (differs)
			{
				const bool was_loaded_from_db = df_hash_get(&loaded_from_db, df_hash_string_nocase(file->name), NULL);
				if (!file->has_metadata)
				{
					file->metadata = df_item_metadata_empty();
					file->has_metadata = true;
				}
				file->metadata.sidecars = df_intern(combined);
				file->metadata.xmp = xmp;
				if (!was_loaded_from_db)
				{
					file->metadata_scanned = 0;
				}
				changes_detected = true;
			}
		}

		for (size_t i = 0; i < updated_files.count; ++i)
		{
			df_index_file* f = (df_index_file*)df_array_at(&updated_files, i);
			df_index_file_calc_search_presence(f);
			if (f->crc32c != 0)
			{
				f->search_presence |= DF_PRESENCE_CRC32C;
			}
		}

		if (!changes_detected)
		{
			break;
		}

		(void)df_array_sort(&updated_files, cmp_index_file_name, NULL);
		(void)df_array_sort(&updated_children, cmp_dd_string_nocase, NULL);

		df_index_folder* folder_node = df_index_folder_make(updated_files.count, updated_children.count);
		if (folder_node == NULL)
		{
			break;
		}

		folder_node->path = df_intern(folder_path);
		if (updated_files.count > 0)
		{
			memcpy(df_index_folder_files_to_fill(folder_node), updated_files.p,
			       updated_files.count * sizeof(df_index_file));
		}
		if (updated_children.count > 0)
		{
			memcpy(df_index_folder_children_to_fill(folder_node), updated_children.p,
			       updated_children.count * sizeof(dd_string));
		}

		if (existing_folder != NULL)
		{
			folder_node->name = existing_folder->name;
			folder_node->is_read_only = existing_folder->is_read_only;
			folder_node->is_excluded = existing_folder->is_excluded;
			folder_node->is_in_collection = existing_folder->is_in_collection;
			folder_node->can_recurse = existing_folder->can_recurse;
			folder_node->volume = existing_folder->volume;
			folder_node->created = existing_folder->created;
			folder_node->modified = existing_folder->modified;
			folder_node->content_revision = existing_folder->content_revision + 1;
		}
		else
		{
			folder_node->name = df_intern(sys_path_file_name(folder_path));
			folder_node->is_in_collection = is_member;
			folder_node->can_recurse = true;
			folder_node->content_revision = 1;
		}

		folder_recompute_presence_summary(folder_node);

		const df_index_folder* published = df_index_items_replace_if(&self->items, folder_path, existing_folder,
		                                                             existing_snapshot.content_revision, folder_node);

		if (published != folder_node && published != NULL && existing_folder == NULL && published->file_count == 0 &&
		    published->child_count == 0)
		{
			folder_node->is_read_only = published->is_read_only;
			folder_node->is_excluded = published->is_excluded;
			folder_node->is_in_collection = published->is_in_collection;
			folder_node->can_recurse = published->can_recurse;
			folder_node->volume = published->volume;
			folder_node->created = published->created;
			folder_node->modified = published->modified;
			folder_node->content_revision = published->content_revision + 1;

			const df_index_folder_snapshot cur_snap = df_index_items_find_snapshot(&self->items, folder_path);
			if (cur_snap.folder == published)
			{
				df_index_folder_release(published);
				published = df_index_items_replace_if(&self->items, folder_path, cur_snap.folder,
				                                      cur_snap.content_revision, folder_node);
			}
			else
			{
				df_index_folder_release(published);
				published = df_index_folder_retain(cur_snap.folder);
			}
			df_index_folder_release(cur_snap.folder);
		}

		if (published != folder_node)
		{
			df_index_folder_release(folder_node);
			const bool content_changed = published != NULL && existing_folder != NULL;
			if (content_changed)
			{
				if (attempt + 1 < 3)
				{
					df_index_folder_release(published);
					continue;
				}
				df_index_state_queue_deferred_validation(self, folder_path, false);
			}
			df_index_state_add_distinct_other_folders(self, (dd_view_string){&folder_path, 1});
			final_result = (df_validate_folder_result){published, false, false, content_changed};
			has_final_result = true;
			break;
		}

		df_index_folder_release(folder_node);
		df_index_items_erase(&self->items,
		                     (dd_view_string){(const dd_string*)removed_folders.p, removed_folders.count});

		if (stale_hashes.count > 0)
		{
			df_array writes;
			df_array_init(&writes, sizeof(df_item_db_write));
			for (size_t si = 0; si < stale_hashes.count; ++si)
			{
				df_item_db_write w;
				df_item_db_write_init(&w, *(const dd_string*)df_array_at(&stale_hashes, si));
				w.clear_hashes = true;
				df_item_db_write* slot = (df_item_db_write*)df_array_push(&writes);
				if (slot != NULL)
				{
					*slot = w;
				}
				else
				{
					df_item_db_write_free(&w);
				}
			}
			df_index_state_enqueue_db_writes(self, &writes);
			df_array_free(&writes);
		}

		final_result = (df_validate_folder_result){published, true, false, false};
		has_final_result = true;
		break;
	}

	if (!has_final_result)
	{
		df_index_state_add_distinct_other_folders(self, (dd_view_string){&folder_path, 1});
		final_result = (df_validate_folder_result){df_index_folder_retain(existing_folder), false, false, false};
	}

	df_index_folder_release(existing_folder);
	df_hash_free(&loaded_from_db);
	df_array_free(&stale_hashes);
	df_hash_free(&owner_stems);
	df_hash_free(&sidecar_exts);
	df_array_free(&sidecars);
	df_array_free(&removed_folders);
	df_array_free(&updated_children);
	df_array_free(&updated_files);
	df_array_free(&fs_files);
	df_array_free(&fs_folders);
	dd_block_free(listing_block, df_alloc());
	return final_result;
}

bool df_needs_scan_impl(const df_index_folder* f, const df_index_file* file, bool thumbnail_needed,
                        bool scan_if_offline)
{
	(void)scan_if_offline;
	if (file->ft != NULL && df_file_type_can_cache(file->ft))
	{
		if (thumbnail_needed)
		{
			return true;
		}
		if (file->has_metadata && file->metadata.xmp.len > 0)
		{
			const df_index_file* xmp_file = df_index_folder_find_file(f, file->metadata.xmp);
			if (xmp_file != NULL && file->metadata_scanned < xmp_file->file_modified)
			{
				return true;
			}
		}
		return file->metadata_scanned < file->file_modified;
	}
	return false;
}

static void publish_progress_snapshot(df_index_state* self, int32_t total, int32_t remaining, bool invalidate)
{
	df_index_progress_snapshot* snap = (df_index_progress_snapshot*)df_shared_alloc(sizeof(df_index_progress_snapshot),
	                                                                                DF_SHARED_INDEX_PROGRESS_SNAPSHOT,
	                                                                                NULL);
	if (snap != NULL)
	{
		snap->index_item_count = total;
		snap->index_item_remaining = remaining;
		df_shared_slot_store(&self->indexing_progress, &snap->shared);
		df_shared_release(&snap->shared);
	}
	if (invalidate)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_VIEW_LAYOUT);
	}
}

void df_index_state_scan_uncached(df_index_state* self, const df_cancel* cancel, uint32_t cancel_gen)
{
	sys_atomic_add_u32(&self->indexing, 1);
	sys_atomic_store_u32(&self->fully_loaded, 0);

	df_array uncached;
	df_array_init(&uncached, sizeof(dd_string));
	bool seek_free = df_face_search_is_enabled(self->faces);
	size_t items_in_index = 0;

	df_array folders;
	df_array_init(&folders, sizeof(df_index_folder_pair));
	(void)df_index_items_all_folders(&self->items, &folders);

	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&folders, fi);
		if (pair->folder != NULL && pair->folder->is_in_collection)
		{
			const size_t before = uncached.count;
			for (size_t i = 0; i < pair->folder->file_count; ++i)
			{
				const df_index_file* file = &pair->folder->files[i];
				if (df_file_type_can_cache(file->ft))
				{
					items_in_index++;
					if (df_needs_scan_impl(pair->folder, file, false, false))
					{
						dd_string* slot = (dd_string*)df_array_push(&uncached);
						if (slot != NULL)
						{
							*slot = combine_interned(pair->path, file->name);
						}
					}
				}
			}
			if (seek_free && uncached.count != before)
			{
				seek_free = df_scan_storage_probe_seek_free(pair->path);
			}
		}
	}
	df_index_folder_pair_array_free(&folders);

	self->stats.index_item_count = (int32_t)items_in_index;
	self->stats.index_item_remaining = (int32_t)uncached.count;
	publish_progress_snapshot(self, self->stats.index_item_count, self->stats.index_item_remaining, true);

	df_scan_io_permit permit;
	memset(&permit, 0, sizeof permit);
	const bool has_permit = uncached.count > 0 &&
	                        df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, seek_free,
	                                                    &permit);
	if (uncached.count > 0 && !has_permit)
	{
		df_array_free(&uncached);
		sys_atomic_add_u32(&self->indexing, UINT32_MAX);
		return;
	}

	df_db_write_batch writes;
	df_db_write_batch_init(&writes, self);
	int32_t scanned_since_progress = 0;

	for (size_t i = 0; i < uncached.count; ++i)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}
		const dd_string id = *(const dd_string*)df_array_at(&uncached, i);
		const df_index_folder* f = df_index_items_find(&self->items, sys_path_folder(id));
		if (f != NULL)
		{
			df_index_state_scan_item(self, f, id, false, false, false, false, 0, false,
			                         df_files_file_type_from_name(sys_path_file_name(id)), false, true, true, &writes,
			                         0);
			df_index_folder_release(f);
		}
		self->stats.index_item_remaining--;
		if (++scanned_since_progress >= 64)
		{
			scanned_since_progress = 0;
			publish_progress_snapshot(self, self->stats.index_item_count, self->stats.index_item_remaining, true);
		}
	}

	df_db_write_batch_free(&writes);
	if (has_permit)
	{
		df_scan_io_permit_release(&permit);
	}
	df_array_free(&uncached);

	self->stats.index_item_remaining = 0;
	publish_progress_snapshot(self, self->stats.index_item_count, 0, false);

	df_index_state_invalidate_view(self, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT);
	const bool fully = !df_cancelled(cancel, cancel_gen) &&
	                   sys_atomic_load_u32(&self->collection_discovery_complete) != 0;
	sys_atomic_store_u32(&self->fully_loaded, fully ? 1u : 0u);
	sys_atomic_add_u32(&self->indexing, UINT32_MAX);
}

dd_status df_index_state_scan_roots(df_index_state* self, const df_index_roots* roots, bool recursive,
                                    bool scan_if_offline, const df_cancel* cancel, uint32_t cancel_gen,
                                    df_array* out_items, df_array* out_unlisted)
{
	df_scan_io_permit permit;
	memset(&permit, 0, sizeof permit);
	if (!df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, false, &permit))
	{
		return DD_CANCELLED;
	}

	dd_status scan_status = DD_OK;
	const int64_t now = sys_utc_now();
	df_array folders_to_scan;
	df_array_init(&folders_to_scan, sizeof(dd_string));
	for (size_t i = 0; i < roots->folders.count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&folders_to_scan);
		if (slot != NULL)
		{
			*slot = *(const dd_string*)df_array_at(&roots->folders, i);
		}
		else
		{
			scan_status = DD_NO_MEMORY;
		}
	}

	bool update_summary = false;
	df_db_write_batch writes;
	df_db_write_batch_init(&writes, self);
	df_hash revisited;
	df_hash_init(&revisited);

	while (folders_to_scan.count > 0 && scan_status == DD_OK)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}

		const dd_string folder_path = *(const dd_string*)df_array_last(&folders_to_scan);
		df_array_remove(&folders_to_scan, folders_to_scan.count - 1);

		if (df_is_excluded(roots, folder_path))
		{
			continue;
		}

		const df_validate_folder_result node = df_index_state_validate_folder(self, folder_path, true, now);
		const uint64_t fkey = df_item_key(folder_path);
		if (node.deferred && !df_hash_get(&revisited, fkey, NULL))
		{
			(void)df_hash_put(&revisited, fkey, 1);
			dd_string* slot = (dd_string*)df_array_insert(&folders_to_scan, 0);
			if (slot != NULL)
			{
				*slot = folder_path;
			}
			else
			{
				scan_status = DD_NO_MEMORY;
			}
			df_index_folder_release(node.folder);
			continue;
		}

		sys_file_info folder_info;
		if (out_unlisted != NULL &&
		    (node.enumeration_failed || node.deferred || node.folder == NULL ||
		     sys_path_info(folder_path, &folder_info, NULL) != DD_OK || folder_info.kind != SYS_KIND_DIRECTORY))
		{
			dd_string* slot = (dd_string*)df_array_push(out_unlisted);
			if (slot != NULL)
			{
				*slot = df_intern(folder_path);
			}
			else
			{
				scan_status = DD_NO_MEMORY;
			}
			df_index_folder_release(node.folder);
			continue;
		}

		if (node.folder == NULL)
		{
			continue;
		}

		for (size_t i = 0; i < node.folder->file_count; ++i)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}
			const df_index_file* file = &node.folder->files[i];
			const dd_string fpath = combine_interned(folder_path, file->name);
			df_index_state_scan_item(self, node.folder, fpath, false, false, false, scan_if_offline, 0, false, file->ft,
			                         false, true, true, &writes, 0);
		}

		const df_index_folder* updated_folder = df_index_items_find(&self->items, folder_path);
		const df_index_folder* src_folder = updated_folder != NULL ? updated_folder : node.folder;
		for (size_t i = 0; i < src_folder->file_count; ++i)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}
			df_folder_scan_item* out = (df_folder_scan_item*)df_array_push(out_items);
			if (out != NULL)
			{
				out->folder = df_intern(folder_path);
				out->item = src_folder->files[i];
			}
			else
			{
				scan_status = DD_NO_MEMORY;
				break;
			}
		}
		df_index_folder_release(updated_folder);

		df_db_write_batch_flush(&writes);

		if (recursive)
		{
			for (size_t ci = 0; ci < node.folder->child_count; ++ci)
			{
				const dd_string child_path = combine_interned(folder_path, node.folder->children[ci]);
				const df_index_folder* cf = df_index_items_find(&self->items, child_path);
				const bool can_rec = (cf == NULL || cf->can_recurse);
				df_index_folder_release(cf);
				if (can_rec)
				{
					dd_string* slot = (dd_string*)df_array_push(&folders_to_scan);
					if (slot != NULL)
					{
						*slot = child_path;
					}
					else
					{
						scan_status = DD_NO_MEMORY;
						break;
					}
				}
			}
		}

		update_summary = update_summary || (node.folder->is_in_collection && node.was_updated);
		df_index_folder_release(node.folder);
	}

	for (size_t i = 0; i < roots->files.count && scan_status == DD_OK; ++i)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}
		const dd_string file_path = *(const dd_string*)df_array_at(&roots->files, i);
		const dd_string folder_path = sys_path_folder(file_path);
		const df_validate_folder_result node = df_index_state_validate_folder(self, folder_path, true, now);
		if (node.enumeration_failed || node.deferred || node.folder == NULL)
		{
			df_index_folder_release(node.folder);
			scan_status = DD_IO;
			break;
		}
		const df_index_file* found_file = df_index_folder_find_file(node.folder, sys_path_file_name(file_path));
		if (found_file != NULL)
		{
			df_index_state_scan_item(self, node.folder, file_path, false, false, false, scan_if_offline, 0, false,
			                         found_file->ft, false, true, true, &writes, 0);
			const df_index_folder* updated_folder = df_index_items_find(&self->items, folder_path);
			const df_index_file* updated_file = updated_folder != NULL
			                                        ? df_index_folder_find_file(updated_folder,
			                                                                    sys_path_file_name(file_path))
			                                        : NULL;
			df_folder_scan_item* out = (df_folder_scan_item*)df_array_push(out_items);
			if (out != NULL)
			{
				out->folder = df_intern(folder_path);
				out->item = updated_file != NULL ? *updated_file : *found_file;
			}
			else
			{
				scan_status = DD_NO_MEMORY;
			}
			df_index_folder_release(updated_folder);
		}
		else
		{
			scan_status = DD_NOT_FOUND;
		}
		df_index_folder_release(node.folder);
	}

	df_db_write_batch_free(&writes);
	df_hash_free(&revisited);
	df_array_free(&folders_to_scan);
	df_scan_io_permit_release(&permit);

	if (update_summary)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
	}
	return scan_status;
}

/* ---- Offline / shell property scanning ----------------------------------------------------------------------- */

uint32_t df_read_cached_file_properties(dd_string path, df_item_metadata* properties_out,
                                        const df_encoded_image** thumbnail_out)
{
	df_shell_properties shell;
	df_shell_properties_init(&shell);
	const uint32_t result = df_read_shell_properties(path, &shell);
	if (result != DF_SHELL_PROPS_OK)
	{
		df_shell_properties_free(&shell);
		return result;
	}

	if (shell.has_album_artist) properties_out->album_artist = df_intern(shell.album_artist);
	if (shell.has_artist) properties_out->artist = df_intern(shell.artist);
	if (shell.has_title) properties_out->title = df_intern(shell.title);
	if (shell.has_genre) properties_out->genre = df_intern(shell.genre);
	if (shell.has_album) properties_out->album = df_intern(shell.album);
	if (shell.has_comment) properties_out->comment = df_intern(shell.comment);
	if (shell.has_year) properties_out->year = (uint16_t)shell.year;
	if (shell.has_track) properties_out->track.x = (int16_t)shell.track;
	if (shell.has_width) properties_out->width = (uint16_t)(shell.width > 0xffffu ? 0xffffu : shell.width);
	if (shell.has_height) properties_out->height = (uint16_t)(shell.height > 0xffffu ? 0xffffu : shell.height);
	if (shell.has_orientation) properties_out->orientation = (dd_orientation)shell.orientation;
	if (shell.has_date_taken && shell.date_taken <= INT64_MAX)
		df_date_pack_add_utc(&properties_out->dates, DF_DATE_SOURCE_SHELL_DATE_TAKEN, (int64_t)shell.date_taken);

	if (shell.keywords.count > 0 && properties_out->tags.len == 0)
	{
		char buf[DF_TAGS_TEXT_CAP];
		buf[0] = '\0';
		for (size_t i = 0; i < shell.keywords.count; ++i)
		{
			if (i > 0)
			{
				(void)df_text_append(dd_slice_of(buf, sizeof buf), df_cs(" "));
			}
			(void)df_text_append(dd_slice_of(buf, sizeof buf), *(const dd_string*)df_array_at(&shell.keywords, i));
		}
		properties_out->tags = df_intern(df_text_of(dd_view_of((const uint8_t*)buf, sizeof buf)));
	}

	if (shell.has_latitude && shell.has_longitude)
	{
		properties_out->coordinate = df_gps_make(shell.latitude, shell.longitude);
	}
	if (shell.thumbnail.count > 0)
	{
		*thumbnail_out = df_load_image_file(df_array_bytes(&shell.thumbnail));
	}

	df_shell_properties_free(&shell);
	return result;
}

uint32_t df_read_shell_thumbnail(dd_string path, ld_size requested_extent, bool allow_network,
                                 const df_encoded_image** thumbnail_out)
{
	df_bgra_pixels pixels;
	df_bgra_pixels_init(&pixels);
	const uint32_t response = df_get_shell_thumbnail(path, requested_extent, allow_network, &pixels);
	if (response != DF_SHELL_PROPS_OK)
	{
		df_bgra_pixels_free(&pixels);
		return response;
	}

	dd_image_view iv;
	memset(&iv, 0, sizeof iv);
	iv.format = DD_PIXEL_BGRA8;
	iv.width = (int32_t)pixels.width;
	iv.height = (int32_t)pixels.height;
	iv.pixels = pixels.pixels.p;
	iv.stride = (ptrdiff_t)pixels.width * 4;

	df_image* surface = df_image_copy(iv);
	df_bgra_pixels_free(&pixels);
	if (surface == NULL)
	{
		return DF_SHELL_PROPS_FAIL;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const df_encoded_image* image = df_files_surface_to_thumbnail(&ff, surface);
	df_files_free(&ff);
	df_image_release(surface);

	if (!df_encoded_image_is_valid(image))
	{
		df_encoded_image_release(image);
		return DF_SHELL_PROPS_FAIL;
	}

	*thumbnail_out = image;
	return DF_SHELL_PROPS_OK;
}

typedef struct df_offline_scan_ctx
{
	df_item_metadata metadata;
	int64_t now;
	int64_t modified_out;
	bool in_collection;
} df_offline_scan_ctx;

static bool offline_scan_update_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	df_offline_scan_ctx* oc = (df_offline_scan_ctx*)ctx;
	oc->modified_out = file->file_modified;
	if (file->has_metadata)
	{
		oc->metadata.sidecars = file->metadata.sidecars;
		oc->metadata.xmp = file->metadata.xmp;
		oc->metadata.media_position = file->metadata.media_position;
	}
	file->metadata_scanned = oc->now;
	file->metadata = oc->metadata;
	file->has_metadata = true;
	file->search_presence = df_item_metadata_calc_search_presence(&file->metadata);
	if (file->duplicates.count > 1) file->search_presence |= DF_PRESENCE_DUPLICATES;
	if (file->crc32c != 0) file->search_presence |= DF_PRESENCE_CRC32C;
	oc->in_collection = clone->is_in_collection;
	return true;
}

void df_index_state_scan_offline_item(df_index_state* self, const df_index_folder* folder, dd_string file_path,
                                      bool thumbnail_needed, uint64_t item_key, bool publish_to_item,
                                      const df_index_file* file, int64_t now, bool invalidate_summary,
                                      uint64_t thumbnail_generation)
{
	(void)folder;
	const bool want_thumb = thumbnail_needed && publish_to_item;

	df_offline_scan_ctx oc;
	oc.metadata = df_item_metadata_empty();
	oc.now = now;
	oc.modified_out = 0;
	oc.in_collection = false;

	const df_encoded_image* shell_thumbnail = NULL;
	const uint32_t resp = df_read_cached_file_properties(file_path, &oc.metadata, &shell_thumbnail);

	oc.metadata.file_name = df_intern(sys_path_file_name(file_path));
	if (file->ft != NULL && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_VIDEO_METADATA))
	{
		const dd_string folder_path = sys_path_folder(file_path);
		df_derive_name_values(&oc.metadata, path_stem(oc.metadata.file_name), sys_path_file_name(folder_path),
		                      sys_path_file_name(sys_path_folder(folder_path)),
		                      df_index_state_library_kind_of(self, folder_path));
	}

	df_item_db_write write;
	df_item_db_write_init(&write, file_path);
	write.has_metadata_scanned = true;
	write.metadata_scanned = now;

	const df_encoded_image* thumbnail_image = NULL;

	if (resp == DF_SHELL_PROPS_OK)
	{
		sys_atomic_add_u32(&self->scanning_items, 1);

		if (df_encoded_image_is_valid(shell_thumbnail))
		{
			thumbnail_image = df_encoded_image_retain(shell_thumbnail);
			const ld_size max_extent = df_setting()->thumbnail_max_dimension;
			const ld_size thumb_extent = thumbnail_image->dimensions;

			if (max_extent.width < thumb_extent.width || max_extent.height < thumb_extent.height)
			{
				df_files ff;
				(void)df_files_init(&ff);
				df_image* surf = df_files_image_to_surface(&ff, thumbnail_image, max_extent, false, NULL, 0,
				                                           DF_DECODE_INTENT_THUMBNAIL);
				const df_encoded_image* scaled = surf != NULL ? df_files_surface_to_thumbnail(&ff, surf) : NULL;
				df_image_release(surf);
				df_files_free(&ff);
				df_encoded_image_release(thumbnail_image);
				thumbnail_image = scaled;
			}

			if (df_encoded_image_is_valid(thumbnail_image) && thumbnail_image->len < DF_THUMBNAIL_MAX_BYTES)
			{
				write.thumb = df_encoded_image_retain(thumbnail_image);
				write.has_thumb_scanned = true;
				write.thumb_scanned = file->file_modified;
			}
			else
			{
				df_encoded_image_release(thumbnail_image);
				thumbnail_image = NULL;
			}
		}
		else if (want_thumb)
		{
			df_index_state_publish_thumbnail_failure(self, item_key, file_path, thumbnail_generation);
		}

		df_encoded_image_release(shell_thumbnail);

		const bool published = df_index_items_update_file(&self->items, file_path, offline_scan_update_cb, &oc, true);
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);

		if (!published)
		{
			df_encoded_image_release(thumbnail_image);
			df_item_db_write_free(&write);
			return;
		}

		write.has_modified = true;
		write.modified = oc.modified_out;
		write.has_md = true;
		write.md = oc.metadata;

		if (publish_to_item && df_encoded_image_is_valid(thumbnail_image))
		{
			df_index_state_publish_thumbnail(self, item_key, file_path, thumbnail_image, NULL, oc.modified_out,
			                                 thumbnail_generation, false, true, NULL);
		}
		df_encoded_image_release(thumbnail_image);
	}
	else
	{
		df_encoded_image_release(shell_thumbnail);
		const bool published = df_index_items_update_file(&self->items, file_path, offline_scan_update_cb, &oc, true);
		if (!published)
		{
			df_item_db_write_free(&write);
			return;
		}

		write.has_modified = true;
		write.modified = oc.modified_out;
		write.has_md = true;
		write.md = oc.metadata;

		if (want_thumb)
		{
			df_index_state_publish_thumbnail_failure(self, item_key, file_path, thumbnail_generation);
		}
	}

	df_index_state_enqueue_db_write(self, &write);

	if (invalidate_summary && oc.in_collection)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
	}
}

/* ---- Accessors, state queries, and small helpers ------------------------------------------------------------- */

void df_index_state_cache_load_complete(df_index_state* self)
{
	if (self == NULL)
	{
		return;
	}
	sys_atomic_store_u32(&self->cache_items_loaded, 1u);
	sys_event_set(&self->cache_loaded_event);
}

bool df_index_state_wait_cache_loaded(df_index_state* self)
{
	while (sys_atomic_load_u32(&self->cache_items_loaded) == 0u)
	{
		if (df_app_is_closing())
		{
			return false;
		}
		/* A timeout only wakes the wait to look at closing again. */
		(void)sys_event_wait(&self->cache_loaded_event, 100);
	}
	return !df_app_is_closing();
}

void df_index_state_take_db_writes(df_index_state* self, df_array* out_writes)
{
	if (self == NULL || out_writes == NULL)
	{
		return;
	}
	df_handoff_queue_take_all(&self->db_writes, out_writes);
}

void df_index_state_record_item_saved(df_index_state* self)
{
	if (self != NULL)
	{
		self->stats.items_saved++;
	}
}

void df_index_state_record_thumb_saved(df_index_state* self)
{
	if (self != NULL)
	{
		self->stats.thumbs_saved++;
	}
}

void df_index_state_set_database_stats(df_index_state* self, uint64_t size, dd_string path)
{
	if (self == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&self->stats.database_size_lock);
	self->stats.database.size = size;
	(void)df_path_copy(dd_slice_of(self->stats.database.path, sizeof self->stats.database.path), path);
	sys_mutex_unlock_exclusive(&self->stats.database_size_lock);
}

void df_index_state_get_database_stats(df_index_state* self, df_index_database_stats* out)
{
	sys_mutex_lock_shared(&self->stats.database_size_lock);
	*out = self->stats.database;
	sys_mutex_unlock_shared(&self->stats.database_size_lock);
}

void df_index_state_set_load_ms(df_index_state* self, int32_t ms)
{
	if (self != NULL)
	{
		self->stats.index_load_ms = ms;
	}
}

struct df_face_search* df_index_state_faces(df_index_state* self)
{
	return self != NULL ? self->faces : NULL;
}

void df_index_state_searching_inc(df_index_state* self)
{
	if (self != NULL)
	{
		sys_atomic_add_u32(&self->searching, 1u);
	}
}

void df_index_state_searching_dec(df_index_state* self)
{
	if (self != NULL)
	{
		sys_atomic_add_u32(&self->searching, UINT32_MAX);
	}
}

bool df_index_state_is_indexing(const df_index_state* self)
{
	return self != NULL && sys_atomic_load_u32(&self->indexing) > 0u;
}

bool df_index_state_is_init_complete(const df_index_state* self)
{
	return self != NULL && sys_atomic_load_u32(&self->cache_items_loaded) != 0u &&
	       sys_atomic_load_u32(&self->folders_indexed) != 0u;
}

bool df_index_state_is_fully_loaded(const df_index_state* self)
{
	return self != NULL && sys_atomic_load_u32(&self->fully_loaded) != 0u;
}

df_index_progress df_index_state_indexing_progress(df_index_state* self)
{
	df_index_progress p = {0, 0};
	if (self == NULL)
	{
		return p;
	}
	const df_index_progress_snapshot* snap = (const df_index_progress_snapshot*)df_shared_slot_load(
		&self->indexing_progress);
	if (snap != NULL)
	{
		p.index_item_count = snap->index_item_count;
		p.index_item_remaining = snap->index_item_remaining;
		df_shared_release(&snap->shared);
	}
	return p;
}

bool df_index_state_finding_duplicates(df_index_state* self)
{
	if (self == NULL)
	{
		return false;
	}
	sys_mutex_lock_exclusive(&self->predictions_lock);
	const bool pending = self->predictions_made != self->predictions_generation;
	sys_mutex_unlock_exclusive(&self->predictions_lock);
	return pending || sys_atomic_load_u32(&self->phash_batches) > 0u;
}

void df_index_state_duplicates_listed_empty(df_index_state* self)
{
	if (self != NULL)
	{
		sys_atomic_store_u32(&self->duplicates_settled, 0u);
	}
}

static void copy_string_array(df_array* dst, const df_array* src)
{
	if (dst->stride == 0)
	{
		df_array_init(dst, sizeof(dd_string));
	}
	else
	{
		df_array_clear(dst);
	}
	for (size_t i = 0; i < src->count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(dst);
		if (slot != NULL)
		{
			*slot = *(const dd_string*)df_array_at(src, i);
		}
	}
}

void df_index_state_index_roots_get(df_index_state* self, df_index_roots* out)
{
	if (self == NULL || out == NULL)
	{
		return;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	copy_string_array(&out->folders, &self->summary.roots.folders);
	copy_string_array(&out->files, &self->summary.roots.files);
	copy_string_array(&out->excludes, &self->summary.roots.excludes);
	copy_string_array(&out->exclude_wildcards, &self->summary.roots.exclude_wildcards);
	sys_mutex_unlock_shared(&self->summary_rw);
}

dd_status df_index_state_roots_without_subfolders(df_index_state* self, df_array* out_folders)
{
	if (self == NULL || out_folders == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	for (size_t i = 0; i < self->summary.roots_without_subfolders.count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(out_folders);
		if (slot == NULL)
		{
			sys_mutex_unlock_shared(&self->summary_rw);
			return DD_NO_MEMORY;
		}
		*slot = *(const dd_string*)df_array_at(&self->summary.roots_without_subfolders, i);
	}
	sys_mutex_unlock_shared(&self->summary_rw);
	return DD_OK;
}

bool df_index_state_has_index_roots(df_index_state* self)
{
	if (self == NULL)
	{
		return false;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const bool has = self->summary.roots.folders.count > 0;
	sys_mutex_unlock_shared(&self->summary_rw);
	return has;
}

dd_status df_index_state_all_indexed_items(df_index_state* self, df_array* out_paths)
{
	if (self == NULL || out_paths == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_array folders;
	df_array_init(&folders, sizeof(df_index_folder_pair));
	const dd_status st = df_index_items_all_folders(&self->items, &folders);
	if (st != DD_OK)
	{
		df_index_folder_pair_array_free(&folders);
		return st;
	}
	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&folders, fi);
		if (pair->folder == NULL)
		{
			continue;
		}
		for (size_t i = 0; i < pair->folder->file_count; ++i)
		{
			dd_string* slot = (dd_string*)df_array_push(out_paths);
			if (slot == NULL)
			{
				df_index_folder_pair_array_free(&folders);
				return DD_NO_MEMORY;
			}
			*slot = combine_interned(pair->path, pair->folder->files[i].name);
		}
	}
	df_index_folder_pair_array_free(&folders);
	return DD_OK;
}

static bool forget_cached_metadata_cb(void* ctx, df_index_folder* clone)
{
	(void)ctx;
	df_index_file* files = df_index_folder_files_to_fill(clone);
	for (size_t i = 0; i < clone->file_count; ++i)
	{
		files[i].metadata_scanned = 0;
	}
	df_index_folder_reset_search_presence(clone);
	return true;
}

void df_index_state_forget_cached_metadata(df_index_state* self)
{
	if (self == NULL)
	{
		return;
	}
	df_array folders;
	df_array_init(&folders, sizeof(df_index_folder_pair));
	if (df_index_items_all_folders(&self->items, &folders) == DD_OK)
	{
		for (size_t i = 0; i < folders.count; ++i)
		{
			const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&folders, i);
			(void)df_index_items_update_folder(&self->items, pair->path, forget_cached_metadata_cb, NULL, false);
		}
	}
	df_index_folder_pair_array_free(&folders);
	sys_atomic_store_u32(&self->fully_loaded, 0u);
}

dd_status df_index_state_all_folders(df_index_state* self, df_array* out_folders)
{
	if (self == NULL || out_folders == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_array pairs;
	df_array_init(&pairs, sizeof(df_index_folder_pair));
	const dd_status st = df_index_items_all_folders(&self->items, &pairs);
	if (st != DD_OK)
	{
		df_index_folder_pair_array_free(&pairs);
		return st;
	}
	for (size_t i = 0; i < pairs.count; ++i)
	{
		const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&pairs, i);
		df_search_index_folder_item* dst = (df_search_index_folder_item*)df_array_push(out_folders);
		if (dst == NULL)
		{
			df_index_folder_pair_array_free(&pairs);
			return DD_NO_MEMORY;
		}
		dst->path = pair->path;
		dst->node = df_index_folder_retain(pair->folder);
	}
	df_index_folder_pair_array_free(&pairs);
	return DD_OK;
}

const df_index_folder* df_index_state_find_folder(df_index_state* self, dd_string path)
{
	if (self == NULL)
	{
		return NULL;
	}
	return df_index_items_find(&self->items, path);
}

static bool set_exact_dup_group_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	(void)clone;
	const uint32_t group = *(const uint32_t*)ctx;
	if (file->exact_duplicate_group == group)
	{
		return false;
	}
	file->exact_duplicate_group = group;
	return true;
}

bool df_index_state_set_exact_duplicate_group(df_index_state* self, dd_string path, uint32_t group)
{
	if (self == NULL)
	{
		return false;
	}
	return df_index_items_update_file(&self->items, path, set_exact_dup_group_cb, &group, false);
}

static bool set_dup_info_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	const df_duplicate_info info = *(const df_duplicate_info*)ctx;
	if (df_duplicate_info_eq(file->duplicates, info))
	{
		return false;
	}
	file->duplicates = info;
	df_index_file_calc_search_presence(file);
	df_index_folder_reset_search_presence(clone);
	return true;
}

bool df_index_state_set_duplicate_info(df_index_state* self, dd_string path, df_duplicate_info info)
{
	if (self == NULL)
	{
		return false;
	}
	return df_index_items_update_file(&self->items, path, set_dup_info_cb, &info, false);
}

bool df_index_state_scan_io_start(df_index_state* self)
{
	if (self == NULL || df_app_is_closing())
	{
		return false;
	}
	sys_atomic_add_u32(&self->scanning_items, 1u);
	return true;
}

void df_index_state_scan_io_end(df_index_state* self)
{
	if (self != NULL)
	{
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
	}
}

bool df_index_find_item_record(df_index_state* self, dd_string path, df_item* out)
{
	if (self == NULL || out == NULL || path.len == 0)
	{
		return false;
	}
	const dd_string folder_path = sys_path_folder(path);
	const df_index_folder* folder = df_index_items_find(&self->items, folder_path);
	if (folder != NULL)
	{
		const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(path));
		if (file != NULL)
		{
			populate_df_item_from_file(out, df_item_key(path), folder, file, NULL);
			df_index_folder_release(folder);
			return true;
		}
		df_index_folder_release(folder);
	}
	const df_index_folder* as_folder = df_index_items_find(&self->items, path);
	if (as_folder != NULL)
	{
		memset(out, 0, sizeof *out);
		out->key = df_item_key(path);
		out->folder = as_folder;
		out->name = sys_path_file_name(path);
		out->ft = &df_file_type_folder;
		out->flags = DF_ITEM_FOLDER | (as_folder->is_in_collection ? DF_ITEM_IN_COLLECTION : 0u);
		out->file_created = as_folder->created;
		out->modified = as_folder->modified;
		return true;
	}
	return false;
}

bool df_index_state_is_sidecar_of(df_index_state* self, dd_string main_path, dd_string sidecar_path)
{
	if (self == NULL || main_path.len == 0 || sidecar_path.len == 0)
	{
		return false;
	}
	if (!df_text_ieq(sys_path_folder(main_path), sys_path_folder(sidecar_path)))
	{
		return false;
	}
	df_index_file file;
	if (!df_index_state_find_item(self, main_path, &file) || !file.has_metadata || file.metadata.sidecars.len == 0)
	{
		return false;
	}
	const dd_string target = sys_path_file_name(sidecar_path);
	const size_t count = txt_str_split_count(file.metadata.sidecars, true, NULL);
	if (count == 0)
	{
		return false;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 1024);
	dd_string* parts = (dd_string*)dd_arena_alloc(&scratch, count * sizeof(dd_string), _Alignof(dd_string));
	size_t actual = 0;
	bool matched = false;
	if (parts != NULL &&
	    txt_str_split(file.metadata.sidecars, true, NULL, dd_slice_string_make(parts, count), &actual) == DD_OK)
	{
		for (size_t i = 0; i < actual; ++i)
		{
			if (df_text_ieq(parts[i], target))
			{
				matched = true;
				break;
			}
		}
	}
	dd_arena_free(&scratch);
	return matched;
}

df_preview_key df_index_preview_key(df_index_state* index, dd_string path)
{
	df_index_file file;
	if (index == NULL || path.len == 0 || !df_index_state_find_item(index, path, &file) || file.ft == NULL)
	{
		return (df_preview_key){0};
	}
	return (df_preview_key){.path = path,
	                        .revision = df_index_file_revision_of(&file),
	                        .xmp = file.has_metadata ? file.metadata.xmp : df_string_empty(),
	                        .ft = file.ft,
	                        .orientation = file.has_metadata ? file.metadata.orientation : DD_ORIENTATION_TOP_LEFT,
	                        .offline = (file.flags & DF_INDEX_ITEM_IS_OFFLINE) != 0,
	                        .rotated = df_setting()->show_rotated};
}

bool df_preview_key_eq(df_preview_key a, df_preview_key b)
{
	return df_index_file_revision_eq(a.revision, b.revision) && a.ft == b.ft && a.orientation == b.orientation &&
	       a.offline == b.offline && a.rotated == b.rotated && dd_string_eq(a.path, b.path) &&
	       dd_string_eq(a.xmp, b.xmp);
}

typedef struct df_preview_job
{
	df_ui_parcel parcel;
	df_preview_key key;
	uint64_t request;
	df_preview_ready* ready;
	const df_encoded_image* encoded;
	const df_image* image;
} df_preview_job;

static void preview_done(df_ui_parcel* parcel)
{
	df_preview_job* job = (df_preview_job*)parcel;
	LD_CHECK(df_is_ui_thread());
	job->ready(job->request, job->key, job->image);
	df_encoded_image_release(job->encoded);
	df_image_release(job->image);
	dd_free(df_alloc(), job, sizeof *job);
}

static void preview_return(void* block)
{
	df_preview_job* job = block;
	df_ui_post_parcel(&job->parcel, preview_done);
}

static const ld_size preview_extent = {256, 256};

static void preview_finish(df_preview_job* job, df_files* ff, const df_image* image, dd_orientation orientation)
{
	const df_image* fitted = df_files_fit_within(ff, image, preview_extent);
	const draw_simple_transform turn = job->key.rotated ? draw_orientation_transform(orientation) : DRAW_SIMPLE_NONE;
	if (fitted == NULL || turn == DRAW_SIMPLE_NONE)
	{
		job->image = fitted;
		return;
	}
	const bool swap = draw_simple_transform_swaps(turn);
	const int32_t w = fitted->pixels.width;
	const int32_t h = fitted->pixels.height;
	df_image* turned = df_image_create(fitted->pixels.format, swap ? h : w, swap ? w : h);
	if (turned != NULL && draw_surface_transform(df_image_view(fitted), turn, turned->pixels) == DD_OK)
	{
		job->image = turned;
	}
	else
	{
		df_image_release(turned);
	}
	df_image_release(fitted);
}

static void preview_read(void* block)
{
	df_preview_job* job = block;
	const df_preview_key key = job->key;
	df_files ff;
	if (df_files_init(&ff) == DD_OK)
	{
		if (key.offline)
		{
			const df_encoded_image* shell = NULL;
			if (df_read_shell_thumbnail(key.path, preview_extent, true, &shell) == DF_SHELL_PROPS_OK &&
			    df_encoded_image_is_valid(shell))
			{
				const df_image* image = df_files_image_to_surface(&ff, shell, preview_extent, false, NULL, 0,
				                                                  DF_DECODE_INTENT_THUMBNAIL);
				preview_finish(job, &ff, image, shell->orientation);
				df_image_release(image);
			}
			df_encoded_image_release(shell);
		}
		else
		{
			df_file_scan_result scan = df_files_scan_file(&ff, key.path, true, key.ft, key.xmp, preview_extent,
			                                              LF_SCAN_INTENT_INDEX, false);
			const df_encoded_image* encoded = df_encoded_image_is_valid(scan.thumbnail_image) ? scan.thumbnail_image
			                                                                                  : scan.cover_art;
			const df_image* decoded = scan.thumbnail_surface == NULL && df_encoded_image_is_valid(encoded)
			                              ? df_files_image_to_surface(&ff, encoded, preview_extent, false, NULL, 0,
			                                                          DF_DECODE_INTENT_THUMBNAIL)
			                              : NULL;
			preview_finish(job, &ff, decoded != NULL ? decoded : scan.thumbnail_surface,
			               scan.thumbnail_orientation_applied ? DD_ORIENTATION_TOP_LEFT : scan.orientation);
			df_image_release(decoded);
			df_file_scan_result_free(&scan);
		}
		df_files_free(&ff);
	}
	preview_return(job);
}

static void preview_decode(void* block)
{
	df_preview_job* job = block;
	df_files ff;
	if (df_files_init(&ff) == DD_OK)
	{
		const df_image* image = df_files_image_to_surface(&ff, job->encoded, preview_extent, false, NULL, 0,
		                                                  DF_DECODE_INTENT_THUMBNAIL);
		preview_finish(job, &ff, image, job->key.orientation);
		df_image_release(image);
		df_files_free(&ff);
	}
	if (job->image != NULL)
	{
		preview_return(job);
	}
	else
	{
		/* A corrupt cache entry is a miss. A refusal returns the empty job to the UI. */
		(void)df_async_post_owned(DF_QUEUE_SCAN_DISPLAYED_ITEMS, preview_read, job, preview_return);
	}
}

static void preview_lookup(void* block)
{
	df_preview_job* job = block;
	const df_database* db = df_app_database();
	if (df_database_is_open(db))
	{
		df_db_thumbnail cached = df_database_load_thumbnail(db, job->key.path);
		if (cached.last_indexed == job->key.revision.modified)
		{
			job->encoded = df_encoded_image_retain(df_encoded_image_is_valid(cached.thumb) ? cached.thumb
			                                                                               : cached.cover_art);
		}
		df_db_thumbnail_free(&cached);
		if (df_encoded_image_is_valid(job->encoded))
		{
			(void)df_async_post_owned(DF_QUEUE_THUMBNAIL_DECODE, preview_decode, job, preview_return);
			return;
		}
	}
	(void)df_async_post_owned(DF_QUEUE_SCAN_DISPLAYED_ITEMS, preview_read, job, preview_return);
}

void df_index_request_preview(df_preview_key key, uint64_t request, df_preview_ready* ready)
{
	LD_CHECK(df_is_ui_thread());
	df_preview_job* job = dd_alloc(df_alloc(), sizeof *job);
	if (job == NULL)
	{
		ready(request, key, NULL);
		return;
	}
	*job = (df_preview_job){.key = key, .request = request, .ready = ready};
	if (df_async_mode_now() != DF_ASYNC_THREADS && df_async_test_database() == NULL)
	{
		(void)df_async_post_owned(DF_QUEUE_SCAN_DISPLAYED_ITEMS, preview_read, job, preview_return);
		return;
	}
	(void)df_async_post_owned(DF_QUEUE_DATABASE, preview_lookup, job, preview_return);
}
