// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Item representation and selection: immutable index folder blocks, the UI listing of item records,
// item sets, display information, histograms, date/location summaries, thumbnail priority/trimming,
// group keys and group sorting, presence/summary formatting, and item renaming.

#include "model_items.h"

#include "app.h"
#include "app_perf.h"
#include "app_settings.h"
#include "df_async.h"
#include "model.h"
#include "model_index.h"
#include "model_locations.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/bind.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* ---- Thumbnail progress (state bits documented in model_items.h) --------------------------------------------- */

/*
   Thumbnail progress for one item, UI-thread owned.
   These are one word rather than separate bools because they interlock: DF_THUMBNAIL_LOAD_BLOCKED is read as
   a set, and a single flag left stuck strands the item on its file-type placeholder for the rest of the session
   with no error anywhere - the historical failure mode in this area.

     DF_THUMBNAIL_DB_QUERY_PENDING     Set at construction, cleared by df_item_begin_db_thumbnail_query when
                                       the item first becomes visible. Blocks loading until SQLite has had its
                                       chance, so a scan never regenerates a thumbnail the database already holds.
     DF_THUMBNAIL_DB_QUERY_IN_FLIGHT   Set by the caller that queues the query, cleared by its answer.
     DF_THUMBNAIL_LOADING              Claimed on the UI thread when the item enters the visible plan, released
                                       when that scan completes or is superseded.
     DF_THUMBNAIL_LOAD_FAILED          The scan produced nothing; cleared when a cloud placeholder is hydrated.
     DF_THUMBNAIL_SHELL_PENDING        A cloud (offline) thumbnail fetch is in flight.
     DF_THUMBNAIL_SHELL_RETRY_PENDING  The provider returned a generic icon; retried on a 1.5s cadence.
     DF_THUMBNAIL_STAGING_SURFACE      An encoded image is being decoded to a surface on the stage queue.
     DF_THUMBNAIL_STAGING_REQUESTED    A restage was asked for while one was running; coalesces to one follow-up.
     DF_THUMBNAIL_INVALIDATE_ON_STAGE  A caller asked to be told when staging lands.
     DF_THUMBNAIL_SURFACE_CACHED       The held surfaces are current for the held images.
     DF_THUMBNAIL_TEXTURE_IS_COVER_ART Which of the two surfaces the cached GPU texture was built from.
     DF_THUMBNAIL_FADE_PENDING         The next render should start the fade-in animation.

   The images and their surfaces are held once per item key, in a thumbnail entry every copy of the item shares, and
   the staging bits - STAGING_SURFACE, STAGING_REQUESTED, INVALIDATE_ON_STAGE, TOOLTIP_ON_STAGE and SURFACE_CACHED -
   are the entry's first. A landing mirrors them onto the live copies it reaches, but a copy outside every listing
   misses it, so staging decides on the entry's bits, never a copy's. STAGING_REQUESTED only coalesces requests here
   and is not carried into a rebuilt copy. The entry also numbers its surfaces: surface_version, a new number from one
   counter whenever they change, so a texture made from them knows when it is out of date. A stage that produced no
   surface for the images held sets stage_failed, so a corrupt image is decoded once, not on every paint; new images
   clear it.

   The store is bounded by df_item_trim_thumbnails. Each entry keeps the bytes it holds counted, and a trim lets go of
   what is far from the screen: surfaces beyond a screen of it, images once the nearer ones fill three quarters of the
   budget, and every entry no live copy needs. What a copy shows, is selected, or waits on is never let go. A copy that
   loses its images loses its HAS flags and asks the database again when it is next shown, as in C++.
*/

enum
{
	DF_RATING_BASE_NUM = 6,
	DF_RATING_REJECT_NUM = 7
};

/* ---- Module-static state (UI-thread owned) ------------------------------------------------------------------- */

typedef struct df_item_thumb_entry
{
	uint64_t key;
	const df_encoded_image* thumbnail;
	const df_encoded_image* cover_art;
	const df_image* thumbnail_surface;
	const df_image* cover_art_surface;
	uint64_t surface_generation;
	uint64_t surface_version;
	size_t blob_bytes;    /* the images' bytes, as last counted */
	size_t surface_bytes; /* the surfaces' bytes, as last counted */
	uint32_t thumbnail_state;
	uint32_t blob_mark;    /* the trim that last kept the images */
	uint32_t surface_mark; /* the trim that last kept the surfaces */
	bool stage_failed;
} df_item_thumb_entry;

enum
{
	DF_LIVE_FOR_TEST_CAP = 8
};

typedef struct df_model_items_state
{
	void (*rename_recovery_report_for_test)(dd_string message);
	void (*after_move_for_test)(dd_string source, dd_string destination);
	uint64_t scroll_tooltip_staging_key;
	df_array thumb_entries;        /* df_item_thumb_entry */
	df_hash thumb_by_key;          /* key -> index + 1 in thumb_entries */
	uint64_t next_surface_version; /* never reset, so no version names two surfaces */
	size_t blob_bytes;             /* every entry's blob_bytes */
	size_t surface_bytes;          /* every entry's surface_bytes */
	size_t blob_bytes_after_trim;
	uint32_t trim_epoch; /* the last trim's number, never 0 */
	bool thumb_init;
	df_array listings; /* df_listing* */
	bool listings_init;
	df_item* live_for_test[DF_LIVE_FOR_TEST_CAP];
	size_t live_for_test_count;
	df_item_set* live_set_for_test;
} df_model_items_state;

static df_model_items_state g_items_state;

static void thumb_cache_ensure_init(void)
{
	if (!g_items_state.thumb_init)
	{
		df_array_init(&g_items_state.thumb_entries, sizeof(df_item_thumb_entry));
		g_items_state.thumb_entries.alloc = df_alloc_process();
		df_hash_init(&g_items_state.thumb_by_key);
		g_items_state.thumb_by_key.alloc = df_alloc_process();
		g_items_state.thumb_init = true;
	}
}

static df_item_thumb_entry* thumb_cache_find(uint64_t key)
{
	if (key == 0 || !g_items_state.thumb_init)
	{
		return NULL;
	}
	uint64_t slot_plus_1 = 0;
	if (!df_hash_get(&g_items_state.thumb_by_key, key, &slot_plus_1) || slot_plus_1 == 0)
	{
		return NULL;
	}
	return (df_item_thumb_entry*)df_array_at(&g_items_state.thumb_entries, (size_t)(slot_plus_1 - 1));
}

static df_item_thumb_entry* thumb_cache_get_or_add(uint64_t key)
{
	if (key == 0)
	{
		return NULL;
	}
	thumb_cache_ensure_init();
	df_item_thumb_entry* existing = thumb_cache_find(key);
	if (existing != NULL)
	{
		return existing;
	}
	const size_t idx = g_items_state.thumb_entries.count;
	df_item_thumb_entry* slot = (df_item_thumb_entry*)df_array_push(&g_items_state.thumb_entries);
	if (slot == NULL)
	{
		return NULL;
	}
	memset(slot, 0, sizeof *slot);
	slot->key = key;
	if (df_hash_put(&g_items_state.thumb_by_key, key, (uint64_t)(idx + 1)) != DD_OK)
	{
		df_array_remove(&g_items_state.thumb_entries, idx);
		return NULL;
	}
	return slot;
}

static void bump_surface_version(df_item_thumb_entry* e)
{
	e->surface_version = ++g_items_state.next_surface_version;
}

static size_t encoded_image_bytes(const df_encoded_image* image)
{
	return image != NULL ? sizeof *image + image->len : 0;
}

static size_t image_bytes(const df_image* image)
{
	size_t row = 0;
	size_t size = 0;
	if (image == NULL || !dd_image_layout(image->pixels.format, image->pixels.width, image->pixels.height, &row, &size))
	{
		return 0;
	}
	/* Rows wider than the least stride hold that much more. */
	const size_t stride = image->pixels.stride > 0 ? (size_t)image->pixels.stride : row;
	return sizeof *image + (stride > row ? size / row * stride : size);
}

/* Counts the entry's bytes again, after anything it holds has changed, and keeps the totals in step. */
static void entry_recount(df_item_thumb_entry* e)
{
	g_items_state.blob_bytes -= e->blob_bytes;
	g_items_state.surface_bytes -= e->surface_bytes;
	e->blob_bytes = encoded_image_bytes(e->thumbnail) + encoded_image_bytes(e->cover_art);
	e->surface_bytes = image_bytes(e->thumbnail_surface) + image_bytes(e->cover_art_surface);
	g_items_state.blob_bytes += e->blob_bytes;
	g_items_state.surface_bytes += e->surface_bytes;
}

static void listings_register(df_listing* listing)
{
	if (listing == NULL)
	{
		return;
	}
	if (!g_items_state.listings_init)
	{
		df_array_init(&g_items_state.listings, sizeof(df_listing*));
		g_items_state.listings.alloc = df_alloc_process();
		g_items_state.listings_init = true;
	}
	for (size_t i = 0; i < g_items_state.listings.count; ++i)
	{
		df_listing* const* slot = (df_listing* const*)df_array_at(&g_items_state.listings, i);
		if (*slot == listing)
		{
			return;
		}
	}
	df_listing** slot = (df_listing**)df_array_push(&g_items_state.listings);
	if (slot != NULL)
	{
		*slot = listing;
	}
}

static void listings_unregister(const df_listing* listing)
{
	if (!g_items_state.listings_init || listing == NULL)
	{
		return;
	}
	for (size_t i = 0; i < g_items_state.listings.count; ++i)
	{
		df_listing* const* slot = (df_listing* const*)df_array_at(&g_items_state.listings, i);
		if (*slot == listing)
		{
			df_array_remove(&g_items_state.listings, i);
			return;
		}
	}
}

/* ---- Internal helpers ---------------------------------------------------------------------------------------- */

static int64_t utc_to_local_safe(int64_t utc)
{
	if (!df_date_is_valid(utc))
	{
		return 0;
	}
	int64_t local = 0;
	if (sys_utc_to_local(utc, &local) != DD_OK)
	{
		return 0;
	}
	return local;
}

static uint32_t next_random_i32(void)
{
	static uint32_t rng_state = 0;
	if (rng_state == 0)
	{
		const uint64_t now = df_now_ms();
		rng_state = (uint32_t)(now ^ (now >> 32)) | UINT32_C(1);
	}
	uint32_t x = rng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	rng_state = x;
	return x;
}

static size_t find_ext_offset(dd_string name)
{
	if (name.len == 0)
	{
		return 0;
	}
	const dd_string ext = sys_path_extension(name);
	if (ext.len == 0)
	{
		return name.len;
	}
	return (size_t)(ext.p - name.p);
}

static dd_string combine_folder_and_file(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string parent_folder_view(dd_string folder)
{
	if (folder.len == 0)
	{
		return df_string_empty();
	}
	size_t trimmed = folder.len;
	while (trimmed > 1 && (folder.p[trimmed - 1] == '\\' || folder.p[trimmed - 1] == '/'))
	{
		if (trimmed == 3 && folder.p[1] == ':')
		{
			break;
		}
		--trimmed;
	}
	const dd_string view = dd_string_make(folder.p, trimmed);
	return sys_path_folder(view);
}

static bool folder_is_drive(dd_string folder)
{
	if (folder.len == 2 || folder.len == 3)
	{
		const uint8_t c = folder.p[0];
		const bool is_letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
		if (is_letter && folder.p[1] == ':' && (folder.len == 2 || folder.p[2] == '\\' || folder.p[2] == '/'))
		{
			return true;
		}
	}
	return dd_string_eq(folder, df_cs("/"));
}

static dd_string format_i32_buf(int32_t val, dd_slice_u8 out)
{
	dd_string res = df_string_empty();
	if (txt_number_int_text(val, out, &res) == DD_OK)
	{
		return res;
	}
	return df_string_empty();
}

static uint64_t calc_mega_pixels(int32_t cx, int32_t cy)
{
	if (cx <= 0 || cy <= 0)
	{
		return 0;
	}
	const uint64_t pixels = (uint64_t)cx * (uint64_t)cy;
	return (pixels + UINT64_C(500000)) / UINT64_C(1000000);
}

static double calc_mega_pixels_f64(int32_t cx, int32_t cy)
{
	if (cx <= 0 || cy <= 0)
	{
		return 0.0;
	}
	return ((double)cx * (double)cy) / 1000000.0;
}

/* ---- Grouping and sorting helpers ---------------------------------------------------------------------------- */

df_group_by df_group_order_older_builds_understand(df_group_by order)
{
	if (order == DF_GROUP_BY_YEAR || order == DF_GROUP_BY_ARTIST || order == DF_GROUP_BY_GENRE)
	{
		return DF_GROUP_BY_ALBUM_SHOW;
	}
	return order == DF_GROUP_BY_DATE_ORIGINAL ? DF_GROUP_BY_DATE_CREATED : order;
}

df_sort_by df_sort_order_older_builds_understand(df_sort_by order)
{
	return order == DF_SORT_BY_DATE_ORIGINAL ? DF_SORT_BY_DATE_CREATED : order;
}

df_group_by df_resolve_stored_group_order(uint32_t plain, uint32_t extended, bool has_extended)
{
	uint32_t chosen = plain;
	if (has_extended && extended < (uint32_t)DF_GROUP_BY_COUNT)
	{
		const df_group_by ext = (df_group_by)extended;
		if ((uint32_t)df_group_order_older_builds_understand(ext) == plain)
		{
			chosen = extended;
		}
	}
	if (chosen >= (uint32_t)DF_GROUP_BY_COUNT)
	{
		return DF_GROUP_BY_FILE_TYPE;
	}
	return (df_group_by)chosen;
}

df_sort_by df_resolve_stored_sort_order(uint32_t plain, uint32_t extended, bool has_extended)
{
	uint32_t chosen = plain;
	if (has_extended && extended < (uint32_t)DF_SORT_BY_COUNT)
	{
		const df_sort_by ext = (df_sort_by)extended;
		if ((uint32_t)df_sort_order_older_builds_understand(ext) == plain)
		{
			chosen = extended;
		}
	}
	if (chosen >= (uint32_t)DF_SORT_BY_COUNT)
	{
		return DF_SORT_BY_DEF;
	}
	return (df_sort_by)chosen;
}

df_aspect_ratio_group df_calc_aspect_ratio_group(ld_size dimensions)
{
	typedef struct ratio_bucket
	{
		double ratio;
		df_aspect_ratio_bucket bucket;
	} ratio_bucket;

	static const ratio_bucket buckets[] = {
		{1.0, DF_ASPECT_RATIO_BUCKET_SQUARE},
		{5.0 / 4.0, DF_ASPECT_RATIO_BUCKET_FIVE_FOUR},
		{4.0 / 3.0, DF_ASPECT_RATIO_BUCKET_FOUR_THREE},
		{3.0 / 2.0, DF_ASPECT_RATIO_BUCKET_THREE_TWO},
		{16.0 / 10.0, DF_ASPECT_RATIO_BUCKET_SIXTEEN_TEN},
		{16.0 / 9.0, DF_ASPECT_RATIO_BUCKET_SIXTEEN_NINE},
		{21.0 / 9.0, DF_ASPECT_RATIO_BUCKET_TWENTY_ONE_NINE},
	};

	df_aspect_ratio_group result = {DF_ASPECT_RATIO_BUCKET_OTHER, false};
	if (dimensions.width <= 0 || dimensions.height <= 0)
	{
		return result;
	}

	const int32_t long_side = dimensions.width > dimensions.height ? dimensions.width : dimensions.height;
	const int32_t short_side = dimensions.width < dimensions.height ? dimensions.width : dimensions.height;
	const double ratio = (double)long_side / (double)short_side;
	const bool is_portrait = dimensions.height > dimensions.width;

	for (size_t i = 0; i < sizeof(buckets) / sizeof(buckets[0]); ++i)
	{
		const double difference = ratio > buckets[i].ratio ? ratio - buckets[i].ratio : buckets[i].ratio - ratio;
		if (difference / buckets[i].ratio <= 0.03)
		{
			result.bucket = buckets[i].bucket;
			result.is_portrait = is_portrait;
			return result;
		}
	}

	result.bucket = DF_ASPECT_RATIO_BUCKET_OTHER;
	result.is_portrait = is_portrait;
	return result;
}

double df_calc_thumb_scale(ld_sizef dimensions, ld_sizef limit, bool zoom)
{
	const double sx = (double)limit.width / (double)dimensions.width;
	const double sy = (double)limit.height / (double)dimensions.height;
	return zoom ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
}

/* ---- Duplicate info ------------------------------------------------------------------------------------------ */

void df_duplicate_info2_record(df_duplicate_info2* self, int64_t modified, uint32_t dup_group)
{
	LD_CHECK(self != NULL);
	++self->info.count;

	if (self->info.group == 0)
	{
		self->info.group = dup_group;
	}

	const uint64_t mod_sec = txt_date_to_seconds((txt_date){(uint64_t)modified});
	const uint64_t grp_sec = txt_date_to_seconds((txt_date){(uint64_t)self->group_modified});

	if (mod_sec != grp_sec)
	{
		self->group_has_modifications = df_date_is_valid(self->group_modified);

		if (self->group_modified < modified)
		{
			self->group_modified = modified;
		}
	}
}

/* ---- Index file & folder blocks ------------------------------------------------------------------------------ */

df_phash_rotations df_index_file_phash(const df_index_file* file)
{
	df_phash_rotations hashes = {{0, 0, 0, 0}};
	const dd_string bytes = df_interned_text(file->phash);
	if (bytes.len == sizeof hashes)
	{
		memcpy(&hashes, bytes.p, sizeof hashes);
	}
	return hashes;
}

void df_index_file_set_phash(df_index_file* file, df_phash_rotations hashes)
{
	file->phash = df_interned_of(dd_string_make((const uint8_t*)&hashes, sizeof hashes));
	file->has_phash = true;
}

void df_index_file_clear_phash(df_index_file* file)
{
	file->phash = df_interned_empty();
	file->has_phash = false;
}

int64_t df_index_file_created(const df_index_file* file)
{
	LD_CHECK(file != NULL);
	int64_t d = 0;
	if (file->has_metadata)
	{
		d = df_item_metadata_created(&file->metadata);
	}
	if (df_date_is_valid(d))
	{
		return d;
	}
	return utc_to_local_safe(file->file_created);
}

void df_index_file_calc_search_presence(df_index_file* file)
{
	LD_CHECK(file != NULL);
	df_search_presence_mask updated = 0;
	if (file->ft != NULL && file->ft->group != NULL)
	{
		updated |= df_file_group_search_presence_bit(file->ft->group);
	}
	if (file->has_metadata)
	{
		updated |= df_item_metadata_calc_search_presence(&file->metadata);
	}
	if (file->duplicates.count > 1)
	{
		updated |= DF_PRESENCE_DUPLICATES;
	}
	file->search_presence = updated;
}

void df_index_folder_reset_search_presence(df_index_folder* folder)
{
	LD_CHECK(folder != NULL);
	df_search_presence_mask updated = 0;
	for (size_t i = 0; i < folder->file_count; ++i)
	{
		updated |= folder->files[i].search_presence;
	}
	folder->search_presence_summary = updated;
}

static bool index_folder_layout(size_t file_count, size_t child_count, size_t* files_off_out, size_t* children_off_out,
                                size_t* total_out)
{
	size_t files_off = 0;
	if (!dd_align_size(sizeof(df_index_folder), _Alignof(df_index_file), &files_off))
	{
		return false;
	}
	size_t files_bytes = 0;
	if (!dd_mul_size(file_count, sizeof(df_index_file), &files_bytes))
	{
		return false;
	}
	size_t after_files = 0;
	if (!dd_add_size(files_off, files_bytes, &after_files))
	{
		return false;
	}
	size_t children_off = 0;
	if (!dd_align_size(after_files, _Alignof(dd_string), &children_off))
	{
		return false;
	}
	size_t children_bytes = 0;
	if (!dd_mul_size(child_count, sizeof(dd_string), &children_bytes))
	{
		return false;
	}
	size_t total = 0;
	if (!dd_add_size(children_off, children_bytes, &total))
	{
		return false;
	}
	*files_off_out = files_off;
	*children_off_out = children_off;
	*total_out = total;
	return true;
}

df_index_folder* df_index_folder_make(size_t file_count, size_t child_count)
{
	size_t files_off = 0;
	size_t children_off = 0;
	size_t total = 0;
	if (!index_folder_layout(file_count, child_count, &files_off, &children_off, &total))
	{
		return NULL;
	}

	df_index_folder* folder = (df_index_folder*)df_shared_alloc(total, DF_SHARED_INDEX_FOLDER, NULL);
	if (folder == NULL)
	{
		return NULL;
	}

	folder->file_count = file_count;
	folder->files = file_count > 0 ? (const df_index_file*)((uint8_t*)folder + files_off) : NULL;
	folder->child_count = child_count;
	folder->children = child_count > 0 ? (const dd_string*)((uint8_t*)folder + children_off) : NULL;
	return folder;
}

df_index_file* df_index_folder_files_to_fill(df_index_folder* folder)
{
	LD_CHECK(folder != NULL);
	if (folder->file_count == 0)
	{
		return NULL;
	}
	size_t files_off = 0;
	const bool ok = dd_align_size(sizeof(df_index_folder), _Alignof(df_index_file), &files_off);
	LD_CHECK(ok);
	return (df_index_file*)((uint8_t*)folder + files_off);
}

dd_string* df_index_folder_children_to_fill(df_index_folder* folder)
{
	LD_CHECK(folder != NULL);
	if (folder->child_count == 0)
	{
		return NULL;
	}
	size_t files_off = 0;
	size_t children_off = 0;
	size_t total = 0;
	const bool ok = index_folder_layout(folder->file_count, folder->child_count, &files_off, &children_off, &total);
	LD_CHECK(ok);
	return (dd_string*)((uint8_t*)folder + children_off);
}

df_index_folder* df_index_folder_clone(const df_index_folder* folder, size_t file_count, size_t child_count)
{
	LD_CHECK(folder != NULL);
	LD_CHECK(file_count >= folder->file_count);
	LD_CHECK(child_count >= folder->child_count);

	df_index_folder* clone = df_index_folder_make(file_count, child_count);
	if (clone == NULL)
	{
		return NULL;
	}

	clone->path = folder->path;
	clone->name = folder->name;
	clone->volume = folder->volume;
	clone->created = folder->created;
	clone->modified = folder->modified;
	clone->content_revision = folder->content_revision;
	clone->search_revision = folder->search_revision;
	clone->search_presence_summary = folder->search_presence_summary;
	clone->is_in_collection = folder->is_in_collection;
	clone->is_excluded = folder->is_excluded;
	clone->is_read_only = folder->is_read_only;
	clone->can_recurse = folder->can_recurse;

	if (folder->file_count > 0)
	{
		memcpy(df_index_folder_files_to_fill(clone), folder->files, folder->file_count * sizeof(df_index_file));
	}
	if (folder->child_count > 0)
	{
		memcpy(df_index_folder_children_to_fill(clone), folder->children, folder->child_count * sizeof(dd_string));
	}
	return clone;
}

const df_index_folder* df_index_folder_retain(const df_index_folder* folder)
{
	return (const df_index_folder*)df_shared_retain(folder != NULL ? &folder->shared : NULL);
}

void df_index_folder_release(const df_index_folder* folder)
{
	df_shared_release(folder != NULL ? &folder->shared : NULL);
}

size_t df_index_folder_file_index(const df_index_folder* folder, dd_string name)
{
	LD_CHECK(folder != NULL);
	size_t lo = 0;
	size_t hi = folder->file_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t c = txt_icmp(df_interned_text(folder->files[mid].name), name);
		if (c < 0)
		{
			lo = mid + 1;
		}
		else if (c > 0)
		{
			hi = mid;
		}
		else
		{
			return mid;
		}
	}
	return SIZE_MAX;
}

const df_index_file* df_index_folder_find_file(const df_index_folder* folder, dd_string name)
{
	const size_t idx = df_index_folder_file_index(folder, name);
	return idx != SIZE_MAX ? &folder->files[idx] : NULL;
}

bool df_index_folder_has_child(const df_index_folder* folder, dd_string name)
{
	LD_CHECK(folder != NULL);
	size_t lo = 0;
	size_t hi = folder->child_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t c = txt_icmp(folder->children[mid], name);
		if (c < 0)
		{
			lo = mid + 1;
		}
		else if (c > 0)
		{
			hi = mid;
		}
		else
		{
			return true;
		}
	}
	return false;
}

