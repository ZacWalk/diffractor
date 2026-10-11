// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: File indexing engine and duplicate detection. Scans folders, maintains item index,
// calculates summaries, and identifies duplicate files by name, date, and CRC; plans the thumbnails a
// view wants made from their files. df_search_counter counts many searches - sidebar rows, address-box
// predictions - against one listing of the index.

#ifndef DF_MODEL_INDEX_H
#define DF_MODEL_INDEX_H

#include "df_async.h"
#include "df_base.h"
#include "libdesktop/sys/sync.h"
#include "model_items.h"
#include "model_postings.h"
#include "app_settings.h"
#include "model_db.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/wildcard.h"
#include "model_search.h"
#include "util_text.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_search_part;
struct df_location_cache;
struct df_database;
struct df_face_search;
struct df_explore_sample;
struct df_explore_request;
struct df_search_index;
struct df_search_index_evaluator;

/* ---- Content revision and perceptual hash requests ----------------------------------------------------------- */

/* The content identity a hash was computed against. A checksum or picture hash describes the bytes
   that were read, so publishing one against a path alone attaches it to whatever occupies that path
   when the work finishes. A file replaced while it was being hashed is a different file at the same
   name, and giving it the old hash reports it as a copy of what the previous content matched. */
typedef struct df_index_file_revision
{
	int64_t modified; /* sys time, UTC */
	uint64_t size;
} df_index_file_revision;

static inline df_index_file_revision df_index_file_revision_of(const df_index_file* file)
{
	df_index_file_revision r;
	r.modified = file->file_modified;
	r.size = file->size;
	return r;
}

static inline bool df_index_file_revision_eq(df_index_file_revision a, df_index_file_revision b)
{
	return a.modified == b.modified && a.size == b.size;
}

/* One file the predictions walk wants a picture hash for, with the revision it was wanted at. */
typedef struct df_phash_request
{
	dd_string path; /* interned */
	df_index_file_revision revision;
} df_phash_request;

typedef struct df_phash_result
{
	dd_string path; /* interned */
	df_index_file_revision revision;
	df_phash_rotations rotations;
	/* False for a file the crash list skips: its refusal is published but not stored, so the release
	   line that drops the file from that list decodes it again. */
	bool persist;
} df_phash_result;

/* ---- Database write records ---------------------------------------------------------------------------------- */

/* A write of metadata alone that Diffractor made, from the modified time and orientation the file had to those it
   has: a face record current at the first is stamped with the second, and turned with the picture where its
   orientation alone changed (docs/faces.md#32-the-scan). */

typedef struct df_db_item_view
{
	const df_db_item* p;
	size_t len;
} df_db_item_view;

typedef struct df_key_val
{
	dd_string key; /* interned */
	dd_string val; /* interned */
} df_key_val;

int32_t df_key_val_cmp(const df_key_val* a, const df_key_val* b);
bool df_key_val_eq(const df_key_val* a, const df_key_val* b);
uint64_t df_key_val_hash(const df_key_val* r);

/* ---- Index statistics and progress --------------------------------------------------------------------------- */

typedef struct df_index_database_stats
{
	uint64_t size;
	char path[DF_PATH_CAP];
} df_index_database_stats;

typedef struct df_index_statistic
{
	int32_t index_folder_count;
	int32_t index_item_remaining;
	int32_t items_saved;
	int32_t thumbs_saved;

	int32_t media_item_count;
	int32_t picture_item_count;
	/* docs/faces.md#31-turning-it-on-and-off: the collection's videos, as face search reads them. */
	int32_t video_item_count;
	int32_t index_item_count;
	int32_t indexed_dup_folder_count;
	int32_t indexed_max_compare_count;
	int32_t indexed_crc_count;
	/* Perceptual hashes the collection holds. Uninvited counts the ones whose picture shares its
	   capture time with nothing, so it should stay near zero. */
	int32_t indexed_phash_count;
	int32_t indexed_phash_declined_count;
	int32_t indexed_phash_uninvited_count;

	int32_t index_load_ms;
	int32_t predictions_ms;
	int32_t count_matches_ms;

	/* The search index as last published: what it holds and what reading it cost. */
	int32_t search_index_docs;
	int32_t search_index_build_ms;
	size_t search_index_bytes;

	int32_t scan_items_ms;
	int32_t update_presence_ms;

	/* Published on the database thread and copied by readers under this lock. */
	sys_mutex database_size_lock;
	df_index_database_stats database;
} df_index_statistic;

typedef struct df_index_progress_snapshot
{
	df_shared shared; /* kind DF_SHARED_INDEX_PROGRESS_SNAPSHOT */
	int32_t index_item_count;
	int32_t index_item_remaining;
} df_index_progress_snapshot;

typedef struct df_index_progress
{
	int32_t index_item_count;
	int32_t index_item_remaining;
} df_index_progress;

/* ---- Immutable folder set ------------------------------------------------------------------------------------ */

typedef struct df_folder_set
{
	df_shared shared; /* kind DF_SHARED_FOLDER_SET */
	df_array folders; /* dd_string (interned) */
	df_hash by_key;   /* df_item_key(folder) -> index in folders */
} df_folder_set;

df_folder_set* df_folder_set_make(dd_view_string folders);
const df_folder_set* df_folder_set_retain(const df_folder_set* s);
void df_folder_set_release(const df_folder_set* s);
bool df_folder_set_contains(const df_folder_set* s, dd_string folder);

/* ---- Folder table (df_index_items) --------------------------------------------------------------------------- */

enum
{
	DF_INDEX_FOLDER_CHUNK_CAP = 256
};

typedef struct df_index_folder_entry
{
	dd_string path;      /* interned */
	df_shared_slot slot; /* holds const df_index_folder* */
	bool occupied;
} df_index_folder_entry;

typedef struct df_index_folder_chunk
{
	df_index_folder_entry entries[DF_INDEX_FOLDER_CHUNK_CAP];
} df_index_folder_chunk;

typedef struct df_index_folder_snapshot
{
	const df_index_folder* folder; /* retained; caller releases with df_index_folder_release */
	uint64_t content_revision;
} df_index_folder_snapshot;

typedef struct df_index_folder_pair
{
	dd_string path;                /* interned */
	const df_index_folder* folder; /* retained */
} df_index_folder_pair;

