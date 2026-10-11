// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Saving and updating media files and sidecars: staging, in-place metadata patching,
// sidecar updates, backups, rollback on failure, coherent read-back, archive listing,
// metadata property reconciliation, still/media scanning helpers, .nfo parsing,
// JPEG/PNG/WebP/PSD codecs, and Commodore 64 / SID scanning.

#include "files.h"
#include "files_codecs.h"
#include "files_internal.h"

#include "app_settings.h"
#include "app_text.h"
#include "av_format.h"
#include "metadata.h"
#include "model_dates.h"
#include "model_faces.h"
#include "model_location.h"
#include "model_property.h"
#include "model_tags.h"
#include "util_zip.h"

#include "lib64/listing.h"
#include "lib64/roms.h"
#include "lib64/sid.h"
#include "lib64/sid_analysis.h"

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/hdr.h"
#include "libfiles/icc.h"
#include "libfiles/identify.h"
#include "libfiles/iptc.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"

#include <archive.h>
#include <archive_entry.h>
#include <zlib.h>
#include "mz.h"
#include "mz_zip.h"
#include "compat/unzip.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_MAX_HEX_DUMP_BYTES = 4096,
	DF_MAX_RAW_XMP_BYTES = 256 * 1024,
	DF_MAX_ARCHIVE_ENTRIES = 100 * 1000,
	DF_MAX_COVER_ART_BYTES = 16 * 1024 * 1024,
	DF_MAX_NFO_BYTES = 1024 * 1024,
	DF_MAX_BLOB_READ_BYTES = 256 * 1024 * 1024,
	DF_C64_SID_TUNE_SECONDS = 180,
	DF_C64_SID_SAMPLE_RATE = 44100
};

/* ---- Signatures ---------------------------------------------------------------------------------------------- */

const uint8_t DF_XMP_SIGNATURE[29] = {'h', 't', 't', 'p', ':', '/', '/', 'n', 's', '.', 'a', 'd', 'o', 'b', 'e',
                                      '.', 'c', 'o', 'm', '/', 'x', 'a', 'p', '/', '1', '.', '0', '/', '\0'};
const uint8_t DF_ICC_SIGNATURE[12] = {'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', '\0'};
const uint8_t DF_EXIF_SIGNATURE[6] = {'E', 'x', 'i', 'f', '\0', '\0'};

bool df_is_exif_signature(dd_view_u8 block)
{
	return block.len >= sizeof DF_EXIF_SIGNATURE && memcmp(DF_EXIF_SIGNATURE, block.p, sizeof DF_EXIF_SIGNATURE) == 0;
}

/* ---- Small file & path helpers ------------------------------------------------------------------------------- */

static bool parse_i64(dd_string s, int64_t* out)
{
	if (s.len == 0) return false;
	size_t i = 0;
	bool neg = false;
	if (s.p[i] == '-')
	{
		neg = true;
		++i;
	}
	else if (s.p[i] == '+')
	{
		++i;
	}
	if (i >= s.len) return false;
	uint64_t acc = 0;
	const uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
	for (; i < s.len; ++i)
	{
		const uint8_t c = s.p[i];
		if (c < '0' || c > '9') return false;
		const uint64_t d = (uint64_t)(c - '0');
		if (acc > (limit - d) / 10u) return false;
		acc = acc * 10u + d;
	}
	*out = neg ? (acc == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)acc) : (int64_t)acc;
	return true;
}

static bool parse_hex_u64(dd_string s, uint64_t* out)
{
	if (s.len == 0) return false;
	uint64_t acc = 0;
	for (size_t i = 0; i < s.len; ++i)
	{
		const uint8_t c = s.p[i];
		uint64_t d = 0;
		if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
		else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
		else return false;
		if (acc > (UINT64_MAX - d) / 16u) return false;
		acc = acc * 16u + d;
	}
	*out = acc;
	return true;
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string replace_extension(dd_string path, dd_string new_ext, dd_slice_u8 out)
{
	const dd_string old_ext = sys_path_extension(path);
	const size_t stem_len = path.len - old_ext.len;
	df_text_copy(out, dd_string_make(path.p, stem_len));
	return df_text_append(out, new_ext);
}

static dd_string path_stem(dd_string path)
{
	const dd_string name = sys_path_file_name(path);
	const dd_string ext = sys_path_extension(name);
	if (ext.len > 0 && ext.len <= name.len)
	{
		return dd_string_make(name.p, name.len - ext.len);
	}
	return name;
}

static bool path_exists(dd_string path)
{
	if (path.len == 0)
	{
		return false;
	}
	sys_path_state ps = {0};
	dd_error err = {0};
	return sys_path_state_get(path, &ps, &err) == DD_OK && ps.presence == SYS_PRESENCE_FOUND;
}

static dd_status make_file_writable(dd_string path)
{
	sys_file_info info = {0};
	dd_error err = {0};
	dd_status st = sys_path_info(path, &info, &err);
	if (st != DD_OK)
	{
		return st;
	}
	if ((info.attributes & SYS_ATTR_READ_ONLY) == 0)
	{
		return DD_OK;
	}
	return sys_path_set_attributes(path, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, &err);
}

static bool save_blob_to_file(dd_view_u8 bytes, dd_string path, dd_error* error)
{
	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_READ;
	sys_file f = {0};
	if (sys_file_open(path, mode, &f, error) != DD_OK)
	{
		return false;
	}
	bool ok = true;
	size_t written = 0;
	if (bytes.len > 0)
	{
		if (sys_file_write_at(&f, 0, bytes, &written, error) != DD_OK || written != bytes.len)
		{
			ok = false;
		}
	}
	if (ok && sys_file_flush(&f, error) != DD_OK)
	{
		ok = false;
	}
	sys_file_close(&f);
	return ok;
}

static dd_status read_blob_from_file(dd_string path, df_array* out, dd_error* error)
{
	df_array_clear(out);
	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	sys_file f = {0};
	dd_status st = sys_file_open(path, mode, &f, error);
	if (st != DD_OK)
	{
		return st;
	}
	uint64_t len = 0;
	st = sys_file_size(&f, &len, error);
	if (st == DD_OK && len > DF_MAX_BLOB_READ_BYTES)
	{
		st = DD_TOO_LARGE;
	}
	if (st == DD_OK && len > 0)
	{
		st = df_array_reserve(out, (size_t)len);
		if (st == DD_OK)
		{
			size_t got = 0;
			st = sys_file_read_at(&f, 0, dd_slice_u8_make(out->p, (size_t)len), &got, error);
			if (st == DD_OK)
			{
				out->count = got;
			}
		}
	}
	sys_file_close(&f);
	return st;
}

static dd_status create_temp_beside(dd_string target_in_folder, dd_string suffix, dd_slice_u8 out_path, dd_string* out)
{
	sys_file f = {0};
	dd_error err = {0};
	dd_string base = {0};
	const dd_status st = sys_temp_file_beside(target_in_folder, df_cs(".tmp."), out_path, &base, &f, &err);
	if (st != DD_OK)
	{
		return st;
	}
	sys_file_close(&f);
	(void)sys_path_delete(base, NULL);
	if (suffix.len > 0)
	{
		if (base.len + suffix.len >= out_path.len)
		{
			return DD_TOO_SMALL;
		}
		memcpy(out_path.p + base.len, suffix.p, suffix.len);
		out_path.p[base.len + suffix.len] = 0;
		*out = dd_string_make(out_path.p, base.len + suffix.len);
	}
	else
	{
		*out = base;
	}
	return DD_OK;
}

static void set_op_error(df_file_op_result* r, const dd_error* err, const char* fallback)
{
	r->code = DF_FILE_OP_FAILED;
	const char* msg = (err != NULL && err->text[0] != '\0') ? err->text : fallback;
	if (msg != NULL)
	{
		df_text_copy(dd_slice_of(r->error_message, sizeof r->error_message), df_cs(msg));
	}
}

static void copy_file_op_into(dd_string from, dd_string to, df_file_op_result* res)
{
	memset(res, 0, sizeof *res);
	res->code = DF_FILE_OP_OK;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	sys_transfer_options opts = {0};
	sys_transfer_result tr = {0};
	dd_error err = {0};
	const dd_status st = sys_copy_file(from, to, &opts, &scratch, &tr, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		set_op_error(res, &err, "copy failed");
	}
}

static void move_file_op_into(dd_string from, dd_string to, bool fail_if_exists, df_file_op_result* res)
{
	memset(res, 0, sizeof *res);
	res->code = DF_FILE_OP_OK;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	sys_transfer_options opts = {0};
	opts.fail_if_exists = fail_if_exists;
	sys_transfer_result tr = {0};
	dd_error err = {0};
	const dd_status st = sys_move_item(from, to, &opts, &scratch, &tr, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		set_op_error(res, &err, "move failed");
	}
}

typedef uint32_t file_crc_update_fn(uint32_t crc, dd_view_u8 data);

static uint32_t crc32_update(uint32_t crc, dd_view_u8 data)
{
	return (uint32_t)crc32(crc, data.p, (uInt)data.len);
}

static bool file_crc_checked(dd_string path, uint32_t share, uint32_t initial, file_crc_update_fn* update,
                             const df_cancel* cancel, uint32_t cancel_gen, uint32_t* out_crc)
{
	sys_file f = {0};
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, share, 0, true};
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return false;
	}

	const size_t capacity = 1024 * 1024;
	const dd_allocator* alloc = df_alloc();
	uint8_t* buf = dd_alloc(alloc, capacity);
	if (buf == NULL)
	{
		df_log(df_cs("file_crc_checked"), dd_status_name(DD_NO_MEMORY));
		sys_file_close(&f);
		return false;
	}
	uint64_t offset = 0;
	uint32_t crc = initial;
	bool ok = true;
	for (;;)
	{
		size_t got = 0;
		if ((cancel != NULL && df_cancelled(cancel, cancel_gen)) ||
		    sys_file_read_at(&f, offset, dd_slice_of(buf, capacity), &got, NULL) != DD_OK)
		{
			ok = false;
			break;
		}
		if (got == 0)
		{
			break;
		}
		crc = update(crc, (dd_view_u8){buf, got});
		offset += got;
	}
	sys_file_close(&f);
	dd_free(alloc, buf, capacity);
	if (ok)
	{
		*out_crc = crc;
	}
	return ok;
}

/* These checks are paired in memory, independent of the index's persisted CRC-32C. */
bool df_file_crc32_checked(dd_string path, const df_cancel* cancel, uint32_t cancel_gen, uint32_t* out_crc)
{
	return file_crc_checked(path, SYS_SHARE_READ, 0, crc32_update, cancel, cancel_gen, out_crc);
}

bool df_file_crc32c_checked(dd_string path, const df_cancel* cancel, uint32_t cancel_gen, uint32_t* out_crc)
{
	uint32_t crc = 0;
	if (!file_crc_checked(path, SYS_SHARE_ALL, TXT_NUMBER_CRC32C_INIT, txt_number_crc32c_update, cancel, cancel_gen,
	                      &crc))
	{
		return false;
	}
	*out_crc = ~crc;
	return true;
}

static bool file_still_matches(dd_string path, const sys_file_info* expected)
{
	sys_file_info current;
	return sys_path_info(path, &current, NULL) == DD_OK && current.modified == expected->modified &&
	       current.size == expected->size && current.kind == expected->kind && current.created == expected->created;
}

static void replace_file_op_into(dd_string dst, dd_string src, bool create_original, bool fresh_backup,
                                 const df_file_update_publish* pub, df_file_op_result* res)
{
	memset(res, 0, sizeof *res);
	res->code = DF_FILE_OP_OK;
	dd_error err = {0};

	if (pub != NULL && pub->require_unchanged_destination && !file_still_matches(dst, &pub->destination_attributes))
	{
		set_op_error(res, NULL, "destination changed since review");
		return;
	}

	if (fresh_backup || (create_original && path_exists(dst)))
	{
		const dd_string folder = sys_path_folder(dst);
		const dd_string name = sys_path_file_name(dst);
		const dd_string ext = sys_path_extension(dst);
		const size_t stem_len = name.len >= ext.len ? name.len - ext.len : name.len;
		char orig_name[DF_NAME_CAP];
		const int n = snprintf(orig_name, sizeof orig_name, "%.*s.original%.*s", (int)stem_len, (const char*)name.p,
		                       (int)ext.len, (const char*)ext.p);
		if (n <= 0 || (size_t)n >= sizeof orig_name)
		{
			set_op_error(res, NULL, "backup name too long");
			return;
		}
		char orig_buf[DF_PATH_CAP];
		const dd_string orig_path = df_path_combine(folder, df_cs(orig_name), dd_slice_of(orig_buf, sizeof orig_buf));
		if (fresh_backup && path_exists(orig_path))
		{
			set_op_error(res, NULL, "A backup already exists. Use Save As to keep the current recording intact.");
			return;
		}
		if (fresh_backup || !path_exists(orig_path))
		{
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
			sys_transfer_options opts = {0};
			opts.fail_if_exists = true;
			sys_transfer_result tr = {0};
			const dd_status bk_st = sys_copy_file(dst, orig_path, &opts, &scratch, &tr, &err);
			dd_arena_free(&scratch);
			if (bk_st != DD_OK)
			{
				set_op_error(res, &err, "backup failed");
				return;
			}
		}
	}

	/* Keep a handle to the staged file through the rename so coherent read-back works on SMB. */
	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	sys_file handle = {0};
	const bool have_handle = (sys_file_open(src, mode, &handle, &err) == DD_OK);

	if (pub != NULL && pub->cancel != NULL && df_cancelled(pub->cancel, pub->cancel_gen))
	{
		sys_file_close(&handle);
		res->code = DF_FILE_OP_CANCELLED;
		return;
	}
	if (pub != NULL && pub->require_unchanged_destination && !file_still_matches(dst, &pub->destination_attributes))
	{
		sys_file_close(&handle);
		set_op_error(res, NULL, "destination changed while saving");
		return;
	}
	dd_status st = sys_path_replace(src, dst, &err);
	if (st != DD_OK && have_handle)
	{
		sys_file_close(&handle);
		st = sys_path_replace(src, dst, &err);
		if (st == DD_OK)
		{
			sys_file_info info = {0};
			if (sys_path_info(dst, &info, NULL) == DD_OK)
			{
				res->modified = info.modified;
			}
			return;
		}
	}

	if (st != DD_OK)
	{
		if (have_handle)
		{
			sys_file_close(&handle);
		}
		set_op_error(res, &err, "replace failed");
		return;
	}

	if (have_handle)
	{
		sys_file_info info = {0};
		if (sys_file_get_info(&handle, &info, NULL) == DD_OK)
		{
			res->modified = info.modified;
		}
		res->coherent_handle = handle;
	}
	else
	{
		sys_file_info info = {0};
		if (sys_path_info(dst, &info, NULL) == DD_OK)
		{
			res->modified = info.modified;
		}
	}
}

df_file_op_result df_replace_file(dd_string dst, dd_string src, bool create_original)
{
	df_file_op_result result;
	replace_file_op_into(dst, src, create_original, false, NULL, &result);
	return result;
}

df_file_op_result df_replacement_flush_result(bool flushed, dd_string error_message)
{
	df_file_op_result res = {0};
	if (flushed)
	{
		res.code = DF_FILE_OP_OK;
	}
	else
	{
		res.code = DF_FILE_OP_FAILED;
		if (error_message.len > 0)
		{
			df_text_copy(dd_slice_of(res.error_message, sizeof res.error_message), error_message);
		}
		else
		{
			df_text_copy(dd_slice_of(res.error_message, sizeof res.error_message), df_cs("flush failed"));
		}
	}
	return res;
}

static bool wait_for_unlocked_write(dd_string path)
{
	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_READ | SYS_ACCESS_WRITE;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_READ;
	for (int attempt = 0; attempt < 10; ++attempt)
	{
		sys_file f = {0};
		dd_error err = {0};
		if (sys_file_open(path, mode, &f, &err) == DD_OK)
		{
			sys_file_close(&f);
			return true;
		}
		sys_sleep_ms(25);
	}
	return false;
}

/* ---- Update & in-place eligibility --------------------------------------------------------------------------- */

static bool is_quarter_turn(const df_image_edits* edits, ld_size dimensions)
{
	if (!df_image_edits_is_no_loss(edits, dimensions))
	{
		return false;
	}
	const double angle = df_image_edits_rotation_angle(edits);
	const draw_simple_transform t = df_angle_to_transform((int32_t)llround(angle));
	return t == DRAW_SIMPLE_ROT_90 || t == DRAW_SIMPLE_ROT_180 || t == DRAW_SIMPLE_ROT_270;
}

bool df_files_saves_in_place(dd_string path, const df_image_edits* edits, ld_size dimensions)
{
	return df_files_can_save(path) || (df_files_can_turn(path) && is_quarter_turn(edits, dimensions));
}

static bool jxl_takes_orientation(dd_string path, dd_orientation orientation)
{
	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	sys_file f = {0};
	dd_error err = {0};
	if (sys_file_open(path, mode, &f, &err) != DD_OK)
	{
		return false;
	}

	const dd_file_reader reader = sys_file_reader(&f);
	lf_metadata_update update = {0};
	update.legacy.has_orientation = true;
	update.legacy.orientation = (int32_t)orientation;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 64 * 1024);
	lf_write_plan plan = {0};
	const dd_status st = lf_plan_update(&reader, &update, df_alloc(), &scratch, &arena, &plan, &err);
	const bool ok = (st == DD_OK && lf_write_plan_ok(&plan));
	dd_arena_free(&arena);
	dd_arena_free(&scratch);
	sys_file_close(&f);
	return ok;
}

bool df_files_turns_in_place(dd_string path, const df_image_edits* edits, ld_size dimensions)
{
	if (!is_quarter_turn(edits, dimensions))
	{
		return false;
	}
	const lf_file_format format = lf_file_type_info_of(lf_file_type_from_extension(sys_path_extension(path)))
	                                  ->update_format;
	const double angle = df_image_edits_rotation_angle(edits);
	const dd_orientation orientation = (dd_orientation)((int32_t)df_angle_to_transform((int32_t)llround(angle)) + 1);
	return format == LF_FILE_FORMAT_HEIF || (format == LF_FILE_FORMAT_JXL && jxl_takes_orientation(path, orientation));
}

static dd_status repack_as_jxl(dd_view_u8 jpeg, dd_string path_src, dd_string path_dst, const df_metadata_edits* edits,
                               dd_string src_xmp_name, bool in_sidecar, df_array* out_bytes)
{
	df_array_clear(out_bytes);
	char stage_buf[DF_PATH_CAP];
	dd_string path_stage = {0};
	if (create_temp_beside(path_dst, df_cs(".jpg"), dd_slice_of(stage_buf, sizeof stage_buf), &path_stage) != DD_OK)
	{
		return DD_IO;
	}

	dd_error err = {0};
	dd_status st = DD_OK;
	if (!save_blob_to_file(jpeg, path_stage, &err))
	{
		(void)sys_path_delete(path_stage, NULL);
		return DD_IO;
	}

	char stage_xmp_buf[DF_PATH_CAP];
	const dd_string stage_xmp = replace_extension(path_stage, df_cs(".xmp"),
	                                              dd_slice_of(stage_xmp_buf, sizeof stage_xmp_buf));
	df_xmp_update_result xmp_res = {0};
	st = df_metadata_xmp_update(path_stage, path_src, edits, src_xmp_name, stage_xmp, true, in_sidecar, path_dst,
	                            &xmp_res, &err);
	if (st != DD_OK)
	{
		(void)sys_path_delete(path_stage, NULL);
		return st;
	}

	df_array staged;
	df_array_init(&staged, sizeof(uint8_t));
	st = read_blob_from_file(path_stage, &staged, &err);
	(void)sys_path_delete(path_stage, NULL);
	if (st != DD_OK)
	{
		df_array_free(&staged);
		return st;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);

	st = lf_transcode_jpeg_to_jxl(df_array_bytes(&staged), 7, NULL, df_alloc(), &scratch, &writer, NULL, &err);
	df_array_free(&staged);
	dd_arena_free(&scratch);

	if (st == DD_OK)
	{
		const dd_view_u8 made = dd_memory_file_bytes(&mf);
		st = df_array_append(out_bytes, made);
	}
	else if (err.text[0] != '\0')
	{
		df_log(df_cs("repack_as_jxl"), df_cs(err.text));
	}

	dd_arena_free(&out_arena);
	return st;
}

static ld_size transform_size(draw_simple_transform t, ld_size s)
{
	return draw_simple_transform_swaps(t) ? (ld_size){s.height, s.width} : s;
}

static draw_simple_transform orientation_transform_inv(dd_orientation o)
{
	const draw_simple_transform t = draw_orientation_transform(o);
	if (t == DRAW_SIMPLE_ROT_90) return DRAW_SIMPLE_ROT_270;
	if (t == DRAW_SIMPLE_ROT_270) return DRAW_SIMPLE_ROT_90;
	return t;
}

static const df_image* standing_as(df_image* map, dd_orientation photo)
{
	if (map == NULL)
	{
		return NULL;
	}
	const dd_orientation own = (map->orientation == DD_ORIENTATION_NONE) ? DD_ORIENTATION_TOP_LEFT : map->orientation;
	const dd_orientation target = (photo == DD_ORIENTATION_NONE) ? DD_ORIENTATION_TOP_LEFT : photo;
	if (own == target)
	{
		return df_image_retain(map);
	}

	df_image* current = map;
	(void)df_image_retain(current);
	const draw_simple_transform upright = draw_orientation_transform(own);
	if (upright != DRAW_SIMPLE_NONE)
	{
		const ld_size dims = transform_size(upright, (ld_size){current->pixels.width, current->pixels.height});
		df_image* turned = df_image_create(current->pixels.format, dims.width, dims.height);
		if (turned == NULL || draw_surface_transform(df_image_view(current), upright, turned->pixels) != DD_OK)
		{
			df_image_release(turned);
			df_image_release(current);
			return NULL;
		}
		df_image_release(current);
		current = turned;
	}

	const draw_simple_transform into = orientation_transform_inv(target);
	if (into != DRAW_SIMPLE_NONE)
	{
		const ld_size dims = transform_size(into, (ld_size){current->pixels.width, current->pixels.height});
		df_image* turned = df_image_create(current->pixels.format, dims.width, dims.height);
		if (turned == NULL || draw_surface_transform(df_image_view(current), into, turned->pixels) != DD_OK)
		{
			df_image_release(turned);
			df_image_release(current);
			return NULL;
		}
		df_image_release(current);
		current = turned;
	}

	current->orientation = target;
	return current;
}

static bool source_gain_map(const df_file_load_result* loaded, const df_file_scan_result* scan, dd_string path,
                            const df_image_edits* edits, const df_image* photo, df_gain_map_surface* out)
{
	if (photo == NULL)
	{
		return false;
	}
	df_gain_map_surface found;
	df_gain_map_surface_init(&found);
	bool have = false;

	if (df_encoded_image_is_jpeg(loaded->i))
	{
		have = df_load_jpeg_gain_map(df_encoded_image_data(loaded->i), &found);
	}
	else if (scan->format == LF_IMAGE_FORMAT_HEIF && loaded->signal.gain_map)
	{
		df_array file_bytes;
		df_array_init(&file_bytes, sizeof(uint8_t));
		dd_error err = {0};
		if (read_blob_from_file(path, &file_bytes, &err) == DD_OK)
		{
			df_image* pixels = df_load_heif_gain_map_owned(df_array_bytes(&file_bytes), &found.metadata);
			if (pixels != NULL)
			{
				const df_image* stood = standing_as(pixels, photo->orientation);
				df_image_release(pixels);
				found.pixels = stood;
				have = (stood != NULL);
			}
		}
		df_array_free(&file_bytes);
	}

	bool ok = false;
	if (have && found.pixels != NULL)
	{
		const ld_size photo_dims = {photo->pixels.width, photo->pixels.height};
		ok = df_edited_gain_map(&found, edits, photo_dims, out);
	}
	df_gain_map_surface_free(&found);
	return ok;
}

