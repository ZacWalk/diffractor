// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the file layer (files*) -- format detection, codec decode and encode, container listing, the art
// and media managers' .nfo files kept beside media, and the write path: staging, replacement, originals, collisions,
// flush failure and temp cleanup.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app_settings.h"
#include "app_util.h"
#include "app_version.h"
#include "av_format.h"
#include "crypto.h"
#include "files.h"
#include "files_codecs.h"
#include "files_internal.h"
#include "metadata.h"
#include "model.h"
#include "model_items.h"
#include "model_property.h"
#include "util_zip.h"

#include "lib64/listing.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/exif_listing.h"
#include "libfiles/identify.h"
#include "libfiles/iptc.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"

#include "webp/decode.h"
#include <archive.h>
#include <archive_entry.h>
#include <jpeglib.h>
#include <jxl/color_encoding.h>
#include <jxl/encode.h>
#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <libheif/heif_properties.h>
#include <zlib.h>

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint64_t TEST_MAX_BLOB_SIZE = UINT64_C(256) * 1024 * 1024;
static const uint64_t TEST_256K = UINT64_C(256) * 1024;

/* The store_* helpers return results of about 8 KB or more by value. Inlined, each copy would land in its caller's
   frame, so they stay out of line and the temporary lives in the helper's own frame instead. */
#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif

/* ---- Small path and file helpers ------------------------------------------------------------------------------- */

static dd_string path_join(dd_string folder, dd_string name, dd_slice_u8 out)
{
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s/%.*s", (int)folder.len, (const char*)folder.p, (int)name.len,
	                       (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string test_file_in(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return path_join(folder, name, out);
}

static dd_string test_subfile_in(dd_string sub, dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t sub_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string sub_folder = path_join(folder, sub, dd_slice_of(sub_buf, sizeof sub_buf));
	return path_join(sub_folder, name, out);
}

static dd_string test_format_in(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_formats_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return path_join(folder, name, out);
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

static bool is_windows_os(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static bool copy_test_file(dd_string src, dd_string dst)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 65536);
	sys_transfer_result res = {0};
	const dd_status st = sys_copy_file(src, dst, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

static void delete_tree(dd_string path)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	sys_transfer_result res = {0};
	const dd_string items[1] = {path};
	(void)sys_delete_items((dd_view_string){items, 1}, SYS_DELETE_PERMANENT, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
}

static dd_status append_bytes(df_array* arr, const uint8_t* p, size_t len)
{
	if (len == 0)
	{
		return DD_OK;
	}
	return df_array_append(arr, dd_view_u8_make(p, len));
}

static dd_status append_u8(df_array* arr, uint8_t v)
{
	uint8_t* slot = (uint8_t*)df_array_push(arr);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = v;
	return DD_OK;
}

static void append_be16(df_array* b, uint16_t v)
{
	(void)append_u8(b, (uint8_t)(v >> 8));
	(void)append_u8(b, (uint8_t)v);
}

static void append_be32(df_array* b, uint32_t v)
{
	(void)append_u8(b, (uint8_t)(v >> 24));
	(void)append_u8(b, (uint8_t)(v >> 16));
	(void)append_u8(b, (uint8_t)(v >> 8));
	(void)append_u8(b, (uint8_t)v);
}

static void append_le16(df_array* b, uint16_t v)
{
	(void)append_u8(b, (uint8_t)v);
	(void)append_u8(b, (uint8_t)(v >> 8));
}

static void append_le32(df_array* b, uint32_t v)
{
	(void)append_u8(b, (uint8_t)v);
	(void)append_u8(b, (uint8_t)(v >> 8));
	(void)append_u8(b, (uint8_t)(v >> 16));
	(void)append_u8(b, (uint8_t)(v >> 24));
}

/* ---- libfiles block helpers ---------------------------------------------------------------------------------- */

static dd_view_u8 block_bytes_view(const dd_block* block, dd_ref ref)
{
	return dd_block_bytes(block, ref);
}

static const lf_exif_metadata* exif_of(dd_view_u8 tiff)
{
	dd_error err = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const lf_exif_metadata* exif = NULL;
	const dd_status st = lf_read_exif(tiff, &scratch, &pack, &exif, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return NULL;
	}
	return exif;
}

static const lf_exif_listing* exif_listing_of(dd_view_u8 block)
{
	dd_error err = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const lf_exif_listing* listing = NULL;
	const dd_status st = lf_list_exif(block, NULL, &scratch, &pack, &listing, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return NULL;
	}
	return listing;
}

static const lf_iptc_fields* iptc_of(dd_view_u8 block)
{
	dd_error err = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const lf_iptc_fields* fields = NULL;
	const dd_status st = lf_read_iptc(block, &scratch, &pack, &fields, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return NULL;
	}
	return fields;
}

static const lf_properties_result* exif_properties_of(const lf_exif_metadata* exif)
{
	dd_error err = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const lf_properties_result* properties = NULL;
	const dd_status st = lf_properties_from_exif(exif, &scratch, &pack, &properties, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return NULL;
	}
	return properties;
}

static const lf_properties_result* iptc_properties_of(const lf_iptc_fields* fields)
{
	dd_error err = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const lf_properties_result* properties = NULL;
	const dd_status st = lf_properties_from_iptc(fields, &scratch, &pack, &properties, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return NULL;
	}
	return properties;
}

/* ---- Stream readers for tests -------------------------------------------------------------------------------- */

typedef struct recording_file_ctx
{
	dd_view_u8 prefix;
	uint64_t size;
	uint64_t max_read;
	uint64_t read_calls;
} recording_file_ctx;

static uint64_t recording_file_size(void* ctx)
{
	const recording_file_ctx* r = (const recording_file_ctx*)ctx;
	return r->size;
}

static dd_status recording_file_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	recording_file_ctx* r = (recording_file_ctx*)ctx;
	const uint64_t available = offset < r->size ? (out.len < r->size - offset ? out.len : r->size - offset) : 0;
	if (available > 0)
	{
		memset(out.p, 0, (size_t)available);
		if (offset < r->prefix.len)
		{
			const uint64_t avail_prefix = r->prefix.len - offset;
			const size_t copied = (size_t)(available < avail_prefix ? available : avail_prefix);
			memcpy(out.p, r->prefix.p + (size_t)offset, copied);
		}
	}
	if (available > r->max_read)
	{
		r->max_read = available;
	}
	r->read_calls += 1;
	*got = (size_t)available;
	return DD_OK;
}

typedef struct streamed_memory_ctx
{
	dd_view_u8 data;
	uint64_t reads;
	uint64_t bytes_read;
} streamed_memory_ctx;

static uint64_t streamed_memory_size(void* ctx)
{
	const streamed_memory_ctx* s = (const streamed_memory_ctx*)ctx;
	return s->data.len;
}

static dd_status streamed_memory_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	streamed_memory_ctx* s = (streamed_memory_ctx*)ctx;
	if (offset >= s->data.len)
	{
		*got = 0;
		return DD_OK;
	}
	const size_t avail = s->data.len - (size_t)offset;
	const size_t n = out.len < avail ? out.len : avail;
	memcpy(out.p, s->data.p + (size_t)offset, n);
	s->reads += 1;
	s->bytes_read += n;
	*got = n;
	return DD_OK;
}

/* ---- Surface and fixture builders ---------------------------------------------------------------------------- */

static df_image* make_gradient_surface(int32_t cx, int32_t cy)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRX8, cx, cy);
	if (surface == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < cy; ++y)
	{
		for (int32_t x = 0; x < cx; ++x)
		{
			const uint32_t r = (uint32_t)((x * 4) & 0xFF);
			const uint32_t g = (uint32_t)((y * 4) & 0xFF);
			const uint32_t b = (uint32_t)(((x ^ y) * 4) & 0xFF);
			const uint32_t c = UINT32_C(0xFF000000) | (r << 16) | (g << 8) | b;
			(void)draw_surface_set_pixel(surface->pixels, x, y, c);
		}
	}
	return surface;
}

static const uint8_t* surface_line(const df_image* s, int32_t y)
{
	return s->pixels.pixels + (size_t)y * (size_t)s->pixels.stride;
}

static uint32_t surface_pixel(const df_image* s, int32_t x, int32_t y)
{
	uint32_t c = 0;
	const dd_image_view v = df_image_view(s);
	(void)draw_surface_get_pixel(v, x, y, &c);
	return c;
}

static void append_photoshop_resource(df_array* out, uint16_t id, dd_string name, dd_view_u8 payload)
{
	const uint8_t sig[4] = {'8', 'B', 'I', 'M'};
	(void)append_bytes(out, sig, 4);
	append_be16(out, id);
	(void)append_u8(out, (uint8_t)name.len);
	(void)append_bytes(out, name.p, name.len);
	if ((name.len & 1u) == 0)
	{
		(void)append_u8(out, 0);
	}
	append_be32(out, (uint32_t)payload.len);
	(void)append_bytes(out, payload.p, payload.len);
	if ((payload.len & 1u) != 0)
	{
		(void)append_u8(out, 0);
	}
}

static void make_iptc_caption(dd_string caption, df_array* out)
{
	(void)append_u8(out, 0x1c);
	(void)append_u8(out, 0x02);
	(void)append_u8(out, 120);
	(void)append_u8(out, (uint8_t)(caption.len >> 8));
	(void)append_u8(out, (uint8_t)caption.len);
	(void)append_bytes(out, caption.p, caption.len);
}

static void jpeg_with_app13_resources(const df_encoded_image* jpeg, dd_view_u8 resources, df_array* out)
{
	const dd_view_u8 source = df_encoded_image_data(jpeg);
	(void)append_bytes(out, source.p, 2);
	(void)append_u8(out, 0xff);
	(void)append_u8(out, 0xed);
	append_be16(out, (uint16_t)(resources.len + 2u));
	(void)append_bytes(out, resources.p, resources.len);
	(void)append_bytes(out, source.p + 2, source.len - 2);
}

static void append_jpeg_marker(df_array* out, uint8_t marker, dd_view_u8 payload)
{
	(void)append_u8(out, 0xff);
	(void)append_u8(out, marker);
	append_be16(out, (uint16_t)(payload.len + 2u));
	(void)append_bytes(out, payload.p, payload.len);
}

static void make_test_xmp_packet(dd_string body, df_array* out)
{
	char buf[4096];
	const int n = snprintf(buf, sizeof buf,
	                       "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
	                       "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                       "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	                       "<rdf:Description rdf:about=\"\" "
	                       "xmlns:dc=\"http://purl.org/dc/elements/1.1/\">%.*s</rdf:Description>"
	                       "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>",
	                       (int)body.len, (const char*)body.p);
	if (n > 0 && (size_t)n < sizeof buf)
	{
		(void)append_bytes(out, (const uint8_t*)buf, (size_t)n);
	}
}

static dd_view_u8 first_dqt(dd_view_u8 jpeg)
{
	for (size_t i = 2; i + 4 < jpeg.len;)
	{
		if (jpeg.p[i] != 0xFF)
		{
			break;
		}
		const uint8_t marker = jpeg.p[i + 1];
		if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7))
		{
			i += 2;
			continue;
		}
		const size_t len = ((size_t)jpeg.p[i + 2] << 8) | jpeg.p[i + 3];
		if (marker == 0xDB && i + 2 + len <= jpeg.len && len >= 2)
		{
			return dd_view_u8_make(jpeg.p + i + 4, len - 2);
		}
		if (marker == 0xDA)
		{
			break;
		}
		i += 2 + len;
	}
	return dd_view_u8_make(NULL, 0);
}

static size_t sos_offset(dd_view_u8 jpeg)
{
	for (size_t i = 2; i + 4 < jpeg.len;)
	{
		if (jpeg.p[i] != 0xFF)
		{
			break;
		}
		const uint8_t marker = jpeg.p[i + 1];
		if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7))
		{
			i += 2;
			continue;
		}
		if (marker == 0xDA)
		{
			return i;
		}
		i += 2 + (((size_t)jpeg.p[i + 2] << 8) | jpeg.p[i + 3]);
	}
	return 0;
}

typedef struct refusing_sink_ctx
{
	lf_frame_info frame;
} refusing_sink_ctx;

static dd_image_slice refusing_sink_allocate(void* ctx, const lf_frame_info* f)
{
	refusing_sink_ctx* self = (refusing_sink_ctx*)ctx;
	self->frame = *f;
	self->frame.exif = dd_view_u8_make(NULL, 0);
	return (dd_image_slice){0};
}

/* What libfiles tells a sink about a JPEG before it reads a pixel, the decode then refused. */
static lf_frame_info jpeg_frame(dd_view_u8 data)
{
	refusing_sink_ctx state = {0};
	const lf_image_sink sink = {&state, NULL, refusing_sink_allocate, NULL, NULL};
	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);
	dd_error error = {0};
	lf_decode_outcome outcome = {0};
	(void)lf_decode(&reader, NULL, df_alloc(), NULL, &sink, &outcome, &error);
	return state.frame;
}

static void insert_png_chunk_before_iend(df_array* png, const char type[5], dd_view_u8 data)
{
	df_array chunk;
	df_array_init(&chunk, 1);
	append_be32(&chunk, (uint32_t)data.len);
	const size_t type_start = chunk.count;
	(void)append_bytes(&chunk, (const uint8_t*)type, 4);
	(void)append_bytes(&chunk, data.p, data.len);

	uint32_t crc = (uint32_t)crc32(0, Z_NULL, 0);
	crc = (uint32_t)crc32(crc, chunk.p + type_start, (uInt)(4 + data.len));
	append_be32(&chunk, crc);

	if (png->count >= 12u)
	{
		const size_t insert_at = png->count - 12u;
		const size_t old_count = png->count;
		if (df_array_reserve(png, old_count + chunk.count) == DD_OK)
		{
			memmove(png->p + insert_at + chunk.count, png->p + insert_at, 12u);
			memcpy(png->p + insert_at, chunk.p, chunk.count);
			png->count = old_count + chunk.count;
		}
	}
	df_array_free(&chunk);
}

/* ---- Write path & archive tests ------------------------------------------------------------------------------ */

static void should_check_overwrite(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string dest_folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));

	df_item_set items;
	df_item_set_init(&items);
	df_index_folder* folder = df_index_folder_make(1, 0);
	folder->path = df_intern(dest_folder);
	folder->name = df_intern(sys_path_file_name(dest_folder));
	df_index_file* f = df_index_folder_files_to_fill(folder);
	f->name = df_interned_of(df_cs("Test.jpg"));
	f->ft = df_files_file_type_from_name(df_interned_text(f->name));

	df_item item = {0};
	item.key = df_item_key(src_path);
	item.folder = folder;
	item.file = f;
	item.name = df_interned_text(f->name);
	item.ft = f->ft;
	(void)df_item_set_add(&items, &item);
	df_index_folder_release(folder);

	df_array overwrites;
	df_array_init(&overwrites, sizeof(dd_string));
	(void)df_check_overwrite(dest_folder, &items, df_string_empty(), &overwrites);
	df_expect_bool_eq(t, true, overwrites.count > 0, "should detect existing file", __FILE__, __LINE__);

	df_array no_overwrites;
	df_array_init(&no_overwrites, sizeof(dd_string));
	(void)df_check_overwrite(dest_folder, &items, df_cs(".xyz"), &no_overwrites);
	df_expect_bool_eq(t, true, no_overwrites.count == 0, "should not detect with different extension", __FILE__,
	                  __LINE__);

	df_array_free(&no_overwrites);
	df_array_free(&overwrites);
	df_item_set_free(&items);
}

static void should_report_zip_create_failure(dd_test* t)
{
	df_zip_file zip = {0};
	uint8_t missing_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string missing_folder = df_test_temps_next_folder(df_cs("missing-zip"),
	                                                           dd_slice_of(missing_buf, sizeof missing_buf));
	(void)sys_dir_remove(missing_folder, NULL);
	const dd_string path = path_join(missing_folder, df_cs("items.zip"), dd_slice_of(path_buf, sizeof path_buf));

	df_expect_bool_eq(t, false, df_zip_create(&zip, path) == DD_OK, "zip create failure reported", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(path), "failed zip was not created", __FILE__, __LINE__);
	(void)df_zip_close(&zip);
}

/* The copy loop stops when read64k answers false, which it does for the end of the file and for a
   read that failed alike - so a truncated copy used to close as a successful entry. What is written
   is now held to what the file holds. A real short read cannot be staged here without a fault
   injection seam, so what this pins is the other half: that a file crossing several buffer loads
   still satisfies the check rather than being refused as short. */
static void should_add_a_multi_chunk_file_to_a_zip(dd_test* t)
{
	uint8_t source_buf[DF_PATH_CAP];
	const dd_string source = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(source_buf, sizeof source_buf));

	/* Three buffer loads and a remainder, so the loop runs more than once and ends part way. */
	df_array payload;
	df_array_init(&payload, 1);
	const size_t payload_len = 64u * 1024u * 3u + 517u;
	if (!DD_EXPECT(t, df_array_reserve(&payload, payload_len) == DD_OK))
	{
		df_array_free(&payload);
		return;
	}
	payload.count = payload_len;
	for (size_t i = 0; i < payload_len; ++i)
	{
		payload.p[i] = (uint8_t)(i * 7u + (i >> 11));
	}
	df_expect_bool_eq(t, true, df_test_write_file(source, df_array_bytes(&payload)), "payload written", __FILE__,
	                  __LINE__);

	uint8_t archive_buf[DF_PATH_CAP];
	const dd_string archive = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(archive_buf, sizeof archive_buf));
	df_zip_file zip = {0};
	df_expect_bool_eq(t, true, df_zip_create(&zip, archive) == DD_OK, "the archive is created", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_add_file(&zip, source, df_cs("payload.bin")) == DD_OK,
	                  "a file spanning several reads is added whole", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_close(&zip) == DD_OK, "and the archive closes", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	df_array listed;
	df_array_init(&listed, sizeof(df_archive_item));
	(void)df_zip_list(archive, &arena, &listed);
	df_expect_size_eq(t, 1, listed.count, "the archive holds the one entry", __FILE__, __LINE__);
	if (listed.count > 0)
	{
		const df_archive_item* first = (const df_archive_item*)df_array_at(&listed, 0);
		df_expect_u64_eq(t, (uint64_t)payload.count, first->uncompressed_size, "and it holds every byte of the source",
		                 __FILE__, __LINE__);
	}
	df_array_free(&listed);
	dd_arena_free(&arena);
	df_array_free(&payload);
}

static void check_zip_entry_name(dd_test* t, dd_string source, size_t len, uint8_t ch)
{
	df_array name_buf;
	df_array_init(&name_buf, 1);
	if (!DD_EXPECT(t, df_array_reserve(&name_buf, len) == DD_OK))
	{
		df_array_free(&name_buf);
		return;
	}
	memset(name_buf.p, ch, len);
	name_buf.count = len;
	const dd_string name = dd_string_make(name_buf.p, name_buf.count);

	uint8_t archive_buf[DF_PATH_CAP];
	const dd_string archive = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(archive_buf, sizeof archive_buf));
	const int64_t stamp = (int64_t)txt_date_from_day((txt_day){2024, 1, 2, 3, 4, 6}).intervals;

	df_zip_file zip = {0};
	df_expect_bool_eq(t, true, df_zip_create(&zip, archive) == DD_OK, "the archive is created", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_add(&zip, source, name, stamp) == DD_OK, "the long-name entry is added", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_zip_close(&zip) == DD_OK, "the archive closes", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	df_array listed;
	df_array_init(&listed, sizeof(df_archive_item));
	(void)df_zip_list(archive, &arena, &listed);
	df_expect_size_eq(t, 1, listed.count, "the archive holds one long-name entry", __FILE__, __LINE__);
	if (listed.count > 0)
	{
		const df_archive_item* first = (const df_archive_item*)df_array_at(&listed, 0);
		const dd_string listed_name = first->full_name.len > 0 ? first->full_name : df_cs(first->filename);
		df_expect_size_eq(t, name.len, listed_name.len, "the complete entry name length is listed", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, dd_string_eq(listed_name, name), "the complete entry name is listed exactly",
		                  __FILE__, __LINE__);
	}
	df_array_free(&listed);
	dd_arena_free(&arena);
	df_array_free(&name_buf);
}

static void should_round_trip_zip_entry_names(dd_test* t)
{
	uint8_t source_buf[DF_PATH_CAP];
	const dd_string source = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(source_buf, sizeof source_buf));
	const uint8_t payload[3] = {1, 2, 3};
	df_test_write_file(source, dd_view_u8_make(payload, sizeof payload));

	check_zip_entry_name(t, source, 255, 'a');
	check_zip_entry_name(t, source, 256, 'b');
	check_zip_entry_name(t, source, 257, 'c');
	check_zip_entry_name(t, source, UINT16_MAX, 'd');

	df_array oversized;
	df_array_init(&oversized, 1);
	const size_t over_len = (size_t)UINT16_MAX + 1u;
	if (df_array_reserve(&oversized, over_len) == DD_OK)
	{
		memset(oversized.p, 'e', over_len);
		oversized.count = over_len;
		uint8_t archive_buf[DF_PATH_CAP];
		const dd_string archive = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(archive_buf, sizeof archive_buf));
		const int64_t stamp = (int64_t)txt_date_from_day((txt_day){2024, 1, 2, 3, 4, 6}).intervals;
		df_zip_file zip = {0};
		df_expect_bool_eq(t, true, df_zip_create(&zip, archive) == DD_OK,
		                  "the archive for an oversized name is created", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  df_zip_add(&zip, source, dd_string_make(oversized.p, oversized.count), stamp) == DD_OK,
		                  "an entry name beyond the ZIP 16-bit length is refused", __FILE__, __LINE__);
		(void)df_zip_close(&zip);
	}
	df_array_free(&oversized);
}

/* ZIP64 headers are reserved for entries that need them: a small archive keeps the classic headers
   every reader accepts, while an entry past 4 GiB of archive, or holding nearly that much, still fits. */
static void should_write_utf8_zip_entries(dd_test* t)
{
	uint8_t source_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string source = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(source_buf, sizeof source_buf));
	const dd_string content = df_cs("archive content");
	df_test_write_file(source, dd_view_u8_make(content.p, content.len));
	const dd_string path = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(path_buf, sizeof path_buf));
	const dd_string name = df_cs("\xe6\x9d\xb1\xe4\xba\xac.bin");

	df_zip_file zip = {0};
	df_expect_bool_eq(t, true, df_zip_create(&zip, path) == DD_OK, "ZIP created", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_add_file(&zip, source, name) == DD_OK, "Unicode entry written", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_zip_close(&zip) == DD_OK, "ZIP closed", __FILE__, __LINE__);

	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(path, &bytes);
	df_expect_bool_eq(t, true, bytes.count >= 30u, "local ZIP header present", __FILE__, __LINE__);
	if (bytes.count >= 30u)
	{
		const uint32_t flags = (uint32_t)bytes.p[6] | ((uint32_t)bytes.p[7] << 8);
		df_expect_bool_eq(t, true, (flags & (1u << 11)) != 0u,
		                  "entry declares UTF-8 rather than relying on the reader's code page", __FILE__, __LINE__);
		const uint32_t version = (uint32_t)bytes.p[4] | ((uint32_t)bytes.p[5] << 8);
		df_expect_bool_eq(t, true, version < 45u, "a small entry keeps classic headers", __FILE__, __LINE__);
	}
	df_array_free(&bytes);

	df_array listed;
	df_array_init(&listed, sizeof(df_archive_item));
	(void)df_files_list_archive(path, &listed);
	df_expect_size_eq(t, 1, listed.count, "independent libarchive reader finds the entry", __FILE__, __LINE__);
	if (listed.count > 0)
	{
		const df_archive_item* first = (const df_archive_item*)df_array_at(&listed, 0);
		df_expect_text_ieq(t, name, df_cs(first->filename), "independent reader preserves its Unicode name", __FILE__,
		                   __LINE__);
	}
	df_array_free(&listed);

	const uint64_t last_classic_offset = UINT64_C(0xFFFFFFFE);
	const uint64_t large_size = UINT64_C(0xFFFFFFFF) - UINT64_C(2) * 1024 * 1024;
	df_expect_bool_eq(t, false, df_zip_entry_needs_zip64(last_classic_offset, 15), "the last 32-bit offset is classic",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_entry_needs_zip64(last_classic_offset + 1, 15), "an entry beyond it needs ZIP64",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_zip_entry_needs_zip64(0, large_size - 1), "a size with deflate headroom is classic",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_entry_needs_zip64(0, large_size), "a size that could overflow needs ZIP64",
	                  __FILE__, __LINE__);
}

static void should_keep_archive_entries_after_warnings(dd_test* t)
{
	uint8_t source_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string source = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(source_buf, sizeof source_buf));
	const dd_string content = df_cs("archive content");
	df_test_write_file(source, dd_view_u8_make(content.p, content.len));
	const dd_string path = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(path_buf, sizeof path_buf));

	df_zip_file zip = {0};
	df_expect_bool_eq(t, true, df_zip_create(&zip, path) == DD_OK, "warning fixture created", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_add_file(&zip, source, df_cs("first.bin")) == DD_OK, "first entry written",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_add_file(&zip, source, df_cs("second.bin")) == DD_OK, "second entry written",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zip_close(&zip) == DD_OK, "warning fixture closed", __FILE__, __LINE__);

	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(path, &bytes);
	df_expect_bool_eq(t, true, bytes.count > 18u, "local header contains CRC", __FILE__, __LINE__);
	if (bytes.count > 18u)
	{
		bytes.p[14] = 1;
		bytes.p[15] = 0;
		bytes.p[16] = 0;
		bytes.p[17] = 0;
		df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&bytes)), "mismatched local CRC stored",
		                  __FILE__, __LINE__);
	}

	struct archive* reader = archive_read_new();
	df_expect_bool_eq(t, true, reader != NULL, "archive reader allocated", __FILE__, __LINE__);
	if (reader != NULL)
	{
		archive_read_support_format_zip(reader);
		df_expect_i32_eq(t, ARCHIVE_OK, archive_read_open_memory(reader, bytes.p, bytes.count),
		                 "warning fixture opened", __FILE__, __LINE__);
		struct archive_entry* entry = NULL;
		df_expect_i32_eq(t, ARCHIVE_WARN, archive_read_next_header(reader, &entry),
		                 "fixture produces a recoverable header warning", __FILE__, __LINE__);
		archive_read_free(reader);
	}
	df_array_free(&bytes);

	df_array listed;
	df_array_init(&listed, sizeof(df_archive_item));
	(void)df_files_list_archive(path, &listed);
	df_expect_size_eq(t, 2, listed.count, "a usable warned entry and its successor both remain visible", __FILE__,
	                  __LINE__);
	if (listed.count >= 2)
	{
		const df_archive_item* last = (const df_archive_item*)df_array_at(&listed, listed.count - 1);
		df_expect_text_ieq(t, df_cs("second.bin"), df_cs(last->filename), "listing continued beyond the warning",
		                   __FILE__, __LINE__);
		df_expect_bool_eq(t, true, last->compressed_size_known && last->compressed_size > 0,
		                  "the later entry still has its packed size", __FILE__, __LINE__);
	}
	df_array_free(&listed);
}

static void tar_header_fill(dd_test* t, uint8_t bytes[2560], size_t offset, dd_string name, char type, uint64_t size)
{
	char* data = (char*)(bytes + offset);
	memcpy(data, name.p, name.len);
	memcpy(data + 100, "0000644", 7);
	df_expect_i32_eq(t, 11, snprintf(data + 124, 12, "%011" PRIo64, size), "TAR size field fits", __FILE__, __LINE__);
	df_expect_i32_eq(t, 11, snprintf(data + 136, 12, "%011" PRIo64, UINT64_C(1704164645)), "TAR time field fits",
	                 __FILE__, __LINE__);
	memset(data + 148, ' ', 8);
	data[156] = type;
	memcpy(data + 257, "ustar", 5);
	memcpy(data + 263, "00", 2);
	uint32_t checksum = 0;
	for (size_t i = 0; i < 512; ++i)
	{
		checksum += bytes[offset + i];
	}
	df_expect_i32_eq(t, 6, snprintf(data + 148, 7, "%06o", checksum), "TAR checksum field fits", __FILE__, __LINE__);
	data[155] = ' ';
}

static void should_convert_archive_unix_timestamps(dd_test* t)
{
	uint8_t bytes[2560];
	memset(bytes, 0, sizeof bytes);
	const dd_string pax = df_cs("28 mtime=1704164645.1234567\n");
	tar_header_fill(t, bytes, 0, df_cs("PaxHeader"), 'x', (uint64_t)pax.len);
	memcpy(bytes + 512, pax.p, pax.len);
	tar_header_fill(t, bytes, 1024, df_cs("dated.bin"), '0', 0);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".tar"), dd_slice_of(path_buf, sizeof path_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, dd_view_u8_make(bytes, sizeof bytes)), "PAX fixture stored",
	                  __FILE__, __LINE__);

	df_array listed;
	df_array_init(&listed, sizeof(df_archive_item));
	(void)df_files_list_archive(path, &listed);
	df_expect_size_eq(t, 1, listed.count, "dated archive entry found", __FILE__, __LINE__);
	if (listed.count > 0)
	{
		const df_archive_item* first = (const df_archive_item*)df_array_at(&listed, 0);
		const int64_t expected = (int64_t)txt_date_from_day((txt_day){2024, 1, 2, 3, 4, 5}).intervals + 1234567;
		df_expect_i64_eq(t, expected, first->modified, "Unix epoch, seconds and fractional precision are converted",
		                 __FILE__, __LINE__);
		df_expect_bool_eq(t, false, first->compressed_size_known, "TAR has no per-entry packed size", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs(""), df_cs(first->compressed_text), "unknown packed size stays blank", __FILE__,
		                   __LINE__);
	}
	df_array_free(&listed);
}

static void should_round_trip_zip_entry_dates(dd_test* t)
{
	uint8_t source_buf[DF_PATH_CAP];
	const dd_string source = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(source_buf, sizeof source_buf));
	const uint8_t payload[3] = {1, 2, 3};
	df_test_write_file(source, dd_view_u8_make(payload, sizeof payload));

	const int64_t dates[5] = {
		(int64_t)txt_date_from_day((txt_day){2024, 1, 31, 23, 58, 56}).intervals,
		(int64_t)txt_date_from_day((txt_day){2024, 12, 31, 1, 2, 4}).intervals,
		(int64_t)txt_date_from_day((txt_day){2024, 2, 29, 6, 8, 10}).intervals,
		(int64_t)txt_date_from_day((txt_day){1975, 6, 15, 12, 0, 0}).intervals,
		(int64_t)txt_date_from_day((txt_day){1601, 1, 1, 0, 0, 0}).intervals,
	};

	int64_t epoch_1980_utc = 0;
	(void)sys_local_to_utc((int64_t)txt_date_from_day((txt_day){1980, 1, 1, 0, 0, 0}).intervals, &epoch_1980_utc);

	const int64_t expected[5] = {
		dates[0], dates[1], dates[2], epoch_1980_utc, epoch_1980_utc,
	};

	uint8_t archive_buf[DF_PATH_CAP];
	const dd_string archive = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(archive_buf, sizeof archive_buf));
	df_zip_file zip = {0};
	df_expect_bool_eq(t, true, df_zip_create(&zip, archive) == DD_OK, "the date archive is created", __FILE__,
	                  __LINE__);

	for (size_t i = 0; i < 5; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "dated-%zu.bin", i);
		df_expect_bool_eq(t, true, df_zip_add(&zip, source, df_cs(name), dates[i]) == DD_OK, "the dated entry is added",
		                  __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, df_zip_close(&zip) == DD_OK, "the date archive closes", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	df_array listed;
	df_array_init(&listed, sizeof(df_archive_item));
	(void)df_zip_list(archive, &arena, &listed);
	df_expect_size_eq(t, 5, listed.count, "every dated entry is present", __FILE__, __LINE__);

	for (size_t i = 0; i < 5 && i < listed.count; ++i)
	{
		const df_archive_item* item = (const df_archive_item*)df_array_at(&listed, i);
		const txt_day exp_d = txt_date_to_day((txt_date){(uint64_t)expected[i]});
		const txt_day got_d = txt_date_to_day((txt_date){(uint64_t)item->modified});
		df_expect_i32_eq(t, exp_d.year, got_d.year, "zip date year", __FILE__, __LINE__);
		df_expect_i32_eq(t, exp_d.month, got_d.month, "zip date month", __FILE__, __LINE__);
		df_expect_i32_eq(t, exp_d.day, got_d.day, "zip date day", __FILE__, __LINE__);
		df_expect_i32_eq(t, exp_d.hour, got_d.hour, "zip date hour", __FILE__, __LINE__);
		df_expect_i32_eq(t, exp_d.minute, got_d.minute, "zip date minute", __FILE__, __LINE__);
		df_expect_i32_eq(t, exp_d.second, got_d.second, "zip date second", __FILE__, __LINE__);
	}
	df_array_free(&listed);
	dd_arena_free(&arena);
}

DF_TEST_NOINLINE static void store_file_turn(df_file_update_result* out, df_files* files, dd_string path,
                                             draw_simple_transform turn)
{
	*out = df_ff_turn(files, path, turn);
}

DF_TEST_NOINLINE static void store_file_update(df_file_update_result* out, df_files* files, dd_string source,
                                               dd_string destination, const df_metadata_edits* metadata,
                                               const df_image_edits* edits, const df_file_encode_params* params,
                                               bool original, dd_string source_xmp, dd_string destination_xmp,
                                               const df_rescan_spec* rescan, const df_file_update_publish* publish)
{
	*out = df_files_update(files, source, destination, metadata, edits, params, original, source_xmp, destination_xmp,
	                       rescan, publish);
}

DF_TEST_NOINLINE static void store_file_update_in_place(df_file_update_result* out, df_files* files, dd_string path,
                                                        const df_metadata_edits* metadata, const df_image_edits* edits,
                                                        const df_file_encode_params* params, bool original,
                                                        dd_string xmp, const df_rescan_spec* rescan)
{
	*out = df_files_update_in_place(files, path, metadata, edits, params, original, xmp, rescan);
}

DF_TEST_NOINLINE static void store_move_or_copy(df_move_or_copy_result* out, dd_view_string files,
                                                dd_view_string folders, dd_string target, bool move, bool replace)
{
	*out = df_move_or_copy(files, folders, target, move, replace);
}

