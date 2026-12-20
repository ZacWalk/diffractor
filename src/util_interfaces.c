// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared atomic counters, handoff queue, folder-move path resolution,
// playback advance logic, and metadata key-value lists.

#include "util_interfaces.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"

static uint32_t g_file_handles_detached = 0;
static uint32_t g_jobs_running = 0;
static uint32_t g_loading_media = 0;
static uint32_t g_dragging_items = 0;
static uint32_t g_handling_crash = 0;
static uintptr_t g_last_loaded_type = 0;
static uint32_t g_network_allowed = 1;

uint32_t df_file_handles_detached_inc(void)
{
	return sys_atomic_add_u32(&g_file_handles_detached, 1u) + 1u;
}

uint32_t df_file_handles_detached_dec(void)
{
	return sys_atomic_add_u32(&g_file_handles_detached, UINT32_MAX) - 1u;
}

uint32_t df_file_handles_detached_read(void)
{
	return sys_atomic_load_u32(&g_file_handles_detached);
}

uint32_t df_jobs_running_inc(void)
{
	return sys_atomic_add_u32(&g_jobs_running, 1u) + 1u;
}

uint32_t df_jobs_running_dec(void)
{
	return sys_atomic_add_u32(&g_jobs_running, UINT32_MAX) - 1u;
}

uint32_t df_jobs_running_read(void)
{
	return sys_atomic_load_u32(&g_jobs_running);
}

uint32_t df_loading_media_inc(void)
{
	return sys_atomic_add_u32(&g_loading_media, 1u) + 1u;
}

uint32_t df_loading_media_dec(void)
{
	return sys_atomic_add_u32(&g_loading_media, UINT32_MAX) - 1u;
}

uint32_t df_loading_media_read(void)
{
	return sys_atomic_load_u32(&g_loading_media);
}

void df_loading_media_hold(void)
{
	(void)df_loading_media_inc();
}

void df_loading_media_release(void)
{
	(void)df_loading_media_dec();
}

uint32_t df_dragging_items_inc(void)
{
	return sys_atomic_add_u32(&g_dragging_items, 1u) + 1u;
}

uint32_t df_dragging_items_dec(void)
{
	return sys_atomic_add_u32(&g_dragging_items, UINT32_MAX) - 1u;
}

uint32_t df_dragging_items_read(void)
{
	return sys_atomic_load_u32(&g_dragging_items);
}

uint32_t df_handling_crash_inc(void)
{
	return sys_atomic_add_u32(&g_handling_crash, 1u) + 1u;
}

uint32_t df_handling_crash_dec(void)
{
	return sys_atomic_add_u32(&g_handling_crash, UINT32_MAX) - 1u;
}

uint32_t df_handling_crash_read(void)
{
	return sys_atomic_load_u32(&g_handling_crash);
}

/* The type is packed into one word, so a crash handler reads it with no lock and no memory a crash may have broken. */
dd_string df_last_loaded_type_get(dd_slice_u8 out)
{
	const uintptr_t word = sys_atomic_load_uptr(&g_last_loaded_type);
	uint8_t bytes[sizeof word];
	memcpy(bytes, &word, sizeof word);
	uint8_t text[1 + sizeof word];
	size_t len = 0;
	if (word != 0)
	{
		text[len++] = '.';
		for (size_t i = 0; i < sizeof bytes && bytes[i] != 0; i++)
		{
			text[len++] = bytes[i];
		}
	}
	return df_text_copy(out, dd_string_make(text, len));
}

void df_last_loaded_type_set(dd_string path)
{
	dd_string ext = sys_path_extension(path);
	if (ext.len > 0 && ext.p[0] == '.')
	{
		ext = dd_string_make(ext.p + 1, ext.len - 1u);
	}
	size_t n = ext.len < sizeof(uintptr_t) ? ext.len : sizeof(uintptr_t);
	if (n < ext.len)
	{
		while (n > 0 && (ext.p[n] & 0xC0u) == 0x80u)
		{
			n--;
		}
	}
	uint8_t bytes[sizeof(uintptr_t)] = {0};
	if (n > 0)
	{
		memcpy(bytes, ext.p, n);
	}
	uintptr_t word = 0;
	memcpy(&word, bytes, sizeof word);
	sys_atomic_store_uptr(&g_last_loaded_type, word);
}

bool df_network_allowed(void)
{
	return sys_atomic_load_u32(&g_network_allowed) != 0u;
}

void df_set_network_allowed(bool allowed)
{
	sys_atomic_store_u32(&g_network_allowed, allowed ? 1u : 0u);
}

/* ---- Batch results ------------------------------------------------------------------------------------------- */

df_results df_results_retain(const df_results* results)
{
	df_results copy;
	memset(&copy, 0, sizeof copy);
	if (results != NULL)
	{
		copy = *results;
		copy.hold = df_shared_retain(results->hold);
	}
	return copy;
}

