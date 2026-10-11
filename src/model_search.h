// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Search query parsing and matching. Parses search expressions into terms,
// handles property filters, date ranges and the occasions date terms name, folders left out, location queries,
// duplicate and related-item matching, and the scope-aware autocompletion classifier. The text predicates, the date
// keys and the way term answers combine are shared with the search index (model_search_index.h), so the two cannot
// disagree.

#ifndef DF_MODEL_SEARCH_H
#define DF_MODEL_SEARCH_H

#include "crypto.h"
#include "df_base.h"
#include "model_dates.h"
#include "model_location.h"
#include "model_property.h"
#include "model_related.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_file;
struct df_index_folder;
struct df_item;
struct df_search_part;
struct df_location_cache;
struct df_overview;
struct df_roster;

/* ---- Limits -------------------------------------------------------------------------------------------------- */

enum
{
	/* A query rarely names more than a handful of folders; 8 covers multi-folder and recent-changes scopes while
	   keeping df_search compact as a value type. */
	DF_SEARCH_MAX_SELECTORS = 8,
	/* Real queries have 1-20 terms; 32 covers complex Boolean expressions, On-this-day exclusions, and generated
	   queries while keeping df_search well under the 16 KB stack frame limit. */
	DF_SEARCH_MAX_TERMS = 32,
	/* Unknown scopes are recorded only to show a notice for mistyped colons; 8 is beyond any real query. */
	DF_SEARCH_MAX_UNKNOWN_SCOPES = 8,
	/* Maximum nesting depth of parentheses in combine_search_terms. */
	DF_SEARCH_MAX_GROUP_LEVELS = 32,
	/* Maximum capacity for a single scope completion's lead/value buffers. */
	DF_SEARCH_SCOPE_BUF_CAP = 1024
};

/* ---- Search result types ------------------------------------------------------------------------------------- */

typedef enum df_search_result_type
{
	DF_SEARCH_RESULT_NO_MATCH = 0,
	DF_SEARCH_RESULT_SIMILAR,
	DF_SEARCH_RESULT_MATCH_PROP,
	DF_SEARCH_RESULT_MATCH_TEXT,
	DF_SEARCH_RESULT_HAS_TYPE,
	DF_SEARCH_RESULT_MATCH_MULTIPLE,
	DF_SEARCH_RESULT_MATCH_FLAG,
	DF_SEARCH_RESULT_MATCH_FILE_GROUP,
	DF_SEARCH_RESULT_MATCH_DATE,
	DF_SEARCH_RESULT_MATCH_FOLDER,
	DF_SEARCH_RESULT_MATCH_EXT,
	DF_SEARCH_RESULT_MATCH_LOCATION,
	DF_SEARCH_RESULT_MATCH_VOLUME,
	DF_SEARCH_RESULT_RELATED_ALBUM,
	DF_SEARCH_RESULT_RELATED_SERIES,
	DF_SEARCH_RESULT_RELATED_TIME,
	DF_SEARCH_RESULT_RELATED_LOCATION,
	DF_SEARCH_RESULT_RELATED_FILM,
	DF_SEARCH_RESULT_RELATED_ON_THIS_DAY
} df_search_result_type;

/* DF_SEARCH_RESULT_SIMILAR carries the duplicate axis because it already means "a possible copy" everywhere else. */
static inline df_search_result_type df_related_result_type(df_related_axis axis)
{
	switch (axis)
	{
	case DF_RELATED_AXIS_DUPLICATE: return DF_SEARCH_RESULT_SIMILAR;
	case DF_RELATED_AXIS_FILM: return DF_SEARCH_RESULT_RELATED_FILM;
	case DF_RELATED_AXIS_ALBUM: return DF_SEARCH_RESULT_RELATED_ALBUM;
	case DF_RELATED_AXIS_SERIES: return DF_SEARCH_RESULT_RELATED_SERIES;
	case DF_RELATED_AXIS_TIME: return DF_SEARCH_RESULT_RELATED_TIME;
	case DF_RELATED_AXIS_ON_THIS_DAY: return DF_SEARCH_RESULT_RELATED_ON_THIS_DAY;
	case DF_RELATED_AXIS_LOCATION: return DF_SEARCH_RESULT_RELATED_LOCATION;
	}
	return DF_SEARCH_RESULT_SIMILAR;
}