/* ---- Item key and path --------------------------------------------------------------------------------------- */

uint64_t df_item_key(dd_string path)
{
	uint8_t stack_buf[DF_PATH_CAP];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_of(stack_buf, sizeof stack_buf));
	dd_string key = df_string_empty();
	if (sys_path_key(path, &arena, &key) == DD_OK)
	{
		return df_hash_string(key);
	}

	dd_arena heap_arena;
	dd_arena_init_growable(&heap_arena, df_alloc(), DF_PATH_CAP);
	if (sys_path_key(path, &heap_arena, &key) == DD_OK)
	{
		const uint64_t h = df_hash_string(key);
		dd_arena_free(&heap_arena);
		return h;
	}
	dd_arena_free(&heap_arena);
	return df_hash_string_nocase(path);
}

dd_string df_item_path(const df_item* item, dd_slice_u8 out)
{
	if (item == NULL || item->folder == NULL || out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	if (df_item_is_folder(item))
	{
		if (item->name.len > 0)
		{
			const dd_string parent = parent_folder_view(item->folder->path);
			if (parent.len > 0)
			{
				return combine_folder_and_file(parent, item->name, out);
			}
		}
		if (item->folder->path.len + 1 > out.len)
		{
			return df_string_empty();
		}
		return df_text_copy(out, item->folder->path);
	}
	/* Named by its name alone, a file would be opened in the current folder, whatever that is. */
	if (item->folder->path.len == 0)
	{
		out.p[0] = 0;
		return df_string_empty();
	}
	return combine_folder_and_file(item->folder->path, item->name, out);
}

/* ---- Group key comparison ------------------------------------------------------------------------------------ */

int32_t df_group_key_cmp(const df_group_key* a, const df_group_key* b)
{
	if (a->type != b->type)
	{
		return a->type < b->type ? -1 : 1;
	}
	if (a->order1 != b->order1)
	{
		return a->order1 < b->order1 ? -1 : 1;
	}
	if (a->order2 != b->order2)
	{
		return a->order2 < b->order2 ? -1 : 1;
	}
	if (a->text1.p != b->text1.p || a->text1.len != b->text1.len)
	{
		const int32_t d = txt_icmp(a->text1, b->text1);
		if (d != 0)
		{
			return d;
		}
	}
	if (a->order3 != b->order3)
	{
		return a->order3 < b->order3 ? -1 : 1;
	}
	if (a->text2.p != b->text2.p || a->text2.len != b->text2.len)
	{
		const int32_t d = txt_icmp(a->text2, b->text2);
		if (d != 0)
		{
			return d;
		}
	}
	if (a->text3.p != b->text3.p || a->text3.len != b->text3.len)
	{
		return txt_icmp(a->text3, b->text3);
	}
	return 0;
}

/* ---- Listing ------------------------------------------------------------------------------------------------- */

void df_listing_init(df_listing* listing)
{
	df_array_init(&listing->items, sizeof(df_item));
	df_hash_init(&listing->by_key);
	df_array_init(&listing->folders, sizeof(const df_index_folder*));
	df_array_init(&listing->order, sizeof(uint32_t));
	df_array_init(&listing->groups, sizeof(df_item_group));
	listing->generation = 0;
	listings_register(listing);
}

static void listing_release_folders(df_listing* listing)
{
	for (size_t i = 0; i < listing->folders.count; ++i)
	{
		const df_index_folder* const* slot = (const df_index_folder* const*)df_array_at(&listing->folders, i);
		df_index_folder_release(*slot);
	}
}

void df_listing_free(df_listing* listing)
{
	listings_unregister(listing);
	listing_release_folders(listing);
	df_array_free(&listing->items);
	df_hash_free(&listing->by_key);
	df_array_free(&listing->folders);
	df_array_free(&listing->order);
	df_array_free(&listing->groups);
	listing->generation = 0;
}

void df_listing_clear(df_listing* listing)
{
	listing_release_folders(listing);
	df_array_clear(&listing->items);
	df_hash_clear(&listing->by_key);
	df_array_clear(&listing->folders);
	df_array_clear(&listing->order);
	df_array_clear(&listing->groups);
	++listing->generation;
}

static bool listing_has_folder(const df_listing* listing, const df_index_folder* folder)
{
	for (size_t i = 0; i < listing->folders.count; ++i)
	{
		const df_index_folder* const* slot = (const df_index_folder* const*)df_array_at(&listing->folders, i);
		if (*slot == folder)
		{
			return true;
		}
	}
	return false;
}

dd_status df_listing_retain_folder(df_listing* listing, const df_index_folder* folder)
{
	LD_CHECK(listing != NULL && folder != NULL);
	if (!listing_has_folder(listing, folder))
	{
		const df_index_folder** fslot = (const df_index_folder**)df_array_push(&listing->folders);
		if (fslot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*fslot = df_index_folder_retain(folder);
	}
	return DD_OK;
}

df_item* df_listing_add(df_listing* listing, const df_item* item)
{
	LD_CHECK(listing != NULL);
	LD_CHECK(item != NULL && item->key != 0);

	uint64_t existing_idx = 0;
	if (df_hash_get(&listing->by_key, item->key, &existing_idx))
	{
		return (df_item*)df_array_at(&listing->items, (size_t)existing_idx);
	}

	bool pushed_folder = false;
	if (item->folder != NULL && !listing_has_folder(listing, item->folder))
	{
		const df_index_folder** fslot = (const df_index_folder**)df_array_push(&listing->folders);
		if (fslot == NULL)
		{
			return NULL;
		}
		*fslot = df_index_folder_retain(item->folder);
		pushed_folder = true;
	}

	const size_t new_idx = listing->items.count;
	df_item* dst = (df_item*)df_array_push(&listing->items);
	if (dst == NULL)
	{
		if (pushed_folder)
		{
			const df_index_folder* const* last = (const df_index_folder* const*)df_array_last(&listing->folders);
			df_index_folder_release(*last);
			df_array_remove(&listing->folders, listing->folders.count - 1);
		}
		return NULL;
	}
	*dst = *item;

	if (df_hash_put(&listing->by_key, item->key, (uint64_t)new_idx) != DD_OK)
	{
		df_array_remove(&listing->items, new_idx);
		if (pushed_folder)
		{
			const df_index_folder* const* last = (const df_index_folder* const*)df_array_last(&listing->folders);
			df_index_folder_release(*last);
			df_array_remove(&listing->folders, listing->folders.count - 1);
		}
		return NULL;
	}

	uint32_t* oslot = (uint32_t*)df_array_push(&listing->order);
	if (oslot != NULL)
	{
		*oslot = (uint32_t)new_idx;
	}

	return dst;
}

df_item* df_listing_find(const df_listing* listing, uint64_t key)
{
	if (listing == NULL || key == 0)
	{
		return NULL;
	}
	uint64_t idx = 0;
	if (!df_hash_get(&listing->by_key, key, &idx))
	{
		return NULL;
	}
	return (df_item*)df_array_at(&listing->items, (size_t)idx);
}

df_item* df_listing_at_order(const df_listing* listing, size_t position)
{
	if (listing == NULL || position >= listing->order.count)
	{
		return NULL;
	}
	const uint32_t idx = *(const uint32_t*)df_array_at(&listing->order, position);
	if ((size_t)idx >= listing->items.count)
	{
		return NULL;
	}
	return (df_item*)df_array_at(&listing->items, (size_t)idx);
}

/* ---- Item sets ----------------------------------------------------------------------------------------------- */

void df_item_set_init(df_item_set* set)
{
	df_array_init(&set->items, sizeof(df_item));
}

dd_status df_item_set_add(df_item_set* set, const df_item* item)
{
	LD_CHECK(set != NULL && item != NULL);
	df_item* dst = (df_item*)df_array_push(&set->items);
	if (dst == NULL)
	{
		return DD_NO_MEMORY;
	}
	*dst = *item;
	df_index_folder_retain(item->folder);
	return DD_OK;
}

dd_status df_item_set_append(df_item_set* set, const df_item_set* other)
{
	LD_CHECK(set != NULL && other != NULL);
	if (other->items.count == 0)
	{
		return DD_OK;
	}
	size_t target_cap = 0;
	if (!dd_add_size(set->items.count, other->items.count, &target_cap))
	{
		return DD_TOO_LARGE;
	}
	const dd_status st = df_array_reserve(&set->items, target_cap);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < other->items.count; ++i)
	{
		const df_item* src = (const df_item*)df_array_at(&other->items, i);
		df_item* dst = (df_item*)df_array_push(&set->items);
		LD_CHECK(dst != NULL);
		*dst = *src;
		df_index_folder_retain(src->folder);
	}
	return DD_OK;
}

dd_status df_item_set_copy(df_item_set* dst, const df_item_set* src)
{
	LD_CHECK(dst != NULL && src != NULL);
	if (dst == src)
	{
		return DD_OK;
	}
	const dd_status st = df_array_reserve(&dst->items, src->items.count);
	if (st != DD_OK)
	{
		return st;
	}
	df_item_set_clear(dst);
	for (size_t i = 0; i < src->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&src->items, i);
		df_item* slot = (df_item*)df_array_push(&dst->items);
		LD_CHECK(slot != NULL);
		*slot = *item;
		df_index_folder_retain(item->folder);
	}
	return DD_OK;
}

void df_item_set_clear(df_item_set* set)
{
	LD_CHECK(set != NULL);
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		df_index_folder_release(item->folder);
	}
	df_array_clear(&set->items);
}

void df_item_set_free(df_item_set* set)
{
	df_item_set_clear(set);
	df_array_free(&set->items);
}

bool df_item_set_eq(const df_item_set* a, const df_item_set* b)
{
	if (a->items.count != b->items.count)
	{
		return false;
	}
	for (size_t i = 0; i < a->items.count; ++i)
	{
		const df_item* ia = (const df_item*)df_array_at(&a->items, i);
		const df_item* ib = (const df_item*)df_array_at(&b->items, i);
		if (ia->key != ib->key)
		{
			return false;
		}
	}
	return true;
}

/* ---- Collection roots (parse_more_folders) ------------------------------------------------------------------- */

void df_index_roots_init(df_index_roots* r)
{
	df_array_init(&r->folders, sizeof(dd_string));
	df_array_init(&r->files, sizeof(dd_string));
	df_array_init(&r->excludes, sizeof(dd_string));
	df_array_init(&r->exclude_wildcards, sizeof(dd_string));
}

void df_index_roots_free(df_index_roots* r)
{
	df_array_free(&r->folders);
	df_array_free(&r->files);
	df_array_free(&r->excludes);
	df_array_free(&r->exclude_wildcards);
}

/* ---- The columns details lists show -------------------------------------------------------------------------- */

#define COLUMN(name) (UINT32_C(1) << DF_DETAIL_COLUMN_##name)

static const struct
{
	dd_string name;
	uint32_t columns;
} detail_types[DF_DETAIL_TYPE_COUNT] = {
	[DF_DETAIL_TYPE_FOLDER] = {DD_STR("folder"), COLUMN(TITLE) | COLUMN(ITEMS) | COLUMN(FILE_SIZE) | COLUMN(MODIFIED)},
	[DF_DETAIL_TYPE_PHOTO] = {DD_STR("photo"), COLUMN(TITLE) | COLUMN(FLAG) | COLUMN(PRESENCE) | COLUMN(FILE_SIZE) |
                                                   COLUMN(DIMENSIONS) | COLUMN(CREATED)},
	[DF_DETAIL_TYPE_VIDEO] = {DD_STR("video"), COLUMN(EPISODE) | COLUMN(YEAR) | COLUMN(TITLE) | COLUMN(FLAG) |
                                                   COLUMN(PRESENCE) | COLUMN(DURATION) | COLUMN(FILE_SIZE) |
                                                   COLUMN(DIMENSIONS) | COLUMN(CREATED)},
	[DF_DETAIL_TYPE_AUDIO] = {DD_STR("audio"), COLUMN(TRACK) | COLUMN(TITLE) | COLUMN(FLAG) | COLUMN(PRESENCE) |
                                                   COLUMN(DURATION) | COLUMN(FILE_SIZE)},
	[DF_DETAIL_TYPE_OTHER] = {DD_STR("other"), COLUMN(TITLE) | COLUMN(FLAG) | COLUMN(FILE_SIZE) | COLUMN(MODIFIED)},
};

#undef COLUMN

df_detail_type df_item_detail_type(const df_item* item)
{
	if (df_item_is_folder(item)) return DF_DETAIL_TYPE_FOLDER;
	const df_file_group* group = item->ft != NULL ? item->ft->group : NULL;
	if (group == &df_file_group_photo) return DF_DETAIL_TYPE_PHOTO;
	if (group == &df_file_group_video) return DF_DETAIL_TYPE_VIDEO;
	if (group == &df_file_group_audio) return DF_DETAIL_TYPE_AUDIO;
	return DF_DETAIL_TYPE_OTHER;
}

/* The names the settings keep; empty for a column that cannot be hidden. */
static dd_string detail_column_name(df_detail_column c)
{
	switch (c)
	{
	case DF_DETAIL_COLUMN_TRACK: return df_cs("track");
	case DF_DETAIL_COLUMN_EPISODE: return df_cs("episode");
	case DF_DETAIL_COLUMN_YEAR: return df_cs("year");
	case DF_DETAIL_COLUMN_FLAG: return df_cs("label");
	case DF_DETAIL_COLUMN_PRESENCE: return df_cs("duplicates");
	case DF_DETAIL_COLUMN_SIDECARS: return df_cs("sidecars");
	case DF_DETAIL_COLUMN_ITEMS: return df_cs("items");
	case DF_DETAIL_COLUMN_DURATION: return df_cs("duration");
	case DF_DETAIL_COLUMN_FILE_SIZE: return df_cs("size");
	case DF_DETAIL_COLUMN_BITRATE: return df_cs("bitrate");
	case DF_DETAIL_COLUMN_INFO: return df_cs("info");
	case DF_DETAIL_COLUMN_DIMENSIONS: return df_cs("dimensions");
	case DF_DETAIL_COLUMN_PIXEL_FORMAT: return df_cs("pixel_format");
	case DF_DETAIL_COLUMN_AUDIO_SAMPLE_RATE: return df_cs("sample_rate");
	case DF_DETAIL_COLUMN_CREATED: return df_cs("created");
	case DF_DETAIL_COLUMN_MODIFIED: return df_cs("modified");
	case DF_DETAIL_COLUMN_ICON:
	case DF_DETAIL_COLUMN_TITLE: return df_string_empty();
	}
	return df_string_empty();
}

static bool is_space(uint8_t c)
{
	return c == ' ';
}

/* Each type's shown columns: its defaults, changed by "type +shown -hidden ..." in the settings. */
static void read_detail_columns(uint32_t shown[DF_DETAIL_TYPE_COUNT])
{
	for (uint32_t i = 0; i < DF_DETAIL_TYPE_COUNT; ++i) shown[i] = detail_types[i].columns;

	dd_string parts[DF_DETAIL_TYPE_COUNT * DF_DETAIL_COLUMN_COUNT];
	size_t count = 0;
	if (txt_str_split(df_cs(df_setting()->detail_columns), false, is_space,
	                  dd_slice_string_make(parts, sizeof parts / sizeof parts[0]), &count) != DD_OK)
	{
		return;
	}
	uint32_t* columns = NULL;
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string part = parts[i];
		if (part.p[0] != '+' && part.p[0] != '-')
		{
			columns = NULL;
			for (uint32_t type = 0; type < DF_DETAIL_TYPE_COUNT; ++type)
			{
				if (dd_string_eq(part, detail_types[type].name)) columns = &shown[type];
			}
			continue;
		}
		const dd_string name = dd_string_make(part.p + 1, part.len - 1);
		for (int32_t c = 0; columns != NULL && name.len != 0 && c < DF_DETAIL_COLUMN_COUNT; ++c)
		{
			if (!dd_string_eq(name, detail_column_name((df_detail_column)c))) continue;
			const uint32_t bit = df_detail_column_bit((df_detail_column)c);
			*columns = part.p[0] == '+' ? *columns | bit : *columns & ~bit;
		}
	}
}

static void write_detail_columns(const uint32_t shown[DF_DETAIL_TYPE_COUNT])
{
	txt_str_out out = txt_str_out_make(
		dd_slice_of(df_setting()->detail_columns, sizeof df_setting()->detail_columns - 1));
	for (uint32_t type = 0; type < DF_DETAIL_TYPE_COUNT; ++type)
	{
		const uint32_t changed = shown[type] ^ detail_types[type].columns;
		if (changed != 0) txt_str_join(&out, detail_types[type].name, df_cs(" "), false);
		for (int32_t c = 0; c < DF_DETAIL_COLUMN_COUNT; ++c)
		{
			const uint32_t bit = df_detail_column_bit((df_detail_column)c);
			if ((changed & bit) == 0) continue;
			txt_str_out_add(&out, (shown[type] & bit) != 0 ? df_cs(" +") : df_cs(" -"));
			txt_str_out_add(&out, detail_column_name((df_detail_column)c));
		}
	}
	LD_CHECK(txt_str_out_fits(&out));
	df_setting()->detail_columns[out.len] = 0;
}

uint32_t df_shown_detail_columns(uint32_t types)
{
	uint32_t shown[DF_DETAIL_TYPE_COUNT];
	read_detail_columns(shown);
	uint32_t result = df_detail_column_bit(DF_DETAIL_COLUMN_TITLE);
	for (uint32_t i = 0; i < DF_DETAIL_TYPE_COUNT; ++i)
	{
		if ((types & (UINT32_C(1) << i)) != 0) result |= shown[i];
	}
	return result;
}

void df_show_detail_column(uint32_t types, df_detail_column c, bool show)
{
	if (detail_column_name(c).len == 0) return;
	uint32_t shown[DF_DETAIL_TYPE_COUNT];
	read_detail_columns(shown);
	const uint32_t bit = df_detail_column_bit(c);
	for (uint32_t i = 0; i < DF_DETAIL_TYPE_COUNT; ++i)
	{
		if ((types & (UINT32_C(1) << i)) != 0) shown[i] = show ? shown[i] | bit : shown[i] & ~bit;
	}
	write_detail_columns(shown);
}

void df_reset_detail_columns(uint32_t types)
{
	uint32_t shown[DF_DETAIL_TYPE_COUNT];
	read_detail_columns(shown);
	for (uint32_t i = 0; i < DF_DETAIL_TYPE_COUNT; ++i)
	{
		if ((types & (UINT32_C(1) << i)) != 0) shown[i] = detail_types[i].columns;
	}
	write_detail_columns(shown);
}

void df_import_hidden_detail_columns(dd_string hidden)
{
	df_setting()->detail_columns[0] = 0;
	dd_string parts[DF_DETAIL_COLUMN_COUNT + 8];
	size_t count = 0;
	if (txt_str_split(hidden, false, is_space, dd_slice_string_make(parts, sizeof parts / sizeof parts[0]), &count) !=
	    DD_OK)
	{
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		for (int32_t c = 0; c < DF_DETAIL_COLUMN_COUNT; ++c)
		{
			if (dd_string_eq(parts[i], detail_column_name((df_detail_column)c)))
				df_show_detail_column(UINT32_MAX, (df_detail_column)c, false);
		}
	}
}

/* ---- Histograms, date counts, history ranges and heat maps --------------------------------------------------- */

ld_point df_location_heat_map_calc_loc(df_gps coord)
{
	const int32_t x = txt_number_round32(coord.longitude / 180.0 * (DF_HEAT_MAP_WIDTH / 2.0) + DF_HEAT_MAP_WIDTH / 2.0);
	const int32_t y = txt_number_round32(coord.latitude / 90.0 * (DF_HEAT_MAP_HEIGHT / 2.0) + DF_HEAT_MAP_HEIGHT / 2.0);
	const int32_t xx = df_clamp_i32(x, 0, DF_HEAT_MAP_WIDTH - 1);
	const int32_t yy = DF_HEAT_MAP_HEIGHT - 1 - df_clamp_i32(y, 0, DF_HEAT_MAP_HEIGHT - 1);
	ld_point pt = {xx, yy};
	return pt;
}

uint8_t df_thumbnail_representative_rank(const df_index_file* file, const df_item_metadata* metadata)
{
	if (file == NULL || file->ft == NULL)
	{
		return 0;
	}
	const bool visual_media = df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP) ||
	                          df_file_type_has_trait(file->ft, DF_FILE_TRAIT_VIDEO_METADATA);
	if (!visual_media || !df_file_type_has_trait(file->ft, DF_FILE_TRAIT_THUMBNAIL))
	{
		return 0;
	}
	return (metadata != NULL && metadata->rating >= 4) ? 2 : 1;
}

bool df_should_replace_thumbnail_representative(dd_string candidate, uint8_t candidate_rank, dd_string current,
                                                uint8_t current_rank)
{
	return candidate_rank > 0 &&
	       (candidate_rank > current_rank ||
	        (candidate_rank == current_rank && (current.len == 0 || txt_icmp(candidate, current) < 0)));
}

df_history_range df_history_range_from_start_year(int32_t start_year, int32_t current_year)
{
	df_history_range r;
	r.first_year = df_clamp_i32(start_year, current_year - DF_MAX_HISTORY_YEARS + 1,
	                            current_year - DF_HISTORY_WINDOW_YEARS + 1);
	r.last_year = current_year;
	return r;
}

void df_date_histogram_record_representative(df_date_histogram* h, size_t index, const df_index_file* file,
                                             dd_string path)
{
	LD_CHECK(h != NULL && index < 12 * DF_MAX_HISTORY_YEARS);
	const df_item_metadata* md = (file != NULL && file->has_metadata) ? &file->metadata : NULL;
	const uint8_t rank = df_thumbnail_representative_rank(file, md);
	if (df_should_replace_thumbnail_representative(path, rank, h->representative_paths[index],
	                                               h->representative_ranks[index]))
	{
		h->representative_paths[index] = path;
		h->representative_ranks[index] = rank;
	}
}

df_history_range df_history_auto_range(const df_date_histogram* dates, int32_t current_year)
{
	const df_history_range window = {current_year - DF_HISTORY_WINDOW_YEARS + 1, current_year};
	if (dates == NULL)
	{
		return window;
	}

	uint64_t yearly[DF_MAX_HISTORY_YEARS];
	uint64_t total = 0;

	for (int32_t y = 0; y < DF_MAX_HISTORY_YEARS; ++y)
	{
		uint64_t sum = 0;
		for (int32_t m = 0; m < 12; ++m)
		{
			sum += (uint64_t)dates->dates[(size_t)y * 12u + (size_t)m].created;
		}
		yearly[y] = sum;
		total += sum;
	}

	if (total == 0)
	{
		return window;
	}

	uint64_t beyond[DF_MAX_HISTORY_YEARS + 1];
	beyond[DF_MAX_HISTORY_YEARS] = 0;
	for (int32_t y = DF_MAX_HISTORY_YEARS - 1; y >= 0; --y)
	{
		beyond[y] = beyond[y + 1] + yearly[y];
	}

	const uint64_t keep = (total * DF_HISTORY_COVERAGE_PERCENT + 99u) / 100u;
	uint64_t running = 0;
	int32_t oldest = 0;

	for (int32_t y = 0; y < DF_MAX_HISTORY_YEARS; ++y)
	{
		if (yearly[y] == 0)
		{
			continue;
		}
		running += yearly[y];
		oldest = y;
		if (running >= keep)
		{
			break;
		}
	}

	int32_t gap = 0;
	for (int32_t y = 1; y <= oldest; ++y)
	{
		if (yearly[y] == 0)
		{
			++gap;
			continue;
		}
		if (gap >= DF_HISTORY_GAP_YEARS && beyond[y] * 100u < total * DF_HISTORY_ISLAND_PERCENT)
		{
			oldest = y - gap - 1;
			break;
		}
		gap = 0;
	}

	const int32_t first_year = current_year - oldest < window.first_year ? current_year - oldest : window.first_year;
	const df_history_range res = {first_year, current_year};
	return res;
}

df_count_and_size df_file_group_histogram_total_items(const df_file_group_histogram* h)
{
	df_count_and_size result = {0, 0};
	for (int32_t i = 1; i < DF_FILE_GROUP_MAX_COUNT; ++i)
	{
		result.size += h->counts[i].size;
		result.count += h->counts[i].count;
	}
	return result;
}

