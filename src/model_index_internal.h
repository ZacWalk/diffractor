// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Helpers shared by the index and its scan workers.

#ifndef DF_MODEL_INDEX_INTERNAL_H
#define DF_MODEL_INDEX_INTERNAL_H

#include "model_index.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/volume.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Probes whether folder sits on a seek-free local volume; returns false on remote/unknown volumes so scans stay
   serial. */
bool df_scan_storage_probe_seek_free(dd_string folder);

/* Combines folder and child name into out, returning an interned dd_string (or empty if out is too small). */
dd_string df_index_combine_path(dd_string folder, dd_string name, dd_slice_u8 out);
dd_string df_index_combine_interned(dd_string folder, dd_string name);
bool df_index_folder_contains_path(dd_string root, dd_string path);
dd_string df_index_path_stem(dd_string name);
void df_index_folder_recompute_presence_summary(df_index_folder* folder);

/* Whether a file's indexed metadata - or, when asked, its thumbnail - is older than the file or its
   XMP sidecar, so it has to be scanned again. */
bool df_needs_scan_impl(const df_index_folder* f, const df_index_file* file, bool thumbnail_needed,
                        bool scan_if_offline);

/* The folders a file's name is read with, and what its collection folder holds. */
typedef struct df_name_context
{
	dd_string folder_path;
	dd_string folder;
	dd_string parent;
	df_library_kind library;
} df_name_context;

void df_populate_file_info(df_index_file* file_node, const sys_entry* fd, dd_string name, bool cache_items_loaded,
                           const df_name_context* names);

/* Internal DB write queue helpers (also used by model_index_scan.c). */
void df_index_state_enqueue_db_write(df_index_state* self, df_item_db_write* write);
void df_index_state_enqueue_db_writes(df_index_state* self, df_array* writes);

/* Collection membership helpers shared with model_index_scan.c. */
bool df_index_state_is_excluded_from_collection(df_index_state* self, dd_string folder);
bool df_index_state_member_takes_subfolders(df_index_state* self, dd_string folder);
void df_index_state_queue_deferred_validation(df_index_state* self, dd_string folder_path, bool rescan);
void df_index_state_add_distinct_other_folders(df_index_state* self, dd_view_string folders);

/* Shell property store / thumbnail helpers shared with queue_scan_offline_thumbnails in model_index_scan.c. */
uint32_t df_read_cached_file_properties(dd_string path, df_item_metadata* properties_out,
                                        const df_encoded_image** thumbnail_out);
uint32_t df_read_shell_thumbnail(dd_string path, ld_size requested_extent, bool allow_network,
                                 const df_encoded_image** thumbnail_out);

/* Validates a DB row's perceptual hash rotations (returns true if usable or declined, false if incomplete). */
bool df_picture_hashes_from_db(df_phash_rotations rotations, df_phash_rotations* out);

/* Test hook invoked after validate_folder takes its snapshot on each publication attempt. */
typedef void df_test_validate_snapshot_fn(void* ctx, dd_string folder, int32_t attempt);
void df_index_set_test_after_validate_folder_snapshot(df_test_validate_snapshot_fn* fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