static inline df_related_axis df_related_axis_of(df_search_result_type type)
{
	switch (type)
	{
	case DF_SEARCH_RESULT_RELATED_FILM: return DF_RELATED_AXIS_FILM;
	case DF_SEARCH_RESULT_RELATED_ALBUM: return DF_RELATED_AXIS_ALBUM;
	case DF_SEARCH_RESULT_RELATED_SERIES: return DF_RELATED_AXIS_SERIES;
	case DF_SEARCH_RESULT_RELATED_TIME: return DF_RELATED_AXIS_TIME;
	case DF_SEARCH_RESULT_RELATED_ON_THIS_DAY: return DF_RELATED_AXIS_ON_THIS_DAY;
	case DF_SEARCH_RESULT_RELATED_LOCATION: return DF_RELATED_AXIS_LOCATION;
	case DF_SEARCH_RESULT_NO_MATCH:
	case DF_SEARCH_RESULT_SIMILAR:
	case DF_SEARCH_RESULT_MATCH_PROP:
	case DF_SEARCH_RESULT_MATCH_TEXT:
	case DF_SEARCH_RESULT_HAS_TYPE:
	case DF_SEARCH_RESULT_MATCH_MULTIPLE:
	case DF_SEARCH_RESULT_MATCH_FLAG:
	case DF_SEARCH_RESULT_MATCH_FILE_GROUP:
	case DF_SEARCH_RESULT_MATCH_DATE:
	case DF_SEARCH_RESULT_MATCH_FOLDER:
	case DF_SEARCH_RESULT_MATCH_EXT:
	case DF_SEARCH_RESULT_MATCH_LOCATION:
	case DF_SEARCH_RESULT_MATCH_VOLUME: return DF_RELATED_AXIS_DUPLICATE;
	}
	return DF_RELATED_AXIS_DUPLICATE;
}

/* ---- Search term types and features -------------------------------------------------------------------------- */

typedef enum df_search_term_type
{
	DF_SEARCH_TERM_EMPTY = 0,
	DF_SEARCH_TERM_TEXT,
	DF_SEARCH_TERM_EXTENSION,
	DF_SEARCH_TERM_VALUE,
	DF_SEARCH_TERM_HAS_TYPE,
	DF_SEARCH_TERM_MEDIA_TYPE,
	DF_SEARCH_TERM_DATE,
	DF_SEARCH_TERM_LOCATION,
	DF_SEARCH_TERM_HAS_LOCATION,
	/* docs/locations.md#location-search: a built-in location class, spelled with `@` and taking no argument. */
	DF_SEARCH_TERM_REMOTE,
	DF_SEARCH_TERM_AREA,
	DF_SEARCH_TERM_DUPLICATE,
	DF_SEARCH_TERM_VOLUME,
	/* The file's own panorama declaration, spelled `@panorama` and taking no argument. */
	DF_SEARCH_TERM_PANORAMA,
	/* What a library of films and television says an item is, spelled `@movie` and `@episode`. */
	DF_SEARCH_TERM_FILM,
	DF_SEARCH_TERM_EPISODE,
	/* A recording started and not finished, spelled `@inprogress`. */
	DF_SEARCH_TERM_IN_PROGRESS,
	/* What an item is by its type or by what its file says of itself - `@raw`, `@hdr`, `@portrait` - an
	   df_item_feature in int_val, taking no argument. */
	DF_SEARCH_TERM_FEATURE,
	/* docs/faces.md#8-searching: `@face`, a picture with a face found in it, and `face:IMG_1234.jpg:2`, a picture
	   with a face resembling the one the term spells, in text. Both answer from face search's store. */
	DF_SEARCH_TERM_FACE_FOUND,
	DF_SEARCH_TERM_FACE,
	/* docs/product.md#navigation-and-search: a folder a minus leaves out - `-C:\photos\2020` what that folder holds,
	   `-C:\photos\2020\**` everything under it too - held in folder_val, and written as its path in text. */
	DF_SEARCH_TERM_FOLDER
} df_search_term_type;

/* A kind of item a `@` word asks for, read from its file type or its record and never stored as itself:
   the word is the query's spelling of a question the record already answers. */
typedef enum df_item_feature
{
	DF_ITEM_FEATURE_RAW = 0,
	DF_ITEM_FEATURE_HDR,
	DF_ITEM_FEATURE_ANIMATED,
	DF_ITEM_FEATURE_TRANSPARENT,
	DF_ITEM_FEATURE_PORTRAIT,
	DF_ITEM_FEATURE_LANDSCAPE,
	DF_ITEM_FEATURE_SQUARE,
	DF_ITEM_FEATURE_WIDE,
	DF_ITEM_FEATURE_SLOW_MOTION
} df_item_feature;

enum
{
	DF_ITEM_FEATURE_COUNT = 9
};

typedef struct df_feature_word
{
	dd_string word;
	df_item_feature feature;
} df_feature_word;

/* Finds the feature word matching word (case-insensitive), or NULL. Static storage. */
const df_feature_word* df_find_feature_word(dd_string word);

/* Canonical `@` word spelling for feature. Static storage. */
dd_string df_feature_name(df_item_feature feature);

/* Whether an item is of a kind: by its file type for a camera's raw, by its record for the rest. md may be NULL. */
bool df_has_feature(df_item_feature feature, df_file_type_ref ft, const df_item_metadata* md);

/* Canonical spellings of the `@` words that ask what an item is beyond its media type. */
static const char DF_WORD_DUPLICATES[] = "duplicates";
static const char DF_WORD_REMOTE[] = "remote";
static const char DF_WORD_PANORAMA[] = "panorama";
static const char DF_WORD_MOVIE[] = "movie";
static const char DF_WORD_EPISODE[] = "episode";
static const char DF_WORD_IN_PROGRESS[] = "inprogress";

