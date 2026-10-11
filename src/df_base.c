// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: df_base.h's vocabulary: the allocator door, text in fixed buffers, the intern pool, growable arrays, the hash
// table, shared blocks and their slots, pictures, cancellation and the log. A shared block's count is the one thing
// written through a const pointer to it, here alone, as dd_block_free frees a const block.

#include "df_base.h"

#include "df_shared_slot_internal.h"

#include "libdesktop/platform/app.h"
#include "libdesktop/platform/image.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/utf.h"

/* ---- The allocator ------------------------------------------------------------------------------------------- */

static uintptr_t installed_alloc;

const dd_allocator* df_alloc(void)
{
	const uintptr_t a = sys_atomic_load_uptr(&installed_alloc);
	return a != 0 ? (const dd_allocator*)a : sys_heap_allocator();
}

void df_alloc_use(const dd_allocator* alloc)
{
	sys_atomic_store_uptr(&installed_alloc, (uintptr_t)alloc);
}

const dd_allocator* df_alloc_process(void)
{
	return sys_heap_allocator();
}

typedef struct memory_counter
{
	uintptr_t live_bytes;
	uintptr_t live_blocks;
	uintptr_t peak_bytes;
} memory_counter;

static memory_counter memory_counters[DF_MEMORY_TAG_COUNT];

static void* tagged_alloc(void* ctx, size_t size)
{
	memory_counter* counter = (memory_counter*)ctx;
	void* p = dd_alloc(sys_heap_allocator(), size);
	if (p == NULL)
	{
		return NULL;
	}
	const uintptr_t live = sys_atomic_add_uptr(&counter->live_bytes, (uintptr_t)size) + (uintptr_t)size;
	(void)sys_atomic_add_uptr(&counter->live_blocks, 1);
	uintptr_t peak = sys_atomic_load_uptr(&counter->peak_bytes);
	while (live > peak && !sys_atomic_compare_exchange_uptr(&counter->peak_bytes, &peak, live))
	{
	}
	return p;
}

static void tagged_free(void* ctx, void* p, size_t size)
{
	memory_counter* counter = (memory_counter*)ctx;
	if (p == NULL)
	{
		return;
	}
	dd_free(sys_heap_allocator(), p, size);
	(void)sys_atomic_add_uptr(&counter->live_bytes, (uintptr_t)0 - (uintptr_t)size);
	(void)sys_atomic_add_uptr(&counter->live_blocks, UINTPTR_MAX);
}

static const dd_allocator tagged_allocators[DF_MEMORY_TAG_COUNT] = {
	[DF_MEMORY_INDEX] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_INDEX]},
	[DF_MEMORY_INDEX_SUMMARY] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_INDEX_SUMMARY]},
	[DF_MEMORY_LOCATIONS] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_LOCATIONS]},
	[DF_MEMORY_FACES] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_FACES]},
	[DF_MEMORY_FACE_NETWORKS] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_FACE_NETWORKS]},
	[DF_MEMORY_SIDEBAR] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_SIDEBAR]},
	[DF_MEMORY_PICTURES] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_PICTURES]},
	[DF_MEMORY_PLATFORM] = {tagged_alloc, tagged_free, &memory_counters[DF_MEMORY_PLATFORM]},
};

const dd_allocator* df_alloc_process_for(df_memory_tag tag)
{
	LD_CHECK(tag >= 0 && tag < DF_MEMORY_TAG_COUNT);
	return &tagged_allocators[tag];
}

const dd_allocator* df_alloc_for(df_memory_tag tag)
{
	const uintptr_t installed = sys_atomic_load_uptr(&installed_alloc);
	return installed != 0 ? (const dd_allocator*)installed : df_alloc_process_for(tag);
}

df_memory_usage df_memory_usage_now(df_memory_tag tag)
{
	LD_CHECK(tag >= 0 && tag < DF_MEMORY_TAG_COUNT);
	const memory_counter* counter = &memory_counters[tag];
	df_memory_usage usage;
	usage.live_bytes = (uint64_t)sys_atomic_load_uptr(&counter->live_bytes);
	usage.live_blocks = (uint64_t)sys_atomic_load_uptr(&counter->live_blocks);
	usage.peak_bytes = (uint64_t)sys_atomic_load_uptr(&counter->peak_bytes);
	return usage;
}

dd_string df_memory_tag_name(df_memory_tag tag)
{
	switch (tag)
	{
	case DF_MEMORY_INDEX: return df_cs("Index");
	case DF_MEMORY_INDEX_SUMMARY: return df_cs("Index summary");
	case DF_MEMORY_LOCATIONS: return df_cs("Locations");
	case DF_MEMORY_FACES: return df_cs("Faces");
	case DF_MEMORY_FACE_NETWORKS: return df_cs("Face networks");
	case DF_MEMORY_SIDEBAR: return df_cs("Sidebar");
	case DF_MEMORY_PICTURES: return df_cs("Pictures");
	case DF_MEMORY_PLATFORM: return df_cs("Platform");
	case DF_MEMORY_TAG_COUNT: break;
	}
	return df_cs("Unknown");
}

/* ---- Text in fixed buffers ----------------------------------------------------------------------------------- */

/* The longest prefix of text, at most limit bytes, that ends on a character's boundary. */
static size_t utf8_fit(dd_string text, size_t limit)
{
	size_t n = text.len < limit ? text.len : limit;
	if (n < text.len)
	{
		while (n > 0 && txt_utf8_is_continuation(text.p[n]))
		{
			--n;
		}
	}
	return n;
}

dd_string df_text_copy(dd_slice_u8 out, dd_string text)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const size_t n = utf8_fit(text, out.len - 1);
	if (n > 0)
	{
		memmove(out.p, text.p, n);
	}
	out.p[n] = 0;
	return dd_string_make(out.p, n);
}

dd_string df_text_append(dd_slice_u8 out, dd_string text)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const dd_string have = df_text_of(dd_slice_u8_view(out));
	const size_t room = out.len - 1 - have.len;
	const size_t n = utf8_fit(text, room);
	if (n > 0)
	{
		memmove(out.p + have.len, text.p, n);
	}
	out.p[have.len + n] = 0;
	return dd_string_make(out.p, have.len + n);
}

