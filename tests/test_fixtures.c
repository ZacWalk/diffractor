// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared test fixture implementations -- temporary folder management, scanning helpers,
// metadata comparison, index building, the shared gazetteer, the null AV host, and in-memory
// generated media and ICC profile fixtures.

#include "test_fixtures.h"

#include "app.h"
#include "app_commands.h"
#include "app_search.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/date.h"
#include "metadata.h"
#include "model_search_index.h"
#include "view_selector.h"

#include <math.h>
#include <stdio.h>

const char DF_TEST_LONG_TEXT[] =
	"The Commodore 64, also known as the C64, C-64, C= 64, or occasionally CBM 64 or VIC-64, is an 8-bit home "
	"computer introduced in January 1982 by Commodore International. "
	"It is listed in the Guinness World Records as the highest-selling single computer model of all time, with "
	"independent estimates placing the number sold between 10 and 17 million units. "
	"Volume production started in early 1982, with machines being released on to the market in August at a price of "
	"US $595(roughly equivalent to $1, 500 in 2015)."
	"Preceded by the Commodore VIC - 20 and Commodore PET, the C64 takes its name from its 64 kilobytes(65, 536 "
	"bytes) of RAM, and has technologically superior sound and graphical specifications when compared to some earlier "
	"systems such as the Apple II and Atari 800, with multi - color sprites and a more advanced sound processor.";

df_cancel df_test_cancel = {0};
uint32_t df_test_cancel_gen = 0;

/* ---- Folder paths -------------------------------------------------------------------------------------------- */

static dd_string exe_sub_folder(dd_string sub, dd_slice_u8 out)
{
	uint8_t exe_buf[DF_PATH_CAP];
	dd_string exe = df_string_empty();
	if (sys_folder_path(SYS_FOLDER_EXECUTABLE, dd_slice_of(exe_buf, sizeof exe_buf), &exe, NULL) != DD_OK)
	{
		return df_string_empty();
	}
	return df_path_combine(exe, sub, out);
}

dd_string df_test_files_folder(dd_slice_u8 out)
{
	return exe_sub_folder(df_cs("test"), out);
}

dd_string df_test_formats_folder(dd_slice_u8 out)
{
	return exe_sub_folder(df_cs("test-formats"), out);
}

dd_string df_test_generated_folder(dd_slice_u8 out)
{
	return exe_sub_folder(df_cs("test-generated"), out);
}

/* ---- Temporary files ----------------------------------------------------------------------------------------- */

typedef struct df_temps_state
{
	bool initialized;
	char base[DF_PATH_CAP];
	char run_dir[DF_PATH_CAP];
	uint32_t counter;
} df_temps_state;

static df_temps_state g_temps;
static char g_platform_data[DF_PATH_CAP];

static void ensure_dir_recursive(dd_string path)
{
	sys_file_info fi;
	if (sys_path_info(path, &fi, NULL) == DD_OK && fi.kind == SYS_KIND_DIRECTORY)
	{
		return;
	}
	const dd_string parent = sys_path_folder(path);
	if (parent.len > 0 && parent.len < path.len)
	{
		ensure_dir_recursive(parent);
	}
	(void)sys_dir_create(path, NULL);
}

static size_t remove_tree_recursive(dd_string dir, int32_t depth)
{
	if (depth > 32)
	{
		return 1;
	}
	size_t errors = 0;
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(dir, &it, NULL) == DD_OK)
	{
		/* On the heap, not in each level's frame: the levels nest, so a frame per level would grow with the tree. */
		typedef struct remove_scratch
		{
			sys_dir_entry entries[32];
			uint8_t names[8192];
			char child[DF_PATH_CAP];
		} remove_scratch;
		remove_scratch* scratch = dd_alloc(df_alloc(), sizeof *scratch);
		if (scratch == NULL)
		{
			errors += 1;
		}
		else
		{
			size_t count = 0;
			for (;;)
			{
				const dd_status s = sys_dir_next(&it, (sys_dir_entries){scratch->entries, 32},
				                                 dd_slice_of(scratch->names, sizeof scratch->names), &count, NULL);
				if (s != DD_OK || count == 0)
				{
					break;
				}
				for (size_t i = 0; i < count; ++i)
				{
					const int n = snprintf(scratch->child, sizeof scratch->child, "%.*s/%.*s", (int)dir.len,
					                       (const char*)dir.p, (int)scratch->entries[i].name.len,
					                       (const char*)scratch->entries[i].name.p);
					if (n <= 0 || (size_t)n >= sizeof scratch->child)
					{
						errors += 1;
						continue;
					}
					const dd_string child_s = dd_string_make((const uint8_t*)scratch->child, (size_t)n);
					if (scratch->entries[i].info.kind == SYS_KIND_DIRECTORY)
					{
						errors += remove_tree_recursive(child_s, depth + 1);
					}
					else
					{
						(void)sys_path_set_attributes(child_s, 0, NULL);
						if (sys_path_delete(child_s, NULL) != DD_OK)
						{
							errors += 1;
						}
					}
				}
			}
			dd_free(df_alloc(), scratch, sizeof *scratch);
		}
		sys_dir_close(&it);
	}
	(void)sys_path_set_attributes(dir, 0, NULL);
	if (sys_dir_remove(dir, NULL) != DD_OK)
	{
		errors += 1;
	}
	return errors;
}

dd_status df_test_platform_data_create(dd_string* folder)
{
	char tmp[DF_PATH_CAP];
	dd_string root = df_string_empty();
	const dd_status found = sys_folder_path(SYS_FOLDER_TEMP, dd_slice_of(tmp, sizeof tmp), &root, NULL);
	if (found != DD_OK)
	{
		return found;
	}
	char name[80];
	(void)snprintf(name, sizeof name, "diffractor-platform-test-%" PRIu32 "-%" PRIu64, sys_process_id(), df_now_ms());
	const dd_string path = df_path_combine(root, df_cs(name), dd_slice_of(g_platform_data, sizeof g_platform_data));
	if (path.len == 0)
	{
		return DD_TOO_LARGE;
	}
	const dd_status made = sys_dir_create(path, NULL);
	if (made != DD_OK)
	{
		g_platform_data[0] = '\0';
		return made;
	}
	*folder = path;
	return DD_OK;
}

size_t df_test_platform_data_remove(void)
{
	const size_t errors = g_platform_data[0] != '\0' ? remove_tree_recursive(df_cs(g_platform_data), 0) : 0;
	g_platform_data[0] = '\0';
	return errors;
}