/* Specificity a location term is constrained to; `any` matches place, region or country. */
typedef enum df_location_level
{
	DF_LOCATION_LEVEL_ANY = 0,
	DF_LOCATION_LEVEL_PLACE,
	DF_LOCATION_LEVEL_STATE,
	DF_LOCATION_LEVEL_COUNTRY
} df_location_level;

typedef struct df_location_scope
{
	dd_string name; /* without its colon */
	df_location_level level;
	bool takes_centre;
} df_location_scope;

/* Returns the location scope matching scope (case-insensitive), or NULL. Static storage. */
const df_location_scope* df_find_location_scope(dd_string scope);

/* Returns the canonical scope spelling for level. Static storage. */
dd_string df_location_scope_name(df_location_level level);

typedef struct df_location_scope_view
{
	const df_location_scope* p;
	size_t len;
} df_location_scope_view;

/* Returns all location scopes in precedence order. Static storage. */
df_location_scope_view df_location_scopes(void);

/* ---- Search result ------------------------------------------------------------------------------------------- */

typedef struct df_search_result
{
	df_search_result_type type;
	int32_t distance;
	df_prop_id key;
	dd_string text; /* interned */
} df_search_result;

static inline df_search_result df_search_result_none(void)
{
	df_search_result r;
	memset(&r, 0, sizeof r);
	return r;
}

static inline df_search_result df_search_result_make(df_search_result_type type, df_prop_id key, dd_string text)
{
	df_search_result r;
	r.type = type;
	r.distance = 0;
	r.key = key;
	r.text = text;
	return r;
}

static inline bool df_search_result_is_match(const df_search_result* r)
{
	return r->type != DF_SEARCH_RESULT_NO_MATCH;
}

bool df_search_result_is_match_key(const df_search_result* r, df_prop_id find_key);
bool df_search_result_is_match_key_text(const df_search_result* r, df_prop_id find_key, dd_string find_text);

/* ---- Item selector (folder + recursive + wildcard, value type) ---------------------------------------------- */

typedef struct df_item_selector
{
	dd_string folder;   /* interned */
	dd_string wildcard; /* interned; "*.*" when default */
	bool recursive;
} df_item_selector;

/* Constructs a selector from folder, recursive flag, and wildcard (empty -> "*.*"). Strings are interned. */
df_item_selector df_item_selector_make(dd_string folder, bool recursive, dd_string wildcard);

/* Parses a selector string (e.g. "C:\photos\**\*.jpg"). Strings are interned. */
df_item_selector df_item_selector_parse(dd_string text);

static inline bool df_item_selector_has_wildcard(const df_item_selector* s)
{
	return s->wildcard.len > 0 && !dd_string_eq(s->wildcard, df_cs("*.*"));
}

/* Formats the selector back to text into out, returning a view of out. */
dd_string df_item_selector_str(const df_item_selector* s, dd_slice_u8 out);

bool df_item_selector_eq(const df_item_selector* a, const df_item_selector* b);
int32_t df_item_selector_cmp(const df_item_selector* a, const df_item_selector* b);

/* Whether text can be iterated as a folder selector (drive, UNC server, or existing folder on disk). */
bool df_item_selector_can_iterate(dd_string text);

/* Whether text looks like a folder selector rather than a search expression. */
bool df_is_probably_selector(dd_string text);

/* Whether text looks like a filesystem path. */
bool df_is_path(dd_string text);

/* ---- Quoting and scope-aware autocompletion ------------------------------------------------------------------ */

/* Wraps text in quotes so the tokenizer reads it back whole. Writes into out and returns a view of out. */
dd_string df_quote_term_value(dd_string text, dd_slice_u8 out);

/* Wraps a path containing spaces in double quotes. Writes into out and returns a view of out. */
dd_string df_quote_path_term(dd_string path, dd_slice_u8 out);

typedef enum df_search_scope_kind
{
	DF_SEARCH_SCOPE_NONE = 0,
	DF_SEARCH_SCOPE_TAG,
	DF_SEARCH_SCOPE_GROUP,
	DF_SEARCH_SCOPE_WITH,
	DF_SEARCH_SCOPE_WITHOUT,
	DF_SEARCH_SCOPE_LOCATION,
	DF_SEARCH_SCOPE_PERSON
} df_search_scope_kind;

typedef struct df_search_scope_completion
{
	df_search_scope_kind kind;
	char lead_buf[DF_SEARCH_SCOPE_BUF_CAP];
	dd_string lead;
	char value_buf[DF_SEARCH_SCOPE_BUF_CAP];
	dd_string value;
	bool tag_as_scope;
	bool confirmed_person;
	df_location_level level;
} df_search_scope_completion;

/* Classifies the active (last whitespace-delimited) token of query for scope-aware autocompletion. */
df_search_scope_completion df_classify_search_scope(dd_string query);

/* Builds the vocabulary query ("#val" or "@val") into out, returning a view of out (empty for other scopes). */
dd_string df_search_scope_vocab_query(const df_search_scope_completion* sc, dd_slice_u8 out);

/* Formats a matched candidate into the committed search box token in out, returning a view of out. */
dd_string df_search_scope_format(const df_search_scope_completion* sc, dd_string candidate, dd_slice_u8 out);

