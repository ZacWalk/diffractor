// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the Explore view shows of the collection: every dated item as a timeline of days,
// weeks, months and years, the older years before those the collection lives in folded into one row;
// the trips in it, runs of days spent away from home; the dates of its calendar that come back year
// after year; and the places it was taken at, clustered for the globe at the scale it is seen at.
// Built off the UI thread from a detached copy of the index and published whole as an immutable df_shared
// block. The searches the timeline's parts open are made here too, from the same predicates that counted
// them, so what a part says it holds and what clicking it lists are one question asked twice. A place
// on the globe opens as any map area does, as a place and a radius covering it. Scoped to a person -
// their years - the timeline counts the items they are confirmed or named in, beside those face search
// only suggests them in, with the collection's own trips they were on, a face for each year and the
// people most often with them. Also the naming and search of a map area, which the sidebar globe shares.

#ifndef DF_MODEL_EXPLORE_H
#define DF_MODEL_EXPLORE_H

#include "df_base.h"
#include "libdesktop/text/date.h"
#include "model_faces.h"
#include "model_location.h"
#include "model_search.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_file;
struct df_location_cache;

static const uint32_t DF_EXPLORE_NO_PLACE = UINT32_MAX;

enum
{
	/* How many people a person's years names as most often with them. */
	DF_EXPLORE_MAX_COMPANIONS = 5,
	/* Trips need this many items at least, so a stray photo carried across a border is not a journey. */
	DF_EXPLORE_TRIP_MIN_ITEMS = 3,
	/* Days with nothing located may separate the days of one trip; any more and it is two. */
	DF_EXPLORE_TRIP_MAX_GAP_DAYS = 4,
	DF_EXPLORE_MAX_PLACES_PER_YEAR = 4,
	DF_EXPLORE_MAX_CLUSTER_LEVEL = 24,
	/* The calendar's columns: 1 January = 0, 29 February = 59, 31 December = 365. */
	DF_EXPLORE_CALENDAR_COLUMNS = 366
};

/* Home is where most days were spent in the years around: a share this large of them is home as well,
   so a life lived either side of a border is not one trip after another. */
static const double DF_EXPLORE_HOME_SHARE = 0.25;
/* Places on the globe, gathered into cells about this many pixels across at the scale the globe is seen at. */
static const double DF_EXPLORE_CLUSTER_PX = 64.0;

/* What a timeline bar counts an item as. */
typedef enum df_explore_kind
{
	DF_EXPLORE_KIND_PHOTO = 0,
	DF_EXPLORE_KIND_VIDEO = 1,
	DF_EXPLORE_KIND_OTHER = 2
} df_explore_kind;

typedef struct df_explore_counts
{
	uint32_t photos;
	uint32_t videos;
	uint32_t other;
} df_explore_counts;

static inline uint32_t df_explore_counts_total(const df_explore_counts* c)
{
	return c->photos + c->videos + c->other;
}

static inline bool df_explore_counts_is_empty(const df_explore_counts* c)
{
	return df_explore_counts_total(c) == 0;
}

static inline void df_explore_counts_add(df_explore_counts* c, df_explore_kind kind, uint32_t n)
{
	if (kind == DF_EXPLORE_KIND_PHOTO)
	{
		c->photos += n;
	}
	else if (kind == DF_EXPLORE_KIND_VIDEO)
	{
		c->videos += n;
	}
	else
	{
		c->other += n;
	}
}

static inline void df_explore_counts_add_counts(df_explore_counts* c, const df_explore_counts* other)
{
	c->photos += other->photos;
	c->videos += other->videos;
	c->other += other->other;
}

static inline bool df_explore_counts_eq(const df_explore_counts* a, const df_explore_counts* b)
{
	return a->photos == b->photos && a->videos == b->videos && a->other == b->other;
}

/* The picture that stands for a span of the timeline or a place on the globe: the best its items offer,
   by the rule the sidebar calendar chooses its months' pictures by, so the two show one picture for a month. */
typedef struct df_explore_representative
{
	dd_string path; /* interned */
	uint8_t rank;
} df_explore_representative;

