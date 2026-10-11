// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The index summary and the vocabulary built from it: histograms, the location heat map
// and matrix, the items taken where and when that lend a place to those taken nearby in time, the
// collection as the Explore view reads it, distinct words and property values, collection folder
// totals, and the auto-complete answers the address box asks for.

#include "model_index_summary.h"

#include "app_settings.h"
#include "app.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "model_explore.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_locations.h"
#include "model_search.h"
#include "model_search_index.h"
#include "ui_view.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

enum
{
	/* A disk's directory is a few dozen names and a 1581's may be hundreds, so the vocabulary takes the names
	   a listing opens with. Search reads every name the record holds whatever this leaves out. */
	DF_MAX_VOCABULARY_NAMES_PER_ITEM = 64,
	DF_MAX_TAG_COMPANION_TAGS_PER_ITEM = 128
};

static const double DF_PI = 3.14159265358979323846;

/* ---- Small helpers ------------------------------------------------------------------------------------------- */

static dd_string combine_file_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string intern_prefixed(uint8_t prefix, dd_string word)
{
	char buf[DF_LINE_CAP];
	if (1u + word.len > sizeof buf)
	{
		return df_string_empty();
	}
	buf[0] = (char)prefix;
	if (word.len > 0)
	{
		memcpy(buf + 1, word.p, word.len);
	}
	return df_intern(dd_string_make((const uint8_t*)buf, 1u + word.len));
}

static bool is_newline(uint8_t c)
{
	return c == '\n';
}

static uint32_t next_pow2_u32(uint32_t v)
{
	if (v <= 1u)
	{
		return 1u;
	}
	--v;
	v |= v >> 1;
	v |= v >> 2;
	v |= v >> 4;
	v |= v >> 8;
	v |= v >> 16;
	return v + 1u;
}

static dd_status distinct_genre_add(df_index_metadata_summary* s, dd_string genre)
{
	const uint64_t key = df_hash_string_nocase(genre);
	if (df_hash_get(&s->distinct_genres_by_key, key, NULL))
	{
		return DD_OK;
	}
	dd_string* slot = (dd_string*)df_array_push(&s->distinct_genres);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = df_intern(genre);
	return df_hash_put(&s->distinct_genres_by_key, key, 1u);
}

static void prop_text_summary_init(df_prop_text_summary* s)
{
	df_array_init(&s->entries, sizeof(df_prop_text_summary_entry));
	df_hash_init(&s->by_key);
	s->entries.alloc = df_alloc_for(DF_MEMORY_INDEX_SUMMARY);
	s->by_key.alloc = df_alloc_for(DF_MEMORY_INDEX_SUMMARY);
}

static void prop_text_summary_free(df_prop_text_summary* s)
{
	df_array_free(&s->entries);
	df_hash_free(&s->by_key);
}

static const df_prop_text_summary_entry* prop_text_summary_find(const df_prop_text_summary* s, dd_string text)
{
	if (text.len == 0)
	{
		return NULL;
	}
	uint64_t idx = 0;
	if (df_hash_get(&s->by_key, df_hash_string_nocase(text), &idx))
	{
		return &((const df_prop_text_summary_entry*)s->entries.p)[idx];
	}
	return NULL;
}

static df_prop_text_summary_entry* prop_text_summary_get_or_add(df_prop_text_summary* s, dd_string text)
{
	const uint64_t key = df_hash_string_nocase(text);
	uint64_t idx = 0;
	if (df_hash_get(&s->by_key, key, &idx))
	{
		return &((df_prop_text_summary_entry*)s->entries.p)[idx];
	}
	idx = (uint64_t)s->entries.count;
	df_prop_text_summary_entry* entry = (df_prop_text_summary_entry*)df_array_push(&s->entries);
	if (entry == NULL)
	{
		return NULL;
	}
	entry->text = text;
	if (df_hash_put(&s->by_key, key, idx) != DD_OK)
	{
		return NULL;
	}
	return entry;
}

static void file_group_histogram_record(df_file_group_histogram* h, const df_index_file* file, dd_string path)
{
	const int32_t gid = file->ft->group->id;
	if (gid >= 0 && gid < DF_FILE_GROUP_MAX_COUNT)
	{
		h->counts[gid].count += 1u;
		h->counts[gid].size += file->size;
	}
	const uint8_t rank = df_thumbnail_representative_rank(file, &file->metadata);
	if (df_should_replace_thumbnail_representative(path, rank, h->representative_path, h->representative_rank))
	{
		h->representative_path = path;
		h->representative_rank = rank;
	}
}

/* Counts file under each part of text, or under all of it where nothing separates parts. */
static void media_summary_record(df_prop_text_summary* s, dd_string text, txt_str_separator_fn separator,
                                 const df_index_file* file, dd_string path)
{
	enum
	{
		PARTS = 32
	};
	dd_string parts[PARTS];
	size_t count = 0;
	if (separator != NULL)
	{
		(void)txt_str_split(text, true, separator, (dd_slice_string){parts, PARTS}, &count);
	}
	else
	{
		parts[count++] = text;
	}
	count = df_min_size(count, (size_t)PARTS);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string part = txt_str_trim(parts[i]);
		bool repeated = false;
		for (size_t j = 0; j < i && !repeated; ++j)
		{
			repeated = txt_icmp(txt_str_trim(parts[j]), part) == 0;
		}
		df_prop_text_summary_entry* entry = part.len != 0 && !repeated
		                                        ? prop_text_summary_get_or_add(s, df_intern(part))
		                                        : NULL;
		if (entry != NULL)
		{
			file_group_histogram_record(&entry->counts, file, path);
		}
	}
}

/* ---- `@` word counts ----------------------------------------------------------------------------------------- */

typedef struct at_word_counts
{
	int32_t groups[DF_FILE_GROUP_MAX_COUNT];
	int32_t features[DF_ITEM_FEATURE_COUNT];
	int32_t duplicates;
	int32_t located;
	int32_t panoramas;
	int32_t films;
	int32_t episodes;
	int32_t in_progress;
} at_word_counts;

static void at_word_counts_record(at_word_counts* self, const df_index_file* file, const df_item_metadata* md)
{
	const int32_t group = file->ft->group->id;
	if (group >= 0 && group < DF_FILE_GROUP_MAX_COUNT)
	{
		++self->groups[group];
	}
	if (file->duplicates.count > 1u)
	{
		++self->duplicates;
	}

	for (int32_t f = 0; f < DF_ITEM_FEATURE_COUNT; ++f)
	{
		if (df_has_feature((df_item_feature)f, file->ft, md))
		{
			++self->features[f];
		}
	}

	if (md == NULL)
	{
		return;
	}
	if (df_item_metadata_has_gps(md))
	{
		++self->located;
	}
	if (df_item_metadata_is_panorama(md))
	{
		++self->panoramas;
	}
	if (md->kind == DF_MEDIA_KIND_FILM)
	{
		++self->films;
	}
	if (md->kind == DF_MEDIA_KIND_EPISODE)
	{
		++self->episodes;
	}
	if (df_item_metadata_is_in_progress(md))
	{
		++self->in_progress;
	}
}

static void add_prefixed_word_count(df_text_word_counts* words, uint8_t prefix, dd_string word, int32_t count)
{
	if (count <= 0 || word.len == 0)
	{
		return;
	}
	const dd_string key = intern_prefixed(prefix, word);
	if (key.len == 0)
	{
		return;
	}
	const uint64_t h = df_hash_string_nocase(key);
	uint64_t idx = 0;
	if (df_hash_get(&words->index, h, &idx))
	{
		((df_text_word_count*)words->entries.p)[idx].count += count;
		return;
	}
	idx = (uint64_t)words->entries.count;
	df_text_word_count* entry = (df_text_word_count*)df_array_push(&words->entries);
	if (entry != NULL)
	{
		entry->word = key;
		entry->count = count;
		(void)df_hash_put(&words->index, h, idx);
	}
}

static void add_at_word_count(df_text_word_counts* words, dd_string word, int32_t count)
{
	add_prefixed_word_count(words, '@', word, count);
}

static void at_word_counts_add_to(const at_word_counts* self, df_text_word_counts* words)
{
	const df_file_group_ref_view all_groups = df_all_file_groups();
	for (size_t i = 0; i < all_groups.len; ++i)
	{
		const df_file_group_ref g = all_groups.p[i];
		if (g->id < 0 || g->id >= DF_FILE_GROUP_MAX_COUNT)
		{
			continue;
		}
		add_at_word_count(words, g->name, self->groups[g->id]);
		add_at_word_count(words, g->plural_name, self->groups[g->id]);
	}

	for (int32_t f = 0; f < DF_ITEM_FEATURE_COUNT; ++f)
	{
		add_at_word_count(words, df_feature_name((df_item_feature)f), self->features[f]);
	}

	add_at_word_count(words, df_cs(DF_WORD_DUPLICATES), self->duplicates);
	/* Only a coordinate can be remote, and which are is known once the gazetteer names them, so the word is
	   offered where anything is located and the prediction counts what it finds. */
	add_at_word_count(words, df_cs(DF_WORD_REMOTE), self->located);
	add_at_word_count(words, df_cs(DF_WORD_PANORAMA), self->panoramas);
	add_at_word_count(words, df_cs(DF_WORD_MOVIE), self->films);
	add_at_word_count(words, df_cs(DF_WORD_EPISODE), self->episodes);
	add_at_word_count(words, df_cs(DF_WORD_IN_PROGRESS), self->in_progress);
}

/* ---- Location matrix ----------------------------------------------------------------------------------------- */

bool df_location_matrix_params_contains(const df_location_matrix_params* self, df_gps coordinate)
{
	return df_gps_is_valid(coordinate) && coordinate.latitude >= self->min_latitude &&
	       coordinate.latitude <= self->max_latitude && coordinate.longitude >= self->min_longitude &&
	       coordinate.longitude <= self->max_longitude;
}

ld_point df_location_matrix_params_cell(const df_location_matrix_params* self, df_gps coordinate)
{
	if (self->projection == DF_LOCATION_MATRIX_HEAT_MAP)
	{
		const ld_point loc = df_location_heat_map_calc_loc(coordinate);
		const int32_t span = df_max_i32(1, self->area_cell_span);
		ld_point out = {loc.x / span * span, loc.y / span * span};
		return out;
	}

	const double max_mercator_latitude = 85.05112878;
	const double scale = pow(2.0, (double)self->zoom) * 256.0 / (double)df_max_i32(1, self->cell_size);
	const double latitude = df_clamp_f64(coordinate.latitude, -max_mercator_latitude, max_mercator_latitude);
	const double latitude_radians = latitude * DF_PI / 180.0;
	ld_point out;
	out.x = (int32_t)floor((coordinate.longitude + 180.0) / 360.0 * scale);
	out.y = (int32_t)floor((1.0 - asinh(tan(latitude_radians)) / DF_PI) / 2.0 * scale);
	return out;
}

void df_location_matrix_init(df_location_matrix* self, const df_location_matrix_params* params)
{
	self->params = params != NULL ? *params : df_location_matrix_params_default();
	df_array_init(&self->cells, sizeof(df_location_matrix_cell));
	df_hash_init(&self->cell_lookup);
	df_array_init(&self->representative_ranks, sizeof(uint8_t));
}

void df_location_matrix_free(df_location_matrix* self)
{
	df_array_free(&self->cells);
	df_hash_free(&self->cell_lookup);
	df_array_free(&self->representative_ranks);
}

