// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The metadata blocks a file carries - EXIF, IPTC, XMP and ICC profiles - which libfiles reads,
// writes and lists: the EXIF written with a re-encoded or turned image, the edits Diffractor makes
// written into XMP packets in files and sidecars, and each block listed for the verbose pane. What an
// item takes from a block is libfiles' one table, which apply_properties maps onto the item.

#include "metadata.h"

#include "app_perf.h"
#include "files.h"
#include "model_faces.h"
#include "model_location.h"
#include "model_property.h"
#include "model_tags.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"

#include "libfiles/exif.h"
#include "libfiles/exif_listing.h"
#include "libfiles/icc.h"
#include "libfiles/identify.h"
#include "libfiles/iptc.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

enum
{
	DF_MAX_HEX_DUMP_BYTES = 4096,
	DF_MAX_EMBEDDED_IMAGE_BYTES = 8 * 1024 * 1024,
	DF_XMP_INLINE_VALUE_LIMIT = 200,
	DF_TEST_FAILURES_MAX = 32
};

typedef struct df_metadata_state
{
	char test_raw_source_xmp_path[DF_PATH_CAP];
	df_array test_raw_source_xmp; /* uint8_t */
	int32_t test_failure_actions[DF_TEST_FAILURES_MAX];
	size_t test_failure_count;
	bool initialized;
} df_metadata_state;

static df_metadata_state g_metadata_state;

static df_metadata_state* metadata_state(void)
{
	if (!g_metadata_state.initialized)
	{
		df_array_init(&g_metadata_state.test_raw_source_xmp, sizeof(uint8_t));
		g_metadata_state.test_raw_source_xmp.alloc = df_alloc_process();
		g_metadata_state.initialized = true;
	}
	return &g_metadata_state;
}

/* ---- Small helpers ------------------------------------------------------------------------------------------- */

