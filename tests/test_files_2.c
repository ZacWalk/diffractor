// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for files, codecs, metadata, and scan/decode/encode parity sweeps (part 2 of test_files.cpp).

#include "app_settings.h"
#include "app_version.h"
#include "av_format.h"
#include "crypto.h"
#include "df_base.h"
#include "files.h"
#include "files_c64.h"
#include "files_internal.h"
#include "lib64/listing.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "metadata.h"
#include "model_dates.h"
#include "model_property.h"
#include "model_tags.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "util_interfaces.h"
#include "util_zip.h"

#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <libheif/heif_properties.h>
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webp/encode.h>
#include <webp/mux.h>
#include <zlib.h>

extern void dav1d_set_cpu_flags_mask(uint32_t mask);

/* ---- Common byte/string buffer and path helpers -------------------------------------------------------------- */

static void buf_init(df_array* b)
{
	df_array_init(b, 1);
}

static void buf_free(df_array* b)
{
	df_array_free(b);
}

static void buf_push(df_array* b, uint8_t v)
{
	uint8_t* p = (uint8_t*)df_array_push(b);
	if (p != NULL)
	{
		*p = v;
	}
}

static void buf_append_bytes(df_array* b, const void* data, size_t len)
{
	if (len > 0)
	{
		(void)df_array_append(b, dd_view_u8_make((const uint8_t*)data, len));
	}
}

static void buf_append_str(df_array* b, dd_string s)
{
	buf_append_bytes(b, s.p, s.len);
}

static void buf_append_cstr(df_array* b, const char* s)
{
	buf_append_bytes(b, s, strlen(s));
}

static void buf_append_zeros(df_array* b, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		buf_push(b, 0);
	}
}

static void buf_append_be16(df_array* b, uint32_t v)
{
	buf_push(b, (uint8_t)(v >> 8));
	buf_push(b, (uint8_t)v);
}

static void buf_append_le16(df_array* b, uint32_t v)
{
	buf_push(b, (uint8_t)v);
	buf_push(b, (uint8_t)(v >> 8));
}

static void buf_append_be32(df_array* b, uint32_t v)
{
	buf_push(b, (uint8_t)(v >> 24));
	buf_push(b, (uint8_t)(v >> 16));
	buf_push(b, (uint8_t)(v >> 8));
	buf_push(b, (uint8_t)v);
}

static uint32_t read_be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be32(uint8_t* p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static dd_view_u8 buf_view(const df_array* b)
{
	return dd_view_u8_make(b->p, b->count);
}

static dd_string buf_str(const df_array* b)
{
	return dd_string_make(b->p, b->count);
}

static uint32_t crc32c_fold(uint32_t prev, const void* data, size_t len)
{
	const uint32_t fold[2] = {prev, df_crc32c(dd_view_u8_make((const uint8_t*)data, len))};
	return df_crc32c(dd_view_u8_make((const uint8_t*)fold, sizeof fold));
}

static dd_string join_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	char tmp[DF_PATH_CAP];
	const int n = snprintf(tmp, sizeof tmp, "%.*s/%.*s", (int)folder.len, (const char*)folder.p, (int)name.len,
	                       (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof tmp)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)tmp, (size_t)n));
}

static dd_string path_name_part(dd_string path)
{
	size_t start = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '/' || path.p[i] == '\\')
		{
			start = i + 1;
		}
	}
	return dd_string_make(path.p + start, path.len - start);
}

static dd_string path_ext_part(dd_string path)
{
	const dd_string name = path_name_part(path);
	for (size_t i = name.len; i > 0; --i)
	{
		if (name.p[i - 1] == '.')
		{
			return dd_string_make(name.p + i - 1, name.len - (i - 1));
		}
	}
	return df_string_empty();
}

static bool copy_file_simple(dd_string src, dd_string dst)
{
	df_array bytes;
	df_array_init(&bytes, 1);
	const dd_status st = df_test_read_file(src, &bytes);
	const bool ok = st == DD_OK && df_test_write_file(dst, buf_view(&bytes));
	df_array_free(&bytes);
	return ok;
}

static void ensure_dir_one(dd_string dir)
{
	sys_file_info fi;
	if (sys_path_info(dir, &fi, NULL) != DD_OK)
	{
		(void)sys_dir_create(dir, NULL);
	}
}

static void ensure_dir_parents_and_self(dd_string folder)
{
	const dd_string p1 = sys_path_folder(folder);
	const dd_string p2 = sys_path_folder(p1);
	if (p2.len > 0)
	{
		ensure_dir_one(p2);
	}
	if (p1.len > 0)
	{
		ensure_dir_one(p1);
	}
	ensure_dir_one(folder);
}

/* ---- In-memory dd_file_reader and dd_file_writer ------------------------------------------------------------- */

typedef struct mem_reader_ctx
{
	dd_view_u8 data;
	uint64_t reads;
	uint64_t bytes_read;
} mem_reader_ctx;

static uint64_t mem_reader_size(void* ctx)
{
	const mem_reader_ctx* m = (const mem_reader_ctx*)ctx;
	return (uint64_t)m->data.len;
}

static dd_status mem_reader_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	mem_reader_ctx* m = (mem_reader_ctx*)ctx;
	if (offset >= m->data.len)
	{
		*got = 0;
		return DD_OK;
	}
	const size_t avail = m->data.len - (size_t)offset;
	const size_t n = out.len < avail ? out.len : avail;
	if (n > 0)
	{
		memcpy(out.p, m->data.p + offset, n);
	}
	m->reads += 1;
	m->bytes_read += (uint64_t)n;
	*got = n;
	return DD_OK;
}

static dd_file_reader make_mem_reader(mem_reader_ctx* ctx, dd_view_u8 data)
{
	memset(ctx, 0, sizeof *ctx);
	ctx->data = data;
	dd_file_reader r;
	r.size = mem_reader_size;
	r.read_at = mem_reader_read_at;
	r.ctx = ctx;
	return r;
}

static dd_status mem_writer_write_at(void* ctx, uint64_t offset, dd_view_u8 data)
{
	df_array* b = (df_array*)ctx;
	const size_t end = (size_t)offset + data.len;
	if (end > b->count)
	{
		if (df_array_reserve(b, end) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		if ((size_t)offset > b->count)
		{
			memset(b->p + b->count, 0, (size_t)offset - b->count);
		}
		b->count = end;
	}
	if (data.len > 0)
	{
		memcpy(b->p + offset, data.p, data.len);
	}
	return DD_OK;
}

static dd_status mem_writer_resize(void* ctx, uint64_t size)
{
	df_array* b = (df_array*)ctx;
	if ((size_t)size > b->count)
	{
		if (df_array_reserve(b, (size_t)size) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		memset(b->p + b->count, 0, (size_t)size - b->count);
	}
	b->count = (size_t)size;
	return DD_OK;
}

static dd_status mem_writer_flush(void* ctx)
{
	(void)ctx;
	return DD_OK;
}

static dd_file_writer make_mem_writer(df_array* b)
{
	dd_file_writer w;
	w.write_at = mem_writer_write_at;
	w.resize = mem_writer_resize;
	w.flush = mem_writer_flush;
	w.ctx = b;
	return w;
}

/* ---- scan_parity helpers ------------------------------------------------------------------------------------- */

static int32_t ntfs_cmp_str(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	for (size_t i = 0; i < n; ++i)
	{
		uint8_t ca = a.p[i];
		uint8_t cb = b.p[i];
		if (ca >= 'a' && ca <= 'z')
		{
			ca = (uint8_t)(ca - ('a' - 'A'));
		}
		if (cb >= 'a' && cb <= 'z')
		{
			cb = (uint8_t)(cb - ('a' - 'A'));
		}
		if (ca != cb)
		{
			return ca < cb ? -1 : 1;
		}
	}
	if (a.len != b.len)
	{
		return a.len < b.len ? -1 : 1;
	}
	return 0;
}

static int32_t ntfs_cmp_interned(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	return ntfs_cmp_str(*sa, *sb);
}

/* Appends interned dd_string file paths in NTFS ASCII upper-case order (files, then subfolders). */
static void scan_parity_add_folder(dd_string folder, df_array* out_paths)
{
	/* On the heap: this recurses, so each level's frame must stay small. */
	struct
	{
		sys_dir_entry entries[32];
		uint8_t names[8192];
		uint8_t pbuf[DF_PATH_CAP];
	}* scratch = dd_alloc(df_alloc(), sizeof *scratch);
	if (scratch == NULL)
	{
		return;
	}

	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(folder, &it, NULL) != DD_OK)
	{
		dd_free(df_alloc(), scratch, sizeof *scratch);
		return;
	}

	df_array files;
	df_array folders;
	df_array_init(&files, sizeof(dd_string));
	df_array_init(&folders, sizeof(dd_string));

	sys_dir_entry* entries = scratch->entries;
	size_t count = 0;
	for (;;)
	{
		const dd_status s = sys_dir_next(&it, (sys_dir_entries){entries, 32},
		                                 dd_slice_of(scratch->names, sizeof scratch->names), &count, NULL);
		if (s != DD_OK || count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count; ++i)
		{
			if (entries[i].info.kind == SYS_KIND_DIRECTORY)
			{
				dd_string* slot = (dd_string*)df_array_push(&folders);
				if (slot != NULL)
				{
					*slot = df_intern(entries[i].name);
				}
			}
			else if (entries[i].info.kind == SYS_KIND_FILE && entries[i].info.size <= (uint64_t)(512 * 1024 * 1024))
			{
				dd_string* slot = (dd_string*)df_array_push(&files);
				if (slot != NULL)
				{
					*slot = df_intern(entries[i].name);
				}
			}
		}
	}
	sys_dir_close(&it);

	(void)df_array_sort(&files, ntfs_cmp_interned, NULL);
	(void)df_array_sort(&folders, ntfs_cmp_interned, NULL);

	for (size_t i = 0; i < files.count; ++i)
	{
		const dd_string* name = (const dd_string*)df_array_at(&files, i);
		const dd_string full = join_path(folder, *name, dd_slice_of(scratch->pbuf, sizeof scratch->pbuf));
		dd_string* dst = (dd_string*)df_array_push(out_paths);
		if (dst != NULL)
		{
			*dst = df_intern(full);
		}
	}

	for (size_t i = 0; i < folders.count; ++i)
	{
		const dd_string* sub = (const dd_string*)df_array_at(&folders, i);
		const dd_string sub_path = join_path(folder, *sub, dd_slice_of(scratch->pbuf, sizeof scratch->pbuf));
		scan_parity_add_folder(sub_path, out_paths);
	}

	df_array_free(&files);
	df_array_free(&folders);
	dd_free(df_alloc(), scratch, sizeof *scratch);
}

static dd_string scan_parity_env(const char* name, dd_slice_u8 out)
{
	dd_string val = df_string_empty();
	if (sys_env_get(df_cs(name), out, &val, NULL, NULL) != DD_OK)
	{
		return df_string_empty();
	}
	return val;
}

static void scan_parity_add_extra_corpus(df_array* out_paths)
{
	uint8_t env_buf[DF_MESSAGE_CAP];
	const dd_string extra = scan_parity_env("DIFFRACTOR_SCAN_PARITY_CORPUS", dd_slice_of(env_buf, sizeof env_buf));
	if (extra.len == 0)
	{
		return;
	}
	size_t start = 0;
	for (size_t i = 0; i <= extra.len; ++i)
	{
		if (i == extra.len || extra.p[i] == ';')
		{
			if (i > start)
			{
				const dd_string part = dd_string_make(extra.p + start, i - start);
				scan_parity_add_folder(part, out_paths);
			}
			start = i + 1;
		}
	}
}

static int32_t cmp_size(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const size_t sa = *(const size_t*)a;
	const size_t sb = *(const size_t*)b;
	return sa < sb ? -1 : (sa > sb ? 1 : 0);
}

static size_t scan_parity_cut_points(size_t size, size_t out[36])
{
	const size_t raw[33] = {16,     20,       24,        32,        48,       64,      100,   128,    200,
	                        256,    300,      512,       700,       1000,     1024,    1500,  2048,   3000,
	                        4096,   6000,     8192,      12000,     16384,    32768,   65536, 100000, 131072,
	                        262144, size / 2, size - 13, size - 12, size - 4, size - 1};
	size_t n = 0;
	for (size_t i = 0; i < 33; ++i)
	{
		if (raw[i] >= 16 && raw[i] < size)
		{
			out[n++] = raw[i];
		}
	}
	/* Simple insertion sort + unique */
	for (size_t i = 1; i < n; ++i)
	{
		const size_t key = out[i];
		size_t j = i;
		while (j > 0 && out[j - 1] > key)
		{
			out[j] = out[j - 1];
			--j;
		}
		out[j] = key;
	}
	size_t unique_n = 0;
	for (size_t i = 0; i < n; ++i)
	{
		if (unique_n == 0 || out[i] != out[unique_n - 1])
		{
			out[unique_n++] = out[i];
		}
	}
	(void)cmp_size;
	return unique_n;
}

static size_t scan_parity_corruption_position(uint64_t k, size_t size)
{
	const uint64_t head = size < 65536 ? (uint64_t)size : UINT64_C(65536);
	if (k < 16)
	{
		return 16 + (size_t)(k * 7 % (head - 16));
	}
	if (k < 40)
	{
		return 16 + (size_t)(k * UINT64_C(2654435761) % (head - 16));
	}
	return 16 + (size_t)(k * UINT64_C(2654435761) % ((uint64_t)size - 16));
}

static bool scan_parity_as_recorded(void)
{
	const sys_environment_facts facts = sys_environment_facts_now();
	return facts.process == SYS_ARCH_X64 || facts.process == SYS_ARCH_X86;
}

static int32_t scan_parity_recorded_format(dd_pixel_format format)
{
	switch (format)
	{
	case DD_PIXEL_BGRX8: return 1;
	case DD_PIXEL_BGRA8: return 2;
	case DD_PIXEL_NV12: return 3;
	case DD_PIXEL_P010: return 4;
	case DD_PIXEL_RGBX16: return 5;
	case DD_PIXEL_RGBA16: return 6;
	case DD_PIXEL_GRAY8: return 0;
	}
	return 0;
}

/* ---- iTunes MP4 helper for should_date_media_by_a_year_only_tag ---------------------------------------------- */

typedef struct itunes_item
{
	dd_string name;
	uint32_t type;
	dd_view_u8 value;
} itunes_item;

static uint32_t box_type_code(dd_string type)
{
	return ((uint32_t)type.p[0] << 24) | ((uint32_t)type.p[1] << 16) | ((uint32_t)type.p[2] << 8) | (uint32_t)type.p[3];
}

static void append_box(df_array* out, dd_string type, dd_view_u8 payload)
{
	buf_append_be32(out, (uint32_t)(payload.len + 8));
	buf_append_be32(out, box_type_code(type));
	buf_append_bytes(out, payload.p, payload.len);
}

static void make_itunes_mp4(const itunes_item* items, size_t item_count, df_array* out_file)
{
	df_array list;
	buf_init(&list);
	for (size_t i = 0; i < item_count; ++i)
	{
		df_array data;
		buf_init(&data);
		buf_append_be32(&data, items[i].type);
		buf_append_be32(&data, 0);
		buf_append_bytes(&data, items[i].value.p, items[i].value.len);

		df_array item_box;
		buf_init(&item_box);
		append_box(&item_box, df_cs("data"), buf_view(&data));
		append_box(&list, items[i].name, buf_view(&item_box));
		buf_free(&item_box);
		buf_free(&data);
	}

	df_array handler;
	buf_init(&handler);
	buf_append_be32(&handler, 0);
	buf_append_be32(&handler, 0);
	buf_append_be32(&handler, box_type_code(df_cs("mdir")));
	buf_append_zeros(&handler, 13);

	df_array meta;
	buf_init(&meta);
	buf_append_be32(&meta, 0);
	append_box(&meta, df_cs("hdlr"), buf_view(&handler));
	append_box(&meta, df_cs("ilst"), buf_view(&list));

	df_array udta;
	buf_init(&udta);
	append_box(&udta, df_cs("meta"), buf_view(&meta));

	df_array moov;
	buf_init(&moov);
	append_box(&moov, df_cs("udta"), buf_view(&udta));

	static const uint8_t brand[12] = {'M', '4', 'A', ' ', 0, 0, 0, 0, 'M', '4', 'A', ' '};
	append_box(out_file, df_cs("ftyp"), dd_view_u8_make(brand, sizeof brand));
	append_box(out_file, df_cs("moov"), buf_view(&moov));

	buf_free(&moov);
	buf_free(&udta);
	buf_free(&meta);
	buf_free(&handler);
	buf_free(&list);
}

static df_item_metadata props_of_itunes_items(dd_test* t, const itunes_item* items, size_t count)
{
	df_item_metadata md = df_item_metadata_empty();
	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(pbuf, sizeof pbuf));

	df_array mp4;
	buf_init(&mp4);
	make_itunes_mp4(items, count, &mp4);
	const bool wrote = df_test_write_file(path, buf_view(&mp4));
	buf_free(&mp4);
	if (!df_expect_bool_eq(t, true, wrote, "the tagged MP4 is written", __FILE__, __LINE__))
	{
		return md;
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	const dd_status ost = sys_file_open(path, mode, &f, NULL);
	if (!df_expect_bool_eq(t, true, ost == DD_OK, "the tagged MP4 is opened", __FILE__, __LINE__))
	{
		return md;
	}

	df_file_scan_result result;
	df_file_scan_result_init(&result);
	df_media_scan_read read = df_scan_media_file(&f, LF_SCAN_INTENT_INDEX, false);
	df_apply_media_scan(&result, &read, false);
	df_media_scan_read_free(&read);
	sys_file_close(&f);

	df_file_scan_result_to_props(&result, &md);
	df_file_scan_result_free(&result);
	return md;
}

// Audio and video are read by libfiles' media scan, and FFmpeg is opened only to decode or to describe
// what libfiles cannot. Every fixture in a container libfiles knows is read whole, so indexing never
// opens FFmpeg for it, and what libfiles reads of its streams is what FFmpeg makes of them in
// Diffractor's terms. Cut short and corrupted, each still scans without a fault, and a scan reads the
// headers it needs rather than the media.
// A tag that gives only a year dates its track or film to that year, rather than leaving it to the day the file was
// copied; and a track or episode number has no ceiling at 255.
static void should_date_media_by_a_year_only_tag(dd_test* t)
{
	/* The name of iTunes' recording date item, which begins with the copyright sign, 0xA9. */
	const dd_string itunes_day = df_cs("\xA9"
	                                   "day");

	{
		const uint8_t ep_bytes[4] = {0, 0, 0x03, 0xE9}; /* 1001 */
		const uint8_t trk_bytes[8] = {0, 0, 300 >> 8, 300 & 0xFF, 0, 0, 0, 0};
		const itunes_item items[3] = {
			{itunes_day, 1, dd_view_u8_make((const uint8_t*)"1998", 4)},
			{df_cs("tves"), 21, dd_view_u8_make(ep_bytes, 4)},
			{df_cs("trkn"), 0, dd_view_u8_make(trk_bytes, 8)},
		};
		const df_item_metadata from_year = props_of_itunes_items(t, items, 3);
		const txt_day d = txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&from_year)});
		df_expect_i32_eq(t, 1998, d.year, "a year tag dates the file", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1001, (int32_t)df_item_details_of(&from_year)->episode.x,
		                 "an episode past 255 is kept whole", __FILE__, __LINE__);
		df_expect_i32_eq(t, 300, (int32_t)df_item_details_of(&from_year)->track.x, "and a track", __FILE__, __LINE__);
	}

	{
		const itunes_item items[1] = {{itunes_day, 1, dd_view_u8_make((const uint8_t*)"2004", 4)}};
		const df_item_metadata from_date = props_of_itunes_items(t, items, 1);
		const txt_day d = txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&from_date)});
		df_expect_i32_eq(t, 2004, d.year, "a date that gives only its year dates it too", __FILE__, __LINE__);
	}

	{
		const itunes_item items[1] = {{itunes_day, 1, dd_view_u8_make((const uint8_t*)"2019-06-03", 10)}};
		const df_item_metadata from_full = props_of_itunes_items(t, items, 1);
		const txt_date expected = txt_date_from_day((txt_day){2019, 6, 3, 0, 0, 0});
		df_expect_date_eq(t, (int64_t)expected.intervals, df_item_metadata_created(&from_full),
		                  "a full date is not displaced by its year", __FILE__, __LINE__);
	}

	/* An iTunes film (stik 9) left with tvsn and tves is still no episode. */
	{
		const uint8_t one[4] = {0, 0, 0, 1};
		const uint8_t nine[4] = {0, 0, 0, 9};
		const itunes_item items[3] = {
			{df_cs("tvsn"), 21, dd_view_u8_make(one, 4)},
			{df_cs("tves"), 21, dd_view_u8_make(one, 4)},
			{df_cs("stik"), 21, dd_view_u8_make(nine, 4)},
		};
		const df_item_metadata from_film = props_of_itunes_items(t, items, 3);
		df_expect_bool_eq(t, true, df_xy16_is_null(df_item_details_of(&from_film)->episode),
		                  "a film's junk episode is ignored", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, (int32_t)df_item_details_of(&from_film)->season, "and its season", __FILE__, __LINE__);
	}
}

static bool scan_has_cover_art(df_files* ff, dd_string path)
{
	const ld_size max_thumb = {256, 256};
	df_file_scan_result r = df_files_scan_file(ff, path, true, df_files_file_type_from_name(path), df_string_empty(),
	                                           max_thumb, LF_SCAN_INTENT_INDEX, false);
	const bool has = r.cover_art != NULL;
	df_file_scan_result_free(&r);
	return has;
}

// An album with no art of its own takes the Folder.jpg kept beside it; a film its poster; and an episode only a
// poster named for it, or every episode of a season would look the same.
static void should_use_folder_art_for_media_without_its_own(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 17 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	df_files ff;
	df_files_init(&ff);

	const dd_string tf = df_test_files_folder(dd_slice_of(paths[0], sizeof paths[0]));
	const dd_string mp3_src = join_path(tf, df_cs("Games Without Frontiers.mp3"),
	                                    dd_slice_of(paths[1], sizeof paths[1]));
	const dd_string jpg_src = join_path(tf, df_cs("Test.jpg"), dd_slice_of(paths[2], sizeof paths[2]));
	const dd_string mp4_src = join_path(tf, df_cs("gizmo.mp4"), dd_slice_of(paths[3], sizeof paths[3]));

	const dd_string bare = df_test_temps_next_folder(df_cs("no-folder-art"), dd_slice_of(paths[4], sizeof paths[4]));
	const dd_string bare_track = join_path(bare, df_cs("Track.mp3"), dd_slice_of(paths[5], sizeof paths[5]));
	copy_file_simple(mp3_src, bare_track);
	df_expect_bool_eq(t, false, scan_has_cover_art(&ff, bare_track), "the fixture carries no art of its own", __FILE__,
	                  __LINE__);

	const dd_string album = df_test_temps_next_folder(df_cs("folder-art"), dd_slice_of(paths[6], sizeof paths[6]));
	const dd_string track = join_path(album, df_cs("Track.mp3"), dd_slice_of(paths[7], sizeof paths[7]));
	const dd_string folder_jpg = join_path(album, df_cs("Folder.jpg"), dd_slice_of(paths[8], sizeof paths[8]));
	copy_file_simple(mp3_src, track);
	copy_file_simple(jpg_src, folder_jpg);
	df_expect_bool_eq(t, true, scan_has_cover_art(&ff, track), "a track takes its album's folder art", __FILE__,
	                  __LINE__);

	/* A folder's own art is a film's only in a folder named for that film. Beside home videos, Explorer's folder.jpg
	   would make every one of them look the same. */
	const dd_string home = df_test_temps_next_folder(df_cs("home-videos"), dd_slice_of(paths[9], sizeof paths[9]));
	const dd_string clip = join_path(home, df_cs("Birthday party.mp4"), dd_slice_of(paths[10], sizeof paths[10]));
	const dd_string home_folder_jpg = join_path(home, df_cs("folder.jpg"), dd_slice_of(paths[11], sizeof paths[11]));
	const dd_string clip_poster = join_path(home, df_cs("Birthday party-poster.jpg"),
	                                        dd_slice_of(paths[12], sizeof paths[12]));
	copy_file_simple(mp4_src, clip);
	df_expect_bool_eq(t, false, scan_has_cover_art(&ff, clip), "the video fixture carries no art of its own", __FILE__,
	                  __LINE__);
	copy_file_simple(jpg_src, home_folder_jpg);
	df_expect_bool_eq(t, false, scan_has_cover_art(&ff, clip), "a home video does not take its folder's art", __FILE__,
	                  __LINE__);
	copy_file_simple(jpg_src, clip_poster);
	df_expect_bool_eq(t, true, scan_has_cover_art(&ff, clip), "but does take a poster named for it", __FILE__,
	                  __LINE__);

	const dd_string film_root = df_test_temps_next_folder(df_cs("film-art"), dd_slice_of(paths[13], sizeof paths[13]));
	const dd_string film_folder = join_path(film_root, df_cs("Dune (2021)"), dd_slice_of(paths[14], sizeof paths[14]));
	(void)sys_dir_create(film_folder, NULL);
	const dd_string film = join_path(film_folder, df_cs("Dune.2021.mp4"), dd_slice_of(paths[15], sizeof paths[15]));
	const dd_string film_poster = join_path(film_folder, df_cs("poster.jpg"), dd_slice_of(paths[16], sizeof paths[16]));
	copy_file_simple(mp4_src, film);
	copy_file_simple(jpg_src, film_poster);
	df_expect_bool_eq(t, true, scan_has_cover_art(&ff, film), "a film takes the poster of a folder named for it",
	                  __FILE__, __LINE__);

	df_files_free(&ff);
	dd_free(t->alloc, paths, 17 * sizeof *paths);
}

static void should_read_media_manager_nfo_files(dd_test* t)
{
	df_nfo_details nfo;
	df_parse_nfo(df_cs("\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\" ?>\n"
	                   "<!-- written by Kodi -->\n"
	                   "<movie>\n"
	                   "  <title>Fast &amp; Furious</title>\n"
	                   "  <originaltitle>Fast &amp; Furious</originaltitle>\n"
	                   "  <plot><![CDATA[Brian & Dom <return>.]]></plot>\n"
	                   "  <genre>Action</genre>\n"
	                   "  <genre>Crime</genre>\n"
	                   "  <studio>Universal</studio>\n"
	                   "  <year>2009</year>\n"
	                   "  <premiered>2009-04-03</premiered>\n"
	                   "  <uniqueid type=\"imdb\" default=\"true\">tt1013752</uniqueid>\n"
	                   "  <thumb aspect=\"poster\"/>\n"
	                   "  <actor><name>Vin Diesel</name><role>Dom</role></actor>\n"
	                   "  <ratings><rating name=\"imdb\"><value>6.5</value></rating></ratings>\n"
	                   "</movie>\n"),
	             &nfo);

	df_expect_bool_eq(t, true, nfo.type == DF_NFO_FILM, "a film", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Fast & Furious"), df_cs(nfo.title), "its title, references decoded", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Brian & Dom <return>."), df_cs(nfo.plot), "a plot kept as character data", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Action, Crime"), df_cs(nfo.genre), "every genre", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Universal"), df_cs(nfo.studio), "the studio", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2009, nfo.year, "the year", __FILE__, __LINE__);
	const txt_date expected_premiere = txt_date_from_day((txt_day){2009, 4, 3, 0, 0, 0});
	df_expect_bool_eq(t, true, nfo.released == (int64_t)expected_premiere.intervals, "the premiere", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, -1, nfo.episode, "an actor's or a rating's fields are not the film's", __FILE__, __LINE__);

	df_parse_nfo(
		df_cs("<episodedetails><title>The Christmas Special</title><showtitle>Time Team</showtitle>"
	          "<season>0</season><episode>3</episode><aired>2006-12-25</aired><outline>A short one</outline>"
	          "</episodedetails>"
	          "<episodedetails><title>Second of two</title><season>1</season><episode>4</episode></episodedetails>"),
		&nfo);

	df_expect_bool_eq(t, true, nfo.type == DF_NFO_EPISODE, "an episode", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("The Christmas Special"), df_cs(nfo.title), "the first of a file's episodes", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Time Team"), df_cs(nfo.show), "its show", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, nfo.season, "season 0 holds the specials", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, nfo.episode, "its number", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("A short one"), df_cs(nfo.plot), "an outline when there is no plot", __FILE__,
	                   __LINE__);
	df_expect_i32_eq(t, 2006, nfo.year, "the year it aired", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, nfo.studio[0] == '\0', "the previous film's studio is cleared", __FILE__, __LINE__);

	df_parse_nfo(df_cs("<tvshow><title>Severance</title><year>2022</year></tvshow>"), &nfo);
	df_expect_bool_eq(t, true, nfo.type == DF_NFO_SHOW && dd_string_eq(df_cs(nfo.show), df_cs("Severance")),
	                  "a show names itself", __FILE__, __LINE__);

	df_parse_nfo(df_cs("   <<< GROUP PRESENTS >>>\r\n\r\n  Movie.2019.1080p.BluRay.x264\r\n  Size....: 8 GB\r\n"),
	             &nfo);
	df_expect_bool_eq(t, true, df_nfo_details_is_empty(&nfo), "a release's own .nfo is no media manager's", __FILE__,
	                  __LINE__);
	df_parse_nfo(df_cs(""), &nfo);
	df_expect_bool_eq(t, true, df_nfo_details_is_empty(&nfo), "nothing", __FILE__, __LINE__);
	df_parse_nfo(df_cs("<movie><title>Unclosed"), &nfo);
	df_expect_bool_eq(t, true, nfo.type == DF_NFO_FILM, "a document cut short", __FILE__, __LINE__);
}