dd_status df_location_matrix_add(df_location_matrix* self, dd_string path, df_gps coordinate, bool can_thumbnail,
                                 int32_t rating)
{
	if (!df_location_matrix_params_contains(&self->params, coordinate))
	{
		return DD_OK;
	}
	const ld_point index = df_location_matrix_params_cell(&self->params, coordinate);
	uint64_t key = ((uint64_t)(uint32_t)index.x << 32) | (uint32_t)index.y;
	if (key == 0u)
	{
		key = UINT64_C(0x8000000000000000);
	}
	const uint8_t representative_rank = can_thumbnail ? (rating >= 4 ? 2u : 1u) : 0u;

	uint64_t cell_index64 = 0;
	if (!df_hash_get(&self->cell_lookup, key, &cell_index64))
	{
		const uint32_t new_index = (uint32_t)self->cells.count;
		df_location_matrix_cell* cell = (df_location_matrix_cell*)df_array_push(&self->cells);
		uint8_t* rank_slot = (uint8_t*)df_array_push(&self->representative_ranks);
		if (cell == NULL || rank_slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (df_hash_put(&self->cell_lookup, key, (uint64_t)new_index) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		*rank_slot = representative_rank;
		cell->index = index;
		cell->representative_path = path;
		cell->centroid = df_gps_empty();
		cell->count = 1u;
		cell->latitude_sum = coordinate.latitude;
		cell->longitude_sum = coordinate.longitude;
		cell->min_latitude = coordinate.latitude;
		cell->min_longitude = coordinate.longitude;
		cell->max_latitude = coordinate.latitude;
		cell->max_longitude = coordinate.longitude;
	}
	else
	{
		const size_t cell_index = (size_t)cell_index64;
		df_location_matrix_cell* cell = &((df_location_matrix_cell*)self->cells.p)[cell_index];
		uint8_t* ranks = (uint8_t*)self->representative_ranks.p;
		++cell->count;
		cell->latitude_sum += coordinate.latitude;
		cell->longitude_sum += coordinate.longitude;
		if (coordinate.latitude < cell->min_latitude)
		{
			cell->min_latitude = coordinate.latitude;
		}
		if (coordinate.longitude < cell->min_longitude)
		{
			cell->min_longitude = coordinate.longitude;
		}
		if (coordinate.latitude > cell->max_latitude)
		{
			cell->max_latitude = coordinate.latitude;
		}
		if (coordinate.longitude > cell->max_longitude)
		{
			cell->max_longitude = coordinate.longitude;
		}
		if (representative_rank > ranks[cell_index] ||
		    (representative_rank == ranks[cell_index] && txt_icmp(path, cell->representative_path) < 0))
		{
			ranks[cell_index] = representative_rank;
			cell->representative_path = path;
		}
	}
	return DD_OK;
}

static int32_t cmp_matrix_cell(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_location_matrix_cell* left = (const df_location_matrix_cell*)a;
	const df_location_matrix_cell* right = (const df_location_matrix_cell*)b;
	if (left->index.y != right->index.y)
	{
		return left->index.y < right->index.y ? -1 : 1;
	}
	if (left->index.x != right->index.x)
	{
		return left->index.x < right->index.x ? -1 : 1;
	}
	return 0;
}

dd_status df_location_matrix_finalize(df_location_matrix* self)
{
	df_location_matrix_cell* cells = (df_location_matrix_cell*)self->cells.p;
	for (size_t i = 0; i < self->cells.count; ++i)
	{
		cells[i].centroid = df_gps_make(cells[i].latitude_sum / (double)cells[i].count,
		                                cells[i].longitude_sum / (double)cells[i].count);
	}
	const dd_status st = df_array_sort(&self->cells, cmp_matrix_cell, NULL);
	df_hash_free(&self->cell_lookup);
	df_array_free(&self->representative_ranks);
	return st;
}

static void release_folder_items(df_array* folders)
{
	const df_search_index_folder_item* items = (const df_search_index_folder_item*)folders->p;
	for (size_t i = 0; i < folders->count; ++i)
	{
		df_index_folder_release(items[i].node);
	}
	df_array_free(folders);
}

dd_status df_index_state_build_location_matrix(struct df_index_state* self, const df_location_matrix_params* params,
                                               const df_hash* excluded, df_location_matrix* out)
{
	df_location_matrix_init(out, params);

	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	dd_status st = df_index_state_all_folders(self, &folders);
	if (st != DD_OK)
	{
		release_folder_items(&folders);
		df_location_matrix_free(out);
		return st;
	}

	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders.p;
	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		const df_index_folder* folder_item = fitems[fi].node;
		if (folder_item == NULL || !folder_item->is_in_collection)
		{
			continue;
		}
		for (size_t i = 0; i < folder_item->file_count; ++i)
		{
			const df_index_file* file = &folder_item->files[i];
			if (!file->has_metadata || !df_gps_is_valid(file->metadata.coordinate))
			{
				continue;
			}
			char pbuf[DF_PATH_CAP];
			const dd_string path = df_intern(combine_file_path(fitems[fi].path, df_interned_text(file->name),
			                                                   dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
			const bool visual_media = file->ft != NULL &&
			                          (df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP) ||
			                           df_file_type_has_trait(file->ft, DF_FILE_TRAIT_VIDEO_METADATA));
			const bool can_thumbnail = visual_media && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_THUMBNAIL);
			if (excluded == NULL || !df_hash_get(excluded, df_hash_string_nocase(path), NULL))
			{
				st = df_location_matrix_add(out, path, file->metadata.coordinate, can_thumbnail, file->metadata.rating);
				if (st != DD_OK)
				{
					release_folder_items(&folders);
					df_location_matrix_free(out);
					return st;
				}
			}
		}
	}

	release_folder_items(&folders);
	return df_location_matrix_finalize(out);
}

/* ---- Dated locations and nearby place suggestions ------------------------------------------------------------ */

static int32_t cmp_dated_location(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_dated_location* l = (const df_dated_location*)a;
	const df_dated_location* r = (const df_dated_location*)b;
	if (l->created != r->created)
	{
		return l->created < r->created ? -1 : 1;
	}
	return txt_icmp(l->path, r->path);
}

static int32_t cmp_unplaced_item(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_unplaced_item* l = (const df_unplaced_item*)a;
	const df_unplaced_item* r = (const df_unplaced_item*)b;
	if (l->created != r->created)
	{
		return l->created < r->created ? -1 : 1;
	}
	return txt_icmp(l->path, r->path);
}

dd_status df_index_state_dated_locations(struct df_index_state* self, df_array* out)
{
	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	dd_status st = df_index_state_all_folders(self, &folders);
	if (st != DD_OK)
	{
		release_folder_items(&folders);
		return st;
	}

	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders.p;
	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		const df_index_folder* folder_item = fitems[fi].node;
		if (folder_item == NULL || !folder_item->is_in_collection)
		{
			continue;
		}
		for (size_t i = 0; i < folder_item->file_count; ++i)
		{
			const df_index_file* file = &folder_item->files[i];
			if (!file->has_metadata || !df_gps_is_valid(file->metadata.coordinate))
			{
				continue;
			}
			const int64_t created = df_item_metadata_created(&file->metadata);
			if (df_date_is_valid(created))
			{
				char pbuf[DF_PATH_CAP];
				df_dated_location* dl = (df_dated_location*)df_array_push(out);
				if (dl == NULL)
				{
					release_folder_items(&folders);
					return DD_NO_MEMORY;
				}
				dl->created = created;
				dl->coordinate = file->metadata.coordinate;
				dl->path = df_intern(combine_file_path(fitems[fi].path, df_interned_text(file->name),
				                                       dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
			}
		}
	}

	release_folder_items(&folders);
	return df_array_sort(out, cmp_dated_location, NULL);
}

dd_status df_index_state_explore_samples(struct df_index_state* self, df_array* out)
{
	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	const dd_status st = df_index_state_all_folders(self, &folders);
	if (st != DD_OK)
	{
		release_folder_items(&folders);
		return st;
	}

	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders.p;
	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		const df_index_folder* folder_item = fitems[fi].node;
		if (folder_item == NULL || !folder_item->is_in_collection)
		{
			continue;
		}
		for (size_t i = 0; i < folder_item->file_count; ++i)
		{
			const df_index_file* file = &folder_item->files[i];
			char pbuf[DF_PATH_CAP];
			const dd_string path = df_intern(combine_file_path(fitems[fi].path, df_interned_text(file->name),
			                                                   dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
			df_explore_sample sample;
			if (df_explore_sample_of(file, path, &sample))
			{
				df_explore_sample* slot = (df_explore_sample*)df_array_push(out);
				if (slot == NULL)
				{
					release_folder_items(&folders);
					return DD_NO_MEMORY;
				}
				*slot = sample;
			}
		}
	}

	release_folder_items(&folders);
	return DD_OK;
}

void df_location_suggestion_init(df_location_suggestion* self)
{
	memset(&self->located, 0, sizeof self->located);
	self->located.coordinate = df_gps_empty();
	df_array_init(&self->items, sizeof(df_unplaced_item));
}

void df_location_suggestion_free(df_location_suggestion* self)
{
	df_array_free(&self->items);
}

dd_status df_suggest_locations(df_array* items, const df_array* located, int64_t max_gap_s, df_array* out_suggestions)
{
	dd_status st = df_array_sort(items, cmp_unplaced_item, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	const int64_t per_second = (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
	const int64_t max_gap = max_gap_s * per_second;

	const df_dated_location* loc_arr = (const df_dated_location*)located->p;
	const size_t loc_count = located->count;
	df_unplaced_item* item_arr = (df_unplaced_item*)items->p;

	for (size_t i = 0; i < items->count; ++i)
	{
		df_unplaced_item* item = &item_arr[i];

		size_t lo = 0;
		size_t hi = loc_count;
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo) / 2u;
			if (loc_arr[mid].created < item->created)
			{
				lo = mid + 1u;
			}
			else
			{
				hi = mid;
			}
		}

		const df_dated_location* nearest = NULL;
		int64_t gap = 0;

		if (lo < loc_count)
		{
			nearest = &loc_arr[lo];
			gap = loc_arr[lo].created - item->created;
		}
		if (lo > 0u)
		{
			const df_dated_location* before = &loc_arr[lo - 1u];
			if (nearest == NULL || item->created - before->created <= gap)
			{
				nearest = before;
				gap = before->created - item->created;
			}
		}

		const int64_t abs_gap = gap < 0 ? -gap : gap;
		if (nearest == NULL || abs_gap > max_gap)
		{
			continue;
		}

		item->gap_s = gap / per_second;
		df_location_suggestion* last = (df_location_suggestion*)df_array_last(out_suggestions);
		if (last == NULL || !dd_string_eq(last->located.path, nearest->path))
		{
			last = (df_location_suggestion*)df_array_push(out_suggestions);
			if (last == NULL)
			{
				return DD_NO_MEMORY;
			}
			df_location_suggestion_init(last);
			last->located = *nearest;
		}
		df_unplaced_item* slot = (df_unplaced_item*)df_array_push(&last->items);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = *item;
	}

	return DD_OK;
}

dd_status df_suggest_nearby_places(const df_array* given, df_array* located, const df_hash* placed, int64_t max_gap_s,
                                   df_array* out_suggestions)
{
	if (placed != NULL && placed->count > 0u)
	{
		size_t write = 0;
		df_dated_location* locs = (df_dated_location*)located->p;
		for (size_t i = 0; i < located->count; ++i)
		{
			if (!df_hash_get(placed, df_hash_string_nocase(locs[i].path), NULL))
			{
				locs[write++] = locs[i];
			}
		}
		located->count = write;
	}

	const size_t collection_located = located->count;
	df_array unplaced;
	df_array_init(&unplaced, sizeof(df_unplaced_item));

	const df_nearby_item* given_arr = (const df_nearby_item*)given->p;
	for (size_t i = 0; i < given->count; ++i)
	{
		const df_nearby_item* item = &given_arr[i];
		if (!df_date_is_valid(item->created))
		{
			continue;
		}
		if (df_gps_is_valid(item->coordinate))
		{
			if (placed == NULL || !df_hash_get(placed, df_hash_string_nocase(item->path), NULL))
			{
				df_dated_location* dl = (df_dated_location*)df_array_push(located);
				if (dl == NULL)
				{
					df_array_free(&unplaced);
					return DD_NO_MEMORY;
				}
				dl->created = item->created;
				dl->coordinate = item->coordinate;
				dl->path = item->path;
			}
		}
		else if (item->can_place)
		{
			df_unplaced_item* up = (df_unplaced_item*)df_array_push(&unplaced);
			if (up == NULL)
			{
				df_array_free(&unplaced);
				return DD_NO_MEMORY;
			}
			up->path = item->path;
			up->created = item->created;
			up->gap_s = 0;
		}
	}

	if (located->count != collection_located)
	{
		if (df_array_sort(located, cmp_dated_location, NULL) != DD_OK)
		{
			df_array_free(&unplaced);
			return DD_NO_MEMORY;
		}
		if (located->count > 1u)
		{
			df_dated_location* locs = (df_dated_location*)located->p;
			size_t write = 1u;
			for (size_t i = 1u; i < located->count; ++i)
			{
				if (locs[i].created != locs[write - 1u].created || !dd_string_eq(locs[i].path, locs[write - 1u].path))
				{
					locs[write++] = locs[i];
				}
			}
			located->count = write;
		}
	}

	const dd_status st = df_suggest_locations(&unplaced, located, max_gap_s, out_suggestions);
	df_array_free(&unplaced);
	return st;
}

/* ---- Histograms ---------------------------------------------------------------------------------------------- */

static void index_histograms_release_fn(df_shared* s)
{
	df_index_histograms* h = (df_index_histograms*)s;
	if (h->location_latitude_sums != NULL)
	{
		const size_t bytes = 6u * (size_t)DF_HEAT_MAP_WIDTH * DF_HEAT_MAP_HEIGHT * sizeof(double);
		dd_free(h->shared.alloc, h->location_latitude_sums, bytes);
	}
	df_array_free(&h->location_groups);
	df_hash_free(&h->location_by_id);
}

df_index_histograms* df_index_histograms_make(void)
{
	df_index_histograms* h = (df_index_histograms*)df_shared_alloc(sizeof(df_index_histograms),
	                                                               DF_SHARED_INDEX_HISTOGRAMS,
	                                                               index_histograms_release_fn);
	if (h == NULL)
	{
		return NULL;
	}
	const size_t cells = (size_t)DF_HEAT_MAP_WIDTH * DF_HEAT_MAP_HEIGHT;
	const size_t bytes = 6u * cells * sizeof(double);
	double* block = (double*)dd_alloc(h->shared.alloc, bytes);
	if (block == NULL)
	{
		df_shared_release(&h->shared);
		return NULL;
	}
	memset(block, 0, bytes);
	h->location_latitude_sums = block;
	h->location_longitude_sums = block + cells;
	h->location_min_latitudes = block + 2u * cells;
	h->location_min_longitudes = block + 3u * cells;
	h->location_max_latitudes = block + 4u * cells;
	h->location_max_longitudes = block + 5u * cells;
	for (size_t i = 0; i < cells; ++i)
	{
		h->location_min_latitudes[i] = DBL_MAX;
		h->location_min_longitudes[i] = DBL_MAX;
		h->location_max_latitudes[i] = -DBL_MAX;
		h->location_max_longitudes[i] = -DBL_MAX;
	}
	df_array_init(&h->location_groups, sizeof(df_location_group_entry));
	df_hash_init(&h->location_by_id);
	h->location_groups.alloc = h->shared.alloc;
	h->location_by_id.alloc = h->shared.alloc;
	const txt_date now_td = {(uint64_t)sys_utc_now()};
	h->year = txt_date_to_day(now_td).year;
	return h;
}

const df_index_histograms* df_index_histograms_retain(const df_index_histograms* h)
{
	return (const df_index_histograms*)df_shared_retain(h != NULL ? &h->shared : NULL);
}

df_index_histograms* df_index_histograms_copy(const df_index_histograms* src)
{
	if (src == NULL)
	{
		return NULL;
	}
	df_index_histograms* dst = df_index_histograms_make();
	if (dst == NULL)
	{
		return NULL;
	}
	dst->file_types = src->file_types;
	memcpy(dst->group_pictures, src->group_pictures, sizeof dst->group_pictures);
	memcpy(dst->group_picture_ranks, src->group_picture_ranks, sizeof dst->group_picture_ranks);
	dst->dates = src->dates;
	dst->locations = src->locations;
	dst->year = src->year;
	if (src->location_latitude_sums != NULL)
	{
		const size_t bytes = 6u * (size_t)DF_HEAT_MAP_WIDTH * DF_HEAT_MAP_HEIGHT * sizeof(double);
		memcpy(dst->location_latitude_sums, src->location_latitude_sums, bytes);
	}
	if (df_array_copy(&dst->location_groups, &src->location_groups) != DD_OK)
	{
		df_index_histograms_release(dst);
		return NULL;
	}
	size_t cursor = 0;
	uint64_t key = 0;
	uint64_t value = 0;
	while (df_hash_next(&src->location_by_id, &cursor, &key, &value))
	{
		if (df_hash_put(&dst->location_by_id, key, value) != DD_OK)
		{
			df_index_histograms_release(dst);
			return NULL;
		}
	}
	return dst;
}

void df_index_histograms_release(const df_index_histograms* h)
{
	df_shared_release(h != NULL ? &h->shared : NULL);
}

void df_index_histograms_record(df_index_histograms* self, const struct df_location_cache* locations,
                                const df_index_file* file, dd_string path)
{
	(void)locations;
	const int32_t year = self->year;
	const int32_t map_width = DF_HEAT_MAP_WIDTH;

	const df_item_metadata* md = file->has_metadata ? &file->metadata : NULL;
	int64_t created = 0;
	if (sys_utc_to_local(file->file_created, &created) != DD_OK)
	{
		created = file->file_created;
	}

	if (md != NULL)
	{
		const int64_t resolved = df_item_metadata_created(md);
		if (df_date_is_valid(resolved))
		{
			created = resolved;
		}

		const df_gps coord = md->coordinate;
		if (df_gps_is_valid(coord))
		{
			const ld_point map_loc = df_location_heat_map_calc_loc(coord);
			const size_t map_index = (size_t)(map_loc.y * map_width + map_loc.x);
			self->locations.coordinates[map_index] += 1u;
			self->location_latitude_sums[map_index] += coord.latitude;
			self->location_longitude_sums[map_index] += coord.longitude;
			if (coord.latitude < self->location_min_latitudes[map_index])
			{
				self->location_min_latitudes[map_index] = coord.latitude;
			}
			if (coord.longitude < self->location_min_longitudes[map_index])
			{
				self->location_min_longitudes[map_index] = coord.longitude;
			}
			if (coord.latitude > self->location_max_latitudes[map_index])
			{
				self->location_max_latitudes[map_index] = coord.latitude;
			}
			if (coord.longitude > self->location_max_longitudes[map_index])
			{
				self->location_max_longitudes[map_index] = coord.longitude;
			}

			const dd_string place_name = df_interned_text(md->location_place);
			const dd_string state_name = df_interned_text(md->location_state);
			const dd_string country_name = df_interned_text(md->location_country);
			if (place_name.len > 0 || state_name.len > 0 || country_name.len > 0)
			{
				df_hash_gen hg;
				df_hash_gen_init(&hg);
				df_hash_gen_str(&hg, country_name);
				df_hash_gen_str(&hg, state_name);
				df_hash_gen_str(&hg, place_name);
				const uint32_t group_id = df_hash_gen_result(&hg);
				const uint64_t hkey = (uint64_t)group_id + 1u;
				uint64_t idx = 0;
				if (df_hash_get(&self->location_by_id, hkey, &idx))
				{
					df_location_group_entry* e = (df_location_group_entry*)df_array_at(&self->location_groups,
					                                                                   (size_t)idx);
					df_location_group* lg = &e->group;
					lg->count += 1u;
					lg->latitude_sum += coord.latitude;
					lg->longitude_sum += coord.longitude;
					const df_gps centroid = df_gps_make(lg->latitude_sum / (double)lg->count,
					                                    lg->longitude_sum / (double)lg->count);
					lg->loc = df_location_heat_map_calc_loc(centroid);
				}
				else
				{
					idx = (uint64_t)self->location_groups.count;
					df_location_group_entry* entry = (df_location_group_entry*)df_array_push(&self->location_groups);
					if (entry != NULL)
					{
						entry->id = group_id;
						entry->group.name = place_name.len > 0 ? place_name : country_name;
						entry->group.state = state_name;
						entry->group.country = country_name;
						entry->group.count = 1u;
						entry->group.loc = map_loc;
						entry->group.latitude_sum = coord.latitude;
						entry->group.longitude_sum = coord.longitude;
						(void)df_hash_put(&self->location_by_id, hkey, idx);
					}
				}
			}
		}
	}

	const int32_t gid = file->ft->group->id;
	if (gid >= 0 && gid < DF_FILE_GROUP_MAX_COUNT)
	{
		const uint8_t rank = df_thumbnail_representative_rank(file, md);
		df_file_group_histogram_record_file(&self->file_types, file, path, rank);
		if (df_should_replace_thumbnail_representative(path, rank, self->group_pictures[gid],
		                                               self->group_picture_ranks[gid]))
		{
			self->group_pictures[gid] = path;
			self->group_picture_ranks[gid] = rank;
		}
	}

	const txt_date ctd = {(uint64_t)(created > 0 ? created : 0)};
	const txt_day created_parts = txt_date_to_day(ctd);
	const int32_t created_year_offset = year - created_parts.year;
	if (created_year_offset >= 0 && created_year_offset < DF_MAX_HISTORY_YEARS && created_parts.month >= 1 &&
	    created_parts.month <= 12)
	{
		const size_t date_index = (size_t)(created_year_offset * 12 + created_parts.month - 1);
		self->dates.dates[date_index].created += 1;
		df_date_histogram_record_representative(&self->dates, date_index, file, path);
	}

	int64_t modified_local = 0;
	if (sys_utc_to_local(file->file_modified, &modified_local) != DD_OK)
	{
		modified_local = file->file_modified;
	}
	const txt_date mtd = {(uint64_t)(modified_local > 0 ? modified_local : 0)};
	const txt_day modified_parts = txt_date_to_day(mtd);
	const int32_t modified_year_offset = year - modified_parts.year;
	if (modified_year_offset >= 0 && modified_year_offset < DF_MAX_HISTORY_YEARS && modified_parts.month >= 1 &&
	    modified_parts.month <= 12)
	{
		const size_t date_index = (size_t)(modified_year_offset * 12 + modified_parts.month - 1);
		self->dates.dates[date_index].modified += 1;
	}
}

typedef struct area_build
{
	uint32_t area_key;
	uint32_t count;
	double latitude_sum;
	double longitude_sum;
	double min_latitude;
	double min_longitude;
	double max_latitude;
	double max_longitude;
} area_build;

static int32_t cmp_map_location_area(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_map_location_area* left = (const df_map_location_area*)a;
	const df_map_location_area* right = (const df_map_location_area*)b;
	if (left->cell.y != right->cell.y)
	{
		return left->cell.y < right->cell.y ? -1 : 1;
	}
	if (left->cell.x != right->cell.x)
	{
		return left->cell.x < right->cell.x ? -1 : 1;
	}
	return 0;
}

dd_status df_index_histograms_map_locations(const df_index_histograms* self, int32_t requested_cell_span,
                                            df_array* out_areas)
{
	const int32_t map_width = DF_HEAT_MAP_WIDTH;
	const int32_t map_height = DF_HEAT_MAP_HEIGHT;
	uint32_t cell_span = next_pow2_u32((uint32_t)df_max_i32(requested_cell_span, 1));
	if (cell_span > 64u)
	{
		cell_span = 64u;
	}
	const int32_t span_i = (int32_t)cell_span;

	df_array builds;
	df_array_init(&builds, sizeof(area_build));
	df_hash build_map;
	df_hash_init(&build_map);

	const size_t total_cells = (size_t)(map_width * map_height);
	for (size_t cell_index = 0; cell_index < total_cells; ++cell_index)
	{
		const uint32_t count = self->locations.coordinates[cell_index];
		if (count == 0u)
		{
			continue;
		}
		const int32_t x = (int32_t)(cell_index % (size_t)map_width);
		const int32_t y = (int32_t)(cell_index / (size_t)map_width);
		const int32_t area_x = (x / span_i) * span_i;
		const int32_t area_y = (y / span_i) * span_i;
		const uint32_t area_key = (uint32_t)(area_y * map_width + area_x);
		const uint64_t hkey = (uint64_t)area_key + 1u;

		uint64_t idx = 0;
		area_build* area = NULL;
		if (df_hash_get(&build_map, hkey, &idx))
		{
			area = &((area_build*)builds.p)[idx];
		}
		else
		{
			idx = (uint64_t)builds.count;
			area = (area_build*)df_array_push(&builds);
			if (area == NULL || df_hash_put(&build_map, hkey, idx) != DD_OK)
			{
				df_array_free(&builds);
				df_hash_free(&build_map);
				return DD_NO_MEMORY;
			}
			area->area_key = area_key;
			area->count = 0u;
			area->latitude_sum = 0.0;
			area->longitude_sum = 0.0;
			area->min_latitude = DBL_MAX;
			area->min_longitude = DBL_MAX;
			area->max_latitude = -DBL_MAX;
			area->max_longitude = -DBL_MAX;
		}

		area->count += count;
		area->latitude_sum += self->location_latitude_sums[cell_index];
		area->longitude_sum += self->location_longitude_sums[cell_index];
		if (self->location_min_latitudes[cell_index] < area->min_latitude)
		{
			area->min_latitude = self->location_min_latitudes[cell_index];
		}
		if (self->location_min_longitudes[cell_index] < area->min_longitude)
		{
			area->min_longitude = self->location_min_longitudes[cell_index];
		}
		if (self->location_max_latitudes[cell_index] > area->max_latitude)
		{
			area->max_latitude = self->location_max_latitudes[cell_index];
		}
		if (self->location_max_longitudes[cell_index] > area->max_longitude)
		{
			area->max_longitude = self->location_max_longitudes[cell_index];
		}
	}

	df_hash_free(&build_map);

	const area_build* build_arr = (const area_build*)builds.p;
	for (size_t i = 0; i < builds.count; ++i)
	{
		const area_build* b = &build_arr[i];
		df_map_location_area* out = (df_map_location_area*)df_array_push(out_areas);
		if (out == NULL)
		{
			df_array_free(&builds);
			return DD_NO_MEMORY;
		}
		memset(out, 0, sizeof *out);
		out->count = b->count;
		out->cell.x = (int32_t)(b->area_key % (uint32_t)map_width);
		out->cell.y = (int32_t)(b->area_key / (uint32_t)map_width);
		out->cell_span = span_i;
		out->position = df_gps_make(b->latitude_sum / (double)b->count, b->longitude_sum / (double)b->count);
		out->min_latitude = b->min_latitude;
		out->min_longitude = b->min_longitude;
		out->max_latitude = b->max_latitude;
		out->max_longitude = b->max_longitude;
		out->place_position = df_gps_empty();
	}

	df_array_free(&builds);
	return df_array_sort(out_areas, cmp_map_location_area, NULL);
}

bool df_index_histograms_find_map_location(const df_index_histograms* self, dd_string name,
                                           struct df_location_cache* locations, df_gps default_location,
                                           df_map_location_area* out_area)
{
	if (locations == NULL)
	{
		return false;
	}

	df_array matches;
	df_array_init(&matches, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(locations, name, 32u, default_location, &matches);

	df_array named_locations;
	df_array_init(&named_locations, sizeof(df_location));
	const df_location_match* match_arr = (const df_location_match*)matches.p;
	for (size_t i = 0; i < matches.count; ++i)
	{
		if (txt_icmp(match_arr[i].location.place, name) == 0)
		{
			df_location* loc = (df_location*)df_array_push(&named_locations);
			if (loc != NULL)
			{
				*loc = match_arr[i].location;
			}
		}
	}
	df_array_free(&matches);

	static const int32_t spans[] = {1, 2, 4, 8, 16, 32, 64};
	df_array areas;
	df_array_init(&areas, sizeof(df_map_location_area));

	bool found_any = false;
	const df_location* nlocs = (const df_location*)named_locations.p;

	for (size_t si = 0; si < sizeof spans / sizeof spans[0] && !found_any; ++si)
	{
		df_array_clear(&areas);
		if (df_index_histograms_map_locations(self, spans[si], &areas) != DD_OK)
		{
			break;
		}
		const df_map_location_area* area_arr = (const df_map_location_area*)areas.p;

		for (size_t ni = 0; ni < named_locations.count && !found_any; ++ni)
		{
			const ld_point map_cell = df_location_heat_map_calc_loc(nlocs[ni].position);
			const df_map_location_area* matched_area = NULL;
			for (size_t ai = 0; ai < areas.count; ++ai)
			{
				if (df_map_location_area_contains(&area_arr[ai], map_cell))
				{
					matched_area = &area_arr[ai];
					break;
				}
			}
			if (matched_area == NULL)
			{
				continue;
			}

			df_location selected = df_location_cache_find_largest(locations, matched_area->min_latitude,
			                                                      matched_area->min_longitude,
			                                                      matched_area->max_latitude,
			                                                      matched_area->max_longitude);
			if (selected.id == 0u)
			{
				selected = df_location_cache_find_closest(locations, matched_area->position.latitude,
				                                          matched_area->position.longitude, NULL);
			}
			if (txt_icmp(selected.place, name) == 0)
			{
				*out_area = *matched_area;
				(void)df_text_copy(dd_slice_of((uint8_t*)out_area->name, sizeof out_area->name), selected.place);
				out_area->state = selected.state;
				out_area->country = selected.country;
				out_area->population = selected.population;
				found_any = true;
			}
		}
	}

	df_array_free(&areas);
	df_array_free(&named_locations);
	return found_any;
}

/* ---- Metadata summary & shared folders ----------------------------------------------------------------------- */

static void index_metadata_summary_release_fn(df_shared* s)
{
	df_index_metadata_summary* ms = (df_index_metadata_summary*)s;
	df_array_free(&ms->distinct_genres);
	df_hash_free(&ms->distinct_genres_by_key);
	df_text_word_counts_free(&ms->distinct_words);
	df_array_free(&ms->sorted_words);
	df_trigram_index_free(&ms->word_trigrams);
	prop_text_summary_free(&ms->distinct_tags);
	df_tag_companion_entry* companions = (df_tag_companion_entry*)ms->tag_companions.p;
	for (size_t i = 0; i < ms->tag_companions.count; ++i)
	{
		df_array_free(&companions[i].counts);
	}
	df_array_free(&ms->tag_companions);
	df_hash_free(&ms->tag_companions_by_key);
	prop_text_summary_free(&ms->distinct_labels);
	prop_text_summary_free(&ms->distinct_people);
	for (size_t i = 0; i < DF_INDEX_MEDIA_KINDS; ++i)
	{
		prop_text_summary_free(&ms->distinct_media[i]);
	}
}

df_index_metadata_summary* df_index_metadata_summary_make(void)
{
	df_index_metadata_summary* ms = (df_index_metadata_summary*)df_shared_alloc(sizeof(df_index_metadata_summary),
	                                                                            DF_SHARED_INDEX_METADATA_SUMMARY,
	                                                                            index_metadata_summary_release_fn);
	if (ms == NULL)
	{
		return NULL;
	}
	df_array_init(&ms->distinct_genres, sizeof(dd_string));
	df_hash_init(&ms->distinct_genres_by_key);
	df_text_word_counts_init(&ms->distinct_words);
	df_array_init(&ms->sorted_words, sizeof(dd_string));
	df_trigram_index_init(&ms->word_trigrams);
	prop_text_summary_init(&ms->distinct_tags);
	df_array_init(&ms->tag_companions, sizeof(df_tag_companion_entry));
	df_hash_init(&ms->tag_companions_by_key);
	prop_text_summary_init(&ms->distinct_labels);
	prop_text_summary_init(&ms->distinct_people);
	for (size_t i = 0; i < DF_INDEX_MEDIA_KINDS; ++i)
	{
		prop_text_summary_init(&ms->distinct_media[i]);
	}
	const dd_allocator* alloc = ms->shared.alloc;
	ms->distinct_genres.alloc = alloc;
	ms->distinct_genres_by_key.alloc = alloc;
	ms->distinct_words.index.alloc = alloc;
	ms->distinct_words.entries.alloc = alloc;
	ms->sorted_words.alloc = alloc;
	ms->word_trigrams.pending.alloc = alloc;
	ms->word_trigrams.grams.alloc = alloc;
	ms->word_trigrams.postings.alloc = alloc;
	ms->tag_companions.alloc = alloc;
	ms->tag_companions_by_key.alloc = alloc;
	return ms;
}

const df_index_metadata_summary* df_index_metadata_summary_retain(const df_index_metadata_summary* s)
{
	return (const df_index_metadata_summary*)df_shared_retain(s != NULL ? &s->shared : NULL);
}

void df_index_metadata_summary_release(const df_index_metadata_summary* s)
{
	df_shared_release(s != NULL ? &s->shared : NULL);
}

static void shared_folders_release_fn(df_shared* s)
{
	df_shared_folders* sf = (df_shared_folders*)s;
	df_array_free(&sf->folders);
	df_hash_free(&sf->by_key);
}

df_shared_folders* df_shared_folders_make(void)
{
	df_shared_folders* sf = (df_shared_folders*)df_shared_alloc(sizeof(df_shared_folders), DF_SHARED_INDEX_FOLDER_LIST,
	                                                            shared_folders_release_fn);
	if (sf == NULL)
	{
		return NULL;
	}
	df_array_init(&sf->folders, sizeof(dd_string));
	df_hash_init(&sf->by_key);
	return sf;
}

const df_shared_folders* df_shared_folders_retain(const df_shared_folders* f)
{
	return (const df_shared_folders*)df_shared_retain(f != NULL ? &f->shared : NULL);
}

void df_shared_folders_release(const df_shared_folders* f)
{
	df_shared_release(f != NULL ? &f->shared : NULL);
}

static dd_status shared_folders_add(df_shared_folders* sf, dd_string folder)
{
	if (folder.len == 0)
	{
		return DD_OK;
	}
	const uint64_t key = df_hash_string_nocase(folder);
	if (df_hash_get(&sf->by_key, key, NULL))
	{
		return DD_OK;
	}
	dd_string* slot = (dd_string*)df_array_push(&sf->folders);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = folder;
	return df_hash_put(&sf->by_key, key, 1u);
}

/* ---- update_summary ------------------------------------------------------------------------------------------ */

typedef struct people_spelling_count
{
	dd_string spelling; /* interned */
	int32_t count;
} people_spelling_count;

typedef struct people_spelling_entry
{
	dd_string key;       /* interned */
	df_array spellings;  /* people_spelling_count */
	df_hash by_spelling; /* (uintptr_t)spelling.p -> index */
} people_spelling_entry;

typedef struct people_spellings_map
{
	df_array entries; /* people_spelling_entry */
	df_hash by_key;   /* df_hash_string_nocase(name) -> index */
} people_spellings_map;

static void people_spellings_free(people_spellings_map* m)
{
	people_spelling_entry* entries = (people_spelling_entry*)m->entries.p;
	for (size_t i = 0; i < m->entries.count; ++i)
	{
		df_array_free(&entries[i].spellings);
		df_hash_free(&entries[i].by_spelling);
	}
	df_array_free(&m->entries);
	df_hash_free(&m->by_key);
}

static void record_people_spelling(people_spellings_map* m, dd_string cached_name)
{
	const uint64_t key = df_hash_string_nocase(cached_name);
	uint64_t eidx = 0;
	people_spelling_entry* entry = NULL;
	if (df_hash_get(&m->by_key, key, &eidx))
	{
		entry = &((people_spelling_entry*)m->entries.p)[eidx];
	}
	else
	{
		eidx = (uint64_t)m->entries.count;
		entry = (people_spelling_entry*)df_array_push(&m->entries);
		if (entry == NULL)
		{
			return;
		}
		entry->key = cached_name;
		df_array_init(&entry->spellings, sizeof(people_spelling_count));
		df_hash_init(&entry->by_spelling);
		(void)df_hash_put(&m->by_key, key, eidx);
	}

	const uint64_t skey = (uint64_t)(uintptr_t)cached_name.p;
	uint64_t sidx = 0;
	if (df_hash_get(&entry->by_spelling, skey, &sidx))
	{
		++((people_spelling_count*)entry->spellings.p)[sidx].count;
	}
	else
	{
		sidx = (uint64_t)entry->spellings.count;
		people_spelling_count* sc = (people_spelling_count*)df_array_push(&entry->spellings);
		if (sc != NULL)
		{
			sc->spelling = cached_name;
			sc->count = 1;
			(void)df_hash_put(&entry->by_spelling, skey, sidx);
		}
	}
}

/* pairs finds a tag's count of a companion while the summary is built; nothing that reads the summary needs it. */
static void record_tag_companion(df_index_metadata_summary* summary, df_hash* pairs, dd_string tag, dd_string companion)
{
	const uint64_t tkey = df_hash_string_nocase(tag);
	uint64_t tidx = 0;
	df_tag_companion_entry* entry = NULL;
	if (df_hash_get(&summary->tag_companions_by_key, tkey, &tidx))
	{
		entry = &((df_tag_companion_entry*)summary->tag_companions.p)[tidx];
	}
	else
	{
		tidx = (uint64_t)summary->tag_companions.count;
		entry = (df_tag_companion_entry*)df_array_push(&summary->tag_companions);
		if (entry == NULL)
		{
			return;
		}
		entry->tag = tag;
		df_array_init(&entry->counts, sizeof(df_tag_companion_count));
		entry->counts.alloc = summary->shared.alloc;
		(void)df_hash_put(&summary->tag_companions_by_key, tkey, tidx);
	}

	const uint64_t ckey = df_hash_combine(tkey, df_hash_string_nocase(companion));
	uint64_t cidx = 0;
	if (df_hash_get(pairs, ckey, &cidx))
	{
		++((df_tag_companion_count*)entry->counts.p)[cidx].count;
	}
	else
	{
		cidx = (uint64_t)entry->counts.count;
		df_tag_companion_count* cc = (df_tag_companion_count*)df_array_push(&entry->counts);
		if (cc != NULL)
		{
			cc->tag = companion;
			cc->count = 1;
			(void)df_hash_put(pairs, ckey, cidx);
		}
	}
}

static bool check_summary_generation(struct df_index_state* self, uint64_t generation)
{
	if (generation == 0u)
	{
		return true;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const bool ok = generation == self->summary_generation;
	sys_mutex_unlock_shared(&self->summary_rw);
	return ok;
}

static int32_t cmp_dd_string_icmp(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return txt_icmp(*(const dd_string*)a, *(const dd_string*)b);
}

bool df_index_state_rebuild_sorted_words(struct df_index_state* self, df_index_metadata_summary* summary,
                                         uint64_t generation)
{
	df_array* sorted = &summary->sorted_words;
	df_array_clear(sorted);
	if (df_array_reserve(sorted, summary->distinct_words.entries.count) != DD_OK)
	{
		return false;
	}

	const df_text_word_count* entries = (const df_text_word_count*)summary->distinct_words.entries.p;
	for (size_t i = 0; i < summary->distinct_words.entries.count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(sorted);
		if (slot == NULL)
		{
			return false;
		}
		*slot = entries[i].word;
	}

	if (df_array_sort(sorted, cmp_dd_string_icmp, NULL) != DD_OK)
	{
		return false;
	}
	if (!check_summary_generation(self, generation))
	{
		return false;
	}

	df_trigram_index_free(&summary->word_trigrams);
	df_trigram_index_init(&summary->word_trigrams);

	const dd_string* words = (const dd_string*)sorted->p;
	for (uint32_t i = 0; i < (uint32_t)sorted->count; ++i)
	{
		if (generation != 0u && (i & 255u) == 0u && !check_summary_generation(self, generation))
		{
			return false;
		}
		if (df_trigram_index_add(&summary->word_trigrams, i, words[i]) != DD_OK)
		{
			return false;
		}
	}

	return df_trigram_index_freeze(&summary->word_trigrams) == DD_OK;
}

static bool scan_summary_folders(struct df_index_state* self, uint64_t generation, const df_array* folders,
                                 df_index_metadata_summary* summary, df_index_histograms* histograms,
                                 df_shared_folders* scanned_other_folders, df_prop_text_summary* distinct_people,
                                 people_spellings_map* people_spellings, at_word_counts* at_words,
                                 df_hash* tag_companion_pairs)
{
	size_t tag_companion_work = 0;
	uint32_t files_until_currency_check = 256u;
	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders->p;

	for (size_t fi = 0; fi < folders->count; ++fi)
	{
		if (!check_summary_generation(self, generation))
		{
			return false;
		}

		const df_index_folder* folder_item = fitems[fi].node;
		const bool is_indexed = folder_item != NULL && folder_item->is_in_collection;

		if (is_indexed)
		{
			for (size_t i = 0; i < folder_item->file_count; ++i)
			{
				if (df_app_is_closing())
				{
					return false;
				}
				if (generation != 0u && --files_until_currency_check == 0u)
				{
					files_until_currency_check = 256u;
					if (!check_summary_generation(self, generation))
					{
						return false;
					}
				}

				const df_index_file* file = &folder_item->files[i];
				char pbuf[DF_PATH_CAP];
				const dd_string path = df_intern(combine_file_path(fitems[fi].path, df_interned_text(file->name),
				                                                   dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));

				df_index_histograms_record(histograms, self->locations, file, path);
				const df_item_metadata* md = file->has_metadata ? &file->metadata : NULL;
				const df_item_details* details = df_item_details_of(md);
				at_word_counts_record(at_words, file, md);

				if (md != NULL)
				{
					if (df_interned_text(md->tags).len > 0)
					{
						dd_string companion_tags[DF_MAX_TAG_COMPANION_TAGS_PER_ITEM];
						size_t companion_count = 0;

						dd_string stack_parts[64];
						size_t part_count = 0;
						dd_status sst = txt_str_split(df_interned_text(md->tags), true, NULL,
						                              (dd_slice_string){stack_parts, 64}, &part_count);
						dd_string* parts_ptr = stack_parts;
						df_array heap_parts;
						df_array_init(&heap_parts, sizeof(dd_string));
						if (sst == DD_TOO_SMALL)
						{
							if (df_array_reserve(&heap_parts, part_count) == DD_OK)
							{
								heap_parts.count = part_count;
								parts_ptr = (dd_string*)heap_parts.p;
								(void)txt_str_split(df_interned_text(md->tags), true, NULL,
								                    (dd_slice_string){parts_ptr, part_count}, &part_count);
							}
							else
							{
								part_count = 0;
							}
						}

						for (size_t pi = 0; pi < part_count; ++pi)
						{
							const dd_string part = parts_ptr[pi];
							const dd_string cached_tag = df_intern(part);
							if (companion_count < DF_MAX_TAG_COMPANION_TAGS_PER_ITEM)
							{
								bool dup = false;
								for (size_t ci = 0; ci < companion_count; ++ci)
								{
									if (txt_icmp(companion_tags[ci], part) == 0)
									{
										dup = true;
										break;
									}
								}
								if (!dup)
								{
									companion_tags[companion_count++] = cached_tag;
								}
							}

							add_prefixed_word_count(&summary->distinct_words, '#', part, 1);
							df_prop_text_summary_entry* tag_entry =
								prop_text_summary_get_or_add(&summary->distinct_tags, cached_tag);
							if (tag_entry != NULL)
							{
								file_group_histogram_record(&tag_entry->counts, file, path);
							}
						}
						df_array_free(&heap_parts);

						for (size_t ti = 0; ti < companion_count; ++ti)
						{
							if (df_app_is_closing())
							{
								return false;
							}
							for (size_t ci = 0; ci < companion_count; ++ci)
							{
								if ((++tag_companion_work & 255u) == 0u)
								{
									if (df_app_is_closing() || !check_summary_generation(self, generation))
									{
										return false;
									}
								}
								if (txt_icmp(companion_tags[ti], companion_tags[ci]) != 0)
								{
									record_tag_companion(summary, tag_companion_pairs, companion_tags[ti],
									                     companion_tags[ci]);
								}
							}
						}
					}

					if (df_interned_text(details->album).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->album));
					}
					if (df_interned_text(details->album_artist).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->album_artist));
					}
					if (df_interned_text(details->artist).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->artist));
					}
					if (df_interned_text(details->audio_codec).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->audio_codec));
					}
					if (df_interned_text(details->bitrate).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->bitrate));
					}
					if (df_interned_text(md->camera_manufacturer).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->camera_manufacturer));
					}
					if (df_interned_text(md->camera_model).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->camera_model));
					}
					if (df_interned_text(details->comment).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->comment));
					}
					if (df_interned_text(details->composer).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->composer));
					}
					if (df_interned_text(details->copyright_creator).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words,
						                           df_interned_text(details->copyright_creator));
					}
					if (df_interned_text(details->copyright_credit).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words,
						                           df_interned_text(details->copyright_credit));
					}
					if (df_interned_text(details->copyright_notice).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words,
						                           df_interned_text(details->copyright_notice));
					}
					if (df_interned_text(details->copyright_source).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words,
						                           df_interned_text(details->copyright_source));
					}
					if (df_interned_text(details->copyright_url).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->copyright_url));
					}
					if (df_interned_text(md->description).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->description));
					}
					if (df_interned_text(details->encoder).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->encoder));
					}
					if (df_interned_text(md->file_name).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->file_name));
					}
					if (df_interned_text(details->genre).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->genre));
						dd_string gparts[32];
						size_t gcount = 0;
						(void)txt_str_split(df_interned_text(details->genre), false, txt_str_is_genre_separator,
						                    (dd_slice_string){gparts, 32}, &gcount);
						const size_t limit = df_min_size(gcount, 32u);
						for (size_t gi = 0; gi < limit; ++gi)
						{
							const dd_string g = txt_str_trim(gparts[gi]);
							if (g.len > 0)
							{
								(void)distinct_genre_add(summary, g);
							}
						}
					}
					if (df_interned_text(md->lens).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->lens));
					}
					if (df_interned_text(md->location_place).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->location_place));
					}
					if (df_interned_text(md->location_country).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->location_country));
					}
					if (df_interned_text(md->location_state).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->location_state));
					}
					if (df_interned_text(details->performer).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->performer));
					}
					if (df_interned_text(details->pixel_format).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->pixel_format));
					}
					if (df_interned_text(details->publisher).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->publisher));
					}
					if (df_interned_text(details->show).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->show));
					}
					if (df_interned_text(details->synopsis).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->synopsis));
					}
					if (df_interned_text(md->title).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(md->title));
					}
					if (df_interned_text(details->video_codec).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->video_codec));
					}
					if (df_interned_text(details->raw_file_name).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->raw_file_name));
					}
					if (df_interned_text(details->system).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->system));
					}
					if (df_interned_text(details->game).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->game));
					}
					if (df_interned_text(details->color_profile).len > 0)
					{
						(void)df_text_count_ranges(&summary->distinct_words, df_interned_text(details->color_profile));
					}

					if (df_interned_text(details->contents).len > 0)
					{
						dd_string cparts[DF_MAX_VOCABULARY_NAMES_PER_ITEM];
						size_t ccount = 0;
						(void)txt_str_split(df_interned_text(details->contents), true, is_newline,
						                    (dd_slice_string){cparts, DF_MAX_VOCABULARY_NAMES_PER_ITEM}, &ccount);
						const size_t limit = df_min_size(ccount, (size_t)DF_MAX_VOCABULARY_NAMES_PER_ITEM);
						for (size_t ci = 0; ci < limit; ++ci)
						{
							const dd_string trimmed = txt_str_trim(cparts[ci]);
							if (trimmed.len > 0)
							{
								(void)df_text_count_ranges(&summary->distinct_words, trimmed);
							}
						}
					}

					if (df_interned_text(details->label).len > 0)
					{
						df_prop_text_summary_entry* lentry = prop_text_summary_get_or_add(&summary->distinct_labels,
						                                                                  df_interned_text(
																							  details->label));
						if (lentry != NULL)
						{
							file_group_histogram_record(&lentry->counts, file, path);
						}
					}

					if (df_interned_text(md->people).len > 0)
					{
						dd_string pparts[64];
						size_t pcount = 0;
						(void)txt_str_split(df_interned_text(md->people), true, NULL, (dd_slice_string){pparts, 64},
						                    &pcount);
						const size_t limit = df_min_size(pcount, 64u);
						for (size_t pi = 0; pi < limit; ++pi)
						{
							const dd_string name = txt_str_trim(pparts[pi]);
							if (name.len == 0)
							{
								continue;
							}
							const dd_string cached = df_intern(name);
							df_prop_text_summary_entry* pentry = prop_text_summary_get_or_add(distinct_people, cached);
							if (pentry != NULL)
							{
								file_group_histogram_record(&pentry->counts, file, path);
							}
							record_people_spelling(people_spellings, cached);
							(void)df_text_count_ranges(&summary->distinct_words, cached);
						}
					}

					media_summary_record(&summary->distinct_media[DF_INDEX_ARTISTS], df_interned_text(details->artist),
					                     txt_str_is_artist_separator, file, path);
					media_summary_record(&summary->distinct_media[DF_INDEX_ALBUMS], df_interned_text(details->album),
					                     NULL, file, path);
					media_summary_record(&summary->distinct_media[DF_INDEX_GENRES], df_interned_text(details->genre),
					                     txt_str_is_genre_separator, file, path);
					media_summary_record(&summary->distinct_media[DF_INDEX_SHOWS], df_interned_text(details->show),
					                     NULL, file, path);

					int16_t r = md->rating;
					if (r >= -1 && r < 6 && r != 0)
					{
						if (r == -1)
						{
							r = 0;
						}
						file_group_histogram_record(&summary->distinct_ratings[r], file, path);
					}
				}
			}
		}
		else
		{
			(void)shared_folders_add(scanned_other_folders, fitems[fi].path);
		}
	}

	return true;
}

