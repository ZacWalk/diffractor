// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Gazetteer index and reverse geocoding. Declares df_location_cache, which loads the
// place database into a KD-tree plus name and ngram indexes, reads full records back from the
// mapped source file by offset, and answers bounded attribution, name search and auto-complete.

#ifndef DF_MODEL_LOCATIONS_H
#define DF_MODEL_LOCATIONS_H

#include "df_base.h"
#include "libdesktop/sys/mapping.h"
#include "libdesktop/sys/sync.h"
#include "model_location.h"
#include "util_kdtree.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_MAX_COUNTRY_ALT_NAMES = 16,
	/* docs/locations.md#place-data: index of the default name column in a current location-places.txt
	   (id, latitude, longitude, stateCode, countryCode, population, langmask, flags, name).
	   model_locations.c _Static_asserts this against the col_index enum. */
	DF_LOCATION_CACHE_DEFAULT_NAME_COL = 8,
	DF_LOCATION_MATCH_HIGHLIGHTS_MAX = 16,
	DF_LOCATION_NGRAM_DEPTH = 4
};

/* Encodes up to 4 ASCII characters (upper-cased) into a packed 32-bit country or state code. Reads s. */
static inline uint32_t df_to_code2(dd_string s)
{
	uint32_t result = 0;
	for (size_t i = 0; i < s.len; ++i)
	{
		const uint8_t c = s.p[i];
		const uint32_t up = (c >= 'a' && c <= 'z') ? (uint32_t)(c - 'a' + 'A') : (uint32_t)c;
		result = (result << 8) | up;
	}
	return result;
}

typedef struct df_country_loc
{
	uint32_t code;
	dd_string name; /* interned, canonical English */
	df_gps centroid;
} df_country_loc;

static inline df_country_loc df_country_loc_empty(void)
{
	df_country_loc c;
	c.code = 0;
	c.name = df_string_empty();
	c.centroid = df_gps_empty();
	return c;
}

/* Normalizes a country abbreviation or name using the tables loaded from location-countries.txt.
   Thread-safe (takes an internal lock). Returns an interned string, or country unchanged if not mapped. */
dd_string df_normalize_county_abbreviation(dd_string country);
dd_string df_normalize_county_name(dd_string country);

/* True when the token is an ISO 3166-1 country code (or a well-known alias such as UK).
   Used to recognise a country qualifier in unquoted location search input, where the
   gazetteer is not available because it is owned by the location worker. Pure, any thread. */
bool df_is_country_code(dd_string token);

/* Conservative longitude span for a spherical radius query at `latitude`. Exposed so tests can
   pin the antimeridian/pole contract without reaching into the gazetteer index. Pure, any thread. */
double df_location_longitude_span_degrees(double latitude, double max_km);

/* Issue #119: returns the record column offset for a display-language bit relative to the
   default name column (0 = default name, 1 = first localized name, ...). A place record
   stores one localized name per set bit in langmask, ordered by ascending bit index; the
   name for bit N therefore sits after popcount(langmask below N) earlier localized names.
   Returns 0 (use the default name) when the bit is unset or the language is not selected. Pure, any thread. */
int32_t df_location_localized_name_offset(uint32_t langmask, int32_t lang_bit);

/* A country record in df_location_cache. Plain data; its string views are interned and its
   alt_names/localized slices live in the owning df_location_cache's arena. */
typedef struct df_country
{
	char code[3];
	dd_string name;           /* interned */
	dd_view_string alt_names; /* interned strings in cache arena */
	dd_view_string localized; /* interned strings in cache arena */
	df_gps centroid;
	uint32_t langmask;
} df_country;

static inline df_country df_country_empty(void)
{
	df_country c;
	memset(&c, 0, sizeof c);
	c.centroid = df_gps_empty();
	return c;
}

static inline dd_string df_country_code(const df_country* c)
{
	return c->code[0] != 0 ? dd_string_make((const uint8_t*)c->code, 2) : df_string_empty();
}