df_count_and_size df_file_group_histogram_total_folders(const df_file_group_histogram* h)
{
	return h->counts[df_file_group_folder.id];
}

df_icon df_file_group_histogram_icon(const df_file_group_histogram* h)
{
	int32_t largest = 0;
	for (int32_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; ++i)
	{
		if (h->counts[i].count > h->counts[largest].count)
		{
			largest = i;
		}
	}
	return df_file_group_from_index(largest)->icon;
}

void df_file_group_histogram_record_folder(df_file_group_histogram* h)
{
	h->counts[df_file_group_folder.id].count += 1;
}

void df_file_group_histogram_record_file(df_file_group_histogram* h, const df_index_file* file, dd_string path,
                                         uint8_t rank)
{
	const int32_t ii = file->ft->group->id;
	h->counts[ii].count += 1;
	h->counts[ii].size += file->size;
	if (df_should_replace_thumbnail_representative(path, rank, h->representative_path, h->representative_rank))
	{
		h->representative_path = path;
		h->representative_rank = rank;
	}
}

void df_file_group_histogram_record_type(df_file_group_histogram* h, df_file_type_ref ft, uint64_t size)
{
	const int32_t ii = ft->group->id;
	h->counts[ii].count += 1;
	h->counts[ii].size += size;
}

void df_file_group_histogram_add(df_file_group_histogram* dst, const df_file_group_histogram* src)
{
	for (int32_t i = 1; i < DF_FILE_GROUP_MAX_COUNT; ++i)
	{
		dst->counts[i].size += src->counts[i].size;
		dst->counts[i].count += src->counts[i].count;
	}
	if (df_should_replace_thumbnail_representative(src->representative_path, src->representative_rank,
	                                               dst->representative_path, dst->representative_rank))
	{
		dst->representative_path = src->representative_path;
		dst->representative_rank = src->representative_rank;
	}
}

bool df_file_group_histogram_eq(const df_file_group_histogram* a, const df_file_group_histogram* b)
{
	for (int32_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; ++i)
	{
		if (a->counts[i].count != b->counts[i].count || a->counts[i].size != b->counts[i].size)
		{
			return false;
		}
	}
	return dd_string_eq(a->representative_path, b->representative_path);
}

/* ---- df_item data, update, layout dims, thumbnail state and mutations ---------------------------------------- */

static void sync_layout_aspect(df_item* item)
{
	if ((item->flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0 && item->width > 0 && item->height > 0)
	{
		const bool swaps = df_setting()->show_rotated && dd_orientation_swaps_axes((dd_orientation)item->orientation);
		item->layout_width = swaps ? item->height : item->width;
		item->layout_height = swaps ? item->width : item->height;
	}
	else
	{
		item->layout_width = 0;
		item->layout_height = 0;
	}
}

void df_item_init_blank(df_item* item, uint64_t key)
{
	LD_CHECK(item != NULL);
	memset(item, 0, sizeof(*item));
	item->key = key;
	item->ft = &df_file_type_other;
	item->thumbnail_state = DF_THUMBNAIL_DB_QUERY_PENDING;
	item->presence = DF_ITEM_PRESENCE_UNKNOWN;
	item->online_status = DF_ITEM_ONLINE_STATUS_OFFLINE;
	item->orientation = (uint8_t)DD_ORIENTATION_TOP_LEFT;
	item->random = (int32_t)(next_random_i32() & UINT32_C(0x7fffffff));
}

void df_item_carry_runtime_state(df_item* item, const df_item* prev)
{
	LD_CHECK(item != NULL && prev != NULL);
	const uint32_t carried = DF_ITEM_VISIBLE | DF_ITEM_ERROR | DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART |
	                         DF_ITEM_RETAIN_THUMBNAIL_ON_MODIFY | DF_ITEM_MEDIA_POSITION_CHANGED;
	item->ui_state = prev->ui_state;
	item->flags = (item->flags & ~carried) | (prev->flags & carried);
	/* STAGING_REQUESTED coalesces restages in the thumbnail entry, which staging reads; a copy's bit is only a mirror,
	   so a rebuilt copy does not carry it. */
	item->thumbnail_state = prev->thumbnail_state & ~(uint32_t)DF_THUMBNAIL_STAGING_REQUESTED;
	item->thumbnail_timestamp = prev->thumbnail_timestamp;
	item->thumbnail_request_generation = prev->thumbnail_request_generation;
	item->thumbnail_load_generation = prev->thumbnail_load_generation;
	item->shell_retry_count = prev->shell_retry_count;
	item->presence = prev->presence;
	item->duplicates = prev->duplicates;
	if ((prev->flags & DF_ITEM_MEDIA_POSITION_CHANGED) != 0)
	{
		item->media_position = prev->media_position;
	}
	if ((item->flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) == 0 && prev->width > 0 && prev->height > 0)
	{
		item->width = prev->width;
		item->height = prev->height;
		item->orientation = prev->orientation;
		item->flags = (item->flags & ~(uint32_t)DF_ITEM_LAYOUT_ASPECT_KNOWN) |
		              (prev->flags & (uint32_t)DF_ITEM_LAYOUT_ASPECT_KNOWN);
		sync_layout_aspect(item);
	}
}

void df_item_refresh_layout_dims(df_item* item, const df_image* cover_art, const df_image* thumbnail)
{
	LD_CHECK(item != NULL);
	if (item->ft == &df_file_type_folder || df_item_is_folder(item))
	{
		sync_layout_aspect(item);
		return;
	}

	const df_item_thumb_entry* cached = (cover_art == NULL || thumbnail == NULL) ? thumb_cache_find(item->key) : NULL;
	const df_image* eff_cover = cover_art != NULL ? cover_art : (cached != NULL ? cached->cover_art_surface : NULL);
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_image* eff_thumb = thumbnail != NULL ? thumbnail : (cached != NULL ? cached->thumbnail_surface : NULL);

	if (eff_cover != NULL && eff_cover->pixels.width > 0 && eff_cover->pixels.height > 0)
	{
		item->width = (uint32_t)eff_cover->pixels.width;
		item->height = (uint32_t)eff_cover->pixels.height;
		item->orientation = (uint8_t)eff_cover->orientation;
		item->flags |= DF_ITEM_LAYOUT_ASPECT_KNOWN;
	}
	else if (cached != NULL && df_encoded_image_is_valid(cached->cover_art) &&
	         cached->cover_art->dimensions.width > 0 && cached->cover_art->dimensions.height > 0)
	{
		item->width = (uint32_t)cached->cover_art->dimensions.width;
		item->height = (uint32_t)cached->cover_art->dimensions.height;
		item->orientation = (uint8_t)cached->cover_art->orientation;
		item->flags |= DF_ITEM_LAYOUT_ASPECT_KNOWN;
	}
	else if (md != NULL && md->width > 0 && md->height > 0)
	{
		item->width = md->width;
		item->height = md->height;
		item->orientation = (uint8_t)md->orientation;
		item->flags |= DF_ITEM_LAYOUT_ASPECT_KNOWN;
	}
	else if (eff_thumb != NULL && eff_thumb->pixels.width > 0 && eff_thumb->pixels.height > 0)
	{
		item->width = (uint32_t)eff_thumb->pixels.width;
		item->height = (uint32_t)eff_thumb->pixels.height;
		item->orientation = (uint8_t)eff_thumb->orientation;
		item->flags &= ~(uint32_t)DF_ITEM_LAYOUT_ASPECT_KNOWN;
	}
	else if (cached != NULL && df_encoded_image_is_valid(cached->thumbnail) &&
	         cached->thumbnail->dimensions.width > 0 && cached->thumbnail->dimensions.height > 0)
	{
		item->width = (uint32_t)cached->thumbnail->dimensions.width;
		item->height = (uint32_t)cached->thumbnail->dimensions.height;
		item->orientation = (uint8_t)cached->thumbnail->orientation;
		item->flags &= ~(uint32_t)DF_ITEM_LAYOUT_ASPECT_KNOWN;
	}
	sync_layout_aspect(item);
}

void df_item_init_folder(df_item* item, const df_index_folder* folder)
{
	LD_CHECK(item != NULL && folder != NULL);
	memset(item, 0, sizeof(*item));
	item->key = df_item_key(folder->path);
	item->folder = folder;
	item->file = NULL;
	item->name = folder->name.len > 0 ? folder->name : sys_path_file_name(folder->path);
	item->title = folder->volume;
	item->ft = &df_file_type_folder;
	item->modified = folder->modified;
	item->file_created = folder->created;
	item->media_created = df_item_calc_media_created(item);
	item->flags = DF_ITEM_FOLDER;
	if (folder->is_read_only)
	{
		item->flags |= DF_ITEM_READ_ONLY;
	}
	if (folder->is_in_collection)
	{
		item->flags |= DF_ITEM_IN_COLLECTION;
	}
	item->online_status = DF_ITEM_ONLINE_STATUS_DISK;
	item->presence = DF_ITEM_PRESENCE_UNKNOWN;
	item->orientation = (uint8_t)DD_ORIENTATION_TOP_LEFT;
	item->random = (int32_t)(next_random_i32() & UINT32_C(0x7fffffff));
}

bool df_item_update(df_item* item, const df_index_folder* folder, const df_index_file* file)
{
	LD_CHECK(item != NULL && folder != NULL && file != NULL);
	LD_CHECK(!df_item_is_folder(item));

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string full_path = combine_folder_and_file(folder->path, df_interned_text(file->name),
	                                                    dd_slice_of(path_buf, sizeof path_buf));

	const dd_string prev_name = item->name;
	const uint64_t prev_key = item->key;
	const df_file_type_ref prev_ft = item->ft;
	const uint64_t prev_size = item->size;
	const int64_t prev_modified = item->modified;
	const int64_t prev_created = item->file_created;
	const int64_t prev_media_created = item->media_created;
	const df_item_metadata* prev_md = df_item_metadata_of(item);
	const df_duplicate_info prev_dups = item->file != NULL ? item->file->duplicates
	                                                       : (df_duplicate_info){0, 0, 0, 0, {0, 0}};
	const uint32_t prev_crc = item->crc32c;
	const uint8_t prev_online = item->online_status;
	const bool prev_ro = (item->flags & DF_ITEM_READ_ONLY) != 0;
	const uint32_t prev_w = item->width;
	const uint32_t prev_h = item->height;
	const uint8_t prev_orient = item->orientation;

	item->folder = folder;
	item->file = file;
	item->name = df_interned_text(file->name);
	if (full_path.len > 0)
	{
		item->key = df_item_key(full_path);
	}

	const df_item_online_status new_online = df_index_file_calc_online_status(file);
	if (item->online_status == DF_ITEM_ONLINE_STATUS_OFFLINE && new_online == DF_ITEM_ONLINE_STATUS_DISK)
	{
		item->thumbnail_state &= ~(uint32_t)(DF_THUMBNAIL_LOAD_FAILED | DF_THUMBNAIL_SHELL_PENDING |
		                                     DF_THUMBNAIL_SHELL_RETRY_PENDING);
		item->shell_retry_count = 0;
	}

	item->online_status = (uint8_t)new_online;
	if ((file->flags & DF_INDEX_ITEM_IS_READ_ONLY) != 0)
	{
		item->flags |= DF_ITEM_READ_ONLY;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_READ_ONLY;
	}
	if (folder->is_in_collection)
	{
		item->flags |= DF_ITEM_IN_COLLECTION;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_IN_COLLECTION;
	}

	item->ft = file->ft;
	if (item->ft == NULL && item->name.len > 0)
	{
		item->ft = df_files_file_type_from_name(item->name);
	}
	if (item->ft == NULL)
	{
		item->ft = &df_file_type_other;
	}

	item->size = file->size;
	item->modified = file->file_modified;
	item->file_created = file->file_created;

	if ((item->flags & DF_ITEM_RETAIN_THUMBNAIL_ON_MODIFY) != 0 && item->modified != prev_modified)
	{
		item->flags &= ~(uint32_t)DF_ITEM_RETAIN_THUMBNAIL_ON_MODIFY;
		if ((item->flags & (DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART)) != 0)
		{
			item->thumbnail_timestamp = item->modified;
		}
	}

	const df_item_metadata* md = df_item_metadata_of(item);
	if ((item->flags & DF_ITEM_MEDIA_POSITION_CHANGED) == 0)
	{
		item->media_position = md != NULL ? md->media_position : 0.0;
	}
	item->crc32c = file->crc32c;
	item->duplicates = file->duplicates;
	item->rating = md != NULL ? md->rating : 0;
	item->duration_ms = md != NULL ? (int64_t)md->duration * 1000 : 0;
	item->title = md != NULL ? df_library_caption(md) : df_string_empty();
	item->media_created = df_item_calc_media_created(item);

	if (txt_str_ends(item->name, df_cs(".lnk")))
	{
		item->flags |= DF_ITEM_LINK;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_LINK;
	}

	if (item->ft == &df_file_type_folder)
	{
		item->flags |= DF_ITEM_FOLDER;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_FOLDER;
	}

	df_item_refresh_layout_dims(item, NULL, NULL);

	const bool changed = !dd_string_eq(prev_name, item->name) || prev_key != item->key || prev_ft != item->ft ||
	                     prev_size != item->size || prev_modified != item->modified ||
	                     prev_created != item->file_created || prev_media_created != item->media_created ||
	                     prev_md != md || !df_duplicate_info_eq(prev_dups, file->duplicates) ||
	                     prev_crc != item->crc32c || prev_online != item->online_status ||
	                     prev_ro != ((item->flags & DF_ITEM_READ_ONLY) != 0) || prev_w != item->width ||
	                     prev_h != item->height || prev_orient != item->orientation;

	return changed;
}

void df_item_init_file(df_item* item, const df_index_folder* folder, const df_index_file* file)
{
	LD_CHECK(item != NULL && folder != NULL && file != NULL);
	df_item_init_blank(item, 0);
	(void)df_item_update(item, folder, file);
}

void df_item_update_folder(df_item* item, const df_index_folder* folder, uint64_t total_count, uint64_t total_size)
{
	LD_CHECK(item != NULL && folder != NULL);
	LD_CHECK(df_item_is_folder(item));
	item->folder = folder;
	if (folder->is_read_only)
	{
		item->flags |= DF_ITEM_READ_ONLY;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_READ_ONLY;
	}
	if (folder->is_in_collection)
	{
		item->flags |= DF_ITEM_IN_COLLECTION;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_IN_COLLECTION;
	}
	item->size = total_size;
	item->total_count = total_count;
}

dd_string df_item_extension(const df_item* item)
{
	if (item == NULL || df_item_is_folder(item))
	{
		return df_string_empty();
	}
	const size_t ext = find_ext_offset(item->name);
	return dd_string_make(item->name.p + ext, item->name.len - ext);
}

bool df_item_is_media(const df_item* item)
{
	return item != NULL && item->ft != NULL && df_file_type_is_media(item->ft);
}

bool df_item_is_link(const df_item* item)
{
	return item != NULL && txt_str_ends(item->name, df_cs(".lnk"));
}

bool df_item_has_title(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return md != NULL && df_interned_text(md->title).len > 0;
}

dd_string df_item_title(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return (md == NULL || df_interned_text(md->title).len == 0) ? item->name : df_interned_text(md->title);
}

int32_t df_item_rating(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return md != NULL ? md->rating : 0;
}

dd_string df_item_label(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return md != NULL ? df_interned_text(df_item_details_of(md)->label) : df_string_empty();
}

bool df_item_has_gps(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return md != NULL && df_item_metadata_has_gps(md);
}

bool df_item_has_explore_place_or_time(const df_item* item)
{
	return df_item_has_gps(item) || df_date_is_valid(item->media_created);
}

int64_t df_item_calc_media_created(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	if (md == NULL)
	{
		return utc_to_local_safe(item->file_created);
	}
	const int64_t d = df_item_metadata_created(md);
	if (df_date_is_valid(d))
	{
		return d;
	}
	return utc_to_local_safe(item->file_created);
}

int64_t df_item_file_or_metadata_created(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	const int64_t d = md != NULL ? df_date_pack_created(&md->dates) : 0;
	return df_date_is_valid(d) ? d : utc_to_local_safe(item->file_created);
}

dd_string df_item_sidecars(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return md != NULL ? df_interned_text(md->sidecars) : df_string_empty();
}

dd_string df_item_xmp(const df_item* item)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	return md != NULL ? df_interned_text(md->xmp) : df_string_empty();
}

size_t df_item_sidecars_count(const df_item* item)
{
	const dd_string sc = df_item_sidecars(item);
	if (sc.len == 0)
	{
		return 0;
	}
	return txt_str_split_count(sc, true, NULL);
}

bool df_item_is_read_only(const df_item* item)
{
	return (item->flags & DF_ITEM_READ_ONLY) != 0;
}

bool df_item_is_in_collection(const df_item* item)
{
	return item->folder != NULL && item->folder->is_in_collection;
}

df_item_online_status df_item_online_status_of(const df_item* item)
{
	return (df_item_online_status)item->online_status;
}

dd_string df_item_base_name(const df_item* item)
{
	if (df_item_is_folder(item))
	{
		return item->name;
	}
	const size_t ext = find_ext_offset(item->name);
	return dd_string_make(item->name.p, ext);
}

df_search df_item_containing(const df_item* item)
{
	df_search s;
	df_search_init(&s);
	if (item->folder == NULL)
	{
		return s;
	}
	const dd_string target = df_item_is_folder(item) ? parent_folder_view(item->folder->path) : item->folder->path;
	if (target.len > 0)
	{
		const df_item_selector sel = df_item_selector_make(target, false, df_string_empty());
		(void)df_search_add_selector(&s, &sel);
	}
	return s;
}

void df_item_select(df_item* item, bool selected)
{
	LD_CHECK(df_is_ui_thread());
	if (selected)
	{
		item->ui_state |= UI_ITEM_SELECTED;
	}
	else
	{
		item->ui_state &= (uint8_t)~UI_ITEM_SELECTED;
	}
	df_item_set_error(item, selected && df_item_is_error(item));
}

void df_item_invert_selection(df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	df_item_select(item, !df_item_is_selected(item));
}

void df_item_set_error(df_item* item, bool error)
{
	LD_CHECK(df_is_ui_thread());
	if (error)
	{
		item->flags |= DF_ITEM_ERROR;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_ERROR;
	}
}

void df_item_set_presence(df_item* item, df_item_presence presence)
{
	LD_CHECK(df_is_ui_thread());
	item->presence = (uint8_t)presence;
}

void df_item_set_random(df_item* item, int32_t random)
{
	LD_CHECK(df_is_ui_thread());
	item->random = random;
}

void df_item_set_media_position(df_item* item, double pos)
{
	LD_CHECK(df_is_ui_thread());
	item->media_position = pos;
	item->flags |= DF_ITEM_MEDIA_POSITION_CHANGED;
}

void df_item_set_visible(df_item* item, bool visible)
{
	LD_CHECK(df_is_ui_thread());
	if (visible)
	{
		item->flags |= DF_ITEM_VISIBLE;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_VISIBLE;
	}
}

void df_item_retain_thumbnail_across_next_write(df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	item->flags |= DF_ITEM_RETAIN_THUMBNAIL_ON_MODIFY;
}

void df_item_set_thumbnail_state(df_item* item, uint32_t mask, bool on)
{
	LD_CHECK(df_is_ui_thread());
	if (on)
	{
		item->thumbnail_state |= mask;
	}
	else
	{
		item->thumbnail_state &= ~mask;
	}
}

bool df_item_should_load_thumbnail(const df_item* item, bool has_thumb)
{
	if (df_item_is_folder(item))
	{
		return false;
	}
	if (!df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP) && !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_AV))
	{
		return false;
	}
	if (item->online_status == DF_ITEM_ONLINE_STATUS_OFFLINE)
	{
		return false;
	}
	if ((item->thumbnail_state & DF_THUMBNAIL_LOAD_BLOCKED) != 0)
	{
		return false;
	}
	if (!has_thumb)
	{
		return true;
	}
	return item->thumbnail_timestamp != item->modified;
}

bool df_item_should_load_shell_thumbnail(const df_item* item, bool has_thumb)
{
	if (df_item_is_folder(item))
	{
		return false;
	}
	if (item->online_status != DF_ITEM_ONLINE_STATUS_OFFLINE)
	{
		return false;
	}
	if (!df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP) && !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_AV))
	{
		return false;
	}
	if ((item->thumbnail_state & DF_THUMBNAIL_LOAD_BLOCKED) != 0)
	{
		return false;
	}
	return !has_thumb;
}

void df_item_set_shell_thumbnail_retry_pending(df_item* item, bool v, bool counted)
{
	LD_CHECK(df_is_ui_thread());
	if (v && counted && ++item->shell_retry_count > DF_MAX_SHELL_THUMBNAIL_RETRIES)
	{
		item->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SHELL_RETRY_PENDING;
		item->thumbnail_state |= DF_THUMBNAIL_LOAD_FAILED;
		return;
	}
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_SHELL_RETRY_PENDING, v);
}

uint64_t df_item_begin_thumbnail_load(df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	item->thumbnail_state |= DF_THUMBNAIL_LOADING;
	item->thumbnail_load_generation = ++item->thumbnail_request_generation;
	return item->thumbnail_load_generation;
}

uint64_t df_item_begin_thumbnail_request(df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	item->thumbnail_state |= DF_THUMBNAIL_SHELL_PENDING;
	return ++item->thumbnail_request_generation;
}

uint64_t df_item_begin_db_thumbnail_query(df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	if ((item->thumbnail_state & DF_THUMBNAIL_DB_QUERY_PENDING) == 0)
	{
		return 0;
	}
	item->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_DB_QUERY_PENDING;
	return ++item->thumbnail_request_generation;
}

void df_item_set_db_thumbnail_query_in_flight(df_item* item, bool v)
{
	LD_CHECK(df_is_ui_thread());
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_DB_QUERY_IN_FLIGHT, v && !df_item_is_folder(item));
}

bool df_item_is_current_thumbnail_request(const df_item* item, uint64_t generation)
{
	return generation == item->thumbnail_request_generation;
}

bool df_item_is_current_thumbnail_load(const df_item* item, uint64_t generation)
{
	return generation == item->thumbnail_load_generation;
}

/* ---- Display info -------------------------------------------------------------------------------------------- */

df_item_display_info df_item_populate_info(const df_item* item)
{
	df_item_display_info result;
	memset(&result, 0, sizeof(result));
	result.icon = DF_ICON_DOCUMENT;
	result.online_status = DF_ITEM_ONLINE_STATUS_DISK;
	result.presence = DF_ITEM_PRESENCE_UNKNOWN;

	if (item == NULL)
	{
		return result;
	}

	if (df_item_is_folder(item))
	{
		const dd_string fpath = item->folder != NULL ? item->folder->path : df_string_empty();
		result.icon = folder_is_drive(fpath) ? DF_ICON_DISK : DF_ICON_FOLDER;
		result.name = item->name;
		result.title_is_heading = true;
		result.title = item->folder != NULL ? item->folder->volume : df_string_empty();
		result.caption = result.title;
		result.items = (int32_t)item->total_count;
		result.size = item->size;
		result.modified = utc_to_local_safe(item->modified);
		result.created = item->media_created;
		return result;
	}

	const df_file_type_ref mt = item->ft != NULL ? item->ft : &df_file_type_other;
	result.folder = item->folder != NULL ? item->folder->path : df_string_empty();
	result.online_status = (df_item_online_status)item->online_status;
	result.presence = (df_item_presence)item->presence;
	result.name = item->name;

	if (!df_item_is_link(item))
	{
		result.size = item->size;
		result.duplicates = item->file != NULL ? (int32_t)item->file->duplicates.count : 0;

		const df_item_metadata* md = df_item_metadata_of(item);
		const df_item_details* details = df_item_details_of(md);
		if (md != NULL)
		{
			result.title = df_interned_text(md->title);
			result.caption = df_library_caption(md);
			result.episode = df_episode_label(md);
			if (md->kind == DF_MEDIA_KIND_FILM)
			{
				result.year = (int32_t)md->year;
			}
			result.track = (int32_t)details->track.x;
			result.disk = (int32_t)details->disk.x;
			result.duration = (int32_t)md->duration;
			result.rating = (int32_t)md->rating;
			result.label = df_interned_text(details->label);
			result.sidecars = (int32_t)df_item_sidecars_count(item);
			result.bitrate = df_interned_text(details->bitrate);
			result.pixel_format = df_interned_text(details->pixel_format);
			result.dimensions = df_item_metadata_dimensions(md);
			result.audio_channels = details->audio_channels;
			result.audio_sample_rate = details->audio_sample_rate;
			result.audio_sample_type = details->audio_sample_type;
		}

		result.icon = mt->icon;
		result.modified = utc_to_local_safe(item->modified);
		result.created = item->media_created;
		result.file_created = df_item_file_or_metadata_created(item);
	}

	return result;
}