void df_index_state_update_summary(struct df_index_state* self, uint64_t generation)
{
	const uint64_t start_ms = df_now_ms();

	if (!check_summary_generation(self, generation))
	{
		return;
	}

	df_index_metadata_summary* summary = df_index_metadata_summary_make();
	df_index_histograms* histograms = df_index_histograms_make();
	df_shared_folders* scanned_other_folders = df_shared_folders_make();
	if (summary == NULL || histograms == NULL || scanned_other_folders == NULL)
	{
		df_index_metadata_summary_release(summary);
		df_index_histograms_release(histograms);
		df_shared_folders_release(scanned_other_folders);
		return;
	}

	df_prop_text_summary distinct_people;
	prop_text_summary_init(&distinct_people);
	people_spellings_map people_spellings;
	df_array_init(&people_spellings.entries, sizeof(people_spelling_entry));
	df_hash_init(&people_spellings.by_key);

	at_word_counts at_words;
	memset(&at_words, 0, sizeof at_words);

	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	if (df_index_state_all_folders(self, &folders) != DD_OK)
	{
		release_folder_items(&folders);
		people_spellings_free(&people_spellings);
		prop_text_summary_free(&distinct_people);
		df_index_metadata_summary_release(summary);
		df_index_histograms_release(histograms);
		df_shared_folders_release(scanned_other_folders);
		return;
	}

	df_hash tag_companion_pairs;
	df_hash_init(&tag_companion_pairs);
	tag_companion_pairs.alloc = df_alloc_for(DF_MEMORY_INDEX_SUMMARY);
	const bool scanned = scan_summary_folders(self, generation, &folders, summary, histograms, scanned_other_folders,
	                                          &distinct_people, &people_spellings, &at_words, &tag_companion_pairs);
	df_hash_free(&tag_companion_pairs);
	release_folder_items(&folders);
	if (!scanned)
	{
		people_spellings_free(&people_spellings);
		prop_text_summary_free(&distinct_people);
		df_index_metadata_summary_release(summary);
		df_index_histograms_release(histograms);
		df_shared_folders_release(scanned_other_folders);
		return;
	}

	at_word_counts_add_to(&at_words, &summary->distinct_words);

	/* docs/faces.md#8-searching: `@face` is offered while face search has found a face in a picture. */
	const df_face_store* store = df_faces_active_store();
	if (store != NULL)
	{
		const df_overview* overview = df_faces_active_overview();
		const uint32_t run_count = df_face_store_run_count(store);
		int32_t pictures = 0;
		for (uint32_t r = 0; r < run_count; ++r)
		{
			const df_picture_run* run = df_face_store_run(store, r);
			if (df_picture_run_is_current(run) && df_faces_holds_faces(store, overview, run))
			{
				++pictures;
			}
		}
		if (overview != NULL)
		{
			df_overview_release(overview);
		}
		df_face_store_release(store);
		if (pictures > 0)
		{
			add_at_word_count(&summary->distinct_words, df_cs("face"), pictures);
		}
	}

	const df_prop_text_summary_entry* dp_entries = (const df_prop_text_summary_entry*)distinct_people.entries.p;
	for (size_t i = 0; i < distinct_people.entries.count; ++i)
	{
		dd_string best = dp_entries[i].text;
		int32_t best_count = 0;
		uint64_t sidx = 0;
		if (df_hash_get(&people_spellings.by_key, df_hash_string_nocase(dp_entries[i].text), &sidx))
		{
			const people_spelling_entry* se = &((const people_spelling_entry*)people_spellings.entries.p)[sidx];
			const people_spelling_count* sc = (const people_spelling_count*)se->spellings.p;
			for (size_t j = 0; j < se->spellings.count; ++j)
			{
				if (sc[j].count > best_count ||
				    (sc[j].count == best_count && (uintptr_t)sc[j].spelling.p < (uintptr_t)best.p))
				{
					best = sc[j].spelling;
					best_count = sc[j].count;
				}
			}
		}
		df_prop_text_summary_entry* dst = prop_text_summary_get_or_add(&summary->distinct_people, best);
		if (dst != NULL)
		{
			dst->counts = dp_entries[i].counts;
		}
	}

	people_spellings_free(&people_spellings);
	prop_text_summary_free(&distinct_people);

	if (!check_summary_generation(self, generation) || !df_index_state_rebuild_sorted_words(self, summary, generation))
	{
		df_index_metadata_summary_release(summary);
		df_index_histograms_release(histograms);
		df_shared_folders_release(scanned_other_folders);
		return;
	}

	for (;;)
	{
		sys_mutex_lock_shared(&self->summary_rw);
		if (generation != 0u && generation != self->summary_generation)
		{
			sys_mutex_unlock_shared(&self->summary_rw);
			df_index_metadata_summary_release(summary);
			df_index_histograms_release(histograms);
			df_shared_folders_release(scanned_other_folders);
			return;
		}
		const df_folder_set* current_other_folders = df_folder_set_retain(self->summary.distinct_other_folders);
		sys_mutex_unlock_shared(&self->summary_rw);

		df_shared_folders* merged_list = df_shared_folders_make();
		if (merged_list == NULL)
		{
			df_folder_set_release(current_other_folders);
			df_index_metadata_summary_release(summary);
			df_index_histograms_release(histograms);
			df_shared_folders_release(scanned_other_folders);
			return;
		}
		const dd_string* scanned_arr = (const dd_string*)scanned_other_folders->folders.p;
		for (size_t i = 0; i < scanned_other_folders->folders.count; ++i)
		{
			(void)shared_folders_add(merged_list, scanned_arr[i]);
		}
		if (current_other_folders != NULL)
		{
			const dd_string* cur_arr = (const dd_string*)current_other_folders->folders.p;
			for (size_t i = 0; i < current_other_folders->folders.count; ++i)
			{
				(void)shared_folders_add(merged_list, cur_arr[i]);
			}
		}
		df_folder_set* merged_other = df_folder_set_make(
			(dd_view_string){(const dd_string*)merged_list->folders.p, merged_list->folders.count});
		df_shared_folders_release(merged_list);
		if (merged_other == NULL)
		{
			df_folder_set_release(current_other_folders);
			df_index_metadata_summary_release(summary);
			df_index_histograms_release(histograms);
			df_shared_folders_release(scanned_other_folders);
			return;
		}

		sys_mutex_lock_exclusive(&self->summary_rw);
		if (generation != 0u && generation != self->summary_generation)
		{
			sys_mutex_unlock_exclusive(&self->summary_rw);
			df_folder_set_release(merged_other);
			df_folder_set_release(current_other_folders);
			df_index_metadata_summary_release(summary);
			df_index_histograms_release(histograms);
			df_shared_folders_release(scanned_other_folders);
			return;
		}
		if (self->summary.distinct_other_folders != current_other_folders)
		{
			sys_mutex_unlock_exclusive(&self->summary_rw);
			df_folder_set_release(merged_other);
			df_folder_set_release(current_other_folders);
			continue;
		}

		const df_index_metadata_summary* old_summary = self->summary.metadata;
		const df_index_histograms* old_histograms = self->summary.histograms;
		const df_folder_set* old_other = self->summary.distinct_other_folders;

		self->summary.metadata = summary;
		self->summary.histograms = histograms;
		self->summary.distinct_other_folders = merged_other;
		sys_mutex_unlock_exclusive(&self->summary_rw);

		df_folder_set_release(current_other_folders);
		df_index_metadata_summary_release(old_summary);
		df_index_histograms_release(old_histograms);
		df_folder_set_release(old_other);
		df_shared_folders_release(scanned_other_folders);
		break;
	}

	df_index_state_invalidate_view(self, DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_TOOLTIP);

	char lbuf[128];
	const int ln = snprintf(lbuf, sizeof lbuf, "Index update summary in %" PRIu64 " ms", df_now_ms() - start_ms);
	if (ln > 0)
	{
		df_log(df_cs("index"), dd_string_make((const uint8_t*)lbuf, (size_t)ln));
	}
}

