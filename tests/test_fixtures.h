// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared test infrastructure, fixture management, and utility functions
// used across every test file. The taxonomy is documented in docs/testing.md.

#ifndef DF_TEST_FIXTURES_H
#define DF_TEST_FIXTURES_H

#include "app_command_line.h"
#include "av_player.h"
#include "df_async.h"
#include "files.h"
#include "model.h"
#include "model_db.h"
#include "model_faces_groups.h"
#include "model_index.h"
#include "model_locations.h"
#include "test.h"
#include "ui_controls.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Shared constants ---------------------------------------------------------------------------------------- */

enum
{
	DF_TEST_THUMBNAIL_MAX_DIM = 256,
	DF_TEST_EXPECTED_CACHED_ITEM_COUNT = 49,
	DF_TEST_META_EXIF = 1,
	DF_TEST_META_IPTC = 2,
	DF_TEST_META_XMP = 4,
	DF_TEST_META_ALL = DF_TEST_META_EXIF | DF_TEST_META_IPTC | DF_TEST_META_XMP
};

extern const char DF_TEST_LONG_TEXT[];

/* Writes the path of exe/test, exe/test-formats, or exe/test-generated into out and returns a view. */
dd_string df_test_files_folder(dd_slice_u8 out);
dd_string df_test_formats_folder(dd_slice_u8 out);
dd_string df_test_generated_folder(dd_slice_u8 out);
dd_string df_test_facedetection_folder(dd_slice_u8 out);

/* Counts df_frame_invalidate_view calls matching flags between begin and end. */
void df_test_invalidate_count_begin(uint32_t flags);
uint32_t df_test_invalidate_count_end(void);

/* ---- Temporary files for a test run -------------------------------------------------------------------------- */

/* Private platform data for the test executable, which must outlive the platform's open log and settings. */
dd_status df_test_platform_data_create(dd_string* folder);
size_t df_test_platform_data_remove(void);

/* Overrides the base folder for temporary test files (/test-temp:<path>). */
void df_test_temps_use_base(dd_string folder);

/* Returns a unique file path with suffix ext inside the run's temporary folder. */
dd_string df_test_temps_next_path(dd_string ext, dd_slice_u8 out);

/* Creates and returns a unique subfolder named with prefix inside the run's temporary folder. */
dd_string df_test_temps_next_folder(dd_string name, dd_slice_u8 out);

/* Recursively deletes the run's temporary folder and returns the number of paths that could not be removed. */
size_t df_test_temps_delete_all(void);

void df_test_fixture_run_preserves_other_folders(dd_test* t);

/* Writes bytes to path (creating or truncating). */
bool df_test_write_file(dd_string path, dd_view_u8 bytes);

/* Reads path whole into out_bytes (an initialized df_array of uint8_t). */
dd_status df_test_read_file(dd_string path, df_array* out_bytes);

/* ---- Shared cancellation token ------------------------------------------------------------------------------- */

extern df_cancel df_test_cancel;
extern uint32_t df_test_cancel_gen;

/* ---- Null status sink ---------------------------------------------------------------------------------------- */

typedef struct df_null_status_sink
{
	df_status_sink sink;
	int32_t abort_count;
	int32_t complete_count;
} df_null_status_sink;

void df_null_status_sink_init(df_null_status_sink* s);

/* ---- Shared gazetteer and shared index context --------------------------------------------------------------- */

/* The one gazetteer shared by every test; loaded once per run. */
df_location_cache* df_test_locations(void);
void df_test_locations_shutdown(void);

typedef struct df_test_shared_context
{
	df_location_cache* locations;
	df_index_state test_index;
	df_index_state empty_index;
	bool loaded;
} df_test_shared_context;

/* Returns the shared context, lazily indexing exe/test on first call (outside the caller's tally). */
df_test_shared_context* df_test_shared_context_get(dd_test* t);
void df_test_shared_context_shutdown(void);

/* ---- Per-test headless view/index fixture -------------------------------------------------------------------- */

typedef struct df_test_fixture
{
	dd_test* t;
	df_index_state index;
	df_view_state state;
	df_av_player* player;
	df_async_mode prev_async_mode;
} df_test_fixture;

