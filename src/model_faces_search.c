// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Face search's store and scan - the blocks every picture's faces are kept in, similarity over them,
// the scan that reads the collection's pictures for faces, a metadata write's new stamp put on a picture's record,
// the faces a picture shows and whom each is, and the face book's changes handed to the face database. Owned by
// docs/faces.md; the people, unknown and hidden faces made over the store and the book are in
// model_faces_groups.c.

#include "model_faces_search.h"

#include "app.h"
#include "app_settings.h"
#include "av_format.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "model_db.h"
#include "model_index.h"
#include "model_items.h"
#include "ui_view.h"

#include <math.h>
#include <stdio.h>

/* ---- Entry scaling ------------------------------------------------------------------------------------------- */

static const double DF_ENTRY_SCALE = 16384.0;

static int16_t entry_value(double v)
{
	const int64_t r = llround(v * DF_ENTRY_SCALE);
	return (int16_t)df_clamp_i32((int32_t)r, -32768, 32767);
}

df_rectd df_face_entry_bounds(const df_face_entry* e)
{
	df_rectd r;
	r.x = (double)e->box[0] / DF_ENTRY_SCALE;
	r.y = (double)e->box[1] / DF_ENTRY_SCALE;
	r.width = (double)e->box[2] / DF_ENTRY_SCALE;
	r.height = (double)e->box[3] / DF_ENTRY_SCALE;
	return r;
}

df_pointd df_face_entry_mark(const df_face_entry* e, int32_t i)
{
	df_pointd p;
	p.x = (double)e->marks[i * 2] / DF_ENTRY_SCALE;
	p.y = (double)e->marks[i * 2 + 1] / DF_ENTRY_SCALE;
	return p;
}

bool df_picture_run_is_current(const df_picture_run* run)
{
	return sys_atomic_load_u32(&run->retired) == 0;
}

/* ---- The face store ------------------------------------------------------------------------------------------ */

typedef struct df_face_block
{
	int8_t values[DF_FACE_STORE_BLOCK_SIZE][DF_FACES_VECTOR_SIZE];
	float scales[DF_FACE_STORE_BLOCK_SIZE];
	df_face_entry entries[DF_FACE_STORE_BLOCK_SIZE];
} df_face_block;

typedef struct df_run_block
{
	df_picture_run runs[DF_FACE_STORE_BLOCK_SIZE];
} df_run_block;

typedef struct df_run_dismissed_entry
{
	uint32_t run;
	df_array lists; /* df_array of dd_string (interned) */
} df_run_dismissed_entry;

typedef struct df_run_seen_entry
{
	uint32_t run;
	df_array lists; /* df_array of df_faces_time_span */
} df_run_seen_entry;

struct df_face_store
{
	df_shared shared; /* kind DF_SHARED_FACE_STORE */
	uintptr_t* face_blocks;
	uintptr_t* run_blocks;
	df_array owned_faces; /* df_face_block* */
	df_array owned_runs;  /* df_run_block* */
	uint32_t face_count;  /* atomic */
	uint32_t run_count;   /* atomic */
	sys_mutex gen_lock;
	uint64_t generation;

	sys_mutex paths_rw;
	uint32_t* path_slots; /* open addressing by df_item_key(path): run + 1, the last run each path had; 0 is empty */
	size_t path_capacity; /* a power of two, or 0 */
	size_t path_count;
	df_array dismissed;    /* df_run_dismissed_entry */
	df_hash dismissed_map; /* (run + 1) -> index in dismissed */
	df_array seen;         /* df_run_seen_entry */
	df_hash seen_map;      /* (run + 1) -> index in seen */
};

static void free_dismissed_entry(df_run_dismissed_entry* e)
{
	for (size_t i = 0; i < e->lists.count; ++i)
	{
		df_array_free((df_array*)df_array_at(&e->lists, i));
	}
	df_array_free(&e->lists);
}

static void free_seen_entry(df_run_seen_entry* e)
{
	for (size_t i = 0; i < e->lists.count; ++i)
	{
		df_array_free((df_array*)df_array_at(&e->lists, i));
	}
	df_array_free(&e->lists);
}

static void face_store_release_fn(df_shared* s)
{
	df_face_store* store = (df_face_store*)(void*)s;
	const dd_allocator* alloc = s->alloc;

	for (size_t i = 0; i < store->owned_faces.count; ++i)
	{
		df_face_block* b = *(df_face_block**)df_array_at(&store->owned_faces, i);
		alloc->free(alloc->ctx, b, sizeof(df_face_block));
	}
	df_array_free(&store->owned_faces);

	for (size_t i = 0; i < store->owned_runs.count; ++i)
	{
		df_run_block* b = *(df_run_block**)df_array_at(&store->owned_runs, i);
		alloc->free(alloc->ctx, b, sizeof(df_run_block));
	}
	df_array_free(&store->owned_runs);

	if (store->face_blocks != NULL)
	{
		alloc->free(alloc->ctx, store->face_blocks, DF_FACE_STORE_MAX_BLOCKS * sizeof(uintptr_t));
	}
	if (store->run_blocks != NULL)
	{
		alloc->free(alloc->ctx, store->run_blocks, DF_FACE_STORE_MAX_BLOCKS * sizeof(uintptr_t));
	}

	if (store->path_slots != NULL)
	{
		alloc->free(alloc->ctx, store->path_slots, store->path_capacity * sizeof(uint32_t));
	}
	for (size_t i = 0; i < store->dismissed.count; ++i)
	{
		free_dismissed_entry((df_run_dismissed_entry*)df_array_at(&store->dismissed, i));
	}
	df_array_free(&store->dismissed);
	df_hash_free(&store->dismissed_map);

	for (size_t i = 0; i < store->seen.count; ++i)
	{
		free_seen_entry((df_run_seen_entry*)df_array_at(&store->seen, i));
	}
	df_array_free(&store->seen);
	df_hash_free(&store->seen_map);
}

df_face_store* df_face_store_create(void)
{
	df_face_store* store = (df_face_store*)(void*)df_shared_alloc(sizeof(df_face_store), DF_SHARED_FACE_STORE,
	                                                              face_store_release_fn);
	if (store == NULL)
	{
		return NULL;
	}
	const dd_allocator* alloc = store->shared.alloc;
	const size_t ptr_bytes = DF_FACE_STORE_MAX_BLOCKS * sizeof(uintptr_t);
	store->face_blocks = (uintptr_t*)alloc->alloc(alloc->ctx, ptr_bytes);
	store->run_blocks = (uintptr_t*)alloc->alloc(alloc->ctx, ptr_bytes);
	if (store->face_blocks == NULL || store->run_blocks == NULL)
	{
		df_face_store_release(store);
		return NULL;
	}
	memset(store->face_blocks, 0, ptr_bytes);
	memset(store->run_blocks, 0, ptr_bytes);

	df_array_init(&store->owned_faces, sizeof(df_face_block*));
	df_array_init(&store->owned_runs, sizeof(df_run_block*));
	store->generation = 1;
	df_array_init(&store->dismissed, sizeof(df_run_dismissed_entry));
	df_hash_init(&store->dismissed_map);
	df_array_init(&store->seen, sizeof(df_run_seen_entry));
	df_hash_init(&store->seen_map);
	store->owned_faces.alloc = alloc;
	store->owned_runs.alloc = alloc;
	return store;
}

const df_face_store* df_face_store_retain(const df_face_store* store)
{
	return (const df_face_store*)(const void*)df_shared_retain(store != NULL ? &store->shared : NULL);
}

void df_face_store_release(const df_face_store* store)
{
	df_shared_release(store != NULL ? &store->shared : NULL);
}

static df_face_block* store_ensure_face_block(df_face_store* store, uint32_t index)
{
	const uint32_t block = index >> DF_FACE_STORE_BLOCK_BITS;
	uintptr_t ptr = sys_atomic_load_uptr(&store->face_blocks[block]);
	if (ptr == 0)
	{
		const dd_allocator* alloc = store->shared.alloc;
		df_face_block* made = (df_face_block*)alloc->alloc(alloc->ctx, sizeof(df_face_block));
		if (made == NULL)
		{
			return NULL;
		}
		memset(made, 0, sizeof *made);
		df_face_block** slot = (df_face_block**)df_array_push(&store->owned_faces);
		if (slot == NULL)
		{
			alloc->free(alloc->ctx, made, sizeof(df_face_block));
			return NULL;
		}
		*slot = made;
		ptr = (uintptr_t)made;
		sys_atomic_store_uptr(&store->face_blocks[block], ptr);
	}
	return (df_face_block*)ptr;
}

static df_run_block* store_ensure_run_block(df_face_store* store, uint32_t r)
{
	const uint32_t block = r >> DF_FACE_STORE_BLOCK_BITS;
	uintptr_t ptr = sys_atomic_load_uptr(&store->run_blocks[block]);
	if (ptr == 0)
	{
		const dd_allocator* alloc = store->shared.alloc;
		df_run_block* made = (df_run_block*)alloc->alloc(alloc->ctx, sizeof(df_run_block));
		if (made == NULL)
		{
			return NULL;
		}
		memset(made, 0, sizeof *made);
		df_run_block** slot = (df_run_block**)df_array_push(&store->owned_runs);
		if (slot == NULL)
		{
			alloc->free(alloc->ctx, made, sizeof(df_run_block));
			return NULL;
		}
		*slot = made;
		ptr = (uintptr_t)made;
		sys_atomic_store_uptr(&store->run_blocks[block], ptr);
	}
	return (df_run_block*)ptr;
}

static df_picture_run* store_run_at_writer(df_face_store* store, uint32_t r)
{
	df_run_block* rb = (df_run_block*)sys_atomic_load_uptr(&store->run_blocks[r >> DF_FACE_STORE_BLOCK_BITS]);
	return &rb->runs[r & (DF_FACE_STORE_BLOCK_SIZE - 1u)];
}

/* The slot of slots that holds key's run, or the empty one it would take. slots has room. */
static size_t path_slot_of(const df_face_store* store, const uint32_t* slots, size_t capacity, uint64_t key)
{
	size_t i = (size_t)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 32) & (capacity - 1u);
	while (slots[i] != 0 && df_item_key(df_interned_text(df_face_store_run(store, slots[i] - 1u)->path)) != key)
	{
		i = (i + 1u) & (capacity - 1u);
	}
	return i;
}

/* Makes room for one more path. The writer alone changes the table, so it builds the larger one without the lock and
   takes that only to swap them. */
static bool store_reserve_path_slot(df_face_store* store)
{
	if ((store->path_count + 1u) * 4u <= store->path_capacity * 3u)
	{
		return true;
	}
	const dd_allocator* alloc = store->shared.alloc;
	const size_t capacity = store->path_capacity == 0 ? 64u : store->path_capacity * 2u;
	uint32_t* slots = (uint32_t*)alloc->alloc(alloc->ctx, capacity * sizeof(uint32_t));
	if (slots == NULL)
	{
		return false;
	}
	memset(slots, 0, capacity * sizeof(uint32_t));
	for (size_t i = 0; i < store->path_capacity; ++i)
	{
		const uint32_t run = store->path_slots[i];
		if (run != 0)
		{
			const uint64_t key = df_item_key(df_interned_text(df_face_store_run(store, run - 1u)->path));
			slots[path_slot_of(store, slots, capacity, key)] = run;
		}
	}

	uint32_t* old = store->path_slots;
	const size_t old_capacity = store->path_capacity;
	sys_mutex_lock_exclusive(&store->paths_rw);
	store->path_slots = slots;
	store->path_capacity = capacity;
	sys_mutex_unlock_exclusive(&store->paths_rw);
	if (old != NULL)
	{
		alloc->free(alloc->ctx, old, old_capacity * sizeof(uint32_t));
	}
	return true;
}

bool df_face_store_add(df_face_store* store, dd_string path, const df_faces_record* record)
{
	const uint32_t first = sys_atomic_load_u32(&store->face_count);
	const uint32_t r = sys_atomic_load_u32(&store->run_count);
	const uint32_t count = (uint32_t)df_min_size(record->faces.count, UINT16_MAX);

	if (((first + count) >> DF_FACE_STORE_BLOCK_BITS) >= DF_FACE_STORE_MAX_BLOCKS ||
	    (r >> DF_FACE_STORE_BLOCK_BITS) >= DF_FACE_STORE_MAX_BLOCKS)
	{
		return false;
	}

	const df_faces_found_face* faces = (const df_faces_found_face*)record->faces.p;
	for (uint32_t i = 0; i < count; ++i)
	{
		const uint32_t face = first + i;
		df_face_block* block = store_ensure_face_block(store, face);
		if (block == NULL)
		{
			return false;
		}
		const uint32_t slot = face & (DF_FACE_STORE_BLOCK_SIZE - 1u);
		const df_faces_found_face* f = &faces[i];

		df_face_entry* e = &block->entries[slot];
		e->box[0] = entry_value(f->box.x);
		e->box[1] = entry_value(f->box.y);
		e->box[2] = entry_value(f->box.width);
		e->box[3] = entry_value(f->box.height);
		for (int32_t m = 0; m < DF_FACES_LANDMARK_COUNT; ++m)
		{
			e->marks[m * 2] = entry_value(f->marks.points[m].x);
			e->marks[m * 2 + 1] = entry_value(f->marks.points[m].y);
		}
		e->run = r;
		e->time_ms = f->time_ms;
		e->eye_distance = f->eye_distance;
		e->confidence = f->confidence;
		e->frontal = f->frontal;
		e->flags = f->flags;
		e->position = (uint8_t)df_min_size(i, UINT8_MAX);
		e->has_hash = !df_faces_hash_is_empty(&f->hash);
		memcpy(block->values[slot], f->hash.values, DF_FACES_VECTOR_SIZE);
		block->scales[slot] = f->hash.scale;
	}

	df_run_block* rblock = store_ensure_run_block(store, r);
	if (rblock == NULL || !store_reserve_path_slot(store))
	{
		return false;
	}
	df_picture_run* run = &rblock->runs[r & (DF_FACE_STORE_BLOCK_SIZE - 1u)];
	run->path = df_interned_of(path);
	run->first = first;
	run->count = (uint16_t)count;
	run->model = record->model;
	run->stamp = record->stamp;
	run->extent = record->extent;
	run->status = (uint8_t)record->status;
	run->detection_revision = record->detection_revision;
	run->video = record->video;
	sys_atomic_store_u32(&run->retired, 0);

	bool has_dismissed = false;
	bool has_seen = false;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (faces[i].dismissed.count > 0)
		{
			has_dismissed = true;
		}
		if (faces[i].seen.count > 0)
		{
			has_seen = true;
		}
	}

	sys_atomic_store_u32(&store->face_count, first + count);
	sys_atomic_store_u32(&store->run_count, r + 1);

	const uint64_t pk = df_item_key(df_interned_text(run->path));
	bool has_replaced = false;
	uint32_t replaced = 0;

	sys_mutex_lock_exclusive(&store->paths_rw);
	if (has_dismissed)
	{
		df_run_dismissed_entry* de = (df_run_dismissed_entry*)df_array_push(&store->dismissed);
		if (de != NULL)
		{
			de->run = r;
			df_array_init(&de->lists, sizeof(df_array));
			(void)df_array_reserve(&de->lists, count);
			for (uint32_t i = 0; i < count; ++i)
			{
				df_array* list = (df_array*)df_array_push(&de->lists);
				if (list != NULL)
				{
					df_array_init(list, sizeof(dd_string));
					(void)df_array_copy(list, &faces[i].dismissed);
				}
			}
			(void)df_hash_put(&store->dismissed_map, (uint64_t)r + 1, (uint64_t)(store->dismissed.count - 1));
		}
	}
	if (has_seen)
	{
		df_run_seen_entry* se = (df_run_seen_entry*)df_array_push(&store->seen);
		if (se != NULL)
		{
			se->run = r;
			df_array_init(&se->lists, sizeof(df_array));
			(void)df_array_reserve(&se->lists, count);
			for (uint32_t i = 0; i < count; ++i)
			{
				df_array* list = (df_array*)df_array_push(&se->lists);
				if (list != NULL)
				{
					df_array_init(list, sizeof(df_faces_time_span));
					(void)df_array_copy(list, &faces[i].seen);
				}
			}
			(void)df_hash_put(&store->seen_map, (uint64_t)r + 1, (uint64_t)(store->seen.count - 1));
		}
	}

	uint32_t* slot = &store->path_slots[path_slot_of(store, store->path_slots, store->path_capacity, pk)];
	if (*slot == 0)
	{
		++store->path_count;
	}
	else
	{
		has_replaced = true;
		replaced = *slot - 1u;
		(void)df_hash_remove(&store->dismissed_map, (uint64_t)replaced + 1);
		(void)df_hash_remove(&store->seen_map, (uint64_t)replaced + 1);
	}
	*slot = r + 1u;
	sys_mutex_unlock_exclusive(&store->paths_rw);

	if (has_replaced)
	{
		sys_atomic_store_u32(&store_run_at_writer(store, replaced)->retired, 1);
	}
	return true;
}