/* ---- Queries over summary ------------------------------------------------------------------------------------ */

const df_folder_set* df_index_state_distinct_folders(struct df_index_state* self)
{
	if (self == NULL)
	{
		return NULL;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const df_folder_set* folders = df_folder_set_retain(self->summary.distinct_folders);
	sys_mutex_unlock_shared(&self->summary_rw);
	return folders;
}

const df_index_histograms* df_index_state_histograms(struct df_index_state* self)
{
	if (self == NULL)
	{
		return NULL;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_histograms* histograms = df_index_histograms_retain(self->summary.histograms);
	sys_mutex_unlock_shared(&self->summary_rw);
	return histograms;
}

df_file_group_histogram df_index_state_file_types(struct df_index_state* self)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof result);
	const df_index_histograms* h = df_index_state_histograms(self);
	if (h != NULL)
	{
		result = h->file_types;
		df_index_histograms_release(h);
	}
	return result;
}

df_file_group_histogram df_index_state_label_summary(struct df_index_state* self, dd_string label)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof result);
	if (self == NULL)
	{
		return result;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (summary != NULL)
	{
		const df_prop_text_summary_entry* entry = prop_text_summary_find(&summary->distinct_labels, label);
		if (entry != NULL)
		{
			result = entry->counts;
		}
		df_index_metadata_summary_release(summary);
	}
	return result;
}

