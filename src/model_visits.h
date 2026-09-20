// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: docs/locations.md#visits -- derives visit nodes from a result set. A visit is a run of items
// close together in space whose gaps in time are all short, which is the shape of a trip. The
// input is an array of detached samples taken on the UI thread and the output is an immutable df_shared
// timeline block, so the whole computation runs on a worker and owns nothing the UI owns.

#ifndef DF_MODEL_VISITS_H
#define DF_MODEL_VISITS_H

#include "df_base.h"
#include "model_location.h"
#include "model_search.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_location_cache;

/* docs/locations.md#visits: clusters merge when their centres are this close and the bucket grid
   is finer, so a place that straddles a bucket boundary still forms one cluster. */
static const double DF_VISIT_CLUSTER_MERGE_KM = 25.0;
static const double DF_VISIT_BUCKET_DEGREES = 0.25;

/* docs/locations.md#visits: ranks candidates by tuned constants, recorded next to the implementation
   rather than exposed as settings. Separation dominates because a run standing alone in time is what
   a user remembers as a trip; rarity dominates because somewhere they rarely go is the interesting answer. */
static const double DF_VISIT_MIN_NODE_SHARE = 0.01;
static const double DF_VISIT_PUBLISH_COVERAGE = 0.40;
static const double DF_VISIT_ERA_MONTH_OCCUPANCY = 0.25;
static const double DF_VISIT_ERA_COLLECTION_SHARE = 0.15;
static const double DF_VISIT_WEIGHT_ITEMS = 1.0;
static const double DF_VISIT_WEIGHT_SPAN = 0.5;
static const double DF_VISIT_WEIGHT_DENSITY = 0.3;
static const double DF_VISIT_WEIGHT_SEPARATION = 0.8;
static const double DF_VISIT_WEIGHT_RARITY = 1.2;

enum
{
	/* docs/locations.md#visits splits each cluster at gaps longer than G = clamp(3 x median gap, 14 days, 180 days). */
	DF_VISIT_GAP_MIN_DAYS = 14,
	DF_VISIT_GAP_MAX_DAYS = 180,
	/* docs/locations.md#visits: ten nodes maximum. The strip is a starting point, not a summary of a life. */
	DF_VISIT_MAX_NODES = 10,
	DF_VISIT_MIN_NODE_ITEMS = 5,
	/* docs/locations.md#visits: a decade of photos from where the user lives is not a trip. */
	DF_VISIT_ERA_MIN_SPAN_DAYS = 548,
	/* A globally scattered collection could otherwise produce a cluster per item. The cap bounds the
	   merge pass, which is quadratic in cluster count. */
	DF_VISIT_MAX_CLUSTERS = 512,
	DF_VISIT_MAX_PLACES = 8
};

/* One result item, copied out of UI-owned state so a worker never reads a listing item. */
typedef struct df_visit_sample
{
	uint32_t days;
	df_gps coordinate;
	dd_string place;   /* interned */
	dd_string state;   /* interned */
	dd_string country; /* interned */
} df_visit_sample;

typedef enum df_visit_kind
{
	DF_VISIT_KIND_VISIT = 0,
	DF_VISIT_KIND_ERA = 1
} df_visit_kind;

typedef struct df_visit_node
{
	char name[DF_NAME_CAP];
	int64_t first; /* sys time: 100 ns intervals since 1601-01-01 */
	int64_t last;  /* sys time: 100 ns intervals since 1601-01-01 */
	uint32_t count;
	uint32_t active_days;
	double radius_km;
	df_gps centre;
	bool named;
	df_visit_kind kind;
	double score;
	int32_t cluster;
} df_visit_node;

/* docs/locations.md#the-places-row: one place inside the result set, keyed exactly as the location grouping
   keys it. A chip states a count and then runs a search, so the two have to be the same
   question asked twice -- which rules out a radius, because a circle drawn around one place
   contains whatever else happens to lie inside it. */
typedef struct df_visit_place_tally
{
	char name[DF_NAME_CAP];
	/* The level-scoped terms that reproduce exactly the items counted here. */
	dd_string place;   /* interned */
	dd_string state;   /* interned */
	dd_string country; /* interned */
	uint32_t count;
} df_visit_place_tally;

/* Immutable visit derivation result published as a df_shared block to the UI thread. */
typedef struct df_visit_timeline
{
	df_shared shared; /* kind DF_SHARED_VISIT_TIMELINE */
	df_array nodes;   /* df_visit_node */
	df_array places;  /* df_visit_place_tally */

	uint32_t sample_count;
	uint32_t located_count;
	uint32_t undated_count;
	uint32_t unlocated_count;

	/* docs/locations.md#visits: false means show nothing at all, which is the honest answer for
	   a result set whose items do not form trips. */
	bool publish;
} df_visit_timeline;

/* Retains t (or passes NULL through). Any thread. */
const df_visit_timeline* df_visit_timeline_retain(const df_visit_timeline* t);

/* Releases t (NULL is ignored). Last release frees the block and its arrays. Any thread. */
void df_visit_timeline_release(const df_visit_timeline* t);

typedef struct df_visit_work_counters
{
	uint64_t place_predicate_unions;
} df_visit_work_counters;

typedef struct df_visit_request
{
	df_array samples; /* df_visit_sample */
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_visit_work_counters* counters;
	/* docs/locations.md#visits: an era is revealed only when the query names its place. */
	char intent_place[DF_NAME_CAP];
} df_visit_request;

/* Initializes an empty request. Writes request. Any thread. */
void df_visit_request_init(df_visit_request* request, const df_cancel* cancel, uint32_t cancel_gen);

/* Frees samples owned by request. Writes request. Any thread. */
void df_visit_request_free(df_visit_request* request);

/* docs/locations.md#visits: cluster, segment, score, then select. Runs on the location worker.
   Reads request and locations. Returns a retained df_visit_timeline (refs 1) or NULL on allocation failure.
   Caller must release with df_visit_timeline_release. */
const df_visit_timeline* df_compute_visits(const df_visit_request* request, struct df_location_cache* locations);

/* docs/locations.md#visits: the coarsest label that still says which visit this is -- `Jun 2019`,
   `2019`, `2000-2010`. Writes into out and returns a view of out. Any thread. */
dd_string df_visit_node_dates(const df_visit_node* node, dd_slice_u8 out);

/* docs/locations.md#visits: the query a node runs. Location and date terms are replaced rather
   than added to, so clicking a second node moves the view instead of intersecting two trips,
   and the result reproduces exactly the items the node counted. Reads current and node. Any thread. */
df_search df_visit_node_search(const df_search* current, const df_visit_node* node);

/* docs/locations.md#the-places-row: the query a breakdown place runs -- the level-scoped place terms it was
   counted by, with the current date scope left alone. Reads current and place. Any thread. */
df_search df_visit_place_search(const df_search* current, const df_visit_place_tally* place);

/* The place named in full, for the bubble the short chip label cannot carry. Writes into out and returns
   a view of out. Any thread. */
dd_string df_visit_place_detail(const df_visit_place_tally* place, dd_slice_u8 out);

/* docs/locations.md#visits: a latched node is the one the current query already reproduces. Reads current
   and node. Any thread. */
bool df_is_visit_node_selected(const df_search* current, const df_visit_node* node);

#ifdef __cplusplus
}
#endif

#endif