static dd_string arena_copy_str(dd_arena* arena, dd_string s)
{
	if (s.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	uint8_t* p = (uint8_t*)dd_arena_alloc(arena, s.len + 1, 1);
	if (p == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	memcpy(p, s.p, s.len);
	p[s.len] = 0;
	return dd_string_make(p, s.len);
}

static sys_mutex g_metadata_err_lock;

static dd_status set_error_msg(dd_status status, dd_error* error, const char* msg)
{
	if (error != NULL && msg != NULL)
	{
		dd_fail(error, status, df_cs(msg));
	}
	return status;
}

static void record_xmp_error(dd_string context, dd_string message)
{
	sys_mutex_lock_exclusive(&g_metadata_err_lock);
	++df_file_perf()->metadata_errors;
	sys_mutex_unlock_exclusive(&g_metadata_err_lock);
	df_log_once(context, message);
}

static dd_string path_with_extension(dd_string path, dd_string ext, dd_slice_u8 out)
{
	const dd_string cur_ext = sys_path_extension(path);
	const size_t stem_len = path.len - cur_ext.len;
	(void)df_text_copy(out, dd_string_make(path.p, stem_len));
	return df_text_append(out, ext);
}

static dd_status blob_from_file(dd_string path, df_array* out)
{
	df_array_clear(out);
	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	dd_status st = sys_file_open(path, mode, &f, NULL);
	if (st != DD_OK)
	{
		return st;
	}
	uint64_t fsize = 0;
	st = sys_file_size(&f, &fsize, NULL);
	if (st == DD_OK && fsize > 0)
	{
		if (fsize > (uint64_t)SIZE_MAX)
		{
			st = DD_TOO_LARGE;
		}
		else
		{
			st = df_array_reserve(out, (size_t)fsize);
			if (st == DD_OK)
			{
				size_t got = 0;
				st = sys_file_read_at(&f, 0, dd_slice_u8_make(out->p, (size_t)fsize), &got, NULL);
				if (st == DD_OK)
				{
					out->count = got;
				}
			}
		}
	}
	sys_file_close(&f);
	return st;
}

static dd_string file_write_error(dd_string path, dd_slice_u8 out)
{
	sys_file_info info;
	memset(&info, 0, sizeof info);
	const dd_status st = sys_path_info(path, &info, NULL);
	if (st == DD_OK && (info.attributes & SYS_ATTR_READ_ONLY) != 0)
	{
		return df_text_copy(out, df_cs("the file is read-only"));
	}
	if (st == DD_NOT_FOUND)
	{
		return df_text_copy(out, df_cs("the file does not exist"));
	}
	return df_text_copy(out, df_string_empty());
}

static dd_status make_file_writable(dd_string path)
{
	sys_file_info info;
	memset(&info, 0, sizeof info);
	const dd_status st = sys_path_info(path, &info, NULL);
	if (st != DD_OK)
	{
		return st;
	}
	if ((info.attributes & SYS_ATTR_READ_ONLY) == 0)
	{
		return DD_OK;
	}
	return sys_path_set_attributes(path, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, NULL);
}

static bool string_contains(dd_string haystack, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (haystack.len < needle.len)
	{
		return false;
	}
	const size_t limit = haystack.len - needle.len;
	for (size_t i = 0; i <= limit; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

/* ---- EXIF metadata ------------------------------------------------------------------------------------------- */

static bool is_junk(const uint8_t* p, size_t s)
{
	static const uint8_t junk_marker[4] = {0x12, 0xf8, 0x0f, 0x3b};
	return s >= 4 && memcmp(p, junk_marker, 4) == 0;
}

/* Vendors (e.g. Samsung SM-G900F) pack binary blobs into text tags such as UserComment,
   sometimes behind a valid "ASCII\0\0\0" character code. Control characters other than
   tab, newline and return prove the payload is not readable text. */
static bool is_binary_text(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t u = text.p[i];
		if (u < 0x20 && u != '\t' && u != '\n' && u != '\r')
		{
			return true;
		}
		if (u == 0x7f)
		{
			return true;
		}
	}
	return false;
}

/* Samsung ISP writes a "JKJK" scene/exposure block map plus "FAFA" focus records into text tags.
   Naming the block is more use in the verbose listing than an empty or truncated value. */
static dd_string vendor_blob_name(dd_view_u8 bytes)
{
	if (bytes.p == NULL || bytes.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	if (string_contains(dd_string_make(bytes.p, bytes.len), df_cs("JKJK")))
	{
		return df_cs("Samsung camera debug data");
	}
	return dd_string_make(NULL, 0);
}

dd_orientation df_metadata_exif_orientation(dd_view_u8 cs)
{
	const lf_exif_summary summary = lf_summarize_exif(cs);
	return summary.has_orientation ? (dd_orientation)summary.orientation : DD_ORIENTATION_TOP_LEFT;
}

dd_status df_metadata_exif_fix_dims(dd_view_u8 cs, int32_t image_width, int32_t image_height, df_array* out)
{
	static const uint8_t exif_sig[6] = {0x45, 0x78, 0x69, 0x66, 0x00, 0x00};
	LD_CHECK(out != NULL);
	LD_CHECK(cs.len >= sizeof exif_sig && memcmp(cs.p, exif_sig, sizeof exif_sig) == 0);

	df_array_clear(out);
	const dd_status st = df_array_append(out, cs);
	if (st != DD_OK)
	{
		return st;
	}

	if (out->count <= sizeof exif_sig)
	{
		return DD_OK;
	}

	const uint32_t width = (uint32_t)image_width;
	const uint32_t height = (uint32_t)image_height;

	const lf_exif_number numbers[6] = {
		{LF_EXIF_DIRECTORY_PRIMARY, 0x0112, 1}, /* Orientation */
		{LF_EXIF_DIRECTORY_THUMBNAIL, 0x0112, 1},
		{LF_EXIF_DIRECTORY_EXIF, 0xa002, width},              /* PixelXDimension */
		{LF_EXIF_DIRECTORY_EXIF, 0xa003, height},             /* PixelYDimension */
		{LF_EXIF_DIRECTORY_INTEROPERABILITY, 0x1001, width},  /* RelatedImageWidth */
		{LF_EXIF_DIRECTORY_INTEROPERABILITY, 0x1002, height}, /* RelatedImageLength */
	};

	const dd_slice_u8 tiff = dd_slice_of(out->p + sizeof exif_sig, out->count - sizeof exif_sig);
	const lf_exif_number_list list = {numbers, 6};
	(void)lf_set_exif_numbers(tiff, list);
	return DD_OK;
}

static dd_string exif_date_text(int64_t date_val, dd_slice_u8 out)
{
	const txt_date td = {(uint64_t)date_val};
	const txt_day d = txt_date_to_day(td);
	const int n = snprintf((char*)out.p, out.len, "%04d:%02d:%02d %02d:%02d:%02d", d.year, d.month, d.day, d.hour,
	                       d.minute, d.second);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(out.p, (size_t)n);
}

dd_status df_metadata_exif_make(const df_item_metadata* md, df_array* out, dd_error* error)
{
	const df_item_details* details = df_item_details_of(md);
	static const uint8_t exif_sig[6] = {0x45, 0x78, 0x69, 0x66, 0x00, 0x00};
	LD_CHECK(md != NULL && out != NULL);

	lf_exif_fields f;
	memset(&f, 0, sizeof f);

	if (md->orientation != DD_ORIENTATION_NONE)
	{
		f.has_orientation = true;
		f.orientation = (uint16_t)md->orientation;
	}
	if (fabsf(md->f_number) > FLT_EPSILON)
	{
		f.has_f_number = true;
		f.f_number = (double)md->f_number;
	}
	if (fabsf(md->exposure_time) > FLT_EPSILON)
	{
		f.has_exposure_time = true;
		f.exposure_time = (double)md->exposure_time;
	}
	if (md->iso_speed != 0)
	{
		f.has_iso_speed = true;
		f.iso_speed = md->iso_speed;
	}
	if (fabsf(md->focal_length) > FLT_EPSILON)
	{
		f.has_focal_length = true;
		f.focal_length = (double)md->focal_length;
	}
	if (md->focal_length_35mm_equivalent != 0)
	{
		f.has_focal_length_35mm = true;
		f.focal_length_35mm = md->focal_length_35mm_equivalent;
	}

	if (df_interned_text(md->camera_manufacturer).len != 0)
	{
		f.camera_make = df_interned_text(md->camera_manufacturer);
	}
	if (df_interned_text(md->camera_model).len != 0)
	{
		f.camera_model = df_interned_text(md->camera_model);
	}
	if (df_interned_text(details->artist).len != 0)
	{
		f.artist = df_interned_text(details->artist);
	}
	if (df_interned_text(md->lens).len != 0)
	{
		f.lens = df_interned_text(md->lens);
	}
	if (df_interned_text(details->copyright_notice).len != 0)
	{
		f.copyright = df_interned_text(details->copyright_notice);
	}
	if (df_interned_text(md->description).len != 0)
	{
		f.description = df_interned_text(md->description);
	}
	if (df_interned_text(details->comment).len != 0)
	{
		f.comment = df_interned_text(details->comment);
	}

	char orig_buf[32];
	char mod_buf[32];
	char dig_buf[32];

	/* Never the resolved date: writing that into DateTimeOriginal would forge a capture time for any
	   file whose Original was inferred from a lower-authority source. */
	const int64_t original = df_date_pack_original(&md->dates);
	if (df_date_is_valid(original))
	{
		f.original = exif_date_text(original, dd_slice_of((uint8_t*)orig_buf, sizeof orig_buf));
	}

	const int64_t modified = df_date_pack_modified(&md->dates);
	if (df_date_is_valid(modified))
	{
		f.modified = exif_date_text(modified, dd_slice_of((uint8_t*)mod_buf, sizeof mod_buf));
	}

	const int64_t created = df_date_pack_created(&md->dates);
	if (df_date_is_valid(created))
	{
		f.digitized = exif_date_text(created, dd_slice_of((uint8_t*)dig_buf, sizeof dig_buf));
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	size_t tiff_size = 0;
	dd_status st = lf_make_exif(&f, &scratch, dd_slice_of(NULL, 0), &tiff_size, error);
	if (st != DD_OK && st != DD_TOO_SMALL)
	{
		dd_arena_free(&scratch);
		return st;
	}

	df_array_clear(out);
	st = df_array_reserve(out, sizeof exif_sig + tiff_size);
	if (st != DD_OK)
	{
		dd_arena_free(&scratch);
		return st;
	}

	st = df_array_append(out, dd_view_u8_make(exif_sig, sizeof exif_sig));
	if (st != DD_OK)
	{
		dd_arena_free(&scratch);
		return st;
	}

	const size_t base = out->count;
	out->count = base + tiff_size;
	size_t written = 0;
	st = lf_make_exif(&f, &scratch, dd_slice_of(out->p + base, tiff_size), &written, error);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_array_clear(out);
		return st;
	}
	out->count = base + written;
	return DD_OK;
}

static const char* directory_title(uint32_t ifd)
{
	switch (ifd)
	{
	case 0: return "Main image (IFD0)";
	case 1: return "Thumbnail (IFD1)";
	case 2: return "Exif";
	case 3: return "GPS";
	case 4: return "Interoperability";
	default: return "Other";
	}
}

static uint16_t read_u16(const uint8_t* q, bool little)
{
	const uint32_t first = q[0];
	const uint32_t second = q[1];
	return (uint16_t)(little ? first | (second << 8) : (first << 8) | second);
}

static uint32_t read_u32(const uint8_t* q, bool little)
{
	return little ? ((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24))
	              : (((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | (uint32_t)q[3]);
}

static bool read_listed_number(const lf_exif_listing* listing, uint32_t tag, double* out)
{
	const lf_exif_listing_directory_list dirs = lf_exif_listing_directories(listing);
	for (size_t di = 0; di < dirs.len; ++di)
	{
		const lf_exif_listing_directory* directory = &dirs.p[di];
		if (directory->directory != (uint32_t)LF_EXIF_DIRECTORY_EXIF)
		{
			continue;
		}

		const lf_exif_listing_entry_list entries = lf_exif_directory_entries(listing, directory);
		for (size_t ei = 0; ei < entries.len; ++ei)
		{
			const lf_exif_listing_entry* e = &entries.p[ei];
			if (e->tag != tag)
			{
				continue;
			}
			const dd_view_u8 bytes = dd_block_bytes(&listing->block, e->bytes);
			if (bytes.len == 0 || e->count == 0)
			{
				return false;
			}

			size_t size = 0;
			switch (e->type)
			{
			case 3:
			case 8: size = 2; break;
			case 4:
			case 9: size = 4; break;
			case 5:
			case 10: size = 8; break;
			default: return false;
			}

			if (bytes.len < size)
			{
				return false;
			}

			const bool little = listing->little_endian != 0;
			const uint8_t* p = bytes.p;
			switch (e->type)
			{
			case 3: *out = (double)read_u16(p, little); return true;
			case 8: *out = (double)(int16_t)read_u16(p, little); return true;
			case 4: *out = (double)read_u32(p, little); return true;
			case 9: *out = (double)(int32_t)read_u32(p, little); return true;
			case 5:
			{
				const uint32_t den = read_u32(p + 4, little);
				if (den == 0)
				{
					return false;
				}
				*out = (double)read_u32(p, little) / (double)den;
				return true;
			}
			default:
			{
				const int32_t den = (int32_t)read_u32(p + 4, little);
				if (den == 0)
				{
					return false;
				}
				*out = (double)(int32_t)read_u32(p, little) / (double)den;
				return true;
			}
			}
		}
		return false;
	}
	return false;
}

static dd_status exif_listing_to_info(const lf_exif_listing* listing, df_metadata_kv_list* out)
{
	dd_status st = DD_OK;
	const lf_exif_listing_directory_list dirs = lf_exif_listing_directories(listing);
	for (size_t di = 0; di < dirs.len; ++di)
	{
		const lf_exif_listing_directory* directory = &dirs.p[di];
		const lf_exif_listing_entry_list entries = lf_exif_directory_entries(listing, directory);

		char key_buf[128];
		char id_buf[64];
		(void)snprintf(key_buf, sizeof key_buf, "%s (%zu)", directory_title(directory->directory), entries.len);
		(void)snprintf(id_buf, sizeof id_buf, "exif.ifd.%u", directory->directory);

		df_metadata_kv section;
		memset(&section, 0, sizeof section);
		section.key = df_cs(key_buf);
		section.container = true;
		section.id = df_cs(id_buf);
		section.open_by_default = directory->directory == (uint32_t)LF_EXIF_DIRECTORY_EXIF;
		st = df_metadata_kv_list_add(out, &section);
		if (st != DD_OK)
		{
			return st;
		}

		for (size_t ei = 0; ei < entries.len; ++ei)
		{
			const lf_exif_listing_entry* e = &entries.p[ei];
			const dd_string rendered = dd_block_string(&listing->block, e->value);
			const dd_view_u8 bytes = dd_block_bytes(&listing->block, e->bytes);
			const dd_string vendor = vendor_blob_name(bytes);
			const bool readable = vendor.len == 0 && (rendered.len != 0 || bytes.len <= 4) &&
			                      !is_junk(rendered.p, rendered.len) && !is_binary_text(rendered);

			char row_key[64];
			char row_val[128];
			char row_shape[64];
			char row_id[64];

			dd_string key_str;
			if (e->has_name != 0)
			{
				key_str = dd_block_string(&listing->block, e->name);
			}
			else
			{
				(void)snprintf(row_key, sizeof row_key, "Tag 0x%04x", e->tag);
				key_str = df_cs(row_key);
			}

			dd_string val_str;
			if (readable)
			{
				val_str = rendered;
			}
			else
			{
				const dd_string label = vendor.len != 0 ? vendor : df_cs("binary");
				(void)snprintf(row_val, sizeof row_val, "%.*s, %zu bytes", (int)label.len, (const char*)label.p,
				               bytes.len);
				val_str = df_cs(row_val);
			}

			const dd_string type_name = lf_exif_type_name((uint16_t)e->type);
			(void)snprintf(row_shape, sizeof row_shape, "%.*s x%u, 0x%04x", (int)type_name.len,
			               (const char*)type_name.p, e->count, e->tag);
			(void)snprintf(row_id, sizeof row_id, "exif.%u.%04x", directory->directory, e->tag);

			df_metadata_kv row;
			memset(&row, 0, sizeof row);
			row.key = key_str;
			row.value = val_str;
			row.depth = 1;
			row.shape = df_cs(row_shape);
			row.id = df_cs(row_id);

			if (e->tag == 0x02bc && bytes.len != 0) /* TIFF XMLPacket holds XMP. */
			{
				df_metadata_kv_list properties;
				df_metadata_kv_list_init(&properties);
				st = df_metadata_xmp_to_info(bytes, &properties, NULL, NULL);
				const bool has_properties = st == DD_OK && properties.items.count != 0;
				if (has_properties)
				{
					row.value = df_string_empty();
					row.container = true;
					row.open_by_default = true;
					st = df_metadata_kv_list_add(out, &row);
					for (size_t i = 0; i < properties.items.count && st == DD_OK; ++i)
					{
						df_metadata_kv property = *(const df_metadata_kv*)df_array_at(&properties.items, i);
						if (property.depth == 0) property.open_by_default = true;
						property.depth += row.depth + 1;
						st = df_metadata_kv_list_add(out, &property);
					}
				}
				df_metadata_kv_list_free(&properties);
				if (st != DD_OK && st != DD_MALFORMED) return st;
				if (has_properties) continue;
			}

			if (bytes.len != 0)
			{
				const size_t kept = df_min_size(bytes.len, DF_MAX_HEX_DUMP_BYTES);
				row.detail_kind = DF_META_DETAIL_BINARY;
				row.detail.binary.bytes = dd_view_u8_make(bytes.p, kept);
				row.detail.binary.is_image = false;
			}

			st = df_metadata_kv_list_add(out, &row);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	const lf_exif_maker_note_value_list maker_notes = lf_exif_listing_maker_notes(listing);
	if (maker_notes.len != 0)
	{
		char title_buf[128];
		(void)snprintf(title_buf, sizeof title_buf, "MakerNote");

		for (size_t di = 0; di < dirs.len; ++di)
		{
			const lf_exif_listing_entry_list entries = lf_exif_directory_entries(listing, &dirs.p[di]);
			bool found_make = false;
			for (size_t ei = 0; ei < entries.len; ++ei)
			{
				if (entries.p[ei].tag == 0x010fu)
				{
					const dd_string trimmed = txt_str_trim(dd_block_string(&listing->block, entries.p[ei].value));
					if (trimmed.len != 0 && !is_binary_text(trimmed))
					{
						(void)snprintf(title_buf, sizeof title_buf, "MakerNote (%.*s)", (int)trimmed.len,
						               (const char*)trimmed.p);
					}
					found_make = true;
					break;
				}
			}
			if (found_make)
			{
				break;
			}
		}

		char sec_key[160];
		(void)snprintf(sec_key, sizeof sec_key, "%s (%zu)", title_buf, maker_notes.len);

		df_metadata_kv section;
		memset(&section, 0, sizeof section);
		section.key = df_cs(sec_key);
		section.container = true;
		section.id = df_cs("exif.mnote");
		st = df_metadata_kv_list_add(out, &section);
		if (st != DD_OK)
		{
			return st;
		}

		for (size_t mi = 0; mi < maker_notes.len; ++mi)
		{
			const lf_exif_maker_note_value* v = &maker_notes.p[mi];
			const dd_string rendered = dd_block_string(&listing->block, v->value);
			const bool readable = rendered.len != 0 && !is_junk(rendered.p, rendered.len) && !is_binary_text(rendered);

			char row_key[64];
			char row_shape[32];
			char row_id[48];

			dd_string key_str;
			if (v->has_name != 0)
			{
				key_str = dd_block_string(&listing->block, v->name);
			}
			else
			{
				(void)snprintf(row_key, sizeof row_key, "Tag 0x%04x", v->id);
				key_str = df_cs(row_key);
			}

			(void)snprintf(row_shape, sizeof row_shape, "0x%04x", v->id);
			(void)snprintf(row_id, sizeof row_id, "exif.mnote.%04x", v->id);

			df_metadata_kv row;
			memset(&row, 0, sizeof row);
			row.key = key_str;
			row.value = readable ? rendered : df_cs("binary");
			row.depth = 1;
			row.shape = df_cs(row_shape);
			row.id = df_cs(row_id);
			st = df_metadata_kv_list_add(out, &row);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	/* Facts the camera implied but did not record: arithmetic over the tags listed above. */
	{
		double focal_length = 0.0;
		double focal_35 = 0.0;
		double f_number = 0.0;
		double exposure = 0.0;
		double pixel_x = 0.0;
		double pixel_y = 0.0;

		const bool has_focal = read_listed_number(listing, 0x920a, &focal_length) && focal_length > 0.0;
		const bool has_focal_35 = read_listed_number(listing, 0xa405, &focal_35) && focal_35 > 0.0;
		const bool has_f_number = read_listed_number(listing, 0x829d, &f_number) && f_number > 0.0;
		const bool has_exposure = read_listed_number(listing, 0x829a, &exposure) && exposure > 0.0;
		const bool has_pixels = read_listed_number(listing, 0xa002, &pixel_x) &&
		                        read_listed_number(listing, 0xa003, &pixel_y) && pixel_x > 0.0 && pixel_y > 0.0;

		const double crop = (has_focal && has_focal_35) ? focal_35 / focal_length : 0.0;
		const double coc = crop > 0.0 ? 0.03 / crop : 0.0;

		df_metadata_kv derived[6];
		char val_bufs[6][64];
		char id_bufs[6][40];
		size_t derived_count = 0;

		if (crop > 0.0)
		{
			memset(&derived[derived_count], 0, sizeof derived[0]);
			(void)snprintf(val_bufs[derived_count], sizeof val_bufs[0], "%.2fx", crop);
			derived[derived_count].key = df_cs("Crop factor");
			derived[derived_count].value = df_cs(val_bufs[derived_count]);
			derived[derived_count].shape = df_cs("focal.35 / focal");
			derived_count++;
		}
		if (has_focal_35)
		{
			const double fov = df_rad2deg(2.0 * atan(36.0 / (2.0 * focal_35)));
			memset(&derived[derived_count], 0, sizeof derived[0]);
			(void)snprintf(val_bufs[derived_count], sizeof val_bufs[0], "%.1f\xC2\xB0 horizontal", fov);
			derived[derived_count].key = df_cs("Field of view");
			derived[derived_count].value = df_cs(val_bufs[derived_count]);
			derived[derived_count].shape = df_cs("36mm / focal.35");
			derived_count++;
		}
		if (coc > 0.0)
		{
			memset(&derived[derived_count], 0, sizeof derived[0]);
			(void)snprintf(val_bufs[derived_count], sizeof val_bufs[0], "%.3f mm", coc);
			derived[derived_count].key = df_cs("Circle of confusion");
			derived[derived_count].value = df_cs(val_bufs[derived_count]);
			derived[derived_count].shape = df_cs("0.03mm / crop");
			derived_count++;
		}
		if (coc > 0.0 && has_f_number)
		{
			const double hyperfocal = (focal_length * focal_length) / (f_number * coc) + focal_length;
			memset(&derived[derived_count], 0, sizeof derived[0]);
			(void)snprintf(val_bufs[derived_count], sizeof val_bufs[0], "%.2f m", hyperfocal / 1000.0);
			derived[derived_count].key = df_cs("Hyperfocal distance");
			derived[derived_count].value = df_cs(val_bufs[derived_count]);
			derived[derived_count].shape = df_cs("focal2 / (fnumber x coc)");
			derived_count++;
		}
		if (has_f_number && has_exposure)
		{
			const double light_value = 2.0 * log2(f_number) - log2(exposure);
			memset(&derived[derived_count], 0, sizeof derived[0]);
			(void)snprintf(val_bufs[derived_count], sizeof val_bufs[0], "%.1f EV", light_value);
			derived[derived_count].key = df_cs("Light value");
			derived[derived_count].value = df_cs(val_bufs[derived_count]);
			derived[derived_count].shape = df_cs("aperture + shutter, ISO 100");
			derived_count++;
		}
		if (has_pixels)
		{
			const double megapixels = (pixel_x * pixel_y) / 1000000.0;
			memset(&derived[derived_count], 0, sizeof derived[0]);
			(void)snprintf(val_bufs[derived_count], sizeof val_bufs[0], "%.1f MP", megapixels);
			derived[derived_count].key = df_cs("Megapixels");
			derived[derived_count].value = df_cs(val_bufs[derived_count]);
			derived[derived_count].shape = df_cs("width x height");
			derived_count++;
		}

		if (derived_count != 0)
		{
			char sec_key[64];
			(void)snprintf(sec_key, sizeof sec_key, "Derived (%zu)", derived_count);
			df_metadata_kv section;
			memset(&section, 0, sizeof section);
			section.key = df_cs(sec_key);
			section.container = true;
			section.id = df_cs("exif.derived");
			st = df_metadata_kv_list_add(out, &section);
			if (st != DD_OK)
			{
				return st;
			}

			for (size_t i = 0; i < derived_count; ++i)
			{
				(void)snprintf(id_bufs[i], sizeof id_bufs[0], "exif.derived.%zu", i);
				derived[i].depth = 1;
				derived[i].id = df_cs(id_bufs[i]);
				st = df_metadata_kv_list_add(out, &derived[i]);
				if (st != DD_OK)
				{
					return st;
				}
			}
		}
	}

	{
		const dd_view_u8 thumbnail = dd_block_bytes(&listing->block, listing->thumbnail);
		if (thumbnail.len != 0)
		{
			char val_buf[64];
			(void)snprintf(val_buf, sizeof val_buf, "%zu bytes", thumbnail.len);
			const size_t kept = df_min_size(thumbnail.len, DF_MAX_EMBEDDED_IMAGE_BYTES);

			df_metadata_kv row;
			memset(&row, 0, sizeof row);
			row.key = df_cs("Embedded thumbnail");
			row.value = df_cs(val_buf);
			row.id = df_cs("exif.thumbnail");
			row.shape = df_cs("binary");
			row.detail_kind = DF_META_DETAIL_BINARY;
			row.detail.binary.bytes = dd_view_u8_make(thumbnail.p, kept);
			row.detail.binary.is_image = true;
			st = df_metadata_kv_list_add(out, &row);
		}
	}

	return st;
}

dd_status df_metadata_exif_to_info(dd_view_u8 data, df_metadata_kv_list* out, dd_error* error)
{
	LD_CHECK(out != NULL);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_exif_listing* listing = NULL;
	dd_status st = lf_list_exif(data, NULL, &scratch, &pack, &listing, error);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return st;
	}

	st = exif_listing_to_info(listing, out);
	if (pack.allocated)
	{
		dd_block_free(&listing->block, pack.alloc);
	}
	return st;
}

/* ---- IPTC metadata ------------------------------------------------------------------------------------------- */

dd_status df_metadata_iptc_to_info(dd_view_u8 cs, df_metadata_kv_list* out, dd_error* error)
{
	LD_CHECK(out != NULL);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_iptc_listing* listing = NULL;
	dd_status st = lf_list_iptc(cs, &scratch, &pack, &listing, error);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return st;
	}

	const lf_iptc_listing_entry_list entries = lf_iptc_listing_entries(listing);
	for (size_t i = 0; i < entries.len; ++i)
	{
		df_metadata_kv row;
		memset(&row, 0, sizeof row);
		row.key = dd_block_string(&listing->block, entries.p[i].title);
		row.value = dd_block_string(&listing->block, entries.p[i].value);
		st = df_metadata_kv_list_add(out, &row);
		if (st != DD_OK)
		{
			break;
		}
	}

	if (pack.allocated)
	{
		dd_block_free(&listing->block, pack.alloc);
	}
	return st;
}

/* ---- XMP test hooks ------------------------------------------------------------------------------------------ */

void df_metadata_xmp_set_test_raw_source_xmp(dd_string path, dd_view_u8 xmp)
{
	df_metadata_state* st = metadata_state();
	df_path_copy(dd_slice_of((uint8_t*)st->test_raw_source_xmp_path, sizeof st->test_raw_source_xmp_path), path);
	df_array_clear(&st->test_raw_source_xmp);
	(void)df_array_append(&st->test_raw_source_xmp, xmp);
}

void df_metadata_xmp_set_test_update_failure_sequence(dd_view_i32 actions)
{
	df_metadata_state* st = metadata_state();
	const size_t n = df_min_size(actions.len, DF_TEST_FAILURES_MAX);
	for (size_t i = 0; i < n; ++i)
	{
		st->test_failure_actions[i] = actions.p[i];
	}
	st->test_failure_count = n;
}

static dd_status run_test_update_failure(dd_string update_path, dd_error* error)
{
	df_metadata_state* st = metadata_state();
	if (st->test_failure_count == 0)
	{
		return DD_OK;
	}

	const int32_t action = st->test_failure_actions[0];
	for (size_t i = 1; i < st->test_failure_count; ++i)
	{
		st->test_failure_actions[i - 1] = st->test_failure_actions[i];
	}
	st->test_failure_count--;

	if (action == 2)
	{
		sys_file f;
		memset(&f, 0, sizeof f);
		const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_OPEN_OR_CREATE, SYS_SHARE_ALL, 0, false};
		if (sys_file_open(update_path, mode, &f, NULL) == DD_OK)
		{
			uint64_t pos = 0;
			if (sys_file_size(&f, &pos, NULL) == DD_OK)
			{
				const uint8_t marker = 0;
				size_t done = 0;
				(void)sys_file_write_at(&f, pos, dd_view_u8_make(&marker, 1), &done, NULL);
			}
			sys_file_close(&f);
		}
	}

	return set_error_msg(DD_REFUSED, error, "test metadata update failure");
}

/* ---- XMP packet helpers -------------------------------------------------------------------------------------- */

static dd_status parse_packet(lf_xmp_meta* xmp, dd_string text, dd_error* error)
{
	if (!lf_xmp_meta_parse(xmp, text))
	{
		const dd_error status = lf_xmp_meta_status(xmp);
		if (error != NULL)
		{
			*error = status;
		}
		return status.status != DD_OK ? status.status : DD_MALFORMED;
	}
	return DD_OK;
}

static dd_status require_whole(const lf_xmp_meta* xmp, dd_error* error)
{
	const dd_error status = lf_xmp_meta_status(xmp);
	if (status.status != DD_OK)
	{
		if (error != NULL)
		{
			*error = status;
		}
		return status.status;
	}
	return DD_OK;
}

static dd_status serialize_packet(const lf_xmp_meta* xmp, const lf_xmp_serialize_options* options, df_array* out,
                                  dd_error* error)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_xmp_text* text = NULL;
	const dd_status st = lf_xmp_serialize(xmp, options, &scratch, &pack, &text, error);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return st;
	}

	const dd_view_u8 bytes = dd_block_bytes(&text->block, text->text);
	df_array_clear(out);
	const dd_status append_st = df_array_append(out, bytes);
	if (pack.allocated)
	{
		dd_block_free(&text->block, pack.alloc);
	}
	return append_st;
}

/* ---- Face regions: docs/faces.md#10-saving-names-to-files ---------------------------------------------------- */

static const dd_string FACE_NS_REGIONS = DD_STR("http://www.metadataworkinggroup.com/schemas/regions/");
static const dd_string FACE_NS_AREA = DD_STR("http://ns.adobe.com/xmp/sType/Area#");
static const dd_string FACE_NS_MICROSOFT = DD_STR("http://ns.microsoft.com/photo/1.2/");
static const dd_string FACE_NS_MICROSOFT_INFO = DD_STR("http://ns.microsoft.com/photo/1.2/t/RegionInfo#");
static const dd_string FACE_NS_MICROSOFT_REGION = DD_STR("http://ns.microsoft.com/photo/1.2/t/Region#");

typedef struct face_xmp_region
{
	dd_string path;
	bool face;
	bool has_name;
	dd_string name;
	bool has_area;
	df_rectd area;
	bool pixels;
	bool foreign_unit;
	bool renamed;
	bool removed;
} face_xmp_region;

typedef struct face_ms_region
{
	dd_string path;
	bool has_name;
	dd_string name;
	bool has_area;
	df_rectd area;
	bool renamed;
	bool removed;
} face_ms_region;

static bool face_held(lf_xmp_meta* m, dd_string schema, dd_string path, dd_arena* arena, dd_string* out)
{
	dd_string value = {NULL, 0};
	lf_xmp_option options = 0;
	if (!lf_xmp_get_property(m, schema, path, &value, &options) || (options & LF_XMP_COMPOSITE_MASK) != 0)
	{
		return false;
	}
	*out = arena_copy_str(arena, value);
	return true;
}

static bool face_real_at(lf_xmp_meta* m, dd_string schema, dd_string path, double* out)
{
	dd_string value = {NULL, 0};
	lf_xmp_option options = 0;
	if (!lf_xmp_get_property(m, schema, path, &value, &options) || (options & LF_XMP_COMPOSITE_MASK) != 0)
	{
		return false;
	}
	const dd_string trimmed = txt_str_trim(value);
	double parsed = 0.0;
	if (!txt_number_parse_double(trimmed, &parsed) || !isfinite(parsed))
	{
		return false;
	}
	*out = parsed;
	return true;
}

static bool face_same_name(bool has_a, dd_string a, dd_string b)
{
	return has_a && txt_icmp(txt_str_trim(a), txt_str_trim(b)) == 0;
}

static void face_write_area(lf_xmp_meta* m, dd_string rs, dd_string st, dd_string item, df_rectd a)
{
	char path_buf[512];
	char num_buf[32];

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*sArea/%.*sx", (int)item.len, (const char*)item.p, (int)rs.len,
	               (const char*)rs.p, (int)st.len, (const char*)st.p);
	(void)snprintf(num_buf, sizeof num_buf, "%.6f", df_clamp_f64(a.x + a.width / 2.0, -1.0, 2.0));
	(void)lf_xmp_set_property(m, FACE_NS_REGIONS, df_cs(path_buf), df_cs(num_buf), 0);

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*sArea/%.*sy", (int)item.len, (const char*)item.p, (int)rs.len,
	               (const char*)rs.p, (int)st.len, (const char*)st.p);
	(void)snprintf(num_buf, sizeof num_buf, "%.6f", df_clamp_f64(a.y + a.height / 2.0, -1.0, 2.0));
	(void)lf_xmp_set_property(m, FACE_NS_REGIONS, df_cs(path_buf), df_cs(num_buf), 0);

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*sArea/%.*sw", (int)item.len, (const char*)item.p, (int)rs.len,
	               (const char*)rs.p, (int)st.len, (const char*)st.p);
	(void)snprintf(num_buf, sizeof num_buf, "%.6f", df_clamp_f64(a.width, -1.0, 2.0));
	(void)lf_xmp_set_property(m, FACE_NS_REGIONS, df_cs(path_buf), df_cs(num_buf), 0);

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*sArea/%.*sh", (int)item.len, (const char*)item.p, (int)rs.len,
	               (const char*)rs.p, (int)st.len, (const char*)st.p);
	(void)snprintf(num_buf, sizeof num_buf, "%.6f", df_clamp_f64(a.height, -1.0, 2.0));
	(void)lf_xmp_set_property(m, FACE_NS_REGIONS, df_cs(path_buf), df_cs(num_buf), 0);

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*sArea/%.*sunit", (int)item.len, (const char*)item.p, (int)rs.len,
	               (const char*)rs.p, (int)st.len, (const char*)st.p);
	(void)lf_xmp_set_property(m, FACE_NS_REGIONS, df_cs(path_buf), df_cs("normalized"), 0);
}