typedef struct df_index_folder_pair_view
{
	const df_index_folder_pair* p;
	size_t len;
} df_index_folder_pair_view;

void df_index_folder_pair_array_free(df_array* pairs);

/* Chunked folder table keyed by df_item_key(path). Structure (adding/removing folders) is changed under rw
   exclusively; readers look up an entry under rw shared, load its df_shared_slot (retaining the immutable
   df_index_folder block), and release rw before reading the block. */
typedef struct df_index_items
{
	sys_mutex rw;
	df_hash by_key;        /* df_item_key(path) -> uint64_t entry index */
	df_array chunks;       /* df_index_folder_chunk* */
	df_array free_indices; /* uint64_t */
	size_t next_index;
	size_t count;
	uint64_t last_search_revision; /* under rw; not reset when folders are erased or cleared */
} df_index_items;

void df_index_items_init(df_index_items* items);
void df_index_items_free(df_index_items* items);
void df_index_items_clear(df_index_items* items);

/* Returns retained folder and its content_revision (or NULL, 0). Caller releases with df_index_folder_release.
   Any thread. */
df_index_folder_snapshot df_index_items_find_snapshot(df_index_items* items, dd_string folder);
const df_index_folder* df_index_items_find(df_index_items* items, dd_string folder);

/* Publishes an unpublished block i with a fresh search revision, or stores NULL. Any thread. */
void df_index_items_replace(df_index_items* items, dd_string folder_path, df_index_folder* i);

/* As replace, but only while folder_path still holds expected at expected_content_revision. Returns the retained
   block held by the index afterwards; caller releases with df_index_folder_release. */
const df_index_folder* df_index_items_replace_if(df_index_items* items, dd_string folder_path,
                                                 const df_index_folder* expected, uint64_t expected_content_revision,
                                                 df_index_folder* i);

/* Callback for df_index_items_update_folder: mutates clone in place before it is published. Return true to publish
   the clone, false to discard it. */
typedef bool df_index_folder_update_fn(void* ctx, df_index_folder* clone);

/* Clones the current folder block for folder_path, runs fn(ctx, clone), and if fn returns true, increments
   content_revision, assigns a fresh search_revision if searchable, publishes the clone, and returns true. */
bool df_index_items_update_folder(df_index_items* items, dd_string folder_path, df_index_folder_update_fn* fn,
                                  void* ctx, bool searchable);

/* Callback for df_index_items_update_file: mutates file inside clone. Return true to publish. */
typedef bool df_index_file_update_fn(void* ctx, df_index_folder* clone, df_index_file* file);

/* Clones the folder holding path, locates path's file, runs fn(ctx, clone, file), and publishes if fn returns true. */
bool df_index_items_update_file(df_index_items* items, dd_string path, df_index_file_update_fn* fn, void* ctx,
                                bool searchable);

/* Publishes an unpublished candidate if folder_path is absent, returning the retained block in the index. */
const df_index_folder* df_index_items_find_or_create(df_index_items* items, dd_string folder_path,
                                                     df_index_folder* candidate);

/* Erases each folder in folders and everything indexed beneath it. */
void df_index_items_erase(df_index_items* items, dd_view_string folders);

/* Appends df_index_folder_pair (each folder retained) to out_pairs (initialized df_array of df_index_folder_pair).
   Caller frees with df_index_folder_pair_array_free. */
dd_status df_index_items_all_folders(df_index_items* items, df_array* out_pairs);

/* ---- Duplicate matching rules -------------------------------------------------------------------------------- */

/* Hamming distance across 63 meaningful bits. Every hash sets 31 of them, so 6 is the loosest setting. */
enum
{
	DF_MAX_DUPLICATE_PHASH_DISTANCE = 6
};

static inline bool df_picture_shape_close(ld_size left, ld_size right)
{
	const double mcu_block = 16.0;
	const double left_aspect = (double)left.width / (double)left.height;
	const double right_aspect = (double)right.width / (double)right.height;
	const int32_t min_l = left.width < left.height ? left.width : left.height;
	const int32_t min_r = right.width < right.height ? right.width : right.height;
	const int32_t shortest = min_l < min_r ? min_l : min_r;
	const double tolerance = mcu_block / (double)shortest + 0.01;
	const double max_aspect = left_aspect > right_aspect ? left_aspect : right_aspect;
	return fabs(left_aspect - right_aspect) <= max_aspect * tolerance;
}

static inline bool df_same_picture_shape(ld_size a, ld_size b, bool allow_swap)
{
	if (a.width <= 0 || a.height <= 0 || b.width <= 0 || b.height <= 0)
	{
		return true;
	}
	if (df_picture_shape_close(a, b))
	{
		return true;
	}
	if (allow_swap)
	{
		ld_size swapped = {b.height, b.width};
		return df_picture_shape_close(a, swapped);
	}
	return false;
}

static inline df_copy_grade df_dup_match_grade(const df_index_file* file, const df_index_file* other_file)
{
	if (file->crc32c != 0 && file->size == other_file->size && file->crc32c == other_file->crc32c)
	{
		return DF_COPY_GRADE_IDENTICAL;
	}

	const bool name_match = txt_icmp(df_interned_text(file->name), df_interned_text(other_file->name)) == 0;

	if (name_match && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_AV) && file->size == other_file->size)
	{
		return DF_COPY_GRADE_SAME_FILE;
	}

	return (name_match && df_index_file_created(file) == df_index_file_created(other_file)) ? DF_COPY_GRADE_SAME_FILE
	                                                                                        : DF_COPY_GRADE_NONE;
}

static inline bool df_is_dup_match(const df_index_file* file, const df_index_file* other_file)
{
	return df_dup_match_grade(file, other_file) != DF_COPY_GRADE_NONE;
}

static inline df_copy_grade df_dup_match_grade_item(const df_index_file* file, const df_item* other_file)
{
	if (file->crc32c != 0 && file->size == other_file->size && file->crc32c == other_file->crc32c)
	{
		return DF_COPY_GRADE_IDENTICAL;
	}

	const bool name_match = txt_icmp(df_interned_text(file->name), other_file->name) == 0;

	if (name_match && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_AV) && file->size == other_file->size)
	{
		return DF_COPY_GRADE_SAME_FILE;
	}

	return (name_match && df_index_file_created(file) == other_file->media_created) ? DF_COPY_GRADE_SAME_FILE
	                                                                                : DF_COPY_GRADE_NONE;
}

