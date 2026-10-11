// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Utility functions for file operations including import, sync, and batch
// processing. Handles file renaming, metadata updates, folder synchronization, and the copies
// prepared for sharing.

#include "app_util.h"

#include "app_text.h"
#include "app_version.h"
#include "crypto.h"
#include "model.h"
#include "model_dates.h"
#include "model_index.h"
#include "model_index_duplicates.h"
#include "model_property.h"
#include "platform_media_shell.h"
#include "util_zip.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"

#include <stdio.h>
#include <string.h>

/* ---- Test hooks ---------------------------------------------------------------------------------------------- */

static bool (*g_import_sidecar_override)(void* ctx, dd_string path, df_file_op_result* out_res);
static void* g_import_sidecar_override_ctx;
static void (*g_before_import_rollback_cleanup)(void* ctx, dd_string path);
static void* g_before_import_rollback_cleanup_ctx;

void df_test_import_sidecar_write_override(bool (*fn)(void* ctx, dd_string path, df_file_op_result* out_res), void* ctx)
{
	g_import_sidecar_override = fn;
	g_import_sidecar_override_ctx = ctx;
}

void df_test_before_import_rollback_cleanup(void (*fn)(void* ctx, dd_string path), void* ctx)
{
	g_before_import_rollback_cleanup = fn;
	g_before_import_rollback_cleanup_ctx = ctx;
}

/* ---- Internal path & string helpers -------------------------------------------------------------------------- */

static inline uint64_t item_import_key(const df_item_import* r)
{
	return df_item_import_hash(r);
}

static dd_string path_combine(dd_string folder, dd_string name, dd_slice_u8 out)
{
	if (folder.len == 0)
	{
		return df_text_copy(out, name);
	}
	if (name.len == 0)
	{
		return df_text_copy(out, folder);
	}
	const bool has_sep = folder.p[folder.len - 1] == '\\' || folder.p[folder.len - 1] == '/';
	const int n = has_sep ? snprintf((char*)out.p, out.len, "%.*s%.*s", (int)folder.len, (const char*)folder.p,
	                                 (int)name.len, (const char*)name.p)
	                      : snprintf((char*)out.p, out.len, "%.*s%c%.*s", (int)folder.len, (const char*)folder.p,
	                                 (char)df_path_separator(), (int)name.len, (const char*)name.p);
	if (n <= 0 || (size_t)n >= out.len)
	{
		if (out.len > 0)
		{
			out.p[0] = '\0';
		}
		return (dd_string){NULL, 0};
	}
	return (dd_string){out.p, (size_t)n};
}

static dd_string path_combine_intern(dd_string folder, dd_string name)
{
	char buf[DF_PATH_CAP];
	return df_intern(path_combine(folder, name, dd_slice_of(buf, sizeof buf)));
}

static dd_string path_stem(dd_string path)
{
	const dd_string name = sys_path_file_name(path);
	const dd_string ext = sys_path_extension(path);
	if (ext.len > 0 && name.len >= ext.len)
	{
		return (dd_string){name.p, name.len - ext.len};
	}
	return name;
}

static dd_string path_make_file(dd_string folder, dd_string stem, dd_string ext, dd_slice_u8 out)
{
	char name_buf[DF_NAME_CAP];
	const bool ext_has_dot = ext.len > 0 && ext.p[0] == '.';
	const int n = snprintf(name_buf, sizeof name_buf, ext.len == 0 ? "%.*s" : (ext_has_dot ? "%.*s%.*s" : "%.*s.%.*s"),
	                       (int)stem.len, (const char*)stem.p, (int)ext.len, (const char*)ext.p);
	if (n <= 0 || (size_t)n >= sizeof name_buf)
	{
		return (dd_string){NULL, 0};
	}
	return path_combine(folder, (dd_string){(const uint8_t*)name_buf, (size_t)n}, out);
}

static dd_string path_parent_folder(dd_string folder)
{
	while (folder.len > 1 && (folder.p[folder.len - 1] == '\\' || folder.p[folder.len - 1] == '/'))
	{
		folder.len -= 1;
	}
	return sys_path_folder(folder);
}

static bool is_valid_file_name_local(dd_string name)
{
	if (name.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < name.len; i++)
	{
		const uint8_t c = name.p[i];
		if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' ||
		    c == '*')
		{
			return false;
		}
	}
	const uint8_t last = name.p[name.len - 1];
	if (last == '.' || last == ' ')
	{
		return false;
	}
	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		size_t stem_len = name.len;
		for (size_t i = 0; i < name.len; i++)
		{
			if (name.p[i] == '.')
			{
				stem_len = i;
				break;
			}
		}
		const dd_string stem = dd_string_make(name.p, stem_len);
		if (df_text_ieq(stem, df_cs("CON")) || df_text_ieq(stem, df_cs("PRN")) || df_text_ieq(stem, df_cs("AUX")) ||
		    df_text_ieq(stem, df_cs("NUL")) ||
		    (stem.len == 4 &&
		     (df_text_ieq(dd_string_make(stem.p, 3), df_cs("COM")) ||
		      df_text_ieq(dd_string_make(stem.p, 3), df_cs("LPT"))) &&
		     stem.p[3] >= '1' && stem.p[3] <= '9'))
		{
			return false;
		}
	}
	return true;
}

static uint64_t path_hash_nocase(dd_string path)
{
	return df_hash_string_nocase(path);
}

static bool unique_paths_contains(const df_hash* h, dd_string path)
{
	return df_hash_get(h, path_hash_nocase(path), NULL);
}

static void unique_paths_add(df_hash* h, dd_string path)
{
	(void)df_hash_put(h, path_hash_nocase(path), 1);
}

static void unique_strings_push(df_array* arr, df_hash* seen, dd_string s)
{
	const uint64_t k = df_hash_string_nocase(s);
	if (!df_hash_get(seen, k, NULL))
	{
		(void)df_hash_put(seen, k, 1);
		dd_string* slot = (dd_string*)df_array_push(arr);
		if (slot != NULL)
		{
			*slot = df_intern(s);
		}
	}
}

static int32_t compare_path_key(dd_string a, dd_string b)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_string ka = {NULL, 0};
	dd_string kb = {NULL, 0};
	if (sys_path_key(a, &scratch, &ka) != DD_OK)
	{
		ka = a;
	}
	if (sys_path_key(b, &scratch, &kb) != DD_OK)
	{
		kb = b;
	}
	const int32_t cmp = txt_icmp(ka, kb);
	dd_arena_free(&scratch);
	return cmp;
}

static bool path_contains_local(dd_string parent, dd_string child)
{
	if (parent.len == 0 || child.len == 0)
	{
		return false;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	bool contains = false;
	(void)sys_path_contains(parent, child, &scratch, &contains);
	dd_arena_free(&scratch);
	return contains;
}

static dd_status move_or_copy_file(dd_string source_path, dd_string dest_path, bool is_move, bool fail_if_exists,
                                   dd_error* error)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 65536);
	sys_transfer_options opts;
	memset(&opts, 0, sizeof opts);
	opts.fail_if_exists = fail_if_exists;
	sys_transfer_result res = {0};

	const dd_status st = is_move ? sys_move_item(source_path, dest_path, &opts, &scratch, &res, error)
	                             : sys_copy_file(source_path, dest_path, &opts, &scratch, &res, error);
	dd_arena_free(&scratch);
	return st;
}