DF_TEST_NOINLINE static void store_replacement(df_file_op_result* out, dd_string destination, dd_string source,
                                               bool original)
{
	*out = df_replace_file(destination, source, original);
}

DF_TEST_NOINLINE static void store_flush_result(df_file_op_result* out, bool flushed, dd_string error)
{
	*out = df_replacement_flush_result(flushed, error);
}

static void should_create_original_before_replace(dd_test* t)
{
	struct
	{
		uint8_t dest_buf[DF_PATH_CAP];
		df_file_op_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t repl_buf[DF_PATH_CAP];
	const dd_string destination = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));
	const dd_string replacement = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(repl_buf, sizeof repl_buf));
	const uint8_t original[3] = {1, 2, 3};
	const uint8_t updated[3] = {4, 5, 6};
	df_test_write_file(destination, dd_view_u8_make(original, sizeof original));
	df_test_write_file(replacement, dd_view_u8_make(updated, sizeof updated));

	store_replacement(&storage->result, destination, replacement, true);
	const dd_string folder = sys_path_folder(destination);
	const dd_string name = sys_path_file_name(destination);
	const dd_string ext = sys_path_extension(destination);
	const size_t stem_len = name.len - ext.len;
	char orig_name[DF_NAME_CAP];
	(void)snprintf(orig_name, sizeof orig_name, "%.*s.original%.*s", (int)stem_len, (const char*)name.p, (int)ext.len,
	               (const char*)ext.p);
	uint8_t orig_buf[DF_PATH_CAP];
	const dd_string original_path = path_join(folder, df_cs(orig_name), dd_slice_of(orig_buf, sizeof orig_buf));

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result), "replacement with backup succeeds",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(original_path), "original backup exists", __FILE__, __LINE__);

	df_array backup_bytes;
	df_array_init(&backup_bytes, 1);
	(void)df_test_read_file(original_path, &backup_bytes);
	DD_EXPECT_BYTES(t, dd_view_u8_make(original, sizeof original), df_array_bytes(&backup_bytes));
	df_array_free(&backup_bytes);

	df_expect_bool_eq(t, true, storage->result.coherent_handle.native != 0, "replacement returns coherent handle",
	                  __FILE__, __LINE__);
	if (storage->result.coherent_handle.native != 0)
	{
		uint8_t actual[3] = {0};
		size_t got = 0;
		(void)sys_file_read_at(&storage->result.coherent_handle, 0, dd_slice_of(actual, sizeof actual), &got, NULL);
		DD_EXPECT_BYTES(t, dd_view_u8_make(updated, sizeof updated), dd_view_u8_make(actual, got));
		sys_file_close(&storage->result.coherent_handle);
	}
	(void)sys_path_delete(original_path, NULL);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_report_move_or_copy_collision_paths(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t sf_buf[DF_PATH_CAP];
		uint8_t of_buf[DF_PATH_CAP];
		df_move_or_copy_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t sfile_buf[DF_PATH_CAP];
	uint8_t ofile_buf[DF_PATH_CAP];
	uint8_t inside_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("move-copy"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = path_join(root, df_cs("source"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string target = path_join(root, df_cs("target"), dd_slice_of(storage->dst_buf, sizeof storage->dst_buf));
	const dd_string source_folder = path_join(source, df_cs("album"),
	                                          dd_slice_of(storage->sf_buf, sizeof storage->sf_buf));
	const dd_string occupied_folder = path_join(target, df_cs("album"),
	                                            dd_slice_of(storage->of_buf, sizeof storage->of_buf));
	(void)sys_dir_create_chain(source_folder, NULL);
	(void)sys_dir_create_chain(occupied_folder, NULL);

	const dd_string source_file = path_join(source, df_cs("photo.txt"), dd_slice_of(sfile_buf, sizeof sfile_buf));
	const dd_string occupied_file = path_join(target, df_cs("photo.txt"), dd_slice_of(ofile_buf, sizeof ofile_buf));
	const dd_string inside_file = path_join(source_folder, df_cs("inside.txt"),
	                                        dd_slice_of(inside_buf, sizeof inside_buf));
	const uint8_t contents[1] = {1};
	df_test_write_file(source_file, dd_view_u8_make(contents, 1));
	df_test_write_file(occupied_file, dd_view_u8_make(contents, 1));
	df_test_write_file(inside_file, dd_view_u8_make(contents, 1));

	const dd_string src_files[1] = {source_file};
	const dd_string src_folders[1] = {source_folder};
	store_move_or_copy(&storage->result, (dd_view_string){src_files, 1}, (dd_view_string){src_folders, 1}, target,
	                   false, false);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), "copy with collisions succeeds",
	                  __FILE__, __LINE__);
	df_expect_u64_eq(t, 1, (uint64_t)storage->result.created_files.count, "one created file reported", __FILE__,
	                 __LINE__);
	df_expect_u64_eq(t, 1, (uint64_t)storage->result.created_folders.count, "one created folder reported", __FILE__,
	                 __LINE__);
	if (storage->result.created_files.count > 0)
	{
		const dd_string created_f = *(const dd_string*)df_array_at(&storage->result.created_files, 0);
		df_expect_text_ineq(t, occupied_file, created_f, "renamed file path reported", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists(created_f), "reported file exists", __FILE__, __LINE__);
	}
	if (storage->result.created_folders.count > 0)
	{
		const dd_string created_d = *(const dd_string*)df_array_at(&storage->result.created_folders, 0);
		df_expect_text_ineq(t, occupied_folder, created_d, "renamed folder path reported", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists(created_d), "reported folder exists", __FILE__, __LINE__);
	}
	df_move_or_copy_result_free(&storage->result);
	delete_tree(root);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_fail_replace_when_flush_fails(dd_test* t)
{
	struct
	{
		df_file_op_result result;
		df_file_op_result real_result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	store_flush_result(&storage->result, false, df_cs("flush failed"));
	df_expect_bool_eq(t, true, df_file_op_result_failed(&storage->result), "failed flush stops replacement", __FILE__,
	                  __LINE__);
	df_expect_text_ieq(t, df_cs("flush failed"), df_cs(storage->result.error_message), "flush error preserved",
	                   __FILE__, __LINE__);

	if (is_windows_os())
	{
		/* Holding the replacement open is what makes the flush fail, and that is Windows' mandatory
		   locking. A POSIX open descriptor denies nothing, so there is no failure here to observe. */
		uint8_t dest_buf[DF_PATH_CAP];
		uint8_t repl_buf[DF_PATH_CAP];
		const dd_string destination = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(dest_buf, sizeof dest_buf));
		const dd_string replacement = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(repl_buf, sizeof repl_buf));
		const uint8_t original[3] = {1, 2, 3};
		const uint8_t updated[3] = {4, 5, 6};
		df_test_write_file(destination, dd_view_u8_make(original, sizeof original));
		df_test_write_file(replacement, dd_view_u8_make(updated, sizeof updated));

		sys_file locked = {0};
		const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
		df_expect_bool_eq(t, true, sys_file_open(replacement, mode, &locked, NULL) == DD_OK, "replacement locked",
		                  __FILE__, __LINE__);

		store_replacement(&storage->real_result, destination, replacement, false);
		sys_file_close(&locked);
		df_expect_bool_eq(t, true, df_file_op_result_failed(&storage->real_result),
		                  "real flush failure stops replacement", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, storage->real_result.error_message[0] != '\0', "real flush error reported", __FILE__,
		                  __LINE__);

		df_array dest_bytes;
		df_array_init(&dest_bytes, 1);
		(void)df_test_read_file(destination, &dest_bytes);
		DD_EXPECT_BYTES(t, dd_view_u8_make(original, sizeof original), df_array_bytes(&dest_bytes));
		df_array_free(&dest_bytes);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

/* The failure this cleans up after is induced by holding the destination open, which denies the
   write only where locking is mandatory. POSIX has no equivalent, so the failure cannot be staged
   here and the cleanup it proves has no way to be observed. */
static void should_cleanup_failed_update_temps(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (!is_windows_os())
	{
		dd_test_skip(t, "mandatory file locking is Windows-only");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	uint8_t scratch_buf[DF_PATH_CAP];
	uint8_t dest_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string scratch = df_test_temps_next_folder(df_cs("update-temps"),
	                                                    dd_slice_of(scratch_buf, sizeof scratch_buf));
	const dd_string destination = path_join(scratch, df_cs("dest.jpg"), dd_slice_of(dest_buf, sizeof dest_buf));
	copy_test_file(src_path, destination);

	sys_file locked = {0};
	const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, 0, 0, false};
	df_expect_bool_eq(t, true, sys_file_open(destination, mode, &locked, NULL) == DD_OK, "destination locked", __FILE__,
	                  __LINE__);

	df_metadata_edits_init(&storage->edits);
	storage->edits.has_rating = true;
	storage->edits.rating = 3;

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update_in_place(&storage->result, &ff, destination, &storage->edits, NULL, NULL, false,
	                           df_string_empty(), NULL);
	sys_file_close(&locked);

	df_expect_bool_eq(t, true, df_file_op_result_failed(&storage->result.op), "locked update fails", __FILE__,
	                  __LINE__);

	bool leaked = false;
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	uint8_t pack_buf[4096];
	dd_pack pack = {dd_slice_of(pack_buf, sizeof pack_buf), t->alloc, 0, 0, false};
	const dd_block* listing = NULL;
	if (sys_listing_list(scratch, false, &arena, &pack, &listing, NULL) == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (!df_text_ieq(name, df_cs("dest.jpg")) && txt_str_starts(name, df_cs("diffractor_")))
			{
				leaked = true;
			}
		}
		if (pack.allocated)
		{
			dd_block_free(listing, t->alloc);
		}
	}
	dd_arena_free(&arena);
	df_expect_bool_eq(t, false, leaked, "failed update removes temporary files", __FILE__, __LINE__);

	df_file_update_result_free(&storage->result);
	df_files_free(&ff);
	df_metadata_edits_free(&storage->edits);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* A read-only source written to another path was staged as a read-only copy: the write to it was
   refused, and so was the cleanup, which left a full copy behind in the destination folder. */
static void should_write_a_read_only_source_to_another_path(dd_test* t)
{
	struct
	{
		uint8_t src_fixture_buf[DF_PATH_CAP];
		uint8_t scratch_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	if (!is_windows_os())
	{
		dd_test_skip(t, "mandatory read-only attribute check is Windows-only");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	uint8_t source_buf[DF_PATH_CAP];
	uint8_t dest_buf[DF_PATH_CAP];

	const dd_string src_fixture = test_file_in(df_cs("Test.jpg"),
	                                           dd_slice_of(storage->src_fixture_buf, sizeof storage->src_fixture_buf));
	const dd_string scratch = df_test_temps_next_folder(df_cs("read-only-source"),
	                                                    dd_slice_of(storage->scratch_buf, sizeof storage->scratch_buf));
	const dd_string source = path_join(scratch, df_cs("source.jpg"), dd_slice_of(source_buf, sizeof source_buf));
	const dd_string destination = path_join(scratch, df_cs("copy.jpg"), dd_slice_of(dest_buf, sizeof dest_buf));
	copy_test_file(src_fixture, source);

	sys_file_info fi = {0};
	(void)sys_path_info(source, &fi, NULL);
	(void)sys_path_set_attributes(source, fi.attributes | SYS_ATTR_READ_ONLY, NULL);
	(void)sys_path_info(source, &fi, NULL);
	df_expect_bool_eq(t, true, (fi.attributes & SYS_ATTR_READ_ONLY) != 0, "the source is read-only", __FILE__,
	                  __LINE__);

	df_metadata_edits_init(&storage->edits);
	storage->edits.has_rating = true;
	storage->edits.rating = 3;

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update(&storage->result, &ff, source, destination, &storage->edits, NULL, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op),
	                  "a read-only source is written to another path", __FILE__, __LINE__);

	bool stage_left = false;
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	uint8_t pack_buf[4096];
	dd_pack pack = {dd_slice_of(pack_buf, sizeof pack_buf), t->alloc, 0, 0, false};
	const dd_block* listing = NULL;
	if (sys_listing_list(scratch, false, &arena, &pack, &listing, NULL) == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (txt_str_starts(name, df_cs("diffractor_")))
			{
				stage_left = true;
			}
		}
		if (pack.allocated)
		{
			dd_block_free(listing, t->alloc);
		}
	}
	dd_arena_free(&arena);
	df_expect_bool_eq(t, false, stage_left, "and no staged copy is left behind", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists(destination), "the copy is written", __FILE__, __LINE__);

	(void)sys_path_set_attributes(source, fi.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, NULL);
	df_file_update_result_free(&storage->result);
	df_files_free(&ff);
	df_metadata_edits_free(&storage->edits);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_settle_transport_stream_extension_by_header(dd_test* t)
{
	df_expect_bool_eq(t, true, df_files_has_media_header_rule(df_cs(".ts")),
	                  "the transport stream extension has a header rule", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_files_has_media_header_rule(df_cs("m2ts")), "the rule ignores a leading dot",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_files_has_media_header_rule(df_cs(".mp4")),
	                  "an unambiguous extension is left to the decoder", __FILE__, __LINE__);

	/* libfiles tells a transport stream by its packets, whatever their size and wherever the capture began. */
	uint8_t header[DF_MEDIA_HEADER_PROBE_BYTES];
	memset(header, 0, sizeof header);
	for (size_t i = 0; i < 4; ++i)
	{
		header[i * 188] = 0x47;
	}
	df_expect_bool_eq(t, true, df_files_media_header_matches(df_cs(".ts"), dd_view_u8_make(header, sizeof header)),
	                  "a broadcast packet run is accepted", __FILE__, __LINE__);

	/* A TypeScript file that opens with 'G' (0x47) matches the sync byte but not the packet run. */
	const dd_string typescript = df_cs("Get the exported type before anything else is imported;\n");
	memset(header, 0, sizeof header);
	memcpy(header, typescript.p, typescript.len);
	df_expect_bool_eq(t, false, df_files_media_header_matches(df_cs(".ts"), dd_view_u8_make(header, typescript.len)),
	                  "TypeScript source is not mistaken for a transport stream", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_files_media_header_matches(df_cs(".mp4"), dd_view_u8_make(header, typescript.len)),
	                  "an extension with no rule always matches", __FILE__, __LINE__);
}

static void should_fail_webp_save_when_metadata_chunk_insertion_fails(dd_test* t)
{
	const df_image* surface = make_gradient_surface(16, 16);
	if (!DD_EXPECT(t, surface != NULL))
	{
		return;
	}
	df_file_encode_params params = df_file_encode_params_default();
	params.webp_lossless = true;

	/* ICCP */
	const uint8_t icc_bytes[4] = {1, 2, 3, 4};
	lf_embedded_metadata icc = {0};
	icc.icc = dd_view_u8_make(icc_bytes, sizeof icc_bytes);
	df_files_test_fail_next_webp_chunk(df_cs("ICCP"));
	df_encoded_image* saved = df_save_webp(surface, &icc, &params, NULL);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(saved), "ICCP insertion failure fails the save", __FILE__,
	                  __LINE__);
	df_encoded_image_release(saved);

	/* EXIF */
	const uint8_t exif_bytes[10] = {'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 0x2a, 0};
	lf_embedded_metadata exif = {0};
	exif.exif = dd_view_u8_make(exif_bytes, sizeof exif_bytes);
	df_files_test_fail_next_webp_chunk(df_cs("EXIF"));
	saved = df_save_webp(surface, &exif, &params, NULL);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(saved), "EXIF insertion failure fails the save", __FILE__,
	                  __LINE__);
	df_encoded_image_release(saved);

	/* Orientation-only EXIF */
	df_image* rotated = df_image_copy(df_image_view(surface));
	if (rotated != NULL)
	{
		rotated->orientation = DD_ORIENTATION_RIGHT_TOP;
		const lf_embedded_metadata empty_meta = {0};
		df_files_test_fail_next_webp_chunk(df_cs("EXIF"));
		saved = df_save_webp(rotated, &empty_meta, &params, NULL);
		df_expect_bool_eq(t, false, df_encoded_image_is_valid(saved),
		                  "EXIF orientation insertion failure fails the save", __FILE__, __LINE__);
		df_encoded_image_release(saved);
		df_image_release(rotated);
	}

	/* XMP */
	df_array xmp_bytes;
	df_array_init(&xmp_bytes, 1);
	make_test_xmp_packet(df_cs("<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">webp</rdf:li></rdf:Alt></dc:title>"),
	                     &xmp_bytes);
	lf_embedded_metadata xmp = {0};
	xmp.xmp = df_array_bytes(&xmp_bytes);
	df_files_test_fail_next_webp_chunk(df_cs("XMP "));
	saved = df_save_webp(surface, &xmp, &params, NULL);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(saved), "XMP  insertion failure fails the save", __FILE__,
	                  __LINE__);
	df_encoded_image_release(saved);
	df_array_free(&xmp_bytes);
	df_image_release(surface);
}

static void should_scan_d64(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t pack_buf[8192];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string load_path = test_subfile_in(df_cs("retro"), df_cs("Ace of Aces (Europe).D64"),
	                                            dd_slice_of(storage->load_buf, sizeof storage->load_buf));

	df_array loaded;
	df_array_init(&loaded, 1);
	(void)df_test_read_file(load_path, &loaded);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	dd_pack pack = {dd_slice_of(storage->pack_buf, sizeof storage->pack_buf), t->alloc, 0, 0, false};
	const c64_listing* contents = NULL;
	(void)c64_list_media(df_array_bytes(&loaded), &scratch, &pack, &contents);

	const c64_listing_row_list rows = contents != NULL ? c64_listing_rows(contents) : (c64_listing_row_list){NULL, 0};
	const dd_string first_text = rows.len > 0 ? c64_listing_row_text(contents, rows.p) : df_string_empty();

	df_expect_size_eq(t, 4, rows.len, "d64 rows", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("147 \"ACE OF ACES+    \" PRG"), first_text, "d64 first row", __FILE__, __LINE__);

	if (pack.allocated && contents != NULL)
	{
		dd_block_free(&contents->block, t->alloc);
	}
	dd_arena_free(&scratch);
	df_array_free(&loaded);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* Archive previews must distinguish an empty stored ZIP member from an unavailable packed size. */
static void should_scan_archive(dd_test* t)
{
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("benchmarks.zip"), dd_slice_of(load_buf, sizeof load_buf));

	df_array contents;
	df_array_init(&contents, sizeof(df_archive_item));
	(void)df_files_list_archive(load_path, &contents);

	df_expect_size_eq(t, 2, contents.count, "archive benchmarks.zip count", __FILE__, __LINE__);
	if (contents.count > 0)
	{
		const df_archive_item* first = (const df_archive_item*)df_array_at(&contents, 0);
		df_expect_text_ieq(t, df_cs("PXL_20240404_074316577.jpg"), df_cs(first->filename), "archive first entry",
		                   __FILE__, __LINE__);
		df_expect_u64_eq(t, 415205, first->uncompressed_size, "original size preserved", __FILE__, __LINE__);
		df_expect_u64_eq(t, 413097, first->compressed_size, "first ZIP central directory size", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, first->compressed_size_known && first->compressed_text[0] != 0,
		                  "the preview shows the packed size", __FILE__, __LINE__);
	}
	if (contents.count > 1)
	{
		const df_archive_item* second = df_array_at(&contents, 1);
		df_expect_u64_eq(t, 242239, second->compressed_size, "second ZIP central directory size", __FILE__, __LINE__);
	}

	/* Python zipfile: a stored member named 'empty', length zero. */
	static const uint8_t empty_zip[] = {
	    80, 75, 3, 4, 20, 0, 0, 0, 0, 0, 0, 0, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0,
	    'e', 'm', 'p', 't', 'y',
	    80, 75, 1, 2, 20, 0, 20, 0, 0, 0, 0, 0, 0, 0, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0,
	    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 128, 1, 0, 0, 0, 0, 'e', 'm', 'p', 't', 'y',
	    80, 75, 5, 6, 0, 0, 0, 0, 1, 0, 1, 0, 51, 0, 0, 0, 35, 0, 0, 0, 0, 0};
	const dd_string path = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(load_buf, sizeof load_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, dd_view_u8_make(empty_zip, sizeof empty_zip)),
	                  "empty entry fixture written", __FILE__, __LINE__);
	const size_t before = contents.count;
	df_expect_bool_eq(t, true, df_files_list_archive(path, &contents) == DD_OK, "empty member listed", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, before + 1, contents.count, "one empty member appended", __FILE__, __LINE__);
	if (contents.count > before)
	{
		const df_archive_item* empty = df_array_at(&contents, before);
		df_expect_bool_eq(t, true, empty->compressed_size_known, "a stored zero is known", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("0 bytes"), df_cs(empty->compressed_text), "real zero remains visible", __FILE__,
		                   __LINE__);
	}
	df_array_free(&contents);
}

static void should_detect_tiff_by_version(dd_test* t)
{
	/* The byte-order mark alone is shared with plenty of non-TIFF files, so the
	   version word decides: 42 is classic TIFF and 43 is BigTIFF. */
	const uint8_t little_endian_42[8] = {'I', 'I', 42, 0, 8, 0, 0, 0};
	const uint8_t big_endian_42[8] = {'M', 'M', 0, 42, 0, 0, 0, 8};
	const uint8_t big_endian_43[8] = {'M', 'M', 0, 43, 0, 8, 0, 0};
	const uint8_t not_tiff[8] = {'I', 'I', 'B', 'M', 0, 0, 0, 0};

	df_expect_bool_eq(t, true,
	                  lf_detect_image_format(dd_view_u8_make(little_endian_42, sizeof little_endian_42)) ==
	                      LF_IMAGE_FORMAT_TIFF,
	                  "little endian tiff", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  lf_detect_image_format(dd_view_u8_make(big_endian_42, sizeof big_endian_42)) ==
	                      LF_IMAGE_FORMAT_TIFF,
	                  "big endian tiff", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  lf_detect_image_format(dd_view_u8_make(big_endian_43, sizeof big_endian_43)) ==
	                      LF_IMAGE_FORMAT_TIFF,
	                  "big endian bigtiff", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  lf_detect_image_format(dd_view_u8_make(not_tiff, sizeof not_tiff)) == LF_IMAGE_FORMAT_UNKNOWN,
	                  "not tiff", __FILE__, __LINE__);
}

/* Each still format is one entry in files.cpp's s_still_formats. Its file type still has to take its
   place in the extension table, and libfiles has to name it from its signature - a format added to one
   and not the others is what this exists to catch. */
static void should_register_every_still_format(dd_test* t)
{
	static const uint8_t sig_psd[] = {'8', 'B', 'P', 'S'};
	static const uint8_t sig_gif[] = {'G', 'I', 'F', '8', '9', 'a'};
	static const uint8_t sig_jxl[] = {0xFF, 0x0A, 0x00, 0x00};
	static const uint8_t sig_webp[] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P'};
	static const uint8_t sig_jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0};
	static const uint8_t sig_bmp[] = {'B', 'M', 0, 0};
	static const uint8_t sig_png[] = {0x89, 'P', 'N', 'G'};
	static const uint8_t sig_tiff[] = {'I', 'I', 42, 0};
	static const uint8_t sig_heif[] = {0, 0, 0, 0x18, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'c'};

	const struct
	{
		lf_image_format format;
		dd_view_u8 sig;
	} signatures[] = {
		{LF_IMAGE_FORMAT_PSD, {sig_psd, sizeof sig_psd}},    {LF_IMAGE_FORMAT_GIF, {sig_gif, sizeof sig_gif}},
		{LF_IMAGE_FORMAT_JXL, {sig_jxl, sizeof sig_jxl}},    {LF_IMAGE_FORMAT_WEBP, {sig_webp, sizeof sig_webp}},
		{LF_IMAGE_FORMAT_JPEG, {sig_jpeg, sizeof sig_jpeg}}, {LF_IMAGE_FORMAT_BMP, {sig_bmp, sizeof sig_bmp}},
		{LF_IMAGE_FORMAT_PNG, {sig_png, sizeof sig_png}},    {LF_IMAGE_FORMAT_TIFF, {sig_tiff, sizeof sig_tiff}},
		{LF_IMAGE_FORMAT_HEIF, {sig_heif, sizeof sig_heif}},
	};

	uint32_t seen_mask = 0;
	const df_still_format_view stills = df_still_formats();
	for (size_t i = 0; i < stills.len; ++i)
	{
		const df_still_format* still = &stills.p[i];
		const uint32_t bit = UINT32_C(1) << (uint32_t)still->format;
		df_expect_bool_eq(t, true, (seen_mask & bit) == 0, "still format has one entry", __FILE__, __LINE__);
		seen_mask |= bit;

		bool detected = false;
		for (size_t s = 0; s < sizeof signatures / sizeof signatures[0]; ++s)
		{
			if (signatures[s].format == still->format)
			{
				detected = lf_detect_image_format(signatures[s].sig) == still->format;
				break;
			}
		}
		df_expect_bool_eq(t, true, detected, "still format is detected", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, still->scan != NULL, "still format is scanned", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, still->encoded == DF_IMAGE_FORMAT_UNKNOWN || still->decode != NULL,
		                  "still format kept encoded can still be decoded", __FILE__, __LINE__);

		/* Walk comma/space-separated extensions in still->extensions. */
		size_t pos = 0;
		while (pos < still->extensions.len)
		{
			while (pos < still->extensions.len && (still->extensions.p[pos] == ' ' || still->extensions.p[pos] == ','))
			{
				pos += 1;
			}
			const size_t start = pos;
			while (pos < still->extensions.len && still->extensions.p[pos] != ' ' && still->extensions.p[pos] != ',')
			{
				pos += 1;
			}
			if (pos > start)
			{
				const dd_string ext = dd_string_make(still->extensions.p + start, pos - start);
				char fname[64];
				(void)snprintf(fname, sizeof fname, "x.%.*s", (int)ext.len, (const char*)ext.p);
				const df_file_type_ref ft = df_files_file_type_from_name(df_cs(fname));
				df_expect_bool_eq(t, true,
				                  dd_string_eq(ft->extension, still->extensions) &&
				                      dd_string_eq(ft->text, still->description) && ft->traits == still->traits,
				                  "extension registers as its still format", __FILE__, __LINE__);
			}
		}
	}

	df_expect_bool_eq(t, true, df_find_still_format(LF_IMAGE_FORMAT_UNKNOWN) == NULL, "unknown is not a format",
	                  __FILE__, __LINE__);
}

/* ---- Codec decode & JPEG tests ------------------------------------------------------------------------------- */

static void should_scan_and_load_bitmap_psd(dd_test* t)
{
	/* A minimal uncompressed 1-bit-per-pixel bitmap-mode psd. Photoshop stores
	   bitmap mode inverted, so a set bit is black and a clear bit is white. */
	const uint8_t bitmap_psd[] = {
		'8',  'B',  'P', 'S', 0, 1, /* signature and version */
		0,    0,    0,   0,   0, 0, /* reserved */
		0,    1,                    /* channels */
		0,    0,    0,   2,         /* rows */
		0,    0,    0,   16,        /* columns */
		0,    1,                    /* depth */
		0,    0,                    /* mode - bitmap */
		0,    0,    0,   0,         /* colour mode data length */
		0,    0,    0,   0,         /* image resource length */
		0,    0,    0,   0,         /* layer and mask length */
		0,    0,                    /* compression - none */
		0xAA, 0x0F,                 /* row 0: 10101010 00001111 */
		0x00, 0xFF                  /* row 1: 00000000 11111111 */
	};

	dd_view_file scan_stream_vf = {dd_view_u8_make(bitmap_psd, sizeof bitmap_psd)};
	const dd_file_reader scan_stream = dd_view_file_reader(&scan_stream_vf);
	df_file_scan_result scanned = df_scan_photo(&scan_stream, LF_SCAN_INTENT_INDEX, false, NULL);

	df_expect_bool_eq(t, true, scanned.success, "bitmap psd scanned", __FILE__, __LINE__);
	df_expect_u32_eq(t, 16u, scanned.width, "bitmap psd width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2u, scanned.height, "bitmap psd height", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("mono"), scanned.pixel_format, "bitmap psd pixel format", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);

	const df_image* surface = df_load_psd(dd_view_u8_make(bitmap_psd, sizeof bitmap_psd), NULL, false);
	df_expect_bool_eq(t, true, surface != NULL, "bitmap psd loaded", __FILE__, __LINE__);
	if (surface == NULL)
	{
		return;
	}
	df_expect_i32_eq(t, 16, surface->pixels.width, "bitmap psd surface width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, surface->pixels.height, "bitmap psd surface height", __FILE__, __LINE__);

	const uint32_t black = 0x000000u;
	const uint32_t white = 0xFFFFFFu;
	df_expect_u32_eq(t, black, surface_pixel(surface, 0, 0) & 0xFFFFFFu, "bitmap psd 0,0 is black", __FILE__, __LINE__);
	df_expect_u32_eq(t, white, surface_pixel(surface, 1, 0) & 0xFFFFFFu, "bitmap psd 1,0 is white", __FILE__, __LINE__);
	df_expect_u32_eq(t, white, surface_pixel(surface, 8, 0) & 0xFFFFFFu, "bitmap psd 8,0 is white", __FILE__, __LINE__);
	df_expect_u32_eq(t, black, surface_pixel(surface, 12, 0) & 0xFFFFFFu, "bitmap psd 12,0 is black", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, white, surface_pixel(surface, 0, 1) & 0xFFFFFFu, "bitmap psd 0,1 is white", __FILE__, __LINE__);
	df_expect_u32_eq(t, black, surface_pixel(surface, 15, 1) & 0xFFFFFFu, "bitmap psd 15,1 is black", __FILE__,
	                 __LINE__);

	df_image_release(surface);
}

static void make_lab_psd(dd_view_u8 l, dd_view_u8 a, dd_view_u8 b, df_array* psd)
{
	const uint8_t sig[4] = {'8', 'B', 'P', 'S'};
	(void)append_bytes(psd, sig, 4);
	append_be16(psd, 1);
	for (int i = 0; i < 6; ++i)
	{
		(void)append_u8(psd, 0);
	}
	append_be16(psd, 3);
	append_be32(psd, 1);
	append_be32(psd, (uint32_t)l.len);
	append_be16(psd, 8);
	append_be16(psd, 9);
	append_be32(psd, 0);
	append_be32(psd, 0);
	append_be32(psd, 0);
	append_be16(psd, 0);
	(void)append_bytes(psd, l.p, l.len);
	(void)append_bytes(psd, a.p, a.len);
	(void)append_bytes(psd, b.p, b.len);
}

static void should_convert_psd_lab_samples_to_lab_coordinates(dd_test* t)
{
	const uint8_t l[5] = {0, 64, 128, 191, 255};
	const uint8_t a[5] = {128, 128, 128, 128, 128};
	const uint8_t b[5] = {128, 128, 128, 128, 128};
	df_array psd;
	df_array_init(&psd, 1);
	make_lab_psd(dd_view_u8_make(l, 5), dd_view_u8_make(a, 5), dd_view_u8_make(b, 5), &psd);

	const df_image* surface = df_load_psd(df_array_bytes(&psd), NULL, false);
	df_array_free(&psd);
	df_expect_bool_eq(t, true, surface != NULL, "Lab PSD loaded", __FILE__, __LINE__);
	if (surface == NULL)
	{
		return;
	}

	const uint32_t black = surface_pixel(surface, 0, 0);
	const uint32_t mid25 = surface_pixel(surface, 1, 0);
	const uint32_t mid50 = surface_pixel(surface, 2, 0);
	const uint32_t mid75 = surface_pixel(surface, 3, 0);
	const uint32_t white = surface_pixel(surface, 4, 0);

	const uint32_t black_r = (black >> 16) & 0xFFu;
	const uint32_t black_g = (black >> 8) & 0xFFu;
	const uint32_t black_b = black & 0xFFu;
	df_expect_bool_eq(t, true, black_r < 4u && black_g < 4u && black_b < 4u, "Lab black is black", __FILE__, __LINE__);

	const int32_t mid50_r = (int32_t)((mid50 >> 16) & 0xFFu);
	const int32_t mid50_g = (int32_t)((mid50 >> 8) & 0xFFu);
	const int32_t mid50_b = (int32_t)(mid50 & 0xFFu);
	df_expect_bool_eq(t, true, abs(mid50_r - mid50_g) <= 2 && abs(mid50_g - mid50_b) <= 2,
	                  "Lab neutral gray is neutral", __FILE__, __LINE__);

	df_expect_near(t, 59.0, (double)((mid25 >> 16) & 0xFFu), 1.0, "Lab L25 sRGB", __FILE__, __LINE__);
	df_expect_near(t, 119.0, (double)mid50_r, 1.0, "Lab L50 sRGB", __FILE__, __LINE__);
	df_expect_near(t, 185.0, (double)((mid75 >> 16) & 0xFFu), 1.0, "Lab L75 sRGB", __FILE__, __LINE__);

	const uint32_t white_r = (white >> 16) & 0xFFu;
	const uint32_t white_g = (white >> 8) & 0xFFu;
	const uint32_t white_b = white & 0xFFu;
	df_expect_bool_eq(t, true, white_r > 250u && white_g > 250u && white_b > 250u, "Lab white is white", __FILE__,
	                  __LINE__);

	df_image_release(surface);
}

static void make_psd_prefix(uint16_t channels, uint32_t rows, uint32_t columns, uint16_t depth, uint16_t mode,
                            uint32_t color_len, uint32_t resource_len, df_array* psd)
{
	const uint8_t sig[4] = {'8', 'B', 'P', 'S'};
	(void)append_bytes(psd, sig, 4);
	append_be16(psd, 1);
	for (int i = 0; i < 6; ++i)
	{
		(void)append_u8(psd, 0);
	}
	append_be16(psd, channels);
	append_be32(psd, rows);
	append_be32(psd, columns);
	append_be16(psd, depth);
	append_be16(psd, mode);
	append_be32(psd, color_len);
	append_be32(psd, resource_len);
}

static void should_bound_psd_resource_allocations(dd_test* t)
{
	df_array prefix;
	df_array_init(&prefix, 1);
	const uint32_t res_len = 16u * 1024u * 1024u + 1u;
	make_psd_prefix(3, 1, 1, 8, 3, 0, res_len, &prefix);

	recording_file_ctx ctx = {df_array_bytes(&prefix), (uint64_t)prefix.count + res_len, 0, 0};
	const dd_file_reader reader = {recording_file_size, recording_file_read_at, &ctx};
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);

	df_expect_bool_eq(t, true, scanned.success, "oversized resource section is a bounded scan", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_scan_result_iptc_bytes(&scanned).len == 0, "oversized resource is not published",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ctx.max_read < TEST_256K, "oversized resource bytes are skipped, not allocated",
	                  __FILE__, __LINE__);

	df_file_scan_result_free(&scanned);
	df_array_free(&prefix);
}

static void should_read_small_psd_metadata_after_large_unused_resource(dd_test* t)
{
	const uint8_t exif[10] = {'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 0x2a, 0};
	df_array resources;
	df_array_init(&resources, 1);
	append_photoshop_resource(&resources, 0x0422, df_string_empty(), dd_view_u8_make(exif, sizeof exif));

	df_array large_unused;
	df_array_init(&large_unused, 1);
	const size_t large_len = 16u * 1024u * 1024u;
	if (df_array_reserve(&large_unused, large_len) == DD_OK)
	{
		memset(large_unused.p, 0, large_len);
		large_unused.count = large_len;
		append_photoshop_resource(&resources, 0x03ed, df_string_empty(), df_array_bytes(&large_unused));
	}
	df_array_free(&large_unused);

	df_array data;
	df_array_init(&data, 1);
	make_psd_prefix(3, 1, 1, 8, 3, 0, (uint32_t)resources.count, &data);
	const size_t total_size = data.count + resources.count;
	(void)append_bytes(&data, resources.p, resources.count);
	df_array_free(&resources);

	recording_file_ctx ctx = {df_array_bytes(&data), (uint64_t)total_size, 0, 0};
	const dd_file_reader reader = {recording_file_size, recording_file_read_at, &ctx};
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);

	df_expect_bool_eq(t, true, scanned.success, "large unused resource section scans", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, dd_view_u8_make(exif, sizeof exif), df_file_scan_result_exif_bytes(&scanned));
	df_expect_bool_eq(t, true, ctx.max_read < TEST_256K, "unused large resource is skipped", __FILE__, __LINE__);

	df_file_scan_result_free(&scanned);
	df_array_free(&data);
}

static void should_load_valid_psd_indexed_palette(dd_test* t)
{
	df_array psd;
	df_array_init(&psd, 1);
	make_psd_prefix(1, 1, 1, 8, 2, 768, 0, &psd);
	/* Rewrite resource_len to palette: make_psd_prefix wrote color_len=768, resource_len=0.
	   Wait: make_psd_prefix already wrote both color_len=768 and resource_len=0; insert palette between them. */
	psd.count -= 4;
	uint8_t palette[768];
	memset(palette, 0, sizeof palette);
	palette[7] = 10;
	palette[256 + 7] = 20;
	palette[512 + 7] = 30;
	(void)append_bytes(&psd, palette, sizeof palette);
	append_be32(&psd, 0);     /* resources length */
	append_be32(&psd, 0);     /* layer and mask length */
	append_be16(&psd, 0);     /* raw compression */
	(void)append_u8(&psd, 7); /* palette index */

	const df_image* surface = df_load_psd(df_array_bytes(&psd), NULL, false);
	df_array_free(&psd);
	df_expect_bool_eq(t, true, surface != NULL, "indexed psd loaded", __FILE__, __LINE__);
	if (surface == NULL)
	{
		return;
	}
	const uint32_t c = surface_pixel(surface, 0, 0);
	df_expect_u32_eq(t, 10u, (c >> 16) & 0xFFu, "palette red", __FILE__, __LINE__);
	df_expect_u32_eq(t, 20u, (c >> 8) & 0xFFu, "palette green", __FILE__, __LINE__);
	df_expect_u32_eq(t, 30u, c & 0xFFu, "palette blue", __FILE__, __LINE__);
	df_image_release(surface);
}

static void should_keep_dimensions_from_truncated_gif(dd_test* t)
{
	/* A valid GIF89a header followed by an application extension declaring an 11-byte
	   identifier the file does not contain. The block walk cannot complete, but the
	   dimensions were read from the header before it and must survive it - otherwise the
	   scan is recorded as a failure and the file is re-scanned on every index pass. */
	const uint8_t truncated_gif[] = {
		'G',  'I',  'F',  '8',  '9',  'a',  0x40, 0x00, /* width 64 */
		0x20, 0x00,                                     /* height 32 */
		0x00, 0x00, 0x00, 0x21, 0xFF, 0x0B,
	};

	dd_view_file stream_vf = {dd_view_u8_make(truncated_gif, sizeof truncated_gif)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);

	df_expect_bool_eq(t, true, scanned.success, "truncated gif scanned", __FILE__, __LINE__);
	df_expect_u32_eq(t, 64u, scanned.width, "truncated gif width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 32u, scanned.height, "truncated gif height", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);
}

static void make_tiff_with_dimensions(uint32_t width, uint32_t height, df_array* buf)
{
	append_le16(buf, 0x4949);
	append_le16(buf, 42);
	append_le32(buf, 8); /* IFD0 offset */

	append_le16(buf, 2); /* entry count */
	append_le16(buf, 0x0100);
	append_le16(buf, 4);
	append_le32(buf, 1);
	append_le32(buf, width);

	append_le16(buf, 0x0101);
	append_le16(buf, 4);
	append_le32(buf, 1);
	append_le32(buf, height);

	append_le32(buf, 0); /* no IFD1 */
}

static void should_reject_absurd_tiff_dimensions(dd_test* t)
{
	df_array valid;
	df_array_init(&valid, 1);
	make_tiff_with_dimensions(64, 32, &valid);
	dd_view_file valid_stream_vf = {df_array_bytes(&valid)};
	const dd_file_reader valid_stream = dd_view_file_reader(&valid_stream_vf);
	df_file_scan_result scanned_valid = df_scan_photo(&valid_stream, LF_SCAN_INTENT_INDEX, false, NULL);
	df_expect_bool_eq(t, true, scanned_valid.success, "valid tiff scanned", __FILE__, __LINE__);
	df_expect_u32_eq(t, 64u, scanned_valid.width, "valid tiff width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 32u, scanned_valid.height, "valid tiff height", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned_valid);
	df_array_free(&valid);

	/* These are unvalidated 32-bit file fields. Cast into sizei this one turns negative, and
	   the decode budget it is later checked against then passes. */
	df_array absurd;
	df_array_init(&absurd, 1);
	make_tiff_with_dimensions(0xFFFFFFFFu, 0xFFFFFFFFu, &absurd);
	dd_view_file absurd_stream_vf = {df_array_bytes(&absurd)};
	const dd_file_reader absurd_stream = dd_view_file_reader(&absurd_stream_vf);
	df_file_scan_result scanned_absurd = df_scan_photo(&absurd_stream, LF_SCAN_INTENT_INDEX, false, NULL);
	df_expect_bool_eq(t, false, scanned_absurd.success, "absurd tiff rejected", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0u, scanned_absurd.width, "absurd tiff width cleared", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0u, scanned_absurd.height, "absurd tiff height cleared", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned_absurd);
	df_array_free(&absurd);
}

/* Indexing must not pay for an embedded thumbnail it will not use: extracting one reads the
   thumbnail's bytes off the file and copies them (EXIF/TIFF) or fully decodes them (HEIF). The scan
   asks for one only when a thumbnail is wanted, and this pins both halves of that - nothing when it
   is not, and still a thumbnail when it is. */
static void should_extract_embedded_thumbnails_only_on_demand(dd_test* t)
{
	/* Each is over the 256 KB in-memory limit, so the scan reaches them through the seek-and-read
	   stream rather than a span into an already-resident blob. */
	const char* const names[3] = {"Nikon.JPG", "IMG_0096.JPG", "melnik.heic"};
	for (size_t i = 0; i < 3; ++i)
	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = test_file_in(df_cs(names[i]), dd_slice_of(path_buf, sizeof path_buf));

		df_files ff;
		(void)df_files_init(&ff);
		df_file_scan_result indexed = df_ff_scan_file(&ff, path, df_string_empty());
		df_file_scan_result wanted = df_ff_scan_and_load_thumb(&ff, path, df_string_empty());

		df_expect_bool_eq(t, true, indexed.success, "metadata scan succeeded", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  df_encoded_image_is_valid(indexed.thumbnail_image) || indexed.thumbnail_surface != NULL,
		                  "metadata scan extracted no embedded thumbnail", __FILE__, __LINE__);

		/* The metadata a scan reports must not depend on whether a thumbnail was asked for. */
		df_expect_u32_eq(t, wanted.width, indexed.width, "width", __FILE__, __LINE__);
		df_expect_u32_eq(t, wanted.height, indexed.height, "height", __FILE__, __LINE__);
		df_expect_orientation_eq(t, wanted.orientation, indexed.orientation, "orientation", __FILE__, __LINE__);
		df_expect_date_eq(t, wanted.created_utc, indexed.created_utc, "created", __FILE__, __LINE__);

		df_expect_bool_eq(t, true,
		                  df_encoded_image_is_valid(wanted.thumbnail_image) || wanted.thumbnail_surface != NULL,
		                  "on-demand scan produced a thumbnail", __FILE__, __LINE__);

		df_file_scan_result_free(&wanted);
		df_file_scan_result_free(&indexed);
		df_files_free(&ff);
	}
}

/* An EXIF thumbnail can replace an already-loaded JFXX thumbnail. The test tally checks the displaced reference. */
static void should_release_a_thumbnail_replaced_by_exif(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	const df_image* first = make_gradient_surface(16, 16);
	const df_image* second = make_gradient_surface(24, 16);
	const df_encoded_image* jfxx = df_files_surface_to_image(&ff, first, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	const df_encoded_image* exif = df_files_surface_to_image(&ff, second, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	const dd_view_u8 a = df_encoded_image_data(jfxx);
	const dd_view_u8 b = df_encoded_image_data(exif);
	if (DD_EXPECT(t, a.len > 2 && a.len < 65000 && b.len > 2 && b.len < 65000))
	{
		static const uint8_t jfxx_header[] = {'J', 'F', 'X', 'X', 0, 0x10};
		df_array jpeg;
		df_array_init(&jpeg, 1);
		(void)append_bytes(&jpeg, a.p, 2);
		append_be16(&jpeg, 0xFFE0);
		append_be16(&jpeg, (uint16_t)(2 + sizeof jfxx_header + a.len));
		(void)append_bytes(&jpeg, jfxx_header, sizeof jfxx_header);
		(void)append_bytes(&jpeg, a.p, a.len);
		append_be16(&jpeg, 0xFFE1);
		append_be16(&jpeg, (uint16_t)(2 + sizeof DF_EXIF_SIGNATURE + 44 + b.len));
		(void)append_bytes(&jpeg, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
		append_le16(&jpeg, 0x4949);
		append_le16(&jpeg, 42);
		append_le32(&jpeg, 8);
		append_le16(&jpeg, 0);
		append_le32(&jpeg, 14); /* IFD1 follows empty IFD0. */
		append_le16(&jpeg, 2);
		append_le16(&jpeg, 0x0201);
		append_le16(&jpeg, 4);
		append_le32(&jpeg, 1);
		append_le32(&jpeg, 44); /* JPEG data follows IFD1. */
		append_le16(&jpeg, 0x0202);
		append_le16(&jpeg, 4);
		append_le32(&jpeg, 1);
		append_le32(&jpeg, (uint32_t)b.len);
		append_le32(&jpeg, 0);
		(void)append_bytes(&jpeg, b.p, b.len);
		(void)append_bytes(&jpeg, a.p + 2, a.len - 2);

		dd_view_file file = {df_array_bytes(&jpeg)};
		const dd_file_reader reader = dd_view_file_reader(&file);
		df_file_scan_result scanned = df_scan_photo_libfiles(&reader, LF_SCAN_INTENT_INDEX, true, &ff);
		DD_EXPECT(t, scanned.success);
		DD_EXPECT_EQ_U64(t, a.len, lf_scan_parts_bytes(scanned.still, LF_PART_JFIF_THUMBNAIL).len);
		DD_EXPECT_BYTES(t, b, df_encoded_image_data(scanned.thumbnail_image));
		df_file_scan_result_free(&scanned);
		df_array_free(&jpeg);
	}
	df_encoded_image_release(exif);
	df_encoded_image_release(jfxx);
	df_image_release(second);
	df_image_release(first);
	df_files_free(&ff);
}

/* A HEIF's thumbnail item is the thumbnail apply_scan_result keeps, so the scan stops there. Decoding the
   whole picture as well - the dearest thing a thumbnail scan can do - only made a second thumbnail that
   was thrown away. */
static void should_thumbnail_a_heif_from_its_thumbnail_item_alone(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs("melnik.heic"), dd_slice_of(path_buf, sizeof path_buf));
	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result scanned = df_ff_scan_and_load_thumb(&ff, path, df_string_empty());

	df_expect_bool_eq(t, true, scanned.thumbnail_surface != NULL, "the thumbnail item is decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(scanned.thumbnail_image),
	                  "the whole picture is not decoded to make another", __FILE__, __LINE__);

	df_file_scan_result_free(&scanned);
	df_files_free(&ff);
}

static bool decode_heic_thumbnail_with(dd_view_u8 bytes, const char* decoder_id, df_array* out_pixels)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_decoding_options* options = heif_decoding_options_alloc();
	struct heif_image_handle* primary = NULL;
	struct heif_image_handle* thumbnail = NULL;
	struct heif_image* image = NULL;
	heif_item_id thumbnail_id = 0;
	if (options != NULL)
	{
		options->decoder_id = decoder_id;
	}

	bool ok = false;
	if (ctx != NULL && options != NULL &&
	    heif_context_read_from_memory_without_copy(ctx, bytes.p, bytes.len, NULL).code == heif_error_Ok &&
	    heif_context_get_primary_image_handle(ctx, &primary).code == heif_error_Ok &&
	    heif_image_handle_get_list_of_thumbnail_IDs(primary, &thumbnail_id, 1) == 1 &&
	    heif_image_handle_get_thumbnail(primary, thumbnail_id, &thumbnail).code == heif_error_Ok &&
	    heif_decode_image(thumbnail, &image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, options).code ==
	        heif_error_Ok)
	{
		int stride = 0;
		const uint8_t* plane = heif_image_get_plane_readonly(image, heif_channel_interleaved, &stride);
		const int height = heif_image_get_height(image, heif_channel_interleaved);
		if (plane != NULL && stride > 0 && height > 0)
		{
			ok = append_bytes(out_pixels, plane, (size_t)stride * (size_t)height) == DD_OK;
		}
	}

	heif_image_release(image);
	heif_image_handle_release(thumbnail);
	heif_image_handle_release(primary);
	heif_decoding_options_free(options);
	heif_context_free(ctx);
	return ok;
}

/* libheif's plugin priority would decode HEIC's HEVC with libde265. FFmpeg's decoder gives the same
   pixels in about two thirds of the time, so HEVC images are named to it - and only HEVC images,
   because a named decoder takes whatever codec the image holds. HEVC decoding is bit-exact by
   specification, so the two decoders must agree. They do on 64-bit; libde265's 32-bit build does not
   (on this thumbnail 32,462 of 589,824 samples, off by up to 132, while FFmpeg's 32-bit decode matches
   both 64-bit ones), which is a second reason HEVC goes to FFmpeg and why only 64-bit compares them. */
static void should_decode_heic_hevc_with_ffmpeg(dd_test* t)
{
	const char* hevc_decoder = df_heif_hevc_decoder_id();
	df_expect_text_ieq(t, df_cs("ffmpeg"), df_cs(hevc_decoder != NULL ? hevc_decoder : ""),
	                   "libheif carries FFmpeg's HEVC decoder", __FILE__, __LINE__);

	uint8_t melnik_buf[DF_PATH_CAP];
	uint8_t avif_buf[DF_PATH_CAP];
	const dd_string melnik_path = test_file_in(df_cs("melnik.heic"), dd_slice_of(melnik_buf, sizeof melnik_buf));
	const dd_string avif_path = test_file_in(df_cs("hato.profile0.10bpc.yuv420.avif"),
	                                         dd_slice_of(avif_buf, sizeof avif_buf));

	sys_file f_melnik = {0};
	const sys_open_mode rmode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(melnik_path, rmode, &f_melnik, NULL) == DD_OK)
	{
		const dd_file_reader reader = sys_file_reader(&f_melnik);
		const char* id = df_heif_primary_decoder_id(&reader);
		df_expect_text_ieq(t, df_cs("ffmpeg"), df_cs(id != NULL ? id : ""), "a grid of HEVC tiles is steered to FFmpeg",
		                   __FILE__, __LINE__);
		sys_file_close(&f_melnik);
	}

	sys_file f_avif = {0};
	if (sys_file_open(avif_path, rmode, &f_avif, NULL) == DD_OK)
	{
		const dd_file_reader reader = sys_file_reader(&f_avif);
		const char* id = df_heif_primary_decoder_id(&reader);
		df_expect_text_ieq(t, df_cs(""), df_cs(id != NULL ? id : ""), "an AV1 image keeps libheif's choice", __FILE__,
		                   __LINE__);
		sys_file_close(&f_avif);
	}

	df_array bytes;
	df_array_init(&bytes, 1);
	df_expect_bool_eq(t, true, df_test_read_file(melnik_path, &bytes) == DD_OK, "HEIC fixture read", __FILE__,
	                  __LINE__);

	df_array by_ffmpeg;
	df_array by_libde265;
	df_array_init(&by_ffmpeg, 1);
	df_array_init(&by_libde265, 1);

	const bool ok1 = decode_heic_thumbnail_with(df_array_bytes(&bytes), "ffmpeg", &by_ffmpeg);
	const bool ok2 = decode_heic_thumbnail_with(df_array_bytes(&bytes), "libde265", &by_libde265);
	df_expect_bool_eq(t, true, ok1 && ok2 && by_ffmpeg.count > 0 && by_libde265.count > 0,
	                  "both decoders decode the HEVC picture", __FILE__, __LINE__);

	if (sizeof(void*) == 8)
	{
		DD_EXPECT_BYTES(t, df_array_bytes(&by_ffmpeg), df_array_bytes(&by_libde265));
	}

	df_array_free(&by_libde265);
	df_array_free(&by_ffmpeg);
	df_array_free(&bytes);
}

/* Regression: the JPEG decoder must keep the APP1 marker, or the embedded EXIF orientation is lost. */
static void should_read_jpeg_orientation(dd_test* t)
{
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("exif-rotated.jpg"), dd_slice_of(load_buf, sizeof load_buf));
	df_array data;
	df_array_init(&data, 1);
	(void)df_test_read_file(load_path, &data);

	df_files ff;
	(void)df_files_init(&ff);
	bool is_yuv = false;
	const df_image* rotated = df_files_test_decode_jpeg(&ff, df_array_bytes(&data), (ld_size){0, 0}, false,
	                                                    DF_DECODE_INTENT_DISPLAY, &is_yuv);
	df_expect_bool_eq(t, true, rotated != NULL, "decoded jpeg", __FILE__, __LINE__);
	if (rotated != NULL)
	{
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, rotated->orientation, "decoder recovers EXIF orientation",
		                         __FILE__, __LINE__);
		df_image_release(rotated);
	}

	/* files holds ONE decoder for every image it reads, so each decode has to state what its own
	   stream carries. Assigning the orientation only when an Exif marker was found left the
	   previous file's value in place for a stream with none - which is most embedded RAW
	   thumbnails - and drew them at that rotation. */
	const df_image* grad = make_gradient_surface(32, 32);
	const df_encoded_image* plain = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	if (plain != NULL)
	{
		const df_image* upright = df_files_test_decode_jpeg(&ff, df_encoded_image_data(plain), (ld_size){0, 0}, false,
		                                                    DF_DECODE_INTENT_DISPLAY, &is_yuv);
		df_expect_bool_eq(t, true, upright != NULL, "a jpeg carrying no orientation decodes", __FILE__, __LINE__);
		if (upright != NULL)
		{
			df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, upright->orientation,
			                         "and is upright rather than keeping the last one's rotation", __FILE__, __LINE__);
			df_image_release(upright);
		}
		df_encoded_image_release(plain);
	}

	df_files_free(&ff);
	df_array_free(&data);
}

