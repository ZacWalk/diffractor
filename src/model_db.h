// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite database layer for persistent storage. Manages item thumbnails, metadata cache,
// import history, and web service cache with efficient batch writes, and on the same thread the face
// database the face book is kept in (model_db_faces.h); and the import history alone, on a connection of its
// own, for an import without the index.

#ifndef DF_MODEL_DB_H
#define DF_MODEL_DB_H

#include "df_base.h"
#include "files.h"
#include "libdesktop/sys/instance.h"
#include "model_db_faces.h"
#include "model_items.h"
#include "model_property.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct sqlite3;
struct sqlite3_stmt;
struct df_index_state;
struct df_face_search;

/* The index's database, in the profile's cache folder: its file's name, without the extension. */
static const dd_string DF_INDEX_DATABASE_NAME = DD_STR("diffractor-cache");

/* ---- Test seams ---------------------------------------------------------------------------------------------- */

typedef bool df_folder_visit_fn(void* ctx, dd_string folder);
typedef dd_status df_folder_enumerate_fn(void* ctx, dd_string folder, df_array* out_folders);

bool df_database_test_schema_failure_allows_replacement(int32_t sqlite_result);
int32_t df_database_test_set_journal_mode(struct sqlite3* db, dd_string requested);
int32_t df_database_test_probe_journal_mode(struct sqlite3* db);
void df_database_test_fail_next_journal_probe(int32_t sqlite_result);
size_t df_database_test_folder_thumbnail_visit_budget(void);
void df_database_test_visit_folder_thumbnail_candidates(dd_string root, df_folder_visit_fn* visit, void* visit_ctx,
                                                        df_folder_enumerate_fn* enumerate, void* enumerate_ctx);
/* Appends int32_t version numbers to out_versions (initialized df_array of int32_t). */
dd_status df_database_test_metadata_change_versions(df_array* out_versions);
int32_t df_database_test_metadata_version(void);

/* ---- Import history ------------------------------------------------------------------------------------------ */

typedef struct df_item_import
{
	dd_string name;   /* interned */
	int64_t modified; /* sys time */
	uint64_t size;
	int64_t imported; /* sys time */
} df_item_import;

int32_t df_item_import_cmp(const df_item_import* a, const df_item_import* b);
uint64_t df_item_import_hash(const df_item_import* i);

typedef struct df_item_import_set
{
	df_array items; /* df_item_import */
	df_hash by_key; /* df_item_import_hash -> index in items */
} df_item_import_set;

void df_item_import_set_init(df_item_import_set* set);
void df_item_import_set_free(df_item_import_set* set);
void df_item_import_set_clear(df_item_import_set* set);
dd_status df_item_import_set_add(df_item_import_set* set, const df_item_import* item);
bool df_item_import_set_contains(const df_item_import_set* set, const df_item_import* item);

/* The import history alone, in the index's database: what an import without the index reads and adds to.
   A connection of its own, used on one owning thread, beside the index's own in this process or another. */
typedef struct df_import_history
{
	struct sqlite3* db;
} df_import_history;

void df_import_history_init(df_import_history* self);
dd_status df_import_history_open(df_import_history* self, dd_string path, dd_error* error);
void df_import_history_close(df_import_history* self);
dd_status df_import_history_load(const df_import_history* self, df_item_import_set* imports, dd_error* error);
dd_status df_import_history_add(const df_import_history* self, const df_item_import_set* imports, dd_error* error);

/* ---- Database write and read records ------------------------------------------------------------------------- */

/* A write of metadata alone that Diffractor made, from the modified time and orientation the file had to those it
   has: a face record current at the first is stamped with the second, and turned with the picture where its
   orientation alone changed. */
typedef struct df_face_restamp
{
	int64_t from;
	int64_t to;
	dd_orientation orientation_from;
	dd_orientation orientation_to;
} df_face_restamp;

/* Fixed record in df_array for batched database writes. Owns retained references to thumb, cover_art, and faces;
   caller frees with df_item_db_write_free (consumed by df_database_perform_writes_batch). */