static dd_status delete_temp_file_local(dd_string path)
{
	if (path.len == 0)
	{
		return DD_OK;
	}
	sys_file_info info;
	if (sys_path_info(path, &info, NULL) != DD_OK)
	{
		return DD_OK;
	}
	if ((info.attributes & SYS_ATTR_READ_ONLY) != 0)
	{
		(void)sys_path_set_attributes(path, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, NULL);
	}
	dd_error err = {0};
	const dd_status st = sys_path_delete(path, &err);
	if (st != DD_OK)
	{
		char msg[DF_MESSAGE_CAP];
		const int n = snprintf(msg, sizeof msg, "could not delete temporary file %.*s; %s", (int)path.len,
		                       (const char*)path.p, err.text);
		if (n > 0)
		{
			df_log(df_cs("delete_temp_file"), (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}
	return st;
}

static df_item_status status_to_item_status(dd_status st)
{
	if (st == DD_OK)
	{
		return DF_ITEM_SUCCESS;
	}
	if (st == DD_CANCELLED)
	{
		return DF_ITEM_CANCEL;
	}
	return DF_ITEM_FAIL;
}

/* ---- df_describe_edits --------------------------------------------------------------------------------------- */

dd_string df_describe_edits(const df_metadata_edits* edits, dd_string title, dd_slice_u8 out)
{
	if (edits == NULL)
	{
		return df_text_copy(out, title);
	}

	char val_buf[DF_LINE_CAP];

	if (edits->remove_rating)
	{
		const dd_string rating_str = df_format_rating(0, dd_slice_of(val_buf, sizeof val_buf));
		const dd_string prop_name = df_tt(DF_T_PROP_NAME_RATING);
		const int n = snprintf((char*)out.p, out.len, "%.*s: %.*s", (int)prop_name.len, (const char*)prop_name.p,
		                       (int)rating_str.len, (const char*)rating_str.p);
		if (n > 0 && (size_t)n < out.len)
		{
			return (dd_string){out.p, (size_t)n};
		}
	}

	if (edits->has_rating)
	{
		const dd_string rating_str = df_format_rating(edits->rating, dd_slice_of(val_buf, sizeof val_buf));
		const dd_string prop_name = df_tt(DF_T_PROP_NAME_RATING);
		const int n = snprintf((char*)out.p, out.len, "%.*s: %.*s", (int)prop_name.len, (const char*)prop_name.p,
		                       (int)rating_str.len, (const char*)rating_str.p);
		if (n > 0 && (size_t)n < out.len)
		{
			return (dd_string){out.p, (size_t)n};
		}
	}

	if (edits->has_label)
	{
		const dd_string label_str = df_format_label(dd_string_cstr(edits->label));
		const dd_string prop_name = df_tt(DF_T_PROP_NAME_LABEL);
		const int n = snprintf((char*)out.p, out.len, "%.*s: %.*s", (int)prop_name.len, (const char*)prop_name.p,
		                       (int)label_str.len, (const char*)label_str.p);
		if (n > 0 && (size_t)n < out.len)
		{
			return (dd_string){out.p, (size_t)n};
		}
	}

	if (edits->add_tags.tags.count > 0 || edits->remove_tags.tags.count > 0)
	{
		char tags_buf[DF_LINE_CAP];
		txt_str_out tout = txt_str_out_make(dd_slice_of(tags_buf, sizeof tags_buf));

		for (size_t i = 0; i < edits->add_tags.tags.count; i++)
		{
			const dd_string* t = (const dd_string*)df_array_at(&edits->add_tags.tags, i);
			if (tout.len > 0)
			{
				txt_str_out_add(&tout, df_cs(" "));
			}
			txt_str_out_add(&tout, df_cs("+"));
			txt_str_out_add(&tout, *t);
		}
		for (size_t i = 0; i < edits->remove_tags.tags.count; i++)
		{
			const dd_string* t = (const dd_string*)df_array_at(&edits->remove_tags.tags, i);
			if (tout.len > 0)
			{
				txt_str_out_add(&tout, df_cs(" "));
			}
			txt_str_out_add(&tout, df_cs("-"));
			txt_str_out_add(&tout, *t);
		}

		const dd_string tags = txt_str_out_text(&tout);
		const dd_string prop_name = df_tt(DF_T_PROP_NAME_TAG);
		const int n = snprintf((char*)out.p, out.len, "%.*s: %.*s", (int)prop_name.len, (const char*)prop_name.p,
		                       (int)tags.len, (const char*)tags.p);
		if (n > 0 && (size_t)n < out.len)
		{
			return (dd_string){out.p, (size_t)n};
		}
	}

	return df_text_copy(out, title);
}

/* ---- Rename planning ----------------------------------------------------------------------------------------- */

static dd_string rename_destination(const df_rename_source* item, dd_string name, dd_slice_u8 out)
{
	const dd_string folder = sys_path_folder(item->source);
	if (item->is_folder)
	{
		return path_combine(path_parent_folder(folder), name, out);
	}
	const dd_string ext = sys_path_extension(item->source);
	return path_make_file(folder, name, ext, out);
}

bool df_rename_path_exists(dd_string path, bool is_folder)
{
	sys_file_info info;
	if (sys_path_info(path, &info, NULL) != DD_OK)
	{
		return false;
	}
	return is_folder ? (info.kind == SYS_KIND_DIRECTORY) : (info.kind == SYS_KIND_FILE);
}

dd_string df_rename_path_key(dd_string path, bool is_folder, dd_arena* arena)
{
	(void)is_folder;
	dd_string key = {NULL, 0};
	if (sys_path_key(path, arena, &key) == DD_OK)
	{
		return key;
	}
	return path;
}

dd_status df_snapshot_rename_sources(const df_item_set* items, df_array* out_sources)
{
	const size_t n = df_item_set_count(items);
	const dd_status st = df_array_reserve(out_sources, n);
	if (st != DD_OK)
	{
		return st;
	}

	char path_buf[DF_PATH_CAP];
	char sc_buf[DF_PATH_CAP];

	for (size_t i = 0; i < n; i++)
	{
		const df_item* item = df_item_set_at(items, i);
		df_rename_source* src = (df_rename_source*)df_array_push(out_sources);
		if (src == NULL)
		{
			return DD_NO_MEMORY;
		}
		df_array_init(&src->sidecars, sizeof(dd_string));

		const dd_string full_path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
		src->source = df_intern(full_path);
		src->is_folder = df_item_is_folder(item);
		src->original_name = df_intern(src->is_folder ? item->name : path_stem(full_path));
		src->media_created = item->media_created;

		const df_item_metadata* md = df_item_metadata_of(item);
		if (md != NULL)
		{
			src->has_metadata = true;
			src->metadata = *md;
		}
		else
		{
			src->has_metadata = false;
			src->metadata = df_item_metadata_empty();
		}

		if (!src->is_folder && md != NULL && df_interned_text(md->sidecars).len > 0)
		{
			const dd_string folder = sys_path_folder(full_path);
			const size_t sc_count = txt_str_split_count(df_interned_text(md->sidecars), true, NULL);
			if (sc_count > 0)
			{
				dd_arena scratch;
				dd_arena_init_growable(&scratch, df_alloc(), 1024);
				dd_string* parts = (dd_string*)dd_arena_alloc(&scratch, sc_count * sizeof(dd_string),
				                                              _Alignof(dd_string));
				size_t actual = 0;
				if (parts != NULL && txt_str_split(df_interned_text(md->sidecars), true, NULL,
				                                   (dd_slice_string){parts, sc_count}, &actual) == DD_OK)
				{
					for (size_t s = 0; s < actual; s++)
					{
						const dd_string sc_path = path_combine(folder, parts[s], dd_slice_of(sc_buf, sizeof sc_buf));
						dd_string* slot = (dd_string*)df_array_push(&src->sidecars);
						if (slot != NULL)
						{
							*slot = df_intern(sc_path);
						}
					}
				}
				dd_arena_free(&scratch);
			}
		}
	}

	return DD_OK;
}

void df_rename_sources_free(df_array* sources)
{
	for (size_t i = 0; i < sources->count; i++)
	{
		df_rename_source* s = (df_rename_source*)df_array_at(sources, i);
		df_array_free(&s->sidecars);
	}
	df_array_free(sources);
}

static bool row_reads_sidecar(const df_rename_source* src)
{
	df_file_type_ref ft = df_files_file_type_from_name(src->source);
	return ft != NULL && !df_file_type_has_trait(ft, DF_FILE_TRAIT_EMBEDDED_XMP);
}

static void assign_shared_rename_sidecars(df_array* items)
{
	df_hash owner;
	df_hash_init(&owner);

	for (size_t row = 0; row < items->count; row++)
	{
		const df_rename_source* src = (const df_rename_source*)df_array_at(items, row);
		for (size_t s = 0; s < src->sidecars.count; s++)
		{
			const dd_string sc = *(const dd_string*)df_array_at(&src->sidecars, s);
			const uint64_t k = path_hash_nocase(sc);
			uint64_t existing_row = 0;
			if (!df_hash_get(&owner, k, &existing_row))
			{
				(void)df_hash_put(&owner, k, (uint64_t)row);
			}
			else if ((size_t)existing_row != row)
			{
				const df_rename_source* prev = (const df_rename_source*)df_array_at(items, (size_t)existing_row);
				if (!row_reads_sidecar(prev) && row_reads_sidecar(src))
				{
					(void)df_hash_put(&owner, k, (uint64_t)row);
				}
			}
		}
	}

	for (size_t row = 0; row < items->count; row++)
	{
		df_rename_source* src = (df_rename_source*)df_array_at(items, row);
		size_t kept = 0;
		for (size_t s = 0; s < src->sidecars.count; s++)
		{
			const dd_string sc = *(const dd_string*)df_array_at(&src->sidecars, s);
			uint64_t owner_row = 0;
			if (df_hash_get(&owner, path_hash_nocase(sc), &owner_row) && (size_t)owner_row == row)
			{
				if (kept != s)
				{
					*(dd_string*)df_array_at(&src->sidecars, kept) = sc;
				}
				kept += 1;
			}
		}
		src->sidecars.count = kept;
	}

	df_hash_free(&owner);
}

static void assign_rename_sidecars(df_rename_item* rename, const df_rename_source* src, dd_string primary)
{
	df_array_clear(&rename->sidecars);
	if (src->is_folder)
	{
		return;
	}

	char dst_buf[DF_PATH_CAP];
	for (size_t s = 0; s < src->sidecars.count; s++)
	{
		const dd_string sc_src = *(const dd_string*)df_array_at(&src->sidecars, s);
		const dd_string sc_dst = df_moved_sidecar_path(src->source, primary, sc_src,
		                                               dd_slice_of(dst_buf, sizeof dst_buf));

		df_rename_sidecar* entry = (df_rename_sidecar*)df_array_push(&rename->sidecars);
		if (entry != NULL)
		{
			entry->source = sc_src;
			entry->destination = df_intern(sc_dst);
			(void)sys_path_info(sc_src, &entry->source_attributes, NULL);
			entry->destination_exists = (sys_path_info(entry->destination, &entry->destination_attributes, NULL) ==
			                             DD_OK);
		}
	}
}

static bool rename_group_collides(df_rename_item* rename, const df_hash* vacated, dd_arena* scratch)
{
	const dd_string src_key = df_rename_path_key(rename->source, rename->is_folder, scratch);
	const dd_string dst_key = df_rename_path_key(rename->destination, rename->is_folder, scratch);

	rename->destination_exists = df_rename_path_exists(rename->destination, rename->is_folder);
	if (!rename->is_folder)
	{
		memset(&rename->destination_attributes, 0, sizeof rename->destination_attributes);
		(void)sys_path_info(rename->destination, &rename->destination_attributes, NULL);
	}

	if (compare_path_key(src_key, dst_key) != 0 && rename->destination_exists &&
	    !unique_paths_contains(vacated, dst_key))
	{
		return true;
	}

	for (size_t s = 0; s < rename->sidecars.count; s++)
	{
		const df_rename_sidecar* sc = (const df_rename_sidecar*)df_array_at(&rename->sidecars, s);
		if (compare_path_key(sc->source, sc->destination) != 0 && sc->destination_exists &&
		    !unique_paths_contains(vacated, sc->destination))
		{
			return true;
		}
	}

	return false;
}

dd_status df_calc_item_renames_from_sources(df_rename_source_view sources, dd_string template_name, int32_t start,
                                            df_collision_policy policy, df_array* out_renames)
{
	df_array items;
	df_array_init(&items, sizeof(df_rename_source));
	(void)df_array_reserve(&items, sources.len);

	for (size_t i = 0; i < sources.len; i++)
	{
		df_rename_source* dst = (df_rename_source*)df_array_push(&items);
		if (dst == NULL)
		{
			df_rename_sources_free(&items);
			return DD_NO_MEMORY;
		}
		*dst = sources.p[i];
		df_array_init(&dst->sidecars, sizeof(dd_string));
		(void)df_array_copy(&dst->sidecars, &sources.p[i].sidecars);
	}

	assign_shared_rename_sidecars(&items);

	df_array usable;
	df_array_init(&usable, sizeof(uint8_t));
	(void)df_array_reserve(&usable, items.count);

	df_hash vacated;
	df_hash_init(&vacated);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	int32_t seq = start;

	char seq_buf[DF_NAME_CAP];
	char tok_buf[DF_NAME_CAP];
	char dst_buf[DF_PATH_CAP];

	for (size_t i = 0; i < items.count; i++)
	{
		const df_rename_source* src = (const df_rename_source*)df_array_at(&items, i);
		const dd_string seq_name = df_format_sequence(src->original_name, template_name, seq,
		                                              dd_slice_of(seq_buf, sizeof seq_buf));
		const dd_string name = df_replace_tokens(seq_name, src->has_metadata ? &src->metadata : NULL,
		                                         src->original_name, src->media_created,
		                                         dd_slice_of(tok_buf, sizeof tok_buf));

		df_rename_item* rename = (df_rename_item*)df_array_push(out_renames);
		if (rename == NULL)
		{
			dd_arena_free(&scratch);
			df_hash_free(&vacated);
			df_array_free(&usable);
			df_rename_sources_free(&items);
			return DD_NO_MEMORY;
		}

		df_array_init(&rename->sidecars, sizeof(df_rename_sidecar));
		rename->source = src->source;
		rename->is_folder = src->is_folder;
		if (!src->is_folder)
		{
			(void)sys_path_info(src->source, &rename->source_attributes, NULL);
		}
		rename->policy = policy;
		rename->original_name = src->original_name;
		rename->new_name = df_intern(name);
		rename->destination = df_intern(rename_destination(src, name, dd_slice_of(dst_buf, sizeof dst_buf)));

		const dd_string src_key = df_rename_path_key(rename->source, rename->is_folder, &scratch);
		const dd_string dst_key = df_rename_path_key(rename->destination, rename->is_folder, &scratch);
		rename->noop = dd_string_eq(rename->source, rename->destination);

		assign_rename_sidecars(rename, src, rename->destination);

		if (compare_path_key(src_key, dst_key) != 0)
		{
			unique_paths_add(&vacated, src_key);
			for (size_t s = 0; s < rename->sidecars.count; s++)
			{
				const df_rename_sidecar* sc = (const df_rename_sidecar*)df_array_at(&rename->sidecars, s);
				if (compare_path_key(sc->source, sc->destination) != 0)
				{
					unique_paths_add(&vacated, sc->source);
				}
			}
		}

		uint8_t* u = (uint8_t*)df_array_push(&usable);
		if (u != NULL)
		{
			*u = (is_valid_file_name_local(name) && rename->destination.len > 0) ? 1 : 0;
		}
		seq += 1;
	}

	for (size_t index = 0; index < out_renames->count; index++)
	{
		df_rename_item* rename = (df_rename_item*)df_array_at(out_renames, index);
		const df_rename_source* src = (const df_rename_source*)df_array_at(&items, index);

		rename->collides = rename_group_collides(rename, &vacated, &scratch);

		if (rename->collides && policy == DF_COLLISION_AUTO_RENAME)
		{
			const dd_string base_name = rename->new_name;
			const dd_string base_destination = rename->destination;
			const dd_string folder = sys_path_folder(base_destination);
			const dd_string ext = sys_path_extension(base_destination);

			for (int32_t suffix = 2; suffix < 10000; suffix++)
			{
				char cand_name[DF_NAME_CAP];
				const int cn = snprintf(cand_name, sizeof cand_name, "%.*s (%d)", (int)base_name.len,
				                        (const char*)base_name.p, suffix);
				if (cn <= 0 || (size_t)cn >= sizeof cand_name)
				{
					break;
				}
				const dd_string cand_stem = {(const uint8_t*)cand_name, (size_t)cn};
				const dd_string cand_path = rename->is_folder
				                                ? path_combine(folder, cand_stem, dd_slice_of(dst_buf, sizeof dst_buf))
				                                : path_make_file(folder, cand_stem, ext,
				                                                 dd_slice_of(dst_buf, sizeof dst_buf));
				rename->destination = df_intern(cand_path);
				assign_rename_sidecars(rename, src, rename->destination);

				if (!rename_group_collides(rename, &vacated, &scratch))
				{
					rename->new_name = df_intern(cand_stem);
					rename->renamed_to_avoid_collision = true;
					rename->collides = false;
					break;
				}
			}

			if (rename->collides)
			{
				rename->destination = base_destination;
				assign_rename_sidecars(rename, src, rename->destination);
			}
		}
		else if (rename->collides && policy == DF_COLLISION_SKIP)
		{
			rename->skipped = true;
			rename->noop = true;
			rename->collides = false;
		}

		const uint8_t is_u = *(const uint8_t*)df_array_at(&usable, index);
		rename->valid = (is_u != 0) && (!rename->collides || policy == DF_COLLISION_REPLACE);
	}

	if (policy == DF_COLLISION_SKIP)
	{
		df_hash wanted;
		df_hash_init(&wanted);

		for (size_t index = 0; index < out_renames->count; index++)
		{
			const df_rename_item* r = (const df_rename_item*)df_array_at(out_renames, index);
			const dd_string dk = df_rename_path_key(r->destination, r->is_folder, &scratch);
			(void)df_hash_put(&wanted, path_hash_nocase(dk), (uint64_t)(index + 1));
			for (size_t s = 0; s < r->sidecars.count; s++)
			{
				const df_rename_sidecar* sc = (const df_rename_sidecar*)df_array_at(&r->sidecars, s);
				(void)df_hash_put(&wanted, path_hash_nocase(sc->destination), (uint64_t)(index + 1));
			}
		}

		df_array stalled;
		df_array_init(&stalled, sizeof(size_t));
		for (size_t index = 0; index < out_renames->count; index++)
		{
			const df_rename_item* r = (const df_rename_item*)df_array_at(out_renames, index);
			if (r->skipped)
			{
				size_t* slot = (size_t*)df_array_push(&stalled);
				if (slot != NULL)
				{
					*slot = index;
				}
			}
		}

		while (stalled.count > 0)
		{
			const size_t stalled_idx = *(const size_t*)df_array_last(&stalled);
			df_array_remove(&stalled, stalled.count - 1);

			const df_rename_item* sr = (const df_rename_item*)df_array_at(out_renames, stalled_idx);
			const dd_string sk = df_rename_path_key(sr->source, sr->is_folder, &scratch);

			uint64_t w_idx = 0;
			if (df_hash_remove(&vacated, path_hash_nocase(sk)) && df_hash_get(&wanted, path_hash_nocase(sk), &w_idx))
			{
				df_rename_item* blocked = (df_rename_item*)df_array_at(out_renames, (size_t)(w_idx - 1));
				if (!blocked->noop)
				{
					blocked->skipped = true;
					blocked->noop = true;
					size_t* slot = (size_t*)df_array_push(&stalled);
					if (slot != NULL)
					{
						*slot = (size_t)(w_idx - 1);
					}
				}
			}

			for (size_t s = 0; s < sr->sidecars.count; s++)
			{
				const df_rename_sidecar* sc = (const df_rename_sidecar*)df_array_at(&sr->sidecars, s);
				if (df_hash_remove(&vacated, path_hash_nocase(sc->source)) &&
				    df_hash_get(&wanted, path_hash_nocase(sc->source), &w_idx))
				{
					df_rename_item* blocked = (df_rename_item*)df_array_at(out_renames, (size_t)(w_idx - 1));
					if (!blocked->noop)
					{
						blocked->skipped = true;
						blocked->noop = true;
						size_t* slot = (size_t*)df_array_push(&stalled);
						if (slot != NULL)
						{
							*slot = (size_t)(w_idx - 1);
						}
					}
				}
			}
		}

		df_array_free(&stalled);
		df_hash_free(&wanted);
	}

	df_hash dest_counts;
	df_hash_init(&dest_counts);

	for (size_t i = 0; i < out_renames->count; i++)
	{
		const df_rename_item* r = (const df_rename_item*)df_array_at(out_renames, i);
		const dd_string dk = df_rename_path_key(r->destination, r->is_folder, &scratch);
		uint64_t cnt = 0;
		(void)df_hash_get(&dest_counts, path_hash_nocase(dk), &cnt);
		(void)df_hash_put(&dest_counts, path_hash_nocase(dk), cnt + 1);

		for (size_t s = 0; s < r->sidecars.count; s++)
		{
			const df_rename_sidecar* sc = (const df_rename_sidecar*)df_array_at(&r->sidecars, s);
			cnt = 0;
			(void)df_hash_get(&dest_counts, path_hash_nocase(sc->destination), &cnt);
			(void)df_hash_put(&dest_counts, path_hash_nocase(sc->destination), cnt + 1);
		}
	}

	for (size_t i = 0; i < out_renames->count; i++)
	{
		df_rename_item* r = (df_rename_item*)df_array_at(out_renames, i);
		const dd_string dk = df_rename_path_key(r->destination, r->is_folder, &scratch);
		uint64_t cnt = 0;
		(void)df_hash_get(&dest_counts, path_hash_nocase(dk), &cnt);
		bool dup = cnt > 1;

		for (size_t s = 0; s < r->sidecars.count && !dup; s++)
		{
			const df_rename_sidecar* sc = (const df_rename_sidecar*)df_array_at(&r->sidecars, s);
			cnt = 0;
			(void)df_hash_get(&dest_counts, path_hash_nocase(sc->destination), &cnt);
			if (cnt > 1)
			{
				dup = true;
			}
		}

		if (dup)
		{
			r->valid = false;
			r->collides = true;
			r->skipped = false;
			r->renamed_to_avoid_collision = false;
		}
	}

	df_hash_free(&dest_counts);
	dd_arena_free(&scratch);
	df_hash_free(&vacated);
	df_array_free(&usable);
	df_rename_sources_free(&items);
	return DD_OK;
}

dd_status df_calc_item_renames(const df_item_set* items, dd_string template_name, int32_t start,
                               df_collision_policy policy, df_array* out_renames)
{
	df_array sources;
	df_array_init(&sources, sizeof(df_rename_source));
	dd_status st = df_snapshot_rename_sources(items, &sources);
	if (st == DD_OK)
	{
		st = df_calc_item_renames_from_sources((df_rename_source_view){(const df_rename_source*)sources.p,
		                                                               sources.count},
		                                       template_name, start, policy, out_renames);
	}
	df_rename_sources_free(&sources);
	return st;
}

void df_rename_items_free(df_array* renames)
{
	for (size_t i = 0; i < renames->count; i++)
	{
		df_rename_item* r = (df_rename_item*)df_array_at(renames, i);
		df_array_free(&r->sidecars);
	}
	df_array_free(renames);
}

bool df_can_rename_items(df_rename_item_view renames)
{
	if (renames.len == 0)
	{
		return false;
	}
	bool any_active = false;
	for (size_t i = 0; i < renames.len; i++)
	{
		if (!renames.p[i].valid)
		{
			return false;
		}
		if (!renames.p[i].noop)
		{
			any_active = true;
		}
	}
	return any_active;
}

int32_t df_count_rename_collisions(df_rename_item_view renames, df_collision_policy policy)
{
	int32_t count = 0;
	for (size_t i = 0; i < renames.len; i++)
	{
		const df_rename_item* item = &renames.p[i];
		switch (policy)
		{
		case DF_COLLISION_SKIP:
			if (item->skipped)
			{
				count += 1;
			}
			break;
		case DF_COLLISION_AUTO_RENAME:
			if (item->renamed_to_avoid_collision)
			{
				count += 1;
			}
			break;
		case DF_COLLISION_REPLACE:
		case DF_COLLISION_BLOCK_RUN:
			if (item->collides)
			{
				count += 1;
			}
			break;
		}
	}
	return count;
}

dd_string df_format_sequence(dd_string original_name, dd_string template_name, int32_t seq, dd_slice_u8 out)
{
	static const char numbers[] = "0123456789";
	char rev_buf[DF_NAME_CAP];
	size_t rev_len = 0;

	if (template_name.len > 0)
	{
		int32_t i_div = seq > 0 ? seq : 0;
		size_t original_index = 0;
		int32_t sequence_placeholders = 0;
		for (size_t i = 0; i < template_name.len; i++)
		{
			if (template_name.p[i] == '#')
			{
				sequence_placeholders += 1;
			}
		}

		for (size_t idx = template_name.len; idx > 0; idx--)
		{
			const uint8_t c = template_name.p[idx - 1];
			if (c == '#')
			{
				if (rev_len + 1 < sizeof rev_buf)
				{
					rev_buf[rev_len++] = numbers[i_div % 10];
				}
				i_div /= 10;
				sequence_placeholders -= 1;
				if (sequence_placeholders == 0)
				{
					while (i_div > 0 && rev_len + 1 < sizeof rev_buf)
					{
						rev_buf[rev_len++] = numbers[i_div % 10];
						i_div /= 10;
					}
				}
			}
			else if (c == '?')
			{
				const char ch = (original_name.len > original_index)
				                    ? (char)original_name.p[original_name.len - 1 - original_index]
				                    : ' ';
				if (rev_len + 1 < sizeof rev_buf)
				{
					rev_buf[rev_len++] = ch;
				}
				original_index += 1;
			}
			else
			{
				if (rev_len + 1 < sizeof rev_buf)
				{
					rev_buf[rev_len++] = (char)c;
				}
			}
		}
	}

	const size_t copy_len = df_min_size(rev_len, out.len > 0 ? out.len - 1 : 0);
	for (size_t i = 0; i < copy_len; i++)
	{
		out.p[i] = (uint8_t)rev_buf[rev_len - 1 - i];
	}
	if (out.len > 0)
	{
		out.p[copy_len] = '\0';
	}
	return (dd_string){out.p, copy_len};
}

/* ---- Import set & helpers ------------------------------------------------------------------------------------ */

void df_import_result_init(df_import_result* r)
{
	memset(r, 0, sizeof *r);
	df_item_import_set_init(&r->imports);
	df_array_init(&r->created, sizeof(dd_string));
	df_array_init(&r->moved, sizeof(df_import_path_move));
	df_array_init(&r->failures, sizeof(df_import_failure));
}

void df_import_result_free(df_import_result* r)
{
	df_item_import_set_free(&r->imports);
	df_array_free(&r->created);
	df_array_free(&r->moved);
	df_array_free(&r->failures);
}

void df_import_analysis_result_init(df_import_analysis_result* r)
{
	df_array_init(&r->groups, sizeof(df_import_analysis_group));
}

void df_import_analysis_result_free(df_import_analysis_result* r)
{
	for (size_t g = 0; g < r->groups.count; g++)
	{
		df_import_analysis_group* grp = (df_import_analysis_group*)df_array_at(&r->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			df_import_analysis_item* item = (df_import_analysis_item*)df_array_at(&grp->items, i);
			df_array_free(&item->sidecars);
		}
		df_array_free(&grp->items);
	}
	df_array_free(&r->groups);
}

bool df_unchanged_since_analysis(dd_string path, int64_t modified, uint64_t size)
{
	sys_file_info current;
	if (sys_path_info(path, &current, NULL) != DD_OK)
	{
		return false;
	}
	return current.kind == SYS_KIND_FILE && current.modified == modified && current.size == size;
}

df_import_options df_make_import_options(dd_slice_u8 dest_structure_buf)
{
	const df_settings* s = df_setting();
	df_import_options result;
	memset(&result, 0, sizeof result);
	result.source_filter = dd_string_cstr(s->import.source_filter);
	result.dest_folder = dd_string_cstr(s->import.destination_path);
	const dd_string raw_struct = dd_string_cstr(s->import.dest_folder_structure);
	if (raw_struct.len == 0)
	{
		result.dest_structure = df_text_copy(dest_structure_buf, df_cs("{year}\\{year}-{month}-{day}"));
	}
	else
	{
		result.dest_structure = df_text_copy(dest_structure_buf, raw_struct);
	}
	result.is_move = s->import.is_move;
	result.collision = s->import.collision;
	result.set_created_date = s->import.set_created_date;
	result.rename_different_attributes = s->import.rename_different_attributes;
	result.skip_non_media = s->import.skip_non_media;
	return result;
}

static df_import_analysis_group* find_or_add_import_group(df_import_analysis_result* r, dd_string folder)
{
	for (size_t i = 0; i < r->groups.count; i++)
	{
		df_import_analysis_group* g = (df_import_analysis_group*)df_array_at(&r->groups, i);
		if (compare_path_key(g->folder, folder) == 0)
		{
			return g;
		}
	}
	df_import_analysis_group* g = (df_import_analysis_group*)df_array_push(&r->groups);
	if (g != NULL)
	{
		g->folder = df_intern(folder);
		df_array_init(&g->items, sizeof(df_import_analysis_item));
	}
	return g;
}

dd_status df_import_analysis(df_folder_scan_item_view src_items, const df_import_options* options,
                             const df_item_import_set* previous_imported, const df_cancel* cancel, uint32_t cancel_gen,
                             df_import_analysis_result* out)
{
	const int64_t now = sys_utc_now();

	df_hash planned_destinations;
	df_hash_init(&planned_destinations);
	df_hash attached_sidecars;
	df_hash_init(&attached_sidecars);
	df_hash sidecar_owners;
	df_hash_init(&sidecar_owners);

	char buf1[DF_PATH_CAP];
	char buf2[DF_PATH_CAP];
	char tok_buf[DF_LINE_CAP];

	for (size_t idx = 0; idx < src_items.len; idx++)
	{
		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			df_hash_free(&sidecar_owners);
			df_hash_free(&attached_sidecars);
			df_hash_free(&planned_destinations);
			return DD_OK;
		}
		const df_folder_scan_item* item = &src_items.p[idx];
		if (item->item.has_metadata && df_interned_text(item->item.metadata.sidecars).len > 0)
		{
			const dd_string primary = path_combine(item->folder, df_interned_text(item->item.name),
			                                       dd_slice_of(buf1, sizeof buf1));
			const size_t sc_count = txt_str_split_count(df_interned_text(item->item.metadata.sidecars), true, NULL);
			if (sc_count > 0)
			{
				dd_arena scratch;
				dd_arena_init_growable(&scratch, df_alloc(), 1024);
				dd_string* parts = (dd_string*)dd_arena_alloc(&scratch, sc_count * sizeof(dd_string),
				                                              _Alignof(dd_string));
				size_t actual = 0;
				if (parts != NULL && txt_str_split(df_interned_text(item->item.metadata.sidecars), true, NULL,
				                                   (dd_slice_string){parts, sc_count}, &actual) == DD_OK)
				{
					for (size_t s = 0; s < actual; s++)
					{
						const dd_string sc = path_combine(item->folder, parts[s], dd_slice_of(buf2, sizeof buf2));
						if (compare_path_key(sc, primary) != 0)
						{
							unique_paths_add(&attached_sidecars, sc);
						}
					}
				}
				dd_arena_free(&scratch);
			}
		}
	}

	for (size_t idx = 0; idx < src_items.len; idx++)
	{
		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			break;
		}

		const df_folder_scan_item* item = &src_items.p[idx];
		const int64_t created = item->item.has_metadata ? df_item_metadata_created(&item->item.metadata) : 0;

		const dd_string import_folder_out = df_replace_tokens(options->dest_structure,
		                                                      item->item.has_metadata ? &item->item.metadata : NULL,
		                                                      df_interned_text(item->item.name),
		                                                      df_index_file_created(&item->item),
		                                                      dd_slice_of(tok_buf, sizeof tok_buf));

		const dd_string path_in = df_intern(
			path_combine(item->folder, df_interned_text(item->item.name), dd_slice_of(buf1, sizeof buf1)));
		if (unique_paths_contains(&attached_sidecars, path_in))
		{
			continue;
		}

		const dd_string dest_dir = path_combine(options->dest_folder, import_folder_out,
		                                        dd_slice_of(buf2, sizeof buf2));
		dd_string path_out = df_intern(
			path_combine(dest_dir, df_interned_text(item->item.name), dd_slice_of(buf1, sizeof buf1)));

		const df_item_import import_rec = {df_interned_text(item->item.name), item->item.file_modified, item->item.size,
		                                   now};

		df_array sidecar_paths_in;
		df_array_init(&sidecar_paths_in, sizeof(dd_string));
		if (item->item.has_metadata && df_interned_text(item->item.metadata.sidecars).len > 0)
		{
			const size_t sc_count = txt_str_split_count(df_interned_text(item->item.metadata.sidecars), true, NULL);
			if (sc_count > 0)
			{
				dd_arena scratch;
				dd_arena_init_growable(&scratch, df_alloc(), 1024);
				dd_string* parts = (dd_string*)dd_arena_alloc(&scratch, sc_count * sizeof(dd_string),
				                                              _Alignof(dd_string));
				size_t actual = 0;
				if (parts != NULL && txt_str_split(df_interned_text(item->item.metadata.sidecars), true, NULL,
				                                   (dd_slice_string){parts, sc_count}, &actual) == DD_OK)
				{
					for (size_t s = 0; s < actual; s++)
					{
						const dd_string sc = df_intern(
							path_combine(item->folder, parts[s], dd_slice_of(buf1, sizeof buf1)));
						if (compare_path_key(sc, path_in) != 0)
						{
							bool dup = false;
							for (size_t e = 0; e < sidecar_paths_in.count; e++)
							{
								if (compare_path_key(*(const dd_string*)df_array_at(&sidecar_paths_in, e), sc) == 0)
								{
									dup = true;
									break;
								}
							}
							if (!dup)
							{
								dd_string* slot = (dd_string*)df_array_push(&sidecar_paths_in);
								if (slot != NULL)
								{
									*slot = sc;
								}
							}
						}
					}
				}
				dd_arena_free(&scratch);
			}
		}

		bool already_exists = false;
		{
			sys_file_info tmp_info;
			if (sys_path_info(path_out, &tmp_info, NULL) == DD_OK ||
			    unique_paths_contains(&planned_destinations, path_out))
			{
				already_exists = true;
			}
			else
			{
				for (size_t s = 0; s < sidecar_paths_in.count; s++)
				{
					const dd_string sc = *(const dd_string*)df_array_at(&sidecar_paths_in, s);
					const dd_string sc_dst = df_moved_sidecar_path(path_in, path_out, sc,
					                                               dd_slice_of(buf1, sizeof buf1));
					uint64_t owner_hash = 0;
					const bool has_owner = df_hash_get(&sidecar_owners, path_hash_nocase(sc_dst), &owner_hash);
					if (sys_path_info(sc_dst, &tmp_info, NULL) == DD_OK ||
					    (unique_paths_contains(&planned_destinations, sc_dst) &&
					     (!has_owner || owner_hash != path_hash_nocase(sc))))
					{
						already_exists = true;
						break;
					}
				}
			}
		}

		bool blocked_by_collision = false;
		if (already_exists)
		{
			switch (options->collision)
			{
			case DF_COLLISION_AUTO_RENAME:
			{
				const dd_string stem = path_stem(path_out);
				const dd_string ext = sys_path_extension(path_out);
				const dd_string folder = sys_path_folder(path_out);
				for (int32_t suffix = 2; suffix < 10000; suffix++)
				{
					char cand_stem[DF_NAME_CAP];
					const int cn = snprintf(cand_stem, sizeof cand_stem, "%.*s (%d)", (int)stem.len,
					                        (const char*)stem.p, suffix);
					if (cn <= 0 || (size_t)cn >= sizeof cand_stem)
					{
						break;
					}
					const dd_string cand = path_make_file(folder, (dd_string){(const uint8_t*)cand_stem, (size_t)cn},
					                                      ext, dd_slice_of(buf1, sizeof buf1));
					sys_file_info tmp_info;
					bool taken = sys_path_info(cand, &tmp_info, NULL) == DD_OK ||
					             unique_paths_contains(&planned_destinations, cand);
					for (size_t s = 0; s < sidecar_paths_in.count && !taken; s++)
					{
						const dd_string sc = *(const dd_string*)df_array_at(&sidecar_paths_in, s);
						const dd_string sc_dst = df_moved_sidecar_path(path_in, cand, sc,
						                                               dd_slice_of(buf2, sizeof buf2));
						uint64_t owner_hash = 0;
						const bool has_owner = df_hash_get(&sidecar_owners, path_hash_nocase(sc_dst), &owner_hash);
						if (sys_path_info(sc_dst, &tmp_info, NULL) == DD_OK ||
						    (unique_paths_contains(&planned_destinations, sc_dst) &&
						     (!has_owner || owner_hash != path_hash_nocase(sc))))
						{
							taken = true;
						}
					}
					if (!taken)
					{
						path_out = df_intern(cand);
						break;
					}
				}
				break;
			}
			case DF_COLLISION_REPLACE:
				/* Replace an existing file, never a previous row's newly imported copy. */
				blocked_by_collision = unique_paths_contains(&planned_destinations, path_out);
				break;
			case DF_COLLISION_SKIP:
			case DF_COLLISION_BLOCK_RUN: blocked_by_collision = true; break;
			}
		}

		df_import_action action = DF_IMPORT_ACTION_IMPORT;
		if (options->skip_non_media && !df_file_type_is_media(item->item.ft))
		{
			action = DF_IMPORT_ACTION_NOT_MEDIA;
		}
		else if (previous_imported != NULL && df_item_import_set_contains(previous_imported, &import_rec))
		{
			action = DF_IMPORT_ACTION_ALREADY_IMPORTED;
		}
		else if (blocked_by_collision)
		{
			action = DF_IMPORT_ACTION_ALREADY_EXISTS;
		}
		const bool importing = (action == DF_IMPORT_ACTION_IMPORT);

		df_import_analysis_group* grp = find_or_add_import_group(out, sys_path_folder(path_out));
		if (grp == NULL)
		{
			df_array_free(&sidecar_paths_in);
			df_hash_free(&sidecar_owners);
			df_hash_free(&attached_sidecars);
			df_hash_free(&planned_destinations);
			return DD_NO_MEMORY;
		}

		df_import_analysis_item* ai = (df_import_analysis_item*)df_array_push(&grp->items);
		if (ai == NULL)
		{
			df_array_free(&sidecar_paths_in);
			df_hash_free(&sidecar_owners);
			df_hash_free(&attached_sidecars);
			df_hash_free(&planned_destinations);
			return DD_NO_MEMORY;
		}

		memset(ai, 0, sizeof *ai);
		ai->source = path_in;
		ai->destination = path_out;
		ai->action = action;
		ai->created_date = created;
		ai->import_rec = import_rec;
		ai->already_exists = already_exists;
		ai->sub_folder = df_intern(import_folder_out);
		if (importing)
		{
			ai->source_exists = (sys_path_info(path_in, &ai->source_fi, NULL) == DD_OK);
			if (options->collision == DF_COLLISION_REPLACE)
			{
				ai->destination_exists = (sys_path_info(path_out, &ai->destination_fi, NULL) == DD_OK);
			}
		}

		df_array_init(&ai->sidecars, sizeof(df_import_sidecar_move));
		for (size_t s = 0; s < sidecar_paths_in.count; s++)
		{
			const dd_string sc_in = *(const dd_string*)df_array_at(&sidecar_paths_in, s);
			const dd_string sc_out = df_intern(
				df_moved_sidecar_path(path_in, path_out, sc_in, dd_slice_of(buf1, sizeof buf1)));
			df_import_sidecar_move* sm = (df_import_sidecar_move*)df_array_push(&ai->sidecars);
			if (sm != NULL)
			{
				memset(sm, 0, sizeof *sm);
				sm->source = sc_in;
				sm->destination = sc_out;
				if (importing)
				{
					sm->source_exists = (sys_path_info(sc_in, &sm->source_fi, NULL) == DD_OK);
					if (options->collision == DF_COLLISION_REPLACE)
					{
						sm->destination_exists = (sys_path_info(sc_out, &sm->destination_fi, NULL) == DD_OK);
					}
				}
			}
			if (importing)
			{
				unique_paths_add(&planned_destinations, sc_out);
				(void)df_hash_put(&sidecar_owners, path_hash_nocase(sc_out), path_hash_nocase(sc_in));
			}
		}

		if (importing)
		{
			unique_paths_add(&planned_destinations, path_out);
		}

		df_array_free(&sidecar_paths_in);
	}

	df_hash_free(&sidecar_owners);
	df_hash_free(&attached_sidecars);
	df_hash_free(&planned_destinations);
	return DD_OK;
}

dd_status df_import_mark_in_collection(struct df_index_state* index, df_import_analysis_result* analysis,
                                       const df_cancel* cancel, uint32_t cancel_gen)
{
	df_array requests;
	df_array_init(&requests, sizeof(df_identical_request));
	dd_status st = DD_OK;
	for (size_t g = 0; g < analysis->groups.count && st == DD_OK; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&analysis->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&grp->items, i);
			if (item->action != DF_IMPORT_ACTION_IMPORT || !item->source_exists)
			{
				continue;
			}
			df_identical_request* req = (df_identical_request*)df_array_push(&requests);
			if (req == NULL)
			{
				st = DD_NO_MEMORY;
				break;
			}
			memset(req, 0, sizeof *req);
			req->path = item->source;
			req->size = item->source_fi.size;
		}
	}

	if (st == DD_OK)
	{
		st = df_index_state_find_identical(index, (df_identical_request*)requests.p, requests.count, cancel,
		                                   cancel_gen);
	}

	if (st == DD_OK)
	{
		size_t next = 0;
		for (size_t g = 0; g < analysis->groups.count; g++)
		{
			const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&analysis->groups, g);
			for (size_t i = 0; i < grp->items.count; i++)
			{
				df_import_analysis_item* item = (df_import_analysis_item*)df_array_at(&grp->items, i);
				if (item->action == DF_IMPORT_ACTION_IMPORT && item->source_exists)
				{
					const df_identical_request* req = (const df_identical_request*)df_array_at(&requests, next++);
					item->in_collection = req->copy.len > 0;
				}
			}
		}
	}
	df_array_free(&requests);
	return st;
}