static void build_exif_orientation_block(bool has_primary, uint16_t primary, uint16_t in_exif, uint16_t thumbnail,
                                         df_array* b)
{
	const uint16_t fmt_short = 3;
	const uint16_t fmt_long = 4;
	const uint32_t ifd0_entries = has_primary ? 2u : 1u;
	const uint32_t exif_ifd = 8u + 2u + 12u * ifd0_entries + 4u;
	const uint32_t ifd1 = exif_ifd + 2u + 12u + 4u;

	append_le16(b, 0x4949);
	append_le16(b, 0x002a);
	append_le32(b, 8);

	append_le16(b, (uint16_t)ifd0_entries);
	if (has_primary)
	{
		append_le16(b, 0x0112);
		append_le16(b, fmt_short);
		append_le32(b, 1);
		append_le32(b, primary);
	}
	append_le16(b, 0x8769);
	append_le16(b, fmt_long);
	append_le32(b, 1);
	append_le32(b, exif_ifd);
	append_le32(b, ifd1);

	append_le16(b, 1);
	append_le16(b, 0x0112);
	append_le16(b, fmt_short);
	append_le32(b, 1);
	append_le32(b, in_exif);
	append_le32(b, 0);

	append_le16(b, 1);
	append_le16(b, 0x0112);
	append_le16(b, fmt_short);
	append_le32(b, 1);
	append_le32(b, thumbnail);
	append_le32(b, 0);
}

static void check_one_exif_orientation(dd_test* t, df_files* ff, const df_encoded_image* plain, dd_view_u8 exif,
                                       dd_orientation expected, const char* what)
{
	df_item_metadata md = {0};
	const lf_exif_metadata* exif_block = exif_of(exif);
	if (exif_block != NULL)
	{
		const lf_properties_result* properties = exif_properties_of(exif_block);
		if (properties != NULL)
		{
			df_apply_properties(&md, &properties->block, &properties->values);
			dd_block_free(&properties->block, df_alloc());
		}
		dd_block_free(&exif_block->block, df_alloc());
	}
	df_expect_orientation_eq(t, expected, md.orientation, what, __FILE__, __LINE__);
	df_expect_orientation_eq(t, expected, df_metadata_exif_orientation(exif), what, __FILE__, __LINE__);

	const dd_view_u8 jpeg = df_encoded_image_data(plain);
	const uint16_t length = (uint16_t)(2 + 6 + exif.len);
	df_array carried;
	df_array_init(&carried, 1);
	(void)append_bytes(&carried, jpeg.p, 2);
	(void)append_u8(&carried, 0xFF);
	(void)append_u8(&carried, 0xE1);
	append_be16(&carried, length);
	(void)append_bytes(&carried, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
	(void)append_bytes(&carried, exif.p, exif.len);
	(void)append_bytes(&carried, jpeg.p + 2, jpeg.len - 2);

	bool is_yuv = false;
	const df_image* decoded = df_files_test_decode_jpeg(ff, df_array_bytes(&carried), (ld_size){0, 0}, false,
	                                                    DF_DECODE_INTENT_DISPLAY, &is_yuv);
	df_expect_bool_eq(t, true, decoded != NULL, what, __FILE__, __LINE__);
	if (decoded != NULL)
	{
		df_expect_orientation_eq(t, expected, decoded->orientation, what, __FILE__, __LINE__);
		df_image_release(decoded);
	}
	df_array_free(&carried);
}

/* One EXIF orientation wherever Diffractor reads one: an item's metadata, every decoder and the scan
   take libfiles' rule - the last Orientation in IFD0, else the last in IFD1. A copy in the Exif
   directory is not the image's. Diffractor's own parser let that copy win while the scan ignored it,
   so an item could be shown turned one way and its thumbnail another. */
static void should_read_one_exif_orientation_everywhere(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(32, 32);
	const df_encoded_image* plain = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(plain), "encoded a jpeg to carry each block", __FILE__,
	                  __LINE__);
	if (plain == NULL)
	{
		df_files_free(&ff);
		return;
	}

	df_array b;
	df_array_init(&b, 1);

	build_exif_orientation_block(true, 1, 6, 8, &b);
	check_one_exif_orientation(t, &ff, plain, df_array_bytes(&b), DD_ORIENTATION_TOP_LEFT, "IFD0 says upright");
	df_array_clear(&b);

	build_exif_orientation_block(true, 3, 6, 8, &b);
	check_one_exif_orientation(t, &ff, plain, df_array_bytes(&b), DD_ORIENTATION_BOTTOM_RIGHT, "IFD0 says turned");
	df_array_clear(&b);

	build_exif_orientation_block(false, 0, 6, 8, &b);
	check_one_exif_orientation(t, &ff, plain, df_array_bytes(&b), DD_ORIENTATION_LEFT_BOTTOM, "only IFD1 says");

	df_array_free(&b);
	df_encoded_image_release(plain);
	df_files_free(&ff);
}

static void should_parse_jpeg_photoshop_iptc_resources(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(8, 8);
	const df_encoded_image* jpeg = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(jpeg), "jpeg encoded", __FILE__, __LINE__);
	if (jpeg == NULL)
	{
		df_image_release(grad);
		df_files_free(&ff);
		return;
	}

	df_array iptc;
	df_array_init(&iptc, 1);
	make_iptc_caption(df_cs("resource caption"), &iptc);

	df_array resources;
	df_array_init(&resources, 1);
	const uint8_t sig[14] = "Photoshop 3.0";
	(void)append_bytes(&resources, sig, 14);
	const uint8_t other[3] = {1, 2, 3};
	append_photoshop_resource(&resources, 0x03ed, df_cs("name"), dd_view_u8_make(other, sizeof other));
	append_photoshop_resource(&resources, 0x0404, df_cs("iptc"), df_array_bytes(&iptc));

	df_array wrapped;
	df_array_init(&wrapped, 1);
	jpeg_with_app13_resources(jpeg, df_array_bytes(&resources), &wrapped);
	df_array_free(&resources);
	df_encoded_image_release(jpeg);

	dd_view_file stream_vf = {df_array_bytes(&wrapped)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);

	df_item_metadata md = {0};
	const lf_iptc_fields* fields = iptc_of(df_file_scan_result_iptc_bytes(&scanned));
	if (fields != NULL)
	{
		const lf_properties_result* properties = iptc_properties_of(fields);
		if (properties != NULL)
		{
			df_apply_properties(&md, &properties->block, &properties->values);
			dd_block_free(&properties->block, df_alloc());
		}
		dd_block_free(&fields->block, df_alloc());
	}
	df_expect_text_ieq(t, df_cs("resource caption"), df_interned_text(md.description), "named IPTC resource parsed",
	                   __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);
	df_array_free(&wrapped);

	/* The resource the encoder writes the IPTC in reads back as it went in, its odd length padded. */
	lf_embedded_metadata written = {0};
	written.iptc = df_array_bytes(&iptc);
	const df_encoded_image* encoded = df_files_surface_to_image(&ff, grad, &written, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	if (encoded != NULL)
	{
		dd_view_file encoded_stream_vf = {df_encoded_image_data(encoded)};
		const dd_file_reader encoded_stream = dd_view_file_reader(&encoded_stream_vf);
		df_file_scan_result rescanned = df_scan_photo(&encoded_stream, LF_SCAN_INTENT_INDEX, false, NULL);
		DD_EXPECT_BYTES(t, df_array_bytes(&iptc), df_file_scan_result_iptc_bytes(&rescanned));
		df_file_scan_result_free(&rescanned);
		df_encoded_image_release(encoded);
	}

	df_array_free(&iptc);
	df_image_release(grad);
	df_files_free(&ff);
}

static void should_keep_app13_from_overriding_jpeg_app1_and_app2_metadata(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(8, 8);
	const df_encoded_image* jpeg = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	df_files_free(&ff);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(jpeg), "jpeg encoded", __FILE__, __LINE__);
	if (jpeg == NULL)
	{
		return;
	}

	const uint8_t app1_xmp[] = {'a', 'p', 'p', '1', '-', 'x', 'm', 'p'};
	const uint8_t app13_xmp[] = {'a', 'p', 'p', '1', '3', '-', 'x', 'm', 'p'};
	const uint8_t app1_exif[] = {'I', 'I', 0x2a, 0, 8, 0, 0, 0};
	const uint8_t app13_exif[] = {'M', 'M', 0, 0x2a};
	const uint8_t app2_icc[] = {'i', 'c', 'c', '-', 'a', 'p', 'p', '2'};
	const uint8_t app13_icc[] = {'i', 'c', 'c', '-', 'a', 'p', 'p', '1', '3'};

	df_array app13;
	df_array_init(&app13, 1);
	const uint8_t sig[14] = "Photoshop 3.0";
	(void)append_bytes(&app13, sig, 14);
	append_photoshop_resource(&app13, 0x0424, df_string_empty(), dd_view_u8_make(app13_xmp, sizeof app13_xmp));
	append_photoshop_resource(&app13, 0x0422, df_string_empty(), dd_view_u8_make(app13_exif, sizeof app13_exif));
	append_photoshop_resource(&app13, 0x040f, df_string_empty(), dd_view_u8_make(app13_icc, sizeof app13_icc));

	df_array xmp_marker;
	df_array_init(&xmp_marker, 1);
	(void)append_bytes(&xmp_marker, DF_XMP_SIGNATURE, sizeof DF_XMP_SIGNATURE);
	(void)append_bytes(&xmp_marker, app1_xmp, sizeof app1_xmp);

	df_array exif_marker;
	df_array_init(&exif_marker, 1);
	(void)append_bytes(&exif_marker, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
	(void)append_bytes(&exif_marker, app1_exif, sizeof app1_exif);

	df_array icc_marker;
	df_array_init(&icc_marker, 1);
	(void)append_bytes(&icc_marker, DF_ICC_SIGNATURE, sizeof DF_ICC_SIGNATURE);
	(void)append_u8(&icc_marker, 1);
	(void)append_u8(&icc_marker, 1);
	(void)append_bytes(&icc_marker, app2_icc, sizeof app2_icc);

	const dd_view_u8 source = df_encoded_image_data(jpeg);
	df_array wrapped;
	df_array_init(&wrapped, 1);
	(void)append_bytes(&wrapped, source.p, 2);
	append_jpeg_marker(&wrapped, 0xe1, df_array_bytes(&xmp_marker));
	append_jpeg_marker(&wrapped, 0xe1, df_array_bytes(&exif_marker));
	append_jpeg_marker(&wrapped, 0xe2, df_array_bytes(&icc_marker));
	append_jpeg_marker(&wrapped, 0xed, df_array_bytes(&app13));
	(void)append_bytes(&wrapped, source.p + 2, source.len - 2);

	df_array_free(&icc_marker);
	df_array_free(&exif_marker);
	df_array_free(&xmp_marker);
	df_array_free(&app13);
	df_encoded_image_release(jpeg);

	dd_view_file stream_vf = {df_array_bytes(&wrapped)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);
	DD_EXPECT_BYTES(t, dd_view_u8_make(app1_xmp, sizeof app1_xmp), df_file_scan_result_xmp_bytes(&scanned));
	DD_EXPECT_BYTES(t, dd_view_u8_make(app1_exif, sizeof app1_exif), df_file_scan_result_exif_bytes(&scanned));
	DD_EXPECT_BYTES(t, dd_view_u8_make(app2_icc, sizeof app2_icc), df_file_scan_result_icc_bytes(&scanned));

	df_file_scan_result_free(&scanned);
	df_array_free(&wrapped);
}

static void should_preserve_non_iptc_jpeg_photoshop_resources(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(8, 8);
	const df_encoded_image* jpeg = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(jpeg), "jpeg encoded", __FILE__, __LINE__);
	if (jpeg == NULL)
	{
		df_image_release(grad);
		df_files_free(&ff);
		return;
	}

	df_array iptc;
	df_array_init(&iptc, 1);
	make_iptc_caption(df_cs("resource caption"), &iptc);
	const uint8_t other[5] = {9, 8, 7, 6, 5};

	df_array app13;
	df_array_init(&app13, 1);
	const uint8_t sig[14] = "Photoshop 3.0";
	(void)append_bytes(&app13, sig, 14);
	append_photoshop_resource(&app13, 0x0404, df_cs("iptc"), df_array_bytes(&iptc));
	append_photoshop_resource(&app13, 0x03ed, df_cs("keep"), dd_view_u8_make(other, sizeof other));
	df_array_free(&iptc);

	df_array wrapped;
	df_array_init(&wrapped, 1);
	jpeg_with_app13_resources(jpeg, df_array_bytes(&app13), &wrapped);
	df_array_free(&app13);
	df_encoded_image_release(jpeg);

	dd_view_file stream_vf = {df_array_bytes(&wrapped)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);
	df_array fallback;
	df_array_init(&fallback, 1);
	const lf_embedded_metadata save_meta = df_file_scan_result_save_metadata(&scanned, &fallback);
	const df_encoded_image* encoded = df_save_jpeg(grad, &save_meta, NULL, ff.jpeg_encoder, NULL);
	df_array_free(&fallback);
	df_file_scan_result_free(&scanned);
	df_array_free(&wrapped);

	df_expect_bool_eq(t, true, df_encoded_image_is_valid(encoded), "jpeg re-encoded", __FILE__, __LINE__);
	if (encoded != NULL)
	{
		dd_view_file out_stream_vf = {df_encoded_image_data(encoded)};
		const dd_file_reader out_stream = dd_view_file_reader(&out_stream_vf);
		df_file_scan_result rescanned = df_scan_photo(&out_stream, LF_SCAN_INTENT_INDEX, false, NULL);
		df_array expected;
		df_array_init(&expected, 1);
		append_photoshop_resource(&expected, 0x03ed, df_cs("keep"), dd_view_u8_make(other, sizeof other));
		DD_EXPECT_BYTES(t, df_array_bytes(&expected), df_file_scan_result_photoshop_bytes(&rescanned));
		df_array_free(&expected);
		df_file_scan_result_free(&rescanned);
		df_encoded_image_release(encoded);
	}

	df_image_release(grad);
	df_files_free(&ff);
}

