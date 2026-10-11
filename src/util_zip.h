// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ZIP archive handling using minizip-ng and zlib. Provides archive creation,
// listing, and raw deflate compression.

#ifndef DF_UTIL_ZIP_H
#define DF_UTIL_ZIP_H

#include "df_base.h"
#include "files.h"

typedef struct df_zip_file
{
	void* handle;
} df_zip_file;

/* Opens a new ZIP archive at path for writing. */
dd_status df_zip_create(df_zip_file* z, dd_string path);

/* Closes the ZIP archive. Safe to call on a zeroed or already-closed df_zip_file. */
dd_status df_zip_close(df_zip_file* z);

/* Adds the file at path as entry name with the given modified UTC timestamp. */
dd_status df_zip_add(df_zip_file* z, dd_string path, dd_string name, int64_t modified);

/* Adds the file at path as entry name using the file's own modified timestamp. */
dd_status df_zip_add_file(df_zip_file* z, dd_string path, dd_string name);

/* Lists entries of the ZIP archive at zip_path into out (df_array of df_archive_item), allocating filenames
   in arena. */
dd_status df_zip_list(dd_string zip_path, dd_arena* arena, df_array* out);

/* Records a central-directory size, including a genuine zero, and its preview text. */
void df_zip_set_compressed_size(df_archive_item* item, uint64_t bytes);

/* Whether an entry starting at offset and holding size bytes needs ZIP64 headers. */
bool df_zip_entry_needs_zip64(uint64_t offset, uint64_t size);

/* Compresses data into arena as raw deflate (RFC 1951), returning true with *out set, or false on failure.
   Matches web_crash_deflate.compress. */
bool df_deflate_raw(void* ctx, dd_view_u8 data, dd_arena* arena, dd_view_u8* out);

#endif
