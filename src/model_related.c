// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Bounded nearest-match collector implementation for related-item searches.

#include "model_related.h"

#include "libdesktop/text/compare.h"

static bool entry_closer(const df_bounded_best_entry* l, const df_bounded_best_entry* r)
{
	if (l->distance != r->distance)
	{
		return l->distance < r->distance;
	}
	return txt_icmp(l->path, r->path) < 0;
}

static int32_t cmp_entry_closer(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_bounded_best_entry* l = (const df_bounded_best_entry*)a;
	const df_bounded_best_entry* r = (const df_bounded_best_entry*)b;
	if (l->distance != r->distance)
	{
		return l->distance < r->distance ? -1 : 1;
	}
	return txt_icmp(l->path, r->path);
}

/* Max-heap ordered by entry_closer so the root (index 0) is the worst entry held. */
static void heap_sift_up(df_bounded_best_entry* items, size_t idx)
{
	while (idx > 0)
	{
		const size_t parent = (idx - 1) / 2;
		if (!entry_closer(&items[parent], &items[idx]))
		{
			break;
		}
		const df_bounded_best_entry tmp = items[parent];
		items[parent] = items[idx];
		items[idx] = tmp;
		idx = parent;
	}
}

static void heap_sift_down(df_bounded_best_entry* items, size_t count, size_t idx)
{
	while (true)
	{
		const size_t left = idx * 2 + 1;
		if (left >= count)
		{
			break;
		}
		size_t worst = left;
		const size_t right = left + 1;
		if (right < count && entry_closer(&items[left], &items[right]))
		{
			worst = right;
		}
		if (!entry_closer(&items[idx], &items[worst]))
		{
			break;
		}
		const df_bounded_best_entry tmp = items[idx];
		items[idx] = items[worst];
		items[worst] = tmp;
		idx = worst;
	}
}

void df_bounded_best_init(df_bounded_best* self)
{
	df_array_init(&self->heap, sizeof(df_bounded_best_entry));
	self->limit = DF_RELATED_AXIS_LIMIT;
}

void df_bounded_best_free(df_bounded_best* self)
{
	df_array_free(&self->heap);
}

void df_bounded_best_set_limit(df_bounded_best* self, size_t limit)
{
	self->limit = limit;
}

dd_status df_bounded_best_offer(df_bounded_best* self, int64_t distance, dd_string path, uint64_t value)
{
	if (self->limit == 0)
	{
		return DD_OK;
	}

	const df_bounded_best_entry e = {distance, df_intern(path), value};

	if (self->heap.count < self->limit)
	{
		df_bounded_best_entry* slot = (df_bounded_best_entry*)df_array_push(&self->heap);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = e;
		heap_sift_up((df_bounded_best_entry*)self->heap.p, self->heap.count - 1);
		return DD_OK;
	}

	df_bounded_best_entry* items = (df_bounded_best_entry*)self->heap.p;
	if (!entry_closer(&e, &items[0]))
	{
		return DD_OK;
	}

	items[0] = e;
	heap_sift_down(items, self->heap.count, 0);
	return DD_OK;
}

dd_status df_bounded_best_take(df_bounded_best* self, df_array* out)
{
	df_array_clear(out);
	if (self->heap.count == 0)
	{
		return DD_OK;
	}

	const dd_status st = df_array_sort(&self->heap, cmp_entry_closer, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	const dd_status copy_st = df_array_copy(out, &self->heap);
	if (copy_st != DD_OK)
	{
		return copy_st;
	}

	df_array_clear(&self->heap);
	return DD_OK;
}

void df_related_collector_init(df_related_collector* self)
{
	for (size_t i = 0; i < DF_RELATED_AXIS_COUNT; ++i)
	{
		df_bounded_best_init(&self->axes[i]);
	}
}

void df_related_collector_free(df_related_collector* self)
{
	for (size_t i = 0; i < DF_RELATED_AXIS_COUNT; ++i)
	{
		df_bounded_best_free(&self->axes[i]);
	}
}

void df_related_collector_set_limit(df_related_collector* self, size_t limit)
{
	for (size_t i = 0; i < DF_RELATED_AXIS_COUNT; ++i)
	{
		df_bounded_best_set_limit(&self->axes[i], limit);
	}
}

dd_status df_related_collector_offer(df_related_collector* self, df_related_match match, dd_string path, uint64_t value)
{
	LD_CHECK((size_t)match.axis < DF_RELATED_AXIS_COUNT);
	return df_bounded_best_offer(&self->axes[match.axis], match.distance, path, value);
}

size_t df_related_collector_size(const df_related_collector* self)
{
	size_t result = 0;
	for (size_t i = 0; i < DF_RELATED_AXIS_COUNT; ++i)
	{
		result += df_bounded_best_size(&self->axes[i]);
	}
	return result;
}

size_t df_related_collector_axis_size(const df_related_collector* self, df_related_axis axis)
{
	LD_CHECK((size_t)axis < DF_RELATED_AXIS_COUNT);
	return df_bounded_best_size(&self->axes[axis]);
}

dd_status df_related_collector_drain(df_related_collector* self, df_related_drain_fn* fn, void* ctx)
{
	df_array taken;
	df_array_init(&taken, sizeof(df_bounded_best_entry));

	for (size_t i = 0; i < DF_RELATED_AXIS_COUNT; ++i)
	{
		const dd_status st = df_bounded_best_take(&self->axes[i], &taken);
		if (st != DD_OK)
		{
			df_array_free(&taken);
			return st;
		}
		for (size_t j = 0; j < taken.count; ++j)
		{
			const df_bounded_best_entry* e = (const df_bounded_best_entry*)df_array_at(&taken, j);
			fn(ctx, e->path, e->value);
		}
	}

	df_array_free(&taken);
	return DD_OK;
}