df_file_group_histogram df_index_state_tag_summary(struct df_index_state* self, dd_string tag)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof result);
	if (self == NULL)
	{
		return result;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (summary != NULL)
	{
		const df_prop_text_summary_entry* entry = prop_text_summary_find(&summary->distinct_tags, tag);
		if (entry != NULL)
		{
			result = entry->counts;
		}
		df_index_metadata_summary_release(summary);
	}
	return result;
}

df_file_group_histogram df_index_state_media_summary(struct df_index_state* self, df_index_media_kind kind,
                                                     dd_string text)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof result);
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (summary != NULL)
	{
		const df_prop_text_summary_entry* entry = prop_text_summary_find(&summary->distinct_media[kind], text);
		if (entry != NULL)
		{
			result = entry->counts;
		}
		df_index_metadata_summary_release(summary);
	}
	return result;
}

df_file_group_histogram df_index_state_rating_summary(struct df_index_state* self, int32_t rating)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof result);
	if (self == NULL || rating < -1 || rating == 0 || rating > 5)
	{
		return result;
	}
	if (rating == -1)
	{
		rating = 0;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (summary != NULL)
	{
		result = summary->distinct_ratings[rating];
		df_index_metadata_summary_release(summary);
	}
	return result;
}

df_file_group_histogram df_index_state_person_summary(struct df_index_state* self, dd_string name)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof result);
	if (self == NULL)
	{
		return result;
	}
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (summary != NULL)
	{
		const df_prop_text_summary_entry* entry = prop_text_summary_find(&summary->distinct_people, name);
		if (entry != NULL)
		{
			result = entry->counts;
		}
		df_index_metadata_summary_release(summary);
	}
	return result;
}