typedef struct df_item_db_write
{
	dd_string path; /* interned full path */
	bool has_md;
	bool clear_md;
	df_item_metadata md;
	bool has_modified;
	int64_t modified;
	bool has_media_position;
	double media_position;
	const df_encoded_image* thumb;     /* retained; NULL if none */
	const df_encoded_image* cover_art; /* retained; NULL if none */
	bool has_thumb_scanned;
	int64_t thumb_scanned;
	bool has_metadata_scanned;
	int64_t metadata_scanned;
	bool has_crc32c;
	uint32_t crc32c;
	bool has_phash;
	df_phash_rotations phash;
	bool clear_hashes;
	bool has_faces;
	const df_bytes* faces; /* retained; NULL or empty means remove faces */
	uint64_t faces_session;
	bool has_restamp_faces;
	df_face_restamp restamp_faces;
} df_item_db_write;

void df_item_db_write_init(df_item_db_write* w, dd_string path);
void df_item_db_write_free(df_item_db_write* w);

typedef struct df_db_item
{
	dd_string path; /* interned file name */
	int64_t metadata_scanned;
	bool has_metadata;
	df_item_metadata metadata;
	uint32_t crc32c;
	df_phash_rotations phash;
} df_db_item;

typedef struct df_db_thumbnail
{
	const df_encoded_image* thumb;     /* retained; caller releases */
	const df_encoded_image* cover_art; /* retained; caller releases */
	int64_t last_indexed;              /* sys time */
} df_db_thumbnail;

void df_db_thumbnail_free(df_db_thumbnail* t);

typedef struct df_thumbnail_request
{
	uint64_t item_key;
	dd_string path;   /* interned */
	dd_string folder; /* interned */
	uint64_t generation;
	bool is_folder;
	bool has_thumbnail;
} df_thumbnail_request;

typedef struct df_thumbnail_result
{
	uint64_t item_key;
	dd_string path;                    /* interned */
	const df_encoded_image* thumb;     /* retained; receiver releases */
	const df_encoded_image* cover_art; /* retained; receiver releases */
	int64_t last_indexed;              /* sys time */
	uint64_t generation;
} df_thumbnail_result;

void df_thumbnail_result_free(df_thumbnail_result* r);

/* ---- The index database -------------------------------------------------------------------------------------- */

/* Owned and used by the thread serving DF_QUEUE_DATABASE (except make_thumbnail_request/requests on UI thread and
   has_errors/is_open). */
typedef struct df_database
{
	struct df_index_state* state;
	dd_string db_path; /* interned */
	uint64_t db_thread_id;
	struct sqlite3* db;

	struct sqlite3_stmt* find_web_request;
	struct sqlite3_stmt* find_folder_thumbnail;
	struct sqlite3_stmt* find_thumbnail;

	uint32_t web_cache_pruned_day;
	uint32_t optimized_day;

	df_face_database face_db;
	dd_string face_path; /* interned */
	sys_instance_lock face_writer;
	bool face_unsaved;
	uint64_t face_written;
} df_database;

void df_database_init(df_database* self, struct df_index_state* state);

/* Makes the calling thread the one that owns both connections, before either is opened: what DF_QUEUE_DATABASE runs
   then finds the database closed rather than on the wrong thread, should opening it fail. */
void df_database_serve(df_database* self);

/* Closes both the index connection and the face database. Runs on DF_QUEUE_DATABASE (or after workers stop). */
void df_database_destroy(df_database* self);

bool df_database_is_open(const df_database* self);
bool df_database_has_errors(const df_database* self);

/* Opens the database file in folder/file_name.db and loads the index. Runs on DF_QUEUE_DATABASE. */
dd_status df_database_open(df_database* self, dd_string folder, dd_string file_name, dd_error* error);

/* Reopens the database at self->db_path. Runs on DF_QUEUE_DATABASE. */
dd_status df_database_reopen(df_database* self, dd_error* error);

