// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application tests (part 2 of 3) -- session changes, selection enablement, rename execution and
// recovery, collection membership, crash recording and reporting, duplicate report, environment mask,
// sidebar and tooltip/bubble behaviour, batch convert/metadata/dates, browsing sequence, command binding,
// context menus, strip splitter, and Tab order.

#include "app.h"
#include "app_command_line.h"
#include "app_commands.h"
#include "app_crash_report.h"
#include "app_dup_report.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_toolbar.h"
#include "app_util.h"
#include "app_version.h"
#include "crypto.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/window.h"
#include "libdesktop/web/client.h"
#include "libdesktop/web/crash.h"
#include "model.h"
#include "model_faces_book.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_search.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_view.h"
#include "util_crash_files_db.h"
#include "util_interfaces.h"
#include "util_zip.h"
#include "view_batch.h"
#include "view_items.h"
#include "view_list.h"
#include "view_media.h"
#include "view_movie.h"
#include "view_rename.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ZLIB_CONST
#include <zlib.h>

/* ---- Static helpers ------------------------------------------------------------------------------------------ */

static bool is_windows_platform(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static bool write_test_text(dd_string path, dd_string text)
{
	return df_test_write_file(path, dd_view_u8_make(text.p, text.len));
}

static bool append_test_text(dd_string path, dd_string text)
{
	df_array existing;
	df_array_init(&existing, sizeof(uint8_t));
	if (df_test_read_file(path, &existing) != DD_OK)
	{
		df_array_free(&existing);
		return false;
	}
	const dd_status st = df_array_append(&existing, dd_view_u8_make(text.p, text.len));
	const bool ok = st == DD_OK && df_test_write_file(path, df_array_bytes(&existing));
	df_array_free(&existing);
	return ok;
}

static bool copy_test_file(dd_string src, dd_string dst)
{
	uint8_t buf[4096];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(buf, sizeof buf), df_alloc(), 65536);
	sys_transfer_result res = {0};
	const dd_status st = sys_copy_file(src, dst, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

static dd_string test_file_path(dd_string name, dd_slice_u8 out)
{
	uint8_t dir_buf[DF_PATH_CAP];
	const dd_string dir = df_test_files_folder(dd_slice_of(dir_buf, sizeof dir_buf));
	return df_path_combine(dir, name, out);
}

static dd_string combine_file(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string parent_folder(dd_string folder, dd_slice_u8 out)
{
	return df_text_copy(out, sys_path_folder(folder));
}

static dd_string replace_extension(dd_string path, dd_string ext, dd_slice_u8 out)
{
	const dd_string stem = df_path_stem(path);
	const dd_string parent = sys_path_folder(path);
	char name_buf[DF_NAME_CAP];
	const int n = snprintf(name_buf, sizeof name_buf, "%.*s%.*s", (int)stem.len,
	                       stem.p != NULL ? (const char*)stem.p : "", (int)ext.len,
	                       ext.p != NULL ? (const char*)ext.p : "");
	if (n <= 0 || (size_t)n >= sizeof name_buf)
	{
		return df_string_empty();
	}
	return combine_file(parent, dd_string_make((const uint8_t*)name_buf, (size_t)n), out);
}

static bool path_exists(dd_string path)
{
	sys_path_state st;
	return sys_path_state_get(path, &st, NULL) == DD_OK && st.presence == SYS_PRESENCE_FOUND;
}

static bool path_equal(dd_string a, dd_string b)
{
	return is_windows_platform() ? df_text_ieq(a, b) : dd_string_eq(a, b);
}

static bool str_contains(dd_string hay, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (hay.len < needle.len)
	{
		return false;
	}
	for (size_t i = 0; i <= hay.len - needle.len; ++i)
	{
		if (memcmp(hay.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static void drain_query_work(void)
{
	while (df_async_waiting(DF_QUEUE_QUERY) > 0)
	{
		(void)df_async_drain(256);
	}
	(void)df_async_drain(256);
}

static void drain_work_queue(void)
{
	while (df_async_waiting(DF_QUEUE_WORK) > 0)
	{
		(void)df_async_drain(256);
	}
	(void)df_async_drain(256);
}

static df_item* find_item_n(const df_view_state* s, size_t n)
{
	if (n >= s->listing.order.count)
	{
		return NULL;
	}
	return df_listing_at_order(&s->listing, n);
}

static bool load_item(df_index_state* index, dd_string path, bool load_thumb, df_item* out)
{
	memset(out, 0, sizeof *out);
	const dd_string folder_path = sys_path_folder(path);
	const dd_string name = sys_path_file_name(path);
	const df_validate_folder_result v = df_index_state_validate_folder(index, folder_path, true, sys_utc_now());
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	const df_index_folder* folder = df_index_items_find(&index->items, folder_path);
	if (folder != NULL)
	{
		const df_index_file* file_ptr = df_index_folder_find_file(folder, name);
		if (file_ptr != NULL)
		{
			df_item_init_file(out, folder, file_ptr);
		}
		df_index_folder_release(folder);
	}
	if (out->key == 0)
	{
		out->key = df_item_key(path);
		out->name = df_intern(name);
		out->ft = df_files_file_type_from_name(name);
		sys_path_state st;
		if (sys_path_state_get(path, &st, NULL) == DD_OK && (st.flags & SYS_STATE_DIRECTORY) != 0)
		{
			out->flags |= DF_ITEM_FOLDER;
		}
	}
	df_item_set set;
	df_item_set_init(&set);
	(void)df_item_set_add(&set, out);
	(void)df_index_state_scan_items(index, &set, load_thumb, false, false, false, &df_test_cancel, df_test_cancel_gen,
	                                false);
	df_item_set_free(&set);
	const df_index_folder* refreshed = df_index_items_find(&index->items, folder_path);
	if (refreshed != NULL)
	{
		const df_index_file* file_ptr = df_index_folder_find_file(refreshed, name);
		if (file_ptr != NULL)
		{
			df_item_init_file(out, refreshed, file_ptr);
		}
		df_index_folder_release(refreshed);
	}
	return true;
}

static bool item_path_eq(const df_item* item, dd_string expected_path)
{
	if (item == NULL)
	{
		return false;
	}
	uint8_t buf[DF_PATH_CAP];
	const dd_string actual = df_item_path(item, dd_slice_of(buf, sizeof buf));
	return path_equal(actual, expected_path);
}

static dd_string planted_crash_report_path(dd_slice_u8 out)
{
	static int32_t next = 0;
	next += 1;
	uint8_t dir_buf[DF_PATH_CAP];
	const dd_string dir = df_test_temps_next_folder(df_cs("crash-report"), dd_slice_of(dir_buf, sizeof dir_buf));
	char name_buf[DF_NAME_CAP];
	const dd_string stem = df_cs("diffractor");
	const int n = snprintf(name_buf, sizeof name_buf, "%.*s-crash-20260101-000000-%d.txt", (int)stem.len,
	                       (const char*)stem.p, next);
	if (n <= 0 || (size_t)n >= sizeof name_buf)
	{
		return df_string_empty();
	}
	return combine_file(dir, dd_string_make((const uint8_t*)name_buf, (size_t)n), out);
}

static void write_planted_crash_report(dd_test* t, dd_string path, dd_string release, bool reports, dd_string test_jpg,
                                       dd_string small_jpg)
{
	struct
	{
		char file_buf[DF_MESSAGE_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const int64_t epoch_offset = (int64_t)(TXT_DATE_OFFSET_1970 / TXT_DATE_INTERVALS_PER_SECOND);
	const int64_t now_sec = (int64_t)((uint64_t)sys_utc_now() / TXT_DATE_INTERVALS_PER_SECOND) - epoch_offset;
	char text_buf[512];
	const int tn = snprintf(text_buf, sizeof text_buf,
	                        "Release: %.*s\nBuild: 1316\nReports: %s\nVersion: %.*s.1316\n"
	                        "Windows: Test 64-bit release\nId: 0badf00d",
	                        (int)release.len, (const char*)release.p, reports ? "yes" : "no", (int)release.len,
	                        (const char*)release.p);
	char work1[DF_PATH_CAP + 64];
	const int w1n = snprintf(work1, sizeof work1, "decode thumbnail source\t%.*s", (int)test_jpg.len,
	                         (const char*)test_jpg.p);
	char work2[DF_PATH_CAP + 64];
	const int w2n = snprintf(work2, sizeof work2, "queue_calc_perceptual_hashes\t%.*s", (int)small_jpg.len,
	                         (const char*)small_jpg.p);
	const int fn =
		snprintf(storage->file_buf, sizeof storage->file_buf,
	             "libdesktop crash report 1\napplication: Diffractor\nexecutable: /opt/diffractor/diffractor\n"
	             "kernel: Linux 6.1 x86_64\nbuild-id: 8c7d00112233445566778899aabbccddeeff0011\n"
	             "load-base: 0x55d0c0000000\nstarted: %" PRId64 "\nprocess: 4200\ntime: %" PRId64
	             "\nuptime: 85\nsignal: 11 SIGSEGV\ncode: 1 SEGV_MAPERR\n"
	             "address: 0x0000000000000008\nthread: 100\nthread-name: thumbnail_decode\n"
	             "-- text %d\n%.*s\n-- work 100 %d\n%.*s\n-- work 200 %d\n%.*s\n"
	             "-- backtrace\nthe frames\n-- end\n",
	             now_sec - 90, now_sec - 5, tn, tn, text_buf, w1n, w1n, work1, w2n, w2n, work2);
	if (fn > 0 && (size_t)fn < sizeof storage->file_buf)
	{
		(void)write_test_text(path, dd_string_make((const uint8_t*)storage->file_buf, (size_t)fn));
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct crash_server_state
{
	int32_t status;
	int32_t posts;
	const sys_cancel* cancel;
	char message[DF_MESSAGE_CAP];
	char version[64];
	char build[64];
	char subject[256];
	char path[DF_PATH_CAP];
	char file_name[DF_NAME_CAP];
	df_array items; /* df_archive_item */
	dd_arena arena;
} crash_server_state;

static bool find_bytes(dd_view_u8 hay, dd_view_u8 needle, size_t start, size_t* out_pos)
{
	if (needle.len == 0 || start + needle.len > hay.len)
	{
		return false;
	}
	for (size_t i = start; i <= hay.len - needle.len; ++i)
	{
		if (memcmp(hay.p + i, needle.p, needle.len) == 0)
		{
			*out_pos = i;
			return true;
		}
	}
	return false;
}

static dd_string extract_quoted_param(dd_string header, dd_string key)
{
	for (size_t i = 0; i + key.len + 2 < header.len; ++i)
	{
		if (memcmp(header.p + i, key.p, key.len) == 0 && header.p[i + key.len] == '=' &&
		    header.p[i + key.len + 1] == '"')
		{
			const size_t val_start = i + key.len + 2;
			for (size_t j = val_start; j < header.len; ++j)
			{
				if (header.p[j] == '"')
				{
					return dd_string_make(header.p + val_start, j - val_start);
				}
			}
		}
	}
	return df_string_empty();
}

static int32_t crash_server_post(void* ctx, const web_request* request)
{
	crash_server_state* s = (crash_server_state*)ctx;
	s->posts += 1;
	s->cancel = request->cancel;
	(void)df_text_copy(dd_slice_of((uint8_t*)s->path, sizeof s->path), request->path);
	s->file_name[0] = '\0';
	df_array_clear(&s->items);

	dd_string boundary = df_string_empty();
	for (size_t i = 0; i < request->headers.len; ++i)
	{
		if (df_text_ieq(request->headers.p[i].name, df_cs("Content-Type")))
		{
			const dd_string ct = request->headers.p[i].value;
			const dd_string bkey = df_cs("boundary=");
			for (size_t j = 0; j + bkey.len <= ct.len; ++j)
			{
				if (memcmp(ct.p + j, bkey.p, bkey.len) == 0)
				{
					boundary = dd_string_make(ct.p + j + bkey.len, ct.len - (j + bkey.len));
					break;
				}
			}
		}
	}

	if (boundary.len > 0)
	{
		char sep_buf[256];
		const int sep_n = snprintf(sep_buf, sizeof sep_buf, "--%.*s", (int)boundary.len, (const char*)boundary.p);
		if (sep_n > 0 && (size_t)sep_n < sizeof sep_buf)
		{
			const dd_view_u8 sep = dd_view_u8_make((const uint8_t*)sep_buf, (size_t)sep_n);
			const dd_view_u8 crlfcrlf = dd_view_u8_make((const uint8_t*)"\r\n\r\n", 4);
			size_t pos = 0;
			while (find_bytes(request->body, sep, pos, &pos))
			{
				pos += sep.len;
				if (pos + 2 <= request->body.len && request->body.p[pos] == '-' && request->body.p[pos + 1] == '-')
				{
					break;
				}
				if (pos + 2 <= request->body.len && request->body.p[pos] == '\r' && request->body.p[pos + 1] == '\n')
				{
					pos += 2;
				}
				size_t hdr_end = 0;
				if (!find_bytes(request->body, crlfcrlf, pos, &hdr_end))
				{
					break;
				}
				const dd_string hdr = dd_string_make(request->body.p + pos, hdr_end - pos);
				const size_t body_start = hdr_end + 4;
				size_t next_sep = 0;
				if (!find_bytes(request->body, sep, body_start, &next_sep))
				{
					break;
				}
				size_t body_end = next_sep;
				if (body_end >= body_start + 2 && request->body.p[body_end - 2] == '\r' &&
				    request->body.p[body_end - 1] == '\n')
				{
					body_end -= 2;
				}
				const dd_view_u8 part_bytes = dd_view_u8_make(request->body.p + body_start, body_end - body_start);
				const dd_string part_str = dd_string_make(part_bytes.p, part_bytes.len);
				const dd_string name = extract_quoted_param(hdr, df_cs("name"));
				const dd_string filename = extract_quoted_param(hdr, df_cs("filename"));
				if (filename.len > 0)
				{
					(void)df_text_copy(dd_slice_of((uint8_t*)s->file_name, sizeof s->file_name), filename);
					uint8_t zip_buf[DF_PATH_CAP];
					const dd_string zip_path = df_test_temps_next_path(df_cs(".zip"),
					                                                   dd_slice_of(zip_buf, sizeof zip_buf));
					if (df_test_write_file(zip_path, part_bytes))
					{
						const dd_arena_mark mark = dd_arena_save(&s->arena);
						(void)df_zip_list(zip_path, &s->arena, &s->items);
						(void)mark;
					}
				}
				else if (dd_string_eq(name, df_cs("message")))
				{
					(void)df_text_copy(dd_slice_of((uint8_t*)s->message, sizeof s->message), part_str);
				}
				else if (dd_string_eq(name, df_cs("diffractor")))
				{
					(void)df_text_copy(dd_slice_of((uint8_t*)s->version, sizeof s->version), part_str);
				}
				else if (dd_string_eq(name, df_cs("build")))
				{
					(void)df_text_copy(dd_slice_of((uint8_t*)s->build, sizeof s->build), part_str);
				}
				else if (dd_string_eq(name, df_cs("subject")))
				{
					(void)df_text_copy(dd_slice_of((uint8_t*)s->subject, sizeof s->subject), part_str);
				}
				pos = next_sep;
			}
		}
	}
	return s->status;
}

static df_duplicate_report_test_photo duplicate_report_photo(dd_string name, uint64_t created_key, uint64_t hash,
                                                             dd_slice_u8 path_buf)
{
	df_duplicate_report_test_photo result;
	memset(&result, 0, sizeof result);
	result.path = combine_file(df_cs("c:\\duplicate-report"), name, path_buf);
	result.created_key = created_key;
	result.phash.h[0] = hash;
	return result;
}

static bool menu_offers(const df_view_menu* menu, df_command id)
{
	if (menu == NULL)
	{
		return false;
	}
	for (uint32_t i = 0; i < menu->row_count; ++i)
	{
		if (menu->row[i] == (uint32_t)id)
		{
			return true;
		}
	}
	for (uint32_t i = 0; i < menu->list_count; ++i)
	{
		if (menu->list[i] == (uint32_t)id)
		{
			return true;
		}
	}
	return false;
}

static void assert_can_process(dd_test* t, const df_view_state* s, bool photos_only, bool can_save_pixels,
                               bool can_save_metadata, bool local_file, bool local_file_or_folder, const char* message)
{
	df_expect_bool_eq(t, photos_only, df_view_state_can_process_selection(s, DF_PROCESS_PHOTOS_ONLY), message, __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, can_save_pixels, df_view_state_can_process_selection(s, DF_PROCESS_CAN_SAVE_PIXELS), message,
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, can_save_metadata, df_view_state_can_process_selection(s, DF_PROCESS_CAN_SAVE_METADATA),
	                  message, __FILE__, __LINE__);
	df_expect_bool_eq(t, local_file, df_view_state_can_process_selection(s, DF_PROCESS_LOCAL_FILE), message, __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, local_file_or_folder, df_view_state_can_process_selection(s, DF_PROCESS_LOCAL_FILE_OR_FOLDER),
	                  message, __FILE__, __LINE__);
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

// product.md#recent-changes: a write is kept, newest first, under what it did, and the items it changed stay marked.
// The same change made twice is one change, the list keeps only the latest, a renamed item takes its mark along, and
// a change opens again with its items selected where they are now.
static void should_keep_the_session_changes_in_sight(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t renamed_buf[DF_PATH_CAP];
		uint8_t parent_buf[DF_PATH_CAP];
		uint8_t moved_folder_buf[DF_PATH_CAP];
		uint8_t moved_item_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("recent-changes"),
	                                                        dd_slice_of(storage->folder_buf,
	                                                                    sizeof storage->folder_buf));
	const dd_string first = combine_file(temp_folder, df_cs("first.jpg"),
	                                     dd_slice_of(storage->first_buf, sizeof storage->first_buf));
	const dd_string second = combine_file(temp_folder, df_cs("second.jpg"),
	                                      dd_slice_of(storage->second_buf, sizeof storage->second_buf));
	const dd_string src_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	(void)copy_test_file(src_jpg, first);
	(void)copy_test_file(src_jpg, second);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state* s = &fx->state;
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
	df_search search;
	df_search_init(&search);
	(void)df_search_add_selector_text(&search, temp_folder);
	df_view_state_open(s, &search, (dd_view_string){NULL, 0});
	(void)df_index_state_scan_items(&fx->index, &s->search_items, false, false, false, false, &df_test_cancel,
	                                df_test_cancel_gen, false);
	df_view_state_update_item_groups(s);

	df_expect_size_eq(t, 0, s->session_change_count, "nothing is changed yet", __FILE__, __LINE__);

	df_view_state_select_by_name(s, df_cs("first.jpg"), false);
	df_view_state_update_selection(s);
	df_view_state_toggle_rating(s, NULL, &s->selected, 3);

	if (!df_expect_size_eq(t, 1, s->session_change_count, "the rating is a change", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const df_session_change rated = s->session_changes[0];
	uint8_t rating_buf[64];
	const dd_string rating_str = df_format_rating(3, dd_slice_of(rating_buf, sizeof rating_buf));
	char expected_what[DF_LINE_CAP];
	const dd_string prop_rating = df_tt(DF_T_PROP_NAME_RATING);
	(void)snprintf(expected_what, sizeof expected_what, "%.*s: %.*s", (int)prop_rating.len, (const char*)prop_rating.p,
	               (int)rating_str.len, (const char*)rating_str.p);
	df_expect_text_ieq(t, df_cs(expected_what), df_cs(rated.what), "named by what it set", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, rated.paths.count, "on one item", __FILE__, __LINE__);
	if (rated.paths.count == 1)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&rated.paths, 0);
		df_expect_bool_eq(t, true, path_equal(p0, first), "on the item it was set on", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, df_view_state_changed_this_session(s, first), "which is marked as changed", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_view_state_changed_this_session(s, second), "and the other is not", __FILE__,
	                  __LINE__);

	const dd_string first_interned = df_intern(first);
	df_view_state_record_change(s, rated.icon, df_cs(rated.what), (dd_view_string){&first_interned, 1});
	df_expect_size_eq(t, 1, s->session_change_count, "the same change made again is one change", __FILE__, __LINE__);

	const dd_string renamed = combine_file(temp_folder, df_cs("renamed.jpg"),
	                                       dd_slice_of(storage->renamed_buf, sizeof storage->renamed_buf));
	const dd_string move1_from[1] = {first};
	const dd_string move1_to[1] = {renamed};
	df_view_state_move_changed_files(s, (dd_view_string){move1_from, 1}, (dd_view_string){move1_to, 1});
	df_expect_bool_eq(t, true, df_view_state_changed_this_session(s, renamed), "a renamed item keeps its mark",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_state_changed_this_session(s, first), "which leaves its old name", __FILE__,
	                  __LINE__);
	if (s->session_changes[0].paths.count == 1)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&s->session_changes[0].paths, 0);
		df_expect_bool_eq(t, true, path_equal(p0, renamed), "and its change follows it", __FILE__, __LINE__);
	}

	// A rename that hands one item's name to another - renumbering, or a swap - moves each change once, to where its
	// own item went.
	const dd_string swap_from[2] = {renamed, second};
	const dd_string swap_to[2] = {second, first};
	df_view_state_move_changed_files(s, (dd_view_string){swap_from, 2}, (dd_view_string){swap_to, 2});
	if (s->session_changes[0].paths.count == 1)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&s->session_changes[0].paths, 0);
		df_expect_bool_eq(t, true, path_equal(p0, second), "an item taking a name another gave up keeps its own change",
		                  __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, df_view_state_changed_this_session(s, second), "and its mark", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_state_changed_this_session(s, first), "which does not follow the other item on",
	                  __FILE__, __LINE__);

	// A folder moved takes the changes of everything in it along.
	const dd_string parent = parent_folder(temp_folder, dd_slice_of(storage->parent_buf, sizeof storage->parent_buf));
	const dd_string moved_folder = combine_file(parent, df_cs("recent-changes-moved"),
	                                            dd_slice_of(storage->moved_folder_buf,
	                                                        sizeof storage->moved_folder_buf));
	const df_folder_move fm_fwd[1] = {{temp_folder, moved_folder}};
	df_view_state_move_changed_folders(s, (df_folder_move_view){fm_fwd, 1});
	const dd_string moved_item = combine_file(moved_folder, sys_path_file_name(second),
	                                          dd_slice_of(storage->moved_item_buf, sizeof storage->moved_item_buf));
	df_expect_bool_eq(t, true, df_view_state_changed_this_session(s, moved_item), "a moved folder's item", __FILE__,
	                  __LINE__);
	const df_folder_move fm_back[1] = {{moved_folder, temp_folder}};
	df_view_state_move_changed_folders(s, (df_folder_move_view){fm_back, 1});

	const dd_string second_interned = df_intern(second);
	for (size_t i = 0; i < (size_t)DF_MAX_SESSION_CHANGES + 2; ++i)
	{
		char ch_buf[64];
		(void)snprintf(ch_buf, sizeof ch_buf, "change %zu", i);
		df_view_state_record_change(s, DF_ICON_TAG, df_cs(ch_buf), (dd_view_string){&second_interned, 1});
	}
	df_expect_size_eq(t, (size_t)DF_MAX_SESSION_CHANGES, s->session_change_count, "only the latest changes are kept",
	                  __FILE__, __LINE__);
	char expected_newest[64];
	(void)snprintf(expected_newest, sizeof expected_newest, "change %d", (int)DF_MAX_SESSION_CHANGES + 1);
	df_expect_text_ieq(t, df_cs(expected_newest), df_cs(s->session_changes[0].what), "newest first", __FILE__,
	                   __LINE__);

	df_view_state_select_nothing(s);
	df_view_state_update_selection(s);
	df_expect_bool_eq(t, true, df_view_state_open_changed(s, (dd_view_string){&second_interned, 1}),
	                  "a change opens again", __FILE__, __LINE__);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "with its item selected", __FILE__, __LINE__);
	if (df_item_set_count(&s->selected) == 1)
	{
		df_expect_bool_eq(t, true, item_path_eq(df_item_set_at(&s->selected, 0), second), "the one it changed",
		                  __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// product.md#recent-changes: a copy counts the items it made, and a sidecar that went along is its item's.
static void should_count_copied_items_without_their_sidecars(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t movie_buf[DF_PATH_CAP];
		uint8_t subtitle_buf[DF_PATH_CAP];
		uint8_t parent_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("recent-changes-sidecars"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string movie = combine_file(root, df_cs("Movie.mkv"),
	                                     dd_slice_of(storage->movie_buf, sizeof storage->movie_buf));
	const dd_string subtitle = combine_file(root, df_cs("Movie.en.srt"),
	                                        dd_slice_of(storage->subtitle_buf, sizeof storage->subtitle_buf));
	(void)write_test_text(movie, df_cs("video"));
	(void)write_test_text(subtitle, df_cs("1"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string root_str = df_intern(root);
	(void)df_array_append(&roots.folders, dd_view_u8_make((const uint8_t*)&root_str, sizeof root_str));
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, false);
	df_index_roots_free(&roots);

	df_view_state* s = &fx->state;
	uint8_t copied_buf[DF_PATH_CAP];
	uint8_t copied_movie_buf[DF_PATH_CAP];
	uint8_t copied_sub_buf[DF_PATH_CAP];
	const dd_string parent = parent_folder(root, dd_slice_of(storage->parent_buf, sizeof storage->parent_buf));
	const dd_string copied = combine_file(parent, df_cs("recent-changes-sidecars-copied"),
	                                      dd_slice_of(copied_buf, sizeof copied_buf));
	const dd_string copied_movie = combine_file(copied, sys_path_file_name(movie),
	                                            dd_slice_of(copied_movie_buf, sizeof copied_movie_buf));
	const dd_string copied_sub = combine_file(copied, sys_path_file_name(subtitle),
	                                          dd_slice_of(copied_sub_buf, sizeof copied_sub_buf));

	const dd_string given1[2] = {movie, subtitle};
	const uint8_t is_folder1[2] = {0, 0};
	const dd_string made1[2] = {copied_movie, copied_sub};
	df_record_dropped_files(s, DF_ICON_COPY_TO_FOLDER, df_tt(DF_T_COMMAND_COPY), (dd_view_string){given1, 2},
	                        dd_view_u8_make(is_folder1, 2), (dd_view_string){made1, 2}, (dd_view_string){NULL, 0},
	                        false);

	df_expect_size_eq(t, 1, s->session_change_count, "the copy is one change", __FILE__, __LINE__);
	if (s->session_change_count == 1 && s->session_changes[0].paths.count == 1)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&s->session_changes[0].paths, 0);
		df_expect_bool_eq(t, true, path_equal(p0, copied_movie),
		                  "of the item it made, not the sidecar that went with it", __FILE__, __LINE__);
	}

	// A sidecar copied on its own, as a related search lists one, is an item of its own.
	const dd_string given2[1] = {subtitle};
	const uint8_t is_folder2[1] = {0};
	const dd_string made2[1] = {copied_sub};
	df_record_dropped_files(s, DF_ICON_COPY_TO_FOLDER, df_tt(DF_T_COMMAND_COPY), (dd_view_string){given2, 1},
	                        dd_view_u8_make(is_folder2, 1), (dd_view_string){made2, 1}, (dd_view_string){NULL, 0},
	                        false);
	df_expect_size_eq(t, 2, s->session_change_count, "a sidecar copied alone is a change", __FILE__, __LINE__);
	if (s->session_change_count == 2 && s->session_changes[0].paths.count == 1)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&s->session_changes[0].paths, 0);
		df_expect_bool_eq(t, true, path_equal(p0, copied_sub), "of the sidecar", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_enable_based_on_selection(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state* s = &fx->state;
	df_test_fixture_browse(fx, df_string_empty());

	df_expect_size_eq(t, 0, df_item_set_count(&s->selected), "by default nothing selected", __FILE__, __LINE__);
	assert_can_process(t, s, false, false, false, false, false, "nothing selected");

	df_view_state_select_by_name(s, df_cs("test.jpg"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "select test.jpg", __FILE__, __LINE__);
	assert_can_process(t, s, true, true, true, true, true, "photo selected");

	df_view_state_select_by_name(s, df_cs("gizmo.mp4"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "select gizmo.mp4", __FILE__, __LINE__);
	assert_can_process(t, s, false, false, true, true, true, "mp4 selected");

	df_view_state_select_by_name(s, df_cs("Gherkin.xmp"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "Gherkin.xmp", __FILE__, __LINE__);
	assert_can_process(t, s, false, false, true, true, true, "xmp selected");

	df_view_state_select_by_name(s, df_cs("test.jpg"), false);
	df_view_state_select_by_name(s, df_cs("gizmo.mp4"), true);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 2, df_item_set_count(&s->selected), "test.jpg and gizmo.mp4", __FILE__, __LINE__);
	assert_can_process(t, s, false, false, true, true, true, "jpg and mp4 selected");

	df_view_state_select_by_name(s, df_cs("raw"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "folder", __FILE__, __LINE__);
	assert_can_process(t, s, false, false, false, false, true, "folder selected");

	// A type that carries no edit trait must refuse metadata and say which format refused.
	// can_process must ask file_type::has_trait so a future group-level edit trait cannot
	// silently disagree with the per-extension table.
	df_view_state_select_by_name(s, df_cs("benchmarks.zip"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "benchmarks.zip", __FILE__, __LINE__);
	assert_can_process(t, s, false, false, false, true, true, "zip selected");

	const df_process_result zip_result = df_view_state_selection_process_result(s, DF_PROCESS_CAN_SAVE_METADATA);
	df_expect_bool_eq(t, true, df_process_result_fail(&zip_result), "zip cannot save metadata", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(".zip"), df_cs(zip_result.first_file_extension), "reason names the extension", __FILE__,
	                   __LINE__);

	// A JPEG XL is turned by the orientation its codestream keeps, and edited as any photo is. A HEIF is turned by
	// its image's rotation and mirror, and edited too: Diffractor encodes no HEIF, so an edit but a turn is saved as a
	// JPEG of its own.
	df_view_state_select_by_name(s, df_cs("zoltan-tasi.jxl"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "zoltan-tasi.jxl", __FILE__, __LINE__);
	assert_can_process(t, s, true, true, true, true, true, "jxl selected");
	if (df_item_set_count(&s->selected) == 1)
	{
		df_expect_bool_eq(t, true, df_file_type_can_edit_photo(df_item_set_at(&s->selected, 0)->ft),
		                  "a JPEG XL is edited", __FILE__, __LINE__);
	}

	df_view_state_select_by_name(s, df_cs("melnik.heic"), false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "melnik.heic", __FILE__, __LINE__);
	assert_can_process(t, s, true, true, true, true, true, "heic selected");
	if (df_item_set_count(&s->selected) == 1)
	{
		df_expect_bool_eq(t, true, df_file_type_can_edit_photo(df_item_set_at(&s->selected, 0)->ft), "a HEIF is edited",
		                  __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Rename execution
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_rename(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	uint8_t p2_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_path(df_cs("Test.jpg"),
	                                          dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string save_path_1 = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(storage->p1_buf, sizeof storage->p1_buf));
	const dd_string save_path_2 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p2_buf, sizeof p2_buf));
	(void)copy_test_file(src_path, save_path_1);

	df_item test_item;
	load_item(&fx->index, save_path_1, false, &test_item);

	// docs/faces.md#62-marks: the marks the user put on its faces go with it.
	df_face_ref face_ref;
	memset(&face_ref, 0, sizeof face_ref);
	face_ref.path = df_intern(save_path_1);
	face_ref.box = (df_rectd){0.1, 0.1, 0.2, 0.2};
	df_placement_batch batch;
	memset(&batch, 0, sizeof batch);
	df_array_init(&batch.faces, sizeof(df_face_ref));
	(void)df_array_append(&batch.faces, dd_view_u8_make((const uint8_t*)&face_ref, sizeof face_ref));
	df_face_book* book = &fx->index.faces->book;
	df_placed_faces placed;
	df_placed_faces_init(&placed);
	(void)df_face_book_place(book, (df_placement_batch_view){&batch, 1}, DF_FACE_ACTION_HIDE,
	                         df_face_book_generation(book), &placed);
	df_placed_faces_free(&placed);
	df_array_free(&batch.faces);

	const df_file_op_result res = df_item_rename(&test_item, &fx->index, df_path_stem(save_path_2));
	df_expect_bool_eq(t, true, df_file_op_result_success(&res), "can rename", __FILE__, __LINE__);
	df_expect_text_ieq(t, sys_path_file_name(save_path_2), test_item.name, "renamed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(save_path_2), "renamed exists", __FILE__, __LINE__);

	df_array marks1;
	df_array marks2;
	df_array_init(&marks1, sizeof(df_face_mark));
	df_array_init(&marks2, sizeof(df_face_mark));
	(void)df_face_book_marks(book, save_path_1, &marks1);
	(void)df_face_book_marks(book, save_path_2, &marks2);
	df_expect_bool_eq(t, true, marks1.count == 0 && marks2.count == 1, "its face marks go with it", __FILE__, __LINE__);
	for (size_t i = 0; i < marks1.count; ++i)
	{
		df_face_mark_free((df_face_mark*)df_array_at(&marks1, i));
	}
	for (size_t i = 0; i < marks2.count; ++i)
	{
		df_face_mark_free((df_face_mark*)df_array_at(&marks2, i));
	}
	df_array_free(&marks1);
	df_array_free(&marks2);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_not_overwrite_during_rename(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const dd_string src_path = test_file_path(df_cs("Test.jpg"),
	                                          dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string save_path_1 = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(storage->p1_buf, sizeof storage->p1_buf));
	const dd_string save_path_2 = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(storage->p2_buf, sizeof storage->p2_buf));
	(void)copy_test_file(src_path, save_path_1);
	(void)copy_test_file(src_path, save_path_2);

	df_item test_item;
	load_item(&fx->index, save_path_1, false, &test_item);

	const df_file_op_result res = df_item_rename(&test_item, &fx->index, df_path_stem(save_path_2));
	df_expect_bool_eq(t, false, df_file_op_result_success(&res), "should not rename", __FILE__, __LINE__);
	df_expect_text_ieq(t, sys_path_file_name(save_path_1), test_item.name, "not renamed", __FILE__, __LINE__);
	uint8_t item_path_buf[DF_PATH_CAP];
	df_expect_bool_eq(t, true, path_exists(df_item_path(&test_item, dd_slice_of(item_path_buf, sizeof item_path_buf))),
	                  "exists", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_rename_file_case(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t source_buf[DF_PATH_CAP];
		uint8_t dest_buf[DF_PATH_CAP];
		uint8_t parent_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const dd_string source = df_test_temps_next_path(df_cs(".jpg"),
	                                                 dd_slice_of(storage->source_buf, sizeof storage->source_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     source);

	df_item item;
	load_item(&fx->index, source, false, &item);

	const dd_string orig_stem = df_path_stem(source);
	uint8_t upper_buf[DF_NAME_CAP];
	size_t upper_len = 0;
	(void)txt_upper_string(orig_stem, dd_slice_of(upper_buf, sizeof upper_buf), &upper_len);
	dd_string new_stem = dd_string_make(upper_buf, upper_len);
	if (dd_string_eq(new_stem, orig_stem))
	{
		(void)txt_lower_string(orig_stem, dd_slice_of(upper_buf, sizeof upper_buf), &upper_len);
		new_stem = dd_string_make(upper_buf, upper_len);
	}
	const dd_string ext = sys_path_extension(source);
	char dest_name[DF_NAME_CAP];
	(void)snprintf(dest_name, sizeof dest_name, "%.*s%.*s", (int)new_stem.len, (const char*)new_stem.p, (int)ext.len,
	               (const char*)ext.p);
	const dd_string destination = combine_file(parent_folder(source, dd_slice_of(storage->parent_buf,
	                                                                             sizeof storage->parent_buf)),
	                                           df_cs(dest_name),
	                                           dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));

	const df_file_op_result res = df_item_rename(&item, &fx->index, new_stem);
	df_expect_bool_eq(t, true, df_file_op_result_success(&res), "case-only rename succeeds", __FILE__, __LINE__);
	df_expect_text_eq(t, sys_path_file_name(destination), item.name, "item keeps renamed case", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(destination), "case-only destination exists", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #134 - an over-limit companion list cannot authorize any of a file operation.
static void should_refuse_file_operations_on_a_long_sidecar_list(dd_test* t)
{
	struct
	{
		char folder_buf[DF_PATH_CAP];
		char primary_buf[DF_PATH_CAP];
		char sidecar_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string folder = df_test_temps_next_folder(df_cs("sidecar-limit"),
	                                                   dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	const dd_string primary = df_path_combine(folder, df_cs("Original.jpg"),
	                                          dd_slice_of(storage->primary_buf, sizeof storage->primary_buf));
	const dd_string sidecar = df_path_combine(folder, df_cs("Original.xmp"),
	                                          dd_slice_of(storage->sidecar_buf, sizeof storage->sidecar_buf));
	if (!DD_EXPECT(t, folder.len != 0 && write_test_text(primary, df_cs("primary")) &&
	                      write_test_text(sidecar, df_cs("sidecar"))))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_index_folder* owner = df_index_folder_make(1, 0);
	if (!DD_EXPECT(t, owner != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	owner->path = df_intern(folder);
	df_index_file* file = df_index_folder_files_to_fill(owner);
	file->name = df_interned_of(df_cs("Original.jpg"));
	file->ft = df_files_file_type_from_name(df_interned_text(file->name));
	file->has_metadata = true;
	file->metadata = df_item_metadata_empty();
	char names[512];
	txt_str_out text = txt_str_out_make(dd_slice_of(names, sizeof names));
	txt_str_out_add(&text, df_cs("Original.xmp"));
	for (size_t i = 0; i < DF_FILE_GROUP_MAX_SIDECARS; ++i)
	{
		txt_str_out_add(&text, df_cs(" Companion.nfo"));
	}
	file->metadata.sidecars = df_interned_of(txt_str_out_text(&text));

	df_item item;
	df_item_init_file(&item, owner, file);
	df_item_set selected;
	df_item_set_init(&selected);
	df_array paths;
	df_array_init(&paths, sizeof(dd_string));
	if (DD_EXPECT_OK(t, df_item_set_add(&selected, &item)))
	{
		dd_test_expect_status(t, DD_LIMIT, df_item_set_file_paths(&selected, true, &paths),
		                      "cannot collect a partial group", __FILE__, __LINE__);
		DD_EXPECT(t, paths.count == 0);
	}
	const df_file_op_result result = df_item_rename(&item, NULL, df_cs("Renamed"));
	DD_EXPECT(t, df_file_op_result_failed(&result));
	DD_EXPECT(t, path_exists(primary) && path_exists(sidecar));
	df_expect_text_eq(t, df_interned_text(file->name), item.name, "the rename leaves the item alone", __FILE__,
	                  __LINE__);
	df_array_free(&paths);
	df_item_set_free(&selected);
	df_index_folder_release(owner);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_rollback_rename_when_sidecar_fails(dd_test* t)
{
	struct
	{
		uint8_t src_jpg_buf[DF_PATH_CAP];
		uint8_t src_xmp_buf[DF_PATH_CAP];
		uint8_t primary_buf[DF_PATH_CAP];
		uint8_t sidecar_buf[DF_PATH_CAP];
		uint8_t target_sidecar_buf[DF_PATH_CAP];
		uint8_t parent_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const dd_string primary = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->primary_buf, sizeof storage->primary_buf));
	const dd_string sidecar = replace_extension(primary, df_cs(".xmp"),
	                                            dd_slice_of(storage->sidecar_buf, sizeof storage->sidecar_buf));
	const dd_string orig_stem = df_path_stem(primary);
	char target_base[DF_NAME_CAP];
	(void)snprintf(target_base, sizeof target_base, "%.*s-renamed", (int)orig_stem.len, (const char*)orig_stem.p);
	char target_xmp_name[DF_NAME_CAP + sizeof ".xmp" - 1];
	(void)snprintf(target_xmp_name, sizeof target_xmp_name, "%s.xmp", target_base);
	const dd_string target_sidecar = combine_file(parent_folder(primary, dd_slice_of(storage->parent_buf,
	                                                                                 sizeof storage->parent_buf)),
	                                              df_cs(target_xmp_name),
	                                              dd_slice_of(storage->target_sidecar_buf,
	                                                          sizeof storage->target_sidecar_buf));

	(void)copy_test_file(test_file_path(df_cs("Test.jpg"),
	                                    dd_slice_of(storage->src_jpg_buf, sizeof storage->src_jpg_buf)),
	                     primary);
	(void)copy_test_file(test_file_path(df_cs("IMG_0604.xmp"),
	                                    dd_slice_of(storage->src_xmp_buf, sizeof storage->src_xmp_buf)),
	                     sidecar);
	(void)copy_test_file(test_file_path(df_cs("IMG_0604.xmp"),
	                                    dd_slice_of(storage->src_xmp_buf, sizeof storage->src_xmp_buf)),
	                     target_sidecar);

	df_item item;
	load_item(&fx->index, primary, false, &item);

	const df_file_op_result res = df_item_rename(&item, &fx->index, df_cs(target_base));
	df_expect_bool_eq(t, false, df_file_op_result_success(&res), "sidecar collision fails rename", __FILE__, __LINE__);
	df_expect_text_ieq(t, sys_path_file_name(primary), item.name, "item keeps original name", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(primary), "primary remains at original path", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(sidecar), "sidecar remains at original path", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_detect_original_path(dd_test* t)
{
	df_expect_bool_eq(t, true, df_path_is_original(df_cs("c:\\temp\\test.original.jpg")), "detect original", __FILE__,
	                  __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Collection membership and crash recording
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_toggle_collection_entry(dd_test* t)
{
	struct
	{
		uint8_t pic_buf[DF_PATH_CAP];
		uint8_t vid_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	(void)df_test_shared_context_get(t);
	dd_string pictures = df_string_empty();
	dd_string video = df_string_empty();
	(void)sys_known_folder_path(SYS_KNOWN_PICTURES, dd_slice_of(storage->pic_buf, sizeof storage->pic_buf), &pictures,
	                            NULL);
	(void)sys_known_folder_path(SYS_KNOWN_VIDEO, dd_slice_of(storage->vid_buf, sizeof storage->vid_buf), &video, NULL);
	const dd_string test_dir = df_test_files_folder(dd_slice_of(storage->test_dir_buf, sizeof storage->test_dir_buf));

	df_settings_index settings;
	memset(&settings, 0, sizeof settings);
	df_toggle_collection_entry(&settings, pictures, false);
	df_expect_bool_eq(t, true, settings.pictures, "pictures add", __FILE__, __LINE__);

	df_toggle_collection_entry(&settings, pictures, true);
	df_toggle_collection_entry(&settings, test_dir, false);
	df_expect_bool_eq(t, false, settings.pictures, "pictures remove", __FILE__, __LINE__);
	df_expect_text_ieq(t, test_dir, df_cs(settings.more_folders), "more_folders", __FILE__, __LINE__);

	df_toggle_collection_entry(&settings, video, false);
	const dd_string kept = is_windows_platform() ? df_cs("C:\\Kept") : df_cs("/kept");
	const dd_string without_list[2] = {test_dir, kept};
	size_t without_len = 0;
	(void)df_format_folders_without_subfolders((dd_view_string){without_list, 2},
	                                           dd_slice_of((uint8_t*)settings.without_subfolders,
	                                                       sizeof settings.without_subfolders),
	                                           &without_len);
	df_toggle_collection_entry(&settings, test_dir, true);
	df_expect_bool_eq(t, true, settings.video, "video kept", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), df_cs(settings.more_folders), "more_folders cleared", __FILE__, __LINE__);
	df_expect_text_ieq(t, kept, df_cs(settings.without_subfolders),
	                   "a folder taken out keeps no choice of its subfolders to come back with", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A folder added to a full list was cut to fit, and the cut name, another folder or a folder's parent, was indexed.
static void should_leave_out_a_collection_folder_that_does_not_fit(dd_test* t)
{
	(void)df_test_shared_context_get(t);
	df_settings_index settings;
	memset(&settings, 0, sizeof settings);
	const size_t cap = sizeof settings.more_folders;
	memset(settings.more_folders, 'a', cap - 8);
	settings.more_folders[cap - 8] = '\0';

	const dd_string folder = is_windows_platform() ? df_cs("C:\\Pictures") : df_cs("/pictures");
	df_toggle_collection_entry(&settings, folder, false);
	df_expect_size_eq(t, cap - 8, strlen(settings.more_folders), "a folder that does not fit is left out", __FILE__,
	                  __LINE__);

	const dd_string fits = is_windows_platform() ? df_cs("C:\\P") : df_cs("/p");
	df_toggle_collection_entry(&settings, fits, false);
	df_expect_size_eq(t, cap - 8 + 2 + fits.len, strlen(settings.more_folders), "a folder that fits is added", __FILE__,
	                  __LINE__);
}

// Options keeps the collection's other folders one per line, and an INI line cannot hold a line break:
// after a restart only the first folder was left. On 1.27.2 an apostrophe also opened a quote, which
// cost the reported folder its last letter.
static void should_keep_collection_folders_across_a_restart(dd_test* t)
{
	struct
	{
		char read_buf[DF_MESSAGE_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string settings_folder = df_test_temps_next_folder(df_cs("ini-collection-folders"),
	                                                            dd_slice_of(folder_buf, sizeof folder_buf));
	uint8_t ini_buf[DF_PATH_CAP];
	const dd_string ini_path = combine_file(settings_folder, df_cs("diffractor.ini"),
	                                        dd_slice_of(ini_buf, sizeof ini_buf));

	// As Options writes them, each quoted where it needs it, and then a line
	// toggle_collection_entry appends: unquoted, after \r\n.
	const dd_string more_folders = df_cs("\"C:\\Photos\"\n\"C:\\Foto's\"\r\nD:\\Raw");
	const sys_settings_config cfg = {64, 4096, t->alloc};
	const size_t store_bytes = sys_settings_size(&cfg);
	uint8_t* writer_block = (uint8_t*)dd_alloc(t->alloc, store_bytes);
	if (!DD_EXPECT(t, writer_block != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	sys_settings* writer = NULL;
	if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(writer_block, store_bytes), &cfg, ini_path, &writer, NULL)))
	{
		dd_free(t->alloc, writer_block, store_bytes);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_expect_bool_eq(t, true, sys_settings_set_text(writer, df_cs("index"), df_cs("more"), more_folders),
	                  "the folders are written", __FILE__, __LINE__);
	dd_free(t->alloc, writer_block, store_bytes);

	uint8_t* reader_block = (uint8_t*)dd_alloc(t->alloc, store_bytes);
	if (!DD_EXPECT(t, reader_block != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	sys_settings* reader = NULL;
	if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(reader_block, store_bytes), &cfg, ini_path, &reader, NULL)))
	{
		dd_free(t->alloc, reader_block, store_bytes);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	dd_string read_val = df_string_empty();
	df_expect_bool_eq(t, true,
	                  sys_settings_get_text(reader, df_cs("index"), df_cs("more"),
	                                        dd_slice_of((uint8_t*)storage->read_buf, sizeof storage->read_buf),
	                                        &read_val, NULL) == DD_OK,
	                  "and read after a restart", __FILE__, __LINE__);

	dd_string folders[16];
	size_t folder_count = 0;
	(void)df_split_collection_folders(read_val, (dd_slice_string){folders, 16}, &folder_count);
	df_expect_size_eq(t, 3, folder_count, "every folder survives", __FILE__, __LINE__);
	if (folder_count >= 3)
	{
		df_expect_text_ieq(t, df_cs("C:\\Photos"), folders[0], "the first folder is unquoted", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("C:\\Foto's"), folders[1], "an apostrophe keeps the letter after it", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("D:\\Raw"), folders[2], "and the folder the collection command added is kept",
		                   __FILE__, __LINE__);
	}
	dd_free(t->alloc, reader_block, store_bytes);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_record_crashes(dd_test* t)
{
	struct
	{
		df_crash_files_scratch append_scratch;
		uint8_t db_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string build = df_cs("test-build-1");
	const char* names[4] = {"Test.jpg", "Test90.jpg", "Small.jpg", "Lossless0.jpg"};

	for (size_t i = 0; i < 4; ++i)
	{
		uint8_t p_buf[DF_PATH_CAP];
		const dd_string path = test_file_path(df_cs(names[i]), dd_slice_of(p_buf, sizeof p_buf));

		{
			df_crash_files_db test_crash_files;
			df_crash_files_db_init(&test_crash_files, db_path, build, false);
			df_expect_bool_eq(t, false, df_crash_files_is_known(&test_crash_files, path), "is_known_crash_file",
			                  __FILE__, __LINE__);
			const uint64_t id = df_crash_files_add_open(&test_crash_files, path, df_cs("should_record_crashes"));
			df_crash_files_remove_open(&test_crash_files, id);
			df_crash_files_flush_open(&test_crash_files, (uint32_t)sys_thread_id(), &storage->append_scratch);
			df_crash_files_db_free(&test_crash_files);
		}

		{
			df_crash_files_db test_crash_files;
			df_crash_files_db_init(&test_crash_files, db_path, build, false);
			df_expect_bool_eq(t, false, df_crash_files_is_known(&test_crash_files, path), "is_known_crash_file",
			                  __FILE__, __LINE__);
			(void)df_crash_files_add_open(&test_crash_files, path, df_cs("should_record_crashes"));
			df_crash_files_flush_open(&test_crash_files, (uint32_t)sys_thread_id(), &storage->append_scratch);
			df_crash_files_db_free(&test_crash_files);
		}

		{
			df_crash_files_db test_crash_files;
			df_crash_files_db_init(&test_crash_files, db_path, build, false);
			df_expect_bool_eq(t, true, df_crash_files_is_known(&test_crash_files, path), "is_known_crash_file",
			                  __FILE__, __LINE__);
			df_crash_files_db_free(&test_crash_files);
		}
	}

	{
		df_crash_files_db test_crash_files;
		df_crash_files_db_init(&test_crash_files, db_path, build, false);
		df_expect_size_eq(t, 4, df_crash_files_skipped_count(&test_crash_files), "every crash is recorded once",
		                  __FILE__, __LINE__);
		df_crash_files_db_free(&test_crash_files);
	}

	// A repeating crash must not append the same file again, or the list would grow with every run.
	{
		df_crash_files_db test_crash_files;
		df_crash_files_db_init(&test_crash_files, db_path, build, false);
		for (size_t i = 0; i < 4; ++i)
		{
			uint8_t p_buf[DF_PATH_CAP];
			const dd_string path = test_file_path(df_cs(names[i]), dd_slice_of(p_buf, sizeof p_buf));
			(void)df_crash_files_add_open(&test_crash_files, path, df_cs("should_record_crashes"));
		}
		df_crash_files_flush_open(&test_crash_files, (uint32_t)sys_thread_id(), &storage->append_scratch);
		df_crash_files_db_free(&test_crash_files);
	}

	{
		df_crash_files_db test_crash_files;
		df_crash_files_db_init(&test_crash_files, db_path, build, false);
		df_expect_size_eq(t, 4, df_crash_files_skipped_count(&test_crash_files), "a repeated crash adds no duplicates",
		                  __FILE__, __LINE__);
		df_crash_files_db_free(&test_crash_files);
	}

	// A decoder fix ships in an update, so entries earned by an earlier release must not skip files
	// forever - the next release line retries them.
	{
		df_crash_files_db next_build;
		df_crash_files_db_init(&next_build, db_path, df_cs("test-build-2"), false);
		df_expect_size_eq(t, 0, df_crash_files_skipped_count(&next_build),
		                  "a new release retries files an older one recorded", __FILE__, __LINE__);
		df_crash_files_db_free(&next_build);
	}

	// A crash is far more costly than a missing thumbnail, so the tag is coarse: neither a rebuild nor
	// a point release may discard what the list has earned.
	uint8_t t1[32], t2[32], t3[32], t4[32], t5[32], v_buf[64];
	const dd_string tag1 = df_crash_files_release_tag(df_cs("127.1"), dd_slice_of(t1, sizeof t1));
	const dd_string tag2 = df_crash_files_release_tag(df_cs("127.9"), dd_slice_of(t2, sizeof t2));
	df_expect_text_ieq(t, tag1, tag2, "a point release keeps the skip list", __FILE__, __LINE__);

	const dd_string ver_short = df_format_version(true, dd_slice_of(v_buf, sizeof v_buf));
	const dd_string tag_ver = df_crash_files_release_tag(ver_short, dd_slice_of(t3, sizeof t3));
	const dd_string tag_app = df_crash_files_release_tag(df_app_version_text(), dd_slice_of(t4, sizeof t4));
	df_expect_text_ieq(t, tag_ver, tag_app, "the tag carries no build number", __FILE__, __LINE__);

	const dd_string tag_128 = df_crash_files_release_tag(df_cs("128.0"), dd_slice_of(t5, sizeof t5));
	df_expect_bool_eq(t, false, dd_string_eq(tag1, tag_128), "the next release line retries", __FILE__, __LINE__);

	const dd_string tag_3part = df_crash_files_release_tag(df_cs("1.27.4"), dd_slice_of(t2, sizeof t2));
	df_expect_text_ieq(t, tag1, tag_3part, "a list written by a two-part build keeps skipping on the same line",
	                   __FILE__, __LINE__);
	df_expect_bool_eq(t, false, dd_string_eq(tag_3part, tag_128),
	                  "the next release line retries in the three-part form too", __FILE__, __LINE__);

	// SRC-007 - overlapping registrations for the same path are independent; finishing one worker
	// must not erase the other worker's still-live crash claim.
	uint8_t overlap_buf[DF_PATH_CAP];
	const dd_string overlap_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(overlap_buf, sizeof overlap_buf));
	for (int pass = 0; pass < 2; ++pass)
	{
		const bool remove_first = pass == 0;
		uint8_t odb_buf[DF_PATH_CAP];
		const dd_string overlap_db_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(odb_buf, sizeof odb_buf));
		{
			df_crash_files_db test_crash_files;
			df_crash_files_db_init(&test_crash_files, overlap_db_path, build, false);
			const uint64_t first_id = df_crash_files_add_open(&test_crash_files, overlap_path, df_cs("first"));
			const uint64_t second_id = df_crash_files_add_open(&test_crash_files, overlap_path, df_cs("second"));
			df_crash_files_remove_open(&test_crash_files, remove_first ? first_id : second_id);
			df_crash_files_flush_open(&test_crash_files, (uint32_t)sys_thread_id(), &storage->append_scratch);
			df_crash_files_db_free(&test_crash_files);
		}
		{
			df_crash_files_db test_crash_files;
			df_crash_files_db_init(&test_crash_files, overlap_db_path, build, false);
			df_expect_bool_eq(t, true, df_crash_files_is_known(&test_crash_files, overlap_path),
			                  remove_first ? "second overlapping registration survives"
			                               : "first overlapping registration survives",
			                  __FILE__, __LINE__);
			df_expect_size_eq(t, 1, df_crash_files_skipped_count(&test_crash_files),
			                  "overlap is persisted once by path", __FILE__, __LINE__);
			df_crash_files_db_free(&test_crash_files);
		}
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_record_the_files_a_crash_report_names(dd_test* t)
{
	struct
	{
		df_crash_files_scratch append_scratch;
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t f1_buf[DF_PATH_CAP];
		uint8_t f2_buf[DF_PATH_CAP];
		uint8_t f3_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (df_store_build())
	{
		dd_test_skip(t, "Not applicable to Store build");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string build = df_cs("test-build-1");
	const dd_string first = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->f1_buf, sizeof storage->f1_buf));
	const dd_string second = test_file_path(df_cs("Small.jpg"), dd_slice_of(storage->f2_buf, sizeof storage->f2_buf));
	const dd_string third = test_file_path(df_cs("Test90.jpg"), dd_slice_of(storage->f3_buf, sizeof storage->f3_buf));

	{
		df_crash_files_db files;
		df_crash_files_db_init(&files, db_path, build, false);

		// The thread that faulted had the first open, another thread the second: what the faulting thread had is the
		// cause, as it is when the crash handler records it.
		df_array reported;
		df_array_init(&reported, sizeof(df_crash_reported_open_file));
		const df_crash_reported_open_file pair[2] = {{first, 7}, {second, 8}};
		(void)df_array_append(&reported, dd_view_u8_make((const uint8_t*)pair, sizeof pair));
		df_expect_size_eq(t, 1, df_crash_files_record_reported(&files, &reported, 7, &storage->append_scratch),
		                  "what the faulting thread had open", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_crash_files_is_known(&files, first),
		                  "is skipped at once, by the run that reads the report", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_crash_files_is_known(&files, second), "and what another thread had open is not",
		                  __FILE__, __LINE__);

		df_array_clear(&reported);
		const df_crash_reported_open_file single[1] = {{first, 7}};
		(void)df_array_append(&reported, dd_view_u8_make((const uint8_t*)single, sizeof single));
		df_expect_size_eq(t, 0, df_crash_files_record_reported(&files, &reported, 7, &storage->append_scratch),
		                  "a file already recorded is not recorded again", __FILE__, __LINE__);
		df_array_free(&reported);
		df_crash_files_db_free(&files);
	}

	{
		df_crash_files_db next;
		df_crash_files_db_init(&next, db_path, build, false);
		df_expect_bool_eq(t, true, df_crash_files_is_known(&next, first), "and it is skipped by the next run too",
		                  __FILE__, __LINE__);
		df_expect_size_eq(t, 1, df_crash_files_skipped_count(&next), "the list keeps one line for it", __FILE__,
		                  __LINE__);

		// The recovery callback's rule, which a thread with nothing open falls back to: all of what was open.
		df_array reported;
		df_array_init(&reported, sizeof(df_crash_reported_open_file));
		const df_crash_reported_open_file more[2] = {{second, 8}, {third, 9}};
		(void)df_array_append(&reported, dd_view_u8_make((const uint8_t*)more, sizeof more));
		df_expect_size_eq(t, 2, df_crash_files_record_reported(&next, &reported, 7, &storage->append_scratch),
		                  "a thread with none open records all", __FILE__, __LINE__);
		df_array_clear(&reported);
		df_expect_size_eq(t, 0, df_crash_files_record_reported(&next, &reported, 7, &storage->append_scratch),
		                  "an empty report records nothing", __FILE__, __LINE__);
		df_array_free(&reported);
		df_crash_files_db_free(&next);
	}

	{
		df_crash_files_db after;
		df_crash_files_db_init(&after, db_path, build, false);
		df_expect_size_eq(t, 3, df_crash_files_skipped_count(&after), "all three are on the list", __FILE__, __LINE__);
		df_crash_files_db_free(&after);

		df_crash_files_db next_release;
		df_crash_files_db_init(&next_release, db_path, df_cs("test-build-2"), false);
		df_expect_size_eq(t, 0, df_crash_files_skipped_count(&next_release), "which the next release line tries again",
		                  __FILE__, __LINE__);
		df_crash_files_db_free(&next_release);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_record_the_crash_files_of_this_release_line_only(dd_test* t)
{
	struct
	{
		df_crash_files_scratch append_scratch;
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t f1_buf[DF_PATH_CAP];
		uint8_t f2_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (df_store_build())
	{
		dd_test_skip(t, "Not applicable to Store build");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	uint8_t tag_buf[32];
	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string app_ver = df_app_version_text();
	const dd_string release_tag = df_crash_files_release_tag(app_ver, dd_slice_of(tag_buf, sizeof tag_buf));
	const df_app_version parsed_ver = df_app_version_parse(app_ver);
	char other_line[32];
	(void)snprintf(other_line, sizeof other_line, "%d.0", parsed_ver.major + 1);
	const dd_string test_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->f1_buf, sizeof storage->f1_buf));
	const dd_string small_jpg = test_file_path(df_cs("Small.jpg"),
	                                           dd_slice_of(storage->f2_buf, sizeof storage->f2_buf));

	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);

	{
		uint8_t p1_buf[DF_PATH_CAP], p2_buf[DF_PATH_CAP];
		const dd_string p1 = planted_crash_report_path(dd_slice_of(p1_buf, sizeof p1_buf));
		const dd_string p2 = planted_crash_report_path(dd_slice_of(p2_buf, sizeof p2_buf));
		write_planted_crash_report(t, p1, df_cs(other_line), true, test_jpg, small_jpg);
		write_planted_crash_report(t, p2, app_ver, true, test_jpg, small_jpg);

		const dd_block* blk1 = NULL;
		const dd_block* blk2 = NULL;
		dd_pack pack1 = {{NULL, 0}, t->alloc, 0, 0, false};
		dd_pack pack2 = {{NULL, 0}, t->alloc, 0, 0, false};
		(void)sys_crash_read(p1, &scratch, &pack1, &blk1, NULL);
		(void)sys_crash_read(p2, &scratch, &pack2, &blk2, NULL);

		web_crash_reports reports;
		memset(&reports, 0, sizeof reports);
		reports.alloc = t->alloc;
		if (blk1 != NULL)
		{
			reports.p[reports.len++] = sys_crash_report_of(blk1);
		}
		if (blk2 != NULL)
		{
			reports.p[reports.len++] = sys_crash_report_of(blk2);
		}

		df_crash_files_db files;
		df_crash_files_db_init(&files, db_path, release_tag, false);
		df_expect_size_eq(t, 1, df_record_reported_crash_files(&files, &reports, &storage->append_scratch),
		                  "only the report of this release line records what it had open", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_crash_files_is_known(&files, test_jpg), "what the faulting thread had open",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_crash_files_is_known(&files, small_jpg), "and not what another thread had",
		                  __FILE__, __LINE__);
		df_crash_files_db_free(&files);
		web_crash_reports_free(&reports);
	}

	{
		df_crash_files_db files;
		df_crash_files_db_init(&files, db_path, release_tag, false);

		uint8_t p_unsaid_buf[DF_PATH_CAP];
		const dd_string p_unsaid = planted_crash_report_path(dd_slice_of(p_unsaid_buf, sizeof p_unsaid_buf));
		(void)write_test_text(p_unsaid,
		                      df_cs("libdesktop crash report 1\napplication: Diffractor\nthread: 100\n-- end\n"));
		const dd_block* blk_unsaid = NULL;
		dd_pack pack_u = {{NULL, 0}, t->alloc, 0, 0, false};
		(void)sys_crash_read(p_unsaid, &scratch, &pack_u, &blk_unsaid, NULL);
		web_crash_reports r_unsaid;
		memset(&r_unsaid, 0, sizeof r_unsaid);
		r_unsaid.alloc = t->alloc;
		if (blk_unsaid != NULL)
		{
			r_unsaid.p[r_unsaid.len++] = sys_crash_report_of(blk_unsaid);
		}
		df_expect_size_eq(t, 0, df_record_reported_crash_files(&files, &r_unsaid, &storage->append_scratch),
		                  "a report that names no release has no say in which files are skipped", __FILE__, __LINE__);
		web_crash_reports_free(&r_unsaid);

		uint8_t p_hostile_buf[DF_PATH_CAP];
		const dd_string p_hostile = planted_crash_report_path(dd_slice_of(p_hostile_buf, sizeof p_hostile_buf));
		char hostile_text[1024];
		(void)snprintf(hostile_text, sizeof hostile_text,
		               "libdesktop crash report 1\napplication: Diffractor\nthread: 100\n"
		               "-- text %zu\nRelease: %.*s\n-- work 100 11\nno tab here\n"
		               "-- work 100 17\ndecode\tnot a path\n-- work 100 1\n\t\n-- end\n",
		               app_ver.len + 9, (int)app_ver.len, (const char*)app_ver.p);
		(void)write_test_text(p_hostile, df_cs(hostile_text));
		const dd_block* blk_hostile = NULL;
		dd_pack pack_h = {{NULL, 0}, t->alloc, 0, 0, false};
		(void)sys_crash_read(p_hostile, &scratch, &pack_h, &blk_hostile, NULL);
		web_crash_reports r_hostile;
		memset(&r_hostile, 0, sizeof r_hostile);
		r_hostile.alloc = t->alloc;
		if (blk_hostile != NULL)
		{
			r_hostile.p[r_hostile.len++] = sys_crash_report_of(blk_hostile);
		}
		df_expect_size_eq(t, 0, df_record_reported_crash_files(&files, &r_hostile, &storage->append_scratch),
		                  "and work that names no file records none", __FILE__, __LINE__);
		web_crash_reports_free(&r_hostile);
		df_crash_files_db_free(&files);
	}

	dd_arena_free(&scratch);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_say_what_a_crash_report_may_tell_of_the_run(dd_test* t)
{
	if (df_store_build())
	{
		dd_test_skip(t, "Not applicable to Store build");
		return;
	}
	df_command_line* cl = df_command_line_get();
	char saved_profile[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)saved_profile, sizeof saved_profile), df_cs(cl->profile_folder));
	const bool saved_console_test = cl->console_test;
	const bool saved_agent = cl->agent.session;
	const bool saved_network = df_network_allowed();

	cl->profile_folder[0] = '\0';
	cl->console_test = false;
	cl->agent.session = false;
	df_set_network_allowed(true);
	df_expect_bool_eq(t, true, df_run_reports_to_diffractor(), "a run of the user's reports", __FILE__, __LINE__);

	uint8_t text_buf[SYS_CRASH_MAX_TEXT];
	const dd_string text = df_crash_report_text(dd_slice_of(text_buf, sizeof text_buf));
	const web_crash_run run = web_crash_read_run(text);
	df_expect_text_ieq(t, df_app_version_text(), run.release, "the report names the release", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_app_build_text(), run.build, "and the build", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, run.reports, "and that the run reports", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, text.len < (size_t)SYS_CRASH_MAX_TEXT, "in the room there is for it", __FILE__,
	                  __LINE__);

	(void)df_text_copy(dd_slice_of((uint8_t*)cl->profile_folder, sizeof cl->profile_folder),
	                   df_cs("a profile of its own"));
	df_expect_bool_eq(t, false, df_run_reports_to_diffractor(), "a run with a profile of its own reports nothing",
	                  __FILE__, __LINE__);
	const dd_string text2 = df_crash_report_text(dd_slice_of(text_buf, sizeof text_buf));
	df_expect_bool_eq(t, false, web_crash_read_run(text2).reports, "and says so in its report", __FILE__, __LINE__);
	cl->profile_folder[0] = '\0';

	cl->console_test = true;
	df_expect_bool_eq(t, false, df_run_reports_to_diffractor(),
	                  "nor does the self-test, whose crashes are the developer's", __FILE__, __LINE__);
	cl->console_test = false;

	cl->agent.session = true;
	df_set_network_allowed(false);
	df_expect_bool_eq(t, false, df_run_reports_to_diffractor(), "nor does an agent session without the network",
	                  __FILE__, __LINE__);
	df_set_network_allowed(true);
	df_expect_bool_eq(t, true, df_run_reports_to_diffractor(), "while one that was given it reports as any run does",
	                  __FILE__, __LINE__);

	(void)df_text_copy(dd_slice_of((uint8_t*)cl->profile_folder, sizeof cl->profile_folder), df_cs(saved_profile));
	cl->console_test = saved_console_test;
	cl->agent.session = saved_agent;
	df_set_network_allowed(saved_network);
}

static void should_send_a_crash_report_once_and_remove_it(dd_test* t)
{
	struct
	{
		df_crash_files_scratch append_scratch;
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t f1_buf[DF_PATH_CAP];
		uint8_t f2_buf[DF_PATH_CAP];
		uint8_t rep_buf[DF_PATH_CAP];
		df_crash_files_db files;
		web_crash_reports reports;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (df_store_build())
	{
		dd_test_skip(t, "Not applicable to Store build");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	uint8_t tag_buf[32];
	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string app_ver = df_app_version_text();
	const dd_string release_tag = df_crash_files_release_tag(app_ver, dd_slice_of(tag_buf, sizeof tag_buf));
	const dd_string test_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->f1_buf, sizeof storage->f1_buf));
	const dd_string small_jpg = test_file_path(df_cs("Small.jpg"),
	                                           dd_slice_of(storage->f2_buf, sizeof storage->f2_buf));
	const dd_string report_path = planted_crash_report_path(dd_slice_of(storage->rep_buf, sizeof storage->rep_buf));
	write_planted_crash_report(t, report_path, app_ver, true, test_jpg, small_jpg);

	if (!DD_EXPECT_OK(t, df_read_crash_reports(sys_path_folder(report_path), &storage->reports)) ||
	    !DD_EXPECT(t, storage->reports.len == 1))
	{
		web_crash_reports_free(&storage->reports);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const sys_crash_report* report = storage->reports.p[0];
	const int64_t report_time = report->time;

	crash_server_state server;
	memset(&server, 0, sizeof server);
	server.status = 200;
	df_array_init(&server.items, sizeof(df_archive_item));
	dd_arena_init_growable(&server.arena, t->alloc, 4096);
	df_crash_report_set_transport_for_test(crash_server_post, &server);

	df_crash_files_db_init(&storage->files, db_path, release_tag, false);

	const web_crash_policy policy = {true, true, true};

	df_collect_crash_reports(&storage->files, &storage->reports, &policy, &storage->append_scratch);
	df_expect_bool_eq(t, true, df_crash_files_is_known(&storage->files, test_jpg),
	                  "what the report says was open is skipped before anything is sent", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, server.posts, "and nothing is sent yet", __FILE__, __LINE__);

	df_expect_size_eq(t, 1, df_send_collected_crash_reports(), "the report is sent", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, server.posts, "to the server once", __FILE__, __LINE__);
	DD_EXPECT(t, server.cancel == df_async_web_cancel());
	df_expect_text_ieq(t, df_cs("/crash"), df_cs(server.path), "at the address crashes go to", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Diffractor CRASH report"), df_cs(server.subject), "under the subject of a crash",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("crash.zip"), df_cs(server.file_name), "as the zip a crash is", __FILE__, __LINE__);
	df_expect_text_ieq(t, app_ver, df_cs(server.version), "naming the release that crashed", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("1316"), df_cs(server.build), "and its build", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(report_path), "and the report is gone once it is sent", __FILE__, __LINE__);

	df_expect_size_eq(t, 0, df_send_collected_crash_reports(), "a second start of the flow sends nothing", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, server.posts, "to nobody", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  str_contains(df_cs(server.message), df_cs("Release: ")) &&
	                      str_contains(df_cs(server.message), df_cs("Id: 0badf00d")),
	                  "the message carries what the run said of itself", __FILE__, __LINE__);

	// Automatic reports keep the log local.
	df_expect_size_eq(t, 1, server.items.count, "the zip holds the report alone", __FILE__, __LINE__);
	const txt_date td = {(uint64_t)report_time * TXT_DATE_INTERVALS_PER_SECOND + TXT_DATE_OFFSET_1970};
	const txt_day d = txt_date_to_day(td);
	char expected_entry[DF_NAME_CAP];
	(void)snprintf(expected_entry, sizeof expected_entry, "Diffractor-%.*s-1316-%04d%02d%02d-%02d%02d%02d.crash.txt",
	               (int)app_ver.len, (const char*)app_ver.p, d.year, d.month, d.day, d.hour, d.minute, d.second);
	if (server.items.count > 0)
	{
		const df_archive_item* item = (const df_archive_item*)df_array_at(&server.items, 0);
		df_expect_text_ieq(t, df_cs(expected_entry), df_cs(item->filename),
		                   "named for Diffractor's release, build and the time that crashed", __FILE__, __LINE__);
	}

	write_planted_crash_report(t, report_path, app_ver, true, test_jpg, small_jpg);
	server.status = 503;
	DD_EXPECT_OK(t, df_read_crash_reports(sys_path_folder(report_path), &storage->reports));
	df_collect_crash_reports(&storage->files, &storage->reports, &policy, &storage->append_scratch);
	DD_EXPECT(t, df_send_collected_crash_reports() == 0 && server.posts == 2 && path_exists(report_path));
	server.status = 200;
	DD_EXPECT_OK(t, df_read_crash_reports(sys_path_folder(report_path), &storage->reports));
	df_collect_crash_reports(&storage->files, &storage->reports, &policy, &storage->append_scratch);
	DD_EXPECT(t, df_send_collected_crash_reports() == 1 && server.posts == 3 && !path_exists(report_path));

	write_planted_crash_report(t, report_path, app_ver, true, test_jpg, small_jpg);
	const web_crash_policy disabled = {.run_may_report = true, .user_allows = false, .online = true};
	DD_EXPECT_OK(t, df_read_crash_reports(sys_path_folder(report_path), &storage->reports));
	df_collect_crash_reports(&storage->files, &storage->reports, &disabled, &storage->append_scratch);
	DD_EXPECT(t, df_send_collected_crash_reports() == 0 && server.posts == 3 && !path_exists(report_path));

	df_crash_report_set_transport_for_test(NULL, NULL);
	df_crash_files_db_free(&storage->files);
	df_array_free(&server.items);
	dd_arena_free(&server.arena);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_read_the_report_a_run_left_and_send_it_with_its_minidump(dd_test* t)
{
	struct
	{
		df_crash_files_scratch append_scratch;
		uint8_t first_buf[DF_PATH_CAP];
		char work[DF_PATH_CAP + 64];
		char planted[DF_MESSAGE_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t dump_buf[DF_PATH_CAP];
		uint8_t db_buf[DF_PATH_CAP];
		df_crash_files_db files;
		web_crash_reports reports;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (df_store_build())
	{
		dd_test_skip(t, "Not applicable to Store build");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const int64_t epoch_offset = (int64_t)(TXT_DATE_OFFSET_1970 / TXT_DATE_INTERVALS_PER_SECOND);
	const int64_t now = (int64_t)((uint64_t)sys_utc_now() / TXT_DATE_INTERVALS_PER_SECOND) - epoch_offset;
	const dd_string app_ver = df_app_version_text();
	char text_buf[512];
	const int tn = snprintf(text_buf, sizeof text_buf, "Release: %.*s\nBuild: 1316\nReports: yes\nVersion: %.*s.1316",
	                        (int)app_ver.len, (const char*)app_ver.p, (int)app_ver.len, (const char*)app_ver.p);
	const dd_string first = test_file_path(df_cs("Test.jpg"),
	                                       dd_slice_of(storage->first_buf, sizeof storage->first_buf));
	const int wn = snprintf(storage->work, sizeof storage->work, "decode thumbnail source\t%.*s", (int)first.len,
	                        (const char*)first.p);
	const dd_string other_work = df_cs("scan\t/home/me/other.jpg");

	const int pn = snprintf(storage->planted, sizeof storage->planted,
	                        "libdesktop crash report 1\napplication: Diffractor\n"
	                        "executable: /opt/diffractor/diffractor\nkernel: Linux 6.1 x86_64\nbuild-id: 0123abcd\n"
	                        "load-base: 0x55d0c0000000\nstarted: %" PRId64 "\nprocess: 4242\ntime: %" PRId64
	                        "\nuptime: 60\nsignal: 11 SIGSEGV\ncode: 1 SEGV_MAPERR\n"
	                        "address: 0x0000000000000008\nthread: 4243\nthread-name: thumbnail_decode\n"
	                        "-- text %d\n%.*s\n-- work 4243 %d\n%.*s\n-- work 4244 %zu\n%.*s\n"
	                        "-- backtrace\n./diffractor(+0x1234)[0x55d0c0001234]\n-- end\n",
	                        now - 60, now, tn, tn, text_buf, wn, wn, storage->work, other_work.len, (int)other_work.len,
	                        (const char*)other_work.p);

	const dd_string path = planted_crash_report_path(dd_slice_of(storage->path_buf, sizeof storage->path_buf));
	(void)write_test_text(path, dd_string_make((const uint8_t*)storage->planted, (size_t)pn));
	const dd_string dump = replace_extension(path, df_cs(".dmp"),
	                                         dd_slice_of(storage->dump_buf, sizeof storage->dump_buf));
	df_array dump_bytes;
	df_array_init(&dump_bytes, sizeof(uint8_t));
	(void)df_array_reserve(&dump_bytes, 4 + 64 * 1024);
	dump_bytes.count = 4 + 64 * 1024;
	memset(dump_bytes.p, 0, dump_bytes.count);
	memcpy(dump_bytes.p, "MDMP", 4);
	(void)df_test_write_file(dump, df_array_bytes(&dump_bytes));
	df_array_free(&dump_bytes);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	const dd_block* blk = NULL;
	dd_pack pack = {{NULL, 0}, t->alloc, 0, 0, false};
	const dd_status read_st = sys_crash_read(path, &scratch, &pack, &blk, NULL);
	if (!df_expect_bool_eq(t, true, read_st == DD_OK && blk != NULL, "a report libdesktop wrote is read", __FILE__,
	                       __LINE__))
	{
		dd_arena_free(&scratch);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const sys_crash_report* report = sys_crash_report_of(blk);
	df_expect_bool_eq(t, true, report->complete != 0, "whole", __FILE__, __LINE__);
	df_expect_u32_eq(t, 4243, report->thread, "it names the thread that faulted", __FILE__, __LINE__);
	size_t work_count = 0;
	(void)sys_crash_report_work(blk, &work_count);
	df_expect_size_eq(t, 2, work_count, "and the work in flight", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_equal(dd_block_string(blk, report->dump), dump), "and finds the minidump beside it",
	                  __FILE__, __LINE__);

	uint8_t tag_buf[32];
	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	const dd_string release_tag = df_crash_files_release_tag(app_ver, dd_slice_of(tag_buf, sizeof tag_buf));
	df_crash_files_db_init(&storage->files, db_path, release_tag, false);

	crash_server_state server;
	memset(&server, 0, sizeof server);
	server.status = 200;
	df_array_init(&server.items, sizeof(df_archive_item));
	dd_arena_init_growable(&server.arena, t->alloc, 4096);
	df_crash_report_set_transport_for_test(crash_server_post, &server);

	memset(&storage->reports, 0, sizeof storage->reports);
	storage->reports.alloc = t->alloc;
	storage->reports.p[0] = report;
	storage->reports.len = 1;
	const web_crash_policy policy = {true, true, true};
	const int64_t report_time = report->time;

	df_collect_crash_reports(&storage->files, &storage->reports, &policy, &storage->append_scratch);
	df_expect_bool_eq(t, true, df_crash_files_is_known(&storage->files, first),
	                  "the file the faulting thread had open is skipped", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_crash_files_is_known(&storage->files, df_cs("/home/me/other.jpg")),
	                  "and the one another thread had is not", __FILE__, __LINE__);

	df_expect_size_eq(t, 1, df_send_collected_crash_reports(), "the report is sent", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, server.posts, "once", __FILE__, __LINE__);
	df_expect_text_ieq(t, app_ver, df_cs(server.version), "for the release the report names", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(df_cs(server.message), df_cs("Crash: SIGSEGV (SEGV_MAPERR) at 0x8")),
	                  "and says what happened", __FILE__, __LINE__);

	const txt_date td = {(uint64_t)report_time * TXT_DATE_INTERVALS_PER_SECOND + TXT_DATE_OFFSET_1970};
	const txt_day d = txt_date_to_day(td);
	char dmp_entry[DF_NAME_CAP];
	(void)snprintf(dmp_entry, sizeof dmp_entry, "Diffractor-%.*s-1316-%04d%02d%02d-%02d%02d%02d.dmp", (int)app_ver.len,
	               (const char*)app_ver.p, d.year, d.month, d.day, d.hour, d.minute, d.second);
	df_expect_size_eq(t, 2, server.items.count, "the zip holds the report and its minidump", __FILE__, __LINE__);
	const df_archive_item* sent_dump = NULL;
	for (size_t i = 0; i < server.items.count; ++i)
	{
		const df_archive_item* it = (const df_archive_item*)df_array_at(&server.items, i);
		if (dd_string_eq(df_cs(it->filename), df_cs(dmp_entry)))
		{
			sent_dump = it;
			break;
		}
	}
	df_expect_bool_eq(t, true, sent_dump != NULL,
	                  "the minidump named as the report is, for the release, build and time that crashed", __FILE__,
	                  __LINE__);
	if (sent_dump != NULL)
	{
		df_expect_bool_eq(t, true,
		                  sent_dump->uncompressed_size == (uint64_t)(4 + 64 * 1024) &&
		                      sent_dump->compressed_size < sent_dump->uncompressed_size,
		                  "compressed, as a zip reader reads it", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, false, path_exists(path), "and the report is removed, since it is the run's to remove",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(dump), "with its minidump", __FILE__, __LINE__);

	df_crash_report_set_transport_for_test(NULL, NULL);
	df_crash_files_db_free(&storage->files);
	df_array_free(&server.items);
	dd_arena_free(&server.arena);
	dd_arena_free(&scratch);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_deflate_as_zlib_inflates(dd_test* t)
{
	if (df_store_build())
	{
		dd_test_skip(t, "Not applicable to Store build");
		return;
	}
	const char prefix[] = "a minidump is mostly zeros ";
	const char suffix[] = " and repeats";
	const size_t text_len = (sizeof prefix - 1) + 4096 + (sizeof suffix - 1);
	uint8_t* text = (uint8_t*)t->alloc->alloc(t->alloc->ctx, text_len);
	if (!DD_EXPECT(t, text != NULL))
	{
		return;
	}
	memcpy(text, prefix, sizeof prefix - 1);
	memset(text + (sizeof prefix - 1), 0, 4096);
	memcpy(text + (sizeof prefix - 1) + 4096, suffix, sizeof suffix - 1);

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	dd_view_u8 deflated = {NULL, 0};
	const bool ok = df_deflate_raw(NULL, dd_view_u8_make(text, text_len), &arena, &deflated);
	if (!df_expect_bool_eq(t, true, ok && deflated.len < text_len, "the bytes are compressed", __FILE__, __LINE__))
	{
		dd_arena_free(&arena);
		t->alloc->free(t->alloc->ctx, text, text_len);
		return;
	}

	uint8_t* inflated = (uint8_t*)t->alloc->alloc(t->alloc->ctx, text_len);
	if (inflated != NULL)
	{
		z_stream stream;
		memset(&stream, 0, sizeof stream);
		df_expect_i32_eq(t, Z_OK, inflateInit2(&stream, -MAX_WBITS), "as raw deflate", __FILE__, __LINE__);
		stream.next_in = deflated.p;
		stream.avail_in = (uInt)deflated.len;
		stream.next_out = (Bytef*)inflated;
		stream.avail_out = (uInt)text_len;
		df_expect_i32_eq(t, Z_STREAM_END, inflate(&stream, Z_FINISH), "which zlib reads to its end", __FILE__,
		                 __LINE__);
		inflateEnd(&stream);
		df_expect_bool_eq(t, true, stream.total_out == text_len && memcmp(inflated, text, text_len) == 0,
		                  "as the bytes they were", __FILE__, __LINE__);
		t->alloc->free(t->alloc->ctx, inflated, text_len);
	}
	dd_arena_free(&arena);
	t->alloc->free(t->alloc->ctx, text, text_len);
}

static void should_anchor_duplicate_report_sets(dd_test* t)
{
	struct
	{
		uint8_t b3[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	{
		uint8_t b0[DF_PATH_CAP], b1[DF_PATH_CAP], b2[DF_PATH_CAP];
		const df_duplicate_report_test_photo photos[3] = {
			duplicate_report_photo(df_cs("z.jpg"), 1, 0x100, dd_slice_of(b0, sizeof b0)),
			duplicate_report_photo(df_cs("other.jpg"), 2, 0x100, dd_slice_of(b1, sizeof b1)),
			duplicate_report_photo(df_cs("a.jpg"), 1, 0x100, dd_slice_of(b2, sizeof b2)),
		};
		const df_duplicate_report_anchor_stats stats = df_calc_duplicate_report_anchor_stats_for_tests(
			(df_duplicate_report_test_photo_view){photos, 3});
		df_expect_size_eq(t, 1, stats.sets, "global index equal to bucket size is a valid anchor", __FILE__, __LINE__);
		df_expect_size_eq(t, 2, stats.grouped_photos, "the anchored set includes both matching photos", __FILE__,
		                  __LINE__);
	}

	{
		uint8_t b0[DF_PATH_CAP], b1[DF_PATH_CAP], b2[DF_PATH_CAP];
		const df_duplicate_report_test_photo photos[4] = {
			duplicate_report_photo(df_cs("outside-0.jpg"), 1, 0, dd_slice_of(b0, sizeof b0)),
			duplicate_report_photo(df_cs("outside-1.jpg"), 2, 0, dd_slice_of(b1, sizeof b1)),
			duplicate_report_photo(df_cs("z.jpg"), 3, 0x200, dd_slice_of(b2, sizeof b2)),
			duplicate_report_photo(df_cs("a.jpg"), 3, 0x200, dd_slice_of(storage->b3, sizeof storage->b3)),
		};
		const df_duplicate_report_anchor_stats stats = df_calc_duplicate_report_anchor_stats_for_tests(
			(df_duplicate_report_test_photo_view){photos, 4});
		df_expect_size_eq(t, 1, stats.sets,
		                  "a later smaller path can replace an anchor whose index equals the bucket size", __FILE__,
		                  __LINE__);
	}

	{
		uint8_t b0[DF_PATH_CAP], b1[DF_PATH_CAP];
		const df_duplicate_report_test_photo photos[2] = {
			duplicate_report_photo(df_cs("a.jpg"), 1, 0, dd_slice_of(b0, sizeof b0)),
			duplicate_report_photo(df_cs("b.jpg"), 1, 0, dd_slice_of(b1, sizeof b1)),
		};
		const df_duplicate_report_anchor_stats stats = df_calc_duplicate_report_anchor_stats_for_tests(
			(df_duplicate_report_test_photo_view){photos, 2});
		df_expect_size_eq(t, 0, stats.sets, "a bucket with no usable hash has no eligible anchor", __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void quiet_dup_print(void* ctx, dd_string line)
{
	(void)ctx;
	(void)line;
}

/* Notes whether the report said it stopped. */
static void stopped_dup_print(void* ctx, dd_string line)
{
	if (line.len >= 8 && memcmp(line.p, "Stopped:", 8) == 0)
	{
		*(bool*)ctx = true;
	}
}

static void should_fail_duplicate_report_command_output_errors(dd_test* t)
{
	struct
	{
		uint8_t tmp_buf[DF_PATH_CAP];
		uint8_t missing_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t dir_buf[DF_PATH_CAP], rel_name_buf[DF_PATH_CAP];
	const dd_string input = df_test_temps_next_folder(df_cs("dup-report-empty"),
	                                                  dd_slice_of(storage->tmp_buf, sizeof storage->tmp_buf));
	df_expect_bool_eq(t, true, path_exists(input), "empty input folder is created", __FILE__, __LINE__);

	uint8_t mparent_buf[DF_PATH_CAP];
	const dd_string mparent = combine_file(input, df_cs("missing"), dd_slice_of(mparent_buf, sizeof mparent_buf));
	const dd_string missing_parent_output = combine_file(mparent, df_cs("report.txt"),
	                                                     dd_slice_of(storage->missing_buf,
	                                                                 sizeof storage->missing_buf));
	df_expect_i32_eq(t, 1, df_run_duplicate_report(input, missing_parent_output, quiet_dup_print, NULL, NULL, 0u),
	                 "a requested report under a missing parent fails", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(missing_parent_output), "failed report output is not created", __FILE__,
	                  __LINE__);

	const dd_string directory_output = combine_file(input, df_cs("report-directory"),
	                                                dd_slice_of(dir_buf, sizeof dir_buf));
	df_expect_bool_eq(t, true, sys_dir_create(directory_output, NULL) == DD_OK, "directory output target is created",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_run_duplicate_report(input, directory_output, quiet_dup_print, NULL, NULL, 0u),
	                 "a requested report that names a directory fails", __FILE__, __LINE__);

	const dd_string rel_path = df_test_temps_next_path(df_cs(".txt"), dd_slice_of(rel_name_buf, sizeof rel_name_buf));
	const dd_string relative_name = sys_path_file_name(rel_path);
	if (path_exists(relative_name))
	{
		(void)sys_path_delete(relative_name, NULL);
	}
	df_expect_bool_eq(t, false, path_exists(relative_name), "relative report starts absent", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_run_duplicate_report(input, relative_name, quiet_dup_print, NULL, NULL, 0u),
	                 "a bare relative report name writes to the current folder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(relative_name), "relative report output is created", __FILE__, __LINE__);
	(void)sys_path_delete(relative_name, NULL);

	df_expect_i32_eq(t, 0, df_run_duplicate_report(input, df_string_empty(), quiet_dup_print, NULL, NULL, 0u),
	                 "stdout-only duplicate report remains successful", __FILE__, __LINE__);

	df_cancel cancel = {0};
	const uint32_t gen = df_cancel_begin(&cancel);
	(void)df_cancel_begin(&cancel);
	bool said_stopped = false;
	df_expect_i32_eq(t, 1,
	                 df_run_duplicate_report(input, df_string_empty(), stopped_dup_print, &said_stopped, &cancel, gen),
	                 "a cancelled duplicate report stops and fails", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, said_stopped, "a cancelled duplicate report says it stopped", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool env_facts_eq(const sys_environment_facts* a, const sys_environment_facts* b)
{
	return a->family == b->family && a->release == b->release && a->process == b->process && a->machine == b->machine &&
	       a->package == b->package;
}

static void check_env_round_trip(dd_test* t, sys_environment_facts facts, const char* what)
{
	const uint64_t packed = sys_environment_pack(&facts);
	sys_environment_facts read_back;
	memset(&read_back, 0, sizeof read_back);
	const bool ok = sys_environment_unpack(packed, &read_back);
	df_expect_bool_eq(t, true, ok, what, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, env_facts_eq(&read_back, &facts), what, __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The ping store keeps daily aggregate totals, so whatever the ingest decodes on the day is the
// only reading of that day that will ever exist: a field misread for a month is a month gone. The
// decoder therefore lives here beside the encoder, and this covers every field at its extremes.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_round_trip_the_environment_mask(dd_test* t)
{
	// Nothing established: every field answers unknown, which is a reading rather than an absence.
	check_env_round_trip(t, (sys_environment_facts){0}, "an unidentified machine");

	// Every field at the top of its range at once.
	check_env_round_trip(t,
	                     (sys_environment_facts){SYS_FAMILY_OTHER, SYS_RELEASE_OTHER, SYS_ARCH_OTHER, SYS_ARCH_OTHER,
	                                             SYS_PACKAGE_OTHER},
	                     "every field at its widest");

	// The cross-tabs the fields exist to answer, each one a real shape.
	check_env_round_trip(t,
	                     (sys_environment_facts){SYS_FAMILY_WINDOWS, SYS_RELEASE_WINDOWS_11, SYS_ARCH_X86, SYS_ARCH_X64,
	                                             SYS_PACKAGE_INSTALLER},
	                     "a 32-bit process on 64-bit Windows 11");
	check_env_round_trip(t,
	                     (sys_environment_facts){SYS_FAMILY_WINDOWS, SYS_RELEASE_WINDOWS_10, SYS_ARCH_X64,
	                                             SYS_ARCH_ARM64, SYS_PACKAGE_MICROSOFT_STORE},
	                     "an x64 build on arm64 hardware under translation");
	check_env_round_trip(t,
	                     (sys_environment_facts){SYS_FAMILY_LINUX, SYS_RELEASE_UNKNOWN, SYS_ARCH_RISCV64,
	                                             SYS_ARCH_RISCV64, SYS_PACKAGE_FLATPAK},
	                     "a Linux package");

	// Each field on its own, so a shift or a width that is wrong cannot hide behind a neighbour.
	const uint8_t families[3] = {SYS_FAMILY_UNKNOWN, SYS_FAMILY_WINDOWS, SYS_FAMILY_OTHER};
	for (size_t i = 0; i < 3; ++i)
	{
		sys_environment_facts f = {0};
		f.family = families[i];
		check_env_round_trip(t, f, "an OS family alone");
	}
	const uint8_t releases[3] = {SYS_RELEASE_UNKNOWN, SYS_RELEASE_WINDOWS_7, SYS_RELEASE_OTHER};
	for (size_t i = 0; i < 3; ++i)
	{
		sys_environment_facts f = {0};
		f.release = releases[i];
		check_env_round_trip(t, f, "an OS version alone");
	}
	const uint8_t archs[3] = {SYS_ARCH_UNKNOWN, SYS_ARCH_X86, SYS_ARCH_OTHER};
	for (size_t i = 0; i < 3; ++i)
	{
		sys_environment_facts f1 = {0};
		f1.process = archs[i];
		check_env_round_trip(t, f1, "a process architecture alone");
		sys_environment_facts f2 = {0};
		f2.machine = archs[i];
		check_env_round_trip(t, f2, "an OS architecture alone");
	}
	const uint8_t packages[3] = {SYS_PACKAGE_UNKNOWN, SYS_PACKAGE_APPIMAGE, SYS_PACKAGE_OTHER};
	for (size_t i = 0; i < 3; ++i)
	{
		sys_environment_facts f = {0};
		f.package = packages[i];
		check_env_round_trip(t, f, "a package alone");
	}

	// The layout version is read first and anything else fails closed.
	const sys_environment_facts win11 = {SYS_FAMILY_WINDOWS, SYS_RELEASE_WINDOWS_11, 0, 0, 0};
	const uint64_t packed = sys_environment_pack(&win11);
	df_expect_u32_eq(t, (uint32_t)SYS_ENVIRONMENT_LAYOUT, (uint32_t)(packed & 0xfu), "the version is the first field",
	                 __FILE__, __LINE__);
	sys_environment_facts dummy = {0};
	df_expect_bool_eq(t, false, sys_environment_unpack((packed & ~UINT64_C(0xf)) | UINT64_C(0xf), &dummy),
	                  "an unrecognised layout is left undecoded", __FILE__, __LINE__);

	// A reserved bit means the writer knew something this reader does not, so the same rule applies.
	df_expect_u64_eq(t, 0, packed >> 27, "nothing is written above the last field", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, sys_environment_unpack(packed | (UINT64_C(1) << 27), &dummy),
	                  "a value using a reserved bit is left undecoded", __FILE__, __LINE__);

	const sys_environment_facts ordinary = {SYS_FAMILY_WINDOWS, SYS_RELEASE_WINDOWS_11, SYS_ARCH_X64, SYS_ARCH_X64,
	                                        SYS_PACKAGE_INSTALLER};
	char hex_buf[32];
	const int hn = snprintf(hex_buf, sizeof hex_buf, "%" PRIx64, sys_environment_pack(&ordinary));
	df_expect_bool_eq(t, true, hn > 0 && hn <= 8, "an ordinary machine packs into a short value", __FILE__, __LINE__);
}

// A view_state opened over the fixture collection, with no window. Every test below drives the same
// entry points the commands do, so what they pin is the behavior a user sees rather than a helper.
static void should_retest_the_sidebar_globe_button_when_pointed_at(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_sidebar_init(&fx->state);

	df_expect_bool_eq(t, true, df_sidebar_should_invoke_globe_release(true, false, true),
	                  "releasing on the globe button invokes Explore", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_sidebar_should_invoke_globe_release(true, false, false),
	                  "releasing off the globe button does not open Explore", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_sidebar_should_invoke_globe_release(true, true, true),
	                  "releasing after dragging the globe does not open Explore", __FILE__, __LINE__);

	const bool globe_ok = df_sidebar_test_globe_button_hover_and_press(t);
	df_expect_bool_eq(t, true, globe_ok, "globe button responds to the pointer and Escape restores both globes",
	                  __FILE__, __LINE__);

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

static void should_show_the_sidebar_faces_button_beside_the_switch_and_before_previews(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_sidebar_init(&fx->state);
	df_sidebar_faces_changed(&fx->state);

	const bool off_ok = df_sidebar_test_faces_switch_layout(&fx->state);
	df_expect_bool_eq(t, true, off_ok,
	                  "while face search is off its faces take the switch's line with the Faces button", __FILE__,
	                  __LINE__);

	df_face_search_configure(fx->index.faces, true, true, false);
	df_sidebar_faces_changed(&fx->state);
	const bool on_ok = df_sidebar_test_faces_row_layout(&fx->state);
	df_expect_bool_eq(t, true, on_ok, "with face search on the row of faces holds the button before previews arrive",
	                  __FILE__, __LINE__);

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

static void should_pan_year_columns_in_the_sidebar_calendar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_sidebar_init(&fx->state);

	for (int32_t scale = 1; scale <= 2; ++scale)
	{
		const bool ok = df_sidebar_test_calendar_pan(t, &fx->state, scale);
		df_expect_bool_eq(t, true, ok, "sidebar calendar year columns pan, clamp, and hit-test cleanly", __FILE__,
		                  __LINE__);
	}

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

// The pie and the globe keep one size; the calendar is a timeline, so it takes the sidebar's width and fills
// it with years whatever the collection offers, ending at this year.
static void should_fill_the_sidebar_calendar_with_years(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_sidebar_init(&fx->state);

	const df_calendar_fill_result res = df_sidebar_test_calendar_fill_years_detail(&fx->state);
	df_expect_i32_eq(t, 600, res.measured_width, "the calendar is as wide as the sidebar", __FILE__, __LINE__);
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		df_expect_bool_eq(t, true, res.earlier_fills[pass], "earlier years fill the width the offered ones leave",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, res.ends_at_this_year[pass], "the calendar still ends at this year", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, res.no_empty_width[pass], "no width is left empty", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, res.offered_matches[pass],
		                  pass == 0 ? "the years before a worked-out start are offered like any other"
		                            : "the years before a typed start are empty and cannot be opened",
		                  __FILE__, __LINE__);
	}

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

// The keyboard reaches the calendar's months, earliest first: those the collection has reached, in the years the
// window shows, and none still to come. Pressed, a month opens as a click on it does.
static void should_open_a_calendar_month_from_the_keyboard(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_sidebar_init(&fx->state);

	const bool ok = df_sidebar_test_calendar_keyboard_month(t, &fx->state);
	df_expect_bool_eq(t, true, ok, "keyboard opens a calendar month search", __FILE__, __LINE__);

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

static void should_hint_the_shortcut_for_the_action_under_the_pointer(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_sidebar_init(&fx->state);

	uint8_t exp_buf[128];
	uint8_t fac_buf[128];
	uint8_t exit_buf[128];
	uint8_t got_buf[128];

	const dd_string exp_hint = df_command_shortcut_hint(&fx->state, DF_CMD_EXPLORE,
	                                                    dd_slice_of(exp_buf, sizeof exp_buf));
	const dd_string fac_hint = df_command_shortcut_hint(&fx->state, DF_CMD_FACES, dd_slice_of(fac_buf, sizeof fac_buf));

	const ld_rectf globe_bounds = {0.0f, 0.0f, 200.0f, 200.0f};
	const ld_pointf exp_pt = df_sidebar_globe_expand_center_for_test(globe_bounds);
	const dd_string globe_exp_hint = df_sidebar_globe_hint_for_test(globe_bounds, exp_pt,
	                                                                dd_slice_of(got_buf, sizeof got_buf));
	df_expect_text_eq(t, exp_hint, globe_exp_hint, "the globe's Expand ends with the Explore shortcut", __FILE__,
	                  __LINE__);

	const dd_string globe_center_hint = df_sidebar_globe_hint_for_test(globe_bounds, (ld_pointf){100.0f, 100.0f},
	                                                                   dd_slice_of(got_buf, sizeof got_buf));
	df_expect_text_eq(t, df_string_empty(), globe_center_hint, "the globe away from Expand does not advertise Explore",
	                  __FILE__, __LINE__);

	const ld_rectf face_bounds = {0.0f, 0.0f, 240.0f, 40.0f};
	const dd_string face_btn_hint = df_sidebar_face_row_hint_for_test(face_bounds, (ld_pointf){220.0f, 20.0f},
	                                                                  dd_slice_of(got_buf, sizeof got_buf));
	df_expect_text_eq(t, fac_hint, face_btn_hint, "the Faces button shows the same key as the toolbar", __FILE__,
	                  __LINE__);

	const dd_string face_gap_hint = df_sidebar_face_row_hint_for_test(face_bounds, (ld_pointf){110.0f, 20.0f},
	                                                                  dd_slice_of(got_buf, sizeof got_buf));
	df_expect_bool_eq(t, true, face_gap_hint.len == 0, "the gap between faces and their button does not act", __FILE__,
	                  __LINE__);

	uint8_t kbuf[64];
	const dd_string close_accel = ui_key_text(UI_MOD_CTRL | (UI_KEY_F1 + 3), dd_slice_of(kbuf, sizeof kbuf));
	char expected_exit[128];
	const dd_string press = df_tt(DF_T_KEYBOARD_ACCELERATOR_PRESS);
	const int en = snprintf(expected_exit, sizeof expected_exit, "%.*s %.*s", (int)press.len, (const char*)press.p,
	                        (int)close_accel.len, (const char*)close_accel.p);
	const dd_string expected_exit_s = en > 0 ? df_cs(expected_exit) : df_string_empty();
	const dd_string exit_hint = df_command_shortcut_hint(&fx->state, DF_CMD_EXIT,
	                                                     dd_slice_of(exit_buf, sizeof exit_buf));
	df_expect_text_eq(t, expected_exit_s, exit_hint, "in normal Items the close shortcut exits the application",
	                  __FILE__, __LINE__);

	fx->state.is_full_screen = true;
	const dd_string fs_exit_hint = df_command_shortcut_hint(&fx->state, DF_CMD_EXIT,
	                                                        dd_slice_of(exit_buf, sizeof exit_buf));
	df_expect_text_eq(t, df_string_empty(), fs_exit_hint, "in fullscreen the same key is not Exit", __FILE__, __LINE__);

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

// A bubble is placed in screen pixels, which the frame of the pane it is over converts its own to: the view frame's
// for its gestures - those over the sidebar it holds among them - and each bar's for its own, while hover tracking stays
// in the pane's pixels.
static void should_place_sidebar_and_bar_bubbles_in_screen_coordinates(dd_test* t)
{
	df_settings* st = df_setting();
	const bool saved_help = st->show_help_tooltips;
	const bool saved_debug = st->show_debug_info;
	st->show_help_tooltips = true;
	st->show_debug_info = false;

	const df_bubble_screen_result r = df_frame_test_bubble_screen_coordinates_detail();
	df_expect_bool_eq(t, true, r.waits_half_second,
	                  "a bubble waits for half a second of near-stillness before appearing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, r.gesture_converted,
	                  "a gesture's bubble is placed through its frame's client-to-screen conversion", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, r.popup_received_screen, "the actual popup receives the screen anchor", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, r.hover_in_client, "hover tracking remains in the host's client coordinates", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, r.title_converted, "title-bar bubbles use their frame's client-to-screen conversion too",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, r.status_converted,
	                  "status-bar bubbles use their frame's client-to-screen conversion too", __FILE__, __LINE__);

	st->show_help_tooltips = saved_help;
	st->show_debug_info = saved_debug;
}

static void should_wait_for_a_still_pointer_before_showing_bubbles(dd_test* t)
{
	df_settings* st = df_setting();
	const bool saved_help = st->show_help_tooltips;
	const bool saved_debug = st->show_debug_info;
	st->show_help_tooltips = true;
	st->show_debug_info = false;

	const bool ok = df_frame_test_bubble_dwell(t);
	df_expect_bool_eq(t, true, ok, "bubbles wait for a still pointer for the dwell delay before appearing", __FILE__,
	                  __LINE__);

	st->show_help_tooltips = saved_help;
	st->show_debug_info = saved_debug;
}

static void should_follow_pointer_with_fast_hover_bubbles(dd_test* t)
{
	df_settings* st = df_setting();
	const bool saved_help = st->show_help_tooltips;
	st->show_help_tooltips = true;

	df_expect_bool_eq(t, true, df_bubble_delay_follows_pointer(DF_BUBBLE_DELAY_SIDEBAR_ENTRY_MS),
	                  "sidebar entry bubble follows pointer", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_bubble_delay_follows_pointer(DF_BUBBLE_DELAY_SCROLLBAR_ENTRY_MS),
	                  "scrollbar entry bubble follows pointer", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_bubble_delay_follows_pointer(DF_BUBBLE_DELAY_HELP_MS),
	                  "help bubble does not follow pointer", __FILE__, __LINE__);

	const df_fast_hover_result res = df_frame_test_fast_hover_bubbles_detail();
	df_expect_bool_eq(t, true, res.follows_first && res.follows_second, "the bubble follows the current target",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, res.stays_visible_between_rows, "the bubble stays visible between sidebar rows",
	                  __FILE__, __LINE__);

	st->show_help_tooltips = saved_help;
}

// The view frame serves its strip and its panel as a window serves its tree, and works the view's own content through
// the gestures the view hands it.
static void should_offer_a_view_s_own_content_only_to_its_gestures(dd_test* t)
{
	const bool ok = df_frame_test_view_content_gestures(t);
	df_expect_bool_eq(t, true, ok, "a view's own content is offered only to its active gestures", __FILE__, __LINE__);
}

// The plan clears a destination held by a file the same run renames away, so the run has to free it
// rather than fail on it. Every row here wants the next row's current name.
static void should_run_a_rename_onto_vacated_names(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-run-chain"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string src_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const char* names[3] = {"Item 001.jpg", "Item 002.jpg", "Item 003.jpg"};

	df_array before[3];
	for (size_t i = 0; i < 3; ++i)
	{
		df_array_init(&before[i], sizeof(uint8_t));
		uint8_t p_buf[DF_PATH_CAP];
		const dd_string path = combine_file(root, df_cs(names[i]), dd_slice_of(p_buf, sizeof p_buf));
		(void)copy_test_file(src_jpg, path);
		(void)append_test_text(path, df_cs(names[i]));
		(void)df_test_read_file(path, &before[i]);
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		for (size_t i = 0; i < 3; ++i)
		{
			df_array_free(&before[i]);
		}
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	df_view_state_select_all(&fx->state);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 3, df_item_set_count(&fx->state.selected), "the fixture folder is selected", __FILE__,
	                  __LINE__);

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template),
	                   df_cs("Item ###"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("2"));
	st->rename.collision = DF_COLLISION_BLOCK_RUN;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_view_rename_can_run(), "a chained rename can run", __FILE__, __LINE__);
	df_view_rename_run();

	const df_view_list* list = df_view_rename_list_for_test();
	df_expect_bool_eq(t, true, list != NULL && list->showing_results, "the rows show the run, not the plan", __FILE__,
	                  __LINE__);
	const dd_string status = df_view_rename_ops.status(&fx->state);
	df_expect_bool_eq(t, true, status.len > 0 && !df_text_ieq(status, df_tt(DF_T_PROCESSING)),
	                  "the status states the run's outcome", __FILE__, __LINE__);

	if (list != NULL)
	{
		df_expect_u32_eq(t, 3, df_view_list_column_count(list), "a Status column follows the review's two", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_T_STATUS, (int32_t)list->col_titles[2], "under its own heading", __FILE__,
		                 __LINE__);
		df_expect_size_eq(t, 3, list->rows.count, "every reviewed row stays", __FILE__, __LINE__);
		for (size_t i = 0; i < list->rows.count; ++i)
		{
			const df_list_row* row = (const df_list_row*)df_array_at(&list->rows, i);
			df_expect_bool_eq(t, true,
			                  txt_str_starts(df_cs(row->col[0]), df_cs("Item 00")) &&
			                      txt_str_starts(df_cs(row->col[1]), df_cs("Item 00")),
			                  "each row keeps its old and new names", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_tt(DF_T_RESULT_SUCCESS), df_cs(row->col[2]), row->col[0], __FILE__, __LINE__);
		}
	}

	char completion_status[DF_LINE_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)completion_status, sizeof completion_status), status);
	df_view_rename_ops.refresh_from_source(&fx->state);
	df_expect_text_ieq(t, df_cs(completion_status), df_view_rename_ops.status(&fx->state),
	                   "the file notification retains the real run summary", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, list != NULL && list->showing_results,
	                  "completed rows survive their own file notifications", __FILE__, __LINE__);

	uint8_t p3_buf[DF_PATH_CAP], p4_buf[DF_PATH_CAP];
	const dd_string p1 = combine_file(root, df_cs("Item 001.jpg"),
	                                  dd_slice_of(storage->p1_buf, sizeof storage->p1_buf));
	const dd_string p2 = combine_file(root, df_cs("Item 002.jpg"),
	                                  dd_slice_of(storage->p2_buf, sizeof storage->p2_buf));
	const dd_string p3 = combine_file(root, df_cs("Item 003.jpg"), dd_slice_of(p3_buf, sizeof p3_buf));
	const dd_string p4 = combine_file(root, df_cs("Item 004.jpg"), dd_slice_of(p4_buf, sizeof p4_buf));
	df_expect_bool_eq(t, false, path_exists(p1), "the vacated name is gone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(p2), "Item 002.jpg was written", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(p3), "Item 003.jpg was written", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(p4), "Item 004.jpg was written", __FILE__, __LINE__);

	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(p2, &actual);
	DD_EXPECT_BYTES(t, df_array_bytes(&before[0]), df_array_bytes(&actual));
	(void)df_test_read_file(p3, &actual);
	DD_EXPECT_BYTES(t, df_array_bytes(&before[1]), df_array_bytes(&actual));
	(void)df_test_read_file(p4, &actual);
	DD_EXPECT_BYTES(t, df_array_bytes(&before[2]), df_array_bytes(&actual));
	df_array_free(&actual);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	const dd_block* dir_blk = NULL;
	dd_pack dir_pack = {{NULL, 0}, t->alloc, 0, 0, false};
	if (DD_EXPECT_OK(t, sys_listing_list(root, true, &scratch, &dir_pack, &dir_blk, NULL)))
	{
		size_t dir_count = 0;
		const sys_entry* entries = sys_listing_entries(dir_blk, &dir_count);
		size_t file_count = 0;
		for (size_t i = 0; i < dir_count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				file_count += 1;
				df_expect_bool_eq(t, false, str_contains(sys_listing_name(dir_blk, &entries[i]), df_cs(" (")),
				                  "reviewed name, not a generated variant", __FILE__, __LINE__);
			}
		}
		df_expect_size_eq(t, 3, file_count, "the folder holds exactly the three renamed files", __FILE__, __LINE__);
		dd_block_free(dir_blk, t->alloc);
	}
	dd_arena_free(&scratch);

	df_view_rename_ops.deactivate(&fx->state);
	st->rename = saved;
	df_test_fixture_destroy(fx);
	for (size_t i = 0; i < 3; ++i)
	{
		df_array_free(&before[i]);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct cancel_rename_hook_ctx
{
	dd_string first;
	dd_string second;
	dd_string root;
	int32_t block_numbered;
	df_view_state* state;
} cancel_rename_hook_ctx;

static cancel_rename_hook_ctx g_cancel_rename_ctx;

static void cancel_rename_after_move_hook(dd_string from, dd_string to)
{
	if (path_equal(from, g_cancel_rename_ctx.first) && path_equal(to, g_cancel_rename_ctx.second))
	{
		df_view_rename_ops.cancel_operation(g_cancel_rename_ctx.state);
	}
	if (g_cancel_rename_ctx.block_numbered == 2)
	{
		uint8_t n2_buf[DF_PATH_CAP], n2_xmp_buf[DF_PATH_CAP];
		const dd_string n2 = combine_file(g_cancel_rename_ctx.root, df_cs("2 (2).jpg"),
		                                  dd_slice_of(n2_buf, sizeof n2_buf));
		if (path_equal(to, n2))
		{
			const dd_string n2_xmp = combine_file(g_cancel_rename_ctx.root, df_cs("2 (2).xmp"),
			                                      dd_slice_of(n2_xmp_buf, sizeof n2_xmp_buf));
			(void)write_test_text(n2_xmp, df_cs("unrelated sidecar"));
		}
	}
}

static void should_recover_canceled_rename_sidecars_as_a_group(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		uint8_t third_buf[DF_PATH_CAP];
		uint8_t first_xmp_buf[DF_PATH_CAP];
		uint8_t second_xmp_buf[DF_PATH_CAP];
		uint8_t third_xmp_buf[DF_PATH_CAP];
		uint8_t rec_buf[DF_PATH_CAP];
		uint8_t rec_xmp_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const struct
	{
		bool block_reviewed;
		int32_t block_numbered;
		bool first_has_sidecar;
	} cases[5] = {
		{true, 0, true}, {true, 1, true}, {false, 0, true}, {true, 0, false}, {true, 2, true},
	};

	const dd_string src_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	df_array source_bytes;
	df_array_init(&source_bytes, sizeof(uint8_t));
	(void)df_test_read_file(src_jpg, &source_bytes);

	for (size_t ci = 0; ci < 5; ++ci)
	{
		const bool block_reviewed = cases[ci].block_reviewed;
		const int32_t block_numbered = cases[ci].block_numbered;
		const bool first_has_sidecar = cases[ci].first_has_sidecar;

		const dd_string root = df_test_temps_next_folder(df_cs("rename-cancel-group"),
		                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
		const dd_string first = combine_file(root, df_cs("1.jpg"),
		                                     dd_slice_of(storage->first_buf, sizeof storage->first_buf));
		const dd_string second = combine_file(root, df_cs("2.jpg"),
		                                      dd_slice_of(storage->second_buf, sizeof storage->second_buf));
		const dd_string third = combine_file(root, df_cs("3.jpg"),
		                                     dd_slice_of(storage->third_buf, sizeof storage->third_buf));
		const dd_string first_xmp = replace_extension(first, df_cs(".xmp"),
		                                              dd_slice_of(storage->first_xmp_buf,
		                                                          sizeof storage->first_xmp_buf));
		const dd_string second_xmp = replace_extension(second, df_cs(".xmp"),
		                                               dd_slice_of(storage->second_xmp_buf,
		                                                           sizeof storage->second_xmp_buf));
		const dd_string third_xmp = replace_extension(third, df_cs(".xmp"),
		                                              dd_slice_of(storage->third_xmp_buf,
		                                                          sizeof storage->third_xmp_buf));

		(void)df_test_write_file(first, df_array_bytes(&source_bytes));
		(void)append_test_text(first, df_cs("first"));
		(void)df_test_write_file(second, df_array_bytes(&source_bytes));
		(void)append_test_text(second, df_cs("second"));
		if (first_has_sidecar)
		{
			(void)write_test_text(first_xmp, df_cs("first metadata"));
		}
		(void)write_test_text(second_xmp, df_cs("second metadata"));
		if (block_reviewed)
		{
			(void)df_test_write_file(third, df_array_bytes(&source_bytes));
			(void)append_test_text(third, df_cs("unrelated"));
		}
		if (block_numbered == 1)
		{
			uint8_t n2_xmp_buf[DF_PATH_CAP];
			const dd_string n2_xmp = combine_file(root, df_cs("2 (2).xmp"), dd_slice_of(n2_xmp_buf, sizeof n2_xmp_buf));
			(void)write_test_text(n2_xmp, df_cs("unrelated sidecar"));
		}

		df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
		if (!DD_EXPECT(t, fx != NULL))
		{
			continue;
		}
		df_test_fixture_browse(fx, root);
		df_view_state_select_by_name(fx->state.item_index != NULL ? &fx->state : &fx->state, df_cs("1.jpg"), false);
		df_view_state_select_by_name(&fx->state, df_cs("2.jpg"), true);
		df_view_state_update_selection(&fx->state);
		df_expect_size_eq(t, 2, df_item_set_count(&fx->state.selected), "only the two source media are selected",
		                  __FILE__, __LINE__);
		const df_item* item2 = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("2.jpg"));
		df_expect_bool_eq(t, true, item2 != NULL && str_contains(df_item_sidecars(item2), df_cs("2.xmp")),
		                  "the unfinished row carries its automatic companion", __FILE__, __LINE__);

		df_settings* st = df_setting();
		const df_settings_rename saved = st->rename;
		(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template),
		                   df_cs("#"));
		(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("2"));
		st->rename.collision = DF_COLLISION_REPLACE;

		df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
		df_expect_bool_eq(t, true, df_view_rename_can_run(), "the reviewed chain can run", __FILE__, __LINE__);

		g_cancel_rename_ctx.first = first;
		g_cancel_rename_ctx.second = second;
		g_cancel_rename_ctx.root = root;
		g_cancel_rename_ctx.block_numbered = block_numbered;
		g_cancel_rename_ctx.state = &fx->state;
		df_view_rename_set_after_move_for_test(cancel_rename_after_move_hook);
		df_view_rename_run();
		df_view_rename_set_after_move_for_test(NULL);

		const dd_string recovered = !block_reviewed
		                                ? third
		                                : combine_file(root,
		                                               block_numbered != 0 ? df_cs("2 (3).jpg") : df_cs("2 (2).jpg"),
		                                               dd_slice_of(storage->rec_buf, sizeof storage->rec_buf));
		const dd_string recovered_xmp = replace_extension(recovered, df_cs(".xmp"),
		                                                  dd_slice_of(storage->rec_xmp_buf,
		                                                              sizeof storage->rec_xmp_buf));

		df_array expected_first, expected_second, actual;
		df_array_init(&expected_first, sizeof(uint8_t));
		df_array_init(&expected_second, sizeof(uint8_t));
		df_array_init(&actual, sizeof(uint8_t));
		(void)df_array_copy(&expected_first, &source_bytes);
		(void)df_array_append(&expected_first, dd_view_u8_make((const uint8_t*)"first", 5));
		(void)df_array_copy(&expected_second, &source_bytes);
		(void)df_array_append(&expected_second, dd_view_u8_make((const uint8_t*)"second", 6));

		(void)df_test_read_file(second, &actual);
		DD_EXPECT_BYTES(t, df_array_bytes(&expected_first), df_array_bytes(&actual));
		if (first_has_sidecar)
		{
			(void)df_test_read_file(second_xmp, &actual);
			df_expect_text_eq(t, df_cs("first metadata"), dd_string_make(actual.p, actual.count),
			                  "the completed media keeps its own metadata", __FILE__, __LINE__);
		}
		else
		{
			df_expect_bool_eq(t, false, path_exists(second_xmp),
			                  "an unparked companion must not stay beside the completed primary", __FILE__, __LINE__);
		}
		(void)df_test_read_file(recovered, &actual);
		DD_EXPECT_BYTES(t, df_array_bytes(&expected_second), df_array_bytes(&actual));
		(void)df_test_read_file(recovered_xmp, &actual);
		df_expect_text_eq(t, df_cs("second metadata"), dd_string_make(actual.p, actual.count),
		                  "its parked sidecar uses the same recovered basename", __FILE__, __LINE__);
		if (block_reviewed)
		{
			df_array expected_third;
			df_array_init(&expected_third, sizeof(uint8_t));
			(void)df_array_copy(&expected_third, &source_bytes);
			(void)df_array_append(&expected_third, dd_view_u8_make((const uint8_t*)"unrelated", 9));
			(void)df_test_read_file(third, &actual);
			DD_EXPECT_BYTES(t, df_array_bytes(&expected_third), df_array_bytes(&actual));
			df_array_free(&expected_third);
			df_expect_bool_eq(t, false, path_exists(third_xmp), "it acquires no recovered metadata", __FILE__,
			                  __LINE__);
		}
		if (block_numbered != 0)
		{
			uint8_t n2_buf[DF_PATH_CAP], n2_xmp_buf[DF_PATH_CAP];
			const dd_string n2 = combine_file(root, df_cs("2 (2).jpg"), dd_slice_of(n2_buf, sizeof n2_buf));
			const dd_string n2_xmp = combine_file(root, df_cs("2 (2).xmp"), dd_slice_of(n2_xmp_buf, sizeof n2_xmp_buf));
			(void)df_test_read_file(n2_xmp, &actual);
			df_expect_text_eq(t, df_cs("unrelated sidecar"), dd_string_make(actual.p, actual.count),
			                  "a numbered sidecar collision advances the whole group", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, path_exists(n2),
			                  "a partially recovered primary is rolled back before trying the next basename", __FILE__,
			                  __LINE__);
		}

		df_array_free(&expected_first);
		df_array_free(&expected_second);
		df_array_free(&actual);
		df_view_rename_ops.deactivate(&fx->state);
		st->rename = saved;
		df_test_fixture_destroy(fx);
	}
	df_array_free(&source_bytes);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The plan records each file's identity; this is the run holding itself to it.
static void should_refuse_a_rename_whose_source_changed_since_review(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP], source_buf[DF_PATH_CAP], renamed_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-identity-run"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("alpha.jpg"), dd_slice_of(source_buf, sizeof source_buf));
	const dd_string renamed = combine_file(root, df_cs("renamed.jpg"), dd_slice_of(renamed_buf, sizeof renamed_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), source);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("alpha.jpg"));
	df_expect_bool_eq(t, true, item != NULL, "the source is listed", __FILE__, __LINE__);
	if (item != NULL)
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
	}

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template),
	                   df_cs("renamed"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("1"));
	st->rename.collision = DF_COLLISION_BLOCK_RUN;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_view_rename_can_run(), "the rename can run", __FILE__, __LINE__);

	(void)write_test_text(source, df_cs("rewritten since the review"));
	df_view_rename_run();

	df_expect_bool_eq(t, true, path_exists(source), "the changed source keeps its name", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(renamed), "and nothing was renamed", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_tt(DF_T_SYNC_ANALYSIS_CHANGED), df_view_rename_ops.status(&fx->state),
	                   "the status names the stale review", __FILE__, __LINE__);

	df_view_rename_ops.deactivate(&fx->state);
	st->rename = saved;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static df_view_state* g_detach_close_state = NULL;

static void close_rename_during_detach_hook(void)
{
	if (g_detach_close_state != NULL)
	{
		df_view_rename_ops.deactivate(g_detach_close_state);
	}
}

// Releasing the displayed file's handles pumps messages, so a Close can be handled while Run is still
// setting out.
static void should_not_run_a_rename_closed_while_releasing_handles(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP], source_buf[DF_PATH_CAP], renamed_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-closed-during-detach"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("alpha.jpg"), dd_slice_of(source_buf, sizeof source_buf));
	const dd_string renamed = combine_file(root, df_cs("renamed.jpg"), dd_slice_of(renamed_buf, sizeof renamed_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), source);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("alpha.jpg"));
	df_expect_bool_eq(t, true, item != NULL, "the source is listed", __FILE__, __LINE__);
	if (item != NULL)
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
	}

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template),
	                   df_cs("renamed"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("1"));
	st->rename.collision = DF_COLLISION_BLOCK_RUN;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_view_rename_can_run(), "the rename can run", __FILE__, __LINE__);

	g_detach_close_state = &fx->state;
	df_set_during_detach_file_handles_for_test(close_rename_during_detach_hook);
	df_view_rename_run();
	df_set_during_detach_file_handles_for_test(NULL);
	g_detach_close_state = NULL;

	df_expect_bool_eq(t, true, path_exists(source), "the source keeps its name", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(renamed), "nothing is renamed once the view has closed", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_view_rename_ops.progress(&fx->state).shown, "and no run is left showing progress",
	                  __FILE__, __LINE__);

	st->rename = saved;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_keep_completed_run_results_on_source_refresh(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());

	const df_view_ops* ops[2] = {&df_view_rename_ops, &df_view_batch_ops};
	df_view_list* lists[2] = {
		df_view_rename_list_for_test(),
		df_batch_list_for_test(),
	};

	for (size_t i = 0; i < 2; ++i)
	{
		df_view_list* list = lists[i];
		if (!DD_EXPECT(t, list != NULL))
		{
			continue;
		}
		const df_view_operation_result res[1] = {{df_intern(df_cs("completed.jpg")), DF_ITEM_SUCCESS}};
		uint8_t sum_buf[DF_LINE_CAP];
		(void)df_view_list_show_results(list, (df_view_operation_result_view){res, 1},
		                                dd_slice_of(sum_buf, sizeof sum_buf));
		char status_buf[DF_LINE_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)status_buf, sizeof status_buf), ops[i]->status(&fx->state));

		ops[i]->refresh_from_source(&fx->state);
		df_expect_bool_eq(t, true, list->showing_results, "source changes retain completed results", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs(status_buf), ops[i]->status(&fx->state),
		                   "source changes preserve the completion summary", __FILE__, __LINE__);

		// F5 reaches the view as reload() and then the same invalidation a file notification raises.
		ops[i]->reload(&fx->state);
		ops[i]->refresh_from_source(&fx->state);
		df_expect_bool_eq(t, false, list->showing_results, "an explicit Refresh re-plans after a completed run",
		                  __FILE__, __LINE__);

		(void)df_view_list_show_results(list, (df_view_operation_result_view){res, 1},
		                                dd_slice_of(sum_buf, sizeof sum_buf));
		ops[i]->refresh_from_source(&fx->state);
		df_expect_bool_eq(t, true, list->showing_results, "a Refresh is honoured once, not remembered", __FILE__,
		                  __LINE__);

		ops[i]->refresh(&fx->state);
		df_expect_bool_eq(t, false, list->showing_results, "explicit refresh leaves results for a fresh review",
		                  __FILE__, __LINE__);
	}

	df_batch_reset();
	df_test_fixture_destroy(fx);
}

// Convert and Rename work their review out on a worker, off the progress a run reports.
static void should_say_while_a_review_is_still_being_worked_out(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_batch_set_mode(DF_BATCH_MODE_CONVERT);

	const df_view_ops* ops[2] = {&df_view_batch_ops, &df_view_rename_ops};
	for (size_t i = 0; i < 2; ++i)
	{
		ops[i]->activate(&fx->state, (ld_size){100, 100});
		df_expect_bool_eq(t, true, ops[i]->reviewing(&fx->state), "review is worked out once it is shown", __FILE__,
		                  __LINE__);

		drain_work_queue();
		df_expect_bool_eq(t, false, ops[i]->reviewing(&fx->state), "review has been worked out", __FILE__, __LINE__);

		ops[i]->refresh(&fx->state);
		df_expect_bool_eq(t, true, ops[i]->reviewing(&fx->state), "a change sets working out again", __FILE__,
		                  __LINE__);
		ops[i]->deactivate(&fx->state);
		df_expect_bool_eq(t, false, ops[i]->reviewing(&fx->state), "and one closed works out nothing", __FILE__,
		                  __LINE__);
		(void)df_async_drain(256);
	}

	df_batch_reset();
	df_test_fixture_destroy(fx);
}

// Every task view ends a run the same way: what it did, then why some rows did nothing.
static void should_conclude_a_run_with_what_it_did_and_why(dd_test* t)
{
	uint8_t out_buf[DF_LINE_CAP];
	dd_slice_u8 out = dd_slice_of(out_buf, sizeof out_buf);
	df_expect_text_ieq(t, df_cs("2 renamed"),
	                   df_view_list_conclude_run(df_cs("2 renamed"), df_string_empty(), df_cs("review"), out),
	                   "the counts alone", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("stale"),
	                   df_view_list_conclude_run(df_string_empty(), df_cs("stale"), df_cs("review"), out),
	                   "the reason alone", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2 renamed  stale"),
	                   df_view_list_conclude_run(df_cs("2 renamed"), df_cs("stale"), df_cs("review"), out),
	                   "a partial run states both", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("review"),
	                   df_view_list_conclude_run(df_string_empty(), df_string_empty(), df_cs("review"), out),
	                   "nothing to report keeps the review", __FILE__, __LINE__);
}

// Convert under Replace wrote over a colliding destination whatever had happened to it since the review.
static void should_not_convert_over_a_destination_changed_since_review(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t sources_buf[DF_PATH_CAP];
		uint8_t output_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t photo_buf[DF_PATH_CAP], dest_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("convert-replace-identity"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string sources = combine_file(root, df_cs("sources"),
	                                       dd_slice_of(storage->sources_buf, sizeof storage->sources_buf));
	const dd_string output = combine_file(root, df_cs("output"),
	                                      dd_slice_of(storage->output_buf, sizeof storage->output_buf));
	(void)sys_dir_create(sources, NULL);
	(void)sys_dir_create(output, NULL);

	const dd_string photo = combine_file(sources, df_cs("photo.jpg"), dd_slice_of(photo_buf, sizeof photo_buf));
	const dd_string destination = combine_file(output, df_cs("photo.jpg"), dd_slice_of(dest_buf, sizeof dest_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     photo);
	(void)write_test_text(destination, df_cs("reviewed"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, sources);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("photo.jpg"));
	df_expect_bool_eq(t, true, item != NULL, "the source is listed", __FILE__, __LINE__);
	if (item != NULL)
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
	}

	df_settings* st = df_setting();
	const df_settings_convert saved_convert = st->convert;
	char saved_folder[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)saved_folder, sizeof saved_folder), df_cs(st->write_folder));

	memset(&st->convert, 0, sizeof st->convert);
	st->convert.to_jpeg = true;
	st->convert.jpeg_quality = 90;
	st->convert.collision = DF_COLLISION_REPLACE;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->write_folder, sizeof st->write_folder), output);

	df_batch_set_mode(DF_BATCH_MODE_CONVERT);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_batch_can_run(), "a replacing convert can run", __FILE__, __LINE__);

	(void)write_test_text(destination, df_cs("edited since the review"));
	df_batch_run(&fx->state);

	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(destination, &actual);
	df_expect_text_eq(t, df_cs("edited since the review"), dd_string_make(actual.p, actual.count),
	                  "the edited destination is left alone", __FILE__, __LINE__);
	df_array_free(&actual);

	df_view_batch_ops.deactivate(&fx->state);
	df_batch_reset();
	st->convert = saved_convert;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->write_folder, sizeof st->write_folder), df_cs(saved_folder));
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Convert writes an AVIF as it writes the other formats: under its own extension, with the AVIF settings it shows.
static void should_convert_to_avif_with_its_settings(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t sources_buf[DF_PATH_CAP];
		uint8_t output_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t photo_buf[DF_PATH_CAP], dest_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("convert-avif"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string sources = combine_file(root, df_cs("sources"),
	                                       dd_slice_of(storage->sources_buf, sizeof storage->sources_buf));
	const dd_string output = combine_file(root, df_cs("output"),
	                                      dd_slice_of(storage->output_buf, sizeof storage->output_buf));
	(void)sys_dir_create(sources, NULL);
	(void)sys_dir_create(output, NULL);

	const dd_string photo = combine_file(sources, df_cs("photo.jpg"), dd_slice_of(photo_buf, sizeof photo_buf));
	const dd_string destination = combine_file(output, df_cs("photo.avif"), dd_slice_of(dest_buf, sizeof dest_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     photo);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, sources);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("photo.jpg"));
	df_expect_bool_eq(t, true, item != NULL, "the source is listed", __FILE__, __LINE__);
	if (item != NULL)
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
	}

	df_settings* st = df_setting();
	const df_settings_convert saved_convert = st->convert;
	char saved_folder[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)saved_folder, sizeof saved_folder), df_cs(st->write_folder));

	memset(&st->convert, 0, sizeof st->convert);
	st->convert.to_avif = true;
	st->convert.avif_quality = 75;
	st->convert.avif_lossless = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->write_folder, sizeof st->write_folder), output);

	df_batch_set_mode(DF_BATCH_MODE_CONVERT);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_batch_can_run(), "the convert can run", __FILE__, __LINE__);
	df_batch_run(&fx->state);

	df_expect_bool_eq(t, true, path_exists(destination), "written under .avif", __FILE__, __LINE__);

	df_files ff;
	df_files_init(&ff);
	df_file_scan_result converted = df_ff_scan_file(&ff, destination, df_string_empty());
	df_expect_bool_eq(t, true, converted.format == LF_IMAGE_FORMAT_HEIF, "as an AVIF", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, converted.picture.chroma == LF_CHROMA_FORMAT_RGB, "lossless, as the settings ask",
	                  __FILE__, __LINE__);
	df_file_scan_result_free(&converted);
	df_files_free(&ff);

	df_view_batch_ops.deactivate(&fx->state);
	df_batch_reset();
	st->convert = saved_convert;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->write_folder, sizeof st->write_folder), df_cs(saved_folder));
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Edit metadata and Adjust Date write each row through one runner.
static void should_write_metadata_and_dates_in_a_batch(dd_test* t)
{
	struct
	{
		char saved_caption[DF_MESSAGE_TEXT_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP], photo_buf[DF_PATH_CAP], src_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("batch-updates"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string photo = combine_file(root, df_cs("photo.jpg"), dd_slice_of(photo_buf, sizeof photo_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), photo);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("photo.jpg"));
	if (!df_expect_bool_eq(t, true, item != NULL, "the photo is listed", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state_select_item(&fx->state, item->key, false, false, false);
	df_view_state_update_selection(&fx->state);

	df_settings* st = df_setting();
	const bool saved_set_caption = st->set_caption;
	(void)df_text_copy(dd_slice_of((uint8_t*)storage->saved_caption, sizeof storage->saved_caption),
	                   df_cs(st->caption));
	const dd_string caption = df_cs("A walk by the sea");

	df_batch_set_mode(DF_BATCH_MODE_METADATA);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});
	(void)df_text_copy(dd_slice_of((uint8_t*)st->caption, sizeof st->caption), caption);
	st->set_caption = true;
	df_view_batch_ops.refresh(&fx->state);
	df_expect_bool_eq(t, true, df_batch_can_run(), "a caption can be written", __FILE__, __LINE__);
	df_batch_run(&fx->state);
	const df_item_metadata md1 = df_extract_properties(photo, DF_TEST_META_ALL);
	df_expect_text_ieq(t, caption, df_interned_text(md1.description), "the caption is written", __FILE__, __LINE__);
	if (fx->state.session_change_count > 0)
	{
		df_expect_text_ieq(t, df_tt(DF_T_COMMAND_EDIT_METADATA), df_cs(fx->state.session_changes[0].what),
		                   "as a change", __FILE__, __LINE__);
	}
	df_view_batch_ops.deactivate(&fx->state);

	st->set_caption = false;
	const txt_day moved_day = {1985, 7, 14, 10, 30, 0};
	const int64_t moved_to = (int64_t)txt_date_from_day(moved_day).intervals;
	df_batch_set_mode(DF_BATCH_MODE_ADJUST_DATE);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});
	df_batch_new_start_for_tests(moved_to);
	df_view_batch_ops.refresh(&fx->state);
	df_expect_bool_eq(t, true, df_batch_can_run(), "the date can be moved", __FILE__, __LINE__);
	df_batch_run(&fx->state);
	const df_item_metadata md2 = df_extract_properties(photo, DF_TEST_META_ALL);
	df_expect_date_eq(t, moved_to, df_item_metadata_created(&md2), "the date is moved", __FILE__, __LINE__);
	if (fx->state.session_change_count > 0)
	{
		df_expect_text_ieq(t, df_tt(DF_T_COMMAND_ADJUST_DATE), df_cs(fx->state.session_changes[0].what),
		                   "as another change", __FILE__, __LINE__);
		if (fx->state.session_changes[0].paths.count == 1)
		{
			const dd_string p0 = *(const dd_string*)df_array_at(&fx->state.session_changes[0].paths, 0);
			df_expect_bool_eq(t, true, path_equal(p0, photo), "of the photo", __FILE__, __LINE__);
		}
	}
	df_view_batch_ops.deactivate(&fx->state);

	df_batch_reset();
	st->set_caption = saved_set_caption;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->caption, sizeof st->caption), df_cs(storage->saved_caption));
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A batch run dropped before it starts still lets its files go and leaves processing, writing nothing.
static void should_give_files_back_when_a_batch_run_is_dropped(dd_test* t)
{
	struct
	{
		char saved_caption[DF_MESSAGE_TEXT_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP], photo_buf[DF_PATH_CAP], src_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("batch-dropped"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string photo = combine_file(root, df_cs("photo.jpg"), dd_slice_of(photo_buf, sizeof photo_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), photo);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("photo.jpg"));
	if (!df_expect_bool_eq(t, true, item != NULL, "the photo is listed", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state_select_item(&fx->state, item->key, false, false, false);
	df_view_state_update_selection(&fx->state);

	df_settings* st = df_setting();
	const bool saved_set_caption = st->set_caption;
	(void)df_text_copy(dd_slice_of((uint8_t*)storage->saved_caption, sizeof storage->saved_caption),
	                   df_cs(st->caption));

	df_batch_set_mode(DF_BATCH_MODE_METADATA);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});
	(void)df_text_copy(dd_slice_of((uint8_t*)st->caption, sizeof st->caption), df_cs("Never written"));
	st->set_caption = true;
	df_view_batch_ops.refresh(&fx->state);
	df_expect_bool_eq(t, true, df_batch_can_run(), "a caption can be written", __FILE__, __LINE__);

	const df_view_list* list = df_batch_list_for_test();
	const uint32_t detached = df_file_handles_detached_read();
	const size_t changes = fx->state.session_change_count;
	df_async_defer_queue_for_tests(DF_QUEUE_WORK, true);
	df_batch_run(&fx->state);
	df_expect_bool_eq(t, true, list->processing_active, "the run waits to start", __FILE__, __LINE__);
	df_expect_u32_eq(t, detached + 1u, df_file_handles_detached_read(), "with the files let go", __FILE__, __LINE__);

	df_async_set_mode(DF_ASYNC_INLINE); /* drops the waiting run, releasing it */
	df_async_defer_queue_for_tests(DF_QUEUE_WORK, false);
	(void)df_async_drain(1024);
	df_expect_u32_eq(t, detached, df_file_handles_detached_read(), "the dropped run gives the files back", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 0, fx->state.file_handle_detach_count, "the display holds no detach", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, list->processing_active, "the list leaves processing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, list->status[0] == 0, "and drops its Processing status", __FILE__, __LINE__);
	df_expect_size_eq(t, changes, fx->state.session_change_count, "no change is recorded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_batch_can_run(), "so the run can be tried again", __FILE__, __LINE__);

	df_view_batch_ops.deactivate(&fx->state);
	df_batch_reset();
	st->set_caption = saved_set_caption;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->caption, sizeof st->caption), df_cs(storage->saved_caption));
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// docs/product.md#metadata-editing-and-files: Edit metadata opens each field holding what the selected items hold.
static void apply_metadata_seed(df_files* ff, dd_string path, const df_metadata_edits* edits)
{
	const df_file_encode_params params = {0};
	df_file_update_result result = df_files_update(ff, path, df_string_empty(), edits, NULL, &params, false,
	                                               df_string_empty(), df_string_empty(), NULL, NULL);
	df_file_update_result_free(&result);
}

static void should_open_edit_metadata_with_what_the_selection_holds(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_batch_metadata_fields_shown shown;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("batch-metadata-seed"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string first = combine_file(root, df_cs("first.jpg"),
	                                     dd_slice_of(storage->first_buf, sizeof storage->first_buf));
	const dd_string second = combine_file(root, df_cs("second.jpg"),
	                                      dd_slice_of(storage->second_buf, sizeof storage->second_buf));
	const dd_string src_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));

	{
		df_files ff;
		df_files_init(&ff);
		memset(&storage->edits, 0, sizeof storage->edits);
		storage->edits.has_comment = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)storage->edits.comment, sizeof storage->edits.comment),
		                   df_cs("Seen in 2022"));
		storage->edits.has_title = true;
		const dd_string paths[] = {first, second};
		const char* titles[] = {"Interstellar", "Gravity"};
		for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
		{
			(void)df_text_copy(dd_slice_of((uint8_t*)storage->edits.title, sizeof storage->edits.title),
			                   df_cs(titles[i]));
			(void)copy_test_file(src_jpg, paths[i]);
			apply_metadata_seed(&ff, paths[i], &storage->edits);
		}
		df_files_free(&ff);
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	(void)df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
	                                df_test_cancel_gen, false);
	df_view_state_update_item_groups(&fx->state);
	df_view_state_select_by_name(&fx->state, df_cs("first.jpg"), false);
	df_view_state_update_selection(&fx->state);

	df_settings* st = df_setting();
	const bool saved_set_title = st->set_title;
	st->set_title = true;

	df_batch_set_mode(DF_BATCH_MODE_METADATA);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});

	storage->shown = df_batch_metadata_fields_for_tests();
	df_expect_text_ieq(t, df_cs("Interstellar"), df_cs(storage->shown.title), "a single item's title opens in Title",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Seen in 2022"), df_cs(storage->shown.comment), "and its comment in Comment", __FILE__,
	                   __LINE__);
	df_expect_bool_eq(t, false, storage->shown.title_mixed, "as the selection's own", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, st->set_title, "with no field ticked", __FILE__, __LINE__);

	df_view_state_select_by_name(&fx->state, df_cs("second.jpg"), true);
	df_view_state_update_selection(&fx->state);
	df_view_batch_ops.refresh(&fx->state);
	storage->shown = df_batch_metadata_fields_for_tests();
	df_expect_text_ieq(t, df_cs(""), df_cs(storage->shown.title), "two titles leave Title empty", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->shown.title_mixed, "saying the selected items differ", __FILE__, __LINE__);
	const ui_view* batch = df_view_batch_ops.view();
	bool title_cue = false;
	for (uint32_t i = 1; i < batch->count; ++i)
	{
		if (batch->def[i - 1].label == DF_T_PROP_NAME_TITLE && batch->def[i].kind == UI_EDIT)
			title_cue = batch->def[i].label == DF_T_METADATA_ITEMS_DIFFER;
	}
	DD_EXPECT(t, title_cue && !st->set_title);
	df_expect_text_ieq(t, df_cs("Seen in 2022"), df_cs(storage->shown.comment), "while a comment both hold stays",
	                   __FILE__, __LINE__);

	df_batch_type_title_for_tests(&fx->state, df_cs("Space films"));
	df_expect_bool_eq(t, true, st->set_title, "typing into Title ticks it", __FILE__, __LINE__);
	df_batch_type_title_for_tests(&fx->state, df_cs(""));
	df_expect_bool_eq(t, false, st->set_title,
	                  "and typing back what it opened with clears it, leaving each title as it is", __FILE__, __LINE__);

	df_batch_type_title_for_tests(&fx->state, df_cs("Space films"));
	df_view_state_select_by_name(&fx->state, df_cs("second.jpg"), true);
	df_view_state_update_selection(&fx->state);
	df_view_batch_ops.refresh(&fx->state);
	storage->shown = df_batch_metadata_fields_for_tests();
	df_expect_text_ieq(t, df_cs("Space films"), df_cs(storage->shown.title),
	                   "a title typed in stays as the selection changes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, st->set_title, "ticked", __FILE__, __LINE__);

	df_view_batch_ops.deactivate(&fx->state);
	df_view_batch_ops.activate(&fx->state, (ld_size){100, 100});
	storage->shown = df_batch_metadata_fields_for_tests();
	df_expect_text_ieq(t, df_cs("Interstellar"), df_cs(storage->shown.title), "opening again fills Title afresh",
	                   __FILE__, __LINE__);
	df_expect_bool_eq(t, false, st->set_title, "unticked", __FILE__, __LINE__);

	st->set_title = true;
	df_view_batch_ops.refresh(&fx->state);
	df_expect_bool_eq(t, true, df_batch_can_run(), "Title can be run as it opened", __FILE__, __LINE__);
	df_batch_run(&fx->state);
	const df_item_metadata md = df_extract_properties(first, DF_TEST_META_ALL);
	df_expect_text_ieq(t, df_cs("Interstellar"), df_interned_text(md.title), "and leaves the title as it was", __FILE__,
	                   __LINE__);

	df_view_batch_ops.deactivate(&fx->state);
	df_batch_reset();
	st->set_title = saved_set_title;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string g_publish_hook_target = {NULL, 0};
static const char* g_publish_hook_text = NULL;
static sys_file g_publish_locked_file;
static bool g_publish_has_locked_file = false;

static void before_publish_write_hook(dd_string path)
{
	if (path_equal(path, g_publish_hook_target) && g_publish_hook_text != NULL)
	{
		(void)write_test_text(g_publish_hook_target, df_cs(g_publish_hook_text));
	}
}

static void before_publish_lock_hook(dd_string path)
{
	if (path_equal(path, g_publish_hook_target))
	{
		const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
		if (sys_file_open(g_publish_hook_target, mode, &g_publish_locked_file, NULL) == DD_OK)
		{
			g_publish_has_locked_file = true;
		}
	}
}

static void should_refuse_convert_destination_claimed_during_staged_publication(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t source_buf[DF_PATH_CAP];
		uint8_t dest_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("convert-publish-claimed"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("photo.jpg"),
	                                      dd_slice_of(storage->source_buf, sizeof storage->source_buf));
	const dd_string destination = combine_file(root, df_cs("converted.jpg"),
	                                           dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     source);

	g_publish_hook_target = destination;
	g_publish_hook_text = "claimed during publication";
	df_files_set_before_update_publish_for_test(before_publish_write_hook);

	df_files ff;
	df_files_init(&ff);
	df_file_encode_params params;
	memset(&params, 0, sizeof params);
	params.jpeg_save_quality = 90;
	df_image_edits edits;
	memset(&edits, 0, sizeof edits);
	df_file_update_publish publish;
	memset(&publish, 0, sizeof publish);
	publish.fail_if_exists = true;

	df_file_update_result result = df_files_update(&ff, source, destination, NULL, &edits, &params, false,
	                                               df_string_empty(), df_string_empty(), NULL, &publish);
	df_files_set_before_update_publish_for_test(NULL);

	df_expect_bool_eq(t, false, df_file_op_result_success(&result.op),
	                  "the final publication refuses a claimed destination", __FILE__, __LINE__);
	df_file_update_result_free(&result);
	df_files_free(&ff);

	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(destination, &actual);
	df_expect_text_eq(t, df_cs("claimed during publication"), dd_string_make(actual.p, actual.count),
	                  "the claimed file survives", __FILE__, __LINE__);
	df_array_free(&actual);
	df_expect_bool_eq(t, true, path_exists(source), "the source survives the refused convert", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_refuse_convert_replacement_changed_during_staged_publication(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t source_buf[DF_PATH_CAP];
		uint8_t dest_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("convert-publish-replace-changed"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("photo.jpg"),
	                                      dd_slice_of(storage->source_buf, sizeof storage->source_buf));
	const dd_string destination = combine_file(root, df_cs("converted.jpg"),
	                                           dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     source);
	(void)write_test_text(destination, df_cs("reviewed destination"));
	sys_file_info reviewed = {0};
	(void)sys_path_info(destination, &reviewed, NULL);

	g_publish_hook_target = destination;
	g_publish_hook_text = "changed during publication";
	df_files_set_before_update_publish_for_test(before_publish_write_hook);

	df_files ff;
	df_files_init(&ff);
	df_file_encode_params params;
	memset(&params, 0, sizeof params);
	params.jpeg_save_quality = 90;
	df_image_edits edits;
	memset(&edits, 0, sizeof edits);
	df_file_update_publish publish;
	memset(&publish, 0, sizeof publish);
	publish.require_unchanged_destination = true;
	publish.destination_attributes = reviewed;

	df_file_update_result result = df_files_update(&ff, source, destination, NULL, &edits, &params, false,
	                                               df_string_empty(), df_string_empty(), NULL, &publish);
	df_files_set_before_update_publish_for_test(NULL);

	df_expect_bool_eq(t, false, df_file_op_result_success(&result.op),
	                  "the final publication refuses a changed reviewed replacement", __FILE__, __LINE__);
	df_file_update_result_free(&result);
	df_files_free(&ff);

	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(destination, &actual);
	df_expect_text_eq(t, df_cs("changed during publication"), dd_string_make(actual.p, actual.count),
	                  "the changed destination survives", __FILE__, __LINE__);
	df_array_free(&actual);
	df_expect_bool_eq(t, true, path_exists(source), "the source survives the refused replacement", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_refuse_convert_replacement_locked_during_staged_publication(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t source_buf[DF_PATH_CAP];
		uint8_t dest_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (!is_windows_platform())
	{
		dd_test_skip(t, "Windows only");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("convert-publish-replace-locked"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("photo.jpg"),
	                                      dd_slice_of(storage->source_buf, sizeof storage->source_buf));
	const dd_string destination = combine_file(root, df_cs("converted.jpg"),
	                                           dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     source);
	(void)write_test_text(destination, df_cs("reviewed destination"));
	sys_file_info reviewed = {0};
	(void)sys_path_info(destination, &reviewed, NULL);

	g_publish_hook_target = destination;
	g_publish_has_locked_file = false;
	df_files_set_before_update_publish_for_test(before_publish_lock_hook);

	df_files ff;
	df_files_init(&ff);
	df_file_encode_params params;
	memset(&params, 0, sizeof params);
	params.jpeg_save_quality = 90;
	df_image_edits edits;
	memset(&edits, 0, sizeof edits);
	df_file_update_publish publish;
	memset(&publish, 0, sizeof publish);
	publish.require_unchanged_destination = true;
	publish.destination_attributes = reviewed;

	df_file_update_result result = df_files_update(&ff, source, destination, NULL, &edits, &params, false,
	                                               df_string_empty(), df_string_empty(), NULL, &publish);
	df_files_set_before_update_publish_for_test(NULL);
	if (g_publish_has_locked_file)
	{
		sys_file_close(&g_publish_locked_file);
		g_publish_has_locked_file = false;
	}

	df_expect_bool_eq(t, false, df_file_op_result_success(&result.op),
	                  "the platform replace refuses a locked reviewed replacement", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, result.op.error_message[0] != '\0', "the refusal is actionable", __FILE__, __LINE__);
	df_file_update_result_free(&result);
	df_files_free(&ff);

	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(destination, &actual);
	df_expect_text_eq(t, df_cs("reviewed destination"), dd_string_make(actual.p, actual.count),
	                  "the locked destination survives", __FILE__, __LINE__);
	df_array_free(&actual);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_restore_a_replaced_sidecar_when_the_rename_fails(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t a_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (!is_windows_platform())
	{
		dd_test_skip(t, "Windows only");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	uint8_t a_xmp_buf[DF_PATH_CAP], b_buf[DF_PATH_CAP], b_xmp_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-replace-rollback"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("a.jpg"), dd_slice_of(storage->a_buf, sizeof storage->a_buf));
	const dd_string source_sidecar = combine_file(root, df_cs("a.xmp"), dd_slice_of(a_xmp_buf, sizeof a_xmp_buf));
	const dd_string destination = combine_file(root, df_cs("b.jpg"), dd_slice_of(b_buf, sizeof b_buf));
	const dd_string destination_sidecar = combine_file(root, df_cs("b.xmp"), dd_slice_of(b_xmp_buf, sizeof b_xmp_buf));

	const dd_string test_jpg = test_file_path(df_cs("Test.jpg"),
	                                          dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	(void)copy_test_file(test_jpg, source);
	(void)write_test_text(source_sidecar, df_cs("source sidecar"));
	(void)copy_test_file(test_jpg, destination);
	(void)write_test_text(destination_sidecar, df_cs("destination sidecar"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("a.jpg"));
	df_expect_bool_eq(t, true, item != NULL, "the source is listed", __FILE__, __LINE__);
	if (item != NULL)
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
	}
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "only the source is selected", __FILE__, __LINE__);

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template), df_cs("b"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("1"));
	st->rename.collision = DF_COLLISION_REPLACE;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_view_rename_can_run(), "a replacing rename can run", __FILE__, __LINE__);

	sys_file locked;
	const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
	const bool lock_ok = sys_file_open(destination, mode, &locked, NULL) == DD_OK;
	df_expect_bool_eq(t, true, lock_ok, "the destination is held open", __FILE__, __LINE__);

	df_view_rename_run();
	if (lock_ok)
	{
		sys_file_close(&locked);
	}

	df_expect_bool_eq(t, true, path_exists(source), "the primary is left at its source", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(source_sidecar), "and so is the sidecar that had already moved", __FILE__,
	                  __LINE__);
	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(source_sidecar, &actual);
	df_expect_text_eq(t, df_cs("source sidecar"), dd_string_make(actual.p, actual.count),
	                  "the recovered source sidecar keeps its own bytes", __FILE__, __LINE__);
	df_array_free(&actual);

	df_view_rename_ops.deactivate(&fx->state);
	st->rename = saved;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string g_survivor_src_sidecar = {NULL, 0};
static dd_string g_survivor_dst_sidecar = {NULL, 0};

static void sidecar_survivor_after_move_hook(dd_string from, dd_string to)
{
	if (path_equal(from, g_survivor_src_sidecar) && path_equal(to, g_survivor_dst_sidecar))
	{
		(void)write_test_text(g_survivor_src_sidecar, df_cs("rollback blocker"));
	}
}

static void should_report_batch_rename_sidecar_rollback_survivor(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t a_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (!is_windows_platform())
	{
		dd_test_skip(t, "Windows only");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	uint8_t a_xmp_buf[DF_PATH_CAP], b_buf[DF_PATH_CAP], b_xmp_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-sidecar-rollback-survivor"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_file(root, df_cs("a.jpg"), dd_slice_of(storage->a_buf, sizeof storage->a_buf));
	const dd_string source_sidecar = combine_file(root, df_cs("a.xmp"), dd_slice_of(a_xmp_buf, sizeof a_xmp_buf));
	const dd_string destination = combine_file(root, df_cs("b.jpg"), dd_slice_of(b_buf, sizeof b_buf));
	const dd_string destination_sidecar = combine_file(root, df_cs("b.xmp"), dd_slice_of(b_xmp_buf, sizeof b_xmp_buf));
	const dd_string test_jpg = test_file_path(df_cs("Test.jpg"),
	                                          dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	(void)copy_test_file(test_jpg, source);
	(void)write_test_text(source_sidecar, df_cs("source sidecar"));
	(void)copy_test_file(test_jpg, destination);
	(void)write_test_text(destination_sidecar, df_cs("destination sidecar"));

	g_survivor_src_sidecar = source_sidecar;
	g_survivor_dst_sidecar = destination_sidecar;
	df_view_rename_set_after_move_for_test(sidecar_survivor_after_move_hook);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_view_rename_set_after_move_for_test(NULL);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("a.jpg"));
	df_expect_bool_eq(t, true, item != NULL, "the source is listed", __FILE__, __LINE__);
	if (item != NULL)
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
	}

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template), df_cs("b"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("1"));
	st->rename.collision = DF_COLLISION_REPLACE;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	sys_file locked;
	const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
	const bool lock_ok = sys_file_open(destination, mode, &locked, NULL) == DD_OK;
	df_expect_bool_eq(t, true, lock_ok, "the destination is held open", __FILE__, __LINE__);
	df_view_rename_run();
	if (lock_ok)
	{
		sys_file_close(&locked);
	}
	df_view_rename_set_after_move_for_test(NULL);

	df_expect_bool_eq(t, true, path_exists(destination_sidecar), "the moved sidecar remains at its surviving path",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(df_view_rename_ops.status(&fx->state), destination_sidecar),
	                  "the status names the sidecar survivor", __FILE__, __LINE__);

	df_view_rename_ops.deactivate(&fx->state);
	st->rename = saved;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string g_case_recovery_source = {NULL, 0};
static char g_case_recovery_surviving[DF_PATH_CAP];
static const char* g_case_recovery_blocker = NULL;

static void case_recovery_after_move_hook(dd_string from, dd_string to)
{
	if (path_equal(from, g_case_recovery_source) && !path_equal(to, g_case_recovery_source))
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)g_case_recovery_surviving, sizeof g_case_recovery_surviving), to);
		(void)write_test_text(g_case_recovery_source, df_cs(g_case_recovery_blocker));
	}
}

static void should_report_batch_rename_case_only_recovery_failure(dd_test* t)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "Windows only");
		return;
	}
	uint8_t root_buf[DF_PATH_CAP], src_buf[DF_PATH_CAP], source_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-case-recovery-fail"),
	                                                 dd_slice_of(root_buf, sizeof root_buf));
	const dd_string source = combine_file(root, df_cs("photo.jpg"), dd_slice_of(source_buf, sizeof source_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf)), source);

	g_case_recovery_source = source;
	g_case_recovery_surviving[0] = '\0';
	g_case_recovery_blocker = "rollback blocker";
	df_view_rename_set_after_move_for_test(case_recovery_after_move_hook);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_view_rename_set_after_move_for_test(NULL);
		return;
	}
	df_test_fixture_browse(fx, root);
	df_view_state_select_all(&fx->state);
	df_view_state_update_selection(&fx->state);

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template),
	                   df_cs("PHOTO"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("1"));
	st->rename.collision = DF_COLLISION_BLOCK_RUN;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_view_rename_can_run(), "a case-only rename can run", __FILE__, __LINE__);
	df_view_rename_run();
	df_view_rename_set_after_move_for_test(NULL);

	const dd_string surviving = df_cs(g_case_recovery_surviving);
	df_expect_bool_eq(t, true, path_exists(surviving), "the temporary surviving path is kept", __FILE__, __LINE__);
	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(source, &actual);
	df_expect_text_eq(t, df_cs("rollback blocker"), dd_string_make(actual.p, actual.count),
	                  "the blocker remains at the reviewed path", __FILE__, __LINE__);
	df_array_free(&actual);
	df_expect_bool_eq(t, true, str_contains(df_view_rename_ops.status(&fx->state), surviving),
	                  "the status names the surviving path", __FILE__, __LINE__);

	df_view_rename_ops.deactivate(&fx->state);
	st->rename = saved;
	df_test_fixture_destroy(fx);
}

static void should_report_singleton_rename_case_only_rollback_failure(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (!is_windows_platform())
	{
		dd_test_skip(t, "Windows only");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	uint8_t source_buf[DF_PATH_CAP];
	const dd_string source = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(source_buf, sizeof source_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     source);

	df_item item;
	load_item(&fx->index, source, false, &item);

	const dd_string orig_stem = df_path_stem(source);
	uint8_t upper_buf[DF_NAME_CAP];
	size_t upper_len = 0;
	(void)txt_upper_string(orig_stem, dd_slice_of(upper_buf, sizeof upper_buf), &upper_len);
	dd_string new_stem = dd_string_make(upper_buf, upper_len);
	if (dd_string_eq(new_stem, orig_stem))
	{
		(void)txt_lower_string(orig_stem, dd_slice_of(upper_buf, sizeof upper_buf), &upper_len);
		new_stem = dd_string_make(upper_buf, upper_len);
	}

	g_case_recovery_source = source;
	g_case_recovery_surviving[0] = '\0';
	g_case_recovery_blocker = "singleton rollback blocker";
	df_view_rename_set_after_move_for_test(case_recovery_after_move_hook);
	const df_file_op_result result = df_item_rename(&item, &fx->index, new_stem);
	df_view_rename_set_after_move_for_test(NULL);

	const dd_string surviving = df_cs(g_case_recovery_surviving);
	df_expect_bool_eq(t, true, df_file_op_result_failed(&result), "the blocked rollback reports failure", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, path_exists(surviving), "the temporary surviving path is kept", __FILE__, __LINE__);
	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(source, &actual);
	df_expect_text_eq(t, df_cs("singleton rollback blocker"), dd_string_make(actual.p, actual.count),
	                  "the blocker remains at the reviewed path", __FILE__, __LINE__);
	df_array_free(&actual);
	df_expect_bool_eq(t, true, str_contains(df_cs(result.error_message), surviving),
	                  "the error names the surviving path", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string g_multi_dop_src = {NULL, 0};
static dd_string g_multi_dop_dst = {NULL, 0};
static dd_string g_multi_on1_src = {NULL, 0};
static dd_string g_multi_on1_dst = {NULL, 0};
static char g_multi_reports[8][DF_LINE_CAP];
static size_t g_multi_report_count = 0;

static void multi_sidecar_after_move_hook(dd_string from, dd_string to)
{
	if (path_equal(from, g_multi_dop_src) && path_equal(to, g_multi_dop_dst))
	{
		(void)write_test_text(g_multi_dop_src, df_cs("dop rollback blocker"));
	}
	if (path_equal(from, g_multi_on1_src) && path_equal(to, g_multi_on1_dst))
	{
		(void)write_test_text(g_multi_on1_src, df_cs("on1 rollback blocker"));
	}
}

static void multi_sidecar_recovery_report(dd_string message)
{
	if (g_multi_report_count < 8)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)g_multi_reports[g_multi_report_count],
		                               sizeof g_multi_reports[g_multi_report_count]),
		                   message);
		g_multi_report_count += 1;
	}
}

static void should_continue_singleton_rename_sidecar_rollbacks_after_failure(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t prim_buf[DF_PATH_CAP];
		uint8_t parent_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t dop_buf[DF_PATH_CAP];
		uint8_t on1_buf[DF_PATH_CAP];
		uint8_t tp_buf[DF_PATH_CAP];
		uint8_t tx_buf[DF_PATH_CAP];
		uint8_t td_buf[DF_PATH_CAP];
		uint8_t to_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const dd_string primary = df_test_temps_next_path(df_cs(".jpg"),
	                                                  dd_slice_of(storage->prim_buf, sizeof storage->prim_buf));
	const dd_string sidecar_xmp = replace_extension(primary, df_cs(".xmp"),
	                                                dd_slice_of(storage->xmp_buf, sizeof storage->xmp_buf));
	const dd_string sidecar_dop = replace_extension(primary, df_cs(".dop"),
	                                                dd_slice_of(storage->dop_buf, sizeof storage->dop_buf));
	const dd_string sidecar_on1 = replace_extension(primary, df_cs(".on1"),
	                                                dd_slice_of(storage->on1_buf, sizeof storage->on1_buf));
	const dd_string orig_stem = df_path_stem(primary);
	const dd_string folder = parent_folder(primary, dd_slice_of(storage->parent_buf, sizeof storage->parent_buf));

	char target_base[DF_NAME_CAP];
	char name_p[DF_NAME_CAP + sizeof ".jpg" - 1], name_x[DF_NAME_CAP + sizeof ".xmp" - 1];
	char name_d[DF_NAME_CAP + sizeof ".dop" - 1], name_o[DF_NAME_CAP + sizeof ".on1" - 1];
	(void)snprintf(target_base, sizeof target_base, "%.*s-renamed", (int)orig_stem.len, (const char*)orig_stem.p);
	(void)snprintf(name_p, sizeof name_p, "%s.jpg", target_base);
	(void)snprintf(name_x, sizeof name_x, "%s.xmp", target_base);
	(void)snprintf(name_d, sizeof name_d, "%s.dop", target_base);
	(void)snprintf(name_o, sizeof name_o, "%s.on1", target_base);
	const dd_string target_primary = combine_file(folder, df_cs(name_p),
	                                              dd_slice_of(storage->tp_buf, sizeof storage->tp_buf));
	const dd_string target_xmp = combine_file(folder, df_cs(name_x),
	                                          dd_slice_of(storage->tx_buf, sizeof storage->tx_buf));
	const dd_string target_dop = combine_file(folder, df_cs(name_d),
	                                          dd_slice_of(storage->td_buf, sizeof storage->td_buf));
	const dd_string target_on1 = combine_file(folder, df_cs(name_o),
	                                          dd_slice_of(storage->to_buf, sizeof storage->to_buf));

	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     primary);
	(void)write_test_text(sidecar_xmp, df_cs("xmp"));
	(void)write_test_text(sidecar_dop, df_cs("dop"));
	(void)write_test_text(sidecar_on1, df_cs("on1"));
	(void)write_test_text(target_primary, df_cs("blocked primary"));

	g_multi_dop_src = sidecar_dop;
	g_multi_dop_dst = target_dop;
	g_multi_on1_src = sidecar_on1;
	g_multi_on1_dst = target_on1;
	g_multi_report_count = 0;
	df_view_rename_set_after_move_for_test(multi_sidecar_after_move_hook);
	df_set_rename_recovery_report_for_test(multi_sidecar_recovery_report);

	df_index_folder* folder_blk = df_index_folder_make(1, 0);
	if (!DD_EXPECT(t, folder_blk != NULL))
	{
		df_view_rename_set_after_move_for_test(NULL);
		df_set_rename_recovery_report_for_test(NULL);
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	folder_blk->path = df_intern(folder);
	folder_blk->name = df_intern(sys_path_file_name(folder));
	df_index_file* f0 = df_index_folder_files_to_fill(folder_blk);
	memset(f0, 0, sizeof *f0);
	f0->name = df_interned_of(sys_path_file_name(primary));
	f0->ft = df_files_file_type_from_name(primary);
	f0->has_metadata = true;
	f0->metadata = df_item_metadata_empty();
	char sc_list[DF_LINE_CAP];
	(void)snprintf(sc_list, sizeof sc_list, "%.*s %.*s %.*s", (int)sys_path_file_name(sidecar_xmp).len,
	               (const char*)sys_path_file_name(sidecar_xmp).p, (int)sys_path_file_name(sidecar_dop).len,
	               (const char*)sys_path_file_name(sidecar_dop).p, (int)sys_path_file_name(sidecar_on1).len,
	               (const char*)sys_path_file_name(sidecar_on1).p);
	f0->metadata.sidecars = df_interned_of(df_cs(sc_list));
	f0->metadata.xmp = df_interned_of(sys_path_file_name(sidecar_xmp));

	df_item item;
	df_item_init_file(&item, folder_blk, f0);

	const df_file_op_result result = df_item_rename(&item, &fx->index, df_cs(target_base));
	df_view_rename_set_after_move_for_test(NULL);
	df_set_rename_recovery_report_for_test(NULL);
	df_index_folder_release(folder_blk);

	df_expect_bool_eq(t, true, df_file_op_result_failed(&result), "the rename reports the rollback failure", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, str_contains(df_cs(result.error_message), target_on1),
	                  "the error names the first survivor", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(target_dop), "the second failed rollback sidecar remains recoverable",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(target_on1), "the first failed rollback sidecar remains recoverable",
	                  __FILE__, __LINE__);

	bool logged_dop = false;
	bool logged_on1 = false;
	for (size_t i = 0; i < g_multi_report_count; ++i)
	{
		if (str_contains(df_cs(g_multi_reports[i]), target_dop))
		{
			logged_dop = true;
		}
		if (str_contains(df_cs(g_multi_reports[i]), target_on1))
		{
			logged_on1 = true;
		}
	}
	df_expect_bool_eq(t, true, logged_dop, "the second survivor is logged", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, logged_on1, "the first survivor is logged", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(target_xmp),
	                  "the successfully rolled-back sidecar leaves no destination copy", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(target_dop), "the failed rollback sidecar remains recoverable", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A case-only rename frees nothing, so the run must not park the file it is renaming within.
static void should_run_a_case_only_rename(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-run-case"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string photo = combine_file(root, df_cs("photo.jpg"),
	                                     dd_slice_of(storage->photo_buf, sizeof storage->photo_buf));
	(void)copy_test_file(test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                     photo);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	df_view_state_select_all(&fx->state);
	df_view_state_update_selection(&fx->state);

	df_settings* st = df_setting();
	const df_settings_rename saved = st->rename;
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.name_template, sizeof st->rename.name_template),
	                   df_cs("PHOTO"));
	(void)df_text_copy(dd_slice_of((uint8_t*)st->rename.start_seq, sizeof st->rename.start_seq), df_cs("1"));
	st->rename.collision = DF_COLLISION_BLOCK_RUN;

	df_view_rename_ops.activate(&fx->state, (ld_size){100, 100});
	df_expect_bool_eq(t, true, df_view_rename_can_run(), "a case-only rename can run", __FILE__, __LINE__);
	df_view_rename_run();

	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	const dd_block* dir_blk = NULL;
	dd_pack dir_pack = {{NULL, 0}, t->alloc, 0, 0, false};
	if (DD_EXPECT_OK(t, sys_listing_list(root, true, &scratch, &dir_pack, &dir_blk, NULL)))
	{
		size_t dir_count = 0;
		const sys_entry* entries = sys_listing_entries(dir_blk, &dir_count);
		size_t file_count = 0;
		dd_string first_name = df_string_empty();
		for (size_t i = 0; i < dir_count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				if (file_count == 0)
				{
					first_name = sys_listing_name(dir_blk, &entries[i]);
				}
				file_count += 1;
			}
		}
		df_expect_size_eq(t, 1, file_count, "the folder still holds one file", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("PHOTO.jpg"), first_name, "the file carries the new case", __FILE__, __LINE__);
		dd_block_free(dir_blk, t->alloc);
	}
	dd_arena_free(&scratch);

	df_view_rename_ops.deactivate(&fx->state);
	st->rename = saved;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool test_rename_succeeds(df_item* item, df_index_state* index, dd_string name)
{
	const df_file_op_result result = df_item_rename(item, index, name);
	return df_file_op_result_success(&result);
}

static void should_run_a_singleton_folder_case_only_rename(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t orig_buf[DF_PATH_CAP];
		uint8_t occ_buf[DF_PATH_CAP];
		uint8_t child_buf[DF_PATH_CAP];
		uint8_t lower_buf[DF_PATH_CAP];
		uint8_t lower_child_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-single-folder-case"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string original = combine_file(root, df_cs("Photos"),
	                                        dd_slice_of(storage->orig_buf, sizeof storage->orig_buf));
	const dd_string occupied = combine_file(root, df_cs("Taken"),
	                                        dd_slice_of(storage->occ_buf, sizeof storage->occ_buf));
	(void)sys_dir_create(original, NULL);
	(void)sys_dir_create(occupied, NULL);
	(void)write_test_text(combine_file(original, df_cs("child.txt"),
	                                   dd_slice_of(storage->child_buf, sizeof storage->child_buf)),
	                      df_cs("child"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_test_fixture_browse(fx, root);
	df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Photos"));
	if (!df_expect_bool_eq(t, true, item != NULL, "the folder is listed", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_expect_bool_eq(t, true, df_item_is_folder(item), "the listed item is a folder", __FILE__, __LINE__);

	const dd_string lower_dir = combine_file(root, df_cs("photos"),
	                                         dd_slice_of(storage->lower_buf, sizeof storage->lower_buf));
	const dd_string lower_child = combine_file(lower_dir, df_cs("child.txt"),
	                                           dd_slice_of(storage->lower_child_buf, sizeof storage->lower_child_buf));

	df_expect_bool_eq(t, true, test_rename_succeeds(item, &fx->index, df_cs("photos")),
	                  "a case-only folder rename succeeds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(lower_dir), "the folder has the requested case", __FILE__, __LINE__);
	df_array actual;
	df_array_init(&actual, sizeof(uint8_t));
	(void)df_test_read_file(lower_child, &actual);
	df_expect_text_eq(t, df_cs("child"), dd_string_make(actual.p, actual.count),
	                  "children remain under the renamed folder", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("photos"), df_item_base_name(item), "the item name is updated after success", __FILE__,
	                   __LINE__);

	df_expect_bool_eq(t, true, test_rename_succeeds(item, &fx->index, df_cs("photos")),
	                  "a byte-identical folder rename is still a no-op", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, !test_rename_succeeds(item, &fx->index, df_cs("Taken")),
	                  "an occupied distinct destination is still refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(lower_dir), "the source folder survives the refused rename", __FILE__,
	                  __LINE__);
	df_array_clear(&actual);
	(void)df_test_read_file(lower_child, &actual);
	df_expect_text_eq(t, df_cs("child"), dd_string_make(actual.p, actual.count),
	                  "child content survives the refused rename", __FILE__, __LINE__);
	df_array_free(&actual);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #250 - after a move or a delete the cursor reset to the start of the listing instead of
// settling on what followed the set that left.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_land_on_what_followed_a_removed_set(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	df_expect_bool_eq(t, true, s->listing.groups.count > 0, "the fixture folder lists something", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s->listing.order.count > 2, "and it lists enough to have a successor", __FILE__,
	                  __LINE__);

	const df_item* item1 = find_item_n(s, 1);
	const df_item* item2 = find_item_n(s, 2);
	const df_item* last = find_item_n(s, s->listing.order.count - 1);
	const df_item* prev_last = find_item_n(s, s->listing.order.count - 2);

	// A set in the middle: the cursor settles on the first item after it, not on the first item.
	df_view_state_select_item(s, item1->key, false, false, false);
	df_view_state_update_selection(s);
	df_expect_bool_eq(t, true, df_view_state_next_unselected_item(s) == item2,
	                  "the item after the selection follows it", __FILE__, __LINE__);

	// The last item: nothing follows it, so the cursor settles on what came BEFORE the set.
	df_view_state_select_item(s, last->key, false, false, false);
	df_view_state_update_selection(s);
	df_expect_bool_eq(t, true, df_view_state_next_unselected_item(s) == prev_last,
	                  "a set running to the end settles on what preceded it", __FILE__, __LINE__);

	// Everything selected: nothing survives it.
	df_view_state_select_all(s);
	df_view_state_update_selection(s);
	df_expect_bool_eq(t, true, df_view_state_next_unselected_item(s) == NULL,
	                  "a whole listing leaving has no successor", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// Issue #265 - in a listing of copies, a copy whose others are all in the set leaves with them.
static void should_land_on_a_copy_that_stays_after_deleting_copies(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state* s = &fx->state;
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
	df_search dup_search;
	df_search_init(&dup_search);
	(void)df_search_parse(df_cs("@duplicates"), &dup_search);
	df_view_state_open(s, &dup_search, (dd_view_string){NULL, 0});
	df_expect_bool_eq(t, true, df_search_is_duplicates(&s->search), "a listing of copies", __FILE__, __LINE__);

	const struct
	{
		const char* name;
		uint32_t group;
		uint32_t count;
	} defs[7] = {
		{"a1.jpg", 1, 2}, {"a2.jpg", 1, 2}, {"b1.jpg", 2, 3}, {"b2.jpg", 2, 3},
		{"b3.jpg", 2, 3}, {"c1.jpg", 3, 2}, {"c2.jpg", 3, 2},
	};

	uint64_t keys[7];
	df_item_set listed;
	df_item_set_init(&listed);
	for (size_t i = 0; i < 7; ++i)
	{
		uint8_t p_buf[DF_PATH_CAP];
		const dd_string path = combine_file(df_cs("c:\\copies"), df_cs(defs[i].name), dd_slice_of(p_buf, sizeof p_buf));
		df_item it;
		memset(&it, 0, sizeof it);
		it.key = df_item_key(path);
		it.name = df_intern(df_cs(defs[i].name));
		it.ft = df_files_file_type_from_name(it.name);
		keys[i] = it.key;
		(void)df_item_set_add(&listed, &it);
	}
	df_view_state_append_items(s, &listed, (dd_view_string){NULL, 0}, true, true);
	df_item_set_free(&listed);

	for (size_t i = 0; i < 7; ++i)
	{
		df_item* it = df_listing_find(&s->listing, keys[i]);
		if (it != NULL)
		{
			df_item_set_duplicates(it, (df_duplicate_info){defs[i].group, defs[i].count, 0, 0, {0, 0}});
		}
	}

	df_view_state_select_item(s, keys[0], false, false, false);
	df_view_state_update_selection(s);
	const df_item* next0 = df_view_state_next_unselected_item(s);
	df_expect_bool_eq(t, true, next0 != NULL && next0->key == keys[2],
	                  "one of a pair passes over its partner, which leaves with it", __FILE__, __LINE__);

	df_view_state_select_item(s, keys[1], false, false, false);
	df_view_state_update_selection(s);
	const df_item* next1 = df_view_state_next_unselected_item(s);
	df_expect_bool_eq(t, true, next1 != NULL && next1->key == keys[2], "whichever of the two goes", __FILE__, __LINE__);

	df_view_state_select_item(s, keys[2], false, false, false);
	df_view_state_update_selection(s);
	const df_item* next2 = df_view_state_next_unselected_item(s);
	df_expect_bool_eq(t, true, next2 != NULL && next2->key == keys[3],
	                  "one of three leaves two copies, and the next of them stays", __FILE__, __LINE__);

	df_view_state_select_item(s, keys[5], false, false, false);
	df_view_state_update_selection(s);
	const df_item* next5 = df_view_state_next_unselected_item(s);
	df_expect_bool_eq(t, true, next5 != NULL && next5->key == keys[4],
	                  "and at the end the cursor settles on the copy before that stays", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// What a command deletes or moves away leaves the listing where it stood and the cursor lands on the item after it.
static void should_remove_deleted_items_in_place(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;
	const size_t count = df_item_set_count(&s->search_items);
	if (!df_expect_bool_eq(t, true, count > 6, "test folder has enough files", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	uint64_t k[6];
	for (size_t i = 0; i < 6; ++i)
	{
		k[i] = df_item_set_at(&s->search_items, i)->key;
	}

	df_view_state_select_item(s, k[2], false, false, false);
	df_view_state_update_selection(s);
	df_item_set gone;
	df_item_set_init(&gone);
	(void)df_item_set_add(&gone, df_item_set_at(&s->search_items, 2));
	df_view_state_remove_items(s, &gone, k[3]);
	df_item_set_free(&gone);

	df_expect_size_eq(t, count - 1, df_item_set_count(&s->search_items), "the deleted item leaves the listing",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_set_contains_key(&s->display_items, k[2]), "and is not shown", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true,
	                  df_item_set_contains_key(&s->display_items, k[1]) &&
	                      df_item_set_contains_key(&s->display_items, k[3]),
	                  "while those either side of it stay", __FILE__, __LINE__);
	df_expect_u64_eq(t, k[3], s->focus_key, "the cursor lands on the item after it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_set_count(&s->selected) == 1 && df_item_set_contains_key(&s->selected, k[3]),
	                  "which is what is selected", __FILE__, __LINE__);

	// One item deleted from its own row, not the selection: the selection stays where it is.
	df_item_set_init(&gone);
	(void)df_item_set_add(&gone, df_listing_find(&s->listing, k[5]));
	df_view_state_remove_items(s, &gone, 0);
	df_item_set_free(&gone);
	df_expect_size_eq(t, count - 2, df_item_set_count(&s->search_items), "a second deletion leaves too", __FILE__,
	                  __LINE__);
	df_expect_u64_eq(t, k[3], s->focus_key, "and the cursor stays put", __FILE__, __LINE__);

	// The selection deleted with nothing after it: the cursor goes with it rather than staying on what has gone.
	df_view_state_select_item(s, k[4], false, false, false);
	df_view_state_update_selection(s);
	df_item_set_init(&gone);
	(void)df_item_set_add(&gone, df_listing_find(&s->listing, k[4]));
	df_view_state_remove_items(s, &gone, 0);
	df_expect_bool_eq(t, true, s->focus_key == 0 && df_item_set_is_empty(&s->selected), "nothing is left selected",
	                  __FILE__, __LINE__);

	df_view_state_remove_items(s, &gone, k[0]);
	df_item_set_free(&gone);
	df_expect_size_eq(t, count - 3, df_item_set_count(&s->search_items), "removing what is not listed changes nothing",
	                  __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, s->focus_key, "not even the cursor", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// A delete lets the files go while it waits and runs; however it ends - finished, or dropped before it ran - it gives
// them back, and nothing is left pending to hold the next delete's display closed.
static void should_give_the_files_back_however_a_delete_ends(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const uint32_t detached = df_file_handles_detached_read();
	df_item_set none;
	df_item_set_init(&none);

	df_async_defer_queue_for_tests(DF_QUEUE_WORK, true);
	df_frame_delete_items_unasked_for_tests(&none);
	df_expect_bool_eq(t, true, df_frame_file_op_pending(), "the delete waits to run", __FILE__, __LINE__);
	df_expect_u32_eq(t, detached + 1u, df_file_handles_detached_read(), "with the files let go", __FILE__, __LINE__);
	(void)df_async_drain(1024);
	df_expect_bool_eq(t, false, df_frame_file_op_pending(), "the finished delete is not pending", __FILE__, __LINE__);
	df_expect_u32_eq(t, detached, df_file_handles_detached_read(), "and gave the files back", __FILE__, __LINE__);

	df_frame_delete_items_unasked_for_tests(&none);
	df_expect_bool_eq(t, true, df_frame_file_op_pending(), "a second delete waits", __FILE__, __LINE__);
	df_async_set_mode(DF_ASYNC_INLINE); /* drops the waiting delete, releasing it */
	df_async_defer_queue_for_tests(DF_QUEUE_WORK, false);
	(void)df_async_drain(1024);
	df_expect_bool_eq(t, false, df_frame_file_op_pending(), "the dropped delete is not pending", __FILE__, __LINE__);
	df_expect_u32_eq(t, detached, df_file_handles_detached_read(), "and gave the files back", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, fx->state.file_handle_detach_count, "the display holds no detach", __FILE__, __LINE__);

	df_item_set_free(&none);
	df_test_fixture_destroy(fx);
}

// An open naming the items to land on is followed straight away by the refresh.
static void should_keep_what_a_superseded_open_asked_for(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("superseded-open"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string src_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const char* names[3] = {"a.jpg", "b.jpg", "c.jpg"};
	for (size_t i = 0; i < 3; ++i)
	{
		uint8_t p_buf[DF_PATH_CAP];
		(void)copy_test_file(src_jpg, combine_file(root, df_cs(names[i]), dd_slice_of(p_buf, sizeof p_buf)));
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state* s = &fx->state;
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);

	df_search search;
	df_search_init(&search);
	(void)df_search_add_selector_text(&search, root);
	df_view_state_open(s, &search, (dd_view_string){NULL, 0});
	drain_query_work();
	df_expect_bool_eq(t, true, df_view_state_find_displayed_item_by_name(s, df_cs("b.jpg")) != NULL,
	                  "the folder is listed", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_item_set_count(&s->selected), "and nothing is selected yet", __FILE__, __LINE__);

	uint8_t landing_buf[DF_PATH_CAP];
	const dd_string landing = df_intern(
		combine_file(root, df_cs("b.jpg"), dd_slice_of(landing_buf, sizeof landing_buf)));
	df_view_state_open(s, &search, (dd_view_string){&landing, 1});
	df_view_state_open(s, &search, (dd_view_string){NULL, 0});
	drain_query_work();

	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "the refresh selects what the superseded open named",
	                  __FILE__, __LINE__);
	if (df_item_set_count(&s->selected) == 1)
	{
		df_expect_bool_eq(t, true, item_path_eq(df_item_set_at(&s->selected, 0), landing), "which is the item it named",
		                  __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #265 - Back to a listing whose selected item has gone since lands on what followed it.
static void should_land_back_on_what_followed_a_selection_that_has_gone(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t elsewhere_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t p_buf[DF_PATH_CAP];
		uint8_t e_buf[DF_PATH_CAP];
		uint8_t b_buf[DF_PATH_CAP];
		uint8_t c_buf[DF_PATH_CAP];
		df_search sr;
		df_search se;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("back-after-delete"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string elsewhere = df_test_temps_next_folder(df_cs("back-elsewhere"),
	                                                      dd_slice_of(storage->elsewhere_buf,
	                                                                  sizeof storage->elsewhere_buf));
	const dd_string src_jpg = test_file_path(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const char* names[4] = {"a.jpg", "b.jpg", "c.jpg", "d.jpg"};
	for (size_t i = 0; i < 4; ++i)
	{
		(void)copy_test_file(src_jpg,
		                     combine_file(root, df_cs(names[i]), dd_slice_of(storage->p_buf, sizeof storage->p_buf)));
	}
	(void)copy_test_file(src_jpg,
	                     combine_file(elsewhere, df_cs("e.jpg"), dd_slice_of(storage->e_buf, sizeof storage->e_buf)));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state* s = &fx->state;
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);

	df_search* sr = &storage->sr;
	df_search* se = &storage->se;
	df_search_init(sr);
	df_search_init(se);
	(void)df_search_add_selector_text(sr, root);
	(void)df_search_add_selector_text(se, elsewhere);

	df_view_state_open(s, sr, (dd_view_string){NULL, 0});
	drain_query_work();
	df_expect_bool_eq(t, true, df_view_state_select_by_name(s, df_cs("b.jpg"), false), "the second item is selected",
	                  __FILE__, __LINE__);
	df_view_state_update_selection(s);

	df_view_state_open(s, se, (dd_view_string){NULL, 0});
	drain_query_work();
	const dd_string b_path = combine_file(root, df_cs("b.jpg"), dd_slice_of(storage->b_buf, sizeof storage->b_buf));
	const dd_string c_path = combine_file(root, df_cs("c.jpg"), dd_slice_of(storage->c_buf, sizeof storage->c_buf));
	df_expect_bool_eq(t, true, sys_path_delete(b_path, NULL) == DD_OK, "and deleted from another listing", __FILE__,
	                  __LINE__);

	df_view_state_browse_back(s);
	drain_query_work();
	df_expect_bool_eq(t, false, df_view_state_find_displayed_item_by_name(s, df_cs("b.jpg")) != NULL,
	                  "Back lists the folder without it", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "and lands on one item", __FILE__, __LINE__);
	if (df_item_set_count(&s->selected) == 1)
	{
		df_expect_bool_eq(t, true, item_path_eq(df_item_set_at(&s->selected, 0), c_path), "the one that followed it",
		                  __FILE__, __LINE__);
	}

	df_view_state_browse_forward(s);
	drain_query_work();
	df_view_state_browse_back(s);
	drain_query_work();
	if (df_item_set_count(&s->selected) == 1)
	{
		df_expect_bool_eq(t, true, item_path_eq(df_item_set_at(&s->selected, 0), c_path),
		                  "and Back again keeps what it landed on", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// product.md: "Only photos, video, and audio take part, so a folder, document, or archive is stepped
// over rather than stalling the sequence".
static void should_step_over_items_that_cannot_play(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	const df_item* archive = df_view_state_find_displayed_item_by_name(s, df_cs("benchmarks.zip"));
	const df_item* document = df_view_state_find_displayed_item_by_name(s, df_cs("place.json"));
	df_expect_bool_eq(t, true, archive != NULL, "the archive fixture is present", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, document != NULL, "the document fixture is present", __FILE__, __LINE__);
	if (archive != NULL)
	{
		df_expect_bool_eq(t, false, df_item_is_media(archive), "an archive is not media", __FILE__, __LINE__);
	}
	if (document != NULL)
	{
		df_expect_bool_eq(t, false, df_item_is_media(document), "a document is not media", __FILE__, __LINE__);
	}

	int32_t folders = 0;
	for (size_t i = 0; i < s->listing.order.count; ++i)
	{
		if (df_item_is_folder(df_listing_at_order(&s->listing, i)))
		{
			folders += 1;
		}
	}
	df_expect_bool_eq(t, true, folders > 0, "the fixture collection contains folders to step over", __FILE__, __LINE__);

	int32_t visited = 0;
	for (size_t i = 0; i < s->listing.order.count; ++i)
	{
		const df_item* item = df_listing_at_order(&s->listing, i);
		df_view_state_select_item(s, item->key, false, false, false);
		const df_item* next = df_view_state_next_media_item(s, true, true);
		if (next != NULL)
		{
			df_expect_bool_eq(t, true, df_item_is_media(next), "forward step lands on media", __FILE__, __LINE__);
			visited += 1;
		}
		const df_item* previous = df_view_state_next_media_item(s, false, true);
		if (previous != NULL)
		{
			df_expect_bool_eq(t, true, df_item_is_media(previous), "backward step lands on media", __FILE__, __LINE__);
		}
	}
	df_expect_bool_eq(t, true, visited > 0, "the walk actually stepped", __FILE__, __LINE__);

	const df_item* first_media = df_view_state_next_media_item(s, true, true);
	if (first_media != NULL)
	{
		df_view_state_select_item(s, first_media->key, false, false, false);
	}
	int32_t steps = 0;
	for (;;)
	{
		const df_item* next = df_view_state_next_media_item(s, true, false);
		if (next == NULL)
		{
			break;
		}
		df_view_state_select_item(s, next->key, false, false, false);
		if (++steps > 1000)
		{
			break;
		}
	}
	df_expect_bool_eq(t, true, steps > 0, "stepping forward without wrap advances", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_next_media_item(s, true, false) == NULL, "the last media item has no next",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_next_media_item(s, true, true) != NULL,
	                  "wrapping from the last item finds one", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// #269: Stop at the first and last item keeps a step from either end where it is.
static void should_stop_at_the_first_and_last_item_when_asked(dd_test* t)
{
	df_settings* st = df_setting();
	const bool stop = st->stop_at_ends;

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	const df_item* first = df_view_state_end_item(s, false);
	const df_item* last = df_view_state_end_item(s, true);
	df_expect_bool_eq(t, true, first != NULL && last != NULL && first != last, "the listing has two ends", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, s->listing.groups.count > 1, "in more than one group", __FILE__, __LINE__);

	if (first != NULL && last != NULL)
	{
		df_view_state_select_item(s, last->key, false, false, false);
		st->stop_at_ends = false;
		df_expect_bool_eq(t, true, df_view_state_next_item(s, true) == first,
		                  "left alone, a step on from the last item wraps", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_view_state_next_group_item(s, true) == first,
		                  "as Page Down from the last group does", __FILE__, __LINE__);

		st->stop_at_ends = true;
		df_expect_bool_eq(t, true, df_view_state_next_item(s, true) == NULL,
		                  "with the option, nothing follows the last item", __FILE__, __LINE__);
		df_view_state_select_next(s, true, false, false);
		df_expect_u64_eq(t, last->key, s->focus_key, "so a step from it stays on it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_view_state_next_item(s, false) != NULL, "while a step back still moves", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, df_view_state_next_group_item(s, true) == last,
		                  "and Page Down from the last group stays at the end", __FILE__, __LINE__);

		df_view_state_select_item(s, first->key, false, false, false);
		df_expect_bool_eq(t, true, df_view_state_next_item(s, false) == NULL, "nothing comes before the first item",
		                  __FILE__, __LINE__);
		df_view_state_select_next(s, false, false, false);
		df_expect_u64_eq(t, first->key, s->focus_key, "so a step back from it stays on it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_view_state_next_group_item(s, false) == first,
		                  "as Page Up from the first group does", __FILE__, __LINE__);

		st->stop_at_ends = false;
		df_expect_bool_eq(t, true, df_view_state_next_item(s, false) == last,
		                  "left alone, a step back from the first item wraps", __FILE__, __LINE__);
	}

	st->stop_at_ends = stop;
	df_test_fixture_destroy(fx);
}

// product.md: "a slideshow that can no longer reach a playable item stops instead of appearing to keep playing".
static void should_offer_a_slideshow_only_when_something_can_play(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_expect_bool_eq(t, true, df_view_state_can_slideshow(&fx->state),
	                  "a collection holding media can run a slideshow", __FILE__, __LINE__);
	df_test_fixture_destroy(fx);

	uint8_t empty_buf[DF_PATH_CAP];
	const dd_string empty_dir = df_test_temps_next_folder(df_cs("no-media"), dd_slice_of(empty_buf, sizeof empty_buf));
	df_test_fixture* empty_fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, empty_fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(empty_fx, empty_dir);
	df_expect_bool_eq(t, false, df_view_state_can_slideshow(&empty_fx->state), "an empty scope cannot run a slideshow",
	                  __FILE__, __LINE__);
	df_test_fixture_destroy(empty_fx);
}

// product.md: "Next and Previous folder move between siblings of the current folder."
static void should_move_between_sibling_folders(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP], b_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("siblings"), dd_slice_of(root_buf, sizeof root_buf));
	const char* names[3] = {"b-middle", "a-first", "c-last"};
	for (size_t i = 0; i < 3; ++i)
	{
		uint8_t sub_buf[DF_PATH_CAP];
		(void)sys_dir_create(combine_file(root, df_cs(names[i]), dd_slice_of(sub_buf, sizeof sub_buf)), NULL);
	}
	const dd_string b_dir = combine_file(root, df_cs("b-middle"), dd_slice_of(b_buf, sizeof b_buf));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, b_dir);
	df_view_state* s = &fx->state;

	df_expect_bool_eq(t, true, df_view_state_has_next_path(s, true), "a middle sibling has a next", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_has_next_path(s, false), "a middle sibling has a previous", __FILE__,
	                  __LINE__);

	df_view_state_open_next_path(s, true);
	df_expect_text_ieq(t, df_cs("c-last"), sys_path_file_name(s->search.selectors[0].folder),
	                   "next moves to the later sibling", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_state_has_next_path(s, true), "the last sibling has no next", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_view_state_has_next_path(s, false), "the last sibling still has a previous", __FILE__,
	                  __LINE__);

	char before[DF_LINE_CAP];
	uint8_t before_buf[DF_LINE_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)before, sizeof before),
	                   df_search_text(&s->search, dd_slice_of(before_buf, sizeof before_buf)));
	df_view_state_open_next_path(s, true);
	uint8_t after_buf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs(before), df_search_text(&s->search, dd_slice_of(after_buf, sizeof after_buf)),
	                   "the last sibling does not move", __FILE__, __LINE__);

	df_view_state_open_next_path(s, false);
	df_view_state_open_next_path(s, false);
	df_expect_text_ieq(t, df_cs("a-first"), sys_path_file_name(s->search.selectors[0].folder), "previous walks back",
	                   __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_state_has_next_path(s, false), "the first sibling has no previous", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
}

// product.md: "Empty space is inert: a click that hits no item, and a drag whose rectangle covers no
// item, leave the selection unchanged rather than clearing it."
static void should_leave_the_selection_alone_over_empty_space(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	const df_item* first = find_item_n(s, 0);
	const df_item* second = find_item_n(s, 1);
	if (!df_expect_bool_eq(t, true, first != NULL && second != NULL, "the fixture has items to select", __FILE__,
	                       __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_item_set two;
	df_item_set_init(&two);
	(void)df_item_set_add(&two, first);
	(void)df_item_set_add(&two, second);
	df_view_state_select_items(s, &two, DF_SELECT_REPLACE);
	df_item_set_free(&two);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 2, df_item_set_count(&s->selected), "two items selected to start", __FILE__, __LINE__);

	df_item_set empty;
	df_item_set_init(&empty);
	df_view_state_select_items(s, &empty, DF_SELECT_REPLACE);
	df_item_set_free(&empty);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 2, df_item_set_count(&s->selected), "an empty rectangle leaves the selection alone", __FILE__,
	                  __LINE__);

	df_item_set one;
	df_item_set_init(&one);
	(void)df_item_set_add(&one, first);
	df_view_state_select_items(s, &one, DF_SELECT_REPLACE);
	df_item_set_free(&one);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 1, df_item_set_count(&s->selected), "a rectangle over an item replaces the selection",
	                  __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// product.md: "Filters change what is visible, not what exists ... every command still targets only visible items".
static void should_target_only_visible_items_when_filtered(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	df_view_state_select_all(s);
	df_view_state_update_selection(s);
	const size_t unfiltered = df_item_set_count(&s->selected);
	df_expect_bool_eq(t, true, unfiltered > 0, "select all selects something", __FILE__, __LINE__);

	df_filter_toggle(&s->filter, &df_file_group_photo);
	df_view_state_update_item_groups(s);
	df_view_state_update_selection(s);

	const size_t filtered = df_item_set_count(&s->selected);
	df_expect_bool_eq(t, true, filtered > 0, "photos remain selected through the filter", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, filtered < unfiltered, "a filter removes hidden items from the command target", __FILE__,
	                  __LINE__);

	for (size_t i = 0; i < filtered; ++i)
	{
		const df_item* item = df_item_set_at(&s->selected, i);
		df_expect_bool_eq(t, true, item->ft->group == &df_file_group_photo, "only visible items are targeted", __FILE__,
		                  __LINE__);
	}

	df_view_state_select_all(s);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, filtered, df_item_set_count(&s->selected), "select all targets the visible items", __FILE__,
	                  __LINE__);

	df_filter_clear(&s->filter);
	df_view_state_update_item_groups(s);
	df_view_state_update_selection(s);
	df_expect_bool_eq(t, true, df_item_set_count(&s->selected) >= filtered, "clearing the filter shows the items again",
	                  __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// product.md: "Shuffle is visibly exclusive with deterministic sorting."
static void should_keep_shuffle_exclusive_with_sorting(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	df_view_state_set_group_order(s, true, DF_GROUP_BY_SHUFFLE, false, DF_SORT_BY_DEF);
	df_expect_bool_eq(t, true, s->group_order == DF_GROUP_BY_SHUFFLE, "shuffle can be chosen", __FILE__, __LINE__);

	df_view_state_set_group_order(s, false, DF_GROUP_BY_FILE_TYPE, true, DF_SORT_BY_NAME);
	df_expect_bool_eq(t, true, s->sort_order == DF_SORT_BY_NAME, "the sort order is taken", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, s->group_order == DF_GROUP_BY_SHUFFLE, "sorting turns shuffle off", __FILE__, __LINE__);

	df_view_state_set_group_order(s, true, DF_GROUP_BY_SHUFFLE, false, DF_SORT_BY_DEF);
	df_expect_bool_eq(t, true, s->group_order == DF_GROUP_BY_SHUFFLE, "shuffle can be chosen again", __FILE__,
	                  __LINE__);

	df_view_state_set_group_order(s, true, DF_GROUP_BY_CAMERA, false, DF_SORT_BY_DEF);
	df_expect_bool_eq(t, true, s->group_order == DF_GROUP_BY_CAMERA, "grouping can be changed", __FILE__, __LINE__);

	df_view_state_set_group_order(s, true, DF_GROUP_BY_FILE_TYPE, true, DF_SORT_BY_DEF);
	df_expect_bool_eq(t, true, df_view_state_effective_group_order(s) == DF_GROUP_BY_FILE_TYPE,
	                  "a plain search groups as chosen", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

static void should_honor_no_indexing_for_collection_updates(dd_test* t)
{
	df_command_line* cl = df_command_line_get();
	const bool saved = cl->no_indexing;
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	cl->no_indexing = true;
	const size_t before1 = df_async_waiting(DF_QUEUE_INDEX);
	df_frame_update_index();
	df_expect_size_eq(t, before1, df_async_waiting(DF_QUEUE_INDEX), "no-indexing suppresses collection refresh",
	                  __FILE__, __LINE__);
	df_frame_rebuild_index();
	df_expect_size_eq(t, before1, df_async_waiting(DF_QUEUE_INDEX), "no-indexing does not queue cache invalidation",
	                  __FILE__, __LINE__);

	cl->no_indexing = false;
	df_frame_update_index();
	df_expect_bool_eq(t, true, df_async_waiting(DF_QUEUE_INDEX) > before1,
	                  "normal startup still queues collection refresh", __FILE__, __LINE__);

	(void)df_async_drain(256);
	df_async_set_mode(prev_mode);
	cl->no_indexing = saved;
}

static void should_bind_every_advertised_command(dd_test* t)
{
	const ui_app_def* app_def = df_ui_app();
	df_expect_bool_eq(t, true, app_def != NULL && app_def->command_count > 0, "the command table is populated",
	                  __FILE__, __LINE__);
	if (app_def == NULL)
	{
		return;
	}
	char unbound[1024] = "";
	size_t ulen = 0;
	for (uint32_t i = 0; i < app_def->command_count; ++i)
	{
		const ui_command* cmd = &app_def->commands[i];
		df_expect_bool_eq(t, true, cmd->id != 0, "every command has an id", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, cmd->name.len > 0 || cmd->text.len > 0 || cmd->label != 0,
		                  "every command has a name or text", __FILE__, __LINE__);
		if (!df_commands_is_bound((df_command)cmd->id))
		{
			const dd_string label = cmd->label != 0 ? df_tt((df_text_id)cmd->label) : cmd->text;
			const int n = snprintf(unbound + ulen, sizeof unbound - ulen, "%s%.*s", ulen > 0 ? ", " : "",
			                       (int)label.len, label.p != NULL ? (const char*)label.p : "");
			if (n > 0 && ulen + (size_t)n < sizeof unbound)
			{
				ulen += (size_t)n;
			}
		}
	}
	df_expect_text_eq(t, df_string_empty(), dd_string_make((const uint8_t*)unbound, ulen),
	                  "commands without an action or submenu", __FILE__, __LINE__);
}

// The Options page was reached through three commands, one per section, and the sections are now headers on
// the one page: one command opens it, with the cog and F6, and the Options menu lists it once.
static void should_offer_options_as_one_command(dd_test* t)
{
	const ui_app_def* app_def = df_ui_app();
	const ui_command* options = ui_app_command(app_def, DF_CMD_OPTIONS);
	if (!df_expect_bool_eq(t, true, options != NULL, "Options is a command", __FILE__, __LINE__))
	{
		return;
	}
	df_expect_u32_eq(t, (uint32_t)DF_ICON_SETTINGS, options->icon, "with the cog", __FILE__, __LINE__);
	const dd_string opt_text = options->label != 0 ? df_tt((df_text_id)options->label) : options->text;
	df_expect_text_ieq(t, df_tt(DF_T_OPTIONS_TITLE), opt_text, "named Options", __FILE__, __LINE__);

	const ui_menu* menu = ui_app_menu(app_def, DF_MENU_OPTIONS);
	df_expect_bool_eq(t, true, menu != NULL, "Options menu exists", __FILE__, __LINE__);
	if (menu != NULL)
	{
		int32_t options_count = 0;
		int32_t sidebar_options_count = 0;
		for (uint32_t i = 0; i < menu->entry_count; ++i)
		{
			if (menu->entries[i].kind == UI_MENU_COMMAND)
			{
				if (menu->entries[i].command == (uint32_t)DF_CMD_OPTIONS)
				{
					options_count += 1;
				}
				if (menu->entries[i].command == (uint32_t)DF_CMD_OPTIONS_SIDEBAR)
				{
					sidebar_options_count += 1;
				}
			}
		}
		df_expect_i32_eq(t, 1, options_count, "the Options menu lists it once", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, sidebar_options_count, "but not the sidebar's link to its own section", __FILE__,
		                 __LINE__);
	}

	int32_t key_count = 0;
	for (uint32_t k = 0; k < UI_COMMAND_KEYS && options->keys[k] != 0; ++k)
	{
		key_count += 1;
	}
	const ui_command* sidebar_opt = ui_app_command(app_def, DF_CMD_OPTIONS_SIDEBAR);
	if (sidebar_opt != NULL)
	{
		for (uint32_t k = 0; k < UI_COMMAND_KEYS && sidebar_opt->keys[k] != 0; ++k)
		{
			key_count += 1;
		}
	}
	df_expect_i32_eq(t, 1, key_count, "one key opens the page", __FILE__, __LINE__);
	df_expect_u32_eq(t, (uint32_t)(UI_KEY_F1 + 5), (uint32_t)options->keys[0], "and it is F6", __FILE__, __LINE__);
}

static void should_show_every_column_a_batch_tool_names(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_batch_reset();
	df_batch_set_mode(DF_BATCH_MODE_ADJUST_DATE);
	const df_view_list* list = df_batch_list_for_test();
	df_expect_u32_eq(t, 4, list->col_count, "Adjust Date shows the source of each date", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_tt(list->col_titles[3]).len == 0, "under a title of its own", __FILE__, __LINE__);
	df_batch_set_mode(DF_BATCH_MODE_CONVERT);
	df_expect_u32_eq(t, 3, list->col_count, "Convert shows three", __FILE__, __LINE__);
	df_batch_set_mode(DF_BATCH_MODE_METADATA);
	df_expect_u32_eq(t, 3, list->col_count, "and so does Edit metadata", __FILE__, __LINE__);
	df_batch_reset();
	df_test_fixture_destroy(fx);
}

static void should_start_each_rename_from_columns_that_fit(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	ui_table_state* table = df_view_rename_table_for_test();
	float* width = &ui_table_column_of(table, (uint32_t)offsetof(df_list_row, col))->width;
	*width = 120.0f;
	df_expect_bool_eq(t, true, *width > 0.0f, "a dragged column is user sized", __FILE__, __LINE__);
	df_view_rename_ops.deactivate(&fx->state);
	df_view_rename_ops.activate(&fx->state, (ld_size){400, 300});
	df_expect_bool_eq(t, false, *width > 0.0f, "the next use starts from columns that fit", __FILE__, __LINE__);
	df_view_rename_ops.deactivate(&fx->state);
	df_test_fixture_destroy(fx);
}

/* A run's words and count reach the status bar as they change, and stand in for the rows it has not found yet. */
static void should_report_a_task_as_it_goes(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_RENAME);
	df_view_list* list = df_view_rename_ops.list();
	df_view_rename_ops.activate(&fx->state, (ld_size){800, 600});
	(void)df_async_drain(64);
	ui_view* bar = df_toolbar_status_view();
	const ui_progress_state* progress = ui_state(bar, DF_STATUS_PROGRESS);
	const df_list_message* message = ui_state(list->view, DF_LIST_ID_MESSAGE);
	DD_EXPECT_EQ_U64(t, 0, list->rows.count);
	df_view_list_begin_processing(list, 0);
	(void)df_text_copy(dd_slice_of(list->status, sizeof list->status), df_tt(DF_T_ANALYZING));
	df_toolbar_sync_status(&fx->state);
	df_view_list_sync_message(list, df_cs(list->status));
	DD_EXPECT(t, progress->indeterminate != 0);
	DD_EXPECT(t, dd_string_eq(df_tt(DF_T_ANALYZING), df_cs(message->text)));
	DD_EXPECT(t, (message->box.control.flags & UI_HIDDEN) == 0);

	list->progress_total = 4;
	list->progress_done = 1;
	(void)df_text_copy(dd_slice_of(list->status, sizeof list->status), df_tt(DF_T_PROCESSING));
	df_toolbar_sync_status(&fx->state);
	df_view_list_sync_message(list, df_cs(list->status));
	DD_EXPECT(t, progress->indeterminate == 0);
	DD_EXPECT_NEAR(t, 0.25, progress->value, 0.001);
	DD_EXPECT(t, dd_string_eq(df_tt(list->empty_message), df_cs(message->text)));

	df_view_list_end_processing(list);
	df_toolbar_sync_status(&fx->state);
	DD_EXPECT_NEAR(t, 0.0, progress->value, 0.001);
	df_view_rename_ops.deactivate(&fx->state);
	df_test_fixture_destroy(fx);
}

// The items and media views' context menus open with a row of the commonest commands on what they act on
// as buttons - cut, copy, rename and delete, and paste among items - which are not listed again below.
static void should_open_the_context_menus_with_a_row_of_buttons(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	df_view_state_select_by_name(&fx->state, df_cs("test.jpg"), false);
	df_view_state_update_selection(&fx->state);

	const df_view_menu* items = df_view_items_ops.context_menu(&fx->state, (ld_pointf){20.0f, 20.0f});
	const df_view_menu* media = df_media_view_menu();
	const df_view_menu* menus[2] = {items, media};
	const df_command row_cmds[4] = {DF_CMD_EDIT_CUT, DF_CMD_EDIT_COPY, DF_CMD_TOOL_RENAME, DF_CMD_TOOL_DELETE};

	for (size_t mi = 0; mi < 2; ++mi)
	{
		const df_view_menu* menu = menus[mi];
		if (!df_expect_bool_eq(t, true, menu != NULL && menu->row_count > 0 && menu->list_count > 0,
		                       "the menu opens with a row of buttons", __FILE__, __LINE__))
		{
			continue;
		}
		for (size_t ci = 0; ci < 4; ++ci)
		{
			int32_t in_row = 0;
			int32_t in_list = 0;
			for (uint32_t r = 0; r < menu->row_count; ++r)
			{
				if (menu->row[r] == (uint32_t)row_cmds[ci])
				{
					in_row += 1;
				}
			}
			for (uint32_t l = 0; l < menu->list_count; ++l)
			{
				if (menu->list[l] == (uint32_t)row_cmds[ci])
				{
					in_list += 1;
				}
			}
			df_expect_i32_eq(t, 1, in_row, "each is a button", __FILE__, __LINE__);
			df_expect_i32_eq(t, 0, in_list, "and is not listed again", __FILE__, __LINE__);
		}
	}

	if (items != NULL)
	{
		int32_t paste_in_row = 0;
		for (uint32_t r = 0; r < items->row_count; ++r)
		{
			if (items->row[r] == (uint32_t)DF_CMD_EDIT_PASTE)
			{
				paste_in_row += 1;
			}
		}
		df_expect_i32_eq(t, 1, paste_in_row, "paste is among the items' buttons", __FILE__, __LINE__);
	}

	const df_view_menu* movie = df_view_movie_ops.context_menu(&fx->state, (ld_pointf){50.0f, 50.0f});
	df_expect_bool_eq(t, true, movie != NULL && movie->row_count == 0, "the movie's menu has no row", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
}

// Each part of Items offers a menu about what is under the pointer.
static void should_offer_a_menu_about_what_is_under_the_pointer(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());
	const ui_app_def* app_def = df_ui_app();
	const ui_menu* space = ui_app_menu(app_def, DF_MENU_ITEMS_SPACE);
	df_expect_bool_eq(t, true, space != NULL && space->entry_count > 0, "items space menu exists", __FILE__, __LINE__);
	if (space != NULL)
	{
		bool has_paste = false;
		bool has_new_folder = false;
		bool has_group = false;
		bool has_selection_cmd = false;
		for (uint32_t i = 0; i < space->entry_count; ++i)
		{
			const ui_menu_entry* e = &space->entries[i];
			if (e->command == (uint32_t)DF_CMD_EDIT_PASTE)
			{
				has_paste = true;
			}
			if (e->command == (uint32_t)DF_CMD_TOOL_NEW_FOLDER)
			{
				has_new_folder = true;
			}
			if (e->menu == (uint32_t)DF_MENU_GROUP)
			{
				has_group = true;
			}
			if (e->command == (uint32_t)DF_CMD_EDIT_CUT || e->command == (uint32_t)DF_CMD_EDIT_COPY ||
			    e->command == (uint32_t)DF_CMD_TOOL_RENAME || e->command == (uint32_t)DF_CMD_TOOL_DELETE)
			{
				has_selection_cmd = true;
			}
		}
		df_expect_bool_eq(t, true, has_paste, "Paste is among them", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_new_folder, "and New folder", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_group, "the listing is grouped from it", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, has_selection_cmd, "nothing acts on the selection", __FILE__, __LINE__);
	}

	const df_view_menu* details = df_media_details_menu();
	df_expect_bool_eq(t, true, menu_offers(details, DF_CMD_VERBOSE_METADATA),
	                  "the details' menu lists the metadata in full", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, menu_offers(details, DF_CMD_TOOL_EDIT_METADATA), "and edits it", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  menu_offers(details, DF_CMD_PLAY) || menu_offers(details, DF_CMD_SLIDESHOW) ||
	                      menu_offers(details, DF_CMD_VIEW_FULLSCREEN) || menu_offers(details, DF_CMD_MENU_ZOOM),
	                  "and does not play or zoom a picture it is not on", __FILE__, __LINE__);

	const df_view_menu* items_space = df_view_items_ops.context_menu(&fx->state, (ld_pointf){80.0f, 80.0f});
	df_expect_bool_eq(t, true, items_space != NULL && items_space->row_count > 0 && items_space->list_count > 0,
	                  "the listing's own menu opens with a row of buttons", __FILE__, __LINE__);

	const ui_menu* sidebar_menu = ui_app_menu(app_def, DF_MENU_SIDEBAR);
	df_expect_bool_eq(t, true, sidebar_menu != NULL && sidebar_menu->entry_count > 0, "sidebar menu exists", __FILE__,
	                  __LINE__);

	if (sidebar_menu != NULL && sidebar_menu->entry_count > 0)
	{
		df_expect_u32_eq(t, (uint32_t)DF_DYN_MENU_SIDEBAR_ROWS, sidebar_menu->entries[0].command,
		                 "the queried row actions come before the sidebar's own commands", __FILE__, __LINE__);
		bool has_opt = false;
		bool has_hide = false;
		for (uint32_t i = 0; i < sidebar_menu->entry_count; ++i)
		{
			if (sidebar_menu->entries[i].command == (uint32_t)DF_CMD_OPTIONS_SIDEBAR)
			{
				has_opt = true;
			}
			if (sidebar_menu->entries[i].command == (uint32_t)DF_CMD_VIEW_SHOW_SIDEBAR)
			{
				has_hide = true;
			}
		}
		df_expect_bool_eq(t, true, has_opt, "customise it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_hide, "and hide it", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

// A right-click arrives as a point on the screen, and reaches the view under it.
static void should_offer_the_menu_of_the_view_under_the_pointer(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_test_fixture_browse(fx, df_string_empty());

	const df_view_menu* items_menu = df_view_items_ops.context_menu(&fx->state, (ld_pointf){300.0f, 100.0f});
	df_expect_bool_eq(t, true, menu_offers(items_menu, DF_CMD_MENU_NAVIGATE), "the listing offers its own menu",
	                  __FILE__, __LINE__);

	df_expect_bool_eq(t, true, menu_offers(df_media_view_menu(), DF_CMD_VIEW_OTHER_SCREEN),
	                  "and over a picture, showing it on another screen, where there is one", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, menu_offers(df_media_details_menu(), DF_CMD_VERBOSE_METADATA),
	                  "the media pane offers the menu on what it shows, details without a picture", __FILE__, __LINE__);

	const ui_menu* sb_menu = ui_app_menu(df_ui_app(), DF_MENU_SIDEBAR);
	bool sb_opt = false;
	bool sb_eject = false;
	if (sb_menu != NULL)
	{
		for (uint32_t i = 0; i < sb_menu->entry_count; ++i)
		{
			if (sb_menu->entries[i].command == (uint32_t)DF_CMD_OPTIONS_SIDEBAR)
			{
				sb_opt = true;
			}
			if (sb_menu->entries[i].command == (uint32_t)DF_CMD_TOOL_EJECT)
			{
				sb_eject = true;
			}
		}
	}
	df_expect_bool_eq(t, true, sb_opt && sb_eject, "the sidebar offers its own commands, with the window's", __FILE__,
	                  __LINE__);
	const df_view_menu* no_menu = df_view_items_ops.context_menu(NULL, (ld_pointf){900.0f, 100.0f});
	df_expect_bool_eq(t, true, no_menu == NULL, "the panel beside the view offers none", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sb_eject, "and beyond the view is the frame's", __FILE__, __LINE__);

	const df_view_menu* rename_menu = df_view_rename_ops.context_menu(&fx->state, (ld_pointf){10.0f, 10.0f});
	df_expect_bool_eq(t, true,
	                  rename_menu != NULL && rename_menu->list_count == 3 &&
	                      rename_menu->list[0] == (uint32_t)DF_CMD_TOOL_RUN && rename_menu->list[1] == 0 &&
	                      rename_menu->list[2] == (uint32_t)DF_CMD_VIEW_CLOSE,
	                  "a task view offers the commands of its status bar, then Close", __FILE__, __LINE__);

	const df_view_menu* movie_menu = df_view_movie_ops.context_menu(&fx->state, (ld_pointf){10.0f, 10.0f});
	df_expect_bool_eq(t, true,
	                  movie_menu != NULL && movie_menu->list_count > 0 &&
	                      menu_offers(movie_menu, DF_CMD_TOOL_MOVIE_RENDER) &&
	                      movie_menu->list[movie_menu->list_count - 1] == (uint32_t)DF_CMD_VIEW_CLOSE,
	                  "and Movie away from its timeline offers its own commands", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// Issue #109 / resizable bottom filmstrip splitter - dragging the horizontal splitter between a view
// and its bottom selector strip resizes the strip, persists the ratio, and clamps safely.
static void should_resize_bottom_strip_with_horizontal_splitter(dd_test* t)
{
	df_settings* st = df_setting();
	const int32_t saved_pos = st->strip_splitter_pos;
	st->strip_splitter_pos = 0;

	const bool ok = df_frame_test_strip_splitter(t);
	df_expect_bool_eq(t, true, ok, "strip splitter resizes, persists ratio, and clamps safely", __FILE__, __LINE__);

	st->strip_splitter_pos = saved_pos;
}

// Tab visits the whole window in its order, whichever frame each stop is in.
static void should_take_tab_round_the_window(dd_test* t)
{
	const bool ok = df_frame_test_tab_order(t);
	df_expect_bool_eq(t, true, ok, "Tab visits title bar, view content, panel controls, and status bar in order",
	                  __FILE__, __LINE__);
}

/* ---- Suite registration (order from REF/test_app.cpp register_app_tests) ------------------------------------- */

static const dd_test_case df_test_app_2_cases[] = {
	{"Should bind every advertised command", should_bind_every_advertised_command},
	{"Should offer Options as one command", should_offer_options_as_one_command},
	{"Should open the context menus with a row of buttons", should_open_the_context_menus_with_a_row_of_buttons},
	{"Should offer a menu about what is under the pointer", should_offer_a_menu_about_what_is_under_the_pointer},
	{"Should offer the menu of the view under the pointer", should_offer_the_menu_of_the_view_under_the_pointer},
	{"Should take Tab round the window", should_take_tab_round_the_window},
	{"Should honor no-indexing for collection updates", should_honor_no_indexing_for_collection_updates},
	{"Should run a rename onto vacated names", should_run_a_rename_onto_vacated_names},
	{"Should recover canceled Rename sidecars as a group", should_recover_canceled_rename_sidecars_as_a_group},
	{"Should refuse a rename whose source changed since review",
     should_refuse_a_rename_whose_source_changed_since_review},
	{"Should not run a rename closed while releasing handles", should_not_run_a_rename_closed_while_releasing_handles},
	{"Should conclude a run with what it did and why", should_conclude_a_run_with_what_it_did_and_why},
	{"Should keep completed run results on source refresh", should_keep_completed_run_results_on_source_refresh},
	{"Should say while a review is still being worked out", should_say_while_a_review_is_still_being_worked_out},
	{"Should show every column a batch tool names", should_show_every_column_a_batch_tool_names},
	{"Should report a task as it goes", should_report_a_task_as_it_goes},
	{"Should start each Rename from columns that fit", should_start_each_rename_from_columns_that_fit},
	{"Should not convert over a destination changed since review",
     should_not_convert_over_a_destination_changed_since_review},
	{"Should convert to AVIF with its settings", should_convert_to_avif_with_its_settings},
	{"Should write metadata and dates in a batch", should_write_metadata_and_dates_in_a_batch},
	{"Should give files back when a batch run is dropped", should_give_files_back_when_a_batch_run_is_dropped},
	{"Issue #275: Should open Edit metadata with what the selection holds",
     should_open_edit_metadata_with_what_the_selection_holds},
	{"Should refuse Convert destination claimed during staged publication",
     should_refuse_convert_destination_claimed_during_staged_publication},
	{"Should refuse Convert replacement changed during staged publication",
     should_refuse_convert_replacement_changed_during_staged_publication},
	{"Should refuse Convert replacement locked during staged publication",
     should_refuse_convert_replacement_locked_during_staged_publication},
	{"Should restore a replaced sidecar when the rename fails",
     should_restore_a_replaced_sidecar_when_the_rename_fails},
	{"Should report batch Rename sidecar rollback survivor", should_report_batch_rename_sidecar_rollback_survivor},
	{"Should report batch Rename case-only recovery failure", should_report_batch_rename_case_only_recovery_failure},
	{"Should report singleton Rename case-only rollback failure",
     should_report_singleton_rename_case_only_rollback_failure},
	{"Should continue singleton Rename sidecar rollbacks after failure",
     should_continue_singleton_rename_sidecar_rollbacks_after_failure},
	{"Should run a case only rename", should_run_a_case_only_rename},
	{"Should run a singleton folder case only rename", should_run_a_singleton_folder_case_only_rename},
	{"Should round trip the environment mask", should_round_trip_the_environment_mask},
	{"Should retest the sidebar globe button when pointed at", should_retest_the_sidebar_globe_button_when_pointed_at},
	{"Should show the sidebar Faces button beside the switch and before previews",
     should_show_the_sidebar_faces_button_beside_the_switch_and_before_previews},
	{"Should pan year columns in the sidebar calendar", should_pan_year_columns_in_the_sidebar_calendar},
	{"Should fill the sidebar calendar with years", should_fill_the_sidebar_calendar_with_years},
	{"Should open a calendar month from the keyboard", should_open_a_calendar_month_from_the_keyboard},
	{"Should place sidebar and bar bubbles in screen coordinates",
     should_place_sidebar_and_bar_bubbles_in_screen_coordinates},
	{"Should hint the shortcut for the action under the pointer",
     should_hint_the_shortcut_for_the_action_under_the_pointer},
	{"Should wait for a still pointer before showing bubbles", should_wait_for_a_still_pointer_before_showing_bubbles},
	{"Should follow the pointer with fast hover bubbles", should_follow_pointer_with_fast_hover_bubbles},
	{"Should offer a view's own content only to its gestures", should_offer_a_view_s_own_content_only_to_its_gestures},
	{"Should Enable based on selection", should_enable_based_on_selection},
	{"Should keep the session changes in sight", should_keep_the_session_changes_in_sight},
	{"Should count copied items without their sidecars", should_count_copied_items_without_their_sidecars},
	{"Should leave the selection alone over empty space", should_leave_the_selection_alone_over_empty_space},
	{"Should target only visible items when filtered", should_target_only_visible_items_when_filtered},
	{"Should keep shuffle exclusive with sorting", should_keep_shuffle_exclusive_with_sorting},
	{"Should step over items that cannot play", should_step_over_items_that_cannot_play},
	{"Should stop at the first and last item when asked", should_stop_at_the_first_and_last_item_when_asked},
	{"Should land on what followed a removed set", should_land_on_what_followed_a_removed_set},
	{"Issue #265: Should land on a copy that stays after deleting copies",
     should_land_on_a_copy_that_stays_after_deleting_copies},
	{"Should remove deleted items in place", should_remove_deleted_items_in_place},
	{"Should give the files back however a delete ends", should_give_the_files_back_however_a_delete_ends},
	{"Should keep what a superseded open asked for", should_keep_what_a_superseded_open_asked_for},
	{"Issue #265: Should land Back on what followed a selection that has gone",
     should_land_back_on_what_followed_a_selection_that_has_gone},
	{"Should offer a slideshow only when something can play", should_offer_a_slideshow_only_when_something_can_play},
	{"Should move between sibling folders", should_move_between_sibling_folders},
	{"Should Rename", should_rename},
	{"Should not overwrite during rename", should_not_overwrite_during_rename},
	{"Should rename file case", should_rename_file_case},
	{"Should rollback rename when sidecar fails", should_rollback_rename_when_sidecar_fails},
	{"Should refuse file operations on a long sidecar list", should_refuse_file_operations_on_a_long_sidecar_list},
	{"Should detect original path", should_detect_original_path},
	{"Should toggle collection entry", should_toggle_collection_entry},
	{"Should leave out a collection folder that does not fit", should_leave_out_a_collection_folder_that_does_not_fit},
	{"Should keep collection folders across a restart", should_keep_collection_folders_across_a_restart},
	{"Should record crashes", should_record_crashes},
	{"Should record the files a crash report names", should_record_the_files_a_crash_report_names},
	{"Should record the crash files of this release line only",
     should_record_the_crash_files_of_this_release_line_only},
	{"Should say what a crash report may tell of the run", should_say_what_a_crash_report_may_tell_of_the_run},
	{"Should send a crash report once and remove it", should_send_a_crash_report_once_and_remove_it},
	{"Should read the report a run left and send it with its minidump",
     should_read_the_report_a_run_left_and_send_it_with_its_minidump},
	{"Should deflate as zlib inflates", should_deflate_as_zlib_inflates},
	{"Should anchor duplicate report sets", should_anchor_duplicate_report_sets},
	{"Should fail duplicate report command output errors", should_fail_duplicate_report_command_output_errors},
	{"Should resize bottom strip with horizontal splitter", should_resize_bottom_strip_with_horizontal_splitter},
};

const dd_test_suite df_test_app_2_suite = {
	"app_2",
	df_test_app_2_cases,
	sizeof df_test_app_2_cases / sizeof df_test_app_2_cases[0],
};