static bool gain_map_for(const df_image* signal, const lf_hdr_description* hdr, const df_image* rendition,
                         df_gain_map_surface* out)
{
	if (signal == NULL || rendition == NULL || hdr == NULL)
	{
		return false;
	}
	if (!draw_pixel_is_wide(signal->pixels.format) || !draw_pixel_is_packed(rendition->pixels.format))
	{
		return false;
	}
	if (signal->pixels.width != rendition->pixels.width || signal->pixels.height != rendition->pixels.height)
	{
		return false;
	}

	const dd_image_view signal_view = df_libfiles_view_as(signal, draw_pixel_has_alpha(signal->pixels.format)
	                                                                  ? DD_PIXEL_RGBA16
	                                                                  : DD_PIXEL_RGBX16);
	const dd_image_view base_view = df_libfiles_view_as(rendition, draw_pixel_has_alpha(rendition->pixels.format)
	                                                                   ? DD_PIXEL_BGRA8
	                                                                   : DD_PIXEL_BGRX8);
	const uint32_t scale = 2;
	uint32_t width = 0;
	uint32_t height = 0;
	if (lf_make_gain_map_size(&signal_view, &base_view, scale, &width, &height) != DD_OK)
	{
		return false;
	}

	df_image* map = df_image_create(DD_PIXEL_BGRX8, (int32_t)width, (int32_t)height);
	if (map == NULL)
	{
		return false;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	lf_gain_map_metadata metadata = {0};
	dd_error err = {0};
	const dd_status st = lf_make_gain_map(&signal_view, hdr, &base_view, scale, &scratch, map->pixels, &metadata, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_image_release(map);
		return false;
	}

	out->pixels = map;
	out->metadata = metadata;
	return true;
}

static dd_orientation written_orientation(const df_metadata_edits* metadata_edits,
                                          const lf_embedded_metadata* encode_meta, const df_image* temp_surface)
{
	if (metadata_edits->has_orientation && metadata_edits->orientation != DD_ORIENTATION_NONE)
	{
		return metadata_edits->orientation;
	}
	if (encode_meta->exif.len != 0)
	{
		return df_metadata_exif_orientation(encode_meta->exif);
	}
	return temp_surface->orientation;
}

static lf_embedded_metadata upright_save_metadata(const lf_embedded_metadata* source_meta, ld_size dims,
                                                  df_array* upright_exif)
{
	static const uint8_t exif_sig[6] = {0x45, 0x78, 0x69, 0x66, 0x00, 0x00};
	lf_embedded_metadata out = *source_meta;
	df_array block;
	df_array_init(&block, sizeof(uint8_t));
	if (source_meta->exif.len < sizeof exif_sig || memcmp(source_meta->exif.p, exif_sig, sizeof exif_sig) != 0)
	{
		(void)df_array_append(&block, dd_view_of(exif_sig, sizeof exif_sig));
	}
	(void)df_array_append(&block, source_meta->exif);
	if (df_metadata_exif_fix_dims(df_array_bytes(&block), dims.width, dims.height, upright_exif) == DD_OK &&
	    upright_exif->count > 0)
	{
		out.exif = df_array_bytes(upright_exif);
	}
	df_array_free(&block);
	return out;
}

static df_image_edits gain_map_edits(const df_image_edits* edits, ld_size photo, ld_size gain_map)
{
	df_image_edits result;
	df_image_edits_init(&result);
	if (df_image_edits_has_crop_bounds(edits))
	{
		df_quadd crop = df_image_edits_crop_bounds(edits, photo);
		for (size_t i = 0; i < 4; ++i)
		{
			crop.points[i].x = crop.points[i].x * (double)gain_map.width / (double)photo.width;
			crop.points[i].y = crop.points[i].y * (double)gain_map.height / (double)photo.height;
		}
		result.crop = crop;
	}
	if (df_image_edits_has_scale(edits))
	{
		const int32_t w = df_max_i32(1, (int32_t)llround((double)edits->scale.width * gain_map.width / photo.width));
		const int32_t h = df_max_i32(1, (int32_t)llround((double)edits->scale.height * gain_map.height / photo.height));
		result.scale = (ld_size){w, h};
	}
	result.perspective_horizontal = edits->perspective_horizontal;
	result.perspective_vertical = edits->perspective_vertical;
	return result;
}

static dd_status encode_gain_map(df_files* self, const df_image* map, dd_view_u8 tables, df_array* out)
{
	df_array_clear(out);
	if (map == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	/* A df_files whose codecs could not be made (df_files_init) has no encoder. */
	if (self->jpeg_encoder == NULL)
	{
		return DD_NO_MEMORY;
	}
	const df_image* edited = NULL;
	bool release_edited = false;
	if (draw_pixel_is_wide(map->pixels.format))
	{
		df_image* narrowed = df_image_create(draw_pixel_has_alpha(map->pixels.format) ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8,
		                                     map->pixels.width, map->pixels.height);
		if (narrowed == NULL || draw_surface_to_8_bit(df_image_view(map), narrowed->pixels) != DD_OK)
		{
			df_image_release(narrowed);
			return DD_NO_MEMORY;
		}
		edited = narrowed;
		release_edited = true;
	}
	else
	{
		edited = map;
	}

	if (!draw_pixel_is_packed(edited->pixels.format))
	{
		if (release_edited)
		{
			df_image_release(edited);
		}
		return DD_UNSUPPORTED;
	}

	const int32_t width = edited->pixels.width;
	const int32_t height = edited->pixels.height;
	bool grey = true;
	for (int32_t y = 0; grey && y < height; ++y)
	{
		const uint8_t* line = edited->pixels.pixels + (size_t)y * (size_t)edited->pixels.stride;
		for (int32_t x = 0; x < width; ++x)
		{
			if (line[x * 4] != line[x * 4 + 1] || line[x * 4 + 1] != line[x * 4 + 2])
			{
				grey = false;
				break;
			}
		}
	}

	lf_jpeg_options options = lf_jpeg_options_default();
	options.quality = 95;
	options.source = tables;

	dd_image_view view = df_libfiles_view_as(edited, DD_PIXEL_BGRX8);
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	df_array grey_rows;
	df_array_init(&grey_rows, sizeof(uint8_t));

	if (grey)
	{
		const size_t total = (size_t)width * (size_t)height;
		if (df_array_reserve(&grey_rows, total) != DD_OK)
		{
			df_array_free(&grey_rows);
			if (release_edited)
			{
				df_image_release(edited);
			}
			return DD_NO_MEMORY;
		}
		grey_rows.count = total;
		for (int32_t y = 0; y < height; ++y)
		{
			const uint8_t* line = edited->pixels.pixels + (size_t)y * (size_t)edited->pixels.stride;
			uint8_t* dst = grey_rows.p + (size_t)y * (size_t)width;
			for (int32_t x = 0; x < width; ++x)
			{
				dst[x] = line[x * 4 + 1];
			}
		}
		view.pixels = grey_rows.p;
		view.stride = width;
		view.format = DD_PIXEL_GRAY8;
	}

	const lf_embedded_metadata none = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 32 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	dd_error err = {0};

	const dd_status st = lf_jpeg_encoder_encode(self->jpeg_encoder, &view, &none, &options, &scratch, &writer, NULL,
	                                            &err);
	if (st == DD_OK)
	{
		(void)df_array_append(out, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	df_array_free(&grey_rows);
	if (release_edited)
	{
		df_image_release(edited);
	}
	return st;
}

static bool edit_gain_map(df_files* self, dd_view_u8 gain_map, const df_image_edits* edits, ld_size photo_extent,
                          draw_simple_transform turn, df_array* out)
{
	df_array_clear(out);
	if (turn == DRAW_SIMPLE_NONE && !df_image_edits_has_crop(edits, photo_extent) &&
	    !df_image_edits_has_rotation(edits) && !df_image_edits_has_scale(edits) &&
	    !df_image_edits_has_perspective(edits))
	{
		return df_array_append(out, gain_map) == DD_OK;
	}

	if (turn != DRAW_SIMPLE_NONE)
	{
		dd_error err = {0};
		bool over_budget = false;
		if (df_turn_jpeg_losslessly(self->jpeg_transformer, self->jpeg_encoder, gain_map, turn, out, &over_budget,
		                            &err) == DD_OK &&
		    out->count > 0)
		{
			return true;
		}
		df_array_clear(out);
	}

	df_image* source = df_files_bytes_to_surface(self, gain_map, (ld_size){0, 0}, false, DF_DECODE_INTENT_DISPLAY);
	if (source == NULL)
	{
		return false;
	}
	const ld_size gm_dims = {source->pixels.width, source->pixels.height};
	const df_image_edits gm_edits = gain_map_edits(edits, photo_extent, gm_dims);
	const df_image* edited = df_apply_image_edits(source, &gm_edits, NULL, 0, NULL, df_bytes_empty());
	df_image_release(source);
	if (edited == NULL)
	{
		return false;
	}

	df_array encoded;
	df_array_init(&encoded, sizeof(uint8_t));
	if (encode_gain_map(self, edited, gain_map, &encoded) != DD_OK || encoded.count == 0)
	{
		df_array_free(&encoded);
		df_image_release(edited);
		return false;
	}

	const uint32_t w = (uint32_t)edited->pixels.width;
	const uint32_t h = (uint32_t)edited->pixels.height;
	df_image_release(edited);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 32 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	dd_error err = {0};

	const dd_status st = lf_carry_jpeg_metadata(gain_map, df_array_bytes(&encoded), w, h, df_alloc(), &scratch, &writer,
	                                            &err);
	df_array_free(&encoded);
	bool ok = false;
	if (st == DD_OK)
	{
		ok = (df_array_append(out, dd_memory_file_bytes(&mf)) == DD_OK);
	}
	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	return ok;
}

static void with_edited_gain_map(df_files* self, dd_view_u8 edited, dd_view_u8 source, const df_image_edits* edits,
                                 ld_size photo_extent, draw_simple_transform turn, df_array* out)
{
	df_array_clear(out);
	df_array gain_map;
	df_array_init(&gain_map, sizeof(uint8_t));
	const dd_view_u8 found = lf_find_jpeg_gain_map(source);
	if (found.len > 0)
	{
		if (!edit_gain_map(self, found, edits, photo_extent, turn, &gain_map) || gain_map.count == 0)
		{
			df_log(df_cs("with_edited_gain_map"), df_cs("the gain map could not be edited, and is left behind"));
			df_array_clear(&gain_map);
		}
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), edited.len + gain_map.count + 4096);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	dd_error err = {0};

	if (lf_attach_jpeg_gain_map(edited, df_array_bytes(&gain_map), df_alloc(), &scratch, &writer, &err) == DD_OK)
	{
		(void)df_array_append(out, dd_memory_file_bytes(&mf));
	}
	else
	{
		(void)df_array_append(out, edited);
	}

	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	df_array_free(&gain_map);
}

static void with_gain_map(df_files* self, dd_view_u8 primary, const df_gain_map_surface* gain_map, df_array* out)
{
	df_array_clear(out);
	df_array encoded;
	df_array_init(&encoded, sizeof(uint8_t));
	df_array marked;
	df_array_init(&marked, sizeof(uint8_t));

	if (encode_gain_map(self, gain_map->pixels, df_bytes_empty(), &encoded) == DD_OK && encoded.count > 0)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
		dd_arena mark_arena;
		dd_arena_init_growable(&mark_arena, df_alloc(), encoded.count + 4096);
		dd_memory_file mf;
		dd_memory_file_growable(&mf, &mark_arena);
		const dd_file_writer writer = dd_memory_file_writer(&mf);
		dd_error err = {0};
		if (lf_mark_jpeg_gain_map(df_array_bytes(&encoded), &gain_map->metadata, df_alloc(), &scratch, &writer, &err) ==
		    DD_OK)
		{
			(void)df_array_append(&marked, dd_memory_file_bytes(&mf));
		}
		dd_arena_free(&mark_arena);
		dd_arena_free(&scratch);
	}
	df_array_free(&encoded);

	bool attached = false;
	if (marked.count > 0)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
		dd_arena out_arena;
		dd_arena_init_growable(&out_arena, df_alloc(), primary.len + marked.count + 4096);
		dd_memory_file mf;
		dd_memory_file_growable(&mf, &out_arena);
		const dd_file_writer writer = dd_memory_file_writer(&mf);
		dd_error err = {0};
		if (lf_attach_jpeg_gain_map(primary, df_array_bytes(&marked), df_alloc(), &scratch, &writer, &err) == DD_OK)
		{
			attached = (df_array_append(out, dd_memory_file_bytes(&mf)) == DD_OK);
		}
		dd_arena_free(&out_arena);
		dd_arena_free(&scratch);
	}
	df_array_free(&marked);

	if (!attached)
	{
		df_log(df_cs("with_gain_map"), df_cs("the gain map could not be written, and is left behind"));
		(void)df_array_append(out, primary);
	}
}

/* ---- Core update implementation ------------------------------------------------------------------------------ */

static void update_photo_stage(df_files* self, dd_string path_src, dd_string path_dst, dd_string path_temp,
                               const df_file_scan_result* scan_result, const df_metadata_edits* metadata_edits,
                               const df_image_edits* photo_edits, const df_file_encode_params* params,
                               dd_string src_xmp_name, bool in_sidecar, bool path_change, bool reencode,
                               bool* temp_file_created, bool* staged_with_edit, df_file_op_result* result)
{
	const df_image_format dst_format = df_extension_to_format(sys_path_extension(path_dst));
	df_file_load_result loaded;
	df_file_load_result_init(&loaded);

	df_array jxl_source;
	df_array_init(&jxl_source, sizeof(uint8_t));

	if (df_extension_to_format(sys_path_extension(path_src)) == DF_IMAGE_FORMAT_JXL &&
	    (dst_format == DF_IMAGE_FORMAT_JPEG || dst_format == DF_IMAGE_FORMAT_JXL))
	{
		dd_error err = {0};
		if (read_blob_from_file(path_src, &jxl_source, &err) == DD_OK && jxl_source.count > 0)
		{
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
			dd_arena out_arena;
			dd_arena_init_growable(&out_arena, df_alloc(), 64 * 1024);
			dd_memory_file mf;
			dd_memory_file_growable(&mf, &out_arena);
			const dd_file_writer writer = dd_memory_file_writer(&mf);

			if (lf_reconstruct_jpeg(df_array_bytes(&jxl_source), df_alloc(), &scratch, &writer, &err) == DD_OK)
			{
				const dd_view_u8 given_bytes = dd_memory_file_bytes(&mf);
				if (given_bytes.len > 0)
				{
					loaded.i = df_load_image_file(given_bytes);
					loaded.success = df_encoded_image_is_jpeg(loaded.i);
				}
			}
			dd_arena_free(&out_arena);
			dd_arena_free(&scratch);
		}
	}

	const bool given_back = loaded.success;
	if (!given_back)
	{
		loaded = df_files_load(self, path_src, false, DF_DECODE_INTENT_EDIT);
	}

	if (!loaded.success)
	{
		result->code = DF_FILE_OP_FAILED;
	}
	else if (loaded.signal.tone_mapped && !path_change)
	{
		result->code = DF_FILE_OP_FAILED;
		df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message),
		             df_cs("it is HDR, too large to edit in HDR, and written back would lose it"));
	}
	else
	{
		const ld_size dimensions_in = df_file_load_result_dimensions(&loaded);
		/* Convert's limit is a ceiling, even when the index had missing or stale dimensions. */
		df_image_edits limited;
		if (reencode && df_image_edits_has_scale(photo_edits) && dimensions_in.width > 0 && dimensions_in.height > 0 &&
		    dimensions_in.width <= photo_edits->scale.width && dimensions_in.height <= photo_edits->scale.height)
		{
			limited = *photo_edits;
			limited.scale = (ld_size){0, 0};
			photo_edits = &limited;
		}
		const bool dst_path_is_jpeg = df_files_is_jpeg(path_dst);
		const bool jpeg_to_jpeg = df_encoded_image_is_jpeg(loaded.i) && dst_path_is_jpeg;
		const bool no_loss = df_image_edits_is_no_loss(photo_edits, dimensions_in);
		const draw_simple_transform turn = df_angle_to_transform(
			(int32_t)llround(df_image_edits_rotation_angle(photo_edits)));
		const bool repack = df_encoded_image_is_jpeg(loaded.i) && dst_format == DF_IMAGE_FORMAT_JXL && no_loss &&
		                    (params->jxl_lossless || (given_back && !reencode));

		df_array transformed;
		df_array_init(&transformed, sizeof(uint8_t));
		bool rotate_over_budget = false;

		if (given_back && dst_path_is_jpeg && no_loss && turn == DRAW_SIMPLE_NONE)
		{
			(void)df_array_append(&transformed, df_encoded_image_data(loaded.i));
		}
		else if (jpeg_to_jpeg && !reencode && no_loss && params->jpeg_save_quality >= 75)
		{
			df_array turned;
			df_array_init(&turned, sizeof(uint8_t));
			dd_error err = {0};
			if (df_turn_jpeg_losslessly(self->jpeg_transformer, self->jpeg_encoder, df_encoded_image_data(loaded.i),
			                            turn, &turned, &rotate_over_budget, &err) == DD_OK &&
			    turned.count > 0)
			{
				with_edited_gain_map(self, df_array_bytes(&turned), df_encoded_image_data(loaded.i), photo_edits,
				                     dimensions_in, turn, &transformed);
			}
			df_array_free(&turned);
		}
		else if (repack)
		{
			df_array jpeg;
			df_array_init(&jpeg, sizeof(uint8_t));
			if (turn == DRAW_SIMPLE_NONE)
			{
				(void)df_array_append(&jpeg, df_encoded_image_data(loaded.i));
			}
			else
			{
				df_array turned;
				df_array_init(&turned, sizeof(uint8_t));
				dd_error err = {0};
				if (df_turn_jpeg_losslessly(self->jpeg_transformer, self->jpeg_encoder, df_encoded_image_data(loaded.i),
				                            turn, &turned, &rotate_over_budget, &err) == DD_OK &&
				    turned.count > 0)
				{
					with_edited_gain_map(self, df_array_bytes(&turned), df_encoded_image_data(loaded.i), photo_edits,
					                     dimensions_in, turn, &jpeg);
				}
				df_array_free(&turned);
			}

			if (jpeg.count > 0)
			{
				if (repack_as_jxl(df_array_bytes(&jpeg), path_src, path_dst, metadata_edits, src_xmp_name, in_sidecar,
				                  &transformed) == DD_OK &&
				    transformed.count > 0)
				{
					*staged_with_edit = true;
				}
			}
			df_array_free(&jpeg);
		}

		if (rotate_over_budget)
		{
			result->code = DF_FILE_OP_FAILED;
		}
		else if (transformed.count > 0)
		{
			*temp_file_created = true;
			dd_error err = {0};
			if (!save_blob_to_file(df_array_bytes(&transformed), path_temp, &err))
			{
				set_op_error(result, &err, "save failed");
			}
		}
		else
		{
			const df_image* surface_in = df_file_load_result_to_surface(&loaded, (ld_size){0, 0}, false, NULL, 0,
			                                                            DF_DECODE_INTENT_EDIT);
			const lf_hdr_description* hdr = loaded.signal.has_hdr ? &loaded.signal.hdr : NULL;
			const df_image* edited = (surface_in == NULL)
			                             ? NULL
			                             : df_apply_image_edits(surface_in, photo_edits, NULL, 0, hdr,
			                                                    df_array_bytes(&loaded.signal.profile));
			const df_image_format save_format = dst_format;
			const bool keeps_hdr = (hdr != NULL) &&
			                       (save_format == DF_IMAGE_FORMAT_AVIF || save_format == DF_IMAGE_FORMAT_JXL ||
			                        save_format == DF_IMAGE_FORMAT_PNG);
			const df_image* temp_surface = NULL;
			if (hdr != NULL && !keeps_hdr && edited != NULL)
			{
				temp_surface = df_sdr_rendition(edited, hdr, false);
			}
			else
			{
				temp_surface = df_image_retain(edited);
			}

			if (temp_surface == NULL)
			{
				result->code = DF_FILE_OP_FAILED;
			}
			else
			{
				df_file_encode_params encode_params = *params;
				df_gain_map_surface_init(&encode_params.gain_map);
				encode_params.has_gain_map = false;

				if (keeps_hdr)
				{
					encode_params.has_hdr = true;
					encode_params.hdr = *hdr;
				}
				if (scan_result->format == LF_IMAGE_FORMAT_HEIF && scan_result->picture.bit_depth >= 12)
				{
					encode_params.avif_bit_depth = 12;
				}

				if (save_format == DF_IMAGE_FORMAT_AVIF && hdr == NULL)
				{
					encode_params.has_gain_map = source_gain_map(&loaded, scan_result, path_src, photo_edits,
					                                             surface_in, &encode_params.gain_map);
				}
				else if (save_format == DF_IMAGE_FORMAT_JPEG && !jpeg_to_jpeg)
				{
					if (hdr != NULL)
					{
						encode_params.has_gain_map = gain_map_for(edited, hdr, temp_surface, &encode_params.gain_map);
					}
					else
					{
						encode_params.has_gain_map = source_gain_map(&loaded, scan_result, path_src, photo_edits,
						                                             surface_in, &encode_params.gain_map);
					}
				}

				if (jpeg_to_jpeg && !reencode)
				{
					encode_params.jpeg_source = df_encoded_image_data(loaded.i);
				}

				if (!reencode && loaded.i != NULL && loaded.i->format == DF_IMAGE_FORMAT_WEBP &&
				    df_extension_to_format(sys_path_extension(path_dst)) == DF_IMAGE_FORMAT_WEBP)
				{
					lf_webp_compression compression = {0};
					if (lf_read_webp_compression(df_encoded_image_data(loaded.i), &compression))
					{
						if (compression.lossless)
						{
							encode_params.webp_lossless = true;
						}
						else
						{
							encode_params.webp_quality = df_max_i32(encode_params.webp_quality, compression.quality);
						}
					}
				}

				if (!reencode && jxl_source.count > 0 && dst_format == DF_IMAGE_FORMAT_JXL)
				{
					lf_jxl_compression compression = {0};
					if (lf_read_jxl_compression(df_array_bytes(&jxl_source), df_alloc(), &compression) &&
					    compression.lossless)
					{
						encode_params.jxl_lossless = true;
					}
				}

				if (!reencode && dst_format == DF_IMAGE_FORMAT_AVIF &&
				    df_extension_to_format(sys_path_extension(path_src)) == DF_IMAGE_FORMAT_AVIF &&
				    scan_result->picture.chroma == LF_CHROMA_FORMAT_RGB)
				{
					encode_params.avif_lossless = true;
				}

				df_array save_fallback;
				df_array_init(&save_fallback, sizeof(uint8_t));
				const lf_embedded_metadata source_meta = df_file_scan_result_save_metadata(scan_result, &save_fallback);

				df_array upright_exif;
				df_array_init(&upright_exif, sizeof(uint8_t));
				lf_embedded_metadata upright_meta = {0};

				const dd_orientation edit_orientation = metadata_edits->has_orientation ? metadata_edits->orientation
				                                                                        : DD_ORIENTATION_NONE;
				const bool reset_orientation = source_meta.exif.len != 0 &&
				                               (edit_orientation == DD_ORIENTATION_TOP_LEFT ||
				                                (edit_orientation == DD_ORIENTATION_NONE &&
				                                 scan_result->orientation_applied));

				if (reset_orientation)
				{
					const ld_size temp_dims = {temp_surface->pixels.width, temp_surface->pixels.height};
					upright_meta = upright_save_metadata(&source_meta, temp_dims, &upright_exif);
				}

				const lf_embedded_metadata* carried_meta = reset_orientation ? &upright_meta : &source_meta;
				lf_embedded_metadata rendition_meta = {0};
				if (hdr != NULL && !keeps_hdr && carried_meta->icc.len != 0)
				{
					rendition_meta = *carried_meta;
					rendition_meta.icc = df_bytes_empty();
					carried_meta = &rendition_meta;
				}

				const lf_embedded_metadata encode_meta = *carried_meta;

				lf_embedded_metadata packet_meta = {0};
				df_array packet_xmp;
				df_array_init(&packet_xmp, sizeof(uint8_t));
				const bool encodes_packet = (save_format == DF_IMAGE_FORMAT_JXL || save_format == DF_IMAGE_FORMAT_AVIF);

				if (encodes_packet)
				{
					*temp_file_created = true;
					packet_meta.exif = encode_meta.exif;
					packet_meta.icc = encode_meta.icc;
					dd_error err = {0};
					(void)df_metadata_xmp_encoded_packet(path_src, path_temp, metadata_edits, src_xmp_name, &packet_xmp,
					                                     &err);
					packet_meta.xmp = df_array_bytes(&packet_xmp);
					*staged_with_edit = true;
				}

				const df_encoded_image* saved = NULL;

				if (given_back && !reencode && !params->jxl_lossless && dst_format == DF_IMAGE_FORMAT_JXL &&
				    written_orientation(metadata_edits, &encode_meta, temp_surface) == DD_ORIENTATION_TOP_LEFT)
				{
					df_file_encode_params jpeg_params = encode_params;
					jpeg_params.jpeg_source = df_encoded_image_data(loaded.i);
					const lf_embedded_metadata none = {0};
					const df_encoded_image* bare = df_save_surface(DF_IMAGE_FORMAT_JPEG, temp_surface, &none,
					                                               &jpeg_params, NULL);
					const dd_view_u8 source = df_encoded_image_data(loaded.i);
					df_array encoded;
					df_array_init(&encoded, sizeof(uint8_t));

					if (!df_encoded_image_is_empty(bare))
					{
						dd_arena scratch;
						dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
						dd_arena out_arena;
						dd_arena_init_growable(&out_arena, df_alloc(), bare->len + 4096);
						dd_memory_file mf;
						dd_memory_file_growable(&mf, &out_arena);
						const dd_file_writer writer = dd_memory_file_writer(&mf);
						dd_error err = {0};
						if (lf_carry_jpeg_metadata(source, df_encoded_image_data(bare),
						                           (uint32_t)bare->dimensions.width, (uint32_t)bare->dimensions.height,
						                           df_alloc(), &scratch, &writer, &err) == DD_OK)
						{
							(void)df_array_append(&encoded, dd_memory_file_bytes(&mf));
						}
						dd_arena_free(&out_arena);
						dd_arena_free(&scratch);
					}

					if (encoded.count > 0)
					{
						df_array jpeg;
						df_array_init(&jpeg, sizeof(uint8_t));
						const ld_size surf_dims = {surface_in->pixels.width, surface_in->pixels.height};
						with_edited_gain_map(self, df_array_bytes(&encoded), source, photo_edits, surf_dims,
						                     DRAW_SIMPLE_NONE, &jpeg);
						df_array repacked;
						df_array_init(&repacked, sizeof(uint8_t));
						if (repack_as_jxl(df_array_bytes(&jpeg), path_src, path_dst, metadata_edits, src_xmp_name,
						                  in_sidecar, &repacked) == DD_OK &&
						    repacked.count > 0)
						{
							saved = df_encoded_image_make(df_array_bytes(&repacked), bare->dimensions,
							                              DF_IMAGE_FORMAT_JXL, DD_ORIENTATION_TOP_LEFT);
						}
						df_array_free(&repacked);
						df_array_free(&jpeg);
					}
					df_array_free(&encoded);
					df_encoded_image_release(bare);
				}

				dd_error encode_err = {0};
				if (df_encoded_image_is_empty(saved) && encodes_packet)
				{
					df_encoded_image_release(saved);
					const dd_orientation orientation = written_orientation(metadata_edits, &encode_meta, temp_surface);
					saved = (save_format == DF_IMAGE_FORMAT_AVIF)
					            ? df_save_avif(temp_surface, &packet_meta, &encode_params, orientation, &encode_err)
					            : df_save_jxl(temp_surface, &packet_meta, &encode_params, orientation, &encode_err);
				}
				else if (df_encoded_image_is_empty(saved))
				{
					df_encoded_image_release(saved);
					saved = df_save_surface(save_format, temp_surface, &encode_meta, &encode_params, &encode_err);
				}

				if (jpeg_to_jpeg && !df_encoded_image_is_empty(saved))
				{
					df_array gm_out;
					df_array_init(&gm_out, sizeof(uint8_t));
					const ld_size surf_dims = {surface_in->pixels.width, surface_in->pixels.height};
					with_edited_gain_map(self, df_encoded_image_data(saved), df_encoded_image_data(loaded.i),
					                     photo_edits, surf_dims, DRAW_SIMPLE_NONE, &gm_out);
					const df_encoded_image* next_saved = df_encoded_image_make(df_array_bytes(&gm_out),
					                                                           saved->dimensions, DF_IMAGE_FORMAT_JPEG,
					                                                           saved->orientation);
					df_array_free(&gm_out);
					df_encoded_image_release(saved);
					saved = next_saved;
				}
				else if (save_format == DF_IMAGE_FORMAT_JPEG && encode_params.has_gain_map &&
				         !df_encoded_image_is_empty(saved))
				{
					df_array gm_out;
					df_array_init(&gm_out, sizeof(uint8_t));
					with_gain_map(self, df_encoded_image_data(saved), &encode_params.gain_map, &gm_out);
					const df_encoded_image* next_saved = df_encoded_image_make(df_array_bytes(&gm_out),
					                                                           saved->dimensions, DF_IMAGE_FORMAT_JPEG,
					                                                           saved->orientation);
					df_array_free(&gm_out);
					df_encoded_image_release(saved);
					saved = next_saved;
				}

				if (df_encoded_image_is_empty(saved))
				{
					set_op_error(result, &encode_err, "save failed");
				}
				else
				{
					*temp_file_created = true;
					dd_error err = {0};
					if (!save_blob_to_file(df_encoded_image_data(saved), path_temp, &err))
					{
						set_op_error(result, &err, "save failed");
					}
				}

				df_encoded_image_release(saved);
				df_array_free(&packet_xmp);
				df_array_free(&upright_exif);
				df_array_free(&save_fallback);
				df_gain_map_surface_free(&encode_params.gain_map);
			}

			df_image_release(temp_surface);
			df_image_release(edited);
			df_image_release(surface_in);
		}

		df_array_free(&transformed);
	}

	df_array_free(&jxl_source);
	df_file_load_result_free(&loaded);
}

static void files_update_into(df_files* self, dd_string path_src, dd_string path_dst,
                              const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                              const df_file_encode_params* params, bool create_original, dd_string src_xmp_name,
                              dd_string dst_xmp_name, const df_file_update_publish* publish,
                              bool* live_file_maybe_changed, const struct df_av_edits* av, const df_cancel* cancel,
                              uint32_t cancel_gen, df_file_op_result* result, df_file_update_result* av_report);

typedef struct file_update_scratch
{
	char temp[DF_PATH_CAP];
	char dst_xmp[DF_PATH_CAP];
	char rollback_path[DF_PATH_CAP];
	char message[DF_MESSAGE_CAP];
	df_xmp_update_result xmp;
	df_file_op_result operation;
	df_file_op_result rollback;
} file_update_scratch;

static bool try_lossless_turn(df_files* self, dd_string path_src, dd_string path_dst,
                              const df_metadata_edits* meta_edits, const df_image_edits* img_edits,
                              const df_image_edits* default_photo, const df_file_encode_params* enc_params,
                              bool create_original, dd_string src_xmp_name, dd_string dst_xmp_name,
                              const df_file_update_publish* pub, bool* live_file_maybe_changed,
                              const struct df_av_edits* av, const df_cancel* cancel, uint32_t cancel_gen,
                              df_file_op_result* result, df_file_update_result* av_report, lf_image_format format,
                              df_file_op_result* written)
{
	bool accepted = false;
	df_metadata_edits* turned = (df_metadata_edits*)dd_alloc(df_alloc(), sizeof *turned);
	if (turned != NULL)
	{
		df_metadata_edits_init(turned);
		if (df_metadata_edits_copy(turned, meta_edits) == DD_OK)
		{
			turned->has_orientation = true;
			turned->orientation = (dd_orientation)((int32_t)df_angle_to_transform(
													   (int32_t)llround(df_image_edits_rotation_angle(img_edits))) +
			                                       1);

			if (format == LF_IMAGE_FORMAT_HEIF ||
			    (format == LF_IMAGE_FORMAT_JXL && jxl_takes_orientation(path_src, turned->orientation)))
			{
				files_update_into(self, path_src, path_dst, turned, default_photo, enc_params, create_original,
				                  src_xmp_name, dst_xmp_name, pub, live_file_maybe_changed, av, cancel, cancel_gen,
				                  written, av_report);
				if (df_file_op_result_success(written) || format == LF_IMAGE_FORMAT_HEIF)
				{
					*result = *written;
					accepted = true;
				}
			}
		}
		df_metadata_edits_free(turned);
		dd_free(df_alloc(), turned, sizeof *turned);
	}
	return accepted;
}

static void update_sidecar_only(dd_string path_src, dd_string path_dst, dd_string path_dst_xmp, dd_string path_temp,
                                dd_string src_xmp_name, const df_metadata_edits* meta_edits, df_file_op_result* result,
                                df_xmp_update_result* staged)
{
	char temp_xmp_buf[DF_PATH_CAP];
	const dd_string path_temp_xmp = replace_extension(path_temp, df_cs(".xmp"),
	                                                  dd_slice_of(temp_xmp_buf, sizeof temp_xmp_buf));
	memset(staged, 0, sizeof *staged);
	dd_error err = {0};
	if (df_metadata_xmp_update(path_dst, path_src, meta_edits, src_xmp_name, path_temp_xmp, true, true,
	                           df_string_empty(), staged, &err) != DD_OK)
	{
		(void)sys_path_delete(path_temp_xmp, NULL);
		set_op_error(result, &err, "sidecar update failed");
	}
	else
	{
		replace_file_op_into(path_dst_xmp, df_cs(staged->xmp_path), false, false, NULL, result);
		if (df_file_op_result_failed(result))
		{
			(void)sys_path_delete(path_temp_xmp, NULL);
		}
		sys_file_close(&result->coherent_handle);
	}
}