/* Closes the index connection and finalizes prepared statements. Runs on DF_QUEUE_DATABASE. */
void df_database_close(df_database* self);

/* Loads all cached item_properties rows into self->state. Runs on DF_QUEUE_DATABASE. */
dd_status df_database_load_index_values(const df_database* self, dd_error* error);

/* Loads stored records when search is turned on. Turning it off alone retains them. Runs on DF_QUEUE_DATABASE. */
void df_database_load_face_records(const df_database* self, struct df_face_search* faces);
/* True only after the complete rewrite commits and the old WAL has been truncated. Safe to retry. */
bool df_database_delete_face_records(const df_database* self);
bool df_database_forget_face_book(df_database* self, uint64_t expected_generation);

/* Opens, writes, polls, and closes the face database on DF_QUEUE_DATABASE. */
void df_database_open_faces(df_database* self, dd_string path);
void df_database_write_faces(df_database* self, const df_book_write* write);
void df_database_close_faces(df_database* self);
void df_database_poll_faces(df_database* self);

/* Reads or writes web_service_cache. Runs on DF_QUEUE_DATABASE. out_value is an initialized df_array of uint8_t. */
dd_status df_database_web_service_cache_get(const df_database* self, dd_string key, df_array* out_value);
void df_database_web_service_cache_put(df_database* self, dd_string key, dd_string value);

/* Reads or writes item_imports. Runs on DF_QUEUE_DATABASE. */
void df_database_load_item_imports(const df_database* self, df_item_import_set* out_imports);
void df_database_write_item_imports(const df_database* self, const df_item_import_set* items);

/* Updates last_indexed and prunes expired properties, cache entries, and orphan thumbnails. Runs on DF_QUEUE_DATABASE. */
void df_database_clean(const df_database* self, dd_view_string indexed_items);

/* Loads one item or folder thumbnail. Caller releases out with df_db_thumbnail_free. Runs on DF_QUEUE_DATABASE. */
df_db_thumbnail df_database_load_thumbnail(const df_database* self, dd_string id);
df_db_thumbnail df_database_load_folder_thumbnail(const df_database* self, dd_string folder);

/* Builds thumbnail requests from items. Runs on UI thread. */
df_thumbnail_request df_database_make_thumbnail_request(const df_item* item, uint64_t generation);
dd_status df_database_make_thumbnail_requests(const df_item_set* items, df_array* out_requests);

/* Loads requested thumbnails and publishes them to index. Runs on DF_QUEUE_DATABASE. */
void df_database_load_thumbnails(const df_database* self, struct df_index_state* index, const df_array* requests);

/* Metadata schema upgrade and rescan helpers. Runs on DF_QUEUE_DATABASE. */
typedef bool df_rescan_admits_fn(void* ctx, dd_string name);

void df_database_upgrade_cached_metadata(const df_database* self);
bool df_database_invalidate_cached_metadata(const df_database* self);
bool df_database_request_date_pack_rescan(const df_database* self);
bool df_database_request_rescan(const df_database* self, df_rescan_admits_fn* admits, void* ctx);
bool df_database_request_rescan_since(const df_database* self, int32_t stored_version);

bool df_database_is_audio_or_video_metadata(dd_string name);
bool df_database_is_tracker_module(dd_string name);
bool df_database_is_picture_or_video(dd_string name);
bool df_database_is_picture(dd_string name);

/* Drains pending index and face writes and runs daily PRAGMA optimize. Runs on DF_QUEUE_DATABASE. */
void df_database_perform_writes(df_database* self);

/* Executes a batch of df_item_db_write records in one transaction, freeing each record. Runs on DF_QUEUE_DATABASE. */
void df_database_perform_writes_batch(const df_database* self, df_array* writes);

/* Vacuums (and optionally resets) the index database. Runs on DF_QUEUE_DATABASE. */
dd_status df_database_maintenance(df_database* self, bool is_reset, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
