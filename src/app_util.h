// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Utility functions for file operations. Includes rename templating, import/sync
// analysis, collection management, preparation of files to share, and file operation helpers.

#ifndef DF_APP_UTIL_H
#define DF_APP_UTIL_H

#include "app_icons.h"
#include "app_settings.h"
#include "df_base.h"
#include "files.h"
#include "model_db.h"
#include "model_index.h"
#include "model_items.h"
#include "platform_media_shell.h"
#include "util_interfaces.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/volume.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_state;
struct df_view_state;

static const dd_string DF_DOC_TEMPLATE_URL = DD_STR("https://www.diffractor.com/docs/template");

/* ---- Encode & update helpers --------------------------------------------------------------------------------- */

/* The encoding a command that rewrites pixels uses: the user's save settings, as the editor uses them. */
static inline df_file_encode_params df_make_file_encode_params(void)
{
	const df_settings* s = df_setting();
	df_file_encode_params result = df_file_encode_params_default();
	result.jpeg_save_quality = s->jpeg_save_quality;
	result.webp_quality = s->webp_quality;
	result.webp_lossless = s->webp_lossless;
	result.jxl_quality = s->jxl_quality;
	result.jxl_lossless = s->jxl_lossless;
	result.avif_quality = s->avif_quality;
	result.avif_lossless = s->avif_lossless;
	return result;
}

static inline bool df_failed_write_needs_forced_rescan(const df_file_update_result* result)
{
	return df_file_op_result_failed(&result->op) && result->live_file_maybe_changed;
}

static inline bool df_update_result_revalidates_folder(const df_file_update_result* result)
{
	return df_file_op_result_success(&result->op) || result->live_file_maybe_changed;
}

/* What a metadata write does, as the session's recent changes name it: "Tag: +beach -winter", or the title given.
   Writes into out and returns a view of it. */
dd_string df_describe_edits(const df_metadata_edits* edits, dd_string title, dd_slice_u8 out);

/* ---- Rename planning ----------------------------------------------------------------------------------------- */

typedef struct df_rename_sidecar
{
	dd_string source;      /* interned */
	dd_string destination; /* interned */
	bool destination_exists;
	sys_file_info source_attributes;
	sys_file_info destination_attributes;
} df_rename_sidecar;

typedef struct df_rename_item
{
	dd_string source;      /* interned */
	dd_string destination; /* interned */
	bool is_folder;
	bool destination_exists;
	df_array sidecars; /* df_rename_sidecar */
	sys_file_info source_attributes;
	sys_file_info destination_attributes;
	df_collision_policy policy;
	dd_string original_name; /* interned */
	dd_string new_name;      /* interned */
	bool valid;
	bool noop;
	/* True when the requested name already exists or duplicates another row in this plan. */
	bool collides;
	/* True when the collision policy resolved this row by leaving it alone. */
	bool skipped;
	/* True when the collision policy resolved this row by choosing a different name. */
	bool renamed_to_avoid_collision;
} df_rename_item;

typedef struct df_rename_item_view
{
	const df_rename_item* p;
	size_t len;
} df_rename_item_view;

typedef struct df_rename_source
{
	dd_string source;        /* interned */
	dd_string original_name; /* interned */
	df_item_metadata metadata;
	bool has_metadata;
	int64_t media_created;
	bool is_folder;
	df_array sidecars; /* dd_string (interned) */
} df_rename_source;

typedef struct df_rename_source_view
{
	const df_rename_source* p;
	size_t len;
} df_rename_source_view;

/* A folder item's path carries an empty name and sys_path_info reports for a directory, so existence for a rename
   row has to be tested against the right kind of path. */
bool df_rename_path_exists(dd_string path, bool is_folder);

/* Identity key for a rename path (folder or file), allocated in arena. */
dd_string df_rename_path_key(dd_string path, bool is_folder, dd_arena* arena);

/* Snapshots items into out_sources (initialized df_array of df_rename_source). UI thread. */
dd_status df_snapshot_rename_sources(const df_item_set* items, df_array* out_sources);
void df_rename_sources_free(df_array* sources);