static dd_status create_temp_run(dd_string base, dd_slice_u8 out, dd_string* run)
{
	*run = df_string_empty();
	if (base.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	ensure_dir_recursive(base);
	char name[80];
	(void)snprintf(name, sizeof name, "diffractor-test-%" PRIu32 "-%" PRIu64, sys_process_id(), df_now_ms());
	const dd_string path = df_path_combine(base, df_cs(name), out);
	if (path.len == 0)
	{
		return DD_TOO_LARGE;
	}
	const dd_status made = sys_dir_create(path, NULL);
	if (made == DD_OK)
	{
		*run = path;
	}
	return made;
}

static bool temps_ensure_init(void)
{
	if (g_temps.initialized)
	{
		return true;
	}
	if (g_temps.base[0] == '\0')
	{
		uint8_t tmp_buf[DF_PATH_CAP];
		dd_string tmp = df_string_empty();
		if (sys_folder_path(SYS_FOLDER_TEMP, dd_slice_of(tmp_buf, sizeof tmp_buf), &tmp, NULL) == DD_OK)
		{
			df_text_copy(dd_slice_of((uint8_t*)g_temps.base, sizeof g_temps.base), tmp);
		}
	}
	dd_string run;
	const dd_status status = create_temp_run(df_cs(g_temps.base), dd_slice_of(g_temps.run_dir, sizeof g_temps.run_dir),
	                                         &run);
	g_temps.initialized = status == DD_OK;
	if (!g_temps.initialized)
	{
		g_temps.run_dir[0] = '\0';
		(void)sys_console_write_text(SYS_STREAM_ERR, df_cs("Could not create the test run's fixture folder.\n"), NULL);
	}
	return g_temps.initialized;
}

void df_test_temps_use_base(dd_string folder)
{
	df_text_copy(dd_slice_of((uint8_t*)g_temps.base, sizeof g_temps.base), folder);
	g_temps.initialized = false;
}

dd_string df_test_temps_next_path(dd_string ext, dd_slice_u8 out)
{
	if (!temps_ensure_init())
	{
		return df_string_empty();
	}
	g_temps.counter += 1;
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%s%cf%" PRIu32 "%.*s", g_temps.run_dir, (char)df_path_separator(),
	                       g_temps.counter, (int)ext.len, ext.p != NULL ? (const char*)ext.p : "");
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

dd_string df_test_temps_next_folder(dd_string name, dd_slice_u8 out)
{
	if (!temps_ensure_init())
	{
		return df_string_empty();
	}
	g_temps.counter += 1;
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%s%cd%" PRIu32 "-%.*s", g_temps.run_dir, (char)df_path_separator(),
	                       g_temps.counter, (int)name.len, name.p != NULL ? (const char*)name.p : "dir");
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	const dd_string folder = df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
	ensure_dir_recursive(folder);
	return folder;
}

/* A caller-supplied base can contain directories this run does not own, including another active runner. */
void df_test_fixture_run_preserves_other_folders(dd_test* t)
{
	uint8_t base_buf[DF_PATH_CAP], other_buf[DF_PATH_CAP], run_buf[DF_PATH_CAP];
	const dd_string base = df_test_temps_next_folder(df_cs("independent-runs"), dd_slice_of(base_buf, sizeof base_buf));
	if (!DD_EXPECT(t, base.len > 0))
	{
		return;
	}
	const dd_string other = df_path_combine(base, df_cs("diffractor-test-1-1"),
	                                        dd_slice_of(other_buf, sizeof other_buf));
	const int64_t older = sys_utc_now() - (int64_t)(TXT_DATE_INTERVALS_PER_DAY / 12);
	if (!DD_EXPECT_OK(t, sys_dir_create(other, NULL)) ||
	    !DD_EXPECT_OK(t, sys_path_set_times(other, SYS_TIME_UNSET, older, SYS_TIME_UNSET, NULL)))
	{
		return;
	}
	dd_string run;
	if (DD_EXPECT_OK(t, create_temp_run(base, dd_slice_of(run_buf, sizeof run_buf), &run)))
	{
		sys_file_info info;
		DD_EXPECT_OK(t, sys_path_info(other, &info, NULL));
		DD_EXPECT_EQ_U64(t, 0, remove_tree_recursive(run, 0));
		DD_EXPECT_OK(t, sys_path_info(other, &info, NULL));
	}
}

size_t df_test_temps_delete_all(void)
{
	if (!g_temps.initialized || g_temps.run_dir[0] == '\0')
	{
		return 0;
	}
	const size_t errors = remove_tree_recursive(df_cs(g_temps.run_dir), 0);
	g_temps.initialized = false;
	g_temps.run_dir[0] = '\0';
	if (errors > 0)
	{
		char msg[512];
		const int n = snprintf(msg, sizeof msg,
		                       "  FAIL  temporary fixture cleanup\n        %zu path(s) could not be "
		                       "deleted\n",
		                       errors);
		if (n > 0)
		{
			(void)sys_console_write_text(SYS_STREAM_OUT, dd_string_make((const uint8_t*)msg, (size_t)n), NULL);
		}
	}
	return errors;
}

bool df_test_write_file(dd_string path, dd_view_u8 bytes)
{
	sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	sys_file f;
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return false;
	}
	size_t done = 0;
	const dd_status ws = bytes.len == 0 ? DD_OK : sys_file_write_at(&f, 0, bytes, &done, NULL);
	sys_file_close(&f);
	return ws == DD_OK && done == bytes.len;
}

dd_status df_test_read_file(dd_string path, df_array* out_bytes)
{
	size_t needed = 0;
	dd_status s = sys_file_read_all(path, (dd_slice_u8){NULL, 0}, &needed, NULL);
	if (s != DD_OK && s != DD_TOO_SMALL)
	{
		return s;
	}
	if (needed > (size_t)256 * 1024 * 1024)
	{
		return DD_TOO_LARGE;
	}
	df_array_clear(out_bytes);
	if (needed == 0)
	{
		return DD_OK;
	}
	s = df_array_reserve(out_bytes, needed);
	if (s != DD_OK)
	{
		return s;
	}
	size_t got = 0;
	s = sys_file_read_all(path, (dd_slice_u8){out_bytes->p, needed}, &got, NULL);
	if (s == DD_OK)
	{
		out_bytes->count = got;
	}
	return s;
}

/* ---- Null status sink ---------------------------------------------------------------------------------------- */

static void null_sink_start_item(void* ctx, dd_string name)
{
	(void)ctx;
	(void)name;
}

static void null_sink_end_item(void* ctx, dd_string name, df_item_status status)
{
	(void)ctx;
	(void)name;
	(void)status;
}