static void should_roundtrip_split_jpeg_photoshop_resources(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(8, 8);
	const df_encoded_image* jpeg = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(jpeg), "jpeg encoded", __FILE__, __LINE__);
	if (jpeg == NULL)
	{
		df_image_release(grad);
		df_files_free(&ff);
		return;
	}

	df_array first_payload;
	df_array second_payload;
	df_array_init(&first_payload, 1);
	df_array_init(&second_payload, 1);
	if (df_array_reserve(&first_payload, 40000) == DD_OK && df_array_reserve(&second_payload, 40000) == DD_OK)
	{
		memset(first_payload.p, 0x31, 40000);
		first_payload.count = 40000;
		memset(second_payload.p, 0x32, 40000);
		second_payload.count = 40000;
	}

	df_array first;
	df_array second;
	df_array_init(&first, 1);
	df_array_init(&second, 1);
	const uint8_t sig[14] = "Photoshop 3.0";
	(void)append_bytes(&first, sig, 14);
	(void)append_bytes(&second, sig, 14);
	append_photoshop_resource(&first, 0x03ed, df_cs("first"), df_array_bytes(&first_payload));
	append_photoshop_resource(&second, 0x03ee, df_cs("second"), df_array_bytes(&second_payload));

	const dd_view_u8 source = df_encoded_image_data(jpeg);
	df_array wrapped;
	df_array_init(&wrapped, 1);
	(void)append_bytes(&wrapped, source.p, 2);
	append_jpeg_marker(&wrapped, 0xed, df_array_bytes(&first));
	append_jpeg_marker(&wrapped, 0xed, df_array_bytes(&second));
	(void)append_bytes(&wrapped, source.p + 2, source.len - 2);
	df_array_free(&second);
	df_array_free(&first);
	df_encoded_image_release(jpeg);

	dd_view_file stream_vf = {df_array_bytes(&wrapped)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);

	df_array expected;
	df_array_init(&expected, 1);
	append_photoshop_resource(&expected, 0x03ed, df_cs("first"), df_array_bytes(&first_payload));
	append_photoshop_resource(&expected, 0x03ee, df_cs("second"), df_array_bytes(&second_payload));
	df_array_free(&second_payload);
	df_array_free(&first_payload);

	DD_EXPECT_BYTES(t, df_array_bytes(&expected), df_file_scan_result_photoshop_bytes(&scanned));

	const lf_embedded_metadata meta = lf_embedded_metadata_from_scan(scanned.still);
	const df_encoded_image* encoded = df_save_jpeg(grad, &meta, NULL, ff.jpeg_encoder, NULL);
	df_file_scan_result_free(&scanned);
	df_array_free(&wrapped);

	if (encoded != NULL)
	{
		dd_view_file out_stream_vf = {df_encoded_image_data(encoded)};
		const dd_file_reader out_stream = dd_view_file_reader(&out_stream_vf);
		df_file_scan_result rescanned = df_scan_photo(&out_stream, LF_SCAN_INTENT_INDEX, false, NULL);
		DD_EXPECT_BYTES(t, df_array_bytes(&expected), df_file_scan_result_photoshop_bytes(&rescanned));
		df_file_scan_result_free(&rescanned);
		df_encoded_image_release(encoded);
	}

	df_array_free(&expected);
	df_image_release(grad);
	df_files_free(&ff);
}

static void split_app13_payload(dd_view_u8 joined, size_t split_at, df_array* out_wrapped)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(8, 8);
	const df_encoded_image* jpeg = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	df_files_free(&ff);
	if (jpeg == NULL)
	{
		return;
	}

	const dd_view_u8 source = df_encoded_image_data(jpeg);
	(void)append_bytes(out_wrapped, source.p, 2);

	const uint8_t sig[14] = "Photoshop 3.0";
	for (size_t pos = 0; pos < joined.len; pos += split_at)
	{
		df_array payload;
		df_array_init(&payload, 1);
		(void)append_bytes(&payload, sig, 14);
		const size_t rem = joined.len - pos;
		const size_t count = split_at < rem ? split_at : rem;
		(void)append_bytes(&payload, joined.p + pos, count);
		append_jpeg_marker(out_wrapped, 0xed, df_array_bytes(&payload));
		df_array_free(&payload);
	}

	(void)append_bytes(out_wrapped, source.p + 2, source.len - 2);
	df_encoded_image_release(jpeg);
}

static void should_join_straddled_jpeg_photoshop_resources(dd_test* t)
{
	df_array first_payload;
	df_array second_payload;
	df_array_init(&first_payload, 1);
	df_array_init(&second_payload, 1);
	if (df_array_reserve(&first_payload, 65490) == DD_OK && df_array_reserve(&second_payload, 5000) == DD_OK)
	{
		memset(first_payload.p, 0x41, 65490);
		first_payload.count = 65490;
		memset(second_payload.p, 0x42, 5000);
		second_payload.count = 5000;
	}

	df_array joined;
	df_array_init(&joined, 1);
	append_photoshop_resource(&joined, 0x03ed, df_cs("first"), df_array_bytes(&first_payload));
	append_photoshop_resource(&joined, 0x03ee, df_cs("second"), df_array_bytes(&second_payload));
	df_array_free(&second_payload);
	df_array_free(&first_payload);

	df_array wrapped;
	df_array_init(&wrapped, 1);
	split_app13_payload(df_array_bytes(&joined), 65519, &wrapped);

	dd_view_file stream_vf = {df_array_bytes(&wrapped)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);
	DD_EXPECT_BYTES(t, df_array_bytes(&joined), df_file_scan_result_photoshop_bytes(&scanned));

	df_file_scan_result_free(&scanned);
	df_array_free(&wrapped);
	df_array_free(&joined);
}

static void should_cap_joined_jpeg_photoshop_resources(dd_test* t)
{
	uint8_t payload[1200];
	memset(payload, 0x43, sizeof payload);

	df_array joined;
	df_array_init(&joined, 1);
	append_photoshop_resource(&joined, 0x03ed, df_cs("first"), dd_view_u8_make(payload, sizeof payload));
	append_photoshop_resource(&joined, 0x03ee, df_cs("second"), dd_view_u8_make(payload, sizeof payload));

	df_files_test_set_jpeg_photoshop_resource_cap(1600);

	df_array wrapped;
	df_array_init(&wrapped, 1);
	split_app13_payload(df_array_bytes(&joined), 800, &wrapped);
	df_array_free(&joined);

	dd_view_file stream_vf = {df_array_bytes(&wrapped)};
	const dd_file_reader stream = dd_view_file_reader(&stream_vf);
	df_file_scan_result scanned = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);
	df_files_test_set_jpeg_photoshop_resource_cap(0);

	df_array expected;
	df_array_init(&expected, 1);
	append_photoshop_resource(&expected, 0x03ed, df_cs("first"), dd_view_u8_make(payload, sizeof payload));
	DD_EXPECT_BYTES(t, df_array_bytes(&expected), df_file_scan_result_photoshop_bytes(&scanned));

	df_array_free(&expected);
	df_file_scan_result_free(&scanned);
	df_array_free(&wrapped);
}

static void build_two_ifd_orientation_exif(uint16_t ifd0_orientation, uint16_t ifd1_orientation, df_array* b)
{
	append_le16(b, 0x4949);
	append_le16(b, 0x002a);
	append_le32(b, 8);

	const uint32_t ifd1_offset = 8u + 2u + 12u + 4u;
	append_le16(b, 1);
	append_le16(b, 0x0112);
	append_le16(b, 3);
	append_le32(b, 1);
	append_le16(b, ifd0_orientation);
	append_le16(b, 0);
	append_le32(b, ifd1_offset);

	append_le16(b, 1);
	append_le16(b, 0x0112);
	append_le16(b, 3);
	append_le32(b, 1);
	append_le16(b, ifd1_orientation);
	append_le16(b, 0);
	append_le32(b, 0);
}

static dd_orientation scan_jpeg_with_two_ifd_exif(df_files* ff, const df_encoded_image* jpeg, uint16_t ifd0_orientation,
                                                  uint16_t ifd1_orientation)
{
	df_array tiff;
	df_array_init(&tiff, 1);
	build_two_ifd_orientation_exif(ifd0_orientation, ifd1_orientation, &tiff);
	const dd_view_u8 source = df_encoded_image_data(jpeg);

	df_array out;
	df_array_init(&out, 1);
	(void)append_bytes(&out, source.p, 2);
	const uint16_t payload = (uint16_t)(2 + 6 + tiff.count);
	(void)append_u8(&out, 0xFF);
	(void)append_u8(&out, 0xE1);
	append_be16(&out, payload);
	(void)append_bytes(&out, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
	(void)append_bytes(&out, tiff.p, tiff.count);
	(void)append_bytes(&out, source.p + 2, source.len - 2);
	df_array_free(&tiff);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	(void)df_test_write_file(path, df_array_bytes(&out));
	df_array_free(&out);

	df_file_scan_result sr = df_ff_scan_file(ff, path, df_string_empty());
	const dd_orientation result = sr.orientation;
	df_file_scan_result_free(&sr);
	return result;
}

/* IFD1 describes the embedded thumbnail, which cameras commonly store already upright while the
   primary image is not. Taking its orientation over IFD0's displayed the photograph at its
   thumbnail's rotation; it may only stand in where the primary image gave none. */
static void should_prefer_primary_orientation_over_the_thumbnail_ifd(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(32, 32);
	const df_encoded_image* jpeg = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	if (jpeg != NULL)
	{
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, scan_jpeg_with_two_ifd_exif(&ff, jpeg, 6, 1),
		                         "the primary image's rotation is what the photograph is shown at", __FILE__, __LINE__);
		df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, scan_jpeg_with_two_ifd_exif(&ff, jpeg, 1, 6),
		                         "and an upright primary is not rotated by its thumbnail", __FILE__, __LINE__);
		df_encoded_image_release(jpeg);
	}
	df_files_free(&ff);
}

static void should_use_thumbnail_orientation_only_when_primary_is_absent(dd_test* t)
{
	df_array tiff;
	df_array_init(&tiff, 1);
	append_le16(&tiff, 0x4949);
	append_le16(&tiff, 0x002a);
	append_le32(&tiff, 8);

	const uint32_t ifd1_offset = 8u + 2u + 4u;
	append_le16(&tiff, 0);
	append_le32(&tiff, ifd1_offset);

	append_le16(&tiff, 1);
	append_le16(&tiff, 0x0112);
	append_le16(&tiff, 3);
	append_le32(&tiff, 1);
	append_le16(&tiff, 6);
	append_le16(&tiff, 0);
	append_le32(&tiff, 0);

	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(32, 32);
	const df_encoded_image* plain = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	if (plain != NULL)
	{
		const dd_view_u8 source = df_encoded_image_data(plain);
		df_array jpeg;
		df_array_init(&jpeg, 1);
		(void)append_bytes(&jpeg, source.p, 2);
		const uint16_t payload = (uint16_t)(2 + 6 + tiff.count);
		(void)append_u8(&jpeg, 0xFF);
		(void)append_u8(&jpeg, 0xE1);
		append_be16(&jpeg, payload);
		(void)append_bytes(&jpeg, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
		(void)append_bytes(&jpeg, tiff.p, tiff.count);
		(void)append_bytes(&jpeg, source.p + 2, source.len - 2);

		dd_view_file scan_stream_vf = {df_array_bytes(&jpeg)};
		const dd_file_reader scan_stream = dd_view_file_reader(&scan_stream_vf);
		df_file_scan_result scanned = df_scan_photo(&scan_stream, LF_SCAN_INTENT_INDEX, false, NULL);

		bool is_yuv = false;
		const df_image* decoded = df_files_test_decode_jpeg(&ff, df_array_bytes(&jpeg), (ld_size){0, 0}, false,
		                                                    DF_DECODE_INTENT_DISPLAY, &is_yuv);
		df_expect_bool_eq(t, true, decoded != NULL, "decoder reads IFD1-only jpeg", __FILE__, __LINE__);
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, scanned.orientation,
		                         "scan uses IFD1 orientation when IFD0 is absent", __FILE__, __LINE__);
		if (decoded != NULL)
		{
			df_expect_orientation_eq(t, scanned.orientation, decoded->orientation,
			                         "decoder and scanner agree on IFD1-only orientation", __FILE__, __LINE__);
			df_image_release(decoded);
		}
		df_file_scan_result_free(&scanned);
		df_array_free(&jpeg);
		df_encoded_image_release(plain);
	}

	df_array_free(&tiff);
	df_files_free(&ff);
}

static void make_tiff_with_orientations(uint16_t ifd0_orientation, uint16_t ifd1_orientation, df_array* b)
{
	append_le16(b, 0x4949);
	append_le16(b, 42);
	append_le32(b, 8);

	const uint32_t ifd1_offset = 8u + 2u + 3u * 12u + 4u;
	append_le16(b, 3);
	append_le16(b, 0x0100);
	append_le16(b, 4);
	append_le32(b, 1);
	append_le32(b, 32);
	append_le16(b, 0x0101);
	append_le16(b, 4);
	append_le32(b, 1);
	append_le32(b, 16);
	append_le16(b, 0x0112);
	append_le16(b, 3);
	append_le32(b, 1);
	append_le16(b, ifd0_orientation);
	append_le16(b, 0);
	append_le32(b, ifd1_offset);

	append_le16(b, 1);
	append_le16(b, 0x0112);
	append_le16(b, 3);
	append_le32(b, 1);
	append_le16(b, ifd1_orientation);
	append_le16(b, 0);
	append_le32(b, 0);
}

static void should_prefer_primary_tiff_orientation_over_the_thumbnail_ifd(dd_test* t)
{
	df_array tiff1;
	df_array_init(&tiff1, 1);
	make_tiff_with_orientations(6, 1, &tiff1);
	dd_view_file s1_vf = {df_array_bytes(&tiff1)};
	const dd_file_reader s1 = dd_view_file_reader(&s1_vf);
	df_file_scan_result r1 = df_scan_photo(&s1, LF_SCAN_INTENT_INDEX, false, NULL);
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, r1.orientation, "the primary TIFF orientation is kept",
	                         __FILE__, __LINE__);
	df_file_scan_result_free(&r1);
	df_array_free(&tiff1);

	df_array tiff2;
	df_array_init(&tiff2, 1);
	make_tiff_with_orientations(1, 6, &tiff2);
	dd_view_file s2_vf = {df_array_bytes(&tiff2)};
	const dd_file_reader s2 = dd_view_file_reader(&s2_vf);
	df_file_scan_result r2 = df_scan_photo(&s2, LF_SCAN_INTENT_INDEX, false, NULL);
	df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, r2.orientation,
	                         "the thumbnail TIFF orientation does not rotate an upright primary", __FILE__, __LINE__);
	df_file_scan_result_free(&r2);
	df_array_free(&tiff2);
}

/* Editing a JPEG must re-encode against the source's own quantization tables, so an untouched block
   quantizes back to itself instead of being re-quantized to whatever the quality slider says. */
static void should_reuse_source_jpeg_tables(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* surface = make_gradient_surface(64, 64);

	df_file_encode_params coarse = df_file_encode_params_default();
	coarse.jpeg_save_quality = 40;
	const df_encoded_image* source = df_files_surface_to_image(&ff, surface, NULL, &coarse, DF_IMAGE_FORMAT_JPEG, NULL);
	const dd_view_u8 source_dqt = first_dqt(df_encoded_image_data(source));
	df_expect_bool_eq(t, false, source_dqt.len == 0, "source declares a quantization table", __FILE__, __LINE__);

	df_file_encode_params matched = df_file_encode_params_default();
	matched.jpeg_save_quality = 95;
	matched.jpeg_source = df_encoded_image_data(source);
	const df_encoded_image* re_encoded = df_files_surface_to_image(&ff, surface, NULL, &matched, DF_IMAGE_FORMAT_JPEG,
	                                                               NULL);
	DD_EXPECT_BYTES(t, source_dqt, first_dqt(df_encoded_image_data(re_encoded)));

	df_file_encode_params unmatched = df_file_encode_params_default();
	unmatched.jpeg_save_quality = 95;
	const df_encoded_image* control = df_files_surface_to_image(&ff, surface, NULL, &unmatched, DF_IMAGE_FORMAT_JPEG,
	                                                            NULL);
	df_expect_bool_eq(t, false, dd_view_u8_eq(first_dqt(df_encoded_image_data(control)), source_dqt),
	                  "quality still applies without a source", __FILE__, __LINE__);

	df_encoded_image_release(control);
	df_encoded_image_release(re_encoded);
	df_encoded_image_release(source);
	df_image_release(surface);
	df_files_free(&ff);
}

/* Converting JPEGs to JPEG copied them, transformed them losslessly or adopted their own tables, so
   the quality asked for never applied and the run reported success. A conversion encodes afresh, but
   never over its source, which Convert keeps. */
static void should_convert_a_jpeg_at_the_quality_asked(dd_test* t)
{
	struct
	{
		uint8_t scratch_buf[DF_PATH_CAP];
		uint8_t source_buf[DF_PATH_CAP];
		df_file_update_result r1;
		df_file_update_result r2;
		df_file_update_result r3;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const df_image* surface = make_gradient_surface(64, 64);

	df_file_encode_params fine = df_file_encode_params_default();
	fine.jpeg_save_quality = 95;
	const df_encoded_image* source_image = df_files_surface_to_image(&ff, surface, NULL, &fine, DF_IMAGE_FORMAT_JPEG,
	                                                                 NULL);

	uint8_t unresized_buf[DF_PATH_CAP];
	uint8_t resized_buf[DF_PATH_CAP];
	const dd_string scratch = df_test_temps_next_folder(df_cs("convert-quality"),
	                                                    dd_slice_of(storage->scratch_buf, sizeof storage->scratch_buf));
	const dd_string source = path_join(scratch, df_cs("source.jpg"),
	                                   dd_slice_of(storage->source_buf, sizeof storage->source_buf));
	df_expect_bool_eq(t, true, df_test_write_file(source, df_encoded_image_data(source_image)), "the source is written",
	                  __FILE__, __LINE__);
	df_encoded_image_release(source_image);

	df_file_encode_params convert = df_file_encode_params_default();
	convert.jpeg_save_quality = 30;
	convert.reencode = true;
	const df_encoded_image* expected_img = df_files_surface_to_image(&ff, surface, NULL, &convert, DF_IMAGE_FORMAT_JPEG,
	                                                                 NULL);
	const dd_view_u8 expected = first_dqt(df_encoded_image_data(expected_img));

	const dd_string unresized = path_join(scratch, df_cs("unresized.jpg"),
	                                      dd_slice_of(unresized_buf, sizeof unresized_buf));
	store_file_update(&storage->r1, &ff, source, unresized, NULL, NULL, &convert, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r1.op), "an unresized conversion", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&storage->r1);

	df_array unresized_bytes;
	df_array_init(&unresized_bytes, 1);
	(void)df_test_read_file(unresized, &unresized_bytes);
	DD_EXPECT_BYTES(t, expected, first_dqt(df_array_bytes(&unresized_bytes)));
	df_array_free(&unresized_bytes);

	const dd_string resized = path_join(scratch, df_cs("resized.jpg"), dd_slice_of(resized_buf, sizeof resized_buf));
	df_image_edits resize_edits;
	df_image_edits_init(&resize_edits);
	resize_edits.scale = (ld_size){32, 32};
	store_file_update(&storage->r2, &ff, source, resized, NULL, &resize_edits, &convert, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r2.op), "a resized one", __FILE__, __LINE__);
	df_file_update_result_free(&storage->r2);

	df_array resized_bytes;
	df_array_init(&resized_bytes, 1);
	(void)df_test_read_file(resized, &resized_bytes);
	DD_EXPECT_BYTES(t, expected, first_dqt(df_array_bytes(&resized_bytes)));
	df_array_free(&resized_bytes);

	/* A limit supplied without index dimensions must never enlarge a smaller decoded photo. */
	static const dd_string outputs[] = {DD_STR("copy.jpg"), DD_STR("copy.png"), DD_STR("copy.webp"), DD_STR("copy.jxl"),
	                                    DD_STR("copy.avif")};
	for (size_t i = 0; i < sizeof outputs / sizeof outputs[0]; ++i)
	{
		const dd_string copy = path_join(scratch, outputs[i], dd_slice_of(resized_buf, sizeof resized_buf));
		const int32_t limit = i == 0 ? 128 : 32;
		resize_edits.scale = (ld_size){limit, limit};
		store_file_update(&storage->r2, &ff, source, copy, NULL, &resize_edits, &convert, false, df_string_empty(),
		                  df_string_empty(), NULL, NULL);
		DD_EXPECT(t, df_file_op_result_success(&storage->r2.op));
		df_file_update_result_free(&storage->r2);
		df_file_load_result loaded = df_files_load(&ff, copy, false, DF_DECODE_INTENT_DISPLAY);
		const df_image* decoded = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
		                                                         DF_DECODE_INTENT_DISPLAY);
		const int32_t side = i == 0 ? 64 : 32;
		DD_EXPECT(t, decoded != NULL && decoded->pixels.width == side && decoded->pixels.height == side);
		df_image_release(decoded);
		df_file_load_result_free(&loaded);
	}

	df_array before;
	df_array_init(&before, 1);
	(void)df_test_read_file(source, &before);
	store_file_update(&storage->r3, &ff, source, source, NULL, NULL, &convert, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r3.op), "a conversion over itself", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&storage->r3);

	df_array after;
	df_array_init(&after, 1);
	(void)df_test_read_file(source, &after);
	DD_EXPECT_BYTES(t, df_array_bytes(&before), df_array_bytes(&after));

	df_array_free(&after);
	df_array_free(&before);
	df_encoded_image_release(expected_img);
	df_image_release(surface);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void libjpeg_test_error_exit(j_common_ptr info)
{
	char message[JMSG_LENGTH_MAX];
	info->err->format_message(info, message);
	LD_CHECK(false);
}

/* A source libjpeg fails on - one that is not a JPEG, or a lossless one, whose tables it will not copy -
   is no reason to fail the save of an edit: the save falls back to the quality. libfiles' own Release
   build once let libjpeg's error escape instead, the catch that made it the fallback dropped under
   /EHsc; libfiles now returns from those errors by longjmp, whatever its consumer's flags. */
static void should_save_over_a_source_jpeg_libjpeg_fails_on(dd_test* t)
{
	struct jpeg_compress_struct encoder;
	struct jpeg_error_mgr error;
	memset(&encoder, 0, sizeof encoder);
	encoder.err = jpeg_std_error(&error);
	error.error_exit = libjpeg_test_error_exit;
	jpeg_create_compress(&encoder);

	unsigned char* encoded = NULL;
	unsigned long encoded_size = 0;
	jpeg_mem_dest(&encoder, &encoded, &encoded_size);
	encoder.image_width = 16;
	encoder.image_height = 16;
	encoder.input_components = 3;
	encoder.in_color_space = JCS_YCbCr;
	jpeg_set_defaults(&encoder);
	for (int ci = 0; ci < encoder.num_components; ++ci)
	{
		encoder.comp_info[ci].h_samp_factor = 1;
		encoder.comp_info[ci].v_samp_factor = 1;
	}
	jpeg_enable_lossless(&encoder, 1, 0);
	jpeg_start_compress(&encoder, TRUE);
	JSAMPLE samples[16 * 3];
	for (int i = 0; i < 16 * 3; ++i)
	{
		samples[i] = (JSAMPLE)(i * 5);
	}
	JSAMPROW row = samples;
	while (encoder.next_scanline < encoder.image_height)
	{
		jpeg_write_scanlines(&encoder, &row, 1);
	}
	jpeg_finish_compress(&encoder);
	jpeg_destroy_compress(&encoder);

	df_files ff;
	(void)df_files_init(&ff);
	const df_image* surface = make_gradient_surface(64, 64);
	df_file_encode_params params = df_file_encode_params_default();
	params.jpeg_save_quality = 95;
	const df_encoded_image* expected_img = df_files_surface_to_image(&ff, surface, NULL, &params, DF_IMAGE_FORMAT_JPEG,
	                                                                 NULL);
	const dd_view_u8 expected = first_dqt(df_encoded_image_data(expected_img));

	const uint8_t not_jpeg[12] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0};
	const dd_view_u8 sources[2] = {
		dd_view_u8_make(not_jpeg, sizeof not_jpeg),
		dd_view_u8_make(encoded, (size_t)encoded_size),
	};

	for (size_t i = 0; i < 2; ++i)
	{
		params.jpeg_source = sources[i];
		const df_encoded_image* saved = df_save_surface(DF_IMAGE_FORMAT_JPEG, surface, NULL, &params, NULL);
		DD_EXPECT_BYTES(t, expected, first_dqt(df_encoded_image_data(saved)));
		df_encoded_image_release(saved);

		const df_encoded_image* stored = df_files_surface_to_image(&ff, surface, NULL, &params, DF_IMAGE_FORMAT_JPEG,
		                                                           NULL);
		DD_EXPECT_BYTES(t, expected, first_dqt(df_encoded_image_data(stored)));
		df_encoded_image_release(stored);
	}

	free(encoded);
	df_encoded_image_release(expected_img);
	df_image_release(surface);
	df_files_free(&ff);
}

/* Lossless rotation must refuse rather than trim. Trimming silently drops up to a whole MCU of edge
   pixels the user saw in the preview; refusing sends the save down the re-encode path instead. */
static void should_refuse_imperfect_lossless_rotate(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);

	/* 4:2:0 chroma puts the MCU grid on 16 pixels, so 20 rows cannot rotate losslessly. */
	const df_image* g1 = make_gradient_surface(32, 32);
	const df_image* g2 = make_gradient_surface(32, 20);
	const df_encoded_image* aligned = df_files_surface_to_image(&ff, g1, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	const df_encoded_image* unaligned = df_files_surface_to_image(&ff, g2, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(g2);
	df_image_release(g1);

	lf_jpeg_encoder* aligned_encoder = NULL;
	lf_jpeg_transformer* aligned_transformer = NULL;
	(void)lf_jpeg_encoder_create(t->alloc, &aligned_encoder);
	(void)lf_jpeg_transformer_create(t->alloc, &aligned_transformer);
	df_array out1;
	df_array_init(&out1, 1);
	bool over1 = false;
	const dd_status s1 = df_turn_jpeg_losslessly(aligned_transformer, aligned_encoder, df_encoded_image_data(aligned),
	                                             DRAW_SIMPLE_ROT_90, &out1, &over1, NULL);
	df_expect_bool_eq(t, true, s1 == DD_OK && out1.count > 0, "aligned rotate stays lossless", __FILE__, __LINE__);
	df_array_free(&out1);
	lf_jpeg_transformer_destroy(aligned_transformer, t->alloc);
	lf_jpeg_encoder_destroy(aligned_encoder, t->alloc);

	lf_jpeg_encoder* unaligned_encoder = NULL;
	lf_jpeg_transformer* unaligned_transformer = NULL;
	(void)lf_jpeg_encoder_create(t->alloc, &unaligned_encoder);
	(void)lf_jpeg_transformer_create(t->alloc, &unaligned_transformer);
	df_array out2;
	df_array_init(&out2, 1);
	bool over2 = false;
	const dd_status s2 = df_turn_jpeg_losslessly(unaligned_transformer, unaligned_encoder,
	                                             df_encoded_image_data(unaligned), DRAW_SIMPLE_ROT_90, &out2, &over2,
	                                             NULL);
	df_expect_bool_eq(t, true, s2 != DD_OK || out2.count == 0, "unaligned rotate refuses rather than trimming",
	                  __FILE__, __LINE__);
	df_array_free(&out2);
	lf_jpeg_transformer_destroy(unaligned_transformer, t->alloc);
	lf_jpeg_encoder_destroy(unaligned_encoder, t->alloc);

	df_encoded_image_release(unaligned);
	df_encoded_image_release(aligned);
	df_files_free(&ff);
}

/* files holds ONE long-lived encoder for every image it writes, and handle_error_exit throws out of
   libjpeg. An encode abandoned mid-scan therefore leaves global_state at CSTATE_SCANNING, and
   without a reset on entry every later encode - every thumbnail, every Convert - would ERREXIT with
   "Improper call to JPEG library" for the rest of the session. */
static void should_reuse_jpeg_encoder_after_abandoned_encode(dd_test* t)
{
	lf_jpeg_encoder* encoder = NULL;
	(void)lf_jpeg_encoder_create(t->alloc, &encoder);
	const df_image* surface = make_gradient_surface(32, 32);
	const lf_embedded_metadata none = {0};
	const lf_jpeg_options options = lf_jpeg_options_default();

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	dd_memory_file mf_start;
	dd_memory_file_growable(&mf_start, &arena);
	const dd_file_writer w_start = dd_memory_file_writer(&mf_start);
	dd_error start_error = {0};
	const dd_status start_status = lf_jpeg_encoder_start(encoder, (uint32_t)surface->pixels.width,
	                                                     (uint32_t)surface->pixels.height, DD_ORIENTATION_TOP_LEFT,
	                                                     &none, &options, &w_start, NULL, &start_error);
	df_expect_bool_eq(t, true, start_status == DD_OK, "encode started", __FILE__, __LINE__);

	const dd_image_view view = df_image_view(surface);
	dd_memory_file mf_out;
	dd_memory_file_growable(&mf_out, &arena);
	const dd_file_writer w_out = dd_memory_file_writer(&mf_out);
	dd_error encode_error = {0};
	const dd_status status = lf_jpeg_encoder_encode(encoder, &view, &none, &options, &arena, &w_out, NULL,
	                                                &encode_error);

	df_expect_bool_eq(t, false, status != DD_OK || dd_memory_file_bytes(&mf_out).len == 0,
	                  "encoder still usable after an abandoned encode", __FILE__, __LINE__);

	dd_arena_free(&arena);
	df_image_release(surface);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
}

/* A JPEG that ends inside its entropy data makes jpeg_read_coefficients suspend and hand back a
   null coefficient array, which transupp indexes straight into a crash. The rotate must refuse -
   and leave both codecs usable, because files holds one transformer and one encoder for every file. */
static void should_survive_truncated_lossless_rotate(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(256, 256);
	const df_encoded_image* whole = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	const dd_view_u8 data = df_encoded_image_data(whole);
	const size_t sos = sos_offset(data);

	df_expect_bool_eq(t, true, sos > 0 && sos + 64 < data.len, "test image has scan data to truncate", __FILE__,
	                  __LINE__);

	lf_jpeg_encoder* encoder = NULL;
	lf_jpeg_transformer* transformer = NULL;
	(void)lf_jpeg_encoder_create(t->alloc, &encoder);
	(void)lf_jpeg_transformer_create(t->alloc, &transformer);

	df_array out1;
	df_array_init(&out1, 1);
	bool over1 = false;
	const dd_status s1 = df_turn_jpeg_losslessly(transformer, encoder, dd_view_u8_make(data.p, sos + 64),
	                                             DRAW_SIMPLE_ROT_90, &out1, &over1, NULL);
	df_expect_bool_eq(t, true, s1 != DD_OK || out1.count == 0, "truncated rotate refuses", __FILE__, __LINE__);
	df_array_free(&out1);

	df_array out2;
	df_array_init(&out2, 1);
	bool over2 = false;
	const dd_status s2 = df_turn_jpeg_losslessly(transformer, encoder, data, DRAW_SIMPLE_ROT_90, &out2, &over2, NULL);
	df_expect_bool_eq(t, true, s2 == DD_OK && out2.count > 0, "transformer and encoder stay usable after the refusal",
	                  __FILE__, __LINE__);
	df_array_free(&out2);

	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	df_encoded_image_release(whole);
	df_files_free(&ff);
}

/* jpeg_read_coefficients holds every coefficient of the full-resolution image whatever scale the
   caller asked for, and transupp requests a second array the same size to rotate into. The decode
   budget divides by the scale factor, so it describes none of that - a rotate has to be measured
   against what its coefficients cost, or a hundred-megapixel photograph reaches libjpeg asking for
   gigabytes. */
static void should_refuse_an_over_budget_lossless_rotate(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(256, 256);
	const df_encoded_image* image = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);

	lf_jpeg_encoder* encoder = NULL;
	lf_jpeg_transformer* transformer = NULL;
	(void)lf_jpeg_encoder_create(t->alloc, &encoder);
	(void)lf_jpeg_transformer_create(t->alloc, &transformer);
	dd_error header_error = {0};

	df_expect_bool_eq(t, true,
	                  lf_jpeg_transformer_read_header(transformer, df_encoded_image_data(image), &header_error) ==
	                      DD_OK,
	                  "header read", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, jpeg_frame(df_encoded_image_data(image)).working_bytes,
	                 "a baseline single-scan jpeg decodes a block at a time", __FILE__, __LINE__);

	/* 256 x 256 at 4:2:0 is 32 x 32 luma blocks and 16 x 16 of each chroma, at 128 bytes a block. */
	const int64_t expected = (32 * 32 + 2 * 16 * 16) * 128;
	df_expect_u64_eq(t, (uint64_t)expected, (uint64_t)lf_jpeg_transformer_coefficient_bytes(transformer),
	                 "a rotate holds the whole image however little it would decode", __FILE__, __LINE__);

	const int64_t restore_budget = df_render_max_decode_bytes();
	df_render_set_max_decode_bytes(expected * 2 - 1);

	df_array out1;
	df_array_init(&out1, 1);
	bool over_budget = false;
	const dd_status s1 = df_turn_jpeg_losslessly(transformer, encoder, df_encoded_image_data(image), DRAW_SIMPLE_ROT_90,
	                                             &out1, &over_budget, NULL);
	df_expect_bool_eq(t, true, s1 != DD_OK || out1.count == 0, "a rotate one byte over its workspace refuses", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, over_budget, "and says the budget is why, which is not an imperfect rotate", __FILE__,
	                  __LINE__);
	df_array_free(&out1);

	df_render_set_max_decode_bytes(expected * 2);
	df_array out2;
	df_array_init(&out2, 1);
	const dd_status s2 = df_turn_jpeg_losslessly(transformer, encoder, df_encoded_image_data(image), DRAW_SIMPLE_ROT_90,
	                                             &out2, &over_budget, NULL);
	df_expect_bool_eq(t, true, s2 == DD_OK && out2.count > 0,
	                  "the same rotate is taken when source and workspace both fit", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, over_budget, "and is not reported as over budget", __FILE__, __LINE__);
	df_array_free(&out2);

	df_render_set_max_decode_bytes(restore_budget);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	df_encoded_image_release(image);
	df_files_free(&ff);
}

/* A lossless rotate refused for its budget must not turn into a re-encode. The re-encode holds the
   decoded picture and a rotated copy - more than the rotate was refused for - and gives up quality
   besides, so a JPEG that could have turned losslessly came back lossy from a check meant to bound
   memory. The budget here fits the decode the re-encode would start with, but not the rotate. */