/* Applies the named collision policy. Block Run leaves colliding rows invalid so df_can_rename_items refuses;
   Skip marks them noop; Replace allows overwrite; Auto-rename picks the next free " (n)" suffix.
   out_renames must be an initialized df_array of df_rename_item. */
dd_status df_calc_item_renames(const df_item_set* items, dd_string template_name, int32_t start,
                               df_collision_policy policy, df_array* out_renames);
dd_status df_calc_item_renames_from_sources(df_rename_source_view sources, dd_string template_name, int32_t start,
                                            df_collision_policy policy, df_array* out_renames);
void df_rename_items_free(df_array* renames);

bool df_can_rename_items(df_rename_item_view renames);
int32_t df_count_rename_collisions(df_rename_item_view renames, df_collision_policy policy);

dd_string df_format_sequence(dd_string original_name, dd_string template_name, int32_t seq, dd_slice_u8 out);

/* ---- Import planning and execution --------------------------------------------------------------------------- */

typedef struct df_folder_scan_item_view
{
	const df_folder_scan_item* p;
	size_t len;
} df_folder_scan_item_view;

typedef struct df_portable_file_view
{
	const df_portable_file* p;
	size_t len;
} df_portable_file_view;

typedef df_portable_copy_result df_device_copier_fn(void* ctx, df_portable_copy_view copies);

typedef struct df_import_options
{
	dd_string dest_folder;    /* interned or caller-owned */
	dd_string source_filter;  /* interned or caller-owned */
	dd_string dest_structure; /* interned or caller-owned */

	bool is_move;
	bool set_created_date;
	bool rename_different_attributes;
	bool skip_non_media; /* leave files that are not photos, videos or audio; a photo's sidecars go with it */
	df_collision_policy collision;
} df_import_options;

df_import_options df_make_import_options(dd_slice_u8 dest_structure_buf);

typedef struct df_import_source
{
	char text[DF_LINE_CAP];
	dd_string path; /* interned */
	bool selected;
	df_item_set items;
	df_portable_device device;
} df_import_source;

typedef enum df_import_action
{
	DF_IMPORT_ACTION_IMPORT = 0,
	DF_IMPORT_ACTION_ALREADY_EXISTS,
	DF_IMPORT_ACTION_ALREADY_IMPORTED,
	DF_IMPORT_ACTION_NOT_MEDIA
} df_import_action;

typedef struct df_import_failure
{
	dd_string source;  /* interned */
	dd_string message; /* interned */
} df_import_failure;

typedef struct df_import_path_move
{
	dd_string from; /* interned */
	dd_string to;   /* interned */
} df_import_path_move;

typedef struct df_import_result
{
	dd_string folder; /* interned */
	df_item_import_set imports;
	df_array created; /* dd_string (interned) */
	df_array moved;   /* df_import_path_move */
	uint32_t refused;
	uint32_t dates_unset;
	uint32_t sidecars_left;
	dd_string retained_sidecar;
	df_array failures; /* df_import_failure */
} df_import_result;

void df_import_result_init(df_import_result* r);
void df_import_result_free(df_import_result* r);

typedef struct df_import_sidecar_move
{
	dd_string source;      /* interned */
	dd_string destination; /* interned */
	sys_file_info source_fi;
	sys_file_info destination_fi;
	bool source_exists;
	bool destination_exists;
} df_import_sidecar_move;

typedef struct df_import_analysis_item
{
	dd_string source;      /* interned */
	dd_string destination; /* interned */
	df_import_action action;
	int64_t created_date;
	df_item_import import_rec;
	bool already_exists;
	bool in_collection;   /* the collection holds a file of the same contents, whatever its name */
	dd_string sub_folder; /* interned */
	sys_file_info source_fi;
	sys_file_info destination_fi;
	bool source_exists;
	bool destination_exists;
	df_array sidecars; /* df_import_sidecar_move */
} df_import_analysis_item;

typedef struct df_import_analysis_group
{
	dd_string folder; /* interned */
	df_array items;   /* df_import_analysis_item */
} df_import_analysis_group;