/* ---- Unique items -------------------------------------------------------------------------------------------- */

void df_unique_items_init(df_unique_items* u)
{
	df_hash_init(&u->by_key);
}

void df_unique_items_free(df_unique_items* u)
{
	df_hash_free(&u->by_key);
}

void df_unique_items_clear(df_unique_items* u)
{
	df_hash_clear(&u->by_key);
}

dd_status df_unique_items_append_listing(df_unique_items* u, const df_listing* listing)
{
	for (size_t i = 0; i < listing->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&listing->items, i);
		const dd_status st = df_hash_put(&u->by_key, item->key, (uint64_t)i);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

dd_status df_unique_items_append_set(df_unique_items* u, const df_item_set* set, const df_listing* listing)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		uint64_t listing_idx = 0;
		if (df_hash_get(&listing->by_key, item->key, &listing_idx))
		{
			const dd_status st = df_hash_put(&u->by_key, item->key, listing_idx);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	return DD_OK;
}

df_item* df_unique_items_find(const df_unique_items* u, const df_listing* listing, uint64_t key)
{
	if (key == 0)
	{
		return NULL;
	}
	uint64_t idx = 0;
	if (!df_hash_get(&u->by_key, key, &idx))
	{
		return NULL;
	}
	if ((size_t)idx >= listing->items.count)
	{
		return NULL;
	}
	return (df_item*)df_array_at(&listing->items, (size_t)idx);
}

/* ---- Process validation -------------------------------------------------------------------------------------- */

void df_process_result_record_error(df_process_result* r, const df_item* item, df_process_result_code result_code,
                                    bool mark_errors, df_listing* listing_to_mark)
{
	LD_CHECK(r != NULL && item != NULL);
	if (r->code == DF_PROCESS_RESULT_OK || r->code == result_code)
	{
		r->code = result_code;
		if (r->first_file_name.len == 0)
		{
			r->first_file_name = item->name;
			df_text_copy(dd_slice_of(r->first_file_extension, sizeof(r->first_file_extension)),
			             df_item_extension(item));
		}
		if (mark_errors && listing_to_mark != NULL)
		{
			df_item* live = df_listing_find(listing_to_mark, item->key);
			if (live != NULL)
			{
				df_item_set_error(live, true);
			}
		}
		r->items_count += 1;
	}
}

dd_string df_process_result_to_string(const df_process_result* r, dd_slice_u8 out)
{
	LD_CHECK(r != NULL);
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	out.p[0] = 0;

	if (r->code == DF_PROCESS_RESULT_NOTHING_SELECTED)
	{
		return df_text_copy(out, df_tt(DF_T_NO_ITEMS_ARE_SELECTED));
	}
	if (r->code == DF_PROCESS_RESULT_OK)
	{
		return df_string_empty();
	}

	char head_buf[DF_LINE_CAP];
	const dd_string head = df_format_plural_named(DF_P_CANNOT_PROCESS_FMT, r->first_file_name, (int64_t)r->items_count,
	                                              0, 0, dd_slice_of(head_buf, sizeof head_buf));
	df_text_copy(out, head);
	df_text_append(out, df_cs(" "));

	switch (r->code)
	{
	case DF_PROCESS_RESULT_CLOUD_ITEM: return df_text_append(out, df_tt(DF_T_NOT_SUPPORTED_CLOUD));
	case DF_PROCESS_RESULT_READ_ONLY: return df_text_append(out, df_tt(DF_T_NOT_SUPPORTED_READONLY));
	case DF_PROCESS_RESULT_CANNOT_EMBED_XMP: return df_text_append(out, df_tt(DF_T_NOT_SUPPORTED_READONLY_METADATA));
	case DF_PROCESS_RESULT_NOT_PHOTO: return df_text_append(out, df_tt(DF_T_NOT_SUPPORTED_PHOTO));
	case DF_PROCESS_RESULT_CANNOT_SAVE_PIXELS: return df_text_append(out, df_tt(DF_T_NOT_SUPPORTED_SAVE_FORMAT));
	case DF_PROCESS_RESULT_CANNOT_EDIT:
	{
		char tail_buf[DF_LINE_CAP];
		const dd_string ext = df_text_of(
			dd_view_u8_make((const uint8_t*)r->first_file_extension, sizeof(r->first_file_extension)));
		const dd_string tail = df_format1(df_tt(DF_T_CANNOT_EDIT_FMT), ext, dd_slice_of(tail_buf, sizeof tail_buf));
		return df_text_append(out, tail);
	}
	case DF_PROCESS_RESULT_FOLDER: return df_text_append(out, df_tt(DF_T_NOT_SUPPORTED_FOLDER));
	case DF_PROCESS_RESULT_OK:
	case DF_PROCESS_RESULT_NOTHING_SELECTED: break;
	}

	return df_text_of(dd_slice_u8_view(out));
}

/* ---- Item set methods ---------------------------------------------------------------------------------------- */

void df_item_set_shuffle(df_item_set* set)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		df_item* item = (df_item*)df_array_at(&set->items, i);
		item->random = (int32_t)(next_random_i32() & UINT32_C(0x7fffffff));
	}
}

bool df_item_set_has_errors(const df_item_set* set)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_item_is_error(item))
		{
			return true;
		}
	}
	return false;
}

bool df_item_set_has_folders(const df_item_set* set)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_item_is_folder(item))
		{
			return true;
		}
	}
	return false;
}

bool df_item_set_single_file_extension(const df_item_set* set)
{
	if (df_item_set_has_folders(set) || set->items.count == 0)
	{
		return false;
	}
	const dd_string ext = df_item_extension((const df_item*)df_array_at(&set->items, 0));
	for (size_t i = 1; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (!df_text_ieq(ext, df_item_extension(item)))
		{
			return false;
		}
	}
	return true;
}

df_file_group_histogram df_item_set_summary(const df_item_set* set)
{
	df_file_group_histogram result;
	memset(&result, 0, sizeof(result));

	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_item_is_folder(item))
		{
			df_file_group_histogram_record_folder(&result);
		}
		else
		{
			df_file_group_histogram_record_type(&result, item->ft, item->size);
		}
	}
	return result;
}

df_item_set_info df_item_set_get_info(const df_item_set* set)
{
	df_item_set_info result;
	memset(&result, 0, sizeof(result));

	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);

		if (md != NULL)
		{
			if (df_item_sidecars_count(item) > 0)
			{
				result.sidecars += 1;
			}
			if (df_item_is_media(item))
			{
				if (df_interned_text(md->tags).len == 0)
				{
					result.untagged += 1;
				}
				if (df_interned_text(md->location_country).len == 0)
				{
					result.unlocated += 1;
				}
				if (md->rating == 0)
				{
					result.unrated += 1;
				}
				if (df_interned_text(df_item_details_of(md)->copyright_credit).len == 0)
				{
					result.uncredited += 1;
				}
			}
		}

		if (item->file != NULL && item->file->duplicates.count > 1)
		{
			result.duplicates += 1;
		}
		if (df_item_rating(item) == -1)
		{
			result.rejected += 1;
		}
	}

	return result;
}

df_file_type_ref df_item_set_group_file_type(const df_item_set* set)
{
	df_file_type_ref ft = &df_file_type_other;
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (item->ft != ft)
		{
			if (ft == &df_file_type_other)
			{
				ft = item->ft;
			}
			else
			{
				return &df_file_type_other;
			}
		}
	}
	return ft;
}

df_process_result df_item_set_can_process(const df_item_set* set, df_process_items_type file_types, bool mark_errors,
                                          df_listing* listing_to_mark)
{
	df_process_result result;
	memset(&result, 0, sizeof(result));

	if (file_types != DF_PROCESS_LOCAL_FILE_OR_FOLDER)
	{
		for (size_t i = 0; i < set->items.count; ++i)
		{
			const df_item* item = (const df_item*)df_array_at(&set->items, i);
			if (df_item_is_folder(item))
			{
				df_process_result_record_error(&result, item, DF_PROCESS_RESULT_FOLDER, mark_errors, listing_to_mark);
			}
		}
	}

	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		const df_file_type_ref ft = item->ft;

		if (file_types == DF_PROCESS_PHOTOS_ONLY && !df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP))
		{
			df_process_result_record_error(&result, item, DF_PROCESS_RESULT_NOT_PHOTO, mark_errors, listing_to_mark);
		}

		if (file_types == DF_PROCESS_CAN_SAVE_PIXELS)
		{
			if (df_item_is_read_only(item))
			{
				df_process_result_record_error(&result, item, DF_PROCESS_RESULT_READ_ONLY, mark_errors,
				                               listing_to_mark);
			}
			else
			{
				uint8_t path_buf[DF_PATH_CAP];
				const dd_string p = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
				if (!df_files_can_turn(p))
				{
					df_process_result_record_error(&result, item, DF_PROCESS_RESULT_CANNOT_SAVE_PIXELS, mark_errors,
					                               listing_to_mark);
				}
			}
		}

		if (file_types == DF_PROCESS_CAN_SAVE_METADATA)
		{
			if (df_file_type_has_trait(ft, DF_FILE_TRAIT_EMBEDDED_XMP) && df_item_is_read_only(item))
			{
				df_process_result_record_error(&result, item, DF_PROCESS_RESULT_CANNOT_EMBED_XMP, mark_errors,
				                               listing_to_mark);
			}
			if (!df_file_type_has_trait(ft, DF_FILE_TRAIT_EDIT))
			{
				df_process_result_record_error(&result, item, DF_PROCESS_RESULT_CANNOT_EDIT, mark_errors,
				                               listing_to_mark);
			}
		}
	}

	return result;
}

dd_status df_item_set_selected(const df_item_set* set, df_item_set* out)
{
	df_item_set_clear(out);
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_item_is_selected(item))
		{
			const dd_status st = df_item_set_add(out, item);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	return DD_OK;
}

dd_string df_item_set_first_name(const df_item_set* set)
{
	if (set->items.count == 0)
	{
		return df_string_empty();
	}
	return ((const df_item*)df_array_at(&set->items, 0))->name;
}

const df_item* df_item_set_find_name(const df_item_set* set, dd_string name)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_text_ieq(item->name, name))
		{
			return item;
		}
		if (item->folder != NULL && df_text_ieq(sys_path_file_name(item->folder->path), name))
		{
			return item;
		}
	}
	return NULL;
}

const df_item* df_item_set_find_key(const df_item_set* set, uint64_t key)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (item->key == key)
		{
			return item;
		}
	}
	return NULL;
}

const df_item* df_item_set_find_path(const df_item_set* set, dd_string path)
{
	return df_item_set_find_key(set, df_item_key(path));
}

uint64_t df_item_set_file_size(const df_item_set* set)
{
	uint64_t total = 0;
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		total += item->size;
	}
	return total;
}

bool df_item_set_contains_key(const df_item_set* set, uint64_t key)
{
	return df_item_set_find_key(set, key) != NULL;
}

dd_status df_item_set_folder_paths(const df_item_set* set, df_array* out_paths)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_item_is_folder(item) && item->folder != NULL)
		{
			dd_string* slot = (dd_string*)df_array_push(out_paths);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = item->folder->path;
		}
	}
	return DD_OK;
}

static dd_status split_file_sidecars(dd_string text, dd_slice_string parts, size_t* count)
{
	const dd_status st = txt_str_split(text, true, NULL, parts, count);
	if (st != DD_OK)
	{
		return st == DD_TOO_SMALL ? DD_LIMIT : st;
	}
	for (size_t i = 0; i < *count; ++i)
	{
		if (!sys_name_is_valid(parts.p[i]))
		{
			return DD_MALFORMED;
		}
	}
	return DD_OK;
}

static dd_status add_unique_file_path(df_array* paths, df_hash* seen, dd_string path)
{
	if (path.len == 0)
	{
		return DD_OK;
	}
	const uint64_t key = df_item_key(path);
	if (df_hash_get(seen, key, NULL))
	{
		return DD_OK;
	}
	const dd_status st = df_hash_put(seen, key, 1);
	if (st != DD_OK)
	{
		return st;
	}
	dd_string* slot = (dd_string*)df_array_push(paths);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = df_intern(path);
	return DD_OK;
}

dd_status df_item_set_file_paths(const df_item_set* set, bool include_sidecars, df_array* out_paths)
{
	df_hash seen;
	df_hash_init(&seen);

	const size_t start = out_paths->count;
	dd_status st = DD_OK;
	for (size_t i = 0; i < set->items.count && st == DD_OK; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (df_item_is_folder(item) || item->folder == NULL)
		{
			continue;
		}

		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
		st = path.len == 0 && include_sidecars ? DD_TOO_LARGE : add_unique_file_path(out_paths, &seen, path);

		if (st == DD_OK && include_sidecars)
		{
			const dd_string sc = df_item_sidecars(item);
			dd_string parts[DF_FILE_GROUP_MAX_SIDECARS];
			size_t count = 0;
			st = split_file_sidecars(sc, (dd_slice_string){parts, DF_FILE_GROUP_MAX_SIDECARS}, &count);
			for (size_t j = 0; j < count && st == DD_OK; ++j)
			{
				uint8_t sc_buf[DF_PATH_CAP];
				const dd_string sc_path = combine_folder_and_file(item->folder->path, parts[j],
				                                                  dd_slice_of(sc_buf, sizeof sc_buf));
				st = sc_path.len != 0 ? add_unique_file_path(out_paths, &seen, sc_path) : DD_TOO_LARGE;
			}
		}
	}

	df_hash_free(&seen);
	if (st != DD_OK)
	{
		out_paths->count = start;
	}
	return st;
}

dd_status df_item_set_ids(const df_item_set* set, df_array* out_folders, df_array* out_files)
{
	dd_status st = df_item_set_folder_paths(set, out_folders);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < set->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&set->items, i);
		if (!df_item_is_folder(item))
		{
			uint8_t path_buf[DF_PATH_CAP];
			const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
			if (path.len > 0)
			{
				dd_string* slot = (dd_string*)df_array_push(out_files);
				if (slot == NULL)
				{
					return DD_NO_MEMORY;
				}
				*slot = df_intern(path);
			}
		}
	}
	return DD_OK;
}

/* ---- Group keys ---------------------------------------------------------------------------------------------- */

uint32_t df_local_today_days(void)
{
	const int64_t now_utc = sys_utc_now();
	int64_t now_local = now_utc;
	(void)sys_utc_to_local(now_utc, &now_local); /* fall back to UTC if conversion fails */
	return txt_date_to_days((txt_date){(uint64_t)now_local});
}

df_group_key df_date_group_key(int64_t when, uint32_t today)
{
	df_group_key result;
	memset(&result, 0, sizeof(result));
	result.type = DF_GROUP_KEY_GROUPED_VALUE;

	if (df_date_is_valid(when))
	{
		const uint32_t day = txt_date_to_days((txt_date){(uint64_t)when});
		if (day == today)
		{
			result.order1 = 0;
		}
		else if (day + 1u == today)
		{
			result.order1 = 1;
		}
		else
		{
			const txt_day d = txt_date_to_day((txt_date){(uint64_t)when});
			result.order1 = 3000 - d.year;
			result.order2 = 100 - d.month;
		}
	}

	return result;
}

static df_group_key make_typed_group_key(uint32_t type)
{
	df_group_key k;
	memset(&k, 0, sizeof(k));
	k.type = type;
	return k;
}

static df_group_key media_type_group_key(const df_item* item)
{
	df_group_key result;
	memset(&result, 0, sizeof(result));
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	char buf[DF_LINE_CAP];
	const dd_string name = df_file_type_display_name(ft, true, dd_slice_of(buf, sizeof buf));
	result.order1 = ft->group->id;
	result.type = (uint32_t)ft->group->key;
	result.text1 = df_intern(name);
	result.group = ft->group;
	return result;
}

static df_group_key size_group_key(const df_item* item)
{
	const int64_t sb = df_size_bucket((int64_t)item->size);
	if (sb == 0)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}
	const int32_t bucket = txt_number_round32(sqrt((double)sb));
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	result.order1 = df_setting()->sort_sizes_ascending ? bucket : -bucket;
	return result;
}

static df_group_key extension_group_key(const df_item* item)
{
	dd_string ext = df_item_extension(item);
	if (ext.len == 0)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}
	if (ext.p[0] == '.')
	{
		ext = dd_string_make(ext.p + 1, ext.len - 1);
	}
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	result.text1 = df_intern(ext);
	return result;
}

static df_group_key folder_group_key(const df_item* item)
{
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	if (item->folder != NULL)
	{
		result.text1 = df_item_is_folder(item) ? df_intern(parent_folder_view(item->folder->path)) : item->folder->path;
	}
	return result;
}

static df_group_key location_group_key(const df_item* item, df_location_cache* locations)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	if (md == NULL)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}

	dd_string country = df_interned_text(md->location_country);
	dd_string state = df_interned_text(md->location_state);
	dd_string place = df_interned_text(md->location_place);

	if (locations != NULL && df_gps_is_valid(md->coordinate) && (country.len == 0 || state.len == 0 || place.len == 0))
	{
		const df_located_place resolved = df_location_cache_find_attributed(locations, md->coordinate.latitude,
		                                                                    md->coordinate.longitude, NULL);
		if (country.len == 0)
		{
			country = resolved.place.country;
		}
		if (state.len == 0)
		{
			state = resolved.place.state;
		}
		if (place.len == 0)
		{
			place = resolved.place.place;
		}
	}

	if (country.len == 0 && state.len == 0 && place.len == 0)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}

	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	result.text1 = df_normalize_county_name(country);
	result.text2 = state;
	result.text3 = place;
	return result;
}

static df_group_key camera_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	if (md != NULL && df_interned_text(md->camera_manufacturer).len > 0)
	{
		df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		result.text1 = df_interned_text(md->camera_manufacturer);
		result.text2 = df_interned_text(md->camera_model);
		return result;
	}
	return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
}

static df_group_key album_show_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* details = df_item_details_of(md);
	if (md == NULL)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}
	if (df_interned_text(details->show).len > 0)
	{
		df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		result.text1 = df_interned_text(details->show);
		result.text1_prop_type = DF_PROP_SHOW;
		if (details->season != 0)
		{
			result.order3 = (int32_t)details->season;
		}
		return result;
	}
	if (df_interned_text(details->album_artist).len > 0 || df_interned_text(details->artist).len > 0 ||
	    df_interned_text(details->album).len > 0)
	{
		df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		if (df_interned_text(details->album_artist).len > 0)
		{
			result.text1 = df_interned_text(details->album_artist);
			result.text1_prop_type = DF_PROP_ALBUM_ARTIST;
		}
		else if (df_interned_text(details->artist).len > 0)
		{
			result.text1 = df_interned_text(details->artist);
			result.text1_prop_type = DF_PROP_ARTIST;
		}
		if (df_interned_text(details->album).len > 0)
		{
			result.text2 = df_interned_text(details->album);
		}
		return result;
	}
	return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
}

static df_group_key year_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	if (md != NULL && md->year != 0)
	{
		df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		result.order1 = df_setting()->sort_dates_descending ? -(int32_t)md->year : (int32_t)md->year;
		return result;
	}
	return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
}

static df_group_key artist_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* md_details = df_item_details_of(md);
	if (md != NULL &&
	    (df_interned_text(md_details->artist).len > 0 || df_interned_text(md_details->album_artist).len > 0))
	{
		const bool own = df_interned_text(md_details->artist).len > 0;
		df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		result.text1 = own ? df_interned_text(md_details->artist) : df_interned_text(md_details->album_artist);
		result.text1_prop_type = own ? DF_PROP_ARTIST : DF_PROP_ALBUM_ARTIST;
		return result;
	}
	return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
}

static df_group_key genre_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* md_details = df_item_details_of(md);
	if (md != NULL && df_interned_text(md_details->genre).len > 0)
	{
		df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		result.text1 = df_interned_text(md_details->genre);
		result.text1_prop_type = DF_PROP_GENRE;
		return result;
	}
	return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
}

static dd_string related_axis_text(df_related_axis axis)
{
	switch (axis)
	{
	case DF_RELATED_AXIS_FILM: return df_tt(DF_T_RELATED_GROUP_FILM);
	case DF_RELATED_AXIS_ALBUM: return df_tt(DF_T_RELATED_GROUP_ALBUM);
	case DF_RELATED_AXIS_SERIES: return df_tt(DF_T_RELATED_GROUP_SERIES);
	case DF_RELATED_AXIS_TIME: return df_tt(DF_T_RELATED_GROUP_TIME);
	case DF_RELATED_AXIS_ON_THIS_DAY: return df_tt(DF_T_RELATED_GROUP_ON_THIS_DAY);
	case DF_RELATED_AXIS_LOCATION: return df_tt(DF_T_RELATED_GROUP_LOCATION);
	case DF_RELATED_AXIS_DUPLICATE: return df_tt(DF_T_RELATED_GROUP_DUPLICATES);
	}
	return df_tt(DF_T_RELATED_GROUP_DUPLICATES);
}

static df_icon related_axis_icon(df_related_axis axis)
{
	switch (axis)
	{
	case DF_RELATED_AXIS_FILM: return DF_ICON_VIDEO;
	case DF_RELATED_AXIS_ALBUM: return DF_ICON_AUDIO;
	case DF_RELATED_AXIS_SERIES: return DF_ICON_VIDEO;
	case DF_RELATED_AXIS_TIME: return DF_ICON_TIME;
	case DF_RELATED_AXIS_ON_THIS_DAY: return DF_ICON_TODAY;
	case DF_RELATED_AXIS_LOCATION: return DF_ICON_LOCATION;
	case DF_RELATED_AXIS_DUPLICATE: return DF_ICON_COMPARE;
	}
	return DF_ICON_COMPARE;
}

static df_group_key related_group_key(df_search_result_type search_result_type)
{
	const df_related_axis axis = df_related_axis_of(search_result_type);
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	result.order1 = (int32_t)axis;
	result.text1 = df_intern(related_axis_text(axis));
	result.icon = related_axis_icon(axis);
	return result;
}

static df_group_key rating_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* md_details = df_item_details_of(md);
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	if (md != NULL)
	{
		if (md->rating != 0)
		{
			result.type = DF_GROUP_KEY_GROUPED_VALUE;
			result.order1 = md->rating == -1 ? DF_RATING_REJECT_NUM : DF_RATING_BASE_NUM - (int32_t)md->rating;
		}
		if (df_interned_text(md_details->label).len > 0)
		{
			result.text1 = df_interned_text(md_details->label);
			result.type = DF_GROUP_KEY_GROUPED_VALUE;
		}
	}
	return result;
}

static df_group_key resolution_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	if (md == NULL || md->width == 0 || md->height == 0)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}

	const ld_size extent = {(int32_t)md->width, (int32_t)md->height};
	char disp_buf[DF_LINE_CAP];
	const dd_string display_name = df_file_group_display_name(ft->group, true, dd_slice_of(disp_buf, sizeof disp_buf));
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);

	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_AV))
	{
		const dd_string video_res = df_format_video_resolution(extent);
		result.order1 = ft->group->id;
		result.order2 = 1 + txt_number_round32(sqrt((double)extent.width * (double)extent.height));
		result.text1 = df_intern(display_name);
		if (video_res.len > 0)
		{
			result.text2 = df_intern(video_res);
		}
		else
		{
			char res_buf[64];
			const int n = snprintf(res_buf, sizeof res_buf, "%" PRId32 "x%" PRId32, extent.width, extent.height);
			if (n > 0)
			{
				result.text2 = df_intern(dd_string_make((const uint8_t*)res_buf, (size_t)n));
			}
		}
		return result;
	}

	if (extent.width <= 128 && extent.height <= 128)
	{
		result.order1 = 1;
		result.order2 = 0;
		result.text1 = df_intern(display_name);
		result.text2 = df_intern(df_cs("icon size"));
	}
	else
	{
		const double mp = calc_mega_pixels_f64(extent.width, extent.height);
		if (mp < 0.9)
		{
			result.order1 = 1;
			result.order2 = 1;
			result.text1 = df_intern(display_name);
			result.text2 = df_intern(df_cs("small size"));
		}
		else
		{
			const int64_t n = df_exp_round(mp);
			char mp_buf[64];
			const int len = snprintf(mp_buf, sizeof mp_buf, "%" PRId64 " megapixels", n);
			result.order1 = 1;
			result.order2 = 1 + txt_number_round32(sqrt((double)n));
			result.text1 = df_intern(display_name);
			if (len > 0)
			{
				result.text2 = df_intern(dd_string_make((const uint8_t*)mp_buf, (size_t)len));
			}
		}
	}
	return result;
}