static void should_set_nfo_details_over_container_tags(dd_test* t)
{
	df_nfo_details* details = dd_alloc(t->alloc, sizeof *details);
	if (!DD_EXPECT(t, details != NULL))
	{
		return;
	}
	df_item_metadata md = df_item_metadata_empty();
	md.title = df_interned_of(df_cs("Dune.2021.1080p.WEBRip.x264-GRP"));
	df_test_set_detail(&md, genre, df_interned_of(df_cs("Other")));

	memset(details, 0, sizeof *details);
	details->type = DF_NFO_FILM;
	details->season = -1;
	details->episode = -1;
	(void)df_text_copy(dd_slice_of(details->title, sizeof details->title), df_cs("Dune"));
	details->year = 2021;
	details->released = (int64_t)txt_date_from_day((txt_day){2021, 10, 22, 0, 0, 0}).intervals;
	(void)df_text_copy(dd_slice_of(details->plot, sizeof details->plot), df_cs("A desert planet."));
	(void)df_text_copy(dd_slice_of(details->genre, sizeof details->genre), df_cs("Science Fiction"));
	df_apply_nfo(&md, details);

	df_expect_text_ieq(t, df_cs("Dune"), df_interned_text(md.title), "the .nfo's title over the container's", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Science Fiction"), df_interned_text(df_item_details_of(&md)->genre), "and its genre",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("A desert planet."), df_interned_text(df_item_details_of(&md)->synopsis),
	                   "its plot as the synopsis", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&md.dates, DF_DATE_SOURCE_MEDIA_MANAGER),
	                  "its premiere as a date", __FILE__, __LINE__);

	df_derive_name_values(&md, df_cs("Dune"), df_cs("Films"), df_cs("Video"), DF_LIBRARY_KIND_AUTOMATIC);
	df_expect_bool_eq(t, true, md.kind == DF_MEDIA_KIND_FILM, "a film the .nfo describes, though its name is clean",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_date_pack_has_source(&md.dates, DF_DATE_SOURCE_FILE_NAME),
	                  "dated by its premiere, not its name", __FILE__, __LINE__);
	const txt_day orig_day = txt_date_to_day(
		(txt_date){(uint64_t)df_date_pack_resolve(&md.dates, DF_DATE_CONCEPT_ORIGINAL)});
	df_expect_i32_eq(t, 2021, orig_day.year, "in 2021", __FILE__, __LINE__);

	df_item_metadata personal = df_item_metadata_empty();
	personal.dates = md.dates;
	df_derive_name_values(&personal, df_cs("Dune"), df_cs("Holidays"), df_cs("Video"), DF_LIBRARY_KIND_PERSONAL);
	df_expect_bool_eq(t, true, personal.kind == DF_MEDIA_KIND_NONE, "a personal folder holds no films", __FILE__,
	                  __LINE__);

	df_item_metadata ep = df_item_metadata_empty();
	memset(details, 0, sizeof *details);
	details->type = DF_NFO_EPISODE;
	(void)df_text_copy(dd_slice_of(details->show, sizeof details->show), df_cs("Severance"));
	details->season = 1;
	details->episode = 2;
	(void)df_text_copy(dd_slice_of(details->title, sizeof details->title), df_cs("Half Loop"));
	df_apply_nfo(&ep, details);
	df_derive_name_values(&ep, df_cs("sev-102"), df_cs("Season 1"), df_cs("Severance"), DF_LIBRARY_KIND_AUTOMATIC);

	df_expect_text_ieq(t, df_cs("Severance"), df_interned_text(df_item_details_of(&ep)->show), "the show", __FILE__,
	                   __LINE__);
	df_expect_bool_eq(t, true, df_item_details_of(&ep)->season == 1 && df_item_details_of(&ep)->episode.x == 2,
	                  "season and episode", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ep.kind == DF_MEDIA_KIND_EPISODE, "an episode, whatever its name", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)ep.from_name, "nothing taken from the name", __FILE__, __LINE__);

	df_item_metadata clip = df_item_metadata_empty();
	memset(details, 0, sizeof *details);
	details->type = DF_NFO_MUSIC_VIDEO;
	details->season = -1;
	details->episode = -1;
	(void)df_text_copy(dd_slice_of(details->title, sizeof details->title), df_cs("Song"));
	details->year = 1985;
	df_apply_nfo(&clip, details);
	df_derive_name_values(&clip, df_cs("Song"), df_cs("Clips"), df_cs("Video"), DF_LIBRARY_KIND_AUTOMATIC);
	df_expect_bool_eq(t, true, clip.kind != DF_MEDIA_KIND_FILM, "a music video is no film", __FILE__, __LINE__);
	dd_free(t->alloc, details, sizeof *details);
}

static void write_nfo_fixture(dd_string folder, dd_string name, dd_string text)
{
	ensure_dir_parents_and_self(folder);
	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = join_path(folder, name, dd_slice_of(pbuf, sizeof pbuf));
	(void)df_test_write_file(path, dd_view_u8_make(text.p, text.len));
}

static void should_find_the_nfo_files_about_a_video(dd_test* t)
{
	enum
	{
		NFO_TEST_PATHS = 8
	};
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(df_alloc(), NFO_TEST_PATHS * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}
	df_nfo_details nfo;
	const dd_string root = df_test_temps_next_folder(df_cs("nfo"), dd_slice_of(paths[0], sizeof paths[0]));

	const dd_string films = join_path(root, df_cs("Films"), dd_slice_of(paths[1], sizeof paths[1]));
	const dd_string dune = join_path(films, df_cs("Dune (2021)"), dd_slice_of(paths[2], sizeof paths[2]));
	write_nfo_fixture(dune, df_cs("Dune.2021.2160p.WEB-DL.mkv"), df_cs("video"));
	write_nfo_fixture(dune, df_cs("movie.nfo"), df_cs("<movie><title>Dune</title><year>2021</year></movie>"));
	const dd_slice_u8 file_path = dd_slice_of(paths[3], sizeof paths[3]);
	df_read_video_nfo(join_path(dune, df_cs("Dune.2021.2160p.WEB-DL.mkv"), file_path), &nfo);
	df_expect_text_ieq(t, df_cs("Dune"), df_cs(nfo.title), "a film named for its folder takes the folder's movie.nfo",
	                   __FILE__, __LINE__);

	const dd_string clips = join_path(root, df_cs("Clips"), dd_slice_of(paths[4], sizeof paths[4]));
	write_nfo_fixture(clips, df_cs("Party.mkv"), df_cs("video"));
	write_nfo_fixture(clips, df_cs("movie.nfo"), df_cs("<movie><title>Not this</title></movie>"));
	df_read_video_nfo(join_path(clips, df_cs("Party.mkv"), file_path), &nfo);
	df_expect_bool_eq(t, true, df_nfo_details_is_empty(&nfo),
	                  "a folder of other videos lends none of them its movie.nfo", __FILE__, __LINE__);

	write_nfo_fixture(clips, df_cs("Talk.mkv"), df_cs("video"));
	write_nfo_fixture(clips, df_cs("Talk.nfo"), df_cs("<movie><title>The Talk</title></movie>"));
	df_read_video_nfo(join_path(clips, df_cs("Talk.mkv"), file_path), &nfo);
	df_expect_text_ieq(t, df_cs("The Talk"), df_cs(nfo.title), "a video's own .nfo", __FILE__, __LINE__);

	const dd_string shows = join_path(root, df_cs("Shows"), dd_slice_of(paths[5], sizeof paths[5]));
	const dd_string show = join_path(shows, df_cs("Severance"), dd_slice_of(paths[6], sizeof paths[6]));
	const dd_string season = join_path(show, df_cs("Season 1"), dd_slice_of(paths[7], sizeof paths[7]));
	write_nfo_fixture(show, df_cs("tvshow.nfo"), df_cs("<tvshow><title>Severance</title></tvshow>"));
	write_nfo_fixture(season, df_cs("sev.s01e01.mkv"), df_cs("video"));
	write_nfo_fixture(season, df_cs("sev.s01e02.mkv"), df_cs("video"));
	write_nfo_fixture(season, df_cs("sev.s01e02.nfo"),
	                  df_cs("<episodedetails><title>Half Loop</title><season>1</season><episode>2</episode>"
	                        "</episodedetails>"));

	df_read_video_nfo(join_path(season, df_cs("sev.s01e01.mkv"), file_path), &nfo);
	df_expect_bool_eq(t, true, nfo.type == DF_NFO_EPISODE, "an episode with no .nfo of its own", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Severance"), df_cs(nfo.show), "takes its show from the show's", __FILE__, __LINE__);

	df_read_video_nfo(join_path(season, df_cs("sev.s01e02.mkv"), file_path), &nfo);
	df_expect_text_ieq(t, df_cs("Half Loop"), df_cs(nfo.title), "an episode's own .nfo", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Severance"), df_cs(nfo.show), "and the show's for what it leaves out", __FILE__,
	                   __LINE__);

	write_nfo_fixture(clips, df_cs("Holiday.mkv"), df_cs("video"));
	df_read_video_nfo(join_path(clips, df_cs("Holiday.mkv"), file_path), &nfo);
	df_expect_bool_eq(t, true, df_nfo_details_is_empty(&nfo), "nothing to read", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, nfo.episode, "the previous episode's number is cleared", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, nfo.show[0] == '\0', "the previous episode's show is cleared", __FILE__, __LINE__);
	dd_free(df_alloc(), paths, NFO_TEST_PATHS * sizeof *paths);
}

static df_item_metadata scan_props_no_thumb(df_files* ff, dd_string path)
{
	df_file_scan_result r = df_files_scan_file(ff, path, false, df_files_file_type_from_name(path), df_string_empty(),
	                                           (ld_size){0, 0}, LF_SCAN_INTENT_INDEX, false);
	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&r, &md);
	df_file_scan_result_free(&r);
	return md;
}

static void should_read_nfo_files_only_when_asked(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 5 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	const bool saved = df_setting()->read_nfo;

	const dd_string folder = df_test_temps_next_folder(df_cs("nfo-scan"), dd_slice_of(paths[0], sizeof paths[0]));
	const dd_string video = join_path(folder, df_cs("clip.mp4"), dd_slice_of(paths[1], sizeof paths[1]));
	const dd_string tf = df_test_files_folder(dd_slice_of(paths[2], sizeof paths[2]));
	copy_file_simple(join_path(tf, df_cs("gizmo.mp4"), dd_slice_of(paths[3], sizeof paths[3])), video);
	(void)df_test_write_file(
		join_path(folder, df_cs("clip.nfo"), dd_slice_of(paths[4], sizeof paths[4])),
		dd_view_u8_make(
			(const uint8_t*)"<movie><title>The Gizmo</title><plot>A test.</plot><premiered>1999-12-31</premiered></movie>",
			89));

	df_files ff;
	df_files_init(&ff);

	df_setting()->read_nfo = false;
	const df_item_metadata unread = scan_props_no_thumb(&ff, video);
	df_expect_bool_eq(t, false, df_date_pack_has_source(&unread.dates, DF_DATE_SOURCE_MEDIA_MANAGER),
	                  "not read unless asked", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_text_ieq(df_interned_text(df_item_details_of(&unread)->synopsis), df_cs("A test.")),
	                  "nothing of it", __FILE__, __LINE__);

	df_setting()->read_nfo = true;
	const df_item_metadata md = scan_props_no_thumb(&ff, video);
	df_expect_text_ieq(t, df_cs("A test."), df_interned_text(df_item_details_of(&md)->synopsis), "its plot", __FILE__,
	                   __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&md.dates, DF_DATE_SOURCE_MEDIA_MANAGER), "its premiere",
	                  __FILE__, __LINE__);
	/* The fixture's own XMP names it "Title xxx": what the user wrote into the file wins over a media manager. */
	df_expect_text_ieq(t, df_interned_text(unread.title), df_interned_text(md.title),
	                   "the file's own XMP keeps its title", __FILE__, __LINE__);

	df_files_free(&ff);
	df_setting()->read_nfo = saved;
	dd_free(t->alloc, paths, 5 * sizeof *paths);
}

static const lf_media_scan_result* scan_media_of_reader(const dd_file_reader* reader, dd_pack* pack)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	memset(pack, 0, sizeof *pack);
	pack->alloc = df_alloc();
	const lf_media_scan_result* scan = NULL;
	const lf_scan_options opts = {.intent = LF_SCAN_INTENT_INDEX};
	(void)lf_scan_media(reader, &opts, &scratch, pack, &scan, NULL);
	dd_arena_free(&scratch);
	return scan;
}

static void append_diff_str(df_array* diffs, dd_string name, const char* field, dd_string a, dd_string b)
{
	if (!dd_string_eq(a, b))
	{
		char line[DF_MESSAGE_CAP];
		const int n = snprintf(line, sizeof line, "\n  %.*s: %s libfiles '%.*s' FFmpeg '%.*s'", (int)name.len,
		                       (const char*)name.p, field, (int)a.len, (const char*)a.p, (int)b.len, (const char*)b.p);
		if (n > 0)
		{
			buf_append_bytes(diffs, line, (size_t)n);
		}
	}
}

static void append_diff_i64(df_array* diffs, dd_string name, const char* field, int64_t a, int64_t b)
{
	if (a != b)
	{
		char line[DF_MESSAGE_CAP];
		const int n = snprintf(line, sizeof line, "\n  %.*s: %s libfiles '%" PRId64 "' FFmpeg '%" PRId64 "'",
		                       (int)name.len, (const char*)name.p, field, a, b);
		if (n > 0)
		{
			buf_append_bytes(diffs, line, (size_t)n);
		}
	}
}

static void should_read_media_with_libfiles(dd_test* t)
{
	df_array corpus;
	df_array_init(&corpus, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &corpus);

	int32_t files_read = 0;
	int32_t diff_count = 0;
	df_array diffs;
	buf_init(&diffs);

	for (size_t i = 0; i < corpus.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&corpus, i);
		if (!df_file_type_has_trait(df_files_file_type_from_name(path), DF_FILE_TRAIT_AV))
		{
			continue;
		}

		df_array bytes;
		df_array_init(&bytes, 1);
		if (df_test_read_file(path, &bytes) != DD_OK || bytes.count < 16)
		{
			df_array_free(&bytes);
			continue;
		}

		mem_reader_ctx src_ctx;
		const dd_file_reader source = make_mem_reader(&src_ctx, buf_view(&bytes));
		dd_pack pack;
		const lf_media_scan_result* scan = scan_media_of_reader(&source, &pack);
		if (scan == NULL || scan->format == LF_MEDIA_FORMAT_UNKNOWN)
		{
			if (scan != NULL && pack.allocated)
			{
				dd_block_free(&scan->block, df_alloc());
			}
			df_array_free(&bytes);
			continue;
		}

		files_read += 1;
		const dd_string err_txt = dd_block_string(&scan->block, scan->error.text);
		char msg[DF_LINE_CAP];
		(void)snprintf(msg, sizeof msg, "libfiles reads it (%.*s)", (int)err_txt.len, (const char*)err_txt.p);
		df_expect_bool_eq(t, true, scan->success != 0, msg, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, scan->complete != 0, "libfiles describes every stream", __FILE__, __LINE__);
		const uint64_t budget_limit = UINT64_C(4) * 1024 * 1024 > (uint64_t)bytes.count / 16
		                                  ? UINT64_C(4) * 1024 * 1024
		                                  : (uint64_t)bytes.count / 16;
		(void)snprintf(msg, sizeof msg, "the scan reads headers, not media (%" PRIu64 " bytes in %" PRIu64 " reads)",
		               src_ctx.bytes_read, src_ctx.reads);
		df_expect_bool_eq(t, true, src_ctx.bytes_read <= budget_limit, msg, __FILE__, __LINE__);

		df_file_scan_result from_libfiles;
		df_file_scan_result_init(&from_libfiles);
		df_media_scan_read read;
		df_media_scan_read_init(&read);
		read.scan = scan;
		read.scan_alloc = df_alloc();
		read.scan_allocated = pack.allocated;
		df_apply_media_scan(&from_libfiles, &read, true);
		df_media_scan_read_free(&read);

		df_file_scan_result from_ffmpeg;
		df_file_scan_result_init(&from_ffmpeg);
		df_av_format_decoder* decoder = df_av_format_decoder_create();
		df_expect_bool_eq(t, true,
		                  decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_METADATA),
		                  "FFmpeg opens it", __FILE__, __LINE__);
		if (decoder != NULL)
		{
			df_av_format_decoder_extract_metadata(decoder, &from_ffmpeg, false);
			df_av_format_decoder_destroy(decoder);
		}

		const size_t before_len = diffs.count;
		append_diff_str(&diffs, path, "video codec", from_libfiles.video_codec, from_ffmpeg.video_codec);
		if (from_ffmpeg.pixel_format.len != 0)
		{
			append_diff_str(&diffs, path, "pixel format", from_libfiles.pixel_format, from_ffmpeg.pixel_format);
		}
		append_diff_i64(&diffs, path, "width", (int64_t)from_libfiles.width, (int64_t)from_ffmpeg.width);
		append_diff_i64(&diffs, path, "height", (int64_t)from_libfiles.height, (int64_t)from_ffmpeg.height);
		append_diff_i64(&diffs, path, "orientation", (int64_t)from_libfiles.orientation,
		                (int64_t)from_ffmpeg.orientation);
		append_diff_str(&diffs, path, "audio codec", from_libfiles.audio_codec, from_ffmpeg.audio_codec);
		append_diff_i64(&diffs, path, "sample rate", (int64_t)from_libfiles.audio_sample_rate,
		                (int64_t)from_ffmpeg.audio_sample_rate);
		append_diff_i64(&diffs, path, "channels", (int64_t)from_libfiles.audio_channels,
		                (int64_t)from_ffmpeg.audio_channels);
		append_diff_i64(&diffs, path, "sample type", (int64_t)from_libfiles.audio_sample_type,
		                (int64_t)from_ffmpeg.audio_sample_type);
		if (fabs(from_libfiles.duration - from_ffmpeg.duration) > 1.0)
		{
			char line[DF_MESSAGE_CAP];
			const int n = snprintf(line, sizeof line, "\n  %.*s: duration libfiles %g FFmpeg %g", (int)path.len,
			                       (const char*)path.p, from_libfiles.duration, from_ffmpeg.duration);
			if (n > 0)
			{
				buf_append_bytes(&diffs, line, (size_t)n);
			}
		}
		if (diffs.count > before_len)
		{
			diff_count += 1;
		}

		df_file_scan_result_free(&from_libfiles);
		df_file_scan_result_free(&from_ffmpeg);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			mem_reader_ctx pctx;
			const dd_file_reader pr = make_mem_reader(&pctx, dd_view_u8_make(bytes.p, cuts[c]));
			dd_pack ppack;
			const lf_media_scan_result* ps = scan_media_of_reader(&pr, &ppack);
			if (ps != NULL && ppack.allocated)
			{
				dd_block_free(&ps->block, df_alloc());
			}
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, bytes.count);
			const uint8_t original = bytes.p[at];
			bytes.p[at] = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
			mem_reader_ctx dctx;
			const dd_file_reader dr = make_mem_reader(&dctx, buf_view(&bytes));
			dd_pack dpack;
			const lf_media_scan_result* ds = scan_media_of_reader(&dr, &dpack);
			if (ds != NULL && dpack.allocated)
			{
				dd_block_free(&ds->block, df_alloc());
			}
			bytes.p[at] = original;
		}

		df_array_free(&bytes);
	}

	buf_push(&diffs, 0);
	char report_msg[DF_MESSAGE_CAP];
	(void)snprintf(report_msg, sizeof report_msg, "libfiles reads media as FFmpeg does%s", (const char*)diffs.p);
	df_expect_bool_eq(t, true, files_read >= 15, "the fixtures hold audio and video libfiles reads", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 0, diff_count, report_msg, __FILE__, __LINE__);

	buf_free(&diffs);
	df_array_free(&corpus);
}

/* ---- PSD sweep ----------------------------------------------------------------------------------------------- */

typedef struct psd_outcome
{
	bool threw;
	ld_size dimensions;
	df_array rows; /* uint8_t */
	ld_size source_dimensions;
	bool over_budget;
} psd_outcome;

static psd_outcome psd_sweep_run(dd_view_u8 bytes)
{
	psd_outcome o;
	memset(&o, 0, sizeof o);
	buf_init(&o.rows);

	df_load_diagnostic diagnostic;
	memset(&diagnostic, 0, sizeof diagnostic);
	df_image* surface = df_load_psd(bytes, &diagnostic, false);
	o.threw = diagnostic.truncated;
	if (surface != NULL)
	{
		if (surface->pixels.width > 0 && surface->pixels.height > 0)
		{
			o.dimensions = (ld_size){surface->pixels.width, surface->pixels.height};
			const size_t row_bytes = (size_t)o.dimensions.width * 4;
			(void)df_array_reserve(&o.rows, row_bytes * (size_t)o.dimensions.height);
			for (int32_t y = 0; y < o.dimensions.height; ++y)
			{
				const uint8_t* row = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
				buf_append_bytes(&o.rows, row, row_bytes);
			}
		}
		df_image_release(surface);
	}

	o.source_dimensions = diagnostic.source_dimensions;
	o.over_budget = diagnostic.over_budget;
	return o;
}

static void psd_sweep_describe(const psd_outcome* o, df_array* out)
{
	char line[DF_LINE_CAP];
	const uint32_t crc = df_crc32c(buf_view(&o->rows));
	const int n = snprintf(line, sizeof line, "threw %s %dx%d %zu bytes %08x source %dx%d over budget %s\n",
	                       o->threw ? "true" : "false", o->dimensions.width, o->dimensions.height, o->rows.count, crc,
	                       o->source_dimensions.width, o->source_dimensions.height, o->over_budget ? "true" : "false");
	if (n > 0)
	{
		buf_append_bytes(out, line, (size_t)n);
	}
}

static void psd_packbits(const uint8_t* row, size_t n, df_array* out)
{
	size_t x = 0;
	while (x < n)
	{
		size_t same = 1;
		while (x + same < n && same < 128 && row[x + same] == row[x])
		{
			++same;
		}
		if (same >= 3)
		{
			buf_push(out, (uint8_t)(1 - (int32_t)same));
			buf_push(out, row[x]);
			x += same;
			continue;
		}
		size_t literal = 0;
		while (x + literal < n && literal < 128)
		{
			if (x + literal + 2 < n && row[x + literal] == row[x + literal + 1] &&
			    row[x + literal] == row[x + literal + 2])
			{
				break;
			}
			++literal;
		}
		buf_push(out, (uint8_t)(literal - 1));
		buf_append_bytes(out, row + x, literal);
		x += literal;
	}
}

static uint8_t lcg_next_u8(uint32_t* seed)
{
	*seed = *seed * UINT32_C(1664525) + UINT32_C(1013904223);
	return (uint8_t)(*seed >> 24);
}

static void psd_make(uint16_t mode, uint16_t depth, uint16_t channels, uint32_t width, uint32_t height, bool rle,
                     uint32_t table_length, uint32_t* seed, df_array* b)
{
	buf_append_be32(b, UINT32_C(0x38425053));
	buf_append_be16(b, 1);
	buf_append_zeros(b, 6);
	buf_append_be16(b, channels);
	buf_append_be32(b, height);
	buf_append_be32(b, width);
	buf_append_be16(b, depth);
	buf_append_be16(b, mode);
	buf_append_be32(b, table_length);
	for (uint32_t i = 0; i < table_length; ++i)
	{
		buf_push(b, lcg_next_u8(seed));
	}
	buf_append_be32(b, 0);
	buf_append_be32(b, 0);
	buf_append_be16(b, rle ? 1 : 0);

	const size_t row_bytes = depth == 1 ? (width + 7) / 8 : width;
	df_array runs;
	df_array_init(&runs, sizeof(df_array));
	uint8_t row_buf[256];

	for (uint32_t c = 0; c < channels; ++c)
	{
		for (uint32_t y = 0; y < height; ++y)
		{
			for (size_t x = 0; x < row_bytes; ++x)
			{
				const uint8_t v = lcg_next_u8(seed);
				row_buf[x] = (v & 3) == 0 ? 0x55 : lcg_next_u8(seed);
			}
			if (rle)
			{
				df_array* run = (df_array*)df_array_push(&runs);
				if (run != NULL)
				{
					buf_init(run);
					psd_packbits(row_buf, row_bytes, run);
				}
			}
			else
			{
				buf_append_bytes(b, row_buf, row_bytes);
			}
		}
	}

	for (size_t i = 0; i < runs.count; ++i)
	{
		const df_array* run = (const df_array*)df_array_at(&runs, i);
		buf_append_be16(b, (uint32_t)run->count);
	}
	for (size_t i = 0; i < runs.count; ++i)
	{
		df_array* run = (df_array*)df_array_at(&runs, i);
		buf_append_bytes(b, run->p, run->count);
		buf_free(run);
	}
	df_array_free(&runs);
}

static df_array g_sweep_dump;
static bool g_sweep_dump_active = false;
static bool g_sweep_dump_text = false;
static bool g_sweep_dump_full = false;

static void g_sweep_dump_init(void)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = scan_parity_env("DIFFRACTOR_SWEEP_DUMP", dd_slice_of(path_buf, sizeof path_buf));
	g_sweep_dump_active = path.len > 0;
	if (g_sweep_dump_active)
	{
		uint8_t text_buf[16];
		g_sweep_dump_text = scan_parity_env("DIFFRACTOR_SWEEP_DUMP_TEXT", dd_slice_of(text_buf, sizeof text_buf)).len >
		                    0;
		uint8_t full_buf[16];
		g_sweep_dump_full = scan_parity_env("DIFFRACTOR_SWEEP_DUMP_FULL", dd_slice_of(full_buf, sizeof full_buf)).len >
		                    0;
		buf_init(&g_sweep_dump);
	}
}

static void g_sweep_dump_add(const char* label, dd_view_u8 item_bytes)
{
	if (!g_sweep_dump_active)
	{
		return;
	}
	const uint32_t crc = df_crc32c(item_bytes);
	char line[DF_LINE_CAP];
	const int n = snprintf(line, sizeof line, "%s %08x\n", label, crc);
	if (n > 0)
	{
		buf_append_bytes(&g_sweep_dump, line, (size_t)n);
	}
	if (g_sweep_dump_text && item_bytes.len > 0)
	{
		buf_append_bytes(&g_sweep_dump, "  ", 2);
		buf_append_bytes(&g_sweep_dump, item_bytes.p, item_bytes.len);
		buf_append_bytes(&g_sweep_dump, "\n", 1);
	}
}

static void g_sweep_dump_flush(void)
{
	if (!g_sweep_dump_active)
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = scan_parity_env("DIFFRACTOR_SWEEP_DUMP", dd_slice_of(path_buf, sizeof path_buf));
	if (path.len > 0)
	{
		(void)df_test_write_file(path, buf_view(&g_sweep_dump));
	}
	buf_free(&g_sweep_dump);
	g_sweep_dump_active = false;
}

static bool sweep_dump_init(df_array* dump, bool* active)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = scan_parity_env("DIFFRACTOR_SWEEP_DUMP", dd_slice_of(path_buf, sizeof path_buf));
	*active = path.len > 0;
	if (*active)
	{
		buf_init(dump);
	}
	return *active;
}

static void sweep_dump_add(df_array* dump, bool active, const char* label, dd_view_u8 item_bytes)
{
	if (!active)
	{
		return;
	}
	const uint32_t crc = df_crc32c(item_bytes);
	char line[DF_LINE_CAP];
	const int n = snprintf(line, sizeof line, "%s %08x\n", label, crc);
	if (n > 0)
	{
		buf_append_bytes(dump, line, (size_t)n);
	}
}

static void sweep_dump_flush(df_array* dump, bool active)
{
	if (!active)
	{
		return;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = scan_parity_env("DIFFRACTOR_SWEEP_DUMP", dd_slice_of(path_buf, sizeof path_buf));
	if (path.len > 0)
	{
		(void)df_test_write_file(path, buf_view(dump));
	}
	buf_free(dump);
}

typedef struct sweep_entry
{
	df_array bytes;
	bool recorded;
} sweep_entry;

static void should_decode_psds_as_load_psd_did(dd_test* t)
{
	df_array files;
	df_array_init(&files, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &files);
	const size_t fixtures = files.count;
	scan_parity_add_extra_corpus(&files);

	df_array corpus;
	df_array_init(&corpus, sizeof(sweep_entry));

	for (size_t i = 0; i < files.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&files, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) == DD_OK && bytes.count >= 26 &&
		    lf_detect_image_format(buf_view(&bytes)) == LF_IMAGE_FORMAT_PSD)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				e->bytes = bytes;
				e->recorded = i < fixtures;
			}
			else
			{
				buf_free(&bytes);
			}
		}
		else
		{
			buf_free(&bytes);
		}
	}
	df_array_free(&files);

	const size_t real_files = corpus.count;

	typedef struct psd_synth
	{
		uint16_t mode;
		uint16_t depth;
		uint16_t channels;
		uint32_t table_length;
	} psd_synth;

	static const psd_synth synths[14] = {
		{0, 1, 1, 0}, {1, 8, 1, 0}, {2, 8, 1, 768}, {2, 8, 1, 300}, {3, 8, 3, 0}, {3, 8, 4, 0}, {3, 8, 5, 0},
		{4, 8, 4, 0}, {4, 8, 5, 0}, {7, 8, 2, 0},   {8, 8, 1, 40},  {9, 8, 3, 0}, {9, 8, 4, 0}, {5, 8, 3, 0},
	};

	uint32_t seed = 12345;
	for (size_t i = 0; i < 14; ++i)
	{
		for (int rle = 0; rle < 2; ++rle)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				buf_init(&e->bytes);
				psd_make(synths[i].mode, synths[i].depth, synths[i].channels, 37, 23, rle != 0, synths[i].table_length,
				         &seed, &e->bytes);
				e->recorded = synths[i].mode != 9;
			}
		}
	}

	/* Over the decode budget */
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			psd_make(3, 8, 3, 64, 1, false, 0, &seed, &e->bytes);
			const size_t fields[2] = {14, 18};
			for (size_t fi = 0; fi < 2; ++fi)
			{
				const size_t field = fields[fi];
				e->bytes.p[field + 0] = 0;
				e->bytes.p[field + 1] = 0;
				e->bytes.p[field + 2] = 30000 >> 8;
				e->bytes.p[field + 3] = 30000 & 0xFF;
			}
			e->bytes.count = 64;
			e->recorded = true;
		}
	}

	int32_t decodes = 0;
	int32_t decoded = 0;
	int32_t recorded_outcomes = 0;
	df_array record;
	buf_init(&record);
	df_array dump;
	bool dump_active = false;
	sweep_dump_init(&dump, &dump_active);

	for (size_t i = 0; i < corpus.count; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_at(&corpus, i);
		{
			decodes += 1;
			psd_outcome o = psd_sweep_run(buf_view(&e->bytes));
			if (o.rows.count > 0)
			{
				decoded += 1;
			}
			if (e->recorded)
			{
				const size_t before = record.count;
				psd_sweep_describe(&o, &record);
				char lbl[64];
				(void)snprintf(lbl, sizeof lbl, "#%zu whole", i);
				sweep_dump_add(&dump, dump_active, lbl, dd_view_u8_make(record.p + before, record.count - before));
				recorded_outcomes += 1;
			}
			buf_free(&o.rows);
		}

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(e->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			decodes += 1;
			psd_outcome o = psd_sweep_run(dd_view_u8_make(e->bytes.p, cuts[c]));
			if (o.rows.count > 0)
			{
				decoded += 1;
			}
			if (e->recorded)
			{
				const size_t before = record.count;
				psd_sweep_describe(&o, &record);
				char lbl[64];
				(void)snprintf(lbl, sizeof lbl, "#%zu cut %zu", i, cuts[c]);
				sweep_dump_add(&dump, dump_active, lbl, dd_view_u8_make(record.p + before, record.count - before));
				recorded_outcomes += 1;
			}
			buf_free(&o.rows);
		}

		if (e->bytes.count > 16)
		{
			for (uint64_t k = 0; k < 48; ++k)
			{
				const size_t at = scan_parity_corruption_position(k, e->bytes.count);
				const uint8_t original = e->bytes.p[at];
				e->bytes.p[at] = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
				if (e->bytes.p[at] != original)
				{
					decodes += 1;
					psd_outcome o = psd_sweep_run(buf_view(&e->bytes));
					if (o.rows.count > 0)
					{
						decoded += 1;
					}
					if (e->recorded)
					{
						const size_t before = record.count;
						psd_sweep_describe(&o, &record);
						char lbl[64];
						(void)snprintf(lbl, sizeof lbl, "#%zu corrupt %" PRIu64 "@%zu", i, k, at);
						sweep_dump_add(&dump, dump_active, lbl,
						               dd_view_u8_make(record.p + before, record.count - before));
						recorded_outcomes += 1;
					}
					buf_free(&o.rows);
				}
				e->bytes.p[at] = original;
			}
		}

		buf_free(&e->bytes);
	}
	sweep_dump_flush(&dump, dump_active);
	df_array_free(&corpus);

	const uint32_t checksum = df_crc32c(buf_view(&record));
	char log_msg[DF_LINE_CAP];
	(void)snprintf(log_msg, sizeof log_msg,
	               "%zu files (%zu real), %d decodes, %d decoded; record %08x over %d outcomes", real_files + 29,
	               real_files, decodes, decoded, checksum, recorded_outcomes);
	df_log(df_cs("should_decode_psds_as_load_psd_did"), df_cs(log_msg));
	buf_free(&record);

	df_expect_bool_eq(t, true, real_files >= 1, "the fixtures hold a PSD", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, decoded > 500, "most of what is decoded decodes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1729, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	char exp_hex[16];
	char got_hex[16];
	/* Compared with the original 8f0d9d10 sweep: preflight rejects 430 invalid inputs before
	   reporting dimensions and seven cuts missing the second plane of the multichannel image. */
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x212de962));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "PSD pixels and early rejection diagnostics match the reference sweep", __FILE__, __LINE__);
}

