// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: HEIF/HEIC and AVIF decoding through libfiles, HEVC steered to FFmpeg's decoder, which is
// registered with libheif here: the primary image - shown with its profile's colours mapped to sRGB, or for
// an edit in its own colours, at sixteen bits, or as an HDR picture's signal - its gain map, and the thumbnail
// item that a scan wanting one cannot read without a decoder. And AVIF encoding, through libfiles' libheif and
// libaom, for a save, with a gain map where the photo has one: HEIC has no encoder Diffractor can ship.

#include "files_codecs.h"

#include "df_base.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/thread.h"
#include "libfiles/decode.h"
#include "libfiles/encode.h"

#include <libheif/heif.h>
#include <libheif/heif_plugin.h>

/* libheif's FFmpeg decoder plugin, which cmake/DiffractorHeif.cmake builds from libfiles' libheif: its
   header, plugins/decoder_ffmpeg.h, brings libheif's internal headers with it. */
const heif_decoder_plugin* get_decoder_plugin_ffmpeg(void);

static uint32_t g_heif_ffmpeg_init = 0; /* 0 = uninit, 1 = initializing, 2 = done */
static const char* g_heif_ffmpeg_id = NULL;

/* libheif's plugin priority picks libde265 for HEVC. FFmpeg's HEVC decoder, linked for video anyway,
   decodes the same pixels faster and is bit-exact on 32-bit builds where libde265 is not. Registered once
   before libheif decodes anything through it. */
const char* df_heif_hevc_decoder_id(void)
{
	if (sys_atomic_load_u32(&g_heif_ffmpeg_init) == 2u)
	{
		return g_heif_ffmpeg_id;
	}

	uint32_t expected = 0u;
	if (sys_atomic_compare_exchange_u32(&g_heif_ffmpeg_init, &expected, 1u))
	{
		heif_register_decoder_plugin(get_decoder_plugin_ffmpeg());

		const struct heif_decoder_descriptor* descriptors[16];
		memset((void*)descriptors, 0, sizeof descriptors);
		const int count = heif_get_decoder_descriptors(heif_compression_HEVC, descriptors, 16);

		for (int i = 0; i < count; ++i)
		{
			const char* name = heif_decoder_descriptor_get_id_name(descriptors[i]);
			if (name != NULL && strcmp(name, "ffmpeg") == 0)
			{
				g_heif_ffmpeg_id = "ffmpeg";
				break;
			}
		}

		sys_atomic_store_u32(&g_heif_ffmpeg_init, 2u);
	}
	else
	{
		while (sys_atomic_load_u32(&g_heif_ffmpeg_init) != 2u)
		{
			/* Another thread is registering the plugin: give it the core rather than spin against it. */
			sys_thread_yield();
		}
	}

	return g_heif_ffmpeg_id;
}

/* ---- Surface sink -------------------------------------------------------------------------------------------- */

typedef struct heif_surface_sink
{
	df_load_diagnostic* diagnostic;
	dd_string format;
	df_image* surface;
	bool over_budget_wide;
} heif_surface_sink;

static size_t pixel_format_bytes(dd_pixel_format format)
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

static bool pixel_format_is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

static bool heif_sink_accept(void* ctx, const lf_frame_info* declared)
{
	heif_surface_sink* self = (heif_surface_sink*)ctx;
	const ld_size dimensions = {(int32_t)declared->source_width, (int32_t)declared->source_height};

	if (pixel_format_is_wide(declared->format) &&
	    df_files_exceeds_decode_budget(dimensions, (int32_t)pixel_format_bytes(declared->format)))
	{
		self->over_budget_wide = true;
		return false;
	}

	return !df_reject_over_budget_source(self->diagnostic, dimensions, self->format, 4);
}

static dd_image_slice heif_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	heif_surface_sink* self = (heif_surface_sink*)ctx;
	df_image* s = df_image_create(frame->format, (int32_t)frame->width, (int32_t)frame->height);
	if (s == NULL)
	{
		dd_image_slice empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}
	self->surface = s;
	return s->pixels;
}

static dd_status decode_with_libfiles(dd_file_reader reader, const lf_image_sink* sink, bool thumbnail, bool edit,
                                      bool map_to_srgb, bool gain_map, lf_decode_outcome* out)
{
	lf_decode_options options = lf_decode_options_default();
	const char* hevc = df_heif_hevc_decoder_id();
	if (hevc != NULL)
	{
		options.heif_hevc_decoder = df_cs(hevc);
	}
	options.heif_thumbnail = thumbnail;
	options.heif_gain_map = gain_map;
	options.allow_16bit = edit;
	options.keep_hdr = edit;
	options.map_to_srgb = map_to_srgb;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = lf_decode(&reader, &options, df_alloc(), &scratch, sink, out, &error);
	dd_arena_free(&scratch);
	return status;
}

