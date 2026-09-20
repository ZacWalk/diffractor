// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: JPEG XL decoding and encoding through libfiles: decoding into a surface judged against the
// decode budget first - for an edit at sixteen bits, or as an HDR picture's signal - and encoding a surface
// with its metadata, and an HDR picture's description, for a save. libfiles scans these files too, including
// Brotli-compressed metadata boxes through its own decoder, and lists their structure for the verbose pane.

#include "files_codecs.h"

#include "df_base.h"
#include "libfiles/decode.h"
#include "libfiles/encode.h"

df_file_scan_result df_scan_jxl_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                         df_files* decoder)
{
	df_still_scan_extras extras;
	memset(&extras, 0, sizeof extras);

	df_file_scan_result result = df_scan_still_libfiles(reader, intent, want_thumbnail, decoder, &extras);
	result.format = LF_IMAGE_FORMAT_JXL;
	return result;
}

/* ---- Surface sink -------------------------------------------------------------------------------------------- */

typedef struct jxl_surface_sink
{
	df_load_diagnostic* diagnostic;
	df_image* surface;
	bool over_budget_wide;
} jxl_surface_sink;

static size_t jxl_pixel_format_bytes(dd_pixel_format format)
{
	switch (format)
	{
	case DD_PIXEL_RGBX16:
	case DD_PIXEL_RGBA16: return 8;
	case DD_PIXEL_GRAY8: return 1;
	case DD_PIXEL_BGRX8:
	case DD_PIXEL_BGRA8:
	case DD_PIXEL_NV12:
	case DD_PIXEL_P010: return 4;
	}
	return 4;
}

static bool jxl_pixel_format_is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

static dd_image_slice jxl_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	jxl_surface_sink* self = (jxl_surface_sink*)ctx;
	const ld_size dimensions = {(int32_t)frame->width, (int32_t)frame->height};
	const dd_pixel_format format = frame->format;

	if (jxl_pixel_format_is_wide(format) &&
	    df_files_exceeds_decode_budget(dimensions, (int32_t)jxl_pixel_format_bytes(format)))
	{
		self->over_budget_wide = true;
		dd_image_slice empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}

	if (df_reject_over_budget_source(self->diagnostic, dimensions, df_cs("JXL"), 4))
	{
		dd_image_slice empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}

	df_image* s = df_image_create(format, dimensions.width, dimensions.height);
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

static dd_status decode_jxl(dd_view_u8 data, jxl_surface_sink* sink, bool edit, lf_decode_outcome* out)
{
	dd_view_file vf;
	vf.bytes = data;
	const dd_file_reader reader = dd_view_file_reader(&vf);

	lf_image_sink table;
	memset(&table, 0, sizeof table);
	table.ctx = sink;
	table.allocate = jxl_sink_allocate;

	lf_decode_options options = lf_decode_options_default();
	options.allow_16bit = edit;
	options.keep_hdr = edit;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = lf_decode(&reader, &options, df_alloc(), &scratch, &table, out, &error);
	dd_arena_free(&scratch);
	return status;
}

df_image* df_load_jxl(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit)
{
	jxl_surface_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.diagnostic = diagnostic;

	lf_decode_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	dd_status status = decode_jxl(data, &sink, edit != NULL, &outcome);

	if (edit != NULL && sink.over_budget_wide)
	{
		/* Too large to edit at sixteen bits a channel or in HDR: at a byte a channel, an HDR picture shown as
		   SDR, as the display shows it. */
		df_image_release(sink.surface);
		sink.surface = NULL;
		sink.over_budget_wide = false;
		status = decode_jxl(data, &sink, false, &outcome);
		edit->narrowed = true;
	}

	if (status != DD_OK || sink.surface == NULL)
	{
		df_image_release(sink.surface);
		return NULL;
	}

	if (edit != NULL)
	{
		edit->tone_mapped = outcome.frame.tone_mapped;
		if (!outcome.frame.tone_mapped)
		{
			edit->has_hdr = outcome.frame.has_hdr;
			if (outcome.frame.has_hdr)
			{
				edit->hdr = outcome.frame.hdr;
			}
		}
	}

	return sink.surface;
}

/* ---- JPEG XL encode ------------------------------------------------------------------------------------------ */

static void jxl_note_log(void* ctx, dd_string text)
{
	(void)ctx;
	df_log(df_cs("df_save_jxl"), text);
}

df_encoded_image* df_save_jxl(const df_image* surface_in, const lf_embedded_metadata* metadata,
                              const df_file_encode_params* params, dd_orientation orientation_override, dd_error* error)
{
	if (error != NULL)
	{
		memset(error, 0, sizeof *error);
	}
	if (surface_in == NULL || surface_in->pixels.pixels == NULL || surface_in->pixels.width <= 0 ||
	    surface_in->pixels.height <= 0)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, df_cs("invalid surface"));
		return NULL;
	}

	const df_file_encode_params default_params = df_file_encode_params_default();
	if (params == NULL)
	{
		params = &default_params;
	}

	const dd_pixel_format fmt = surface_in->pixels.format;
	if (fmt != DD_PIXEL_BGRX8 && fmt != DD_PIXEL_BGRA8 && fmt != DD_PIXEL_RGBX16 && fmt != DD_PIXEL_RGBA16)
	{
		(void)dd_fail(error, DD_UNSUPPORTED, df_cs("unsupported pixel format"));
		return NULL;
	}

	const ld_size dimensions = {surface_in->pixels.width, surface_in->pixels.height};
	const dd_orientation turn = (orientation_override != DD_ORIENTATION_NONE) ? orientation_override
	                                                                          : surface_in->orientation;

	dd_image_view view = df_image_view(surface_in);
	view.orientation = turn;

	lf_jxl_options options = lf_jxl_options_default();
	options.lossless = params->jxl_lossless;
	options.quality = params->jxl_quality;

	lf_embedded_metadata embedded;
	if (metadata != NULL)
	{
		embedded = *metadata;
	}
	else
	{
		memset(&embedded, 0, sizeof embedded);
	}
	embedded.has_hdr = params->has_hdr;
	if (params->has_hdr)
	{
		embedded.hdr = params->hdr;
	}

	dd_arena output_arena;
	dd_arena_init_growable(&output_arena, df_alloc(), 0);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &output_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	lf_note_sink notes;
	notes.note = jxl_note_log;
	notes.ctx = NULL;

	dd_error local_err;
	memset(&local_err, 0, sizeof local_err);
	dd_error* err = error != NULL ? error : &local_err;
	const dd_status status = lf_encode_jxl(&view, &embedded, &options, df_alloc(), &scratch, &writer, &notes, err);

	df_encoded_image* result = NULL;
	if (status != DD_OK)
	{
		df_log(df_cs("df_save_jxl"), df_cs(err->text));
	}
	else
	{
		result = df_encoded_image_make(dd_memory_file_bytes(&mf), dimensions, DF_IMAGE_FORMAT_JXL, turn);
	}

	dd_arena_free(&scratch);
	dd_arena_free(&output_arena);
	return result;
}