static inline uint32_t df_country_code2(const df_country* c)
{
	return df_to_code2(df_country_code(c));
}

/* Issue #119: country name in the given display-language bit, or the default name when the
   language has no translation (or none is selected, i.e. lang_bit < 0). Reads c. */
static inline dd_string df_country_localized_name(const df_country* c, int32_t lang_bit)
{
	const int32_t offset = df_location_localized_name_offset(c->langmask, lang_bit);
	if (offset <= 0 || (size_t)offset > c->localized.len)
	{
		return c->name;
	}
	const dd_string localized = c->localized.p[offset - 1];
	return localized.len == 0 ? c->name : localized;
}

static inline int32_t df_country_cmp(const df_country* lhs, const df_country* rhs)
{
	return df_text_ieq(lhs->name, rhs->name) ? 0 : (lhs->name.len < rhs->name.len ? -1 : 1);
}

typedef struct df_location_highlight
{
	size_t offset;
	size_t length;
} df_location_highlight;

typedef struct df_location_match_part
{
	dd_string text; /* interned */
	df_location_highlight highlights[DF_LOCATION_MATCH_HIGHLIGHTS_MAX];
	size_t highlight_count;
} df_location_match_part;

typedef struct df_location_match
{
	df_location_match_part city;
	df_location_match_part state;
	df_location_match_part country;
	double distance_away;
	df_location location;
} df_location_match;

typedef struct df_location_ngram
{
	uint8_t text[DF_LOCATION_NGRAM_DEPTH];
} df_location_ngram;

/* One n-gram and where its places start in ngram_places; they end where the next run's start. */
typedef struct df_location_ngram_run
{
	df_location_ngram ngram;
	uint32_t first;
} df_location_ngram_run;

/* Gazetteer cache. One instance owns its KD-tree, coordinate points, id/ngram indexes,
   country/state tables, arena, and read-only file mapping of location-places.txt.
   Loading runs on DF_QUEUE_LOCATION; read queries take a shared lock on rw and are safe
   from DF_QUEUE_LOCATION, DF_QUEUE_AUTO_COMPLETE, DF_QUEUE_INDEX, or the UI thread. */
typedef struct df_location_cache
{
	sys_mutex rw;
	df_kd_tree tree;
	df_kd_points coords;
	df_array countries;       /* df_country */
	df_hash country_index;    /* uint64_t code2 -> index in countries */
	df_array state_names;     /* dd_string (interned) */
	df_hash state_index;      /* ((uint64_t)country_code2 << 32) | state_code2 | (1ULL << 63) -> index */
	dd_arena arena;           /* owns country alt_names & localized string arrays */
	df_array locations_by_id; /* uint32_t indexes into coords, in id order */
	df_array ngram_runs;      /* df_location_ngram_run in n-gram order, then one that only ends the last */
	df_array ngram_places;    /* uint32_t record offsets, each once a run, in offset order */
	sys_mapping places_map;   /* read-only mapping of location-places.txt */
	char locations_path[DF_PATH_CAP];
	size_t locations_path_len;
	uint32_t display_lang_bit; /* atomic via sys_atomic_*_u32; stored as (uint32_t)(bit + 1), 0 = -1 */
	int32_t place_name_col;
	uint32_t load_generation; /* atomic via sys_atomic_*_u32 */
	uint32_t index_loaded;    /* atomic via sys_atomic_*_u32 (0 or 1) */
	uint32_t stop_requested;  /* atomic via sys_atomic_*_u32 (0 or 1) */
} df_location_cache;

/* Initializes self and probes for location-places.txt in the running program's folder.
   Call df_location_cache_free when done. */
void df_location_cache_init(df_location_cache* self);

/* Frees all memory and unmaps location-places.txt owned by self. Caller must ensure no
   tasks are still using self. */
void df_location_cache_free(df_location_cache* self);

/* Frees process-wide country normalization tables on shutdown. */
void df_location_cache_shutdown(void);