void df_results_release(df_results* results)
{
	if (results != NULL)
	{
		df_shared_release(results->hold);
		memset(results, 0, sizeof *results);
	}
}

void df_results_complete(const df_results* results)
{
	if (results != NULL && results->sink.complete != NULL)
	{
		results->sink.complete(results->sink.ctx, df_string_empty());
	}
}

/* ---- Handoff queue ------------------------------------------------------------------------------------------- */

void df_handoff_queue_init(df_handoff_queue* q, size_t stride)
{
	LD_CHECK(q != NULL);
	memset(&q->lock, 0, sizeof q->lock);
	df_array_init(&q->values, stride);
}

void df_handoff_queue_free(df_handoff_queue* q)
{
	LD_CHECK(q != NULL);
	df_array_free(&q->values);
}

dd_status df_handoff_queue_push(df_handoff_queue* q, const void* value, bool* was_empty)
{
	LD_CHECK(q != NULL);
	LD_CHECK(value != NULL);

	sys_mutex_lock_exclusive(&q->lock);
	const bool empty = q->values.count == 0;
	void* slot = df_array_push(&q->values);
	if (slot != NULL)
	{
		memcpy(slot, value, q->values.stride);
	}
	sys_mutex_unlock_exclusive(&q->lock);

	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (was_empty != NULL)
	{
		*was_empty = empty;
	}
	return DD_OK;
}

dd_status df_handoff_queue_push_all(df_handoff_queue* q, dd_view_u8 records, bool* was_empty)
{
	LD_CHECK(q != NULL);

	sys_mutex_lock_exclusive(&q->lock);
	const bool empty = q->values.count == 0;
	const dd_status st = df_array_append(&q->values, records);
	const bool non_empty = q->values.count != 0;
	sys_mutex_unlock_exclusive(&q->lock);

	if (st != DD_OK)
	{
		return st;
	}
	if (was_empty != NULL)
	{
		*was_empty = empty && non_empty;
	}
	return DD_OK;
}

void df_handoff_queue_take_all(df_handoff_queue* q, df_array* out)
{
	LD_CHECK(q != NULL);
	LD_CHECK(out != NULL);
	LD_CHECK(out->stride == q->values.stride);
	LD_CHECK(out->count == 0);

	sys_mutex_lock_exclusive(&q->lock);
	const df_array tmp = q->values;
	q->values = *out;
	*out = tmp;
	sys_mutex_unlock_exclusive(&q->lock);
}

/* ---- Folder move path helper --------------------------------------------------------------------------------- */

static bool is_sep(uint8_t c)
{
	return c == '/' || c == '\\';
}

bool df_moved_with_folder(dd_string path, df_folder_move_view moves, dd_slice_u8 out, dd_string* moved)
{
	if (moved != NULL)
	{
		*moved = df_string_empty();
	}
	if (path.len == 0 || moves.p == NULL || moves.len == 0)
	{
		return false;
	}

	uint8_t scratch_buf[8192];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf));

	for (size_t i = 0; i < moves.len; i++)
	{
		const dd_arena_mark mark = dd_arena_save(&scratch);
		bool contains = false;
		if (sys_path_contains(moves.p[i].from, path, &scratch, &contains) == DD_OK && contains)
		{
			dd_string from = moves.p[i].from;
			size_t boundary = from.len;
			if (boundary > 0 && is_sep(from.p[boundary - 1]))
			{
				boundary -= 1;
			}
			if (boundary < path.len && is_sep(path.p[boundary]))
			{
				const dd_string tail = {path.p + boundary, path.len - boundary};
				(void)df_text_copy(out, moves.p[i].to);
				const dd_string r = df_text_append(out, tail);
				if (moved != NULL)
				{
					*moved = r;
				}
				dd_arena_restore(&scratch, mark);
				return true;
			}
		}
		dd_arena_restore(&scratch, mark);
	}

	return false;
}

/* ---- Playback advance ---------------------------------------------------------------------------------------- */

df_playback_advance df_calc_playback_advance(const df_playback_tick* t)
{
	LD_CHECK(t != NULL);

	if (t->is_slideshow && !t->is_photo && !t->is_av)
	{
		return DF_PLAYBACK_STOP;
	}

	if (!(t->is_photo ? t->photo_delay_elapsed : t->media_ended))
	{
		return DF_PLAYBACK_NONE;
	}

	if (!t->can_next)
	{
		return DF_PLAYBACK_STOP;
	}

	if (t->repeat == DF_REPEAT_ONE)
	{
		return DF_PLAYBACK_HOLD;
	}

	if (!t->is_slideshow && !t->auto_advance)
	{
		return DF_PLAYBACK_STOP;
	}

	if (t->has_next)
	{
		return t->next_is_current ? DF_PLAYBACK_HOLD : DF_PLAYBACK_ADVANCE;
	}

	if (t->repeat == DF_REPEAT_ALL && t->has_wrapped_next)
	{
		return t->wrapped_is_current ? DF_PLAYBACK_HOLD : DF_PLAYBACK_ADVANCE;
	}

	return DF_PLAYBACK_STOP;
}