typedef struct df_import_group_state
{
	df_item_import rec;
	bool attempted;
	bool success;
} df_import_group_state;

typedef struct df_published_sidecar
{
	dd_string source;
	sys_file_info attributes;
} df_published_sidecar;

typedef struct df_sidecar_undo
{
	dd_string source;
	dd_string destination;
	dd_string rollback;
	uint32_t crc;
} df_sidecar_undo;

static dd_status undo_import_sidecar(const df_sidecar_undo* undo, df_array* write_folders, df_hash* write_folders_seen)
{
	unique_strings_push(write_folders, write_folders_seen, sys_path_folder(undo->source));
	unique_strings_push(write_folders, write_folders_seen, sys_path_folder(undo->destination));

	if (undo->rollback.len > 0)
	{
		sys_file_info info;
		if (sys_path_info(undo->destination, &info, NULL) == DD_OK && (info.attributes & SYS_ATTR_READ_ONLY) != 0)
		{
			(void)sys_path_set_attributes(undo->destination, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, NULL);
		}
		const dd_status st = sys_path_replace(undo->rollback, undo->destination, NULL);
		if (st != DD_OK)
		{
			char msg[DF_MESSAGE_CAP];
			const int n = snprintf(msg, sizeof msg, "could not restore import sidecar %.*s; original retained as %.*s",
			                       (int)undo->destination.len, (const char*)undo->destination.p,
			                       (int)undo->rollback.len, (const char*)undo->rollback.p);
			if (n > 0)
			{
				df_log(df_cs("df_import_copy"), (dd_string){(const uint8_t*)msg, (size_t)n});
			}
		}
		return st;
	}

	return delete_temp_file_local(undo->destination);
}

dd_status df_import_copy(struct df_index_state* index, const df_status_sink* results,
                         const df_import_analysis_result* src_items, const df_import_options* options,
                         const df_cancel* cancel, uint32_t cancel_gen, df_import_result* out)
{
	const dd_allocator* alloc = df_alloc();
	struct
	{
		char sidecar_cleanup_error[DF_MESSAGE_CAP];
		char result_text[DF_MESSAGE_CAP];
		df_file_op_result override_result;
	}* scratch = dd_alloc(alloc, sizeof *scratch);
	if (scratch == NULL)
	{
		results->abort(results->ctx, dd_status_name(DD_NO_MEMORY));
		return DD_NO_MEMORY;
	}
	scratch->sidecar_cleanup_error[0] = '\0';

	df_array write_folders;
	df_array_init(&write_folders, sizeof(dd_string));
	df_hash write_folders_seen;
	df_hash_init(&write_folders_seen);

	df_array import_states;
	df_array_init(&import_states, sizeof(df_import_group_state));
	df_hash import_state_map;
	df_hash_init(&import_state_map);

	df_array published_sidecars;
	df_array_init(&published_sidecars, sizeof(df_published_sidecar));
	df_hash published_sidecar_map;
	df_hash_init(&published_sidecar_map);

	df_hash sidecar_consumers;
	df_hash_init(&sidecar_consumers);
	bool consumers_complete = true;

	char abort_message[DF_MESSAGE_CAP];
	abort_message[0] = '\0';

	for (size_t g = 0; g < src_items->groups.count; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&src_items->groups, g);
		for (size_t idx = 0; idx < grp->items.count; idx++)
		{
			const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&grp->items, idx);
			if (item->action == DF_IMPORT_ACTION_IMPORT)
			{
				const uint64_t k = df_item_import_hash(&item->import_rec);
				if (!df_hash_get(&import_state_map, k, NULL))
				{
					df_import_group_state* st = (df_import_group_state*)df_array_push(&import_states);
					if (st != NULL)
					{
						st->rec = item->import_rec;
						st->attempted = false;
						st->success = true;
						(void)df_hash_put(&import_state_map, k, (uint64_t)(import_states.count - 1));
					}
				}
			}
			if (options->is_move)
			{
				for (size_t s = 0; s < item->sidecars.count; s++)
				{
					const df_import_sidecar_move* sc = (const df_import_sidecar_move*)df_array_at(&item->sidecars, s);
					const uint64_t sk = path_hash_nocase(sc->source);
					uint64_t cnt = 0;
					(void)df_hash_get(&sidecar_consumers, sk, &cnt);
					if (df_hash_put(&sidecar_consumers, sk, cnt + 1) != DD_OK)
					{
						consumers_complete = false;
					}
				}
			}
		}
	}

	for (size_t g = 0; g < src_items->groups.count; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&src_items->groups, g);
		const dd_string folder_out = grp->folder;

		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			for (size_t idx = 0; idx < grp->items.count; idx++)
			{
				const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&grp->items, idx);
				const dd_string src_name = sys_path_file_name(item->source);
				if (item->action == DF_IMPORT_ACTION_IMPORT)
				{
					uint64_t sidx = 0;
					if (df_hash_get(&import_state_map, df_item_import_hash(&item->import_rec), &sidx))
					{
						((df_import_group_state*)df_array_at(&import_states, (size_t)sidx))->success = false;
					}
					results->start_item(results->ctx, src_name);
					results->end_item(results->ctx, src_name, DF_ITEM_CANCEL);
				}
				else
				{
					results->end_item(results->ctx, src_name, DF_ITEM_IGNORE);
				}
			}
			continue;
		}

		bool has_imports = false;
		for (size_t idx = 0; idx < grp->items.count; idx++)
		{
			if (((const df_import_analysis_item*)df_array_at(&grp->items, idx))->action == DF_IMPORT_ACTION_IMPORT)
			{
				has_imports = true;
				break;
			}
		}

		if (has_imports)
		{
			sys_file_info finfo;
			if (sys_path_info(folder_out, &finfo, NULL) != DD_OK)
			{
				dd_error err = {0};
				if (sys_dir_create_chain(folder_out, &err) != DD_OK)
				{
					df_format1(df_tt(DF_T_ERROR_CREATE_FOLDER_FAILED_FMT), folder_out,
					           dd_slice_of(abort_message, sizeof abort_message));
					break;
				}
			}
			unique_strings_push(&write_folders, &write_folders_seen, folder_out);
		}

		for (size_t idx = 0; idx < grp->items.count; idx++)
		{
			const df_import_analysis_item* i = (const df_import_analysis_item*)df_array_at(&grp->items, idx);
			const dd_string src_name = sys_path_file_name(i->source);

			if (i->action != DF_IMPORT_ACTION_IMPORT)
			{
				results->end_item(results->ctx, src_name, DF_ITEM_IGNORE);
				continue;
			}

			if (results->is_canceled(results->ctx))
			{
				uint64_t sidx = 0;
				if (df_hash_get(&import_state_map, item_import_key(&i->import_rec), &sidx))
				{
					((df_import_group_state*)df_array_at(&import_states, (size_t)sidx))->success = false;
				}
				results->start_item(results->ctx, src_name);
				results->end_item(results->ctx, src_name, DF_ITEM_CANCEL);
				continue;
			}

			results->start_item(results->ctx, src_name);

			const dd_string path_in = i->source;
			const dd_string path_out = i->destination;
			const bool fail_if_exists = (options->collision != DF_COLLISION_REPLACE);
			const bool primary_fail_if_exists = fail_if_exists || !i->destination_exists;

			bool source_unchanged = i->source_exists &&
			                        df_unchanged_since_analysis(path_in, i->source_fi.modified, i->source_fi.size);
			for (size_t s = 0; s < i->sidecars.count && source_unchanged; s++)
			{
				const df_import_sidecar_move* sc = (const df_import_sidecar_move*)df_array_at(&i->sidecars, s);
				if (!sc->source_exists ||
				    !df_unchanged_since_analysis(sc->source, sc->source_fi.modified, sc->source_fi.size))
				{
					source_unchanged = false;
				}
			}

			bool destination_unchanged = fail_if_exists || !i->destination_exists ||
			                             df_unchanged_since_analysis(path_out, i->destination_fi.modified,
			                                                         i->destination_fi.size);
			for (size_t s = 0; s < i->sidecars.count && destination_unchanged; s++)
			{
				const df_import_sidecar_move* sc = (const df_import_sidecar_move*)df_array_at(&i->sidecars, s);
				uint64_t pidx = 0;
				if (df_hash_get(&published_sidecar_map, path_hash_nocase(sc->destination), &pidx))
				{
					const df_published_sidecar* ps = (const df_published_sidecar*)df_array_at(&published_sidecars,
					                                                                          (size_t)pidx);
					if (compare_path_key(ps->source, sc->source) != 0 ||
					    !df_unchanged_since_analysis(sc->destination, ps->attributes.modified, ps->attributes.size))
					{
						destination_unchanged = false;
					}
				}
				else if (!fail_if_exists && sc->destination_exists &&
				         !df_unchanged_since_analysis(sc->destination, sc->destination_fi.modified,
				                                      sc->destination_fi.size))
				{
					destination_unchanged = false;
				}
			}

			if (!source_unchanged || !destination_unchanged)
			{
				uint64_t sidx = 0;
				if (df_hash_get(&import_state_map, item_import_key(&i->import_rec), &sidx))
				{
					df_import_group_state* st = (df_import_group_state*)df_array_at(&import_states, (size_t)sidx);
					st->attempted = true;
					st->success = false;
				}
				results->end_item(results->ctx, src_name, DF_ITEM_FAIL);
				out->refused += 1;
				df_import_failure* fail = (df_import_failure*)df_array_push(&out->failures);
				if (fail != NULL)
				{
					fail->source = path_in;
					fail->message = df_cs("");
				}
				continue;
			}

			df_array moved_sidecars;
			df_array_init(&moved_sidecars, sizeof(df_sidecar_undo));
			dd_status op_status = df_array_reserve(&moved_sidecars, i->sidecars.count);
			dd_error op_err = {0};

			for (size_t s = 0; op_status == DD_OK && s < i->sidecars.count; s++)
			{
				const df_import_sidecar_move* sc = (const df_import_sidecar_move*)df_array_at(&i->sidecars, s);
				if (df_hash_get(&published_sidecar_map, path_hash_nocase(sc->destination), NULL))
				{
					continue;
				}

				const bool sc_fail_if_exists = fail_if_exists || !sc->destination_exists;
				df_sidecar_undo undo = {.source = sc->source, .destination = sc->destination};
				if (!df_file_crc32_checked(sc->source, cancel, cancel_gen, &undo.crc))
				{
					op_status = cancel != NULL && df_cancelled(cancel, cancel_gen) ? DD_CANCELLED : DD_IO;
					break;
				}

				if (!sc_fail_if_exists)
				{
					char tmp_buf[DF_PATH_CAP];
					dd_string tmp_path = {NULL, 0};
					sys_file tmp_file = {0};
					op_status = sys_temp_file_beside(sc->destination, df_cs(".bak"),
					                                 dd_slice_of(tmp_buf, sizeof tmp_buf), &tmp_path, &tmp_file,
					                                 &op_err);
					if (op_status == DD_OK)
					{
						sys_file_close(&tmp_file);
						undo.rollback = df_intern(tmp_path);
						op_status = move_or_copy_file(sc->destination, undo.rollback, false, false, &op_err);
					}
					if (op_status != DD_OK)
					{
						(void)delete_temp_file_local(undo.rollback);
						break;
					}
				}

				bool wrote_directly = false;
				if (g_import_sidecar_override != NULL)
				{
					memset(&scratch->override_result, 0, sizeof scratch->override_result);
					if (g_import_sidecar_override(g_import_sidecar_override_ctx, sc->destination,
					                              &scratch->override_result))
					{
						wrote_directly = true;
						if (scratch->override_result.code == DF_FILE_OP_OK)
						{
							op_status = DD_OK;
						}
						else if (scratch->override_result.code == DF_FILE_OP_CANCELLED)
						{
							op_status = DD_CANCELLED;
						}
						else
						{
							op_status = DD_IO;
						}
						if (scratch->override_result.error_message[0] != '\0')
						{
							df_text_copy(dd_slice_of((uint8_t*)op_err.text, sizeof op_err.text),
							             dd_string_cstr(scratch->override_result.error_message));
						}
					}
					else
					{
						op_status = move_or_copy_file(sc->source, sc->destination, false, sc_fail_if_exists, &op_err);
					}
				}
				else
				{
					op_status = move_or_copy_file(sc->source, sc->destination, false, sc_fail_if_exists, &op_err);
				}
				if (op_status != DD_OK)
				{
					if (undo.rollback.len > 0)
					{
						if (df_unchanged_since_analysis(undo.destination, sc->destination_fi.modified,
						                                sc->destination_fi.size))
						{
							(void)delete_temp_file_local(undo.rollback);
						}
						else if (wrote_directly)
						{
							(void)undo_import_sidecar(&undo, &write_folders, &write_folders_seen);
						}
						else
						{
							/* A failed staged copy never changed the destination. Keep any intervening edit. */
							(void)df_format1(df_tt(DF_T_IMPORT_SIDECAR_KEPT_FMT), undo.rollback,
							                 dd_slice_of(scratch->sidecar_cleanup_error,
							                             sizeof scratch->sidecar_cleanup_error));
						}
					}
					break;
				}

				df_sidecar_undo* pushed = (df_sidecar_undo*)df_array_push(&moved_sidecars);
				if (pushed != NULL)
				{
					*pushed = undo;
				}
			}

			if (op_status == DD_OK)
			{
				op_status = move_or_copy_file(path_in, path_out, options->is_move, primary_fail_if_exists, &op_err);
			}

			if (op_status != DD_OK)
			{
				for (size_t r = moved_sidecars.count; r > 0; r--)
				{
					const df_sidecar_undo* undo = (const df_sidecar_undo*)df_array_at(&moved_sidecars, r - 1);
					if (g_before_import_rollback_cleanup != NULL)
					{
						g_before_import_rollback_cleanup(g_before_import_rollback_cleanup_ctx, undo->destination);
					}
					uint32_t current = 0;
					const bool ours = df_file_crc32_checked(undo->destination, NULL, 0, &current) &&
					                  current == undo->crc;
					const dd_status ust = ours ? undo_import_sidecar(undo, &write_folders, &write_folders_seen)
					                           : DD_EXISTS;
					if (ust != DD_OK)
					{
						op_status = ust;
						const dd_string recovery = undo->rollback.len ? undo->rollback : undo->destination;
						const dd_string warning = df_format1(df_tt(DF_T_IMPORT_SIDECAR_KEPT_FMT), recovery,
						                                     dd_slice_of(scratch->sidecar_cleanup_error,
						                                                 sizeof scratch->sidecar_cleanup_error));
						df_log(df_cs("df_import_copy"), warning);
						(void)df_text_copy(dd_slice_of((uint8_t*)op_err.text, sizeof op_err.text), warning);
					}
				}
			}
			else
			{
				for (size_t s = 0; s < moved_sidecars.count; s++)
				{
					const df_sidecar_undo* undo = (const df_sidecar_undo*)df_array_at(&moved_sidecars, s);
					if (undo->rollback.len > 0)
					{
						(void)delete_temp_file_local(undo->rollback);
					}
				}

				for (size_t s = 0; s < i->sidecars.count; s++)
				{
					const df_import_sidecar_move* sc = (const df_import_sidecar_move*)df_array_at(&i->sidecars, s);
					if (!df_hash_get(&published_sidecar_map, path_hash_nocase(sc->destination), NULL))
					{
						df_published_sidecar* ps = (df_published_sidecar*)df_array_push(&published_sidecars);
						if (ps != NULL)
						{
							ps->source = sc->source;
							memset(&ps->attributes, 0, sizeof ps->attributes);
							(void)sys_path_info(sc->destination, &ps->attributes, NULL);
							(void)df_hash_put(&published_sidecar_map, path_hash_nocase(sc->destination),
							                  (uint64_t)(published_sidecars.count - 1));
						}
					}
				}

				if (options->is_move && compare_path_key(path_in, path_out) != 0)
				{
					for (size_t s = 0; s < i->sidecars.count; s++)
					{
						const df_import_sidecar_move* sc = (const df_import_sidecar_move*)df_array_at(&i->sidecars, s);
						const uint64_t sk = path_hash_nocase(sc->source);
						uint64_t remaining = 0;
						const bool counted = df_hash_get(&sidecar_consumers, sk, &remaining) && remaining > 0;
						if (counted)
						{
							remaining -= 1;
							(void)df_hash_put(&sidecar_consumers, sk, remaining);
							if (remaining != 0)
							{
								continue;
							}
						}
						if (df_hash_get(&published_sidecar_map, sk, NULL))
						{
							continue;
						}

						unique_strings_push(&write_folders, &write_folders_seen, sys_path_folder(sc->source));
						dd_status cleanup = DD_EXISTS;
						dd_error cerr = {0};
						uint32_t source_crc = 0, destination_crc = 0;
						if (sc->source_exists && consumers_complete && counted &&
						    df_unchanged_since_analysis(sc->source, sc->source_fi.modified, sc->source_fi.size) &&
						    df_file_crc32_checked(sc->source, NULL, 0, &source_crc) &&
						    df_file_crc32_checked(sc->destination, NULL, 0, &destination_crc) &&
						    source_crc == destination_crc)
						{
							if ((sc->source_fi.attributes & SYS_ATTR_READ_ONLY) != 0)
							{
								(void)sys_path_set_attributes(sc->source,
								                              sc->source_fi.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY,
								                              NULL);
							}
							cleanup = sys_path_delete(sc->source, &cerr);
						}
						if (cleanup != DD_OK)
						{
							++out->sidecars_left;
							out->retained_sidecar = sc->source;
							const int n = snprintf(scratch->result_text, sizeof scratch->result_text,
							                       "Could not remove imported sidecar source %.*s: %s",
							                       (int)sc->source.len, (const char*)sc->source.p, cerr.text);
							if (n > 0)
							{
								df_log(df_cs("df_import_copy"), dd_string_cstr(scratch->result_text));
								if (scratch->sidecar_cleanup_error[0] == '\0')
								{
									(void)df_format1(df_tt(DF_T_IMPORT_CLEANUP_FMT), sc->source,
									                 dd_slice_of(scratch->sidecar_cleanup_error,
									                             sizeof scratch->sidecar_cleanup_error));
								}
							}
						}
					}
				}
			}

			df_array_free(&moved_sidecars);

			if (op_status == DD_OK)
			{
				uint64_t sidx = 0;
				if (df_hash_get(&import_state_map, item_import_key(&i->import_rec), &sidx))
				{
					((df_import_group_state*)df_array_at(&import_states, (size_t)sidx))->attempted = true;
				}

				if (options->set_created_date && i->created_date != 0 && i->created_date != SYS_TIME_UNSET)
				{
					int64_t utc_created = 0;
					if (sys_local_to_utc(i->created_date, &utc_created) != DD_OK ||
					    sys_path_set_times(path_out, utc_created, SYS_TIME_UNSET, SYS_TIME_UNSET, NULL) != DD_OK)
					{
						out->dates_unset += 1;
					}
				}

				if (options->is_move)
				{
					unique_strings_push(&write_folders, &write_folders_seen, sys_path_folder(path_in));
					df_import_path_move* mv = (df_import_path_move*)df_array_push(&out->moved);
					if (mv != NULL)
					{
						mv->from = path_in;
						mv->to = path_out;
					}
				}

				out->folder = sys_path_folder(path_out);
				dd_string* cr = (dd_string*)df_array_push(&out->created);
				if (cr != NULL)
				{
					*cr = path_out;
				}
			}
			else
			{
				uint64_t sidx = 0;
				if (df_hash_get(&import_state_map, item_import_key(&i->import_rec), &sidx))
				{
					df_import_group_state* st = (df_import_group_state*)df_array_at(&import_states, (size_t)sidx);
					st->attempted = true;
					st->success = false;
				}
				if (op_status == DD_EXISTS)
				{
					out->refused += 1;
				}
				df_import_failure* fail = (df_import_failure*)df_array_push(&out->failures);
				if (fail != NULL)
				{
					fail->source = path_in;
					fail->message = df_intern(dd_string_cstr(op_err.text));
				}
			}

			results->end_item(results->ctx, src_name, status_to_item_status(op_status));
		}
	}

	for (size_t i = 0; i < import_states.count; i++)
	{
		const df_import_group_state* st = (const df_import_group_state*)df_array_at(&import_states, i);
		if (st->attempted && st->success)
		{
			(void)df_item_import_set_add(&out->imports, &st->rec);
		}
	}

	if (index != NULL)
	{
		if (out->moved.count > 0)
		{
			df_array fm;
			df_array_init(&fm, sizeof(df_folder_move));
			for (size_t i = 0; i < out->moved.count; ++i)
			{
				const df_import_path_move* src = (const df_import_path_move*)df_array_at(&out->moved, i);
				df_folder_move* dst = (df_folder_move*)df_array_push(&fm);
				if (dst != NULL)
				{
					dst->from = src->from;
					dst->to = src->to;
				}
			}
			df_index_state_paths_moved_files(index, (df_folder_move_view){(const df_folder_move*)fm.p, fm.count});
			df_array_free(&fm);
		}
		df_index_state_queue_scan_folders(index,
		                                  (dd_view_string){(const dd_string*)write_folders.p, write_folders.count});
	}

	if (abort_message[0] != '\0')
	{
		results->abort(results->ctx, dd_string_cstr(abort_message));
	}
	else
	{
		txt_str_out tout = txt_str_out_make(dd_slice_of(scratch->result_text, sizeof scratch->result_text));
		if (scratch->sidecar_cleanup_error[0] != '\0')
		{
			txt_str_out_add(&tout, dd_string_cstr(scratch->sidecar_cleanup_error));
		}
		if (out->dates_unset > 0)
		{
			if (tout.len > 0)
			{
				txt_str_out_add(&tout, df_cs("\n\n"));
			}
			char d_buf[DF_LINE_CAP];
			txt_str_out_add(&tout, df_format_plural(DF_P_IMPORT_DATE_UNSET_FMT, (int64_t)out->dates_unset, 0,
			                                        dd_slice_of(d_buf, sizeof d_buf)));
		}
		if (out->refused > 0)
		{
			if (tout.len > 0)
			{
				txt_str_out_add(&tout, df_cs("\n\n"));
			}
			txt_str_out_add(&tout, df_tt(DF_T_SYNC_ANALYSIS_CHANGED));
		}
		results->complete(results->ctx, txt_str_out_text(&tout));
	}

	df_hash_free(&sidecar_consumers);
	df_hash_free(&published_sidecar_map);
	df_array_free(&published_sidecars);
	df_hash_free(&import_state_map);
	df_array_free(&import_states);
	df_hash_free(&write_folders_seen);
	df_array_free(&write_folders);
	dd_free(alloc, scratch, sizeof *scratch);
	return DD_OK;
}