static bool null_sink_has_failures(void* ctx)
{
	(void)ctx;
	return false;
}

static void null_sink_abort(void* ctx, dd_string error_message)
{
	(void)error_message;
	df_null_status_sink* s = (df_null_status_sink*)ctx;
	s->abort_count += 1;
}

static void null_sink_complete(void* ctx, dd_string message)
{
	(void)message;
	df_null_status_sink* s = (df_null_status_sink*)ctx;
	s->complete_count += 1;
}

static void null_sink_show_errors(void* ctx)
{
	(void)ctx;
}

static void null_sink_message(void* ctx, dd_string message, int64_t pos, int64_t total)
{
	(void)ctx;
	(void)message;
	(void)pos;
	(void)total;
}

static void null_sink_show_message(void* ctx, dd_string message)
{
	(void)ctx;
	(void)message;
}

static bool null_sink_is_canceled(void* ctx)
{
	(void)ctx;
	return false;
}

static void null_sink_wait_for_complete(void* ctx)
{
	(void)ctx;
}

void df_null_status_sink_init(df_null_status_sink* s)
{
	memset(s, 0, sizeof *s);
	s->sink.ctx = s;
	s->sink.start_item = null_sink_start_item;
	s->sink.end_item = null_sink_end_item;
	s->sink.has_failures = null_sink_has_failures;
	s->sink.abort = null_sink_abort;
	s->sink.complete = null_sink_complete;
	s->sink.show_errors = null_sink_show_errors;
	s->sink.message = null_sink_message;
	s->sink.show_message = null_sink_show_message;
	s->sink.is_canceled = null_sink_is_canceled;
	s->sink.wait_for_complete = null_sink_wait_for_complete;
}

/* ---- Shared gazetteer and shared index context --------------------------------------------------------------- */

static df_location_cache g_locations;
static bool g_locations_inited = false;

df_location_cache* df_test_locations(void)
{
	const dd_allocator* saved = df_alloc();
	df_alloc_use(NULL);
	if (!g_locations_inited)
	{
		df_location_cache_init(&g_locations);
		g_locations_inited = true;
	}
	if (!df_location_cache_is_index_loaded(&g_locations))
	{
		df_location_cache_load_index(&g_locations);
	}
	df_alloc_use(saved == df_alloc_process() ? NULL : saved);
	return &g_locations;
}

void df_test_locations_shutdown(void)
{
	if (g_locations_inited)
	{
		df_location_cache_free(&g_locations);
		df_location_cache_shutdown();
		g_locations_inited = false;
	}
}

static df_test_shared_context g_shared;
static bool g_shared_inited = false;

df_test_shared_context* df_test_shared_context_get(dd_test* t)
{
	const dd_allocator* saved = t != NULL ? t->alloc : NULL;
	df_alloc_use(NULL);
	if (!g_shared_inited)
	{
		memset(&g_shared, 0, sizeof g_shared);
		g_shared.locations = df_test_locations();
		df_index_state_init(&g_shared.test_index, g_shared.locations);
		df_index_state_init(&g_shared.empty_index, g_shared.locations);
		g_shared_inited = true;
	}
	if (!g_shared.loaded)
	{
		uint8_t cache_buf[DF_PATH_CAP];
		const dd_string cache_path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(cache_buf, sizeof cache_buf));
		const dd_string cache_folder = sys_path_folder(cache_path);
		const dd_string cache_name = sys_path_file_name(cache_path);
		const dd_string ext = sys_path_extension(cache_name);
		const dd_string stem = dd_string_make(cache_name.p, cache_name.len - ext.len);

		df_database db1;
		df_database_init(&db1, &g_shared.test_index);
		(void)df_database_open(&db1, cache_folder, stem, NULL);
		df_build_index(t, &g_shared.test_index, &db1);
		df_index_state_update_predictions(&g_shared.test_index);
		(void)df_async_drain(1024);
		df_index_state_update_search_index(&g_shared.test_index);
		const struct df_search_index* si = df_index_state_search_index(&g_shared.test_index);
		df_expect_bool_eq(t, true, si != NULL, "the shared index reads a search index", __FILE__, __LINE__);
		df_search_index_release(si);
		df_database_destroy(&db1);
		g_shared.loaded = true;
	}
	df_alloc_use(saved);
	return &g_shared;
}

void df_test_shared_context_shutdown(void)
{
	if (g_shared_inited)
	{
		df_index_state_free(&g_shared.test_index);
		df_index_state_free(&g_shared.empty_index);
		g_shared_inited = false;
		g_shared.loaded = false;
	}
}

/* ---- Per-test headless view/index fixture -------------------------------------------------------------------- */

df_test_fixture* df_test_fixture_create(dd_test* t, df_async_mode mode)
{
	df_test_fixture* fx = (df_test_fixture*)dd_alloc(df_alloc(), sizeof *fx);
	if (fx == NULL)
	{
		return NULL;
	}
	memset(fx, 0, sizeof *fx);
	fx->t = t;
	fx->prev_async_mode = df_async_mode_now();
	df_async_set_mode(mode);
	df_index_state_init(&fx->index, df_test_locations());
	fx->player = df_make_test_player();
	df_view_state_init(&fx->state, &fx->index, fx->player);
	df_view_state_set_test_instance(&fx->state);
	return fx;
}

void df_test_fixture_destroy(df_test_fixture* fx)
{
	if (fx == NULL)
	{
		return;
	}
	df_view_selector_deactivate();
	df_view_selector_set_model_for_tests(NULL);
	(void)df_cancel_begin(&fx->state.open_cancel);
	(void)df_async_drain(1024);
	df_selection_transfer_discard_at_shutdown(); /* one a test left waiting for its answer */
	df_search_auto_complete_reset(); /* the address box's suggestions, which outlive the view state */
	df_view_state_set_test_instance(NULL);
	df_view_state_free(&fx->state);
	if (fx->player != NULL)
	{
		df_av_player_destroy(fx->player);
	}
	df_index_state_free(&fx->index);
	df_item_clear_thumb_cache_for_tests();
	df_async_set_mode(fx->prev_async_mode);
	dd_free(df_alloc(), fx, sizeof *fx);
}

bool df_test_fixture_browse(df_test_fixture* fx, dd_string folder)
{
	df_view_selector_set_model_for_tests(&fx->state);
	uint8_t folder_buf[DF_PATH_CAP];
	dd_string target = folder;
	if (target.len == 0)
	{
		target = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	}
	df_search search;
	df_search_init(&search);
	(void)df_search_add_selector_text(&search, target);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	dd_view_string empty_sel = {NULL, 0};
	const bool ok = df_view_state_open(&fx->state, &search, empty_sel);
	(void)df_async_drain(256);
	df_view_state_update_item_groups(&fx->state);
	df_view_state_update_selection(&fx->state);
	return ok;
}