typedef struct df_import_analysis_result
{
	df_array groups; /* df_import_analysis_group */
} df_import_analysis_result;

void df_import_analysis_result_init(df_import_analysis_result* r);
void df_import_analysis_result_free(df_import_analysis_result* r);

/* Confirms a path still holds the file the user reviewed. A query that fails counts as changed. */
bool df_unchanged_since_analysis(dd_string path, int64_t modified, uint64_t size);

dd_status df_import_analysis(df_folder_scan_item_view src_items, const df_import_options* options,
                             const df_item_import_set* previous_imported, const df_cancel* cancel, uint32_t cancel_gen,
                             df_import_analysis_result* out);

/* Marks in_collection on each file to import that the collection index knows holds a byte-identical copy of. Reads
   files, so worker threads only; cancelling leaves the rest unmarked. */
dd_status df_import_mark_in_collection(struct df_index_state* index, df_import_analysis_result* analysis,
                                       const df_cancel* cancel, uint32_t cancel_gen);

dd_status df_import_copy(struct df_index_state* index, const df_status_sink* results,
                         const df_import_analysis_result* src_items, const df_import_options* options,
                         const df_cancel* cancel, uint32_t cancel_gen, df_import_result* out);

bool df_calc_import_selected_source(const struct df_view_state* s, df_import_source* out);
dd_status df_calc_import_sources(const df_import_source* selected_source, df_array* out_sources);

typedef struct df_device_staging
{
	size_t staged;
	size_t previously_imported;
	df_array unreadable; /* dd_string (interned) */
	dd_status stopped;
	uint64_t short_of_space;
} df_device_staging;

void df_device_staging_init(df_device_staging* s);
void df_device_staging_free(df_device_staging* s);

df_device_staging df_stage_device_files(df_portable_file_view files, const df_item_import_set* previous_imported,
                                        dd_string staging, df_device_copier_fn* copy, void* copy_ctx);

dd_string df_device_staging_root(dd_slice_u8 out);
dd_string df_device_staging_folder(const df_portable_device* device, dd_slice_u8 out);
dd_string df_device_staging_lock_name(uint32_t process_id, dd_slice_u8 out);
void df_clear_abandoned_device_staging(dd_string root);

/* Filters drives_block (from sys_drives_scan) to at most max removable drives with valid capacity.
   out_drives is an initialized df_array of sys_drive. */
dd_status df_import_source_drives(const dd_block* drives_block, size_t max, df_array* out_drives);
dd_string df_describe_import_drive(const sys_drive* d, const dd_block* drives_block, dd_slice_u8 out);

size_t df_count_imports_in_group(const df_array* items);

/* Returns true when path's stem ends with ".original" (case-insensitive). */
bool df_path_is_original(dd_string path);

size_t df_count_imports(const df_import_analysis_result* items);
size_t df_count_imports_in_collection(const df_import_analysis_result* items);
size_t df_count_import_collisions(const df_import_analysis_result* items);
size_t df_count_import_colliding_writes(const df_import_analysis_result* items);

/* ---- Sync planning and execution ----------------------------------------------------------------------------- */

typedef enum df_sync_action
{
	DF_SYNC_NONE = 0,
	DF_SYNC_COPY_LOCAL,
	DF_SYNC_COPY_REMOTE,
	DF_SYNC_DELETE_LOCAL,
	DF_SYNC_DELETE_REMOTE,
	DF_SYNC_CONFLICT
} df_sync_action;

df_sync_action df_calc_sync_action(bool local_exists, bool remote_exists, int64_t local_modified,
                                   int64_t remote_modified, uint64_t local_size, uint64_t remote_size,
                                   bool sync_local_remote, bool sync_remote_local, bool sync_delete_local,
                                   bool sync_delete_remote);

typedef struct df_sync_analysis_item
{
	dd_string name;        /* interned */
	dd_string local_path;  /* interned */
	dd_string remote_path; /* interned */
	sys_file_info local_fi;
	sys_file_info remote_fi;
	bool local_exists;
	bool remote_exists;
	dd_string local_root;  /* interned */
	dd_string remote_root; /* interned */
	df_sync_action action;
	bool has_delete_crc;
	uint32_t delete_crc;
} df_sync_analysis_item;