/* ---- JPEG sweep ---------------------------------------------------------------------------------------------- */

typedef struct jpeg_outcome
{
	bool decoded;
	bool yuv;
	ld_size dimensions;
	int32_t format;
	int32_t orientation;
	int32_t color_space;
	df_array pixels; /* uint8_t */
} jpeg_outcome;

typedef struct jpeg_request
{
	ld_size target;
	bool yuv;
	df_decode_intent intent;
} jpeg_request;

static jpeg_outcome jpeg_sweep_run(df_files* ff, dd_view_u8 data, ld_size target, bool yuv, df_decode_intent intent)
{
	jpeg_outcome o;
	memset(&o, 0, sizeof o);
	buf_init(&o.pixels);

	df_image* surface = df_files_test_decode_jpeg(ff, data, target, yuv, intent, &o.yuv);
	o.decoded = surface != NULL && surface->pixels.width > 0 && surface->pixels.height > 0;
	if (o.decoded)
	{
		o.dimensions = (ld_size){surface->pixels.width, surface->pixels.height};
		o.format = scan_parity_recorded_format(surface->pixels.format);
		o.orientation = (int32_t)surface->orientation;
		o.color_space = (surface->pixels.format == DD_PIXEL_NV12) ? (surface->limited_range ? 0 : 1) : 0;

		const bool nv12 = surface->pixels.format == DD_PIXEL_NV12;
		const size_t row_bytes = (size_t)o.dimensions.width * (nv12 ? 1 : 4);
		const size_t rows = (size_t)o.dimensions.height * (nv12 ? 3 : 2) / 2;
		(void)df_array_reserve(&o.pixels, row_bytes * rows);
		for (size_t y = 0; y < rows; ++y)
		{
			const uint8_t* row = surface->pixels.pixels + y * (size_t)surface->pixels.stride;
			buf_append_bytes(&o.pixels, row, row_bytes);
		}
	}
	if (surface != NULL)
	{
		df_image_release(surface);
	}
	return o;
}

static void jpeg_sweep_describe_shape(const jpeg_outcome* o, df_array* out)
{
	char line[DF_LINE_CAP];
	const int n = snprintf(line, sizeof line, "decoded %s yuv %s %dx%d format %d orientation %d colour %d %zu bytes",
	                       o->decoded ? "true" : "false", o->yuv ? "true" : "false", o->dimensions.width,
	                       o->dimensions.height, o->format, o->orientation, o->color_space, o->pixels.count);
	if (n > 0)
	{
		buf_append_bytes(out, line, (size_t)n);
	}
}

static void jpeg_sweep_describe(const jpeg_outcome* o, df_array* out)
{
	jpeg_sweep_describe_shape(o, out);
	char tail[32];
	const int n = snprintf(tail, sizeof tail, " %08x", df_crc32c(buf_view(&o->pixels)));
	if (n > 0)
	{
		buf_append_bytes(out, tail, (size_t)n);
	}
}

static void should_decode_jpegs_as_jpeg_decoder_x_did(dd_test* t)
{
	df_array files_found;
	df_array_init(&files_found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &files_found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &files_found);
	const size_t fixtures = files_found.count;
	scan_parity_add_extra_corpus(&files_found);

	df_array corpus;
	df_array_init(&corpus, sizeof(sweep_entry));
	for (size_t i = 0; i < files_found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&files_found, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) == DD_OK && bytes.count >= 64 &&
		    lf_detect_image_format(buf_view(&bytes)) == LF_IMAGE_FORMAT_JPEG)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				e->bytes = bytes;
				e->recorded = i < fixtures;
			}
			else
			{
				buf_free(&bytes);
			}
		}
		else
		{
			buf_free(&bytes);
		}
	}
	df_array_free(&files_found);

	static const jpeg_request whole_requests[6] = {
		{{0, 0}, false, DF_DECODE_INTENT_DISPLAY},       {{0, 0}, true, DF_DECODE_INTENT_DISPLAY},
		{{256, 256}, false, DF_DECODE_INTENT_THUMBNAIL}, {{256, 256}, true, DF_DECODE_INTENT_THUMBNAIL},
		{{700, 500}, false, DF_DECODE_INTENT_DISPLAY},   {{320, 240}, true, DF_DECODE_INTENT_DISPLAY},
	};
	static const jpeg_request part_requests[3] = {
		{{256, 256}, false, DF_DECODE_INTENT_THUMBNAIL},
		{{256, 256}, true, DF_DECODE_INTENT_THUMBNAIL},
		{{0, 0}, false, DF_DECODE_INTENT_DISPLAY},
	};

	df_files ff;
	df_files_init(&ff);
	int32_t recorded_files = 0;
	int32_t recorded_outcomes = 0;
	df_array record;
	df_array shape_record;
	buf_init(&record);
	buf_init(&shape_record);

	g_sweep_dump_init();
	for (size_t i = 0; i < corpus.count; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_at(&corpus, i);
		if (e->recorded)
		{
			recorded_files += 1;
		}

		for (size_t r = 0; r < 6; ++r)
		{
			jpeg_outcome o = jpeg_sweep_run(&ff, buf_view(&e->bytes), whole_requests[r].target, whole_requests[r].yuv,
			                                whole_requests[r].intent);
			if (e->recorded)
			{
				const size_t before = record.count;
				const size_t s_before = shape_record.count;
				jpeg_sweep_describe(&o, &record);
				buf_append_bytes(&shape_record, record.p + before, record.count - before);
				buf_push(&record, '\n');
				buf_push(&shape_record, '\n');
				if (g_sweep_dump_active)
				{
					char lbl[64];
					(void)snprintf(lbl, sizeof lbl, "#%zu whole r%zu", i, r);
					g_sweep_dump_add(lbl, dd_view_u8_make(shape_record.p + s_before, shape_record.count - s_before));
				}
				recorded_outcomes += 1;
			}
			buf_free(&o.pixels);
		}

		const size_t part_count = e->bytes.count < 300 * 1024 ? 3 : 2;
		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(e->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			for (size_t r = 0; r < part_count; ++r)
			{
				jpeg_outcome o = jpeg_sweep_run(&ff, dd_view_u8_make(e->bytes.p, cuts[c]), part_requests[r].target,
				                                part_requests[r].yuv, part_requests[r].intent);
				if (e->recorded)
				{
					const size_t before = record.count;
					jpeg_sweep_describe(&o, &record);
					buf_push(&record, '\n');
					const size_t s_before = shape_record.count;
					jpeg_sweep_describe_shape(&o, &shape_record);
					buf_push(&shape_record, '\n');
					if (g_sweep_dump_active)
					{
						char lbl[64];
						(void)snprintf(lbl, sizeof lbl, "#%zu cut%zu r%zu", i, cuts[c], r);
						const dd_view_u8 view = g_sweep_dump_full
						                            ? dd_view_u8_make(record.p + before, record.count - before)
						                            : dd_view_u8_make(shape_record.p + s_before,
						                                              shape_record.count - s_before);
						g_sweep_dump_add(lbl, view);
					}
					recorded_outcomes += 1;
				}
				buf_free(&o.pixels);
			}
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, e->bytes.count);
			const uint8_t original = e->bytes.p[at];
			e->bytes.p[at] = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
			if (e->bytes.p[at] != original)
			{
				for (size_t r = 0; r < part_count; ++r)
				{
					jpeg_outcome o = jpeg_sweep_run(&ff, buf_view(&e->bytes), part_requests[r].target,
					                                part_requests[r].yuv, part_requests[r].intent);
					if (e->recorded)
					{
						const size_t before = record.count;
						jpeg_sweep_describe(&o, &record);
						buf_push(&record, '\n');
						const size_t s_before = shape_record.count;
						jpeg_sweep_describe_shape(&o, &shape_record);
						buf_push(&shape_record, '\n');
						if (g_sweep_dump_active)
						{
							char lbl[64];
							(void)snprintf(lbl, sizeof lbl, "#%zu c%" PRIu64 " r%zu", i, k, r);
							const dd_view_u8 view = g_sweep_dump_full
							                            ? dd_view_u8_make(record.p + before, record.count - before)
							                            : dd_view_u8_make(shape_record.p + s_before,
							                                              shape_record.count - s_before);
							g_sweep_dump_add(lbl, view);
						}
						recorded_outcomes += 1;
					}
					buf_free(&o.pixels);
				}
			}
			e->bytes.p[at] = original;
		}

		buf_free(&e->bytes);
	}
	g_sweep_dump_flush();
	df_array_free(&corpus);
	df_files_free(&ff);

	const uint32_t checksum = df_crc32c(buf_view(&record));
	const uint32_t shape_checksum = df_crc32c(buf_view(&shape_record));
	buf_free(&record);
	buf_free(&shape_record);

	df_expect_bool_eq(t, true, recorded_files >= 10, "the fixtures hold JPEGs", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4642, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	/* The C++ record, except that libfiles reads IMG_0096.JPG's invalid EXIF orientation 0 as upright. */
	char exp_shape[16];
	char got_shape[16];
	(void)snprintf(exp_shape, sizeof exp_shape, "%08x", UINT32_C(0xad96c0a8));
	(void)snprintf(got_shape, sizeof got_shape, "%08x", shape_checksum);
	df_expect_text_ieq(t, df_cs(exp_shape), df_cs(got_shape),
	                   "every outcome decodes to the shape it did, and every whole file to its pixels", __FILE__,
	                   __LINE__);

	/* x86 and ARM can reconstruct different pixels from incomplete JPEGs, even when whole files match exactly. */
	if (sys_environment_facts_now().process == SYS_ARCH_X64)
	{
		char exp_hex[16];
		char got_hex[16];
		(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x00e3b029));
		(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
		df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
		                   "every outcome is the one jpeg_decoder_x had before it moved to libfiles", __FILE__,
		                   __LINE__);
	}
}

/* ---- EXIF read sweep ----------------------------------------------------------------------------------------- */

static void fmt_f32_bits(float v, char out[16])
{
	uint32_t u = 0;
	memcpy(&u, &v, sizeof u);
	(void)snprintf(out, 16, "%08x", u);
}

static void fmt_f64_bits(double v, char out[24])
{
	uint64_t u = 0;
	memcpy(&u, &v, sizeof u);
	(void)snprintf(out, 24, "%016" PRIx64, u);
}

static void buf_append_quoted(df_array* out, const char* prefix, dd_string s)
{
	buf_append_cstr(out, prefix);
	buf_push(out, '\'');
	buf_append_str(out, s);
	buf_push(out, '\'');
}

static void exif_sweep_describe(const df_item_metadata* md, const lf_exif_metadata* exif, df_array* out)
{
	df_tag_set ts;
	df_tag_set_init(&ts);
	(void)df_tag_set_parse(&ts, df_interned_text(md->tags));
	(void)df_tag_set_make_unique(&ts);
	uint8_t tags_buf[DF_MESSAGE_CAP];
	const dd_string settled = df_tag_set_to_string(&ts, df_cs(" "), true, dd_slice_of(tags_buf, sizeof tags_buf));
	df_tag_set_free(&ts);

	char bf[16], be[16], bfl[16], ba[16], bs[16], blat[24], blon[24];
	fmt_f32_bits(md->f_number, bf);
	fmt_f32_bits(md->exposure_time, be);
	fmt_f32_bits(md->focal_length, bfl);
	fmt_f32_bits(md->altitude, ba);
	fmt_f32_bits(df_item_details_of(md)->gps_speed, bs);
	fmt_f64_bits(md->coordinate.latitude, blat);
	fmt_f64_bits(md->coordinate.longitude, blon);

	char num_buf[256];
	int n = snprintf(num_buf, sizeof num_buf, "orientation %d", (int)md->orientation);
	if (n > 0)
	{
		buf_append_bytes(out, num_buf, (size_t)n);
	}
	buf_append_quoted(out, " make ", df_interned_text(md->camera_manufacturer));
	buf_append_quoted(out, " model ", df_interned_text(md->camera_model));
	buf_append_quoted(out, " lens ", df_interned_text(md->lens));
	buf_append_quoted(out, " encoder ", df_interned_text(df_item_details_of(md)->encoder));
	buf_append_quoted(out, " artist ", df_interned_text(df_item_details_of(md)->artist));
	buf_append_quoted(out, " copyright ", df_interned_text(df_item_details_of(md)->copyright_notice));
	buf_append_quoted(out, " description ", df_interned_text(md->description));
	buf_append_quoted(out, " comment ", df_interned_text(df_item_details_of(md)->comment));
	buf_append_quoted(out, " title ", df_interned_text(md->title));
	buf_append_quoted(out, " tags ", settled);

	n = snprintf(num_buf, sizeof num_buf,
	             " f %s exposure %s focal %s focal35 %" PRIu32 " iso %" PRIu32 " rating %d altitude %s speed %s "
	             "coordinate %s %s %s",
	             bf, be, bfl, (uint32_t)md->focal_length_35mm_equivalent, (uint32_t)md->iso_speed, (int)md->rating, ba,
	             bs, df_gps_is_valid(md->coordinate) ? "true" : "false", blat, blon);
	if (n > 0)
	{
		buf_append_bytes(out, num_buf, (size_t)n);
	}

	const struct
	{
		const char* name;
		lf_exif_date d;
	} dates[3] = {
		{"modified", exif->data.modified},
		{"original", exif->data.original},
		{"digitized", exif->data.digitized},
	};
	for (size_t i = 0; i < 3; ++i)
	{
		const dd_string dt = dd_block_string(&exif->block, dates[i].d.text);
		const dd_string dof = dd_block_string(&exif->block, dates[i].d.offset);
		const dd_string dss = dd_block_string(&exif->block, dates[i].d.sub_second);
		buf_push(out, ' ');
		buf_append_cstr(out, dates[i].name);
		buf_append_quoted(out, " ", dt);
		buf_append_quoted(out, " ", dof);
		buf_append_quoted(out, " ", dss);
	}

	const dd_string gps_d = dd_block_string(&exif->block, exif->data.gps_date);
	buf_append_quoted(out, " gps ", gps_d);

	if (exif->data.has_gps_time)
	{
		char gt0[24], gt1[24], gt2[24];
		fmt_f64_bits(exif->data.gps_time[0], gt0);
		fmt_f64_bits(exif->data.gps_time[1], gt1);
		fmt_f64_bits(exif->data.gps_time[2], gt2);
		n = snprintf(num_buf, sizeof num_buf, " %s %s %s", gt0, gt1, gt2);
		if (n > 0)
		{
			buf_append_bytes(out, num_buf, (size_t)n);
		}
	}
	buf_push(out, '\n');
}

static void exif_sweep_read_one(dd_view_u8 bytes, bool recorded, int32_t* readings, int32_t* recorded_outcomes,
                                df_array* record)
{
	*readings += 1;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);

	dd_pack exif_pack;
	memset(&exif_pack, 0, sizeof exif_pack);
	exif_pack.alloc = df_alloc();
	const lf_exif_metadata* exif = NULL;
	(void)lf_read_exif(bytes, &scratch, &exif_pack, &exif, NULL);

	dd_pack prop_pack;
	memset(&prop_pack, 0, sizeof prop_pack);
	prop_pack.alloc = df_alloc();
	const lf_properties_result* props = NULL;
	if (exif != NULL)
	{
		(void)lf_properties_from_exif(exif, &scratch, &prop_pack, &props, NULL);
	}

	df_item_metadata md = df_item_metadata_empty();
	if (props != NULL)
	{
		df_apply_properties(&md, &props->block, &props->values);
	}

	if (recorded && exif != NULL)
	{
		exif_sweep_describe(&md, exif, record);
		*recorded_outcomes += 1;
	}

	if (props != NULL && prop_pack.allocated)
	{
		dd_block_free(&props->block, df_alloc());
	}
	if (exif != NULL && exif_pack.allocated)
	{
		dd_block_free(&exif->block, df_alloc());
	}
	dd_arena_free(&scratch);
}

static void should_read_exif_as_diffractors_parser_did(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);
	const size_t fixtures = found.count;
	scan_parity_add_extra_corpus(&found);

	df_files ff;
	df_files_init(&ff);
	df_array blocks;
	df_array_init(&blocks, sizeof(sweep_entry));

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_file_scan_result info = df_ff_scan_file(&ff, path, df_string_empty());
		const dd_view_u8 exif = df_file_scan_result_exif_bytes(&info);
		if (exif.len > 16)
		{
			sweep_entry* b = (sweep_entry*)df_array_push(&blocks);
			if (b != NULL)
			{
				buf_init(&b->bytes);
				buf_append_bytes(&b->bytes, exif.p, exif.len);
				b->recorded = i < fixtures;
			}
		}
		df_file_scan_result_free(&info);
	}
	df_files_free(&ff);
	df_array_free(&found);

	int32_t readings = 0;
	int32_t recorded_blocks = 0;
	int32_t recorded_outcomes = 0;
	df_array record;
	buf_init(&record);

	for (size_t bi = 0; bi < blocks.count; ++bi)
	{
		sweep_entry* b = (sweep_entry*)df_array_at(&blocks, bi);
		if (b->recorded)
		{
			recorded_blocks += 1;
		}
		exif_sweep_read_one(buf_view(&b->bytes), b->recorded, &readings, &recorded_outcomes, &record);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(b->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			exif_sweep_read_one(dd_view_u8_make(b->bytes.p, cuts[c]), b->recorded, &readings, &recorded_outcomes,
			                    &record);
		}

		const size_t limit = b->bytes.count < 512 ? b->bytes.count : 512;
		for (size_t at = 0; at < limit; ++at)
		{
			const uint8_t original = b->bytes.p[at];
			uint8_t vals[18];
			vals[0] = 0xFF;
			vals[1] = (uint8_t)(original ^ 0xFF);
			vals[2] = (uint8_t)(original + 1);
			vals[3] = (uint8_t)(original - 1);
			for (uint8_t v = 0; v <= 13; ++v)
			{
				vals[4 + v] = v;
			}
			/* sort + unique */
			for (size_t i = 1; i < 18; ++i)
			{
				const uint8_t key = vals[i];
				size_t j = i;
				while (j > 0 && vals[j - 1] > key)
				{
					vals[j] = vals[j - 1];
					--j;
				}
				vals[j] = key;
			}
			for (size_t i = 0; i < 18; ++i)
			{
				if (i > 0 && vals[i] == vals[i - 1])
				{
					continue;
				}
				if (vals[i] == original)
				{
					continue;
				}
				b->bytes.p[at] = vals[i];
				exif_sweep_read_one(buf_view(&b->bytes), b->recorded, &readings, &recorded_outcomes, &record);
				b->bytes.p[at] = original;
			}
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, b->bytes.count);
			const uint8_t original = b->bytes.p[at];
			const uint8_t val = (uint8_t)(original ^ 0x5A);
			if (val != original)
			{
				b->bytes.p[at] = val;
				exif_sweep_read_one(buf_view(&b->bytes), b->recorded, &readings, &recorded_outcomes, &record);
				b->bytes.p[at] = original;
			}
		}

		buf_free(&b->bytes);
	}
	df_array_free(&blocks);

	const uint32_t checksum = df_crc32c(buf_view(&record));
	uint8_t dump_buf[DF_PATH_CAP];
	const dd_string dump = scan_parity_env("DIFFRACTOR_EXIF_RECORD", dd_slice_of(dump_buf, sizeof dump_buf));
	if (dump.len > 0)
	{
		(void)df_test_write_file(dump, buf_view(&record));
	}
	buf_free(&record);

	df_expect_bool_eq(t, true, recorded_blocks >= 10, "the fixtures carry EXIF", __FILE__, __LINE__);
	df_expect_i32_eq(t, 154036, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__,
	                 __LINE__);

	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x31e366e5));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "every reading is the one Diffractor's parser made before it moved to libfiles", __FILE__,
	                   __LINE__);
}

static size_t lcg_pick(uint32_t* state, size_t n)
{
	*state = *state * UINT32_C(1664525) + UINT32_C(1013904223);
	return (size_t)((*state >> 8) % (uint32_t)n);
}

static void should_write_exif_as_libexif_did(dd_test* t)
{
	static const float f_numbers[9] = {0.0f, 1.4f, 2.8f, 0.95f, 22.0f, 5.6f, 1e-6f, 5e5f, 3.333333f};
	static const float exposures[9] = {0.0f, 1.0f / 8000.0f, 1.0f / 60.0f, 0.3f, 1.0f, 2.5f, 30.0f, 1e-12f, 0.999f};
	static const uint16_t isos[4] = {0, 100, 3200, 65535};
	static const float focals[6] = {0.0f, 4.25f, 50.0f, 600.0f, 18.5f, 1e-7f};
	static const uint16_t focal35s[3] = {0, 26, 105};
	static const dd_orientation orientations[4] = {
		DD_ORIENTATION_NONE,
		DD_ORIENTATION_TOP_LEFT,
		DD_ORIENTATION_RIGHT_TOP,
		DD_ORIENTATION_LEFT_BOTTOM,
	};
	static const char* const date_texts[4] = {"", "2024:05:06 07:08:09", "1999:12:31 23:59:59", "2038:01:19 03:14:08"};

	char x301[302];
	memset(x301, 'x', 301);
	x301[301] = 0;
	char y4000[4001];
	memset(y4000, 'y', 4000);
	y4000[4000] = 0;

	const char* const texts[11] = {
		"",
		"A",
		"LG",
		"Sony",
		"Canon",
		"NIKON CORPORATION",
		("\xC3\x9cn\xC3\xaf"
	     "c\xC3\xb6"
	     "d\xC3\xa9 \xE2\x9C\x93"),
		x301,
		"odd",
		"  padded  ",
		y4000,
	};

	uint32_t state = UINT32_C(0x2545F491);
	int32_t items = 0;
	df_array record;
	buf_init(&record);
	df_array dump;
	bool dump_active = false;
	sweep_dump_init(&dump, &dump_active);

	{
		const df_item_metadata empty_md = df_item_metadata_empty();
		df_array block;
		buf_init(&block);
		(void)df_metadata_exif_make(&empty_md, &block, NULL);
		buf_append_bytes(&record, block.p, block.count);
		buf_free(&block);
		items += 1;
	}

	for (int32_t i = 0; i < 6000; ++i)
	{
		df_item_metadata md = df_item_metadata_empty();
		md.orientation = orientations[lcg_pick(&state, 4)];
		md.f_number = f_numbers[lcg_pick(&state, 9)];
		md.exposure_time = exposures[lcg_pick(&state, 9)];
		md.iso_speed = isos[lcg_pick(&state, 4)];
		md.focal_length = focals[lcg_pick(&state, 6)];
		md.focal_length_35mm_equivalent = focal35s[lcg_pick(&state, 3)];
		md.camera_manufacturer = df_interned_of(df_cs(texts[lcg_pick(&state, 11)]));
		md.camera_model = df_interned_of(df_cs(texts[lcg_pick(&state, 11)]));
		df_test_set_detail(&md, artist, df_interned_of(df_cs(texts[lcg_pick(&state, 11)])));
		md.lens = df_interned_of(df_cs(texts[lcg_pick(&state, 11)]));
		df_test_set_detail(&md, copyright_notice, df_interned_of(df_cs(texts[lcg_pick(&state, 11)])));
		md.description = df_interned_of(df_cs(texts[lcg_pick(&state, 11)]));
		df_test_set_detail(&md, comment, df_interned_of(df_cs(texts[lcg_pick(&state, 11)])));

		const dd_string dt1 = df_cs(date_texts[lcg_pick(&state, 4)]);
		txt_date d1 = {0};
		if (dt1.len > 0 && txt_date_parse_exif(&d1, dt1, txt_words_english()) &&
		    df_date_is_valid((int64_t)d1.intervals))
		{
			df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, (int64_t)d1.intervals, DF_DATE_PACK_NO_OFFSET);
		}
		const dd_string dt2 = df_cs(date_texts[lcg_pick(&state, 4)]);
		txt_date d2 = {0};
		if (dt2.len > 0 && txt_date_parse_exif(&d2, dt2, txt_words_english()) &&
		    df_date_is_valid((int64_t)d2.intervals))
		{
			df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_DATETIME, (int64_t)d2.intervals, DF_DATE_PACK_NO_OFFSET);
		}
		const dd_string dt3 = df_cs(date_texts[lcg_pick(&state, 4)]);
		txt_date d3 = {0};
		if (dt3.len > 0 && txt_date_parse_exif(&d3, dt3, txt_words_english()) &&
		    df_date_is_valid((int64_t)d3.intervals))
		{
			df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_DIGITIZED, (int64_t)d3.intervals, DF_DATE_PACK_NO_OFFSET);
		}

		df_array block;
		buf_init(&block);
		(void)df_metadata_exif_make(&md, &block, NULL);
		buf_append_bytes(&record, block.p, block.count);
		items += 1;
		char lbl[32];
		(void)snprintf(lbl, sizeof lbl, "%d", items);
		sweep_dump_add(&dump, dump_active, lbl, buf_view(&block));
		buf_free(&block);
	}
	sweep_dump_flush(&dump, dump_active);

	const uint32_t checksum = df_crc32c(buf_view(&record));
	buf_free(&record);

	df_expect_i32_eq(t, 6001, items, "the sweep is the one the record was taken over", __FILE__, __LINE__);
	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0xc29fc1f1));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex), "every block is the one libexif wrote", __FILE__, __LINE__);
}

static bool is_set_by_turn(dd_string id)
{
	static const char* const ids[6] = {"exif.0.0112", "exif.1.0112", "exif.2.a002",
	                                   "exif.2.a003", "exif.4.1001", "exif.4.1002"};
	for (size_t i = 0; i < 6; ++i)
	{
		if (dd_string_eq(id, df_cs(ids[i])))
		{
			return true;
		}
	}
	return false;
}

static const df_metadata_kv* find_kv_by_id(const df_metadata_kv_list* list, dd_string id)
{
	for (size_t i = 0; i < list->items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&list->items, i);
		if (dd_string_eq(r->id, id))
		{
			return r;
		}
	}
	return NULL;
}

#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif

DF_TEST_NOINLINE static dd_string format_kv_sig(const df_metadata_kv* r, dd_slice_u8 out)
{
	char tmp[DF_MESSAGE_CAP];
	const int n = snprintf(tmp, sizeof tmp, "%.*s|%.*s|%.*s", (int)r->key.len, (const char*)r->key.p, (int)r->value.len,
	                       (const char*)r->value.p, (int)r->shape.len, (const char*)r->shape.p);
	if (n <= 0)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)tmp, (size_t)n));
}