void df_face_store_retire(df_face_store* store, dd_string path)
{
	uint32_t run = 0;
	if (!df_face_store_find(store, path, &run))
	{
		return;
	}
	/* The path keeps its slot: a retired run answers as no run, and the path's next one takes the slot. */
	sys_mutex_lock_exclusive(&store->paths_rw);
	(void)df_hash_remove(&store->dismissed_map, (uint64_t)run + 1);
	(void)df_hash_remove(&store->seen_map, (uint64_t)run + 1);
	sys_atomic_store_u32(&store_run_at_writer(store, run)->retired, 1);
	sys_mutex_unlock_exclusive(&store->paths_rw);
}

void df_face_store_publish(df_face_store* store)
{
	sys_mutex_lock_exclusive(&store->gen_lock);
	++store->generation;
	sys_mutex_unlock_exclusive(&store->gen_lock);
}

uint32_t df_face_store_face_count(const df_face_store* store)
{
	return sys_atomic_load_u32(&store->face_count);
}

uint32_t df_face_store_run_count(const df_face_store* store)
{
	return sys_atomic_load_u32(&store->run_count);
}

uint64_t df_face_store_generation(const df_face_store* store)
{
	df_face_store* s = (df_face_store*)(uintptr_t)store;
	sys_mutex_lock_shared(&s->gen_lock);
	const uint64_t g = s->generation;
	sys_mutex_unlock_shared(&s->gen_lock);
	return g;
}

const df_face_entry* df_face_store_entry(const df_face_store* store, uint32_t face)
{
	const df_face_block* fb = (const df_face_block*)sys_atomic_load_uptr(
		&store->face_blocks[face >> DF_FACE_STORE_BLOCK_BITS]);
	return &fb->entries[face & (DF_FACE_STORE_BLOCK_SIZE - 1u)];
}

const int8_t* df_face_store_values(const df_face_store* store, uint32_t face)
{
	const df_face_block* fb = (const df_face_block*)sys_atomic_load_uptr(
		&store->face_blocks[face >> DF_FACE_STORE_BLOCK_BITS]);
	return fb->values[face & (DF_FACE_STORE_BLOCK_SIZE - 1u)];
}

float df_face_store_scale(const df_face_store* store, uint32_t face)
{
	const df_face_block* fb = (const df_face_block*)sys_atomic_load_uptr(
		&store->face_blocks[face >> DF_FACE_STORE_BLOCK_BITS]);
	return fb->scales[face & (DF_FACE_STORE_BLOCK_SIZE - 1u)];
}

df_faces_hash df_face_store_hash(const df_face_store* store, uint32_t face)
{
	df_faces_hash result;
	const int8_t* v = df_face_store_values(store, face);
	memcpy(result.values, v, DF_FACES_VECTOR_SIZE);
	result.scale = df_face_store_scale(store, face);
	return result;
}

df_face_signature df_face_store_signature(const df_face_store* store, uint32_t face)
{
	df_face_signature sig;
	sig.model = df_face_store_run_of_face(store, face)->model;
	sig.hash = df_face_store_hash(store, face);
	return sig;
}

const df_picture_run* df_face_store_run(const df_face_store* store, uint32_t r)
{
	const df_run_block* rb = (const df_run_block*)sys_atomic_load_uptr(
		&store->run_blocks[r >> DF_FACE_STORE_BLOCK_BITS]);
	return &rb->runs[r & (DF_FACE_STORE_BLOCK_SIZE - 1u)];
}

const df_picture_run* df_face_store_run_of_face(const df_face_store* store, uint32_t face)
{
	return df_face_store_run(store, df_face_store_entry(store, face)->run);
}

dd_status df_face_store_dismissed(const df_face_store* store, uint32_t r, df_array* out_lists)
{
	df_face_store* s = (df_face_store*)(uintptr_t)store;
	sys_mutex_lock_shared(&s->paths_rw);
	uint64_t idx = 0;
	if (df_hash_get(&s->dismissed_map, (uint64_t)r + 1, &idx))
	{
		const df_run_dismissed_entry* de = (const df_run_dismissed_entry*)df_array_at(&s->dismissed, (size_t)idx);
		for (size_t i = 0; i < de->lists.count; ++i)
		{
			df_array* dst = (df_array*)df_array_push(out_lists);
			if (dst == NULL)
			{
				sys_mutex_unlock_shared(&s->paths_rw);
				return DD_NO_MEMORY;
			}
			df_array_init(dst, sizeof(dd_string));
			(void)df_array_copy(dst, (const df_array*)df_array_at(&de->lists, i));
		}
	}
	sys_mutex_unlock_shared(&s->paths_rw);
	return DD_OK;
}

dd_status df_face_store_seen(const df_face_store* store, uint32_t r, df_array* out_lists)
{
	df_face_store* s = (df_face_store*)(uintptr_t)store;
	sys_mutex_lock_shared(&s->paths_rw);
	uint64_t idx = 0;
	if (df_hash_get(&s->seen_map, (uint64_t)r + 1, &idx))
	{
		const df_run_seen_entry* se = (const df_run_seen_entry*)df_array_at(&s->seen, (size_t)idx);
		for (size_t i = 0; i < se->lists.count; ++i)
		{
			df_array* dst = (df_array*)df_array_push(out_lists);
			if (dst == NULL)
			{
				sys_mutex_unlock_shared(&s->paths_rw);
				return DD_NO_MEMORY;
			}
			df_array_init(dst, sizeof(df_faces_time_span));
			(void)df_array_copy(dst, (const df_array*)df_array_at(&se->lists, i));
		}
	}
	sys_mutex_unlock_shared(&s->paths_rw);
	return DD_OK;
}

bool df_face_store_find(const df_face_store* store, dd_string path, uint32_t* out_run)
{
	df_face_store* s = (df_face_store*)(uintptr_t)store;
	const uint64_t pk = df_item_key(path);
	sys_mutex_lock_shared(&s->paths_rw);
	const uint32_t slot = s->path_capacity == 0 ? 0
	                                            : s->path_slots[path_slot_of(s, s->path_slots, s->path_capacity, pk)];
	const bool found = slot != 0 && df_picture_run_is_current(df_face_store_run(store, slot - 1u));
	sys_mutex_unlock_shared(&s->paths_rw);
	if (found && out_run != NULL)
	{
		*out_run = slot - 1u;
	}
	return found;
}

bool df_face_store_record(const df_face_store* store, dd_string path, df_faces_record* out)
{
	uint32_t r = 0;
	if (!df_face_store_find(store, path, &r))
	{
		return false;
	}

	const df_picture_run* run = df_face_store_run(store, r);
	df_faces_record_init(out);
	out->model = run->model;
	out->stamp = run->stamp;
	out->extent = run->extent;
	out->status = (df_faces_record_status)run->status;
	out->detection_revision = run->detection_revision;
	out->video = run->video;
	(void)df_array_reserve(&out->faces, run->count);

	df_array run_dismissed;
	df_array_init(&run_dismissed, sizeof(df_array));
	(void)df_face_store_dismissed(store, r, &run_dismissed);

	df_array run_seen;
	df_array_init(&run_seen, sizeof(df_array));
	(void)df_face_store_seen(store, r, &run_seen);

	for (uint32_t i = 0; i < run->count; ++i)
	{
		const uint32_t face = run->first + i;
		const df_face_entry* e = df_face_store_entry(store, face);
		df_faces_found_face* f = (df_faces_found_face*)df_array_push(&out->faces);
		if (f == NULL)
		{
			continue;
		}
		df_faces_found_face_init(f);
		f->box = df_face_entry_bounds(e);
		for (int32_t m = 0; m < DF_FACES_LANDMARK_COUNT; ++m)
		{
			f->marks.points[m] = df_face_entry_mark(e, m);
		}
		f->confidence = e->confidence;
		f->frontal = e->frontal;
		f->eye_distance = e->eye_distance;
		f->flags = e->flags;
		f->time_ms = e->time_ms;
		if (e->has_hash)
		{
			f->hash = df_face_store_hash(store, face);
		}
		if (i < run_dismissed.count)
		{
			(void)df_array_copy(&f->dismissed, (const df_array*)df_array_at(&run_dismissed, i));
		}
		if (i < run_seen.count)
		{
			(void)df_array_copy(&f->seen, (const df_array*)df_array_at(&run_seen, i));
		}
	}

	for (size_t i = 0; i < run_dismissed.count; ++i)
	{
		df_array_free((df_array*)df_array_at(&run_dismissed, i));
	}
	df_array_free(&run_dismissed);

	for (size_t i = 0; i < run_seen.count; ++i)
	{
		df_array_free((df_array*)df_array_at(&run_seen, i));
	}
	df_array_free(&run_seen);

	return true;
}

bool df_face_store_face_at(const df_face_store* store, dd_string path, int32_t position, uint32_t* out_face)
{
	uint32_t r = 0;
	if (!df_face_store_find(store, path, &r))
	{
		return false;
	}
	const df_picture_run* run = df_face_store_run(store, r);
	if (position < 0 || (uint32_t)position >= run->count)
	{
		return false;
	}
	if (out_face != NULL)
	{
		*out_face = run->first + (uint32_t)position;
	}
	return true;
}

/* ---- Similarity ---------------------------------------------------------------------------------------------- */

float df_faces_similarity_vector_at(const df_face_store* store, uint32_t face, const df_faces_vector* v)
{
	const int8_t* values = df_face_store_values(store, face);
	float dot = 0.0f;
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		dot += (float)values[i] * v->v[i];
	}
	return dot * df_face_store_scale(store, face);
}

float df_faces_similarity_at(const df_face_store* store, uint32_t a, uint32_t b)
{
	return (float)df_faces_dot_values(df_face_store_values(store, a), df_face_store_values(store, b)) *
	       df_face_store_scale(store, a) * df_face_store_scale(store, b);
}

static int32_t cmp_scored_face(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_scored_face* l = (const df_scored_face*)a;
	const df_scored_face* r = (const df_scored_face*)b;
	if (l->score != r->score)
	{
		return l->score > r->score ? -1 : 1;
	}
	return l->face < r->face ? -1 : (l->face > r->face ? 1 : 0);
}

dd_status df_faces_similar_faces(const df_face_store* store, const df_faces_hash* query, float floor, df_array* out)
{
	if (df_faces_hash_is_empty(query))
	{
		return DD_OK;
	}

	const uint32_t model = df_faces_model_id();
	const uint32_t runs = df_face_store_run_count(store);

	for (uint32_t r = 0; r < runs; ++r)
	{
		const df_picture_run* run = df_face_store_run(store, r);
		if (!df_picture_run_is_current(run) || run->model != model)
		{
			continue;
		}
		for (uint32_t face = run->first; face < run->first + run->count; ++face)
		{
			if (!df_face_store_entry(store, face)->has_hash)
			{
				continue;
			}
			const float score = (float)df_faces_dot_values(df_face_store_values(store, face), query->values) *
			                    df_face_store_scale(store, face) * query->scale;
			if (score >= floor)
			{
				df_scored_face* sf = (df_scored_face*)df_array_push(out);
				if (sf == NULL)
				{
					return DD_NO_MEMORY;
				}
				sf->face = face;
				sf->score = score;
			}
		}
	}

	return df_array_sort(out, cmp_scored_face, NULL);
}

/* ---- Active store, overview & picture queries ---------------------------------------------------------------- */

static df_shared_slot active_store_slot;
static df_shared_slot active_overview_slot;

const df_face_store* df_faces_active_store(void)
{
	return (const df_face_store*)(const void*)df_shared_slot_load(&active_store_slot);
}

void df_faces_set_active_store(const df_face_store* store)
{
	df_shared_slot_store(&active_store_slot, store != NULL ? &store->shared : NULL);
}

const df_overview* df_faces_active_overview(void)
{
	return (const df_overview*)(const void*)df_shared_slot_load(&active_overview_slot);
}

void df_faces_set_active_overview(const df_overview* o)
{
	df_shared_slot_store(&active_overview_slot, o != NULL ? &o->shared : NULL);
}

dd_status df_faces_people_in(dd_string path, df_array* out_names)
{
	const df_overview* o = df_faces_active_overview();
	if (o == NULL)
	{
		return DD_OK;
	}
	const df_picture_people people = df_overview_find_picture_people(o, path);
	for (size_t i = 0; i < people.count; ++i)
	{
		if (people.p[i].confirmed)
		{
			const df_face_person* fp = (const df_face_person*)df_array_at(&o->people, people.p[i].person);
			dd_string* dst = (dd_string*)df_array_push(out_names);
			if (dst == NULL)
			{
				df_overview_release(o);
				return DD_NO_MEMORY;
			}
			*dst = fp->name;
		}
	}
	df_overview_release(o);
	return DD_OK;
}

bool df_faces_holds_faces(const df_face_store* store, const df_overview* o, const df_picture_run* run)
{
	if (o == NULL || o->store != store || o->not_faces.count == 0)
	{
		return run->count > 0;
	}
	for (uint32_t i = 0; i < run->count; ++i)
	{
		if (!df_overview_is_not_a_face(o, run->first + i))
		{
			return true;
		}
	}
	return false;
}

static bool binary_search_u32(const df_array* arr, uint32_t value)
{
	const uint32_t* p = (const uint32_t*)arr->p;
	size_t lo = 0;
	size_t hi = arr->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (p[mid] < value)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo < arr->count && p[lo] == value;
}

static const df_face_person* overview_person_of_face(const df_overview* o, uint32_t face)
{
	const df_face_membership* m = df_overview_find_membership(o, face);
	return m == NULL ? NULL : (const df_face_person*)df_array_at(&o->people, m->person);
}

static const df_person_member* overview_member_of_face(const df_overview* o, uint32_t face)
{
	const df_face_membership* m = df_overview_find_membership(o, face);
	if (m == NULL)
	{
		return NULL;
	}
	const df_face_person* p = (const df_face_person*)df_array_at(&o->people, m->person);
	return m->confirmed ? (const df_person_member*)df_array_at(&p->confirmed, m->offset)
	                    : (const df_person_member*)df_array_at(&p->suggested, m->offset);
}