/* Considers candidate with candidate_rank for self. Writes self. Any thread. */
void df_explore_representative_consider(df_explore_representative* self, dd_string candidate, uint8_t candidate_rank);

/* What an item is to the person a person's years are of: theirs - confirmed or named in the file, as
   `person:"Anna"!` lists it - only suggested as them, as `person:"Anna"` lists it besides, or neither.
   With nobody to scope Explore to, every item is theirs. */
typedef enum df_explore_scope
{
	DF_EXPLORE_SCOPE_THEIRS = 0,
	DF_EXPLORE_SCOPE_SUGGESTED = 1,
	DF_EXPLORE_SCOPE_OTHER = 2
} df_explore_scope;

/* One collection item, copied out of the index on a worker, so nothing built from it reaches back. */
typedef struct df_explore_sample
{
	/* The local day it was taken, by the key a date search's `original` target compares, in days since
	   1601 - a Monday, which is what makes a week a run of days starting at a multiple of seven. */
	uint32_t day;
	df_explore_kind kind;
	/* How well it stands for a span: df_thumbnail_representative_rank. */
	uint8_t rank;
	df_gps coordinate;
	/* The place, state and country the file names, before the gazetteer fills what it leaves out. */
	dd_string place;   /* interned */
	dd_string state;   /* interned */
	dd_string country; /* interned */
	dd_string path;    /* interned */
	df_explore_scope scope;
} df_explore_sample;

/* Fills *out from file and path. Returns false if file is NULL or has no ft. Any thread. */
bool df_explore_sample_of(const struct df_index_file* file, dd_string path, df_explore_sample* out);

/* A place a trip or a year is labelled with, as the location search compares it: a country, or a state
   together with its country, which keeps it from meaning a state of that name somewhere else. */
typedef struct df_explore_place
{
	char name[DF_NAME_CAP];
	df_location_level level;
	dd_string state;   /* interned */
	dd_string country; /* interned */
} df_explore_place;

/* Whether a and b name the same level, state and country (case-insensitively). Reads a and b. Any thread. */
bool df_explore_place_same(const df_explore_place* a, const df_explore_place* b);

/* A run of days spent in one place away from home: a country abroad, or another state of home's country. */
typedef struct df_explore_trip
{
	df_explore_place place;
	uint32_t first_day;
	uint32_t last_day;
	/* How many items the trip's search lists: those taken in its days that are of its place - for a person's
	   years, those of them that are theirs. */
	uint32_t count;
	df_gps centre;
	df_explore_representative representative;
} df_explore_trip;

/* A place away from home and a year it was visited in: `Croatia 2026`. */
typedef struct df_explore_year_place
{
	int32_t year;
	df_explore_place place;
	uint32_t count;
	df_explore_representative representative;
} df_explore_year_place;

/* A week, Monday to Sunday, cut to the year it falls in so no part of the timeline crosses a year. */
typedef struct df_explore_week
{
	uint32_t first_day;
	uint32_t last_day;
	df_explore_counts counts;
	df_explore_representative representative;
	uint32_t suggested;
} df_explore_week;

typedef struct df_explore_month
{
	int32_t year;
	int32_t month; /* 1 to 12 */
	uint32_t first_day;
	uint32_t last_day;
	df_explore_counts counts;
	df_explore_representative representative;
	uint32_t suggested;
} df_explore_month;

typedef struct df_explore_year
{
	int32_t year;
	uint32_t first_day;
	uint32_t last_day;
	df_explore_counts counts;
	uint32_t suggested;
	df_explore_representative representative;
} df_explore_year;

/* A located item, for the globe: where and when, and the places it counts toward. */
typedef struct df_explore_located
{
	uint32_t day;
	df_gps coordinate;
	uint8_t rank;
	dd_string path;   /* interned */
	uint32_t country; /* index into df_explore_model::places, or DF_EXPLORE_NO_PLACE */
	uint32_t state;   /* index into df_explore_model::places, or DF_EXPLORE_NO_PLACE */
} df_explore_located;

/* The face that stands for a year of a person's years: one face search found or a file's region names them by,
   cut from its picture or a video's frame, or where there is none the picture of the year itself. */