/* ---- Term modifiers and date parts --------------------------------------------------------------------------- */

typedef enum df_search_term_modifier_bool
{
	DF_SEARCH_BOOL_AND = 0,
	DF_SEARCH_BOOL_OR,
	DF_SEARCH_BOOL_NONE
} df_search_term_modifier_bool;

typedef struct df_search_term_modifier
{
	bool positive;
	df_search_term_modifier_bool logical_op;
	bool less_than;
	bool greater_than;
	bool equals;
	int32_t begin_group;
	int32_t end_group;
} df_search_term_modifier;

static inline df_search_term_modifier df_search_term_modifier_make(bool positive)
{
	df_search_term_modifier m;
	memset(&m, 0, sizeof m);
	m.positive = positive;
	m.logical_op = DF_SEARCH_BOOL_NONE;
	return m;
}

static inline bool df_search_term_modifier_is_defaults(const df_search_term_modifier* m)
{
	return m->positive && m->logical_op == DF_SEARCH_BOOL_NONE && !m->less_than && !m->greater_than && !m->equals &&
	       m->begin_group == 0 && m->end_group == 0;
}

static inline void df_search_term_modifier_clear(df_search_term_modifier* m)
{
	memset(m, 0, sizeof *m);
	m->positive = true;
	m->logical_op = DF_SEARCH_BOOL_NONE;
}

bool df_search_term_modifier_eq(const df_search_term_modifier* a, const df_search_term_modifier* b);
int32_t df_search_term_modifier_cmp(const df_search_term_modifier* a, const df_search_term_modifier* b);

typedef enum df_date_parts_prop
{
	DF_DATE_PARTS_ANY = 0,
	DF_DATE_PARTS_CREATED,
	DF_DATE_PARTS_MODIFIED,
	DF_DATE_PARTS_ORIGINAL
} df_date_parts_prop;

/* docs/product.md#navigation-and-search: a time of year people remember by, which a date term names instead of a
   date - `original:christmas` - and finds in every year. */
typedef enum df_occasion_type
{
	DF_OCCASION_NONE = 0,
	DF_OCCASION_CHRISTMAS,
	DF_OCCASION_CHRISTMAS_EVE,
	DF_OCCASION_NEW_YEAR,
	DF_OCCASION_EASTER,
	DF_OCCASION_ORTHODOX_EASTER
} df_occasion_type;

typedef struct df_date_parts
{
	int32_t age;
	int32_t year;
	int32_t month;
	int32_t day;
	df_date_parts_prop target;
	df_occasion_type occasion;
} df_date_parts;

static inline bool df_date_parts_is_empty(const df_date_parts* d)
{
	return d->age == 0 && d->year == 0 && d->month == 0 && d->day == 0 && d->occasion == DF_OCCASION_NONE;
}

bool df_date_parts_eq(const df_date_parts* a, const df_date_parts* b);
int32_t df_date_parts_cmp(const df_date_parts* a, const df_date_parts* b);

/* ---- Search term --------------------------------------------------------------------------------------------- */

typedef struct df_search_term
{
	df_search_term_type type;
	df_search_term_modifier modifiers;
	df_prop_id key;
	dd_string text;     /* interned */
	dd_string nfc_text; /* interned; empty when text is ASCII */
	bool is_wildcard;
	bool by_word_start;
	bool confirmed_person;
	int32_t int_val;
	uint64_t int64_val;
	double float_val;
	df_gps coord_val;
	ld_point location_cell;
	int32_t location_cell_span;
	df_location_level level;
	df_xy16 xy_val;
	df_file_group_ref fg_val;
	df_date_parts date_val;
	df_item_selector folder_val;
} df_search_term;

df_search_term df_search_term_make_flag(df_search_term_type type, df_search_term_modifier mods);
df_search_term df_search_term_make_text_type(df_search_term_type type, dd_string v, df_search_term_modifier mods);
df_search_term df_search_term_make_text(dd_string v, df_search_term_modifier mods);
df_search_term df_search_term_make_date(df_date_parts v, df_search_term_modifier mods);
df_search_term df_search_term_make_coord(df_search_term_type type, df_gps coord, double km,
                                         df_search_term_modifier mods);
df_search_term df_search_term_make_area(const df_map_location_area* area, df_search_term_modifier mods);
df_search_term df_search_term_make_prop_text(df_prop_id k, dd_string v, df_search_term_modifier mods);
df_search_term df_search_term_make_prop_int(df_prop_id k, int32_t v, df_search_term_modifier mods);
df_search_term df_search_term_make_prop_u64(df_prop_id k, uint64_t v, df_search_term_modifier mods);
df_search_term df_search_term_make_prop_double(df_prop_id k, double v, df_search_term_modifier mods);
df_search_term df_search_term_make_prop_xy(df_prop_id k, df_xy16 v, df_search_term_modifier mods);
df_search_term df_search_term_make_has_type(df_prop_id k, df_search_term_modifier mods);
df_search_term df_search_term_make_media_type(df_file_group_ref fg, df_search_term_modifier mods);
df_search_term df_search_term_make_feature(df_item_feature feature, df_search_term_modifier mods);
df_search_term df_search_term_in_folder(const df_item_selector* folder, df_search_term_modifier mods);

