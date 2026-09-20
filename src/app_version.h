// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's version and build, and how they read.
//
// A version is major.minor.patch, as releases, tags and the Store name it: 1.27.4. Builds up to 1.27.4.1316 named
// themselves in two parts, the major folded into the minor - 127.4 - and they still report and expect that form, so
// diffractor.com's update check answers in it. df_app_version reads either, so both compare as the same version.

#ifndef DF_APP_VERSION_H
#define DF_APP_VERSION_H

#include "df_base.h"

/* Version and build strings for the current release. Static, valid for the process. */
dd_string df_app_version_text(void);
dd_string df_app_build_text(void);

typedef struct df_app_version
{
	int32_t major;
	int32_t minor;
	int32_t patch;
} df_app_version;

/* Parses "1.27.4", or the two-part "127.4" older builds and the update check use. A trailing build number - the 1316
   of 1.27.4.1316 or 127.4.1316 - is not part of the version. Invalid text gives a zero version. */
df_app_version df_app_version_parse(dd_string text);

struct txt_json;
/* Borrows a valid release from the root object, or returns empty for an unusable response. */
dd_string df_update_version(const struct txt_json* doc);

/* The release line a version belongs to - 127 for 1.27.4 - as the crash skip list has always tagged it. */
static inline int32_t df_app_version_line(df_app_version v)
{
	return v.major * 100 + v.minor;
}

/* Compares a and b: negative, 0, or positive. */
int32_t df_app_version_compare(df_app_version a, df_app_version b);

/* Writes "major.minor.patch" into out and returns a view of it (without NUL). Reads v, writes out. */
dd_string df_app_version_to_string(df_app_version v, dd_slice_u8 out);

/* Formats the application version for display: "1.28.0.1319" when short_text is true, or
   "<Version>: 1.28.0.1319  |  <__DATE__>" when false. Writes out and returns a view of it. */
dd_string df_format_version(bool short_text, dd_slice_u8 out);

/* Build-variant predicates, defined in app_build_*.c chosen by CMake. */
bool df_package_updates(void);
bool df_store_build(void);
bool df_debug_build(void);

#endif