static inline bool df_is_dup_match_item(const df_index_file* file, const df_item* other_file)
{
	return df_dup_match_grade_item(file, other_file) != DF_COPY_GRADE_NONE;
}

typedef struct df_dup_match_result
{
	int32_t rank;
	df_copy_grade grade;
} df_dup_match_result;

static inline bool df_dup_match_matched(df_dup_match_result r)
{
	return r.grade != DF_COPY_GRADE_NONE;
}

static inline df_dup_match_result df_dup_match(const df_related_info* file, const df_index_file* other_file)
{
	const df_duplicate_info other_dups = other_file->duplicates;

	if (file->exact_group != 0 && file->exact_group == other_file->exact_duplicate_group)
	{
		df_dup_match_result r;
		r.rank = 0;
		r.grade = (other_dups.grade == DF_COPY_GRADE_NONE)
		              ? DF_COPY_GRADE_SAME_FILE
		              : df_strongest_copy_grade((df_copy_grade)other_dups.grade, DF_COPY_GRADE_SAME_FILE);
		return r;
	}

	if (file->crc32c != 0 && file->size == other_file->size && file->crc32c == other_file->crc32c)
	{
		df_dup_match_result r = {0, DF_COPY_GRADE_IDENTICAL};
		return r;
	}

	if (txt_icmp(file->name, df_interned_text(other_file->name)) == 0)
	{
		if (file->ft != NULL && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_AV) && file->size != 0 &&
		    other_file->size != 0 && file->size == other_file->size)
		{
			df_dup_match_result r = {1, DF_COPY_GRADE_SAME_FILE};
			return r;
		}

		const int64_t created = df_related_info_created(file);
		if (df_date_is_valid(created) && created == df_index_file_created(other_file))
		{
			df_dup_match_result r = {2, DF_COPY_GRADE_SAME_FILE};
			return r;
		}
	}

	const df_phash_rotations other_hashes = df_index_file_phash(other_file);
	if (file->ft != NULL && other_file->ft != NULL && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP) &&
	    df_file_type_has_trait(other_file->ft, DF_FILE_TRAIT_BITMAP) &&
	    df_related_info_created(file) == df_index_file_created(other_file) && df_phash_is_usable(file->phash.h[0]) &&
	    other_file->has_phash && df_phash_is_usable(other_hashes.h[0]) && !file->duplicate_crowded &&
	    !other_dups.same_picture_crowded &&
	    df_same_picture_shape(file->dimensions,
	                          other_file->has_metadata ? df_item_metadata_dimensions(&other_file->metadata)
	                                                   : (ld_size){0, 0},
	                          true) &&
	    df_phash_rotations_distance(file->phash.h[0], other_hashes) <= DF_MAX_DUPLICATE_PHASH_DISTANCE)
	{
		df_dup_match_result r = {3, DF_COPY_GRADE_SAME_PICTURE};
		return r;
	}

	df_dup_match_result none = {-1, DF_COPY_GRADE_NONE};
	return none;
}

static inline int32_t df_dup_match_rank(const df_related_info* file, const df_index_file* other_file)
{
	const df_dup_match_result result = df_dup_match(file, other_file);
	return df_dup_match_matched(result) ? result.rank : -1;
}

static inline bool df_is_dup_match_related(const df_related_info* file, const df_index_file* other_file)
{
	return df_dup_match_matched(df_dup_match(file, other_file));
}

/* ---- Histograms and metadata summaries ----------------------------------------------------------------------- */

typedef struct df_location_group
{
	dd_string name;    /* interned */
	dd_string state;   /* interned */
	dd_string country; /* interned */
	uint32_t count;
	ld_point loc;
	double latitude_sum;
	double longitude_sum;
} df_location_group;

static inline df_gps df_location_group_centroid(const df_location_group* g)
{
	return g->count == 0 ? df_gps_empty() : df_gps_make(g->latitude_sum / g->count, g->longitude_sum / g->count);
}

typedef struct df_index_histograms
{
	df_shared shared; /* kind DF_SHARED_INDEX_HISTOGRAMS */
	df_file_group_histogram file_types;
	dd_string group_pictures[DF_FILE_GROUP_MAX_COUNT];
	uint8_t group_picture_ranks[DF_FILE_GROUP_MAX_COUNT];
	df_date_histogram dates;
	df_location_heat_map locations;
	double* location_latitude_sums;
	double* location_longitude_sums;
	double* location_min_latitudes;
	double* location_min_longitudes;
	double* location_max_latitudes;
	double* location_max_longitudes;
	df_array location_groups; /* df_location_group_entry */
	df_hash location_by_id;   /* uint64_t id -> index in location_groups */
	int32_t year;
} df_index_histograms;

df_index_histograms* df_index_histograms_make(void);
df_index_histograms* df_index_histograms_copy(const df_index_histograms* src);
const df_index_histograms* df_index_histograms_retain(const df_index_histograms* h);
void df_index_histograms_release(const df_index_histograms* h);

void df_index_histograms_record(df_index_histograms* h, const struct df_location_cache* locations,
                                const df_index_file* file, dd_string path);
dd_status df_index_histograms_map_locations(const df_index_histograms* h, int32_t cell_span, df_array* out_areas);
bool df_index_histograms_find_map_location(const df_index_histograms* h, dd_string name,
                                           struct df_location_cache* locations, df_gps default_location,
                                           df_map_location_area* out_area);

typedef struct df_prop_text_summary_entry
{
	dd_string text; /* interned */
	df_file_group_histogram counts;
} df_prop_text_summary_entry;

typedef struct df_prop_text_summary
{
	df_array entries; /* df_prop_text_summary_entry */
	df_hash by_key;   /* df_hash_string_nocase(text) -> index in entries */
} df_prop_text_summary;

/* What the sidebar can list of music, films and television. */
typedef enum df_index_media_kind
{
	DF_INDEX_ARTISTS,
	DF_INDEX_ALBUMS,
	DF_INDEX_GENRES,
	DF_INDEX_SHOWS,
	DF_INDEX_MEDIA_KINDS
} df_index_media_kind;

