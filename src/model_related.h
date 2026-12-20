// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Bounded nearest-match collection for related-item searches. Holds only the closest
// matches on each relation axis so a related search answers with a useful, bounded set. Also says
// what On this day finds - an item's day and month in every year - and what Options leaves out of it.

#ifndef DF_MODEL_RELATED_H
#define DF_MODEL_RELATED_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_search;

/* Relation kinds a related search reports. This order is both the priority used when an item
   qualifies on more than one axis and the order the groups are presented in. */
typedef enum df_related_axis
{
	DF_RELATED_AXIS_DUPLICATE = 0,
	/* The same film in another file - another release, or one copy in two folders - by its title and year. */
	DF_RELATED_AXIS_FILM,
	DF_RELATED_AXIS_ALBUM,
	DF_RELATED_AXIS_SERIES,
	DF_RELATED_AXIS_TIME,
	/* docs/product.md#related-items: taken on the same day and month in another year, by capture date, less what
	   Options leaves out of On this day. */
	DF_RELATED_AXIS_ON_THIS_DAY,
	DF_RELATED_AXIS_LOCATION
} df_related_axis;

enum
{
	DF_RELATED_AXIS_COUNT = 7,
	DF_RELATED_AXIS_LIMIT = 64
};

static const int64_t DF_RELATED_TIME_WINDOW_SECONDS = 24 * 60 * 60;
static const double DF_RELATED_LOCATION_WINDOW_KM = 25.0;

typedef struct df_related_match
{
	df_related_axis axis;
	/* Distance from the item the search started at, in units chosen by the axis. Lower is closer. */
	int64_t distance;
} df_related_match;

/* docs/product.md#selection-and-viewing: what Options leaves out of On this day - folders, each with every folder
   in it, and people by name. Published as an immutable df_shared block so a search on any thread reads one
   consistent set. */
typedef struct df_on_this_day_exclusions
{
	df_shared shared;       /* kind DF_SHARED_ON_THIS_DAY_EXCLUSIONS */
	dd_view_string folders; /* interned strings stored in the block */
	dd_view_string people;  /* interned strings stored in the block */
} df_on_this_day_exclusions;

static inline bool df_on_this_day_exclusions_empty(const df_on_this_day_exclusions* ex)
{
	return ex == NULL || (ex->folders.len == 0 && ex->people.len == 0);
}

/* Implemented in model_search.c. Caller must release returned block with df_shared_release. */
const df_on_this_day_exclusions* df_current_on_this_day_exclusions(void);
void df_set_on_this_day_exclusions(dd_view_string folders, dd_view_string people);
dd_status df_on_this_day_search(int32_t month, int32_t day, const df_on_this_day_exclusions* exclusions,
                                struct df_search* out);

/* Keeps the lowest-distance payloads offered to it, dropping the worst once full. Ties break on
   path so the surviving set never depends on the order the index happened to be walked in. */
typedef struct df_bounded_best_entry
{
	int64_t distance;
	dd_string path; /* interned */
	uint64_t value;
} df_bounded_best_entry;

typedef struct df_bounded_best
{
	df_array heap; /* df_bounded_best_entry */
	size_t limit;
} df_bounded_best;

void df_bounded_best_init(df_bounded_best* self);
void df_bounded_best_free(df_bounded_best* self);
void df_bounded_best_set_limit(df_bounded_best* self, size_t limit);

static inline size_t df_bounded_best_size(const df_bounded_best* self)
{
	return self->heap.count;
}

static inline bool df_bounded_best_empty(const df_bounded_best* self)
{
	return self->heap.count == 0;
}

dd_status df_bounded_best_offer(df_bounded_best* self, int64_t distance, dd_string path, uint64_t value);

/* Sorts entries closest-first into out (df_array of df_bounded_best_entry) and leaves self empty. */
dd_status df_bounded_best_take(df_bounded_best* self, df_array* out);

typedef struct df_related_collector
{
	df_bounded_best axes[DF_RELATED_AXIS_COUNT];
} df_related_collector;

typedef void df_related_drain_fn(void* ctx, dd_string path, uint64_t value);

void df_related_collector_init(df_related_collector* self);
void df_related_collector_free(df_related_collector* self);
void df_related_collector_set_limit(df_related_collector* self, size_t limit);
dd_status df_related_collector_offer(df_related_collector* self, df_related_match match, dd_string path,
                                     uint64_t value);
size_t df_related_collector_size(const df_related_collector* self);
size_t df_related_collector_axis_size(const df_related_collector* self, df_related_axis axis);

/* Axis order, then closest first inside each axis. Leaves collector empty. */
dd_status df_related_collector_drain(df_related_collector* self, df_related_drain_fn* fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