typedef struct df_sync_analysis_group
{
	dd_string relative; /* interned */
	df_array items;     /* df_sync_analysis_item */
} df_sync_analysis_group;

typedef enum df_sync_invalid_reason
{
	DF_SYNC_INVALID_NONE = 0,
	DF_SYNC_INVALID_EMPTY_PATHS,
	DF_SYNC_INVALID_OVERLAPPING_PATHS,
	DF_SYNC_INVALID_FOLDER_UNREADABLE,
	DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT
} df_sync_invalid_reason;

typedef struct df_sync_analysis_result
{
	df_array groups;      /* df_sync_analysis_group */
	df_array local_roots; /* dd_string, all possible counterparts for a remote deletion */
	bool valid;
	df_sync_invalid_reason reason;
	dd_string invalid_folder; /* interned */
} df_sync_analysis_result;

void df_sync_analysis_result_init(df_sync_analysis_result* r);
void df_sync_analysis_result_free(df_sync_analysis_result* r);

dd_string df_sync_invalid_message(const df_sync_analysis_result* analysis, dd_slice_u8 out);
uint32_t df_count_sync_actions(const df_sync_analysis_result* analysis);
uint32_t df_count_sync_actions_of(const df_sync_analysis_result* analysis, df_sync_action action);

dd_status df_sync_analysis(const df_index_roots* local_roots, dd_string remote_path, bool sync_local_remote,
                           bool sync_remote_local, bool sync_delete_local, bool sync_delete_remote,
                           const df_cancel* cancel, uint32_t cancel_gen, dd_view_string without_subfolders,
                           df_sync_analysis_result* out);

typedef struct df_sync_run_result
{
	df_array folders_changed; /* dd_string (interned) */
	uint32_t refused;
} df_sync_run_result;

void df_sync_run_result_init(df_sync_run_result* r);
void df_sync_run_result_free(df_sync_run_result* r);

dd_status df_sync_copy(const df_status_sink* status, const df_sync_analysis_result* analysis_result,
                       const df_cancel* cancel, uint32_t cancel_gen, df_sync_run_result* out);

/* ---- Collection, conversion, sharing, and file helpers ------------------------------------------------------- */

void df_toggle_collection_entry(df_settings_index* collection_settings, dd_string folder, bool is_remove);

/* out_names is an initialized df_array of dd_string (interned). */
dd_status df_check_overwrite(dd_string write_folder, const df_item_set* items, dd_string new_extension,
                             df_array* out_names);

typedef struct df_convert_source
{
	dd_string path; /* interned */
	ld_size dimensions;
	dd_string xmp; /* interned */
} df_convert_source;

typedef struct df_convert_source_view
{
	const df_convert_source* p;
	size_t len;
} df_convert_source_view;

/* out_sources is an initialized df_array of df_convert_source. UI thread. */
dd_status df_snapshot_convert_sources(const df_item_set* items, df_array* out_sources);

typedef struct df_convert_item_plan
{
	df_convert_source source;
	sys_file_info source_fi;
	dd_string destination; /* interned */
	bool collides;
	sys_file_info destination_fi;
	bool skipped;
	bool renamed_to_avoid_collision;
} df_convert_item_plan;

/* out_plans is an initialized df_array of df_convert_item_plan. */
dd_status df_plan_convert_outputs(dd_string write_folder, df_convert_source_view sources, dd_string new_extension,
                                  df_collision_policy policy, df_array* out_plans);

dd_string df_next_free_destination(dd_string destination, dd_slice_u8 out);

/* Writes bytes atomically beside path and replaces/moves onto path. Returns empty string on success,
   or error message in err_out on failure. */
dd_string df_save_file_replacing(dd_string path, dd_view_u8 bytes, bool fail_if_exists, dd_slice_u8 err_out);

/* Reads a document whole as uint8_t bytes into out_bytes (initialized df_array of uint8_t). */
dd_status df_read_text_file(dd_string path, uint64_t max_bytes, df_array* out_bytes);