dd_string df_text_of(dd_view_u8 buffer)
{
	size_t n = 0;
	while (n < buffer.len && buffer.p[n] != 0)
	{
		++n;
	}
	return dd_string_make(buffer.p, n);
}

bool df_text_ieq(dd_string a, dd_string b)
{
	return txt_icmp(a, b) == 0;
}

dd_status df_text_split_grow(dd_string text, bool quotes, txt_str_separator_fn separator, dd_slice_string storage,
                             dd_arena* scratch, dd_view_string* out)
{
	*out = (dd_view_string){0};
	size_t count = 0;
	dd_status st = txt_str_split(text, quotes, separator, storage, &count);
	if (st == DD_TOO_SMALL)
	{
		size_t bytes = 0;
		if (!dd_mul_size(count, sizeof(dd_string), &bytes))
		{
			return DD_TOO_LARGE;
		}
		dd_string* p = (dd_string*)dd_arena_alloc(scratch, bytes, _Alignof(dd_string));
		if (p == NULL)
		{
			return DD_NO_MEMORY;
		}
		storage = dd_slice_string_make(p, count);
		st = txt_str_split(text, quotes, separator, storage, &count);
	}
	if (st == DD_OK)
	{
		*out = (dd_view_string){storage.p, count};
	}
	return st;
}

/* ---- Interned strings ---------------------------------------------------------------------------------------- */

enum
{
	INTERN_CHUNK_BITS = 18,
	INTERN_CHUNK = 1 << INTERN_CHUNK_BITS,
	INTERN_CHUNKS_MAX = 1 << (32 - INTERN_CHUNK_BITS),
	INTERN_FIRST_SLOTS = 4096
};

/* A chunk's first bytes; its strings follow, each its length, its bytes and a zero, padded to DF_INTERN_ALIGN. A chunk
   never moves. */
typedef struct intern_chunk
{
	uint32_t size; /* the chunk's whole bytes, this header included */
	uint32_t used; /* bytes handed out, this header included */
} intern_chunk;

typedef struct intern_slot
{
	uint32_t hash;
	uint32_t at; /* the string's df_interned; 0: an empty slot */
} intern_slot;

/* A reference is the place its string starts: the chunk's number in the high bits, the offset in the chunk in the low
   INTERN_CHUNK_BITS. The header keeps every offset above 0, so 0 is left for the empty string. */
typedef struct intern_pool
{
	sys_mutex lock;
	intern_slot* slots;
	size_t capacity; /* slots, a power of two */
	size_t count;
	uint64_t bytes;
	uint32_t chunk_count;
	uint32_t open; /* 1 + the number of the chunk new strings are taken from; 0: none */
	/* An entry is written once, under the lock, before a reference into its chunk is handed out, and so is read
	   without it. */
	intern_chunk* chunks[INTERN_CHUNKS_MAX];
} intern_pool;

static intern_pool pool;