static void stage_media_update(df_files* self, dd_string path_src, dd_string path_dst, dd_string path_temp,
                               dd_string dst_ext, dd_string src_xmp_name, const df_metadata_edits* meta_edits,
                               const df_image_edits* img_edits, const df_file_encode_params* enc_params,
                               df_file_type_ref mt, const df_file_scan_result* scan_result, bool has_photo_edits,
                               bool path_change, bool reencode, bool in_sidecar, bool create_original,
                               const struct df_av_edits* av, const df_cancel* cancel, uint32_t cancel_gen,
                               bool* temp_file_created, df_file_type_ref* op_type, df_xmp_update_result* xmp_result,
                               df_file_op_result* result, df_file_update_result* av_report)
{
	bool staged_with_edit = false;
	const bool copied_as_is = !has_photo_edits && !df_metadata_edits_has_changes(meta_edits) && av == NULL &&
	                          df_extension_to_format(dst_ext) == DF_IMAGE_FORMAT_JXL;

	if (av != NULL)
	{
		*temp_file_created = true;
		*op_type = mt;
		const df_av_remux_result copied = df_av_remux(path_src, path_temp, av, cancel, cancel_gen);

		if (av_report != NULL)
		{
			av_report->repair_skipped = copied.repairs.skipped;
			av_report->repair_ended_at = copied.repairs.ended_at;
		}

		if (copied.status == DF_AV_REMUX_CANCELLED)
		{
			result->code = DF_FILE_OP_CANCELLED;
		}
		else if (copied.status != DF_AV_REMUX_DONE)
		{
			result->code = DF_FILE_OP_FAILED;
			df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message), df_cs(copied.error));
		}
		else if (df_av_remux_repairs_any(&copied.repairs) && !path_change && !create_original)
		{
			result->code = DF_FILE_OP_FAILED;
			df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message),
			             df_cs("the repaired copy leaves part of the file out, and no backup would keep it"));
			if (av_report != NULL)
			{
				av_report->repair_needs_backup = true;
			}
		}
	}
	else if (has_photo_edits)
	{
		update_photo_stage(self, path_src, path_dst, path_temp, scan_result, meta_edits, img_edits, enc_params,
		                   src_xmp_name, in_sidecar, path_change, reencode, temp_file_created, &staged_with_edit,
		                   result);
	}
	else
	{
		*temp_file_created = true;
		bool handled = false;
		if (!copied_as_is)
		{
			dd_error err = {0};
			if (df_metadata_xmp_stage_update(path_temp, path_src, meta_edits, src_xmp_name, &handled, xmp_result,
			                                 &err) != DD_OK)
			{
				set_op_error(result, &err, "stage update failed");
				handled = true;
			}
			else if (handled)
			{
				staged_with_edit = true;
			}
		}

		if (!handled)
		{
			copy_file_op_into(path_src, path_temp, result);
			if (df_file_op_result_success(result))
			{
				(void)make_file_writable(path_temp);
			}
		}
	}

	if (df_file_op_result_success(result) && !staged_with_edit)
	{
		const bool has_metadata_changes = df_metadata_edits_has_changes(meta_edits);
		char temp_xmp_buf[DF_PATH_CAP];
		const dd_string path_temp_xmp = replace_extension(path_temp, df_cs(".xmp"),
		                                                  dd_slice_of(temp_xmp_buf, sizeof temp_xmp_buf));
		dd_error err = {0};

		if (av != NULL)
		{
			const bool wanted = in_sidecar ? path_change : df_metadata_xmp_can_store_packet(path_temp);
			if (wanted)
			{
				df_array pkt;
				df_array_init(&pkt, sizeof(uint8_t));
				if (df_metadata_xmp_encoded_packet(path_src, path_temp, meta_edits, src_xmp_name, &pkt, &err) ==
				        DD_OK &&
				    pkt.count > 0)
				{
					if (df_metadata_xmp_update(path_temp, path_src, meta_edits, src_xmp_name, path_temp_xmp, true,
					                           in_sidecar, df_string_empty(), xmp_result, &err) != DD_OK)
					{
						set_op_error(result, &err, "metadata update failed");
					}
				}
				df_array_free(&pkt);
			}
		}
		else if ((has_metadata_changes || path_change || has_photo_edits) && !copied_as_is)
		{
			if (df_metadata_xmp_update(path_temp, path_src, meta_edits, src_xmp_name, path_temp_xmp, false, false,
			                           df_string_empty(), xmp_result, &err) != DD_OK)
			{
				set_op_error(result, &err, "metadata update failed");
			}
		}
	}
}

static void move_staged_index(dd_string path_dst, dd_string path_temp, dd_string dst_ext, const df_cancel* cancel,
                              uint32_t cancel_gen, df_file_op_result* result, df_file_op_result* swapped)
{
	char moved_buf[DF_PATH_CAP];
	dd_string path_moved = {0};
	if (create_temp_beside(path_dst, dst_ext, dd_slice_of(moved_buf, sizeof moved_buf), &path_moved) != DD_OK)
	{
		set_op_error(result, NULL, "cannot create temporary file for index move");
	}
	else
	{
		const df_av_index_move moved = df_av_move_index_first(path_temp, path_moved, cancel, cancel_gen);
		if (moved == DF_AV_INDEX_CANCELLED)
		{
			result->code = DF_FILE_OP_CANCELLED;
		}
		else if (moved == DF_AV_INDEX_FAILED)
		{
			result->code = DF_FILE_OP_FAILED;
			df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message),
			             df_cs("the copy's index could not be moved before its media"));
		}
		else if (moved == DF_AV_INDEX_MOVED)
		{
			replace_file_op_into(path_temp, path_moved, false, false, NULL, swapped);
			if (df_file_op_result_failed(swapped))
			{
				*result = *swapped;
			}
			else
			{
				sys_file_close(&swapped->coherent_handle);
			}
		}
		(void)sys_path_delete(path_moved, NULL);
	}
}

static bool prepare_update_rollback(dd_string path_dst, dd_string dst_ext, dd_slice_u8 rollback_buf,
                                    dd_string* path_rollback, df_file_op_result* result,
                                    df_file_op_result* rollback_copy)
{
	if (create_temp_beside(path_dst, dst_ext, rollback_buf, path_rollback) != DD_OK)
	{
		set_op_error(result, NULL, "cannot create rollback copy");
		return false;
	}
	copy_file_op_into(path_dst, *path_rollback, rollback_copy);
	if (df_file_op_result_failed(rollback_copy))
	{
		*result = *rollback_copy;
		return false;
	}
	return true;
}

static void restore_failed_sidecar(dd_string path_dst, dd_string path_rollback, bool rollback_file_created,
                                   bool* rollback_holds_sole_original, df_file_op_result* result,
                                   file_update_scratch* work)
{
	df_file_op_result* const rollback_result = &work->rollback;
	memset(rollback_result, 0, sizeof *rollback_result);
	rollback_result->code = DF_FILE_OP_OK;

	if (rollback_file_created)
	{
		replace_file_op_into(path_dst, path_rollback, false, false, NULL, rollback_result);
		sys_file_close(&rollback_result->coherent_handle);
		*rollback_holds_sole_original = df_file_op_result_failed(rollback_result);

		if (*rollback_holds_sole_original)
		{
			snprintf(work->message, sizeof work->message, "could not restore %.*s; original retained as %.*s",
			         (int)path_dst.len, (const char*)path_dst.p, (int)path_rollback.len, (const char*)path_rollback.p);
			df_log(df_cs("df_files_update_impl"), df_cs(work->message));
		}
	}
	else
	{
		dd_error err = {0};
		if (sys_path_delete(path_dst, &err) != DD_OK)
		{
			set_op_error(rollback_result, &err, "delete failed");
		}
	}

	*result = df_file_op_result_failed(rollback_result) ? *rollback_result : work->operation;
}

static void publish_staged_sidecar(dd_string path_dst, dd_string path_dst_xmp, dd_string path_temp_xmp,
                                   dd_string path_rollback, bool rollback_file_created,
                                   bool* rollback_holds_sole_original, bool create_original,
                                   const df_file_update_publish* pub, df_file_op_result* result,
                                   file_update_scratch* work)
{
	sys_file media_handle = result->coherent_handle;
	result->coherent_handle.native = 0;
	const int64_t media_modified = result->modified;

	df_file_op_result* const xmp_replace = &work->operation;
	if (pub->fail_if_exists)
	{
		move_file_op_into(path_temp_xmp, path_dst_xmp, true, xmp_replace);
	}
	else
	{
		replace_file_op_into(path_dst_xmp, path_temp_xmp, create_original, false, NULL, xmp_replace);
	}

	if (df_file_op_result_failed(xmp_replace))
	{
		sys_file_close(&media_handle);
		restore_failed_sidecar(path_dst, path_rollback, rollback_file_created, rollback_holds_sole_original, result,
		                       work);
	}
	else
	{
		sys_file_close(&xmp_replace->coherent_handle);
		result->coherent_handle = media_handle;
		result->modified = media_modified;
	}
}

static void cleanup_failed_update(dd_string path_temp, bool temp_file_created, df_file_type_ref op_type,
                                  const df_file_op_result* result)
{
	if (df_file_op_result_failed(result))
	{
		if (op_type != NULL)
		{
			df_record_file_op(op_type, DF_FILE_OP_WRITE_FAILED);
		}
		if (temp_file_created)
		{
			(void)make_file_writable(path_temp);
			(void)sys_path_delete(path_temp, NULL);

			char temp_xmp_buf[DF_PATH_CAP];
			const dd_string path_temp_xmp = replace_extension(path_temp, df_cs(".xmp"),
			                                                  dd_slice_of(temp_xmp_buf, sizeof temp_xmp_buf));
			(void)sys_path_delete(path_temp_xmp, NULL);
		}
	}
}

static void update_staged(df_files* self, dd_string path_src, dd_string path_dst, dd_string path_temp,
                          dd_string dst_ext, dd_string path_dst_xmp, dd_string src_xmp_name,
                          const df_metadata_edits* meta_edits, const df_image_edits* img_edits,
                          const df_file_encode_params* enc_params, df_file_type_ref mt, df_file_type_ref op_type,
                          const df_file_scan_result* scan_result, bool has_photo_edits, bool path_change, bool reencode,
                          bool in_sidecar, bool create_original, const df_file_update_publish* pub,
                          const struct df_av_edits* av, const df_cancel* cancel, uint32_t cancel_gen,
                          df_file_op_result* result, df_file_update_result* av_report, file_update_scratch* work)
{
	bool temp_file_created = false;
	bool rollback_file_created = false;
	bool rollback_holds_sole_original = false;
	df_xmp_update_result* const xmp_result = &work->xmp;
	memset(xmp_result, 0, sizeof *xmp_result);
	dd_string path_rollback = {0};

	stage_media_update(self, path_src, path_dst, path_temp, dst_ext, src_xmp_name, meta_edits, img_edits, enc_params,
	                   mt, scan_result, has_photo_edits, path_change, reencode, in_sidecar, create_original, av, cancel,
	                   cancel_gen, &temp_file_created, &op_type, xmp_result, result, av_report);

	if (df_file_op_result_success(result) && av != NULL && (av->index_first || df_av_index_first(path_src)))
	{
		move_staged_index(path_dst, path_temp, dst_ext, cancel, cancel_gen, result, &work->operation);
	}

	if (df_file_op_result_success(result) && temp_file_created)
	{
		const bool destination_existed = path_exists(path_dst);
		if (xmp_result->xmp_path[0] != '\0' && destination_existed)
		{
			rollback_file_created = prepare_update_rollback(path_dst, dst_ext,
			                                                dd_slice_of(work->rollback_path,
			                                                            sizeof work->rollback_path),
			                                                &path_rollback, result, &work->operation);
		}

		if (df_file_op_result_success(result))
		{
			df_files_call_before_update_publish(path_dst);
		}

		if (df_file_op_result_success(result) && pub->source != NULL)
		{
			uint32_t crc = 0;
			if (!df_file_crc32_checked(path_src, cancel, cancel_gen, &crc) || crc != pub->source->crc ||
			    !file_still_matches(path_src, &pub->source->attributes))
			{
				set_op_error(result, NULL, "The source changed or could not be verified. Nothing was saved.");
			}
		}
		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			result->code = DF_FILE_OP_CANCELLED;
		}

		if (df_file_op_result_success(result))
		{
			op_type = mt;
			df_record_file_op(mt, DF_FILE_OP_REPLACE);
			if (pub->fail_if_exists)
			{
				move_file_op_into(path_temp, path_dst, true, result);
				temp_file_created = df_file_op_result_failed(result);
			}
			else
			{
				const bool lossy_repair = !path_change && av_report != NULL &&
				                          (av_report->repair_skipped > 0 || av_report->repair_ended_at >= 0.0);
				replace_file_op_into(path_dst, path_temp, create_original, lossy_repair, pub, result);
			}
		}

		if (df_file_op_result_success(result) && xmp_result->xmp_path[0] != '\0')
		{
			publish_staged_sidecar(path_dst, path_dst_xmp, df_cs(xmp_result->xmp_path), path_rollback,
			                       rollback_file_created, &rollback_holds_sole_original, create_original, pub, result,
			                       work);
		}
	}
	cleanup_failed_update(path_temp, temp_file_created, op_type, result);
	if (!rollback_holds_sole_original && path_rollback.len > 0)
	{
		(void)sys_path_delete(path_rollback, NULL);
	}
}

static void files_update_with_scratch(df_files* self, dd_string path_src, dd_string path_dst,
                                      const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                                      const df_file_encode_params* params, bool create_original, dd_string src_xmp_name,
                                      dd_string dst_xmp_name, const df_file_update_publish* publish,
                                      bool* live_file_maybe_changed, const struct df_av_edits* av,
                                      const df_cancel* cancel, uint32_t cancel_gen, df_file_op_result* result,
                                      df_file_update_result* av_report, file_update_scratch* work)
{
	memset(result, 0, sizeof *result);
	result->code = DF_FILE_OP_OK;
	if (path_dst.len == 0)
	{
		path_dst = path_src;
	}

	static const df_metadata_edits default_meta = {
		.add_tags = {.tags = {.stride = sizeof(dd_string)}},
		.remove_tags = {.tags = {.stride = sizeof(dd_string)}},
		.faces = {.edits = {.stride = sizeof(df_face_name_edit)}},
	};
	const df_metadata_edits* meta_edits = metadata_edits != NULL ? metadata_edits : &default_meta;

	df_image_edits default_photo;
	df_image_edits_init(&default_photo);
	const df_image_edits* img_edits = photo_edits != NULL ? photo_edits : &default_photo;

	const df_file_encode_params default_params = df_file_encode_params_default();
	const df_file_encode_params* enc_params = params != NULL ? params : &default_params;

	const df_file_update_publish default_pub = {0};
	const df_file_update_publish* pub = publish != NULL ? publish : &default_pub;
	if (pub->source != NULL && !file_still_matches(path_src, &pub->source->attributes))
	{
		set_op_error(result, NULL,
		             "The file changed since Edit opened it. Nothing was saved. Reopen the file to review it.");
		return;
	}

	df_file_type_ref op_type = NULL;

	dd_string path_temp = {0};
	const dd_slice_u8 dst_xmp_buf = dd_slice_of(work->dst_xmp, sizeof work->dst_xmp);
	const dd_string path_dst_xmp = (dst_xmp_name.len == 0)
	                                   ? replace_extension(path_dst, df_cs(".xmp"), dst_xmp_buf)
	                                   : combine_path(sys_path_folder(path_dst), dst_xmp_name, dst_xmp_buf);

	const dd_string dst_ext = sys_path_extension(path_dst);
	if (create_temp_beside(path_dst, dst_ext, dd_slice_of(work->temp, sizeof work->temp), &path_temp) != DD_OK)
	{
		set_op_error(result, NULL, "cannot create temporary file");
		return;
	}
	/* Delete the reserved empty file unless a branch writes to it; keeps cleanup logic identical to C++. */
	(void)sys_path_delete(path_temp, NULL);

	bool has_photo_edits = false;
	const df_file_type_ref mt = df_files_file_type_from_name(path_src);
	const bool extension_change = !df_text_ieq(sys_path_extension(path_dst), sys_path_extension(path_src));
	const bool path_change = !dd_string_eq(path_dst, path_src);
	const bool reencode = enc_params->reencode && path_change;

	df_file_scan_result scan_result;
	df_file_scan_result_init(&scan_result);

	bool done = false;

	if (df_file_type_has_trait(mt, DF_FILE_TRAIT_BITMAP) &&
	    (extension_change || reencode || !df_image_edits_is_empty(img_edits)))
	{
		sys_open_mode mode = {0};
		mode.access = SYS_ACCESS_READ;
		mode.disposition = SYS_OPEN_EXISTING;
		mode.share = SYS_SHARE_ALL;
		sys_file f = {0};
		dd_error err = {0};
		if (sys_file_open(path_src, mode, &f, &err) == DD_OK)
		{
			const dd_file_reader reader = sys_file_reader(&f);
			scan_result = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);
			sys_file_close(&f);
			has_photo_edits = df_image_edits_has_changes(img_edits, df_file_scan_result_dimensions(&scan_result)) ||
			                  extension_change || reencode;
		}
		else
		{
			result->code = DF_FILE_OP_FAILED;
			df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message),
			             df_cs("the file could not be opened for reading"));
			done = true;
		}
	}

	if (!done && has_photo_edits && !path_change && scan_result.animated)
	{
		result->code = DF_FILE_OP_FAILED;
		df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message),
		             df_cs("it is an animation, and its picture written back would keep only the first frame"));
		done = true;
	}

	if (!done && !path_change && !has_photo_edits && !df_metadata_edits_has_changes(meta_edits) && av == NULL)
	{
		done = true;
	}

	if (!done && has_photo_edits && !path_change && av == NULL && !reencode &&
	    is_quarter_turn(img_edits, df_file_scan_result_dimensions(&scan_result)))
	{
		done = try_lossless_turn(self, path_src, path_dst, meta_edits, img_edits, &default_photo, enc_params,
		                         create_original, src_xmp_name, dst_xmp_name, pub, live_file_maybe_changed, av, cancel,
		                         cancel_gen, result, av_report, scan_result.format, &work->operation);
	}

	const bool in_sidecar = !done ? df_metadata_xmp_sidecar_holds_metadata(path_src, src_xmp_name) : false;

	if (!done)
	{
		const bool may_patch = pub->source == NULL && !path_change && !has_photo_edits && !create_original &&
		                       !in_sidecar && av == NULL && df_file_type_has_trait(mt, DF_FILE_TRAIT_IN_PLACE_METADATA);

		if (may_patch)
		{
			op_type = mt;
			bool patched = false;
			sys_file_info before_attempt = {0};
			(void)sys_path_info(path_dst, &before_attempt, NULL);
			dd_error err = {0};
			dd_status st = df_metadata_xmp_patch(path_dst, meta_edits, src_xmp_name, &patched, &err);

			if (st != DD_OK)
			{
				sys_file_info after_attempt = {0};
				(void)sys_path_info(path_dst, &after_attempt, NULL);

				if (after_attempt.modified != before_attempt.modified || after_attempt.size != before_attempt.size)
				{
					if (live_file_maybe_changed != NULL)
					{
						*live_file_maybe_changed = true;
					}
					set_op_error(result, &err, "in-place patch failed");
					done = true;
				}
				else if (!wait_for_unlocked_write(path_dst))
				{
					set_op_error(result, &err, "in-place patch failed");
					done = true;
				}
				else
				{
					if (live_file_maybe_changed != NULL)
					{
						*live_file_maybe_changed = true;
					}
					st = df_metadata_xmp_patch(path_dst, meta_edits, src_xmp_name, &patched, &err);
					if (st != DD_OK)
					{
						set_op_error(result, &err, "in-place patch failed");
						done = true;
					}
				}
			}

			if (!done && patched)
			{
				df_record_file_op(mt, DF_FILE_OP_PATCH_IN_PLACE);
				done = true;
			}
		}
	}

	if (!done)
	{
		const bool sidecar_only = pub->source == NULL && !path_change && !has_photo_edits && !create_original &&
		                          in_sidecar && av == NULL;
		if (sidecar_only)
		{
			op_type = mt;
			df_record_file_op(mt, DF_FILE_OP_SIDECAR);

			update_sidecar_only(path_src, path_dst, path_dst_xmp, path_temp, src_xmp_name, meta_edits, result,
			                    &work->xmp);
			done = true;
		}
	}

	if (!done)
	{
		update_staged(self, path_src, path_dst, path_temp, dst_ext, path_dst_xmp, src_xmp_name, meta_edits, img_edits,
		              enc_params, mt, op_type, &scan_result, has_photo_edits, path_change, reencode, in_sidecar,
		              create_original, pub, av, cancel, cancel_gen, result, av_report, work);
	}
	else
	{
		cleanup_failed_update(path_temp, false, op_type, result);
	}

	df_file_scan_result_free(&scan_result);
}

static void files_update_into(df_files* self, dd_string path_src, dd_string path_dst,
                              const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                              const df_file_encode_params* params, bool create_original, dd_string src_xmp_name,
                              dd_string dst_xmp_name, const df_file_update_publish* publish,
                              bool* live_file_maybe_changed, const struct df_av_edits* av, const df_cancel* cancel,
                              uint32_t cancel_gen, df_file_op_result* result, df_file_update_result* av_report)
{
	const dd_allocator* alloc = df_alloc();
	file_update_scratch* const work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		memset(result, 0, sizeof *result);
		set_op_error(result, NULL, "no memory for the file update workspace");
		return;
	}
	files_update_with_scratch(self, path_src, path_dst, metadata_edits, photo_edits, params, create_original,
	                          src_xmp_name, dst_xmp_name, publish, live_file_maybe_changed, av, cancel, cancel_gen,
	                          result, av_report, work);
	dd_free(alloc, work, sizeof *work);
}

df_file_op_result df_files_update_impl(df_files* self, dd_string path_src, dd_string path_dst,
                                       const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                                       const df_file_encode_params* params, bool create_original,
                                       dd_string src_xmp_name, dd_string dst_xmp_name,
                                       const df_file_update_publish* publish, bool* live_file_maybe_changed,
                                       const struct df_av_edits* av, const df_cancel* cancel, uint32_t cancel_gen,
                                       df_file_update_result* av_report)
{
	df_file_op_result result;
	files_update_into(self, path_src, path_dst, metadata_edits, photo_edits, params, create_original, src_xmp_name,
	                  dst_xmp_name, publish, live_file_maybe_changed, av, cancel, cancel_gen, &result, av_report);
	return result;
}

df_file_update_result df_files_update(df_files* self, dd_string path_src, dd_string path_dst,
                                      const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                                      const df_file_encode_params* params, bool create_original, dd_string src_xmp_name,
                                      dd_string dst_xmp_name, const df_rescan_spec* rescan,
                                      const df_file_update_publish* publish)
{
	df_file_update_result result;
	df_file_update_result_init(&result);
	bool live_file_maybe_changed = false;
	files_update_into(self, path_src, path_dst, metadata_edits, photo_edits, params, create_original, src_xmp_name,
	                  dst_xmp_name, publish, &live_file_maybe_changed, NULL, publish != NULL ? publish->cancel : NULL,
	                  publish != NULL ? publish->cancel_gen : 0, &result.op, NULL);
	df_files_finish_update(self, &result, live_file_maybe_changed, path_dst, dst_xmp_name, rescan);
	return result;
}

df_file_update_result df_files_update_in_place(df_files* self, dd_string path, const df_metadata_edits* metadata_edits,
                                               const df_image_edits* photo_edits, const df_file_encode_params* params,
                                               bool create_original, dd_string xmp_name, const df_rescan_spec* rescan)
{
	return df_files_update(self, path, path, metadata_edits, photo_edits, params, create_original, xmp_name, xmp_name,
	                       rescan, NULL);
}

df_file_update_result df_files_update_av(df_files* self, dd_string path_src, dd_string path_dst,
                                         const struct df_av_edits* edits, const df_metadata_edits* carried,
                                         bool create_original, dd_string src_xmp_name, dd_string dst_xmp_name,
                                         const df_rescan_spec* rescan, const df_file_update_publish* publish)
{
	df_file_update_result result;
	df_file_update_result_init(&result);
	bool live_file_maybe_changed = false;
	files_update_into(self, path_src, path_dst, carried, NULL, NULL, create_original, src_xmp_name, dst_xmp_name,
	                  publish, &live_file_maybe_changed, edits, publish != NULL ? publish->cancel : NULL,
	                  publish != NULL ? publish->cancel_gen : 0, &result.op, &result);
	df_files_finish_update(self, &result, live_file_maybe_changed, path_dst, dst_xmp_name, rescan);
	return result;
}

void df_files_finish_update(df_files* self, df_file_update_result* result, bool live_file_maybe_changed,
                            dd_string path_dst, dd_string dst_xmp_name, const df_rescan_spec* rescan)
{
	result->live_file_maybe_changed = df_file_op_result_failed(&result->op) && live_file_maybe_changed;
	result->staged = (result->op.coherent_handle.native != 0);

	sys_file handle = result->op.coherent_handle;
	result->op.coherent_handle.native = 0;

	if (df_file_op_result_success(&result->op) && rescan != NULL && rescan->wanted && rescan->file_type != NULL)
	{
		char sidecar_buf[DF_NAME_CAP];
		dd_string xmp_sidecar = df_cs(rescan->xmp_sidecar);

		if (xmp_sidecar.len == 0)
		{
			char xmp_buf[DF_PATH_CAP];
			const dd_string path_xmp = (dst_xmp_name.len == 0) ? replace_extension(path_dst, df_cs(".xmp"),
			                                                                       dd_slice_of(xmp_buf, sizeof xmp_buf))
			                                                   : combine_path(sys_path_folder(path_dst), dst_xmp_name,
			                                                                  dd_slice_of(xmp_buf, sizeof xmp_buf));
			if (path_exists(path_xmp))
			{
				xmp_sidecar = df_path_copy(dd_slice_of(sidecar_buf, sizeof sidecar_buf), sys_path_file_name(path_xmp));
			}
		}

		result->coherent = (handle.native != 0);
		if (handle.native != 0)
		{
			result->scan = df_files_scan_open_file(self, &handle, path_dst, rescan->load_thumbnail, rescan->file_type,
			                                       xmp_sidecar, rescan->max_thumb_size, rescan->intent,
			                                       rescan->want_image);
		}
		else
		{
			result->scan = df_files_scan_file(self, path_dst, rescan->load_thumbnail, rescan->file_type, xmp_sidecar,
			                                  rescan->max_thumb_size, rescan->intent, rescan->want_image);
		}
		result->scanned = result->scan.success;

		if (result->scanned && rescan->want_image && df_encoded_image_is_valid(result->scan.full_image))
		{
			result->loaded.success = true;
			result->loaded.i = df_encoded_image_retain(result->scan.full_image);
		}
	}

	if (df_file_op_result_success(&result->op) && rescan != NULL && rescan->want_handle)
	{
		result->display_handle = handle;
	}
	else
	{
		sys_file_close(&handle);
	}
}

/* ---- Archive listing ----------------------------------------------------------------------------------------- */

static int64_t archive_entry_modified(struct archive_entry* entry)
{
	const bool has_mtime = (archive_entry_mtime_is_set(entry) != 0);
	if (!has_mtime && archive_entry_ctime_is_set(entry) == 0)
	{
		return 0;
	}
	const int64_t seconds = (int64_t)(has_mtime ? archive_entry_mtime(entry) : archive_entry_ctime(entry));
	const int64_t nanos = (int64_t)(has_mtime ? archive_entry_mtime_nsec(entry) : archive_entry_ctime_nsec(entry));
	const uint64_t ticks = TXT_DATE_INTERVALS_PER_SECOND;
	const int64_t epoch_seconds = (int64_t)(TXT_DATE_OFFSET_1970 / ticks);
	if (nanos < 0 || nanos >= 1000000000 || seconds < -epoch_seconds ||
	    seconds > (int64_t)((UINT64_MAX - 9999999) / ticks) - epoch_seconds)
	{
		df_log_once(df_cs("archive_entry_modified"), df_cs("Archive timestamp is outside the supported range"));
		return 0;
	}
	return (int64_t)((uint64_t)(seconds + epoch_seconds) * ticks + (uint64_t)nanos / 100);
}

/* Libarchive supplies names and times but not packed sizes. Walk the ZIP directory alongside it,
   checking the local header's position as well as the name and size: order can differ, even for
   duplicate names. Never infer the packed size from stream positions (headers and padding count). */
static bool zip_preview_matches(const mz_zip_file* file, dd_string name, int64_t size, int64_t previous, int64_t data,
                                int64_t directory)
{
	if (file == NULL || file->disk_number != 0 || file->disk_offset < previous || file->disk_offset > data ||
	    data > directory || file->compressed_size < 0 || file->compressed_size > directory - data ||
	    (file->compressed_size == 0 && size != 0) || file->uncompressed_size != size || file->filename == NULL ||
	    file->filename_size != name.len || memcmp(file->filename, name.p, name.len) != 0)
	{
		return false;
	}
	const int64_t header = data - file->disk_offset;
	const int64_t minimum = 30 + file->filename_size;
	return header >= minimum && header <= minimum + UINT16_MAX;
}