static void should_turn_exif_without_rewriting_it(dd_test* t)
{
	struct
	{
		uint8_t paths[2][DF_PATH_CAP];
		uint8_t signature[DF_MESSAGE_CAP];
		uint8_t isig_buf[DF_MESSAGE_CAP];
	}* exif_buffers = dd_alloc(t->alloc, sizeof *exif_buffers);
	if (!DD_EXPECT(t, exif_buffers != NULL))
	{
		return;
	}

	df_array found;
	df_array_init(&found, sizeof(dd_string));
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(exif_buffers->paths[0], sizeof exif_buffers->paths[0])),
	                       &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(exif_buffers->paths[1], sizeof exif_buffers->paths[1])),
	                       &found);

	df_files ff;
	df_files_init(&ff);
	int32_t blocks = 0;
	int32_t with_maker_note = 0;

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_file_scan_result info = df_ff_scan_file(&ff, path, df_string_empty());
		const dd_view_u8 exif = df_file_scan_result_exif_bytes(&info);
		if (exif.len <= 16)
		{
			df_file_scan_result_free(&info);
			continue;
		}

		df_array block;
		buf_init(&block);
		if (!df_is_exif_signature(exif))
		{
			buf_append_bytes(&block, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
		}
		buf_append_bytes(&block, exif.p, exif.len);
		df_file_scan_result_free(&info);
		blocks += 1;

		const dd_string name = path_name_part(path);
		df_array turned;
		buf_init(&turned);
		(void)df_metadata_exif_fix_dims(buf_view(&block), 640, 480, &turned);

		char msg[DF_LINE_CAP];
		(void)snprintf(msg, sizeof msg, "%.*s: the block keeps its size", (int)name.len, (const char*)name.p);
		df_expect_size_eq(t, block.count, turned.count, msg, __FILE__, __LINE__);

		size_t changed = 0;
		const size_t min_len = block.count < turned.count ? block.count : turned.count;
		for (size_t j = 0; j < min_len; ++j)
		{
			if (block.p[j] != turned.p[j])
			{
				changed += 1;
			}
		}
		(void)snprintf(msg, sizeof msg, "%.*s: only the turn's numbers change", (int)name.len, (const char*)name.p);
		df_expect_bool_eq(t, true, changed <= 20, msg, __FILE__, __LINE__);

		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 16384);
		dd_pack p1, p2;
		memset(&p1, 0, sizeof p1);
		memset(&p2, 0, sizeof p2);
		p1.alloc = df_alloc();
		p2.alloc = df_alloc();
		const lf_exif_metadata* em_before = NULL;
		const lf_exif_metadata* em_after = NULL;
		(void)lf_read_exif(dd_view_u8_make(block.p + sizeof DF_EXIF_SIGNATURE, block.count - sizeof DF_EXIF_SIGNATURE),
		                   &scratch, &p1, &em_before, NULL);
		(void)lf_read_exif(dd_view_u8_make(turned.p + sizeof DF_EXIF_SIGNATURE,
		                                   turned.count - sizeof DF_EXIF_SIGNATURE),
		                   &scratch, &p2, &em_after, NULL);
		if (em_before != NULL && em_before->data.has_orientation && em_after != NULL)
		{
			(void)snprintf(msg, sizeof msg, "%.*s: upright", (int)name.len, (const char*)name.p);
			df_expect_i32_eq(t, 1, (int32_t)em_after->data.orientation, msg, __FILE__, __LINE__);
		}
		if (em_before != NULL && p1.allocated)
		{
			dd_block_free(&em_before->block, df_alloc());
		}
		if (em_after != NULL && p2.allocated)
		{
			dd_block_free(&em_after->block, df_alloc());
		}
		dd_arena_free(&scratch);

		df_metadata_kv_list was_kv, is_kv;
		df_metadata_kv_list_init(&was_kv);
		df_metadata_kv_list_init(&is_kv);
		(void)df_metadata_exif_to_info(buf_view(&block), &was_kv, NULL);
		(void)df_metadata_exif_to_info(buf_view(&turned), &is_kv, NULL);

		for (size_t wi = 0; wi < was_kv.items.count; ++wi)
		{
			const df_metadata_kv* wr = (const df_metadata_kv*)df_array_at(&was_kv.items, wi);
			if (is_set_by_turn(wr->id) || txt_str_starts(wr->id, df_cs("exif.derived")))
			{
				continue;
			}
			/* C++ builds a std::map<id, text>, so duplicate ids keep the last entry. */
			bool has_later = false;
			for (size_t wk = wi + 1; wk < was_kv.items.count; ++wk)
			{
				const df_metadata_kv* later = (const df_metadata_kv*)df_array_at(&was_kv.items, wk);
				if (dd_string_eq(later->id, wr->id))
				{
					has_later = true;
					break;
				}
			}
			if (has_later)
			{
				continue;
			}
			const dd_string wsig = format_kv_sig(wr,
			                                     dd_slice_of(exif_buffers->signature, sizeof exif_buffers->signature));
			const df_metadata_kv* ir = NULL;
			for (size_t ik = 0; ik < is_kv.items.count; ++ik)
			{
				const df_metadata_kv* cand = (const df_metadata_kv*)df_array_at(&is_kv.items, ik);
				if (dd_string_eq(cand->id, wr->id))
				{
					ir = cand;
				}
			}
			const dd_string isig = ir != NULL ? format_kv_sig(ir, dd_slice_of(exif_buffers->isig_buf,
			                                                                  sizeof exif_buffers->isig_buf))
			                                  : df_cs("(absent)");
			(void)snprintf(msg, sizeof msg, "%.*s: %.*s", (int)name.len, (const char*)name.p, (int)wr->id.len,
			               (const char*)wr->id.p);
			df_expect_text_eq(t, wsig, isig, msg, __FILE__, __LINE__);
		}

		const df_metadata_kv* a002 = find_kv_by_id(&is_kv, df_cs("exif.2.a002"));
		if (a002 != NULL)
		{
			const dd_string sig = format_kv_sig(a002,
			                                    dd_slice_of(exif_buffers->signature, sizeof exif_buffers->signature));
			if (txt_contains(sig, df_cs("|Long x1,")) || txt_contains(sig, df_cs("|Short x1,")))
			{
				(void)snprintf(msg, sizeof msg, "%.*s: the turned width", (int)name.len, (const char*)name.p);
				df_expect_bool_eq(t, true, txt_contains(sig, df_cs("|640|")), msg, __FILE__, __LINE__);
			}
		}

		if (find_kv_by_id(&was_kv, df_cs("exif.2.927c")) != NULL)
		{
			with_maker_note += 1;
		}

		df_metadata_kv_list_free(&was_kv);
		df_metadata_kv_list_free(&is_kv);
		buf_free(&turned);
		buf_free(&block);
	}

	df_files_free(&ff);
	df_array_free(&found);

	df_expect_bool_eq(t, true, blocks >= 20, "the fixtures carry EXIF", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, with_maker_note >= 10, "and maker notes", __FILE__, __LINE__);
	dd_free(t->alloc, exif_buffers, sizeof *exif_buffers);
}

/* ---- EXIF listing sweep -------------------------------------------------------------------------------------- */

static void exif_listing_describe(const df_metadata_kv_list* rows, df_array* out)
{
	char line[256];
	for (size_t i = 0; i < rows->items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&rows->items, i);
		buf_append_str(out, r->id);
		buf_push(out, '|');
		buf_append_str(out, r->key);
		buf_push(out, '|');
		buf_append_str(out, r->value);
		buf_push(out, '|');
		buf_append_str(out, r->shape);
		int n = snprintf(line, sizeof line, "|%d|%c%c%c", (int)r->depth, r->container ? 'c' : '-',
		                 r->open_by_default ? 'o' : '-', r->prose ? 'p' : '-');
		if (n > 0)
		{
			buf_append_bytes(out, line, (size_t)n);
		}

		if (r->detail_kind == DF_META_DETAIL_BINARY)
		{
			const uint32_t crc = df_crc32c(r->detail.binary.bytes);
			n = snprintf(line, sizeof line, "|%s%08x:%zu", r->detail.binary.is_image ? "image " : "", crc,
			             r->detail.binary.bytes.len);
			if (n > 0)
			{
				buf_append_bytes(out, line, (size_t)n);
			}
		}
		else if (r->detail_kind != DF_META_DETAIL_NONE)
		{
			buf_append_cstr(out, "|other detail");
		}
		buf_push(out, '\n');
	}
}

static void exif_listing_read_one(dd_view_u8 bytes, uint32_t* checksum, size_t* rows, int32_t* listings)
{
	df_metadata_kv_list listing;
	df_metadata_kv_list_init(&listing);
	(void)df_metadata_exif_to_info(bytes, &listing, NULL);

	df_array text;
	buf_init(&text);
	exif_listing_describe(&listing, &text);
	if (g_sweep_dump_active)
	{
		char lbl[32];
		(void)snprintf(lbl, sizeof lbl, "#%d", *listings);
		g_sweep_dump_add(lbl, buf_view(&text));
	}
	*checksum = crc32c_fold(*checksum, text.p, text.count);
	*rows += listing.items.count;
	*listings += 1;

	buf_free(&text);
	df_metadata_kv_list_free(&listing);
}

static void should_list_exif_as_libexif_did(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);

	df_files ff;
	df_files_init(&ff);
	int32_t blocks = 0;
	int32_t listings = 0;
	size_t rows = 0;
	uint32_t checksum = 0;
	g_sweep_dump_init();

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_file_scan_result info = df_ff_scan_file(&ff, path, df_string_empty());
		const dd_view_u8 exif_span = df_file_scan_result_exif_bytes(&info);
		if (exif_span.len <= 16)
		{
			df_file_scan_result_free(&info);
			continue;
		}
		blocks += 1;

		df_array exif;
		buf_init(&exif);
		buf_append_bytes(&exif, exif_span.p, exif_span.len);
		df_file_scan_result_free(&info);

		exif_listing_read_one(buf_view(&exif), &checksum, &rows, &listings);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(exif.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			exif_listing_read_one(dd_view_u8_make(exif.p, cuts[c]), &checksum, &rows, &listings);
		}

		const size_t limit = exif.count < 256 ? exif.count : 256;
		for (size_t at = 0; at < limit; ++at)
		{
			const uint8_t original = exif.p[at];
			uint8_t vals[4] = {0, 0xFF, (uint8_t)(original ^ 0xFF), (uint8_t)(original + 1)};
			for (size_t vi = 1; vi < 4; ++vi)
			{
				const uint8_t key = vals[vi];
				size_t j = vi;
				while (j > 0 && vals[j - 1] > key)
				{
					vals[j] = vals[j - 1];
					--j;
				}
				vals[j] = key;
			}
			for (size_t vi = 0; vi < 4; ++vi)
			{
				if (vi > 0 && vals[vi] == vals[vi - 1])
				{
					continue;
				}
				if (vals[vi] == original)
				{
					continue;
				}
				exif.p[at] = vals[vi];
				exif_listing_read_one(buf_view(&exif), &checksum, &rows, &listings);
				exif.p[at] = original;
			}
		}

		for (uint64_t k = 0; k < 160; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, exif.count);
			const uint8_t original = exif.p[at];
			const uint8_t val = (uint8_t)(original ^ 0x5A);
			if (val != original)
			{
				exif.p[at] = val;
				exif_listing_read_one(buf_view(&exif), &checksum, &rows, &listings);
				exif.p[at] = original;
			}
		}

		buf_free(&exif);
	}

	g_sweep_dump_flush();
	df_files_free(&ff);
	df_array_free(&found);

	df_expect_bool_eq(t, true, blocks >= 20, "the fixtures carry EXIF", __FILE__, __LINE__);
	df_expect_i32_eq(t, 19354, listings, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0xbe59168b));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex), "every row reads as libexif listed it", __FILE__, __LINE__);
}

/* ---- Commodore 64 sweep -------------------------------------------------------------------------------------- */

typedef struct c64_rng
{
	uint32_t seed;
} c64_rng;

static uint8_t c64_rng_byte(c64_rng* r)
{
	r->seed = r->seed * UINT32_C(1664525) + UINT32_C(1013904223);
	return (uint8_t)(r->seed >> 24);
}

static uint32_t c64_rng_below(c64_rng* r, uint32_t n)
{
	uint32_t v = c64_rng_byte(r);
	v = (v << 8) | c64_rng_byte(r);
	v = (v << 8) | c64_rng_byte(r);
	return v % n;
}

static void c64_append_random(df_array* b, c64_rng* rng, size_t n)
{
	for (size_t i = 0; i < n; ++i)
	{
		buf_push(b, c64_rng_byte(rng));
	}
}

static void c64_append_name(df_array* b, c64_rng* rng, size_t n, uint8_t pad)
{
	if (c64_rng_below(rng, 3) == 0)
	{
		c64_append_random(b, rng, n);
		return;
	}
	const uint32_t length = c64_rng_below(rng, (uint32_t)n + 1);
	for (size_t i = 0; i < n; ++i)
	{
		buf_push(b, i < length ? (uint8_t)('A' + c64_rng_below(rng, 26)) : pad);
	}
}

static void c64_make_disk(size_t size, uint32_t tracks, c64_rng* rng, df_array* b)
{
	static const uint8_t types[12] = {0, 0, 0x80, 0x81, 0x82, 0x82, 0x82, 0x83, 0x84, 0xC2, 0x99, 0x01};
	(void)df_array_reserve(b, size);
	c64_append_random(b, rng, size);

	for (size_t sector = 0; sector + 256 <= size; sector += 256)
	{
		const uint8_t pick = c64_rng_byte(rng);
		if (pick < 24)
		{
			b->p[sector] = 0;
		}
		else if (pick < 40)
		{
			b->p[sector] = c64_rng_byte(rng);
		}
		else
		{
			b->p[sector] = (uint8_t)(1 + c64_rng_below(rng, tracks + 2));
		}
		b->p[sector + 1] = (uint8_t)c64_rng_below(rng, (pick & 1) != 0 ? 21 : 40);

		for (size_t slot = 0; slot < 8; ++slot)
		{
			const uint8_t tv = c64_rng_byte(rng);
			b->p[sector + slot * 32 + 2] = tv < 192 ? types[tv % 12] : c64_rng_byte(rng);
		}
	}

	if (c64_rng_below(rng, 4) == 0)
	{
		typedef struct ts_pair
		{
			uint32_t track;
			uint32_t sector;
		} ts_pair;
		df_array order;
		df_array_init(&order, sizeof(ts_pair));

		for (uint32_t tr = 1; tr <= tracks; ++tr)
		{
			const uint32_t zone = tracks == 70 && tr > 35 ? tr - 35 : tr;
			const uint32_t count = tracks == 80 ? 40u
			                                    : (zone <= 17 ? 21u : (zone <= 24 ? 19u : (zone <= 30 ? 18u : 17u)));
			for (uint32_t s = 0; s < count; ++s)
			{
				ts_pair* p = (ts_pair*)df_array_push(&order);
				if (p != NULL)
				{
					p->track = tr;
					p->sector = s;
				}
			}
		}

		const uint32_t first = tracks == 80 ? 39u * 40u + 3u : 357u + 1u;
		const uint32_t length = 60 + c64_rng_below(rng, 40);

		for (uint32_t i = first; i < first + length && i + 1 < order.count; ++i)
		{
			const ts_pair* next = (const ts_pair*)df_array_at(&order, (size_t)i + 1);
			const size_t sector = (size_t)i * 256;
			b->p[sector] = (uint8_t)next->track;
			b->p[sector + 1] = (uint8_t)next->sector;
			for (size_t slot = 0; slot < 8; ++slot)
			{
				b->p[sector + slot * 32 + 2] = 0x82;
			}
		}
		df_array_free(&order);
	}
}

static void c64_make_t64(c64_rng* rng, df_array* b)
{
	static const char* const descriptions[5] = {"C64S tape image file", "C64 tape image file", "C64S tape file",
	                                            "C64 tape", "C64 cassette image"};
	static const uint8_t kinds[6] = {0, 1, 1, 1, 1, 3};
	static const uint8_t types[9] = {0, 0x80, 0x81, 0x82, 0x82, 0x82, 0x83, 0x84, 0xC2};

	buf_append_cstr(b, descriptions[c64_rng_below(rng, 5)]);
	while (b->count < 32)
	{
		buf_push(b, c64_rng_below(rng, 4) == 0 ? c64_rng_byte(rng) : 0);
	}
	c64_append_random(b, rng, 2);
	buf_append_le16(b, c64_rng_below(rng, 8) == 0 ? c64_rng_below(rng, 65536) : c64_rng_below(rng, 48));
	buf_append_le16(b, c64_rng_below(rng, 8) == 0 ? c64_rng_below(rng, 65536) : c64_rng_below(rng, 48));
	c64_append_random(b, rng, 2);
	c64_append_name(b, rng, 24, 0x20);

	const uint32_t entries = c64_rng_below(rng, 40);
	for (uint32_t i = 0; i < entries; ++i)
	{
		const uint32_t kind = c64_rng_below(rng, 8);
		buf_push(b, kind < 6 ? kinds[kind] : c64_rng_byte(rng));
		const uint32_t type = c64_rng_below(rng, 10);
		buf_push(b, type < 9 ? types[type] : c64_rng_byte(rng));
		const uint32_t start = c64_rng_below(rng, 2) == 0 ? 0x0801u : c64_rng_below(rng, 65536);
		buf_append_le16(b, start);
		buf_append_le16(b, c64_rng_below(rng, 2) == 0 ? start + c64_rng_below(rng, 50000) : c64_rng_below(rng, 65536));
		c64_append_random(b, rng, 10);
		c64_append_name(b, rng, 16, 0x20);
	}

	if (c64_rng_below(rng, 4) == 0)
	{
		b->count = (size_t)c64_rng_below(rng, (uint32_t)b->count + 1);
	}
}

static void c64_make_crt(c64_rng* rng, df_array* b)
{
	buf_append_cstr(b, "C64 CARTRIDGE   ");
	c64_append_random(b, rng, 16);
	c64_append_name(b, rng, 32, 0);
	c64_append_random(b, rng, c64_rng_below(rng, 20000));
}

static void c64_make_p00(c64_rng* rng, df_array* b)
{
	buf_append_cstr(b, "C64File");
	buf_push(b, c64_rng_below(rng, 4) == 0 ? c64_rng_byte(rng) : 0);
	c64_append_name(b, rng, 16, 0);
	c64_append_random(b, rng, 2);
	c64_append_random(b, rng, c64_rng_below(rng, 4) == 0 ? c64_rng_below(rng, 70000) : c64_rng_below(rng, 3000));
}

static void c64_make_prg(c64_rng* rng, df_array* b)
{
	static const uint32_t lengths[11] = {0, 1, 2, 3, 254, 255, 256, 65536, 65537, 65538, 65539};
	const uint32_t pick = c64_rng_below(rng, 16);
	c64_append_random(b, rng, pick < 11 ? lengths[pick] : c64_rng_below(rng, 70000));
}

static size_t c64_directory_offset(size_t size)
{
	switch (size)
	{
	case 174848:
	case 175531:
	case 196608:
	case 197376:
	case 349696:
	case 351062: return 0x16600;
	case 819200: return 0x61B00;
	default: return 0;
	}
}

static void c64_sweep_run_one(dd_view_u8 bytes, bool recorded, int32_t* listings, int32_t* listed,
                              int32_t* recorded_outcomes, uint32_t* checksum)
{
	*listings += 1;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const c64_listing* listing = NULL;
	(void)c64_list_media(bytes, &scratch, &pack, &listing);
	dd_arena_free(&scratch);

	const c64_listing_row_list rows = listing != NULL ? c64_listing_rows(listing) : (c64_listing_row_list){NULL, 0};
	if (rows.len > 0)
	{
		*listed += 1;
	}

	if (recorded)
	{
		df_array text;
		df_array codes;
		df_array pixels;
		buf_init(&text);
		buf_init(&codes);
		buf_init(&pixels);

		for (size_t i = 0; i < rows.len; ++i)
		{
			const dd_string rt = c64_listing_row_text(listing, &rows.p[i]);
			const dd_view_u8 rc = c64_listing_row_screen_codes(listing, &rows.p[i]);
			buf_append_str(&text, rt);
			buf_push(&text, '\n');
			buf_append_bytes(&codes, rc.p, rc.len);
			buf_push(&codes, 0xFF);
		}

		ld_size dims = {0, 0};
		const uint32_t fg = (UINT32_C(95) << 16) | (UINT32_C(83) << 8) | UINT32_C(254);
		const uint32_t bg = (UINT32_C(33) << 16) | (UINT32_C(27) << 8) | UINT32_C(174);
		const df_image* surface = df_files_c64_listing_surface(listing, fg, bg);
		if (surface != NULL)
		{
			dims = (ld_size){surface->pixels.width, surface->pixels.height};
			const size_t row_bytes = (size_t)dims.width * 4;
			for (int32_t y = 0; y < dims.height; ++y)
			{
				const uint8_t* row = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
				buf_append_bytes(&pixels, row, row_bytes);
			}
			df_image_release(surface);
		}

		char desc[DF_LINE_CAP];
		const int n = snprintf(desc, sizeof desc, "%zu rows %dx%d text %08x codes %08x pixels %08x", rows.len,
		                       dims.width, dims.height, df_crc32c(buf_view(&text)), df_crc32c(buf_view(&codes)),
		                       df_crc32c(buf_view(&pixels)));
		if (n > 0)
		{
			*checksum = crc32c_fold(*checksum, desc, (size_t)n);
		}
		*recorded_outcomes += 1;

		buf_free(&pixels);
		buf_free(&codes);
		buf_free(&text);
	}

	if (listing != NULL && pack.allocated)
	{
		dd_block_free(&listing->block, df_alloc());
	}
}

static void should_list_commodore_media_as_recorded(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);
	const size_t fixtures = found.count;
	scan_parity_add_extra_corpus(&found);

	df_array corpus;
	df_array_init(&corpus, sizeof(sweep_entry));
	bool has_disk = false;

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		if (dd_string_eq(path_name_part(path), df_cs("Ace of Aces (Europe).D64")))
		{
			has_disk = true;
		}
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			(void)df_test_read_file(path, &e->bytes);
			e->recorded = i < fixtures;
		}
	}
	df_array_free(&found);

	typedef struct c64_disk_spec
	{
		size_t size;
		uint32_t tracks;
	} c64_disk_spec;
	static const c64_disk_spec disks[7] = {
		{174848, 35}, {175531, 35}, {196608, 40}, {197376, 40}, {349696, 70}, {351062, 70}, {819200, 80},
	};

	c64_rng rng = {UINT32_C(0x00C64C64)};
	for (size_t di = 0; di < 7; ++di)
	{
		for (int i = 0; i < 2; ++i)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				buf_init(&e->bytes);
				c64_make_disk(disks[di].size, disks[di].tracks, &rng, &e->bytes);
				e->recorded = true;
			}
		}
	}
	for (int i = 0; i < 16; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			c64_make_t64(&rng, &e->bytes);
			e->recorded = true;
		}
	}
	for (int i = 0; i < 8; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			c64_make_crt(&rng, &e->bytes);
			e->recorded = true;
		}
	}
	for (int i = 0; i < 8; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			c64_make_p00(&rng, &e->bytes);
			e->recorded = true;
		}
	}
	for (int i = 0; i < 8; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			c64_make_prg(&rng, &e->bytes);
			e->recorded = true;
		}
	}

	int32_t listings = 0;
	int32_t listed = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;

	for (size_t i = 0; i < corpus.count; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_at(&corpus, i);
		c64_sweep_run_one(buf_view(&e->bytes), e->recorded, &listings, &listed, &recorded_outcomes, &checksum);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(e->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			c64_sweep_run_one(dd_view_u8_make(e->bytes.p, cuts[c]), e->recorded, &listings, &listed, &recorded_outcomes,
			                  &checksum);
		}

		if (e->bytes.count > 16)
		{
			for (uint64_t k = 0; k < 48; ++k)
			{
				const size_t at = scan_parity_corruption_position(k, e->bytes.count);
				const uint8_t original = e->bytes.p[at];
				const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
				if (val != original)
				{
					e->bytes.p[at] = val;
					c64_sweep_run_one(buf_view(&e->bytes), e->recorded, &listings, &listed, &recorded_outcomes,
					                  &checksum);
					e->bytes.p[at] = original;
				}
			}

			const size_t directory = c64_directory_offset(e->bytes.count);
			if (directory != 0)
			{
				static const uint8_t tracks[15] = {0, 1, 17, 18, 19, 35, 36, 40, 41, 53, 70, 71, 80, 81, 255};
				static const uint8_t sectors[9] = {0, 1, 3, 19, 20, 21, 39, 40, 255};
				static const size_t fields[5] = {2, 5, 20, 30, 31};

				for (size_t ti = 0; ti < 15; ++ti)
				{
					const uint8_t orig = e->bytes.p[directory];
					if (tracks[ti] != orig)
					{
						e->bytes.p[directory] = tracks[ti];
						c64_sweep_run_one(buf_view(&e->bytes), e->recorded, &listings, &listed, &recorded_outcomes,
						                  &checksum);
						e->bytes.p[directory] = orig;
					}
				}
				for (size_t si = 0; si < 9; ++si)
				{
					const uint8_t orig = e->bytes.p[directory + 1];
					if (sectors[si] != orig)
					{
						e->bytes.p[directory + 1] = sectors[si];
						c64_sweep_run_one(buf_view(&e->bytes), e->recorded, &listings, &listed, &recorded_outcomes,
						                  &checksum);
						e->bytes.p[directory + 1] = orig;
					}
				}
				for (size_t slot = 0; slot < 8; ++slot)
				{
					for (size_t fi = 0; fi < 5; ++fi)
					{
						const size_t at = directory + slot * 32 + fields[fi];
						const uint8_t orig = e->bytes.p[at];
						const uint8_t val = (uint8_t)(orig ^ 0xFF);
						if (val != orig)
						{
							e->bytes.p[at] = val;
							c64_sweep_run_one(buf_view(&e->bytes), e->recorded, &listings, &listed, &recorded_outcomes,
							                  &checksum);
							e->bytes.p[at] = orig;
						}
					}
				}
			}
		}

		buf_free(&e->bytes);
	}
	df_array_free(&corpus);

	df_expect_bool_eq(t, true, has_disk, "the fixtures hold a disk", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listed > 1000, "much of what is listed lists", __FILE__, __LINE__);
	df_expect_i32_eq(t, 10762, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	char exp_hex[16];
	char got_hex[16];
	/* lib64 rejects incomplete P00 wrappers and CRT headers instead of listing their bytes as raw data. */
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x06bafe4d));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "the text, screen codes and pixels match lib64's recorded listings", __FILE__, __LINE__);
}

// A .sid file is described by its header alone: lib64 reads it, and the properties land where every
// other audio file's do, so a collection can be browsed by composer, year and publisher.
static void should_scan_a_sid_tune_header(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 3 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	df_array tune;
	buf_init(&tune);
	(void)df_make_test_sid_tune(&tune);
	const dd_string path = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(paths[0], sizeof paths[0]));
	df_expect_bool_eq(t, true, df_test_write_file(path, buf_view(&tune)), "the tune is written", __FILE__, __LINE__);

	const df_file_type_ref ft = df_files_file_type_from_name(path);
	df_expect_bool_eq(t, true, df_file_type_has_trait(ft, DF_FILE_TRAIT_SID_TUNE), "a .sid file is a SID tune",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_type_is_playable(ft), "and plays", __FILE__, __LINE__);

	df_files ff;
	df_files_init(&ff);
	df_file_scan_result result = df_ff_scan_file(&ff, path, df_string_empty());
	df_expect_bool_eq(t, true, result.success, "the header is read", __FILE__, __LINE__);

	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&result, &md);
	df_file_scan_result_free(&result);

	df_expect_text_ieq(t, df_cs("Diffractor Test Tune"), df_interned_text(md.title), "title", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Test Author"), df_interned_text(df_item_details_of(&md)->artist),
	                   "the composer as the artist", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("1987 Test Publisher"), df_interned_text(df_item_details_of(&md)->copyright_notice),
	                   "the release field, as the copyright it was", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1987, (int32_t)md.year, "the release's year", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Test Publisher"), df_interned_text(df_item_details_of(&md)->publisher),
	                   "and its publisher", __FILE__, __LINE__);
	df_expect_xy16_eq(t, (df_xy16){2, 3}, df_item_details_of(&md)->track,
	                  "the tune it starts on, of the tunes it holds", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Commodore 64"), df_interned_text(df_item_details_of(&md)->system), "the machine",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("MOS 6581"), df_interned_text(df_item_details_of(&md)->audio_codec), "the chip",
	                   __FILE__, __LINE__);
	df_expect_i32_eq(t, 180, (int32_t)md.duration, "the span each tune plays for", __FILE__, __LINE__);

	df_array broken;
	buf_init(&broken);
	(void)df_array_copy(&broken, &tune);
	broken.p[0] = 'X';
	const dd_string broken_path = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(paths[1], sizeof paths[1]));
	(void)df_test_write_file(broken_path, buf_view(&broken));
	df_file_scan_result broken_res = df_ff_scan_file(&ff, broken_path, df_string_empty());
	df_expect_bool_eq(t, false, broken_res.success, "a damaged header is not read as a tune", __FILE__, __LINE__);
	df_file_scan_result_free(&broken_res);
	buf_free(&broken);

	/* The header's text is ISO-8859-1, and a composer's name keeps its accent. */
	df_array accented;
	buf_init(&accented);
	(void)df_array_copy(&accented, &tune);
	static const uint8_t hulsbeck[16] = {'C', 'h', 'r', 'i', 's', ' ', 'H', 0xFC, 'l', 's', 'b', 'e', 'c', 'k', 0, 0};
	memcpy(accented.p + 0x36, hulsbeck, sizeof hulsbeck);
	const dd_string accented_path = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(paths[2], sizeof paths[2]));
	(void)df_test_write_file(accented_path, buf_view(&accented));
	df_file_scan_result accented_res = df_ff_scan_file(&ff, accented_path, df_string_empty());
	df_item_metadata accented_md = df_item_metadata_empty();
	df_file_scan_result_to_props(&accented_res, &accented_md);
	df_file_scan_result_free(&accented_res);
	df_expect_text_ieq(t, df_cs("Chris H\xC3\xBClsbeck"), df_interned_text(df_item_details_of(&accented_md)->artist),
	                   "a Latin-1 name reads as UTF-8", __FILE__, __LINE__);
	buf_free(&accented);

	df_files_free(&ff);
	buf_free(&tune);
	dd_free(t->alloc, paths, 3 * sizeof *paths);
}

// A Commodore image is indexed by what the C64 lists of it: the name it gives itself, the machine, and each file it
// holds, so a search finds a game by a file on its disk.
static void should_index_a_commodore_image_by_its_listing(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 3 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	const dd_string tf = df_test_files_folder(dd_slice_of(paths[0], sizeof paths[0]));
	const dd_string retro = join_path(tf, df_cs("retro"), dd_slice_of(paths[1], sizeof paths[1]));
	const dd_string path = join_path(retro, df_cs("Ace of Aces (Europe).D64"), dd_slice_of(paths[2], sizeof paths[2]));
	const df_file_type_ref ft = df_files_file_type_from_name(path);
	df_expect_bool_eq(t, true, df_file_type_can_cache(ft), "a disk's metadata is kept in the index", __FILE__,
	                  __LINE__);

	df_files ff;
	df_files_init(&ff);
	df_file_scan_result result = df_ff_scan_file(&ff, path, df_string_empty());
	df_expect_bool_eq(t, true, result.success, "its listing is read", __FILE__, __LINE__);

	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&result, &md);
	df_file_scan_result_free(&result);
	df_files_free(&ff);

	df_expect_text_ieq(t, df_cs("ASS PRESENTS:"), df_interned_text(md.title), "the name in the disk's header", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Commodore 64"), df_interned_text(df_item_details_of(&md)->system),
	                   "the machine, as a SID tune's", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("ACE OF ACES+\nA1\nA2\nA3"), df_interned_text(df_item_details_of(&md)->contents),
	                   "each file the directory lists, in its order", __FILE__, __LINE__);

	/* A cartridge holds the one program its own name already says, so it lists nothing beside it. */
	uint8_t crt[64];
	memset(crt, 0, sizeof crt);
	memcpy(crt, "C64 CARTRIDGE   ", 16);
	crt[0x13] = 0x40;
	crt[0x14] = 1;
	memcpy(crt + 0x20, "Test Cartridge", 14);
	df_file_scan_result cartridge = df_files_scan_c64_media(dd_view_u8_make(crt, sizeof crt));
	df_expect_bool_eq(t, true, cartridge.success, "a cartridge is read", __FILE__, __LINE__);
	df_item_metadata crt_md = df_item_metadata_empty();
	df_file_scan_result_to_props(&cartridge, &crt_md);
	df_file_scan_result_free(&cartridge);
	df_expect_text_ieq(t, df_cs("Test Cartridge"), df_interned_text(crt_md.title), "by the name its header gives it",
	                   __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_interned_text(df_item_details_of(&crt_md)->contents).len == 0,
	                  "and nothing beside it", __FILE__, __LINE__);

	/* Too large for a program and no image's size or signature: nothing a C64 lists, so nothing is described. */
	df_array unknown;
	buf_init(&unknown);
	(void)df_array_reserve(&unknown, 70000);
	memset(unknown.p, 0x11, 70000);
	unknown.count = 70000;
	df_file_scan_result unk_res = df_files_scan_c64_media(buf_view(&unknown));
	df_expect_bool_eq(t, false, unk_res.success, "an unknown file is not described as Commodore software", __FILE__,
	                  __LINE__);
	df_file_scan_result_free(&unk_res);
	buf_free(&unknown);
	dd_free(t->alloc, paths, 3 * sizeof *paths);
}