/* ---- Scan and thumbnail -------------------------------------------------------------------------------------- */

static df_image* decode_heif_thumbnail(void* ctx, const dd_file_reader* s, bool* orientation_applied)
{
	(void)ctx;
	heif_surface_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.format = df_cs("HEIF thumbnail");

	lf_image_sink table;
	memset(&table, 0, sizeof table);
	table.ctx = &sink;
	table.accept = heif_sink_accept;
	table.allocate = heif_sink_allocate;

	lf_decode_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	const dd_status status = decode_with_libfiles(*s, &table, true, false, true, false, &outcome);
	if (status != DD_OK || sink.surface == NULL)
	{
		df_image_release(sink.surface);
		return NULL;
	}

	/* The thumbnail is a separate item with its own property list, so it is upright only if it
	   carries its own transform - the primary's does not reach it. */
	*orientation_applied = outcome.frame.transformed;
	return sink.surface;
}

df_file_scan_result df_scan_heif_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                          df_files* decoder)
{
	df_still_scan_extras extras;
	memset(&extras, 0, sizeof extras);
	extras.container_thumbnail = decode_heif_thumbnail;

	df_file_scan_result result = df_scan_still_libfiles(reader, intent, want_thumbnail, decoder, &extras);
	result.format = LF_IMAGE_FORMAT_HEIF;
	return result;
}

/* ---- Load ---------------------------------------------------------------------------------------------------- */

