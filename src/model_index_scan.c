// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Folder scanning, applying scan results, saving derived item values (playback position,
// SID tune length, CRC32C, perceptual hashes, thumbnails), collection root indexing, and the
// visible thumbnail plan.

#include "model_index.h"
#include "model_index_internal.h"

#include "app.h"
#include "app_perf.h"
#include "app_settings.h"
#include "app_util.h"
#include "files.h"
#include "model.h"
#include "model_db.h"
#include "model_faces_book.h"
#include "model_faces_search.h"
#include "model_property.h"
#include "platform_media_shell.h"
#include "util_crash_files_db.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"

#include <math.h>
#include <stdio.h>

static df_item* find_live_item_ex(uint64_t key, df_listing** out_listing, bool* out_in_test_set)
{
	if (out_listing != NULL)
	{
		*out_listing = NULL;
	}
	if (out_in_test_set != NULL)
	{
		*out_in_test_set = false;
	}
	df_view_state* vs = df_view_state_instance();
	df_item* item = vs != NULL ? df_listing_find(&vs->listing, key) : NULL;
	if (item != NULL)
	{
		if (out_listing != NULL)
		{
			*out_listing = &vs->listing;
		}
		return item;
	}
	item = df_items_find_live_for_test(key, out_in_test_set);
	if (item != NULL)
	{
		return item;
	}
	return df_listings_find_any(key, out_listing);
}

static df_item* find_live_item(uint64_t key)
{
	return find_live_item_ex(key, NULL, NULL);
}

static bool rebind_live_item(df_item* item, df_listing* listing, bool in_test_set, const df_index_folder* folder,
                             const df_index_file* file)
{
	const df_index_folder* previous = NULL;
	if (listing != NULL)
	{
		const dd_status result = df_listing_retain_folder(listing, folder);
		if (result != DD_OK)
		{
			df_log(df_cs("retain listing folder"), dd_status_name(result));
			return false;
		}
	}
	else if (in_test_set)
	{
		previous = item->folder;
		df_index_folder_retain(folder);
	}
	const bool changed = df_item_update(item, folder, file);
	df_index_folder_release(previous);
	return changed;
}

static bool folder_summary_differs(const df_item* item, const df_index_folder* folder, uint64_t total_count,
                                   uint64_t total_size)
{
	const bool read_only = (item->flags & DF_ITEM_READ_ONLY) != 0;
	const bool in_collection = (item->flags & DF_ITEM_IN_COLLECTION) != 0;
	return item->total_count != total_count || item->size != total_size || read_only != folder->is_read_only ||
	       in_collection != folder->is_in_collection;
}

/* A folder's record holds the folder's index block as files hold theirs, so a republished block is retained by
   whoever holds the record before the record points at it: the listing, or the test set. */
static bool rebind_live_folder_item(df_item* item, df_listing* listing, bool in_test_set, const df_index_folder* folder,
                                    uint64_t total_count, uint64_t total_size)
{
	const df_index_folder* previous = NULL;
	if (listing != NULL)
	{
		const dd_status result = df_listing_retain_folder(listing, folder);
		if (result != DD_OK)
		{
			df_log(df_cs("retain listing folder"), dd_status_name(result));
			return false;
		}
	}
	else if (in_test_set)
	{
		previous = item->folder;
		df_index_folder_retain(folder);
	}
	const bool changed = folder_summary_differs(item, folder, total_count, total_size);
	df_item_update_folder(item, folder, total_count, total_size);
	df_index_folder_release(previous);
	return changed;
}

enum
{
	DF_MAX_FOLDERS_TO_INDEX = 100000,
	DF_THUMBNAIL_MAX_BYTES = 256 * 1024,
	DF_SUMMARY_DEBOUNCE_MS = 333
};

static const uint64_t DF_MAX_VISIBLE_DECODE_BYTES = UINT64_C(256) * 1024 * 1024;

/* ---- Small local helpers ------------------------------------------------------------------------------------- */

static void enqueue_or_batch_write(df_index_state* self, df_db_write_batch* writes, df_item_db_write* write)
{
	if (writes != NULL)
	{
		df_db_write_batch_add(writes, write);
	}
	else
	{
		df_index_state_enqueue_db_write(self, write);
	}
}

static bool item_has_thumb_flag(const df_item* item)
{
	return (item->flags & (DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART)) != 0;
}

static bool item_matches_path(const df_item* item, dd_string path)
{
	char buf[DF_PATH_CAP];
	return dd_string_eq(df_item_path(item, dd_slice_of(buf, sizeof buf)), path);
}

static void update_item_set_entry(df_item_set* set, uint64_t item_key, dd_string path, const df_index_folder* folder,
                                  const df_index_file* file)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		df_item* it = (df_item*)df_array_at(&set->items, i);
		if (it != NULL && it->key == item_key && item_matches_path(it, path))
		{
			const df_index_folder* old_folder = it->folder;
			(void)df_item_update(it, folder, file);
			if (folder != old_folder)
			{
				(void)df_index_folder_retain(folder);
				df_index_folder_release(old_folder);
			}
		}
	}
}

static void update_item_set_folder_entry(df_item_set* set, uint64_t item_key, dd_string folder_path,
                                         const df_index_folder* folder, uint64_t total_count, uint64_t total_size)
{
	for (size_t i = 0; i < set->items.count; ++i)
	{
		df_item* it = (df_item*)df_array_at(&set->items, i);
		if (it != NULL && it->key == item_key && df_item_is_folder(it) && it->folder != NULL &&
		    df_text_ieq(it->folder->path, folder_path))
		{
			const df_index_folder* old_folder = it->folder;
			df_item_update_folder(it, folder, total_count, total_size);
			if (folder != old_folder)
			{
				(void)df_index_folder_retain(folder);
				df_index_folder_release(old_folder);
			}
		}
	}
}

static void record_file_presence(df_index_file* file)
{
	df_index_file_calc_search_presence(file);
}

/* ---- Applying scan results ----------------------------------------------------------------------------------- */

typedef struct df_apply_scan_ctx
{
	df_item_metadata metadata;
	dd_string file_path;
	df_file_type_ref mt;
	uint32_t sr_crc32c;
	int64_t now;
	int64_t expected_modified;
	bool clear_existing_hashes;
	int64_t modified_out;
	bool in_collection;
} df_apply_scan_ctx;

static bool apply_scan_success_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	df_apply_scan_ctx* ac = (df_apply_scan_ctx*)ctx;
	if (file->file_modified != ac->expected_modified)
	{
		return false;
	}
	const uint32_t existing_crc = file->crc32c;

	if (ac->clear_existing_hashes)
	{
		file->crc32c = 0;
		df_index_file_clear_phash(file);
	}

	if (file->has_metadata)
	{
		ac->metadata.sidecars = file->metadata.sidecars;
		ac->metadata.xmp = file->metadata.xmp;
		/* Playback position lives only in the index and database, so a rescan that did not read it must carry it
		   or the resume point is lost. */
		ac->metadata.media_position = file->metadata.media_position;

		/* docs/product.md#selection-and-viewing: so does a SID tune's length, which only the player finds, while the
		   file holds the bytes it was found in. */
		if (df_file_type_has_trait(ac->mt, DF_FILE_TRAIT_SID_TUNE) && ac->sr_crc32c != 0 &&
		    ac->sr_crc32c == existing_crc && file->metadata.duration != 0)
		{
			ac->metadata.duration = file->metadata.duration;
		}
	}

	ac->metadata.file_name = df_interned_of(sys_path_file_name(ac->file_path));
	file->metadata = ac->metadata;
	file->has_metadata = true;
	file->metadata_scanned = ac->now;

	/* Same guard as the database write: scan_file only computes a CRC when it read the whole file, so an ordinary
	   thumbnail scan of a video answers zero. Storing that would clear a value the database still holds and silently
	   drop the item out of duplicate detection. */
	if (ac->sr_crc32c != 0)
	{
		file->crc32c = ac->sr_crc32c;
	}

	/* search_presence is a hard rejection filter, so it must be refreshed with every published metadata snapshot
	   or a newly matching item stays invisible to search. */
	record_file_presence(file);
	df_index_folder_recompute_presence_summary(clone);
	ac->modified_out = file->file_modified;
	ac->in_collection = clone->is_in_collection;
	return true;
}

static bool scan_version_current(df_index_state* self, dd_string path, int64_t version)
{
	const df_index_folder* current = df_index_items_find(&self->items, sys_path_folder(path));
	const df_index_file* file = current != NULL ? df_index_folder_find_file(current, sys_path_file_name(path)) : NULL;
	const bool matches = file != NULL && file->file_modified == version;
	df_index_folder_release(current);
	return matches;
}

void df_index_state_apply_scan_result(df_index_state* self, const df_index_folder* folder, dd_string file_path,
                                      const df_file_scan_result* sr, int64_t now, int64_t thumbnail_version,
                                      bool load_thumb, bool thumbnail_needed, bool had_thumbnail, uint64_t item_key,
                                      bool publish_to_item, bool publish_item_update_immediately,
                                      bool invalidate_summary, df_db_write_batch* writes, bool clear_existing_hashes,
                                      uint64_t thumbnail_generation, df_surface_handoff handoff)
{
	const df_index_file* found_file = df_index_folder_find_file(folder, sys_path_file_name(file_path));
	if (found_file == NULL)
	{
		return;
	}

	const bool have_pixels = sr->thumbnail_surface != NULL || df_encoded_image_is_valid(sr->thumbnail_image);
	if (sr->success || (load_thumb && (have_pixels || df_encoded_image_is_valid(sr->cover_art))))
	{
		sys_atomic_add_u32(&self->scanning_items, 1);

		df_files ff;
		(void)df_files_init(&ff);

		const df_file_type_ref mt = df_files_file_type_from_name(file_path);
		df_item_metadata metadata = df_item_metadata_empty();
		if (sr->success)
		{
			df_file_scan_result_to_props(sr, &metadata);
		}

		if (sr->success && df_file_type_has_trait(mt, DF_FILE_TRAIT_VIDEO_METADATA))
		{
			const dd_string file_folder = sys_path_folder(file_path);
			df_derive_name_values(&metadata, df_index_path_stem(sys_path_file_name(file_path)),
			                      sys_path_file_name(file_folder), sys_path_file_name(sys_path_folder(file_folder)),
			                      df_index_state_library_kind_of(self, file_folder));
		}

		df_item_db_write write;
		df_item_db_write_init(&write, df_intern(file_path));

		const df_encoded_image* cover_art = NULL;
		const df_encoded_image* thumbnail_image = NULL;
		const df_image* thumbnail_surface = NULL;

		if (load_thumb && df_encoded_image_is_valid(sr->cover_art))
		{
			cover_art = df_encoded_image_retain(sr->cover_art);
			const ld_size max_extent = df_setting()->thumbnail_max_dimension;
			const ld_size cover_art_extent = cover_art->dimensions;

			if (max_extent.width < cover_art_extent.width || max_extent.height < cover_art_extent.height ||
			    cover_art->len >= DF_THUMBNAIL_MAX_BYTES)
			{
				df_image* surf = df_files_image_to_surface(&ff, cover_art, max_extent, false, NULL, 0,
				                                           DF_DECODE_INTENT_THUMBNAIL);
				const df_encoded_image* reencoded = surf != NULL ? df_files_surface_to_thumbnail(&ff, surf) : NULL;
				df_image_release(surf);
				df_encoded_image_release(cover_art);
				cover_art = reencoded;
			}

			if (df_encoded_image_is_valid(cover_art) && cover_art->len < DF_THUMBNAIL_MAX_BYTES)
			{
				write.cover_art = df_encoded_image_retain(cover_art);
			}
			else
			{
				if (df_encoded_image_is_valid(cover_art))
				{
					df_log(df_cs("df_index_state_apply_scan_result"), df_cs("cover art over the thumbnail ceiling"));
				}
				df_encoded_image_release(cover_art);
				cover_art = NULL;
			}
		}

		if (load_thumb && sr->thumbnail_surface != NULL)
		{
			const df_image* surf = df_files_fit_within(&ff, sr->thumbnail_surface,
			                                           df_setting()->thumbnail_max_dimension);
			thumbnail_image = surf != NULL ? df_files_surface_to_thumbnail(&ff, surf) : NULL;
			thumbnail_surface = surf;

			if (df_encoded_image_is_valid(thumbnail_image) && thumbnail_image->len < DF_THUMBNAIL_MAX_BYTES)
			{
				write.thumb = df_encoded_image_retain(thumbnail_image);
			}
			else
			{
				if (df_encoded_image_is_valid(thumbnail_image))
				{
					df_log(df_cs("df_index_state_apply_scan_result"), df_cs("thumbnail over the ceiling"));
				}
				df_encoded_image_release(thumbnail_image);
				thumbnail_image = NULL;
				df_image_release(thumbnail_surface);
				thumbnail_surface = NULL;
			}
		}
		else if (load_thumb && sr->thumbnail_image != NULL)
		{
			if (df_encoded_image_is_valid(sr->thumbnail_image))
			{
				thumbnail_image = df_encoded_image_retain(sr->thumbnail_image);
				const ld_size max_extent = df_setting()->thumbnail_max_dimension;
				const ld_size thumb_extent = thumbnail_image->dimensions;

				if (!sr->success || max_extent.width < thumb_extent.width || max_extent.height < thumb_extent.height ||
				    thumbnail_image->len >= DF_THUMBNAIL_MAX_BYTES)
				{
					df_image* surf = df_files_image_to_surface(&ff, thumbnail_image, max_extent,
					                                           handoff == DF_SURFACE_HANDOFF_PLANAR, NULL, 0,
					                                           DF_DECODE_INTENT_THUMBNAIL);
					const df_encoded_image* reencoded = surf != NULL ? df_files_surface_to_thumbnail(&ff, surf) : NULL;
					df_encoded_image_release(thumbnail_image);
					thumbnail_image = reencoded;
					thumbnail_surface = surf;
				}

				if (df_encoded_image_is_valid(thumbnail_image) && thumbnail_image->len < DF_THUMBNAIL_MAX_BYTES)
				{
					write.thumb = df_encoded_image_retain(thumbnail_image);
				}
				else
				{
					if (df_encoded_image_is_valid(thumbnail_image))
					{
						df_log(df_cs("df_index_state_apply_scan_result"), df_cs("thumbnail over the ceiling"));
					}
					df_encoded_image_release(thumbnail_image);
					thumbnail_image = NULL;
					df_image_release(thumbnail_surface);
					thumbnail_surface = NULL;
				}
			}
		}

		df_files_free(&ff);

		if (sr->success && sr->crc32c != 0)
		{
			write.has_crc32c = true;
			write.crc32c = sr->crc32c;
		}

		const bool thumbnail_was_loaded = df_encoded_image_is_valid(write.thumb);
		if (thumbnail_was_loaded)
		{
			write.has_thumb_scanned = true;
			write.thumb_scanned = thumbnail_version;
		}

		df_apply_scan_ctx ac;
		ac.metadata = metadata;
		ac.file_path = file_path;
		ac.mt = mt;
		ac.sr_crc32c = sr->crc32c;
		ac.now = now;
		ac.expected_modified = thumbnail_version;
		ac.clear_existing_hashes = clear_existing_hashes;
		ac.modified_out = 0;
		ac.in_collection = false;

		const bool published = sr->success ? df_index_items_update_file(&self->items, file_path, apply_scan_success_cb,
		                                                                &ac, true)
		                                   : scan_version_current(self, file_path, thumbnail_version);
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);

		if (!published)
		{
			df_encoded_image_release(cover_art);
			df_encoded_image_release(thumbnail_image);
			df_image_release(thumbnail_surface);
			df_item_db_write_free(&write);
			return;
		}

		if (sr->success)
		{
			write.has_metadata_scanned = true;
			write.metadata_scanned = now;
			write.clear_hashes = clear_existing_hashes;
			write.has_modified = true;
			write.modified = ac.modified_out;
			write.has_md = true;
			write.md = ac.metadata;
		}

		if (publish_to_item)
		{
			if ((thumbnail_was_loaded || !had_thumbnail) &&
			    (df_encoded_image_is_valid(thumbnail_image) || df_encoded_image_is_valid(cover_art)))
			{
				LD_CHECK(!df_encoded_image_is_valid(thumbnail_image) || thumbnail_image->len < DF_THUMBNAIL_MAX_BYTES);
				LD_CHECK(!df_encoded_image_is_valid(cover_art) || cover_art->len < DF_THUMBNAIL_MAX_BYTES);

				const bool adoptable = thumbnail_surface != NULL && df_encoded_image_is_valid(thumbnail_image) &&
				                       !df_encoded_image_is_valid(cover_art) &&
				                       (handoff == DF_SURFACE_HANDOFF_PLANAR
				                            ? thumbnail_surface->pixels.format == DD_PIXEL_NV12
				                            : (handoff == DF_SURFACE_HANDOFF_PACKED &&
				                               draw_pixel_is_packed(thumbnail_surface->pixels.format)));

				df_index_state_publish_thumbnail(self, item_key, file_path, thumbnail_image, cover_art,
				                                 thumbnail_was_loaded ? thumbnail_version : 0, thumbnail_generation,
				                                 thumbnail_was_loaded,
				                                 thumbnail_needed || publish_item_update_immediately,
				                                 adoptable ? thumbnail_surface : NULL);
			}
			else if (load_thumb && !thumbnail_was_loaded)
			{
				df_index_state_publish_thumbnail_failure(self, item_key, file_path, thumbnail_generation);
			}
		}

		df_encoded_image_release(cover_art);
		df_encoded_image_release(thumbnail_image);
		df_image_release(thumbnail_surface);

		if (sr->success || thumbnail_was_loaded || write.cover_art != NULL)
		{
			enqueue_or_batch_write(self, writes, &write);
		}
		else
		{
			df_item_db_write_free(&write);
		}

		if (invalidate_summary && ac.in_collection)
		{
			df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
		}
	}
	else if (load_thumb && publish_to_item)
	{
		/* A failed read must not advance last_scanned: the cached properties still belong to the previous version. */
		if (scan_version_current(self, file_path, thumbnail_version))
		{
			df_index_state_publish_thumbnail_failure(self, item_key, file_path, thumbnail_generation);
		}
	}
}

void df_index_state_scan_item(df_index_state* self, const df_index_folder* folder, dd_string file_path,
                              bool load_thumbnails, bool thumbnail_needed, bool had_thumbnail, bool scan_if_offline,
                              uint64_t item_key, bool publish_to_item, df_file_type_ref ft, bool force,
                              bool publish_item_update_immediately, bool invalidate_summary, df_db_write_batch* writes,
                              uint64_t thumbnail_generation)
{
	const int64_t now = sys_utc_now();
	const df_index_file* found_file = df_index_folder_find_file(folder, sys_path_file_name(file_path));

	if (found_file != NULL)
	{
		const int64_t thumbnail_version = found_file->file_modified;

		if (force || df_needs_scan_impl(folder, found_file, thumbnail_needed, scan_if_offline))
		{
			if (!df_crash_files_is_known(df_crash_files(), file_path))
			{
				LD_CHECK(df_file_type_can_cache(ft));
				const uint64_t open_id = df_crash_files_add_open(df_crash_files(), file_path,
				                                                 df_cs("df_index_state_scan_item"));

				if ((found_file->flags & DF_INDEX_ITEM_IS_OFFLINE) != 0)
				{
					df_index_state_scan_offline_item(self, folder, file_path, thumbnail_needed, item_key,
					                                 publish_to_item, found_file, now, invalidate_summary,
					                                 thumbnail_generation);
				}
				else
				{
					df_files ff;
					(void)df_files_init(&ff);
					const dd_string xmp = found_file->has_metadata ? df_interned_text(found_file->metadata.xmp)
					                                               : df_string_empty();
					df_file_scan_result sr = df_files_scan_file(&ff, file_path, load_thumbnails, ft, xmp,
					                                            df_setting()->thumbnail_max_dimension,
					                                            LF_SCAN_INTENT_INDEX, false);

					df_index_state_apply_scan_result(self, folder, file_path, &sr, now, thumbnail_version,
					                                 load_thumbnails, thumbnail_needed, had_thumbnail, item_key,
					                                 publish_to_item, publish_item_update_immediately,
					                                 invalidate_summary, writes, false, thumbnail_generation,
					                                 DF_SURFACE_HANDOFF_NONE);
					df_file_scan_result_free(&sr);
					df_files_free(&ff);
				}

				df_crash_files_remove_open(df_crash_files(), open_id);
			}
			else if (load_thumbnails && publish_to_item)
			{
				df_index_state_publish_thumbnail_failure(self, item_key, file_path, thumbnail_generation);
			}
		}

		if (publish_to_item && publish_item_update_immediately)
		{
			df_index_state_publish_item_update(self, item_key, file_path);
		}
	}
}