dd_status df_files_list_archive(dd_string zip_file_path, df_array* out)
{
	char path_cstr[DF_PATH_CAP];
	if (df_path_copy(dd_slice_of(path_cstr, sizeof path_cstr), zip_file_path).len != zip_file_path.len)
	{
		return DD_TOO_LARGE;
	}

	struct archive* a = archive_read_new();
	if (a == NULL)
	{
		return DD_NO_MEMORY;
	}

	archive_read_support_filter_all(a);
	archive_read_support_format_all(a);

	dd_status result = DD_IO;
	if (archive_read_open_filename(a, path_cstr, 10240) == ARCHIVE_OK)
	{
		result = DD_LIMIT;
		struct archive_entry* entry = NULL;
		unzFile zip = NULL;
		int64_t directory = 0;
		int64_t previous = 0;
		for (size_t examined = 0; examined < DF_MAX_ARCHIVE_ENTRIES; ++examined)
		{
			const int status = archive_read_next_header(a, &entry);
			if (status == ARCHIVE_EOF)
			{
				result = DD_OK;
				break;
			}
			if (status != ARCHIVE_OK)
			{
				const char* error = archive_error_string(a);
				df_log_once(df_cs("df_files_list_archive"), df_cs(error != NULL ? error : "Cannot read archive entry"));
				if (status != ARCHIVE_WARN)
				{
					result = DD_MALFORMED;
					break;
				}
			}
			if (entry == NULL)
			{
				df_log_once(df_cs("df_files_list_archive"), df_cs("Archive reader returned no entry"));
				result = DD_MALFORMED;
				break;
			}

			mz_zip_file* packed = NULL;
			if (examined == 0 && archive_format(a) == ARCHIVE_FORMAT_ZIP && archive_filter_count(a) == 1)
			{
				zip = unzOpen2_64(path_cstr, NULL);
			}
			if (zip != NULL)
			{
				const int next = examined == 0 ? unzGoToFirstFile(zip) : unzGoToNextFile(zip);
				if (next != UNZ_OK || mz_zip_entry_get_info(unzGetHandle_MZ(zip), &packed) != MZ_OK)
				{
					unzClose(zip);
					zip = NULL;
				}
				else if (examined == 0)
				{
					directory = mz_zip_get_entry(unzGetHandle_MZ(zip));
				}
			}
			const int64_t data = zip != NULL ? archive_filter_bytes(a, 0) : 0;
			const int64_t lower = previous;
			previous = data;
			const char* pathname = archive_entry_pathname_utf8(entry);
			if (pathname == NULL)
			{
				continue;
			}

			df_archive_item* item = (df_archive_item*)df_array_push(out);
			if (item == NULL)
			{
				result = DD_NO_MEMORY;
				break;
			}
			item->key = out->count;
			item->ui_state = 0;
			df_text_copy(dd_slice_of(item->filename, sizeof item->filename), df_cs(pathname));
			const int64_t entry_size = (int64_t)archive_entry_size(entry);
			item->uncompressed_size = entry_size > 0 ? (uint64_t)entry_size : 0;
			if (archive_entry_size_is_set(entry) != 0 && entry_size >= 0 && lower >= 0 &&
			    zip_preview_matches(packed, df_cs(pathname), entry_size, lower, data, directory))
			{
				df_zip_set_compressed_size(item, (uint64_t)packed->compressed_size);
			}
			item->modified = archive_entry_modified(entry);
			item->modified_seconds = item->modified / 10000000 - 11644473600LL;
		}
		if (zip != NULL)
		{
			unzClose(zip);
		}
		archive_read_close(a);
	}

	archive_read_free(a);
	return result;
}

/* ---- Language matching & FFmpeg metadata parsing ------------------------------------------------------------- */

bool df_language_matches_ui(dd_string iso639, dd_string ui_language)
{
	if (ui_language.len == 0)
	{
		return false;
	}

	typedef struct lang_map
	{
		dd_string ui2;
		dd_string iso3;
	} lang_map;

	static const lang_map map[] = {
		// clang-format off
		{DD_STR("en"), DD_STR("eng")}, {DD_STR("de"), DD_STR("deu")}, {DD_STR("de"), DD_STR("ger")},
		{DD_STR("cs"), DD_STR("ces")}, {DD_STR("cs"), DD_STR("cze")}, {DD_STR("es"), DD_STR("spa")},
		{DD_STR("fr"), DD_STR("fra")}, {DD_STR("fr"), DD_STR("fre")}, {DD_STR("it"), DD_STR("ita")},
		{DD_STR("ja"), DD_STR("jpn")}, {DD_STR("ko"), DD_STR("kor")}, {DD_STR("pl"), DD_STR("pol")},
		{DD_STR("pt"), DD_STR("por")}, {DD_STR("ru"), DD_STR("rus")}, {DD_STR("tr"), DD_STR("tur")},
		{DD_STR("uk"), DD_STR("ukr")}, {DD_STR("zh"), DD_STR("zho")}, {DD_STR("zh"), DD_STR("chi")},
		{DD_STR("nl"), DD_STR("nld")}, {DD_STR("nl"), DD_STR("dut")}, {DD_STR("br"), DD_STR("bre")},
		{DD_STR("lv"), DD_STR("lav")}, {DD_STR("sr"), DD_STR("srp")}, {DD_STR("sr"), DD_STR("scc")},
		// clang-format on
	};

	for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i)
	{
		if (df_text_ieq(ui_language, map[i].ui2) && df_text_ieq(iso639, map[i].iso3))
		{
			return true;
		}
	}
	return false;
}

static bool comment_key_matches_ui_language(dd_string key, dd_string ui_lang)
{
	const dd_string prefix = df_cs("comment-");
	if (key.len != prefix.len + 3)
	{
		return false;
	}
	return df_language_matches_ui(dd_string_make(key.p + prefix.len, 3), ui_lang);
}

static void split_language_suffix(dd_string key, dd_string* out_base, dd_string* out_lang)
{
	const size_t code_size = 3;
	if (key.len <= code_size + 1 || key.p[key.len - code_size - 1] != '-')
	{
		*out_base = key;
		*out_lang = df_string_empty();
		return;
	}

	const dd_string code = dd_string_make(key.p + key.len - code_size, code_size);
	for (size_t i = 0; i < code_size; ++i)
	{
		const uint8_t c = code.p[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
		{
			*out_base = key;
			*out_lang = df_string_empty();
			return;
		}
	}

	*out_base = dd_string_make(key.p, key.len - code_size - 1);
	*out_lang = code;
}

static df_interned strip_and_intern(dd_string s)
{
	return df_interned_of(txt_str_trim(s));
}

static bool starts_with_nocase(dd_string s, dd_string prefix)
{
	if (s.len < prefix.len)
	{
		return false;
	}
	return df_text_ieq(dd_string_make(s.p, prefix.len), prefix);
}

static bool ends_with_nocase(dd_string s, dd_string suffix)
{
	if (s.len < suffix.len)
	{
		return false;
	}
	return df_text_ieq(dd_string_make(s.p + s.len - suffix.len, suffix.len), suffix);
}

static bool is_all_digits(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] < '0' || s.p[i] > '9')
		{
			return false;
		}
	}
	return true;
}

static int64_t parse_date_from_text(dd_string text)
{
	const txt_date d = txt_date_from_text(text, df_words());
	return (int64_t)d.intervals;
}

static void parse_metadata_ffmpeg_kv(const df_file_scan_result* scan, df_item_metadata* result,
                                     df_item_details* details, df_array* out_keywords, df_array* out_windows_categories,
                                     df_gps* out_gps)
{
	const dd_string ui_lang = df_cs(df_setting()->language);
	int32_t comment_priority = 0;

	typedef struct text_key
	{
		dd_string key;
		size_t offset;
		size_t group;
		bool in_details;
	} text_key;

	static const text_key text_keys[] = {
		{DD_STR("album"), offsetof(df_item_details, album), 0, true},
		{DD_STR("album_artist"), offsetof(df_item_details, album_artist), 1, true},
		{DD_STR("artist"), offsetof(df_item_details, artist), 2, true},
		{DD_STR("composer"), offsetof(df_item_details, composer), 3, true},
		{DD_STR("copyright"), offsetof(df_item_details, copyright_notice), 4, true},
		{DD_STR("description"), offsetof(df_item_metadata, description), 5, false},
		{DD_STR("encoder"), offsetof(df_item_details, encoder), 6, true},
		{DD_STR("encoded_by"), offsetof(df_item_details, encoder), 6, true},
		{DD_STR("game"), offsetof(df_item_details, game), 7, true},
		{DD_STR("genre"), offsetof(df_item_details, genre), 8, true},
		{DD_STR("performer"), offsetof(df_item_details, performer), 9, true},
		{DD_STR("publisher"), offsetof(df_item_details, publisher), 10, true},
		{DD_STR("show"), offsetof(df_item_details, show), 11, true},
		{DD_STR("programme"), offsetof(df_item_details, show), 11, true},
		{DD_STR("synopsis"), offsetof(df_item_details, synopsis), 12, true},
		{DD_STR("system"), offsetof(df_item_details, system), 13, true},
		{DD_STR("title"), offsetof(df_item_metadata, title), 14, false},
	};

	int32_t text_priority[15] = {0};

	for (size_t i = 0; i < scan->ffmpeg_metadata.items.count; ++i)
	{
		const df_metadata_kv* kv = (const df_metadata_kv*)df_array_at(&scan->ffmpeg_metadata.items, i);
		dd_string base_key = {0};
		dd_string language = {0};
		split_language_suffix(kv->key, &base_key, &language);

		bool matched_text = false;
		for (size_t k = 0; k < sizeof text_keys / sizeof text_keys[0]; ++k)
		{
			if (df_text_ieq(base_key, text_keys[k].key))
			{
				const int32_t priority = language.len == 0 ? 3 : (df_language_matches_ui(language, ui_lang) ? 2 : 1);
				if (priority >= text_priority[text_keys[k].group])
				{
					text_priority[text_keys[k].group] = priority;
					df_interned* field = (df_interned*)((text_keys[k].in_details ? (uint8_t*)details
					                                                             : (uint8_t*)result) +
					                                    text_keys[k].offset);
					*field = strip_and_intern(kv->value);
				}
				matched_text = true;
				break;
			}
		}
		if (matched_text)
		{
			continue;
		}

		if (df_text_ieq(kv->key, df_cs("comment")) || starts_with_nocase(kv->key, df_cs("comment-")) ||
		    df_text_ieq(base_key, df_cs("comment")))
		{
			const int32_t priority = df_text_ieq(kv->key, df_cs("comment"))
			                             ? 3
			                             : (comment_key_matches_ui_language(kv->key, ui_lang) ? 2 : 1);
			if (priority > comment_priority)
			{
				comment_priority = priority;
				details->comment = strip_and_intern(kv->value);
			}
		}
		else if (df_text_ieq(kv->key, df_cs("creation_time")) || df_text_ieq(kv->key, df_cs("date")) ||
		         df_text_ieq(kv->key, df_cs("com.apple.quicktime.creationdate")))
		{
			if (kv->value.len == 4 || ends_with_nocase(kv->value, df_cs("00-00")))
			{
				int64_t year = 0;
				if (parse_i64(kv->value, &year) && year > 1800 && year < 2100)
				{
					result->year = (uint16_t)year;
				}
			}
			else
			{
				const int64_t instant = parse_date_from_text(kv->value);
				if (df_date_is_valid(instant))
				{
					df_date_pack_add_utc(&result->dates, DF_DATE_SOURCE_CONTAINER_CREATED, instant);
					const txt_day day = txt_date_to_day((txt_date){(uint64_t)instant});
					if (day.year > 0 && day.year <= UINT16_MAX)
					{
						result->year = (uint16_t)day.year;
					}
				}
			}
		}
		else if (df_text_ieq(kv->key, df_cs("date-eng")) || df_text_ieq(kv->key, df_cs("Rip date")))
		{
			const int64_t instant = parse_date_from_text(kv->value);
			if (df_date_is_valid(instant))
			{
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_RIP_DATE, instant, DF_DATE_PACK_NO_OFFSET);
			}
		}
		else if (df_text_ieq(kv->key, df_cs("TDOR")) || df_text_ieq(kv->key, df_cs("TORY")) ||
		         df_text_ieq(kv->key, df_cs("originalyear")) || df_text_ieq(kv->key, df_cs("original_year")))
		{
			const int64_t instant = parse_date_from_text(kv->value);
			if (df_date_is_valid(instant))
			{
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE, instant, DF_DATE_PACK_NO_OFFSET);
			}
			else if (kv->value.len == 4 && is_all_digits(kv->value))
			{
				int64_t year = 0;
				if (parse_i64(kv->value, &year) && year > 1800 && year < 2100)
				{
					const txt_date d = txt_date_from_day((txt_day){(int32_t)year, 1, 1, 0, 0, 0});
					df_date_pack_add(&result->dates, DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE, (int64_t)d.intervals,
					                 DF_DATE_PACK_NO_OFFSET);
				}
			}
		}
		else if (df_text_ieq(kv->key, df_cs("maker")) || df_text_ieq(kv->key, df_cs("make")) ||
		         df_text_ieq(kv->key, df_cs("com.apple.quicktime.make")))
		{
			result->camera_manufacturer = strip_and_intern(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("model")) || df_text_ieq(kv->key, df_cs("com.apple.quicktime.model")) ||
		         df_text_ieq(kv->key, df_cs("model-eng")))
		{
			result->camera_model = strip_and_intern(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("year")))
		{
			int64_t y = 0;
			if (parse_i64(kv->value, &y) && y >= 0 && y <= UINT16_MAX)
			{
				result->year = (uint16_t)y;
			}
		}
		else if (df_text_ieq(kv->key, df_cs("disk")) || df_text_ieq(kv->key, df_cs("disc")))
		{
			details->disk = df_xy16_parse(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("track")))
		{
			details->track = df_xy16_parse(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("variant_bitrate")))
		{
			details->bitrate = strip_and_intern(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("episode_sort")))
		{
			details->episode = df_xy16_parse(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("season_number")))
		{
			int64_t s = 0;
			if (parse_i64(kv->value, &s) && s >= 0 && s <= UINT16_MAX)
			{
				details->season = (uint16_t)s;
			}
		}
		else if (df_text_ieq(kv->key, df_cs("song")) && df_interned_text(result->title).len == 0)
		{
			result->title = strip_and_intern(kv->value);
		}
		else if (df_text_ieq(kv->key, df_cs("rating")))
		{
			int64_t r = 0;
			if (parse_i64(kv->value, &r))
			{
				result->rating = (int16_t)df_clamp_i32((int32_t)r, 0, 5);
			}
		}
		else if (df_text_ieq(kv->key, df_cs("WM/SharedUserRating")))
		{
			int64_t r = 0;
			if (parse_i64(kv->value, &r) && r > 0)
			{
				result->rating = (r <= 12) ? 1 : (r <= 37) ? 2 : (r <= 62) ? 3 : (r <= 87) ? 4 : 5;
			}
		}
		else if (df_text_ieq(kv->key, df_cs("keywords")))
		{
			df_tag_set ts;
			df_tag_set_init(&ts);
			if (df_tag_set_parse(&ts, kv->value) == DD_OK)
			{
				for (size_t t = 0; t < df_tag_set_size(&ts); ++t)
				{
					dd_string* dst = (dd_string*)df_array_push(out_keywords);
					if (dst != NULL)
					{
						*dst = df_tag_set_at(&ts, t);
					}
				}
			}
			df_tag_set_free(&ts);
		}
		else if (df_text_ieq(kv->key, df_cs("WM/Category")))
		{
			size_t pos = 0;
			while (pos < kv->value.len)
			{
				size_t end = pos;
				while (end < kv->value.len && kv->value.p[end] != ';')
				{
					++end;
				}
				const dd_string part = txt_str_trim(dd_string_make(kv->value.p + pos, end - pos));
				if (part.len > 0)
				{
					dd_string* dst = (dd_string*)df_array_push(out_windows_categories);
					if (dst != NULL)
					{
						*dst = df_intern(part);
					}
				}
				pos = end + 1;
			}
		}
		else if (df_text_ieq(kv->key, df_cs("location-eng")) || df_text_ieq(kv->key, df_cs("location")) ||
		         df_text_ieq(kv->key, df_cs("com.apple.quicktime.location.ISO6709")))
		{
			const df_split_location_result loc = df_split_location(kv->value);
			if (loc.success)
			{
				*out_gps = df_gps_make(loc.x, loc.y);
			}
		}
	}
}

/* ---- df_file_scan_result views & properties ------------------------------------------------------------------ */

dd_view_u8 df_file_scan_result_exif_bytes(const df_file_scan_result* r)
{
	return r->still != NULL ? lf_scan_parts_bytes(r->still, LF_PART_EXIF) : df_bytes_empty();
}

dd_view_u8 df_file_scan_result_iptc_bytes(const df_file_scan_result* r)
{
	return r->still != NULL ? lf_scan_parts_bytes(r->still, LF_PART_IPTC) : df_bytes_empty();
}

dd_view_u8 df_file_scan_result_xmp_bytes(const df_file_scan_result* r)
{
	if (r->has_xmp_packet)
	{
		return df_array_bytes(&r->xmp_packet);
	}
	return r->still != NULL ? lf_scan_parts_bytes(r->still, LF_PART_XMP) : df_bytes_empty();
}

dd_view_u8 df_file_scan_result_icc_bytes(const df_file_scan_result* r)
{
	return r->still != NULL ? lf_scan_parts_bytes(r->still, LF_PART_ICC) : df_bytes_empty();
}

dd_view_u8 df_file_scan_result_photoshop_bytes(const df_file_scan_result* r)
{
	return r->still != NULL ? lf_scan_parts_bytes(r->still, LF_PART_PHOTOSHOP) : df_bytes_empty();
}

const lf_exif_data* df_file_scan_result_tiff_metadata(const df_file_scan_result* r)
{
	return (r->still != NULL && (r->still->record.flags & LF_SCAN_TIFF_METADATA) != 0) ? &r->still->tiff_metadata
	                                                                                   : NULL;
}

lf_embedded_metadata df_file_scan_result_save_metadata(const df_file_scan_result* r, df_array* fallback)
{
	const dd_view_u8 exif = df_file_scan_result_exif_bytes(r);
	const dd_view_u8 iptc = df_file_scan_result_iptc_bytes(r);
	const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(r);
	const dd_view_u8 icc = df_file_scan_result_icc_bytes(r);
	lf_embedded_metadata result = {0};

	if (exif.len == 0 && iptc.len == 0 && xmp.len == 0)
	{
		df_item_metadata props;
		df_file_scan_result_to_props(r, &props);
		dd_error err = {0};
		(void)df_metadata_exif_make(&props, fallback, &err);
		result.exif = df_array_bytes(fallback);
		result.icc = icc;
		return result;
	}

	result.exif = exif;
	result.iptc = iptc;
	result.xmp = xmp;
	result.icc = icc;
	result.photoshop = df_file_scan_result_photoshop_bytes(r);
	return result;
}

static df_date_source date_source_of(lf_date_source source)
{
	switch (source)
	{
	case LF_DATE_SOURCE_EXIF_ORIGINAL: return DF_DATE_SOURCE_EXIF_ORIGINAL;
	case LF_DATE_SOURCE_EXIF_DIGITIZED: return DF_DATE_SOURCE_EXIF_DIGITIZED;
	case LF_DATE_SOURCE_EXIF_MODIFIED: return DF_DATE_SOURCE_EXIF_DATETIME;
	case LF_DATE_SOURCE_EXIF_GPS: return DF_DATE_SOURCE_GPS_STAMP;
	case LF_DATE_SOURCE_IPTC_CREATED: return DF_DATE_SOURCE_IPTC_CREATED;
	case LF_DATE_SOURCE_IPTC_DIGITIZED: return DF_DATE_SOURCE_IPTC_DIGITAL_CREATED;
	case LF_DATE_SOURCE_XMP_PHOTOSHOP_CREATED: return DF_DATE_SOURCE_PHOTOSHOP_CREATED;
	case LF_DATE_SOURCE_XMP_CREATE: return DF_DATE_SOURCE_XMP_CREATE;
	case LF_DATE_SOURCE_XMP_MODIFY: return DF_DATE_SOURCE_XMP_MODIFY;
	case LF_DATE_SOURCE_XMP_EXIF_DIGITIZED: return DF_DATE_SOURCE_XMP_EXIF_DIGITIZED;
	case LF_DATE_SOURCE_XMP_EXIF_ORIGINAL: return DF_DATE_SOURCE_XMP_EXIF_ORIGINAL;
	}
	return DF_DATE_SOURCE_NONE;
}

static df_panorama_projection panorama_of(lf_panorama_projection projection)
{
	switch (projection)
	{
	case LF_PANORAMA_PROJECTION_UNSPECIFIED: return DF_PANORAMA_UNSPECIFIED;
	case LF_PANORAMA_PROJECTION_EQUIRECTANGULAR: return DF_PANORAMA_EQUIRECTANGULAR;
	case LF_PANORAMA_PROJECTION_CYLINDRICAL: return DF_PANORAMA_CYLINDRICAL;
	case LF_PANORAMA_PROJECTION_NONE: return DF_PANORAMA_NONE;
	}
	return DF_PANORAMA_NONE;
}

static int64_t to_sys_date(const lf_date* d)
{
	if (!lf_date_valid(d) || d->month == 0)
	{
		return 0;
	}
	const txt_date td = txt_date_from_day(
		(txt_day){d->year, d->month, d->day == 0 ? 1 : d->day, d->hour, d->minute, d->second});
	if (td.intervals == 0)
	{
		return 0;
	}
	/* The wall clock to the 100 ns: a SubSecTime's fraction, as the file states it. */
	return (int64_t)td.intervals + (int64_t)(d->nanoseconds > 0 ? d->nanoseconds / 100 : 0);
}

static void add_dated(df_item_metadata* md, const lf_dated* d)
{
	const df_date_source source = date_source_of((lf_date_source)d->source);
	const int64_t instant = to_sys_date(&d->when);
	if (source == DF_DATE_SOURCE_NONE || !df_date_is_valid(instant))
	{
		return;
	}
	switch ((lf_time_zone)d->when.zone)
	{
	case LF_TIME_ZONE_UTC: df_date_pack_add_utc(&md->dates, source, instant); break;
	case LF_TIME_ZONE_OFFSET: df_date_pack_add(&md->dates, source, instant, (int16_t)d->when.offset_minutes); break;
	case LF_TIME_ZONE_UNSTATED: df_date_pack_add(&md->dates, source, instant, DF_DATE_PACK_NO_OFFSET); break;
	}
}

static df_interned combine_refs_to_tags(const dd_block* block, dd_span refs_span)
{
	size_t count = 0;
	const dd_ref* refs = (const dd_ref*)dd_block_array(block, refs_span, sizeof(dd_ref), 4, &count);
	df_tag_set ts;
	df_tag_set_init(&ts);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string s = dd_block_string(block, refs[i]);
		if (s.len > 0)
		{
			(void)df_tag_set_add_one(&ts, s);
		}
	}
	char buf[DF_MESSAGE_CAP];
	const dd_string joined = df_tag_set_to_string(&ts, df_cs(" "), true, dd_slice_of(buf, sizeof buf));
	const df_interned interned = df_interned_of(joined);
	df_tag_set_free(&ts);
	return interned;
}

static df_interned face_regions_of(const dd_block* block, const lf_properties_data* data)
{
	const lf_face_region_list faces = lf_block_face_regions(block, data->faces);
	df_array stored;
	df_array_init(&stored, sizeof(df_faces_stored_region));
	(void)df_array_reserve(&stored, faces.len);

	for (size_t i = 0; i < faces.len; ++i)
	{
		df_faces_stored_region* r = (df_faces_stored_region*)df_array_push(&stored);
		if (r != NULL)
		{
			r->name = df_intern(dd_block_string(block, faces.p[i].name));
			r->has_area = (faces.p[i].has_area != 0);
			if (r->has_area)
			{
				r->area = (df_rectd){faces.p[i].area.left, faces.p[i].area.top, faces.p[i].area.width,
				                     faces.p[i].area.height};
			}
		}
	}

	const df_faces_stored_region_view view = {(const df_faces_stored_region*)stored.p, stored.count};
	const ld_size applied_to = {(int32_t)data->faces_width, (int32_t)data->faces_height};
	const dd_string packed = df_faces_pack_regions(view, applied_to);
	df_array_free(&stored);
	return df_interned_of(packed);
}

static void apply_properties(df_item_metadata* md, df_item_details* details, const dd_block* block,
                             const lf_properties_data* data)
{
	if (lf_properties_states(data, LF_PROPERTY_TITLE)) md->title = df_interned_of(dd_block_string(block, data->title));
	if (lf_properties_states(data, LF_PROPERTY_ARTIST))
		details->artist = df_interned_of(dd_block_string(block, data->artist));
	if (lf_properties_states(data, LF_PROPERTY_ALBUM))
		details->album = df_interned_of(dd_block_string(block, data->album));
	if (lf_properties_states(data, LF_PROPERTY_ALBUM_ARTIST))
		details->album_artist = df_interned_of(dd_block_string(block, data->album_artist));
	if (lf_properties_states(data, LF_PROPERTY_COMPOSER))
		details->composer = df_interned_of(dd_block_string(block, data->composer));
	if (lf_properties_states(data, LF_PROPERTY_PERFORMER))
		details->performer = df_interned_of(dd_block_string(block, data->performer));
	if (lf_properties_states(data, LF_PROPERTY_GENRE))
		details->genre = df_interned_of(dd_block_string(block, data->genre));
	if (lf_properties_states(data, LF_PROPERTY_PUBLISHER))
		details->publisher = df_interned_of(dd_block_string(block, data->publisher));
	if (lf_properties_states(data, LF_PROPERTY_COPYRIGHT))
		details->copyright_notice = df_interned_of(dd_block_string(block, data->copyright));
	if (lf_properties_states(data, LF_PROPERTY_DESCRIPTION))
		md->description = df_interned_of(dd_block_string(block, data->description));
	if (lf_properties_states(data, LF_PROPERTY_SYNOPSIS))
		details->synopsis = df_interned_of(dd_block_string(block, data->synopsis));
	if (lf_properties_states(data, LF_PROPERTY_SHOW))
		details->show = df_interned_of(dd_block_string(block, data->show));
	if (lf_properties_states(data, LF_PROPERTY_ENCODER))
		details->encoder = df_interned_of(dd_block_string(block, data->encoder));
	if (lf_properties_states(data, LF_PROPERTY_CAMERA_MAKE))
		md->camera_manufacturer = df_interned_of(dd_block_string(block, data->camera_make));
	if (lf_properties_states(data, LF_PROPERTY_CAMERA_MODEL))
		md->camera_model = df_interned_of(dd_block_string(block, data->camera_model));
	if (lf_properties_states(data, LF_PROPERTY_LENS)) md->lens = df_interned_of(dd_block_string(block, data->lens));
	if (lf_properties_states(data, LF_PROPERTY_CITY))
		md->location_place = df_interned_of(dd_block_string(block, data->city));
	if (lf_properties_states(data, LF_PROPERTY_STATE))
		md->location_state = df_interned_of(dd_block_string(block, data->state));
	if (lf_properties_states(data, LF_PROPERTY_COUNTRY))
		md->location_country = df_interned_of(dd_block_string(block, data->country));
	if (lf_properties_states(data, LF_PROPERTY_CREDIT))
		details->copyright_credit = df_interned_of(dd_block_string(block, data->credit));
	if (lf_properties_states(data, LF_PROPERTY_SOURCE))
		details->copyright_source = df_interned_of(dd_block_string(block, data->source));
	if (lf_properties_states(data, LF_PROPERTY_COPYRIGHT_URL))
		details->copyright_url = df_interned_of(dd_block_string(block, data->copyright_url));
	if (lf_properties_states(data, LF_PROPERTY_LABEL))
		details->label = df_interned_of(dd_block_string(block, data->label));
	if (lf_properties_states(data, LF_PROPERTY_RAW_FILE_NAME))
		details->raw_file_name = df_interned_of(dd_block_string(block, data->raw_file_name));

	if (lf_properties_states(data, LF_PROPERTY_COMMENTS))
	{
		const lf_media_text_list comments = lf_block_media_texts(block, data->comments);
		details->comment = (comments.len == 0) ? df_interned_empty()
		                                       : df_interned_of(dd_block_string(block, comments.p[0].text));
	}
	if (lf_properties_states(data, LF_PROPERTY_CREATORS))
	{
		details->copyright_creator = combine_refs_to_tags(block, data->creators);
	}
	if (lf_properties_states(data, LF_PROPERTY_KEYWORDS))
	{
		md->tags = combine_refs_to_tags(block, data->keywords);
	}
	if (lf_properties_states(data, LF_PROPERTY_RATING) && data->has_rating) md->rating = (int16_t)data->rating;
	if (lf_properties_states(data, LF_PROPERTY_YEAR)) md->year = (uint16_t)data->year;
	if (lf_properties_states(data, LF_PROPERTY_TRACK)) details->track = df_number_pair(data->track, data->track_count);
	if (lf_properties_states(data, LF_PROPERTY_DISC)) details->disk = df_number_pair(data->disc, data->disc_count);
	if (lf_properties_states(data, LF_PROPERTY_EPISODE))
		details->episode = df_number_pair(data->episode, data->episode_count);
	if (lf_properties_states(data, LF_PROPERTY_SEASON)) details->season = (uint16_t)data->season;
	if (lf_properties_states(data, LF_PROPERTY_F_NUMBER)) md->f_number = (float)data->f_number;
	if (lf_properties_states(data, LF_PROPERTY_EXPOSURE_TIME)) md->exposure_time = (float)data->exposure_time;
	if (lf_properties_states(data, LF_PROPERTY_FOCAL_LENGTH)) md->focal_length = (float)data->focal_length;
	if (lf_properties_states(data, LF_PROPERTY_FOCAL_LENGTH_35MM))
		md->focal_length_35mm_equivalent = (uint16_t)data->focal_length_35mm;
	if (lf_properties_states(data, LF_PROPERTY_ISO_SPEED)) md->iso_speed = (uint16_t)data->iso_speed;
	if (lf_properties_states(data, LF_PROPERTY_ALTITUDE) && data->has_altitude) md->altitude = (float)data->altitude;
	if (lf_properties_states(data, LF_PROPERTY_SPEED)) details->gps_speed = (float)data->speed;
	if (lf_properties_states(data, LF_PROPERTY_ORIENTATION) && data->has_orientation)
		md->orientation = (dd_orientation)(uint8_t)data->orientation;
	if (lf_properties_states(data, LF_PROPERTY_PANORAMA))
		md->panorama = panorama_of((lf_panorama_projection)data->panorama);

	if (lf_properties_states(data, LF_PROPERTY_PEOPLE))
	{
		md->people = combine_refs_to_tags(block, data->people);
		md->face_regions = face_regions_of(block, data);
	}

	if (lf_properties_states(data, LF_PROPERTY_LOCATION) && data->has_location)
	{
		const df_gps coordinate = df_gps_make(data->location.latitude, data->location.longitude);
		if (df_gps_is_valid(coordinate))
		{
			md->coordinate = coordinate;
		}
	}

	const lf_dated_list dates = lf_block_dates(block, data->dates);
	for (size_t i = 0; i < dates.len; ++i)
	{
		add_dated(md, &dates.p[i]);
	}
}