static void people_in_image_remove(lf_xmp_meta* m, dd_string target, dd_arena* arena)
{
	df_array names;
	df_array_init(&names, sizeof(dd_string));
	const int32_t count = lf_xmp_count_array_items(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"));
	for (int32_t i = 1; i <= count; ++i)
	{
		dd_string name = {NULL, 0};
		if (lf_xmp_get_array_item(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"), i, &name, NULL))
		{
			dd_string* slot = (dd_string*)df_array_push(&names);
			if (slot != NULL)
			{
				*slot = arena_copy_str(arena, name);
			}
		}
	}

	bool changed = false;
	for (size_t i = names.count; i > 0; --i)
	{
		const dd_string* n = (const dd_string*)df_array_at(&names, i - 1);
		if (txt_icmp(txt_str_trim(*n), txt_str_trim(target)) == 0)
		{
			df_array_remove(&names, i - 1);
			changed = true;
		}
	}

	if (changed)
	{
		(void)lf_xmp_delete_property(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"));
		for (size_t i = 0; i < names.count; ++i)
		{
			const dd_string* n = (const dd_string*)df_array_at(&names, i);
			if (txt_str_trim(*n).len != 0)
			{
				(void)lf_xmp_append_array_item(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"), LF_XMP_VALUE_IS_ARRAY, *n,
				                               0);
			}
		}
	}
	df_array_free(&names);
}

static void people_in_image_rename(lf_xmp_meta* m, dd_string from_name, dd_string to_name, dd_arena* arena)
{
	df_array names;
	df_array_init(&names, sizeof(dd_string));
	const int32_t count = lf_xmp_count_array_items(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"));
	for (int32_t i = 1; i <= count; ++i)
	{
		dd_string name = {NULL, 0};
		if (lf_xmp_get_array_item(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"), i, &name, NULL))
		{
			dd_string* slot = (dd_string*)df_array_push(&names);
			if (slot != NULL)
			{
				*slot = arena_copy_str(arena, name);
			}
		}
	}

	bool changed = false;
	for (size_t i = 0; i < names.count; ++i)
	{
		dd_string* n = (dd_string*)df_array_at(&names, i);
		if (txt_icmp(txt_str_trim(*n), txt_str_trim(from_name)) == 0)
		{
			*n = to_name;
			changed = true;
		}
	}

	if (changed)
	{
		df_array unique;
		df_array_init(&unique, sizeof(dd_string));
		for (size_t i = 0; i < names.count; ++i)
		{
			const dd_string* n = (const dd_string*)df_array_at(&names, i);
			if (txt_str_trim(*n).len == 0)
			{
				continue;
			}
			bool dup = false;
			for (size_t j = 0; j < unique.count; ++j)
			{
				const dd_string* u = (const dd_string*)df_array_at(&unique, j);
				if (txt_icmp(*u, *n) == 0)
				{
					dup = true;
					break;
				}
			}
			if (!dup)
			{
				dd_string* slot = (dd_string*)df_array_push(&unique);
				if (slot != NULL)
				{
					*slot = *n;
				}
			}
		}

		(void)lf_xmp_delete_property(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"));
		for (size_t i = 0; i < unique.count; ++i)
		{
			const dd_string* u = (const dd_string*)df_array_at(&unique, i);
			(void)lf_xmp_append_array_item(m, LF_XMP_NS_IPTC_EXT, df_cs("PersonInImage"), LF_XMP_VALUE_IS_ARRAY, *u, 0);
		}
		df_array_free(&unique);
	}
	df_array_free(&names);
}

static df_rectd stored_area_of(const face_xmp_region* r, df_faces_region_space space, dd_orientation orientation)
{
	return space == DF_FACES_SPACE_UPRIGHT ? df_faces_to_stored(r->area, orientation) : r->area;
}

static bool face_names_anywhere(const df_array* list_items, const df_array* added, dd_string name)
{
	for (size_t i = 0; i < list_items->count; ++i)
	{
		const face_xmp_region* r = (const face_xmp_region*)df_array_at(list_items, i);
		if (r->face && !r->removed && face_same_name(r->has_name, r->name, name))
		{
			return true;
		}
	}
	for (size_t i = 0; i < added->count; ++i)
	{
		const face_xmp_region* r = (const face_xmp_region*)df_array_at(added, i);
		if (r->face && !r->removed && face_same_name(r->has_name, r->name, name))
		{
			return true;
		}
	}
	return false;
}

static face_xmp_region* face_region_at(df_array* list_items, df_array* added, df_rectd face, bool has_named,
                                       dd_string named, df_faces_region_space space, dd_orientation orientation)
{
	face_xmp_region* best = NULL;
	double best_overlap = 0.0;

	for (size_t i = 0; i < list_items->count; ++i)
	{
		face_xmp_region* r = (face_xmp_region*)df_array_at(list_items, i);
		if (!r->face || r->removed || !r->has_area)
		{
			continue;
		}
		if (has_named && !face_same_name(r->has_name, r->name, named))
		{
			continue;
		}
		const double overlap = df_faces_region_overlap(face, stored_area_of(r, space, orientation));
		if (overlap > best_overlap)
		{
			best = r;
			best_overlap = overlap;
		}
	}

	for (size_t i = 0; i < added->count; ++i)
	{
		face_xmp_region* r = (face_xmp_region*)df_array_at(added, i);
		if (!r->face || r->removed || !r->has_area)
		{
			continue;
		}
		if (has_named && !face_same_name(r->has_name, r->name, named))
		{
			continue;
		}
		const double overlap = df_faces_region_overlap(face, r->area);
		if (overlap > best_overlap)
		{
			best = r;
			best_overlap = overlap;
		}
	}

	return best;
}

static face_ms_region* face_microsoft_at(df_array* ms_items, df_rectd face, dd_string named)
{
	face_ms_region* best = NULL;
	double best_overlap = 0.0;
	for (size_t i = 0; i < ms_items->count; ++i)
	{
		face_ms_region* m = (face_ms_region*)df_array_at(ms_items, i);
		if (m->removed || !m->has_area || !face_same_name(m->has_name, m->name, named))
		{
			continue;
		}
		const double overlap = df_faces_region_overlap(face, m->area);
		if (overlap > best_overlap)
		{
			best = m;
			best_overlap = overlap;
		}
	}
	return best;
}

static dd_status apply_face_names(lf_xmp_meta* meta, const df_face_name_edits* edits, dd_error* error)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	const dd_string rs = arena_copy_str(&scratch, lf_xmp_register_namespace(meta, FACE_NS_REGIONS, df_cs("mwg-rs")));
	const dd_string st = arena_copy_str(&scratch, lf_xmp_register_namespace(meta, FACE_NS_AREA, df_cs("stArea")));
	const dd_string dim = arena_copy_str(&scratch,
	                                     lf_xmp_register_namespace(meta, LF_XMP_NS_XMP_DIMENSIONS, df_cs("stDim")));

	char list_buf[128];
	char applied_buf[128];
	(void)snprintf(list_buf, sizeof list_buf, "Regions/%.*sRegionList", (int)rs.len, (const char*)rs.p);
	(void)snprintf(applied_buf, sizeof applied_buf, "Regions/%.*sAppliedToDimensions/%.*s", (int)rs.len,
	               (const char*)rs.p, (int)dim.len, (const char*)dim.p);
	const dd_string list = df_cs(list_buf);

	ld_size applied_to = {0, 0};
	{
		char w_buf[160];
		char h_buf[160];
		(void)snprintf(w_buf, sizeof w_buf, "%sw", applied_buf);
		(void)snprintf(h_buf, sizeof h_buf, "%sh", applied_buf);
		double aw = 0.0;
		double ah = 0.0;
		if (face_real_at(meta, FACE_NS_REGIONS, df_cs(w_buf), &aw) &&
		    face_real_at(meta, FACE_NS_REGIONS, df_cs(h_buf), &ah) && aw >= 1.0 && ah >= 1.0 && aw < 1e9 && ah < 1e9)
		{
			applied_to.width = txt_number_round32(aw);
			applied_to.height = txt_number_round32(ah);
		}
	}

	df_array list_items;
	df_array_init(&list_items, sizeof(face_xmp_region));
	const int32_t count = lf_xmp_count_array_items(meta, FACE_NS_REGIONS, list);

	for (int32_t i = 1; i <= count; ++i)
	{
		face_xmp_region r;
		memset(&r, 0, sizeof r);

		char p_buf[256];
		(void)snprintf(p_buf, sizeof p_buf, "%s[%d]", list_buf, i);
		r.path = arena_copy_str(&scratch, df_cs(p_buf));

		char t_buf[320];
		(void)snprintf(t_buf, sizeof t_buf, "%s/%.*sType", p_buf, (int)rs.len, (const char*)rs.p);
		dd_string type_str = {NULL, 0};
		if (face_held(meta, FACE_NS_REGIONS, df_cs(t_buf), &scratch, &type_str))
		{
			r.face = txt_icmp(txt_str_trim(type_str), df_cs("Face")) == 0;
		}

		(void)snprintf(t_buf, sizeof t_buf, "%s/%.*sName", p_buf, (int)rs.len, (const char*)rs.p);
		r.has_name = face_held(meta, FACE_NS_REGIONS, df_cs(t_buf), &scratch, &r.name);

		char at_buf[320];
		(void)snprintf(at_buf, sizeof at_buf, "%s/%.*sArea/%.*s", p_buf, (int)rs.len, (const char*)rs.p, (int)st.len,
		               (const char*)st.p);
		double x = 0.0;
		double y = 0.0;
		double w = 0.0;
		double h = 0.0;
		char u_buf[384];
		(void)snprintf(u_buf, sizeof u_buf, "%sx", at_buf);
		const bool has_x = face_real_at(meta, FACE_NS_REGIONS, df_cs(u_buf), &x);
		(void)snprintf(u_buf, sizeof u_buf, "%sy", at_buf);
		const bool has_y = face_real_at(meta, FACE_NS_REGIONS, df_cs(u_buf), &y);
		(void)snprintf(u_buf, sizeof u_buf, "%sw", at_buf);
		const bool has_w = face_real_at(meta, FACE_NS_REGIONS, df_cs(u_buf), &w);
		(void)snprintf(u_buf, sizeof u_buf, "%sh", at_buf);
		const bool has_h = face_real_at(meta, FACE_NS_REGIONS, df_cs(u_buf), &h);
		(void)snprintf(u_buf, sizeof u_buf, "%sunit", at_buf);
		dd_string unit = {NULL, 0};
		const bool has_unit = face_held(meta, FACE_NS_REGIONS, df_cs(u_buf), &scratch, &unit);

		if (has_x && has_y && has_w && has_h && w > 0.0 && h > 0.0)
		{
			if (!has_unit || txt_icmp(txt_str_trim(unit), df_cs("normalized")) == 0)
			{
				r.has_area = true;
				r.area = (df_rectd){x - w / 2.0, y - h / 2.0, w, h};
			}
			else if (txt_icmp(txt_str_trim(unit), df_cs("pixel")) == 0 && applied_to.width > 0 && applied_to.height > 0)
			{
				const double sx = 1.0 / (double)applied_to.width;
				const double sy = 1.0 / (double)applied_to.height;
				r.has_area = true;
				r.area = (df_rectd){(x - w / 2.0) * sx, (y - h / 2.0) * sy, w * sx, h * sy};
				r.pixels = true;
			}
			else
			{
				r.foreign_unit = true;
			}
		}

		face_xmp_region* slot = (face_xmp_region*)df_array_push(&list_items);
		if (slot != NULL)
		{
			*slot = r;
		}
	}

	/* A region the packet holds in a form its paths cannot name stops the edit, before anything is decided by it. */
	dd_status status = require_whole(meta, error);
	if (status != DD_OK)
	{
		df_array_free(&list_items);
		dd_arena_free(&scratch);
		return status;
	}

	const df_faces_region_space space = df_faces_space_of_regions(applied_to, edits->stored, edits->orientation);
	bool has_areas = false;
	for (size_t i = 0; i < list_items.count; ++i)
	{
		const face_xmp_region* r = (const face_xmp_region*)df_array_at(&list_items, i);
		if (r->has_area || r->foreign_unit)
		{
			has_areas = true;
			break;
		}
	}

	bool places_faces = false;
	for (size_t i = 0; i < edits->edits.count; ++i)
	{
		const df_face_name_edit* e = (const df_face_name_edit*)df_array_at(&edits->edits, i);
		if (e->what != DF_FACE_EDIT_RENAME && e->has_area)
		{
			places_faces = true;
			break;
		}
	}

	if (space == DF_FACES_SPACE_STALE && has_areas && places_faces)
	{
		df_array_free(&list_items);
		dd_arena_free(&scratch);
		return set_error_msg(DD_MALFORMED, error, "the face regions in this file no longer fit its picture");
	}

	df_array microsoft_items;
	df_array_init(&microsoft_items, sizeof(face_ms_region));
	dd_string mp_info = {NULL, 0};
	dd_string mp_region = {NULL, 0};

	if (lf_xmp_namespace_prefix(meta, FACE_NS_MICROSOFT_INFO, &mp_info) &&
	    lf_xmp_namespace_prefix(meta, FACE_NS_MICROSOFT_REGION, &mp_region) &&
	    lf_xmp_exists(meta, FACE_NS_MICROSOFT, df_cs("RegionInfo")))
	{
		mp_info = arena_copy_str(&scratch, mp_info);
		mp_region = arena_copy_str(&scratch, mp_region);
		char mp_list_buf[128];
		(void)snprintf(mp_list_buf, sizeof mp_list_buf, "RegionInfo/%.*sRegions", (int)mp_info.len,
		               (const char*)mp_info.p);
		const int32_t mp_count = lf_xmp_count_array_items(meta, FACE_NS_MICROSOFT, df_cs(mp_list_buf));

		for (int32_t i = 1; i <= mp_count; ++i)
		{
			face_ms_region r;
			memset(&r, 0, sizeof r);

			char p_buf[256];
			(void)snprintf(p_buf, sizeof p_buf, "%s[%d]", mp_list_buf, i);
			r.path = arena_copy_str(&scratch, df_cs(p_buf));

			char f_buf[320];
			(void)snprintf(f_buf, sizeof f_buf, "%s/%.*sPersonDisplayName", p_buf, (int)mp_region.len,
			               (const char*)mp_region.p);
			r.has_name = face_held(meta, FACE_NS_MICROSOFT, df_cs(f_buf), &scratch, &r.name);

			(void)snprintf(f_buf, sizeof f_buf, "%s/%.*sRectangle", p_buf, (int)mp_region.len,
			               (const char*)mp_region.p);
			dd_string rect_str = {NULL, 0};
			if (face_held(meta, FACE_NS_MICROSOFT, df_cs(f_buf), &scratch, &rect_str))
			{
				dd_string parts[4];
				size_t part_count = 0;
				/* Split by comma */
				const uint8_t* p = rect_str.p;
				size_t start = 0;
				for (size_t j = 0; j <= rect_str.len && part_count < 4; ++j)
				{
					if (j == rect_str.len || p[j] == ',')
					{
						parts[part_count++] = dd_string_make(p + start, j - start);
						start = j + 1;
					}
				}
				if (part_count == 4)
				{
					double vals[4];
					bool ok = true;
					for (size_t k = 0; k < 4; ++k)
					{
						if (!txt_number_parse_double(txt_str_trim(parts[k]), &vals[k]))
						{
							ok = false;
							break;
						}
					}
					if (ok && vals[2] > 0.0 && vals[3] > 0.0)
					{
						r.has_area = true;
						r.area = (df_rectd){vals[0], vals[1], vals[2], vals[3]};
					}
				}
			}

			face_ms_region* slot = (face_ms_region*)df_array_push(&microsoft_items);
			if (slot != NULL)
			{
				*slot = r;
			}
		}
	}

	df_array added;
	df_array_init(&added, sizeof(face_xmp_region));

	bool has_mwg_face = false;
	for (size_t i = 0; i < list_items.count; ++i)
	{
		if (((const face_xmp_region*)df_array_at(&list_items, i))->face)
		{
			has_mwg_face = true;
			break;
		}
	}

	bool names_a_face = false;
	for (size_t i = 0; i < edits->edits.count; ++i)
	{
		if (((const df_face_name_edit*)df_array_at(&edits->edits, i))->what == DF_FACE_EDIT_NAME)
		{
			names_a_face = true;
			break;
		}
	}

	if (!has_mwg_face && names_a_face)
	{
		for (size_t i = 0; i < microsoft_items.count; ++i)
		{
			const face_ms_region* m = (const face_ms_region*)df_array_at(&microsoft_items, i);
			if (!m->has_name || txt_str_trim(m->name).len == 0)
			{
				continue;
			}
			face_xmp_region r;
			memset(&r, 0, sizeof r);
			r.face = true;
			r.has_name = true;
			r.name = txt_str_trim(m->name);
			r.has_area = m->has_area;
			r.area = m->area;
			face_xmp_region* slot = (face_xmp_region*)df_array_push(&added);
			if (slot != NULL)
			{
				*slot = r;
			}
		}
	}

	bool areas_written = false;

	for (size_t ei = 0; ei < edits->edits.count; ++ei)
	{
		const df_face_name_edit* edit = (const df_face_name_edit*)df_array_at(&edits->edits, ei);
		switch (edit->what)
		{
		case DF_FACE_EDIT_NAME:
		{
			const dd_string edit_name = df_cs(edit->name);
			const dd_string trimmed_name = txt_str_trim(edit_name);
			if (!edit->has_area || trimmed_name.len == 0)
			{
				break;
			}
			const df_rectd face = df_faces_to_stored(edit->area, edits->orientation);
			face_xmp_region* r = face_region_at(&list_items, &added, face, false, dd_string_make(NULL, 0), space,
			                                    edits->orientation);
			if (r != NULL)
			{
				const bool had_prev = r->has_name;
				const dd_string previous = r->name;
				r->has_name = true;
				r->name = arena_copy_str(&scratch, trimmed_name);
				r->renamed = true;

				if (had_prev && !face_same_name(true, previous, edit_name))
				{
					face_ms_region* m = face_microsoft_at(&microsoft_items, face, previous);
					if (m != NULL)
					{
						m->has_name = true;
						m->name = r->name;
						m->renamed = true;
					}
					if (!face_names_anywhere(&list_items, &added, previous))
					{
						people_in_image_remove(meta, previous, &scratch);
					}
				}
			}
			else
			{
				face_xmp_region named;
				memset(&named, 0, sizeof named);
				named.face = true;
				named.has_name = true;
				named.name = arena_copy_str(&scratch, trimmed_name);
				named.has_area = true;
				named.area = face;
				face_xmp_region* slot = (face_xmp_region*)df_array_push(&added);
				if (slot != NULL)
				{
					*slot = named;
				}
				areas_written = true;
			}
			break;
		}
		case DF_FACE_EDIT_REMOVE:
		{
			const dd_string edit_name = df_cs(edit->name);
			if (edit->has_area)
			{
				const df_rectd face = df_faces_to_stored(edit->area, edits->orientation);
				face_xmp_region* r = face_region_at(&list_items, &added, face, true, edit_name, space,
				                                    edits->orientation);
				if (r != NULL)
				{
					r->removed = true;
				}
				face_ms_region* m = face_microsoft_at(&microsoft_items, face, edit_name);
				if (m != NULL)
				{
					m->removed = true;
				}
			}
			else
			{
				for (size_t i = 0; i < list_items.count; ++i)
				{
					face_xmp_region* r = (face_xmp_region*)df_array_at(&list_items, i);
					if (r->face && face_same_name(r->has_name, r->name, edit_name))
					{
						r->removed = true;
					}
				}
				for (size_t i = added.count; i > 0; --i)
				{
					const face_xmp_region* r = (const face_xmp_region*)df_array_at(&added, i - 1);
					if (face_same_name(r->has_name, r->name, edit_name))
					{
						df_array_remove(&added, i - 1);
					}
				}
				for (size_t i = 0; i < microsoft_items.count; ++i)
				{
					face_ms_region* m = (face_ms_region*)df_array_at(&microsoft_items, i);
					if (face_same_name(m->has_name, m->name, edit_name))
					{
						m->removed = true;
					}
				}
			}

			if (!face_names_anywhere(&list_items, &added, edit_name))
			{
				people_in_image_remove(meta, edit_name, &scratch);
			}
			break;
		}
		case DF_FACE_EDIT_RENAME:
		{
			const dd_string edit_name = df_cs(edit->name);
			const dd_string to_trimmed = txt_str_trim(df_cs(edit->to));
			if (to_trimmed.len == 0)
			{
				break;
			}
			const dd_string to = arena_copy_str(&scratch, to_trimmed);

			for (size_t i = 0; i < list_items.count; ++i)
			{
				face_xmp_region* r = (face_xmp_region*)df_array_at(&list_items, i);
				if (r->face && face_same_name(r->has_name, r->name, edit_name))
				{
					r->has_name = true;
					r->name = to;
					r->renamed = true;
				}
			}
			for (size_t i = 0; i < added.count; ++i)
			{
				face_xmp_region* r = (face_xmp_region*)df_array_at(&added, i);
				if (face_same_name(r->has_name, r->name, edit_name))
				{
					r->has_name = true;
					r->name = to;
				}
			}
			for (size_t i = 0; i < microsoft_items.count; ++i)
			{
				face_ms_region* m = (face_ms_region*)df_array_at(&microsoft_items, i);
				if (face_same_name(m->has_name, m->name, edit_name))
				{
					m->has_name = true;
					m->name = to;
					m->renamed = true;
				}
			}

			people_in_image_rename(meta, edit_name, to, &scratch);
			break;
		}
		}
	}

	for (size_t i = added.count; i > 0; --i)
	{
		const face_xmp_region* r = (const face_xmp_region*)df_array_at(&added, i - 1);
		if (r->removed)
		{
			df_array_remove(&added, i - 1);
		}
	}
	if (added.count != 0)
	{
		areas_written = true;
	}
	const bool turn_areas = areas_written && space == DF_FACES_SPACE_UPRIGHT;

	for (size_t i = 0; i < list_items.count; ++i)
	{
		const face_xmp_region* r = (const face_xmp_region*)df_array_at(&list_items, i);
		if (r->removed)
		{
			continue;
		}
		if (r->renamed && r->has_name)
		{
			char p_buf[320];
			(void)snprintf(p_buf, sizeof p_buf, "%.*s/%.*sName", (int)r->path.len, (const char*)r->path.p, (int)rs.len,
			               (const char*)rs.p);
			(void)lf_xmp_set_property(meta, FACE_NS_REGIONS, df_cs(p_buf), r->name, 0);
		}
		if (r->has_area && areas_written && (turn_areas || r->pixels))
		{
			face_write_area(meta, rs, st, r->path, stored_area_of(r, space, edits->orientation));
		}
	}

	for (size_t i = 0; i < microsoft_items.count; ++i)
	{
		const face_ms_region* m = (const face_ms_region*)df_array_at(&microsoft_items, i);
		if (!m->removed && m->renamed && m->has_name)
		{
			char p_buf[320];
			(void)snprintf(p_buf, sizeof p_buf, "%.*s/%.*sPersonDisplayName", (int)m->path.len, (const char*)m->path.p,
			               (int)mp_region.len, (const char*)mp_region.p);
			(void)lf_xmp_set_property(meta, FACE_NS_MICROSOFT, df_cs(p_buf), m->name, 0);
		}
	}

	for (size_t i = list_items.count; i > 0; --i)
	{
		const face_xmp_region* r = (const face_xmp_region*)df_array_at(&list_items, i - 1);
		if (r->removed)
		{
			(void)lf_xmp_delete_property(meta, FACE_NS_REGIONS, r->path);
		}
	}

	for (size_t i = microsoft_items.count; i > 0; --i)
	{
		const face_ms_region* m = (const face_ms_region*)df_array_at(&microsoft_items, i - 1);
		if (m->removed)
		{
			(void)lf_xmp_delete_property(meta, FACE_NS_MICROSOFT, m->path);
		}
	}

	if (added.count != 0)
	{
		if (!lf_xmp_exists(meta, FACE_NS_REGIONS, df_cs("Regions")))
		{
			(void)lf_xmp_set_composite(meta, FACE_NS_REGIONS, df_cs("Regions"), LF_XMP_VALUE_IS_STRUCT);
		}
		if (!lf_xmp_exists(meta, FACE_NS_REGIONS, list))
		{
			(void)lf_xmp_set_composite(meta, FACE_NS_REGIONS, list, LF_XMP_VALUE_IS_ARRAY);
		}

		for (size_t i = 0; i < added.count; ++i)
		{
			const face_xmp_region* r = (const face_xmp_region*)df_array_at(&added, i);
			const int32_t listed = lf_xmp_count_array_items(meta, FACE_NS_REGIONS, list);
			char item_buf[256];
			char field_buf[320];
			(void)snprintf(item_buf, sizeof item_buf, "%s[%d]", list_buf, listed + 1);
			(void)lf_xmp_set_composite(meta, FACE_NS_REGIONS, df_cs(item_buf), LF_XMP_VALUE_IS_STRUCT);

			(void)snprintf(field_buf, sizeof field_buf, "%s/%.*sType", item_buf, (int)rs.len, (const char*)rs.p);
			(void)lf_xmp_set_property(meta, FACE_NS_REGIONS, df_cs(field_buf), df_cs("Face"), 0);

			if (r->has_name)
			{
				(void)snprintf(field_buf, sizeof field_buf, "%s/%.*sName", item_buf, (int)rs.len, (const char*)rs.p);
				(void)lf_xmp_set_property(meta, FACE_NS_REGIONS, df_cs(field_buf), r->name, 0);
			}
			if (r->has_area)
			{
				(void)snprintf(field_buf, sizeof field_buf, "%s/%.*sArea", item_buf, (int)rs.len, (const char*)rs.p);
				(void)lf_xmp_set_composite(meta, FACE_NS_REGIONS, df_cs(field_buf), LF_XMP_VALUE_IS_STRUCT);
				face_write_area(meta, rs, st, df_cs(item_buf), r->area);
			}
		}
	}

	if (areas_written && edits->stored.width > 0 && edits->stored.height > 0 &&
	    lf_xmp_exists(meta, FACE_NS_REGIONS, df_cs("Regions")))
	{
		char dims_buf[128];
		char field_buf[160];
		char num_buf[32];
		(void)snprintf(dims_buf, sizeof dims_buf, "Regions/%.*sAppliedToDimensions", (int)rs.len, (const char*)rs.p);
		if (!lf_xmp_exists(meta, FACE_NS_REGIONS, df_cs(dims_buf)))
		{
			(void)lf_xmp_set_composite(meta, FACE_NS_REGIONS, df_cs(dims_buf), LF_XMP_VALUE_IS_STRUCT);
		}
		(void)snprintf(field_buf, sizeof field_buf, "%sw", applied_buf);
		(void)snprintf(num_buf, sizeof num_buf, "%d", edits->stored.width);
		(void)lf_xmp_set_property(meta, FACE_NS_REGIONS, df_cs(field_buf), df_cs(num_buf), 0);

		(void)snprintf(field_buf, sizeof field_buf, "%sh", applied_buf);
		(void)snprintf(num_buf, sizeof num_buf, "%d", edits->stored.height);
		(void)lf_xmp_set_property(meta, FACE_NS_REGIONS, df_cs(field_buf), df_cs(num_buf), 0);

		(void)snprintf(field_buf, sizeof field_buf, "%sunit", applied_buf);
		(void)lf_xmp_set_property(meta, FACE_NS_REGIONS, df_cs(field_buf), df_cs("pixel"), 0);
	}

	df_array_free(&added);
	df_array_free(&microsoft_items);
	df_array_free(&list_items);
	dd_arena_free(&scratch);
	return DD_OK;
}

/* ---- df_metadata_edits_apply --------------------------------------------------------------------------------- */

dd_status df_metadata_edits_apply(const df_metadata_edits* edits, lf_xmp_meta* meta, dd_error* error)
{
	LD_CHECK(edits != NULL && meta != NULL);

	if (edits->has_faces && edits->faces.edits.count != 0)
	{
		const dd_status st = apply_face_names(meta, &edits->faces, error);
		if (st != DD_OK)
		{
			return st;
		}
	}

	if (edits->has_location_coordinate)
	{
		char lat_buf[64];
		char lon_buf[64];
		const dd_string lat = df_gps_decimal_to_dms_str(edits->location_coordinate.latitude, true,
		                                                dd_slice_of((uint8_t*)lat_buf, sizeof lat_buf));
		const dd_string lon = df_gps_decimal_to_dms_str(edits->location_coordinate.longitude, false,
		                                                dd_slice_of((uint8_t*)lon_buf, sizeof lon_buf));
		(void)lf_xmp_set_property(meta, LF_XMP_NS_EXIF, df_cs("GPSLatitude"), lat, 0);
		(void)lf_xmp_set_property(meta, LF_XMP_NS_EXIF, df_cs("GPSLongitude"), lon, 0);
	}
	else if (edits->remove_location_coordinate)
	{
		(void)lf_xmp_delete_property(meta, LF_XMP_NS_EXIF, df_cs("GPSLatitude"));
		(void)lf_xmp_delete_property(meta, LF_XMP_NS_EXIF, df_cs("GPSLongitude"));
	}

	if (edits->has_location_place)
	{
		if (edits->location_place[0] != '\0')
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("City"), df_cs(edits->location_place), 0);
		}
		else
		{
			(void)lf_xmp_delete_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("City"));
		}
	}

	if (edits->has_location_state)
	{
		if (edits->location_state[0] != '\0')
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("State"), df_cs(edits->location_state), 0);
		}
		else
		{
			(void)lf_xmp_delete_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("State"));
		}
	}

	if (edits->has_location_country)
	{
		if (edits->location_country[0] != '\0')
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("Country"), df_cs(edits->location_country), 0);
		}
		else
		{
			(void)lf_xmp_delete_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("Country"));
		}
	}

	if (edits->has_copyright_credit)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("Credit"), df_cs(edits->copyright_credit), 0);
	}
	if (edits->has_copyright_url)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP_RIGHTS, df_cs("WebStatement"), df_cs(edits->copyright_url), 0);
	}
	if (edits->has_copyright_source)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("Source"), df_cs(edits->copyright_source), 0);
	}
	if (edits->has_copyright_notice)
	{
		(void)lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, df_cs("rights"), dd_string_make(NULL, 0),
		                                df_cs("x-default"), df_cs(edits->copyright_notice));
	}

	if (edits->has_copyright_creator)
	{
		const dd_string creator = df_cs(edits->copyright_creator);
		(void)lf_xmp_delete_property(meta, LF_XMP_NS_DC, df_cs("creator"));
		if (creator.len == 0)
		{
			(void)lf_xmp_set_composite(meta, LF_XMP_NS_DC, df_cs("creator"), LF_XMP_ARRAY_IS_ORDERED);
		}
		else
		{
			const size_t n = txt_str_split_count(creator, true, txt_str_is_artist_separator);
			if (n != 0)
			{
				dd_arena split_arena;
				dd_arena_init_growable(&split_arena, df_alloc(), 0);
				dd_string* parts = (dd_string*)dd_arena_alloc(&split_arena, n * sizeof(dd_string), _Alignof(dd_string));
				if (parts != NULL)
				{
					size_t got = 0;
					if (txt_str_split(creator, true, txt_str_is_artist_separator, dd_slice_string_make(parts, n),
					                  &got) == DD_OK)
					{
						for (size_t i = 0; i < got; ++i)
						{
							const dd_string name = txt_str_trim(parts[i]);
							if (name.len != 0)
							{
								(void)lf_xmp_append_array_item(meta, LF_XMP_NS_DC, df_cs("creator"),
								                               LF_XMP_ARRAY_IS_ORDERED, name, 0);
							}
						}
					}
				}
				dd_arena_free(&split_arena);
			}
		}
	}

	if (edits->has_title)
	{
		(void)lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, df_cs("title"), dd_string_make(NULL, 0), df_cs("x-default"),
		                                df_cs(edits->title));
	}
	if (edits->has_description)
	{
		(void)lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, df_cs("description"), dd_string_make(NULL, 0),
		                                df_cs("x-default"), df_cs(edits->description));
	}
	if (edits->has_comment)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("logComment"), df_cs(edits->comment), 0);
	}
	if (edits->has_synopsis)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("synopsis"), df_cs(edits->synopsis), 0);
	}

	if (edits->has_rating)
	{
		const int32_t r = df_clamp_i32(edits->rating, -1, 5);
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, df_cs("Rating"), r, 0);
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_MICROSOFT_PHOTO, df_cs("Rating"), lf_percent_from_stars(r), 0);
	}

	if (edits->has_label)
	{
		if (edits->label[0] != '\0')
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, df_cs("Label"), df_cs(edits->label), 0);
		}
		else
		{
			(void)lf_xmp_delete_property(meta, LF_XMP_NS_XMP, df_cs("Label"));
		}
	}

	if (edits->has_album)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("album"), df_cs(edits->album), 0);
	}
	if (edits->has_album_artist)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("albumArtist"), df_cs(edits->album_artist), 0);
	}
	if (edits->has_genre)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("genre"), df_cs(edits->genre), 0);
	}
	if (edits->has_show)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("show"), df_cs(edits->show), 0);
	}

	if (edits->has_year && !edits->has_date_created)
	{
		char yr_buf[32];
		dd_string yr = {NULL, 0};
		if (txt_number_int_text(edits->year, dd_slice_of((uint8_t*)yr_buf, sizeof yr_buf), &yr) == DD_OK)
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, df_cs("CreateDate"), yr, 0);
		}
	}

	if (edits->has_date_created)
	{
		char date_buf[TXT_DATE_XMP_MAX];
		size_t date_len = 0;
		const txt_date td = {(uint64_t)edits->date_created};
		if (txt_date_to_xmp(td, dd_slice_of((uint8_t*)date_buf, sizeof date_buf), &date_len) == DD_OK)
		{
			const dd_string text = dd_string_make((const uint8_t*)date_buf, date_len);
			(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, df_cs("CreateDate"), text, 0);
			(void)lf_xmp_set_property(meta, LF_XMP_NS_EXIF, df_cs("DateTimeDigitized"), text, 0);
		}
	}

	if (edits->has_date_original)
	{
		char date_buf[TXT_DATE_XMP_MAX];
		size_t date_len = 0;
		const txt_date td = {(uint64_t)edits->date_original};
		if (txt_date_to_xmp(td, dd_slice_of((uint8_t*)date_buf, sizeof date_buf), &date_len) == DD_OK)
		{
			const dd_string text = dd_string_make((const uint8_t*)date_buf, date_len);
			(void)lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, df_cs("DateCreated"), text, 0);
			(void)lf_xmp_set_property(meta, LF_XMP_NS_EXIF, df_cs("DateTimeOriginal"), text, 0);
		}
	}

	if (edits->has_episode)
	{
		char buf[32];
		const dd_string s = df_xy16_str(edits->episode, dd_slice_of((uint8_t*)buf, sizeof buf));
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("episode"), s, 0);
	}
	if (edits->has_season)
	{
		char buf[32];
		dd_string s = {NULL, 0};
		if (txt_number_int_text(edits->season, dd_slice_of((uint8_t*)buf, sizeof buf), &s) == DD_OK)
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("season"), s, 0);
		}
	}
	if (edits->has_track_num)
	{
		char buf[32];
		const dd_string s = df_xy16_str(edits->track_num, dd_slice_of((uint8_t*)buf, sizeof buf));
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("trackNumber"), s, 0);
	}
	if (edits->has_disk_num)
	{
		char buf[32];
		const dd_string s = df_xy16_str(edits->disk_num, dd_slice_of((uint8_t*)buf, sizeof buf));
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("discNumber"), s, 0);
	}
	if (edits->has_artist)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DM, df_cs("artist"), df_cs(edits->artist), 0);
	}
	if (edits->has_orientation)
	{
		char buf[16];
		dd_string s = {NULL, 0};
		if (txt_number_int_text((int32_t)edits->orientation, dd_slice_of((uint8_t*)buf, sizeof buf), &s) == DD_OK)
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_TIFF, df_cs("Orientation"), s, LF_XMP_DELETE_EXISTING);
		}
	}

	if (!df_tag_set_is_empty(&edits->remove_tags) || !df_tag_set_is_empty(&edits->add_tags))
	{
		df_tag_set tags;
		df_tag_set_init(&tags);
		const int32_t count = lf_xmp_count_array_items(meta, LF_XMP_NS_DC, df_cs("subject"));
		for (int32_t i = 0; i < count; ++i)
		{
			dd_string str = {NULL, 0};
			if (lf_xmp_get_array_item(meta, LF_XMP_NS_DC, df_cs("subject"), i + 1, &str, NULL))
			{
				(void)df_tag_set_add_one(&tags, df_intern(str));
			}
		}

		(void)df_tag_set_remove(&tags, &edits->remove_tags);
		(void)df_tag_set_add(&tags, &edits->add_tags);
		(void)df_tag_set_make_unique(&tags);

		(void)lf_xmp_delete_property(meta, LF_XMP_NS_DC, df_cs("subject"));
		if (df_tag_set_is_empty(&tags))
		{
			(void)lf_xmp_set_composite(meta, LF_XMP_NS_DC, df_cs("subject"), LF_XMP_VALUE_IS_ARRAY);
		}
		else
		{
			for (size_t i = 0; i < df_tag_set_size(&tags); ++i)
			{
				(void)lf_xmp_append_array_item(meta, LF_XMP_NS_DC, df_cs("subject"), LF_XMP_VALUE_IS_ARRAY,
				                               df_tag_set_at(&tags, i), 0);
			}
		}

		if (df_tag_set_is_empty(&tags))
		{
			(void)lf_xmp_set_property(meta, LF_XMP_NS_EXIF, df_cs("XPKeywords"), dd_string_make(NULL, 0), 0);
		}
		else
		{
			char kw_buf[DF_MESSAGE_CAP];
			const dd_string kw = df_tag_set_to_string(&tags, df_cs(";"), false,
			                                          dd_slice_of((uint8_t*)kw_buf, sizeof kw_buf));
			(void)lf_xmp_set_property(meta, LF_XMP_NS_EXIF, df_cs("XPKeywords"), kw, 0);
		}

		df_tag_set_free(&tags);
	}

	if (edits->remove_rating)
	{
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, df_cs("Rating"), 0, 0);
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_MICROSOFT_PHOTO, df_cs("Rating"), 0, 0);
	}

	return DD_OK;
}