typedef struct df_explore_face
{
	int32_t year;
	dd_string path; /* interned */
	df_rectd area;  /* fractions of the upright picture; empty for the whole picture */
	bool has_frame_ms;
	uint32_t frame_ms;
} df_explore_face;

static inline bool df_explore_face_has_area(const df_explore_face* f)
{
	return f->area.width > 0.0 && f->area.height > 0.0;
}

bool df_explore_face_eq(const df_explore_face* a, const df_explore_face* b);

/* Someone most often with a person: how many of the person's items hold them too, confirmed or named in the file,
   and the days those were taken, oldest first. */
typedef struct df_explore_companion
{
	dd_string name; /* interned */
	uint32_t items;
	df_array days; /* uint32_t */
} df_explore_companion;

void df_explore_companion_init(df_explore_companion* c);
void df_explore_companion_free(df_explore_companion* c);
dd_status df_explore_companion_copy(df_explore_companion* dst, const df_explore_companion* src);

typedef struct df_explore_held_people
{
	uint32_t day;
	dd_view_string people;
} df_explore_held_people;

typedef struct df_explore_held_people_view
{
	const df_explore_held_people* p;
	size_t len;
} df_explore_held_people_view;

/* Computes the people most often with person from items into out (initialized df_array of df_explore_companion).
   Caller frees out (and each companion with df_explore_companion_free). Any thread. */
dd_status df_explore_companions(df_explore_held_people_view items, dd_string person, size_t most, df_array* out);

/* Immutable Explore model published as a df_shared block to the UI thread. */
typedef struct df_explore_model
{
	df_shared shared; /* kind DF_SHARED_EXPLORE_MODEL */
	uint32_t first_day;
	uint32_t today;
	int32_t first_year;
	int32_t last_year;
	/* Older years before busy_first_year folded into one row: from first_year to tail_last_year, 0 when none. */
	int32_t tail_last_year;
	df_explore_counts tail;
	df_explore_representative tail_picture;

	/* Indexed by day - first_day. */
	df_array days;         /* df_explore_counts */
	df_array day_pictures; /* df_explore_representative */

	/* Newest first, as the timeline reads from today back. */
	df_array years;       /* df_explore_year */
	df_array months;      /* df_explore_month */
	df_array weeks;       /* df_explore_week */
	df_array trips;       /* df_explore_trip */
	df_array year_places; /* df_explore_year_place */

	/* Every located item, dated or not, oldest first. Undated ones hold day zero. */
	df_array located; /* df_explore_located */
	/* The level-scoped names located items' places index. */
	df_array places; /* dd_string (interned) */

	df_explore_counts total;
	uint32_t outside;

	/* A person's years (docs/product.md#explore): whose they are, empty for the whole collection. */
	dd_string person;        /* interned */
	df_array suggested_days; /* uint32_t */
	uint32_t suggested;
	uint32_t suggested_faces;
	df_array faces;      /* df_explore_face */
	df_array companions; /* df_explore_companion */
} df_explore_model;

/* Retains m (or passes NULL through). Any thread. */
const df_explore_model* df_explore_model_retain(const df_explore_model* m);

/* Releases m (NULL is ignored). Last release frees the block and its arrays. Any thread. */
void df_explore_model_release(const df_explore_model* m);

static inline bool df_explore_model_is_empty(const df_explore_model* m)
{
	return df_explore_counts_is_empty(&m->total) && m->located.count == 0 && m->suggested == 0;
}

static inline bool df_explore_model_has_tail(const df_explore_model* m)
{
	return m->tail_last_year != 0;
}

static inline int32_t df_explore_model_busy_first_year(const df_explore_model* m)
{
	return df_explore_model_has_tail(m) ? m->tail_last_year + 1 : m->first_year;
}

df_explore_counts df_explore_model_day_counts(const df_explore_model* m, uint32_t day);
df_explore_representative df_explore_model_day_picture(const df_explore_model* m, uint32_t day);
df_explore_counts df_explore_model_span_counts(const df_explore_model* m, uint32_t first, uint32_t last);
uint32_t df_explore_model_day_suggested(const df_explore_model* m, uint32_t day);
uint32_t df_explore_model_span_suggested(const df_explore_model* m, uint32_t first, uint32_t last);