void df_index_state_scan_listed_item(df_index_state* self, const df_item* item, bool load_thumb, bool scan_if_offline)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	const dd_string folder_path = item->folder != NULL ? item->folder->path : sys_path_folder(path);
	const df_validate_folder_result node = df_index_state_validate_folder(self, folder_path, true, sys_utc_now());

	if (node.folder == NULL)
	{
		return;
	}

	const bool has_thumb = item_has_thumb_flag(item);
	const bool thumb_needed = load_thumb && df_item_should_load_thumbnail(item, has_thumb);

	df_index_state_scan_item(self, node.folder, path, load_thumb, thumb_needed, has_thumb, scan_if_offline, item->key,
	                         true, item->ft, false, true, true, NULL, 0);
	df_index_folder_release(node.folder);
}

df_rescan_spec df_index_state_make_rescan_spec(const df_item_scan_request* request, dd_string xmp_sidecar,
                                               bool want_image, bool want_handle)
{
	df_rescan_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.wanted = true;
	spec.load_thumbnail = request->load_thumbnail;
	spec.want_image = want_image;
	spec.want_handle = want_handle;
	spec.file_type = request->file_type;
	(void)df_path_copy(dd_slice_of(spec.xmp_sidecar, sizeof spec.xmp_sidecar), xmp_sidecar);
	spec.max_thumb_size = df_setting()->thumbnail_max_dimension;
	spec.intent = LF_SCAN_INTENT_INDEX;
	return spec;
}

/* ---- Face restamping ----------------------------------------------------------------------------------------- */

static void restamp_face_record(df_index_state* self, dd_string path, const df_pending_face_restamp* pending,
                                int64_t to)
{
	df_item_db_write write;
	df_item_db_write_init(&write, df_intern(path));
	write.has_restamp_faces = true;
	write.restamp_faces.from = pending->from;
	write.restamp_faces.to = to;
	write.restamp_faces.orientation_from = pending->orientation_from;
	write.restamp_faces.orientation_to = pending->orientation_to;
	df_index_state_enqueue_db_write(self, &write);

	df_face_search_restamp(self->faces, path, pending->from, to, pending->orientation_from, pending->orientation_to);
	df_face_book_turned(&self->faces->book, path, pending->orientation_from, pending->orientation_to);
}

static void spend_face_restamps(df_index_state* self, const df_index_folder* folder, dd_view_string paths)
{
	if (sys_atomic_load_u32(&self->has_face_restamps) == 0)
	{
		return;
	}

	const int64_t lapse_ms = INT64_C(30) * 60 * 1000;
	const int64_t cutoff_ms = (int64_t)df_now_ms() - lapse_ms;

	df_array spent;
	df_array_init(&spent, sizeof(df_pending_face_restamp));

	sys_mutex_lock_exclusive(&self->face_restamps_rw);

	/* Prune expired entries and remove requested paths, then rebuild index hash. */
	size_t write_i = 0;
	for (size_t i = 0; i < self->face_restamps.count; ++i)
	{
		const df_pending_face_restamp* entry = (const df_pending_face_restamp*)df_array_at(&self->face_restamps, i);
		if (entry->written_ms < cutoff_ms)
		{
			continue;
		}
		bool matched = false;
		for (size_t pi = 0; pi < paths.len; ++pi)
		{
			if (df_item_key(paths.p[pi]) == entry->key)
			{
				df_pending_face_restamp* dst = (df_pending_face_restamp*)df_array_push(&spent);
				if (dst != NULL)
				{
					*dst = *entry;
				}
				matched = true;
				break;
			}
		}
		if (!matched)
		{
			if (write_i != i)
			{
				df_pending_face_restamp* dst = (df_pending_face_restamp*)df_array_at(&self->face_restamps, write_i);
				*dst = *entry;
			}
			write_i++;
		}
	}
	self->face_restamps.count = write_i;
	df_hash_clear(&self->face_restamps_by_key);
	for (size_t i = 0; i < self->face_restamps.count; ++i)
	{
		const df_pending_face_restamp* entry = (const df_pending_face_restamp*)df_array_at(&self->face_restamps, i);
		(void)df_hash_put(&self->face_restamps_by_key, entry->key, (uint64_t)i);
	}
	sys_atomic_store_u32(&self->has_face_restamps, self->face_restamps.count > 0 ? 1u : 0u);
	sys_mutex_unlock_exclusive(&self->face_restamps_rw);

	for (size_t i = 0; i < spent.count; ++i)
	{
		const df_pending_face_restamp* pending = (const df_pending_face_restamp*)df_array_at(&spent, i);
		const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(pending->path));
		if (file != NULL && df_date_is_valid(file->file_modified) && file->file_modified != pending->from)
		{
			restamp_face_record(self, pending->path, pending, file->file_modified);
		}
	}

	df_array_free(&spent);
}

static bool set_file_modified_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	(void)clone;
	file->file_modified = *(const int64_t*)ctx;
	return true;
}

void df_index_state_apply_scan_now(df_index_state* self, const df_item_scan_request* request,
                                   const df_file_scan_result* sr, bool coherent, int64_t known_modified,
                                   bool metadata_only)
{
	const df_validate_folder_result node = df_index_state_validate_folder(self, request->folder, false, sys_utc_now());
	if (node.folder == NULL)
	{
		return;
	}

	const df_index_file* found_file = df_index_folder_find_file(node.folder, sys_path_file_name(request->path));
	if (found_file == NULL)
	{
		df_index_folder_release(node.folder);
		return;
	}

	const int64_t modified_before = found_file->file_modified;
	const bool revision_changed = coherent && modified_before != known_modified;
	const bool had_metadata_before = found_file->has_metadata;
	const dd_orientation orientation_before = had_metadata_before ? found_file->metadata.orientation
	                                                              : DD_ORIENTATION_TOP_LEFT;

	if (coherent)
	{
		if (!df_index_items_update_file(&self->items, request->path, set_file_modified_cb, &known_modified, true))
		{
			df_index_folder_release(node.folder);
			return;
		}
	}

	const int64_t now = coherent ? known_modified : sys_utc_now();
	const int64_t thumbnail_version = coherent ? known_modified : modified_before;

	df_index_state_apply_scan_result(self, node.folder, request->path, sr, now, thumbnail_version,
	                                 request->load_thumbnail, request->thumbnail_needed, request->had_thumbnail,
	                                 request->item_key, true, true, true, NULL, revision_changed,
	                                 request->thumbnail_generation, DF_SURFACE_HANDOFF_NONE);
	df_index_folder_release(node.folder);

	if (metadata_only)
	{
		df_index_file after_file;
		const bool has_after = df_index_state_find_item(self, request->path, &after_file);
		df_pending_face_restamp pending;
		memset(&pending, 0, sizeof pending);
		pending.key = df_item_key(request->path);
		pending.path = df_intern(request->path);
		pending.from = modified_before;
		pending.orientation_from = orientation_before;
		pending.orientation_to = (has_after && after_file.has_metadata) ? after_file.metadata.orientation
		                                                                : orientation_before;

		if (coherent)
		{
			if (modified_before != known_modified)
			{
				restamp_face_record(self, request->path, &pending, known_modified);
			}
		}
		else
		{
			pending.written_ms = (int64_t)df_now_ms();
			sys_mutex_lock_exclusive(&self->face_restamps_rw);
			uint64_t idx = 0;
			if (df_hash_get(&self->face_restamps_by_key, pending.key, &idx))
			{
				df_pending_face_restamp* slot = (df_pending_face_restamp*)df_array_at(&self->face_restamps,
				                                                                      (size_t)idx);
				*slot = pending;
			}
			else
			{
				const size_t nidx = self->face_restamps.count;
				df_pending_face_restamp* slot = (df_pending_face_restamp*)df_array_push(&self->face_restamps);
				if (slot != NULL)
				{
					*slot = pending;
					(void)df_hash_put(&self->face_restamps_by_key, pending.key, (uint64_t)nidx);
				}
			}
			sys_atomic_store_u32(&self->has_face_restamps, 1u);
			sys_mutex_unlock_exclusive(&self->face_restamps_rw);
		}
	}

	df_index_state_publish_item_update(self, request->item_key, request->path);
}

bool df_index_state_apply_write_scan(df_index_state* self, const df_item_scan_request* request,
                                     const df_file_update_result* result, bool metadata_only)
{
	if (!df_file_op_result_success(&result->op) || !result->scanned)
	{
		return true;
	}

	df_index_state_apply_scan_now(self, request, &result->scan, result->coherent, result->op.modified, metadata_only);
	return false;
}

/* ---- Lookups and item queries -------------------------------------------------------------------------------- */

bool df_index_state_needs_scan(df_index_state* self, const df_item* item)
{
	char path_buf[DF_PATH_CAP];
	const dd_string id = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	const df_index_folder* found_folder = df_index_items_find(&self->items, sys_path_folder(id));
	bool result = true;

	if (found_folder != NULL)
	{
		const df_index_file* found_file = df_index_folder_find_file(found_folder, sys_path_file_name(id));
		if (found_file != NULL)
		{
			result = df_needs_scan_impl(found_folder, found_file, false, false);
		}
		df_index_folder_release(found_folder);
	}

	return result;
}

bool df_index_state_find_item(df_index_state* self, dd_string id, df_index_file* out)
{
	const df_index_folder* found_folder = df_index_items_find(&self->items, sys_path_folder(id));
	bool found = false;

	if (found_folder != NULL)
	{
		const df_index_file* found_file = df_index_folder_find_file(found_folder, sys_path_file_name(id));
		if (found_file != NULL)
		{
			*out = *found_file;
			found = true;
		}
		df_index_folder_release(found_folder);
	}

	return found;
}

bool df_index_state_find_scanned_item(df_index_state* self, dd_string id, df_index_file* out)
{
	const df_index_folder* found_folder = df_index_items_find(&self->items, sys_path_folder(id));
	if (found_folder == NULL)
	{
		return false;
	}

	const df_index_file* found_file = df_index_folder_find_file(found_folder, sys_path_file_name(id));
	const bool ok = found_file != NULL && !df_needs_scan_impl(found_folder, found_file, false, false);
	if (ok)
	{
		*out = *found_file;
	}
	df_index_folder_release(found_folder);
	return ok;
}

bool df_index_state_is_collection_search(df_index_state* self, const df_search* search)
{
	for (size_t i = 0; i < search->selector_count; ++i)
	{
		if (!df_index_state_is_in_collection(self, search->selectors[i].folder))
		{
			return false;
		}
	}
	return true;
}

/* ---- Saving derived values ----------------------------------------------------------------------------------- */

static bool save_media_pos_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	(void)clone;
	const double pos = *(const double*)ctx;
	if (!file->has_metadata || fabs(file->metadata.media_position - pos) < 1e-9)
	{
		return false;
	}
	file->metadata.media_position = pos;
	return true;
}

void df_index_state_save_media_position(df_index_state* self, dd_string id, double media_position)
{
	(void)df_index_items_update_file(&self->items, id, save_media_pos_cb, &media_position, true);

	df_item_db_write write;
	df_item_db_write_init(&write, df_intern(id));
	write.has_media_position = true;
	write.media_position = media_position;
	df_index_state_enqueue_db_write(self, &write);
}

typedef struct df_save_sid_ctx
{
	df_index_file_revision revision;
	int32_t song;
	uint16_t duration;
	df_item_metadata md;
	int64_t metadata_scanned;
	bool saved;
} df_save_sid_ctx;

static bool save_sid_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	df_save_sid_ctx* sc = (df_save_sid_ctx*)ctx;
	if (!df_index_file_revision_eq(df_index_file_revision_of(file), sc->revision) || !file->has_metadata)
	{
		return false;
	}
	if ((sc->song != 0 && sc->song != df_item_details_of(&file->metadata)->track.x) ||
	    file->metadata.duration == sc->duration)
	{
		return false;
	}
	file->metadata.duration = sc->duration;
	record_file_presence(file);
	df_index_folder_recompute_presence_summary(clone);
	sc->md = file->metadata;
	sc->metadata_scanned = file->metadata_scanned;
	sc->saved = true;
	return true;
}

typedef struct df_sid_ui_payload
{
	df_index_state* self;
	uint64_t item_key;
	dd_string id;
} df_sid_ui_payload;

static void sid_ui_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_sid_ui_payload))
	{
		return;
	}
	df_sid_ui_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_listing* listing = NULL;
	bool in_test_set = false;
	df_item* item = find_live_item_ex(p.item_key, &listing, &in_test_set);
	if (item == NULL || !item_matches_path(item, p.id))
	{
		return;
	}

	const df_index_folder* folder = df_index_items_find(&p.self->items, sys_path_folder(p.id));
	if (folder == NULL)
	{
		return;
	}
	const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(p.id));
	if (file != NULL && dd_string_eq(df_interned_text(file->name), sys_path_file_name(p.id)))
	{
		const bool updated = rebind_live_item(item, listing, in_test_set, folder, file);
		df_view_state* vs = df_view_state_instance();
		if (vs != NULL)
		{
			update_item_set_entry(&vs->selected, p.item_key, p.id, folder, file);
			update_item_set_entry(&vs->search_items, p.item_key, p.id, folder, file);
			update_item_set_entry(&vs->display_items, p.item_key, p.id, folder, file);
		}
		if (updated)
		{
			df_index_state_invalidate_view(p.self, DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT |
			                                           DF_VIEW_INVALID_VIEW_REDRAW);
		}
	}
	df_index_folder_release(folder);
}

void df_index_state_save_sid_tune_length(df_index_state* self, uint64_t item_key, dd_string id,
                                         df_index_file_revision revision, int32_t song, double seconds)
{
	df_save_sid_ctx sc;
	memset(&sc, 0, sizeof sc);
	sc.revision = revision;
	sc.song = song;
	sc.duration = (uint16_t)df_clamp_i32((int32_t)llround(seconds), 1, 0xFFFF);

	if (!df_index_items_update_file(&self->items, id, save_sid_cb, &sc, true) || !sc.saved)
	{
		return;
	}

	df_item_db_write write;
	df_item_db_write_init(&write, df_intern(id));
	write.has_md = true;
	write.md = sc.md;
	write.has_metadata_scanned = true;
	write.metadata_scanned = sc.metadata_scanned;
	df_index_state_enqueue_db_write(self, &write);

	df_sid_ui_payload p = {self, item_key, df_intern(id)};
	(void)df_ui_post(sid_ui_task, DF_PAYLOAD(p)); /* plain data: the saved length shows on the next listing */
}

typedef struct df_save_crc_payload
{
	df_index_state* self;
	dd_string id;
	df_index_file_revision revision;
	uint32_t crc;
} df_save_crc_payload;

static bool save_crc_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	const df_save_crc_payload* p = (const df_save_crc_payload*)ctx;
	if (!df_index_file_revision_eq(df_index_file_revision_of(file), p->revision))
	{
		return false;
	}
	file->crc32c = p->crc;
	record_file_presence(file);
	df_index_folder_recompute_presence_summary(clone);
	return true;
}

static void save_crc_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_save_crc_payload))
	{
		return;
	}
	df_save_crc_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (!df_index_items_update_file(&p.self->items, p.id, save_crc_cb, &p, false))
	{
		return;
	}

	df_item_db_write write;
	df_item_db_write_init(&write, p.id);
	write.has_crc32c = true;
	write.crc32c = p.crc;
	df_index_state_enqueue_db_write(p.self, &write);
}

void df_index_state_save_crc(df_index_state* self, dd_string id, df_index_file_revision revision, uint32_t crc)
{
	df_save_crc_payload p = {self, df_intern(id), revision, crc};
	(void)df_async_post(DF_QUEUE_WORK, save_crc_task, DF_PAYLOAD(p)); /* plain data: a later scan computes it again */
}

void df_index_state_save_phash(df_index_state* self, dd_string id, df_index_file_revision revision,
                               df_phash_rotations phash, bool persist)
{
	df_array one;
	df_array_init(&one, sizeof(df_phash_result));
	df_phash_result* slot = (df_phash_result*)df_array_push(&one);
	if (slot != NULL)
	{
		slot->path = df_intern(id);
		slot->revision = revision;
		slot->rotations = phash;
		slot->persist = persist;
	}
	df_index_state_save_phashes(self, &one, false, false);
	df_array_free(&one);
}

static bool save_phash_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	(void)clone;
	const df_phash_result* res = *(const df_phash_result* const*)ctx;
	if (!df_index_file_revision_eq(df_index_file_revision_of(file), res->revision))
	{
		return false;
	}
	df_index_file_set_phash(file, res->rotations);
	return true;
}

typedef struct df_save_phashes_msg
{
	df_index_state* self;
	df_array hashes;
	bool continue_predictions;
	bool ends_batch;
} df_save_phashes_msg;

static void save_phashes_msg_free(df_save_phashes_msg* msg)
{
	df_array_free(&msg->hashes);
	dd_free(df_alloc(), msg, sizeof *msg);
}

/* Hashes that will not be saved: the batch they end is ended all the same. */
static void save_phashes_msg_release(void* block)
{
	df_save_phashes_msg* msg = (df_save_phashes_msg*)block;
	if (msg->ends_batch)
	{
		sys_atomic_add_u32(&msg->self->phash_batches, UINT32_MAX);
	}
	save_phashes_msg_free(msg);
}

static void save_phashes_task(void* block)
{
	df_save_phashes_msg* msg = (df_save_phashes_msg*)block;
	df_index_state* self = msg->self;

	df_array writes;
	df_array_init(&writes, sizeof(df_item_db_write));
	(void)df_array_reserve(&writes, msg->hashes.count);

	for (size_t i = 0; i < msg->hashes.count; ++i)
	{
		const df_phash_result* res = (const df_phash_result*)df_array_at(&msg->hashes, i);
		const bool found = df_index_items_update_file(&self->items, res->path, save_phash_cb, &res, false);
		if (found && res->persist)
		{
			df_item_db_write w;
			df_item_db_write_init(&w, res->path);
			w.has_phash = true;
			w.phash = res->rotations;
			df_item_db_write* slot = (df_item_db_write*)df_array_push(&writes);
			if (slot != NULL)
			{
				*slot = w;
			}
			else
			{
				df_item_db_write_free(&w);
			}
		}
		else if (!found)
		{
			df_index_perf()->phash_unpersisted++;
		}
	}

	df_index_state_enqueue_db_writes(self, &writes);
	df_array_free(&writes);

	bool should_continue = msg->continue_predictions;
	if (msg->ends_batch)
	{
		const uint32_t before = sys_atomic_add_u32(&self->phash_batches, UINT32_MAX);
		if (before == 1u || (before == 0u && msg->hashes.count > 0))
		{
			should_continue = true;
		}
	}

	if (should_continue && !df_app_is_closing())
	{
		df_index_state_queue_update_predictions(self);
	}

	save_phashes_msg_free(msg);
}

void df_index_state_save_phashes(df_index_state* self, df_array* hashes, bool continue_predictions, bool ends_batch)
{
	if (hashes->count == 0 && !continue_predictions)
	{
		if (ends_batch)
		{
			sys_atomic_add_u32(&self->phash_batches, UINT32_MAX);
		}
		return;
	}

	df_save_phashes_msg* msg = (df_save_phashes_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		if (ends_batch)
		{
			sys_atomic_add_u32(&self->phash_batches, UINT32_MAX);
		}
		return;
	}

	msg->self = self;
	msg->hashes = *hashes;
	df_array_init(hashes, sizeof(df_phash_result));
	msg->continue_predictions = continue_predictions;
	msg->ends_batch = ends_batch;

	/* Refused, the hashes are released and their batch ended. */
	(void)df_async_post_owned(DF_QUEUE_WORK, save_phashes_task, msg, save_phashes_msg_release);
}