static void should_not_re_encode_a_rotate_refused_for_its_budget(dd_test* t)
{
	struct
	{
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t load_buf[DF_PATH_CAP];
	uint8_t save_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Lossless0.jpg"), dd_slice_of(load_buf, sizeof load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(save_buf, sizeof save_buf));

	df_array source;
	df_array_init(&source, 1);
	(void)df_test_read_file(load_path, &source);

	lf_jpeg_transformer* transformer = NULL;
	(void)lf_jpeg_transformer_create(t->alloc, &transformer);
	dd_error header_error = {0};
	df_expect_bool_eq(t, true,
	                  lf_jpeg_transformer_read_header(transformer, df_array_bytes(&source), &header_error) == DD_OK,
	                  "header read", __FILE__, __LINE__);
	const ld_size dimensions = {(int32_t)lf_jpeg_transformer_width(transformer),
	                            (int32_t)lf_jpeg_transformer_height(transformer)};
	const int64_t rotate_bytes = lf_jpeg_transformer_coefficient_bytes(transformer) * 2;
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	df_array_free(&source);

	const int64_t restore_budget = df_render_max_decode_bytes();
	df_render_set_max_decode_bytes(rotate_bytes - 1);
	df_expect_bool_eq(t, true, (int64_t)dimensions.width * dimensions.height * 4 <= df_render_max_decode_bytes(),
	                  "the decode a re-encode starts with fits the budget", __FILE__, __LINE__);

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_quadd_transform(df_quadd_from_size(dimensions), DRAW_SIMPLE_ROT_90);

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update(&storage->result, &ff, load_path, save_path, NULL, &edits, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_render_set_max_decode_bytes(restore_budget);

	df_expect_bool_eq(t, false, df_file_op_result_success(&storage->result.op),
	                  "the rotate is refused rather than re-encoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists(save_path), "and nothing is written in its place", __FILE__, __LINE__);

	df_file_update_result_free(&storage->result);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* libjpeg reduces while it decodes, which is what makes an enormous stitch affordable as a
   thumbnail - but a progressive stream must first buffer every coefficient of the full-resolution
   image, and no decode scale touches that. Charging only the reduced output let a stream whose
   coefficients alone run to gigabytes pass a budget that said kilobytes. */
static void should_charge_a_progressive_jpeg_for_its_coefficients(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);

	uint8_t prog_buf[DF_PATH_CAP];
	const dd_string prog_path = test_subfile_in(df_cs("excluded1"), df_cs("Progressive.jpg"),
	                                            dd_slice_of(prog_buf, sizeof prog_buf));
	df_file_load_result progressive = df_files_load(&ff, prog_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(progressive.i), "the progressive fixture loads", __FILE__,
	                  __LINE__);

	const df_image* grad = make_gradient_surface(256, 256);
	const df_encoded_image* baseline = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(baseline), "and a baseline control of the same shape encodes",
	                  __FILE__, __LINE__);

	const ld_size thumbnail = {32, 32};
	const int64_t scaled_output_bytes = INT64_C(32) * 32 * 4;
	const int64_t coefficient_bytes = (32 * 32 + 2 * 16 * 16) * 128;

	const int64_t restore_budget = df_render_max_decode_bytes();
	df_render_set_max_decode_bytes(scaled_output_bytes + coefficient_bytes - 1);

	const df_image* p1 = df_files_image_to_surface(&ff, progressive.i, thumbnail, false, NULL, 0,
	                                               DF_DECODE_INTENT_THUMBNAIL);
	df_expect_bool_eq(t, false, p1 != NULL, "a progressive thumbnail one byte short of its coefficients is refused",
	                  __FILE__, __LINE__);
	df_image_release(p1);

	const df_image* b1 = df_files_image_to_surface(&ff, baseline, thumbnail, false, NULL, 0,
	                                               DF_DECODE_INTENT_THUMBNAIL);
	df_expect_bool_eq(t, true, b1 != NULL, "a baseline thumbnail of the same picture is not", __FILE__, __LINE__);
	df_image_release(b1);

	df_render_set_max_decode_bytes(scaled_output_bytes + coefficient_bytes);
	const df_image* p2 = df_files_image_to_surface(&ff, progressive.i, thumbnail, false, NULL, 0,
	                                               DF_DECODE_INTENT_THUMBNAIL);
	df_expect_bool_eq(t, true, p2 != NULL, "and the progressive one is taken once its coefficients fit", __FILE__,
	                  __LINE__);
	df_image_release(p2);

	df_render_set_max_decode_bytes(restore_budget);
	df_encoded_image_release(baseline);
	df_file_load_result_free(&progressive);
	df_files_free(&ff);
}

static void should_rotate_lossless(dd_test* t)
{
	struct
	{
		uint8_t save_buf[DF_PATH_CAP];
		df_file_update_result res;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t load_buf[DF_PATH_CAP];
	uint8_t exp_buf[DF_PATH_CAP];
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                    dd_slice_of(storage->save_buf, sizeof storage->save_buf));
	const dd_string load_path = test_file_in(df_cs("Lossless0.jpg"), dd_slice_of(load_buf, sizeof load_buf));
	const dd_string exp_path = test_file_in(df_cs("Lossless90.jpg"), dd_slice_of(exp_buf, sizeof exp_buf));

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_quadd_transform(df_quadd_from_size((ld_size){640, 480}), DRAW_SIMPLE_ROT_90);

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update(&storage->res, &ff, load_path, save_path, NULL, &edits, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->res);
	df_files_free(&ff);

	const df_item_metadata expected = df_extract_properties(exp_path, DF_TEST_META_ALL);
	const df_item_metadata actual = df_extract_properties(save_path, DF_TEST_META_ALL);

	df_expect_u32_eq(t, expected.width, actual.width, "rotated width", __FILE__, __LINE__);
	df_expect_u32_eq(t, expected.height, actual.height, "rotated height", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static uint32_t exif_listing_dimension_tag(dd_test* t, const lf_exif_listing* listing, uint16_t tag)
{
	const lf_exif_listing_directory_list directories = lf_exif_listing_directories(listing);
	for (size_t d = 0; d < directories.len; ++d)
	{
		const lf_exif_listing_directory* dir = &directories.p[d];
		if (dir->directory != LF_EXIF_DIRECTORY_EXIF)
		{
			continue;
		}
		const lf_exif_listing_entry_list entries = lf_exif_directory_entries(listing, dir);
		for (size_t i = 0; i < entries.len; ++i)
		{
			const lf_exif_listing_entry* e = &entries.p[i];
			if (e->tag != tag)
			{
				continue;
			}
			const dd_view_u8 bytes = block_bytes_view(&listing->block, e->bytes);
			df_expect_bool_eq(t, true, e->type == 4 && bytes.len >= 4, "dimension tag is a LONG", __FILE__, __LINE__);
			const uint8_t* p = bytes.p;
			return listing->little_endian
			           ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))
			           : (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]);
		}
	}
	df_expect_bool_eq(t, true, false, "dimension tag is present", __FILE__, __LINE__);
	return 0;
}

static void should_rotate_lossless_exif_dimensions(dd_test* t)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRX8, 32, 16);
	df_expect_bool_eq(t, true, surface != NULL, "rotation fixture allocated", __FILE__, __LINE__);
	if (surface == NULL)
	{
		return;
	}
	(void)draw_surface_clear(surface->pixels, 0);

	const uint8_t exif[] = {'E', 'x', 'i', 'f', 0, 0,    'I', 'I', 42, 0, 8, 0, 0,  0, 1,    0, 0x69, 0x87, 4, 0, 1,
	                        0,   0,   0,   26,  0, 0,    0,   0,   0,  0, 0, 2, 0,  2, 0xa0, 4, 0,    1,    0, 0, 0,
	                        32,  0,   0,   0,   3, 0xa0, 4,   0,   1,  0, 0, 0, 16, 0, 0,    0, 0,    0,    0, 0};

	lf_embedded_metadata views = {0};
	views.exif = dd_view_u8_make(exif, sizeof exif);

	lf_jpeg_encoder* encoder = NULL;
	(void)lf_jpeg_encoder_create(t->alloc, &encoder);
	const dd_image_view view = df_image_view(surface);
	const lf_jpeg_options options = lf_jpeg_options_default();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	dd_arena enc_arena;
	dd_arena_init_growable(&enc_arena, t->alloc, 4096);
	dd_memory_file mf_out;
	dd_memory_file_growable(&mf_out, &enc_arena);
	const dd_file_writer w_out = dd_memory_file_writer(&mf_out);
	dd_error err = {0};
	const dd_status status = lf_jpeg_encoder_encode(encoder, &view, &views, &options, &scratch, &w_out, NULL, &err);
	dd_arena_free(&scratch);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	df_image_release(surface);

	df_array source;
	df_array_init(&source, 1);
	if (status == DD_OK)
	{
		const dd_view_u8 data = dd_memory_file_bytes(&mf_out);
		(void)append_bytes(&source, data.p, data.len);
	}
	dd_arena_free(&enc_arena);

	lf_jpeg_transformer* transformer = NULL;
	lf_jpeg_encoder* rotated_encoder = NULL;
	(void)lf_jpeg_transformer_create(t->alloc, &transformer);
	(void)lf_jpeg_encoder_create(t->alloc, &rotated_encoder);
	df_array rotated;
	df_array_init(&rotated, 1);
	bool over_budget = false;
	const dd_status rstat = df_turn_jpeg_losslessly(transformer, rotated_encoder, df_array_bytes(&source),
	                                                DRAW_SIMPLE_ROT_90, &rotated, &over_budget, NULL);
	lf_jpeg_encoder_destroy(rotated_encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	df_array_free(&source);

	df_expect_bool_eq(t, true, rstat == DD_OK && rotated.count > 0, "aligned JPEG rotated losslessly", __FILE__,
	                  __LINE__);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&rotated)), "rotated fixture saved", __FILE__,
	                  __LINE__);
	df_array_free(&rotated);

	df_files codecs;
	(void)df_files_init(&codecs);
	df_file_scan_result scanned = df_ff_scan_file(&codecs, path, df_string_empty());
	const lf_exif_listing* listing = exif_listing_of(df_file_scan_result_exif_bytes(&scanned));
	df_expect_bool_eq(t, true, listing != NULL, "exif listing succeeded", __FILE__, __LINE__);
	if (listing != NULL)
	{
		df_expect_bool_eq(t, false, lf_exif_listing_directories(listing).len == 0,
		                  "rotated EXIF is readable independently of JPEG header dimensions", __FILE__, __LINE__);
		df_expect_u32_eq(t, 16u, exif_listing_dimension_tag(t, listing, 0xa002),
		                 "EXIF width describes the rotated destination", __FILE__, __LINE__);
		df_expect_u32_eq(t, 32u, exif_listing_dimension_tag(t, listing, 0xa003),
		                 "EXIF height describes the rotated destination", __FILE__, __LINE__);
		dd_block_free(&listing->block, df_alloc());
	}
	df_file_scan_result_free(&scanned);
	df_files_free(&codecs);
}

/* Every 8-bit YCbCr JPEG belongs on the GPU NV12 path; the decoder averages whatever chroma the
   source carries down to one pair per 2x2 block. Only formats it cannot pack take the RGB path. */
static bool jpeg_uses_nv12(dd_test* t, df_files* ff, const char* name)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(loaded.i), "loaded jpeg", __FILE__, __LINE__);

	bool is_yuv = false;
	const df_image* decoded = df_files_test_decode_jpeg(ff, df_encoded_image_data(loaded.i), (ld_size){0, 0}, true,
	                                                    DF_DECODE_INTENT_DISPLAY, &is_yuv);
	df_expect_bool_eq(t, true, decoded != NULL, "decoded jpeg", __FILE__, __LINE__);
	df_image_release(decoded);
	df_file_load_result_free(&loaded);
	return is_yuv;
}

static void should_render_ycbcr_jpeg_as_nv12(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);

	df_expect_bool_eq(t, true, jpeg_uses_nv12(t, &ff, "exif-rotated.jpg"), "4:2:0 renders as nv12", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, jpeg_uses_nv12(t, &ff, "Small.jpg"), "4:2:2 renders as nv12", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, jpeg_uses_nv12(t, &ff, "cmyk.jpg"), "cmyk avoids nv12", __FILE__, __LINE__);

	df_files_free(&ff);
}

/* A 1:8 decode - what a very large image gets - returns one iMCU row per call, which for a source
   with no vertical chroma subsampling is a single luma row. The NV12 reader once averaged two chroma
   rows per output pair out of a buffer holding one, and indexed the pair from the call rather than
   from the image, so each output row took the wrong source row mixed with scratch libjpeg had never
   written. */
static void should_decode_scaled_422_jpeg_as_nv12(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);

	uint8_t donor_buf[DF_PATH_CAP];
	const dd_string donor_path = test_file_in(df_cs("Small.jpg"), dd_slice_of(donor_buf, sizeof donor_buf));
	df_file_load_result donor = df_files_load(&ff, donor_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(donor.i), "loaded 4:2:2 source", __FILE__, __LINE__);

	const int32_t extent = 1024;
	const uint32_t saturated = UINT32_C(0xFF0000FF);
	const uint32_t neutral = UINT32_C(0xFF808080);

	df_image* banded = df_image_create(DD_PIXEL_BGRX8, extent, extent);
	for (int32_t y = 0; y < extent; ++y)
	{
		const uint32_t band = ((y / 8) & 1) == 0 ? saturated : neutral;
		for (int32_t x = 0; x < extent; ++x)
		{
			(void)draw_surface_set_pixel(banded->pixels, x, y, band);
		}
	}

	df_file_encode_params params = df_file_encode_params_default();
	params.jpeg_source = df_encoded_image_data(donor.i);
	const df_encoded_image* encoded = df_files_surface_to_image(&ff, banded, NULL, &params, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(banded);
	df_file_load_result_free(&donor);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(encoded), "encoded jpeg", __FILE__, __LINE__);

	uint8_t enc_path_buf[DF_PATH_CAP];
	const dd_string encoded_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                       dd_slice_of(enc_path_buf, sizeof enc_path_buf));
	(void)df_test_write_file(encoded_path, df_encoded_image_data(encoded));
	df_file_scan_result scan_422 = df_ff_scan_file(&ff, encoded_path, df_string_empty());
	df_expect_text_ieq(t, df_cs("yuv422"), scan_422.pixel_format, "re-encoded as 4:2:2", __FILE__, __LINE__);
	df_file_scan_result_free(&scan_422);

	bool is_yuv = false;
	const df_image* decoded = df_files_test_decode_jpeg(&ff, df_encoded_image_data(encoded),
	                                                    (ld_size){extent / 8, extent / 8}, true,
	                                                    DF_DECODE_INTENT_THUMBNAIL, &is_yuv);
	df_expect_bool_eq(t, true, decoded != NULL, "decoded at 1:8", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, is_yuv, "scaled 4:2:2 renders as nv12", __FILE__, __LINE__);
	if (decoded != NULL)
	{
		df_expect_i32_eq(t, extent / 8, decoded->pixels.width, "at an eighth width", __FILE__, __LINE__);
		df_expect_i32_eq(t, extent / 8, decoded->pixels.height, "at an eighth height", __FILE__, __LINE__);

		int32_t worst = 255;
		for (int32_t y = 0; y < decoded->pixels.height / 2; ++y)
		{
			const uint8_t* row = decoded->pixels.pixels +
			                     decoded->pixels.stride * ((ptrdiff_t)decoded->pixels.height + y);
			for (int32_t x = 0; x < decoded->pixels.width; x += 2)
			{
				const int32_t diff = abs((int32_t)row[x + 1] - (int32_t)row[x]);
				if (diff < worst)
				{
					worst = diff;
				}
			}
		}
		df_expect_bool_eq(t, true, worst >= 130, "every chroma row reads its own band", __FILE__, __LINE__);
		df_image_release(decoded);
	}

	df_encoded_image_release(encoded);
	df_files_free(&ff);
}

/* Fixtures for the deep-precision and transfer-function paths are four flat horizontal bands, so a
   correct decode lands on known 8-bit values and a truncating or unconverted one visibly does not. */
static void should_decode_bands(dd_test* t, const char* name, const int32_t expected[4], int32_t tolerance)
{
	df_files ff;
	(void)df_files_init(&ff);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_subfile_in(df_cs("excluded1"), df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(loaded.i), "loaded band fixture", __FILE__, __LINE__);

	const df_image* surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                         DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, surface != NULL, "decoded band fixture", __FILE__, __LINE__);
	if (surface != NULL)
	{
		const int32_t cy = surface->pixels.height;
		for (int32_t band = 0; band < 4; ++band)
		{
			const uint8_t* row = surface_line(surface, cy * band / 4 + cy / 8);
			const int32_t want = expected[band];
			for (int32_t c = 0; c < 3; ++c)
			{
				df_expect_bool_eq(t, true, abs((int32_t)row[c] - want) <= tolerance, "band pixel value", __FILE__,
				                  __LINE__);
			}
		}
		df_image_release(surface);
	}

	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

/* 12-bit lossy and 16-bit lossless JPEGs used to fail to load outright. */
static void should_decode_deep_precision_jpeg(dd_test* t, const char* name)
{
	const int32_t expected[4] = {0, 85, 170, 255};
	should_decode_bands(t, name, expected, 2);
}

static void should_decode_lossless_grayscale_jpeg(dd_test* t, int32_t precision)
{
	struct jpeg_compress_struct encoder;
	struct jpeg_error_mgr error;
	memset(&encoder, 0, sizeof encoder);
	encoder.err = jpeg_std_error(&error);
	error.error_exit = libjpeg_test_error_exit;
	jpeg_create_compress(&encoder);

	unsigned char* encoded = NULL;
	unsigned long encoded_size = 0;
	jpeg_mem_dest(&encoder, &encoded, &encoded_size);
	encoder.image_width = 3;
	encoder.image_height = 1;
	encoder.input_components = 1;
	encoder.in_color_space = JCS_GRAYSCALE;
	jpeg_set_defaults(&encoder);
	encoder.data_precision = precision;
	jpeg_enable_lossless(&encoder, 1, 0);
	jpeg_start_compress(&encoder, TRUE);

	const uint32_t maximum = (1u << (uint32_t)precision) - 1u;
	if (precision == 8)
	{
		JSAMPLE samples[3] = {0, 85, 255};
		JSAMPROW row = samples;
		df_expect_u32_eq(t, 1u, jpeg_write_scanlines(&encoder, &row, 1), "grayscale fixture encoded", __FILE__,
		                 __LINE__);
	}
	else if (precision <= 12)
	{
		J12SAMPLE samples[3] = {0, (J12SAMPLE)(maximum / 3u), (J12SAMPLE)maximum};
		J12SAMPROW row = samples;
		df_expect_u32_eq(t, 1u, jpeg12_write_scanlines(&encoder, &row, 1), "wide grayscale fixture encoded", __FILE__,
		                 __LINE__);
	}
	else
	{
		J16SAMPLE samples[3] = {0, (J16SAMPLE)(maximum / 3u), (J16SAMPLE)maximum};
		J16SAMPROW row = samples;
		df_expect_u32_eq(t, 1u, jpeg16_write_scanlines(&encoder, &row, 1), "deep grayscale fixture encoded", __FILE__,
		                 __LINE__);
	}
	jpeg_finish_compress(&encoder);
	jpeg_destroy_compress(&encoder);

	df_files ff;
	(void)df_files_init(&ff);
	bool is_yuv = false;
	const df_image* surface = df_files_test_decode_jpeg(&ff, dd_view_u8_make(encoded, (size_t)encoded_size),
	                                                    (ld_size){0, 0}, false, DF_DECODE_INTENT_DISPLAY, &is_yuv);
	df_expect_bool_eq(t, true, surface != NULL, "the JPEG decoder decodes it without another codec's fallback",
	                  __FILE__, __LINE__);
	if (surface != NULL)
	{
		const uint8_t expected[3] = {0, 85, 255};
		const uint8_t* line = surface_line(surface, 0);
		for (int32_t x = 0; x < 3; ++x)
		{
			for (int32_t channel = 0; channel < 3; ++channel)
			{
				df_expect_u32_eq(t, expected[x], line[x * 4 + channel], "grayscale expands and scales correctly",
				                 __FILE__, __LINE__);
			}
		}
		df_image_release(surface);
	}

	free(encoded);
	df_files_free(&ff);
}

static void should_decode_lossless_8_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 8);
}

static void should_decode_lossless_9_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 9);
}

static void should_decode_lossless_10_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 10);
}

static void should_decode_lossless_11_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 11);
}

static void should_decode_lossless_12_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 12);
}

static void should_decode_lossless_13_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 13);
}

static void should_decode_lossless_16_bit_grayscale_jpeg(dd_test* t)
{
	should_decode_lossless_grayscale_jpeg(t, 16);
}

static void should_decode_associated_alpha_jxl(dd_test* t)
{
	JxlEncoder* encoder = JxlEncoderCreate(NULL);
	df_expect_bool_eq(t, true, encoder != NULL, "JXL encoder created", __FILE__, __LINE__);
	if (encoder == NULL)
	{
		return;
	}

	JxlBasicInfo info;
	JxlEncoderInitBasicInfo(&info);
	info.xsize = 2;
	info.ysize = 1;
	info.bits_per_sample = 8;
	info.uses_original_profile = JXL_TRUE;
	info.num_color_channels = 3;
	info.num_extra_channels = 1;
	info.alpha_bits = 8;
	info.alpha_premultiplied = JXL_TRUE;
	df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderSetBasicInfo(encoder, &info), "JXL basic info accepted", __FILE__,
	                 __LINE__);

	JxlColorEncoding color;
	JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
	df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderSetColorEncoding(encoder, &color), "JXL color encoding accepted",
	                 __FILE__, __LINE__);

	JxlEncoderFrameSettings* settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
	df_expect_bool_eq(t, true, settings != NULL, "JXL frame settings created", __FILE__, __LINE__);
	df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderSetFrameLossless(settings, JXL_TRUE), "lossless JXL fixture",
	                 __FILE__, __LINE__);

	const JxlPixelFormat format = {4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
	const uint8_t pixels[8] = {64, 32, 16, 128, 255, 128, 0, 255};
	df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderAddImageFrame(settings, &format, pixels, sizeof pixels),
	                 "JXL pixels accepted", __FILE__, __LINE__);
	JxlEncoderCloseInput(encoder);

	uint8_t encoded[4096];
	uint8_t* next = encoded;
	size_t available = sizeof encoded;
	df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderProcessOutput(encoder, &next, &available), "JXL fixture encoded",
	                 __FILE__, __LINE__);
	JxlEncoderDestroy(encoder);

	const df_image* surface = df_load_jxl(dd_view_u8_make(encoded, sizeof encoded - available), NULL, NULL);
	df_expect_bool_eq(t, true, surface != NULL, "associated-alpha JXL decodes", __FILE__, __LINE__);
	if (surface != NULL)
	{
		const uint8_t* line = surface_line(surface, 0);
		const int32_t expected[3] = {32, 64, 128};
		for (int32_t channel = 0; channel < 3; ++channel)
		{
			df_expect_bool_eq(t, true, abs((int32_t)line[channel] - expected[channel]) <= 1,
			                  "JXL float-to-byte quantization stays within one level of straight alpha", __FILE__,
			                  __LINE__);
		}
		df_expect_u32_eq(t, 128u, line[3], "unpremultiplication preserves alpha", __FILE__, __LINE__);
		df_expect_u32_eq(t, UINT32_C(0xffff8000), surface_pixel(surface, 1, 0), "opaque colors remain unchanged",
		                 __FILE__, __LINE__);
		df_image_release(surface);
	}
}

static void should_decode_associated_alpha_heif(dd_test* t)
{
	struct heif_context* context = heif_context_alloc();
	df_expect_bool_eq(t, true, context != NULL, "HEIF context created", __FILE__, __LINE__);
	if (context == NULL)
	{
		return;
	}

	struct heif_image* image = NULL;
	df_expect_i32_eq(t, heif_error_Ok,
	                 heif_image_create(2, 1, heif_colorspace_RGB, heif_chroma_interleaved_RGB, &image).code,
	                 "HEIF image created", __FILE__, __LINE__);
	df_expect_i32_eq(t, heif_error_Ok, heif_image_add_plane(image, heif_channel_interleaved, 2, 1, 8).code,
	                 "HEIF plane allocated", __FILE__, __LINE__);

	int stride = 0;
	uint8_t* plane = heif_image_get_plane(image, heif_channel_interleaved, &stride);
	df_expect_bool_eq(t, true, plane != NULL && stride >= 6, "HEIF plane available", __FILE__, __LINE__);
	if (plane != NULL)
	{
		memset(plane, 0, (size_t)stride);
		const uint8_t pixels[6] = {64, 32, 16, 255, 128, 0};
		memcpy(plane, pixels, sizeof pixels);
	}
	heif_image_set_premultiplied_alpha(image, 1);

	struct heif_encoder* encoder = NULL;
	df_expect_i32_eq(t, heif_error_Ok,
	                 heif_context_get_encoder_for_format(context, heif_compression_uncompressed, &encoder).code,
	                 "uncompressed HEIF encoder available", __FILE__, __LINE__);
	struct heif_image_handle* handle = NULL;
	df_expect_i32_eq(t, heif_error_Ok, heif_context_encode_image(context, image, encoder, NULL, &handle).code,
	                 "associated-alpha HEIF encoded", __FILE__, __LINE__);

	struct heif_image* alpha = NULL;
	df_expect_i32_eq(t, heif_error_Ok,
	                 heif_image_create(2, 1, heif_colorspace_monochrome, heif_chroma_monochrome, &alpha).code,
	                 "HEIF auxiliary alpha image created", __FILE__, __LINE__);
	df_expect_i32_eq(t, heif_error_Ok, heif_image_add_plane(alpha, heif_channel_Y, 2, 1, 8).code,
	                 "HEIF alpha plane allocated", __FILE__, __LINE__);
	uint8_t* alpha_plane = heif_image_get_plane(alpha, heif_channel_Y, &stride);
	df_expect_bool_eq(t, true, alpha_plane != NULL && stride >= 2, "HEIF alpha plane available", __FILE__, __LINE__);
	if (alpha_plane != NULL)
	{
		memset(alpha_plane, 0, (size_t)stride);
		alpha_plane[0] = 128;
		alpha_plane[1] = 255;
	}
	struct heif_image_handle* alpha_handle = NULL;
	df_expect_i32_eq(t, heif_error_Ok, heif_context_encode_image(context, alpha, encoder, NULL, &alpha_handle).code,
	                 "HEIF auxiliary alpha encoded", __FILE__, __LINE__);

	const heif_item_id image_id = heif_image_handle_get_item_id(handle);
	const heif_item_id alpha_id = heif_image_handle_get_item_id(alpha_handle);
	const char alpha_type[] = "\0\0\0\0urn:mpeg:mpegB:cicp:systems:auxiliary:alpha";
	df_expect_i32_eq(t, heif_error_Ok,
	                 heif_item_add_raw_property(context, alpha_id, heif_fourcc('a', 'u', 'x', 'C'), NULL,
	                                            (const uint8_t*)alpha_type, sizeof alpha_type, 1, NULL)
	                     .code,
	                 "alpha role declared", __FILE__, __LINE__);
	df_expect_i32_eq(t, heif_error_Ok,
	                 heif_context_add_item_reference(context, heif_fourcc('a', 'u', 'x', 'l'), alpha_id, image_id).code,
	                 "alpha attached", __FILE__, __LINE__);
	df_expect_i32_eq(t, heif_error_Ok,
	                 heif_context_add_item_reference(context, heif_fourcc('p', 'r', 'e', 'm'), image_id, alpha_id).code,
	                 "associated alpha declared", __FILE__, __LINE__);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".heif"), dd_slice_of(path_buf, sizeof path_buf));
	char cpath[DF_PATH_CAP];
	(void)snprintf(cpath, sizeof cpath, "%.*s", (int)path.len, (const char*)path.p);
	df_expect_i32_eq(t, heif_error_Ok, heif_context_write_to_file(context, cpath).code, "HEIF fixture saved", __FILE__,
	                 __LINE__);

	heif_image_handle_release(alpha_handle);
	heif_image_release(alpha);
	heif_image_handle_release(handle);
	heif_encoder_release(encoder);
	heif_image_release(image);
	heif_context_free(context);

	struct heif_context* check_context = heif_context_alloc();
	df_expect_bool_eq(t, true, check_context != NULL, "HEIF validation context created", __FILE__, __LINE__);
	if (check_context != NULL)
	{
		const struct heif_error opened = heif_context_read_from_file(check_context, cpath, NULL);
		df_expect_i32_eq(t, heif_error_Ok, opened.code, "HEIF validation opened", __FILE__, __LINE__);
		struct heif_image_handle* check_handle = NULL;
		const struct heif_error primary = heif_context_get_primary_image_handle(check_context, &check_handle);
		df_expect_i32_eq(t, heif_error_Ok, primary.code, "HEIF primary handle", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, heif_image_handle_is_premultiplied_alpha(check_handle) != 0,
		                  "fixture declares associated alpha", __FILE__, __LINE__);
		struct heif_image* decoded_image = NULL;
		const struct heif_error decoded = heif_decode_image(check_handle, &decoded_image, heif_colorspace_RGB,
		                                                    heif_chroma_interleaved_RGBA, NULL);
		df_expect_i32_eq(t, heif_error_Ok, decoded.code, "HEIF decoded", __FILE__, __LINE__);
		heif_image_release(decoded_image);
		heif_image_handle_release(check_handle);
		heif_context_free(check_context);
	}

	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(path, &bytes);
	df_expect_bool_eq(t, false, bytes.count == 0, "HEIF fixture opened", __FILE__, __LINE__);
	const df_image* surface = df_load_heif(df_array_bytes(&bytes), NULL, NULL, false);
	df_array_free(&bytes);
	df_expect_bool_eq(t, true, surface != NULL, "associated-alpha HEIF decodes", __FILE__, __LINE__);
	if (surface != NULL)
	{
		df_expect_u32_eq(t, UINT32_C(0x80804020), surface_pixel(surface, 0, 0),
		                 "HEIF associated colors become straight-alpha BGRA", __FILE__, __LINE__);
		df_expect_u32_eq(t, UINT32_C(0xffff8000), surface_pixel(surface, 1, 0), "HEIF opaque colors remain unchanged",
		                 __FILE__, __LINE__);
		df_image_release(surface);
	}
}

/* Scaling 16-bit samples gives 1, 33, 65, 97 where the old truncation gave 0, 32, 64, 96, so this
   only tells the two apart if it demands the exact value. */
static void should_scale_16bit_png(dd_test* t)
{
	const int32_t expected[4] = {1, 33, 65, 97};
	should_decode_bands(t, "deep16.png", expected, 0);
}

/* gamma.png declares gAMA 1.0, so its linear samples need an ~1/2.2 encode for an sRGB display. */
static void should_apply_png_gamma(dd_test* t)
{
	const int32_t expected[4] = {0, 136, 186, 224};
	should_decode_bands(t, "gamma.png", expected, 2);
}

/* SRC-019 - pixel decode must finish metadata reading so eXIf after IDAT still orients the loaded
   surface. */
static void should_read_png_orientation_after_idat(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	const df_image* grad = make_gradient_surface(16, 8);
	const df_encoded_image* image = df_files_surface_to_image(&ff, grad, NULL, NULL, DF_IMAGE_FORMAT_PNG, NULL);
	df_image_release(grad);
	df_files_free(&ff);

	const dd_view_u8 encoded = df_encoded_image_data(image);
	df_array png;
	df_array_init(&png, 1);
	(void)append_bytes(&png, encoded.p, encoded.len);
	df_encoded_image_release(image);

	const df_orientation_exif exif_block = df_make_orientation_exif(DD_ORIENTATION_RIGHT_TOP);
	df_array exif;
	df_array_init(&exif, 1);
	(void)append_bytes(&exif, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
	(void)append_bytes(&exif, exif_block.bytes, sizeof exif_block.bytes);
	insert_png_chunk_before_iend(&png, "eXIf", df_array_bytes(&exif));
	df_array_free(&exif);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".png"), dd_slice_of(path_buf, sizeof path_buf));
	(void)df_test_write_file(path, df_array_bytes(&png));
	df_array_free(&png);

	df_array reloaded;
	df_array_init(&reloaded, 1);
	(void)df_test_read_file(path, &reloaded);
	const df_image* loaded = df_load_png(df_array_bytes(&reloaded), false, NULL, false);
	df_array_free(&reloaded);

	df_expect_bool_eq(t, true, loaded != NULL, "png loaded", __FILE__, __LINE__);
	if (loaded != NULL)
	{
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, loaded->orientation, "trailing eXIf orientation",
		                         __FILE__, __LINE__);
		df_image_release(loaded);
	}
}

static void should_decode_12bit_gray_jpeg(dd_test* t)
{
	should_decode_deep_precision_jpeg(t, "deep12gray.jpg");
}

static void should_decode_12bit_colour_jpeg(dd_test* t)
{
	should_decode_deep_precision_jpeg(t, "deep12.jpg");
}

static void should_decode_16bit_gray_jpeg(dd_test* t)
{
	should_decode_deep_precision_jpeg(t, "deep16gray.jpg");
}

static void should_decode_16bit_colour_jpeg(dd_test* t)
{
	should_decode_deep_precision_jpeg(t, "deep16.jpg");
}

static void decode_thin_case(dd_test* t, df_files* ff, int32_t cx, int32_t cy, ld_size target_extent, const char* name)
{
	const df_image* grad = make_gradient_surface(cx, cy);
	const df_encoded_image* encoded = df_files_surface_to_image(ff, grad, NULL, NULL, DF_IMAGE_FORMAT_JPEG, NULL);
	df_image_release(grad);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(encoded), name, __FILE__, __LINE__);
	if (encoded == NULL)
	{
		return;
	}

	const df_image* packed = df_files_image_to_surface(ff, encoded, target_extent, false, NULL, 0,
	                                                   DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, packed != NULL, name, __FILE__, __LINE__);

	const df_image* planar_preferred = df_files_image_to_surface(ff, encoded, target_extent, true, NULL, 0,
	                                                             DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, planar_preferred != NULL, name, __FILE__, __LINE__);

	if (packed != NULL && planar_preferred != NULL)
	{
		df_expect_bool_eq(t, true, planar_preferred->pixels.format == DD_PIXEL_BGRX8, name, __FILE__, __LINE__);
		df_expect_i32_eq(t, packed->pixels.width, planar_preferred->pixels.width, name, __FILE__, __LINE__);
		df_expect_i32_eq(t, packed->pixels.height, planar_preferred->pixels.height, name, __FILE__, __LINE__);
		df_expect_orientation_eq(t, packed->orientation, planar_preferred->orientation, name, __FILE__, __LINE__);
	}

	df_image_release(planar_preferred);
	df_image_release(packed);
	df_encoded_image_release(encoded);
}