/* Located items from first to last, inclusive, as a [begin, end) range of m->located. */
void df_explore_model_located_between(const df_explore_model* m, uint32_t first, uint32_t last, size_t* out_begin,
                                      size_t* out_end);

typedef struct df_explore_request
{
	df_array samples; /* df_explore_sample */
	uint32_t today;
	int32_t start_year;
	dd_string person; /* interned */
	uint32_t suggested_faces;
	df_array faces;      /* df_explore_face */
	df_array companions; /* df_explore_companion */
} df_explore_request;

void df_explore_request_init(df_explore_request* req);
void df_explore_request_free(df_explore_request* req);

/* Fills the places files leave out from the gazetteer when locations is non-NULL, so runs on DF_QUEUE_LOCATION.
   Mutates request->samples (sorts them) and transfers companions. Returns retained df_explore_model (refs 1) or NULL
   on allocation failure. Caller releases with df_explore_model_release. */
const df_explore_model* df_build_explore_model(df_explore_request* request, struct df_location_cache* locations);

/* Globe clustering */
int32_t df_explore_cluster_level(double globe_radius_px);

typedef struct df_explore_cluster
{
	df_gps centre;
	uint32_t count;
	uint32_t first_day;
	uint32_t last_day;
	double min_latitude;
	double min_longitude;
	double max_latitude;
	double max_longitude;
	df_explore_representative representative;
} df_explore_cluster;

typedef struct df_explore_clusters
{
	int32_t level;
	df_array clusters;   /* df_explore_cluster */
	df_array of_located; /* uint32_t */
} df_explore_clusters;

void df_explore_clusters_init(df_explore_clusters* c);
void df_explore_clusters_free(df_explore_clusters* c);
dd_status df_cluster_explore_model(const df_explore_model* model, int32_t level, df_explore_clusters* out);

/* The searches the parts open. Each starts from the whole collection. */
df_search df_explore_days_search(uint32_t first_day, uint32_t last_day);
df_search df_explore_month_search(const df_explore_month* month);
df_search df_explore_year_search(int32_t year);
df_search df_explore_trip_search(const df_explore_trip* trip);
df_search df_explore_year_place_search(const df_explore_year_place* place);
df_search df_explore_tail_search(const df_explore_model* model);

df_search df_explore_person_search(dd_string person, bool with_suggested);
df_search df_explore_scoped_search(dd_string person, const df_search* search);
df_search df_explore_companion_search(dd_string person, const df_explore_companion* companion);
/* The person a search names first, or empty for none. Returned view is interned (valid for process). */
dd_string df_explore_person_of(const df_search* search);

/* Calendar columns */
int32_t df_explore_column_of(int32_t month, int32_t day);
void df_explore_column_date(int32_t column, int32_t* out_month, int32_t* out_day);
bool df_explore_column_day(int32_t year, int32_t column, uint32_t* out_day);

typedef struct df_explore_column
{
	uint32_t items;
	uint32_t years;
	uint32_t possible;
	df_explore_representative representative;
} df_explore_column;

static inline bool df_explore_column_comes_back(const df_explore_column* c)
{
	return c->years >= 3 && c->years * 4 >= c->possible * 3;
}

/* Fills out (initialized df_array of df_explore_column) with DF_EXPLORE_CALENDAR_COLUMNS entries. Any thread. */
dd_status df_explore_columns(const df_explore_model* model, int32_t first_year, df_array* out);
df_search df_explore_column_search(int32_t column);

/* A map area as a search. */
df_search df_map_area_search(const df_map_location_area* area);

/* The day number of a date, and its date. */
uint32_t df_explore_day(int32_t year, int32_t month, int32_t day);
txt_day df_explore_date(uint32_t day);

/* The place that names a map area. Runs on DF_QUEUE_LOCATION. */
df_location df_name_map_area(struct df_location_cache* locations, const df_map_location_area* area);

#ifdef __cplusplus
}
#endif

#endif