static void add_member(df_array* items, const char* name)
{
	df_archive_item* item = df_array_push(items);
	if (item != NULL)
	{
		(void)df_text_copy(dd_slice_of(item->filename, sizeof item->filename), df_cs(name));
		item->key = items->count;
	}
}

static size_t sole_parts(const char* const* names, size_t count)
{
	df_array items;
	df_array_init(&items, sizeof(df_archive_item));
	for (size_t i = 0; i < count; ++i)
	{
		add_member(&items, names[i]);
	}
	const size_t parts = df_c64_archive_sole(&items).count;
	df_array_free(&items);
	return parts;
}

/* The sectors of tracks [first, last] of disk, as a part of a Zipcode disk holds them unpacked. */
static dd_status make_zipcode_part(dd_view_u8 disk, uint32_t first, uint32_t last, df_array* out)
{
	static const uint8_t opening[] = {0xFE, 0x03, 'A', 'B'};
	static const uint8_t following[] = {0x00, 0x04};
	dd_status status = df_array_append(out, first == 1 ? dd_view_u8_make(opening, sizeof opening)
	                                                   : dd_view_u8_make(following, sizeof following));
	size_t at = 0;
	for (uint32_t track = 1; track <= last; ++track)
	{
		const uint32_t sectors = track < 18 ? 21 : track < 25 ? 19 : track < 31 ? 18 : 17;
		for (uint32_t i = 0; track >= first && i < sectors && status == DD_OK; ++i)
		{
			const uint32_t sector = i < (sectors + 1) / 2 ? i * 2 : (i - (sectors + 1) / 2) * 2 + 1;
			const uint8_t place[] = {(uint8_t)track, (uint8_t)sector};
			(void)df_array_append(out, dd_view_u8_make(place, sizeof place));
			status = df_array_append(out, dd_view_u8_make(disk.p + (at + sector) * 256, 256));
		}
		at += sectors;
	}
	return status;
}

// An archive is shown as a C64 file only when that is all it can stand for: one file, or the parts of one Zipcode disk,
// beside nothing but notes and pictures. The parts are found by name, wherever the archive keeps them.
static void should_find_the_commodore_file_an_archive_holds(dd_test* t)
{
	const char* const one[] = {"NOTES.NFO", "docs/", "docs/map.gif", "Game.D64"};
	const char* const two[] = {"a.d64", "b.d64"};
	const char* const mixed[] = {"game.prg", "setup.exe"};
	const char* const none[] = {"readme.txt"};
	const char* const zipcode[] = {"2!GAME", "1!GAME", "info.txt", "4!GAME", "3!GAME"};
	const char* const sides[] = {"1!A", "2!A", "3!A", "4!A", "1!B", "2!B", "3!B", "4!B"};
	DD_EXPECT(t, sole_parts(one, 4) == 1);
	DD_EXPECT(t, sole_parts(two, 2) == 0);
	DD_EXPECT(t, sole_parts(mixed, 2) == 0);
	DD_EXPECT(t, sole_parts(none, 1) == 0);
	DD_EXPECT(t, sole_parts(zipcode, 5) == 4);
	DD_EXPECT(t, sole_parts(sides, 8) == 0);

	df_array prg;
	df_array disk;
	df_array data;
	df_array items;
	df_array_init(&prg, sizeof(uint8_t));
	df_array_init(&disk, sizeof(uint8_t));
	df_array_init(&data, sizeof(uint8_t));
	df_array_init(&items, sizeof(df_archive_item));
	(void)df_make_test_c64_program(df_cs("HI"), &prg);
	const df_test_c64_file file = {df_cs("HELLO"), 0x82, df_array_bytes(&prg)};
	(void)df_make_test_d64((df_test_c64_file_view){&file, 1}, &disk);

	char zip_buf[DF_PATH_CAP];
	const dd_string zip_path = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(zip_buf, sizeof zip_buf));
	df_zip_file zip = {0};
	DD_EXPECT_OK(t, df_zip_create(&zip, zip_path));
	static const uint32_t firsts[] = {1, 9, 17, 26, 36};
	static const uint8_t order[] = {2, 0, 3, 1};
	for (size_t i = 0; i < 4; ++i)
	{
		df_array part;
		df_array_init(&part, sizeof(uint8_t));
		DD_EXPECT_OK(t, make_zipcode_part(df_array_bytes(&disk), firsts[order[i]], firsts[order[i] + 1] - 1, &part));
		char part_buf[DF_PATH_CAP];
		const dd_string part_path = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(part_buf, sizeof part_buf));
		DD_EXPECT(t, df_test_write_file(part_path, df_array_bytes(&part)));
		char name[] = "1!GAME";
		name[0] = (char)('1' + order[i]);
		DD_EXPECT_OK(t, df_zip_add_file(&zip, part_path, df_cs(name)));
		df_array_free(&part);
	}
	DD_EXPECT_OK(t, df_zip_close(&zip));

	DD_EXPECT_OK(t, df_files_list_archive(zip_path, &items));
	const df_c64_members members = df_c64_archive_member(&items, 3);
	DD_EXPECT(t, members.count == 4);
	df_c64_media media = DF_C64_MEDIA_NONE;
	DD_EXPECT_OK(t, df_c64_read_archive(zip_path, &members, &data, &media));
	DD_EXPECT(t, media == DF_C64_MEDIA_DISK && data.count == disk.count && memcmp(data.p, disk.p, disk.count) == 0);

	/* A ZX Spectrum's tapes are .tap files too, and small enough to pass for a C64's program. */
	const uint8_t spectrum[] = {0x13, 0x00, 0x00, 0x00, 'G', 'A', 'M', 'E', 0x20, 0x20};
	const dd_view_u8 tape = dd_view_u8_make(spectrum, sizeof spectrum);
	df_array_clear(&data);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, df_c64_open_parts(df_cs(".tap"), &tape, 1, &data, &media));

	df_array_free(&items);
	df_array_free(&data);
	df_array_free(&disk);
	df_array_free(&prg);
}

/* ---- PNG sweep ----------------------------------------------------------------------------------------------- */

enum
{
	TEST_PNG_COLOR_GRAY = 0,
	TEST_PNG_COLOR_RGB = 2,
	TEST_PNG_COLOR_PALETTE = 3,
	TEST_PNG_COLOR_GRAY_ALPHA = 4,
	TEST_PNG_COLOR_RGB_ALPHA = 6,
};

static void png_append_chunk(df_array* out, const char type[4], dd_view_u8 data)
{
	buf_append_be32(out, (uint32_t)data.len);
	const size_t crc_start = out->count;
	buf_append_bytes(out, type, 4);
	buf_append_bytes(out, data.p, data.len);
	const uint32_t crc = (uint32_t)crc32(0, out->p + crc_start, (uInt)(data.len + 4));
	buf_append_be32(out, crc);
}

static size_t png_find_chunk(const df_array* file, const char type[4])
{
	for (uint64_t at = 8; at + 12 <= file->count;)
	{
		const size_t i = (size_t)at;
		if (memcmp(file->p + i + 4, type, 4) == 0)
		{
			return i;
		}
		at += 12 + (uint64_t)read_be32(file->p + i);
	}
	return 0;
}

static uint32_t png_chunk_crc(const df_array* file, size_t at, uint32_t length)
{
	return (uint32_t)crc32(0, file->p + at + 4, (uInt)(length + 4));
}

static void png_splice(df_array* file, size_t at, const char type[4], dd_view_u8 data)
{
	df_array chunk;
	buf_init(&chunk);
	png_append_chunk(&chunk, type, data);

	df_array result;
	buf_init(&result);
	buf_append_bytes(&result, file->p, at);
	buf_append_bytes(&result, chunk.p, chunk.count);
	buf_append_bytes(&result, file->p + at, file->count - at);
	buf_free(&chunk);
	buf_free(file);
	*file = result;
}

typedef struct png_spec
{
	int32_t color_type;
	int32_t bit_depth;
	bool interlaced;
	bool transparency;
	int32_t gamma;
	uint16_t exif_before;
	uint16_t exif_after;
} png_spec;

static void png_test_write_failed(png_structp png, png_const_charp msg)
{
	(void)png;
	(void)msg;
}

static void png_test_write_quietly(png_structp png, png_const_charp msg)
{
	(void)png;
	(void)msg;
}

static void png_test_append(png_structp png, png_bytep data, png_size_t length)
{
	df_array* out = (df_array*)png_get_io_ptr(png);
	buf_append_bytes(out, data, length);
}

static void png_test_flush_nothing(png_structp png)
{
	(void)png;
}

static void png_make(const png_spec* s, uint32_t* seed, df_array* out)
{
	const png_uint_32 width = 13;
	const png_uint_32 height = 7;
	const uint32_t channels = (s->color_type == TEST_PNG_COLOR_GRAY || s->color_type == TEST_PNG_COLOR_PALETTE) ? 1u
	                          : (s->color_type == TEST_PNG_COLOR_GRAY_ALPHA)                                    ? 2u
	                          : (s->color_type == TEST_PNG_COLOR_RGB)                                           ? 3u
	                                                                                                            : 4u;
	const size_t row_bytes = ((size_t)width * channels * (size_t)s->bit_depth + 7u) / 8u;

	uint8_t row_storage[7 * 13 * 8];
	png_bytep row_pointers[7];
	for (uint32_t y = 0; y < height; ++y)
	{
		uint8_t* row = row_storage + (size_t)y * row_bytes;
		row_pointers[y] = row;
		for (size_t x = 0; x < row_bytes; ++x)
		{
			row[x] = lcg_next_u8(seed);
		}
	}

	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, png_test_write_failed,
	                                          png_test_write_quietly);
	png_infop info = png_create_info_struct(png);
	png_set_write_fn(png, out, png_test_append, png_test_flush_nothing);
	png_set_IHDR(png, info, width, height, s->bit_depth, s->color_type, s->interlaced ? 1 : 0, 0, 0);

	if (s->color_type == TEST_PNG_COLOR_PALETTE)
	{
		const size_t pal_n = (size_t)1 << (uint32_t)s->bit_depth;
		png_color palette[256];
		for (size_t i = 0; i < pal_n; ++i)
		{
			palette[i].red = lcg_next_u8(seed);
			palette[i].green = lcg_next_u8(seed);
			palette[i].blue = lcg_next_u8(seed);
		}
		png_set_PLTE(png, info, palette, (int)pal_n);

		if (s->transparency)
		{
			const size_t an = pal_n < 5 ? pal_n : 5;
			uint8_t alpha[5];
			for (size_t i = 0; i < an; ++i)
			{
				alpha[i] = lcg_next_u8(seed);
			}
			png_set_tRNS(png, info, alpha, (int)an, NULL);
		}
	}
	else if (s->transparency && (s->color_type == TEST_PNG_COLOR_GRAY || s->color_type == TEST_PNG_COLOR_RGB))
	{
		const uint8_t* first = row_storage;
		png_color_16 colour;
		memset(&colour, 0, sizeof colour);
		if (s->color_type == TEST_PNG_COLOR_GRAY)
		{
			colour.gray = (uint16_t)(s->bit_depth == 16 ? ((uint32_t)first[0] << 8) | first[1]
			                                 : (uint16_t)(first[0] >> (8 - s->bit_depth)));
		}
		else if (s->bit_depth == 16)
		{
			colour.red = (uint16_t)(((uint32_t)first[0] << 8) | first[1]);
			colour.green = (uint16_t)(((uint32_t)first[2] << 8) | first[3]);
			colour.blue = (uint16_t)(((uint32_t)first[4] << 8) | first[5]);
		}
		else
		{
			colour.red = first[0];
			colour.green = first[1];
			colour.blue = first[2];
		}
		png_set_tRNS(png, info, NULL, 0, &colour);
	}

	if (s->gamma == 1)
	{
		png_set_gAMA_fixed(png, info, 100000);
	}
	else if (s->gamma == 2)
	{
		png_set_sRGB_gAMA_and_cHRM(png, info, 0);
	}
	else if (s->gamma == 3)
	{
		png_set_gAMA_fixed(png, info, 45455);
	}

	png_write_info(png, info);
	png_write_image(png, row_pointers);
	png_write_end(png, info);
	png_destroy_write_struct(&png, &info);

	if (s->exif_before != 0)
	{
		const df_orientation_exif exif = df_make_orientation_exif((dd_orientation)s->exif_before);
		png_splice(out, png_find_chunk(out, "IDAT"), "eXIf", dd_view_u8_make(exif.bytes, sizeof exif.bytes));
	}
	if (s->exif_after != 0)
	{
		const df_orientation_exif exif = df_make_orientation_exif((dd_orientation)s->exif_after);
		png_splice(out, png_find_chunk(out, "IEND"), "eXIf", dd_view_u8_make(exif.bytes, sizeof exif.bytes));
	}
}

static void png_sweep_run_one(dd_view_u8 bytes, bool recorded, int32_t* decodes, int32_t* decoded,
                              int32_t* recorded_outcomes, uint32_t* checksum)
{
	*decodes += 1;
	df_image* surface = df_load_png(bytes, false, NULL, false);
	const bool is_null = surface == NULL;
	ld_size dims = {0, 0};
	int32_t format = -1;
	int32_t orientation = -1;
	df_array rows;
	buf_init(&rows);

	if (surface != NULL)
	{
		dims = (ld_size){surface->pixels.width, surface->pixels.height};
		format = scan_parity_recorded_format(surface->pixels.format);
		orientation = (int32_t)surface->orientation;
		if (dims.width > 0 && dims.height > 0)
		{
			const size_t row_bytes = (size_t)dims.width * 4;
			(void)df_array_reserve(&rows, row_bytes * (size_t)dims.height);
			for (int32_t y = 0; y < dims.height; ++y)
			{
				const uint8_t* row = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
				buf_append_bytes(&rows, row, row_bytes);
			}
			*decoded += 1;
		}
		df_image_release(surface);
	}

	if (recorded)
	{
		char desc[DF_LINE_CAP];
		const int n = snprintf(desc, sizeof desc, "threw %s null false %dx%d format %d orientation %d %zu bytes %08x",
		                       is_null ? "true" : "false", dims.width, dims.height, format, orientation, rows.count,
		                       df_crc32c(buf_view(&rows)));
		if (n > 0)
		{
			if (g_sweep_dump_active)
			{
				char lbl[32];
				(void)snprintf(lbl, sizeof lbl, "#%d", *recorded_outcomes);
				g_sweep_dump_add(lbl, dd_view_u8_make((const uint8_t*)desc, (size_t)n));
			}
			*checksum = crc32c_fold(*checksum, desc, (size_t)n);
		}
		*recorded_outcomes += 1;
	}
	buf_free(&rows);
}

static void should_decode_pngs_as_load_png_did(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);
	const size_t fixtures = found.count;
	scan_parity_add_extra_corpus(&found);

	df_array corpus;
	df_array_init(&corpus, sizeof(sweep_entry));
	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) == DD_OK && bytes.count >= 16 &&
		    lf_detect_image_format(buf_view(&bytes)) == LF_IMAGE_FORMAT_PNG)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				e->bytes = bytes;
				e->recorded = i < fixtures;
			}
			else
			{
				buf_free(&bytes);
			}
		}
		else
		{
			buf_free(&bytes);
		}
	}
	df_array_free(&found);

	const size_t real_files = corpus.count;

	static const struct
	{
		int32_t color_type;
		size_t depth_count;
		int32_t depths[5];
	} kinds[5] = {
		{TEST_PNG_COLOR_GRAY, 5, {1, 2, 4, 8, 16}},   {TEST_PNG_COLOR_GRAY_ALPHA, 2, {8, 16, 0, 0, 0}},
		{TEST_PNG_COLOR_RGB, 2, {8, 16, 0, 0, 0}},    {TEST_PNG_COLOR_RGB_ALPHA, 2, {8, 16, 0, 0, 0}},
		{TEST_PNG_COLOR_PALETTE, 4, {1, 2, 4, 8, 0}},
	};

	uint32_t seed = 4242;
	int32_t n = 0;
	for (size_t ki = 0; ki < 5; ++ki)
	{
		for (size_t di = 0; di < kinds[ki].depth_count; ++di)
		{
			for (int il = 0; il < 2; ++il)
			{
				for (int32_t gamma = 0; gamma < 4; ++gamma)
				{
					png_spec s;
					s.color_type = kinds[ki].color_type;
					s.bit_depth = kinds[ki].depths[di];
					s.interlaced = il != 0;
					s.gamma = gamma;
					s.transparency = (n % 2) == 0;
					s.exif_before = (uint16_t)((n % 3) == 1 ? 1 + n % 8 : 0);
					s.exif_after = (uint16_t)((n % 3) == 2 ? 1 + (n + 3) % 8 : 0);

					sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
					if (e != NULL)
					{
						buf_init(&e->bytes);
						png_make(&s, &seed, &e->bytes);
						e->recorded = true;
					}
					n += 1;
				}
			}
		}
	}

	int32_t decodes = 0;
	int32_t decoded = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;
	g_sweep_dump_init();

	for (size_t i = 0; i < corpus.count; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_at(&corpus, i);
		png_sweep_run_one(buf_view(&e->bytes), e->recorded, &decodes, &decoded, &recorded_outcomes, &checksum);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(e->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			png_sweep_run_one(dd_view_u8_make(e->bytes.p, cuts[c]), e->recorded, &decodes, &decoded, &recorded_outcomes,
			                  &checksum);
		}

		if (e->bytes.count > 16)
		{
			for (uint64_t k = 0; k < 48; ++k)
			{
				const size_t at = scan_parity_corruption_position(k, e->bytes.count);
				const uint8_t original = e->bytes.p[at];
				const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
				if (val != original)
				{
					e->bytes.p[at] = val;
					png_sweep_run_one(buf_view(&e->bytes), e->recorded, &decodes, &decoded, &recorded_outcomes,
					                  &checksum);
					e->bytes.p[at] = original;
				}
			}

			const size_t idat = png_find_chunk(&e->bytes, "IDAT");
			if (idat != 0)
			{
				const uint32_t length = read_be32(e->bytes.p + idat);
				if (length != 0 && idat + 12 + (uint64_t)length <= e->bytes.count)
				{
					const size_t crc_at = idat + 8 + (size_t)length;
					const uint32_t crc = read_be32(e->bytes.p + crc_at);
					for (uint64_t k = 0; k < 24; ++k)
					{
						const size_t at = idat + 8 + (size_t)(k * UINT64_C(2654435761) % length);
						const uint8_t original = e->bytes.p[at];
						e->bytes.p[at] = (uint8_t)(original ^ ((k % 2) != 0 ? 0xFF : 0x5A));
						write_be32(e->bytes.p + crc_at, png_chunk_crc(&e->bytes, idat, length));
						png_sweep_run_one(buf_view(&e->bytes), e->recorded, &decodes, &decoded, &recorded_outcomes,
						                  &checksum);
						e->bytes.p[at] = original;
						write_be32(e->bytes.p + crc_at, crc);
					}
				}
			}
		}

		buf_free(&e->bytes);
	}
	g_sweep_dump_flush();
	df_array_free(&corpus);

	df_expect_bool_eq(t, true, real_files >= 5, "the fixtures hold PNGs", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, decoded > 1000, "much of what is decoded decodes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 10748, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x07e85724));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "every outcome is the one load_png had before it moved to libfiles", __FILE__, __LINE__);
}

/* ---- WebP sweep ---------------------------------------------------------------------------------------------- */

typedef struct webp_request
{
	bool yuv;
	ld_size target;
} webp_request;

static void webp_make_bgra(int32_t width, int32_t height, bool alpha, uint32_t* seed, df_array* bgra)
{
	const size_t total = (size_t)width * (size_t)height * 4;
	(void)df_array_reserve(bgra, total);
	bgra->count = total;
	const int32_t w_div = width > 1 ? width - 1 : 1;
	const int32_t h_div = height > 1 ? height - 1 : 1;

	for (int32_t y = 0; y < height; ++y)
	{
		for (int32_t x = 0; x < width; ++x)
		{
			uint8_t* p = bgra->p + ((size_t)y * (size_t)width + (size_t)x) * 4;
			const uint8_t noise = lcg_next_u8(seed) >> 3;
			p[0] = (uint8_t)(x * 255 / w_div);
			p[1] = (uint8_t)(y * 255 / h_div);
			p[2] = (uint8_t)(80 + noise);
			const uint8_t a = lcg_next_u8(seed);
			p[3] = alpha ? a : 0xFF;
		}
	}
}

static void webp_encode_one(int32_t width, int32_t height, bool alpha, bool lossless, uint32_t* seed,
                            df_array* out_file)
{
	df_array bgra;
	buf_init(&bgra);
	webp_make_bgra(width, height, alpha, seed, &bgra);
	uint8_t* out = NULL;
	const size_t size = lossless ? WebPEncodeLosslessBGRA(bgra.p, width, height, width * 4, &out)
	                             : WebPEncodeBGRA(bgra.p, width, height, width * 4, 80.0f, &out);
	if (out != NULL && size > 0)
	{
		buf_append_bytes(out_file, out, size);
		WebPFree(out);
	}
	buf_free(&bgra);
}

static void webp_with_chunks(df_array* file, dd_view_u8 exif, bool icc, bool xmp)
{
	const WebPData image = {file->p, file->count};
	WebPMux* mux = WebPMuxCreate(&image, 1);
	if (mux == NULL)
	{
		return;
	}
	if (exif.len > 0)
	{
		const WebPData chunk = {exif.p, exif.len};
		WebPMuxSetChunk(mux, "EXIF", &chunk, 1);
	}
	static const uint8_t profile[24] = {0,   0,   0,   24,  'n', 'o', 'n', 'e', 0,   0,   0,   0,
	                                    'm', 'n', 't', 'r', 'R', 'G', 'B', ' ', 'X', 'Y', 'Z', ' '};
	static const char packet[] = "<x:xmpmeta xmlns:x='adobe:ns:meta/'/>";
	if (icc)
	{
		const WebPData chunk = {profile, sizeof profile};
		WebPMuxSetChunk(mux, "ICCP", &chunk, 1);
	}
	if (xmp)
	{
		const WebPData chunk = {(const uint8_t*)packet, sizeof packet - 1};
		WebPMuxSetChunk(mux, "XMP ", &chunk, 1);
	}

	WebPData assembled = {NULL, 0};
	WebPMuxAssemble(mux, &assembled);
	buf_free(file);
	buf_init(file);
	if (assembled.bytes != NULL && assembled.size > 0)
	{
		buf_append_bytes(file, assembled.bytes, assembled.size);
	}
	WebPDataClear(&assembled);
	WebPMuxDelete(mux);
}

static void webp_make_animation(bool lossless, uint32_t* seed, df_array* out_file)
{
	WebPAnimEncoderOptions options;
	WebPAnimEncoderOptionsInit(&options);
	WebPAnimEncoder* encoder = WebPAnimEncoderNew(19, 13, &options);

	for (int frame = 0; frame < 3; ++frame)
	{
		df_array bgra;
		buf_init(&bgra);
		webp_make_bgra(19, 13, frame == 1, seed, &bgra);
		WebPPicture picture;
		WebPPictureInit(&picture);
		picture.width = 19;
		picture.height = 13;
		picture.use_argb = 1;
		WebPPictureImportBGRA(&picture, bgra.p, 19 * 4);
		WebPConfig config;
		WebPConfigInit(&config);
		config.lossless = lossless ? 1 : 0;
		WebPAnimEncoderAdd(encoder, &picture, frame * 100, &config);
		WebPPictureFree(&picture);
		buf_free(&bgra);
	}

	WebPAnimEncoderAdd(encoder, NULL, 300, NULL);
	WebPData assembled = {NULL, 0};
	WebPAnimEncoderAssemble(encoder, &assembled);
	if (assembled.bytes != NULL && assembled.size > 0)
	{
		buf_append_bytes(out_file, assembled.bytes, assembled.size);
	}
	WebPDataClear(&assembled);
	WebPAnimEncoderDelete(encoder);
}

static void webp_make_header_only(uint32_t width, uint32_t height, df_array* b)
{
	const uint32_t bits = (width - 1) | ((height - 1) << 14) | (UINT32_C(1) << 28);
	const uint8_t payload[12] =
		{0x2f, (uint8_t)bits, (uint8_t)(bits >> 8), (uint8_t)(bits >> 16), (uint8_t)(bits >> 24), 0, 0, 0, 0, 0, 0, 0};
	const uint8_t header[20] =
		{'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'L', (uint8_t)sizeof payload, 0, 0, 0};
	buf_append_bytes(b, header, sizeof header);
	buf_append_bytes(b, payload, sizeof payload);
	const uint32_t riff = (uint32_t)(b->count - 8);
	b->p[4] = (uint8_t)riff;
	b->p[5] = (uint8_t)(riff >> 8);
}

static void webp_sweep_run_one(dd_view_u8 bytes, const webp_request* req, bool recorded, int32_t* decodes,
                               int32_t* decoded, int32_t* recorded_outcomes, uint32_t* checksum,
                               uint32_t* shape_checksum)
{
	*decodes += 1;
	df_image* surface = df_load_webp(bytes, req->yuv, req->target, false);
	const bool is_null = surface == NULL;
	ld_size dims = {0, 0};
	int32_t format = -1;
	int32_t orientation = -1;
	int32_t color_space = -1;
	df_array rows;
	buf_init(&rows);

	if (surface != NULL)
	{
		dims = (ld_size){surface->pixels.width, surface->pixels.height};
		format = scan_parity_recorded_format(surface->pixels.format);
		orientation = (int32_t)surface->orientation;
		color_space = (surface->pixels.format == DD_PIXEL_NV12) ? (surface->limited_range ? 0 : 1) : 0;

		if (dims.width > 0 && dims.height > 0)
		{
			const bool nv12 = surface->pixels.format == DD_PIXEL_NV12;
			const size_t row_bytes = (size_t)dims.width * (nv12 ? 1 : 4);
			const int32_t row_count = dims.height + (nv12 ? dims.height / 2 : 0);
			for (int32_t y = 0; y < row_count; ++y)
			{
				const uint8_t* row = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
				buf_append_bytes(&rows, row, row_bytes);
			}
			*decoded += 1;
		}
		df_image_release(surface);
	}

	if (recorded)
	{
		char shape[DF_LINE_CAP];
		const int sn = snprintf(shape, sizeof shape,
		                        "threw false null %s %dx%d format %d orientation %d cs %d %zu bytes",
		                        is_null ? "true" : "false", dims.width, dims.height, format, orientation, color_space,
		                        rows.count);
		char full[DF_LINE_CAP];
		const int fn = snprintf(full, sizeof full, "%.*s %08x", sn > 0 ? sn : 0, shape, df_crc32c(buf_view(&rows)));
		if (sn > 0)
		{
			if (g_sweep_dump_active)
			{
				char lbl[32];
				(void)snprintf(lbl, sizeof lbl, "#%d", *recorded_outcomes);
				const dd_view_u8 view = g_sweep_dump_full && fn > 0
				                            ? dd_view_u8_make((const uint8_t*)full, (size_t)fn)
				                            : dd_view_u8_make((const uint8_t*)shape, (size_t)sn);
				g_sweep_dump_add(lbl, view);
			}
			*shape_checksum = crc32c_fold(*shape_checksum, shape, (size_t)sn);
		}
		if (fn > 0)
		{
			*checksum = crc32c_fold(*checksum, full, (size_t)fn);
		}
		*recorded_outcomes += 1;
	}
	buf_free(&rows);
}

static void should_decode_webps_as_load_webp_did(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);
	const size_t fixtures = found.count;
	scan_parity_add_extra_corpus(&found);

	df_array corpus;
	df_array_init(&corpus, sizeof(sweep_entry));
	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) == DD_OK && bytes.count >= 16 &&
		    lf_detect_image_format(buf_view(&bytes)) == LF_IMAGE_FORMAT_WEBP)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				e->bytes = bytes;
				e->recorded = i < fixtures;
			}
			else
			{
				buf_free(&bytes);
			}
		}
		else
		{
			buf_free(&bytes);
		}
	}
	df_array_free(&found);

	const size_t real_files = corpus.count;

	static const ld_size sizes[8] = {{37, 23}, {38, 24}, {1, 1}, {2, 2}, {3, 1}, {1, 3}, {64, 48}, {17, 1}};
	uint32_t seed = 31337;
	int32_t n = 0;

	for (size_t si = 0; si < 8; ++si)
	{
		for (int ll = 0; ll < 2; ++ll)
		{
			for (int al = 0; al < 2; ++al)
			{
				df_array file;
				buf_init(&file);
				webp_encode_one(sizes[si].width, sizes[si].height, al != 0, ll != 0, &seed, &file);
				if ((n % 3) != 0 || (n % 5) == 0)
				{
					df_array exif;
					buf_init(&exif);
					if ((n % 3) != 0)
					{
						if ((n % 2) == 0)
						{
							buf_append_bytes(&exif, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
						}
						const df_orientation_exif oe = df_make_orientation_exif((dd_orientation)(1 + n % 8));
						buf_append_bytes(&exif, oe.bytes, sizeof oe.bytes);
					}
					webp_with_chunks(&file, buf_view(&exif), (n % 5) == 0, (n % 4) == 1);
					buf_free(&exif);
				}
				sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
				if (e != NULL)
				{
					e->bytes = file;
					e->recorded = true;
				}
				else
				{
					buf_free(&file);
				}
				n += 1;
			}
		}
	}

	for (int ll = 0; ll < 2; ++ll)
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			webp_make_animation(ll != 0, &seed, &e->bytes);
			e->recorded = true;
		}
	}
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			webp_make_header_only(16383, 16383, &e->bytes);
			e->recorded = true;
		}
	}
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			webp_make_header_only(3000, 2000, &e->bytes);
			e->recorded = true;
		}
	}

	static const webp_request requests[9] = {
		{false, {0, 0}}, {true, {0, 0}},       {false, {320, 240}}, {true, {320, 240}}, {false, {33, 17}},
		{false, {1, 1}}, {true, {5000, 5000}}, {false, {0, 100}},   {true, {64, 0}},
	};

	int32_t decodes = 0;
	int32_t decoded = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;
	uint32_t shape_checksum = 0;
	g_sweep_dump_init();

	for (size_t i = 0; i < corpus.count; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_at(&corpus, i);
		for (size_t ri = 0; ri < 9; ++ri)
		{
			webp_sweep_run_one(buf_view(&e->bytes), &requests[ri], e->recorded, &decodes, &decoded, &recorded_outcomes,
			                   &checksum, &shape_checksum);
		}

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(e->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			for (size_t ri = 0; ri < 9; ++ri)
			{
				webp_sweep_run_one(dd_view_u8_make(e->bytes.p, cuts[c]), &requests[ri], e->recorded, &decodes, &decoded,
				                   &recorded_outcomes, &checksum, &shape_checksum);
			}
		}

		if (e->bytes.count > 16)
		{
			for (uint64_t k = 0; k < 48; ++k)
			{
				const size_t at = scan_parity_corruption_position(k, e->bytes.count);
				const uint8_t original = e->bytes.p[at];
				const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
				if (val != original)
				{
					e->bytes.p[at] = val;
					for (size_t ri = 0; ri < 9; ++ri)
					{
						webp_sweep_run_one(buf_view(&e->bytes), &requests[ri], e->recorded, &decodes, &decoded,
						                   &recorded_outcomes, &checksum, &shape_checksum);
					}
					e->bytes.p[at] = original;
				}
			}
		}

		buf_free(&e->bytes);
	}
	g_sweep_dump_flush();
	df_array_free(&corpus);

	df_expect_bool_eq(t, true, real_files >= 1, "the fixtures hold a WebP", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, decoded > 1000, "much of what is decoded decodes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 20331, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	/* Taken from the C++, but for the variants whose corruption leaves the EXIF orientation 0, which no picture has:
	   libfiles reads it as upright (1), where the C++ libfiles passed the 0 on. */
	char exp_shape[16];
	char got_shape[16];
	(void)snprintf(exp_shape, sizeof exp_shape, "%08x", UINT32_C(0x322127d7));
	(void)snprintf(got_shape, sizeof got_shape, "%08x", shape_checksum);
	df_expect_text_ieq(t, df_cs(exp_shape), df_cs(got_shape), "every outcome decodes to the shape it did", __FILE__,
	                   __LINE__);

	if (scan_parity_as_recorded())
	{
		/* Taken from the C++, but for the corrupted variants whose EXIF orientation is 0 or above 8 (such as
		   0xFF08, 0xFF04, and 255): libfiles reads them as upright (1), where C++ passed 0/255 on or truncated
		   to uint8_t. */
		char exp_hex[16];
		char got_hex[16];
		(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0xed5fdfb0));
		(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
		df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
		                   "every outcome is the one load_webp had, an animation's first frame aside", __FILE__,
		                   __LINE__);
	}
}