/* ---- Sidecars & packets -------------------------------------------------------------------------------------- */

static dd_string packet_text(dd_view_u8 xmp)
{
	static const char xmp_sig[] = "http://ns.adobe.com/xap/1.0/\0";
	const size_t sig_len = sizeof xmp_sig - 1;
	if (xmp.len > sig_len && memcmp(xmp.p, xmp_sig, sig_len) == 0)
	{
		return dd_string_make(xmp.p + sig_len, xmp.len - sig_len);
	}
	return dd_string_make(xmp.p, xmp.len);
}

static dd_string packet_view(const lf_packet_result* packet)
{
	const dd_view_u8 bytes = dd_block_bytes(&packet->block, packet->packet);
	return dd_string_make(bytes.p, bytes.len);
}

dd_status df_metadata_xmp_parse(df_item_metadata* pd, dd_string path, dd_error* error)
{
	LD_CHECK(pd != NULL);

	df_array blob;
	df_array_init(&blob, sizeof(uint8_t));
	dd_status st = blob_from_file(path, &blob);
	if (st != DD_OK && st != DD_NOT_FOUND)
	{
		df_array_free(&blob);
		return st;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_properties_result* result = NULL;
	st = lf_properties_from_xmp_bytes(df_array_bytes(&blob), &scratch, &pack, &result, error);
	dd_arena_free(&scratch);
	df_array_free(&blob);
	if (st != DD_OK)
	{
		return st;
	}

	df_apply_properties(pd, &result->block, &result->values);
	if (pack.allocated)
	{
		dd_block_free(&result->block, pack.alloc);
	}
	return DD_OK;
}

dd_string df_probe_xmp_path(dd_string src_path, dd_string xmp_name, dd_slice_u8 out)
{
	if (xmp_name.len != 0)
	{
		return df_path_combine(sys_path_folder(src_path), xmp_name, out);
	}
	return path_with_extension(src_path, df_cs(".xmp"), out);
}

bool df_metadata_xmp_sidecar_holds_metadata(dd_string path, dd_string xmp_name)
{
	const df_file_type_ref ft = df_files_file_type_from_name(path);
	if (!df_file_type_has_trait(ft, DF_FILE_TRAIT_EMBEDDED_XMP))
	{
		return true;
	}
	if (!df_file_type_has_trait(ft, DF_FILE_TRAIT_RAW))
	{
		return false;
	}
	char xmp_buf[DF_PATH_CAP];
	const dd_string xmp_path = df_probe_xmp_path(path, xmp_name, dd_slice_of((uint8_t*)xmp_buf, sizeof xmp_buf));
	sys_file_info info;
	return sys_path_info(xmp_path, &info, NULL) != DD_NOT_FOUND;
}

static lf_file_format libfiles_update_format_from_reader(const dd_file_reader* reader)
{
	return lf_file_type_info_of(lf_identify_file(reader))->update_format;
}

static lf_file_format libfiles_update_format_path(dd_string path)
{
	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return LF_FILE_FORMAT_UNKNOWN;
	}
	const dd_file_reader reader = sys_file_reader(&f);
	const lf_file_format fmt = libfiles_update_format_from_reader(&reader);
	sys_file_close(&f);
	return fmt;
}