size_t df_count_imports_in_group(const df_array* items)
{
	size_t result = 0;
	for (size_t i = 0; i < items->count; i++)
	{
		if (((const df_import_analysis_item*)df_array_at(items, i))->action == DF_IMPORT_ACTION_IMPORT)
		{
			result += 1;
		}
	}
	return result;
}

size_t df_count_imports(const df_import_analysis_result* items)
{
	size_t result = 0;
	for (size_t g = 0; g < items->groups.count; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&items->groups, g);
		result += df_count_imports_in_group(&grp->items);
	}
	return result;
}

size_t df_count_imports_in_collection(const df_import_analysis_result* items)
{
	size_t result = 0;
	for (size_t g = 0; g < items->groups.count; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&items->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			if (((const df_import_analysis_item*)df_array_at(&grp->items, i))->in_collection)
			{
				result += 1;
			}
		}
	}
	return result;
}

size_t df_count_import_collisions(const df_import_analysis_result* items)
{
	size_t result = 0;
	for (size_t g = 0; g < items->groups.count; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&items->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&grp->items, i);
			if (item->already_exists &&
			    (item->action == DF_IMPORT_ACTION_IMPORT || item->action == DF_IMPORT_ACTION_ALREADY_EXISTS))
			{
				result += 1;
			}
		}
	}
	return result;
}

size_t df_count_import_colliding_writes(const df_import_analysis_result* items)
{
	size_t result = 0;
	for (size_t g = 0; g < items->groups.count; g++)
	{
		const df_import_analysis_group* grp = (const df_import_analysis_group*)df_array_at(&items->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			const df_import_analysis_item* item = (const df_import_analysis_item*)df_array_at(&grp->items, i);
			if (item->already_exists && item->action == DF_IMPORT_ACTION_IMPORT)
			{
				result += 1;
			}
		}
	}
	return result;
}

bool df_calc_import_selected_source(const struct df_view_state* s, df_import_source* out)
{
	if (s != NULL && df_view_state_has_selection(s))
	{
		const df_item_set* sel = df_view_state_selected_items(s);
		memset(out, 0, sizeof *out);
		df_item_set_init(&out->items);
		(void)df_item_set_copy(&out->items, sel);

		char cnt_buf[DF_LINE_CAP];
		const dd_string cnt_str = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)df_item_set_count(sel), 0,
		                                           dd_slice_of(cnt_buf, sizeof cnt_buf));
		df_format1(df_tt(DF_T_SELECTED_ITEMS_FMT), cnt_str, dd_slice_of(out->text, sizeof out->text));
		out->selected = true;
		return true;
	}
	return false;
}

dd_status df_calc_import_sources(const df_import_source* selected_source, df_array* out_sources)
{
	if (selected_source != NULL)
	{
		df_import_source* slot = (df_import_source*)df_array_push(out_sources);
		if (slot != NULL)
		{
			*slot = *selected_source;
			df_item_set_init(&slot->items);
			(void)df_item_set_copy(&slot->items, &selected_source->items);
		}
	}

	char path_buf[DF_PATH_CAP];
	dd_string cam_roll = {NULL, 0};
	if (sys_known_folder_path(SYS_KNOWN_ONEDRIVE_CAMERA_ROLL, dd_slice_of(path_buf, sizeof path_buf), &cam_roll,
	                          NULL) == DD_OK &&
	    cam_roll.len > 0)
	{
		if (df_path_is_folder(cam_roll))
		{
			df_import_source* slot = (df_import_source*)df_array_push(out_sources);
			if (slot != NULL)
			{
				memset(slot, 0, sizeof *slot);
				df_item_set_init(&slot->items);
				df_text_copy(dd_slice_of(slot->text, sizeof slot->text), cam_roll);
				slot->path = df_intern(cam_roll);
			}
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
		df_array drives;
		df_array_init(&drives, sizeof(sys_drive));
		if (df_import_source_drives(drives_block, 5, &drives) == DD_OK)
		{
			for (size_t i = 0; i < drives.count; i++)
			{
				const sys_drive* d = (const sys_drive*)df_array_at(&drives, i);
				df_import_source* slot = (df_import_source*)df_array_push(out_sources);
				if (slot != NULL)
				{
					memset(slot, 0, sizeof *slot);
					df_item_set_init(&slot->items);
					df_describe_import_drive(d, drives_block, dd_slice_of(slot->text, sizeof slot->text));
					slot->path = df_intern(dd_block_string(drives_block, d->name));
				}
			}
		}
		df_array_free(&drives);
		dd_block_free(drives_block, df_alloc());
	}
	dd_arena_free(&scratch);

	df_array devices;
	df_array_init(&devices, sizeof(df_portable_device));
	(void)df_portable_devices(&devices);
	for (size_t i = 0; i < devices.count; i++)
	{
		const df_portable_device* dev = (const df_portable_device*)df_array_at(&devices, i);
		df_import_source* slot = (df_import_source*)df_array_push(out_sources);
		if (slot != NULL)
		{
			memset(slot, 0, sizeof *slot);
			df_item_set_init(&slot->items);
			if (dev->name.len == 0)
			{
				df_text_copy(dd_slice_of(slot->text, sizeof slot->text), df_tt(DF_T_IMPORT_DEVICE));
			}
			else
			{
				df_format1(df_tt(DF_T_IMPORT_DEVICE_FMT), dev->name, dd_slice_of(slot->text, sizeof slot->text));
			}
			slot->device = *dev;
		}
	}
	df_array_free(&devices);
	return DD_OK;
}

/* ---- Device staging ------------------------------------------------------------------------------------------ */

static dd_string usable_name(dd_string name, dd_slice_u8 out)
{
	size_t len = 0;
	for (size_t i = 0; i < name.len && len + 1 < out.len; i++)
	{
		const uint8_t c = name.p[i];
		const bool is_reserved = c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' ||
		                         c == '|' || c == '?' || c == '*';
		out.p[len++] = is_reserved ? '_' : c;
	}
	while (len > 0 && (out.p[len - 1] == '.' || out.p[len - 1] == ' '))
	{
		len -= 1;
	}
	if (len == 0)
	{
		if (out.len > 1)
		{
			out.p[0] = '_';
			out.p[1] = '\0';
			return (dd_string){out.p, 1};
		}
		return (dd_string){NULL, 0};
	}
	out.p[len] = '\0';
	const dd_string candidate = {out.p, len};
	if (!is_valid_file_name_local(candidate) && len + 1 < out.len)
	{
		memmove(out.p + 1, out.p, len + 1);
		out.p[0] = '_';
		len += 1;
	}
	return (dd_string){out.p, len};
}

dd_string df_device_staging_root(dd_slice_u8 out)
{
	char temp_buf[DF_PATH_CAP];
	dd_string temp_dir = {NULL, 0};
	if (sys_folder_path(SYS_FOLDER_TEMP, dd_slice_of(temp_buf, sizeof temp_buf), &temp_dir, NULL) != DD_OK)
	{
		return (dd_string){NULL, 0};
	}
	char sub_buf[DF_NAME_CAP];
	const dd_string sub = usable_name(df_cs("Diffractor import"), dd_slice_of(sub_buf, sizeof sub_buf));
	return path_combine(temp_dir, sub, out);
}

dd_string df_device_staging_folder(const df_portable_device* device, dd_slice_u8 out)
{
	char root_buf[DF_PATH_CAP];
	const dd_string root = df_device_staging_root(dd_slice_of(root_buf, sizeof root_buf));
	char pid_buf[32];
	const int pn = snprintf(pid_buf, sizeof pid_buf, "%" PRIu32, sys_process_id());
	if (pn <= 0)
	{
		return (dd_string){NULL, 0};
	}
	char pid_dir[DF_PATH_CAP];
	const dd_string base = path_combine(root, (dd_string){(const uint8_t*)pid_buf, (size_t)pn},
	                                    dd_slice_of(pid_dir, sizeof pid_dir));

	const dd_string name = (device != NULL && device->name.len > 0) ? device->name : df_tt(DF_T_IMPORT_DEVICE);
	const uint32_t crc = (device != NULL) ? df_crc32c((dd_view_u8){device->id.p, device->id.len}) : 0;
	char raw_dev[DF_NAME_CAP];
	const int dn = snprintf(raw_dev, sizeof raw_dev, "%.*s %08x", (int)name.len, (const char*)name.p, crc);
	if (dn <= 0)
	{
		return (dd_string){NULL, 0};
	}
	char clean_dev[DF_NAME_CAP];
	const dd_string dev_sub = usable_name((dd_string){(const uint8_t*)raw_dev, (size_t)dn},
	                                      dd_slice_of(clean_dev, sizeof clean_dev));
	return path_combine(base, dev_sub, out);
}

dd_string df_device_staging_lock_name(uint32_t process_id, dd_slice_u8 out)
{
	const int n = snprintf((char*)out.p, out.len, "Diffractor-import-%" PRIu32, process_id);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return (dd_string){NULL, 0};
	}
	for (size_t i = 0; i < (size_t)n; i++)
	{
		const uint8_t c = out.p[i];
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
		                c == '_' || c == '-';
		if (!ok)
		{
			out.p[i] = '-';
		}
	}
	return (dd_string){out.p, (size_t)n};
}

void df_clear_abandoned_device_staging(dd_string root)
{
	const uint32_t own = sys_process_id();
	sys_dir_iter it = {0};
	if (sys_dir_open(root, &it, NULL) != DD_OK)
	{
		return;
	}

	sys_dir_entry entries[32];
	char names_buf[4096];
	char lock_buf[128];
	char sub_buf[DF_PATH_CAP];

	for (;;)
	{
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){entries, 32}, dd_slice_of(names_buf, sizeof names_buf), &count, NULL) !=
		        DD_OK ||
		    count == 0)
		{
			break;
		}

		for (size_t i = 0; i < count; i++)
		{
			if (entries[i].info.kind != SYS_KIND_DIRECTORY)
			{
				continue;
			}
			const dd_string name = entries[i].name;
			bool is_instance = name.len > 0;
			for (size_t ni = 0; ni < name.len; ni++)
			{
				if (name.p[ni] < '0' || name.p[ni] > '9')
				{
					is_instance = false;
					break;
				}
			}
			const int64_t owner_val = is_instance ? txt_to_int64(name) : -1;
			is_instance = is_instance && owner_val >= 0 && owner_val <= UINT32_MAX;
			const uint32_t owner = (uint32_t)owner_val;

			if (is_instance && owner != own)
			{
				const dd_string lock_name = df_device_staging_lock_name(owner, dd_slice_of(lock_buf, sizeof lock_buf));
				sys_instance_lock lock = {0};
				bool already_running = false;
				if (sys_instance_lock_acquire(lock_name, &lock, &already_running, NULL) == DD_OK)
				{
					if (already_running)
					{
						continue;
					}
					sys_instance_unlock(&lock);
				}
			}

			const dd_string sub = path_combine(root, name, dd_slice_of(sub_buf, sizeof sub_buf));
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 4096);
			sys_transfer_result res = {0};
			(void)sys_delete_items((dd_view_string){&sub, 1}, SYS_DELETE_PERMANENT, NULL, &scratch, &res, NULL);
			dd_arena_free(&scratch);
		}
	}

	sys_dir_close(&it);
}

static void remove_staged_file(dd_string folder, dd_string name, const df_hash* wanted)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = path_combine(folder, name, dd_slice_of(path_buf, sizeof path_buf));
	if (wanted == NULL || !unique_paths_contains(wanted, path))
	{
		(void)sys_path_delete(path, NULL);
	}
}

static void remove_unwanted_staged(dd_string root_folder, const df_hash* wanted, dd_slice_u8 names_buf)
{
	df_array stack;
	df_array_init(&stack, sizeof(dd_string));
	dd_string* first = (dd_string*)df_array_push(&stack);
	if (first != NULL)
	{
		*first = df_intern(root_folder);
	}

	sys_dir_entry entries[64];
	while (stack.count > 0)
	{
		const dd_string folder = *(const dd_string*)df_array_last(&stack);
		df_array_remove(&stack, stack.count - 1);

		sys_dir_iter it = {0};
		if (sys_dir_open(folder, &it, NULL) != DD_OK)
		{
			continue;
		}

		for (;;)
		{
			size_t count = 0;
			if (sys_dir_next(&it, (sys_dir_entries){entries, 64}, names_buf, &count, NULL) != DD_OK || count == 0)
			{
				break;
			}
			for (size_t i = 0; i < count; i++)
			{
				if (entries[i].info.kind == SYS_KIND_DIRECTORY)
				{
					dd_string* slot = (dd_string*)df_array_push(&stack);
					if (slot != NULL)
					{
						*slot = path_combine_intern(folder, entries[i].name);
					}
				}
				else if (entries[i].info.kind == SYS_KIND_FILE)
				{
					remove_staged_file(folder, entries[i].name, wanted);
				}
			}
		}

		sys_dir_close(&it);
	}

	df_array_free(&stack);
}

void df_device_staging_init(df_device_staging* s)
{
	memset(s, 0, sizeof *s);
	df_array_init(&s->unreadable, sizeof(dd_string));
}

void df_device_staging_free(df_device_staging* s)
{
	df_array_free(&s->unreadable);
}

typedef struct device_staging_scratch
{
	char folder[DF_PATH_CAP];
	char path[DF_PATH_CAP];
	char names[8192];
} device_staging_scratch;