static uint64_t fnv1a(dd_view_u8 bytes)
{
	uint64_t h = UINT64_C(14695981039346656037);
	for (size_t i = 0; i < bytes.len; ++i)
	{
		h ^= bytes.p[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}

static uint32_t intern_hash(dd_string s)
{
	const uint64_t h = fnv1a(dd_string_bytes(s));
	return (uint32_t)(h ^ (h >> 32));
}

dd_string df_interned_text(df_interned s)
{
	if (s.at == 0)
	{
		return dd_string_make(NULL, 0);
	}
	const uint8_t* chunk = (const uint8_t*)pool.chunks[s.at >> INTERN_CHUNK_BITS];
	LD_CHECK(chunk != NULL);
	const uint8_t* at = chunk + (s.at & (INTERN_CHUNK - 1u));
	uint32_t len = 0;
	memcpy(&len, at, sizeof len);
	return dd_string_make(at + sizeof len, len);
}

/* Room for n bytes in the pool's open chunk, taking a new chunk where it has none: a whole chunk where its memory is
   given, and only the string's bytes where it is refused, as a fragmented 32-bit address space may refuse the one and
   give the other. A chunk its string fills is not opened, so the open one keeps its room for the strings that follow.
   Answers the reference, 0 where refused. Called under the lock. */
static uint32_t pool_take(size_t n)
{
	uint32_t number = pool.open - 1u;
	if (pool.open == 0 || pool.chunks[number]->size - pool.chunks[number]->used < n)
	{
		if (pool.chunk_count == INTERN_CHUNKS_MAX)
		{
			return 0;
		}
		const size_t exact = n + sizeof(intern_chunk);
		size_t size = exact < INTERN_CHUNK ? INTERN_CHUNK : exact;
		intern_chunk* c = (intern_chunk*)dd_alloc(df_alloc_process(), size);
		if (c == NULL && size > exact)
		{
			size = exact;
			c = (intern_chunk*)dd_alloc(df_alloc_process(), size);
		}
		if (c == NULL)
		{
			return 0;
		}
		c->size = (uint32_t)size;
		c->used = (uint32_t)sizeof(intern_chunk);
		number = pool.chunk_count;
		pool.chunks[number] = c;
		pool.chunk_count += 1;
		pool.bytes += (uint64_t)size;
		if (size > exact)
		{
			pool.open = number + 1u;
		}
	}
	intern_chunk* c = pool.chunks[number];
	const uint32_t at = (number << INTERN_CHUNK_BITS) | c->used;
	c->used += (uint32_t)n;
	return at;
}

/* Doubles the slot table. Called under the lock. */
static bool pool_grow(void)
{
	const size_t capacity = pool.capacity == 0 ? (size_t)INTERN_FIRST_SLOTS : pool.capacity * 2;
	size_t bytes = 0;
	if (!dd_mul_size(capacity, sizeof(intern_slot), &bytes))
	{
		return false;
	}
	intern_slot* slots = (intern_slot*)dd_alloc(df_alloc_process(), bytes);
	if (slots == NULL)
	{
		return false;
	}
	memset(slots, 0, bytes);
	for (size_t i = 0; i < pool.capacity; ++i)
	{
		const intern_slot* old = &pool.slots[i];
		if (old->at != 0)
		{
			size_t at = (size_t)old->hash & (capacity - 1);
			while (slots[at].at != 0)
			{
				at = (at + 1) & (capacity - 1);
			}
			slots[at] = *old;
		}
	}
	if (pool.slots != NULL)
	{
		dd_free(df_alloc_process(), pool.slots, pool.capacity * sizeof(intern_slot));
	}
	pool.slots = slots;
	pool.capacity = capacity;
	return true;
}

/* The one reference for s, in *out. */
static dd_status pool_intern(dd_string s, df_interned* out)
{
	*out = (df_interned){0};
	if (s.len == 0)
	{
		return DD_OK;
	}
	if (s.len > (size_t)DF_INTERN_MAX)
	{
		return DD_TOO_LARGE;
	}
	const uint32_t hash = intern_hash(s);
	dd_status st = DD_OK;
	sys_mutex_lock_exclusive(&pool.lock);
	if ((pool.count + 1) * 4 > pool.capacity * 3 && !pool_grow())
	{
		st = DD_NO_MEMORY;
	}
	else
	{
		size_t i = (size_t)hash & (pool.capacity - 1);
		for (;;)
		{
			intern_slot* slot = &pool.slots[i];
			if (slot->at == 0)
			{
				const uint32_t len = (uint32_t)s.len;
				const uint32_t at = pool_take((sizeof len + s.len + 1 + (DF_INTERN_ALIGN - 1u)) &
				                              ~(size_t)(DF_INTERN_ALIGN - 1u));
				if (at == 0)
				{
					st = DD_NO_MEMORY;
				}
				else
				{
					uint8_t* p = (uint8_t*)pool.chunks[at >> INTERN_CHUNK_BITS] + (at & (INTERN_CHUNK - 1u));
					memcpy(p, &len, sizeof len);
					memcpy(p + sizeof len, s.p, s.len);
					p[sizeof len + s.len] = 0;
					slot->hash = hash;
					slot->at = at;
					pool.count += 1;
					out->at = at;
				}
				break;
			}
			if (slot->hash == hash && dd_string_eq(df_interned_text((df_interned){slot->at}), s))
			{
				out->at = slot->at;
				break;
			}
			i = (i + 1) & (pool.capacity - 1);
		}
	}
	sys_mutex_unlock_exclusive(&pool.lock);
	return st;
}

dd_status df_intern_checked(dd_string s, dd_string* out)
{
	LD_CHECK(out != NULL);
	df_interned at;
	const dd_status st = pool_intern(s, &at);
	*out = df_interned_text(at);
	return st;
}

df_interned df_interned_of(dd_string s)
{
	df_interned result;
	const dd_status st = pool_intern(s, &result);
	if (st == DD_TOO_LARGE)
	{
		df_log_once(df_cs("df_intern"), df_cs("text longer than the interned strings keep was left out"));
	}
	else if (st != DD_OK)
	{
		df_log(df_cs("df_intern"), df_cs("the interned strings' memory was refused"));
		ld_trap("df_intern: the interned strings' memory was refused", __FILE__, __LINE__);
	}
	return result;
}

dd_string df_intern(dd_string s)
{
	return df_interned_text(df_interned_of(s));
}

bool df_is_interned(dd_string s)
{
	if (s.len == 0)
	{
		return true;
	}
	bool found = false;
	sys_mutex_lock_shared(&pool.lock);
	for (uint32_t i = 0; i < pool.chunk_count && !found; ++i)
	{
		const intern_chunk* c = pool.chunks[i];
		const uintptr_t at = (uintptr_t)s.p;
		found = at >= (uintptr_t)(c + 1) && at + s.len <= (uintptr_t)c + c->used;
	}
	sys_mutex_unlock_shared(&pool.lock);
	return found;
}

uint64_t df_intern_bytes(void)
{
	sys_mutex_lock_shared(&pool.lock);
	const uint64_t bytes = pool.bytes + (uint64_t)(pool.capacity * sizeof(intern_slot));
	sys_mutex_unlock_shared(&pool.lock);
	return bytes;
}

void df_intern_shutdown(void)
{
	sys_mutex_lock_exclusive(&pool.lock);
	for (uint32_t i = 0; i < pool.chunk_count; ++i)
	{
		dd_free(df_alloc_process(), pool.chunks[i], pool.chunks[i]->size);
		pool.chunks[i] = NULL;
	}
	if (pool.slots != NULL)
	{
		dd_free(df_alloc_process(), pool.slots, pool.capacity * sizeof(intern_slot));
	}
	pool.chunk_count = 0;
	pool.open = 0;
	pool.slots = NULL;
	pool.capacity = 0;
	pool.count = 0;
	pool.bytes = 0;
	sys_mutex_unlock_exclusive(&pool.lock);
}

/* ---- Growable arrays ----------------------------------------------------------------------------------------- */

/* The last allocation's generation: shared by every array, so a generation is never reused while a binding could
   still hold it. */
static uint32_t array_generations;

static uint32_t array_next_generation(void)
{
	uint32_t g = sys_atomic_add_u32(&array_generations, 1) + 1u;
	if (g == 0)
	{
		g = sys_atomic_add_u32(&array_generations, 1) + 1u;
	}
	return g;
}

void df_array_init(df_array* a, size_t stride)
{
	LD_CHECK(stride > 0);
	a->p = NULL;
	a->count = 0;
	a->capacity = 0;
	a->stride = stride;
	a->alloc = NULL;
	a->generation = 0;
}

dd_status df_array_reserve(df_array* a, size_t capacity)
{
	LD_CHECK(a->stride > 0);
	if (capacity <= a->capacity)
	{
		return DD_OK;
	}
	/* The first room is what is asked for: a caller that knows its count gets no more. */
	const size_t first = capacity < 8 ? 8 : capacity;
	size_t grown = a->capacity == 0 ? first : a->capacity;
	while (grown < capacity)
	{
		if (!dd_mul_size(grown, 2, &grown))
		{
			grown = capacity;
			break;
		}
	}
	size_t bytes = 0;
	if (!dd_mul_size(grown, a->stride, &bytes))
	{
		return DD_TOO_LARGE;
	}
	const dd_allocator* alloc = a->alloc != NULL ? a->alloc : df_alloc();
	uint8_t* p = (uint8_t*)dd_alloc(alloc, bytes);
	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (a->count > 0)
	{
		memcpy(p, a->p, a->count * a->stride);
	}
	if (a->p != NULL)
	{
		dd_free(a->alloc, a->p, a->capacity * a->stride);
	}
	a->p = p;
	a->capacity = grown;
	a->alloc = alloc;
	a->generation = array_next_generation();
	return DD_OK;
}

void* df_array_push(df_array* a)
{
	return df_array_insert(a, a->count);
}

void* df_array_insert(df_array* a, size_t index)
{
	LD_CHECK(index <= a->count);
	size_t need = 0;
	if (!dd_add_size(a->count, 1, &need) || df_array_reserve(a, need) != DD_OK)
	{
		return NULL;
	}
	uint8_t* at = a->p + index * a->stride;
	if (index < a->count)
	{
		memmove(at + a->stride, at, (a->count - index) * a->stride);
	}
	memset(at, 0, a->stride);
	a->count += 1;
	return at;
}

dd_status df_array_append(df_array* a, dd_view_u8 records)
{
	LD_CHECK(records.len % a->stride == 0);
	const size_t n = records.len / a->stride;
	if (n == 0)
	{
		return DD_OK;
	}
	size_t need = 0;
	if (!dd_add_size(a->count, n, &need))
	{
		return DD_TOO_LARGE;
	}
	const dd_status status = df_array_reserve(a, need);
	if (status != DD_OK)
	{
		return status;
	}
	memcpy(a->p + a->count * a->stride, records.p, records.len);
	a->count = need;
	return DD_OK;
}

void* df_array_at(const df_array* a, size_t index)
{
	LD_CHECK(index < a->count);
	return a->p + index * a->stride;
}

void* df_array_last(const df_array* a)
{
	return a->count > 0 ? a->p + (a->count - 1) * a->stride : NULL;
}

void df_array_remove(df_array* a, size_t index)
{
	df_array_remove_range(a, index, 1);
}

void df_array_remove_range(df_array* a, size_t index, size_t count)
{
	LD_CHECK(index <= a->count && count <= a->count - index);
	const size_t after = a->count - index - count;
	if (after > 0)
	{
		memmove(a->p + index * a->stride, a->p + (index + count) * a->stride, after * a->stride);
	}
	a->count -= count;
}

void df_array_clear(df_array* a)
{
	a->count = 0;
}

void df_array_free(df_array* a)
{
	if (a->p != NULL)
	{
		dd_free(a->alloc, a->p, a->capacity * a->stride);
	}
	a->p = NULL;
	a->count = 0;
	a->capacity = 0;
	a->alloc = NULL;
	a->generation = 0;
}

dd_status df_array_copy(df_array* dst, const df_array* src)
{
	LD_CHECK(dst->stride == src->stride);
	if (dst == src)
	{
		return DD_OK;
	}
	const dd_status status = df_array_reserve(dst, src->count);
	if (status != DD_OK)
	{
		return status;
	}
	if (src->count > 0)
	{
		memcpy(dst->p, src->p, src->count * src->stride);
	}
	dst->count = src->count;
	return DD_OK;
}

dd_view_u8 df_array_bytes(const df_array* a)
{
	return dd_view_u8_make(a->p, a->count * a->stride);
}

/* A stable merge sort of n records of stride bytes in data, through scratch of the same size. Bottom-up, so its depth
   is fixed whatever the input. */
static void merge_sort(uint8_t* data, uint8_t* scratch, size_t n, size_t stride, df_compare_fn* cmp, void* ctx)
{
	uint8_t* from = data;
	uint8_t* to = scratch;
	for (size_t width = 1; width < n; width *= 2)
	{
		for (size_t lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = lo + width < n ? lo + width : n;
			const size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				if (cmp(ctx, from + j * stride, from + i * stride) < 0)
				{
					memcpy(to + k * stride, from + j * stride, stride);
					++j;
				}
				else
				{
					memcpy(to + k * stride, from + i * stride, stride);
					++i;
				}
				++k;
			}
			if (i < mid)
			{
				memcpy(to + k * stride, from + i * stride, (mid - i) * stride);
				k += mid - i;
			}
			if (j < hi)
			{
				memcpy(to + k * stride, from + j * stride, (hi - j) * stride);
			}
		}
		uint8_t* t = from;
		from = to;
		to = t;
	}
	if (from != data)
	{
		memcpy(data, from, n * stride);
	}
}

dd_status df_array_sort(df_array* a, df_compare_fn* cmp, void* ctx)
{
	if (a->count < 2)
	{
		return DD_OK;
	}
	const size_t bytes = a->count * a->stride;
	const dd_allocator* alloc = df_alloc();
	uint8_t* scratch = (uint8_t*)dd_alloc(alloc, bytes);
	if (scratch == NULL)
	{
		return DD_NO_MEMORY;
	}
	merge_sort(a->p, scratch, a->count, a->stride, cmp, ctx);
	dd_free(alloc, scratch, bytes);
	return DD_OK;
}

typedef struct index_sort
{
	const uint8_t* records;
	size_t stride;
	df_compare_fn* cmp;
	void* ctx;
} index_sort;

static int32_t compare_indexes(void* ctx, const void* a, const void* b)
{
	const index_sort* s = (const index_sort*)ctx;
	uint32_t ia = 0;
	uint32_t ib = 0;
	memcpy(&ia, a, sizeof ia);
	memcpy(&ib, b, sizeof ib);
	return s->cmp(s->ctx, s->records + (size_t)ia * s->stride, s->records + (size_t)ib * s->stride);
}

dd_status df_sort_indexes(dd_slice_u32 order, dd_view_u8 records, size_t stride, df_compare_fn* cmp, void* ctx)
{
	if (order.len < 2)
	{
		return DD_OK;
	}
	LD_CHECK(stride > 0);
	for (size_t i = 0; i < order.len; ++i)
	{
		LD_CHECK(((size_t)order.p[i] + 1) * stride <= records.len);
	}
	const size_t bytes = order.len * sizeof(uint32_t);
	const dd_allocator* alloc = df_alloc();
	uint8_t* scratch = (uint8_t*)dd_alloc(alloc, bytes);
	if (scratch == NULL)
	{
		return DD_NO_MEMORY;
	}
	index_sort s = {records.p, stride, cmp, ctx};
	merge_sort((uint8_t*)order.p, scratch, order.len, sizeof(uint32_t), compare_indexes, &s);
	dd_free(alloc, scratch, bytes);
	return DD_OK;
}

/* ---- A hash table of 64-bit keys ----------------------------------------------------------------------------- */

void df_hash_init(df_hash* h)
{
	h->slots = NULL;
	h->capacity = 0;
	h->count = 0;
	h->alloc = NULL;
}

static size_t hash_home(uint64_t key, size_t capacity)
{
	/* Keys are often hashes already, but may be small indexes: mix them so neighbours spread. */
	uint64_t x = key;
	x ^= x >> 33;
	x *= UINT64_C(0xFF51AFD7ED558CCD);
	x ^= x >> 33;
	return (size_t)x & (capacity - 1);
}

static dd_status hash_resize(df_hash* h, size_t capacity)
{
	size_t bytes = 0;
	if (!dd_mul_size(capacity, sizeof(df_hash_slot), &bytes))
	{
		return DD_TOO_LARGE;
	}
	const dd_allocator* alloc = h->alloc != NULL ? h->alloc : df_alloc();
	df_hash_slot* slots = (df_hash_slot*)dd_alloc(alloc, bytes);
	if (slots == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(slots, 0, bytes);
	for (size_t i = 0; i < h->capacity; ++i)
	{
		if (h->slots[i].key != 0)
		{
			size_t at = hash_home(h->slots[i].key, capacity);
			while (slots[at].key != 0)
			{
				at = (at + 1) & (capacity - 1);
			}
			slots[at] = h->slots[i];
		}
	}
	if (h->slots != NULL)
	{
		dd_free(h->alloc, h->slots, h->capacity * sizeof(df_hash_slot));
	}
	h->slots = slots;
	h->capacity = capacity;
	h->alloc = alloc;
	return DD_OK;
}

bool df_hash_get(const df_hash* h, uint64_t key, uint64_t* value)
{
	LD_CHECK(key != 0);
	if (h->count == 0)
	{
		return false;
	}
	size_t at = hash_home(key, h->capacity);
	while (h->slots[at].key != 0)
	{
		if (h->slots[at].key == key)
		{
			if (value != NULL)
			{
				*value = h->slots[at].value;
			}
			return true;
		}
		at = (at + 1) & (h->capacity - 1);
	}
	return false;
}

dd_status df_hash_put(df_hash* h, uint64_t key, uint64_t value)
{
	LD_CHECK(key != 0);
	if ((h->count + 1) * 4 > h->capacity * 3)
	{
		const dd_status status = hash_resize(h, h->capacity == 0 ? 16 : h->capacity * 2);
		if (status != DD_OK)
		{
			return status;
		}
	}
	size_t at = hash_home(key, h->capacity);
	while (h->slots[at].key != 0 && h->slots[at].key != key)
	{
		at = (at + 1) & (h->capacity - 1);
	}
	if (h->slots[at].key == 0)
	{
		h->slots[at].key = key;
		h->count += 1;
	}
	h->slots[at].value = value;
	return DD_OK;
}

bool df_hash_remove(df_hash* h, uint64_t key)
{
	LD_CHECK(key != 0);
	if (h->count == 0)
	{
		return false;
	}
	const size_t mask = h->capacity - 1;
	size_t at = hash_home(key, h->capacity);
	while (h->slots[at].key != key)
	{
		if (h->slots[at].key == 0)
		{
			return false;
		}
		at = (at + 1) & mask;
	}
	/* Backward-shift deletion: move each later slot of the run back where its home allows. */
	size_t hole = at;
	size_t next = (hole + 1) & mask;
	while (h->slots[next].key != 0)
	{
		const size_t home = hash_home(h->slots[next].key, h->capacity);
		const bool between = hole <= next ? (home > hole && home <= next) : (home > hole || home <= next);
		if (!between)
		{
			h->slots[hole] = h->slots[next];
			hole = next;
		}
		next = (next + 1) & mask;
	}
	h->slots[hole].key = 0;
	h->slots[hole].value = 0;
	h->count -= 1;
	return true;
}

bool df_hash_next(const df_hash* h, size_t* cursor, uint64_t* key, uint64_t* value)
{
	while (*cursor < h->capacity)
	{
		const df_hash_slot* slot = &h->slots[*cursor];
		*cursor += 1;
		if (slot->key != 0)
		{
			if (key != NULL)
			{
				*key = slot->key;
			}
			if (value != NULL)
			{
				*value = slot->value;
			}
			return true;
		}
	}
	return false;
}

void df_hash_clear(df_hash* h)
{
	if (h->slots != NULL)
	{
		memset(h->slots, 0, h->capacity * sizeof(df_hash_slot));
	}
	h->count = 0;
}

void df_hash_free(df_hash* h)
{
	if (h->slots != NULL)
	{
		dd_free(h->alloc, h->slots, h->capacity * sizeof(df_hash_slot));
	}
	df_hash_init(h);
}

uint64_t df_hash_bytes(dd_view_u8 bytes)
{
	return fnv1a(bytes);
}

uint64_t df_hash_string(dd_string s)
{
	return fnv1a(dd_string_bytes(s));
}

uint64_t df_hash_string_nocase(dd_string s)
{
	uint64_t h = UINT64_C(14695981039346656037);
	size_t at = 0;
	while (at < s.len)
	{
		const uint32_t cp = txt_to_lower(txt_utf8_pop(s, &at));
		for (uint32_t shift = 0; shift < 32; shift += 8)
		{
			h ^= (uint64_t)((cp >> shift) & 0xFFu);
			h *= UINT64_C(1099511628211);
		}
	}
	return h != 0 ? h : UINT64_C(0x9E3779B97F4A7C15);
}

uint64_t df_hash_combine(uint64_t a, uint64_t b)
{
	const uint64_t h = a ^ (b + UINT64_C(0x9E3779B97F4A7C15) + (a << 6) + (a >> 2));
	return h != 0 ? h : UINT64_C(0x9E3779B97F4A7C15);
}

/* ---- Immutable blocks shared between threads ----------------------------------------------------------------- */

/* Whether s's header still names a kind: a freed block's does not (its last release clears it, and the test allocator
   fills freed memory), so a retain or release of one fails here rather than corrupting the heap. */
static void shared_check_live(const df_shared* s)
{
	LD_CHECK(s->kind > DF_SHARED_NONE && s->kind < DF_SHARED_KIND_COUNT);
}

df_shared* df_shared_alloc_in(const dd_allocator* alloc, size_t size, df_shared_kind kind,
                              df_shared_release_fn* release)
{
	LD_CHECK(size >= sizeof(df_shared));
	LD_CHECK(kind > DF_SHARED_NONE && kind < DF_SHARED_KIND_COUNT);
	if (alloc == NULL)
	{
		alloc = df_alloc();
	}
	df_shared* s = (df_shared*)dd_alloc(alloc, size);
	if (s == NULL)
	{
		return NULL;
	}
	memset(s, 0, size);
	s->refs = 1;
	s->kind = (uint32_t)kind;
	s->size = size;
	s->alloc = alloc;
	s->release = release;
	return s;
}

static const dd_allocator* shared_kind_alloc(df_shared_kind kind)
{
	if (kind == DF_SHARED_INDEX_FOLDER)
	{
		return df_alloc_for(DF_MEMORY_INDEX);
	}
	if (kind == DF_SHARED_INDEX_HISTOGRAMS || kind == DF_SHARED_INDEX_METADATA_SUMMARY ||
	    kind == DF_SHARED_INDEX_FOLDER_LIST)
	{
		return df_alloc_for(DF_MEMORY_INDEX_SUMMARY);
	}
	if (kind == DF_SHARED_FACE_ROSTER || kind == DF_SHARED_FACE_OVERVIEW || kind == DF_SHARED_FACE_STORE)
	{
		return df_alloc_for(DF_MEMORY_FACES);
	}
	if (kind == DF_SHARED_IMAGE || kind == DF_SHARED_ENCODED_IMAGE)
	{
		return df_alloc_for(DF_MEMORY_PICTURES);
	}
	return df_alloc();
}

df_shared* df_shared_alloc(size_t size, df_shared_kind kind, df_shared_release_fn* release)
{
	return df_shared_alloc_in(shared_kind_alloc(kind), size, kind, release);
}

const df_shared* df_shared_retain(const df_shared* s)
{
	if (s != NULL)
	{
		shared_check_live(s);
		/* The count is the one field written through a const block: here and in df_shared_release alone.
		   sys_atomic_add_u32 answers the count before the add. */
		df_shared* w = (df_shared*)(uintptr_t)s;
		const uint32_t before = sys_atomic_add_u32(&w->refs, 1);
		LD_CHECK(before > 0);
	}
	return s;
}

/* The kinds whose release functions touch what only the UI thread may: textures, in the window's texture table. */
static bool kind_releases_on_ui(uint32_t kind)
{
	return kind == DF_SHARED_TEXTURE_STATE || kind == DF_SHARED_DISPLAY_STATE;
}

static uintptr_t ui_release_hooks;     /* const df_shared_ui_release_hooks* */
static uintptr_t deferred_head;        /* df_shared*: the blocks handed to the UI thread, newest first */
static uint32_t deferred_wake_pending; /* a wake asked and not yet answered by df_shared_release_deferred */

static void shared_free(df_shared* w)
{
	if (w->release != NULL)
	{
		w->release(w);
	}
	w->kind = DF_SHARED_NONE;
	dd_free(w->alloc, w, w->size);
}

/* Hands w, whose last reference has gone, to the UI thread when its kind and the calling thread require it; whether it
   did. A push onto a list the UI thread takes whole, so no pop races another. */
static bool shared_defer_to_ui(df_shared* w)
{
	if (!kind_releases_on_ui(w->kind))
	{
		return false;
	}
	const df_shared_ui_release_hooks* hooks = (const df_shared_ui_release_hooks*)sys_atomic_load_uptr(
		&ui_release_hooks);
	if (hooks == NULL || !hooks->must_defer())
	{
		return false;
	}

	uintptr_t head = sys_atomic_load_uptr(&deferred_head);
	do
	{
		w->deferred_next = (df_shared*)head;
	} while (!sys_atomic_compare_exchange_uptr(&deferred_head, &head, (uintptr_t)w));

	if (sys_atomic_exchange_u32(&deferred_wake_pending, 1u) == 0u && !hooks->wake())
	{
		/* No wake reached the UI thread, so the next release asks again; this block waits for it, or the last drain. */
		sys_atomic_store_u32(&deferred_wake_pending, 0u);
	}
	return true;
}

void df_shared_release(const df_shared* s)
{
	if (s == NULL)
	{
		return;
	}
	shared_check_live(s);
	df_shared* w = (df_shared*)(uintptr_t)s;
	const uint32_t before = sys_atomic_add_u32(&w->refs, UINT32_MAX);
	LD_CHECK(before != 0);
	if (before == 1 && !shared_defer_to_ui(w))
	{
		shared_free(w);
	}
}

void df_shared_set_ui_release_hooks(const df_shared_ui_release_hooks* hooks)
{
	LD_CHECK(hooks == NULL || (hooks->must_defer != NULL && hooks->wake != NULL));
	sys_atomic_store_uptr(&ui_release_hooks, (uintptr_t)hooks);
}

size_t df_shared_release_deferred(void)
{
	/* Cleared before the list is taken: a block handed on after this point asks for a wake of its own. */
	sys_atomic_store_u32(&deferred_wake_pending, 0u);
	df_shared* newest = (df_shared*)sys_atomic_exchange_uptr(&deferred_head, 0);

	df_shared* oldest = NULL;
	while (newest != NULL)
	{
		df_shared* next = newest->deferred_next;
		newest->deferred_next = oldest;
		oldest = newest;
		newest = next;
	}

	size_t released = 0;
	while (oldest != NULL)
	{
		df_shared* next = oldest->deferred_next;
		oldest->deferred_next = NULL;
		shared_free(oldest);
		++released;
		oldest = next;
	}
	return released;
}

/* The slots' locks: a spin lock per stripe, chosen by the slot's address. A slot's critical section is a load or a swap
   and one count, so a spin is shorter than a wait. */
enum
{
	SLOT_STRIPES = 64
};

static uint32_t slot_locks[SLOT_STRIPES];

uint32_t* df_shared_slot_lock(const void* address)
{
	const uintptr_t a = (uintptr_t)address;
	uint32_t* lock = &slot_locks[(a >> 4) % SLOT_STRIPES];
	for (;;)
	{
		uint32_t expected = 0;
		if (sys_atomic_compare_exchange_u32(lock, &expected, 1))
		{
			return lock;
		}
		sys_cpu_pause();
	}
}

void df_shared_slot_unlock(uint32_t* lock)
{
	sys_atomic_store_u32(lock, 0);
}

const df_shared* df_shared_slot_load(df_shared_slot* slot)
{
	uint32_t* lock = df_shared_slot_lock(slot);
	const df_shared* s = (const df_shared*)sys_atomic_load_uptr(&slot->p);
	(void)df_shared_retain(s);
	df_shared_slot_unlock(lock);
	return s;
}

void df_shared_slot_store(df_shared_slot* slot, const df_shared* s)
{
	(void)df_shared_retain(s);
	uint32_t* lock = df_shared_slot_lock(slot);
	const df_shared* old = (const df_shared*)sys_atomic_exchange_uptr(&slot->p, (uintptr_t)s);
	df_shared_slot_unlock(lock);
	df_shared_release(old);
}

bool df_shared_slot_replace(df_shared_slot* slot, const df_shared* expected, const df_shared* desired)
{
	uint32_t* lock = df_shared_slot_lock(slot);
	const bool match = (const df_shared*)sys_atomic_load_uptr(&slot->p) == expected;
	if (match)
	{
		(void)df_shared_retain(desired);
		sys_atomic_store_uptr(&slot->p, (uintptr_t)desired);
	}
	df_shared_slot_unlock(lock);
	if (match)
	{
		df_shared_release(expected);
	}
	return match;
}

const df_bytes* df_bytes_make(dd_view_u8 bytes)
{
	size_t size = 0;
	if (!dd_add_size(sizeof(df_bytes), bytes.len, &size))
	{
		return NULL;
	}
	df_bytes* b = (df_bytes*)df_shared_alloc(size, DF_SHARED_BYTES, NULL);
	if (b == NULL)
	{
		return NULL;
	}
	b->len = bytes.len;
	if (bytes.len > 0)
	{
		memcpy((uint8_t*)b + sizeof(df_bytes), bytes.p, bytes.len);
	}
	return b;
}

dd_view_u8 df_bytes_view(const df_bytes* b)
{
	if (b == NULL)
	{
		return dd_view_u8_make(NULL, 0);
	}
	LD_CHECK(b->shared.kind == DF_SHARED_BYTES);
	return dd_view_u8_make(b->len > 0 ? (const uint8_t*)b + sizeof(df_bytes) : NULL, b->len);
}

void df_bytes_release(const df_bytes* b)
{
	df_shared_release(b != NULL ? &b->shared : NULL);
}

/* ---- Decoded pictures ---------------------------------------------------------------------------------------- */

df_image* df_image_create(dd_pixel_format format, int32_t width, int32_t height)
{
	if (width <= 0 || height <= 0)
	{
		return NULL;
	}
	size_t stride = 0;
	size_t pixels = 0;
	if (!dd_image_layout(format, width, height, &stride, &pixels))
	{
		return NULL;
	}
	size_t header = 0;
	size_t size = 0;
	if (!dd_align_size(sizeof(df_image), 16, &header) || !dd_add_size(header, pixels, &size))
	{
		return NULL;
	}
	df_image* image = (df_image*)df_shared_alloc(size, DF_SHARED_IMAGE, NULL);
	if (image == NULL)
	{
		return NULL;
	}
	image->pixels.pixels = (uint8_t*)image + header;
	image->pixels.stride = (ptrdiff_t)stride;
	image->pixels.width = width;
	image->pixels.height = height;
	image->pixels.format = format;
	image->pixels.chroma = NULL;
	image->pixels.chroma_stride = 0;
	if (format == DD_PIXEL_NV12 || format == DD_PIXEL_P010)
	{
		image->pixels.chroma = image->pixels.pixels + stride * (size_t)height;
		image->pixels.chroma_stride = (ptrdiff_t)stride;
	}
	image->orientation = DD_ORIENTATION_TOP_LEFT;
	image->matrix = DD_YUV_DEFAULT;
	image->siting = DD_CHROMA_CENTRE;
	return image;
}

static void release_video_surface(df_shared* shared)
{
	pf_video_surface_destroy(((df_image*)shared)->video);
}

df_image* df_image_from_video(pf_video_surface* video, int32_t width, int32_t height)
{
	if (video == NULL)
	{
		return NULL;
	}
	df_image* image = (df_image*)df_shared_alloc(sizeof(df_image), DF_SHARED_IMAGE, release_video_surface);
	if (image == NULL)
	{
		pf_video_surface_destroy(video);
		return NULL;
	}
	image->video = video;
	image->pixels.width = width;
	image->pixels.height = height;
	image->pixels.format = DD_PIXEL_BGRX8;
	image->orientation = DD_ORIENTATION_TOP_LEFT;
	return image;
}

df_image* df_image_copy(dd_image_view view)
{
	df_image* image = df_image_create(view.format, view.width, view.height);
	if (image == NULL)
	{
		return NULL;
	}
	const size_t row = (size_t)view.width * dd_pixel_bytes(view.format);
	for (int32_t y = 0; y < view.height; ++y)
	{
		memcpy(image->pixels.pixels + (size_t)y * (size_t)image->pixels.stride,
		       view.pixels + (ptrdiff_t)y * view.stride, row);
	}
	if (view.format == DD_PIXEL_NV12 || view.format == DD_PIXEL_P010)
	{
		const uint8_t* chroma = view.chroma != NULL ? view.chroma : view.pixels + view.stride * view.height;
		const ptrdiff_t chroma_stride = view.chroma != NULL ? view.chroma_stride : view.stride;
		const int32_t rows = (view.height + 1) / 2;
		const size_t chroma_row = view.format == DD_PIXEL_NV12 ? (size_t)((view.width + 1) / 2) * 2
		                                                       : (size_t)((view.width + 1) / 2) * 4;
		for (int32_t y = 0; y < rows; ++y)
		{
			memcpy(image->pixels.chroma + (size_t)y * (size_t)image->pixels.chroma_stride,
			       chroma + (ptrdiff_t)y * chroma_stride, chroma_row);
		}
	}
	image->orientation = view.orientation;
	image->limited_range = view.limited_range;
	image->matrix = view.matrix;
	image->siting = view.siting;
	return image;
}

dd_image_view df_image_view(const df_image* image)
{
	dd_image_view v;
	memset(&v, 0, sizeof v);
	if (image == NULL)
	{
		return v;
	}
	LD_CHECK(image->shared.kind == DF_SHARED_IMAGE);
	if (image->video != NULL)
	{
		const dd_image_view* read = pf_video_surface_read(image->video);
		if (read == NULL)
		{
			return v;
		}
		v = *read;
	}
	else
	{
		v = dd_image_slice_view(image->pixels);
	}
	v.orientation = image->orientation;
	v.limited_range = image->limited_range;
	v.matrix = image->matrix;
	v.siting = image->siting;
	return v;
}

const df_image* df_image_retain(const df_image* image)
{
	(void)df_shared_retain(image != NULL ? &image->shared : NULL);
	return image;
}

void df_image_release(const df_image* image)
{
	df_shared_release(image != NULL ? &image->shared : NULL);
}

/* ---- Cancellation by generation ------------------------------------------------------------------------------ */

uint32_t df_cancel_begin(df_cancel* c)
{
	/* sys_atomic_add_u32 answers the generation before the add. */
	return sys_atomic_add_u32(&c->generation, 1) + 1u;
}

uint32_t df_cancel_current(const df_cancel* c)
{
	return c != NULL ? sys_atomic_load_u32(&c->generation) : 0u;
}

bool df_cancelled(const df_cancel* c, uint32_t generation)
{
	return c != NULL && df_cancel_current(c) != generation;
}

/* ---- The log ------------------------------------------------------------------------------------------------- */

void df_log(dd_string context, dd_string message)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_MESSAGE, context, message);
	}
}