/* ---- In-memory media fixtures -------------------------------------------------------------------------------- */

dd_status df_make_test_tracker_module(int32_t speed, df_array* out_bytes)
{
	const size_t total = 1084 + 1024 + 64;
	df_array_clear(out_bytes);
	const dd_status s = df_array_reserve(out_bytes, total);
	if (s != DD_OK)
	{
		return s;
	}
	memset(out_bytes->p, 0, total);
	out_bytes->count = total;
	uint8_t* bytes = out_bytes->p;
	memcpy(bytes, "Diffractor tracker", 18);
	memcpy(bytes + 20, "Triangle", 8);
	bytes[43] = 32;
	bytes[45] = 64;
	bytes[49] = 32;
	bytes[950] = 1;
	bytes[951] = 0x7F;
	memcpy(bytes + 1080, "M.K.", 4);
	{
		const int32_t rows[2] = {0, 32};
		const int32_t periods[2] = {428, 339};
		for (int i = 0; i < 2; ++i)
		{
			const size_t at = (size_t)(1084 + rows[i] * 16);
			bytes[at] = (uint8_t)(periods[i] >> 8);
			bytes[at + 1] = (uint8_t)periods[i];
			bytes[at + 2] = 0x10;
		}
	}
	bytes[1084 + 6] = 0x0F;
	bytes[1084 + 7] = (uint8_t)speed;
	for (int32_t i = 0; i < 64; ++i)
	{
		const int32_t level = i < 32 ? -96 + i * 6 : 96 - (i - 32) * 6;
		bytes[1084 + 1024 + (size_t)i] = (uint8_t)(int8_t)level;
	}
	return DD_OK;
}

dd_status df_make_test_sid_tune(df_array* out_bytes)
{
	static const uint8_t program[] = {
		// clang-format off
		0x00, 0x10,
		0xA9, 0x0F, 0x8D, 0x18, 0xD4,
		0xA9, 0x45, 0x8D, 0x00, 0xD4,
		0xA9, 0x1D, 0x8D, 0x01, 0xD4,
		0xA9, 0x09, 0x8D, 0x05, 0xD4,
		0xA9, 0xF0, 0x8D, 0x06, 0xD4,
		0xA9, 0x21, 0x8D, 0x04, 0xD4,
		0x60,
		0xEA,
		0xE6, 0xFB,
		0xA5, 0xFB,
		0x8D, 0x00, 0xD4,
		0x60,
		// clang-format on
	};
	const size_t header_len = 0x7C;
	const size_t total = header_len + sizeof program;
	df_array_clear(out_bytes);
	const dd_status s = df_array_reserve(out_bytes, total);
	if (s != DD_OK)
	{
		return s;
	}
	memset(out_bytes->p, 0, total);
	out_bytes->count = total;
	uint8_t* t = out_bytes->p;
	memcpy(t + 0x00, "PSID", 4);
	t[0x05] = 2;
	t[0x07] = 0x7C;
	t[0x0A] = 0x10;
	t[0x0C] = 0x10;
	t[0x0D] = 0x20;
	t[0x0F] = 3;
	t[0x11] = 2;
	memcpy(t + 0x16, "Diffractor Test Tune", 20);
	memcpy(t + 0x36, "Test Author", 11);
	memcpy(t + 0x56, "1987 Test Publisher", 19);
	t[0x77] = 0x14;
	memcpy(t + header_len, program, sizeof program);
	return DD_OK;
}

dd_status df_make_test_sid_tune_playing(dd_view_u8 play, df_array* out_bytes)
{
	dd_status s = df_make_test_sid_tune(out_bytes);
	if (s != DD_OK)
	{
		return s;
	}
	const size_t base_len = 0x7C + 2 + 0x20;
	const size_t total = base_len + play.len;
	s = df_array_reserve(out_bytes, total);
	if (s != DD_OK)
	{
		return s;
	}
	if (base_len > out_bytes->count)
	{
		memset(out_bytes->p + out_bytes->count, 0, base_len - out_bytes->count);
	}
	if (play.len > 0)
	{
		memcpy(out_bytes->p + base_len, play.p, play.len);
	}
	out_bytes->count = total;
	return DD_OK;
}

dd_status df_make_test_c64_program(dd_string text, df_array* out_bytes)
{
	const uint16_t basic_start = 0x0801;
	const uint16_t next_line = (uint16_t)(basic_start + 9 + text.len);
	const uint8_t prefix[9] = {
		0x01, 0x08, (uint8_t)next_line, (uint8_t)(next_line >> 8), 10, 0, 0x99, ' ', '"',
	};
	const uint8_t suffix[4] = {'"', 0, 0, 0};
	df_array_clear(out_bytes);
	const dd_status s = df_array_reserve(out_bytes, sizeof prefix + text.len + sizeof suffix);
	if (s != DD_OK)
	{
		return s;
	}
	memcpy(out_bytes->p, prefix, sizeof prefix);
	if (text.len > 0)
	{
		memcpy(out_bytes->p + sizeof prefix, text.p, text.len);
	}
	memcpy(out_bytes->p + sizeof prefix + text.len, suffix, sizeof suffix);
	out_bytes->count = sizeof prefix + text.len + sizeof suffix;
	return DD_OK;
}

static size_t d64_offset(int32_t track, int32_t sector)
{
	const size_t sector_size = 256;
	const int32_t idx = track == 18 ? 357 + sector : (track - 1) * 21 + sector;
	return (size_t)idx * sector_size;
}

static void d64_put_name(uint8_t* at, dd_string name)
{
	memset(at, 0xA0, 16);
	const size_t n = name.len < 16 ? name.len : 16;
	if (n > 0)
	{
		memcpy(at, name.p, n);
	}
}