dd_string df_format_collision_summary(df_collision_policy policy, int32_t count, dd_slice_u8 out);

typedef struct df_outgoing_options
{
	bool zip;
	bool convert_to_jpeg;
	int32_t max_side;
} df_outgoing_options;

static inline bool df_outgoing_options_writes_copies(const df_outgoing_options* o)
{
	return o->zip || o->convert_to_jpeg || o->max_side > 0;
}

typedef struct df_outgoing_files
{
	df_array paths; /* dd_string (interned) */
	bool success;
	char error[DF_MESSAGE_CAP];
} df_outgoing_files;

void df_outgoing_files_init(df_outgoing_files* f);
void df_outgoing_files_free(df_outgoing_files* f);

dd_string df_outgoing_staging_folder(dd_slice_u8 out);
void df_clear_outgoing_staging(dd_string staging);

void df_prepare_outgoing_files(dd_view_string sources, const df_outgoing_options* options, dd_string staging,
                               const df_status_sink* status, df_outgoing_files* out);

int64_t df_adjusted_item_date(int64_t created, int64_t new_start, int64_t original_start);
dd_string df_adjust_date_source_name(const df_item_metadata* md);

df_icon df_drive_icon(sys_drive_type d);

bool df_is_excluded(const df_index_roots* roots, dd_string path);

typedef struct df_move_or_copy_result
{
	df_file_op_result op;
	df_array created_files;   /* dd_string (interned) */
	df_array created_folders; /* dd_string (interned) */
} df_move_or_copy_result;

/* Moves or copies files and folders into target, auto-renaming on collision unless replace_existing is true. An item
   moved into the folder it is in stays as it is, and one copied there takes the next free name; a folder that replaces
   another is merged into it. Caller frees result with df_move_or_copy_result_free. */
df_move_or_copy_result df_move_or_copy(dd_view_string files, dd_view_string folders, dd_string target, bool is_move,
                                       bool replace_existing);

/* Frees arrays owned by r. */
void df_move_or_copy_result_free(df_move_or_copy_result* r);

/* How many of files and folders would land on an existing item in target, not counting one that is already there
   itself; *out_first, when given, is set to the first such name (interned) or empty. It reads the disk, so a worker
   calls it, or the UI thread just before a transfer the user asked for. Any thread. */
size_t df_transfer_collisions(dd_string target, dd_view_string files, dd_view_string folders, dd_string* out_first);

/* Scalar baseline area-average downscale for SIMD parity testing. */
dd_status df_area_downscale_baseline(dd_image_view src, dd_arena* scratch, dd_image_slice dst);

/* Records folder in written_folders if result revalidates it, preserves the first error message, and returns
   DF_ITEM_SUCCESS or DF_ITEM_FAIL. */
df_item_status df_apply_batch_update_result(df_array* written_folders, dd_string folder, dd_slice_u8 first_error,
                                            const df_file_update_result* result);

/* Test hook: overrides sidecar destination writes during df_import_copy. Pass NULL to clear. */
void df_test_import_sidecar_write_override(bool (*fn)(void* ctx, dd_string path, df_file_op_result* out_res),
                                           void* ctx);

/* Test hook: invoked right before df_import_copy rolls back a destination sidecar. Pass NULL to clear. */
void df_test_before_import_rollback_cleanup(void (*fn)(void* ctx, dd_string path), void* ctx);

typedef struct df_folder_group_entry
{
	dd_string folder;
	uint32_t first;
	uint32_t count;
} df_folder_group_entry;

typedef struct df_folder_groups
{
	df_array groups;   /* df_folder_group_entry */
	df_array order;    /* uint32_t */
	df_array group_of; /* uint32_t */
	df_hash table;
} df_folder_groups;

void df_folder_groups_init(df_folder_groups* fg);
void df_folder_groups_free(df_folder_groups* fg);
void df_folder_groups_clear(df_folder_groups* fg);
void df_folder_groups_build(df_folder_groups* fg, size_t count, dd_string (*folder_of)(const void* ctx, size_t index),
                            bool (*include)(const void* ctx, size_t index), const void* ctx);

#ifdef __cplusplus
}
#endif

#endif
