// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Commodore 64 files as lib64 reads them: finding the one an archive stands for, reading it out, and unpacking
// a G64, a Lynx archive or a Zipcode disk.

#include "files_c64.h"

#include "files.h"

#include "lib64/host/session.h"
#include "lib64/listing.h"
#include "lib64/media.h"

#include "libdesktop/sys/path.h"

#include <archive.h>
#include <archive_entry.h>

#include <string.h>

static bool extension_in(dd_string name, const dd_string* list, size_t count)
{
	const dd_string ext = sys_path_extension(name);
	for (size_t i = 0; i < count; ++i)
	{
		if (df_text_ieq(ext, list[i]))
		{
			return true;
		}
	}
	return false;
}

static bool is_folder(dd_string name)
{
	return name.len == 0 || name.p[name.len - 1] == '/' || name.p[name.len - 1] == '\\';
}

/* "1!name" to "4!name": the parts of a Zipcode disk. */
static bool is_zipcode_part(dd_string name)
{
	const dd_string file = sys_path_file_name(name);
	return file.len > 2 && file.p[0] >= '1' && file.p[0] <= '4' && file.p[1] == '!';
}

static bool same_zipcode_disk(dd_string a, dd_string b)
{
	const dd_string file_a = df_path_stem(sys_path_file_name(a));
	const dd_string file_b = df_path_stem(sys_path_file_name(b));
	const size_t folder_a = a.len - sys_path_file_name(a).len;
	const size_t folder_b = b.len - sys_path_file_name(b).len;
	return file_a.len >= 2 && file_b.len >= 2 &&
	       df_text_ieq(dd_string_make(a.p, folder_a), dd_string_make(b.p, folder_b)) &&
	       df_text_ieq(dd_string_make(file_a.p + 1, file_a.len - 1), dd_string_make(file_b.p + 1, file_b.len - 1));
}

static bool is_c64_name(dd_string name)
{
	static const dd_string types[] = {DD_STR(".d64"), DD_STR(".d71"), DD_STR(".d81"), DD_STR(".g64"), DD_STR(".lnx"),
	                                  DD_STR(".tap"), DD_STR(".t64"), DD_STR(".crt"), DD_STR(".prg"), DD_STR(".p00")};
	return !is_folder(name) && (is_zipcode_part(name) || extension_in(name, types, sizeof types / sizeof types[0]));
}

/* What a collection packs beside a game: its notes and its pictures. */
static bool is_companion_name(dd_string name)
{
	static const dd_string types[] = {DD_STR(".txt"), DD_STR(".nfo"),  DD_STR(".diz"),  DD_STR(".doc"), DD_STR(".me"),
	                                  DD_STR(".md"),  DD_STR(".htm"),  DD_STR(".html"), DD_STR(".pdf"), DD_STR(".gif"),
	                                  DD_STR(".jpg"), DD_STR(".jpeg"), DD_STR(".png"),  DD_STR(".bmp")};
	return is_folder(name) || extension_in(name, types, sizeof types / sizeof types[0]);
}

static dd_string item_name(const df_array* items, size_t index)
{
	return df_cs(((const df_archive_item*)df_array_at(items, index))->filename);
}

static df_c64_members members_from(const df_array* items, size_t index)
{
	df_c64_members result = {0};
	const dd_string name = item_name(items, index);
	if (!is_c64_name(name))
	{
		return result;
	}
	if (!is_zipcode_part(name))
	{
		result.keys[0] = ((const df_archive_item*)df_array_at(items, index))->key;
		result.count = 1;
		result.name = name;
		return result;
	}
	for (size_t i = 0; i < items->count && result.count < DF_C64_MAX_PARTS; ++i)
	{
		const dd_string part = item_name(items, i);
		if (!is_folder(part) && is_zipcode_part(part) && same_zipcode_disk(part, name))
		{
			if (result.count == 0)
			{
				result.name = part;
			}
			result.keys[result.count++] = ((const df_archive_item*)df_array_at(items, i))->key;
		}
	}
	return result;
}

df_c64_members df_c64_archive_member(const df_array* items, uint64_t key)
{
	for (size_t i = 0; i < items->count; ++i)
	{
		if (((const df_archive_item*)df_array_at(items, i))->key == key)
		{
			return members_from(items, i);
		}
	}
	return (df_c64_members){0};
}

df_c64_members df_c64_archive_sole(const df_array* items)
{
	df_c64_members found = {0};
	for (size_t i = 0; i < items->count; ++i)
	{
		const dd_string name = item_name(items, i);
		if (!is_c64_name(name))
		{
			if (!is_companion_name(name))
			{
				return (df_c64_members){0};
			}
		}
		else if (found.count == 0)
		{
			found = members_from(items, i);
		}
		else if (!is_zipcode_part(name) || !is_zipcode_part(found.name) || !same_zipcode_disk(name, found.name))
		{
			return (df_c64_members){0};
		}
	}
	return found;
}

/* Other machines use some of these extensions: a ZX Spectrum's tapes are .tap, an Atari Lynx's cartridges .lnx. */
static bool kind_fits_extension(dd_string extension, c64_media_kind kind)
{
	if (df_text_ieq(extension, df_cs(".tap"))) return kind == C64_MEDIA_TAP;
	if (df_text_ieq(extension, df_cs(".lnx"))) return kind == C64_MEDIA_LYNX;
	if (df_text_ieq(extension, df_cs(".g64"))) return kind == C64_MEDIA_G64;
	return true;
}

