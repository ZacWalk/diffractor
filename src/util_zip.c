// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ZIP archive handling using minizip-ng and zlib.

#include "util_zip.h"
#include "app_text.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/date.h"

#include "zlib.h"
#include "mz.h"
#include "mz_os.h"
#include "mz_strm.h"
#include "compat/zip.h"
#include "compat/unzip.h"

#include <inttypes.h>
#include <stdio.h>

static bool to_zip_date(zip_fileinfo* zi, int64_t modified)
{
	int64_t local_ts = 0;
	if (sys_utc_to_local(modified, &local_ts) != DD_OK)
	{
		if (modified >= 0 && modified < (int64_t)TXT_DATE_OFFSET_1970)
		{
			zi->tmz_date.tm_year = 1980;
			zi->tmz_date.tm_mon = 0;
			zi->tmz_date.tm_mday = 1;
			zi->tmz_date.tm_hour = 0;
			zi->tmz_date.tm_min = 0;
			zi->tmz_date.tm_sec = 0;
			return true;
		}
		return false;
	}

	const txt_date d = {(uint64_t)local_ts};
	txt_day ft = txt_date_to_day(d);

	if (ft.year < 1980)
	{
		ft.year = 1980;
		ft.month = 1;
		ft.day = 1;
		ft.hour = 0;
		ft.minute = 0;
		ft.second = 0;
	}
	else if (ft.year > 2107)
	{
		ft.year = 2107;
		ft.month = 12;
		ft.day = 31;
		ft.hour = 23;
		ft.minute = 59;
		ft.second = 58;
	}

	ft.second = (int32_t)((uint32_t)ft.second & ~1u);

	zi->tmz_date.tm_year = (int)ft.year;
	zi->tmz_date.tm_mon = (int)(ft.month - 1);
	zi->tmz_date.tm_mday = (int)ft.day;
	zi->tmz_date.tm_hour = (int)ft.hour;
	zi->tmz_date.tm_min = (int)ft.minute;
	zi->tmz_date.tm_sec = (int)ft.second;
	return true;
}

bool df_zip_entry_needs_zip64(uint64_t offset, uint64_t size)
{
	static const uint64_t expansion_margin = UINT64_C(2) * UINT64_C(1024) * UINT64_C(1024);
	return offset >= UINT32_MAX || size >= UINT32_MAX - expansion_margin;
}

bool df_deflate_raw(void* ctx, dd_view_u8 data, dd_arena* arena, dd_view_u8* out)
{
	(void)ctx;
	LD_CHECK(arena != NULL);
	LD_CHECK(out != NULL);

	if (data.len > UINT32_MAX)
	{
		return false;
	}

	z_stream stream;
	memset(&stream, 0, sizeof stream);
	if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
	{
		return false;
	}

	const size_t bound = (size_t)deflateBound(&stream, (uLong)data.len);
	uint8_t* dst = (uint8_t*)dd_arena_alloc(arena, bound, 1);
	if (dst == NULL)
	{
		deflateEnd(&stream);
		return false;
	}

	stream.next_in = (Bytef*)(uintptr_t)data.p;
	stream.avail_in = (uInt)data.len;
	stream.next_out = dst;
	stream.avail_out = (uInt)bound;

	const bool finished = deflate(&stream, Z_FINISH) == Z_STREAM_END;
	const size_t total = (size_t)stream.total_out;
	deflateEnd(&stream);

	if (!finished)
	{
		return false;
	}

	out->p = dst;
	out->len = total;
	return true;
}

dd_status df_zip_create(df_zip_file* z, dd_string path)
{
	LD_CHECK(z != NULL);
	LD_CHECK(z->handle == NULL);

	char path_buf[DF_PATH_CAP];
	const dd_string cpath = df_path_copy(dd_slice_of(path_buf, sizeof path_buf), path);
	if (cpath.len != path.len)
	{
		return DD_TOO_LARGE;
	}

	zipFile handle = zipOpen64(path_buf, 0);
	if (handle == NULL)
	{
		return DD_IO;
	}

	z->handle = handle;
	return DD_OK;
}