static inline bool df_search_term_is_empty(const df_search_term* t)
{
	return t->type == DF_SEARCH_TERM_EMPTY;
}

static inline bool df_search_term_no_modifiers(const df_search_term* t)
{
	return df_search_term_modifier_is_defaults(&t->modifiers);
}

static inline bool df_search_term_is_date(const df_search_term* t)
{
	return t->type == DF_SEARCH_TERM_DATE ||
	       (t->type == DF_SEARCH_TERM_VALUE && df_prop_key_of(t->key)->data_type == DF_PROP_TYPE_DATE);
}

static inline bool df_search_term_is_int(const df_search_term* t)
{
	return t->type == DF_SEARCH_TERM_VALUE && df_prop_key_of(t->key)->data_type == DF_PROP_TYPE_INT32;
}

static inline bool df_search_term_is_media_type(const df_search_term* t)
{
	return t->type == DF_SEARCH_TERM_MEDIA_TYPE;
}

static inline df_item_feature df_search_term_feature(const df_search_term* t)
{
	return (df_item_feature)t->int_val;
}

bool df_search_term_needs_metadata(const df_search_term* t);
bool df_search_term_eq(const df_search_term* a, const df_search_term* b);
int32_t df_search_term_cmp(const df_search_term* a, const df_search_term* b);

/* Formats a single search term into out, returning a view of out. */
dd_string df_format_term(const df_search_term* term, dd_slice_u8 out);

/* ---- Volume labels ------------------------------------------------------------------------------------------- */

typedef struct df_drive_label
{
	dd_string path;  /* interned drive root/mount */
	dd_string label; /* interned volume label */
} df_drive_label;

typedef struct df_drive_label_view
{
	const df_drive_label* p;
	size_t len;
} df_drive_label_view;

/* Populates out_labels (df_array of df_drive_label) from sys_drives_scan, sorted innermost path first. */
dd_status df_labelled_drives(df_array* out_labels);
dd_status df_labelled_drives_from_for_tests(const df_drive_label* drives, size_t count, df_array* out_labels);

/* Returns true when folder_name is on a drive whose volume label matches term. */
bool df_match_volume_label(dd_string folder_name, df_drive_label_view drive_labels, const df_search_term* term);

/* ---- Coalescing tokenizer parts ------------------------------------------------------------------------------ */

/* Merges tokens following a location scope or size property into the preceding part. Mutates parts in place and
   returns the new count in *out_count. */
void df_coalesce_parts(struct df_search_part* parts, size_t count, size_t* out_count);

/* ---- Related info -------------------------------------------------------------------------------------------- */

typedef struct df_related_info
{
	dd_string path; /* interned */
	df_gps gps;
	int64_t metadata_created; /* sys time, wall clock */
	int64_t file_created;     /* sys time, UTC */
	dd_string name;           /* interned */
	dd_string album;          /* interned */
	dd_string album_artist;   /* interned */
	dd_string show;           /* interned */
	dd_string title;          /* interned */
	uint16_t year;
	df_media_kind kind;
	uint32_t crc32c;
	uint64_t size;
	df_file_type_ref ft;
	uint32_t group;
	uint32_t exact_group;
	uint32_t duplicate_grade; /* df_copy_grade */
	bool duplicate_crowded;
	df_phash_rotations phash;
	ld_size dimensions;
	uint16_t season;
	df_xy16 episode;
	df_xy16 disk;
	df_xy16 track;
	bool is_loaded;
} df_related_info;

/* Resolved capture/creation wall-clock date for related comparison. */
int64_t df_related_info_created(const df_related_info* r);

static inline int64_t df_related_info_track_ordinal(const df_related_info* r)
{
	return (int64_t)r->disk.x * 1000 + r->track.x;
}

static inline int64_t df_related_info_episode_ordinal(const df_related_info* r)
{
	return (int64_t)r->season * 100000 + r->episode.x;
}

static inline bool df_related_info_eq(const df_related_info* a, const df_related_info* b)
{
	return dd_string_eq(a->path, b->path);
}

/* Loads related_info from a df_item (reads item->file and its metadata). */
void df_related_info_load(df_related_info* self, const struct df_item* item);

/* ---- Unknown scope ------------------------------------------------------------------------------------------- */

typedef struct df_unknown_scope
{
	dd_string scope; /* interned */
	dd_string term;  /* interned */
} df_unknown_scope;

/* ---- df_search (value type) ---------------------------------------------------------------------------------- */

typedef struct df_search
{
	df_item_selector selectors[DF_SEARCH_MAX_SELECTORS];
	size_t selector_count;
	df_search_term terms[DF_SEARCH_MAX_TERMS];
	size_t term_count;
	df_related_info related;
	dd_string raw; /* interned */
	df_unknown_scope unknown_scopes[DF_SEARCH_MAX_UNKNOWN_SCOPES];
	size_t unknown_scope_count;
} df_search;

/* A search one step wider than another - a named term, a date part or a folder level fewer - as
   df_find_parent_search answers it (model.h). has_parent is false where the search is already as wide as it
   gets. selection_file is the item the parent opens on, or empty. Holds no memory: name and selection_file are
   interned. */