// An animated WebP shows its first frame. Its picture is never written back over it, which would keep that
// frame alone: a turn or an edit in place is refused and the file left as it was, while a copy - a
// conversion - is made from the frame shown.
static bool update_animation(df_files* ff, dd_string path, dd_string out, const df_image_edits* edits)
{
	df_file_update_result result = df_files_update(ff, path, out, NULL, edits, NULL, false, df_string_empty(),
	                                               df_string_empty(), NULL, NULL);
	const bool valid = edits == NULL ? df_file_op_result_success(&result.op)
	                                 : df_file_op_result_failed(&result.op) &&
	                                       txt_contains(df_cs(result.op.error_message), df_cs("animation"));
	df_file_update_result_free(&result);
	return valid;
}

static void should_show_an_animation_and_never_write_it_back_as_one_frame(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 2 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	uint32_t seed = 7;
	const dd_string path = df_test_temps_next_path(df_cs(".webp"), dd_slice_of(paths[0], sizeof paths[0]));
	df_array animated;
	buf_init(&animated);
	webp_make_animation(false, &seed, &animated);
	df_expect_bool_eq(t, true, df_test_write_file(path, buf_view(&animated)), "written", __FILE__, __LINE__);

	df_files ff;
	df_files_init(&ff);
	df_file_scan_result scanned = df_ff_scan_file(&ff, path, df_string_empty());
	df_expect_bool_eq(t, true, scanned.animated, "scanned as an animation", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);

	df_file_load_result loaded = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	const df_image* loaded_surface = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                                DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, loaded.success && loaded_surface != NULL, "its first frame shows", __FILE__, __LINE__);
	if (loaded_surface != NULL)
	{
		df_image_release(loaded_surface);
	}
	df_file_load_result_free(&loaded);

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.scale = (ld_size){8, 8};
	df_expect_bool_eq(t, true, update_animation(&ff, path, path, &edits), "a rewrite in place is refused, and says why",
	                  __FILE__, __LINE__);

	df_array after;
	buf_init(&after);
	(void)df_test_read_file(path, &after);
	df_expect_bool_eq(t, true, dd_view_u8_eq(buf_view(&after), buf_view(&animated)), "the file is as it was", __FILE__,
	                  __LINE__);
	buf_free(&after);

	const dd_string copy = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(paths[1], sizeof paths[1]));
	df_expect_bool_eq(t, true, update_animation(&ff, path, copy, NULL), "a copy is made of the frame shown", __FILE__,
	                  __LINE__);

	df_files_free(&ff);
	buf_free(&animated);
	dd_free(t->alloc, paths, 2 * sizeof *paths);
}

/* ---- HEIF sweep ---------------------------------------------------------------------------------------------- */

typedef struct heif_surface_outcome
{
	bool threw;
	bool is_null;
	ld_size dimensions;
	int32_t format;
	int32_t orientation;
	df_array rows; /* uint8_t */
} heif_surface_outcome;

static void heif_capture(const df_image* surface, heif_surface_outcome* o)
{
	memset(o, 0, sizeof *o);
	o->format = -1;
	o->orientation = -1;
	buf_init(&o->rows);
	o->is_null = surface == NULL;
	if (surface == NULL)
	{
		return;
	}
	o->dimensions = (ld_size){surface->pixels.width, surface->pixels.height};
	o->format = scan_parity_recorded_format(surface->pixels.format);
	o->orientation = (int32_t)surface->orientation;
	if (o->dimensions.width <= 0 || o->dimensions.height <= 0)
	{
		return;
	}
	const size_t row_bytes = (size_t)o->dimensions.width * 4;
	for (int32_t y = 0; y < o->dimensions.height; ++y)
	{
		const uint8_t* row = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
		buf_append_bytes(&o->rows, row, row_bytes);
	}
}

static void heif_describe_surface(const heif_surface_outcome* o, df_array* out)
{
	char line[DF_LINE_CAP];
	const int n = snprintf(line, sizeof line, "threw %s null %s %dx%d format %d orientation %d %zu bytes %08x",
	                       o->threw ? "true" : "false", o->is_null ? "true" : "false", o->dimensions.width,
	                       o->dimensions.height, o->format, o->orientation, o->rows.count,
	                       df_crc32c(buf_view(&o->rows)));
	if (n > 0)
	{
		buf_append_bytes(out, line, (size_t)n);
	}
}

static struct heif_error heif_write_to(struct heif_context* ctx, const void* data, size_t size, void* userdata)
{
	(void)ctx;
	df_array* out = (df_array*)userdata;
	buf_append_bytes(out, data, size);
	const struct heif_error err = {heif_error_Ok, heif_suberror_Unspecified, ""};
	return err;
}

static void heif_written(struct heif_context* ctx, df_array* out)
{
	struct heif_writer writer;
	memset(&writer, 0, sizeof writer);
	writer.writer_api_version = 1;
	writer.write = heif_write_to;
	(void)heif_context_write(ctx, &writer, out);
}

static struct heif_image* heif_make_test_image(int32_t width, int32_t height, bool alpha, uint32_t* seed)
{
	struct heif_image* image = NULL;
	(void)heif_image_create((int)width, (int)height, heif_colorspace_RGB,
	                        alpha ? heif_chroma_interleaved_RGBA : heif_chroma_interleaved_RGB, &image);
	(void)heif_image_add_plane(image, heif_channel_interleaved, (int)width, (int)height, 8);
	int stride = 0;
	uint8_t* plane = heif_image_get_plane(image, heif_channel_interleaved, &stride);
	const int32_t channels = alpha ? 4 : 3;

	for (int32_t y = 0; y < height; ++y)
	{
		for (int32_t x = 0; x < width * channels; ++x)
		{
			plane[(size_t)y * (size_t)stride + (size_t)x] = lcg_next_u8(seed);
		}
	}
	return image;
}

typedef struct heif_spec
{
	int32_t width;
	int32_t height;
	bool alpha;
	enum heif_orientation orientation;
	uint16_t exif_orientation;
	bool thumbnail;
	enum heif_orientation thumbnail_orientation;
} heif_spec;

static void heif_make_file(const heif_spec* s, uint32_t* seed, df_array* out)
{
	struct heif_image* image = heif_make_test_image(s->width, s->height, s->alpha, seed);
	struct heif_context* ctx = heif_context_alloc();
	struct heif_encoder* encoder = NULL;
	(void)heif_context_get_encoder_for_format(ctx, heif_compression_uncompressed, &encoder);
	struct heif_encoding_options* options = heif_encoding_options_alloc();
	options->image_orientation = s->orientation;

	struct heif_image_handle* handle = NULL;
	(void)heif_context_encode_image(ctx, image, encoder, options, &handle);

	if (s->exif_orientation != 0)
	{
		const df_orientation_exif exif = df_make_orientation_exif((dd_orientation)s->exif_orientation);
		(void)heif_context_add_exif_metadata(ctx, handle, exif.bytes, (int)sizeof exif.bytes);
	}
	if (s->thumbnail)
	{
		options->image_orientation = s->thumbnail_orientation;
		struct heif_image_handle* thumbnail = NULL;
		const int32_t max_side = s->width > s->height ? s->width : s->height;
		(void)heif_context_encode_thumbnail(ctx, image, handle, encoder, options, (int)(max_side / 2), &thumbnail);
		heif_image_handle_release(thumbnail);
	}

	heif_written(ctx, out);
	heif_image_handle_release(handle);
	heif_encoding_options_free(options);
	heif_encoder_release(encoder);
	heif_context_free(ctx);
	heif_image_release(image);
}

static void heif_make_associated_alpha(int32_t width, int32_t height, uint32_t* seed, df_array* out)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_encoder* encoder = NULL;
	(void)heif_context_get_encoder_for_format(ctx, heif_compression_uncompressed, &encoder);

	struct heif_image* image = heif_make_test_image(width, height, false, seed);
	heif_image_set_premultiplied_alpha(image, 1);
	struct heif_image_handle* handle = NULL;
	(void)heif_context_encode_image(ctx, image, encoder, NULL, &handle);

	struct heif_image* alpha = NULL;
	(void)heif_image_create((int)width, (int)height, heif_colorspace_monochrome, heif_chroma_monochrome, &alpha);
	(void)heif_image_add_plane(alpha, heif_channel_Y, (int)width, (int)height, 8);
	int stride = 0;
	uint8_t* plane = heif_image_get_plane(alpha, heif_channel_Y, &stride);

	for (int32_t y = 0; y < height; ++y)
	{
		for (int32_t x = 0; x < width; ++x)
		{
			const uint8_t pick = lcg_next_u8(seed);
			plane[(size_t)y * (size_t)stride + (size_t)x] = pick < 32 ? 0 : (pick < 64 ? 255 : pick);
		}
	}

	struct heif_image_handle* alpha_handle = NULL;
	(void)heif_context_encode_image(ctx, alpha, encoder, NULL, &alpha_handle);
	const heif_item_id image_id = heif_image_handle_get_item_id(handle);
	const heif_item_id alpha_id = heif_image_handle_get_item_id(alpha_handle);
	static const uint8_t alpha_type[] = "\0\0\0\0urn:mpeg:mpegB:cicp:systems:auxiliary:alpha";
	(void)heif_item_add_raw_property(ctx, alpha_id, heif_fourcc('a', 'u', 'x', 'C'), NULL, alpha_type,
	                                 (int)sizeof alpha_type, 1, NULL);
	(void)heif_context_add_item_reference(ctx, heif_fourcc('a', 'u', 'x', 'l'), alpha_id, image_id);
	(void)heif_context_add_item_reference(ctx, heif_fourcc('p', 'r', 'e', 'm'), image_id, alpha_id);

	heif_written(ctx, out);
	heif_image_handle_release(alpha_handle);
	heif_image_release(alpha);
	heif_image_handle_release(handle);
	heif_image_release(image);
	heif_encoder_release(encoder);
	heif_context_free(ctx);
}

static void heif_sweep_run_one(dd_view_u8 bytes, bool recorded, int32_t* decodes, int32_t* decoded, int32_t* thumbnails,
                               int32_t* recorded_outcomes, uint32_t* checksum)
{
	*decodes += 1;

	df_load_diagnostic diagnostic;
	memset(&diagnostic, 0, sizeof diagnostic);
	df_image* img = df_load_heif(bytes, &diagnostic, NULL, false);
	heif_surface_outcome img_out;
	heif_capture(img, &img_out);
	if (img != NULL)
	{
		df_image_release(img);
	}
	if (img_out.rows.count > 0)
	{
		*decoded += 1;
	}

	df_files ff;
	df_files_init(&ff);
	mem_reader_ctx rctx;
	const dd_file_reader reader = make_mem_reader(&rctx, bytes);
	df_file_scan_result scanned = df_scan_heif_libfiles(&reader, LF_SCAN_INTENT_INDEX, true, &ff);
	heif_surface_outcome thumb_out;
	heif_capture(scanned.thumbnail_surface, &thumb_out);
	const bool thumb_upright = scanned.thumbnail_surface != NULL && scanned.thumbnail_orientation_applied;
	df_file_scan_result_free(&scanned);
	df_files_free(&ff);
	if (thumb_out.rows.count > 0)
	{
		*thumbnails += 1;
	}

	if (recorded)
	{
		df_array desc;
		buf_init(&desc);
		buf_append_cstr(&desc, "image ");
		heif_describe_surface(&img_out, &desc);
		char mid[128];
		const int mn = snprintf(mid, sizeof mid, " source %dx%d over budget %s thumbnail ",
		                        diagnostic.source_dimensions.width, diagnostic.source_dimensions.height,
		                        diagnostic.over_budget ? "true" : "false");
		if (mn > 0)
		{
			buf_append_bytes(&desc, mid, (size_t)mn);
		}
		heif_describe_surface(&thumb_out, &desc);
		char tail[32];
		const int tn = snprintf(tail, sizeof tail, " upright %s", thumb_upright ? "true" : "false");
		if (tn > 0)
		{
			buf_append_bytes(&desc, tail, (size_t)tn);
		}
		if (g_sweep_dump_active)
		{
			char lbl[32];
			(void)snprintf(lbl, sizeof lbl, "#%d", *recorded_outcomes);
			g_sweep_dump_add(lbl, buf_view(&desc));
		}
		*checksum = crc32c_fold(*checksum, desc.p, desc.count);
		*recorded_outcomes += 1;
		buf_free(&desc);
	}

	buf_free(&img_out.rows);
	buf_free(&thumb_out.rows);
}

static void should_decode_heifs_as_load_heif_did(dd_test* t)
{
	const sys_environment_facts facts = sys_environment_facts_now();
	const bool pin_dav1d = facts.process == SYS_ARCH_X64 || facts.process == SYS_ARCH_X86;
	if (pin_dav1d)
	{
		dav1d_set_cpu_flags_mask((UINT32_C(1) << 0) | (UINT32_C(1) << 1) | (UINT32_C(1) << 2));
	}

	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);
	const size_t fixtures = found.count;
	scan_parity_add_extra_corpus(&found);

	df_array corpus;
	df_array_init(&corpus, sizeof(sweep_entry));
	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) == DD_OK && bytes.count >= 16 &&
		    lf_detect_image_format(buf_view(&bytes)) == LF_IMAGE_FORMAT_HEIF)
		{
			sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
			if (e != NULL)
			{
				e->bytes = bytes;
				e->recorded = i < fixtures;
			}
			else
			{
				buf_free(&bytes);
			}
		}
		else
		{
			buf_free(&bytes);
		}
	}
	df_array_free(&found);

	const size_t real_files = corpus.count;

	static const ld_size sizes[4] = {{7, 5}, {16, 8}, {1, 1}, {33, 17}};
	static const enum heif_orientation turns[4] = {
		heif_orientation_normal,
		heif_orientation_rotate_90_cw,
		heif_orientation_flip_horizontally,
		heif_orientation_rotate_270_cw,
	};
	uint32_t seed = 2026;
	int32_t n = 0;

	for (size_t si = 0; si < 4; ++si)
	{
		for (int al = 0; al < 2; ++al)
		{
			for (size_t ti = 0; ti < 4; ++ti)
			{
				heif_spec s;
				s.width = sizes[si].width;
				s.height = sizes[si].height;
				s.alpha = al != 0;
				s.orientation = turns[ti];
				s.exif_orientation = (uint16_t)((n % 3) == 0 ? 0 : 1 + n % 8);
				s.thumbnail = s.width > 1 && (n % 2) == 0;
				s.thumbnail_orientation = (n % 4) == 0 ? heif_orientation_rotate_180 : heif_orientation_normal;

				sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
				if (e != NULL)
				{
					buf_init(&e->bytes);
					heif_make_file(&s, &seed, &e->bytes);
					e->recorded = true;
				}
				n += 1;
			}
		}
	}
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			heif_make_associated_alpha(2, 1, &seed, &e->bytes);
			e->recorded = true;
		}
	}
	{
		sweep_entry* e = (sweep_entry*)df_array_push(&corpus);
		if (e != NULL)
		{
			buf_init(&e->bytes);
			heif_make_associated_alpha(13, 7, &seed, &e->bytes);
			e->recorded = true;
		}
	}

	int32_t decodes = 0;
	int32_t decoded = 0;
	int32_t thumbnails = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;
	g_sweep_dump_init();

	for (size_t i = 0; i < corpus.count; ++i)
	{
		sweep_entry* e = (sweep_entry*)df_array_at(&corpus, i);
		heif_sweep_run_one(buf_view(&e->bytes), e->recorded, &decodes, &decoded, &thumbnails, &recorded_outcomes,
		                   &checksum);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(e->bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			heif_sweep_run_one(dd_view_u8_make(e->bytes.p, cuts[c]), e->recorded, &decodes, &decoded, &thumbnails,
			                   &recorded_outcomes, &checksum);
		}

		if (e->bytes.count > 16)
		{
			for (uint64_t k = 0; k < 48; ++k)
			{
				const size_t at = scan_parity_corruption_position(k, e->bytes.count);
				const uint8_t original = e->bytes.p[at];
				const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
				if (val != original)
				{
					e->bytes.p[at] = val;
					heif_sweep_run_one(buf_view(&e->bytes), e->recorded, &decodes, &decoded, &thumbnails,
					                   &recorded_outcomes, &checksum);
					e->bytes.p[at] = original;
				}
			}
		}

		buf_free(&e->bytes);
	}
	g_sweep_dump_flush();
	df_array_free(&corpus);

	if (pin_dav1d)
	{
		dav1d_set_cpu_flags_mask(~UINT32_C(0));
	}

	df_expect_bool_eq(t, true, real_files >= 2, "the fixtures hold HEIF and AVIF", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, decoded > 1000, "much of what is decoded decodes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2347, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	if (scan_parity_as_recorded())
	{
		/* Taken from the C++ (0x2999784a), but for item #1267 (1x1 alpha false turn 1 #16, variant 44): its
		   corrupted EXIF orientation is 0, which no picture has, and C libfiles normalises it to upright (1),
		   where the C++ libfiles passed the 0 on. */
		char exp_hex[16];
		char got_hex[16];
		(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0xed0b75e0));
		(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
		df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex), "every outcome matches libheif 1.23.7's recovery record",
		                   __FILE__, __LINE__);
	}
}

/* ---- JXL sweep ----------------------------------------------------------------------------------------------- */

static void jxl_sweep_run_one(dd_view_u8 bytes, bool exact, int32_t* decoded, int32_t* recorded_outcomes,
                              uint32_t* checksum)
{
	df_load_diagnostic diagnostic;
	memset(&diagnostic, 0, sizeof diagnostic);
	df_image* surface = df_load_jxl(bytes, &diagnostic, NULL);
	const bool is_null = surface == NULL;
	ld_size dims = {0, 0};
	int32_t format = -1;
	int32_t orientation = -1;
	df_array rows;
	buf_init(&rows);

	if (surface != NULL)
	{
		dims = (ld_size){surface->pixels.width, surface->pixels.height};
		format = scan_parity_recorded_format(surface->pixels.format);
		orientation = (int32_t)surface->orientation;
		const size_t row_bytes = (size_t)dims.width * 4;
		for (int32_t y = 0; y < dims.height; ++y)
		{
			const uint8_t* row = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
			buf_append_bytes(&rows, row, row_bytes);
		}
		if (rows.count > 0)
		{
			*decoded += 1;
		}
		df_image_release(surface);
	}

	char desc[DF_LINE_CAP];
	const uint32_t row_crc = exact ? df_crc32c(buf_view(&rows)) : 0u;
	const int n =
		snprintf(desc, sizeof desc,
	             "threw false null %s %dx%d format %d orientation %d %zu bytes %08x source %dx%d over budget %s",
	             is_null ? "true" : "false", dims.width, dims.height, format, orientation, rows.count, row_crc,
	             diagnostic.source_dimensions.width, diagnostic.source_dimensions.height,
	             diagnostic.over_budget ? "true" : "false");
	if (n > 0)
	{
		*checksum = crc32c_fold(*checksum, desc, (size_t)n);
	}
	*recorded_outcomes += 1;
	buf_free(&rows);
}

static void should_decode_jxls_as_load_jxl_did(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 4 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	df_array found;
	df_array_init(&found, sizeof(dd_string));
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(paths[0], sizeof paths[0])), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(paths[1], sizeof paths[1])), &found);
	const size_t fixtures = found.count;
	const dd_string tg = df_test_generated_folder(dd_slice_of(paths[2], sizeof paths[2]));
	scan_parity_add_folder(join_path(tg, df_cs("jxl"), dd_slice_of(paths[3], sizeof paths[3])), &found);

	int32_t files = 0;
	int32_t decoded = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) != DD_OK || bytes.count < 16 ||
		    lf_detect_image_format(buf_view(&bytes)) != LF_IMAGE_FORMAT_JXL)
		{
			buf_free(&bytes);
			continue;
		}
		files += 1;
		const bool exact = i >= fixtures;

		jxl_sweep_run_one(buf_view(&bytes), exact, &decoded, &recorded_outcomes, &checksum);

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			jxl_sweep_run_one(dd_view_u8_make(bytes.p, cuts[c]), exact, &decoded, &recorded_outcomes, &checksum);
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, bytes.count);
			const uint8_t original = bytes.p[at];
			const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
			if (val != original)
			{
				bytes.p[at] = val;
				jxl_sweep_run_one(buf_view(&bytes), exact, &decoded, &recorded_outcomes, &checksum);
				bytes.p[at] = original;
			}
		}

		buf_free(&bytes);
	}
	df_array_free(&found);

	df_expect_i32_eq(t, 23, files, "the fixture and the generated files are all there", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, decoded > 400, "much of what is decoded decodes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1526, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x8b7c5828));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "every outcome is the one load_jxl had before it moved to libfiles", __FILE__, __LINE__);
	dd_free(t->alloc, paths, 4 * sizeof *paths);
}

/* ---- RAW load sweep ------------------------------------------------------------------------------------------ */

static void raw_sweep_run_modes(dd_string path, bool develop, int32_t* loaded, int32_t* too_large,
                                int32_t* recorded_outcomes, uint32_t* checksum)
{
	static const struct
	{
		bool preview;
		bool tiny_budget;
	} modes[4] = {{true, true}, {false, true}, {true, false}, {false, false}};

	for (size_t mi = 0; mi < 4; ++mi)
	{
		if (!modes[mi].tiny_budget && !develop)
		{
			continue;
		}
		const int64_t restore_budget = df_render_max_decode_bytes();
		if (modes[mi].tiny_budget)
		{
			df_render_set_max_decode_bytes(64 * 1024);
		}

		df_file_load_result r = df_load_raw(path, modes[mi].preview, false);
		df_render_set_max_decode_bytes(restore_budget);

		if (r.success)
		{
			*loaded += 1;
		}
		if (r.reason == DF_LOAD_FAILURE_TOO_LARGE)
		{
			*too_large += 1;
		}

		const int32_t image_state = r.i != NULL ? (df_encoded_image_is_valid(r.i) ? 2 : 1) : 0;
		const int32_t image_fmt = r.i != NULL ? (int32_t)r.i->format : -1;
		const ld_size image_dims = r.i != NULL ? r.i->dimensions : (ld_size){0, 0};
		const int32_t image_orient = r.i != NULL ? (int32_t)r.i->orientation : -1;
		const dd_view_u8 idata = r.i != NULL ? df_encoded_image_data(r.i) : dd_view_u8_make(NULL, 0);
		const uint32_t image_crc = r.i != NULL ? df_crc32c(idata) : 0u;

		const bool s_valid = r.s != NULL && r.s->pixels.width > 0 && r.s->pixels.height > 0;
		const int32_t surface_state = r.s != NULL ? (s_valid ? 2 : 1) : 0;
		const ld_size surface_dims = r.s != NULL ? (ld_size){r.s->pixels.width, r.s->pixels.height} : (ld_size){0, 0};
		const int32_t surface_fmt = r.s != NULL ? scan_parity_recorded_format(r.s->pixels.format) : -1;
		const int32_t surface_orient = r.s != NULL ? (int32_t)r.s->orientation : -1;
		uint32_t rows_crc = 0;
		if (surface_state == 2)
		{
			const size_t row_bytes = (size_t)surface_dims.width * 4;
			for (int32_t y = 0; y < surface_dims.height; ++y)
			{
				rows_crc = txt_number_crc32c_update(rows_crc,
				                                    dd_view_u8_make(r.s->pixels.pixels +
				                                                        (size_t)y * (size_t)r.s->pixels.stride,
				                                                    row_bytes));
			}
		}

		char desc[DF_MESSAGE_CAP];
		const int n = snprintf(
			desc, sizeof desc,
			"%s %s threw false success %s preview %s reason %d source %dx%d jpeg %s empty %s image %d format %d "
			"%dx%d orientation %d %zu bytes %08x surface %d format %d %dx%d orientation %d rows %08x",
			modes[mi].preview ? "true" : "false", modes[mi].tiny_budget ? "true" : "false",
			r.success ? "true" : "false", r.is_preview ? "true" : "false", (int)r.reason, r.source_dimensions.width,
			r.source_dimensions.height, df_file_load_result_is_jpeg(&r) ? "true" : "false",
			df_file_load_result_is_empty(&r) ? "true" : "false", image_state, image_fmt, image_dims.width,
			image_dims.height, image_orient, idata.len, image_crc, surface_state, surface_fmt, surface_dims.width,
			surface_dims.height, surface_orient, rows_crc);
		if (g_sweep_dump_active)
		{
			char lbl[32];
			(void)snprintf(lbl, sizeof lbl, "#%d", *recorded_outcomes);
			g_sweep_dump_add(lbl, dd_view_u8_make((const uint8_t*)desc, (size_t)n));
		}
		if (n > 0)
		{
			*checksum = crc32c_fold(*checksum, desc, (size_t)n);
		}
		*recorded_outcomes += 1;

		df_file_load_result_free(&r);
	}
}

static void should_load_raws_as_load_raw_did(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);

	int32_t files = 0;
	int32_t loaded = 0;
	int32_t too_large = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;
	g_sweep_dump_init();

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string src_path = *(const dd_string*)df_array_at(&found, i);
		if (!df_file_type_has_trait(df_files_file_type_from_name(src_path), DF_FILE_TRAIT_RAW))
		{
			continue;
		}
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(src_path, &bytes) != DD_OK)
		{
			buf_free(&bytes);
			continue;
		}
		files += 1;

		uint8_t tmp_buf[DF_PATH_CAP];
		const dd_string tmp_path = df_test_temps_next_path(path_ext_part(src_path),
		                                                   dd_slice_of(tmp_buf, sizeof tmp_buf));

		if (df_test_write_file(tmp_path, buf_view(&bytes)))
		{
			raw_sweep_run_modes(tmp_path, true, &loaded, &too_large, &recorded_outcomes, &checksum);
		}

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			if (df_test_write_file(tmp_path, dd_view_u8_make(bytes.p, cuts[c])))
			{
				raw_sweep_run_modes(tmp_path, cuts[c] == bytes.count / 2 || cuts[c] == bytes.count - 1, &loaded,
				                    &too_large, &recorded_outcomes, &checksum);
			}
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, bytes.count);
			const uint8_t original = bytes.p[at];
			const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
			if (val != original)
			{
				bytes.p[at] = val;
				if (df_test_write_file(tmp_path, buf_view(&bytes)))
				{
					raw_sweep_run_modes(tmp_path, (k % 8) == 0, &loaded, &too_large, &recorded_outcomes, &checksum);
				}
			}
			bytes.p[at] = original;
		}

		buf_free(&bytes);
	}
	g_sweep_dump_flush();
	df_array_free(&found);

	df_expect_i32_eq(t, 2, files, "the fixtures' raw files are all there", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, loaded > 100 && too_large > 100,
	                  "much of what is loaded loads, and much is refused for its size", __FILE__, __LINE__);
	df_expect_i32_eq(t, 352, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	if (scan_parity_as_recorded())
	{
		char exp_hex[16];
		char got_hex[16];
		(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x0e50588f));
		(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
		df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex), "every outcome is the one recorded", __FILE__, __LINE__);
	}
}

static void expect_raw_result_copy(dd_test* t, const df_file_load_result* loaded)
{
	df_file_load_result copy;
	df_file_load_result_init(&copy);
	/* Report an invalid result without tripping df_array_copy's assertion in the runner. */
	if (df_expect_bool_eq(t, true, copy.signal.profile.stride == loaded->signal.profile.stride,
	                      "the RAW result can be copied for display", __FILE__, __LINE__))
	{
		if (DD_EXPECT_OK(t, df_file_load_result_copy(&copy, loaded)))
		{
			DD_EXPECT(t, copy.success && copy.is_preview == loaded->is_preview && copy.i == loaded->i &&
			                 copy.s == loaded->s);
		}
	}
	df_file_load_result_free(&copy);
}

