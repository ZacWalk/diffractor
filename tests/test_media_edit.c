// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Media metadata write tests and the image editing model. Verifies metadata, rating, label,
// tag and location updates across containers and sidecars, Windows shell tag and property interop, bulk changes and
// their undo - the write gate a bulk write passes, each format read back - the edit
// operations (perspective, document detection, crop, temperature, preview, ICC/XMP round-trip), a JPEG
// repacked as a JPEG XL that keeps giving it back, converted or turned, and the metadata a lossless audio
// or video edit carries through the staged write.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app_commands.h"
#include "app_icons.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "app_util.h"
#include "av_format.h"
#include "files.h"
#include "files_codecs.h"
#include "media_edit.h"
#include "metadata.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_dates.h"
#include "model_index.h"
#include "model_items.h"
#include "model_location.h"
#include "model_property.h"
#include "model_search.h"
#include "model_tags.h"
#include "platform_media_shell.h"
#include "view_edit.h"
#include "view_locate.h"

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"

#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/hdr.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Static helpers ------------------------------------------------------------------------------------------ */

#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif

// A file update or shell write returns a result of about 8-9 KB. Written through a pointer by a call of its own, its
// copy lives in that call's frame and not in the test's, which has several of them.
DF_TEST_NOINLINE static void update_in_place_into(df_file_update_result* out, df_files* ff, dd_string path,
                                                  const df_metadata_edits* edits, dd_string xmp_name,
                                                  const df_rescan_spec* rescan)
{
	*out = df_files_update_in_place(ff, path, edits, NULL, NULL, false, xmp_name, rescan);
}

DF_TEST_NOINLINE static void update_into(df_file_update_result* out, df_files* ff, dd_string source,
                                         dd_string destination)
{
	*out = df_files_update(ff, source, destination, NULL, NULL, NULL, false, df_string_empty(), df_string_empty(), NULL,
	                       NULL);
}

DF_TEST_NOINLINE static void write_shell_tags_into(df_file_op_result* out, dd_string path, dd_view_string tags)
{
	*out = df_write_shell_tags(path, tags);
}

static bool is_windows_platform(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static int64_t make_date(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	const txt_day d = {year, month, day, hour, minute, second};
	return (int64_t)txt_date_from_day(d).intervals;
}

static dd_string path_combine_file(dd_string folder, dd_string name, dd_slice_u8 out)
{
	txt_str_out s = txt_str_out_make(out);
	txt_str_out_add(&s, folder);
	if (folder.len > 0 && folder.p[folder.len - 1] != '/' && folder.p[folder.len - 1] != '\\')
	{
		txt_str_out_byte(&s, is_windows_platform() ? '\\' : '/');
	}
	txt_str_out_add(&s, name);
	txt_str_out_byte(&s, 0);
	const dd_string full = txt_str_out_text(&s);
	return full.len > 0 ? dd_string_make(full.p, full.len - 1) : df_string_empty();
}

static dd_string path_with_extension(dd_string path, dd_string ext, dd_slice_u8 out)
{
	const dd_string old_ext = sys_path_extension(path);
	const size_t stem_len = path.len >= old_ext.len ? path.len - old_ext.len : path.len;
	txt_str_out s = txt_str_out_make(out);
	txt_str_out_add(&s, dd_string_make(path.p, stem_len));
	txt_str_out_add(&s, ext);
	txt_str_out_byte(&s, 0);
	const dd_string full = txt_str_out_text(&s);
	return full.len > 0 ? dd_string_make(full.p, full.len - 1) : df_string_empty();
}

static bool path_exists(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static uint64_t file_size_of(dd_string path)
{
	sys_file_info fi;
	if (sys_path_info(path, &fi, NULL) != DD_OK)
	{
		return 0;
	}
	return fi.size;
}

static int64_t file_modified_of(dd_string path)
{
	sys_file_info fi;
	if (sys_path_info(path, &fi, NULL) != DD_OK)
	{
		return 0;
	}
	return fi.modified;
}

static bool copy_test_file(dd_string from, dd_string to)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	sys_transfer_result res;
	memset(&res, 0, sizeof res);
	const dd_status st = sys_copy_file(from, to, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

static dd_string test_file_path(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return path_combine_file(folder, name, out);
}

static dd_string test_sub_file_path(dd_string sub, dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t sub_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string sub_folder = path_combine_file(folder, sub, dd_slice_of(sub_buf, sizeof sub_buf));
	return path_combine_file(sub_folder, name, out);
}

static bool str_contains(dd_string haystack, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (haystack.len < needle.len)
	{
		return false;
	}
	for (size_t i = 0; i <= haystack.len - needle.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static uint32_t read_be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool find_xtra_entry(dd_string path, dd_string wanted_name, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	df_array data;
	df_array_init(&data, 1);
	if (df_test_read_file(path, &data) != DD_OK)
	{
		df_array_free(&data);
		return false;
	}
	for (size_t pos = 0; pos + 12 <= data.count; ++pos)
	{
		const uint32_t entry_size = read_be32(data.p + pos);
		const uint32_t name_size = read_be32(data.p + pos + 4);
		if (entry_size < 12 || entry_size > data.count - pos || name_size > entry_size - 12)
		{
			continue;
		}
		const dd_string name = dd_string_make(data.p + pos + 8, name_size);
		if (dd_string_eq(name, wanted_name))
		{
			(void)df_array_append(out_bytes, dd_view_u8_make(data.p + pos, entry_size));
			df_array_free(&data);
			return true;
		}
	}
	df_array_free(&data);
	return false;
}

// Writing metadata updates xmp:ModifyDate, and on a file that carried no XMP the toolkit can add an
// xmp:CreateDate too, so neither is stable across a write. The capture time is: a write that moves
// it has destroyed when the photograph was taken (#184, #192). Assert that, then let the rest go.
static void reconcile_write_mutable_dates(dd_test* t, df_item_metadata* expected, const df_item_metadata* actual,
                                          const char* message, const char* file, int line)
{
	df_expect_date_eq(t, df_date_pack_original(&expected->dates), df_date_pack_original(&actual->dates), message, file,
	                  line);
	expected->dates = actual->dates;
}

static dd_string make_unique_tags(dd_string tags1_str, const df_tag_set* tags2)
{
	df_tag_set ts;
	df_tag_set_init(&ts);
	if (tags1_str.len > 0)
	{
		(void)df_tag_set_parse(&ts, tags1_str);
	}
	if (tags2 != NULL)
	{
		(void)df_tag_set_add(&ts, tags2);
	}
	(void)df_tag_set_make_unique(&ts);
	uint8_t buf[DF_MESSAGE_CAP];
	const dd_string joined = df_tag_set_to_string(&ts, df_cs(" "), true, dd_slice_of(buf, sizeof buf));
	const dd_string interned = df_intern(joined);
	df_tag_set_free(&ts);
	return interned;
}

static bool point_inside_quadd(df_quadd polygon, df_pointd point)
{
	double sign = 0.0;
	for (int32_t edge = 0; edge < 4; ++edge)
	{
		const df_pointd start = polygon.points[edge];
		const df_pointd end = polygon.points[(edge + 1) % 4];
		const double cross = (end.x - start.x) * (point.y - start.y) - (end.y - start.y) * (point.x - start.x);
		if (edge == 0)
		{
			sign = cross;
		}
		else if (sign * cross < -0.0001)
		{
			return false;
		}
	}
	return true;
}

static double point_dist(df_pointd a, df_pointd b)
{
	const double dx = a.x - b.x;
	const double dy = a.y - b.y;
	return sqrt(dx * dx + dy * dy);
}

static df_quadd quadd_from_rect(double x, double y, double w, double h)
{
	df_quadd q;
	q.points[0] = (df_pointd){x, y};
	q.points[1] = (df_pointd){x + w, y};
	q.points[2] = (df_pointd){x + w, y + h};
	q.points[3] = (df_pointd){x, y + h};
	return q;
}

static ld_size scale_dimensions_within(ld_size dims, int32_t max_dim)
{
	if (dims.width <= 0 || dims.height <= 0 || max_dim <= 0)
	{
		return (ld_size){0, 0};
	}
	if (dims.width <= max_dim && dims.height <= max_dim)
	{
		return dims;
	}
	if (dims.width >= dims.height)
	{
		const int32_t h = (int32_t)llround((double)dims.height * (double)max_dim / (double)dims.width);
		return (ld_size){max_dim, h > 1 ? h : 1};
	}
	const int32_t w = (int32_t)llround((double)dims.width * (double)max_dim / (double)dims.height);
	return (ld_size){w > 1 ? w : 1, max_dim};
}

static df_image* transform_image(const df_image* src, draw_simple_transform tr)
{
	if (src == NULL || tr == DRAW_SIMPLE_NONE)
	{
		return NULL;
	}
	const bool swaps = draw_simple_transform_swaps(tr);
	const int32_t w = swaps ? src->pixels.height : src->pixels.width;
	const int32_t h = swaps ? src->pixels.width : src->pixels.height;
	df_image* dst = df_image_create(src->pixels.format, w, h);
	if (dst == NULL)
	{
		return NULL;
	}
	if (draw_surface_transform(df_image_view(src), tr, dst->pixels) != DD_OK)
	{
		df_image_release(dst);
		return NULL;
	}
	return dst;
}

static uint32_t image_get_pixel(const df_image* img, int32_t x, int32_t y)
{
	uint32_t px = 0;
	(void)draw_surface_get_pixel(df_image_view(img), x, y, &px);
	return px;
}

static void image_set_pixel(df_image* img, int32_t x, int32_t y, uint32_t colour)
{
	(void)draw_surface_set_pixel(img->pixels, x, y, colour);
}

static uint32_t make_rgb(int32_t r, int32_t g, int32_t b)
{
	return UINT32_C(0xFF000000) | (((uint32_t)r & 0xFFu) << 16) | (((uint32_t)g & 0xFFu) << 8) | ((uint32_t)b & 0xFFu);
}

/* Encodes view as JPEG using libfiles' encoder into out_bytes (uint8_t). Returns false on refusal. */
static bool encode_jpeg_bytes(dd_test* t, const dd_image_view* view, const lf_embedded_metadata* metadata,
                              const lf_jpeg_options* options, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	lf_jpeg_encoder* encoder = NULL;
	if (lf_jpeg_encoder_create(t->alloc, &encoder) != DD_OK)
	{
		return false;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_arena mf_arena;
	dd_arena_init_growable(&mf_arena, t->alloc, 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &mf_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	const dd_status st = lf_jpeg_encoder_encode(encoder, view, metadata, options, &scratch, &writer, NULL, NULL);
	if (st == DD_OK)
	{
		(void)df_array_append(out_bytes, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&mf_arena);
	dd_arena_free(&scratch);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	return st == DD_OK;
}

/* Turns jpeg losslessly by orientation using libfiles' transformer into out_bytes. */
static bool turned_jpeg_bytes(dd_test* t, dd_view_u8 jpeg, dd_orientation orientation, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	lf_jpeg_transformer* transformer = NULL;
	lf_jpeg_encoder* encoder = NULL;
	if (lf_jpeg_transformer_create(t->alloc, &transformer) != DD_OK)
	{
		return false;
	}
	if (lf_jpeg_encoder_create(t->alloc, &encoder) != DD_OK)
	{
		lf_jpeg_transformer_destroy(transformer, t->alloc);
		return false;
	}
	dd_arena mf_arena;
	dd_arena_init_growable(&mf_arena, t->alloc, 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &mf_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	lf_lossless_turn turn;
	memset(&turn, 0, sizeof turn);
	const dd_status st = lf_jpeg_transformer_turn(transformer, jpeg, encoder, orientation, UINT64_MAX, &writer, &turn,
	                                              NULL);
	if (st == DD_OK)
	{
		(void)df_array_append(out_bytes, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&mf_arena);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	return st == DD_OK;
}

/* Repacks jpeg as a lossless JPEG XL into out_bytes. */
static bool repacked_jxl_bytes(dd_test* t, dd_view_u8 jpeg, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_arena mf_arena;
	dd_arena_init_growable(&mf_arena, t->alloc, 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &mf_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	const dd_status st = lf_transcode_jpeg_to_jxl(jpeg, 7, NULL, t->alloc, &scratch, &writer, NULL, NULL);
	if (st == DD_OK)
	{
		(void)df_array_append(out_bytes, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&mf_arena);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

/* Attaches gain_map after primary into out_bytes. */
static bool jpeg_with_gain_map_bytes(dd_test* t, dd_view_u8 primary, dd_view_u8 gain_map, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_arena mf_arena;
	dd_arena_init_growable(&mf_arena, t->alloc, 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &mf_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	const dd_status st = lf_attach_jpeg_gain_map(primary, gain_map, t->alloc, &scratch, &writer, NULL);
	if (st == DD_OK)
	{
		(void)df_array_append(out_bytes, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&mf_arena);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

/* Reconstructs the JPEG a repacked JPEG XL gives back into out_bytes. */
static bool given_back_jpeg_bytes(dd_test* t, dd_view_u8 jxl, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_arena mf_arena;
	dd_arena_init_growable(&mf_arena, t->alloc, 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &mf_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	const dd_status st = lf_reconstruct_jpeg(jxl, t->alloc, &scratch, &writer, NULL);
	if (st == DD_OK)
	{
		(void)df_array_append(out_bytes, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&mf_arena);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

/* Reads the packet a file holds, packed into *out_packet (caller frees with dd_block_free). */
static bool packet_of_bytes(dd_test* t, dd_view_u8 file, const lf_packet_result** out_packet)
{
	*out_packet = NULL;
	dd_view_file mf = {.bytes = file};
	const dd_file_reader reader = dd_view_file_reader(&mf);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = t->alloc;
	const dd_status st = lf_read_packet(&reader, NULL, t->alloc, &scratch, &pack, out_packet, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK && *out_packet != NULL;
}

static bool scan_still_block_bytes(dd_test* t, dd_view_u8 file, const lf_scan_parts** out_scan)
{
	*out_scan = NULL;
	dd_view_file mf = {.bytes = file};
	const dd_file_reader reader = dd_view_file_reader(&mf);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = t->alloc;
	const dd_status st = lf_scan_pack(&reader, NULL, &scratch, &pack, out_scan, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK && *out_scan != NULL;
}

/* A JPEG libfiles' encoder writes of a picture dark on its left half and bright on its right, one channel
   or four, with the XMP packet given. */
static bool half_bright_jpeg_bytes(dd_test* t, ld_size extent, bool grey, dd_string xmp, df_array* out_bytes)
{
	const int32_t channels = grey ? 1 : 4;
	const size_t pixel_bytes = (size_t)extent.width * (size_t)extent.height * (size_t)channels;
	df_array pixels;
	df_array_init(&pixels, 1);
	if (df_array_reserve(&pixels, pixel_bytes) != DD_OK)
	{
		df_array_free(&pixels);
		return false;
	}
	memset(pixels.p, 255, pixel_bytes);
	pixels.count = pixel_bytes;

	for (int32_t y = 0; y < extent.height; ++y)
	{
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint8_t level = (uint8_t)(x < extent.width / 2 ? 40 : 215);
			uint8_t* const pixel = pixels.p + ((size_t)y * (size_t)extent.width + (size_t)x) * (size_t)channels;
			const int32_t limit = channels < 3 ? channels : 3;
			for (int32_t c = 0; c < limit; ++c)
			{
				pixel[c] = level;
			}
		}
	}

	lf_embedded_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	metadata.xmp = dd_string_bytes(xmp);
	lf_jpeg_options options = lf_jpeg_options_default();
	options.quality = 95;
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.pixels = pixels.p;
	view.stride = (size_t)extent.width * (size_t)channels;
	view.width = extent.width;
	view.height = extent.height;
	view.format = grey ? DD_PIXEL_GRAY8 : DD_PIXEL_BGRX8;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	const bool ok = encode_jpeg_bytes(t, &view, &metadata, &options, out_bytes);
	df_array_free(&pixels);
	return ok;
}

/* ---- Bitmap Edit tests --------------------------------------------------------------------------------------- */

static void should_apply_perspective_correction(dd_test* t)
{
	df_image* const source = df_image_create(DD_PIXEL_BGRX8, 16, 12);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}

	for (int32_t y = 0; y < 12; ++y)
	{
		for (int32_t x = 0; x < 16; ++x)
		{
			image_set_pixel(source, x, y, make_rgb(x * 16, y * 20, 64));
		}
	}

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.perspective_horizontal = 0.4;
	edits.perspective_vertical = -0.25;
	const df_image* const corrected = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
	if (!DD_EXPECT(t, corrected != NULL))
	{
		df_image_release(source);
		return;
	}

	df_expect_bool_eq(t, true,
	                  source->pixels.width == corrected->pixels.width &&
	                      source->pixels.height == corrected->pixels.height,
	                  "perspective dimensions", __FILE__, __LINE__);
	const dd_image_view va = df_image_view(source);
	const dd_image_view vb = df_image_view(corrected);
	df_expect_bool_eq(t, true, draw_surface_pixel_difference(&va, &vb) == DRAW_DIFFERENCE_NOT_EQUAL,
	                  "perspective changes pixels", __FILE__, __LINE__);
	df_image_release(corrected);

	const ld_size dims = {source->pixels.width, source->pixels.height};
	edits.crop = df_quadd_from_size(dims);
	const df_quadd valid = df_image_edits_perspective_bounds(&edits, dims);
	const df_quadd crop = df_image_edits_effective_crop_bounds(&edits, dims);
	df_expect_bool_eq(t, true, df_quadd_bounding_rect(crop).width < (double)source->pixels.width,
	                  "perspective crop narrows invalid edges", __FILE__, __LINE__);
	for (int32_t corner = 0; corner < 4; ++corner)
	{
		df_expect_bool_eq(t, true, point_inside_quadd(valid, crop.points[corner]), "perspective crop corner is valid",
		                  __FILE__, __LINE__);
	}

	const df_quadd base_q = df_quadd_from_size(dims);
	const df_quadd rotated_bounds = df_quadd_rotate(base_q, 20.0, df_quadd_center_point(base_q));
	edits.crop = rotated_bounds;
	const df_quadd rotated_valid = df_image_edits_perspective_bounds(&edits, dims);
	const df_quadd rotated_crop = df_image_edits_effective_crop_bounds(&edits, dims);
	for (int32_t corner = 0; corner < 4; ++corner)
	{
		df_expect_bool_eq(t, true, point_inside_quadd(rotated_valid, rotated_crop.points[corner]),
		                  "rotated perspective crop corner is valid", __FILE__, __LINE__);
	}

	edits.perspective_horizontal = 0.0;
	edits.perspective_vertical = 0.0;
	memset(&edits.crop, 0, sizeof edits.crop);
	const df_image* const identity = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
	df_expect_bool_eq(t, true, identity == source, "zero perspective preserves surface", __FILE__, __LINE__);
	df_image_release(identity);
	df_image_release(source);
}

static void should_fit_document_correction_to_controls(dd_test* t)
{
	const ld_size extent = {400, 300};
	const double horizontal = 0.30;
	const double vertical = -0.18;

	// A page filling this rectangle once corrected must have been photographed at these corners.
	const df_quadd page_in_output = quadd_from_rect(60.0, 50.0, 280.0, 200.0);
	df_pointd corners[4];

	for (int32_t index = 0; index < 4; ++index)
	{
		const double nx = page_in_output.points[index].x / (double)extent.width - 0.5;
		const double ny = page_in_output.points[index].y / (double)extent.height - 0.5;
		const double denominator = 1.0 + horizontal * nx + vertical * ny;
		corners[index].x = (0.5 + nx / denominator) * (double)extent.width;
		corners[index].y = (0.5 + ny / denominator) * (double)extent.height;
	}

	const df_document_correction correction = df_fit_document_correction(corners, extent, DD_ORIENTATION_TOP_LEFT);
	df_expect_bool_eq(t, true, df_document_correction_valid(&correction), "document correction fits", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, fabs(correction.perspective_horizontal - horizontal) < 0.01,
	                  "recovers horizontal perspective", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(correction.perspective_vertical - vertical) < 0.01, "recovers vertical perspective",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(correction.straighten) < 0.5, "rectified page needs no straighten", __FILE__,
	                  __LINE__);

	// The crop stays a rectangle the user can adjust, and needs no clipping because it is already
	// inside the warped image.
	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.perspective_horizontal = correction.perspective_horizontal;
	edits.perspective_vertical = correction.perspective_vertical;
	edits.crop = correction.crop;
	df_expect_bool_eq(t, true,
	                  fabs(df_quadd_angle(df_image_edits_crop_bounds(&edits, extent)) - correction.straighten) < 0.5,
	                  "crop angle matches straighten", __FILE__, __LINE__);

	const df_quadd effective = df_image_edits_effective_crop_bounds(&edits, extent);

	for (int32_t corner = 0; corner < 4; ++corner)
	{
		df_expect_bool_eq(t, true, point_dist(correction.crop.points[corner], page_in_output.points[corner]) < 2.0,
		                  "crop matches the page", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, point_dist(correction.crop.points[corner], effective.points[corner]) < 0.5,
		                  "crop needs no clipping", __FILE__, __LINE__);
	}
}

static void should_detect_only_clear_document_regions(dd_test* t)
{
	df_image* const document = df_image_create(DD_PIXEL_BGRX8, 160, 120);
	if (!DD_EXPECT(t, document != NULL))
	{
		return;
	}
	const df_pointd corners[4] = {{24.0, 18.0}, {140.0, 12.0}, {132.0, 108.0}, {18.0, 100.0}};
	for (int32_t y = 0; y < 120; ++y)
	{
		for (int32_t x = 0; x < 160; ++x)
		{
			bool inside = true;
			for (int32_t edge = 0; edge < 4; ++edge)
			{
				const df_pointd a = corners[edge];
				const df_pointd b = corners[(edge + 1) % 4];
				if ((b.x - a.x) * ((double)y + 0.5 - a.y) - (b.y - a.y) * ((double)x + 0.5 - a.x) < 0.0)
				{
					inside = false;
					break;
				}
			}
			image_set_pixel(document, x, y, inside ? make_rgb(238, 236, 232) : make_rgb(40, 55, 70));
		}
	}

	const ld_size doc_dims = {document->pixels.width, document->pixels.height};
	const df_document_detection_result detected = df_detect_document(document, doc_dims);
	df_expect_bool_eq(t, true, df_document_detection_result_valid(&detected), "detects clear document", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, detected.extent.width > 100 && detected.extent.height > 80,
	                  "document extent is plausible", __FILE__, __LINE__);
	df_image_release(document);

	df_image* const ambiguous = df_image_create(DD_PIXEL_BGRX8, 160, 120);
	if (!DD_EXPECT(t, ambiguous != NULL))
	{
		return;
	}
	for (int32_t y = 0; y < 120; ++y)
	{
		for (int32_t x = 0; x < 160; ++x)
		{
			image_set_pixel(ambiguous, x, y, make_rgb(220, 220, 220));
		}
	}
	const ld_size amb_dims = {ambiguous->pixels.width, ambiguous->pixels.height};
	const df_document_detection_result amb_det = df_detect_document(ambiguous, amb_dims);
	df_expect_bool_eq(t, true, !df_document_detection_result_valid(&amb_det), "rejects borderless bright image",
	                  __FILE__, __LINE__);
	df_image_release(ambiguous);
}

static void should_detect_photographed_document(dd_test* t)
{
	df_files loader;
	if (!DD_EXPECT_OK(t, df_files_init(&loader)))
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string doc_path = test_sub_file_path(df_cs("excluded1"), df_cs("document.png"),
	                                              dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(&loader, doc_path, false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const surface = df_file_load_result_to_surface(&loaded, (ld_size){768, 768}, false, NULL, 0,
	                                                               DF_DECODE_INTENT_DISPLAY);
	const ld_size loaded_dims = df_file_load_result_dimensions(&loaded);
	const df_document_detection_result detected = df_detect_document(surface, loaded_dims);

	df_expect_bool_eq(t, true, df_document_detection_result_valid(&detected), "detects photographed document", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true,
	                  detected.extent.width > loaded_dims.width / 2 &&
	                      detected.extent.height > loaded_dims.height / 2 &&
	                      detected.extent.width <= loaded_dims.width && detected.extent.height <= loaded_dims.height,
	                  "photographed document extent is plausible", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, detected.extent.height > detected.extent.width, "photographed document remains portrait",
	                  __FILE__, __LINE__);

	df_image_release(surface);
	df_file_load_result_free(&loaded);
	df_files_free(&loader);
}

static void should_detect_document_at_image_edge(dd_test* t)
{
	df_image* const document = df_image_create(DD_PIXEL_BGRX8, 160, 120);
	if (!DD_EXPECT(t, document != NULL))
	{
		return;
	}
	for (int32_t y = 0; y < 120; ++y)
	{
		for (int32_t x = 0; x < 160; ++x)
		{
			const bool inside = x < 130 && y < 100;
			image_set_pixel(document, x, y, inside ? make_rgb(238, 236, 232) : make_rgb(40, 55, 70));
		}
	}

	const df_document_detection_result detected = df_detect_document(document, (ld_size){document->pixels.width,
	                                                                                     document->pixels.height});
	df_expect_bool_eq(t, true, df_document_detection_result_valid(&detected), "detects document touching image edge",
	                  __FILE__, __LINE__);
	df_image_release(document);
}

static void should_detect_low_contrast_document(dd_test* t)
{
	df_image* const document = df_image_create(DD_PIXEL_BGRX8, 240, 180);
	if (!DD_EXPECT(t, document != NULL))
	{
		return;
	}
	const df_pointd corners[4] = {{34.0, 22.0}, {210.0, 30.0}, {202.0, 160.0}, {26.0, 152.0}};
	for (int32_t y = 0; y < 180; ++y)
	{
		for (int32_t x = 0; x < 240; ++x)
		{
			bool inside = true;
			for (int32_t edge = 0; edge < 4; ++edge)
			{
				const df_pointd a = corners[edge];
				const df_pointd b = corners[(edge + 1) % 4];
				if ((b.x - a.x) * ((double)y + 0.5 - a.y) - (b.y - a.y) * ((double)x + 0.5 - a.x) < 0.0)
				{
					inside = false;
					break;
				}
			}
			// Lighting ramp overlaps page and surround tones, so no global threshold separates them.
			const int32_t level = (int32_t)llround((inside ? 148.0 : 120.0) + 70.0 * (double)x / 240.0);
			image_set_pixel(document, x, y, make_rgb(level, level, level));
		}
	}

	const df_document_detection_result detected = df_detect_document(document, (ld_size){document->pixels.width,
	                                                                                     document->pixels.height});
	df_expect_bool_eq(t, true, df_document_detection_result_valid(&detected), "detects low contrast document", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, detected.extent.width > 140 && detected.extent.width < 210,
	                  "low contrast document width", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, detected.extent.height > 100 && detected.extent.height < 160,
	                  "low contrast document height", __FILE__, __LINE__);
	df_image_release(document);
}

static void should_crop_without_resampling(dd_test* t)
{
	df_image* const source = df_image_create(DD_PIXEL_BGRX8, 16, 12);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}

	for (int32_t y = 0; y < 12; ++y)
	{
		for (int32_t x = 0; x < 16; ++x)
		{
			// Alternating extremes, so any interpolation shows up immediately as a mid tone.
			image_set_pixel(source, x, y, ((x + y) & 1) != 0 ? make_rgb(255, 255, 255) : make_rgb(0, 0, 0));
		}
	}

	// A crop dragged in the view lands on fractional source pixels.
	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = quadd_from_rect(3.4, 2.6, 8.0, 6.0);

	const df_image* const cropped = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
	if (!DD_EXPECT(t, cropped != NULL))
	{
		df_image_release(source);
		return;
	}
	df_expect_bool_eq(t, true, cropped->pixels.width == 8 && cropped->pixels.height == 6, "crop extent", __FILE__,
	                  __LINE__);

	for (int32_t y = 0; y < cropped->pixels.height; ++y)
	{
		for (int32_t x = 0; x < cropped->pixels.width; ++x)
		{
			df_expect_u32_eq(t, image_get_pixel(source, 3 + x, 3 + y), image_get_pixel(cropped, x, y),
			                 "crop copies source pixels", __FILE__, __LINE__);
		}
	}

	df_image_release(cropped);
	df_image_release(source);
}

static void should_apply_temperature_and_tint(dd_test* t)
{
	df_image* const source = df_image_create(DD_PIXEL_BGRX8, 1, 1);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}
	image_set_pixel(source, 0, 0, make_rgb(128, 128, 128));

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.temperature = 0.5;
	edits.tint = 0.25;
	const df_image* const adjusted_img = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
	if (!DD_EXPECT(t, adjusted_img != NULL))
	{
		df_image_release(source);
		return;
	}
	const uint32_t adjusted = image_get_pixel(adjusted_img, 0, 0);
	const uint32_t adjusted_red = (adjusted >> 16) & 0xFFu;
	const uint32_t adjusted_green = (adjusted >> 8) & 0xFFu;
	const uint32_t adjusted_blue = adjusted & 0xFFu;

	df_expect_bool_eq(t, true, adjusted_red > adjusted_blue, "temperature warms neutral pixel", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, adjusted_green < adjusted_red, "positive tint reduces green", __FILE__, __LINE__);

	df_image_release(adjusted_img);
	df_image_release(source);
}

static df_image* make_cast_ramp(double red, double green, double blue)
{
	df_image* const ramp = df_image_create(DD_PIXEL_BGRX8, 176, 1);
	if (ramp == NULL)
	{
		return NULL;
	}
	uint8_t* const row = ramp->pixels.pixels;
	for (int32_t x = 0; x < 176; ++x)
	{
		const double level = 40.0 + (double)x;
		const double r = round(level * red);
		const double g = round(level * green);
		const double b = round(level * blue);
		row[x * 4 + 0] = (uint8_t)(b > 255.0 ? 255.0 : b);
		row[x * 4 + 1] = (uint8_t)(g > 255.0 ? 255.0 : g);
		row[x * 4 + 2] = (uint8_t)(r > 255.0 ? 255.0 : r);
		row[x * 4 + 3] = 255;
	}
	return ramp;
}

static double red_over_blue(const df_image* s)
{
	double red = 0.0;
	double blue = 0.0;
	for (int32_t x = 0; x < s->pixels.width; ++x)
	{
		blue += (double)s->pixels.pixels[x * 4 + 0];
		red += (double)s->pixels.pixels[x * 4 + 2];
	}
	return red / blue;
}

// Auto colour reads a cast from the near-neutral pixels and asks for the white balance that removes it. It
// once read the first byte - blue, in a packed surface - as red, and so warmed a warm picture further.
static void should_auto_colour_against_a_cast(dd_test* t)
{
	struct
	{
		draw_grade grade;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_image* const warm = make_cast_ramp(1.12, 1.0, 0.85);
	if (!DD_EXPECT(t, warm != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_auto_color_settings settings;
	const bool measured = df_analyze_auto_color(warm, &settings);
	if (!df_expect_bool_eq(t, true, measured, "a warm picture is measured", __FILE__, __LINE__))
	{
		df_image_release(warm);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_expect_bool_eq(t, true, settings.temperature < -0.2, "a warm cast asks for a cooler temperature", __FILE__,
	                  __LINE__);

	draw_grade_set(&fixture_scratch->grade, settings.vibrance, 0.0, settings.darks, settings.midtones, settings.lights,
	               settings.contrast, settings.brightness, settings.temperature, settings.tint);
	df_image* const corrected = df_image_create(warm->pixels.format, warm->pixels.width, warm->pixels.height);
	if (DD_EXPECT(t, corrected != NULL))
	{
		(void)draw_grade_apply(&fixture_scratch->grade, df_image_view(warm), corrected->pixels);
		df_expect_bool_eq(t, true, red_over_blue(corrected) < red_over_blue(warm) - 0.1,
		                  "and applying it takes the cast out", __FILE__, __LINE__);
		df_image_release(corrected);
	}
	df_image_release(warm);

	df_image* const cool_img = make_cast_ramp(0.85, 1.0, 1.12);
	df_auto_color_settings cool = {0};
	const bool has_cool = cool_img != NULL && df_analyze_auto_color(cool_img, &cool);
	df_expect_bool_eq(t, true, has_cool && cool.temperature > 0.2, "a cool cast asks for a warmer temperature",
	                  __FILE__, __LINE__);
	df_image_release(cool_img);

	df_image* const green_img = make_cast_ramp(0.95, 1.1, 0.95);
	df_auto_color_settings green = {0};
	const bool has_green = green_img != NULL && df_analyze_auto_color(green_img, &green);
	df_expect_bool_eq(t, true, has_green && green.tint > 0.1, "a green cast asks for tint towards magenta", __FILE__,
	                  __LINE__);
	df_image_release(green_img);

	df_image* const neutral_img = make_cast_ramp(1.0, 1.0, 1.0);
	df_auto_color_settings neutral = {0};
	const bool has_neutral = neutral_img != NULL && df_analyze_auto_color(neutral_img, &neutral);
	df_expect_bool_eq(t, true, has_neutral && fabs(neutral.temperature) < 0.01 && fabs(neutral.tint) < 0.01,
	                  "a neutral picture needs no white balance", __FILE__, __LINE__);
	df_image_release(neutral_img);

	df_image* const flat = df_image_create(DD_PIXEL_BGRX8, 1, 1);
	if (flat != NULL)
	{
		image_set_pixel(flat, 0, 0, make_rgb(128, 128, 128));
		df_auto_color_settings flat_settings = {0};
		const bool measured_flat = df_analyze_auto_color(flat, &flat_settings);
		df_expect_bool_eq(t, true,
		                  measured_flat && flat_settings.brightness == 0.0 && flat_settings.contrast == 0.0 &&
		                      flat_settings.darks == 0.0 && flat_settings.midtones == 0.0 &&
		                      flat_settings.lights == 0.0 && flat_settings.vibrance == 0.0,
		                  "a one-pixel flat picture does not invent a tone range", __FILE__, __LINE__);
		df_image_release(flat);
	}

	df_image* const saturated = df_image_create(DD_PIXEL_BGRX8, 16, 16);
	if (saturated != NULL)
	{
		for (int32_t y = 0; y < 16; ++y)
		{
			for (int32_t x = 0; x < 16; ++x)
			{
				image_set_pixel(saturated, x, y, make_rgb(24, 48, 192));
			}
		}
		df_auto_color_settings saturated_settings = {0};
		const bool measured_saturated = df_analyze_auto_color(saturated, &saturated_settings);
		df_expect_bool_eq(t, true,
		                  measured_saturated && fabs(saturated_settings.temperature) < 0.01 &&
		                      fabs(saturated_settings.tint) < 0.01,
		                  "an intentional saturated colour is not treated as a neutral cast", __FILE__, __LINE__);
		df_image_release(saturated);
	}

	df_image* const dim = df_image_create(DD_PIXEL_BGRX8, 176, 1);
	if (dim != NULL)
	{
		double before_mean = 0.0;
		for (int32_t x = 0; x < 176; ++x)
		{
			const int32_t level = 10 + x * 145 / 175;
			image_set_pixel(dim, x, 0, make_rgb(level, level, level));
			before_mean += (double)level;
		}
		before_mean /= 176.0;

		df_auto_color_settings dim_settings = {0};
		const bool measured_dim = df_analyze_auto_color(dim, &dim_settings);
		draw_grade_set(&fixture_scratch->grade, dim_settings.vibrance, 0.0, dim_settings.darks, dim_settings.midtones,
		               dim_settings.lights, dim_settings.contrast, dim_settings.brightness, dim_settings.temperature,
		               dim_settings.tint);
		df_image* const lifted = df_image_create(dim->pixels.format, dim->pixels.width, dim->pixels.height);
		const bool graded_dim = measured_dim && lifted != NULL &&
		                        draw_grade_apply(&fixture_scratch->grade, df_image_view(dim), lifted->pixels) == DD_OK;
		double after_mean = 0.0;
		if (graded_dim)
		{
			for (int32_t x = 0; x < 176; ++x)
			{
				after_mean += (double)((image_get_pixel(lifted, x, 0) >> 8) & 0xffu);
			}
			after_mean /= 176.0;
		}
		df_expect_bool_eq(t, true, graded_dim && after_mean > before_mean + 24.0,
		                  "auto colour lifts an underexposed picture without treating it as a flat cast", __FILE__,
		                  __LINE__);
		df_image_release(lifted);
		df_image_release(dim);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static df_sized quadd_actual_extent(df_quadd q)
{
	const double w = hypot(q.points[1].x - q.points[0].x, q.points[1].y - q.points[0].y);
	const double h = hypot(q.points[2].x - q.points[1].x, q.points[2].y - q.points[1].y);
	return (df_sized){w, h};
}

static void should_initialize_edit_rotation_from_orientation(dd_test* t)
{
	const ld_size landscape = {120, 80};
	const df_quadd top_left = df_edit_view_state_initial_crop(landscape, DD_ORIENTATION_TOP_LEFT);
	const df_quadd right_top = df_edit_view_state_initial_crop(landscape, DD_ORIENTATION_RIGHT_TOP);
	const df_quadd bottom_right = df_edit_view_state_initial_crop(landscape, DD_ORIENTATION_BOTTOM_RIGHT);
	const df_quadd left_bottom = df_edit_view_state_initial_crop(landscape, DD_ORIENTATION_LEFT_BOTTOM);

	df_expect_f64_eq(t, 0.0, df_quadd_angle(top_left), "top-left rotation", __FILE__, __LINE__);
	df_expect_f64_eq(t, -90.0, df_quadd_angle(right_top), "right-top rotation", __FILE__, __LINE__);
	df_expect_f64_eq(t, 180.0, fabs(df_quadd_angle(bottom_right)), "bottom-right rotation", __FILE__, __LINE__);
	df_expect_f64_eq(t, 90.0, df_quadd_angle(left_bottom), "left-bottom rotation", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, quadd_actual_extent(right_top).height > quadd_actual_extent(right_top).width,
	                  "right-top orientation is portrait", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, quadd_actual_extent(left_bottom).height > quadd_actual_extent(left_bottom).width,
	                  "left-bottom orientation is portrait", __FILE__, __LINE__);

	df_image* const source = df_image_create(DD_PIXEL_BGRX8, 3, 2);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 3; ++x)
		{
			image_set_pixel(source, x, y, make_rgb(10 + x + y * 3, 0, 0));
		}
	}

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_edit_view_state_initial_crop((ld_size){source->pixels.width, source->pixels.height},
	                                             DD_ORIENTATION_RIGHT_TOP);
	const df_image* const edited = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
	df_image* const displayed = transform_image(source, draw_orientation_transform(DD_ORIENTATION_RIGHT_TOP));
	if (DD_EXPECT(t, edited != NULL && displayed != NULL))
	{
		df_expect_bool_eq(t, true,
		                  displayed->pixels.width == edited->pixels.width &&
		                      displayed->pixels.height == edited->pixels.height,
		                  "right-top edit dimensions match image view", __FILE__, __LINE__);
		for (int32_t y = 0; y < edited->pixels.height; ++y)
		{
			for (int32_t x = 0; x < edited->pixels.width; ++x)
			{
				df_expect_u32_eq(t, image_get_pixel(displayed, x, y), image_get_pixel(edited, x, y),
				                 "right-top edit pixels match image view", __FILE__, __LINE__);
			}
		}
	}
	df_image_release(displayed);
	df_image_release(edited);
	df_image_release(source);
}

static void assert_rotate_orientation(dd_test* t, dd_orientation orientation, const char* message)
{
	df_image* const source = df_image_create(DD_PIXEL_BGRX8, 3, 2);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 3; ++x)
		{
			image_set_pixel(source, x, y, make_rgb(10 + x + y * 3, 0, 0));
		}
	}

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_rotate_command_crop_bounds((ld_size){source->pixels.width, source->pixels.height}, orientation,
	                                           DRAW_SIMPLE_ROT_90, true);
	const df_image* const actual = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
	df_image* const displayed = transform_image(source, draw_orientation_transform(orientation));
	df_image* const expected = displayed != NULL ? transform_image(displayed, DRAW_SIMPLE_ROT_270) : NULL;

	df_expect_bool_eq(t, true, actual != NULL, message, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, expected != NULL, message, __FILE__, __LINE__);
	if (actual != NULL && expected != NULL)
	{
		df_expect_bool_eq(t, true,
		                  expected->pixels.width == actual->pixels.width &&
		                      expected->pixels.height == actual->pixels.height,
		                  message, __FILE__, __LINE__);
		for (int32_t y = 0; y < actual->pixels.height; ++y)
		{
			for (int32_t x = 0; x < actual->pixels.width; ++x)
			{
				df_expect_u32_eq(t, image_get_pixel(expected, x, y), image_get_pixel(actual, x, y), message, __FILE__,
				                 __LINE__);
			}
		}
	}

	df_image_release(expected);
	df_image_release(displayed);
	df_image_release(actual);
	df_image_release(source);
}

static void should_rotate_displayed_oriented_pixels_clockwise(dd_test* t)
{
	assert_rotate_orientation(t, DD_ORIENTATION_RIGHT_TOP, "right_top");
	assert_rotate_orientation(t, DD_ORIENTATION_LEFT_BOTTOM, "left_bottom");
}

static void should_build_rotated_edit_preview_surface(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	const ld_size source_dimensions = df_file_load_result_dimensions(&loaded);
	const df_image* const source = df_file_load_result_to_surface(&loaded,
	                                                              scale_dimensions_within(source_dimensions, 192),
	                                                              false, NULL, 0, DF_DECODE_INTENT_DISPLAY);

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_quadd_transform(df_quadd_from_size(source_dimensions), DRAW_SIMPLE_ROT_90);
	const df_image* const preview = df_edit_build_preview_surface(source, source_dimensions, &edits);

	df_expect_bool_eq(t, true, preview != NULL, "rotated edit preview is valid", __FILE__, __LINE__);
	if (preview != NULL && source != NULL)
	{
		const ld_size expected_dimensions = scale_dimensions_within((ld_size){source->pixels.height,
		                                                                      source->pixels.width},
		                                                            128);
		df_expect_i32_eq(t, expected_dimensions.width, preview->pixels.width, "rotated edit preview width", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, expected_dimensions.height, preview->pixels.height, "rotated edit preview height", __FILE__,
		                 __LINE__);
	}

	df_image_release(preview);
	df_image_release(source);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

static void should_build_straightened_edit_preview_without_black_corners(dd_test* t)
{
	const ld_size loaded_dimensions = {4000, 3000};
	df_image* const source = df_image_create(DD_PIXEL_BGRX8, 192, 144);
	if (!DD_EXPECT(t, source != NULL))
	{
		return;
	}
	(void)draw_surface_clear(source->pixels, UINT32_C(0xFFFFFFFF));

	df_image_edits edits;
	df_image_edits_init(&edits);
	const df_quadd image_bounds = df_quadd_from_size(loaded_dimensions);
	edits.crop = df_quadd_rotate(image_bounds, 5.0, df_quadd_center_point(image_bounds));
	const df_image* const preview = df_edit_build_preview_surface(source, loaded_dimensions, &edits);

	df_expect_bool_eq(t, true, preview != NULL, "straightened edit preview is valid", __FILE__, __LINE__);
	if (preview != NULL)
	{
		df_expect_bool_eq(t, true, preview->pixels.width <= 128 && preview->pixels.height <= 128,
		                  "straightened edit preview is bounded", __FILE__, __LINE__);
		const uint32_t rgb_mask = UINT32_C(0x00FFFFFF);
		const uint32_t white = UINT32_C(0x00FFFFFF);
		df_expect_u32_eq(t, white,
		                 image_get_pixel(preview, preview->pixels.width / 2, preview->pixels.height / 2) & rgb_mask,
		                 "straightened edit preview center", __FILE__, __LINE__);
		df_expect_u32_eq(t, white, image_get_pixel(preview, 0, 0) & rgb_mask,
		                 "straightened edit preview top-left corner", __FILE__, __LINE__);
		df_expect_u32_eq(t, white, image_get_pixel(preview, preview->pixels.width - 1, 0) & rgb_mask,
		                 "straightened edit preview top-right corner", __FILE__, __LINE__);
		df_expect_u32_eq(t, white, image_get_pixel(preview, 0, preview->pixels.height - 1) & rgb_mask,
		                 "straightened edit preview bottom-left corner", __FILE__, __LINE__);
		df_expect_u32_eq(t, white,
		                 image_get_pixel(preview, preview->pixels.width - 1, preview->pixels.height - 1) & rgb_mask,
		                 "straightened edit preview bottom-right corner", __FILE__, __LINE__);
		df_image_release(preview);
	}
	df_image_release(source);
}

static void should_not_treat_initial_orientation_as_an_edit(dd_test* t)
{
	df_image_edits original_edits;
	df_image_edits_init(&original_edits);
	original_edits.crop = df_edit_view_state_initial_crop((ld_size){120, 80}, DD_ORIENTATION_RIGHT_TOP);
	df_image_edits current_edits = original_edits;

	df_expect_bool_eq(t, false, !df_image_edits_eq(&current_edits, &original_edits),
	                  "initial EXIF orientation is baseline", __FILE__, __LINE__);

	current_edits.crop = df_quadd_transform(current_edits.crop, DRAW_SIMPLE_ROT_90);
	df_expect_bool_eq(t, true, !df_image_edits_eq(&current_edits, &original_edits), "user rotation changes baseline",
	                  __FILE__, __LINE__);
}

static bool save_edited_orientation(df_files* ff, dd_string from, dd_string to, const df_metadata_edits* md,
                                    const df_image_edits* image)
{
	df_file_update_result upd = df_files_update(ff, from, to, md, image, NULL, false, df_string_empty(),
	                                            df_string_empty(), NULL, NULL);
	const bool ok = df_file_op_result_success(&upd.op);
	df_file_update_result_free(&upd);
	return ok;
}

// Edit draws the stored orientation into the pixels it writes, so a saved edit of an EXIF-rotated
// JPEG kept Orientation=6 over pixels already upright and opened turned a second time.
static void should_save_oriented_edit_upright(dd_test* t)
{
	struct
	{
		df_metadata_edits md_edits;
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_edit_view_state_save_metadata_edits(&storage->md_edits, false, DD_ORIENTATION_RIGHT_TOP);
	df_expect_bool_eq(t, false, storage->md_edits.has_orientation, "no pixel edit leaves the orientation alone",
	                  __FILE__, __LINE__);
	df_metadata_edits_free(&storage->md_edits);

	df_edit_view_state_save_metadata_edits(&storage->md_edits, true, DD_ORIENTATION_TOP_LEFT);
	df_expect_bool_eq(t, false, storage->md_edits.has_orientation, "an upright photo needs no orientation change",
	                  __FILE__, __LINE__);
	df_metadata_edits_free(&storage->md_edits);

	df_edit_view_state_save_metadata_edits(&storage->md_edits, true, DD_ORIENTATION_NONE);
	df_expect_bool_eq(t, false, storage->md_edits.has_orientation, "an untagged photo stays untagged", __FILE__,
	                  __LINE__);
	df_metadata_edits_free(&storage->md_edits);

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const dd_string load_path = test_file_path(df_cs("exif-rotated.jpg"),
	                                           dd_slice_of(storage->load_buf, sizeof storage->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                    dd_slice_of(storage->save_buf, sizeof storage->save_buf));
	df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, loaded.success, "exif-rotated.jpg loads", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_RIGHT_TOP, (int32_t)df_file_load_result_orientation(&loaded),
	                 "the fixture is stored turned", __FILE__, __LINE__);

	// The same edit state the view builds: the stored orientation as the baseline crop, then a colour
	// change, which forces a re-encode rather than a lossless transform.
	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_edit_view_state_initial_crop(df_file_load_result_dimensions(&loaded),
	                                             df_file_load_result_orientation(&loaded));
	edits.brightness = 0.25;

	df_edit_view_state_save_metadata_edits(&storage->md_edits, true, df_file_load_result_orientation(&loaded));
	df_expect_bool_eq(t, true, save_edited_orientation(&ff, load_path, save_path, &storage->md_edits, &edits),
	                  "edit saves", __FILE__, __LINE__);

	df_file_load_result saved = df_files_load(&ff, save_path, false, DF_DECODE_INTENT_DISPLAY);
	const ld_size loaded_dims = df_file_load_result_dimensions(&loaded);
	const ld_size saved_dims = df_file_load_result_dimensions(&saved);
	df_expect_i32_eq(t, loaded_dims.height, saved_dims.width, "the saved pixels are upright", __FILE__, __LINE__);
	df_expect_i32_eq(t, loaded_dims.width, saved_dims.height, "the saved pixels are upright", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_TOP_LEFT, (int32_t)df_file_load_result_orientation(&saved),
	                 "the saved photo is not turned again when shown", __FILE__, __LINE__);
	const df_item_metadata exif_props = df_extract_properties(save_path, DF_TEST_META_EXIF);
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_TOP_LEFT, (int32_t)exif_props.orientation,
	                 "the saved Exif orientation is upright", __FILE__, __LINE__);
	df_file_load_result_free(&saved);

	// PNG and WebP write the source Exif they are handed, so the reset has to reach it there too.
	const dd_string png_path = df_test_temps_next_path(df_cs(".png"),
	                                                   dd_slice_of(storage->png_buf, sizeof storage->png_buf));
	df_expect_bool_eq(t, true, save_edited_orientation(&ff, load_path, png_path, &storage->md_edits, &edits),
	                  "edit saves as PNG", __FILE__, __LINE__);

	df_file_load_result png = df_files_load(&ff, png_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_i32_eq(t, loaded_dims.height, df_file_load_result_dimensions(&png).width, "the PNG pixels are upright",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_TOP_LEFT, (int32_t)df_file_load_result_orientation(&png),
	                 "a PNG saved from the edit is not turned again when shown", __FILE__, __LINE__);

	df_file_load_result_free(&png);
	df_metadata_edits_free(&storage->md_edits);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

// An edited Ultra HDR JPEG keeps its gain map: the same picture as the photo, at a quarter of its size, so
// wherever the photo is plainly dark or bright the gain map at the same place in its frame is too; and the
// photo's XMP gives the gain map's length.
static void assert_gain_map_registers(dd_test* t, dd_string path, const char* message)
{
	df_array saved;
	df_array_init(&saved, 1);
	if (!DD_EXPECT_OK(t, df_test_read_file(path, &saved)))
	{
		df_array_free(&saved);
		return;
	}
	const dd_view_u8 saved_view = df_array_bytes(&saved);
	const dd_view_u8 gain_map = lf_find_jpeg_gain_map(saved_view);
	df_expect_bool_eq(t, true, gain_map.len > 0, message, __FILE__, __LINE__);
	if (gain_map.len == 0)
	{
		df_array_free(&saved);
		return;
	}

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		df_array_free(&saved);
		return;
	}
	df_image* const photo = df_files_bytes_to_surface(&ff, saved_view, (ld_size){0, 0}, false,
	                                                  DF_DECODE_INTENT_DISPLAY);
	df_image* const map = df_files_bytes_to_surface(&ff, gain_map, (ld_size){0, 0}, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, photo != NULL && map != NULL, message, __FILE__, __LINE__);
	if (photo == NULL || map == NULL)
	{
		df_image_release(map);
		df_image_release(photo);
		df_files_free(&ff);
		df_array_free(&saved);
		return;
	}

	const double photo_aspect = (double)photo->pixels.width / (double)photo->pixels.height;
	const double map_aspect = (double)map->pixels.width / (double)map->pixels.height;
	df_expect_bool_eq(t, true, fabs(photo_aspect - map_aspect) < 0.15, message, __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  map->pixels.width * 3 < photo->pixels.width && map->pixels.width * 5 > photo->pixels.width,
	                  message, __FILE__, __LINE__);

	int32_t compared = 0;

	for (int32_t j = 0; j < 8; ++j)
	{
		for (int32_t i = 0; i < 8; ++i)
		{
			const double u = ((double)i + 0.5) / 8.0;
			const double v = ((double)j + 0.5) / 8.0;
			const uint32_t photo_px = image_get_pixel(photo, (int32_t)(u * (double)photo->pixels.width),
			                                          (int32_t)(v * (double)photo->pixels.height));
			const uint32_t map_px = image_get_pixel(map, (int32_t)(u * (double)map->pixels.width),
			                                        (int32_t)(v * (double)map->pixels.height));
			const uint32_t photo_level = (photo_px >> 8) & 0xFFu;
			const uint32_t map_level = (map_px >> 8) & 0xFFu;
			// Near the edge between the halves either may be mid grey.
			if ((photo_level > 80 && photo_level < 175) || (map_level > 80 && map_level < 175))
			{
				continue;
			}
			df_expect_bool_eq(t, photo_level > 128, map_level > 128, message, __FILE__, __LINE__);
			++compared;
		}
	}

	df_expect_bool_eq(t, true, compared > 32, message, __FILE__, __LINE__);

	const lf_packet_result* packet = NULL;
	if (packet_of_bytes(t, saved_view, &packet))
	{
		const dd_view_u8 packet_bytes = dd_block_bytes(&packet->block, packet->packet);
		lf_xmp_meta* xmp = NULL;
		if (DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &xmp)))
		{
			(void)lf_xmp_meta_parse(xmp, dd_string_make(packet_bytes.p, packet_bytes.len));
			const dd_string container = df_cs("http://ns.google.com/photos/1.0/container/");
			const dd_string hdrgm = df_cs("http://ns.adobe.com/hdr-gain-map/1.0/");
			const dd_string container_prefix = lf_xmp_register_namespace(xmp, container, df_cs("Container"));
			const dd_string item_prefix =
				lf_xmp_register_namespace(xmp, df_cs("http://ns.google.com/photos/1.0/container/item/"), df_cs("Item"));
			(void)lf_xmp_register_namespace(xmp, hdrgm, df_cs("hdrgm"));

			char length_path_buf[256];
			const int path_n = snprintf(length_path_buf, sizeof length_path_buf, "Directory[2]/%.*sItem/%.*sLength",
			                            (int)container_prefix.len, (const char*)container_prefix.p,
			                            (int)item_prefix.len, (const char*)item_prefix.p);
			dd_string length_val = df_string_empty();
			if (path_n > 0)
			{
				(void)lf_xmp_get_property(xmp, container,
				                          dd_string_make((const uint8_t*)length_path_buf, (size_t)path_n), &length_val,
				                          NULL);
			}
			char expected_len_buf[32];
			const int len_n = snprintf(expected_len_buf, sizeof expected_len_buf, "%zu", gain_map.len);
			const dd_string expected_len = len_n > 0 ? dd_string_make((const uint8_t*)expected_len_buf, (size_t)len_n)
			                                         : df_string_empty();
			df_expect_text_ieq(t, expected_len, length_val, "the photo's XMP gives the gain map's length", __FILE__,
			                   __LINE__);
			df_expect_bool_eq(t, true, lf_xmp_exists(xmp, hdrgm, df_cs("Version")),
			                  "the photo's XMP says a gain map follows", __FILE__, __LINE__);
			lf_xmp_meta_destroy(xmp, t->alloc);
		}
		dd_block_free(&packet->block, t->alloc);
	}
	df_image_release(map);
	df_image_release(photo);
	df_files_free(&ff);
	df_array_free(&saved);
}

// An Ultra HDR JPEG's gain map says how much brighter than the photo each part of the scene is shown on an
// HDR display. A re-encode once dropped it and kept the XMP saying it was there.
static void should_keep_a_gain_map_through_an_edit(dd_test* t)
{
	struct
	{
		uint8_t source_buf[DF_PATH_CAP];
		df_files ff;
		uint8_t cropped_buf[DF_PATH_CAP];
		uint8_t turned_buf[DF_PATH_CAP];
		uint8_t straight_buf[DF_PATH_CAP];
		df_file_update_result upd_crop;
		df_file_load_result loaded_crop;
		df_file_update_result upd_turn;
		df_file_load_result loaded_turn;
		df_file_update_result upd_str;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string primary_xmp = df_cs(
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" "
		"xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
		"xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" hdrgm:Version=\"1.0\"><Container:Directory><rdf:Seq>"
		"<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/></rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" Item:Length=\"1\"/></rdf:li>"
		"</rdf:Seq></Container:Directory></rdf:Description></rdf:RDF></x:xmpmeta>");
	const dd_string gain_map_xmp = df_cs(
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\" "
		"hdrgm:GainMapMax=\"2.5\" hdrgm:HDRCapacityMax=\"2.5\"/></rdf:RDF></x:xmpmeta>");

	// The photo's blocks allow a lossless quarter turn either way; the gain map's, a single channel 12 high,
	// one way only.
	const ld_size photo_extent = {64, 48};
	df_array primary;
	df_array gain_map;
	df_array ultra_hdr;
	df_array_init(&primary, 1);
	df_array_init(&gain_map, 1);
	df_array_init(&ultra_hdr, 1);
	(void)half_bright_jpeg_bytes(t, photo_extent, false, primary_xmp, &primary);
	(void)half_bright_jpeg_bytes(t, (ld_size){16, 12}, true, gain_map_xmp, &gain_map);
	(void)jpeg_with_gain_map_bytes(t, df_array_bytes(&primary), df_array_bytes(&gain_map), &ultra_hdr);
	df_array_free(&primary);
	df_array_free(&gain_map);

	const dd_string source = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->source_buf,
	                                                                            sizeof fixture_scratch->source_buf));
	df_expect_bool_eq(t, true, df_test_write_file(source, df_array_bytes(&ultra_hdr)), "the Ultra HDR JPEG is written",
	                  __FILE__, __LINE__);
	df_array_free(&ultra_hdr);
	assert_gain_map_registers(t, source, "the source");

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_image_edits cropped;
	df_image_edits_init(&cropped);
	cropped.crop = quadd_from_rect(0.0, 0.0, 48.0, 48.0);
	cropped.brightness = 0.2;
	const dd_string cropped_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                       dd_slice_of(fixture_scratch->cropped_buf,
	                                                                   sizeof fixture_scratch->cropped_buf));
	fixture_scratch->upd_crop = df_files_update(&fixture_scratch->ff, source, cropped_path, NULL, &cropped, NULL, false,
	                                            df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_crop.op), "cropped and brightened",
	                  __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_crop);
	assert_gain_map_registers(t, cropped_path, "cropped and brightened");

	fixture_scratch->loaded_crop = df_files_load(&fixture_scratch->ff, cropped_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_i32_eq(t, 48, df_file_load_result_dimensions(&fixture_scratch->loaded_crop).width, "the photo is cropped",
	                 __FILE__, __LINE__);
	df_file_load_result_free(&fixture_scratch->loaded_crop);

	// A turn one way moves the gain map's partial bottom blocks, which its lossless turn refuses; the other
	// way it is lossless.
	const draw_simple_transform turns[2] = {DRAW_SIMPLE_ROT_90, DRAW_SIMPLE_ROT_270};
	for (size_t i = 0; i < 2; ++i)
	{
		df_image_edits turned;
		df_image_edits_init(&turned);
		turned.crop = df_quadd_transform(df_quadd_from_size(photo_extent), turns[i]);
		const dd_string turned_path = df_test_temps_next_path(df_cs(".jpg"),
		                                                      dd_slice_of(fixture_scratch->turned_buf,
		                                                                  sizeof fixture_scratch->turned_buf));
		fixture_scratch->upd_turn = df_files_update(&fixture_scratch->ff, source, turned_path, NULL, &turned, NULL,
		                                            false, df_string_empty(), df_string_empty(), NULL, NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_turn.op), "turned", __FILE__,
		                  __LINE__);
		df_file_update_result_free(&fixture_scratch->upd_turn);
		assert_gain_map_registers(t, turned_path, "turned");

		fixture_scratch->loaded_turn = df_files_load(&fixture_scratch->ff, turned_path, false,
		                                             DF_DECODE_INTENT_DISPLAY);
		df_expect_i32_eq(t, 48, df_file_load_result_dimensions(&fixture_scratch->loaded_turn).width,
		                 "the photo is turned", __FILE__, __LINE__);
		df_file_load_result_free(&fixture_scratch->loaded_turn);
	}

	df_image_edits straightened;
	df_image_edits_init(&straightened);
	const df_quadd bounds = df_quadd_from_size(photo_extent);
	straightened.crop = df_quadd_rotate(bounds, 5.0, df_quadd_center_point(bounds));
	straightened.scale = (ld_size){40, 40};
	const dd_string straight_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                        dd_slice_of(fixture_scratch->straight_buf,
	                                                                    sizeof fixture_scratch->straight_buf));
	fixture_scratch->upd_str = df_files_update(&fixture_scratch->ff, source, straight_path, NULL, &straightened, NULL,
	                                           false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_str.op), "straightened and scaled",
	                  __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_str);
	assert_gain_map_registers(t, straight_path, "straightened and scaled");

	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A picture a byte a channel cannot tell from flat: neighbouring 16-bit levels, which an edit keeps.
static void should_keep_sixteen_bits_through_an_edit(dd_test* t)
{
	struct
	{
		uint8_t source_buf[DF_PATH_CAP];
		df_files ff;
		uint8_t saved_buf[DF_PATH_CAP];
		df_file_load_result loaded;
		df_file_update_result upd;
		df_file_load_result edited_load;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const ld_size extent = {256, 4};
	df_image* const ramp = df_image_create(DD_PIXEL_RGBX16, extent.width, extent.height);
	if (!DD_EXPECT(t, ramp != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint16_t* const row = (uint16_t*)(ramp->pixels.pixels + (ptrdiff_t)y * ramp->pixels.stride);
		for (int32_t x = 0; x < extent.width; ++x)
		{
			row[x * 4 + 0] = (uint16_t)(30000 + x);
			row[x * 4 + 1] = (uint16_t)(30000 + x);
			row[x * 4 + 2] = (uint16_t)(30000 + x);
			row[x * 4 + 3] = 65535;
		}
	}

	const dd_string source = df_test_temps_next_path(df_cs(".png"), dd_slice_of(fixture_scratch->source_buf,
	                                                                            sizeof fixture_scratch->source_buf));
	df_encoded_image* const png = df_save_png(ramp, NULL, NULL, NULL);
	df_image_release(ramp);
	df_expect_bool_eq(t, true, png != NULL && df_test_write_file(source, df_encoded_image_data(png)),
	                  "the 16-bit PNG is written", __FILE__, __LINE__);
	df_encoded_image_release(png);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->loaded = df_files_load(&fixture_scratch->ff, source, false, DF_DECODE_INTENT_EDIT);
	const df_image* const edit_surf = df_file_load_result_to_surface(&fixture_scratch->loaded, (ld_size){0, 0}, false,
	                                                                 NULL, 0, DF_DECODE_INTENT_EDIT);
	const df_image* const disp_surf = df_file_load_result_to_surface(&fixture_scratch->loaded, (ld_size){0, 0}, false,
	                                                                 NULL, 0, DF_DECODE_INTENT_DISPLAY);
	df_expect_i32_eq(t, (int32_t)DD_PIXEL_RGBX16, edit_surf != NULL ? (int32_t)edit_surf->pixels.format : -1,
	                 "an edit decodes it at sixteen bits", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, disp_surf != NULL && draw_pixel_is_wide(disp_surf->pixels.format),
	                  "the display, at a byte", __FILE__, __LINE__);
	df_image_release(disp_surf);
	df_image_release(edit_surf);
	df_file_load_result_free(&fixture_scratch->loaded);

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = quadd_from_rect(0.0, 0.0, 256.0, 2.0);
	edits.brightness = 0.1;
	const dd_string saved = df_test_temps_next_path(df_cs(".png"), dd_slice_of(fixture_scratch->saved_buf,
	                                                                           sizeof fixture_scratch->saved_buf));
	fixture_scratch->upd = df_files_update(&fixture_scratch->ff, source, saved, NULL, &edits, NULL, false,
	                                       df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd.op), "the edit saves", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->upd);

	fixture_scratch->edited_load = df_files_load(&fixture_scratch->ff, saved, false, DF_DECODE_INTENT_EDIT);
	const df_image* const edited = df_file_load_result_to_surface(&fixture_scratch->edited_load, (ld_size){0, 0}, false,
	                                                              NULL, 0, DF_DECODE_INTENT_EDIT);
	df_expect_bool_eq(t, true, edited != NULL && edited->pixels.format == DD_PIXEL_RGBX16,
	                  "the edit is saved at sixteen bits", __FILE__, __LINE__);
	if (edited != NULL)
	{
		const uint16_t* const row = (const uint16_t*)edited->pixels.pixels;
		size_t unique_count = 0;
		uint16_t seen[256];
		uint16_t min_level = UINT16_MAX;
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint16_t v = row[x * 4];
			if (v < min_level)
			{
				min_level = v;
			}
			bool found = false;
			for (size_t k = 0; k < unique_count; ++k)
			{
				if (seen[k] == v)
				{
					found = true;
					break;
				}
			}
			if (!found && unique_count < 256)
			{
				seen[unique_count++] = v;
			}
		}
		df_expect_bool_eq(t, true, unique_count > 200, "the levels a byte would merge stay apart", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, min_level > 30000, "and are brightened", __FILE__, __LINE__);
	}

	df_image_release(edited);
	df_file_load_result_free(&fixture_scratch->edited_load);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A ramp of 16-bit levels 64 apart, which ten bits keep apart and a byte merges four at a time.
static df_image* deep_ramp(ld_size extent)
{
	df_image* const ramp = df_image_create(DD_PIXEL_RGBX16, extent.width, extent.height);
	if (ramp == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint16_t* const row = (uint16_t*)(ramp->pixels.pixels + (ptrdiff_t)y * ramp->pixels.stride);
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint16_t level = (uint16_t)(16384 + x * 64);
			row[x * 4 + 0] = level;
			row[x * 4 + 1] = level;
			row[x * 4 + 2] = level;
			row[x * 4 + 3] = 65535;
		}
	}
	return ramp;
}

static size_t levels_along_first_row(const df_image* s)
{
	const uint16_t* const row = (const uint16_t*)s->pixels.pixels;
	df_array seen;
	df_array_init(&seen, sizeof(uint16_t));
	for (int32_t x = 0; x < s->pixels.width; ++x)
	{
		const uint16_t v = row[x * 4];
		bool found = false;
		for (size_t k = 0; k < seen.count; ++k)
		{
			if (*(const uint16_t*)df_array_at(&seen, k) == v)
			{
				found = true;
				break;
			}
		}
		if (!found)
		{
			uint16_t* const p = (uint16_t*)df_array_push(&seen);
			if (p != NULL)
			{
				*p = v;
			}
		}
	}
	const size_t count = seen.count;
	df_array_free(&seen);
	return count;
}

static int32_t stored_bit_depth(dd_test* t, dd_string path)
{
	df_array file;
	df_array_init(&file, 1);
	if (df_test_read_file(path, &file) != DD_OK)
	{
		df_array_free(&file);
		return 0;
	}
	const lf_scan_parts* scan = NULL;
	int32_t depth = 0;
	if (scan_still_block_bytes(t, df_array_bytes(&file), &scan))
	{
		depth = (int32_t)scan->record.picture.bit_depth;
		dd_block_free(&scan->block, t->alloc);
	}
	df_array_free(&file);
	return depth;
}

// A 10- or 12-bit AVIF and a 16-bit JPEG XL were edited at a byte a channel and written back at that, over the
// photo. Each is edited at sixteen bits and saved at its own depth.
static void should_keep_a_photos_bits_through_an_edit_saved_over_it(dd_test* t)
{
	const ld_size extent = {256, 8};
	df_image* const ramp = deep_ramp(extent);
	if (!DD_EXPECT(t, ramp != NULL))
	{
		return;
	}

	const dd_string exts[3] = {DD_STR(".avif"), DD_STR(".avif"), DD_STR(".jxl")};
	const int32_t depths[3] = {10, 12, 16};

	for (size_t idx = 0; idx < 3; ++idx)
	{
		const dd_string extension = exts[idx];
		const int32_t bits = depths[idx];
		char message[64];
		(void)snprintf(message, sizeof message, "%.*s at %d bits", (int)extension.len, (const char*)extension.p, bits);

		// Lossless, so the levels counted are the ones written; an edit keeps a lossless file lossless.
		df_file_encode_params params = df_file_encode_params_default();
		params.avif_lossless = true;
		params.avif_bit_depth = bits;
		params.jxl_lossless = true;
		const df_encoded_image* const encoded = dd_string_eq(extension, df_cs(".avif"))
		                                            ? df_save_avif(ramp, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL)
		                                            : df_save_jxl(ramp, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL);
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(extension, dd_slice_of(path_buf, sizeof path_buf));
		df_expect_bool_eq(t, true, encoded != NULL && df_test_write_file(path, df_encoded_image_data(encoded)), message,
		                  __FILE__, __LINE__);
		df_encoded_image_release(encoded);
		df_expect_i32_eq(t, bits, stored_bit_depth(t, path), message, __FILE__, __LINE__);

		df_image_edits cropped;
		df_image_edits_init(&cropped);
		cropped.crop = quadd_from_rect(0.0, 0.0, 256.0, 4.0);
		df_files ff;
		if (!DD_EXPECT_OK(t, df_files_init(&ff)))
		{
			continue;
		}
		df_file_update_result upd = df_files_update_in_place(&ff, path, NULL, &cropped, NULL, false, df_string_empty(),
		                                                     NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&upd.op), message, __FILE__, __LINE__);
		df_file_update_result_free(&upd);
		df_expect_i32_eq(t, bits, stored_bit_depth(t, path), message, __FILE__, __LINE__);

		df_file_load_result edited_load = df_files_load(&ff, path, false, DF_DECODE_INTENT_EDIT);
		const df_image* const edited = df_file_load_result_to_surface(&edited_load, (ld_size){0, 0}, false, NULL, 0,
		                                                              DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true, edited != NULL && edited->pixels.format == DD_PIXEL_RGBX16, message, __FILE__,
		                  __LINE__);
		if (edited != NULL)
		{
			df_expect_i32_eq(t, 4, edited->pixels.height, message, __FILE__, __LINE__);
			df_expect_bool_eq(t, true, levels_along_first_row(edited) > 200, message, __FILE__, __LINE__);
		}
		df_image_release(edited);
		df_file_load_result_free(&edited_load);
		df_files_free(&ff);
	}
	df_image_release(ramp);
}

// A PQ picture: a ramp below SDR white, and a highlight far above it.
static df_image* pq_picture(ld_size extent)
{
	df_image* const signal = df_image_create(DD_PIXEL_RGBX16, extent.width, extent.height);
	if (signal == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint16_t* const row = (uint16_t*)(signal->pixels.pixels + (ptrdiff_t)y * signal->pixels.stride);
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint16_t level = (uint16_t)(x < 48 ? 20000 + x * 300 : 50000);
			row[x * 4 + 0] = level;
			row[x * 4 + 1] = level;
			row[x * 4 + 2] = level;
			row[x * 4 + 3] = 65535;
		}
	}
	return signal;
}

// An edit of an HDR AVIF, JPEG XL or PNG replaced it with its SDR rendition. The signal is edited - its colour as its
// SDR rendition is shown changed - and saved as HDR; a JPEG holds the rendition with a gain map made for it, and a
// WebP the rendition alone.
static void should_keep_hdr_through_an_edit(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		uint8_t source_buf[DF_PATH_CAP];
		uint8_t jpeg_buf[DF_PATH_CAP];
		uint8_t webp_buf[DF_PATH_CAP];
		df_file_load_result before;
		df_file_update_result upd;
		df_file_load_result after;
		df_file_update_result upd_jpg;
		df_file_update_result upd_webp;
		df_file_load_result standard;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const ld_size extent = {64, 16};
	df_image* const signal = pq_picture(extent);
	if (!DD_EXPECT(t, signal != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	lf_hdr_description hdr = lf_hdr_description_default();
	hdr.max_cll = 1000;

	const dd_string exts[3] = {DD_STR(".avif"), DD_STR(".jxl"), DD_STR(".png")};
	for (size_t idx = 0; idx < 3; ++idx)
	{
		const dd_string extension = exts[idx];
		const char* const message = (const char*)extension.p;
		df_file_encode_params params = df_file_encode_params_default();
		params.has_hdr = true;
		params.hdr = hdr;
		params.avif_bit_depth = 12;
		params.jxl_lossless = true;
		const df_encoded_image* const encoded = dd_string_eq(extension, df_cs(".avif"))
		                                            ? df_save_avif(signal, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL)
		                                        : dd_string_eq(extension, df_cs(".jxl"))
		                                            ? df_save_jxl(signal, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL)
		                                            : df_save_png(signal, NULL, &hdr, NULL);
		const dd_string path = df_test_temps_next_path(extension, dd_slice_of(fixture_scratch->path_buf,
		                                                                      sizeof fixture_scratch->path_buf));
		df_expect_bool_eq(t, true, encoded != NULL && df_test_write_file(path, df_encoded_image_data(encoded)), message,
		                  __FILE__, __LINE__);
		df_encoded_image_release(encoded);

		if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
		{
			continue;
		}
		fixture_scratch->before = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true,
		                  fixture_scratch->before.signal.has_hdr &&
		                      fixture_scratch->before.signal.hdr.transfer == (uint32_t)LF_HDR_TRANSFER_PQ,
		                  message, __FILE__, __LINE__);
		const df_image* const display = df_file_load_result_to_surface(&fixture_scratch->before, (ld_size){0, 0}, false,
		                                                               NULL, 0, DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, display != NULL && !draw_pixel_is_wide(display->pixels.format), message, __FILE__,
		                  __LINE__);
		df_image_release(display);
		df_file_load_result_free(&fixture_scratch->before);

		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.crop = quadd_from_rect(0.0, 0.0, 64.0, 8.0);
		edits.brightness = 0.2;
		fixture_scratch->upd = df_files_update_in_place(&fixture_scratch->ff, path, NULL, &edits, NULL, false,
		                                                df_string_empty(), NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd.op), message, __FILE__, __LINE__);
		df_file_update_result_free(&fixture_scratch->upd);

		fixture_scratch->after = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true,
		                  fixture_scratch->after.signal.has_hdr &&
		                      fixture_scratch->after.signal.hdr.transfer == (uint32_t)LF_HDR_TRANSFER_PQ,
		                  message, __FILE__, __LINE__);
		const df_image* const edited = df_file_load_result_to_surface(&fixture_scratch->after, (ld_size){0, 0}, false,
		                                                              NULL, 0, DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true, edited != NULL && edited->pixels.format == DD_PIXEL_RGBX16, message, __FILE__,
		                  __LINE__);
		if (edited != NULL)
		{
			const uint16_t* const row = (const uint16_t*)edited->pixels.pixels;
			df_expect_i32_eq(t, 8, edited->pixels.height, message, __FILE__, __LINE__);
			df_expect_bool_eq(t, true, row[4 * 4] > 20000 + 4 * 300 + 500, message, __FILE__, __LINE__);
			df_expect_bool_eq(t, true, row[60 * 4] > 45000, message, __FILE__, __LINE__);
		}
		df_image_release(edited);
		df_file_load_result_free(&fixture_scratch->after);
		df_files_free(&fixture_scratch->ff);
	}

	const dd_string source = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(fixture_scratch->source_buf,
	                                                                             sizeof fixture_scratch->source_buf));
	df_file_encode_params params = df_file_encode_params_default();
	params.has_hdr = true;
	params.hdr = hdr;
	const df_encoded_image* const avif = df_save_avif(signal, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL);
	df_image_release(signal);
	df_expect_bool_eq(t, true, avif != NULL && df_test_write_file(source, df_encoded_image_data(avif)),
	                  "the HDR AVIF is written", __FILE__, __LINE__);
	df_encoded_image_release(avif);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string jpeg = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->jpeg_buf,
	                                                                          sizeof fixture_scratch->jpeg_buf));
	fixture_scratch->upd_jpg = df_files_update(&fixture_scratch->ff, source, jpeg, NULL, NULL, NULL, false,
	                                           df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_jpg.op), "saved as a JPEG", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_jpg);

	df_array jpeg_bytes;
	df_array_init(&jpeg_bytes, 1);
	(void)df_test_read_file(jpeg, &jpeg_bytes);
	const dd_view_u8 gain_map = lf_find_jpeg_gain_map(df_array_bytes(&jpeg_bytes));
	lf_gain_map_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	const bool has_metadata = gain_map.len > 0 && lf_read_jpeg_gain_map_metadata(gain_map, &scratch, &metadata);
	dd_arena_free(&scratch);
	df_array_free(&jpeg_bytes);
	df_expect_bool_eq(t, true, has_metadata, "the JPEG holds a gain map", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, has_metadata && metadata.alternate_headroom > 1.0, "for the headroom the picture has",
	                  __FILE__, __LINE__);

	const dd_string webp = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(fixture_scratch->webp_buf,
	                                                                           sizeof fixture_scratch->webp_buf));
	fixture_scratch->upd_webp = df_files_update(&fixture_scratch->ff, source, webp, NULL, NULL, NULL, false,
	                                            df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_webp.op), "saved as a WebP", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_webp);

	fixture_scratch->standard = df_files_load(&fixture_scratch->ff, webp, false, DF_DECODE_INTENT_EDIT);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->standard.success && !df_picture_signal_is_hdr(&fixture_scratch->standard.signal),
	                  "in standard range", __FILE__, __LINE__);
	df_file_load_result_free(&fixture_scratch->standard);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An AVIF's gain map - ISO 21496-1's, as an iPhone's HEIC copy and Ultra HDR's AVIFs hold one - is edited with its
// photo and kept: in the AVIF saved over it, and after the photo in a JPEG.
static void should_keep_an_avif_gain_map_through_an_edit(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		uint8_t jpeg_buf[DF_PATH_CAP];
		df_file_load_result probe;
		df_file_update_result upd;
		df_file_update_result upd_jpg;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const ld_size extent = {64, 48};
	const ld_size map_extent = {32, 24};
	df_image* const photo = df_image_create(DD_PIXEL_BGRX8, extent.width, extent.height);
	df_image* const map = df_image_create(DD_PIXEL_BGRX8, map_extent.width, map_extent.height);
	if (!DD_EXPECT(t, photo != NULL && map != NULL))
	{
		df_image_release(map);
		df_image_release(photo);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint8_t* const line = photo->pixels.pixels + (ptrdiff_t)y * photo->pixels.stride;
		for (int32_t x = 0; x < extent.width; ++x)
		{
			line[x * 4] = line[x * 4 + 1] = line[x * 4 + 2] = (uint8_t)(x * 4);
		}
	}

	for (int32_t y = 0; y < map_extent.height; ++y)
	{
		uint8_t* const line = map->pixels.pixels + (ptrdiff_t)y * map->pixels.stride;
		for (int32_t x = 0; x < map_extent.width; ++x)
		{
			line[x * 4] = line[x * 4 + 1] = line[x * 4 + 2] = (uint8_t)(x * 8);
		}
	}

	lf_gain_map_metadata metadata = lf_gain_map_metadata_default();
	metadata.alternate_headroom = 2.0;
	for (size_t i = 0; i < 3; ++i)
	{
		metadata.gain_max[i] = 2.0;
	}
	df_file_encode_params params = df_file_encode_params_default();
	params.has_gain_map = true;
	params.gain_map.pixels = map;
	params.gain_map.metadata = metadata;
	const df_encoded_image* const avif = df_save_avif(photo, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL);
	df_image_release(map);
	df_image_release(photo);

	const dd_string path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(fixture_scratch->path_buf,
	                                                                           sizeof fixture_scratch->path_buf));
	df_expect_bool_eq(t, true, avif != NULL && df_test_write_file(path, df_encoded_image_data(avif)),
	                  "the AVIF is written", __FILE__, __LINE__);
	df_encoded_image_release(avif);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->probe = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_EDIT);
	df_expect_bool_eq(t, true, fixture_scratch->probe.signal.gain_map, "an edit finds its gain map", __FILE__,
	                  __LINE__);
	df_file_load_result_free(&fixture_scratch->probe);

	df_image_edits cropped;
	df_image_edits_init(&cropped);
	cropped.crop = quadd_from_rect(0.0, 0.0, 32.0, 48.0);
	fixture_scratch->upd = df_files_update_in_place(&fixture_scratch->ff, path, NULL, &cropped, NULL, false,
	                                                df_string_empty(), NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd.op), "the crop saves over it", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->upd);

	df_array file;
	df_array_init(&file, 1);
	(void)df_test_read_file(path, &file);
	df_gain_map_surface kept;
	df_gain_map_surface_init(&kept);
	const bool has_kept = df_load_heif_gain_map(df_array_bytes(&file), false, &kept);
	df_array_free(&file);
	df_expect_bool_eq(t, true, has_kept && kept.pixels != NULL, "the gain map is kept", __FILE__, __LINE__);
	if (!has_kept || kept.pixels == NULL)
	{
		df_gain_map_surface_free(&kept);
		df_files_free(&fixture_scratch->ff);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_expect_bool_eq(t, true, kept.pixels->pixels.width == 16 && kept.pixels->pixels.height == 24,
	                  "cropped as the photo is", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(kept.metadata.alternate_headroom - 2.0) < 0.01, "applying as it did", __FILE__,
	                  __LINE__);
	df_gain_map_surface_free(&kept);

	const dd_string jpeg = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->jpeg_buf,
	                                                                          sizeof fixture_scratch->jpeg_buf));
	fixture_scratch->upd_jpg = df_files_update(&fixture_scratch->ff, path, jpeg, NULL, NULL, NULL, false,
	                                           df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_jpg.op), "saved as a JPEG", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_jpg);

	df_array jpeg_bytes;
	df_array_init(&jpeg_bytes, 1);
	(void)df_test_read_file(jpeg, &jpeg_bytes);
	df_gain_map_surface carried;
	df_gain_map_surface_init(&carried);
	const bool has_carried = df_load_jpeg_gain_map(df_array_bytes(&jpeg_bytes), &carried);
	df_array_free(&jpeg_bytes);
	df_expect_bool_eq(t, true, has_carried && carried.pixels != NULL, "the JPEG holds it after the photo", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, has_carried && fabs(carried.metadata.alternate_headroom - 2.0) < 0.01,
	                  "applying as it did", __FILE__, __LINE__);
	df_gain_map_surface_free(&carried);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A photo the decode budget holds only at a byte a channel is edited at that, and the panel says so. An HDR one is
// edited as its SDR rendition, which is never written back over it - saved as a copy, and turned losslessly in place.
static void should_not_write_a_narrowed_hdr_photo_back_over_itself(dd_test* t)
{
	struct
	{
		uint8_t hdr_buf[DF_PATH_CAP];
		uint8_t deep_buf[DF_PATH_CAP];
		df_files ff;
		uint8_t copy_buf[DF_PATH_CAP];
		df_file_load_result narrowed;
		df_file_load_result loaded;
		df_file_update_result refused;
		df_file_update_result upd_copy;
		df_file_load_result copy_load;
		df_file_update_result upd_turn;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const ld_size extent = {64, 16};
	const int64_t restore_budget = df_render_max_decode_bytes();

	df_image* const pq = pq_picture(extent);
	df_file_encode_params params = df_file_encode_params_default();
	params.has_hdr = true;
	params.hdr = lf_hdr_description_default();
	const df_encoded_image* const hdr = pq != NULL ? df_save_avif(pq, NULL, &params, DD_ORIENTATION_TOP_LEFT, NULL)
	                                               : NULL;
	df_image_release(pq);
	const dd_string hdr_path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(fixture_scratch->hdr_buf,
	                                                                               sizeof fixture_scratch->hdr_buf));
	df_expect_bool_eq(t, true, hdr != NULL && df_test_write_file(hdr_path, df_encoded_image_data(hdr)),
	                  "the HDR AVIF is written", __FILE__, __LINE__);
	df_encoded_image_release(hdr);

	df_image* const ramp = deep_ramp(extent);
	df_file_encode_params lossless = df_file_encode_params_default();
	lossless.avif_lossless = true;
	const df_encoded_image* const deep = ramp != NULL
	                                         ? df_save_avif(ramp, NULL, &lossless, DD_ORIENTATION_TOP_LEFT, NULL)
	                                         : NULL;
	df_image_release(ramp);
	const dd_string deep_path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(fixture_scratch->deep_buf,
	                                                                                sizeof fixture_scratch->deep_buf));
	df_expect_bool_eq(t, true, deep != NULL && df_test_write_file(deep_path, df_encoded_image_data(deep)),
	                  "the 10-bit AVIF is written", __FILE__, __LINE__);
	df_encoded_image_release(deep);

	// Room for a byte a channel, and not for sixteen bits.
	df_render_set_max_decode_bytes((int64_t)extent.width * (int64_t)extent.height * 6);
	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_render_set_max_decode_bytes(restore_budget);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	fixture_scratch->narrowed = df_files_load(&fixture_scratch->ff, deep_path, false, DF_DECODE_INTENT_EDIT);
	const df_image* const narrowed_pixels = df_file_load_result_to_surface(&fixture_scratch->narrowed, (ld_size){0, 0},
	                                                                       false, NULL, 0, DF_DECODE_INTENT_EDIT);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->narrowed.signal.narrowed &&
	                      !df_picture_signal_is_hdr(&fixture_scratch->narrowed.signal),
	                  "a deep photo is edited at a byte", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, narrowed_pixels != NULL && !draw_pixel_is_wide(narrowed_pixels->pixels.format),
	                  "its pixels a byte", __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EDIT_TOO_LARGE_FOR_DEPTH), df_edit_photo_note(&fixture_scratch->narrowed.signal),
	                  "which the panel says", __FILE__, __LINE__);
	df_image_release(narrowed_pixels);
	df_file_load_result_free(&fixture_scratch->narrowed);

	fixture_scratch->loaded = df_files_load(&fixture_scratch->ff, hdr_path, false, DF_DECODE_INTENT_EDIT);
	df_expect_bool_eq(t, true, fixture_scratch->loaded.signal.tone_mapped && !fixture_scratch->loaded.signal.has_hdr,
	                  "an HDR photo is edited as its rendition", __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EDIT_HDR_TOO_LARGE), df_edit_photo_note(&fixture_scratch->loaded.signal),
	                  "which the panel says", __FILE__, __LINE__);
	df_file_load_result_free(&fixture_scratch->loaded);

	df_array before;
	df_array_init(&before, 1);
	(void)df_test_read_file(hdr_path, &before);
	df_image_edits cropped;
	df_image_edits_init(&cropped);
	cropped.crop = quadd_from_rect(0.0, 0.0, 32.0, 16.0);
	fixture_scratch->refused = df_files_update_in_place(&fixture_scratch->ff, hdr_path, NULL, &cropped, NULL, false,
	                                                    df_string_empty(), NULL);
	df_expect_bool_eq(t, false, df_file_op_result_success(&fixture_scratch->refused.op),
	                  "its rendition written back over it is refused", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->refused);
	df_array after;
	df_array_init(&after, 1);
	(void)df_test_read_file(hdr_path, &after);
	DD_EXPECT_BYTES(t, df_array_bytes(&before), df_array_bytes(&after));
	df_array_free(&after);
	df_array_free(&before);

	const dd_string copy = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(fixture_scratch->copy_buf,
	                                                                           sizeof fixture_scratch->copy_buf));
	fixture_scratch->upd_copy = df_files_update(&fixture_scratch->ff, hdr_path, copy, NULL, &cropped, NULL, false,
	                                            df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_copy.op), "a copy is saved", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_copy);
	fixture_scratch->copy_load = df_files_load(&fixture_scratch->ff, copy, false, DF_DECODE_INTENT_EDIT);
	df_expect_bool_eq(t, false, df_picture_signal_is_hdr(&fixture_scratch->copy_load.signal), "in standard range",
	                  __FILE__, __LINE__);
	df_file_load_result_free(&fixture_scratch->copy_load);

	df_image_edits turned;
	df_image_edits_init(&turned);
	turned.crop = df_quadd_transform(df_quadd_from_size(extent), DRAW_SIMPLE_ROT_90);
	df_expect_bool_eq(t, true, df_files_turns_in_place(hdr_path, &turned, extent),
	                  "a quarter turn leaves its pixels as they are", __FILE__, __LINE__);
	fixture_scratch->upd_turn = df_files_update_in_place(&fixture_scratch->ff, hdr_path, NULL, &turned, NULL, false,
	                                                     df_string_empty(), NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd_turn.op), "and is saved over it",
	                  __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->upd_turn);

	df_files_free(&fixture_scratch->ff);
	df_render_set_max_decode_bytes(restore_budget);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool pixel_near_rgb(const df_image* s, int32_t r, int32_t g, int32_t b, int32_t levels)
{
	if (s == NULL || (s->pixels.format != DD_PIXEL_BGRX8 && s->pixels.format != DD_PIXEL_BGRA8))
	{
		return false;
	}
	const uint8_t* const p = s->pixels.pixels + (ptrdiff_t)(s->pixels.height / 2) * s->pixels.stride +
	                         (size_t)(s->pixels.width / 2) * 4;
	return abs((int)p[2] - r) <= levels && abs((int)p[1] - g) <= levels && abs((int)p[0] - b) <= levels;
}

// A photo whose ICC profile describes colours other than sRGB's - a phone's Display P3 - is shown in sRGB's, never as
// planar YUV, and an edit adjusts what is shown: the save carries the change back into the profile's colours, and
// keeps the profile.
static void should_show_and_edit_a_wide_gamut_photo_as_srgb(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_file_load_result disp_load;
		df_file_scan_result scan;
		df_file_load_result loaded;
		df_file_update_result upd;
		df_file_load_result after_load;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const ld_size extent = {32, 16};
	df_array profile;
	df_array_init(&profile, 1);
	if (!DD_EXPECT_OK(t, df_display_p3_profile(&profile)))
	{
		df_array_free(&profile);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	// Display P3's (187, 105, 62), which is sRGB's (200, 100, 50).
	df_image* const photo = df_image_create(DD_PIXEL_BGRX8, extent.width, extent.height);
	if (!DD_EXPECT(t, photo != NULL))
	{
		df_array_free(&profile);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint8_t* const line = photo->pixels.pixels + (ptrdiff_t)y * photo->pixels.stride;
		for (int32_t x = 0; x < extent.width; ++x)
		{
			line[x * 4 + 0] = 62;
			line[x * 4 + 1] = 105;
			line[x * 4 + 2] = 187;
			line[x * 4 + 3] = 255;
		}
	}

	lf_embedded_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = df_array_bytes(&profile);
	df_file_encode_params params = df_file_encode_params_default();
	params.webp_lossless = true;

	const dd_string exts[3] = {DD_STR(".png"), DD_STR(".webp"), DD_STR(".jpg")};
	for (size_t idx = 0; idx < 3; ++idx)
	{
		const dd_string extension = exts[idx];
		const char* const message = (const char*)extension.p;
		const bool jpeg = dd_string_eq(extension, df_cs(".jpg"));
		const int32_t levels = jpeg ? 5 : 2;
		const df_encoded_image* const encoded = dd_string_eq(extension, df_cs(".png"))
		                                            ? df_save_png(photo, &metadata, NULL, NULL)
		                                        : dd_string_eq(extension, df_cs(".webp"))
		                                            ? df_save_webp(photo, &metadata, &params, NULL)
		                                            : df_save_jpeg(photo, &metadata, &params, NULL, NULL);
		const dd_string path = df_test_temps_next_path(extension, dd_slice_of(fixture_scratch->path_buf,
		                                                                      sizeof fixture_scratch->path_buf));
		df_expect_bool_eq(t, true, encoded != NULL && df_test_write_file(path, df_encoded_image_data(encoded)), message,
		                  __FILE__, __LINE__);
		df_encoded_image_release(encoded);

		if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
		{
			continue;
		}
		fixture_scratch->disp_load = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_DISPLAY);
		const df_image* const shown = df_file_load_result_to_surface(&fixture_scratch->disp_load, (ld_size){0, 0}, true,
		                                                             NULL, 0, DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, pixel_near_rgb(shown, 200, 100, 50, levels), message, __FILE__, __LINE__);
		df_image_release(shown);
		df_file_load_result_free(&fixture_scratch->disp_load);

		fixture_scratch->scan = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
		df_av_media_info info;
		df_av_media_info_init(&info);
		df_file_scan_result_to_info(&fixture_scratch->scan, &info);
		dd_string said = df_string_empty();
		for (size_t b = 0; b < info.metadata.count; ++b)
		{
			const df_metadata_block* const block = (const df_metadata_block*)df_array_at(&info.metadata, b);
			if (block->standard == DF_METADATA_ICC)
			{
				for (size_t r = 0; r < block->values.items.count; ++r)
				{
					const df_metadata_kv* const row = (const df_metadata_kv*)df_array_at(&block->values.items, r);
					if (dd_string_eq(row->key, df_cs("Shown")))
					{
						said = row->value;
					}
				}
			}
		}
		df_expect_text_ieq(t, df_cs("mapped to sRGB"), said, message, __FILE__, __LINE__);
		df_av_media_info_free(&info);
		df_file_scan_result_free(&fixture_scratch->scan);

		fixture_scratch->loaded = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true,
		                  dd_view_u8_eq(df_array_bytes(&fixture_scratch->loaded.signal.profile),
		                                df_array_bytes(&profile)),
		                  message, __FILE__, __LINE__);
		const df_image* const pixels = df_file_load_result_to_surface(&fixture_scratch->loaded, (ld_size){0, 0}, false,
		                                                              NULL, 0, DF_DECODE_INTENT_EDIT);
		df_expect_bool_eq(t, true, pixel_near_rgb(pixels, 187, 105, 62, levels), message, __FILE__, __LINE__);

		// Saturation tells the spaces apart: adjusted as the file's own colours, they would show more saturated.
		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.brightness = 0.2;
		edits.saturation = 0.5;
		const df_image* const rend = df_profile_rendition(pixels, df_array_bytes(&profile), true);
		const df_image* const expected_img = rend != NULL
		                                         ? df_apply_image_edits(rend, &edits, NULL, 0, NULL, df_bytes_empty())
		                                         : NULL;
		int32_t exp_r = -1000;
		int32_t exp_g = -1000;
		int32_t exp_b = -1000;
		if (expected_img != NULL &&
		    (expected_img->pixels.format == DD_PIXEL_BGRX8 || expected_img->pixels.format == DD_PIXEL_BGRA8))
		{
			const uint8_t* const p = expected_img->pixels.pixels +
			                         (ptrdiff_t)(expected_img->pixels.height / 2) * expected_img->pixels.stride +
			                         (size_t)(expected_img->pixels.width / 2) * 4;
			exp_r = p[2];
			exp_g = p[1];
			exp_b = p[0];
		}
		df_image_release(expected_img);
		df_image_release(rend);
		df_image_release(pixels);
		df_file_load_result_free(&fixture_scratch->loaded);

		fixture_scratch->upd = df_files_update_in_place(&fixture_scratch->ff, path, NULL, &edits, NULL, false,
		                                                df_string_empty(), NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->upd.op), message, __FILE__, __LINE__);
		df_file_update_result_free(&fixture_scratch->upd);

		df_array saved;
		df_array_init(&saved, 1);
		(void)df_test_read_file(path, &saved);
		const lf_scan_parts* saved_scan = NULL;
		if (scan_still_block_bytes(t, df_array_bytes(&saved), &saved_scan))
		{
			df_expect_bool_eq(t, true,
			                  dd_view_u8_eq(lf_scan_parts_bytes(saved_scan, LF_PART_ICC), df_array_bytes(&profile)),
			                  message, __FILE__, __LINE__);
			dd_block_free(&saved_scan->block, t->alloc);
		}
		df_array_free(&saved);

		fixture_scratch->after_load = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_DISPLAY);
		const df_image* const after = df_file_load_result_to_surface(&fixture_scratch->after_load, (ld_size){0, 0},
		                                                             false, NULL, 0, DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, exp_r > 210 && pixel_near_rgb(after, exp_r, exp_g, exp_b, levels), message, __FILE__,
		                  __LINE__);
		df_image_release(after);
		df_file_load_result_free(&fixture_scratch->after_load);
		df_files_free(&fixture_scratch->ff);
	}

	df_image_release(photo);
	df_array_free(&profile);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void tiff_put16(df_array* tiff, uint32_t v)
{
	uint8_t* p = (uint8_t*)df_array_push(tiff);
	if (p != NULL)
	{
		*p = (uint8_t)(v & 0xFFu);
	}
	p = (uint8_t*)df_array_push(tiff);
	if (p != NULL)
	{
		*p = (uint8_t)((v >> 8) & 0xFFu);
	}
}

static void tiff_put32(df_array* tiff, uint32_t v)
{
	tiff_put16(tiff, v & 0xFFFFu);
	tiff_put16(tiff, v >> 16);
}

static void tiff_entry(df_array* tiff, uint32_t tag, uint32_t type, uint32_t count, uint32_t value)
{
	tiff_put16(tiff, tag);
	tiff_put16(tiff, type);
	tiff_put32(tiff, count);
	if (type == 3 && count == 1)
	{
		tiff_put16(tiff, value);
		tiff_put16(tiff, 0);
	}
	else
	{
		tiff_put32(tiff, value);
	}
}

// A TIFF, which ffmpeg decodes, is shown and thumbnailed in sRGB's colours where its profile describes another space's,
// as the stills libfiles decodes are.
static void should_show_a_wide_gamut_tiff_as_srgb(dd_test* t)
{
	const uint32_t width = 32;
	const uint32_t height = 16;
	df_array profile;
	df_array_init(&profile, 1);
	if (!DD_EXPECT_OK(t, df_display_p3_profile(&profile)))
	{
		df_array_free(&profile);
		return;
	}

	// One strip of 8-bit RGB with the profile in tag 34675, written by hand: Diffractor's libfiles writes no TIFF.
	df_array tiff;
	df_array_init(&tiff, 1);
	const uint32_t entries = 11;
	const uint32_t bits_at = 8 + 2 + entries * 12 + 4;
	const uint32_t icc_at = bits_at + 6;
	const uint32_t icc_size = (uint32_t)profile.count;
	const uint32_t pixels_at = icc_at + icc_size + (icc_size & 1u);

	tiff_put16(&tiff, 'I' | ('I' << 8));
	tiff_put16(&tiff, 42);
	tiff_put32(&tiff, 8);
	tiff_put16(&tiff, entries);
	tiff_entry(&tiff, 256, 3, 1, width);
	tiff_entry(&tiff, 257, 3, 1, height);
	tiff_entry(&tiff, 258, 3, 3, bits_at);
	tiff_entry(&tiff, 259, 3, 1, 1);
	tiff_entry(&tiff, 262, 3, 1, 2);
	tiff_entry(&tiff, 273, 4, 1, pixels_at);
	tiff_entry(&tiff, 277, 3, 1, 3);
	tiff_entry(&tiff, 278, 3, 1, height);
	tiff_entry(&tiff, 279, 4, 1, width * height * 3);
	tiff_entry(&tiff, 284, 3, 1, 1);
	tiff_entry(&tiff, 34675, 7, icc_size, icc_at);
	tiff_put32(&tiff, 0);
	for (int32_t i = 0; i < 3; ++i)
	{
		tiff_put16(&tiff, 8);
	}
	(void)df_array_append(&tiff, df_array_bytes(&profile));
	df_array_free(&profile);
	if ((icc_size & 1u) != 0)
	{
		uint8_t* const pad = (uint8_t*)df_array_push(&tiff);
		if (pad != NULL)
		{
			*pad = 0;
		}
	}

	// Display P3's (187, 105, 62), which is sRGB's (200, 100, 50).
	for (uint32_t i = 0; i < width * height; ++i)
	{
		const uint8_t rgb[3] = {187, 105, 62};
		(void)df_array_append(&tiff, dd_view_u8_make(rgb, 3));
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".tif"), dd_slice_of(path_buf, sizeof path_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&tiff)), "the TIFF is written with its profile",
	                  __FILE__, __LINE__);

	df_files ff;
	if (DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
		const df_image* const shown = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, true, NULL, 0,
		                                                             DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, pixel_near_rgb(shown, 200, 100, 50, 2), "shown in sRGB's colours", __FILE__,
		                  __LINE__);
		df_image_release(shown);
		df_file_load_result_free(&loaded);

		df_image* const thumb = df_files_bytes_to_surface(&ff, df_array_bytes(&tiff), (ld_size){16, 8}, false,
		                                                  DF_DECODE_INTENT_THUMBNAIL);
		df_expect_bool_eq(t, true, pixel_near_rgb(thumb, 200, 100, 50, 2), "and thumbnailed in them", __FILE__,
		                  __LINE__);
		df_image_release(thumb);
		df_files_free(&ff);
	}
	df_array_free(&tiff);
}

// A raw file is developed at sixteen bits a channel for an edit, and a byte a channel for the display.
static void should_develop_a_raw_at_sixteen_bits_for_an_edit(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("Gherkin.CR2"), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result display = df_load_raw(path, false, false);
	df_file_load_result edit = df_load_raw(path, false, true);
	df_expect_bool_eq(t, true, display.success && display.s != NULL && edit.success && edit.s != NULL, "both develop",
	                  __FILE__, __LINE__);
	if (display.s != NULL && edit.s != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRX8, (int32_t)display.s->pixels.format, "a byte", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_RGBX16, (int32_t)edit.s->pixels.format, "sixteen bits", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true,
		                  display.s->pixels.width == edit.s->pixels.width &&
		                      display.s->pixels.height == edit.s->pixels.height,
		                  "the same picture", __FILE__, __LINE__);
		df_expect_orientation_eq(t, display.s->orientation, edit.s->orientation, "turned alike", __FILE__, __LINE__);
	}
	df_file_load_result_free(&edit);
	df_file_load_result_free(&display);
}

/* ---- Metadata write tests ------------------------------------------------------------------------------------ */

static void should_update_rating(dd_test* t, dd_string name)
{
	struct
	{
		df_files ff;
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_metadata_edits edits1;
		df_item_metadata ps;
		df_metadata_edits edits2;
		df_rescan_spec spec1;
		df_file_update_result set_rating;
		df_file_scan_result actual_scanned;
		df_rescan_spec spec2;
		df_file_update_result clear_rating;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string ext = sys_path_extension(name);
	const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->save_buf,
	                                                                     sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));

	df_metadata_edits_init(&fixture_scratch->edits1);
	fixture_scratch->edits1.has_rating = true;
	fixture_scratch->edits1.rating = 3;

	fixture_scratch->spec1 = df_ff_inspect_rescan(save_path);
	fixture_scratch->set_rating = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits1,
	                                              NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                              &fixture_scratch->spec1, NULL);
	df_metadata_edits_free(&fixture_scratch->edits1);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->set_rating,
		                                                          save_path, sc);
		df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
		df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->ps.rating, "rating", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->actual_scanned);
	}
	df_file_update_result_free(&fixture_scratch->set_rating);

	df_metadata_edits_init(&fixture_scratch->edits2);
	fixture_scratch->edits2.remove_rating = true;
	fixture_scratch->spec2 = df_ff_inspect_rescan(save_path);
	fixture_scratch->clear_rating = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->edits2,
	                                                         NULL, NULL, false, df_string_empty(),
	                                                         &fixture_scratch->spec2);
	df_metadata_edits_free(&fixture_scratch->edits2);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->clear_rating,
		                                                          save_path, sc);
		df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
		df_expect_i32_eq(t, 0, (int32_t)fixture_scratch->ps.rating, "rating", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->actual_scanned);
	}
	df_file_update_result_free(&fixture_scratch->clear_rating);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_label(dd_test* t, dd_string name)
{
	struct
	{
		df_files ff;
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_metadata_edits set_label;
		df_item_metadata ps;
		df_metadata_edits clear_label;
		df_rescan_spec spec1;
		df_file_update_result label_written;
		df_file_scan_result actual_scanned;
		df_rescan_spec spec2;
		df_file_update_result label_cleared;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string ext = sys_path_extension(name);
	const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->save_buf,
	                                                                     sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));

	df_metadata_edits_init(&fixture_scratch->set_label);
	fixture_scratch->set_label.has_label = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->set_label.label, sizeof fixture_scratch->set_label.label),
	                   df_cs(DF_LABEL_APPROVED_TEXT));
	fixture_scratch->spec1 = df_ff_inspect_rescan(save_path);
	fixture_scratch->label_written = df_files_update(&fixture_scratch->ff, load_path, save_path,
	                                                 &fixture_scratch->set_label, NULL, NULL, false, df_string_empty(),
	                                                 df_string_empty(), &fixture_scratch->spec1, NULL);
	df_metadata_edits_free(&fixture_scratch->set_label);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->label_written,
		                                                          save_path, sc);
		df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
		df_expect_text_ieq(t, df_cs(DF_LABEL_APPROVED_TEXT),
		                   df_interned_text(df_item_details_of(&fixture_scratch->ps)->label), "label", __FILE__,
		                   __LINE__);
		df_file_scan_result_free(&fixture_scratch->actual_scanned);
	}
	df_file_update_result_free(&fixture_scratch->label_written);

	df_metadata_edits_init(&fixture_scratch->clear_label);
	fixture_scratch->clear_label.has_label = true;
	fixture_scratch->clear_label.label[0] = '\0';
	fixture_scratch->spec2 = df_ff_inspect_rescan(save_path);
	fixture_scratch->label_cleared = df_files_update_in_place(&fixture_scratch->ff, save_path,
	                                                          &fixture_scratch->clear_label, NULL, NULL, false,
	                                                          df_string_empty(), &fixture_scratch->spec2);
	df_metadata_edits_free(&fixture_scratch->clear_label);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->label_cleared,
		                                                          save_path, sc);
		df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
		df_expect_text_ieq(t, df_string_empty(), df_interned_text(df_item_details_of(&fixture_scratch->ps)->label),
		                   "cleared label", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->actual_scanned);
	}
	df_file_update_result_free(&fixture_scratch->label_cleared);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Every format diffractor embeds metadata in is libfiles' to write. The packet's own toolkit identifier
// says which wrote it, and a second edit that fits the first packet must leave the file the same size.
static void should_write_packets_with_libfiles(dd_test* t, dd_string name)
{
	struct
	{
		df_files ff;
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		df_metadata_edits first;
		df_item_metadata props1;
		df_metadata_edits second;
		df_item_metadata props2;
		df_rescan_spec spec1;
		df_file_update_result written;
		df_file_scan_result scanned;
		df_rescan_spec spec2;
		df_file_update_result rewritten;
		df_file_scan_result rescanned;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string ext = sys_path_extension(name);
	const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->save_buf,
	                                                                     sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));

	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 2;
	fixture_scratch->spec1 = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->first,
	                                           NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                           &fixture_scratch->spec1, NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);

	fixture_scratch->scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->written, save_path,
	                                                   df_string_empty());
	const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(&fixture_scratch->scanned);
	df_expect_bool_eq(t, true, str_contains(dd_string_make(xmp.p, xmp.len), df_cs("libfiles XMP")),
	                  "packet from libfiles", __FILE__, __LINE__);
	df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->props1);
	df_expect_i32_eq(t, 2, (int32_t)fixture_scratch->props1.rating, "rating", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->scanned);
	df_file_update_result_free(&fixture_scratch->written);

	const uint64_t size_before = file_size_of(save_path);

	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 4;
	fixture_scratch->spec2 = df_ff_inspect_rescan(save_path);
	fixture_scratch->rewritten = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->second,
	                                                      NULL, NULL, false, df_string_empty(),
	                                                      &fixture_scratch->spec2);
	df_metadata_edits_free(&fixture_scratch->second);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->rewritten.op),
	                  fixture_scratch->rewritten.op.error_message, __FILE__, __LINE__);

	fixture_scratch->rescanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->rewritten, save_path,
	                                                     df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->rescanned, &fixture_scratch->props2);
	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->props2.rating, "second rating", __FILE__, __LINE__);
	df_expect_u64_eq(t, size_before, file_size_of(save_path), "a packet that fits keeps the file size", __FILE__,
	                 __LINE__);
	df_file_scan_result_free(&fixture_scratch->rescanned);
	df_file_update_result_free(&fixture_scratch->rewritten);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A camera's JPEG given an IPTC title and keywords and no packet: what it shows that only its IPTC holds.
static dd_string iptc_titled_jpeg(dd_test* t, dd_slice_u8 out_path)
{
	const dd_string source = df_test_temps_next_path(df_cs(".jpg"), out_path);
	uint8_t fix_buf[DF_PATH_CAP];
	const dd_string fixture_path = test_file_path(df_cs("IMG_9340.JPG"), dd_slice_of(fix_buf, sizeof fix_buf));
	df_array fixture;
	df_array_init(&fixture, 1);
	(void)df_test_read_file(fixture_path, &fixture);

	const dd_view_u8 fix_bytes = df_array_bytes(&fixture);
	dd_view_file read_bytes = {.bytes = fix_bytes};
	const dd_file_reader reader = dd_view_file_reader(&read_bytes);

	dd_arena scratch;
	dd_arena arena;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_arena_init_growable(&arena, t->alloc, 64 * 1024);

	const dd_string words[2] = {DD_STR("alpha"), DD_STR("beta")};
	lf_metadata_update iptc_only;
	memset(&iptc_only, 0, sizeof iptc_only);
	iptc_only.legacy.has_title = true;
	iptc_only.legacy.title = df_cs("Converted title");
	iptc_only.legacy.has_keywords = true;
	iptc_only.legacy.keywords = (dd_view_string){words, 2};

	lf_write_plan plan;
	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(&reader, &iptc_only, t->alloc, &scratch, &arena, &plan, NULL);
	df_expect_bool_eq(t, true, lf_write_plan_ok(&plan), "source planned", __FILE__, __LINE__);

	dd_memory_file out;
	dd_memory_file_growable(&out, &arena);
	const dd_file_writer writer = dd_memory_file_writer(&out);
	const dd_status st = lf_write_updated(&reader, &plan, t->alloc, &scratch, &writer, NULL);
	df_expect_bool_eq(t, true, st == DD_OK, "source written", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_test_write_file(source, dd_memory_file_bytes(&out)), "source stored", __FILE__,
	                  __LINE__);
	dd_arena_free(&arena);
	dd_arena_free(&scratch);
	df_array_free(&fixture);
	return source;
}

// A converted file keeps what its source shows, even where the source keeps it somewhere the new format
// has no place for: IPTC, in a JPEG saved as PNG. The toolkit carried it by importing the source's IPTC
// into the packet; the packet now takes it from what the item shows.
static void should_carry_shown_metadata_into_a_converted_file(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata before_props;
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t eng_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata props;
		df_file_scan_result before;
		df_file_scan_result after;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = iptc_titled_jpeg(t,
	                                          dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->before = df_ff_scan_file(&fixture_scratch->ff, source, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->before, &fixture_scratch->before_props);
	df_expect_bool_eq(t, true, df_file_scan_result_xmp_bytes(&fixture_scratch->before).len == 0,
	                  "source holds no packet", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Converted title"), df_interned_text(fixture_scratch->before_props.title),
	                   "source shows its IPTC title", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->before);

	const dd_string destination = df_test_temps_next_path(df_cs(".png"), dd_slice_of(fixture_scratch->dst_buf,
	                                                                                 sizeof fixture_scratch->dst_buf));
	(void)copy_test_file(test_file_path(df_cs("engine.png"),
	                                    dd_slice_of(fixture_scratch->eng_buf, sizeof fixture_scratch->eng_buf)),
	                     destination);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 3;
	df_xmp_update_result xmp_res;
	memset(&xmp_res, 0, sizeof xmp_res);
	const dd_status st = df_metadata_xmp_update(destination, source, &fixture_scratch->edits, df_string_empty(),
	                                            df_string_empty(), false, false, df_string_empty(), &xmp_res, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, st == DD_OK && xmp_res.success, "converted file written", __FILE__, __LINE__);

	fixture_scratch->after = df_ff_scan_file(&fixture_scratch->ff, destination, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after, &fixture_scratch->props);
	df_expect_text_ieq(t, df_cs("Converted title"), df_interned_text(fixture_scratch->props.title),
	                   "title carried into the packet", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("alpha")) &&
	                      str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("beta")),
	                  "tags carried", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->props.rating, "the edit applied", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->after);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// libfiles writes no packet into a JPEG XL, so a conversion into one puts what the source shows - here
// an IPTC title and keywords, which a JPEG XL has nowhere else to keep - and the edit into the packet it
// is encoded with, beside the source's EXIF.
static void should_carry_shown_metadata_into_a_jxl(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata shown;
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata props;
		df_file_scan_result before;
		df_file_update_result result;
		df_file_scan_result after;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = iptc_titled_jpeg(t,
	                                          dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->before = df_ff_scan_file(&fixture_scratch->ff, source, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->before, &fixture_scratch->shown);
	df_expect_bool_eq(t, true, df_file_scan_result_xmp_bytes(&fixture_scratch->before).len == 0,
	                  "source holds no packet", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->before);

	const dd_string destination = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(fixture_scratch->dst_buf,
	                                                                                 sizeof fixture_scratch->dst_buf));
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 3;
	fixture_scratch->result = df_files_update(&fixture_scratch->ff, source, destination, &fixture_scratch->edits, NULL,
	                                          NULL, false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);
	df_expect_bool_eq(t, false,
	                  path_exists(
						  path_with_extension(destination, df_cs(".xmp"),
	                                          dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf))),
	                  "no sidecar beside a JPEG XL", __FILE__, __LINE__);

	fixture_scratch->after = df_ff_scan_file(&fixture_scratch->ff, destination, df_string_empty());
	df_expect_bool_eq(t, false, df_file_scan_result_xmp_bytes(&fixture_scratch->after).len == 0, "the packet is boxed",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_scan_result_exif_bytes(&fixture_scratch->after).len == 0, "the EXIF is boxed",
	                  __FILE__, __LINE__);

	df_file_scan_result_to_props(&fixture_scratch->after, &fixture_scratch->props);
	df_expect_text_ieq(t, df_cs("Converted title"), df_interned_text(fixture_scratch->props.title),
	                   "title carried into the packet", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("alpha")) &&
	                      str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("beta")),
	                  "tags carried", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->props.rating, "the edit applied", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(fixture_scratch->shown.camera_model),
	                   df_interned_text(fixture_scratch->props.camera_model), "camera carried in the EXIF", __FILE__,
	                   __LINE__);
	df_expect_date_eq(t, df_date_pack_original(&fixture_scratch->shown.dates),
	                  df_date_pack_original(&fixture_scratch->props.dates), "capture date carried", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->after);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A JPEG from its first scan to its end: its picture, whatever the segments before it hold.
static dd_view_u8 jpeg_scans(dd_view_u8 jpeg)
{
	size_t pos = 2;
	while (pos + 4 <= jpeg.len && jpeg.p[pos] == 0xFF)
	{
		if (jpeg.p[pos + 1] == 0xDA)
		{
			return dd_view_u8_make(jpeg.p + pos, jpeg.len - pos);
		}
		pos += 2 + (((size_t)jpeg.p[pos + 2] << 8) | jpeg.p[pos + 3]);
	}
	return df_bytes_empty();
}

// A JPEG converted to a lossless JPEG XL is repacked rather than encoded from its pixels: smaller, and keeping
// the JPEG it gives back, its picture byte for byte. What the JPEG shows from its IPTC alone - kept by the JPEG
// XL only in the box it gives the JPEG back from - goes into the packet as any conversion's does. Converted to
// a JPEG again it is that JPEG, whatever quality the conversion names; converted lossily it is encoded afresh.
static void should_repack_a_jpeg_as_a_lossless_jxl_that_gives_it_back(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata shown;
		uint8_t repacked_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata props;
		uint8_t back_buf[DF_PATH_CAP];
		df_item_metadata back_props;
		uint8_t lossy_buf[DF_PATH_CAP];
		df_file_scan_result src_scan;
		df_file_update_result result;
		df_file_scan_result rep_scan;
		df_file_update_result returned;
		df_file_scan_result back_scan;
		df_file_update_result lossy_res;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = iptc_titled_jpeg(t,
	                                          dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	df_array source_bytes;
	df_array_init(&source_bytes, 1);
	(void)df_test_read_file(source, &source_bytes);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_array_free(&source_bytes);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->src_scan = df_ff_scan_file(&fixture_scratch->ff, source, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->src_scan, &fixture_scratch->shown);
	df_file_scan_result_free(&fixture_scratch->src_scan);

	const dd_string repacked = df_test_temps_next_path(df_cs(".jxl"),
	                                                   dd_slice_of(fixture_scratch->repacked_buf,
	                                                               sizeof fixture_scratch->repacked_buf));
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 3;
	df_file_encode_params lossless = df_file_encode_params_default();
	lossless.jxl_lossless = true;
	lossless.reencode = true;
	fixture_scratch->result = df_files_update(&fixture_scratch->ff, source, repacked, &fixture_scratch->edits, NULL,
	                                          &lossless, false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	df_array repacked_bytes;
	df_array_init(&repacked_bytes, 1);
	(void)df_test_read_file(repacked, &repacked_bytes);
	df_array given_back;
	df_array_init(&given_back, 1);
	(void)given_back_jpeg_bytes(t, df_array_bytes(&repacked_bytes), &given_back);
	df_expect_bool_eq(t, false, given_back.count == 0, "the JPEG XL gives a JPEG back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  dd_view_u8_eq(jpeg_scans(df_array_bytes(&source_bytes)), jpeg_scans(df_array_bytes(&given_back))),
	                  "whose picture is the JPEG's, byte for byte", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, repacked_bytes.count < source_bytes.count, "and the JPEG XL is the smaller", __FILE__,
	                  __LINE__);
	df_array_free(&given_back);
	df_array_free(&repacked_bytes);

	fixture_scratch->rep_scan = df_ff_scan_file(&fixture_scratch->ff, repacked, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->rep_scan, &fixture_scratch->props);
	df_file_scan_result_free(&fixture_scratch->rep_scan);
	df_expect_text_ieq(t, df_cs("Converted title"), df_interned_text(fixture_scratch->props.title),
	                   "the IPTC title carried into the packet", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("alpha")) &&
	                      str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("beta")),
	                  "and the keywords", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->props.rating, "the edit applied", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(fixture_scratch->shown.camera_model),
	                   df_interned_text(fixture_scratch->props.camera_model), "the camera in the EXIF", __FILE__,
	                   __LINE__);

	const dd_string back = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->back_buf,
	                                                                          sizeof fixture_scratch->back_buf));
	df_file_encode_params converted = df_file_encode_params_default();
	converted.reencode = true;
	converted.jpeg_save_quality = 40;
	fixture_scratch->returned = df_files_update(&fixture_scratch->ff, repacked, back, NULL, NULL, &converted, false,
	                                            df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->returned.op),
	                  fixture_scratch->returned.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->returned);

	df_array back_bytes;
	df_array_init(&back_bytes, 1);
	(void)df_test_read_file(back, &back_bytes);
	df_expect_bool_eq(t, true,
	                  dd_view_u8_eq(jpeg_scans(df_array_bytes(&source_bytes)), jpeg_scans(df_array_bytes(&back_bytes))),
	                  "converted back, the picture is the JPEG's", __FILE__, __LINE__);
	df_array_free(&back_bytes);

	fixture_scratch->back_scan = df_ff_scan_file(&fixture_scratch->ff, back, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->back_scan, &fixture_scratch->back_props);
	df_file_scan_result_free(&fixture_scratch->back_scan);
	df_expect_text_ieq(t, df_cs("Converted title"), df_interned_text(fixture_scratch->back_props.title),
	                   "with what the JPEG XL showed", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->back_props.rating, "rating and all", __FILE__, __LINE__);

	const dd_string lossy = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(fixture_scratch->lossy_buf,
	                                                                           sizeof fixture_scratch->lossy_buf));
	df_file_encode_params lossy_params = df_file_encode_params_default();
	lossy_params.reencode = true;
	fixture_scratch->lossy_res = df_files_update(&fixture_scratch->ff, source, lossy, NULL, NULL, &lossy_params, false,
	                                             df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->lossy_res.op), "converted lossily", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->lossy_res);

	df_array lossy_bytes;
	df_array_init(&lossy_bytes, 1);
	(void)df_test_read_file(lossy, &lossy_bytes);
	df_array lossy_back;
	df_array_init(&lossy_back, 1);
	(void)given_back_jpeg_bytes(t, df_array_bytes(&lossy_bytes), &lossy_back);
	df_expect_bool_eq(t, true, lossy_back.count == 0, "a lossy JPEG XL is encoded from the pixels", __FILE__, __LINE__);
	df_array_free(&lossy_back);
	df_array_free(&lossy_bytes);

	df_files_free(&fixture_scratch->ff);
	df_array_free(&source_bytes);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A JPEG of a gradient, as an encoder writes one, holding the EXIF given.
static bool gradient_jpeg_bytes(dd_test* t, uint32_t width, uint32_t height, dd_view_u8 exif, df_array* out_bytes)
{
	const size_t pixel_bytes = (size_t)width * (size_t)height * 4;
	df_array pixels;
	df_array_init(&pixels, 1);
	if (df_array_reserve(&pixels, pixel_bytes) != DD_OK)
	{
		df_array_free(&pixels);
		return false;
	}
	memset(pixels.p, 0, pixel_bytes);
	pixels.count = pixel_bytes;

	for (uint32_t y = 0; y < height; ++y)
	{
		for (uint32_t x = 0; x < width; ++x)
		{
			uint8_t* const p = pixels.p + ((size_t)y * (size_t)width + (size_t)x) * 4;
			p[0] = (uint8_t)(x * 4);
			p[1] = (uint8_t)(y * 5);
			p[2] = (uint8_t)(255 - x * 3);
		}
	}

	lf_embedded_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = exif;
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.pixels = pixels.p;
	view.stride = (size_t)width * 4;
	view.width = (int32_t)width;
	view.height = (int32_t)height;
	view.format = DD_PIXEL_BGRX8;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	const lf_jpeg_options opts = lf_jpeg_options_default();
	const bool ok = encode_jpeg_bytes(t, &view, &metadata, &opts, out_bytes);
	df_array_free(&pixels);
	return ok;
}

// A JPEG XL repacked from a JPEG turns as that JPEG would, and gives back the JPEG turned with it: by the orientation
// its EXIF holds, written there and in the codestream; else turned without loss and repacked; else - its sides not
// whole blocks - encoded again against its own tables and repacked.
static void should_turn_a_jxl_repacked_from_a_jpeg_as_the_jpeg_would_turn(dd_test* t)
{
	struct
	{
		df_files ff;
		uint8_t tagged_buf[DF_PATH_CAP];
		uint8_t plain_buf[DF_PATH_CAP];
		uint8_t ragged_buf[DF_PATH_CAP];
		df_file_update_result by_exif;
		df_file_update_result losslessly;
		df_file_update_result encoded;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	// 1. Tagged with upright EXIF
	lf_exif_fields upright;
	memset(&upright, 0, sizeof upright);
	upright.has_orientation = true;
	upright.orientation = 1;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	size_t exif_size = 0;
	(void)lf_make_exif(&upright, &scratch, dd_slice_of(NULL, 0), &exif_size, NULL);
	df_array upright_exif;
	df_array_init(&upright_exif, 1);
	(void)df_array_reserve(&upright_exif, exif_size);
	upright_exif.count = exif_size;
	(void)lf_make_exif(&upright, &scratch, dd_slice_of(upright_exif.p, upright_exif.count), &exif_size, NULL);
	dd_arena_free(&scratch);

	df_array tagged;
	df_array_init(&tagged, 1);
	(void)gradient_jpeg_bytes(t, 64, 48, df_array_bytes(&upright_exif), &tagged);
	df_array_free(&upright_exif);

	const dd_string tagged_path = df_test_temps_next_path(df_cs(".jxl"),
	                                                      dd_slice_of(fixture_scratch->tagged_buf,
	                                                                  sizeof fixture_scratch->tagged_buf));
	{
		df_array jxl;
		df_array_init(&jxl, 1);
		const bool ok = repacked_jxl_bytes(t, df_array_bytes(&tagged), &jxl);
		df_expect_bool_eq(t, true, ok && df_test_write_file(tagged_path, df_array_bytes(&jxl)), "repacked", __FILE__,
		                  __LINE__);
		df_array_free(&jxl);
	}
	fixture_scratch->by_exif = df_ff_turn(&fixture_scratch->ff, tagged_path, DRAW_SIMPLE_ROT_90);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->by_exif.op),
	                  fixture_scratch->by_exif.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->by_exif);

	{
		df_array file;
		df_array tagged_back;
		df_array_init(&file, 1);
		df_array_init(&tagged_back, 1);
		(void)df_test_read_file(tagged_path, &file);
		(void)given_back_jpeg_bytes(t, df_array_bytes(&file), &tagged_back);
		df_array_free(&file);
		df_expect_bool_eq(t, true,
		                  tagged_back.count > 0 && dd_view_u8_eq(jpeg_scans(df_array_bytes(&tagged_back)),
		                                                         jpeg_scans(df_array_bytes(&tagged))),
		                  "giving back the JPEG it was", __FILE__, __LINE__);
		const lf_scan_parts* tagged_scan = NULL;
		if (scan_still_block_bytes(t, df_array_bytes(&tagged_back), &tagged_scan))
		{
			const int32_t ori = lf_scan_has(&tagged_scan->record, LF_SCAN_HAS_ORIENTATION)
			                        ? (int32_t)tagged_scan->record.orientation
			                        : 1;
			df_expect_i32_eq(t, 6, ori, "turned by its EXIF", __FILE__, __LINE__);
			dd_block_free(&tagged_scan->block, t->alloc);
		}
		df_array_free(&tagged_back);
	}
	df_array_free(&tagged);

	// 2. Plain JPEG (64x48)
	df_array plain;
	df_array_init(&plain, 1);
	(void)gradient_jpeg_bytes(t, 64, 48, df_bytes_empty(), &plain);
	const dd_string plain_path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(fixture_scratch->plain_buf,
	                                                                                sizeof fixture_scratch->plain_buf));
	{
		df_array jxl;
		df_array_init(&jxl, 1);
		const bool ok = repacked_jxl_bytes(t, df_array_bytes(&plain), &jxl);
		df_expect_bool_eq(t, true, ok && df_test_write_file(plain_path, df_array_bytes(&jxl)), "repacked", __FILE__,
		                  __LINE__);
		df_array_free(&jxl);
	}
	fixture_scratch->losslessly = df_ff_turn(&fixture_scratch->ff, plain_path, DRAW_SIMPLE_ROT_90);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->losslessly.op),
	                  fixture_scratch->losslessly.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->losslessly);

	{
		df_array turned;
		df_array file;
		df_array plain_back;
		df_array_init(&turned, 1);
		df_array_init(&file, 1);
		df_array_init(&plain_back, 1);
		(void)turned_jpeg_bytes(t, df_array_bytes(&plain), DD_ORIENTATION_RIGHT_TOP, &turned);
		(void)df_test_read_file(plain_path, &file);
		(void)given_back_jpeg_bytes(t, df_array_bytes(&file), &plain_back);
		df_expect_bool_eq(t, true,
		                  turned.count > 0 && plain_back.count > 0 &&
		                      dd_view_u8_eq(jpeg_scans(df_array_bytes(&plain_back)),
		                                    jpeg_scans(df_array_bytes(&turned))),
		                  "giving back the JPEG turned without loss", __FILE__, __LINE__);
		df_array_free(&plain_back);
		df_array_free(&file);
		df_array_free(&turned);
	}
	df_array_free(&plain);

	// 3. Ragged JPEG (60x44)
	df_array ragged;
	df_array_init(&ragged, 1);
	(void)gradient_jpeg_bytes(t, 60, 44, df_bytes_empty(), &ragged);
	const dd_string ragged_path = df_test_temps_next_path(df_cs(".jxl"),
	                                                      dd_slice_of(fixture_scratch->ragged_buf,
	                                                                  sizeof fixture_scratch->ragged_buf));
	{
		df_array jxl;
		df_array_init(&jxl, 1);
		const bool ok = repacked_jxl_bytes(t, df_array_bytes(&ragged), &jxl);
		df_expect_bool_eq(t, true, ok && df_test_write_file(ragged_path, df_array_bytes(&jxl)), "repacked", __FILE__,
		                  __LINE__);
		df_array_free(&jxl);
	}
	df_array_free(&ragged);

	const df_image* const before = df_ff_shown_picture(&fixture_scratch->ff, ragged_path);
	fixture_scratch->encoded = df_ff_turn(&fixture_scratch->ff, ragged_path, DRAW_SIMPLE_ROT_90);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->encoded.op),
	                  fixture_scratch->encoded.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->encoded);

	{
		df_array file;
		df_array back;
		df_array_init(&file, 1);
		df_array_init(&back, 1);
		(void)df_test_read_file(ragged_path, &file);
		(void)given_back_jpeg_bytes(t, df_array_bytes(&file), &back);
		df_expect_bool_eq(t, false, back.count == 0, "still giving a JPEG back", __FILE__, __LINE__);
		df_array_free(&back);
		df_array_free(&file);
	}

	df_image* const expected = transform_image(before, DRAW_SIMPLE_ROT_270);
	const df_image* const after = df_ff_shown_picture(&fixture_scratch->ff, ragged_path);
	if (DD_EXPECT(t, expected != NULL && after != NULL))
	{
		df_expect_bool_eq(t, true,
		                  expected->pixels.width == after->pixels.width &&
		                      expected->pixels.height == after->pixels.height,
		                  "shows turned", __FILE__, __LINE__);
		const double mean = df_mean_channel_difference(expected, after);
		df_expect_bool_eq(t, true, mean < 4.0, "its picture turned clockwise", __FILE__, __LINE__);
	}
	df_image_release(after);
	df_image_release(expected);
	df_image_release(before);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A JPEG XL takes a metadata edit where it keeps its packet. The fixture is libjxl's, its EXIF and packet
// Brotli-compressed between the two parts of its codestream: read with libfiles' own Brotli decoder, the first
// edit writes them plain where they stood, and the next, which fits, is patched. The picture never changes.
static void should_rate_and_tag_a_jxl(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata before_props;
		df_metadata_edits first;
		df_item_metadata props;
		df_metadata_edits second;
		df_item_metadata again_props;
		df_file_scan_result before;
		df_file_load_result pixels_before;
		df_file_update_result rated;
		df_file_scan_result after;
		df_file_update_result again;
		df_file_scan_result again_scan;
		df_file_load_result pixels_after;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	(void)copy_test_file(test_file_path(df_cs("zoltan-tasi.jxl"),
	                                    dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf)),
	                     path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->before = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	fixture_scratch->pixels_before = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, fixture_scratch->before.success && fixture_scratch->pixels_before.success,
	                  "the fixture reads", __FILE__, __LINE__);
	df_file_scan_result_to_props(&fixture_scratch->before, &fixture_scratch->before_props);

	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 4;
	(void)df_tag_set_parse(&fixture_scratch->first.add_tags, df_cs("harbour"));
	fixture_scratch->rated = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->first, NULL, NULL,
	                                                  false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->rated.op),
	                  fixture_scratch->rated.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->rated);
	df_expect_bool_eq(t, false,
	                  path_exists(
						  path_with_extension(path, df_cs(".xmp"),
	                                          dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf))),
	                  "no sidecar beside a JPEG XL", __FILE__, __LINE__);

	fixture_scratch->after = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after, &fixture_scratch->props);
	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->props.rating, "the rating reads back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("harbour")),
	                  "the tag reads back", __FILE__, __LINE__);
	df_expect_u32_eq(t, fixture_scratch->before.width, fixture_scratch->after.width,
	                 "the size is the codestream's still", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(fixture_scratch->before_props.camera_model),
	                   df_interned_text(fixture_scratch->props.camera_model), "the EXIF is kept", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->after);
	df_file_scan_result_free(&fixture_scratch->before);

	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 2;
	fixture_scratch->again = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->second, NULL, NULL,
	                                                  false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->second);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->again.op),
	                  fixture_scratch->again.op.error_message, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->again.staged, "an edit that fits is patched where it lies", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->again);

	fixture_scratch->again_scan = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->again_scan, &fixture_scratch->again_props);
	df_expect_i32_eq(t, 2, (int32_t)fixture_scratch->again_props.rating, "the second rating reads back", __FILE__,
	                 __LINE__);
	df_file_scan_result_free(&fixture_scratch->again_scan);

	fixture_scratch->pixels_after = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, fixture_scratch->pixels_after.success, "the picture reads", __FILE__, __LINE__);
	const df_image* const sb = df_file_load_result_to_surface(&fixture_scratch->pixels_before, (ld_size){0, 0}, false,
	                                                          NULL, 0, DF_DECODE_INTENT_DISPLAY);
	const df_image* const sa = df_file_load_result_to_surface(&fixture_scratch->pixels_after, (ld_size){0, 0}, false,
	                                                          NULL, 0, DF_DECODE_INTENT_DISPLAY);
	const dd_image_view vb = df_image_view(sb);
	const dd_image_view va = df_image_view(sa);
	df_expect_bool_eq(t, true, draw_surface_pixel_difference(&vb, &va) == DRAW_DIFFERENCE_EQUAL,
	                  "the picture is unchanged", __FILE__, __LINE__);
	df_image_release(sa);
	df_image_release(sb);
	df_file_load_result_free(&fixture_scratch->pixels_after);
	df_file_load_result_free(&fixture_scratch->pixels_before);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A HEIC or an AVIF takes a metadata edit in its own items, as libheif adds them, with no sidecar: the first edit
// gives the file a packet and writes the place to the EXIF it holds; the next, which fits, is patched where the file
// lies. The picture never changes.
static void should_rate_and_tag_a_heif(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata before_props;
		df_metadata_edits first;
		df_item_metadata props;
		df_metadata_edits second;
		df_item_metadata again_props;
		df_file_scan_result before;
		df_file_load_result pixels_before;
		df_file_update_result rated;
		df_file_scan_result after;
		df_item_metadata exif_props;
		df_file_update_result again;
		df_file_scan_result again_scan;
		df_file_load_result pixels_after;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(sys_path_extension(name),
	                                               dd_slice_of(fixture_scratch->path_buf,
	                                                           sizeof fixture_scratch->path_buf));
	(void)copy_test_file(test_file_path(name, dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf)),
	                     path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->before = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	fixture_scratch->pixels_before = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, fixture_scratch->before.success && fixture_scratch->pixels_before.success, "heif reads",
	                  __FILE__, __LINE__);
	df_file_scan_result_to_props(&fixture_scratch->before, &fixture_scratch->before_props);
	const bool had_exif = df_file_scan_result_exif_bytes(&fixture_scratch->before).len > 0;

	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 4;
	(void)df_tag_set_parse(&fixture_scratch->first.add_tags, df_cs("harbour"));
	fixture_scratch->first.has_location_coordinate = true;
	fixture_scratch->first.location_coordinate = df_gps_make(50.0875, 14.4214);
	fixture_scratch->rated = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->first, NULL, NULL,
	                                                  false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->rated.op),
	                  fixture_scratch->rated.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->rated);
	df_expect_bool_eq(t, false,
	                  path_exists(
						  path_with_extension(path, df_cs(".xmp"),
	                                          dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf))),
	                  "no sidecar beside a HEIF", __FILE__, __LINE__);

	fixture_scratch->after = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after, &fixture_scratch->props);
	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->props.rating, "the rating reads back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(df_interned_text(fixture_scratch->props.tags), df_cs("harbour")),
	                  "the tag reads back", __FILE__, __LINE__);
	df_expect_gps_eq(t, df_gps_make(50.0875, 14.4214), fixture_scratch->props.coordinate, "the place reads back",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, fixture_scratch->before.width, fixture_scratch->after.width, "the size is the image's still",
	                 __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(fixture_scratch->before_props.camera_model),
	                   df_interned_text(fixture_scratch->props.camera_model), "the EXIF is kept", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->after);
	df_file_scan_result_free(&fixture_scratch->before);

	if (had_exif)
	{
		fixture_scratch->exif_props = df_extract_properties(path, DF_TEST_META_EXIF);
		df_expect_gps_eq(t, df_gps_make(50.0875, 14.4214), fixture_scratch->exif_props.coordinate,
		                 "the EXIF holds the place too", __FILE__, __LINE__);
	}

	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 2;
	fixture_scratch->again = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->second, NULL, NULL,
	                                                  false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->second);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->again.op),
	                  fixture_scratch->again.op.error_message, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->again.staged, "an edit that fits is patched where it lies", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->again);

	fixture_scratch->again_scan = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->again_scan, &fixture_scratch->again_props);
	df_expect_i32_eq(t, 2, (int32_t)fixture_scratch->again_props.rating, "the second rating reads back", __FILE__,
	                 __LINE__);
	df_file_scan_result_free(&fixture_scratch->again_scan);

	fixture_scratch->pixels_after = df_files_load(&fixture_scratch->ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, fixture_scratch->pixels_after.success, "the picture reads", __FILE__, __LINE__);
	const df_image* const sb = df_file_load_result_to_surface(&fixture_scratch->pixels_before, (ld_size){0, 0}, false,
	                                                          NULL, 0, DF_DECODE_INTENT_DISPLAY);
	const df_image* const sa = df_file_load_result_to_surface(&fixture_scratch->pixels_after, (ld_size){0, 0}, false,
	                                                          NULL, 0, DF_DECODE_INTENT_DISPLAY);
	const dd_image_view vb = df_image_view(sb);
	const dd_image_view va = df_image_view(sa);
	df_expect_bool_eq(t, true, draw_surface_pixel_difference(&vb, &va) == DRAW_DIFFERENCE_EQUAL,
	                  "the picture is unchanged", __FILE__, __LINE__);
	df_image_release(sa);
	df_image_release(sb);
	df_file_load_result_free(&fixture_scratch->pixels_after);
	df_file_load_result_free(&fixture_scratch->pixels_before);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A JPEG XL with no metadata is a bare codestream, as Diffractor writes one; its first packet puts it in a
// container, the codestream inside it unchanged.
static void should_rate_a_bare_jxl(dd_test* t)
{
	struct
	{
		df_files ff;
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata props;
		df_file_load_result source;
		df_file_update_result result;
		df_file_scan_result scan;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->source = df_files_load(&fixture_scratch->ff,
	                                        test_file_path(df_cs("Test.jpg"),
	                                                       dd_slice_of(fixture_scratch->src_buf,
	                                                                   sizeof fixture_scratch->src_buf)),
	                                        false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const src_surf = df_file_load_result_to_surface(&fixture_scratch->source, (ld_size){0, 0}, false,
	                                                                NULL, 0, DF_DECODE_INTENT_DISPLAY);
	const df_encoded_image* const image = df_save_jxl(src_surf, NULL, NULL, DD_ORIENTATION_TOP_LEFT, NULL);
	df_image_release(src_surf);
	df_file_load_result_free(&fixture_scratch->source);
	if (!df_expect_bool_eq(t, true, image != NULL, "encoded", __FILE__, __LINE__))
	{
		df_files_free(&fixture_scratch->ff);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, df_encoded_image_data(image)), "stored", __FILE__, __LINE__);
	df_encoded_image_release(image);

	df_array bare;
	df_array_init(&bare, 1);
	(void)df_test_read_file(path, &bare);
	df_expect_bool_eq(t, true, bare.count > 2 && bare.p[0] == 0xFF && bare.p[1] == 0x0A, "written bare", __FILE__,
	                  __LINE__);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 5;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	df_array boxed;
	df_array_init(&boxed, 1);
	(void)df_test_read_file(path, &boxed);
	df_expect_bool_eq(t, true, boxed.count > 12 && boxed.p[3] == 0x0C && boxed.p[4] == 'J', "now a container", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true,
	                  boxed.count > bare.count && memcmp(bare.p, boxed.p + (boxed.count - bare.count), bare.count) == 0,
	                  "the codestream is kept whole", __FILE__, __LINE__);
	df_array_free(&boxed);
	df_array_free(&bare);

	fixture_scratch->scan = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->scan, &fixture_scratch->props);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->props.rating, "the rating reads back", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->scan);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// JPX and WBMP have nowhere Diffractor writes metadata, so an edit goes to a sidecar, as a raw file's
// does, and the image is left exactly as it was.
static void should_write_a_sidecar_for_an_image_without_a_writer(dd_test* t, dd_string ext)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_file_update_result result;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->path_buf,
	                                                                sizeof fixture_scratch->path_buf));

	// A WBMP of 8 by 2 pixels, or a JPEG 2000 signature box and file type box.
	const uint8_t wbmp[6] = {0, 0, 8, 2, 0xAA, 0x55};
	const uint8_t jpx[32] = {0,   0,   0,   0x0C, 'j', 'P', ' ', ' ', 0x0D, 0x0A, 0x87, 0x0A, 0,   0,   0,   0x14,
	                         'f', 't', 'y', 'p',  'j', 'p', 'x', ' ', 0,    0,    0,    0,    'j', 'p', 'x', ' '};
	const dd_view_u8 image = dd_string_eq(ext, df_cs(".wbmp")) ? dd_view_u8_make(wbmp, sizeof wbmp)
	                                                           : dd_view_u8_make(jpx, sizeof jpx);
	df_expect_bool_eq(t, true, df_test_write_file(path, image), "image stored", __FILE__, __LINE__);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 3;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);
	df_files_free(&fixture_scratch->ff);

	df_array image_after;
	df_array_init(&image_after, 1);
	(void)df_test_read_file(path, &image_after);
	df_expect_bool_eq(t, true, dd_view_u8_eq(image, df_array_bytes(&image_after)), "image unchanged", __FILE__,
	                  __LINE__);
	df_array_free(&image_after);

	df_array sidecar;
	df_array_init(&sidecar, 1);
	(void)df_test_read_file(path_with_extension(path, df_cs(".xmp"),
	                                            dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf)),
	                        &sidecar);
	df_expect_bool_eq(t, false, sidecar.count == 0, "sidecar written", __FILE__, __LINE__);

	lf_xmp_meta* packet = NULL;
	if (DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &packet)))
	{
		(void)lf_xmp_meta_parse(packet, dd_string_make(sidecar.p, sidecar.count));
		int32_t rating = 0;
		df_expect_bool_eq(t, true,
		                  lf_xmp_get_property_int(packet, LF_XMP_NS_XMP, df_cs("Rating"), &rating, NULL) && rating == 3,
		                  "rating in the sidecar", __FILE__, __LINE__);
		lf_xmp_meta_destroy(packet, t->alloc);
	}
	df_array_free(&sidecar);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An ID3 tag before a FLAC stream does not make a file MPEG audio, whatever its name says, and libfiles
// cannot update FLAC: an edit is refused as one the format cannot store, and the file is left as it was.
// Before, the gate read the first bytes as an MP3's, and the edit failed in libfiles' plan instead.
static void should_refuse_an_edit_to_flac_behind_an_id3_tag(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_file_update_result result;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	// An ID3v2.3 tag of padding alone, then a FLAC stream's signature and STREAMINFO: 44.1 kHz stereo,
	// 16 bits, one second.
	uint8_t file[62];
	memset(file, 0, sizeof file);
	memcpy(file, "ID3\x03\x00\x00\x00\x00\x00\x0A", 10);
	memcpy(file + 20, "fLaC", 4);
	memcpy(file + 24, "\x80\x00\x00\x22", 4);
	memcpy(file + 28, "\x10\x00\x10\x00\x00\x00\x00\x00\x00\x00\x0A\xC4\x42\xF0\x00\x00\xAC\x44", 18);

	const dd_string path = df_test_temps_next_path(df_cs(".mp3"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	(void)df_test_write_file(path, dd_view_u8_make(file, sizeof file));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 3;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, false, df_file_op_result_success(&fixture_scratch->result.op), "the edit is refused", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true,
	                  str_contains(df_cs(fixture_scratch->result.op.error_message),
	                               df_cs("this file format cannot store the metadata")),
	                  "refused as a format that cannot store metadata", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);
	df_files_free(&fixture_scratch->ff);

	df_array after;
	df_array_init(&after, 1);
	(void)df_test_read_file(path, &after);
	DD_EXPECT_BYTES(t, dd_view_u8_make(file, sizeof file), df_array_bytes(&after));
	df_array_free(&after);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_roundtrip_xmp_disc_metadata(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_item_metadata props;
		df_rescan_spec spec;
		df_file_update_result result;
		df_file_scan_result scanned;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = test_file_path(df_cs("Byzantium.avi"),
	                                        dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path = df_test_temps_next_path(sys_path_extension(source),
	                                               dd_slice_of(fixture_scratch->path_buf,
	                                                           sizeof fixture_scratch->path_buf));
	(void)copy_test_file(source, path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_disk_num = true;
	fixture_scratch->edits.disk_num = df_number_pair(2, 3);
	fixture_scratch->spec = df_ff_inspect_rescan(path);
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), &fixture_scratch->spec);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);

	const dd_string sc = df_detect_xmp_sidecar(path,
	                                           dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf));
	fixture_scratch->scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->result, path, sc);
	df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->props);
	df_expect_i32_eq(t, 2, (int32_t)df_item_details_of(&fixture_scratch->props)->disk.x,
	                 "disc number round trips from XMP", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_item_details_of(&fixture_scratch->props)->disk.y,
	                 "disc total round trips from XMP", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->scanned);
	df_file_update_result_free(&fixture_scratch->result);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #252 - a rotated video reported its rotation until a label was applied, after which the
// tile flipped from portrait to landscape. The recorded orientation has to survive the write, so
// this scans the rotated fixture, writes a label, and reads the orientation back.
static void should_keep_video_rotation_through_a_metadata_write(dd_test* t)
{
	struct
	{
		df_files ff;
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_item_metadata before_props;
		df_metadata_edits set_label;
		df_item_metadata ps;
		df_file_scan_result before;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result scanned;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string save_path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_sub_file_path(df_cs("excluded1"), df_cs("rotated90.mp4"),
	                                               dd_slice_of(fixture_scratch->load_buf,
	                                                           sizeof fixture_scratch->load_buf));

	fixture_scratch->before = df_ff_scan_file(&fixture_scratch->ff, load_path, df_string_empty());
	df_expect_bool_eq(t, true, fixture_scratch->before.success, "the rotated fixture scans", __FILE__, __LINE__);
	df_expect_u32_eq(t, 560, fixture_scratch->before.width, "coded width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 320, fixture_scratch->before.height, "coded height", __FILE__, __LINE__);
	df_file_scan_result_to_props(&fixture_scratch->before, &fixture_scratch->before_props);
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, fixture_scratch->before_props.orientation,
	                         "the fixture is a video carrying a 90 degree display matrix", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->before);

	df_metadata_edits_init(&fixture_scratch->set_label);
	fixture_scratch->set_label.has_label = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->set_label.label, sizeof fixture_scratch->set_label.label),
	                   df_cs(DF_LABEL_APPROVED_TEXT));
	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->set_label,
	                                           NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                           &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->set_label);

	const dd_string sc = df_detect_xmp_sidecar(save_path,
	                                           dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf));
	fixture_scratch->scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->written, save_path, sc);
	df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->ps);
	df_expect_text_ieq(t, df_cs(DF_LABEL_APPROVED_TEXT),
	                   df_interned_text(df_item_details_of(&fixture_scratch->ps)->label),
	                   "label written to the rotated video", __FILE__, __LINE__);
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, fixture_scratch->ps.orientation,
	                         "rotation survives a metadata write", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->scanned);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #134 - ratings and labels could not be applied to files whose name contains emoji.
// Emoji are non-BMP: surrogate pairs in the UTF-16 filesystem API and 4-byte sequences in the
// UTF-8 path the model carries. The in-place update path is the risky one - it derives a
// temporary name from the original, writes it, then replaces the original - so the name has to
// survive creation, a rescan, the replacement, and a second rescan without being mangled.
static void should_update_rating_and_label_for_emoji_filename(dd_test* t)
{
	struct
	{
		df_files ff;
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_metadata_edits create_edits;
		df_item_metadata ps;
		df_metadata_edits label_edits;
		df_metadata_edits clear_edits;
		df_rescan_spec spec1;
		df_file_update_result created;
		df_file_scan_result scanned;
		df_rescan_spec spec2;
		df_file_update_result labelled;
		df_rescan_spec spec3;
		df_file_update_result cleared;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string emoji_name = df_cs("test-\xF0\x9F\x8E\x89\xF0\x9F\x92\xA3.jpg"); // test-🎉💣.jpg

	const dd_string folder = df_test_temps_next_folder(df_cs("emoji-names"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string save_path = path_combine_file(folder, emoji_name,
	                                              dd_slice_of(fixture_scratch->save_buf,
	                                                          sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                          sizeof fixture_scratch->load_buf));

	df_metadata_edits_init(&fixture_scratch->create_edits);
	fixture_scratch->create_edits.has_rating = true;
	fixture_scratch->create_edits.rating = 3;
	fixture_scratch->spec1 = df_ff_inspect_rescan(save_path);
	fixture_scratch->created = df_files_update(&fixture_scratch->ff, load_path, save_path,
	                                           &fixture_scratch->create_edits, NULL, NULL, false, df_string_empty(),
	                                           df_string_empty(), &fixture_scratch->spec1, NULL);
	df_metadata_edits_free(&fixture_scratch->create_edits);

	df_expect_bool_eq(t, true, path_exists(save_path), "emoji-named file created", __FILE__, __LINE__);
	df_expect_text_ieq(t, emoji_name, sys_path_file_name(save_path), "emoji name is not mangled on write", __FILE__,
	                   __LINE__);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->created, save_path,
		                                                   sc);
		df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->ps);
		df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->ps.rating, "rating written to emoji-named file", __FILE__,
		                 __LINE__);
		df_file_scan_result_free(&fixture_scratch->scanned);
	}
	df_file_update_result_free(&fixture_scratch->created);

	// In-place: this is the temp-file-then-replace path, and the only one the report exercises.
	df_metadata_edits_init(&fixture_scratch->label_edits);
	fixture_scratch->label_edits.has_label = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->label_edits.label,
	                               sizeof fixture_scratch->label_edits.label),
	                   df_cs(DF_LABEL_APPROVED_TEXT));
	fixture_scratch->spec2 = df_ff_inspect_rescan(save_path);
	fixture_scratch->labelled = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->label_edits,
	                                                     NULL, NULL, false, df_string_empty(), &fixture_scratch->spec2);
	df_metadata_edits_free(&fixture_scratch->label_edits);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->labelled, save_path,
		                                                   sc);
		df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->ps);
		df_expect_text_ieq(t, df_cs(DF_LABEL_APPROVED_TEXT),
		                   df_interned_text(df_item_details_of(&fixture_scratch->ps)->label),
		                   "label written in place to emoji-named file", __FILE__, __LINE__);
		df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->ps.rating, "existing rating survives the in-place replacement",
		                 __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->scanned);
	}
	df_file_update_result_free(&fixture_scratch->labelled);

	df_metadata_edits_init(&fixture_scratch->clear_edits);
	fixture_scratch->clear_edits.remove_rating = true;
	fixture_scratch->clear_edits.has_label = true;
	fixture_scratch->clear_edits.label[0] = '\0';
	fixture_scratch->spec3 = df_ff_inspect_rescan(save_path);
	fixture_scratch->cleared = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->clear_edits,
	                                                    NULL, NULL, false, df_string_empty(), &fixture_scratch->spec3);
	df_metadata_edits_free(&fixture_scratch->clear_edits);

	{
		const dd_string sc = df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf,
		                                                                  sizeof fixture_scratch->xmp_buf));
		fixture_scratch->scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->cleared, save_path,
		                                                   sc);
		df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->ps);
		df_expect_i32_eq(t, 0, (int32_t)fixture_scratch->ps.rating, "rating cleared from emoji-named file", __FILE__,
		                 __LINE__);
		df_expect_text_ieq(t, df_string_empty(), df_interned_text(df_item_details_of(&fixture_scratch->ps)->label),
		                   "label cleared from emoji-named file", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->scanned);
	}
	df_file_update_result_free(&fixture_scratch->cleared);
	df_files_free(&fixture_scratch->ff);

	// A failed replacement leaves the working file behind, which is how the reporter saw the
	// original name "disappear"; only the emoji-named file may remain.
	df_expect_bool_eq(t, true, path_exists(save_path), "emoji-named file survives every update", __FILE__, __LINE__);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = t->alloc;
	const dd_block* listing = NULL;
	(void)sys_listing_list(folder, false, &scratch, &pack, &listing, NULL);
	size_t file_count = 0;
	if (listing != NULL)
	{
		size_t total = 0;
		const sys_entry* const entries = sys_listing_entries(listing, &total);
		for (size_t i = 0; i < total; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				++file_count;
			}
		}
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);
	df_expect_size_eq(t, 1, file_count, "no temporary files left beside the emoji-named file", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The Date tool exists to correct a file whose capture time is wrong, and Test.jpg carries an EXIF
// DateTimeOriginal of its own. Writing only photoshop:DateCreated - the lowest-authority capture
// source - would leave that EXIF tag winning, and the tool would silently do nothing (#184).
static void should_write_an_edited_original_date(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata before;
		df_metadata_edits edits;
		df_item_metadata after;
		df_file_scan_result before_scan;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result after_scan;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                          sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->before_scan = df_ff_scan_file(&fixture_scratch->ff, load_path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->before_scan, &fixture_scratch->before);
	df_file_scan_result_free(&fixture_scratch->before_scan);
	df_expect_date_eq(t, make_date(2012, 9, 14, 19, 21, 14), df_date_pack_original(&fixture_scratch->before.dates),
	                  "the file starts with its own date", __FILE__, __LINE__);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_date_original = true;
	fixture_scratch->edits.date_original = make_date(1980, 6, 1, 9, 30, 0);

	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits,
	                                           NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                           &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);

	fixture_scratch->after_scan = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->written, save_path,
	                                                      df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after_scan, &fixture_scratch->after);
	df_file_scan_result_free(&fixture_scratch->after_scan);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);

	df_expect_date_eq(t, make_date(1980, 6, 1, 9, 30, 0), df_date_pack_original(&fixture_scratch->after.dates),
	                  "the edited date is what the file reports", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(1980, 6, 1, 9, 30, 0), df_item_metadata_created(&fixture_scratch->after),
	                  "and it is the date the item shows", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The same rule on the Created axis: Test.jpg carries its own EXIF DateTimeDigitized, which outranks
// xmp:CreateDate, so writing only the XMP property would leave that tag winning and the edit would
// silently do nothing. Original must survive it - correcting when a file was made says nothing about
// when the picture was taken.
static void should_write_an_edited_created_date(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata before;
		df_metadata_edits edits;
		df_item_metadata after;
		df_file_scan_result before_scan;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result after_scan;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                          sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->before_scan = df_ff_scan_file(&fixture_scratch->ff, load_path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->before_scan, &fixture_scratch->before);
	df_file_scan_result_free(&fixture_scratch->before_scan);
	df_expect_date_eq(t, make_date(2012, 9, 14, 19, 21, 14), df_date_pack_created(&fixture_scratch->before.dates),
	                  "the file starts with its own date", __FILE__, __LINE__);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_date_created = true;
	fixture_scratch->edits.date_created = make_date(1994, 3, 7, 14, 5, 0);

	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits,
	                                           NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                           &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);

	fixture_scratch->after_scan = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->written, save_path,
	                                                      df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after_scan, &fixture_scratch->after);
	df_file_scan_result_free(&fixture_scratch->after_scan);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);

	df_expect_date_eq(t, make_date(1994, 3, 7, 14, 5, 0), df_date_pack_created(&fixture_scratch->after.dates),
	                  "the edited date is what the file reports", __FILE__, __LINE__);
	df_expect_date_eq(t, df_date_pack_original(&fixture_scratch->before.dates),
	                  df_date_pack_original(&fixture_scratch->after.dates),
	                  "an edit to one date leaves the others alone", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_exif_rating(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits1;
		df_item_metadata ps;
		df_metadata_edits edits2;
		df_rescan_spec spec1;
		df_file_update_result set_rating;
		df_file_scan_result actual_scanned;
		df_item_metadata actual_exif;
		df_item_metadata actual_xmp;
		df_rescan_spec spec2;
		df_file_update_result clear_rating;
		df_item_metadata actual_iptc;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("exif-rating.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                                 sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits1);
	fixture_scratch->edits1.has_rating = true;
	fixture_scratch->edits1.rating = 3;

	fixture_scratch->spec1 = df_ff_inspect_rescan(save_path);
	fixture_scratch->set_rating = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits1,
	                                              NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                              &fixture_scratch->spec1, NULL);
	df_metadata_edits_free(&fixture_scratch->edits1);

	{
		fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->set_rating,
		                                                          save_path, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
		df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->ps.rating, "to_props", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->actual_scanned);

		fixture_scratch->actual_exif = df_extract_properties(save_path, DF_TEST_META_EXIF);
		fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);
		df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->actual_xmp.rating, "XMP", __FILE__, __LINE__);
		df_expect_i32_eq(t, 3, (int32_t)fixture_scratch->actual_exif.rating, "exif", __FILE__, __LINE__);
	}
	df_file_update_result_free(&fixture_scratch->set_rating);

	df_metadata_edits_init(&fixture_scratch->edits2);
	fixture_scratch->edits2.remove_rating = true;
	fixture_scratch->spec2 = df_ff_inspect_rescan(save_path);
	fixture_scratch->clear_rating = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->edits2,
	                                                         NULL, NULL, false, df_string_empty(),
	                                                         &fixture_scratch->spec2);
	df_metadata_edits_free(&fixture_scratch->edits2);

	{
		fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->clear_rating,
		                                                          save_path, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
		df_expect_i32_eq(t, 0, (int32_t)fixture_scratch->ps.rating, "cleared rating", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->actual_scanned);

		fixture_scratch->actual_exif = df_extract_properties(save_path, DF_TEST_META_EXIF);
		fixture_scratch->actual_iptc = df_extract_properties(save_path, DF_TEST_META_IPTC);
		fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);
		df_expect_i32_eq(t, 0, (int32_t)fixture_scratch->actual_xmp.rating, "XMP", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, (int32_t)fixture_scratch->actual_exif.rating, "exif", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, (int32_t)fixture_scratch->actual_iptc.rating, "IPTC", __FILE__, __LINE__);
	}
	df_file_update_result_free(&fixture_scratch->clear_rating);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_formatted_text(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits1;
		df_item_metadata ps;
		df_rescan_spec spec;
		df_file_update_result described;
		df_file_scan_result actual_scanned;
		df_item_metadata actual_exif;
		df_item_metadata actual_iptc;
		df_item_metadata actual_xmp;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("exif-rating.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                                 sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));
	const dd_string desc_text = df_cs("a\tb\nc");

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits1);
	fixture_scratch->edits1.has_description = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits1.description,
	                               sizeof fixture_scratch->edits1.description),
	                   desc_text);

	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->described = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits1,
	                                             NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                             &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->edits1);

	fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->described,
	                                                          save_path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
	df_expect_text_ieq(t, desc_text, df_interned_text(fixture_scratch->ps.description), "to_props", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->actual_scanned);
	df_file_update_result_free(&fixture_scratch->described);
	df_files_free(&fixture_scratch->ff);

	fixture_scratch->actual_exif = df_extract_properties(save_path, DF_TEST_META_EXIF);
	fixture_scratch->actual_iptc = df_extract_properties(save_path, DF_TEST_META_IPTC);
	fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);
	df_expect_text_ieq(t, desc_text, df_interned_text(fixture_scratch->actual_xmp.description), "XMP", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, desc_text, df_interned_text(fixture_scratch->actual_exif.description), "exif", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, desc_text, df_interned_text(fixture_scratch->actual_iptc.description), "IPTC", __FILE__,
	                   __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_synopsis(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_item_metadata ps;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result actual_scanned;
		df_item_metadata actual_xmp;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("exif-rating.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                                 sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));
	const dd_string synopsis_text = df_cs("A long description of what happens");

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_synopsis = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.synopsis, sizeof fixture_scratch->edits.synopsis),
	                   synopsis_text);
	df_expect_bool_eq(t, true, df_metadata_edits_has_changes(&fixture_scratch->edits), "synopsis counts as a change",
	                  __FILE__, __LINE__);

	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits,
	                                           NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                           &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);

	fixture_scratch->actual_scanned = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->written,
	                                                          save_path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->actual_scanned, &fixture_scratch->ps);
	df_expect_text_ieq(t, synopsis_text, df_interned_text(df_item_details_of(&fixture_scratch->ps)->synopsis),
	                   "to_props", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->actual_scanned);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);

	fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);
	df_expect_text_ieq(t, synopsis_text, df_interned_text(df_item_details_of(&fixture_scratch->actual_xmp)->synopsis),
	                   "XMP", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_metadata(dd_test* t, dd_string name)
{
	struct
	{
		df_files ff;
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp1_buf[DF_PATH_CAP];
		uint8_t xmp2_buf[DF_PATH_CAP];
		df_metadata_edits metadata_edits;
		df_item_metadata expected;
		df_item_metadata actual;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result sr_expected;
		df_file_scan_result sr_actual;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string ext = sys_path_extension(name);
	const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->save_buf,
	                                                                     sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));

	df_tag_set tags_to_add;
	df_tag_set_init(&tags_to_add);
	(void)df_tag_set_parse(&tags_to_add, df_cs("key1 key2 key3"));

	df_metadata_edits_init(&fixture_scratch->metadata_edits);
	(void)df_tag_set_copy(&fixture_scratch->metadata_edits.add_tags, &tags_to_add);
	fixture_scratch->metadata_edits.has_copyright_notice = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.copyright_notice,
	                               sizeof fixture_scratch->metadata_edits.copyright_notice),
	                   df_cs("Copyright xx"));
	fixture_scratch->metadata_edits.has_rating = true;
	fixture_scratch->metadata_edits.rating = 3;
	fixture_scratch->metadata_edits.has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.title,
	                               sizeof fixture_scratch->metadata_edits.title),
	                   df_cs("Title xx"));
	fixture_scratch->metadata_edits.has_description = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.description,
	                               sizeof fixture_scratch->metadata_edits.description),
	                   df_cs("Description xx"));

	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path,
	                                           &fixture_scratch->metadata_edits, NULL, NULL, false, df_string_empty(),
	                                           df_string_empty(), &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->metadata_edits);

	fixture_scratch->sr_expected = df_ff_scan_file(
		&fixture_scratch->ff, load_path,
		df_detect_xmp_sidecar(load_path, dd_slice_of(fixture_scratch->xmp1_buf, sizeof fixture_scratch->xmp1_buf)));
	fixture_scratch->sr_actual = df_ff_scan_after_update(
		&fixture_scratch->ff, &fixture_scratch->written, save_path,
		df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp2_buf, sizeof fixture_scratch->xmp2_buf)));

	df_file_scan_result_to_props(&fixture_scratch->sr_expected, &fixture_scratch->expected);
	df_file_scan_result_to_props(&fixture_scratch->sr_actual, &fixture_scratch->actual);

	fixture_scratch->expected.title = df_interned_of(df_cs("Title xx"));
	df_test_set_detail(&fixture_scratch->expected, copyright_notice, df_interned_of(df_cs("Copyright xx")));
	fixture_scratch->expected.description = df_interned_of(df_cs("Description xx"));
	fixture_scratch->expected.rating = 3;
	fixture_scratch->expected.tags = df_interned_of(
		make_unique_tags(df_interned_text(fixture_scratch->expected.tags), &tags_to_add));

	reconcile_write_mutable_dates(t, &fixture_scratch->expected, &fixture_scratch->actual, "metadata", __FILE__,
	                              __LINE__);
	df_expect_metadata(t, &fixture_scratch->expected, &fixture_scratch->actual, "metadata", __FILE__, __LINE__);

	df_tag_set_free(&tags_to_add);
	df_file_scan_result_free(&fixture_scratch->sr_actual);
	df_file_scan_result_free(&fixture_scratch->sr_expected);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void assert_creator_round_trip(dd_test* t, df_files* ff, dd_string load_path, dd_string input,
                                      dd_view_string creator_names)
{
	struct
	{
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata props;
		uint8_t exp_buf[DF_LINE_CAP];
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result scanned;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_copyright_creator = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.copyright_creator,
	                               sizeof fixture_scratch->edits.copyright_creator),
	                   input);
	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(ff, load_path, save_path, &fixture_scratch->edits, NULL, NULL, false,
	                                           df_string_empty(), df_string_empty(), &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);

	fixture_scratch->scanned = df_ff_scan_after_update(
		ff, &fixture_scratch->written, save_path,
		df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf)));
	df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->props);

	txt_str_out exp_out = txt_str_out_make(dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf));
	for (size_t i = 0; i < creator_names.len; ++i)
	{
		txt_str_join(&exp_out, creator_names.p[i], df_cs(" "), true);
	}
	df_expect_text_ieq(t, txt_str_out_text(&exp_out),
	                   df_interned_text(df_item_details_of(&fixture_scratch->props)->copyright_creator),
	                   "creator array read-back", __FILE__, __LINE__);

	dd_string parts[16];
	size_t part_count = 0;
	(void)txt_str_split(df_interned_text(df_item_details_of(&fixture_scratch->props)->copyright_creator), true, NULL,
	                    (dd_slice_string){parts, 16}, &part_count);
	df_expect_size_eq(t, creator_names.len, part_count, "creator array boundary count", __FILE__, __LINE__);
	for (size_t i = 0; i < creator_names.len && i < part_count; ++i)
	{
		df_expect_text_ieq(t, creator_names.p[i], parts[i], "creator array item", __FILE__, __LINE__);
	}

	df_file_scan_result_free(&fixture_scratch->scanned);
	df_file_update_result_free(&fixture_scratch->written);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_preserve_creator_names_with_apostrophes(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	const dd_string c1[3] = {DD_STR("Jane O'Brien"), DD_STR("Alex"), DD_STR("Smith; Pat")};
	const dd_string c2[2] = {DD_STR("\"Weird Al\" Yankovic"), DD_STR("Madonna")};
	const dd_string c3[2] = {DD_STR("Doe, Jane"), DD_STR("Alex")};
	const dd_string c4[3] = {DD_STR("Jane Doe"), DD_STR("'Bud' Abbott"), DD_STR("Lou Costello")};
	const dd_string c5[1] = {DD_STR("Doe, Jane")};
	const dd_string c6[3] = {DD_STR("Alex"), DD_STR("'Til Tuesday"), DD_STR("Bob")};

	assert_creator_round_trip(t, &ff, load_path, df_cs("Jane O'Brien; Alex; \"Smith; Pat\""), (dd_view_string){c1, 3});
	assert_creator_round_trip(t, &ff, load_path, df_cs("\"Weird Al\" Yankovic; Madonna"), (dd_view_string){c2, 2});
	assert_creator_round_trip(t, &ff, load_path, df_cs("\"Doe, Jane\" ; Alex"), (dd_view_string){c3, 2});
	assert_creator_round_trip(t, &ff, load_path, df_cs("Jane Doe; 'Bud' Abbott; Lou Costello"),
	                          (dd_view_string){c4, 3});
	assert_creator_round_trip(t, &ff, load_path, df_cs("\"Doe, Jane\" "), (dd_view_string){c5, 1});
	assert_creator_round_trip(t, &ff, load_path, df_cs("Alex; 'Til Tuesday; Bob"), (dd_view_string){c6, 3});
	df_files_free(&ff);
}

static void should_add_remove_tags(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp1_buf[DF_PATH_CAP];
		uint8_t xmp2_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits1;
		df_item_metadata expected;
		df_item_metadata actual;
		df_metadata_edits edits2;
		uint8_t tags_buf[DF_MESSAGE_CAP];
		df_item_metadata actual2;
		df_rescan_spec spec1;
		df_file_update_result add_result;
		df_file_scan_result sr_expected;
		df_file_scan_result sr_actual;
		df_rescan_spec spec2;
		df_file_update_result remove_result;
		df_file_scan_result sr_actual2;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string ext = sys_path_extension(name);
	const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->save_buf,
	                                                                     sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));

	df_tag_set tags_to_add;
	df_tag_set tags_to_remove;
	df_tag_set_init(&tags_to_add);
	df_tag_set_init(&tags_to_remove);
	(void)df_tag_set_parse(&tags_to_add, df_cs("\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8\xD0\xBC yyyy zzzz"));
	(void)df_tag_set_parse(&tags_to_remove, df_cs("\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8\xD0\xBC zzzz"));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_tag_set_free(&tags_to_remove);
		df_tag_set_free(&tags_to_add);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_metadata_edits_init(&fixture_scratch->edits1);
	(void)df_tag_set_copy(&fixture_scratch->edits1.add_tags, &tags_to_add);
	fixture_scratch->spec1 = df_ff_inspect_rescan(save_path);
	fixture_scratch->add_result = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits1,
	                                              NULL, NULL, false, df_string_empty(), df_string_empty(),
	                                              &fixture_scratch->spec1, NULL);
	df_metadata_edits_free(&fixture_scratch->edits1);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->add_result.op),
	                  fixture_scratch->add_result.op.error_message, __FILE__, __LINE__);

	fixture_scratch->sr_expected = df_ff_scan_file(
		&fixture_scratch->ff, load_path,
		df_detect_xmp_sidecar(load_path, dd_slice_of(fixture_scratch->xmp1_buf, sizeof fixture_scratch->xmp1_buf)));
	fixture_scratch->sr_actual = df_ff_scan_after_update(
		&fixture_scratch->ff, &fixture_scratch->add_result, save_path,
		df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp2_buf, sizeof fixture_scratch->xmp2_buf)));

	df_file_scan_result_to_props(&fixture_scratch->sr_expected, &fixture_scratch->expected);
	df_file_scan_result_to_props(&fixture_scratch->sr_actual, &fixture_scratch->actual);

	fixture_scratch->expected.tags = df_interned_of(
		make_unique_tags(df_interned_text(fixture_scratch->expected.tags), &tags_to_add));
	reconcile_write_mutable_dates(t, &fixture_scratch->expected, &fixture_scratch->actual, "tags added", __FILE__,
	                              __LINE__);
	df_expect_metadata(t, &fixture_scratch->expected, &fixture_scratch->actual, "added", __FILE__, __LINE__);

	df_file_scan_result_free(&fixture_scratch->sr_actual);
	df_file_scan_result_free(&fixture_scratch->sr_expected);
	df_file_update_result_free(&fixture_scratch->add_result);

	df_metadata_edits_init(&fixture_scratch->edits2);
	(void)df_tag_set_copy(&fixture_scratch->edits2.remove_tags, &tags_to_remove);
	fixture_scratch->spec2 = df_ff_inspect_rescan(save_path);
	fixture_scratch->remove_result = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->edits2,
	                                                          NULL, NULL, false, df_string_empty(),
	                                                          &fixture_scratch->spec2);
	df_metadata_edits_free(&fixture_scratch->edits2);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->remove_result.op),
	                  fixture_scratch->remove_result.op.error_message, __FILE__, __LINE__);

	df_tag_set expected_tags;
	df_tag_set_init(&expected_tags);
	(void)df_tag_set_parse(&expected_tags, df_interned_text(fixture_scratch->expected.tags));
	(void)df_tag_set_remove(&expected_tags, &tags_to_remove);
	fixture_scratch->expected.tags = df_interned_of(
		df_tag_set_to_string(&expected_tags, df_cs(" "), true,
	                         dd_slice_of(fixture_scratch->tags_buf, sizeof fixture_scratch->tags_buf)));
	df_tag_set_free(&expected_tags);

	fixture_scratch->sr_actual2 = df_ff_scan_after_update(
		&fixture_scratch->ff, &fixture_scratch->remove_result, save_path,
		df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp2_buf, sizeof fixture_scratch->xmp2_buf)));
	df_file_scan_result_to_props(&fixture_scratch->sr_actual2, &fixture_scratch->actual2);
	reconcile_write_mutable_dates(t, &fixture_scratch->expected, &fixture_scratch->actual2, "tags removed", __FILE__,
	                              __LINE__);
	df_expect_metadata(t, &fixture_scratch->expected, &fixture_scratch->actual2, "removed", __FILE__, __LINE__);

	df_file_scan_result_free(&fixture_scratch->sr_actual2);
	df_file_update_result_free(&fixture_scratch->remove_result);
	df_files_free(&fixture_scratch->ff);
	df_tag_set_free(&tags_to_remove);
	df_tag_set_free(&tags_to_add);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_location(dd_test* t, dd_string name)
{
	struct
	{
		df_files ff;
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t xmp1_buf[DF_PATH_CAP];
		uint8_t xmp2_buf[DF_PATH_CAP];
		df_metadata_edits metadata_edits;
		df_item_metadata expected;
		df_item_metadata actual;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result sr_expected;
		df_file_scan_result sr_actual;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string ext = sys_path_extension(name);
	const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(fixture_scratch->save_buf,
	                                                                     sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));
	const df_gps coordinate = df_gps_make(40.71417, -74.00611);

	df_metadata_edits_init(&fixture_scratch->metadata_edits);
	fixture_scratch->metadata_edits.has_location_coordinate = true;
	fixture_scratch->metadata_edits.location_coordinate = coordinate;
	fixture_scratch->metadata_edits.has_location_place = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.location_place,
	                               sizeof fixture_scratch->metadata_edits.location_place),
	                   df_cs("Big Apple"));
	fixture_scratch->metadata_edits.has_location_state = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.location_state,
	                               sizeof fixture_scratch->metadata_edits.location_state),
	                   df_cs("New York"));
	fixture_scratch->metadata_edits.has_location_country = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.location_country,
	                               sizeof fixture_scratch->metadata_edits.location_country),
	                   df_cs("USA"));

	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->written = df_files_update(&fixture_scratch->ff, load_path, save_path,
	                                           &fixture_scratch->metadata_edits, NULL, NULL, false, df_string_empty(),
	                                           df_string_empty(), &fixture_scratch->spec, NULL);
	df_metadata_edits_free(&fixture_scratch->metadata_edits);

	fixture_scratch->sr_expected = df_ff_scan_file(
		&fixture_scratch->ff, load_path,
		df_detect_xmp_sidecar(load_path, dd_slice_of(fixture_scratch->xmp1_buf, sizeof fixture_scratch->xmp1_buf)));
	fixture_scratch->sr_actual = df_ff_scan_after_update(
		&fixture_scratch->ff, &fixture_scratch->written, save_path,
		df_detect_xmp_sidecar(save_path, dd_slice_of(fixture_scratch->xmp2_buf, sizeof fixture_scratch->xmp2_buf)));

	df_file_scan_result_to_props(&fixture_scratch->sr_expected, &fixture_scratch->expected);
	df_file_scan_result_to_props(&fixture_scratch->sr_actual, &fixture_scratch->actual);

	fixture_scratch->expected.coordinate = coordinate;
	fixture_scratch->expected.location_place = df_interned_of(df_cs("Big Apple"));
	fixture_scratch->expected.location_state = df_interned_of(df_cs("New York"));
	fixture_scratch->expected.location_country = df_interned_of(df_cs("USA"));

	reconcile_write_mutable_dates(t, &fixture_scratch->expected, &fixture_scratch->actual, "location", __FILE__,
	                              __LINE__);
	df_expect_metadata(t, &fixture_scratch->expected, &fixture_scratch->actual, "location", __FILE__, __LINE__);

	df_file_scan_result_free(&fixture_scratch->sr_actual);
	df_file_scan_result_free(&fixture_scratch->sr_expected);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_update_gps_in_exif(dd_test* t)
{
	struct
	{
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		df_metadata_edits metadata_edits;
		df_files ff;
		df_file_update_result upd;
		df_item_metadata actual_exif;
		df_item_metadata actual_iptc;
		df_item_metadata actual_xmp;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(df_cs("IMG_9340.JPG"), dd_slice_of(fixture_scratch->load_buf,
	                                                                              sizeof fixture_scratch->load_buf));
	const df_gps coordinate = df_gps_make(40.71417, -74.00611);

	df_metadata_edits_init(&fixture_scratch->metadata_edits);
	fixture_scratch->metadata_edits.has_location_coordinate = true;
	fixture_scratch->metadata_edits.location_coordinate = coordinate;
	fixture_scratch->metadata_edits.has_location_place = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.location_place,
	                               sizeof fixture_scratch->metadata_edits.location_place),
	                   df_cs("Big Apple"));
	fixture_scratch->metadata_edits.has_location_state = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.location_state,
	                               sizeof fixture_scratch->metadata_edits.location_state),
	                   df_cs("New York"));
	fixture_scratch->metadata_edits.has_location_country = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->metadata_edits.location_country,
	                               sizeof fixture_scratch->metadata_edits.location_country),
	                   df_cs("USA"));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->metadata_edits);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->upd = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->metadata_edits,
	                                       NULL, NULL, false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_file_update_result_free(&fixture_scratch->upd);
	df_metadata_edits_free(&fixture_scratch->metadata_edits);
	df_files_free(&fixture_scratch->ff);

	fixture_scratch->actual_exif = df_extract_properties(save_path, DF_TEST_META_EXIF);
	fixture_scratch->actual_iptc = df_extract_properties(save_path, DF_TEST_META_IPTC);
	fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);

	df_expect_text_ieq(t, df_cs("Big Apple"), df_interned_text(fixture_scratch->actual_iptc.location_place), "IPTC",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("New York"), df_interned_text(fixture_scratch->actual_iptc.location_state), "IPTC",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("USA"), df_interned_text(fixture_scratch->actual_iptc.location_country), "IPTC",
	                   __FILE__, __LINE__);
	df_expect_gps_eq(t, coordinate, fixture_scratch->actual_exif.coordinate, "EXIF", __FILE__, __LINE__);

	df_expect_text_ieq(t, df_cs("Big Apple"), df_interned_text(fixture_scratch->actual_xmp.location_place), "XMP",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("New York"), df_interned_text(fixture_scratch->actual_xmp.location_state), "XMP",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("USA"), df_interned_text(fixture_scratch->actual_xmp.location_country), "XMP", __FILE__,
	                   __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_handle_international_characters(dd_test* t)
{
	struct
	{
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		uint8_t tags_buf[DF_MESSAGE_CAP];
		df_item_metadata ps;
		df_file_update_result upd;
		df_item_metadata actual_exif;
		df_item_metadata actual_iptc;
		df_item_metadata actual_xmp;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                          sizeof fixture_scratch->load_buf));
	const dd_string description = df_cs("In vollen Z\xC3\xBCgen genie\xC3\x9F"
	                                    "en");

	df_tag_set tags;
	df_tag_set_init(&tags);
	(void)df_tag_set_add_one(&tags, df_cs("In vollen Z\xC3\xBCgen genie\xC3\x9F"
	                                      "en"));
	(void)df_tag_set_add_one(&tags, df_cs("N\xC3\xA6ldens takvinge"));
	(void)df_tag_set_add_one(&tags, df_cs("\xC5\xBDi\xC5\xBEkov"));

	uint16_t u16_buf[64];
	size_t u16_units = 0;
	(void)txt_utf8_to_utf16(description, (dd_slice_u16){u16_buf, 64}, &u16_units);
	uint8_t u8_buf[128];
	size_t u8_bytes = 0;
	(void)txt_utf16_to_utf8((dd_view_u16){u16_buf, u16_units}, dd_slice_of(u8_buf, sizeof u8_buf), &u8_bytes);
	df_expect_text_ieq(t, description, dd_string_make(u8_buf, u8_bytes), "utf8 roundtrip", __FILE__, __LINE__);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_description = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.description,
	                               sizeof fixture_scratch->edits.description),
	                   description);
	(void)df_tag_set_parse(&fixture_scratch->edits.remove_tags, df_cs("key1 key2 key3"));
	(void)df_tag_set_copy(&fixture_scratch->edits.add_tags, &tags);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		df_tag_set_free(&tags);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->upd = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits, NULL,
	                                       NULL, false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_file_update_result_free(&fixture_scratch->upd);
	df_metadata_edits_free(&fixture_scratch->edits);

	fixture_scratch->actual_exif = df_extract_properties(save_path, DF_TEST_META_EXIF);
	fixture_scratch->actual_iptc = df_extract_properties(save_path, DF_TEST_META_IPTC);
	fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);

	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->actual_xmp.description), "XMP", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->actual_exif.description), "EXIF", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->actual_iptc.description), "IPTC", __FILE__,
	                   __LINE__);

	const dd_string expected_tags = df_tag_set_to_string(&tags, df_cs(" "), true,
	                                                     dd_slice_of(fixture_scratch->tags_buf,
	                                                                 sizeof fixture_scratch->tags_buf));
	df_expect_text_ieq(t, expected_tags, df_interned_text(fixture_scratch->actual_xmp.tags), "XMP Tags", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, expected_tags, df_interned_text(fixture_scratch->actual_iptc.tags), "IPTC Tags", __FILE__,
	                   __LINE__);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->ps);
	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->ps.description), "description", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, expected_tags, df_interned_text(fixture_scratch->ps.tags), "Tags", __FILE__, __LINE__);

	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	df_tag_set_free(&tags);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #219 - Korean (Hangul) metadata must survive a write/read round-trip
// through IPTC and XMP the same as other non-Latin scripts.
static void should_handle_korean_characters(dd_test* t)
{
	struct
	{
		uint8_t save_buf[DF_PATH_CAP];
		uint8_t load_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		uint8_t tags_buf[DF_MESSAGE_CAP];
		df_item_metadata ps;
		df_file_update_result upd;
		df_item_metadata actual_xmp;
		df_item_metadata actual_iptc;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));
	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                          sizeof fixture_scratch->load_buf));
	// "서울에서 찍은 사진" (a photo taken in Seoul)
	const dd_string description = df_cs(
		"\xEC\x84\x9C\xEC\x9A\xB8\xEC\x97\x90\xEC\x84\x9C \xEC\xB0\x8D\xEC\x9D\x80 \xEC\x82\xAC\xEC\xA7\x84");

	df_tag_set tags;
	df_tag_set_init(&tags);
	(void)df_tag_set_add_one(&tags, df_cs("\xEA\xB0\x80\xEC\xA1\xB1")); // 가족  family
	(void)df_tag_set_add_one(&tags, df_cs("\xEC\x97\xAC\xED\x96\x89")); // 여행  travel
	(void)df_tag_set_add_one(&tags, df_cs("\xEC\x84\x9C\xEC\x9A\xB8")); // 서울  Seoul
	(void)df_tag_set_make_unique(&tags);

	uint16_t u16_buf[64];
	size_t u16_units = 0;
	(void)txt_utf8_to_utf16(description, (dd_slice_u16){u16_buf, 64}, &u16_units);
	uint8_t u8_buf[128];
	size_t u8_bytes = 0;
	(void)txt_utf16_to_utf8((dd_view_u16){u16_buf, u16_units}, dd_slice_of(u8_buf, sizeof u8_buf), &u8_bytes);
	df_expect_text_ieq(t, description, dd_string_make(u8_buf, u8_bytes), "utf8 roundtrip", __FILE__, __LINE__);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_description = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.description,
	                               sizeof fixture_scratch->edits.description),
	                   description);
	(void)df_tag_set_parse(&fixture_scratch->edits.remove_tags, df_cs("key1 key2 key3"));
	(void)df_tag_set_copy(&fixture_scratch->edits.add_tags, &tags);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		df_tag_set_free(&tags);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->upd = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits, NULL,
	                                       NULL, false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_file_update_result_free(&fixture_scratch->upd);
	df_metadata_edits_free(&fixture_scratch->edits);

	fixture_scratch->actual_xmp = df_extract_properties(save_path, DF_TEST_META_XMP);
	fixture_scratch->actual_iptc = df_extract_properties(save_path, DF_TEST_META_IPTC);

	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->actual_xmp.description), "XMP", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->actual_iptc.description), "IPTC", __FILE__,
	                   __LINE__);

	const dd_string expected_tags = df_tag_set_to_string(&tags, df_cs(" "), true,
	                                                     dd_slice_of(fixture_scratch->tags_buf,
	                                                                 sizeof fixture_scratch->tags_buf));
	df_expect_text_ieq(t, expected_tags, df_interned_text(fixture_scratch->actual_xmp.tags), "XMP Tags", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, expected_tags, df_interned_text(fixture_scratch->actual_iptc.tags), "IPTC Tags", __FILE__,
	                   __LINE__);

	// Full scan (the path used by the index) must also read the Korean values.
	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->ps);
	df_expect_text_ieq(t, description, df_interned_text(fixture_scratch->ps.description), "scan description", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, expected_tags, df_interned_text(fixture_scratch->ps.tags), "scan tags", __FILE__, __LINE__);

	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	df_tag_set_free(&tags);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_edit_video_metadata_in_place(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits first;
		df_metadata_edits second;
		df_item_metadata props;
		df_file_update_result r1;
		df_file_scan_result s1;
		df_file_update_result result;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = test_file_path(name,
	                                        dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path = df_test_temps_next_path(sys_path_extension(source),
	                                               dd_slice_of(fixture_scratch->path_buf,
	                                                           sizeof fixture_scratch->path_buf));
	(void)copy_test_file(source, path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 3;
	fixture_scratch->r1 = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->first, NULL, NULL,
	                                               false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->r1.op), "first rating saved", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->r1);

	fixture_scratch->s1 = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_expect_bool_eq(t, false, df_file_scan_result_xmp_bytes(&fixture_scratch->s1).len == 0, "packet embedded",
	                  __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->s1);

	const uint64_t size_before = file_size_of(path);

	// A rating that fits the packet is patched where the file lies, so the file is never staged
	// and swapped, which proves the whole media file was not copied.
	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 5;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->second, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->second);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op), "second rating saved", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->result.staged, "second rating edited in place", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->props);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->props.rating, "rating round trips", __FILE__, __LINE__);
	df_expect_u64_eq(t, size_before, file_size_of(path), "file not rewritten", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// ISO base media absorbs a first packet with a bounded box write, so the opening rating of an
// import must not copy the whole video.
static void should_inject_video_metadata_in_place(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_item_metadata props;
		df_file_scan_result s0;
		df_file_update_result result;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = test_file_path(name,
	                                        dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path = df_test_temps_next_path(sys_path_extension(source),
	                                               dd_slice_of(fixture_scratch->path_buf,
	                                                           sizeof fixture_scratch->path_buf));
	(void)copy_test_file(source, path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->s0 = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_expect_bool_eq(t, true, df_file_scan_result_xmp_bytes(&fixture_scratch->s0).len == 0, "starts with no packet",
	                  __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->s0);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 4;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op), "first rating saved", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->result.staged, "first rating injected in place", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->props);
	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->props.rating, "rating round trips", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Every format libfiles writes takes an edit that fits the space the file holds where it lies. The
// first edit leaves room - a padded packet, the EXIF rating fields, ID3 padding - so the second is a
// patch: the file is not staged and swapped, and keeps its size.
static void should_patch_a_metadata_edit_that_fits(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits first;
		df_metadata_edits second;
		df_item_metadata props;
		df_file_update_result first_result;
		df_file_update_result result;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = test_file_path(name,
	                                        dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path = df_test_temps_next_path(sys_path_extension(source),
	                                               dd_slice_of(fixture_scratch->path_buf,
	                                                           sizeof fixture_scratch->path_buf));
	(void)copy_test_file(source, path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 3;
	fixture_scratch->first_result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->first, NULL,
	                                                         NULL, false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->first_result.op),
	                  fixture_scratch->first_result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->first_result);

	const uint64_t size_before = file_size_of(path);

	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 5;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->second, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->second);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->result.staged, "the second rating is patched where the file lies",
	                  __FILE__, __LINE__);
	df_expect_u64_eq(t, size_before, file_size_of(path), "nothing the file holds moved", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, path,
	                                      df_detect_xmp_sidecar(path, dd_slice_of(fixture_scratch->xmp_buf,
	                                                                              sizeof fixture_scratch->xmp_buf)));
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->props);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->props.rating, "rating round trips", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An edit that does not fit - a JPEG's first packet moves the image after it - is staged and swapped
// in, so the original survives a failure.
static void should_stage_a_metadata_edit_that_does_not_fit(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_item_metadata props;
		df_file_update_result result;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	(void)copy_test_file(test_file_path(df_cs("IMG_9340.JPG"),
	                                    dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf)),
	                     path);
	const uint64_t size_before = file_size_of(path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 2;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->result.staged, "edit staged and swapped", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, file_size_of(path) != size_before, "the packet moved the image", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->props);
	df_expect_i32_eq(t, 2, (int32_t)fixture_scratch->props.rating, "rating round trips", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool copied_and_updated(dd_test* t, dd_string from, const df_metadata_edits* edits, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	(void)copy_test_file(from, path);
	df_xmp_update_result xmp_res;
	memset(&xmp_res, 0, sizeof xmp_res);
	const dd_status st = df_metadata_xmp_update(path, from, edits, df_string_empty(), df_string_empty(), false, false,
	                                            df_string_empty(), &xmp_res, NULL);
	df_expect_bool_eq(t, true, st == DD_OK && xmp_res.success, "copy updated", __FILE__, __LINE__);
	return df_test_read_file(path, out_bytes) == DD_OK;
}

// A staged edit holds the same bytes however it is staged: one pass from the source when the edit moves
// what the file holds, a copy patched where it fits. Each is held to what copying the file and updating
// the copy writes, and a file libfiles does not write is left to the caller, with nothing staged.
static void should_stage_an_edit_as_copying_and_updating_would(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t fix_buf[DF_PATH_CAP];
		df_metadata_edits first;
		uint8_t first_stage_buf[DF_PATH_CAP];
		df_metadata_edits second;
		uint8_t second_stage_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata props;
		uint8_t raw_buf[DF_PATH_CAP];
		uint8_t raw_fix_buf[DF_PATH_CAP];
		uint8_t raw_stage_buf[DF_PATH_CAP];
		df_file_scan_result scanned;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->src_buf,
	                                                                            sizeof fixture_scratch->src_buf));
	(void)copy_test_file(test_file_path(df_cs("IMG_9340.JPG"),
	                                    dd_slice_of(fixture_scratch->fix_buf, sizeof fixture_scratch->fix_buf)),
	                     source);

	// The file has no packet, so its first one moves the image after it.
	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 2;
	fixture_scratch->first.has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->first.title, sizeof fixture_scratch->first.title),
	                   df_cs("Staged in one pass"));

	df_array first_expected;
	df_array_init(&first_expected, 1);
	(void)copied_and_updated(t, source, &fixture_scratch->first, &first_expected);

	const dd_string first_stage = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(fixture_scratch->first_stage_buf,
	                                                                  sizeof fixture_scratch->first_stage_buf));
	bool handled1 = false;
	df_xmp_update_result res1;
	memset(&res1, 0, sizeof res1);
	const dd_status st1 = df_metadata_xmp_stage_update(first_stage, source, &fixture_scratch->first, df_string_empty(),
	                                                   &handled1, &res1, NULL);
	df_expect_bool_eq(t, true, st1 == DD_OK && handled1 && res1.success, "first edit staged", __FILE__, __LINE__);

	df_array first_bytes;
	df_array_init(&first_bytes, 1);
	(void)df_test_read_file(first_stage, &first_bytes);
	df_expect_bool_eq(t, true, first_bytes.count != file_size_of(source), "the first packet moves the image", __FILE__,
	                  __LINE__);
	DD_EXPECT_BYTES(t, df_array_bytes(&first_expected), df_array_bytes(&first_bytes));
	df_array_free(&first_expected);

	// The second fits the packet and the EXIF fields the first wrote.
	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 4;

	df_array second_expected;
	df_array_init(&second_expected, 1);
	(void)copied_and_updated(t, first_stage, &fixture_scratch->second, &second_expected);

	const dd_string second_stage = df_test_temps_next_path(df_cs(".jpg"),
	                                                       dd_slice_of(fixture_scratch->second_stage_buf,
	                                                                   sizeof fixture_scratch->second_stage_buf));
	bool handled2 = false;
	df_xmp_update_result res2;
	memset(&res2, 0, sizeof res2);
	const dd_status st2 = df_metadata_xmp_stage_update(second_stage, first_stage, &fixture_scratch->second,
	                                                   df_string_empty(), &handled2, &res2, NULL);
	df_metadata_edits_free(&fixture_scratch->second);
	df_expect_bool_eq(t, true, st2 == DD_OK && handled2 && res2.success, "second edit staged", __FILE__, __LINE__);

	df_array second_bytes;
	df_array_init(&second_bytes, 1);
	(void)df_test_read_file(second_stage, &second_bytes);
	df_expect_size_eq(t, first_bytes.count, second_bytes.count, "an edit that fits is a patch", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, df_array_bytes(&second_expected), df_array_bytes(&second_bytes));
	df_array_free(&second_bytes);
	df_array_free(&second_expected);
	df_array_free(&first_bytes);

	if (DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		fixture_scratch->scanned = df_ff_scan_file(&fixture_scratch->ff, second_stage, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->props);
		df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->props.rating, "the edit reads back", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Staged in one pass"), df_interned_text(fixture_scratch->props.title),
		                   "with what the first edit wrote", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->scanned);
		df_files_free(&fixture_scratch->ff);
	}

	// A raw file keeps its metadata in a sidecar.
	const dd_string raw = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->raw_buf,
	                                                                         sizeof fixture_scratch->raw_buf));
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_fix_buf,
	                                                    sizeof fixture_scratch->raw_fix_buf)),
	                     raw);
	const dd_string raw_stage = df_test_temps_next_path(df_cs(".CR2"),
	                                                    dd_slice_of(fixture_scratch->raw_stage_buf,
	                                                                sizeof fixture_scratch->raw_stage_buf));
	bool handled_raw = true;
	df_xmp_update_result res_raw;
	memset(&res_raw, 0, sizeof res_raw);
	(void)df_metadata_xmp_stage_update(raw_stage, raw, &fixture_scratch->first, df_string_empty(), &handled_raw,
	                                   &res_raw, NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, false, handled_raw, "a raw file is the caller's", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(raw_stage), "and nothing is staged for it", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A raw file's metadata lives in its sidecar, so rating one must not cost the size of the raw.
// The media file is the assertion: an untouched size, modified time and byte count prove no copy
// or swap ran, and a sidecar-only write proves replace_file never saw the raw at all.
static void should_edit_raw_sidecar_only(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		uint8_t xmp_src_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		uint8_t sc_buf[DF_PATH_CAP];
		df_item_metadata props;
		df_file_update_result result;
		df_item_metadata sidecar;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));

	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.xmp"),
	                                        dd_slice_of(fixture_scratch->xmp_src_buf,
	                                                    sizeof fixture_scratch->xmp_src_buf)),
	                     path_xmp);

	const uint64_t size_before = file_size_of(path);
	const int64_t mod_before = file_modified_of(path);
	df_array raw_before;
	df_array_init(&raw_before, 1);
	(void)df_test_read_file(path, &raw_before);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_array_free(&raw_before);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 5;
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op), "rating saved", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->result.staged, "raw not staged and swapped", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	df_expect_u64_eq(t, size_before, file_size_of(path), "raw size unchanged", __FILE__, __LINE__);
	df_expect_i64_eq(t, mod_before, file_modified_of(path), "raw modified time unchanged", __FILE__, __LINE__);

	df_array raw_after;
	df_array_init(&raw_after, 1);
	(void)df_test_read_file(path, &raw_after);
	DD_EXPECT_BYTES(t, df_array_bytes(&raw_before), df_array_bytes(&raw_after));
	df_array_free(&raw_after);
	df_array_free(&raw_before);

	fixture_scratch->sidecar = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, path_xmp, NULL);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->sidecar.rating, "sidecar rating", __FILE__, __LINE__);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, path,
	                                      df_detect_xmp_sidecar(path, dd_slice_of(fixture_scratch->sc_buf,
	                                                                              sizeof fixture_scratch->sc_buf)));
	df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->props);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->props.rating, "rating round trips", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A RAW capture date corrected through the Date tool is written to the sidecar. The embedded RAW
// timestamp is still present on rescan, but it must not outrank the sidecar's corrected Original
// date or the tool appears to do nothing.
static void should_write_raw_sidecar_original_date(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		uint8_t xmp_src_buf[DF_PATH_CAP];
		uint8_t sc_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata before;
		df_metadata_edits edits;
		df_item_metadata after;
		df_file_scan_result before_sr;
		df_file_update_result written;
		df_file_scan_result after_sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));

	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.xmp"),
	                                        dd_slice_of(fixture_scratch->xmp_src_buf,
	                                                    sizeof fixture_scratch->xmp_src_buf)),
	                     path_xmp);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string sc = df_detect_xmp_sidecar(path,
	                                           dd_slice_of(fixture_scratch->sc_buf, sizeof fixture_scratch->sc_buf));
	fixture_scratch->before_sr = df_ff_scan_file(&fixture_scratch->ff, path, sc);
	df_file_scan_result_to_props(&fixture_scratch->before_sr, &fixture_scratch->before);
	df_file_scan_result_free(&fixture_scratch->before_sr);
	df_expect_date_eq(t, make_date(2011, 9, 23, 23, 49, 16), df_date_pack_best(&fixture_scratch->before.dates),
	                  "raw starts at embedded date", __FILE__, __LINE__);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_date_original = true;
	fixture_scratch->edits.date_original = make_date(1980, 6, 1, 9, 30, 0);
	fixture_scratch->written = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                    false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->written);

	fixture_scratch->after_sr = df_ff_scan_file(&fixture_scratch->ff, path, sc);
	df_file_scan_result_to_props(&fixture_scratch->after_sr, &fixture_scratch->after);
	df_file_scan_result_free(&fixture_scratch->after_sr);
	df_files_free(&fixture_scratch->ff);

	df_expect_date_eq(t, make_date(1980, 6, 1, 9, 30, 0), df_date_pack_original(&fixture_scratch->after.dates),
	                  "sidecar original date wins", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(1980, 6, 1, 9, 30, 0), df_date_pack_best(&fixture_scratch->after.dates),
	                  "and is the item date", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void write_xmp_packet_body(dd_string path, dd_string body)
{
	char xml[4096];
	const int n = snprintf(xml, sizeof xml,
	                       "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
	                       "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                       "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	                       "<rdf:Description rdf:about=\"\" "
	                       "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
	                       "xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\">%.*s</rdf:Description>"
	                       "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>",
	                       (int)body.len, (const char*)body.p);
	if (n > 0)
	{
		(void)df_test_write_file(path, dd_view_u8_make((const uint8_t*)xml, (size_t)n));
	}
}

static void set_raw_source_xmp(dd_string path)
{
	const dd_string xml = df_cs(
		"<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
		"xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" "
		"xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
		"xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\">"
		"<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Embedded title</rdf:li></rdf:Alt></dc:title>"
		"<dc:subject><rdf:Bag><rdf:li>embedded-tag</rdf:li></rdf:Bag></dc:subject>"
		"</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>");
	df_metadata_xmp_set_test_raw_source_xmp(path, dd_string_bytes(xml));
}

static void should_seed_first_raw_sidecar_from_embedded_xmp(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result result;
		df_item_metadata sidecar;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);
	df_array raw_before;
	df_array_init(&raw_before, 1);
	(void)df_test_read_file(path, &raw_before);
	set_raw_source_xmp(path);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 4;
	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_xmp_set_test_raw_source_xmp(df_string_empty(), df_bytes_empty());
		df_metadata_edits_free(&fixture_scratch->edits);
		df_array_free(&raw_before);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_metadata_xmp_set_test_raw_source_xmp(df_string_empty(), df_bytes_empty());
	df_files_free(&fixture_scratch->ff);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);
	df_expect_bool_eq(t, true, path_exists(path_xmp), "first sidecar created", __FILE__, __LINE__);

	df_array raw_after;
	df_array_init(&raw_after, 1);
	(void)df_test_read_file(path, &raw_after);
	DD_EXPECT_BYTES(t, df_array_bytes(&raw_before), df_array_bytes(&raw_after));
	df_array_free(&raw_after);
	df_array_free(&raw_before);

	fixture_scratch->sidecar = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, path_xmp, NULL);
	df_expect_text_ieq(t, df_cs("Embedded title"), df_interned_text(fixture_scratch->sidecar.title),
	                   "embedded title seeds sidecar", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("embedded-tag"), df_interned_text(fixture_scratch->sidecar.tags),
	                   "embedded tags seed sidecar", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->sidecar.rating, "edit applied", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_use_existing_partial_raw_sidecar_as_source(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result result;
		df_item_metadata sidecar;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);
	write_xmp_packet_body(
		path_xmp,
		df_cs("<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Sidecar title</rdf:li></rdf:Alt></dc:title>"));
	set_raw_source_xmp(path);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 2;
	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_xmp_set_test_raw_source_xmp(df_string_empty(), df_bytes_empty());
		df_metadata_edits_free(&fixture_scratch->edits);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_metadata_xmp_set_test_raw_source_xmp(df_string_empty(), df_bytes_empty());
	df_files_free(&fixture_scratch->ff);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	fixture_scratch->sidecar = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, path_xmp, NULL);
	df_expect_text_ieq(t, df_cs("Sidecar title"), df_interned_text(fixture_scratch->sidecar.title),
	                   "existing sidecar title survives", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_interned_text(fixture_scratch->sidecar.tags).len == 0,
	                  "partial sidecar remains authoritative over embedded tags", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)fixture_scratch->sidecar.rating, "edit applied", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_keep_empty_raw_sidecar_subject_authoritative(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result result;
		df_item_metadata sidecar;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);
	write_xmp_packet_body(path_xmp, df_cs("<dc:subject><rdf:Bag/></dc:subject>"));
	set_raw_source_xmp(path);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 1;
	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_xmp_set_test_raw_source_xmp(df_string_empty(), df_bytes_empty());
		df_metadata_edits_free(&fixture_scratch->edits);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_metadata_xmp_set_test_raw_source_xmp(df_string_empty(), df_bytes_empty());
	df_files_free(&fixture_scratch->ff);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	fixture_scratch->sidecar = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, path_xmp, NULL);
	df_expect_bool_eq(t, true, df_interned_text(fixture_scratch->sidecar.tags).len == 0,
	                  "explicit empty sidecar subject stays authoritative", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)fixture_scratch->sidecar.rating, "edit applied", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_force_rescan_after_failed_live_metadata_write(dd_test* t)
{
	struct
	{
		df_file_update_result untouched_failure;
		df_file_update_result changed_failure;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_file_update_result_init(&fixture_scratch->untouched_failure);
	fixture_scratch->untouched_failure.op.code = DF_FILE_OP_FAILED;
	df_expect_bool_eq(t, false, df_failed_write_needs_forced_rescan(&fixture_scratch->untouched_failure),
	                  "ordinary failures keep existing failure reporting without a forced scan", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->untouched_failure);

	df_file_update_result_init(&fixture_scratch->changed_failure);
	fixture_scratch->changed_failure.op.code = DF_FILE_OP_FAILED;
	fixture_scratch->changed_failure.live_file_maybe_changed = true;
	df_expect_bool_eq(t, true, df_failed_write_needs_forced_rescan(&fixture_scratch->changed_failure),
	                  "live-mutating failures are still failures and force a rescan", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_op_result_success(&fixture_scratch->changed_failure.op),
	                  "the failed result stays visible", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->changed_failure);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_revalidate_folder_after_failed_live_date_write(dd_test* t)
{
	struct
	{
		df_file_update_result changed_failure;
		uint8_t folder_buf[DF_PATH_CAP];
		char first_error[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_file_update_result_init(&fixture_scratch->changed_failure);
	fixture_scratch->changed_failure.op.code = DF_FILE_OP_FAILED;
	fixture_scratch->changed_failure.live_file_maybe_changed = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->changed_failure.op.error_message,
	                               sizeof fixture_scratch->changed_failure.op.error_message),
	                   df_cs("distinctive live write failure"));

	const dd_string folder = df_test_temps_next_folder(df_cs("revalidate"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	fixture_scratch->first_error[0] = '\0';
	df_array written;
	df_array_init(&written, sizeof(dd_string));
	const df_item_status status = df_apply_batch_update_result(&written, folder,
	                                                           dd_slice_of((uint8_t*)fixture_scratch->first_error,
	                                                                       sizeof fixture_scratch->first_error),
	                                                           &fixture_scratch->changed_failure);
	df_expect_bool_eq(t, true, status == DF_ITEM_FAIL, "date batches mark the item failed", __FILE__, __LINE__);
	bool contains_folder = false;
	for (size_t i = 0; i < written.count; ++i)
	{
		if (dd_string_eq(*(const dd_string*)df_array_at(&written, i), folder))
		{
			contains_folder = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, contains_folder, "date batches revalidate a failed live-mutating write", __FILE__,
	                  __LINE__);
	df_expect_text_ieq(t, df_cs("distinctive live write failure"), df_cs(fixture_scratch->first_error),
	                   "date batches keep the failed write error", __FILE__, __LINE__);
	df_array_free(&written);
	df_file_update_result_free(&fixture_scratch->changed_failure);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_mark_retry_failure_after_live_metadata_mutation(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits first;
		df_metadata_edits second;
		df_file_update_result r1;
		df_file_update_result result;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = test_file_path(df_cs("gizmo.mp4"),
	                                        dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	(void)copy_test_file(source, path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->first);
	fixture_scratch->first.has_rating = true;
	fixture_scratch->first.rating = 3;
	fixture_scratch->r1 = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->first, NULL, NULL,
	                                               false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->first);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->r1.op), "packet embedded", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->r1);

	df_metadata_edits_init(&fixture_scratch->second);
	fixture_scratch->second.has_rating = true;
	fixture_scratch->second.rating = 4;
	const int32_t actions[2] = {1, 2};
	df_metadata_xmp_set_test_update_failure_sequence((dd_view_i32){actions, 2});
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->second, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_xmp_set_test_update_failure_sequence((dd_view_i32){NULL, 0});
	df_metadata_edits_free(&fixture_scratch->second);

	df_expect_bool_eq(t, false, df_file_op_result_success(&fixture_scratch->result.op), "retry failure is reported",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->result.live_file_maybe_changed,
	                  "retry mutation is carried for recovery scan", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The source is made unreadable with a Windows share-mode lock; POSIX has no mandatory lock to
// hold it with, so the test skips on non-Windows.
static void should_refuse_first_raw_sidecar_when_raw_source_is_unreadable(dd_test* t)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows mandatory file share-mode locking");
		return;
	}
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t stage_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string staged_path = df_test_temps_next_path(df_cs(".xmp"),
	                                                      dd_slice_of(fixture_scratch->stage_buf,
	                                                                  sizeof fixture_scratch->stage_buf));
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 5;

	sys_file lock;
	memset(&lock, 0, sizeof lock);
	const dd_status open_st = sys_file_open(path,
	                                        (sys_open_mode){SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0,
	                                                        false},
	                                        &lock, NULL);
	df_expect_bool_eq(t, true, open_st == DD_OK, "raw locked", __FILE__, __LINE__);

	df_xmp_update_result xmp_res;
	memset(&xmp_res, 0, sizeof xmp_res);
	const dd_status upd_st = df_metadata_xmp_update(path, path, &fixture_scratch->edits, df_string_empty(), staged_path,
	                                                false, false, df_string_empty(), &xmp_res, NULL);
	sys_file_close(&lock);
	df_metadata_edits_free(&fixture_scratch->edits);

	df_expect_bool_eq(t, true, upd_st != DD_OK || !xmp_res.success,
	                  "unreadable raw source is refused, not shadowed by a default sidecar", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(staged_path), "no default sidecar is staged", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A sidecar that exists but cannot be read is unknown, not empty. Applying the edits to a default
// packet and swapping it over the file would replace every property the sidecar already holds, so
// the write has to fail instead. Asserted against the staged packet rather than the swap, because a
// swap over a locked file fails on its own account and would pass either way.
static void should_refuse_to_write_an_unreadable_sidecar(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t stage_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		uint8_t xmp_src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata staged;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));
	const dd_string staged_path = df_test_temps_next_path(df_cs(".xmp"),
	                                                      dd_slice_of(fixture_scratch->stage_buf,
	                                                                  sizeof fixture_scratch->stage_buf));

	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     path);
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.xmp"),
	                                        dd_slice_of(fixture_scratch->xmp_src_buf,
	                                                    sizeof fixture_scratch->xmp_src_buf)),
	                     path_xmp);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 5;

	if (is_windows_platform())
	{
		sys_file lock;
		memset(&lock, 0, sizeof lock);
		const dd_status open_st = sys_file_open(path_xmp,
		                                        (sys_open_mode){SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING,
		                                                        0, 0, false},
		                                        &lock, NULL);
		df_expect_bool_eq(t, true, open_st == DD_OK, "sidecar locked", __FILE__, __LINE__);

		df_xmp_update_result xmp_res;
		memset(&xmp_res, 0, sizeof xmp_res);
		const dd_status upd_st = df_metadata_xmp_update(path, path, &fixture_scratch->edits, df_string_empty(),
		                                                staged_path, false, false, df_string_empty(), &xmp_res, NULL);
		sys_file_close(&lock);

		df_expect_bool_eq(t, true, upd_st != DD_OK || !xmp_res.success,
		                  "an unreadable sidecar is refused, not rebuilt from the edits alone", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, path_exists(staged_path), "and nothing is staged to swap over it", __FILE__,
		                  __LINE__);
	}

	df_xmp_update_result result;
	memset(&result, 0, sizeof result);
	const dd_status st = df_metadata_xmp_update(path, path, &fixture_scratch->edits, df_string_empty(), staged_path,
	                                            false, false, df_string_empty(), &result, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, st == DD_OK && result.success, "staged once the sidecar can be read", __FILE__,
	                  __LINE__);

	fixture_scratch->staged = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->staged, staged_path, NULL);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->staged.rating, "the edit is applied", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_interned_text(fixture_scratch->staged.title).len == 0,
	                  "the properties already in the sidecar survive", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_save_as_with_distinct_xmp_sidecar(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t src_xmp_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t dst_xmp_buf[DF_PATH_CAP];
		uint8_t raw_src_buf[DF_PATH_CAP];
		uint8_t xmp_src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result result;
		df_item_metadata destination_xmp;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source_path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(fixture_scratch->src_buf,
	                                                                                 sizeof fixture_scratch->src_buf));
	const dd_string source_xmp_path = path_with_extension(source_path, df_cs(".xmp"),
	                                                      dd_slice_of(fixture_scratch->src_xmp_buf,
	                                                                  sizeof fixture_scratch->src_xmp_buf));
	const dd_string destination_path = df_test_temps_next_path(df_cs(".CR2"),
	                                                           dd_slice_of(fixture_scratch->dst_buf,
	                                                                       sizeof fixture_scratch->dst_buf));
	const dd_string destination_xmp_path = path_with_extension(destination_path, df_cs(".xmp"),
	                                                           dd_slice_of(fixture_scratch->dst_xmp_buf,
	                                                                       sizeof fixture_scratch->dst_xmp_buf));

	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.CR2"),
	                                        dd_slice_of(fixture_scratch->raw_src_buf,
	                                                    sizeof fixture_scratch->raw_src_buf)),
	                     source_path);
	(void)copy_test_file(test_sub_file_path(df_cs("raw"), df_cs("Screws.xmp"),
	                                        dd_slice_of(fixture_scratch->xmp_src_buf,
	                                                    sizeof fixture_scratch->xmp_src_buf)),
	                     source_xmp_path);

	df_array source_xmp_before;
	df_array_init(&source_xmp_before, 1);
	(void)df_test_read_file(source_xmp_path, &source_xmp_before);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.title, sizeof fixture_scratch->edits.title),
	                   df_cs("Saved as copy"));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		df_array_free(&source_xmp_before);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->result = df_files_update(&fixture_scratch->ff, source_path, destination_path,
	                                          &fixture_scratch->edits, NULL, NULL, false,
	                                          sys_path_file_name(source_xmp_path), df_string_empty(), NULL, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_files_free(&fixture_scratch->ff);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op), "save as succeeds", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	df_array source_xmp_after;
	df_array_init(&source_xmp_after, 1);
	(void)df_test_read_file(source_xmp_path, &source_xmp_after);
	DD_EXPECT_BYTES(t, df_array_bytes(&source_xmp_before), df_array_bytes(&source_xmp_after));
	df_array_free(&source_xmp_after);
	df_array_free(&source_xmp_before);

	df_expect_bool_eq(t, true, path_exists(destination_xmp_path), "destination sidecar created", __FILE__, __LINE__);
	fixture_scratch->destination_xmp = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->destination_xmp, destination_xmp_path, NULL);
	df_expect_text_ieq(t, df_cs("Saved as copy"), df_interned_text(fixture_scratch->destination_xmp.title),
	                   "destination sidecar metadata", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The rating in the packet a file keeps in itself, read where libfiles writes it.
DF_TEST_NOINLINE static int32_t own_packet_rating(dd_test* t, dd_string path)
{
	df_array file;
	df_array_init(&file, 1);
	if (df_test_read_file(path, &file) != DD_OK)
	{
		df_array_free(&file);
		return 0;
	}
	const lf_packet_result* packet = NULL;
	int32_t rating = 0;
	if (packet_of_bytes(t, df_array_bytes(&file), &packet))
	{
		const dd_view_u8 pkt_bytes = dd_block_bytes(&packet->block, packet->packet);
		dd_arena scratch;
		dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
		dd_pack pack;
		memset(&pack, 0, sizeof pack);
		pack.alloc = t->alloc;
		const lf_properties_result* props = NULL;
		if (lf_properties_from_xmp_bytes(pkt_bytes, &scratch, &pack, &props, NULL) == DD_OK && props != NULL)
		{
			df_item_metadata md = df_item_metadata_empty();
			df_apply_properties(&md, &props->block, &props->values);
			rating = (int32_t)md.rating;
			dd_block_free(&props->block, t->alloc);
		}
		dd_arena_free(&scratch);
		dd_block_free(&packet->block, t->alloc);
	}
	df_array_free(&file);
	return rating;
}

// A DNG holds a packet of its own, but one with a sidecar beside it - darktable writes one for every
// image, under either name, and Camera Raw keeps a DNG's settings in one that is there - is read from the
// sidecar, so an edit is written there too. Written into the DNG it was read straight back from the
// sidecar and looked lost. The DNG is a TIFF here: Diffractor knows a DNG by its name, and libfiles
// writes one by what it holds, which for a DNG is a TIFF.
static void should_write_a_dng_sidecar_when_it_has_one(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t tif_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t conv_buf[DF_PATH_CAP];
		uint8_t jpg_buf[DF_PATH_CAP];
		uint8_t dt_name_buf[DF_NAME_CAP];
		df_metadata_edits edits;
		df_files ff;
		uint8_t alt_buf[DF_PATH_CAP];
		df_file_update_result result;
		df_item_metadata sidecar;
		df_xmp_update_result conv_res;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const bool darktable_name = pass == 1;
		const dd_string path = df_test_temps_next_path(df_cs(".dng"), dd_slice_of(fixture_scratch->path_buf,
		                                                                          sizeof fixture_scratch->path_buf));
		(void)copy_test_file(test_file_path(df_cs("Small.tif"),
		                                    dd_slice_of(fixture_scratch->tif_buf, sizeof fixture_scratch->tif_buf)),
		                     path);

		dd_string path_xmp;
		if (darktable_name)
		{
			const dd_string leaf = sys_path_file_name(path);
			txt_str_out s = txt_str_out_make(
				dd_slice_of(fixture_scratch->dt_name_buf, sizeof fixture_scratch->dt_name_buf));
			txt_str_out_add(&s, leaf);
			txt_str_out_add(&s, df_cs(".xmp"));
			path_xmp = path_combine_file(sys_path_folder(path), txt_str_out_text(&s),
			                             dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf));
		}
		else
		{
			path_xmp = path_with_extension(path, df_cs(".xmp"),
			                               dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf));
		}
		write_xmp_packet_body(
			path_xmp,
			df_cs("<xmp:Rating>1</xmp:Rating>"
		          "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Sidecar title</rdf:li></rdf:Alt></dc:title>"));

		df_array dng_before;
		df_array_init(&dng_before, 1);
		(void)df_test_read_file(path, &dng_before);
		const int64_t modified_before = file_modified_of(path);

		df_metadata_edits_init(&fixture_scratch->edits);
		fixture_scratch->edits.has_rating = true;
		fixture_scratch->edits.rating = 4;
		if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
		{
			df_metadata_edits_free(&fixture_scratch->edits);
			df_array_free(&dng_before);
			dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
			return;
		}
		update_in_place_into(&fixture_scratch->result, &fixture_scratch->ff, path, &fixture_scratch->edits,
		                     sys_path_file_name(path_xmp), NULL);
		df_metadata_edits_free(&fixture_scratch->edits);
		df_files_free(&fixture_scratch->ff);

		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
		                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
		df_expect_bool_eq(t, false, fixture_scratch->result.staged, "the DNG is not staged and swapped", __FILE__,
		                  __LINE__);
		df_file_update_result_free(&fixture_scratch->result);

		df_array dng_after;
		df_array_init(&dng_after, 1);
		(void)df_test_read_file(path, &dng_after);
		DD_EXPECT_BYTES(t, df_array_bytes(&dng_before), df_array_bytes(&dng_after));
		df_array_free(&dng_after);
		df_array_free(&dng_before);
		df_expect_i64_eq(t, modified_before, file_modified_of(path), "and keeps its time", __FILE__, __LINE__);

		fixture_scratch->sidecar = df_item_metadata_empty();
		(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, path_xmp, NULL);
		df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->sidecar.rating, "the rating is in the sidecar", __FILE__,
		                 __LINE__);
		df_expect_text_ieq(t, df_cs("Sidecar title"), df_interned_text(fixture_scratch->sidecar.title),
		                   "beside what the sidecar held", __FILE__, __LINE__);
		if (darktable_name)
		{
			df_expect_bool_eq(t, false,
			                  path_exists(path_with_extension(path, df_cs(".xmp"),
			                                                  dd_slice_of(fixture_scratch->alt_buf,
			                                                              sizeof fixture_scratch->alt_buf))),
			                  "no second sidecar is made", __FILE__, __LINE__);
		}

		// Converted, the DNG gives what it shows: its sidecar's.
		const dd_string converted = df_test_temps_next_path(df_cs(".jpg"),
		                                                    dd_slice_of(fixture_scratch->conv_buf,
		                                                                sizeof fixture_scratch->conv_buf));
		(void)copy_test_file(test_file_path(df_cs("Test.jpg"),
		                                    dd_slice_of(fixture_scratch->jpg_buf, sizeof fixture_scratch->jpg_buf)),
		                     converted);
		df_xmp_update_result* conv_res = &fixture_scratch->conv_res;
		memset(conv_res, 0, sizeof *conv_res);
		const dd_status conv_st = df_metadata_xmp_update(converted, path, NULL, sys_path_file_name(path_xmp),
		                                                 df_string_empty(), false, false, df_string_empty(), conv_res,
		                                                 NULL);
		df_expect_bool_eq(t, true, conv_st == DD_OK && conv_res->success, "a conversion is written", __FILE__,
		                  __LINE__);
		df_expect_i32_eq(t, 4, own_packet_rating(t, converted), "and carries the sidecar's rating", __FILE__, __LINE__);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A DNG with no sidecar keeps its metadata in itself, as Lightroom always writes one, and none is made.
static void should_write_a_dng_itself_without_a_sidecar(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t tif_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result result;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".dng"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	(void)copy_test_file(test_file_path(df_cs("Small.tif"),
	                                    dd_slice_of(fixture_scratch->tif_buf, sizeof fixture_scratch->tif_buf)),
	                     path);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 3;
	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_files_free(&fixture_scratch->ff);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);
	df_expect_bool_eq(t, false,
	                  path_exists(
						  path_with_extension(path, df_cs(".xmp"),
	                                          dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf))),
	                  "no sidecar is made", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, own_packet_rating(t, path), "the rating is in the DNG", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A backup stages the DNG rather than writing the sidecar alone, and the stage's metadata still goes to
// the sidecar: the DNG put back is the one that was there.
static void should_write_a_dng_sidecar_when_backing_up(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t tif_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result result;
		df_item_metadata sidecar;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".dng"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string path_xmp = path_with_extension(path, df_cs(".xmp"),
	                                               dd_slice_of(fixture_scratch->xmp_buf,
	                                                           sizeof fixture_scratch->xmp_buf));
	(void)copy_test_file(test_file_path(df_cs("Small.tif"),
	                                    dd_slice_of(fixture_scratch->tif_buf, sizeof fixture_scratch->tif_buf)),
	                     path);
	write_xmp_packet_body(path_xmp, df_cs("<xmp:Rating>1</xmp:Rating>"));

	df_array dng_before;
	df_array_init(&dng_before, 1);
	(void)df_test_read_file(path, &dng_before);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 5;
	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		df_array_free(&dng_before);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->result = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                   true, sys_path_file_name(path_xmp), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_files_free(&fixture_scratch->ff);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->result.op),
	                  fixture_scratch->result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->result);

	df_array dng_after;
	df_array_init(&dng_after, 1);
	(void)df_test_read_file(path, &dng_after);
	DD_EXPECT_BYTES(t, df_array_bytes(&dng_before), df_array_bytes(&dng_after));
	df_array_free(&dng_after);
	df_array_free(&dng_before);

	fixture_scratch->sidecar = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, path_xmp, NULL);
	df_expect_i32_eq(t, 5, (int32_t)fixture_scratch->sidecar.rating, "the rating is in the sidecar", __FILE__,
	                 __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Where a DNG's metadata lives is decided once, before a sidecar-only edit. Asked again while another
// application removed the sidecar - darktable, or a sync client, between two file system queries - the
// update wrote the edit straight into the live DNG, unstaged, then reported a failure. Told the
// decision, it writes the stage the caller swaps in, from the DNG's own packet, and the DNG keeps every
// byte.
static void should_keep_a_dng_unchanged_when_its_sidecar_vanishes(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t tif_buf[DF_PATH_CAP];
		uint8_t staged_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_item_metadata sidecar;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".dng"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	(void)copy_test_file(test_file_path(df_cs("Small.tif"),
	                                    dd_slice_of(fixture_scratch->tif_buf, sizeof fixture_scratch->tif_buf)),
	                     path);
	df_array dng_before;
	df_array_init(&dng_before, 1);
	(void)df_test_read_file(path, &dng_before);
	const dd_string staged = df_test_temps_next_path(df_cs(".xmp"), dd_slice_of(fixture_scratch->staged_buf,
	                                                                            sizeof fixture_scratch->staged_buf));

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 2;
	df_xmp_update_result result;
	memset(&result, 0, sizeof result);
	const dd_status st = df_metadata_xmp_update(path, path, &fixture_scratch->edits, df_string_empty(), staged, true,
	                                            true, df_string_empty(), &result, NULL);
	df_metadata_edits_free(&fixture_scratch->edits);

	df_expect_bool_eq(t, true, st == DD_OK && result.success, "the edit is written", __FILE__, __LINE__);
	df_array dng_after;
	df_array_init(&dng_after, 1);
	(void)df_test_read_file(path, &dng_after);
	DD_EXPECT_BYTES(t, df_array_bytes(&dng_before), df_array_bytes(&dng_after));
	df_array_free(&dng_after);
	df_array_free(&dng_before);
	df_expect_text_ieq(t, staged, df_cs(result.xmp_path), "to the staged sidecar", __FILE__, __LINE__);

	fixture_scratch->sidecar = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&fixture_scratch->sidecar, staged, NULL);
	df_expect_i32_eq(t, 2, (int32_t)fixture_scratch->sidecar.rating, "the rating is in the sidecar", __FILE__,
	                 __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_preserve_orientation(dd_test* t)
{
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("exif-rotated.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                               DF_DECODE_INTENT_DISPLAY);
	const dd_orientation loaded_orientation = loaded.i != NULL ? loaded.i->orientation : DD_ORIENTATION_NONE;

	const df_encoded_image* const encoded_jpg = df_files_surface_to_image(&ff, surface, NULL, NULL,
	                                                                      DF_IMAGE_FORMAT_JPEG, NULL);
	df_expect_orientation_eq(t, loaded_orientation,
	                         encoded_jpg != NULL ? encoded_jpg->orientation : DD_ORIENTATION_NONE,
	                         "orientation for created jpg", __FILE__, __LINE__);

	const df_encoded_image* const encoded_png = df_files_surface_to_image(&ff, surface, NULL, NULL, DF_IMAGE_FORMAT_PNG,
	                                                                      NULL);
	df_expect_orientation_eq(t, loaded_orientation,
	                         encoded_png != NULL ? encoded_png->orientation : DD_ORIENTATION_NONE,
	                         "orientation for created png", __FILE__, __LINE__);

	const df_encoded_image* const encoded_webp = df_files_surface_to_image(&ff, surface, NULL, NULL,
	                                                                       DF_IMAGE_FORMAT_WEBP, NULL);
	df_expect_orientation_eq(t, loaded_orientation,
	                         encoded_webp != NULL ? encoded_webp->orientation : DD_ORIENTATION_NONE,
	                         "orientation for created webp", __FILE__, __LINE__);

	const df_encoded_image* const loaded_jpg = df_load_image_file(df_encoded_image_data(encoded_jpg));
	df_expect_orientation_eq(t, loaded_orientation, loaded_jpg != NULL ? loaded_jpg->orientation : DD_ORIENTATION_NONE,
	                         "orientation for re-loaded jpg", __FILE__, __LINE__);
	df_encoded_image_release(loaded_jpg);

	const df_encoded_image* const loaded_png = df_load_image_file(df_encoded_image_data(encoded_png));
	df_expect_orientation_eq(t, loaded_orientation, loaded_png != NULL ? loaded_png->orientation : DD_ORIENTATION_NONE,
	                         "orientation for re-loaded png", __FILE__, __LINE__);
	df_encoded_image_release(loaded_png);

	const df_encoded_image* const loaded_webp = df_load_image_file(df_encoded_image_data(encoded_webp));
	df_expect_orientation_eq(t, loaded_orientation,
	                         loaded_webp != NULL ? loaded_webp->orientation : DD_ORIENTATION_NONE,
	                         "orientation for re-loaded webp", __FILE__, __LINE__);
	df_encoded_image_release(loaded_webp);

	df_encoded_image_release(encoded_webp);
	df_encoded_image_release(encoded_png);
	df_encoded_image_release(encoded_jpg);
	df_image_release(surface);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

// A small (single APP2 segment) ICC profile must round-trip unchanged through a
// JPEG encode followed by a metadata scan.
static void should_roundtrip_small_icc(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	df_file_load_result loaded = df_files_load(&ff,
	                                           test_file_path(df_cs("Test.jpg"),
	                                                          dd_slice_of(load_buf, sizeof load_buf)),
	                                           false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                               DF_DECODE_INTENT_DISPLAY);

	df_array icc;
	df_array_init(&icc, 1);
	const size_t icc_len = 3u * 1024u;
	(void)df_array_reserve(&icc, icc_len);
	icc.count = icc_len;
	for (size_t i = 0; i < icc.count; ++i)
	{
		icc.p[i] = (uint8_t)((i * 17u + 3u) & 0xffu);
	}
	lf_embedded_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = df_array_bytes(&icc);

	const df_encoded_image* const encoded = df_files_surface_to_image(&ff, surface, &metadata, NULL,
	                                                                  DF_IMAGE_FORMAT_JPEG, NULL);

	const dd_view_u8 enc_bytes = df_encoded_image_data(encoded);
	dd_view_file mf = {.bytes = enc_bytes};
	const dd_file_reader reader = dd_view_file_reader(&mf);
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, &ff);

	const dd_view_u8 got_icc = df_file_scan_result_icc_bytes(&scanned);
	df_expect_size_eq(t, icc.count, got_icc.len, "small icc size round-trips", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, df_array_bytes(&icc), got_icc);

	df_file_scan_result_free(&scanned);
	df_encoded_image_release(encoded);
	df_array_free(&icc);
	df_image_release(surface);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

// Regression: a large ICC profile exceeds the 65533-byte JPEG marker limit, so
// it must be split across multiple APP2 segments on write and reassembled in
// sequence order on read without any loss or reordering.
static void should_roundtrip_large_icc(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	df_file_load_result loaded = df_files_load(&ff,
	                                           test_file_path(df_cs("Test.jpg"),
	                                                          dd_slice_of(load_buf, sizeof load_buf)),
	                                           false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                               DF_DECODE_INTENT_DISPLAY);

	// 200 KB => 4 APP2 segments (each holds ~65519 profile bytes).
	df_array icc;
	df_array_init(&icc, 1);
	const size_t icc_len = 200u * 1024u;
	(void)df_array_reserve(&icc, icc_len);
	icc.count = icc_len;
	for (size_t i = 0; i < icc.count; ++i)
	{
		icc.p[i] = (uint8_t)((i * 31u + 7u) & 0xffu);
	}
	lf_embedded_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = df_array_bytes(&icc);

	const df_encoded_image* const encoded = df_files_surface_to_image(&ff, surface, &metadata, NULL,
	                                                                  DF_IMAGE_FORMAT_JPEG, NULL);

	const dd_view_u8 enc_bytes = df_encoded_image_data(encoded);
	dd_view_file mf = {.bytes = enc_bytes};
	const dd_file_reader reader = dd_view_file_reader(&mf);
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, &ff);

	const dd_view_u8 got_icc = df_file_scan_result_icc_bytes(&scanned);
	df_expect_size_eq(t, icc.count, got_icc.len, "large icc size round-trips", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, df_array_bytes(&icc), got_icc);

	df_file_scan_result_free(&scanned);
	df_encoded_image_release(encoded);
	df_array_free(&icc);
	df_image_release(surface);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

// An XMP packet carrying a long description, padded so its total size is exact and the JPEG
// marker boundary can be hit rather than approached.
static void make_padded_xmp_packet(size_t total_size, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	const dd_string prefix = df_cs(
		"<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
		"xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description "
		"xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">");
	const dd_string suffix = df_cs(
		"</rdf:li></rdf:Alt></dc:description></rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>");

	(void)df_array_reserve(out_bytes, total_size);
	(void)df_array_append(out_bytes, dd_string_bytes(prefix));
	const size_t pad_len = total_size - prefix.len - suffix.len;
	for (size_t i = 0; i < pad_len; ++i)
	{
		uint8_t* const p = (uint8_t*)df_array_push(out_bytes);
		if (p != NULL)
		{
			*p = 'D';
		}
	}
	(void)df_array_append(out_bytes, dd_string_bytes(suffix));
}

// The largest XMP that still fits one APP1 segment must round-trip, so rejecting oversized blocks
// cannot cost a description that was always writable.
static void should_roundtrip_largest_xmp(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	df_file_load_result loaded = df_files_load(&ff,
	                                           test_file_path(df_cs("Test.jpg"),
	                                                          dd_slice_of(load_buf, sizeof load_buf)),
	                                           false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                               DF_DECODE_INTENT_DISPLAY);

	df_array packet;
	df_array_init(&packet, 1);
	make_padded_xmp_packet(65533u - sizeof DF_XMP_SIGNATURE, &packet);
	lf_embedded_metadata metadata;
	memset(&metadata, 0, sizeof metadata);
	metadata.xmp = df_array_bytes(&packet);

	const df_encoded_image* const encoded = df_files_surface_to_image(&ff, surface, &metadata, NULL,
	                                                                  DF_IMAGE_FORMAT_JPEG, NULL);

	const dd_view_u8 enc_bytes = df_encoded_image_data(encoded);
	dd_view_file mf = {.bytes = enc_bytes};
	const dd_file_reader reader = dd_view_file_reader(&mf);
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, &ff);

	const dd_view_u8 got_xmp = df_file_scan_result_xmp_bytes(&scanned);
	df_expect_size_eq(t, packet.count, got_xmp.len, "largest xmp size round-trips", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, df_array_bytes(&packet), got_xmp);

	df_file_scan_result_free(&scanned);
	df_encoded_image_release(encoded);
	df_array_free(&packet);
	df_image_release(surface);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

// Regression: a description that pushes XMP past the 65533-byte marker limit used to be dropped,
// writing an image stripped of its tags with nothing said about it. It must be reported instead,
// and the encoder must stay usable for the next file in the run.
static void should_report_oversized_xmp(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	df_file_load_result loaded = df_files_load(&ff,
	                                           test_file_path(df_cs("Test.jpg"),
	                                                          dd_slice_of(load_buf, sizeof load_buf)),
	                                           false, DF_DECODE_INTENT_DISPLAY);
	const df_image* const surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                               DF_DECODE_INTENT_DISPLAY);

	df_array oversized_packet;
	df_array_init(&oversized_packet, 1);
	make_padded_xmp_packet(65534u - sizeof DF_XMP_SIGNATURE, &oversized_packet);
	lf_embedded_metadata oversized;
	memset(&oversized, 0, sizeof oversized);
	oversized.xmp = df_array_bytes(&oversized_packet);

	const df_encoded_image* const refused = df_files_surface_to_image(&ff, surface, &oversized, NULL,
	                                                                  DF_IMAGE_FORMAT_JPEG, NULL);
	df_expect_bool_eq(t, true, refused == NULL, "oversized xmp is reported rather than dropped", __FILE__, __LINE__);
	df_encoded_image_release(refused);
	df_array_free(&oversized_packet);

	df_array writable_packet;
	df_array_init(&writable_packet, 1);
	make_padded_xmp_packet(1024u, &writable_packet);
	lf_embedded_metadata writable;
	memset(&writable, 0, sizeof writable);
	writable.xmp = df_array_bytes(&writable_packet);

	const df_encoded_image* const encoded = df_files_surface_to_image(&ff, surface, &writable, NULL,
	                                                                  DF_IMAGE_FORMAT_JPEG, NULL);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(encoded), "encoder still usable after a rejected file",
	                  __FILE__, __LINE__);

	const dd_view_u8 enc_bytes = df_encoded_image_data(encoded);
	dd_view_file mf = {.bytes = enc_bytes};
	const dd_file_reader reader = dd_view_file_reader(&mf);
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, &ff);
	DD_EXPECT_BYTES(t, df_array_bytes(&writable_packet), df_file_scan_result_xmp_bytes(&scanned));

	df_file_scan_result_free(&scanned);
	df_encoded_image_release(encoded);
	df_array_free(&writable_packet);
	df_image_release(surface);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

// Edit's lossless audio and video edits go through the staged write. FFmpeg's muxer writes back only the tags
// its demuxer read, so the copy is given the source's packet and the rating and tags the item shows, which the
// format keeps besides it - an MP4's Xtra box, an MP3's ID3 frames - and the saved file still says what it did.
// A backup keeps the original bytes, and a cancelled save leaves the file as it was.
static void should_keep_metadata_through_a_lossless_edit(dd_test* t, dd_string name, const df_av_edits* edits)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits tagged;
		df_item_metadata before;
		df_metadata_edits carried;
		df_item_metadata after;
		uint8_t orig_buf[DF_PATH_CAP];
		df_file_update_result tag_res;
		df_file_scan_result before_sr;
		df_file_update_result refused;
		df_rescan_spec spec;
		df_file_update_result saved;
		df_file_scan_result after_sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string source = test_file_path(name,
	                                        dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string path = df_test_temps_next_path(sys_path_extension(source),
	                                               dd_slice_of(fixture_scratch->path_buf,
	                                                           sizeof fixture_scratch->path_buf));
	(void)copy_test_file(source, path);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->tagged);
	fixture_scratch->tagged.has_rating = true;
	fixture_scratch->tagged.rating = 4;
	(void)df_tag_set_parse(&fixture_scratch->tagged.add_tags, df_cs("trimmed holiday"));
	fixture_scratch->tag_res = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->tagged, NULL,
	                                                    NULL, false, df_string_empty(), NULL);
	df_metadata_edits_free(&fixture_scratch->tagged);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->tag_res.op), "file is rated", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->tag_res);

	fixture_scratch->before_sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->before_sr, &fixture_scratch->before);
	df_file_scan_result_free(&fixture_scratch->before_sr);

	df_array bytes_before;
	df_array_init(&bytes_before, 1);
	(void)df_test_read_file(path, &bytes_before);

	// As Edit carries them, from what the item shows.
	df_metadata_edits_init(&fixture_scratch->carried);
	fixture_scratch->carried.has_rating = true;
	fixture_scratch->carried.rating = (int32_t)fixture_scratch->before.rating;
	(void)df_tag_set_parse(&fixture_scratch->carried.add_tags, df_interned_text(fixture_scratch->before.tags));

	df_cancel cancel;
	memset(&cancel, 0, sizeof cancel);
	const uint32_t gen = df_cancel_begin(&cancel);
	(void)df_cancel_begin(&cancel); // now cancelled relative to gen
	fixture_scratch->refused = df_files_update_av(&fixture_scratch->ff, path, path, edits, &fixture_scratch->carried,
	                                              true, df_string_empty(), df_string_empty(), NULL,
	                                              &(df_file_update_publish){.cancel = &cancel, .cancel_gen = gen});
	df_expect_bool_eq(t, true, fixture_scratch->refused.op.code == DF_FILE_OP_CANCELLED, "a cancelled save says so",
	                  __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->refused);

	df_array bytes_after_cancel;
	df_array_init(&bytes_after_cancel, 1);
	(void)df_test_read_file(path, &bytes_after_cancel);
	DD_EXPECT_BYTES(t, df_array_bytes(&bytes_before), df_array_bytes(&bytes_after_cancel));
	df_array_free(&bytes_after_cancel);

	fixture_scratch->spec = df_ff_inspect_rescan(path);
	fixture_scratch->saved = df_files_update_av(&fixture_scratch->ff, path, path, edits, &fixture_scratch->carried,
	                                            true, df_string_empty(), df_string_empty(), &fixture_scratch->spec,
	                                            NULL);
	df_metadata_edits_free(&fixture_scratch->carried);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->saved.op),
	                  fixture_scratch->saved.op.error_message, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->saved.staged, "staged and swapped in", __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->saved);

	fixture_scratch->after_sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after_sr, &fixture_scratch->after);
	df_file_scan_result_free(&fixture_scratch->after_sr);
	df_files_free(&fixture_scratch->ff);

	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->after.rating, "the rating survives", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(fixture_scratch->before.tags), df_interned_text(fixture_scratch->after.tags),
	                   "the tags survive", __FILE__, __LINE__);
	if (edits->remove_audio)
	{
		df_expect_bool_eq(t, true, df_interned_text(df_item_details_of(&fixture_scratch->after)->audio_codec).len == 0,
		                  "no sound", __FILE__, __LINE__);
	}

	const dd_string ext = sys_path_extension(path);
	uint8_t orig_ext_buf[128];
	txt_str_out oe = txt_str_out_make(dd_slice_of(orig_ext_buf, sizeof orig_ext_buf));
	txt_str_out_add(&oe, df_cs(".original"));
	txt_str_out_add(&oe, ext);
	const dd_string original_path = path_with_extension(path, txt_str_out_text(&oe),
	                                                    dd_slice_of(fixture_scratch->orig_buf,
	                                                                sizeof fixture_scratch->orig_buf));

	df_array orig_bytes;
	df_array_init(&orig_bytes, 1);
	(void)df_test_read_file(original_path, &orig_bytes);
	DD_EXPECT_BYTES(t, df_array_bytes(&bytes_before), df_array_bytes(&orig_bytes));
	df_array_free(&orig_bytes);
	df_array_free(&bytes_before);
	(void)sys_path_delete(original_path, NULL);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Windows Shell & MP4 Xtra / ASF tests -------------------------------------------------------------------- */

static void should_remove_shell_written_tags(dd_test* t)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_item_metadata ps;
		df_metadata_edits edits;
		uint8_t exp_buf[DF_MESSAGE_CAP];
		uint8_t rem_buf[DF_MESSAGE_CAP];
		uint8_t got_buf[DF_MESSAGE_CAP];
		df_file_update_result cp;
		df_file_op_result write_result;
		df_shell_metadata_result shell_meta;
		df_file_scan_result sr;
		df_file_update_result remove_result;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("Test.jpg"), dd_slice_of(fixture_scratch->load_buf,
	                                                                          sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	update_into(&fixture_scratch->cp, &fixture_scratch->ff, load_path, save_path);
	df_file_update_result_free(&fixture_scratch->cp);

	// Write tags via Windows shell properties (simulates Windows Explorer tag editing)
	const dd_string shell_tags[3] = {DD_STR("ShellTag1"), DD_STR("ShellTag2"), DD_STR("ShellTag3")};
	write_shell_tags_into(&fixture_scratch->write_result, save_path, (dd_view_string){shell_tags, 3});
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->write_result),
	                  fixture_scratch->write_result.error_message, __FILE__, __LINE__);

	// Verify shell tags are readable via shell
	{
		fixture_scratch->shell_meta = df_read_shell_metadata(save_path);
		df_expect_size_eq(t, 3u, fixture_scratch->shell_meta.tags.count, "shell read count", __FILE__, __LINE__);
		df_shell_metadata_result_free(&fixture_scratch->shell_meta);
	}

	// Verify Diffractor can read the shell-written tags
	df_tag_set baseline_tags;
	df_tag_set_init(&baseline_tags);
	{
		fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->ps);
		(void)df_tag_set_parse(&baseline_tags, df_interned_text(fixture_scratch->ps.tags));
		df_expect_bool_eq(t, true, df_tag_set_size(&baseline_tags) >= 3u, "diffractor read shell tags", __FILE__,
		                  __LINE__);
		df_file_scan_result_free(&fixture_scratch->sr);
	}

	// Remove one tag via Diffractor
	{
		df_metadata_edits_init(&fixture_scratch->edits);
		(void)df_tag_set_parse(&fixture_scratch->edits.remove_tags, df_cs("ShellTag2"));
		update_in_place_into(&fixture_scratch->remove_result, &fixture_scratch->ff, save_path, &fixture_scratch->edits,
		                     df_string_empty(), NULL);
		df_metadata_edits_free(&fixture_scratch->edits);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->remove_result.op),
		                  fixture_scratch->remove_result.op.error_message, __FILE__, __LINE__);
		df_file_update_result_free(&fixture_scratch->remove_result);
	}

	// Verify the tag is removed from Diffractor's perspective
	{
		fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->ps);
		df_tag_set remaining;
		df_tag_set_init(&remaining);
		(void)df_tag_set_parse(&remaining, df_interned_text(fixture_scratch->ps.tags));

		df_tag_set expected;
		df_tag_set_init(&expected);
		(void)df_tag_set_copy(&expected, &baseline_tags);
		df_tag_set rm2;
		df_tag_set_init(&rm2);
		(void)df_tag_set_parse(&rm2, df_cs("ShellTag2"));
		(void)df_tag_set_remove(&expected, &rm2);
		df_tag_set_free(&rm2);

		df_expect_text_eq(t,
		                  df_tag_set_to_string(&expected, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
		                  df_tag_set_to_string(&remaining, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->rem_buf, sizeof fixture_scratch->rem_buf)),
		                  "only ShellTag2 is removed from Diffractor tags", __FILE__, __LINE__);
		df_tag_set_free(&expected);
		df_tag_set_free(&remaining);
		df_file_scan_result_free(&fixture_scratch->sr);
	}

	// Verify tags are also removed from shell perspective (IPTC/EXIF)
	{
		fixture_scratch->shell_meta = df_read_shell_metadata(save_path);
		df_tag_set exp_ts;
		df_tag_set got_ts;
		df_tag_set_init(&exp_ts);
		df_tag_set_init(&got_ts);
		(void)df_tag_set_parse(&exp_ts, df_cs("ShellTag1 ShellTag3"));
		(void)df_tag_set_append(&got_ts, (dd_view_string){(const dd_string*)fixture_scratch->shell_meta.tags.p,
		                                                  fixture_scratch->shell_meta.tags.count});
		df_expect_text_eq(t,
		                  df_tag_set_to_string(&exp_ts, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
		                  df_tag_set_to_string(&got_ts, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
		                  "only ShellTag2 is removed from shell tags", __FILE__, __LINE__);
		df_tag_set_free(&got_ts);
		df_tag_set_free(&exp_ts);
		df_shell_metadata_result_free(&fixture_scratch->shell_meta);
	}

	// Remove all remaining tags
	{
		df_metadata_edits_init(&fixture_scratch->edits);
		(void)df_tag_set_parse(&fixture_scratch->edits.remove_tags, df_cs("ShellTag1 ShellTag3"));
		update_in_place_into(&fixture_scratch->remove_result, &fixture_scratch->ff, save_path, &fixture_scratch->edits,
		                     df_string_empty(), NULL);
		df_metadata_edits_free(&fixture_scratch->edits);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->remove_result.op),
		                  fixture_scratch->remove_result.op.error_message, __FILE__, __LINE__);
		df_file_update_result_free(&fixture_scratch->remove_result);
	}

	// Verify all tags are gone
	{
		fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->sr, &fixture_scratch->ps);
		df_tag_set expected;
		df_tag_set rm_all;
		df_tag_set got;
		df_tag_set_init(&expected);
		df_tag_set_init(&rm_all);
		df_tag_set_init(&got);
		(void)df_tag_set_copy(&expected, &baseline_tags);
		(void)df_tag_set_parse(&rm_all, df_cs("ShellTag1 ShellTag2 ShellTag3"));
		(void)df_tag_set_remove(&expected, &rm_all);
		(void)df_tag_set_parse(&got, df_interned_text(fixture_scratch->ps.tags));
		df_expect_text_eq(t,
		                  df_tag_set_to_string(&expected, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
		                  df_tag_set_to_string(&got, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
		                  "unrelated baseline tags survive", __FILE__, __LINE__);
		df_tag_set_free(&got);
		df_tag_set_free(&rm_all);
		df_tag_set_free(&expected);
		df_file_scan_result_free(&fixture_scratch->sr);

		fixture_scratch->shell_meta = df_read_shell_metadata(save_path);
		df_expect_size_eq(t, 0, fixture_scratch->shell_meta.tags.count, "all shell-written tags removed", __FILE__,
		                  __LINE__);
		df_shell_metadata_result_free(&fixture_scratch->shell_meta);
	}

	df_tag_set_free(&baseline_tags);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// libfiles reads the Windows Explorer / Media Player tags (WM/Category) and user rating
// (WM/SharedUserRating) from an MP4 or QuickTime file's 'Xtra' box, where it also writes them. The
// committed fixtures carry these in-file, so they read without the Shell API. (#123)
static void should_read_mp4_xtra_metadata(dd_test* t, dd_string name, dd_string expect_tag)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	df_file_scan_result sr = df_ff_scan_file(&ff, test_file_path(name, dd_slice_of(path_buf, sizeof path_buf)),
	                                         df_string_empty());
	df_expect_bool_eq(t, true, sr.media != NULL, "libfiles read media", __FILE__, __LINE__);
	if (sr.media == NULL)
	{
		df_file_scan_result_free(&sr);
		df_files_free(&ff);
		return;
	}

	bool found_category = false;
	bool found_rating = false;
	const lf_media_tag_list tags = lf_media_scan_tags(sr.media);
	for (size_t i = 0; i < tags.len; ++i)
	{
		const lf_media_tag tag = tags.p[i];
		const dd_string key = dd_block_string(&sr.media->block, tag.key);
		const dd_string value = dd_block_string(&sr.media->block, tag.value);
		if (txt_icmp(key, df_cs("WM/Category")) == 0 && str_contains(value, expect_tag))
		{
			found_category = true;
		}
		if (txt_icmp(key, df_cs("WM/SharedUserRating")) == 0)
		{
			found_rating = true;
		}
	}

	size_t kw_count = 0;
	const dd_ref* const refs = (const dd_ref*)dd_block_array(&sr.media->block, sr.media->properties.keywords,
	                                                         sizeof(dd_ref), _Alignof(dd_ref), &kw_count);
	bool keyword = false;
	for (size_t i = 0; i < kw_count; ++i)
	{
		if (str_contains(dd_block_string(&sr.media->block, refs[i]), expect_tag))
		{
			keyword = true;
		}
	}

	df_expect_bool_eq(t, true, found_category, "xtra category tag", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, keyword, "xtra keywords", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, found_rating, "xtra rating", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sr.media->properties.has_rating != 0, "xtra rating property", __FILE__, __LINE__);

	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

// An ASF file's Windows 'WM/Category' keywords all read, not just the first. Windows stores them as
// separate descriptors across the Extended Content Description and Metadata Library objects, and
// libfiles writes them as separate descriptors too. Tag a WMV, then read it back. (#123)
static void should_read_asf_wm_categories(dd_test* t)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "Windows ASF WM/Category test");
		return;
	}
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits edits;
		df_file_update_result copy_result;
		df_rescan_spec spec;
		df_file_update_result tag_result;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(df_cs("gen.wmv"), dd_slice_of(fixture_scratch->load_buf,
	                                                                         sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".wmv"), dd_slice_of(fixture_scratch->save_buf,
	                                                                               sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->copy_result = df_files_update(&fixture_scratch->ff, load_path, save_path, NULL, NULL, NULL, false,
	                                               df_string_empty(), df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->copy_result.op),
	                  fixture_scratch->copy_result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->copy_result);

	df_metadata_edits_init(&fixture_scratch->edits);
	(void)df_tag_set_parse(&fixture_scratch->edits.add_tags, df_cs("AsfTagA AsfTagB AsfTagC"));
	fixture_scratch->spec = df_ff_inspect_rescan(save_path);
	fixture_scratch->tag_result = df_files_update_in_place(&fixture_scratch->ff, save_path, &fixture_scratch->edits,
	                                                       NULL, NULL, false, df_string_empty(),
	                                                       &fixture_scratch->spec);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->tag_result.op),
	                  fixture_scratch->tag_result.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->tag_result);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
	df_expect_bool_eq(t, true, fixture_scratch->sr.media != NULL, "libfiles read the asf", __FILE__, __LINE__);
	if (fixture_scratch->sr.media != NULL)
	{
		size_t kw_count = 0;
		const dd_ref* const refs = (const dd_ref*)dd_block_array(&fixture_scratch->sr.media->block,
		                                                         fixture_scratch->sr.media->properties.keywords,
		                                                         sizeof(dd_ref), _Alignof(dd_ref), &kw_count);
		bool has_a = false;
		bool has_b = false;
		bool has_c = false;
		for (size_t i = 0; i < kw_count; ++i)
		{
			const dd_string kw = dd_block_string(&fixture_scratch->sr.media->block, refs[i]);
			if (dd_string_eq(kw, df_cs("AsfTagA")))
			{
				has_a = true;
			}
			if (dd_string_eq(kw, df_cs("AsfTagB")))
			{
				has_b = true;
			}
			if (dd_string_eq(kw, df_cs("AsfTagC")))
			{
				has_c = true;
			}
		}
		df_expect_bool_eq(t, true, has_a, "asf WM/Category A", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_b, "asf WM/Category B", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_c, "asf WM/Category C", __FILE__, __LINE__);
	}
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Windows compatibility (write): Diffractor writes tags & rating via its normal
// XMP update; libfiles reconciles them into the Windows 'Xtra' atom, so the
// Windows Shell (Explorer / Media Player) reads them back. Validates that libfiles
// writes Microsoft's binary format byte-exactly. (#123)
static void should_write_windows_tags_via_xmp(dd_test* t, dd_string name)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_file_update_result upd;
		df_shell_metadata_result shell;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(sys_path_extension(name),
	                                                    dd_slice_of(fixture_scratch->save_buf,
	                                                                sizeof fixture_scratch->save_buf));

	df_array original_subtitle;
	df_array_init(&original_subtitle, 1);
	(void)find_xtra_entry(load_path, df_cs("WM/SubTitle"), &original_subtitle);

	df_metadata_edits_init(&fixture_scratch->edits);
	(void)df_tag_set_parse(&fixture_scratch->edits.add_tags, df_cs("WinWriteA WinWriteB"));
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 4;

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		df_array_free(&original_subtitle);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->upd = df_files_update(&fixture_scratch->ff, load_path, save_path, &fixture_scratch->edits, NULL,
	                                       NULL, false, df_string_empty(), df_string_empty(), NULL, NULL);
	df_file_update_result_free(&fixture_scratch->upd);
	df_metadata_edits_free(&fixture_scratch->edits);

	fixture_scratch->shell = df_read_shell_metadata(save_path);
	bool found_a = false;
	bool found_b = false;
	for (size_t i = 0; i < fixture_scratch->shell.tags.count; ++i)
	{
		const dd_string tg = *(const dd_string*)df_array_at(&fixture_scratch->shell.tags, i);
		if (txt_icmp(tg, df_cs("WinWriteA")) == 0)
		{
			found_a = true;
		}
		if (txt_icmp(tg, df_cs("WinWriteB")) == 0)
		{
			found_b = true;
		}
	}
	df_expect_bool_eq(t, true, found_a && found_b, "shell reads xmp-written tags", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->shell.has_rating && fixture_scratch->shell.rating >= 63,
	                  "shell reads xmp-written rating", __FILE__,
	                  __LINE__); // 4 stars => 75
	df_shell_metadata_result_free(&fixture_scratch->shell);

	// The file must remain valid (not corrupted by the native-metadata write).
	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
	df_expect_bool_eq(t, true, fixture_scratch->sr.success, "file still scans after write", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);

	if (original_subtitle.count > 0)
	{
		df_array saved_subtitle;
		df_array_init(&saved_subtitle, 1);
		(void)find_xtra_entry(save_path, df_cs("WM/SubTitle"), &saved_subtitle);
		DD_EXPECT_BYTES(t, df_array_bytes(&original_subtitle), df_array_bytes(&saved_subtitle));
		df_array_free(&saved_subtitle);
	}
	df_array_free(&original_subtitle);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Windows compatibility: the tags Windows Explorer / Media Player write live in
// the Shell property system (MP4 'Xtra' atom, ASF descriptors with the 'WM/' prefix), which
// FFmpeg does not fully surface. Verify Diffractor's Shell wrappers can write and
// read them back the same way Windows does, for the formats Windows can tag. (#123)
static void should_roundtrip_windows_shell_tags(dd_test* t, dd_string name)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_file_update_result cp;
		df_file_op_result write_result;
		df_shell_metadata_result shell_meta;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(sys_path_extension(name),
	                                                    dd_slice_of(fixture_scratch->save_buf,
	                                                                sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	update_into(&fixture_scratch->cp, &fixture_scratch->ff, load_path, save_path);
	df_file_update_result_free(&fixture_scratch->cp);

	const dd_string shell_tags[3] = {DD_STR("WinTagA"), DD_STR("WinTagB"),
	                                 DD_STR("\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8\xD0\xBC")};
	write_shell_tags_into(&fixture_scratch->write_result, save_path, (dd_view_string){shell_tags, 3});
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->write_result),
	                  fixture_scratch->write_result.error_message, __FILE__, __LINE__);

	// The same Shell property store Explorer uses reads the tags back verbatim.
	fixture_scratch->shell_meta = df_read_shell_metadata(save_path);
	df_expect_size_eq(t, 3u, fixture_scratch->shell_meta.tags.count, "shell tag count", __FILE__, __LINE__);

	bool found_a = false;
	bool found_b = false;
	bool found_c = false;
	for (size_t i = 0; i < fixture_scratch->shell_meta.tags.count; ++i)
	{
		const dd_string tg = *(const dd_string*)df_array_at(&fixture_scratch->shell_meta.tags, i);
		if (txt_icmp(tg, df_cs("WinTagA")) == 0)
		{
			found_a = true;
		}
		else if (txt_icmp(tg, df_cs("WinTagB")) == 0)
		{
			found_b = true;
		}
		else if (txt_icmp(tg, df_cs("\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8\xD0\xBC")) == 0)
		{
			found_c = true;
		}
	}
	df_expect_bool_eq(t, true, found_a && found_b && found_c, "shell tags round-trip", __FILE__, __LINE__);
	df_shell_metadata_result_free(&fixture_scratch->shell_meta);

	// Diffractor's scan must still succeed on the Windows-tagged file.
	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
	df_expect_bool_eq(t, true, fixture_scratch->sr.success, "scan ok", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

DF_TEST_NOINLINE static dd_string copy_of_test_file(dd_string name, dd_slice_u8 out_path)
{
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(sys_path_extension(name), out_path);
	(void)copy_test_file(test_file_path(name, dd_slice_of(src_buf, sizeof src_buf)), path);
	return path;
}

DF_TEST_NOINLINE static size_t windows_differences_of(const df_file_scan_result* scanned)
{
	df_item_metadata md;
	df_file_scan_result_to_props(scanned, &md);
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(scanned, &info);
	const df_windows_text wt = {info.windows.title, info.windows.comment, info.windows.subject};
	df_windows_difference diffs[3];
	const size_t n = df_windows_differences(&md, &wt, (df_windows_difference_slice){diffs, 3});
	df_av_media_info_free(&info);
	return n;
}

DF_TEST_NOINLINE static bool texts_shown_contains(const df_file_scan_result* scanned, dd_string wanted)
{
	df_item_metadata md;
	df_file_scan_result_to_props(scanned, &md);
	if (dd_string_eq(df_interned_text(md.title), wanted))
	{
		return true;
	}
	df_text_field fields[3];
	const size_t nf = df_descriptive_fields(&md, (df_text_field_slice){fields, 3});
	for (size_t i = 0; i < nf; ++i)
	{
		if (dd_string_eq(fields[i].text, wanted))
		{
			return true;
		}
	}
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(scanned, &info);
	const df_windows_text wt = {info.windows.title, info.windows.comment, info.windows.subject};
	df_windows_difference diffs[3];
	const size_t nd = df_windows_differences(&md, &wt, (df_windows_difference_slice){diffs, 3});
	bool found = false;
	for (size_t i = 0; i < nd; ++i)
	{
		if (dd_string_eq(diffs[i].text, wanted))
		{
			found = true;
			break;
		}
	}
	df_av_media_info_free(&info);
	return found;
}

// docs/metadata.md#photo-metadata: what an edit writes to a photo is what Windows shows of it. Read through the property
// store Explorer reads, whose photo handler reads EXIF, IPTC and XMP by its own policies - a title and comment from
// Windows' own tags before the packet, the authors from EXIF's Artist, which a creator is written to. (#275)
static void should_show_windows_the_metadata_written_to_a_photo(dd_test* t, dd_string name)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_files ff;
		df_item_metadata shown;
		uint8_t auth_buf[DF_LINE_CAP];
		uint8_t s1_buf[DF_MESSAGE_CAP];
		uint8_t s2_buf[DF_MESSAGE_CAP];
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_scan_result scanned;
		df_shell_metadata_result shell;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = copy_of_test_file(name,
	                                         dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.title, sizeof fixture_scratch->edits.title),
	                   df_cs("Interstellar (2014) \xE2\x80\x93 IMAX"));
	fixture_scratch->edits.has_comment = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.comment, sizeof fixture_scratch->edits.comment),
	                   df_cs("https://www.youtube.com/watch?v=zSWdZVtXT7E"));
	fixture_scratch->edits.has_description = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.description,
	                               sizeof fixture_scratch->edits.description),
	                   df_cs("A poster of the film"));
	fixture_scratch->edits.has_copyright_creator = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.copyright_creator,
	                               sizeof fixture_scratch->edits.copyright_creator),
	                   df_cs("Christopher Nolan"));
	fixture_scratch->edits.has_copyright_notice = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.copyright_notice,
	                               sizeof fixture_scratch->edits.copyright_notice),
	                   df_cs("\xC2\xA9 2014 Paramount Pictures"));
	(void)df_tag_set_parse(&fixture_scratch->edits.add_tags, df_cs("Space Film"));
	fixture_scratch->edits.has_rating = true;
	fixture_scratch->edits.rating = 4;
	fixture_scratch->edits.has_date_original = true;
	fixture_scratch->edits.date_original = make_date(1980, 6, 1, 9, 30, 0);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_metadata_edits_free(&fixture_scratch->edits);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->spec = df_ff_inspect_rescan(path);
	fixture_scratch->written = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL,
	                                                    false, df_string_empty(), &fixture_scratch->spec);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->written);

	fixture_scratch->scanned = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->shown);

	fixture_scratch->shell = df_read_shell_metadata(path);
	df_expect_text_eq(t, df_cs(fixture_scratch->edits.title),
	                  fixture_scratch->shell.has_title ? fixture_scratch->shell.title : df_string_empty(),
	                  "Windows shows the title", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(fixture_scratch->edits.comment),
	                  fixture_scratch->shell.has_comment ? fixture_scratch->shell.comment : df_string_empty(),
	                  "and the comment", __FILE__, __LINE__);

	txt_str_out auth_out = txt_str_out_make(dd_slice_of(fixture_scratch->auth_buf, sizeof fixture_scratch->auth_buf));
	for (size_t i = 0; i < fixture_scratch->shell.authors.count; ++i)
	{
		txt_str_join(&auth_out, *(const dd_string*)df_array_at(&fixture_scratch->shell.authors, i), df_cs(";"), false);
	}
	df_expect_text_eq(t, df_cs(fixture_scratch->edits.copyright_creator), txt_str_out_text(&auth_out),
	                  "the creator as its author", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(fixture_scratch->edits.copyright_notice),
	                  fixture_scratch->shell.has_copyright ? fixture_scratch->shell.copyright : df_string_empty(),
	                  "the copyright", __FILE__, __LINE__);

	df_tag_set shown_ts;
	df_tag_set shell_ts;
	df_tag_set_init(&shown_ts);
	df_tag_set_init(&shell_ts);
	(void)df_tag_set_parse(&shown_ts, df_interned_text(fixture_scratch->shown.tags));
	(void)df_tag_set_append(&shell_ts, (dd_view_string){(const dd_string*)fixture_scratch->shell.tags.p,
	                                                    fixture_scratch->shell.tags.count});
	df_expect_text_eq(t,
	                  df_tag_set_to_string(&shown_ts, df_cs(" "), false,
	                                       dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf)),
	                  df_tag_set_to_string(&shell_ts, df_cs(" "), false,
	                                       dd_slice_of(fixture_scratch->s2_buf, sizeof fixture_scratch->s2_buf)),
	                  "the tags Diffractor shows", __FILE__, __LINE__);
	df_tag_set_free(&shell_ts);
	df_tag_set_free(&shown_ts);

	df_expect_i32_eq(t, 75, fixture_scratch->shell.has_rating ? fixture_scratch->shell.rating : 0,
	                 "four stars, as its 75", __FILE__, __LINE__);
	df_expect_date_eq(t, fixture_scratch->edits.date_original,
	                  fixture_scratch->shell.has_date_taken ? fixture_scratch->shell.date_taken : 0, "the date taken",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(fixture_scratch->edits.description),
	                  fixture_scratch->shell.has_subject ? fixture_scratch->shell.subject : df_string_empty(),
	                  "the description as its subject", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, windows_differences_of(&fixture_scratch->scanned),
	                  "and Windows' own tags hold the same texts", __FILE__, __LINE__);

	df_shell_metadata_result_free(&fixture_scratch->shell);
	df_file_scan_result_free(&fixture_scratch->scanned);
	df_files_free(&fixture_scratch->ff);
	df_metadata_edits_free(&fixture_scratch->edits);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// What Explorer's Details writes to a photo Diffractor reads: Windows keeps a title in its own tag and the packet, a
// comment and subject in its own tags alone - shown beside the item's own where the packet says otherwise - and
// authors, copyright, tags, rating and the date taken across EXIF, IPTC and XMP.
static void should_read_the_metadata_windows_writes_to_a_photo(dd_test* t, dd_string name)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_shell_metadata_result windows;
		df_files ff;
		df_item_metadata read;
		uint8_t auth_buf[DF_LINE_CAP];
		uint8_t s1_buf[DF_MESSAGE_CAP];
		uint8_t s2_buf[DF_MESSAGE_CAP];
		df_file_op_result written;
		df_file_scan_result scanned;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = copy_of_test_file(name,
	                                         dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));

	df_shell_metadata_result_init(&fixture_scratch->windows);
	fixture_scratch->windows.has_title = true;
	fixture_scratch->windows.title = df_intern(df_cs("Interstellar (2014) \xE2\x80\x93 IMAX"));
	fixture_scratch->windows.has_comment = true;
	fixture_scratch->windows.comment = df_intern(df_cs("Seen in 2022"));
	fixture_scratch->windows.has_subject = true;
	fixture_scratch->windows.subject = df_intern(df_cs("A poster of the film"));
	{
		dd_string* const a = (dd_string*)df_array_push(&fixture_scratch->windows.authors);
		if (a != NULL)
		{
			*a = df_intern(df_cs("Christopher Nolan"));
		}
	}
	fixture_scratch->windows.has_copyright = true;
	fixture_scratch->windows.copyright = df_intern(df_cs("\xC2\xA9 2014 Paramount Pictures"));
	{
		dd_string* const t1 = (dd_string*)df_array_push(&fixture_scratch->windows.tags);
		if (t1 != NULL)
		{
			*t1 = df_intern(df_cs("Space"));
		}
		dd_string* const t2 = (dd_string*)df_array_push(&fixture_scratch->windows.tags);
		if (t2 != NULL)
		{
			*t2 = df_intern(df_cs("Film"));
		}
	}
	fixture_scratch->windows.has_rating = true;
	fixture_scratch->windows.rating = 75;
	fixture_scratch->windows.has_date_taken = true;
	fixture_scratch->windows.date_taken = make_date(1980, 6, 1, 9, 30, 0);

	fixture_scratch->written = df_write_shell_metadata(path, &fixture_scratch->windows);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written),
	                  fixture_scratch->written.error_message, __FILE__, __LINE__);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		df_shell_metadata_result_free(&fixture_scratch->windows);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	fixture_scratch->scanned = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->scanned, &fixture_scratch->read);

	df_expect_text_eq(t, fixture_scratch->windows.title, df_interned_text(fixture_scratch->read.title), "the title",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, fixture_scratch->windows.comment,
	                  df_interned_text(df_item_details_of(&fixture_scratch->read)->comment), "the comment", __FILE__,
	                  __LINE__);
	txt_str_out auth_out = txt_str_out_make(dd_slice_of(fixture_scratch->auth_buf, sizeof fixture_scratch->auth_buf));
	for (size_t i = 0; i < fixture_scratch->windows.authors.count; ++i)
	{
		txt_str_join(&auth_out, *(const dd_string*)df_array_at(&fixture_scratch->windows.authors, i), df_cs(" "), true);
	}
	df_expect_text_eq(t, txt_str_out_text(&auth_out),
	                  df_interned_text(df_item_details_of(&fixture_scratch->read)->copyright_creator),
	                  "the authors as its creators", __FILE__, __LINE__);
	df_expect_text_eq(t, fixture_scratch->windows.copyright,
	                  df_interned_text(df_item_details_of(&fixture_scratch->read)->copyright_notice), "the copyright",
	                  __FILE__, __LINE__);

	df_tag_set exp_ts;
	df_tag_set got_ts;
	df_tag_set_init(&exp_ts);
	df_tag_set_init(&got_ts);
	(void)df_tag_set_parse(&exp_ts, df_cs("Film Space"));
	(void)df_tag_set_parse(&got_ts, df_interned_text(fixture_scratch->read.tags));
	df_expect_text_eq(t,
	                  df_tag_set_to_string(&exp_ts, df_cs(" "), false,
	                                       dd_slice_of(fixture_scratch->s1_buf, sizeof fixture_scratch->s1_buf)),
	                  df_tag_set_to_string(&got_ts, df_cs(" "), false,
	                                       dd_slice_of(fixture_scratch->s2_buf, sizeof fixture_scratch->s2_buf)),
	                  "the tags, in place of the file's own", __FILE__, __LINE__);
	df_tag_set_free(&got_ts);
	df_tag_set_free(&exp_ts);

	df_expect_i32_eq(t, 4, (int32_t)fixture_scratch->read.rating, "75 as four stars", __FILE__, __LINE__);
	df_expect_date_eq(t, fixture_scratch->windows.date_taken, df_date_pack_original(&fixture_scratch->read.dates),
	                  "the date taken as when it was taken", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, texts_shown_contains(&fixture_scratch->scanned, fixture_scratch->windows.subject),
	                  "and the subject Windows shows", __FILE__, __LINE__);

	df_file_scan_result_free(&fixture_scratch->scanned);
	df_files_free(&fixture_scratch->ff);
	df_shell_metadata_result_free(&fixture_scratch->windows);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

DF_TEST_NOINLINE static void fixture_write_shell_metadata(df_file_op_result* out, dd_string path,
                                                          const df_shell_metadata_result* values)
{
	*out = df_write_shell_metadata(path, values);
}

// #275: a photo Windows titled with a link and commented, its link moved from the title to the comment in Diffractor,
// shows Windows no title and the link as its comment - Windows reads its own tags before the packet, so they are
// written too.
static void should_show_windows_the_metadata_of_a_title_moved_to_the_comment(dd_test* t)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_shell_metadata_result windows;
		df_files ff;
		df_item_metadata before;
		df_metadata_edits edits;
		df_item_metadata after;
		df_file_op_result titled;
		df_file_scan_result before_sr;
		df_rescan_spec spec;
		df_file_update_result written;
		df_shell_metadata_result shell;
		df_file_scan_result after_sr;
		df_file_scan_result final_sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = copy_of_test_file(df_cs("Test.jpg"),
	                                         dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));
	const dd_string link = df_cs("https://www.youtube.com/watch?v=zSWdZVtXT7E");

	df_shell_metadata_result_init(&fixture_scratch->windows);
	fixture_scratch->windows.has_title = true;
	fixture_scratch->windows.title = df_intern(link);
	fixture_scratch->windows.has_comment = true;
	fixture_scratch->windows.comment = df_intern(df_cs("Seen in 2022"));
	fixture_write_shell_metadata(&fixture_scratch->titled, path, &fixture_scratch->windows);
	df_shell_metadata_result_free(&fixture_scratch->windows);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->titled),
	                  fixture_scratch->titled.error_message, __FILE__, __LINE__);

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	{
		fixture_scratch->before_sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
		df_file_scan_result_to_props(&fixture_scratch->before_sr, &fixture_scratch->before);
		df_expect_text_eq(t, link, df_interned_text(fixture_scratch->before.title),
		                  "Diffractor reads the title Windows wrote", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Seen in 2022"),
		                  df_interned_text(df_item_details_of(&fixture_scratch->before)->comment), "and its comment",
		                  __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->before_sr);
	}

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_title = true;
	fixture_scratch->edits.title[0] = '\0';
	fixture_scratch->edits.has_comment = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.comment, sizeof fixture_scratch->edits.comment),
	                   link);
	fixture_scratch->spec = df_ff_inspect_rescan(path);
	update_in_place_into(&fixture_scratch->written, &fixture_scratch->ff, path, &fixture_scratch->edits,
	                     df_string_empty(), &fixture_scratch->spec);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);

	fixture_scratch->shell = df_read_shell_metadata(path);
	df_expect_text_eq(t, df_string_empty(),
	                  fixture_scratch->shell.has_title ? fixture_scratch->shell.title : df_string_empty(),
	                  "Windows shows no title", __FILE__, __LINE__);
	df_expect_text_eq(t, link, fixture_scratch->shell.has_comment ? fixture_scratch->shell.comment : df_string_empty(),
	                  "and the link as the comment", __FILE__, __LINE__);
	df_shell_metadata_result_free(&fixture_scratch->shell);

	fixture_scratch->after_sr = df_ff_scan_after_update(&fixture_scratch->ff, &fixture_scratch->written, path,
	                                                    df_string_empty());
	df_file_scan_result_to_props(&fixture_scratch->after_sr, &fixture_scratch->after);
	df_expect_text_eq(t, df_string_empty(), df_interned_text(fixture_scratch->after.title), "as Diffractor does",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, link, df_interned_text(df_item_details_of(&fixture_scratch->after)->comment), "link and all",
	                  __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->after_sr);
	df_file_update_result_free(&fixture_scratch->written);

	fixture_scratch->final_sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_expect_size_eq(t, 0, windows_differences_of(&fixture_scratch->final_sr),
	                  "with nothing of Windows' own beside it", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->final_sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A photo edited in turn in Diffractor and in Explorer: Diffractor shows each text Explorer shows - as its own, or as
// Windows' beside its own where the packet says otherwise - and its next edit writes them alike again.
static void should_agree_with_windows_as_each_edits_a_photo(dd_test* t)
{
	if (!is_windows_platform())
	{
		dd_test_skip(t, "requires Windows Shell property store");
		return;
	}
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_metadata_edits first;
		df_shell_metadata_result windows;
		df_metadata_edits second;
		df_rescan_spec spec;
		df_file_update_result written;
		df_file_op_result shell_written;
		df_file_scan_result sr;
		df_shell_metadata_result shell;
		df_file_scan_result final_sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = copy_of_test_file(df_cs("Test.jpg"),
	                                         dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	{
		df_metadata_edits_init(&fixture_scratch->first);
		fixture_scratch->first.has_title = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->first.title, sizeof fixture_scratch->first.title),
		                   df_cs("Diffractor title"));
		fixture_scratch->first.has_comment = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->first.comment, sizeof fixture_scratch->first.comment),
		                   df_cs("Diffractor comment"));
		fixture_scratch->first.has_description = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->first.description,
		                               sizeof fixture_scratch->first.description),
		                   df_cs("Diffractor description"));
		fixture_scratch->spec = df_ff_inspect_rescan(path);
		update_in_place_into(&fixture_scratch->written, &fixture_scratch->ff, path, &fixture_scratch->first,
		                     df_string_empty(), &fixture_scratch->spec);
		df_metadata_edits_free(&fixture_scratch->first);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
		                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);
		df_file_update_result_free(&fixture_scratch->written);
	}

	{
		df_shell_metadata_result_init(&fixture_scratch->windows);
		fixture_scratch->windows.has_title = true;
		fixture_scratch->windows.title = df_intern(df_cs("Windows title"));
		fixture_scratch->windows.has_comment = true;
		fixture_scratch->windows.comment = df_intern(df_cs("Windows comment"));
		fixture_scratch->windows.has_subject = true;
		fixture_scratch->windows.subject = df_intern(df_cs("Windows subject"));
		fixture_write_shell_metadata(&fixture_scratch->shell_written, path, &fixture_scratch->windows);
		df_shell_metadata_result_free(&fixture_scratch->windows);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->shell_written),
		                  fixture_scratch->shell_written.error_message, __FILE__, __LINE__);
	}

	{
		fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
		df_expect_bool_eq(t, true, texts_shown_contains(&fixture_scratch->sr, df_cs("Windows title")),
		                  "Diffractor shows title", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, texts_shown_contains(&fixture_scratch->sr, df_cs("Windows comment")),
		                  "Diffractor shows comment", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, texts_shown_contains(&fixture_scratch->sr, df_cs("Windows subject")),
		                  "Diffractor shows subject", __FILE__, __LINE__);
		df_file_scan_result_free(&fixture_scratch->sr);
	}

	{
		df_metadata_edits_init(&fixture_scratch->second);
		fixture_scratch->second.has_title = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->second.title, sizeof fixture_scratch->second.title),
		                   df_cs("Second title"));
		fixture_scratch->second.has_comment = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->second.comment,
		                               sizeof fixture_scratch->second.comment),
		                   df_cs("Second comment"));
		fixture_scratch->second.has_description = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->second.description,
		                               sizeof fixture_scratch->second.description),
		                   df_cs("Second description"));
		fixture_scratch->spec = df_ff_inspect_rescan(path);
		update_in_place_into(&fixture_scratch->written, &fixture_scratch->ff, path, &fixture_scratch->second,
		                     df_string_empty(), &fixture_scratch->spec);
		df_metadata_edits_free(&fixture_scratch->second);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
		                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);
		df_file_update_result_free(&fixture_scratch->written);
	}

	fixture_scratch->shell = df_read_shell_metadata(path);
	df_expect_text_eq(t, df_cs("Second title"),
	                  fixture_scratch->shell.has_title ? fixture_scratch->shell.title : df_string_empty(),
	                  "Windows shows Diffractor's title", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Second comment"),
	                  fixture_scratch->shell.has_comment ? fixture_scratch->shell.comment : df_string_empty(),
	                  "its comment", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Second description"),
	                  fixture_scratch->shell.has_subject ? fixture_scratch->shell.subject : df_string_empty(),
	                  "and its description as the subject", __FILE__, __LINE__);
	df_shell_metadata_result_free(&fixture_scratch->shell);

	fixture_scratch->final_sr = df_ff_scan_file(&fixture_scratch->ff, path, df_string_empty());
	df_expect_size_eq(t, 0, windows_differences_of(&fixture_scratch->final_sr), "and nothing differs", __FILE__,
	                  __LINE__);
	df_file_scan_result_free(&fixture_scratch->final_sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Containers Windows cannot tag (no property handler — AVI, MPEG program stream):
// the Shell write must fail gracefully and the Diffractor scan must still succeed.
static void should_handle_unsupported_shell_tags(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t save_buf[DF_PATH_CAP];
		df_files ff;
		df_file_update_result cp;
		df_file_op_result write_result;
		df_file_scan_result sr;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string load_path = test_file_path(name, dd_slice_of(fixture_scratch->load_buf,
	                                                             sizeof fixture_scratch->load_buf));
	const dd_string save_path = df_test_temps_next_path(sys_path_extension(name),
	                                                    dd_slice_of(fixture_scratch->save_buf,
	                                                                sizeof fixture_scratch->save_buf));

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	update_into(&fixture_scratch->cp, &fixture_scratch->ff, load_path, save_path);
	df_file_update_result_free(&fixture_scratch->cp);

	const dd_string xy[2] = {DD_STR("X"), DD_STR("Y")};
	write_shell_tags_into(&fixture_scratch->write_result, save_path, (dd_view_string){xy, 2});
	df_expect_bool_eq(t, false, df_file_op_result_success(&fixture_scratch->write_result), "shell write unsupported",
	                  __FILE__, __LINE__);

	fixture_scratch->sr = df_ff_scan_file(&fixture_scratch->ff, save_path, df_string_empty());
	df_expect_bool_eq(t, true, fixture_scratch->sr.success, "scan still ok", __FILE__, __LINE__);
	df_file_scan_result_free(&fixture_scratch->sr);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Bulk changes, their undo, and the write gate before writing in bulk ------------------------------------- */

typedef struct recorded_item
{
	dd_string name; /* interned */
	df_item_status status;
} recorded_item;

typedef struct recorded_results
{
	df_status_sink sink;
	df_array items; /* recorded_item */
	char ending[DF_MESSAGE_CAP];
	bool ended;
} recorded_results;

static void rec_start_item(void* ctx, dd_string name)
{
	(void)ctx;
	(void)name;
}

static void rec_end_item(void* ctx, dd_string name, df_item_status status)
{
	recorded_results* const r = (recorded_results*)ctx;
	recorded_item* const it = (recorded_item*)df_array_push(&r->items);
	if (it != NULL)
	{
		it->name = df_intern(name);
		it->status = status;
	}
}

static size_t rec_count(const recorded_results* r, df_item_status status)
{
	size_t c = 0;
	for (size_t i = 0; i < r->items.count; ++i)
	{
		const recorded_item* const it = (const recorded_item*)df_array_at(&r->items, i);
		if (it->status == status)
		{
			++c;
		}
	}
	return c;
}

static bool rec_has_failures(void* ctx)
{
	const recorded_results* const r = (const recorded_results*)ctx;
	return rec_count(r, DF_ITEM_FAIL) > 0;
}

static void rec_abort(void* ctx, dd_string message)
{
	recorded_results* const r = (recorded_results*)ctx;
	(void)df_text_copy(dd_slice_of((uint8_t*)r->ending, sizeof r->ending), message);
	r->ended = true;
}

static void rec_complete(void* ctx, dd_string message)
{
	recorded_results* const r = (recorded_results*)ctx;
	(void)df_text_copy(dd_slice_of((uint8_t*)r->ending, sizeof r->ending), message);
	r->ended = true;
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
	recorded_results* const r = (recorded_results*)ctx;
	(void)df_text_copy(dd_slice_of((uint8_t*)r->ending, sizeof r->ending), message);
	r->ended = true;
}

static bool rec_is_canceled(void* ctx)
{
	(void)ctx;
	return false;
}

static void rec_wait_for_complete(void* ctx)
{
	(void)ctx;
}

static void recorded_results_init(recorded_results* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->items, sizeof(recorded_item));
	r->sink.ctx = r;
	r->sink.start_item = rec_start_item;
	r->sink.end_item = rec_end_item;
	r->sink.has_failures = rec_has_failures;
	r->sink.abort = rec_abort;
	r->sink.complete = rec_complete;
	r->sink.show_errors = rec_show_errors;
	r->sink.message = rec_message;
	r->sink.show_message = rec_show_message;
	r->sink.is_canceled = rec_is_canceled;
	r->sink.wait_for_complete = rec_wait_for_complete;
}

static void recorded_results_free(recorded_results* r)
{
	df_array_free(&r->items);
}

typedef struct bulk_folder
{
	df_test_fixture* fx;
	dd_string folder; /* interned */
} bulk_folder;

static bool bulk_folder_init(dd_test* t, bulk_folder* bf, dd_string name)
{
	memset(bf, 0, sizeof *bf);
	bf->fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (bf->fx == NULL)
	{
		return false;
	}
	uint8_t folder_buf[DF_PATH_CAP];
	bf->folder = df_intern(df_test_temps_next_folder(name, dd_slice_of(folder_buf, sizeof folder_buf)));
	return true;
}

static void bulk_folder_free(bulk_folder* bf)
{
	df_test_fixture_destroy(bf->fx);
	bf->fx = NULL;
}

static dd_string bulk_folder_copy(const bulk_folder* bf, dd_string name, dd_string as_name, dd_slice_u8 out_path)
{
	const dd_string ext = sys_path_extension(name);
	const size_t stem_len = name.len >= ext.len ? name.len - ext.len : name.len;
	uint8_t dst_name_buf[DF_NAME_CAP];
	txt_str_out dn = txt_str_out_make(dd_slice_of(dst_name_buf, sizeof dst_name_buf));
	txt_str_out_add(&dn, as_name);
	txt_str_out_add(&dn, ext);
	const dd_string path = path_combine_file(bf->folder, txt_str_out_text(&dn), out_path);

	uint8_t src_buf[DF_PATH_CAP];
	(void)copy_test_file(test_file_path(name, dd_slice_of(src_buf, sizeof src_buf)), path);

	uint8_t sc_name_buf[DF_NAME_CAP];
	txt_str_out sn = txt_str_out_make(dd_slice_of(sc_name_buf, sizeof sc_name_buf));
	txt_str_out_add(&sn, dd_string_make(name.p, stem_len));
	txt_str_out_add(&sn, df_cs(".xmp"));
	uint8_t sc_src_buf[DF_PATH_CAP];
	const dd_string sidecar = test_file_path(txt_str_out_text(&sn), dd_slice_of(sc_src_buf, sizeof sc_src_buf));
	if (df_files_is_raw(path) && path_exists(sidecar))
	{
		uint8_t dst_sc_name_buf[DF_NAME_CAP];
		txt_str_out dsn = txt_str_out_make(dd_slice_of(dst_sc_name_buf, sizeof dst_sc_name_buf));
		txt_str_out_add(&dsn, as_name);
		txt_str_out_add(&dsn, df_cs(".xmp"));
		uint8_t dst_sc_buf[DF_PATH_CAP];
		(void)copy_test_file(sidecar, path_combine_file(bf->folder, txt_str_out_text(&dsn),
		                                                dd_slice_of(dst_sc_buf, sizeof dst_sc_buf)));
	}
	return path;
}

static void bulk_folder_open(bulk_folder* bf)
{
	df_view_state_set_view_mode(&bf->fx->state, DF_VIEW_TYPE_ITEMS);
	df_search s;
	df_search_init(&s);
	(void)df_search_add_selector_text(&s, bf->folder);
	(void)df_view_state_open(&bf->fx->state, &s, (dd_view_string){NULL, 0});
	(void)df_index_state_scan_items(&bf->fx->index, &bf->fx->state.search_items, false, false, false, false,
	                                &df_test_cancel, df_test_cancel_gen, false);
	df_view_state_update_item_groups(&bf->fx->state);
}

static int32_t cmp_interned_icmp(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return txt_icmp(*(const dd_string*)a, *(const dd_string*)b);
}

static void bulk_folder_listing(dd_test* t, const bulk_folder* bf, df_array* out_names)
{
	df_array_clear(out_names);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = t->alloc;
	const dd_block* listing = NULL;
	(void)sys_listing_list(bf->folder, false, &scratch, &pack, &listing, NULL);
	if (listing != NULL)
	{
		size_t count = 0;
		const sys_entry* const entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				dd_string* const s = (dd_string*)df_array_push(out_names);
				if (s != NULL)
				{
					*s = df_intern(sys_listing_name(listing, &entries[i]));
				}
			}
		}
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);
	(void)df_array_sort(out_names, cmp_interned_icmp, NULL);
}

static bool string_arrays_equal(const df_array* a, const df_array* b)
{
	if (a->count != b->count)
	{
		return false;
	}
	for (size_t i = 0; i < a->count; ++i)
	{
		if (!dd_string_eq(*(const dd_string*)df_array_at(a, i), *(const dd_string*)df_array_at(b, i)))
		{
			return false;
		}
	}
	return true;
}

static void bulk_folder_run(bulk_folder* bf, const df_bulk_change* change, recorded_results* out_results)
{
	recorded_results_init(out_results);
	df_item_set items;
	df_item_set_init(&items);
	(void)df_view_state_bulk_change_items(&bf->fx->state, change, &items);
	const df_results results = {out_results->sink, NULL};
	(void)df_view_state_run_bulk_change(&bf->fx->state, &results, change, &items, (df_bulk_completion){0});
	df_item_set_free(&items);
}

static void bulk_folder_undo(bulk_folder* bf, recorded_results* out_results)
{
	recorded_results_init(out_results);
	const df_results results = {out_results->sink, NULL};
	df_view_state_undo_bulk_change(&bf->fx->state, &results, (df_bulk_completion){0});
}

// The tags a file holds, read from it and its sidecar rather than any index.
static dd_string tags_on(dd_string path, dd_slice_u8 out)
{
	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return df_text_copy(out, df_cs("(unreadable)"));
	}
	uint8_t xmp_buf[DF_PATH_CAP];
	df_item_metadata md = df_item_metadata_empty();
	const bool ok = df_read_current_metadata(&ff, path,
	                                         df_detect_xmp_sidecar(path, dd_slice_of(xmp_buf, sizeof xmp_buf)), &md);
	df_files_free(&ff);
	if (!ok)
	{
		return df_text_copy(out, df_cs("(unreadable)"));
	}
	df_tag_set ts;
	df_tag_set_init(&ts);
	(void)df_tag_set_parse(&ts, df_interned_text(md.tags));
	const dd_string res = df_tag_set_to_string(&ts, df_cs(" "), true, out);
	df_tag_set_free(&ts);
	return res;
}

static dd_string tags_after(dd_string before, dd_string take_off, dd_string put_on, dd_slice_u8 out)
{
	df_tag_set result;
	df_tag_set rm;
	df_tag_set add;
	df_tag_set_init(&result);
	df_tag_set_init(&rm);
	df_tag_set_init(&add);
	(void)df_tag_set_parse(&result, before);
	(void)df_tag_set_parse(&rm, take_off);
	(void)df_tag_set_parse(&add, put_on);
	(void)df_tag_set_remove(&result, &rm);
	(void)df_tag_set_add(&result, &add);
	(void)df_tag_set_make_unique(&result);
	const dd_string res = df_tag_set_to_string(&result, df_cs(" "), true, out);
	df_tag_set_free(&add);
	df_tag_set_free(&rm);
	df_tag_set_free(&result);
	return res;
}

// A tag renamed, or taken off where put_on is empty, as one change across the paths.
static const df_bulk_change* make_tag_change(dd_test* t, dd_view_string paths, dd_string take_off, dd_string put_on)
{
	struct
	{
		df_metadata_edits written;
		df_metadata_edits undo;
	}* scratch = dd_alloc(t->alloc, sizeof *scratch);
	if (!DD_EXPECT(t, scratch != NULL))
	{
		return NULL;
	}
	df_metadata_edits_init(&scratch->written);
	df_metadata_edits_init(&scratch->undo);
	(void)df_tag_set_parse(&scratch->written.remove_tags, take_off);
	(void)df_tag_set_parse(&scratch->undo.add_tags, take_off);

	if (put_on.len > 0)
	{
		(void)df_tag_set_parse(&scratch->written.add_tags, put_on);
		(void)df_tag_set_parse(&scratch->undo.remove_tags, put_on);
	}

	uint8_t what_buf[DF_LINE_CAP];
	const dd_string what = df_describe_edits(&scratch->written, df_string_empty(),
	                                         dd_slice_of(what_buf, sizeof what_buf));
	df_bulk_change* const change = df_bulk_change_make(DF_ICON_TAG, what, DF_VIEW_TYPE_ITEMS);
	df_shared_metadata_edits* const shared_written = df_shared_metadata_edits_make(&scratch->written);
	df_shared_metadata_edits* const shared_undo = df_shared_metadata_edits_make(&scratch->undo);
	df_metadata_edits_free(&scratch->undo);
	df_metadata_edits_free(&scratch->written);
	dd_free(t->alloc, scratch, sizeof *scratch);

	bool complete = DD_EXPECT(t, change != NULL && shared_written != NULL && shared_undo != NULL);
	for (size_t i = 0; i < paths.len && complete; ++i)
	{
		complete = DD_EXPECT_OK(t, df_bulk_change_add_item(change, paths.p[i], shared_written, shared_undo));
	}
	df_shared_metadata_edits_release(shared_undo);
	df_shared_metadata_edits_release(shared_written);
	if (!complete)
	{
		df_bulk_change_release(change);
		return NULL;
	}
	return change;
}

static void tag_file(dd_test* t, dd_string path, dd_string add, dd_string take_off)
{
	struct
	{
		df_files ff;
		df_metadata_edits edits;
		uint8_t xmp_buf[DF_PATH_CAP];
		df_file_update_result written;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	if (!DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_metadata_edits_init(&fixture_scratch->edits);
	(void)df_tag_set_parse(&fixture_scratch->edits.add_tags, add);
	(void)df_tag_set_parse(&fixture_scratch->edits.remove_tags, take_off);
	fixture_scratch->written = df_files_update_in_place(
		&fixture_scratch->ff, path, &fixture_scratch->edits, NULL, NULL, false,
		df_detect_xmp_sidecar(path, dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf)), NULL);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->written.op),
	                  fixture_scratch->written.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&fixture_scratch->written);
	df_files_free(&fixture_scratch->ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// docs/product.md#undoing-a-bulk-change: an item holds what an edit wrote while every tag it added is there and none it
// took off - taken off and added again, as a change of case is, it counts as added - and the place, rating and label
// it set are; an edit of anything else cannot be told from a change since, so it is never taken as written.
static void should_tell_whether_an_item_still_holds_what_an_edit_wrote(dd_test* t)
{
	struct
	{
		df_metadata_edits renamed;
		df_metadata_edits taken_off;
		df_metadata_edits added;
		df_metadata_edits placed;
		df_metadata_edits graded;
		df_metadata_edits titled;
		df_item_metadata md;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	fixture_scratch->md = df_item_metadata_empty();
	fixture_scratch->md.tags = df_interned_of(df_cs("Beach Keep"));
	fixture_scratch->md.rating = 3;
	df_test_set_detail(&fixture_scratch->md, label, df_interned_of(df_cs("Review")));
	fixture_scratch->md.coordinate = df_gps_make(50.0870, 14.4207);
	fixture_scratch->md.location_place = df_interned_of(df_cs("Prague"));

	df_metadata_edits_init(&fixture_scratch->renamed);
	(void)df_tag_set_parse(&fixture_scratch->renamed.remove_tags, df_cs("beach"));
	(void)df_tag_set_parse(&fixture_scratch->renamed.add_tags, df_cs("Beach"));
	df_expect_bool_eq(t, true, df_holds_written(&fixture_scratch->renamed, &fixture_scratch->md),
	                  "a change of case is held as the tag it added", __FILE__, __LINE__);
	df_metadata_edits_free(&fixture_scratch->renamed);

	df_metadata_edits_init(&fixture_scratch->taken_off);
	(void)df_tag_set_parse(&fixture_scratch->taken_off.remove_tags, df_cs("Keep"));
	df_expect_bool_eq(t, false, df_holds_written(&fixture_scratch->taken_off, &fixture_scratch->md),
	                  "a tag it took off is back", __FILE__, __LINE__);
	df_tag_set_clear(&fixture_scratch->taken_off.remove_tags);
	(void)df_tag_set_parse(&fixture_scratch->taken_off.remove_tags, df_cs("winter"));
	df_expect_bool_eq(t, true, df_holds_written(&fixture_scratch->taken_off, &fixture_scratch->md),
	                  "and one it took off is still gone", __FILE__, __LINE__);
	df_metadata_edits_free(&fixture_scratch->taken_off);

	df_metadata_edits_init(&fixture_scratch->added);
	(void)df_tag_set_parse(&fixture_scratch->added.add_tags, df_cs("BEACH keep"));
	df_expect_bool_eq(t, true, df_holds_written(&fixture_scratch->added, &fixture_scratch->md),
	                  "whatever the case of what it added", __FILE__, __LINE__);
	df_tag_set_clear(&fixture_scratch->added.add_tags);
	(void)df_tag_set_parse(&fixture_scratch->added.add_tags, df_cs("seaside"));
	df_expect_bool_eq(t, false, df_holds_written(&fixture_scratch->added, &fixture_scratch->md),
	                  "but not a tag taken off since", __FILE__, __LINE__);
	df_metadata_edits_free(&fixture_scratch->added);

	df_metadata_edits_init(&fixture_scratch->placed);
	fixture_scratch->placed.has_location_coordinate = true;
	fixture_scratch->placed.location_coordinate = df_gps_make(50.08702, 14.42071);
	fixture_scratch->placed.has_location_place = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->placed.location_place,
	                               sizeof fixture_scratch->placed.location_place),
	                   df_cs("prague"));
	df_expect_bool_eq(t, true, df_holds_written(&fixture_scratch->placed, &fixture_scratch->md),
	                  "a place as it was written, to the second of arc it was written to", __FILE__, __LINE__);
	fixture_scratch->placed.location_coordinate = df_gps_make(50.1, 14.4207);
	df_expect_bool_eq(t, false, df_holds_written(&fixture_scratch->placed, &fixture_scratch->md), "not one moved since",
	                  __FILE__, __LINE__);
	df_metadata_edits_free(&fixture_scratch->placed);

	df_metadata_edits_init(&fixture_scratch->graded);
	fixture_scratch->graded.has_rating = true;
	fixture_scratch->graded.rating = 3;
	fixture_scratch->graded.has_label = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->graded.label, sizeof fixture_scratch->graded.label),
	                   df_cs("review"));
	df_expect_bool_eq(t, true, df_holds_written(&fixture_scratch->graded, &fixture_scratch->md), "a rating and a label",
	                  __FILE__, __LINE__);
	fixture_scratch->graded.rating = 4;
	df_expect_bool_eq(t, false, df_holds_written(&fixture_scratch->graded, &fixture_scratch->md),
	                  "but not a rating changed since", __FILE__, __LINE__);
	df_metadata_edits_free(&fixture_scratch->graded);

	df_metadata_edits_init(&fixture_scratch->titled);
	fixture_scratch->titled.has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->titled.title, sizeof fixture_scratch->titled.title),
	                   df_cs("Holiday"));
	df_expect_bool_eq(t, false, df_holds_written(&fixture_scratch->titled, &fixture_scratch->md),
	                  "an edit it cannot compare is never taken as written", __FILE__, __LINE__);
	df_metadata_edits_free(&fixture_scratch->titled);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The write gate (#22, #123, #193, #209, #230, #231): a tag renamed in a file by a bulk change, as renaming a tag
// everywhere does, is read back from the file - the new name in place of the old and the tag beside it kept - with
// nothing left beside the file (#207). Undo puts its tags back as they were. On a network share, run with /test-temp.
static void should_rename_a_tag_in_bulk_and_undo_it(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t before_buf[DF_MESSAGE_CAP];
		recorded_results ran;
		uint8_t exp_buf[DF_MESSAGE_CAP];
		uint8_t got_buf[DF_MESSAGE_CAP];
		recorded_results undone;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-rename")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string path = bulk_folder_copy(&f, name, df_cs("item"),
	                                        dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));
	tag_file(t, path, df_cs("beach Keep"), df_string_empty());
	const dd_string before = tags_on(path,
	                                 dd_slice_of(fixture_scratch->before_buf, sizeof fixture_scratch->before_buf));

	df_array listing;
	df_array_init(&listing, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing);
	bulk_folder_open(&f);

	const df_bulk_change* const change = make_tag_change(t, (dd_view_string){&path, 1}, df_cs("beach"),
	                                                     df_cs("seaside"));
	bulk_folder_run(&f, change, &fixture_scratch->ran);
	df_bulk_change_release(change);

	df_expect_size_eq(t, 1, rec_count(&fixture_scratch->ran, DF_ITEM_SUCCESS), "written", __FILE__, __LINE__);
	df_expect_text_eq(t,
	                  tags_after(before, df_cs("beach"), df_cs("seaside"),
	                             dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
	                  tags_on(path, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "read back", __FILE__, __LINE__);
	df_array listing_after;
	df_array_init(&listing_after, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing_after);
	df_expect_bool_eq(t, true, string_arrays_equal(&listing_after, &listing), "nothing is left beside it", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change != NULL, "and Undo is offered", __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->ran);

	bulk_folder_undo(&f, &fixture_scratch->undone);
	df_expect_size_eq(t, 1, rec_count(&fixture_scratch->undone, DF_ITEM_SUCCESS), "put back", __FILE__, __LINE__);
	df_expect_text_eq(t, before, tags_on(path, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "as it was", __FILE__, __LINE__);
	bulk_folder_listing(t, &f, &listing_after);
	df_expect_bool_eq(t, true, string_arrays_equal(&listing_after, &listing), "still with nothing beside it", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change == NULL, "and Undo is spent", __FILE__, __LINE__);

	recorded_results_free(&fixture_scratch->undone);
	df_array_free(&listing_after);
	df_array_free(&listing);
	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// docs/product.md#undoing-a-bulk-change: an item changed since the change - its new tag taken off again - is skipped
// and listed, the rest put back; one given another tag since keeps it, as Undo takes off only what the change wrote.
static void should_undo_a_bulk_change_only_where_it_still_holds(dd_test* t)
{
	struct
	{
		uint8_t kept_buf[DF_PATH_CAP];
		uint8_t added_buf[DF_PATH_CAP];
		uint8_t changed_buf[DF_PATH_CAP];
		uint8_t before_buf[DF_MESSAGE_CAP];
		recorded_results ran;
		recorded_results undone;
		uint8_t exp_buf[DF_MESSAGE_CAP];
		uint8_t got_buf[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-undo-changed")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string kept = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("kept"),
	                                        dd_slice_of(fixture_scratch->kept_buf, sizeof fixture_scratch->kept_buf));
	const dd_string added_to = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("added-to"),
	                                            dd_slice_of(fixture_scratch->added_buf,
	                                                        sizeof fixture_scratch->added_buf));
	const dd_string changed = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("changed"),
	                                           dd_slice_of(fixture_scratch->changed_buf,
	                                                       sizeof fixture_scratch->changed_buf));

	const dd_string all_paths[3] = {kept, added_to, changed};
	for (size_t i = 0; i < 3; ++i)
	{
		tag_file(t, all_paths[i], df_cs("beach Keep"), df_string_empty());
	}
	const dd_string before = tags_on(kept,
	                                 dd_slice_of(fixture_scratch->before_buf, sizeof fixture_scratch->before_buf));
	bulk_folder_open(&f);

	const df_bulk_change* const change = make_tag_change(t, (dd_view_string){all_paths, 3}, df_cs("beach"),
	                                                     df_cs("seaside"));
	bulk_folder_run(&f, change, &fixture_scratch->ran);
	df_bulk_change_release(change);
	df_expect_size_eq(t, 3, rec_count(&fixture_scratch->ran, DF_ITEM_SUCCESS), "the change is written to all three",
	                  __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->ran);

	tag_file(t, added_to, df_cs("sunset"), df_string_empty());
	tag_file(t, changed, df_string_empty(), df_cs("seaside"));

	bulk_folder_undo(&f, &fixture_scratch->undone);
	df_expect_size_eq(t, 2, rec_count(&fixture_scratch->undone, DF_ITEM_SUCCESS), "two are put back", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, rec_count(&fixture_scratch->undone, DF_ITEM_IGNORE), "one is skipped", __FILE__, __LINE__);
	bool listed = false;
	const dd_string changed_name = sys_path_file_name(changed);
	for (size_t i = 0; i < fixture_scratch->undone.items.count; ++i)
	{
		const recorded_item* const it = (const recorded_item*)df_array_at(&fixture_scratch->undone.items, i);
		if (it->status == DF_ITEM_IGNORE && dd_string_eq(it->name, changed_name))
		{
			listed = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, listed, "the one changed since, listed", __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->undone);

	df_expect_text_eq(t, before, tags_on(kept, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "an item as the change left it is put back", __FILE__, __LINE__);
	df_expect_text_eq(t,
	                  tags_after(before, df_string_empty(), df_cs("sunset"),
	                             dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
	                  tags_on(added_to, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "keeping a tag added since", __FILE__, __LINE__);
	df_expect_text_eq(t,
	                  tags_after(before, df_cs("beach"), df_string_empty(),
	                             dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
	                  tags_on(changed, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "and the one changed since is left alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change == NULL, "nothing is left to undo", __FILE__, __LINE__);

	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An item changed after the change was reviewed, before it was written, is skipped rather than given a change made
// for what it held then: renaming a tag it no longer holds would only add the new one.
static void should_skip_an_item_changed_since_its_bulk_change_was_reviewed(dd_test* t)
{
	struct
	{
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		uint8_t before_buf[DF_MESSAGE_CAP];
		uint8_t exp_buf[DF_MESSAGE_CAP];
		uint8_t got_buf[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-reviewed")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string first = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("first"),
	                                         dd_slice_of(fixture_scratch->first_buf,
	                                                     sizeof fixture_scratch->first_buf));
	const dd_string second = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("second"),
	                                          dd_slice_of(fixture_scratch->second_buf,
	                                                      sizeof fixture_scratch->second_buf));
	tag_file(t, first, df_cs("beach"), df_string_empty());
	tag_file(t, second, df_cs("beach"), df_string_empty());
	const dd_string before = tags_on(second,
	                                 dd_slice_of(fixture_scratch->before_buf, sizeof fixture_scratch->before_buf));
	bulk_folder_open(&f);

	const dd_string paths[2] = {first, second};
	const df_bulk_change* const change = make_tag_change(t, (dd_view_string){paths, 2}, df_cs("beach"),
	                                                     df_cs("seaside"));
	tag_file(t, second, df_string_empty(), df_cs("beach"));

	recorded_results ran;
	bulk_folder_run(&f, change, &ran);
	df_bulk_change_release(change);
	df_expect_size_eq(t, 1, rec_count(&ran, DF_ITEM_SUCCESS), "the item as reviewed is written", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, rec_count(&ran, DF_ITEM_IGNORE), "the one changed since is skipped", __FILE__, __LINE__);
	recorded_results_free(&ran);

	df_expect_text_eq(t,
	                  tags_after(before, df_cs("beach"), df_string_empty(),
	                             dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
	                  tags_on(second, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "and not given the new name", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change != NULL && f.fx->state.bulk_change->items.count == 1,
	                  "Undo would put back only what was written", __FILE__, __LINE__);

	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Rename and move take a bulk change's items along, as they do the session's recent changes, so Undo finds them.
static void should_follow_a_bulk_changes_items_when_they_move(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t moved_buf[DF_PATH_CAP];
		uint8_t before_buf[DF_MESSAGE_CAP];
		recorded_results ran;
		recorded_results undone;
		uint8_t got_buf[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-moved")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string path = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("before"),
	                                        dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));
	tag_file(t, path, df_cs("beach"), df_string_empty());
	const dd_string before = tags_on(path,
	                                 dd_slice_of(fixture_scratch->before_buf, sizeof fixture_scratch->before_buf));
	bulk_folder_open(&f);

	const df_bulk_change* const change = make_tag_change(t, (dd_view_string){&path, 1}, df_cs("beach"),
	                                                     df_cs("seaside"));
	bulk_folder_run(&f, change, &fixture_scratch->ran);
	df_bulk_change_release(change);
	recorded_results_free(&fixture_scratch->ran);

	const dd_string moved = path_combine_file(f.folder, df_cs("after.jpg"),
	                                          dd_slice_of(fixture_scratch->moved_buf,
	                                                      sizeof fixture_scratch->moved_buf));
	df_expect_bool_eq(t, true, sys_path_rename(path, moved, NULL) == DD_OK, "the item is renamed", __FILE__, __LINE__);
	const dd_string interned_from = df_intern(path);
	const dd_string interned_to = df_intern(moved);
	df_view_state_move_changed_files(&f.fx->state, (dd_view_string){&interned_from, 1},
	                                 (dd_view_string){&interned_to, 1});
	df_expect_bool_eq(
		t, true,
		f.fx->state.bulk_change != NULL && f.fx->state.bulk_change->items.count > 0 &&
			dd_string_eq(((const df_bulk_change_item*)df_array_at(&f.fx->state.bulk_change->items, 0))->path, moved),
		"the change follows it", __FILE__, __LINE__);

	bulk_folder_undo(&f, &fixture_scratch->undone);
	df_expect_size_eq(t, 1, rec_count(&fixture_scratch->undone, DF_ITEM_SUCCESS), "Undo finds it where it went",
	                  __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->undone);

	df_expect_text_eq(t, before, tags_on(moved, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "and puts it back", __FILE__, __LINE__);

	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The write gate on storage that refuses a write (#211): a read-only file is refused before anything is written, and
// the file is as it was with nothing left beside it (#207). Windows refuses a write asked of it directly, too.
static void should_leave_a_read_only_file_as_it_was(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		recorded_results ran;
		df_files ff;
		df_metadata_edits edits;
		df_file_update_result res;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-read-only")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string path = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("locked"),
	                                        dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));
	tag_file(t, path, df_cs("beach"), df_string_empty());
	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(path, &bytes);
	df_array listing;
	df_array_init(&listing, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing);

	df_expect_bool_eq(t, true, sys_path_set_attributes(path, SYS_ATTR_READ_ONLY, NULL) == DD_OK,
	                  "the file is made read-only", __FILE__, __LINE__);
	bulk_folder_open(&f);

	const df_bulk_change* const change = make_tag_change(t, (dd_view_string){&path, 1}, df_cs("beach"),
	                                                     df_cs("seaside"));
	bulk_folder_run(&f, change, &fixture_scratch->ran);
	df_bulk_change_release(change);
	df_expect_size_eq(t, 0, rec_count(&fixture_scratch->ran, DF_ITEM_SUCCESS), "a bulk change to it is refused",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fixture_scratch->ran.ending[0] == '\0', "saying why", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change == NULL, "with nothing to undo", __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->ran);

	if (is_windows_platform())
	{
		if (DD_EXPECT_OK(t, df_files_init(&fixture_scratch->ff)))
		{
			df_metadata_edits_init(&fixture_scratch->edits);
			(void)df_tag_set_parse(&fixture_scratch->edits.remove_tags, df_cs("beach"));
			fixture_scratch->res = df_files_update_in_place(&fixture_scratch->ff, path, &fixture_scratch->edits, NULL,
			                                                NULL, false, df_string_empty(), NULL);
			df_metadata_edits_free(&fixture_scratch->edits);
			df_expect_bool_eq(t, false, df_file_op_result_success(&fixture_scratch->res.op),
			                  "a write asked of it directly fails", __FILE__, __LINE__);
			df_file_update_result_free(&fixture_scratch->res);
			df_files_free(&fixture_scratch->ff);
		}
	}

	df_array after_bytes;
	df_array_init(&after_bytes, 1);
	(void)df_test_read_file(path, &after_bytes);
	DD_EXPECT_BYTES(t, df_array_bytes(&bytes), df_array_bytes(&after_bytes));
	df_array_free(&after_bytes);
	df_array_free(&bytes);

	df_array listing_after;
	df_array_init(&listing_after, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing_after);
	df_expect_bool_eq(t, true, string_arrays_equal(&listing_after, &listing), "with nothing left beside it", __FILE__,
	                  __LINE__);
	df_array_free(&listing_after);
	df_array_free(&listing);

	(void)sys_path_set_attributes(path, 0, NULL);
	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A format Diffractor cannot write tags to is refused before anything is written, rather than half written.
static void should_refuse_a_bulk_change_to_a_format_that_cannot_hold_it(dd_test* t)
{
	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-unwritable")))
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = bulk_folder_copy(&f, df_cs("tagged.mkv"), df_cs("film"),
	                                        dd_slice_of(path_buf, sizeof path_buf));
	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(path, &bytes);
	df_array listing;
	df_array_init(&listing, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing);
	bulk_folder_open(&f);

	const df_bulk_change* const change = make_tag_change(t, (dd_view_string){&path, 1}, df_cs("beach"),
	                                                     df_cs("seaside"));
	recorded_results ran;
	bulk_folder_run(&f, change, &ran);
	df_bulk_change_release(change);
	df_expect_size_eq(t, 0, rec_count(&ran, DF_ITEM_SUCCESS), "the change is refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, ran.ending[0] == '\0', "saying why", __FILE__, __LINE__);
	recorded_results_free(&ran);

	df_array after_bytes;
	df_array_init(&after_bytes, 1);
	(void)df_test_read_file(path, &after_bytes);
	DD_EXPECT_BYTES(t, df_array_bytes(&bytes), df_array_bytes(&after_bytes));
	df_array_free(&after_bytes);
	df_array_free(&bytes);

	df_array listing_after;
	df_array_init(&listing_after, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing_after);
	df_expect_bool_eq(t, true, string_arrays_equal(&listing_after, &listing), "with nothing left beside it", __FILE__,
	                  __LINE__);
	df_array_free(&listing_after);
	df_array_free(&listing);
	bulk_folder_free(&f);
}

// One file written again and again, each change read back as soon as it is written: a later write never waits for
// another try (#211), and the last change is the one Undo puts back.
static void should_write_one_file_again_and_again(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t before_buf[DF_MESSAGE_CAP];
		uint8_t cur_buf[DF_MESSAGE_CAP];
		uint8_t exp_buf[DF_MESSAGE_CAP];
		uint8_t got_buf[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-again")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string path = bulk_folder_copy(&f, df_cs("IMG_0096.JPG"), df_cs("again"),
	                                        dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));
	tag_file(t, path, df_cs("first"), df_string_empty());
	const dd_string before = tags_on(path,
	                                 dd_slice_of(fixture_scratch->before_buf, sizeof fixture_scratch->before_buf));
	df_array listing;
	df_array_init(&listing, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing);
	bulk_folder_open(&f);

	dd_string held = df_cs("first");
	const dd_string steps[3] = {DD_STR("second"), DD_STR("third"), DD_STR("fourth")};
	for (size_t i = 0; i < 3; ++i)
	{
		const dd_string next = steps[i];
		const dd_string expected = tags_after(tags_on(path, dd_slice_of(fixture_scratch->cur_buf,
		                                                                sizeof fixture_scratch->cur_buf)),
		                                      held, next,
		                                      dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf));
		const df_bulk_change* const change = make_tag_change(t, (dd_view_string){&path, 1}, held, next);
		recorded_results ran;
		bulk_folder_run(&f, change, &ran);
		df_bulk_change_release(change);
		df_expect_size_eq(t, 1, rec_count(&ran, DF_ITEM_SUCCESS), "written at once", __FILE__, __LINE__);
		recorded_results_free(&ran);
		df_expect_text_eq(t, expected,
		                  tags_on(path, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
		                  "read back", __FILE__, __LINE__);
		held = next;
	}

	df_array listing_after;
	df_array_init(&listing_after, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing_after);
	df_expect_bool_eq(t, true, string_arrays_equal(&listing_after, &listing), "nothing is left beside the file",
	                  __FILE__, __LINE__);
	df_array_free(&listing_after);
	df_array_free(&listing);

	recorded_results undone;
	bulk_folder_undo(&f, &undone);
	recorded_results_free(&undone);
	df_expect_text_eq(t,
	                  tags_after(before, df_cs("first"), df_cs("third"),
	                             dd_slice_of(fixture_scratch->exp_buf, sizeof fixture_scratch->exp_buf)),
	                  tags_on(path, dd_slice_of(fixture_scratch->got_buf, sizeof fixture_scratch->got_buf)),
	                  "Undo puts back the last change alone", __FILE__, __LINE__);

	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The place a file holds, read from it and its sidecar rather than any index; none where it holds none.
static df_gps coordinate_on(dd_string path)
{
	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return df_gps_empty();
	}
	uint8_t xmp_buf[DF_PATH_CAP];
	df_item_metadata md = df_item_metadata_empty();
	const bool ok = df_read_current_metadata(&ff, path,
	                                         df_detect_xmp_sidecar(path, dd_slice_of(xmp_buf, sizeof xmp_buf)), &md);
	df_files_free(&ff);
	return ok ? md.coordinate : df_gps_empty();
}

static bool date_nearby_photo(void* ctx, df_index_folder* clone, df_index_file* file)
{
	(void)clone;
	const int32_t minute = *(const int32_t*)ctx;
	file->has_metadata = true;
	file->metadata = df_item_metadata_empty();
	df_date_pack_add(&file->metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2019, 7, 3, 10, minute, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	if (minute == 0)
	{
		file->metadata.coordinate = df_gps_make(40.75, 14.48);
	}
	return true;
}

// A deferred placement used to check the previous bulk change and query the index before the write finished.
static void should_finish_partial_nearby_placement(dd_test* t)
{
	bulk_folder f;
	if (!DD_EXPECT(t, bulk_folder_init(t, &f, df_cs("nearby-review"))))
	{
		return;
	}
	uint8_t buf[DF_PATH_CAP];
	const dd_slice_u8 path = dd_slice_of(buf, sizeof buf);
	const dd_string source = df_intern(bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("source"), path));
	const dd_string first = df_intern(bulk_folder_copy(&f, df_cs("IMG_9340.JPG"), df_cs("first"), path));
	const dd_string second = df_intern(bulk_folder_copy(&f, df_cs("IMG_9340.JPG"), df_cs("second"), path));
	const dd_string moved = df_intern(path_combine_file(f.folder, df_cs("moved.jpg"), path));
	bulk_folder_open(&f);
	const dd_string photos[] = {source, first, second};
	for (int32_t i = 0; i < 3; ++i)
	{
		DD_EXPECT(t, df_index_items_update_file(&f.fx->index.items, photos[i], date_nearby_photo, &i, false));
	}
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_view_state* vs = &f.fx->state;
	df_locate_view_reset();
	vs->view_mode = DF_VIEW_TYPE_LOCATE;
	df_view_state_select_all(vs);
	df_view_state_update_selection(vs);
	df_view_locate_ops.activate(vs, (ld_size){400, 300});
	df_locate_view_review_nearby();
	(void)df_async_drain(1024);
	df_expect_size_eq(t, 2, df_locate_view_tick_all_for_tests(), "two targets", __FILE__, __LINE__);
	DD_EXPECT_OK(t, sys_path_rename(second, moved, NULL));
	DD_EXPECT(t, df_locate_view_run());
	DD_EXPECT(t, !df_locate_view_can_run() && !df_locate_view_can_undo_nearby());
	DD_EXPECT(t, !df_locate_view_run());
	DD_EXPECT(t, !df_locate_view_finds_nearby_for_tests());
	(void)df_async_drain(1024);
	DD_EXPECT(t, df_locate_view_can_undo_nearby());
	DD_EXPECT(t, vs->bulk_change != NULL && vs->bulk_change->items.count == 1);
	/* The missing target may also have disappeared from the index by now. */
	DD_EXPECT(t, !df_locate_view_finds_nearby_for_tests() && df_locate_view_tick_all_for_tests() < 2);
	DD_EXPECT(t, df_gps_equal(coordinate_on(first), df_gps_make(40.75, 14.48)));
	DD_EXPECT(t, !df_gps_is_valid(coordinate_on(moved)));
	DD_EXPECT_OK(t, sys_path_rename(moved, second, NULL));
	DD_EXPECT_OK(t, sys_path_rename(first, moved, NULL));
	df_locate_view_undo_nearby();
	(void)df_async_drain(1024);
	DD_EXPECT(t, df_locate_view_can_undo_nearby());
	DD_EXPECT_OK(t, sys_path_rename(moved, first, NULL));
	df_locate_view_undo_nearby();
	DD_EXPECT(t, !df_locate_view_can_undo_nearby() && !df_locate_view_finds_nearby_for_tests());
	(void)df_async_drain(1024);
	DD_EXPECT(t, vs->bulk_change == NULL && !df_locate_view_can_undo_nearby());
	DD_EXPECT(t, !df_gps_is_valid(coordinate_on(first)) && !df_gps_is_valid(coordinate_on(second)));
	DD_EXPECT(t, df_gps_is_valid(coordinate_on(source)));
	df_view_locate_ops.deactivate(vs);
	df_locate_view_reset();
	bulk_folder_free(&f);
}

// docs/locations.md#places-from-nearby-photos: the groups ticked in Places from nearby photos are written as one bulk
// change, each item read again just before - one without a place takes its group's, one given a place since the review
// keeps its own - and Undo takes out exactly the places it wrote: from a photo's own EXIF as well as its packet, where
// the place would otherwise outlast the undo.
static void should_place_items_from_a_nearby_photo_and_undo_it(dd_test* t, dd_string name)
{
	struct
	{
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		uint8_t placed_buf[DF_PATH_CAP];
		uint8_t pompei_buf[DF_PATH_CAP];
		df_location_suggestion group;
		recorded_results ran;
		recorded_results undone;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	bulk_folder f;
	if (!bulk_folder_init(t, &f, df_cs("bulk-nearby")))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string first = bulk_folder_copy(&f, name, df_cs("first"),
	                                         dd_slice_of(fixture_scratch->first_buf,
	                                                     sizeof fixture_scratch->first_buf));
	const dd_string second = bulk_folder_copy(&f, name, df_cs("second"),
	                                          dd_slice_of(fixture_scratch->second_buf,
	                                                      sizeof fixture_scratch->second_buf));
	const dd_string placed_since = bulk_folder_copy(&f, df_cs("Test.jpg"), df_cs("placed-since"),
	                                                dd_slice_of(fixture_scratch->placed_buf,
	                                                            sizeof fixture_scratch->placed_buf));
	const df_gps own = coordinate_on(placed_since);

	df_array listing;
	df_array_init(&listing, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing);
	df_expect_bool_eq(t, false, df_gps_is_valid(coordinate_on(first)), "an item without a place", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_gps_is_valid(own), "and one with a place of its own", __FILE__, __LINE__);
	bulk_folder_open(&f);

	df_location_suggestion_init(&fixture_scratch->group);
	fixture_scratch->group.located.created = make_date(2019, 7, 3, 10, 0, 0);
	fixture_scratch->group.located.coordinate = df_gps_make(40.75, 14.48);
	fixture_scratch->group.located.path = df_intern(
		path_combine_file(f.folder, df_cs("pompei.jpg"),
	                      dd_slice_of(fixture_scratch->pompei_buf, sizeof fixture_scratch->pompei_buf)));
	const dd_string group_paths[3] = {first, second, placed_since};
	for (size_t i = 0; i < 3; ++i)
	{
		df_unplaced_item* const item = (df_unplaced_item*)df_array_push(&fixture_scratch->group.items);
		if (item != NULL)
		{
			item->path = df_intern(group_paths[i]);
			item->created = make_date(2019, 7, 3, 10, 5, 0);
			item->gap_s = 300;
		}
	}

	const df_bulk_change* const change = df_nearby_places_change(
		(df_location_suggestion_view){&fixture_scratch->group, 1});
	df_location_suggestion_free(&fixture_scratch->group);
	bulk_folder_run(&f, change, &fixture_scratch->ran);
	df_bulk_change_release(change);

	df_expect_size_eq(t, 2, rec_count(&fixture_scratch->ran, DF_ITEM_SUCCESS), "the items without a place are placed",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 1, rec_count(&fixture_scratch->ran, DF_ITEM_IGNORE), "the one with a place is skipped",
	                  __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->ran);

	df_expect_bool_eq(t, true, df_gps_distance_km(coordinate_on(first), df_gps_make(40.75, 14.48)) < 0.1,
	                  "the group's place is read back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_gps_distance_km(coordinate_on(second), df_gps_make(40.75, 14.48)) < 0.1,
	                  "the group's place is read back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_gps_distance_km(coordinate_on(placed_since), own) < 0.001, "the place it had is kept",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change != NULL && f.fx->state.bulk_change->items.count == 2,
	                  "Undo would take out only what was written", __FILE__, __LINE__);

	bulk_folder_undo(&f, &fixture_scratch->undone);
	df_expect_size_eq(t, 2, rec_count(&fixture_scratch->undone, DF_ITEM_SUCCESS), "put back", __FILE__, __LINE__);
	recorded_results_free(&fixture_scratch->undone);

	df_expect_bool_eq(t, false, df_gps_is_valid(coordinate_on(first)), "the place written is taken out", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_gps_is_valid(coordinate_on(second)), "the place written is taken out", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_gps_distance_km(coordinate_on(placed_since), own) < 0.001,
	                  "and a place it never wrote is left", __FILE__, __LINE__);

	df_array listing_after;
	df_array_init(&listing_after, sizeof(dd_string));
	bulk_folder_listing(t, &f, &listing_after);
	df_expect_bool_eq(t, true, string_arrays_equal(&listing_after, &listing), "nothing is left beside the files",
	                  __FILE__, __LINE__);
	df_array_free(&listing_after);
	df_array_free(&listing);
	df_expect_bool_eq(t, true, f.fx->state.bulk_change == NULL, "and Undo is spent", __FILE__, __LINE__);

	bulk_folder_free(&f);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Parameterized case wrappers ----------------------------------------------------------------------------- */

static void case_lossless_gizmo_mp4(dd_test* t)
{
	df_av_edits edits;
	memset(&edits, 0, sizeof edits);
	edits.remove_audio = true;
	should_keep_metadata_through_a_lossless_edit(t, df_cs("gizmo.mp4"), &edits);
}

static void case_lossless_ipod_mov(dd_test* t)
{
	df_av_edits edits;
	memset(&edits, 0, sizeof edits);
	edits.quarter_turns = 1;
	should_keep_metadata_through_a_lossless_edit(t, df_cs("ipod.mov"), &edits);
}

static void case_lossless_colorblind_mp3(dd_test* t)
{
	df_av_edits edits;
	memset(&edits, 0, sizeof edits);
	edits.start = 1.0;
	edits.end = 3.0;
	should_keep_metadata_through_a_lossless_edit(t, df_cs("Colorblind.mp3"), &edits);
}

static void case_update_metadata_byzantium(dd_test* t)
{
	should_update_metadata(t, df_cs("Byzantium.avi"));
}

static void case_update_location_byzantium(dd_test* t)
{
	should_update_location(t, df_cs("Byzantium.avi"));
}

static void case_update_rating_byzantium(dd_test* t)
{
	should_update_rating(t, df_cs("Byzantium.avi"));
}

static void case_update_label_byzantium(dd_test* t)
{
	should_update_label(t, df_cs("Byzantium.avi"));
}

static void case_update_tags_byzantium(dd_test* t)
{
	should_add_remove_tags(t, df_cs("Byzantium.avi"));
}

static void case_update_metadata_cherrys(dd_test* t)
{
	should_update_metadata(t, df_cs("cherrys.psd"));
}

static void case_update_location_cherrys(dd_test* t)
{
	should_update_location(t, df_cs("cherrys.psd"));
}

static void case_update_rating_cherrys(dd_test* t)
{
	should_update_rating(t, df_cs("cherrys.psd"));
}

static void case_update_label_cherrys(dd_test* t)
{
	should_update_label(t, df_cs("cherrys.psd"));
}

static void case_update_tags_cherrys(dd_test* t)
{
	should_add_remove_tags(t, df_cs("cherrys.psd"));
}

static void case_update_metadata_colorblind(dd_test* t)
{
	should_update_metadata(t, df_cs("Colorblind.mp3"));
}

static void case_update_location_colorblind(dd_test* t)
{
	should_update_location(t, df_cs("Colorblind.mp3"));
}

static void case_update_rating_colorblind(dd_test* t)
{
	should_update_rating(t, df_cs("Colorblind.mp3"));
}

static void case_update_label_colorblind(dd_test* t)
{
	should_update_label(t, df_cs("Colorblind.mp3"));
}

static void case_update_tags_colorblind(dd_test* t)
{
	should_add_remove_tags(t, df_cs("Colorblind.mp3"));
}

static void case_update_metadata_engine(dd_test* t)
{
	should_update_metadata(t, df_cs("engine.png"));
}

static void case_update_location_engine(dd_test* t)
{
	should_update_location(t, df_cs("engine.png"));
}

static void case_update_rating_engine(dd_test* t)
{
	should_update_rating(t, df_cs("engine.png"));
}

static void case_update_label_engine(dd_test* t)
{
	should_update_label(t, df_cs("engine.png"));
}

static void case_update_tags_engine(dd_test* t)
{
	should_add_remove_tags(t, df_cs("engine.png"));
}

static void case_update_metadata_gen_asf(dd_test* t)
{
	should_update_metadata(t, df_cs("gen.asf"));
}

static void case_update_location_gen_asf(dd_test* t)
{
	should_update_location(t, df_cs("gen.asf"));
}

static void case_update_rating_gen_asf(dd_test* t)
{
	should_update_rating(t, df_cs("gen.asf"));
}

static void case_update_label_gen_asf(dd_test* t)
{
	should_update_label(t, df_cs("gen.asf"));
}

static void case_update_tags_gen_asf(dd_test* t)
{
	should_add_remove_tags(t, df_cs("gen.asf"));
}

static void case_update_metadata_gen_flv(dd_test* t)
{
	should_update_metadata(t, df_cs("gen.flv"));
}

static void case_update_location_gen_flv(dd_test* t)
{
	should_update_location(t, df_cs("gen.flv"));
}

static void case_update_rating_gen_flv(dd_test* t)
{
	should_update_rating(t, df_cs("gen.flv"));
}

static void case_update_label_gen_flv(dd_test* t)
{
	should_update_label(t, df_cs("gen.flv"));
}

static void case_update_tags_gen_flv(dd_test* t)
{
	should_add_remove_tags(t, df_cs("gen.flv"));
}

static void case_update_metadata_gen_mpg(dd_test* t)
{
	should_update_metadata(t, df_cs("gen.mpg"));
}

static void case_update_location_gen_mpg(dd_test* t)
{
	should_update_location(t, df_cs("gen.mpg"));
}

static void case_update_rating_gen_mpg(dd_test* t)
{
	should_update_rating(t, df_cs("gen.mpg"));
}

static void case_update_label_gen_mpg(dd_test* t)
{
	should_update_label(t, df_cs("gen.mpg"));
}

static void case_update_tags_gen_mpg(dd_test* t)
{
	should_add_remove_tags(t, df_cs("gen.mpg"));
}

static void case_update_metadata_gen_wav(dd_test* t)
{
	should_update_metadata(t, df_cs("gen.wav"));
}

static void case_update_location_gen_wav(dd_test* t)
{
	should_update_location(t, df_cs("gen.wav"));
}

static void case_update_rating_gen_wav(dd_test* t)
{
	should_update_rating(t, df_cs("gen.wav"));
}

static void case_update_label_gen_wav(dd_test* t)
{
	should_update_label(t, df_cs("gen.wav"));
}

static void case_update_tags_gen_wav(dd_test* t)
{
	should_add_remove_tags(t, df_cs("gen.wav"));
}

static void case_update_metadata_gen_wmv(dd_test* t)
{
	should_update_metadata(t, df_cs("gen.wmv"));
}

static void case_update_location_gen_wmv(dd_test* t)
{
	should_update_location(t, df_cs("gen.wmv"));
}

static void case_update_rating_gen_wmv(dd_test* t)
{
	should_update_rating(t, df_cs("gen.wmv"));
}

static void case_update_label_gen_wmv(dd_test* t)
{
	should_update_label(t, df_cs("gen.wmv"));
}

static void case_update_tags_gen_wmv(dd_test* t)
{
	should_add_remove_tags(t, df_cs("gen.wmv"));
}

static void case_update_metadata_gherkin(dd_test* t)
{
	should_update_metadata(t, df_cs("Gherkin.CR2"));
}

static void case_update_location_gherkin(dd_test* t)
{
	should_update_location(t, df_cs("Gherkin.CR2"));
}

static void case_update_rating_gherkin(dd_test* t)
{
	should_update_rating(t, df_cs("Gherkin.CR2"));
}

static void case_update_label_gherkin(dd_test* t)
{
	should_update_label(t, df_cs("Gherkin.CR2"));
}

static void case_update_tags_gherkin(dd_test* t)
{
	should_add_remove_tags(t, df_cs("Gherkin.CR2"));
}

static void case_update_metadata_gizmo(dd_test* t)
{
	should_update_metadata(t, df_cs("gizmo.mp4"));
}

static void case_update_location_gizmo(dd_test* t)
{
	should_update_location(t, df_cs("gizmo.mp4"));
}

static void case_update_rating_gizmo(dd_test* t)
{
	should_update_rating(t, df_cs("gizmo.mp4"));
}

static void case_update_label_gizmo(dd_test* t)
{
	should_update_label(t, df_cs("gizmo.mp4"));
}

static void case_update_tags_gizmo(dd_test* t)
{
	should_add_remove_tags(t, df_cs("gizmo.mp4"));
}

static void case_update_metadata_img_0096(dd_test* t)
{
	should_update_metadata(t, df_cs("IMG_0096.JPG"));
}

static void case_update_location_img_0096(dd_test* t)
{
	should_update_location(t, df_cs("IMG_0096.JPG"));
}

static void case_update_rating_img_0096(dd_test* t)
{
	should_update_rating(t, df_cs("IMG_0096.JPG"));
}

static void case_update_label_img_0096(dd_test* t)
{
	should_update_label(t, df_cs("IMG_0096.JPG"));
}

static void case_update_tags_img_0096(dd_test* t)
{
	should_add_remove_tags(t, df_cs("IMG_0096.JPG"));
}

static void case_update_metadata_cmyk(dd_test* t)
{
	should_update_metadata(t, df_cs("cmyk.jpg"));
}

static void case_update_location_cmyk(dd_test* t)
{
	should_update_location(t, df_cs("cmyk.jpg"));
}

static void case_update_rating_cmyk(dd_test* t)
{
	should_update_rating(t, df_cs("cmyk.jpg"));
}

static void case_update_label_cmyk(dd_test* t)
{
	should_update_label(t, df_cs("cmyk.jpg"));
}

static void case_update_tags_cmyk(dd_test* t)
{
	should_add_remove_tags(t, df_cs("cmyk.jpg"));
}

static void case_update_metadata_ipod(dd_test* t)
{
	should_update_metadata(t, df_cs("ipod.mov"));
}

static void case_update_location_ipod(dd_test* t)
{
	should_update_location(t, df_cs("ipod.mov"));
}

static void case_update_rating_ipod(dd_test* t)
{
	should_update_rating(t, df_cs("ipod.mov"));
}

static void case_update_label_ipod(dd_test* t)
{
	should_update_label(t, df_cs("ipod.mov"));
}

static void case_update_tags_ipod(dd_test* t)
{
	should_add_remove_tags(t, df_cs("ipod.mov"));
}

static void case_update_metadata_jello(dd_test* t)
{
	should_update_metadata(t, df_cs("jello.tif"));
}

static void case_update_location_jello(dd_test* t)
{
	should_update_location(t, df_cs("jello.tif"));
}

static void case_update_rating_jello(dd_test* t)
{
	should_update_rating(t, df_cs("jello.tif"));
}

static void case_update_label_jello(dd_test* t)
{
	should_update_label(t, df_cs("jello.tif"));
}

static void case_update_tags_jello(dd_test* t)
{
	should_add_remove_tags(t, df_cs("jello.tif"));
}

static void case_update_metadata_stpauls(dd_test* t)
{
	should_update_metadata(t, df_cs("StPauls.MOV"));
}

static void case_update_location_stpauls(dd_test* t)
{
	should_update_location(t, df_cs("StPauls.MOV"));
}

static void case_update_rating_stpauls(dd_test* t)
{
	should_update_rating(t, df_cs("StPauls.MOV"));
}

static void case_update_label_stpauls(dd_test* t)
{
	should_update_label(t, df_cs("StPauls.MOV"));
}

static void case_update_tags_stpauls(dd_test* t)
{
	should_add_remove_tags(t, df_cs("StPauls.MOV"));
}

static void case_update_metadata_test_jpg(dd_test* t)
{
	should_update_metadata(t, df_cs("Test.jpg"));
}

static void case_update_location_test_jpg(dd_test* t)
{
	should_update_location(t, df_cs("Test.jpg"));
}

static void case_update_rating_test_jpg(dd_test* t)
{
	should_update_rating(t, df_cs("Test.jpg"));
}

static void case_update_label_test_jpg(dd_test* t)
{
	should_update_label(t, df_cs("Test.jpg"));
}

static void case_update_tags_test_jpg(dd_test* t)
{
	should_add_remove_tags(t, df_cs("Test.jpg"));
}

static void case_update_metadata_tuesday(dd_test* t)
{
	should_update_metadata(t, df_cs("tuesday.gif"));
}

static void case_update_location_tuesday(dd_test* t)
{
	should_update_location(t, df_cs("tuesday.gif"));
}

static void case_update_rating_tuesday(dd_test* t)
{
	should_update_rating(t, df_cs("tuesday.gif"));
}

static void case_update_label_tuesday(dd_test* t)
{
	should_update_label(t, df_cs("tuesday.gif"));
}

static void case_update_tags_tuesday(dd_test* t)
{
	should_add_remove_tags(t, df_cs("tuesday.gif"));
}

static void case_update_metadata_lake(dd_test* t)
{
	should_update_metadata(t, df_cs("lake.webp"));
}

static void case_update_location_lake(dd_test* t)
{
	should_update_location(t, df_cs("lake.webp"));
}

static void case_update_rating_lake(dd_test* t)
{
	should_update_rating(t, df_cs("lake.webp"));
}

static void case_update_label_lake(dd_test* t)
{
	should_update_label(t, df_cs("lake.webp"));
}

static void case_update_tags_lake(dd_test* t)
{
	should_add_remove_tags(t, df_cs("lake.webp"));
}

static void case_update_metadata_melnik(dd_test* t)
{
	should_update_metadata(t, df_cs("melnik.heic"));
}

static void case_update_location_melnik(dd_test* t)
{
	should_update_location(t, df_cs("melnik.heic"));
}

static void case_update_rating_melnik(dd_test* t)
{
	should_update_rating(t, df_cs("melnik.heic"));
}

static void case_update_label_melnik(dd_test* t)
{
	should_update_label(t, df_cs("melnik.heic"));
}

static void case_update_tags_melnik(dd_test* t)
{
	should_add_remove_tags(t, df_cs("melnik.heic"));
}

static void case_update_metadata_hato(dd_test* t)
{
	should_update_metadata(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_update_location_hato(dd_test* t)
{
	should_update_location(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_update_rating_hato(dd_test* t)
{
	should_update_rating(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_update_label_hato(dd_test* t)
{
	should_update_label(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_update_tags_hato(dd_test* t)
{
	should_add_remove_tags(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_write_packets_engine(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("engine.png"));
}

static void case_write_packets_tuesday(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("tuesday.gif"));
}

static void case_write_packets_lake(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("lake.webp"));
}

static void case_write_packets_test_jpg(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("Test.jpg"));
}

static void case_write_packets_jello(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("jello.tif"));
}

static void case_write_packets_cherrys(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("cherrys.psd"));
}

static void case_write_packets_gizmo(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("gizmo.mp4"));
}

static void case_write_packets_ipod(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("ipod.mov"));
}

static void case_write_packets_stpauls(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("StPauls.MOV"));
}

static void case_write_packets_gen_asf(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("gen.asf"));
}

static void case_write_packets_gen_wmv(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("gen.wmv"));
}

static void case_write_packets_byzantium(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("Byzantium.avi"));
}

static void case_write_packets_gen_wav(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("gen.wav"));
}

static void case_write_packets_colorblind(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("Colorblind.mp3"));
}

static void case_write_packets_gen_flv(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("gen.flv"));
}

static void case_write_packets_melnik(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("melnik.heic"));
}

static void case_write_packets_hato(dd_test* t)
{
	should_write_packets_with_libfiles(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_rate_tag_heic(dd_test* t)
{
	should_rate_and_tag_a_heif(t, df_cs("melnik.heic"));
}

static void case_rate_tag_avif(dd_test* t)
{
	should_rate_and_tag_a_heif(t, df_cs("hato.profile0.10bpc.yuv420.avif"));
}

static void case_sidecar_jpx(dd_test* t)
{
	should_write_a_sidecar_for_an_image_without_a_writer(t, df_cs(".jpx"));
}

static void case_sidecar_wbmp(dd_test* t)
{
	should_write_a_sidecar_for_an_image_without_a_writer(t, df_cs(".wbmp"));
}

static void case_edit_video_gizmo(dd_test* t)
{
	should_edit_video_metadata_in_place(t, df_cs("gizmo.mp4"));
}

static void case_edit_video_ipod(dd_test* t)
{
	should_edit_video_metadata_in_place(t, df_cs("ipod.mov"));
}

static void case_edit_video_gen_asf(dd_test* t)
{
	should_edit_video_metadata_in_place(t, df_cs("gen.asf"));
}

static void case_inject_video_indy(dd_test* t)
{
	should_inject_video_metadata_in_place(t, df_cs("indy.mp4"));
}

static void case_inject_video_anamorphic(dd_test* t)
{
	should_inject_video_metadata_in_place(t, df_cs("anamorphic.mp4"));
}

static void case_patch_test_jpg(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("Test.jpg"));
}

static void case_patch_engine(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("engine.png"));
}

static void case_patch_tuesday(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("tuesday.gif"));
}

static void case_patch_lake(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("lake.webp"));
}

static void case_patch_small_tif(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("Small.tif"));
}

static void case_patch_cherrys(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("cherrys.psd"));
}

static void case_patch_colorblind(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("Colorblind.mp3"));
}

static void case_patch_gen_wav(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("gen.wav"));
}

static void case_patch_byzantium(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("Byzantium.avi"));
}

static void case_patch_gen_flv(dd_test* t)
{
	should_patch_a_metadata_edit_that_fits(t, df_cs("gen.flv"));
}

static void case_bulk_rename_test_jpg(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("Test.jpg"));
}

static void case_bulk_rename_melnik(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("melnik.heic"));
}

static void case_bulk_rename_engine(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("engine.png"));
}

static void case_bulk_rename_gizmo(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("gizmo.mp4"));
}

static void case_bulk_rename_ipod(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("ipod.mov"));
}

static void case_bulk_rename_gen_wmv(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("gen.wmv"));
}

static void case_bulk_rename_gen_flv(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("gen.flv"));
}

static void case_bulk_rename_colorblind(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("Colorblind.mp3"));
}

static void case_bulk_rename_gherkin(dd_test* t)
{
	should_rename_a_tag_in_bulk_and_undo_it(t, df_cs("Gherkin.CR2"));
}

static void case_bulk_place_img_9340(dd_test* t)
{
	should_place_items_from_a_nearby_photo_and_undo_it(t, df_cs("IMG_9340.JPG"));
}

static void case_bulk_place_engine(dd_test* t)
{
	should_place_items_from_a_nearby_photo_and_undo_it(t, df_cs("engine.png"));
}

static void case_bulk_place_gizmo(dd_test* t)
{
	should_place_items_from_a_nearby_photo_and_undo_it(t, df_cs("gizmo.mp4"));
}

static void case_bulk_place_gherkin(dd_test* t)
{
	should_place_items_from_a_nearby_photo_and_undo_it(t, df_cs("Gherkin.CR2"));
}

static void case_mp4_xtra_gizmo(dd_test* t)
{
	should_read_mp4_xtra_metadata(t, df_cs("gizmo.mp4"), df_cs("xTag1"));
}

static void case_mp4_xtra_ipod(dd_test* t)
{
	should_read_mp4_xtra_metadata(t, df_cs("ipod.mov"), df_cs("ipad"));
}

static void case_win_tags_gizmo(dd_test* t)
{
	should_write_windows_tags_via_xmp(t, df_cs("gizmo.mp4"));
}

static void case_win_tags_ipod(dd_test* t)
{
	should_write_windows_tags_via_xmp(t, df_cs("ipod.mov"));
}

static void case_win_tags_gen_wmv(dd_test* t)
{
	should_write_windows_tags_via_xmp(t, df_cs("gen.wmv"));
}

static void case_shell_tags_gizmo(dd_test* t)
{
	should_roundtrip_windows_shell_tags(t, df_cs("gizmo.mp4"));
}

static void case_shell_tags_ipod(dd_test* t)
{
	should_roundtrip_windows_shell_tags(t, df_cs("ipod.mov"));
}

static void case_shell_tags_gen_wmv(dd_test* t)
{
	should_roundtrip_windows_shell_tags(t, df_cs("gen.wmv"));
}

static void case_shell_tags_gen_asf(dd_test* t)
{
	should_roundtrip_windows_shell_tags(t, df_cs("gen.asf"));
}

static void case_show_win_test_jpg(dd_test* t)
{
	should_show_windows_the_metadata_written_to_a_photo(t, df_cs("Test.jpg"));
}

static void case_read_win_test_jpg(dd_test* t)
{
	should_read_the_metadata_windows_writes_to_a_photo(t, df_cs("Test.jpg"));
}

static void case_show_win_small_tif(dd_test* t)
{
	should_show_windows_the_metadata_written_to_a_photo(t, df_cs("Small.tif"));
}

static void case_read_win_small_tif(dd_test* t)
{
	should_read_the_metadata_windows_writes_to_a_photo(t, df_cs("Small.tif"));
}

static void case_unsupported_shell_byzantium(dd_test* t)
{
	should_handle_unsupported_shell_tags(t, df_cs("Byzantium.avi"));
}

static void case_unsupported_shell_gen_mpg(dd_test* t)
{
	should_handle_unsupported_shell_tags(t, df_cs("gen.mpg"));
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case media_edit_cases[] = {
	// Lossless audio and video edits
	{"Should keep metadata through a lossless edit gizmo.mp4", case_lossless_gizmo_mp4},
	{"Should keep metadata through a lossless edit ipod.mov", case_lossless_ipod_mov},
	{"Should keep metadata through a lossless edit Colorblind.mp3", case_lossless_colorblind_mp3},

	// Modify media
	{"Should update metadata Byzantium.avi", case_update_metadata_byzantium},
	{"Should update location Byzantium.avi", case_update_location_byzantium},
	{"Should update rating Byzantium.avi", case_update_rating_byzantium},
	{"Should update label Byzantium.avi", case_update_label_byzantium},
	{"Should update tags Byzantium.avi", case_update_tags_byzantium},
	{"Should update metadata cherrys.psd", case_update_metadata_cherrys},
	{"Should update location cherrys.psd", case_update_location_cherrys},
	{"Should update rating cherrys.psd", case_update_rating_cherrys},
	{"Should update label cherrys.psd", case_update_label_cherrys},
	{"Should update tags cherrys.psd", case_update_tags_cherrys},
	{"Should update metadata Colorblind.mp3", case_update_metadata_colorblind},
	{"Should update location Colorblind.mp3", case_update_location_colorblind},
	{"Should update rating Colorblind.mp3", case_update_rating_colorblind},
	{"Should update label Colorblind.mp3", case_update_label_colorblind},
	{"Should update tags Colorblind.mp3", case_update_tags_colorblind},
	{"Should update metadata engine.png", case_update_metadata_engine},
	{"Should update location engine.png", case_update_location_engine},
	{"Should update rating engine.png", case_update_rating_engine},
	{"Should update label engine.png", case_update_label_engine},
	{"Should update tags engine.png", case_update_tags_engine},
	{"Should update metadata gen.asf", case_update_metadata_gen_asf},
	{"Should update location gen.asf", case_update_location_gen_asf},
	{"Should update rating gen.asf", case_update_rating_gen_asf},
	{"Should update label gen.asf", case_update_label_gen_asf},
	{"Should update tags gen.asf", case_update_tags_gen_asf},
	{"Should update metadata gen.flv", case_update_metadata_gen_flv},
	{"Should update location gen.flv", case_update_location_gen_flv},
	{"Should update rating gen.flv", case_update_rating_gen_flv},
	{"Should update label gen.flv", case_update_label_gen_flv},
	{"Should update tags gen.flv", case_update_tags_gen_flv},
	{"Should update metadata gen.mpg", case_update_metadata_gen_mpg},
	{"Should update location gen.mpg", case_update_location_gen_mpg},
	{"Should update rating gen.mpg", case_update_rating_gen_mpg},
	{"Should update label gen.mpg", case_update_label_gen_mpg},
	{"Should update tags gen.mpg", case_update_tags_gen_mpg},
	{"Should update metadata gen.wav", case_update_metadata_gen_wav},
	{"Should update location gen.wav", case_update_location_gen_wav},
	{"Should update rating gen.wav", case_update_rating_gen_wav},
	{"Should update label gen.wav", case_update_label_gen_wav},
	{"Should update tags gen.wav", case_update_tags_gen_wav},
	{"Should update metadata gen.wmv", case_update_metadata_gen_wmv},
	{"Should update location gen.wmv", case_update_location_gen_wmv},
	{"Should update rating gen.wmv", case_update_rating_gen_wmv},
	{"Should update label gen.wmv", case_update_label_gen_wmv},
	{"Should update tags gen.wmv", case_update_tags_gen_wmv},
	{"Should update metadata Gherkin.CR2", case_update_metadata_gherkin},
	{"Should update location Gherkin.CR2", case_update_location_gherkin},
	{"Should update rating Gherkin.CR2", case_update_rating_gherkin},
	{"Should update label Gherkin.CR2", case_update_label_gherkin},
	{"Should update tags Gherkin.CR2", case_update_tags_gherkin},
	{"Should update metadata gizmo.mp4", case_update_metadata_gizmo},
	{"Should update location gizmo.mp4", case_update_location_gizmo},
	{"Should update rating gizmo.mp4", case_update_rating_gizmo},
	{"Should update label gizmo.mp4", case_update_label_gizmo},
	{"Should update tags gizmo.mp4", case_update_tags_gizmo},
	{"Should update metadata IMG_0096.JPG", case_update_metadata_img_0096},
	{"Should update location IMG_0096.JPG", case_update_location_img_0096},
	{"Should update rating IMG_0096.JPG", case_update_rating_img_0096},
	{"Should update label IMG_0096.JPG", case_update_label_img_0096},
	{"Should update tags IMG_0096.JPG", case_update_tags_img_0096},
	{"Should update metadata cmyk.jpg", case_update_metadata_cmyk},
	{"Should update location cmyk.jpg", case_update_location_cmyk},
	{"Should update rating cmyk.jpg", case_update_rating_cmyk},
	{"Should update label cmyk.jpg", case_update_label_cmyk},
	{"Should update tags cmyk.jpg", case_update_tags_cmyk},
	{"Should update metadata ipod.mov", case_update_metadata_ipod},
	{"Should update location ipod.mov", case_update_location_ipod},
	{"Should update rating ipod.mov", case_update_rating_ipod},
	{"Should update label ipod.mov", case_update_label_ipod},
	{"Should update tags ipod.mov", case_update_tags_ipod},
	{"Should update metadata jello.tif", case_update_metadata_jello},
	{"Should update location jello.tif", case_update_location_jello},
	{"Should update rating jello.tif", case_update_rating_jello},
	{"Should update label jello.tif", case_update_label_jello},
	{"Should update tags jello.tif", case_update_tags_jello},
	{"Should update metadata StPauls.MOV", case_update_metadata_stpauls},
	{"Should update location StPauls.MOV", case_update_location_stpauls},
	{"Should update rating StPauls.MOV", case_update_rating_stpauls},
	{"Should update label StPauls.MOV", case_update_label_stpauls},
	{"Should update tags StPauls.MOV", case_update_tags_stpauls},
	{"Should update metadata Test.jpg", case_update_metadata_test_jpg},
	{"Should update location Test.jpg", case_update_location_test_jpg},
	{"Should update rating Test.jpg", case_update_rating_test_jpg},
	{"Should update label Test.jpg", case_update_label_test_jpg},
	{"Should update tags Test.jpg", case_update_tags_test_jpg},
	{"Should update metadata tuesday.gif", case_update_metadata_tuesday},
	{"Should update location tuesday.gif", case_update_location_tuesday},
	{"Should update rating tuesday.gif", case_update_rating_tuesday},
	{"Should update label tuesday.gif", case_update_label_tuesday},
	{"Should update tags tuesday.gif", case_update_tags_tuesday},
	{"Should update metadata lake.webp", case_update_metadata_lake},
	{"Should update location lake.webp", case_update_location_lake},
	{"Should update rating lake.webp", case_update_rating_lake},
	{"Should update label lake.webp", case_update_label_lake},
	{"Should update tags lake.webp", case_update_tags_lake},
	{"Should update metadata melnik.heic", case_update_metadata_melnik},
	{"Should update location melnik.heic", case_update_location_melnik},
	{"Should update rating melnik.heic", case_update_rating_melnik},
	{"Should update label melnik.heic", case_update_label_melnik},
	{"Should update tags melnik.heic", case_update_tags_melnik},
	{"Should update metadata hato.profile0.10bpc.yuv420.avif", case_update_metadata_hato},
	{"Should update location hato.profile0.10bpc.yuv420.avif", case_update_location_hato},
	{"Should update rating hato.profile0.10bpc.yuv420.avif", case_update_rating_hato},
	{"Should update label hato.profile0.10bpc.yuv420.avif", case_update_label_hato},
	{"Should update tags hato.profile0.10bpc.yuv420.avif", case_update_tags_hato},

	{"Should update gps in exif", should_update_gps_in_exif},
	{"Should write packets with libfiles engine.png", case_write_packets_engine},
	{"Should write packets with libfiles tuesday.gif", case_write_packets_tuesday},
	{"Should write packets with libfiles lake.webp", case_write_packets_lake},
	{"Should write packets with libfiles Test.jpg", case_write_packets_test_jpg},
	{"Should write packets with libfiles jello.tif", case_write_packets_jello},
	{"Should write packets with libfiles cherrys.psd", case_write_packets_cherrys},
	{"Should write packets with libfiles gizmo.mp4", case_write_packets_gizmo},
	{"Should write packets with libfiles ipod.mov", case_write_packets_ipod},
	{"Should write packets with libfiles StPauls.MOV", case_write_packets_stpauls},
	{"Should write packets with libfiles gen.asf", case_write_packets_gen_asf},
	{"Should write packets with libfiles gen.wmv", case_write_packets_gen_wmv},
	{"Should write packets with libfiles Byzantium.avi", case_write_packets_byzantium},
	{"Should write packets with libfiles gen.wav", case_write_packets_gen_wav},
	{"Should write packets with libfiles Colorblind.mp3", case_write_packets_colorblind},
	{"Should write packets with libfiles gen.flv", case_write_packets_gen_flv},
	{"Should write packets with libfiles melnik.heic", case_write_packets_melnik},
	{"Should write packets with libfiles hato.profile0.10bpc.yuv420.avif", case_write_packets_hato},
	{"Should round-trip Xmp disc metadata Byzantium.avi", should_roundtrip_xmp_disc_metadata},
	{"Should carry shown metadata into a converted file", should_carry_shown_metadata_into_a_converted_file},
	{"Should carry shown metadata into a JPEG XL", should_carry_shown_metadata_into_a_jxl},
	{"Should repack a JPEG as a lossless JPEG XL that gives it back",
     should_repack_a_jpeg_as_a_lossless_jxl_that_gives_it_back},
	{"Should turn a JPEG XL repacked from a JPEG as the JPEG would turn",
     should_turn_a_jxl_repacked_from_a_jpeg_as_the_jpeg_would_turn},
	{"Should rate and tag a JPEG XL", should_rate_and_tag_a_jxl},
	{"Should rate a bare JPEG XL", should_rate_a_bare_jxl},
	{"Should rate and tag a HEIC", case_rate_tag_heic},
	{"Should rate and tag an AVIF", case_rate_tag_avif},
	{"Should write a sidecar for an image without a writer .jpx", case_sidecar_jpx},
	{"Should write a sidecar for an image without a writer .wbmp", case_sidecar_wbmp},
	{"Should refuse an edit to FLAC behind an ID3 tag", should_refuse_an_edit_to_flac_behind_an_id3_tag},
	{"Should preserve metadata creator names with apostrophes", should_preserve_creator_names_with_apostrophes},
	{"Should keep video rotation through a metadata write", should_keep_video_rotation_through_a_metadata_write},
	{"Should update rating and label for emoji filename", should_update_rating_and_label_for_emoji_filename},
	{"Should handle international characters", should_handle_international_characters},
	{"Should handle korean characters", should_handle_korean_characters},
	{"Should edit video metadata in place gizmo.mp4", case_edit_video_gizmo},
	{"Should edit video metadata in place ipod.mov", case_edit_video_ipod},
	{"Should edit video metadata in place gen.asf", case_edit_video_gen_asf},
	{"Should inject video metadata in place indy.mp4", case_inject_video_indy},
	{"Should inject video metadata in place anamorphic.mp4", case_inject_video_anamorphic},
	{"Should patch a metadata edit that fits Test.jpg", case_patch_test_jpg},
	{"Should patch a metadata edit that fits engine.png", case_patch_engine},
	{"Should patch a metadata edit that fits tuesday.gif", case_patch_tuesday},
	{"Should patch a metadata edit that fits lake.webp", case_patch_lake},
	{"Should patch a metadata edit that fits Small.tif", case_patch_small_tif},
	{"Should patch a metadata edit that fits cherrys.psd", case_patch_cherrys},
	{"Should patch a metadata edit that fits Colorblind.mp3", case_patch_colorblind},
	{"Should patch a metadata edit that fits gen.wav", case_patch_gen_wav},
	{"Should patch a metadata edit that fits Byzantium.avi", case_patch_byzantium},
	{"Should patch a metadata edit that fits gen.flv", case_patch_gen_flv},
	{"Should stage a metadata edit that does not fit", should_stage_a_metadata_edit_that_does_not_fit},
	{"Should stage an edit as copying and updating would", should_stage_an_edit_as_copying_and_updating_would},
	{"Should edit raw sidecar only", should_edit_raw_sidecar_only},
	{"Should write raw sidecar original date", should_write_raw_sidecar_original_date},
	{"Should seed first raw sidecar from embedded xmp", should_seed_first_raw_sidecar_from_embedded_xmp},
	{"Should use existing partial raw sidecar as source", should_use_existing_partial_raw_sidecar_as_source},
	{"Should keep empty raw sidecar subject authoritative", should_keep_empty_raw_sidecar_subject_authoritative},
	{"Should force rescan after failed live metadata write", should_force_rescan_after_failed_live_metadata_write},
	{"Should revalidate folder after failed live date write", should_revalidate_folder_after_failed_live_date_write},
	{"Should mark retry failure after live metadata mutation", should_mark_retry_failure_after_live_metadata_mutation},
	{"Should refuse first raw sidecar when raw source is unreadable",
     should_refuse_first_raw_sidecar_when_raw_source_is_unreadable},
	{"Should refuse to write an unreadable sidecar", should_refuse_to_write_an_unreadable_sidecar},
	{"Should save as with distinct xmp sidecar", should_save_as_with_distinct_xmp_sidecar},
	{"Should write a DNG sidecar when it has one", should_write_a_dng_sidecar_when_it_has_one},
	{"Should write a DNG itself without a sidecar", should_write_a_dng_itself_without_a_sidecar},
	{"Should write a DNG sidecar when backing up", should_write_a_dng_sidecar_when_backing_up},
	{"Should keep a DNG unchanged when its sidecar vanishes", should_keep_a_dng_unchanged_when_its_sidecar_vanishes},
	{"Should update exif rating", should_update_exif_rating},
	{"Should write an edited original date", should_write_an_edited_original_date},
	{"Should write an edited created date", should_write_an_edited_created_date},
	{"Should update formatted description", should_update_formatted_text},
	{"Should update synopsis", should_update_synopsis},

	// Bulk changes, their undo, and the write gate before writing in bulk
	{"Should tell whether an item still holds what an edit wrote",
     should_tell_whether_an_item_still_holds_what_an_edit_wrote},
	{"Should rename a tag in bulk and undo it Test.jpg", case_bulk_rename_test_jpg},
	{"Should rename a tag in bulk and undo it melnik.heic", case_bulk_rename_melnik},
	{"Should rename a tag in bulk and undo it engine.png", case_bulk_rename_engine},
	{"Should rename a tag in bulk and undo it gizmo.mp4", case_bulk_rename_gizmo},
	{"Should rename a tag in bulk and undo it ipod.mov", case_bulk_rename_ipod},
	{"Should rename a tag in bulk and undo it gen.wmv", case_bulk_rename_gen_wmv},
	{"Should rename a tag in bulk and undo it gen.flv", case_bulk_rename_gen_flv},
	{"Should rename a tag in bulk and undo it Colorblind.mp3", case_bulk_rename_colorblind},
	{"Should rename a tag in bulk and undo it Gherkin.CR2", case_bulk_rename_gherkin},
	{"Should undo a bulk change only where it still holds", should_undo_a_bulk_change_only_where_it_still_holds},
	{"Should skip an item changed since its bulk change was reviewed",
     should_skip_an_item_changed_since_its_bulk_change_was_reviewed},
	{"Should follow a bulk change's items when they move", should_follow_a_bulk_changes_items_when_they_move},
	{"Should leave a read-only file as it was", should_leave_a_read_only_file_as_it_was},
	{"Should refuse a bulk change to a format that cannot hold it",
     should_refuse_a_bulk_change_to_a_format_that_cannot_hold_it},
	{"Should write one file again and again", should_write_one_file_again_and_again},
	{"Should finish a partial nearby placement before offering Undo", should_finish_partial_nearby_placement},
	{"Should place items from a nearby photo and undo it IMG_9340.JPG", case_bulk_place_img_9340},
	{"Should place items from a nearby photo and undo it engine.png", case_bulk_place_engine},
	{"Should place items from a nearby photo and undo it gizmo.mp4", case_bulk_place_gizmo},
	{"Should place items from a nearby photo and undo it Gherkin.CR2", case_bulk_place_gherkin},

	// Windows Explorer / Media Player tag interop (#123)
	{"Should read mp4 Xtra metadata gizmo.mp4", case_mp4_xtra_gizmo},
	{"Should read mp4 Xtra metadata ipod.mov", case_mp4_xtra_ipod},
	{"Should remove shell written tags", should_remove_shell_written_tags},
	{"Should read asf WM/Category multi-value", should_read_asf_wm_categories},
	{"Should write windows tags via xmp gizmo.mp4", case_win_tags_gizmo},
	{"Should write windows tags via xmp ipod.mov", case_win_tags_ipod},
	{"Should write windows tags via xmp gen.wmv", case_win_tags_gen_wmv},
	{"Should round-trip windows shell tags gizmo.mp4", case_shell_tags_gizmo},
	{"Should round-trip windows shell tags ipod.mov", case_shell_tags_ipod},
	{"Should round-trip windows shell tags gen.wmv", case_shell_tags_gen_wmv},
	{"Should round-trip windows shell tags gen.asf", case_shell_tags_gen_asf},
	{"Should show Windows the metadata written to a photo Test.jpg", case_show_win_test_jpg},
	{"Should read the metadata Windows writes to a photo Test.jpg", case_read_win_test_jpg},
	{"Should show Windows the metadata written to a photo Small.tif", case_show_win_small_tif},
	{"Should read the metadata Windows writes to a photo Small.tif", case_read_win_small_tif},
	{"Should show Windows the metadata of a title moved to the comment",
     should_show_windows_the_metadata_of_a_title_moved_to_the_comment},
	{"Should agree with Windows on the metadata as each edits a photo",
     should_agree_with_windows_as_each_edits_a_photo},
	{"Should handle unsupported shell tags Byzantium.avi", case_unsupported_shell_byzantium},
	{"Should handle unsupported shell tags gen.mpg", case_unsupported_shell_gen_mpg},

	// Bitmap Edit
	{"Should preserve orientation", should_preserve_orientation},
	{"Should apply perspective correction", should_apply_perspective_correction},
	{"Should fit document correction to controls", should_fit_document_correction_to_controls},
	{"Should detect only clear document regions", should_detect_only_clear_document_regions},
	{"Should detect photographed document", should_detect_photographed_document},
	{"Should detect document at image edge", should_detect_document_at_image_edge},
	{"Should detect low contrast document", should_detect_low_contrast_document},
	{"Should apply temperature and tint", should_apply_temperature_and_tint},
	{"Should auto colour against a cast", should_auto_colour_against_a_cast},
	{"Should crop without resampling", should_crop_without_resampling},
	{"Should initialize edit rotation from orientation", should_initialize_edit_rotation_from_orientation},
	{"Should rotate displayed oriented pixels clockwise", should_rotate_displayed_oriented_pixels_clockwise},
	{"Should build rotated edit preview surface", should_build_rotated_edit_preview_surface},
	{"Should build straightened edit preview without black corners",
     should_build_straightened_edit_preview_without_black_corners},
	{"Should not treat initial orientation as an edit", should_not_treat_initial_orientation_as_an_edit},
	{"Should save oriented edit upright", should_save_oriented_edit_upright},
	{"Should keep a gain map through an edit", should_keep_a_gain_map_through_an_edit},
	{"Should keep sixteen bits through an edit", should_keep_sixteen_bits_through_an_edit},
	{"Should keep a photo's bits through an edit saved over it",
     should_keep_a_photos_bits_through_an_edit_saved_over_it},
	{"Should keep HDR through an edit", should_keep_hdr_through_an_edit},
	{"Should keep an AVIF gain map through an edit", should_keep_an_avif_gain_map_through_an_edit},
	{"Should not write a narrowed HDR photo back over itself", should_not_write_a_narrowed_hdr_photo_back_over_itself},
	{"Should show and edit a wide-gamut photo as sRGB", should_show_and_edit_a_wide_gamut_photo_as_srgb},
	{"Should show a wide-gamut TIFF as sRGB", should_show_a_wide_gamut_tiff_as_srgb},
	{"Should develop a raw at sixteen bits for an edit", should_develop_a_raw_at_sixteen_bits_for_an_edit},
	{"Should round-trip small ICC", should_roundtrip_small_icc},
	{"Should round-trip large ICC", should_roundtrip_large_icc},
	{"Should round-trip largest XMP", should_roundtrip_largest_xmp},
	{"Should report oversized XMP", should_report_oversized_xmp},
};

const dd_test_suite df_test_media_edit_suite = {
	"media_edit",
	media_edit_cases,
	sizeof media_edit_cases / sizeof media_edit_cases[0],
};