static df_group_key aspect_ratio_group_key(const df_item* item)
{
	const df_file_type_ref ft = item->ft != NULL ? item->ft : &df_file_type_other;
	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_NO_METADATA_GROUPING))
	{
		return make_typed_group_key((uint32_t)ft->group->key);
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	if (md == NULL || md->width == 0 || md->height == 0)
	{
		return make_typed_group_key(DF_GROUP_KEY_GROUPED_NO_VALUE);
	}

	typedef struct ratio_label
	{
		df_aspect_ratio_bucket bucket;
		int32_t order;
		const char* landscape;
		const char* portrait;
	} ratio_label;

	static const ratio_label labels[] = {
		{DF_ASPECT_RATIO_BUCKET_SQUARE, 1000, "1:1", "1:1"},
		{DF_ASPECT_RATIO_BUCKET_FIVE_FOUR, 1250, "5:4", "4:5"},
		{DF_ASPECT_RATIO_BUCKET_FOUR_THREE, 1333, "4:3", "3:4"},
		{DF_ASPECT_RATIO_BUCKET_THREE_TWO, 1500, "3:2", "2:3"},
		{DF_ASPECT_RATIO_BUCKET_SIXTEEN_TEN, 1600, "16:10", "10:16"},
		{DF_ASPECT_RATIO_BUCKET_SIXTEEN_NINE, 1778, "16:9", "9:16"},
		{DF_ASPECT_RATIO_BUCKET_TWENTY_ONE_NINE, 2333, "21:9", "9:21"},
	};

	const ld_size dims = {(int32_t)md->width, (int32_t)md->height};
	const df_aspect_ratio_group ag = df_calc_aspect_ratio_group(dims);

	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	result.order1 = ag.is_portrait ? 1 : 0;
	result.order2 = 10000;

	for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i)
	{
		if (ag.bucket == labels[i].bucket)
		{
			result.order2 = labels[i].order;
			result.text1 = df_intern(df_cs(ag.is_portrait ? labels[i].portrait : labels[i].landscape));
			return result;
		}
	}

	result.text1 = df_intern(
		df_tt(ag.is_portrait ? DF_T_ASPECT_RATIO_OTHER_PORTRAIT : DF_T_ASPECT_RATIO_OTHER_LANDSCAPE));
	return result;
}

static df_group_key presence_group_key(df_item_presence pr)
{
	df_group_key result = make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	result.order1 = (int32_t)pr;

	switch (pr)
	{
	case DF_ITEM_PRESENCE_THIS_IN:
		result.text1 = df_intern(df_tt(DF_T_PRESENCE_THIS_IN));
		result.icon = DF_ICON_CHECK;
		break;
	case DF_ITEM_PRESENCE_SIMILAR_IN:
		result.text1 = df_intern(df_tt(DF_T_PRESENCE_SIMILAR_IN));
		result.icon = DF_ICON_COMPARE;
		break;
	case DF_ITEM_PRESENCE_NOT_IN:
		result.text1 = df_intern(df_tt(DF_T_PRESENCE_NOT_IN));
		result.icon = DF_ICON_DEL;
		break;
	case DF_ITEM_PRESENCE_NEWER_IN:
		result.text1 = df_intern(df_tt(DF_T_PRESENCE_NEWER_IN));
		result.icon = DF_ICON_ADD2;
		break;
	case DF_ITEM_PRESENCE_OLDER_IN:
		result.text1 = df_intern(df_tt(DF_T_PRESENCE_OLDER_IN));
		result.icon = DF_ICON_REMOVE2;
		break;
	case DF_ITEM_PRESENCE_UNKNOWN:
		result.text1 = df_intern(df_tt(DF_T_PRESENCE_LOADING));
		result.icon = DF_ICON_UNKNOWN;
		break;
	}
	return result;
}

df_group_key df_item_group_key(const df_item* item, df_group_by group_order, uint32_t today,
                               df_location_cache* locations, df_search_result_type search_result_type)
{
	LD_CHECK(item != NULL);
	if (df_item_is_folder(item))
	{
		switch (group_order)
		{
		case DF_GROUP_BY_SIZE: return size_group_key(item);
		case DF_GROUP_BY_FOLDER: return folder_group_key(item);
		case DF_GROUP_BY_DATE_CREATED:
		case DF_GROUP_BY_DATE_ORIGINAL:
		case DF_GROUP_BY_DATE_MODIFIED: return make_typed_group_key(DF_GROUP_KEY_FOLDER);
		case DF_GROUP_BY_SHUFFLE: return make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
		case DF_GROUP_BY_FILE_TYPE:
		case DF_GROUP_BY_EXTENSION:
		case DF_GROUP_BY_LOCATION:
		case DF_GROUP_BY_RATING_LABEL:
		case DF_GROUP_BY_CAMERA:
		case DF_GROUP_BY_RESOLUTION:
		case DF_GROUP_BY_ALBUM_SHOW:
		case DF_GROUP_BY_PRESENCE:
		case DF_GROUP_BY_ASPECT_RATIO:
		case DF_GROUP_BY_RELATED:
		case DF_GROUP_BY_YEAR:
		case DF_GROUP_BY_ARTIST:
		case DF_GROUP_BY_GENRE: return media_type_group_key(item);
		}
		return media_type_group_key(item);
	}

	switch (group_order)
	{
	case DF_GROUP_BY_SIZE: return size_group_key(item);
	case DF_GROUP_BY_EXTENSION: return extension_group_key(item);
	case DF_GROUP_BY_FOLDER: return folder_group_key(item);
	case DF_GROUP_BY_LOCATION: return location_group_key(item, locations);
	case DF_GROUP_BY_RATING_LABEL: return rating_group_key(item);
	case DF_GROUP_BY_DATE_CREATED: return df_date_group_key(df_item_file_or_metadata_created(item), today);
	case DF_GROUP_BY_DATE_ORIGINAL: return df_date_group_key(item->media_created, today);
	case DF_GROUP_BY_DATE_MODIFIED: return df_date_group_key(utc_to_local_safe(item->modified), today);
	case DF_GROUP_BY_RESOLUTION: return resolution_group_key(item);
	case DF_GROUP_BY_ASPECT_RATIO: return aspect_ratio_group_key(item);
	case DF_GROUP_BY_CAMERA: return camera_group_key(item);
	case DF_GROUP_BY_ALBUM_SHOW: return album_show_group_key(item);
	case DF_GROUP_BY_YEAR: return year_group_key(item);
	case DF_GROUP_BY_ARTIST: return artist_group_key(item);
	case DF_GROUP_BY_GENRE: return genre_group_key(item);
	case DF_GROUP_BY_SHUFFLE: return make_typed_group_key(DF_GROUP_KEY_GROUPED_VALUE);
	case DF_GROUP_BY_PRESENCE: return presence_group_key((df_item_presence)item->presence);
	case DF_GROUP_BY_RELATED: return related_group_key(search_result_type);
	case DF_GROUP_BY_FILE_TYPE: return media_type_group_key(item);
	}
	return media_type_group_key(item);
}

/* ---- Group sorting ------------------------------------------------------------------------------------------- */

typedef enum item_sort_kind
{
	SORT_KIND_RANDOM = 0,
	SORT_KIND_RELATED,
	SORT_KIND_SIZE_DESC,
	SORT_KIND_SIZE_ASC,
	SORT_KIND_MODIFIED,
	SORT_KIND_FILE_CREATED,
	SORT_KIND_CREATED,
	SORT_KIND_NAME_ASC,
	SORT_KIND_NAME_DESC,
	SORT_KIND_PIXEL,
	SORT_KIND_SEQUENCE,
	SORT_KIND_ALBUM,
	SORT_KIND_DUP_GROUP
} item_sort_kind;

typedef struct item_sort_ctx
{
	item_sort_kind kind;
	bool reverse;
} item_sort_ctx;

static int32_t cmp_i64_desc(int64_t a, int64_t b, dd_string na, dd_string nb)
{
	if (a != b)
	{
		return a > b ? -1 : 1;
	}
	return txt_icmp(na, nb);
}

static int32_t cmp_u64_desc(uint64_t a, uint64_t b, dd_string na, dd_string nb)
{
	if (a != b)
	{
		return a > b ? -1 : 1;
	}
	return txt_icmp(na, nb);
}

static void sequence_key_of(const df_item* item, int32_t out_i[3], int64_t* out_t)
{
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* details = df_item_details_of(md);
	out_i[0] = 1;
	out_i[1] = 0;
	out_i[2] = 0;
	*out_t = 0;
	if (md == NULL)
	{
		return;
	}
	if (df_interned_text(details->show).len > 0)
	{
		if (!df_xy16_is_null(details->episode) || md->is_special)
		{
			out_i[0] = 0;
			out_i[1] = (int32_t)details->season;
			out_i[2] = (int32_t)details->episode.x;
			return;
		}
		if (md->kind == DF_MEDIA_KIND_EPISODE)
		{
			out_i[0] = 0;
			out_i[1] = (int32_t)details->season;
			out_i[2] = 0;
			*out_t = df_item_metadata_created(md);
			return;
		}
		return;
	}
	if (!df_xy16_is_null(details->track))
	{
		out_i[0] = 0;
		out_i[1] = (int32_t)details->disk.x;
		out_i[2] = (int32_t)details->track.x;
	}
}

static int32_t cmp_items_core(item_sort_kind kind, const df_item* l, const df_item* r)
{
	switch (kind)
	{
	case SORT_KIND_RANDOM:
		if (l->random != r->random)
		{
			return l->random < r->random ? -1 : 1;
		}
		return 0;

	case SORT_KIND_RELATED:
		/* Distance is not stored on df_item directly; order by natural name as fallback. */
		return txt_natural_cmp(l->name, r->name);

	case SORT_KIND_SIZE_DESC: return cmp_u64_desc(l->size, r->size, l->name, r->name);

	case SORT_KIND_SIZE_ASC:
		if (l->size != r->size)
		{
			return l->size < r->size ? -1 : 1;
		}
		return txt_icmp(l->name, r->name);

	case SORT_KIND_MODIFIED: return cmp_i64_desc(l->modified, r->modified, l->name, r->name);

	case SORT_KIND_FILE_CREATED:
		return cmp_i64_desc(df_item_file_or_metadata_created(l), df_item_file_or_metadata_created(r), l->name, r->name);

	case SORT_KIND_CREATED: return cmp_i64_desc(l->media_created, r->media_created, l->name, r->name);

	case SORT_KIND_NAME_ASC: return txt_natural_cmp(l->name, r->name);

	case SORT_KIND_NAME_DESC: return txt_natural_cmp(r->name, l->name);

	case SORT_KIND_PIXEL:
	{
		const df_item_metadata* lmd = df_item_metadata_of(l);
		const df_item_metadata* rmd = df_item_metadata_of(r);
		const uint64_t ll = lmd != NULL ? calc_mega_pixels(lmd->width, lmd->height) : 0;
		const uint64_t rr = rmd != NULL ? calc_mega_pixels(rmd->width, rmd->height) : 0;
		return cmp_u64_desc(ll, rr, l->name, r->name);
	}

	case SORT_KIND_SEQUENCE:
	{
		int32_t li[3];
		int32_t ri[3];
		int64_t lt = 0;
		int64_t rt = 0;
		sequence_key_of(l, li, &lt);
		sequence_key_of(r, ri, &rt);
		for (int k = 0; k < 3; ++k)
		{
			if (li[k] != ri[k])
			{
				return li[k] < ri[k] ? -1 : 1;
			}
		}
		if (lt != rt)
		{
			return lt < rt ? -1 : 1;
		}
		return txt_natural_cmp(l->name, r->name);
	}

	case SORT_KIND_ALBUM:
	{
		const df_item_metadata* lmd = df_item_metadata_of(l);
		const df_item_details* lmd_details = df_item_details_of(lmd);
		const df_item_metadata* rmd = df_item_metadata_of(r);
		const df_item_details* rmd_details = df_item_details_of(rmd);
		const dd_string la = lmd != NULL ? df_interned_text(lmd_details->album) : df_string_empty();
		const dd_string ra = rmd != NULL ? df_interned_text(rmd_details->album) : df_string_empty();
		if ((la.len == 0) != (ra.len == 0))
		{
			return ra.len == 0 ? -1 : 1;
		}
		const dd_string l_artist = lmd == NULL ? df_string_empty()
		                                       : (df_interned_text(lmd_details->album_artist).len > 0
		                                              ? df_interned_text(lmd_details->album_artist)
		                                              : df_interned_text(lmd_details->artist));
		const dd_string r_artist = rmd == NULL ? df_string_empty()
		                                       : (df_interned_text(rmd_details->album_artist).len > 0
		                                              ? df_interned_text(rmd_details->album_artist)
		                                              : df_interned_text(rmd_details->artist));
		const int32_t ca = txt_icmp(l_artist, r_artist);
		if (ca != 0)
		{
			return ca;
		}
		const int32_t cb = txt_icmp(la, ra);
		if (cb != 0)
		{
			return cb;
		}
		const int32_t ld = lmd != NULL ? (int32_t)lmd_details->disk.x : 0;
		const int32_t rd = rmd != NULL ? (int32_t)rmd_details->disk.x : 0;
		if (ld != rd)
		{
			return ld < rd ? -1 : 1;
		}
		const int32_t ltk = lmd != NULL ? (int32_t)lmd_details->track.x : 0;
		const int32_t rtk = rmd != NULL ? (int32_t)rmd_details->track.x : 0;
		if (ltk != rtk)
		{
			return ltk < rtk ? -1 : 1;
		}
		return txt_natural_cmp(l->name, r->name);
	}

	case SORT_KIND_DUP_GROUP:
	{
		const uint32_t lg = l->file != NULL ? l->file->duplicates.group : 0;
		const uint32_t rg = r->file != NULL ? r->file->duplicates.group : 0;
		if (lg != rg)
		{
			return lg < rg ? -1 : 1;
		}
		return txt_icmp(l->name, r->name);
	}
	}

	return 0;
}

static int32_t cmp_items_cb(void* ctx_ptr, const void* a_ptr, const void* b_ptr)
{
	const item_sort_ctx* ctx = (const item_sort_ctx*)ctx_ptr;
	const df_item* l = (const df_item*)a_ptr;
	const df_item* r = (const df_item*)b_ptr;
	return ctx->reverse ? cmp_items_core(ctx->kind, r, l) : cmp_items_core(ctx->kind, l, r);
}

typedef struct detail_sort_ctx
{
	df_detail_column column;
	bool ascending;
	bool created_is_file;
} detail_sort_ctx;

static int32_t cmp_detail_i64(bool has_a, int64_t a, bool has_b, int64_t b, bool ascending)
{
	if (has_a != has_b)
	{
		return has_a ? -1 : 1;
	}
	if (!has_a || a == b)
	{
		return 0;
	}
	const int32_t c = a < b ? -1 : 1;
	return ascending ? c : -c;
}

static int32_t cmp_detail_str(dd_string a, dd_string b, bool ascending)
{
	const bool has_a = a.len > 0;
	const bool has_b = b.len > 0;
	if (has_a != has_b)
	{
		return has_a ? -1 : 1;
	}
	if (!has_a)
	{
		return 0;
	}
	const int32_t c = txt_natural_cmp(a, b);
	return ascending ? c : -c;
}

/* Orders an album's tracks disc by disc. */
static int64_t disc_and_track(const df_item_display_info* info)
{
	return (int64_t)df_max_i32(info->disk, 0) * INT32_MAX + info->track;
}

