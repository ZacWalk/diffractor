// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A bulk change and its undo: the check that an item still holds what an edit leaves, read from the file just
// before a write; the batch write of a change or of its undo; and view_state's last bulk change, which follows its
// items as they move. Owned by docs/product.md#undoing-a-bulk-change.

#include "model_bulk_change.h"

#include "app.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/messages.h"
#include "model_index.h"
#include "model_internal.h"
#include "model_tags.h"

#include <stdio.h>
#include <string.h>

static bool bulk_path_exists(dd_string path)
{
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK;
}

static dd_string bulk_replace_extension(dd_string path, dd_string new_ext, dd_slice_u8 out)
{
	const dd_string ext = sys_path_extension(path);
	const size_t stem_len = ext.len > 0 && ext.p >= path.p && ext.p <= path.p + path.len ? (size_t)(ext.p - path.p)
	                                                                                     : path.len;
	const dd_string base = dd_string_make(path.p, stem_len);
	size_t len = 0;
	if (!txt_str_combine2(base, new_ext, df_string_empty(), out, &len))
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, len);
}

static void shared_metadata_edits_release_cb(df_shared* s)
{
	df_shared_metadata_edits* e = (df_shared_metadata_edits*)s;
	df_metadata_edits_free(&e->edits);
}

df_shared_metadata_edits* df_shared_metadata_edits_make(const df_metadata_edits* edits)
{
	df_shared_metadata_edits* e = (df_shared_metadata_edits*)df_shared_alloc(sizeof(df_shared_metadata_edits),
	                                                                         DF_SHARED_METADATA_EDITS,
	                                                                         shared_metadata_edits_release_cb);
	if (e == NULL)
	{
		return NULL;
	}
	df_metadata_edits_init(&e->edits);
	if (edits != NULL && df_metadata_edits_copy(&e->edits, edits) != DD_OK)
	{
		df_shared_release(&e->shared);
		return NULL;
	}
	return e;
}

const df_shared_metadata_edits* df_shared_metadata_edits_retain(const df_shared_metadata_edits* e)
{
	if (e == NULL)
	{
		return NULL;
	}
	LD_CHECK(e->shared.kind == DF_SHARED_METADATA_EDITS);
	return (const df_shared_metadata_edits*)df_shared_retain(&e->shared);
}

void df_shared_metadata_edits_release(const df_shared_metadata_edits* e)
{
	if (e != NULL)
	{
		LD_CHECK(e->shared.kind == DF_SHARED_METADATA_EDITS);
		df_shared_release(&e->shared);
	}
}

static void bulk_change_release_cb(df_shared* s)
{
	df_bulk_change* c = (df_bulk_change*)s;
	for (size_t i = 0; i < c->items.count; ++i)
	{
		df_bulk_change_item* item = (df_bulk_change_item*)df_array_at(&c->items, i);
		df_shared_metadata_edits_release(item->written);
		df_shared_metadata_edits_release(item->undo);
	}
	df_array_free(&c->items);
}

df_bulk_change* df_bulk_change_make(df_icon icon, dd_string what, df_view_type view)
{
	df_bulk_change* c = (df_bulk_change*)df_shared_alloc(sizeof(df_bulk_change), DF_SHARED_BULK_CHANGE,
	                                                     bulk_change_release_cb);
	if (c == NULL)
	{
		return NULL;
	}
	c->icon = icon;
	df_text_copy(dd_slice_of(c->what, sizeof c->what), what);
	c->view = view;
	df_array_init(&c->items, sizeof(df_bulk_change_item));
	return c;
}

const df_bulk_change* df_bulk_change_retain(const df_bulk_change* change)
{
	if (change == NULL)
	{
		return NULL;
	}
	LD_CHECK(change->shared.kind == DF_SHARED_BULK_CHANGE);
	return (const df_bulk_change*)df_shared_retain(&change->shared);
}