dd_status df_faces_on_picture(const df_face_store* store, const df_overview* o, df_face_book* book, dd_string path,
                              df_array* out)
{
	uint32_t r = 0;
	if (!df_face_store_find(store, path, &r))
	{
		return DD_OK;
	}
	const df_picture_run* run = df_face_store_run(store, r);
	if (run->model != df_faces_model_id())
	{
		return DD_OK;
	}

	const df_roster* people = df_face_book_people(book);
	if (o != NULL && o->store != store)
	{
		o = NULL;
	}

	const bool current = o != NULL && o->book_generation == df_face_book_generation(book) &&
	                     o->generation == df_face_store_generation(store);

	df_array marks;
	df_array_init(&marks, sizeof(df_face_mark));
	df_array recent;
	df_array_init(&recent, sizeof(const df_face_mark*));

	if (!current)
	{
		(void)df_face_book_marks(book, path, &marks);
		if (marks.count > 0)
		{
			df_array boxes;
			df_array_init(&boxes, sizeof(df_rectd));
			(void)df_array_reserve(&boxes, run->count);
			for (uint32_t i = 0; i < run->count; ++i)
			{
				df_rectd* bp = (df_rectd*)df_array_push(&boxes);
				if (bp != NULL)
				{
					*bp = df_face_entry_bounds(df_face_store_entry(store, run->first + i));
				}
			}
			df_array matches;
			df_array_init(&matches, sizeof(int32_t));
			const df_face_mark_view mv = {(const df_face_mark*)marks.p, marks.count};
			const df_rectd_view bv = {(const df_rectd*)boxes.p, boxes.count};
			(void)df_faces_match_marks(mv, bv, &matches);

			(void)df_array_reserve(&recent, run->count);
			recent.count = run->count;
			memset(recent.p, 0, run->count * sizeof(const df_face_mark*));
			const int32_t* mp = (const int32_t*)matches.p;
			const df_face_mark** rp = (const df_face_mark**)recent.p;
			const df_face_mark* ma = (const df_face_mark*)marks.p;
			for (size_t i = 0; i < matches.count; ++i)
			{
				if (mp[i] >= 0)
				{
					rp[mp[i]] = &ma[i];
				}
			}
			df_array_free(&matches);
			df_array_free(&boxes);
		}
	}

	df_face_mark exact;
	df_face_mark_init(&exact);

	for (uint32_t i = 0; i < run->count; ++i)
	{
		const uint32_t face = run->first + i;
		const df_face_entry* entry = df_face_store_entry(store, face);
		df_face_on_picture f;
		memset(&f, 0, sizeof f);
		f.face = face;
		f.box = df_face_entry_bounds(entry);
		if (run->video)
		{
			f.has_frame_ms = true;
			f.frame_ms = entry->time_ms;
		}

		const df_face_person* person = o != NULL ? overview_person_of_face(o, face) : NULL;
		const df_face_mark* mark = i < recent.count ? ((const df_face_mark**)recent.p)[i] : NULL;
		bool has_exact = false;

		if (!current)
		{
			const df_face_signature key = df_face_store_signature(store, face);
			if (mark != NULL && mark->has_signature && !df_face_signature_eq(&mark->signature, &key))
			{
				mark = NULL;
			}
			if (entry->has_hash && df_face_book_signature_mark(book, &key, &exact))
			{
				has_exact = true;
				mark = &exact;
			}
		}

		if (mark != NULL)
		{
			if (df_face_mark_is_hidden(mark))
			{
				continue;
			}
			const df_kept_person* placed = df_roster_person(people, mark->person);
			if (placed != NULL)
			{
				f.name = placed->name;
				if (person != NULL && person->id == mark->person)
				{
					f.pictures = person->confirmed_pictures;
					f.suggested = (uint32_t)person->suggested.count;
				}
			}
		}
		else if (current ? binary_search_u32(&o->hidden, face) : df_face_entry_is_hidden(entry))
		{
			continue;
		}
		else if (person != NULL)
		{
			const df_kept_person* kept = person->id != 0 ? df_roster_person(people, person->id) : NULL;
			const df_person_member* member = overview_member_of_face(o, face);
			if (current || (member != NULL && member->kind != DF_MEMBER_CONFIRMED))
			{
				f.name = kept != NULL ? kept->name : person->name;
				f.offered = member != NULL && member->kind == DF_MEMBER_SUGGESTED;
				f.pictures = person->confirmed_pictures;
				f.suggested = (uint32_t)person->suggested.count;
			}
		}
		(void)has_exact;

		df_face_on_picture* pushed = (df_face_on_picture*)df_array_push(out);
		if (pushed != NULL)
		{
			*pushed = f;
		}
	}

	df_face_mark_free(&exact);
	df_array_free(&recent);
	for (size_t i = 0; i < marks.count; ++i)
	{
		df_face_mark_free((df_face_mark*)df_array_at(&marks, i));
	}
	df_array_free(&marks);
	df_roster_release(people);
	return DD_OK;
}

/* ---- Face terms ---------------------------------------------------------------------------------------------- */

bool df_faces_parse_face_term(dd_string text, df_face_term* out)
{
	text = txt_str_trim(text);
	if (text.len == 0)
	{
		return false;
	}

	memset(out, 0, sizeof *out);
	out->position = 1;

	size_t colon = SIZE_MAX;
	for (size_t i = text.len; i > 0; --i)
	{
		if (text.p[i - 1] == ':')
		{
			colon = i - 1;
			break;
		}
	}

	if (colon != SIZE_MAX && colon + 1 < text.len)
	{
		bool all_digits = true;
		for (size_t i = colon + 1; i < text.len; ++i)
		{
			if (text.p[i] < '0' || text.p[i] > '9')
			{
				all_digits = false;
				break;
			}
		}
		if (all_digits)
		{
			const dd_string num_s = dd_string_make(text.p + colon + 1, text.len - colon - 1);
			const int64_t pos = txt_to_int64(num_s);
			if (pos < 1 || pos > 255)
			{
				return false;
			}
			out->position = (int32_t)pos;
			text = dd_string_make(text.p, colon);
		}
	}

	if (text.len == 0)
	{
		return false;
	}
	df_path_copy(dd_slice_of(out->file, sizeof out->file), text);
	return true;
}

dd_string df_faces_format_face_term(dd_string file, int32_t position, dd_slice_u8 out)
{
	if (position <= 1)
	{
		return df_text_copy(out, file);
	}
	char buf[DF_NAME_CAP];
	snprintf(buf, sizeof buf, "%.*s:%" PRId32, (int)file.len, (const char*)file.p, position);
	return df_text_copy(out, df_cs(buf));
}

typedef struct path_face_pair
{
	dd_string path;
	uint32_t face;
} path_face_pair;

static int32_t cmp_path_face_pair(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const path_face_pair* l = (const path_face_pair*)a;
	const path_face_pair* r = (const path_face_pair*)b;
	return txt_icmp(l->path, r->path);
}

dd_status df_faces_named(const df_face_store* store, const df_face_term* term, df_array* out)
{
	enum
	{
		DF_MAX_NAMED_FILES = 8
	};
	const uint32_t model = df_faces_model_id();
	const uint32_t runs = df_face_store_run_count(store);
	const dd_string term_file = df_text_of(dd_view_of(term->file, sizeof term->file));

	df_array found;
	df_array_init(&found, sizeof(path_face_pair));

	for (uint32_t r = 0; r < runs; ++r)
	{
		const df_picture_run* run = df_face_store_run(store, r);
		if (!df_picture_run_is_current(run) || run->model != model || (int32_t)run->count < term->position)
		{
			continue;
		}
		if (txt_icmp(sys_path_file_name(df_interned_text(run->path)), term_file) != 0)
		{
			continue;
		}
		path_face_pair* p = (path_face_pair*)df_array_push(&found);
		if (p != NULL)
		{
			p->path = df_interned_text(run->path);
			p->face = run->first + (uint32_t)(term->position - 1);
		}
	}

	(void)df_array_sort(&found, cmp_path_face_pair, NULL);

	const path_face_pair* fp = (const path_face_pair*)found.p;
	for (size_t i = 0; i < found.count && out->count < DF_MAX_NAMED_FILES; ++i)
	{
		if (df_face_store_entry(store, fp[i].face)->has_hash)
		{
			uint32_t* dst = (uint32_t*)df_array_push(out);
			if (dst != NULL)
			{
				*dst = fp[i].face;
			}
		}
	}

	df_array_free(&found);
	return DD_OK;
}

static void picture_set_release_fn(df_shared* s)
{
	df_face_picture_set* set = (df_face_picture_set*)(void*)s;
	df_hash_free(&set->keys);
}

const df_face_picture_set* df_face_picture_set_retain(const df_face_picture_set* set)
{
	return (const df_face_picture_set*)(const void*)df_shared_retain(set != NULL ? &set->shared : NULL);
}

void df_face_picture_set_release(const df_face_picture_set* set)
{
	df_shared_release(set != NULL ? &set->shared : NULL);
}

bool df_face_picture_set_contains(const df_face_picture_set* set, dd_string path)
{
	return set != NULL && df_hash_get(&set->keys, df_item_key(path), NULL);
}

typedef struct cached_like_answer
{
	const df_face_store* store_ptr;
	uint64_t generation;
	char term[DF_LINE_CAP];
	const df_face_picture_set* pictures; /* retained */
} cached_like_answer;

static sys_mutex like_answers_rw;
static cached_like_answer like_answers[8];
static size_t like_answer_count;

const df_face_picture_set* df_faces_pictures_like(dd_string text)
{
	const df_face_store* store = df_faces_active_store();
	if (store == NULL)
	{
		return NULL;
	}

	const uint64_t generation = df_face_store_generation(store);

	sys_mutex_lock_exclusive(&like_answers_rw);
	for (size_t i = 0; i < like_answer_count; ++i)
	{
		if (like_answers[i].store_ptr == store && like_answers[i].generation == generation &&
		    txt_icmp(df_cs(like_answers[i].term), text) == 0)
		{
			const df_face_picture_set* res = df_face_picture_set_retain(like_answers[i].pictures);
			sys_mutex_unlock_exclusive(&like_answers_rw);
			df_face_store_release(store);
			return res;
		}
	}
	sys_mutex_unlock_exclusive(&like_answers_rw);

	const dd_allocator* alloc = df_alloc_process();
	df_face_picture_set* pictures = (df_face_picture_set*)df_shared_alloc_in(alloc, sizeof(df_face_picture_set),
	                                                                         DF_SHARED_FACE_PICTURES,
	                                                                         picture_set_release_fn);
	if (pictures == NULL)
	{
		df_face_store_release(store);
		return NULL;
	}
	df_hash_init(&pictures->keys);
	pictures->keys.alloc = alloc;

	df_face_term term;
	if (df_faces_parse_face_term(text, &term))
	{
		df_array named;
		df_array_init(&named, sizeof(uint32_t));
		(void)df_faces_named(store, &term, &named);

		df_array likes;
		df_array_init(&likes, sizeof(df_scored_face));
		const float sim_floor = df_faces_defaults()->similar;
		const uint32_t* np = (const uint32_t*)named.p;

		for (size_t i = 0; i < named.count; ++i)
		{
			df_array_clear(&likes);
			const df_faces_hash qh = df_face_store_hash(store, np[i]);
			(void)df_faces_similar_faces(store, &qh, sim_floor, &likes);
			const df_scored_face* lp = (const df_scored_face*)likes.p;
			for (size_t j = 0; j < likes.count; ++j)
			{
				const dd_string path = df_interned_text(df_face_store_run_of_face(store, lp[j].face)->path);
				(void)df_hash_put(&pictures->keys, df_item_key(path), 1);
			}
		}

		df_array_free(&likes);
		df_array_free(&named);
	}

	sys_mutex_lock_exclusive(&like_answers_rw);
	if (like_answer_count >= 8)
	{
		df_face_picture_set_release(like_answers[0].pictures);
		memmove(&like_answers[0], &like_answers[1], 7 * sizeof(cached_like_answer));
		--like_answer_count;
	}
	cached_like_answer* slot = &like_answers[like_answer_count++];
	memset(slot, 0, sizeof *slot);
	slot->store_ptr = store;
	slot->generation = generation;
	df_text_copy(dd_slice_of(slot->term, sizeof slot->term), text);
	slot->pictures = df_face_picture_set_retain(pictures);
	sys_mutex_unlock_exclusive(&like_answers_rw);

	df_face_store_release(store);
	return pictures;
}

bool df_faces_has_found_faces(dd_string path)
{
	const df_face_store* store = df_faces_active_store();
	if (store == NULL)
	{
		return false;
	}
	uint32_t r = 0;
	bool result = false;
	if (df_face_store_find(store, path, &r))
	{
		const df_picture_run* run = df_face_store_run(store, r);
		const df_overview* o = df_faces_active_overview();
		result = run->model == df_faces_model_id() && df_faces_holds_faces(store, o, run);
		df_overview_release(o);
	}
	df_face_store_release(store);
	return result;
}

/* ---- Scan I/O gate ------------------------------------------------------------------------------------------- */

static bool io_count_blocks(const df_scan_io_count* c, bool seek_free)
{
	return seek_free ? c->not_seek_free > 0 : c->active > 0;
}

void df_scan_io_gate_init(df_scan_io_gate* gate)
{
	memset(gate, 0, sizeof *gate);
	(void)sys_event_init(&gate->changed, true, false, NULL);
}

void df_scan_io_gate_free(df_scan_io_gate* gate)
{
	sys_event_destroy(&gate->changed);
	memset(gate, 0, sizeof *gate);
}

static bool scan_io_acquire(df_scan_io_gate* gate, bool face, bool seek_free, df_scan_io_permit* out)
{
	memset(out, 0, sizeof *out);
	if (gate == NULL)
	{
		return !df_app_is_closing();
	}
	sys_mutex_lock_exclusive(&gate->mutex);
	df_scan_io_count* own = face ? &gate->faces : &gate->index;
	const df_scan_io_count* other = face ? &gate->index : &gate->faces;

	if (df_app_is_closing() || (face && io_count_blocks(other, seek_free)))
	{
		sys_mutex_unlock_exclusive(&gate->mutex);
		return false;
	}

	++own->active;
	if (!seek_free)
	{
		++own->not_seek_free;
	}
	out->owner = gate;
	out->face = face;
	out->seek_free = seek_free;

	while (!face && io_count_blocks(other, seek_free))
	{
		if (df_app_is_closing())
		{
			--own->active;
			if (!seek_free)
			{
				--own->not_seek_free;
			}
			out->owner = NULL;
			sys_mutex_unlock_exclusive(&gate->mutex);
			return false;
		}
		sys_event_reset(&gate->changed);
		sys_mutex_unlock_exclusive(&gate->mutex);
		(void)sys_event_wait(&gate->changed, 100);
		sys_mutex_lock_exclusive(&gate->mutex);
	}

	sys_mutex_unlock_exclusive(&gate->mutex);
	return true;
}

bool df_scan_io_gate_start_index(df_scan_io_gate* gate, bool seek_free, df_scan_io_permit* out)
{
	return scan_io_acquire(gate, false, seek_free, out);
}

bool df_scan_io_gate_try_start_face(df_scan_io_gate* gate, bool seek_free, df_scan_io_permit* out)
{
	return scan_io_acquire(gate, true, seek_free, out);
}

void df_scan_io_permit_release(df_scan_io_permit* permit)
{
	if (permit->owner == NULL)
	{
		return;
	}
	df_scan_io_gate* gate = permit->owner;
	sys_mutex_lock_exclusive(&gate->mutex);
	df_scan_io_count* count = permit->face ? &gate->faces : &gate->index;
	--count->active;
	if (!permit->seek_free)
	{
		--count->not_seek_free;
	}
	sys_event_set(&gate->changed);
	sys_mutex_unlock_exclusive(&gate->mutex);
	permit->owner = NULL;
}

/* ---- Decoding & video frames --------------------------------------------------------------------------------- */

const df_image* df_decode_for_faces(df_files* ff, dd_string path, df_file_type_ref ft, dd_view_u8 bytes, ld_size bound)
{
	const df_image* decoded = NULL;

	if (bytes.len > 0)
	{
		df_still_decode_request req;
		memset(&req, 0, sizeof req);
		req.target_extent = bound;
		req.can_use_yuv = false;
		req.intent = DF_DECODE_INTENT_THUMBNAIL;
		req.fit_within_target = true;
		df_image* surface = df_files_decode_still(ff, bytes, &req);
		if (surface != NULL)
		{
			decoded = df_files_fit_within(ff, surface, bound);
			df_image_release(surface);
		}
	}

	if (decoded == NULL && ft != NULL)
	{
		df_file_load_result loaded = df_files_load(ff, path, true, DF_DECODE_INTENT_THUMBNAIL);
		if (loaded.success)
		{
			const df_image* surf = df_file_load_result_to_surface(&loaded, bound, false, NULL, 0,
			                                                      DF_DECODE_INTENT_THUMBNAIL);
			if (surf != NULL)
			{
				decoded = df_files_fit_within(ff, surf, bound);
				df_image_release(surf);
			}
		}
		df_file_load_result_free(&loaded);
	}

	return decoded;
}