void df_log_once(dd_string context, dd_string message)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_ONCE, context, message);
	}
}

/* ---- Small numeric helpers ----------------------------------------------------------------------------------- */

int64_t df_mul_div(int64_t value, int64_t numerator, int64_t denominator)
{
	if (denominator == 0)
	{
		return 0;
	}
	const double r = (double)value * (double)numerator / (double)denominator;
	return (int64_t)(r < 0.0 ? r - 0.5 : r + 0.5);
}

uint64_t df_now_ms(void)
{
	return sys_monotonic_ns() / UINT64_C(1000000);
}

uint8_t df_path_separator(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS ? (uint8_t)'\\' : (uint8_t)'/';
}

dd_string df_path_combine(dd_string folder, dd_string name, dd_slice_u8 out)
{
	const bool ends_in_separator = folder.len != 0 &&
	                               (folder.p[folder.len - 1] == '\\' || folder.p[folder.len - 1] == '/');
	const size_t separator = folder.len != 0 && !ends_in_separator ? 1u : 0u;
	if (out.p == NULL || name.len == 0 || folder.len + separator + name.len >= out.len)
	{
		if (out.p != NULL && out.len != 0)
		{
			out.p[0] = 0;
		}
		return dd_string_make(NULL, 0);
	}
	size_t at = 0;
	if (folder.len != 0)
	{
		memcpy(out.p, folder.p, folder.len);
		at = folder.len;
	}
	if (separator != 0)
	{
		out.p[at++] = df_path_separator();
	}
	memcpy(out.p + at, name.p, name.len);
	at += name.len;
	out.p[at] = 0;
	return dd_string_make(out.p, at);
}