/* ---- Metadata key-value list --------------------------------------------------------------------------------- */

static dd_string arena_copy_string(dd_arena* arena, dd_string s, dd_status* err)
{
	if (s.len == 0)
	{
		return df_string_empty();
	}
	uint8_t* mem = (uint8_t*)dd_arena_alloc(arena, s.len + 1u, 1);
	if (mem == NULL)
	{
		*err = DD_NO_MEMORY;
		return df_string_empty();
	}
	memcpy(mem, s.p, s.len);
	mem[s.len] = 0;
	dd_string out = {mem, s.len};
	return out;
}

void df_metadata_kv_list_init(df_metadata_kv_list* list)
{
	LD_CHECK(list != NULL);
	df_array_init(&list->items, sizeof(df_metadata_kv));
	dd_arena_init_growable(&list->arena, df_alloc(), 4096);
}

static void release_row_images(df_metadata_kv_list* list)
{
	for (size_t i = 0; i < list->items.count; i++)
	{
		const df_metadata_kv* row = (const df_metadata_kv*)df_array_at(&list->items, i);
		if (row->detail_kind == DF_META_DETAIL_IMAGE && row->detail.image != NULL)
		{
			df_image_release(row->detail.image);
		}
	}
}

void df_metadata_kv_list_free(df_metadata_kv_list* list)
{
	LD_CHECK(list != NULL);
	release_row_images(list);
	df_array_free(&list->items);
	dd_arena_free(&list->arena);
}

void df_metadata_kv_list_clear(df_metadata_kv_list* list)
{
	LD_CHECK(list != NULL);
	release_row_images(list);
	df_array_clear(&list->items);
	dd_arena_free(&list->arena);
	dd_arena_init_growable(&list->arena, df_alloc(), 4096);
}

dd_status df_metadata_kv_list_add(df_metadata_kv_list* list, const df_metadata_kv* row)
{
	LD_CHECK(list != NULL);
	LD_CHECK(row != NULL);

	const dd_arena_mark mark = dd_arena_save(&list->arena);
	dd_status st = DD_OK;

	df_metadata_kv copy = *row;
	copy.key = arena_copy_string(&list->arena, row->key, &st);
	copy.value = arena_copy_string(&list->arena, row->value, &st);
	copy.shape = arena_copy_string(&list->arena, row->shape, &st);
	copy.id = arena_copy_string(&list->arena, row->id, &st);

	switch (row->detail_kind)
	{
	case DF_META_DETAIL_NONE: break;
	case DF_META_DETAIL_TEXT: copy.detail.text = arena_copy_string(&list->arena, row->detail.text, &st); break;
	case DF_META_DETAIL_BINARY:
		if (row->detail.binary.bytes.len > 0)
		{
			uint8_t* dst = (uint8_t*)dd_arena_alloc(&list->arena, row->detail.binary.bytes.len, 1);
			if (dst == NULL)
			{
				st = DD_NO_MEMORY;
			}
			else
			{
				memcpy(dst, row->detail.binary.bytes.p, row->detail.binary.bytes.len);
				copy.detail.binary.bytes.p = dst;
				copy.detail.binary.bytes.len = row->detail.binary.bytes.len;
			}
		}
		break;
	case DF_META_DETAIL_NUMERIC:
		if (row->detail.numeric.values.len > 0)
		{
			const size_t bytes = row->detail.numeric.values.len * sizeof(uint16_t);
			uint16_t* dst = (uint16_t*)dd_arena_alloc(&list->arena, bytes, _Alignof(uint16_t));
			if (dst == NULL)
			{
				st = DD_NO_MEMORY;
			}
			else
			{
				memcpy(dst, row->detail.numeric.values.p, bytes);
				copy.detail.numeric.values.p = dst;
				copy.detail.numeric.values.len = row->detail.numeric.values.len;
			}
		}
		break;
	case DF_META_DETAIL_IMAGE:
		if (row->detail.image != NULL)
		{
			copy.detail.image = df_image_retain(row->detail.image);
		}
		break;
	}

	if (st != DD_OK)
	{
		dd_arena_restore(&list->arena, mark);
		return st;
	}

	df_metadata_kv* slot = (df_metadata_kv*)df_array_push(&list->items);
	if (slot == NULL)
	{
		if (copy.detail_kind == DF_META_DETAIL_IMAGE && copy.detail.image != NULL)
		{
			df_image_release(copy.detail.image);
		}
		dd_arena_restore(&list->arena, mark);
		return DD_NO_MEMORY;
	}

	*slot = copy;
	return DD_OK;
}