static dd_status listed_media(dd_view_u8 file, df_c64_media* media)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {.alloc = df_alloc()};
	const c64_listing* listing = NULL;
	dd_status status = c64_list_media(file, &scratch, &pack, &listing);
	dd_arena_free(&scratch);
	if (status != DD_OK)
	{
		return status;
	}
	if (c64_listing_rows(listing).len == 0)
	{
		status = DD_UNSUPPORTED;
	}
	else
	{
		*media = c64_listing_kind(listing) == C64_MEDIA_CARTRIDGE ? DF_C64_MEDIA_CARTRIDGE : DF_C64_MEDIA_DISK;
	}
	if (pack.allocated)
	{
		dd_block_free(&listing->block, df_alloc());
	}
	return status;
}

dd_status df_c64_open_parts(dd_string extension, const dd_view_u8* parts, size_t count, df_array* unpacked,
                            df_c64_media* media)
{
	*media = DF_C64_MEDIA_NONE;
	if (count == 0)
	{
		return DD_UNSUPPORTED;
	}
	/* A Zipcode disk often comes with a program that unpacks it on the C64, named as a part is. */
	dd_view_u8 packed[DF_C64_MAX_PARTS];
	size_t packed_count = 0;
	c64_media_kind kind = c64_identify(parts[0]);
	if (count > 1)
	{
		for (size_t i = 0; i < count && packed_count < DF_C64_MAX_PARTS; ++i)
		{
			if (c64_identify(parts[i]) == C64_MEDIA_ZIPCODE)
			{
				packed[packed_count++] = parts[i];
			}
		}
		kind = C64_MEDIA_ZIPCODE;
	}
	else if (!kind_fits_extension(extension, kind))
	{
		return DD_UNSUPPORTED;
	}
	else
	{
		packed[packed_count++] = parts[0];
	}

	if (kind != C64_MEDIA_G64 && kind != C64_MEDIA_LYNX && kind != C64_MEDIA_ZIPCODE)
	{
		return listed_media(parts[0], media);
	}
	const c64_disk_parts disk = {packed, packed_count};
	size_t size = 0;
	dd_status status = c64_unpacked_disk_size(disk, &size);
	if (status == DD_OK)
	{
		status = df_array_reserve(unpacked, size);
	}
	if (status == DD_OK)
	{
		size_t written = 0;
		status = c64_unpack_disk(disk, dd_slice_u8_make(unpacked->p, size), &written);
		unpacked->count = status == DD_OK ? written : 0;
	}
	if (status == DD_OK)
	{
		status = listed_media(df_array_bytes(unpacked), media);
	}
	if (status != DD_OK)
	{
		df_array_free(unpacked);
	}
	return status;
}

static dd_status read_member(struct archive* a, df_array* out)
{
	enum
	{
		CHUNK = 64 * 1024
	};
	for (;;)
	{
		/* One byte short of the machine's limit, which refuses a file that reaches it. */
		const size_t room = C64_SESSION_FILE_LIMIT - out->count;
		const size_t want = df_min_size(CHUNK, room);
		const dd_status status = df_array_reserve(out, out->count + want);
		if (status != DD_OK)
		{
			return status;
		}
		const la_ssize_t got = archive_read_data(a, (uint8_t*)out->p + out->count, want);
		if (got < 0)
		{
			return DD_MALFORMED;
		}
		if (got == 0)
		{
			return DD_OK;
		}
		out->count += (size_t)got;
		if (out->count >= C64_SESSION_FILE_LIMIT)
		{
			return DD_TOO_LARGE;
		}
	}
}

static dd_status read_members(dd_string archive_path, const df_c64_members* members, df_array* files)
{
	char path[DF_PATH_CAP];
	if (df_path_copy(dd_slice_of(path, sizeof path), archive_path).len != archive_path.len)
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

	dd_status status = DD_IO;
	if (archive_read_open_filename(a, path, 10240) == ARCHIVE_OK)
	{
		status = DD_OK;
		uint64_t key = 0; /* counted as df_files_list_archive counts it */
		size_t found = 0;
		while (status == DD_OK && found < members->count)
		{
			struct archive_entry* entry = NULL;
			const int next = archive_read_next_header(a, &entry);
			if (next != ARCHIVE_OK && next != ARCHIVE_WARN)
			{
				status = next == ARCHIVE_EOF ? DD_CHANGED : DD_MALFORMED;
				break;
			}
			if (archive_entry_pathname_utf8(entry) == NULL || ++key != members->keys[found])
			{
				continue;
			}
			status = read_member(a, &files[found]);
			++found;
		}
		archive_read_close(a);
	}
	archive_read_free(a);
	return status;
}

dd_status df_c64_read_archive(dd_string archive_path, const df_c64_members* members, df_array* data,
                              df_c64_media* media)
{
	*media = DF_C64_MEDIA_NONE;
	if (members->count == 0)
	{
		return DD_UNSUPPORTED;
	}
	df_array files[DF_C64_MAX_PARTS];
	dd_view_u8 parts[DF_C64_MAX_PARTS];
	for (size_t i = 0; i < DF_C64_MAX_PARTS; ++i)
	{
		df_array_init(&files[i], sizeof(uint8_t));
	}
	dd_status status = read_members(archive_path, members, files);
	if (status == DD_OK)
	{
		for (size_t i = 0; i < members->count; ++i)
		{
			parts[i] = df_array_bytes(&files[i]);
		}
		status = df_c64_open_parts(sys_path_extension(members->name), parts, members->count, data, media);
		if (status == DD_OK && data->count == 0)
		{
			*data = files[0];
			df_array_init(&files[0], sizeof(uint8_t));
		}
	}
	for (size_t i = 0; i < DF_C64_MAX_PARTS; ++i)
	{
		df_array_free(&files[i]);
	}
	return status;
}