void df_bulk_change_release(const df_bulk_change* change)
{
	if (change != NULL)
	{
		LD_CHECK(change->shared.kind == DF_SHARED_BULK_CHANGE);
		df_shared_release(&change->shared);
	}
}

dd_status df_bulk_change_add_item(df_bulk_change* change, dd_string path, const df_shared_metadata_edits* written,
                                  const df_shared_metadata_edits* undo)
{
	df_bulk_change_item* slot = (df_bulk_change_item*)df_array_push(&change->items);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	slot->path = df_intern(path);
	slot->written = df_shared_metadata_edits_retain(written);
	slot->undo = df_shared_metadata_edits_retain(undo);
	return DD_OK;
}

static bool holds_tag(const df_tag_set* tags, dd_string tag)
{
	for (size_t i = 0; i < df_tag_set_size(tags); ++i)
	{
		if (df_same_tag(df_tag_set_at(tags, i), tag))
		{
			return true;
		}
	}
	return false;
}

static bool same_text(dd_string written, dd_string held)
{
	return txt_icmp(txt_str_trim(written), txt_str_trim(held)) == 0;
}

bool df_holds_written(const df_metadata_edits* edits, const df_item_metadata* md)
{
	if (edits == NULL || md == NULL)
	{
		return false;
	}

	/* What this can compare is taken out; anything left is an edit it cannot see through. */
	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* rest = dd_alloc(alloc, sizeof *rest);
	if (rest == NULL)
	{
		df_log(df_cs("Check bulk edits"), df_cs("could not allocate metadata comparison"));
		return false;
	}
	df_metadata_edits_init(rest);
	const dd_status copied = df_metadata_edits_copy(rest, edits);
	if (copied == DD_OK)
	{
		df_tag_set_clear(&rest->add_tags);
		df_tag_set_clear(&rest->remove_tags);
		rest->has_location_coordinate = false;
		rest->remove_location_coordinate = false;
		rest->has_location_place = false;
		rest->has_location_state = false;
		rest->has_location_country = false;
		rest->has_rating = false;
		rest->remove_rating = false;
		rest->has_label = false;
	}
	const bool has_other_changes = copied != DD_OK || df_metadata_edits_has_changes(rest);
	df_metadata_edits_free(rest);
	dd_free(alloc, rest, sizeof *rest);
	if (has_other_changes)
	{
		return false;
	}

	df_tag_set tags;
	df_tag_set_init(&tags);
	if (df_tag_set_parse(&tags, df_interned_text(md->tags)) != DD_OK)
	{
		df_tag_set_free(&tags);
		return false;
	}

	for (size_t i = 0; i < df_tag_set_size(&edits->add_tags); ++i)
	{
		if (!holds_tag(&tags, df_tag_set_at(&edits->add_tags, i)))
		{
			df_tag_set_free(&tags);
			return false;
		}
	}

	for (size_t i = 0; i < df_tag_set_size(&edits->remove_tags); ++i)
	{
		const dd_string removed = df_tag_set_at(&edits->remove_tags, i);
		if (!holds_tag(&edits->add_tags, removed) && holds_tag(&tags, removed))
		{
			df_tag_set_free(&tags);
			return false;
		}
	}
	df_tag_set_free(&tags);

	if (edits->has_location_coordinate)
	{
		/* Written as whole seconds of arc, so compared as they are written. */
		const df_gps written = edits->location_coordinate;
		const df_gps held = md->coordinate;
		char wlat[64];
		char hlat[64];
		char wlon[64];
		char hlon[64];
		const dd_string wlat_s = df_gps_decimal_to_dms_str(written.latitude, true, dd_slice_of(wlat, sizeof wlat));
		const dd_string hlat_s = df_gps_decimal_to_dms_str(held.latitude, true, dd_slice_of(hlat, sizeof hlat));
		const dd_string wlon_s = df_gps_decimal_to_dms_str(written.longitude, false, dd_slice_of(wlon, sizeof wlon));
		const dd_string hlon_s = df_gps_decimal_to_dms_str(held.longitude, false, dd_slice_of(hlon, sizeof hlon));
		if (!df_gps_is_valid(held) || !dd_string_eq(wlat_s, hlat_s) || !dd_string_eq(wlon_s, hlon_s))
		{
			return false;
		}
	}
	else if (edits->remove_location_coordinate && df_gps_is_valid(md->coordinate))
	{
		/* A coordinate taken out is held while the item has none: docs/locations.md#places-from-nearby-photos. */
		return false;
	}

	if (edits->has_location_place &&
	    !same_text(df_text_of(dd_view_of(edits->location_place, sizeof edits->location_place)),
	               df_interned_text(md->location_place)))
	{
		return false;
	}
	if (edits->has_location_state &&
	    !same_text(df_text_of(dd_view_of(edits->location_state, sizeof edits->location_state)),
	               df_interned_text(md->location_state)))
	{
		return false;
	}
	if (edits->has_location_country &&
	    !same_text(df_text_of(dd_view_of(edits->location_country, sizeof edits->location_country)),
	               df_interned_text(md->location_country)))
	{
		return false;
	}
	if (edits->has_rating && md->rating != df_clamp_i32(edits->rating, -1, 5))
	{
		return false;
	}
	if (edits->remove_rating && md->rating != 0)
	{
		return false;
	}
	if (edits->has_label && !same_text(df_text_of(dd_view_of(edits->label, sizeof edits->label)),
	                                   df_interned_text(df_item_details_of(md)->label)))
	{
		return false;
	}

	return true;
}