dd_status df_make_test_d64(df_test_c64_file_view files, df_array* out_bytes)
{
	const size_t disk_size = 174848;
	df_array_clear(out_bytes);
	const dd_status s = df_array_reserve(out_bytes, disk_size);
	if (s != DD_OK)
	{
		return s;
	}
	memset(out_bytes->p, 0, disk_size);
	out_bytes->count = disk_size;
	uint8_t* disk = out_bytes->p;

	uint8_t* bam = disk + d64_offset(18, 0);
	bam[0] = 18;
	bam[1] = 1;
	bam[2] = 'A';
	d64_put_name(bam + 0x90, df_cs("TEST DISK"));

	uint8_t* dir = disk + d64_offset(18, 1);
	dir[1] = 0xFF;
	int32_t sector = 0;

	for (size_t i = 0; i < files.len && i < 8; ++i)
	{
		const df_test_c64_file* file = &files.p[i];
		uint8_t* entry = dir + i * 32;
		const size_t blocks = df_max_size(1, (file->bytes.len + 253) / 254);
		entry[2] = file->type;
		entry[3] = 1;
		entry[4] = (uint8_t)sector;
		d64_put_name(entry + 5, file->name);
		entry[30] = (uint8_t)blocks;

		for (size_t b = 0; b < blocks; ++b, ++sector)
		{
			uint8_t* block = disk + d64_offset(1, sector);
			const size_t begin = b * 254;
			const size_t avail = begin < file->bytes.len ? file->bytes.len - begin : 0;
			const size_t count = avail < 254 ? avail : 254;
			const bool last = (b + 1) == blocks;
			block[0] = last ? 0 : 1;
			block[1] = (uint8_t)(last ? count + 1 : (size_t)(sector + 1));
			if (count > 0)
			{
				memcpy(block + 2, file->bytes.p + begin, count);
			}
		}
	}
	return DD_OK;
}

/* ---- ICC profile and pixel helpers --------------------------------------------------------------------------- */

static void icc_put_u32(df_array* out, uint32_t v)
{
	for (int32_t shift = 24; shift >= 0; shift -= 8)
	{
		uint8_t* b = (uint8_t*)df_array_push(out);
		if (b != NULL)
		{
			*b = (uint8_t)(v >> shift);
		}
	}
}

static void icc_put_fixed(df_array* out, double v)
{
	const int32_t fixed = (int32_t)llround(v * 65536.0);
	icc_put_u32(out, (uint32_t)fixed);
}

static void icc_put_xyz(df_array* out, double x, double y, double z)
{
	icc_put_u32(out, 0x58595A20);
	icc_put_u32(out, 0);
	icc_put_fixed(out, x);
	icc_put_fixed(out, y);
	icc_put_fixed(out, z);
}

dd_status df_matrix_icc_profile(const double colorants[9], df_array* out_bytes)
{
	df_array_clear(out_bytes);
	df_array curve;
	df_array_init(&curve, 1);
	icc_put_u32(&curve, 0x70617261);
	icc_put_u32(&curve, 0);
	icc_put_u32(&curve, 0x00030000);
	{
		const double params[5] = {2.4, 1.0 / 1.055, 0.055 / 1.055, 1.0 / 12.92, 0.04045};
		for (int i = 0; i < 5; ++i)
		{
			icc_put_fixed(&curve, params[i]);
		}
	}

	df_array tags_data[7];
	const uint32_t sigs[7] = {0x77747074, 0x7258595A, 0x6758595A, 0x6258595A, 0x72545243, 0x67545243, 0x62545243};
	for (int i = 0; i < 7; ++i)
	{
		df_array_init(&tags_data[i], 1);
	}
	icc_put_xyz(&tags_data[0], 0.9642, 1.0, 0.8249);
	icc_put_xyz(&tags_data[1], colorants[0], colorants[1], colorants[2]);
	icc_put_xyz(&tags_data[2], colorants[3], colorants[4], colorants[5]);
	icc_put_xyz(&tags_data[3], colorants[6], colorants[7], colorants[8]);
	(void)df_array_copy(&tags_data[4], &curve);
	(void)df_array_copy(&tags_data[5], &curve);
	(void)df_array_copy(&tags_data[6], &curve);
	df_array_free(&curve);

	icc_put_u32(out_bytes, 0);
	icc_put_u32(out_bytes, 0);
	icc_put_u32(out_bytes, 0x04300000);
	icc_put_u32(out_bytes, 0x6D6E7472);
	icc_put_u32(out_bytes, 0x52474220);
	icc_put_u32(out_bytes, 0x58595A20);
	for (int i = 0; i < 3; ++i)
	{
		icc_put_u32(out_bytes, 0);
	}
	icc_put_u32(out_bytes, 0x61637370);
	for (int i = 0; i < 7; ++i)
	{
		icc_put_u32(out_bytes, 0);
	}
	icc_put_fixed(out_bytes, 0.9642);
	icc_put_fixed(out_bytes, 1.0);
	icc_put_fixed(out_bytes, 0.8249);
	for (int i = 0; i < 12; ++i)
	{
		icc_put_u32(out_bytes, 0);
	}

	icc_put_u32(out_bytes, 7);
	size_t offset = out_bytes->count + 7 * 12;
	for (int i = 0; i < 7; ++i)
	{
		icc_put_u32(out_bytes, sigs[i]);
		icc_put_u32(out_bytes, (uint32_t)offset);
		icc_put_u32(out_bytes, (uint32_t)tags_data[i].count);
		offset += tags_data[i].count;
	}
	for (int i = 0; i < 7; ++i)
	{
		(void)df_array_append(out_bytes, df_array_bytes(&tags_data[i]));
		df_array_free(&tags_data[i]);
	}

	if (out_bytes->count >= 4)
	{
		const uint32_t sz = (uint32_t)out_bytes->count;
		out_bytes->p[0] = (uint8_t)(sz >> 24);
		out_bytes->p[1] = (uint8_t)(sz >> 16);
		out_bytes->p[2] = (uint8_t)(sz >> 8);
		out_bytes->p[3] = (uint8_t)sz;
	}
	return DD_OK;
}

dd_status df_display_p3_profile(df_array* out_bytes)
{
	static const double p3[9] = {0.5151, 0.2412, -0.0011, 0.2920, 0.6922, 0.0419, 0.1571, 0.0666, 0.7841};
	return df_matrix_icc_profile(p3, out_bytes);
}

dd_status df_srgb_profile(df_array* out_bytes)
{
	static const double srgb[9] = {0.4361, 0.2225, 0.0139, 0.3851, 0.7169, 0.0971, 0.1431, 0.0606, 0.7141};
	return df_matrix_icc_profile(srgb, out_bytes);
}

double df_mean_channel_difference(const df_image* a, const df_image* b)
{
	if (a == NULL || b == NULL || a->pixels.width != b->pixels.width || a->pixels.height != b->pixels.height ||
	    a->pixels.pixels == NULL || b->pixels.pixels == NULL)
	{
		return 255.0;
	}
	const int32_t w = a->pixels.width;
	const int32_t h = a->pixels.height;
	uint64_t diff = 0;
	for (int32_t y = 0; y < h; ++y)
	{
		const uint8_t* ra = a->pixels.pixels + (ptrdiff_t)y * a->pixels.stride;
		const uint8_t* rb = b->pixels.pixels + (ptrdiff_t)y * b->pixels.stride;
		for (int32_t x = 0; x < w; ++x)
		{
			for (int32_t c = 0; c < 3; ++c)
			{
				const int32_t d = (int32_t)ra[x * 4 + c] - (int32_t)rb[x * 4 + c];
				diff += (uint64_t)(d < 0 ? -d : d);
			}
		}
	}
	return (double)diff / ((double)w * (double)h * 3.0);
}