/* Allocates and initializes a headless fixture with the given async mode. Freed whole by df_test_fixture_destroy. */
df_test_fixture* df_test_fixture_create(dd_test* t, df_async_mode mode);
void df_test_fixture_destroy(df_test_fixture* fx);

/* Opens folder (or df_test_files_folder if empty) in DF_VIEW_TYPE_ITEMS, updating groups and selection. */
bool df_test_fixture_browse(df_test_fixture* fx, dd_string folder);

/* ---- In-memory media fixtures -------------------------------------------------------------------------------- */

dd_status df_make_test_tracker_module(int32_t speed, df_array* out_bytes);
dd_status df_make_test_sid_tune(df_array* out_bytes);
dd_status df_make_test_sid_tune_playing(dd_view_u8 play, df_array* out_bytes);
dd_status df_make_test_c64_program(dd_string text, df_array* out_bytes);

typedef struct df_test_c64_file
{
	dd_string name;
	uint8_t type; /* 0x82 PRG, 0x81 SEQ */
	dd_view_u8 bytes;
} df_test_c64_file;

typedef struct df_test_c64_file_view
{
	const df_test_c64_file* p;
	size_t len;
} df_test_c64_file_view;

dd_status df_make_test_d64(df_test_c64_file_view files, df_array* out_bytes);

/* ---- ICC profile and pixel helpers --------------------------------------------------------------------------- */

dd_status df_matrix_icc_profile(const double colorants[9], df_array* out_bytes);
dd_status df_display_p3_profile(df_array* out_bytes);
dd_status df_srgb_profile(df_array* out_bytes);
double df_mean_channel_difference(const df_image* a, const df_image* b);

/* ---- File scan, turn, metadata, index, and AV helpers -------------------------------------------------------- */

df_file_scan_result df_ff_scan_file(df_files* ff, dd_string path, dd_string xmp_sidecar);
df_rescan_spec df_ff_inspect_rescan(dd_string path);
df_file_scan_result df_ff_scan_after_update(df_files* ff, df_file_update_result* result, dd_string path,
                                            dd_string xmp_sidecar);
df_file_scan_result df_ff_scan_and_load_thumb(df_files* ff, dd_string path, dd_string xmp_sidecar);
df_file_update_result df_ff_turn(df_files* ff, dd_string path, draw_simple_transform t);
const df_image* df_ff_shown_picture(df_files* ff, dd_string path);
dd_string df_detect_xmp_sidecar(dd_string path, dd_slice_u8 out);

void df_expect_metadata(dd_test* t, const df_item_metadata* expected, const df_item_metadata* actual,
                        const char* message, const char* file, int line);
df_item_metadata df_expected_test_jpg(void);
df_item_metadata df_extract_properties(dd_string path, uint32_t meta_flags);
bool df_metadata_from_cache(df_index_state* index, dd_string path, df_item_metadata* out);
df_index_file df_make_index_file_info(int64_t date);

void df_build_index(dd_test* t, df_index_state* index, df_database* db);
int32_t df_count_search_results(df_index_state* index, const df_search* search);
int32_t df_count_search_results_query(df_index_state* index, dd_string query);

/* Adds a person to a picture in an overview a test builds by hand. */
void df_test_add_picture_person(df_overview* o, dd_string path, uint32_t person, bool confirmed);

df_av_player* df_make_test_player(void);
df_av_session* df_make_test_session(df_save_media_position_fn save_fn, void* save_ctx, df_av_wake_fn decode_wake,
                                    void* decode_wake_ctx);

bool df_test_create_directory_symlink(dd_string target, dd_string link_path);

#ifdef __cplusplus
}
#endif

/* Sets one field of an item's shared details: the test form of the copy, change and set that the app does once. */
#define df_test_set_detail(md, field, ...)                                                                             \
	do                                                                                                                 \
	{                                                                                                                  \
		df_item_details test_details = *df_item_details_of(md);                                                        \
		test_details.field = __VA_ARGS__;                                                                              \
		df_item_metadata_set_details(md, &test_details);                                                               \
	} while (0)

#endif