void df_face_frames_init(df_face_frames* ff)
{
	memset(ff, 0, sizeof *ff);
	df_array_init(&ff->frames, sizeof(df_av_key_frame));
	df_array_init(&ff->valid, sizeof(uint8_t));
}

void df_face_frames_free(df_face_frames* ff)
{
	for (size_t i = 0; i < ff->frames.count; ++i)
	{
		df_av_key_frame_free((df_av_key_frame*)df_array_at(&ff->frames, i));
	}
	df_array_free(&ff->frames);
	df_array_free(&ff->valid);
	df_av_key_frame_codec_release(ff->codec);
	ff->codec = NULL;
}

df_face_frames df_read_face_frames(dd_string path, dd_view_u32 times_ms)
{
	df_face_frames result;
	df_face_frames_init(&result);
	(void)df_array_reserve(&result.frames, times_ms.len);
	(void)df_array_reserve(&result.valid, times_ms.len);
	for (size_t i = 0; i < times_ms.len; ++i)
	{
		df_av_key_frame* kf = (df_av_key_frame*)df_array_push(&result.frames);
		uint8_t* vp = (uint8_t*)df_array_push(&result.valid);
		if (kf != NULL)
		{
			df_av_key_frame_init(kf);
		}
		if (vp != NULL)
		{
			*vp = 0;
		}
	}

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (decoder == NULL)
	{
		return result;
	}
	if (!df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_THUMBNAIL))
	{
		df_av_format_decoder_destroy(decoder);
		return result;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);
	result.codec = df_av_format_decoder_key_frame_codec(decoder);
	if (result.codec == NULL)
	{
		df_av_format_decoder_destroy(decoder);
		return result;
	}

	df_av_key_frame* kf_arr = (df_av_key_frame*)result.frames.p;
	uint8_t* val_arr = (uint8_t*)result.valid.p;
	for (size_t i = 0; i < times_ms.len; ++i)
	{
		if (df_av_format_decoder_read_key_frame(decoder, (double)times_ms.p[i] / 1000.0 - 0.0005, false, &kf_arr[i]))
		{
			val_arr[i] = 1;
		}
	}

	df_av_format_decoder_destroy(decoder);
	return result;
}

const df_image* df_decode_face_frame(const df_face_frames* read, size_t frame, ld_size bound)
{
	if (read->codec == NULL || frame >= read->frames.count)
	{
		return NULL;
	}
	const uint8_t* val = (const uint8_t*)df_array_at(&read->valid, frame);
	if (*val == 0)
	{
		return NULL;
	}
	const df_av_key_frame* kf = (const df_av_key_frame*)df_array_at(&read->frames, frame);
	return df_av_decode_key_frame(read->codec, kf, bound);
}

const df_image* df_decode_face_source(df_files* ff, dd_string path, df_file_type_ref ft, bool video, uint32_t time_ms,
                                      ld_size bound)
{
	if (!video)
	{
		df_array bytes;
		df_array_init(&bytes, sizeof(uint8_t));
		(void)df_files_read_thumbnail_source(path, ft, &bytes);
		const dd_view_u8 view = {(const uint8_t*)bytes.p, bytes.count};
		const df_image* img = df_decode_for_faces(ff, path, ft, view, bound);
		df_array_free(&bytes);
		return img;
	}

	const dd_view_u32 times = {&time_ms, 1};
	df_face_frames read = df_read_face_frames(path, times);
	const df_image* img = df_decode_face_frame(&read, 0, bound);
	df_face_frames_free(&read);
	return img;
}

/* ---- Per-worker detector/embedder/scratch/decoder cache ------------------------------------------------------ */

typedef struct face_worker_slot
{
	uint64_t thread_id;
	mug_detector* detector;
	mug_embedder* embedder;
	dd_arena scratch;
	df_files ff;
	bool has_ff;
	bool active;
	bool busy; /* a task is using it, so it is not trimmed */
} face_worker_slot;

enum
{
	DF_MAX_FACE_WORKER_SLOTS = 128
};

static sys_mutex worker_slots_rw;
static face_worker_slot worker_slots[DF_MAX_FACE_WORKER_SLOTS];

/* The calling thread's slot, busy until end_worker; NULL when every slot is taken. */
static face_worker_slot* begin_worker(void)
{
	const uint64_t tid = sys_thread_id();
	sys_mutex_lock_exclusive(&worker_slots_rw);
	face_worker_slot* empty = NULL;
	for (size_t i = 0; i < DF_MAX_FACE_WORKER_SLOTS; ++i)
	{
		if (worker_slots[i].active && worker_slots[i].thread_id == tid)
		{
			worker_slots[i].busy = true;
			sys_mutex_unlock_exclusive(&worker_slots_rw);
			return &worker_slots[i];
		}
		if (!worker_slots[i].active && empty == NULL)
		{
			empty = &worker_slots[i];
		}
	}
	if (empty != NULL)
	{
		memset(empty, 0, sizeof *empty);
		empty->thread_id = tid;
		empty->detector = df_faces_make_detector();
		empty->embedder = df_faces_make_embedder();
		df_faces_init_scratch(&empty->scratch);
		empty->active = true;
		empty->busy = true;
	}
	sys_mutex_unlock_exclusive(&worker_slots_rw);
	return empty;
}

static void end_worker(face_worker_slot* w)
{
	if (w != NULL)
	{
		sys_mutex_lock_exclusive(&worker_slots_rw);
		w->busy = false;
		sys_mutex_unlock_exclusive(&worker_slots_rw);
	}
}

void df_face_search_trim_idle_workers(void)
{
	sys_mutex_lock_exclusive(&worker_slots_rw);
	for (size_t i = 0; i < DF_MAX_FACE_WORKER_SLOTS; ++i)
	{
		if (worker_slots[i].active && !worker_slots[i].busy)
		{
			df_faces_destroy_detector(worker_slots[i].detector);
			df_faces_destroy_embedder(worker_slots[i].embedder);
			dd_arena_free(&worker_slots[i].scratch);
			if (worker_slots[i].has_ff)
			{
				df_files_free(&worker_slots[i].ff);
			}
			memset(&worker_slots[i], 0, sizeof worker_slots[i]);
		}
	}
	sys_mutex_unlock_exclusive(&worker_slots_rw);
}

enum
{
	DF_FACES_MAX_FAILURES = 3
};

static const int64_t DF_FACES_MAX_BYTES_IN_FLIGHT = (int64_t)256 * 1024 * 1024;

typedef struct path_failure_entry
{
	dd_string path;
	int32_t count;
} path_failure_entry;

typedef struct scan_result_entry
{
	dd_string path;
	bool has_record;
	df_faces_record record;
	uint64_t session;
} scan_result_entry;

typedef struct restamp_mark_entry
{
	dd_string path;
	int64_t from;
	int64_t to;
	dd_orientation orientation_from;
	dd_orientation orientation_to;
} restamp_mark_entry;

static bool path_exists(dd_string path)
{
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK;
}

static bool can_open_file_read(dd_string path)
{
	sys_file f;
	const sys_open_mode mode = {.access = SYS_ACCESS_READ, .disposition = SYS_OPEN_EXISTING, .share = SYS_SHARE_ALL};
	if (sys_file_open(path, mode, &f, NULL) == DD_OK)
	{
		sys_file_close(&f);
		return true;
	}
	return false;
}

static dd_string volume_of(dd_string folder, dd_slice_u8 out)
{
	if (folder.len >= 2 && folder.p[1] == ':')
	{
		char buf[4] = {(char)folder.p[0], ':', '\\', 0};
		return df_text_copy(out, df_cs(buf));
	}
	if (folder.len > 2 && (folder.p[0] == '\\' || folder.p[0] == '/') && (folder.p[1] == '\\' || folder.p[1] == '/'))
	{
		size_t server = SIZE_MAX;
		for (size_t i = 2; i < folder.len; ++i)
		{
			if (folder.p[i] == '\\' || folder.p[i] == '/')
			{
				server = i;
				break;
			}
		}
		if (server == SIZE_MAX)
		{
			return df_string_empty();
		}
		size_t share = folder.len;
		for (size_t i = server + 1; i < folder.len; ++i)
		{
			if (folder.p[i] == '\\' || folder.p[i] == '/')
			{
				share = i;
				break;
			}
		}
		return df_text_copy(out, dd_string_make(folder.p, share));
	}
	return df_string_empty();
}

static bool fs_is_current(const df_face_search* fs, uint64_t session)
{
	return df_face_search_session(fs) == session;
}

/* Wakes the database worker, whose after_batch hook makes the book writes waiting (df_database_perform_writes). */
static void book_write_wake_task(dd_view_u8 payload)
{
	(void)payload;
}

static void fs_book_persist_cb(void* ctx, df_book_write* write)
{
	df_face_search* fs = (df_face_search*)ctx;
	bool was_empty = false;
	if (df_handoff_queue_push(&fs->book_writes, write, &was_empty) != DD_OK)
	{
		df_log(df_cs("face book"), df_cs("A change to the face book could not be queued for saving"));
		df_book_write_free(write);
	}
	memset(write, 0, sizeof *write);
	if (was_empty)
	{
		/* plain wake: refused only while closing, when the stopping hook writes what waits, or with the queue full,
		   when the after_batch of the tasks filling it does */
		(void)df_async_post(DF_QUEUE_DATABASE, book_write_wake_task, df_bytes_empty());
	}
	df_face_search_queue_overview(fs);
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

static sys_mutex live_fs_mu;
static df_hash live_fs_table;
static bool live_fs_init;

static void fs_register(df_face_search* fs)
{
	if (fs == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&live_fs_mu);
	if (!live_fs_init)
	{
		df_hash_init(&live_fs_table);
		live_fs_table.alloc = df_alloc_process();
		live_fs_init = true;
	}
	(void)df_hash_put(&live_fs_table, (uint64_t)(uintptr_t)fs, 1u);
	sys_mutex_unlock_exclusive(&live_fs_mu);
}

static void fs_unregister(df_face_search* fs)
{
	if (fs == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&live_fs_mu);
	if (live_fs_init)
	{
		(void)df_hash_remove(&live_fs_table, (uint64_t)(uintptr_t)fs);
	}
	sys_mutex_unlock_exclusive(&live_fs_mu);
}

static bool fs_is_live(const df_face_search* fs)
{
	if (fs == NULL)
	{
		return false;
	}
	sys_mutex_lock_shared(&live_fs_mu);
	uint64_t v = 0;
	const bool live = live_fs_init && df_hash_get(&live_fs_table, (uint64_t)(uintptr_t)fs, &v);
	sys_mutex_unlock_shared(&live_fs_mu);
	return live;
}

void df_face_search_init(df_face_search* fs, struct df_index_state* index)
{
	memset(fs, 0, sizeof *fs);
	fs->index = index;
	fs->photos = 1;
	fs->videos = 1;
	fs->session = 1;
	fs->names_changed = 1;
	fs->book_keeping = (uint32_t)DF_BOOK_KEEPING_OPENING;

	df_scan_io_gate_init(&fs->scan_io);
	df_array_init(&fs->failures, sizeof(path_failure_entry));
	df_hash_init(&fs->failure_by_path);
	df_array_init(&fs->absent_folders, sizeof(dd_string));
	df_hash_init(&fs->absent_by_path);
	df_array_init(&fs->results, sizeof(scan_result_entry));
	df_array_init(&fs->marks, sizeof(restamp_mark_entry));
	(void)sys_event_init(&fs->wake, false, false, NULL);

	df_face_book_init(&fs->book);
	df_handoff_queue_init(&fs->book_writes, sizeof(df_book_write));
	df_face_book_persist_to(&fs->book, fs_book_persist_cb, fs);
	fs_register(fs);
}

void df_face_search_free(df_face_search* fs)
{
	fs_unregister(fs);
	df_face_book_persist_to(&fs->book, NULL, NULL);

	const df_face_store* mine_store = (const df_face_store*)(const void*)df_shared_slot_load(&fs->store);
	if (mine_store != NULL)
	{
		(void)df_shared_slot_replace(&active_store_slot, &mine_store->shared, NULL);
		df_face_store_release(mine_store);
	}
	df_shared_slot_store(&fs->store, NULL);

	const df_overview* mine_ov = (const df_overview*)(const void*)df_shared_slot_load(&fs->overview);
	if (mine_ov != NULL)
	{
		(void)df_shared_slot_replace(&active_overview_slot, &mine_ov->shared, NULL);
		df_overview_release(mine_ov);
	}
	df_shared_slot_store(&fs->overview, NULL);

	df_face_store_release(fs->loading);
	fs->loading = NULL;

	df_scan_io_gate_free(&fs->scan_io);
	df_array_free(&fs->failures);
	df_hash_free(&fs->failure_by_path);
	df_array_free(&fs->absent_folders);
	df_hash_free(&fs->absent_by_path);

	for (size_t i = 0; i < fs->results.count; ++i)
	{
		scan_result_entry* r = (scan_result_entry*)df_array_at(&fs->results, i);
		if (r->has_record)
		{
			df_faces_record_free(&r->record);
		}
	}
	df_array_free(&fs->results);
	df_array_free(&fs->marks);
	sys_event_destroy(&fs->wake);

	df_array remaining;
	df_array_init(&remaining, sizeof(df_book_write));
	df_handoff_queue_take_all(&fs->book_writes, &remaining);
	for (size_t i = 0; i < remaining.count; ++i)
	{
		df_book_write_free((df_book_write*)df_array_at(&remaining, i));
	}
	df_array_free(&remaining);
	df_handoff_queue_free(&fs->book_writes);
	df_face_book_free(&fs->book);
}

void df_face_search_configure(df_face_search* fs, bool photos, bool videos, bool paused)
{
	sys_atomic_store_u32(&fs->enabled, (photos || videos) ? 1u : 0u);
	sys_atomic_store_u32(&fs->photos, photos ? 1u : 0u);
	sys_atomic_store_u32(&fs->videos, videos ? 1u : 0u);
	sys_atomic_store_u32(&fs->paused, paused ? 1u : 0u);
}

bool df_face_search_is_enabled(const df_face_search* fs)
{
	return sys_atomic_load_u32(&fs->enabled) != 0;
}

bool df_face_search_is_scanning(const df_face_search* fs)
{
	return sys_atomic_load_u32(&fs->scanning) != 0;
}

bool df_face_search_reads_photos(const df_face_search* fs)
{
	return sys_atomic_load_u32(&fs->enabled) != 0 && sys_atomic_load_u32(&fs->photos) != 0;
}

bool df_face_search_reads_videos(const df_face_search* fs)
{
	return sys_atomic_load_u32(&fs->enabled) != 0 && sys_atomic_load_u32(&fs->videos) != 0;
}

bool df_face_search_is_paused(const df_face_search* fs)
{
	return sys_atomic_load_u32(&fs->paused) != 0;
}

uint64_t df_face_search_session(const df_face_search* fs)
{
	df_face_search* m = (df_face_search*)(uintptr_t)fs;
	sys_mutex_lock_shared(&m->rw);
	const uint64_t s = m->session;
	sys_mutex_unlock_shared(&m->rw);
	return s;
}

const df_face_store* df_face_search_store(df_face_search* fs)
{
	return (const df_face_store*)(const void*)df_shared_slot_load(&fs->store);
}

const df_overview* df_face_search_current_overview(df_face_search* fs)
{
	return (const df_overview*)(const void*)df_shared_slot_load(&fs->overview);
}

df_scan_progress df_face_search_progress(const df_face_search* fs)
{
	df_face_search* m = (df_face_search*)(uintptr_t)fs;
	sys_mutex_lock_shared(&m->rw);
	const df_scan_progress p = m->progress;
	sys_mutex_unlock_shared(&m->rw);
	return p;
}

uint32_t df_face_search_faces_found(df_face_search* fs)
{
	const uint32_t found = df_face_search_progress(fs).faces;
	const df_overview* o = df_face_search_current_overview(fs);
	const df_face_store* store = df_face_search_store(fs);
	uint32_t result = found;
	if (o != NULL && o->store == store)
	{
		uint32_t not_faces = 0;
		const uint32_t* nf = (const uint32_t*)o->not_faces.p;
		for (size_t i = 0; i < o->not_faces.count; ++i)
		{
			if (df_picture_run_is_current(df_face_store_run_of_face(o->store, nf[i])))
			{
				++not_faces;
			}
		}
		result = found > not_faces ? found - not_faces : 0;
	}
	df_face_store_release(store);
	df_overview_release(o);
	return result;
}

bool df_face_search_is_settled(df_face_search* fs)
{
	if (!df_face_search_is_enabled(fs) || df_face_search_is_paused(fs))
	{
		return true;
	}
	if (df_face_search_is_scanning(fs) || sys_atomic_load_u32(&fs->scan_wanted) != 0 ||
	    df_face_search_is_grouping(fs) || sys_atomic_load_u32(&fs->in_flight) != 0)
	{
		return false;
	}

	const df_scan_progress p = df_face_search_progress(fs);
	const df_face_store* store = df_face_search_store(fs);
	const df_overview* o = df_face_search_current_overview(fs);
	const bool settled = !p.running && df_scan_progress_left(&p) == 0 && store != NULL && o != NULL &&
	                     o->store == store && o->generation == df_face_store_generation(store) &&
	                     o->book_generation == df_face_book_generation(&fs->book);
	df_overview_release(o);
	df_face_store_release(store);
	return settled;
}

void df_face_search_book_opened(df_face_search* fs, dd_string path, df_book_keeping keeping)
{
	sys_mutex_lock_exclusive(&fs->rw);
	fs->book_path = df_intern(path);
	sys_mutex_unlock_exclusive(&fs->rw);

	df_face_book_set_read_only(&fs->book, keeping == DF_BOOK_KEEPING_SHARED);
	sys_atomic_store_u32(&fs->book_keeping, (uint32_t)keeping);
	df_face_search_queue_overview(fs);
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES | DF_VIEW_INVALID_COMMAND_STATE);
}