void df_apply_properties(df_item_metadata* md, const dd_block* block, const lf_properties_data* data)
{
	if (block == NULL || data == NULL)
	{
		return;
	}
	df_item_details details = *df_item_details_of(md);
	apply_properties(md, &details, block, data);
	df_item_metadata_set_details(md, &details);
}

static df_interned icc_profile_of(dd_view_u8 icc)
{
	if (icc.len == 0)
	{
		return df_interned_empty();
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const lf_icc_summary* summary = NULL;
	dd_error err = {0};
	df_interned out = df_interned_empty();
	if (lf_summarize_icc(icc, &scratch, &pack, &summary, &err) == DD_OK && summary != NULL)
	{
		dd_string name = dd_block_string(&summary->block, summary->name);
		if (name.len > 96)
		{
			name.len = 96;
		}
		name = txt_str_trim(name);
		if (name.len > 0)
		{
			out = df_interned_of(name);
		}
	}
	if (pack.allocated && summary != NULL)
	{
		dd_block_free(&summary->block, df_alloc());
	}
	dd_arena_free(&scratch);
	return out;
}

static void parse_media_properties_into(const df_file_scan_result* scan, df_item_metadata* result,
                                        df_item_details* details, df_array* out_keywords, df_gps* out_gps)
{
	const dd_block* block = &scan->media->block;
	const lf_properties_data* p = &scan->media->properties;

	if (p->album.len != 0) details->album = strip_and_intern(dd_block_string(block, p->album));
	if (p->show.len != 0) details->show = strip_and_intern(dd_block_string(block, p->show));
	if (p->album_artist.len != 0) details->album_artist = strip_and_intern(dd_block_string(block, p->album_artist));
	if (p->artist.len != 0) details->artist = strip_and_intern(dd_block_string(block, p->artist));
	if (p->description.len != 0) result->description = strip_and_intern(dd_block_string(block, p->description));
	if (p->composer.len != 0) details->composer = strip_and_intern(dd_block_string(block, p->composer));
	if (p->copyright.len != 0) details->copyright_notice = strip_and_intern(dd_block_string(block, p->copyright));
	if (p->encoder.len != 0) details->encoder = strip_and_intern(dd_block_string(block, p->encoder));
	if (p->genre.len != 0) details->genre = strip_and_intern(dd_block_string(block, p->genre));
	if (p->publisher.len != 0) details->publisher = strip_and_intern(dd_block_string(block, p->publisher));
	if (p->synopsis.len != 0) details->synopsis = strip_and_intern(dd_block_string(block, p->synopsis));
	if (p->title.len != 0) result->title = strip_and_intern(dd_block_string(block, p->title));
	if (p->camera_make.len != 0) result->camera_manufacturer = strip_and_intern(dd_block_string(block, p->camera_make));
	if (p->camera_model.len != 0) result->camera_model = strip_and_intern(dd_block_string(block, p->camera_model));
	if (p->performer.len != 0) details->performer = strip_and_intern(dd_block_string(block, p->performer));

	const dd_string ui_lang = df_cs(df_setting()->language);
	int32_t comment_priority = 0;
	const lf_media_text_list comments = lf_block_media_texts(block, p->comments);
	for (size_t i = 0; i < comments.len; ++i)
	{
		const dd_string language = dd_block_string(block, comments.p[i].language);
		const dd_string text = dd_block_string(block, comments.p[i].text);
		const int32_t priority = language.len == 0 ? 3 : (df_language_matches_ui(language, ui_lang) ? 2 : 1);
		if (priority > comment_priority && text.len > 0)
		{
			comment_priority = priority;
			details->comment = strip_and_intern(text);
		}
	}

	if (p->year != 0) result->year = (uint16_t)p->year;
	if (p->track != 0) details->track = df_number_pair((int32_t)p->track, (int32_t)p->track_count);
	if (p->disc != 0) details->disk = df_number_pair((int32_t)p->disc, (int32_t)p->disc_count);

	if (p->has_media_kind == 0 || p->media_kind != 9)
	{
		if (p->season != 0) details->season = (uint16_t)df_clamp_i32((int32_t)p->season, 0, 9999);
		if (p->episode != 0) details->episode = df_number_pair((int32_t)p->episode, 0);
	}

	if (p->has_rating != 0) result->rating = (int16_t)df_clamp_i32(p->rating, 0, 5);

	if (lf_date_valid(&p->created))
	{
		const int64_t instant = to_sys_date(&p->created);
		if (df_date_is_valid(instant))
		{
			switch ((lf_time_zone)p->created.zone)
			{
			case LF_TIME_ZONE_UTC:
				df_date_pack_add_utc(&result->dates, DF_DATE_SOURCE_CONTAINER_CREATED, instant);
				break;
			case LF_TIME_ZONE_OFFSET:
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_CONTAINER_CREATED, instant,
				                 (int16_t)p->created.offset_minutes);
				break;
			case LF_TIME_ZONE_UNSTATED:
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_CONTAINER_CREATED, instant, DF_DATE_PACK_NO_OFFSET);
				break;
			}
		}
	}

	if (lf_date_valid(&p->created) && p->created.year > 1800 && p->created.year < 2100 && result->year == 0)
	{
		result->year = (uint16_t)p->created.year;
	}

	const int32_t year_only = lf_date_valid(&p->created) ? (p->created.month == 0 ? p->created.year : 0) : p->year;
	if (year_only > 1800 && year_only < 2100)
	{
		const txt_date yd = txt_date_from_day((txt_day){year_only, 1, 1, 0, 0, 0});
		df_date_pack_add(&result->dates, DF_DATE_SOURCE_CONTAINER_CREATED, (int64_t)yd.intervals,
		                 DF_DATE_PACK_NO_OFFSET);
	}

	if (lf_date_valid(&p->original_release))
	{
		if (p->original_release.month == 0)
		{
			if (p->original_release.year > 1800 && p->original_release.year < 2100)
			{
				const txt_date yd = txt_date_from_day((txt_day){(int32_t)p->original_release.year, 1, 1, 0, 0, 0});
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE, (int64_t)yd.intervals,
				                 DF_DATE_PACK_NO_OFFSET);
			}
		}
		else
		{
			const int64_t instant = to_sys_date(&p->original_release);
			if (df_date_is_valid(instant))
			{
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE, instant, DF_DATE_PACK_NO_OFFSET);
			}
		}
	}

	const lf_media_tag_list tags = lf_media_scan_tags(scan->media);
	for (size_t i = 0; i < tags.len; ++i)
	{
		if (df_text_ieq(dd_block_string(block, tags.p[i].key), df_cs("TXXX:Rip date")))
		{
			const int64_t instant = parse_date_from_text(dd_block_string(block, tags.p[i].value));
			if (df_date_is_valid(instant))
			{
				df_date_pack_add(&result->dates, DF_DATE_SOURCE_RIP_DATE, instant, DF_DATE_PACK_NO_OFFSET);
			}
		}
	}

	size_t keyword_count = 0;
	const dd_ref* keyword_refs = (const dd_ref*)dd_block_array(block, p->keywords, sizeof(dd_ref), 4, &keyword_count);
	for (size_t i = 0; i < keyword_count; ++i)
	{
		const dd_string k = dd_block_string(block, keyword_refs[i]);
		if (k.len > 0)
		{
			dd_string* dst = (dd_string*)df_array_push(out_keywords);
			if (dst != NULL)
			{
				*dst = df_intern(k);
			}
		}
	}

	if (p->has_location != 0)
	{
		const df_gps coordinate = df_gps_make(p->location.latitude, p->location.longitude);
		if (df_gps_is_valid(coordinate))
		{
			*out_gps = coordinate;
		}
	}
}

void df_file_scan_result_to_props_flags(const df_file_scan_result* r, uint32_t meta_flags, df_item_metadata* out)
{
	if (meta_flags == 7u)
	{
		df_file_scan_result_to_props(r, out);
		return;
	}

	*out = df_item_metadata_empty();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 32 * 1024);

	dd_pack packet_pack = {0};
	packet_pack.alloc = df_alloc();
	const lf_properties_result* packet = NULL;
	dd_error err = {0};
	if ((meta_flags & 4u) != 0u)
	{
		const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(r);
		if (xmp.len > 0)
		{
			(void)lf_properties_from_xmp_bytes(xmp, &scratch, &packet_pack, &packet, &err);
		}
	}

	dd_pack exif_pack = {0};
	exif_pack.alloc = df_alloc();
	const lf_properties_result* exif_props = NULL;
	if ((meta_flags & 1u) != 0u)
	{
		if (df_file_scan_result_tiff_metadata(r) != NULL)
		{
			(void)lf_properties_from_scan_exif(r->still, &scratch, &exif_pack, &exif_props, &err);
		}
		else
		{
			const dd_view_u8 exif_bytes = df_file_scan_result_exif_bytes(r);
			if (exif_bytes.len > 0)
			{
				dd_pack em_pack = {0};
				em_pack.alloc = df_alloc();
				const lf_exif_metadata* em = NULL;
				if (lf_read_exif(exif_bytes, &scratch, &em_pack, &em, &err) == DD_OK && em != NULL)
				{
					(void)lf_properties_from_exif(em, &scratch, &exif_pack, &exif_props, &err);
				}
				if (em_pack.allocated && em != NULL)
				{
					dd_block_free(&em->block, df_alloc());
				}
			}
		}
	}

	dd_pack iptc_pack = {0};
	iptc_pack.alloc = df_alloc();
	const lf_properties_result* blocks = exif_props;
	const lf_properties_result* iptc_props = NULL;
	dd_pack overlay_pack = {0};
	overlay_pack.alloc = df_alloc();
	const lf_properties_result* overlaid = NULL;
	if ((meta_flags & 2u) != 0u)
	{
		const dd_view_u8 iptc_bytes = df_file_scan_result_iptc_bytes(r);
		if (iptc_bytes.len > 0)
		{
			dd_pack ip_pack = {0};
			ip_pack.alloc = df_alloc();
			const lf_iptc_fields* ip = NULL;
			if (lf_read_iptc(iptc_bytes, &scratch, &ip_pack, &ip, &err) == DD_OK && ip != NULL)
			{
				if (lf_properties_from_iptc(ip, &scratch, &iptc_pack, &iptc_props, &err) == DD_OK && iptc_props != NULL)
				{
					if (blocks == NULL)
					{
						blocks = iptc_props;
					}
					else if (lf_properties_overlay(blocks, iptc_props, &scratch, &overlay_pack, &overlaid, &err) ==
					             DD_OK &&
					         overlaid != NULL)
					{
						blocks = overlaid;
					}
				}
			}
			if (ip_pack.allocated && ip != NULL)
			{
				dd_block_free(&ip->block, df_alloc());
			}
		}
	}

	if (blocks != NULL)
	{
		df_apply_properties(out, &blocks->block, &blocks->values);
	}
	if (packet != NULL)
	{
		df_apply_properties(out, &packet->block, &packet->values);
	}

	if (overlay_pack.allocated && overlaid != NULL) dd_block_free(&overlaid->block, df_alloc());
	if (iptc_pack.allocated && iptc_props != NULL) dd_block_free(&iptc_props->block, df_alloc());
	if (exif_pack.allocated && exif_props != NULL) dd_block_free(&exif_props->block, df_alloc());
	if (packet_pack.allocated && packet != NULL) dd_block_free(&packet->block, df_alloc());
	dd_arena_free(&scratch);
}

static void apply_nfo(df_item_metadata* md, df_item_details* details, const df_nfo_details* nfo);

void df_file_scan_result_to_props(const df_file_scan_result* r, df_item_metadata* out)
{
	*out = df_item_metadata_empty();
	df_item_details details = {0};

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 32 * 1024);

	dd_pack packet_pack = {0};
	packet_pack.alloc = df_alloc();
	const lf_properties_result* packet = NULL;
	dd_error err = {0};
	const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(r);
	if (xmp.len > 0)
	{
		(void)lf_properties_from_xmp_bytes(xmp, &scratch, &packet_pack, &packet, &err);
	}

	dd_pack exif_pack = {0};
	exif_pack.alloc = df_alloc();
	const lf_properties_result* exif_props = NULL;
	if (df_file_scan_result_tiff_metadata(r) != NULL)
	{
		(void)lf_properties_from_scan_exif(r->still, &scratch, &exif_pack, &exif_props, &err);
	}
	else
	{
		const dd_view_u8 exif_bytes = df_file_scan_result_exif_bytes(r);
		if (exif_bytes.len > 0)
		{
			dd_pack em_pack = {0};
			em_pack.alloc = df_alloc();
			const lf_exif_metadata* em = NULL;
			if (lf_read_exif(exif_bytes, &scratch, &em_pack, &em, &err) == DD_OK && em != NULL)
			{
				(void)lf_properties_from_exif(em, &scratch, &exif_pack, &exif_props, &err);
			}
			if (em_pack.allocated && em != NULL)
			{
				dd_block_free(&em->block, df_alloc());
			}
		}
	}

	const dd_view_u8 iptc_bytes = df_file_scan_result_iptc_bytes(r);
	dd_pack iptc_pack = {0};
	iptc_pack.alloc = df_alloc();
	const lf_properties_result* blocks = exif_props;
	const lf_properties_result* iptc_props = NULL;
	dd_pack overlay_pack = {0};
	overlay_pack.alloc = df_alloc();
	const lf_properties_result* overlaid = NULL;

	if (iptc_bytes.len > 0)
	{
		dd_pack ip_pack = {0};
		ip_pack.alloc = df_alloc();
		const lf_iptc_fields* ip = NULL;
		if (lf_read_iptc(iptc_bytes, &scratch, &ip_pack, &ip, &err) == DD_OK && ip != NULL)
		{
			if (lf_properties_from_iptc(ip, &scratch, &iptc_pack, &iptc_props, &err) == DD_OK && iptc_props != NULL)
			{
				if (blocks == NULL)
				{
					blocks = iptc_props;
				}
				else if (lf_properties_overlay(blocks, iptc_props, &scratch, &overlay_pack, &overlaid, &err) == DD_OK &&
				         overlaid != NULL)
				{
					blocks = overlaid;
				}
			}
		}
		if (ip_pack.allocated && ip != NULL)
		{
			dd_block_free(&ip->block, df_alloc());
		}
	}

	if (blocks != NULL)
	{
		apply_properties(out, &details, &blocks->block, &blocks->values);
	}

	df_array extra_keywords;
	df_array_init(&extra_keywords, sizeof(dd_string));
	(void)df_array_copy(&extra_keywords, &r->keywords);
	df_array extra_win_cats;
	df_array_init(&extra_win_cats, sizeof(dd_string));
	(void)df_array_copy(&extra_win_cats, &r->windows_categories);
	df_gps extra_gps = r->gps;

	if (r->ffmpeg_metadata.items.count > 0)
	{
		parse_metadata_ffmpeg_kv(r, out, &details, &extra_keywords, &extra_win_cats, &extra_gps);
	}

	if (r->media != NULL)
	{
		parse_media_properties_into(r, out, &details, &extra_keywords, &extra_gps);
	}

	if (r->nfo != NULL)
	{
		apply_nfo(out, &details, r->nfo);
	}

	if (packet != NULL)
	{
		apply_properties(out, &details, &packet->block, &packet->values);
	}

	if (df_date_is_valid(r->created_local))
	{
		df_date_pack_add(&out->dates, r->created_local_source, r->created_local, DF_DATE_PACK_NO_OFFSET);
	}
	if (df_date_is_valid(r->created_utc))
	{
		df_date_pack_add_utc(&out->dates, DF_DATE_SOURCE_EMBEDDED_CREATED, r->created_utc);
	}
	if (out->iso_speed == 0) out->iso_speed = (uint16_t)df_clamp_i32(r->iso_speed, 0, UINT16_MAX);
	if (out->exposure_time == 0.0f) out->exposure_time = r->exposure_time;
	if (out->f_number == 0.0f) out->f_number = r->f_number;
	if (out->focal_length == 0.0f) out->focal_length = r->focal_length;
	if (df_interned_text(details.comment).len == 0) details.comment = df_interned_of(r->comment);
	if (df_interned_text(details.artist).len == 0) details.artist = df_interned_of(r->artist);
	if (df_interned_text(out->camera_model).len == 0) out->camera_model = df_interned_of(r->camera_model);
	if (df_interned_text(out->camera_manufacturer).len == 0)
		out->camera_manufacturer = df_interned_of(r->camera_manufacturer);
	if (df_interned_text(details.video_codec).len == 0) details.video_codec = df_interned_of(r->video_codec);
	if (df_interned_text(details.copyright_notice).len == 0)
		details.copyright_notice = df_interned_of(r->copyright_notice);
	if (df_interned_text(out->title).len == 0) out->title = df_interned_of(r->title);
	if (out->duration == 0) out->duration = (uint16_t)df_clamp_i32((int32_t)llround(r->duration), 0, UINT16_MAX);
	if (df_interned_text(details.audio_codec).len == 0) details.audio_codec = df_interned_of(r->audio_codec);
	if (details.audio_channels == 0) details.audio_channels = (uint16_t)df_clamp_i32(r->audio_channels, 0, UINT16_MAX);
	if (details.audio_sample_type == 0) details.audio_sample_type = (uint16_t)r->audio_sample_type;
	if (details.audio_sample_rate == 0 && r->audio_sample_rate > 0)
		details.audio_sample_rate = (uint32_t)r->audio_sample_rate;

	if (!df_gps_is_valid(out->coordinate))
	{
		out->coordinate = extra_gps;
	}

	const bool packet_states_tags = (packet != NULL) && lf_properties_states(&packet->values, LF_PROPERTY_KEYWORDS);
	if (df_interned_text(out->tags).len > 0 || (extra_keywords.count > 0 && !packet_states_tags) ||
	    (extra_win_cats.count > 0 && !packet_states_tags))
	{
		df_tag_set ts;
		df_tag_set_init(&ts);
		if (df_interned_text(out->tags).len > 0)
		{
			(void)df_tag_set_parse(&ts, df_interned_text(out->tags));
		}
		if (!packet_states_tags)
		{
			if (extra_keywords.count > 0)
			{
				(void)df_tag_set_append(&ts,
				                        (dd_view_string){(const dd_string*)extra_keywords.p, extra_keywords.count});
			}
			if (extra_win_cats.count > 0)
			{
				(void)df_tag_set_append(&ts,
				                        (dd_view_string){(const dd_string*)extra_win_cats.p, extra_win_cats.count});
			}
		}
		(void)df_tag_set_make_unique(&ts);
		char tags_buf[DF_MESSAGE_CAP];
		out->tags = df_interned_of(df_tag_set_to_string(&ts, df_cs(" "), true, dd_slice_of(tags_buf, sizeof tags_buf)));
		df_tag_set_free(&ts);
	}

	if (r->width != 0) out->width = (uint16_t)(r->width > UINT16_MAX ? UINT16_MAX : r->width);
	if (r->height != 0) out->height = (uint16_t)(r->height > UINT16_MAX ? UINT16_MAX : r->height);
	if (r->pixel_format.len != 0) details.pixel_format = df_interned_of(r->pixel_format);
	if (r->orientation_applied || r->orientation != DD_ORIENTATION_TOP_LEFT)
	{
		out->orientation = r->orientation;
	}

	out->bit_depth = (uint8_t)r->picture.bit_depth;
	if (r->animated) out->picture_flags |= DF_PICTURE_ANIMATED;
	if (r->picture.alpha != 0) out->picture_flags |= DF_PICTURE_ALPHA;
	if (r->gain_map) out->picture_flags |= DF_PICTURE_GAIN_MAP;
	if (r->media != NULL && r->colour_primaries != 0) out->picture_flags |= DF_PICTURE_VIDEO;
	details.icc_profile = icc_profile_of(df_file_scan_result_icc_bytes(r));
	details.colour_primaries = r->colour_primaries;
	details.colour_transfer = r->colour_transfer;
	df_item_metadata_read_colour(out, &details);
	if (r->frame_rate > 0.0 && r->frame_rate < 100000.0) out->frame_rate = (float)r->frame_rate;
	if (r->contents.len != 0) details.contents = df_interned_of(r->contents);
	df_item_metadata_set_details(out, &details);

	df_array_free(&extra_win_cats);
	df_array_free(&extra_keywords);
	if (overlay_pack.allocated && overlaid != NULL) dd_block_free(&overlaid->block, df_alloc());
	if (iptc_pack.allocated && iptc_props != NULL) dd_block_free(&iptc_props->block, df_alloc());
	if (exif_pack.allocated && exif_props != NULL) dd_block_free(&exif_props->block, df_alloc());
	if (packet_pack.allocated && packet != NULL) dd_block_free(&packet->block, df_alloc());
	dd_arena_free(&scratch);
}

/* ---- Structure row helpers ----------------------------------------------------------------------------------- */

void df_add_structure_row(df_metadata_kv_list* kv, dd_string key, dd_string value, dd_string shape, dd_string detail)
{
	df_metadata_kv row = {0};
	row.key = key;
	row.value = value;
	row.shape = shape;
	row.depth = 1;
	if (detail.len > 0)
	{
		row.detail_kind = DF_META_DETAIL_TEXT;
		row.detail.text = detail;
	}
	(void)df_metadata_kv_list_add(kv, &row);
}

void df_add_structure_bytes(df_metadata_kv_list* kv, dd_string key, dd_string value, dd_string shape,
                            dd_view_u8 payload)
{
	df_metadata_kv row = {0};
	row.key = key;
	row.value = value;
	row.shape = shape;
	row.depth = 1;
	if (payload.p != NULL && payload.len > 0)
	{
		row.detail_kind = DF_META_DETAIL_BINARY;
		row.detail.binary.bytes = dd_view_u8_make(payload.p, df_min_size(payload.len, DF_MAX_HEX_DUMP_BYTES));
		row.detail.binary.is_image = false;
	}
	(void)df_metadata_kv_list_add(kv, &row);
}

void df_add_structure_section(df_metadata_kv_list* kv, dd_string key, dd_string id, bool open_by_default)
{
	df_metadata_kv row = {0};
	row.key = key;
	row.id = id;
	row.container = true;
	row.open_by_default = open_by_default;
	(void)df_metadata_kv_list_add(kv, &row);
}

void df_finish_structure_sections(df_metadata_kv_list* kv)
{
	df_metadata_kv_list kept;
	df_metadata_kv_list_init(&kept);

	for (size_t i = 0; i < kv->items.count; ++i)
	{
		const df_metadata_kv* item = (const df_metadata_kv*)df_array_at(&kv->items, i);
		if (item->container)
		{
			size_t count = 0;
			while (i + 1 + count < kv->items.count)
			{
				const df_metadata_kv* next = (const df_metadata_kv*)df_array_at(&kv->items, i + 1 + count);
				if (next->container)
				{
					break;
				}
				++count;
			}
			if (count == 0)
			{
				continue;
			}
			df_metadata_kv copy = *item;
			char title_buf[DF_LINE_CAP];
			const int n = snprintf(title_buf, sizeof title_buf, "%.*s (%zu)", (int)item->key.len,
			                       (const char*)item->key.p, count);
			if (n > 0)
			{
				copy.key = dd_string_make((const uint8_t*)title_buf,
				                          (size_t)n < sizeof title_buf ? (size_t)n : sizeof title_buf - 1);
			}
			(void)df_metadata_kv_list_add(&kept, &copy);
		}
		else
		{
			(void)df_metadata_kv_list_add(&kept, item);
		}
	}

	df_metadata_kv_list_free(kv);
	*kv = kept;
}

static void decode_embedded_images(df_metadata_kv_list* kv)
{
	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return;
	}

	const ld_size preview_limit = {1024, 1024};

	for (size_t i = 0; i < kv->items.count; ++i)
	{
		df_metadata_kv* row = (df_metadata_kv*)df_array_at(&kv->items, i);
		if (row->detail_kind != DF_META_DETAIL_BINARY || !row->detail.binary.is_image ||
		    row->detail.binary.bytes.len == 0)
		{
			continue;
		}

		const dd_view_u8 bytes = row->detail.binary.bytes;
		dd_view_file vf = {bytes};
		const dd_file_reader reader = dd_view_file_reader(&vf);
		df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);
		const ld_size scanned_dims = df_file_scan_result_dimensions(&scanned);
		df_file_scan_result_free(&scanned);

		if (!ld_size_is_empty(scanned_dims) && df_files_exceeds_decode_budget(scanned_dims, 4))
		{
			continue;
		}

		df_image* surface = df_files_bytes_to_surface(&ff, bytes, preview_limit, false, DF_DECODE_INTENT_THUMBNAIL);
		if (surface != NULL)
		{
			row->detail_kind = DF_META_DETAIL_IMAGE;
			row->detail.image = surface;
			row->open_by_default = true;
		}
		else
		{
			row->detail.binary.is_image = false;
			if (row->detail.binary.bytes.len > DF_MAX_HEX_DUMP_BYTES)
			{
				row->detail.binary.bytes.len = DF_MAX_HEX_DUMP_BYTES;
			}
		}
	}

	df_files_free(&ff);
}

static void append_metadata_block(df_av_media_info* info, df_metadata_standard std_kind,
                                  const df_metadata_kv_list* src_kv, uint64_t bytes, bool parsed, dd_view_u8 raw_bytes)
{
	df_metadata_block* b = (df_metadata_block*)df_array_push(&info->metadata);
	if (b == NULL)
	{
		return;
	}
	df_metadata_block_init(b, std_kind);
	b->bytes = bytes;
	b->parsed = parsed;
	if (src_kv != NULL)
	{
		for (size_t i = 0; i < src_kv->items.count; ++i)
		{
			const df_metadata_kv* row = (const df_metadata_kv*)df_array_at(&src_kv->items, i);
			(void)df_metadata_kv_list_add(&b->values, row);
		}
	}
	if (raw_bytes.len > 0)
	{
		const size_t cap = df_min_size(raw_bytes.len, DF_MAX_RAW_XMP_BYTES);
		b->raw = df_bytes_make(dd_view_u8_make(raw_bytes.p, cap));
	}
}