typedef struct df_search_parent
{
	df_search parent;
	dd_string name;
	dd_string selection_file;
	bool has_parent;
} df_search_parent;

/* Zeroes *self into a valid empty search. */
void df_search_init(df_search* self);

bool df_search_is_empty(const df_search* self);
bool df_search_has_volume_term(const df_search* self);
bool df_search_has_named_location(const df_search* self);
const df_search_term* df_search_single_place_term(const df_search* self);
void df_search_set_place_distance(df_search* self, double km);
void df_search_set_place_name(df_search* self, dd_string name);
bool df_search_is_showing_folder(const df_search* self);
bool df_search_has_selector(const df_search* self);
bool df_search_is_folder(const df_search* self);
bool df_search_has_recursive_selector(const df_search* self);
void df_search_remove_recursive(df_search* self);
void df_search_set_recursive(df_search* self, bool recursive);
bool df_search_has_terms(const df_search* self);
bool df_search_can_match_folder(const df_search* self);
bool df_search_needs_metadata(const df_search* self);
bool df_search_reads_faces(const df_search* self);
bool df_search_has_related(const df_search* self);
bool df_search_has_date(const df_search* self);
int32_t df_search_year(const df_search* self);
df_date_parts df_search_find_date_parts(const df_search* self);
void df_search_next_date(df_search* self, bool forward);
bool df_search_has_term_type(const df_search* self, df_search_term_type term_type);
bool df_search_has_media_type(const df_search* self);
bool df_search_is_duplicates(const df_search* self);
bool df_search_contains(const df_search* self, df_prop_id key, dd_string v);
bool df_search_is_match_date(const df_search* self, df_prop_id key, int64_t date);
bool df_search_is_match_int(const df_search* self, df_prop_id key, int32_t val);
df_search_presence_mask df_search_calc_required_presence(const df_search* self);
df_location_level df_search_broadest_location_level(const df_search* self);
bool df_search_has_type(const df_search* self);
df_prop_id df_search_first_type(const df_search* self);
bool df_search_eq(const df_search* a, const df_search* b);

/* A search kept rather than worked with: one immutable block, a df_shared, holding only the selectors, terms and
   scopes the search has. df_search is a fixed 7 KB whatever is in it, so what holds many of them holds these. */
typedef struct df_packed_search df_packed_search;

/* Packs search into a block from alloc, the caller holding its one reference. Null when refused. */
const df_packed_search* df_packed_search_create(const dd_allocator* alloc, const df_search* search);
/* Retain and release pass null through. Any thread. */
const df_packed_search* df_packed_search_retain(const df_packed_search* packed);
void df_packed_search_release(const df_packed_search* packed);
/* Writes the search packed was made from to out, all of it. */
void df_packed_search_read(const df_packed_search* packed, df_search* out);
/* df_search_eq of the packed search and search, without unpacking it. */
bool df_packed_search_eq(const df_packed_search* packed, const df_search* search);
/* The folder of a search that has exactly one selector, or empty. Interned. */
dd_string df_packed_search_single_folder(const df_packed_search* packed);

/* Builders: return DD_OK or DD_LIMIT when a fixed array is full. */
dd_status df_search_add_selector(df_search* self, const df_item_selector* sel);
dd_status df_search_add_selector_text(df_search* self, dd_string sv);
dd_status df_search_add_term(df_search* self, const df_search_term* term);
dd_status df_search_add_text(df_search* self, dd_string text);
dd_status df_search_add_prop_text(df_search* self, df_prop_id key, dd_string v);
dd_status df_search_add_prop_int(df_search* self, df_prop_id key, int32_t v);
dd_status df_search_add_prop_u64(df_search* self, df_prop_id key, uint64_t v);
dd_status df_search_add_prop_double(df_search* self, df_prop_id key, double v);
dd_status df_search_add_prop_xy(df_search* self, df_prop_id key, df_xy16 v);
dd_status df_search_add_without_prop_text(df_search* self, df_prop_id key, dd_string v);
dd_status df_search_add_extension(df_search* self, dd_string v);
dd_status df_search_add_without_extension(df_search* self);
dd_status df_search_add_without_folder(df_search* self, const df_item_selector* folder);
dd_status df_search_add_has_type(df_search* self, df_prop_id key);
dd_status df_search_add_without_type(df_search* self, df_prop_id key);
dd_status df_search_add_flag(df_search* self, df_search_term_type flag);
dd_status df_search_add_without_flag(df_search* self, df_search_term_type flag);
dd_status df_search_add_media_type(df_search* self, df_file_group_ref fg);
dd_status df_search_add_age(df_search* self, int32_t age, df_date_parts_prop target);
dd_status df_search_add_year(df_search* self, int32_t year, df_date_parts_prop target);
dd_status df_search_add_month(df_search* self, int32_t month, df_date_parts_prop target);
dd_status df_search_add_day(df_search* self, int32_t day, int32_t month, int32_t year, df_date_parts_prop target);
dd_status df_search_add_occasion(df_search* self, df_occasion_type occasion, df_date_parts_prop target,
                                 dd_string spelled);