/* ---- File scan, turn, metadata, index, and AV helpers -------------------------------------------------------- */

df_file_scan_result df_ff_scan_file(df_files* ff, dd_string path, dd_string xmp_sidecar)
{
	const df_file_type_ref ft = df_files_file_type_from_name(path);
	return df_files_scan_file(ff, path, false, ft, xmp_sidecar, (ld_size){0, 0}, LF_SCAN_INTENT_INSPECT, false);
}

df_rescan_spec df_ff_inspect_rescan(dd_string path)
{
	df_rescan_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.wanted = true;
	spec.file_type = df_files_file_type_from_name(path);
	spec.intent = LF_SCAN_INTENT_INSPECT;
	return spec;
}

df_file_scan_result df_ff_scan_after_update(df_files* ff, df_file_update_result* result, dd_string path,
                                            dd_string xmp_sidecar)
{
	if (result->scanned)
	{
		df_file_scan_result moved = result->scan;
		memset(&result->scan, 0, sizeof result->scan);
		result->scanned = false;
		return moved;
	}
	return df_ff_scan_file(ff, path, xmp_sidecar);
}

df_file_scan_result df_ff_scan_and_load_thumb(df_files* ff, dd_string path, dd_string xmp_sidecar)
{
	const df_file_type_ref ft = df_files_file_type_from_name(path);
	return df_files_scan_file(ff, path, true, ft, xmp_sidecar,
	                          (ld_size){DF_TEST_THUMBNAIL_MAX_DIM, DF_TEST_THUMBNAIL_MAX_DIM}, LF_SCAN_INTENT_INDEX,
	                          false);
}

static void prepare_turn(df_files* ff, dd_string path, draw_simple_transform t, df_metadata_edits* md,
                         df_image_edits* pic)
{
	df_file_scan_result info = df_ff_scan_file(ff, path, df_string_empty());
	df_metadata_edits_init(md);
	if (info.orientation != DD_ORIENTATION_TOP_LEFT)
	{
		md->has_orientation = true;
		md->orientation = DD_ORIENTATION_TOP_LEFT;
	}
	df_image_edits_init(pic);
	pic->crop = df_rotate_command_crop_bounds(df_file_scan_result_dimensions(&info), info.orientation, t, true);
	df_file_scan_result_free(&info);
}

df_file_update_result df_ff_turn(df_files* ff, dd_string path, draw_simple_transform t)
{
	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* md = dd_alloc(alloc, sizeof *md);
	if (md == NULL)
	{
		df_file_update_result failed;
		df_file_update_result_init(&failed);
		failed.op.code = DF_FILE_OP_FAILED;
		(void)df_text_copy(dd_slice_of(failed.op.error_message, sizeof failed.op.error_message),
		                   df_cs("could not allocate rotation metadata edits"));
		return failed;
	}
	df_image_edits pic;
	prepare_turn(ff, path, t, md, &pic);
	df_file_update_result res = df_files_update(ff, path, path, md, &pic, NULL, false, df_string_empty(),
	                                            df_string_empty(), NULL, NULL);
	df_metadata_edits_free(md);
	dd_free(alloc, md, sizeof *md);
	return res;
}

const df_image* df_ff_shown_picture(df_files* ff, dd_string path)
{
	df_file_load_result loaded = df_files_load(ff, path, false, DF_DECODE_INTENT_DISPLAY);
	const df_image* surf = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                      DF_DECODE_INTENT_DISPLAY);
	df_file_load_result_free(&loaded);
	if (surf == NULL || surf->orientation == DD_ORIENTATION_TOP_LEFT)
	{
		return surf;
	}
	const draw_simple_transform tr = draw_orientation_transform(surf->orientation);
	const bool swaps = draw_simple_transform_swaps(tr);
	const int32_t w = swaps ? surf->pixels.height : surf->pixels.width;
	const int32_t h = swaps ? surf->pixels.width : surf->pixels.height;
	df_image* turned = df_image_create(surf->pixels.format, w, h);
	if (turned == NULL || draw_surface_transform(df_image_view(surf), tr, turned->pixels) != DD_OK)
	{
		df_image_release(turned);
		df_image_release(surf);
		return NULL;
	}
	df_image_release(surf);
	return turned;
}

dd_string df_detect_xmp_sidecar(dd_string path, dd_slice_u8 out)
{
	const dd_string ext = sys_path_extension(path);
	const size_t stem_len = path.len - ext.len;
	char xmp_path[DF_PATH_CAP];
	const int n = snprintf(xmp_path, sizeof xmp_path, "%.*s.xmp", (int)stem_len, (const char*)path.p);
	if (n <= 0 || (size_t)n >= sizeof xmp_path)
	{
		return df_string_empty();
	}
	sys_file_info fi;
	const dd_string xmp_s = dd_string_make((const uint8_t*)xmp_path, (size_t)n);
	if (sys_path_info(xmp_s, &fi, NULL) != DD_OK)
	{
		return df_string_empty();
	}
	return df_text_copy(out, sys_path_file_name(xmp_s));
}