void df_file_scan_result_to_info(const df_file_scan_result* r, struct df_av_media_info* info)
{
	if (r->media != NULL)
	{
		df_describe_media_streams(r->media, info);
		df_add_media_blocks(r->media, info, false);
	}
	else if (r->ffmpeg_metadata.items.count > 0)
	{
		append_metadata_block(info, DF_METADATA_MEDIA, &r->ffmpeg_metadata, 0, true, df_bytes_empty());
	}

	if (r->libraw_metadata.items.count > 0)
	{
		append_metadata_block(info, DF_METADATA_RAW, &r->libraw_metadata, 0, true, df_bytes_empty());
	}

	const dd_view_u8 exif_span = df_file_scan_result_exif_bytes(r);
	if (exif_span.len > 0)
	{
		df_metadata_kv_list kv;
		df_metadata_kv_list_init(&kv);
		dd_error err = {0};
		(void)df_metadata_exif_to_info(exif_span, &kv, &err);
		append_metadata_block(info, DF_METADATA_EXIF, &kv, exif_span.len, kv.items.count > 0, df_bytes_empty());
		df_metadata_kv_list_free(&kv);
	}

	const lf_exif_data* exif = df_file_scan_result_tiff_metadata(r);
	const dd_block* exif_block = (exif != NULL) ? &r->still->block : NULL;
	dd_pack exif_pack = {0};
	exif_pack.alloc = df_alloc();
	const lf_exif_metadata* read_exif = NULL;
	if (exif == NULL && exif_span.len > 0)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
		dd_error err = {0};
		if (lf_read_exif(exif_span, &scratch, &exif_pack, &read_exif, &err) == DD_OK && read_exif != NULL)
		{
			exif = &read_exif->data;
			exif_block = &read_exif->block;
		}
		dd_arena_free(&scratch);
	}

	if (exif != NULL && exif_block != NULL)
	{
		info->windows.title = df_intern(dd_block_string(exif_block, exif->title));
		const dd_ref comment_ref = exif->windows_comment.len != 0 ? exif->windows_comment : exif->comment;
		const dd_ref subject_ref = exif->windows_subject.len != 0 ? exif->windows_subject : exif->description;
		info->windows.comment = df_intern(dd_block_string(exif_block, comment_ref));
		info->windows.subject = df_intern(dd_block_string(exif_block, subject_ref));
	}
	if (exif_pack.allocated && read_exif != NULL)
	{
		dd_block_free(&read_exif->block, df_alloc());
	}

	const dd_view_u8 iptc_span = df_file_scan_result_iptc_bytes(r);
	if (iptc_span.len > 0)
	{
		df_metadata_kv_list kv;
		df_metadata_kv_list_init(&kv);
		dd_error err = {0};
		(void)df_metadata_iptc_to_info(iptc_span, &kv, &err);
		append_metadata_block(info, DF_METADATA_IPTC, &kv, iptc_span.len, kv.items.count > 0, df_bytes_empty());
		df_metadata_kv_list_free(&kv);
	}

	const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(r);
	if (xmp.len > 0)
	{
		df_metadata_kv_list kv;
		df_metadata_kv_list_init(&kv);
		bool parsed = false;
		dd_error err = {0};
		(void)df_metadata_xmp_to_info(xmp, &kv, &parsed, &err);
		append_metadata_block(info, DF_METADATA_XMP, &kv, xmp.len, parsed, xmp);
		df_metadata_kv_list_free(&kv);
	}

	const dd_view_u8 icc = df_file_scan_result_icc_bytes(r);
	if (icc.len > 0)
	{
		df_metadata_kv_list kv;
		df_metadata_kv_list_init(&kv);
		dd_error err = {0};
		(void)df_metadata_icc_to_info(icc, r->hdr, &kv, &err);
		append_metadata_block(info, DF_METADATA_ICC, &kv, icc.len, kv.items.count > 0, df_bytes_empty());
		df_metadata_kv_list_free(&kv);
	}

	if (r->structure_metadata.items.count > 0)
	{
		append_metadata_block(info, DF_METADATA_STRUCTURE, &r->structure_metadata, 0, true, df_bytes_empty());
	}

	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		df_metadata_block* blk = (df_metadata_block*)df_array_at(&info->metadata, i);
		decode_embedded_images(&blk->values);
	}
}

/* ---- Still format table & still scanning --------------------------------------------------------------------- */

static df_image* still_load_psd(dd_view_u8 data, df_load_diagnostic* d, df_picture_signal* e)
{
	return df_load_psd(data, d, e == NULL);
}

static df_image* still_decode_psd(df_files* ff, dd_view_u8 data, const df_still_decode_request* r)
{
	return df_files_fit_owned(ff, df_load_psd(data, NULL, r->intent != DF_DECODE_INTENT_EDIT), r->target_extent);
}

static df_image* still_load_jxl(dd_view_u8 data, df_load_diagnostic* d, df_picture_signal* e)
{
	return df_load_jxl(data, d, e);
}

static df_image* still_decode_jxl(df_files* ff, dd_view_u8 data, const df_still_decode_request* r)
{
	return df_files_fit_owned(ff, df_load_jxl(data, NULL, NULL), r->target_extent);
}

static df_image* still_decode_webp(df_files* ff, dd_view_u8 data, const df_still_decode_request* r)
{
	return df_files_fit_owned(ff,
	                          df_load_webp(data, r->can_use_yuv, r->target_extent, r->intent != DF_DECODE_INTENT_EDIT),
	                          r->target_extent);
}

static df_image* still_decode_png(df_files* ff, dd_view_u8 data, const df_still_decode_request* r)
{
	const bool edit = (r->intent == DF_DECODE_INTENT_EDIT);
	return df_files_fit_owned(ff, df_load_png(data, edit, NULL, !edit), r->target_extent);
}

static df_image* still_load_heif(dd_view_u8 data, df_load_diagnostic* d, df_picture_signal* e)
{
	return df_load_heif(data, d, e, e == NULL);
}

static df_image* still_decode_heif(df_files* ff, dd_view_u8 data, const df_still_decode_request* r)
{
	return df_files_fit_owned(ff, df_load_heif(data, NULL, NULL, r->intent != DF_DECODE_INTENT_EDIT), r->target_extent);
}

enum
{
	DF_XMP_EDIT_TRAITS = DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA
};