/* Signals an in-progress df_location_cache_load_index to abandon cleanly. Any thread. */
void df_location_cache_request_stop(df_location_cache* self);

/* Loads location-countries.txt, location-states.txt and location-places.txt, builds the
   KD-tree and id/ngram indexes. Runs on DF_QUEUE_LOCATION (or inline in tests). */
void df_location_cache_load_index(df_location_cache* self);

/* Posts df_location_cache_load_index(self) to DF_QUEUE_LOCATION. self must outlive the task. */
dd_status df_location_cache_post_load_index(df_location_cache* self);

/* Issue #119: select the UI display language for localized place names. Accepts a .po language
   code (e.g. "de", "es"); unknown codes fall back to the default name. Any thread. */
void df_location_cache_set_display_language(df_location_cache* self, dd_string code);

/* Issue #119: bit index of the active display language (or -1 for the default names). Any thread. */
int32_t df_location_cache_display_language_bit(const df_location_cache* self);

/* True once load_index has published a non-empty KD-tree. Any thread. */
bool df_location_cache_is_index_loaded(const df_location_cache* self);

/* Version token combining load generation and display language bit; consumers that cache
   resolved place names watch this to drop stale entries. Any thread. */
uint64_t df_location_cache_search_names_version(const df_location_cache* self);

/* Nearest-country lookup (canonical English name). Thread-safe (shared lock). */
df_country_loc df_location_cache_find_country(df_location_cache* self, double x, double y);

/* Nearest-place lookup; country may be NULL. Thread-safe (shared lock). */
df_location df_location_cache_find_closest(df_location_cache* self, double x, double y, df_country_loc* country);

/* Lookup by GeoNames id. Returns empty df_location if not found. Thread-safe (shared lock). */
df_location df_location_cache_find_by_id(df_location_cache* self, uint32_t id);

/* docs/locations.md#location-search: resolve a place query to its canonical record. Exact name match,
   optionally qualified by region or country, largest population wins. Thread-safe (shared lock). */
df_location df_location_cache_find_by_name(df_location_cache* self, dd_string query);

/* Resolves query to a common enclosing city id if all matching records agree. Thread-safe (shared lock). */
uint32_t df_location_cache_find_enclosing_city(df_location_cache* self, dd_string query);

/* Highest-population place inside the given latitude/longitude box. Thread-safe (shared lock). */
df_location df_location_cache_find_largest(df_location_cache* self, double min_latitude, double min_longitude,
                                           double max_latitude, double max_longitude);

/* Highest-population place whose normal `At` radius contains (x, y), bounded by max_km.
   Pass df_location_attribution_radius_km(1000000.0) for the default. Thread-safe (shared lock). */
df_location df_location_cache_find_largest_attributed(df_location_cache* self, double x, double y, double max_km);

/* docs/locations.md#item-locations: bounded attribution. Unlike find_closest this refuses to name a place
   that is too far away to be a truthful answer, and says Remote instead. country may be NULL; when
   non-NULL it receives the canonical (English) country. Thread-safe (shared lock). */
df_located_place df_location_cache_find_attributed(df_location_cache* self, double x, double y,
                                                   df_country_loc* country);

/* Auto-complete search over countries and places. Appends up to max_results df_location_match
   records to out (an initialized df_array of stride sizeof(df_location_match)). Thread-safe (shared lock). */
dd_status df_location_cache_auto_complete(df_location_cache* self, dd_string query, uint32_t max_results,
                                          df_gps default_location, df_array* out);

/* Copies the country record for code into *out and returns true if found. Thread-safe (shared lock). */
bool df_location_cache_find_country_by_code(df_location_cache* self, uint32_t code, df_country* out);

/* Returns the interned state name for (country_code, state_code), or empty if not found.
   Thread-safe (shared lock). */
dd_string df_location_cache_country_state(df_location_cache* self, uint32_t country_code, uint32_t state_code);

#ifdef __cplusplus
}
#endif

#endif