void df_expect_metadata(dd_test* t, const df_item_metadata* expected, const df_item_metadata* actual,
                        const char* message, const char* file, int line)
{
	(void)message;
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->album),
	                   df_interned_text(df_item_details_of(actual)->album), "album", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->album_artist),
	                   df_interned_text(df_item_details_of(actual)->album_artist), "album_artist", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->artist),
	                   df_interned_text(df_item_details_of(actual)->artist), "artist", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->audio_codec),
	                   df_interned_text(df_item_details_of(actual)->audio_codec), "audio_codec", file, line);
	df_expect_u32_eq(t, df_item_details_of(expected)->audio_sample_rate, df_item_details_of(actual)->audio_sample_rate,
	                 "audio_sample_rate", file, line);
	df_expect_u32_eq(t, df_item_details_of(expected)->audio_sample_type, df_item_details_of(actual)->audio_sample_type,
	                 "audio_sample_type", file, line);
	df_expect_u32_eq(t, df_item_details_of(expected)->audio_channels, df_item_details_of(actual)->audio_channels,
	                 "audio_channels", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->bitrate),
	                   df_interned_text(df_item_details_of(actual)->bitrate), "bitrate", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->camera_manufacturer),
	                   df_interned_text(actual->camera_manufacturer), "camera_manufacturer", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->camera_model), df_interned_text(actual->camera_model),
	                   "camera_model", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->comment),
	                   df_interned_text(df_item_details_of(actual)->comment), "comment", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->composer),
	                   df_interned_text(df_item_details_of(actual)->composer), "composer", file, line);
	df_expect_gps_eq(t, expected->coordinate, actual->coordinate, "coordinate", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->copyright_creator),
	                   df_interned_text(df_item_details_of(actual)->copyright_creator), "copyright_creator", file,
	                   line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->copyright_credit),
	                   df_interned_text(df_item_details_of(actual)->copyright_credit), "copyright_credit", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->copyright_notice),
	                   df_interned_text(df_item_details_of(actual)->copyright_notice), "copyright_notice", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->copyright_source),
	                   df_interned_text(df_item_details_of(actual)->copyright_source), "copyright_source", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->copyright_url),
	                   df_interned_text(df_item_details_of(actual)->copyright_url), "copyright_url", file, line);
	df_expect_date_eq(t, df_date_pack_original(&expected->dates), df_date_pack_original(&actual->dates),
	                  "date original", file, line);
	df_expect_date_eq(t, df_date_pack_created(&expected->dates), df_date_pack_created(&actual->dates), "date created",
	                  file, line);
	df_expect_date_eq(t, df_date_pack_modified(&expected->dates), df_date_pack_modified(&actual->dates),
	                  "date modified", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->description), df_interned_text(actual->description), "description",
	                   file, line);
	df_expect_u32_eq(t, expected->width, actual->width, "width", file, line);
	df_expect_u32_eq(t, expected->height, actual->height, "height", file, line);
	df_expect_xy16_eq(t, df_item_details_of(expected)->disk, df_item_details_of(actual)->disk, "disk", file, line);
	df_expect_u32_eq(t, expected->duration, actual->duration, "duration", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->encoder),
	                   df_interned_text(df_item_details_of(actual)->encoder), "encoder", file, line);
	df_expect_xy16_eq(t, df_item_details_of(expected)->episode, df_item_details_of(actual)->episode, "episode", file,
	                  line);
	{
		uint8_t be[64];
		uint8_t ba[64];
		df_expect_text_ieq(t, df_format_exposure(expected->exposure_time, dd_slice_of(be, sizeof be)),
		                   df_format_exposure(actual->exposure_time, dd_slice_of(ba, sizeof ba)), "exposure_time", file,
		                   line);
		df_expect_text_ieq(t, df_format_f_num(expected->f_number, dd_slice_of(be, sizeof be)),
		                   df_format_f_num(actual->f_number, dd_slice_of(ba, sizeof ba)), "f_number", file, line);
	}
	df_expect_text_ieq(t, df_interned_text(expected->file_name), df_interned_text(actual->file_name), "file_name", file,
	                   line);
	df_expect_f64_eq(t, (double)expected->focal_length, (double)actual->focal_length, "focal_length", file, line);
	df_expect_u32_eq(t, expected->focal_length_35mm_equivalent, actual->focal_length_35mm_equivalent,
	                 "focal_length_35mm_equivalent", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->genre),
	                   df_interned_text(df_item_details_of(actual)->genre), "genre", file, line);
	df_expect_u32_eq(t, expected->iso_speed, actual->iso_speed, "iso_speed", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->lens), df_interned_text(actual->lens), "lens", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->location_place), df_interned_text(actual->location_place),
	                   "location_city", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->location_country), df_interned_text(actual->location_country),
	                   "location_country", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->location_state), df_interned_text(actual->location_state),
	                   "location_state", file, line);
	df_expect_orientation_eq(t, expected->orientation, actual->orientation, "orientation", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->performer),
	                   df_interned_text(df_item_details_of(actual)->performer), "performer", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->publisher),
	                   df_interned_text(df_item_details_of(actual)->publisher), "publisher", file, line);
	df_expect_i32_eq(t, expected->rating, actual->rating, "rating", file, line);
	df_expect_u32_eq(t, df_item_details_of(expected)->season, df_item_details_of(actual)->season, "season", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->show),
	                   df_interned_text(df_item_details_of(actual)->show), "show", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->synopsis),
	                   df_interned_text(df_item_details_of(actual)->synopsis), "synopsis", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->tags), df_interned_text(actual->tags), "tags", file, line);
	df_expect_text_ieq(t, df_interned_text(expected->title), df_interned_text(actual->title), "title", file, line);
	df_expect_xy16_eq(t, df_item_details_of(expected)->track, df_item_details_of(actual)->track, "track", file, line);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(expected)->video_codec),
	                   df_interned_text(df_item_details_of(actual)->video_codec), "video_codec", file, line);
	df_expect_u32_eq(t, expected->year, actual->year, "year", file, line);
}

df_item_metadata df_expected_test_jpg(void)
{
	df_item_metadata r = df_item_metadata_empty();
	r.f_number = 6.3f;
	r.focal_length = 15.0f;
	r.camera_manufacturer = df_interned_of(df_cs("Canon"));
	r.camera_model = df_interned_of(df_cs("Canon EOS 7D"));
	r.coordinate = df_gps_make(50.08806, 14.42083);
	df_test_set_detail(&r, copyright_notice, df_interned_of(df_cs("Copyright")));
	{
		const int64_t dt = (int64_t)txt_date_from_day((txt_day){2012, 9, 14, 19, 21, 14}).intervals;
		df_date_pack_add(&r.dates, DF_DATE_SOURCE_EXIF_DIGITIZED, dt, DF_DATE_PACK_NO_OFFSET);
		df_date_pack_add(&r.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, dt, DF_DATE_PACK_NO_OFFSET);
		df_date_pack_add(&r.dates, DF_DATE_SOURCE_EXIF_DATETIME, dt, DF_DATE_PACK_NO_OFFSET);
	}
	r.description = df_interned_of(df_cs("Caption"));
	r.exposure_time = 1.0f / 100.0f;
	r.iso_speed = 100;
	r.lens = df_interned_of(df_cs("EF-S15-85mm f/3.5-5.6 IS USM"));
	r.location_place = df_interned_of(df_cs("Prague"));
	r.location_country = df_interned_of(df_cs("Czech Republic"));
	r.location_state = df_interned_of(df_cs("Hlavn\xc3\xad Mesto Praha"));
	r.rating = 4;
	r.tags = df_interned_of(df_cs("key1 key2 key3"));
	r.title = df_interned_of(df_cs("Title"));
	r.width = 1024;
	r.height = 683;
	df_test_set_detail(&r, pixel_format, df_interned_of(df_cs("YCbCr")));
	return r;
}