static const df_still_format s_still_formats[] = {
	// clang-format off
	{
		.format = LF_IMAGE_FORMAT_PSD,
		.extensions = DD_STR("psd"),
		.description = DD_STR("Adobe Photoshop Drawing"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_UNKNOWN,
		.scan = df_scan_photo_libfiles,
		.load = still_load_psd,
		.decode = still_decode_psd,
	},
	{
		.format = LF_IMAGE_FORMAT_GIF,
		.extensions = DD_STR("gif,giff"),
		.description = DD_STR("CompuServe's Graphics Interchange Format"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_UNKNOWN,
		.scan = df_scan_photo_libfiles,
		.load = NULL,
		.decode = NULL,
	},
	{
		.format = LF_IMAGE_FORMAT_JXL,
		.extensions = DD_STR("jxl"),
		.description = DD_STR("JPEG XL"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_UNKNOWN,
		.scan = df_scan_jxl_libfiles,
		.load = still_load_jxl,
		.decode = still_decode_jxl,
	},
	{
		.format = LF_IMAGE_FORMAT_WEBP,
		.extensions = DD_STR("webp"),
		.description = DD_STR("WebP image"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_WEBP,
		.scan = df_scan_photo_libfiles,
		.load = NULL,
		.decode = still_decode_webp,
	},
	{
		.format = LF_IMAGE_FORMAT_JPEG,
		.extensions = DD_STR("jpeg,jpg,jpe,jfif"),
		.description = DD_STR("Joint Photographic Experts Group"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_JPEG,
		.scan = df_scan_photo_libfiles,
		.load = NULL,
		.decode = df_decode_still_jpeg,
	},
	{
		.format = LF_IMAGE_FORMAT_BMP,
		.extensions = DD_STR("bmp"),
		.description = DD_STR("Microsoft Windows Bitmap"),
		.traits = 0,
		.encoded = DF_IMAGE_FORMAT_UNKNOWN,
		.scan = df_scan_photo_libfiles,
		.load = NULL,
		.decode = NULL,
	},
	{
		.format = LF_IMAGE_FORMAT_PNG,
		.extensions = DD_STR("png"),
		.description = DD_STR("Portable Network Graphic"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_PNG,
		.scan = df_scan_photo_libfiles,
		.load = NULL,
		.decode = still_decode_png,
	},
	{
		.format = LF_IMAGE_FORMAT_TIFF,
		.extensions = DD_STR("tiff, tif"),
		.description = DD_STR("Tagged Image File Format"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_UNKNOWN,
		.scan = df_scan_photo_libfiles,
		.load = NULL,
		.decode = NULL,
	},
	{
		.format = LF_IMAGE_FORMAT_HEIF,
		.extensions = DD_STR("heif, heifs, heic, heics, avci, avcs, avif, avifs"),
		.description = DD_STR("High Efficiency Image File Format"),
		.traits = DF_XMP_EDIT_TRAITS,
		.encoded = DF_IMAGE_FORMAT_UNKNOWN,
		.scan = df_scan_heif_libfiles,
		.load = still_load_heif,
		.decode = still_decode_heif,
	},
	// clang-format on
};

df_image* df_decode_still_jpeg(df_files* ff, dd_view_u8 data, const df_still_decode_request* request)
{
	bool is_yuv = false;
	df_image* decoded = df_files_decode_jpeg(ff, data, request->target_extent, request->can_use_yuv, false,
	                                         DD_ORIENTATION_NONE, &is_yuv, NULL, 0, request->intent,
	                                         request->fit_within_target);
	if (decoded == NULL)
	{
		return NULL;
	}
	if (is_yuv && request->intent != DF_DECODE_INTENT_THUMBNAIL)
	{
		return decoded;
	}
	return df_files_fit_owned(ff, decoded, request->target_extent);
}

df_still_format_view df_still_formats(void)
{
	return (df_still_format_view){s_still_formats, sizeof s_still_formats / sizeof s_still_formats[0]};
}

const df_still_format* df_find_still_format(lf_image_format format)
{
	for (size_t i = 0; i < sizeof s_still_formats / sizeof s_still_formats[0]; ++i)
	{
		if (s_still_formats[i].format == format)
		{
			return &s_still_formats[i];
		}
	}
	return NULL;
}

df_file_type df_still_file_type(lf_image_format format)
{
	const df_still_format* f = df_find_still_format(format);
	LD_CHECK(f != NULL);
	if (f == NULL)
	{
		return df_file_type_other;
	}
	df_file_type ft = {0};
	ft.group = &df_file_group_photo;
	ft.extension = f->extensions;
	ft.text = f->description;
	ft.traits = f->traits;
	ft.icon = df_file_group_photo.icon;
	return ft;
}

void df_to_metadata_kv(const dd_block* block, lf_structure_row_list rows, df_metadata_kv_list* out)
{
	for (size_t i = 0; i < rows.len; ++i)
	{
		const lf_structure_row* r = &rows.p[i];
		df_metadata_kv row = {0};
		row.key = dd_block_string(block, r->key);
		row.value = dd_block_string(block, r->value);
		row.shape = dd_block_string(block, r->shape);
		row.id = dd_block_string(block, r->id);
		row.depth = r->depth;
		row.container = (r->container != 0);
		row.open_by_default = (r->open_by_default != 0);

		switch ((lf_structure_detail_kind)r->detail.kind)
		{
		case LF_STRUCTURE_DETAIL_KIND_TEXT:
			row.detail_kind = DF_META_DETAIL_TEXT;
			row.detail.text = dd_block_string(block, r->detail.text);
			break;
		case LF_STRUCTURE_DETAIL_KIND_BYTES:
			row.detail_kind = DF_META_DETAIL_BINARY;
			row.detail.binary.bytes = dd_block_bytes(block, r->detail.bytes);
			row.detail.binary.is_image = false;
			break;
		case LF_STRUCTURE_DETAIL_KIND_TABLE:
		{
			const size_t n = lf_structure_table_u16(block, &r->detail, (dd_slice_u16){NULL, 0});
			uint16_t* tmp = n > 0 ? (uint16_t*)dd_alloc(df_alloc(), n * sizeof(uint16_t)) : NULL;
			if (tmp != NULL)
			{
				(void)lf_structure_table_u16(block, &r->detail, (dd_slice_u16){tmp, n});
				row.detail_kind = DF_META_DETAIL_NUMERIC;
				row.detail.numeric.values = (dd_view_u16){tmp, n};
				row.detail.numeric.columns = r->detail.columns;
			}
			(void)df_metadata_kv_list_add(out, &row);
			if (tmp != NULL)
			{
				dd_free(df_alloc(), tmp, n * sizeof(uint16_t));
			}
			continue;
		}
		case LF_STRUCTURE_DETAIL_KIND_NONE: break;
		}

		(void)df_metadata_kv_list_add(out, &row);
	}
}

static df_image* decode_still_thumbnail(df_files* decoder, dd_view_u8 data)
{
	if (decoder != NULL)
	{
		return df_files_bytes_to_surface(decoder, data, (ld_size){0, 0}, false, DF_DECODE_INTENT_THUMBNAIL);
	}
	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return NULL;
	}
	df_image* s = df_files_bytes_to_surface(&ff, data, (ld_size){0, 0}, false, DF_DECODE_INTENT_THUMBNAIL);
	df_files_free(&ff);
	return s;
}

typedef struct still_thumbnails
{
	df_encoded_image* image;
	df_image* surface;
	bool surface_orientation_applied;
} still_thumbnails;

static void load_embedded_thumbnail(still_thumbnails* thumbnails, dd_view_u8 data, df_files* decoder)
{
	const lf_image_format detected = df_still_format_of(data);
	if (detected == LF_IMAGE_FORMAT_UNKNOWN)
	{
		return;
	}
	if (df_is_image_format(detected))
	{
		df_encoded_image* image = df_load_image_file(data);
		if (image != NULL)
		{
			df_encoded_image_release(thumbnails->image);
			thumbnails->image = image;
		}
	}
	else
	{
		df_image* surface = decode_still_thumbnail(decoder, data);
		if (surface != NULL)
		{
			df_image_release(thumbnails->surface);
			thumbnails->surface = surface;
			thumbnails->surface_orientation_applied = false;
		}
	}
}

static void finish_with_exif(df_file_scan_result* result, still_thumbnails* thumbnails, dd_view_u8 exif_thumb,
                             bool want_thumbnail, df_files* decoder)
{
	if (want_thumbnail && exif_thumb.len > 0)
	{
		load_embedded_thumbnail(thumbnails, exif_thumb, decoder);
	}

	if (thumbnails->image != NULL)
	{
		thumbnails->image->orientation = result->orientation;
	}
	if (thumbnails->surface != NULL && !thumbnails->surface_orientation_applied)
	{
		thumbnails->surface->orientation = result->orientation;
	}
	if (result->orientation_applied)
	{
		result->orientation = DD_ORIENTATION_TOP_LEFT;
	}
}

df_file_scan_result df_scan_still_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                           struct df_files* decoder, const df_still_scan_extras* extras)
{
	df_file_scan_result result;
	df_file_scan_result_init(&result);

	if (reader == NULL || reader->size(reader->ctx) < sizeof(df_pack128))
	{
		return result;
	}

	lf_scan_options options = {0};
	options.intent = intent;
	options.limits = lf_scan_limits_default();
	options.limits.jpeg_photoshop_resources = df_files_test_jpeg_photoshop_resource_cap();
	if (extras != NULL)
	{
		options.limits.brotli = extras->brotli;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const lf_scan_parts* scanned = NULL;
	dd_error err = {0};
	const dd_status st = lf_scan_pack(reader, &options, &scratch, &pack, &scanned, &err);
	dd_arena_free(&scratch);

	if (st != DD_OK || scanned == NULL)
	{
		if (err.text[0] != '\0')
		{
			df_log(df_cs("df_scan_still_libfiles"), df_cs(err.text));
		}
		if (pack.allocated && scanned != NULL)
		{
			dd_block_free(&scanned->block, df_alloc());
		}
		return result;
	}

	if (lf_error_record_status(&scanned->error) != DD_OK)
	{
		df_log(df_cs("df_scan_still_libfiles"), dd_block_string(&scanned->block, scanned->error.text));
		if (pack.allocated)
		{
			dd_block_free(&scanned->block, df_alloc());
		}
		return result;
	}

	const uint32_t flags = scanned->record.flags;
	const bool scan_success = (flags & LF_SCAN_SUCCESS) != 0;
	result.format = (lf_image_format)scanned->record.image_format;
	if (result.format == LF_IMAGE_FORMAT_BMP && !scan_success)
	{
		result.format = LF_IMAGE_FORMAT_UNKNOWN;
	}
	result.width = scanned->record.width;
	result.height = scanned->record.height;
	const dd_string pixel_format = lf_short_text_string(&scanned->record.pixel_format);
	if (pixel_format.len > 0)
	{
		result.pixel_format = df_intern(pixel_format);
	}
	result.picture = scanned->record.picture;
	if ((flags & LF_SCAN_HAS_ORIENTATION) != 0)
	{
		result.orientation = (dd_orientation)scanned->record.orientation;
	}

	df_to_metadata_kv(&scanned->block, lf_scan_parts_structure(scanned), &result.structure_metadata);

	if ((flags & LF_SCAN_HAS_LOCATION) != 0)
	{
		const df_gps coordinate = df_gps_make(scanned->record.location.latitude, scanned->record.location.longitude);
		if (df_gps_is_valid(coordinate))
		{
			result.gps = coordinate;
		}
	}

	result.success = scan_success;
	result.orientation_applied = (flags & LF_SCAN_CONTAINER_TRANSFORM) != 0;
	result.animated = (flags & LF_SCAN_ANIMATED) != 0;
	result.hdr = (flags & LF_SCAN_HDR) != 0;
	result.gain_map = (flags & LF_SCAN_GAIN_MAP) != 0;
	result.colour_primaries = (uint8_t)scanned->record.colour_primaries;
	result.colour_transfer = (uint8_t)scanned->record.colour_transfer;

	result.still = scanned;
	result.still_alloc = df_alloc();
	result.still_allocated = pack.allocated;

	still_thumbnails thumbnails = {0};
	if (want_thumbnail)
	{
		if (extras != NULL && extras->container_thumbnail != NULL)
		{
			thumbnails.surface = extras->container_thumbnail(extras->container_ctx, reader,
			                                                 &thumbnails.surface_orientation_applied);
		}

		const dd_view_u8 jfif_thumb = lf_scan_parts_bytes(scanned, LF_PART_JFIF_THUMBNAIL);
		if (jfif_thumb.len > 0 && jfif_thumb.len <= DF_MAX_BLOB_READ_BYTES)
		{
			thumbnails.image = df_load_image_file(jfif_thumb);
		}

		const dd_view_u8 tiff_thumb = lf_scan_parts_bytes(scanned, LF_PART_TIFF_THUMBNAIL);
		if (tiff_thumb.len > 16 && tiff_thumb.len <= DF_MAX_BLOB_READ_BYTES)
		{
			load_embedded_thumbnail(&thumbnails, tiff_thumb, decoder);
		}
	}

	if (df_file_scan_result_exif_bytes(&result).len > 0)
	{
		finish_with_exif(&result, &thumbnails, lf_scan_parts_bytes(scanned, LF_PART_EXIF_THUMBNAIL), want_thumbnail,
		                 decoder);
	}

	result.thumbnail_image = thumbnails.image;
	result.thumbnail_surface = thumbnails.surface;
	result.thumbnail_orientation_applied = thumbnails.surface_orientation_applied;
	return result;
}

df_file_scan_result df_scan_photo_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                           struct df_files* decoder)
{
	return df_scan_still_libfiles(reader, intent, want_thumbnail, decoder, NULL);
}

df_file_scan_result df_scan_photo(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                  struct df_files* decoder)
{
	df_file_scan_result result;
	df_file_scan_result_init(&result);
	if (reader == NULL || reader->size(reader->ctx) < sizeof(df_pack128))
	{
		return result;
	}

	uint8_t head[16] = {0};
	size_t got = 0;
	if (reader->read_at(reader->ctx, 0, dd_slice_u8_make(head, sizeof head), &got) != DD_OK || got < sizeof head)
	{
		return result;
	}

	const df_still_format* still = df_find_still_format(df_still_format_of(dd_view_u8_make(head, got)));
	if (still != NULL && still->scan != NULL)
	{
		result = still->scan(reader, intent, want_thumbnail, decoder);
	}
	return result;
}

/* ---- Audio and video scanning -------------------------------------------------------------------------------- */

static const lf_media_stream* first_media_stream(const lf_media_scan_result* scan, lf_media_stream_kind kind)
{
	const lf_media_stream_list streams = lf_media_scan_streams(scan);
	for (size_t i = 0; i < streams.len; ++i)
	{
		if (streams.p[i].kind == (uint32_t)kind)
		{
			return &streams.p[i];
		}
	}
	return NULL;
}

static const lf_embedded_image* cover_picture(const lf_media_scan_result* scan)
{
	const lf_embedded_image_list pictures = lf_media_scan_pictures(scan);
	for (size_t i = 0; i < pictures.len; ++i)
	{
		if (pictures.p[i].type == DF_ID3_FRONT_COVER)
		{
			return &pictures.p[i];
		}
	}
	for (size_t i = 0; i < pictures.len; ++i)
	{
		if (df_is_cover_art_picture_type(pictures.p[i].type))
		{
			return &pictures.p[i];
		}
	}
	return NULL;
}

static dd_string media_pixel_format_of(const lf_video_format* v)
{
	uint8_t name[LF_PICTURE_NAME_MAX] = {0};
	const size_t length = lf_video_format_pixel_format(v, dd_slice_u8_make(name, sizeof name));
	return df_intern(dd_string_make(name, length));
}

static uint32_t media_display_height(const lf_video_format* v)
{
	const uint32_t num = v->pixel_aspect_width;
	const uint32_t den = v->pixel_aspect_height;
	if (num == 0 || den == 0 || num == den || v->width == 0 || v->height == 0)
	{
		return v->height;
	}
	return (uint32_t)df_mul_div((int64_t)v->height, (int64_t)den, (int64_t)num);
}

static df_av_stream_type to_av_stream_type(uint32_t kind)
{
	switch ((lf_media_stream_kind)kind)
	{
	case LF_MEDIA_STREAM_KIND_VIDEO: return DF_AV_STREAM_VIDEO;
	case LF_MEDIA_STREAM_KIND_AUDIO: return DF_AV_STREAM_AUDIO;
	case LF_MEDIA_STREAM_KIND_SUBTITLE: return DF_AV_STREAM_SUBTITLE;
	case LF_MEDIA_STREAM_KIND_DATA: return DF_AV_STREAM_DATA;
	}
	return DF_AV_STREAM_DATA;
}

static dd_string format_tag_key(const dd_block* block, const lf_media_tag* tag, dd_slice_u8 buf)
{
	const dd_string key = dd_block_string(block, tag->key);
	if (tag->language.len == 0)
	{
		return df_text_copy(buf, key);
	}
	const dd_string lang = dd_block_string(block, tag->language);
	const int n = snprintf((char*)buf.p, buf.len, "%.*s (%.*s)", (int)key.len, (const char*)key.p, (int)lang.len,
	                       (const char*)lang.p);
	return dd_string_make(buf.p, n > 0 && (size_t)n < buf.len ? (size_t)n : 0);
}

static void describe_media_stream(const dd_block* block, const lf_media_stream* s, df_av_stream_info* row)
{
	const dd_string codec = dd_block_string(block, s->codec);
	if (codec.len > 0) row->codec = df_intern(codec);
	const dd_string codec_tag = dd_block_string(block, s->codec_tag);
	if (codec_tag.len > 0) row->fourcc = df_intern(codec_tag);
	const dd_string title = dd_block_string(block, s->title);
	if (title.len > 0) row->title = df_intern(title);
	const dd_string language = dd_block_string(block, s->language);
	if (language.len > 0) row->language = df_intern(language);
	row->is_commentary = (s->commentary != 0);
	row->is_audio_description = (s->audio_description != 0);

	if (s->kind == LF_MEDIA_STREAM_KIND_VIDEO)
	{
		row->pixel_format = media_pixel_format_of(&s->video);
		row->profile = df_intern(dd_block_string(block, s->video.profile));
		row->bit_depth = (int32_t)s->video.bit_depth;
		row->hdr_transfer = df_intern(lf_video_format_hdr_transfer(&s->video));
		row->rotation = s->video.rotation;

		const lf_video_format* v = &s->video;
		const bool no_matrix = (v->chroma == LF_CHROMA_FORMAT_RGB || v->chroma == LF_CHROMA_FORMAT_GRAY);
		if (row->color_primaries == 2) row->color_primaries = (int32_t)v->color_primaries;
		if (row->color_transfer == 2) row->color_transfer = (int32_t)v->transfer;
		if (row->color_matrix == 2) row->color_matrix = no_matrix ? 0 : (int32_t)v->matrix;
		if (!row->has_full_range && v->full_range != 0)
		{
			row->has_full_range = true;
			row->full_range = true;
		}
		if (ld_size_is_empty(row->coded_size)) row->coded_size = (ld_size){(int32_t)v->width, (int32_t)v->height};
		if (row->scan == DF_AV_SCAN_UNKNOWN && v->interlaced != 0) row->scan = DF_AV_SCAN_INTERLACED;
	}
	else if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO)
	{
		row->audio_sample_rate = (int32_t)s->audio.sample_rate;
		row->audio_channels = (int32_t)s->audio.channels;
		row->audio_sample_type = df_coded_sample_type(s->audio.bits_per_sample, s->audio.float_samples != 0);
		const dd_string profile = dd_block_string(block, s->audio.profile);
		if (profile.len > 0) row->profile = df_intern(profile);
	}
}

df_audio_sample_t df_coded_sample_type(uint32_t bits_per_sample, bool float_samples)
{
	if (bits_per_sample == 0) return DF_AUDIO_SAMPLE_NONE;
	if (float_samples) return bits_per_sample > 32 ? DF_AUDIO_SAMPLE_SIGNED_DOUBLE : DF_AUDIO_SAMPLE_SIGNED_FLOAT;
	if (bits_per_sample <= 8) return DF_AUDIO_SAMPLE_UNSIGNED_8BIT;
	if (bits_per_sample <= 16) return DF_AUDIO_SAMPLE_SIGNED_16BIT;
	if (bits_per_sample <= 24) return DF_AUDIO_SAMPLE_SIGNED_24BIT;
	if (bits_per_sample <= 32) return DF_AUDIO_SAMPLE_SIGNED_32BIT;
	return DF_AUDIO_SAMPLE_SIGNED_64BIT;
}

bool df_is_cover_art_picture_type(int32_t id3_type)
{
	return id3_type != 1 && id3_type != 2 && id3_type != 17;
}

df_media_scan_read df_scan_media_file(const sys_file* f, lf_scan_intent intent, bool want_cover_art)
{
	df_media_scan_read result;
	df_media_scan_read_init(&result);
	if (f == NULL || f->native == 0)
	{
		return result;
	}

	sys_file local_f = *f;
	const dd_file_reader reader = sys_file_reader(&local_f);
	lf_scan_options options = {0};
	options.intent = intent;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const lf_media_scan_result* scan = NULL;
	dd_error err = {0};
	const dd_status st = lf_scan_media(&reader, &options, &scratch, &pack, &scan, &err);
	dd_arena_free(&scratch);

	if (st != DD_OK || scan == NULL)
	{
		if (err.text[0] != '\0')
		{
			df_log(df_cs("df_scan_media_file"), df_cs(err.text));
		}
		if (pack.allocated && scan != NULL)
		{
			dd_block_free(&scan->block, df_alloc());
		}
		return result;
	}

	if (lf_error_record_status(&scan->error) != DD_OK && scan->format != LF_MEDIA_FORMAT_UNKNOWN)
	{
		df_log(df_cs("df_scan_media_file"), dd_block_string(&scan->block, scan->error.text));
	}

	if (want_cover_art && scan->success != 0)
	{
		const lf_embedded_image* picture = cover_picture(scan);
		if (picture != NULL)
		{
			const dd_view_u8 data = dd_block_bytes(&scan->block, picture->data);
			uint64_t file_size = 0;
			(void)sys_file_size(f, &file_size, NULL);

			if (data.len > 0)
			{
				(void)df_array_append(&result.cover_art, data);
			}
			else if (!lf_byte_range_empty(picture->location) && picture->location.size <= DF_MAX_COVER_ART_BYTES &&
			         picture->location.offset <= file_size &&
			         picture->location.size <= file_size - picture->location.offset)
			{
				const size_t sz = (size_t)picture->location.size;
				if (df_array_reserve(&result.cover_art, sz) == DD_OK)
				{
					size_t got = 0;
					if (sys_file_read_at(f, picture->location.offset, dd_slice_u8_make(result.cover_art.p, sz), &got,
					                     &err) == DD_OK &&
					    got == sz)
					{
						result.cover_art.count = got;
					}
				}
			}
		}
	}

	result.scan = scan;
	result.scan_alloc = df_alloc();
	result.scan_allocated = pack.allocated;
	return result;
}

const lf_media_scan_result* df_scan_media_reader(dd_file_reader reader, lf_scan_intent intent, bool inspect_structure)
{
	(void)inspect_structure;
	if (reader.read_at == NULL || reader.size == NULL)
	{
		return NULL;
	}

	lf_scan_options options = {0};
	options.intent = intent;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const lf_media_scan_result* scan = NULL;
	dd_error err = {0};
	const dd_status st = lf_scan_media(&reader, &options, &scratch, &pack, &scan, &err);
	dd_arena_free(&scratch);

	if (st != DD_OK || scan == NULL)
	{
		if (err.text[0] != '\0')
		{
			df_log(df_cs("df_scan_media_reader"), df_cs(err.text));
		}
		if (pack.allocated && scan != NULL)
		{
			dd_block_free(&scan->block, df_alloc());
		}
		return NULL;
	}

	return scan;
}

void df_apply_media_scan(df_file_scan_result* result, df_media_scan_read* read, bool stream_facts)
{
	if (read->scan == NULL || read->scan->success == 0)
	{
		return;
	}

	const lf_media_scan_result* scan = read->scan;
	const dd_view_u8 xmp = dd_block_bytes(&scan->block, scan->xmp);
	if (xmp.len > 0)
	{
		(void)df_array_append(&result->xmp_packet, xmp);
		result->has_xmp_packet = true;
	}
	if (read->cover_art.count > 0)
	{
		result->cover_art = df_load_image_file(df_array_bytes(&read->cover_art));
	}

	if (stream_facts)
	{
		const lf_media_stream_list streams = lf_media_scan_streams(scan);
		result->nb_streams = (uint32_t)streams.len;
		result->duration = (double)llround(scan->duration);
		if (scan->bit_rate > 0)
		{
			char br_buf[DF_SHORT_TEXT_CAP];
			result->bitrate = df_intern(
				df_format_bit_rate((int64_t)scan->bit_rate, dd_slice_of(br_buf, sizeof br_buf)));
		}

		const lf_media_stream* v = first_media_stream(scan, LF_MEDIA_STREAM_KIND_VIDEO);
		if (v != NULL)
		{
			const dd_string codec = dd_block_string(&scan->block, v->codec);
			if (codec.len > 0) result->video_codec = df_intern(codec);
			result->width = v->video.width;
			result->height = media_display_height(&v->video);
			const dd_string name = media_pixel_format_of(&v->video);
			if (name.len > 0) result->pixel_format = name;
			result->picture = lf_video_format_picture(&v->video);
			result->orientation = (dd_orientation)lf_video_format_orientation(&v->video);
			result->frame_rate = v->video.frame_rate;
			result->colour_primaries = (uint8_t)v->video.color_primaries;
			result->colour_transfer = (uint8_t)v->video.transfer;
		}

		const lf_media_stream* a = first_media_stream(scan, LF_MEDIA_STREAM_KIND_AUDIO);
		if (a != NULL)
		{
			const dd_string codec = dd_block_string(&scan->block, a->codec);
			if (codec.len > 0) result->audio_codec = df_intern(codec);
			result->audio_sample_rate = (int32_t)a->audio.sample_rate;
			result->audio_channels = (int32_t)a->audio.channels;
			result->audio_sample_type = df_coded_sample_type(a->audio.bits_per_sample, a->audio.float_samples != 0);
		}
	}

	result->media = read->scan;
	result->media_alloc = read->scan_alloc;
	result->media_allocated = read->scan_allocated;
	read->scan = NULL;
	read->scan_allocated = false;
}

void df_add_media_blocks(const lf_media_scan_result* scan, struct df_av_media_info* info, bool with_xmp)
{
	df_metadata_kv_list tags;
	df_metadata_kv_list_init(&tags);

	const lf_media_tag_list media_tags = lf_media_scan_tags(scan);
	for (size_t i = 0; i < media_tags.len; ++i)
	{
		char key_buf[DF_LINE_CAP];
		df_metadata_kv row = {0};
		row.key = format_tag_key(&scan->block, &media_tags.p[i], dd_slice_of(key_buf, sizeof key_buf));
		row.value = dd_block_string(&scan->block, media_tags.p[i].value);
		(void)df_metadata_kv_list_add(&tags, &row);
	}

	if (tags.items.count > 0)
	{
		append_metadata_block(info, DF_METADATA_MEDIA, &tags, 0, true, df_bytes_empty());
	}
	df_metadata_kv_list_free(&tags);

	const dd_view_u8 xmp = dd_block_bytes(&scan->block, scan->xmp);
	if (with_xmp && xmp.len > 0)
	{
		df_metadata_kv_list kv;
		df_metadata_kv_list_init(&kv);
		bool parsed = false;
		dd_error err = {0};
		(void)df_metadata_xmp_to_info(xmp, &kv, &parsed, &err);
		append_metadata_block(info, DF_METADATA_XMP, &kv, xmp.len, parsed, xmp);
		df_metadata_kv_list_free(&kv);
	}

	const lf_structure_row_list structure = lf_media_scan_structure(scan);
	if (structure.len != 0)
	{
		df_metadata_kv_list kv;
		df_metadata_kv_list_init(&kv);
		df_to_metadata_kv(&scan->block, structure, &kv);
		append_metadata_block(info, DF_METADATA_STRUCTURE, &kv, 0, true, df_bytes_empty());
		df_metadata_kv_list_free(&kv);
	}
}

void df_describe_media_streams(const lf_media_scan_result* scan, struct df_av_media_info* info)
{
	for (size_t i = 0; i < info->streams.count; ++i)
	{
		df_av_stream_info_free((df_av_stream_info*)df_array_at(&info->streams, i));
	}
	df_array_clear(&info->streams);

	const lf_media_stream_list streams = lf_media_scan_streams(scan);
	size_t audio_count = 0;

	for (size_t i = 0; i < streams.len; ++i)
	{
		const lf_media_stream* s = &streams.p[i];
		if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO)
		{
			++audio_count;
		}
		df_av_stream_info* row = (df_av_stream_info*)df_array_push(&info->streams);
		if (row == NULL)
		{
			break;
		}
		df_av_stream_info_init(row);
		row->index = (int32_t)i;
		row->type = to_av_stream_type(s->kind);
		describe_media_stream(&scan->block, s, row);

		const lf_media_tag_list tags = lf_block_media_tags(&scan->block, s->tags);
		for (size_t t = 0; t < tags.len; ++t)
		{
			char key_buf[DF_LINE_CAP];
			df_metadata_kv kv = {0};
			kv.key = format_tag_key(&scan->block, &tags.p[t], dd_slice_of(key_buf, sizeof key_buf));
			kv.value = dd_block_string(&scan->block, tags.p[t].value);
			(void)df_metadata_kv_list_add(&row->metadata, &kv);
		}
	}

	const lf_media_stream* v = first_media_stream(scan, LF_MEDIA_STREAM_KIND_VIDEO);
	const lf_media_stream* a = first_media_stream(scan, LF_MEDIA_STREAM_KIND_AUDIO);
	info->has_video = (v != NULL);
	info->has_audio = (a != NULL);
	info->has_multiple_audio_streams = (audio_count > 1);
	info->bitrate = (int64_t)scan->bit_rate;
	info->end = scan->duration;

	if (v != NULL)
	{
		info->video_codec = df_intern(dd_block_string(&scan->block, v->codec));
		info->pixel_format = media_pixel_format_of(&v->video);
		info->video_frame_rate = v->video.frame_rate;
		info->render_dimensions = (ld_size){(int32_t)v->video.width, (int32_t)v->video.height};
		info->display_dimensions = (ld_size){(int32_t)v->video.width, (int32_t)media_display_height(&v->video)};
		info->display_orientation = (dd_orientation)lf_video_format_orientation(&v->video);
	}

	if (a != NULL)
	{
		info->audio_codec = df_intern(dd_block_string(&scan->block, a->codec));
		info->audio_sample_rate = (int32_t)a->audio.sample_rate;
		info->audio_channels = (int32_t)a->audio.channels;
		info->audio_sample_type = df_coded_sample_type(a->audio.bits_per_sample, a->audio.float_samples != 0);
	}
}

void df_overlay_media_scan(const lf_media_scan_result* scan, struct df_av_media_info* info, dd_view_u64 stream_ids)
{
	if (scan == NULL || scan->success == 0)
	{
		return;
	}

	const lf_media_stream_list streams = lf_media_scan_streams(scan);
	int32_t ordinal[4] = {0};

	for (size_t i = 0; i < info->streams.count; ++i)
	{
		df_av_stream_info* row = (df_av_stream_info*)df_array_at(&info->streams, i);
		const int32_t kind_index = ordinal[(size_t)row->type]++;
		const uint64_t id = (i < stream_ids.len) ? stream_ids.p[i] : 0;
		const lf_media_stream* match = NULL;

		if (id != 0)
		{
			for (size_t s = 0; s < streams.len; ++s)
			{
				if (streams.p[s].id == id && to_av_stream_type(streams.p[s].kind) == row->type)
				{
					match = &streams.p[s];
					break;
				}
			}
		}

		if (match == NULL)
		{
			int32_t k = 0;
			for (size_t s = 0; s < streams.len; ++s)
			{
				if (to_av_stream_type(streams.p[s].kind) != row->type)
				{
					continue;
				}
				if (k++ == kind_index)
				{
					match = &streams.p[s];
					break;
				}
			}
		}

		if (match != NULL)
		{
			describe_media_stream(&scan->block, match, row);
		}
	}

	const lf_media_stream* v = first_media_stream(scan, LF_MEDIA_STREAM_KIND_VIDEO);
	if (v != NULL)
	{
		const dd_string codec = dd_block_string(&scan->block, v->codec);
		if (codec.len > 0) info->video_codec = df_intern(codec);
		const dd_string name = media_pixel_format_of(&v->video);
		if (name.len > 0) info->pixel_format = name;
	}

	const lf_media_stream* a = first_media_stream(scan, LF_MEDIA_STREAM_KIND_AUDIO);
	if (a != NULL)
	{
		const dd_string codec = dd_block_string(&scan->block, a->codec);
		if (codec.len > 0) info->audio_codec = df_intern(codec);
		info->audio_sample_type = df_coded_sample_type(a->audio.bits_per_sample, a->audio.float_samples != 0);
	}

	size_t write_idx = 0;
	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		df_metadata_block* blk = (df_metadata_block*)df_array_at(&info->metadata, i);
		if (blk->standard == DF_METADATA_FFMPEG || blk->standard == DF_METADATA_MEDIA ||
		    blk->standard == DF_METADATA_XMP || blk->standard == DF_METADATA_STRUCTURE)
		{
			df_metadata_block_free(blk);
		}
		else
		{
			if (write_idx != i)
			{
				df_metadata_block* dst = (df_metadata_block*)df_array_at(&info->metadata, write_idx);
				*dst = *blk;
			}
			++write_idx;
		}
	}
	info->metadata.count = write_idx;

	df_add_media_blocks(scan, info, true);
}

/* ---- .nfo files (Kodi, Jellyfin, Emby) ---------------------------------------------------------------------- */

typedef struct df_nfo_element
{
	dd_string name;
	dd_string text;
} df_nfo_element;

static dd_string decode_xml_entities_to_arena(dd_string s, dd_arena* arena)
{
	uint8_t* dst = (uint8_t*)dd_arena_alloc(arena, s.len + 1, 1);
	if (dst == NULL)
	{
		return s;
	}
	size_t out_len = 0;
	for (size_t i = 0; i < s.len;)
	{
		if (s.p[i] == '&')
		{
			size_t semi = i + 1;
			while (semi < s.len && s.p[semi] != ';' && semi - i < 16)
			{
				++semi;
			}
			if (semi < s.len && s.p[semi] == ';')
			{
				const dd_string ent = dd_string_make(s.p + i + 1, semi - (i + 1));
				if (dd_string_eq(ent, df_cs("amp")))
				{
					dst[out_len++] = '&';
					i = semi + 1;
					continue;
				}
				if (dd_string_eq(ent, df_cs("lt")))
				{
					dst[out_len++] = '<';
					i = semi + 1;
					continue;
				}
				if (dd_string_eq(ent, df_cs("gt")))
				{
					dst[out_len++] = '>';
					i = semi + 1;
					continue;
				}
				if (dd_string_eq(ent, df_cs("quot")))
				{
					dst[out_len++] = '"';
					i = semi + 1;
					continue;
				}
				if (dd_string_eq(ent, df_cs("apos")))
				{
					dst[out_len++] = '\'';
					i = semi + 1;
					continue;
				}
				if (ent.len >= 2 && ent.p[0] == '#')
				{
					uint32_t cp = 0;
					bool ok = false;
					if (ent.p[1] == 'x' || ent.p[1] == 'X')
					{
						uint64_t val = 0;
						ok = parse_hex_u64(dd_string_make(ent.p + 2, ent.len - 2), &val) && val <= 0x10FFFFu;
						cp = (uint32_t)val;
					}
					else
					{
						int64_t val = 0;
						ok = parse_i64(dd_string_make(ent.p + 1, ent.len - 1), &val) && val > 0 && val <= 0x10FFFF;
						cp = (uint32_t)val;
					}
					if (ok)
					{
						uint8_t utf8[4];
						const size_t n = txt_utf8_encode(cp, dd_slice_of(utf8, sizeof utf8));
						if (out_len + n <= s.len)
						{
							memcpy(dst + out_len, utf8, n);
							out_len += n;
						}
						i = semi + 1;
						continue;
					}
				}
			}
		}
		dst[out_len++] = s.p[i++];
	}
	dst[out_len] = '\0';
	return dd_string_make(dst, out_len);
}

static dd_string nfo_element_text(dd_string content, dd_arena* arena)
{
	content = txt_str_trim(content);
	const dd_string cdata_open = df_cs("<![CDATA[");
	const dd_string cdata_close = df_cs("]]>");
	if (content.len >= cdata_open.len + cdata_close.len && memcmp(content.p, cdata_open.p, cdata_open.len) == 0 &&
	    memcmp(content.p + content.len - cdata_close.len, cdata_close.p, cdata_close.len) == 0)
	{
		return dd_string_make(content.p + cdata_open.len, content.len - cdata_open.len - cdata_close.len);
	}
	return decode_xml_entities_to_arena(content, arena);
}

static size_t find_char_from(dd_string text, uint8_t ch, size_t from)
{
	for (size_t i = from; i < text.len; ++i)
	{
		if (text.p[i] == ch)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static size_t find_sub_from(dd_string text, dd_string needle, size_t from)
{
	if (needle.len == 0 || text.len < needle.len || from > text.len - needle.len)
	{
		return SIZE_MAX;
	}
	for (size_t i = from; i <= text.len - needle.len; ++i)
	{
		if (memcmp(text.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static dd_string read_nfo_elements(dd_string text, dd_arena* arena, df_array* out_elements)
{
	dd_string root = df_string_empty();
	dd_string child = df_string_empty();
	bool child_holds_elements = false;
	size_t content_start = 0;
	int32_t depth = 0;
	size_t i = 0;

	while (i < text.len)
	{
		const size_t open = find_char_from(text, '<', i);
		if (open == SIZE_MAX)
		{
			break;
		}

		if (open + 9 <= text.len && memcmp(text.p + open, "<![CDATA[", 9) == 0)
		{
			const size_t end = find_sub_from(text, df_cs("]]>"), open + 9);
			i = (end == SIZE_MAX) ? text.len : end + 3;
			continue;
		}

		if (open + 4 <= text.len && memcmp(text.p + open, "<!--", 4) == 0)
		{
			const size_t end = find_sub_from(text, df_cs("-->"), open + 4);
			i = (end == SIZE_MAX) ? text.len : end + 3;
			continue;
		}

		const size_t close = find_char_from(text, '>', open + 1);
		if (close == SIZE_MAX)
		{
			break;
		}

		const dd_string tag = dd_string_make(text.p + open + 1, close - (open + 1));
		i = close + 1;

		if (tag.len == 0 || tag.p[0] == '?' || tag.p[0] == '!')
		{
			continue;
		}

		if (tag.p[0] == '/')
		{
			--depth;
			if (depth == 1 && child.len > 0)
			{
				if (!child_holds_elements)
				{
					df_nfo_element* el = (df_nfo_element*)df_array_push(out_elements);
					if (el != NULL)
					{
						el->name = child;
						el->text = nfo_element_text(dd_string_make(text.p + content_start, open - content_start),
						                            arena);
					}
				}
				child = df_string_empty();
			}
			if (depth <= 0)
			{
				break;
			}
			continue;
		}

		const bool self_closing = (tag.p[tag.len - 1] == '/');
		size_t name_len = 0;
		while (name_len < tag.len)
		{
			const uint8_t c = tag.p[name_len];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '/')
			{
				break;
			}
			++name_len;
		}
		if (name_len == 0)
		{
			continue;
		}
		const dd_string name = dd_string_make(tag.p, name_len);

		if (depth == 0)
		{
			root = name;
			if (self_closing)
			{
				break;
			}
			depth = 1;
		}
		else if (depth == 1)
		{
			if (self_closing)
			{
				continue;
			}
			child = name;
			child_holds_elements = false;
			content_start = i;
			depth = 2;
		}
		else
		{
			child_holds_elements = true;
			if (!self_closing)
			{
				++depth;
			}
		}
	}

	return root;
}

static int32_t nfo_to_int(dd_string s, int32_t fallback)
{
	int64_t val = 0;
	if (parse_i64(txt_str_trim(s), &val) && val >= INT32_MIN && val <= INT32_MAX)
	{
		return (int32_t)val;
	}
	return fallback;
}

static int64_t nfo_date(dd_string s)
{
	const dd_string trimmed = txt_str_trim(s);
	if (trimmed.len == 0)
	{
		return 0;
	}

	int32_t parts[3] = {0, 0, 0};
	size_t part_count = 0;
	size_t pos = 0;
	while (pos < trimmed.len && part_count < 3)
	{
		size_t end = pos;
		while (end < trimmed.len && trimmed.p[end] != '-' && trimmed.p[end] != '/')
		{
			++end;
		}
		parts[part_count++] = nfo_to_int(dd_string_make(trimmed.p + pos, end - pos), 0);
		pos = end + 1;
	}

	const int32_t year = parts[0];
	const int32_t month = parts[1];
	const int32_t day = parts[2];

	if (year <= 1800 || year >= 2100)
	{
		return 0;
	}
	if (month < 1 || month > 12 || day < 1 || day > 31)
	{
		return (int64_t)txt_date_from_day((txt_day){year, 1, 1, 0, 0, 0}).intervals;
	}
	const txt_date d = txt_date_from_day((txt_day){year, month, day, 0, 0, 0});
	if (d.intervals == 0)
	{
		return (int64_t)txt_date_from_day((txt_day){year, 1, 1, 0, 0, 0}).intervals;
	}
	return (int64_t)d.intervals;
}

static void reset_nfo(df_nfo_details* out)
{
	memset(out, 0, sizeof *out);
	out->season = -1;
	out->episode = -1;
}

static void read_nfo_file(dd_string path, df_nfo_details* out)
{
	reset_nfo(out);
	if (!path_exists(path))
	{
		return;
	}

	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	sys_file f = {0};
	dd_error err = {0};
	if (sys_file_open(path, mode, &f, &err) != DD_OK)
	{
		return;
	}

	uint64_t len = 0;
	if (sys_file_size(&f, &len, &err) != DD_OK || len == 0 || len > DF_MAX_NFO_BYTES)
	{
		sys_file_close(&f);
		return;
	}

	uint8_t* buf = (uint8_t*)dd_alloc(df_alloc(), (size_t)len);
	if (buf == NULL)
	{
		sys_file_close(&f);
		return;
	}

	size_t got = 0;
	const dd_status st = sys_file_read_at(&f, 0, dd_slice_u8_make(buf, (size_t)len), &got, &err);
	sys_file_close(&f);
	if (st != DD_OK || got != (size_t)len)
	{
		dd_free(df_alloc(), buf, (size_t)len);
		return;
	}

	dd_string raw = dd_string_make(buf, got);
	if (raw.len >= 3 && raw.p[0] == 0xEF && raw.p[1] == 0xBB && raw.p[2] == 0xBF)
	{
		raw.p += 3;
		raw.len -= 3;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16 * 1024);
	const dd_string utf8 = df_subtitle_text_as_utf8(raw, &arena);
	df_parse_nfo(utf8, out);
	dd_arena_free(&arena);
	dd_free(df_alloc(), buf, (size_t)len);
}

typedef struct df_show_title_cache
{
	sys_mutex lock;
	bool lock_init;
	char folder[DF_PATH_CAP];
	char title[DF_LINE_CAP];
	uint64_t cached_ms;
} df_show_title_cache;

static df_show_title_cache g_show_title_cache;

static dd_string cached_show_title(dd_string folder, dd_slice_u8 out)
{
	const uint64_t cache_ms = 60 * 1000;
	const uint64_t now = df_now_ms();

	if (!g_show_title_cache.lock_init)
	{
		g_show_title_cache.lock_init = true;
	}

	sys_mutex_lock_exclusive(&g_show_title_cache.lock);
	if (dd_string_eq(df_cs(g_show_title_cache.folder), folder) && now - g_show_title_cache.cached_ms < cache_ms)
	{
		const dd_string cached = df_text_copy(out, df_cs(g_show_title_cache.title));
		sys_mutex_unlock_exclusive(&g_show_title_cache.lock);
		return cached;
	}
	sys_mutex_unlock_exclusive(&g_show_title_cache.lock);

	char title_buf[DF_LINE_CAP];
	title_buf[0] = '\0';
	dd_string found_title = df_string_empty();
	const dd_allocator* alloc = df_alloc();
	df_nfo_details* show = (df_nfo_details*)dd_alloc(alloc, sizeof *show);
	if (show == NULL)
	{
		df_log_once(df_cs("cached_show_title"), df_cs("Not enough memory to read tvshow.nfo"));
		return df_string_empty();
	}

	const dd_string candidates[2] = {folder, sys_path_folder(folder)};
	for (size_t i = 0; i < 2; ++i)
	{
		if (candidates[i].len == 0)
		{
			continue;
		}
		char nfo_path_buf[DF_PATH_CAP];
		const dd_string nfo_path = combine_path(candidates[i], df_cs("tvshow.nfo"),
		                                        dd_slice_of(nfo_path_buf, sizeof nfo_path_buf));
		read_nfo_file(nfo_path, show);
		if (show->type == DF_NFO_SHOW && show->title[0] != '\0')
		{
			found_title = df_text_copy(dd_slice_of(title_buf, sizeof title_buf), df_cs(show->title));
			break;
		}
	}
	dd_free(alloc, show, sizeof *show);

	sys_mutex_lock_exclusive(&g_show_title_cache.lock);
	df_path_copy(dd_slice_of(g_show_title_cache.folder, sizeof g_show_title_cache.folder), folder);
	df_text_copy(dd_slice_of(g_show_title_cache.title, sizeof g_show_title_cache.title), found_title);
	g_show_title_cache.cached_ms = now;
	sys_mutex_unlock_exclusive(&g_show_title_cache.lock);

	return df_text_copy(out, found_title);
}

bool df_is_named_for_its_folder(dd_string stem, dd_string folder)
{
	const df_media_name_props film = df_scan_info_from_title(stem);
	const df_media_name_props named = df_scan_info_from_title(folder);
	if (film.title[0] == '\0' || !df_text_ieq(df_cs(film.title), df_cs(named.title)))
	{
		return false;
	}
	return film.year == 0 || named.year == 0 || film.year == named.year;
}

void df_parse_nfo(dd_string text, df_nfo_details* out)
{
	reset_nfo(out);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16 * 1024);
	df_array elements;
	df_array_init(&elements, sizeof(df_nfo_element));

	const dd_string root = read_nfo_elements(text, &arena, &elements);

	if (df_text_ieq(root, df_cs("movie")))
	{
		out->type = DF_NFO_FILM;
	}
	else if (df_text_ieq(root, df_cs("episodedetails")))
	{
		out->type = DF_NFO_EPISODE;
	}
	else if (df_text_ieq(root, df_cs("tvshow")))
	{
		out->type = DF_NFO_SHOW;
	}
	else if (df_text_ieq(root, df_cs("musicvideo")))
	{
		out->type = DF_NFO_MUSIC_VIDEO;
	}
	else
	{
		df_array_free(&elements);
		dd_arena_free(&arena);
		return;
	}

	dd_string outline = df_string_empty();
	const dd_slice_u8 genres = dd_slice_of(out->genre, sizeof out->genre);

	for (size_t i = 0; i < elements.count; ++i)
	{
		const df_nfo_element* el = (const df_nfo_element*)df_array_at(&elements, i);
		if (el->text.len == 0)
		{
			continue;
		}
		if (df_text_ieq(el->name, df_cs("title")) && out->title[0] == '\0')
		{
			df_text_copy(dd_slice_of(out->title, sizeof out->title), el->text);
		}
		else if (df_text_ieq(el->name, df_cs("showtitle")) && out->show[0] == '\0')
		{
			df_text_copy(dd_slice_of(out->show, sizeof out->show), el->text);
		}
		else if (df_text_ieq(el->name, df_cs("plot")) && out->plot[0] == '\0')
		{
			df_text_copy(dd_slice_of(out->plot, sizeof out->plot), el->text);
		}
		else if (df_text_ieq(el->name, df_cs("outline")) && outline.len == 0)
		{
			outline = el->text;
		}
		else if (df_text_ieq(el->name, df_cs("genre")))
		{
			if (out->genre[0] != '\0')
			{
				df_text_append(genres, df_cs(", "));
			}
			df_text_append(genres, el->text);
		}
		else if (df_text_ieq(el->name, df_cs("studio")) && out->studio[0] == '\0')
		{
			df_text_copy(dd_slice_of(out->studio, sizeof out->studio), el->text);
		}
		else if (df_text_ieq(el->name, df_cs("year")))
		{
			out->year = df_clamp_i32(nfo_to_int(el->text, 0), 0, 9999);
		}
		else if (df_text_ieq(el->name, df_cs("season")))
		{
			out->season = nfo_to_int(el->text, -1);
		}
		else if (df_text_ieq(el->name, df_cs("episode")))
		{
			out->episode = nfo_to_int(el->text, -1);
		}
		else if ((df_text_ieq(el->name, df_cs("premiered")) || df_text_ieq(el->name, df_cs("aired"))) &&
		         out->released == 0)
		{
			out->released = nfo_date(el->text);
		}
	}

	if (out->plot[0] == '\0' && outline.len != 0)
	{
		df_text_copy(dd_slice_of(out->plot, sizeof out->plot), outline);
	}
	if (out->year <= 1800 || out->year >= 2100)
	{
		if (out->released != 0)
		{
			const txt_day d = txt_date_to_day((txt_date){(uint64_t)out->released});
			out->year = d.year;
		}
		else
		{
			out->year = 0;
		}
	}
	if (out->season < 0 || out->season > 9999)
	{
		out->season = -1;
	}
	if (out->episode < 0 || out->episode > 32767)
	{
		out->episode = -1;
	}
	if (out->type == DF_NFO_SHOW)
	{
		df_text_copy(dd_slice_of(out->show, sizeof out->show), df_cs(out->title));
	}

	df_array_free(&elements);
	dd_arena_free(&arena);
}

void df_read_video_nfo(dd_string video_path, df_nfo_details* out)
{
	const dd_string folder = sys_path_folder(video_path);
	const dd_string stem = path_stem(video_path);

	char nfo_name_buf[DF_NAME_CAP];
	df_text_copy(dd_slice_of(nfo_name_buf, sizeof nfo_name_buf), stem);
	const dd_string nfo_name = df_text_append(dd_slice_of(nfo_name_buf, sizeof nfo_name_buf), df_cs(".nfo"));
	char nfo_path_buf[DF_PATH_CAP];
	const dd_string nfo_path = combine_path(folder, nfo_name, dd_slice_of(nfo_path_buf, sizeof nfo_path_buf));

	read_nfo_file(nfo_path, out);

	if (df_nfo_details_is_empty(out) && df_is_named_for_its_folder(stem, sys_path_file_name(folder)))
	{
		const dd_string movie_nfo = combine_path(folder, df_cs("movie.nfo"),
		                                         dd_slice_of(nfo_path_buf, sizeof nfo_path_buf));
		read_nfo_file(movie_nfo, out);
		if (out->type != DF_NFO_FILM)
		{
			reset_nfo(out);
		}
	}

	const bool is_episode = out->type == DF_NFO_EPISODE ||
	                        (df_nfo_details_is_empty(out) && df_scan_info_from_title(stem).has_episode);

	if (is_episode && out->show[0] == '\0')
	{
		const dd_string show = cached_show_title(folder, dd_slice_of(out->show, sizeof out->show));
		if (show.len > 0 && df_nfo_details_is_empty(out))
		{
			out->type = DF_NFO_EPISODE;
		}
	}
}

static void apply_nfo(df_item_metadata* md, df_item_details* details, const df_nfo_details* nfo)
{
	if (df_nfo_details_is_empty(nfo) || nfo->type == DF_NFO_SHOW)
	{
		return;
	}
	if (nfo->title[0] != '\0') md->title = strip_and_intern(df_cs(nfo->title));
	if (nfo->plot[0] != '\0') details->synopsis = strip_and_intern(df_cs(nfo->plot));
	if (nfo->genre[0] != '\0') details->genre = strip_and_intern(df_cs(nfo->genre));
	if (nfo->studio[0] != '\0') details->publisher = strip_and_intern(df_cs(nfo->studio));
	if (nfo->year != 0) md->year = (uint16_t)nfo->year;

	if (nfo->type == DF_NFO_EPISODE)
	{
		if (nfo->show[0] != '\0') details->show = strip_and_intern(df_cs(nfo->show));
		if (nfo->season >= 0) details->season = (uint16_t)nfo->season;
		if (nfo->episode > 0) details->episode = df_number_pair(nfo->episode, 0);
	}

	if (nfo->type == DF_NFO_MUSIC_VIDEO)
	{
		return;
	}

	if (df_date_is_valid(nfo->released))
	{
		df_date_pack_add(&md->dates, DF_DATE_SOURCE_MEDIA_MANAGER, nfo->released, DF_DATE_PACK_NO_OFFSET);
	}
	else if (nfo->year != 0)
	{
		const txt_date yd = txt_date_from_day((txt_day){nfo->year, 1, 1, 0, 0, 0});
		df_date_pack_add(&md->dates, DF_DATE_SOURCE_MEDIA_MANAGER, (int64_t)yd.intervals, DF_DATE_PACK_NO_OFFSET);
	}
}

void df_apply_nfo(df_item_metadata* md, const df_nfo_details* nfo)
{
	df_item_details details = *df_item_details_of(md);
	apply_nfo(md, &details, nfo);
	df_item_metadata_set_details(md, &details);
}

/* ---- JPEG lossless turn, gain maps, renditions, JPEG/PNG/WebP/PSD codecs ------------------------------------- */

dd_status df_turn_jpeg_losslessly(lf_jpeg_transformer* transformer, lf_jpeg_encoder* encoder, dd_view_u8 src,
                                  draw_simple_transform transform, df_array* out_bytes, bool* over_budget,
                                  dd_error* error)
{
	df_array_clear(out_bytes);
	if (over_budget != NULL)
	{
		*over_budget = false;
	}
	/* A df_files whose codecs could not be made (df_files_init) has neither. */
	if (transformer == NULL || encoder == NULL)
	{
		df_log(df_cs("df_turn_jpeg_losslessly"), df_cs("no JPEG codecs"));
		return dd_fail(error, DD_NO_MEMORY, df_cs("the JPEG codecs could not be made"));
	}

	const dd_orientation orientation = (dd_orientation)((int32_t)transform + 1);
	const int64_t max_bytes = df_render_max_decode_bytes();
	const uint64_t budget = max_bytes > 0 ? (uint64_t)max_bytes : 0;

	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), src.len + 4096);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);

	lf_lossless_turn turned = {0};
	dd_error local_err = {0};
	dd_error* err = error != NULL ? error : &local_err;
	const dd_status st = lf_jpeg_transformer_turn(transformer, src, encoder, orientation, budget, &writer, &turned,
	                                              err);

	if (turned.out_of_memory)
	{
		dd_arena_free(&out_arena);
		return DD_NO_MEMORY;
	}
	if (turned.invalid && !turned.truncated)
	{
		dd_arena_free(&out_arena);
		if (err->text[0] != '\0')
		{
			df_log(df_cs("df_turn_jpeg_losslessly"), df_cs(err->text));
		}
		return st != DD_OK ? st : DD_MALFORMED;
	}
	if (turned.over_budget)
	{
		char msg[256];
		snprintf(msg, sizeof msg, "rotate of %" PRIu32 " x %" PRIu32 " needs %" PRId64 ", over the %" PRId64 " budget",
		         turned.width, turned.height, turned.workspace_bytes, max_bytes);
		df_log(df_cs("df_turn_jpeg_losslessly"), df_cs(msg));
		if (over_budget != NULL)
		{
			*over_budget = true;
		}
		dd_arena_free(&out_arena);
		return DD_OK;
	}
	if (turned.unsupported || turned.truncated)
	{
		dd_arena_free(&out_arena);
		return DD_OK;
	}

	if (st == DD_OK)
	{
		(void)df_array_append(out_bytes, dd_memory_file_bytes(&mf));
	}
	dd_arena_free(&out_arena);
	return st;
}

df_image* df_sdr_rendition(const df_image* signal, const lf_hdr_description* hdr, bool wide)
{
	if (signal == NULL || hdr == NULL || !draw_pixel_is_wide(signal->pixels.format))
	{
		return NULL;
	}
	const bool alpha = draw_pixel_has_alpha(signal->pixels.format);
	const dd_pixel_format format = wide ? signal->pixels.format : (alpha ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8);
	df_image* out = df_image_create(format, signal->pixels.width, signal->pixels.height);
	if (out == NULL)
	{
		return NULL;
	}
	out->orientation = signal->orientation;

	const dd_image_view view = df_libfiles_view_as(signal, alpha ? DD_PIXEL_RGBA16 : DD_PIXEL_RGBX16);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_error err = {0};
	const dd_status st = lf_map_hdr_to_sdr(&view, hdr, &scratch, out->pixels, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_image_release(out);
		return NULL;
	}
	return out;
}

bool df_libfiles_view(const df_image* s, dd_image_view* out)
{
	if (s == NULL || out == NULL)
	{
		return false;
	}
	if (!draw_pixel_is_packed(s->pixels.format) && !draw_pixel_is_wide(s->pixels.format))
	{
		return false;
	}
	*out = df_image_view(s);
	return true;
}

dd_image_view df_libfiles_view_as(const df_image* s, dd_pixel_format format)
{
	dd_image_view view = df_image_view(s);
	view.format = format;
	return view;
}

const df_image* df_profile_rendition(const df_image* pixels, dd_view_u8 profile, bool wide)
{
	if (pixels == NULL || profile.len == 0)
	{
		return df_image_retain(pixels);
	}
	dd_image_view view = {0};
	if (!df_libfiles_view(pixels, &view))
	{
		return df_image_retain(pixels);
	}
	df_image* out = df_image_create(pixels->pixels.format, pixels->pixels.width, pixels->pixels.height);
	if (out == NULL)
	{
		return NULL;
	}
	out->orientation = pixels->orientation;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_error err = {0};
	const dd_status st = lf_map_icc_to_srgb(&view, profile, &scratch, out->pixels, &err);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_image_release(out);
		return df_image_retain(pixels);
	}
	if (!wide && draw_pixel_is_wide(out->pixels.format))
	{
		const dd_pixel_format fmt8 = draw_pixel_has_alpha(out->pixels.format) ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8;
		df_image* narrowed = df_image_create(fmt8, out->pixels.width, out->pixels.height);
		if (narrowed != NULL && draw_surface_to_8_bit(df_image_view(out), narrowed->pixels) == DD_OK)
		{
			narrowed->orientation = out->orientation;
			df_image_release(out);
			return narrowed;
		}
		df_image_release(narrowed);
	}
	return out;
}

bool df_load_jpeg_gain_map(dd_view_u8 jpeg, df_gain_map_surface* out)
{
	df_gain_map_surface_init(out);
	const dd_view_u8 found = lf_find_jpeg_gain_map(jpeg);
	if (found.len == 0)
	{
		return false;
	}

	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return false;
	}
	df_image* pixels = df_files_bytes_to_surface(&ff, found, (ld_size){0, 0}, false, DF_DECODE_INTENT_DISPLAY);
	df_files_free(&ff);
	if (pixels == NULL || !draw_pixel_is_packed(pixels->pixels.format))
	{
		df_image_release(pixels);
		return false;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	lf_gain_map_metadata metadata = {0};
	if (lf_read_jpeg_gain_map_metadata(found, &scratch, &metadata))
	{
		dd_arena_free(&scratch);
		out->pixels = pixels;
		out->metadata = metadata;
		return true;
	}

	const lf_scan_parts* map_scan = NULL;
	bool map_alloc = false;
	const lf_scan_parts* photo_scan = NULL;
	bool photo_alloc = false;
	dd_error err = {0};
	double headroom = 0.0;
	bool ok = false;

	if (df_scan_memory(found, df_alloc(), &map_scan, &map_alloc, &err) == DD_OK &&
	    df_scan_memory(jpeg, df_alloc(), &photo_scan, &photo_alloc, &err) == DD_OK && map_scan != NULL &&
	    photo_scan != NULL)
	{
		if (lf_apple_gain_map_headroom(lf_scan_parts_bytes(map_scan, LF_PART_XMP),
		                               lf_scan_parts_bytes(photo_scan, LF_PART_EXIF), &scratch, &headroom))
		{
			out->pixels = pixels;
			out->metadata = lf_convert_apple_gain_map(pixels->pixels, headroom);
			ok = true;
		}
	}

	if (photo_alloc && photo_scan != NULL) dd_block_free(&photo_scan->block, df_alloc());
	if (map_alloc && map_scan != NULL) dd_block_free(&map_scan->block, df_alloc());
	dd_arena_free(&scratch);
	if (!ok)
	{
		df_image_release(pixels);
	}
	return ok;
}

static const df_image* narrow_to_8_bit(const df_image* surface, bool* out_release)
{
	*out_release = false;
	if (surface == NULL)
	{
		return NULL;
	}
	if (!draw_pixel_is_wide(surface->pixels.format))
	{
		return surface;
	}
	const dd_pixel_format fmt8 = draw_pixel_has_alpha(surface->pixels.format) ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8;
	df_image* narrowed = df_image_create(fmt8, surface->pixels.width, surface->pixels.height);
	if (narrowed == NULL || draw_surface_to_8_bit(df_image_view(surface), narrowed->pixels) != DD_OK)
	{
		df_image_release(narrowed);
		return NULL;
	}
	narrowed->orientation = surface->orientation;
	*out_release = true;
	return narrowed;
}

df_encoded_image* df_save_jpeg(const df_image* surface, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, lf_jpeg_encoder* encoder, dd_error* error)
{
	if (error != NULL)
	{
		memset(error, 0, sizeof *error);
	}
	const df_file_encode_params defaults = df_file_encode_params_default();
	if (params == NULL)
	{
		params = &defaults;
	}
	bool release_in = false;
	const df_image* surface_in = narrow_to_8_bit(surface, &release_in);
	if (surface_in == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, df_cs("invalid surface"));
		return NULL;
	}

	const dd_orientation orientation_in = surface_in->orientation;
	lf_jpeg_options options = lf_jpeg_options_default();
	options.quality = params->jpeg_save_quality;
	options.source = params->jpeg_source;

	lf_jpeg_encoder* own = NULL;
	if (encoder == NULL)
	{
		if (lf_jpeg_encoder_create(df_alloc(), &own) != DD_OK)
		{
			if (release_in) df_image_release(surface_in);
			(void)dd_fail(error, DD_NO_MEMORY, df_cs("out of memory"));
			return NULL;
		}
		encoder = own;
	}

	dd_image_view view = df_libfiles_view_as(surface_in, DD_PIXEL_BGRX8);
	view.orientation = orientation_in;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	dd_error local_err = {0};
	dd_error* err = error != NULL ? error : &local_err;

	const dd_status st = lf_jpeg_encoder_encode(encoder, &view, metadata, &options, &scratch, &writer, NULL, err);
	df_encoded_image* result = NULL;
	if (st == DD_OK)
	{
		const ld_size dims = {(int32_t)lf_jpeg_encoder_width(encoder), (int32_t)lf_jpeg_encoder_height(encoder)};
		result = df_encoded_image_make(dd_memory_file_bytes(&mf), dims, DF_IMAGE_FORMAT_JPEG, orientation_in);
	}
	else if (err->text[0] != '\0')
	{
		df_log(df_cs("df_save_jpeg"), df_cs(err->text));
	}

	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	if (own != NULL) lf_jpeg_encoder_destroy(own, df_alloc());
	if (release_in) df_image_release(surface_in);
	return result;
}

df_encoded_image* df_save_png(const df_image* surface_in, const lf_embedded_metadata* metadata,
                              const lf_hdr_description* hdr, dd_error* error)
{
	if (error != NULL)
	{
		memset(error, 0, sizeof *error);
	}
	if (surface_in == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, df_cs("invalid surface"));
		return NULL;
	}

	const ld_size dims = {surface_in->pixels.width, surface_in->pixels.height};
	dd_pixel_format format = DD_PIXEL_BGRA8;
	switch (surface_in->pixels.format)
	{
	case DD_PIXEL_BGRX8: format = DD_PIXEL_BGRX8; break;
	case DD_PIXEL_RGBX16: format = DD_PIXEL_RGBX16; break;
	case DD_PIXEL_RGBA16: format = DD_PIXEL_RGBA16; break;
	case DD_PIXEL_BGRA8:
	case DD_PIXEL_GRAY8:
	case DD_PIXEL_NV12:
	case DD_PIXEL_P010:
	default: break;
	}

	const dd_image_view view = df_libfiles_view_as(surface_in, format);
	lf_embedded_metadata embedded = metadata != NULL ? *metadata : (lf_embedded_metadata){0};
	embedded.has_hdr = (hdr != NULL);
	if (hdr != NULL)
	{
		embedded.hdr = *hdr;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	dd_error local_err = {0};
	dd_error* err = error != NULL ? error : &local_err;

	const dd_status st = lf_encode_png(&view, &embedded, df_alloc(), &scratch, &writer, NULL, err);
	df_encoded_image* result = NULL;
	if (st == DD_OK)
	{
		result = df_encoded_image_make(dd_memory_file_bytes(&mf), dims, DF_IMAGE_FORMAT_PNG, surface_in->orientation);
	}
	else if (err->text[0] != '\0')
	{
		df_log_once(df_cs("df_save_png"), df_cs(err->text));
	}

	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	return result;
}

typedef struct df_png_sink
{
	df_image* surface;
	bool over_budget;
	bool over_budget_wide;
} df_png_sink;

static dd_image_slice png_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	df_png_sink* self = (df_png_sink*)ctx;
	const ld_size dimensions = {(int32_t)frame->width, (int32_t)frame->height};
	const dd_pixel_format format = frame->format == DD_PIXEL_RGBA16   ? DD_PIXEL_RGBA16
	                               : frame->format == DD_PIXEL_RGBX16 ? DD_PIXEL_RGBX16
	                                                                  : DD_PIXEL_BGRA8;
	const int32_t bpp = draw_pixel_is_wide(format) ? 8 : 4;
	if (df_reject_over_budget_source(NULL, dimensions, df_cs("PNG"), bpp))
	{
		self->over_budget = true;
		self->over_budget_wide = draw_pixel_is_wide(format);
		return (dd_image_slice){0};
	}

	df_image* s = df_image_create(format, dimensions.width, dimensions.height);
	if (s == NULL)
	{
		return (dd_image_slice){0};
	}
	self->surface = s;
	return s->pixels;
}