static void should_decode_thin_jpeg_when_planar_is_preferred(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	decode_thin_case(t, &ff, 1, 8, (ld_size){0, 0}, "one-pixel width");
	decode_thin_case(t, &ff, 8, 1, (ld_size){0, 0}, "one-pixel height");
	decode_thin_case(t, &ff, 8, 8, (ld_size){1, 1}, "scaled to one pixel");
	df_files_free(&ff);
}

/* The pixel format is what the properties panel and list rows show, and it is indexed for search.
   Chroma subsampling is a headline property of a JPEG, so it belongs in that name - and it has to
   use the same words HEIF, WebP and video already use or a search for one finds only some of them. */
static void should_report_jpeg_chroma_subsampling(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);

	const struct
	{
		const char* file;
		const char* expected;
	} cases[3] = {
		{"exif-rotated.jpg", "yuv420"},
		{"Small.jpg", "yuv422"},
		{"cmyk.jpg", "ycck"},
	};

	for (size_t i = 0; i < 3; ++i)
	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = test_file_in(df_cs(cases[i].file), dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result sr = df_ff_scan_file(&ff, path, df_string_empty());
		df_expect_text_ieq(t, df_cs(cases[i].expected), sr.pixel_format, cases[i].file, __FILE__, __LINE__);
		df_file_scan_result_free(&sr);
	}

	df_files_free(&ff);
}

/* ---- WebP tests ---------------------------------------------------------------------------------------------- */

typedef struct webp_chunk
{
	char tag[5];
	df_array data;
} webp_chunk;

static void webp_chunks_free(df_array* chunks)
{
	for (size_t i = 0; i < chunks->count; ++i)
	{
		webp_chunk* c = (webp_chunk*)df_array_at(chunks, i);
		df_array_free(&c->data);
	}
	df_array_free(chunks);
}

static void read_webp_chunks(dd_test* t, dd_string path, df_array* out_chunks)
{
	df_array bytes;
	df_array_init(&bytes, 1);
	df_expect_bool_eq(t, true, df_test_read_file(path, &bytes) == DD_OK, "open webp", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bytes.count > 12u, "webp larger than the RIFF header", __FILE__, __LINE__);

	for (size_t pos = 12; pos + 8 <= bytes.count;)
	{
		uint32_t len = 0;
		memcpy(&len, bytes.p + pos + 4, 4);
		const size_t payload = pos + 8;
		if (len > bytes.count - payload)
		{
			break;
		}
		webp_chunk* c = (webp_chunk*)df_array_push(out_chunks);
		if (c == NULL)
		{
			break;
		}
		memcpy(c->tag, bytes.p + pos, 4);
		c->tag[4] = '\0';
		df_array_init(&c->data, 1);
		(void)append_bytes(&c->data, bytes.p + payload, len);
		pos = payload + len + (len & 1u);
	}
	df_array_free(&bytes);
}

/* Regression guard for the WebP metadata rewrite. The XMP handler used to re-emit
   chunks grouped by category and then truncate the file, so a save could move the
   XMP packet on top of image or alpha data and destroy the picture. Saving metadata
   must leave every non-XMP chunk byte-identical and in its original position, and
   the image must still decode unchanged. */
static void should_preserve_webp_chunks_on_metadata_save(dd_test* t)
{
	struct
	{
		df_metadata_edits first;
		df_file_update_result r1;
		df_metadata_edits second;
		df_file_update_result r2;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	uint8_t load_buf[DF_PATH_CAP];
	uint8_t save_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("lake.webp"), dd_slice_of(load_buf, sizeof load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(save_buf, sizeof save_buf));

	df_file_load_result original = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&original), "original webp loaded", __FILE__, __LINE__);

	df_metadata_edits_init(&storage->first);
	storage->first.has_rating = true;
	storage->first.rating = 3;
	store_file_update(&storage->r1, &ff, load_path, save_path, &storage->first, NULL, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r1);
	df_metadata_edits_free(&storage->first);

	df_array after_first;
	df_array_init(&after_first, sizeof(webp_chunk));
	read_webp_chunks(t, save_path, &after_first);

	df_metadata_edits_init(&storage->second);
	storage->second.has_rating = true;
	storage->second.rating = 5;
	store_file_update_in_place(&storage->r2, &ff, save_path, &storage->second, NULL, NULL, false, df_string_empty(),
	                           NULL);
	df_file_update_result_free(&storage->r2);
	df_metadata_edits_free(&storage->second);

	df_array after_second;
	df_array_init(&after_second, sizeof(webp_chunk));
	read_webp_chunks(t, save_path, &after_second);

	df_expect_size_eq(t, after_first.count, after_second.count, "chunk count unchanged", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, after_first.count >= 3u, "extended webp has image and metadata chunks", __FILE__,
	                  __LINE__);

	bool has_xmp = false;
	for (size_t i = 0; i < after_first.count; ++i)
	{
		const webp_chunk* c = (const webp_chunk*)df_array_at(&after_first, i);
		if (strcmp(c->tag, "XMP ") == 0)
		{
			has_xmp = true;
		}
	}
	df_expect_bool_eq(t, true, has_xmp, "xmp chunk written", __FILE__, __LINE__);

	for (size_t i = 0; i < after_first.count && i < after_second.count; ++i)
	{
		const webp_chunk* c1 = (const webp_chunk*)df_array_at(&after_first, i);
		const webp_chunk* c2 = (const webp_chunk*)df_array_at(&after_second, i);
		df_expect_text_eq(t, df_cs(c1->tag), df_cs(c2->tag), "chunk tag", __FILE__, __LINE__);
		if (strcmp(c1->tag, "XMP ") != 0)
		{
			DD_EXPECT_BYTES(t, df_array_bytes(&c1->data), df_array_bytes(&c2->data));
		}
	}

	webp_chunks_free(&after_second);
	webp_chunks_free(&after_first);

	df_file_load_result reloaded = df_files_load(&ff, save_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&reloaded), "webp still decodes", __FILE__, __LINE__);
	const ld_size orig_dims = df_file_load_result_dimensions(&original);
	const ld_size reload_dims = df_file_load_result_dimensions(&reloaded);
	df_expect_i32_eq(t, orig_dims.width, reload_dims.width, "width preserved", __FILE__, __LINE__);
	df_expect_i32_eq(t, orig_dims.height, reload_dims.height, "height preserved", __FILE__, __LINE__);

	df_file_scan_result scanned = df_ff_scan_file(&ff, save_path, df_string_empty());
	df_item_metadata props = {0};
	df_file_scan_result_to_props(&scanned, &props);
	df_expect_i32_eq(t, 5, props.rating, "rating written", __FILE__, __LINE__);

	df_file_scan_result_free(&scanned);
	df_file_load_result_free(&reloaded);
	df_file_load_result_free(&original);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* Regression guard for the WebP save-quality path. */
static void should_honor_webp_save_quality(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t lossless_buf[DF_PATH_CAP];
		df_file_update_result r1;
		df_file_update_result r2;
		df_file_update_result r3;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string load_path = test_file_in(df_cs("Test.jpg"),
	                                         dd_slice_of(storage->load_buf, sizeof storage->load_buf));
	df_file_load_result source = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&source), "source loaded", __FILE__, __LINE__);
	df_file_load_result_free(&source);

	uint8_t low_buf[DF_PATH_CAP];
	uint8_t high_buf[DF_PATH_CAP];
	const dd_string lossless_path = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(storage->lossless_buf,
	                                                                                    sizeof storage->lossless_buf));
	const dd_string low_path = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(low_buf, sizeof low_buf));
	const dd_string high_path = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(high_buf, sizeof high_buf));

	df_file_encode_params p1 = df_file_encode_params_default();
	p1.webp_lossless = true;
	store_file_update(&storage->r1, &ff, load_path, lossless_path, NULL, NULL, &p1, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r1);

	df_file_encode_params p2 = df_file_encode_params_default();
	p2.webp_lossless = false;
	p2.webp_quality = 1;
	store_file_update(&storage->r2, &ff, load_path, low_path, NULL, NULL, &p2, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r2);

	df_file_encode_params p3 = df_file_encode_params_default();
	p3.webp_lossless = false;
	p3.webp_quality = 95;
	store_file_update(&storage->r3, &ff, load_path, high_path, NULL, NULL, &p3, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r3);

	const uint64_t lossless_size = file_size_of(lossless_path);
	const uint64_t low_size = file_size_of(low_path);
	const uint64_t high_size = file_size_of(high_path);

	df_expect_bool_eq(t, true, lossless_size > 0 && low_size > 0 && high_size > 0, "webp files written", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, lossless_size > low_size, "webp lossless larger than low quality", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, high_size > low_size, "webp high quality larger than low quality", __FILE__, __LINE__);

	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool read_webp_compression_of(dd_string path, lf_webp_compression* out)
{
	df_array bytes;
	df_array_init(&bytes, 1);
	const bool ok = df_test_read_file(path, &bytes) == DD_OK && lf_read_webp_compression(df_array_bytes(&bytes), out);
	df_array_free(&bytes);
	return ok;
}

/* A WebP turned, resized or edited in place is written as a WebP again, and keeps how it was compressed
   whatever the save settings say - a lossless one stays lossless, a lossy one keeps at least its own
   quality - as a JPEG keeps its own tables. A conversion is what the settings are for. */
static void should_keep_a_webp_compressed_as_it_was(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		uint8_t lossless_buf[DF_PATH_CAP];
		df_file_update_result rl;
		df_file_update_result rf;
		df_file_update_result rr1;
		df_file_update_result rr2;
		df_file_update_result rc;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string load_path = test_file_in(df_cs("Test.jpg"),
	                                         dd_slice_of(storage->load_buf, sizeof storage->load_buf));

	const df_file_encode_params defaults = df_file_encode_params_default();
	df_expect_bool_eq(t, true, !defaults.webp_lossless && defaults.webp_quality < 80, "the defaults are lossy",
	                  __FILE__, __LINE__);

	uint8_t fine_buf[DF_PATH_CAP];
	uint8_t conv_buf[DF_PATH_CAP];
	const dd_string lossless = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(storage->lossless_buf,
	                                                                               sizeof storage->lossless_buf));
	const dd_string fine = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(fine_buf, sizeof fine_buf));
	const dd_string converted = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(conv_buf, sizeof conv_buf));

	df_file_encode_params pl = defaults;
	pl.webp_lossless = true;
	pl.webp_quality = 70;
	store_file_update(&storage->rl, &ff, load_path, lossless, NULL, NULL, &pl, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->rl.op), "made lossless", __FILE__, __LINE__);
	df_file_update_result_free(&storage->rl);

	df_file_encode_params pf = defaults;
	pf.webp_lossless = false;
	pf.webp_quality = 95;
	store_file_update(&storage->rf, &ff, load_path, fine, NULL, NULL, &pf, false, df_string_empty(), df_string_empty(),
	                  NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->rf.op), "made fine", __FILE__, __LINE__);
	df_file_update_result_free(&storage->rf);

	df_image_edits resize_edits;
	df_image_edits_init(&resize_edits);
	resize_edits.scale = (ld_size){320, 320};

	store_file_update_in_place(&storage->rr1, &ff, lossless, NULL, &resize_edits, &defaults, false, df_string_empty(),
	                           NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->rr1.op), "a lossless WebP resized in place",
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->rr1);
	lf_webp_compression kept_lossless = {0};
	df_expect_bool_eq(t, true, read_webp_compression_of(lossless, &kept_lossless) && kept_lossless.lossless,
	                  "stays lossless", __FILE__, __LINE__);

	lf_webp_compression before = {0};
	const bool has_before = read_webp_compression_of(fine, &before);
	store_file_update_in_place(&storage->rr2, &ff, fine, NULL, &resize_edits, &defaults, false, df_string_empty(),
	                           NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->rr2.op), "a fine lossy WebP resized in place",
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->rr2);
	lf_webp_compression after = {0};
	const bool has_after = read_webp_compression_of(fine, &after);
	df_expect_bool_eq(t, true, has_before && has_after && !after.lossless && after.quality >= before.quality - 5,
	                  "keeps its quality", __FILE__, __LINE__);

	df_file_encode_params convert = defaults;
	convert.reencode = true;
	store_file_update(&storage->rc, &ff, lossless, converted, NULL, NULL, &convert, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->rc.op), "converted", __FILE__, __LINE__);
	df_file_update_result_free(&storage->rc);
	lf_webp_compression as_asked = {0};
	df_expect_bool_eq(t, true, read_webp_compression_of(converted, &as_asked) && !as_asked.lossless,
	                  "a conversion is written as the settings ask", __FILE__, __LINE__);

	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* The WebP loader used to tag every surface bgra8, which forces the renderer down
   the alpha-blended path for images that are entirely opaque. Verify the decoded
   format follows the bitstream: opaque in, bgrx8 out; alpha in, bgra8 out. */
static void should_tag_webp_surface_alpha(dd_test* t)
{
	uint8_t opaque_buf[DF_PATH_CAP];
	const dd_string opaque_path = test_file_in(df_cs("lake.webp"), dd_slice_of(opaque_buf, sizeof opaque_buf));
	df_array opaque_data;
	df_array_init(&opaque_data, 1);
	(void)df_test_read_file(opaque_path, &opaque_data);
	df_expect_bool_eq(t, false, opaque_data.count == 0, "opaque webp read", __FILE__, __LINE__);

	const df_image* opaque_surface = df_load_webp(df_array_bytes(&opaque_data), false, (ld_size){0, 0}, false);
	df_array_free(&opaque_data);
	df_expect_bool_eq(t, true, opaque_surface != NULL, "opaque webp decoded", __FILE__, __LINE__);
	if (opaque_surface != NULL)
	{
		df_expect_bool_eq(t, true, opaque_surface->pixels.format == DD_PIXEL_BGRX8, "opaque webp surface is bgrx8",
		                  __FILE__, __LINE__);
		df_image_release(opaque_surface);
	}

	df_image* transparent = df_image_create(DD_PIXEL_BGRA8, 16, 16);
	df_expect_bool_eq(t, true, transparent != NULL, "alpha surface allocated", __FILE__, __LINE__);
	if (transparent == NULL)
	{
		return;
	}
	for (int32_t y = 0; y < 16; ++y)
	{
		for (int32_t x = 0; x < 16; ++x)
		{
			const uint32_t c = ((uint32_t)(x * 16) << 24) | UINT32_C(0x00FF8040);
			(void)draw_surface_set_pixel(transparent->pixels, x, y, c);
		}
	}

	df_file_encode_params params = df_file_encode_params_default();
	params.webp_lossless = true;
	const df_encoded_image* encoded = df_save_webp(transparent, NULL, &params, NULL);
	df_image_release(transparent);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(encoded), "alpha webp encoded", __FILE__, __LINE__);
	if (encoded != NULL)
	{
		const df_image* decoded = df_load_webp(df_encoded_image_data(encoded), false, (ld_size){0, 0}, false);
		df_expect_bool_eq(t, true, decoded != NULL, "alpha webp decoded", __FILE__, __LINE__);
		if (decoded != NULL)
		{
			df_expect_bool_eq(t, true, decoded->pixels.format == DD_PIXEL_BGRA8, "alpha webp surface is bgra8",
			                  __FILE__, __LINE__);
			df_image_release(decoded);
		}
		df_encoded_image_release(encoded);
	}
}

static void should_decode_webp_at_the_requested_size(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs("lake.webp"), dd_slice_of(path_buf, sizeof path_buf));
	df_array data;
	df_array_init(&data, 1);
	(void)df_test_read_file(path, &data);

	const df_image* full = df_load_webp(df_array_bytes(&data), false, (ld_size){0, 0}, false);
	df_expect_bool_eq(t, true, full != NULL, "the fixture decodes", __FILE__, __LINE__);
	if (full == NULL)
	{
		df_array_free(&data);
		return;
	}

	const ld_size native = {full->pixels.width, full->pixels.height};
	const ld_size target = {native.width / 4, native.height / 4};

	const df_image* scaled = df_load_webp(df_array_bytes(&data), false, target, false);
	df_expect_bool_eq(t, true, scaled != NULL, "a reduced decode succeeds", __FILE__, __LINE__);
	if (scaled != NULL)
	{
		df_expect_bool_eq(t, true, scaled->pixels.width <= target.width, "the decode fits inside the requested width",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, scaled->pixels.height <= target.height, "and inside the requested height", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, scaled->pixels.width > native.width / 8, "and is not scaled past the target",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, scaled->pixels.format == full->pixels.format, "and keeps the format the file earned",
		                  __FILE__, __LINE__);

		const double full_aspect = (double)native.width / (double)native.height;
		const double scaled_aspect = (double)scaled->pixels.width / (double)scaled->pixels.height;
		df_expect_near(t, full_aspect, scaled_aspect, 0.02, "the reduced decode keeps the aspect ratio", __FILE__,
		               __LINE__);

		const df_image* larger = df_load_webp(df_array_bytes(&data), false,
		                                      (ld_size){native.width * 2, native.height * 2}, false);
		if (larger != NULL)
		{
			df_expect_i32_eq(t, native.width, larger->pixels.width, "a larger target does not enlarge", __FILE__,
			                 __LINE__);
			df_image_release(larger);
		}

		df_files ff;
		(void)df_files_init(&ff);
		const df_image* full_copy = df_load_webp(df_array_bytes(&data), false, (ld_size){0, 0}, false);
		const df_image* scaled_after = df_files_fit_within(&ff, full_copy, target);
		df_image_release(full_copy);
		if (scaled_after != NULL)
		{
			df_expect_i32_eq(t, scaled_after->pixels.width, scaled->pixels.width,
			                 "a reduced decode agrees with decode-then-scale on width", __FILE__, __LINE__);
			df_expect_i32_eq(t, scaled_after->pixels.height, scaled->pixels.height,
			                 "a reduced decode agrees with decode-then-scale on height", __FILE__, __LINE__);
			df_image_release(scaled_after);
		}
		df_files_free(&ff);
		df_image_release(scaled);
	}

	df_image_release(full);
	df_array_free(&data);
}

static size_t image_byte_size(const df_image* img)
{
	LD_CHECK(img->pixels.stride >= 0 && img->pixels.height >= 0);
	const size_t plane = (size_t)img->pixels.stride * (size_t)img->pixels.height;
	return img->pixels.format == DD_PIXEL_NV12 ? plane * 3u / 2u : plane;
}

static void should_decode_opaque_lossy_webp_as_nv12(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs("lake.webp"), dd_slice_of(path_buf, sizeof path_buf));
	df_array data;
	df_array_init(&data, 1);
	(void)df_test_read_file(path, &data);

	const df_image* rgb = df_load_webp(df_array_bytes(&data), false, (ld_size){0, 0}, false);
	const df_image* nv12 = df_load_webp(df_array_bytes(&data), true, (ld_size){0, 0}, false);

	df_expect_bool_eq(t, true, rgb != NULL && rgb->pixels.format == DD_PIXEL_BGRX8, "webp RGB fallback decoded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, nv12 != NULL && nv12->pixels.format == DD_PIXEL_NV12, "webp NV12 decoded", __FILE__,
	                  __LINE__);
	if (rgb == NULL || nv12 == NULL)
	{
		df_image_release(nv12);
		df_image_release(rgb);
		df_array_free(&data);
		return;
	}

	df_expect_bool_eq(t, true, image_byte_size(nv12) * 2u < image_byte_size(rgb),
	                  "webp NV12 uses less than half the RGB surface memory", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, nv12->limited_range, "webp NV12 limited range", __FILE__, __LINE__);

	df_image* converted = NULL;
	df_av_scaler* scaler = df_av_scaler_create();
	df_expect_bool_eq(t, true,
	                  df_av_scaler_convert_yuv_surface(scaler, nv12, NULL, DD_YUV_BT601, DD_CHROMA_CENTRE, &converted),
	                  "webp NV12 converts for comparison", __FILE__, __LINE__);
	df_av_scaler_destroy(scaler);

	if (converted != NULL)
	{
		const double avg_diff = df_mean_channel_difference(rgb, converted);
		df_expect_bool_eq(t, true, avg_diff < 3.0, "webp NV12 average RGB difference < 3.0", __FILE__, __LINE__);
		df_image_release(converted);
	}

	df_file_encode_params planar_params = df_file_encode_params_default();
	planar_params.webp_quality = DF_THUMBNAIL_WEBP_QUALITY;
	planar_params.webp_fast = true;
	const df_encoded_image* planar_encoded = df_save_webp(nv12, NULL, &planar_params, NULL);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(planar_encoded),
	                  "nv12 encodes as webp through the planar path", __FILE__, __LINE__);
	if (planar_encoded != NULL)
	{
		df_files planar_ff;
		(void)df_files_init(&planar_ff);
		const df_image* round_trip = df_files_image_to_surface(&planar_ff, planar_encoded, (ld_size){0, 0}, false, NULL,
		                                                       0, DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, round_trip != NULL, "the planar webp decodes again", __FILE__, __LINE__);
		if (round_trip != NULL)
		{
			df_expect_i32_eq(t, rgb->pixels.width, round_trip->pixels.width, "the planar webp keeps its width",
			                 __FILE__, __LINE__);
			df_expect_i32_eq(t, rgb->pixels.height, round_trip->pixels.height, "the planar webp keeps its height",
			                 __FILE__, __LINE__);
			const double planar_avg = df_mean_channel_difference(rgb, round_trip);
			df_expect_bool_eq(t, true, planar_avg < 6.0, "planar webp round trip average difference < 6.0", __FILE__,
			                  __LINE__);
			df_image_release(round_trip);
		}
		df_files_free(&planar_ff);
		df_encoded_image_release(planar_encoded);
	}

	df_files ff;
	(void)df_files_init(&ff);
	const ld_size dimensions = {rgb->pixels.width, rgb->pixels.height};
	df_encoded_image* image = df_encoded_image_make(df_array_bytes(&data), dimensions, DF_IMAGE_FORMAT_WEBP,
	                                                DD_ORIENTATION_TOP_LEFT);
	const df_image* dispatched = df_files_image_to_surface(&ff, image, (ld_size){0, 0}, true, NULL, 0,
	                                                       DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, dispatched != NULL && dispatched->pixels.format == DD_PIXEL_NV12,
	                  "webp image dispatch preserves NV12", __FILE__, __LINE__);
	df_image_release(dispatched);

	const ld_size target_extent = {32, 32};
	const df_image* scaled = df_files_image_to_surface(&ff, image, target_extent, true, NULL, 0,
	                                                   DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, scaled != NULL && scaled->pixels.format == DD_PIXEL_BGRX8,
	                  "webp NV12 downscale produces target RGB", __FILE__, __LINE__);
	if (scaled != NULL)
	{
		const ld_size exp_dims = draw_scale_dimensions_to_size(dimensions, target_extent, true);
		df_expect_i32_eq(t, exp_dims.width, scaled->pixels.width, "webp downscale width", __FILE__, __LINE__);
		df_expect_i32_eq(t, exp_dims.height, scaled->pixels.height, "webp downscale height", __FILE__, __LINE__);
		df_image_release(scaled);
	}

	df_encoded_image_release(image);
	df_files_free(&ff);
	df_image_release(nv12);
	df_image_release(rgb);
	df_array_free(&data);
}

/* A JPEG thumbnail used to be decoded YCbCr -> packed by libjpeg, reduced, then converted packed ->
   YCbCr again by libwebp before VP8 saw it. */
static void should_thumbnail_a_jpeg_without_leaving_yuv(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_array data;
	df_array_init(&data, 1);
	(void)df_test_read_file(path, &data);
	df_expect_bool_eq(t, false, data.count == 0, "loaded jpeg bytes", __FILE__, __LINE__);

	const ld_size ceiling = {256, 256};
	const df_image* surface = df_files_bytes_to_surface(&ff, df_array_bytes(&data), ceiling, true,
	                                                    DF_DECODE_INTENT_THUMBNAIL);
	df_expect_bool_eq(t, true, surface != NULL, "thumbnail decode produced a surface", __FILE__, __LINE__);
	if (surface != NULL)
	{
		df_expect_bool_eq(t, true, surface->pixels.format == DD_PIXEL_NV12, "a 4:2:0 jpeg stays planar to the encoder",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, surface->limited_range, "jpeg planes are full range", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, surface->pixels.width <= ceiling.width && surface->pixels.height <= ceiling.height,
		                  "the planar reduction honours the ceiling", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, ((surface->pixels.width | surface->pixels.height) & 1) == 0,
		                  "the planar reduction lands on an even extent", __FILE__, __LINE__);

		const df_encoded_image* thumb = df_files_surface_to_thumbnail(&ff, surface);
		df_expect_bool_eq(t, true, df_encoded_image_is_valid(thumb) && thumb->format == DF_IMAGE_FORMAT_WEBP,
		                  "the planar surface encodes as webp", __FILE__, __LINE__);

		const df_image* packed = df_files_bytes_to_surface(&ff, df_array_bytes(&data), ceiling, false,
		                                                   DF_DECODE_INTENT_THUMBNAIL);
		const df_image* decoded = df_files_image_to_surface(&ff, thumb, (ld_size){0, 0}, false, NULL, 0,
		                                                    DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, packed != NULL && decoded != NULL, "both comparison surfaces decoded", __FILE__,
		                  __LINE__);

		if (packed != NULL && decoded != NULL)
		{
			const int32_t common_cx = df_min_i32(packed->pixels.width, decoded->pixels.width);
			const int32_t common_cy = df_min_i32(packed->pixels.height, decoded->pixels.height);
			df_expect_bool_eq(t, true, packed->pixels.width - common_cx <= 1 && packed->pixels.height - common_cy <= 1,
			                  "the thumbnail is within a pixel of the packed decode on each axis", __FILE__, __LINE__);

			uint64_t difference = 0;
			for (int32_t y = 0; y < common_cy; ++y)
			{
				const uint8_t* expected = surface_line(packed, y);
				const uint8_t* actual = surface_line(decoded, y);
				for (int32_t x = 0; x < common_cx * 4; x += 4)
				{
					for (int32_t channel = 0; channel < 3; ++channel)
					{
						difference += (uint64_t)abs((int32_t)expected[x + channel] - (int32_t)actual[x + channel]);
					}
				}
			}
			const double average = (double)difference / (double)(common_cx * common_cy * 3);
			df_expect_bool_eq(t, true, average < 5.5, "planar thumbnail average difference < 5.5", __FILE__, __LINE__);
		}

		df_image_release(decoded);
		df_image_release(packed);
		df_encoded_image_release(thumb);
		df_image_release(surface);
	}

	df_array_free(&data);
	df_files_free(&ff);
}

static void should_let_the_caller_choose_the_decoded_pixel_format(dd_test* t)
{
	const bool saved = df_setting()->use_yuv;
	const bool saved_allowed = df_yuv_textures_allowed();

	df_files ff;
	(void)df_files_init(&ff);
	uint8_t webp_buf[DF_PATH_CAP];
	uint8_t jpeg_buf[DF_PATH_CAP];
	const dd_string webp_path = test_file_in(df_cs("lake.webp"), dd_slice_of(webp_buf, sizeof webp_buf));
	const dd_string jpeg_path = test_file_in(df_cs("exif-rotated.jpg"), dd_slice_of(jpeg_buf, sizeof jpeg_buf));

	df_array webp;
	df_array_init(&webp, 1);
	(void)df_test_read_file(webp_path, &webp);
	df_file_load_result jpeg = df_files_load(&ff, jpeg_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(jpeg.i), "loaded jpeg", __FILE__, __LINE__);

	const df_image* webp_yuv = df_load_webp(df_array_bytes(&webp), true, (ld_size){0, 0}, false);
	const df_image* jpeg_yuv = df_file_load_result_to_surface(&jpeg, (ld_size){0, 0}, true, NULL, 0,
	                                                          DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, webp_yuv != NULL && webp_yuv->pixels.format == DD_PIXEL_NV12,
	                  "webp nv12 when the caller allows it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, jpeg_yuv != NULL && jpeg_yuv->pixels.format == DD_PIXEL_NV12,
	                  "jpeg nv12 when the caller allows it", __FILE__, __LINE__);
	df_image_release(jpeg_yuv);
	df_image_release(webp_yuv);

	const df_image* webp_packed = df_load_webp(df_array_bytes(&webp), false, (ld_size){0, 0}, false);
	const df_image* jpeg_packed = df_file_load_result_to_surface(&jpeg, (ld_size){0, 0}, false, NULL, 0,
	                                                             DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, webp_packed != NULL && webp_packed->pixels.format == DD_PIXEL_BGRX8,
	                  "webp rgb when the caller refuses planar", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, jpeg_packed != NULL && jpeg_packed->pixels.format == DD_PIXEL_BGRX8,
	                  "jpeg rgb when the caller refuses planar", __FILE__, __LINE__);
	df_image_release(jpeg_packed);
	df_image_release(webp_packed);

	df_setting()->use_yuv = false;
	df_set_yuv_textures_allowed(false);
	const df_image* webp_latched = df_load_webp(df_array_bytes(&webp), true, (ld_size){0, 0}, false);
	const df_image* jpeg_latched = df_file_load_result_to_surface(&jpeg, (ld_size){0, 0}, true, NULL, 0,
	                                                              DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, webp_latched != NULL && webp_latched->pixels.format == DD_PIXEL_NV12,
	                  "webp still honours the caller with the fault latch set", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, jpeg_latched != NULL && jpeg_latched->pixels.format == DD_PIXEL_NV12,
	                  "jpeg still honours the caller with the fault latch set", __FILE__, __LINE__);
	df_image_release(jpeg_latched);
	df_image_release(webp_latched);

	df_setting()->use_yuv = saved;
	df_set_yuv_textures_allowed(saved_allowed);
	df_file_load_result_free(&jpeg);
	df_array_free(&webp);
	df_files_free(&ff);
}

static void should_decode_odd_sized_webp_as_nv12(dd_test* t)
{
	const ld_size odd_extent = {321, 215};
	df_image* surface = df_image_create(DD_PIXEL_BGRX8, odd_extent.width, odd_extent.height);
	df_expect_bool_eq(t, true, surface != NULL, "allocated odd surface", __FILE__, __LINE__);
	if (surface == NULL)
	{
		return;
	}
	for (int32_t y = 0; y < odd_extent.height; ++y)
	{
		for (int32_t x = 0; x < odd_extent.width; ++x)
		{
			const uint32_t c = UINT32_C(0xFF000000) | ((uint32_t)(x & 0xff) << 16) | ((uint32_t)(y & 0xff) << 8) |
			                   (uint32_t)((x + y) & 0xff);
			(void)draw_surface_set_pixel(surface->pixels, x, y, c);
		}
	}

	df_file_encode_params params = df_file_encode_params_default();
	params.webp_quality = DF_THUMBNAIL_WEBP_QUALITY;
	params.webp_fast = true;
	const df_encoded_image* encoded = df_save_webp(surface, NULL, &params, NULL);
	df_image_release(surface);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(encoded), "encoded odd webp", __FILE__, __LINE__);
	if (encoded != NULL)
	{
		const df_image* decoded = df_load_webp(df_encoded_image_data(encoded), true, (ld_size){0, 0}, false);
		df_expect_bool_eq(t, true, decoded != NULL && decoded->pixels.format == DD_PIXEL_NV12,
		                  "odd webp decodes as nv12", __FILE__, __LINE__);
		if (decoded != NULL)
		{
			df_expect_i32_eq(t, 320, decoded->pixels.width, "odd webp width cropped to even", __FILE__, __LINE__);
			df_expect_i32_eq(t, 214, decoded->pixels.height, "odd webp height cropped to even", __FILE__, __LINE__);
			df_image_release(decoded);
		}
		df_encoded_image_release(encoded);
	}
}

static void should_keep_thumbnail_alpha_only_when_needed(dd_test* t)
{
	df_files ff;
	(void)df_files_init(&ff);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	const ld_size max_dim = df_setting()->thumbnail_max_dimension;
	const df_image* photo = df_file_load_result_to_surface(&loaded, max_dim, false, NULL, 0,
	                                                       DF_DECODE_INTENT_THUMBNAIL);
	df_file_load_result_free(&loaded);
	df_expect_bool_eq(t, true, photo != NULL, "loaded photo surface", __FILE__, __LINE__);
	if (photo == NULL)
	{
		df_files_free(&ff);
		return;
	}

	const ld_size extent = {photo->pixels.width, photo->pixels.height};
	df_image* opaque = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
	df_image* translucent = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
	for (int32_t y = 0; y < extent.height; ++y)
	{
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint32_t rgb = surface_pixel(photo, x, y) | UINT32_C(0xFF000000);
			(void)draw_surface_set_pixel(opaque->pixels, x, y, rgb);
			(void)draw_surface_set_pixel(translucent->pixels, x, y,
			                             x < extent.width / 2 ? (rgb & UINT32_C(0x00ffffff)) : rgb);
		}
	}
	df_image_release(photo);

	const df_encoded_image* opaque_thumb = df_files_surface_to_thumbnail(&ff, opaque);
	const df_encoded_image* translucent_thumb = df_files_surface_to_thumbnail(&ff, translucent);
	df_image_release(opaque);

	df_expect_bool_eq(t, true, df_encoded_image_is_valid(opaque_thumb) && opaque_thumb->format == DF_IMAGE_FORMAT_WEBP,
	                  "opaque thumbnail is stored as webp", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_encoded_image_is_valid(translucent_thumb) && translucent_thumb->format == DF_IMAGE_FORMAT_WEBP,
	                  "translucent thumbnail is stored as webp", __FILE__, __LINE__);

	const df_image* opaque_surface = df_files_image_to_surface(&ff, opaque_thumb, (ld_size){0, 0}, true, NULL, 0,
	                                                           DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, opaque_surface != NULL && opaque_surface->pixels.format == DD_PIXEL_NV12,
	                  "opaque thumbnail drops its alpha plane and decodes as nv12", __FILE__, __LINE__);
	df_image_release(opaque_surface);

	const df_image* translucent_surface = df_files_image_to_surface(&ff, translucent_thumb, (ld_size){0, 0}, true, NULL,
	                                                                0, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, translucent_surface != NULL && translucent_surface->pixels.format == DD_PIXEL_BGRA8,
	                  "translucent thumbnail keeps its alpha plane", __FILE__, __LINE__);
	if (translucent_surface != NULL)
	{
		df_expect_bool_eq(t, true,
		                  (surface_pixel(translucent_surface, extent.width / 4, extent.height / 2) >> 24) < 128u,
		                  "transparent half survives the thumbnail round trip", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  (surface_pixel(translucent_surface, extent.width * 3 / 4, extent.height / 2) >> 24) > 200u,
		                  "opaque half survives the thumbnail round trip", __FILE__, __LINE__);
		df_image_release(translucent_surface);
	}

	const df_encoded_image* png = df_save_png(translucent, NULL, NULL, NULL);
	df_image_release(translucent);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(png), "encoded png reference", __FILE__, __LINE__);
	if (png != NULL && translucent_thumb != NULL)
	{
		df_expect_bool_eq(t, true, translucent_thumb->len * 2u < png->len,
		                  "webp thumbnail is far smaller than the png it replaces", __FILE__, __LINE__);
	}

	df_encoded_image_release(png);
	df_encoded_image_release(translucent_thumb);
	df_encoded_image_release(opaque_thumb);
	df_files_free(&ff);
}