dd_string df_path_copy(dd_slice_u8 out, dd_string path)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (path.len >= out.len)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	if (path.len > 0)
	{
		memmove(out.p, path.p, path.len);
	}
	out.p[path.len] = 0;
	return dd_string_make(out.p, path.len);
}

dd_string df_path_append(dd_slice_u8 out, dd_string text)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const dd_string have = df_text_of(dd_slice_u8_view(out));
	if (have.len >= out.len || text.len >= out.len - have.len)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	if (text.len > 0)
	{
		memmove(out.p + have.len, text.p, text.len);
	}
	out.p[have.len + text.len] = 0;
	return dd_string_make(out.p, have.len + text.len);
}

dd_string df_path_stem(dd_string path)
{
	const dd_string name = sys_path_file_name(path);
	size_t dot = name.len;
	while (dot > 0 && name.p[dot - 1] != '.')
	{
		--dot;
	}
	if (dot <= 1)
	{
		return name;
	}
	return dd_string_make(name.p, dot - 1);
}

/* The kind of what path reaches, a final link followed; false for a missing path or a dangling link. */
static bool path_kind_followed(dd_string path, sys_kind* kind)
{
	sys_file_info info;
	if (path.len == 0 || sys_path_info(path, &info, NULL) != DD_OK)
	{
		return false;
	}
	if (info.kind == SYS_KIND_LINK)
	{
		uint8_t buf[DF_PATH_CAP];
		dd_string target = dd_string_make(NULL, 0);
		if (sys_path_canonical(path, dd_slice_of(buf, sizeof buf), &target, NULL) != DD_OK ||
		    sys_path_info(target, &info, NULL) != DD_OK)
		{
			return false;
		}
	}
	*kind = info.kind;
	return true;
}

bool df_path_is_folder(dd_string path)
{
	sys_kind kind = SYS_KIND_OTHER;
	return path_kind_followed(path, &kind) && kind == SYS_KIND_DIRECTORY;
}

bool df_path_is_file(dd_string path)
{
	sys_kind kind = SYS_KIND_OTHER;
	return path_kind_followed(path, &kind) && kind == SYS_KIND_FILE;
}

dd_string df_probe_data_file(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	dd_string folder = df_string_empty();
	if (sys_folder_path(SYS_FOLDER_EXECUTABLE, dd_slice_of(folder_buf, sizeof folder_buf), &folder, NULL) == DD_OK)
	{
		const dd_string beside = df_path_combine(folder, name, out);
		if (beside.len != 0 && df_path_is_file(beside))
		{
			return beside;
		}
	}
	if (pf_app_data_folder(dd_slice_of(folder_buf, sizeof folder_buf), &folder) == DD_OK && folder.len != 0)
	{
		return df_path_combine(folder, name, out);
	}
	if (out.p != NULL && out.len != 0)
	{
		out.p[0] = 0;
	}
	return df_string_empty();
}