typedef struct df_tag_companion_entry
{
	dd_string tag;   /* interned */
	df_array counts; /* df_tag_companion_count */
} df_tag_companion_entry;

typedef struct df_index_metadata_summary
{
	df_shared shared;         /* kind DF_SHARED_INDEX_METADATA_SUMMARY */
	df_array distinct_genres; /* dd_string (interned) */
	df_hash distinct_genres_by_key;
	df_text_word_counts distinct_words;
	df_array sorted_words; /* dd_string (interned), sorted by txt_icmp */
	df_trigram_index word_trigrams;

	df_prop_text_summary distinct_tags;
	df_array tag_companions; /* df_tag_companion_entry */
	df_hash tag_companions_by_key;
	df_prop_text_summary distinct_labels;
	df_file_group_histogram distinct_ratings[6];
	df_prop_text_summary distinct_people;
	df_prop_text_summary distinct_media[DF_INDEX_MEDIA_KINDS];
} df_index_metadata_summary;

df_index_metadata_summary* df_index_metadata_summary_make(void);
const df_index_metadata_summary* df_index_metadata_summary_retain(const df_index_metadata_summary* s);
void df_index_metadata_summary_release(const df_index_metadata_summary* s);

/* Pure prefix lookup over sorted_terms (sorted by txt_icmp). Writes [lo, hi) range into *out_lo and *out_hi. */
void df_word_prefix_range(dd_view_string sorted_terms, dd_string query, size_t* out_lo, size_t* out_hi);

typedef struct df_index_summary
{
	df_index_roots roots;
	df_array roots_without_subfolders; /* dd_string (interned) */
	df_array library_kinds;            /* df_library_type_entry */
	const df_folder_set* distinct_folders;
	const df_folder_set* distinct_other_folders;
	const df_folder_set* distinct_prime_folders;
	const df_index_metadata_summary* metadata;
	const df_index_histograms* histograms;
	const struct df_search_index* search_index;
} df_index_summary;

/* ---- Location matrix and suggestions ------------------------------------------------------------------------- */

typedef enum df_location_matrix_projection
{
	DF_LOCATION_MATRIX_WEB_MERCATOR = 0,
	DF_LOCATION_MATRIX_HEAT_MAP
} df_location_matrix_projection;

typedef struct df_location_matrix_params
{
	int32_t zoom;
	int32_t cell_size;
	double min_latitude;
	double min_longitude;
	double max_latitude;
	double max_longitude;
	df_location_matrix_projection projection;
	int32_t area_cell_span;
} df_location_matrix_params;

static inline df_location_matrix_params df_location_matrix_params_default(void)
{
	df_location_matrix_params p;
	p.zoom = 16;
	p.cell_size = 44;
	p.min_latitude = -85.05112878;
	p.min_longitude = -180.0;
	p.max_latitude = 85.05112878;
	p.max_longitude = 180.0;
	p.projection = DF_LOCATION_MATRIX_WEB_MERCATOR;
	p.area_cell_span = 1;
	return p;
}

bool df_location_matrix_params_contains(const df_location_matrix_params* p, df_gps coordinate);
ld_point df_location_matrix_params_cell(const df_location_matrix_params* p, df_gps coordinate);

typedef struct df_location_matrix_cell
{
	ld_point index;
	dd_string representative_path; /* interned */
	df_gps centroid;
	uint32_t count;
	double latitude_sum;
	double longitude_sum;
	double min_latitude;
	double min_longitude;
	double max_latitude;
	double max_longitude;
} df_location_matrix_cell;

typedef struct df_location_matrix
{
	df_location_matrix_params params;
	df_array cells; /* df_location_matrix_cell */
	df_hash cell_lookup;
	df_array representative_ranks; /* uint8_t */
} df_location_matrix;

void df_location_matrix_init(df_location_matrix* m, const df_location_matrix_params* params);
void df_location_matrix_free(df_location_matrix* m);
dd_status df_location_matrix_add(df_location_matrix* m, dd_string path, df_gps coordinate, bool can_thumbnail,
                                 int32_t rating);
dd_status df_location_matrix_finalize(df_location_matrix* m);

typedef struct df_dated_location
{
	int64_t created;
	df_gps coordinate;
	dd_string path; /* interned */
} df_dated_location;

typedef struct df_unplaced_item
{
	dd_string path; /* interned */
	int64_t created;
	int64_t gap_s;
} df_unplaced_item;

typedef struct df_location_suggestion
{
	df_dated_location located;
	df_array items; /* df_unplaced_item */
} df_location_suggestion;

void df_location_suggestion_free(df_location_suggestion* s);

dd_status df_suggest_locations(df_array* items, const df_array* located, int64_t max_gap_s, df_array* out_suggestions);

static const int64_t DF_NEARBY_PLACE_GAP_S = 15 * 60;

typedef struct df_nearby_item
{
	dd_string path; /* interned */
	int64_t created;
	df_gps coordinate;
	bool can_place;
} df_nearby_item;

dd_status df_suggest_nearby_places(const df_array* given, df_array* located, const df_hash* placed_keys,
                                   int64_t max_gap_s, df_array* out_suggestions);

/* ---- Collection membership rules ----------------------------------------------------------------------------- */

bool df_collection_takes_subfolders(const df_index_roots* roots, const df_array* without_subfolders, dd_string folder);
bool df_collection_includes_folder(const df_index_roots* roots, const df_array* without_subfolders, dd_string folder);

typedef struct df_folder_scan_item
{
	dd_string folder; /* interned */
	df_index_file item;
} df_folder_scan_item;

/* ---- Search execution, query items, scan requests ------------------------------------------------------------ */

typedef enum df_search_execution
{
	DF_SEARCH_EXECUTION_AUTOMATIC = 0,
	DF_SEARCH_EXECUTION_SCAN
} df_search_execution;

typedef struct df_index_search_context
{
	df_array folders; /* df_index_folder_pair */
	bool has_evaluator;
	struct df_search_index_evaluator* evaluator; /* heap-allocated via df_alloc() when has_evaluator */
} df_index_search_context;

typedef enum df_query_item_kind
{
	DF_QUERY_ITEM_FILE = 0,
	DF_QUERY_ITEM_FOLDER,
	DF_QUERY_ITEM_EXISTING
} df_query_item_kind;