/* Where a device file is staged: its device folders kept beneath staging. Empty where the path will not fit, since
   one cut short would name another folder, or another file's place. */
static dd_string device_staging_path(dd_string staging, const df_portable_file* file, device_staging_scratch* work)
{
	const dd_slice_u8 folder_out = dd_slice_of(work->folder, sizeof work->folder);
	const dd_slice_u8 path_out = dd_slice_of(work->path, sizeof work->path);
	char name_buf[DF_NAME_CAP];
	dd_string folder = df_text_copy(folder_out, staging);
	bool fits = folder.len == staging.len;

	const size_t part_count = fits ? txt_str_split_count(file->folder, false, txt_str_is_slash) : 0;
	if (part_count > 0)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 1024);
		dd_string* parts = (dd_string*)dd_arena_alloc(&scratch, part_count * sizeof(dd_string), _Alignof(dd_string));
		size_t actual = 0;
		fits = parts != NULL && txt_str_split(file->folder, false, txt_str_is_slash,
		                                      (dd_slice_string){parts, part_count}, &actual) == DD_OK;
		for (size_t p = 0; fits && p < actual; p++)
		{
			const dd_string clean = usable_name(parts[p], dd_slice_of(name_buf, sizeof name_buf));
			const dd_string joined = path_combine(folder, clean, path_out);
			fits = joined.len > 0;
			if (fits)
			{
				folder = df_text_copy(folder_out, joined);
			}
		}
		dd_arena_free(&scratch);
	}
	if (!fits)
	{
		return df_string_empty();
	}

	const dd_string clean_name = usable_name(file->name, dd_slice_of(name_buf, sizeof name_buf));
	const dd_string path = path_combine(folder, clean_name, path_out);
	return path.len > 0 ? df_intern(path) : df_string_empty();
}

df_device_staging df_stage_device_files(df_portable_file_view files, const df_item_import_set* previous_imported,
                                        dd_string staging, df_device_copier_fn* copy, void* copy_ctx)
{
	df_device_staging result;
	df_device_staging_init(&result);
	const dd_allocator* alloc = df_alloc();
	device_staging_scratch* const work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		result.stopped = DD_NO_MEMORY;
		return result;
	}

	df_array copies;
	df_array_init(&copies, sizeof(df_portable_copy));
	df_hash wanted;
	df_hash_init(&wanted);
	uint64_t needed = 0;

	for (size_t i = 0; i < files.len; i++)
	{
		const df_portable_file* file = &files.p[i];
		const dd_string path = device_staging_path(staging, file, work);
		if (path.len == 0)
		{
			dd_string* slot = (dd_string*)df_array_push(&result.unreadable);
			if (slot != NULL)
			{
				*slot = file->name;
			}
			df_log(df_cs("df_stage_device_files"), df_cs("A device file's staging path is too long"));
			continue;
		}

		const df_item_import probe = {sys_path_file_name(path), (int64_t)file->modified, file->size, 0};
		if (file->modified != 0 && previous_imported != NULL && df_item_import_set_contains(previous_imported, &probe))
		{
			result.previously_imported += 1;
			continue;
		}

		unique_paths_add(&wanted, path);
		sys_file_info staged;
		if (sys_path_info(path, &staged, NULL) == DD_OK && staged.kind == SYS_KIND_FILE)
		{
			if (staged.size == file->size && file->modified != 0 && staged.modified == (int64_t)file->modified)
			{
				result.staged += 1;
				continue;
			}
			(void)sys_path_delete(path, NULL);
		}

		df_portable_copy* c = (df_portable_copy*)df_array_push(&copies);
		if (c != NULL)
		{
			c->id = file->id;
			c->destination = path;
			c->modified = file->modified;
			c->created = file->created;
		}
		needed += file->size;
	}

	remove_unwanted_staged(staging, &wanted, dd_slice_of(work->names, sizeof work->names));

	if (copies.count > 0 && copy != NULL)
	{
		const uint64_t spare = UINT64_C(512) * 1024 * 1024;
		const dd_slice_u8 probe_buf = dd_slice_of(work->path, sizeof work->path);
		dd_string probe = df_text_copy(probe_buf, staging);
		sys_file_info pinfo;
		while (sys_path_info(probe, &pinfo, NULL) != DD_OK)
		{
			const dd_string parent = path_parent_folder(probe);
			if (parent.len == 0 || dd_string_eq(parent, probe))
			{
				break;
			}
			probe = df_text_copy(probe_buf, parent);
		}

		uint64_t avail = 0;
		uint64_t total = 0;
		if (sys_volume_space(probe, &avail, &total, NULL) == DD_OK && avail < needed + spare)
		{
			result.short_of_space = needed + spare - avail;
			df_hash_free(&wanted);
			df_array_free(&copies);
			dd_free(alloc, work, sizeof *work);
			return result;
		}

		df_portable_copy_result copied = copy(copy_ctx,
		                                      (df_portable_copy_view){(const df_portable_copy*)copies.p, copies.count});
		result.staged += copied.copied.count;
		switch (copied.stopped.code)
		{
		case DF_FILE_OP_OK: result.stopped = DD_OK; break;
		case DF_FILE_OP_CANCELLED: result.stopped = DD_CANCELLED; break;
		case DF_FILE_OP_FAILED: result.stopped = DD_IO; break;
		}

		for (size_t i = 0; i < copied.unreadable.count; i++)
		{
			const df_portable_unreadable* u = (const df_portable_unreadable*)df_array_at(&copied.unreadable, i);
			if (u->index < copies.count)
			{
				const df_portable_copy* c = (const df_portable_copy*)df_array_at(&copies, u->index);
				dd_string* slot = (dd_string*)df_array_push(&result.unreadable);
				if (slot != NULL)
				{
					*slot = sys_path_file_name(c->destination);
				}
			}
			if (u->message[0] != '\0')
			{
				df_log(df_cs("df_stage_device_files"), dd_string_cstr(u->message));
			}
		}

		df_portable_copy_result_free(&copied);
	}

	df_hash_free(&wanted);
	df_array_free(&copies);
	dd_free(alloc, work, sizeof *work);
	return result;
}

dd_status df_import_source_drives(const dd_block* drives_block, size_t max, df_array* out_drives)
{
	size_t count = 0;
	const sys_drive* entries = sys_drives_entries(drives_block, &count);
	if (entries == NULL)
	{
		return DD_OK;
	}

	for (size_t i = 0; i < count; i++)
	{
		if (out_drives->count >= max)
		{
			break;
		}
		if (entries[i].type == SYS_DRIVE_REMOVABLE && entries[i].capacity > 0)
		{
			sys_drive* slot = (sys_drive*)df_array_push(out_drives);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = entries[i];
		}
	}
	return DD_OK;
}

dd_string df_describe_import_drive(const sys_drive* d, const dd_block* drives_block, dd_slice_u8 out)
{
	const dd_string name = dd_block_string(drives_block, d->name);
	const dd_string vol_name = dd_block_string(drives_block, d->vol_name);
	char used_buf[64];
	const dd_string used_str = df_format1(df_cs("{}"), dd_string_cstr(""), dd_slice_of(used_buf, sizeof used_buf));
	(void)used_str;

	/* Format used bytes via df_format with df_arg_size */
	const df_fmt_arg arg = df_arg_size(d->used);
	const dd_string used = df_format(df_cs("{}"), (df_fmt_args){&arg, 1}, dd_slice_of(used_buf, sizeof used_buf));

	const dd_string folder_name = sys_path_file_name(name);
	const bool named_for_label = vol_name.len > 0 && df_text_ieq(folder_name, vol_name);

	const int n = named_for_label
	                  ? snprintf((char*)out.p, out.len, "%.*s %.*s", (int)name.len, (const char*)name.p, (int)used.len,
	                             (const char*)used.p)
	                  : snprintf((char*)out.p, out.len, "%.*s %.*s %.*s", (int)name.len, (const char*)name.p,
	                             (int)vol_name.len, (const char*)vol_name.p, (int)used.len, (const char*)used.p);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return (dd_string){NULL, 0};
	}
	return (dd_string){out.p, (size_t)n};
}

/* ---- Sync planning and execution ----------------------------------------------------------------------------- */

static const uint64_t DF_SYNC_SAME_TIME_TICKS = UINT64_C(2) * 10000000;

df_sync_action df_calc_sync_action(bool local_exists, bool remote_exists, int64_t local_modified,
                                   int64_t remote_modified, uint64_t local_size, uint64_t remote_size,
                                   bool sync_local_remote, bool sync_remote_local, bool sync_delete_local,
                                   bool sync_delete_remote)
{
	if (local_exists && remote_exists)
	{
		const uint64_t lm = (uint64_t)local_modified;
		const uint64_t rm = (uint64_t)remote_modified;
		const uint64_t diff = lm > rm ? lm - rm : rm - lm;
		const bool same_time = diff <= DF_SYNC_SAME_TIME_TICKS;

		if (!same_time && lm > rm && sync_local_remote)
		{
			return DF_SYNC_COPY_REMOTE;
		}
		if (!same_time && rm > lm && sync_remote_local)
		{
			return DF_SYNC_COPY_LOCAL;
		}
		if (same_time && local_size != remote_size && (sync_local_remote || sync_remote_local))
		{
			return DF_SYNC_CONFLICT;
		}
	}
	else if (local_exists)
	{
		if (sync_local_remote)
		{
			return DF_SYNC_COPY_REMOTE;
		}
		if (sync_delete_local)
		{
			return DF_SYNC_DELETE_LOCAL;
		}
	}
	else if (remote_exists)
	{
		if (sync_remote_local)
		{
			return DF_SYNC_COPY_LOCAL;
		}
		if (sync_delete_remote)
		{
			return DF_SYNC_DELETE_REMOTE;
		}
	}

	return DF_SYNC_NONE;
}

void df_sync_analysis_result_init(df_sync_analysis_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->groups, sizeof(df_sync_analysis_group));
	df_array_init(&r->local_roots, sizeof(dd_string));
	r->valid = true;
	r->reason = DF_SYNC_INVALID_NONE;
}

void df_sync_analysis_result_free(df_sync_analysis_result* r)
{
	df_array_free(&r->local_roots);
	for (size_t g = 0; g < r->groups.count; g++)
	{
		df_sync_analysis_group* grp = (df_sync_analysis_group*)df_array_at(&r->groups, g);
		df_array_free(&grp->items);
	}
	df_array_free(&r->groups);
}

dd_string df_sync_invalid_message(const df_sync_analysis_result* analysis, dd_slice_u8 out)
{
	if (analysis->valid)
	{
		if (out.len > 0)
		{
			out.p[0] = '\0';
		}
		return (dd_string){NULL, 0};
	}

	switch (analysis->reason)
	{
	case DF_SYNC_INVALID_FOLDER_UNREADABLE:
		return df_format1(df_tt(DF_T_SCAN_INCOMPLETE_FMT), analysis->invalid_folder, out);
	case DF_SYNC_INVALID_EMPTY_PATHS:
	case DF_SYNC_INVALID_OVERLAPPING_PATHS:
	case DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT: return df_text_copy(out, df_tt(DF_T_ERROR_INVALID_PATH));
	case DF_SYNC_INVALID_NONE: break;
	}
	return df_text_copy(out, df_cs("Cannot continue"));
}

uint32_t df_count_sync_actions(const df_sync_analysis_result* analysis)
{
	uint32_t count = 0;
	for (size_t g = 0; g < analysis->groups.count; g++)
	{
		const df_sync_analysis_group* grp = (const df_sync_analysis_group*)df_array_at(&analysis->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			const df_sync_action action = ((const df_sync_analysis_item*)df_array_at(&grp->items, i))->action;
			if (action != DF_SYNC_NONE && action != DF_SYNC_CONFLICT)
			{
				count += 1;
			}
		}
	}
	return count;
}

uint32_t df_count_sync_actions_of(const df_sync_analysis_result* analysis, df_sync_action action)
{
	uint32_t count = 0;
	for (size_t g = 0; g < analysis->groups.count; g++)
	{
		const df_sync_analysis_group* grp = (const df_sync_analysis_group*)df_array_at(&analysis->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			if (((const df_sync_analysis_item*)df_array_at(&grp->items, i))->action == action)
			{
				count += 1;
			}
		}
	}
	return count;
}

static bool collection_takes_subfolders_view(const df_index_roots* roots, dd_view_string without_subfolders,
                                             dd_string folder)
{
	df_array arr;
	df_array_init(&arr, sizeof(dd_string));
	for (size_t i = 0; i < without_subfolders.len; i++)
	{
		dd_string* slot = (dd_string*)df_array_push(&arr);
		if (slot != NULL)
		{
			*slot = without_subfolders.p[i];
		}
	}
	const bool res = df_collection_takes_subfolders(roots, &arr, folder);
	df_array_free(&arr);
	return res;
}

static bool collection_includes_folder_view(const df_index_roots* roots, dd_view_string without_subfolders,
                                            dd_string folder)
{
	df_array arr;
	df_array_init(&arr, sizeof(dd_string));
	for (size_t i = 0; i < without_subfolders.len; i++)
	{
		dd_string* slot = (dd_string*)df_array_push(&arr);
		if (slot != NULL)
		{
			*slot = without_subfolders.p[i];
		}
	}
	const bool res = df_collection_includes_folder(roots, &arr, folder);
	df_array_free(&arr);
	return res;
}

static df_sync_analysis_item* sync_find_or_add_item(df_sync_analysis_result* r, dd_string relative, dd_string name)
{
	df_sync_analysis_group* grp = NULL;
	for (size_t g = 0; g < r->groups.count; g++)
	{
		df_sync_analysis_group* cand = (df_sync_analysis_group*)df_array_at(&r->groups, g);
		if (compare_path_key(cand->relative, relative) == 0)
		{
			grp = cand;
			break;
		}
	}
	if (grp == NULL)
	{
		grp = (df_sync_analysis_group*)df_array_push(&r->groups);
		if (grp == NULL)
		{
			return NULL;
		}
		grp->relative = df_intern(relative);
		df_array_init(&grp->items, sizeof(df_sync_analysis_item));
	}

	for (size_t i = 0; i < grp->items.count; i++)
	{
		df_sync_analysis_item* cand = (df_sync_analysis_item*)df_array_at(&grp->items, i);
		if (compare_path_key(cand->name, name) == 0)
		{
			return cand;
		}
	}
	df_sync_analysis_item* item = (df_sync_analysis_item*)df_array_push(&grp->items);
	if (item != NULL)
	{
		memset(item, 0, sizeof *item);
		item->name = df_intern(name);
	}
	return item;
}

typedef struct df_sync_folder_entry
{
	dd_string path;
	dd_string root;
	dd_string relative;
} df_sync_folder_entry;

typedef struct df_sync_rel_claim
{
	dd_string relative;
	dd_string root;
	bool ambiguous;
} df_sync_rel_claim;

static dd_string relative_combine_str(dd_string relative, dd_string name)
{
	if (relative.len == 0)
	{
		return df_intern(name);
	}
	return path_combine_intern(relative, name);
}

static bool relative_folder_of(dd_string root, dd_string path, dd_slice_u8 out, dd_string* rel)
{
	if (compare_path_key(root, path) == 0)
	{
		*rel = df_cs("");
		return true;
	}
	if (!path_contains_local(root, path) || path.len <= root.len)
	{
		return false;
	}
	dd_string sub = {path.p + root.len, path.len - root.len};
	while (sub.len > 0 && (sub.p[0] == '\\' || sub.p[0] == '/'))
	{
		sub.p += 1;
		sub.len -= 1;
	}
	*rel = df_text_copy(out, sub);
	return true;
}