df_image* df_load_png(dd_view_u8 data, bool wide, df_picture_signal* edit, bool map_to_srgb)
{
	static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
	if (data.len < 8 || memcmp(signature, data.p, sizeof signature) != 0)
	{
		return NULL;
	}

	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);

	df_png_sink sink_state = {0};
	lf_image_sink sink = {0};
	sink.ctx = &sink_state;
	sink.allocate = png_sink_allocate;

	lf_decode_options options = lf_decode_options_default();
	options.allow_16bit = wide;
	options.keep_hdr = wide && (edit != NULL);
	options.map_to_srgb = map_to_srgb;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	lf_decode_outcome outcome = {0};
	dd_error err = {0};
	const dd_status st = lf_decode(&reader, &options, df_alloc(), &scratch, &sink, &outcome, &err);
	dd_arena_free(&scratch);

	if (sink_state.over_budget)
	{
		df_image_release(sink_state.surface);
		if (!sink_state.over_budget_wide)
		{
			return NULL;
		}
		df_picture_signal narrowed;
		df_picture_signal_init(&narrowed);
		df_image* narrow = df_load_png(data, false, edit != NULL ? &narrowed : NULL, map_to_srgb);
		if (edit != NULL)
		{
			edit->narrowed = true;
			edit->tone_mapped = narrowed.tone_mapped;
		}
		df_picture_signal_free(&narrowed);
		return narrow;
	}

	if (st != DD_OK)
	{
		df_image_release(sink_state.surface);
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

	if (sink_state.surface != NULL)
	{
		sink_state.surface->orientation = outcome.frame.orientation;
	}
	return sink_state.surface;
}

typedef struct df_webp_sink
{
	df_image* surface;
} df_webp_sink;

static dd_image_slice webp_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	df_webp_sink* self = (df_webp_sink*)ctx;
	const ld_size source = {(int32_t)frame->source_width, (int32_t)frame->source_height};
	if (df_reject_over_budget_source(NULL, source, df_cs("WEBP"), 4))
	{
		return (dd_image_slice){0};
	}

	const ld_size dimensions = {(int32_t)frame->width, (int32_t)frame->height};
	const dd_pixel_format fmt = (frame->format == DD_PIXEL_NV12)
	                                ? DD_PIXEL_NV12
	                                : ((frame->format == DD_PIXEL_BGRA8) ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8);
	df_image* s = df_image_create(fmt, dimensions.width, dimensions.height);
	if (s == NULL)
	{
		return (dd_image_slice){0};
	}
	if (fmt == DD_PIXEL_NV12)
	{
		s->limited_range = frame->limited_range;
	}
	self->surface = s;
	return s->pixels;
}

df_image* df_load_webp(dd_view_u8 data, bool can_use_yuv, ld_size target_extent, bool map_to_srgb)
{
	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);

	df_webp_sink sink_state = {0};
	lf_image_sink sink = {0};
	sink.ctx = &sink_state;
	sink.allocate = webp_sink_allocate;

	lf_decode_options options = lf_decode_options_default();
	options.target_width = (uint32_t)df_max_i32(0, target_extent.width);
	options.target_height = (uint32_t)df_max_i32(0, target_extent.height);
	options.allow_nv12 = can_use_yuv;
	options.map_to_srgb = map_to_srgb;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	lf_decode_outcome outcome = {0};
	dd_error err = {0};
	const dd_status st = lf_decode(&reader, &options, df_alloc(), &scratch, &sink, &outcome, &err);
	dd_arena_free(&scratch);

	if (st != DD_OK)
	{
		df_image_release(sink_state.surface);
		return NULL;
	}
	if (sink_state.surface != NULL)
	{
		sink_state.surface->orientation = outcome.frame.orientation;
	}
	return sink_state.surface;
}

df_encoded_image* df_save_webp(const df_image* surface, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, dd_error* error)
{
	if (error != NULL)
	{
		memset(error, 0, sizeof *error);
	}
	const df_file_encode_params defaults = df_file_encode_params_default();
	if (params == NULL)
	{
		params = &defaults;
	}
	bool release_in = false;
	const df_image* surface_in = narrow_to_8_bit(surface, &release_in);
	if (surface_in == NULL)
	{
		return NULL;
	}

	const dd_pixel_format format = surface_in->pixels.format;
	if (format != DD_PIXEL_NV12 && !draw_pixel_is_packed(format))
	{
		if (release_in) df_image_release(surface_in);
		return NULL;
	}
	if (format == DD_PIXEL_NV12 && surface_in->matrix != DD_YUV_BT601 && surface_in->matrix != DD_YUV_DEFAULT)
	{
		if (release_in) df_image_release(surface_in);
		return NULL;
	}

	const dd_image_view view = df_image_view(surface_in);
	uint8_t refuse_buf[8];
	lf_webp_options options = lf_webp_options_default();
	options.lossless = params->webp_lossless;
	options.quality = params->webp_quality;
	options.lossy_alpha = params->webp_lossy_alpha;
	options.fast = params->webp_fast;
	options.refuse_chunk = df_files_take_fail_next_webp_chunk(dd_slice_of(refuse_buf, sizeof refuse_buf));

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 64 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	dd_error local_err = {0};
	dd_error* err = error != NULL ? error : &local_err;

	const dd_status st = lf_encode_webp(&view, metadata, &options, df_alloc(), &scratch, &writer, NULL, err);
	df_encoded_image* result = NULL;
	if (st == DD_OK)
	{
		const ld_size dims = {surface_in->pixels.width, surface_in->pixels.height};
		result = df_encoded_image_make(dd_memory_file_bytes(&mf), dims, DF_IMAGE_FORMAT_WEBP, surface_in->orientation);
	}
	else if (err->text[0] != '\0')
	{
		df_log(df_cs("df_save_webp"), df_cs(err->text));
	}

	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	if (release_in) df_image_release(surface_in);
	return result;
}

typedef struct df_psd_sink
{
	df_load_diagnostic* diagnostic;
	df_image* surface;
} df_psd_sink;

static dd_image_slice psd_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	df_psd_sink* self = (df_psd_sink*)ctx;
	if (frame->format != DD_PIXEL_BGRX8)
	{
		return (dd_image_slice){0};
	}
	const ld_size dimensions = {(int32_t)frame->width, (int32_t)frame->height};
	if (df_reject_over_budget_source(self->diagnostic, dimensions, df_cs("PSD"), 4))
	{
		return (dd_image_slice){0};
	}
	df_image* s = df_image_create(DD_PIXEL_BGRX8, dimensions.width, dimensions.height);
	if (s == NULL)
	{
		return (dd_image_slice){0};
	}
	self->surface = s;
	return s->pixels;
}

df_image* df_load_psd(dd_view_u8 data, df_load_diagnostic* diagnostic, bool map_to_srgb)
{
	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);

	df_psd_sink sink_state = {diagnostic, NULL};
	lf_image_sink sink = {0};
	sink.ctx = &sink_state;
	sink.allocate = psd_sink_allocate;

	lf_decode_options options = lf_decode_options_default();
	options.map_to_srgb = map_to_srgb;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	lf_decode_outcome outcome = {0};
	dd_error err = {0};
	const dd_status st = lf_decode(&reader, &options, df_alloc(), &scratch, &sink, &outcome, &err);
	dd_arena_free(&scratch);

	if (diagnostic != NULL)
	{
		diagnostic->truncated = outcome.truncated;
	}

	if (st != DD_OK)
	{
		df_image_release(sink_state.surface);
		return NULL;
	}
	return sink_state.surface;
}

/* ---- Commodore 64 & SID -------------------------------------------------------------------------------------- */

const df_image* df_files_c64_listing_surface(const c64_listing* listing, uint32_t fg, uint32_t bg)
{
	if (listing == NULL || c64_listing_rows(listing).len == 0 || c64_listing_width(listing) == 0)
	{
		return NULL;
	}
	df_image* surface = df_image_create(DD_PIXEL_BGRX8, (int32_t)c64_listing_width(listing),
	                                    (int32_t)c64_listing_height(listing));
	if (surface == NULL)
	{
		return NULL;
	}
	if (c64_draw_listing(listing, c64_roms_builtin().characters, fg, bg, surface->pixels) != DD_OK)
	{
		df_image_release(surface);
		return NULL;
	}
	return surface;
}

df_file_scan_result df_files_scan_c64_media(dd_view_u8 data)
{
	df_file_scan_result result;
	df_file_scan_result_init(&result);
	if (data.len == 0)
	{
		return result;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const c64_listing* listing = NULL;
	const dd_status st = c64_list_media(data, &scratch, &pack, &listing);
	dd_arena_free(&scratch);

	if (st != DD_OK || listing == NULL)
	{
		if (pack.allocated && listing != NULL) dd_block_free(&listing->block, df_alloc());
		return result;
	}

	const c64_listing_row_list rows = c64_listing_rows(listing);
	const dd_string title = c64_listing_title(listing);
	if (rows.len == 0 && title.len == 0)
	{
		if (pack.allocated) dd_block_free(&listing->block, df_alloc());
		return result;
	}

	char contents_buf[DF_MESSAGE_CAP];
	contents_buf[0] = '\0';

	for (size_t i = 0; i < rows.len; ++i)
	{
		const c64_listing_row* row = &rows.p[i];
		if (row->file_type == 0x99)
		{
			continue;
		}
		const dd_string row_text = c64_listing_row_text(listing, row);
		const size_t open = find_char_from(row_text, '"', 0);
		if (open == SIZE_MAX)
		{
			continue;
		}
		size_t close = SIZE_MAX;
		for (size_t k = row_text.len; k > open + 1; --k)
		{
			if (row_text.p[k - 1] == '"')
			{
				close = k - 1;
				break;
			}
		}
		if (close == SIZE_MAX || close <= open)
		{
			continue;
		}
		const dd_string name = txt_str_trim(dd_string_make(row_text.p + open + 1, close - open - 1));
		if (name.len == 0 || (rows.len == 1 && df_text_ieq(name, title)))
		{
			continue;
		}
		if (contents_buf[0] != '\0')
		{
			df_text_append(dd_slice_of(contents_buf, sizeof contents_buf), df_cs("\n"));
		}
		df_text_append(dd_slice_of(contents_buf, sizeof contents_buf), name);
	}

	if (title.len > 0) result.title = df_intern(title);
	if (contents_buf[0] != '\0') result.contents = df_intern(df_cs(contents_buf));

	df_metadata_kv sys_kv = {0};
	sys_kv.key = df_cs("system");
	sys_kv.value = df_cs("Commodore 64");
	(void)df_metadata_kv_list_add(&result.ffmpeg_metadata, &sys_kv);
	result.success = true;

	if (pack.allocated) dd_block_free(&listing->block, df_alloc());
	return result;
}

static void split_sid_release(dd_string released, int32_t* out_year, dd_string* out_publisher)
{
	*out_year = 0;
	*out_publisher = txt_str_trim(released);
	if (released.len >= 4 && is_all_digits(dd_string_make(released.p, 4)))
	{
		int64_t year = 0;
		if (parse_i64(dd_string_make(released.p, 4), &year) && year >= 1980 && year < 2100)
		{
			*out_year = (int32_t)year;
			size_t pos = 4;
			while (pos < released.len)
			{
				const uint8_t c = released.p[pos];
				if (c != '-' && (c < '0' || c > '9'))
				{
					break;
				}
				++pos;
			}
			*out_publisher = txt_str_trim(dd_string_make(released.p + pos, released.len - pos));
		}
	}
}

static void add_kv_text(df_metadata_kv_list* kv, const char* key, dd_string val)
{
	if (val.len == 0)
	{
		return;
	}
	df_metadata_kv row = {0};
	row.key = df_cs(key);
	row.value = val;
	(void)df_metadata_kv_list_add(kv, &row);
}

df_file_scan_result df_files_scan_sid(dd_view_u8 data)
{
	df_file_scan_result result;
	df_file_scan_result_init(&result);

	c64_sid_tune info = {0};
	if (c64_read_sid_tune(data, &info) != DD_OK)
	{
		return result;
	}

	const c64_sid_header_texts texts = c64_sid_read_header_texts(data);
	const dd_string title = df_cs(texts.title);
	const dd_string author = df_cs(texts.author);
	const dd_string released = df_cs(texts.released);
	int32_t year = 0;
	dd_string publisher = {0};
	split_sid_release(released, &year, &publisher);
	const dd_string chip = info.chip_8580 ? df_cs("MOS 8580") : df_cs("MOS 6581");

	add_kv_text(&result.ffmpeg_metadata, "title", title);
	add_kv_text(&result.ffmpeg_metadata, "artist", author);
	add_kv_text(&result.ffmpeg_metadata, "copyright", released);
	if (year != 0)
	{
		char ybuf[16];
		snprintf(ybuf, sizeof ybuf, "%" PRId32, year);
		add_kv_text(&result.ffmpeg_metadata, "year", df_cs(ybuf));
	}
	add_kv_text(&result.ffmpeg_metadata, "publisher", publisher);
	{
		char tbuf[32];
		snprintf(tbuf, sizeof tbuf, "%" PRIu32 "/%" PRIu32, info.start_song, info.songs);
		add_kv_text(&result.ffmpeg_metadata, "track", df_cs(tbuf));
	}
	add_kv_text(&result.ffmpeg_metadata, "system", df_cs("Commodore 64"));

	result.duration = (double)DF_C64_SID_TUNE_SECONDS;
	result.audio_codec = df_intern(chip);
	result.audio_sample_rate = DF_C64_SID_SAMPLE_RATE;
	result.audio_channels = 1;
	result.audio_sample_type = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	result.nb_streams = 1;

	df_add_structure_section(&result.structure_metadata, df_cs("SID tune"), df_cs("sid.summary"), true);
	{
		char fmt_buf[64];
		snprintf(fmt_buf, sizeof fmt_buf, "%s version %" PRIu32, info.rsid ? "RSID" : "PSID", info.version);
		df_add_structure_row(&result.structure_metadata, df_cs("Format"), df_cs(fmt_buf), df_string_empty(),
		                     df_string_empty());
	}
	{
		char tunes_buf[64];
		snprintf(tunes_buf, sizeof tunes_buf, "%" PRIu32 ", starting with %" PRIu32, info.songs, info.start_song);
		df_add_structure_row(&result.structure_metadata, df_cs("Tunes"), df_cs(tunes_buf), df_string_empty(),
		                     df_string_empty());
	}
	df_add_structure_row(&result.structure_metadata, df_cs("Chip"), chip, df_string_empty(), df_string_empty());
	df_add_structure_row(&result.structure_metadata, df_cs("Clock"), df_cs(info.ntsc ? "NTSC" : "PAL"),
	                     df_string_empty(), df_string_empty());
	{
		char addr_buf[16];
		snprintf(addr_buf, sizeof addr_buf, "$%04X", (uint32_t)info.load_address);
		df_add_structure_row(&result.structure_metadata, df_cs("Load address"), df_cs(addr_buf), df_string_empty(),
		                     df_string_empty());
		snprintf(addr_buf, sizeof addr_buf, "$%04X", (uint32_t)info.init_address);
		df_add_structure_row(&result.structure_metadata, df_cs("Init address"), df_cs(addr_buf), df_string_empty(),
		                     df_string_empty());
		if (info.play_address != 0)
		{
			snprintf(addr_buf, sizeof addr_buf, "$%04X", (uint32_t)info.play_address);
			df_add_structure_row(&result.structure_metadata, df_cs("Play address"), df_cs(addr_buf), df_string_empty(),
			                     df_string_empty());
		}
		else
		{
			df_add_structure_row(&result.structure_metadata, df_cs("Play address"),
			                     df_cs("set by the tune's own interrupt"), df_string_empty(), df_string_empty());
		}
	}
	df_finish_structure_sections(&result.structure_metadata);

	result.success = true;
	return result;
}