bool df_read_current_metadata(df_files* ff, dd_string path, dd_string xmp_name, df_item_metadata* out_md)
{
	const df_file_type_ref ft = df_files_file_type_from_name(path);
	if (ft == NULL || !bulk_path_exists(path))
	{
		return false;
	}

	/* A sidecar made since the index last read the item is read with it, as a write's own read-back finds it. */
	char sidecar_buf[DF_NAME_CAP];
	dd_string sidecar = df_path_copy(dd_slice_of(sidecar_buf, sizeof sidecar_buf), xmp_name);

	if (sidecar.len == 0)
	{
		char beside_buf[DF_PATH_CAP];
		const dd_string beside = bulk_replace_extension(path, df_cs(".xmp"),
		                                                dd_slice_of(beside_buf, sizeof beside_buf));
		if (beside.len != 0 && bulk_path_exists(beside))
		{
			sidecar = df_path_copy(dd_slice_of(sidecar_buf, sizeof sidecar_buf), sys_path_file_name(beside));
		}
	}

	const ld_size zero_thumb = {0, 0};
	df_file_scan_result scanned = df_files_scan_file(ff, path, false, ft, sidecar, zero_thumb, LF_SCAN_INTENT_INSPECT,
	                                                 false);
	const bool ok = scanned.success;
	if (ok && out_md != NULL)
	{
		df_file_scan_result_to_props(&scanned, out_md);
	}
	df_file_scan_result_free(&scanned);
	return ok;
}

typedef struct df_bulk_change_write_ctx
{
	const df_bulk_change* change; /* retained */
	df_hash by_path;              /* df_item_key(path) -> index */
	bool undo;
	df_bulk_completion completion;
	df_view_state* view_state; /* optional, for run_bulk_change / undo_bulk_change */
} df_bulk_change_write_ctx;

static const df_bulk_change_item* bulk_write_find(const df_bulk_change_write_ctx* ctx, dd_string path)
{
	uint64_t idx = 0;
	if (ctx == NULL || ctx->change == NULL)
	{
		return NULL;
	}
	if (!df_hash_get(&ctx->by_path, df_item_key(path), &idx))
	{
		return NULL;
	}
	if ((size_t)idx >= ctx->change->items.count)
	{
		return NULL;
	}
	return (const df_bulk_change_item*)df_array_at(&ctx->change->items, (size_t)idx);
}