void df_index_state_save_thumbnail(df_index_state* self, dd_string id, const df_encoded_image* thumbnail_image,
                                   const df_encoded_image* cover_art, int64_t scan_timestamp)
{
	df_item_db_write write;
	df_item_db_write_init(&write, df_intern(id));

	if (df_encoded_image_is_valid(thumbnail_image))
	{
		write.thumb = df_encoded_image_retain(thumbnail_image);
	}
	if (df_encoded_image_is_valid(cover_art))
	{
		write.cover_art = df_encoded_image_retain(cover_art);
	}

	write.has_thumb_scanned = true;
	write.thumb_scanned = scan_timestamp;
	df_index_state_enqueue_db_write(self, &write);
}

/* ---- Collection roots, library kinds, and folder indexing ---------------------------------------------------- */

static bool index_roots_contains_folder(const df_index_roots* roots, dd_string folder)
{
	const dd_string* items = (const dd_string*)roots->folders.p;
	for (size_t i = 0; i < roots->folders.count; ++i)
	{
		if (txt_icmp(items[i], folder) == 0)
		{
			return true;
		}
	}
	return false;
}

void df_index_state_index_roots(df_index_state* self, const df_index_roots* roots, dd_view_string without_subfolders)
{
	df_index_roots next_roots;
	df_index_roots_init(&next_roots);
	(void)df_array_copy(&next_roots.folders, &roots->folders);
	(void)df_array_copy(&next_roots.files, &roots->files);
	(void)df_array_copy(&next_roots.excludes, &roots->excludes);
	(void)df_array_copy(&next_roots.exclude_wildcards, &roots->exclude_wildcards);

	df_array next_without;
	df_array_init(&next_without, sizeof(dd_string));
	for (size_t i = 0; i < without_subfolders.len; ++i)
	{
		if (index_roots_contains_folder(&next_roots, without_subfolders.p[i]))
		{
			dd_string* slot = (dd_string*)df_array_push(&next_without);
			if (slot != NULL)
			{
				*slot = without_subfolders.p[i];
			}
		}
	}

	sys_atomic_store_u32(&self->fully_loaded, 0);
	sys_atomic_store_u32(&self->collection_discovery_complete, 0);

	sys_mutex_lock_exclusive(&self->summary_rw);
	df_index_roots old_roots = self->summary.roots;
	df_array old_without = self->summary.roots_without_subfolders;
	self->summary.roots = next_roots;
	self->summary.roots_without_subfolders = next_without;
	sys_mutex_unlock_exclusive(&self->summary_rw);

	df_index_roots_free(&old_roots);
	df_array_free(&old_without);
}

bool df_index_state_library_kinds(df_index_state* self, df_library_type_entry_view kinds)
{
	sys_mutex_lock_exclusive(&self->summary_rw);
	bool same = self->summary.library_kinds.count == kinds.len;
	if (same)
	{
		for (size_t i = 0; i < kinds.len; ++i)
		{
			const df_library_type_entry* cur = (const df_library_type_entry*)df_array_at(&self->summary.library_kinds,
			                                                                             i);
			if (cur->kind != kinds.p[i].kind || !df_text_ieq(cur->folder, kinds.p[i].folder))
			{
				same = false;
				break;
			}
		}
	}
	if (same)
	{
		sys_mutex_unlock_exclusive(&self->summary_rw);
		return false;
	}

	df_array_clear(&self->summary.library_kinds);
	if (kinds.len > 0)
	{
		(void)df_array_append(&self->summary.library_kinds,
		                      dd_view_of((const uint8_t*)kinds.p, kinds.len * sizeof(df_library_type_entry)));
	}
	sys_atomic_store_u32(&self->rederive_pending, 1);
	sys_mutex_unlock_exclusive(&self->summary_rw);
	return true;
}

df_library_kind df_index_state_library_kind_of(df_index_state* self, dd_string folder)
{
	df_library_kind result = DF_LIBRARY_KIND_AUTOMATIC;
	if (folder.len == 0)
	{
		return result;
	}

	sys_mutex_lock_shared(&self->summary_rw);
	const df_array* kinds = &self->summary.library_kinds;
	if (kinds->count > 0)
	{
		dd_string ancestor = folder;
		for (;;)
		{
			bool found = false;
			for (size_t i = 0; i < kinds->count; ++i)
			{
				const df_library_type_entry* e = (const df_library_type_entry*)df_array_at(kinds, i);
				if (df_text_ieq(e->folder, ancestor))
				{
					result = e->kind;
					found = true;
					break;
				}
			}
			if (found)
			{
				break;
			}
			const dd_string parent = sys_path_folder(ancestor);
			if (parent.len == 0 || df_text_ieq(parent, ancestor))
			{
				break;
			}
			ancestor = parent;
		}
	}
	sys_mutex_unlock_shared(&self->summary_rw);
	return result;
}

typedef struct df_rederive_ctx
{
	df_item_metadata existing;
	df_item_metadata updated;
} df_rederive_ctx;

static bool rederive_file_cb(void* ctx, df_index_folder* clone, df_index_file* file)
{
	const df_rederive_ctx* rc = (const df_rederive_ctx*)ctx;
	if (!file->has_metadata)
	{
		return false;
	}
	if (file->metadata.kind != rc->existing.kind || file->metadata.from_name != rc->existing.from_name ||
	    file->metadata.year != rc->existing.year || !df_date_pack_equal(&file->metadata.dates, &rc->existing.dates) ||
	    !dd_string_eq(df_interned_text(file->metadata.title), df_interned_text(rc->existing.title)) ||
	    !dd_string_eq(df_interned_text(df_item_details_of(&file->metadata)->show),
	                  df_interned_text(df_item_details_of(&rc->existing)->show)))
	{
		return false;
	}

	file->metadata = rc->updated;
	record_file_presence(file);
	df_index_folder_recompute_presence_summary(clone);
	return true;
}

bool df_index_state_rederive_name_values(df_index_state* self, const df_cancel* cancel, uint32_t cancel_gen)
{
	if (sys_atomic_exchange_u32(&self->rederive_pending, 0) == 0)
	{
		return false;
	}

	bool any_changed = false;
	df_array folders;
	df_array_init(&folders, sizeof(df_index_folder_pair));
	(void)df_index_items_all_folders(&self->items, &folders);

	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			sys_atomic_store_u32(&self->rederive_pending, 1);
			break;
		}

		const df_index_folder_pair* pair = (const df_index_folder_pair*)df_array_at(&folders, fi);
		if (pair->folder == NULL)
		{
			continue;
		}

		const df_library_kind library = df_index_state_library_kind_of(self, pair->path);
		const dd_string folder_name = sys_path_file_name(pair->path);
		const dd_string parent_name = sys_path_file_name(sys_path_folder(pair->path));

		for (size_t i = 0; i < pair->folder->file_count; ++i)
		{
			const df_index_file* file = &pair->folder->files[i];
			if (file->ft == NULL || !df_file_type_has_trait(file->ft, DF_FILE_TRAIT_VIDEO_METADATA) ||
			    !file->has_metadata)
			{
				continue;
			}

			df_rederive_ctx rc;
			rc.existing = file->metadata;
			rc.updated = file->metadata;
			df_derive_name_values(&rc.updated, df_index_path_stem(df_interned_text(file->name)), folder_name,
			                      parent_name, library);

			if (rc.updated.kind == rc.existing.kind && df_date_pack_equal(&rc.updated.dates, &rc.existing.dates) &&
			    rc.updated.from_name == rc.existing.from_name &&
			    dd_string_eq(df_interned_text(rc.updated.title), df_interned_text(rc.existing.title)) &&
			    dd_string_eq(df_interned_text(df_item_details_of(&rc.updated)->show),
			                 df_interned_text(df_item_details_of(&rc.existing)->show)) &&
			    rc.updated.year == rc.existing.year)
			{
				continue;
			}

			const dd_string full_path = df_index_combine_interned(pair->path, df_interned_text(file->name));
			if (df_index_items_update_file(&self->items, full_path, rederive_file_cb, &rc, true))
			{
				any_changed = true;
			}
		}
	}

	df_index_folder_pair_array_free(&folders);

	if (any_changed)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY | DF_VIEW_INVALID_REFRESH_ITEMS);
	}

	return any_changed;
}

typedef struct df_folder_flags_ctx
{
	bool set_collection;
	bool in_collection;
	bool set_excluded;
	bool is_excluded;
	bool changed;
} df_folder_flags_ctx;

static bool set_folder_flags_cb(void* ctx, df_index_folder* clone)
{
	df_folder_flags_ctx* fc = (df_folder_flags_ctx*)ctx;
	bool dirty = false;
	if (fc->set_collection && clone->is_in_collection != fc->in_collection)
	{
		clone->is_in_collection = fc->in_collection;
		dirty = true;
	}
	if (fc->set_excluded && clone->is_excluded != fc->is_excluded)
	{
		clone->is_excluded = fc->is_excluded;
		dirty = true;
	}
	fc->changed = dirty;
	return dirty;
}

static bool update_folder_membership(df_index_state* self, dd_string folder_path, bool set_col, bool in_col,
                                     bool set_excl, bool is_excl)
{
	df_folder_flags_ctx fc = {set_col, in_col, set_excl, is_excl, false};
	(void)df_index_items_update_folder(&self->items, folder_path, set_folder_flags_cb, &fc, true);
	return fc.changed;
}

static void db_clean_release(void* block)
{
	df_array* cached_items = (df_array*)block;
	df_array_free(cached_items);
	dd_free(df_alloc(), cached_items, sizeof *cached_items);
}

static void db_clean_task(void* block)
{
	df_array* cached_items = (df_array*)block;
	/* Runs on DF_QUEUE_DATABASE; df_database_clean takes dd_view_string. */
	df_database* db = df_app_database();
	if (db != NULL)
	{
		df_database_clean(db, (dd_view_string){(const dd_string*)cached_items->p, cached_items->count});
	}
	db_clean_release(cached_items);
}

void df_index_state_index_folders(df_index_state* self, const df_cancel* cancel, uint32_t cancel_gen,
                                  bool scan_collection)
{
	if (!scan_collection)
	{
		sys_atomic_store_u32(&self->fully_loaded, 0);
		sys_atomic_store_u32(&self->collection_discovery_complete, 0);
		sys_atomic_store_u32(&self->folders_indexed, 1);
		return;
	}

	sys_atomic_add_u32(&self->detecting, 1);
	df_scan_io_permit permit;
	if (!df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, false, &permit))
	{
		sys_atomic_add_u32(&self->detecting, UINT32_MAX);
		return;
	}

	df_index_roots roots;
	df_index_roots_init(&roots);
	df_array without_subfolders;
	df_array_init(&without_subfolders, sizeof(dd_string));

	sys_mutex_lock_shared(&self->summary_rw);
	(void)df_array_copy(&roots.folders, &self->summary.roots.folders);
	(void)df_array_copy(&roots.files, &self->summary.roots.files);
	(void)df_array_copy(&roots.excludes, &self->summary.roots.excludes);
	(void)df_array_copy(&roots.exclude_wildcards, &self->summary.roots.exclude_wildcards);
	(void)df_array_copy(&without_subfolders, &self->summary.roots_without_subfolders);
	sys_mutex_unlock_shared(&self->summary_rw);

	const int64_t now = sys_utc_now();

	df_array folders;
	df_array_init(&folders, sizeof(dd_string));
	df_array unique_folder_paths;
	df_array_init(&unique_folder_paths, sizeof(dd_string));
	df_hash unique_keys;
	df_hash_init(&unique_keys);

	for (size_t i = 0; i < roots.folders.count; ++i)
	{
		const dd_string fp = *(const dd_string*)df_array_at(&roots.folders, i);
		dd_string* s1 = (dd_string*)df_array_push(&folders);
		if (s1 != NULL)
		{
			*s1 = fp;
		}
		const uint64_t k = df_item_key(fp);
		if (!df_hash_get(&unique_keys, k, NULL))
		{
			(void)df_hash_put(&unique_keys, k, 1);
			dd_string* s2 = (dd_string*)df_array_push(&unique_folder_paths);
			if (s2 != NULL)
			{
				*s2 = fp;
			}
		}
	}

	df_index_histograms* histograms = df_index_histograms_make();
	int32_t count = 0;
	int32_t indexed_count = 0;
	int32_t picture_count = 0;
	int32_t video_count = 0;
	self->stats.index_folder_count = 0;
	uint64_t next_histogram_publish_ms = df_now_ms();
	bool exhausted = unique_folder_paths.count > DF_MAX_FOLDERS_TO_INDEX;

	df_array failed_enumerations;
	df_array_init(&failed_enumerations, sizeof(dd_string));
	df_hash revisited;
	df_hash_init(&revisited);
	df_hash counted;
	df_hash_init(&counted);
	df_hash excluded_folders;
	df_hash_init(&excluded_folders);
	bool contents_changed = false;
	bool membership_changed = false;

	while (folders.count > 0 && !df_cancelled(cancel, cancel_gen))
	{
		const dd_string folder_path = *(const dd_string*)df_array_last(&folders);
		df_array_remove(&folders, folders.count - 1);

		if (!df_is_excluded(&roots, folder_path))
		{
			const df_validate_folder_result node = df_index_state_validate_folder(self, folder_path, true, now);
			const uint64_t fkey = df_item_key(folder_path);

			if (node.deferred && !df_hash_get(&revisited, fkey, NULL))
			{
				(void)df_hash_put(&revisited, fkey, 1);
				dd_string* slot = (dd_string*)df_array_insert(&folders, 0);
				if (slot != NULL)
				{
					*slot = folder_path;
				}
				df_index_folder_release(node.folder);
				continue;
			}

			if (node.enumeration_failed || node.deferred)
			{
				dd_string* slot = (dd_string*)df_array_push(&failed_enumerations);
				if (slot != NULL)
				{
					*slot = folder_path;
				}
			}
			if (node.folder == NULL)
			{
				continue;
			}

			contents_changed = contents_changed || node.was_updated;
			if (!node.folder->is_in_collection)
			{
				membership_changed = update_folder_membership(self, folder_path, true, true, false, false) ||
				                     membership_changed;
			}

			for (size_t i = 0; i < node.folder->file_count; ++i)
			{
				const df_index_file* file = &node.folder->files[i];
				if (histograms != NULL)
				{
					df_index_histograms_record(histograms, self->locations, file,
					                           df_index_combine_interned(folder_path, df_interned_text(file->name)));
				}

				if (df_file_type_is_media(file->ft))
				{
					count += 1;
				}
				if (df_file_type_can_cache(file->ft))
				{
					++indexed_count;
				}
				if (df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP))
				{
					++picture_count;
				}
				if (file->ft->group == &df_file_group_video)
				{
					++video_count;
				}
			}

			(void)df_hash_put(&counted, fkey, 1);

			bool in_without = false;
			for (size_t wi = 0; wi < without_subfolders.count; ++wi)
			{
				if (df_text_ieq(*(const dd_string*)df_array_at(&without_subfolders, wi), folder_path))
				{
					in_without = true;
					break;
				}
			}
			const bool takes_subfolders = !in_without ||
			                              df_collection_takes_subfolders(&roots, &without_subfolders, folder_path);

			for (size_t ci = 0; ci < node.folder->child_count; ++ci)
			{
				const dd_string sub_folder_path = df_index_combine_interned(folder_path, node.folder->children[ci]);
				const bool sub_excluded = df_is_excluded(&roots, sub_folder_path);
				const uint64_t sub_key = df_item_key(sub_folder_path);

				if (takes_subfolders && !df_hash_get(&unique_keys, sub_key, NULL) && !sub_excluded)
				{
					if (unique_folder_paths.count < DF_MAX_FOLDERS_TO_INDEX)
					{
						dd_string* s1 = (dd_string*)df_array_push(&folders);
						if (s1 != NULL)
						{
							*s1 = sub_folder_path;
						}
						(void)df_hash_put(&unique_keys, sub_key, 1);
						dd_string* s2 = (dd_string*)df_array_push(&unique_folder_paths);
						if (s2 != NULL)
						{
							*s2 = sub_folder_path;
						}
						++self->stats.index_folder_count;
					}
					else
					{
						exhausted = true;
					}
				}

				(void)update_folder_membership(self, sub_folder_path, false, false, true, sub_excluded);
				if (sub_excluded)
				{
					(void)df_hash_put(&excluded_folders, sub_key, 1);
				}
			}

			df_index_folder_release(node.folder);
		}

		const uint64_t current_ms = df_now_ms();
		if (sys_atomic_load_u32(&self->folders_indexed) == 0 && current_ms >= next_histogram_publish_ms &&
		    histograms != NULL)
		{
			const df_index_histograms* snapshot = df_index_histograms_copy(histograms);
			if (snapshot != NULL)
			{
				sys_mutex_lock_exclusive(&self->summary_rw);
				const df_index_histograms* prev = self->summary.histograms;
				self->summary.histograms = snapshot;
				sys_mutex_unlock_exclusive(&self->summary_rw);
				df_index_histograms_release(prev);
				df_index_state_invalidate_view(self, DF_VIEW_INVALID_TOOLTIP);
			}
			next_histogram_publish_ms = current_ms + 100u;
		}
	}

	df_array all_cached;
	df_array_init(&all_cached, sizeof(df_index_folder_pair));
	(void)df_index_items_all_folders(&self->items, &all_cached);

	for (size_t ci = 0; ci < all_cached.count; ++ci)
	{
		const df_index_folder_pair* cached = (const df_index_folder_pair*)df_array_at(&all_cached, ci);
		const uint64_t ckey = df_item_key(cached->path);
		if (df_hash_get(&counted, ckey, NULL) || cached->folder == NULL)
		{
			continue;
		}

		bool under_failed = false;
		for (size_t fi = 0; fi < failed_enumerations.count; ++fi)
		{
			const dd_string failed = *(const dd_string*)df_array_at(&failed_enumerations, fi);
			if (df_index_folder_contains_path(failed, cached->path))
			{
				under_failed = true;
				break;
			}
		}
		if (!under_failed || !df_collection_includes_folder(&roots, &without_subfolders, cached->path))
		{
			continue;
		}

		if (!cached->folder->is_in_collection)
		{
			membership_changed = update_folder_membership(self, cached->path, true, true, false, false) ||
			                     membership_changed;
		}

		if (!df_hash_get(&unique_keys, ckey, NULL))
		{
			(void)df_hash_put(&unique_keys, ckey, 1);
			dd_string* s2 = (dd_string*)df_array_push(&unique_folder_paths);
			if (s2 != NULL)
			{
				*s2 = cached->path;
			}
		}

		for (size_t i = 0; i < cached->folder->file_count; ++i)
		{
			const df_index_file* file = &cached->folder->files[i];
			if (histograms != NULL)
			{
				df_index_histograms_record(histograms, self->locations, file,
				                           df_index_combine_interned(cached->path, df_interned_text(file->name)));
			}
			if (df_file_type_is_media(file->ft))
			{
				count += 1;
			}
			if (df_file_type_can_cache(file->ft))
			{
				++indexed_count;
			}
			if (df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP))
			{
				++picture_count;
			}
			if (file->ft->group == &df_file_group_video)
			{
				++video_count;
			}
		}
	}

	const bool discovery_complete = !df_cancelled(cancel, cancel_gen) && !exhausted;
	sys_atomic_store_u32(&self->collection_discovery_complete, discovery_complete ? 1u : 0u);

	if (discovery_complete)
	{
		df_array stale_cached_folders;
		df_array_init(&stale_cached_folders, sizeof(dd_string));

		for (size_t ci = 0; ci < all_cached.count; ++ci)
		{
			const df_index_folder_pair* cached = (const df_index_folder_pair*)df_array_at(&all_cached, ci);
			const uint64_t ckey = df_item_key(cached->path);
			if (df_hash_get(&unique_keys, ckey, NULL))
			{
				continue;
			}
			if (!df_collection_includes_folder(&roots, &without_subfolders, cached->path))
			{
				continue;
			}
			bool under_failed = false;
			for (size_t fi = 0; fi < failed_enumerations.count; ++fi)
			{
				if (df_index_folder_contains_path(*(const dd_string*)df_array_at(&failed_enumerations, fi),
				                                  cached->path))
				{
					under_failed = true;
					break;
				}
			}
			if (!under_failed)
			{
				dd_string* slot = (dd_string*)df_array_push(&stale_cached_folders);
				if (slot != NULL)
				{
					*slot = cached->path;
				}
			}
		}

		df_index_items_erase(&self->items,
		                     (dd_view_string){(const dd_string*)stale_cached_folders.p, stale_cached_folders.count});
		df_array_free(&stale_cached_folders);

		self->stats.media_item_count = count;
		self->stats.index_item_count = indexed_count;
		self->stats.picture_item_count = picture_count;
		self->stats.video_item_count = video_count;

		if (df_async_mode_now() == DF_ASYNC_THREADS || df_async_test_database() != NULL)
		{
			df_array* cached_items = (df_array*)dd_alloc(df_alloc(), sizeof *cached_items);
			if (cached_items != NULL)
			{
				df_array_init(cached_items, sizeof(dd_string));
				(void)df_index_state_all_indexed_items(self, cached_items);
				/* Refused, the list is released: the database is not cleaned by this pass. */
				(void)df_async_post_owned(DF_QUEUE_DATABASE, db_clean_task, cached_items, db_clean_release);
			}
		}
	}

	if (!df_cancelled(cancel, cancel_gen))
	{
		for (size_t ci = 0; ci < all_cached.count; ++ci)
		{
			const df_index_folder_pair* cached = (const df_index_folder_pair*)df_array_at(&all_cached, ci);
			if (cached->folder == NULL)
			{
				continue;
			}
			const uint64_t ckey = df_item_key(cached->path);
			const bool member = df_hash_get(&unique_keys, ckey, NULL);
			const bool excl = df_hash_get(&excluded_folders, ckey, NULL);
			if (cached->folder->is_in_collection != member || cached->folder->is_excluded != excl)
			{
				if (update_folder_membership(self, cached->path, true, member, true, excl) &&
				    cached->folder->is_in_collection != member)
				{
					membership_changed = true;
				}
			}
		}
	}

	df_index_folder_pair_array_free(&all_cached);

	const bool publish = !df_cancelled(cancel, cancel_gen) || sys_atomic_load_u32(&self->folders_indexed) == 0;
	if (publish)
	{
		self->stats.index_folder_count = (int32_t)unique_folder_paths.count;
		const df_folder_set* next_distinct = df_folder_set_make(
			(dd_view_string){(const dd_string*)unique_folder_paths.p, unique_folder_paths.count});
		if (next_distinct != NULL)
		{
			sys_mutex_lock_exclusive(&self->summary_rw);
			const df_folder_set* old_distinct = self->summary.distinct_folders;
			self->summary.distinct_folders = next_distinct;
			sys_mutex_unlock_exclusive(&self->summary_rw);
			df_folder_set_release(old_distinct);
		}
	}

	df_array prime_paths;
	df_array_init(&prime_paths, sizeof(dd_string));
	for (size_t i = 0; i < roots.folders.count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&prime_paths);
		if (slot != NULL)
		{
			*slot = *(const dd_string*)df_array_at(&roots.folders, i);
		}
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const dd_block* drives_block = NULL;
	if (sys_drives_scan(&scratch, &pack, &drives_block, NULL) == DD_OK && drives_block != NULL)
	{
		size_t drive_count = 0;
		const sys_drive* drives = sys_drives_entries(drives_block, &drive_count);
		for (size_t i = 0; i < drive_count; ++i)
		{
			const dd_string dname = dd_block_string(drives_block, drives[i].name);
			if (dname.len > 0)
			{
				dd_string* slot = (dd_string*)df_array_push(&prime_paths);
				if (slot != NULL)
				{
					*slot = df_intern(dname);
				}
			}
		}
		dd_block_free(drives_block, df_alloc());
	}
	dd_arena_free(&scratch);

	const df_folder_set* next_prime = df_folder_set_make(
		(dd_view_string){(const dd_string*)prime_paths.p, prime_paths.count});
	df_array_free(&prime_paths);

	sys_mutex_lock_exclusive(&self->summary_rw);
	const df_folder_set* old_prime = self->summary.distinct_prime_folders;
	if (next_prime != NULL)
	{
		self->summary.distinct_prime_folders = next_prime;
	}
	const df_index_histograms* old_hist = NULL;
	if (publish && histograms != NULL)
	{
		old_hist = self->summary.histograms;
		self->summary.histograms = histograms;
		histograms = NULL;
	}
	sys_mutex_unlock_exclusive(&self->summary_rw);

	df_folder_set_release(old_prime);
	df_index_histograms_release(old_hist);
	df_index_histograms_release(histograms);

	if (!df_cancelled(cancel, cancel_gen) && (contents_changed || membership_changed))
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
	}

	sys_atomic_store_u32(&self->folders_indexed, 1);

	df_hash_free(&excluded_folders);
	df_hash_free(&counted);
	df_hash_free(&revisited);
	df_array_free(&failed_enumerations);
	df_hash_free(&unique_keys);
	df_array_free(&unique_folder_paths);
	df_array_free(&folders);
	df_array_free(&without_subfolders);
	df_index_roots_free(&roots);
	df_scan_io_permit_release(&permit);
	sys_atomic_add_u32(&self->detecting, UINT32_MAX);
}

