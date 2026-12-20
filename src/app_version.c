// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's version and build parsing and formatting.

#include "app_version.h"

#include "app_text.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"

#include <stdio.h>

static bool is_dot(uint8_t c)
{
	return c == '.';
}

dd_string df_app_version_text(void)
{
	return df_cs("1.28.0");
}

dd_string df_app_build_text(void)
{
	return df_cs("1319");
}

df_app_version df_app_version_parse(dd_string text)
{
	df_app_version result = {0, 0, 0};
	dd_string parts[4] = {0};
	size_t count = 0;

	/* Split into at most 4 parts; if more exist, count is still > 0 and we only need the first 3. */
	dd_slice_string slice = {parts, 4};
	(void)txt_str_split(text, false, is_dot, slice, &count);

	int32_t p0 = count > 0 ? txt_to_int(parts[0]) : 0;
	int32_t p1 = count > 1 ? txt_to_int(parts[1]) : 0;
	int32_t p2 = count > 2 ? txt_to_int(parts[2]) : 0;

	/* The two-part form folds the major into the minor, 127.4 being 1.27.4; no release has a major of 100. */
	if (p0 >= 100)
	{
		result.major = p0 / 100;
		result.minor = p0 % 100;
		result.patch = p1;
	}
	else
	{
		result.major = p0;
		result.minor = p1;
		result.patch = p2;
	}

	return result;
}

int32_t df_app_version_compare(df_app_version a, df_app_version b)
{
	if (a.major != b.major)
	{
		return a.major < b.major ? -1 : 1;
	}
	if (a.minor != b.minor)
	{
		return a.minor < b.minor ? -1 : 1;
	}
	if (a.patch != b.patch)
	{
		return a.patch < b.patch ? -1 : 1;
	}
	return 0;
}

dd_string df_app_version_to_string(df_app_version v, dd_slice_u8 out)
{
	char buf[64];
	int n = snprintf(buf, sizeof buf, "%" PRId32 ".%" PRId32 ".%" PRId32, v.major, v.minor, v.patch);
	if (n <= 0)
	{
		return df_text_copy(out, df_string_empty());
	}
	size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
	dd_string view = {(const uint8_t*)buf, len};
	return df_text_copy(out, view);
}

dd_string df_format_version(bool short_text, dd_slice_u8 out)
{
	char buf[256];
	dd_string ver = df_app_version_text();
	dd_string bld = df_app_build_text();
	int n = 0;

	if (short_text)
	{
		n = snprintf(buf, sizeof buf, "%.*s.%.*s", (int)ver.len, (const char*)ver.p, (int)bld.len, (const char*)bld.p);
	}
	else
	{
		dd_string label = df_tt(DF_T_VERSION);
		n = snprintf(buf, sizeof buf, "%.*s: %.*s.%.*s  |  %s", (int)label.len, (const char*)label.p, (int)ver.len,
		             (const char*)ver.p, (int)bld.len, (const char*)bld.p, __DATE__);
	}

	if (n <= 0)
	{
		return df_text_copy(out, df_string_empty());
	}
	size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
	dd_string view = {(const uint8_t*)buf, len};
	return df_text_copy(out, view);
}