static int32_t cmp_detail_cb(void* ctx_ptr, const void* a_ptr, const void* b_ptr)
{
	const detail_sort_ctx* ctx = (const detail_sort_ctx*)ctx_ptr;
	const df_item* l = (const df_item*)a_ptr;
	const df_item* r = (const df_item*)b_ptr;
	const df_item_display_info la = df_item_populate_info(l);
	const df_item_display_info rb = df_item_populate_info(r);
	int32_t c = 0;

	switch (ctx->column)
	{
	case DF_DETAIL_COLUMN_TRACK:
		c = cmp_detail_i64(la.track > 0, disc_and_track(&la), rb.track > 0, disc_and_track(&rb), ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_EPISODE: c = cmp_detail_str(la.episode, rb.episode, ctx->ascending); break;
	case DF_DETAIL_COLUMN_YEAR: c = cmp_detail_i64(la.year > 0, la.year, rb.year > 0, rb.year, ctx->ascending); break;
	case DF_DETAIL_COLUMN_TITLE: c = cmp_detail_str(la.name, rb.name, ctx->ascending); break;
	case DF_DETAIL_COLUMN_FLAG:
	{
		const bool la_has = la.rating < 0 || la.label.len > 0;
		const bool rb_has = rb.rating < 0 || rb.label.len > 0;
		if (la_has != rb_has)
		{
			c = la_has ? -1 : 1;
		}
		else if (la_has)
		{
			if ((la.rating < 0) != (rb.rating < 0))
			{
				c = la.rating < 0 ? (ctx->ascending ? -1 : 1) : (ctx->ascending ? 1 : -1);
			}
			else if (la.rating >= 0 && rb.rating >= 0)
			{
				c = cmp_detail_str(la.label, rb.label, ctx->ascending);
			}
		}
		break;
	}
	case DF_DETAIL_COLUMN_PRESENCE:
		c = cmp_detail_i64(df_can_show_duplicates(&la), la.duplicates, df_can_show_duplicates(&rb), rb.duplicates,
		                   ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_SIDECARS:
		c = cmp_detail_i64(la.sidecars > 0, la.sidecars, rb.sidecars > 0, rb.sidecars, ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_ITEMS:
		c = cmp_detail_i64(la.items > 0, la.items, rb.items > 0, rb.items, ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_DURATION:
		c = cmp_detail_i64(la.duration > 0, la.duration, rb.duration > 0, rb.duration, ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_FILE_SIZE:
		c = cmp_detail_i64(la.size > 0, (int64_t)la.size, rb.size > 0, (int64_t)rb.size, ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_BITRATE: c = cmp_detail_str(la.bitrate, rb.bitrate, ctx->ascending); break;
	case DF_DETAIL_COLUMN_INFO:
		c = cmp_detail_str(df_text_of(dd_view_u8_make((const uint8_t*)la.info, sizeof(la.info))),
		                   df_text_of(dd_view_u8_make((const uint8_t*)rb.info, sizeof(rb.info))), ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_DIMENSIONS:
	{
		const int64_t ld = (int64_t)la.dimensions.width * (int64_t)la.dimensions.height;
		const int64_t rd = (int64_t)rb.dimensions.width * (int64_t)rb.dimensions.height;
		c = cmp_detail_i64(ld > 0, ld, rd > 0, rd, ctx->ascending);
		break;
	}
	case DF_DETAIL_COLUMN_PIXEL_FORMAT: c = cmp_detail_str(la.pixel_format, rb.pixel_format, ctx->ascending); break;
	case DF_DETAIL_COLUMN_AUDIO_SAMPLE_RATE:
		c = cmp_detail_i64(la.audio_sample_rate > 0, (int64_t)la.audio_sample_rate, rb.audio_sample_rate > 0,
		                   (int64_t)rb.audio_sample_rate, ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_CREATED:
	{
		const int64_t ld = ctx->created_is_file ? la.file_created : la.created;
		const int64_t rd = ctx->created_is_file ? rb.file_created : rb.created;
		c = cmp_detail_i64(df_date_is_valid(ld), ld, df_date_is_valid(rd), rd, ctx->ascending);
		break;
	}
	case DF_DETAIL_COLUMN_MODIFIED:
		c = cmp_detail_i64(df_date_is_valid(la.modified), la.modified, df_date_is_valid(rb.modified), rb.modified,
		                   ctx->ascending);
		break;
	case DF_DETAIL_COLUMN_ICON: break;
	}

	if (c != 0)
	{
		return c;
	}
	return txt_natural_cmp(l->name, r->name);
}

static item_sort_kind choose_sort_kind(df_group_by group_mode, df_sort_by sort_order, bool group_by_dups)
{
	if (group_mode == DF_GROUP_BY_SHUFFLE)
	{
		return SORT_KIND_RANDOM;
	}
	if (group_mode == DF_GROUP_BY_RELATED)
	{
		return SORT_KIND_RELATED;
	}
	switch (sort_order)
	{
	case DF_SORT_BY_SIZE: return df_setting()->sort_sizes_ascending ? SORT_KIND_SIZE_ASC : SORT_KIND_SIZE_DESC;
	case DF_SORT_BY_DATE_MODIFIED: return SORT_KIND_MODIFIED;
	case DF_SORT_BY_DATE_CREATED: return SORT_KIND_FILE_CREATED;
	case DF_SORT_BY_DATE_ORIGINAL: return SORT_KIND_CREATED;
	case DF_SORT_BY_NAME: return df_setting()->sort_names_descending ? SORT_KIND_NAME_DESC : SORT_KIND_NAME_ASC;
	case DF_SORT_BY_DEF: break;
	}

	switch (group_mode)
	{
	case DF_GROUP_BY_SIZE: return df_setting()->sort_sizes_ascending ? SORT_KIND_SIZE_ASC : SORT_KIND_SIZE_DESC;
	case DF_GROUP_BY_DATE_MODIFIED: return SORT_KIND_MODIFIED;
	case DF_GROUP_BY_DATE_CREATED: return SORT_KIND_FILE_CREATED;
	case DF_GROUP_BY_DATE_ORIGINAL: return SORT_KIND_CREATED;
	case DF_GROUP_BY_RESOLUTION: return SORT_KIND_PIXEL;
	case DF_GROUP_BY_ALBUM_SHOW: return SORT_KIND_SEQUENCE;
	case DF_GROUP_BY_YEAR:
	case DF_GROUP_BY_ARTIST:
	case DF_GROUP_BY_GENRE: return SORT_KIND_ALBUM;
	case DF_GROUP_BY_FILE_TYPE:
	case DF_GROUP_BY_SHUFFLE:
	case DF_GROUP_BY_EXTENSION:
	case DF_GROUP_BY_LOCATION:
	case DF_GROUP_BY_RATING_LABEL:
	case DF_GROUP_BY_CAMERA:
	case DF_GROUP_BY_PRESENCE:
	case DF_GROUP_BY_FOLDER:
	case DF_GROUP_BY_ASPECT_RATIO:
	case DF_GROUP_BY_RELATED: break;
	}
	return group_by_dups ? SORT_KIND_DUP_GROUP : SORT_KIND_NAME_ASC;
}

dd_status df_item_group_sort(df_listing* listing, size_t group_index, df_group_by group_mode, df_sort_by sort_order,
                             bool group_by_dups, bool has_related, const df_detail_group_choice* choice)
{
	LD_CHECK(df_is_ui_thread());
	LD_CHECK(listing != NULL && group_index < listing->groups.count);
	df_item_group* group = (df_item_group*)df_array_at(&listing->groups, group_index);
	LD_CHECK((size_t)group->first + (size_t)group->count <= listing->order.count);

	dd_status st = DD_OK;
	if (group->count > 1)
	{
		uint32_t* run = (uint32_t*)listing->order.p + group->first;
		const dd_slice_u32 order_slice = dd_slice_u32_make(run, group->count);
		const dd_view_u8 items_bytes = df_array_bytes(&listing->items);

		if (group->display == DF_ITEM_GROUP_DISPLAY_DETAIL && choice != NULL && choice->sort_column >= 0 &&
		    choice->sort_column < DF_DETAIL_COLUMN_COUNT)
		{
			detail_sort_ctx dctx;
			dctx.column = (df_detail_column)choice->sort_column;
			dctx.ascending = choice->ascending;
			dctx.created_is_file = (group_mode == DF_GROUP_BY_DATE_CREATED);
			st = df_sort_indexes(order_slice, items_bytes, sizeof(df_item), cmp_detail_cb, &dctx);
		}
		else
		{
			const bool sorts_by_date = group_mode != DF_GROUP_BY_RELATED &&
			                           (sort_order == DF_SORT_BY_DATE_CREATED ||
			                            sort_order == DF_SORT_BY_DATE_MODIFIED ||
			                            sort_order == DF_SORT_BY_DATE_ORIGINAL ||
			                            (sort_order == DF_SORT_BY_DEF && df_is_date_group_order(group_mode)));

			item_sort_ctx sctx;
			sctx.kind = choose_sort_kind(group_mode, sort_order, group_by_dups);
			sctx.reverse = !df_setting()->sort_dates_descending && sorts_by_date;
			st = df_sort_indexes(order_slice, items_bytes, sizeof(df_item), cmp_items_cb, &sctx);
		}
	}

	uint32_t last_dup_group = 0;
	bool alt_background = false;
	const bool stripe_rows = !group_by_dups && group->display == DF_ITEM_GROUP_DISPLAY_DETAIL;

	for (uint32_t n = 0; n < group->count; ++n)
	{
		df_item* item = df_listing_at_order(listing, (size_t)group->first + (size_t)n);
		if (item == NULL)
		{
			continue;
		}
		const uint32_t dup_group = item->file != NULL ? item->file->duplicates.group : 0;
		if (group_by_dups && last_dup_group != dup_group)
		{
			alt_background = !alt_background;
		}
		if (alt_background)
		{
			item->flags |= DF_ITEM_ALT_BACKGROUND;
		}
		else
		{
			item->flags &= ~(uint32_t)DF_ITEM_ALT_BACKGROUND;
		}
		if (stripe_rows)
		{
			alt_background = !alt_background;
		}
		last_dup_group = dup_group;
	}

	group->show_folder = group_by_dups || has_related;
	return st;
}

void df_item_group_update_scroll_info(df_item_group* group, const df_listing* listing, df_group_by order)
{
	LD_CHECK(group != NULL);
	group->scroll_text = df_string_empty();
	group->icon = DF_ICON_NONE;

	if (group->key.type == DF_GROUP_KEY_GROUPED_VALUE)
	{
		switch (order)
		{
		case DF_GROUP_BY_SHUFFLE: group->icon = DF_ICON_SHUFFLE; break;
		case DF_GROUP_BY_SIZE:
			if (group->count > 0 && listing != NULL)
			{
				uint64_t total = 0;
				for (uint32_t n = 0; n < group->count; ++n)
				{
					const df_item* item = df_listing_at_order(listing, (size_t)group->first + (size_t)n);
					if (item != NULL)
					{
						total += item->size;
					}
				}
				group->scroll_text = df_format_magnitude(total / group->count);
			}
			break;
		case DF_GROUP_BY_EXTENSION:
		{
			uint8_t upper_buf[DF_SHORT_TEXT_CAP];
			size_t upper_len = 0;
			if (txt_upper_string(group->key.text1, dd_slice_of(upper_buf, sizeof upper_buf), &upper_len) == DD_OK)
			{
				group->scroll_text = df_intern(dd_string_make(upper_buf, upper_len));
			}
			else
			{
				group->scroll_text = group->key.text1;
			}
			break;
		}
		case DF_GROUP_BY_LOCATION: group->scroll_text = df_normalize_county_abbreviation(group->key.text1); break;
		case DF_GROUP_BY_RATING_LABEL:
			if (group->key.order1 == DF_RATING_REJECT_NUM)
			{
				group->icon = DF_ICON_DEL;
			}
			else if (group->key.order1 != 0)
			{
				const int32_t rating = DF_RATING_BASE_NUM - group->key.order1;
				if (rating != 0)
				{
					uint8_t num_buf[TXT_NUMBER_INTEGER_TEXT_MAX];
					group->scroll_text = df_intern(format_i32_buf(rating, dd_slice_of(num_buf, sizeof num_buf)));
				}
			}
			break;
		case DF_GROUP_BY_DATE_CREATED:
		case DF_GROUP_BY_DATE_MODIFIED:
		case DF_GROUP_BY_DATE_ORIGINAL:
			if (group->key.order1 == 0)
			{
				group->icon = DF_ICON_TODAY;
			}
			else if (group->key.order1 == 1)
			{
				group->icon = DF_ICON_YESTERDAY;
			}
			else
			{
				uint8_t num_buf[TXT_NUMBER_INTEGER_TEXT_MAX];
				group->scroll_text = df_intern(
					format_i32_buf(3000 - group->key.order1, dd_slice_of(num_buf, sizeof num_buf)));
			}
			break;
		case DF_GROUP_BY_RESOLUTION: group->scroll_text = group->key.text2; break;
		case DF_GROUP_BY_ASPECT_RATIO:
		case DF_GROUP_BY_CAMERA:
		case DF_GROUP_BY_ALBUM_SHOW:
		case DF_GROUP_BY_ARTIST:
		case DF_GROUP_BY_GENRE: group->scroll_text = group->key.text1; break;
		case DF_GROUP_BY_YEAR:
		{
			uint8_t num_buf[TXT_NUMBER_INTEGER_TEXT_MAX];
			const int32_t yr = group->key.order1 < 0 ? -group->key.order1 : group->key.order1;
			group->scroll_text = df_intern(format_i32_buf(yr, dd_slice_of(num_buf, sizeof num_buf)));
			break;
		}
		case DF_GROUP_BY_RELATED:
		case DF_GROUP_BY_PRESENCE: group->icon = group->key.icon; break;
		case DF_GROUP_BY_FILE_TYPE:
			group->icon = group->key.group != NULL ? group->key.group->icon : DF_ICON_DOCUMENT;
			break;
		case DF_GROUP_BY_FOLDER: group->icon = DF_ICON_FOLDER; break;
		}
	}
	else if (group->key.type == DF_GROUP_KEY_OTHER)
	{
		group->icon = DF_ICON_DOCUMENT;
	}
	else if ((group->key.type == DF_GROUP_KEY_PHOTO || group->key.type == DF_GROUP_KEY_VIDEO ||
	          group->key.type == DF_GROUP_KEY_AUDIO) &&
	         group->key.group != NULL)
	{
		group->icon = group->key.group->icon;
	}
	else if (group->key.type == DF_GROUP_KEY_FOLDER)
	{
		group->icon = DF_ICON_FOLDER;
	}
	else if (group->key.type == DF_GROUP_KEY_ARCHIVE)
	{
		group->icon = DF_ICON_ARCHIVE;
	}
	else if (group->key.type == DF_GROUP_KEY_RETRO)
	{
		group->icon = DF_ICON_RETRO;
	}
}

/* ---- Copies elsewhere ---------------------------------------------------------------------------------------- */

df_copies_elsewhere df_count_copies_elsewhere(const df_item_set* items)
{
	typedef struct copy_set_counts
	{
		uint32_t members;
		uint32_t size;
	} copy_set_counts;

	df_array counts;
	df_array_init(&counts, sizeof(copy_set_counts));
	df_hash by_group;
	df_hash_init(&by_group);

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		if (item->file == NULL)
		{
			continue;
		}
		const df_duplicate_info dups = item->file->duplicates;
		if (dups.group == 0 || dups.count < 2)
		{
			continue;
		}

		uint64_t idx = 0;
		if (df_hash_get(&by_group, (uint64_t)dups.group, &idx))
		{
			copy_set_counts* c = (copy_set_counts*)df_array_at(&counts, (size_t)idx);
			c->members += 1;
			c->size = dups.count;
		}
		else
		{
			const size_t new_idx = counts.count;
			copy_set_counts* c = (copy_set_counts*)df_array_push(&counts);
			if (c != NULL && df_hash_put(&by_group, (uint64_t)dups.group, (uint64_t)new_idx) == DD_OK)
			{
				c->members = 1;
				c->size = dups.count;
			}
		}
	}

	df_copies_elsewhere result = {0, 0};
	for (size_t i = 0; i < counts.count; ++i)
	{
		const copy_set_counts* c = (const copy_set_counts*)df_array_at(&counts, i);
		if (c->size <= c->members)
		{
			continue;
		}
		result.here += c->members;
		result.total += c->size;
	}

	df_hash_free(&by_group);
	df_array_free(&counts);
	return result;
}

df_search df_copies_elsewhere_search(dd_string folder)
{
	df_search s;
	df_search_init(&s);
	const df_search_term term = df_search_term_make_text_type(DF_SEARCH_TERM_DUPLICATE, folder,
	                                                          df_search_term_modifier_make(true));
	(void)df_search_add_term(&s, &term);
	return s;
}

/* ---- Presence and summary text formatting -------------------------------------------------------------------- */

dd_string df_item_presence_text(df_item_presence v, bool long_text)
{
	switch (v)
	{
	case DF_ITEM_PRESENCE_THIS_IN: return df_tt(long_text ? DF_T_PRESENCE_THIS_IN_LONG : DF_T_PRESENCE_THIS_IN);
	case DF_ITEM_PRESENCE_SIMILAR_IN:
		return df_tt(long_text ? DF_T_PRESENCE_SIMILAR_IN_LONG : DF_T_PRESENCE_SIMILAR_IN);
	case DF_ITEM_PRESENCE_NOT_IN: return df_tt(long_text ? DF_T_PRESENCE_NOT_IN_LONG : DF_T_PRESENCE_NOT_IN);
	case DF_ITEM_PRESENCE_NEWER_IN: return df_tt(long_text ? DF_T_PRESENCE_NEWER_IN_LONG : DF_T_PRESENCE_NEWER_IN);
	case DF_ITEM_PRESENCE_OLDER_IN: return df_tt(long_text ? DF_T_PRESENCE_OLDER_IN_LONG : DF_T_PRESENCE_OLDER_IN);
	case DF_ITEM_PRESENCE_UNKNOWN: return df_tt(DF_T_PRESENCE_LOADING);
	}
	return df_tt(DF_T_PRESENCE_LOADING);
}

dd_string df_format_items_totals(const df_file_group_histogram* summary, bool is_init_complete, dd_slice_u8 out)
{
	LD_CHECK(summary != NULL);
	const df_count_and_size total_items = df_file_group_histogram_total_items(summary);
	if (total_items.count > 0)
	{
		const df_fmt_arg args[2] = {df_arg_count((int64_t)total_items.count), df_arg_size(total_items.size)};
		return df_format(df_cs("{}|{}"), (df_fmt_args){args, 2}, out);
	}

	const df_count_and_size total_folders = df_file_group_histogram_total_folders(summary);
	if (total_folders.count > 0)
	{
		const df_fmt_arg args[2] = {df_arg_count((int64_t)total_folders.count), df_arg_text(df_tt(DF_T_FOLDERS))};
		return df_format(df_cs("{} {}"), (df_fmt_args){args, 2}, out);
	}

	return df_text_copy(out, df_tt(is_init_complete ? DF_T_EMPTY : DF_T_LOADING));
}

dd_string df_format_items_summary(df_group_by grouping, df_sort_by order, const df_file_group_histogram* summary,
                                  bool is_init_complete, dd_slice_u8 out)
{
	LD_CHECK(summary != NULL);
	dd_string group_text = df_string_empty();
	dd_string sort_text = df_string_empty();

	switch (grouping)
	{
	case DF_GROUP_BY_PRESENCE: group_text = df_tt(DF_T_SORT_BY_PRESENCE); break;
	case DF_GROUP_BY_FILE_TYPE: group_text = df_tt(DF_T_SORT_BY_FILE_TYPE); break;
	case DF_GROUP_BY_SHUFFLE: group_text = df_tt(DF_T_SORT_BY_SHUFFLE); break;
	case DF_GROUP_BY_SIZE: group_text = df_tt(DF_T_SORT_BY_SIZE); break;
	case DF_GROUP_BY_EXTENSION: group_text = df_tt(DF_T_SORT_BY_EXTENSION); break;
	case DF_GROUP_BY_LOCATION: group_text = df_tt(DF_T_SORT_BY_LOCATION); break;
	case DF_GROUP_BY_RATING_LABEL: group_text = df_tt(DF_T_SORT_BY_RATING_LABEL); break;
	case DF_GROUP_BY_DATE_CREATED: group_text = df_tt(DF_T_PROP_NAME_CREATED); break;
	case DF_GROUP_BY_DATE_ORIGINAL: group_text = df_tt(DF_T_PROP_NAME_ORIGINAL); break;
	case DF_GROUP_BY_DATE_MODIFIED: group_text = df_tt(DF_T_PROP_NAME_MODIFIED); break;
	case DF_GROUP_BY_CAMERA: group_text = df_tt(DF_T_PROP_NAME_CAMERA); break;
	case DF_GROUP_BY_ALBUM_SHOW: group_text = df_tt(DF_T_SORT_BY_ALBUM_SHOW); break;
	case DF_GROUP_BY_YEAR: group_text = df_tt(DF_T_PROP_NAME_YEAR); break;
	case DF_GROUP_BY_ARTIST: group_text = df_tt(DF_T_PROP_NAME_ARTIST); break;
	case DF_GROUP_BY_GENRE: group_text = df_tt(DF_T_PROP_NAME_GENRE); break;
	case DF_GROUP_BY_RESOLUTION: group_text = df_tt(DF_T_SORT_BY_RESOLUTION); break;
	case DF_GROUP_BY_ASPECT_RATIO: group_text = df_tt(DF_T_SORT_BY_ASPECT_RATIO); break;
	case DF_GROUP_BY_FOLDER: group_text = df_tt(DF_T_FOLDER_TITLE); break;
	case DF_GROUP_BY_RELATED: group_text = df_tt(DF_T_COMMAND_RELATED); break;
	}

	switch (order)
	{
	case DF_SORT_BY_DEF: sort_text = df_tt(DF_T_SORT_BY_DEF); break;
	case DF_SORT_BY_NAME: sort_text = df_tt(DF_T_SORT_BY_NAME); break;
	case DF_SORT_BY_SIZE: sort_text = df_tt(DF_T_SORT_BY_SIZE); break;
	case DF_SORT_BY_DATE_CREATED: sort_text = df_tt(DF_T_PROP_NAME_CREATED); break;
	case DF_SORT_BY_DATE_ORIGINAL: sort_text = df_tt(DF_T_PROP_NAME_ORIGINAL); break;
	case DF_SORT_BY_DATE_MODIFIED: sort_text = df_tt(DF_T_PROP_NAME_MODIFIED); break;
	}

	const df_count_and_size total_items = df_file_group_histogram_total_items(summary);
	const bool has_content = total_items.count > 0 || df_file_group_histogram_total_folders(summary).count > 0;
	if (!has_content)
	{
		return df_text_copy(out, df_tt(is_init_complete ? DF_T_EMPTY : DF_T_LOADING));
	}

	if (dd_string_eq(group_text, sort_text) || grouping == DF_GROUP_BY_SHUFFLE || sort_text.len == 0 ||
	    order == DF_SORT_BY_DEF)
	{
		return df_format1(df_tt(DF_T_GROUPED_BY_FMT), group_text, out);
	}

	return df_format2(df_tt(DF_T_GROUPED_AND_SORTED_FMT), group_text, sort_text, out);
}

dd_string df_format_selection_summary(const df_item_set* selected, dd_slice_u8 out)
{
	if (selected == NULL || df_item_set_is_empty(selected))
	{
		if (out.p != NULL && out.len > 0)
		{
			out.p[0] = 0;
		}
		return df_string_empty();
	}

	const df_file_group_histogram summary = df_item_set_summary(selected);
	const df_count_and_size files = df_file_group_histogram_total_items(&summary);
	const df_count_and_size folders = df_file_group_histogram_total_folders(&summary);

	char count_buf[DF_LINE_CAP];
	const dd_string count_str = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)(files.count + folders.count), 0,
	                                             dd_slice_of(count_buf, sizeof count_buf));
	if (files.size == 0)
	{
		return df_text_copy(out, count_str);
	}

	const df_fmt_arg args[2] = {df_arg_text(count_str), df_arg_size(files.size)};
	return df_format(df_cs("{} \xC2\xB7 {}"), (df_fmt_args){args, 2}, out);
}

/* ---- Item rename --------------------------------------------------------------------------------------------- */

static void move_file_op(dd_string source, dd_string destination, df_file_op_result* res)
{
	memset(res, 0, sizeof *res);
	dd_error err = {0};
	const dd_status st = sys_path_rename(source, destination, &err);
	if (st == DD_OK)
	{
		res->code = DF_FILE_OP_OK;
		if (g_items_state.after_move_for_test != NULL)
		{
			g_items_state.after_move_for_test(source, destination);
		}
	}
	else
	{
		res->code = DF_FILE_OP_FAILED;
		df_text_copy(dd_slice_of(res->error_message, sizeof(res->error_message)), df_cs(err.text));
	}
}

static void rename_recovery_failed(dd_string expected_path, dd_string surviving_path, df_file_op_result* result)
{
	result->code = DF_FILE_OP_FAILED;
	char msg[DF_MESSAGE_CAP];
	char err_copy[DF_LINE_CAP];
	df_text_copy(dd_slice_of(err_copy, sizeof err_copy),
	             df_text_of(dd_view_u8_make((const uint8_t*)result->error_message, sizeof(result->error_message))));
	const int n = snprintf(msg, sizeof msg, "Could not restore %.*s; surviving path is %.*s. %s",
	                       (int)expected_path.len, (const char*)expected_path.p, (int)surviving_path.len,
	                       (const char*)surviving_path.p, err_copy);
	if (n > 0)
	{
		df_text_copy(dd_slice_of(result->error_message, sizeof(result->error_message)), df_cs(msg));
		const dd_string err_str = df_text_of(
			dd_view_u8_make((const uint8_t*)result->error_message, sizeof(result->error_message)));
		df_log(df_cs("rename_recovery_failed"), err_str);
		if (g_items_state.rename_recovery_report_for_test != NULL)
		{
			g_items_state.rename_recovery_report_for_test(err_str);
		}
	}
}

static void rename_single_file(dd_string source, dd_string destination, df_file_op_result* result,
                               df_file_op_result* rollback)
{
	if (!df_text_ieq(source, destination) || dd_string_eq(source, destination))
	{
		move_file_op(source, destination, result);
		return;
	}

	uint8_t temp_buf[DF_PATH_CAP];
	dd_string temporary = df_string_empty();
	sys_file temp_file = {0};
	dd_error err = {0};
	const dd_status tmp_st = sys_temp_file_beside(source, sys_path_extension(source),
	                                              dd_slice_of(temp_buf, sizeof temp_buf), &temporary, &temp_file, &err);
	if (tmp_st != DD_OK)
	{
		memset(result, 0, sizeof *result);
		result->code = DF_FILE_OP_FAILED;
		df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message), df_cs(err.text));
		return;
	}
	(void)sys_file_close(&temp_file);
	(void)sys_path_delete(temporary, NULL);

	move_file_op(source, temporary, result);
	if (df_file_op_result_success(result))
	{
		move_file_op(temporary, destination, result);
		if (df_file_op_result_failed(result))
		{
			move_file_op(temporary, source, rollback);
			if (df_file_op_result_failed(rollback))
			{
				rename_recovery_failed(source, temporary, rollback);
				*result = *rollback;
			}
		}
	}
}

typedef struct moved_sidecar
{
	dd_string source;
	dd_string destination;
	uint8_t src[DF_PATH_CAP];
	uint8_t dst[DF_PATH_CAP];
} moved_sidecar;

typedef struct rename_workspace
{
	uint8_t src[DF_PATH_CAP];
	uint8_t dst[DF_PATH_CAP];
	df_file_op_result rollback;
	df_file_op_result temporary_rollback;
} rename_workspace;

static bool rollback_renamed_sidecars(const df_array* moved, size_t count, df_file_op_result* result,
                                      rename_workspace* work)
{
	bool rollback_failed = false;
	for (size_t k = count; k > 0; --k)
	{
		const moved_sidecar* prev = (const moved_sidecar*)df_array_at(moved, k - 1);
		rename_single_file(prev->destination, prev->source, &work->rollback, &work->temporary_rollback);
		if (df_file_op_result_failed(&work->rollback))
		{
			rename_recovery_failed(prev->source, prev->destination, &work->rollback);
			if (!rollback_failed)
			{
				*result = work->rollback;
				rollback_failed = true;
			}
		}
	}
	return rollback_failed;
}

static void rename_item(df_item* item, df_index_state* index, dd_string new_name, df_file_op_result* result,
                        rename_workspace* work)
{
	memset(result, 0, sizeof *result);

	if (item->folder == NULL)
	{
		result->code = DF_FILE_OP_FAILED;
		return;
	}

	const dd_string path_src = df_item_path(item, dd_slice_of(work->src, sizeof work->src));
	if (df_item_is_folder(item))
	{
		const dd_string parent = parent_folder_view(path_src);
		const dd_string path_dst = combine_folder_and_file(parent, new_name, dd_slice_of(work->dst, sizeof work->dst));

		if (dd_string_eq(path_src, path_dst))
		{
			result->code = DF_FILE_OP_OK;
			return;
		}
		if (!sys_name_is_valid(new_name) || path_dst.len == 0)
		{
			result->code = DF_FILE_OP_FAILED;
			df_format_invalid_name_message(new_name, dd_slice_of(result->error_message, sizeof(result->error_message)));
			return;
		}

		move_file_op(path_src, path_dst, result);
		if (df_file_op_result_success(result))
		{
			item->name = df_intern(new_name);
			item->key = df_item_key(path_dst);
			if (index != NULL)
			{
				const df_folder_move mv = {path_src, df_intern(path_dst)};
				df_index_state_paths_moved_folders(index, (df_folder_move_view){&mv, 1});
			}
		}
		return;
	}

	const dd_string ext = df_item_extension(item);

	uint8_t new_filename_buf[DF_NAME_CAP];
	size_t fn_len = 0;
	if (!dd_add_size(new_name.len, ext.len, &fn_len) || fn_len + 1 > sizeof(new_filename_buf))
	{
		result->code = DF_FILE_OP_FAILED;
		df_format_invalid_name_message(new_name, dd_slice_of(result->error_message, sizeof(result->error_message)));
		return;
	}
	memcpy(new_filename_buf, new_name.p, new_name.len);
	if (ext.len != 0) memcpy(new_filename_buf + new_name.len, ext.p, ext.len);
	new_filename_buf[fn_len] = 0;
	const dd_string new_filename = dd_string_make(new_filename_buf, fn_len);

	const dd_string path_dst = combine_folder_and_file(item->folder->path, new_filename,
	                                                   dd_slice_of(work->dst, sizeof work->dst));

	if (!sys_name_is_valid(new_filename) || path_src.len == 0 || path_dst.len == 0)
	{
		result->code = DF_FILE_OP_FAILED;
		df_format_invalid_name_message(new_name, dd_slice_of(result->error_message, sizeof(result->error_message)));
		return;
	}
	if (dd_string_eq(path_src, path_dst))
	{
		result->code = DF_FILE_OP_OK;
		return;
	}

	df_array moved;
	df_array_init(&moved, sizeof(moved_sidecar));

	const dd_string sc = df_item_sidecars(item);
	if (sc.len > 0)
	{
		dd_string sc_parts[DF_FILE_GROUP_MAX_SIDECARS];
		size_t sc_count = 0;
		dd_status st = split_file_sidecars(sc, (dd_slice_string){sc_parts, DF_FILE_GROUP_MAX_SIDECARS}, &sc_count);
		if (st == DD_OK && sc_count != 0)
		{
			st = df_array_reserve(&moved, sc_count);
		}
		if (st != DD_OK)
		{
			result->code = DF_FILE_OP_FAILED;
			(void)df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message), dd_status_name(st));
			return;
		}
		for (size_t i = 0; i < sc_count; ++i)
		{
			moved_sidecar* ms = (moved_sidecar*)df_array_push(&moved);
			LD_CHECK(ms != NULL);
			ms->source = combine_folder_and_file(item->folder->path, sc_parts[i], dd_slice_of(ms->src, sizeof ms->src));
			if (ms->source.len != 0)
			{
				ms->destination = df_moved_sidecar_path(path_src, path_dst, ms->source,
				                                        dd_slice_of(ms->dst, sizeof ms->dst));
			}
			if (ms->source.len == 0 || ms->destination.len == 0 || ms->destination.len == sizeof ms->dst)
			{
				df_array_free(&moved);
				result->code = DF_FILE_OP_FAILED;
				df_format_invalid_name_message(sc_parts[i],
				                               dd_slice_of(result->error_message, sizeof result->error_message));
				return;
			}
		}
		for (size_t i = 0; i < sc_count; ++i)
		{
			const moved_sidecar* ms = (const moved_sidecar*)df_array_at(&moved, i);
			rename_single_file(ms->source, ms->destination, result, &work->temporary_rollback);
			if (df_file_op_result_failed(result))
			{
				const bool rollback_failed = rollback_renamed_sidecars(&moved, i, result, work);
				df_array_free(&moved);
				if (rollback_failed && index != NULL)
				{
					const dd_string folder = item->folder->path;
					df_index_state_queue_scan_folders(index, (dd_view_string){&folder, 1});
				}
				return;
			}
		}
	}

	rename_single_file(path_src, path_dst, result, &work->temporary_rollback);
	if (df_file_op_result_success(result))
	{
		item->name = df_intern(new_filename);
		item->key = df_item_key(path_dst);
		if (index != NULL)
		{
			const df_folder_move mv = {df_intern(path_src), df_intern(path_dst)};
			df_index_state_paths_moved_files(index, (df_folder_move_view){&mv, 1});
		}
	}
	else if (rollback_renamed_sidecars(&moved, moved.count, result, work) && index != NULL)
	{
		const dd_string folder = item->folder->path;
		df_index_state_queue_scan_folders(index, (dd_view_string){&folder, 1});
	}

	df_array_free(&moved);
}

df_file_op_result df_item_rename(df_item* item, struct df_index_state* index, dd_string new_name)
{
	LD_CHECK(df_is_ui_thread());
	LD_CHECK(item != NULL);
	df_file_op_result result = {0};
	const dd_allocator* alloc = df_alloc();
	rename_workspace* const work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		result.code = DF_FILE_OP_FAILED;
		df_text_copy(dd_slice_of(result.error_message, sizeof result.error_message), dd_status_name(DD_NO_MEMORY));
		return result;
	}
	rename_item(item, index, new_name, &result, work);
	dd_free(alloc, work, sizeof *work);
	return result;
}

