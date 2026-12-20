// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Camera raw files, through libfiles, which opens them with LibRaw: a load - the largest preview,
// or the raw data developed, at sixteen bits a channel for an edit - into a surface judged against the
// decode budget first, and a scan - the metadata LibRaw parses, the listing the info pane shows, and a
// thumbnail - mapped onto Diffractor's.

#include "files_codecs.h"

#include "app_text.h"
#include "df_base.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libfiles/raw.h"

#include <stdio.h>

/* ---- Surface sink -------------------------------------------------------------------------------------------- */

typedef struct raw_surface_sink
{
	dd_string path;
	bool wide;
	df_image* surface;
	ld_size over_budget;
	bool over_budget_wide;
} raw_surface_sink;

static bool raw_sink_accept(void* ctx, const lf_frame_info* declared)
{
	raw_surface_sink* self = (raw_surface_sink*)ctx;
	const ld_size dimensions = {(int32_t)declared->source_width, (int32_t)declared->source_height};
	if (dimensions.width <= 0 || dimensions.height <= 0)
	{
		return true;
	}

	if (self->wide && df_files_exceeds_decode_budget(dimensions, 8))
	{
		self->over_budget_wide = true;
		return false;
	}

	if (!df_files_exceeds_decode_budget(dimensions, 4))
	{
		return true;
	}

	{
		char msg[DF_LINE_CAP];
		char size_buf[64];
		const df_fmt_arg size_arg = df_arg_size((size_t)df_render_max_decode_bytes());
		const df_fmt_args args = {&size_arg, 1};
		const dd_string budget_str = df_format(df_cs("{size}"), args, dd_slice_of((uint8_t*)size_buf, sizeof size_buf));
		const dd_string name = sys_path_file_name(self->path);
		const int n = snprintf(msg, sizeof msg, "%.*s is %d x %d, past the decode budget of %.*s", (int)name.len,
		                       (const char*)name.p, dimensions.width, dimensions.height, (int)budget_str.len,
		                       (const char*)budget_str.p);
		if (n > 0)
		{
			df_log(df_cs("raw_sink_accept"), df_cs(msg));
		}
	}

	self->over_budget = dimensions;
	return false;
}

static dd_image_slice raw_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	raw_surface_sink* self = (raw_surface_sink*)ctx;
	const dd_pixel_format fmt = frame->format == DD_PIXEL_RGBX16 ? DD_PIXEL_RGBX16 : DD_PIXEL_BGRX8;
	df_image* s = df_image_create(fmt, (int32_t)frame->width, (int32_t)frame->height);
	if (s == NULL)
	{
		dd_image_slice empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}

	s->orientation = frame->orientation;
	self->surface = s;
	return s->pixels;
}

/* ---- Load ---------------------------------------------------------------------------------------------------- */

static dd_status load_raw_with_reader(const dd_file_reader* reader, dd_string name, raw_surface_sink* sink,
                                      bool prefer_preview, bool wide, dd_arena* scratch, const dd_file_writer* preview,
                                      lf_raw_load_outcome* outcome, dd_error* error)
{
	lf_image_sink table;
	memset(&table, 0, sizeof table);
	table.ctx = sink;
	table.accept = raw_sink_accept;
	table.allocate = raw_sink_allocate;

	return lf_load_raw(reader, name, prefer_preview, wide, df_alloc(), scratch, &table, preview, outcome, error);
}