dd_status df_index_state_distinct_tags(struct df_index_state* self, df_array* out_entries)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	dd_status st = DD_OK;
	if (summary != NULL)
	{
		st = df_array_append(out_entries, df_array_bytes(&summary->distinct_tags.entries));
		df_index_metadata_summary_release(summary);
	}
	return st;
}

dd_status df_index_state_distinct_labels(struct df_index_state* self, df_array* out_entries)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	dd_status st = DD_OK;
	if (summary != NULL)
	{
		st = df_array_append(out_entries, df_array_bytes(&summary->distinct_labels.entries));
		df_index_metadata_summary_release(summary);
	}
	return st;
}

static int32_t cmp_prop_text_summary_by_count_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_prop_text_summary_entry* left = (const df_prop_text_summary_entry*)a;
	const df_prop_text_summary_entry* right = (const df_prop_text_summary_entry*)b;
	const uint64_t ca = df_file_group_histogram_total_items(&left->counts).count;
	const uint64_t cb = df_file_group_histogram_total_items(&right->counts).count;
	if (ca != cb)
	{
		return ca > cb ? -1 : 1;
	}
	return txt_icmp(left->text, right->text);
}

static int32_t cmp_prop_text_summary_by_text(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return txt_icmp(((const df_prop_text_summary_entry*)a)->text, ((const df_prop_text_summary_entry*)b)->text);
}

dd_status df_index_state_distinct_media(struct df_index_state* self, df_index_media_kind kind, size_t limit,
                                        df_array* out_entries)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	dd_status st = DD_OK;
	if (summary != NULL)
	{
		st = df_array_append(out_entries, df_array_bytes(&summary->distinct_media[kind].entries));
		df_index_metadata_summary_release(summary);
	}
	if (st == DD_OK && out_entries->count > limit)
	{
		st = df_array_sort(out_entries, cmp_prop_text_summary_by_count_desc, NULL);
		out_entries->count = limit;
	}
	if (st == DD_OK && out_entries->count > 1u)
	{
		st = df_array_sort(out_entries, cmp_prop_text_summary_by_text, NULL);
	}
	return st;
}

dd_status df_index_state_distinct_people(struct df_index_state* self, df_array* out_entries)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	dd_status st = DD_OK;
	if (summary != NULL)
	{
		st = df_array_append(out_entries, df_array_bytes(&summary->distinct_people.entries));
		df_index_metadata_summary_release(summary);
	}
	if (st == DD_OK && out_entries->count > 1u)
	{
		st = df_array_sort(out_entries, cmp_prop_text_summary_by_count_desc, NULL);
	}
	return st;
}

dd_status df_index_state_distinct_genres(struct df_index_state* self, df_array* out)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	dd_status st = DD_OK;
	if (summary != NULL)
	{
		st = df_array_append(out, df_array_bytes(&summary->distinct_genres));
		df_index_metadata_summary_release(summary);
	}
	return st;
}

typedef struct count_and_size
{
	uint64_t count;
	uint64_t size;
} count_and_size;

static count_and_size sum_items(struct df_index_state* self, const df_index_folder* folder, bool with_subfolders)
{
	count_and_size result = {0, 0};
	if (folder == NULL)
	{
		return result;
	}

	if (with_subfolders)
	{
		for (size_t i = 0; i < folder->child_count; ++i)
		{
			char cbuf[DF_PATH_CAP];
			const dd_string child_path = combine_file_path(folder->path, folder->children[i],
			                                               dd_slice_of((uint8_t*)cbuf, sizeof cbuf));
			const df_index_folder* sub = df_index_state_find_folder(self, child_path);
			if (sub != NULL)
			{
				const count_and_size sub_sum = sum_items(self, sub, true);
				result.count += sub_sum.count;
				result.size += sub_sum.size;
				df_index_folder_release(sub);
			}
		}
	}

	for (size_t i = 0; i < folder->file_count; ++i)
	{
		result.size += folder->files[i].size;
		++result.count;
	}

	return result;
}