typedef struct df_query_item
{
	df_query_item_kind kind;
	dd_string path; /* interned */
	df_index_file file;
	dd_string folder_path;         /* interned */
	const df_index_folder* folder; /* retained */
	df_search_result match;
} df_query_item;

void df_query_item_array_free(df_array* items);

typedef enum df_surface_handoff
{
	DF_SURFACE_HANDOFF_NONE = 0,
	DF_SURFACE_HANDOFF_PACKED,
	DF_SURFACE_HANDOFF_PLANAR
} df_surface_handoff;

typedef struct df_item_scan_request
{
	uint64_t item_key;
	dd_string path;   /* interned */
	dd_string folder; /* interned */
	df_file_type_ref file_type;
	bool is_folder;
	bool load_thumbnail;
	bool thumbnail_needed;
	bool had_thumbnail;
	uint64_t thumbnail_generation;
	df_surface_handoff handoff;
} df_item_scan_request;

void df_thumbnail_result_free(df_thumbnail_result* r);

typedef struct df_validate_folder_result
{
	const df_index_folder* folder; /* retained; caller releases with df_index_folder_release */
	bool was_updated;
	bool enumeration_failed;
	bool deferred;
} df_validate_folder_result;

/* ---- df_index_state ------------------------------------------------------------------------------------------ */

typedef struct df_pending_face_restamp
{
	uint64_t key;
	dd_string path; /* interned */
	int64_t from;
	dd_orientation orientation_from;
	dd_orientation orientation_to;
	int64_t written_ms;
} df_pending_face_restamp;

typedef struct df_deferred_validation
{
	uint64_t key;
	dd_string folder; /* interned */
	bool rescan;
} df_deferred_validation;

typedef struct df_write_claim
{
	uint64_t key;
	dd_string path; /* interned */
	int32_t count;
} df_write_claim;

typedef struct df_visible_thumbnail_plan
{
	sys_mutex mutex;
	df_array pending; /* df_item_scan_request */
	size_t head;
	bool pump_queued;
	uint32_t decodes;
	uint64_t decode_bytes;
	uint32_t taken;
	bool regroup;
} df_visible_thumbnail_plan;

typedef struct df_index_state
{
	sys_mutex summary_rw;
	df_index_items items;
	df_index_summary summary;
	uint64_t summary_generation;

	uint64_t predictions_generation;
	uint64_t predictions_made;
	sys_mutex predictions_lock;
	uint32_t phash_batches;      /* atomic via sys_atomic_*_u32 */
	uint32_t duplicates_changed; /* atomic via sys_atomic_*_u32 */
	uint32_t duplicates_settled; /* atomic via sys_atomic_*_u32 */

	uint64_t search_index_generation;
	uint32_t offline_thumbnail_batch; /* atomic via sys_atomic_*_u32 */

	df_handoff_queue db_writes; /* df_item_db_write */

	uint32_t cache_items_loaded; /* atomic via sys_atomic_*_u32 */
	sys_event cache_loaded_event;
	uint32_t folders_indexed;               /* atomic via sys_atomic_*_u32 */
	uint32_t collection_discovery_complete; /* atomic via sys_atomic_*_u32 */
	struct df_location_cache* locations;
	uint32_t fully_loaded;     /* atomic via sys_atomic_*_u32 */
	uint32_t rederive_pending; /* atomic via sys_atomic_*_u32 */

	/* UI thread only: paths a writer currently holds and deferred modified scans. */
	df_array write_claims; /* df_write_claim */
	df_hash write_claims_by_key;
	df_item_set deferred_modified_scans;

	struct df_face_search* faces;

	sys_mutex face_restamps_rw;
	df_array face_restamps; /* df_pending_face_restamp */
	df_hash face_restamps_by_key;
	uint32_t has_face_restamps; /* atomic via sys_atomic_*_u32 */

	sys_mutex deferred_validations_rw;
	df_array deferred_validations; /* df_deferred_validation */
	df_hash deferred_validations_by_key;

	uint32_t scanning_items;     /* atomic via sys_atomic_*_u32 */
	uint32_t thumbnailing_items; /* atomic via sys_atomic_*_u32 */
	uint32_t detecting;          /* atomic via sys_atomic_*_u32 */
	uint32_t indexing;           /* atomic via sys_atomic_*_u32 */
	uint32_t searching;          /* atomic via sys_atomic_*_u32 */

	df_index_statistic stats;
	df_shared_slot indexing_progress; /* holds const df_index_progress_snapshot* */
	df_latest presence_request;       /* the newest presence request, for DF_QUEUE_INDEX_PRESENCE_SINGLE */

	df_visible_thumbnail_plan visible_plan;
	const void* visible_plan_owner;
	df_array visible_plan_order; /* uint64_t item keys */
} df_index_state;

void df_index_state_init(df_index_state* self, struct df_location_cache* locations);
void df_index_state_free(df_index_state* self);
void df_index_state_init_item_index(df_index_state* self);
void df_index_state_reset(df_index_state* self);

void df_index_state_invalidate_view(const df_index_state* self, uint32_t invalid);

/* ---- Visits, face hooks, and DB handoff --------------------------------------------------------------------- */

typedef void df_visit_picture_fn(void* ctx, dd_string path, const df_index_file* file, bool video);
void df_index_state_visit_collection_pictures(df_index_state* self, bool photos, bool videos,
                                              df_visit_picture_fn* visit, void* ctx);
void df_index_state_save_face_record(df_index_state* self, dd_string path, dd_view_u8 record, uint64_t session);
void df_index_state_paths_moved_files(df_index_state* self, df_folder_move_view files);
void df_index_state_paths_moved_folders(df_index_state* self, df_folder_move_view folders);
int32_t df_index_state_face_threads(void);

/* The database's thread reports the cache's load - loaded, or none to load - and the collection's walk waits for it:
   a walk that ran ahead of the load would write back folders the load had yet to fill and scan them all again. */