dd_status df_search_add_date_range(df_search* self, txt_day from, txt_day to, df_date_parts_prop target);
dd_status df_search_add_location_coord(df_search* self, df_gps coord, double km);
dd_status df_search_add_location_name(df_search* self, dd_string name, df_location_level level);
dd_status df_search_add_area(df_search* self, const df_map_location_area* area);

void df_search_set_related(df_search* self, const df_related_info* r);
void df_search_clear_selectors(df_search* self);
void df_search_clear_terms(df_search* self);
void df_search_remove_last_term(df_search* self);
void df_search_remove_prop(df_search* self, df_prop_id key);
void df_search_clear_term_type(df_search* self, df_search_term_type term_type);
void df_search_clear_media_type(df_search* self);
void df_search_clear_date_properties(df_search* self);
void df_search_resolve_area(df_search* self, const df_map_location_area* area);
void df_search_remove_location_terms_below(df_search* self, df_location_level level);
void df_search_set_raw_text(df_search* self, dd_string raw);

/* Parsing and formatting */
dd_status df_search_parse_part(df_search* self, const struct df_search_part* part);
dd_status df_search_parse_from_input(const df_search* base, dd_string text, df_search* out);
dd_status df_search_parse_path(dd_string text, df_search* out);
dd_status df_search_parse(dd_string text, df_search* out);
dd_status df_search_parse_without_probing(dd_string text, df_search* out);
bool df_search_can_be_read_from(const df_search* self, dd_string text);

dd_string df_search_text(const df_search* self, dd_slice_u8 out);
dd_string df_search_format_terms(const df_search* self, dd_slice_u8 out);

/* ---- Term combination ---------------------------------------------------------------------------------------- */

typedef struct df_combine_ops
{
	void (*leaf)(void* ctx, const df_search_term* term, void* out_value);
	void (*and_into)(void* ctx, void* state, const void* value);
	void (*or_into)(void* ctx, void* state, const void* value);
	void (*identity)(void* ctx, void* out_value);
	void (*init_empty)(void* ctx, void* out_value);
	void (*free_value)(void* ctx, void* value);
	void (*move_value)(void* ctx, void* dst, void* src);
	size_t value_size;
	void* ctx;
} df_combine_ops;

/* Folds terms using AND/OR and parentheses into a bool or df_doc_set, as selected by value_size. */
dd_status df_combine_search_terms(const df_search_term* terms, size_t term_count, const df_combine_ops* ops,
                                  void* out_result);

/* ---- Metadata text field tables (shared with model_search_index) --------------------------------------------- */

typedef struct df_text_contains_field
{
	bool in_details; /* offset is in df_item_details, not df_item_metadata */
	size_t offset;
	df_prop_id key;
} df_text_contains_field;

typedef struct df_text_contains_field_view
{
	const df_text_contains_field* p;
	size_t len;
} df_text_contains_field_view;

typedef struct df_text_format_field
{
	df_prop_id key;
	dd_string (*format)(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out);
	uint64_t (*inputs)(const df_item_metadata* md, df_file_type_ref ft);
} df_text_format_field;

typedef struct df_text_format_field_view
{
	const df_text_format_field* p;
	size_t len;
} df_text_format_field_view;

typedef struct df_text_split_field
{
	bool in_details; /* offset is in df_item_details, not df_item_metadata */
	size_t offset;
	df_prop_id key;
	bool (*separator)(uint8_t c);
} df_text_split_field;

/* The text a field table's row names in md. */
static inline dd_string df_text_field_at(const df_item_metadata* md, bool in_details, size_t offset)
{
	const uint8_t* base = in_details ? (const uint8_t*)df_item_details_of(md) : (const uint8_t*)md;
	df_interned s;
	memcpy(&s, base + offset, sizeof s);
	return df_interned_text(s);
}

typedef struct df_text_split_field_view
{
	const df_text_split_field* p;
	size_t len;
} df_text_split_field_view;

df_text_contains_field_view df_text_contains_fields(void);
df_text_format_field_view df_text_format_fields(void);
df_text_split_field_view df_text_split_fields(void);

bool df_text_term_contains(const df_search_term* term, dd_string value);
/* text's NFC form, made in scratch, for search matching; empty when text is ASCII (already NFC). C++'s nfc_for_match. */
dd_string df_nfc_for_match(dd_string text, dd_arena* scratch);
bool df_text_term_same(const df_search_term* term, dd_string value);
bool df_text_term_equals_part(const df_search_term* term, dd_string part);
bool df_term_names_person(const df_search_term* term, dd_string name);
size_t df_find_name_word(dd_string name, dd_string query);

/* Appends df_faces_time_span entries to out_spans (df_array of df_faces_time_span). */
dd_status df_face_spans_found(const df_search* search, dd_string path, df_array* out_spans);

/* Case-folded 4-byte-per-codepoint key into out; returns DD_TOO_SMALL with *out_len needed if out is short. */
dd_status df_search_fold_key(dd_string text, dd_slice_u8 out, size_t* out_len);

/* ---- Date term keys ------------------------------------------------------------------------------------------ */