static bool view_string_contains(dd_view_string list, dd_string path)
{
	for (size_t i = 0; i < list.len; i++)
	{
		if (compare_path_key(list.p[i], path) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool sync_missing(dd_string root, dd_string path);
static bool sync_missing_locally(const df_array* roots, dd_string relative, dd_string name);

dd_status df_sync_analysis(const df_index_roots* local_roots, dd_string remote_path, bool sync_local_remote,
                           bool sync_remote_local, bool sync_delete_local, bool sync_delete_remote,
                           const df_cancel* cancel, uint32_t cancel_gen, dd_view_string without_subfolders,
                           df_sync_analysis_result* out)
{
	out->valid = true;
	out->reason = DF_SYNC_INVALID_NONE;

	if (remote_path.len == 0 || local_roots == NULL || local_roots->folders.count == 0)
	{
		out->valid = false;
		out->reason = DF_SYNC_INVALID_EMPTY_PATHS;
		return DD_OK;
	}

	for (size_t i = 0; i < local_roots->folders.count; i++)
	{
		const dd_string lr = *(const dd_string*)df_array_at(&local_roots->folders, i);
		if (path_contains_local(lr, remote_path) || path_contains_local(remote_path, lr))
		{
			out->valid = false;
			out->reason = DF_SYNC_INVALID_OVERLAPPING_PATHS;
			out->invalid_folder = df_intern(remote_path);
			return DD_OK;
		}
	}

	if (sync_delete_remote && df_array_copy(&out->local_roots, &local_roots->folders) != DD_OK)
	{
		out->valid = false;
		return DD_NO_MEMORY;
	}
	bool complete = true;
	df_array rel_claims;
	df_array_init(&rel_claims, sizeof(df_sync_rel_claim));
	df_array excl_rel_roots;
	df_array_init(&excl_rel_roots, sizeof(df_sync_rel_claim));

	char names_buf[8192];
	for (size_t r = 0; r < local_roots->folders.count; r++)
	{
		const dd_string root = *(const dd_string*)df_array_at(&local_roots->folders, r);
		for (size_t e = 0; e < local_roots->excludes.count; e++)
		{
			const dd_string excl = *(const dd_string*)df_array_at(&local_roots->excludes, e);
			dd_string rel = {NULL, 0};
			if (relative_folder_of(root, excl, dd_slice_of(names_buf, DF_PATH_CAP), &rel))
			{
				df_sync_rel_claim* cl = (df_sync_rel_claim*)df_array_push(&excl_rel_roots);
				complete = complete && cl != NULL;
				if (cl != NULL)
				{
					cl->relative = df_intern(rel);
					cl->root = root;
					cl->ambiguous = true;
				}
			}
		}
	}

	df_array local_stack;
	df_array_init(&local_stack, sizeof(df_sync_folder_entry));
	for (size_t i = 0; i < local_roots->folders.count; i++)
	{
		const dd_string f = *(const dd_string*)df_array_at(&local_roots->folders, i);
		df_sync_folder_entry* e = (df_sync_folder_entry*)df_array_push(&local_stack);
		complete = complete && e != NULL;
		if (e != NULL)
		{
			e->path = f;
			e->root = f;
			e->relative = df_cs("");
		}
	}

	sys_dir_entry dir_entries[16];
	const bool show_hidden = df_setting()->show_hidden;

	while (complete && local_stack.count > 0)
	{
		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			df_sync_analysis_result_free(out);
			df_sync_analysis_result_init(out);
			out->valid = false;
			df_array_free(&local_stack);
			df_array_free(&excl_rel_roots);
			df_array_free(&rel_claims);
			return DD_OK;
		}

		const df_sync_folder_entry folder = *(const df_sync_folder_entry*)df_array_last(&local_stack);
		df_array_remove(&local_stack, local_stack.count - 1);

		if (df_is_excluded(local_roots, folder.path))
		{
			continue;
		}

		sys_dir_iter it = {0};
		if (sys_dir_open(folder.path, &it, NULL) != DD_OK)
		{
			df_sync_analysis_result_free(out);
			df_sync_analysis_result_init(out);
			out->valid = false;
			out->reason = DF_SYNC_INVALID_FOLDER_UNREADABLE;
			out->invalid_folder = df_intern(folder.path);
			df_array_free(&local_stack);
			df_array_free(&excl_rel_roots);
			df_array_free(&rel_claims);
			return DD_OK;
		}

		const bool leaves_out_subfolders = compare_path_key(folder.path, folder.root) == 0 &&
		                                   view_string_contains(without_subfolders, folder.path) &&
		                                   !collection_takes_subfolders_view(local_roots, without_subfolders,
		                                                                     folder.path);

		for (;;)
		{
			size_t count = 0;
			if (sys_dir_next(&it, (sys_dir_entries){dir_entries, 16}, dd_slice_of(names_buf, sizeof names_buf), &count,
			                 NULL) != DD_OK)
			{
				sys_dir_close(&it);
				df_array_free(&local_stack);
				df_array_free(&excl_rel_roots);
				df_array_free(&rel_claims);
				out->valid = false;
				out->reason = DF_SYNC_INVALID_FOLDER_UNREADABLE;
				out->invalid_folder = df_intern(folder.path);
				return DD_OK;
			}
			if (count == 0)
			{
				break;
			}
			for (size_t i = 0; i < count; i++)
			{
				const sys_dir_entry* e = &dir_entries[i];
				if (!show_hidden && (e->info.attributes & SYS_ATTR_HIDDEN) != 0)
				{
					continue;
				}
				if (e->info.kind == SYS_KIND_FILE)
				{
					df_sync_analysis_item* item = sync_find_or_add_item(out, folder.relative, e->name);
					complete = complete && item != NULL;
					if (item != NULL)
					{
						if (item->local_path.len > 0 && compare_path_key(item->local_root, folder.root) != 0)
						{
							sys_dir_close(&it);
							df_sync_analysis_result_free(out);
							df_sync_analysis_result_init(out);
							out->valid = false;
							out->reason = DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT;
							out->invalid_folder = df_intern(folder.path);
							df_array_free(&local_stack);
							df_array_free(&excl_rel_roots);
							df_array_free(&rel_claims);
							return DD_OK;
						}
						item->local_path = path_combine_intern(folder.path, e->name);
						item->local_fi = e->info;
						item->local_exists = true;
						item->local_root = folder.root;
					}
				}
				else if (e->info.kind == SYS_KIND_DIRECTORY)
				{
					const dd_string rel = relative_combine_str(folder.relative, e->name);
					if (leaves_out_subfolders)
					{
						df_sync_rel_claim* cl = (df_sync_rel_claim*)df_array_push(&excl_rel_roots);
						complete = complete && cl != NULL;
						if (cl != NULL)
						{
							cl->relative = rel;
							cl->root = folder.root;
							cl->ambiguous = true;
						}
						continue;
					}

					const dd_string sub_path = path_combine_intern(folder.path, e->name);
					df_sync_folder_entry* sub = (df_sync_folder_entry*)df_array_push(&local_stack);
					complete = complete && sub != NULL && sub_path.len > 0 && rel.len > 0;
					if (sub != NULL)
					{
						sub->path = sub_path;
						sub->root = folder.root;
						sub->relative = rel;
					}

					if (!df_is_excluded(local_roots, sub_path))
					{
						bool found_claim = false;
						for (size_t c = 0; c < rel_claims.count; c++)
						{
							df_sync_rel_claim* cl = (df_sync_rel_claim*)df_array_at(&rel_claims, c);
							if (compare_path_key(cl->relative, rel) == 0)
							{
								if (compare_path_key(cl->root, folder.root) != 0)
								{
									cl->ambiguous = true;
								}
								found_claim = true;
								break;
							}
						}
						if (!found_claim)
						{
							df_sync_rel_claim* cl = (df_sync_rel_claim*)df_array_push(&rel_claims);
							complete = complete && cl != NULL;
							if (cl != NULL)
							{
								cl->relative = rel;
								cl->root = folder.root;
								cl->ambiguous = false;
							}
						}
					}
				}
			}
		}

		sys_dir_close(&it);
	}
	df_array_free(&local_stack);

	df_array remote_stack;
	df_array_init(&remote_stack, sizeof(df_sync_folder_entry));
	{
		df_sync_folder_entry* e = (df_sync_folder_entry*)df_array_push(&remote_stack);
		complete = complete && e != NULL;
		if (e != NULL)
		{
			e->path = df_intern(remote_path);
			e->root = df_intern(remote_path);
			e->relative = df_cs("");
		}
	}

	while (complete && remote_stack.count > 0)
	{
		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			df_sync_analysis_result_free(out);
			df_sync_analysis_result_init(out);
			out->valid = false;
			df_array_free(&remote_stack);
			df_array_free(&excl_rel_roots);
			df_array_free(&rel_claims);
			return DD_OK;
		}

		const df_sync_folder_entry folder = *(const df_sync_folder_entry*)df_array_last(&remote_stack);
		df_array_remove(&remote_stack, remote_stack.count - 1);

		bool has_excl = false;
		for (size_t e = 0; e < excl_rel_roots.count; e++)
		{
			const df_sync_rel_claim* cl = (const df_sync_rel_claim*)df_array_at(&excl_rel_roots, e);
			if (compare_path_key(cl->relative, folder.relative) == 0)
			{
				has_excl = true;
				break;
			}
		}
		bool has_incl = false;
		if (has_excl)
		{
			for (size_t c = 0; c < rel_claims.count; c++)
			{
				const df_sync_rel_claim* cl = (const df_sync_rel_claim*)df_array_at(&rel_claims, c);
				if (compare_path_key(cl->relative, folder.relative) == 0)
				{
					has_incl = true;
					break;
				}
			}
		}
		if (has_excl && has_incl)
		{
			df_sync_analysis_result_free(out);
			df_sync_analysis_result_init(out);
			out->valid = false;
			out->reason = DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT;
			out->invalid_folder = df_intern(folder.path);
			df_array_free(&remote_stack);
			df_array_free(&excl_rel_roots);
			df_array_free(&rel_claims);
			return DD_OK;
		}
		const bool skip_remote = has_excl;

		dd_string counterpart = {NULL, 0};
		for (size_t c = 0; c < rel_claims.count; c++)
		{
			const df_sync_rel_claim* cl = (const df_sync_rel_claim*)df_array_at(&rel_claims, c);
			if (compare_path_key(cl->relative, folder.relative) == 0 && !cl->ambiguous)
			{
				counterpart = path_combine_intern(cl->root, folder.relative);
				break;
			}
		}
		if (counterpart.len == 0 && local_roots->folders.count == 1)
		{
			counterpart = path_combine_intern(*(const dd_string*)df_array_at(&local_roots->folders, 0),
			                                  folder.relative);
		}

		const bool counterpart_left_out = counterpart.len > 0 &&
		                                  (df_is_excluded(local_roots, counterpart) ||
		                                   (without_subfolders.len > 0 &&
		                                    !collection_includes_folder_view(local_roots, without_subfolders,
		                                                                     counterpart)));

		if (!skip_remote && !df_is_excluded(local_roots, folder.path) && !counterpart_left_out)
		{
			sys_dir_iter it = {0};
			if (sys_dir_open(folder.path, &it, NULL) != DD_OK)
			{
				df_sync_analysis_result_free(out);
				df_sync_analysis_result_init(out);
				out->valid = false;
				out->reason = DF_SYNC_INVALID_FOLDER_UNREADABLE;
				out->invalid_folder = df_intern(folder.path);
				df_array_free(&remote_stack);
				df_array_free(&excl_rel_roots);
				df_array_free(&rel_claims);
				return DD_OK;
			}

			for (;;)
			{
				size_t count = 0;
				if (sys_dir_next(&it, (sys_dir_entries){dir_entries, 16}, dd_slice_of(names_buf, sizeof names_buf),
				                 &count, NULL) != DD_OK)
				{
					sys_dir_close(&it);
					df_array_free(&remote_stack);
					df_array_free(&excl_rel_roots);
					df_array_free(&rel_claims);
					out->valid = false;
					out->reason = DF_SYNC_INVALID_FOLDER_UNREADABLE;
					out->invalid_folder = folder.path;
					return DD_OK;
				}
				if (count == 0)
				{
					break;
				}
				for (size_t i = 0; i < count; i++)
				{
					const sys_dir_entry* e = &dir_entries[i];
					if (!show_hidden && (e->info.attributes & SYS_ATTR_HIDDEN) != 0)
					{
						continue;
					}
					if (e->info.kind == SYS_KIND_FILE)
					{
						df_sync_analysis_item* item = sync_find_or_add_item(out, folder.relative, e->name);
						complete = complete && item != NULL;
						if (item != NULL)
						{
							item->remote_path = path_combine_intern(folder.path, e->name);
							item->remote_fi = e->info;
							item->remote_exists = true;
							item->remote_root = folder.root;
						}
					}
					else if (e->info.kind == SYS_KIND_DIRECTORY)
					{
						df_sync_folder_entry* sub = (df_sync_folder_entry*)df_array_push(&remote_stack);
						complete = complete && sub != NULL;
						if (sub != NULL)
						{
							sub->path = path_combine_intern(folder.path, e->name);
							sub->root = folder.root;
							sub->relative = relative_combine_str(folder.relative, e->name);
							complete = complete && sub->path.len > 0 && sub->relative.len > 0;
						}
					}
				}
			}

			sys_dir_close(&it);
		}
	}
	df_array_free(&remote_stack);

	if (!complete)
	{
		df_array_free(&excl_rel_roots);
		df_array_free(&rel_claims);
		out->valid = false;
		return DD_NO_MEMORY;
	}

	for (size_t g = 0; g < out->groups.count; g++)
	{
		df_sync_analysis_group* grp = (df_sync_analysis_group*)df_array_at(&out->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			if (cancel != NULL && df_cancelled(cancel, cancel_gen))
			{
				df_sync_analysis_result_free(out);
				df_sync_analysis_result_init(out);
				out->valid = false;
				df_array_free(&excl_rel_roots);
				df_array_free(&rel_claims);
				return DD_OK;
			}

			df_sync_analysis_item* item = (df_sync_analysis_item*)df_array_at(&grp->items, i);
			if (item->local_root.len == 0)
			{
				for (size_t c = 0; c < rel_claims.count; c++)
				{
					const df_sync_rel_claim* cl = (const df_sync_rel_claim*)df_array_at(&rel_claims, c);
					if (compare_path_key(cl->relative, grp->relative) == 0 && !cl->ambiguous)
					{
						item->local_root = cl->root;
						break;
					}
				}
				if (item->local_root.len == 0 && local_roots->folders.count == 1)
				{
					item->local_root = *(const dd_string*)df_array_at(&local_roots->folders, 0);
				}
			}

			const df_sync_action action = df_calc_sync_action(item->local_exists, item->remote_exists,
			                                                  item->local_fi.modified, item->remote_fi.modified,
			                                                  item->local_fi.size, item->remote_fi.size,
			                                                  sync_local_remote, sync_remote_local, sync_delete_local,
			                                                  sync_delete_remote);

			if (item->local_root.len == 0 && action == DF_SYNC_COPY_LOCAL)
			{
				df_sync_analysis_result_free(out);
				df_sync_analysis_result_init(out);
				out->valid = false;
				out->reason = DF_SYNC_INVALID_AMBIGUOUS_LOCAL_ROOT;
				df_array_free(&excl_rel_roots);
				df_array_free(&rel_claims);
				return DD_OK;
			}

			if (item->remote_root.len == 0)
			{
				item->remote_root = df_intern(remote_path);
			}
			if (!item->local_exists && item->local_root.len > 0)
			{
				const dd_string lf = path_combine_intern(item->local_root, grp->relative);
				if (lf.len)
				{
					item->local_path = path_combine_intern(lf, item->name);
				}
			}
			if (!item->remote_exists)
			{
				const dd_string rf = path_combine_intern(item->remote_root, grp->relative);
				if (rf.len)
				{
					item->remote_path = path_combine_intern(rf, item->name);
				}
			}
			if (!item->name.len || !item->remote_path.len || (item->local_root.len && !item->local_path.len))
			{
				out->valid = false;
				df_array_free(&excl_rel_roots);
				df_array_free(&rel_claims);
				return DD_TOO_LARGE;
			}

			item->action = action;

			if (action == DF_SYNC_DELETE_LOCAL)
			{
				item->has_delete_crc = sync_missing(item->remote_root, item->remote_path) &&
				                       df_file_crc32_checked(item->local_path, cancel, cancel_gen, &item->delete_crc);
			}
			else if (action == DF_SYNC_DELETE_REMOTE)
			{
				item->has_delete_crc = sync_missing_locally(&out->local_roots, grp->relative, item->name) &&
				                       df_file_crc32_checked(item->remote_path, cancel, cancel_gen, &item->delete_crc);
			}
			if ((action == DF_SYNC_DELETE_LOCAL || action == DF_SYNC_DELETE_REMOTE) && !item->has_delete_crc)
			{
				item->action = DF_SYNC_CONFLICT;
			}
		}
	}

	df_array_free(&excl_rel_roots);
	df_array_free(&rel_claims);
	return DD_OK;
}

void df_sync_run_result_init(df_sync_run_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->folders_changed, sizeof(dd_string));
}

void df_sync_run_result_free(df_sync_run_result* r)
{
	df_array_free(&r->folders_changed);
}

static bool sync_missing(dd_string root, dd_string path)
{
	sys_file_info info;
	return root.len > 0 && path.len > 0 && sys_path_info(root, &info, NULL) == DD_OK &&
	       info.kind == SYS_KIND_DIRECTORY && sys_path_info(path, &info, NULL) == DD_NOT_FOUND;
}

static bool sync_missing_locally(const df_array* roots, dd_string relative, dd_string name)
{
	char folder_buf[DF_PATH_CAP], path_buf[DF_PATH_CAP];
	for (size_t i = 0; i < roots->count; ++i)
	{
		const dd_string root = *(const dd_string*)df_array_at(roots, i);
		const dd_string folder = path_combine(root, relative, dd_slice_of(folder_buf, sizeof folder_buf));
		if (!folder.len || !sync_missing(root, path_combine(folder, name, dd_slice_of(path_buf, sizeof path_buf))))
		{
			return false;
		}
	}
	return roots->count > 0;
}

dd_status df_sync_copy(const df_status_sink* status, const df_sync_analysis_result* analysis_result,
                       const df_cancel* cancel, uint32_t cancel_gen, df_sync_run_result* out)
{
	if (!analysis_result->valid)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_hash changed_seen;
	df_hash_init(&changed_seen);

	for (size_t g = 0; g < analysis_result->groups.count; g++)
	{
		const df_sync_analysis_group* grp = (const df_sync_analysis_group*)df_array_at(&analysis_result->groups, g);
		for (size_t i = 0; i < grp->items.count; i++)
		{
			const df_sync_analysis_item* f = (const df_sync_analysis_item*)df_array_at(&grp->items, i);
			const dd_string local_path = f->local_path;
			const dd_string remote_path = f->remote_path;
			const df_sync_action action = f->action;

			LD_CHECK(remote_path.len > 0);
			LD_CHECK(local_path.len > 0 || action == DF_SYNC_NONE || action == DF_SYNC_CONFLICT ||
			         action == DF_SYNC_DELETE_REMOTE);

			const dd_string name = local_path.len == 0 ? sys_path_file_name(remote_path)
			                                           : sys_path_file_name(local_path);

			if (action == DF_SYNC_NONE || action == DF_SYNC_CONFLICT)
			{
				status->end_item(status->ctx, name, DF_ITEM_IGNORE);
				continue;
			}

			status->start_item(status->ctx, name);

			if (cancel != NULL && df_cancelled(cancel, cancel_gen))
			{
				status->end_item(status->ctx, name, DF_ITEM_CANCEL);
				continue;
			}

			const bool src_ok = action == DF_SYNC_COPY_LOCAL
			                        ? df_unchanged_since_analysis(remote_path, f->remote_fi.modified, f->remote_fi.size)
			                        : action != DF_SYNC_COPY_REMOTE ||
			                              df_unchanged_since_analysis(local_path, f->local_fi.modified,
			                                                          f->local_fi.size);

			bool dst_ok = true;
			if (action == DF_SYNC_COPY_LOCAL && f->local_exists)
			{
				dst_ok = df_unchanged_since_analysis(local_path, f->local_fi.modified, f->local_fi.size);
			}
			else if (action == DF_SYNC_COPY_REMOTE && f->remote_exists)
			{
				dst_ok = df_unchanged_since_analysis(remote_path, f->remote_fi.modified, f->remote_fi.size);
			}

			switch (action)
			{
			case DF_SYNC_CONFLICT:
			case DF_SYNC_NONE: break;
			case DF_SYNC_COPY_LOCAL:
				if (!src_ok || !dst_ok)
				{
					const bool is_c = cancel != NULL && df_cancelled(cancel, cancel_gen);
					status->end_item(status->ctx, name, is_c ? DF_ITEM_CANCEL : DF_ITEM_FAIL);
					if (!is_c)
					{
						out->refused += 1;
					}
					break;
				}
				{
					dd_arena scratch;
					dd_arena_init_growable(&scratch, df_alloc(), 65536);
					sys_transfer_options opts;
					memset(&opts, 0, sizeof opts);
					opts.fail_if_exists = !f->local_exists;
					opts.create_folders = true;
					sys_transfer_result res = {0};
					const dd_status st = sys_copy_file(remote_path, local_path, &opts, &scratch, &res, NULL);
					dd_arena_free(&scratch);
					if (st == DD_EXISTS)
					{
						out->refused += 1;
					}
					status->end_item(status->ctx, name, status_to_item_status(st));
					unique_strings_push(&out->folders_changed, &changed_seen, sys_path_folder(local_path));
				}
				break;
			case DF_SYNC_COPY_REMOTE:
				if (!src_ok || !dst_ok)
				{
					const bool is_c = cancel != NULL && df_cancelled(cancel, cancel_gen);
					status->end_item(status->ctx, name, is_c ? DF_ITEM_CANCEL : DF_ITEM_FAIL);
					if (!is_c)
					{
						out->refused += 1;
					}
					break;
				}
				{
					dd_arena scratch;
					dd_arena_init_growable(&scratch, df_alloc(), 65536);
					sys_transfer_options opts;
					memset(&opts, 0, sizeof opts);
					opts.fail_if_exists = !f->remote_exists;
					opts.create_folders = true;
					sys_transfer_result res = {0};
					const dd_status st = sys_copy_file(local_path, remote_path, &opts, &scratch, &res, NULL);
					dd_arena_free(&scratch);
					if (st == DD_EXISTS)
					{
						out->refused += 1;
					}
					status->end_item(status->ctx, name, status_to_item_status(st));
				}
				break;
			case DF_SYNC_DELETE_LOCAL:
			{
				uint32_t cur_crc = 0;
				const bool ok = df_unchanged_since_analysis(local_path, f->local_fi.modified, f->local_fi.size) &&
				                f->has_delete_crc && df_file_crc32_checked(local_path, cancel, cancel_gen, &cur_crc) &&
				                cur_crc == f->delete_crc && sync_missing(f->remote_root, remote_path);
				if (!ok)
				{
					const bool is_c = cancel != NULL && df_cancelled(cancel, cancel_gen);
					status->end_item(status->ctx, name, is_c ? DF_ITEM_CANCEL : DF_ITEM_FAIL);
					if (!is_c)
					{
						out->refused += 1;
					}
					break;
				}
				status->end_item(status->ctx, name, status_to_item_status(sys_path_delete(local_path, NULL)));
				unique_strings_push(&out->folders_changed, &changed_seen, sys_path_folder(local_path));
				break;
			}
			case DF_SYNC_DELETE_REMOTE:
			{
				uint32_t cur_crc = 0;
				const bool ok = df_unchanged_since_analysis(remote_path, f->remote_fi.modified, f->remote_fi.size) &&
				                f->has_delete_crc && df_file_crc32_checked(remote_path, cancel, cancel_gen, &cur_crc) &&
				                cur_crc == f->delete_crc &&
				                sync_missing_locally(&analysis_result->local_roots, grp->relative, f->name);
				if (!ok)
				{
					const bool is_c = cancel != NULL && df_cancelled(cancel, cancel_gen);
					status->end_item(status->ctx, name, is_c ? DF_ITEM_CANCEL : DF_ITEM_FAIL);
					if (!is_c)
					{
						out->refused += 1;
					}
					break;
				}
				status->end_item(status->ctx, name, status_to_item_status(sys_path_delete(remote_path, NULL)));
				break;
			}
			}
		}
	}

	df_hash_free(&changed_seen);
	return DD_OK;
}

/* ---- Collection, conversion, sharing, and file helpers ------------------------------------------------------- */

void df_toggle_collection_entry(df_settings_index* collection_settings, dd_string folder, bool is_remove)
{
	char buf[DF_PATH_CAP];
	dd_string pics = {NULL, 0};
	dd_string music = {NULL, 0};
	dd_string video = {NULL, 0};
	dd_string od_pics = {NULL, 0};
	dd_string od_video = {NULL, 0};
	dd_string od_music = {NULL, 0};

	if (sys_known_folder_path(SYS_KNOWN_PICTURES, dd_slice_of(buf, sizeof buf), &pics, NULL) == DD_OK &&
	    compare_path_key(pics, folder) == 0)
	{
		collection_settings->pictures = !is_remove;
		return;
	}
	if (sys_known_folder_path(SYS_KNOWN_MUSIC, dd_slice_of(buf, sizeof buf), &music, NULL) == DD_OK &&
	    compare_path_key(music, folder) == 0)
	{
		collection_settings->music = !is_remove;
		return;
	}
	if (sys_known_folder_path(SYS_KNOWN_VIDEO, dd_slice_of(buf, sizeof buf), &video, NULL) == DD_OK &&
	    compare_path_key(video, folder) == 0)
	{
		collection_settings->video = !is_remove;
		return;
	}
	if (sys_known_folder_path(SYS_KNOWN_ONEDRIVE_PICTURES, dd_slice_of(buf, sizeof buf), &od_pics, NULL) == DD_OK &&
	    compare_path_key(od_pics, folder) == 0)
	{
		collection_settings->onedrive_pictures = !is_remove;
		return;
	}
	if (sys_known_folder_path(SYS_KNOWN_ONEDRIVE_VIDEO, dd_slice_of(buf, sizeof buf), &od_video, NULL) == DD_OK &&
	    compare_path_key(od_video, folder) == 0)
	{
		collection_settings->onedrive_video = !is_remove;
		return;
	}
	if (sys_known_folder_path(SYS_KNOWN_ONEDRIVE_MUSIC, dd_slice_of(buf, sizeof buf), &od_music, NULL) == DD_OK &&
	    compare_path_key(od_music, folder) == 0)
	{
		collection_settings->onedrive_music = !is_remove;
		return;
	}

	if (is_remove)
	{
		dd_string parts[128];
		size_t count = 0;
		if (df_split_collection_folders(dd_string_cstr(collection_settings->more_folders),
		                                (dd_slice_string){parts, 128}, &count) == DD_OK)
		{
			char out_more[DF_TAGS_TEXT_CAP];
			txt_str_out tout = txt_str_out_make(dd_slice_of(out_more, sizeof out_more));
			for (size_t i = 0; i < count; i++)
			{
				if (compare_path_key(parts[i], folder) != 0)
				{
					txt_str_join(&tout, parts[i], df_cs("\r\n"), false);
				}
			}
			df_text_copy(dd_slice_of(collection_settings->more_folders, sizeof collection_settings->more_folders),
			             txt_str_out_text(&tout));
		}

		size_t wcount = 0;
		if (df_split_collection_folders(dd_string_cstr(collection_settings->without_subfolders),
		                                (dd_slice_string){parts, 128}, &wcount) == DD_OK)
		{
			dd_string kept[128];
			size_t k = 0;
			for (size_t i = 0; i < wcount; i++)
			{
				const dd_string t = txt_str_trim(parts[i]);
				if (t.len > 0 && compare_path_key(t, folder) != 0)
				{
					kept[k++] = t;
				}
			}
			size_t needed = 0;
			(void)df_format_folders_without_subfolders((dd_view_string){kept, k},
			                                           dd_slice_of(collection_settings->without_subfolders,
			                                                       sizeof collection_settings->without_subfolders),
			                                           &needed);
		}
	}
	else
	{
		/* A folder that does not fit whole is left out: cut, it would name another folder to index. */
		const size_t have = strlen(collection_settings->more_folders);
		const size_t separator = have > 0 ? 2u : 0u;
		if (have + separator + folder.len >= sizeof collection_settings->more_folders)
		{
			df_log(df_cs("collection folders"), df_cs("the folder is not added: the list of folders is full"));
			return;
		}
		if (have > 0)
		{
			df_text_append(dd_slice_of(collection_settings->more_folders, sizeof collection_settings->more_folders),
			               df_cs("\r\n"));
		}
		df_text_append(dd_slice_of(collection_settings->more_folders, sizeof collection_settings->more_folders),
		               folder);
	}
}

