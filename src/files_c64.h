// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Commodore 64 files as lib64 reads them: a loose file, or one an archive holds, read whole and, when it is
// packed (a G64, a Lynx archive, the four parts of a Zipcode disk), made into the disk it holds.

#ifndef DF_FILES_C64_H
#define DF_FILES_C64_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_c64_media
{
	DF_C64_MEDIA_NONE = 0,
	DF_C64_MEDIA_DISK, /* a disk, a tape or a program: anything lib64 lists but a cartridge */
	DF_C64_MEDIA_CARTRIDGE
} df_c64_media;

/* The archive members one C64 file is made of: one, or the parts of a Zipcode disk. */
enum
{
	DF_C64_MAX_PARTS = 8
};

typedef struct df_c64_members
{
	uint64_t keys[DF_C64_MAX_PARTS]; /* df_archive_item keys, ascending */
	size_t count;                    /* 0 when there is no C64 file */
	dd_string name;                  /* the first one's name, borrowed from the listing */
} df_c64_members;

/* The C64 file that member key of an archive's listing (df_archive_item records) is, or is a part of. */
df_c64_members df_c64_archive_member(const df_array* items, uint64_t key);

/* The C64 file an archive stands for: the only one it holds, beside nothing but notes and pictures. */
df_c64_members df_c64_archive_sole(const df_array* items);

/* What lib64 lists and runs for a file with this extension (with its dot): the disk its parts unpack to, moved into
   unpacked (an initialized, empty byte array), which stays empty when the first part is already that. DD_UNSUPPORTED
   when it is not what its extension says or lists nothing. Any thread. */
dd_status df_c64_open_parts(dd_string extension, const dd_view_u8* parts, size_t count, df_array* unpacked,
                            df_c64_media* media);

/* Reads the members from the archive and opens them: data (an initialized, empty byte array) holds what lib64 lists
   and runs. Slow: any thread but the UI's. */
dd_status df_c64_read_archive(dd_string archive_path, const df_c64_members* members, df_array* data,
                              df_c64_media* media);

#ifdef __cplusplus
}
#endif

#endif
