// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a test leaked, and where it was allocated: an allocator in front of the test's tally that keeps each
// live allocation's stack, for a run with DF_TEST_LEAKS set (test_runner.c).

#include "test_runner.h"

#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/sync.h"

#include <stdio.h>
#include <string.h>

enum
{
	LEAK_FRAMES = 20,
	LEAK_SHOWN_FRAMES = 12,
	LEAK_SHOWN_GROUPS = 8
};

typedef struct leak_entry
{
	void* p; /* null: empty; leak_tomb: freed */
	size_t size;
	uint32_t frame_count;
	void* frames[LEAK_FRAMES];
} leak_entry;

typedef struct leak_tracer
{
	dd_allocator alloc;
	const dd_allocator* inner;
	sys_mutex lock;
	leak_entry* entries; /* the system heap's: what the tracer keeps is not the test's to count */
	size_t cap;          /* a power of two */
	size_t used;         /* live entries and tombstones */
} leak_tracer;

static leak_tracer g_tracer;
static char leak_tomb_byte;
static void* const leak_tomb = &leak_tomb_byte;

static size_t slot_of(const void* p, size_t cap)
{
	uint64_t h = (uint64_t)(uintptr_t)p;
	h ^= h >> 33;
	h *= UINT64_C(0xff51afd7ed558ccd);
	h ^= h >> 33;
	return (size_t)h & (cap - 1);
}

static bool grow(leak_tracer* t)
{
	const size_t cap = t->cap == 0 ? 4096 : t->cap * 2;
	const dd_allocator* heap = sys_heap_allocator();
	leak_entry* entries = (leak_entry*)dd_alloc(heap, cap * sizeof *entries);
	if (entries == NULL)
	{
		return false;
	}
	memset(entries, 0, cap * sizeof *entries);
	for (size_t i = 0; i < t->cap; ++i)
	{
		const leak_entry* e = &t->entries[i];
		if (e->p != NULL && e->p != leak_tomb)
		{
			size_t s = slot_of(e->p, cap);
			while (entries[s].p != NULL)
			{
				s = (s + 1) & (cap - 1);
			}
			entries[s] = *e;
		}
	}
	if (t->entries != NULL)
	{
		dd_free(heap, t->entries, t->cap * sizeof *t->entries);
	}
	t->entries = entries;
	t->cap = cap;
	t->used = 0;
	for (size_t i = 0; i < cap; ++i)
	{
		t->used += entries[i].p != NULL ? 1u : 0u;
	}
	return true;
}

static void* traced_alloc(void* ctx, size_t size)
{
	leak_tracer* t = (leak_tracer*)ctx;
	void* p = t->inner->alloc(t->inner->ctx, size);
	if (p == NULL)
	{
		return NULL;
	}
	void* frames[LEAK_FRAMES];
	const size_t n = df_test_platform_capture_stack(frames, LEAK_FRAMES);
	sys_mutex_lock_exclusive(&t->lock);
	if ((t->used + 1) * 2 > t->cap && !grow(t))
	{
		sys_mutex_unlock_exclusive(&t->lock);
		return p;
	}
	size_t s = slot_of(p, t->cap);
	while (t->entries[s].p != NULL && t->entries[s].p != leak_tomb)
	{
		s = (s + 1) & (t->cap - 1);
	}
	if (t->entries[s].p == NULL)
	{
		t->used += 1;
	}
	leak_entry* e = &t->entries[s];
	e->p = p;
	e->size = size;
	e->frame_count = (uint32_t)n;
	memcpy(e->frames, frames, n * sizeof frames[0]);
	sys_mutex_unlock_exclusive(&t->lock);
	return p;
}

static void traced_free(void* ctx, void* p, size_t size)
{
	leak_tracer* t = (leak_tracer*)ctx;
	if (p == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&t->lock);
	if (t->cap != 0)
	{
		size_t s = slot_of(p, t->cap);
		while (t->entries[s].p != NULL)
		{
			if (t->entries[s].p == p)
			{
				t->entries[s].p = leak_tomb;
				break;
			}
			s = (s + 1) & (t->cap - 1);
		}
	}
	sys_mutex_unlock_exclusive(&t->lock);
	t->inner->free(t->inner->ctx, p, size);
}

const dd_allocator* df_test_leaks_begin(const dd_allocator* inner)
{
	memset(&g_tracer, 0, sizeof g_tracer);
	g_tracer.inner = inner;
	g_tracer.alloc.alloc = traced_alloc;
	g_tracer.alloc.free = traced_free;
	g_tracer.alloc.ctx = &g_tracer;
	return &g_tracer.alloc;
}

static bool same_stack(const leak_entry* a, const leak_entry* b)
{
	return a->frame_count == b->frame_count && memcmp(a->frames, b->frames, a->frame_count * sizeof a->frames[0]) == 0;
}

void df_test_leaks_end(void)
{
	leak_tracer* t = &g_tracer;
	size_t shown = 0;
	for (size_t i = 0; i < t->cap && shown < LEAK_SHOWN_GROUPS; ++i)
	{
		const leak_entry* e = &t->entries[i];
		if (e->p == NULL || e->p == leak_tomb)
		{
			continue;
		}
		bool earlier = false;
		for (size_t j = 0; j < i && !earlier; ++j)
		{
			earlier = t->entries[j].p != NULL && t->entries[j].p != leak_tomb && same_stack(&t->entries[j], e);
		}
		if (earlier)
		{
			continue;
		}
		size_t count = 0;
		size_t bytes = 0;
		for (size_t j = i; j < t->cap; ++j)
		{
			if (t->entries[j].p != NULL && t->entries[j].p != leak_tomb && same_stack(&t->entries[j], e))
			{
				count += 1;
				bytes += t->entries[j].size;
			}
		}
		(void)fprintf(stderr, "leak: %zu allocation(s), %zu bytes, allocated\n", count, bytes);
		const uint32_t frames = e->frame_count < LEAK_SHOWN_FRAMES ? e->frame_count : LEAK_SHOWN_FRAMES;
		for (uint32_t f = 0; f < frames; ++f)
		{
			dd_test_crash_print_frame(e->frames[f]);
		}
		shown += 1;
	}
	(void)fflush(stderr);
	if (t->entries != NULL)
	{
		dd_free(sys_heap_allocator(), t->entries, t->cap * sizeof *t->entries);
	}
	t->entries = NULL;
	t->cap = 0;
	t->used = 0;
}