df_file_load_result df_load_raw(dd_string path, bool can_load_preview, bool wide)
{
	df_file_load_result result;
	df_file_load_result_init(&result);

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	const bool opened = sys_file_open(path, mode, &f, NULL) == DD_OK;

	dd_view_file empty_vf;
	empty_vf.bytes = dd_view_u8_make(NULL, 0);
	const dd_file_reader reader = opened ? sys_file_reader(&f) : dd_view_file_reader(&empty_vf);

	raw_surface_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.path = path;
	sink.wide = wide;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_arena preview_arena;
	dd_arena_init_growable(&preview_arena, df_alloc(), 0);
	dd_memory_file preview_mf;
	dd_memory_file_growable(&preview_mf, &preview_arena);
	const dd_file_writer preview_writer = dd_memory_file_writer(&preview_mf);

	lf_raw_load_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	dd_error error;
	memset(&error, 0, sizeof error);

	dd_status status = load_raw_with_reader(&reader, path, &sink, can_load_preview, wide, &scratch, &preview_writer,
	                                        &outcome, &error);

	const dd_view_u8 jpeg = dd_memory_file_bytes(&preview_mf);
	if (status == DD_OK && jpeg.len != 0)
	{
		df_encoded_image* img = df_load_image_file(jpeg);
		if (df_encoded_image_is_valid(img))
		{
			img->orientation = outcome.orientation;
			result.i = img;
			result.success = true;
			result.is_preview = true;
			dd_arena_free(&preview_arena);
			dd_arena_free(&scratch);
			if (opened)
			{
				sys_file_close(&f);
			}
			return result;
		}
		df_encoded_image_release(img);

		/* An image of some size that Diffractor makes nothing of: the raw data is developed, as it is for
		   any preview that does not load. */
		df_image_release(sink.surface);
		sink.surface = NULL;
		status = load_raw_with_reader(&reader, path, &sink, false, wide, &scratch, NULL, &outcome, &error);
	}

	if (opened)
	{
		sys_file_close(&f);
	}
	dd_arena_free(&preview_arena);
	dd_arena_free(&scratch);

	if (status != DD_OK && sink.over_budget_wide)
	{
		/* Too large to develop at sixteen bits a channel: developed at a byte, which the edit says. */
		df_image_release(sink.surface);
		df_file_load_result narrow = df_load_raw(path, can_load_preview, false);
		narrow.signal.narrowed = narrow.success;
		return narrow;
	}

	if (status == DD_OK)
	{
		result.s = sink.surface;
		result.success = true;
		result.is_preview = outcome.preview;
	}
	else
	{
		df_image_release(sink.surface);
		if (sink.over_budget.width > 0 && sink.over_budget.height > 0)
		{
			/* Named as a property of the file, like the other decoders name it, so it is not retried. */
			result.source_dimensions = sink.over_budget;
			result.reason = DF_LOAD_FAILURE_TOO_LARGE;
		}
		else if (error.text[0] != '\0')
		{
			char msg[DF_LINE_CAP];
			const dd_string name = sys_path_file_name(path);
			const int n = snprintf(msg, sizeof msg, "%.*s: %s", (int)name.len, (const char*)name.p, error.text);
			if (n > 0)
			{
				df_log(df_cs("df_load_raw"), df_cs(msg));
			}
		}
	}

	return result;
}

/* ---- Scan ---------------------------------------------------------------------------------------------------- */