/* ---- Additional listing, layout, duplicate, test-hook and thumbnail surface functions ------------------------- */

const df_item* df_listing_find_by_name(const df_listing* listing, dd_string name)
{
	if (listing == NULL || name.len == 0)
	{
		return NULL;
	}
	for (size_t i = 0; i < listing->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&listing->items, i);
		if (df_text_ieq(item->name, name))
		{
			return item;
		}
		if (item->folder != NULL && df_text_ieq(sys_path_file_name(item->folder->path), name))
		{
			return item;
		}
	}
	return NULL;
}

static void clear_column_metrics(df_item_row_column_metrics* m)
{
	m->extent = 0;
	m->width = 0;
	m->val_min = (double)INT64_MAX;
	m->val_max = (double)INT64_MIN;
}

void df_item_row_draw_info_clear_for_layout(df_item_row_draw_info* info)
{
	if (info == NULL)
	{
		return;
	}
	clear_column_metrics(&info->title);
	clear_column_metrics(&info->file_size);
	clear_column_metrics(&info->presence);
}

void df_set_rename_recovery_report_for_test(void (*fn)(dd_string message))
{
	g_items_state.rename_recovery_report_for_test = fn;
}

void df_items_set_after_move_for_test(void (*fn)(dd_string source, dd_string destination))
{
	g_items_state.after_move_for_test = fn;
}

void df_item_set_duplicates(df_item* item, df_duplicate_info duplicates)
{
	if (item == NULL)
	{
		return;
	}
	item->duplicates = duplicates;
}

typedef struct rebuild_item_entry
{
	df_group_key key;
	uint32_t item_index;
} rebuild_item_entry;

typedef struct rebuild_collapsed_entry
{
	df_group_key key;
	bool collapsed;
} rebuild_collapsed_entry;

static int32_t cmp_rebuild_entries(void* ctx, const void* a_ptr, const void* b_ptr)
{
	(void)ctx;
	const rebuild_item_entry* a = (const rebuild_item_entry*)a_ptr;
	const rebuild_item_entry* b = (const rebuild_item_entry*)b_ptr;
	const int32_t c = df_group_key_cmp(&a->key, &b->key);
	if (c != 0)
	{
		return c;
	}
	if (a->item_index == b->item_index)
	{
		return 0;
	}
	return a->item_index < b->item_index ? -1 : 1;
}

static bool is_date_group_order(df_group_by order)
{
	return order == DF_GROUP_BY_DATE_CREATED || order == DF_GROUP_BY_DATE_ORIGINAL ||
	       order == DF_GROUP_BY_DATE_MODIFIED;
}

/* Builds into listing (fresh, empty) the records of items, their order and their groups, keeping collapsed the groups
   collapsed in prev. */
static dd_status listing_build(df_listing* listing, const df_listing* prev, const df_item_set* items,
                               df_group_by group_order, df_sort_by sort_order, const df_search* search,
                               const df_array* detail_choices)
{
	df_array prev_collapsed;
	df_array_init(&prev_collapsed, sizeof(rebuild_collapsed_entry));
	for (size_t i = 0; i < prev->groups.count; ++i)
	{
		const df_item_group* g = (const df_item_group*)df_array_at(&prev->groups, i);
		if (g->collapsed)
		{
			rebuild_collapsed_entry* ce = (rebuild_collapsed_entry*)df_array_push(&prev_collapsed);
			if (ce != NULL)
			{
				ce->key = g->key;
				ce->collapsed = true;
			}
		}
	}

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* src = df_item_set_at(items, i);
		if (df_listing_add(listing, src) == NULL)
		{
			df_array_free(&prev_collapsed);
			return DD_NO_MEMORY;
		}
	}

	if (listing->items.count == 0)
	{
		df_array_free(&prev_collapsed);
		return DD_OK;
	}

	df_array entries;
	df_array_init(&entries, sizeof(rebuild_item_entry));
	const uint32_t today = df_local_today_days();
	for (size_t i = 0; i < listing->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&listing->items, i);
		rebuild_item_entry* e = (rebuild_item_entry*)df_array_push(&entries);
		if (e == NULL)
		{
			df_array_free(&entries);
			df_array_free(&prev_collapsed);
			return DD_NO_MEMORY;
		}
		e->key = df_item_group_key(item, group_order, today, NULL, DF_SEARCH_RESULT_NO_MATCH);
		e->item_index = (uint32_t)i;
	}

	/* Unsorted entries would split a group into runs: refused, the build fails rather than repeat groups. */
	const dd_status sorted = df_array_sort(&entries, cmp_rebuild_entries, NULL);
	if (sorted != DD_OK)
	{
		df_array_free(&entries);
		df_array_free(&prev_collapsed);
		return sorted;
	}
	df_array_clear(&listing->order);

	size_t run_start = 0;
	while (run_start < entries.count)
	{
		const rebuild_item_entry* first = (const rebuild_item_entry*)df_array_at(&entries, run_start);
		size_t run_end = run_start + 1;
		while (run_end < entries.count)
		{
			const rebuild_item_entry* cur = (const rebuild_item_entry*)df_array_at(&entries, run_end);
			if (df_group_key_cmp(&first->key, &cur->key) != 0)
			{
				break;
			}
			++run_end;
		}

		df_item_group g;
		memset(&g, 0, sizeof g);
		g.key = first->key;
		g.first = (uint32_t)listing->order.count;
		g.count = (uint32_t)(run_end - run_start);
		g.display = df_settings_is_detail_display(df_setting(), g.key.type) ? DF_ITEM_GROUP_DISPLAY_DETAIL
		                                                                    : DF_ITEM_GROUP_DISPLAY_ICONS;
		g.sort_order = (uint32_t)sort_order;
		g.icon = (uint32_t)g.key.icon;
		g.title = g.key.text1;
		if (g.key.type == DF_GROUP_KEY_GROUPED_VALUE && group_order == DF_GROUP_BY_YEAR && g.title.len == 0)
		{
			uint8_t ybuf[TXT_NUMBER_INTEGER_TEXT_MAX];
			const int32_t yr = g.key.order1 < 0 ? -g.key.order1 : g.key.order1;
			g.title = df_intern(format_i32_buf(yr, dd_slice_of(ybuf, sizeof ybuf)));
		}
		if (g.key.type == DF_GROUP_KEY_GROUPED_NO_VALUE && g.title.len == 0)
		{
			switch (group_order)
			{
			case DF_GROUP_BY_EXTENSION: g.title = df_tt(DF_T_GROUP_TITLE_NO_EXTENSION); break;
			case DF_GROUP_BY_LOCATION: g.title = df_tt(DF_T_GROUP_TITLE_NO_LOCATION); break;
			case DF_GROUP_BY_RATING_LABEL: g.title = df_tt(DF_T_GROUP_TITLE_NO_RATING); break;
			case DF_GROUP_BY_RESOLUTION: g.title = df_tt(DF_T_GROUP_TITLE_NO_RESOLUTION); break;
			case DF_GROUP_BY_ASPECT_RATIO: g.title = df_tt(DF_T_GROUP_TITLE_NO_ASPECT_RATIO); break;
			case DF_GROUP_BY_CAMERA: g.title = df_tt(DF_T_GROUP_TITLE_NO_CAMERA); break;
			case DF_GROUP_BY_ALBUM_SHOW: g.title = df_tt(DF_T_GROUP_TITLE_NO_ALBUM_OR_SHOW); break;
			case DF_GROUP_BY_YEAR:
			case DF_GROUP_BY_ARTIST:
			case DF_GROUP_BY_GENRE: g.title = df_tt(DF_T_GROUP_TITLE_UNSPECIFIED); break;
			case DF_GROUP_BY_FOLDER: g.title = df_tt(DF_T_FOLDER_TITLE); break;
			case DF_GROUP_BY_FILE_TYPE:
			case DF_GROUP_BY_SHUFFLE:
			case DF_GROUP_BY_SIZE:
			case DF_GROUP_BY_DATE_CREATED:
			case DF_GROUP_BY_DATE_MODIFIED:
			case DF_GROUP_BY_PRESENCE:
			case DF_GROUP_BY_RELATED:
			case DF_GROUP_BY_DATE_ORIGINAL:
			default: g.title = df_tt(DF_T_GROUP_TITLE_NO_VALUE); break;
			}
		}
		for (size_t ci = 0; ci < prev_collapsed.count; ++ci)
		{
			const rebuild_collapsed_entry* ce = (const rebuild_collapsed_entry*)df_array_at(&prev_collapsed, ci);
			if (df_group_key_cmp(&ce->key, &g.key) == 0)
			{
				g.collapsed = ce->collapsed;
				break;
			}
		}

		for (size_t k = run_start; k < run_end; ++k)
		{
			const rebuild_item_entry* re = (const rebuild_item_entry*)df_array_at(&entries, k);
			uint32_t* oslot = (uint32_t*)df_array_push(&listing->order);
			if (oslot == NULL)
			{
				df_array_free(&entries);
				df_array_free(&prev_collapsed);
				return DD_NO_MEMORY;
			}
			*oslot = re->item_index;
		}

		df_item_group* gslot = (df_item_group*)df_array_push(&listing->groups);
		if (gslot == NULL)
		{
			df_array_free(&entries);
			df_array_free(&prev_collapsed);
			return DD_NO_MEMORY;
		}
		*gslot = g;

		run_start = run_end;
	}

	df_array_free(&entries);
	df_array_free(&prev_collapsed);

	if (!df_setting()->sort_dates_descending && is_date_group_order(group_order) && listing->groups.count > 1)
	{
		df_array rev_order;
		df_array_init(&rev_order, sizeof(uint32_t));
		df_array rev_groups;
		df_array_init(&rev_groups, sizeof(df_item_group));

		for (size_t gi = listing->groups.count; gi > 0; --gi)
		{
			df_item_group g = *(const df_item_group*)df_array_at(&listing->groups, gi - 1);
			const uint32_t old_first = g.first;
			g.first = (uint32_t)rev_order.count;
			for (uint32_t k = 0; k < g.count; ++k)
			{
				const uint32_t idx = *(const uint32_t*)df_array_at(&listing->order, (size_t)old_first + (size_t)k);
				uint32_t* oslot = (uint32_t*)df_array_push(&rev_order);
				if (oslot == NULL)
				{
					df_array_free(&rev_order);
					df_array_free(&rev_groups);
					return DD_NO_MEMORY;
				}
				*oslot = idx;
			}
			df_item_group* gslot = (df_item_group*)df_array_push(&rev_groups);
			if (gslot == NULL)
			{
				df_array_free(&rev_order);
				df_array_free(&rev_groups);
				return DD_NO_MEMORY;
			}
			*gslot = g;
		}

		df_array_free(&listing->order);
		df_array_free(&listing->groups);
		listing->order = rev_order;
		listing->groups = rev_groups;
	}

	const bool group_by_dups = search != NULL && df_search_is_duplicates(search);
	const bool has_related = search != NULL && df_search_has_related(search);

	for (size_t gi = 0; gi < listing->groups.count; ++gi)
	{
		df_item_group* g = (df_item_group*)df_array_at(&listing->groups, gi);
		const df_detail_group_choice* choice = NULL;
		if (detail_choices != NULL)
		{
			for (size_t ci = 0; ci < detail_choices->count; ++ci)
			{
				const df_detail_choice_entry* ce = (const df_detail_choice_entry*)df_array_at(detail_choices, ci);
				if (ce->grouping == group_order && df_group_key_cmp(&ce->key, &g->key) == 0)
				{
					choice = &ce->choice;
					if (choice->has_display)
					{
						g->display = choice->display;
					}
					break;
				}
			}
		}
		/* A group left in its grouping order when the sort is refused still covers its items: shown, not failed. */
		const dd_status st = df_item_group_sort(listing, gi, group_order, sort_order, group_by_dups, has_related,
		                                        choice);
		if (st != DD_OK)
		{
			df_log(df_cs("listing_group_unsorted"), dd_status_name(st));
		}
		df_item_group_update_scroll_info(g, listing, group_order);
	}

	return DD_OK;
}

static void listing_swap(df_listing* a, df_listing* b)
{
	const df_listing t = *a;
	a->items = b->items;
	a->by_key = b->by_key;
	a->folders = b->folders;
	a->order = b->order;
	a->groups = b->groups;
	b->items = t.items;
	b->by_key = t.by_key;
	b->folders = t.folders;
	b->order = t.order;
	b->groups = t.groups;
}

dd_status df_listing_rebuild(df_listing* listing, const df_item_set* items, df_group_by group_order,
                             df_sort_by sort_order, const df_search* search, const df_array* detail_choices)
{
	if (listing == NULL || items == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	/* Built aside and swapped in whole: a refused allocation never leaves an order naming records the listing lacks,
	   nor groups covering only part of it. */
	df_listing fresh;
	df_listing_init(&fresh);
	const dd_status st = listing_build(&fresh, listing, items, group_order, sort_order, search, detail_choices);
	if (st == DD_OK)
	{
		listing_swap(listing, &fresh);
		++listing->generation;
	}
	else
	{
		/* Empty rather than still showing records the items no longer hold. */
		df_listing_clear(listing);
	}
	df_listing_free(&fresh);
	return st;
}

const df_encoded_image* df_item_thumbnail(const df_item* item)
{
	if (item == NULL)
	{
		return NULL;
	}
	const df_item_thumb_entry* e = thumb_cache_find(item->key);
	return e != NULL ? e->thumbnail : NULL;
}

const df_image* df_item_thumbnail_surface(const df_item* item)
{
	if (item == NULL)
	{
		return NULL;
	}
	const df_item_thumb_entry* e = thumb_cache_find(item->key);
	return e != NULL ? e->thumbnail_surface : NULL;
}

void df_item_set_thumbnail(df_item* item, const df_encoded_image* thumbnail, const df_encoded_image* cover_art,
                           int64_t timestamp)
{
	if (item == NULL)
	{
		return;
	}
	++item->thumbnail_request_generation;
	item->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SHELL_PENDING;
	item->thumbnail_timestamp = timestamp;

	df_item_thumb_entry* e = thumb_cache_get_or_add(item->key);
	const bool had_visual = e != NULL &&
	                        (df_encoded_image_is_valid(e->thumbnail) || df_encoded_image_is_valid(e->cover_art));
	const bool has_thumb = df_encoded_image_is_valid(thumbnail);
	const bool has_cover = df_encoded_image_is_valid(cover_art);
	const bool has_visual = has_thumb || has_cover;

	if (has_thumb)
	{
		item->flags |= DF_ITEM_HAS_THUMBNAIL;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_HAS_THUMBNAIL;
	}
	if (has_cover)
	{
		item->flags |= DF_ITEM_HAS_COVER_ART;
	}
	else
	{
		item->flags &= ~(uint32_t)DF_ITEM_HAS_COVER_ART;
	}

	if (e != NULL)
	{
		const df_encoded_image* new_thumb = thumbnail != NULL ? df_encoded_image_retain(thumbnail) : NULL;
		const df_encoded_image* new_cover = cover_art != NULL ? df_encoded_image_retain(cover_art) : NULL;
		if (e->thumbnail != NULL)
		{
			df_encoded_image_release(e->thumbnail);
		}
		if (e->cover_art != NULL)
		{
			df_encoded_image_release(e->cover_art);
		}
		e->thumbnail = new_thumb;
		e->cover_art = new_cover;
		e->surface_generation += 1;
		e->stage_failed = false;
		e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SURFACE_CACHED;
		entry_recount(e);
	}

	df_item_refresh_layout_dims(item, NULL, NULL);

	const bool fade_in = !had_visual && has_visual && (item->flags & DF_ITEM_VISIBLE) != 0;
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_FADE_PENDING, fade_in);
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_SURFACE_CACHED, false);
}

bool df_item_adopt_thumbnail_surface(df_item* item, const df_image* surface)
{
	if (item == NULL || surface == NULL || surface->pixels.pixels == NULL || surface->pixels.width <= 0 ||
	    surface->pixels.height <= 0)
	{
		return false;
	}
	df_item_thumb_entry* e = thumb_cache_find(item->key);
	if (e == NULL || !df_encoded_image_is_valid(e->thumbnail) || df_encoded_image_is_valid(e->cover_art))
	{
		return false;
	}
	e->surface_generation += 1;
	const df_image* retained = df_image_retain(surface);
	if (e->thumbnail_surface != NULL)
	{
		df_image_release(e->thumbnail_surface);
	}
	if (e->cover_art_surface != NULL)
	{
		df_image_release(e->cover_art_surface);
		e->cover_art_surface = NULL;
	}
	e->thumbnail_surface = retained;
	e->stage_failed = false;
	bump_surface_version(e);
	entry_recount(e);
	e->thumbnail_state |= DF_THUMBNAIL_SURFACE_CACHED;
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_SURFACE_CACHED, true);
	df_item_refresh_layout_dims(item, NULL, e->thumbnail_surface);
	return true;
}

void df_item_clear_cached_surface(df_item* item, struct draw_textures* textures)
{
	(void)textures;
	if (item == NULL)
	{
		return;
	}
	df_item_thumb_entry* e = thumb_cache_find(item->key);
	if (e == NULL)
	{
		df_item_set_thumbnail_state(item, DF_THUMBNAIL_SURFACE_CACHED, false);
		return;
	}
	/* Forgetting the surfaces forgets a failed decode too: it is tried once more when the item is next drawn. */
	e->stage_failed = false;
	if (e->thumbnail_surface == NULL && e->cover_art_surface == NULL &&
	    (e->thumbnail_state & DF_THUMBNAIL_STAGING_SURFACE) == 0)
	{
		return;
	}
	e->surface_generation += 1;
	if (e->thumbnail_surface != NULL || e->cover_art_surface != NULL)
	{
		bump_surface_version(e);
	}
	if (e->thumbnail_surface != NULL)
	{
		df_image_release(e->thumbnail_surface);
		e->thumbnail_surface = NULL;
	}
	if (e->cover_art_surface != NULL)
	{
		df_image_release(e->cover_art_surface);
		e->cover_art_surface = NULL;
	}
	entry_recount(e);
	e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SURFACE_CACHED;
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_SURFACE_CACHED, false);
}

/* One block there and back: the worker fills in the surfaces and hands the same block back in its parcel, which the UI
   thread is sure to run, so the return needs no allocation of its own and the entry's STAGING bit is always answered. */
typedef struct thumb_stage_task
{
	df_ui_parcel parcel;
	uint64_t key;
	uint64_t generation;
	const df_encoded_image* thumbnail;
	const df_encoded_image* cover_art;
	const df_image* thumbnail_surface;
	const df_image* cover_art_surface;
	bool can_use_yuv;
} thumb_stage_task;

static void sync_item_stage_state(df_item* it, const df_item_thumb_entry* e, bool was_current, bool has_surface)
{
	it->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_STAGING_SURFACE;
	if (was_current)
	{
		df_item_set_thumbnail_state(it, DF_THUMBNAIL_SURFACE_CACHED, has_surface);
		if (has_surface)
		{
			df_item_refresh_layout_dims(it, e->cover_art_surface, e->thumbnail_surface);
		}
	}
}

typedef void live_item_fn(df_item* item, void* ctx);

/* Visits every live copy of an item: one per registered listing, then any a test has lent. A result resolves its
   item here, by key, and never through a pointer it kept: storage that held the item may since have moved. */
static void for_each_live_item(uint64_t key, live_item_fn* fn, void* ctx)
{
	if (key == 0)
	{
		return;
	}
	if (g_items_state.listings_init)
	{
		for (size_t i = 0; i < g_items_state.listings.count; ++i)
		{
			df_listing* listing = *(df_listing* const*)df_array_at(&g_items_state.listings, i);
			df_item* it = df_listing_find(listing, key);
			if (it != NULL)
			{
				fn(it, ctx);
			}
		}
	}
	df_item_set* set = g_items_state.live_set_for_test;
	if (set != NULL)
	{
		for (size_t i = 0; i < set->items.count; ++i)
		{
			df_item* it = (df_item*)df_array_at(&set->items, i);
			if (it->key == key)
			{
				fn(it, ctx);
			}
		}
	}
	for (size_t i = 0; i < g_items_state.live_for_test_count; ++i)
	{
		df_item* it = g_items_state.live_for_test[i];
		if (it != NULL && it->key == key)
		{
			fn(it, ctx);
		}
	}
}

typedef struct stage_landing
{
	const df_item_thumb_entry* e;
	bool was_current;
	bool has_surface;
	bool any_live;
	bool any_has_thumbnail;
	bool selected_cover_art;
	df_item* first;
} stage_landing;

static void note_live_thumbnail(df_item* it, void* ctx)
{
	stage_landing* l = (stage_landing*)ctx;
	l->any_live = true;
	if ((it->flags & (DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART)) != 0)
	{
		l->any_has_thumbnail = true;
	}
}

static void clear_item_thumbnail_bits(df_item* it, void* ctx)
{
	df_item_set_thumbnail_state(it, *(const uint32_t*)ctx, false);
}

static void land_stage_on_item(df_item* it, void* ctx)
{
	stage_landing* l = (stage_landing*)ctx;
	sync_item_stage_state(it, l->e, l->was_current, l->has_surface);
	if (l->was_current && l->e->cover_art_surface != NULL && df_item_is_selected(it))
	{
		l->selected_cover_art = true;
	}
	if (l->first == NULL)
	{
		l->first = it;
	}
}

static void thumb_stage_task_release(void* block)
{
	thumb_stage_task* task = (thumb_stage_task*)block;
	if (task->thumbnail != NULL)
	{
		df_encoded_image_release(task->thumbnail);
	}
	if (task->cover_art != NULL)
	{
		df_encoded_image_release(task->cover_art);
	}
	if (task->thumbnail_surface != NULL)
	{
		df_image_release(task->thumbnail_surface);
	}
	if (task->cover_art_surface != NULL)
	{
		df_image_release(task->cover_art_surface);
	}
	dd_free(df_alloc(), task, sizeof *task);
}