static lf_file_format named_format(dd_string path)
{
	return lf_file_type_info_of(lf_file_type_from_extension(sys_path_extension(path)))->update_format;
}

bool df_metadata_xmp_can_store_packet(dd_string path)
{
	return lf_can_update(libfiles_update_format_path(path));
}

static dd_status read_file_packet(dd_string path, dd_pack* pack, const lf_packet_result** out, bool* has_packet,
                                  dd_error* error)
{
	*out = NULL;
	*has_packet = false;

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return DD_OK;
	}

	const dd_file_reader reader = sys_file_reader(&f);
	if (reader.size(reader.ctx) < 16 || !lf_can_update(libfiles_update_format_from_reader(&reader)))
	{
		sys_file_close(&f);
		return DD_OK;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	const dd_status st = lf_read_packet(&reader, NULL, df_alloc(), &scratch, pack, out, error);
	dd_arena_free(&scratch);
	sys_file_close(&f);
	if (st == DD_OK && *out != NULL)
	{
		*has_packet = true;
	}
	return st;
}

static void read_panorama_geometry(lf_xmp_meta* xmp, df_panorama_geometry* g)
{
	int32_t value = 0;
	if (lf_xmp_get_property_int(xmp, LF_XMP_NS_GPANO, df_cs("FullPanoWidthPixels"), &value, NULL))
	{
		g->full_width = value;
	}
	if (lf_xmp_get_property_int(xmp, LF_XMP_NS_GPANO, df_cs("FullPanoHeightPixels"), &value, NULL))
	{
		g->full_height = value;
	}
	if (lf_xmp_get_property_int(xmp, LF_XMP_NS_GPANO, df_cs("CroppedAreaLeftPixels"), &value, NULL))
	{
		g->cropped_left = value;
	}
	if (lf_xmp_get_property_int(xmp, LF_XMP_NS_GPANO, df_cs("CroppedAreaTopPixels"), &value, NULL))
	{
		g->cropped_top = value;
	}
	if (lf_xmp_get_property_int(xmp, LF_XMP_NS_GPANO, df_cs("CroppedAreaImageWidthPixels"), &value, NULL))
	{
		g->cropped_width = value;
	}
	if (lf_xmp_get_property_int(xmp, LF_XMP_NS_GPANO, df_cs("CroppedAreaImageHeightPixels"), &value, NULL))
	{
		g->cropped_height = value;
	}
}