static bool collect_overwrite_names(dd_string write_folder, df_hash* existing)
{
	sys_dir_iter it = {0};
	if (sys_dir_open(write_folder, &it, NULL) != DD_OK)
	{
		return false;
	}

	df_hash_init(existing);

	sys_dir_entry entries[64];
	char names_buf[8192];
	for (;;)
	{
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){entries, 64}, dd_slice_of(names_buf, sizeof names_buf), &count, NULL) !=
		        DD_OK ||
		    count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count; i++)
		{
			unique_paths_add(existing, entries[i].name);
		}
	}
	sys_dir_close(&it);
	return true;
}

dd_status df_check_overwrite(dd_string write_folder, const df_item_set* items, dd_string new_extension,
                             df_array* out_names)
{
	df_hash existing;
	if (!collect_overwrite_names(write_folder, &existing))
	{
		return DD_OK;
	}

	df_array folder_paths;
	df_array_init(&folder_paths, sizeof(dd_string));
	(void)df_item_set_folder_paths(items, &folder_paths);
	for (size_t i = 0; i < folder_paths.count; i++)
	{
		const dd_string fp = *(const dd_string*)df_array_at(&folder_paths, i);
		const dd_string name = sys_path_file_name(fp);
		if (unique_paths_contains(&existing, name))
		{
			dd_string* slot = (dd_string*)df_array_push(out_names);
			if (slot != NULL)
			{
				*slot = df_intern(name);
			}
		}
	}
	df_array_free(&folder_paths);

	df_array file_paths;
	df_array_init(&file_paths, sizeof(dd_string));
	(void)df_item_set_file_paths(items, false, &file_paths);
	char dst_buf[DF_PATH_CAP];
	for (size_t i = 0; i < file_paths.count; i++)
	{
		const dd_string fp = *(const dd_string*)df_array_at(&file_paths, i);
		const dd_string ext = new_extension.len == 0 ? sys_path_extension(fp) : new_extension;
		const dd_string dest = path_make_file(write_folder, path_stem(fp), ext, dd_slice_of(dst_buf, sizeof dst_buf));
		const dd_string name = sys_path_file_name(dest);
		if (unique_paths_contains(&existing, name))
		{
			dd_string* slot = (dd_string*)df_array_push(out_names);
			if (slot != NULL)
			{
				*slot = df_intern(name);
			}
		}
	}
	df_array_free(&file_paths);

	df_hash_free(&existing);
	return DD_OK;
}

dd_status df_snapshot_convert_sources(const df_item_set* items, df_array* out_sources)
{
	const size_t n = df_item_set_count(items);
	const dd_status st = df_array_reserve(out_sources, n);
	if (st != DD_OK)
	{
		return st;
	}

	char path_buf[DF_PATH_CAP];
	for (size_t i = 0; i < n; i++)
	{
		const df_item* item = df_item_set_at(items, i);
		df_convert_source* src = (df_convert_source*)df_array_push(out_sources);
		if (src == NULL)
		{
			return DD_NO_MEMORY;
		}
		src->path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		if (src->path.len == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		const df_item_metadata* md = df_item_metadata_of(item);
		src->dimensions = md != NULL ? df_item_metadata_dimensions(md) : (ld_size){0, 0};
		src->xmp = df_item_xmp(item);
	}
	return DD_OK;
}

static int32_t cmp_convert_source(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_convert_source* ca = (const df_convert_source*)a;
	const df_convert_source* cb = (const df_convert_source*)b;
	return txt_icmp(ca->path, cb->path);
}

static dd_status convert_path_hash(dd_string path, bool resolve, uint64_t* hash)
{
	uint8_t canonical[DF_PATH_CAP];
	if (resolve)
	{
		dd_string resolved;
		const dd_status status = sys_path_canonical(path, dd_slice_of(canonical, sizeof canonical), &resolved, NULL);
		if (status != DD_OK)
		{
			return status;
		}
		path = resolved;
	}
	uint8_t buf[DF_PATH_CAP * 2];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(buf, sizeof buf));
	dd_string key;
	const dd_status st = sys_path_key(path, &scratch, &key);
	if (st == DD_OK)
	{
		*hash = path_hash_nocase(key);
	}
	return st;
}

dd_status df_plan_convert_outputs(dd_string write_folder, df_convert_source_view sources, dd_string new_extension,
                                  df_collision_policy policy, df_array* out_plans)
{
	df_array ordered;
	df_array_init(&ordered, sizeof(df_convert_source));
	dd_status st = df_array_append(&ordered,
	                               (dd_view_u8){(const uint8_t*)sources.p, sources.len * sizeof(df_convert_source)});
	if (st == DD_OK)
	{
		st = df_array_sort(&ordered, cmp_convert_source, NULL);
	}

	df_hash planned_paths;
	df_hash_init(&planned_paths);
	df_hash source_paths;
	df_hash_init(&source_paths);

	for (size_t i = 0; st == DD_OK && i < ordered.count; i++)
	{
		const dd_string path = ((const df_convert_source*)df_array_at(&ordered, i))->path;
		uint64_t key = 0;
		st = convert_path_hash(path, false, &key);
		if (st == DD_OK)
		{
			st = df_hash_put(&source_paths, key, 1);
		}
		if (st == DD_OK && policy == DF_COLLISION_REPLACE)
		{
			st = convert_path_hash(path, true, &key);
			if (st == DD_NOT_FOUND)
			{
				st = DD_OK;
			}
			else if (st == DD_OK)
			{
				st = df_hash_put(&source_paths, key, 1);
			}
		}
	}

	const dd_allocator* alloc = df_alloc();
	char* dst_buf = NULL;
	if (st == DD_OK && ordered.count != 0 && write_folder.len != 0)
	{
		dst_buf = dd_alloc(alloc, DF_PATH_CAP);
		if (dst_buf == NULL)
		{
			st = DD_NO_MEMORY;
		}
	}
	char stem_buf[DF_NAME_CAP];
	const size_t start = out_plans->count;
	for (size_t i = 0; st == DD_OK && i < ordered.count; i++)
	{
		const df_convert_source* src = (const df_convert_source*)df_array_at(&ordered, i);
		df_convert_item_plan* plan = (df_convert_item_plan*)df_array_push(out_plans);
		if (plan == NULL)
		{
			st = DD_NO_MEMORY;
			break;
		}
		memset(plan, 0, sizeof *plan);
		plan->source = *src;

		if (write_folder.len == 0)
		{
			continue;
		}

		const dd_string base_name = path_stem(src->path);
		if (sys_path_info(src->path, &plan->source_fi, NULL) != DD_OK)
		{
			plan->source_fi = (sys_file_info){0};
		}
		dd_string stem = base_name;
		for (int32_t suffix = 2;; ++suffix)
		{
			const dd_string destination = path_make_file(write_folder, stem, new_extension,
			                                             dd_slice_of(dst_buf, DF_PATH_CAP));
			if (destination.len == 0)
			{
				st = DD_LIMIT;
				break;
			}
			uint64_t key = 0;
			sys_file_info info = {0};
			const bool exists = sys_path_info(destination, &info, NULL) == DD_OK;
			st = convert_path_hash(destination, exists && policy == DF_COLLISION_REPLACE, &key);
			if (st != DD_OK)
			{
				break;
			}
			/* Block and Skip may report the original as a conflict, but Replace must never target it. */
			const bool original = df_hash_get(&source_paths, key, NULL);
			if (!df_hash_get(&planned_paths, key, NULL) &&
			    (!original || (policy != DF_COLLISION_REPLACE && compare_path_key(destination, src->path) == 0)))
			{
				if (!exists || policy != DF_COLLISION_AUTO_RENAME)
				{
					plan->collides = exists || plan->renamed_to_avoid_collision;
					plan->skipped = exists && policy == DF_COLLISION_SKIP;
					plan->destination_fi = info;
					plan->destination = df_intern(destination);
					st = plan->destination.len == 0 ? DD_NO_MEMORY : df_hash_put(&planned_paths, key, 1);
					break;
				}
				plan->renamed_to_avoid_collision = true;
			}
			const int sn = snprintf(stem_buf, sizeof stem_buf, "%.*s (%d)", (int)base_name.len,
			                        (const char*)base_name.p, suffix);
			if (suffix >= 10000 || sn <= 0 || (size_t)sn >= sizeof stem_buf)
			{
				st = DD_LIMIT;
				break;
			}
			stem = dd_string_cstr(stem_buf);
		}
	}

	dd_free(alloc, dst_buf, DF_PATH_CAP);
	df_hash_free(&source_paths);
	df_hash_free(&planned_paths);
	df_array_free(&ordered);
	if (st != DD_OK)
	{
		out_plans->count = start;
	}
	return st;
}

dd_string df_next_free_destination(dd_string destination, dd_slice_u8 out)
{
	const dd_string folder = sys_path_folder(destination);
	const dd_string base_name = path_stem(destination);
	const dd_string extension = sys_path_extension(destination);
	char stem_buf[DF_NAME_CAP];

	for (int32_t suffix = 2; suffix < 10000; suffix++)
	{
		const int n = snprintf(stem_buf, sizeof stem_buf, "%.*s (%d)", (int)base_name.len, (const char*)base_name.p,
		                       suffix);
		if (n <= 0 || (size_t)n >= sizeof stem_buf)
		{
			break;
		}
		const dd_string cand = path_make_file(folder, (dd_string){(const uint8_t*)stem_buf, (size_t)n}, extension, out);
		sys_file_info finfo;
		if (sys_path_info(cand, &finfo, NULL) != DD_OK)
		{
			return cand;
		}
	}

	return df_text_copy(out, destination);
}

dd_string df_save_file_replacing(dd_string path, dd_view_u8 bytes, bool fail_if_exists, dd_slice_u8 err_out)
{
	char temp_buf[DF_PATH_CAP];
	dd_string staged = {NULL, 0};
	sys_file file = {0};
	dd_error err = {0};

	if (sys_temp_file_beside(path, df_cs(".tmp"), dd_slice_of(temp_buf, sizeof temp_buf), &staged, &file, &err) !=
	    DD_OK)
	{
		return df_text_copy(err_out, dd_string_cstr(err.text));
	}

	size_t written = 0;
	dd_status st = sys_file_write_at(&file, 0, bytes, &written, &err);
	if (st == DD_OK && written != bytes.len)
	{
		st = DD_IO;
	}
	if (st == DD_OK)
	{
		st = sys_file_flush(&file, &err);
	}
	sys_file_close(&file);

	if (st != DD_OK)
	{
		(void)sys_path_delete(staged, NULL);
		return df_text_copy(err_out, df_cs("could not write the staged copy"));
	}

	st = fail_if_exists ? sys_path_rename(staged, path, &err) : sys_path_replace(staged, path, &err);
	if (st != DD_OK)
	{
		(void)sys_path_delete(staged, NULL);
		return df_text_copy(err_out, dd_string_cstr(err.text));
	}

	if (err_out.len > 0)
	{
		err_out.p[0] = '\0';
	}
	return (dd_string){NULL, 0};
}

dd_status df_read_text_file(dd_string path, uint64_t max_bytes, df_array* out_bytes)
{
	sys_file f = {0};
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_READ, 0, true};
	dd_status st = sys_file_open(path, mode, &f, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	uint64_t size = 0;
	st = sys_file_size(&f, &size, NULL);
	if (st != DD_OK || size == 0 || size > max_bytes)
	{
		sys_file_close(&f);
		return st != DD_OK ? st : (size == 0 ? DD_OK : DD_TOO_LARGE);
	}

	st = df_array_reserve(out_bytes, (size_t)size);
	if (st == DD_OK)
	{
		size_t got = 0;
		st = sys_file_read_at(&f, 0, (dd_slice_u8){out_bytes->p, (size_t)size}, &got, NULL);
		if (st == DD_OK && got == (size_t)size)
		{
			out_bytes->count = got;
		}
		else
		{
			df_array_clear(out_bytes);
			if (st == DD_OK)
			{
				st = DD_TRUNCATED;
			}
		}
	}

	sys_file_close(&f);
	return st;
}

dd_string df_format_collision_summary(df_collision_policy policy, int32_t count, dd_slice_u8 out)
{
	if (count <= 0)
	{
		if (out.len > 0)
		{
			out.p[0] = '\0';
		}
		return (dd_string){NULL, 0};
	}

	char num_buf[32];
	const int n = snprintf(num_buf, sizeof num_buf, "%" PRId32, count);
	const dd_string num = n > 0 ? (dd_string){(const uint8_t*)num_buf, (size_t)n} : df_cs("0");

	switch (policy)
	{
	case DF_COLLISION_SKIP: return df_format1(df_tt(DF_T_COLLISION_SKIPPED_FMT), num, out);
	case DF_COLLISION_REPLACE: return df_format1(df_tt(DF_T_COLLISION_REPLACED_FMT), num, out);
	case DF_COLLISION_AUTO_RENAME: return df_format1(df_tt(DF_T_COLLISION_RENAMED_FMT), num, out);
	case DF_COLLISION_BLOCK_RUN: break;
	}
	return df_format1(df_tt(DF_T_COLLISION_BLOCKED_FMT), num, out);
}

void df_outgoing_files_init(df_outgoing_files* f)
{
	memset(f, 0, sizeof *f);
	df_array_init(&f->paths, sizeof(dd_string));
}

void df_outgoing_files_free(df_outgoing_files* f)
{
	df_array_free(&f->paths);
}

dd_string df_outgoing_staging_folder(dd_slice_u8 out)
{
	char temp_buf[DF_PATH_CAP];
	dd_string temp_dir = {NULL, 0};
	if (sys_folder_path(SYS_FOLDER_TEMP, dd_slice_of(temp_buf, sizeof temp_buf), &temp_dir, NULL) != DD_OK)
	{
		return (dd_string){NULL, 0};
	}
	return path_combine(temp_dir, df_cs("diffractor-share"), out);
}

void df_clear_outgoing_staging(dd_string staging)
{
	sys_dir_iter it = {0};
	if (sys_dir_open(staging, &it, NULL) != DD_OK)
	{
		return;
	}

	sys_dir_entry entries[16];
	char names_buf[8192];

	for (;;)
	{
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){entries, 16}, dd_slice_of(names_buf, sizeof names_buf), &count, NULL) !=
		        DD_OK ||
		    count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count; i++)
		{
			if (entries[i].info.kind == SYS_KIND_FILE)
			{
				remove_staged_file(staging, entries[i].name, NULL);
			}
		}
	}

	sys_dir_close(&it);
}

static dd_string free_staging_path(dd_string path, dd_slice_u8 out)
{
	sys_file_info finfo;
	if (sys_path_info(path, &finfo, NULL) == DD_OK)
	{
		return df_next_free_destination(path, out);
	}
	return df_text_copy(out, path);
}

static bool exceeds_max_side(df_files* codecs, dd_string path, int32_t max_side)
{
	df_file_type_ref ft = df_files_file_type_from_name(path);
	df_file_scan_result scan = df_files_scan_file(codecs, path, false, ft, df_cs(""), (ld_size){0, 0},
	                                              LF_SCAN_INTENT_INDEX, false);
	const ld_size dims = df_file_scan_result_dimensions(&scan);
	df_file_scan_result_free(&scan);
	return dims.width == 0 || dims.height == 0 || df_max_i32(dims.width, dims.height) > max_side;
}

static bool prepare_outgoing_picture(df_files* codecs, dd_string source, dd_string destination, int32_t max_side,
                                     const df_status_sink* status, dd_slice_u8 error)
{
	df_image_edits edits;
	df_image_edits_init(&edits);
	if (max_side > 0)
	{
		edits.scale = (ld_size){max_side, max_side};
	}
	const df_file_encode_params params = df_make_file_encode_params();
	const df_rescan_spec no_rescan = {0};
	df_file_update_result written = df_files_update(codecs, source, destination, NULL, &edits, &params, false,
	                                                df_cs(""), df_cs(""), &no_rescan, NULL);
	const bool ok = !df_file_op_result_failed(&written.op);
	if (!ok)
	{
		status->end_item(status->ctx, sys_path_file_name(source), DF_ITEM_FAIL);
		df_text_copy(error, dd_string_cstr(written.op.error_message));
	}
	df_file_update_result_free(&written);
	return ok;
}

typedef struct outgoing_scratch
{
	char zip_path[DF_PATH_CAP];
	char raw_path[DF_PATH_CAP];
	char copy_path[DF_PATH_CAP];
} outgoing_scratch;

static void prepare_outgoing_files(dd_view_string sources, const df_outgoing_options* options, dd_string staging,
                                   const df_status_sink* status, df_outgoing_files* out, outgoing_scratch* work)
{
	if (df_outgoing_options_writes_copies(options))
	{
		df_clear_outgoing_staging(staging);
		sys_file_info sinfo;
		if (sys_path_info(staging, &sinfo, NULL) != DD_OK)
		{
			dd_error err = {0};
			if (sys_dir_create_chain(staging, &err) != DD_OK)
			{
				df_text_copy(dd_slice_of(out->error, sizeof out->error), dd_string_cstr(err.text));
				return;
			}
		}
	}

	df_files codecs;
	if (df_files_init(&codecs) != DD_OK)
	{
		return;
	}

	df_zip_file zip = {0};
	const dd_slice_u8 raw_path_buf = dd_slice_of(work->raw_path, sizeof work->raw_path);
	dd_string zip_path = {NULL, 0};

	df_array zipped_copies;
	df_array_init(&zipped_copies, sizeof(dd_string));
	df_hash entry_names;
	df_hash_init(&entry_names);

	if (options->zip)
	{
		const dd_string rz = path_combine(staging, df_cs("items.zip"), raw_path_buf);
		zip_path = free_staging_path(rz, dd_slice_of(work->zip_path, sizeof work->zip_path));
		if (df_zip_create(&zip, zip_path) != DD_OK)
		{
			df_hash_free(&entry_names);
			df_array_free(&zipped_copies);
			df_files_free(&codecs);
			return;
		}
	}

	const int64_t total = (int64_t)sources.len;
	int64_t pos = 0;
	char msg_buf[DF_LINE_CAP];

	for (size_t i = 0; i < sources.len; i++)
	{
		if (status->is_canceled(status->ctx))
		{
			(void)df_zip_close(&zip);
			df_hash_free(&entry_names);
			df_array_free(&zipped_copies);
			df_files_free(&codecs);
			return;
		}

		const dd_string source = sources.p[i];
		const dd_string src_name = sys_path_file_name(source);

		const dd_string msg = df_format1(df_tt(DF_T_EMAIL_PROCESSING_FMT), src_name,
		                                 dd_slice_of(msg_buf, sizeof msg_buf));
		status->message(status->ctx, msg, pos++, total);
		status->start_item(status->ctx, src_name);

		dd_string outgoing = source;
		df_file_type_ref ft = df_files_file_type_from_name(source);
		const bool is_bitmap = ft != NULL && df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP);
		const bool shrink = is_bitmap && options->max_side > 0 && exceeds_max_side(&codecs, source, options->max_side);
		const bool convert = is_bitmap && !df_files_is_jpeg(src_name) &&
		                     (options->convert_to_jpeg || (shrink && !df_files_can_save(source)));

		if (convert || shrink)
		{
			const dd_string new_ext = convert ? df_cs(".jpg") : sys_path_extension(source);
			const dd_string staged_raw = path_make_file(staging, path_stem(source), new_ext, raw_path_buf);
			const dd_string copy = df_intern(
				free_staging_path(staged_raw, dd_slice_of(work->copy_path, sizeof work->copy_path)));

			if (!prepare_outgoing_picture(&codecs, source, copy, shrink ? options->max_side : 0, status,
			                              dd_slice_of(out->error, sizeof out->error)))
			{
				(void)df_zip_close(&zip);
				df_hash_free(&entry_names);
				df_array_free(&zipped_copies);
				df_files_free(&codecs);
				return;
			}

			outgoing = copy;
			if (options->zip)
			{
				dd_string* slot = (dd_string*)df_array_push(&zipped_copies);
				if (slot != NULL)
				{
					*slot = copy;
				}
			}
		}

		if (options->zip)
		{
			char ename_buf[DF_NAME_CAP];
			dd_string ename = df_text_copy(dd_slice_of(ename_buf, sizeof ename_buf), sys_path_file_name(outgoing));
			const dd_string stem = path_stem(outgoing);
			const dd_string ext = sys_path_extension(outgoing);
			for (int32_t suffix = 2; unique_paths_contains(&entry_names, ename); suffix++)
			{
				const int en = snprintf(ename_buf, sizeof ename_buf, "%.*s (%d)%.*s", (int)stem.len,
				                        (const char*)stem.p, suffix, (int)ext.len, (const char*)ext.p);
				if (en <= 0)
				{
					break;
				}
				ename = (dd_string){(const uint8_t*)ename_buf, (size_t)en};
			}
			unique_paths_add(&entry_names, ename);

			if (df_zip_add_file(&zip, outgoing, ename) != DD_OK)
			{
				status->end_item(status->ctx, src_name, DF_ITEM_FAIL);
				(void)df_zip_close(&zip);
				df_hash_free(&entry_names);
				df_array_free(&zipped_copies);
				df_files_free(&codecs);
				return;
			}
		}
		else
		{
			dd_string* slot = (dd_string*)df_array_push(&out->paths);
			if (slot != NULL)
			{
				*slot = df_intern(outgoing);
			}
		}

		status->end_item(status->ctx, src_name, DF_ITEM_SUCCESS);
	}

	if (options->zip)
	{
		if (df_zip_close(&zip) != DD_OK)
		{
			df_hash_free(&entry_names);
			df_array_free(&zipped_copies);
			df_files_free(&codecs);
			return;
		}
		dd_string* slot = (dd_string*)df_array_push(&out->paths);
		if (slot != NULL)
		{
			*slot = df_intern(zip_path);
		}
		for (size_t i = 0; i < zipped_copies.count; i++)
		{
			(void)sys_path_delete(*(const dd_string*)df_array_at(&zipped_copies, i), NULL);
		}
	}

	out->success = true;
	df_hash_free(&entry_names);
	df_array_free(&zipped_copies);
	df_files_free(&codecs);
}