static void thumb_stage_ui_fn(thumb_stage_task* msg)
{
	df_item_thumb_entry* e = thumb_cache_find(msg->key);
	if (e == NULL)
	{
		/* The entry went with a test's cache clear: its copies wait for nothing now. */
		uint32_t waiting = DF_THUMBNAIL_STAGING_SURFACE | DF_THUMBNAIL_STAGING_REQUESTED |
		                   DF_THUMBNAIL_INVALIDATE_ON_STAGE | DF_THUMBNAIL_TOOLTIP_ON_STAGE;
		for_each_live_item(msg->key, clear_item_thumbnail_bits, &waiting);
		thumb_stage_task_release(msg);
		return;
	}

	e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_STAGING_SURFACE;
	stage_landing landing = {.e = e};
	for_each_live_item(msg->key, note_live_thumbnail, &landing);
	/* An item that lost its thumbnail while the decode ran keeps no surface of it. */
	const bool has_thumb = !landing.any_live || landing.any_has_thumbnail;
	const bool was_current = has_thumb && msg->generation == e->surface_generation;
	if (was_current)
	{
		if (e->thumbnail_surface != NULL)
		{
			df_image_release(e->thumbnail_surface);
		}
		if (e->cover_art_surface != NULL)
		{
			df_image_release(e->cover_art_surface);
		}
		e->thumbnail_surface = msg->thumbnail_surface;
		e->cover_art_surface = msg->cover_art_surface;
		msg->thumbnail_surface = NULL;
		msg->cover_art_surface = NULL; /* moved out: the release skips it */
		bump_surface_version(e);
		entry_recount(e);
		const bool has_surf = e->thumbnail_surface != NULL || e->cover_art_surface != NULL;
		/* Nothing decoded from these images: they are not tried again until new ones arrive. */
		e->stage_failed = !has_surf;
		if (has_surf)
		{
			e->thumbnail_state |= DF_THUMBNAIL_SURFACE_CACHED;
		}
		else
		{
			e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SURFACE_CACHED;
		}
	}
	else
	{
		df_thumbnail_perf()->stage_discarded += 1;
	}

	landing.was_current = was_current;
	landing.has_surface = was_current && (e->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0;
	for_each_live_item(msg->key, land_stage_on_item, &landing);
	const bool has_surface = landing.has_surface;
	df_item* any_item = landing.first;

	if (landing.selected_cover_art)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
	}

	/* A stale landing with a follow-up to come leaves the callers' requests latched: the follow-up brings the surface
	   they wait for, and its landing answers them. */
	const bool follow_up = (e->thumbnail_state & DF_THUMBNAIL_STAGING_REQUESTED) != 0 && any_item != NULL;
	if ((was_current || !follow_up) &&
	    (e->thumbnail_state & (DF_THUMBNAIL_INVALIDATE_ON_STAGE | DF_THUMBNAIL_TOOLTIP_ON_STAGE)) != 0)
	{
		uint32_t invalid = 0;
		if ((e->thumbnail_state & DF_THUMBNAIL_INVALIDATE_ON_STAGE) != 0)
		{
			invalid |= DF_VIEW_INVALID_VIEW_REDRAW;
			if (has_surface)
			{
				invalid |= DF_VIEW_INVALID_TOOLTIP;
			}
		}
		if (has_surface && (e->thumbnail_state & DF_THUMBNAIL_TOOLTIP_ON_STAGE) != 0)
		{
			invalid |= DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW;
		}
		e->thumbnail_state &= ~(uint32_t)(DF_THUMBNAIL_INVALIDATE_ON_STAGE | DF_THUMBNAIL_TOOLTIP_ON_STAGE);
		uint32_t answered = DF_THUMBNAIL_INVALIDATE_ON_STAGE | DF_THUMBNAIL_TOOLTIP_ON_STAGE;
		for_each_live_item(msg->key, clear_item_thumbnail_bits, &answered);
		if (invalid != 0)
		{
			df_frame_invalidate_thumbnail_stage(msg->key, invalid);
		}
	}

	if ((e->thumbnail_state & DF_THUMBNAIL_STAGING_REQUESTED) != 0)
	{
		e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_STAGING_REQUESTED;
		uint32_t requested = DF_THUMBNAIL_STAGING_REQUESTED;
		for_each_live_item(msg->key, clear_item_thumbnail_bits, &requested);
		if (any_item != NULL)
		{
			df_item_stage_thumbnail_surface(any_item, false);
		}
	}

	thumb_stage_task_release(msg);
}

static void thumb_stage_parcel_ui(df_ui_parcel* parcel)
{
	thumb_stage_ui_fn((thumb_stage_task*)((uint8_t*)parcel - offsetof(thumb_stage_task, parcel)));
}

static void thumb_stage_worker_fn(void* block)
{
	thumb_stage_task* task = (thumb_stage_task*)block;

	df_files ff;
	(void)df_files_init(&ff);
	const ld_size no_hint = {0, 0};
	task->thumbnail_surface = df_encoded_image_is_valid(task->thumbnail)
	                              ? df_files_image_to_surface(&ff, task->thumbnail, no_hint, task->can_use_yuv, NULL, 0,
	                                                          DF_DECODE_INTENT_THUMBNAIL)
	                              : NULL;
	task->cover_art_surface = df_encoded_image_is_valid(task->cover_art)
	                              ? df_files_image_to_surface(&ff, task->cover_art, no_hint, task->can_use_yuv, NULL, 0,
	                                                          DF_DECODE_INTENT_THUMBNAIL)
	                              : NULL;
	df_files_free(&ff);

	/* Decoded, the encoded images are let go here rather than when the UI thread reaches the block. */
	if (task->thumbnail != NULL)
	{
		df_encoded_image_release(task->thumbnail);
		task->thumbnail = NULL;
	}
	if (task->cover_art != NULL)
	{
		df_encoded_image_release(task->cover_art);
		task->cover_art = NULL;
	}

	/* A parcel the mailbox refuses waits for the next tick rather than being dropped: the landing always runs, so the
	   entry's STAGING bit is always cleared. */
	df_ui_post_parcel(&task->parcel, thumb_stage_parcel_ui);
}

void df_item_stage_thumbnail_surface(df_item* item, bool invalidate_on_complete)
{
	if (item == NULL)
	{
		return;
	}
	df_thumbnail_perf()->stage_requests += 1;

	df_item_thumb_entry* e = thumb_cache_find(item->key);
	const bool has_encoded = e != NULL &&
	                         (df_encoded_image_is_valid(e->thumbnail) || df_encoded_image_is_valid(e->cover_art));
	/* The entry's bits decide, not the copy's: a landing reaches only the copies in a listing. */
	const uint32_t entry_state = e != NULL ? e->thumbnail_state : item->thumbnail_state;
	const bool cached = (entry_state & DF_THUMBNAIL_SURFACE_CACHED) != 0;
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_SURFACE_CACHED, cached);

	if (cached || !has_encoded || (e != NULL && e->stage_failed))
	{
		df_thumbnail_perf()->stage_skipped += 1;

		uint32_t invalid = 0;
		const uint32_t requests = item->thumbnail_state | entry_state;
		const bool had_invalidate = (requests & DF_THUMBNAIL_INVALIDATE_ON_STAGE) != 0;
		if (had_invalidate || (invalidate_on_complete && e != NULL && e->thumbnail_surface != NULL))
		{
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_INVALIDATE_ON_STAGE, false);
			if (e != NULL)
			{
				e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_INVALIDATE_ON_STAGE;
			}
			invalid |= DF_VIEW_INVALID_VIEW_REDRAW;
		}
		if (cached && (requests & DF_THUMBNAIL_TOOLTIP_ON_STAGE) != 0)
		{
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_TOOLTIP_ON_STAGE, false);
			if (e != NULL)
			{
				e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_TOOLTIP_ON_STAGE;
			}
			invalid |= DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW;
		}
		if (invalid != 0)
		{
			df_frame_invalidate_view(invalid);
		}
		return;
	}

	if (invalidate_on_complete)
	{
		df_item_set_thumbnail_state(item, DF_THUMBNAIL_INVALIDATE_ON_STAGE, true);
		e->thumbnail_state |= DF_THUMBNAIL_INVALIDATE_ON_STAGE;
	}

	if ((entry_state & DF_THUMBNAIL_STAGING_SURFACE) != 0)
	{
		df_thumbnail_perf()->stage_coalesced += 1;
		df_item_set_thumbnail_state(item, DF_THUMBNAIL_STAGING_REQUESTED, true);
		e->thumbnail_state |= DF_THUMBNAIL_STAGING_REQUESTED;
		return;
	}

	df_thumbnail_perf()->stage_decodes += 1;
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_STAGING_SURFACE, true);
	e->thumbnail_state |= DF_THUMBNAIL_STAGING_SURFACE;

	thumb_stage_task* task = (thumb_stage_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		df_item_set_thumbnail_state(item, DF_THUMBNAIL_STAGING_SURFACE, false);
		e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_STAGING_SURFACE;
		return;
	}
	*task = (thumb_stage_task){0};
	task->key = item->key;
	task->generation = e->surface_generation;
	task->thumbnail = e->thumbnail != NULL ? df_encoded_image_retain(e->thumbnail) : NULL;
	task->cover_art = e->cover_art != NULL ? df_encoded_image_retain(e->cover_art) : NULL;
	task->can_use_yuv = df_yuv_textures_allowed();

	if (df_async_post_owned(DF_QUEUE_THUMBNAIL_STAGE, thumb_stage_worker_fn, task, thumb_stage_task_release) != DD_OK)
	{
		df_item_set_thumbnail_state(item, DF_THUMBNAIL_STAGING_SURFACE, false);
		e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_STAGING_SURFACE;
	}
}

df_tile_surface df_item_tile_surface(const df_item* item)
{
	df_tile_surface tile = {0};
	if (item == NULL || (item->flags & (DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART)) == 0)
	{
		return tile;
	}
	const df_item_thumb_entry* e = thumb_cache_find(item->key);
	if (e == NULL)
	{
		return tile;
	}
	const bool has_thumb = df_encoded_image_is_valid(e->thumbnail);
	const bool has_cover = df_encoded_image_is_valid(e->cover_art);
	/* Cover art is the tile's picture, as it was in C++; the thumbnail stands in when the cover has none. The low bit
	   names which, so a texture made from one is not taken for the other. */
	if (has_cover && e->cover_art_surface != NULL)
	{
		tile.surface = e->cover_art_surface;
		tile.version = (e->surface_version << 1) | 1u;
	}
	else if (has_thumb && e->thumbnail_surface != NULL)
	{
		tile.surface = e->thumbnail_surface;
		tile.version = e->surface_version << 1;
	}
	tile.staging = (e->thumbnail_state & DF_THUMBNAIL_STAGING_SURFACE) != 0;
	tile.needs_stage = (has_thumb || has_cover) && !tile.staging &&
	                   (e->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) == 0 && !e->stage_failed;
	return tile;
}

df_tile_surface df_item_request_tile_surface(df_item* item)
{
	df_tile_surface tile = df_item_tile_surface(item);
	if (tile.needs_stage)
	{
		df_item_stage_thumbnail_surface(item, true);
		tile = df_item_tile_surface(item);
	}
	else if (tile.staging)
	{
		/* No restage: the decode running brings these images' surface, and its landing repaints the tile. */
		df_item_thumb_entry* e = thumb_cache_find(item->key);
		if (e != NULL)
		{
			e->thumbnail_state |= DF_THUMBNAIL_INVALIDATE_ON_STAGE;
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_INVALIDATE_ON_STAGE, true);
		}
	}
	return tile;
}

/* ---- Bounding the thumbnail store ---------------------------------------------------------------------------- */

static void forget_copy_images(df_item* it, void* ctx)
{
	(void)ctx;
	it->flags &= ~(uint32_t)(DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART);
	it->thumbnail_state &= ~(uint32_t)(DF_THUMBNAIL_SURFACE_CACHED | DF_THUMBNAIL_FADE_PENDING);
	it->thumbnail_state |= DF_THUMBNAIL_DB_QUERY_PENDING;
}

static void forget_copy_surfaces(df_item* it, void* ctx)
{
	(void)ctx;
	it->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SURFACE_CACHED;
}

/* Lets go of an entry's surfaces, and of its images too when images is set, and tells every live copy, so none draws or
   stages what has gone. A copy keeps its layout dimensions, so the layout does not move when the images return. */
static void thumb_entry_release(df_item_thumb_entry* e, bool images)
{
	const bool had_surface = e->thumbnail_surface != NULL || e->cover_art_surface != NULL;
	if (e->thumbnail_surface != NULL)
	{
		df_image_release(e->thumbnail_surface);
		e->thumbnail_surface = NULL;
	}
	if (e->cover_art_surface != NULL)
	{
		df_image_release(e->cover_art_surface);
		e->cover_art_surface = NULL;
	}
	if (images)
	{
		if (e->thumbnail != NULL)
		{
			df_encoded_image_release(e->thumbnail);
			e->thumbnail = NULL;
		}
		if (e->cover_art != NULL)
		{
			df_encoded_image_release(e->cover_art);
			e->cover_art = NULL;
		}
		e->stage_failed = false;
	}
	e->surface_generation += 1;
	if (had_surface)
	{
		bump_surface_version(e);
	}
	e->thumbnail_state &= ~(uint32_t)DF_THUMBNAIL_SURFACE_CACHED;
	entry_recount(e);
	for_each_live_item(e->key, images ? forget_copy_images : forget_copy_surfaces, NULL);
}

/* Removes an entry that holds nothing, moving the last into its place. */
static void thumb_entry_remove(size_t index)
{
	df_array* entries = &g_items_state.thumb_entries;
	df_item_thumb_entry* e = (df_item_thumb_entry*)df_array_at(entries, index);
	thumb_entry_release(e, true);
	(void)df_hash_remove(&g_items_state.thumb_by_key, e->key);
	const size_t last = entries->count - 1;
	if (index != last)
	{
		*e = *(const df_item_thumb_entry*)df_array_at(entries, last);
		/* The key is held already, and the removal just made room, so this cannot grow the table or fail. */
		const dd_status st = df_hash_put(&g_items_state.thumb_by_key, e->key, (uint64_t)(index + 1));
		LD_CHECK(st == DD_OK);
	}
	df_array_remove(entries, last);
}

typedef struct trim_marks
{
	uint32_t epoch;
	size_t window;     /* how far from the kept window a surface is kept */
	size_t blob_limit; /* the images kept by distance fill no more than this */
	size_t blob_kept;
	bool blobs_full;
} trim_marks;

static void mark_position(const df_listing* listing, size_t position, size_t distance, trim_marks* m)
{
	const df_item* item = df_listing_at_order(listing, position);
	df_item_thumb_entry* e = item != NULL ? thumb_cache_find(item->key) : NULL;
	if (e == NULL)
	{
		return;
	}
	if (distance <= m->window)
	{
		e->surface_mark = m->epoch;
	}
	if (m->blobs_full || e->blob_mark == m->epoch)
	{
		return;
	}
	if (distance == 0 || m->blob_kept + e->blob_bytes <= m->blob_limit)
	{
		e->blob_mark = m->epoch;
		m->blob_kept += e->blob_bytes;
	}
	else
	{
		m->blobs_full = true;
	}
}

/* Marks what the trim keeps by distance: surfaces within a window's length of the window, and images outwards from it,
   nearest first, until they fill the limit. When every image fits, every one is kept. */
static void mark_kept_thumbnails(const df_thumb_keep* keep, size_t budget_bytes, uint32_t epoch)
{
	trim_marks m = {epoch, 0, budget_bytes / 4 * 3, 0, false};
	const bool all_blobs_fit = g_items_state.blob_bytes <= m.blob_limit;
	if (all_blobs_fit)
	{
		for (size_t i = 0; i < g_items_state.thumb_entries.count; ++i)
		{
			((df_item_thumb_entry*)df_array_at(&g_items_state.thumb_entries, i))->blob_mark = epoch;
		}
		m.blobs_full = true;
	}
	if (keep == NULL || keep->listing == NULL)
	{
		return;
	}

	const df_listing* listing = keep->listing;
	const size_t total = listing->order.count;
	const size_t first = keep->first < total ? keep->first : total;
	const size_t end = keep->count < total - first ? first + keep->count : total;
	m.window = end - first;

	for (size_t p = first; p < end; ++p)
	{
		mark_position(listing, p, 0, &m);
	}
	for (size_t d = 1;; ++d)
	{
		const bool below = d <= first;
		const bool above = end + d - 1 < total;
		if ((!below && !above) || (d > m.window && m.blobs_full))
		{
			break;
		}
		if (below)
		{
			mark_position(listing, first - d, d, &m);
		}
		if (above)
		{
			mark_position(listing, end + d - 1, d, &m);
		}
	}
}

typedef struct trim_copies
{
	bool any;
	bool pinned;
} trim_copies;

static void note_trim_copy(df_item* it, void* ctx)
{
	trim_copies* c = (trim_copies*)ctx;
	c->any = true;
	const uint32_t waiting = DF_THUMBNAIL_LOADING | DF_THUMBNAIL_DB_QUERY_IN_FLIGHT | DF_THUMBNAIL_SHELL_PENDING |
	                         DF_THUMBNAIL_STAGING_SURFACE;
	/* A folder's picture is not read again when it is shown, so it is never let go. */
	if (df_item_is_folder(it) || df_item_is_selected(it) || (it->flags & DF_ITEM_VISIBLE) != 0 ||
	    (it->thumbnail_state & waiting) != 0)
	{
		c->pinned = true;
	}
}

static bool is_display_key(const df_thumb_keep* keep, uint64_t key)
{
	return keep != NULL && key != 0 && (key == keep->display_keys[0] || key == keep->display_keys[1]);
}

size_t df_item_trim_thumbnails(const df_thumb_keep* keep, size_t budget_bytes)
{
	LD_CHECK(df_is_ui_thread());
	if (!g_items_state.thumb_init)
	{
		return 0;
	}
	if (++g_items_state.trim_epoch == 0)
	{
		g_items_state.trim_epoch = 1;
	}
	const uint32_t epoch = g_items_state.trim_epoch;
	const size_t before = g_items_state.blob_bytes + g_items_state.surface_bytes;
	mark_kept_thumbnails(keep, budget_bytes, epoch);

	/* Backwards, so the entry moved into a removed one's place has been seen already. */
	for (size_t i = g_items_state.thumb_entries.count; i-- > 0;)
	{
		df_item_thumb_entry* e = (df_item_thumb_entry*)df_array_at(&g_items_state.thumb_entries, i);
		if ((e->thumbnail_state & DF_THUMBNAIL_STAGING_SURFACE) != 0 || is_display_key(keep, e->key))
		{
			continue;
		}
		const bool has_images = e->thumbnail != NULL || e->cover_art != NULL;
		const bool has_surfaces = e->thumbnail_surface != NULL || e->cover_art_surface != NULL;
		trim_copies copies = {false, false};
		for_each_live_item(e->key, note_trim_copy, &copies);
		if (!copies.any || (!has_images && !has_surfaces))
		{
			thumb_entry_remove(i);
		}
		else if (copies.pinned)
		{
			continue;
		}
		else if (has_images && e->blob_mark != epoch)
		{
			thumb_entry_remove(i);
		}
		else if (has_surfaces && e->surface_mark != epoch)
		{
			thumb_entry_release(e, false);
		}
	}

	g_items_state.blob_bytes_after_trim = g_items_state.blob_bytes;
	const size_t after = g_items_state.blob_bytes + g_items_state.surface_bytes;
	return before > after ? before - after : 0;
}

bool df_item_thumbnails_need_trim(size_t budget_bytes)
{
	const size_t bytes = g_items_state.blob_bytes;
	return bytes > budget_bytes && bytes >= g_items_state.blob_bytes_after_trim + budget_bytes / 4;
}

size_t df_item_thumbnail_bytes(void)
{
	return g_items_state.blob_bytes;
}

size_t df_item_thumbnail_surface_bytes(void)
{
	return g_items_state.surface_bytes;
}

size_t df_item_thumbnail_entry_count(void)
{
	return g_items_state.thumb_init ? g_items_state.thumb_entries.count : 0;
}

static bool can_claim_scroll_tooltip_stage(const df_listing* listing, uint64_t candidate_key)
{
	const uint64_t cur = g_items_state.scroll_tooltip_staging_key;
	if (cur == 0 || cur == candidate_key)
	{
		return true;
	}
	const df_item* prev = listing != NULL ? df_listing_find(listing, cur) : NULL;
	if (prev != NULL && (prev->thumbnail_state & DF_THUMBNAIL_STAGING_SURFACE) != 0)
	{
		return false;
	}
	return true;
}

void df_item_group_scroll_tooltip(const df_item_group* group, const df_listing* listing, df_item* item)
{
	if (item != NULL && df_item_thumbnail_surface(item) != NULL)
	{
		g_items_state.scroll_tooltip_staging_key = 0;
		return;
	}
	if (item != NULL && df_item_thumbnail(item) != NULL)
	{
		if (can_claim_scroll_tooltip_stage(listing, item->key))
		{
			g_items_state.scroll_tooltip_staging_key = item->key;
			df_item_stage_thumbnail_surface(item, true);
		}
		return;
	}
	if (group == NULL || listing == NULL)
	{
		return;
	}
	for (uint32_t n = 0; n < group->count; ++n)
	{
		df_item* i = df_listing_at_order(listing, (size_t)group->first + (size_t)n);
		if (i == NULL)
		{
			continue;
		}
		if (df_item_thumbnail_surface(i) != NULL)
		{
			g_items_state.scroll_tooltip_staging_key = 0;
			break;
		}
		if ((i->flags & DF_ITEM_HAS_THUMBNAIL) != 0 || df_item_thumbnail(i) != NULL)
		{
			if (can_claim_scroll_tooltip_stage(listing, i->key))
			{
				g_items_state.scroll_tooltip_staging_key = i->key;
				df_item_stage_thumbnail_surface(i, true);
			}
			break;
		}
	}
}

void df_item_clear_thumb_cache_for_tests(void)
{
	if (!g_items_state.thumb_init)
	{
		return;
	}
	for (size_t i = 0; i < g_items_state.thumb_entries.count; ++i)
	{
		df_item_thumb_entry* e = (df_item_thumb_entry*)df_array_at(&g_items_state.thumb_entries, i);
		df_encoded_image_release(e->thumbnail);
		df_encoded_image_release(e->cover_art);
		df_image_release(e->thumbnail_surface);
		df_image_release(e->cover_art_surface);
		e->thumbnail = NULL;
		e->cover_art = NULL;
		e->thumbnail_surface = NULL;
		e->cover_art_surface = NULL;
	}
	df_array_clear(&g_items_state.thumb_entries);
	df_hash_clear(&g_items_state.thumb_by_key);
	g_items_state.blob_bytes = 0;
	g_items_state.surface_bytes = 0;
	g_items_state.blob_bytes_after_trim = 0;
	g_items_state.scroll_tooltip_staging_key = 0;
}

void df_items_set_live_for_test(df_item* const* items, size_t count)
{
	LD_CHECK(count <= DF_LIVE_FOR_TEST_CAP);
	LD_CHECK(items != NULL || count == 0);
	for (size_t i = 0; i < count; ++i)
	{
		g_items_state.live_for_test[i] = items[i];
	}
	g_items_state.live_for_test_count = count;
}

void df_items_set_live_set_for_test(df_item_set* set)
{
	g_items_state.live_set_for_test = set;
}

df_item* df_items_find_live_for_test(uint64_t key, bool* out_in_set)
{
	if (out_in_set != NULL)
	{
		*out_in_set = false;
	}
	if (key == 0)
	{
		return NULL;
	}
	df_item_set* set = g_items_state.live_set_for_test;
	if (set != NULL)
	{
		for (size_t i = 0; i < set->items.count; ++i)
		{
			df_item* it = (df_item*)df_array_at(&set->items, i);
			if (it->key == key)
			{
				if (out_in_set != NULL)
				{
					*out_in_set = true;
				}
				return it;
			}
		}
	}
	for (size_t i = 0; i < g_items_state.live_for_test_count; ++i)
	{
		df_item* it = g_items_state.live_for_test[i];
		if (it != NULL && it->key == key)
		{
			return it;
		}
	}
	return NULL;
}

df_item* df_listings_find_any(uint64_t key, df_listing** out_listing)
{
	if (out_listing != NULL)
	{
		*out_listing = NULL;
	}
	if (!g_items_state.listings_init || key == 0)
	{
		return NULL;
	}
	for (size_t i = 0; i < g_items_state.listings.count; ++i)
	{
		df_listing* listing = *(df_listing* const*)df_array_at(&g_items_state.listings, i);
		df_item* found = df_listing_find(listing, key);
		if (found != NULL)
		{
			if (out_listing != NULL)
			{
				*out_listing = listing;
			}
			return found;
		}
	}
	return NULL;
}