void df_face_search_book_written(df_face_search* fs, bool written)
{
	const df_book_keeping state = df_face_search_book_state(fs);
	if (state != DF_BOOK_KEEPING_KEPT && state != DF_BOOK_KEEPING_UNSAVED)
	{
		return;
	}
	const df_book_keeping now = written ? DF_BOOK_KEEPING_KEPT : DF_BOOK_KEEPING_UNSAVED;
	if (state != now)
	{
		sys_atomic_store_u32(&fs->book_keeping, (uint32_t)now);
		df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
	}
}

df_book_keeping df_face_search_book_state(const df_face_search* fs)
{
	return (df_book_keeping)sys_atomic_load_u32(&fs->book_keeping);
}

bool df_face_search_is_book_kept(const df_face_search* fs)
{
	return df_face_search_book_state(fs) == DF_BOOK_KEEPING_KEPT;
}

bool df_face_search_can_change_book(const df_face_search* fs)
{
	return df_face_search_book_state(fs) != DF_BOOK_KEEPING_SHARED;
}

bool df_face_search_book_needs_polling(const df_face_search* fs)
{
	const df_book_keeping state = df_face_search_book_state(fs);
	return state == DF_BOOK_KEEPING_SHARED || state == DF_BOOK_KEEPING_UNSAVED;
}

dd_string df_face_search_book_path(const df_face_search* fs)
{
	df_face_search* m = (df_face_search*)(uintptr_t)fs;
	sys_mutex_lock_shared(&m->rw);
	const dd_string p = m->book_path;
	sys_mutex_unlock_shared(&m->rw);
	return p;
}

df_face_book* df_face_search_book(df_face_search* fs)
{
	return fs != NULL ? &fs->book : NULL;
}

void df_face_search_take_book_writes(df_face_search* fs, df_array* out)
{
	df_handoff_queue_take_all(&fs->book_writes, out);
}

/* ---- Load & turn on/off -------------------------------------------------------------------------------------- */

void df_face_search_load(df_face_search* fs, dd_string path, dd_view_u8 data)
{
	df_faces_record record;
	df_faces_record_init(&record);
	if (df_faces_unpack_record(data, &record) != DD_OK)
	{
		df_faces_record_free(&record);
		return;
	}
	const bool want = record.video ? (sys_atomic_load_u32(&fs->videos) != 0) : (sys_atomic_load_u32(&fs->photos) != 0);
	if (!want)
	{
		df_faces_record_free(&record);
		return;
	}

	if (fs->loading == NULL)
	{
		fs->loading = df_face_store_create();
	}
	if (fs->loading != NULL)
	{
		(void)df_face_store_add(fs->loading, path, &record);
	}
	df_faces_record_free(&record);
}

