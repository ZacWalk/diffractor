// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's version and build parsing and formatting.

#include "app_version.h"

#include "app_text.h"
#include "libdesktop/text/json.h"

#include <stdio.h>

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
	const df_app_version invalid = {0};
	int32_t parts[4] = {0};
	size_t count = 0;
	size_t pos = 0;
	while (pos < text.len)
	{
		if (count == 4 || text.p[pos] == '.') return invalid;
		int32_t value = 0;
		while (pos < text.len && text.p[pos] != '.')
		{
			const int32_t digit = text.p[pos++] - '0';
			if (digit < 0 || digit > 9 || value > (INT32_MAX - digit) / 10) return invalid;
			value = value * 10 + digit;
		}
		parts[count++] = value;
		if (pos < text.len && ++pos == text.len) return invalid;
	}
	if (parts[0] >= 100)
	{
		if (count != 2 && count != 3) return invalid;
		return (df_app_version){parts[0] / 100, parts[0] % 100, parts[1]};
	}
	if (count < 3 || parts[1] > INT32_MAX - parts[0] * 100) return invalid;
	return (df_app_version){parts[0], parts[1], parts[2]};
}

dd_string df_update_version(const txt_json* doc)
{
	const txt_json_node root = txt_json_root(doc);
	if (txt_json_kind_of(doc, root) != TXT_JSON_OBJECT) return df_string_empty();
	const txt_json_node node = txt_json_find(doc, root, df_cs("current_version"));
	if (node == TXT_JSON_NONE || txt_json_kind_of(doc, node) != TXT_JSON_STRING) return df_string_empty();
	const dd_string version = txt_json_string(doc, node);
	if (version.len >= DF_SHORT_TEXT_CAP || df_app_version_parse(version).major == 0) return df_string_empty();
	return version;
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
