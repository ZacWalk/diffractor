// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for application coordination (app*, view_* task views): command registration, what
// each view declares for the frame's bars and how a bar is arranged, input dispatch, settings
// persistence and the Options view that edits them, headless Movie batches and imports, and rename, import,
// sync and convert planning.

#include "app.h"
#include "app_commands.h"
#include "app_import_batch.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "app_util.h"
#include "av_player.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "model.h"
#include "model_dates.h"
#include "model_faces_book.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_index_internal.h"
#include "model_index_summary.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_search.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "util_interfaces.h"
#include "util_zip.h"
#include "view_batch.h"
#include "view_import.h"
#include "view_tags.h"

#include <stdio.h>
#include <string.h>

/* ---- Static helpers ------------------------------------------------------------------------------------------ */

static bool is_windows_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static dd_string join_path(dd_string folder, dd_string child, dd_slice_u8 out)
{
	const char sep = is_windows_semantics() ? '\\' : '/';
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s%c%.*s", (int)folder.len,
	                       folder.p != NULL ? (const char*)folder.p : "", sep, (int)child.len,
	                       child.p != NULL ? (const char*)child.p : "");
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string replace_extension(dd_string path, dd_string new_ext, dd_slice_u8 out)
{
	const dd_string ext = sys_path_extension(path);
	const size_t stem_len = path.len >= ext.len ? path.len - ext.len : path.len;
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s%.*s", (int)stem_len, path.p != NULL ? (const char*)path.p : "",
	                       (int)new_ext.len, new_ext.p != NULL ? (const char*)new_ext.p : "");
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static bool path_exists(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static void make_dir_recursive(dd_string path)
{
	sys_file_info fi;
	if (sys_path_info(path, &fi, NULL) == DD_OK && fi.kind == SYS_KIND_DIRECTORY)
	{
		return;
	}
	const dd_string parent = sys_path_folder(path);
	if (parent.len > 0 && parent.len < path.len)
	{
		make_dir_recursive(parent);
	}
	(void)sys_dir_create(path, NULL);
}

static void remove_tree(dd_string dir, int32_t depth)
{
	if (depth > 32)
	{
		return;
	}
	// The listing and child path buffers live on the heap: this recurses, so a stack copy per level is too large.
	struct
	{
		sys_dir_entry entries[32];
		uint8_t names[8192];
		uint8_t child_buf[DF_PATH_CAP];
	}* scratch = dd_alloc(df_alloc(), sizeof *scratch);
	if (scratch == NULL)
	{
		return;
	}
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(dir, &it, NULL) == DD_OK)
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
				const dd_string child = join_path(dir, scratch->entries[i].name,
				                                  dd_slice_of(scratch->child_buf, sizeof scratch->child_buf));
				if (scratch->entries[i].info.kind == SYS_KIND_DIRECTORY)
				{
					remove_tree(child, depth + 1);
				}
				else
				{
					(void)sys_path_set_attributes(child, 0, NULL);
					(void)sys_path_delete(child, NULL);
				}
			}
		}
		sys_dir_close(&it);
	}
	dd_free(df_alloc(), scratch, sizeof *scratch);
	(void)sys_path_set_attributes(dir, 0, NULL);
	(void)sys_dir_remove(dir, NULL);
}

static bool copy_file_local(dd_string src, dd_string dst, bool fail_if_exists)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 65536);
	sys_transfer_options opts;
	memset(&opts, 0, sizeof opts);
	opts.fail_if_exists = fail_if_exists;
	sys_transfer_result res = {0};
	const dd_status st = sys_copy_file(src, dst, &opts, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

static bool write_test_text(dd_string path, dd_string text)
{
	return df_test_write_file(path, dd_view_u8_make(text.p, text.len));
}

static dd_string read_test_text(dd_string path, df_array* buf)
{
	df_array_clear(buf);
	if (df_test_read_file(path, buf) != DD_OK)
	{
		return df_string_empty();
	}
	return dd_string_make(buf->p, buf->count);
}

static int64_t make_date_utc(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	const txt_day td = {year, month, day, hour, minute, second};
	return (int64_t)txt_date_from_day(td).intervals;
}

static bool load_item_into(df_index_state* index, dd_string path, bool load_thumb, df_item* out)
{
	const dd_string folder_path = sys_path_folder(path);
	const dd_string file_name = sys_path_file_name(path);
	const df_validate_folder_result vr = df_index_state_validate_folder(index, folder_path, true, sys_utc_now());
	if (vr.folder != NULL)
	{
		df_index_state_scan_item(index, vr.folder, path, load_thumb, load_thumb, false, false, df_item_key(path), false,
		                         df_files_file_type_from_name(file_name), false, false, false, NULL, 0);
		df_index_folder_release(vr.folder);
	}
	const df_index_folder* folder = df_index_items_find(&index->items, folder_path);
	if (folder == NULL)
	{
		return false;
	}
	const df_index_file* file = df_index_folder_find_file(folder, file_name);
	if (file == NULL)
	{
		df_index_folder_release(folder);
		return false;
	}
	df_item_init_file(out, folder, file);
	/* out->folder holds the retained reference from df_index_items_find; caller releases or passes to df_item_set_add. */
	return true;
}

static dd_status add_loaded_item(df_item_set* set, df_index_state* index, dd_string path, bool load_thumb)
{
	df_item item;
	if (!load_item_into(index, path, load_thumb, &item))
	{
		return DD_NOT_FOUND;
	}
	const dd_status s = df_item_set_add(set, &item);
	df_index_folder_release(item.folder);
	return s;
}

typedef struct recording_item_entry
{
	dd_string name; /* interned */
	df_item_status status;
} recording_item_entry;

typedef struct recording_status
{
	df_status_sink sink;
	df_array items; /* recording_item_entry */
	char completion[DF_MESSAGE_CAP];
	bool completed;
	bool canceled;
} recording_status;

static void rec_start_item(void* ctx, dd_string name)
{
	(void)ctx;
	(void)name;
}

static void rec_end_item(void* ctx, dd_string name, df_item_status status)
{
	recording_status* s = (recording_status*)ctx;
	recording_item_entry* e = (recording_item_entry*)df_array_push(&s->items);
	if (e != NULL)
	{
		e->name = df_intern(name);
		e->status = status;
	}
}

static bool rec_has_failures(void* ctx)
{
	const recording_status* s = (const recording_status*)ctx;
	for (size_t i = 0; i < s->items.count; ++i)
	{
		const recording_item_entry* e = (const recording_item_entry*)df_array_at(&s->items, i);
		if (e->status == DF_ITEM_FAIL)
		{
			return true;
		}
	}
	return false;
}

static void rec_abort(void* ctx, dd_string error_message)
{
	(void)ctx;
	(void)error_message;
}

static void rec_complete(void* ctx, dd_string message)
{
	recording_status* s = (recording_status*)ctx;
	if (s->completed)
	{
		return;
	}
	(void)df_text_copy(dd_slice_of((uint8_t*)s->completion, sizeof s->completion), message);
	s->completed = true;
}

static void rec_show_errors(void* ctx)
{
	(void)ctx;
}

static void rec_message(void* ctx, dd_string message, int64_t pos, int64_t total)
{
	(void)ctx;
	(void)message;
	(void)pos;
	(void)total;
}

static void rec_show_message(void* ctx, dd_string message)
{
	(void)ctx;
	(void)message;
}

static bool rec_is_canceled(void* ctx)
{
	const recording_status* s = (const recording_status*)ctx;
	return s->canceled;
}

static void rec_wait_for_complete(void* ctx)
{
	(void)ctx;
}

static void recording_status_init(recording_status* s)
{
	memset(s, 0, sizeof *s);
	df_array_init(&s->items, sizeof(recording_item_entry));
	s->sink.ctx = s;
	s->sink.start_item = rec_start_item;
	s->sink.end_item = rec_end_item;
	s->sink.has_failures = rec_has_failures;
	s->sink.abort = rec_abort;
	s->sink.complete = rec_complete;
	s->sink.show_errors = rec_show_errors;
	s->sink.message = rec_message;
	s->sink.show_message = rec_show_message;
	s->sink.is_canceled = rec_is_canceled;
	s->sink.wait_for_complete = rec_wait_for_complete;
}

static void recording_status_free(recording_status* s)
{
	df_array_free(&s->items);
}

static df_item_status recording_status_of(const recording_status* s, dd_string name)
{
	for (size_t i = 0; i < s->items.count; ++i)
	{
		const recording_item_entry* e = (const recording_item_entry*)df_array_at(&s->items, i);
		if (dd_string_eq(e->name, name))
		{
			return e->status;
		}
	}
	return DF_ITEM_CANCEL;
}

static df_folder_scan_item make_import_test_item(dd_string path, dd_string sidecars)
{
	sys_file_info fi;
	memset(&fi, 0, sizeof fi);
	(void)sys_path_info(path, &fi, NULL);

	df_folder_scan_item item;
	memset(&item, 0, sizeof item);
	item.folder = df_intern(sys_path_folder(path));
	item.item.name = df_interned_of(sys_path_file_name(path));
	item.item.file_modified = fi.modified;
	item.item.file_created = fi.created;
	item.item.size = fi.size;
	if (sidecars.len > 0)
	{
		item.item.metadata = df_item_metadata_empty();
		item.item.metadata.sidecars = df_interned_of(sidecars);
		item.item.has_metadata = true;
	}
	return item;
}

static const df_item* find_item_n(const df_view_state* s, int32_t n)
{
	int32_t count = 0;
	for (size_t gi = 0; gi < s->listing.groups.count; ++gi)
	{
		const df_item_group* g = (const df_item_group*)df_array_at(&s->listing.groups, gi);
		for (uint32_t ii = 0; ii < g->count; ++ii)
		{
			const df_item* item = df_listing_at_order(&s->listing, (size_t)g->first + ii);
			if (count == n)
			{
				return item;
			}
			count += 1;
		}
	}
	return NULL;
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

// Rolling a release back is ordinary, and the settings store is shared with the build rolled back
// to. An order it cannot name falls through its switches to a default, so the user silently loses
// the order they chose - which is exactly the user this release's migration just moved onto one.
static void should_store_an_order_an_older_build_can_read(dd_test* t)
{
	const df_group_by known_orders[] = {DF_GROUP_BY_FILE_TYPE,     DF_GROUP_BY_SIZE,   DF_GROUP_BY_DATE_CREATED,
	                                    DF_GROUP_BY_DATE_MODIFIED, DF_GROUP_BY_CAMERA, DF_GROUP_BY_FOLDER};
	for (size_t i = 0; i < sizeof known_orders / sizeof known_orders[0]; ++i)
	{
		const df_group_by order = known_orders[i];
		df_expect_i32_eq(t, (int32_t)order, (int32_t)df_group_order_older_builds_understand(order),
		                 "a known order is stored as itself", __FILE__, __LINE__);
	}

	// The one it does not is stood in for by the order that meant the same thing to it.
	df_expect_i32_eq(t, (int32_t)DF_GROUP_BY_DATE_CREATED,
	                 (int32_t)df_group_order_older_builds_understand(DF_GROUP_BY_DATE_ORIGINAL),
	                 "Original stands in as date created", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SORT_BY_DATE_CREATED,
	                 (int32_t)df_sort_order_older_builds_understand(DF_SORT_BY_DATE_ORIGINAL),
	                 "and the same for sorting", __FILE__, __LINE__);

	// A round trip through both keys returns the real order, stand-in or not.
	df_expect_i32_eq(t, (int32_t)DF_GROUP_BY_DATE_ORIGINAL,
	                 (int32_t)df_resolve_stored_group_order((uint32_t)df_group_order_older_builds_understand(
																DF_GROUP_BY_DATE_ORIGINAL),
	                                                        (uint32_t)DF_GROUP_BY_DATE_ORIGINAL, true),
	                 "the true order survives its own stand-in", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_GROUP_BY_CAMERA,
	                 (int32_t)df_resolve_stored_group_order((uint32_t)df_group_order_older_builds_understand(
																DF_GROUP_BY_CAMERA),
	                                                        (uint32_t)DF_GROUP_BY_CAMERA, true),
	                 "and so does an order needing none", __FILE__, __LINE__);

	// An older build knows only the plain key. When it has written one, that is the newer choice and
	// the stale extended value must not overrule it.
	df_expect_i32_eq(t, (int32_t)DF_GROUP_BY_CAMERA,
	                 (int32_t)df_resolve_stored_group_order((uint32_t)DF_GROUP_BY_CAMERA,
	                                                        (uint32_t)DF_GROUP_BY_DATE_ORIGINAL, true),
	                 "a choice made in the older build wins", __FILE__, __LINE__);

	// Upgrading for the first time: only the plain key exists.
	df_expect_i32_eq(t, (int32_t)DF_GROUP_BY_DATE_CREATED,
	                 (int32_t)df_resolve_stored_group_order((uint32_t)DF_GROUP_BY_DATE_CREATED, 0, false),
	                 "a store with no extended key answers with what it has", __FILE__, __LINE__);

	// A file's own Year, artist and genre are tags an older build groups by most nearly as albums and shows, and each
	// comes back as itself.
	const df_group_by tag_orders[] = {DF_GROUP_BY_YEAR, DF_GROUP_BY_ARTIST, DF_GROUP_BY_GENRE};
	for (size_t i = 0; i < sizeof tag_orders / sizeof tag_orders[0]; ++i)
	{
		const df_group_by order = tag_orders[i];
		const uint32_t plain = (uint32_t)df_group_order_older_builds_understand(order);
		df_expect_i32_eq(t, (int32_t)DF_GROUP_BY_ALBUM_SHOW, (int32_t)plain,
		                 "a collection's own tags stand in as album and show", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)order, (int32_t)df_resolve_stored_group_order(plain, (uint32_t)order, true),
		                 "and survive their stand-in", __FILE__, __LINE__);
	}
}

// Builds before 1.27.3 wrote the recent lists unquoted and the INI reader stripped a quote pair from
// each end, so an upgraded profile can hold an entry made of several paths glued by stray quotes.
// The value below is the shape a real profile was found holding.
static void should_drop_damaged_recent_entries(dd_test* t)
{
	struct
	{
		char buf[DF_MESSAGE_CAP];
		char search[DF_LINE_CAP];
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t ini_buf[DF_PATH_CAP];
		df_recent_state saved;
		df_recent_state loaded;
		uint8_t other_folder_buf[DF_PATH_CAP];
		uint8_t other_ini_buf[DF_PATH_CAP];
		char damaged_and_kept[DF_MESSAGE_CAP];
		df_recent_state recents;
		char expected_joined[DF_MESSAGE_CAP];
		char actual_joined[DF_MESSAGE_CAP];
		df_recent_state reread;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (fixture_scratch == NULL)
	{
		// DD_EXPECT records the failure. The explicit test lets the compiler see the NULL path ends here, because
		// an out-of-line DD_EXPECT returns an unknown bool and would leave the snprintf calls below a NULL buffer.
		(void)DD_EXPECT(t, fixture_scratch != NULL);
		return;
	}

	const char* root = is_windows_semantics() ? "C:\\Users\\someone\\" : "/home/someone/";

	(void)snprintf(fixture_scratch->buf, sizeof fixture_scratch->buf, "%sPictures\"' \"%sVideos", root, root);
	df_expect_bool_eq(t, true, df_recent_state_is_damaged_entry(df_cs(fixture_scratch->buf)),
	                  "a quote wedged inside a path is damage", __FILE__, __LINE__);

	const struct
	{
		const char* prefix;
		const char* root;
		const char* suffix;
	} healthy[] = {
		{"", root, "Pictures"},
		{"", root, "photos \"new york\""},
		{"\"", root, "My Photos\" beach"},
		{"", "", "Bob's \"party\""},
		{"", "", "@photo beach"},
		{"", root, "Photos loc:\"Boulder City\""},
		{"", root, "Photos -\"draft\""},
		{"", root, "Bob's photos tag:\"summer\""},
	};
	for (size_t i = 0; i < sizeof healthy / sizeof healthy[0]; ++i)
	{
		(void)snprintf(fixture_scratch->buf, sizeof fixture_scratch->buf, "%s%s%s", healthy[i].prefix, healthy[i].root,
		               healthy[i].suffix);
		df_expect_bool_eq(t, false, df_recent_state_is_damaged_entry(df_cs(fixture_scratch->buf)),
		                  "a real entry is kept", __FILE__, __LINE__);
	}

	const sys_settings_config cfg = {256, 32768, df_alloc()};
	const size_t store_bytes = sys_settings_size(&cfg);

	{
		// A folder-scoped search with a quoted term is ordinary recent text and must survive a restart.
		(void)snprintf(fixture_scratch->search, sizeof fixture_scratch->search, "%sPhotos loc:\"Boulder City\"", root);
		const dd_string search_folder = df_test_temps_next_folder(df_cs("ini-recent-search"),
		                                                          dd_slice_of(fixture_scratch->folder_buf,
		                                                                      sizeof fixture_scratch->folder_buf));
		const dd_string ini_path = join_path(search_folder, df_cs("settings.ini"),
		                                     dd_slice_of(fixture_scratch->ini_buf, sizeof fixture_scratch->ini_buf));

		uint8_t* block = (uint8_t*)dd_alloc(df_alloc(), store_bytes);
		if (!DD_EXPECT(t, block != NULL))
		{
			dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
			return;
		}
		sys_settings* store = NULL;
		if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(block, store_bytes), &cfg, ini_path, &store, NULL)))
		{
			dd_free(df_alloc(), block, store_bytes);
			dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
			return;
		}
		df_recent_state_init(&fixture_scratch->saved);
		df_recent_state_add(&fixture_scratch->saved, df_cs(fixture_scratch->search));
		df_recent_state_write(&fixture_scratch->saved, df_string_empty(), df_cs("recent_searches"), store);
		dd_free(df_alloc(), block, store_bytes);

		uint8_t* block2 = (uint8_t*)dd_alloc(df_alloc(), store_bytes);
		if (!DD_EXPECT(t, block2 != NULL))
		{
			dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
			return;
		}
		sys_settings* store2 = NULL;
		if (DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(block2, store_bytes), &cfg, ini_path, &store2, NULL)))
		{
			df_recent_state_init(&fixture_scratch->loaded);
			df_recent_state_read(&fixture_scratch->loaded, df_string_empty(), df_cs("recent_searches"), store2);
			df_expect_size_eq(t, 1, fixture_scratch->loaded.count, "the quoted search is reloaded", __FILE__, __LINE__);
			if (fixture_scratch->loaded.count > 0)
			{
				df_expect_text_ieq(t, df_cs(fixture_scratch->search), fixture_scratch->loaded.items[0],
				                   "and reloaded exactly", __FILE__, __LINE__);
			}
		}
		dd_free(df_alloc(), block2, store_bytes);
	}

	const dd_string settings_folder = df_test_temps_next_folder(df_cs("ini-recent"),
	                                                            dd_slice_of(fixture_scratch->other_folder_buf,
	                                                                        sizeof fixture_scratch->other_folder_buf));
	const dd_string ini_path = join_path(settings_folder, df_cs("settings.ini"),
	                                     dd_slice_of(fixture_scratch->other_ini_buf,
	                                                 sizeof fixture_scratch->other_ini_buf));

	uint8_t* block = (uint8_t*)dd_alloc(df_alloc(), store_bytes);
	if (!DD_EXPECT(t, block != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	sys_settings* settings = NULL;
	if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(block, store_bytes), &cfg, ini_path, &settings, NULL)))
	{
		dd_free(df_alloc(), block, store_bytes);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	(void)snprintf(fixture_scratch->damaged_and_kept, sizeof fixture_scratch->damaged_and_kept,
	               "%sPictures\"' \"%sVideos\" \"%sMusic\" \"%sOneDrive - Work\\Desktop\" '\"%sDownloads %sKept", root,
	               root, root, root, root, root);
	sys_settings_set_text(settings, df_string_empty(), df_cs("recent_searches"),
	                      df_cs(fixture_scratch->damaged_and_kept));

	(void)snprintf(fixture_scratch->buf, sizeof fixture_scratch->buf, "'\"%sDownloads", root);
	df_expect_bool_eq(t, true, df_recent_state_is_damaged_entry(df_cs(fixture_scratch->buf)),
	                  "stray quotes leading a path are damage", __FILE__, __LINE__);

	df_recent_state_init(&fixture_scratch->recents);
	df_recent_state_read(&fixture_scratch->recents, df_string_empty(), df_cs("recent_searches"), settings);

	(void)snprintf(fixture_scratch->expected_joined, sizeof fixture_scratch->expected_joined,
	               "%sVideos|%sMusic|%sOneDrive - Work\\Desktop|%sKept", root, root, root, root);

	fixture_scratch->actual_joined[0] = '\0';
	for (size_t i = 0; i < fixture_scratch->recents.count; ++i)
	{
		if (i > 0)
		{
			(void)df_text_append(dd_slice_of((uint8_t*)fixture_scratch->actual_joined,
			                                 sizeof fixture_scratch->actual_joined),
			                     df_cs("|"));
		}
		(void)df_text_append(dd_slice_of((uint8_t*)fixture_scratch->actual_joined,
		                                 sizeof fixture_scratch->actual_joined),
		                     fixture_scratch->recents.items[i]);
	}
	df_expect_text_ieq(t, df_cs(fixture_scratch->expected_joined), df_cs(fixture_scratch->actual_joined),
	                   "exactly the readable entries load, in order", __FILE__, __LINE__);

	df_recent_state_write(&fixture_scratch->recents, df_string_empty(), df_cs("recent_searches"), settings);
	df_recent_state_init(&fixture_scratch->reread);
	df_recent_state_read(&fixture_scratch->reread, df_string_empty(), df_cs("recent_searches"), settings);

	bool same = fixture_scratch->recents.count == fixture_scratch->reread.count;
	for (size_t i = 0; same && i < fixture_scratch->recents.count; ++i)
	{
		if (!dd_string_eq(fixture_scratch->recents.items[i], fixture_scratch->reread.items[i]))
		{
			same = false;
		}
	}
	df_expect_bool_eq(t, true, same, "the cleaned list round-trips", __FILE__, __LINE__);
	dd_free(df_alloc(), block, store_bytes);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_rename_with_substitutions(dd_test* t)
{
	struct
	{
		df_index_state index;
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_index_state_init(&fixture_scratch->index, df_test_locations());

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string src_path = join_path(test_dir, df_cs("Test.jpg"),
	                                     dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));

	const dd_string save_path_1 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->p1_buf,
	                                                                                 sizeof fixture_scratch->p1_buf));
	const dd_string save_path_2 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->p2_buf,
	                                                                                 sizeof fixture_scratch->p2_buf));

	copy_file_local(src_path, save_path_1, false);

	df_item test_item;
	if (!DD_EXPECT(t, load_item_into(&fixture_scratch->index, save_path_1, false, &test_item)))
	{
		df_index_state_free(&fixture_scratch->index);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	const dd_string p2_name = sys_path_file_name(save_path_2);
	const dd_string p2_ext = sys_path_extension(p2_name);
	const dd_string p2_stem = dd_string_make(p2_name.p, p2_name.len - p2_ext.len);
	const df_file_op_result res = df_item_rename(&test_item, &fixture_scratch->index, p2_stem);
	df_expect_bool_eq(t, true, df_file_op_result_success(&res), "can rename", __FILE__, __LINE__);
	df_expect_text_ieq(t, p2_name, test_item.name, "renamed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(save_path_2), "renamed exists", __FILE__, __LINE__);
	df_index_folder_release(test_item.folder);

	df_item reloaded;
	if (DD_EXPECT(t, load_item_into(&fixture_scratch->index, save_path_2, false, &reloaded)))
	{
		df_expect_text_ieq(t, p2_name, reloaded.name, "index finds renamed item", __FILE__, __LINE__);
		df_index_folder_release(reloaded.folder);
	}

	df_index_state_free(&fixture_scratch->index);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_format_rename(dd_test* t)
{
	uint8_t buf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs("photo-005"),
	                   df_format_sequence(df_cs("original"), df_cs("photo-###"), 5, dd_slice_of(buf, sizeof buf)),
	                   "sequence format", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("photo-042"),
	                   df_format_sequence(df_cs("original"), df_cs("photo-###"), 42, dd_slice_of(buf, sizeof buf)),
	                   "sequence zero pad", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("photo-1000"),
	                   df_format_sequence(df_cs("original"), df_cs("photo-###"), 1000, dd_slice_of(buf, sizeof buf)),
	                   "sequence does not truncate", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("trip-0001"),
	                   df_format_sequence(df_cs("original"), df_cs("trip-####"), 1, dd_slice_of(buf, sizeof buf)),
	                   "four digit sequence", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("riginal"),
	                   df_format_sequence(df_cs("original"), df_cs("???????"), 0, dd_slice_of(buf, sizeof buf)),
	                   "question mark substitution", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("al-file"),
	                   df_format_sequence(df_cs("original"), df_cs("\?\?-file"), 0, dd_slice_of(buf, sizeof buf)),
	                   "mixed question mark substitution", __FILE__, __LINE__);
	// Typed below zero, a start number has no digits to give: each one taken from it was a byte from
	// before the digit table.
	df_expect_text_ieq(t, df_cs("photo-000"),
	                   df_format_sequence(df_cs("original"), df_cs("photo-###"), -3, dd_slice_of(buf, sizeof buf)),
	                   "a negative start counts from zero", __FILE__, __LINE__);
}

// The TV template renders as release names and media servers write them: two-digit seasons and episodes, and
// E00 for a special. It used to render Chernobyl.S1EUnknown.
static void should_rename_episodes_with_padded_numbers(dd_test* t)
{
	uint8_t buf[DF_LINE_CAP];

	df_item_metadata episode = df_item_metadata_empty();
	df_test_set_detail(&episode, show, df_interned_of(df_cs("Chernobyl")));
	episode.title = df_interned_of(df_cs("Please Remain Calm"));
	df_test_set_detail(&episode, season, 1);
	df_test_set_detail(&episode, episode, df_number_pair(5, 0));
	df_expect_text_ieq(t, df_cs("Chernobyl.S01E05.Please Remain Calm"),
	                   df_replace_tokens(df_cs("{show}.S{season}E{episode}.{title}"), &episode, df_cs("original"), 0,
	                                     dd_slice_of(buf, sizeof buf)),
	                   "an episode", __FILE__, __LINE__);

	df_item_metadata special = episode;
	df_test_set_detail(&special, season, 3);
	df_test_set_detail(&special, episode, df_number_pair(0, 0));
	special.is_special = true;
	df_expect_text_ieq(t, df_cs("Chernobyl.S03E00.Please Remain Calm"),
	                   df_replace_tokens(df_cs("{show}.S{season}E{episode}.{title}"), &special, df_cs("original"), 0,
	                                     dd_slice_of(buf, sizeof buf)),
	                   "a special", __FILE__, __LINE__);

	df_item_metadata film = df_item_metadata_empty();
	film.title = df_interned_of(df_cs("Dont Look Up"));
	film.year = 2021;
	df_expect_text_ieq(t, df_cs("Dont Look Up (2021)"),
	                   df_replace_tokens(df_cs("{title} ({year})"), &film, df_cs("original"), 0,
	                                     dd_slice_of(buf, sizeof buf)),
	                   "a film", __FILE__, __LINE__);
}

static void should_rename_name_token_without_extension(dd_test* t)
{
	df_index_state index;
	df_index_state_init(&index, df_test_locations());

	uint8_t test_dir_buf[DF_PATH_CAP];
	const dd_string test_dir = df_test_files_folder(dd_slice_of(test_dir_buf, sizeof test_dir_buf));
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src_path = join_path(test_dir, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));

	df_item_set items;
	df_item_set_init(&items);
	(void)add_loaded_item(&items, &index, src_path, false);

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames(&items, df_cs("{name}-edited"), 1, DF_COLLISION_BLOCK_RUN, &renames)))
	{
		df_expect_u64_eq(t, 1, (uint64_t)renames.count, "one rename planned", __FILE__, __LINE__);
		if (renames.count > 0)
		{
			const df_rename_item* r = (const df_rename_item*)df_array_at(&renames, 0);
			df_expect_text_ieq(t, df_cs("Test-edited"), r->new_name, "name token excludes extension", __FILE__,
			                   __LINE__);
		}
	}

	df_rename_items_free(&renames);
	df_item_set_free(&items);
	df_index_state_free(&index);
}

static void should_reject_unusable_rename_targets(dd_test* t)
{
	df_index_state index;
	df_index_state_init(&index, df_test_locations());

	uint8_t test_dir_buf[DF_PATH_CAP];
	const dd_string test_dir = df_test_files_folder(dd_slice_of(test_dir_buf, sizeof test_dir_buf));
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src_path = join_path(test_dir, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));

	df_item_set items;
	df_item_set_init(&items);
	(void)add_loaded_item(&items, &index, src_path, false);

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));

	(void)df_calc_item_renames(&items, df_string_empty(), 1, DF_COLLISION_BLOCK_RUN, &renames);
	df_expect_bool_eq(t, false,
	                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
	                  "an empty template names nothing", __FILE__, __LINE__);
	df_rename_items_free(&renames);

	if (is_windows_semantics())
	{
		// Windows drops a trailing space, so the file would not carry the name the preview shows, and a
		// device name is not a file at all. Neither is true of a filesystem that takes the name as given.
		(void)df_calc_item_renames(&items, df_cs("photo "), 1, DF_COLLISION_BLOCK_RUN, &renames);
		if (renames.count > 0)
		{
			const df_rename_item* r = (const df_rename_item*)df_array_at(&renames, 0);
			df_expect_text_ieq(t, df_cs("photo "), r->new_name, "the preview shows the template result", __FILE__,
			                   __LINE__);
		}
		df_expect_bool_eq(t, false,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
		                  "a trailing space is rejected", __FILE__, __LINE__);
		df_rename_items_free(&renames);

		(void)df_calc_item_renames(&items, df_cs("con"), 1, DF_COLLISION_BLOCK_RUN, &renames);
		df_expect_bool_eq(t, false,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
		                  "a reserved device name is rejected", __FILE__, __LINE__);
		df_rename_items_free(&renames);
	}

	(void)df_calc_item_renames(&items, df_cs("photo"), 1, DF_COLLISION_BLOCK_RUN, &renames);
	df_expect_bool_eq(t, true,
	                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
	                  "an ordinary name is still accepted", __FILE__, __LINE__);
	df_rename_items_free(&renames);

	df_item_set_free(&items);
	df_index_state_free(&index);
}

static void should_reject_duplicate_rename_targets(dd_test* t)
{
	struct
	{
		df_index_state index;
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t s1_buf[DF_PATH_CAP];
		uint8_t s2_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_index_state_init(&fixture_scratch->index, df_test_locations());

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string s1 = join_path(test_dir, df_cs("Test.jpg"),
	                               dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf));
	const dd_string s2 = join_path(test_dir, df_cs("Small.jpg"),
	                               dd_slice_of(fixture_scratch->s2_buf, sizeof fixture_scratch->s2_buf));

	df_item_set items;
	df_item_set_init(&items);
	(void)add_loaded_item(&items, &fixture_scratch->index, s1, false);
	(void)add_loaded_item(&items, &fixture_scratch->index, s2, false);

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames(&items, df_cs("same"), 1, DF_COLLISION_BLOCK_RUN, &renames)))
	{
		df_expect_bool_eq(t, false,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
		                  "duplicate rename targets rejected", __FILE__, __LINE__);
		if (renames.count >= 2)
		{
			const df_rename_item* first = (const df_rename_item*)df_array_at(&renames, 0);
			const df_rename_item* last = (const df_rename_item*)df_array_at(&renames, renames.count - 1);
			df_expect_bool_eq(t, false, first->valid, "first duplicate target invalid", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, last->valid, "second duplicate target invalid", __FILE__, __LINE__);
		}
	}

	df_rename_items_free(&renames);
	df_item_set_free(&items);
	df_index_state_free(&fixture_scratch->index);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void make_rename_sources(dd_string root, const char* const* names, size_t count, df_array* out_sources)
{
	static const uint8_t contents[] = {1};
	df_array_init(out_sources, sizeof(df_rename_source));
	for (size_t i = 0; i < count; ++i)
	{
		char fname[DF_NAME_CAP];
		(void)snprintf(fname, sizeof fname, "%s.jpg", names[i]);
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = join_path(root, df_cs(fname), dd_slice_of(path_buf, sizeof path_buf));
		(void)df_test_write_file(path, dd_view_u8_make(contents, sizeof contents));

		df_rename_source* src = (df_rename_source*)df_array_push(out_sources);
		if (src != NULL)
		{
			src->source = df_intern(path);
			src->original_name = df_intern(df_cs(names[i]));
			df_array_init(&src->sidecars, sizeof(dd_string));
		}
	}
}

static void should_plan_the_default_rename_template(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		df_index_state index;
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t jpg_src_buf[DF_PATH_CAP];
		uint8_t xmp_src_buf[DF_PATH_CAP];
		uint8_t with_sc_buf[DF_PATH_CAP];
		uint8_t with_sc_xmp_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-default"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	static const char* const names[] = {"alpha", "beta", "gamma"};

	df_array sources;
	make_rename_sources(root, names, 3, &sources);

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)sources.p,
	                                                                              sources.count},
	                                                      df_cs("Item ###"), 1, DF_COLLISION_BLOCK_RUN, &renames)))
	{
		df_expect_size_eq(t, 3, renames.count, "one row per item", __FILE__, __LINE__);
		if (renames.count > 0)
		{
			const df_rename_item* r0 = (const df_rename_item*)df_array_at(&renames, 0);
			df_expect_text_ieq(t, df_cs("Item 001"), r0->new_name, "first row uses the start sequence", __FILE__,
			                   __LINE__);
			df_expect_bool_eq(t, false, r0->collides, "a free destination does not collide", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, r0->valid, "a free destination is valid", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
		                  "the default template can run", __FILE__, __LINE__);
	}
	df_rename_items_free(&renames);

	df_index_state_init(&fixture_scratch->index, df_test_locations());

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string jpg_src = join_path(test_dir, df_cs("Test.jpg"),
	                                    dd_slice_of(fixture_scratch->jpg_src_buf, sizeof fixture_scratch->jpg_src_buf));
	const dd_string xmp_src = join_path(test_dir, df_cs("IMG_0604.xmp"),
	                                    dd_slice_of(fixture_scratch->xmp_src_buf, sizeof fixture_scratch->xmp_src_buf));

	const dd_string with_sidecar = join_path(root, df_cs("with-sidecar.jpg"),
	                                         dd_slice_of(fixture_scratch->with_sc_buf,
	                                                     sizeof fixture_scratch->with_sc_buf));
	const dd_string with_sidecar_xmp = replace_extension(with_sidecar, df_cs(".xmp"),
	                                                     dd_slice_of(fixture_scratch->with_sc_xmp_buf,
	                                                                 sizeof fixture_scratch->with_sc_xmp_buf));
	copy_file_local(jpg_src, with_sidecar, false);
	copy_file_local(xmp_src, with_sidecar_xmp, false);

	df_item_set items;
	df_item_set_init(&items);
	for (size_t i = 0; i < sources.count; ++i)
	{
		const df_rename_source* s = (const df_rename_source*)df_array_at(&sources, i);
		(void)add_loaded_item(&items, &fixture_scratch->index, s->source, false);
	}
	(void)add_loaded_item(&items, &fixture_scratch->index, with_sidecar, false);

	df_array item_renames;
	df_array_init(&item_renames, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames(&items, df_cs("Item ###"), 1, DF_COLLISION_BLOCK_RUN, &item_renames)))
	{
		df_expect_size_eq(t, 4, item_renames.count, "one row per indexed item", __FILE__, __LINE__);
		for (size_t i = 0; i < item_renames.count; ++i)
		{
			const df_rename_item* r = (const df_rename_item*)df_array_at(&item_renames, i);
			df_expect_bool_eq(t, true, r->valid, "indexed item is valid", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true,
		                  df_can_rename_items(
							  (df_rename_item_view){(const df_rename_item*)item_renames.p, item_renames.count}),
		                  "indexed items can run the default template", __FILE__, __LINE__);
	}

	df_rename_items_free(&item_renames);
	df_item_set_free(&items);
	df_index_state_free(&fixture_scratch->index);
	df_rename_sources_free(&sources);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_rename_a_set_onto_names_it_is_vacating(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-rotate"), dd_slice_of(root_buf, sizeof root_buf));
	static const char* const names[] = {"Item 003", "Item 002", "Item 001"};

	df_array sources;
	make_rename_sources(root, names, 3, &sources);

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)sources.p,
	                                                                              sources.count},
	                                                      df_cs("Item ###"), 1, DF_COLLISION_BLOCK_RUN, &renames)))
	{
		const df_rename_item_view view = {(const df_rename_item*)renames.p, renames.count};
		df_expect_bool_eq(t, true, df_can_rename_items(view), "a set may be renamed onto its own names", __FILE__,
		                  __LINE__);
		df_expect_i32_eq(t, 0, df_count_rename_collisions(view, DF_COLLISION_BLOCK_RUN), "no row collides", __FILE__,
		                 __LINE__);
	}
	df_rename_items_free(&renames);
	df_rename_sources_free(&sources);

	// A case-only rename frees nothing, so a second row cannot be cleared to take that name.
	static const char* const only_name[] = {"only"};
	df_array shadowed;
	make_rename_sources(root, only_name, 1, &shadowed);
	df_array case_only;
	df_array_init(&case_only, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)shadowed.p,
	                                                                              shadowed.count},
	                                                      df_cs("ONLY"), 1, DF_COLLISION_BLOCK_RUN, &case_only)))
	{
		df_expect_bool_eq(t, true,
		                  df_can_rename_items(
							  (df_rename_item_view){(const df_rename_item*)case_only.p, case_only.count}),
		                  "a case-only rename is not a collision", __FILE__, __LINE__);
	}
	df_rename_items_free(&case_only);
	df_rename_sources_free(&shadowed);
}

// Rename used to revalidate by existence alone. A source replaced between the review and the run was
// then moved under a name chosen for content the user never saw, and under Replace a destination
// that had become a different file was written over. The plan records the identity the run is held
// to, which is the same test Sync makes.
static void should_record_rename_identity(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-identity"), dd_slice_of(root_buf, sizeof root_buf));
	static const char* const names[] = {"alpha"};
	df_array sources;
	make_rename_sources(root, names, 1, &sources);

	uint8_t occ_buf[DF_PATH_CAP];
	const dd_string occupied = join_path(root, df_cs("renamed.jpg"), dd_slice_of(occ_buf, sizeof occ_buf));
	static const uint8_t b123[] = {1, 2, 3};
	(void)df_test_write_file(occupied, dd_view_u8_make(b123, sizeof b123));

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));
	if (!DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)sources.p,
	                                                                               sources.count},
	                                                       df_cs("renamed"), 1, DF_COLLISION_REPLACE, &renames)))
	{
		df_rename_items_free(&renames);
		df_rename_sources_free(&sources);
		return;
	}
	df_expect_size_eq(t, 1, renames.count, "one row", __FILE__, __LINE__);
	if (renames.count > 0)
	{
		const df_rename_item* row = (const df_rename_item*)df_array_at(&renames, 0);
		df_expect_bool_eq(t, true, row->source_attributes.kind == SYS_KIND_FILE && row->source_attributes.size > 0,
		                  "the source identity was recorded", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, row->destination_exists, "so was the destination the row will replace", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true,
		                  df_unchanged_since_analysis(row->source, row->source_attributes.modified,
		                                              row->source_attributes.size),
		                  "an untouched source still matches the review", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  df_unchanged_since_analysis(row->destination, row->destination_attributes.modified,
		                                              row->destination_attributes.size),
		                  "and so does an untouched destination", __FILE__, __LINE__);

		// Both paths still exist, which is all the run used to ask. Only the recorded identity says the
		// content behind them is no longer what was reviewed.
		static const uint8_t b12345[] = {1, 2, 3, 4, 5};
		static const uint8_t b9[] = {9};
		(void)df_test_write_file(row->source, dd_view_u8_make(b12345, sizeof b12345));
		(void)df_test_write_file(row->destination, dd_view_u8_make(b9, sizeof b9));

		df_expect_bool_eq(t, true, path_exists(row->source), "the source path is still occupied", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists(row->destination), "and so is the destination path", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  df_unchanged_since_analysis(row->source, row->source_attributes.modified,
		                                              row->source_attributes.size),
		                  "a rewritten source no longer matches the review", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  df_unchanged_since_analysis(row->destination, row->destination_attributes.modified,
		                                              row->destination_attributes.size),
		                  "nor does a destination that became another file", __FILE__, __LINE__);
	}

	df_rename_items_free(&renames);
	df_rename_sources_free(&sources);
}

static void should_cascade_skipped_rename_rows(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("rename-cascade"), dd_slice_of(root_buf, sizeof root_buf));
	// Item 001 is not part of the plan, so the row that wants it can only be skipped - which leaves
	// Item 002 where it is, so the row that was cleared to take Item 002 has to be skipped too.
	static const char* const occ_names[] = {"Item 001"};
	static const char* const src_names[] = {"Item 002", "beta"};
	df_array occupied;
	df_array sources;
	make_rename_sources(root, occ_names, 1, &occupied);
	make_rename_sources(root, src_names, 2, &sources);

	df_array renames;
	df_array_init(&renames, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)sources.p,
	                                                                              sources.count},
	                                                      df_cs("Item ###"), 1, DF_COLLISION_SKIP, &renames)))
	{
		if (renames.count >= 2)
		{
			const df_rename_item* first = (const df_rename_item*)df_array_at(&renames, 0);
			const df_rename_item* last = (const df_rename_item*)df_array_at(&renames, renames.count - 1);
			df_expect_bool_eq(t, true, first->skipped, "the blocked row is skipped", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, last->skipped, "the row waiting on it is skipped too", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, false,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renames.p, renames.count}),
		                  "a plan that would write nothing cannot run", __FILE__, __LINE__);
	}

	df_rename_items_free(&renames);
	df_rename_sources_free(&sources);
	df_rename_sources_free(&occupied);
}

static void should_group_rename_sidecar_collisions(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t sc_buf[DF_PATH_CAP];
		uint8_t ren_xmp_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-sidecar"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string source = join_path(root, df_cs("photo.jpg"),
	                                   dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string sidecar = join_path(root, df_cs("photo.xmp"),
	                                    dd_slice_of(fixture_scratch->sc_buf, sizeof fixture_scratch->sc_buf));
	const dd_string ren_xmp = join_path(root, df_cs("renamed.xmp"),
	                                    dd_slice_of(fixture_scratch->ren_xmp_buf, sizeof fixture_scratch->ren_xmp_buf));
	static const uint8_t contents[] = {1};
	(void)df_test_write_file(source, dd_view_u8_make(contents, sizeof contents));
	(void)df_test_write_file(sidecar, dd_view_u8_make(contents, sizeof contents));
	(void)df_test_write_file(ren_xmp, dd_view_u8_make(contents, sizeof contents));

	df_rename_source item;
	memset(&item, 0, sizeof item);
	item.source = df_intern(source);
	item.original_name = df_intern(df_cs("photo"));
	df_array_init(&item.sidecars, sizeof(dd_string));
	dd_string* sc = (dd_string*)df_array_push(&item.sidecars);
	if (sc != NULL)
	{
		*sc = df_intern(sidecar);
	}

	df_array blocked;
	df_array_init(&blocked, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){&item, 1}, df_cs("renamed"), 1,
	                                                      DF_COLLISION_BLOCK_RUN, &blocked)))
	{
		df_expect_bool_eq(t, false,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)blocked.p, blocked.count}),
		                  "sidecar collision blocks whole rename", __FILE__, __LINE__);
	}
	df_rename_items_free(&blocked);

	df_array renamed;
	df_array_init(&renamed, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){&item, 1}, df_cs("renamed"), 1,
	                                                      DF_COLLISION_AUTO_RENAME, &renamed)))
	{
		df_expect_bool_eq(t, true,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)renamed.p, renamed.count}),
		                  "sidecar collision can auto-rename whole group", __FILE__, __LINE__);
		if (renamed.count > 0)
		{
			const df_rename_item* r = (const df_rename_item*)df_array_at(&renamed, 0);
			df_expect_text_ieq(t, df_cs("renamed (2).jpg"), sys_path_file_name(r->destination),
			                   "primary uses shared suffix", __FILE__, __LINE__);
			if (r->sidecars.count > 0)
			{
				const df_rename_sidecar* rs = (const df_rename_sidecar*)df_array_at(&r->sidecars, 0);
				df_expect_text_ieq(t, df_cs("renamed (2).xmp"), sys_path_file_name(rs->destination),
				                   "sidecar uses shared suffix", __FILE__, __LINE__);
			}
		}
	}
	df_rename_items_free(&renamed);
	df_array_free(&item.sidecars);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A video's subtitles name their language, and whether they are forced, after its name. Moved with it, each keeps
// what it adds, so two subtitles with one extension never meet on one name; and a new name with a dot keeps all of it.
static void should_rename_subtitles_with_their_language(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t vid_buf[DF_PATH_CAP];
		uint8_t en_buf[DF_PATH_CAP];
		uint8_t fo_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t out_buf[DF_PATH_CAP];
		uint8_t p1[DF_PATH_CAP];
		uint8_t p2[DF_PATH_CAP];
		uint8_t p3[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-subtitles"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	static const uint8_t contents[] = {1};
	const dd_string video = join_path(root, df_cs("Movie.mkv"),
	                                  dd_slice_of(fixture_scratch->vid_buf, sizeof fixture_scratch->vid_buf));
	const dd_string english = join_path(root, df_cs("Movie.en.srt"),
	                                    dd_slice_of(fixture_scratch->en_buf, sizeof fixture_scratch->en_buf));
	const dd_string forced = join_path(root, df_cs("Movie.English.forced.srt"),
	                                   dd_slice_of(fixture_scratch->fo_buf, sizeof fixture_scratch->fo_buf));
	(void)df_test_write_file(video, dd_view_u8_make(contents, sizeof contents));
	(void)df_test_write_file(english, dd_view_u8_make(contents, sizeof contents));
	(void)df_test_write_file(forced, dd_view_u8_make(contents, sizeof contents));

	df_rename_source item;
	memset(&item, 0, sizeof item);
	item.source = df_intern(video);
	item.original_name = df_intern(df_cs("Movie"));
	df_array_init(&item.sidecars, sizeof(dd_string));
	dd_string* s0 = (dd_string*)df_array_push(&item.sidecars);
	dd_string* s1 = (dd_string*)df_array_push(&item.sidecars);
	if (s0 != NULL)
	{
		*s0 = df_intern(english);
	}
	if (s1 != NULL)
	{
		*s1 = df_intern(forced);
	}

	df_array plan;
	df_array_init(&plan, sizeof(df_rename_item));
	if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){&item, 1}, df_cs("Film"), 1,
	                                                      DF_COLLISION_BLOCK_RUN, &plan)))
	{
		df_expect_bool_eq(t, true,
		                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)plan.p, plan.count}),
		                  "the subtitles do not meet on one name", __FILE__, __LINE__);
		const df_rename_item* r = plan.count > 0 ? (const df_rename_item*)df_array_at(&plan, 0) : NULL;
		df_expect_size_eq(t, 2, r != NULL ? r->sidecars.count : 0, "both move with the video", __FILE__, __LINE__);
		if (r != NULL && r->sidecars.count == 2)
		{
			const df_rename_sidecar* sc0 = (const df_rename_sidecar*)df_array_at(&r->sidecars, 0);
			const df_rename_sidecar* sc1 = (const df_rename_sidecar*)df_array_at(&r->sidecars, 1);
			df_expect_text_ieq(t, df_cs("Film.en.srt"), sys_path_file_name(sc0->destination), "each keeps its language",
			                   __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("Film.English.forced.srt"), sys_path_file_name(sc1->destination),
			                   "and that it is forced", __FILE__, __LINE__);
		}
	}
	df_rename_items_free(&plan);
	df_array_free(&item.sidecars);

	const dd_string the_film = join_path(root, df_cs("The.Film.mkv"),
	                                     dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	const dd_string moved_sub = df_moved_sidecar_path(video, the_film, english,
	                                                  dd_slice_of(fixture_scratch->out_buf,
	                                                              sizeof fixture_scratch->out_buf));
	df_expect_text_ieq(t, df_cs("The.Film.en.srt"), sys_path_file_name(moved_sub),
	                   "a new name with a dot keeps all of it", __FILE__, __LINE__);

	const dd_string cr2 = join_path(root, df_cs("IMG_1.CR2"),
	                                dd_slice_of(fixture_scratch->p1, sizeof fixture_scratch->p1));
	const dd_string new_cr2 = join_path(root, df_cs("New.CR2"),
	                                    dd_slice_of(fixture_scratch->p2, sizeof fixture_scratch->p2));
	const dd_string other_xmp = join_path(root, df_cs("Other.xmp"),
	                                      dd_slice_of(fixture_scratch->p3, sizeof fixture_scratch->p3));
	const dd_string moved_other = df_moved_sidecar_path(cr2, new_cr2, other_xmp,
	                                                    dd_slice_of(fixture_scratch->out_buf,
	                                                                sizeof fixture_scratch->out_buf));
	df_expect_text_ieq(t, df_cs("New.xmp"), sys_path_file_name(moved_other),
	                   "a sidecar named for another file keeps only its extension", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A RAW and the camera's JPEG share a sidecar by name, and both rows moved it: the second move failed
// its row, or with the JPEG first the RAW's metadata went to the JPEG's new name.
static void should_rename_a_shared_sidecar_with_the_raw_that_reads_it(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t sc_buf[DF_PATH_CAP];
		uint8_t cr2_buf[DF_PATH_CAP];
		uint8_t jpg_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("rename-shared-sidecar"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string sidecar = join_path(root, df_cs("IMG_1.xmp"),
	                                    dd_slice_of(fixture_scratch->sc_buf, sizeof fixture_scratch->sc_buf));
	const dd_string cr2_path = join_path(root, df_cs("IMG_1.CR2"),
	                                     dd_slice_of(fixture_scratch->cr2_buf, sizeof fixture_scratch->cr2_buf));
	const dd_string jpg_path = join_path(root, df_cs("IMG_1.JPG"),
	                                     dd_slice_of(fixture_scratch->jpg_buf, sizeof fixture_scratch->jpg_buf));
	static const uint8_t contents[] = {1};
	(void)df_test_write_file(cr2_path, dd_view_u8_make(contents, sizeof contents));
	(void)df_test_write_file(jpg_path, dd_view_u8_make(contents, sizeof contents));
	(void)df_test_write_file(sidecar, dd_view_u8_make(contents, sizeof contents));

	df_rename_source raw;
	memset(&raw, 0, sizeof raw);
	raw.source = df_intern(cr2_path);
	raw.original_name = df_intern(df_cs("IMG_1"));
	df_array_init(&raw.sidecars, sizeof(dd_string));
	*(dd_string*)df_array_push(&raw.sidecars) = df_intern(sidecar);

	df_rename_source jpeg;
	memset(&jpeg, 0, sizeof jpeg);
	jpeg.source = df_intern(jpg_path);
	jpeg.original_name = raw.original_name;
	df_array_init(&jpeg.sidecars, sizeof(dd_string));
	*(dd_string*)df_array_push(&jpeg.sidecars) = df_intern(sidecar);

	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const df_rename_source order[2] = {pass == 0 ? raw : jpeg, pass == 0 ? jpeg : raw};
		df_array plan;
		df_array_init(&plan, sizeof(df_rename_item));
		if (DD_EXPECT_OK(t, df_calc_item_renames_from_sources((df_rename_source_view){order, 2}, df_cs("Trip ###"), 1,
		                                                      DF_COLLISION_BLOCK_RUN, &plan)))
		{
			df_expect_size_eq(t, 2, plan.count, "both files are planned", __FILE__, __LINE__);
			int32_t with_sidecar = 0;
			for (size_t i = 0; i < plan.count; ++i)
			{
				const df_rename_item* r = (const df_rename_item*)df_array_at(&plan, i);
				if (r->sidecars.count > 0)
				{
					with_sidecar += 1;
					df_expect_text_ieq(t, df_cs(".CR2"), sys_path_extension(r->source), "with the RAW, which reads it",
					                   __FILE__, __LINE__);
					const dd_string dst_name = sys_path_file_name(r->destination);
					const dd_string dst_ext = sys_path_extension(dst_name);
					const dd_string dst_stem = dd_string_make(dst_name.p, dst_name.len - dst_ext.len);
					char expected_xmp[DF_NAME_CAP];
					(void)snprintf(expected_xmp, sizeof expected_xmp, "%.*s.xmp", (int)dst_stem.len,
					               (const char*)dst_stem.p);
					const df_rename_sidecar* rs = (const df_rename_sidecar*)df_array_at(&r->sidecars, 0);
					df_expect_text_ieq(t, df_cs(expected_xmp), sys_path_file_name(rs->destination),
					                   "under the RAW's new name", __FILE__, __LINE__);
				}
			}
			df_expect_i32_eq(t, 1, with_sidecar, "the shared sidecar moves once", __FILE__, __LINE__);
			df_expect_bool_eq(t, true,
			                  df_can_rename_items((df_rename_item_view){(const df_rename_item*)plan.p, plan.count}),
			                  "and the pair is renamed together", __FILE__, __LINE__);
		}
		df_rename_items_free(&plan);
	}

	df_array_free(&raw.sidecars);
	df_array_free(&jpeg.sidecars);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_plan_unique_convert_outputs(dd_test* t)
{
	df_convert_source sources[2];
	memset(sources, 0, sizeof sources);
	sources[0].path = df_intern(df_cs("c:\\one\\photo.jpg"));
	sources[1].path = df_intern(df_cs("c:\\two\\photo.png"));

	df_array plan;
	df_array_init(&plan, sizeof(df_convert_item_plan));
	if (DD_EXPECT_OK(t, df_plan_convert_outputs(df_cs("c:\\destination"), (df_convert_source_view){sources, 2},
	                                            df_cs(".webp"), DF_COLLISION_BLOCK_RUN, &plan)))
	{
		df_expect_size_eq(t, 2, plan.count, "all conversion sources planned", __FILE__, __LINE__);
		if (plan.count >= 2)
		{
			const df_convert_item_plan* p0 = (const df_convert_item_plan*)df_array_at(&plan, 0);
			const df_convert_item_plan* p1 = (const df_convert_item_plan*)df_array_at(&plan, 1);
			df_expect_text_ieq(t, df_cs("photo.webp"), sys_path_file_name(p0->destination),
			                   "first conversion keeps basename", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("photo (2).webp"), sys_path_file_name(p1->destination),
			                   "duplicate conversion basename is suffixed", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, df_text_ieq(p0->destination, p1->destination), "conversion outputs are unique",
			                  __FILE__, __LINE__);
		}
	}
	df_array_free(&plan);
}

// "Limit output dimensions" is a ceiling. The review shows an image within it at its own size, and the
// run wrote it enlarged to the limit - over the original, with Replace and an in-place destination.
static void should_limit_only_converted_images_over_the_limit(dd_test* t)
{
	df_expect_i32_eq(t, 0, df_convert_max_side((ld_size){1000, 800}, 2000), "an image within the limit keeps its size",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_convert_max_side((ld_size){2000, 1500}, 2000), "and one exactly at it", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 2000, df_convert_max_side((ld_size){4000, 3000}, 2000), "a larger one is reduced", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 2000, df_convert_max_side((ld_size){1000, 4000}, 2000), "whichever side is longer", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 2000, df_convert_max_side((ld_size){0, 0}, 2000),
	                 "one whose size is not known yet takes the limit", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_convert_max_side((ld_size){4000, 3000}, 0), "no limit, no resize", __FILE__, __LINE__);

	// A panorama's short side can round to zero even though Review promises one pixel.
	df_image* source = df_image_create(DD_PIXEL_BGRX8, 32, 2);
	if (DD_EXPECT(t, source != NULL))
	{
		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.scale = (ld_size){4, 4};
		const df_image* scaled = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
		DD_EXPECT(t, scaled != NULL && scaled->pixels.width == 4 && scaled->pixels.height == 1);
		df_image_release(scaled);
		df_image_release(source);
	}
}

// A destination that names another row's source is a file this run reads. Writing it destroyed an
// input the review listed as a source, and that row then converted whatever the earlier one had
// just written over it. Ordering matters: the clobbering row is planned first, so the source it
// lands on has not yet claimed its own destination.
static void should_not_plan_a_convert_output_over_a_source(dd_test* t)
{
	df_convert_source sources[2];
	memset(sources, 0, sizeof sources);
	const bool win = is_windows_semantics();
	const dd_string write_dir = win ? df_cs("c:\\destination") : df_cs("/destination");
	sources[0].path = df_intern(win ? df_cs("c:\\a\\photo.png") : df_cs("/a/photo.png"));
	sources[1].path = df_intern(win ? df_cs("c:\\destination\\photo.jpg") : df_cs("/destination/photo.jpg"));

	df_array plan;
	df_array_init(&plan, sizeof(df_convert_item_plan));
	if (DD_EXPECT_OK(t, df_plan_convert_outputs(write_dir, (df_convert_source_view){sources, 2}, df_cs(".jpg"),
	                                            DF_COLLISION_REPLACE, &plan)))
	{
		df_expect_size_eq(t, 2, plan.count, "both conversion sources planned", __FILE__, __LINE__);
		for (size_t i = 0; i < plan.count; ++i)
		{
			const df_convert_item_plan* entry = (const df_convert_item_plan*)df_array_at(&plan, i);
			for (size_t j = 0; j < 2; ++j)
			{
				df_expect_bool_eq(t, false, df_text_ieq(entry->destination, sources[j].path),
				                  "even Replace must keep every original", __FILE__, __LINE__);
			}
		}
		if (plan.count >= 2)
		{
			const df_convert_item_plan* p0 = (const df_convert_item_plan*)df_array_at(&plan, 0);
			const df_convert_item_plan* p1 = (const df_convert_item_plan*)df_array_at(&plan, 1);
			df_expect_text_ieq(t, sources[0].path, p0->source.path, "the row planned first is the one from elsewhere",
			                   __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("photo (2).jpg"), sys_path_file_name(p0->destination),
			                   "and it is moved off the other row's source", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("photo (3).jpg"), sys_path_file_name(p1->destination),
			                   "the same-format copy gets its own name", __FILE__, __LINE__);
		}
	}
	df_array_free(&plan);
}

// A typed folder can name the source folder without sharing its spelling.
static void should_keep_a_convert_source_through_a_folder_alias(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP];
	uint8_t buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("convert-alias"), dd_slice_of(root_buf, sizeof root_buf));
	if (!DD_EXPECT(t, root.len != 0))
	{
		return;
	}
	const df_convert_source source = {
		.path = df_intern(join_path(root, df_cs("photo.jpg"), dd_slice_of(buf, sizeof buf)))};
	if (!DD_EXPECT(t, df_test_write_file(source.path, dd_view_u8_make((const uint8_t*)"photo", 5))))
	{
		return;
	}
	const dd_string alias = join_path(root, df_cs("."), dd_slice_of(buf, sizeof buf));
	df_array plan;
	df_array_init(&plan, sizeof(df_convert_item_plan));
	if (DD_EXPECT_OK(t, df_plan_convert_outputs(alias, (df_convert_source_view){&source, 1}, df_cs(".jpg"),
	                                            DF_COLLISION_REPLACE, &plan)) &&
	    DD_EXPECT(t, plan.count == 1))
	{
		const df_convert_item_plan* row = df_array_at(&plan, 0);
		df_expect_text_ieq(t, df_cs("photo (2).jpg"), sys_path_file_name(row->destination),
		                   "Replace respects the original through a folder alias", __FILE__, __LINE__);
		DD_EXPECT(t, !row->collides && row->source_fi.size == 5);
	}
	df_array_free(&plan);
}

// The folder box is planned as it is typed, so it is empty whenever it is cleared to type another
// folder, as an agent's task_set clears it. A name joined to no folder broke a Debug build's path
// check, and in a release named a file relative to wherever the program ran.
static void should_plan_no_convert_output_without_a_folder(dd_test* t)
{
	df_convert_source sources[1];
	memset(sources, 0, sizeof sources);
	sources[0].path = df_intern(df_cs("c:\\one\\photo.jpg"));

	df_array plan;
	df_array_init(&plan, sizeof(df_convert_item_plan));
	if (DD_EXPECT_OK(t, df_plan_convert_outputs(df_string_empty(), (df_convert_source_view){sources, 1}, df_cs(".webp"),
	                                            DF_COLLISION_AUTO_RENAME, &plan)))
	{
		df_expect_size_eq(t, 1, plan.count, "the source is still listed", __FILE__, __LINE__);
		if (plan.count > 0)
		{
			const df_convert_item_plan* p0 = (const df_convert_item_plan*)df_array_at(&plan, 0);
			df_expect_bool_eq(t, true, p0->destination.len == 0, "with no destination until a folder is given",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, false, p0->collides, "which nothing collides with", __FILE__, __LINE__);
		}
	}
	df_array_free(&plan);
}

static bool dir_has_file(dd_string folder, dd_string file_path)
{
	const dd_string target = sys_path_file_name(file_path);
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(folder, &it, NULL) != DD_OK)
	{
		return false;
	}
	bool found = false;
	sys_dir_entry entries[32];
	uint8_t names[8192];
	size_t count = 0;
	for (; !found;)
	{
		const dd_status s = sys_dir_next(&it, (sys_dir_entries){entries, 32}, dd_slice_of(names, sizeof names), &count,
		                                 NULL);
		if (s != DD_OK || count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count; ++i)
		{
			if (entries[i].info.kind != SYS_KIND_DIRECTORY && df_text_ieq(entries[i].name, target))
			{
				found = true;
				break;
			}
		}
	}
	sys_dir_close(&it);
	return found;
}

// A recipient sees a shared copy under its staged name, so two photos named alike in different
// folders must not land on one name, and a file the options leave alone goes as itself. Breaking
// the free-name step fails the "(2)" row; skipping the clear fails the stale row.
static void should_prepare_shared_copies_under_their_own_names(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t staging_buf[DF_PATH_CAP];
		uint8_t one_buf[DF_PATH_CAP];
		uint8_t two_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t excl_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
		uint8_t prog_src_buf[DF_PATH_CAP];
		uint8_t s0_buf[DF_PATH_CAP];
		uint8_t s1_buf[DF_PATH_CAP];
		uint8_t jpeg_buf[DF_PATH_CAP];
		uint8_t stale_buf[DF_PATH_CAP];
		df_outgoing_files converted;
		uint8_t exp0[DF_PATH_CAP];
		uint8_t exp1[DF_PATH_CAP];
		df_outgoing_files zipped;
		df_outgoing_files unchanged;
		df_outgoing_files inside;
		df_outgoing_files limited;
		uint8_t exp_prog[DF_PATH_CAP];
		uint8_t heic_src_buf[DF_PATH_CAP];
		uint8_t heic_buf[DF_PATH_CAP];
		df_outgoing_files shrunk;
		uint8_t exp_mel[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("share"), dd_slice_of(fixture_scratch->root_buf,
	                                                                             sizeof fixture_scratch->root_buf));
	const dd_string staging = join_path(root, df_cs("staging"),
	                                    dd_slice_of(fixture_scratch->staging_buf, sizeof fixture_scratch->staging_buf));
	const dd_string one = join_path(root, df_cs("one"),
	                                dd_slice_of(fixture_scratch->one_buf, sizeof fixture_scratch->one_buf));
	const dd_string two = join_path(root, df_cs("two"),
	                                dd_slice_of(fixture_scratch->two_buf, sizeof fixture_scratch->two_buf));
	make_dir_recursive(staging);
	make_dir_recursive(one);
	make_dir_recursive(two);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string excl = join_path(test_dir, df_cs("excluded1"),
	                                 dd_slice_of(fixture_scratch->excl_buf, sizeof fixture_scratch->excl_buf));
	const dd_string png = join_path(excl, df_cs("gamma.png"),
	                                dd_slice_of(fixture_scratch->png_buf, sizeof fixture_scratch->png_buf));
	const dd_string prog_src = join_path(excl, df_cs("Progressive.jpg"),
	                                     dd_slice_of(fixture_scratch->prog_src_buf,
	                                                 sizeof fixture_scratch->prog_src_buf));

	const dd_string s0 = join_path(one, df_cs("photo.png"),
	                               dd_slice_of(fixture_scratch->s0_buf, sizeof fixture_scratch->s0_buf));
	const dd_string s1 = join_path(two, df_cs("photo.png"),
	                               dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf));
	const dd_string jpeg = join_path(root, df_cs("Progressive.jpg"),
	                                 dd_slice_of(fixture_scratch->jpeg_buf, sizeof fixture_scratch->jpeg_buf));
	copy_file_local(png, s0, false);
	copy_file_local(png, s1, false);
	copy_file_local(prog_src, jpeg, false);

	df_array source_bytes;
	df_array_init(&source_bytes, sizeof(uint8_t));
	(void)df_test_read_file(s0, &source_bytes);

	const dd_string stale = join_path(staging, df_cs("stale.jpg"),
	                                  dd_slice_of(fixture_scratch->stale_buf, sizeof fixture_scratch->stale_buf));
	static const uint8_t b1[] = {1};
	(void)df_test_write_file(stale, dd_view_u8_make(b1, sizeof b1));

	const dd_string sources_arr[3] = {s0, s1, jpeg};
	const dd_view_string sources = {sources_arr, 3};

	df_null_status_sink status;
	df_null_status_sink_init(&status);

	df_outgoing_options convert = {0};
	convert.convert_to_jpeg = true;

	df_outgoing_files_init(&fixture_scratch->converted);
	df_prepare_outgoing_files(sources, &convert, staging, &status.sink, &fixture_scratch->converted);
	df_expect_bool_eq(t, true, fixture_scratch->converted.success, "the conversion is prepared", __FILE__, __LINE__);
	df_expect_size_eq(t, 3, fixture_scratch->converted.paths.count, "one outgoing file per source", __FILE__, __LINE__);
	if (fixture_scratch->converted.paths.count == 3)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&fixture_scratch->converted.paths, 0);
		const dd_string p1 = *(const dd_string*)df_array_at(&fixture_scratch->converted.paths, 1);
		const dd_string p2 = *(const dd_string*)df_array_at(&fixture_scratch->converted.paths, 2);
		df_expect_text_ieq(t,
		                   join_path(staging, df_cs("photo.jpg"),
		                             dd_slice_of(fixture_scratch->exp0, sizeof fixture_scratch->exp0)),
		                   p0, "the copy keeps its name", __FILE__, __LINE__);
		df_expect_text_ieq(t,
		                   join_path(staging, df_cs("photo (2).jpg"),
		                             dd_slice_of(fixture_scratch->exp1, sizeof fixture_scratch->exp1)),
		                   p1, "a second photo of that name does not overwrite the first", __FILE__, __LINE__);
		df_expect_text_ieq(t, jpeg, p2, "a JPEG with nothing to convert goes as itself", __FILE__, __LINE__);

		df_array copy_bytes;
		df_array_init(&copy_bytes, sizeof(uint8_t));
		(void)df_test_read_file(p1, &copy_bytes);
		df_expect_bool_eq(t, true, copy_bytes.count > 2 && copy_bytes.p[0] == 0xFF && copy_bytes.p[1] == 0xD8,
		                  "the copy is a JPEG", __FILE__, __LINE__);
		df_array_free(&copy_bytes);
	}
	df_expect_bool_eq(t, false, dir_has_file(staging, stale), "what the previous share staged is cleared", __FILE__,
	                  __LINE__);

	df_array cur_src_bytes;
	df_array_init(&cur_src_bytes, sizeof(uint8_t));
	(void)df_test_read_file(s0, &cur_src_bytes);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&cur_src_bytes), df_array_bytes(&source_bytes)),
	                  "the source is unchanged", __FILE__, __LINE__);
	df_array_free(&cur_src_bytes);
	df_array_free(&source_bytes);

	df_outgoing_options zip = {0};
	zip.zip = true;
	df_outgoing_files_init(&fixture_scratch->zipped);
	df_prepare_outgoing_files(sources, &zip, staging, &status.sink, &fixture_scratch->zipped);
	df_expect_bool_eq(t, true, fixture_scratch->zipped.success, "the archive is prepared", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->zipped.paths.count, "the files go as one archive", __FILE__, __LINE__);
	if (fixture_scratch->zipped.paths.count > 0)
	{
		const dd_string zp = *(const dd_string*)df_array_at(&fixture_scratch->zipped.paths, 0);
		df_expect_text_ieq(t, df_cs("items.zip"), sys_path_file_name(zp), "named for what it holds", __FILE__,
		                   __LINE__);
		dd_arena zip_arena;
		dd_arena_init_growable(&zip_arena, df_alloc(), 4096);
		df_array entries;
		df_array_init(&entries, sizeof(df_archive_item));
		if (DD_EXPECT_OK(t, df_zip_list(zp, &zip_arena, &entries)))
		{
			df_expect_size_eq(t, 3, entries.count, "holding every source", __FILE__, __LINE__);
			if (entries.count >= 2)
			{
				const df_archive_item* e0 = (const df_archive_item*)df_array_at(&entries, 0);
				const df_archive_item* e1 = (const df_archive_item*)df_array_at(&entries, 1);
				df_expect_text_ieq(t, df_cs("photo.png"), dd_string_cstr(e0->filename), "an entry keeps its name",
				                   __FILE__, __LINE__);
				df_expect_text_ieq(t, df_cs("photo (2).png"), dd_string_cstr(e1->filename),
				                   "a second file of that name does not replace it on extraction", __FILE__, __LINE__);
			}
		}
		df_array_free(&entries);
		dd_arena_free(&zip_arena);
	}
	if (fixture_scratch->converted.paths.count > 0)
	{
		const dd_string p0 = *(const dd_string*)df_array_at(&fixture_scratch->converted.paths, 0);
		df_expect_bool_eq(t, false, dir_has_file(staging, p0), "the earlier share's copies are cleared", __FILE__,
		                  __LINE__);
	}
	df_outgoing_files_free(&fixture_scratch->converted);

	df_outgoing_options empty_opts = {0};
	df_outgoing_files_init(&fixture_scratch->unchanged);
	df_prepare_outgoing_files(sources, &empty_opts, staging, &status.sink, &fixture_scratch->unchanged);
	df_expect_bool_eq(t, true, fixture_scratch->unchanged.success, "nothing to prepare still succeeds", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 3, fixture_scratch->unchanged.paths.count, "every source goes", __FILE__, __LINE__);
	if (fixture_scratch->unchanged.paths.count >= 2)
	{
		df_expect_text_ieq(t, s1, *(const dd_string*)df_array_at(&fixture_scratch->unchanged.paths, 1), "as itself",
		                   __FILE__, __LINE__);
	}
	if (fixture_scratch->zipped.paths.count > 0)
	{
		df_expect_bool_eq(t, true,
		                  dir_has_file(staging, *(const dd_string*)df_array_at(&fixture_scratch->zipped.paths, 0)),
		                  "and nothing staged is cleared when nothing is written", __FILE__, __LINE__);
	}
	df_outgoing_files_free(&fixture_scratch->unchanged);
	df_outgoing_files_free(&fixture_scratch->zipped);

	// The fixture is 256 pixels square. A limit above that must not enlarge it, which is what the
	// scale edit does unless the size is checked first.
	const dd_view_string just_jpeg = {&jpeg, 1};
	df_outgoing_options limit = {0};
	limit.max_side = 1024;
	df_outgoing_files_init(&fixture_scratch->inside);
	df_prepare_outgoing_files(just_jpeg, &limit, staging, &status.sink, &fixture_scratch->inside);
	if (fixture_scratch->inside.paths.count > 0)
	{
		df_expect_text_ieq(t, jpeg, *(const dd_string*)df_array_at(&fixture_scratch->inside.paths, 0),
		                   "a photo already inside the limit goes as itself", __FILE__, __LINE__);
	}
	df_outgoing_files_free(&fixture_scratch->inside);

	limit.max_side = 128;
	df_outgoing_files_init(&fixture_scratch->limited);
	df_prepare_outgoing_files(just_jpeg, &limit, staging, &status.sink, &fixture_scratch->limited);
	df_files codecs;
	(void)df_files_init(&codecs);
	if (fixture_scratch->limited.paths.count > 0)
	{
		const dd_string lp = *(const dd_string*)df_array_at(&fixture_scratch->limited.paths, 0);
		df_expect_text_ieq(t,
		                   join_path(staging, df_cs("Progressive.jpg"),
		                             dd_slice_of(fixture_scratch->exp_prog, sizeof fixture_scratch->exp_prog)),
		                   lp, "a photo beyond the limit goes as a copy", __FILE__, __LINE__);
		df_file_scan_result sr = df_ff_scan_file(&codecs, lp, df_string_empty());
		const int32_t longest = (int32_t)(sr.width > sr.height ? sr.width : sr.height);
		df_expect_i32_eq(t, 128, longest, "its longest side is the limit", __FILE__, __LINE__);
		df_file_scan_result_free(&sr);
	}
	df_outgoing_files_free(&fixture_scratch->limited);

	// Diffractor writes no HEIC, so one shrunk goes as a JPEG.
	const dd_string heic_src = join_path(test_dir, df_cs("melnik.heic"),
	                                     dd_slice_of(fixture_scratch->heic_src_buf,
	                                                 sizeof fixture_scratch->heic_src_buf));
	const dd_string heic = join_path(root, df_cs("melnik.heic"),
	                                 dd_slice_of(fixture_scratch->heic_buf, sizeof fixture_scratch->heic_buf));
	copy_file_local(heic_src, heic, false);
	const dd_view_string just_heic = {&heic, 1};
	df_outgoing_files_init(&fixture_scratch->shrunk);
	df_prepare_outgoing_files(just_heic, &limit, staging, &status.sink, &fixture_scratch->shrunk);
	df_expect_bool_eq(t, true, fixture_scratch->shrunk.success, "a HEIC beyond the limit is prepared", __FILE__,
	                  __LINE__);
	if (fixture_scratch->shrunk.paths.count > 0)
	{
		const dd_string sp = *(const dd_string*)df_array_at(&fixture_scratch->shrunk.paths, 0);
		df_expect_text_ieq(t,
		                   join_path(staging, df_cs("melnik.jpg"),
		                             dd_slice_of(fixture_scratch->exp_mel, sizeof fixture_scratch->exp_mel)),
		                   sp, "as a JPEG", __FILE__, __LINE__);
		df_file_scan_result sr = df_ff_scan_file(&codecs, sp, df_string_empty());
		const int32_t longest = (int32_t)(sr.width > sr.height ? sr.width : sr.height);
		df_expect_i32_eq(t, 128, longest, "within the limit", __FILE__, __LINE__);
		df_file_scan_result_free(&sr);
	}
	df_outgoing_files_free(&fixture_scratch->shrunk);
	df_files_free(&codecs);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_adjust_item_dates_from_snapshot(dd_test* t)
{
	const int64_t original_start = make_date_utc(2025, 8, 16, 18, 11, 56);
	const int64_t new_start = make_date_utc(2025, 8, 17, 9, 30, 0);
	const int64_t offset = 10 * (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
	df_expect_date_eq(t, new_start + offset, df_adjusted_item_date(original_start + offset, new_start, original_start),
	                  "dated item preserves offset", __FILE__, __LINE__);
	df_expect_date_eq(t, new_start, df_adjusted_item_date(0, new_start, original_start), "undated item uses new start",
	                  __FILE__, __LINE__);

	// The row says which tag it is about to shift, so a selection whose files are dated by different
	// things is visible before the run rather than after it.
	df_item_metadata with_shutter = df_item_metadata_empty();
	df_date_pack_add(&with_shutter.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date_utc(2025, 8, 16, 18, 11, 56),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&with_shutter.dates, DF_DATE_SOURCE_FILE_MODIFIED, make_date_utc(2026, 8, 19, 21, 30, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	df_expect_text_ieq(t, df_cs("EXIF DateTimeOriginal"), df_adjust_date_source_name(&with_shutter),
	                   "the shutter answers first", __FILE__, __LINE__);

	df_item_metadata scanned = df_item_metadata_empty();
	df_date_pack_add(&scanned.dates, DF_DATE_SOURCE_XMP_CREATE, make_date_utc(2019, 5, 4, 9, 0, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	df_expect_text_ieq(t, df_cs("XMP xmp:CreateDate"), df_adjust_date_source_name(&scanned),
	                   "the rung below it answers next", __FILE__, __LINE__);

	// Mirrors calc_media_created, which falls through to the filesystem when nothing else answers.
	df_expect_text_ieq(t, df_cs("File created"), df_adjust_date_source_name(NULL),
	                   "an unscanned file shifts its own stamp", __FILE__, __LINE__);
	const df_item_metadata empty_md = df_item_metadata_empty();
	df_expect_text_ieq(t, df_cs("File created"), df_adjust_date_source_name(&empty_md),
	                   "so does a file carrying no date at all", __FILE__, __LINE__);
}

// Run holds every reviewed row to the file that was reviewed, one row at a time. A row whose file
// moved on is refused and reported; the rows that still match are still run.
static void should_revalidate_sync_rows(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t local_buf[DF_PATH_CAP];
		uint8_t remote_buf[DF_PATH_CAP];
		uint8_t k_buf[DF_PATH_CAP];
		uint8_t ch_buf[DF_PATH_CAP];
		uint8_t cl_buf[DF_PATH_CAP];
		df_index_roots roots;
		uint8_t r_ch_buf[DF_PATH_CAP];
		uint8_t r_cl_buf[DF_PATH_CAP];
		uint8_t r_k_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("sync-revalidate"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string local = join_path(root, df_cs("local"),
	                                  dd_slice_of(fixture_scratch->local_buf, sizeof fixture_scratch->local_buf));
	const dd_string remote = join_path(root, df_cs("remote"),
	                                   dd_slice_of(fixture_scratch->remote_buf, sizeof fixture_scratch->remote_buf));
	make_dir_recursive(local);
	make_dir_recursive(remote);

	const dd_string local_keep = join_path(local, df_cs("keep.txt"),
	                                       dd_slice_of(fixture_scratch->k_buf, sizeof fixture_scratch->k_buf));
	const dd_string local_changed = join_path(local, df_cs("changed.txt"),
	                                          dd_slice_of(fixture_scratch->ch_buf, sizeof fixture_scratch->ch_buf));
	const dd_string local_claimed = join_path(local, df_cs("claimed.txt"),
	                                          dd_slice_of(fixture_scratch->cl_buf, sizeof fixture_scratch->cl_buf));
	write_test_text(local_keep, df_cs("keep"));
	write_test_text(local_changed, df_cs("changed"));
	write_test_text(local_claimed, df_cs("claimed"));

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local);

	df_sync_analysis_result analysis;
	df_sync_analysis_result_init(&analysis);
	const dd_view_string no_without = {NULL, 0};
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, true, false, false, false, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &analysis)))
	{
		df_expect_bool_eq(t, true, analysis.valid, "sync analysis is valid", __FILE__, __LINE__);
		df_expect_u32_eq(t, 3, df_count_sync_actions(&analysis), "three files to copy out", __FILE__, __LINE__);

		const dd_string remote_keep = join_path(remote, df_cs("keep.txt"),
		                                        dd_slice_of(fixture_scratch->r_k_buf, sizeof fixture_scratch->r_k_buf));
		const dd_string remote_changed = join_path(remote, df_cs("changed.txt"),
		                                           dd_slice_of(fixture_scratch->r_ch_buf,
		                                                       sizeof fixture_scratch->r_ch_buf));
		const dd_string remote_claimed = join_path(remote, df_cs("claimed.txt"),
		                                           dd_slice_of(fixture_scratch->r_cl_buf,
		                                                       sizeof fixture_scratch->r_cl_buf));

		// The source grows after review, so copying it would send content nobody approved.
		write_test_text(local_changed, df_cs("changed again"));
		// A destination the review found free is claimed by something else before the run reaches it.
		write_test_text(remote_claimed, df_cs("not yours"));

		recording_status status;
		recording_status_init(&status);
		df_sync_run_result run;
		df_sync_run_result_init(&run);
		(void)df_sync_copy(&status.sink, &analysis, &df_test_cancel, df_test_cancel_gen, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("keep.txt")),
		                 "unchanged row runs", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("changed.txt")),
		                 "changed source is refused", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("claimed.txt")),
		                 "claimed destination is refused", __FILE__, __LINE__);
		df_expect_u32_eq(t, 2, run.refused, "both refusals are reported so the run can say why", __FILE__, __LINE__);

		df_expect_bool_eq(t, true, path_exists(remote_keep), "unchanged row was copied", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, path_exists(remote_changed), "refused row wrote nothing", __FILE__, __LINE__);

		df_array read_buf;
		df_array_init(&read_buf, sizeof(uint8_t));
		df_expect_text_ieq(t, df_cs("not yours"), read_test_text(remote_claimed, &read_buf),
		                   "claimed destination was not overwritten", __FILE__, __LINE__);
		df_array_free(&read_buf);

		df_sync_run_result_free(&run);
		recording_status_free(&status);
	}

	df_sync_analysis_result_free(&analysis);
	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A delete was reviewed against the file's content, so that is what it is held to at run time.
static void should_revalidate_sync_deletes(dd_test* t)
{
	struct
	{
		uint8_t appeared[DF_PATH_CAP];
		uint8_t counterpart[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t local_buf[DF_PATH_CAP];
		uint8_t remote_buf[DF_PATH_CAP];
		uint8_t st_buf[DF_PATH_CAP];
		uint8_t to_buf[DF_PATH_CAP];
		df_index_roots roots;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("sync-delete-revalidate"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string local = join_path(root, df_cs("local"),
	                                  dd_slice_of(fixture_scratch->local_buf, sizeof fixture_scratch->local_buf));
	const dd_string remote = join_path(root, df_cs("remote"),
	                                   dd_slice_of(fixture_scratch->remote_buf, sizeof fixture_scratch->remote_buf));
	make_dir_recursive(local);
	make_dir_recursive(remote);

	const dd_string remote_stale = join_path(remote, df_cs("stale.txt"),
	                                         dd_slice_of(fixture_scratch->st_buf, sizeof fixture_scratch->st_buf));
	const dd_string remote_touched = join_path(remote, df_cs("touched.txt"),
	                                           dd_slice_of(fixture_scratch->to_buf, sizeof fixture_scratch->to_buf));
	write_test_text(remote_stale, df_cs("stale"));
	write_test_text(remote_touched, df_cs("touched"));
	const dd_string remote_appeared = join_path(remote, df_cs("appeared.txt"),
	                                            dd_slice_of(fixture_scratch->appeared,
	                                                        sizeof fixture_scratch->appeared));
	write_test_text(remote_appeared, df_cs("unique remote version"));

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local);

	df_sync_analysis_result analysis;
	df_sync_analysis_result_init(&analysis);
	const dd_view_string no_without = {NULL, 0};
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, false, false, false, true, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &analysis)))
	{
		df_expect_bool_eq(t, true, analysis.valid, "sync analysis is valid", __FILE__, __LINE__);
		df_expect_u32_eq(t, 3, df_count_sync_actions_of(&analysis, DF_SYNC_DELETE_REMOTE),
		                 "three remote files to delete", __FILE__, __LINE__);
		write_test_text(join_path(local, df_cs("appeared.txt"),
		                          dd_slice_of(fixture_scratch->counterpart, sizeof fixture_scratch->counterpart)),
		                df_cs("new local version"));

		write_test_text(remote_touched, df_cs("touched after review"));

		recording_status status;
		recording_status_init(&status);
		df_sync_run_result run;
		df_sync_run_result_init(&run);
		(void)df_sync_copy(&status.sink, &analysis, &df_test_cancel, df_test_cancel_gen, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("stale.txt")),
		                 "unchanged file is deleted", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("touched.txt")),
		                 "changed file is not deleted", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, path_exists(remote_stale), "unchanged file is gone", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists(remote_touched), "changed file survives", __FILE__, __LINE__);
		DD_EXPECT(t, path_exists(remote_appeared));
		DD_EXPECT(t, run.refused == 2);

		df_sync_run_result_free(&run);
		recording_status_free(&status);
	}

	df_sync_analysis_result_free(&analysis);
	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A full-path exclusion is expressed in local collection coordinates. Sync's remote tree has to
// project each relative remote folder back into that same local scope before deciding whether it is
// in or out; otherwise reverse sync can copy excluded files back and mirror delete can remove them.
static void should_apply_sync_full_path_exclusions_to_remote_counterparts(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t local_buf[DF_PATH_CAP];
		uint8_t remote_buf[DF_PATH_CAP];
		uint8_t rp_buf[DF_PATH_CAP];
		uint8_t rn_buf[DF_PATH_CAP];
		uint8_t rc_buf[DF_PATH_CAP];
		uint8_t f1[DF_PATH_CAP];
		uint8_t f2[DF_PATH_CAP];
		uint8_t f3[DF_PATH_CAP];
		uint8_t f4[DF_PATH_CAP];
		uint8_t lp_buf[DF_PATH_CAP];
		df_index_roots roots;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("sync-full-path-exclude"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string local = join_path(root, df_cs("local"),
	                                  dd_slice_of(fixture_scratch->local_buf, sizeof fixture_scratch->local_buf));
	const dd_string remote = join_path(root, df_cs("remote"),
	                                   dd_slice_of(fixture_scratch->remote_buf, sizeof fixture_scratch->remote_buf));
	const dd_string remote_private = join_path(remote, df_cs("Private"),
	                                           dd_slice_of(fixture_scratch->rp_buf, sizeof fixture_scratch->rp_buf));
	const dd_string remote_nested = join_path(remote_private, df_cs("Nested"),
	                                          dd_slice_of(fixture_scratch->rn_buf, sizeof fixture_scratch->rn_buf));
	const dd_string remote_cache = join_path(remote, df_cs("Cache.tmp"),
	                                         dd_slice_of(fixture_scratch->rc_buf, sizeof fixture_scratch->rc_buf));
	make_dir_recursive(local);
	make_dir_recursive(remote_nested);
	make_dir_recursive(remote_cache);

	write_test_text(join_path(remote_private, df_cs("hidden.txt"),
	                          dd_slice_of(fixture_scratch->f1, sizeof fixture_scratch->f1)),
	                df_cs("hidden"));
	write_test_text(join_path(remote_nested, df_cs("nested.txt"),
	                          dd_slice_of(fixture_scratch->f2, sizeof fixture_scratch->f2)),
	                df_cs("nested"));
	write_test_text(join_path(remote_cache, df_cs("wildcard.txt"),
	                          dd_slice_of(fixture_scratch->f3, sizeof fixture_scratch->f3)),
	                df_cs("wildcard"));
	write_test_text(join_path(remote, df_cs("ordinary.txt"),
	                          dd_slice_of(fixture_scratch->f4, sizeof fixture_scratch->f4)),
	                df_cs("ordinary"));

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local);
	*(dd_string*)df_array_push(&fixture_scratch->roots.excludes) = df_intern(
		join_path(local, df_cs("Private"), dd_slice_of(fixture_scratch->lp_buf, sizeof fixture_scratch->lp_buf)));
	*(dd_string*)df_array_push(&fixture_scratch->roots.exclude_wildcards) = df_intern(df_cs("*.tmp"));

	const dd_view_string no_without = {NULL, 0};

	df_sync_analysis_result reverse_copy;
	df_sync_analysis_result_init(&reverse_copy);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, false, true, false, false, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &reverse_copy)))
	{
		df_expect_bool_eq(t, true, reverse_copy.valid, "reverse sync remains valid", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, df_count_sync_actions_of(&reverse_copy, DF_SYNC_COPY_LOCAL),
		                 "only the ordinary sibling is copied back", __FILE__, __LINE__);
	}
	df_sync_analysis_result_free(&reverse_copy);

	df_sync_analysis_result remote_delete;
	df_sync_analysis_result_init(&remote_delete);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, false, false, false, true, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &remote_delete)))
	{
		df_expect_bool_eq(t, true, remote_delete.valid, "remote delete sync remains valid", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, df_count_sync_actions_of(&remote_delete, DF_SYNC_DELETE_REMOTE),
		                 "only the ordinary sibling is proposed for remote deletion", __FILE__, __LINE__);
	}
	df_sync_analysis_result_free(&remote_delete);

	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_resolve_sync_exclusions_across_multiple_roots(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t l1_buf[DF_PATH_CAP];
		uint8_t l2_buf[DF_PATH_CAP];
		uint8_t r_buf[DF_PATH_CAP];
		uint8_t l1s_buf[DF_PATH_CAP];
		uint8_t l2s_buf[DF_PATH_CAP];
		uint8_t rs_buf[DF_PATH_CAP];
		uint8_t f1[DF_PATH_CAP];
		uint8_t f2[DF_PATH_CAP];
		df_index_roots roots;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("sync-multi-root-exclude"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string local1 = join_path(root, df_cs("local1"),
	                                   dd_slice_of(fixture_scratch->l1_buf, sizeof fixture_scratch->l1_buf));
	const dd_string local2 = join_path(root, df_cs("local2"),
	                                   dd_slice_of(fixture_scratch->l2_buf, sizeof fixture_scratch->l2_buf));
	const dd_string remote = join_path(root, df_cs("remote"),
	                                   dd_slice_of(fixture_scratch->r_buf, sizeof fixture_scratch->r_buf));
	const dd_string l1_shots = join_path(local1, df_cs("Shots"),
	                                     dd_slice_of(fixture_scratch->l1s_buf, sizeof fixture_scratch->l1s_buf));
	const dd_string l2_shots = join_path(local2, df_cs("Shots"),
	                                     dd_slice_of(fixture_scratch->l2s_buf, sizeof fixture_scratch->l2s_buf));
	const dd_string r_shots = join_path(remote, df_cs("Shots"),
	                                    dd_slice_of(fixture_scratch->rs_buf, sizeof fixture_scratch->rs_buf));
	make_dir_recursive(l1_shots);
	make_dir_recursive(l2_shots);
	make_dir_recursive(r_shots);

	write_test_text(join_path(l2_shots, df_cs("photo.txt"),
	                          dd_slice_of(fixture_scratch->f1, sizeof fixture_scratch->f1)),
	                df_cs("local2"));
	write_test_text(join_path(r_shots, df_cs("photo.txt"),
	                          dd_slice_of(fixture_scratch->f2, sizeof fixture_scratch->f2)),
	                df_cs("remote"));

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local1);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local2);
	*(dd_string*)df_array_push(&fixture_scratch->roots.excludes) = df_intern(l1_shots);

	const dd_view_string no_without = {NULL, 0};

	df_sync_analysis_result disagreeing;
	df_sync_analysis_result_init(&disagreeing);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, true, true, true, true, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &disagreeing)))
	{
		df_expect_bool_eq(t, false, disagreeing.valid, "excluded and included roots disagreeing is ambiguous", __FILE__,
		                  __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT, (int32_t)disagreeing.reason,
		                 "the disagreement keeps the ambiguous-root refusal", __FILE__, __LINE__);
	}
	df_sync_analysis_result_free(&disagreeing);

	*(dd_string*)df_array_push(&fixture_scratch->roots.excludes) = df_intern(l2_shots);
	df_sync_analysis_result all_excluded;
	df_sync_analysis_result_init(&all_excluded);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, true, true, true, true, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &all_excluded)))
	{
		df_expect_bool_eq(t, true, all_excluded.valid, "matching exclusions are not ambiguous", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0, df_count_sync_actions(&all_excluded), "the excluded remote folder is ignored", __FILE__,
		                 __LINE__);
	}
	df_sync_analysis_result_free(&all_excluded);

	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Sync's collection side is the collection: a folder taken without its subfolders syncs its own files, and the
// folders below it are left alone on both sides - not copied out or in, and not deleted - as an excluded folder is.
static void should_sync_a_collection_folder_without_its_subfolders(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t l_buf[DF_PATH_CAP];
		uint8_t r_buf[DF_PATH_CAP];
		uint8_t lb_buf[DF_PATH_CAP];
		uint8_t rb_buf[DF_PATH_CAP];
		uint8_t re_buf[DF_PATH_CAP];
		uint8_t f1[DF_PATH_CAP];
		uint8_t f2[DF_PATH_CAP];
		uint8_t f3[DF_PATH_CAP];
		uint8_t f4[DF_PATH_CAP];
		df_index_roots roots;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("sync-without-subfolders"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string local = join_path(root, df_cs("local"),
	                                  dd_slice_of(fixture_scratch->l_buf, sizeof fixture_scratch->l_buf));
	const dd_string remote = join_path(root, df_cs("remote"),
	                                   dd_slice_of(fixture_scratch->r_buf, sizeof fixture_scratch->r_buf));
	const dd_string local_below = join_path(local, df_cs("Below"),
	                                        dd_slice_of(fixture_scratch->lb_buf, sizeof fixture_scratch->lb_buf));
	const dd_string remote_below = join_path(remote, df_cs("Below"),
	                                         dd_slice_of(fixture_scratch->rb_buf, sizeof fixture_scratch->rb_buf));
	const dd_string remote_elsewhere = join_path(remote, df_cs("Elsewhere"),
	                                             dd_slice_of(fixture_scratch->re_buf, sizeof fixture_scratch->re_buf));
	make_dir_recursive(local_below);
	make_dir_recursive(remote_below);
	make_dir_recursive(remote_elsewhere);

	write_test_text(join_path(local, df_cs("own.txt"), dd_slice_of(fixture_scratch->f1, sizeof fixture_scratch->f1)),
	                df_cs("own"));
	write_test_text(join_path(local_below, df_cs("below.txt"),
	                          dd_slice_of(fixture_scratch->f2, sizeof fixture_scratch->f2)),
	                df_cs("below"));
	write_test_text(join_path(remote_below, df_cs("remote-below.txt"),
	                          dd_slice_of(fixture_scratch->f3, sizeof fixture_scratch->f3)),
	                df_cs("remote below"));
	write_test_text(join_path(remote_elsewhere, df_cs("elsewhere.txt"),
	                          dd_slice_of(fixture_scratch->f4, sizeof fixture_scratch->f4)),
	                df_cs("elsewhere"));

	df_index_roots_init(&fixture_scratch->roots);
	const dd_string local_interned = df_intern(local);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = local_interned;
	const dd_view_string without_subfolders = {&local_interned, 1};
	const dd_view_string no_without = {NULL, 0};

	df_sync_analysis_result out;
	df_sync_analysis_result_init(&out);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, true, false, false, false, &df_test_cancel,
	                                     df_test_cancel_gen, without_subfolders, &out)))
	{
		df_expect_bool_eq(t, true, out.valid, "the sync is valid", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, df_count_sync_actions_of(&out, DF_SYNC_COPY_REMOTE),
		                 "only the folder's own file is copied out", __FILE__, __LINE__);
	}
	df_sync_analysis_result_free(&out);

	df_sync_analysis_result mirror;
	df_sync_analysis_result_init(&mirror);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, true, true, true, true, &df_test_cancel,
	                                     df_test_cancel_gen, without_subfolders, &mirror)))
	{
		df_expect_bool_eq(t, true, mirror.valid, "a mirror is valid", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, df_count_sync_actions(&mirror),
		                 "with every direction and deletion on, the folders below are left alone on both sides",
		                 __FILE__, __LINE__);
	}
	df_sync_analysis_result_free(&mirror);

	df_sync_analysis_result whole;
	df_sync_analysis_result_init(&whole);
	if (DD_EXPECT_OK(t, df_sync_analysis(&fixture_scratch->roots, remote, true, true, true, true, &df_test_cancel,
	                                     df_test_cancel_gen, no_without, &whole)))
	{
		df_expect_bool_eq(t, true, df_count_sync_actions(&whole) > 1,
		                  "taken with its subfolders, the folders below are synced", __FILE__, __LINE__);
	}
	df_sync_analysis_result_free(&whole);

	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_detect_duplicate_import_destinations(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t s1_buf[DF_PATH_CAP];
		uint8_t s2_buf[DF_PATH_CAP];
		uint8_t d_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_jpg_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-dup"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src1 = join_path(root, df_cs("1"),
	                                 dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf));
	const dd_string src2 = join_path(root, df_cs("2"),
	                                 dd_slice_of(fixture_scratch->s2_buf, sizeof fixture_scratch->s2_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->d_buf, sizeof fixture_scratch->d_buf));
	make_dir_recursive(src1);
	make_dir_recursive(src2);
	make_dir_recursive(dest);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string source = join_path(test_dir, df_cs("Test.jpg"),
	                                   dd_slice_of(fixture_scratch->src_jpg_buf, sizeof fixture_scratch->src_jpg_buf));
	const dd_string p1 = join_path(src1, df_cs("same.jpg"),
	                               dd_slice_of(fixture_scratch->p1_buf, sizeof fixture_scratch->p1_buf));
	const dd_string p2 = join_path(src2, df_cs("same.jpg"),
	                               dd_slice_of(fixture_scratch->p2_buf, sizeof fixture_scratch->p2_buf));
	copy_file_local(source, p1, false);
	copy_file_local(source, p2, false);

	const df_folder_scan_item items[2] = {make_import_test_item(p1, df_string_empty()),
	                                      make_import_test_item(p2, df_string_empty())};
	df_item_import_set no_previous;
	df_item_import_set_init(&no_previous);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.dest_structure = df_cs(DF_DEFAULT_CUSTOM_FOLDER_STRUCTURE);
	fixture_scratch->options.collision = DF_COLLISION_BLOCK_RUN;

	df_import_analysis_result blocked;
	df_import_analysis_result_init(&blocked);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 2}, &fixture_scratch->options,
	                                       &no_previous, &df_test_cancel, df_test_cancel_gen, &blocked)))
	{
		df_expect_i32_eq(t, 1, (int32_t)df_count_import_collisions(&blocked),
		                 "second source claiming the same destination is a collision", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, (int32_t)df_count_imports(&blocked), "only the first source imports", __FILE__,
		                 __LINE__);
	}
	df_import_analysis_result_free(&blocked);

	fixture_scratch->options.collision = DF_COLLISION_REPLACE;
	df_import_analysis_result replace;
	df_import_analysis_result_init(&replace);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 2}, &fixture_scratch->options,
	                                       &no_previous, &df_test_cancel, df_test_cancel_gen, &replace)))
	{
		DD_EXPECT(t, df_count_imports(&replace) == 1);
		DD_EXPECT(t, df_count_import_colliding_writes(&replace) == 0);
	}
	df_import_analysis_result_free(&replace);

	fixture_scratch->options.collision = DF_COLLISION_AUTO_RENAME;
	df_import_analysis_result renamed;
	df_import_analysis_result_init(&renamed);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 2}, &fixture_scratch->options,
	                                       &no_previous, &df_test_cancel, df_test_cancel_gen, &renamed)))
	{
		df_hash dests;
		df_hash_init(&dests);
		for (size_t gi = 0; gi < renamed.groups.count; ++gi)
		{
			const df_import_analysis_group* g = (const df_import_analysis_group*)df_array_at(&renamed.groups, gi);
			for (size_t ii = 0; ii < g->items.count; ++ii)
			{
				const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&g->items, ii);
				(void)df_hash_put(&dests, df_item_key(item->destination), 1);
			}
		}
		df_expect_i32_eq(t, 2, (int32_t)df_count_imports(&renamed), "auto-rename imports both sources", __FILE__,
		                 __LINE__);
		df_expect_size_eq(t, 2, dests.count, "auto-rename gives each source its own destination", __FILE__, __LINE__);
		df_hash_free(&dests);
	}
	df_import_analysis_result_free(&renamed);
	df_item_import_set_free(&no_previous);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void add_import_analysis_row(df_import_analysis_result* analysis, dd_string folder, dd_string src_path,
                                    dd_string dst_path, int64_t created_date)
{
	sys_file_info fi;
	memset(&fi, 0, sizeof fi);
	const bool src_exists = sys_path_info(src_path, &fi, NULL) == DD_OK;

	const dd_string folder_i = df_intern(folder);
	df_import_analysis_group* group = NULL;
	for (size_t i = 0; i < analysis->groups.count; ++i)
	{
		df_import_analysis_group* g = (df_import_analysis_group*)df_array_at(&analysis->groups, i);
		if (df_text_ieq(g->folder, folder_i))
		{
			group = g;
			break;
		}
	}
	if (group == NULL)
	{
		group = (df_import_analysis_group*)df_array_push(&analysis->groups);
		group->folder = folder_i;
		df_array_init(&group->items, sizeof(df_import_analysis_item));
	}

	df_import_analysis_item* row = (df_import_analysis_item*)df_array_push(&group->items);
	memset(row, 0, sizeof *row);
	row->source = df_intern(src_path);
	row->destination = df_intern(dst_path);
	row->action = DF_IMPORT_ACTION_IMPORT;
	row->created_date = created_date;
	row->source_fi = fi;
	row->source_exists = src_exists;
	row->import_rec.name = df_intern(sys_path_file_name(src_path));
	row->import_rec.modified = fi.modified;
	row->import_rec.size = fi.size;
	df_array_init(&row->sidecars, sizeof(df_import_sidecar_move));
}

static void import_copy_with_fresh_index(const df_status_sink* status, const df_import_analysis_result* analysis,
                                         const df_import_options* options, df_import_result* out)
{
	const df_async_mode prev = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_state index;
	df_index_state_init(&index, df_test_locations());
	(void)df_import_copy(&index, status, analysis, options, &df_test_cancel, df_test_cancel_gen, out);
	df_index_state_free(&index);
	df_async_set_mode(prev);
}

// A destination folder that cannot be created stops the run, but everything already imported into
// earlier folders still has to be recorded and rescanned. Returning from the middle of the walk lost
// both: a later run imported those files again as duplicates, and the index never saw them arrive.
static void should_keep_import_bookkeeping_when_a_folder_fails(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t ok_buf[DF_PATH_CAP];
		uint8_t blk_buf[DF_PATH_CAP];
		uint8_t s1_buf[DF_PATH_CAP];
		uint8_t s2_buf[DF_PATH_CAP];
		uint8_t d1_buf[DF_PATH_CAP];
		uint8_t d2_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-folder-fail"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest_ok = join_path(root, df_cs("a-ok"),
	                                    dd_slice_of(fixture_scratch->ok_buf, sizeof fixture_scratch->ok_buf));
	const dd_string dest_blocked = join_path(root, df_cs("b-blocked"),
	                                         dd_slice_of(fixture_scratch->blk_buf, sizeof fixture_scratch->blk_buf));
	make_dir_recursive(src);

	const dd_string s1 = join_path(src, df_cs("first.txt"),
	                               dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf));
	const dd_string s2 = join_path(src, df_cs("second.txt"),
	                               dd_slice_of(fixture_scratch->s2_buf, sizeof fixture_scratch->s2_buf));
	const dd_string d1 = join_path(dest_ok, df_cs("first.txt"),
	                               dd_slice_of(fixture_scratch->d1_buf, sizeof fixture_scratch->d1_buf));
	const dd_string d2 = join_path(dest_blocked, df_cs("second.txt"),
	                               dd_slice_of(fixture_scratch->d2_buf, sizeof fixture_scratch->d2_buf));
	write_test_text(s1, df_cs("first"));
	write_test_text(s2, df_cs("second"));
	// A file where the second destination folder needs to be, so creating it cannot succeed.
	write_test_text(dest_blocked, df_cs("in the way"));

	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	add_import_analysis_row(&analysis, dest_ok, s1, d1, 0);
	add_import_analysis_row(&analysis, dest_blocked, s2, d2, 0);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = root;

	recording_status status;
	recording_status_init(&status);
	df_import_result run;
	df_import_result_init(&run);
	import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

	df_expect_bool_eq(t, true, path_exists(d1), "the first folder was imported into", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("first.txt")),
	                 "and its row says so", __FILE__, __LINE__);

	// The whole point: the run stopped, but what it wrote is still accounted for.
	df_expect_u32_eq(t, 1, (uint32_t)run.imports.items.count, "the file that did arrive is recorded as imported",
	                 __FILE__, __LINE__);
	df_expect_text_ieq(t, dest_ok, run.folder, "and the run names the folder it reached", __FILE__, __LINE__);

	df_import_result_free(&run);
	recording_status_free(&status);
	df_import_analysis_result_free(&analysis);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A photo's date is its camera's clock, local time, and the file system keeps UTC: written unconverted, Explorer
// showed the imported file created hours from when the photo was taken, by the zone's offset that day.
static void should_set_imported_file_created_to_when_it_was_taken(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp_buf[DF_PATH_CAP];
		uint8_t dp_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-created"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);

	const dd_string src_path = join_path(src, df_cs("photo.txt"),
	                                     dd_slice_of(fixture_scratch->sp_buf, sizeof fixture_scratch->sp_buf));
	const dd_string dst_path = join_path(dest, df_cs("photo.txt"),
	                                     dd_slice_of(fixture_scratch->dp_buf, sizeof fixture_scratch->dp_buf));
	write_test_text(src_path, df_cs("photo"));

	// Summer, where a zone with daylight saving is furthest from UTC.
	const int64_t created_date = make_date_utc(2007, 9, 15, 7, 20, 2);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	add_import_analysis_row(&analysis, dest, src_path, dst_path, created_date);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = root;
	fixture_scratch->options.set_created_date = true;

	recording_status status;
	recording_status_init(&status);
	df_import_result run;
	df_import_result_init(&run);
	import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

	if (is_windows_semantics())
	{
		df_expect_u32_eq(t, 0, run.dates_unset, "the created date was set", __FILE__, __LINE__);
		int64_t expected_utc = 0;
		(void)sys_local_to_utc(created_date, &expected_utc);
		sys_file_info fi;
		memset(&fi, 0, sizeof fi);
		(void)sys_path_info(dst_path, &fi, NULL);
		df_expect_date_eq(t, expected_utc, fi.created, "the file was created when the photo was taken, in local time",
		                  __FILE__, __LINE__);
	}
	else
	{
		// Linux keeps no creation time a program can set, so the run counts the date it was asked for and could not write.
		df_expect_u32_eq(t, 1, run.dates_unset,
		                 "a created date the file system refuses is counted, not reported as set", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists(dst_path), "while the file itself arrives", __FILE__, __LINE__);
	}

	df_import_result_free(&run);
	recording_status_free(&status);
	df_import_analysis_result_free(&analysis);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Import holds each reviewed row to the file that was reviewed, and lets the file system prove a
// destination is free rather than asking and then writing.
static void should_revalidate_import_rows(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t k_buf[DF_PATH_CAP];
		uint8_t ch_buf[DF_PATH_CAP];
		uint8_t cl_buf[DF_PATH_CAP];
		uint8_t dk_buf[DF_PATH_CAP];
		uint8_t dch_buf[DF_PATH_CAP];
		uint8_t dcl_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-revalidate"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);
	make_dir_recursive(dest);

	const dd_string s_keep = join_path(src, df_cs("keep.txt"),
	                                   dd_slice_of(fixture_scratch->k_buf, sizeof fixture_scratch->k_buf));
	const dd_string s_changed = join_path(src, df_cs("changed.txt"),
	                                      dd_slice_of(fixture_scratch->ch_buf, sizeof fixture_scratch->ch_buf));
	const dd_string s_claimed = join_path(src, df_cs("claimed.txt"),
	                                      dd_slice_of(fixture_scratch->cl_buf, sizeof fixture_scratch->cl_buf));
	write_test_text(s_keep, df_cs("keep"));
	write_test_text(s_changed, df_cs("changed"));
	write_test_text(s_claimed, df_cs("claimed"));

	const df_folder_scan_item items[3] = {make_import_test_item(s_keep, df_string_empty()),
	                                      make_import_test_item(s_changed, df_string_empty()),
	                                      make_import_test_item(s_claimed, df_string_empty())};

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.collision = DF_COLLISION_SKIP;

	df_item_import_set no_prev;
	df_item_import_set_init(&no_prev);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 3}, &fixture_scratch->options, &no_prev,
	                                       &df_test_cancel, df_test_cancel_gen, &analysis)))
	{
		df_expect_i32_eq(t, 3, (int32_t)df_count_imports(&analysis), "three files to import", __FILE__, __LINE__);

		const dd_string d_keep = join_path(dest, df_cs("keep.txt"),
		                                   dd_slice_of(fixture_scratch->dk_buf, sizeof fixture_scratch->dk_buf));
		const dd_string d_changed = join_path(dest, df_cs("changed.txt"),
		                                      dd_slice_of(fixture_scratch->dch_buf, sizeof fixture_scratch->dch_buf));
		const dd_string d_claimed = join_path(dest, df_cs("claimed.txt"),
		                                      dd_slice_of(fixture_scratch->dcl_buf, sizeof fixture_scratch->dcl_buf));

		write_test_text(s_changed, df_cs("changed after review"));
		write_test_text(d_claimed, df_cs("not yours"));

		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("keep.txt")),
		                 "unchanged row imports", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("changed.txt")),
		                 "changed source is refused", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("claimed.txt")),
		                 "claimed destination is refused", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2, (int32_t)run.refused, "both refusals are reported so the run can say why", __FILE__,
		                 __LINE__);
		// And it does say why, in the completion the view shows - which is the first one reported, so
		// an explanation added by the caller after the copy had completed never reached the user.
		df_expect_bool_eq(t, true, txt_contains(df_cs(status.completion), df_tt(DF_T_SYNC_ANALYSIS_CHANGED)),
		                  "the run explains that files changed since the review", __FILE__, __LINE__);

		df_expect_bool_eq(t, true, path_exists(d_keep), "unchanged row was imported", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, path_exists(d_changed), "refused row wrote nothing", __FILE__, __LINE__);

		df_array read_buf;
		df_array_init(&read_buf, sizeof(uint8_t));
		df_expect_text_ieq(t, df_cs("not yours"), read_test_text(d_claimed, &read_buf),
		                   "claimed destination was not overwritten", __FILE__, __LINE__);
		df_array_free(&read_buf);

		df_import_result_free(&run);
		recording_status_free(&status);
	}
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&no_prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A sidecar is part of the group the user reviewed, not a detail of it. The primary was held to the
// file that was reviewed and its sidecars were not, so a sidecar edited since the review travelled
// with an approved file as content nobody approved.
static void should_revalidate_import_sidecars(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t k_buf[DF_PATH_CAP];
		uint8_t kx_buf[DF_PATH_CAP];
		uint8_t r_buf[DF_PATH_CAP];
		uint8_t rx_buf[DF_PATH_CAP];
		uint8_t dkx_buf[DF_PATH_CAP];
		uint8_t dr_buf[DF_PATH_CAP];
		uint8_t drx_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-sidecar-revalidate"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);
	make_dir_recursive(dest);

	const dd_string s_keep = join_path(src, df_cs("keep.txt"),
	                                   dd_slice_of(fixture_scratch->k_buf, sizeof fixture_scratch->k_buf));
	const dd_string s_keep_xmp = join_path(src, df_cs("keep.xmp"),
	                                       dd_slice_of(fixture_scratch->kx_buf, sizeof fixture_scratch->kx_buf));
	const dd_string s_racing = join_path(src, df_cs("racing.txt"),
	                                     dd_slice_of(fixture_scratch->r_buf, sizeof fixture_scratch->r_buf));
	const dd_string s_racing_xmp = join_path(src, df_cs("racing.xmp"),
	                                         dd_slice_of(fixture_scratch->rx_buf, sizeof fixture_scratch->rx_buf));
	write_test_text(s_keep, df_cs("media"));
	write_test_text(s_keep_xmp, df_cs("sidecar"));
	write_test_text(s_racing, df_cs("media"));
	write_test_text(s_racing_xmp, df_cs("sidecar"));

	const df_folder_scan_item items[2] = {make_import_test_item(s_keep, df_cs("keep.xmp")),
	                                      make_import_test_item(s_racing, df_cs("racing.xmp"))};

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.collision = DF_COLLISION_SKIP;

	df_item_import_set no_prev;
	df_item_import_set_init(&no_prev);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 2}, &fixture_scratch->options, &no_prev,
	                                       &df_test_cancel, df_test_cancel_gen, &analysis)))
	{
		df_expect_i32_eq(t, 2, (int32_t)df_count_imports(&analysis), "both groups are planned", __FILE__, __LINE__);

		// Only the sidecar changes. The file it describes is exactly what was reviewed, so nothing the
		// primary is held to can see this.
		write_test_text(s_racing_xmp, df_cs("edited since review"));

		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("keep.txt")),
		                 "an unchanged group imports", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  path_exists(
							  join_path(dest, df_cs("keep.xmp"),
		                                dd_slice_of(fixture_scratch->dkx_buf, sizeof fixture_scratch->dkx_buf))),
		                  "and brings its sidecar", __FILE__, __LINE__);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("racing.txt")),
		                 "a group whose sidecar changed is refused", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, (int32_t)run.refused, "and is reported as a refusal so the run can say why", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, false,
		                  path_exists(join_path(dest, df_cs("racing.txt"),
		                                        dd_slice_of(fixture_scratch->dr_buf, sizeof fixture_scratch->dr_buf))),
		                  "the refused group wrote nothing", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  path_exists(
							  join_path(dest, df_cs("racing.xmp"),
		                                dd_slice_of(fixture_scratch->drx_buf, sizeof fixture_scratch->drx_buf))),
		                  "not even the sidecar that changed", __FILE__, __LINE__);

		df_import_result_free(&run);
		recording_status_free(&status);
	}
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&no_prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The RAW and the JPEG of one shot share an XMP by base name, so both rows name it. The group travels
// once: a second row carrying the sidecar again collided with the copy the first had just written.
// Under Replace that refused the JPEG outright, and under Skip the JPEG was blocked by its own twin.
static void should_import_a_shared_sidecar_once(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sc_buf[DF_PATH_CAP];
		uint8_t dop_buf[DF_PATH_CAP];
		uint8_t cr2_buf[DF_PATH_CAP];
		uint8_t jpg_buf[DF_PATH_CAP];
		uint8_t dxmp_buf[DF_PATH_CAP];
		uint8_t ddop_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	static const struct
	{
		df_collision_policy policy;
		bool move;
	} cases[] = {
		{DF_COLLISION_REPLACE, false}, {DF_COLLISION_REPLACE, true},      {DF_COLLISION_SKIP, false},
		{DF_COLLISION_SKIP, true},     {DF_COLLISION_AUTO_RENAME, false}, {DF_COLLISION_AUTO_RENAME, true},
	};

	for (size_t ci = 0; ci < sizeof cases / sizeof cases[0]; ++ci)
	{
		const df_collision_policy policy = cases[ci].policy;
		const bool move = cases[ci].move;

		const dd_string root = df_test_temps_next_folder(df_cs("import-shared-sidecar"),
		                                                 dd_slice_of(fixture_scratch->root_buf,
		                                                             sizeof fixture_scratch->root_buf));
		const dd_string src = join_path(root, df_cs("source"),
		                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
		const dd_string dest = join_path(root, df_cs("dest"),
		                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
		make_dir_recursive(src);
		make_dir_recursive(dest);

		const dd_string sidecar = join_path(src, df_cs("shot.xmp"),
		                                    dd_slice_of(fixture_scratch->sc_buf, sizeof fixture_scratch->sc_buf));
		const dd_string dop = join_path(src, df_cs("shot.dop"),
		                                dd_slice_of(fixture_scratch->dop_buf, sizeof fixture_scratch->dop_buf));
		const dd_string cr2 = join_path(src, df_cs("shot.cr2"),
		                                dd_slice_of(fixture_scratch->cr2_buf, sizeof fixture_scratch->cr2_buf));
		const dd_string jpg = join_path(src, df_cs("shot.jpg"),
		                                dd_slice_of(fixture_scratch->jpg_buf, sizeof fixture_scratch->jpg_buf));
		write_test_text(sidecar, df_cs("shared sidecar"));
		write_test_text(dop, df_cs("shared adjustments"));
		write_test_text(cr2, df_cs("shot.cr2"));
		write_test_text(jpg, df_cs("shot.jpg"));

		const df_folder_scan_item items[2] = {make_import_test_item(cr2, df_cs("shot.xmp;shot.dop")),
		                                      make_import_test_item(jpg, df_cs("shot.xmp;shot.dop"))};

		memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
		fixture_scratch->options.dest_folder = dest;
		fixture_scratch->options.collision = policy;
		fixture_scratch->options.is_move = move;

		df_item_import_set no_prev;
		df_item_import_set_init(&no_prev);
		df_import_analysis_result analysis;
		df_import_analysis_result_init(&analysis);
		if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 2}, &fixture_scratch->options,
		                                       &no_prev, &df_test_cancel, df_test_cancel_gen, &analysis)))
		{
			df_expect_i32_eq(t, 2, (int32_t)df_count_imports(&analysis), "both files of the shot are planned", __FILE__,
			                 __LINE__);

			recording_status status;
			recording_status_init(&status);
			df_import_result run;
			df_import_result_init(&run);
			import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

			df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("shot.cr2")),
			                 "the raw imports", __FILE__, __LINE__);
			df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("shot.jpg")),
			                 "and so does the jpeg", __FILE__, __LINE__);

			df_array read_buf;
			df_array_init(&read_buf, sizeof(uint8_t));
			df_expect_text_ieq(t, df_cs("shared sidecar"),
			                   read_test_text(join_path(dest, df_cs("shot.xmp"),
			                                            dd_slice_of(fixture_scratch->dxmp_buf,
			                                                        sizeof fixture_scratch->dxmp_buf)),
			                                  &read_buf),
			                   "the sidecar they share arrives once", __FILE__, __LINE__);
			df_expect_bool_eq(t, !move, path_exists(sidecar),
			                  "Move releases the shared source after both primary writes", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("shared adjustments"),
			                   read_test_text(join_path(dest, df_cs("shot.dop"),
			                                            dd_slice_of(fixture_scratch->ddop_buf,
			                                                        sizeof fixture_scratch->ddop_buf)),
			                                  &read_buf),
			                   "each dependency is published once per row, not once per new companion", __FILE__,
			                   __LINE__);
			df_expect_bool_eq(t, !move, path_exists(dop), "the second shared source has the same lifetime", __FILE__,
			                  __LINE__);
			df_array_free(&read_buf);

			df_import_result_free(&run);
			recording_status_free(&status);
		}
		df_import_analysis_result_free(&analysis);
		df_item_import_set_free(&no_prev);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// docs/faces.md#62-marks: a picture an import moves takes the marks the user put on its faces with it; one it copies
// leaves them with the original.
static void should_take_face_marks_with_a_picture_an_import_moves(dd_test* t)
{
	struct
	{
		df_index_state index;
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp_buf[DF_PATH_CAP];
		uint8_t dp_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const df_async_mode prev = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_state_init(&fixture_scratch->index, df_test_locations());
	for (int32_t mi = 0; mi < 2; ++mi)
	{
		const bool move = mi != 0;
		const dd_string root = df_test_temps_next_folder(df_cs("import-face-marks"),
		                                                 dd_slice_of(fixture_scratch->root_buf,
		                                                             sizeof fixture_scratch->root_buf));
		const dd_string src = join_path(root, df_cs("source"),
		                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
		const dd_string dest = join_path(root, df_cs("dest"),
		                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
		make_dir_recursive(src);
		make_dir_recursive(dest);

		const dd_string source = join_path(src, df_cs("photo.jpg"),
		                                   dd_slice_of(fixture_scratch->sp_buf, sizeof fixture_scratch->sp_buf));
		const dd_string destination = join_path(dest, df_cs("photo.jpg"),
		                                        dd_slice_of(fixture_scratch->dp_buf, sizeof fixture_scratch->dp_buf));
		write_test_text(source, df_cs("media"));

		df_face_book* book = &fixture_scratch->index.faces->book;
		df_placement_batch batch;
		memset(&batch, 0, sizeof batch);
		df_array_init(&batch.faces, sizeof(df_face_ref));
		df_face_ref* ref = (df_face_ref*)df_array_push(&batch.faces);
		if (ref != NULL)
		{
			memset(ref, 0, sizeof *ref);
			ref->path = df_intern(source);
			ref->box = (df_rectd){0.1, 0.1, 0.2, 0.2};
		}
		df_placed_faces placed;
		df_placed_faces_init(&placed);
		(void)df_face_book_place(book, (df_placement_batch_view){&batch, 1}, DF_FACE_ACTION_HIDE,
		                         df_face_book_generation(book), &placed);
		df_placed_faces_free(&placed);
		df_array_free(&batch.faces);

		const df_folder_scan_item item = make_import_test_item(source, df_string_empty());
		memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
		fixture_scratch->options.dest_folder = dest;
		fixture_scratch->options.is_move = move;

		df_item_import_set no_prev;
		df_item_import_set_init(&no_prev);
		df_import_analysis_result analysis;
		df_import_analysis_result_init(&analysis);
		if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &fixture_scratch->options,
		                                       &no_prev, &df_test_cancel, df_test_cancel_gen, &analysis)))
		{
			recording_status status;
			recording_status_init(&status);
			df_import_result run;
			df_import_result_init(&run);
			(void)df_import_copy(&fixture_scratch->index, &status.sink, &analysis, &fixture_scratch->options,
			                     &df_test_cancel, df_test_cancel_gen, &run);
			df_import_result_free(&run);
			recording_status_free(&status);
		}
		df_import_analysis_result_free(&analysis);
		df_item_import_set_free(&no_prev);

		df_expect_bool_eq(t, true, path_exists(destination), "the picture is imported", __FILE__, __LINE__);

		df_array src_marks;
		df_array dst_marks;
		df_array_init(&src_marks, sizeof(df_face_mark));
		df_array_init(&dst_marks, sizeof(df_face_mark));
		(void)df_face_book_marks(book, source, &src_marks);
		(void)df_face_book_marks(book, destination, &dst_marks);
		df_expect_i32_eq(t, move ? 0 : 1, (int32_t)src_marks.count,
		                 move ? "moved, its marks leave the source" : "copied, the original keeps its marks", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, move ? 1 : 0, (int32_t)dst_marks.count,
		                 move ? "and arrive with it" : "and the copy starts without", __FILE__, __LINE__);
		for (size_t i = 0; i < src_marks.count; ++i)
		{
			df_face_mark_free((df_face_mark*)df_array_at(&src_marks, i));
		}
		for (size_t i = 0; i < dst_marks.count; ++i)
		{
			df_face_mark_free((df_face_mark*)df_array_at(&dst_marks, i));
		}
		df_array_free(&src_marks);
		df_array_free(&dst_marks);
	}
	df_index_state_free(&fixture_scratch->index);
	df_async_set_mode(prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_preserve_shared_import_sidecars_after_auto_rename(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sj[DF_PATH_CAP];
		uint8_t sn[DF_PATH_CAP];
		uint8_t sx[DF_PATH_CAP];
		uint8_t dn1[DF_PATH_CAP];
		uint8_t dn2[DF_PATH_CAP];
		uint8_t b1[DF_PATH_CAP];
		uint8_t b2[DF_PATH_CAP];
		uint8_t b3[DF_PATH_CAP];
		uint8_t b4[DF_PATH_CAP];
		uint8_t b5[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	for (int32_t mi = 0; mi < 2; ++mi)
	{
		const bool move = mi != 0;
		const dd_string root = df_test_temps_next_folder(df_cs("import-shared-renamed"),
		                                                 dd_slice_of(fixture_scratch->root_buf,
		                                                             sizeof fixture_scratch->root_buf));
		const dd_string src = join_path(root, df_cs("source"),
		                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
		const dd_string dest = join_path(root, df_cs("dest"),
		                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
		make_dir_recursive(src);
		make_dir_recursive(dest);

		const dd_string src_jpg = join_path(src, df_cs("shot.jpg"),
		                                    dd_slice_of(fixture_scratch->sj, sizeof fixture_scratch->sj));
		const dd_string src_nef = join_path(src, df_cs("shot.nef"),
		                                    dd_slice_of(fixture_scratch->sn, sizeof fixture_scratch->sn));
		const dd_string src_xmp = join_path(src, df_cs("shot.xmp"),
		                                    dd_slice_of(fixture_scratch->sx, sizeof fixture_scratch->sx));
		write_test_text(src_jpg, df_cs("jpeg"));
		write_test_text(src_nef, df_cs("raw"));
		write_test_text(src_xmp, df_cs("shared metadata"));
		write_test_text(join_path(dest, df_cs("shot.nef"),
		                          dd_slice_of(fixture_scratch->dn1, sizeof fixture_scratch->dn1)),
		                df_cs("existing raw"));
		write_test_text(join_path(dest, df_cs("shot (2).nef"),
		                          dd_slice_of(fixture_scratch->dn2, sizeof fixture_scratch->dn2)),
		                df_cs("another raw"));

		const df_folder_scan_item items[3] = {make_import_test_item(src_jpg, df_cs("shot.xmp")),
		                                      make_import_test_item(src_nef, df_cs("shot.xmp")),
		                                      make_import_test_item(src_xmp, df_string_empty())};

		memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
		fixture_scratch->options.dest_folder = dest;
		fixture_scratch->options.is_move = move;
		fixture_scratch->options.collision = DF_COLLISION_AUTO_RENAME;

		df_item_import_set no_prev;
		df_item_import_set_init(&no_prev);
		df_import_analysis_result analysis;
		df_import_analysis_result_init(&analysis);
		if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 3}, &fixture_scratch->options,
		                                       &no_prev, &df_test_cancel, df_test_cancel_gen, &analysis)))
		{
			recording_status status;
			recording_status_init(&status);
			df_import_result imported;
			df_import_result_init(&imported);
			import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &imported);

			df_array read_buf;
			df_array_init(&read_buf, sizeof(uint8_t));

			df_expect_text_ieq(t, df_cs("raw"),
			                   read_test_text(join_path(dest, df_cs("shot (3).nef"),
			                                            dd_slice_of(fixture_scratch->b1, sizeof fixture_scratch->b1)),
			                                  &read_buf),
			                   "the RAW follows its reviewed rename", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("shared metadata"),
			                   read_test_text(join_path(dest, df_cs("shot (3).xmp"),
			                                            dd_slice_of(fixture_scratch->b2, sizeof fixture_scratch->b2)),
			                                  &read_buf),
			                   "the renamed RAW receives its matching metadata", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("jpeg"),
			                   read_test_text(join_path(dest, df_cs("shot.jpg"),
			                                            dd_slice_of(fixture_scratch->b3, sizeof fixture_scratch->b3)),
			                                  &read_buf),
			                   "the JPEG keeps its free name", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("shared metadata"),
			                   read_test_text(join_path(dest, df_cs("shot.xmp"),
			                                            dd_slice_of(fixture_scratch->b4, sizeof fixture_scratch->b4)),
			                                  &read_buf),
			                   "both destinations receive the shared metadata", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("existing raw"),
			                   read_test_text(join_path(dest, df_cs("shot.nef"),
			                                            dd_slice_of(fixture_scratch->dn1, sizeof fixture_scratch->dn1)),
			                                  &read_buf),
			                   "the first collision survives", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("another raw"),
			                   read_test_text(join_path(dest, df_cs("shot (2).nef"),
			                                            dd_slice_of(fixture_scratch->dn2, sizeof fixture_scratch->dn2)),
			                                  &read_buf),
			                   "the second collision survives", __FILE__, __LINE__);
			df_expect_bool_eq(t, false,
			                  path_exists(join_path(dest, df_cs("shot (2).xmp"),
			                                        dd_slice_of(fixture_scratch->b5, sizeof fixture_scratch->b5))),
			                  "no standalone companion is auto-renamed", __FILE__, __LINE__);
			df_expect_size_eq(t, 2, df_count_imports(&analysis), "automatic companions do not become independent rows",
			                  __FILE__, __LINE__);
			df_expect_size_eq(t, 2, imported.imports.items.count, "both primary imports are recorded", __FILE__,
			                  __LINE__);
			df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("shot.jpg")),
			                 "the JPEG reports success", __FILE__, __LINE__);
			df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("shot.nef")),
			                 "the RAW reports success", __FILE__, __LINE__);
			df_expect_bool_eq(t, !move, path_exists(src_jpg), "only a completed Move removes its sources", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, !move, path_exists(src_nef), "only a completed Move removes its sources", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, !move, path_exists(src_xmp), "only a completed Move removes its sources", __FILE__,
			                  __LINE__);

			df_array_free(&read_buf);
			df_import_result_free(&imported);
			recording_status_free(&status);
		}
		df_import_analysis_result_free(&analysis);
		df_item_import_set_free(&no_prev);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct unfinished_sidecar_hook_ctx
{
	df_item_status outcome;
	dd_string dest;
	recording_status* status;
	bool first_write;
} unfinished_sidecar_hook_ctx;

static bool unfinished_sidecar_write_override(void* ctx, dd_string path, df_file_op_result* out_res)
{
	(void)path;
	(void)out_res;
	unfinished_sidecar_hook_ctx* c = (unfinished_sidecar_hook_ctx*)ctx;
	if (c->first_write)
	{
		c->first_write = false;
		if (c->outcome == DF_ITEM_FAIL)
		{
			uint8_t p[DF_PATH_CAP];
			write_test_text(join_path(c->dest, df_cs("shot.jpg"), dd_slice_of(p, sizeof p)), df_cs("new occupant"));
		}
		if (c->outcome == DF_ITEM_CANCEL)
		{
			c->status->canceled = true;
		}
	}
	return false;
}

static void should_keep_shared_import_sidecars_for_unfinished_sources(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sj[DF_PATH_CAP];
		uint8_t sn[DF_PATH_CAP];
		uint8_t sx[DF_PATH_CAP];
		uint8_t dn[DF_PATH_CAP];
		uint8_t dx_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	static const df_item_status outcomes[] = {DF_ITEM_IGNORE, DF_ITEM_FAIL, DF_ITEM_CANCEL};
	for (size_t oi = 0; oi < sizeof outcomes / sizeof outcomes[0]; ++oi)
	{
		const df_item_status outcome = outcomes[oi];
		const dd_string root = df_test_temps_next_folder(df_cs("import-shared-unfinished"),
		                                                 dd_slice_of(fixture_scratch->root_buf,
		                                                             sizeof fixture_scratch->root_buf));
		const dd_string src = join_path(root, df_cs("source"),
		                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
		const dd_string dest = join_path(root, df_cs("dest"),
		                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
		make_dir_recursive(src);
		make_dir_recursive(dest);

		const dd_string src_jpg = join_path(src, df_cs("shot.jpg"),
		                                    dd_slice_of(fixture_scratch->sj, sizeof fixture_scratch->sj));
		const dd_string src_nef = join_path(src, df_cs("shot.nef"),
		                                    dd_slice_of(fixture_scratch->sn, sizeof fixture_scratch->sn));
		const dd_string src_xmp = join_path(src, df_cs("shot.xmp"),
		                                    dd_slice_of(fixture_scratch->sx, sizeof fixture_scratch->sx));
		write_test_text(src_jpg, df_cs("jpeg"));
		write_test_text(src_nef, df_cs("raw"));
		write_test_text(src_xmp, df_cs("shared metadata"));
		if (outcome == DF_ITEM_IGNORE)
		{
			write_test_text(join_path(dest, df_cs("shot.nef"),
			                          dd_slice_of(fixture_scratch->dn, sizeof fixture_scratch->dn)),
			                df_cs("existing raw"));
		}

		const df_folder_scan_item items[3] = {make_import_test_item(src_jpg, df_cs("shot.xmp")),
		                                      make_import_test_item(src_nef, df_cs("shot.xmp")),
		                                      make_import_test_item(src_xmp, df_string_empty())};

		memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
		fixture_scratch->options.dest_folder = dest;
		fixture_scratch->options.is_move = true;
		fixture_scratch->options.collision = DF_COLLISION_SKIP;

		df_item_import_set no_prev;
		df_item_import_set_init(&no_prev);
		df_import_analysis_result analysis;
		df_import_analysis_result_init(&analysis);
		if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 3}, &fixture_scratch->options,
		                                       &no_prev, &df_test_cancel, df_test_cancel_gen, &analysis)))
		{
			recording_status status;
			recording_status_init(&status);
			unfinished_sidecar_hook_ctx hook_ctx = {outcome, dest, &status, true};
			df_test_import_sidecar_write_override(unfinished_sidecar_write_override, &hook_ctx);

			df_import_result run;
			df_import_result_init(&run);
			import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);
			df_test_import_sidecar_write_override(NULL, NULL);

			df_array read_buf;
			df_array_init(&read_buf, sizeof(uint8_t));
			df_expect_text_ieq(t, df_cs("shared metadata"), read_test_text(src_xmp, &read_buf),
			                   "the unfinished source retains its authored sidecar", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("shared metadata"),
			                   read_test_text(join_path(dest, df_cs("shot.xmp"),
			                                            dd_slice_of(fixture_scratch->dx_buf,
			                                                        sizeof fixture_scratch->dx_buf)),
			                                  &read_buf),
			                   "the completed source also has its sidecar, even if an earlier row rolled back",
			                   __FILE__, __LINE__);

			if (outcome == DF_ITEM_FAIL)
			{
				df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("shot.jpg")),
				                 "the raced JPEG is refused", __FILE__, __LINE__);
				df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("shot.nef")),
				                 "the RAW still arrives whole", __FILE__, __LINE__);
				df_expect_text_ieq(t, df_cs("jpeg"), read_test_text(src_jpg, &read_buf), "the refused primary stays",
				                   __FILE__, __LINE__);
			}
			else
			{
				df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("shot.jpg")),
				                 "the JPEG completed", __FILE__, __LINE__);
				df_expect_i32_eq(t, (int32_t)outcome, (int32_t)recording_status_of(&status, df_cs("shot.nef")),
				                 "the RAW has the expected unfinished result", __FILE__, __LINE__);
				df_expect_text_ieq(t, df_cs("raw"), read_test_text(src_nef, &read_buf), "the unfinished primary stays",
				                   __FILE__, __LINE__);
			}

			df_array_free(&read_buf);
			df_import_result_free(&run);
			recording_status_free(&status);
		}
		df_import_analysis_result_free(&analysis);
		df_item_import_set_free(&no_prev);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Replace is the one policy that writes over a file instead of proving the name is free, so it is
// the one that has to prove the file is still the one that was reviewed.
static void should_revalidate_replaced_import_destinations(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t ss_buf[DF_PATH_CAP];
		uint8_t sr_buf[DF_PATH_CAP];
		uint8_t ds_buf[DF_PATH_CAP];
		uint8_t dr_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-replace-revalidate"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);
	make_dir_recursive(dest);

	const dd_string s_stable = join_path(src, df_cs("stable.txt"),
	                                     dd_slice_of(fixture_scratch->ss_buf, sizeof fixture_scratch->ss_buf));
	const dd_string s_racing = join_path(src, df_cs("racing.txt"),
	                                     dd_slice_of(fixture_scratch->sr_buf, sizeof fixture_scratch->sr_buf));
	const dd_string d_stable = join_path(dest, df_cs("stable.txt"),
	                                     dd_slice_of(fixture_scratch->ds_buf, sizeof fixture_scratch->ds_buf));
	const dd_string d_racing = join_path(dest, df_cs("racing.txt"),
	                                     dd_slice_of(fixture_scratch->dr_buf, sizeof fixture_scratch->dr_buf));
	write_test_text(s_stable, df_cs("new stable"));
	write_test_text(s_racing, df_cs("new racing"));
	write_test_text(d_stable, df_cs("old stable"));
	write_test_text(d_racing, df_cs("old racing"));

	const df_folder_scan_item items[2] = {make_import_test_item(s_stable, df_string_empty()),
	                                      make_import_test_item(s_racing, df_string_empty())};

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.collision = DF_COLLISION_REPLACE;

	df_item_import_set no_prev;
	df_item_import_set_init(&no_prev);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){items, 2}, &fixture_scratch->options, &no_prev,
	                                       &df_test_cancel, df_test_cancel_gen, &analysis)))
	{
		df_expect_i32_eq(t, 2, (int32_t)df_count_imports(&analysis), "replace imports over both destinations", __FILE__,
		                 __LINE__);

		write_test_text(d_racing, df_cs("edited since review"));

		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("stable.txt")),
		                 "reviewed destination is replaced", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("racing.txt")),
		                 "changed destination is refused", __FILE__, __LINE__);

		df_array read_buf;
		df_array_init(&read_buf, sizeof(uint8_t));
		df_expect_text_ieq(t, df_cs("new stable"), read_test_text(d_stable, &read_buf),
		                   "reviewed destination took the new file", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("edited since review"), read_test_text(d_racing, &read_buf),
		                   "changed destination was left alone", __FILE__, __LINE__);
		df_array_free(&read_buf);

		df_import_result_free(&run);
		recording_status_free(&status);
	}
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&no_prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool change_source_after_copy(void* ctx, dd_string path, df_file_op_result* result)
{
	const dd_string source = *(const dd_string*)ctx;
	result->code = copy_file_local(source, path, false) && write_test_text(source, df_cs("newer source metadata"))
	                   ? DF_FILE_OP_OK
	                   : DF_FILE_OP_FAILED;
	return true;
}

// Failure to clean up a changed companion must not hide a completed move or lose the new metadata.
static void should_keep_completed_import_move(dd_test* t)
{
	char path[DF_PATH_CAP];
	const dd_string root = df_intern(df_test_temps_next_folder(df_cs("move-cleanup"), dd_slice_of(path, sizeof path)));
	const dd_string dest = df_intern(join_path(root, df_cs("dest"), dd_slice_of(path, sizeof path)));
	make_dir_recursive(dest);
	const dd_string source = df_intern(join_path(root, df_cs("photo.jpg"), dd_slice_of(path, sizeof path)));
	dd_string sidecar = df_intern(join_path(root, df_cs("photo.xmp"), dd_slice_of(path, sizeof path)));
	write_test_text(source, df_cs("media"));
	write_test_text(sidecar, df_cs("original"));
	const df_folder_scan_item item = make_import_test_item(source, df_cs("photo.xmp"));
	const df_import_options options = {.dest_folder = dest, .is_move = true, .collision = DF_COLLISION_SKIP};
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &options, NULL, &df_test_cancel,
	                                       df_test_cancel_gen, &analysis)))
	{
		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		df_test_import_sidecar_write_override(change_source_after_copy, &sidecar);
		DD_EXPECT_OK(t, df_import_copy(NULL, &status.sink, &analysis, &options, &df_test_cancel, df_test_cancel_gen,
		                               &run));
		df_test_import_sidecar_write_override(NULL, NULL);
		DD_EXPECT(t, run.moved.count == 1 && run.created.count == 1 && run.failures.count == 0);
		DD_EXPECT(t, run.sidecars_left == 1 && path_exists(sidecar) && !path_exists(source));
		DD_EXPECT(t, path_exists(join_path(dest, df_cs("photo.jpg"), dd_slice_of(path, sizeof path))));
		DD_EXPECT(t, recording_status_of(&status, df_cs("photo.jpg")) == DF_ITEM_SUCCESS);
		df_import_result_free(&run);
		recording_status_free(&status);
	}
	df_import_analysis_result_free(&analysis);
}

static void edit_import_sidecar(void* ctx, dd_string path)
{
	(void)ctx;
	write_test_text(path, df_cs("my edits"));
}

// A new primary takes the destination after review. Another writer edits our sidecar before rollback.
static void should_preserve_edited_import_sidecar(dd_test* t)
{
	char path[DF_PATH_CAP];
	const dd_string root = df_intern(df_test_temps_next_folder(df_cs("import-edited"), dd_slice_of(path, sizeof path)));
	const dd_string dest = df_intern(join_path(root, df_cs("dest"), dd_slice_of(path, sizeof path)));
	make_dir_recursive(dest);
	const dd_string source = df_intern(join_path(root, df_cs("photo.jpg"), dd_slice_of(path, sizeof path)));
	write_test_text(source, df_cs("media"));
	write_test_text(join_path(root, df_cs("photo.xmp"), dd_slice_of(path, sizeof path)), df_cs("original"));
	const df_folder_scan_item item = make_import_test_item(source, df_cs("photo.xmp"));
	const df_import_options options = {.dest_folder = dest, .collision = DF_COLLISION_REPLACE};
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &options, NULL, &df_test_cancel,
	                                       df_test_cancel_gen, &analysis)))
	{
		write_test_text(join_path(dest, df_cs("photo.jpg"), dd_slice_of(path, sizeof path)), df_cs("claimed"));
		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		df_test_before_import_rollback_cleanup(edit_import_sidecar, NULL);
		DD_EXPECT_OK(t, df_import_copy(NULL, &status.sink, &analysis, &options, &df_test_cancel, df_test_cancel_gen,
		                               &run));
		df_test_before_import_rollback_cleanup(NULL, NULL);
		DD_EXPECT(t, run.failures.count == 1);
		df_array bytes;
		df_array_init(&bytes, sizeof(uint8_t));
		const dd_string sidecar = join_path(dest, df_cs("photo.xmp"), dd_slice_of(path, sizeof path));
		df_expect_text_ieq(t, df_cs("my edits"), read_test_text(sidecar, &bytes), "external edit survives", __FILE__,
		                   __LINE__);
		df_array_free(&bytes);
		df_import_result_free(&run);
		recording_status_free(&status);
	}
	df_import_analysis_result_free(&analysis);
}

static void should_restore_replaced_import_sidecars_when_primary_write_fails(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp[DF_PATH_CAP];
		uint8_t sx[DF_PATH_CAP];
		uint8_t dp[DF_PATH_CAP];
		uint8_t dx[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!is_windows_semantics())
	{
		dd_test_skip(t, "Windows file-locking test");
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	for (int32_t mi = 0; mi < 2; ++mi)
	{
		const bool is_move = mi != 0;
		const dd_string root = df_test_temps_next_folder(is_move ? df_cs("import-move-sidecar-rollback")
		                                                         : df_cs("import-copy-sidecar-rollback"),
		                                                 dd_slice_of(fixture_scratch->root_buf,
		                                                             sizeof fixture_scratch->root_buf));
		const dd_string src = join_path(root, df_cs("source"),
		                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
		const dd_string dest = join_path(root, df_cs("dest"),
		                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
		make_dir_recursive(src);
		make_dir_recursive(dest);

		const dd_string source = join_path(src, df_cs("photo.jpg"),
		                                   dd_slice_of(fixture_scratch->sp, sizeof fixture_scratch->sp));
		const dd_string source_sidecar = join_path(src, df_cs("photo.xmp"),
		                                           dd_slice_of(fixture_scratch->sx, sizeof fixture_scratch->sx));
		const dd_string destination = join_path(dest, df_cs("photo.jpg"),
		                                        dd_slice_of(fixture_scratch->dp, sizeof fixture_scratch->dp));
		const dd_string destination_sidecar = join_path(dest, df_cs("photo.xmp"),
		                                                dd_slice_of(fixture_scratch->dx, sizeof fixture_scratch->dx));
		write_test_text(source, df_cs("new media"));
		write_test_text(source_sidecar, df_cs("new xmp"));
		write_test_text(destination, df_cs("old media"));
		write_test_text(destination_sidecar, df_cs("old xmp"));

		const df_folder_scan_item item = make_import_test_item(source, df_cs("photo.xmp"));
		memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
		fixture_scratch->options.dest_folder = dest;
		fixture_scratch->options.collision = DF_COLLISION_REPLACE;
		fixture_scratch->options.is_move = is_move;

		df_item_import_set no_prev;
		df_item_import_set_init(&no_prev);
		df_import_analysis_result analysis;
		df_import_analysis_result_init(&analysis);
		if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &fixture_scratch->options,
		                                       &no_prev, &df_test_cancel, df_test_cancel_gen, &analysis)))
		{
			const sys_open_mode rw_mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
			sys_file locked;
			const dd_status ls = sys_file_open(destination, rw_mode, &locked, NULL);
			dd_test_expect_status(t, DD_OK, ls, "the destination media is held open", __FILE__, __LINE__);

			recording_status status;
			recording_status_init(&status);
			df_import_result run;
			df_import_result_init(&run);
			import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);
			if (ls == DD_OK)
			{
				sys_file_close(&locked);
			}

			df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("photo.jpg")),
			                 "the row reports failure", __FILE__, __LINE__);

			df_array read_buf;
			df_array_init(&read_buf, sizeof(uint8_t));
			df_expect_text_ieq(t, df_cs("old media"), read_test_text(destination, &read_buf),
			                   "the destination media keeps its old bytes", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("old xmp"), read_test_text(destination_sidecar, &read_buf),
			                   "the destination sidecar is restored", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("new media"), read_test_text(source, &read_buf),
			                   "the source media remains recoverable", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("new xmp"), read_test_text(source_sidecar, &read_buf),
			                   "the source sidecar remains with its media", __FILE__, __LINE__);
			df_array_free(&read_buf);

			df_import_result_free(&run);
			recording_status_free(&status);
		}
		df_import_analysis_result_free(&analysis);
		df_item_import_set_free(&no_prev);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_delete_free_import_sidecar_copy_when_primary_write_fails(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp[DF_PATH_CAP];
		uint8_t sx[DF_PATH_CAP];
		uint8_t dp[DF_PATH_CAP];
		uint8_t dx[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-copy-free-sidecar-undo"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);
	make_dir_recursive(dest);

	const dd_string source = join_path(src, df_cs("photo.jpg"),
	                                   dd_slice_of(fixture_scratch->sp, sizeof fixture_scratch->sp));
	const dd_string source_sidecar = join_path(src, df_cs("photo.xmp"),
	                                           dd_slice_of(fixture_scratch->sx, sizeof fixture_scratch->sx));
	const dd_string destination = join_path(dest, df_cs("photo.jpg"),
	                                        dd_slice_of(fixture_scratch->dp, sizeof fixture_scratch->dp));
	const dd_string destination_sidecar = join_path(dest, df_cs("photo.xmp"),
	                                                dd_slice_of(fixture_scratch->dx, sizeof fixture_scratch->dx));
	write_test_text(source, df_cs("new media"));
	write_test_text(source_sidecar, df_cs("source xmp"));
	write_test_text(destination, df_cs("old media"));

	(void)sys_path_set_attributes(source_sidecar, SYS_ATTR_READ_ONLY, NULL);
	const sys_open_mode ro_mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_READ, 0, false};
	sys_file locked_src_sidecar;
	const dd_status lss = sys_file_open(source_sidecar, ro_mode, &locked_src_sidecar, NULL);
	df_expect_bool_eq(t, true, lss == DD_OK, "the source sidecar is held open", __FILE__, __LINE__);

	const df_folder_scan_item item = make_import_test_item(source, df_cs("photo.xmp"));
	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.collision = DF_COLLISION_REPLACE;

	df_item_import_set no_prev;
	df_item_import_set_init(&no_prev);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &fixture_scratch->options, &no_prev,
	                                       &df_test_cancel, df_test_cancel_gen, &analysis)))
	{
		sys_file locked_dst;
		bool dst_locked = false;
		if (is_windows_semantics())
		{
			const sys_open_mode rw_mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
			dst_locked = sys_file_open(destination, rw_mode, &locked_dst, NULL) == DD_OK;
			df_expect_bool_eq(t, true, dst_locked, "the destination media is held open", __FILE__, __LINE__);
		}
		else
		{
			(void)sys_path_set_attributes(destination, SYS_ATTR_READ_ONLY, NULL);
		}

		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

		if (dst_locked)
		{
			sys_file_close(&locked_dst);
		}
		else if (!is_windows_semantics())
		{
			(void)sys_path_set_attributes(destination, 0, NULL);
		}
		if (lss == DD_OK)
		{
			sys_file_close(&locked_src_sidecar);
		}
		(void)sys_path_set_attributes(source_sidecar, 0, NULL);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("photo.jpg")),
		                 "the row reports the primary failure", __FILE__, __LINE__);
		df_array read_buf;
		df_array_init(&read_buf, sizeof(uint8_t));
		df_expect_text_ieq(t, df_cs("source xmp"), read_test_text(source_sidecar, &read_buf),
		                   "the source sidecar remains byte-identical", __FILE__, __LINE__);
		df_array_free(&read_buf);
		df_expect_bool_eq(t, false, path_exists(destination_sidecar), "the copied destination sidecar is removed",
		                  __FILE__, __LINE__);

		df_import_result_free(&run);
		recording_status_free(&status);
	}
	else
	{
		if (lss == DD_OK)
		{
			sys_file_close(&locked_src_sidecar);
		}
		(void)sys_path_set_attributes(source_sidecar, 0, NULL);
	}
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&no_prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct rollback_cleanup_hook_ctx
{
	sys_file lock;
	bool locked;
} rollback_cleanup_hook_ctx;

static void before_import_rollback_cleanup_hook(void* ctx, dd_string path)
{
	rollback_cleanup_hook_ctx* c = (rollback_cleanup_hook_ctx*)ctx;
	const sys_open_mode rw_mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
	c->locked = sys_file_open(path, rw_mode, &c->lock, NULL) == DD_OK;
}

static void should_delete_readonly_import_sidecar_rollback_copy(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp[DF_PATH_CAP];
		uint8_t sx[DF_PATH_CAP];
		uint8_t dp[DF_PATH_CAP];
		uint8_t dx[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-rollback-cleanup-failure"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);
	make_dir_recursive(dest);

	const dd_string source = join_path(src, df_cs("photo.jpg"),
	                                   dd_slice_of(fixture_scratch->sp, sizeof fixture_scratch->sp));
	const dd_string source_sidecar = join_path(src, df_cs("photo.xmp"),
	                                           dd_slice_of(fixture_scratch->sx, sizeof fixture_scratch->sx));
	const dd_string destination = join_path(dest, df_cs("photo.jpg"),
	                                        dd_slice_of(fixture_scratch->dp, sizeof fixture_scratch->dp));
	const dd_string destination_sidecar = join_path(dest, df_cs("photo.xmp"),
	                                                dd_slice_of(fixture_scratch->dx, sizeof fixture_scratch->dx));
	write_test_text(source, df_cs("new media"));
	write_test_text(source_sidecar, df_cs("new xmp"));
	write_test_text(destination, df_cs("old media"));
	write_test_text(destination_sidecar, df_cs("old xmp"));

	const df_folder_scan_item item = make_import_test_item(source, df_cs("photo.xmp"));
	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.collision = DF_COLLISION_REPLACE;

	rollback_cleanup_hook_ctx hook_ctx = {0};
	df_test_before_import_rollback_cleanup(before_import_rollback_cleanup_hook, &hook_ctx);

	df_item_import_set no_prev;
	df_item_import_set_init(&no_prev);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &fixture_scratch->options, &no_prev,
	                                       &df_test_cancel, df_test_cancel_gen, &analysis)))
	{
		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_SUCCESS, (int32_t)recording_status_of(&status, df_cs("photo.jpg")),
		                 "cleanup failure does not change the import result", __FILE__, __LINE__);
		df_array read_buf;
		df_array_init(&read_buf, sizeof(uint8_t));
		df_expect_text_ieq(t, df_cs("new media"), read_test_text(destination, &read_buf),
		                   "the destination media was imported", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("new xmp"), read_test_text(destination_sidecar, &read_buf),
		                   "the destination sidecar was imported", __FILE__, __LINE__);
		df_array_free(&read_buf);

		df_import_result_free(&run);
		recording_status_free(&status);
	}

	df_test_before_import_rollback_cleanup(NULL, NULL);
	if (hook_ctx.locked)
	{
		sys_file_close(&hook_ctx.lock);
	}
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&no_prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct partial_overwrite_hook_ctx
{
	dd_string destination_sidecar;
} partial_overwrite_hook_ctx;

static bool partial_overwrite_sidecar_override(void* ctx, dd_string path, df_file_op_result* out_res)
{
	const partial_overwrite_hook_ctx* c = (const partial_overwrite_hook_ctx*)ctx;
	if (!df_text_ieq(path, c->destination_sidecar))
	{
		return false;
	}
	write_test_text(c->destination_sidecar, df_cs("partial xmp"));
	out_res->code = DF_FILE_OP_FAILED;
	(void)df_text_copy(dd_slice_of((uint8_t*)out_res->error_message, sizeof out_res->error_message),
	                   df_cs("simulated sidecar overwrite failure"));
	return true;
}

static void should_restore_destination_sidecar_after_partial_overwrite_failure(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp[DF_PATH_CAP];
		uint8_t sx[DF_PATH_CAP];
		uint8_t dp[DF_PATH_CAP];
		uint8_t dx[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-sidecar-partial-restore"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("source"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("dest"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);
	make_dir_recursive(dest);

	const dd_string source = join_path(src, df_cs("photo.jpg"),
	                                   dd_slice_of(fixture_scratch->sp, sizeof fixture_scratch->sp));
	const dd_string source_sidecar = join_path(src, df_cs("photo.xmp"),
	                                           dd_slice_of(fixture_scratch->sx, sizeof fixture_scratch->sx));
	const dd_string destination = join_path(dest, df_cs("photo.jpg"),
	                                        dd_slice_of(fixture_scratch->dp, sizeof fixture_scratch->dp));
	const dd_string destination_sidecar = join_path(dest, df_cs("photo.xmp"),
	                                                dd_slice_of(fixture_scratch->dx, sizeof fixture_scratch->dx));
	write_test_text(source, df_cs("new media"));
	write_test_text(source_sidecar, df_cs("new xmp"));
	write_test_text(destination, df_cs("old media"));
	write_test_text(destination_sidecar, df_cs("old xmp"));

	const df_folder_scan_item item = make_import_test_item(source, df_cs("photo.xmp"));
	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	fixture_scratch->options.collision = DF_COLLISION_REPLACE;

	partial_overwrite_hook_ctx hook_ctx = {destination_sidecar};
	df_test_import_sidecar_write_override(partial_overwrite_sidecar_override, &hook_ctx);

	df_item_import_set no_prev;
	df_item_import_set_init(&no_prev);
	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	if (DD_EXPECT_OK(t, df_import_analysis((df_folder_scan_item_view){&item, 1}, &fixture_scratch->options, &no_prev,
	                                       &df_test_cancel, df_test_cancel_gen, &analysis)))
	{
		recording_status status;
		recording_status_init(&status);
		df_import_result run;
		df_import_result_init(&run);
		import_copy_with_fresh_index(&status.sink, &analysis, &fixture_scratch->options, &run);

		df_expect_i32_eq(t, (int32_t)DF_ITEM_FAIL, (int32_t)recording_status_of(&status, df_cs("photo.jpg")),
		                 "the row reports failure", __FILE__, __LINE__);
		df_array read_buf;
		df_array_init(&read_buf, sizeof(uint8_t));
		df_expect_text_ieq(t, df_cs("old media"), read_test_text(destination, &read_buf),
		                   "the destination media is unchanged", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("old xmp"), read_test_text(destination_sidecar, &read_buf),
		                   "the destination sidecar is restored", __FILE__, __LINE__);
		df_array_free(&read_buf);

		df_import_result_free(&run);
		recording_status_free(&status);
	}
	df_test_import_sidecar_write_override(NULL, NULL);
	df_import_analysis_result_free(&analysis);
	df_item_import_set_free(&no_prev);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_prepare_import_from_the_selection_snapshot(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());

	const df_item* first = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Test.jpg"));
	const df_item* second = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Test90.jpg"));
	df_expect_bool_eq(t, true, first != NULL, "first source exists", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, second != NULL, "second source exists", __FILE__, __LINE__);

	if (first != NULL && second != NULL)
	{
		uint8_t first_path_buf[DF_PATH_CAP];
		const dd_string first_path = df_item_path(first, dd_slice_of(first_path_buf, sizeof first_path_buf));

		df_view_state_select_item(&fx->state, first->key, false, false, false);
		df_view_state_update_selection(&fx->state);

		df_import_source selected_source;
		memset(&selected_source, 0, sizeof selected_source);
		df_item_set_init(&selected_source.items);
		const bool captured = df_calc_import_selected_source(&fx->state, &selected_source);
		df_expect_bool_eq(t, true, captured, "the selected source is captured", __FILE__, __LINE__);

		df_view_state_select_item(&fx->state, second->key, false, false, false);
		df_view_state_update_selection(&fx->state);

		df_array sources;
		df_array_init(&sources, sizeof(df_import_source));
		if (captured && DD_EXPECT_OK(t, df_calc_import_sources(&selected_source, &sources)))
		{
			df_expect_bool_eq(t, true, sources.count > 0, "import sources are prepared", __FILE__, __LINE__);
			if (sources.count > 0)
			{
				const df_import_source* s0 = (const df_import_source*)df_array_at(&sources, 0);
				df_expect_size_eq(t, 1, df_item_set_count(&s0->items), "the captured source has one item", __FILE__,
				                  __LINE__);
				if (df_item_set_count(&s0->items) > 0)
				{
					uint8_t src_p_buf[DF_PATH_CAP];
					const dd_string src_p = df_item_path(df_item_set_at(&s0->items, 0),
					                                     dd_slice_of(src_p_buf, sizeof src_p_buf));
					df_expect_text_ieq(t, first_path, src_p,
					                   "the prepared source is the selection captured before discovery", __FILE__,
					                   __LINE__);
				}
			}
		}
		for (size_t i = 0; i < sources.count; ++i)
		{
			df_import_source* src = (df_import_source*)df_array_at(&sources, i);
			df_item_set_free(&src->items);
		}
		df_array_free(&sources);
		df_item_set_free(&selected_source.items);
	}

	df_test_fixture_destroy(fx);
}

typedef struct test_drive_draft
{
	dd_string name;
	sys_drive_type type;
	uint64_t capacity;
} test_drive_draft;

typedef struct test_drives_draft
{
	const test_drive_draft* drives;
	size_t count;
} test_drives_draft;

typedef struct test_drives_head
{
	dd_block block;
	dd_span drives;
} test_drives_head;

static void layout_test_drives(dd_packer* p, const void* raw_draft)
{
	const test_drives_draft* d = (const test_drives_draft*)raw_draft;
	const dd_ref head_ref = dd_pack_space(p, sizeof(test_drives_head), _Alignof(test_drives_head));
	const dd_span arr_span = dd_pack_array(p, d->count, sizeof(sys_drive), _Alignof(sys_drive));
	if (p->base != NULL && !p->failed)
	{
		test_drives_head* head = (test_drives_head*)(p->base + head_ref.off);
		memset(head, 0, sizeof *head);
		head->drives = arr_span;
	}
	for (size_t i = 0; i < d->count; ++i)
	{
		const dd_ref name_ref = dd_pack_string(p, d->drives[i].name);
		if (p->base != NULL && !p->failed)
		{
			sys_drive* entry = (sys_drive*)(p->base + arr_span.off) + i;
			memset(entry, 0, sizeof *entry);
			entry->type = (uint32_t)d->drives[i].type;
			entry->capacity = d->drives[i].capacity;
			entry->name = name_ref;
		}
	}
}

static void should_offer_every_removable_drive_with_media_for_import(dd_test* t)
{
	const uint64_t card = UINT64_C(64000000000);
	const test_drive_draft drives_arr[] = {
		{df_cs("C:\\"), SYS_DRIVE_FIXED, card},  {df_cs("D:\\"), SYS_DRIVE_FIXED, card},
		{df_cs("E:\\"), SYS_DRIVE_REMOVABLE, 0}, {df_cs("F:\\"), SYS_DRIVE_REMOVABLE, 0},
		{df_cs("G:\\"), SYS_DRIVE_REMOVABLE, 0}, {df_cs("H:\\"), SYS_DRIVE_REMOVABLE, card},
	};
	const test_drives_draft draft1 = {drives_arr, sizeof drives_arr / sizeof drives_arr[0]};
	dd_pack pack1 = {.alloc = df_alloc()};
	const dd_block* block1 = NULL;
	if (DD_EXPECT_OK(t,
	                 dd_pack_make(layout_test_drives, &draft1, SYS_DRIVES_MAGIC, SYS_DRIVES_VERSION, &pack1, &block1)))
	{
		df_array offered;
		df_array_init(&offered, sizeof(sys_drive));
		(void)df_import_source_drives(block1, 5, &offered);
		df_expect_size_eq(t, 1, offered.count, "only the slot holding a card is offered", __FILE__, __LINE__);
		if (offered.count > 0)
		{
			const sys_drive* d0 = (const sys_drive*)df_array_at(&offered, 0);
			df_expect_text_ieq(t, df_cs("H:\\"), dd_block_string(block1, d0->name),
			                   "a card past the fifth drive letter is still offered", __FILE__, __LINE__);
		}
		df_array_free(&offered);
		dd_block_free(block1, df_alloc());
	}

	const test_drive_draft many_arr[] = {
		{df_cs("I:\\"), SYS_DRIVE_REMOVABLE, card}, {df_cs("J:\\"), SYS_DRIVE_REMOVABLE, card},
		{df_cs("K:\\"), SYS_DRIVE_REMOVABLE, card}, {df_cs("L:\\"), SYS_DRIVE_REMOVABLE, card},
		{df_cs("M:\\"), SYS_DRIVE_REMOVABLE, card}, {df_cs("N:\\"), SYS_DRIVE_REMOVABLE, card},
		{df_cs("O:\\"), SYS_DRIVE_REMOVABLE, card},
	};
	const test_drives_draft draft2 = {many_arr, sizeof many_arr / sizeof many_arr[0]};
	dd_pack pack2 = {.alloc = df_alloc()};
	const dd_block* block2 = NULL;
	if (DD_EXPECT_OK(t,
	                 dd_pack_make(layout_test_drives, &draft2, SYS_DRIVES_MAGIC, SYS_DRIVES_VERSION, &pack2, &block2)))
	{
		df_array limited;
		df_array_init(&limited, sizeof(sys_drive));
		(void)df_import_source_drives(block2, 5, &limited);
		df_expect_size_eq(t, 5, limited.count, "the list is still bounded", __FILE__, __LINE__);
		if (limited.count > 0)
		{
			const sys_drive* d0 = (const sys_drive*)df_array_at(&limited, 0);
			df_expect_text_ieq(t, df_cs("I:\\"), dd_block_string(block2, d0->name), "in drive order", __FILE__,
			                   __LINE__);
		}
		df_array_free(&limited);
		dd_block_free(block2, df_alloc());
	}
}

typedef struct test_device_copier_ctx
{
	dd_test* test;
	dd_string picture;
	df_array asked; /* dd_string (interned) */
} test_device_copier_ctx;

static df_portable_copy_result test_device_copier(void* raw_ctx, df_portable_copy_view copies)
{
	test_device_copier_ctx* ctx = (test_device_copier_ctx*)raw_ctx;
	df_portable_copy_result result;
	df_portable_copy_result_init(&result);
	for (size_t i = 0; i < copies.len; ++i)
	{
		const df_portable_copy* c = &copies.p[i];
		*(dd_string*)df_array_push(&ctx->asked) = df_intern(c->id);
		if (dd_string_eq(c->id, df_cs("cloud")))
		{
			df_portable_unreadable* u = (df_portable_unreadable*)df_array_push(&result.unreadable);
			u->index = i;
			df_text_copy(dd_slice_of(u->message, sizeof u->message), df_cs("not on the phone"));
			continue;
		}
		if (!DD_EXPECT(ctx->test, c->modified <= INT64_MAX))
		{
			continue;
		}
		make_dir_recursive(sys_path_folder(c->destination));
		copy_file_local(ctx->picture, c->destination, false);
		(void)sys_path_set_times(c->destination, SYS_TIME_UNSET, (int64_t)c->modified, SYS_TIME_UNSET, NULL);
		*(dd_string*)df_array_push(&result.copied) = df_intern(c->destination);
	}
	return result;
}

// product.md#guided-operations: a phone's files are staged under the folders it keeps them in, with their names and
// times, as a name the file system takes. What an import already took stays on the phone, and its staged copy goes;
// what an earlier Analyze staged is not copied again; a file the phone will not give up is named and passed over, the
// rest staged regardless; and what the phone no longer holds goes from staging.
static void should_stage_a_devices_files_to_import(dd_test* t)
{
	struct
	{
		uint8_t staging_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t pic_buf[DF_PATH_CAP];
		char camera[DF_LINE_CAP];
		char odd[DF_LINE_CAP];
		uint8_t b1[DF_PATH_CAP];
		uint8_t b2[DF_PATH_CAP];
		uint8_t in_cam_buf[DF_PATH_CAP];
		uint8_t pxl1_buf[DF_PATH_CAP];
		uint8_t ob1[DF_PATH_CAP];
		uint8_t ob2[DF_PATH_CAP];
		uint8_t ob3[DF_PATH_CAP];
		uint8_t odd_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string staging = df_test_temps_next_folder(df_cs("device-staging"),
	                                                    dd_slice_of(fixture_scratch->staging_buf,
	                                                                sizeof fixture_scratch->staging_buf));
	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string picture = join_path(test_dir, df_cs("Test.jpg"),
	                                    dd_slice_of(fixture_scratch->pic_buf, sizeof fixture_scratch->pic_buf));
	sys_file_info pic_fi;
	memset(&pic_fi, 0, sizeof pic_fi);
	(void)sys_path_info(picture, &pic_fi, NULL);
	const uint64_t size = pic_fi.size;
	const int64_t taken = INT64_C(133000000000000000);
	const uint64_t stamp = (uint64_t)taken;

	const char sep = is_windows_semantics() ? '\\' : '/';
	(void)snprintf(fixture_scratch->camera, sizeof fixture_scratch->camera, "Internal storage%cDCIM%cCamera", sep, sep);
	(void)snprintf(fixture_scratch->odd, sizeof fixture_scratch->odd, "Internal storage%cPictures%cOdd:Name", sep, sep);

	const df_portable_file files[4] = {
		{df_cs("first"), df_cs(fixture_scratch->camera), df_cs("PXL_1.jpg"), size, stamp, stamp},
		{df_cs("second"), df_cs(fixture_scratch->camera), df_cs("PXL_2.jpg"), size, stamp + 10000000, stamp + 10000000},
		{df_cs("cloud"), df_cs(fixture_scratch->camera), df_cs("PXL_3.jpg"), size, stamp + 30000000, stamp + 30000000},
		{df_cs("odd"), df_cs(fixture_scratch->odd), df_cs("a?b.jpg"), size, stamp + 20000000, stamp + 20000000},
	};

	test_device_copier_ctx ctx;
	ctx.test = t;
	ctx.picture = picture;
	df_array_init(&ctx.asked, sizeof(dd_string));

	df_item_import_set imported;
	df_item_import_set_init(&imported);
	const df_item_import imp2 = {df_intern(df_cs("PXL_2.jpg")), taken + 10000000, size, 0};
	(void)df_item_import_set_add(&imported, &imp2);

	const dd_string in_camera = join_path(join_path(join_path(staging, df_cs("Internal storage"),
	                                                          dd_slice_of(fixture_scratch->b1,
	                                                                      sizeof fixture_scratch->b1)),
	                                                df_cs("DCIM"),
	                                                dd_slice_of(fixture_scratch->b2, sizeof fixture_scratch->b2)),
	                                      df_cs("Camera"),
	                                      dd_slice_of(fixture_scratch->in_cam_buf, sizeof fixture_scratch->in_cam_buf));
	const dd_string pxl1_path = join_path(in_camera, df_cs("PXL_1.jpg"),
	                                      dd_slice_of(fixture_scratch->pxl1_buf, sizeof fixture_scratch->pxl1_buf));

	const dd_string odd_staged = join_path(
		join_path(join_path(join_path(staging, df_cs("Internal storage"),
	                                  dd_slice_of(fixture_scratch->ob1, sizeof fixture_scratch->ob1)),
	                        df_cs("Pictures"), dd_slice_of(fixture_scratch->ob2, sizeof fixture_scratch->ob2)),
	              df_cs("Odd_Name"), dd_slice_of(fixture_scratch->ob3, sizeof fixture_scratch->ob3)),
		df_cs("a_b.jpg"), dd_slice_of(fixture_scratch->odd_buf, sizeof fixture_scratch->odd_buf));

	df_device_staging first = df_stage_device_files((df_portable_file_view){files, 4}, &imported, staging,
	                                                test_device_copier, &ctx);
	df_expect_size_eq(t, 2, first.staged, "what no import took is staged", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, first.previously_imported, "and what one did stays on the phone", __FILE__, __LINE__);
	df_expect_size_eq(t, 3, ctx.asked.count, "only those are asked for", __FILE__, __LINE__);
	if (ctx.asked.count == 3)
	{
		df_expect_text_ieq(t, df_cs("first"), *(const dd_string*)df_array_at(&ctx.asked, 0), "first asked", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("cloud"), *(const dd_string*)df_array_at(&ctx.asked, 1), "cloud asked", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("odd"), *(const dd_string*)df_array_at(&ctx.asked, 2), "odd asked", __FILE__,
		                   __LINE__);
	}
	df_expect_size_eq(t, 1, first.unreadable.count,
	                  "one the phone would not give up is named, and the rest staged regardless", __FILE__, __LINE__);
	if (first.unreadable.count > 0)
	{
		df_expect_text_ieq(t, df_cs("PXL_3.jpg"), *(const dd_string*)df_array_at(&first.unreadable, 0),
		                   "unreadable file named", __FILE__, __LINE__);
	}
	dd_test_expect_status(t, DD_OK, first.stopped, "which stops nothing", __FILE__, __LINE__);
	sys_file_info pxl1_fi;
	memset(&pxl1_fi, 0, sizeof pxl1_fi);
	(void)sys_path_info(pxl1_path, &pxl1_fi, NULL);
	df_expect_i64_eq(t, taken, pxl1_fi.modified, "under the folders the phone keeps it in, with its time", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, path_exists(odd_staged), "a name the file system refuses is made one it takes", __FILE__,
	                  __LINE__);
	df_device_staging_free(&first);

	df_array_clear(&ctx.asked);
	df_device_staging again = df_stage_device_files((df_portable_file_view){files, 4}, &imported, staging,
	                                                test_device_copier, &ctx);
	df_expect_size_eq(t, 2, again.staged, "an Analyze again stages the same", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, ctx.asked.count, "asking again only for what it did not have", __FILE__, __LINE__);
	if (ctx.asked.count > 0)
	{
		df_expect_text_ieq(t, df_cs("cloud"), *(const dd_string*)df_array_at(&ctx.asked, 0), "only cloud asked",
		                   __FILE__, __LINE__);
	}
	df_device_staging_free(&again);

	const df_item_import imp1 = {df_intern(df_cs("PXL_1.jpg")), taken, size, 0};
	(void)df_item_import_set_add(&imported, &imp1);
	df_device_staging after_import = df_stage_device_files((df_portable_file_view){files, 4}, &imported, staging,
	                                                       test_device_copier, &ctx);
	df_expect_size_eq(t, 1, after_import.staged, "once imported, a file is no longer staged", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(pxl1_path), "and its staged copy goes", __FILE__, __LINE__);
	df_device_staging_free(&after_import);

	const df_portable_file tail[2] = {files[2], files[3]};
	df_device_staging still_held = df_stage_device_files((df_portable_file_view){tail, 2}, &imported, staging,
	                                                     test_device_copier, &ctx);
	df_expect_size_eq(t, 1, still_held.staged, "what the phone still holds stays staged", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(odd_staged), "where it was", __FILE__, __LINE__);
	df_device_staging_free(&still_held);

	df_device_staging dropped = df_stage_device_files((df_portable_file_view){&files[2], 1}, &imported, staging,
	                                                  test_device_copier, &ctx);
	df_expect_bool_eq(t, false, path_exists(odd_staged), "and what it no longer holds goes", __FILE__, __LINE__);
	df_device_staging_free(&dropped);

	df_item_import_set_free(&imported);
	df_array_free(&ctx.asked);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Review of the C port: a phone file under folders too deep to stage within a path is named as one that could not be
// read, not staged by its bare name where it might take another file's place.
static void should_name_a_device_file_too_deep_to_stage(dd_test* t)
{
	struct
	{
		uint8_t staging_buf[DF_PATH_CAP];
		char folder[DF_PATH_CAP + DF_NAME_CAP];
		uint8_t bare_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string staging = df_test_temps_next_folder(df_cs("device-staging-deep"),
	                                                    dd_slice_of(fixture_scratch->staging_buf,
	                                                                sizeof fixture_scratch->staging_buf));
	const char sep = is_windows_semantics() ? '\\' : '/';
	size_t len = 0;
	for (int part = 0; part < 6; ++part)
	{
		if (part > 0)
		{
			fixture_scratch->folder[len++] = sep;
		}
		memset(fixture_scratch->folder + len, 'a', 900);
		len += 900;
	}
	const df_portable_file deep =
		{df_cs("deep"), dd_string_make((const uint8_t*)fixture_scratch->folder, len), df_cs("deep.jpg"), 10, 0, 0};

	test_device_copier_ctx ctx;
	ctx.test = t;
	ctx.picture = df_string_empty();
	df_array_init(&ctx.asked, sizeof(dd_string));

	df_device_staging staged = df_stage_device_files((df_portable_file_view){&deep, 1}, NULL, staging,
	                                                 test_device_copier, &ctx);
	df_expect_size_eq(t, 0, ctx.asked.count, "it is not asked for", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, staged.staged, "nor staged", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, staged.unreadable.count, "but named", __FILE__, __LINE__);
	if (staged.unreadable.count > 0)
	{
		df_expect_text_ieq(t, df_cs("deep.jpg"), *(const dd_string*)df_array_at(&staged.unreadable, 0), "by its name",
		                   __FILE__, __LINE__);
	}
	const dd_string bare = join_path(staging, df_cs("deep.jpg"),
	                                 dd_slice_of(fixture_scratch->bare_buf, sizeof fixture_scratch->bare_buf));
	df_expect_bool_eq(t, false, path_exists(bare), "and nothing takes its bare name", __FILE__, __LINE__);
	df_device_staging_free(&staged);

	df_array_free(&ctx.asked);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// product.md#guided-operations: opening Import clears what this instance and instances that have ended left staged,
// and leaves what a running instance holds alone.
static void should_clear_only_abandoned_device_staging(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t own_buf[DF_PATH_CAP];
		uint8_t run_buf[DF_PATH_CAP];
		uint8_t end_buf[DF_PATH_CAP];
		uint8_t str_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t run_staged_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("device-staging-root"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	char pid_str[32];
	(void)snprintf(pid_str, sizeof pid_str, "%" PRIu32, sys_process_id());
	const dd_string own = join_path(root, df_cs(pid_str),
	                                dd_slice_of(fixture_scratch->own_buf, sizeof fixture_scratch->own_buf));
	const dd_string running = join_path(root, df_cs("4000000001"),
	                                    dd_slice_of(fixture_scratch->run_buf, sizeof fixture_scratch->run_buf));
	const dd_string ended = join_path(root, df_cs("4000000002"),
	                                  dd_slice_of(fixture_scratch->end_buf, sizeof fixture_scratch->end_buf));
	const dd_string stray = join_path(root, df_cs("Pixel 7"),
	                                  dd_slice_of(fixture_scratch->str_buf, sizeof fixture_scratch->str_buf));

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string src_jpg = join_path(test_dir, df_cs("Test.jpg"),
	                                    dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));

	const dd_string folders[4] = {own, running, ended, stray};
	for (size_t i = 0; i < 4; ++i)
	{
		make_dir_recursive(folders[i]);
		copy_file_local(src_jpg,
		                join_path(folders[i], df_cs("staged.jpg"),
		                          dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf)),
		                false);
	}

	uint8_t lock_buf[DF_NAME_CAP];
	const dd_string lock_name = df_device_staging_lock_name(UINT32_C(4000000001),
	                                                        dd_slice_of(lock_buf, sizeof lock_buf));
	sys_instance_lock lock = {0};
	bool already_running = false;
	const dd_status ls = sys_instance_lock_acquire(lock_name, &lock, &already_running, NULL);
	df_expect_bool_eq(t, true, ls == DD_OK && !already_running && lock.native != 0, "a running instance holds its lock",
	                  __FILE__, __LINE__);

	df_clear_abandoned_device_staging(root);

	df_expect_bool_eq(t, true,
	                  path_exists(join_path(running, df_cs("staged.jpg"),
	                                        dd_slice_of(fixture_scratch->run_staged_buf,
	                                                    sizeof fixture_scratch->run_staged_buf))),
	                  "and keeps what it staged", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(ended), "an ended instance's staging is cleared", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(own), "as is this one's, which holds nothing as Import opens", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, path_exists(stray), "and anything else there", __FILE__, __LINE__);

	sys_instance_unlock(&lock);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void record_printed_line(void* ctx, dd_string line)
{
	df_array* printed = (df_array*)ctx;
	*(dd_string*)df_array_push(printed) = df_intern(line);
}

static void ignore_printed_line(void* ctx, dd_string line)
{
	(void)ctx;
	(void)line;
}

static dd_status run_batch_with_fresh_index(const df_import_batch_options* options, df_import_batch_print_fn* print,
                                            void* print_ctx, df_import_batch_report* out)
{
	const df_async_mode prev = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_state index;
	df_index_state_init(&index, df_test_locations());
	const dd_status st = df_run_import_batch(&index, options, print, print_ctx, &df_test_cancel, df_test_cancel_gen,
	                                         NULL, NULL, out);
	df_index_state_free(&index);
	df_async_set_mode(prev);
	return st;
}

// An import a schedule runs, without the window, over a folder a phone keeps every photo in, copies only what is new.
// What an import takes goes in the import history, which the next run reads, so a run after it imports nothing, and
// says the photos were imported before, though the folder they went to has been renamed since.
static void should_import_a_folder_without_the_window_only_once(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t phone_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t day_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t i1_buf[DF_PATH_CAP];
		uint8_t i2_buf[DF_PATH_CAP];
		uint8_t i3_buf[DF_PATH_CAP];
		uint8_t hist_buf[DF_PATH_CAP];
		df_import_batch_report first;
		uint8_t d1_buf[DF_PATH_CAP];
		uint8_t d2_buf[DF_PATH_CAP];
		uint8_t json_buf[DF_MESSAGE_CAP];
		uint8_t bday_buf[DF_PATH_CAP];
		df_import_batch_report second;
		uint8_t desc_buf[DF_MESSAGE_CAP];
		df_import_batch_report third;
		df_import_batch_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-batch-once"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string phone = join_path(root, df_cs("phone"),
	                                  dd_slice_of(fixture_scratch->phone_buf, sizeof fixture_scratch->phone_buf));
	const dd_string photos = join_path(root, df_cs("photos"),
	                                   dd_slice_of(fixture_scratch->photos_buf, sizeof fixture_scratch->photos_buf));
	const dd_string day = join_path(photos, df_cs("2012-09-14"),
	                                dd_slice_of(fixture_scratch->day_buf, sizeof fixture_scratch->day_buf));
	make_dir_recursive(phone);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));
	copy_file_local(photo,
	                join_path(phone, df_cs("IMG_1.jpg"),
	                          dd_slice_of(fixture_scratch->i1_buf, sizeof fixture_scratch->i1_buf)),
	                false);
	copy_file_local(photo,
	                join_path(phone, df_cs("IMG_2.jpg"),
	                          dd_slice_of(fixture_scratch->i2_buf, sizeof fixture_scratch->i2_buf)),
	                false);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.import.dest_folder = photos;
	fixture_scratch->options.import.dest_structure = df_cs("{created}");
	fixture_scratch->options.source = phone;
	fixture_scratch->options.history = join_path(root, df_cs("history.db"),
	                                             dd_slice_of(fixture_scratch->hist_buf,
	                                                         sizeof fixture_scratch->hist_buf));

	df_array printed;
	df_array_init(&printed, sizeof(dd_string));

	df_import_batch_report_init(&fixture_scratch->first);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, record_printed_line, &printed, &fixture_scratch->first);
	df_expect_bool_eq(t, true, fixture_scratch->first.succeeded, "the first run succeeds", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, fixture_scratch->first.imported, "importing both photos", __FILE__, __LINE__);

	df_expect_bool_eq(t, true,
	                  path_exists(join_path(day, df_cs("IMG_1.jpg"),
	                                        dd_slice_of(fixture_scratch->d1_buf, sizeof fixture_scratch->d1_buf))) &&
	                      path_exists(join_path(day, df_cs("IMG_2.jpg"),
	                                            dd_slice_of(fixture_scratch->d2_buf, sizeof fixture_scratch->d2_buf))),
	                  "into the folder the day they were taken names", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, printed.count == 0, "saying what it does as it goes", __FILE__, __LINE__);

	dd_string json_str = df_string_empty();
	if (DD_EXPECT_OK(t, df_format_import_batch_report(&fixture_scratch->first,
	                                                  dd_slice_of(fixture_scratch->json_buf,
	                                                              sizeof fixture_scratch->json_buf),
	                                                  &json_str)))
	{
		dd_arena j_scratch;
		dd_arena_init_growable(&j_scratch, df_alloc(), 4096);
		dd_pack j_pack = {.alloc = df_alloc()};
		const txt_json* doc = NULL;
		if (DD_EXPECT_OK(t, txt_json_parse(json_str, &j_scratch, &j_pack, &doc, NULL)))
		{
			const txt_json_node root_node = txt_json_root(doc);
			df_expect_bool_eq(t, true, txt_json_kind_of(doc, root_node) == TXT_JSON_OBJECT,
			                  "its report is a JSON object", __FILE__, __LINE__);
			const txt_json_node succ_n = txt_json_find(doc, root_node, df_cs("succeeded"));
			df_expect_bool_eq(t, true, txt_json_kind_of(doc, succ_n) == TXT_JSON_TRUE, "succeeded is true", __FILE__,
			                  __LINE__);
			const txt_json_node imp_n = txt_json_find(doc, root_node, df_cs("imported"));
			df_expect_i32_eq(t, 2, (int32_t)txt_json_get_int64(doc, imp_n), "counting what was imported", __FILE__,
			                 __LINE__);
			const txt_json_node folders_n = txt_json_find(doc, root_node, df_cs("folders"));
			if (txt_json_element_count(doc, folders_n) > 0)
			{
				const txt_json_node f0 = txt_json_element(doc, folders_n, 0);
				const txt_json_node p_n = txt_json_find(doc, f0, df_cs("path"));
				df_expect_text_ieq(t, day, txt_json_string(doc, p_n), "and where to", __FILE__, __LINE__);
			}
			dd_block_free(&doc->block, df_alloc());
		}
		dd_arena_free(&j_scratch);
	}
	df_import_batch_report_free(&fixture_scratch->first);

	// Named as the user keeps a day's photos, the folder is no longer where the import put them.
	const dd_string renamed_day = join_path(photos, df_cs("2012-09-14 Birthday"),
	                                        dd_slice_of(fixture_scratch->bday_buf, sizeof fixture_scratch->bday_buf));
	dd_test_expect_status(t, DD_OK, sys_path_rename(day, renamed_day, NULL), "the folder is renamed", __FILE__,
	                      __LINE__);

	df_import_batch_report_init(&fixture_scratch->second);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->second);
	df_expect_bool_eq(t, true, fixture_scratch->second.succeeded, "a second run succeeds", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, fixture_scratch->second.imported, "importing nothing", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, fixture_scratch->second.previously_imported, "for both photos were imported before",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(day), "and no folder is made again for them", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  txt_contains(df_describe_import_batch(&fixture_scratch->second,
	                                                        dd_slice_of(fixture_scratch->desc_buf,
	                                                                    sizeof fixture_scratch->desc_buf)),
	                               df_cs("2 were imported before")),
	                  "which it says", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->second);

	copy_file_local(photo,
	                join_path(phone, df_cs("IMG_3.jpg"),
	                          dd_slice_of(fixture_scratch->i3_buf, sizeof fixture_scratch->i3_buf)),
	                false);
	df_import_batch_report_init(&fixture_scratch->third);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->third);
	df_expect_size_eq(t, 1, fixture_scratch->third.imported, "a photo taken since is imported", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, fixture_scratch->third.previously_imported, "and only that one", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->third);

	df_array_free(&printed);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An import without the window plans as the Import view would: into Import's destination, in the folders its structure
// names, moved or copied as its Move says, and named as its collision setting says where a name is taken - each
// replaced only where the call gives its own.
static void should_import_without_the_window_as_import_is_set(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t card_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t day_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t c1_buf[DF_PATH_CAP];
		uint8_t c2_buf[DF_PATH_CAP];
		uint8_t c3_buf[DF_PATH_CAP];
		uint8_t d1_buf[DF_PATH_CAP];
		uint8_t d2_buf[DF_PATH_CAP];
		uint8_t d12_buf[DF_PATH_CAP];
		uint8_t hist_buf[DF_PATH_CAP];
		df_index_state index;
		uint8_t struct_buf[DF_LINE_CAP];
		df_import_batch_report imported;
		uint8_t else_buf[DF_PATH_CAP];
		uint8_t y_buf[DF_PATH_CAP];
		uint8_t e3_buf[DF_PATH_CAP];
		df_import_batch_report given;
		df_settings_import saved_import;
		df_import_batch_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-batch-settings"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string card = join_path(root, df_cs("card"),
	                                 dd_slice_of(fixture_scratch->card_buf, sizeof fixture_scratch->card_buf));
	const dd_string photos = join_path(root, df_cs("photos"),
	                                   dd_slice_of(fixture_scratch->photos_buf, sizeof fixture_scratch->photos_buf));
	const dd_string day = join_path(photos, df_cs("2012_09_14"),
	                                dd_slice_of(fixture_scratch->day_buf, sizeof fixture_scratch->day_buf));
	make_dir_recursive(card);
	make_dir_recursive(day);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));
	const dd_string card_1 = join_path(card, df_cs("IMG_1.jpg"),
	                                   dd_slice_of(fixture_scratch->c1_buf, sizeof fixture_scratch->c1_buf));
	const dd_string card_2 = join_path(card, df_cs("IMG_2.jpg"),
	                                   dd_slice_of(fixture_scratch->c2_buf, sizeof fixture_scratch->c2_buf));
	const dd_string day_1 = join_path(day, df_cs("IMG_1.jpg"),
	                                  dd_slice_of(fixture_scratch->d1_buf, sizeof fixture_scratch->d1_buf));
	const dd_string day_2 = join_path(day, df_cs("IMG_2.jpg"),
	                                  dd_slice_of(fixture_scratch->d2_buf, sizeof fixture_scratch->d2_buf));
	const dd_string day_1_2 = join_path(day, df_cs("IMG_1 (2).jpg"),
	                                    dd_slice_of(fixture_scratch->d12_buf, sizeof fixture_scratch->d12_buf));
	copy_file_local(photo, card_1, false);
	copy_file_local(photo, card_2, false);
	write_test_text(day_1, df_cs("another camera's"));

	df_settings* s = df_setting();
	fixture_scratch->saved_import = s->import;
	(void)df_text_copy(dd_slice_of((uint8_t*)s->import.destination_path, sizeof s->import.destination_path), photos);
	(void)df_text_copy(dd_slice_of((uint8_t*)s->import.dest_folder_structure, sizeof s->import.dest_folder_structure),
	                   df_cs("{year}_{month}_{day}"));
	s->import.is_move = true;
	s->import.collision = DF_COLLISION_AUTO_RENAME;

	const df_async_mode prev = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_state_init(&fixture_scratch->index, df_test_locations());
	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.import = df_make_import_options(
		dd_slice_of(fixture_scratch->struct_buf, sizeof fixture_scratch->struct_buf));
	fixture_scratch->options.source = card;
	fixture_scratch->options.history = join_path(root, df_cs("history.db"),
	                                             dd_slice_of(fixture_scratch->hist_buf,
	                                                         sizeof fixture_scratch->hist_buf));

	df_import_batch_report_init(&fixture_scratch->imported);
	(void)df_run_import_batch(&fixture_scratch->index, &fixture_scratch->options, ignore_printed_line, NULL,
	                          &df_test_cancel, df_test_cancel_gen, NULL, NULL, &fixture_scratch->imported);
	df_expect_bool_eq(t, true, fixture_scratch->imported.succeeded, "the import succeeds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(day_2),
	                  "into Import's destination, in the folder its structure names, under the photo's own name",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(day_1_2),
	                  "a name the folder has taken given another, as Import's collision setting says", __FILE__,
	                  __LINE__);
	df_array read_buf;
	df_array_init(&read_buf, sizeof(uint8_t));
	df_expect_text_ieq(t, df_cs("another camera's"), read_test_text(day_1, &read_buf), "leaving what was there",
	                   __FILE__, __LINE__);
	df_array_free(&read_buf);
	df_expect_bool_eq(t, false, path_exists(card_1), "moved, as Import's Move says", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->imported);

	const dd_string card_3 = join_path(card, df_cs("IMG_3.jpg"),
	                                   dd_slice_of(fixture_scratch->c3_buf, sizeof fixture_scratch->c3_buf));
	copy_file_local(photo, card_3, false);
	const dd_string elsewhere = join_path(root, df_cs("elsewhere"),
	                                      dd_slice_of(fixture_scratch->else_buf, sizeof fixture_scratch->else_buf));
	fixture_scratch->options.destination = elsewhere;
	fixture_scratch->options.structure = df_cs("{year}");
	fixture_scratch->options.has_move = true;
	fixture_scratch->options.move = false;

	df_import_batch_report_init(&fixture_scratch->given);
	(void)df_run_import_batch(&fixture_scratch->index, &fixture_scratch->options, ignore_printed_line, NULL,
	                          &df_test_cancel, df_test_cancel_gen, NULL, NULL, &fixture_scratch->given);
	df_expect_size_eq(t, 1, fixture_scratch->given.imported, "what the call gives takes the place of Import's own",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  path_exists(
						  join_path(join_path(elsewhere, df_cs("2012"),
	                                          dd_slice_of(fixture_scratch->y_buf, sizeof fixture_scratch->y_buf)),
	                                df_cs("IMG_3.jpg"),
	                                dd_slice_of(fixture_scratch->e3_buf, sizeof fixture_scratch->e3_buf))),
	                  "its destination and folders", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(card_3), "and its copy rather than a move", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->given);

	df_index_state_free(&fixture_scratch->index);
	df_async_set_mode(prev);
	s->import = fixture_scratch->saved_import;
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Where the Import view would ask before it ran - Replace about to write over a file - or would not run - Block run
// finding a name the destination has taken - an import without the window copies nothing and says why: nobody is there
// to answer. Told to Skip, it imports the rest.
static void should_stop_an_import_without_the_window_where_import_would_ask(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t card_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t day_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t c1_buf[DF_PATH_CAP];
		uint8_t c2_buf[DF_PATH_CAP];
		uint8_t d1_buf[DF_PATH_CAP];
		uint8_t d2_buf[DF_PATH_CAP];
		uint8_t hist_buf[DF_PATH_CAP];
		df_import_batch_report stopped;
		df_import_batch_report skipped;
		df_import_batch_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-batch-ask"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string card = join_path(root, df_cs("card"),
	                                 dd_slice_of(fixture_scratch->card_buf, sizeof fixture_scratch->card_buf));
	const dd_string photos = join_path(root, df_cs("photos"),
	                                   dd_slice_of(fixture_scratch->photos_buf, sizeof fixture_scratch->photos_buf));
	const dd_string day = join_path(photos, df_cs("2012-09-14"),
	                                dd_slice_of(fixture_scratch->day_buf, sizeof fixture_scratch->day_buf));
	make_dir_recursive(card);
	make_dir_recursive(day);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));
	copy_file_local(photo,
	                join_path(card, df_cs("IMG_1.jpg"),
	                          dd_slice_of(fixture_scratch->c1_buf, sizeof fixture_scratch->c1_buf)),
	                false);
	copy_file_local(photo,
	                join_path(card, df_cs("IMG_2.jpg"),
	                          dd_slice_of(fixture_scratch->c2_buf, sizeof fixture_scratch->c2_buf)),
	                false);
	const dd_string day_1 = join_path(day, df_cs("IMG_1.jpg"),
	                                  dd_slice_of(fixture_scratch->d1_buf, sizeof fixture_scratch->d1_buf));
	const dd_string day_2 = join_path(day, df_cs("IMG_2.jpg"),
	                                  dd_slice_of(fixture_scratch->d2_buf, sizeof fixture_scratch->d2_buf));
	write_test_text(day_1, df_cs("mine"));

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.import.dest_folder = photos;
	fixture_scratch->options.import.dest_structure = df_cs("{created}");
	fixture_scratch->options.source = card;
	fixture_scratch->options.history = join_path(root, df_cs("history.db"),
	                                             dd_slice_of(fixture_scratch->hist_buf,
	                                                         sizeof fixture_scratch->hist_buf));
	fixture_scratch->options.has_collision = true;

	df_array read_buf;
	df_array_init(&read_buf, sizeof(uint8_t));

	const df_collision_policy stop_policies[2] = {DF_COLLISION_REPLACE, DF_COLLISION_BLOCK_RUN};
	for (size_t i = 0; i < 2; ++i)
	{
		fixture_scratch->options.collision = stop_policies[i];
		df_import_batch_report_init(&fixture_scratch->stopped);
		(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL,
		                                 &fixture_scratch->stopped);
		df_expect_bool_eq(t, false, fixture_scratch->stopped.succeeded, "policy fails", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, fixture_scratch->stopped.failure[0] == '\0', "policy says why", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, path_exists(day_2), "policy copies nothing", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("mine"), read_test_text(day_1, &read_buf), "policy leaves what is there", __FILE__,
		                   __LINE__);
		df_import_batch_report_free(&fixture_scratch->stopped);
	}

	fixture_scratch->options.collision = DF_COLLISION_SKIP;
	df_import_batch_report_init(&fixture_scratch->skipped);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->skipped);
	df_expect_bool_eq(t, true, fixture_scratch->skipped.succeeded, "told to Skip, it succeeds", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->skipped.imported, "importing the photo whose name is free", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->skipped.exists, "and leaving the one whose name is taken", __FILE__,
	                  __LINE__);
	df_expect_text_ieq(t, df_cs("mine"), read_test_text(day_1, &read_buf), "with what is there as it was", __FILE__,
	                   __LINE__);
	df_import_batch_report_free(&fixture_scratch->skipped);
	df_array_free(&read_buf);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An import without the window fails, saying why, where it cannot be made - a source that is not there, a destination
// that cannot be written to - and records nothing it did not import, so the next run tries again.
static void should_fail_an_import_without_the_window_it_cannot_make(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t card_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t noc_buf[DF_PATH_CAP];
		uint8_t hist_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t c1_buf[DF_PATH_CAP];
		df_import_batch_report missing;
		df_import_batch_report blocked;
		df_import_batch_report retried;
		df_import_batch_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-batch-fail"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string card = join_path(root, df_cs("card"),
	                                 dd_slice_of(fixture_scratch->card_buf, sizeof fixture_scratch->card_buf));
	const dd_string photos = join_path(root, df_cs("photos"),
	                                   dd_slice_of(fixture_scratch->photos_buf, sizeof fixture_scratch->photos_buf));
	make_dir_recursive(card);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));
	const dd_string card_1 = join_path(card, df_cs("IMG_1.jpg"),
	                                   dd_slice_of(fixture_scratch->c1_buf, sizeof fixture_scratch->c1_buf));
	copy_file_local(photo, card_1, false);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.import.dest_folder = photos;
	fixture_scratch->options.import.dest_structure = df_cs("{created}");
	fixture_scratch->options.history = join_path(root, df_cs("history.db"),
	                                             dd_slice_of(fixture_scratch->hist_buf,
	                                                         sizeof fixture_scratch->hist_buf));

	fixture_scratch->options.source = join_path(root, df_cs("no card"),
	                                            dd_slice_of(fixture_scratch->noc_buf, sizeof fixture_scratch->noc_buf));
	df_import_batch_report_init(&fixture_scratch->missing);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->missing);
	df_expect_bool_eq(t, false, fixture_scratch->missing.succeeded, "a source that is not there fails", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_contains(df_cs(fixture_scratch->missing.failure), df_cs("no card")), "naming it",
	                  __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->missing);

	// A file where the destination folder would be, so nothing can be written there.
	write_test_text(photos, df_cs("in the way"));
	fixture_scratch->options.source = card;
	df_import_batch_report_init(&fixture_scratch->blocked);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->blocked);
	df_expect_bool_eq(t, false, fixture_scratch->blocked.succeeded, "a destination that cannot be written to fails",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->blocked.failures.count, "naming each file it could not import", __FILE__,
	                  __LINE__);
	if (fixture_scratch->blocked.failures.count > 0)
	{
		const df_import_batch_failure* f0 = (const df_import_batch_failure*)
			df_array_at(&fixture_scratch->blocked.failures, 0);
		df_expect_text_ieq(t, card_1, f0->path, "by its path", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, f0->reason.len == 0, "with why", __FILE__, __LINE__);
	}
	df_import_batch_report_free(&fixture_scratch->blocked);

	(void)sys_path_delete(photos, NULL);
	df_import_batch_report_init(&fixture_scratch->retried);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->retried);
	df_expect_size_eq(t, 1, fixture_scratch->retried.imported, "once it can be, the next run imports what failed",
	                  __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->retried);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Block Run on a schedule: what an earlier run took is left alone, whatever its destination holds of it, so it blocks
// nothing. A run with nothing new succeeds, and one after a photo is taken copies that photo alone.
static void should_run_a_scheduled_import_without_the_window_under_block_run(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t card_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t day_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t c1_buf[DF_PATH_CAP];
		uint8_t c2_buf[DF_PATH_CAP];
		uint8_t c3_buf[DF_PATH_CAP];
		uint8_t d3_buf[DF_PATH_CAP];
		uint8_t hist_buf[DF_PATH_CAP];
		df_import_batch_report first;
		df_import_batch_report nothing_new;
		df_import_batch_report next;
		df_import_batch_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-batch-block-run"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string card = join_path(root, df_cs("card"),
	                                 dd_slice_of(fixture_scratch->card_buf, sizeof fixture_scratch->card_buf));
	const dd_string photos = join_path(root, df_cs("photos"),
	                                   dd_slice_of(fixture_scratch->photos_buf, sizeof fixture_scratch->photos_buf));
	const dd_string day = join_path(photos, df_cs("2012-09-14"),
	                                dd_slice_of(fixture_scratch->day_buf, sizeof fixture_scratch->day_buf));
	make_dir_recursive(card);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));
	copy_file_local(photo,
	                join_path(card, df_cs("IMG_1.jpg"),
	                          dd_slice_of(fixture_scratch->c1_buf, sizeof fixture_scratch->c1_buf)),
	                false);
	copy_file_local(photo,
	                join_path(card, df_cs("IMG_2.jpg"),
	                          dd_slice_of(fixture_scratch->c2_buf, sizeof fixture_scratch->c2_buf)),
	                false);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.import.dest_folder = photos;
	fixture_scratch->options.import.dest_structure = df_cs("{created}");
	fixture_scratch->options.has_collision = true;
	fixture_scratch->options.collision = DF_COLLISION_BLOCK_RUN;
	fixture_scratch->options.source = card;
	fixture_scratch->options.history = join_path(root, df_cs("history.db"),
	                                             dd_slice_of(fixture_scratch->hist_buf,
	                                                         sizeof fixture_scratch->hist_buf));

	df_import_batch_report_init(&fixture_scratch->first);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->first);
	df_expect_size_eq(t, 2, fixture_scratch->first.imported, "the first run imports both photos", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->first);

	df_import_batch_report_init(&fixture_scratch->nothing_new);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL,
	                                 &fixture_scratch->nothing_new);
	df_expect_bool_eq(t, true, fixture_scratch->nothing_new.succeeded, "a run with nothing new succeeds", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 2, fixture_scratch->nothing_new.previously_imported,
	                  "leaving what it took before, though their names are taken", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->nothing_new);

	copy_file_local(photo,
	                join_path(card, df_cs("IMG_3.jpg"),
	                          dd_slice_of(fixture_scratch->c3_buf, sizeof fixture_scratch->c3_buf)),
	                false);
	df_import_batch_report_init(&fixture_scratch->next);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->next);
	df_expect_bool_eq(t, true, fixture_scratch->next.succeeded, "a run after a photo is taken succeeds", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->next.imported, "copying that photo alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  path_exists(join_path(day, df_cs("IMG_3.jpg"),
	                                        dd_slice_of(fixture_scratch->d3_buf, sizeof fixture_scratch->d3_buf))),
	                  "into the folder its day names", __FILE__, __LINE__);
	df_import_batch_report_free(&fixture_scratch->next);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The window's Block Run keeps the same rule: a file Ignore previously imported items leaves alone blocks nothing,
// though the destination holds its name, so Run can go ahead and the status line does not ask for another policy. A
// name a file no import took holds still blocks it.
static void should_let_block_run_import_past_what_was_imported_before(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t card_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		df_folder_scan_item items[4];
		uint8_t cp_buf[DF_PATH_CAP];
		uint8_t dp_buf[DF_PATH_CAP];
		uint8_t sum2_buf[DF_LINE_CAP];
		uint8_t sum1_buf[DF_LINE_CAP];
		uint8_t d4_buf[DF_PATH_CAP];
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-block-run-previous"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string card = join_path(root, df_cs("card"),
	                                 dd_slice_of(fixture_scratch->card_buf, sizeof fixture_scratch->card_buf));
	const dd_string photos = join_path(root, df_cs("photos"),
	                                   dd_slice_of(fixture_scratch->photos_buf, sizeof fixture_scratch->photos_buf));
	make_dir_recursive(card);
	make_dir_recursive(photos);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));

	static const char* const names[] = {"IMG_1.jpg", "IMG_2.jpg", "IMG_3.jpg", "IMG_4.jpg"};
	for (size_t i = 0; i < 4; ++i)
	{
		const dd_string cp = join_path(card, df_cs(names[i]),
		                               dd_slice_of(fixture_scratch->cp_buf, sizeof fixture_scratch->cp_buf));
		copy_file_local(photo, cp, false);
		fixture_scratch->items[i] = make_import_test_item(cp, df_string_empty());
	}

	df_item_import_set previous;
	df_item_import_set_init(&previous);
	for (size_t i = 0; i < 2; ++i)
	{
		const df_item_import imp = {df_interned_text(fixture_scratch->items[i].item.name),
		                            fixture_scratch->items[i].item.file_modified, fixture_scratch->items[i].item.size,
		                            0};
		(void)df_item_import_set_add(&previous, &imp);
		copy_file_local(photo,
		                join_path(photos, df_interned_text(fixture_scratch->items[i].item.name),
		                          dd_slice_of(fixture_scratch->dp_buf, sizeof fixture_scratch->dp_buf)),
		                false);
	}

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = photos;
	fixture_scratch->options.collision = DF_COLLISION_BLOCK_RUN;

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_item_import_set_free(&previous);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_import_reset();

	df_import_analysis_result r1;
	df_import_analysis_result_init(&r1);
	(void)df_import_analysis((df_folder_scan_item_view){fixture_scratch->items, 4}, &fixture_scratch->options,
	                         &previous, &df_test_cancel, df_test_cancel_gen, &r1);
	df_import_update_rows(&fx->state, &r1, &fixture_scratch->options);

	df_expect_bool_eq(t, true, df_import_can_run(), "Block Run runs past what was imported before", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  txt_contains(df_view_import_ops.status(&fx->state),
	                               df_format_collision_summary(DF_COLLISION_BLOCK_RUN, 2,
	                                                           dd_slice_of(fixture_scratch->sum2_buf,
	                                                                       sizeof fixture_scratch->sum2_buf))),
	                  "without asking for another policy", __FILE__, __LINE__);

	write_test_text(join_path(photos, df_cs("IMG_4.jpg"),
	                          dd_slice_of(fixture_scratch->d4_buf, sizeof fixture_scratch->d4_buf)),
	                df_cs("another camera's"));

	df_import_analysis_result r2;
	df_import_analysis_result_init(&r2);
	(void)df_import_analysis((df_folder_scan_item_view){fixture_scratch->items, 4}, &fixture_scratch->options,
	                         &previous, &df_test_cancel, df_test_cancel_gen, &r2);
	df_import_update_rows(&fx->state, &r2, &fixture_scratch->options);

	df_expect_bool_eq(t, false, df_import_can_run(), "a name another file holds still blocks it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  txt_contains(df_view_import_ops.status(&fx->state),
	                               df_format_collision_summary(DF_COLLISION_BLOCK_RUN, 1,
	                                                           dd_slice_of(fixture_scratch->sum1_buf,
	                                                                       sizeof fixture_scratch->sum1_buf))),
	                  "and the status line says so", __FILE__, __LINE__);

	df_import_reset();
	df_test_fixture_destroy(fx);
	df_item_import_set_free(&previous);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Skip non-media leaves what is not a photo, video or audio, before a name it would have taken blocks anything, while a
// photo's own sidecar still travels with it.
static void should_skip_what_is_not_media_when_importing(dd_test* t)
{
	struct
	{
		char root_buf[DF_PATH_CAP];
		char card_buf[DF_PATH_CAP];
		char photos_buf[DF_PATH_CAP];
		char photo_buf[DF_PATH_CAP];
		char sidecar_buf[DF_PATH_CAP];
		char notes_buf[DF_PATH_CAP];
		char taken_buf[DF_PATH_CAP];
		df_folder_scan_item items[2];
		df_import_options options;
	}* sc = dd_alloc(t->alloc, sizeof *sc);
	if (!DD_EXPECT(t, sc != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("import-not-media"),
	                                                 dd_slice_of(sc->root_buf, sizeof sc->root_buf));
	const dd_string card = join_path(root, df_cs("card"), dd_slice_of(sc->card_buf, sizeof sc->card_buf));
	const dd_string photos = join_path(root, df_cs("photos"), dd_slice_of(sc->photos_buf, sizeof sc->photos_buf));
	make_dir_recursive(card);
	make_dir_recursive(photos);
	const dd_string photo = join_path(card, df_cs("a.jpg"), dd_slice_of(sc->photo_buf, sizeof sc->photo_buf));
	const dd_string notes = join_path(card, df_cs("notes.txt"), dd_slice_of(sc->notes_buf, sizeof sc->notes_buf));
	write_test_text(photo, df_cs("photo"));
	write_test_text(join_path(card, df_cs("a.xmp"), dd_slice_of(sc->sidecar_buf, sizeof sc->sidecar_buf)),
	                df_cs("sidecar"));
	write_test_text(notes, df_cs("notes"));
	write_test_text(join_path(photos, df_cs("notes.txt"), dd_slice_of(sc->taken_buf, sizeof sc->taken_buf)),
	                df_cs("other notes"));

	sc->items[0] = make_import_test_item(photo, df_cs("a.xmp"));
	sc->items[1] = make_import_test_item(notes, df_string_empty());
	for (size_t i = 0; i < 2; ++i)
	{
		sc->items[i].item.ft = df_files_file_type_from_name(df_interned_text(sc->items[i].item.name));
	}
	memset(&sc->options, 0, sizeof sc->options);
	sc->options.dest_folder = photos;
	sc->options.collision = DF_COLLISION_BLOCK_RUN;

	df_import_analysis_result taken;
	df_import_analysis_result_init(&taken);
	(void)df_import_analysis((df_folder_scan_item_view){sc->items, 2}, &sc->options, NULL, &df_test_cancel,
	                         df_test_cancel_gen, &taken);
	df_expect_size_eq(t, 1, df_count_import_collisions(&taken), "taken as well, the text file's name blocks the run",
	                  __FILE__, __LINE__);
	df_import_analysis_result_free(&taken);

	sc->options.skip_non_media = true;
	df_import_analysis_result skipped;
	df_import_analysis_result_init(&skipped);
	(void)df_import_analysis((df_folder_scan_item_view){sc->items, 2}, &sc->options, NULL, &df_test_cancel,
	                         df_test_cancel_gen, &skipped);
	df_expect_size_eq(t, 1, df_count_imports(&skipped), "only the photo is imported", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_count_import_collisions(&skipped), "and the skipped name blocks nothing", __FILE__,
	                  __LINE__);

	recording_status status;
	recording_status_init(&status);
	df_import_result run;
	df_import_result_init(&run);
	import_copy_with_fresh_index(&status.sink, &skipped, &sc->options, &run);
	char dest_buf[DF_PATH_CAP];
	df_expect_bool_eq(t, true, path_exists(join_path(photos, df_cs("a.xmp"), dd_slice_of(dest_buf, sizeof dest_buf))),
	                  "the photo's sidecar goes with it", __FILE__, __LINE__);

	df_import_result_free(&run);
	recording_status_free(&status);
	df_import_analysis_result_free(&skipped);
	dd_free(t->alloc, sc, sizeof *sc);
}

// The review names where the files go before a run, says when that is outside the collection, and marks a file the
// collection already holds under another name, though not one that only shares its size.
static void should_say_where_an_import_goes_and_what_the_collection_has(dd_test* t)
{
	struct
	{
		char root_buf[DF_PATH_CAP];
		char card_buf[DF_PATH_CAP];
		char collection_buf[DF_PATH_CAP];
		char outside_buf[DF_PATH_CAP];
		char held_buf[DF_PATH_CAP];
		char same_buf[DF_PATH_CAP];
		char new_buf[DF_PATH_CAP];
		char expected_buf[DF_LINE_CAP];
		df_folder_scan_item items[3];
		df_import_options options;
	}* sc = dd_alloc(t->alloc, sizeof *sc);
	if (!DD_EXPECT(t, sc != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("import-in-collection"),
	                                                 dd_slice_of(sc->root_buf, sizeof sc->root_buf));
	const dd_string card = join_path(root, df_cs("card"), dd_slice_of(sc->card_buf, sizeof sc->card_buf));
	const dd_string collection = join_path(root, df_cs("collection"),
	                                       dd_slice_of(sc->collection_buf, sizeof sc->collection_buf));
	const dd_string outside = join_path(root, df_cs("outside"), dd_slice_of(sc->outside_buf, sizeof sc->outside_buf));
	make_dir_recursive(card);
	make_dir_recursive(collection);
	make_dir_recursive(outside);
	const dd_string held = join_path(collection, df_cs("2020-01.jpg"), dd_slice_of(sc->held_buf, sizeof sc->held_buf));
	const dd_string same = join_path(card, df_cs("IMG_1.jpg"), dd_slice_of(sc->same_buf, sizeof sc->same_buf));
	const dd_string fresh = join_path(card, df_cs("IMG_2.jpg"), dd_slice_of(sc->new_buf, sizeof sc->new_buf));
	write_test_text(held, df_cs("first photo"));
	write_test_text(same, df_cs("first photo"));
	write_test_text(fresh, df_cs("other photo"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, sc, sizeof *sc);
		return;
	}
	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(collection);
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);

	sc->items[0] = make_import_test_item(same, df_string_empty());
	sc->items[1] = make_import_test_item(fresh, df_string_empty());
	sc->items[2] = make_import_test_item(held, df_string_empty()); /* a file is not a copy of itself */
	memset(&sc->options, 0, sizeof sc->options);
	df_import_reset();
	for (size_t pass = 0; pass < 2; ++pass)
	{
		sc->options.dest_folder = pass == 0 ? outside : collection;
		df_import_analysis_result analysis;
		df_import_analysis_result_init(&analysis);
		(void)df_import_analysis((df_folder_scan_item_view){sc->items, pass == 0 ? 3u : 2u}, &sc->options, NULL,
		                         &df_test_cancel, df_test_cancel_gen, &analysis);
		(void)DD_EXPECT_OK(t, df_import_mark_in_collection(&fx->index, &analysis, &df_test_cancel, df_test_cancel_gen));
		df_expect_size_eq(t, 1, df_count_imports_in_collection(&analysis), "only the copy is marked", __FILE__,
		                  __LINE__);
		df_import_update_rows(&fx->state, &analysis, &sc->options);

		const dd_string status = df_view_import_ops.status(&fx->state);
		const dd_string expected = df_format1(df_tt(pass == 0 ? DF_T_IMPORT_TO_OUTSIDE_FMT : DF_T_IMPORT_TO_FMT),
		                                      sc->options.dest_folder,
		                                      dd_slice_of(sc->expected_buf, sizeof sc->expected_buf));
		df_expect_bool_eq(t, true, txt_str_starts(status, expected), "the destination comes first", __FILE__, __LINE__);
		df_expect_bool_eq(t, pass == 0, txt_contains(status, df_cs("outside your collection")),
		                  "and only one outside the collection is said to be", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, txt_contains(status, df_cs("1 already in collection")),
		                  "with how many the collection has", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_import_can_run(), "which stops nothing", __FILE__, __LINE__);
	}

	df_import_reset();
	df_index_roots_free(&roots);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, sc, sizeof *sc);
}

// A run's own report reaches the list before the run hands back, and ends its processing; the hand-back asked for
// processing still active as well as the run's generation, so the destination folder was never opened when an import
// finished.
static void should_open_the_import_destination_when_the_run_completes(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sp_buf[DF_PATH_CAP];
		uint8_t dp_buf[DF_PATH_CAP];
		df_search expected;
		df_import_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-run-opens"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src = join_path(root, df_cs("card"),
	                                dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string dest = join_path(root, df_cs("photos"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));
	make_dir_recursive(src);

	const dd_string src_path = join_path(src, df_cs("photo.txt"),
	                                     dd_slice_of(fixture_scratch->sp_buf, sizeof fixture_scratch->sp_buf));
	const dd_string dst_path = join_path(dest, df_cs("photo.txt"),
	                                     dd_slice_of(fixture_scratch->dp_buf, sizeof fixture_scratch->dp_buf));
	write_test_text(src_path, df_cs("photo"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_import_reset();

	df_import_analysis_result analysis;
	df_import_analysis_result_init(&analysis);
	add_import_analysis_row(&analysis, dest, src_path, dst_path, 0);
	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.dest_folder = dest;
	df_import_update_rows(&fx->state, &analysis, &fixture_scratch->options);
	df_expect_bool_eq(t, true, df_import_can_run(), "the plan is ready to run", __FILE__, __LINE__);

	df_import_run(&fx->state);
	(void)df_async_drain(256);

	df_expect_bool_eq(t, true, path_exists(dst_path), "the run imported the file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_import_ops.can_exit(&fx->state), "and the view is no longer processing",
	                  __FILE__, __LINE__);
	df_search_init(&fixture_scratch->expected);
	const df_item_selector sel = df_item_selector_make(df_intern(dest), false, df_string_empty());
	df_search_add_selector(&fixture_scratch->expected, &sel);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->expected),
	                  "the folder it imported into is opened", __FILE__, __LINE__);

	df_import_reset();
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A task the queues drop still owns what it carries: an analysis whose database read never ran used to leak its task
// and leave the view saying Analyzing, unable to close, until the window did.
static void should_stop_analyzing_when_the_analysis_is_dropped(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_settings_import saved_import;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-analysis-dropped"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string dest = join_path(root, df_cs("photos"),
	                                 dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf));

	df_settings* s = df_setting();
	fixture_scratch->saved_import = s->import;
	(void)df_text_copy(dd_slice_of((uint8_t*)s->import.destination_path, sizeof s->import.destination_path), dest);

	// With no test database, a deferred fixture's database queue drops what is posted to it.
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		s->import = fixture_scratch->saved_import;
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_import_reset();

	df_import_analyze(&fx->state);
	(void)df_async_drain(256);

	df_expect_bool_eq(t, true, df_view_import_ops.can_exit(&fx->state), "the view is no longer processing", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, txt_contains(df_view_import_ops.status(&fx->state), df_tt(DF_T_ANALYZING)),
	                  "nor says it is analyzing", __FILE__, __LINE__);

	df_import_reset();
	df_test_fixture_destroy(fx);
	s->import = fixture_scratch->saved_import;
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void unlisted_folder_hook(void* ctx, dd_string folder, int32_t attempt)
{
	const dd_string dcim = *(const dd_string*)ctx;
	if (!df_text_ieq(folder, dcim) || attempt != 0)
	{
		return;
	}
	remove_tree(dcim, 0);
}

// An import without the window over a card with a folder whose files cannot be listed - a read error, access refused
// - does not take that folder for empty: it imports what it could list, and fails, naming the folder.
static void should_fail_an_import_without_the_window_over_a_folder_it_cannot_list(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t card_buf[DF_PATH_CAP];
		uint8_t dcim_buf[DF_PATH_CAP];
		uint8_t shots_buf[DF_PATH_CAP];
		uint8_t photos_buf[DF_PATH_CAP];
		uint8_t hist_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t c1_buf[DF_PATH_CAP];
		uint8_t c2_buf[DF_PATH_CAP];
		df_import_batch_report report;
		uint8_t desc_buf[DF_MESSAGE_CAP];
		df_import_batch_options options;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("import-batch-unlisted"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string card = join_path(root, df_cs("card"),
	                                 dd_slice_of(fixture_scratch->card_buf, sizeof fixture_scratch->card_buf));
	dd_string dcim = join_path(card, df_cs("DCIM"),
	                           dd_slice_of(fixture_scratch->dcim_buf, sizeof fixture_scratch->dcim_buf));
	const dd_string shots = join_path(dcim, df_cs("100CANON"),
	                                  dd_slice_of(fixture_scratch->shots_buf, sizeof fixture_scratch->shots_buf));
	make_dir_recursive(shots);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string photo = join_path(test_dir, df_cs("Test.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));
	copy_file_local(photo,
	                join_path(card, df_cs("IMG_1.jpg"),
	                          dd_slice_of(fixture_scratch->c1_buf, sizeof fixture_scratch->c1_buf)),
	                false);
	copy_file_local(photo,
	                join_path(shots, df_cs("IMG_2.jpg"),
	                          dd_slice_of(fixture_scratch->c2_buf, sizeof fixture_scratch->c2_buf)),
	                false);

	df_index_set_test_after_validate_folder_snapshot(unlisted_folder_hook, &dcim);

	memset(&fixture_scratch->options, 0, sizeof fixture_scratch->options);
	fixture_scratch->options.import.dest_folder = join_path(root, df_cs("photos"),
	                                                        dd_slice_of(fixture_scratch->photos_buf,
	                                                                    sizeof fixture_scratch->photos_buf));
	fixture_scratch->options.import.dest_structure = df_cs("{created}");
	fixture_scratch->options.source = card;
	fixture_scratch->options.history = join_path(root, df_cs("history.db"),
	                                             dd_slice_of(fixture_scratch->hist_buf,
	                                                         sizeof fixture_scratch->hist_buf));

	df_import_batch_report_init(&fixture_scratch->report);
	(void)run_batch_with_fresh_index(&fixture_scratch->options, ignore_printed_line, NULL, &fixture_scratch->report);

	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_bool_eq(t, false, fixture_scratch->report.succeeded, "a folder it cannot list fails the import", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->report.imported, "though what it could list is imported", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, fixture_scratch->report.failures.count, "naming that folder", __FILE__, __LINE__);
	if (fixture_scratch->report.failures.count > 0)
	{
		const df_import_batch_failure* f0 = (const df_import_batch_failure*)
			df_array_at(&fixture_scratch->report.failures, 0);
		df_expect_text_ieq(t, dcim, f0->path, "the folder removed before enumeration", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true,
	                  txt_contains(df_describe_import_batch(&fixture_scratch->report,
	                                                        dd_slice_of(fixture_scratch->desc_buf,
	                                                                    sizeof fixture_scratch->desc_buf)),
	                               df_cs("1 folder could not be listed")),
	                  "which it says", __FILE__, __LINE__);

	df_import_batch_report_free(&fixture_scratch->report);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_reject_missing_sync_folder(dd_test* t)
{
	uint8_t miss_buf[DF_PATH_CAP], rem_buf[DF_PATH_CAP];
	const dd_string missing = df_test_temps_next_path(df_cs(""), dd_slice_of(miss_buf, sizeof miss_buf));
	const dd_string remote = df_test_temps_next_folder(df_cs("sync-missing-remote"),
	                                                   dd_slice_of(rem_buf, sizeof rem_buf));

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(missing);

	df_sync_analysis_result result;
	df_sync_analysis_result_init(&result);
	const dd_view_string no_without = {NULL, 0};
	(void)df_sync_analysis(&roots, remote, true, false, false, true, &df_test_cancel, df_test_cancel_gen, no_without,
	                       &result);
	df_expect_bool_eq(t, false, result.valid, "missing local folder invalidates sync analysis", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, result.groups.count, "invalid sync analysis has no actions", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, result.reason != DF_SYNC_INVALID_NONE, "records why the analysis is invalid", __FILE__,
	                  __LINE__);
	uint8_t msg_buf[DF_LINE_CAP];
	const dd_string msg = df_sync_invalid_message(&result, dd_slice_of(msg_buf, sizeof msg_buf));
	df_expect_text_ineq(t, df_cs("Cannot continue."), msg, "a missing folder is not reported as an internal fault",
	                    __FILE__, __LINE__);

	df_sync_analysis_result_free(&result);
	df_index_roots_free(&roots);
}

static void should_reject_overlapping_sync_folders(dd_test* t)
{
	struct
	{
		uint8_t loc_buf[DF_PATH_CAP];
		uint8_t rem_buf[DF_PATH_CAP];
		df_index_roots roots;
		uint8_t msg_buf[DF_LINE_CAP];
		uint8_t al_buf[DF_PATH_CAP];
		uint8_t ar_parent_buf[DF_PATH_CAP];
		uint8_t ar_buf[DF_PATH_CAP];
		df_index_roots accented_roots;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string local = df_test_temps_next_folder(df_cs("sync-overlap-local"),
	                                                  dd_slice_of(fixture_scratch->loc_buf,
	                                                              sizeof fixture_scratch->loc_buf));
	const dd_string remote = join_path(local, df_cs("remote"),
	                                   dd_slice_of(fixture_scratch->rem_buf, sizeof fixture_scratch->rem_buf));

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local);

	df_sync_analysis_result result;
	df_sync_analysis_result_init(&result);
	const dd_view_string no_without = {NULL, 0};
	(void)df_sync_analysis(&fixture_scratch->roots, remote, true, false, false, false, &df_test_cancel,
	                       df_test_cancel_gen, no_without, &result);
	df_expect_bool_eq(t, false, result.valid, "nested remote folder invalidates sync analysis", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_INVALID_OVERLAPPING_PATHS, (int32_t)result.reason,
	                 "reports overlapping folders", __FILE__, __LINE__);
	const dd_string msg = df_sync_invalid_message(&result, dd_slice_of(fixture_scratch->msg_buf,
	                                                                   sizeof fixture_scratch->msg_buf));
	df_expect_text_ineq(t, df_cs("Cannot continue."), msg, "overlapping folders are not reported as an internal fault",
	                    __FILE__, __LINE__);
	df_sync_analysis_result_free(&result);
	df_index_roots_free(&fixture_scratch->roots);

	const dd_string accented_local = df_test_temps_next_folder(df_cs("sync-overlap-\xc3\xa9"),
	                                                           dd_slice_of(fixture_scratch->al_buf,
	                                                                       sizeof fixture_scratch->al_buf));
	const dd_string accented_parent = df_test_temps_next_folder(df_cs("sync-overlap-\xc3\xa8"),
	                                                            dd_slice_of(fixture_scratch->ar_parent_buf,
	                                                                        sizeof fixture_scratch->ar_parent_buf));
	const dd_string accented_remote = join_path(accented_parent, df_cs("remote"),
	                                            dd_slice_of(fixture_scratch->ar_buf, sizeof fixture_scratch->ar_buf));
	make_dir_recursive(accented_remote);

	df_index_roots_init(&fixture_scratch->accented_roots);
	*(dd_string*)df_array_push(&fixture_scratch->accented_roots.folders) = df_intern(accented_local);

	df_sync_analysis_result accented_result;
	df_sync_analysis_result_init(&accented_result);
	(void)df_sync_analysis(&fixture_scratch->accented_roots, accented_remote, true, false, false, false,
	                       &df_test_cancel, df_test_cancel_gen, no_without, &accented_result);
	df_expect_bool_eq(t, true, accented_result.valid, "accented sibling sync roots do not overlap", __FILE__, __LINE__);
	df_sync_analysis_result_free(&accented_result);
	df_index_roots_free(&fixture_scratch->accented_roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_reject_ambiguous_sync_roots(dd_test* t)
{
	struct
	{
		uint8_t l1_buf[DF_PATH_CAP];
		uint8_t l2_buf[DF_PATH_CAP];
		uint8_t r_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t d1_buf[DF_PATH_CAP];
		uint8_t d2_buf[DF_PATH_CAP];
		df_index_roots roots;
		uint8_t msg_buf[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string local1 = df_test_temps_next_folder(df_cs("sync-root-1"),
	                                                   dd_slice_of(fixture_scratch->l1_buf,
	                                                               sizeof fixture_scratch->l1_buf));
	const dd_string local2 = df_test_temps_next_folder(df_cs("sync-root-2"),
	                                                   dd_slice_of(fixture_scratch->l2_buf,
	                                                               sizeof fixture_scratch->l2_buf));
	const dd_string remote = df_test_temps_next_folder(df_cs("sync-remote"),
	                                                   dd_slice_of(fixture_scratch->r_buf,
	                                                               sizeof fixture_scratch->r_buf));

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string source = join_path(test_dir, df_cs("Test.jpg"),
	                                   dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	copy_file_local(source,
	                join_path(local1, df_cs("same.jpg"),
	                          dd_slice_of(fixture_scratch->d1_buf, sizeof fixture_scratch->d1_buf)),
	                false);
	copy_file_local(source,
	                join_path(local2, df_cs("same.jpg"),
	                          dd_slice_of(fixture_scratch->d2_buf, sizeof fixture_scratch->d2_buf)),
	                false);

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local1);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local2);

	df_sync_analysis_result result;
	df_sync_analysis_result_init(&result);
	const dd_view_string no_without = {NULL, 0};
	(void)df_sync_analysis(&fixture_scratch->roots, remote, true, false, false, false, &df_test_cancel,
	                       df_test_cancel_gen, no_without, &result);
	df_expect_bool_eq(t, false, result.valid, "duplicate relative paths across roots invalidate sync analysis",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 0, result.groups.count, "ambiguous sync analysis has no actions", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT, (int32_t)result.reason,
	                 "reports ambiguous roots", __FILE__, __LINE__);
	const dd_string msg = df_sync_invalid_message(&result, dd_slice_of(fixture_scratch->msg_buf,
	                                                                   sizeof fixture_scratch->msg_buf));
	df_expect_text_ineq(t, df_cs("Cannot continue."), msg, "ambiguous roots are not reported as an internal fault",
	                    __FILE__, __LINE__);

	df_sync_analysis_result_free(&result);
	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_ignore_unclaimed_remote_files(dd_test* t)
{
	struct
	{
		uint8_t l1_buf[DF_PATH_CAP];
		uint8_t l2_buf[DF_PATH_CAP];
		uint8_t r_buf[DF_PATH_CAP];
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dr_buf[DF_PATH_CAP];
		df_index_roots roots;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	// A collection with more than one root cannot name a local destination for a remote-only file in
	// an unknown folder. That must only fail the run when the file would actually be copied local.
	const dd_string local1 = df_test_temps_next_folder(df_cs("unclaimed-root-1"),
	                                                   dd_slice_of(fixture_scratch->l1_buf,
	                                                               sizeof fixture_scratch->l1_buf));
	const dd_string local2 = df_test_temps_next_folder(df_cs("unclaimed-root-2"),
	                                                   dd_slice_of(fixture_scratch->l2_buf,
	                                                               sizeof fixture_scratch->l2_buf));
	const dd_string remote = df_test_temps_next_folder(df_cs("unclaimed-remote"),
	                                                   dd_slice_of(fixture_scratch->r_buf,
	                                                               sizeof fixture_scratch->r_buf));

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string source = join_path(test_dir, df_cs("Test.jpg"),
	                                   dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	copy_file_local(source,
	                join_path(remote, df_cs("remote-only.jpg"),
	                          dd_slice_of(fixture_scratch->dr_buf, sizeof fixture_scratch->dr_buf)),
	                false);

	df_index_roots_init(&fixture_scratch->roots);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local1);
	*(dd_string*)df_array_push(&fixture_scratch->roots.folders) = df_intern(local2);
	const dd_view_string no_without = {NULL, 0};

	df_sync_analysis_result ignored;
	df_sync_analysis_result_init(&ignored);
	(void)df_sync_analysis(&fixture_scratch->roots, remote, true, false, false, false, &df_test_cancel,
	                       df_test_cancel_gen, no_without, &ignored);
	df_expect_bool_eq(t, true, ignored.valid, "remote-only file does not invalidate a multi-root sync analysis",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 1, ignored.groups.count, "the remote-only file is still reported", __FILE__, __LINE__);
	for (size_t gi = 0; gi < ignored.groups.count; ++gi)
	{
		const df_sync_analysis_group* g = (const df_sync_analysis_group*)df_array_at(&ignored.groups, gi);
		for (size_t ii = 0; ii < g->items.count; ++ii)
		{
			const df_sync_analysis_item* item = (const df_sync_analysis_item*)df_array_at(&g->items, ii);
			df_expect_i32_eq(t, (int32_t)DF_SYNC_NONE, (int32_t)item->action, "the remote-only file is ignored",
			                 __FILE__, __LINE__);
		}
	}
	df_sync_analysis_result_free(&ignored);

	df_sync_analysis_result copied;
	df_sync_analysis_result_init(&copied);
	(void)df_sync_analysis(&fixture_scratch->roots, remote, false, true, false, false, &df_test_cancel,
	                       df_test_cancel_gen, no_without, &copied);
	df_expect_bool_eq(t, false, copied.valid, "copying a remote-only file needs an unambiguous local root", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT, (int32_t)copied.reason,
	                 "reports ambiguous roots", __FILE__, __LINE__);
	df_sync_analysis_result_free(&copied);

	df_index_roots_free(&fixture_scratch->roots);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_select_sync_actions(dd_test* t)
{
	// Modified times are FILETIME ticks; a second is ten million of them.
	const int64_t s = INT64_C(10000000);

	df_expect_i32_eq(t, (int32_t)DF_SYNC_DELETE_LOCAL,
	                 (int32_t)df_calc_sync_action(true, false, 10 * s, 0, 100, 0, false, false, true, false),
	                 "delete local is independent", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_DELETE_REMOTE,
	                 (int32_t)df_calc_sync_action(false, true, 0, 10 * s, 0, 100, false, false, false, true),
	                 "delete remote is independent", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_COPY_REMOTE,
	                 (int32_t)df_calc_sync_action(true, false, 10 * s, 0, 100, 0, true, false, true, false),
	                 "copy local to remote takes precedence over delete local", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_COPY_LOCAL,
	                 (int32_t)df_calc_sync_action(false, true, 0, 10 * s, 0, 100, false, true, false, true),
	                 "copy remote to local takes precedence over delete remote", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_COPY_REMOTE,
	                 (int32_t)df_calc_sync_action(true, true, 20 * s, 10 * s, 100, 100, true, true, true, true),
	                 "newer local file copies to remote", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_COPY_LOCAL,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s, 20 * s, 100, 100, true, true, true, true),
	                 "newer remote file copies to local", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_NONE,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s, 10 * s, 100, 100, true, true, true, true),
	                 "matching timestamps need no action", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_CONFLICT,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s, 10 * s, 101, 100, true, false, false, false),
	                 "one-way sync preserves both versions", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_CONFLICT,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s, 10 * s, 100, 101, false, true, false, false),
	                 "reverse one-way sync preserves both versions", __FILE__, __LINE__);

	// FAT32 rounds a copy's modified time to two seconds and exFAT to ten milliseconds, in either direction.
	df_expect_i32_eq(t, (int32_t)DF_SYNC_NONE,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s + s / 2, 10 * s, 100, 100, true, true, false,
	                                              false),
	                 "a copy whose time the drive rounded down is not copied again", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_NONE,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s, 10 * s + 2 * s, 100, 100, true, true, false,
	                                              false),
	                 "a copy whose time the drive rounded up by two seconds is not copied back", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_COPY_REMOTE,
	                 (int32_t)df_calc_sync_action(true, true, 13 * s, 10 * s, 100, 100, true, true, false, false),
	                 "three seconds newer is a change", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_CONFLICT,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s + s, 10 * s, 101, 100, true, false, false, false),
	                 "a size change within the rounding is a conflict", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_SYNC_CONFLICT,
	                 (int32_t)df_calc_sync_action(true, true, 10 * s + s, 10 * s, 101, 100, true, true, false, false),
	                 "a size change within the rounding has no direction when both are enabled", __FILE__, __LINE__);
}

static void should_show_the_latest_running_work_on_the_taskbar(dd_test* t)
{
	df_work_progress_reports reports;
	df_work_progress_reports_init(&reports);
	const int32_t view = 0;
	const int32_t dialog = 0;
	df_work_progress_report latest = {0};

	df_expect_bool_eq(t, false, df_work_progress_reports_latest(&reports, &latest), "nothing running shows nothing",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_work_progress_reports_finish(&reports, &view),
	                  "ending work that never ran changes nothing", __FILE__, __LINE__);

	df_work_progress_reports_update(&reports, &view, 2, 10);
	df_work_progress_reports_update(&reports, &dialog, 0, 0);
	df_expect_bool_eq(t, true, df_work_progress_reports_latest(&reports, &latest) && latest.source == &dialog,
	                  "the button follows whichever reported last", __FILE__, __LINE__);

	df_work_progress_reports_update(&reports, &view, 3, 10);
	df_expect_bool_eq(t, true, df_work_progress_reports_latest(&reports, &latest) && latest.source == &view,
	                  "and goes back to the view when it reports again", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)latest.done, "with its latest position", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_work_progress_reports_finish(&reports, &view), "the view's run ends", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_work_progress_reports_latest(&reports, &latest) && latest.source == &dialog,
	                  "the dialog still running takes the button back", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_work_progress_reports_finish(&reports, &view),
	                  "a view reporting its end again changes nothing", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_work_progress_reports_finish(&reports, &dialog), "the dialog ends", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_work_progress_reports_latest(&reports, &latest),
	                  "nothing left running clears the button", __FILE__, __LINE__);
}

static void add_test_tool(df_file_tools_result* result, dd_string exe, dd_string extensions, dd_string group)
{
	df_file_tool* tool = (df_file_tool*)df_array_push(&result->tools);
	if (tool != NULL)
	{
		memset(tool, 0, sizeof *tool);
		tool->exe = df_intern(exe);
		tool->text = df_intern(exe);
		tool->extensions = df_intern(extensions);
		tool->group = df_intern(group);
		tool->invoke_text = df_intern(df_cs("{exe-path} {item-path}"));
	}
}

static void should_offer_every_matching_tool(dd_test* t)
{
	df_file_tools_result result;
	df_file_tools_result_init(&result);
	add_test_tool(&result, df_cs("first"), df_cs("jpg"), df_cs("photo"));
	add_test_tool(&result, df_cs("second"), df_cs("jpg"), df_cs("photo"));
	add_test_tool(&result, df_cs("player"), df_string_empty(), df_cs("video"));
	df_apply_tools(&result);

	const df_file_type_ref jpeg = df_files_file_type_from_name(df_cs("test.jpg"));
	df_array tools;
	df_array_init(&tools, sizeof(const df_file_tool*));
	(void)df_file_type_all_tools(jpeg, &tools);
	df_expect_size_eq(t, 2, tools.count, "every tool declaring the extension is offered", __FILE__, __LINE__);
	if (tools.count >= 2)
	{
		const df_file_tool* t0 = *(const df_file_tool* const*)df_array_at(&tools, 0);
		const df_file_tool* t1 = *(const df_file_tool* const*)df_array_at(&tools, 1);
		df_expect_text_eq(t, df_cs("first"), t0->text, "config order is preserved", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("second"), t1->text, "a tool matched by extension and group is listed once",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_file_tool_invoke(t0, df_string_empty()),
		                  "an unresolved executable is never launched", __FILE__, __LINE__);
	}
	df_array_free(&tools);

	const df_file_type_ref mp4 = df_files_file_type_from_name(df_cs("test.mp4"));
	df_array mp4_tools;
	df_array_init(&mp4_tools, sizeof(const df_file_tool*));
	(void)df_file_type_all_tools(mp4, &mp4_tools);
	df_expect_size_eq(t, 1, mp4_tools.count, "group membership offers a tool with no extension match", __FILE__,
	                  __LINE__);
	df_array_free(&mp4_tools);

	df_file_tools_result empty;
	df_file_tools_result_init(&empty);
	df_apply_tools(&empty);

	df_array cleared;
	df_array_init(&cleared, sizeof(const df_file_tool*));
	(void)df_file_type_all_tools(jpeg, &cleared);
	df_expect_size_eq(t, 0, cleared.count, "reapplying replaces rather than accumulates", __FILE__, __LINE__);
	df_array_free(&cleared);
}

static void should_offer_configured_tools_only_for_one_selected_file(dd_test* t)
{
	struct
	{
		df_index_state index;
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_index_state_init(&fixture_scratch->index, df_test_locations());

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string src_jpg = join_path(test_dir, df_cs("Test.jpg"),
	                                    dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path1 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->p1_buf,
	                                                                           sizeof fixture_scratch->p1_buf));
	const dd_string path2 = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->p2_buf,
	                                                                           sizeof fixture_scratch->p2_buf));
	copy_file_local(src_jpg, path1, false);
	copy_file_local(src_jpg, path2, false);

	df_item_set single;
	df_item_set_init(&single);
	(void)add_loaded_item(&single, &fixture_scratch->index, path1, false);
	df_expect_text_ieq(t, path1, df_selected_external_tool_target(&single),
	                   "a singular selected file is the configured-tool target", __FILE__, __LINE__);

	df_item_set multiple;
	df_item_set_init(&multiple);
	(void)df_item_set_copy(&multiple, &single);
	(void)add_loaded_item(&multiple, &fixture_scratch->index, path2, false);
	df_expect_bool_eq(t, true, df_selected_external_tool_target(&multiple).len == 0,
	                  "configured tools are absent for a multi-file selection", __FILE__, __LINE__);

	df_item_set_free(&multiple);
	df_item_set_free(&single);
	df_index_state_free(&fixture_scratch->index);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #175 - Sidebar history chart doesn't show the whole collection
// The date histogram must record files older than 10 years so the (now
// user-configurable) chart can display the full collection span.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void record_created_in_hist(df_index_histograms* h, const df_location_cache* locations, int32_t this_year,
                                   int32_t years_ago, int32_t month)
{
	df_index_file f;
	memset(&f, 0, sizeof f);
	f.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	f.file_created = make_date_utc(this_year - years_ago, month, 1, 0, 0, 0);
	f.file_modified = f.file_created;
	df_index_histograms_record(h, locations, &f, df_string_empty());
}

static void should_record_history_beyond_ten_years(dd_test* t)
{
	const txt_date now_d = {(uint64_t)sys_utc_now()};
	const int32_t this_year = txt_date_to_day(now_d).year;

	df_index_histograms* h = df_index_histograms_make();
	if (!DD_EXPECT(t, h != NULL))
	{
		return;
	}
	const df_location_cache* locations = df_test_locations();

	record_created_in_hist(h, locations, this_year, 0, 3);
	record_created_in_hist(h, locations, this_year, 9, 6);
	record_created_in_hist(h, locations, this_year, 15, 6);
	record_created_in_hist(h, locations, this_year, 40, 1);

	df_expect_i32_eq(t, 1, h->dates.dates[0 * 12 + (3 - 1)].created, "this year recorded", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, h->dates.dates[9 * 12 + (6 - 1)].created, "9-year-old recorded", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, h->dates.dates[15 * 12 + (6 - 1)].created, "15-year-old recorded (beyond old cap)", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1, h->dates.dates[40 * 12 + (1 - 1)].created, "40-year-old recorded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, DF_MAX_HISTORY_YEARS > 10, "history capacity beyond 10 years", __FILE__, __LINE__);

	df_index_histograms_release(h);
}

typedef struct timeline_query_ctx
{
	dd_string shown;
	int32_t listed;
	bool found;
} timeline_query_ctx;

static void timeline_query_cb(void* raw_ctx, df_array* results, bool complete)
{
	(void)complete;
	timeline_query_ctx* ctx = (timeline_query_ctx*)raw_ctx;
	ctx->listed += (int32_t)results->count;
	for (size_t i = 0; i < results->count; ++i)
	{
		const df_query_item* qi = (const df_query_item*)df_array_at(results, i);
		if (df_text_ieq(qi->path, ctx->shown))
		{
			ctx->found = true;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The timeline is a navigation surface: clicking a month runs a search. A chart that buckets an
// item under one date while the search answers with another is "click to open finds nothing" at the
// place a user is most likely to click. Both halves resolve through prop::item_metadata::created(),
// and only the round trip proves they still agree - neither half can be checked alone.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_answer_a_timeline_month_with_its_own_items(dd_test* t)
{
	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_alloc_use(NULL);
	df_index_state_update_summary(&stc->test_index, 0);
	df_alloc_use(t->alloc);

	const df_index_histograms* histograms = df_index_state_histograms(&stc->test_index);
	if (!DD_EXPECT(t, histograms != NULL))
	{
		return;
	}
	const int32_t year = histograms->year;
	int32_t months_checked = 0;

	const size_t total_cells = sizeof histograms->dates.dates / sizeof histograms->dates.dates[0];
	for (size_t idx = 0; idx < total_cells; ++idx)
	{
		if (histograms->dates.dates[idx].created == 0)
		{
			continue;
		}
		const dd_string shown = histograms->dates.representative_paths[idx];
		if (shown.len == 0)
		{
			continue;
		}

		const int32_t cell_year = year - (int32_t)idx / 12;
		const int32_t cell_month = (int32_t)idx % 12 + 1;

		df_search search;
		df_search_init(&search);
		(void)df_search_add_day(&search, 0, cell_month, cell_year, DF_DATE_PARTS_ORIGINAL);

		timeline_query_ctx qctx = {shown, 0, false};
		df_index_state_query_items(&stc->test_index, &search, timeline_query_cb, &qctx, &df_test_cancel,
		                           df_test_cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);

		df_expect_bool_eq(t, true, qctx.listed > 0, "month lists something", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, qctx.found, "month lists the item its cell draws", __FILE__, __LINE__);
		months_checked += 1;
	}

	df_expect_bool_eq(t, true, months_checked > 0, "the fixture collection populates at least one month", __FILE__,
	                  __LINE__);
	df_index_histograms_release(histograms);
}

static void should_calculate_history_span_from_start_year(dd_test* t)
{
	const int32_t this_year = 2026;

	const df_history_range typed = df_history_range_from_start_year(2010, this_year);
	df_expect_i32_eq(t, 2010, typed.first_year, "a typed start year is taken as given", __FILE__, __LINE__);
	df_expect_i32_eq(t, this_year, typed.last_year, "and the range still ends today", __FILE__, __LINE__);

	// A start year inside the window would leave the calendar with rows the navigator cannot reach.
	const df_history_range recent = df_history_range_from_start_year(this_year, this_year);
	df_expect_i32_eq(t, DF_HISTORY_WINDOW_YEARS, df_history_range_year_count(recent),
	                 "a start year too recent still leaves a window", __FILE__, __LINE__);

	const df_history_range ancient = df_history_range_from_start_year(1800, this_year);
	df_expect_i32_eq(t, DF_MAX_HISTORY_YEARS, df_history_range_year_count(ancient),
	                 "an old start year clamps to what is stored", __FILE__, __LINE__);
}

typedef struct year_and_count
{
	int32_t years_ago;
	int32_t count;
} year_and_count;

static df_history_range auto_range_with(df_date_histogram* h, const year_and_count* entries, size_t n,
                                        int32_t this_year)
{
	memset(h, 0, sizeof *h);
	for (size_t i = 0; i < n; ++i)
	{
		h->dates[(size_t)entries[i].years_ago * 12 + 5].created += entries[i].count;
	}
	return df_history_auto_range(h, this_year);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The navigator's range is worked out from what was indexed, and photographs carry wrong dates. A
// scanner that stamped 1900 on four negatives must not set the scale for twenty thousand photos,
// and a camera whose clock reset must not add a decade nobody photographed.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_choose_a_history_range_that_survives_wrong_dates(dd_test* t)
{
	const int32_t this_year = 2026;
	df_date_histogram* h = (df_date_histogram*)dd_alloc(df_alloc(), sizeof *h);
	if (!DD_EXPECT(t, h != NULL))
	{
		return;
	}

	{
		const df_history_range empty = auto_range_with(h, NULL, 0, this_year);
		df_expect_i32_eq(t, this_year, empty.last_year, "an empty collection still ends today", __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_HISTORY_WINDOW_YEARS, df_history_range_year_count(empty),
		                 "and offers exactly one window", __FILE__, __LINE__);
	}

	{
		// Fifteen real years, and four negatives a scanner stamped 1900.
		year_and_count years[16];
		for (int32_t y = 0; y < 15; ++y)
		{
			years[y] = (year_and_count){y, 800};
		}
		years[15] = (year_and_count){99, 4};
		const df_history_range range = auto_range_with(h, years, 16, this_year);
		df_expect_i32_eq(t, this_year - 14, range.first_year, "the range stops at the real history", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, this_year, range.last_year, "and ends today", __FILE__, __LINE__);
	}

	{
		// A camera whose clock reset: an island of a few dozen behind a decade of silence.
		year_and_count years[12];
		for (int32_t y = 0; y < 10; ++y)
		{
			years[y] = (year_and_count){y, 1000};
		}
		years[10] = (year_and_count){40, 30};
		years[11] = (year_and_count){41, 30};
		const df_history_range range = auto_range_with(h, years, 12, this_year);
		df_expect_i32_eq(t, this_year - 9, range.first_year, "an island behind a long gap is a date bug", __FILE__,
		                 __LINE__);
	}

	{
		// Scanned family photographs are a real decade, however long ago: they are too much of the
		// collection to be a clock that reset, and cutting them would hide them from the navigator.
		year_and_count years[20];
		for (int32_t y = 0; y < 10; ++y)
		{
			years[y] = (year_and_count){y, 1000};
			years[10 + y] = (year_and_count){40 + y, 400};
		}
		const df_history_range range = auto_range_with(h, years, 20, this_year);
		df_expect_i32_eq(t, this_year - 49, range.first_year, "a substantial older decade is kept", __FILE__, __LINE__);
	}

	{
		// One busy year is still eight years of navigator, or there is nothing to navigate.
		const year_and_count years[1] = {{0, 500}};
		const df_history_range range = auto_range_with(h, years, 1, this_year);
		df_expect_i32_eq(t, DF_HISTORY_WINDOW_YEARS, df_history_range_year_count(range),
		                 "the range is never shorter than a window", __FILE__, __LINE__);
	}

	{
		const year_and_count years[2] = {{0, 1}, {20, 1}};
		const df_history_range range = auto_range_with(h, years, 2, this_year);
		df_expect_i32_eq(t, this_year - 20, range.first_year,
		                 "an older photo is half of this collection, not an outlier", __FILE__, __LINE__);
	}

	dd_free(df_alloc(), h, sizeof *h);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The media-type filter (photo/video/audio) survives a save/restore cycle. The
// filter is serialized to a stable
// comma-separated string of group names and rebuilt from it on load.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_persist_media_filter(dd_test* t)
{
	df_filter filter;
	df_filter_init(&filter);
	df_filter_toggle(&filter, &df_file_group_photo);
	df_filter_toggle(&filter, &df_file_group_video);

	uint8_t buf[DF_LINE_CAP];
	const dd_string serialized = df_media_filter_to_string(&filter, dd_slice_of(buf, sizeof buf));
	const df_filter restored = df_media_filter_from_string(serialized);

	df_expect_bool_eq(t, true, df_filter_has_group(&restored, &df_file_group_photo), "photo filter restored", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_filter_has_group(&restored, &df_file_group_video), "video filter restored", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_filter_has_group(&restored, &df_file_group_audio), "audio filter stays off",
	                  __FILE__, __LINE__);

	df_filter empty_in;
	df_filter_init(&empty_in);
	const df_filter empty = df_media_filter_from_string(
		df_media_filter_to_string(&empty_in, dd_slice_of(buf, sizeof buf)));
	df_expect_bool_eq(t, true, df_filter_is_empty(&empty), "empty filter round-trips to empty", __FILE__, __LINE__);

	const df_filter bogus = df_media_filter_from_string(df_cs("photo,not_a_group"));
	df_expect_bool_eq(t, true, df_filter_has_group(&bogus, &df_file_group_photo), "known group parsed", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, bogus.group_count, "unknown group ignored", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #228 - the tag view's action field appeared blank.
// The field is the action to apply ("what to add or remove"), not a view of the current tags,
// so it starts empty by design. What it must get right is the round-trip: a '-' prefix means
// remove, a tag containing white space is quoted, a repeated tag keeps only the last modifier,
// and matching is case-insensitive so "Beach" and "beach" are one action.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void assert_two_tags(dd_test* t, dd_string text, dd_string first, dd_string second)
{
	df_array parsed;
	df_array_init(&parsed, sizeof(df_tag_action));
	(void)df_parse_tag_actions(text, &parsed);
	df_expect_size_eq(t, 2, parsed.count, "two tags", __FILE__, __LINE__);
	if (parsed.count == 2)
	{
		const df_tag_action* a0 = (const df_tag_action*)df_array_at(&parsed, 0);
		const df_tag_action* a1 = (const df_tag_action*)df_array_at(&parsed, 1);
		df_expect_text_eq(t, first, a0->tag, "first tag", __FILE__, __LINE__);
		df_expect_text_eq(t, second, a1->tag, "second tag", __FILE__, __LINE__);
	}
	df_array_free(&parsed);
}

static void should_round_trip_tag_actions(dd_test* t)
{
	uint8_t buf[DF_MESSAGE_CAP];
	df_array actions;
	df_array_init(&actions, sizeof(df_tag_action));

	(void)df_parse_tag_actions(df_string_empty(), &actions);
	df_expect_size_eq(t, 0, actions.count, "an empty field is no actions", __FILE__, __LINE__);
	(void)df_parse_tag_actions(df_cs("   "), &actions);
	df_expect_size_eq(t, 0, actions.count, "white space alone is no actions", __FILE__, __LINE__);
	df_expect_text_eq(t, df_string_empty(),
	                  df_serialize_tag_actions((df_tag_action_view){NULL, 0}, dd_slice_of(buf, sizeof buf)),
	                  "no actions serializes to an empty field", __FILE__, __LINE__);

	(void)df_parse_tag_actions(df_cs("beach -winter \"new york\" -\"old town\""), &actions);
	df_expect_size_eq(t, 4, actions.count, "action count", __FILE__, __LINE__);
	if (actions.count == 4)
	{
		const df_tag_action* a = (const df_tag_action*)actions.p;
		df_expect_text_eq(t, df_cs("beach"), a[0].tag, "first tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, a[0].positive, "unprefixed tag is an add", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("winter"), a[1].tag, "second tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, a[1].positive, "'-' prefixed tag is a remove", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("new york"), a[2].tag, "quoted tag keeps its space", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, a[2].positive, "quoted tag is an add", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("old town"), a[3].tag, "quoted removal keeps its space", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, a[3].positive, "quoted '-' prefixed tag is a remove", __FILE__, __LINE__);
	}

	const dd_string text = df_serialize_tag_actions((df_tag_action_view){(const df_tag_action*)actions.p,
	                                                                     actions.count},
	                                                dd_slice_of(buf, sizeof buf));
	df_array reparsed;
	df_array_init(&reparsed, sizeof(df_tag_action));
	(void)df_parse_tag_actions(text, &reparsed);
	df_expect_size_eq(t, actions.count, reparsed.count, "round-trip action count", __FILE__, __LINE__);
	for (size_t i = 0; i < actions.count && i < reparsed.count; ++i)
	{
		const df_tag_action* a = (const df_tag_action*)df_array_at(&actions, i);
		const df_tag_action* b = (const df_tag_action*)df_array_at(&reparsed, i);
		df_expect_text_eq(t, a->tag, b->tag, "round-trip tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, a->positive, b->positive, "round-trip modifier", __FILE__, __LINE__);
	}
	df_array_free(&reparsed);

	df_array_clear(&actions);
	(void)df_parse_tag_actions(df_cs("Beach -beach"), &actions);
	df_expect_size_eq(t, 1, actions.count, "a repeated tag is one action", __FILE__, __LINE__);
	if (actions.count > 0)
	{
		const df_tag_action* a0 = (const df_tag_action*)df_array_at(&actions, 0);
		df_expect_text_eq(t, df_cs("Beach"), a0->tag, "the first spelling is kept", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, a0->positive, "the last modifier wins", __FILE__, __LINE__);
	}

	df_array_clear(&actions);
	(void)df_parse_tag_actions(df_cs("-beach Beach"), &actions);
	df_expect_size_eq(t, 1, actions.count, "a repeated tag is one action either way round", __FILE__, __LINE__);
	if (actions.count > 0)
	{
		const df_tag_action* a0 = (const df_tag_action*)df_array_at(&actions, 0);
		df_expect_bool_eq(t, true, a0->positive, "the last modifier wins the other way round", __FILE__, __LINE__);
	}

	assert_two_tags(t, df_cs("beach, sunset"), df_cs("beach"), df_cs("sunset"));
	assert_two_tags(t, df_cs("beach,sunset"), df_cs("beach"), df_cs("sunset"));
	assert_two_tags(t, df_cs("\"New York\", beach"), df_cs("New York"), df_cs("beach"));
	assert_two_tags(t, df_cs("beach\r\nsunset"), df_cs("beach"), df_cs("sunset"));

	df_array_clear(&actions);
	(void)df_parse_tag_actions(df_cs("#beach"), &actions);
	df_expect_size_eq(t, 1, actions.count, "hash tag count", __FILE__, __LINE__);
	if (actions.count > 0)
	{
		df_expect_text_eq(t, df_cs("beach"), ((const df_tag_action*)actions.p)[0].tag, "leading hash is syntax",
		                  __FILE__, __LINE__);
	}

	df_array_clear(&actions);
	(void)df_parse_tag_actions(df_cs("#\"New York\" -#\"old town\" #'New Town' \"#1\""), &actions);
	df_expect_size_eq(t, 4, actions.count, "quoted hash action count", __FILE__, __LINE__);
	if (actions.count == 4)
	{
		const df_tag_action* a = (const df_tag_action*)actions.p;
		df_expect_text_eq(t, df_cs("New York"), a[0].tag, "quoted double hash tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, a[0].positive, "quoted double hash add", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("old town"), a[1].tag, "quoted hash removal tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, a[1].positive, "quoted hash removal", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("New Town"), a[2].tag, "quoted single hash tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, a[2].positive, "quoted single hash add", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("#1"), a[3].tag, "quoted literal hash is kept", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, a[3].positive, "quoted literal hash add", __FILE__, __LINE__);
	}

	const df_tag_action literals[7] = {
		{df_cs("or"), true},
		{df_cs("and"), true},
		{df_cs("-literal"), true},
		{df_cs("name,with;delimiters|and(parens)"), false},
		{df_cs("line\r\nbreak"), true},
		{df_cs("tab\tname"), true},
		{df_cs("quoted \"tag\""), true},
	};
	const dd_string literal_text = df_serialize_tag_actions((df_tag_action_view){literals, 7},
	                                                        dd_slice_of(buf, sizeof buf));
	df_array_clear(&actions);
	(void)df_parse_tag_actions(literal_text, &actions);
	df_expect_size_eq(t, 7, actions.count, "literal action count", __FILE__, __LINE__);
	for (size_t i = 0; i < 7 && i < actions.count; ++i)
	{
		const df_tag_action* b = (const df_tag_action*)df_array_at(&actions, i);
		df_expect_text_eq(t, literals[i].tag, b->tag, "literal tag", __FILE__, __LINE__);
		df_expect_bool_eq(t, literals[i].positive, b->positive, "literal modifier", __FILE__, __LINE__);
	}

	const df_tag_action or_act = {df_cs("or"), true};
	df_array_clear(&actions);
	(void)df_parse_tag_actions(df_serialize_tag_actions((df_tag_action_view){&or_act, 1}, dd_slice_of(buf, sizeof buf)),
	                           &actions);
	if (actions.count > 0)
	{
		df_expect_text_eq(t, df_cs("or"), ((const df_tag_action*)actions.p)[0].tag,
		                  "reserved word survives a recommendation toggle", __FILE__, __LINE__);
	}

	const df_tag_action lit_act = {df_cs("-literal"), true};
	df_array_clear(&actions);
	(void)df_parse_tag_actions(df_serialize_tag_actions((df_tag_action_view){&lit_act, 1},
	                                                    dd_slice_of(buf, sizeof buf)),
	                           &actions);
	if (actions.count > 0)
	{
		df_expect_text_eq(t, df_cs("-literal"), ((const df_tag_action*)actions.p)[0].tag,
		                  "leading marker survives a recommendation toggle", __FILE__, __LINE__);
	}

	df_array_free(&actions);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #229 - switching a group between thumbnails and details did not stick: any search that
// recreated the groups reverted them. The choice is held per media type as a bitmask over
// group_key_type in setting.detail_items, which is what both the group toggle and the group
// construction read, and what the settings store persists.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_persist_detail_display_per_media_type(dd_test* t)
{
	df_settings* s = df_setting();
	const uint32_t saved = s->detail_items;

	s->detail_items = 0;

	df_settings_set_detail_display(s, DF_GROUP_KEY_PHOTO, true);
	df_expect_bool_eq(t, true, df_settings_is_detail_display(s, DF_GROUP_KEY_PHOTO), "photo set to detail", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, false, df_settings_is_detail_display(s, DF_GROUP_KEY_VIDEO), "video unaffected", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_settings_is_detail_display(s, DF_GROUP_KEY_AUDIO), "audio unaffected", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_settings_is_detail_display(s, DF_GROUP_KEY_FOLDER), "folder unaffected", __FILE__,
	                  __LINE__);

	df_settings_set_detail_display(s, DF_GROUP_KEY_VIDEO, true);
	df_settings_set_detail_display(s, DF_GROUP_KEY_PHOTO, false);
	df_expect_bool_eq(t, false, df_settings_is_detail_display(s, DF_GROUP_KEY_PHOTO), "photo back to thumbnails",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_settings_is_detail_display(s, DF_GROUP_KEY_VIDEO), "video still detail", __FILE__,
	                  __LINE__);

	df_settings_set_detail_display(s, DF_GROUP_KEY_AUDIO, false);
	df_expect_bool_eq(t, true, df_settings_is_detail_display(s, DF_GROUP_KEY_VIDEO),
	                  "video survives an unrelated clear", __FILE__, __LINE__);

	static const df_group_key_type all[] = {
		DF_GROUP_KEY_FOLDER,  DF_GROUP_KEY_PHOTO,         DF_GROUP_KEY_VIDEO,
		DF_GROUP_KEY_AUDIO,   DF_GROUP_KEY_GROUPED_VALUE, DF_GROUP_KEY_GROUPED_NO_VALUE,
		DF_GROUP_KEY_ARCHIVE, DF_GROUP_KEY_RETRO,         DF_GROUP_KEY_OTHER,
	};

	for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i)
	{
		const uint32_t type = (uint32_t)all[i];
		s->detail_items = 0;
		df_settings_set_detail_display(s, type, true);
		df_expect_bool_eq(t, true, df_settings_is_detail_display(s, type), "media type set to detail", __FILE__,
		                  __LINE__);

		bool others_unset = true;
		for (size_t j = 0; j < sizeof all / sizeof all[0]; ++j)
		{
			const uint32_t other = (uint32_t)all[j];
			if (other != type && df_settings_is_detail_display(s, other))
			{
				others_unset = false;
			}
		}
		df_expect_bool_eq(t, true, others_unset, "no other media type shares this bit", __FILE__, __LINE__);
	}

	s->detail_items = saved;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #135 - Rating/labeling via NumPad not working
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_map_numpad_digits_to_rating_keys(dd_test* t)
{
	for (uint16_t d = 0; d < 10; ++d)
	{
		const uint16_t np = (uint16_t)(PF_KEY_NUMPAD_0 + d);
		const uint16_t top = (uint16_t)('0' + d);
		df_expect_u32_eq(t, top, df_normalize_numpad(np), "keypad digit maps to top-row digit", __FILE__, __LINE__);
		df_expect_u32_eq(t, top, df_normalize_numpad(top), "top-row digit unchanged", __FILE__, __LINE__);
	}

	df_expect_u32_eq(t, 'A', df_normalize_numpad('A'), "letter unchanged", __FILE__, __LINE__);
	df_expect_u32_eq(t, PF_KEY_NUMPAD_0 - 1, df_normalize_numpad(PF_KEY_NUMPAD_0 - 1), "below range unchanged",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, PF_KEY_NUMPAD_MULTIPLY, df_normalize_numpad(PF_KEY_NUMPAD_MULTIPLY), "above range unchanged",
	                 __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #227 - Removed default sidebar tags reappear after restart
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_only_seed_favorite_tags_on_first_run(dd_test* t)
{
	df_expect_bool_eq(t, true, df_should_seed_default_favorite_tags(false, true, true), "first run seeds defaults",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_seed_default_favorite_tags(true, true, false), "cleared list stays cleared",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_seed_default_favorite_tags(true, false, false), "configured list not seeded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_seed_default_favorite_tags(false, false, false),
	                  "existing tags preserved on upgrade", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_seed_default_favorite_tags(false, true, false),
	                  "legacy empty list stays empty", __FILE__, __LINE__);
}

// A command that rewrites pixels - Rotate, the wallpaper, a shared copy - encodes with the user's save
// settings, as the editor does. Rotate re-encoded a lossless WebP original at quality 70 whatever was set.
static void should_encode_commands_with_the_save_settings(dd_test* t)
{
	df_settings* s = df_setting();
	const int32_t saved_jq = s->jpeg_save_quality;
	const int32_t saved_wq = s->webp_quality;
	const bool saved_wl = s->webp_lossless;
	const int32_t saved_xq = s->jxl_quality;
	const bool saved_xl = s->jxl_lossless;
	const int32_t saved_aq = s->avif_quality;
	const bool saved_al = s->avif_lossless;

	s->jpeg_save_quality = 77;
	s->webp_quality = 33;
	s->webp_lossless = true;
	s->jxl_quality = 55;
	s->jxl_lossless = true;
	s->avif_quality = 44;
	s->avif_lossless = true;

	const df_file_encode_params params = df_make_file_encode_params();

	s->jpeg_save_quality = saved_jq;
	s->webp_quality = saved_wq;
	s->webp_lossless = saved_wl;
	s->jxl_quality = saved_xq;
	s->jxl_lossless = saved_xl;
	s->avif_quality = saved_aq;
	s->avif_lossless = saved_al;

	df_expect_i32_eq(t, 77, params.jpeg_save_quality, "JPEG quality", __FILE__, __LINE__);
	df_expect_i32_eq(t, 33, params.webp_quality, "WebP quality", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, params.webp_lossless, "WebP lossless", __FILE__, __LINE__);
	df_expect_i32_eq(t, 55, params.jxl_quality, "JPEG XL quality", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, params.jxl_lossless, "JPEG XL lossless", __FILE__, __LINE__);
	df_expect_i32_eq(t, 44, params.avif_quality, "AVIF quality", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, params.avif_lossless, "AVIF lossless", __FILE__, __LINE__);
}

static void should_start_safe_only_after_repeated_failures(dd_test* t)
{
	struct
	{
		df_settings saved;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_expect_bool_eq(t, false, df_should_start_safe(0), "a clean history starts normally", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_start_safe(1), "one unsettled start could be a kill or power loss", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_should_start_safe(2), "two in a row is a reproducible startup crash", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_should_start_safe(7), "and it stays safe until one start settles", __FILE__,
	                  __LINE__);

	df_settings* s = df_setting();
	fixture_scratch->saved = *s;

	s->show_sidebar = false;
	s->large_font = true;
	s->show_debug_info = true;
	s->sidebar.show_world_map = false;
	s->sidebar.width = 900;
	s->use_gpu = true;
	s->use_d3d11va = true;
	s->use_yuv = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)s->write_folder, sizeof s->write_folder), df_cs("c:\\keep-me"));
	(void)df_text_copy(dd_slice_of((uint8_t*)s->favorite_tags, sizeof s->favorite_tags), df_cs("keep"));
	(void)df_text_copy(dd_slice_of((uint8_t*)s->language, sizeof s->language), df_cs("de"));

	df_settings_reset_presentation();

	df_expect_bool_eq(t, true, s->show_sidebar, "the sidebar comes back", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, s->large_font, "font scale returns to default", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, s->show_debug_info, "debug overlay off", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s->sidebar.show_world_map, "sidebar contents return to default", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, s->sidebar.width, "sidebar width returns to auto", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, s->use_gpu, "hardware acceleration off, not merely defaulted", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, s->use_d3d11va, "hardware video decode off", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s->use_yuv, "the yuv fault latch is not the safe start's to clear", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("c:\\keep-me"), df_cs(s->write_folder), "user paths survive", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("keep"), df_cs(s->favorite_tags), "favorite tags survive", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("de"), df_cs(s->language), "language survives", __FILE__, __LINE__);

	*s = fixture_scratch->saved;
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The renderer no longer reads or writes the settings: it reads the YUV latch the app hands it, and
// tells the app when a driver fault clears it.
static void should_hand_the_renderer_its_yuv_latch(dd_test* t)
{
	df_settings* s = df_setting();
	const bool saved = s->use_yuv;

	s->use_yuv = false;
	df_connect_yuv_latch();
	df_expect_bool_eq(t, false, df_yuv_textures_allowed(), "a driver that faulted in an earlier run keeps YUV off",
	                  __FILE__, __LINE__);

	s->use_yuv = true;
	df_connect_yuv_latch();
	df_expect_bool_eq(t, true, df_yuv_textures_allowed(), "a driver that never faulted may sample YUV", __FILE__,
	                  __LINE__);

	df_on_yuv_fault();
	df_expect_bool_eq(t, false, s->use_yuv, "and a fault this run reaches the setting", __FILE__, __LINE__);

	s->use_yuv = saved;
	df_connect_yuv_latch();
}

static void should_stop_the_thumbnail_size_at_either_end_unless_cycling(dd_test* t)
{
	struct
	{
		df_settings s;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	memset(&fixture_scratch->s, 0, sizeof fixture_scratch->s);
	df_settings_set_item_scale_position(&fixture_scratch->s, DF_ITEM_SCALE_POSITION_MAX);
	df_settings_step_item_scale(&fixture_scratch->s, 1, false);
	df_expect_i32_eq(t, DF_ITEM_SCALE_POSITION_MAX, df_settings_item_scale_slider_position(&fixture_scratch->s),
	                 "a wheel step past the largest size keeps it", __FILE__, __LINE__);

	df_settings_set_item_scale_position(&fixture_scratch->s, 0);
	df_settings_step_item_scale(&fixture_scratch->s, -1, false);
	df_expect_i32_eq(t, 0, df_settings_item_scale_slider_position(&fixture_scratch->s),
	                 "and past the smallest keeps that", __FILE__, __LINE__);

	df_settings_step_item_scale(&fixture_scratch->s, 1, false);
	df_expect_bool_eq(t, true, df_settings_item_scale_slider_position(&fixture_scratch->s) > 0,
	                  "a step between the ends still moves", __FILE__, __LINE__);

	df_settings_set_item_scale_position(&fixture_scratch->s, DF_ITEM_SCALE_POSITION_MAX);
	df_settings_step_item_scale(&fixture_scratch->s, 1, true);
	df_expect_i32_eq(t, 0, df_settings_item_scale_slider_position(&fixture_scratch->s),
	                 "the toggle button cycles back to the smallest", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_group_a_day_as_today_or_yesterday_against_the_local_day(dd_test* t)
{
	const uint32_t today = txt_date_to_days(txt_date_from_day((txt_day){2026, 11, 2, 0, 0, 0}));
	const txt_date morning = txt_date_from_day((txt_day){2026, 11, 2, 7, 30, 0});
	const txt_date night = txt_date_from_day((txt_day){2026, 11, 1, 22, 0, 0});
	const txt_date older_dt = txt_date_from_day((txt_day){2026, 10, 31, 12, 0, 0});

	df_expect_i64_eq(t, 0, df_date_group_key((int64_t)morning.intervals, today).order1, "this morning is Today",
	                 __FILE__, __LINE__);
	df_expect_i64_eq(t, 1, df_date_group_key((int64_t)night.intervals, today).order1, "last night is Yesterday",
	                 __FILE__, __LINE__);

	const df_group_key older = df_date_group_key((int64_t)older_dt.intervals, today);
	df_expect_i64_eq(t, 3000 - 2026, older.order1, "an older day groups by its year", __FILE__, __LINE__);
	df_expect_i64_eq(t, 100 - 10, older.order2, "and its month", __FILE__, __LINE__);

	int64_t now_local = 0;
	(void)sys_utc_to_local((int64_t)sys_utc_now(), &now_local);
	df_expect_i64_eq(t, 0, df_date_group_key(now_local, df_local_today_days()).order1, "the local time now is Today",
	                 __FILE__, __LINE__);
}

// Selecting several files in Explorer starts one process each, and they all reach the shared count
// before any of them can settle. Concurrency is not a crash history.
static void should_not_count_concurrent_starts(dd_test* t)
{
	const df_startup_history owner = df_decide_startup(true, 1);
	df_expect_bool_eq(t, true, owner.record, "the launch holding the startup scope records its attempt", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, 2, owner.next_unsettled, "and raises the count", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, owner.safe_start, "one unsettled start is not yet a crash loop", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_decide_startup(true, 2).safe_start, "two unsettled starts still escalate", __FILE__,
	                  __LINE__);

	const df_startup_history concurrent = df_decide_startup(false, 5);
	df_expect_bool_eq(t, false, concurrent.record, "a concurrent launch must not raise the count", __FILE__, __LINE__);
	df_expect_u32_eq(t, 5, concurrent.next_unsettled, "so the count is left where it was", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, concurrent.safe_start, "and it must not throw away the user's settings", __FILE__,
	                  __LINE__);
}

static void should_restore_history_selection(dd_test* t)
{
	struct
	{
		df_history_state history;
		df_search search_a;
		df_search search_b;
		df_search unresolved_area;
		df_search resolved_area;
		df_history_entry entry;
		df_history_state area_history;
		df_map_location_area munich;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_history_state_init(&fixture_scratch->history);

	(void)df_search_parse(df_cs("one"), &fixture_scratch->search_a);
	(void)df_search_parse(df_cs("two"), &fixture_scratch->search_b);
	(void)df_search_parse(df_cs("area:Munich"), &fixture_scratch->unresolved_area);
	fixture_scratch->resolved_area = fixture_scratch->unresolved_area;
	memset(&fixture_scratch->munich, 0, sizeof fixture_scratch->munich);
	df_text_copy(dd_slice_of(fixture_scratch->munich.name, sizeof fixture_scratch->munich.name), df_cs("Munich"));
	fixture_scratch->munich.cell = (ld_point){136, 29};
	fixture_scratch->munich.cell_span = 1;
	df_search_resolve_area(&fixture_scratch->resolved_area, &fixture_scratch->munich);

	const dd_string selected_a = df_intern(df_cs("c:\\one.jpg"));
	const dd_string selected_b = df_intern(df_cs("c:\\two.jpg"));
	const dd_view_string empty_sel = {NULL, 0};
	const dd_view_string sel_a = {&selected_a, 1};
	const dd_view_string sel_b = {&selected_b, 1};

	df_history_state_add(&fixture_scratch->history, &fixture_scratch->search_a, empty_sel, empty_sel);
	df_history_state_add(&fixture_scratch->history, &fixture_scratch->search_b, sel_a, empty_sel);

	memset(&fixture_scratch->entry, 0, sizeof fixture_scratch->entry);
	df_array_init(&fixture_scratch->entry.selected, sizeof(dd_string));

	df_expect_bool_eq(t, true, df_history_state_move_pos(&fixture_scratch->history, -1, sel_b, &fixture_scratch->entry),
	                  "browse back succeeds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_eq(&fixture_scratch->entry.search, &fixture_scratch->search_a),
	                  "back restores first search", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->entry.selected.count == 1 &&
	                      df_text_ieq(*(const dd_string*)df_array_at(&fixture_scratch->entry.selected, 0), selected_a),
	                  "back restores first selection", __FILE__, __LINE__);
	df_history_state_add(&fixture_scratch->history, &fixture_scratch->entry.search, sel_b, empty_sel);
	df_array_clear(&fixture_scratch->entry.selected);

	df_expect_bool_eq(t, true, df_history_state_move_pos(&fixture_scratch->history, 1, sel_a, &fixture_scratch->entry),
	                  "browse forward succeeds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_eq(&fixture_scratch->entry.search, &fixture_scratch->search_b),
	                  "forward restores second search", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->entry.selected.count == 1 &&
	                      df_text_ieq(*(const dd_string*)df_array_at(&fixture_scratch->entry.selected, 0), selected_b),
	                  "forward restores second selection", __FILE__, __LINE__);
	df_history_state_add(&fixture_scratch->history, &fixture_scratch->entry.search, sel_a, empty_sel);
	df_array_clear(&fixture_scratch->entry.selected);

	df_expect_bool_eq(t, true, df_history_state_move_pos(&fixture_scratch->history, -1, sel_b, &fixture_scratch->entry),
	                  "second browse back succeeds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->entry.selected.count == 1 &&
	                      df_text_ieq(*(const dd_string*)df_array_at(&fixture_scratch->entry.selected, 0), selected_a),
	                  "opening history entries does not overwrite their selection", __FILE__, __LINE__);
	df_array_free(&fixture_scratch->entry.selected);
	df_history_state_free(&fixture_scratch->history);

	df_history_state_init(&fixture_scratch->area_history);
	df_history_state_add(&fixture_scratch->area_history, &fixture_scratch->unresolved_area, empty_sel, empty_sel);
	df_history_state_replace_current_search(&fixture_scratch->area_history, &fixture_scratch->unresolved_area,
	                                        &fixture_scratch->resolved_area);
	df_expect_size_eq(t, 1, fixture_scratch->area_history.count,
	                  "deferred area resolution does not add a history entry", __FILE__, __LINE__);
	if (fixture_scratch->area_history.count > 0)
	{
		df_expect_bool_eq(t, true,
		                  df_search_eq(&fixture_scratch->area_history.entries[fixture_scratch->area_history.count - 1]
		                                    .search,
		                               &fixture_scratch->resolved_area),
		                  "deferred area resolution updates the current history entry", __FILE__, __LINE__);
	}
	df_history_state_free(&fixture_scratch->area_history);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct nav_gate_ctx
{
	df_search vetoed_search;
} nav_gate_ctx;

static bool nav_gate_can_open(void* raw_ctx, const df_search* search)
{
	const nav_gate_ctx* ctx = (const nav_gate_ctx*)raw_ctx;
	return df_search_is_empty(&ctx->vetoed_search) || !df_search_eq(search, &ctx->vetoed_search);
}

static void should_commit_history_navigation_only_after_open_is_accepted(dd_test* t)
{
	struct
	{
		df_search search_a;
		df_search search_b;
		df_search search_c;
		nav_gate_ctx gate;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	memset(&fixture_scratch->gate, 0, sizeof fixture_scratch->gate);
	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_set_test_can_open_search(nav_gate_can_open, &fixture_scratch->gate);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	(void)df_search_parse(df_cs("history-a"), &fixture_scratch->search_a);
	(void)df_search_parse(df_cs("history-b"), &fixture_scratch->search_b);
	(void)df_search_parse(df_cs("history-c"), &fixture_scratch->search_c);
	const dd_view_string empty_sel = {NULL, 0};

	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &fixture_scratch->search_a, empty_sel),
	                  "first search opens", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &fixture_scratch->search_b, empty_sel),
	                  "second search opens", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &fixture_scratch->search_c, empty_sel),
	                  "third search opens", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->search_c), "the fixture starts at C",
	                  __FILE__, __LINE__);

	fixture_scratch->gate.vetoed_search = fixture_scratch->search_b;
	df_view_state_browse_back(&fx->state);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->search_c),
	                  "a vetoed Back leaves C displayed", __FILE__, __LINE__);

	const df_history_entry* next_back = NULL;
	df_expect_bool_eq(t, true, df_history_state_entry_at(&fx->state.history, -1, &next_back), "Back is still available",
	                  __FILE__, __LINE__);
	if (next_back != NULL)
	{
		df_expect_bool_eq(t, true, df_search_eq(&next_back->search, &fixture_scratch->search_b),
		                  "and still targets the rejected entry", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, false, df_history_state_can_browse_forward(&fx->state.history),
	                  "Forward is not invented by a rejected Back", __FILE__, __LINE__);

	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_view_state_browse_back(&fx->state);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->search_b), "accepted Back reaches B",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_history_state_can_browse_forward(&fx->state.history),
	                  "Forward becomes available after accepted Back", __FILE__, __LINE__);

	df_set_test_can_open_search(NULL, NULL);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Explore and Faces, where searches are opened from, are steps of the history: Back from the items one opens returns
// to it as it was left, and Close from it leaves the history standing on the listing Items shows.
static void should_step_back_into_the_view_a_search_was_opened_from(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_search listing, week;
	(void)df_search_parse(df_cs("history-listing"), &listing);
	(void)df_search_parse(df_cs("history-week"), &week);
	const dd_view_string empty_sel = {NULL, 0};

	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &listing, empty_sel), "Items lists a search", __FILE__,
	                  __LINE__);
	(void)df_async_drain(256);

	df_view_state_open_in_history(&fx->state, DF_VIEW_TYPE_EXPLORE, NULL);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_EXPLORE, (int32_t)fx->state.view_mode, "Explore opens over it", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true,
	                  df_view_state_can_browse_history(&fx->state) &&
	                      df_history_state_can_browse_back(&fx->state.history),
	                  "as a step Back takes back", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &week, empty_sel), "a week opens", __FILE__, __LINE__);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	(void)df_async_drain(256);

	df_view_state_browse_back(&fx->state);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_EXPLORE, (int32_t)fx->state.view_mode,
	                 "Back from its items returns to Explore", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &week),
	                  "over the listing, which Back into a view leaves alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_history_state_can_browse_forward(&fx->state.history),
	                  "and Forward can return to the week", __FILE__, __LINE__);

	df_view_state_browse_forward(&fx->state);
	df_expect_bool_eq(t, true, fx->state.view_mode == DF_VIEW_TYPE_ITEMS && df_search_eq(&fx->state.search, &week),
	                  "which it does", __FILE__, __LINE__);

	df_view_state_browse_back(&fx->state);
	df_view_state_browse_back(&fx->state);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, fx->state.view_mode == DF_VIEW_TYPE_ITEMS && df_search_eq(&fx->state.search, &listing),
	                  "Back again reaches the listing Explore was opened from", __FILE__, __LINE__);

	df_view_state_browse_forward(&fx->state);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_EXPLORE, (int32_t)fx->state.view_mode, "Forward opens Explore again",
	                 __FILE__, __LINE__);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_ITEMS, (int32_t)df_history_state_current_view(&fx->state.history),
	                 "closed, the history stands on the listing Items shows", __FILE__, __LINE__);

	const df_history_entry* next = NULL;
	df_expect_bool_eq(t, true,
	                  df_history_state_entry_at(&fx->state.history, 1, &next) && next->view == DF_VIEW_TYPE_EXPLORE,
	                  "with Explore after it for Forward", __FILE__, __LINE__);

	df_view_state_open_in_history(&fx->state, DF_VIEW_TYPE_EXPLORE, NULL);
	df_view_state_open_in_history(&fx->state, DF_VIEW_TYPE_FACES, NULL);
	const df_history_entry* before = NULL;
	df_expect_bool_eq(t, true,
	                  df_history_state_entry_at(&fx->state.history, -1, &before) &&
	                      before->view == DF_VIEW_TYPE_EXPLORE,
	                  "Faces opened from Explore follows it", __FILE__, __LINE__);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_TAGS);
	const ptrdiff_t at = fx->state.history.pos;
	df_view_state_browse_back(&fx->state);
	df_expect_bool_eq(t, true, fx->state.view_mode == DF_VIEW_TYPE_TAGS && fx->state.history.pos == at,
	                  "Back does nothing in a task view", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

static void should_open_an_area_found_later_without_asking_the_view_to_give_way(dd_test* t)
{
	struct
	{
		df_search unresolved;
		df_search elsewhere;
		df_search without;
		nav_gate_ctx gate;
		df_map_location_area munich;
		df_search resolved;
		df_search found_without;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	memset(&fixture_scratch->gate, 0, sizeof fixture_scratch->gate);
	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_set_test_can_open_search(nav_gate_can_open, &fixture_scratch->gate);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	(void)df_search_parse(df_cs("area:Munich"), &fixture_scratch->unresolved);
	memset(&fixture_scratch->munich, 0, sizeof fixture_scratch->munich);
	df_text_copy(dd_slice_of(fixture_scratch->munich.name, sizeof fixture_scratch->munich.name), df_cs("Munich"));
	fixture_scratch->munich.cell = (ld_point){136, 29};
	fixture_scratch->munich.cell_span = 1;
	fixture_scratch->resolved = fixture_scratch->unresolved;
	df_search_resolve_area(&fixture_scratch->resolved, &fixture_scratch->munich);
	const dd_view_string empty_sel = {NULL, 0};

	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &fixture_scratch->unresolved, empty_sel),
	                  "the area search opens before its area is known", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->unresolved), "unresolved", __FILE__,
	                  __LINE__);

	fixture_scratch->gate.vetoed_search = fixture_scratch->resolved;
	df_array_clear(&fx->state.map_locations);
	*(df_map_location_area*)df_array_push(&fx->state.map_locations) = fixture_scratch->munich;
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &fixture_scratch->resolved, empty_sel),
	                  "the search opens again with its area found", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->resolved), "and shows the area",
	                  __FILE__, __LINE__);

	(void)df_search_parse(df_cs("elsewhere"), &fixture_scratch->elsewhere);
	fixture_scratch->gate.vetoed_search = fixture_scratch->elsewhere;
	df_expect_bool_eq(t, false, df_view_state_open(&fx->state, &fixture_scratch->elsewhere, empty_sel),
	                  "another scope still asks", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("-area:Munich"), &fixture_scratch->without);
	df_expect_bool_eq(t, false, df_finding_areas_only_adds(&fixture_scratch->without),
	                  "finding an area searched without takes away", __FILE__, __LINE__);
	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_array_clear(&fx->state.map_locations);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &fixture_scratch->without, empty_sel),
	                  "the search opens before its area is known", __FILE__, __LINE__);
	(void)df_async_drain(256);
	fixture_scratch->found_without = fixture_scratch->without;
	df_search_resolve_area(&fixture_scratch->found_without, &fixture_scratch->munich);
	fixture_scratch->gate.vetoed_search = fixture_scratch->found_without;
	*(df_map_location_area*)df_array_push(&fx->state.map_locations) = fixture_scratch->munich;
	df_expect_bool_eq(t, false, df_view_state_open(&fx->state, &fixture_scratch->found_without, empty_sel),
	                  "found, it asks the view as any new scope does", __FILE__, __LINE__);

	df_set_test_can_open_search(NULL, NULL);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_reveal_an_external_file_without_bypassing_navigation_guards(dd_test* t)
{
	struct
	{
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t other_buf[DF_PATH_CAP];
		df_search scope;
		uint8_t sp_buf[DF_PATH_CAP];
		uint8_t other_sp_buf[DF_PATH_CAP];
		nav_gate_ctx gate;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	memset(&fixture_scratch->gate, 0, sizeof fixture_scratch->gate);
	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_set_test_can_open_search(nav_gate_can_open, &fixture_scratch->gate);

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string file = join_path(test_dir, df_cs("Test.jpg"),
	                                 dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
	const dd_string other = join_path(test_dir, df_cs("Cube.png"),
	                                  dd_slice_of(fixture_scratch->other_buf, sizeof fixture_scratch->other_buf));

	df_search_init(&fixture_scratch->scope);
	(void)df_search_add_selector_text(&fixture_scratch->scope, test_dir);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	const dd_view_string empty_sel = {NULL, 0};
	(void)df_view_state_open(&fx->state, &fixture_scratch->scope, empty_sel);
	df_filter_wildcard(&fx->state.filter, df_cs("no-file-could-match-this"));
	df_view_state_update_item_groups(&fx->state);
	df_view_state_update_selection(&fx->state);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MEDIA);
	fixture_scratch->gate.vetoed_search = fixture_scratch->scope;

	df_expect_bool_eq(t, false, df_view_state_open_external_file(&fx->state, file),
	                  "busy or unsaved work can refuse the open", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_filter_is_empty(&fx->state.filter), "refusal leaves the user's filter intact",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_MEDIA, (int32_t)fx->state.view_mode,
	                 "refusal leaves the current view intact", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_item_set_count(&fx->state.selected), "refusal does not select a hidden target", __FILE__,
	                  __LINE__);

	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_expect_bool_eq(t, true, df_view_state_open_external_file(&fx->state, file), "an accepted external open succeeds",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_filter_is_empty(&fx->state.filter),
	                  "a listing filter cannot hide an explicit file request", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_ITEMS, (int32_t)fx->state.view_mode, "the preview and listing are shown",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->scope),
	                  "the target's containing folder is opened", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected),
	                  "the target is selected even within the same folder", __FILE__, __LINE__);
	if (df_item_set_count(&fx->state.selected) > 0)
	{
		const dd_string sp = df_item_path(df_item_set_at(&fx->state.selected, 0),
		                                  dd_slice_of(fixture_scratch->sp_buf, sizeof fixture_scratch->sp_buf));
		df_expect_text_ieq(t, file, sp, "the requested file is the selection", __FILE__, __LINE__);
	}

	const uint64_t held_key = df_item_set_count(&fx->state.selected) > 0 ? df_item_set_at(&fx->state.selected, 0)->key
	                                                                     : 0;
	fx->state.pin_item_key = held_key;
	fixture_scratch->gate.vetoed_search = fixture_scratch->scope;
	df_expect_bool_eq(t, false, df_view_state_open_external_file(&fx->state, other),
	                  "a held comparison cannot bypass the navigation guard", __FILE__, __LINE__);
	df_expect_u64_eq(t, held_key, fx->state.pin_item_key, "a refused external open keeps the held item", __FILE__,
	                 __LINE__);

	df_search_init(&fixture_scratch->gate.vetoed_search);
	df_expect_bool_eq(t, true, df_view_state_open_external_file(&fx->state, other),
	                  "a later request replaces the first", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, fx->state.pin_item_key, "an explicit file request releases the held comparison", __FILE__,
	                 __LINE__);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "the two requests are not combined", __FILE__,
	                  __LINE__);
	if (df_item_set_count(&fx->state.selected) > 0)
	{
		const dd_string sp = df_item_path(df_item_set_at(&fx->state.selected, 0),
		                                  dd_slice_of(fixture_scratch->other_sp_buf,
		                                              sizeof fixture_scratch->other_sp_buf));
		df_expect_text_ieq(t, other, sp, "the latest request wins", __FILE__, __LINE__);
	}

	df_set_test_can_open_search(NULL, NULL);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_select_items(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());

	df_array paths;
	df_array_init(&paths, sizeof(dd_string));
	(void)df_item_set_file_paths(&fx->state.search_items, false, &paths);
	df_expect_size_eq(t, DF_TEST_EXPECTED_CACHED_ITEM_COUNT + 1, paths.count, "items loaded into state", __FILE__,
	                  __LINE__);
	df_array_clear(&paths);
	(void)df_item_set_file_paths(&fx->state.search_items, true, &paths);
	df_expect_size_eq(t, DF_TEST_EXPECTED_CACHED_ITEM_COUNT + 2, paths.count, "items loaded into state with xmp",
	                  __FILE__, __LINE__);
	df_array_clear(&paths);
	(void)df_item_set_folder_paths(&fx->state.search_items, &paths);
	df_expect_size_eq(t, 4, paths.count, "folders loaded into state", __FILE__, __LINE__);
	df_array_free(&paths);

	df_expect_size_eq(t, 0, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 3)->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 1)->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 8)->key, true, false, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 2, df_item_set_count(&fx->state.selected), "invalid control selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 1)->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 4)->key, false, true, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 4, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 2)->key, true, false, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 3, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 6)->key, true, false, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 4, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	const df_item* outside = find_item_n(&fx->state, 0);
	const df_item* inside = find_item_n(&fx->state, 1);
	df_item_set set_tmp;
	df_item_set_init(&set_tmp);
	(void)df_item_set_add(&set_tmp, outside);
	df_view_state_select_items(&fx->state, &set_tmp, DF_SELECT_REPLACE);
	df_item_set_clear(&set_tmp);
	(void)df_item_set_add(&set_tmp, inside);
	df_view_state_select_items(&fx->state, &set_tmp, DF_SELECT_TOGGLE);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 2, df_item_set_count(&fx->state.selected), "control rectangle preserves outside selection",
	                  __FILE__, __LINE__);
	df_view_state_select_items(&fx->state, &set_tmp, DF_SELECT_TOGGLE);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "control rectangle toggles inside selection",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_set_contains_key(&fx->state.selected, outside->key),
	                  "outside selection remains selected", __FILE__, __LINE__);

	df_item_set_clear(&set_tmp);
	(void)df_item_set_add(&set_tmp, find_item_n(&fx->state, 5));
	df_view_state_select_items(&fx->state, &set_tmp, DF_SELECT_REPLACE);
	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 7)->key, false, true, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 3, df_item_set_count(&fx->state.selected), "shift extends from the focus a rectangle set",
	                  __FILE__, __LINE__);

	df_item_set_clear(&set_tmp);
	(void)df_item_set_add(&set_tmp, find_item_n(&fx->state, 4));
	(void)df_item_set_add(&set_tmp, find_item_n(&fx->state, 5));
	df_view_state_select_items(&fx->state, &set_tmp, DF_SELECT_REPLACE);
	df_view_state_unselect_item(&fx->state, find_item_n(&fx->state, 4)->key);
	df_view_state_select_item(&fx->state, find_item_n(&fx->state, 7)->key, false, true, false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 3, df_item_set_count(&fx->state.selected), "unselecting the anchor moves it to the focus",
	                  __FILE__, __LINE__);

	const df_item* photo = NULL;
	const df_item* other = NULL;
	for (size_t i = 0; i < df_item_set_count(&fx->state.search_items); ++i)
	{
		const df_item* item = df_item_set_at(&fx->state.search_items, i);
		if (!df_item_is_folder(item) && item->ft->group == &df_file_group_photo && photo == NULL)
		{
			photo = item;
		}
		if (!df_item_is_folder(item) && item->ft->group != &df_file_group_photo && other == NULL)
		{
			other = item;
		}
	}
	df_expect_bool_eq(t, true, photo != NULL && other != NULL, "test has photo and non-photo items", __FILE__,
	                  __LINE__);
	if (photo != NULL && other != NULL)
	{
		const uint64_t photo_key = photo->key;
		const uint64_t other_key = other->key;
		df_item_set_clear(&set_tmp);
		(void)df_item_set_add(&set_tmp, photo);
		(void)df_item_set_add(&set_tmp, other);
		df_view_state_select_items(&fx->state, &set_tmp, DF_SELECT_REPLACE);
		df_view_state_update_selection(&fx->state);
		df_expect_size_eq(t, 2, df_item_set_count(&fx->state.selected), "mixed media selection", __FILE__, __LINE__);

		df_filter_add_group(&fx->state.filter, &df_file_group_photo);
		df_view_state_update_item_groups(&fx->state);
		df_view_state_update_selection(&fx->state);
		df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "filtered item removed from selection",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_item_set_contains_key(&fx->state.selected, photo_key),
		                  "visible selected item preserved", __FILE__, __LINE__);

		df_filter_clear(&fx->state.filter);
		df_view_state_update_item_groups(&fx->state);
		df_view_state_update_selection(&fx->state);
		df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "filtered item does not reappear in selection",
		                  __FILE__, __LINE__);

		df_view_state_select_item(&fx->state, other_key, false, false, false);
		df_expect_u64_eq(t, other_key, fx->state.focus_key, "focus follows selection", __FILE__, __LINE__);

		df_filter_add_group(&fx->state.filter, &df_file_group_photo);
		df_view_state_update_item_groups(&fx->state);
		df_view_state_update_selection(&fx->state);
		df_expect_u64_eq(t, 0, fx->state.focus_key, "filtered focus is dropped", __FILE__, __LINE__);

		df_filter_clear(&fx->state.filter);
		df_view_state_update_item_groups(&fx->state);
		df_view_state_select_item(&fx->state, photo_key, false, false, false);
		df_view_state_update_selection(&fx->state);
		df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected),
		                  "selection still works after the focus is dropped", __FILE__, __LINE__);
	}

	df_item_set_free(&set_tmp);
	df_test_fixture_destroy(fx);
}

static void should_toggle_rating(dd_test* t)
{
	struct
	{
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t s1_buf[DF_PATH_CAP];
		uint8_t s2_buf[DF_PATH_CAP];
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string src_path1 = join_path(test_dir, df_cs("Test.jpg"),
	                                      dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf));
	const dd_string src_path2 = join_path(test_dir, df_cs("Gherkin.CR2"),
	                                      dd_slice_of(fixture_scratch->s2_buf, sizeof fixture_scratch->s2_buf));

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("rating"),
	                                                        dd_slice_of(fixture_scratch->tf_buf,
	                                                                    sizeof fixture_scratch->tf_buf));
	const dd_string save_path_1 = join_path(temp_folder, df_cs("r1.jpg"),
	                                        dd_slice_of(fixture_scratch->p1_buf, sizeof fixture_scratch->p1_buf));
	const dd_string save_path_2 = join_path(temp_folder, df_cs("r2.cr2"),
	                                        dd_slice_of(fixture_scratch->p2_buf, sizeof fixture_scratch->p2_buf));
	copy_file_local(src_path1, save_path_1, false);
	copy_file_local(src_path2, save_path_2, false);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	(void)df_test_fixture_browse(fx, temp_folder);
	df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	df_view_state_update_item_groups(&fx->state);

	df_view_state_select_by_name(&fx->state, sys_path_file_name(save_path_1), false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_item_set jpeg_set;
	df_item_set_init(&jpeg_set);
	if (df_item_set_count(&fx->state.selected) > 0)
	{
		const df_item* jpeg = df_item_set_at(&fx->state.selected, 0);
		const uint64_t jpeg_key = jpeg->key;
		(void)df_item_set_add(&jpeg_set, jpeg);

		df_view_state_toggle_rating(&fx->state, NULL, &jpeg_set, 3);
		df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
		                          df_test_cancel_gen, false);
		df_expect_i32_eq(t, 3, df_view_state_displayed_rating(&fx->state), "invalid jpeg rating", __FILE__, __LINE__);

		df_view_state_toggle_rating(&fx->state, NULL, &jpeg_set, 0);
		df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
		                          df_test_cancel_gen, false);
		df_expect_i32_eq(t, 0, df_view_state_displayed_rating(&fx->state), "invalid remove jpeg rating", __FILE__,
		                 __LINE__);

		df_view_state_select_nothing(&fx->state);
		df_view_state_update_selection(&fx->state);
		df_view_state_toggle_rating(&fx->state, NULL, &jpeg_set, 2);
		df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
		                          df_test_cancel_gen, false);
		const df_item* jpeg_live = df_listing_find(&fx->state.listing, jpeg_key);
		df_expect_i32_eq(t, 2, jpeg_live != NULL ? df_item_rating(jpeg_live) : -1,
		                 "inline rating target is independent of selection", __FILE__, __LINE__);
	}
	df_item_set_free(&jpeg_set);

	df_view_state_select_by_name(&fx->state, sys_path_file_name(save_path_2), false);
	df_view_state_update_selection(&fx->state);
	df_expect_size_eq(t, 1, df_item_set_count(&fx->state.selected), "invalid selection", __FILE__, __LINE__);

	df_view_state_toggle_rating(&fx->state, NULL, &fx->state.selected, 4);
	df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	df_expect_i32_eq(t, 4, df_view_state_displayed_rating(&fx->state), "invalid cr2 rating", __FILE__, __LINE__);

	df_index_state_scan_items(&fx->index, &fx->state.search_items, true, false, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	df_expect_i32_eq(t, 4, df_view_state_displayed_rating(&fx->state), "invalid cr2 rating after thumbnail load",
	                 __FILE__, __LINE__);

	df_view_state_toggle_rating(&fx->state, NULL, &fx->state.selected, 0);
	df_index_state_scan_items(&fx->index, &fx->state.search_items, false, false, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	df_expect_i32_eq(t, 0, df_view_state_displayed_rating(&fx->state), "invalid remove cr2 rating", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static const df_item* find_folder_item_named(const df_item_set* items, dd_string name)
{
	for (size_t i = 0; i < df_item_set_count(items); ++i)
	{
		const df_item* item = df_item_set_at(items, i);
		if (df_item_is_folder(item) && dd_string_eq(item->name, name))
		{
			return item;
		}
	}
	return NULL;
}

static bool listing_holds_folder(const df_listing* listing, const df_index_folder* folder)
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

// Bug: a folder's republished summary block was pointed at by the listing's record without the listing holding it, so
// the next republish freed the block under the record; and the snapshot sets kept the old summary, so the next regroup
// lost the folder's count.
static void should_retain_republished_folder_in_listing(dd_test* t)
{
	struct
	{
		uint8_t test_dir_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t sub_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string test_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->test_dir_buf, sizeof fixture_scratch->test_dir_buf));
	const dd_string src_path = join_path(test_dir, df_cs("Test.jpg"),
	                                     dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("folder-summary"),
	                                                        dd_slice_of(fixture_scratch->tf_buf,
	                                                                    sizeof fixture_scratch->tf_buf));
	const dd_string sub_folder = join_path(temp_folder, df_cs("sub"),
	                                       dd_slice_of(fixture_scratch->sub_buf, sizeof fixture_scratch->sub_buf));
	make_dir_recursive(sub_folder);
	const dd_string first = join_path(sub_folder, df_cs("a.jpg"),
	                                  dd_slice_of(fixture_scratch->p1_buf, sizeof fixture_scratch->p1_buf));
	const dd_string second = join_path(sub_folder, df_cs("b.jpg"),
	                                   dd_slice_of(fixture_scratch->p2_buf, sizeof fixture_scratch->p2_buf));
	copy_file_local(src_path, first, false);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	(void)df_test_fixture_browse(fx, temp_folder);
	df_index_state_scan_items(&fx->index, &fx->state.search_items, false, true, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	const df_item* sub = find_folder_item_named(&fx->state.search_items, df_cs("sub"));
	df_expect_bool_eq(t, true, sub != NULL, "the browse lists the subfolder", __FILE__, __LINE__);
	if (sub == NULL)
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const uint64_t sub_key = sub->key;
	const df_item* live = df_listing_find(&fx->state.listing, sub_key);
	const df_index_folder* first_block = live != NULL ? live->folder : NULL;
	df_expect_u64_eq(t, 1u, live != NULL ? live->total_count : 0u, "the first summary counts one file", __FILE__,
	                 __LINE__);

	copy_file_local(src_path, second, false);
	df_index_state_scan_items(&fx->index, &fx->state.search_items, false, true, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	live = df_listing_find(&fx->state.listing, sub_key);
	df_expect_bool_eq(t, true, live != NULL && live->folder != NULL && live->folder != first_block,
	                  "the second summary republished the folder's block", __FILE__, __LINE__);
	if (live != NULL && live->folder != NULL)
	{
		df_expect_bool_eq(t, true, listing_holds_folder(&fx->state.listing, live->folder),
		                  "the listing holds the block its record points at", __FILE__, __LINE__);
		df_expect_u64_eq(t, 2u, live->total_count, "the second summary counts two files", __FILE__, __LINE__);
	}

	df_view_state_update_item_groups(&fx->state);
	live = df_listing_find(&fx->state.listing, sub_key);
	df_expect_u64_eq(t, 2u, live != NULL ? live->total_count : 0u, "a regroup keeps the folder's summary", __FILE__,
	                 __LINE__);
	if (live != NULL && live->folder != NULL)
	{
		df_expect_bool_eq(t, true, listing_holds_folder(&fx->state.listing, live->folder),
		                  "the rebuilt listing holds its record's block", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Bug: a regroup rebuilt the listing's records from the search snapshot and carried only their UI byte, so the presence
// the presence pass had answered, the thumbnail state and the duplicates were lost and asked for again, and a tile
// claim the rebuild orphaned was carried forever.
static void should_keep_runtime_state_across_regroup(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());

	df_item* live = NULL;
	const df_item* snapshot = NULL;
	for (size_t i = 0; i < df_item_set_count(&fx->state.search_items) && live == NULL; ++i)
	{
		const df_item* it = df_item_set_at(&fx->state.search_items, i);
		if (!df_item_is_folder(it))
		{
			live = df_listing_find(&fx->state.listing, it->key);
			snapshot = it;
		}
	}
	df_expect_bool_eq(t, true, live != NULL, "the browse lists a file", __FILE__, __LINE__);
	if (live == NULL || snapshot == NULL)
	{
		df_test_fixture_destroy(fx);
		return;
	}
	const uint64_t key = live->key;
	const bool guess_dims = (snapshot->flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) == 0;
	live->presence = DF_ITEM_PRESENCE_THIS_IN;
	live->duplicates.count = 4;
	live->thumbnail_state = DF_THUMBNAIL_SHELL_RETRY_PENDING | DF_THUMBNAIL_STAGING_REQUESTED;
	live->shell_retry_count = 2;
	if (guess_dims)
	{
		live->width = 640;
		live->height = 480;
	}

	df_view_state_update_item_groups(&fx->state);
	const df_item* after = df_listing_find(&fx->state.listing, key);
	df_expect_bool_eq(t, true, after != NULL, "the file is still listed", __FILE__, __LINE__);
	if (after != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_THIS_IN, (int32_t)after->presence,
		                 "a regroup keeps the presence the presence pass answered", __FILE__, __LINE__);
		df_expect_u64_eq(t, 4u, after->duplicates.count, "a regroup keeps the duplicates", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (after->thumbnail_state & DF_THUMBNAIL_SHELL_RETRY_PENDING) != 0,
		                  "a regroup keeps the thumbnail state", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, (after->thumbnail_state & DF_THUMBNAIL_STAGING_REQUESTED) != 0,
		                  "a regroup drops a tile claim the rebuild orphaned", __FILE__, __LINE__);
		df_expect_u64_eq(t, 2u, after->shell_retry_count, "a regroup keeps the shell retries", __FILE__, __LINE__);
		if (guess_dims)
		{
			df_expect_u64_eq(t, 640u, after->width, "a regroup keeps the tile's measured width", __FILE__, __LINE__);
			df_expect_u64_eq(t, 480u, after->height, "a regroup keeps the tile's measured height", __FILE__, __LINE__);
		}
	}

	df_test_fixture_destroy(fx);
}

/* ---- The database threads ------------------------------------------------------------------------------------ */

/* What the database thread did, in order: written on that thread alone, and read once df_async_stop has joined it, or
   after batch_done says a batch has ended. */
static struct
{
	char events[32];
	uint32_t count; /* atomic */
	sys_event batch_done;
} db_hooks_seen;

static void db_hooks_note(char event)
{
	const uint32_t n = sys_atomic_load_u32(&db_hooks_seen.count);
	if (n < sizeof db_hooks_seen.events)
	{
		db_hooks_seen.events[n] = event;
		sys_atomic_store_u32(&db_hooks_seen.count, n + 1);
	}
}

static void db_hooks_starting(void)
{
	db_hooks_note('S');
}

static void db_hooks_after_batch(void)
{
	db_hooks_note('B');
	sys_event_set(&db_hooks_seen.batch_done);
}

static void db_hooks_stopping(void)
{
	db_hooks_note('E');
}

static void db_hooks_task(dd_view_u8 payload)
{
	db_hooks_note(payload.len == 1 ? (char)payload.p[0] : '?');
}

static const df_async_database_hooks db_test_hooks = {db_hooks_starting, db_hooks_after_batch, db_hooks_stopping};

static dd_string db_hooks_events(void)
{
	return dd_string_make((const uint8_t*)db_hooks_seen.events, sys_atomic_load_u32(&db_hooks_seen.count));
}

/* The database thread opens its connection before its first task and closes it after its last, as C++'s worker did:
   a task posted before the connection is opened waits for it, a write queued meanwhile is made after each batch, and
   a thread that was never served opens nothing, so has nothing to close. */
static void should_run_database_tasks_only_between_its_hooks(dd_test* t)
{
	memset(&db_hooks_seen, 0, sizeof db_hooks_seen);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT(t, sys_event_init(&db_hooks_seen.batch_done, false, false, &error) == DD_OK))
	{
		return;
	}
	const df_async_mode prev_mode = df_async_mode_now();
	if (!DD_EXPECT(t, df_async_start(&error) == DD_OK))
	{
		sys_event_destroy(&db_hooks_seen.batch_done);
		return;
	}
	df_async_set_mode(DF_ASYNC_THREADS);

	const char first = 'a';
	const char second = 'b';
	const char third = 'c';
	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)df_async_post(DF_QUEUE_DATABASE, db_hooks_task, DF_PAYLOAD(first)),
	                 "a task is taken before the database is served", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)df_async_post(DF_QUEUE_DATABASE, db_hooks_task, DF_PAYLOAD(second)),
	                 "and another", __FILE__, __LINE__);
	sys_sleep_ms(50);
	df_expect_text_eq(t, df_string_empty(), db_hooks_events(), "nothing runs before the database is served", __FILE__,
	                  __LINE__);

	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)df_async_serve_database(DF_QUEUE_DATABASE, &db_test_hooks),
	                 "the database is served", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_EXISTS, (int32_t)df_async_serve_database(DF_QUEUE_DATABASE, &db_test_hooks),
	                 "and only once", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)sys_event_wait(&db_hooks_seen.batch_done, 10000),
	                 "the waiting tasks run", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)df_async_post(DF_QUEUE_DATABASE, db_hooks_task, DF_PAYLOAD(third)),
	                 "a task is taken once served", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)sys_event_wait(&db_hooks_seen.batch_done, 10000),
	                 "and runs in a batch of its own", __FILE__, __LINE__);
	df_async_stop();
	df_expect_text_eq(t, df_cs("SabBcBE"), db_hooks_events(), "opened first, a write after each batch, closed last",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_CANCELLED,
	                 (int32_t)df_async_post(DF_QUEUE_DATABASE, db_hooks_task, DF_PAYLOAD(third)),
	                 "a stopped database takes no task", __FILE__, __LINE__);

	memset(db_hooks_seen.events, 0, sizeof db_hooks_seen.events);
	sys_atomic_store_u32(&db_hooks_seen.count, 0);
	if (DD_EXPECT(t, df_async_start(&error) == DD_OK))
	{
		df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)df_async_post(DF_QUEUE_DATABASE, db_hooks_task, DF_PAYLOAD(first)),
		                 "a task waits for a database that is never served", __FILE__, __LINE__);
		df_async_stop();
		df_expect_text_eq(t, df_string_empty(), db_hooks_events(), "a database never served runs no task and no hook",
		                  __FILE__, __LINE__);
	}

	df_async_set_mode(prev_mode);
	sys_event_destroy(&db_hooks_seen.batch_done);
}

/* ---- Owned posts --------------------------------------------------------------------------------------------- */

/* How many blocks the owned-post test's tasks took, and how many were released because their task would not run. */
static struct
{
	uint32_t ran;      /* atomic */
	uint32_t released; /* atomic */
} owned_seen;

typedef struct owned_test_block
{
	uint64_t id;
} owned_test_block;

static void* owned_block_new(void)
{
	owned_test_block* block = (owned_test_block*)dd_alloc(df_alloc(), sizeof *block);
	if (block != NULL)
	{
		block->id = 1;
	}
	return block;
}

static void owned_block_task(void* block)
{
	(void)sys_atomic_add_u32(&owned_seen.ran, 1);
	dd_free(df_alloc(), block, sizeof(owned_test_block));
}

static void owned_block_release(void* block)
{
	(void)sys_atomic_add_u32(&owned_seen.released, 1);
	dd_free(df_alloc(), block, sizeof(owned_test_block));
}

static void expect_owned_counts(dd_test* t, uint32_t ran, uint32_t released, const char* name, int line)
{
	df_expect_u32_eq(t, ran, sys_atomic_load_u32(&owned_seen.ran), name, __FILE__, line);
	df_expect_u32_eq(t, released, sys_atomic_load_u32(&owned_seen.released), name, __FILE__, line);
}

/* An owned post gives its block to the task, or, when the task will not run, to its release: refused, dropped by a
   test mode, or left waiting for a database that stops before it is served. The allocator's tally catches a block
   freed by neither. */
static void should_release_an_owned_block_whose_task_will_not_run(dd_test* t)
{
	memset(&owned_seen, 0, sizeof owned_seen);
	const df_async_mode prev_mode = df_async_mode_now();
	struct df_database* const prev_db = df_async_test_database();
	df_async_set_test_database(NULL);

	df_async_set_mode(DF_ASYNC_INLINE);
	df_expect_i32_eq(t, (int32_t)DD_OK,
	                 (int32_t)df_async_post_owned(DF_QUEUE_WORK, owned_block_task, owned_block_new(),
	                                              owned_block_release),
	                 "an inline task is taken", __FILE__, __LINE__);
	expect_owned_counts(t, 1, 0, "and takes its block", __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_INVALID_ARGUMENT,
	                 (int32_t)df_async_post_owned(DF_QUEUE_LOAD_RAW, owned_block_task, owned_block_new(),
	                                              owned_block_release),
	                 "a queue that drops what waits takes no owned post", __FILE__, __LINE__);
	expect_owned_counts(t, 1, 1, "its block is released", __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK,
	                 (int32_t)df_async_post_owned(DF_QUEUE_DATABASE, owned_block_task, owned_block_new(),
	                                              owned_block_release),
	                 "a test without a database drops its database tasks", __FILE__, __LINE__);
	expect_owned_counts(t, 1, 2, "releasing their blocks", __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK,
	                 (int32_t)df_ui_post_owned(owned_block_task, owned_block_new(), owned_block_release),
	                 "an inline UI post is taken", __FILE__, __LINE__);
	expect_owned_counts(t, 2, 2, "and takes its block", __LINE__);

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_expect_i32_eq(t, (int32_t)DD_OK,
	                 (int32_t)df_async_post_owned(DF_QUEUE_WORK, owned_block_task, owned_block_new(),
	                                              owned_block_release),
	                 "a deferred task waits", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_OK,
	                 (int32_t)df_ui_post_owned(owned_block_task, owned_block_new(), owned_block_release),
	                 "and so does a deferred UI post", __FILE__, __LINE__);
	df_async_set_mode(DF_ASYNC_INLINE);
	expect_owned_counts(t, 2, 4, "a mode change drops both, releasing their blocks", __LINE__);
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_expect_i32_eq(t, (int32_t)DD_OK,
	                 (int32_t)df_ui_post_owned(owned_block_task, owned_block_new(), owned_block_release),
	                 "a deferred UI post waits", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_async_drain(16), "until the drain", __FILE__, __LINE__);
	expect_owned_counts(t, 3, 4, "which gives it its block", __LINE__);

	df_async_set_mode(DF_ASYNC_THREADS);
	df_expect_i32_eq(t, (int32_t)DD_CANCELLED,
	                 (int32_t)df_async_post_owned(DF_QUEUE_WORK, owned_block_task, owned_block_new(),
	                                              owned_block_release),
	                 "a pool not started takes no task", __FILE__, __LINE__);
	expect_owned_counts(t, 3, 5, "its block is released", __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_NOT_FOUND,
	                 (int32_t)df_ui_post_owned(owned_block_task, owned_block_new(), owned_block_release),
	                 "no window takes a UI post", __FILE__, __LINE__);
	expect_owned_counts(t, 3, 6, "its block is released", __LINE__);

	dd_error error;
	memset(&error, 0, sizeof error);
	df_async_set_mode(prev_mode);
	if (DD_EXPECT(t, df_async_start(&error) == DD_OK))
	{
		df_async_set_mode(DF_ASYNC_THREADS);
		df_expect_i32_eq(t, (int32_t)DD_OK,
		                 (int32_t)df_async_post_owned(DF_QUEUE_DATABASE, owned_block_task, owned_block_new(),
		                                              owned_block_release),
		                 "a task waits for a database that is never served", __FILE__, __LINE__);
		df_async_stop();
		expect_owned_counts(t, 3, 7, "stopping releases its block", __LINE__);
	}

	df_async_set_mode(prev_mode);
	df_async_set_test_database(prev_db);
}

typedef struct pool_discard_test
{
	sys_event entered;
	sys_event resume;
	dd_status wait_status;
	dd_status post_while_stopping;
	uint32_t ran;
	uint32_t discarded;
} pool_discard_test;

static pool_discard_test* pool_discard_context(dd_view_u8 payload)
{
	pool_discard_test* ctx;
	memcpy(&ctx, payload.p, sizeof ctx);
	return ctx;
}

static void hold_pool_strand(dd_view_u8 payload)
{
	pool_discard_test* ctx = pool_discard_context(payload);
	sys_event_set(&ctx->entered);
	ctx->wait_status = sys_event_wait(&ctx->resume, 10000);
}

static void run_pool_payload(dd_view_u8 payload)
{
	++pool_discard_context(payload)->ran;
}

static void discard_pool_payload(void* unused, dd_view_u8 payload)
{
	(void)unused;
	pool_discard_test* ctx = pool_discard_context(payload);
	++ctx->discarded;
	ctx->post_while_stopping = df_async_post(DF_QUEUE_WORK, run_pool_payload, payload);
	sys_event_set(&ctx->resume);
}

static void should_discard_pending_work_when_the_pool_stops(dd_test* t)
{
	pool_discard_test test = {0};
	pool_discard_test* const ctx = &test;
	dd_error error = {0};
	if (!DD_EXPECT_OK(t, sys_event_init(&test.entered, false, false, &error)))
	{
		return;
	}
	if (!DD_EXPECT_OK(t, sys_event_init(&test.resume, false, false, &error)))
	{
		sys_event_destroy(&test.entered);
		return;
	}

	memset(&owned_seen, 0, sizeof owned_seen);
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_THREADS);
	if (DD_EXPECT_OK(t, df_async_start(&error)))
	{
		if (DD_EXPECT_OK(t, df_async_post(DF_QUEUE_WORK, hold_pool_strand, DF_PAYLOAD(ctx))) &&
		    DD_EXPECT_OK(t, sys_event_wait(&test.entered, 10000)))
		{
			DD_EXPECT_OK(t, df_async_post_with_discard(DF_QUEUE_WORK, run_pool_payload, DF_PAYLOAD(ctx),
			                                           discard_pool_payload));
			DD_EXPECT_OK(t,
			             df_async_post_owned(DF_QUEUE_WORK, owned_block_task, owned_block_new(), owned_block_release));
			df_async_stop_pool();
			DD_EXPECT_OK(t, test.wait_status);
			DD_EXPECT(t, test.post_while_stopping == DD_CANCELLED);
			DD_EXPECT(t, df_async_post_with_discard(DF_QUEUE_WORK, run_pool_payload, DF_PAYLOAD(ctx),
			                                        discard_pool_payload) == DD_CANCELLED);
			df_expect_u32_eq(t, 0, test.ran, "the waiting payload never ran", __FILE__, __LINE__);
			df_expect_u32_eq(t, 1, test.discarded, "only the accepted payload was discarded", __FILE__, __LINE__);
			expect_owned_counts(t, 0, 1, "the accepted block was released once", __LINE__);
		}
		else
		{
			sys_event_set(&test.resume);
		}
		df_async_stop();
	}
	df_async_set_mode(prev_mode);
	sys_event_destroy(&test.resume);
	sys_event_destroy(&test.entered);
}

static void hold_until_web_cancel(dd_view_u8 payload)
{
	pool_discard_test* ctx = pool_discard_context(payload);
	sys_event_set(&ctx->entered);
	for (int32_t i = 0; i < 1000 && !sys_cancel_requested(df_async_web_cancel()); ++i)
	{
		(void)sys_event_wait(&ctx->resume, 10);
	}
	ctx->ran = sys_cancel_requested(df_async_web_cancel()) ? 1 : 0;
}

/* A request the server never answers would otherwise hold the close until it timed out. */
static void should_cancel_web_requests_when_the_pool_stops(dd_test* t)
{
	pool_discard_test test = {0};
	pool_discard_test* const ctx = &test;
	dd_error error = {0};
	if (!DD_EXPECT_OK(t, sys_event_init(&test.entered, false, false, &error)))
	{
		return;
	}
	if (!DD_EXPECT_OK(t, sys_event_init(&test.resume, false, false, &error)))
	{
		sys_event_destroy(&test.entered);
		return;
	}

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_THREADS);
	if (DD_EXPECT_OK(t, df_async_start(&error)))
	{
		DD_EXPECT(t, !sys_cancel_requested(df_async_web_cancel()));
		if (DD_EXPECT_OK(t, df_async_post(DF_QUEUE_CRASH_REPORTS, hold_until_web_cancel, DF_PAYLOAD(ctx))))
		{
			DD_EXPECT_OK(t, sys_event_wait(&test.entered, 10000));
		}
		df_async_stop();
		df_expect_u32_eq(t, 1, test.ran, "the task saw its request cancelled", __FILE__, __LINE__);
		DD_EXPECT(t, !sys_cancel_requested(df_async_web_cancel()));
	}
	df_async_set_mode(prev_mode);
	sys_event_destroy(&test.resume);
	sys_event_destroy(&test.entered);
}

/* ---- Releases handed to the UI thread ------------------------------------------------------------------------ */

/* The test's thread plays the UI thread's part. */
static struct
{
	uint64_t ui_thread;
	uint32_t refuse_wake; /* atomic */
	uint32_t wakes;       /* atomic */
	uint32_t on_ui;       /* atomic: release functions run on the UI thread */
	uint32_t off_ui;      /* atomic: and elsewhere */
} ui_release_seen;

static bool ui_release_must_defer(void)
{
	return sys_thread_id() != ui_release_seen.ui_thread;
}

static bool ui_release_wake(void)
{
	(void)sys_atomic_add_u32(&ui_release_seen.wakes, 1);
	return sys_atomic_load_u32(&ui_release_seen.refuse_wake) == 0u;
}

static const df_shared_ui_release_hooks ui_release_test_hooks = {ui_release_must_defer, ui_release_wake};

static void ui_release_note_thread(df_shared* s)
{
	(void)s;
	(void)sys_atomic_add_u32(sys_thread_id() == ui_release_seen.ui_thread ? &ui_release_seen.on_ui
	                                                                      : &ui_release_seen.off_ui,
	                         1);
}

/* Releases a null-ended list of blocks on a thread that is not the UI thread. */
static void release_blocks_on_worker(void* ctx)
{
	const df_shared* const* blocks = (const df_shared* const*)ctx;
	for (size_t i = 0; blocks[i] != NULL; ++i)
	{
		df_shared_release(blocks[i]);
	}
}

static bool release_off_ui(dd_test* t, const df_shared* const* blocks)
{
	sys_thread thread;
	memset(&thread, 0, sizeof thread);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT(t, sys_thread_start(&thread, release_blocks_on_worker, (void*)(uintptr_t)blocks, &error) == DD_OK))
	{
		return false;
	}
	sys_thread_join(&thread);
	return true;
}

static void expect_ui_release_counts(dd_test* t, uint32_t wakes, uint32_t on_ui, uint32_t off_ui, const char* name,
                                     int line)
{
	df_expect_u32_eq(t, wakes, sys_atomic_load_u32(&ui_release_seen.wakes), name, __FILE__, line);
	df_expect_u32_eq(t, on_ui, sys_atomic_load_u32(&ui_release_seen.on_ui), name, __FILE__, line);
	df_expect_u32_eq(t, off_ui, sys_atomic_load_u32(&ui_release_seen.off_ui), name, __FILE__, line);
}

/* A texture or display state's release function removes textures, which only the UI thread may: the last release made
   elsewhere waits for the UI thread's drain, and one wake asks for it however many wait. Other kinds, and releases on
   the UI thread, run where they are made. */
static void should_hand_a_texture_state_release_to_the_ui_thread(dd_test* t)
{
	memset(&ui_release_seen, 0, sizeof ui_release_seen);
	ui_release_seen.ui_thread = sys_thread_id();
	df_shared_set_ui_release_hooks(&ui_release_test_hooks);

	const df_shared* first[4] = {
		df_shared_alloc(sizeof(df_shared), DF_SHARED_TEXTURE_STATE, ui_release_note_thread),
		df_shared_alloc(sizeof(df_shared), DF_SHARED_DISPLAY_STATE, ui_release_note_thread),
		df_shared_alloc(sizeof(df_shared), DF_SHARED_BYTES, ui_release_note_thread),
		NULL,
	};
	if (DD_EXPECT(t, first[0] != NULL && first[1] != NULL && first[2] != NULL) && release_off_ui(t, first))
	{
		expect_ui_release_counts(t, 1, 0, 1, "a worker's texture and display states wait, woken once", __LINE__);
		df_expect_size_eq(t, 2, df_shared_release_deferred(), "until the UI thread's drain", __FILE__, __LINE__);
		expect_ui_release_counts(t, 1, 2, 1, "which runs their release functions", __LINE__);
		df_expect_size_eq(t, 0, df_shared_release_deferred(), "once", __FILE__, __LINE__);
	}
	else
	{
		for (size_t i = 0; i < 3; ++i)
		{
			df_shared_release(first[i]);
		}
	}

	df_shared_release(df_shared_alloc(sizeof(df_shared), DF_SHARED_TEXTURE_STATE, ui_release_note_thread));
	expect_ui_release_counts(t, 1, 3, 1, "the UI thread's own release runs at once", __LINE__);

	sys_atomic_store_u32(&ui_release_seen.refuse_wake, 1);
	const df_shared* refused[2] = {df_shared_alloc(sizeof(df_shared), DF_SHARED_TEXTURE_STATE, ui_release_note_thread),
	                               NULL};
	const df_shared* asked_again[2] = {df_shared_alloc(sizeof(df_shared), DF_SHARED_TEXTURE_STATE,
	                                                   ui_release_note_thread),
	                                   NULL};
	if (DD_EXPECT(t, refused[0] != NULL && asked_again[0] != NULL) && release_off_ui(t, refused) &&
	    release_off_ui(t, asked_again))
	{
		expect_ui_release_counts(t, 3, 3, 1, "a refused wake is asked again by the next release", __LINE__);
		df_expect_size_eq(t, 2, df_shared_release_deferred(), "and both wait for the drain", __FILE__, __LINE__);
		expect_ui_release_counts(t, 3, 5, 1, "on the UI thread", __LINE__);
	}
	else
	{
		df_shared_release(refused[0]);
		df_shared_release(asked_again[0]);
	}

	df_shared_set_ui_release_hooks(NULL);
	(void)df_shared_release_deferred();
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case app_test_cases[] = {
	{"Should drop damaged recent entries", should_drop_damaged_recent_entries},
	{"Should store an order an older build can read", should_store_an_order_an_older_build_can_read},
	{"Should Rename with substitutions", should_rename_with_substitutions},
	{"Should rename name token without extension", should_rename_name_token_without_extension},
	{"Should reject duplicate rename targets", should_reject_duplicate_rename_targets},
	{"Should reject unusable rename targets", should_reject_unusable_rename_targets},
	{"Should group Rename sidecar collisions", should_group_rename_sidecar_collisions},
	{"Should rename subtitles with their language", should_rename_subtitles_with_their_language},
	{"Should rename a shared sidecar with the RAW that reads it",
     should_rename_a_shared_sidecar_with_the_raw_that_reads_it},
	{"Should plan the default rename template", should_plan_the_default_rename_template},
	{"Should rename a set onto names it is vacating", should_rename_a_set_onto_names_it_is_vacating},
	{"Should cascade skipped rename rows", should_cascade_skipped_rename_rows},
	{"Should record rename identity", should_record_rename_identity},
	{"Should format rename", should_format_rename},
	{"Should rename episodes with padded numbers", should_rename_episodes_with_padded_numbers},
	{"Should plan unique convert outputs", should_plan_unique_convert_outputs},
	{"Should limit only converted images over the limit", should_limit_only_converted_images_over_the_limit},
	{"Should not plan a convert output over a source", should_not_plan_a_convert_output_over_a_source},
	{"Should keep a convert source through a folder alias", should_keep_a_convert_source_through_a_folder_alias},
	{"Should plan no convert output without a folder", should_plan_no_convert_output_without_a_folder},
	{"Should prepare shared copies under their own names", should_prepare_shared_copies_under_their_own_names},
	{"Should adjust item dates from snapshot", should_adjust_item_dates_from_snapshot},
	{"Should detect duplicate import destinations", should_detect_duplicate_import_destinations},
	{"Should revalidate import rows", should_revalidate_import_rows},
	{"Should revalidate import sidecars", should_revalidate_import_sidecars},
	{"Should import a shared sidecar once", should_import_a_shared_sidecar_once},
	{"Should take face marks with a picture an import moves", should_take_face_marks_with_a_picture_an_import_moves},
	// Release review: shared companions follow every resolved destination and every unfinished source.
	{"Should preserve shared Import sidecars after Auto-rename",
     should_preserve_shared_import_sidecars_after_auto_rename},
	{"Should keep shared Import sidecars for unfinished sources",
     should_keep_shared_import_sidecars_for_unfinished_sources},
	{"Should keep import bookkeeping when a folder fails", should_keep_import_bookkeeping_when_a_folder_fails},
	{"Should set imported file created to when it was taken", should_set_imported_file_created_to_when_it_was_taken},
	{"Should revalidate replaced import destinations", should_revalidate_replaced_import_destinations},
	{"Should restore replaced Import sidecars when primary write fails",
     should_restore_replaced_import_sidecars_when_primary_write_fails},
	{"Should delete free Import sidecar copy when primary write fails",
     should_delete_free_import_sidecar_copy_when_primary_write_fails},
	{"Should keep Import success when rollback cleanup fails", should_delete_readonly_import_sidecar_rollback_copy},
	{"Should restore Import destination sidecar after partial overwrite failure",
     should_restore_destination_sidecar_after_partial_overwrite_failure},
	{"Should prepare Import from the selection snapshot", should_prepare_import_from_the_selection_snapshot},
	{"Should offer every removable drive with media for Import",
     should_offer_every_removable_drive_with_media_for_import},
	{"Should stage a device's files to Import", should_stage_a_devices_files_to_import},
	{"Should name a device file too deep to stage", should_name_a_device_file_too_deep_to_stage},
	{"Should clear only abandoned device staging", should_clear_only_abandoned_device_staging},
	// Discussion #199 - an import a schedule runs.
	{"Should import a folder without the window only once", should_import_a_folder_without_the_window_only_once},
	{"Should import without the window as Import is set", should_import_without_the_window_as_import_is_set},
	{"Should stop an import without the window where Import would ask",
     should_stop_an_import_without_the_window_where_import_would_ask},
	{"Should fail an import without the window it cannot make",
     should_fail_an_import_without_the_window_it_cannot_make},
	// Review of #199 - Block Run stopped every scheduled run after the first, and a folder that could not be listed
	// was taken for an empty one.
	{"Should run a scheduled import without the window under Block run",
     should_run_a_scheduled_import_without_the_window_under_block_run},
	{"Should let Block run import past what was imported before",
     should_let_block_run_import_past_what_was_imported_before},
	{"Should skip what is not media when importing", should_skip_what_is_not_media_when_importing},
	{"Should say where an import goes and what the collection has",
     should_say_where_an_import_goes_and_what_the_collection_has},
	{"Should open the import destination when the run completes",
     should_open_the_import_destination_when_the_run_completes},
	{"Should stop analyzing when the analysis is dropped", should_stop_analyzing_when_the_analysis_is_dropped},
	{"Should fail an import without the window over a folder it cannot list",
     should_fail_an_import_without_the_window_over_a_folder_it_cannot_list},
	{"Should reject missing sync folder", should_reject_missing_sync_folder},
	{"Should reject overlapping sync folders", should_reject_overlapping_sync_folders},
	{"Should reject ambiguous sync roots", should_reject_ambiguous_sync_roots},
	{"Should ignore unclaimed remote sync files", should_ignore_unclaimed_remote_files},
	{"Should select sync actions", should_select_sync_actions},
	{"Should preserve a sidecar edited during import rollback", should_preserve_edited_import_sidecar},
	{"Should record a completed import move after sidecar cleanup fails", should_keep_completed_import_move},
	{"Should show the latest running work on the taskbar", should_show_the_latest_running_work_on_the_taskbar},
	{"Should revalidate sync rows", should_revalidate_sync_rows},
	{"Should revalidate sync deletes", should_revalidate_sync_deletes},
	{"Should apply Sync full-path exclusions to remote counterparts",
     should_apply_sync_full_path_exclusions_to_remote_counterparts},
	{"Should resolve Sync exclusions across multiple roots", should_resolve_sync_exclusions_across_multiple_roots},
	// Issue #235 - Sync's collection side leaves out what the collection does.
	{"Should sync a collection folder without its subfolders", should_sync_a_collection_folder_without_its_subfolders},
	{"Should offer every matching external tool", should_offer_every_matching_tool},
	// APP-006 - configured external tools declare a singular {item-path} target.
	{"Should offer configured tools only for one selected file",
     should_offer_configured_tools_only_for_one_selected_file},
	// Issue #175 - sidebar history chart span
	{"Should record history beyond ten years", should_record_history_beyond_ten_years},
	// Issue #175 - the chart and the search it runs must agree about which month an item is in
	{"Should answer a timeline month with its own items", should_answer_a_timeline_month_with_its_own_items},
	{"Should calculate history span from start year", should_calculate_history_span_from_start_year},
	{"Should choose a history range that survives wrong dates",
     should_choose_a_history_range_that_survives_wrong_dates},
	{"Should persist media filter", should_persist_media_filter},
	// Issue #228 - the tag view's action field
	{"Should round trip tag actions", should_round_trip_tag_actions},
	// Issue #229 - detail display per media type
	{"Should persist detail display per media type", should_persist_detail_display_per_media_type},
	// Issue #135 - rating/labeling via NumPad
	{"Should map numpad digits to rating keys", should_map_numpad_digits_to_rating_keys},
	// Issue #227 - removed default sidebar tags reappear after restart
	{"Should only seed favorite tags on first run", should_only_seed_favorite_tags_on_first_run},
	{"Should start safe only after repeated failures", should_start_safe_only_after_repeated_failures},
	{"Should encode commands with the save settings", should_encode_commands_with_the_save_settings},
	{"Should not count concurrent starts", should_not_count_concurrent_starts},
	{"Should hand the renderer its YUV latch", should_hand_the_renderer_its_yuv_latch},
	{"Should stop the thumbnail size at either end unless cycling",
     should_stop_the_thumbnail_size_at_either_end_unless_cycling},
	{"Should group a day as Today or Yesterday against the local day",
     should_group_a_day_as_today_or_yesterday_against_the_local_day},
	{"Should restore history selection", should_restore_history_selection},
	{"Should commit history navigation only after open is accepted",
     should_commit_history_navigation_only_after_open_is_accepted},
	{"Should step back into the view a search was opened from",
     should_step_back_into_the_view_a_search_was_opened_from},
	{"Should open an area found later without asking the view to give way",
     should_open_an_area_found_later_without_asking_the_view_to_give_way},
	// Issue #267 - an external file open reuses normal navigation without hiding its target.
	{"Should reveal an external file without bypassing navigation guards",
     should_reveal_an_external_file_without_bypassing_navigation_guards},
	// Selection and command enablement
	{"Should select correctly", should_select_items},
	{"Should toggle rating", should_toggle_rating},
	{"Should retain republished folder in listing", should_retain_republished_folder_in_listing},
	{"Should keep runtime state across regroup", should_keep_runtime_state_across_regroup},
	// Code review - database tasks ran before the connection was opened, and the writes they queued were never made.
	{"Should run database tasks only between its hooks", should_run_database_tasks_only_between_its_hooks},
	// Code review - a heap block posted to a task that never ran leaked, or was freed twice by poster and task.
	{"Should release an owned block whose task will not run", should_release_an_owned_block_whose_task_will_not_run},
	{"Should discard pending work when the pool stops", should_discard_pending_work_when_the_pool_stops},
	{"Should cancel web requests when the pool stops", should_cancel_web_requests_when_the_pool_stops},
	{"Should hand a texture state release to the UI thread", should_hand_a_texture_state_release_to_the_ui_thread},
};

const dd_test_suite df_test_app_suite = {
	"app",
	app_test_cases,
	sizeof app_test_cases / sizeof app_test_cases[0],
};