/* ---- Scan requests and batch scanning ------------------------------------------------------------------------ */

static df_item_scan_request make_scan_request(const df_item* read_item, df_item* claim_item, bool load_thumbnail)
{
	LD_CHECK(df_is_ui_thread());
	const df_item* item = claim_item != NULL ? claim_item : read_item;
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	const dd_string interned_path = df_intern(path);
	const bool is_folder = df_item_is_folder(item);
	const bool has_thumb = item_has_thumb_flag(item);
	const bool thumbnail_needed = load_thumbnail && !is_folder && df_item_should_load_thumbnail(item, has_thumb);
	const uint64_t thumbnail_generation = thumbnail_needed && claim_item != NULL
	                                          ? df_item_begin_thumbnail_load(claim_item)
	                                          : 0;

	df_item_scan_request r;
	r.item_key = item->key;
	r.path = interned_path;
	r.folder = item->folder != NULL ? item->folder->path : df_intern(sys_path_folder(interned_path));
	r.file_type = item->ft;
	r.is_folder = is_folder;
	r.load_thumbnail = load_thumbnail && !is_folder;
	r.thumbnail_needed = thumbnail_needed;
	r.had_thumbnail = has_thumb;
	r.thumbnail_generation = thumbnail_generation;
	r.handoff = DF_SURFACE_HANDOFF_NONE;
	return r;
}

df_item_scan_request df_index_state_make_scan_request(const df_item* item, bool load_thumbnail)
{
	return make_scan_request(item, NULL, load_thumbnail);
}

static dd_status make_scan_requests(const df_item_set* read_items, df_item_set* claim_items, bool load_thumbnails,
                                    df_array* out_requests)
{
	LD_CHECK(df_is_ui_thread());
	const df_item_set* items = claim_items != NULL ? claim_items : read_items;
	const dd_status st = df_array_reserve(out_requests, out_requests->count + items->items.count);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < items->items.count; ++i)
	{
		df_item* claim_item = claim_items != NULL ? df_array_at(&claim_items->items, i) : NULL;
		const df_item* read_item = claim_items == NULL ? df_item_set_at(read_items, i) : NULL;
		df_item_scan_request* slot = (df_item_scan_request*)df_array_push(out_requests);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = make_scan_request(read_item, claim_item, load_thumbnails);
	}
	return DD_OK;
}

bool df_index_state_scan_items(df_index_state* self, df_item_set* items, bool load_thumbs,
                               bool refresh_from_file_system, bool only_if_needed, bool scan_if_offline,
                               const df_cancel* cancel, uint32_t cancel_gen, bool force)
{
	df_array requests;
	df_array_init(&requests, sizeof(df_item_scan_request));
	if (make_scan_requests(NULL, items, load_thumbs, &requests) != DD_OK)
	{
		df_array_free(&requests);
		return false;
	}
	const bool res = df_index_state_scan_requests(self, &requests, refresh_from_file_system, only_if_needed,
	                                              scan_if_offline, cancel, cancel_gen, force);
	df_array_free(&requests);
	return res;
}

typedef struct df_scan_folder_group
{
	dd_string folder;
	df_array indices; /* size_t */
} df_scan_folder_group;

typedef struct df_folder_summary_update
{
	uint64_t item_key;
	dd_string folder;
	const df_index_folder* info; /* retained */
	uint64_t total_count;
	uint64_t total_size;
} df_folder_summary_update;

typedef struct df_folder_updates_msg
{
	df_array updates; /* df_folder_summary_update */
} df_folder_updates_msg;

static void folder_updates_msg_release(void* block)
{
	df_folder_updates_msg* msg = (df_folder_updates_msg*)block;
	for (size_t i = 0; i < msg->updates.count; ++i)
	{
		const df_folder_summary_update* u = (const df_folder_summary_update*)df_array_at(&msg->updates, i);
		df_index_folder_release(u->info);
	}
	df_array_free(&msg->updates);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void folder_updates_ui_task(void* block)
{
	df_folder_updates_msg* msg = (df_folder_updates_msg*)block;
	df_view_state* vs = df_view_state_instance();
	bool layout_changed = false;
	for (size_t i = 0; i < msg->updates.count; ++i)
	{
		const df_folder_summary_update* u = (const df_folder_summary_update*)df_array_at(&msg->updates, i);
		df_listing* listing = NULL;
		bool in_test_set = false;
		df_item* item = find_live_item_ex(u->item_key, &listing, &in_test_set);
		if (item != NULL && df_item_is_folder(item) && item->folder != NULL &&
		    df_text_ieq(item->folder->path, u->folder))
		{
			layout_changed = rebind_live_folder_item(item, listing, in_test_set, u->info, u->total_count,
			                                         u->total_size) ||
			                 layout_changed;
		}
		if (vs != NULL)
		{
			update_item_set_folder_entry(&vs->selected, u->item_key, u->folder, u->info, u->total_count, u->total_size);
			update_item_set_folder_entry(&vs->search_items, u->item_key, u->folder, u->info, u->total_count,
			                             u->total_size);
			update_item_set_folder_entry(&vs->display_items, u->item_key, u->folder, u->info, u->total_count,
			                             u->total_size);
		}
	}
	if (layout_changed)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
	}
	folder_updates_msg_release(msg);
}

typedef struct df_completed_thumb
{
	uint64_t item_key;
	dd_string path;
	uint64_t generation;
} df_completed_thumb;

typedef struct df_updated_item_ref
{
	uint64_t item_key;
	dd_string path;
} df_updated_item_ref;

typedef struct df_scan_complete_ui_msg
{
	df_index_state* self;
	df_array completed;     /* df_completed_thumb */
	df_array updated_items; /* df_updated_item_ref */
	df_ui_parcel parcel;    /* the delivery that takes the tiles out of loading */
} df_scan_complete_ui_msg;

static void scan_complete_ui_msg_release(void* block)
{
	df_scan_complete_ui_msg* msg = (df_scan_complete_ui_msg*)block;
	df_array_free(&msg->completed);
	df_array_free(&msg->updated_items);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void scan_complete_ui_task(void* block)
{
	df_scan_complete_ui_msg* msg = (df_scan_complete_ui_msg*)block;
	df_view_state* vs = df_view_state_instance();

	for (size_t i = 0; i < msg->completed.count; ++i)
	{
		const df_completed_thumb* c = (const df_completed_thumb*)df_array_at(&msg->completed, i);
		df_item* current_item = find_live_item(c->item_key);
		if (current_item != NULL && item_matches_path(current_item, c->path) &&
		    df_item_is_current_thumbnail_load(current_item, c->generation))
		{
			df_item_set_thumbnail_state(current_item, DF_THUMBNAIL_LOADING, false);
			df_item_stage_thumbnail_surface(current_item, false);
		}
		else
		{
			df_thumbnail_perf()->scan_completions_stale++;
		}
	}

	bool layout_changed = false;
	for (size_t i = 0; i < msg->updated_items.count; ++i)
	{
		const df_updated_item_ref* u = (const df_updated_item_ref*)df_array_at(&msg->updated_items, i);
		df_listing* listing = NULL;
		bool in_test_set = false;
		df_item* current_item = find_live_item_ex(u->item_key, &listing, &in_test_set);
		if (current_item == NULL || !item_matches_path(current_item, u->path))
		{
			continue;
		}
		const df_index_folder* folder = df_index_items_find(&msg->self->items, sys_path_folder(u->path));
		if (folder != NULL)
		{
			const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(u->path));
			if (file != NULL)
			{
				layout_changed = rebind_live_item(current_item, listing, in_test_set, folder, file) || layout_changed;
				update_item_set_entry(&vs->selected, u->item_key, u->path, folder, file);
				update_item_set_entry(&vs->search_items, u->item_key, u->path, folder, file);
				update_item_set_entry(&vs->display_items, u->item_key, u->path, folder, file);
			}
			df_index_folder_release(folder);
		}
	}

	if (layout_changed)
	{
		df_index_state_invalidate_view(msg->self, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
	}

	scan_complete_ui_msg_release(msg);
}

static void scan_complete_parcel_ui(df_ui_parcel* parcel)
{
	scan_complete_ui_task((uint8_t*)parcel - offsetof(df_scan_complete_ui_msg, parcel));
}

bool df_index_state_scan_requests(df_index_state* self, const df_array* requests, bool refresh_from_file_system,
                                  bool only_if_needed, bool scan_if_offline, const df_cancel* cancel,
                                  uint32_t cancel_gen, bool force)
{
	bool metadata_refresh_needed = false;
	df_array updated_items;
	df_array_init(&updated_items, sizeof(df_updated_item_ref));

	const uint64_t t0 = sys_monotonic_ns();
	sys_atomic_add_u32(&self->scanning_items, 1);

	df_scan_io_permit permit;
	if (!df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, false, &permit))
	{
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
		df_array_free(&updated_items);
		return false;
	}

	df_array groups;
	df_array_init(&groups, sizeof(df_scan_folder_group));
	df_hash group_by_key;
	df_hash_init(&group_by_key);

	for (size_t i = 0; i < requests->count; ++i)
	{
		const df_item_scan_request* r = (const df_item_scan_request*)df_array_at(requests, i);
		if (r->is_folder)
		{
			continue;
		}
		const uint64_t fk = df_item_key(r->folder);
		uint64_t gidx = 0;
		df_scan_folder_group* grp = NULL;
		if (df_hash_get(&group_by_key, fk, &gidx))
		{
			grp = (df_scan_folder_group*)df_array_at(&groups, (size_t)gidx);
		}
		else
		{
			const size_t nidx = groups.count;
			grp = (df_scan_folder_group*)df_array_push(&groups);
			if (grp != NULL)
			{
				grp->folder = r->folder;
				df_array_init(&grp->indices, sizeof(size_t));
				(void)df_hash_put(&group_by_key, fk, (uint64_t)nidx);
			}
		}
		if (grp != NULL)
		{
			size_t* idx_slot = (size_t*)df_array_push(&grp->indices);
			if (idx_slot != NULL)
			{
				*idx_slot = i;
			}
		}
	}

	const int64_t now = sys_utc_now();
	df_db_write_batch writes;
	df_db_write_batch_init(&writes, self);

	for (size_t gi = 0; gi < groups.count; ++gi)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}
		const df_scan_folder_group* grp = (const df_scan_folder_group*)df_array_at(&groups, gi);
		const df_validate_folder_result node = df_index_state_validate_folder(self, grp->folder,
		                                                                      refresh_from_file_system, now);
		if (node.folder == NULL)
		{
			continue;
		}

		if (refresh_from_file_system && sys_atomic_load_u32(&self->has_face_restamps) != 0)
		{
			df_array restamp_paths;
			df_array_init(&restamp_paths, sizeof(dd_string));
			for (size_t ii = 0; ii < grp->indices.count; ++ii)
			{
				const size_t ridx = *(const size_t*)df_array_at(&grp->indices, ii);
				const df_item_scan_request* req = (const df_item_scan_request*)df_array_at(requests, ridx);
				dd_string* ps = (dd_string*)df_array_push(&restamp_paths);
				if (ps != NULL)
				{
					*ps = req->path;
				}
			}
			spend_face_restamps(self, node.folder,
			                    (dd_view_string){(const dd_string*)restamp_paths.p, restamp_paths.count});
			df_array_free(&restamp_paths);
		}

		for (size_t ii = 0; ii < grp->indices.count; ++ii)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}
			const size_t ridx = *(const size_t*)df_array_at(&grp->indices, ii);
			const df_item_scan_request* req = (const df_item_scan_request*)df_array_at(requests, ridx);

			if (!only_if_needed || req->thumbnail_needed)
			{
				const df_index_file* found_file = df_index_folder_find_file(node.folder, sys_path_file_name(req->path));
				const bool is_new = (found_file == NULL);
				const bool metadata_scan_wanted = is_new || force ||
				                                  df_needs_scan_impl(node.folder, found_file, false, scan_if_offline);
				const bool scan_possible = metadata_scan_wanted || req->thumbnail_needed;
				const int64_t scanned_before = is_new ? 0 : found_file->metadata_scanned;

				df_index_state_scan_item(self, node.folder, req->path, req->load_thumbnail, req->thumbnail_needed,
				                         req->had_thumbnail, scan_if_offline, req->item_key, true, req->file_type,
				                         force, false, false, &writes, req->thumbnail_generation);

				if (metadata_scan_wanted)
				{
					const df_index_folder* after_folder = df_index_items_find(&self->items, grp->folder);
					if (after_folder != NULL)
					{
						const df_index_file* found_after = df_index_folder_find_file(after_folder,
						                                                             sys_path_file_name(req->path));
						if (found_after != NULL && found_after->metadata_scanned != scanned_before)
						{
							metadata_refresh_needed = true;
						}
						df_index_folder_release(after_folder);
					}
				}

				if (scan_possible || node.was_updated)
				{
					df_updated_item_ref* u = (df_updated_item_ref*)df_array_push(&updated_items);
					if (u != NULL)
					{
						u->item_key = req->item_key;
						u->path = req->path;
					}
				}
			}
		}

		df_db_write_batch_flush(&writes);
		df_index_folder_release(node.folder);
	}

	df_db_write_batch_free(&writes);
	for (size_t gi = 0; gi < groups.count; ++gi)
	{
		df_scan_folder_group* grp = (df_scan_folder_group*)df_array_at(&groups, gi);
		df_array_free(&grp->indices);
	}
	df_hash_free(&group_by_key);
	df_array_free(&groups);

	df_folder_updates_msg* folder_msg = (df_folder_updates_msg*)dd_alloc(df_alloc(), sizeof *folder_msg);
	if (folder_msg != NULL)
	{
		df_array_init(&folder_msg->updates, sizeof(df_folder_summary_update));
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 4096);
		const dd_arena_mark mark = dd_arena_save(&scratch);
		sys_cancel sc;
		memset(&sc, 0, sizeof sc);

		for (size_t i = 0; i < requests->count; ++i)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}
			const df_item_scan_request* req = (const df_item_scan_request*)df_array_at(requests, i);
			if (!req->is_folder)
			{
				continue;
			}
			const df_validate_folder_result node = df_index_state_validate_folder(self, req->folder,
			                                                                      refresh_from_file_system, now);
			if (node.folder == NULL)
			{
				continue;
			}
			metadata_refresh_needed = metadata_refresh_needed || node.was_updated;
			sys_summary summary;
			memset(&summary, 0, sizeof summary);
			(void)sys_folder_summary(req->folder, df_setting()->show_hidden, &sc, &scratch, &summary, NULL);
			dd_arena_restore(&scratch, mark);

			df_folder_summary_update* u = (df_folder_summary_update*)df_array_push(&folder_msg->updates);
			if (u != NULL)
			{
				u->item_key = req->item_key;
				u->folder = req->folder;
				u->info = node.folder;
				u->total_count = summary.files;
				u->total_size = summary.bytes;
			}
			else
			{
				df_index_folder_release(node.folder);
			}
		}

		dd_arena_free(&scratch);

		if (folder_msg->updates.count > 0)
		{
			/* Refused, the summaries are released: the folder sizes are not updated here. */
			(void)df_ui_post_owned(folder_updates_ui_task, folder_msg, folder_updates_msg_release);
		}
		else
		{
			df_array_free(&folder_msg->updates);
			dd_free(df_alloc(), folder_msg, sizeof *folder_msg);
		}
	}

	df_scan_io_permit_release(&permit);
	sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
	self->stats.scan_items_ms = (int32_t)((sys_monotonic_ns() - t0) / 1000000u);

	df_array completed;
	df_array_init(&completed, sizeof(df_completed_thumb));
	for (size_t i = 0; i < requests->count; ++i)
	{
		const df_item_scan_request* req = (const df_item_scan_request*)df_array_at(requests, i);
		if (req->thumbnail_needed)
		{
			df_completed_thumb* c = (df_completed_thumb*)df_array_push(&completed);
			if (c != NULL)
			{
				c->item_key = req->item_key;
				c->path = req->path;
				c->generation = req->thumbnail_generation;
			}
		}
	}

	if (completed.count > 0 || updated_items.count > 0)
	{
		df_scan_complete_ui_msg* msg = (df_scan_complete_ui_msg*)dd_alloc(df_alloc(), sizeof *msg);
		if (msg != NULL)
		{
			msg->self = self;
			msg->completed = completed;
			msg->updated_items = updated_items;
			/* A parcel, never refused: only its delivery takes the tiles out of loading, and nothing asks again. */
			df_ui_post_parcel(&msg->parcel, scan_complete_parcel_ui);
		}
		else
		{
			df_array_free(&completed);
			df_array_free(&updated_items);
		}
	}
	else
	{
		df_array_free(&completed);
		df_array_free(&updated_items);
	}

	if (metadata_refresh_needed)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
	}

	return metadata_refresh_needed;
}