typedef struct df_date_term_keys
{
	int64_t original;
	int64_t created;
	int64_t modified;
} df_date_term_keys;

df_date_term_keys df_date_term_keys_of(df_date_parts_prop target, const struct df_index_file* file,
                                       const df_item_metadata* md);

/* ---- Search matcher ------------------------------------------------------------------------------------------ */

typedef struct df_search_matcher df_search_matcher;

typedef struct df_search_matcher
{
	df_search search;
	df_search_presence_mask required_presence;
	uint32_t now_days;
	struct df_location_cache* locations;
	df_array drive_labels;     /* df_drive_label */
	df_array resolved_centres; /* internal resolved_place entries */
	df_array attributed;       /* internal attributed_cell entries */
	df_gps_search_names gps_names;
	const struct df_overview* face_people;  /* retained */
	const struct df_roster* face_roster;    /* retained */
	df_array copy_groups;                   /* internal copy_group entries */
	df_search_matcher* on_this_day_matcher; /* owned, NULL when not related or no capture date */
	int32_t on_this_day_month;
	int32_t on_this_day_day;
	int32_t on_this_day_year;
	int64_t on_this_day_seconds_into_day;
	bool has_terms;
	bool need_metadata;
	bool can_match_folder;
	bool has_related;
} df_search_matcher;

/* Initializes matcher for s. now_days = 0 uses current UTC day. locations and roster may be NULL. */
dd_status df_search_matcher_init(df_search_matcher* self, const df_search* s, uint32_t now_days,
                                 struct df_location_cache* locations, const struct df_roster* roster);

/* Frees all resources held by matcher. */
void df_search_matcher_free(df_search_matcher* self);

void df_search_matcher_resolve_location_centres(df_search_matcher* self);
dd_status df_search_matcher_copy_groups(df_search_matcher* self, dd_string folder, dd_view_u32 groups);
df_gps df_search_matcher_resolved_centre(const df_search_matcher* self, dd_string name);
uint32_t df_search_matcher_resolved_place_id(const df_search_matcher* self, dd_string name);

bool df_search_matcher_can_contain(const df_search_matcher* self, df_search_presence_mask available_presence);

df_search_result df_search_matcher_match_term(df_search_matcher* self, dd_string folder_name,
                                              const struct df_index_file* file, const df_search_term* term);
df_search_result df_search_matcher_match_term_md(df_search_matcher* self, dd_string folder_name,
                                                 const struct df_index_file* file, const df_item_metadata* md,
                                                 const df_search_term* term);
df_search_result df_search_matcher_match_all_terms(df_search_matcher* self, dd_string folder_name,
                                                   const struct df_index_file* file);
df_search_result df_search_matcher_match_all_terms_md(df_search_matcher* self, dd_string folder_name,
                                                      const struct df_index_file* file, const df_item_metadata* md);

bool df_search_matcher_text_term_matches_folder(const df_search_matcher* self, const df_search_term* term,
                                                dd_string folder_name);
bool df_search_matcher_leaves_out_tree(const df_search_matcher* self, dd_string folder_name);

typedef void df_face_found_fn(void* ctx, dd_string path);
void df_search_matcher_for_each_face_named(const df_search_matcher* self, const df_search_term* term,
                                           const df_cancel* cancel, uint32_t generation, df_face_found_fn* found,
                                           void* ctx);

bool df_search_matcher_file_name_allowed(const df_search_matcher* self, dd_string folder, dd_string file,
                                         dd_string person);
dd_string df_search_matcher_canonical_person(const df_search_matcher* self, dd_string name);
bool df_search_matcher_date_key_matches(const df_search_matcher* self, const df_search_term* term, int64_t key);

bool df_search_matcher_evaluate_related(df_search_matcher* self, dd_string path, const struct df_index_file* file,
                                        df_related_match* out_match);
df_search_result df_search_matcher_match_item(df_search_matcher* self, dd_string path,
                                              const struct df_index_file* file);
df_search_result df_search_matcher_match_folder(df_search_matcher* self, dd_string folder_name, dd_string name);

/* ---- Helpers and occasions ----------------------------------------------------------------------------------- */

dd_status df_search_for_face(dd_string file, int32_t position, df_search* out);
bool df_folder_term_holds(const df_search_term* term, dd_string folder_name, dd_string name);

txt_day df_easter_sunday(int32_t year, bool orthodox);
bool df_is_occasion_day(df_occasion_type occasion, txt_day day);

typedef struct df_occasion_name
{
	df_occasion_type occasion;
	dd_string language;
	dd_string name;
} df_occasion_name;

df_occasion_type df_find_occasion(dd_string name);
dd_string df_occasion_display_name(df_occasion_type occasion, dd_string language);
dd_status df_occasions_named_from(dd_string prefix, dd_string language, df_array* out_names);
dd_string df_format_occasion_term(dd_string scope, dd_string name, dd_slice_u8 out);
bool df_occasion_search_for_word(dd_string word, df_search* out);
bool df_occasion_search_for_word_lang(dd_string word, dd_string language, df_search* out);

#ifdef __cplusplus
}
#endif

#endif