df_image* df_load_heif(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit, bool map_to_srgb)
{
	dd_view_file vf;
	vf.bytes = data;
	const dd_file_reader reader = dd_view_file_reader(&vf);

	heif_surface_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.diagnostic = diagnostic;
	sink.format = df_cs("HEIF");

	lf_image_sink table;
	memset(&table, 0, sizeof table);
	table.ctx = &sink;
	table.accept = heif_sink_accept;
	table.allocate = heif_sink_allocate;

	lf_decode_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	dd_status status = decode_with_libfiles(reader, &table, false, edit != NULL, map_to_srgb && edit == NULL, false,
	                                        &outcome);

	if (edit != NULL && sink.over_budget_wide)
	{
		/* Too large to edit at sixteen bits a channel or in HDR: at a byte a channel, an HDR picture shown as SDR,
		   as the display shows it. */
		df_image_release(sink.surface);
		sink.surface = NULL;
		sink.over_budget_wide = false;
		status = decode_with_libfiles(reader, &table, false, false, false, false, &outcome);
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

	/* libheif has already turned the pixels for the item's own 'irot'/'imir', and libfiles reports the
	   EXIF orientation only where it has not, so the image is never turned twice. */
	sink.surface->orientation = outcome.frame.orientation;
	return sink.surface;
}

/* ---- Gain map ------------------------------------------------------------------------------------------------ */

typedef struct heif_gain_map_sink
{
	bool probe;
	bool found;
	df_image* surface;
} heif_gain_map_sink;

static bool heif_gain_map_accept(void* ctx, const lf_frame_info* declared)
{
	heif_gain_map_sink* self = (heif_gain_map_sink*)ctx;
	self->found = true;
	if (self->probe)
	{
		return false;
	}
	const ld_size dimensions = {(int32_t)declared->source_width, (int32_t)declared->source_height};
	return !df_reject_over_budget_source(NULL, dimensions, df_cs("HEIF gain map"), 4);
}

static dd_image_slice heif_gain_map_allocate(void* ctx, const lf_frame_info* frame)
{
	heif_gain_map_sink* self = (heif_gain_map_sink*)ctx;
	df_image* map = df_image_create(DD_PIXEL_BGRX8, (int32_t)frame->width, (int32_t)frame->height);
	if (map == NULL)
	{
		dd_image_slice empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}
	self->surface = map;
	return map->pixels;
}

static bool load_heif_gain_map(dd_view_u8 data, bool probe, df_image** pixels, lf_gain_map_metadata* metadata)
{
	dd_view_file vf;
	vf.bytes = data;
	const dd_file_reader reader = dd_view_file_reader(&vf);

	heif_gain_map_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.probe = probe;

	lf_image_sink table;
	memset(&table, 0, sizeof table);
	table.ctx = &sink;
	table.accept = heif_gain_map_accept;
	table.allocate = heif_gain_map_allocate;

	lf_decode_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	const dd_status status = decode_with_libfiles(reader, &table, false, false, false, true, &outcome);

	if (probe)
	{
		df_image_release(sink.surface);
		return sink.found;
	}

	if (status != DD_OK || !outcome.frame.has_gain_map || sink.surface == NULL || pixels == NULL || metadata == NULL)
	{
		df_image_release(sink.surface);
		return false;
	}

	sink.surface->orientation = outcome.frame.orientation;
	*pixels = sink.surface;
	*metadata = outcome.frame.gain_map;
	return true;
}

df_image* df_load_heif_gain_map_owned(dd_view_u8 data, lf_gain_map_metadata* metadata)
{
	df_image* pixels = NULL;
	(void)load_heif_gain_map(data, false, &pixels, metadata);
	return pixels;
}

bool df_load_heif_gain_map(dd_view_u8 data, bool probe, df_gain_map_surface* out)
{
	if (probe || out == NULL)
	{
		return load_heif_gain_map(data, probe, NULL, NULL);
	}
	df_image* pixels = df_load_heif_gain_map_owned(data, &out->metadata);
	if (pixels == NULL)
	{
		return false;
	}
	out->pixels = pixels;
	return true;
}

/* ---- Primary decoder probe ----------------------------------------------------------------------------------- */

typedef struct heif_decoder_choice
{
	char decoder[LF_HEIF_DECODER_NAME_CAP];
} heif_decoder_choice;

static bool heif_choice_accept(void* ctx, const lf_frame_info* declared)
{
	heif_decoder_choice* self = (heif_decoder_choice*)ctx;
	df_text_copy(dd_slice_of((uint8_t*)self->decoder, sizeof self->decoder), df_cs(declared->heif_decoder));
	return false;
}

static dd_image_slice heif_choice_allocate(void* ctx, const lf_frame_info* frame)
{
	(void)ctx;
	(void)frame;
	dd_image_slice empty;
	memset(&empty, 0, sizeof empty);
	return empty;
}

const char* df_heif_primary_decoder_id(const dd_file_reader* reader)
{
	if (reader == NULL)
	{
		return NULL;
	}
	heif_decoder_choice sink;
	memset(&sink, 0, sizeof sink);

	lf_image_sink table;
	memset(&table, 0, sizeof table);
	table.ctx = &sink;
	table.accept = heif_choice_accept;
	table.allocate = heif_choice_allocate;

	lf_decode_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	(void)decode_with_libfiles(*reader, &table, false, false, false, false, &outcome); /* probe only */

	return sink.decoder[0] == '\0' ? NULL : df_heif_hevc_decoder_id();
}

/* ---- AVIF encode --------------------------------------------------------------------------------------------- */

static void avif_note_log(void* ctx, dd_string text)
{
	(void)ctx;
	df_log(df_cs("df_save_avif"), text);
}

df_encoded_image* df_save_avif(const df_image* surface_in, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, dd_orientation orientation_override,
                               dd_error* error)
{
	if (error != NULL)
	{
		memset(error, 0, sizeof *error);
	}
	if (surface_in == NULL || surface_in->pixels.pixels == NULL || surface_in->pixels.width <= 0 ||
	    surface_in->pixels.height <= 0 || params == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, df_cs("invalid surface"));
		return NULL;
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

	lf_avif_options options = lf_avif_options_default();
	options.lossless = params->avif_lossless;
	options.quality = params->avif_quality;
	options.bit_depth = params->avif_bit_depth;

	if (params->has_gain_map && params->gain_map.pixels != NULL && params->gain_map.pixels->pixels.pixels != NULL &&
	    params->gain_map.pixels->pixels.format != DD_PIXEL_NV12 &&
	    params->gain_map.pixels->pixels.format != DD_PIXEL_P010)
	{
		options.has_gain_map = true;
		options.gain_map.image = df_image_view(params->gain_map.pixels);
		options.gain_map.image.format = DD_PIXEL_BGRX8;
		options.gain_map.metadata = params->gain_map.metadata;
	}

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
	notes.note = avif_note_log;
	notes.ctx = NULL;

	dd_error local_err;
	memset(&local_err, 0, sizeof local_err);
	dd_error* err = error != NULL ? error : &local_err;
	const dd_status status = lf_encode_avif(&view, &embedded, &options, df_alloc(), &scratch, &writer, &notes, err);

	df_encoded_image* result = NULL;
	if (status != DD_OK)
	{
		df_log(df_cs("df_save_avif"), df_cs(err->text));
	}
	else
	{
		result = df_encoded_image_make(dd_memory_file_bytes(&mf), dimensions, DF_IMAGE_FORMAT_AVIF, turn);
	}

	dd_arena_free(&scratch);
	dd_arena_free(&output_arena);
	return result;
}