dd_status df_index_state_includes_with_totals(struct df_index_state* self, df_array* out)
{
	df_array includes;
	df_array_init(&includes, sizeof(dd_string));
	df_hash without_subfolders;
	df_hash_init(&without_subfolders);

	sys_mutex_lock_shared((sys_mutex*)&self->summary_rw);
	const dd_status st = df_array_copy(&includes, &self->summary.roots.folders);
	const dd_string* wo = (const dd_string*)self->summary.roots_without_subfolders.p;
	for (size_t i = 0; i < self->summary.roots_without_subfolders.count && st == DD_OK; ++i)
	{
		(void)df_hash_put(&without_subfolders, df_hash_string_nocase(wo[i]), 1u);
	}
	sys_mutex_unlock_shared((sys_mutex*)&self->summary_rw);

	if (st != DD_OK)
	{
		df_array_free(&includes);
		df_hash_free(&without_subfolders);
		return st;
	}

	const dd_string* inc_arr = (const dd_string*)includes.p;
	for (size_t i = 0; i < includes.count; ++i)
	{
		const dd_string f = inc_arr[i];
		uint64_t size = 0;
		uint64_t count = 0;
		const df_index_folder* existing = df_index_state_find_folder(self, f);
		if (existing != NULL)
		{
			const bool recurse = !df_hash_get(&without_subfolders, df_hash_string_nocase(f), NULL);
			const count_and_size sum = sum_items(self, existing, recurse);
			size = sum.size;
			count = sum.count;
			df_index_folder_release(existing);
		}
		df_folder_total* ft = (df_folder_total*)df_array_push(out);
		if (ft == NULL)
		{
			df_array_free(&includes);
			df_hash_free(&without_subfolders);
			return DD_NO_MEMORY;
		}
		ft->folder = f;
		ft->count = count;
		ft->size = size;
	}

	df_array_free(&includes);
	df_hash_free(&without_subfolders);
	return DD_OK;
}

/* ---- Auto-complete ------------------------------------------------------------------------------------------- */

typedef struct word_count_pair
{
	dd_string word;
	int32_t count;
} word_count_pair;

static int32_t cmp_word_count_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const word_count_pair* left = (const word_count_pair*)a;
	const word_count_pair* right = (const word_count_pair*)b;
	if (left->count != right->count)
	{
		return left->count > right->count ? -1 : 1;
	}
	return txt_icmp(left->word, right->word);
}