static void should_refuse_truncated_webp_decode(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs("lake.webp"), dd_slice_of(path_buf, sizeof path_buf));
	df_array data;
	df_array_init(&data, 1);
	(void)df_test_read_file(path, &data);

	size_t truncated_size = 0;
	for (size_t size = 12; size < data.count; ++size)
	{
		WebPBitstreamFeatures features;
		if (WebPGetFeatures(data.p, size, &features) == VP8_STATUS_OK)
		{
			truncated_size = size;
			break;
		}
	}

	df_expect_bool_eq(t, true, truncated_size > 0, "truncated webp retains a readable header", __FILE__, __LINE__);
	const df_image* partial = df_load_webp(dd_view_u8_make(data.p, truncated_size), false, (ld_size){0, 0}, false);
	df_expect_bool_eq(t, true, partial == NULL, "truncated webp does not return an allocated partial surface", __FILE__,
	                  __LINE__);
	df_image_release(partial);
	df_array_free(&data);
}

/* ---- RAW, read-only formats, save, JXL, AVIF ----------------------------------------------------------------- */

static void should_refuse_a_file_too_large_to_hold(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));

	df_array source;
	df_array_init(&source, 1);
	(void)df_test_read_file(src_path, &source);
	df_expect_bool_eq(t, false, source.count == 0, "the fixture loaded", __FILE__, __LINE__);

	sys_file f = {0};
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(path, mode, &f, NULL) == DD_OK)
	{
		size_t done = 0;
		(void)sys_file_write_at(&f, 0, df_array_bytes(&source), &done, NULL);
		(void)sys_file_set_size(&f, TEST_MAX_BLOB_SIZE + 1024u, NULL);
		sys_file_close(&f);
	}
	df_array_free(&source);

	df_expect_bool_eq(t, true, file_size_of(path) > TEST_MAX_BLOB_SIZE, "the fixture is past the ceiling", __FILE__,
	                  __LINE__);

	df_files ff;
	(void)df_files_init(&ff);
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, loaded.success, "an oversized file does not load", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, loaded.reason == DF_LOAD_FAILURE_TOO_LARGE,
	                  "and says so as a property of the file rather than as an unreadable one", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(loaded.i), "no truncated image is handed back", __FILE__,
	                  __LINE__);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);

	df_array whole;
	df_array_init(&whole, 1);
	df_expect_bool_eq(t, false, df_test_read_file(path, &whole) == DD_OK,
	                  "reading the whole file refuses rather than truncating", __FILE__, __LINE__);
	df_array_free(&whole);

	sys_file rf = {0};
	const sys_open_mode rmode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(path, rmode, &rf, NULL) == DD_OK)
	{
		uint8_t head[1024];
		size_t got = 0;
		(void)sys_file_read_at(&rf, 0, dd_slice_of(head, sizeof head), &got, NULL);
		df_expect_size_eq(t, 1024, got, "an explicit prefix is still served", __FILE__, __LINE__);
		sys_file_close(&rf);
	}

	(void)sys_path_delete(path, NULL);
}

static void should_convert_raw_to_jpeg(dd_test* t)
{
	struct
	{
		uint8_t load_buf[DF_PATH_CAP];
		df_file_update_result res;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t save_buf[DF_PATH_CAP];
	uint8_t xmp_buf[DF_PATH_CAP];
	const dd_string load_path = test_subfile_in(df_cs("raw"), df_cs("Screws.CR2"),
	                                            dd_slice_of(storage->load_buf, sizeof storage->load_buf));
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(save_buf, sizeof save_buf));

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update(&storage->res, &ff, load_path, save_path, NULL, NULL, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->res);

	const dd_string sidecar = df_detect_xmp_sidecar(load_path, dd_slice_of(xmp_buf, sizeof xmp_buf));
	df_file_scan_result sr_expected = df_ff_scan_file(&ff, load_path, sidecar);
	df_file_scan_result sr_actual = df_ff_scan_file(&ff, save_path, df_string_empty());

	df_item_metadata expected = {0};
	df_item_metadata actual = {0};
	df_file_scan_result_to_props(&sr_expected, &expected);
	df_file_scan_result_to_props(&sr_actual, &actual);

	df_expect_text_ieq(t, df_interned_text(expected.tags), df_interned_text(actual.tags), "tags", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(expected.title), df_interned_text(actual.title), "title", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_interned_text(expected.description), df_interned_text(actual.description), "description",
	                   __FILE__, __LINE__);
	df_expect_u32_eq(t, expected.width, actual.width, "width", __FILE__, __LINE__);
	df_expect_u32_eq(t, expected.height, actual.height, "height", __FILE__, __LINE__);

	df_file_scan_result_free(&sr_actual);
	df_file_scan_result_free(&sr_expected);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_decode_a_read_only_format(dd_test* t, const char* name)
{
	df_files ff;
	(void)df_files_init(&ff);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_format_in(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);

	const df_image* surface = loaded.s;
	df_expect_bool_eq(t, true, surface != NULL, name, __FILE__, __LINE__);
	if (surface != NULL)
	{
		df_expect_i32_eq(t, 32, surface->pixels.width, "width", __FILE__, __LINE__);
		df_expect_i32_eq(t, 24, surface->pixels.height, "height", __FILE__, __LINE__);

		if (!txt_str_ends(df_cs(name), df_cs(".pgm")))
		{
			const uint8_t* first = surface_line(surface, 0);
			const uint8_t* last = surface_line(surface, surface->pixels.height - 1) +
			                      (size_t)(surface->pixels.width - 1) * 4u;
			df_expect_bool_eq(t, true, first[2] > 200u && first[1] < 60u && first[0] < 60u,
			                  "top left is the red corner", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, last[0] > 100u && last[0] < 160u, "carries the blue channel", __FILE__,
			                  __LINE__);
		}
	}

	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

static void should_decode_gradient_bmp(dd_test* t)
{
	should_decode_a_read_only_format(t, "gradient.bmp");
}

static void should_decode_gradient_tga(dd_test* t)
{
	should_decode_a_read_only_format(t, "gradient.tga");
}

static void should_decode_gradient_sgi(dd_test* t)
{
	should_decode_a_read_only_format(t, "gradient.sgi");
}

static void should_decode_gradient_pcx(dd_test* t)
{
	should_decode_a_read_only_format(t, "gradient.pcx");
}

static void should_decode_gradient_ppm(dd_test* t)
{
	should_decode_a_read_only_format(t, "gradient.ppm");
}

static void should_decode_gradient_pgm(dd_test* t)
{
	should_decode_a_read_only_format(t, "gradient.pgm");
}

static void should_save(dd_test* t, const char* ext, bool should_support_metadata)
{
	struct
	{
		df_file_update_result res;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t save_buf[DF_PATH_CAP];
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string save_path = df_test_temps_next_path(df_cs(ext), dd_slice_of(save_buf, sizeof save_buf));
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_image_edits color;
	df_image_edits_init(&color);
	store_file_update(&storage->res, &ff, load_path, save_path, NULL, &color, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->res);
	df_files_free(&ff);

	const df_item_metadata expected = df_extract_properties(load_path, DF_TEST_META_ALL);
	const df_item_metadata actual = df_extract_properties(save_path, DF_TEST_META_ALL);

	df_expect_u32_eq(t, expected.width, actual.width, "saved width", __FILE__, __LINE__);
	df_expect_u32_eq(t, expected.height, actual.height, "saved height", __FILE__, __LINE__);
	if (should_support_metadata)
	{
		df_expect_metadata(t, &expected, &actual, ext, __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_save_png(dd_test* t)
{
	should_save(t, ".png", true);
}

static void should_save_jpg(dd_test* t)
{
	should_save(t, ".jpg", true);
}

static void should_save_webp(dd_test* t)
{
	should_save(t, ".webp", true);
}

static void should_save_jxl(dd_test* t)
{
	should_save(t, ".jxl", true);
}

static void should_save_avif(dd_test* t)
{
	should_save(t, ".avif", true);
}

static void should_answer_a_psd_cut_short_as_unreadable(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_in(df_cs("cherrys.psd"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".psd"), dd_slice_of(path_buf, sizeof path_buf));

	df_array whole;
	df_array_init(&whole, 1);
	(void)df_test_read_file(src_path, &whole);
	df_expect_bool_eq(t, true, df_test_write_file(path, dd_view_u8_make(whole.p, whole.count / 2u)), "cut short",
	                  __FILE__, __LINE__);
	df_array_free(&whole);

	df_files ff;
	(void)df_files_init(&ff);
	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, loaded.success, "nothing loaded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, loaded.reason == DF_LOAD_FAILURE_UNREADABLE, "named unreadable", __FILE__, __LINE__);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

/* A JPEG XL's readers take its orientation from the codestream, where JPEG, PNG and WebP keep it in
   their EXIF. */
static void should_save_a_turned_photo_as_a_turned_jxl(dd_test* t)
{
	struct
	{
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("exif-rotated.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result source = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_expect_bool_eq(t, true, source.orientation != DD_ORIENTATION_TOP_LEFT, "the fixture is stored turned", __FILE__,
	                  __LINE__);

	const int32_t sides[2] = {0, 160};
	for (size_t i = 0; i < 2; ++i)
	{
		uint8_t save_buf[DF_PATH_CAP];
		const dd_string save_path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(save_buf, sizeof save_buf));
		df_image_edits edits;
		df_image_edits_init(&edits);
		if (sides[i] > 0)
		{
			edits.scale = (ld_size){sides[i], sides[i]};
		}

		store_file_update(&storage->result, &ff, load_path, save_path, NULL, &edits, NULL, false, df_string_empty(),
		                  df_string_empty(), NULL, NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->result.op.error_message,
		                  __FILE__, __LINE__);
		df_file_update_result_free(&storage->result);

		df_file_scan_result saved = df_ff_scan_file(&ff, save_path, df_string_empty());
		df_expect_bool_eq(t, true, saved.format == LF_IMAGE_FORMAT_JXL, "written as JPEG XL", __FILE__, __LINE__);
		df_expect_orientation_eq(t, source.orientation, saved.orientation, "orientation", __FILE__, __LINE__);

		df_file_load_result loaded = df_files_load(&ff, save_path, false, DF_DECODE_INTENT_DISPLAY);
		df_expect_bool_eq(t, true, loaded.success, "decoded", __FILE__, __LINE__);
		df_expect_orientation_eq(t, source.orientation, df_file_load_result_orientation(&loaded), "decoded orientation",
		                         __FILE__, __LINE__);
		df_file_load_result_free(&loaded);

		const bool source_landscape = source.width > source.height;
		df_expect_bool_eq(t, source_landscape, saved.width > saved.height, "stored as the source is", __FILE__,
		                  __LINE__);
		df_file_scan_result_free(&saved);
	}

	df_file_scan_result_free(&source);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_convert_a_turned_heif_upright(dd_test* t)
{
	struct
	{
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_subfile_in(df_cs("excluded1"), df_cs("melnik-rotated.heic"),
	                                            dd_slice_of(load_buf, sizeof load_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result source = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_expect_bool_eq(t, true, df_file_scan_result_exif_bytes(&source).len > 0 && source.height > source.width,
	                  "the fixture is a portrait carrying EXIF", __FILE__, __LINE__);
	df_file_scan_result_free(&source);

	const char* const exts[4] = {".jpg", ".webp", ".jxl", ".avif"};
	const int32_t sides[2] = {0, 640};
	for (size_t ei = 0; ei < 4; ++ei)
	{
		for (size_t si = 0; si < 2; ++si)
		{
			if (df_debug_build() && sides[si] == 0 && ei >= 2)
			{
				continue;
			}
			uint8_t save_buf[DF_PATH_CAP];
			const dd_string save_path = df_test_temps_next_path(df_cs(exts[ei]),
			                                                    dd_slice_of(save_buf, sizeof save_buf));
			df_image_edits edits;
			df_image_edits_init(&edits);
			if (sides[si] > 0)
			{
				edits.scale = (ld_size){sides[si], sides[si]};
			}

			store_file_update(&storage->result, &ff, load_path, save_path, NULL, &edits, NULL, false, df_string_empty(),
			                  df_string_empty(), NULL, NULL);
			df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->result.op.error_message,
			                  __FILE__, __LINE__);
			df_file_update_result_free(&storage->result);

			df_file_scan_result saved = df_ff_scan_file(&ff, save_path, df_string_empty());
			df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, saved.orientation, "stands upright", __FILE__,
			                         __LINE__);
			df_expect_bool_eq(t, true, saved.height > saved.width, "stored as the portrait it is", __FILE__, __LINE__);
			df_file_scan_result_free(&saved);

			df_file_load_result loaded = df_files_load(&ff, save_path, false, DF_DECODE_INTENT_DISPLAY);
			const ld_size dims = df_file_load_result_dimensions(&loaded);
			df_expect_bool_eq(t, true, loaded.success && dims.height > dims.width, "decodes as a portrait", __FILE__,
			                  __LINE__);
			df_file_load_result_free(&loaded);
		}
	}

	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_turn_a_heif_and_a_jxl_where_they_keep_a_turn(dd_test* t)
{
	struct
	{
		df_file_update_result clockwise;
		df_file_update_result back;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const char* const names[3] = {"melnik.heic", "hato.profile0.10bpc.yuv420.avif", "zoltan-tasi.jxl"};
	for (size_t i = 0; i < 3; ++i)
	{
		uint8_t fix_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string fixture = test_file_in(df_cs(names[i]), dd_slice_of(fix_buf, sizeof fix_buf));
		const dd_string path = df_test_temps_next_path(sys_path_extension(fixture),
		                                               dd_slice_of(path_buf, sizeof path_buf));
		copy_test_file(fixture, path);

		df_files ff;
		(void)df_files_init(&ff);
		const df_image* before = df_ff_shown_picture(&ff, path);
		const uint64_t size_before = file_size_of(path);

		store_file_turn(&storage->clockwise, &ff, path, DRAW_SIMPLE_ROT_90);
		df_expect_bool_eq(t, true, df_file_op_result_success(&storage->clockwise.op),
		                  storage->clockwise.op.error_message, __FILE__, __LINE__);
		df_file_update_result_free(&storage->clockwise);

		const uint64_t size_after = file_size_of(path);
		df_expect_bool_eq(t, true, size_after >= size_before && size_after - size_before < 4096u, "not encoded again",
		                  __FILE__, __LINE__);

		const int32_t exp_w = before->pixels.height;
		const int32_t exp_h = before->pixels.width;
		df_image* expected = df_image_create(before->pixels.format, exp_w, exp_h);
		(void)draw_surface_transform(df_image_view(before), DRAW_SIMPLE_ROT_270, expected->pixels);
		const df_image* after = df_ff_shown_picture(&ff, path);
		df_expect_i32_eq(t, expected->pixels.width, after->pixels.width, "shows turned width", __FILE__, __LINE__);
		df_expect_i32_eq(t, expected->pixels.height, after->pixels.height, "shows turned height", __FILE__, __LINE__);
		const double mean = df_mean_channel_difference(expected, after);
		df_expect_bool_eq(t, true, mean < 2.0, "shows its picture turned clockwise", __FILE__, __LINE__);
		df_image_release(after);
		df_image_release(expected);

		store_file_turn(&storage->back, &ff, path, DRAW_SIMPLE_ROT_270);
		df_expect_bool_eq(t, true, df_file_op_result_success(&storage->back.op), storage->back.op.error_message,
		                  __FILE__, __LINE__);
		df_file_update_result_free(&storage->back);
		const df_image* upright = df_ff_shown_picture(&ff, path);
		df_expect_image_eq(t, before, upright, "shows as it did, turned back", __FILE__, __LINE__);
		df_image_release(upright);
		df_image_release(before);
		df_files_free(&ff);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_copy_an_unchanged_jxl_as_it_is(dd_test* t)
{
	struct
	{
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t fix_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string fixture = test_file_in(df_cs("zoltan-tasi.jxl"), dd_slice_of(fix_buf, sizeof fix_buf));
	const dd_string source = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string destination = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(dst_buf, sizeof dst_buf));
	copy_test_file(fixture, source);

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update(&storage->result, &ff, source, destination, NULL, NULL, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->result.op.error_message,
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->result);
	df_files_free(&ff);

	df_array before;
	df_array after;
	df_array_init(&before, 1);
	df_array_init(&after, 1);
	(void)df_test_read_file(source, &before);
	(void)df_test_read_file(destination, &after);
	DD_EXPECT_BYTES(t, df_array_bytes(&before), df_array_bytes(&after));
	df_array_free(&after);
	df_array_free(&before);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_honor_jxl_save_settings(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
		df_file_update_result saved_png;
		uint8_t ll_buf[DF_PATH_CAP];
		df_file_update_result r1;
		df_file_update_result r2;
		df_file_update_result r3;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string load_path = df_test_temps_next_path(df_cs(".png"),
	                                                    dd_slice_of(storage->png_buf, sizeof storage->png_buf));

	store_file_update(&storage->saved_png, &ff, src_path, load_path, NULL, NULL, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->saved_png.op), storage->saved_png.op.error_message,
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->saved_png);

	df_file_load_result source = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&source), "source loaded", __FILE__, __LINE__);

	uint8_t low_buf[DF_PATH_CAP];
	uint8_t high_buf[DF_PATH_CAP];
	const dd_string lossless_path = df_test_temps_next_path(df_cs(".jxl"),
	                                                        dd_slice_of(storage->ll_buf, sizeof storage->ll_buf));
	const dd_string low_path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(low_buf, sizeof low_buf));
	const dd_string high_path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(high_buf, sizeof high_buf));

	df_file_encode_params p1 = df_file_encode_params_default();
	p1.jxl_lossless = true;
	p1.jxl_quality = 90;
	store_file_update(&storage->r1, &ff, load_path, lossless_path, NULL, NULL, &p1, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r1);

	df_file_encode_params p2 = df_file_encode_params_default();
	p2.jxl_lossless = false;
	p2.jxl_quality = 10;
	store_file_update(&storage->r2, &ff, load_path, low_path, NULL, NULL, &p2, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r2);

	df_file_encode_params p3 = df_file_encode_params_default();
	p3.jxl_lossless = false;
	p3.jxl_quality = 95;
	store_file_update(&storage->r3, &ff, load_path, high_path, NULL, NULL, &p3, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r3);

	const uint64_t low_size = file_size_of(low_path);
	const uint64_t high_size = file_size_of(high_path);
	const uint64_t lossless_size = file_size_of(lossless_path);
	df_expect_bool_eq(t, true, low_size > 0 && high_size > low_size, "a higher quality keeps more", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, lossless_size > high_size, "lossless keeps the most", __FILE__, __LINE__);

	const df_image* expected = df_file_load_result_to_surface(&source, (ld_size){0, 0}, false, NULL, 0,
	                                                          DF_DECODE_INTENT_DISPLAY);
	df_file_load_result ll_loaded = df_files_load(&ff, lossless_path, false, DF_DECODE_INTENT_DISPLAY);
	const df_image* lossless = df_file_load_result_to_surface(&ll_loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                          DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, expected != NULL && lossless != NULL, "both decoded", __FILE__, __LINE__);
	if (expected != NULL && lossless != NULL)
	{
		df_expect_i32_eq(t, expected->pixels.width, lossless->pixels.width, "lossless width", __FILE__, __LINE__);
		df_expect_i32_eq(t, expected->pixels.height, lossless->pixels.height, "lossless height", __FILE__, __LINE__);
		int32_t differing = 0;
		for (int32_t y = 0; y < expected->pixels.height && differing == 0; ++y)
		{
			const uint8_t* a = surface_line(expected, y);
			const uint8_t* b = surface_line(lossless, y);
			for (int32_t x = 0; x < expected->pixels.width * 4; x += 4)
			{
				if (a[x] != b[x] || a[x + 1] != b[x + 1] || a[x + 2] != b[x + 2])
				{
					differing += 1;
				}
			}
		}
		df_expect_i32_eq(t, 0, differing, "lossless pixels match the source's decode", __FILE__, __LINE__);
	}

	df_image_release(lossless);
	df_file_load_result_free(&ll_loaded);
	df_image_release(expected);
	df_file_load_result_free(&source);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool read_jxl_compression_of(dd_test* t, dd_string path, lf_jxl_compression* out)
{
	df_array bytes;
	df_array_init(&bytes, 1);
	const bool ok = df_test_read_file(path, &bytes) == DD_OK &&
	                lf_read_jxl_compression(df_array_bytes(&bytes), t->alloc, out);
	df_array_free(&bytes);
	return ok;
}

static void should_keep_a_jxl_compressed_as_it_was(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
		df_file_update_result made_source;
		df_file_update_result r1;
		df_file_update_result resized;
		df_file_update_result r2;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string source = df_test_temps_next_path(df_cs(".png"),
	                                                 dd_slice_of(storage->png_buf, sizeof storage->png_buf));

	df_image_edits e256;
	df_image_edits_init(&e256);
	e256.scale = (ld_size){256, 256};
	store_file_update(&storage->made_source, &ff, src_path, source, NULL, &e256, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->made_source.op),
	                  storage->made_source.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&storage->made_source);

	const df_file_encode_params defaults = df_file_encode_params_default();
	df_expect_bool_eq(t, false, defaults.jxl_lossless, "the defaults are lossy", __FILE__, __LINE__);

	df_file_encode_params exact = defaults;
	exact.jxl_lossless = true;
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(path_buf, sizeof path_buf));
	store_file_update(&storage->r1, &ff, source, path, NULL, NULL, &exact, false, df_string_empty(), df_string_empty(),
	                  NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r1.op), "a lossless JPEG XL made", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&storage->r1);

	df_image_edits e128;
	df_image_edits_init(&e128);
	e128.scale = (ld_size){128, 128};
	store_file_update_in_place(&storage->resized, &ff, path, NULL, &e128, &defaults, false, df_string_empty(), NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->resized.op), storage->resized.op.error_message,
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->resized);

	lf_jxl_compression kept = {0};
	df_expect_bool_eq(t, true, read_jxl_compression_of(t, path, &kept) && kept.lossless, "stays lossless", __FILE__,
	                  __LINE__);

	df_file_encode_params convert = defaults;
	convert.reencode = true;
	uint8_t conv_buf[DF_PATH_CAP];
	const dd_string converted = df_test_temps_next_path(df_cs(".jxl"), dd_slice_of(conv_buf, sizeof conv_buf));
	store_file_update(&storage->r2, &ff, path, converted, NULL, NULL, &convert, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r2.op), "converted", __FILE__, __LINE__);
	df_file_update_result_free(&storage->r2);

	lf_jxl_compression as_asked = {0};
	df_expect_bool_eq(t, true, read_jxl_compression_of(t, converted, &as_asked) && !as_asked.lossless,
	                  "a conversion is written as the settings ask", __FILE__, __LINE__);

	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_save_a_turned_photo_as_a_turned_avif(dd_test* t)
{
	struct
	{
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t load_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("exif-rotated.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result source = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_expect_bool_eq(t, true, source.orientation != DD_ORIENTATION_TOP_LEFT, "the fixture is stored turned", __FILE__,
	                  __LINE__);
	const df_image* shown = df_ff_shown_picture(&ff, load_path);

	const int32_t sides[2] = {0, 160};
	for (size_t i = 0; i < 2; ++i)
	{
		uint8_t save_buf[DF_PATH_CAP];
		const dd_string save_path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(save_buf, sizeof save_buf));
		df_image_edits edits;
		df_image_edits_init(&edits);
		if (sides[i] > 0)
		{
			edits.scale = (ld_size){sides[i], sides[i]};
		}

		store_file_update(&storage->result, &ff, load_path, save_path, NULL, &edits, NULL, false, df_string_empty(),
		                  df_string_empty(), NULL, NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->result.op.error_message,
		                  __FILE__, __LINE__);
		df_file_update_result_free(&storage->result);

		df_file_scan_result saved = df_ff_scan_file(&ff, save_path, df_string_empty());
		df_expect_bool_eq(t, true, saved.format == LF_IMAGE_FORMAT_HEIF, "written as AVIF", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, saved.orientation_applied, "turned by its image's rotation and mirror", __FILE__,
		                  __LINE__);

		dd_view_u8 exif = df_file_scan_result_exif_bytes(&saved);
		if (df_is_exif_signature(exif))
		{
			exif = dd_view_u8_make(exif.p + sizeof DF_EXIF_SIGNATURE, exif.len - sizeof DF_EXIF_SIGNATURE);
		}
		const lf_exif_summary summary = lf_summarize_exif(exif);
		df_expect_orientation_eq(t, source.orientation,
		                         summary.has_orientation ? summary.orientation : DD_ORIENTATION_NONE, "EXIF agrees",
		                         __FILE__, __LINE__);
		df_file_scan_result_free(&saved);

		const df_image* picture = df_ff_shown_picture(&ff, save_path);
		df_expect_bool_eq(t, shown->pixels.width > shown->pixels.height, picture->pixels.width > picture->pixels.height,
		                  "shows as the photo does", __FILE__, __LINE__);
		if (sides[i] == 0)
		{
			const double mean = df_mean_channel_difference(shown, picture);
			df_expect_bool_eq(t, true, mean < 4.0, "shows the photo's picture", __FILE__, __LINE__);
		}
		df_image_release(picture);
	}

	df_image_release(shown);
	df_file_scan_result_free(&source);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_honor_avif_save_settings(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
		df_file_update_result saved_png;
		uint8_t ll_buf[DF_PATH_CAP];
		df_file_update_result r1;
		df_file_update_result r2;
		df_file_update_result r3;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string load_path = df_test_temps_next_path(df_cs(".png"),
	                                                    dd_slice_of(storage->png_buf, sizeof storage->png_buf));

	df_image_edits e512;
	df_image_edits_init(&e512);
	e512.scale = (ld_size){512, 512};
	store_file_update(&storage->saved_png, &ff, src_path, load_path, NULL, &e512, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->saved_png.op), storage->saved_png.op.error_message,
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->saved_png);

	df_file_load_result source = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&source), "source loaded", __FILE__, __LINE__);

	uint8_t low_buf[DF_PATH_CAP];
	uint8_t high_buf[DF_PATH_CAP];
	const dd_string lossless_path = df_test_temps_next_path(df_cs(".avif"),
	                                                        dd_slice_of(storage->ll_buf, sizeof storage->ll_buf));
	const dd_string low_path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(low_buf, sizeof low_buf));
	const dd_string high_path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(high_buf, sizeof high_buf));

	df_file_encode_params p1 = df_file_encode_params_default();
	p1.avif_lossless = true;
	p1.avif_quality = 75;
	store_file_update(&storage->r1, &ff, load_path, lossless_path, NULL, NULL, &p1, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r1);

	df_file_encode_params p2 = df_file_encode_params_default();
	p2.avif_lossless = false;
	p2.avif_quality = 10;
	store_file_update(&storage->r2, &ff, load_path, low_path, NULL, NULL, &p2, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r2);

	df_file_encode_params p3 = df_file_encode_params_default();
	p3.avif_lossless = false;
	p3.avif_quality = 95;
	store_file_update(&storage->r3, &ff, load_path, high_path, NULL, NULL, &p3, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_file_update_result_free(&storage->r3);

	const uint64_t low_size = file_size_of(low_path);
	const uint64_t high_size = file_size_of(high_path);
	const uint64_t lossless_size = file_size_of(lossless_path);
	df_expect_bool_eq(t, true, low_size > 0 && high_size > low_size, "a higher quality keeps more", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, lossless_size > high_size, "lossless keeps the most", __FILE__, __LINE__);

	const df_image* expected = df_file_load_result_to_surface(&source, (ld_size){0, 0}, false, NULL, 0,
	                                                          DF_DECODE_INTENT_DISPLAY);
	df_file_load_result ll_loaded = df_files_load(&ff, lossless_path, false, DF_DECODE_INTENT_DISPLAY);
	const df_image* lossless = df_file_load_result_to_surface(&ll_loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                          DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, expected != NULL && lossless != NULL, "both decoded", __FILE__, __LINE__);
	if (expected != NULL && lossless != NULL)
	{
		df_expect_i32_eq(t, expected->pixels.width, lossless->pixels.width, "lossless width", __FILE__, __LINE__);
		df_expect_i32_eq(t, expected->pixels.height, lossless->pixels.height, "lossless height", __FILE__, __LINE__);
		df_expect_f64_eq(t, 0.0, df_mean_channel_difference(expected, lossless),
		                 "lossless pixels match the source's decode", __FILE__, __LINE__);
	}

	df_image_release(lossless);
	df_file_load_result_free(&ll_loaded);
	df_image_release(expected);
	df_file_load_result_free(&source);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool avif_coded_as_rgb(df_files* ff, dd_string path)
{
	df_file_scan_result sr = df_ff_scan_file(ff, path, df_string_empty());
	const bool rgb = sr.picture.chroma == LF_CHROMA_FORMAT_RGB;
	df_file_scan_result_free(&sr);
	return rgb;
}

static void should_keep_an_avif_compressed_as_it_was(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
		df_file_update_result made_source;
		df_file_update_result r1;
		df_file_update_result resized;
		df_file_update_result r2;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string source = df_test_temps_next_path(df_cs(".png"),
	                                                 dd_slice_of(storage->png_buf, sizeof storage->png_buf));

	df_image_edits e256;
	df_image_edits_init(&e256);
	e256.scale = (ld_size){256, 256};
	store_file_update(&storage->made_source, &ff, src_path, source, NULL, &e256, NULL, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->made_source.op),
	                  storage->made_source.op.error_message, __FILE__, __LINE__);
	df_file_update_result_free(&storage->made_source);

	const df_file_encode_params defaults = df_file_encode_params_default();
	df_expect_bool_eq(t, false, defaults.avif_lossless, "the defaults are lossy", __FILE__, __LINE__);

	df_file_encode_params exact = defaults;
	exact.avif_lossless = true;
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(path_buf, sizeof path_buf));
	store_file_update(&storage->r1, &ff, source, path, NULL, NULL, &exact, false, df_string_empty(), df_string_empty(),
	                  NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r1.op), "a lossless AVIF made", __FILE__, __LINE__);
	df_file_update_result_free(&storage->r1);
	df_expect_bool_eq(t, true, avif_coded_as_rgb(&ff, path), "a lossless AVIF is coded as RGB", __FILE__, __LINE__);

	df_image_edits e128;
	df_image_edits_init(&e128);
	e128.scale = (ld_size){128, 128};
	store_file_update_in_place(&storage->resized, &ff, path, NULL, &e128, &defaults, false, df_string_empty(), NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->resized.op), storage->resized.op.error_message,
	                  __FILE__, __LINE__);
	df_file_update_result_free(&storage->resized);
	df_expect_bool_eq(t, true, avif_coded_as_rgb(&ff, path), "stays lossless", __FILE__, __LINE__);

	df_file_encode_params convert = defaults;
	convert.reencode = true;
	uint8_t conv_buf[DF_PATH_CAP];
	const dd_string converted = df_test_temps_next_path(df_cs(".avif"), dd_slice_of(conv_buf, sizeof conv_buf));
	store_file_update(&storage->r2, &ff, path, converted, NULL, NULL, &convert, false, df_string_empty(),
	                  df_string_empty(), NULL, NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r2.op), "converted", __FILE__, __LINE__);
	df_file_update_result_free(&storage->r2);
	df_expect_bool_eq(t, false, avif_coded_as_rgb(&ff, converted), "a conversion is written as the settings ask",
	                  __FILE__, __LINE__);

	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_not_rewrite_unchanged_file(dd_test* t)
{
	struct
	{
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	copy_test_file(src_path, path);
	const int64_t modified_before = file_modified_of(path);

	df_files ff;
	(void)df_files_init(&ff);
	store_file_update_in_place(&storage->result, &ff, path, NULL, NULL, NULL, false, df_string_empty(), NULL);

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), "unchanged save succeeds", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, modified_before, file_modified_of(path), "unchanged save preserves modified time", __FILE__,
	                  __LINE__);

	df_file_update_result_free(&storage->result);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* The three readers of what a write produced are all served from one scan taken behind the write.
   This is the display's share of it: the bytes come back as an image, so nothing reads the file
   again to draw what was just saved. */