static bool bulk_write_make_edits(void* raw_ctx, dd_string path, df_item_edits* out)
{
	const df_bulk_change_write_ctx* ctx = (const df_bulk_change_write_ctx*)raw_ctx;
	const df_bulk_change_item* item = bulk_write_find(ctx, path);
	if (item == NULL)
	{
		return false;
	}
	const df_shared_metadata_edits* src = ctx->undo ? item->undo : item->written;
	if (src == NULL)
	{
		return false;
	}
	return df_metadata_edits_copy(&out->metadata, &src->edits) == DD_OK;
}

static df_item_status bulk_write_check_review(void* raw_ctx, df_files* ff, dd_string path, dd_string xmp_name)
{
	const df_bulk_change_write_ctx* ctx = (const df_bulk_change_write_ctx*)raw_ctx;
	const df_bulk_change_item* item = bulk_write_find(ctx, path);
	if (item == NULL)
	{
		return DF_ITEM_FAIL;
	}
	df_item_metadata md;
	memset(&md, 0, sizeof md);
	if (!df_read_current_metadata(ff, path, xmp_name, &md))
	{
		return DF_ITEM_FAIL;
	}
	/* Before the change an item holds what its undo leaves, and after it, what the change wrote. */
	const df_shared_metadata_edits* expected = ctx->undo ? item->written : item->undo;
	return expected != NULL && df_holds_written(&expected->edits, &md) ? DF_ITEM_SUCCESS : DF_ITEM_IGNORE;
}

df_batch_edit_spec df_bulk_change_write(const df_bulk_change* change, bool undo)
{
	df_batch_edit_spec spec;
	memset(&spec, 0, sizeof spec);

	df_bulk_change_write_ctx* ctx = (df_bulk_change_write_ctx*)df_alloc()->alloc(df_alloc()->ctx,
	                                                                             sizeof(df_bulk_change_write_ctx));
	if (ctx != NULL)
	{
		memset(ctx, 0, sizeof *ctx);
		ctx->change = df_bulk_change_retain(change);
		ctx->undo = undo;
		df_hash_init(&ctx->by_path);
		if (change != NULL)
		{
			for (size_t i = 0; i < change->items.count; ++i)
			{
				const df_bulk_change_item* item = (const df_bulk_change_item*)df_array_at(&change->items, i);
				if (df_hash_put(&ctx->by_path, df_item_key(item->path), (uint64_t)i) != DD_OK)
				{
					spec.ctx = ctx;
					df_bulk_change_write_free(&spec);
					return spec;
				}
			}
		}
	}

	spec.ctx = ctx;
	spec.make_edits = bulk_write_make_edits;
	spec.check_review = bulk_write_check_review;
	spec.process_type = DF_PROCESS_CAN_SAVE_METADATA;
	spec.encode_params.jpeg_save_quality = df_setting()->jpeg_save_quality;

	bool changes_pres = false;
	if (change != NULL)
	{
		for (size_t i = 0; i < change->items.count; ++i)
		{
			const df_bulk_change_item* item = (const df_bulk_change_item*)df_array_at(&change->items, i);
			const df_shared_metadata_edits* e = undo ? item->undo : item->written;
			if (e != NULL && df_metadata_edits_changes_presentation(&e->edits))
			{
				changes_pres = true;
				break;
			}
		}
	}
	spec.changes_presentation = changes_pres;
	spec.change_icon = undo ? DF_ICON_UNDO : (change != NULL ? change->icon : DF_ICON_NONE);

	if (undo)
	{
		const dd_string undo_word = ui_messages_text()->menu_undo;
		const dd_string what = change != NULL ? df_text_of(dd_view_of(change->what, sizeof change->what)) : df_cs("");
		snprintf(spec.change_title, sizeof spec.change_title, "%.*s: %.*s", (int)undo_word.len,
		         (const char*)undo_word.p, (int)what.len, (const char*)what.p);
	}
	else if (change != NULL)
	{
		df_text_copy(dd_slice_of(spec.change_title, sizeof spec.change_title),
		             df_text_of(dd_view_of(change->what, sizeof change->what)));
	}

	return spec;
}