void df_index_state_scan_folder(df_index_state* self, dd_string folder_path, const df_index_folder* folder)
{
	for (size_t i = 0; i < folder->file_count; ++i)
	{
		const df_index_file* f = &folder->files[i];
		df_index_state_scan_item(self, folder, df_index_combine_interned(folder_path, df_interned_text(f->name)), false,
		                         false, false, false, 0, false, f->ft, false, true, true, NULL, 0);
	}

	for (size_t ci = 0; ci < folder->child_count; ++ci)
	{
		df_index_state_queue_scan_folder(self, df_index_combine_interned(folder_path, folder->children[ci]));
	}
}

bool df_index_state_scan_folder_path(df_index_state* self, dd_string folder_path, bool mark_is_indexed,
                                     int64_t timestamp)
{
	sys_atomic_add_u32(&self->scanning_items, 1);
	df_scan_io_permit permit;
	if (!df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, false, &permit))
	{
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
		return false;
	}

	const df_validate_folder_result node = df_index_state_validate_folder(self, folder_path, true, timestamp);

	if (node.deferred)
	{
		df_index_state_queue_deferred_validation(self, folder_path, true);
		df_index_folder_release(node.folder);
		df_scan_io_permit_release(&permit);
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
		return false;
	}

	if (node.folder == NULL)
	{
		df_scan_io_permit_release(&permit);
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
		return false;
	}

	(void)update_folder_membership(self, folder_path, true, mark_is_indexed, false, false);
	df_index_state_scan_folder(self, folder_path, node.folder);

	if (mark_is_indexed && node.was_updated)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
	}

	const bool was_updated = node.was_updated;
	df_index_folder_release(node.folder);
	df_scan_io_permit_release(&permit);
	sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
	return was_updated;
}

/* ---- Write claims and modified scans ------------------------------------------------------------------------- */

static df_cancel g_scan_listed_cancel = {0};

typedef struct df_scan_requests_msg
{
	df_index_state* self;
	df_array requests; /* df_item_scan_request */
	uint32_t cancel_gen;
	bool force;
} df_scan_requests_msg;

static void scan_requests_msg_release(void* block)
{
	df_scan_requests_msg* msg = (df_scan_requests_msg*)block;
	df_array_free(&msg->requests);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void scan_listed_items_task(void* block)
{
	df_scan_requests_msg* msg = (df_scan_requests_msg*)block;
	if (df_index_state_scan_requests(msg->self, &msg->requests, false, false, false, &g_scan_listed_cancel,
	                                 msg->cancel_gen, false))
	{
		df_index_state_invalidate_view(msg->self, DF_VIEW_INVALID_PRESENCE);
	}
	scan_requests_msg_release(msg);
}

void df_index_state_queue_scan_listed_items(df_index_state* self, const df_item_set* listed_items)
{
	const uint32_t gen = df_cancel_begin(&g_scan_listed_cancel);
	df_scan_requests_msg* msg = (df_scan_requests_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	msg->self = self;
	df_array_init(&msg->requests, sizeof(df_item_scan_request));
	msg->cancel_gen = gen;
	msg->force = false;

	if (make_scan_requests(listed_items, NULL, false, &msg->requests) != DD_OK)
	{
		df_array_free(&msg->requests);
		dd_free(df_alloc(), msg, sizeof *msg);
	}
	else
	{
		/* Refused, the requests are released: these items are not scanned by this listing. */
		(void)df_async_post_owned(DF_QUEUE_SCAN_FOLDER, scan_listed_items_task, msg, scan_requests_msg_release);
	}
}

void df_index_state_claim_for_write(df_index_state* self, dd_view_string paths)
{
	LD_CHECK(df_is_ui_thread());
	for (size_t i = 0; i < paths.len; ++i)
	{
		const uint64_t k = df_item_key(paths.p[i]);
		uint64_t idx = 0;
		if (df_hash_get(&self->write_claims_by_key, k, &idx))
		{
			df_write_claim* c = (df_write_claim*)df_array_at(&self->write_claims, (size_t)idx);
			c->count++;
		}
		else
		{
			const size_t nidx = self->write_claims.count;
			df_write_claim* c = (df_write_claim*)df_array_push(&self->write_claims);
			if (c != NULL)
			{
				c->key = k;
				c->path = df_intern(paths.p[i]);
				c->count = 1;
				(void)df_hash_put(&self->write_claims_by_key, k, (uint64_t)nidx);
			}
		}
	}
}

void df_index_state_release_write_claim(df_index_state* self, dd_view_string paths)
{
	LD_CHECK(df_is_ui_thread());
	bool erased = false;
	for (size_t i = 0; i < paths.len; ++i)
	{
		const uint64_t k = df_item_key(paths.p[i]);
		uint64_t idx = 0;
		if (!df_hash_get(&self->write_claims_by_key, k, &idx))
		{
			continue;
		}
		df_write_claim* c = (df_write_claim*)df_array_at(&self->write_claims, (size_t)idx);
		if (--c->count <= 0)
		{
			c->count = 0;
			erased = true;
		}
	}

	if (erased)
	{
		size_t wi = 0;
		for (size_t i = 0; i < self->write_claims.count; ++i)
		{
			const df_write_claim* c = (const df_write_claim*)df_array_at(&self->write_claims, i);
			if (c->count > 0)
			{
				if (wi != i)
				{
					*(df_write_claim*)df_array_at(&self->write_claims, wi) = *c;
				}
				wi++;
			}
		}
		self->write_claims.count = wi;
		df_hash_clear(&self->write_claims_by_key);
		for (size_t i = 0; i < self->write_claims.count; ++i)
		{
			const df_write_claim* c = (const df_write_claim*)df_array_at(&self->write_claims, i);
			(void)df_hash_put(&self->write_claims_by_key, c->key, (uint64_t)i);
		}
	}

	if (df_item_set_is_empty(&self->deferred_modified_scans))
	{
		return;
	}

	df_item_set still_claimed;
	df_item_set_init(&still_claimed);
	df_item_set ready;
	df_item_set_init(&ready);

	for (size_t i = 0; i < self->deferred_modified_scans.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&self->deferred_modified_scans, i);
		if (df_hash_get(&self->write_claims_by_key, item->key, NULL))
		{
			(void)df_item_set_add(&still_claimed, item);
		}
		else
		{
			(void)df_item_set_add(&ready, item);
		}
	}

	df_item_set_free(&self->deferred_modified_scans);
	self->deferred_modified_scans = still_claimed;

	if (!df_item_set_is_empty(&ready))
	{
		df_index_state_queue_scan_modified_items(self, &ready, true);
	}
	df_item_set_free(&ready);
}

static void scan_modified_items_task(void* block)
{
	df_scan_requests_msg* msg = (df_scan_requests_msg*)block;
	df_index_state_scan_requests(msg->self, &msg->requests, true, false, false, NULL, 0, msg->force);
	df_index_state_invalidate_view(msg->self, DF_VIEW_INVALID_INDEX_SUMMARY | DF_VIEW_INVALID_MEDIA_ELEMENTS |
	                                              DF_VIEW_INVALID_PRESENCE);
	scan_requests_msg_release(msg);
}

void df_index_state_queue_scan_modified_items(df_index_state* self, df_item_set* items_to_scan, bool force)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || items_to_scan == NULL)
	{
		return;
	}

	df_item_set* to_scan = items_to_scan;
	df_item_set unclaimed;
	df_item_set_init(&unclaimed);

	if (self->write_claims.count > 0)
	{
		for (size_t i = 0; i < items_to_scan->items.count; ++i)
		{
			const df_item* item = df_item_set_at(items_to_scan, i);
			if (df_hash_get(&self->write_claims_by_key, item->key, NULL))
			{
				(void)df_item_set_add(&self->deferred_modified_scans, item);
			}
			else
			{
				(void)df_item_set_add(&unclaimed, item);
			}
		}
		if (df_item_set_is_empty(&unclaimed))
		{
			df_item_set_free(&unclaimed);
			return;
		}
		to_scan = &unclaimed;
	}

	df_scan_requests_msg* msg = (df_scan_requests_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg != NULL)
	{
		msg->self = self;
		df_array_init(&msg->requests, sizeof(df_item_scan_request));
		msg->cancel_gen = 0;
		msg->force = force;
		if (make_scan_requests(NULL, to_scan, true, &msg->requests) != DD_OK)
		{
			df_array_free(&msg->requests);
			dd_free(df_alloc(), msg, sizeof *msg);
		}
		else
		{
			/* Refused, the requests are released: the modified items are not scanned here. */
			(void)df_async_post_owned(DF_QUEUE_SCAN_MODIFIED_ITEMS, scan_modified_items_task, msg,
			                          scan_requests_msg_release);
		}
	}

	df_item_set_free(&unclaimed);
}

/* ---- Visible thumbnail plan ---------------------------------------------------------------------------------- */

static uint32_t max_visible_decodes(void)
{
	return (uint32_t)df_index_state_thumbnail_decode_threads() * 2u;
}

int32_t df_index_state_thumbnail_decode_threads(void)
{
	const int32_t threads = (int32_t)(sys_cpu_count() / 4u);
	return df_clamp_i32(threads, 1, 4);
}

static void pump_visible_thumbnails(df_index_state* self);
static void replan_visible_thumbnails(df_index_state* self);

typedef struct df_index_ptr_payload
{
	df_index_state* self;
} df_index_ptr_payload;

static void pump_visible_thumbnails_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_index_ptr_payload))
	{
		return;
	}
	df_index_ptr_payload p;
	memcpy(&p, payload.p, sizeof p);
	pump_visible_thumbnails(p.self);
}

/* The caller has set pump_queued; a refused post clears it, so the next plan or finished decode posts again. */
static void post_visible_pump(df_index_state* self)
{
	df_index_ptr_payload p = {self};
	const dd_status status = df_async_post(DF_QUEUE_SCAN_DISPLAYED_ITEMS, pump_visible_thumbnails_task, DF_PAYLOAD(p));
	if (status != DD_OK)
	{
		sys_mutex_lock_exclusive(&self->visible_plan.mutex);
		self->visible_plan.pump_queued = false;
		sys_mutex_unlock_exclusive(&self->visible_plan.mutex);
		if (!df_app_is_closing())
		{
			df_log(df_cs("visible thumbnails"), dd_status_name(status));
		}
	}
}

static void count_dropped_thumbnail_requests(const df_array* unreached, size_t start_idx)
{
	size_t dropped = 0;
	for (size_t i = start_idx; i < unreached->count; ++i)
	{
		const df_item_scan_request* req = (const df_item_scan_request*)df_array_at(unreached, i);
		const df_item* item = find_live_item(req->item_key);
		if (item == NULL || (item->thumbnail_state & DF_THUMBNAIL_LOADING) == 0)
		{
			++dropped;
		}
	}
	df_thumbnail_perf()->plan_dropped += dropped;
}

static void release_visible_plan(df_index_state* self)
{
	df_array unreached;
	df_array_init(&unreached, sizeof(df_item_scan_request));
	size_t start_idx = 0;
	bool regroup = false;

	sys_mutex_lock_exclusive(&self->visible_plan.mutex);
	unreached = self->visible_plan.pending;
	start_idx = self->visible_plan.head;
	df_array_init(&self->visible_plan.pending, sizeof(df_item_scan_request));
	self->visible_plan.head = 0;

	if (self->visible_plan.regroup && self->visible_plan.taken == 0)
	{
		self->visible_plan.regroup = false;
		regroup = true;
	}
	sys_mutex_unlock_exclusive(&self->visible_plan.mutex);

	if (regroup)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT);
	}

	for (size_t i = start_idx; i < unreached.count; ++i)
	{
		const df_item_scan_request* req = (const df_item_scan_request*)df_array_at(&unreached, i);
		df_item* item = find_live_item(req->item_key);
		if (item != NULL && item_matches_path(item, req->path) &&
		    df_item_is_current_thumbnail_load(item, req->thumbnail_generation))
		{
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_LOADING, false);
		}
	}

	count_dropped_thumbnail_requests(&unreached, start_idx);
	df_array_free(&unreached);
}

static void replan_visible_thumbnails(df_index_state* self)
{
	df_thumbnail_perf()->plans++;
	release_visible_plan(self);
	df_index_state_extend_visible_thumbnails(self, &self->visible_plan_order);
}

/* Hands back the items a database query held, answered or not, so a source read may plan them. UI thread. Keyed
   alone, as the publication is: an item renamed since it asked is still handed back. */
static void end_db_thumbnail_queries(const df_array* requests)
{
	for (size_t i = 0; i < requests->count; ++i)
	{
		const df_thumbnail_request* r = (const df_thumbnail_request*)df_array_at(requests, i);
		df_item* item = find_live_item(r->item_key);
		if (item != NULL)
		{
			df_item_set_db_thumbnail_query_in_flight(item, false);
		}
	}
}

/* A lost query hands its items back on the UI thread, where the post that lost it ran; lost on another thread, the
   app is closing and the items go with it. */
static void end_lost_db_thumbnail_queries(const df_array* requests)
{
	if (df_is_ui_thread() && !df_app_is_closing())
	{
		end_db_thumbnail_queries(requests);
	}
}

typedef struct df_load_visible_db_msg
{
	df_index_state* self;
	df_array requests; /* df_thumbnail_request */
	df_ui_parcel parcel;
} df_load_visible_db_msg;

static void load_visible_db_msg_free(df_load_visible_db_msg* msg)
{
	df_array_free(&msg->requests);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void load_visible_db_msg_release(void* block)
{
	df_load_visible_db_msg* msg = (df_load_visible_db_msg*)block;
	end_lost_db_thumbnail_queries(&msg->requests);
	load_visible_db_msg_free(msg);
}

static void load_visible_ui_task(void* block)
{
	df_load_visible_db_msg* msg = (df_load_visible_db_msg*)block;
	df_index_state* self = msg->self;

	/* The answers were published ahead of this; what was not answered - the database short of memory, say - is
	   handed back here, before the replan, so it is read from source. */
	end_db_thumbnail_queries(&msg->requests);

	df_array answered;
	df_array_init(&answered, sizeof(uint64_t));
	df_item_set offline_answered;
	df_item_set_init(&offline_answered);

	for (size_t i = 0; i < msg->requests.count; ++i)
	{
		const df_thumbnail_request* r = (const df_thumbnail_request*)df_array_at(&msg->requests, i);
		const df_item* item = find_live_item(r->item_key);
		if (item != NULL && item_matches_path(item, r->path) && (item->flags & DF_ITEM_VISIBLE) != 0)
		{
			uint64_t* slot = (uint64_t*)df_array_push(&answered);
			if (slot != NULL)
			{
				*slot = item->key;
			}
			if (df_item_should_load_shell_thumbnail(item, item_has_thumb_flag(item)))
			{
				(void)df_item_set_add(&offline_answered, item);
			}
		}
	}

	df_index_state_queue_stage_thumbnails(self, &answered);
	df_array_free(&answered);

	if (self->visible_plan_owner != NULL)
	{
		replan_visible_thumbnails(self);
	}

	if (!df_item_set_is_empty(&offline_answered))
	{
		df_index_state_queue_scan_offline_thumbnails(self, &offline_answered, true, DF_VIEW_INVALID_VIEW_REDRAW);
	}
	df_item_set_free(&offline_answered);

	load_visible_db_msg_free(msg);
}

static void load_visible_parcel_ui(df_ui_parcel* parcel)
{
	load_visible_ui_task((df_load_visible_db_msg*)((uint8_t*)parcel - offsetof(df_load_visible_db_msg, parcel)));
}

static void load_visible_db_task(void* block)
{
	df_load_visible_db_msg* msg = (df_load_visible_db_msg*)block;
	df_database* db = df_app_database();
	if (db != NULL)
	{
		df_database_load_thumbnails(db, msg->self, &msg->requests);
	}

	df_ui_post_parcel(&msg->parcel, load_visible_parcel_ui);
}

/* Takes requests. A query the database cannot take - its queue full, or no memory for the message - hands its items
   back at once. */
static void ask_database_for_visible(df_index_state* self, df_array* requests)
{
	df_load_visible_db_msg* msg = NULL;
	if (requests->count != 0)
	{
		msg = (df_load_visible_db_msg*)dd_alloc(df_alloc(), sizeof *msg);
	}
	if (msg == NULL)
	{
		end_db_thumbnail_queries(requests);
		df_array_free(requests);
		return;
	}
	msg->self = self;
	msg->requests = *requests;
	df_array_init(requests, sizeof(df_thumbnail_request));

	/* Refused, the release hands the items back. */
	(void)df_async_post_owned(DF_QUEUE_DATABASE, load_visible_db_task, msg, load_visible_db_msg_release);
}

void df_index_state_load_visible_thumbnails(df_index_state* self, const void* owner, const df_array* ordered_items)
{
	LD_CHECK(df_is_ui_thread());

	df_array db_requests;
	df_array_init(&db_requests, sizeof(df_thumbnail_request));
	df_item_set offline;
	df_item_set_init(&offline);

	for (size_t i = 0; i < ordered_items->count; ++i)
	{
		const uint64_t key = *(const uint64_t*)df_array_at(ordered_items, i);
		df_item* item = find_live_item(key);
		if (item == NULL)
		{
			continue;
		}
		const uint64_t gen = df_item_begin_db_thumbnail_query(item);
		if (gen != 0)
		{
			/* Held only once it is asked: an item that could not be is read from source. */
			df_thumbnail_request* slot = (df_thumbnail_request*)df_array_push(&db_requests);
			if (slot != NULL)
			{
				*slot = df_database_make_thumbnail_request(item, gen);
				df_item_set_db_thumbnail_query_in_flight(item, true);
			}
		}
		else if (df_item_should_load_shell_thumbnail(item, item_has_thumb_flag(item)))
		{
			(void)df_item_set_add(&offline, item);
		}
	}

	/* Asked before the plan, which leaves out what the database holds and so reads what it could not take. */
	ask_database_for_visible(self, &db_requests);

	df_index_state_plan_visible_thumbnails(self, owner, ordered_items);

	if (!df_item_set_is_empty(&offline))
	{
		df_index_state_queue_scan_offline_thumbnails(self, &offline, true, DF_VIEW_INVALID_VIEW_REDRAW);
	}
	df_item_set_free(&offline);
}

void df_index_state_plan_visible_thumbnails(df_index_state* self, const void* owner, const df_array* ordered_items)
{
	LD_CHECK(df_is_ui_thread());
	self->visible_plan_owner = owner;
	(void)df_array_copy(&self->visible_plan_order, ordered_items);
	replan_visible_thumbnails(self);
}

void df_index_state_clear_visible_thumbnails(df_index_state* self, const void* owner)
{
	LD_CHECK(df_is_ui_thread());
	if (owner != self->visible_plan_owner)
	{
		return;
	}
	self->visible_plan_owner = NULL;
	df_array_clear(&self->visible_plan_order);
	release_visible_plan(self);
}

void df_index_state_extend_visible_thumbnails(df_index_state* self, const df_array* ordered_items)
{
	LD_CHECK(df_is_ui_thread());
	const df_surface_handoff handoff = df_yuv_textures_allowed() ? DF_SURFACE_HANDOFF_PLANAR
	                                                             : DF_SURFACE_HANDOFF_PACKED;

	df_array added;
	df_array_init(&added, sizeof(df_item_scan_request));

	for (size_t i = 0; i < ordered_items->count; ++i)
	{
		const uint64_t key = *(const uint64_t*)df_array_at(ordered_items, i);
		df_item* item = find_live_item(key);
		if (item == NULL)
		{
			continue;
		}
		if (self->write_claims.count > 0 && df_hash_get(&self->write_claims_by_key, item->key, NULL))
		{
			continue;
		}
		if (!df_item_should_load_thumbnail(item, item_has_thumb_flag(item)))
		{
			continue;
		}
		df_item_scan_request* slot = (df_item_scan_request*)df_array_push(&added);
		if (slot != NULL)
		{
			*slot = make_scan_request(NULL, item, true);
			slot->handoff = handoff;
		}
	}

	if (added.count == 0)
	{
		df_array_free(&added);
		return;
	}

	df_thumbnail_perf()->plan_requests += added.count;
	bool queue_pump = false;

	sys_mutex_lock_exclusive(&self->visible_plan.mutex);
	(void)df_array_append(&self->visible_plan.pending, df_array_bytes(&added));
	const uint32_t queued_count = (uint32_t)(self->visible_plan.pending.count - self->visible_plan.head);
	df_perf_max_u32(&df_thumbnail_perf()->plan_peak, queued_count);
	queue_pump = !self->visible_plan.pump_queued;
	self->visible_plan.pump_queued = true;
	sys_mutex_unlock_exclusive(&self->visible_plan.mutex);

	df_array_free(&added);

	if (queue_pump)
	{
		post_visible_pump(self);
	}
}

static void release_visible_decode(df_index_state* self, size_t bytes)
{
	bool queue_pump = false;

	sys_mutex_lock_exclusive(&self->visible_plan.mutex);
	if (self->visible_plan.decodes > 0)
	{
		--self->visible_plan.decodes;
	}
	if (self->visible_plan.decode_bytes >= bytes)
	{
		self->visible_plan.decode_bytes -= bytes;
	}
	else
	{
		self->visible_plan.decode_bytes = 0;
	}
	if (!self->visible_plan.pump_queued && self->visible_plan.head < self->visible_plan.pending.count)
	{
		self->visible_plan.pump_queued = true;
		queue_pump = true;
	}
	sys_mutex_unlock_exclusive(&self->visible_plan.mutex);

	if (queue_pump)
	{
		post_visible_pump(self);
	}
}

typedef struct df_complete_visible_ui_payload
{
	df_index_state* self;
	uint64_t item_key;
	dd_string path;
	uint64_t generation;
	bool regroup;
	bool republish;
} df_complete_visible_ui_payload;

typedef struct df_complete_visible_ui_msg
{
	df_complete_visible_ui_payload p;
	df_ui_parcel parcel; /* the delivery that takes the tile out of loading */
} df_complete_visible_ui_msg;

static void complete_visible_ui(df_complete_visible_ui_payload p)
{
	df_view_state* vs = df_view_state_instance();
	df_listing* listing = NULL;
	bool in_test_set = false;
	df_item* item = find_live_item_ex(p.item_key, &listing, &in_test_set);
	if (item != NULL && item_matches_path(item, p.path))
	{
		if (df_item_is_current_thumbnail_load(item, p.generation))
		{
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_LOADING, false);
		}
		else
		{
			df_thumbnail_perf()->scan_completions_stale++;
		}

		if (p.republish)
		{
			const df_index_folder* folder = df_index_items_find(&p.self->items, sys_path_folder(p.path));
			if (folder != NULL)
			{
				const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(p.path));
				if (file != NULL)
				{
					const bool updated = rebind_live_item(item, listing, in_test_set, folder, file);
					update_item_set_entry(&vs->selected, p.item_key, p.path, folder, file);
					update_item_set_entry(&vs->search_items, p.item_key, p.path, folder, file);
					update_item_set_entry(&vs->display_items, p.item_key, p.path, folder, file);
					if (updated)
					{
						df_index_state_invalidate_view(p.self,
						                               DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
					}
				}
				df_index_folder_release(folder);
			}
		}
	}

	df_index_state_invalidate_view(p.self, p.regroup ? (DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT)
	                                                 : DF_VIEW_INVALID_VIEW_REDRAW);
}