df_item_metadata df_extract_properties(dd_string path, uint32_t meta_flags)
{
	df_files ff;
	df_item_metadata result = df_item_metadata_empty();
	if (df_files_init(&ff) != DD_OK)
	{
		return result;
	}
	df_file_scan_result info = df_ff_scan_file(&ff, path, df_string_empty());
	df_file_scan_result_to_props_flags(&info, meta_flags, &result);
	df_file_scan_result_free(&info);
	df_files_free(&ff);
	return result;
}

bool df_metadata_from_cache(df_index_state* index, dd_string path, df_item_metadata* out)
{
	const df_validate_folder_result node = df_index_state_validate_folder(index, sys_path_folder(path), true,
	                                                                      sys_utc_now());
	if (node.folder == NULL)
	{
		return false;
	}
	df_index_state_scan_item(index, node.folder, path, false, false, false, false, 0, false,
	                         df_files_file_type_from_name(sys_path_file_name(path)), false, false, false, NULL, 0);
	df_index_file f;
	if (!df_index_state_find_item(index, path, &f))
	{
		return false;
	}
	*out = f.metadata;
	df_shared_release(&node.folder->shared);
	return f.has_metadata;
}

void df_test_add_picture_person(df_overview* o, dd_string path, uint32_t person, bool confirmed)
{
	df_array facts;
	df_array_init(&facts, sizeof(df_picture_person_fact));
	for (size_t i = 0; i < o->picture_people.count; ++i)
	{
		const df_picture_people_entry* e = (const df_picture_people_entry*)df_array_at(&o->picture_people, i);
		const df_picture_people people = df_overview_picture_people_at(o, i);
		for (size_t j = 0; j < people.count; ++j)
		{
			const df_picture_person_fact kept = {e->key, e->path, people.p[j].person, people.p[j].confirmed};
			*(df_picture_person_fact*)df_array_push(&facts) = kept;
		}
	}
	const df_picture_person_fact added = {df_item_key(path), df_interned_of(path), person, confirmed};
	*(df_picture_person_fact*)df_array_push(&facts) = added;
	(void)df_overview_set_picture_people(o, &facts);
	df_array_free(&facts);
}

df_index_file df_make_index_file_info(int64_t date)
{
	df_index_file r;
	memset(&r, 0, sizeof r);
	r.file_modified = date;
	r.file_created = date;
	r.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	r.metadata = df_item_metadata_empty();
	r.has_metadata = true;
	return r;
}

void df_build_index(dd_test* t, df_index_state* index, df_database* db)
{
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_files_folder(dd_slice_of(root_buf, sizeof root_buf));
	char excl1_buf[DF_PATH_CAP];
	(void)snprintf(excl1_buf, sizeof excl1_buf, "%.*s/excluded1", (int)root.len, (const char*)root.p);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_interned = df_intern(root);
	const dd_string excl1_interned = df_intern(df_cs(excl1_buf));
	const dd_string excl_wild = df_intern(df_cs("exclud*2"));
	(void)df_array_append(&roots.folders, dd_view_of(&root_interned, sizeof root_interned));
	(void)df_array_append(&roots.excludes, dd_view_of(&excl1_interned, sizeof excl1_interned));
	(void)df_array_append(&roots.exclude_wildcards, dd_view_of(&excl_wild, sizeof excl_wild));

	dd_view_string empty_without = {NULL, 0};
	df_index_state_index_roots(index, &roots, empty_without);
	df_index_state_index_folders(index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(index, &df_test_cancel, df_test_cancel_gen);
	if (db != NULL)
	{
		df_database_perform_writes(db);
	}
	df_index_roots_free(&roots);

	if (t != NULL)
	{
		df_expect_i32_eq(t, DF_TEST_EXPECTED_CACHED_ITEM_COUNT, (int32_t)index->stats.media_item_count,
		                 "cached item count", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_index_state_is_init_complete(index), "index reports init complete", __FILE__,
		                  __LINE__);
	}
}

static void count_query_cb(void* ctx, df_array* results, bool complete)
{
	(void)complete;
	int32_t* total = (int32_t*)ctx;
	*total += (int32_t)results->count;
}

int32_t df_count_search_results(df_index_state* index, const df_search* search)
{
	int32_t total = 0;
	df_index_state_query_items(index, search, count_query_cb, &total, &df_test_cancel, df_test_cancel_gen,
	                           DF_SEARCH_EXECUTION_AUTOMATIC);
	return total;
}

int32_t df_count_search_results_query(df_index_state* index, dd_string query)
{
	df_search search;
	df_search_init(&search);
	(void)df_search_parse(query, &search);
	return df_count_search_results(index, &search);
}

static void null_av_invalidate(void* ctx, uint32_t invalid)
{
	(void)ctx;
	(void)invalid;
}

static void null_av_post_ui(void* ctx, df_ui_parcel* parcel, df_ui_parcel_fn* fn)
{
	(void)ctx;
	if (parcel != NULL && fn != NULL)
	{
		fn(parcel);
	}
}

static df_av_host null_av_host(void)
{
	df_av_host h;
	h.invalidate_view = null_av_invalidate;
	h.post_ui = null_av_post_ui;
	h.ctx = NULL;
	return h;
}

df_av_player* df_make_test_player(void)
{
	return df_av_player_create(null_av_host(), NULL, NULL);
}

df_av_session* df_make_test_session(df_save_media_position_fn save_fn, void* save_ctx, df_av_wake_fn decode_wake,
                                    void* decode_wake_ctx)
{
	return df_av_session_create(null_av_host(), save_fn, save_ctx, decode_wake, decode_wake_ctx);
}

static uint32_t g_invalidate_count_mask;
static uint32_t g_invalidate_count;

static void test_invalidate_observer(void* ctx, uint32_t invalid)
{
	(void)ctx;
	if ((invalid & g_invalidate_count_mask) != 0)
	{
		(void)sys_atomic_add_u32(&g_invalidate_count, 1u);
	}
}

void df_test_invalidate_count_begin(uint32_t flags)
{
	g_invalidate_count_mask = flags;
	sys_atomic_store_u32(&g_invalidate_count, 0u);
	df_frame_set_invalidate_observer(test_invalidate_observer, NULL);
}

uint32_t df_test_invalidate_count_end(void)
{
	df_frame_set_invalidate_observer(NULL, NULL);
	return sys_atomic_load_u32(&g_invalidate_count);
}