void df_face_search_loaded(df_face_search* fs)
{
	df_face_store* store = fs->loading != NULL ? fs->loading : df_face_store_create();
	fs->loading = NULL;
	if (store == NULL)
	{
		return;
	}

	sys_mutex_lock_exclusive(&fs->rw);
	if (!df_face_search_is_enabled(fs))
	{
		sys_mutex_unlock_exclusive(&fs->rw);
		df_face_store_release(store);
		return;
	}
	df_face_store_publish(store);
	df_faces_set_active_store(store);
	df_shared_slot_store(&fs->store, &store->shared);
	sys_mutex_unlock_exclusive(&fs->rw);

	df_face_store_release(store);
	df_face_search_queue_overview(fs);
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

typedef struct turn_on_payload
{
	df_face_search* fs;
	uint64_t session;
} turn_on_payload;

static void turn_on_db_task(dd_view_u8 payload)
{
	turn_on_payload p;
	if (payload.len != sizeof p)
	{
		return;
	}
	memcpy(&p, payload.p, sizeof p);
	df_face_search* fs = p.fs;
	if (!fs_is_current(fs, p.session))
	{
		return;
	}

	df_face_store_release(fs->loading);
	fs->loading = NULL;
	df_database_load_face_records(df_app_database(), fs);

	if (!fs_is_current(fs, p.session))
	{
		df_face_store_release(fs->loading);
		fs->loading = NULL;
		return;
	}

	df_face_search_loaded(fs);
	df_face_search_start_scan(fs);
}

void df_face_search_turn_on(df_face_search* fs, bool photos, bool videos)
{
	if (!photos && !videos)
	{
		df_face_search_turn_off(fs);
		return;
	}

	if (df_face_search_is_enabled(fs) &&
	    ((sys_atomic_load_u32(&fs->photos) != 0) != photos || (sys_atomic_load_u32(&fs->videos) != 0) != videos))
	{
		df_face_search_turn_off(fs);
	}

	sys_atomic_store_u32(&fs->photos, photos ? 1u : 0u);
	sys_atomic_store_u32(&fs->videos, videos ? 1u : 0u);
	if (sys_atomic_exchange_u32(&fs->enabled, 1u) != 0)
	{
		return;
	}

	sys_mutex_lock_exclusive(&fs->rw);
	const uint64_t session = ++fs->session;
	memset(&fs->progress, 0, sizeof fs->progress);
	df_array_clear(&fs->failures);
	df_hash_clear(&fs->failure_by_path);
	df_array_clear(&fs->absent_folders);
	df_hash_clear(&fs->absent_by_path);
	sys_mutex_unlock_exclusive(&fs->rw);

	turn_on_payload p = {fs, session};
	const dd_status st = df_async_post(DF_QUEUE_DATABASE, turn_on_db_task, DF_PAYLOAD(p));
	if (st != DD_OK)
	{
		/* Nothing will load the faces found before, so the search must not run as if it had: it stays off, and
		   turning it on again tries again. */
		df_log(df_cs("df_face_search_turn_on"), dd_status_name(st));
		df_face_search_turn_off(fs);
		return;
	}
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

void df_face_search_turn_off(df_face_search* fs)
{
	sys_mutex_lock_exclusive(&fs->rw);
	sys_atomic_store_u32(&fs->enabled, 0u);
	++fs->session;
	df_shared_slot_store(&fs->store, NULL);
	df_shared_slot_store(&fs->overview, NULL);
	df_faces_set_active_store(NULL);
	df_faces_set_active_overview(NULL);
	memset(&fs->progress, 0, sizeof fs->progress);
	fs->priority = df_string_empty();
	for (size_t i = 0; i < fs->results.count; ++i)
	{
		scan_result_entry* r = (scan_result_entry*)df_array_at(&fs->results, i);
		if (r->has_record)
		{
			df_faces_record_free(&r->record);
		}
	}
	df_array_clear(&fs->results);
	df_array_clear(&fs->marks);
	sys_mutex_unlock_exclusive(&fs->rw);

	sys_event_set(&fs->wake);
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

static void return_face_deletion(void* block)
{
	df_face_deletion* request = (df_face_deletion*)block;
	df_ui_post_parcel(&request->parcel, request->done);
}

static void delete_data_db_task(void* block)
{
	df_face_deletion* request = (df_face_deletion*)block;
	df_database* db = df_app_database();
	df_face_search* fs = df_index_state_faces(db->state);
	request->deleted = fs_is_current(fs, request->session) && df_database_delete_face_records(db);
	if (request->deleted && request->forget && fs_is_current(fs, request->session))
	{
		request->forgotten = df_database_forget_face_book(db, request->book_generation);
	}
	return_face_deletion(request);
}

void df_face_search_delete_data(df_face_search* fs, df_face_deletion* request, df_ui_parcel_fn* done)
{
	df_face_search_turn_off(fs);
	request->session = df_face_search_session(fs);
	request->done = done;
	request->deleted = false;
	request->forgotten = false;
	const dd_status st = df_async_post_owned(DF_QUEUE_DATABASE, delete_data_db_task, request, return_face_deletion);
	if (st != DD_OK)
	{
		/* The release has already sent the failed request back to the UI. */
		df_log(df_cs("df_face_search_delete_data"), dd_status_name(st));
	}
}

void df_face_search_pause(df_face_search* fs, bool paused)
{
	sys_atomic_store_u32(&fs->paused, paused ? 1u : 0u);
	sys_event_set(&fs->wake);
	if (!paused)
	{
		df_face_search_start_scan(fs);
	}
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

void df_face_search_prioritize(df_face_search* fs, dd_string path)
{
	if (!df_face_search_is_enabled(fs))
	{
		return;
	}
	sys_mutex_lock_exclusive(&fs->rw);
	fs->priority = df_intern(path);
	sys_mutex_unlock_exclusive(&fs->rw);
	sys_event_set(&fs->wake);
}

/* ---- Restamp & marks ----------------------------------------------------------------------------------------- */

static void apply_marks(df_face_search* fs)
{
	df_array marks;
	df_array_init(&marks, sizeof(restamp_mark_entry));

	sys_mutex_lock_exclusive(&fs->rw);
	marks = fs->marks;
	df_array_init(&fs->marks, sizeof(restamp_mark_entry));
	sys_mutex_unlock_exclusive(&fs->rw);

	const df_face_store* cstore = df_face_search_store(fs);
	if (marks.count == 0 || cstore == NULL)
	{
		df_face_store_release(cstore);
		df_array_free(&marks);
		return;
	}

	df_face_store* store = (df_face_store*)(uintptr_t)cstore;
	const restamp_mark_entry* mp = (const restamp_mark_entry*)marks.p;
	df_faces_record rec;
	df_faces_record_init(&rec);

	for (size_t i = 0; i < marks.count; ++i)
	{
		if (!df_face_store_record(store, mp[i].path, &rec) || rec.stamp != mp[i].from)
		{
			df_faces_record_free(&rec);
			df_faces_record_init(&rec);
			continue;
		}
		rec.stamp = mp[i].to;
		if (mp[i].orientation_from != mp[i].orientation_to)
		{
			df_faces_turn_record(&rec, mp[i].orientation_from, mp[i].orientation_to);
		}
		(void)df_face_store_add(store, mp[i].path, &rec);
		df_faces_record_free(&rec);
		df_faces_record_init(&rec);
	}

	df_faces_record_free(&rec);
	df_face_store_publish(store);
	df_face_store_release(cstore);
	df_array_free(&marks);
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

static void queue_marks_task(dd_view_u8 payload)
{
	df_face_search* fs = NULL;
	memcpy(&fs, payload.p, sizeof fs);
	apply_marks(fs);
	df_face_search_queue_overview(fs);
}

void df_face_search_restamp(df_face_search* fs, dd_string path, int64_t from, int64_t to,
                            dd_orientation orientation_from, dd_orientation orientation_to)
{
	const df_face_store* s = df_face_search_store(fs);
	if (s == NULL)
	{
		return;
	}
	df_face_store_release(s);

	sys_mutex_lock_exclusive(&fs->rw);
	restamp_mark_entry* m = (restamp_mark_entry*)df_array_push(&fs->marks);
	if (m != NULL)
	{
		m->path = df_intern(path);
		m->from = from;
		m->to = to;
		m->orientation_from = orientation_from;
		m->orientation_to = orientation_to;
	}
	sys_mutex_unlock_exclusive(&fs->rw);

	sys_event_set(&fs->wake);
	/* plain data: refused only while closing or with the queue full, when the marks wait for the scan's next apply or
	   the next restamp's post */
	(void)df_async_post(DF_QUEUE_FACES, queue_marks_task, DF_PAYLOAD(fs));
}

/* ---- Scan results & workers ---------------------------------------------------------------------------------- */

static void add_result(df_face_search* fs, dd_string path, bool has_record, df_faces_record* record, uint64_t session)
{
	sys_mutex_lock_exclusive(&fs->rw);
	scan_result_entry* r = (scan_result_entry*)df_array_push(&fs->results);
	if (r != NULL)
	{
		r->path = df_intern(path);
		r->has_record = has_record;
		r->session = session;
		if (has_record && record != NULL)
		{
			r->record = *record;
			df_faces_record_init(record);
		}
		else
		{
			df_faces_record_init(&r->record);
		}
	}
	sys_mutex_unlock_exclusive(&fs->rw);
}

static size_t apply_results(df_face_search* fs, uint64_t session)
{
	apply_marks(fs);

	df_array results;
	sys_mutex_lock_exclusive(&fs->rw);
	results = fs->results;
	df_array_init(&fs->results, sizeof(scan_result_entry));
	sys_mutex_unlock_exclusive(&fs->rw);

	const df_face_store* cstore = df_face_search_store(fs);
	if (results.count == 0 || cstore == NULL || !fs_is_current(fs, session))
	{
		for (size_t i = 0; i < results.count; ++i)
		{
			scan_result_entry* r = (scan_result_entry*)df_array_at(&results, i);
			if (r->has_record)
			{
				df_faces_record_free(&r->record);
			}
		}
		df_array_free(&results);
		df_face_store_release(cstore);
		return 0;
	}

	df_face_store* store = (df_face_store*)(uintptr_t)cstore;
	size_t applied = 0;
	uint32_t faces_added = 0;
	uint32_t failed = 0;
	uint32_t waiting = 0;

	df_faces_record previous;
	df_faces_record_init(&previous);
	df_array packed;
	df_array_init(&packed, sizeof(uint8_t));

	for (size_t i = 0; i < results.count; ++i)
	{
		scan_result_entry* r = (scan_result_entry*)df_array_at(&results, i);
		if (r->session != session)
		{
			if (r->has_record)
			{
				df_faces_record_free(&r->record);
			}
			continue;
		}

		if (!r->has_record)
		{
			const dd_string folder = sys_path_folder(r->path);
			const bool missing = !path_exists(folder);
			const uint64_t key = df_item_key(missing ? folder : r->path);

			sys_mutex_lock_exclusive(&fs->rw);
			if (missing)
			{
				if (!df_hash_get(&fs->absent_by_path, key, NULL))
				{
					dd_string* af = (dd_string*)df_array_push(&fs->absent_folders);
					if (af != NULL)
					{
						*af = df_intern(folder);
						(void)df_hash_put(&fs->absent_by_path, key, (uint64_t)(fs->absent_folders.count - 1));
					}
				}
				++waiting;
			}
			else
			{
				uint64_t fidx = 0;
				if (df_hash_get(&fs->failure_by_path, key, &fidx))
				{
					++((path_failure_entry*)df_array_at(&fs->failures, (size_t)fidx))->count;
				}
				else
				{
					path_failure_entry* fe = (path_failure_entry*)df_array_push(&fs->failures);
					if (fe != NULL)
					{
						fe->path = r->path;
						fe->count = 1;
						(void)df_hash_put(&fs->failure_by_path, key, (uint64_t)(fs->failures.count - 1));
					}
				}
				++failed;
			}
			sys_mutex_unlock_exclusive(&fs->rw);
			continue;
		}

		if (df_face_store_record(store, r->path, &previous))
		{
			if (previous.stamp == r->record.stamp)
			{
				(void)df_faces_carry_marks(&previous, &r->record);
			}
			else if (previous.model == r->record.model)
			{
				const df_faces_found_face_view bv = {(const df_faces_found_face*)previous.faces.p,
				                                     previous.faces.count};
				const df_faces_found_face_view av = {(const df_faces_found_face*)r->record.faces.p,
				                                     r->record.faces.count};
				df_face_book_follow(&fs->book, r->path, bv, av, r->record.model);
			}
			df_faces_record_free(&previous);
			df_faces_record_init(&previous);
		}

		if (df_face_store_add(store, r->path, &r->record))
		{
			df_array_clear(&packed);
			if (df_faces_pack_record(&r->record, &packed) == DD_OK)
			{
				const dd_view_u8 pv = {(const uint8_t*)packed.p, packed.count};
				df_index_state_save_face_record(fs->index, r->path, pv, session);
			}
			faces_added += (uint32_t)r->record.faces.count;
			++applied;
		}

		df_faces_record_free(&r->record);
	}

	df_array_free(&packed);
	df_faces_record_free(&previous);
	df_array_free(&results);

	df_face_store_publish(store);
	df_face_store_release(cstore);

	sys_mutex_lock_exclusive(&fs->rw);
	fs->progress.done += (uint32_t)applied;
	fs->progress.faces += faces_added;
	fs->progress.unreadable += failed;
	fs->progress.waiting += waiting;
	fs->rate_count += applied;
	const double elapsed = ((double)df_now_ms() - fs->rate_start_ms) / 1000.0;
	if (elapsed > 1.0)
	{
		fs->progress.rate = (double)fs->rate_count / elapsed;
	}
	sys_mutex_unlock_exclusive(&fs->rw);

	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
	return applied;
}

/* ---- Photo & video worker tasks ------------------------------------------------------------------------------ */

typedef struct read_one_task_data
{
	df_face_search* fs;
	uint64_t session;
	dd_string path;
	df_file_type_ref ft;
	int64_t modified;
	df_array bytes;   /* uint8_t */
	df_array regions; /* df_faces_named_region */
	df_scan_io_permit permit;
} read_one_task_data;

static void read_one_task_data_release(void* block)
{
	read_one_task_data* d = (read_one_task_data*)block;
	df_scan_io_permit_release(&d->permit);
	df_array_free(&d->bytes);
	df_array_free(&d->regions);
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, d, sizeof *d);
}

static void read_one_worker_task(void* block)
{
	read_one_task_data* d = (read_one_task_data*)block;
	df_face_search* fs = d->fs;
	const int64_t byte_count = (int64_t)d->bytes.count;

	face_worker_slot* w = begin_worker();
	bool has_record = false;
	df_faces_record record;
	df_faces_record_init(&record);

	if (w != NULL)
	{
		if (!w->has_ff)
		{
			w->has_ff = df_files_init(&w->ff) == DD_OK;
		}
		if (w->has_ff && fs_is_current(fs, d->session) && w->embedder != NULL)
		{
			const df_faces_tuning* t = df_faces_defaults();
			const ld_size bound = {t->decode_edge, t->decode_edge};
			const dd_view_u8 bytes_view = {(const uint8_t*)d->bytes.p, d->bytes.count};
			const df_image* decoded = df_decode_for_faces(&w->ff, d->path, d->ft, bytes_view, bound);

			if (decoded != NULL)
			{
				const df_faces_named_region_view rv = {(const df_faces_named_region*)d->regions.p, d->regions.count};
				if (df_faces_read_record(w->detector, w->embedder, &w->scratch, decoded, rv, t, &record) == DD_OK)
				{
					has_record = true;
				}
				df_image_release(decoded);
			}
			else if (d->bytes.count > 0 || can_open_file_read(d->path))
			{
				has_record = true;
				record.model = df_faces_model_id();
				record.status = DF_FACES_RECORD_UNDECODABLE;
			}

			if (has_record)
			{
				record.stamp = d->modified;
			}
		}
	}

	end_worker(w);

	add_result(fs, d->path, has_record, &record, d->session);
	df_faces_record_free(&record);

	read_one_task_data_release(d);

	sys_mutex_lock_exclusive(&fs->rw);
	fs->bytes_in_flight -= byte_count;
	sys_mutex_unlock_exclusive(&fs->rw);
	sys_atomic_add_u32(&fs->in_flight, (uint32_t)-1);
	sys_event_set(&fs->wake);
}

typedef struct video_job
{
	uint32_t refs; /* atomic */
	df_face_search* fs;
	dd_string path;
	int64_t modified;
	uint64_t session;
	double length;
	uint32_t pending;    /* atomic */
	uint32_t abandoned;  /* atomic */
	uint32_t unreadable; /* atomic */
	sys_mutex rw;
	df_array frames; /* df_faces_video_frame */
} video_job;

static video_job* video_job_retain(video_job* j)
{
	sys_atomic_add_u32(&j->refs, 1u);
	return j;
}

static void video_job_release(video_job* j)
{
	if (sys_atomic_add_u32(&j->refs, (uint32_t)-1) == 1u)
	{
		for (size_t i = 0; i < j->frames.count; ++i)
		{
			df_faces_record_free(&((df_faces_video_frame*)df_array_at(&j->frames, i))->found);
		}
		df_array_free(&j->frames);
		const dd_allocator* alloc = df_alloc();
		alloc->free(alloc->ctx, j, sizeof *j);
	}
}

static void finish_video(video_job* job)
{
	df_face_search* fs = job->fs;
	if (sys_atomic_load_u32(&job->abandoned) != 0 || !fs_is_current(fs, job->session))
	{
		return;
	}

	if (sys_atomic_load_u32(&job->unreadable) != 0)
	{
		add_result(fs, job->path, false, NULL, job->session);
		return;
	}

	df_array frames;
	sys_mutex_lock_exclusive(&job->rw);
	frames = job->frames;
	df_array_init(&job->frames, sizeof(df_faces_video_frame));
	sys_mutex_unlock_exclusive(&job->rw);

	df_faces_record record;
	df_faces_record_init(&record);
	const df_faces_video_frame_view fv = {(const df_faces_video_frame*)frames.p, frames.count};
	if (df_faces_merge_video_frames(fv, job->length, df_faces_defaults(), &record) == DD_OK)
	{
		record.stamp = job->modified;
		add_result(fs, job->path, true, &record, job->session);
	}
	else
	{
		add_result(fs, job->path, false, NULL, job->session);
	}

	df_faces_record_free(&record);
	for (size_t i = 0; i < frames.count; ++i)
	{
		df_faces_record_free(&((df_faces_video_frame*)df_array_at(&frames, i))->found);
	}
	df_array_free(&frames);
}

typedef struct video_frame_task_data
{
	video_job* job;
	const df_av_key_frame_codec* codec;
	df_av_key_frame frame;
	int64_t bytes;
} video_frame_task_data;

static void video_frame_task_data_release(void* block)
{
	video_frame_task_data* d = (video_frame_task_data*)block;
	video_job* job = d->job;
	df_av_key_frame_codec_release(d->codec);
	df_av_key_frame_free(&d->frame);
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, d, sizeof *d);
	video_job_release(job);
}

static void video_frame_worker_task(void* block)
{
	video_frame_task_data* d = (video_frame_task_data*)block;
	video_job* job = d->job;
	df_face_search* fs = job->fs;

	face_worker_slot* w = begin_worker();
	df_faces_video_frame read;
	read.time = d->frame.time;
	df_faces_record_init(&read.found);
	read.found.status = DF_FACES_RECORD_UNDECODABLE;

	if (sys_atomic_load_u32(&job->abandoned) == 0 && fs_is_current(fs, job->session))
	{
		if (w == NULL || w->embedder == NULL)
		{
			sys_atomic_store_u32(&job->unreadable, 1u);
		}
		else
		{
			const df_faces_tuning* t = df_faces_defaults();
			const ld_size bound = {t->decode_edge, t->decode_edge};
			df_image* decoded = df_av_decode_key_frame(d->codec, &d->frame, bound);
			if (decoded != NULL)
			{
				const df_faces_named_region_view empty_rv = {NULL, 0};
				(void)df_faces_read_record(w->detector, w->embedder, &w->scratch, decoded, empty_rv, t, &read.found);
				df_image_release(decoded);
			}
		}
	}

	end_worker(w);

	sys_mutex_lock_exclusive(&job->rw);
	df_faces_video_frame* dst = (df_faces_video_frame*)df_array_push(&job->frames);
	if (dst != NULL)
	{
		*dst = read;
	}
	else
	{
		df_faces_record_free(&read.found);
	}
	sys_mutex_unlock_exclusive(&job->rw);

	if (sys_atomic_add_u32(&job->pending, (uint32_t)-1) == 1u)
	{
		finish_video(job);
	}

	const int64_t bytes = d->bytes;
	video_frame_task_data_release(d);

	sys_mutex_lock_exclusive(&fs->rw);
	fs->bytes_in_flight -= bytes;
	sys_mutex_unlock_exclusive(&fs->rw);
	sys_atomic_add_u32(&fs->in_flight, (uint32_t)-1);
	sys_event_set(&fs->wake);
}

typedef struct video_slice_ctx
{
	df_face_search* fs;
	video_job* job;
	df_av_format_decoder* decoder;
	const df_av_key_frame_codec* codec;
	uint64_t session;
	uint32_t max_in_flight;
	bool in_order;
	int32_t reads;
	uint64_t* last_apply_ms;
} video_slice_ctx;

static bool video_stopped(const video_slice_ctx* c)
{
	return !fs_is_current(c->fs, c->session) || df_app_is_closing() || df_face_search_is_paused(c->fs);
}

static int64_t fs_bytes_in_flight(df_face_search* fs)
{
	sys_mutex_lock_shared(&fs->rw);
	const int64_t b = fs->bytes_in_flight;
	sys_mutex_unlock_shared(&fs->rw);
	return b;
}

static bool video_read_slice_cb(void* ctx, double from_seconds, double* out_time)
{
	video_slice_ctx* c = (video_slice_ctx*)ctx;
	df_face_search* fs = c->fs;

	while (!video_stopped(c) && (sys_atomic_load_u32(&fs->in_flight) >= c->max_in_flight ||
	                             fs_bytes_in_flight(fs) > DF_FACES_MAX_BYTES_IN_FLIGHT))
	{
		const uint64_t now = df_now_ms();
		if (now - *c->last_apply_ms >= 250)
		{
			apply_results(fs, c->session);
			*c->last_apply_ms = now;
		}
		(void)sys_event_wait(&fs->wake, 100);
	}

	if (video_stopped(c))
	{
		sys_atomic_store_u32(&c->job->abandoned, 1u);
		return false;
	}

	df_av_key_frame frame;
	df_av_key_frame_init(&frame);
	bool ok = df_av_format_decoder_read_key_frame(c->decoder, from_seconds, c->in_order, &frame);
	if (!ok && c->reads == 0 && !c->in_order)
	{
		c->in_order = true;
		ok = df_av_format_decoder_read_key_frame(c->decoder, from_seconds, true, &frame);
	}
	++c->reads;
	if (!ok)
	{
		df_av_key_frame_free(&frame);
		return false;
	}

	*out_time = frame.time;
	const int64_t bytes = (int64_t)df_av_key_frame_bytes(&frame);

	const dd_allocator* alloc = df_alloc();
	video_frame_task_data* td = (video_frame_task_data*)alloc->alloc(alloc->ctx, sizeof *td);
	if (td == NULL)
	{
		df_av_key_frame_free(&frame);
		return false;
	}
	td->job = video_job_retain(c->job);
	td->codec = df_av_key_frame_codec_retain(c->codec);
	td->frame = frame;
	td->bytes = bytes;

	sys_mutex_lock_exclusive(&fs->rw);
	fs->bytes_in_flight += bytes;
	sys_mutex_unlock_exclusive(&fs->rw);
	sys_atomic_add_u32(&fs->in_flight, 1u);
	sys_atomic_add_u32(&c->job->pending, 1u);

	if (df_async_post_owned(DF_QUEUE_FACES_WORK, video_frame_worker_task, td, video_frame_task_data_release) != DD_OK)
	{
		sys_atomic_add_u32(&c->job->pending, (uint32_t)-1);
		sys_atomic_add_u32(&fs->in_flight, (uint32_t)-1);
		sys_mutex_lock_exclusive(&fs->rw);
		fs->bytes_in_flight -= bytes;
		sys_mutex_unlock_exclusive(&fs->rw);
		return false;
	}

	return true;
}

static void read_video(df_face_search* fs, uint64_t session, dd_string path, int64_t modified, uint64_t* last_apply_ms)
{
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	const bool opened = decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_THUMBNAIL);
	if (opened)
	{
		df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);
	}
	const df_av_key_frame_codec* codec = opened ? df_av_format_decoder_key_frame_codec(decoder) : NULL;

	if (codec == NULL)
	{
		bool has_rec = false;
		df_faces_record rec;
		df_faces_record_init(&rec);
		if (opened || can_open_file_read(path))
		{
			has_rec = true;
			rec.model = df_faces_model_id();
			rec.video = true;
			rec.status = DF_FACES_RECORD_UNDECODABLE;
			rec.stamp = modified;
		}
		add_result(fs, path, has_rec, &rec, session);
		df_faces_record_free(&rec);
		sys_event_set(&fs->wake);
		if (decoder != NULL)
		{
			df_av_format_decoder_destroy(decoder);
		}
		return;
	}

	const dd_allocator* alloc = df_alloc();
	video_job* job = (video_job*)alloc->alloc(alloc->ctx, sizeof *job);
	if (job == NULL)
	{
		df_av_key_frame_codec_release(codec);
		df_av_format_decoder_destroy(decoder);
		return;
	}
	memset(job, 0, sizeof *job);
	job->refs = 1;
	job->fs = fs;
	job->path = df_intern(path);
	job->modified = modified;
	job->session = session;
	const double span = df_av_format_decoder_end_time(decoder) - df_av_format_decoder_start_time(decoder);
	job->length = span > 0.0 ? span : 0.0;
	job->pending = 1;
	df_array_init(&job->frames, sizeof(df_faces_video_frame));

	video_slice_ctx sctx;
	sctx.fs = fs;
	sctx.job = job;
	sctx.decoder = decoder;
	sctx.codec = codec;
	sctx.session = session;
	sctx.max_in_flight = (uint32_t)(df_index_state_face_threads() * 2);
	sctx.in_order = false;
	sctx.reads = 0;
	sctx.last_apply_ms = last_apply_ms;

	(void)df_faces_read_video_slices(job->length, video_read_slice_cb, &sctx, DF_FACES_VIDEO_SLICES);

	if (sys_atomic_load_u32(&job->abandoned) == 0 && !path_exists(sys_path_folder(path)))
	{
		sys_atomic_store_u32(&job->unreadable, 1u);
	}
	if (sys_atomic_add_u32(&job->pending, (uint32_t)-1) == 1u)
	{
		finish_video(job);
	}

	video_job_release(job);
	df_av_key_frame_codec_release(codec);
	df_av_format_decoder_destroy(decoder);
}

/* ---- Scan pass ----------------------------------------------------------------------------------------------- */

typedef struct scan_candidate
{
	dd_string path;
	dd_string folder;
	int64_t modified;
	int64_t created;
	bool video;
	bool taken;
} scan_candidate;

typedef struct folder_newest_entry
{
	dd_string folder;
	int64_t newest;
} folder_newest_entry;

typedef struct scan_visit_ctx
{
	df_face_search* fs;
	const df_face_store* store;
	uint32_t model;
	uint32_t runs;
	bool* seen;
	df_hash* absent;
	df_scan_progress* counted;
	df_array* candidates;
	df_array* newest;
	df_hash* newest_map;
} scan_visit_ctx;

static void scan_visit_picture(void* vctx, dd_string path, const df_index_file* file, bool video)
{
	scan_visit_ctx* c = (scan_visit_ctx*)vctx;
	++c->counted->eligible;
	const int64_t modified = file->file_modified;

	uint32_t r = 0;
	if (df_face_store_find(c->store, path, &r))
	{
		if (r < c->runs)
		{
			c->seen[r] = true;
		}
		const df_picture_run* run = df_face_store_run(c->store, r);
		if (run->model == c->model && run->stamp == modified &&
		    (run->detection_revision >= DF_FACES_DETECTION_REVISION || run->status == DF_FACES_RECORD_UNDECODABLE))
		{
			++c->counted->done;
			c->counted->faces += run->count;
			return;
		}
	}

	const uint64_t pk = df_item_key(path);
	sys_mutex_lock_shared(&c->fs->rw);
	uint64_t fidx = 0;
	const bool failed_max = df_hash_get(&c->fs->failure_by_path, pk, &fidx) &&
	                        ((const path_failure_entry*)df_array_at(&c->fs->failures, (size_t)fidx))->count >=
	                            DF_FACES_MAX_FAILURES;
	sys_mutex_unlock_shared(&c->fs->rw);
	if (failed_max)
	{
		++c->counted->unreadable;
		return;
	}

	const dd_string folder = df_intern(sys_path_folder(path));
	const uint64_t fk = df_item_key(folder);
	if (df_hash_get(c->absent, fk, NULL))
	{
		++c->counted->waiting;
		return;
	}

	const int64_t created = df_index_file_created(file);
	scan_candidate* cand = (scan_candidate*)df_array_push(c->candidates);
	if (cand != NULL)
	{
		cand->path = df_intern(path);
		cand->folder = folder;
		cand->modified = modified;
		cand->created = created;
		cand->video = video;
		cand->taken = false;
	}

	uint64_t nidx = 0;
	if (df_hash_get(c->newest_map, fk, &nidx))
	{
		folder_newest_entry* ne = (folder_newest_entry*)df_array_at(c->newest, (size_t)nidx);
		if (created > ne->newest)
		{
			ne->newest = created;
		}
	}
	else
	{
		folder_newest_entry* ne = (folder_newest_entry*)df_array_push(c->newest);
		if (ne != NULL)
		{
			ne->folder = folder;
			ne->newest = created;
			(void)df_hash_put(c->newest_map, fk, (uint64_t)(c->newest->count - 1));
		}
	}
}

typedef struct candidate_sort_ctx
{
	const df_array* newest;
	const df_hash* newest_map;
} candidate_sort_ctx;

static int32_t cmp_scan_candidate(void* vctx, const void* a, const void* b)
{
	const candidate_sort_ctx* ctx = (const candidate_sort_ctx*)vctx;
	const scan_candidate* ca = (const scan_candidate*)a;
	const scan_candidate* cb = (const scan_candidate*)b;
	if (!dd_string_eq(ca->folder, cb->folder))
	{
		uint64_t ia = 0;
		uint64_t ib = 0;
		const int64_t na = df_hash_get(ctx->newest_map, df_item_key(ca->folder), &ia)
		                       ? ((const folder_newest_entry*)df_array_at(ctx->newest, (size_t)ia))->newest
		                       : 0;
		const int64_t nb = df_hash_get(ctx->newest_map, df_item_key(cb->folder), &ib)
		                       ? ((const folder_newest_entry*)df_array_at(ctx->newest, (size_t)ib))->newest
		                       : 0;
		if (na != nb)
		{
			return na > nb ? -1 : 1;
		}
		return txt_icmp(ca->folder, cb->folder);
	}
	return txt_icmp(sys_path_file_name(ca->path), sys_path_file_name(cb->path));
}

static void scan_pass(df_face_search* fs, uint64_t session)
{
	const df_face_store* cstore = df_face_search_store(fs);
	if (cstore == NULL || !fs_is_current(fs, session))
	{
		df_face_store_release(cstore);
		return;
	}
	df_face_store* store = (df_face_store*)(uintptr_t)cstore;

	const uint32_t model = df_faces_model_id();
	const uint32_t runs = df_face_store_run_count(store);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	bool* seen = runs > 0 ? (bool*)dd_arena_alloc(&scratch, runs * sizeof(bool), _Alignof(bool)) : NULL;
	if (runs > 0)
	{
		if (seen == NULL)
		{
			df_log(df_cs("face scan"), dd_status_name(DD_NO_MEMORY));
			dd_arena_free(&scratch);
			df_face_store_release(cstore);
			return;
		}
		memset(seen, 0, runs * sizeof(bool));
	}

	/* Re-check previously absent folders */
	df_hash absent;
	df_hash_init(&absent);
	{
		df_array looked_for;
		df_array_init(&looked_for, sizeof(dd_string));
		sys_mutex_lock_shared(&fs->rw);
		(void)df_array_copy(&looked_for, &fs->absent_folders);
		sys_mutex_unlock_shared(&fs->rw);

		df_hash volumes;
		df_hash_init(&volumes);
		char vol_buf[DF_PATH_CAP];

		for (size_t i = 0; i < looked_for.count; ++i)
		{
			if (df_app_is_closing())
			{
				df_hash_free(&volumes);
				df_array_free(&looked_for);
				df_hash_free(&absent);
				dd_arena_free(&scratch);
				df_face_store_release(cstore);
				return;
			}
			const dd_string folder = *(const dd_string*)df_array_at(&looked_for, i);
			const dd_string vol = volume_of(folder, dd_slice_of(vol_buf, sizeof vol_buf));
			bool present = true;
			if (vol.len > 0)
			{
				const uint64_t vk = df_item_key(vol);
				uint64_t pv = 0;
				if (df_hash_get(&volumes, vk, &pv))
				{
					present = pv != 0;
				}
				else
				{
					present = path_exists(vol);
					(void)df_hash_put(&volumes, vk, present ? 1u : 0u);
				}
			}
			if (!present || !path_exists(folder))
			{
				(void)df_hash_put(&absent, df_item_key(folder), 1u);
			}
		}

		sys_mutex_lock_exclusive(&fs->rw);
		for (size_t i = 0; i < fs->absent_folders.count;)
		{
			const dd_string folder = *(const dd_string*)df_array_at(&fs->absent_folders, i);
			const uint64_t fk = df_item_key(folder);
			if (!df_hash_get(&absent, fk, NULL))
			{
				(void)df_hash_remove(&fs->absent_by_path, fk);
				df_array_remove(&fs->absent_folders, i);
			}
			else
			{
				++i;
			}
		}
		sys_mutex_unlock_exclusive(&fs->rw);
		df_hash_free(&volumes);
		df_array_free(&looked_for);
	}

	df_scan_progress counted;
	memset(&counted, 0, sizeof counted);
	df_array candidates;
	df_array_init(&candidates, sizeof(scan_candidate));
	df_array newest;
	df_array_init(&newest, sizeof(folder_newest_entry));
	df_hash newest_map;
	df_hash_init(&newest_map);

	scan_visit_ctx vctx = {fs, store, model, runs, seen, &absent, &counted, &candidates, &newest, &newest_map};
	df_index_state_visit_collection_pictures(fs->index, sys_atomic_load_u32(&fs->photos) != 0,
	                                         sys_atomic_load_u32(&fs->videos) != 0, scan_visit_picture, &vctx);
	df_hash_free(&absent);

	/* Retire faces of pictures no longer in the index */
	bool retired = false;
	for (uint32_t r = 0; r < runs; ++r)
	{
		if (seen != NULL && seen[r])
		{
			continue;
		}
		const df_picture_run* run = df_face_store_run(store, r);
		df_index_file existing;
		if (!df_picture_run_is_current(run) ||
		    df_index_state_find_item(fs->index, df_interned_text(run->path), &existing))
		{
			continue;
		}
		df_face_store_retire(store, df_interned_text(run->path));
		retired = true;
	}
	if (retired)
	{
		df_face_store_publish(store);
		df_face_search_queue_overview(fs);
	}

	candidate_sort_ctx sctx = {&newest, &newest_map};
	(void)df_array_sort(&candidates, cmp_scan_candidate, &sctx);
	df_array_free(&newest);
	df_hash_free(&newest_map);

	sys_mutex_lock_exclusive(&fs->rw);
	fs->progress.eligible = counted.eligible;
	fs->progress.done = counted.done;
	fs->progress.unreadable = counted.unreadable;
	fs->progress.waiting = counted.waiting;
	fs->progress.faces = counted.faces;
	fs->progress.running = candidates.count > 0;
	fs->rate_start_ms = (double)df_now_ms();
	fs->rate_count = 0;
	sys_mutex_unlock_exclusive(&fs->rw);

	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);

	const uint32_t max_in_flight = (uint32_t)(df_index_state_face_threads() * 2);
	const uint64_t started_ms = df_now_ms();
	uint64_t last_apply_ms = started_ms;
	uint64_t last_overview_ms = started_ms;
	enum
	{
		DF_APPLY_INTERVAL_MS = 250
	};

	size_t next = 0;
	dd_string source_folder = df_string_empty();
	bool seek_free = false;
	scan_candidate* cand_arr = (scan_candidate*)candidates.p;

	while (fs_is_current(fs, session) && !df_app_is_closing() && !df_face_search_is_paused(fs))
	{
		if (sys_atomic_load_u32(&fs->index->scanning_items) > 0 ||
		    sys_atomic_load_u32(&fs->in_flight) >= max_in_flight ||
		    fs_bytes_in_flight(fs) > DF_FACES_MAX_BYTES_IN_FLIGHT)
		{
			const uint64_t now = df_now_ms();
			if (now - last_apply_ms >= DF_APPLY_INTERVAL_MS)
			{
				apply_results(fs, session);
				last_apply_ms = now;
			}
			(void)sys_event_wait(&fs->wake, 100);
			continue;
		}

		sys_mutex_lock_exclusive(&fs->rw);
		const dd_string wanted = fs->priority;
		fs->priority = df_string_empty();
		sys_mutex_unlock_exclusive(&fs->rw);

		size_t pick = SIZE_MAX;
		if (wanted.len > 0)
		{
			for (size_t i = 0; i < candidates.count; ++i)
			{
				if (!cand_arr[i].taken && dd_string_eq(cand_arr[i].path, wanted))
				{
					pick = i;
					break;
				}
			}
		}
		if (pick == SIZE_MAX)
		{
			while (next < candidates.count && cand_arr[next].taken)
			{
				++next;
			}
			if (next >= candidates.count)
			{
				break;
			}
			pick = next;
		}

		scan_candidate* c = &cand_arr[pick];
		sys_mutex_lock_shared(&fs->rw);
		const bool is_absent = df_hash_get(&fs->absent_by_path, df_item_key(c->folder), NULL);
		sys_mutex_unlock_shared(&fs->rw);
		if (is_absent)
		{
			c->taken = true;
			sys_mutex_lock_exclusive(&fs->rw);
			++fs->progress.waiting;
			sys_mutex_unlock_exclusive(&fs->rw);
			continue;
		}

		if (!dd_string_eq(c->folder, source_folder))
		{
			source_folder = c->folder;
			sys_storage storage;
			memset(&storage, 0, sizeof storage);
			if (sys_storage_of(source_folder, &scratch, &storage, NULL) == DD_OK)
			{
				seek_free = storage.seek_free;
			}
			else
			{
				seek_free = false;
			}
		}

		df_scan_io_permit permit;
		bool got_permit = df_scan_io_gate_try_start_face(&fs->scan_io, seek_free, &permit);
		while (!got_permit && fs_is_current(fs, session) && !df_app_is_closing() && !df_face_search_is_paused(fs))
		{
			const uint64_t now = df_now_ms();
			if (now - last_apply_ms >= DF_APPLY_INTERVAL_MS)
			{
				apply_results(fs, session);
				last_apply_ms = now;
			}
			(void)sys_event_wait(&fs->wake, 100);
			sys_mutex_lock_shared(&fs->rw);
			const bool other_priority = fs->priority.len > 0 && !dd_string_eq(fs->priority, c->path);
			sys_mutex_unlock_shared(&fs->rw);
			if (other_priority)
			{
				break;
			}
			got_permit = df_scan_io_gate_try_start_face(&fs->scan_io, seek_free, &permit);
		}

		if (!fs_is_current(fs, session) || df_app_is_closing() || df_face_search_is_paused(fs))
		{
			if (got_permit)
			{
				df_scan_io_permit_release(&permit);
			}
			break;
		}
		if (!got_permit)
		{
			continue;
		}
		c->taken = true;

		df_index_file file;
		if (!df_index_state_find_scanned_item(fs->index, c->path, &file) || file.file_modified != c->modified ||
		    (file.flags & (DF_INDEX_ITEM_IS_SIDECAR | DF_INDEX_ITEM_IS_OFFLINE)) != 0)
		{
			df_scan_io_permit_release(&permit);
			continue;
		}

		if (c->video)
		{
			read_video(fs, session, c->path, c->modified, &last_apply_ms);
			df_scan_io_permit_release(&permit);
			const uint64_t now = df_now_ms();
			if (now - last_apply_ms >= DF_APPLY_INTERVAL_MS)
			{
				apply_results(fs, session);
				last_apply_ms = now;
			}
			continue;
		}

		const dd_allocator* alloc = df_alloc();
		read_one_task_data* td = (read_one_task_data*)alloc->alloc(alloc->ctx, sizeof *td);
		if (td == NULL)
		{
			df_scan_io_permit_release(&permit);
			continue;
		}
		memset(td, 0, sizeof *td);
		td->fs = fs;
		td->session = session;
		td->path = c->path;
		td->ft = file.ft;
		td->modified = c->modified;
		td->permit = permit;
		df_array_init(&td->bytes, sizeof(uint8_t));
		df_array_init(&td->regions, sizeof(df_faces_named_region));

		if (file.has_metadata)
		{
			(void)df_faces_unpack_regions(df_interned_text(file.metadata.face_regions),
			                              df_item_metadata_dimensions(&file.metadata), file.metadata.orientation,
			                              &td->regions);
		}
		(void)df_files_read_thumbnail_source(c->path, file.ft, &td->bytes);

		const int64_t bcount = (int64_t)td->bytes.count;
		sys_mutex_lock_exclusive(&fs->rw);
		fs->bytes_in_flight += bcount;
		sys_mutex_unlock_exclusive(&fs->rw);
		sys_atomic_add_u32(&fs->in_flight, 1u);

		if (df_async_post_owned(DF_QUEUE_FACES_WORK, read_one_worker_task, td, read_one_task_data_release) != DD_OK)
		{
			sys_atomic_add_u32(&fs->in_flight, (uint32_t)-1);
			sys_mutex_lock_exclusive(&fs->rw);
			fs->bytes_in_flight -= bcount;
			sys_mutex_unlock_exclusive(&fs->rw);
		}

		const uint64_t now = df_now_ms();
		if (now - last_apply_ms >= DF_APPLY_INTERVAL_MS)
		{
			apply_results(fs, session);
			last_apply_ms = now;
		}
		if (now - last_overview_ms > 60000)
		{
			df_face_search_queue_overview(fs);
			last_overview_ms = now;
		}
	}

	while (sys_atomic_load_u32(&fs->in_flight) > 0 && !df_app_is_closing())
	{
		const uint64_t now = df_now_ms();
		if (now - last_apply_ms >= DF_APPLY_INTERVAL_MS)
		{
			apply_results(fs, session);
			last_apply_ms = now;
		}
		(void)sys_event_wait(&fs->wake, 100);
	}

	apply_results(fs, session);

	sys_mutex_lock_exclusive(&fs->rw);
	fs->progress.running = false;
	sys_mutex_unlock_exclusive(&fs->rw);

	df_face_search_trim_idle_workers();

	df_array_free(&candidates);
	dd_arena_free(&scratch);
	df_face_store_release(cstore);

	df_face_search_queue_overview(fs);
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
}