void df_bulk_change_write_free(df_batch_edit_spec* spec)
{
	if (spec == NULL || spec->ctx == NULL)
	{
		return;
	}
	df_bulk_change_write_ctx* ctx = (df_bulk_change_write_ctx*)spec->ctx;
	df_bulk_change_release(ctx->change);
	df_hash_free(&ctx->by_path);
	df_alloc()->free(df_alloc()->ctx, ctx, sizeof(df_bulk_change_write_ctx));
	spec->ctx = NULL;
}

const df_bulk_change* df_bulk_change_of(const df_bulk_change* change, dd_view_string kept)
{
	if (change == NULL || kept.len == 0)
	{
		return NULL;
	}

	df_hash keep;
	df_hash_init(&keep);
	for (size_t i = 0; i < kept.len; ++i)
	{
		(void)df_hash_put(&keep, df_item_key(kept.p[i]), 1);
	}

	df_bulk_change* result = df_bulk_change_make(change->icon,
	                                             df_text_of(dd_view_of(change->what, sizeof change->what)),
	                                             change->view);
	if (result == NULL)
	{
		df_hash_free(&keep);
		return NULL;
	}
	result->id = change->id;

	for (size_t i = 0; i < change->items.count; ++i)
	{
		const df_bulk_change_item* item = (const df_bulk_change_item*)df_array_at(&change->items, i);
		if (df_hash_get(&keep, df_item_key(item->path), NULL))
		{
			if (df_bulk_change_add_item(result, item->path, item->written, item->undo) != DD_OK)
			{
				df_hash_free(&keep);
				df_bulk_change_release(result);
				return NULL;
			}
		}
	}

	df_hash_free(&keep);

	if (result->items.count == 0)
	{
		df_bulk_change_release(result);
		return NULL;
	}
	return result;
}

const df_bulk_change* df_bulk_change_moved(const df_bulk_change* change, dd_view_string from_paths,
                                           dd_view_string to_paths)
{
	if (change == NULL)
	{
		return NULL;
	}

	df_hash moved;
	df_hash_init(&moved);
	const size_t n = df_min_size(from_paths.len, to_paths.len);
	for (size_t i = 0; i < n; ++i)
	{
		(void)df_hash_put(&moved, df_item_key(from_paths.p[i]), (uint64_t)i);
	}

	df_bulk_change* result = df_bulk_change_make(change->icon,
	                                             df_text_of(dd_view_of(change->what, sizeof change->what)),
	                                             change->view);
	if (result == NULL)
	{
		df_hash_free(&moved);
		return NULL;
	}
	result->id = change->id;

	for (size_t i = 0; i < change->items.count; ++i)
	{
		const df_bulk_change_item* item = (const df_bulk_change_item*)df_array_at(&change->items, i);
		dd_string path = item->path;
		uint64_t idx = 0;
		if (df_hash_get(&moved, df_item_key(path), &idx) && (size_t)idx < to_paths.len)
		{
			path = to_paths.p[(size_t)idx];
		}
		if (df_bulk_change_add_item(result, path, item->written, item->undo) != DD_OK)
		{
			df_hash_free(&moved);
			df_bulk_change_release(result);
			return NULL;
		}
	}

	df_hash_free(&moved);
	return result;
}