// A raw file turned by its camera keeps its preview unturned, as the sensor saw it, and the preview takes
// the raw data's turn; the fixtures are all upright, so one is given a quarter turn. Its first Orientation
// entry - a short, one of them, little-endian - is IFD0's, which LibRaw takes the flip from.
static void should_turn_a_raw_preview_as_its_raw_data(dd_test* t)
{
	uint8_t tf_buf[DF_PATH_CAP];
	const dd_string tf = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src_path = join_path(tf, df_cs("Gherkin.CR2"), dd_slice_of(src_buf, sizeof src_buf));
	df_array bytes;
	buf_init(&bytes);
	(void)df_test_read_file(src_path, &bytes);

	static const uint8_t orientation_entry[8] = {0x12, 0x01, 3, 0, 1, 0, 0, 0};
	size_t found_at = bytes.count;
	for (size_t i = 0; i + 10 <= bytes.count; ++i)
	{
		if (memcmp(bytes.p + i, orientation_entry, sizeof orientation_entry) == 0)
		{
			found_at = i;
			break;
		}
	}
	if (!df_expect_bool_eq(t, true, found_at + 10 <= bytes.count, "the fixture states an orientation", __FILE__,
	                       __LINE__))
	{
		buf_free(&bytes);
		return;
	}

	bytes.p[found_at + 8] = (uint8_t)DD_ORIENTATION_RIGHT_TOP;
	bytes.p[found_at + 9] = 0;

	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".CR2"), dd_slice_of(pbuf, sizeof pbuf));
	df_expect_bool_eq(t, true, df_test_write_file(path, buf_view(&bytes)), "the turned fixture is written", __FILE__,
	                  __LINE__);
	buf_free(&bytes);

	df_file_load_result preview = df_load_raw(path, true, false);
	df_expect_bool_eq(t, true, preview.success && preview.is_preview && df_encoded_image_is_valid(preview.i),
	                  "the preview loads", __FILE__, __LINE__);
	if (preview.i != NULL)
	{
		df_expect_bool_eq(t, true, preview.i->dimensions.width > preview.i->dimensions.height,
		                  "the preview is stored unturned", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_RIGHT_TOP, (int32_t)df_file_load_result_orientation(&preview),
	                 "the preview is turned as the raw data is", __FILE__, __LINE__);
	expect_raw_result_copy(t, &preview);
	df_file_load_result_free(&preview);

	df_file_load_result developed = df_load_raw(path, false, false);
	df_expect_bool_eq(t, true,
	                  developed.success && !developed.is_preview && developed.s != NULL &&
	                      developed.s->pixels.width > 0,
	                  "the raw data develops", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_RIGHT_TOP, (int32_t)df_file_load_result_orientation(&developed),
	                 "the development is turned as the raw data is", __FILE__, __LINE__);
	expect_raw_result_copy(t, &developed);
	df_file_load_result_free(&developed);

	df_files ff;
	df_files_init(&ff);
	df_file_scan_result scanned = df_files_scan_file(&ff, path, true, df_files_file_type_from_name(path),
	                                                 df_string_empty(), (ld_size){320, 320}, LF_SCAN_INTENT_INDEX,
	                                                 false);
	df_expect_bool_eq(t, true, scanned.thumbnail_surface != NULL && scanned.thumbnail_surface->pixels.width > 0,
	                  "the scan's thumbnail is decoded", __FILE__, __LINE__);
	if (scanned.thumbnail_surface != NULL)
	{
		df_expect_bool_eq(t, true, scanned.thumbnail_surface->pixels.width > scanned.thumbnail_surface->pixels.height,
		                  "the scan's thumbnail is stored unturned", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_RIGHT_TOP, (int32_t)scanned.thumbnail_surface->orientation,
		                 "the scan's thumbnail is turned as the raw data is", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, (int32_t)DD_ORIENTATION_RIGHT_TOP, (int32_t)scanned.orientation,
	                 "the scan gives the raw data's turn", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);
	df_files_free(&ff);
}

/* ---- RAW scan sweep ------------------------------------------------------------------------------------------ */

static void raw_scan_sweep_run_modes(dd_string path, int32_t* scanned, int32_t* recorded_outcomes, uint32_t* checksum)
{
	static const struct
	{
		bool inspect;
		bool thumbnail;
		ld_size max;
	} modes[4] = {
		{false, false, {0, 0}},
		{true, false, {0, 0}},
		{false, true, {320, 320}},
		{true, true, {0, 0}},
	};

	for (size_t mi = 0; mi < 4; ++mi)
	{
		df_files ff;
		df_files_init(&ff);
		const df_file_type_ref ft = df_files_file_type_from_name(path);
		df_file_scan_result r = df_files_scan_file(&ff, path, modes[mi].thumbnail, ft, df_string_empty(), modes[mi].max,
		                                           modes[mi].inspect ? LF_SCAN_INTENT_INSPECT : LF_SCAN_INTENT_INDEX,
		                                           false);
		if (r.success)
		{
			*scanned += 1;
		}

		df_array listing;
		buf_init(&listing);
		for (size_t ri = 0; ri < r.libraw_metadata.items.count; ++ri)
		{
			const df_metadata_kv* row = (const df_metadata_kv*)df_array_at(&r.libraw_metadata.items, ri);
			const dd_string val = dd_string_eq(row->key, df_cs("Timestamp")) ? df_string_empty() : row->value;
			char rline[DF_MESSAGE_CAP];
			const int rn = snprintf(rline, sizeof rline, "%.*s\t%.*s\t%.*s\t%d\t%s\n", (int)row->key.len,
			                        (const char*)row->key.p, (int)val.len, (const char*)val.p, (int)row->id.len,
			                        (const char*)row->id.p, (int)row->depth, row->container ? "true" : "false");
			if (rn > 0)
			{
				buf_append_bytes(&listing, rline, (size_t)rn);
			}
		}

		char thumb_desc[128];
		if (r.thumbnail_surface != NULL)
		{
			const df_image* s = r.thumbnail_surface;
			const bool valid = s->pixels.width > 0 && s->pixels.height > 0;
			uint32_t rows_crc = 0;
			if (valid)
			{
				const size_t row_bytes = (size_t)s->pixels.width * 4;
				for (int32_t y = 0; y < s->pixels.height; ++y)
				{
					rows_crc = txt_number_crc32c_update(rows_crc,
					                                    dd_view_u8_make(s->pixels.pixels +
					                                                        (size_t)y * (size_t)s->pixels.stride,
					                                                    row_bytes));
				}
			}
			(void)snprintf(thumb_desc, sizeof thumb_desc, "%s %dx%d format %d orientation %d rows %08x",
			               valid ? "true" : "false", s->pixels.width, s->pixels.height,
			               scan_parity_recorded_format(s->pixels.format), (int)s->orientation, rows_crc);
		}
		else
		{
			(void)snprintf(thumb_desc, sizeof thumb_desc, "none");
		}

		const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(&r);
		const dd_view_u8 exif = df_file_scan_result_exif_bytes(&r);
		const dd_view_u8 iptc = df_file_scan_result_iptc_bytes(&r);
		char desc[DF_MESSAGE_CAP];
		const int n = snprintf(
			desc, sizeof desc,
			"success %s format %d %ux%u orientation %d pixels '%.*s' make '%.*s' model '%.*s' comment '%.*s' artist '%.*s' "
			"iso %d exposure %g f %g focal %g created %" PRId64 " source %" PRIu64
			" gps %.6g %.6g xmp %zu %08x exif %zu iptc %zu "
			"image %s listing %zu %08x thumbnail %s",
			r.success ? "true" : "false", (int)r.format, r.width, r.height, (int)r.orientation, (int)r.pixel_format.len,
			(const char*)r.pixel_format.p, (int)r.camera_manufacturer.len, (const char*)r.camera_manufacturer.p,
			(int)r.camera_model.len, (const char*)r.camera_model.p, (int)r.comment.len, (const char*)r.comment.p,
			(int)r.artist.len, (const char*)r.artist.p, r.iso_speed, (double)r.exposure_time, (double)r.f_number,
			(double)r.focal_length, r.created_local, r.created_local_source, r.gps.latitude, r.gps.longitude, xmp.len,
			df_crc32c(xmp), exif.len, iptc.len, r.thumbnail_image != NULL ? "true" : "false",
			r.libraw_metadata.items.count, df_crc32c(buf_view(&listing)), thumb_desc);
		if (n > 0)
		{
			if (g_sweep_dump_active)
			{
				char lbl[32];
				(void)snprintf(lbl, sizeof lbl, "#%d", *recorded_outcomes);
				g_sweep_dump_add(lbl, dd_view_u8_make((const uint8_t*)desc, (size_t)n));
			}
			*checksum = crc32c_fold(*checksum, desc, (size_t)n);
		}
		*recorded_outcomes += 1;

		buf_free(&listing);
		df_file_scan_result_free(&r);
		df_files_free(&ff);
	}
}

static void should_scan_raws_as_scan_raw_did(dd_test* t)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t tfmt_buf[DF_PATH_CAP];
	scan_parity_add_folder(df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf)), &found);
	scan_parity_add_folder(df_test_formats_folder(dd_slice_of(tfmt_buf, sizeof tfmt_buf)), &found);

	int32_t files = 0;
	int32_t scanned = 0;
	int32_t recorded_outcomes = 0;
	uint32_t checksum = 0;
	g_sweep_dump_init();

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string src_path = *(const dd_string*)df_array_at(&found, i);
		if (!df_file_type_has_trait(df_files_file_type_from_name(src_path), DF_FILE_TRAIT_RAW))
		{
			continue;
		}
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(src_path, &bytes) != DD_OK)
		{
			buf_free(&bytes);
			continue;
		}
		files += 1;

		uint8_t tmp_buf[DF_PATH_CAP];
		const dd_string tmp_path = df_test_temps_next_path(path_ext_part(src_path),
		                                                   dd_slice_of(tmp_buf, sizeof tmp_buf));

		if (df_test_write_file(tmp_path, buf_view(&bytes)))
		{
			raw_scan_sweep_run_modes(tmp_path, &scanned, &recorded_outcomes, &checksum);
		}

		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(bytes.count, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			if (df_test_write_file(tmp_path, dd_view_u8_make(bytes.p, cuts[c])))
			{
				raw_scan_sweep_run_modes(tmp_path, &scanned, &recorded_outcomes, &checksum);
			}
		}

		for (uint64_t k = 0; k < 48; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, bytes.count);
			const uint8_t original = bytes.p[at];
			const uint8_t val = (uint8_t)((k % 2) != 0 ? (original ^ 0xFF) : ((k % 3) != 0 ? 0x00 : 0xFF));
			if (val != original)
			{
				bytes.p[at] = val;
				if (df_test_write_file(tmp_path, buf_view(&bytes)))
				{
					raw_scan_sweep_run_modes(tmp_path, &scanned, &recorded_outcomes, &checksum);
				}
			}
			bytes.p[at] = original;
		}

		buf_free(&bytes);
	}
	g_sweep_dump_flush();
	df_array_free(&found);

	df_expect_i32_eq(t, 2, files, "the fixtures' raw files are all there", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, scanned > 100, "much of what is scanned scans", __FILE__, __LINE__);
	df_expect_i32_eq(t, 640, recorded_outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0x5296f41b));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "every outcome is the one scan_raw had before it moved to libfiles", __FILE__, __LINE__);
}

/* ---- Encode sweep -------------------------------------------------------------------------------------------- */

static df_image* encode_make_surface(int32_t cx, int32_t cy, dd_pixel_format format, dd_orientation orientation,
                                     dd_yuv_matrix matrix, bool limited_range, bool opaque)
{
	df_image* s = df_image_create(format, cx, cy);
	if (s == NULL)
	{
		return NULL;
	}
	s->orientation = orientation;
	s->matrix = matrix;
	s->limited_range = limited_range;

	const size_t stride = (size_t)s->pixels.stride;
	const size_t width = (size_t)cx;
	const size_t height = (size_t)cy;
	const bool planar = format == DD_PIXEL_NV12 || format == DD_PIXEL_P010;
	const size_t bpp = (format == DD_PIXEL_NV12) ? 1u : (format == DD_PIXEL_P010) ? 2u : 4u;
	const size_t cpp_stride = (width * bpp + 15u) & ~(size_t)15u;
	const size_t size = cpp_stride * height * (planar ? 3u : 2u) / 2u;
	uint32_t state = (uint32_t)(cx * 7919 + cy * 104729 + scan_parity_recorded_format(format) * 31) | UINT32_C(1);

	for (size_t i = 0; i < size; ++i)
	{
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		const size_t x = i % cpp_stride;
		const size_t y = i / cpp_stride;
		const size_t edge = (((x / 8) + (y / 8)) & 1u) != 0 ? 64u : 0u;
		if (x < stride)
		{
			s->pixels.pixels[y * stride + x] = (uint8_t)(x * 3 + y * 5 + edge + (state & 31u));
		}
	}

	if (format == DD_PIXEL_BGRA8)
	{
		const size_t third = width / 3;
		for (size_t y = 0; y < height; ++y)
		{
			for (size_t x = 0; x < width; ++x)
			{
				s->pixels.pixels[y * stride + x * 4 + 3] = (uint8_t)(opaque || x >= third * 2
				                                                         ? 255u
				                                                         : (x < third ? 0u : y * 16 + x));
			}
		}
	}

	return s;
}

static void encode_describe_image(const df_encoded_image* image, df_array* out)
{
	if (image == NULL)
	{
		buf_append_cstr(out, "null");
		return;
	}
	const dd_view_u8 data = df_encoded_image_data(image);
	char buf[DF_LINE_CAP];
	const int n = snprintf(buf, sizeof buf, "format %d %dx%d orientation %d %zu bytes %08x", (int)image->format,
	                       image->dimensions.width, image->dimensions.height, (int)image->orientation, data.len,
	                       df_crc32c(data));
	if (n > 0)
	{
		buf_append_bytes(out, buf, (size_t)n);
	}
}

static void encode_describe_bytes(dd_view_u8 data, df_array* out)
{
	char buf[128];
	const int n = snprintf(buf, sizeof buf, "%zu bytes %08x", data.len, df_crc32c(data));
	if (n > 0)
	{
		buf_append_bytes(out, buf, (size_t)n);
	}
}

static void encode_note(df_array* record, int32_t* outcomes, int32_t* encoded, const char* what, dd_string outcome)
{
	const size_t before = record->count;
	buf_append_cstr(record, what);
	buf_append_cstr(record, ": ");
	buf_append_str(record, outcome);
	buf_push(record, '\n');
	if (g_sweep_dump_active)
	{
		g_sweep_dump_add(what, dd_view_u8_make(record->p + before, record->count - before));
	}
	*outcomes += 1;
	if (txt_contains(outcome, df_cs(" bytes ")) && !txt_str_starts(outcome, df_cs("threw")) &&
	    !txt_str_starts(outcome, df_cs("0 bytes")))
	{
		*encoded += 1;
	}
}

static void encode_note_image(df_array* record, int32_t* outcomes, int32_t* encoded, const char* what,
                              const df_encoded_image* img, const dd_error* err)
{
	df_array desc;
	buf_init(&desc);
	if (img == NULL && err != NULL && err->text[0] != '\0')
	{
		char eb[DF_LINE_CAP];
		const int n = snprintf(eb, sizeof eb, "threw %s", err->text);
		if (n > 0)
		{
			buf_append_bytes(&desc, eb, (size_t)n);
		}
	}
	else
	{
		encode_describe_image(img, &desc);
	}
	encode_note(record, outcomes, encoded, what, buf_str(&desc));
	buf_free(&desc);
	if (img != NULL)
	{
		df_encoded_image_release(img);
	}
}

static void encode_exif_segment(dd_view_u8 jpeg, df_array* out)
{
	for (size_t i = 2; i + 4 <= jpeg.len && jpeg.p[i] == 0xFF;)
	{
		const uint8_t marker = jpeg.p[i + 1];
		const size_t length = ((size_t)jpeg.p[i + 2] << 8) | jpeg.p[i + 3];
		if (marker == 0xDA || length < 2 || i + 2 + length > jpeg.len)
		{
			break;
		}
		const dd_view_u8 payload = dd_view_u8_make(jpeg.p + i + 4, length - 2);
		if (marker == 0xE1 && df_is_exif_signature(payload))
		{
			buf_append_bytes(out, payload.p, payload.len);
			return;
		}
		i += 2 + length;
	}
}

static void encode_make_icc(size_t size, bool zeros, df_array* icc)
{
	(void)df_array_reserve(icc, size);
	memset(icc->p, 0, size);
	icc->count = size;
	if (!zeros)
	{
		for (size_t i = 132; i < size; ++i)
		{
			icc->p[i] = (uint8_t)(i * 31 + (i >> 9));
		}
	}
	icc->p[0] = (uint8_t)(size >> 24);
	icc->p[1] = (uint8_t)(size >> 16);
	icc->p[2] = (uint8_t)(size >> 8);
	icc->p[3] = (uint8_t)size;
	icc->p[8] = 0x02;
	icc->p[9] = 0x10;
	memcpy(icc->p + 12, "mntr", 4);
	memcpy(icc->p + 16, "RGB ", 4);
	memcpy(icc->p + 20, "XYZ ", 4);
	memcpy(icc->p + 36, "acsp", 4);
	static const uint8_t d50[12] = {0x00, 0x00, 0xF6, 0xD6, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xD3, 0x2D};
	memcpy(icc->p + 68, d50, sizeof d50);
}

static void encode_make_iptc_caption(dd_string caption, df_array* out)
{
	buf_push(out, 0x1c);
	buf_push(out, 0x02);
	buf_push(out, 120);
	buf_push(out, (uint8_t)(caption.len >> 8));
	buf_push(out, (uint8_t)caption.len);
	buf_append_str(out, caption);
}

static void encode_append_ps_res(df_array* out, uint16_t id, dd_string name, dd_view_u8 payload)
{
	buf_append_bytes(out, "8BIM", 4);
	buf_append_be16(out, id);
	buf_push(out, (uint8_t)name.len);
	buf_append_str(out, name);
	if ((name.len & 1u) == 0)
	{
		buf_push(out, 0);
	}
	buf_append_be32(out, (uint32_t)payload.len);
	buf_append_bytes(out, payload.p, payload.len);
	if ((payload.len & 1u) != 0)
	{
		buf_push(out, 0);
	}
}

static void encode_make_ps_resources(const size_t* sizes, size_t count, df_array* out)
{
	uint16_t id = 0x0BB8;
	for (size_t si = 0; si < count; ++si)
	{
		const size_t sz = sizes[si];
		df_array payload;
		buf_init(&payload);
		(void)df_array_reserve(&payload, sz);
		payload.count = sz;
		for (size_t i = 0; i < sz; ++i)
		{
			payload.p[i] = (uint8_t)(i * 7 + sz);
		}
		encode_append_ps_res(out, id++, (sz % 2) != 0 ? df_cs("odd") : df_cs(""), buf_view(&payload));
		buf_free(&payload);
	}
}

static const char ENCODE_XMP_PACKET[] =
	"<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
	"<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description "
	"xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:Rating=\"4\">"
	"<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Encoded by the sweep</rdf:li></rdf:Alt></dc:title>"
	"</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";

static void encode_make_xmp(size_t size, df_array* out)
{
	const size_t plen = sizeof ENCODE_XMP_PACKET - 1;
	buf_append_bytes(out, ENCODE_XMP_PACKET, plen);
	while (out->count < size)
	{
		buf_push(out, ' ');
	}
}

static void encode_pad_bytes(dd_view_u8 b, size_t size, df_array* out)
{
	buf_append_bytes(out, b.p, b.len);
	while (out->count < size)
	{
		buf_push(out, 0x5A);
	}
}

typedef struct encode_embedded_bufs
{
	df_array exif;
	df_array xmp;
	df_array iptc;
	df_array photoshop;
	df_array icc;
} encode_embedded_bufs;

static void encode_embedded_init(encode_embedded_bufs* m)
{
	buf_init(&m->exif);
	buf_init(&m->xmp);
	buf_init(&m->iptc);
	buf_init(&m->photoshop);
	buf_init(&m->icc);
}

static void encode_embedded_free(encode_embedded_bufs* m)
{
	buf_free(&m->exif);
	buf_free(&m->xmp);
	buf_free(&m->iptc);
	buf_free(&m->photoshop);
	buf_free(&m->icc);
}

static lf_embedded_metadata encode_embedded_views(const encode_embedded_bufs* m)
{
	lf_embedded_metadata v;
	memset(&v, 0, sizeof v);
	v.exif = buf_view(&m->exif);
	v.xmp = buf_view(&m->xmp);
	v.iptc = buf_view(&m->iptc);
	v.photoshop = buf_view(&m->photoshop);
	v.icc = buf_view(&m->icc);
	return v;
}

static void build_metadata_case(int32_t idx, dd_view_u8 camera_exif, dd_view_u8 bare_exif, dd_view_u8 signed_exif,
                                encode_embedded_bufs* m)
{
	encode_embedded_init(m);
	const size_t icc_segment = 65519;

	switch (idx)
	{
	case 0: break; /* none */
	case 1: buf_append_bytes(&m->exif, bare_exif.p, bare_exif.len); break;
	case 2: buf_append_bytes(&m->exif, signed_exif.p, signed_exif.len); break;
	case 3: buf_append_bytes(&m->exif, camera_exif.p, camera_exif.len); break;
	case 4: buf_append_bytes(&m->exif, camera_exif.p + 6, camera_exif.len - 6); break;
	case 5: encode_make_xmp(0, &m->xmp); break;
	case 6: encode_make_iptc_caption(df_cs("Encoded by the sweep"), &m->iptc); break;
	case 7:
	{
		const size_t ps[2] = {16, 13};
		encode_make_ps_resources(ps, 2, &m->photoshop);
		break;
	}
	case 8:
	{
		encode_make_iptc_caption(df_cs("Encoded by the sweep"), &m->iptc);
		const size_t ps[3] = {30000, 30001, 30000};
		encode_make_ps_resources(ps, 3, &m->photoshop);
		break;
	}
	case 9:
	{
		const size_t ps[2] = {16, 13};
		encode_make_ps_resources(ps, 2, &m->photoshop);
		if (m->photoshop.count >= 3)
		{
			m->photoshop.count -= 3;
		}
		break;
	}
	case 10: encode_make_icc(132, false, &m->icc); break;
	case 11: encode_make_icc(100000, false, &m->icc); break;
	case 12:
	{
		static const uint8_t bad[3] = {1, 2, 3};
		encode_pad_bytes(dd_view_u8_make(bad, sizeof bad), 40, &m->icc);
		break;
	}
	case 13: /* everything */
	{
		buf_append_bytes(&m->exif, camera_exif.p, camera_exif.len);
		encode_make_xmp(0, &m->xmp);
		encode_make_iptc_caption(df_cs("Encoded by the sweep"), &m->iptc);
		const size_t ps[2] = {16, 13};
		encode_make_ps_resources(ps, 2, &m->photoshop);
		encode_make_icc(132, false, &m->icc);
		break;
	}
	case 14: encode_pad_bytes(bare_exif, 65527, &m->exif); break;
	case 15: encode_pad_bytes(bare_exif, 65528, &m->exif); break;
	case 16: encode_pad_bytes(signed_exif, 65534, &m->exif); break;
	case 17: encode_make_xmp(65504, &m->xmp); break;
	case 18: encode_make_xmp(65505, &m->xmp); break;
	case 19:
	{
		df_array tmp;
		buf_init(&tmp);
		encode_make_iptc_caption(df_cs("x"), &tmp);
		encode_pad_bytes(buf_view(&tmp), 65506, &m->iptc);
		buf_free(&tmp);
		break;
	}
	case 20:
	{
		df_array tmp;
		buf_init(&tmp);
		encode_make_iptc_caption(df_cs("x"), &tmp);
		encode_pad_bytes(buf_view(&tmp), 65507, &m->iptc);
		buf_free(&tmp);
		break;
	}
	case 21:
	{
		const size_t ps[1] = {65506};
		encode_make_ps_resources(ps, 1, &m->photoshop);
		break;
	}
	case 22:
	{
		const size_t ps[2] = {65508, 16};
		encode_make_ps_resources(ps, 2, &m->photoshop);
		break;
	}
	case 23: encode_make_icc(255 * icc_segment, true, &m->icc); break;
	case 24: encode_make_icc(255 * icc_segment + 1, true, &m->icc); break;
	default: break;
	}
}

static void encode_all_for(df_files* ff, df_array* record, int32_t* outcomes, int32_t* encoded, const char* what,
                           const df_image* surface, int32_t meta_idx, dd_view_u8 camera_exif, dd_view_u8 bare_exif,
                           dd_view_u8 signed_exif)
{
	encode_embedded_bufs m;
	build_metadata_case(meta_idx, camera_exif, bare_exif, signed_exif, &m);
	const lf_embedded_metadata views = encode_embedded_views(&m);
	const df_file_encode_params defaults = df_file_encode_params_default();

	char label[DF_LINE_CAP];
	dd_error err = {0};
	(void)snprintf(label, sizeof label, "%s jpeg", what);
	encode_note_image(record, outcomes, encoded, label,
	                  df_save_surface(DF_IMAGE_FORMAT_JPEG, surface, &views, &defaults, &err), &err);

	(void)snprintf(label, sizeof label, "%s files jpeg", what);
	encode_note_image(record, outcomes, encoded, label,
	                  df_files_surface_to_image(ff, surface, &views, &defaults, DF_IMAGE_FORMAT_JPEG, &err), &err);

	(void)snprintf(label, sizeof label, "%s png", what);
	encode_note_image(record, outcomes, encoded, label,
	                  df_save_surface(DF_IMAGE_FORMAT_PNG, surface, &views, &defaults, &err), &err);

	(void)snprintf(label, sizeof label, "%s webp", what);
	encode_note_image(record, outcomes, encoded, label,
	                  df_save_surface(DF_IMAGE_FORMAT_WEBP, surface, &views, &defaults, &err), NULL);

	encode_embedded_free(&m);
}

static void encode_note_jpeg_direct(lf_jpeg_encoder* encoder, const df_image* surface, const encode_embedded_bufs* m,
                                    const lf_jpeg_options* options, df_array* record, int32_t* outcomes,
                                    int32_t* encoded, const char* what)
{
	dd_image_view view = df_image_view(surface);
	df_array out_bytes;
	buf_init(&out_bytes);
	const dd_file_writer writer = make_mem_writer(&out_bytes);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	const lf_embedded_metadata views = encode_embedded_views(m);
	dd_error err;
	memset(&err, 0, sizeof err);
	const dd_status st = lf_jpeg_encoder_encode(encoder, &view, &views, options, &scratch, &writer, NULL, &err);
	dd_arena_free(&scratch);

	df_array desc;
	buf_init(&desc);
	if (st != DD_OK)
	{
		char eb[DF_LINE_CAP];
		const int n = snprintf(eb, sizeof eb, "threw %s", err.text);
		if (n > 0)
		{
			buf_append_bytes(&desc, eb, (size_t)n);
		}
	}
	else
	{
		encode_describe_bytes(buf_view(&out_bytes), &desc);
	}
	encode_note(record, outcomes, encoded, what, buf_str(&desc));
	buf_free(&desc);
	buf_free(&out_bytes);
}

static void encode_note_turn(lf_jpeg_transformer* transformer, lf_jpeg_encoder* encoder, dd_view_u8 jpeg,
                             draw_simple_transform tr, df_array* record, int32_t* outcomes, int32_t* encoded,
                             const char* what)
{
	df_array out_bytes;
	buf_init(&out_bytes);
	bool over_budget = false;
	dd_error err;
	memset(&err, 0, sizeof err);
	const dd_status st = df_turn_jpeg_losslessly(transformer, encoder, jpeg, tr, &out_bytes, &over_budget, &err);

	df_array desc;
	buf_init(&desc);
	if (st != DD_OK)
	{
		char eb[DF_LINE_CAP];
		const int n = snprintf(eb, sizeof eb, "threw %s", err.text);
		if (n > 0)
		{
			buf_append_bytes(&desc, eb, (size_t)n);
		}
	}
	else
	{
		encode_describe_bytes(buf_view(&out_bytes), &desc);
		char ob[64];
		const int n = snprintf(ob, sizeof ob, " over budget %s", over_budget ? "true" : "false");
		if (n > 0)
		{
			buf_append_bytes(&desc, ob, (size_t)n);
		}
	}
	encode_note(record, outcomes, encoded, what, buf_str(&desc));
	buf_free(&desc);
	buf_free(&out_bytes);
}