void df_index_state_cache_load_complete(df_index_state* self);
/* Waits for df_index_state_cache_load_complete; false when the application closes first. */
bool df_index_state_wait_cache_loaded(df_index_state* self);
void df_index_state_merge_folder(df_index_state* self, dd_string folder_path, df_db_item_view items);
void df_index_state_take_db_writes(df_index_state* self, df_array* out_writes);
void df_index_state_record_item_saved(df_index_state* self);
void df_index_state_record_thumb_saved(df_index_state* self);
void df_index_state_set_database_stats(df_index_state* self, uint64_t size, dd_string path);
void df_index_state_get_database_stats(df_index_state* self, df_index_database_stats* out);
void df_index_state_set_load_ms(df_index_state* self, int32_t ms);
struct df_face_search* df_index_state_faces(df_index_state* self);
void df_index_state_searching_inc(df_index_state* self);
void df_index_state_searching_dec(df_index_state* self);
bool df_index_state_is_indexing(const df_index_state* self);

/* ---- Batched DB writes --------------------------------------------------------------------------------------- */

enum
{
	DF_DB_WRITE_BATCH_MAX_PENDING = 64
};

typedef struct df_db_write_batch
{
	df_index_state* index;
	df_array writes; /* df_item_db_write */
} df_db_write_batch;

void df_db_write_batch_init(df_db_write_batch* batch, df_index_state* index);
void df_db_write_batch_add(df_db_write_batch* batch, df_item_db_write* write);
void df_db_write_batch_flush(df_db_write_batch* batch);
void df_db_write_batch_free(df_db_write_batch* batch);

/* ---- Queries, search, and search index ----------------------------------------------------------------------- */

bool df_index_state_is_collection_search(df_index_state* self, const df_search* search);
void df_index_state_make_search_context(df_index_state* self, df_search_execution execution,
                                        df_index_search_context* out);
void df_index_search_context_free(df_index_search_context* ctx);

/* Retains the current search index under summary_rw; the caller releases its snapshot. */
const struct df_search_index* df_index_state_search_index(df_index_state* self);
void df_index_state_update_search_index(df_index_state* self);
void df_index_state_queue_update_search_index(df_index_state* self);
bool df_index_state_matches_collection_search(df_index_state* self, df_search_matcher* matcher, dd_string path);

/* The query calls back once, with everything it found, then frees its results and releases their folder snapshots.
   To take ownership, move the array, reinitialise results, and ultimately release the moved array with
   df_query_item_array_free. */
typedef void df_query_items_callback_fn(void* ctx, df_array* results, bool complete);
void df_index_state_query_items(df_index_state* self, const df_search* search, df_query_items_callback_fn* callback,
                                void* ctx, const df_cancel* cancel, uint32_t cancel_gen, df_search_execution execution);
dd_status df_index_state_materialize_query_items(df_index_state* self, const df_array* query_items,
                                                 const df_listing* existing, df_item_set* out_set);

df_file_group_histogram df_index_state_count_matches(df_index_state* self, const df_search* search,
                                                     const df_cancel* cancel, uint32_t cancel_gen,
                                                     df_search_execution execution);
dd_status df_index_state_years_of_matches(df_index_state* self, const df_search* search, const df_cancel* cancel,
                                          uint32_t cancel_gen, df_array* out_years);
dd_status df_index_state_paths_of_matches(df_index_state* self, const df_search* search, const df_cancel* cancel,
                                          uint32_t cancel_gen, df_array* out_paths);
void df_index_state_scope_explore_request(df_index_state* self, struct df_explore_request* request,
                                          const df_cancel* cancel, uint32_t cancel_gen);

/* ---- Lookups and summaries ----------------------------------------------------------------------------------- */

bool df_index_state_find_item(df_index_state* self, dd_string id, df_index_file* out);
bool df_index_state_find_scanned_item(df_index_state* self, dd_string id, df_index_file* out);

df_file_group_histogram df_index_state_label_summary(df_index_state* self, dd_string label);
df_file_group_histogram df_index_state_tag_summary(df_index_state* self, dd_string tag);
df_file_group_histogram df_index_state_media_summary(df_index_state* self, df_index_media_kind kind, dd_string text);
df_file_group_histogram df_index_state_rating_summary(df_index_state* self, int32_t rating);
df_file_group_histogram df_index_state_person_summary(df_index_state* self, dd_string name);

void df_index_state_update_predictions(df_index_state* self);
void df_index_state_update_summary(df_index_state* self, uint64_t generation);
df_index_progress df_index_state_indexing_progress(df_index_state* self);

/* ---- Folder validation and scanning ------------------------------------------------------------------------------ */

df_validate_folder_result df_index_state_validate_folder(df_index_state* self, dd_string folder_path,
                                                         bool refresh_from_file_system, int64_t timestamp);

void df_index_state_apply_scan_result(df_index_state* self, const df_index_folder* folder, dd_string file_path,
                                      const df_file_scan_result* sr, int64_t now, int64_t thumbnail_version,
                                      bool load_thumb, bool thumbnail_needed, bool had_thumbnail, uint64_t item_key,
                                      bool publish_to_item, bool publish_item_update_immediately,
                                      bool invalidate_summary, df_db_write_batch* writes, bool clear_existing_hashes,
                                      uint64_t thumbnail_generation, df_surface_handoff handoff);

void df_index_state_scan_item(df_index_state* self, const df_index_folder* folder, dd_string file_path,
                              bool load_thumbnails, bool thumbnail_needed, bool had_thumbnail, bool scan_if_offline,
                              uint64_t item_key, bool publish_to_item, df_file_type_ref ft, bool force,
                              bool publish_item_update_immediately, bool invalidate_summary, df_db_write_batch* writes,
                              uint64_t thumbnail_generation);

void df_index_state_scan_listed_item(df_index_state* self, const df_item* item, bool load_thumb, bool scan_if_offline);

void df_index_state_apply_scan_now(df_index_state* self, const df_item_scan_request* request,
                                   const df_file_scan_result* sr, bool coherent, int64_t known_modified,
                                   bool metadata_only);
bool df_index_state_apply_write_scan(df_index_state* self, const df_item_scan_request* request,
                                     const df_file_update_result* result, bool metadata_only);
df_rescan_spec df_index_state_make_rescan_spec(const df_item_scan_request* request, dd_string xmp_sidecar,
                                               bool want_image, bool want_handle);

void df_index_state_scan_offline_item(df_index_state* self, const df_index_folder* folder, dd_string file_path,
                                      bool thumbnail_needed, uint64_t item_key, bool publish_to_item,
                                      const df_index_file* file, int64_t now, bool invalidate_summary,
                                      uint64_t thumbnail_generation);