dd_status df_view_state_bulk_change_items(const df_view_state* self, const df_bulk_change* change,
                                          df_item_set* out_items)
{
	if (self == NULL || change == NULL || out_items == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	df_item_set_clear(out_items);

	df_array listed;
	df_array_init(&listed, sizeof(df_item));
	const dd_status st = df_view_state_existing_items(self, &listed);
	if (st != DD_OK)
	{
		df_array_free(&listed);
		return st;
	}

	df_hash listed_by_key;
	df_hash_init(&listed_by_key);
	for (size_t i = 0; i < listed.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&listed, i);
		(void)df_hash_put(&listed_by_key, item->key, (uint64_t)i);
	}

	dd_status res = DD_OK;
	for (size_t i = 0; i < change->items.count; ++i)
	{
		const df_bulk_change_item* bc = (const df_bulk_change_item*)df_array_at(&change->items, i);
		uint64_t found_idx = 0;
		if (df_hash_get(&listed_by_key, df_item_key(bc->path), &found_idx))
		{
			const df_item* item = (const df_item*)df_array_at(&listed, (size_t)found_idx);
			res = df_item_set_add(out_items, item);
			if (res != DD_OK)
			{
				break;
			}
			continue;
		}

		df_item item;
		memset(&item, 0, sizeof item);
		if (!df_index_find_item_record(self->item_index, bc->path, &item))
		{
			const dd_string folder_path = sys_path_folder(bc->path);
			item.key = df_item_key(bc->path);
			item.folder = df_index_items_find(&self->item_index->items, folder_path);
			if (item.folder == NULL)
			{
				df_index_folder* f = df_index_folder_make(0, 0);
				if (f != NULL)
				{
					f->path = df_intern(folder_path);
					item.folder = f;
				}
			}
			item.name = df_intern(sys_path_file_name(bc->path));
			item.ft = df_files_file_type_from_name(bc->path);
		}
		res = df_item_set_add(out_items, &item);
		if (item.folder != NULL)
		{
			df_index_folder_release(item.folder);
		}
		if (res != DD_OK)
		{
			break;
		}
	}

	df_hash_free(&listed_by_key);
	df_array_free(&listed);
	return res;
}

static void bulk_finished(df_bulk_change_write_ctx* ctx, dd_view_string written, dd_view_string skipped)
{
	if (ctx->completion.finished != NULL)
	{
		ctx->completion.finished(ctx->completion.generation, ctx->change->id, ctx->undo, written, skipped);
	}
	df_bulk_change_release(ctx->change);
	df_hash_free(&ctx->by_path);
	dd_free(df_alloc(), ctx, sizeof *ctx);
}

static void bulk_refused(const df_results* results, df_bulk_completion completion, dd_status status)
{
	if (results != NULL && results->sink.abort != NULL)
	{
		results->sink.abort(results->sink.ctx, dd_status_name(status));
	}
	else
	{
		df_results_complete(results);
	}
	if (completion.finished != NULL)
	{
		completion.finished(completion.generation, 0, false, (dd_view_string){0}, (dd_view_string){0});
	}
}

static void run_bulk_change_finished(void* raw_ctx, dd_view_string written, dd_view_string skipped)
{
	df_bulk_change_write_ctx* ctx = (df_bulk_change_write_ctx*)raw_ctx;
	if (ctx == NULL)
	{
		return;
	}
	if (ctx->view_state != NULL && ctx->change != NULL)
	{
		/* A change that wrote nothing leaves the last one to be undone. */
		const df_bulk_change* kept = df_bulk_change_of(ctx->change, written);
		if (kept != NULL)
		{
			df_view_state_keep_bulk_change(ctx->view_state, kept);
			df_bulk_change_release(kept);
		}
	}
	bulk_finished(ctx, written, skipped);
}