void df_prepare_outgoing_files(dd_view_string sources, const df_outgoing_options* options, dd_string staging,
                               const df_status_sink* status, df_outgoing_files* out)
{
	const dd_allocator* alloc = df_alloc();
	outgoing_scratch* const work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		df_text_copy(dd_slice_of(out->error, sizeof out->error), dd_status_name(DD_NO_MEMORY));
		return;
	}
	prepare_outgoing_files(sources, options, staging, status, out, work);
	dd_free(alloc, work, sizeof *work);
}

int64_t df_adjusted_item_date(int64_t created, int64_t new_start, int64_t original_start)
{
	if (created != 0 && created != SYS_TIME_UNSET && original_start != 0 && original_start != SYS_TIME_UNSET)
	{
		return created + (new_start - original_start);
	}
	return new_start;
}

bool df_path_is_original(dd_string path)
{
	const dd_string stem = df_path_stem(path);
	const dd_string suffix = df_cs(".original");
	if (stem.len < suffix.len)
	{
		return false;
	}
	return df_text_ieq(dd_string_make(stem.p + stem.len - suffix.len, suffix.len), suffix);
}

df_item_status df_apply_batch_update_result(df_array* written_folders, dd_string folder, dd_slice_u8 first_error,
                                            const df_file_update_result* result)
{
	if (result == NULL)
	{
		return DF_ITEM_FAIL;
	}
	if (written_folders != NULL && folder.len > 0 && df_update_result_revalidates_folder(result))
	{
		bool found = false;
		for (size_t i = 0; i < written_folders->count; ++i)
		{
			const dd_string* existing = (const dd_string*)df_array_at(written_folders, i);
			if (df_text_ieq(*existing, folder))
			{
				found = true;
				break;
			}
		}
		if (!found)
		{
			dd_string* slot = (dd_string*)df_array_push(written_folders);
			if (slot != NULL)
			{
				*slot = df_intern(folder);
			}
		}
	}
	if (!df_file_op_result_success(&result->op) && first_error.p != NULL && first_error.len > 0 &&
	    first_error.p[0] == '\0' && result->op.error_message[0] != '\0')
	{
		(void)df_text_copy(first_error, dd_string_cstr(result->op.error_message));
	}
	return df_file_op_result_success(&result->op) ? DF_ITEM_SUCCESS : DF_ITEM_FAIL;
}

static dd_string next_free_folder_destination(dd_string dest, dd_slice_u8 out)
{
	sys_file_info fi;
	if (sys_path_info(dest, &fi, NULL) != DD_OK)
	{
		return df_text_copy(out, dest);
	}
	const dd_string parent = sys_path_folder(dest);
	const dd_string name = sys_path_file_name(dest);
	for (int32_t suffix = 2; suffix < 10000; ++suffix)
	{
		char nbuf[DF_NAME_CAP];
		const int n = snprintf(nbuf, sizeof nbuf, "%.*s (%d)", (int)name.len, (const char*)name.p, (int)suffix);
		if (n <= 0 || (size_t)n >= sizeof nbuf)
		{
			break;
		}
		char cbuf[DF_PATH_CAP];
		const dd_string cand = path_combine(parent, dd_string_make((const uint8_t*)nbuf, (size_t)n),
		                                    dd_slice_of(cbuf, sizeof cbuf));
		if (cand.len > 0 && sys_path_info(cand, &fi, NULL) != DD_OK)
		{
			return df_text_copy(out, cand);
		}
	}
	return df_text_copy(out, dest);
}

static dd_status copy_folder_tree_recursive(dd_string src_dir, dd_string dst_dir, bool replace_existing,
                                            dd_arena* scratch, dd_error* err, int32_t depth)
{
	if (depth > 64)
	{
		return DD_LIMIT;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	struct copy_tree_scratch
	{
		sys_dir_entry entries[32];
		uint8_t names[8192];
		char sbuf[DF_PATH_CAP];
		char dbuf[DF_PATH_CAP];
	};
	struct copy_tree_scratch* paths = dd_arena_alloc(scratch, sizeof *paths, _Alignof(struct copy_tree_scratch));
	if (paths == NULL)
	{
		dd_arena_restore(scratch, mark);
		if (err != NULL)
		{
			df_text_copy(dd_slice_of(err->text, sizeof err->text), dd_status_name(DD_NO_MEMORY));
		}
		return DD_NO_MEMORY;
	}

	dd_status st = sys_dir_create_chain(dst_dir, err);
	if (st != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return st;
	}

	sys_dir_iter it = {0};
	st = sys_dir_open(src_dir, &it, err);
	if (st != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return st;
	}

	for (;;)
	{
		size_t count = 0;
		const dd_status nst = sys_dir_next(&it, (sys_dir_entries){paths->entries, 32},
		                                   dd_slice_of(paths->names, sizeof paths->names), &count, err);
		if (nst != DD_OK || count == 0)
		{
			if (nst != DD_OK && st == DD_OK)
			{
				st = nst;
			}
			break;
		}
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string s_child = path_combine(src_dir, paths->entries[i].name,
			                                       dd_slice_of(paths->sbuf, sizeof paths->sbuf));
			const dd_string d_child = path_combine(dst_dir, paths->entries[i].name,
			                                       dd_slice_of(paths->dbuf, sizeof paths->dbuf));
			if (paths->entries[i].info.kind == SYS_KIND_DIRECTORY)
			{
				st = copy_folder_tree_recursive(s_child, d_child, replace_existing, scratch, err, depth + 1);
				if (st != DD_OK)
				{
					break;
				}
			}
			else if (paths->entries[i].info.kind == SYS_KIND_FILE)
			{
				const sys_transfer_options opts = {.fail_if_exists = !replace_existing, .create_folders = true};
				sys_transfer_result tr = {0};
				st = sys_copy_file(s_child, d_child, &opts, scratch, &tr, err);
				if (st != DD_OK)
				{
					break;
				}
			}
			else if (paths->entries[i].info.kind == SYS_KIND_LINK)
			{
				st = df_platform_copy_symlink(s_child, d_child, replace_existing, err);
				if (st != DD_OK)
				{
					break;
				}
			}
		}
		if (st != DD_OK)
		{
			break;
		}
	}
	sys_dir_close(&it);
	dd_arena_restore(scratch, mark);
	return st;
}

static void set_file_op_result(df_file_op_result* r, dd_status st, dd_string msg)
{
	memset(r, 0, sizeof *r);
	if (st == DD_OK)
	{
		r->code = DF_FILE_OP_OK;
	}
	else if (st == DD_CANCELLED)
	{
		r->code = DF_FILE_OP_CANCELLED;
	}
	else
	{
		r->code = DF_FILE_OP_FAILED;
	}
	if (msg.len > 0)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)r->error_message, sizeof r->error_message), msg);
	}
}

df_move_or_copy_result df_move_or_copy(dd_view_string files, dd_view_string folders, dd_string target, bool is_move,
                                       bool replace_existing)
{
	df_move_or_copy_result res;
	memset(&res, 0, sizeof res);
	df_array_init(&res.created_files, sizeof(dd_string));
	df_array_init(&res.created_folders, sizeof(dd_string));

	const dd_allocator* alloc = df_alloc();
	struct
	{
		uint8_t arena_buf[8192];
		char target_path[DF_PATH_CAP];
		char dbuf[DF_PATH_CAP];
		char rbuf[DF_PATH_CAP];
	}* storage = dd_alloc(alloc, sizeof *storage);
	if (storage == NULL)
	{
		set_file_op_result(&res.op, DD_NO_MEMORY, dd_status_name(DD_NO_MEMORY));
		return res;
	}
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(storage->arena_buf, sizeof storage->arena_buf), alloc, 16384);

	dd_error err = {0};
	dd_status st = sys_dir_create_chain(target, &err);
	dd_string real_target = {0};
	if (st == DD_OK && folders.len != 0)
	{
		st = sys_path_canonical(target, dd_slice_of(storage->target_path, sizeof storage->target_path), &real_target,
		                        &err);
	}
	if (st != DD_OK)
	{
		set_file_op_result(&res.op, st, dd_string_cstr(err.text));
		dd_arena_free(&scratch);
		dd_free(alloc, storage, sizeof *storage);
		return res;
	}

	for (size_t i = 0; i < files.len; ++i)
	{
		const dd_string src = files.p[i];
		dd_string dst = path_combine(target, sys_path_file_name(src), dd_slice_of(storage->dbuf, sizeof storage->dbuf));
		const bool onto_itself = compare_path_key(src, dst) == 0;
		if (onto_itself && is_move)
		{
			/* Moved into the folder it is in: there is nothing to do. */
			dd_string* slot = (dd_string*)df_array_push(&res.created_files);
			if (slot != NULL)
			{
				*slot = df_intern(dst);
			}
			continue;
		}
		sys_file_info fi;
		if (onto_itself || (!replace_existing && sys_path_info(dst, &fi, NULL) == DD_OK))
		{
			dst = df_next_free_destination(dst, dd_slice_of(storage->rbuf, sizeof storage->rbuf));
		}
		st = move_or_copy_file(src, dst, is_move, !replace_existing, &err);
		if (st != DD_OK)
		{
			set_file_op_result(&res.op, st, dd_string_cstr(err.text));
			dd_arena_free(&scratch);
			dd_free(alloc, storage, sizeof *storage);
			return res;
		}
		dd_string* slot = (dd_string*)df_array_push(&res.created_files);
		if (slot != NULL)
		{
			*slot = df_intern(dst);
		}
	}

	for (size_t i = 0; i < folders.len; ++i)
	{
		const dd_string src = folders.p[i];
		const dd_slice_u8 dst_storage = dd_slice_of(storage->dbuf, sizeof storage->dbuf);
		dd_string real_source;
		bool contains = false;
		st = sys_path_canonical(src, dst_storage, &real_source, &err);
		if (st == DD_OK)
		{
			st = sys_path_contains(real_source, real_target, &scratch, &contains);
			if (st != DD_OK)
			{
				st = dd_fail(&err, st, df_cs("Could not compare the source and destination folders."));
			}
			else if (contains)
			{
				st = dd_fail(&err, DD_INVALID_ARGUMENT, df_cs("Cannot move or copy a folder into itself"));
			}
		}
		if (st != DD_OK)
		{
			set_file_op_result(&res.op, st, dd_string_cstr(err.text));
			dd_arena_free(&scratch);
			dd_free(alloc, storage, sizeof *storage);
			return res;
		}

		dd_string dst = path_combine(target, sys_path_file_name(src), dst_storage);
		const bool onto_itself = compare_path_key(src, dst) == 0;
		if (onto_itself && is_move)
		{
			dd_string* slot = (dd_string*)df_array_push(&res.created_folders);
			if (slot != NULL)
			{
				*slot = df_intern(dst);
			}
			continue;
		}
		sys_file_info fi;
		if (onto_itself || (!replace_existing && sys_path_info(dst, &fi, NULL) == DD_OK))
		{
			dst = next_free_folder_destination(dst, dd_slice_of(storage->rbuf, sizeof storage->rbuf));
		}

		if (is_move)
		{
			const sys_transfer_options opts = {.fail_if_exists = !replace_existing, .create_folders = true};
			sys_transfer_result tr = {0};
			st = sys_move_item(src, dst, &opts, &scratch, &tr, &err);
			/* A folder moves by rename alone, so one across volumes, or onto a folder it is to replace, is merged into
			   its destination and only then removed. */
			if (st == DD_IO || (st == DD_IS_DIRECTORY && replace_existing))
			{
				st = copy_folder_tree_recursive(src, dst, replace_existing, &scratch, &err, 0);
				if (st == DD_OK)
				{
					st = sys_delete_items((dd_view_string){&src, 1}, SYS_DELETE_PERMANENT, NULL, &scratch, &tr, &err);
				}
			}
		}
		else
		{
			st = copy_folder_tree_recursive(src, dst, replace_existing, &scratch, &err, 0);
		}

		if (st != DD_OK)
		{
			set_file_op_result(&res.op, st, dd_string_cstr(err.text));
			dd_arena_free(&scratch);
			dd_free(alloc, storage, sizeof *storage);
			return res;
		}
		dd_string* slot = (dd_string*)df_array_push(&res.created_folders);
		if (slot != NULL)
		{
			*slot = df_intern(dst);
		}
	}

	res.op.code = DF_FILE_OP_OK;
	dd_arena_free(&scratch);
	dd_free(alloc, storage, sizeof *storage);
	return res;
}

void df_move_or_copy_result_free(df_move_or_copy_result* r)
{
	if (r == NULL)
	{
		return;
	}
	df_array_free(&r->created_files);
	df_array_free(&r->created_folders);
}

size_t df_transfer_collisions(dd_string target, dd_view_string files, dd_view_string folders, dd_string* out_first)
{
	if (out_first != NULL)
	{
		*out_first = df_string_empty();
	}
	size_t count = 0;
	const dd_view_string groups[] = {files, folders};
	for (size_t g = 0; g < sizeof groups / sizeof groups[0]; ++g)
	{
		for (size_t i = 0; i < groups[g].len; ++i)
		{
			const dd_string src = groups[g].p[i];
			char dbuf[DF_PATH_CAP];
			const dd_string dst = path_combine(target, sys_path_file_name(src), dd_slice_of(dbuf, sizeof dbuf));
			sys_file_info fi;
			if (dst.len == 0 || compare_path_key(src, dst) == 0 || sys_path_info(dst, &fi, NULL) != DD_OK)
			{
				continue;
			}
			if (count == 0 && out_first != NULL)
			{
				*out_first = df_intern(sys_path_file_name(src));
			}
			count += 1;
		}
	}
	return count;
}

dd_status df_area_downscale_baseline(dd_image_view src, dd_arena* scratch, dd_image_slice dst)
{
	return draw_surface_area_downscale(src, scratch, dst);
}

dd_string df_adjust_date_source_name(const df_item_metadata* md)
{
	if (md != NULL)
	{
		const df_date_concept kinds[3] = {DF_DATE_CONCEPT_ORIGINAL, DF_DATE_CONCEPT_CREATED, DF_DATE_CONCEPT_MODIFIED};
		for (size_t i = 0; i < 3; i++)
		{
			if (df_date_pack_resolve(&md->dates, kinds[i]) != 0)
			{
				return df_date_source_name(df_date_pack_resolved_source(&md->dates, kinds[i]));
			}
		}
	}
	return df_date_source_name(DF_DATE_SOURCE_FILE_CREATED);
}

df_icon df_drive_icon(sys_drive_type d)
{
	switch (d)
	{
	case SYS_DRIVE_REMOVABLE: return DF_ICON_USB;
	case SYS_DRIVE_FIXED: return DF_ICON_HARD_DRIVE;
	case SYS_DRIVE_REMOTE: return DF_ICON_NETWORK;
	case SYS_DRIVE_CDROM:
	case SYS_DRIVE_DEVICE: return DF_ICON_DISK;
	case SYS_DRIVE_UNKNOWN: break;
	}
	return DF_ICON_HARD_DRIVE;
}

bool df_is_excluded(const df_index_roots* roots, dd_string path)
{
	if (roots == NULL)
	{
		return false;
	}

	for (size_t e = 0; e < roots->excludes.count; e++)
	{
		const dd_string excl = *(const dd_string*)df_array_at(&roots->excludes, e);
		if (!path_contains_local(excl, path))
		{
			continue;
		}
		bool overridden_by_root = false;
		for (size_t r = 0; r < roots->folders.count; r++)
		{
			const dd_string root = *(const dd_string*)df_array_at(&roots->folders, r);
			if (compare_path_key(excl, root) != 0 && path_contains_local(excl, root) && path_contains_local(root, path))
			{
				overridden_by_root = true;
				break;
			}
		}
		if (!overridden_by_root)
		{
			return true;
		}
	}

	const dd_string name = sys_path_file_name(path);
	for (size_t w = 0; w < roots->exclude_wildcards.count; w++)
	{
		const dd_string pat = *(const dd_string*)df_array_at(&roots->exclude_wildcards, w);
		if (txt_wildcard_icmp(name, pat))
		{
			return true;
		}
	}

	return false;
}

void df_folder_groups_init(df_folder_groups* fg)
{
	df_array_init(&fg->groups, sizeof(df_folder_group_entry));
	df_array_init(&fg->order, sizeof(uint32_t));
	df_array_init(&fg->group_of, sizeof(uint32_t));
	df_hash_init(&fg->table);
}

void df_folder_groups_free(df_folder_groups* fg)
{
	df_array_free(&fg->groups);
	df_array_free(&fg->order);
	df_array_free(&fg->group_of);
	df_hash_free(&fg->table);
}

void df_folder_groups_clear(df_folder_groups* fg)
{
	df_array_clear(&fg->groups);
	df_array_clear(&fg->order);
	df_array_clear(&fg->group_of);
	df_hash_clear(&fg->table);
}

void df_folder_groups_build(df_folder_groups* fg, size_t count, dd_string (*folder_of)(const void* ctx, size_t index),
                            bool (*include)(const void* ctx, size_t index), const void* ctx)
{
	df_folder_groups_clear(fg);
	if (count == 0 || folder_of == NULL)
	{
		return;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);

	for (size_t i = 0; i < count; ++i)
	{
		uint32_t* slot = (uint32_t*)df_array_push(&fg->group_of);
		if (slot == NULL)
		{
			continue;
		}
		*slot = 0;
		if (include != NULL && !include(ctx, i))
		{
			continue;
		}
		const dd_string folder = folder_of(ctx, i);
		dd_string key = df_string_empty();
		const dd_arena_mark mark = dd_arena_save(&scratch);
		(void)sys_path_key(folder, &scratch, &key);
		const uint64_t h = df_hash_bytes(dd_string_bytes(key));
		dd_arena_restore(&scratch, mark);

		uint64_t gidx = 0;
		if (!df_hash_get(&fg->table, h, &gidx))
		{
			gidx = (uint64_t)fg->groups.count;
			df_folder_group_entry* entry = (df_folder_group_entry*)df_array_push(&fg->groups);
			if (entry == NULL)
			{
				continue;
			}
			entry->folder = folder;
			entry->first = 0;
			entry->count = 0;
			(void)df_hash_put(&fg->table, h, gidx);
		}
		df_folder_group_entry* grp = (df_folder_group_entry*)df_array_at(&fg->groups, (size_t)gidx);
		grp->count += 1;
		*slot = (uint32_t)gidx + 1u;
	}

	dd_arena_free(&scratch);

	uint32_t next = 0;
	for (size_t g = 0; g < fg->groups.count; ++g)
	{
		df_folder_group_entry* grp = (df_folder_group_entry*)df_array_at(&fg->groups, g);
		grp->first = next;
		next += grp->count;
		grp->count = 0;
	}

	if (next > 0 && df_array_reserve(&fg->order, next) == DD_OK)
	{
		for (uint32_t k = 0; k < next; ++k)
		{
			(void)df_array_push(&fg->order);
		}
		for (size_t i = 0; i < fg->group_of.count; ++i)
		{
			const uint32_t g = *(const uint32_t*)df_array_at(&fg->group_of, i);
			if (g != 0)
			{
				df_folder_group_entry* grp = (df_folder_group_entry*)df_array_at(&fg->groups, (size_t)(g - 1u));
				uint32_t* dst = (uint32_t*)df_array_at(&fg->order, (size_t)(grp->first + grp->count));
				*dst = (uint32_t)i;
				grp->count += 1;
			}
		}
	}
}