df_panorama_geometry df_metadata_xmp_panorama(dd_string path)
{
	df_panorama_geometry result;
	memset(&result, 0, sizeof result);

	const df_file_type_ref ft = df_files_file_type_from_name(path);
	dd_error error;
	memset(&error, 0, sizeof error);

	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_EMBEDDED_XMP))
	{
		lf_xmp_meta* xmp = NULL;
		if (lf_xmp_meta_create(df_alloc(), &xmp) == DD_OK)
		{
			dd_pack pack;
			memset(&pack, 0, sizeof pack);
			pack.alloc = df_alloc();
			const lf_packet_result* packet = NULL;
			bool has_packet = false;

			if (read_file_packet(path, &pack, &packet, &has_packet, &error) != DD_OK)
			{
				record_xmp_error(df_cs("df_metadata_xmp_panorama"), df_cs(error.text));
			}
			else if (has_packet)
			{
				const dd_string pv = packet_view(packet);
				if (pv.len != 0 && parse_packet(xmp, pv, &error) != DD_OK)
				{
					record_xmp_error(df_cs("df_metadata_xmp_panorama"), df_cs(error.text));
				}
			}
			else
			{
				df_file_scan_result scanned = df_files_scan_file(NULL, path, false, ft, df_string_empty(),
				                                                 (ld_size){0, 0}, LF_SCAN_INTENT_INDEX, false);
				if (!scanned.success)
				{
					record_xmp_error(df_cs("df_metadata_xmp_panorama"),
					                 df_cs("the panorama metadata could not be read"));
				}
				const dd_view_u8 xb = df_file_scan_result_xmp_bytes(&scanned);
				if (xb.len != 0 && parse_packet(xmp, packet_text(xb), &error) != DD_OK)
				{
					record_xmp_error(df_cs("df_metadata_xmp_panorama"), df_cs(error.text));
				}
				df_file_scan_result_free(&scanned);
			}

			if (pack.allocated && packet != NULL)
			{
				dd_block_free(&packet->block, pack.alloc);
			}

			read_panorama_geometry(xmp, &result);
			lf_xmp_meta_destroy(xmp, df_alloc());
			if (df_panorama_geometry_is_valid(&result))
			{
				return result;
			}
		}
	}

	memset(&result, 0, sizeof result);

	char sidecar_buf[DF_PATH_CAP];
	const dd_string sidecar_path = df_probe_xmp_path(path, dd_string_make(NULL, 0),
	                                                 dd_slice_of((uint8_t*)sidecar_buf, sizeof sidecar_buf));
	df_array sidecar;
	df_array_init(&sidecar, sizeof(uint8_t));
	if (blob_from_file(sidecar_path, &sidecar) == DD_OK && sidecar.count != 0)
	{
		lf_xmp_meta* xmp = NULL;
		if (lf_xmp_meta_create(df_alloc(), &xmp) == DD_OK)
		{
			if (parse_packet(xmp, dd_string_make(sidecar.p, sidecar.count), &error) != DD_OK)
			{
				record_xmp_error(df_cs("df_metadata_xmp_panorama"), df_cs(error.text));
			}
			else
			{
				read_panorama_geometry(xmp, &result);
			}
			lf_xmp_meta_destroy(xmp, df_alloc());
		}
	}
	df_array_free(&sidecar);

	return result;
}

static dd_status seed_from_shown(const df_item_metadata* shown, lf_xmp_meta* xmp, dd_error* error)
{
	const df_item_details* details = df_item_details_of(shown);
	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* seed = dd_alloc(alloc, sizeof *seed);
	if (seed == NULL)
	{
		return set_error_msg(DD_NO_MEMORY, error, "could not allocate metadata seed");
	}
	df_metadata_edits_init(seed);

	if (!lf_xmp_get_property(xmp, LF_XMP_NS_DC, df_cs("title"), NULL, NULL) && df_interned_text(shown->title).len != 0)
	{
		seed->has_title = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->title, sizeof seed->title), df_interned_text(shown->title));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_DC, df_cs("description"), NULL, NULL) &&
	    df_interned_text(shown->description).len != 0)
	{
		seed->has_description = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->description, sizeof seed->description),
		                   df_interned_text(shown->description));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_DC, df_cs("rights"), NULL, NULL) &&
	    df_interned_text(details->copyright_notice).len != 0)
	{
		seed->has_copyright_notice = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->copyright_notice, sizeof seed->copyright_notice),
		                   df_interned_text(details->copyright_notice));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_DC, df_cs("creator"), NULL, NULL) &&
	    df_interned_text(details->copyright_creator).len != 0)
	{
		seed->has_copyright_creator = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->copyright_creator, sizeof seed->copyright_creator),
		                   df_interned_text(details->copyright_creator));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_PHOTOSHOP, df_cs("Credit"), NULL, NULL) &&
	    df_interned_text(details->copyright_credit).len != 0)
	{
		seed->has_copyright_credit = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->copyright_credit, sizeof seed->copyright_credit),
		                   df_interned_text(details->copyright_credit));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_PHOTOSHOP, df_cs("Source"), NULL, NULL) &&
	    df_interned_text(details->copyright_source).len != 0)
	{
		seed->has_copyright_source = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->copyright_source, sizeof seed->copyright_source),
		                   df_interned_text(details->copyright_source));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_PHOTOSHOP, df_cs("City"), NULL, NULL) &&
	    df_interned_text(shown->location_place).len != 0)
	{
		seed->has_location_place = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->location_place, sizeof seed->location_place),
		                   df_interned_text(shown->location_place));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_PHOTOSHOP, df_cs("State"), NULL, NULL) &&
	    df_interned_text(shown->location_state).len != 0)
	{
		seed->has_location_state = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->location_state, sizeof seed->location_state),
		                   df_interned_text(shown->location_state));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_PHOTOSHOP, df_cs("Country"), NULL, NULL) &&
	    df_interned_text(shown->location_country).len != 0)
	{
		seed->has_location_country = true;
		(void)df_text_copy(dd_slice_of((uint8_t*)seed->location_country, sizeof seed->location_country),
		                   df_interned_text(shown->location_country));
	}
	if (!lf_xmp_get_property(xmp, LF_XMP_NS_DC, df_cs("subject"), NULL, NULL) && df_interned_text(shown->tags).len != 0)
	{
		(void)df_tag_set_parse(&seed->add_tags, df_interned_text(shown->tags));
	}

	(void)df_metadata_edits_apply(seed, xmp, NULL);
	df_metadata_edits_free(seed);
	dd_free(alloc, seed, sizeof *seed);
	return DD_OK;
}

/* ---- Legacy edits -------------------------------------------------------------------------------------------- */

typedef struct legacy_text
{
	char track[32];
	char disc[32];
	char date_original[TXT_DATE_XMP_MAX];
	char date_digitized[TXT_DATE_XMP_MAX];
	char gps_latitude[64];
	char gps_longitude[64];
	dd_arena arena;
	df_array creator_views; /* dd_string */
	df_array keyword_views; /* dd_string */
} legacy_text;

static void legacy_text_init(legacy_text* held)
{
	memset(held, 0, sizeof *held);
	dd_arena_init_growable(&held->arena, df_alloc(), 0);
	df_array_init(&held->creator_views, sizeof(dd_string));
	df_array_init(&held->keyword_views, sizeof(dd_string));
}

static void legacy_text_free(legacy_text* held)
{
	df_array_free(&held->keyword_views);
	df_array_free(&held->creator_views);
	dd_arena_free(&held->arena);
}

static dd_view_string array_items_in_arena(lf_xmp_meta* xmp, dd_string ns, dd_string name, dd_arena* arena,
                                           df_array* views)
{
	df_array_clear(views);
	const int32_t count = lf_xmp_count_array_items(xmp, ns, name);
	for (int32_t i = 1; i <= count; ++i)
	{
		dd_string val = {NULL, 0};
		if (lf_xmp_get_array_item(xmp, ns, name, i, &val, NULL))
		{
			dd_string* slot = (dd_string*)df_array_push(views);
			if (slot != NULL)
			{
				*slot = arena_copy_str(arena, val);
			}
		}
	}
	const dd_view_string res = {(const dd_string*)views->p, views->count};
	return res;
}

static lf_legacy_edits legacy_edits_of(const df_metadata_edits* edits, lf_xmp_meta* xmp, legacy_text* held)
{
	lf_legacy_edits legacy;
	memset(&legacy, 0, sizeof legacy);

	legacy.has_title = edits->has_title;
	legacy.title = df_cs(edits->title);
	legacy.has_description = edits->has_description;
	legacy.description = df_cs(edits->description);
	legacy.has_copyright = edits->has_copyright_notice;
	legacy.copyright = df_cs(edits->copyright_notice);
	legacy.has_city = edits->has_location_place;
	legacy.city = df_cs(edits->location_place);
	legacy.has_state = edits->has_location_state;
	legacy.state = df_cs(edits->location_state);
	legacy.has_country = edits->has_location_country;
	legacy.country = df_cs(edits->location_country);
	legacy.has_credit = edits->has_copyright_credit;
	legacy.credit = df_cs(edits->copyright_credit);
	legacy.has_source = edits->has_copyright_source;
	legacy.source = df_cs(edits->copyright_source);

	if (edits->has_copyright_creator)
	{
		legacy.has_creators = true;
		legacy.creators = array_items_in_arena(xmp, LF_XMP_NS_DC, df_cs("creator"), &held->arena, &held->creator_views);
	}

	if (!df_tag_set_is_empty(&edits->add_tags) || !df_tag_set_is_empty(&edits->remove_tags))
	{
		legacy.has_keywords = true;
		legacy.keywords = array_items_in_arena(xmp, LF_XMP_NS_DC, df_cs("subject"), &held->arena, &held->keyword_views);
	}

	if (edits->has_rating)
	{
		const int32_t r = df_clamp_i32(edits->rating, -1, 5);
		legacy.has_rating = true;
		legacy.rating = r;
		legacy.has_rating_percent = true;
		legacy.rating_percent = lf_percent_from_stars(r);
	}

	if (edits->remove_rating)
	{
		legacy.has_rating = true;
		legacy.rating = 0;
		legacy.has_rating_percent = true;
		legacy.rating_percent = 0;
	}

	if (edits->has_date_original)
	{
		size_t len = 0;
		const txt_date td = {(uint64_t)edits->date_original};
		if (txt_date_to_xmp(td, dd_slice_of((uint8_t*)held->date_original, sizeof held->date_original), &len) == DD_OK)
		{
			legacy.has_date_original = true;
			legacy.date_original = dd_string_make((const uint8_t*)held->date_original, len);
		}
	}

	if (edits->has_date_created)
	{
		size_t len = 0;
		const txt_date td = {(uint64_t)edits->date_created};
		if (txt_date_to_xmp(td, dd_slice_of((uint8_t*)held->date_digitized, sizeof held->date_digitized), &len) ==
		    DD_OK)
		{
			legacy.has_date_digitized = true;
			legacy.date_digitized = dd_string_make((const uint8_t*)held->date_digitized, len);
		}
	}

	if (edits->has_location_coordinate)
	{
		legacy.has_gps_latitude = true;
		legacy.gps_latitude = df_gps_decimal_to_dms_str(edits->location_coordinate.latitude, true,
		                                                dd_slice_of((uint8_t*)held->gps_latitude,
		                                                            sizeof held->gps_latitude));
		legacy.has_gps_longitude = true;
		legacy.gps_longitude = df_gps_decimal_to_dms_str(edits->location_coordinate.longitude, false,
		                                                 dd_slice_of((uint8_t*)held->gps_longitude,
		                                                             sizeof held->gps_longitude));
	}
	else if (edits->remove_location_coordinate)
	{
		legacy.has_gps_latitude = true;
		legacy.has_gps_longitude = true;
	}

	if (edits->has_orientation)
	{
		legacy.has_orientation = true;
		legacy.orientation = (int32_t)edits->orientation;
	}

	legacy.has_artist = edits->has_artist;
	legacy.artist = df_cs(edits->artist);
	legacy.has_album = edits->has_album;
	legacy.album = df_cs(edits->album);
	legacy.has_album_artist = edits->has_album_artist;
	legacy.album_artist = df_cs(edits->album_artist);
	legacy.has_genre = edits->has_genre;
	legacy.genre = df_cs(edits->genre);
	legacy.has_comment = edits->has_comment;
	legacy.comment = df_cs(edits->comment);
	legacy.has_copyright_url = edits->has_copyright_url;
	legacy.copyright_url = df_cs(edits->copyright_url);

	if (edits->has_track_num)
	{
		legacy.has_track = true;
		legacy.track = df_xy16_str(edits->track_num, dd_slice_of((uint8_t*)held->track, sizeof held->track));
	}
	if (edits->has_disk_num)
	{
		legacy.has_disc = true;
		legacy.disc = df_xy16_str(edits->disk_num, dd_slice_of((uint8_t*)held->disc, sizeof held->disc));
	}
	if (edits->has_year && !edits->has_date_created)
	{
		legacy.has_year = true;
		legacy.year = edits->year;
	}

	return legacy;
}

static dd_status write_with_libfiles(dd_string path, const lf_metadata_update* update, dd_error* error)
{
	if (update->xmp != NULL)
	{
		const dd_status wst = require_whole(update->xmp, error);
		if (wst != DD_OK)
		{
			return wst;
		}
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode read_mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(path, read_mode, &f, NULL) != DD_OK)
	{
		return set_error_msg(DD_IO, error, "the file could not be opened for reading");
	}
	const dd_file_reader source = sys_file_reader(&f);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_arena plan_arena;
	dd_arena_init_growable(&plan_arena, df_alloc(), 0);

	lf_write_plan plan;
	memset(&plan, 0, sizeof plan);
	dd_status st = lf_plan_update(&source, update, df_alloc(), &scratch, &plan_arena, &plan, error);
	if (st != DD_OK)
	{
		dd_arena_free(&plan_arena);
		dd_arena_free(&scratch);
		sys_file_close(&f);
		return st;
	}

	if (!lf_write_plan_ok(&plan))
	{
		if (error != NULL)
		{
			*error = plan.error;
		}
		const dd_status err_st = plan.error.status != DD_OK ? plan.error.status : DD_MALFORMED;
		dd_arena_free(&plan_arena);
		dd_arena_free(&scratch);
		sys_file_close(&f);
		return err_st;
	}

	if (lf_write_plan_patchable(&plan))
	{
		sys_file_close(&f);

		sys_file rw;
		memset(&rw, 0, sizeof rw);
		const sys_open_mode rw_mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, SYS_SHARE_READ, 0, false};
		if (sys_file_open(path, rw_mode, &rw, NULL) != DD_OK)
		{
			dd_arena_free(&plan_arena);
			dd_arena_free(&scratch);
			return set_error_msg(DD_IO, error, "the file could not be opened for writing");
		}
		const dd_file_reader rw_reader = sys_file_reader(&rw);
		const dd_file_writer rw_writer = sys_file_writer(&rw);
		st = lf_write_in_place(&rw_reader, &rw_writer, &plan, error);
		sys_file_close(&rw);
		dd_arena_free(&plan_arena);
		dd_arena_free(&scratch);
		return st;
	}

	char temp_buf[DF_PATH_CAP];
	dd_string temp = {NULL, 0};
	sys_file out;
	memset(&out, 0, sizeof out);
	if (sys_temp_file_beside(path, df_cs(".tmp"), dd_slice_of((uint8_t*)temp_buf, sizeof temp_buf), &temp, &out,
	                         NULL) != DD_OK)
	{
		dd_arena_free(&plan_arena);
		dd_arena_free(&scratch);
		sys_file_close(&f);
		return set_error_msg(DD_IO, error, "the updated file could not be created");
	}

	const dd_file_writer dest = sys_file_writer(&out);
	st = lf_write_updated(&source, &plan, df_alloc(), &scratch, &dest, error);
	sys_file_close(&out);
	sys_file_close(&f);
	dd_arena_free(&plan_arena);
	dd_arena_free(&scratch);

	if (st != DD_OK)
	{
		(void)sys_path_delete(temp, NULL);
		return st;
	}

	st = sys_path_replace(temp, path, error);
	if (st != DD_OK)
	{
		(void)sys_path_delete(temp, NULL);
		return st;
	}

	return DD_OK;
}