static void encode_turn_suite(lf_jpeg_transformer* transformer, lf_jpeg_encoder* encoder, const df_image* between,
                              int64_t budget, df_array* record, int32_t* outcomes, int32_t* encoded, const char* name,
                              dd_view_u8 jpeg, bool thorough)
{
	int64_t coefficients = 0;
	dd_error header_err;
	memset(&header_err, 0, sizeof header_err);
	const dd_status header = lf_jpeg_transformer_read_header(transformer, jpeg, &header_err);
	char hlabel[DF_LINE_CAP];
	(void)snprintf(hlabel, sizeof hlabel, "%s header", name);

	if (header != DD_OK && header != DD_TRUNCATED)
	{
		char hdesc[DF_LINE_CAP];
		(void)snprintf(hdesc, sizeof hdesc, "threw %s", header_err.text);
		encode_note(record, outcomes, encoded, hlabel, df_cs(hdesc));
	}
	else
	{
		const bool ok = header == DD_OK;
		const uint32_t w = ok ? lf_jpeg_transformer_width(transformer) : 0;
		const uint32_t h = ok ? lf_jpeg_transformer_height(transformer) : 0;
		coefficients = ok ? lf_jpeg_transformer_coefficient_bytes(transformer) : 0;
		char hdesc[DF_LINE_CAP];
		(void)snprintf(hdesc, sizeof hdesc, "%s %ux%u coefficients %" PRId64, ok ? "true" : "false", w, h,
		               coefficients);
		encode_note(record, outcomes, encoded, hlabel, df_cs(hdesc));
	}

	for (int32_t tr = 0; tr < 8; ++tr)
	{
		char tlabel[DF_LINE_CAP];
		(void)snprintf(tlabel, sizeof tlabel, "%s turn %d", name, tr);
		encode_note_turn(transformer, encoder, jpeg, (draw_simple_transform)tr, record, outcomes, encoded, tlabel);
	}

	if (coefficients > 0)
	{
		char blabel[DF_LINE_CAP];
		df_render_set_max_decode_bytes(coefficients * 2 - 1);
		(void)snprintf(blabel, sizeof blabel, "%s transposed a byte over budget", name);
		encode_note_turn(transformer, encoder, jpeg, DRAW_SIMPLE_TRANSPOSE, record, outcomes, encoded, blabel);
		df_render_set_max_decode_bytes(coefficients * 2);
		(void)snprintf(blabel, sizeof blabel, "%s transposed on budget", name);
		encode_note_turn(transformer, encoder, jpeg, DRAW_SIMPLE_TRANSPOSE, record, outcomes, encoded, blabel);
		df_render_set_max_decode_bytes(budget);
	}

	encode_embedded_bufs empty_m;
	encode_embedded_init(&empty_m);
	const lf_jpeg_options def_opts = lf_jpeg_options_default();
	char elabel[DF_LINE_CAP];
	(void)snprintf(elabel, sizeof elabel, "%s then encodes", name);
	encode_note_jpeg_direct(encoder, between, &empty_m, &def_opts, record, outcomes, encoded, elabel);

	if (thorough)
	{
		size_t cuts[36];
		const size_t cut_n = scan_parity_cut_points(jpeg.len, cuts);
		for (size_t c = 0; c < cut_n; ++c)
		{
			char clabel[DF_LINE_CAP];
			(void)snprintf(clabel, sizeof clabel, "%s cut at %zu transposed", name, cuts[c]);
			encode_note_turn(transformer, encoder, dd_view_u8_make(jpeg.p, cuts[c]), DRAW_SIMPLE_TRANSPOSE, record,
			                 outcomes, encoded, clabel);
		}

		df_array copy;
		buf_init(&copy);
		buf_append_bytes(&copy, jpeg.p, jpeg.len);
		for (uint64_t k = 0; k < 16; ++k)
		{
			const size_t at = scan_parity_corruption_position(k, copy.count);
			const uint8_t original = copy.p[at];
			copy.p[at] = (uint8_t)(original ^ 0xFF);
			char clabel[DF_LINE_CAP];
			(void)snprintf(clabel, sizeof clabel, "%s corrupt at %zu transposed", name, at);
			encode_note_turn(transformer, encoder, buf_view(&copy), DRAW_SIMPLE_TRANSPOSE, record, outcomes, encoded,
			                 clabel);
			copy.p[at] = original;
		}
		buf_free(&copy);

		encode_note_jpeg_direct(encoder, between, &empty_m, &def_opts, record, outcomes, encoded, elabel);
	}
	encode_embedded_free(&empty_m);
}

typedef struct encode_fixture_jpeg
{
	dd_string name;
	df_array bytes;
} encode_fixture_jpeg;

static int32_t encode_fixture_jpeg_cmp(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const encode_fixture_jpeg* fa = (const encode_fixture_jpeg*)a;
	const encode_fixture_jpeg* fb = (const encode_fixture_jpeg*)b;
	const size_t min_len = fa->name.len < fb->name.len ? fa->name.len : fb->name.len;
	const int cmp = min_len > 0 ? memcmp(fa->name.p, fb->name.p, min_len) : 0;
	if (cmp != 0)
	{
		return cmp < 0 ? -1 : 1;
	}
	if (fa->name.len != fb->name.len)
	{
		return fa->name.len < fb->name.len ? -1 : 1;
	}
	if (fa->bytes.count != fb->bytes.count)
	{
		return fa->bytes.count < fb->bytes.count ? -1 : 1;
	}
	return 0;
}

static void should_encode_as_diffractors_encoders_did(dd_test* t)
{
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, 5 * sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	static const char* const meta_names[25] = {
		"none",
		"bare exif",
		"signed exif",
		"camera exif",
		"camera exif unsigned",
		"xmp",
		"iptc",
		"photoshop",
		"iptc and photoshop over three markers",
		"photoshop cut short",
		"icc",
		"icc over two segments",
		"icc libpng refuses",
		"everything",
		"exif at the marker limit",
		"exif a byte over",
		"signed exif a byte over",
		"xmp at the marker limit",
		"xmp a byte over",
		"iptc at the marker limit",
		"iptc a byte over",
		"photoshop record at the marker limit",
		"photoshop record over the limit",
		"icc in 255 segments",
		"icc needing 256",
	};

	df_array record;
	buf_init(&record);
	int32_t outcomes = 0;
	int32_t encoded = 0;
	g_sweep_dump_init();

	const dd_string tf = df_test_files_folder(dd_slice_of(paths[0], sizeof paths[0]));

	df_array img9340;
	buf_init(&img9340);
	(void)df_test_read_file(join_path(tf, df_cs("IMG_9340.JPG"), dd_slice_of(paths[1], sizeof paths[1])), &img9340);
	df_array camera_exif;
	buf_init(&camera_exif);
	encode_exif_segment(buf_view(&img9340), &camera_exif);
	buf_free(&img9340);
	df_expect_bool_eq(t, true, camera_exif.count > 1000, "the camera fixture carries EXIF", __FILE__, __LINE__);

	const df_orientation_exif bare_oe = df_make_orientation_exif(DD_ORIENTATION_RIGHT_TOP);
	const dd_view_u8 bare_exif = dd_view_u8_make(bare_oe.bytes, sizeof bare_oe.bytes);
	df_array signed_exif;
	buf_init(&signed_exif);
	buf_append_bytes(&signed_exif, DF_EXIF_SIGNATURE, sizeof DF_EXIF_SIGNATURE);
	buf_append_bytes(&signed_exif, bare_exif.p, bare_exif.len);

	df_files ff;
	df_files_init(&ff);

	for (int32_t o = 0; o <= 8; ++o)
	{
		df_image* surface = encode_make_surface(16, 16, DD_PIXEL_BGRX8, (dd_orientation)o, DD_YUV_BT601, false, false);
		char w1[64], w2[64];
		(void)snprintf(w1, sizeof w1, "orientation %d", o);
		(void)snprintf(w2, sizeof w2, "orientation %d bare exif", o);
		encode_all_for(&ff, &record, &outcomes, &encoded, w1, surface, 0, buf_view(&camera_exif), bare_exif,
		               buf_view(&signed_exif));
		encode_all_for(&ff, &record, &outcomes, &encoded, w2, surface, 1, buf_view(&camera_exif), bare_exif,
		               buf_view(&signed_exif));
		df_image_release(surface);
	}

	for (int32_t mi = 0; mi < 25; ++mi)
	{
		df_image* surface = encode_make_surface(16, 16, DD_PIXEL_BGRX8, DD_ORIENTATION_RIGHT_TOP, DD_YUV_BT601, false,
		                                        false);
		encode_all_for(&ff, &record, &outcomes, &encoded, meta_names[mi], surface, mi, buf_view(&camera_exif),
		               bare_exif, buf_view(&signed_exif));
		df_image_release(surface);
	}

	typedef struct enc_pic
	{
		int32_t cx;
		int32_t cy;
		dd_pixel_format format;
		dd_yuv_matrix matrix;
		bool limited;
		int32_t cs_num;
		bool opaque;
	} enc_pic;

	static const enc_pic pictures[16] = {
		{1, 1, DD_PIXEL_BGRX8, DD_YUV_BT601, false, 1, false},
		{7, 5, DD_PIXEL_BGRX8, DD_YUV_BT601, false, 1, false},
		{16, 16, DD_PIXEL_BGRX8, DD_YUV_BT601, false, 1, false},
		{33, 17, DD_PIXEL_BGRX8, DD_YUV_BT601, false, 1, false},
		{64, 48, DD_PIXEL_BGRX8, DD_YUV_BT601, false, 1, false},
		{301, 199, DD_PIXEL_BGRX8, DD_YUV_BT601, false, 1, false},
		{7, 5, DD_PIXEL_BGRA8, DD_YUV_BT601, false, 1, false},
		{33, 17, DD_PIXEL_BGRA8, DD_YUV_BT601, false, 1, false},
		{64, 48, DD_PIXEL_BGRA8, DD_YUV_BT601, false, 1, false},
		{64, 48, DD_PIXEL_BGRA8, DD_YUV_BT601, false, 1, true},
		{64, 48, DD_PIXEL_NV12, DD_YUV_BT601, false, 1, false},
		{64, 48, DD_PIXEL_NV12, DD_YUV_BT601, true, 0, false},
		{64, 48, DD_PIXEL_NV12, DD_YUV_BT709, true, 2, false},
		{34, 18, DD_PIXEL_NV12, DD_YUV_BT601, false, 1, false},
		{33, 17, DD_PIXEL_NV12, DD_YUV_BT601, false, 1, false},
		{64, 48, DD_PIXEL_P010, DD_YUV_BT2020, true, 4, false},
	};

	const df_file_encode_params defaults = df_file_encode_params_default();
	for (size_t pi = 0; pi < 16; ++pi)
	{
		const enc_pic* p = &pictures[pi];
		df_image* surface = encode_make_surface(p->cx, p->cy, p->format, DD_ORIENTATION_TOP_LEFT, p->matrix, p->limited,
		                                        p->opaque);
		char what[128];
		(void)snprintf(what, sizeof what, "%dx%d format %d colour %d opaque %s", p->cx, p->cy,
		               scan_parity_recorded_format(p->format), p->cs_num, p->opaque ? "true" : "false");
		const bool packed = p->format == DD_PIXEL_BGRX8 || p->format == DD_PIXEL_BGRA8;
		char label[DF_LINE_CAP];

		if (packed)
		{
			static const int32_t qualities[4] = {85, 40, 100, 1};
			for (size_t qi = 0; qi < 4; ++qi)
			{
				df_file_encode_params jp = defaults;
				jp.jpeg_save_quality = qualities[qi];
				dd_error err = {0};
				(void)snprintf(label, sizeof label, "%s jpeg q%d", what, qualities[qi]);
				encode_note_image(&record, &outcomes, &encoded, label,
				                  df_save_surface(DF_IMAGE_FORMAT_JPEG, surface, NULL, &jp, &err), &err);
			}
			dd_error err = {0};
			(void)snprintf(label, sizeof label, "%s png", what);
			encode_note_image(&record, &outcomes, &encoded, label,
			                  df_save_surface(DF_IMAGE_FORMAT_PNG, surface, NULL, &defaults, &err), &err);
		}

		{
			dd_error err = {0};
			(void)snprintf(label, sizeof label, "%s files jpeg", what);
			encode_note_image(&record, &outcomes, &encoded, label,
			                  df_files_surface_to_image(&ff, surface, NULL, &defaults, DF_IMAGE_FORMAT_JPEG, &err),
			                  &err);
			(void)snprintf(label, sizeof label, "%s files png", what);
			encode_note_image(&record, &outcomes, &encoded, label,
			                  df_files_surface_to_image(&ff, surface, NULL, &defaults, DF_IMAGE_FORMAT_PNG, &err),
			                  &err);
			(void)snprintf(label, sizeof label, "%s files either", what);
			encode_note_image(&record, &outcomes, &encoded, label,
			                  df_files_surface_to_image(&ff, surface, NULL, &defaults, DF_IMAGE_FORMAT_UNKNOWN, &err),
			                  &err);
		}

		static const struct
		{
			const char* name;
			bool lossless;
			int32_t quality;
			bool lossy_alpha;
			bool fast;
		} wcases[6] = {
			{"webp", false, 70, false, false},
			{"webp fast", false, 70, false, true},
			{"webp q30 lossy alpha", false, 30, true, false},
			{"webp lossless", true, 70, false, false},
			{"webp q100", false, 100, false, false},
			{"webp thumbnail", false, DF_THUMBNAIL_WEBP_QUALITY, true, true},
		};
		for (size_t wi = 0; wi < 6; ++wi)
		{
			df_file_encode_params wp = defaults;
			wp.webp_lossless = wcases[wi].lossless;
			wp.webp_quality = wcases[wi].quality;
			wp.webp_lossy_alpha = wcases[wi].lossy_alpha;
			wp.webp_fast = wcases[wi].fast;
			dd_error err = {0};
			(void)snprintf(label, sizeof label, "%s %s", what, wcases[wi].name);
			encode_note_image(&record, &outcomes, &encoded, label,
			                  df_save_surface(DF_IMAGE_FORMAT_WEBP, surface, NULL, &wp, &err), NULL);
		}

		const bool webp_takes = packed ||
		                        (p->format == DD_PIXEL_NV12 && ((p->cx | p->cy) & 1) == 0 && p->matrix == DD_YUV_BT601);
		if (webp_takes)
		{
			(void)snprintf(label, sizeof label, "%s thumbnail", what);
			encode_note_image(&record, &outcomes, &encoded, label, df_files_surface_to_thumbnail(&ff, surface), NULL);
		}

		df_image_release(surface);
	}

	/* Source JPEGs */
	{
		const dd_string excluded = join_path(tf, df_cs("excluded1"), dd_slice_of(paths[2], sizeof paths[2]));

		df_image* s64 = encode_make_surface(64, 48, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
		                                    false);
		df_image* s33 = encode_make_surface(33, 17, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
		                                    false);
		df_file_encode_params q40 = defaults;
		q40.jpeg_save_quality = 40;
		df_file_encode_params q95 = defaults;
		q95.jpeg_save_quality = 95;
		const df_encoded_image* made_q40 = df_save_surface(DF_IMAGE_FORMAT_JPEG, s64, NULL, &q40, NULL);
		const df_encoded_image* made_q95 = df_save_surface(DF_IMAGE_FORMAT_JPEG, s33, NULL, &q95, NULL);
		df_image_release(s64);
		df_image_release(s33);

		df_array test_jpg;
		buf_init(&test_jpg);
		(void)df_test_read_file(join_path(tf, df_cs("Test.jpg"), dd_slice_of(paths[3], sizeof paths[3])), &test_jpg);

		typedef struct src_case
		{
			const char* name;
			df_array bytes;
		} src_case;
		src_case sources[11];
		for (size_t i = 0; i < 11; ++i)
		{
			buf_init(&sources[i].bytes);
		}
		sources[0].name = "no source";
		sources[1].name = "made at q40";
		if (made_q40 != NULL)
		{
			const dd_view_u8 d = df_encoded_image_data(made_q40);
			buf_append_bytes(&sources[1].bytes, d.p, d.len);
			df_encoded_image_release(made_q40);
		}
		sources[2].name = "made at q95";
		if (made_q95 != NULL)
		{
			const dd_view_u8 d = df_encoded_image_data(made_q95);
			buf_append_bytes(&sources[2].bytes, d.p, d.len);
			df_encoded_image_release(made_q95);
		}
		sources[3].name = "Test.jpg";
		buf_append_bytes(&sources[3].bytes, test_jpg.p, test_jpg.count);
		sources[4].name = "Progressive.jpg";
		(void)df_test_read_file(join_path(excluded, df_cs("Progressive.jpg"), dd_slice_of(paths[3], sizeof paths[3])),
		                        &sources[4].bytes);
		sources[5].name = "cmyk.jpg";
		(void)df_test_read_file(join_path(tf, df_cs("cmyk.jpg"), dd_slice_of(paths[3], sizeof paths[3])),
		                        &sources[5].bytes);
		sources[6].name = "deep12.jpg";
		(void)df_test_read_file(join_path(excluded, df_cs("deep12.jpg"), dd_slice_of(paths[3], sizeof paths[3])),
		                        &sources[6].bytes);
		sources[7].name = "deep12gray.jpg";
		(void)df_test_read_file(join_path(excluded, df_cs("deep12gray.jpg"), dd_slice_of(paths[3], sizeof paths[3])),
		                        &sources[7].bytes);
		sources[8].name = "soi only";
		buf_push(&sources[8].bytes, 0xFF);
		buf_push(&sources[8].bytes, 0xD8);
		sources[9].name = "Test.jpg cut at 100";
		buf_append_bytes(&sources[9].bytes, test_jpg.p, test_jpg.count < 100 ? test_jpg.count : 100);
		sources[10].name = "Test.jpg cut at 20";
		buf_append_bytes(&sources[10].bytes, test_jpg.p, test_jpg.count < 20 ? test_jpg.count : 20);
		buf_free(&test_jpg);

		df_image* p64 = encode_make_surface(64, 48, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
		                                    false);
		df_image* p33 = encode_make_surface(33, 17, DD_PIXEL_BGRA8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
		                                    false);

		for (size_t si = 0; si < 11; ++si)
		{
			df_image* pair[2] = {p64, p33};
			for (size_t pi = 0; pi < 2; ++pi)
			{
				const int32_t cx = pi == 0 ? 64 : 33;
				const int32_t cy = pi == 0 ? 48 : 17;
				const int32_t qs[2] = {85, 30};
				for (size_t qi = 0; qi < 2; ++qi)
				{
					df_file_encode_params jp = defaults;
					jp.jpeg_save_quality = qs[qi];
					jp.jpeg_source = buf_view(&sources[si].bytes);
					char label[DF_LINE_CAP];
					dd_error err = {0};
					(void)snprintf(label, sizeof label, "%s %dx%d q%d jpeg", sources[si].name, cx, cy, qs[qi]);
					encode_note_image(&record, &outcomes, &encoded, label,
					                  df_save_surface(DF_IMAGE_FORMAT_JPEG, pair[pi], NULL, &jp, &err), &err);
					(void)snprintf(label, sizeof label, "%s %dx%d q%d files jpeg", sources[si].name, cx, cy, qs[qi]);
					encode_note_image(&record, &outcomes, &encoded, label,
					                  df_files_surface_to_image(&ff, pair[pi], NULL, &jp, DF_IMAGE_FORMAT_JPEG, &err),
					                  &err);
				}
			}
			buf_free(&sources[si].bytes);
		}
		df_image_release(p64);
		df_image_release(p33);
	}

	/* The turns */
	lf_jpeg_encoder* encoder = NULL;
	lf_jpeg_transformer* transformer = NULL;
	(void)lf_jpeg_encoder_create(df_alloc(), &encoder);
	(void)lf_jpeg_transformer_create(df_alloc(), &transformer);
	const int64_t restore_budget = df_render_max_decode_bytes();
	const int64_t budget = INT64_C(256) * 1024 * 1024;
	df_render_set_max_decode_bytes(budget);

	df_image* between = encode_make_surface(16, 16, DD_PIXEL_BGRX8, DD_ORIENTATION_BOTTOM_RIGHT, DD_YUV_BT601, false,
	                                        false);

	{
		df_image* surface = encode_make_surface(32, 32, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
		                                        false);
		encode_embedded_bufs ev;
		build_metadata_case(13, buf_view(&camera_exif), bare_exif, buf_view(&signed_exif), &ev);
		const lf_embedded_metadata views = encode_embedded_views(&ev);
		const lf_jpeg_options opts = lf_jpeg_options_default();
		df_array ab_out;
		buf_init(&ab_out);
		const dd_file_writer ab_writer = make_mem_writer(&ab_out);
		dd_error ab_err;
		memset(&ab_err, 0, sizeof ab_err);
		const dd_status ab_st = lf_jpeg_encoder_start(encoder, 32, 32, DD_ORIENTATION_RIGHT_TOP, &views, &opts,
		                                              &ab_writer, NULL, &ab_err);
		if (ab_st != DD_OK)
		{
			char ebuf[DF_LINE_CAP];
			(void)snprintf(ebuf, sizeof ebuf, "threw %s", ab_err.text);
			encode_note(&record, &outcomes, &encoded, "started and abandoned", df_cs(ebuf));
		}
		else
		{
			encode_note(&record, &outcomes, &encoded, "started and abandoned", df_cs("0 bytes 00000000"));
		}
		buf_free(&ab_out);
		encode_embedded_free(&ev);

		encode_embedded_bufs empty_m;
		encode_embedded_init(&empty_m);
		encode_note_jpeg_direct(encoder, between, &empty_m, &opts, &record, &outcomes, &encoded, "then encodes");
		encode_embedded_free(&empty_m);

		encode_embedded_bufs over_m;
		build_metadata_case(15, buf_view(&camera_exif), bare_exif, buf_view(&signed_exif), &over_m);
		encode_note_jpeg_direct(encoder, surface, &over_m, &opts, &record, &outcomes, &encoded, "refused");
		encode_embedded_free(&over_m);

		encode_embedded_init(&empty_m);
		encode_note_jpeg_direct(encoder, between, &empty_m, &opts, &record, &outcomes, &encoded, "then encodes");
		encode_embedded_free(&empty_m);

		df_image_release(surface);
	}

	{
		const struct
		{
			const char* name;
			int32_t cx;
			int32_t cy;
			dd_pixel_format fmt;
			int32_t meta_idx;
			int32_t quality;
			bool thorough;
		} made_cases[4] = {
			{"made 32x32 camera exif", 32, 32, DD_PIXEL_BGRX8, 3, 85, true},
			{"made 32x20", 32, 20, DD_PIXEL_BGRX8, 0, 85, true},
			{"made 48x48 signed exif q100", 48, 48, DD_PIXEL_BGRX8, 2, 100, false},
			{"made 33x17 everything", 33, 17, DD_PIXEL_BGRX8, 13, 85, false},
		};
		for (size_t ci = 0; ci < 4; ++ci)
		{
			df_image* s = encode_make_surface(made_cases[ci].cx, made_cases[ci].cy, made_cases[ci].fmt,
			                                  DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false, false);
			encode_embedded_bufs m;
			build_metadata_case(made_cases[ci].meta_idx, buf_view(&camera_exif), bare_exif, buf_view(&signed_exif), &m);
			const lf_embedded_metadata views = encode_embedded_views(&m);
			lf_jpeg_options opts = lf_jpeg_options_default();
			opts.quality = made_cases[ci].quality;
			df_array jbytes;
			buf_init(&jbytes);
			const dd_file_writer w = make_mem_writer(&jbytes);
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 16384);
			dd_image_view view = df_image_view(s);
			(void)lf_jpeg_encoder_encode(encoder, &view, &views, &opts, &scratch, &w, NULL, NULL);
			dd_arena_free(&scratch);
			encode_turn_suite(transformer, encoder, between, budget, &record, &outcomes, &encoded, made_cases[ci].name,
			                  buf_view(&jbytes), made_cases[ci].thorough);
			buf_free(&jbytes);
			encode_embedded_free(&m);
			df_image_release(s);
		}

		{
			df_image* s = encode_make_surface(64, 48, DD_PIXEL_BGRA8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
			                                  false);
			encode_embedded_bufs m;
			encode_embedded_init(&m);
			encode_make_icc(100000, false, &m.icc);
			encode_make_xmp(0, &m.xmp);
			const lf_embedded_metadata views = encode_embedded_views(&m);
			const lf_jpeg_options opts = lf_jpeg_options_default();
			df_array jbytes;
			buf_init(&jbytes);
			const dd_file_writer w = make_mem_writer(&jbytes);
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 16384);
			dd_image_view view = df_image_view(s);
			(void)lf_jpeg_encoder_encode(encoder, &view, &views, &opts, &scratch, &w, NULL, NULL);
			dd_arena_free(&scratch);
			encode_turn_suite(transformer, encoder, between, budget, &record, &outcomes, &encoded,
			                  "made 64x48 icc and xmp", buf_view(&jbytes), false);
			buf_free(&jbytes);
			encode_embedded_free(&m);
			df_image_release(s);
		}

		{
			df_array sony_jpg;
			buf_init(&sony_jpg);
			(void)df_test_read_file(join_path(tf, df_cs("Sony.JPG"), dd_slice_of(paths[4], sizeof paths[4])),
			                        &sony_jpg);
			df_array sony_exif;
			buf_init(&sony_exif);
			encode_exif_segment(buf_view(&sony_jpg), &sony_exif);
			buf_free(&sony_jpg);
			df_expect_bool_eq(t, true, sony_exif.count > 1000, "the Sony fixture carries EXIF", __FILE__, __LINE__);

			df_image* s = encode_make_surface(32, 32, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT, DD_YUV_BT601, false,
			                                  false);
			encode_embedded_bufs m;
			encode_embedded_init(&m);
			buf_append_bytes(&m.exif, sony_exif.p, sony_exif.count);
			const lf_embedded_metadata views = encode_embedded_views(&m);
			const lf_jpeg_options opts = lf_jpeg_options_default();
			df_array jbytes;
			buf_init(&jbytes);
			const dd_file_writer w = make_mem_writer(&jbytes);
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 16384);
			dd_image_view view = df_image_view(s);
			(void)lf_jpeg_encoder_encode(encoder, &view, &views, &opts, &scratch, &w, NULL, NULL);
			dd_arena_free(&scratch);
			encode_turn_suite(transformer, encoder, between, budget, &record, &outcomes, &encoded,
			                  "made 32x32 sony exif", buf_view(&jbytes), false);
			buf_free(&jbytes);
			encode_embedded_free(&m);
			df_image_release(s);
			buf_free(&sony_exif);
		}

		encode_turn_suite(transformer, encoder, between, budget, &record, &outcomes, &encoded, "empty",
		                  dd_view_u8_make(NULL, 0), false);
		static const uint8_t not_jpeg[12] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0};
		encode_turn_suite(transformer, encoder, between, budget, &record, &outcomes, &encoded, "not a jpeg",
		                  dd_view_u8_make(not_jpeg, sizeof not_jpeg), false);
	}

	/* Fixtures small enough to turn quickly */
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	scan_parity_add_folder(tf, &found);

	df_array fixtures;
	df_array_init(&fixtures, sizeof(encode_fixture_jpeg));

	for (size_t i = 0; i < found.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&found, i);
		df_array bytes;
		buf_init(&bytes);
		if (df_test_read_file(path, &bytes) == DD_OK && bytes.count >= 64 && bytes.count <= 300 * 1024 &&
		    lf_detect_image_format(buf_view(&bytes)) == LF_IMAGE_FORMAT_JPEG)
		{
			encode_fixture_jpeg* fj = (encode_fixture_jpeg*)df_array_push(&fixtures);
			if (fj != NULL)
			{
				fj->name = path_name_part(path);
				fj->bytes = bytes;
			}
			else
			{
				buf_free(&bytes);
			}
		}
		else
		{
			buf_free(&bytes);
		}
	}
	df_array_free(&found);
	(void)df_array_sort(&fixtures, encode_fixture_jpeg_cmp, NULL);

	for (size_t i = 0; i < fixtures.count; ++i)
	{
		encode_fixture_jpeg* fj = (encode_fixture_jpeg*)df_array_at(&fixtures, i);
		char nb[DF_NAME_CAP];
		(void)snprintf(nb, sizeof nb, "%.*s", (int)fj->name.len, (const char*)fj->name.p);
		encode_turn_suite(transformer, encoder, between, budget, &record, &outcomes, &encoded, nb, buf_view(&fj->bytes),
		                  fj->bytes.count < 100 * 1024);
		buf_free(&fj->bytes);
	}
	const size_t fixture_count = fixtures.count;
	df_array_free(&fixtures);

	df_image_release(between);
	df_render_set_max_decode_bytes(restore_budget);
	lf_jpeg_transformer_destroy(transformer, df_alloc());
	lf_jpeg_encoder_destroy(encoder, df_alloc());
	df_files_free(&ff);
	buf_free(&signed_exif);
	buf_free(&camera_exif);

	g_sweep_dump_flush();
	const uint32_t checksum = df_crc32c(buf_view(&record));
	buf_free(&record);

	df_expect_bool_eq(t, true, fixture_count >= 15, "the fixtures hold JPEGs to turn", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, encoded > 700, "most of what is encoded encodes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1343, outcomes, "the sweep is the one the record was taken over", __FILE__, __LINE__);

	/* Taken from the C++ (0x7d620a31), but for "orientation 0 png" and "orientation 0 webp": orientation 0 is
	   no orientation, and C libfiles normalises it to upright (1) as JPEG already did, where the C++ libfiles
	   wrote an invalid orientation-0 EXIF chunk. */
	char exp_hex[16];
	char got_hex[16];
	(void)snprintf(exp_hex, sizeof exp_hex, "%08x", UINT32_C(0xe6423a65));
	(void)snprintf(got_hex, sizeof got_hex, "%08x", checksum);
	df_expect_text_ieq(t, df_cs(exp_hex), df_cs(got_hex),
	                   "every outcome is the one Diffractor's encoders had before they moved to libfiles", __FILE__,
	                   __LINE__);
	dd_free(t->alloc, paths, 5 * sizeof *paths);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case df_files_2_cases[] = {
	{"Should read media with libfiles", should_read_media_with_libfiles},
	{"Should date media by a year only tag", should_date_media_by_a_year_only_tag},
	{"Should use folder art for media without its own", should_use_folder_art_for_media_without_its_own},
	{"Should read media manager nfo files", should_read_media_manager_nfo_files},
	{"Should set nfo details over container tags", should_set_nfo_details_over_container_tags},
	{"Should find the nfo files about a video", should_find_the_nfo_files_about_a_video},
	{"Should read nfo files only when asked", should_read_nfo_files_only_when_asked},
	{"Should decode PSDs as load_psd did", should_decode_psds_as_load_psd_did},
	{"Should decode JPEGs as jpeg_decoder_x did", should_decode_jpegs_as_jpeg_decoder_x_did},
	{"Should read EXIF as Diffractor's parser did", should_read_exif_as_diffractors_parser_did},
	{"Should write EXIF as libexif did", should_write_exif_as_libexif_did},
	{"Should turn EXIF without rewriting it", should_turn_exif_without_rewriting_it},
	{"Should list EXIF as libexif did", should_list_exif_as_libexif_did},
	{"Should list Commodore media as recorded", should_list_commodore_media_as_recorded},
	{"Should scan a SID tune header", should_scan_a_sid_tune_header},
	{"Should index a Commodore image by its listing", should_index_a_commodore_image_by_its_listing},
	{"Should find the Commodore file an archive holds", should_find_the_commodore_file_an_archive_holds},
	{"Should decode PNGs as load_png did", should_decode_pngs_as_load_png_did},
	{"Should decode WebPs as load_webp did", should_decode_webps_as_load_webp_did},
	{"Should show an animation and never write it back as one frame",
     should_show_an_animation_and_never_write_it_back_as_one_frame},
	{"Should decode HEIFs as load_heif did", should_decode_heifs_as_load_heif_did},
	{"Should decode JXLs as load_jxl did", should_decode_jxls_as_load_jxl_did},
	{"Should load raws as load_raw did", should_load_raws_as_load_raw_did},
	{"Should turn a raw preview as its raw data", should_turn_a_raw_preview_as_its_raw_data},
	{"Should scan raws as scan_raw did", should_scan_raws_as_scan_raw_did},
	{"Should encode as Diffractor's encoders did", should_encode_as_diffractors_encoders_did},
};

const dd_test_suite df_test_files_2_suite = {"files_2", df_files_2_cases,
                                             sizeof df_files_2_cases / sizeof df_files_2_cases[0]};