dd_status df_zip_close(df_zip_file* z)
{
	LD_CHECK(z != NULL);
	if (z->handle == NULL)
	{
		return DD_OK;
	}

	const int err = zipClose((zipFile)z->handle, NULL);
	z->handle = NULL;
	return err == ZIP_OK ? DD_OK : DD_IO;
}

dd_status df_zip_add(df_zip_file* z, dd_string path, dd_string name, int64_t modified)
{
	LD_CHECK(z != NULL);
	if (z->handle == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (name.len > UINT16_MAX)
	{
		df_log(df_cs("df_zip_add"), df_cs("zip entry name is too long"));
		return DD_TOO_LARGE;
	}

	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	dd_status st = sys_file_open(path, mode, &f, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	uint64_t file_size = 0;
	st = sys_file_size(&f, &file_size, NULL);
	if (st != DD_OK)
	{
		sys_file_close(&f);
		return st;
	}

	zip_fileinfo zi;
	memset(&zi, 0, sizeof zi);
	if (!to_zip_date(&zi, modified))
	{
		sys_file_close(&f);
		df_log(df_cs("df_zip_add"), df_cs("invalid zip entry date"));
		return DD_INVALID_ARGUMENT;
	}

	char name_stack[DF_PATH_CAP];
	char* name_heap = NULL;
	dd_slice_u8 name_slice = dd_slice_of(name_stack, sizeof name_stack);
	if (name.len >= sizeof name_stack)
	{
		name_heap = (char*)dd_alloc(df_alloc(), name.len + 1);
		if (name_heap == NULL)
		{
			sys_file_close(&f);
			return DD_NO_MEMORY;
		}
		name_slice = dd_slice_u8_make((uint8_t*)name_heap, name.len + 1);
	}
	const dd_string cname = df_text_copy(name_slice, name);
	if (cname.len != name.len)
	{
		dd_free(df_alloc(), name_heap, name.len + 1);
		sys_file_close(&f);
		return DD_TOO_LARGE;
	}

	zipFile archive = (zipFile)z->handle;
	const int64_t offset = mz_stream_tell(zipGetStream_MZ(archive));
	const int zip64 = (offset < 0 || df_zip_entry_needs_zip64((uint64_t)offset, file_size)) ? 1 : 0;

	int err = zipOpenNewFileInZip4_64(archive, (const char*)name_slice.p, &zi, NULL, 0, NULL, 0, NULL, Z_DEFLATED,
	                                  Z_BEST_COMPRESSION, 0, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY, NULL, 0,
	                                  MZ_VERSION_MADEBY, MZ_ZIP_FLAG_UTF8, zip64);
	dd_free(df_alloc(), name_heap, name.len + 1);
	if (err != ZIP_OK)
	{
		sys_file_close(&f);
		df_log(df_cs("df_zip_add"), df_cs("error opening entry in zip file"));
		return DD_IO;
	}

	uint8_t buf[8192];
	uint64_t pos = 0;
	while (pos < file_size)
	{
		size_t got = 0;
		st = sys_file_read_at(&f, pos, dd_slice_of(buf, sizeof buf), &got, NULL);
		if (st != DD_OK || got == 0)
		{
			zipCloseFileInZip(archive);
			sys_file_close(&f);
			return DD_IO;
		}

		err = zipWriteInFileInZip(archive, buf, (uint32_t)got);
		if (err != ZIP_OK)
		{
			zipCloseFileInZip(archive);
			sys_file_close(&f);
			return DD_IO;
		}
		pos += got;
	}

	sys_file_close(&f);
	err = zipCloseFileInZip(archive);
	return err == ZIP_OK ? DD_OK : DD_IO;
}

dd_status df_zip_add_file(df_zip_file* z, dd_string path, dd_string name)
{
	sys_file_info info;
	const dd_status st = sys_path_info(path, &info, NULL);
	if (st != DD_OK)
	{
		return st;
	}
	return df_zip_add(z, path, name, info.modified);
}

void df_zip_set_compressed_size(df_archive_item* item, uint64_t bytes)
{
	item->compressed_size_known = true;
	item->compressed_size = bytes;
	if (bytes < 1024)
	{
		snprintf(item->compressed_text, sizeof item->compressed_text, "%" PRIu64 " %s", bytes,
		         bytes == 1 ? "byte" : "bytes");
	}
	else
	{
		const df_fmt_arg arg = df_arg_size(bytes);
		df_format(df_cs("{}"), (df_fmt_args){&arg, 1},
		          dd_slice_of(item->compressed_text, sizeof item->compressed_text));
	}
}

dd_status df_zip_list(dd_string zip_path, dd_arena* arena, df_array* out)
{
	LD_CHECK(arena != NULL);
	LD_CHECK(out != NULL);
	LD_CHECK(out->stride == sizeof(df_archive_item));

	char path_buf[DF_PATH_CAP];
	const dd_string cpath = df_path_copy(dd_slice_of(path_buf, sizeof path_buf), zip_path);
	if (cpath.len != zip_path.len)
	{
		return DD_TOO_LARGE;
	}

	unzFile hz = unzOpen2_64(path_buf, NULL);
	if (hz == NULL)
	{
		return DD_NOT_FOUND;
	}

	unz_global_info64 info;
	if (unzGetGlobalInfo64(hz, &info) != UNZ_OK || unzGoToFirstFile(hz) != UNZ_OK)
	{
		unzClose(hz);
		return DD_MALFORMED;
	}

	dd_status result = DD_OK;
	do
	{
		unz_file_info64 file;
		if (unzGetCurrentFileInfo64(hz, &file, NULL, 0, NULL, 0, NULL, 0) != UNZ_OK)
		{
			continue;
		}

		if (file.size_filename > UINT16_MAX)
		{
			result = DD_MALFORMED;
			break;
		}

		const size_t name_len = (size_t)file.size_filename;
		uint8_t* name_mem = (uint8_t*)dd_arena_alloc(arena, name_len + 1u, 1);
		if (name_mem == NULL)
		{
			result = DD_NO_MEMORY;
			break;
		}

		if (name_len > 0)
		{
			if (unzGetCurrentFileInfo64(hz, &file, (char*)name_mem, (uint16_t)name_len, NULL, 0, NULL, 0) != UNZ_OK)
			{
				result = DD_MALFORMED;
				break;
			}
		}
		name_mem[name_len] = 0;

		df_archive_item* item = (df_archive_item*)df_array_push(out);
		if (item == NULL)
		{
			result = DD_NO_MEMORY;
			break;
		}

		df_text_copy(dd_slice_of((uint8_t*)item->filename, sizeof item->filename), dd_string_make(name_mem, name_len));
		item->full_name = dd_string_make(name_mem, name_len);
		item->uncompressed_size = file.uncompressed_size;
		df_zip_set_compressed_size(item, file.compressed_size);

		const uint32_t dos_date = (uint32_t)(file.dosDate >> 16);
		const uint32_t dos_time = (uint32_t)(file.dosDate & 0xFFFFu);
		txt_day dt = {0};
		dt.year = (int32_t)((dos_date >> 9) + 1980u);
		dt.month = (int32_t)((dos_date >> 5) & 0x0Fu);
		dt.day = (int32_t)(dos_date & 0x1Fu);
		dt.hour = (int32_t)(dos_time >> 11);
		dt.minute = (int32_t)((dos_time >> 5) & 0x3Fu);
		dt.second = (int32_t)((dos_time & 0x1Fu) * 2u);

		const txt_date d = txt_date_from_day(dt);
		int64_t utc_ticks = 0;
		if (d.intervals != 0 && sys_local_to_utc((int64_t)d.intervals, &utc_ticks) == DD_OK)
		{
			item->modified = utc_ticks;
		}
		else
		{
			item->modified = 0;
		}
	} while (unzGoToNextFile(hz) == UNZ_OK);

	unzClose(hz);
	return result;
}