bool df_index_state_needs_scan(df_index_state* self, const df_item* item);
bool df_index_state_is_in_collection(df_index_state* self, dd_string folder);

bool df_index_state_finding_duplicates(df_index_state* self);
void df_index_state_duplicates_listed_empty(df_index_state* self);

void df_index_state_index_folders(df_index_state* self, const df_cancel* cancel, uint32_t cancel_gen,
                                  bool scan_collection);
void df_index_state_index_roots(df_index_state* self, const df_index_roots* roots, dd_view_string without_subfolders);
bool df_index_state_library_kinds(df_index_state* self, df_library_type_entry_view kinds);
df_library_kind df_index_state_library_kind_of(df_index_state* self, dd_string folder);
bool df_index_state_rederive_name_values(df_index_state* self, const df_cancel* cancel, uint32_t cancel_gen);
void df_index_state_scan_uncached(df_index_state* self, const df_cancel* cancel, uint32_t cancel_gen);

dd_status df_index_state_scan_roots(df_index_state* self, const df_index_roots* roots, bool recursive,
                                    bool scan_if_offline, const df_cancel* cancel, uint32_t cancel_gen,
                                    df_array* out_items, df_array* out_unlisted);
bool df_index_state_scan_items(df_index_state* self, df_item_set* items, bool load_thumbs,
                               bool refresh_from_file_system, bool only_if_needed, bool scan_if_offline,
                               const df_cancel* cancel, uint32_t cancel_gen, bool force);
bool df_index_state_scan_requests(df_index_state* self, const df_array* requests, bool refresh_from_file_system,
                                  bool only_if_needed, bool scan_if_offline, const df_cancel* cancel,
                                  uint32_t cancel_gen, bool force);

df_item_scan_request df_index_state_make_scan_request(const df_item* item, bool load_thumbnail);

void df_index_state_scan_folder(df_index_state* self, dd_string folder_path, const df_index_folder* folder);
bool df_index_state_scan_folder_path(df_index_state* self, dd_string folder_path, bool mark_is_indexed,
                                     int64_t timestamp);

/* ---- Saves and publications -------------------------------------------------------------------------------------- */

void df_index_state_save_media_position(df_index_state* self, dd_string id, double media_position);
void df_index_state_save_sid_tune_length(df_index_state* self, uint64_t item_key, dd_string id,
                                         df_index_file_revision revision, int32_t song, double seconds);
void df_index_state_save_crc(df_index_state* self, dd_string id, df_index_file_revision revision, uint32_t crc);
void df_index_state_save_phash(df_index_state* self, dd_string id, df_index_file_revision revision,
                               df_phash_rotations phash, bool persist);
void df_index_state_save_phashes(df_index_state* self, df_array* hashes, bool continue_predictions, bool ends_batch);
void df_index_state_queue_calc_perceptual_hashes(df_index_state* self, df_array* requests);
void df_index_state_save_thumbnail(df_index_state* self, dd_string id, const df_encoded_image* thumbnail_image,
                                   const df_encoded_image* cover_art, int64_t scan_timestamp);

void df_index_state_publish_thumbnail(const df_index_state* self, uint64_t item_key, dd_string path,
                                      const df_encoded_image* thumbnail, const df_encoded_image* cover_art,
                                      int64_t timestamp, uint64_t generation, bool fade_in, bool stage_surface,
                                      const df_image* surface);
/* Takes results (df_thumbnail_result): the array is left empty, whether or not they are published. */
void df_index_state_publish_thumbnails(df_index_state* self, df_array* results, bool invalidate_group_layout);
void df_index_state_publish_item_update(df_index_state* self, uint64_t item_key, dd_string path);
void df_index_state_publish_thumbnail_failure(const df_index_state* self, uint64_t item_key, dd_string path,
                                              uint64_t generation);
void df_index_state_publish_crc(df_index_state* self, uint64_t item_key, dd_string path, uint64_t size,
                                int64_t modified, df_item_online_status online_status, uint32_t existing_crc,
                                uint32_t crc);

/* ---- Async queue methods and visible thumbnail plan -------------------------------------------------------------- */

void df_index_state_queue_scan_folder(df_index_state* self, dd_string path);
void df_index_state_queue_scan_folders(df_index_state* self, dd_view_string paths);
void df_index_state_queue_validate_changed_folders(df_index_state* self, dd_view_string paths);
bool df_index_state_knows_folder(df_index_state* self, dd_string folder);
void df_index_state_queue_scan_listed_items(df_index_state* self, const df_item_set* listed_items);
void df_index_state_queue_scan_modified_items(df_index_state* self, df_item_set* items_to_scan, bool force);

void df_index_state_load_visible_thumbnails(df_index_state* self, const void* owner, const df_array* ordered_items);
void df_index_state_plan_visible_thumbnails(df_index_state* self, const void* owner, const df_array* ordered_items);
void df_index_state_extend_visible_thumbnails(df_index_state* self, const df_array* ordered_items);
void df_index_state_clear_visible_thumbnails(df_index_state* self, const void* owner);
int32_t df_index_state_thumbnail_decode_threads(void);

void df_index_state_claim_for_write(df_index_state* self, dd_view_string paths);
void df_index_state_release_write_claim(df_index_state* self, dd_view_string paths);
void df_index_state_queue_stage_thumbnails(df_index_state* self, const df_array* items);
void df_index_state_queue_load_thumbnail(df_index_state* self, df_item* item, uint32_t invalid);
void df_index_state_queue_scan_offline_thumbnails(df_index_state* self, df_item_set* items, bool visible_only,
                                                  uint32_t invalid);
void df_index_state_queue_update_presence(df_index_state* self, const df_item_set* items);
void df_index_state_clear_presence(df_index_state* self);
void df_index_state_queue_update_predictions(df_index_state* self);
void df_index_state_queue_update_summary(df_index_state* self);

/* ---- Whole-index queries and summaries ----------------------------------------------------------------------- */

dd_status df_index_state_all_indexed_items(df_index_state* self, df_array* out_paths);
void df_index_state_forget_cached_metadata(df_index_state* self);

const df_folder_set* df_index_state_distinct_folders(df_index_state* self);
const df_index_histograms* df_index_state_histograms(df_index_state* self);