static dd_status read_embedded_source(dd_string src_path, df_file_type_ref src_ft, bool converting,
                                      const df_metadata_edits* edits, lf_xmp_meta* xmp, dd_error* error)
{
	df_file_scan_result scanned;
	df_file_scan_result_init(&scanned);
	bool has_scanned = false;

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const lf_packet_result* packet = NULL;
	bool has_packet = false;

	dd_status st = read_file_packet(src_path, &pack, &packet, &has_packet, error);
	if (st != DD_OK)
	{
		return st;
	}

	if (has_packet)
	{
		if (packet->readable == 0)
		{
			if (pack.allocated)
			{
				dd_block_free(&packet->block, pack.alloc);
			}
			return set_error_msg(DD_MALFORMED, error, "the existing metadata could not be read");
		}
		const dd_string pv = packet_view(packet);
		if (pv.len != 0)
		{
			st = parse_packet(xmp, pv, error);
		}
		if (pack.allocated)
		{
			dd_block_free(&packet->block, pack.alloc);
		}
		if (st != DD_OK)
		{
			return st;
		}
	}
	else
	{
		scanned = df_files_scan_file(NULL, src_path, false, src_ft, df_string_empty(), (ld_size){0, 0},
		                             LF_SCAN_INTENT_INDEX, false);
		has_scanned = true;
		if (!scanned.success)
		{
			df_file_scan_result_free(&scanned);
			return set_error_msg(DD_MALFORMED, error, "the existing metadata could not be read");
		}
		const dd_view_u8 xb = df_file_scan_result_xmp_bytes(&scanned);
		if (xb.len != 0)
		{
			st = parse_packet(xmp, packet_text(xb), error);
			if (st != DD_OK)
			{
				df_file_scan_result_free(&scanned);
				return st;
			}
		}
	}

	if (converting)
	{
		if (!has_scanned)
		{
			scanned = df_files_scan_file(NULL, src_path, false, src_ft, df_string_empty(), (ld_size){0, 0},
			                             LF_SCAN_INTENT_INDEX, false);
			has_scanned = true;
		}
		df_item_metadata shown = df_item_metadata_empty();
		df_file_scan_result_to_props(&scanned, &shown);
		st = seed_from_shown(&shown, xmp, error);
		if (st != DD_OK)
		{
			df_file_scan_result_free(&scanned);
			return st;
		}
	}

	if ((!df_tag_set_is_empty(&edits->add_tags) || !df_tag_set_is_empty(&edits->remove_tags)) &&
	    !lf_xmp_get_property(xmp, LF_XMP_NS_DC, df_cs("subject"), NULL, NULL))
	{
		if (!has_scanned)
		{
			scanned = df_files_scan_file(NULL, src_path, false, src_ft, df_string_empty(), (ld_size){0, 0},
			                             LF_SCAN_INTENT_INDEX, false);
			has_scanned = true;
		}
		df_item_metadata shown = df_item_metadata_empty();
		df_file_scan_result_to_props(&scanned, &shown);

		df_tag_set shown_tags;
		df_tag_set_init(&shown_tags);
		(void)df_tag_set_parse(&shown_tags, df_interned_text(shown.tags));
		for (size_t i = 0; i < df_tag_set_size(&shown_tags); ++i)
		{
			(void)lf_xmp_append_array_item(xmp, LF_XMP_NS_DC, df_cs("subject"), LF_XMP_VALUE_IS_ARRAY,
			                               df_tag_set_at(&shown_tags, i), 0);
		}
		df_tag_set_free(&shown_tags);
	}

	if (has_scanned)
	{
		df_file_scan_result_free(&scanned);
	}
	return DD_OK;
}

static dd_status read_edit_source(dd_string src_path, df_file_type_ref src_ft, bool converting,
                                  const df_metadata_edits* edits, dd_string src_xmp_name, bool in_sidecar,
                                  lf_xmp_meta* xmp, dd_error* error)
{
	dd_status st = DD_OK;

	if (!in_sidecar)
	{
		st = read_embedded_source(src_path, src_ft, converting, edits, xmp, error);
		if (st != DD_OK)
		{
			return st;
		}
	}
	else
	{
		char xmp_buf[DF_PATH_CAP];
		const dd_string path_xmp = df_probe_xmp_path(src_path, src_xmp_name,
		                                             dd_slice_of((uint8_t*)xmp_buf, sizeof xmp_buf));
		sys_file_info info;
		memset(&info, 0, sizeof info);
		const dd_status info_st = sys_path_info(path_xmp, &info, NULL);

		if (info_st != DD_NOT_FOUND)
		{
			df_array blob;
			df_array_init(&blob, sizeof(uint8_t));
			(void)blob_from_file(path_xmp, &blob);

			if (blob.count == 0 && !(info_st == DD_OK && info.size == 0))
			{
				df_array_free(&blob);
				return set_error_msg(DD_IO, error, "the existing metadata could not be read");
			}

			if (blob.count != 0)
			{
				st = parse_packet(xmp, dd_string_make(blob.p, blob.count), error);
			}
			df_array_free(&blob);
			if (st != DD_OK)
			{
				return st;
			}
		}
		else if (df_file_type_has_trait(src_ft, DF_FILE_TRAIT_RAW))
		{
			const df_metadata_state* ms = metadata_state();
			if (ms->test_raw_source_xmp.count != 0 && df_text_ieq(df_cs(ms->test_raw_source_xmp_path), src_path))
			{
				st = parse_packet(xmp, dd_string_make(ms->test_raw_source_xmp.p, ms->test_raw_source_xmp.count), error);
				if (st != DD_OK)
				{
					return st;
				}
			}
			else
			{
				df_file_scan_result scanned = df_files_scan_file(NULL, src_path, false, src_ft, df_string_empty(),
				                                                 (ld_size){0, 0}, LF_SCAN_INTENT_INDEX, false);
				if (!scanned.success)
				{
					sys_file f;
					memset(&f, 0, sizeof f);
					const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
					if (sys_file_open(src_path, mode, &f, NULL) != DD_OK)
					{
						df_file_scan_result_free(&scanned);
						return set_error_msg(DD_IO, error, "the existing metadata could not be read");
					}
					sys_file_close(&f);
				}
				const dd_view_u8 xb = df_file_scan_result_xmp_bytes(&scanned);
				if (xb.len != 0)
				{
					st = parse_packet(xmp, dd_string_make(xb.p, xb.len), error);
				}
				df_file_scan_result_free(&scanned);
				if (st != DD_OK)
				{
					return st;
				}
			}
		}
	}

	st = df_metadata_edits_apply(edits, xmp, error);
	if (st != DD_OK)
	{
		return st;
	}
	return require_whole(xmp, error);
}

static void enrich_file_error(dd_error* error, dd_string failing_path)
{
	if (error == NULL)
	{
		return;
	}
	char reason_buf[DF_LINE_CAP];
	const dd_string reason = file_write_error(failing_path, dd_slice_of((uint8_t*)reason_buf, sizeof reason_buf));
	if (reason.len != 0)
	{
		char prev[256];
		(void)df_text_copy(dd_slice_of((uint8_t*)prev, sizeof prev), df_cs(error->text));
		char combined[256];
		const dd_slice_u8 out = dd_slice_of(combined, sizeof combined);
		(void)df_text_copy(out, reason);
		(void)df_text_append(out, df_cs(" ("));
		(void)df_text_append(out, df_cs(prev));
		dd_fail(error, error->status, df_text_append(out, df_cs(")")));
	}
}

dd_status df_metadata_xmp_update(dd_string update_path, dd_string src_path, const df_metadata_edits* edits,
                                 dd_string src_xmp_name, dd_string dst_xmp_path, bool has_src_in_sidecar,
                                 bool src_in_sidecar, dd_string packet_for, df_xmp_update_result* out, dd_error* error)
{
	LD_CHECK(out != NULL);
	memset(out, 0, sizeof *out);

	static const df_metadata_edits empty_edits = {0};
	if (edits == NULL)
	{
		edits = &empty_edits;
	}

	dd_status st = run_test_update_failure(update_path, error);
	if (st != DD_OK)
	{
		return st;
	}

	dd_string failing_path = src_path;

	const df_file_type_ref src_ft = df_files_file_type_from_name(src_path);
	const df_file_type_ref dst_ft = df_files_file_type_from_name(update_path);
	const bool is_embedded_src = df_file_type_has_trait(src_ft, DF_FILE_TRAIT_EMBEDDED_XMP);
	const bool in_sidecar = has_src_in_sidecar ? src_in_sidecar
	                                           : df_metadata_xmp_sidecar_holds_metadata(src_path, src_xmp_name);
	const bool is_embedded_dst = df_file_type_has_trait(dst_ft, DF_FILE_TRAIT_EMBEDDED_XMP) &&
	                             !(df_file_type_has_trait(dst_ft, DF_FILE_TRAIT_RAW) && in_sidecar);

	const lf_file_format dst_format = packet_for.len == 0 ? libfiles_update_format_path(update_path)
	                                                      : named_format(packet_for);
	const bool converting = is_embedded_src && is_embedded_dst && libfiles_update_format_path(src_path) != dst_format;

	lf_xmp_meta* xmp = NULL;
	st = lf_xmp_meta_create(df_alloc(), &xmp);
	if (st != DD_OK)
	{
		return st;
	}

	st = read_edit_source(src_path, src_ft, converting, edits, src_xmp_name, in_sidecar, xmp, error);
	if (st != DD_OK)
	{
		enrich_file_error(error, failing_path);
		if (error != NULL)
		{
			df_log(df_cs("df_metadata_xmp_update"), df_cs(error->text));
		}
		lf_xmp_meta_destroy(xmp, df_alloc());
		return st;
	}

	failing_path = update_path;

	if (is_embedded_dst)
	{
		if (!lf_can_update(libfiles_update_format_path(update_path)))
		{
			lf_xmp_meta_destroy(xmp, df_alloc());
			return set_error_msg(DD_UNSUPPORTED, error, "this file format cannot store the metadata");
		}

		legacy_text held;
		legacy_text_init(&held);
		lf_metadata_update update;
		memset(&update, 0, sizeof update);
		update.xmp = xmp;
		update.legacy = legacy_edits_of(edits, xmp, &held);

		st = write_with_libfiles(update_path, &update, error);
		legacy_text_free(&held);
		lf_xmp_meta_destroy(xmp, df_alloc());
		if (st != DD_OK)
		{
			enrich_file_error(error, failing_path);
			if (error != NULL)
			{
				df_log(df_cs("df_metadata_xmp_update"), df_cs(error->text));
			}
			return st;
		}
		out->success = true;
		return DD_OK;
	}

	failing_path = dst_xmp_path;
	lf_xmp_serialize_options opts;
	memset(&opts, 0, sizeof opts);
	opts.omit_packet_wrapper = true;

	df_array buffer;
	df_array_init(&buffer, sizeof(uint8_t));
	st = serialize_packet(xmp, &opts, &buffer, error);
	lf_xmp_meta_destroy(xmp, df_alloc());
	if (st != DD_OK)
	{
		df_array_free(&buffer);
		if (error != NULL)
		{
			df_log(df_cs("df_metadata_xmp_update"), df_cs(error->text));
		}
		return st;
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode create_mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_READ, 0, false};
	if (sys_file_open(dst_xmp_path, create_mode, &f, NULL) != DD_OK)
	{
		df_array_free(&buffer);
		char reason_buf[DF_LINE_CAP];
		const dd_string reason = file_write_error(dst_xmp_path, dd_slice_of((uint8_t*)reason_buf, sizeof reason_buf));
		return set_error_msg(DD_IO, error,
		                     reason.len != 0 ? (const char*)reason.p : "the metadata sidecar could not be created");
	}

	size_t written = 0;
	st = sys_file_write_at(&f, 0, df_array_bytes(&buffer), &written, error);
	sys_file_close(&f);

	if (st != DD_OK || written != buffer.count)
	{
		df_array_free(&buffer);
		char reason_buf[DF_LINE_CAP];
		const dd_string reason = file_write_error(dst_xmp_path, dd_slice_of((uint8_t*)reason_buf, sizeof reason_buf));
		return set_error_msg(DD_IO, error,
		                     reason.len != 0 ? (const char*)reason.p : "the metadata sidecar could not be written");
	}

	df_array_free(&buffer);
	out->success = true;
	df_path_copy(dd_slice_of((uint8_t*)out->xmp_path, sizeof out->xmp_path), dst_xmp_path);
	return DD_OK;
}

dd_status df_metadata_xmp_encoded_packet(dd_string src_path, dd_string dst_path, const df_metadata_edits* edits,
                                         dd_string src_xmp_name, df_array* out, dd_error* error)
{
	LD_CHECK(edits != NULL && out != NULL);
	df_array_clear(out);

	dd_status st = run_test_update_failure(dst_path, error);
	if (st != DD_OK)
	{
		return st;
	}

	const df_file_type_ref src_ft = df_files_file_type_from_name(src_path);
	const lf_file_format dst_format = named_format(dst_path);
	const bool converting = df_file_type_has_trait(src_ft, DF_FILE_TRAIT_EMBEDDED_XMP) &&
	                        libfiles_update_format_path(src_path) != dst_format;

	lf_xmp_meta* xmp = NULL;
	st = lf_xmp_meta_create(df_alloc(), &xmp);
	if (st != DD_OK)
	{
		return st;
	}

	const bool in_sidecar = df_metadata_xmp_sidecar_holds_metadata(src_path, src_xmp_name);
	st = read_edit_source(src_path, src_ft, converting, edits, src_xmp_name, in_sidecar, xmp, error);
	if (st != DD_OK)
	{
		enrich_file_error(error, src_path);
		if (error != NULL)
		{
			df_log(df_cs("df_metadata_xmp_encoded_packet"), df_cs(error->text));
		}
		lf_xmp_meta_destroy(xmp, df_alloc());
		return st;
	}

	if (!lf_xmp_meta_empty(xmp))
	{
		st = serialize_packet(xmp, NULL, out, error);
	}

	lf_xmp_meta_destroy(xmp, df_alloc());
	return st;
}