static void complete_visible_ui_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_complete_visible_ui_payload))
	{
		return;
	}
	df_complete_visible_ui_payload p;
	memcpy(&p, payload.p, sizeof p);
	complete_visible_ui(p);
}

static void complete_visible_parcel_ui(df_ui_parcel* parcel)
{
	df_complete_visible_ui_msg* msg = (df_complete_visible_ui_msg*)((uint8_t*)parcel -
	                                                                offsetof(df_complete_visible_ui_msg, parcel));
	const df_complete_visible_ui_payload p = msg->p;
	dd_free(df_alloc(), msg, sizeof *msg);
	complete_visible_ui(p);
}

static void complete_visible_thumbnail(df_index_state* self, const df_item_scan_request* request,
                                       bool metadata_refreshed, bool republish)
{
	if (metadata_refreshed)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
	}

	bool regroup = false;
	sys_mutex_lock_exclusive(&self->visible_plan.mutex);
	if (self->visible_plan.taken > 0)
	{
		--self->visible_plan.taken;
	}
	self->visible_plan.regroup = self->visible_plan.regroup || metadata_refreshed;
	if (self->visible_plan.regroup && self->visible_plan.taken == 0 &&
	    self->visible_plan.head >= self->visible_plan.pending.count)
	{
		self->visible_plan.regroup = false;
		regroup = true;
	}
	sys_mutex_unlock_exclusive(&self->visible_plan.mutex);

	df_complete_visible_ui_payload p = {self,    request->item_key, request->path, request->thumbnail_generation,
	                                    regroup, republish};
	/* Only the UI thread may clear the tile's loading state, so the completion goes as a parcel, never refused. Without
	   memory for one, a plain post is the fallback: refused too, the tile stays loading until the listing is rebuilt. */
	df_complete_visible_ui_msg* msg = (df_complete_visible_ui_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg != NULL)
	{
		msg->p = p;
		df_ui_post_parcel(&msg->parcel, complete_visible_parcel_ui);
		return;
	}
	const dd_status status = df_ui_post(complete_visible_ui_task, DF_PAYLOAD(p));
	if (status != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("visible thumbnail"), dd_status_name(status));
	}
}

typedef struct df_decode_visible_msg
{
	df_index_state* self;
	df_item_scan_request request;
	const df_index_folder* folder; /* retained */
	df_array source;               /* uint8_t */
	int64_t read_at;
	int64_t thumbnail_version;
	bool metadata_scan_wanted;
	int64_t scanned_before;
} df_decode_visible_msg;

/* Frees the decode. The plan's budget and the tile's completion are the poster's to settle on refusal: a decode is
   dropped otherwise only at shutdown, when the plan goes with the index. */
static void decode_visible_msg_release(void* block)
{
	df_decode_visible_msg* msg = (df_decode_visible_msg*)block;
	df_index_folder_release(msg->folder);
	df_array_free(&msg->source);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void decode_visible_thumbnail_task(void* block)
{
	df_decode_visible_msg* msg = (df_decode_visible_msg*)block;
	df_index_state* self = msg->self;
	const size_t bytes = msg->source.count;

	sys_atomic_add_u32(&self->thumbnailing_items, 1);
	sys_atomic_add_u32(&self->scanning_items, 1);

	const uint64_t t0 = sys_monotonic_ns();
	const uint64_t open_id = df_crash_files_add_open(df_crash_files(), msg->request.path,
	                                                 df_cs("decode thumbnail source"));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result sr = df_files_scan_thumbnail_source(&ff, df_array_bytes(&msg->source),
	                                                        df_setting()->thumbnail_max_dimension);

	df_index_state_apply_scan_result(self, msg->folder, msg->request.path, &sr, msg->read_at, msg->thumbnail_version,
	                                 msg->request.load_thumbnail, msg->request.thumbnail_needed,
	                                 msg->request.had_thumbnail, msg->request.item_key, true, false, false, NULL, false,
	                                 msg->request.thumbnail_generation, msg->request.handoff);

	df_file_scan_result_free(&sr);
	df_files_free(&ff);
	df_crash_files_remove_open(df_crash_files(), open_id);

	const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / 1000u;
	df_thumbnail_perf()->decode_us += elapsed_us;
	df_perf_max_u32(&df_thumbnail_perf()->decode_max_us, (uint32_t)(elapsed_us > UINT32_MAX ? UINT32_MAX : elapsed_us));

	bool metadata_refreshed = false;
	if (msg->metadata_scan_wanted)
	{
		const df_index_folder* cur = df_index_items_find(&self->items, msg->request.folder);
		const df_index_folder* check = cur != NULL ? cur : msg->folder;
		const df_index_file* found_after = df_index_folder_find_file(check, sys_path_file_name(msg->request.path));
		if (found_after != NULL && found_after->metadata_scanned != msg->scanned_before)
		{
			metadata_refreshed = true;
		}
		df_index_folder_release(cur);
	}

	sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
	sys_atomic_add_u32(&self->thumbnailing_items, UINT32_MAX);

	release_visible_decode(self, bytes);
	complete_visible_thumbnail(self, &msg->request, metadata_refreshed, true);

	decode_visible_msg_release(msg);
}

static void scan_visible_thumbnail(df_index_state* self, const df_item_scan_request* request)
{
	sys_atomic_add_u32(&self->scanning_items, 1);
	const df_validate_folder_result node = df_index_state_validate_folder(self, request->folder, false, sys_utc_now());

	if (node.folder == NULL)
	{
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
		complete_visible_thumbnail(self, request, false, false);
		return;
	}

	const df_index_file* found = df_index_folder_find_file(node.folder, sys_path_file_name(request->path));
	if (found == NULL)
	{
		df_index_folder_release(node.folder);
		sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
		complete_visible_thumbnail(self, request, false, true);
		return;
	}

	const bool metadata_scan_wanted = df_needs_scan_impl(node.folder, found, false, false);
	const int64_t scanned_before = found->metadata_scanned;
	const int64_t thumbnail_version = found->file_modified;
	df_thumbnail_perf()->scan_thumbs_scanned++;

	if ((found->flags & DF_INDEX_ITEM_IS_OFFLINE) == 0 && !df_crash_files_is_known(df_crash_files(), request->path))
	{
		df_array source;
		df_array_init(&source, sizeof(uint8_t));
		const int64_t read_at = sys_utc_now();

		const uint64_t open_id = df_crash_files_add_open(df_crash_files(), request->path,
		                                                 df_cs("read thumbnail source"));
		const uint64_t t0 = sys_monotonic_ns();
		(void)df_files_read_thumbnail_source(request->path, request->file_type, &source);
		const uint64_t elapsed_us = (sys_monotonic_ns() - t0) / 1000u;
		df_thumbnail_perf()->source_read_us += elapsed_us;
		df_perf_max_u32(&df_thumbnail_perf()->source_read_max_us,
		                (uint32_t)(elapsed_us > UINT32_MAX ? UINT32_MAX : elapsed_us));
		df_crash_files_remove_open(df_crash_files(), open_id);

		if (source.count > 0)
		{
			const size_t bytes = source.count;
			df_decode_visible_msg* msg = (df_decode_visible_msg*)dd_alloc(df_alloc(), sizeof *msg);
			if (msg != NULL)
			{
				msg->self = self;
				msg->request = *request;
				msg->folder = df_index_folder_retain(node.folder);
				msg->source = source;
				msg->read_at = read_at;
				msg->thumbnail_version = thumbnail_version;
				msg->metadata_scan_wanted = metadata_scan_wanted;
				msg->scanned_before = scanned_before;

				sys_mutex_lock_exclusive(&self->visible_plan.mutex);
				++self->visible_plan.decodes;
				self->visible_plan.decode_bytes += bytes;
				df_perf_max_u32(&df_thumbnail_perf()->decode_backlog_peak, self->visible_plan.decodes);
				sys_mutex_unlock_exclusive(&self->visible_plan.mutex);

				df_thumbnail_perf()->source_reads++;
				df_thumbnail_perf()->source_bytes += bytes;

				if (df_async_post_owned(DF_QUEUE_THUMBNAIL_DECODE, decode_visible_thumbnail_task, msg,
				                        decode_visible_msg_release) == DD_OK)
				{
					df_index_folder_release(node.folder);
					sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
					return;
				}

				release_visible_decode(self, bytes);
				df_index_folder_release(node.folder);
				sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
				complete_visible_thumbnail(self, request, false, false);
				return;
			}
			df_array_free(&source);
		}
		else
		{
			df_array_free(&source);
		}
	}

	df_index_state_scan_item(self, node.folder, request->path, request->load_thumbnail, request->thumbnail_needed,
	                         request->had_thumbnail, false, request->item_key, true, request->file_type, false, false,
	                         false, NULL, request->thumbnail_generation);

	bool metadata_refreshed = false;
	if (metadata_scan_wanted)
	{
		const df_index_folder* cur = df_index_items_find(&self->items, request->folder);
		const df_index_folder* check = cur != NULL ? cur : node.folder;
		const df_index_file* found_after = df_index_folder_find_file(check, sys_path_file_name(request->path));
		if (found_after != NULL && found_after->metadata_scanned != scanned_before)
		{
			metadata_refreshed = true;
		}
		df_index_folder_release(cur);
	}

	df_index_folder_release(node.folder);
	sys_atomic_add_u32(&self->scanning_items, UINT32_MAX);
	complete_visible_thumbnail(self, request, metadata_refreshed, true);
}

static void pump_visible_thumbnails(df_index_state* self)
{
	sys_atomic_add_u32(&self->thumbnailing_items, 1);
	const uint32_t max_decodes = max_visible_decodes();

	while (!df_app_is_closing())
	{
		df_item_scan_request request;
		bool have_request = false;

		sys_mutex_lock_exclusive(&self->visible_plan.mutex);
		const bool empty = self->visible_plan.head >= self->visible_plan.pending.count;
		const bool decoders_full = self->visible_plan.decodes >= max_decodes ||
		                           (self->visible_plan.decodes > 0 &&
		                            self->visible_plan.decode_bytes >= DF_MAX_VISIBLE_DECODE_BYTES);

		if (empty || decoders_full)
		{
			if (decoders_full && !empty)
			{
				df_thumbnail_perf()->reader_waits++;
			}
			self->visible_plan.pump_queued = false;
			sys_mutex_unlock_exclusive(&self->visible_plan.mutex);
			break;
		}

		request = *(const df_item_scan_request*)df_array_at(&self->visible_plan.pending, self->visible_plan.head);
		self->visible_plan.head++;
		if (self->visible_plan.head >= self->visible_plan.pending.count)
		{
			df_array_clear(&self->visible_plan.pending);
			self->visible_plan.head = 0;
		}
		++self->visible_plan.taken;
		have_request = true;
		sys_mutex_unlock_exclusive(&self->visible_plan.mutex);

		if (have_request)
		{
			scan_visible_thumbnail(self, &request);
		}
	}

	sys_atomic_add_u32(&self->thumbnailing_items, UINT32_MAX);
}

/* ---- Staging and UI publication ------------------------------------------------------------------------------ */

void df_index_state_queue_stage_thumbnails(df_index_state* self, const df_array* items)
{
	(void)self;
	if (items->count == 0)
	{
		return;
	}
	LD_CHECK(df_is_ui_thread());
	df_view_state* vs = df_view_state_instance();
	if (vs == NULL)
	{
		return;
	}
	for (size_t i = 0; i < items->count; ++i)
	{
		const uint64_t key = *(const uint64_t*)df_array_at(items, i);
		df_item* item = find_live_item(key);
		if (item != NULL)
		{
			df_item_stage_thumbnail_surface(item, true);
		}
	}
}

typedef struct df_publish_thumb_msg
{
	const df_index_state* self;
	uint64_t item_key;
	dd_string path;
	const df_encoded_image* thumbnail; /* retained */
	const df_encoded_image* cover_art; /* retained */
	const df_image* surface;           /* retained */
	int64_t timestamp;
	uint64_t generation;
	bool fade_in;
	bool stage_surface;
	df_ui_parcel parcel;
} df_publish_thumb_msg;

static void publish_thumb_msg_release(void* block)
{
	df_publish_thumb_msg* msg = (df_publish_thumb_msg*)block;
	df_encoded_image_release(msg->thumbnail);
	df_encoded_image_release(msg->cover_art);
	df_image_release(msg->surface);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void publish_thumbnail_ui_task(void* block)
{
	df_publish_thumb_msg* msg = (df_publish_thumb_msg*)block;
	df_item* item = find_live_item(msg->item_key);

	if (item != NULL && item_matches_path(item, msg->path))
	{
		const bool owns_loading = msg->generation != 0 && df_item_is_current_thumbnail_load(item, msg->generation);
		const bool owns_pixels = msg->generation == 0 || df_item_is_current_thumbnail_request(item, msg->generation);
		if (owns_loading)
		{
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_LOADING, false);
		}
		if (owns_pixels)
		{
			const uint32_t prev_w = item->width;
			const uint32_t prev_h = item->height;
			const uint8_t prev_orient = item->orientation;

			df_item_set_thumbnail(item, msg->thumbnail, msg->cover_art, msg->timestamp);
			if (msg->surface != NULL && df_item_adopt_thumbnail_surface(item, msg->surface))
			{
				df_thumbnail_perf()->surfaces_adopted++;
			}

			const bool geometry_changed = prev_w != item->width || prev_h != item->height ||
			                              prev_orient != item->orientation;
			if (msg->stage_surface)
			{
				df_item_stage_thumbnail_surface(item, true);
			}
			else
			{
				df_index_state_invalidate_view(msg->self, DF_VIEW_INVALID_VIEW_REDRAW);
			}
			if (geometry_changed)
			{
				df_index_state_invalidate_view(msg->self, DF_VIEW_INVALID_VIEW_LAYOUT);
			}
		}
	}

	publish_thumb_msg_release(msg);
}

static void publish_thumbnail_parcel_ui(df_ui_parcel* parcel)
{
	publish_thumbnail_ui_task((df_publish_thumb_msg*)((uint8_t*)parcel - offsetof(df_publish_thumb_msg, parcel)));
}

void df_index_state_publish_thumbnail(const df_index_state* self, uint64_t item_key, dd_string path,
                                      const df_encoded_image* thumbnail, const df_encoded_image* cover_art,
                                      int64_t timestamp, uint64_t generation, bool fade_in, bool stage_surface,
                                      const df_image* surface)
{
	df_publish_thumb_msg* msg = (df_publish_thumb_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		df_log(df_cs("publish thumbnail"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	msg->self = self;
	msg->item_key = item_key;
	msg->path = df_intern(path);
	msg->thumbnail = df_encoded_image_retain(thumbnail);
	msg->cover_art = df_encoded_image_retain(cover_art);
	msg->surface = df_image_retain(surface);
	msg->timestamp = timestamp;
	msg->generation = generation;
	msg->fade_in = fade_in;
	msg->stage_surface = stage_surface;

	df_ui_post_parcel(&msg->parcel, publish_thumbnail_parcel_ui);
}

typedef struct df_publish_thumbs_msg
{
	df_index_state* self;
	df_array results; /* df_thumbnail_result */
	bool invalidate_group_layout;
	df_ui_parcel parcel;
} df_publish_thumbs_msg;

static void publish_thumbs_msg_release(void* block)
{
	df_publish_thumbs_msg* msg = (df_publish_thumbs_msg*)block;
	for (size_t i = 0; i < msg->results.count; ++i)
	{
		df_thumbnail_result_free((df_thumbnail_result*)df_array_at(&msg->results, i));
	}
	df_array_free(&msg->results);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void publish_thumbnails_ui_task(void* block)
{
	df_publish_thumbs_msg* msg = (df_publish_thumbs_msg*)block;
	bool geometry_changed = false;
	bool need_replan = false;
	df_thumbnail_perf()->published_db += msg->results.count;

	for (size_t i = 0; i < msg->results.count; ++i)
	{
		df_thumbnail_result* r = (df_thumbnail_result*)df_array_at(&msg->results, i);
		df_item* item = find_live_item(r->item_key);
		if (item == NULL)
		{
			continue;
		}
		df_item_set_db_thumbnail_query_in_flight(item, false);
		if (!item_matches_path(item, r->path))
		{
			continue;
		}
		if (r->generation != 0 && !df_item_is_current_thumbnail_request(item, r->generation))
		{
			continue;
		}

		const uint32_t prev_w = item->width;
		const uint32_t prev_h = item->height;
		const uint8_t prev_orient = item->orientation;
		df_item_set_thumbnail(item, r->thumb, r->cover_art, r->last_indexed);
		if (!df_encoded_image_is_valid(r->thumb) && !df_encoded_image_is_valid(r->cover_art))
		{
			need_replan = true;
		}
		if (prev_w != item->width || prev_h != item->height || prev_orient != item->orientation)
		{
			geometry_changed = true;
		}
	}

	if (need_replan && msg->self != NULL && msg->self->visible_plan_owner != NULL)
	{
		replan_visible_thumbnails(msg->self);
	}

	df_index_state_invalidate_view(msg->self, (msg->invalidate_group_layout || geometry_changed)
	                                              ? (DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_VIEW_LAYOUT)
	                                              : DF_VIEW_INVALID_VIEW_REDRAW);

	publish_thumbs_msg_release(msg);
}

static void publish_thumbnails_parcel_ui(df_ui_parcel* parcel)
{
	publish_thumbnails_ui_task((df_publish_thumbs_msg*)((uint8_t*)parcel - offsetof(df_publish_thumbs_msg, parcel)));
}

void df_index_state_publish_thumbnails(df_index_state* self, df_array* results, bool invalidate_group_layout)
{
	df_publish_thumbs_msg* msg = NULL;
	if (results->count != 0 || invalidate_group_layout)
	{
		msg = (df_publish_thumbs_msg*)dd_alloc(df_alloc(), sizeof *msg);
	}
	if (msg == NULL)
	{
		/* Nothing to publish, or no memory to: the items are handed back by the query's own follow-up. */
		for (size_t i = 0; i < results->count; ++i)
		{
			df_thumbnail_result_free((df_thumbnail_result*)df_array_at(results, i));
		}
		df_array_free(results);
		return;
	}
	msg->self = self;
	msg->results = *results;
	df_array_init(results, sizeof(df_thumbnail_result));
	msg->invalidate_group_layout = invalidate_group_layout;

	df_ui_post_parcel(&msg->parcel, publish_thumbnails_parcel_ui);
}

typedef struct df_publish_item_update_payload
{
	df_index_state* self;
	uint64_t item_key;
	dd_string path;
} df_publish_item_update_payload;

static void publish_item_update_ui_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_publish_item_update_payload))
	{
		return;
	}
	df_publish_item_update_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_view_state* vs = df_view_state_instance();
	df_listing* listing = NULL;
	bool in_test_set = false;
	df_item* item = find_live_item_ex(p.item_key, &listing, &in_test_set);
	if (item == NULL || !item_matches_path(item, p.path))
	{
		return;
	}

	const df_index_folder* folder = df_index_items_find(&p.self->items, sys_path_folder(p.path));
	if (folder != NULL)
	{
		const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(p.path));
		if (file != NULL)
		{
			const bool updated = rebind_live_item(item, listing, in_test_set, folder, file);
			update_item_set_entry(&vs->selected, p.item_key, p.path, folder, file);
			update_item_set_entry(&vs->search_items, p.item_key, p.path, folder, file);
			update_item_set_entry(&vs->display_items, p.item_key, p.path, folder, file);
			if (updated)
			{
				df_index_state_invalidate_view(p.self, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
			}
		}
		df_index_folder_release(folder);
	}
}

void df_index_state_publish_item_update(df_index_state* self, uint64_t item_key, dd_string path)
{
	df_publish_item_update_payload p = {self, item_key, df_intern(path)};
	(void)df_ui_post(publish_item_update_ui_task, DF_PAYLOAD(p)); /* plain data: the next listing rebinds it */
}

typedef struct df_publish_thumb_fail_payload
{
	const df_index_state* self;
	uint64_t item_key;
	dd_string path;
	uint64_t generation;
} df_publish_thumb_fail_payload;

static void publish_thumb_fail_ui_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_publish_thumb_fail_payload))
	{
		return;
	}
	df_publish_thumb_fail_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_item* item = find_live_item(p.item_key);
	if (item == NULL || !item_matches_path(item, p.path))
	{
		return;
	}
	if (p.generation != 0 && !df_item_is_current_thumbnail_request(item, p.generation))
	{
		return;
	}
	df_thumbnail_perf()->load_failures++;
	df_item_set_thumbnail_state(item, DF_THUMBNAIL_LOAD_FAILED, true);
	/* The tile was waiting plain; now it shows its type. */
	df_index_state_invalidate_view(p.self, DF_VIEW_INVALID_VIEW_REDRAW);
}