typedef struct scan_task_payload
{
	df_face_search* fs;
	uint64_t session;
} scan_task_payload;

static void scan_task(dd_view_u8 payload)
{
	scan_task_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_face_search* fs = p.fs;

	sys_atomic_store_u32(&fs->scan_wanted, 0u);
	scan_pass(fs, p.session);
	sys_atomic_store_u32(&fs->scanning, 0u);

	if ((sys_atomic_load_u32(&fs->scan_wanted) != 0 || !fs_is_current(fs, p.session)) && !df_app_is_closing())
	{
		df_face_search_start_scan(fs);
	}
}

void df_face_search_start_scan(df_face_search* fs)
{
	sys_atomic_store_u32(&fs->scan_wanted, 1u);
	const uint64_t session = df_face_search_session(fs);
	const df_face_store* s = df_face_search_store(fs);
	const bool ready = s != NULL;
	df_face_store_release(s);

	if (!df_face_search_is_enabled(fs) || df_face_search_is_paused(fs) || !ready ||
	    !df_index_state_is_init_complete(fs->index))
	{
		return;
	}
	sys_mutex_lock_exclusive(&fs->rw);
	if (session != fs->session || sys_atomic_exchange_u32(&fs->scanning, 1u) != 0)
	{
		sys_mutex_unlock_exclusive(&fs->rw);
		return;
	}

	scan_task_payload p = {fs, session};
	const bool retry = fs->progress.retry_at_ms != 0 || fs->progress.schedule_failed;
	fs->progress.retry_at_ms = 0;
	fs->progress.schedule_failed = false;
	sys_mutex_unlock_exclusive(&fs->rw);

	const dd_status st = df_async_post(DF_QUEUE_FACES, scan_task, DF_PAYLOAD(p));
	if (st != DD_OK)
	{
		df_log(df_cs("df_face_search_start_scan"), dd_status_name(st));
		const uint64_t next = df_now_ms() + 1000u;
		sys_mutex_lock_exclusive(&fs->rw);
		if (fs->session == p.session)
		{
			fs->progress.schedule_failed = retry;
			fs->progress.retry_at_ms = retry ? 0 : next;
		}
		else if (df_face_search_is_enabled(fs) && sys_atomic_load_u32(&fs->scan_wanted) != 0)
		{
			/* A new session may have asked for a pass while the old post held the scanning flag. */
			fs->progress.retry_at_ms = next;
		}
		sys_atomic_store_u32(&fs->scanning, 0u);
		sys_mutex_unlock_exclusive(&fs->rw);
	}
	if (retry)
	{
		df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
	}
}