dd_status df_metadata_xmp_stage_update(dd_string stage_path, dd_string src_path, const df_metadata_edits* edits,
                                       dd_string src_xmp_name, bool* handled, df_xmp_update_result* out,
                                       dd_error* error)
{
	LD_CHECK(edits != NULL && handled != NULL && out != NULL);
	*handled = false;
	memset(out, 0, sizeof *out);

	const df_file_type_ref src_ft = df_files_file_type_from_name(src_path);
	const df_file_type_ref stage_ft = df_files_file_type_from_name(stage_path);
	if (!df_file_type_has_trait(stage_ft, DF_FILE_TRAIT_EMBEDDED_XMP))
	{
		return DD_OK;
	}
	if (df_metadata_xmp_sidecar_holds_metadata(src_path, src_xmp_name))
	{
		return DD_OK;
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode read_mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(src_path, read_mode, &f, NULL) != DD_OK)
	{
		return DD_OK;
	}

	const dd_file_reader source = sys_file_reader(&f);
	if (source.size(source.ctx) < 16 || !lf_can_update(libfiles_update_format_from_reader(&source)))
	{
		sys_file_close(&f);
		return DD_OK;
	}

	dd_status st = run_test_update_failure(stage_path, error);
	if (st != DD_OK)
	{
		sys_file_close(&f);
		return st;
	}

	*handled = true;
	dd_string failing_path = src_path;

	lf_xmp_meta* xmp = NULL;
	st = lf_xmp_meta_create(df_alloc(), &xmp);
	if (st != DD_OK)
	{
		sys_file_close(&f);
		return st;
	}

	st = read_edit_source(src_path, src_ft, false, edits, src_xmp_name, false, xmp, error);
	if (st != DD_OK)
	{
		enrich_file_error(error, failing_path);
		lf_xmp_meta_destroy(xmp, df_alloc());
		sys_file_close(&f);
		return st;
	}

	legacy_text held;
	legacy_text_init(&held);
	lf_metadata_update update;
	memset(&update, 0, sizeof update);
	update.xmp = xmp;
	update.legacy = legacy_edits_of(edits, xmp, &held);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_arena plan_arena;
	dd_arena_init_growable(&plan_arena, df_alloc(), 0);

	lf_write_plan plan;
	memset(&plan, 0, sizeof plan);
	st = lf_plan_update(&source, &update, df_alloc(), &scratch, &plan_arena, &plan, error);
	if (st == DD_OK && !lf_write_plan_ok(&plan))
	{
		if (error != NULL)
		{
			*error = plan.error;
		}
		st = plan.error.status != DD_OK ? plan.error.status : DD_MALFORMED;
	}

	if (st == DD_OK)
	{
		failing_path = stage_path;
		if (lf_write_plan_patchable(&plan))
		{
			sys_transfer_options copy_opts;
			memset(&copy_opts, 0, sizeof copy_opts);
			sys_transfer_result tr;
			memset(&tr, 0, sizeof tr);
			st = sys_copy_file(src_path, stage_path, &copy_opts, &scratch, &tr, error);
			if (st == DD_OK)
			{
				(void)make_file_writable(stage_path);
				st = write_with_libfiles(stage_path, &update, error);
			}
		}
		else
		{
			sys_file out_file;
			memset(&out_file, 0, sizeof out_file);
			const sys_open_mode create_mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_READ, 0, false};
			if (sys_file_open(stage_path, create_mode, &out_file, NULL) != DD_OK)
			{
				st = set_error_msg(DD_IO, error, "the updated file could not be created");
			}
			else
			{
				const dd_file_writer dest = sys_file_writer(&out_file);
				st = lf_write_updated(&source, &plan, df_alloc(), &scratch, &dest, error);
				sys_file_close(&out_file);
			}
		}
	}

	dd_arena_free(&plan_arena);
	dd_arena_free(&scratch);
	legacy_text_free(&held);
	lf_xmp_meta_destroy(xmp, df_alloc());
	sys_file_close(&f);

	if (st != DD_OK)
	{
		enrich_file_error(error, failing_path);
		if (error != NULL)
		{
			df_log(df_cs("df_metadata_xmp_stage_update"), df_cs(error->text));
		}
		return st;
	}

	out->success = true;
	return DD_OK;
}

dd_status df_metadata_xmp_patch(dd_string path, const df_metadata_edits* edits, dd_string src_xmp_name, bool* patched,
                                dd_error* error)
{
	LD_CHECK(edits != NULL && patched != NULL);
	*patched = false;

	if (df_metadata_xmp_sidecar_holds_metadata(path, src_xmp_name))
	{
		return DD_OK;
	}

	dd_status st = run_test_update_failure(path, error);
	if (st != DD_OK)
	{
		return st;
	}

	if (!lf_can_update(libfiles_update_format_path(path)))
	{
		return set_error_msg(DD_UNSUPPORTED, error, "this file format cannot store the metadata");
	}

	lf_xmp_meta* xmp = NULL;
	st = lf_xmp_meta_create(df_alloc(), &xmp);
	if (st != DD_OK)
	{
		return st;
	}

	st = read_edit_source(path, df_files_file_type_from_name(path), false, edits, src_xmp_name, false, xmp, error);
	if (st != DD_OK)
	{
		enrich_file_error(error, path);
		lf_xmp_meta_destroy(xmp, df_alloc());
		return st;
	}

	legacy_text held;
	legacy_text_init(&held);
	lf_metadata_update update;
	memset(&update, 0, sizeof update);
	update.xmp = xmp;
	update.legacy = legacy_edits_of(edits, xmp, &held);

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode rw_mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, SYS_SHARE_READ, 0, false};
	if (sys_file_open(path, rw_mode, &f, NULL) != DD_OK)
	{
		legacy_text_free(&held);
		lf_xmp_meta_destroy(xmp, df_alloc());
		return set_error_msg(DD_IO, error, "the file could not be opened for writing");
	}

	const dd_file_reader reader = sys_file_reader(&f);
	const dd_file_writer writer = sys_file_writer(&f);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_arena plan_arena;
	dd_arena_init_growable(&plan_arena, df_alloc(), 0);

	lf_write_plan plan;
	memset(&plan, 0, sizeof plan);
	st = lf_plan_update(&reader, &update, df_alloc(), &scratch, &plan_arena, &plan, error);
	if (st == DD_OK && !lf_write_plan_ok(&plan))
	{
		if (error != NULL)
		{
			*error = plan.error;
		}
		st = plan.error.status != DD_OK ? plan.error.status : DD_MALFORMED;
	}

	if (st == DD_OK && lf_write_plan_patchable(&plan))
	{
		st = lf_write_in_place(&reader, &writer, &plan, error);
		if (st == DD_OK)
		{
			*patched = true;
		}
	}

	dd_arena_free(&plan_arena);
	dd_arena_free(&scratch);
	sys_file_close(&f);
	legacy_text_free(&held);
	lf_xmp_meta_destroy(xmp, df_alloc());

	if (st != DD_OK)
	{
		enrich_file_error(error, path);
		if (error != NULL)
		{
			df_log(df_cs("df_metadata_xmp_patch"), df_cs(error->text));
		}
	}
	return st;
}

dd_status df_metadata_xmp_update_buffer(dd_string buffer, const df_metadata_edits* edits, df_array* out,
                                        dd_error* error)
{
	LD_CHECK(edits != NULL && out != NULL);
	lf_xmp_meta* meta = NULL;
	dd_status st = lf_xmp_meta_create(df_alloc(), &meta);
	if (st != DD_OK)
	{
		return st;
	}

	st = parse_packet(meta, buffer, error);
	if (st == DD_OK)
	{
		st = df_metadata_edits_apply(edits, meta, error);
	}
	if (st == DD_OK)
	{
		st = serialize_packet(meta, NULL, out, error);
	}

	lf_xmp_meta_destroy(meta, df_alloc());
	return st;
}

/* ---- XMP to_info --------------------------------------------------------------------------------------------- */

static dd_string xmp_schema_title(dd_string ns)
{
	if (dd_string_eq(ns, LF_XMP_NS_DC)) return df_cs("Dublin Core");
	if (dd_string_eq(ns, LF_XMP_NS_XMP)) return df_cs("XMP Basic");
	if (dd_string_eq(ns, LF_XMP_NS_XMP_RIGHTS)) return df_cs("XMP Rights");
	if (dd_string_eq(ns, LF_XMP_NS_XMP_MM)) return df_cs("XMP Media Management");
	if (dd_string_eq(ns, LF_XMP_NS_XMP_RESOURCE_EVENT)) return df_cs("Resource Event");
	if (dd_string_eq(ns, LF_XMP_NS_XMP_RESOURCE_REF)) return df_cs("Resource Reference");
	if (dd_string_eq(ns, LF_XMP_NS_PHOTOSHOP)) return df_cs("Photoshop");
	if (dd_string_eq(ns, LF_XMP_NS_CAMERA_RAW)) return df_cs("Camera Raw");
	if (dd_string_eq(ns, LF_XMP_NS_EXIF)) return df_cs("Exif");
	if (dd_string_eq(ns, LF_XMP_NS_EXIF_AUX)) return df_cs("Exif Auxiliary");
	if (dd_string_eq(ns, LF_XMP_NS_TIFF)) return df_cs("TIFF");
	if (dd_string_eq(ns, LF_XMP_NS_IPTC_CORE)) return df_cs("IPTC Core");
	if (dd_string_eq(ns, LF_XMP_NS_IPTC_EXT)) return df_cs("IPTC Extension");
	if (dd_string_eq(ns, LF_XMP_NS_DM)) return df_cs("Dynamic Media");
	if (dd_string_eq(ns, LF_XMP_NS_MICROSOFT_PHOTO)) return df_cs("Microsoft Photo");
	if (dd_string_eq(ns, df_cs("http://ns.google.com/photos/1.0/camera/"))) return df_cs("Google Camera");
	return dd_string_make(NULL, 0);
}

static int32_t xmp_path_depth(dd_string path)
{
	int32_t depth = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '/' || path.p[i] == '[')
		{
			++depth;
		}
	}
	return depth;
}

static dd_string xmp_shape(lf_xmp_option options, int32_t array_count, dd_slice_u8 out)
{
	char buf[64];
	buf[0] = '\0';

	if (lf_xmp_is_array(options))
	{
		const char* kind = "Bag";
		if (lf_xmp_is_alt_text(options))
		{
			kind = "Alt (language)";
		}
		else if (lf_xmp_is_alternate(options))
		{
			kind = "Alt";
		}
		else if (lf_xmp_is_ordered(options))
		{
			kind = "Seq";
		}
		(void)snprintf(buf, sizeof buf, "%s (%d)", kind, array_count);
	}
	else if (lf_xmp_is_struct(options))
	{
		(void)snprintf(buf, sizeof buf, "Struct");
	}

	if (lf_xmp_is_qualifier_node(options))
	{
		const size_t len = strlen(buf);
		(void)snprintf(buf + len, sizeof buf - len, "%squalifier", len != 0 ? ", " : "");
	}

	return df_text_copy(out, df_cs(buf));
}

dd_status df_metadata_xmp_to_info(dd_view_u8 xmp, df_metadata_kv_list* out, bool* parsed, dd_error* error)
{
	LD_CHECK(out != NULL);
	if (parsed != NULL)
	{
		*parsed = false;
	}

	const size_t start_count = out->items.count;
	const dd_string text = packet_text(xmp);
	const bool is_complete_packet = string_contains(text, df_cs("</rdf:RDF>"));

	lf_xmp_meta* meta = NULL;
	dd_status st = lf_xmp_meta_create(df_alloc(), &meta);
	if (st != DD_OK)
	{
		return st;
	}

	st = parse_packet(meta, text, error);
	if (st != DD_OK)
	{
		if (error != NULL)
		{
			record_xmp_error(df_cs("df_metadata_xmp_to_info"), df_cs(error->text));
		}
		lf_xmp_meta_destroy(meta, df_alloc());
		return st;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_xmp_property_listing* listing = NULL;
	st = lf_xmp_list_properties(meta, &scratch, &pack, &listing, error);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		if (error != NULL)
		{
			record_xmp_error(df_cs("df_metadata_xmp_to_info"), df_cs(error->text));
		}
		lf_xmp_meta_destroy(meta, df_alloc());
		return st;
	}

	char current_schema[256];
	current_schema[0] = '\0';

	const lf_xmp_property_info_list nodes = lf_xmp_property_listing_items(listing);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		const lf_xmp_property_info* node = &nodes.p[i];
		const dd_string schema = dd_block_string(&listing->block, node->schema);
		const dd_string path = dd_block_string(&listing->block, node->path);
		if (lf_xmp_is_schema(node->options) || path.len == 0)
		{
			continue;
		}

		if (!dd_string_eq(schema, df_cs(current_schema)))
		{
			df_text_copy(dd_slice_of((uint8_t*)current_schema, sizeof current_schema), schema);
			const dd_string title = xmp_schema_title(schema);

			char sec_id[300];
			(void)snprintf(sec_id, sizeof sec_id, "xmp.ns.%.*s", (int)schema.len, (const char*)schema.p);

			df_metadata_kv section;
			memset(&section, 0, sizeof section);
			section.key = title.len != 0 ? title : schema;
			section.container = true;
			section.id = df_cs(sec_id);
			if (title.len != 0)
			{
				section.shape = schema;
			}
			st = df_metadata_kv_list_add(out, &section);
			if (st != DD_OK)
			{
				break;
			}
		}

		const bool is_container = lf_xmp_is_array(node->options) || lf_xmp_is_struct(node->options);
		const int32_t array_count = lf_xmp_is_array(node->options) ? lf_xmp_count_array_items(meta, schema, path) : 0;

		const dd_string raw_val = dd_block_string(&listing->block, node->value);
		char shape_buf[64];
		char id_buf[512];
		char trunc_buf[256];

		(void)snprintf(id_buf, sizeof id_buf, "xmp.%.*s", (int)path.len, (const char*)path.p);

		df_metadata_kv row;
		memset(&row, 0, sizeof row);
		row.key = path;
		row.depth = xmp_path_depth(path) + 1;
		row.container = is_container;
		row.id = df_cs(id_buf);
		row.shape = xmp_shape(node->options, array_count, dd_slice_of((uint8_t*)shape_buf, sizeof shape_buf));

		if (raw_val.len > DF_XMP_INLINE_VALUE_LIMIT)
		{
			row.detail_kind = DF_META_DETAIL_TEXT;
			row.detail.text = raw_val;
			memcpy(trunc_buf, raw_val.p, DF_XMP_INLINE_VALUE_LIMIT);
			memcpy(trunc_buf + DF_XMP_INLINE_VALUE_LIMIT, "\xE2\x80\xA6", 3);
			row.value = dd_string_make((const uint8_t*)trunc_buf, DF_XMP_INLINE_VALUE_LIMIT + 3);
		}
		else
		{
			row.value = raw_val;
		}

		st = df_metadata_kv_list_add(out, &row);
		if (st != DD_OK)
		{
			break;
		}
	}

	if (st == DD_OK && parsed != NULL)
	{
		*parsed = (out->items.count > start_count) || is_complete_packet;
	}

	if (pack.allocated)
	{
		dd_block_free(&listing->block, pack.alloc);
	}
	lf_xmp_meta_destroy(meta, df_alloc());
	return st;
}

/* ---- ICC colour profiles ------------------------------------------------------------------------------------- */

dd_status df_metadata_icc_to_info(dd_view_u8 data, bool hdr, df_metadata_kv_list* out, dd_error* error)
{
	LD_CHECK(out != NULL);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const lf_structure_listing* listing = NULL;
	dd_status st = lf_list_icc(data, &scratch, &pack, &listing, error);
	if (st == DD_MALFORMED)
	{
		dd_arena_free(&scratch);
		return DD_OK;
	}
	if (st != DD_OK)
	{
		dd_arena_free(&scratch);
		return st;
	}

	const lf_structure_row_list rows = lf_structure_listing_rows(listing);
	size_t summary_idx = SIZE_MAX;
	for (size_t i = 0; i < rows.len; ++i)
	{
		const dd_string id = dd_block_string(&listing->block, rows.p[i].id);
		if (rows.p[i].container != 0 && dd_string_eq(id, df_cs("icc.summary")))
		{
			summary_idx = i;
			break;
		}
	}

	const size_t base_count = out->items.count;
	df_to_metadata_kv(&listing->block, rows, out);

	if (summary_idx != SIZE_MAX)
	{
		size_t end_idx = rows.len;
		for (size_t i = summary_idx + 1; i < rows.len; ++i)
		{
			if (rows.p[i].container != 0 || rows.p[i].depth < 1)
			{
				end_idx = i;
				break;
			}
		}

		dd_string shown = df_cs("without the profile");
		if (hdr)
		{
			shown = df_cs("by its HDR description, not the profile");
		}
		else
		{
			lf_srgb_mapping mapping = LF_SRGB_MAPPING_UNMAPPED;
			(void)lf_icc_srgb_mapping(data, &scratch, &mapping);
			switch (mapping)
			{
			case LF_SRGB_MAPPING_MAPPED: shown = df_cs("mapped to sRGB"); break;
			case LF_SRGB_MAPPING_SRGB: shown = df_cs("as sRGB"); break;
			case LF_SRGB_MAPPING_UNMAPPED: shown = df_cs("without the profile"); break;
			}
		}

		df_metadata_kv shown_row;
		memset(&shown_row, 0, sizeof shown_row);
		shown_row.key = df_cs("Shown");
		shown_row.value = shown;
		shown_row.depth = 1;

		st = df_metadata_kv_list_add(out, &shown_row);
		if (st == DD_OK)
		{
			const size_t insert_at = base_count + end_idx;
			const size_t last = out->items.count - 1;
			if (insert_at < last)
			{
				const df_metadata_kv added_copy = *(const df_metadata_kv*)df_array_at(&out->items, last);
				uint8_t* dst = (uint8_t*)df_array_at(&out->items, insert_at + 1);
				const uint8_t* src = (const uint8_t*)df_array_at(&out->items, insert_at);
				memmove(dst, src, (last - insert_at) * sizeof(df_metadata_kv));
				*(df_metadata_kv*)df_array_at(&out->items, insert_at) = added_copy;
			}
		}
	}

	dd_arena_free(&scratch);
	if (pack.allocated)
	{
		dd_block_free(&listing->block, pack.alloc);
	}
	return st;
}