df_file_scan_result df_files_scan_raw(dd_string path, dd_string xmp_sidecar, bool load_thumb, ld_size max_thumb,
                                      lf_scan_intent intent)
{
	df_file_scan_result result;
	df_file_scan_result_init(&result);

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	const bool opened = sys_file_open(path, mode, &f, NULL) == DD_OK;

	dd_view_file empty_vf;
	empty_vf.bytes = dd_view_u8_make(NULL, 0);
	const dd_file_reader reader = opened ? sys_file_reader(&f) : dd_view_file_reader(&empty_vf);

	raw_surface_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.path = path;

	lf_image_sink thumb_table;
	memset(&thumb_table, 0, sizeof thumb_table);
	thumb_table.ctx = &sink;
	thumb_table.accept = raw_sink_accept;
	thumb_table.allocate = raw_sink_allocate;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_raw_scan_result* scanned = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = lf_scan_raw(&reader, path, intent, df_alloc(), &scratch, load_thumb ? &thumb_table : NULL,
	                                     &pack, &scanned, &error);

	if (opened)
	{
		sys_file_close(&f);
	}
	dd_arena_free(&scratch);

	if (status == DD_OK && scanned != NULL && scanned->success != 0)
	{
		result.width = scanned->width;
		result.height = scanned->height;
		result.orientation = (dd_orientation)scanned->orientation;

		const dd_view_u8 xmp = dd_block_bytes(&scanned->block, scanned->xmp);
		if (xmp.len != 0)
		{
			(void)df_array_append(&result.xmp_packet, xmp);
		}
		result.has_xmp_packet = true;

		if (scanned->has_created != 0)
		{
			const txt_day day = {scanned->created.year, scanned->created.month,  scanned->created.day,
			                     scanned->created.hour, scanned->created.minute, scanned->created.second};
			const txt_date created = txt_date_from_day(day);
			if (df_date_is_valid((int64_t)created.intervals))
			{
				result.created_local = (int64_t)created.intervals;
				result.created_local_source = DF_DATE_SOURCE_EMBEDDED_CREATED;
			}
		}

		result.pixel_format = df_intern(dd_block_string(&scanned->block, scanned->pixel_format));
		result.camera_manufacturer = df_intern(dd_block_string(&scanned->block, scanned->camera_make));
		result.camera_model = df_intern(dd_block_string(&scanned->block, scanned->camera_model));
		result.comment = df_intern(dd_block_string(&scanned->block, scanned->comment));
		result.artist = df_intern(dd_block_string(&scanned->block, scanned->artist));
		result.iso_speed = scanned->iso_speed;
		result.exposure_time = scanned->exposure_time;
		result.f_number = scanned->f_number;
		result.focal_length = scanned->focal_length;

		if (scanned->has_gps != 0)
		{
			result.gps = df_gps_make(scanned->gps.latitude, scanned->gps.longitude);
		}

		if (intent == LF_SCAN_INTENT_INSPECT)
		{
			(void)df_to_metadata_kv(&scanned->block, lf_raw_scan_listing(scanned), &result.libraw_metadata);
		}

		result.success = true;
	}

	const dd_view_u8 thumbnail_jpeg = (status == DD_OK && scanned != NULL)
	                                      ? dd_block_bytes(&scanned->block, scanned->thumbnail_jpeg)
	                                      : dd_view_u8_make(NULL, 0);
	if (thumbnail_jpeg.len != 0)
	{
		df_image_release(sink.surface);
		sink.surface = NULL;
		df_encoded_image* thumb_img = df_load_image_file(thumbnail_jpeg);
		if (thumb_img != NULL)
		{
			df_files ff;
			if (df_files_init(&ff) == DD_OK)
			{
				df_image* thumb = df_files_image_to_surface(&ff, thumb_img, max_thumb, false, NULL, 0,
				                                            DF_DECODE_INTENT_THUMBNAIL);
				if (thumb != NULL)
				{
					/* Decoded smaller than the preview's own size, so the rule is judged on the shape decoded. */
					const int32_t dec_w = thumb->pixels.width;
					const int32_t dec_h = thumb->pixels.height;
					thumb->orientation = lf_raw_preview_orientation((uint32_t)dec_w, (uint32_t)dec_h,
					                                                thumb->orientation, scanned->image_width,
					                                                scanned->image_height,
					                                                (dd_orientation)scanned->image_orientation);
					result.thumbnail_surface = thumb;
				}
				df_files_free(&ff);
			}
			df_encoded_image_release(thumb_img);
		}
	}
	else if (status == DD_OK && scanned != NULL && scanned->thumbnail_written != 0)
	{
		result.thumbnail_surface = sink.surface;
	}
	else
	{
		df_image_release(sink.surface);
	}

	if (pack.allocated && scanned != NULL)
	{
		dd_block_free(&scanned->block, pack.alloc);
	}

	if (xmp_sidecar.len != 0)
	{
		char sidecar_buf[DF_PATH_CAP];
		const dd_string sidecar_path = df_path_combine(sys_path_folder(path), xmp_sidecar,
		                                               dd_slice_of((uint8_t*)sidecar_buf, sizeof sidecar_buf));
		df_array_clear(&result.xmp_packet);
		size_t needed = 0;
		dd_error sidecar_err = {0};
		if (sys_file_read_all(sidecar_path, dd_slice_u8_make(NULL, 0), &needed, &sidecar_err) == DD_TOO_SMALL &&
		    needed > 0 && needed <= UINT64_C(256) * 1024 * 1024 &&
		    df_array_reserve(&result.xmp_packet, needed) == DD_OK)
		{
			size_t got = 0;
			if (sys_file_read_all(sidecar_path, dd_slice_u8_make(result.xmp_packet.p, needed), &got, &sidecar_err) ==
			    DD_OK)
			{
				result.xmp_packet.count = got;
			}
		}
		result.has_xmp_packet = true;
	}

	return result;
}