void df_index_state_publish_thumbnail_failure(const df_index_state* self, uint64_t item_key, dd_string path,
                                              uint64_t generation)
{
	df_publish_thumb_fail_payload p = {self, item_key, df_intern(path), generation};
	(void)df_ui_post(publish_thumb_fail_ui_task, DF_PAYLOAD(p)); /* plain data: the tile stays plain */
}

typedef struct df_publish_crc_msg
{
	df_index_state* self;
	uint64_t item_key;
	dd_string path;
	uint64_t size;
	int64_t modified;
	df_item_online_status online_status;
	uint32_t existing_crc;
	uint32_t crc;
} df_publish_crc_msg;

static void publish_crc_msg_release(void* block)
{
	df_publish_crc_msg* msg = (df_publish_crc_msg*)block;
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void publish_crc_ui_task(void* block)
{
	df_publish_crc_msg* msg = (df_publish_crc_msg*)block;
	df_item* item = find_live_item(msg->item_key);

	if (item != NULL && item_matches_path(item, msg->path) && item->size == msg->size &&
	    item->modified == msg->modified && (df_item_online_status)item->online_status == msg->online_status &&
	    item->crc32c == msg->existing_crc)
	{
		df_index_file_revision rev = {msg->modified, msg->size};
		df_index_state_save_crc(msg->self, msg->path, rev, msg->crc);
		item->crc32c = msg->crc;
		df_index_state_invalidate_view(msg->self, DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_PRESENCE);
	}

	publish_crc_msg_release(msg);
}

void df_index_state_publish_crc(df_index_state* self, uint64_t item_key, dd_string path, uint64_t size,
                                int64_t modified, df_item_online_status online_status, uint32_t existing_crc,
                                uint32_t crc)
{
	df_publish_crc_msg* msg = (df_publish_crc_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	msg->self = self;
	msg->item_key = item_key;
	msg->path = df_intern(path);
	msg->size = size;
	msg->modified = modified;
	msg->online_status = online_status;
	msg->existing_crc = existing_crc;
	msg->crc = crc;

	/* Refused, the checksum is released: the item is not updated here. */
	(void)df_ui_post_owned(publish_crc_ui_task, msg, publish_crc_msg_release);
}

/* ---- Single-item and offline thumbnail queues ---------------------------------------------------------------- */

typedef struct df_load_thumb_msg
{
	df_index_state* self;
	uint64_t item_key;
	dd_string path;
	uint32_t invalid;
	df_array db_requests; /* df_thumbnail_request */
} df_load_thumb_msg;

static void load_thumb_from_source(df_index_state* self, uint64_t item_key, uint32_t invalid)
{
	df_item* item = find_live_item(item_key);
	if (item == NULL)
	{
		return;
	}

	if (item_has_thumb_flag(item))
	{
		df_array keys;
		df_array_init(&keys, sizeof(uint64_t));
		uint64_t* slot = (uint64_t*)df_array_push(&keys);
		if (slot != NULL)
		{
			*slot = item->key;
		}
		df_index_state_queue_stage_thumbnails(self, &keys);
		df_array_free(&keys);
		df_index_state_invalidate_view(self, invalid);
		return;
	}

	df_item_set items;
	df_item_set_init(&items);
	(void)df_item_set_add(&items, item);

	if ((df_item_online_status)item->online_status == DF_ITEM_ONLINE_STATUS_OFFLINE)
	{
		df_index_state_queue_scan_offline_thumbnails(self, &items, false, invalid);
	}
	else if (df_item_should_load_thumbnail(item, item_has_thumb_flag(item)))
	{
		df_scan_requests_msg* msg = (df_scan_requests_msg*)dd_alloc(df_alloc(), sizeof *msg);
		if (msg != NULL)
		{
			msg->self = self;
			df_array_init(&msg->requests, sizeof(df_item_scan_request));
			msg->cancel_gen = invalid; /* store invalid mask in cancel_gen for single-item task */
			msg->force = false;
			df_item_scan_request* slot = (df_item_scan_request*)df_array_push(&msg->requests);
			if (slot == NULL)
			{
				df_array_free(&msg->requests);
				dd_free(df_alloc(), msg, sizeof *msg);
			}
			else
			{
				*slot = make_scan_request(NULL, item, true);
				/* Refused, the request is released: the item is not scanned here. */
				(void)df_async_post_owned(DF_QUEUE_SCAN_FOLDER, scan_modified_items_task, msg,
				                          scan_requests_msg_release);
			}
		}
	}

	df_item_set_free(&items);
}

static void load_thumb_msg_free(df_load_thumb_msg* msg)
{
	df_array_free(&msg->db_requests);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void load_thumb_msg_release(void* block)
{
	df_load_thumb_msg* msg = (df_load_thumb_msg*)block;
	end_lost_db_thumbnail_queries(&msg->db_requests);
	load_thumb_msg_free(msg);
}

static void load_thumb_after_db_ui_task(void* block)
{
	df_load_thumb_msg* msg = (df_load_thumb_msg*)block;
	/* Its answer was published ahead of this; unanswered, the item is handed back to be read from source. */
	end_db_thumbnail_queries(&msg->db_requests);
	load_thumb_from_source(msg->self, msg->item_key, msg->invalid);
	load_thumb_msg_free(msg);
}

static void load_thumb_db_task(void* block)
{
	df_load_thumb_msg* msg = (df_load_thumb_msg*)block;
	df_database* db = df_app_database();
	if (db != NULL)
	{
		df_database_load_thumbnails(db, msg->self, &msg->db_requests);
	}
	/* Refused - closing, or out of memory - the request is released. */
	(void)df_ui_post_owned(load_thumb_after_db_ui_task, msg, load_thumb_msg_release);
}

void df_index_state_queue_load_thumbnail(df_index_state* self, df_item* item, uint32_t invalid)
{
	if (item == NULL || item_has_thumb_flag(item))
	{
		return;
	}

	if (df_item_begin_db_thumbnail_query(item) == 0)
	{
		load_thumb_from_source(self, item->key, invalid);
		return;
	}

	const df_async_mode mode = df_async_mode_now();
	if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && df_async_test_database() == NULL)
	{
		return;
	}
	df_load_thumb_msg* msg = (df_load_thumb_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	msg->self = self;
	msg->item_key = item->key;
	char buf[DF_PATH_CAP];
	msg->path = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
	msg->invalid = invalid;
	df_array_init(&msg->db_requests, sizeof(df_thumbnail_request));
	df_thumbnail_request* slot = (df_thumbnail_request*)df_array_push(&msg->db_requests);
	if (slot == NULL)
	{
		load_thumb_msg_free(msg);
		return;
	}
	*slot = df_database_make_thumbnail_request(item, item->thumbnail_request_generation);
	df_item_set_db_thumbnail_query_in_flight(item, true);

	/* Refused, the release hands the item back, read from source when next it is asked for. */
	(void)df_async_post_owned(DF_QUEUE_DATABASE, load_thumb_db_task, msg, load_thumb_msg_release);
}

typedef struct df_offline_thumb_req
{
	uint64_t item_key;
	dd_string path;
	int64_t modified;
	uint64_t generation;
	bool eligible;
	bool abandoned;
} df_offline_thumb_req;

typedef struct df_offline_thumb_res
{
	df_offline_thumb_req source;
	uint32_t response;
	const df_encoded_image* thumbnail; /* retained */
} df_offline_thumb_res;

typedef struct df_offline_thumbs_msg
{
	df_index_state* self;
	df_array requests; /* df_offline_thumb_req */
	df_array results;  /* df_offline_thumb_res */
	bool visible_only;
	uint32_t batch;
	uint32_t invalid;
} df_offline_thumbs_msg;

static void offline_thumbs_msg_free(df_offline_thumbs_msg* msg)
{
	for (size_t i = 0; i < msg->results.count; ++i)
	{
		df_offline_thumb_res* r = (df_offline_thumb_res*)df_array_at(&msg->results, i);
		df_encoded_image_release(r->thumbnail);
	}
	df_array_free(&msg->requests);
	df_array_free(&msg->results);
	dd_free(df_alloc(), msg, sizeof *msg);
}

/* Hands back the items a batch claimed and did not answer, so a later batch may ask for them. UI thread. */
static void end_offline_thumb_requests(const df_offline_thumbs_msg* msg)
{
	for (size_t i = 0; i < msg->requests.count; ++i)
	{
		const df_offline_thumb_req* req = (const df_offline_thumb_req*)df_array_at(&msg->requests, i);
		df_item* item = find_live_item(req->item_key);
		if (item != NULL && df_item_is_current_thumbnail_request(item, req->generation))
		{
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_SHELL_PENDING, false);
		}
	}
}

/* Lost on the UI thread, the cloud queue was full: its items are handed back. Lost on another, the app is closing. */
static void offline_thumbs_msg_release(void* block)
{
	df_offline_thumbs_msg* msg = (df_offline_thumbs_msg*)block;
	if (df_is_ui_thread() && !df_app_is_closing())
	{
		end_offline_thumb_requests(msg);
	}
	offline_thumbs_msg_free(msg);
}

static void offline_thumbs_ui_task(void* block)
{
	df_offline_thumbs_msg* msg = (df_offline_thumbs_msg*)block;
	bool geometry_changed = false;

	for (size_t i = 0; i < msg->results.count; ++i)
	{
		df_offline_thumb_res* completed = (df_offline_thumb_res*)df_array_at(&msg->results, i);
		df_item* item = find_live_item(completed->source.item_key);
		if (item == NULL || !df_item_is_current_thumbnail_request(item, completed->source.generation))
		{
			continue;
		}

		df_item_set_thumbnail_state(item, DF_THUMBNAIL_SHELL_PENDING, false);

		if (!completed->source.eligible || (msg->visible_only && (item->flags & DF_ITEM_VISIBLE) == 0) ||
		    df_item_is_folder(item) || (df_item_online_status)item->online_status != DF_ITEM_ONLINE_STATUS_OFFLINE)
		{
			continue;
		}

		if (completed->source.abandoned)
		{
			df_item_set_shell_thumbnail_retry_pending(item, true, false);
			continue;
		}

		if (df_encoded_image_is_valid(completed->thumbnail))
		{
			df_thumbnail_perf()->published_shell++;
			const uint32_t prev_w = item->width;
			const uint32_t prev_h = item->height;
			const uint8_t prev_orient = item->orientation;
			df_item_set_thumbnail(item, completed->thumbnail, NULL, completed->source.modified);
			if (prev_w != item->width || prev_h != item->height || prev_orient != item->orientation)
			{
				geometry_changed = true;
			}
			df_item_stage_thumbnail_surface(item, false);
		}
		else if (completed->response == DF_SHELL_PROPS_PENDING)
		{
			df_thumbnail_perf()->shell_retries++;
			df_item_set_shell_thumbnail_retry_pending(item, true, true);
		}
		else
		{
			df_thumbnail_perf()->load_failures++;
			df_item_set_thumbnail_state(item, DF_THUMBNAIL_LOAD_FAILED, true);
		}
	}

	df_index_state_invalidate_view(msg->self, msg->invalid | (geometry_changed ? DF_VIEW_INVALID_VIEW_LAYOUT : 0u));

	/* What went unanswered - the worker short of memory - is handed back. */
	end_offline_thumb_requests(msg);
	offline_thumbs_msg_free(msg);
}

static void offline_thumbs_cloud_task(void* block)
{
	df_offline_thumbs_msg* msg = (df_offline_thumbs_msg*)block;
	df_index_state* self = msg->self;

	sys_atomic_add_u32(&self->thumbnailing_items, 1);
	(void)df_array_reserve(&msg->results, msg->requests.count);

	df_files ff;
	(void)df_files_init(&ff);

	for (size_t i = 0; i < msg->requests.count; ++i)
	{
		if (df_app_is_closing())
		{
			break;
		}

		df_offline_thumb_req* req = (df_offline_thumb_req*)df_array_at(&msg->requests, i);
		if (msg->visible_only && msg->batch != sys_atomic_load_u32(&self->offline_thumbnail_batch))
		{
			req->abandoned = true;
		}

		if (!req->eligible || req->abandoned)
		{
			df_offline_thumb_res* res = (df_offline_thumb_res*)df_array_push(&msg->results);
			if (res != NULL)
			{
				res->source = *req;
				res->response = DF_SHELL_PROPS_PENDING;
				res->thumbnail = NULL;
			}
			continue;
		}

		const df_encoded_image* shell_thumb = NULL;
		const uint32_t resp = df_read_shell_thumbnail(req->path, df_setting()->thumbnail_max_dimension, true,
		                                              &shell_thumb);

		df_offline_thumb_res* res = (df_offline_thumb_res*)df_array_push(&msg->results);
		if (res == NULL)
		{
			df_encoded_image_release(shell_thumb);
			continue;
		}
		res->source = *req;
		res->response = resp;
		res->thumbnail = NULL;

		if (resp == DF_SHELL_PROPS_OK && df_encoded_image_is_valid(shell_thumb))
		{
			const df_encoded_image* thumbnail_image = df_encoded_image_retain(shell_thumb);
			const ld_size max_extent = df_setting()->thumbnail_max_dimension;
			const ld_size thumb_extent = thumbnail_image->dimensions;

			if (max_extent.width < thumb_extent.width || max_extent.height < thumb_extent.height)
			{
				df_image* surf = df_files_image_to_surface(&ff, thumbnail_image, max_extent, false, NULL, 0,
				                                           DF_DECODE_INTENT_THUMBNAIL);
				const df_encoded_image* scaled = surf != NULL ? df_files_surface_to_thumbnail(&ff, surf) : NULL;
				df_image_release(surf);
				df_encoded_image_release(thumbnail_image);
				thumbnail_image = scaled;
			}

			if (df_encoded_image_is_valid(thumbnail_image) && thumbnail_image->len < DF_THUMBNAIL_MAX_BYTES)
			{
				res->thumbnail = thumbnail_image;
				df_index_state_save_thumbnail(self, req->path, thumbnail_image, NULL, req->modified);
			}
			else
			{
				df_encoded_image_release(thumbnail_image);
			}
		}

		df_encoded_image_release(shell_thumb);
	}

	df_files_free(&ff);
	sys_atomic_add_u32(&self->thumbnailing_items, UINT32_MAX);

	/* Refused - closing, or out of memory - the results are released. */
	(void)df_ui_post_owned(offline_thumbs_ui_task, msg, offline_thumbs_msg_release);
}

void df_index_state_queue_scan_offline_thumbnails(df_index_state* self, df_item_set* items, bool visible_only,
                                                  uint32_t invalid)
{
	LD_CHECK(df_is_ui_thread());

	df_offline_thumbs_msg* msg = (df_offline_thumbs_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	msg->self = self;
	df_array_init(&msg->requests, sizeof(df_offline_thumb_req));
	df_array_init(&msg->results, sizeof(df_offline_thumb_res));
	msg->visible_only = visible_only;
	msg->invalid = invalid;

	(void)df_array_reserve(&msg->requests, items->items.count);
	for (size_t i = 0; i < items->items.count; ++i)
	{
		df_item* item = df_array_at(&items->items, i);
		const bool eligible = (!visible_only || (item->flags & DF_ITEM_VISIBLE) != 0) && !df_item_is_folder(item) &&
		                      (df_item_online_status)item->online_status == DF_ITEM_ONLINE_STATUS_OFFLINE;
		char buf[DF_PATH_CAP];
		df_offline_thumb_req* req = (df_offline_thumb_req*)df_array_push(&msg->requests);
		if (req != NULL)
		{
			req->item_key = item->key;
			req->path = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
			req->modified = item->modified;
			req->generation = df_item_begin_thumbnail_request(item);
			req->eligible = eligible;
			req->abandoned = false;
		}
	}

	msg->batch = visible_only ? sys_atomic_add_u32(&self->offline_thumbnail_batch, 1) + 1u
	                          : sys_atomic_load_u32(&self->offline_thumbnail_batch);

	/* Refused, the release hands the items back for a later batch. */
	(void)df_async_post_owned(DF_QUEUE_CLOUD, offline_thumbs_cloud_task, msg, offline_thumbs_msg_release);
}

/* ---- Debounced predictions, summary, and folder validation queues -------------------------------------------- */

typedef struct df_gen_payload
{
	df_index_state* self;
	uint64_t generation;
} df_gen_payload;

static void update_predictions_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_gen_payload))
	{
		return;
	}
	df_gen_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_index_state* self = p.self;
	if (df_app_is_closing())
	{
		return;
	}

	sys_mutex_lock_shared(&self->predictions_lock);
	const bool stale_before = (p.generation != self->predictions_generation);
	sys_mutex_unlock_shared(&self->predictions_lock);
	if (stale_before)
	{
		return;
	}

	df_index_state_update_predictions(self);

	sys_mutex_lock_exclusive(&self->predictions_lock);
	const bool stale_after = (p.generation != self->predictions_generation);
	if (!stale_after)
	{
		self->predictions_made = p.generation;
	}
	sys_mutex_unlock_exclusive(&self->predictions_lock);
	if (stale_after)
	{
		return;
	}

	df_index_state_invalidate_view(self, DF_VIEW_INVALID_SIDEBAR_COUNTS);
	df_index_state_queue_update_search_index(self);

	const bool changed = sys_atomic_exchange_u32(&self->duplicates_changed, 0) != 0;
	const bool settled = !df_index_state_finding_duplicates(self);
	const bool was_settled = sys_atomic_exchange_u32(&self->duplicates_settled, settled ? 1u : 0u) != 0;
	if (changed || (settled && !was_settled))
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_DUPLICATE_COUNTS);
	}
}