void df_face_search_retry_due(df_face_search* fs, uint64_t now_ms)
{
	const uint64_t due = df_face_search_progress(fs).retry_at_ms;
	if (due != 0 && now_ms >= due && !df_app_is_closing())
	{
		df_face_search_start_scan(fs);
	}
}

/* ---- Overview & legacy signature binding --------------------------------------------------------------------- */

void df_face_search_bind_legacy_signatures(df_face_search* fs)
{
	const df_face_store* store = df_face_search_store(fs);
	if (store == NULL || df_face_book_unportable_count(&fs->book) == 0)
	{
		df_face_store_release(store);
		return;
	}

	const uint64_t version = df_face_book_generation(&fs->book);
	const uint64_t session = df_face_search_session(fs);
	const uint32_t model = df_faces_model_id();

	df_array all_marks;
	df_array_init(&all_marks, sizeof(df_picture_marks));
	(void)df_face_book_all_marks(&fs->book, &all_marks);

	df_array bindings;
	df_array_init(&bindings, sizeof(df_face_binding));
	df_array boxes;
	df_array_init(&boxes, sizeof(df_rectd));
	df_array matched;
	df_array_init(&matched, sizeof(int32_t));

	for (size_t i = 0; i < all_marks.count; ++i)
	{
		if (!fs_is_current(fs, session) || df_app_is_closing())
		{
			break;
		}
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&all_marks, i);
		const df_face_mark* ma = (const df_face_mark*)pm->marks.p;
		bool any_unsigned = false;
		for (size_t m = 0; m < pm->marks.count; ++m)
		{
			if (!ma[m].has_signature)
			{
				any_unsigned = true;
				break;
			}
		}
		if (!any_unsigned)
		{
			continue;
		}

		uint32_t r = 0;
		if (!df_face_store_find(store, pm->path, &r))
		{
			continue;
		}
		const df_picture_run* run = df_face_store_run(store, r);
		if (run->model != model || !df_picture_run_is_current(run))
		{
			continue;
		}

		df_array_clear(&boxes);
		(void)df_array_reserve(&boxes, run->count);
		for (uint32_t k = 0; k < run->count; ++k)
		{
			df_rectd* bp = (df_rectd*)df_array_push(&boxes);
			if (bp != NULL)
			{
				*bp = df_face_entry_bounds(df_face_store_entry(store, run->first + k));
			}
		}

		df_array_clear(&matched);
		const df_face_mark_view mv = {ma, pm->marks.count};
		const df_rectd_view bv = {(const df_rectd*)boxes.p, boxes.count};
		(void)df_faces_match_marks(mv, bv, &matched);
		const int32_t* mp = (const int32_t*)matched.p;

		for (size_t m = 0; m < matched.count; ++m)
		{
			if (mp[m] < 0 || ma[m].has_signature)
			{
				continue;
			}
			const uint32_t face = run->first + (uint32_t)mp[m];
			if (df_face_store_entry(store, face)->has_hash)
			{
				df_face_binding* b = (df_face_binding*)df_array_push(&bindings);
				if (b != NULL)
				{
					memset(b, 0, sizeof *b);
					b->ref.path = pm->path;
					b->ref.box = ma[m].box;
					b->ref.position = ma[m].position;
					b->ref.has_signature = true;
					b->ref.signature = df_face_store_signature(store, face);
					df_face_mark_init(&b->was);
					(void)df_face_mark_copy(&b->was, &ma[m]);
				}
			}
		}
	}

	if (bindings.count > 0 && fs_is_current(fs, session))
	{
		const df_face_binding_view bv = {(const df_face_binding*)bindings.p, bindings.count};
		(void)df_face_book_bind_signatures(&fs->book, bv, version);
	}

	for (size_t i = 0; i < bindings.count; ++i)
	{
		df_face_mark_free(&((df_face_binding*)df_array_at(&bindings, i))->was);
	}
	df_array_free(&bindings);
	df_array_free(&boxes);
	df_array_free(&matched);

	for (size_t i = 0; i < all_marks.count; ++i)
	{
		df_picture_marks* pm = (df_picture_marks*)df_array_at(&all_marks, i);
		for (size_t m = 0; m < pm->marks.count; ++m)
		{
			df_face_mark_free((df_face_mark*)df_array_at(&pm->marks, m));
		}
		df_array_free(&pm->marks);
	}
	df_array_free(&all_marks);
	df_face_store_release(store);
}

/* One parallel pass: the caller and the helpers it lends the work to claim its pieces in turn. A shared block, because a
   helper may start after the caller has returned, or never (one a stopping pool drops): the caller waits for every
   piece to be done, not for every helper, and the last holder frees the pass. A helper that starts late finds nothing
   to claim, so body and task_ctx, the caller's, are called only while the caller waits. */
typedef struct parallel_pass
{
	df_shared shared; /* kind DF_SHARED_FACES_PARALLEL_PASS */
	df_faces_parallel_task_fn* body;
	void* task_ctx;
	size_t count;
	size_t piece;
	size_t pieces;
	uint32_t next;      /* atomic: the next piece to claim */
	uint32_t done;      /* atomic: the pieces finished */
	sys_event finished; /* set as the last piece is finished */
} parallel_pass;

static void parallel_pass_on_release(df_shared* s)
{
	parallel_pass* p = (parallel_pass*)(void*)s;
	sys_event_destroy(&p->finished);
}

static void parallel_pass_run(parallel_pass* p)
{
	for (;;)
	{
		const size_t i = (size_t)sys_atomic_add_u32(&p->next, 1u);
		if (i >= p->pieces)
		{
			return;
		}
		const size_t begin = i * p->piece;
		const size_t end = df_min_size(p->count, (i + 1u) * p->piece);
		p->body(p->task_ctx, begin, end);
		if ((size_t)sys_atomic_add_u32(&p->done, 1u) + 1u == p->pieces)
		{
			sys_event_set(&p->finished);
		}
	}
}

static void parallel_helper_task(void* block)
{
	parallel_pass* p = (parallel_pass*)block;
	parallel_pass_run(p);
	df_shared_release(&p->shared);
}

static void parallel_helper_release(void* block)
{
	df_shared_release(&((parallel_pass*)block)->shared);
}

static void lend_faces_work(void* ctx, size_t count, df_faces_parallel_task_fn* body, void* task_ctx)
{
	(void)ctx;
	if (count == 0)
	{
		return;
	}
	const size_t threads = (size_t)df_max_i32(1, df_index_state_face_threads()) + 1u;
	const size_t piece = df_max_size(1u, count / (threads * 8u));

	parallel_pass* p = (parallel_pass*)(void*)df_shared_alloc(sizeof *p, DF_SHARED_FACES_PARALLEL_PASS,
	                                                          parallel_pass_on_release);
	if (p == NULL || sys_event_init(&p->finished, true, false, NULL) != DD_OK)
	{
		/* Without a pass to share, the caller does it all. */
		if (p != NULL)
		{
			df_shared_release(&p->shared);
		}
		body(task_ctx, 0, count);
		return;
	}
	p->body = body;
	p->task_ctx = task_ctx;
	p->count = count;
	p->piece = piece;
	p->pieces = (count + piece - 1u) / piece;

	const size_t helpers = df_min_size(threads - 1u, p->pieces - 1u);
	for (size_t h = 0; h < helpers; ++h)
	{
		df_shared_retain(&p->shared);
		/* Refused, the helper's reference is released, and the caller claims what it would have. */
		(void)df_async_post_owned(DF_QUEUE_FACES_WORK, parallel_helper_task, p, parallel_helper_release);
	}

	parallel_pass_run(p);
	while ((size_t)sys_atomic_load_u32(&p->done) < p->pieces)
	{
		(void)sys_event_wait(&p->finished, 50);
	}
	df_shared_release(&p->shared);
}

void df_faces_lend_work_for_test(size_t count, df_faces_parallel_task_fn* body, void* task_ctx)
{
	lend_faces_work(NULL, count, body, task_ctx);
}

typedef struct overview_ctx
{
	df_face_search* fs;
	uint64_t session;
	uint64_t book_generation;
} overview_ctx;

static void overview_regions_cb(void* vctx, dd_string path, df_picture_evidence* out)
{
	const overview_ctx* ctx = (const overview_ctx*)vctx;
	df_index_file item;
	if (!df_index_state_find_item(ctx->fs->index, path, &item))
	{
		return;
	}
	const df_item_metadata* md = item.has_metadata ? &item.metadata : NULL;
	const int64_t created = df_index_file_created(&item);
	if (md != NULL)
	{
		(void)df_faces_unpack_regions(df_interned_text(md->face_regions), df_item_metadata_dimensions(md),
		                              md->orientation, &out->regions);
		out->names = df_interned_text(md->people);
	}
	if (df_date_is_valid(created))
	{
		const txt_date dt = {(uint64_t)created};
		out->year = txt_date_to_day(dt).year;
	}
	out->taken = created;
}

static bool overview_cancel_cb(void* vctx)
{
	const overview_ctx* ctx = (const overview_ctx*)vctx;
	return !fs_is_current(ctx->fs, ctx->session) || df_app_is_closing() ||
	       df_face_book_generation(&ctx->fs->book) != ctx->book_generation;
}

static void overview_task(dd_view_u8 payload)
{
	df_face_search* fs = NULL;
	memcpy(&fs, payload.p, sizeof fs);
	if (!fs_is_live(fs))
	{
		return;
	}

	while (sys_atomic_exchange_u32(&fs->overview_wanted, 0u) != 0 && !df_app_is_closing())
	{
		const df_face_store* store = df_face_search_store(fs);
		if (store == NULL)
		{
			break;
		}

		sys_atomic_store_u32(&fs->names_changed, 0u);
		const uint64_t session = df_face_search_session(fs);
		const uint64_t started_ms = df_now_ms();

		df_face_search_bind_legacy_signatures(fs);
		const uint64_t book_generation = df_face_book_generation(&fs->book);

		overview_ctx ctx = {fs, session, book_generation};
		const df_overview* made = df_faces_make_overview(store, overview_regions_cb, &ctx, &fs->book,
		                                                 overview_cancel_cb, &ctx, df_faces_defaults(), lend_faces_work,
		                                                 NULL);

		const uint64_t took_ms = df_now_ms() - started_ms;
		if (made != NULL && took_ms >= 1000)
		{
			char msg[128];
			snprintf(msg, sizeof msg, "Compared %" PRIu32 " faces in %" PRIu64 " ms", df_face_store_face_count(store),
			         took_ms);
			df_log(df_cs("df_face_search_queue_overview"), df_cs(msg));
		}

		df_face_store_release(store);

		if (made == NULL)
		{
			continue;
		}

		bool published = false;
		sys_mutex_lock_exclusive(&fs->rw);
		if (fs->session == session && made->book_generation == df_face_book_generation(&fs->book))
		{
			df_faces_set_active_overview(made);
			df_shared_slot_store(&fs->overview, &made->shared);
			published = true;
		}
		sys_mutex_unlock_exclusive(&fs->rw);

		df_overview_release(made);
		if (published)
		{
			df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
		}
	}

	sys_atomic_store_u32(&fs->overview_running, 0u);
	if (sys_atomic_load_u32(&fs->overview_wanted) != 0)
	{
		df_face_search_queue_overview(fs);
	}
	else
	{
		df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
	}
}

void df_face_search_queue_overview(df_face_search* fs)
{
	sys_atomic_store_u32(&fs->overview_wanted, 1u);
	if (sys_atomic_exchange_u32(&fs->overview_running, 1u) != 0)
	{
		return;
	}
	df_index_state_invalidate_view(fs->index, DF_VIEW_INVALID_FACES);
	if (df_async_post(DF_QUEUE_FACES_OVERVIEW, overview_task, DF_PAYLOAD(fs)) != DD_OK)
	{
		sys_atomic_store_u32(&fs->overview_running, 0u);
	}
}

bool df_face_search_is_grouping(const df_face_search* fs)
{
	return sys_atomic_load_u32(&fs->overview_running) != 0 || sys_atomic_load_u32(&fs->overview_wanted) != 0;
}

void df_face_search_queue_overview_if_stale(df_face_search* fs)
{
	const df_face_store* store = df_face_search_store(fs);
	if (store == NULL)
	{
		return;
	}
	const df_overview* o = df_face_search_current_overview(fs);
	const bool stale = sys_atomic_load_u32(&fs->names_changed) != 0 || o == NULL || o->store != store ||
	                   o->generation != df_face_store_generation(store) ||
	                   o->book_generation != df_face_book_generation(&fs->book);
	df_overview_release(o);
	df_face_store_release(store);
	if (stale)
	{
		df_face_search_queue_overview(fs);
	}
}

void df_face_search_names_may_have_changed(df_face_search* fs)
{
	sys_atomic_store_u32(&fs->names_changed, 1u);
	const df_face_store* s = df_face_search_store(fs);
	const bool has_store = s != NULL;
	df_face_store_release(s);
	if (df_face_search_is_enabled(fs) && has_store)
	{
		df_face_search_queue_overview(fs);
	}
}