uint64_t df_view_state_run_bulk_change(df_view_state* self, const df_results* results, const df_bulk_change* change,
                                       const df_item_set* items, df_bulk_completion completion)
{
	/* UI thread only, as every bulk change is made there. */
	static uint64_t made = 0;
	df_bulk_change* planned = change != NULL
	                              ? df_bulk_change_make(change->icon,
	                                                    df_text_of(dd_view_of(change->what, sizeof change->what)),
	                                                    change->view)
	                              : NULL;
	if (planned == NULL)
	{
		bulk_refused(results, completion, DD_NO_MEMORY);
		return 0;
	}
	planned->id = ++made;
	const uint64_t id = planned->id;
	for (size_t i = 0; i < change->items.count; ++i)
	{
		const df_bulk_change_item* item = (const df_bulk_change_item*)df_array_at(&change->items, i);
		const dd_status status = df_bulk_change_add_item(planned, item->path, item->written, item->undo);
		if (status != DD_OK)
		{
			df_bulk_change_release(planned);
			bulk_refused(results, completion, status);
			return 0;
		}
	}

	df_batch_edit_spec spec = df_bulk_change_write(planned, false);
	df_bulk_change_release(planned);
	df_bulk_change_write_ctx* ctx = spec.ctx;
	if (ctx == NULL)
	{
		bulk_refused(results, completion, DD_NO_MEMORY);
		return 0;
	}
	ctx->view_state = self;
	ctx->completion = completion;
	spec.finished = run_bulk_change_finished;
	df_view_state_modify_items_batch(self, results, items, &spec);
	return id;
}

static void undo_bulk_change_finished(void* raw_ctx, dd_view_string written, dd_view_string skipped)
{
	df_bulk_change_write_ctx* ctx = (df_bulk_change_write_ctx*)raw_ctx;
	if (ctx == NULL)
	{
		return;
	}
	if (ctx->view_state != NULL && ctx->view_state->bulk_change == ctx->change && ctx->change != NULL)
	{
		/* What was put back, and what was skipped as changed since, are done with; what the undo never reached is
		   not. */
		df_hash done;
		df_hash_init(&done);
		for (size_t i = 0; i < written.len; ++i)
		{
			(void)df_hash_put(&done, df_item_key(written.p[i]), 1);
		}
		for (size_t i = 0; i < skipped.len; ++i)
		{
			(void)df_hash_put(&done, df_item_key(skipped.p[i]), 1);
		}

		df_array left;
		df_array_init(&left, sizeof(dd_string));
		for (size_t i = 0; i < ctx->change->items.count; ++i)
		{
			const df_bulk_change_item* item = (const df_bulk_change_item*)df_array_at(&ctx->change->items, i);
			if (!df_hash_get(&done, df_item_key(item->path), NULL))
			{
				dd_string* slot = (dd_string*)df_array_push(&left);
				if (slot != NULL)
				{
					*slot = item->path;
				}
			}
		}

		const dd_view_string left_view = {(const dd_string*)left.p, left.count};
		const df_bulk_change* kept = df_bulk_change_of(ctx->change, left_view);
		df_view_state_keep_bulk_change(ctx->view_state, kept);
		df_bulk_change_release(kept);
		df_array_free(&left);
		df_hash_free(&done);
	}
	bulk_finished(ctx, written, skipped);
}

void df_view_state_undo_bulk_change(df_view_state* self, const df_results* results, df_bulk_completion completion)
{
	const df_bulk_change* change = self != NULL ? self->bulk_change : NULL;
	if (change == NULL)
	{
		bulk_refused(results, completion, DD_NOT_FOUND);
		return;
	}

	df_item_set items;
	df_item_set_init(&items);
	const dd_status status = df_view_state_bulk_change_items(self, change, &items);
	if (status != DD_OK)
	{
		df_item_set_free(&items);
		bulk_refused(results, completion, status);
		return;
	}

	df_batch_edit_spec spec = df_bulk_change_write(change, true);
	df_bulk_change_write_ctx* ctx = spec.ctx;
	if (ctx == NULL)
	{
		df_item_set_free(&items);
		bulk_refused(results, completion, DD_NO_MEMORY);
		return;
	}
	ctx->view_state = self;
	ctx->completion = completion;
	spec.finished = undo_bulk_change_finished;
	df_view_state_modify_items_batch(self, results, &items, &spec);
	df_item_set_free(&items);
}