static size_t word_lower_bound(const dd_string* words, size_t count, dd_string query)
{
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (txt_icmp(words[mid], query) < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static void add_ac_word(df_array* out, dd_string word, const txt_find_part* parts, size_t part_count,
                        int32_t occurrences)
{
	df_auto_complete_word* ac = (df_auto_complete_word*)df_array_push(out);
	if (ac == NULL)
	{
		return;
	}
	memset(ac, 0, sizeof *ac);
	(void)df_text_copy(dd_slice_of((uint8_t*)ac->text, sizeof ac->text), word);
	ac->highlight_count = df_min_size(part_count, sizeof ac->highlights / sizeof ac->highlights[0]);
	if (ac->highlight_count > 0 && parts != NULL)
	{
		memcpy(ac->highlights, parts, ac->highlight_count * sizeof(txt_find_part));
	}
	ac->occurrences = occurrences;
}

dd_status df_index_state_auto_complete_words(struct df_index_state* self, dd_string query, size_t max_results,
                                             df_array* out)
{
	LD_CHECK(!df_is_ui_thread());

	sys_mutex_lock_shared((sys_mutex*)&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared((sys_mutex*)&self->summary_rw);

	if (summary == NULL)
	{
		return DD_OK;
	}

	const dd_string* sorted = (const dd_string*)summary->sorted_words.p;
	const size_t sorted_count = summary->sorted_words.count;

	size_t prefix_first = 0;
	size_t prefix_last = sorted_count;
	if (query.len > 0)
	{
		prefix_first = word_lower_bound(sorted, sorted_count, query);
		prefix_last = prefix_first;
		while (prefix_last < sorted_count && txt_str_starts(sorted[prefix_last], query))
		{
			++prefix_last;
		}
	}

	df_array prefix_words;
	df_array_init(&prefix_words, sizeof(word_count_pair));
	const df_text_word_count* word_entries = (const df_text_word_count*)summary->distinct_words.entries.p;

	for (size_t i = prefix_first; i < prefix_last; ++i)
	{
		uint64_t idx = 0;
		const int32_t cnt = df_hash_get(&summary->distinct_words.index, df_hash_string_nocase(sorted[i]), &idx)
		                        ? word_entries[idx].count
		                        : 0;
		word_count_pair* p = (word_count_pair*)df_array_push(&prefix_words);
		if (p != NULL)
		{
			p->word = sorted[i];
			p->count = cnt;
		}
	}

	(void)df_array_sort(&prefix_words, cmp_word_count_desc, NULL);
	const size_t prefix_taken = df_min_size(prefix_words.count, max_results);
	const word_count_pair* pw = (const word_count_pair*)prefix_words.p;

	for (size_t i = 0; i < prefix_taken; ++i)
	{
		const txt_find_part part = {0u, (uint32_t)txt_matched_text_byte_length(pw[i].word, 0, query)};
		add_ac_word(out, pw[i].word, &part, 1u, pw[i].count);
	}
	df_array_free(&prefix_words);

	if (query.len > 2u && out->count < max_results)
	{
		bool has_ws = false;
		for (size_t i = 0; i < query.len; ++i)
		{
			const uint8_t c = query.p[i];
			if (c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r')
			{
				has_ws = true;
				break;
			}
		}

		df_array candidates;
		df_array_init(&candidates, sizeof(uint32_t));
		bool has_candidates = false;
		if (!has_ws)
		{
			(void)df_trigram_index_candidates(&summary->word_trigrams, query, &has_candidates, &candidates);
		}

		if (has_candidates)
		{
			const uint32_t* cids = (const uint32_t*)candidates.p;
			for (size_t i = 0; i < candidates.count && out->count < max_results; ++i)
			{
				const uint32_t id = cids[i];
				if ((size_t)id >= sorted_count)
				{
					continue;
				}
				const dd_string word = sorted[id];
				if (txt_str_starts(word, query))
				{
					continue;
				}
				txt_find_part parts[DF_AUTOCOMPLETE_MAX_PARTS];
				txt_find_result fres = {false, 0};
				if (txt_ifind2(word, query, 0, (txt_find_part_slice){parts, DF_AUTOCOMPLETE_MAX_PARTS}, &fres) ==
				        DD_OK &&
				    fres.found)
				{
					uint64_t idx = 0;
					const int32_t cnt = df_hash_get(&summary->distinct_words.index, df_hash_string_nocase(word), &idx)
					                        ? word_entries[idx].count
					                        : 0;
					add_ac_word(out, word, parts, fres.count, cnt);
				}
			}
		}
		else
		{
			for (size_t i = 0; i < summary->distinct_words.entries.count && out->count < max_results; ++i)
			{
				const dd_string word = word_entries[i].word;
				if (txt_str_starts(word, query))
				{
					continue;
				}
				txt_find_part parts[DF_AUTOCOMPLETE_MAX_PARTS];
				txt_find_result fres = {false, 0};
				if (txt_ifind2(word, query, 0, (txt_find_part_slice){parts, DF_AUTOCOMPLETE_MAX_PARTS}, &fres) ==
				        DD_OK &&
				    fres.found)
				{
					add_ac_word(out, word, parts, fres.count, word_entries[i].count);
				}
			}
		}
		df_array_free(&candidates);
	}

	df_index_metadata_summary_release(summary);
	return DD_OK;
}

dd_status df_index_state_auto_complete_tag_companions(struct df_index_state* self, dd_view_string tags,
                                                      dd_string prefix, size_t max_results, df_array* out)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	if (summary == NULL)
	{
		return DD_OK;
	}

	df_array ranked;
	df_array_init(&ranked, sizeof(word_count_pair));
	df_hash score_map;
	df_hash_init(&score_map);

	const df_tag_companion_entry* tentries = (const df_tag_companion_entry*)summary->tag_companions.p;
	for (size_t ti = 0; ti < tags.len; ++ti)
	{
		uint64_t tidx = 0;
		if (!df_hash_get(&summary->tag_companions_by_key, df_hash_string_nocase(tags.p[ti]), &tidx))
		{
			continue;
		}
		const df_tag_companion_entry* te = &tentries[tidx];
		const df_tag_companion_count* comps = (const df_tag_companion_count*)te->counts.p;
		for (size_t ci = 0; ci < te->counts.count; ++ci)
		{
			const dd_string companion = comps[ci].tag;
			if (prefix.len > 0 && !txt_str_starts(companion, prefix))
			{
				continue;
			}
			bool in_tags = false;
			for (size_t ei = 0; ei < tags.len; ++ei)
			{
				if (txt_icmp(tags.p[ei], companion) == 0)
				{
					in_tags = true;
					break;
				}
			}
			if (in_tags)
			{
				continue;
			}
			const uint64_t ckey = df_hash_string_nocase(companion);
			uint64_t ridx = 0;
			if (df_hash_get(&score_map, ckey, &ridx))
			{
				((word_count_pair*)ranked.p)[ridx].count += comps[ci].count;
			}
			else
			{
				ridx = (uint64_t)ranked.count;
				word_count_pair* wp = (word_count_pair*)df_array_push(&ranked);
				if (wp != NULL)
				{
					wp->word = companion;
					wp->count = comps[ci].count;
					(void)df_hash_put(&score_map, ckey, ridx);
				}
			}
		}
	}

	df_hash_free(&score_map);
	(void)df_array_sort(&ranked, cmp_word_count_desc, NULL);

	const word_count_pair* rarr = (const word_count_pair*)ranked.p;
	for (size_t i = 0; i < ranked.count && out->count < max_results; ++i)
	{
		const dd_string hash_tag = intern_prefixed('#', rarr[i].word);
		if (prefix.len == 0)
		{
			add_ac_word(out, hash_tag, NULL, 0, rarr[i].count);
		}
		else
		{
			const txt_find_part part = {1u, (uint32_t)prefix.len};
			add_ac_word(out, hash_tag, &part, 1u, rarr[i].count);
		}
	}

	df_array_free(&ranked);
	df_index_metadata_summary_release(summary);
	return DD_OK;
}

size_t df_index_state_tag_companion_entry_count(struct df_index_state* self)
{
	sys_mutex_lock_shared(&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared(&self->summary_rw);

	if (summary == NULL)
	{
		return 0;
	}
	size_t result = 0;
	const df_tag_companion_entry* tentries = (const df_tag_companion_entry*)summary->tag_companions.p;
	for (size_t i = 0; i < summary->tag_companions.count; ++i)
	{
		result += tentries[i].counts.count;
	}
	df_index_metadata_summary_release(summary);
	return result;
}

static int32_t cmp_ac_word_rank(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_auto_complete_word* left = (const df_auto_complete_word*)a;
	const df_auto_complete_word* right = (const df_auto_complete_word*)b;
	if (left->occurrences != right->occurrences)
	{
		return left->occurrences > right->occurrences ? -1 : 1;
	}
	return txt_icmp(dd_string_cstr(left->text), dd_string_cstr(right->text));
}

dd_status df_index_state_auto_complete_people(struct df_index_state* self, dd_string query, size_t max_results,
                                              df_array* out)
{
	sys_mutex_lock_shared((sys_mutex*)&self->summary_rw);
	const df_index_metadata_summary* summary = df_index_metadata_summary_retain(self->summary.metadata);
	sys_mutex_unlock_shared((sys_mutex*)&self->summary_rw);

	const df_roster* roster = self->faces != NULL ? df_face_book_people(&self->faces->book) : NULL;

	df_array people;
	df_array_init(&people, sizeof(word_count_pair));
	df_hash people_map;
	df_hash_init(&people_map);

	if (summary != NULL)
	{
		const df_prop_text_summary_entry* p_entries = (const df_prop_text_summary_entry*)
		                                                  summary->distinct_people.entries.p;
		for (size_t i = 0; i < summary->distinct_people.entries.count; ++i)
		{
			const dd_string name = roster != NULL ? df_roster_canonical_name(roster, p_entries[i].text)
			                                      : p_entries[i].text;
			const uint64_t key = df_hash_string_nocase(name);
			const int64_t add = (int64_t)df_file_group_histogram_total_items(&p_entries[i].counts).count;
			uint64_t idx = 0;
			if (df_hash_get(&people_map, key, &idx))
			{
				word_count_pair* wp = &((word_count_pair*)people.p)[idx];
				const int64_t sum = (int64_t)wp->count + add;
				wp->count = (int32_t)(sum > INT32_MAX ? INT32_MAX : sum);
			}
			else
			{
				idx = (uint64_t)people.count;
				word_count_pair* wp = (word_count_pair*)df_array_push(&people);
				if (wp != NULL)
				{
					wp->word = name;
					wp->count = (int32_t)(add > INT32_MAX ? INT32_MAX : add);
					(void)df_hash_put(&people_map, key, idx);
				}
			}
		}
		df_index_metadata_summary_release(summary);
	}

	const bool faces_enabled = self->faces != NULL && df_face_search_is_enabled(self->faces);
	if (faces_enabled)
	{
		const df_overview* overview = df_faces_active_overview();
		if (overview != NULL)
		{
			const df_count_adjustment* adjs = (const df_count_adjustment*)overview->count_adjustments.p;
			const size_t adj_count = overview->count_adjustments.count;
			for (size_t i = 0; i < adj_count; ++i)
			{
				const dd_string name = roster != NULL ? df_roster_canonical_name(roster, adjs[i].name) : adjs[i].name;
				const uint64_t key = df_hash_string_nocase(name);
				uint64_t idx = 0;
				if (df_hash_get(&people_map, key, &idx))
				{
					word_count_pair* wp = &((word_count_pair*)people.p)[idx];
					const int64_t sum = (int64_t)wp->count + adjs[i].delta;
					wp->count = (int32_t)df_clamp_i32((int32_t)(sum > INT32_MAX ? INT32_MAX : sum), 0, INT32_MAX);
				}
				else
				{
					idx = (uint64_t)people.count;
					word_count_pair* wp = (word_count_pair*)df_array_push(&people);
					if (wp != NULL)
					{
						wp->word = name;
						wp->count = (int32_t)(adjs[i].delta > 0 ? adjs[i].delta : 0);
						(void)df_hash_put(&people_map, key, idx);
					}
				}
			}
			df_overview_release(overview);
		}

		if (roster != NULL)
		{
			const df_kept_person* kp = (const df_kept_person*)roster->people.p;
			for (size_t i = 0; i < roster->people.count; ++i)
			{
				const uint64_t key = df_hash_string_nocase(kp[i].name);
				if (!df_hash_get(&people_map, key, NULL))
				{
					const uint64_t idx = (uint64_t)people.count;
					word_count_pair* wp = (word_count_pair*)df_array_push(&people);
					if (wp != NULL)
					{
						wp->word = kp[i].name;
						wp->count = 0;
						(void)df_hash_put(&people_map, key, idx);
					}
				}
			}
		}
	}

	df_array starting;
	df_array_init(&starting, sizeof(df_auto_complete_word));
	df_array containing;
	df_array_init(&containing, sizeof(df_auto_complete_word));

	const word_count_pair* parr = (const word_count_pair*)people.p;
	for (size_t i = 0; i < people.count; ++i)
	{
		if (faces_enabled && parr[i].count == 0)
		{
			/* Check if person was removed by count_adjustments vs added by roster */
			bool in_roster = roster != NULL && df_roster_named(roster, parr[i].word) != NULL;
			if (!in_roster)
			{
				continue;
			}
		}
		const size_t word = df_find_name_word(parr[i].word, query);
		if (query.len == 0 || word != SIZE_MAX)
		{
			if (query.len == 0)
			{
				add_ac_word(&starting, parr[i].word, NULL, 0, parr[i].count);
			}
			else
			{
				const txt_find_part part = {(uint32_t)word, (uint32_t)query.len};
				add_ac_word(&starting, parr[i].word, &part, 1u, parr[i].count);
			}
		}
		else
		{
			txt_find_part parts[DF_AUTOCOMPLETE_MAX_PARTS];
			txt_find_result fres = {false, 0};
			if (txt_ifind2(parr[i].word, query, 0, (txt_find_part_slice){parts, DF_AUTOCOMPLETE_MAX_PARTS}, &fres) ==
			        DD_OK &&
			    fres.found)
			{
				add_ac_word(&containing, parr[i].word, parts, fres.count, parr[i].count);
			}
		}
	}

	if (roster != NULL)
	{
		df_roster_release(roster);
	}
	df_hash_free(&people_map);
	df_array_free(&people);

	(void)df_array_sort(&starting, cmp_ac_word_rank, NULL);
	(void)df_array_sort(&containing, cmp_ac_word_rank, NULL);

	const df_auto_complete_word* sarr = (const df_auto_complete_word*)starting.p;
	for (size_t i = 0; i < starting.count && out->count < max_results; ++i)
	{
		df_auto_complete_word* slot = (df_auto_complete_word*)df_array_push(out);
		if (slot != NULL)
		{
			*slot = sarr[i];
		}
	}
	const df_auto_complete_word* carr = (const df_auto_complete_word*)containing.p;
	for (size_t i = 0; i < containing.count && out->count < max_results; ++i)
	{
		df_auto_complete_word* slot = (df_auto_complete_word*)df_array_push(out);
		if (slot != NULL)
		{
			*slot = carr[i];
		}
	}

	df_array_free(&starting);
	df_array_free(&containing);
	return DD_OK;
}

static uint32_t collection_items_near(const df_location_heat_map* heat_map, df_gps coord)
{
	if (!df_gps_is_valid(coord))
	{
		return 0u;
	}
	const int32_t map_width = DF_HEAT_MAP_WIDTH;
	const int32_t map_height = DF_HEAT_MAP_HEIGHT;
	const ld_point cell = df_location_heat_map_calc_loc(coord);
	uint32_t total = 0u;

	for (int32_t dy = -1; dy <= 1; ++dy)
	{
		const int32_t y = cell.y + dy;
		if (y < 0 || y >= map_height)
		{
			continue;
		}
		for (int32_t dx = -1; dx <= 1; ++dx)
		{
			const int32_t x = ((cell.x + dx) % map_width + map_width) % map_width;
			total += heat_map->coordinates[y * map_width + x];
		}
	}
	return total;
}

static int32_t cmp_ac_word_occ_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_auto_complete_word* left = (const df_auto_complete_word*)a;
	const df_auto_complete_word* right = (const df_auto_complete_word*)b;
	if (left->occurrences != right->occurrences)
	{
		return left->occurrences > right->occurrences ? -1 : 1;
	}
	return 0;
}

dd_status df_index_state_auto_complete_locations(struct df_index_state* self, dd_string query, size_t max_results,
                                                 df_location_level level, df_array* out)
{
	if (query.len == 0)
	{
		return DD_OK;
	}

	sys_mutex_lock_shared((sys_mutex*)&self->summary_rw);
	const df_index_histograms* summary = df_index_histograms_retain(self->summary.histograms);
	sys_mutex_unlock_shared((sys_mutex*)&self->summary_rw);

	if (summary == NULL)
	{
		return DD_OK;
	}

	df_array matches;
	df_array_init(&matches, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(self->locations, query, (uint32_t)(max_results * 4u),
	                                      df_setting()->default_location, &matches);

	df_hash seen;
	df_hash_init(&seen);

	const df_location_match* marr = (const df_location_match*)matches.p;
	for (size_t i = 0; i < matches.count; ++i)
	{
		char qbuf[DF_LINE_CAP];
		dd_string name = df_string_empty();
		switch (level)
		{
		case DF_LOCATION_LEVEL_STATE: name = marr[i].location.state; break;
		case DF_LOCATION_LEVEL_COUNTRY: name = marr[i].location.country; break;
		case DF_LOCATION_LEVEL_ANY:
		case DF_LOCATION_LEVEL_PLACE:
			name = df_qualified_name(&marr[i].location, dd_slice_of((uint8_t*)qbuf, sizeof qbuf));
			break;
		}

		if (name.len == 0)
		{
			continue;
		}
		const uint64_t nkey = df_hash_string_nocase(name);
		if (df_hash_get(&seen, nkey, NULL))
		{
			continue;
		}
		(void)df_hash_put(&seen, nkey, 1u);

		size_t dummy = 0;
		if ((level == DF_LOCATION_LEVEL_STATE || level == DF_LOCATION_LEVEL_COUNTRY) && !txt_ifind(name, query, &dummy))
		{
			continue;
		}

		df_search s;
		df_search_init(&s);
		(void)df_search_add_location_name(&s, name, level);
		char tbuf[DF_LINE_CAP];
		const dd_string text = df_search_text(&s, dd_slice_of((uint8_t*)tbuf, sizeof tbuf));

		txt_find_part part = {0, 0};
		size_t part_count = 0;
		size_t found_at = 0;
		if (txt_ifind(text, query, &found_at))
		{
			part.offset = (uint32_t)found_at;
			part.length = (uint32_t)txt_matched_text_byte_length(text, found_at, query);
			part_count = 1u;
		}

		const uint32_t near = collection_items_near(&summary->locations, marr[i].location.position);
		add_ac_word(out, text, part_count > 0 ? &part : NULL, part_count, (int32_t)near);
	}

	df_hash_free(&seen);
	df_array_free(&matches);
	df_index_histograms_release(summary);

	(void)df_array_sort(out, cmp_ac_word_occ_desc, NULL);
	if (out->count > max_results)
	{
		out->count = max_results;
	}
	return DD_OK;
}

static size_t find_last_slash(dd_string path)
{
	size_t i = path.len;
	while (i > 0)
	{
		--i;
		if (txt_str_is_slash(path.p[i]))
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static void add_ac_folder(df_array* out, dd_string folder, const txt_find_part* parts, size_t part_count)
{
	df_auto_complete_folder* ac = (df_auto_complete_folder*)df_array_push(out);
	if (ac == NULL)
	{
		return;
	}
	ac->path = folder;
	ac->highlight_count = df_min_size(part_count, sizeof ac->highlights / sizeof ac->highlights[0]);
	if (ac->highlight_count > 0 && parts != NULL)
	{
		memcpy(ac->highlights, parts, ac->highlight_count * sizeof(txt_find_part));
	}
}

dd_status df_index_state_auto_complete_folders(struct df_index_state* self, dd_string query, size_t max_results,
                                               df_array* out)
{
	LD_CHECK(!df_is_ui_thread());

	const df_folder_set* folder_sets[3];
	sys_mutex_lock_shared(&self->summary_rw);
	folder_sets[0] = df_folder_set_retain(self->summary.distinct_prime_folders);
	folder_sets[1] = df_folder_set_retain(self->summary.distinct_folders);
	folder_sets[2] = df_folder_set_retain(self->summary.distinct_other_folders);
	sys_mutex_unlock_shared(&self->summary_rw);

	for (size_t si = 0; si < 3u; ++si)
	{
		const df_folder_set* folders = folder_sets[si];
		if (folders == NULL)
		{
			continue;
		}
		const dd_string* farr = (const dd_string*)folders->folders.p;
		for (size_t fi = 0; fi < folders->folders.count; ++fi)
		{
			const dd_string folder = farr[fi];
			const size_t last_slash = find_last_slash(folder);
			const size_t name_pos = last_slash == SIZE_MAX ? 0u : last_slash + 1u;

			if (query.len > 2u)
			{
				txt_find_part parts[DF_AUTOCOMPLETE_MAX_PARTS];
				txt_find_result fres = {false, 0};
				const dd_string tail = dd_string_make(folder.p + name_pos, folder.len - name_pos);
				(void)txt_ifind2(tail, query, name_pos, (txt_find_part_slice){parts, DF_AUTOCOMPLETE_MAX_PARTS}, &fres);
				if (!fres.found && name_pos != 0u)
				{
					(void)txt_ifind2(folder, query, 0, (txt_find_part_slice){parts, DF_AUTOCOMPLETE_MAX_PARTS}, &fres);
				}
				if (fres.found)
				{
					add_ac_folder(out, folder, parts, fres.count);
					if (out->count > max_results)
					{
						break;
					}
				}
			}
			else
			{
				const dd_string tail = dd_string_make(folder.p + name_pos, folder.len - name_pos);
				if (txt_str_starts(tail, query))
				{
					const txt_find_part part = {(uint32_t)name_pos,
					                            (uint32_t)txt_matched_text_byte_length(folder, name_pos, query)};
					add_ac_folder(out, folder, &part, 1u);
					if (out->count > max_results)
					{
						break;
					}
				}
				else if (txt_str_starts(folder, query))
				{
					const txt_find_part part = {0u, (uint32_t)txt_matched_text_byte_length(folder, 0, query)};
					add_ac_folder(out, folder, &part, 1u);
					if (out->count > max_results)
					{
						break;
					}
				}
			}
		}
	}

	for (size_t si = 0; si < 3u; ++si)
	{
		df_folder_set_release(folder_sets[si]);
	}
	return DD_OK;
}