void df_index_state_queue_update_predictions(df_index_state* self)
{
	sys_mutex_lock_exclusive(&self->predictions_lock);
	const uint64_t generation = ++self->predictions_generation;
	sys_mutex_unlock_exclusive(&self->predictions_lock);

	df_gen_payload p = {self, generation};
	/* plain data: a coalescing queue refuses only while closing */
	(void)df_async_post_after(DF_QUEUE_INDEX_PREDICTIONS_SINGLE, DF_SUMMARY_DEBOUNCE_MS, update_predictions_task,
	                          DF_PAYLOAD(p));
}

static void update_summary_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_gen_payload))
	{
		return;
	}
	df_gen_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_index_state* self = p.self;
	if (df_app_is_closing())
	{
		return;
	}

	sys_mutex_lock_shared(&self->summary_rw);
	const bool stale_before = (p.generation != self->summary_generation);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (stale_before)
	{
		return;
	}

	df_index_state_update_summary(self, p.generation);

	sys_mutex_lock_shared(&self->summary_rw);
	const bool stale_after = (p.generation != self->summary_generation);
	sys_mutex_unlock_shared(&self->summary_rw);
	if (stale_after)
	{
		return;
	}

	df_index_state_invalidate_view(self, DF_VIEW_INVALID_SIDEBAR_COUNTS);
	df_index_state_queue_update_search_index(self);
}

void df_index_state_queue_update_summary(df_index_state* self)
{
	sys_mutex_lock_exclusive(&self->summary_rw);
	const uint64_t generation = ++self->summary_generation;
	sys_mutex_unlock_exclusive(&self->summary_rw);

	df_gen_payload p = {self, generation};
	/* plain data: a coalescing queue refuses only while closing */
	(void)df_async_post_after(DF_QUEUE_INDEX_SUMMARY_SINGLE, DF_SUMMARY_DEBOUNCE_MS, update_summary_task,
	                          DF_PAYLOAD(p));
}

typedef struct df_validate_changed_msg
{
	df_index_state* self;
	df_array reported; /* df_index_folder_pair */
} df_validate_changed_msg;

static void validate_changed_msg_release(void* block)
{
	df_validate_changed_msg* msg = (df_validate_changed_msg*)block;
	df_index_folder_pair_array_free(&msg->reported);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void validate_changed_folders_task(void* block)
{
	df_validate_changed_msg* msg = (df_validate_changed_msg*)block;
	df_index_state* self = msg->self;

	df_scan_io_permit permit;
	if (!df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, false, &permit))
	{
		validate_changed_msg_release(msg);
		return;
	}

	const int64_t now = sys_utc_now();
	bool changed = false;
	bool member_changed = false;

	for (size_t i = 0; i < msg->reported.count; ++i)
	{
		if (df_app_is_closing())
		{
			df_scan_io_permit_release(&permit);
			validate_changed_msg_release(msg);
			return;
		}
		const df_index_folder_pair* rep = (const df_index_folder_pair*)df_array_at(&msg->reported, i);
		const df_validate_folder_result node = df_index_state_validate_folder(self, rep->path, true, now);
		const bool updated = node.was_updated || (node.folder != NULL && node.folder != rep->folder);
		changed = changed || updated;
		if (updated && node.folder != NULL && node.folder->is_in_collection)
		{
			member_changed = true;
		}
		df_index_folder_release(node.folder);
	}

	df_scan_io_permit_release(&permit);
	validate_changed_msg_release(msg);

	if (changed)
	{
		df_index_state_invalidate_view(self, member_changed
		                                         ? (DF_VIEW_INVALID_REFRESH_ITEMS | DF_VIEW_INVALID_INDEX_SUMMARY)
		                                         : DF_VIEW_INVALID_REFRESH_ITEMS);
	}
}

void df_index_state_queue_validate_changed_folders(df_index_state* self, dd_view_string paths)
{
	df_validate_changed_msg* msg = (df_validate_changed_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	msg->self = self;
	df_array_init(&msg->reported, sizeof(df_index_folder_pair));
	(void)df_array_reserve(&msg->reported, paths.len);

	for (size_t i = 0; i < paths.len; ++i)
	{
		df_index_folder_pair* pair = (df_index_folder_pair*)df_array_push(&msg->reported);
		if (pair != NULL)
		{
			pair->path = df_intern(paths.p[i]);
			pair->folder = df_index_items_find(&self->items, pair->path);
		}
	}

	/* Refused, the folders are released: they are not validated here. */
	(void)df_async_post_owned(DF_QUEUE_SCAN_FOLDER, validate_changed_folders_task, msg, validate_changed_msg_release);
}

typedef struct df_folder_path_payload
{
	df_index_state* self;
	dd_string folder_path;
} df_folder_path_payload;

/* Removes the folder's pending entry, returning whether it was there and, through rescan, what it asked for. */
static bool take_deferred_validation(df_index_state* self, uint64_t key, bool* rescan)
{
	sys_mutex_lock_exclusive(&self->deferred_validations_rw);
	uint64_t idx = 0;
	const bool found = df_hash_get(&self->deferred_validations_by_key, key, &idx);
	if (found)
	{
		const df_deferred_validation* dv = (const df_deferred_validation*)df_array_at(&self->deferred_validations,
		                                                                              (size_t)idx);
		*rescan = dv->rescan;
		const size_t last_idx = self->deferred_validations.count - 1;
		if ((size_t)idx != last_idx)
		{
			const df_deferred_validation* last = (const df_deferred_validation*)df_array_at(&self->deferred_validations,
			                                                                                last_idx);
			*(df_deferred_validation*)df_array_at(&self->deferred_validations, (size_t)idx) = *last;
			(void)df_hash_put(&self->deferred_validations_by_key, last->key, idx); /* replaces: cannot grow */
		}
		self->deferred_validations.count--;
		(void)df_hash_remove(&self->deferred_validations_by_key, key);
	}
	sys_mutex_unlock_exclusive(&self->deferred_validations_rw);
	return found;
}

static void deferred_validation_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_folder_path_payload))
	{
		return;
	}
	df_folder_path_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_index_state* self = p.self;
	const dd_string folder_path = p.folder_path;

	bool rescan = false;
	(void)take_deferred_validation(self, df_item_key(folder_path), &rescan);

	if (df_app_is_closing())
	{
		return;
	}

	const int64_t now = sys_utc_now();
	bool changed = false;

	if (rescan)
	{
		changed = df_index_state_scan_folder_path(self, folder_path, df_index_state_is_in_collection(self, folder_path),
		                                          now);
	}
	else
	{
		df_scan_io_permit permit;
		if (!df_scan_io_gate_start_index(self->faces != NULL ? &self->faces->scan_io : NULL, false, &permit))
		{
			return;
		}
		const df_validate_folder_result node = df_index_state_validate_folder(self, folder_path, true, now);
		changed = node.was_updated;
		if (changed && node.folder != NULL && node.folder->is_in_collection)
		{
			df_index_state_invalidate_view(self, DF_VIEW_INVALID_INDEX_SUMMARY);
		}
		df_index_folder_release(node.folder);
		df_scan_io_permit_release(&permit);
	}

	if (changed)
	{
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_REFRESH_ITEMS);
	}
}

void df_index_state_queue_deferred_validation(df_index_state* self, dd_string folder_path, bool rescan)
{
	const dd_string interned = df_intern(folder_path);
	const uint64_t key = df_item_key(interned);

	sys_mutex_lock_exclusive(&self->deferred_validations_rw);
	uint64_t idx = 0;
	if (df_hash_get(&self->deferred_validations_by_key, key, &idx))
	{
		df_deferred_validation* dv = (df_deferred_validation*)df_array_at(&self->deferred_validations, (size_t)idx);
		dv->rescan = dv->rescan || rescan;
		sys_mutex_unlock_exclusive(&self->deferred_validations_rw);
		return;
	}
	const size_t nidx = self->deferred_validations.count;
	df_deferred_validation* dv = (df_deferred_validation*)df_array_push(&self->deferred_validations);
	if (dv != NULL)
	{
		dv->key = key;
		dv->folder = interned;
		dv->rescan = rescan;
		if (df_hash_put(&self->deferred_validations_by_key, key, (uint64_t)nidx) != DD_OK)
		{
			self->deferred_validations.count--; /* unfindable: the task validates without it */
		}
	}
	sys_mutex_unlock_exclusive(&self->deferred_validations_rw);

	df_folder_path_payload p = {self, interned};
	const dd_status status = df_async_post(DF_QUEUE_SCAN_FOLDER, deferred_validation_task, DF_PAYLOAD(p));
	if (status != DD_OK)
	{
		/* Left in place, the entry would absorb every later request for this folder. */
		bool unused = false;
		(void)take_deferred_validation(self, key, &unused);
		if (!df_app_is_closing())
		{
			df_log(df_cs("folder validation"), dd_status_name(status));
		}
	}
}

static void queue_scan_folder_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_folder_path_payload))
	{
		return;
	}
	df_folder_path_payload p;
	memcpy(&p, payload.p, sizeof p);
	(void)df_index_state_scan_folder_path(p.self, p.folder_path, df_index_state_is_in_collection(p.self, p.folder_path),
	                                      sys_utc_now());
}

void df_index_state_queue_scan_folder(df_index_state* self, dd_string path)
{
	df_folder_path_payload p = {self, df_intern(path)};
	(void)df_async_post(DF_QUEUE_SCAN_FOLDER, queue_scan_folder_task, DF_PAYLOAD(p)); /* plain data: rescans later */
}

typedef struct df_scan_folders_msg
{
	df_index_state* self;
	df_array paths; /* dd_string */
} df_scan_folders_msg;

static void scan_folders_msg_release(void* block)
{
	df_scan_folders_msg* msg = (df_scan_folders_msg*)block;
	df_array_free(&msg->paths);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void queue_scan_folders_task(void* block)
{
	df_scan_folders_msg* msg = (df_scan_folders_msg*)block;
	df_index_state* self = msg->self;
	const int64_t now = sys_utc_now();
	bool changed = false;

	for (size_t i = 0; i < msg->paths.count; ++i)
	{
		if (df_app_is_closing())
		{
			scan_folders_msg_release(msg);
			return;
		}
		const dd_string path = *(const dd_string*)df_array_at(&msg->paths, i);
		if (df_index_state_scan_folder_path(self, path, df_index_state_is_in_collection(self, path), now))
		{
			changed = true;
		}
	}

	scan_folders_msg_release(msg);

	df_index_state_invalidate_view(self, changed ? (DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_REFRESH_ITEMS)
	                                             : DF_VIEW_INVALID_VIEW_LAYOUT);
}

void df_index_state_queue_scan_folders(df_index_state* self, dd_view_string paths)
{
	df_scan_folders_msg* msg = (df_scan_folders_msg*)dd_alloc(df_alloc(), sizeof *msg);
	if (msg == NULL)
	{
		return;
	}
	msg->self = self;
	df_array_init(&msg->paths, sizeof(dd_string));
	(void)df_array_reserve(&msg->paths, paths.len);
	for (size_t i = 0; i < paths.len; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&msg->paths);
		if (slot != NULL)
		{
			*slot = df_intern(paths.p[i]);
		}
	}

	/* Refused, the paths are released: these folders are not rescanned here. */
	(void)df_async_post_owned(DF_QUEUE_SCAN_FOLDER, queue_scan_folders_task, msg, scan_folders_msg_release);
}

bool df_index_state_knows_folder(df_index_state* self, dd_string folder)
{
	const df_index_folder* f = df_index_items_find(&self->items, folder);
	const bool known = (f != NULL);
	df_index_folder_release(f);
	return known;
}

/* ---- Merging database rows into the index -------------------------------------------------------------------- */

typedef struct df_cached_db_item
{
	dd_string path; /* interned file name */
	bool has_metadata;
	df_item_metadata metadata;
	int64_t metadata_scanned;
	uint32_t crc32c;
	bool has_phash;
	df_phash_rotations phash;
} df_cached_db_item;

typedef struct df_merge_folder_ctx
{
	dd_string folder_path;
	const df_array* prepared_items; /* df_cached_db_item */
	df_array* stale_hashes;         /* dd_string */
} df_merge_folder_ctx;

static bool merge_folder_cb(void* ctx, df_index_folder* clone)
{
	df_merge_folder_ctx* mc = (df_merge_folder_ctx*)ctx;
	df_index_file* old_files = df_index_folder_files_to_fill(clone);

	size_t file_i = 0;
	size_t old_i = 0;
	while (file_i < mc->prepared_items->count && old_i < clone->file_count)
	{
		const df_cached_db_item* new_item = (const df_cached_db_item*)df_array_at(mc->prepared_items, file_i);
		df_index_file* old_f = &old_files[old_i];
		const int32_t d = txt_icmp(new_item->path, df_interned_text(old_f->name));

		if (d < 0)
		{
			++file_i;
		}
		else if (d > 0)
		{
			++old_i;
		}
		else
		{
			const int64_t live_modified = old_f->file_modified;
			const bool row_describes_file = !df_date_is_valid(live_modified) ||
			                                !(new_item->metadata_scanned < live_modified);
			const bool live_is_newer = old_f->has_metadata && !(old_f->metadata_scanned < new_item->metadata_scanned);

			if (!live_is_newer)
			{
				old_f->has_metadata = new_item->has_metadata;
				old_f->metadata = new_item->metadata;
				old_f->metadata_scanned = new_item->metadata_scanned;
			}

			if (row_describes_file)
			{
				if (old_f->crc32c == 0)
				{
					old_f->crc32c = new_item->crc32c;
				}
				if (!old_f->has_phash && new_item->has_phash)
				{
					df_index_file_set_phash(old_f, new_item->phash);
				}
			}
			else if (new_item->crc32c != 0 || new_item->has_phash)
			{
				dd_string* sh = (dd_string*)df_array_push(mc->stale_hashes);
				if (sh != NULL)
				{
					*sh = df_index_combine_interned(mc->folder_path, df_interned_text(old_f->name));
				}
			}

			record_file_presence(old_f);
			++file_i;
			++old_i;
		}
	}

	df_index_folder_recompute_presence_summary(clone);
	return true;
}

void df_index_state_merge_folder(df_index_state* self, dd_string folder_path, df_db_item_view items)
{
	const df_index_folder* found_in_index = df_index_items_find(&self->items, folder_path);

	df_array prepared_items;
	df_array_init(&prepared_items, sizeof(df_cached_db_item));
	(void)df_array_reserve(&prepared_items, items.len);

	const df_library_kind library = df_index_state_library_kind_of(self, folder_path);
	const dd_string folder_name = sys_path_file_name(folder_path);
	const dd_string parent_name = sys_path_file_name(sys_path_folder(folder_path));

	for (size_t i = 0; i < items.len; ++i)
	{
		const df_db_item* item = &items.p[i];
		df_cached_db_item* prep = (df_cached_db_item*)df_array_push(&prepared_items);
		if (prep == NULL)
		{
			continue;
		}
		memset(prep, 0, sizeof *prep);
		prep->path = item->path;
		prep->has_metadata = item->has_metadata;
		prep->metadata = item->metadata;
		prep->metadata_scanned = item->metadata_scanned;
		prep->crc32c = item->crc32c;
		prep->has_phash = df_picture_hashes_from_db(item->phash, &prep->phash);

		if (prep->has_metadata &&
		    df_file_type_has_trait(df_files_file_type_from_name(item->path), DF_FILE_TRAIT_VIDEO_METADATA))
		{
			df_derive_name_values(&prep->metadata, df_index_path_stem(item->path), folder_name, parent_name, library);
		}
	}

	if (found_in_index != NULL && found_in_index->file_count > 0)
	{
		df_array stale_hashes;
		df_array_init(&stale_hashes, sizeof(dd_string));

		df_merge_folder_ctx mc = {folder_path, &prepared_items, &stale_hashes};
		(void)df_index_items_update_folder(&self->items, folder_path, merge_folder_cb, &mc, true);

		if (stale_hashes.count > 0)
		{
			df_array writes;
			df_array_init(&writes, sizeof(df_item_db_write));
			(void)df_array_reserve(&writes, stale_hashes.count);
			for (size_t si = 0; si < stale_hashes.count; ++si)
			{
				df_item_db_write w;
				df_item_db_write_init(&w, *(const dd_string*)df_array_at(&stale_hashes, si));
				w.clear_hashes = true;
				df_item_db_write* slot = (df_item_db_write*)df_array_push(&writes);
				if (slot != NULL)
				{
					*slot = w;
				}
				else
				{
					df_item_db_write_free(&w);
				}
			}
			df_index_state_enqueue_db_writes(self, &writes);
			df_array_free(&writes);
		}
		df_array_free(&stale_hashes);
	}
	else
	{
		const size_t child_count = found_in_index != NULL ? found_in_index->child_count : 0;
		df_index_folder* folder_node = df_index_folder_make(prepared_items.count, child_count);
		if (folder_node != NULL)
		{
			folder_node->path = df_intern(folder_path);
			folder_node->name = df_intern(sys_path_file_name(folder_path));
			folder_node->content_revision = 1;
			folder_node->can_recurse = true;

			df_index_file* files_out = df_index_folder_files_to_fill(folder_node);
			for (size_t i = 0; i < prepared_items.count; ++i)
			{
				const df_cached_db_item* prep = (const df_cached_db_item*)df_array_at(&prepared_items, i);
				files_out[i].name = df_interned_of(prep->path);
				files_out[i].ft = df_files_file_type_from_name(prep->path);
				files_out[i].has_metadata = prep->has_metadata;
				files_out[i].metadata = prep->metadata;
				files_out[i].crc32c = prep->crc32c;
				if (prep->has_phash)
				{
					df_index_file_set_phash(&files_out[i], prep->phash);
				}
				files_out[i].metadata_scanned = prep->metadata_scanned;
				record_file_presence(&files_out[i]);
			}

			if (found_in_index != NULL)
			{
				folder_node->is_in_collection = found_in_index->is_in_collection;
				folder_node->is_excluded = found_in_index->is_excluded;
				folder_node->is_read_only = found_in_index->is_read_only;
				folder_node->can_recurse = found_in_index->can_recurse;
				folder_node->volume = found_in_index->volume;
				folder_node->created = found_in_index->created;
				folder_node->modified = found_in_index->modified;
				folder_node->content_revision = found_in_index->content_revision + 1;
				if (child_count > 0)
				{
					memcpy(df_index_folder_children_to_fill(folder_node), found_in_index->children,
					       child_count * sizeof(dd_string));
				}
			}

			df_index_folder_recompute_presence_summary(folder_node);
			df_index_items_replace(&self->items, folder_path, folder_node);
			df_index_folder_release(folder_node);
		}
	}

	df_index_folder_release(found_in_index);
	df_array_free(&prepared_items);
}