dd_status df_index_state_build_location_matrix(df_index_state* self, const df_location_matrix_params* params,
                                               const df_hash* excluded_keys, df_location_matrix* out);
dd_status df_index_state_dated_locations(df_index_state* self, df_array* out_locations);
dd_status df_index_state_explore_samples(df_index_state* self, df_array* out_samples);

df_file_group_histogram df_index_state_file_types(df_index_state* self);
dd_status df_index_state_distinct_genres(df_index_state* self, df_array* out_genres);
dd_status df_index_state_distinct_tags(df_index_state* self, df_array* out_entries);
dd_status df_index_state_distinct_labels(df_index_state* self, df_array* out_entries);
/* Appends the limit entries of kind holding the most items, in name order. */
dd_status df_index_state_distinct_media(df_index_state* self, df_index_media_kind kind, size_t limit,
                                        df_array* out_entries);
dd_status df_index_state_distinct_people(df_index_state* self, df_array* out_entries);
void df_index_state_distinct_ratings(df_index_state* self, df_file_group_histogram out[6]);

void df_index_state_index_roots_get(df_index_state* self, df_index_roots* out);
dd_status df_index_state_roots_without_subfolders(df_index_state* self, df_array* out_folders);
bool df_index_state_has_index_roots(df_index_state* self);

typedef struct df_folder_total
{
	dd_string folder; /* interned */
	uint64_t count;
	uint64_t size;
} df_folder_total;

dd_status df_index_state_includes_with_totals(df_index_state* self, df_array* out_totals);

bool df_index_state_is_init_complete(const df_index_state* self);
bool df_index_state_is_fully_loaded(const df_index_state* self);

typedef struct df_auto_complete_word
{
	char text[DF_LINE_CAP];
	txt_find_part highlights[16];
	size_t highlight_count;
	int32_t occurrences;
} df_auto_complete_word;

typedef struct df_auto_complete_folder
{
	dd_string path; /* interned */
	txt_find_part highlights[16];
	size_t highlight_count;
} df_auto_complete_folder;

dd_status df_index_state_auto_complete_words(df_index_state* self, dd_string query, size_t max_results,
                                             df_array* out_words);
dd_status df_index_state_auto_complete_tag_companions(df_index_state* self, dd_view_string tags, dd_string prefix,
                                                      size_t max_results, df_array* out_words);
dd_status df_index_state_auto_complete_people(df_index_state* self, dd_string query, size_t max_results,
                                              df_array* out_words);
size_t df_index_state_tag_companion_entry_count(df_index_state* self);
dd_status df_index_state_auto_complete_locations(df_index_state* self, dd_string query, size_t max_results,
                                                 df_location_level level, df_array* out_words);
dd_status df_index_state_auto_complete_folders(df_index_state* self, dd_string query, size_t max_results,
                                               df_array* out_folders);
bool df_index_state_rebuild_sorted_words(df_index_state* self, df_index_metadata_summary* summary, uint64_t generation);

/* ---- df_search_counter --------------------------------------------------------------------------------------- */

typedef struct df_search_kept_items
{
	struct df_doc_set* docs;
	df_array loose; /* dd_string (interned paths) */
} df_search_kept_items;

void df_search_kept_items_free(df_search_kept_items* items);

typedef struct df_search_counter
{
	df_index_state* index;
	bool has_context;
	df_index_search_context context;
} df_search_counter;

void df_search_counter_init(df_search_counter* self, df_index_state* index);
void df_search_counter_free(df_search_counter* self);

bool df_search_counter_is_indexed(df_search_counter* self);
df_file_group_histogram df_search_counter_count(df_search_counter* self, const df_search* search,
                                                const df_cancel* cancel, uint32_t cancel_gen);
bool df_search_counter_try_count_items(df_search_counter* self, const df_search* search, const df_cancel* cancel,
                                       uint32_t cancel_gen, uint64_t* out_count);
bool df_search_counter_try_count_years(df_search_counter* self, const df_search* search, const df_cancel* cancel,
                                       uint32_t cancel_gen, uint32_t* out_years);
dd_status df_search_counter_refinements(df_search_counter* self, const df_search* search, dd_string prefix,
                                        const df_cancel* cancel, uint32_t cancel_gen, df_array* out_words);
df_search_kept_items df_search_counter_make_kept_items(df_search_counter* self, dd_view_string paths);
bool df_search_counter_count_kept(df_search_counter* self, const df_search* search, const df_search_kept_items* items,
                                  const df_cancel* cancel, uint32_t cancel_gen, uint64_t* out_count);

dd_status df_index_state_all_folders(df_index_state* self, df_array* out_folders);
const df_index_folder* df_index_state_find_folder(df_index_state* self, dd_string path);
bool df_index_state_set_exact_duplicate_group(df_index_state* self, dd_string path, uint32_t group);
bool df_index_state_set_duplicate_info(df_index_state* self, dd_string path, df_duplicate_info info);
bool df_index_state_scan_io_start(df_index_state* self);
void df_index_state_scan_io_end(df_index_state* self);

bool df_index_find_item_record(df_index_state* self, dd_string path, df_item* out);
bool df_index_state_is_sidecar_of(df_index_state* self, dd_string main_path, dd_string sidecar_path);

/* UI thread. A representative is an interned path. The receiver checks the request and key before keeping the
   borrowed image. A refused worker post also completes, with no image. */
typedef struct df_preview_key
{
	dd_string path;
	df_index_file_revision revision;
	dd_string xmp;
	df_file_type_ref ft;
	dd_orientation orientation;
	bool offline;
	bool rotated;
} df_preview_key;

typedef void df_preview_ready(uint64_t request, df_preview_key key, const df_image* image);
df_preview_key df_index_preview_key(df_index_state* index, dd_string path);
bool df_preview_key_eq(df_preview_key a, df_preview_key b);
void df_index_request_preview(df_preview_key key, uint64_t request, df_preview_ready* ready);

uint32_t df_make_index_update_token_for_worker_tests(void);
uint32_t df_make_scan_uncached_token_for_index_workers(void);
const df_cancel* df_index_worker_cancel_for_tests(void);

typedef bool df_offline_predicate_fn(void* ctx, dd_string path);
void df_test_set_offline_predicate(df_offline_predicate_fn* fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