static void should_return_written_image(dd_test* t)
{
	struct
	{
		df_metadata_edits edits;
		df_file_update_result result;
		df_metadata_edits more_edits;
		df_file_update_result image_only_result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	copy_test_file(src_path, path);

	df_files ff;
	(void)df_files_init(&ff);
	df_file_load_result before = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	const ld_size before_dims = df_file_load_result_dimensions(&before);

	df_rescan_spec rescan = {0};
	rescan.wanted = true;
	rescan.load_thumbnail = true;
	rescan.want_image = true;
	rescan.file_type = df_files_file_type_from_name(path);

	df_metadata_edits_init(&storage->edits);
	storage->edits.has_rating = true;
	storage->edits.rating = 3;
	store_file_update_in_place(&storage->result, &ff, path, &storage->edits, NULL, NULL, false, df_string_empty(),
	                           &rescan);
	df_metadata_edits_free(&storage->edits);

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->result.op.error_message,
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->result.scanned, "write scanned what it wrote", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->result.loaded.success, "write returned the image it wrote", __FILE__, __LINE__);
	const ld_size res_dims = df_file_load_result_dimensions(&storage->result.loaded);
	df_expect_i32_eq(t, before_dims.width, res_dims.width, "written image width", __FILE__, __LINE__);
	df_expect_i32_eq(t, before_dims.height, res_dims.height, "written image height", __FILE__, __LINE__);
	df_file_update_result_free(&storage->result);

	df_rescan_spec image_only = {0};
	image_only.wanted = true;
	image_only.load_thumbnail = false;
	image_only.want_image = true;
	image_only.file_type = df_files_file_type_from_name(path);

	df_metadata_edits_init(&storage->more_edits);
	storage->more_edits.has_rating = true;
	storage->more_edits.rating = 4;
	store_file_update_in_place(&storage->image_only_result, &ff, path, &storage->more_edits, NULL, NULL, false,
	                           df_string_empty(), &image_only);
	df_metadata_edits_free(&storage->more_edits);

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->image_only_result.op),
	                  storage->image_only_result.op.error_message, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->image_only_result.loaded.success, "want_image alone returns the written image",
	                  __FILE__, __LINE__);
	const ld_size io_dims = df_file_load_result_dimensions(&storage->image_only_result.loaded);
	df_expect_i32_eq(t, before_dims.width, io_dims.width, "image-only written width", __FILE__, __LINE__);
	df_expect_i32_eq(t, before_dims.height, io_dims.height, "image-only written height", __FILE__, __LINE__);
	df_file_update_result_free(&storage->image_only_result);

	df_file_load_result_free(&before);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* The AV display's share. A container can be gigabytes, so it takes the handle rather than the
   bytes; reading it back is what proves the handle refers to the swapped-in file and not the stage. */
static void should_hand_over_written_handle(dd_test* t)
{
	struct
	{
		df_metadata_edits edits;
		df_file_update_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_in(df_cs("Colorblind.mp3"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".mp3"), dd_slice_of(path_buf, sizeof path_buf));
	copy_test_file(src_path, path);

	df_files ff;
	(void)df_files_init(&ff);

	df_rescan_spec rescan = {0};
	rescan.want_handle = true;

	df_metadata_edits_init(&storage->edits);
	storage->edits.has_rating = true;
	storage->edits.rating = 3;
	store_file_update_in_place(&storage->result, &ff, path, &storage->edits, NULL, NULL, false, df_string_empty(),
	                           &rescan);
	df_metadata_edits_free(&storage->edits);

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->result.op.error_message,
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->result.staged, "edit staged and swapped", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->result.display_handle.native != 0, "write handed over its open handle",
	                  __FILE__, __LINE__);

	df_array expected;
	df_array_init(&expected, 1);
	(void)df_test_read_file(path, &expected);

	if (storage->result.display_handle.native != 0 && expected.count > 0)
	{
		df_array actual;
		df_array_init(&actual, 1);
		if (df_array_reserve(&actual, expected.count) == DD_OK)
		{
			size_t got = 0;
			(void)sys_file_read_at(&storage->result.display_handle, 0, dd_slice_of(actual.p, expected.count), &got,
			                       NULL);
			actual.count = got;
			DD_EXPECT_BYTES(t, df_array_bytes(&expected), df_array_bytes(&actual));
		}
		df_array_free(&actual);
	}

	df_array_free(&expected);
	df_file_update_result_free(&storage->result);
	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* ---- File handle lifetime ------------------------------------------------------------------------------------ */

static void should_keep_file_handles_detached_until_last_operation(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const uint32_t initial_detach_count = df_file_handles_detached_read();

	df_detach_file_handles first = {0};
	df_detach_file_handles second = {0};
	df_detach_file_handles_begin(&first, &fx->state);
	df_detach_file_handles_begin(&second, &fx->state);
	df_expect_u32_eq(t, initial_detach_count + 2u, df_file_handles_detached_read(), "both operations detached",
	                 __FILE__, __LINE__);

	df_detach_file_handles_end(&first);
	df_expect_u32_eq(t, initial_detach_count + 1u, df_file_handles_detached_read(), "later operation remains detached",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, (uint64_t)df_async_waiting(DF_QUEUE_SCAN_MODIFIED_ITEMS), "no intermediate rescan", __FILE__,
	                 __LINE__);

	df_detach_file_handles_end(&second);
	df_expect_u32_eq(t, initial_detach_count, df_file_handles_detached_read(), "final operation restores handles",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, 1, (uint64_t)df_async_waiting(DF_QUEUE_SCAN_MODIFIED_ITEMS), "one final rescan", __FILE__,
	                 __LINE__);

	df_async_drain(1000);
	df_test_fixture_destroy(fx);
}

/* ---- Decoder robustness -------------------------------------------------------------------------------------- */

static df_file_scan_result scan_recorded_jpeg(df_files* ff, dd_view_u8 prefix, uint64_t reported_size,
                                              bool load_thumbnail, recording_file_ctx* recorded)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	recorded->prefix = prefix;
	recorded->size = reported_size;
	recorded->max_read = 0;
	recorded->read_calls = 0;
	const dd_file_reader reader = {recording_file_size, recording_file_read_at, recorded};
	return df_files_scan_reader(ff, &reader, path, load_thumbnail, df_files_file_type_from_name(path),
	                            df_string_empty(), (ld_size){64, 64}, LF_SCAN_INTENT_INDEX, false);
}

static void should_apply_encoded_ceiling_to_bitmap_thumbnail_scans(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	df_array source;
	df_array_init(&source, 1);
	(void)df_test_read_file(src_path, &source);
	df_expect_bool_eq(t, true, source.count > sizeof(df_pack128), "jpeg fixture loaded", __FILE__, __LINE__);

	df_files ff;
	(void)df_files_init(&ff);

	recording_file_ctx below = {0};
	df_file_scan_result below_scan = scan_recorded_jpeg(&ff, df_array_bytes(&source), (uint64_t)source.count, true,
	                                                    &below);
	df_expect_bool_eq(t, true, below_scan.success, "below-ceiling thumbnail scan reads metadata", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(below_scan.thumbnail_image),
	                  "below-ceiling thumbnail is available", __FILE__, __LINE__);
	df_expect_u64_eq(t, (uint64_t)source.count, below.max_read, "below-ceiling read is the whole file", __FILE__,
	                 __LINE__);
	df_file_scan_result_free(&below_scan);

	recording_file_ctx at_ceiling = {0};
	df_file_scan_result at_scan = scan_recorded_jpeg(&ff, df_array_bytes(&source), TEST_MAX_BLOB_SIZE, true,
	                                                 &at_ceiling);
	df_expect_bool_eq(t, true, at_scan.success, "at-ceiling thumbnail scan reads metadata", __FILE__, __LINE__);
	df_expect_u64_eq(t, TEST_MAX_BLOB_SIZE, at_ceiling.max_read, "at-ceiling thumbnail read is still admitted",
	                 __FILE__, __LINE__);
	df_file_scan_result_free(&at_scan);

	recording_file_ctx above_thumbnail = {0};
	df_file_scan_result above_scan = scan_recorded_jpeg(&ff, df_array_bytes(&source), TEST_MAX_BLOB_SIZE + 1u, true,
	                                                    &above_thumbnail);
	df_expect_bool_eq(t, true, above_scan.success, "above-ceiling thumbnail scan keeps header metadata", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(above_scan.thumbnail_image),
	                  "above-ceiling scan does not publish a partial thumbnail", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, above_thumbnail.max_read < TEST_MAX_BLOB_SIZE,
	                  "above-ceiling scan never reads or allocates the whole file", __FILE__, __LINE__);
	df_file_scan_result_free(&above_scan);

	recording_file_ctx above_metadata = {0};
	df_file_scan_result metadata_scan = scan_recorded_jpeg(&ff, df_array_bytes(&source), TEST_MAX_BLOB_SIZE + 1u, false,
	                                                       &above_metadata);
	df_expect_bool_eq(t, true, metadata_scan.success, "above-ceiling metadata-only scan still succeeds", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(metadata_scan.thumbnail_image),
	                  "metadata-only scan has no thumbnail", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, above_metadata.max_read < TEST_MAX_BLOB_SIZE, "metadata-only scan remains bounded",
	                  __FILE__, __LINE__);
	df_file_scan_result_free(&metadata_scan);

	df_files_free(&ff);
	df_array_free(&source);
}

static void should_reset_sliding_reader_when_reopened(dd_test* t)
{
	uint8_t a_buf[DF_PATH_CAP];
	uint8_t b_buf[DF_PATH_CAP];
	const dd_string a = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(a_buf, sizeof a_buf));
	const dd_string b = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(b_buf, sizeof b_buf));
	const uint8_t bytes_a[8] = {0, 1, 2, 3, 4, 5, 6, 7};
	const uint8_t bytes_b[10] = {20, 21, 22, 23, 24, 25, 26, 27, 28, 29};
	df_test_write_file(a, dd_view_u8_make(bytes_a, sizeof bytes_a));
	df_test_write_file(b, dd_view_u8_make(bytes_b, sizeof bytes_b));

	df_file_read_stream stream;
	df_file_read_stream_init(&stream);
	uint8_t buf[16];

	df_expect_bool_eq(t, true, df_file_read_stream_open(&stream, a), "open first file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_read_stream_read(&stream, 2, buf, 4), "first file read populates the window",
	                  __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes_a + 2, 4), dd_view_u8_make(buf, 4));

	df_expect_bool_eq(t, true, df_file_read_stream_open(&stream, b), "reopen without close", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_read_stream_read(&stream, 2, buf, 4), "reopen discards cached bytes", __FILE__,
	                  __LINE__);
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes_b + 2, 4), dd_view_u8_make(buf, 4));
	df_expect_bool_eq(t, true, df_file_read_stream_read(&stream, 6, buf, 4),
	                  "boundary-crossing read comes from reopened file", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes_b + 6, 4), dd_view_u8_make(buf, 4));

	df_file_read_stream_close(&stream);
	df_expect_bool_eq(t, true, df_file_read_stream_open(&stream, a), "reopen after close", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_read_stream_read(&stream, 1, buf, 5), "close clears cached range and storage",
	                  __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes_a + 1, 5), dd_view_u8_make(buf, 5));

	df_expect_bool_eq(t, false, df_file_read_stream_open(&stream, df_string_empty()), "failed open is reported",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_read_stream_open(&stream, b), "open after failed open", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_read_stream_read(&stream, 0, buf, 3), "failed open left no stale cached state",
	                  __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes_b, 3), dd_view_u8_make(buf, 3));
	df_file_read_stream_close(&stream);
}

static void should_not_crash(dd_test* t, const char* name)
{
	if (df_debug_build())
	{
		dd_test_skip(t, "release-only robustness sweep");
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_in(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
	df_array blob;
	df_array_init(&blob, 1);
	(void)df_test_read_file(path, &blob);
	const dd_string ext = sys_path_extension(df_cs(name));

	df_expect_bool_eq(t, true, blob.count > 16u, "fixture is readable", __FILE__, __LINE__);
	if (blob.count <= 16u)
	{
		df_array_free(&blob);
		return;
	}

	df_array original;
	df_array_init(&original, 1);
	(void)df_array_copy(&original, &blob);

	df_files ff;
	(void)df_files_init(&ff);

	uint32_t corrupted = 0;
	for (size_t i = 0; i < blob.count; ++i)
	{
		const uint8_t v = blob.p[i];
		blob.p[i] = 0xff;

		df_item_metadata md = {0};
		dd_view_file stream_vf = {df_array_bytes(&blob)};
		const dd_file_reader stream = dd_view_file_reader(&stream_vf);
		df_file_scan_result info = df_scan_photo(&stream, LF_SCAN_INTENT_INDEX, false, NULL);

		const lf_exif_metadata* exif = exif_of(df_file_scan_result_exif_bytes(&info));
		const lf_iptc_fields* iptc = iptc_of(df_file_scan_result_iptc_bytes(&info));
		if (exif != NULL)
		{
			const lf_properties_result* ep = exif_properties_of(exif);
			if (ep != NULL)
			{
				df_apply_properties(&md, &ep->block, &ep->values);
				dd_block_free(&ep->block, df_alloc());
			}
			dd_block_free(&exif->block, df_alloc());
		}
		if (iptc != NULL)
		{
			const lf_properties_result* ip = iptc_properties_of(iptc);
			if (ip != NULL)
			{
				df_apply_properties(&md, &ip->block, &ip->values);
				dd_block_free(&ip->block, df_alloc());
			}
			dd_block_free(&iptc->block, df_alloc());
		}

		df_file_scan_result_free(&info);
		blob.p[i] = v;
		corrupted += 1;
	}

	const int32_t truncation_steps = 32;
	int32_t truncated = 0;
	for (int32_t i = 0; i < truncation_steps; ++i)
	{
		uint8_t save_buf[DF_PATH_CAP];
		const dd_string save_path = df_test_temps_next_path(ext, dd_slice_of(save_buf, sizeof save_buf));
		const size_t byte_count = (size_t)(((uint64_t)blob.count * (uint64_t)i) / (uint64_t)truncation_steps);
		df_expect_bool_eq(t, true, df_test_write_file(save_path, dd_view_u8_make(blob.p, byte_count)),
		                  "truncation fixture written", __FILE__, __LINE__);
		df_file_scan_result sr = df_ff_scan_and_load_thumb(&ff, save_path, df_string_empty());
		df_file_scan_result_free(&sr);
		truncated += 1;
	}

	df_expect_u32_eq(t, (uint32_t)blob.count, corrupted, "every byte was corrupted and scanned", __FILE__, __LINE__);
	df_expect_i32_eq(t, truncation_steps, truncated, "every truncation was scanned", __FILE__, __LINE__);
	DD_EXPECT_BYTES(t, df_array_bytes(&original), df_array_bytes(&blob));

	df_files_free(&ff);
	df_array_free(&original);
	df_array_free(&blob);
}

static void should_not_crash_on_jpeg(dd_test* t)
{
	should_not_crash(t, "Small.jpg");
}

static void should_not_crash_on_gif(dd_test* t)
{
	should_not_crash(t, "tuesday.gif");
}

static void should_not_crash_on_tiff(dd_test* t)
{
	should_not_crash(t, "Small.tif");
}

static void should_not_crash_on_png(dd_test* t)
{
	should_not_crash(t, "Cube.png");
}

static void should_not_crash_on_webp(dd_test* t)
{
	should_not_crash(t, "lake.webp");
}

/* ---- Scan parity sweep --------------------------------------------------------------------------------------- */

static bool scan_parity_is_libfiles_format(lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_JPEG:
	case LF_IMAGE_FORMAT_PNG:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_GIF:
	case LF_IMAGE_FORMAT_PSD:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_TIFF:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL: return true;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG:
	default: return false;
	}
}

static void scan_parity_describe(const df_file_scan_result* r, dd_arena* arena, df_array* out)
{
	(void)arena;
	char line[2048];
	int n = snprintf(line, sizeof line, "format %d success %d size %ux%u pixels '%.*s' orientation %d\n",
	                 (int)r->format, r->success ? 1 : 0, r->width, r->height, (int)r->pixel_format.len,
	                 (const char*)r->pixel_format.p, (int)r->orientation);
	if (n > 0)
	{
		(void)append_bytes(out, (const uint8_t*)line, (size_t)n);
	}

	const struct
	{
		const char* name;
		dd_view_u8 bytes;
	} blocks[5] = {
		{"xmp", df_file_scan_result_xmp_bytes(r)},
		{"exif", df_file_scan_result_exif_bytes(r)},
		{"iptc", df_file_scan_result_iptc_bytes(r)},
		{"icc", df_file_scan_result_icc_bytes(r)},
		{"photoshop", df_file_scan_result_photoshop_bytes(r)},
	};
	for (size_t i = 0; i < 5; ++i)
	{
		n = snprintf(line, sizeof line, "%s %zu bytes %08x\n", blocks[i].name, blocks[i].bytes.len,
		             df_crc32c(blocks[i].bytes));
		if (n > 0)
		{
			(void)append_bytes(out, (const uint8_t*)line, (size_t)n);
		}
	}

	n = snprintf(line, sizeof line, "gps %d %.9f %.9f\n", df_gps_is_valid(r->gps) ? 1 : 0, r->gps.latitude,
	             r->gps.longitude);
	if (n > 0)
	{
		(void)append_bytes(out, (const uint8_t*)line, (size_t)n);
	}

	if (r->thumbnail_image != NULL)
	{
		const dd_view_u8 data = df_encoded_image_data(r->thumbnail_image);
		n = snprintf(line, sizeof line, "thumbnail image %zu bytes %08x %dx%d orientation %d\n", data.len,
		             df_crc32c(data), r->thumbnail_image->dimensions.width, r->thumbnail_image->dimensions.height,
		             (int)r->thumbnail_image->orientation);
		if (n > 0)
		{
			(void)append_bytes(out, (const uint8_t*)line, (size_t)n);
		}
	}
	if (r->thumbnail_surface != NULL)
	{
		n = snprintf(line, sizeof line, "thumbnail surface %dx%d orientation %d\n", r->thumbnail_surface->pixels.width,
		             r->thumbnail_surface->pixels.height, (int)r->thumbnail_surface->orientation);
		if (n > 0)
		{
			(void)append_bytes(out, (const uint8_t*)line, (size_t)n);
		}
	}
}

static void scan_parity_add_folder(dd_string folder, df_array* files)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	uint8_t pack_buf[8192];
	dd_pack pack = {dd_slice_of(pack_buf, sizeof pack_buf), df_alloc(), 0, 0, false};
	const dd_block* listing = NULL;
	if (sys_listing_list(folder, false, &scratch, &pack, &listing, NULL) == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string name = sys_listing_name(listing, &entries[i]);
			uint8_t child_buf[DF_PATH_CAP];
			const dd_string child = path_join(folder, name, dd_slice_of(child_buf, sizeof child_buf));
			if ((entries[i].flags & SYS_STATE_DIRECTORY) != 0)
			{
				scan_parity_add_folder(child, files);
			}
			else if (entries[i].size <= TEST_MAX_BLOB_SIZE)
			{
				dd_string* slot = (dd_string*)df_array_push(files);
				if (slot != NULL)
				{
					*slot = df_intern(child);
				}
			}
		}
		if (pack.allocated)
		{
			dd_block_free(listing, df_alloc());
		}
	}
	dd_arena_free(&scratch);
}

static size_t scan_parity_corruption_position(uint64_t k, size_t size)
{
	const uint64_t head = (uint64_t)size < 65536u ? (uint64_t)size : 65536u;
	if (k < 16)
	{
		return 16u + (size_t)(k * 7u % (head - 16u));
	}
	if (k < 40)
	{
		return 16u + (size_t)(k * UINT64_C(2654435761) % (head - 16u));
	}
	return 16u + (size_t)(k * UINT64_C(2654435761) % ((uint64_t)size - 16u));
}

static void scan_parity_compare(dd_test* t, const dd_file_reader* resident, const dd_file_reader* streamed,
                                lf_scan_intent intent, bool thumbnail, int32_t* comparisons, int32_t* differences)
{
	(void)t;
	df_file_scan_result r1 = df_scan_photo(resident, intent, thumbnail, NULL);
	df_file_scan_result r2 = df_scan_photo(streamed, intent, thumbnail, NULL);
	df_array d1;
	df_array d2;
	df_array_init(&d1, 1);
	df_array_init(&d2, 1);
	scan_parity_describe(&r1, NULL, &d1);
	scan_parity_describe(&r2, NULL, &d2);
	*comparisons += 1;
	if (!dd_view_u8_eq(df_array_bytes(&d1), df_array_bytes(&d2)))
	{
		*differences += 1;
	}
	df_array_free(&d2);
	df_array_free(&d1);
	df_file_scan_result_free(&r2);
	df_file_scan_result_free(&r1);
}

static void scan_parity_compare_bytes(dd_test* t, dd_view_u8 data, bool thumbnails, int32_t* comparisons,
                                      int32_t* differences)
{
	if (data.len < sizeof(df_pack128) || !scan_parity_is_libfiles_format(lf_detect_image_format(data)))
	{
		return;
	}
	const lf_scan_intent intents[2] = {LF_SCAN_INTENT_INDEX, LF_SCAN_INTENT_INSPECT};
	for (size_t ii = 0; ii < 2; ++ii)
	{
		for (int tb = 0; tb < 2; ++tb)
		{
			const bool thumbnail = tb != 0;
			if (thumbnail && !thumbnails)
			{
				continue;
			}
			dd_view_file resident_vf = {data};
			const dd_file_reader resident = dd_view_file_reader(&resident_vf);
			streamed_memory_ctx sctx = {data, 0, 0};
			const dd_file_reader streamed = {streamed_memory_size, streamed_memory_read_at, &sctx};
			scan_parity_compare(t, &resident, &streamed, intents[ii], thumbnail, comparisons, differences);
		}
	}
}

static void should_scan_stills_alike_from_memory_and_streams(dd_test* t)
{
	df_array corpus;
	df_array_init(&corpus, sizeof(dd_string));
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t formats_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf)), &corpus);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(formats_buf, sizeof formats_buf)), &corpus);

	int32_t files_scanned = 0;
	int32_t comparisons = 0;
	int32_t differences = 0;

	for (size_t i = 0; i < corpus.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&corpus, i);
		df_array bytes;
		df_array_init(&bytes, 1);
		if (df_test_read_file(path, &bytes) != DD_OK || bytes.count < sizeof(df_pack128) ||
		    !scan_parity_is_libfiles_format(lf_detect_image_format(df_array_bytes(&bytes))))
		{
			df_array_free(&bytes);
			continue;
		}

		files_scanned += 1;
		scan_parity_compare_bytes(t, df_array_bytes(&bytes), true, &comparisons, &differences);

		const lf_scan_intent intents[2] = {LF_SCAN_INTENT_INDEX, LF_SCAN_INTENT_INSPECT};
		const sys_open_mode rmode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
		for (size_t ii = 0; ii < 2; ++ii)
		{
			dd_view_file resident_vf = {df_array_bytes(&bytes)};
			const dd_file_reader resident = dd_view_file_reader(&resident_vf);
			sys_file disk = {0};
			if (sys_file_open(path, rmode, &disk, NULL) == DD_OK)
			{
				const dd_file_reader disk_reader = sys_file_reader(&disk);
				scan_parity_compare(t, &resident, &disk_reader, intents[ii], true, &comparisons, &differences);
				sys_file_close(&disk);
			}
		}

		const size_t cuts[33] = {16,
		                         20,
		                         24,
		                         32,
		                         48,
		                         64,
		                         100,
		                         128,
		                         200,
		                         256,
		                         300,
		                         512,
		                         700,
		                         1000,
		                         1024,
		                         1500,
		                         2048,
		                         3000,
		                         4096,
		                         6000,
		                         8192,
		                         12000,
		                         16384,
		                         32768,
		                         65536,
		                         100000,
		                         131072,
		                         262144,
		                         bytes.count / 2u,
		                         bytes.count - 13u,
		                         bytes.count - 12u,
		                         bytes.count - 4u,
		                         bytes.count - 1u};
		for (size_t ci = 0; ci < 33; ++ci)
		{
			if (cuts[ci] >= 16u && cuts[ci] < bytes.count)
			{
				scan_parity_compare_bytes(t, dd_view_u8_make(bytes.p, cuts[ci]), false, &comparisons, &differences);
			}
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, bytes.count);
			const uint8_t orig = bytes.p[at];
			bytes.p[at] = (uint8_t)((k % 2u) != 0 ? (orig ^ 0xFFu) : ((k % 3u) != 0 ? 0x00u : 0xFFu));
			if (bytes.p[at] != orig)
			{
				scan_parity_compare_bytes(t, df_array_bytes(&bytes), false, &comparisons, &differences);
			}
			bytes.p[at] = orig;
		}

		df_array_free(&bytes);
	}

	df_array_free(&corpus);

	df_expect_bool_eq(t, true, files_scanned > 30, "the fixtures hold stills to compare", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, differences, "a scan through a stream reads as one from memory", __FILE__, __LINE__);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case df_test_files_cases[] = {
	{"Should write UTF8 ZIP entries", should_write_utf8_zip_entries},
	{"Should keep archive entries after warnings", should_keep_archive_entries_after_warnings},
	{"Should convert archive Unix timestamps", should_convert_archive_unix_timestamps},
	{"Should scan stills alike from memory and streams", should_scan_stills_alike_from_memory_and_streams},
	{"Should decode lossless 8 bit grayscale JPEG", should_decode_lossless_8_bit_grayscale_jpeg},
	{"Should decode lossless 9 bit grayscale JPEG", should_decode_lossless_9_bit_grayscale_jpeg},
	{"Should decode lossless 10 bit grayscale JPEG", should_decode_lossless_10_bit_grayscale_jpeg},
	{"Should decode lossless 11 bit grayscale JPEG", should_decode_lossless_11_bit_grayscale_jpeg},
	{"Should decode lossless 12 bit grayscale JPEG", should_decode_lossless_12_bit_grayscale_jpeg},
	{"Should decode lossless 13 bit grayscale JPEG", should_decode_lossless_13_bit_grayscale_jpeg},
	{"Should decode lossless 16 bit grayscale JPEG", should_decode_lossless_16_bit_grayscale_jpeg},
	{"Should decode associated alpha JXL", should_decode_associated_alpha_jxl},
	{"Should decode associated alpha HEIF", should_decode_associated_alpha_heif},
	{"Should rotate lossless EXIF dimensions", should_rotate_lossless_exif_dimensions},
	{"Should check overwrite", should_check_overwrite},
	{"Should report zip create failure", should_report_zip_create_failure},
	{"Should add a multi chunk file to a zip", should_add_a_multi_chunk_file_to_a_zip},
	{"Should round trip zip entry names", should_round_trip_zip_entry_names},
	{"Should round trip zip entry dates", should_round_trip_zip_entry_dates},
	{"Should create original before replace", should_create_original_before_replace},
	{"Should report move or copy collision paths", should_report_move_or_copy_collision_paths},
	{"Should fail replace when flush fails", should_fail_replace_when_flush_fails},
	{"Should cleanup failed update temps", should_cleanup_failed_update_temps},
	{"Should write a read-only source to another path", should_write_a_read_only_source_to_another_path},
	{"Should not rewrite unchanged file", should_not_rewrite_unchanged_file},
	{"Should return written image", should_return_written_image},
	{"Should hand over written handle", should_hand_over_written_handle},
	{"Should save .png", should_save_png},
	{"Should save .jpg", should_save_jpg},
	{"Should save .webp", should_save_webp},
	{"Should save .jxl", should_save_jxl},
	{"Should save .avif", should_save_avif},
	{"Should save a turned photo as a turned JPEG XL", should_save_a_turned_photo_as_a_turned_jxl},
	{"Should save a turned photo as a turned AVIF", should_save_a_turned_photo_as_a_turned_avif},
	{"Should convert a turned HEIF upright", should_convert_a_turned_heif_upright},
	{"Should turn a HEIF and a JPEG XL where they keep a turn", should_turn_a_heif_and_a_jxl_where_they_keep_a_turn},
	{"Should copy an unchanged JPEG XL as it is", should_copy_an_unchanged_jxl_as_it_is},
	{"Should honor JPEG XL save settings", should_honor_jxl_save_settings},
	{"Should keep a JPEG XL compressed as it was", should_keep_a_jxl_compressed_as_it_was},
	{"Should honor AVIF save settings", should_honor_avif_save_settings},
	{"Should keep an AVIF compressed as it was", should_keep_an_avif_compressed_as_it_was},
	{"Should answer a PSD cut short as unreadable", should_answer_a_psd_cut_short_as_unreadable},
	{"Should decode gradient.bmp", should_decode_gradient_bmp},
	{"Should decode gradient.tga", should_decode_gradient_tga},
	{"Should decode gradient.sgi", should_decode_gradient_sgi},
	{"Should decode gradient.pcx", should_decode_gradient_pcx},
	{"Should decode gradient.ppm", should_decode_gradient_ppm},
	{"Should decode gradient.pgm", should_decode_gradient_pgm},
	{"Should settle a transport stream extension by header", should_settle_transport_stream_extension_by_header},
	{"Should detect tiff by version", should_detect_tiff_by_version},
	{"Should register every still format", should_register_every_still_format},
	{"Should scan d64", should_scan_d64},
	{"Should scan archive", should_scan_archive},
	{"Should scan and load bitmap psd", should_scan_and_load_bitmap_psd},
	{"Should convert psd lab samples to lab coordinates", should_convert_psd_lab_samples_to_lab_coordinates},
	{"Should bound psd resource allocations", should_bound_psd_resource_allocations},
	{"Should read small psd metadata after large unused resource",
     should_read_small_psd_metadata_after_large_unused_resource},
	{"Should load valid psd indexed palette", should_load_valid_psd_indexed_palette},
	{"Should keep dimensions from truncated gif", should_keep_dimensions_from_truncated_gif},
	{"Should reject absurd tiff dimensions", should_reject_absurd_tiff_dimensions},
	{"Should extract embedded thumbnails only on demand", should_extract_embedded_thumbnails_only_on_demand},
	{"Should release a thumbnail replaced by EXIF", should_release_a_thumbnail_replaced_by_exif},
	{"Should thumbnail a heif from its thumbnail item alone", should_thumbnail_a_heif_from_its_thumbnail_item_alone},
	{"Should decode heic hevc with ffmpeg", should_decode_heic_hevc_with_ffmpeg},
	{"Should read jpeg orientation", should_read_jpeg_orientation},
	{"Should read one EXIF orientation everywhere", should_read_one_exif_orientation_everywhere},
	{"Should parse jpeg photoshop iptc resources", should_parse_jpeg_photoshop_iptc_resources},
	{"Should keep app13 from overriding jpeg app1 and app2 metadata",
     should_keep_app13_from_overriding_jpeg_app1_and_app2_metadata},
	{"Should preserve non iptc jpeg photoshop resources", should_preserve_non_iptc_jpeg_photoshop_resources},
	{"Should roundtrip split jpeg photoshop resources", should_roundtrip_split_jpeg_photoshop_resources},
	{"Should join straddled jpeg photoshop resources", should_join_straddled_jpeg_photoshop_resources},
	{"Should cap joined jpeg photoshop resources", should_cap_joined_jpeg_photoshop_resources},
	{"Should prefer primary orientation over the thumbnail ifd",
     should_prefer_primary_orientation_over_the_thumbnail_ifd},
	{"Should use thumbnail orientation only when primary is absent",
     should_use_thumbnail_orientation_only_when_primary_is_absent},
	{"Should prefer primary tiff orientation over the thumbnail ifd",
     should_prefer_primary_tiff_orientation_over_the_thumbnail_ifd},
	{"Should reuse source jpeg tables", should_reuse_source_jpeg_tables},
	{"Should convert a JPEG at the quality asked", should_convert_a_jpeg_at_the_quality_asked},
	{"Should save over a source JPEG libjpeg fails on", should_save_over_a_source_jpeg_libjpeg_fails_on},
	{"Should refuse imperfect lossless rotate", should_refuse_imperfect_lossless_rotate},
	{"Should survive truncated lossless rotate", should_survive_truncated_lossless_rotate},
	{"Should refuse an over budget lossless rotate", should_refuse_an_over_budget_lossless_rotate},
	{"Should not re-encode a rotate refused for its budget", should_not_re_encode_a_rotate_refused_for_its_budget},
	{"Should charge a progressive jpeg for its coefficients", should_charge_a_progressive_jpeg_for_its_coefficients},
	{"Should reuse jpeg encoder after abandoned encode", should_reuse_jpeg_encoder_after_abandoned_encode},
	{"Should rotate lossless", should_rotate_lossless},
	{"Should render ycbcr jpeg as nv12", should_render_ycbcr_jpeg_as_nv12},
	{"Should decode scaled 422 jpeg as nv12", should_decode_scaled_422_jpeg_as_nv12},
	{"Should report jpeg chroma subsampling", should_report_jpeg_chroma_subsampling},
	{"Should decode 12bit gray jpeg", should_decode_12bit_gray_jpeg},
	{"Should decode 12bit colour jpeg", should_decode_12bit_colour_jpeg},
	{"Should decode 16bit gray jpeg", should_decode_16bit_gray_jpeg},
	{"Should decode 16bit colour jpeg", should_decode_16bit_colour_jpeg},
	{"Should decode thin jpeg when planar is preferred", should_decode_thin_jpeg_when_planar_is_preferred},
	{"Should scale 16bit png", should_scale_16bit_png},
	{"Should apply png gamma", should_apply_png_gamma},
	{"Should read png orientation after idat", should_read_png_orientation_after_idat},
	{"Should honor webp save quality", should_honor_webp_save_quality},
	{"Should keep a WebP compressed as it was", should_keep_a_webp_compressed_as_it_was},
	{"Should tag webp surface alpha", should_tag_webp_surface_alpha},
	{"Should decode opaque lossy webp as nv12", should_decode_opaque_lossy_webp_as_nv12},
	{"Should decode webp at the requested size", should_decode_webp_at_the_requested_size},
	{"Should let the caller choose the decoded pixel format", should_let_the_caller_choose_the_decoded_pixel_format},
	{"Should thumbnail a jpeg without leaving yuv", should_thumbnail_a_jpeg_without_leaving_yuv},
	{"Should decode odd sized webp as nv12", should_decode_odd_sized_webp_as_nv12},
	{"Should keep thumbnail alpha only when needed", should_keep_thumbnail_alpha_only_when_needed},
	{"Should refuse truncated webp decode", should_refuse_truncated_webp_decode},
	{"Should preserve webp chunks on metadata save", should_preserve_webp_chunks_on_metadata_save},
	{"Should fail webp save when metadata chunk insertion fails",
     should_fail_webp_save_when_metadata_chunk_insertion_fails},
	{"Should convert raw to jpeg", should_convert_raw_to_jpeg},
	{"Should refuse a file too large to hold", should_refuse_a_file_too_large_to_hold},
	{"Should apply encoded ceiling to bitmap thumbnail scans", should_apply_encoded_ceiling_to_bitmap_thumbnail_scans},
	{"Should keep file handles detached until last operation", should_keep_file_handles_detached_until_last_operation},
	{"Should reset sliding reader when reopened", should_reset_sliding_reader_when_reopened},
	{"Should not crash on JPEG", should_not_crash_on_jpeg},
	{"Should not crash on GIF", should_not_crash_on_gif},
	{"Should not crash on TIFF", should_not_crash_on_tiff},
	{"Should not crash on PNG", should_not_crash_on_png},
	{"Should not crash on WEBP", should_not_crash_on_webp},
};

const dd_test_suite df_test_files_suite = {"files", df_test_files_cases,
                                           sizeof df_test_files_cases / sizeof df_test_files_cases[0]};
