// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Search query parsing and matching. Parses user search text into filters and
// matches individual index records against them; query execution over the index lives in
// model_index.c.

#include "model_search.h"

#include "app_settings.h"
#include "app_text.h"
#include "files.h"
#include "model_faces.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_search_index.h"
#include "model_tokenizer.h"

#include "libdesktop/sys/encoding.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Small character and string helpers ---------------------------------------------------------------------- */

static inline bool is_ascii_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static inline bool is_ascii_alpha(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static inline bool is_ascii_alnum(uint8_t c)
{
	return is_ascii_alpha(c) || is_ascii_digit(c);
}

static inline uint8_t to_ascii_lower(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

static inline bool is_path_sep(uint8_t c)
{
	return c == '\\' || c == '/';
}

static inline bool equiv_f64(double a, double b, double eps)
{
	return fabs(a - b) <= eps;
}

static bool windows_path_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static int32_t compare_path_text(dd_string a, dd_string b)
{
	if (windows_path_semantics())
	{
		return txt_icmp(a, b);
	}
	const size_t min_len = a.len < b.len ? a.len : b.len;
	const int cmp = min_len > 0 ? memcmp(a.p, b.p, min_len) : 0;
	if (cmp != 0)
	{
		return cmp < 0 ? -1 : 1;
	}
	if (a.len == b.len)
	{
		return 0;
	}
	return a.len < b.len ? -1 : 1;
}

static inline dd_string str_sub(dd_string s, size_t start, size_t len)
{
	if (start >= s.len)
	{
		return df_string_empty();
	}
	const size_t avail = s.len - start;
	return dd_string_make(s.p + start, len < avail ? len : avail);
}

static inline dd_string str_from(dd_string s, size_t start)
{
	if (start >= s.len)
	{
		return df_string_empty();
	}
	return dd_string_make(s.p + start, s.len - start);
}

static inline int32_t str_cmp(dd_string a, dd_string b)
{
	const size_t min_len = a.len < b.len ? a.len : b.len;
	const int cmp = min_len > 0 ? memcmp(a.p, b.p, min_len) : 0;
	if (cmp != 0)
	{
		return cmp < 0 ? -1 : 1;
	}
	if (a.len == b.len)
	{
		return 0;
	}
	return a.len < b.len ? -1 : 1;
}

static bool str_contains_byte(dd_string s, uint8_t b)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] == b)
		{
			return true;
		}
	}
	return false;
}

static bool str_contains_ascii(dd_string s, const char* sub)
{
	const size_t sub_len = strlen(sub);
	if (sub_len == 0)
	{
		return true;
	}
	if (s.len < sub_len)
	{
		return false;
	}
	for (size_t i = 0; i <= s.len - sub_len; ++i)
	{
		if (memcmp(s.p + i, sub, sub_len) == 0)
		{
			return true;
		}
	}
	return false;
}

static size_t str_find_byte(dd_string s, uint8_t b, size_t start)
{
	for (size_t i = start; i < s.len; ++i)
	{
		if (s.p[i] == b)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static size_t str_find_last_slash(dd_string s)
{
	for (size_t i = s.len; i > 0; --i)
	{
		if (is_path_sep(s.p[i - 1]))
		{
			return i - 1;
		}
	}
	return SIZE_MAX;
}

static size_t str_find_ext(dd_string name)
{
	for (size_t i = name.len; i > 0; --i)
	{
		if (name.p[i - 1] == '.')
		{
			return i - 1;
		}
	}
	return name.len;
}

static bool is_path_str(dd_string text)
{
	if (text.len == 0)
	{
		return false;
	}
	if (windows_path_semantics())
	{
		if (text.len >= 2 && is_path_sep(text.p[0]) && is_path_sep(text.p[1]))
		{
			return true;
		}
		if (text.len >= 2 && is_ascii_alpha(text.p[0]) && text.p[1] == ':')
		{
			return text.len == 2 || is_path_sep(text.p[2]);
		}
		return false;
	}
	return text.p[0] == '/';
}

static bool is_drive_str(dd_string text)
{
	if (windows_path_semantics())
	{
		return text.len >= 2 && is_ascii_alpha(text.p[0]) && text.p[1] == ':' &&
		       (text.len == 2 || (text.len == 3 && is_path_sep(text.p[2])));
	}
	return text.len == 1 && text.p[0] == '/';
}

static dd_string trim_trailing_non_root_sep(dd_string p)
{
	const bool win = windows_path_semantics();
	while (p.len > 0 && is_path_sep(p.p[p.len - 1]))
	{
		if (!win && p.len == 1)
		{
			break;
		}
		if (win && p.len == 3 && is_ascii_alpha(p.p[0]) && p.p[1] == ':')
		{
			break;
		}
		if (win && p.len <= 2)
		{
			break;
		}
		--p.len;
	}
	return p;
}

static bool folder_contains_str(dd_string folder, dd_string path)
{
	folder = trim_trailing_non_root_sep(folder);
	path = trim_trailing_non_root_sep(path);
	if (folder.len == 0 || path.len < folder.len)
	{
		return false;
	}
	if (compare_path_text(dd_string_make(path.p, folder.len), folder) != 0)
	{
		return false;
	}
	if (path.len == folder.len)
	{
		return true;
	}
	return is_path_sep(folder.p[folder.len - 1]) || is_path_sep(path.p[folder.len]);
}

/* Whether text is ASCII, which is already in NFC. */
static bool is_ascii_text(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] >= 0x80)
		{
			return false;
		}
	}
	return true;
}

dd_string df_nfc_for_match(dd_string text, dd_arena* scratch)
{
	dd_string normalized = df_string_empty();
	if (is_ascii_text(text) || sys_normalize_nfc(text, scratch, &normalized) != DD_OK)
	{
		return df_string_empty();
	}
	return normalized;
}

/* text unchanged when it is ASCII (already NFC); else its NFC form, made in scratch: Korean (and other) text that
   differs only in normalization form - precomposed NFC against decomposed NFD jamo - matches. Applied to search text
   alone, never to a file path, which stays byte-exact. */
static dd_string nfc_view(dd_string text, dd_arena* scratch)
{
	const dd_string normalized = df_nfc_for_match(text, scratch);
	return normalized.len > 0 ? normalized : text;
}

/* The query side was normalised once, when the term was made. */
static dd_string nfc_query(const df_search_term* term)
{
	return term->nfc_text.len > 0 ? term->nfc_text : term->text;
}

static dd_string format_size_str(uint64_t bytes, dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_size(bytes);
	const df_fmt_args args = {&arg, 1};
	return df_format(df_cs("{}"), args, out);
}

static int32_t utc_to_local_i64(int64_t utc, int64_t* out_local)
{
	if (utc == 0)
	{
		*out_local = 0;
		return 0;
	}
	if (sys_utc_to_local(utc, out_local) != DD_OK)
	{
		*out_local = utc;
	}
	return 0;
}

static uint32_t date_to_days_i64(int64_t instant)
{
	if (instant <= 0)
	{
		return 0;
	}
	const txt_date d = {(uint64_t)instant};
	return txt_date_to_days(d);
}

static txt_day date_to_day_i64(int64_t instant)
{
	if (instant <= 0)
	{
		txt_day empty = {0};
		return empty;
	}
	const txt_date d = {(uint64_t)instant};
	return txt_date_to_day(d);
}

/* ---- Feature words and location scopes ----------------------------------------------------------------------- */

static const df_feature_word g_feature_words[] = {
	{DD_STR("raw"), DF_ITEM_FEATURE_RAW},
	{DD_STR("hdr"), DF_ITEM_FEATURE_HDR},
	{DD_STR("animated"), DF_ITEM_FEATURE_ANIMATED},
	{DD_STR("animation"), DF_ITEM_FEATURE_ANIMATED},
	{DD_STR("animations"), DF_ITEM_FEATURE_ANIMATED},
	{DD_STR("transparent"), DF_ITEM_FEATURE_TRANSPARENT},
	{DD_STR("transparency"), DF_ITEM_FEATURE_TRANSPARENT},
	{DD_STR("alpha"), DF_ITEM_FEATURE_TRANSPARENT},
	{DD_STR("portrait"), DF_ITEM_FEATURE_PORTRAIT},
	{DD_STR("vertical"), DF_ITEM_FEATURE_PORTRAIT},
	{DD_STR("landscape"), DF_ITEM_FEATURE_LANDSCAPE},
	{DD_STR("horizontal"), DF_ITEM_FEATURE_LANDSCAPE},
	{DD_STR("square"), DF_ITEM_FEATURE_SQUARE},
	{DD_STR("wide"), DF_ITEM_FEATURE_WIDE},
	{DD_STR("panoramic"), DF_ITEM_FEATURE_WIDE},
	{DD_STR("slowmo"), DF_ITEM_FEATURE_SLOW_MOTION},
	{DD_STR("slowmotion"), DF_ITEM_FEATURE_SLOW_MOTION},
};

const df_feature_word* df_find_feature_word(dd_string word)
{
	const size_t n = sizeof g_feature_words / sizeof g_feature_words[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (txt_icmp(word, g_feature_words[i].word) == 0)
		{
			return &g_feature_words[i];
		}
	}
	return NULL;
}

dd_string df_feature_name(df_item_feature feature)
{
	const size_t n = sizeof g_feature_words / sizeof g_feature_words[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (g_feature_words[i].feature == feature)
		{
			return g_feature_words[i].word;
		}
	}
	return df_string_empty();
}

static const df_location_scope g_location_scopes[] = {
	{DD_STR("loc"), DF_LOCATION_LEVEL_ANY, true},
	{DD_STR("near"), DF_LOCATION_LEVEL_ANY, true},
	{DD_STR("place"), DF_LOCATION_LEVEL_PLACE, false},
	{DD_STR("city"), DF_LOCATION_LEVEL_PLACE, false},
	{DD_STR("state"), DF_LOCATION_LEVEL_STATE, false},
	{DD_STR("country"), DF_LOCATION_LEVEL_COUNTRY, false},
	{DD_STR("countries"), DF_LOCATION_LEVEL_COUNTRY, false},
};

const df_location_scope* df_find_location_scope(dd_string scope)
{
	const size_t n = sizeof g_location_scopes / sizeof g_location_scopes[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (txt_icmp(scope, g_location_scopes[i].name) == 0)
		{
			return &g_location_scopes[i];
		}
	}
	return NULL;
}

dd_string df_location_scope_name(df_location_level level)
{
	const size_t n = sizeof g_location_scopes / sizeof g_location_scopes[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (g_location_scopes[i].level == level)
		{
			return g_location_scopes[i].name;
		}
	}
	return g_location_scopes[0].name;
}

df_location_scope_view df_location_scopes(void)
{
	return (df_location_scope_view){g_location_scopes, sizeof g_location_scopes / sizeof g_location_scopes[0]};
}

/* ---- Search result helpers ----------------------------------------------------------------------------------- */

bool df_search_result_is_match_key(const df_search_result* r, df_prop_id find_key)
{
	if (r->type == DF_SEARCH_RESULT_MATCH_LOCATION)
	{
		return find_key == DF_PROP_LONGITUDE || find_key == DF_PROP_LATITUDE || find_key == DF_PROP_LOCATION_COUNTRY ||
		       find_key == DF_PROP_LOCATION_PLACE || find_key == DF_PROP_LOCATION_STATE;
	}
	return find_key == r->key;
}

bool df_search_result_is_match_key_text(const df_search_result* r, df_prop_id find_key, dd_string find_text)
{
	size_t at = 0;
	return find_key == r->key && txt_ifind(r->text, find_text, &at);
}

/* ---- Item selector ------------------------------------------------------------------------------------------- */

df_item_selector df_item_selector_make(dd_string folder, bool recursive, dd_string wildcard)
{
	df_item_selector s;
	if (folder.len > 0)
	{
		uint8_t norm_buf[DF_PATH_CAP];
		const size_t copy_len = folder.len < sizeof norm_buf ? folder.len : sizeof norm_buf - 1;
		const bool win = windows_path_semantics();
		for (size_t i = 0; i < copy_len; ++i)
		{
			uint8_t c = folder.p[i];
			if (win && c == '/')
			{
				c = '\\';
			}
			norm_buf[i] = c;
		}
		size_t nlen = copy_len;
		while (nlen > 0 && is_path_sep(norm_buf[nlen - 1]))
		{
			if (!win && nlen == 1)
			{
				break;
			}
			if (win && nlen == 3 && is_ascii_alpha(norm_buf[0]) && norm_buf[1] == ':')
			{
				break;
			}
			if (win && nlen <= 2)
			{
				break;
			}
			--nlen;
		}
		if (win && nlen == 2 && is_ascii_alpha(norm_buf[0]) && norm_buf[1] == ':' && nlen + 1 < sizeof norm_buf)
		{
			norm_buf[nlen++] = '\\';
		}
		s.folder = df_intern(dd_string_make(norm_buf, nlen));
	}
	else
	{
		s.folder = df_string_empty();
	}
	s.wildcard = wildcard.len > 0 ? df_intern(wildcard) : df_intern(df_cs("*.*"));
	s.recursive = recursive;
	return s;
}

df_item_selector df_item_selector_parse(dd_string text)
{
	txt_selector parsed;
	txt_selector_parse(text, windows_path_semantics(), &parsed);
	return df_item_selector_make(parsed.root, parsed.recursive, parsed.wildcard);
}

dd_string df_item_selector_str(const df_item_selector* s, dd_slice_u8 out)
{
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	txt_str_out_add(&b, s->folder);

	const uint8_t sep = windows_path_semantics() ? (uint8_t)'\\' : (uint8_t)'/';
	const bool ends_with_sep = s->folder.len > 0 && is_path_sep(s->folder.p[s->folder.len - 1]);

	if (s->recursive)
	{
		if (!ends_with_sep && s->folder.len > 0)
		{
			txt_str_out_byte(&b, sep);
		}
		txt_str_out_add(&b, df_cs("**"));
	}

	if (df_item_selector_has_wildcard(s))
	{
		if (s->recursive || (!ends_with_sep && s->folder.len > 0))
		{
			txt_str_out_byte(&b, sep);
		}
		txt_str_out_add(&b, s->wildcard);
	}

	return df_text_copy(out, txt_str_out_text(&b));
}

bool df_item_selector_eq(const df_item_selector* a, const df_item_selector* b)
{
	return compare_path_text(a->folder, b->folder) == 0 && a->recursive == b->recursive &&
	       txt_icmp(a->wildcard, b->wildcard) == 0;
}

int32_t df_item_selector_cmp(const df_item_selector* a, const df_item_selector* b)
{
	const int32_t fc = compare_path_text(a->folder, b->folder);
	if (fc != 0)
	{
		return fc;
	}
	if (a->recursive != b->recursive)
	{
		return a->recursive ? 1 : -1;
	}
	return txt_icmp(a->wildcard, b->wildcard);
}

typedef enum unc_root
{
	UNC_ROOT_NONE = 0,
	UNC_ROOT_NOTHING,
	UNC_ROOT_SERVER
} unc_root;

static unc_root unc_root_of(dd_string trimmed)
{
	if (trimmed.len < 2 || !is_path_sep(trimmed.p[0]) || !is_path_sep(trimmed.p[1]))
	{
		return UNC_ROOT_NONE;
	}

	size_t share_sep = SIZE_MAX;
	for (size_t i = 2; i < trimmed.len; ++i)
	{
		if (is_path_sep(trimmed.p[i]))
		{
			share_sep = i;
			break;
		}
	}

	if (trimmed.len == 2 || share_sep == 2)
	{
		return UNC_ROOT_NOTHING;
	}
	if (share_sep != SIZE_MAX && share_sep + 1 != trimmed.len)
	{
		return UNC_ROOT_NONE;
	}
	return windows_path_semantics() ? UNC_ROOT_SERVER : UNC_ROOT_NOTHING;
}

bool df_item_selector_can_iterate(dd_string text)
{
	const dd_string trimmed = txt_str_trim(text);
	if (trimmed.len == 0)
	{
		return false;
	}
	if (unc_root_of(trimmed) == UNC_ROOT_SERVER)
	{
		return true;
	}
	txt_selector sel;
	txt_selector_parse(trimmed, windows_path_semantics(), &sel);
	const df_item_selector item_sel = df_item_selector_make(sel.root, sel.recursive, sel.wildcard);
	if (!is_path_str(item_sel.folder))
	{
		return false;
	}
	if (is_drive_str(item_sel.folder))
	{
		return true;
	}
	return df_path_is_folder(item_sel.folder);
}

bool df_is_path(dd_string text)
{
	return is_path_str(text);
}

bool df_is_probably_selector(dd_string text)
{
	return df_item_selector_can_iterate(text) && !str_contains_ascii(text, " #") && !str_contains_ascii(text, " @") &&
	       !str_contains_ascii(text, " *") && !str_contains_ascii(text, "** ") && !str_contains_ascii(text, "**\\ ") &&
	       !str_contains_ascii(text, "**/ ") && !str_contains_ascii(text, "\\ ") && !str_contains_ascii(text, "/ ");
}

/* ---- Quoting and scope-aware autocompletion ------------------------------------------------------------------ */

dd_string df_quote_term_value(dd_string text, dd_slice_u8 out)
{
	const uint8_t quote_char = !str_contains_byte(text, '"') ? (uint8_t)'"' : (uint8_t)'\'';
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	txt_str_out_byte(&b, quote_char);

	for (size_t i = 0; i < text.len; ++i)
	{
		txt_str_out_byte(&b, text.p[i]);
		if (text.p[i] == quote_char)
		{
			txt_str_out_byte(&b, quote_char);
		}
	}

	txt_str_out_byte(&b, quote_char);
	return df_text_copy(out, txt_str_out_text(&b));
}

dd_string df_quote_path_term(dd_string path, dd_slice_u8 out)
{
	if (!str_contains_byte(path, ' ') || (path.len > 0 && (path.p[0] == '"' || path.p[0] == '\'')))
	{
		return df_text_copy(out, path);
	}

	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	txt_str_out_byte(&b, '"');
	txt_str_out_add(&b, path);
	txt_str_out_byte(&b, '"');
	return df_text_copy(out, txt_str_out_text(&b));
}

df_search_scope_completion df_classify_search_scope(dd_string query)
{
	df_search_scope_completion result;
	memset(&result, 0, sizeof result);

	size_t start = 0;
	uint8_t quote = 0;
	for (size_t i = 0; i < query.len; ++i)
	{
		const uint8_t c = query.p[i];
		if (quote != 0)
		{
			if (c == quote)
			{
				if (i + 1 < query.len && query.p[i + 1] == quote)
				{
					++i;
				}
				else
				{
					quote = 0;
				}
			}
		}
		else if (c == '"' || c == '\'')
		{
			quote = c;
		}
		else if (txt_str_is_white_space(c))
		{
			start = i + 1;
		}
	}

	result.lead = str_sub(query, 0, start);
	const dd_string token = str_from(query, start);
	if (token.len == 0)
	{
		return result;
	}

	const size_t scope_count = sizeof g_location_scopes / sizeof g_location_scopes[0];
	for (size_t i = 0; i < scope_count; ++i)
	{
		char prefix_buf[32];
		txt_str_out pb = txt_str_out_make(dd_slice_of(prefix_buf, sizeof prefix_buf));
		txt_str_out_add(&pb, g_location_scopes[i].name);
		txt_str_out_byte(&pb, ':');
		const dd_string prefix = txt_str_out_text(&pb);

		if (txt_str_starts(token, prefix))
		{
			result.kind = DF_SEARCH_SCOPE_LOCATION;
			result.level = g_location_scopes[i].level;
			result.value = str_from(token, prefix.len);
			return result;
		}
	}

	if (txt_str_starts(token, df_cs("tag:")))
	{
		result.kind = DF_SEARCH_SCOPE_TAG;
		result.tag_as_scope = true;
		result.value = str_from(token, 4);
	}
	else if (token.p[0] == '#')
	{
		result.kind = DF_SEARCH_SCOPE_TAG;
		result.value = str_from(token, 1);
	}
	else if (token.p[0] == '@')
	{
		result.kind = DF_SEARCH_SCOPE_GROUP;
		result.value = str_from(token, 1);
	}
	else if (txt_str_starts(token, df_cs("without:")))
	{
		result.kind = DF_SEARCH_SCOPE_WITHOUT;
		result.value = str_from(token, 8);
	}
	else if (txt_str_starts(token, df_cs("with:")))
	{
		result.kind = DF_SEARCH_SCOPE_WITH;
		result.value = str_from(token, 5);
	}
	else if (txt_str_starts(token, df_cs("person:")) || txt_str_starts(token, df_cs("people:")) ||
	         (quote == 0 && token.len > 1 && token.p[token.len - 1] == '!' &&
	          str_find_byte(token, ':', 0) == SIZE_MAX && !is_path_str(token)))
	{
		result.kind = DF_SEARCH_SCOPE_PERSON;
		dd_string val = str_find_byte(token, ':', 0) == SIZE_MAX ? token : str_from(token, 7);
		result.confirmed_person = quote == 0 && val.len > 0 && val.p[val.len - 1] == '!';
		if (result.confirmed_person)
		{
			val.len -= 1;
		}
		if (val.len > 0 && (val.p[0] == '"' || val.p[0] == '\''))
		{
			const uint8_t delim = val.p[0];
			val = str_from(val, 1);
			if (val.len > 0 && val.p[val.len - 1] == delim)
			{
				val.len -= 1;
			}
		}
		result.value = val;
	}

	return result;
}

dd_string df_search_scope_vocab_query(const df_search_scope_completion* sc, dd_slice_u8 out)
{
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	if (sc->kind == DF_SEARCH_SCOPE_TAG)
	{
		txt_str_out_byte(&b, '#');
		txt_str_out_add(&b, sc->value);
		return df_text_copy(out, txt_str_out_text(&b));
	}
	if (sc->kind == DF_SEARCH_SCOPE_GROUP)
	{
		txt_str_out_byte(&b, '@');
		txt_str_out_add(&b, sc->value);
		return df_text_copy(out, txt_str_out_text(&b));
	}
	return df_text_copy(out, df_string_empty());
}

dd_string df_search_scope_format(const df_search_scope_completion* sc, dd_string candidate, dd_slice_u8 out)
{
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	switch (sc->kind)
	{
	case DF_SEARCH_SCOPE_TAG:
		if (sc->tag_as_scope)
		{
			txt_str_out_add(&b, df_cs("tag:"));
			txt_str_out_add(&b, txt_str_starts(candidate, df_cs("#")) ? str_from(candidate, 1) : candidate);
			return df_text_copy(out, txt_str_out_text(&b));
		}
		return df_text_copy(out, candidate);
	case DF_SEARCH_SCOPE_WITH:
		txt_str_out_add(&b, df_cs("with:"));
		txt_str_out_add(&b, candidate);
		return df_text_copy(out, txt_str_out_text(&b));
	case DF_SEARCH_SCOPE_WITHOUT:
		txt_str_out_add(&b, df_cs("without:"));
		txt_str_out_add(&b, candidate);
		return df_text_copy(out, txt_str_out_text(&b));
	case DF_SEARCH_SCOPE_PERSON:
	{
		char qbuf[DF_LINE_CAP];
		const dd_string quoted = df_quote_term_value(candidate, dd_slice_of(qbuf, sizeof qbuf));
		txt_str_out_add(&b, df_cs("person:"));
		txt_str_out_add(&b, quoted);
		if (sc->confirmed_person)
		{
			txt_str_out_byte(&b, '!');
		}
		return df_text_copy(out, txt_str_out_text(&b));
	}
	case DF_SEARCH_SCOPE_NONE:
	case DF_SEARCH_SCOPE_GROUP:
	case DF_SEARCH_SCOPE_LOCATION: return df_text_copy(out, candidate);
	}
	return df_text_copy(out, candidate);
}

/* ---- Modifiers and date parts -------------------------------------------------------------------------------- */

bool df_search_term_modifier_eq(const df_search_term_modifier* a, const df_search_term_modifier* b)
{
	return a->positive == b->positive && a->logical_op == b->logical_op && a->less_than == b->less_than &&
	       a->greater_than == b->greater_than && a->equals == b->equals && a->begin_group == b->begin_group &&
	       a->end_group == b->end_group;
}

int32_t df_search_term_modifier_cmp(const df_search_term_modifier* a, const df_search_term_modifier* b)
{
	if (a->positive != b->positive) return a->positive ? 1 : -1;
	if (a->logical_op != b->logical_op) return a->logical_op < b->logical_op ? -1 : 1;
	if (a->less_than != b->less_than) return a->less_than ? 1 : -1;
	if (a->greater_than != b->greater_than) return a->greater_than ? 1 : -1;
	if (a->equals != b->equals) return a->equals ? 1 : -1;
	if (a->begin_group != b->begin_group) return a->begin_group < b->begin_group ? -1 : 1;
	if (a->end_group != b->end_group) return a->end_group < b->end_group ? -1 : 1;
	return 0;
}

bool df_date_parts_eq(const df_date_parts* a, const df_date_parts* b)
{
	return a->age == b->age && a->year == b->year && a->month == b->month && a->day == b->day &&
	       a->target == b->target && a->occasion == b->occasion;
}

int32_t df_date_parts_cmp(const df_date_parts* a, const df_date_parts* b)
{
	if (a->age != b->age) return a->age < b->age ? -1 : 1;
	if (a->year != b->year) return a->year < b->year ? -1 : 1;
	if (a->month != b->month) return a->month < b->month ? -1 : 1;
	if (a->day != b->day) return a->day < b->day ? -1 : 1;
	if (a->target != b->target) return a->target < b->target ? -1 : 1;
	if (a->occasion != b->occasion) return a->occasion < b->occasion ? -1 : 1;
	return 0;
}

/* ---- Search term constructors & comparators ------------------------------------------------------------------ */

static void set_term_text(df_search_term* t, dd_string v)
{
	t->text = df_intern(v);
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string nfc = df_nfc_for_match(t->text, &scratch);
	t->nfc_text = nfc.len > 0 ? df_intern(nfc) : df_string_empty();
	dd_arena_free(&scratch);
	t->is_wildcard = txt_is_wildcard(t->text);
}

df_search_term df_search_term_make_flag(df_search_term_type type, df_search_term_modifier mods)
{
	df_search_term t;
	memset(&t, 0, sizeof t);
	t.type = type;
	t.modifiers = mods;
	t.coord_val = df_gps_empty();
	return t;
}

df_search_term df_search_term_make_text_type(df_search_term_type type, dd_string v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(type, mods);
	set_term_text(&t, v);
	return t;
}

df_search_term df_search_term_make_text(dd_string v, df_search_term_modifier mods)
{
	return df_search_term_make_text_type(DF_SEARCH_TERM_TEXT, v, mods);
}

df_search_term df_search_term_make_date(df_date_parts v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_DATE, mods);
	t.date_val = v;
	return t;
}

df_search_term df_search_term_make_coord(df_search_term_type type, df_gps coord, double km,
                                         df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(type, mods);
	t.coord_val = coord;
	t.float_val = km;
	return t;
}

df_search_term df_search_term_make_area(const df_map_location_area* area, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_AREA, mods);
	t.text = df_intern(df_text_of(dd_view_of((const uint8_t*)area->name, sizeof area->name)));
	t.location_cell = area->cell;
	t.location_cell_span = area->cell_span;
	return t;
}

df_search_term df_search_term_make_prop_text(df_prop_id k, dd_string v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_VALUE, mods);
	t.key = k;
	set_term_text(&t, v);
	return t;
}

df_search_term df_search_term_make_prop_int(df_prop_id k, int32_t v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_VALUE, mods);
	t.key = k;
	t.int_val = v;
	return t;
}

df_search_term df_search_term_make_prop_u64(df_prop_id k, uint64_t v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_VALUE, mods);
	t.key = k;
	t.int64_val = v;
	return t;
}

df_search_term df_search_term_make_prop_double(df_prop_id k, double v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_VALUE, mods);
	t.key = k;
	t.float_val = v;
	return t;
}

df_search_term df_search_term_make_prop_xy(df_prop_id k, df_xy16 v, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_VALUE, mods);
	t.key = k;
	t.xy_val = v;
	return t;
}

df_search_term df_search_term_make_has_type(df_prop_id k, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_HAS_TYPE, mods);
	t.key = k;
	return t;
}

df_search_term df_search_term_make_media_type(df_file_group_ref fg, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_MEDIA_TYPE, mods);
	t.fg_val = fg;
	return t;
}

df_search_term df_search_term_make_feature(df_item_feature feature, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_FEATURE, mods);
	t.int_val = (int32_t)feature;
	return t;
}

df_search_term df_search_term_in_folder(const df_item_selector* folder, df_search_term_modifier mods)
{
	df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_FOLDER, mods);
	char buf[DF_PATH_CAP];
	t.text = df_intern(df_item_selector_str(folder, dd_slice_of(buf, sizeof buf)));
	t.folder_val = *folder;
	return t;
}

bool df_search_term_needs_metadata(const df_search_term* t)
{
	return t->type == DF_SEARCH_TERM_TEXT || t->type == DF_SEARCH_TERM_VALUE || t->type == DF_SEARCH_TERM_HAS_TYPE ||
	       t->type == DF_SEARCH_TERM_DATE || t->type == DF_SEARCH_TERM_LOCATION ||
	       t->type == DF_SEARCH_TERM_HAS_LOCATION || t->type == DF_SEARCH_TERM_REMOTE ||
	       t->type == DF_SEARCH_TERM_AREA || t->type == DF_SEARCH_TERM_DUPLICATE ||
	       t->type == DF_SEARCH_TERM_PANORAMA || t->type == DF_SEARCH_TERM_FILM || t->type == DF_SEARCH_TERM_EPISODE ||
	       t->type == DF_SEARCH_TERM_IN_PROGRESS ||
	       (t->type == DF_SEARCH_TERM_FEATURE && df_search_term_feature(t) != DF_ITEM_FEATURE_RAW);
}

bool df_search_term_eq(const df_search_term* a, const df_search_term* b)
{
	return a->type == b->type && df_search_term_modifier_eq(&a->modifiers, &b->modifiers) && a->key == b->key &&
	       dd_string_eq(a->text, b->text) && a->by_word_start == b->by_word_start &&
	       a->confirmed_person == b->confirmed_person && a->int_val == b->int_val && a->int64_val == b->int64_val &&
	       equiv_f64(a->float_val, b->float_val, 0.00001) && df_gps_equal(a->coord_val, b->coord_val) &&
	       a->location_cell.x == b->location_cell.x && a->location_cell.y == b->location_cell.y &&
	       a->location_cell_span == b->location_cell_span && a->level == b->level && a->xy_val.x == b->xy_val.x &&
	       a->xy_val.y == b->xy_val.y && a->fg_val == b->fg_val && df_date_parts_eq(&a->date_val, &b->date_val);
}

int32_t df_search_term_cmp(const df_search_term* a, const df_search_term* b)
{
	if (a->type != b->type) return a->type < b->type ? -1 : 1;
	const int32_t mc = df_search_term_modifier_cmp(&a->modifiers, &b->modifiers);
	if (mc != 0) return mc;
	if (a->key != b->key) return a->key < b->key ? -1 : 1;
	const int32_t tc = str_cmp(a->text, b->text);
	if (tc != 0) return tc;
	if (a->is_wildcard != b->is_wildcard) return a->is_wildcard ? 1 : -1;
	if (a->by_word_start != b->by_word_start) return a->by_word_start ? 1 : -1;
	if (a->confirmed_person != b->confirmed_person) return a->confirmed_person ? 1 : -1;
	if (a->int_val != b->int_val) return a->int_val < b->int_val ? -1 : 1;
	if (a->int64_val != b->int64_val) return a->int64_val < b->int64_val ? -1 : 1;
	if (a->float_val != b->float_val) return a->float_val < b->float_val ? -1 : 1;
	const int32_t gc = df_gps_cmp(a->coord_val, b->coord_val);
	if (gc != 0) return gc;
	if (a->level != b->level) return a->level < b->level ? -1 : 1;
	if (a->xy_val.x != b->xy_val.x) return a->xy_val.x < b->xy_val.x ? -1 : 1;
	if (a->xy_val.y != b->xy_val.y) return a->xy_val.y < b->xy_val.y ? -1 : 1;
	if (a->fg_val != b->fg_val) return (uintptr_t)a->fg_val < (uintptr_t)b->fg_val ? -1 : 1;
	return df_date_parts_cmp(&a->date_val, &b->date_val);
}

/* ---- Term formatting ----------------------------------------------------------------------------------------- */

static bool is_special_term_char(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\'' || c == '"' || c == '!' || c == '-' || c == '<' || c == '>' || c == '=' ||
	       c == '&' || c == '@' || (c != ':' && df_tokenizer_is_delimiter_char(c));
}

static dd_string term_quote(dd_string term_text, dd_slice_u8 out)
{
	bool has_special = false;
	for (size_t i = 0; i < term_text.len; ++i)
	{
		if (is_special_term_char(term_text.p[i]))
		{
			has_special = true;
			break;
		}
	}

	if (!has_special &&
	    (txt_icmp(term_text, df_cs("and")) == 0 || txt_icmp(term_text, df_cs("or")) == 0 ||
	     txt_icmp(term_text, df_tt(DF_T_QUERY_AND)) == 0 || txt_icmp(term_text, df_tt(DF_T_QUERY_OR)) == 0))
	{
		has_special = true;
	}

	if (!has_special)
	{
		const size_t colon_pos = str_find_byte(term_text, ':', 0);
		if (colon_pos != SIZE_MAX && colon_pos != 1)
		{
			for (size_t i = 0; i < colon_pos; ++i)
			{
				if (!is_ascii_digit(term_text.p[i]))
				{
					has_special = true;
					break;
				}
			}
		}
	}

	return has_special ? df_quote_term_value(term_text, out) : df_text_copy(out, term_text);
}

static void trim_trailing_zeros_buf(char* buf, size_t* len)
{
	bool has_dot = false;
	for (size_t i = 0; i < *len; ++i)
	{
		if (buf[i] == '.')
		{
			has_dot = true;
			break;
		}
	}
	if (!has_dot)
	{
		return;
	}
	while (*len > 0 && buf[*len - 1] == '0')
	{
		--(*len);
	}
	if (*len > 0 && buf[*len - 1] == '.')
	{
		--(*len);
	}
	buf[*len] = 0;
}

static dd_string format_search_coordinate(double v, dd_slice_u8 out)
{
	char buf[64];
	const int n = snprintf(buf, sizeof buf, "%.6f", v);
	size_t len = n > 0 ? (size_t)n : 0;
	if (len >= sizeof buf)
	{
		len = sizeof buf - 1;
	}
	trim_trailing_zeros_buf(buf, &len);
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, len));
}

static dd_string format_search_number(double v, dd_slice_u8 out)
{
	char buf[64];
	const int n = snprintf(buf, sizeof buf, "%.9g", v);
	size_t len = n > 0 ? (size_t)n : 0;
	if (len >= sizeof buf)
	{
		len = sizeof buf - 1;
	}
	trim_trailing_zeros_buf(buf, &len);
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, len));
}

static dd_string format_search_distance(double km, dd_slice_u8 out)
{
	char buf[64];
	const double val = km < 1.0 ? km * 1000.0 : km;
	const int n = snprintf(buf, sizeof buf, "%.4f", val);
	size_t len = n > 0 ? (size_t)n : 0;
	if (len >= sizeof buf)
	{
		len = sizeof buf - 1;
	}
	trim_trailing_zeros_buf(buf, &len);
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	txt_str_out_add(&b, dd_string_make((const uint8_t*)buf, len));
	txt_str_out_add(&b, df_cs(km < 1.0 ? "m" : "km"));
	return df_text_copy(out, txt_str_out_text(&b));
}

static dd_string quote_location_value(dd_string prefix, dd_string value, const df_search_term* term, dd_slice_u8 out)
{
	char cand_buf[DF_LINE_CAP];
	txt_str_out cb = txt_str_out_make(dd_slice_of(cand_buf, sizeof cand_buf));
	txt_str_out_add(&cb, prefix);
	txt_str_out_add(&cb, value);

	df_search reparsed;
	if (df_search_parse(txt_str_out_text(&cb), &reparsed) == DD_OK && reparsed.term_count == 1)
	{
		df_search_term expected = *term;
		expected.modifiers = df_search_term_modifier_make(true);
		if (df_search_term_eq(&reparsed.terms[0], &expected))
		{
			return df_text_copy(out, value);
		}
	}

	return term_quote(value, out);
}

static dd_string format_xy_val(df_xy16 xy, dd_slice_u8 out)
{
	char buf[32];
	int n;
	if (xy.y != 0)
	{
		n = snprintf(buf, sizeof buf, "%d/%d", (int)xy.x, (int)xy.y);
	}
	else
	{
		n = snprintf(buf, sizeof buf, "%d", (int)xy.x);
	}
	const size_t len = n > 0 ? (size_t)n : 0;
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, len));
}

static dd_string format_term_value(const df_search_term* term, dd_slice_u8 out)
{
	const df_prop_key* const t = df_prop_key_of(term->key);
	const int32_t n = term->int_val;
	const double d = term->float_val;
	const df_xy16 xy = term->xy_val;
	const uint64_t n64 = term->int64_val;

	if (t->data_type == DF_PROP_TYPE_STRING || term->text.len > 0)
	{
		return df_text_copy(out, term->text);
	}
	if (t->data_type == DF_PROP_TYPE_DATE)
	{
		const txt_date dt = txt_date_from_days((uint32_t)n);
		return df_format_date((int64_t)dt.intervals, out);
	}
	if (term->key == DF_PROP_F_NUMBER) return df_format_f_num(d, out);
	if (term->key == DF_PROP_MEGAPIXELS)
	{
		char buf[32];
		const int len = snprintf(buf, sizeof buf, "%1.1f", d);
		return df_text_copy(out, dd_string_make((const uint8_t*)buf, len > 0 ? (size_t)len : 0));
	}
	if (term->key == DF_PROP_DIMENSIONS) return df_format_dimensions((ld_size){xy.x, xy.y}, out);
	if (term->key == DF_PROP_DURATION) return df_format_duration(n, out);
	if (term->key == DF_PROP_EXPOSURE_TIME)
	{
		char nb[64];
		const dd_string num = format_search_number(d, dd_slice_of(nb, sizeof nb));
		txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
		txt_str_out_add(&b, num);
		txt_str_out_byte(&b, 's');
		return df_text_copy(out, txt_str_out_text(&b));
	}
	if (term->key == DF_PROP_ISO_SPEED) return df_format_iso(n, out);
	if (term->key == DF_PROP_LATITUDE || term->key == DF_PROP_LONGITUDE) return df_format_gps(d, out);
	if (term->key == DF_PROP_AUDIO_CHANNELS) return df_format_audio_channels(n, out);
	if (term->key == DF_PROP_AUDIO_SAMPLE_TYPE)
	{
		return df_text_copy(out, df_format_audio_sample_type((df_audio_sample_t)n));
	}
	if (term->key == DF_PROP_STREAMS) return df_format_streams(n, out);
	if (term->key == DF_PROP_TRACK_NUM || term->key == DF_PROP_DISK_NUM || term->key == DF_PROP_EPISODE)
	{
		return format_xy_val(xy, out);
	}
	if (term->key == DF_PROP_FOCAL_LENGTH)
	{
		char nb[64];
		const dd_string num = format_search_number(d, dd_slice_of(nb, sizeof nb));
		txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
		txt_str_out_add(&b, num);
		txt_str_out_add(&b, df_cs("mm"));
		return df_text_copy(out, txt_str_out_text(&b));
	}
	if (t->data_type == DF_PROP_TYPE_FLOAT32) return format_search_number(d, out);
	if (term->key == DF_PROP_FILE_SIZE) return format_size_str(n64, out);
	if (t->data_type == DF_PROP_TYPE_INT32 || term->key == DF_PROP_RATING || term->key == DF_PROP_ORIENTATION ||
	    term->key == DF_PROP_YEAR)
	{
		char buf[32];
		const int len = snprintf(buf, sizeof buf, "%" PRId32, n);
		return df_text_copy(out, dd_string_make((const uint8_t*)buf, len > 0 ? (size_t)len : 0));
	}
	if (t->data_type == DF_PROP_TYPE_UINT32)
	{
		char buf[32];
		const int len = snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)n);
		return df_text_copy(out, dd_string_make((const uint8_t*)buf, len > 0 ? (size_t)len : 0));
	}

	LD_CHECK(false);
}

dd_string df_format_term(const df_search_term* term, dd_slice_u8 out)
{
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});

	if (term->modifiers.less_than) txt_str_out_byte(&b, '<');
	if (term->modifiers.greater_than) txt_str_out_byte(&b, '>');
	if (term->modifiers.equals) txt_str_out_byte(&b, '=');
	if (term->modifiers.less_than || term->modifiers.greater_than || term->modifiers.equals)
	{
		txt_str_out_byte(&b, ' ');
	}

	if (term->type == DF_SEARCH_TERM_HAS_TYPE)
	{
		const dd_string scope = df_tt(term->modifiers.positive ? DF_T_QUERY_WITH : DF_T_QUERY_WITHOUT);
		txt_str_out_add(&b, scope);
		txt_str_out_add(&b, df_cs(": "));
		txt_str_out_add(&b, df_prop_key_of(term->key)->name);
	}
	else if (term->type == DF_SEARCH_TERM_HAS_LOCATION)
	{
		const dd_string scope = df_tt(term->modifiers.positive ? DF_T_QUERY_WITH : DF_T_QUERY_WITHOUT);
		txt_str_out_add(&b, scope);
		txt_str_out_add(&b, df_cs(": location"));
	}
	else
	{
		if (!term->modifiers.positive)
		{
			txt_str_out_byte(&b, '-');
		}

		char tmp1[DF_LINE_CAP];
		char tmp2[DF_LINE_CAP];

		switch (term->type)
		{
		case DF_SEARCH_TERM_EMPTY: break;
		case DF_SEARCH_TERM_TEXT: txt_str_out_add(&b, term_quote(term->text, dd_slice_of(tmp1, sizeof tmp1))); break;
		case DF_SEARCH_TERM_VALUE:
		{
			const dd_string val = format_term_value(term, dd_slice_of(tmp1, sizeof tmp1));
			if (term->key == DF_PROP_TAG)
			{
				txt_str_out_byte(&b, '#');
				txt_str_out_add(&b, term_quote(val, dd_slice_of(tmp2, sizeof tmp2)));
			}
			else if (term->key == DF_PROP_FILE_SIZE)
			{
				txt_str_out_add(&b, df_prop_key_of(term->key)->name);
				txt_str_out_add(&b, df_cs(": "));
				txt_str_out_add(&b, val);
			}
			else if (term->key == DF_PROP_PERSON)
			{
				txt_str_out_add(&b, df_prop_key_of(term->key)->name);
				txt_str_out_add(&b, df_cs(": "));
				txt_str_out_add(&b, term->by_word_start
				                        ? term->text
				                        : df_quote_term_value(term->text, dd_slice_of(tmp2, sizeof tmp2)));
				if (term->confirmed_person)
				{
					txt_str_out_byte(&b, '!');
				}
			}
			else
			{
				txt_str_out_add(&b, df_prop_key_of(term->key)->name);
				txt_str_out_add(&b, df_cs(": "));
				txt_str_out_add(&b, term_quote(val, dd_slice_of(tmp2, sizeof tmp2)));
			}
			break;
		}
		case DF_SEARCH_TERM_MEDIA_TYPE:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_file_group_display_name(term->fg_val, false, dd_slice_of(tmp1, sizeof tmp1)));
			break;
		case DF_SEARCH_TERM_DATE:
			if (term->date_val.occasion != DF_OCCASION_NONE)
			{
				const df_text_id scope_id = term->date_val.target == DF_DATE_PARTS_CREATED    ? DF_T_QUERY_CREATED
				                            : term->date_val.target == DF_DATE_PARTS_MODIFIED ? DF_T_QUERY_MODIFIED
				                                                                              : DF_T_QUERY_ORIGINAL;
				dd_string name = term->text;
				if (name.len == 0)
				{
					const dd_string en = df_occasion_display_name(term->date_val.occasion, df_cs("en"));
					size_t l = 0;
					(void)txt_lower_string(en, dd_slice_of(tmp1, sizeof tmp1), &l);
					name = dd_string_make((const uint8_t*)tmp1, l);
				}
				txt_str_out_add(&b, df_format_occasion_term(df_tt(scope_id), name, dd_slice_of(tmp2, sizeof tmp2)));
			}
			else
			{
				if (term->date_val.target == DF_DATE_PARTS_CREATED)
				{
					txt_str_out_add(&b, df_tt(DF_T_QUERY_CREATED));
					txt_str_out_byte(&b, ':');
				}
				else if (term->date_val.target == DF_DATE_PARTS_ORIGINAL)
				{
					txt_str_out_add(&b, df_tt(DF_T_QUERY_ORIGINAL));
					txt_str_out_byte(&b, ':');
				}
				else if (term->date_val.target == DF_DATE_PARTS_MODIFIED)
				{
					txt_str_out_add(&b, df_tt(DF_T_QUERY_MODIFIED));
					txt_str_out_byte(&b, ':');
				}

				if (term->date_val.age != 0)
				{
					if (term->date_val.target == DF_DATE_PARTS_ANY)
					{
						txt_str_out_add(&b, df_tt(DF_T_QUERY_AGE));
						txt_str_out_byte(&b, ':');
					}
					const int len = snprintf(tmp1, sizeof tmp1, "%" PRId32, term->date_val.age);
					if (len > 0)
					{
						txt_str_out_add(&b, dd_string_make((const uint8_t*)tmp1, (size_t)len));
					}
				}
				else
				{
					const bool is_month_only = term->date_val.year == 0 && term->date_val.day == 0;
					bool is_cat = false;
					if (term->date_val.year != 0)
					{
						const int len = snprintf(tmp1, sizeof tmp1, "%" PRId32, term->date_val.year);
						if (len > 0)
						{
							txt_str_out_add(&b, dd_string_make((const uint8_t*)tmp1, (size_t)len));
						}
						is_cat = true;
					}
					if (term->date_val.month != 0)
					{
						if (is_cat) txt_str_out_byte(&b, '-');
						txt_str_out_add(&b, is_month_only ? txt_month_name(NULL, term->date_val.month, true)
						                                  : txt_month_short_name(NULL, term->date_val.month, true));
						is_cat = true;
					}
					if (term->date_val.day != 0)
					{
						if (is_cat) txt_str_out_byte(&b, '-');
						const int len = snprintf(tmp1, sizeof tmp1, "%" PRId32, term->date_val.day);
						if (len > 0)
						{
							txt_str_out_add(&b, dd_string_make((const uint8_t*)tmp1, (size_t)len));
						}
					}
				}
			}
			break;
		case DF_SEARCH_TERM_LOCATION:
		{
			txt_str_out pb = txt_str_out_make(dd_slice_of(tmp1, sizeof tmp1));
			txt_str_out_add(&pb, df_location_scope_name(term->level));
			txt_str_out_byte(&pb, ':');
			const dd_string prefix = txt_str_out_text(&pb);
			txt_str_out_add(&b, prefix);

			if (df_gps_is_valid(term->coord_val))
			{
				char cb[64];
				txt_str_out_add(&b, format_search_coordinate(term->coord_val.latitude, dd_slice_of(cb, sizeof cb)));
				txt_str_out_byte(&b, ',');
				txt_str_out_add(&b, format_search_coordinate(term->coord_val.longitude, dd_slice_of(cb, sizeof cb)));
				if (term->float_val > 0.0)
				{
					txt_str_out_byte(&b, ',');
					txt_str_out_add(&b, format_search_distance(term->float_val, dd_slice_of(cb, sizeof cb)));
				}
			}
			else if (term->float_val > 0.0)
			{
				char pq_buf[DF_LINE_CAP];
				char dbuf[64];
				txt_str_out pq = txt_str_out_make(dd_slice_of(pq_buf, sizeof pq_buf));
				txt_str_out_add(&pq, term->text);
				txt_str_out_add(&pq, df_cs(", "));
				txt_str_out_add(&pq, format_search_distance(term->float_val, dd_slice_of(dbuf, sizeof dbuf)));
				txt_str_out_add(&b, quote_location_value(prefix, txt_str_out_text(&pq), term,
				                                         dd_slice_of(tmp2, sizeof tmp2)));
			}
			else
			{
				txt_str_out_add(&b, quote_location_value(prefix, term->text, term, dd_slice_of(tmp2, sizeof tmp2)));
			}
			break;
		}
		case DF_SEARCH_TERM_AREA:
			txt_str_out_add(&b, df_cs("area:"));
			txt_str_out_add(&b, term_quote(term->text, dd_slice_of(tmp1, sizeof tmp1)));
			break;
		case DF_SEARCH_TERM_EXTENSION:
			txt_str_out_add(&b, df_cs("ext:"));
			txt_str_out_add(&b, term->text);
			break;
		case DF_SEARCH_TERM_VOLUME:
			txt_str_out_add(&b, df_cs("volume:"));
			txt_str_out_add(&b, term_quote(term->text, dd_slice_of(tmp1, sizeof tmp1)));
			break;
		case DF_SEARCH_TERM_DUPLICATE:
			if (term->text.len == 0)
			{
				txt_str_out_byte(&b, '@');
				txt_str_out_add(&b, df_cs(DF_WORD_DUPLICATES));
			}
			else
			{
				txt_str_out_add(&b, df_cs(DF_WORD_DUPLICATES));
				txt_str_out_byte(&b, ':');
				txt_str_out_add(&b, df_quote_term_value(term->text, dd_slice_of(tmp1, sizeof tmp1)));
			}
			break;
		case DF_SEARCH_TERM_REMOTE:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_cs(DF_WORD_REMOTE));
			break;
		case DF_SEARCH_TERM_PANORAMA:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_cs(DF_WORD_PANORAMA));
			break;
		case DF_SEARCH_TERM_FILM:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_cs(DF_WORD_MOVIE));
			break;
		case DF_SEARCH_TERM_EPISODE:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_cs(DF_WORD_EPISODE));
			break;
		case DF_SEARCH_TERM_IN_PROGRESS:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_cs(DF_WORD_IN_PROGRESS));
			break;
		case DF_SEARCH_TERM_FEATURE:
			txt_str_out_byte(&b, '@');
			txt_str_out_add(&b, df_feature_name(df_search_term_feature(term)));
			break;
		case DF_SEARCH_TERM_FACE_FOUND: txt_str_out_add(&b, df_cs("@face")); break;
		case DF_SEARCH_TERM_FACE:
		{
			bool special = false;
			for (size_t i = 0; i < term->text.len; ++i)
			{
				if (is_special_term_char(term->text.p[i]))
				{
					special = true;
					break;
				}
			}
			txt_str_out_add(&b, df_cs("face:"));
			txt_str_out_add(&b, special ? df_quote_term_value(term->text, dd_slice_of(tmp1, sizeof tmp1)) : term->text);
			break;
		}
		case DF_SEARCH_TERM_FOLDER: txt_str_out_add(&b, term_quote(term->text, dd_slice_of(tmp1, sizeof tmp1))); break;
		case DF_SEARCH_TERM_HAS_TYPE:
		case DF_SEARCH_TERM_HAS_LOCATION: break;
		}
	}

	return df_text_copy(out, txt_str_out_text(&b));
}

/* ---- Volume labels ------------------------------------------------------------------------------------------- */

static int32_t cmp_drive_label_longest(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_drive_label* la = (const df_drive_label*)a;
	const df_drive_label* lb = (const df_drive_label*)b;
	if (la->path.len != lb->path.len)
	{
		return la->path.len > lb->path.len ? -1 : 1;
	}
	return 0;
}

dd_status df_labelled_drives(df_array* out_labels)
{
	df_array_clear(out_labels);
	uint8_t scratch_buf[4096];
	dd_arena scratch = {0};
	dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 4096);

	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* block = NULL;
	const dd_status st = sys_drives_scan(&scratch, &pack, &block, NULL);
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return st;
	}

	size_t count = 0;
	const sys_drive* drives = sys_drives_entries(block, &count);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string name = dd_block_string(block, drives[i].name);
		const dd_string vol = dd_block_string(block, drives[i].vol_name);
		if (name.len > 0 && vol.len > 0)
		{
			df_drive_label* slot = (df_drive_label*)df_array_push(out_labels);
			if (slot == NULL)
			{
				dd_block_free(block, df_alloc());
				return DD_NO_MEMORY;
			}
			slot->path = df_intern(name);
			slot->label = df_intern(vol);
		}
	}

	dd_block_free(block, df_alloc());
	return df_array_sort(out_labels, cmp_drive_label_longest, NULL);
}

dd_status df_labelled_drives_from_for_tests(const df_drive_label* drives, size_t count, df_array* out_labels)
{
	df_array_clear(out_labels);
	for (size_t i = 0; i < count; ++i)
	{
		if (drives[i].path.len > 0 && drives[i].label.len > 0)
		{
			df_drive_label* slot = (df_drive_label*)df_array_push(out_labels);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			slot->path = df_intern(drives[i].path);
			slot->label = df_intern(drives[i].label);
		}
	}
	return df_array_sort(out_labels, cmp_drive_label_longest, NULL);
}

bool df_match_volume_label(dd_string folder_name, df_drive_label_view drive_labels, const df_search_term* term)
{
	for (size_t i = 0; i < drive_labels.len; ++i)
	{
		if (folder_contains_str(drive_labels.p[i].path, folder_name))
		{
			return df_text_term_same(term, drive_labels.p[i].label);
		}
	}
	return false;
}

/* ---- Coalescing tokenizer parts ------------------------------------------------------------------------------ */

static bool is_distance_token(dd_string token)
{
	size_t i = 0;
	while (i < token.len && (is_ascii_digit(token.p[i]) || token.p[i] == '.'))
	{
		++i;
	}
	if (i == 0 || i == token.len)
	{
		return false;
	}
	const dd_string unit = str_from(token, i);
	return txt_icmp(unit, df_cs("km")) == 0 || txt_icmp(unit, df_cs("m")) == 0 || txt_icmp(unit, df_cs("mi")) == 0 ||
	       txt_icmp(unit, df_cs("mile")) == 0 || txt_icmp(unit, df_cs("miles")) == 0;
}

static bool is_size_unit_token(dd_string token)
{
	return txt_icmp(token, df_cs("kb")) == 0 || txt_icmp(token, df_cs("mb")) == 0 ||
	       txt_icmp(token, df_cs("gb")) == 0 || txt_icmp(token, df_cs("tb")) == 0;
}

void df_coalesce_parts(df_search_part* parts, size_t count, size_t* out_count)
{
	size_t write = 0;
	for (size_t i = 0; i < count; ++i)
	{
		df_search_part part = parts[i];
		if (write > 0 && part.scope.len == 0 && !part.confirmed_person &&
		    df_search_term_modifier_is_defaults(&part.modifier))
		{
			df_search_part* previous = &parts[write - 1];
			if (df_prop_from_prefix(previous->scope)->id == DF_PROP_FILE_SIZE && !part.literal &&
			    is_size_unit_token(part.term) && txt_str_is_probably_num(previous->term))
			{
				char buf[DF_LINE_CAP];
				txt_str_out b = txt_str_out_make(dd_slice_of(buf, sizeof buf));
				txt_str_out_add(&b, previous->term);
				txt_str_out_add(&b, part.term);
				previous->term = df_intern(txt_str_out_text(&b));
				continue;
			}

			if (df_find_location_scope(previous->scope) != NULL && !part.literal &&
			    (part.after_comma || is_distance_token(part.term) || df_is_country_code(part.term)))
			{
				char buf[DF_LINE_CAP];
				txt_str_out b = txt_str_out_make(dd_slice_of(buf, sizeof buf));
				txt_str_out_add(&b, previous->term);
				txt_str_out_add(&b, df_cs(", "));
				txt_str_out_add(&b, part.term);
				previous->term = df_intern(txt_str_out_text(&b));
				continue;
			}
		}

		parts[write++] = part;
	}
	*out_count = write;
}

/* ---- Related info -------------------------------------------------------------------------------------------- */

int64_t df_related_info_created(const df_related_info* r)
{
	if (r->metadata_created != 0)
	{
		return r->metadata_created;
	}
	int64_t local = 0;
	utc_to_local_i64(r->file_created, &local);
	return local;
}

void df_related_info_load(df_related_info* self, const df_item* item)
{
	memset(self, 0, sizeof *self);
	self->gps = df_gps_empty();

	char path_buf[DF_PATH_CAP];
	self->path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
	self->name = item->name;
	self->size = item->size;
	self->file_created = item->file_created;
	self->ft = item->ft;
	self->crc32c = item->crc32c;

	if (item->file != NULL)
	{
		self->group = item->file->duplicates.group;
		self->exact_group = item->file->exact_duplicate_group;
		self->duplicate_grade = item->file->duplicates.grade;
		self->duplicate_crowded = item->file->duplicates.same_picture_crowded != 0;
		self->phash = df_index_file_phash(item->file);
	}

	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* details = df_item_details_of(md);
	if (md != NULL)
	{
		self->gps = md->coordinate;
		self->metadata_created = df_item_metadata_created(md);
		self->dimensions = df_item_metadata_dimensions(md);
		self->album = df_interned_text(details->album);
		self->album_artist = df_interned_text(details->album_artist);
		self->show = df_interned_text(details->show);
		self->title = df_interned_text(md->title);
		self->year = md->year;
		self->kind = md->kind;
		self->season = details->season;
		self->episode = details->episode;
		self->disk = details->disk;
		self->track = details->track;
	}

	self->is_loaded = true;
}

/* ---- df_search queries and builders -------------------------------------------------------------------------- */

void df_search_init(df_search* self)
{
	memset(self, 0, sizeof *self);
	self->related.gps = df_gps_empty();
}

bool df_search_is_empty(const df_search* self)
{
	return self->selector_count == 0 && self->related.path.len == 0 && self->term_count == 0;
}

bool df_search_has_volume_term(const df_search* self)
{
	return df_search_has_term_type(self, DF_SEARCH_TERM_VOLUME);
}

bool df_search_has_named_location(const df_search* self)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_LOCATION && !df_gps_is_valid(t->coord_val) && t->text.len > 0)
		{
			return true;
		}
	}
	return false;
}

const df_search_term* df_search_single_place_term(const df_search* self)
{
	const df_search_term* found = NULL;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (t->type != DF_SEARCH_TERM_LOCATION)
		{
			continue;
		}
		if (found != NULL || df_gps_is_valid(t->coord_val) || t->text.len == 0)
		{
			return NULL;
		}
		found = t;
	}
	return found;
}

void df_search_set_place_distance(df_search* self, double km)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_LOCATION && !df_gps_is_valid(t->coord_val) && t->text.len > 0)
		{
			t->float_val = km;
		}
	}
	self->raw = df_string_empty();
}

void df_search_set_place_name(df_search* self, dd_string name)
{
	const dd_string interned = df_intern(name);
	for (size_t i = 0; i < self->term_count; ++i)
	{
		df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_LOCATION && !df_gps_is_valid(t->coord_val) && t->text.len > 0)
		{
			set_term_text(t, interned);
		}
	}
	self->raw = df_string_empty();
}

bool df_search_is_showing_folder(const df_search* self)
{
	return self->selector_count == 1 && !self->selectors[0].recursive;
}

bool df_search_has_selector(const df_search* self)
{
	return self->selector_count > 0;
}

bool df_search_is_folder(const df_search* self)
{
	return self->selector_count > 0 && self->term_count == 0;
}

bool df_search_has_recursive_selector(const df_search* self)
{
	for (size_t i = 0; i < self->selector_count; ++i)
	{
		if (self->selectors[i].recursive)
		{
			return true;
		}
	}
	return false;
}

void df_search_remove_recursive(df_search* self)
{
	for (size_t i = 0; i < self->selector_count; ++i)
	{
		self->selectors[i].recursive = false;
	}
	self->raw = df_string_empty();
}

void df_search_set_recursive(df_search* self, bool recursive)
{
	for (size_t i = 0; i < self->selector_count; ++i)
	{
		self->selectors[i].recursive = recursive;
	}
	self->raw = df_string_empty();
}

bool df_search_has_terms(const df_search* self)
{
	return self->term_count > 0;
}

bool df_search_can_match_folder(const df_search* self)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].type == DF_SEARCH_TERM_TEXT && str_contains_ascii(self->terms[i].text, "**"))
		{
			return true;
		}
	}
	return false;
}

bool df_search_needs_metadata(const df_search* self)
{
	if (df_search_has_related(self))
	{
		return true;
	}
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (df_search_term_needs_metadata(&self->terms[i]))
		{
			return true;
		}
	}
	return false;
}

bool df_search_reads_faces(const df_search* self)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_FACE || t->type == DF_SEARCH_TERM_FACE_FOUND || t->type == DF_SEARCH_TERM_TEXT ||
		    ((t->type == DF_SEARCH_TERM_VALUE || t->type == DF_SEARCH_TERM_HAS_TYPE) && t->key == DF_PROP_PERSON))
		{
			return true;
		}
	}
	return false;
}

bool df_search_has_related(const df_search* self)
{
	return self->related.path.len > 0;
}

bool df_search_has_date(const df_search* self)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (df_search_term_is_date(&self->terms[i]))
		{
			return true;
		}
	}
	return false;
}

int32_t df_search_year(const df_search* self)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].type == DF_SEARCH_TERM_DATE && self->terms[i].date_val.year != 0)
		{
			return self->terms[i].date_val.year;
		}
	}
	return 0;
}

df_date_parts df_search_find_date_parts(const df_search* self)
{
	df_date_parts result;
	memset(&result, 0, sizeof result);
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_DATE && df_search_term_no_modifiers(t) &&
		    t->date_val.occasion == DF_OCCASION_NONE)
		{
			if (t->date_val.age != 0) result.age = t->date_val.age;
			if (t->date_val.day != 0) result.day = t->date_val.day;
			if (t->date_val.month != 0) result.month = t->date_val.month;
			if (t->date_val.year != 0) result.year = t->date_val.year;
			result.target = t->date_val.target;
		}
	}
	return result;
}

static int32_t days_per_month(int32_t month, int32_t year)
{
	if (month == 4 || month == 6 || month == 9 || month == 11)
	{
		return 30;
	}
	if (month == 2)
	{
		const bool leap = (year >= 0 && year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
		return leap ? 29 : 28;
	}
	return 31;
}

static void clear_stepped_dates(df_search* self)
{
	size_t write = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (!(df_search_term_is_date(t) && t->date_val.occasion == DF_OCCASION_NONE))
		{
			self->terms[write++] = *t;
		}
	}
	self->term_count = write;
	self->raw = df_string_empty();
}

void df_search_next_date(df_search* self, bool forward)
{
	df_date_parts parts = df_search_find_date_parts(self);

	if (parts.day != 0 && parts.month != 0)
	{
		if (forward)
		{
			const int32_t dim = days_per_month(parts.month, parts.year != 0 ? parts.year : -1);
			parts.day += 1;
			if (parts.day > dim)
			{
				parts.day = 1;
				parts.month += 1;
				if (parts.month > 12)
				{
					parts.month = 1;
					if (parts.year != 0)
					{
						parts.year += 1;
					}
				}
			}
		}
		else
		{
			parts.day -= 1;
			if (parts.day < 1)
			{
				parts.month -= 1;
				if (parts.month < 1)
				{
					parts.month = 12;
					if (parts.year != 0)
					{
						parts.year -= 1;
					}
				}
				parts.day = days_per_month(parts.month, parts.year != 0 ? parts.year : -1);
			}
		}
		clear_stepped_dates(self);
		(void)df_search_add_day(self, parts.day, parts.month, parts.year, parts.target);
	}
	else if (parts.year != 0 && parts.month != 0)
	{
		if (forward)
		{
			parts.month += 1;
			if (parts.month > 12)
			{
				parts.year += 1;
				parts.month = 1;
			}
		}
		else
		{
			parts.month -= 1;
			if (parts.month < 1)
			{
				parts.year -= 1;
				parts.month = 12;
			}
		}
		clear_stepped_dates(self);
		(void)df_search_add_day(self, 0, parts.month, parts.year, parts.target);
	}
	else if (parts.year != 0)
	{
		parts.year += forward ? 1 : -1;
		clear_stepped_dates(self);
		(void)df_search_add_year(self, parts.year, parts.target);
	}
	else if (parts.month != 0)
	{
		if (forward)
		{
			parts.month += 1;
			if (parts.month > 12)
			{
				parts.month = 1;
			}
		}
		else
		{
			parts.month -= 1;
			if (parts.month < 1)
			{
				parts.month = 12;
			}
		}
		clear_stepped_dates(self);
		(void)df_search_add_month(self, parts.month, parts.target);
	}
}

bool df_search_has_term_type(const df_search* self, df_search_term_type term_type)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].type == term_type)
		{
			return true;
		}
	}
	return false;
}

bool df_search_has_media_type(const df_search* self)
{
	return df_search_has_term_type(self, DF_SEARCH_TERM_MEDIA_TYPE);
}

bool df_search_is_duplicates(const df_search* self)
{
	return df_search_has_term_type(self, DF_SEARCH_TERM_DUPLICATE);
}

bool df_search_contains(const df_search* self, df_prop_id key, dd_string v)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].key == key && dd_string_eq(self->terms[i].text, v))
		{
			return true;
		}
	}
	return false;
}

df_search_presence_mask df_search_calc_required_presence(const df_search* self)
{
	df_search_presence_mask result = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].modifiers.logical_op == DF_SEARCH_BOOL_OR)
		{
			return 0;
		}
	}

	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* v = &self->terms[i];
		if (!v->modifiers.positive)
		{
			continue;
		}
		switch (v->type)
		{
		case DF_SEARCH_TERM_DUPLICATE: result |= DF_PRESENCE_DUPLICATES; break;
		case DF_SEARCH_TERM_REMOTE: result |= DF_PRESENCE_LOCATION; break;
		case DF_SEARCH_TERM_PANORAMA: result |= DF_PRESENCE_PANORAMA; break;
		case DF_SEARCH_TERM_MEDIA_TYPE: result |= df_file_group_search_presence_bit(v->fg_val); break;
		case DF_SEARCH_TERM_FEATURE:
			if (df_search_term_feature(v) == DF_ITEM_FEATURE_RAW)
			{
				result |= df_file_group_search_presence_bit(&df_file_group_photo);
			}
			break;
		case DF_SEARCH_TERM_DATE: result |= df_prop_key_of(v->key)->search_presence_bit; break;
		case DF_SEARCH_TERM_EMPTY:
		case DF_SEARCH_TERM_TEXT:
		case DF_SEARCH_TERM_EXTENSION:
		case DF_SEARCH_TERM_VALUE:
		case DF_SEARCH_TERM_HAS_TYPE:
		case DF_SEARCH_TERM_LOCATION:
		case DF_SEARCH_TERM_HAS_LOCATION:
		case DF_SEARCH_TERM_AREA:
		case DF_SEARCH_TERM_VOLUME:
		case DF_SEARCH_TERM_FILM:
		case DF_SEARCH_TERM_EPISODE:
		case DF_SEARCH_TERM_IN_PROGRESS:
		case DF_SEARCH_TERM_FACE_FOUND:
		case DF_SEARCH_TERM_FACE:
		case DF_SEARCH_TERM_FOLDER: break;
		}
	}
	return result;
}

df_location_level df_search_broadest_location_level(const df_search* self)
{
	df_location_level result = DF_LOCATION_LEVEL_ANY;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_LOCATION && t->level != DF_LOCATION_LEVEL_ANY && t->level > result)
		{
			result = t->level;
		}
	}
	return result;
}

bool df_search_has_type(const df_search* self)
{
	return df_search_first_type(self) != DF_PROP_NONE;
}

df_prop_id df_search_first_type(const df_search* self)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_VALUE || t->type == DF_SEARCH_TERM_HAS_TYPE)
		{
			return t->key;
		}
	}
	return DF_PROP_NONE;
}

static bool selectors_and_terms_eq(const df_search* a, const df_item_selector* selectors, const df_search_term* terms)
{
	for (size_t i = 0; i < a->selector_count; ++i)
	{
		if (!df_item_selector_eq(&a->selectors[i], &selectors[i]))
		{
			return false;
		}
	}
	for (size_t i = 0; i < a->term_count; ++i)
	{
		if (!df_search_term_eq(&a->terms[i], &terms[i]))
		{
			return false;
		}
	}
	return true;
}

bool df_search_eq(const df_search* a, const df_search* b)
{
	return a->selector_count == b->selector_count && a->term_count == b->term_count &&
	       df_related_info_eq(&a->related, &b->related) && dd_string_eq(a->raw, b->raw) &&
	       selectors_and_terms_eq(a, b->selectors, b->terms);
}

/* ---- Packed search ------------------------------------------------------------------------------------------- */

struct df_packed_search
{
	_Alignas(8) df_shared shared; /* kind DF_SHARED_PACKED_SEARCH */
	dd_string raw;                /* interned */
	uint32_t selector_count;
	uint32_t term_count;
	uint32_t unknown_scope_count;
	bool has_related;
	/* The terms, the related item when has_related, the selectors and the unknown scopes follow in that order. The
	   parts that hold 64-bit values come first: in a 32-bit build the others are aligned to 4 bytes alone. */
};

_Static_assert(sizeof(df_packed_search) % 8 == 0 && sizeof(df_search_term) % 8 == 0 &&
                   sizeof(df_related_info) % 8 == 0 && _Alignof(df_search_term) <= 8 &&
                   _Alignof(df_related_info) <= 8 && _Alignof(df_item_selector) <= 8 &&
                   sizeof(df_item_selector) % _Alignof(df_unknown_scope) == 0,
               "a packed search's parts must follow each other aligned");

static const df_search_term* packed_terms(const df_packed_search* packed)
{
	return (const df_search_term*)(const void*)(packed + 1);
}

/* Read only when has_related. */
static const df_related_info* packed_related(const df_packed_search* packed)
{
	return (const df_related_info*)(const void*)(packed_terms(packed) + packed->term_count);
}

static const df_item_selector* packed_selectors(const df_packed_search* packed)
{
	const df_related_info* related = packed_related(packed);
	return (const df_item_selector*)(const void*)(packed->has_related ? related + 1 : related);
}

static const df_unknown_scope* packed_unknown_scopes(const df_packed_search* packed)
{
	return (const df_unknown_scope*)(const void*)(packed_selectors(packed) + packed->selector_count);
}

const df_packed_search* df_packed_search_create(const dd_allocator* alloc, const df_search* search)
{
	const bool has_related = df_search_has_related(search);
	const size_t size = sizeof(df_packed_search) + search->selector_count * sizeof(df_item_selector) +
	                    search->term_count * sizeof(df_search_term) +
	                    search->unknown_scope_count * sizeof(df_unknown_scope) +
	                    (has_related ? sizeof(df_related_info) : 0);
	df_packed_search* packed = (df_packed_search*)(void*)df_shared_alloc_in(alloc, size, DF_SHARED_PACKED_SEARCH, NULL);
	if (packed == NULL)
	{
		return NULL;
	}
	packed->raw = search->raw;
	packed->selector_count = (uint32_t)search->selector_count;
	packed->term_count = (uint32_t)search->term_count;
	packed->unknown_scope_count = (uint32_t)search->unknown_scope_count;
	packed->has_related = has_related;
	uint8_t* out = (uint8_t*)(packed + 1);
	memcpy(out, search->terms, search->term_count * sizeof(df_search_term));
	out += search->term_count * sizeof(df_search_term);
	if (has_related)
	{
		memcpy(out, &search->related, sizeof search->related);
		out += sizeof search->related;
	}
	memcpy(out, search->selectors, search->selector_count * sizeof(df_item_selector));
	out += search->selector_count * sizeof(df_item_selector);
	memcpy(out, search->unknown_scopes, search->unknown_scope_count * sizeof(df_unknown_scope));
	return packed;
}

const df_packed_search* df_packed_search_retain(const df_packed_search* packed)
{
	return packed != NULL ? (const df_packed_search*)(const void*)df_shared_retain(&packed->shared) : NULL;
}

void df_packed_search_release(const df_packed_search* packed)
{
	if (packed != NULL)
	{
		df_shared_release(&packed->shared);
	}
}

void df_packed_search_read(const df_packed_search* packed, df_search* out)
{
	df_search_init(out);
	out->raw = packed->raw;
	out->selector_count = packed->selector_count;
	out->term_count = packed->term_count;
	out->unknown_scope_count = packed->unknown_scope_count;
	memcpy(out->selectors, packed_selectors(packed), out->selector_count * sizeof(df_item_selector));
	memcpy(out->terms, packed_terms(packed), out->term_count * sizeof(df_search_term));
	memcpy(out->unknown_scopes, packed_unknown_scopes(packed), out->unknown_scope_count * sizeof(df_unknown_scope));
	if (packed->has_related)
	{
		out->related = *packed_related(packed);
	}
}

bool df_packed_search_eq(const df_packed_search* packed, const df_search* search)
{
	const dd_string related = packed->has_related ? packed_related(packed)->path : df_string_empty();
	return search->selector_count == packed->selector_count && search->term_count == packed->term_count &&
	       dd_string_eq(search->related.path, related) && dd_string_eq(search->raw, packed->raw) &&
	       selectors_and_terms_eq(search, packed_selectors(packed), packed_terms(packed));
}

dd_string df_packed_search_single_folder(const df_packed_search* packed)
{
	return packed->selector_count == 1 ? packed_selectors(packed)[0].folder : df_string_empty();
}

/* ---- Builders ------------------------------------------------------------------------------------------------ */

dd_status df_search_add_selector(df_search* self, const df_item_selector* sel)
{
	if (self->selector_count >= DF_SEARCH_MAX_SELECTORS)
	{
		return DD_LIMIT;
	}
	self->selectors[self->selector_count++] = *sel;
	self->raw = df_string_empty();
	return DD_OK;
}

dd_status df_search_add_selector_text(df_search* self, dd_string sv)
{
	const df_item_selector sel = df_item_selector_parse(sv);
	return df_search_add_selector(self, &sel);
}

dd_status df_search_add_term(df_search* self, const df_search_term* term)
{
	if (self->term_count >= DF_SEARCH_MAX_TERMS)
	{
		return DD_LIMIT;
	}
	self->terms[self->term_count++] = *term;
	self->raw = df_string_empty();
	return DD_OK;
}

dd_status df_search_add_text(df_search* self, dd_string text)
{
	const df_search_term t = df_search_term_make_text(text, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_prop_text(df_search* self, df_prop_id key, dd_string v)
{
	const df_search_term t = df_search_term_make_prop_text(key, v, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_prop_int(df_search* self, df_prop_id key, int32_t v)
{
	const df_search_term t = df_search_term_make_prop_int(key, v, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_prop_u64(df_search* self, df_prop_id key, uint64_t v)
{
	const df_search_term t = df_search_term_make_prop_u64(key, v, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_prop_double(df_search* self, df_prop_id key, double v)
{
	const df_search_term t = df_search_term_make_prop_double(key, v, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_prop_xy(df_search* self, df_prop_id key, df_xy16 v)
{
	const df_search_term t = df_search_term_make_prop_xy(key, v, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_without_prop_text(df_search* self, df_prop_id key, dd_string v)
{
	const df_search_term t = df_search_term_make_prop_text(key, v, df_search_term_modifier_make(false));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_extension(df_search* self, dd_string v)
{
	const df_search_term t = df_search_term_make_text_type(DF_SEARCH_TERM_EXTENSION, v,
	                                                       df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_without_extension(df_search* self)
{
	const df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_EXTENSION, df_search_term_modifier_make(false));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_without_folder(df_search* self, const df_item_selector* folder)
{
	const df_search_term t = df_search_term_in_folder(folder, df_search_term_modifier_make(false));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_has_type(df_search* self, df_prop_id key)
{
	const df_search_term t = df_search_term_make_has_type(key, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_without_type(df_search* self, df_prop_id key)
{
	const df_search_term t = df_search_term_make_has_type(key, df_search_term_modifier_make(false));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_flag(df_search* self, df_search_term_type flag)
{
	const df_search_term t = df_search_term_make_flag(flag, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_without_flag(df_search* self, df_search_term_type flag)
{
	const df_search_term t = df_search_term_make_flag(flag, df_search_term_modifier_make(false));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_media_type(df_search* self, df_file_group_ref fg)
{
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (df_search_term_is_media_type(&self->terms[i]))
		{
			self->terms[i].fg_val = fg;
			self->terms[i].modifiers = df_search_term_modifier_make(true);
			self->raw = df_string_empty();
			return DD_OK;
		}
	}
	const df_search_term t = df_search_term_make_media_type(fg, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_age(df_search* self, int32_t age, df_date_parts_prop target)
{
	df_date_parts d;
	memset(&d, 0, sizeof d);
	d.target = target;
	d.age = age;
	const df_search_term t = df_search_term_make_date(d, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_year(df_search* self, int32_t year, df_date_parts_prop target)
{
	df_date_parts d;
	memset(&d, 0, sizeof d);
	d.target = target;
	d.year = year;
	const df_search_term t = df_search_term_make_date(d, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_month(df_search* self, int32_t month, df_date_parts_prop target)
{
	df_date_parts d;
	memset(&d, 0, sizeof d);
	d.target = target;
	d.month = month;
	const df_search_term t = df_search_term_make_date(d, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

static df_search_term make_day_term(int32_t day, int32_t month, int32_t year, df_date_parts_prop target)
{
	df_date_parts d;
	memset(&d, 0, sizeof d);
	d.target = target;
	d.year = year;
	d.month = month;
	d.day = day;
	return df_search_term_make_date(d, df_search_term_modifier_make(true));
}

dd_status df_search_add_day(df_search* self, int32_t day, int32_t month, int32_t year, df_date_parts_prop target)
{
	const df_search_term t = make_day_term(day, month, year, target);
	return df_search_add_term(self, &t);
}

dd_status df_search_add_occasion(df_search* self, df_occasion_type occasion, df_date_parts_prop target,
                                 dd_string spelled)
{
	df_date_parts d;
	memset(&d, 0, sizeof d);
	d.target = target == DF_DATE_PARTS_ANY ? DF_DATE_PARTS_ORIGINAL : target;
	d.occasion = occasion;
	df_search_term t = df_search_term_make_date(d, df_search_term_modifier_make(true));
	t.text = df_intern(spelled);
	return df_search_add_term(self, &t);
}

dd_status df_search_add_date_range(df_search* self, txt_day from, txt_day to, df_date_parts_prop target)
{
	df_search_term_modifier not_before = df_search_term_modifier_make(true);
	not_before.greater_than = true;
	not_before.equals = true;

	df_date_parts d_from;
	memset(&d_from, 0, sizeof d_from);
	d_from.year = from.year;
	d_from.month = from.month;
	d_from.day = from.day;
	d_from.target = target;

	df_search_term_modifier not_after = df_search_term_modifier_make(true);
	not_after.less_than = true;
	not_after.equals = true;

	df_date_parts d_to;
	memset(&d_to, 0, sizeof d_to);
	d_to.year = to.year;
	d_to.month = to.month;
	d_to.day = to.day;
	d_to.target = target;

	const df_search_term t1 = df_search_term_make_date(d_from, not_before);
	const dd_status st = df_search_add_term(self, &t1);
	if (st != DD_OK)
	{
		return st;
	}
	const df_search_term t2 = df_search_term_make_date(d_to, not_after);
	return df_search_add_term(self, &t2);
}

dd_status df_search_add_location_coord(df_search* self, df_gps coord, double km)
{
	const df_search_term t = df_search_term_make_coord(DF_SEARCH_TERM_LOCATION, coord, km,
	                                                   df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

dd_status df_search_add_location_name(df_search* self, dd_string name, df_location_level level)
{
	df_search_term t = df_search_term_make_text_type(DF_SEARCH_TERM_LOCATION, name, df_search_term_modifier_make(true));
	t.level = level;
	return df_search_add_term(self, &t);
}

dd_status df_search_add_area(df_search* self, const df_map_location_area* area)
{
	const df_search_term t = df_search_term_make_area(area, df_search_term_modifier_make(true));
	return df_search_add_term(self, &t);
}

void df_search_set_related(df_search* self, const df_related_info* r)
{
	self->related = *r;
	self->raw = df_string_empty();
}

void df_search_clear_selectors(df_search* self)
{
	self->selector_count = 0;
	self->raw = df_string_empty();
}

void df_search_clear_terms(df_search* self)
{
	self->term_count = 0;
	self->raw = df_string_empty();
}

void df_search_remove_last_term(df_search* self)
{
	if (self->term_count > 0)
	{
		--self->term_count;
	}
	self->raw = df_string_empty();
}

void df_search_remove_prop(df_search* self, df_prop_id key)
{
	size_t write = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].key != key)
		{
			self->terms[write++] = self->terms[i];
		}
	}
	self->term_count = write;
	self->raw = df_string_empty();
}

void df_search_clear_term_type(df_search* self, df_search_term_type term_type)
{
	size_t write = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (self->terms[i].type != term_type)
		{
			self->terms[write++] = self->terms[i];
		}
	}
	self->term_count = write;
	self->raw = df_string_empty();
}

void df_search_clear_media_type(df_search* self)
{
	df_search_clear_term_type(self, DF_SEARCH_TERM_MEDIA_TYPE);
}

void df_search_clear_date_properties(df_search* self)
{
	size_t write = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		if (!df_search_term_is_date(&self->terms[i]))
		{
			self->terms[write++] = self->terms[i];
		}
	}
	self->term_count = write;
	self->raw = df_string_empty();
}

void df_search_resolve_area(df_search* self, const df_map_location_area* area)
{
	const dd_string area_name = df_text_of(dd_view_of((const uint8_t*)area->name, sizeof area->name));
	for (size_t i = 0; i < self->term_count; ++i)
	{
		df_search_term* t = &self->terms[i];
		if (t->type == DF_SEARCH_TERM_AREA && t->location_cell_span == 0 && txt_icmp(t->text, area_name) == 0)
		{
			t->location_cell = area->cell;
			t->location_cell_span = area->cell_span;
		}
	}
}

void df_search_remove_location_terms_below(df_search* self, df_location_level level)
{
	size_t write = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* t = &self->terms[i];
		if (!(t->type == DF_SEARCH_TERM_LOCATION && t->level != DF_LOCATION_LEVEL_ANY && t->level < level))
		{
			self->terms[write++] = *t;
		}
	}
	if (write != self->term_count)
	{
		self->term_count = write;
		self->raw = df_string_empty();
	}
}

void df_search_set_raw_text(df_search* self, dd_string raw)
{
	self->raw = df_intern(raw);
}

/* ---- Formatting whole search --------------------------------------------------------------------------------- */

static void term_join_term(txt_str_out* b, const df_search_term* term)
{
	if (b->len > 0)
	{
		txt_str_out_byte(b, ' ');
	}
	if (term->modifiers.logical_op == DF_SEARCH_BOOL_OR)
	{
		txt_str_out_add(b, df_tt(DF_T_QUERY_OR));
		txt_str_out_byte(b, ' ');
	}
	for (int32_t i = 0; i < term->modifiers.begin_group; ++i)
	{
		txt_str_out_byte(b, '(');
	}
	char tbuf[DF_MESSAGE_CAP];
	txt_str_out_add(b, df_format_term(term, dd_slice_of(tbuf, sizeof tbuf)));
	for (int32_t i = 0; i < term->modifiers.end_group; ++i)
	{
		txt_str_out_byte(b, ')');
	}
}

static void term_join_str(txt_str_out* b, dd_string term)
{
	if (b->len > 0)
	{
		txt_str_out_byte(b, ' ');
	}
	char tbuf[DF_PATH_CAP];
	txt_str_out_add(b, term_quote(term, dd_slice_of(tbuf, sizeof tbuf)));
}

static void term_join_scope(txt_str_out* b, dd_string scope, dd_string term)
{
	if (b->len > 0)
	{
		txt_str_out_byte(b, ' ');
	}
	txt_str_out_add(b, scope);
	txt_str_out_add(b, df_cs(": "));
	char tbuf[DF_PATH_CAP];
	txt_str_out_add(b, term_quote(term, dd_slice_of(tbuf, sizeof tbuf)));
}

dd_string df_search_format_terms(const df_search* self, dd_slice_u8 out)
{
	const bool no_filter = self->term_count == 0 && !df_search_has_related(self);
	if (self->selector_count == 1 && !df_search_has_media_type(self) && no_filter)
	{
		return df_item_selector_str(&self->selectors[0], out);
	}

	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	char sbuf[DF_PATH_CAP];

	for (size_t i = 0; i < self->selector_count; ++i)
	{
		term_join_str(&b, df_item_selector_str(&self->selectors[i], dd_slice_of(sbuf, sizeof sbuf)));
	}

	if (df_search_has_related(self))
	{
		term_join_scope(&b, df_tt(DF_T_QUERY_RELATED), self->related.path);
	}

	for (size_t i = 0; i < self->term_count; ++i)
	{
		term_join_term(&b, &self->terms[i]);
	}

	return df_text_copy(out, txt_str_out_text(&b));
}

dd_string df_search_text(const df_search* self, dd_slice_u8 out)
{
	if (self->raw.len > 0)
	{
		return df_text_copy(out, self->raw);
	}
	return df_search_format_terms(self, out);
}

/* ---- Occasions ----------------------------------------------------------------------------------------------- */

static const df_occasion_name g_occasion_names[] = {
	{DF_OCCASION_CHRISTMAS, DD_STR("en"), DD_STR("Christmas")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("en"), DD_STR("Christmas Eve")},
	{DF_OCCASION_NEW_YEAR, DD_STR("en"), DD_STR("New Year")},
	{DF_OCCASION_EASTER, DD_STR("en"), DD_STR("Easter")},
	{DF_OCCASION_ORTHODOX_EASTER, DD_STR("en"), DD_STR("Orthodox Easter")},
	{DF_OCCASION_CHRISTMAS, DD_STR("cs"), DD_STR("V\xc3\xa1noce")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("cs"),
     DD_STR("\xc5\xa0t\xc4\x9b"
            "dr\xc3\xbd den")},
	{DF_OCCASION_NEW_YEAR, DD_STR("cs"), DD_STR("Nov\xc3\xbd rok")},
	{DF_OCCASION_EASTER, DD_STR("cs"), DD_STR("Velikonoce")},
	{DF_OCCASION_CHRISTMAS, DD_STR("de"), DD_STR("Weihnachten")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("de"), DD_STR("Heiligabend")},
	{DF_OCCASION_NEW_YEAR, DD_STR("de"), DD_STR("Neujahr")},
	{DF_OCCASION_EASTER, DD_STR("de"), DD_STR("Ostern")},
	{DF_OCCASION_CHRISTMAS, DD_STR("es"), DD_STR("Navidad")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("es"), DD_STR("Nochebuena")},
	{DF_OCCASION_NEW_YEAR, DD_STR("es"), DD_STR("A\xc3\xb1o Nuevo")},
	{DF_OCCASION_EASTER, DD_STR("es"), DD_STR("Pascua")},
	{DF_OCCASION_CHRISTMAS, DD_STR("fr"), DD_STR("No\xc3\xabl")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("fr"), DD_STR("Veille de No\xc3\xabl")},
	{DF_OCCASION_NEW_YEAR, DD_STR("fr"), DD_STR("Nouvel An")},
	{DF_OCCASION_EASTER, DD_STR("fr"), DD_STR("P\xc3\xa2ques")},
	{DF_OCCASION_CHRISTMAS, DD_STR("it"), DD_STR("Natale")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("it"), DD_STR("Vigilia di Natale")},
	{DF_OCCASION_NEW_YEAR, DD_STR("it"), DD_STR("Capodanno")},
	{DF_OCCASION_EASTER, DD_STR("it"), DD_STR("Pasqua")},
	{DF_OCCASION_CHRISTMAS, DD_STR("ja"), DD_STR("\xe3\x82\xaf\xe3\x83\xaa\xe3\x82\xb9\xe3\x83\x9e\xe3\x82\xb9")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("ja"),
     DD_STR("\xe3\x82\xaf\xe3\x83\xaa\xe3\x82\xb9\xe3\x83\x9e\xe3\x82\xb9\xe3\x82\xa4\xe3\x83\x96")},
	{DF_OCCASION_NEW_YEAR, DD_STR("ja"), DD_STR("\xe3\x81\x8a\xe6\xad\xa3\xe6\x9c\x88")},
	{DF_OCCASION_EASTER, DD_STR("ja"), DD_STR("\xe3\x82\xa4\xe3\x83\xbc\xe3\x82\xb9\xe3\x82\xbf\xe3\x83\xbc")},
	{DF_OCCASION_CHRISTMAS, DD_STR("ko"), DD_STR("\xed\x81\xac\xeb\xa6\xac\xec\x8a\xa4\xeb\xa7\x88\xec\x8a\xa4")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("ko"),
     DD_STR("\xed\x81\xac\xeb\xa6\xac\xec\x8a\xa4\xeb\xa7\x88\xec\x8a\xa4 \xec\x9d\xb4\xeb\xb8\x8c")},
	{DF_OCCASION_NEW_YEAR, DD_STR("ko"), DD_STR("\xec\x83\x88\xed\x95\xb4")},
	{DF_OCCASION_EASTER, DD_STR("ko"), DD_STR("\xeb\xb6\x80\xed\x99\x9c\xec\xa0\x88")},
	{DF_OCCASION_CHRISTMAS, DD_STR("pl"),
     DD_STR("Bo\xc5\xbc"
            "e Narodzenie")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("pl"), DD_STR("Wigilia")},
	{DF_OCCASION_NEW_YEAR, DD_STR("pl"), DD_STR("Nowy Rok")},
	{DF_OCCASION_EASTER, DD_STR("pl"), DD_STR("Wielkanoc")},
	{DF_OCCASION_CHRISTMAS, DD_STR("pt"), DD_STR("Natal")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("pt"), DD_STR("V\xc3\xa9spera de Natal")},
	{DF_OCCASION_NEW_YEAR, DD_STR("pt"), DD_STR("Ano Novo")},
	{DF_OCCASION_EASTER, DD_STR("pt"), DD_STR("P\xc3\xa1scoa")},
	{DF_OCCASION_CHRISTMAS, DD_STR("ru"),
     DD_STR("\xd0\xa0\xd0\xbe\xd0\xb6\xd0\xb4\xd0\xb5\xd1\x81\xd1\x82\xd0\xb2\xd0\xbe")},
	{DF_OCCASION_NEW_YEAR, DD_STR("ru"), DD_STR("\xd0\x9d\xd0\xbe\xd0\xb2\xd1\x8b\xd0\xb9 \xd0\xb3\xd0\xbe\xd0\xb4")},
	{DF_OCCASION_ORTHODOX_EASTER, DD_STR("ru"), DD_STR("\xd0\x9f\xd0\xb0\xd1\x81\xd1\x85\xd0\xb0")},
	{DF_OCCASION_CHRISTMAS, DD_STR("tr"), DD_STR("Noel")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("tr"), DD_STR("Noel Arifesi")},
	{DF_OCCASION_NEW_YEAR, DD_STR("tr"), DD_STR("Y\xc4\xb1lba\xc5\x9f\xc4\xb1")},
	{DF_OCCASION_EASTER, DD_STR("tr"), DD_STR("Paskalya")},
	{DF_OCCASION_CHRISTMAS, DD_STR("uk"), DD_STR("\xd0\xa0\xd1\x96\xd0\xb7\xd0\xb4\xd0\xb2\xd0\xbe")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("uk"),
     DD_STR("\xd0\xa1\xd0\xb2\xd1\x8f\xd1\x82\xd0\xb2\xd0\xb5\xd1\x87\xd1\x96\xd1\x80")},
	{DF_OCCASION_NEW_YEAR, DD_STR("uk"), DD_STR("\xd0\x9d\xd0\xbe\xd0\xb2\xd0\xb8\xd0\xb9 \xd1\x80\xd1\x96\xd0\xba")},
	{DF_OCCASION_ORTHODOX_EASTER, DD_STR("uk"),
     DD_STR("\xd0\x92\xd0\xb5\xd0\xbb\xd0\xb8\xd0\xba\xd0\xb4\xd0\xb5\xd0\xbd\xd1\x8c")},
	{DF_OCCASION_CHRISTMAS, DD_STR("zh"), DD_STR("\xe5\x9c\xa3\xe8\xaf\x9e\xe8\x8a\x82")},
	{DF_OCCASION_CHRISTMAS_EVE, DD_STR("zh"), DD_STR("\xe5\xb9\xb3\xe5\xae\x89\xe5\xa4\x9c")},
	{DF_OCCASION_NEW_YEAR, DD_STR("zh"), DD_STR("\xe5\x85\x83\xe6\x97\xa6")},
	{DF_OCCASION_EASTER, DD_STR("zh"), DD_STR("\xe5\xa4\x8d\xe6\xb4\xbb\xe8\x8a\x82")},
};

static bool is_occasion_named(const df_occasion_name* occasion, dd_string typed)
{
	return typed.len > 0 && txt_wildcard_icmp(typed, occasion->name);
}

/* A name as typed, in the form the table is compared in: NFC, trimmed. */
static dd_string typed_occasion_name(dd_string typed, dd_arena* scratch)
{
	const dd_string normalized = df_nfc_for_match(typed, scratch);
	return txt_str_trim(normalized.len > 0 ? normalized : typed);
}

df_occasion_type df_find_occasion(dd_string name)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string typed = typed_occasion_name(name, &scratch);
	df_occasion_type found = DF_OCCASION_NONE;
	const size_t n = sizeof g_occasion_names / sizeof g_occasion_names[0];
	for (size_t i = 0; i < n && found == DF_OCCASION_NONE; ++i)
	{
		if (is_occasion_named(&g_occasion_names[i], typed))
		{
			found = g_occasion_names[i].occasion;
		}
	}
	dd_arena_free(&scratch);
	return found;
}

dd_string df_occasion_display_name(df_occasion_type occasion, dd_string language)
{
	dd_string english = df_string_empty();
	const size_t n = sizeof g_occasion_names / sizeof g_occasion_names[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (g_occasion_names[i].occasion != occasion)
		{
			continue;
		}
		if (dd_string_eq(g_occasion_names[i].language, language))
		{
			return g_occasion_names[i].name;
		}
		if (english.len == 0 && dd_string_eq(g_occasion_names[i].language, df_cs("en")))
		{
			english = g_occasion_names[i].name;
		}
	}
	return english;
}

static dd_status add_occasions_from_lang(dd_string typed, dd_string lang, df_array* out_names)
{
	const size_t n = sizeof g_occasion_names / sizeof g_occasion_names[0];
	for (size_t i = 0; i < n; ++i)
	{
		const df_occasion_name* o = &g_occasion_names[i];
		if (!dd_string_eq(o->language, lang) || (typed.len > 0 && !txt_str_starts(o->name, typed)))
		{
			continue;
		}
		bool dup = false;
		for (size_t j = 0; j < out_names->count; ++j)
		{
			const df_occasion_name* existing = (const df_occasion_name*)df_array_at(out_names, j);
			if (existing->occasion == o->occasion)
			{
				dup = true;
				break;
			}
		}
		if (!dup)
		{
			df_occasion_name* slot = (df_occasion_name*)df_array_push(out_names);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = *o;
		}
	}
	return DD_OK;
}

dd_status df_occasions_named_from(dd_string prefix, dd_string language, df_array* out_names)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string typed = typed_occasion_name(prefix, &scratch);
	df_array_clear(out_names);
	dd_status st = DD_OK;
	if (!dd_string_eq(language, df_cs("en")))
	{
		st = add_occasions_from_lang(typed, language, out_names);
	}
	if (st == DD_OK)
	{
		st = add_occasions_from_lang(typed, df_cs("en"), out_names);
	}
	dd_arena_free(&scratch);
	return st;
}

dd_string df_format_occasion_term(dd_string scope, dd_string name, dd_slice_u8 out)
{
	char qbuf[DF_LINE_CAP];
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	txt_str_out_add(&b, scope);
	txt_str_out_byte(&b, ':');
	txt_str_out_add(&b, term_quote(name, dd_slice_of(qbuf, sizeof qbuf)));
	return df_text_copy(out, txt_str_out_text(&b));
}

bool df_occasion_search_for_word_lang(dd_string word, dd_string language, df_search* out)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string typed = typed_occasion_name(word, &scratch);
	bool found = false;
	const size_t n = sizeof g_occasion_names / sizeof g_occasion_names[0];
	for (size_t i = 0; i < n && !found; ++i)
	{
		const df_occasion_name* o = &g_occasion_names[i];
		if ((dd_string_eq(o->language, df_cs("en")) || dd_string_eq(o->language, language)) &&
		    is_occasion_named(o, typed))
		{
			char lbuf[DF_LINE_CAP];
			size_t llen = 0;
			(void)txt_lower_string(typed, dd_slice_of(lbuf, sizeof lbuf), &llen);
			df_search_init(out);
			(void)df_search_add_occasion(out, o->occasion, DF_DATE_PARTS_ORIGINAL,
			                             dd_string_make((const uint8_t*)lbuf, llen));
			found = true;
		}
	}
	dd_arena_free(&scratch);
	return found;
}

bool df_occasion_search_for_word(dd_string word, df_search* out)
{
	return df_occasion_search_for_word_lang(word, df_text_language(), out);
}

txt_day df_easter_sunday(int32_t year, bool orthodox)
{
	txt_day res;
	memset(&res, 0, sizeof res);
	res.year = year;

	if (orthodox)
	{
		const int32_t a = year % 4;
		const int32_t b = year % 7;
		const int32_t c = year % 19;
		const int32_t d = (19 * c + 15) % 30;
		const int32_t e = (2 * a + 4 * b - d + 34) % 7;
		int32_t month = (d + e + 114) / 31;
		int32_t day = (d + e + 114) % 31 + 1 + (year / 100 - year / 400 - 2);
		const int32_t month_days = month == 3 ? 31 : 30;
		if (day > month_days)
		{
			day -= month_days;
			month += 1;
		}
		res.month = month;
		res.day = day;
		return res;
	}

	const int32_t a = year % 19;
	const int32_t b = year / 100;
	const int32_t c = year % 100;
	const int32_t d = b / 4;
	const int32_t e = b % 4;
	const int32_t f = (b + 8) / 25;
	const int32_t g = (b - f + 1) / 3;
	const int32_t h = (19 * a + b - d - g + 15) % 30;
	const int32_t i = c / 4;
	const int32_t k = c % 4;
	const int32_t l = (32 + 2 * e + 2 * i - h - k) % 7;
	const int32_t m = (a + 11 * h + 22 * l) / 451;
	res.month = (h + l - 7 * m + 114) / 31;
	res.day = (h + l - 7 * m + 114) % 31 + 1;
	return res;
}

static int32_t spring_day(txt_day d)
{
	return (d.month - 3) * 31 - (d.month > 4 ? 1 : 0) + d.day;
}

bool df_is_occasion_day(df_occasion_type occasion, txt_day day)
{
	switch (occasion)
	{
	case DF_OCCASION_CHRISTMAS: return day.month == 12 && day.day >= 24 && day.day <= 26;
	case DF_OCCASION_CHRISTMAS_EVE: return day.month == 12 && day.day == 24;
	case DF_OCCASION_NEW_YEAR: return (day.month == 12 && day.day == 31) || (day.month == 1 && day.day == 1);
	case DF_OCCASION_EASTER:
	case DF_OCCASION_ORTHODOX_EASTER:
	{
		if (day.month < 3 || day.month > 5)
		{
			return false;
		}
		const txt_day sunday = df_easter_sunday(day.year, occasion == DF_OCCASION_ORTHODOX_EASTER);
		const int32_t from_sunday = spring_day(day) - spring_day(sunday);
		return from_sunday >= -2 && from_sunday <= 1;
	}
	case DF_OCCASION_NONE: break;
	}
	return false;
}

/* ---- On this day exclusions ---------------------------------------------------------------------------------- */

static df_shared_slot g_on_this_day_exclusions;

const df_on_this_day_exclusions* df_current_on_this_day_exclusions(void)
{
	return (const df_on_this_day_exclusions*)df_shared_slot_load(&g_on_this_day_exclusions);
}

void df_set_on_this_day_exclusions(dd_view_string folders, dd_view_string people)
{
	const size_t total_strings = folders.len + people.len;
	const size_t total_bytes = sizeof(df_on_this_day_exclusions) + total_strings * sizeof(dd_string);
	df_shared* raw = df_shared_alloc_in(df_alloc_process(), total_bytes, DF_SHARED_ON_THIS_DAY_EXCLUSIONS, NULL);
	if (raw == NULL)
	{
		return;
	}
	df_on_this_day_exclusions* ex = (df_on_this_day_exclusions*)raw;
	dd_string* arr = (dd_string*)(ex + 1);
	for (size_t i = 0; i < folders.len; ++i)
	{
		arr[i] = df_intern(folders.p[i]);
	}
	for (size_t i = 0; i < people.len; ++i)
	{
		arr[folders.len + i] = df_intern(people.p[i]);
	}
	ex->folders = (dd_view_string){arr, folders.len};
	ex->people = (dd_view_string){arr + folders.len, people.len};
	df_shared_slot_store(&g_on_this_day_exclusions, &ex->shared);
	df_shared_release(&ex->shared);
}

dd_status df_on_this_day_search(int32_t month, int32_t day, const df_on_this_day_exclusions* exclusions, df_search* out)
{
	const df_search_term day_term = make_day_term(day, month, 0, DF_DATE_PARTS_ORIGINAL);

	char text_buf[DF_MESSAGE_CAP];
	txt_str_out b = txt_str_out_make(dd_slice_of(text_buf, sizeof text_buf));
	char term_buf[DF_LINE_CAP];
	txt_str_out_add(&b, df_format_term(&day_term, dd_slice_of(term_buf, sizeof term_buf)));

	if (exclusions != NULL)
	{
		for (size_t i = 0; i < exclusions->folders.len; ++i)
		{
			const dd_string folder = exclusions->folders.p[i];
			if (!is_path_str(folder))
			{
				continue;
			}
			const df_item_selector sel = df_item_selector_make(folder, true, df_string_empty());
			const df_search_term ft = df_search_term_in_folder(&sel, df_search_term_modifier_make(false));
			txt_str_out_byte(&b, ' ');
			txt_str_out_add(&b, df_format_term(&ft, dd_slice_of(term_buf, sizeof term_buf)));
		}

		for (size_t i = 0; i < exclusions->people.len; ++i)
		{
			const df_search_term pt = df_search_term_make_prop_text(DF_PROP_PERSON, exclusions->people.p[i],
			                                                        df_search_term_modifier_make(false));
			txt_str_out_byte(&b, ' ');
			txt_str_out_add(&b, df_format_term(&pt, dd_slice_of(term_buf, sizeof term_buf)));
		}
	}

	return df_search_parse_without_probing(txt_str_out_text(&b), out);
}

dd_status df_search_for_face(dd_string file, int32_t position, df_search* out)
{
	char fbuf[DF_LINE_CAP];
	const dd_string formatted = df_faces_format_face_term(file, position, dd_slice_of(fbuf, sizeof fbuf));
	df_search_init(out);
	const df_search_term t = df_search_term_make_text_type(DF_SEARCH_TERM_FACE, formatted,
	                                                       df_search_term_modifier_make(true));
	return df_search_add_term(out, &t);
}

/* ---- Query parsing ------------------------------------------------------------------------------------------- */

static bool file_named_by(dd_string text, dd_string* out_folder, dd_string* out_name)
{
	const size_t last_slash = str_find_last_slash(text);
	if (last_slash == SIZE_MAX || last_slash + 1 >= text.len)
	{
		return false;
	}
	const dd_string parent = str_sub(text, 0, last_slash);
	const bool has_drive_parent = parent.len == 2 && parent.p[1] == ':';
	if (!is_path_str(parent) && !has_drive_parent)
	{
		return false;
	}
	*out_folder = sys_path_folder(text);
	*out_name = sys_path_file_name(text);
	return out_folder->len > 0 && out_name->len > 0;
}

static dd_status make_file_search(dd_string folder, dd_string name, df_search* out)
{
	df_search_init(out);
	const df_item_selector sel = df_item_selector_make(folder, false, df_string_empty());
	dd_status st = df_search_add_selector(out, &sel);
	if (st != DD_OK)
	{
		return st;
	}
	return df_search_add_text(out, name);
}

dd_status df_search_parse_path(dd_string text, df_search* out)
{
	df_search_init(out);
	const dd_string trimmed = txt_str_trim(text);
	if (unc_root_of(trimmed) == UNC_ROOT_SERVER)
	{
		const df_item_selector sel = df_item_selector_make(trimmed, false, df_string_empty());
		return df_search_add_selector(out, &sel);
	}

	if (is_drive_str(trimmed))
	{
		const df_item_selector sel = df_item_selector_make(trimmed, false, df_string_empty());
		return df_search_add_selector(out, &sel);
	}

	sys_path_state state;
	if (sys_path_state_get(trimmed, &state, NULL) == DD_OK && state.presence == SYS_PRESENCE_FOUND)
	{
		if (df_path_is_folder(trimmed))
		{
			const df_item_selector sel = df_item_selector_make(trimmed, false, df_string_empty());
			return df_search_add_selector(out, &sel);
		}
		dd_string folder = df_string_empty();
		dd_string name = df_string_empty();
		if (file_named_by(trimmed, &folder, &name))
		{
			return make_file_search(folder, name, out);
		}
	}

	return DD_OK;
}

static dd_string auto_quote_search_input(dd_string text, dd_slice_u8 out)
{
	const dd_string trimmed = txt_str_trim(text);
	if (!is_path_str(trimmed))
	{
		return df_text_copy(out, text);
	}
	const dd_string quoted = df_quote_path_term(trimmed, out);
	if (quoted.len == trimmed.len)
	{
		return df_text_copy(out, text);
	}
	return quoted;
}

dd_status df_search_parse_from_input(const df_search* base, dd_string text, df_search* out)
{
	char raw_buf[DF_MESSAGE_CAP];
	const dd_string raw = auto_quote_search_input(text, dd_slice_of(raw_buf, sizeof raw_buf));
	const bool has_selector = df_search_has_selector(base);

	if (is_path_str(text))
	{
		const dd_status st = df_search_parse_path(text, out);
		if (st != DD_OK)
		{
			return st;
		}
		if (!df_search_is_empty(out))
		{
			df_search_set_raw_text(out, raw);
			return DD_OK;
		}
	}

	if (has_selector && txt_str_starts(text, df_cs("*.")))
	{
		*out = *base;
		const df_item_selector s = out->selectors[0];
		const df_item_selector sel = df_item_selector_make(s.folder, s.recursive, text);
		df_search_clear_selectors(out);
		const dd_status st = df_search_add_selector(out, &sel);
		if (st != DD_OK)
		{
			return st;
		}
		df_search_set_raw_text(out, raw);
		return DD_OK;
	}

	const dd_status st = df_search_parse(text, out);
	if (st != DD_OK)
	{
		return st;
	}
	const bool has_query_parts = df_search_has_selector(out) && (out->selector_count > 1 || out->term_count > 0);
	df_search_set_raw_text(out, has_query_parts ? text : raw);
	return DD_OK;
}

static bool is_date_sep(uint8_t c)
{
	return c == '-' || c == '/' || c == '\\' || c == '.';
}

static df_date_parts parse_month_and_day(dd_string s)
{
	df_date_parts result;
	memset(&result, 0, sizeof result);
	dd_string parts[4];
	size_t count = 0;
	if (txt_str_split(s, true, is_date_sep, (dd_slice_string){parts, 4}, &count) != DD_OK || count != 2)
	{
		return result;
	}
	const int32_t month = txt_month_of(NULL, parts[0]);
	if (month != 0 && txt_str_is_num(parts[1]))
	{
		const int32_t d = txt_to_int(parts[1]);
		if (d >= 1 && d <= 31)
		{
			result.month = month;
			result.day = d;
		}
	}
	return result;
}

static int32_t parse_month_number(dd_string s)
{
	if (s.len == 0 || s.len > 2)
	{
		return 0;
	}
	for (size_t i = 0; i < s.len; ++i)
	{
		if (!is_ascii_digit(s.p[i]))
		{
			return 0;
		}
	}
	const int32_t n = txt_to_int(s);
	return (n >= 1 && n <= 12) ? n : 0;
}

static df_date_parts parse_year_and_month(dd_string s)
{
	df_date_parts result;
	memset(&result, 0, sizeof result);
	dd_string parts[4];
	size_t count = 0;
	if (txt_str_split(s, true, is_date_sep, (dd_slice_string){parts, 4}, &count) != DD_OK || count != 2)
	{
		return result;
	}
	int32_t month = txt_month_of(NULL, parts[1]);
	const bool dashed = s.len == parts[0].len + 1 + parts[1].len && s.p[parts[0].len] == '-';
	if (month == 0 && dashed)
	{
		month = parse_month_number(parts[1]);
	}
	if (month != 0 && txt_str_is_num(parts[0]))
	{
		const int32_t y = txt_to_int(parts[0]);
		if (y > 1900 && y < 2999)
		{
			result.month = month;
			result.year = y;
		}
	}
	return result;
}

typedef struct place_query
{
	dd_string name;
	double km;
} place_query;

static place_query split_place_query(dd_string text)
{
	place_query result;
	result.name = txt_str_trim(text);
	result.km = 0.0;
	if (result.name.len == 0)
	{
		return result;
	}

	const dd_string tail = result.name;
	size_t unit_start = tail.len;
	while (unit_start > 0 && is_ascii_alpha(tail.p[unit_start - 1]))
	{
		--unit_start;
	}
	if (unit_start == tail.len)
	{
		return result;
	}

	const dd_string unit = str_from(tail, unit_start);
	double scale = 0.0;
	if (txt_icmp(unit, df_cs("km")) == 0) scale = 1.0;
	else if (txt_icmp(unit, df_cs("m")) == 0) scale = 0.001;
	else if (txt_icmp(unit, df_cs("mi")) == 0 || txt_icmp(unit, df_cs("mile")) == 0 ||
	         txt_icmp(unit, df_cs("miles")) == 0)
		scale = 1.609344;
	else return result;

	size_t number_end = unit_start;
	while (number_end > 0 && txt_str_is_white_space(tail.p[number_end - 1]))
	{
		--number_end;
	}
	size_t number_start = number_end;
	while (number_start > 0 && (is_ascii_digit(tail.p[number_start - 1]) || tail.p[number_start - 1] == '.'))
	{
		--number_start;
	}
	if (number_start == number_end || number_start == 0)
	{
		return result;
	}
	const uint8_t sep = tail.p[number_start - 1];
	if (sep != ',' && !txt_str_is_white_space(sep))
	{
		return result;
	}

	const double value = txt_to_double(str_sub(tail, number_start, number_end - number_start));
	if (value <= 0.0)
	{
		return result;
	}

	result.km = value * scale;
	size_t name_len = number_start;
	while (name_len > 0 && txt_str_is_white_space(tail.p[name_len - 1]))
	{
		--name_len;
	}
	if (name_len > 0 && tail.p[name_len - 1] == ',')
	{
		--name_len;
	}
	while (name_len > 0 && txt_str_is_white_space(tail.p[name_len - 1]))
	{
		--name_len;
	}
	result.name = str_sub(tail, 0, name_len);
	return result;
}

static bool is_coord_number(dd_string v)
{
	int32_t digits = 0;
	bool decimal = false;
	for (size_t i = 0; i < v.len; ++i)
	{
		const uint8_t c = v.p[i];
		if (is_ascii_digit(c))
		{
			++digits;
		}
		else if (c == '.' && !decimal)
		{
			decimal = true;
		}
		else if ((c == '+' || c == '-') && i == 0)
		{
			continue;
		}
		else
		{
			return false;
		}
	}
	return digits > 0;
}

static bool split_coordinate(dd_string text, df_gps* out_coord)
{
	const size_t comma = str_find_byte(text, ',', 0);
	if (comma == SIZE_MAX)
	{
		return false;
	}
	const dd_string lat_text = txt_str_trim(str_sub(text, 0, comma));
	const dd_string lon_text = txt_str_trim(str_from(text, comma + 1));
	if (lat_text.len == 0 || lon_text.len == 0 || !is_coord_number(lat_text) || !is_coord_number(lon_text))
	{
		return false;
	}
	const double lat = txt_to_double(lat_text);
	const double lon = txt_to_double(lon_text);
	if (fabs(lat) > 90.0 || fabs(lon) > 180.0)
	{
		return false;
	}
	const df_gps c = df_gps_make(lat, lon);
	if (!df_gps_is_valid(c))
	{
		return false;
	}
	*out_coord = c;
	return true;
}

static bool scan_int_token(dd_string* s, int32_t* out)
{
	while (s->len > 0 && txt_str_is_white_space(s->p[0]))
	{
		*s = str_from(*s, 1);
	}
	if (s->len > 0 && s->p[0] == '+')
	{
		*s = str_from(*s, 1);
	}
	if (s->len == 0)
	{
		return false;
	}
	size_t i = 0;
	if (s->p[0] == '-')
	{
		i = 1;
	}
	if (i >= s->len || !is_ascii_digit(s->p[i]))
	{
		return false;
	}
	while (i < s->len && is_ascii_digit(s->p[i]))
	{
		++i;
	}
	*out = txt_to_int(str_sub(*s, 0, i));
	*s = str_from(*s, i);
	return true;
}

static bool scan_double_token(dd_string* s, double* out)
{
	while (s->len > 0 && txt_str_is_white_space(s->p[0]))
	{
		*s = str_from(*s, 1);
	}
	if (s->len > 0 && s->p[0] == '+')
	{
		*s = str_from(*s, 1);
	}
	if (s->len == 0)
	{
		return false;
	}
	size_t i = 0;
	if (s->p[0] == '-')
	{
		i = 1;
	}
	size_t digits = 0;
	bool dot = false;
	while (i < s->len)
	{
		const uint8_t c = s->p[i];
		if (is_ascii_digit(c))
		{
			++digits;
			++i;
		}
		else if (c == '.' && !dot)
		{
			dot = true;
			++i;
		}
		else
		{
			break;
		}
	}
	if (digits == 0)
	{
		return false;
	}
	if (!txt_number_parse_double(str_sub(*s, 0, i), out))
	{
		*out = txt_to_double(str_sub(*s, 0, i));
	}
	*s = str_from(*s, i);
	return true;
}

static bool parse_mm_ss(dd_string s, int32_t* a, int32_t* b)
{
	if (!scan_int_token(&s, a) || s.len == 0 || s.p[0] != ':')
	{
		return false;
	}
	s = str_from(s, 1);
	return scan_int_token(&s, b);
}

static bool parse_f_number(dd_string s, double* out)
{
	if (!txt_str_starts(s, df_cs("f/")))
	{
		return false;
	}
	s = str_from(s, 2);
	return scan_double_token(&s, out);
}

typedef struct at_word_map
{
	dd_string word;
	df_search_term_type type;
} at_word_map;

static df_search_term_type find_at_stop_word(dd_string term)
{
	const at_word_map table[] = {
		{df_tt(DF_T_QUERY_DUPLICATES), DF_SEARCH_TERM_DUPLICATE},
		{df_tt(DF_T_QUERY_DUPLICATES_ALT1), DF_SEARCH_TERM_DUPLICATE},
		{df_tt(DF_T_QUERY_DUPLICATES_ALT2), DF_SEARCH_TERM_DUPLICATE},
		{DD_STR("dups"), DF_SEARCH_TERM_DUPLICATE},
		{DD_STR("duplicate"), DF_SEARCH_TERM_DUPLICATE},
		{DD_STR("duplicates"), DF_SEARCH_TERM_DUPLICATE},
		{DD_STR("remote"), DF_SEARCH_TERM_REMOTE},
		{DD_STR("panorama"), DF_SEARCH_TERM_PANORAMA},
		{DD_STR("pano"), DF_SEARCH_TERM_PANORAMA},
		{DD_STR("movie"), DF_SEARCH_TERM_FILM},
		{DD_STR("movies"), DF_SEARCH_TERM_FILM},
		{DD_STR("film"), DF_SEARCH_TERM_FILM},
		{DD_STR("films"), DF_SEARCH_TERM_FILM},
		{DD_STR("episode"), DF_SEARCH_TERM_EPISODE},
		{DD_STR("episodes"), DF_SEARCH_TERM_EPISODE},
		{DD_STR("tv"), DF_SEARCH_TERM_EPISODE},
		{DD_STR("inprogress"), DF_SEARCH_TERM_IN_PROGRESS},
		{DD_STR("watching"), DF_SEARCH_TERM_IN_PROGRESS},
		{DD_STR("face"), DF_SEARCH_TERM_FACE_FOUND},
		{DD_STR("faces"), DF_SEARCH_TERM_FACE_FOUND},
	};
	const size_t n = sizeof table / sizeof table[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (table[i].word.len > 0 && txt_icmp(term, table[i].word) == 0)
		{
			return table[i].type;
		}
	}
	return DF_SEARCH_TERM_EMPTY;
}

typedef struct audio_sample_map
{
	dd_string name;
	df_audio_sample_t val;
} audio_sample_map;

static bool find_audio_sample_type(dd_string term, df_audio_sample_t* out)
{
	static const audio_sample_map table[] = {
		{DD_STR("none"), DF_AUDIO_SAMPLE_NONE},
		{DD_STR("8bit"), DF_AUDIO_SAMPLE_UNSIGNED_8BIT},
		{DD_STR("16bit"), DF_AUDIO_SAMPLE_SIGNED_16BIT},
		{DD_STR("24bit"), DF_AUDIO_SAMPLE_SIGNED_24BIT},
		{DD_STR("32bit"), DF_AUDIO_SAMPLE_SIGNED_32BIT},
		{DD_STR("64bit"), DF_AUDIO_SAMPLE_SIGNED_64BIT},
		{DD_STR("float"), DF_AUDIO_SAMPLE_SIGNED_FLOAT},
		{DD_STR("double"), DF_AUDIO_SAMPLE_SIGNED_DOUBLE},
		{DD_STR("8bit planar"), DF_AUDIO_SAMPLE_UNSIGNED_PLANAR_8BIT},
		{DD_STR("16bit planar"), DF_AUDIO_SAMPLE_SIGNED_PLANAR_16BIT},
		{DD_STR("32bit planar"), DF_AUDIO_SAMPLE_SIGNED_PLANAR_32BIT},
		{DD_STR("64bit planar"), DF_AUDIO_SAMPLE_SIGNED_PLANAR_64BIT},
		{DD_STR("float planar"), DF_AUDIO_SAMPLE_PLANAR_FLOAT},
		{DD_STR("double planar"), DF_AUDIO_SAMPLE_PLANAR_DOUBLE},
	};
	const size_t n = sizeof table / sizeof table[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (txt_icmp(term, table[i].name) == 0)
		{
			*out = table[i].val;
			return true;
		}
	}
	return false;
}

typedef struct audio_channels_map
{
	dd_string name;
	int32_t channels;
} audio_channels_map;

static bool find_audio_channels(dd_string term, int32_t* out)
{
	static const audio_channels_map table[] = {
		{DD_STR("mono"), 1},         {DD_STR("stereo"), 2},       {DD_STR("3.0 surround"), 3}, {DD_STR("quad"), 4},
		{DD_STR("5.0 surround"), 5}, {DD_STR("5.1 surround"), 6}, {DD_STR("7.1 surround"), 8},
	};
	const size_t n = sizeof table / sizeof table[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (txt_icmp(term, table[i].name) == 0)
		{
			*out = table[i].channels;
			return true;
		}
	}
	return false;
}

dd_status df_search_parse_part(df_search* self, const df_search_part* part)
{
	const df_prop_key* const type = df_prop_from_prefix(part->scope);

	if (part->scope.len == 0 && !part->modifier.positive && !part->confirmed_person && is_path_str(part->term))
	{
		const df_item_selector sel = df_item_selector_parse(part->term);
		const df_search_term t = df_search_term_in_folder(&sel, part->modifier);
		return df_search_add_term(self, &t);
	}

	if (part->confirmed_person)
	{
		df_search_term person = df_search_term_make_prop_text(DF_PROP_PERSON, part->term, part->modifier);
		person.by_word_start = !part->literal;
		person.confirmed_person = true;
		return df_search_add_term(self, &person);
	}

	if (txt_icmp(part->scope, df_cs("face")) == 0 || txt_icmp(part->scope, df_cs("@face")) == 0)
	{
		df_face_term face;
		if (df_faces_parse_face_term(part->term, &face))
		{
			char fbuf[DF_LINE_CAP];
			const dd_string formatted = df_faces_format_face_term(dd_string_cstr(face.file), face.position,
			                                                      dd_slice_of(fbuf, sizeof fbuf));
			const df_search_term t = df_search_term_make_text_type(DF_SEARCH_TERM_FACE, formatted, part->modifier);
			return df_search_add_term(self, &t);
		}
	}

	if (dd_string_eq(part->scope, df_cs("@")) && !part->literal)
	{
		const df_file_group_ref fg = df_parse_file_group(part->term);
		if (fg != NULL)
		{
			const df_search_term t = df_search_term_make_media_type(fg, part->modifier);
			return df_search_add_term(self, &t);
		}
	}

	if (type->id == DF_PROP_NONE)
	{
		const bool is_with = txt_icmp(part->scope, df_cs("with")) == 0 ||
		                     txt_icmp(part->scope, df_tt(DF_T_QUERY_WITH)) == 0;
		const bool is_without = txt_icmp(part->scope, df_cs("without")) == 0 ||
		                        txt_icmp(part->scope, df_tt(DF_T_QUERY_WITHOUT)) == 0;

		if (is_with || is_without)
		{
			df_search_term_modifier mods = part->modifier;
			mods.positive = part->modifier.positive == is_with;

			if (txt_icmp(part->term, df_cs("location")) == 0)
			{
				const df_search_term t = df_search_term_make_flag(DF_SEARCH_TERM_HAS_LOCATION, mods);
				return df_search_add_term(self, &t);
			}

			const df_prop_key* const scope_type = df_prop_from_prefix(part->term);
			if (scope_type->id != DF_PROP_NONE)
			{
				const df_search_term t = df_search_term_make_has_type(scope_type->id, mods);
				return df_search_add_term(self, &t);
			}
		}

		if (txt_icmp(part->scope, df_cs("related")) == 0 || txt_icmp(part->scope, df_tt(DF_T_QUERY_RELATED)) == 0)
		{
			self->related.path = df_intern(part->term);
			return DD_OK;
		}

		const bool names_duplicates = txt_icmp(part->scope, df_cs(DF_WORD_DUPLICATES)) == 0 ||
		                              txt_icmp(part->scope, df_cs("duplicate")) == 0 ||
		                              txt_icmp(part->scope, df_cs("dups")) == 0 ||
		                              txt_icmp(part->scope, df_tt(DF_T_QUERY_DUPLICATES)) == 0 ||
		                              txt_icmp(part->scope, df_tt(DF_T_QUERY_DUPLICATES_ALT1)) == 0 ||
		                              txt_icmp(part->scope, df_tt(DF_T_QUERY_DUPLICATES_ALT2)) == 0;

		if (names_duplicates && part->term.len > 0)
		{
			const df_search_term t = df_search_term_make_text_type(DF_SEARCH_TERM_DUPLICATE, part->term,
			                                                       part->modifier);
			return df_search_add_term(self, &t);
		}
	}

	txt_date date = {0};
	const int32_t n = txt_to_int(part->term);
	const double d = txt_to_double(part->term);
	const bool is_num = txt_str_is_num(part->term);
	const bool is_date = txt_date_parse(&date, part->term, df_words()) && date.intervals != 0;
	double d1 = 0.0;
	double d2 = 0.0;
	int32_t n1 = 0;
	int32_t n2 = 0;
	int32_t n3 = 0;
	df_search_term result = df_search_term_make_flag(DF_SEARCH_TERM_EMPTY, part->modifier);

	const df_location_scope* const location = df_find_location_scope(part->scope);

	if (dd_string_eq(part->scope, df_cs("@")))
	{
		if (part->term.len > 5 && txt_icmp(str_sub(part->term, 0, 5), df_cs("face:")) == 0)
		{
			df_face_term face;
			if (df_faces_parse_face_term(str_from(part->term, 5), &face))
			{
				char fbuf[DF_LINE_CAP];
				const dd_string formatted = df_faces_format_face_term(dd_string_cstr(face.file), face.position,
				                                                      dd_slice_of(fbuf, sizeof fbuf));
				const df_search_term t = df_search_term_make_text_type(DF_SEARCH_TERM_FACE, formatted, part->modifier);
				return df_search_add_term(self, &t);
			}
		}

		const df_search_term_type flag = find_at_stop_word(part->term);
		if (flag != DF_SEARCH_TERM_EMPTY)
		{
			result = df_search_term_make_flag(flag, part->modifier);
		}
		else
		{
			const df_feature_word* const fw = df_find_feature_word(part->term);
			if (fw != NULL)
			{
				result = df_search_term_make_feature(fw->feature, part->modifier);
			}
			else if (part->term.len > 0)
			{
				char at_buf[DF_LINE_CAP];
				txt_str_out ab = txt_str_out_make(dd_slice_of(at_buf, sizeof at_buf));
				txt_str_out_byte(&ab, '@');
				txt_str_out_add(&ab, part->term);
				result = df_search_term_make_text(txt_str_out_text(&ab), part->modifier);
			}
		}
	}
	else if (location != NULL && location->takes_centre)
	{
		if (txt_icmp(part->term, df_cs(DF_WORD_REMOTE)) == 0)
		{
			result = df_search_term_make_flag(DF_SEARCH_TERM_REMOTE, part->modifier);
		}
		else
		{
			const place_query pq = split_place_query(part->term);
			df_gps coord;
			if (split_coordinate(pq.name, &coord))
			{
				result = df_search_term_make_coord(DF_SEARCH_TERM_LOCATION, coord, pq.km, part->modifier);
			}
			else
			{
				const df_split_location_result loc = df_split_location(part->term);
				if (loc.success)
				{
					result = df_search_term_make_coord(DF_SEARCH_TERM_LOCATION, df_gps_make(loc.x, loc.y), loc.z,
					                                   part->modifier);
				}
				else
				{
					result = df_search_term_make_text_type(DF_SEARCH_TERM_LOCATION, pq.name, part->modifier);
					result.float_val = pq.km;
				}
			}
		}
	}
	else if (location != NULL)
	{
		const bool is_place = location->level == DF_LOCATION_LEVEL_PLACE;
		const place_query pq = is_place ? split_place_query(part->term) : (place_query){part->term, 0.0};
		result = df_search_term_make_text_type(DF_SEARCH_TERM_LOCATION, pq.name, part->modifier);
		result.float_val = pq.km;
		result.level = location->level;
	}
	else if (txt_icmp(part->scope, df_cs("area")) == 0)
	{
		result = df_search_term_make_text_type(DF_SEARCH_TERM_AREA, part->term, part->modifier);
	}
	else if (txt_icmp(part->scope, df_cs("ext")) == 0 || txt_icmp(part->scope, df_cs("extension")) == 0 ||
	         txt_icmp(part->scope, df_cs("type")) == 0)
	{
		result = df_search_term_make_text_type(DF_SEARCH_TERM_EXTENSION, part->term, part->modifier);
	}
	else if (txt_icmp(part->scope, df_cs("volume")) == 0 || txt_icmp(part->scope, df_cs("vol")) == 0)
	{
		result = df_search_term_make_text_type(DF_SEARCH_TERM_VOLUME, part->term, part->modifier);
	}
	else if (txt_icmp(part->scope, df_cs("age")) == 0 || txt_icmp(part->scope, df_tt(DF_T_QUERY_AGE)) == 0)
	{
		df_date_parts dd;
		memset(&dd, 0, sizeof dd);
		dd.age = n;
		result = df_search_term_make_date(dd, part->modifier);
	}
	else if (type->id == DF_PROP_NONE)
	{
		if (part->scope.len > 0 && part->term.len > 0 && txt_icmp(part->scope, df_cs("with")) != 0 &&
		    txt_icmp(part->scope, df_tt(DF_T_QUERY_WITH)) != 0 && txt_icmp(part->scope, df_cs("without")) != 0 &&
		    txt_icmp(part->scope, df_tt(DF_T_QUERY_WITHOUT)) != 0 && txt_icmp(part->scope, df_cs("face")) != 0 &&
		    txt_icmp(part->scope, df_cs("@face")) != 0)
		{
			if (self->unknown_scope_count >= DF_SEARCH_MAX_UNKNOWN_SCOPES)
			{
				return DD_LIMIT;
			}
			self->unknown_scopes[self->unknown_scope_count].scope = df_intern(part->scope);
			self->unknown_scopes[self->unknown_scope_count].term = df_intern(part->term);
			++self->unknown_scope_count;
		}

		const df_date_parts md_parts = parse_month_and_day(part->term);
		const df_date_parts ym_parts = parse_year_and_month(part->term);

		if (parse_mm_ss(part->term, &n1, &n2))
		{
			result = df_search_term_make_prop_int(DF_PROP_DURATION, n1 * 60 + n2, part->modifier);
		}
		else if (!df_date_parts_is_empty(&md_parts))
		{
			result = df_search_term_make_date(md_parts, part->modifier);
		}
		else if (!df_date_parts_is_empty(&ym_parts))
		{
			result = df_search_term_make_date(ym_parts, part->modifier);
		}
		else if (is_date)
		{
			const txt_day dy = txt_date_to_day(date);
			df_date_parts dd;
			memset(&dd, 0, sizeof dd);
			dd.year = dy.year;
			dd.month = dy.month;
			dd.day = dy.day;
			result = df_search_term_make_date(dd, part->modifier);
		}
		else if (is_num && n >= 1 && n <= 5)
		{
			result = df_search_term_make_prop_int(DF_PROP_RATING, n, part->modifier);
		}
		else if (is_num && n > 1800 && n < 2100)
		{
			df_date_parts dd;
			memset(&dd, 0, sizeof dd);
			dd.year = n;
			result = df_search_term_make_date(dd, part->modifier);
		}
		else if (txt_month_of(NULL, part->term) != 0)
		{
			df_date_parts dd;
			memset(&dd, 0, sizeof dd);
			dd.month = txt_month_of(NULL, part->term);
			result = df_search_term_make_date(dd, part->modifier);
		}
		else if (parse_f_number(part->term, &d1) && d1 > 0.0)
		{
			df_search_term_modifier text_mods = part->modifier;
			text_mods.begin_group += 1;
			text_mods.end_group = 0;
			const df_search_term tt_term = df_search_term_make_text(part->term, text_mods);
			const dd_status st = df_search_add_term(self, &tt_term);
			if (st != DD_OK)
			{
				return st;
			}

			df_search_term_modifier ap_mods = part->modifier;
			ap_mods.begin_group = 0;
			ap_mods.logical_op = part->modifier.positive ? DF_SEARCH_BOOL_OR : DF_SEARCH_BOOL_AND;
			ap_mods.end_group += 1;
			result = df_search_term_make_prop_double(DF_PROP_F_NUMBER, d1, ap_mods);
		}
		else
		{
			const df_search_term tt_term = df_search_term_make_text(part->term, part->modifier);
			return df_search_add_term(self, &tt_term);
		}
	}
	else if (type->id == DF_PROP_TAG)
	{
		result = df_search_term_make_prop_text(type->id, part->term, part->modifier);
	}
	else if (type->id == DF_PROP_CREATED_UTC || type->id == DF_PROP_CREATED_EXIF || type->id == DF_PROP_MODIFIED)
	{
		df_date_parts_prop target = DF_DATE_PARTS_ANY;
		if (type->id == DF_PROP_MODIFIED) target = DF_DATE_PARTS_MODIFIED;
		if (type->id == DF_PROP_CREATED_UTC) target = DF_DATE_PARTS_CREATED;
		if (type->id == DF_PROP_CREATED_EXIF) target = DF_DATE_PARTS_ORIGINAL;

		const df_occasion_type occasion = df_find_occasion(part->term);
		if (occasion != DF_OCCASION_NONE)
		{
			df_date_parts dd;
			memset(&dd, 0, sizeof dd);
			dd.occasion = occasion;
			dd.target = target;
			result = df_search_term_make_date(dd, part->modifier);
			result.text = df_intern(part->term);
		}
		else if (is_num)
		{
			df_date_parts dd;
			memset(&dd, 0, sizeof dd);
			dd.target = target;
			if (n >= 1800 && n <= 2100) dd.year = n;
			else dd.age = n;
			result = df_search_term_make_date(dd, part->modifier);
		}
		else
		{
			const df_date_parts md_parts = parse_month_and_day(part->term);
			const df_date_parts ym_parts = parse_year_and_month(part->term);
			if (!df_date_parts_is_empty(&md_parts))
			{
				df_date_parts dd = md_parts;
				dd.target = target;
				result = df_search_term_make_date(dd, part->modifier);
			}
			else if (!df_date_parts_is_empty(&ym_parts))
			{
				df_date_parts dd = ym_parts;
				dd.target = target;
				result = df_search_term_make_date(dd, part->modifier);
			}
			else if (txt_month_of(NULL, part->term) != 0)
			{
				df_date_parts dd;
				memset(&dd, 0, sizeof dd);
				dd.month = txt_month_of(NULL, part->term);
				dd.target = target;
				result = df_search_term_make_date(dd, part->modifier);
			}
			else if (is_date)
			{
				const txt_day dy = txt_date_to_day(date);
				df_date_parts dd;
				memset(&dd, 0, sizeof dd);
				dd.year = dy.year;
				dd.month = dy.month;
				dd.day = dy.day;
				dd.target = target;
				result = df_search_term_make_date(dd, part->modifier);
			}
		}
	}
	else if (type->id == DF_PROP_F_NUMBER)
	{
		dd_string s = part->term;
		if (txt_str_starts(s, df_cs("f/")))
		{
			s = str_from(s, 2);
			if (scan_double_token(&s, &d1))
			{
				result = df_search_term_make_prop_double(DF_PROP_F_NUMBER, d1, part->modifier);
			}
			else
			{
				result = df_search_term_make_prop_double(DF_PROP_F_NUMBER, d, part->modifier);
			}
		}
		else
		{
			result = df_search_term_make_prop_double(DF_PROP_F_NUMBER, d, part->modifier);
		}
	}
	else if (type->id == DF_PROP_ISO_SPEED)
	{
		dd_string s = part->term;
		if (txt_str_starts(s, df_cs("ISO")))
		{
			s = str_from(s, 3);
			if (scan_int_token(&s, &n1))
			{
				result = df_search_term_make_prop_int(DF_PROP_ISO_SPEED, n1, part->modifier);
			}
			else
			{
				result = df_search_term_make_prop_int(DF_PROP_ISO_SPEED, n, part->modifier);
			}
		}
		else
		{
			result = df_search_term_make_prop_int(DF_PROP_ISO_SPEED, n, part->modifier);
		}
	}
	else if (type->id == DF_PROP_EXPOSURE_TIME)
	{
		dd_string s = part->term;
		if (scan_double_token(&s, &d1) && s.len > 0 && s.p[0] == '/')
		{
			s = str_from(s, 1);
			if (scan_double_token(&s, &d2) && d2 != 0.0)
			{
				result = df_search_term_make_prop_double(DF_PROP_EXPOSURE_TIME, d1 / d2, part->modifier);
			}
			else
			{
				result = df_search_term_make_prop_double(DF_PROP_EXPOSURE_TIME, d, part->modifier);
			}
		}
		else
		{
			dd_string s2 = part->term;
			if (scan_double_token(&s2, &d1))
			{
				result = df_search_term_make_prop_double(DF_PROP_EXPOSURE_TIME, d1, part->modifier);
			}
			else
			{
				result = df_search_term_make_prop_double(DF_PROP_EXPOSURE_TIME, d, part->modifier);
			}
		}
	}
	else if (type->id == DF_PROP_AUDIO_SAMPLE_RATE)
	{
		int32_t rate = n;
		if (txt_str_ends(part->term, df_cs("khz")))
		{
			rate = (int32_t)(d * 1000.0);
		}
		result = df_search_term_make_prop_int(DF_PROP_AUDIO_SAMPLE_RATE, rate, part->modifier);
	}
	else if (type->id == DF_PROP_AUDIO_SAMPLE_TYPE)
	{
		df_audio_sample_t sample_type = DF_AUDIO_SAMPLE_NONE;
		if (find_audio_sample_type(part->term, &sample_type))
		{
			result = df_search_term_make_prop_int(DF_PROP_AUDIO_SAMPLE_TYPE, (int32_t)sample_type, part->modifier);
		}
		else
		{
			result = df_search_term_make_prop_int(DF_PROP_AUDIO_SAMPLE_TYPE, n, part->modifier);
		}
	}
	else if (type->id == DF_PROP_AUDIO_CHANNELS)
	{
		int32_t ch = 0;
		if (find_audio_channels(part->term, &ch))
		{
			result = df_search_term_make_prop_int(DF_PROP_AUDIO_CHANNELS, ch, part->modifier);
		}
		else
		{
			result = df_search_term_make_prop_int(DF_PROP_AUDIO_CHANNELS, n, part->modifier);
		}
	}
	else if (type->id == DF_PROP_DURATION)
	{
		int32_t duration = 0;
		dd_string s3 = part->term;
		dd_string s2 = part->term;
		if (scan_int_token(&s3, &n1) && s3.len > 0 && s3.p[0] == ':' &&
		    (s3 = str_from(s3, 1), scan_int_token(&s3, &n2)) && s3.len > 0 && s3.p[0] == ':' &&
		    (s3 = str_from(s3, 1), scan_int_token(&s3, &n3)))
		{
			duration = n1 * 3600 + n2 * 60 + n3;
		}
		else if (scan_int_token(&s2, &n1) && s2.len > 0 && s2.p[0] == ':' &&
		         (s2 = str_from(s2, 1), scan_int_token(&s2, &n2)))
		{
			duration = n1 * 60 + n2;
		}
		else if (txt_str_ends(part->term, df_cs("m")))
		{
			duration = n * 60;
		}
		else if (txt_str_ends(part->term, df_cs("h")))
		{
			duration = n * 3600;
		}
		else if (txt_str_ends(part->term, df_cs("d")))
		{
			duration = n * 86400;
		}
		else
		{
			duration = n;
		}
		result = df_search_term_make_prop_int(DF_PROP_DURATION, duration, part->modifier);
	}
	else if (type->id == DF_PROP_FILE_SIZE)
	{
		const double kb = 1024.0;
		const double mb = kb * 1024.0;
		const double gb = mb * 1024.0;
		const double tb = gb * 1024.0;
		double mult = 1.0;
		if (txt_str_ends(part->term, df_cs("tb"))) mult = tb;
		else if (txt_str_ends(part->term, df_cs("gb"))) mult = gb;
		else if (txt_str_ends(part->term, df_cs("mb"))) mult = mb;
		else if (txt_str_ends(part->term, df_cs("kb"))) mult = kb;

		const double bytes = d * mult;
		uint64_t size = 0;
		if (isfinite(bytes) && bytes > 0.0)
		{
			const double limit = (double)UINT64_MAX;
			size = bytes >= limit ? UINT64_MAX : (uint64_t)round(bytes);
		}
		result = df_search_term_make_prop_u64(type->id, size, part->modifier);
	}
	else
	{
		switch (type->data_type)
		{
		case DF_PROP_TYPE_INT32: result = df_search_term_make_prop_int(type->id, n, part->modifier); break;
		case DF_PROP_TYPE_DATE:
			result = df_search_term_make_prop_int(type->id, (int32_t)txt_date_to_days(date), part->modifier);
			break;
		case DF_PROP_TYPE_FLOAT32: result = df_search_term_make_prop_double(type->id, d, part->modifier); break;
		case DF_PROP_TYPE_SIZE: result = df_search_term_make_prop_u64(type->id, (uint64_t)n, part->modifier); break;
		case DF_PROP_TYPE_STRING: result = df_search_term_make_prop_text(type->id, part->term, part->modifier); break;
		case DF_PROP_TYPE_INT_PAIR:
		{
			size_t sep = SIZE_MAX;
			for (size_t i = 0; i < part->term.len; ++i)
			{
				const uint8_t c = part->term.p[i];
				if (c == '/' || c == 'x' || c == 'X')
				{
					sep = i;
					break;
				}
			}
			const int16_t x = (int16_t)txt_to_int(sep == SIZE_MAX ? part->term : str_sub(part->term, 0, sep));
			const int16_t y = sep == SIZE_MAX ? 0 : (int16_t)txt_to_int(str_from(part->term, sep + 1));
			result = df_search_term_make_prop_xy(type->id, (df_xy16){x, y}, part->modifier);
			break;
		}
		case DF_PROP_TYPE_UINT32: result = df_search_term_make_prop_int(type->id, n, part->modifier); break;
		}
	}

	if (!df_search_term_is_empty(&result))
	{
		if (result.type == DF_SEARCH_TERM_VALUE && result.key == DF_PROP_PERSON && !part->literal)
		{
			result.by_word_start = true;
		}
		return df_search_add_term(self, &result);
	}

	return DD_OK;
}

static dd_status parse_parts(dd_string text, bool probe, df_search* out)
{
	df_search_init(out);
	const dd_string trimmed = txt_str_trim(text);
	if (!is_path_str(trimmed))
	{
		df_search_set_raw_text(out, text);
	}

	uint8_t scratch_buf[4096];
	dd_arena scratch = {0};
	dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 4096);

	df_array parts_arr;
	df_array_init(&parts_arr, sizeof(df_search_part));
	dd_status st = df_search_tokenize(trimmed, &parts_arr, &scratch);
	if (st != DD_OK)
	{
		df_array_free(&parts_arr);
		dd_arena_free(&scratch);
		return st;
	}

	size_t part_count = parts_arr.count;
	df_search_part* parts = (df_search_part*)parts_arr.p;
	df_coalesce_parts(parts, part_count, &part_count);

	for (size_t i = 0; i < part_count; ++i)
	{
		const df_search_part* part = &parts[i];
		const bool is_sel = part->scope.len == 0 && part->modifier.positive &&
		                    (probe ? df_item_selector_can_iterate(part->term) : is_path_str(part->term));
		if (is_sel)
		{
			st = df_search_add_selector_text(out, part->term);
		}
		else
		{
			st = df_search_parse_part(out, part);
		}
		if (st != DD_OK)
		{
			df_array_free(&parts_arr);
			dd_arena_free(&scratch);
			return st;
		}
	}

	if (!df_search_has_selector(out))
	{
		dd_string path = df_string_empty();
		if (is_path_str(trimmed))
		{
			path = trimmed;
		}
		else if (part_count == 1 && parts[0].scope.len == 0 && parts[0].modifier.positive && is_path_str(parts[0].term))
		{
			path = parts[0].term;
		}

		if (path.len > 0)
		{
			df_search_init(out);
			st = df_search_add_selector_text(out, path);
		}
	}

	df_array_free(&parts_arr);
	dd_arena_free(&scratch);
	return st;
}

dd_status df_search_parse(dd_string text, df_search* out)
{
	df_search_init(out);
	const dd_string trimmed = txt_str_trim(text);
	df_search_set_raw_text(out, text);

	if (unc_root_of(trimmed) == UNC_ROOT_NOTHING)
	{
		return DD_OK;
	}

	if (is_path_str(trimmed))
	{
		const dd_status st = df_search_parse_path(trimmed, out);
		if (st != DD_OK)
		{
			return st;
		}
	}

	if (df_search_is_empty(out))
	{
		if (df_is_probably_selector(trimmed))
		{
			return df_search_add_selector_text(out, trimmed);
		}
		return parse_parts(text, true, out);
	}

	return DD_OK;
}

dd_status df_search_parse_without_probing(dd_string text, df_search* out)
{
	if (unc_root_of(txt_str_trim(text)) == UNC_ROOT_NOTHING)
	{
		df_search_init(out);
		df_search_set_raw_text(out, text);
		return DD_OK;
	}
	return parse_parts(text, false, out);
}

bool df_search_can_be_read_from(const df_search* self, dd_string text)
{
	const dd_string trimmed = txt_str_trim(text);
	if (df_search_is_empty(self) || unc_root_of(trimmed) == UNC_ROOT_NOTHING)
	{
		return false;
	}

	if (is_path_str(trimmed))
	{
		df_search place;
		df_search_init(&place);
		if (df_search_add_selector_text(&place, trimmed) == DD_OK && df_search_eq(self, &place))
		{
			return true;
		}

		dd_string folder = df_string_empty();
		dd_string name = df_string_empty();
		if (file_named_by(trimmed, &folder, &name))
		{
			if (make_file_search(folder, name, &place) == DD_OK && df_search_eq(self, &place))
			{
				return true;
			}
		}
	}

	df_search parsed;
	if (parse_parts(text, false, &parsed) != DD_OK)
	{
		return false;
	}
	return df_search_eq(self, &parsed);
}

/* ---- Term combination ---------------------------------------------------------------------------------------- */

typedef union combine_value
{
	bool matched;
	df_doc_set docs;
} combine_value;

typedef struct combine_level
{
	bool logical_and;
	bool has_value;
	combine_value state;
} combine_level;

static void combine_contribute(const df_combine_ops* ops, combine_level* target, void* value, bool logical_and)
{
	if (!target->has_value)
	{
		if (ops->move_value != NULL)
		{
			ops->move_value(ops->ctx, &target->state, value);
		}
		else
		{
			memcpy(&target->state, value, ops->value_size);
		}
		target->has_value = true;
	}
	else
	{
		if (logical_and)
		{
			ops->and_into(ops->ctx, &target->state, value);
		}
		else
		{
			ops->or_into(ops->ctx, &target->state, value);
		}
		if (ops->free_value != NULL)
		{
			ops->free_value(ops->ctx, value);
		}
	}
}

static void combine_fold(const df_combine_ops* ops, combine_level* levels, int32_t* current)
{
	if (*current > 0)
	{
		combine_level* child = &levels[*current];
		combine_value val;
		if (child->has_value)
		{
			if (ops->move_value != NULL)
			{
				ops->move_value(ops->ctx, &val, &child->state);
			}
			else
			{
				memcpy(&val, &child->state, ops->value_size);
			}
		}
		else
		{
			ops->identity(ops->ctx, &val);
		}
		combine_contribute(ops, &levels[*current - 1], &val, child->logical_and);
		*current -= 1;
	}
}

dd_status df_combine_search_terms(const df_search_term* terms, size_t term_count, const df_combine_ops* ops,
                                  void* out_result)
{
	if (ops->value_size != sizeof(bool) && ops->value_size != sizeof(df_doc_set))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (term_count == 1)
	{
		ops->leaf(ops->ctx, &terms[0], out_result);
		return DD_OK;
	}

	combine_level levels[DF_SEARCH_MAX_GROUP_LEVELS];
	memset(levels, 0, sizeof levels);
	levels[0].logical_and = true;
	if (ops->init_empty != NULL)
	{
		for (int32_t i = 0; i < DF_SEARCH_MAX_GROUP_LEVELS; ++i)
		{
			ops->init_empty(ops->ctx, &levels[i].state);
		}
	}

	int32_t current = 0;
	for (size_t ti = 0; ti < term_count; ++ti)
	{
		const df_search_term* term = &terms[ti];
		combine_value value;
		ops->leaf(ops->ctx, term, &value);
		int32_t opened = 0;

		for (int32_t i = 0; i < term->modifiers.begin_group; ++i)
		{
			if (current < DF_SEARCH_MAX_GROUP_LEVELS - 1)
			{
				current += 1;
				levels[current].logical_and = term->modifiers.logical_op != DF_SEARCH_BOOL_OR;
				levels[current].has_value = false;
				if (ops->init_empty != NULL)
				{
					ops->init_empty(ops->ctx, &levels[current].state);
				}
				else
				{
					memset(&levels[current].state, 0, ops->value_size);
				}
				opened += 1;
			}
		}

		combine_contribute(ops, &levels[current], &value,
		                   opened > 0 || term->modifiers.logical_op != DF_SEARCH_BOOL_OR);

		for (int32_t i = 0; i < term->modifiers.end_group; ++i)
		{
			combine_fold(ops, levels, &current);
		}
	}

	while (current > 0)
	{
		combine_fold(ops, levels, &current);
	}

	if (levels[0].has_value)
	{
		if (ops->move_value != NULL)
		{
			ops->move_value(ops->ctx, out_result, &levels[0].state);
		}
		else
		{
			memcpy(out_result, &levels[0].state, ops->value_size);
		}
	}
	else
	{
		ops->identity(ops->ctx, out_result);
	}

	if (ops->free_value != NULL)
	{
		for (int32_t i = 0; i < DF_SEARCH_MAX_GROUP_LEVELS; ++i)
		{
			ops->free_value(ops->ctx, &levels[i].state);
		}
	}

	return DD_OK;
}

/* ---- Comparison helpers -------------------------------------------------------------------------------------- */

typedef struct compare_result
{
	bool match;
	int32_t com;
	dd_string val_matched; /* interned */
} compare_result;

static bool modifier_match(compare_result cmp, const df_search_term_modifier* modifiers)
{
	if (modifiers->equals && cmp.com == 0 && cmp.match) return true;
	if (modifiers->greater_than && cmp.com < 0 && cmp.match) return true;
	if (modifiers->less_than && cmp.com > 0 && cmp.match) return true;
	if (!modifiers->greater_than && !modifiers->less_than && cmp.match) return cmp.com == 0;
	return false;
}

static compare_result compare_int_term(const df_search_term* term, int32_t rr)
{
	const int32_t ll = term->int_val;
	const int32_t res = ll < rr ? -1 : (ll > rr ? 1 : 0);
	return (compare_result){true, res, df_string_empty()};
}

static compare_result compare_file_size(const df_search_term* term, uint64_t r)
{
	const uint64_t ll = txt_number_size_total(txt_number_round_size(term->int64_val));
	const uint64_t rr = txt_number_size_total(txt_number_round_size(r));
	const int32_t res = ll < rr ? -1 : (ll > rr ? 1 : 0);
	return (compare_result){true, res, df_string_empty()};
}

static compare_result compare_date_term(const df_search_term* term, int64_t r)
{
	if (r == 0)
	{
		return (compare_result){false, 0, df_string_empty()};
	}
	const int32_t ll = term->int_val;
	const int32_t rr = (int32_t)date_to_days_i64(r);
	const int32_t res = ll < rr ? -1 : (ll > rr ? 1 : 0);
	return (compare_result){true, res, df_string_empty()};
}

static compare_result compare_str_term(const df_search_term* term, dd_string r)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string q = nfc_query(term);
	const dd_string rr = nfc_view(r, &scratch);
	const bool match = term->is_wildcard ? txt_wildcard_icmp(rr, q) : txt_icmp(q, rr) == 0;
	dd_arena_free(&scratch);
	return (compare_result){match, 0, match ? df_intern(r) : df_string_empty()};
}

static compare_result compare_aperture(const df_search_term* term, double f_number)
{
	double ll = 0.0;
	double rr = 0.0;
	if (term->key == DF_PROP_F_NUMBER) ll = df_closest_fstop(term->float_val);
	if (f_number != 0.0) rr = df_closest_fstop(f_number);
	if (equiv_f64(ll, rr, 0.00001)) return (compare_result){true, 0, df_string_empty()};
	return (compare_result){true, ll < rr ? -1 : 1, df_string_empty()};
}

static double mp_round(double mp)
{
	if (mp < 2.0) return round(mp * 10.0) / 10.0;
	return round(mp);
}

static compare_result compare_megapixels(const df_search_term* term, int32_t w, int32_t h)
{
	const double ll = mp_round(term->float_val);
	const double rr = mp_round(((double)w * (double)h) / (1024.0 * 1024.0));
	if (equiv_f64(ll, rr, 0.00001)) return (compare_result){true, 0, df_string_empty()};
	return (compare_result){true, ll < rr ? -1 : 1, df_string_empty()};
}

static compare_result compare_double_term(const df_search_term* term, double rr)
{
	const double ll = term->float_val;
	return (compare_result){true, ll < rr ? -1 : (ll > rr ? 1 : 0), df_string_empty()};
}

static compare_result compare_float32_term(const df_search_term* term, float rr)
{
	const float ll = (float)term->float_val;
	return (compare_result){true, ll < rr ? -1 : (ll > rr ? 1 : 0), df_string_empty()};
}

static compare_result compare_exposure_time(const df_search_term* term, double r)
{
	const float query = (float)term->float_val;
	const double ll = query < 1.0f ? -1.0 / (double)query : (double)query;
	const double rr = r < 1.0 ? -1.0 / r : r;
	if (equiv_f64(ll, rr, 0.00001)) return (compare_result){true, 0, df_string_empty()};
	return (compare_result){true, ll > rr ? -1 : 1, df_string_empty()};
}

static compare_result compare_frame_rate(const df_search_term* term, float r)
{
	const double query = term->float_val;
	const bool whole = equiv_f64(query, round(query), 0.00001);
	const double ll = whole ? round(query) : round(query * 100.0) / 100.0;
	const double rr = whole ? round((double)r) : round((double)r * 100.0) / 100.0;
	if (equiv_f64(ll, rr, 0.00001)) return (compare_result){true, 0, df_string_empty()};
	return (compare_result){true, ll < rr ? -1 : 1, df_string_empty()};
}

static size_t squeeze_lower(dd_string text, char* out, size_t cap)
{
	size_t len = 0;
	for (size_t i = 0; i < text.len && len + 1 < cap; ++i)
	{
		const uint8_t c = text.p[i];
		if (c != ' ' && c != '-' && c != '_')
		{
			out[len++] = (char)to_ascii_lower(c);
		}
	}
	out[len] = 0;
	return len;
}

static compare_result compare_hdr(const df_search_term* term, df_hdr_kind kind)
{
	const dd_string name = df_format_hdr(kind);
	if (term->is_wildcard) return compare_str_term(term, name);
	char a[64];
	char b[64];
	const size_t la = squeeze_lower(term->text, a, sizeof a);
	const size_t lb = squeeze_lower(name, b, sizeof b);
	const bool match = name.len > 0 && la == lb && memcmp(a, b, la) == 0;
	return (compare_result){match, 0, match ? df_intern(name) : df_string_empty()};
}

static compare_result compare_xy_term(const df_search_term* term, df_xy16 r)
{
	const df_xy16 l = term->xy_val;
	int32_t res = 0;
	if (l.x < r.x) res = -1;
	else if (l.x > r.x) res = 1;
	else if (l.y == 0) res = 0;
	else if (l.y < r.y) res = -1;
	else if (l.y > r.y) res = 1;
	return (compare_result){true, res, df_string_empty()};
}

static bool wildcard_finds(dd_string text_in, dd_string pattern_in, bool anywhere)
{
	size_t text = 0;
	size_t pattern = 0;
	size_t star_pattern = 0;
	size_t star_text = 0;
	bool seen_star = anywhere;

	while (pattern < pattern_in.len)
	{
		size_t next_pattern = pattern;
		const uint32_t p = txt_normalize_for_compare(txt_utf8_pop(pattern_in, &next_pattern));

		if (p == '*')
		{
			pattern = next_pattern;
			star_pattern = next_pattern;
			star_text = text;
			seen_star = true;
			continue;
		}

		if (text < text_in.len)
		{
			size_t next_text = text;
			const uint32_t t = txt_normalize_for_compare(txt_utf8_pop(text_in, &next_text));
			if (t == p)
			{
				text = next_text;
				pattern = next_pattern;
				continue;
			}
		}

		if (!seen_star || star_text >= text_in.len)
		{
			return false;
		}

		pattern = star_pattern;
		(void)txt_utf8_pop(text_in, &star_text);
		text = star_text;
	}

	return true;
}

bool df_text_term_contains(const df_search_term* term, dd_string value)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string q = nfc_query(term);
	const dd_string t = nfc_view(value, &scratch);
	const bool found = term->is_wildcard ? wildcard_finds(t, q, true) : txt_contains(t, q);
	dd_arena_free(&scratch);
	return found;
}

bool df_text_term_same(const df_search_term* term, dd_string value)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string q = nfc_query(term);
	const dd_string t = nfc_view(value, &scratch);
	const bool same = term->is_wildcard ? txt_wildcard_icmp(t, q) : txt_same(t, q);
	dd_arena_free(&scratch);
	return same;
}

bool df_text_term_equals_part(const df_search_term* term, dd_string part)
{
	return compare_str_term(term, part).match;
}

static bool is_name_word_gap(uint8_t c)
{
	return c < 0x80 && !is_ascii_alnum(c);
}

size_t df_find_name_word(dd_string name, dd_string query)
{
	if (query.len == 0)
	{
		return SIZE_MAX;
	}
	for (size_t i = 0; i < name.len; ++i)
	{
		if ((i == 0 || is_name_word_gap(name.p[i - 1])) && txt_str_starts(str_from(name, i), query))
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static bool names_person(const df_search_term* term, dd_string name, bool by_word_start)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string q = nfc_query(term);
	const dd_string n = nfc_view(txt_str_trim(name), &scratch);
	bool named = false;

	if (term->is_wildcard)
	{
		if (term->type != DF_SEARCH_TERM_TEXT)
		{
			named = txt_wildcard_icmp(n, q);
		}
		else
		{
			for (size_t i = 0; i < n.len && !named; ++i)
			{
				named = (i == 0 || is_name_word_gap(n.p[i - 1])) && wildcard_finds(str_from(n, i), q, false);
			}
		}
	}
	else
	{
		named = by_word_start ? (df_find_name_word(n, q) != SIZE_MAX) : (txt_icmp(q, n) == 0);
	}
	dd_arena_free(&scratch);
	return named;
}

bool df_term_names_person(const df_search_term* term, dd_string name)
{
	return names_person(term, name, term->type == DF_SEARCH_TERM_TEXT || term->by_word_start);
}

/* ---- Text field tables --------------------------------------------------------------------------------------- */

static inline uint32_t float_bits(float f)
{
	uint32_t u = 0;
	memcpy(&u, &f, sizeof u);
	return u;
}

static uint64_t pack_dimensions(const df_item_metadata* md)
{
	return ((uint64_t)md->width << 16) | (uint64_t)md->height;
}

static const df_text_contains_field g_text_contains_table[] = {
	{true, offsetof(df_item_details, album), DF_PROP_ALBUM},
	{true, offsetof(df_item_details, audio_codec), DF_PROP_AUDIO_CODEC},
	{true, offsetof(df_item_details, bitrate), DF_PROP_BITRATE},
	{false, offsetof(df_item_metadata, camera_manufacturer), DF_PROP_CAMERA_MANUFACTURER},
	{false, offsetof(df_item_metadata, camera_model), DF_PROP_CAMERA_MODEL},
	{true, offsetof(df_item_details, comment), DF_PROP_COMMENT},
	{true, offsetof(df_item_details, composer), DF_PROP_COMPOSER},
	{true, offsetof(df_item_details, copyright_creator), DF_PROP_COPYRIGHT_CREATOR},
	{true, offsetof(df_item_details, copyright_credit), DF_PROP_COPYRIGHT_CREDIT},
	{true, offsetof(df_item_details, copyright_notice), DF_PROP_COPYRIGHT_NOTICE},
	{true, offsetof(df_item_details, copyright_source), DF_PROP_COPYRIGHT_SOURCE},
	{true, offsetof(df_item_details, copyright_url), DF_PROP_COPYRIGHT_URL},
	{false, offsetof(df_item_metadata, description), DF_PROP_DESCRIPTION},
	{true, offsetof(df_item_details, encoder), DF_PROP_ENCODER},
	{false, offsetof(df_item_metadata, file_name), DF_PROP_FILE_NAME},
	{true, offsetof(df_item_details, genre), DF_PROP_GENRE},
	{false, offsetof(df_item_metadata, lens), DF_PROP_LENS},
	{false, offsetof(df_item_metadata, location_place), DF_PROP_LOCATION_PLACE},
	{false, offsetof(df_item_metadata, location_country), DF_PROP_LOCATION_COUNTRY},
	{false, offsetof(df_item_metadata, location_state), DF_PROP_LOCATION_STATE},
	{true, offsetof(df_item_details, performer), DF_PROP_PERFORMER},
	{true, offsetof(df_item_details, pixel_format), DF_PROP_PIXEL_FORMAT},
	{true, offsetof(df_item_details, publisher), DF_PROP_PUBLISHER},
	{true, offsetof(df_item_details, show), DF_PROP_SHOW},
	{true, offsetof(df_item_details, synopsis), DF_PROP_SYNOPSIS},
	{false, offsetof(df_item_metadata, title), DF_PROP_TITLE},
	{true, offsetof(df_item_details, label), DF_PROP_LABEL},
	{true, offsetof(df_item_details, video_codec), DF_PROP_VIDEO_CODEC},
	{true, offsetof(df_item_details, raw_file_name), DF_PROP_RAW_FILE_NAME},
	{true, offsetof(df_item_details, system), DF_PROP_SYSTEM},
	{true, offsetof(df_item_details, game), DF_PROP_GAME},
	{true, offsetof(df_item_details, color_profile), DF_PROP_COLOR_PROFILE},
	{true, offsetof(df_item_details, contents), DF_PROP_CONTENTS},
};

static dd_string fmt_dimensions(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_dimensions(df_item_metadata_dimensions(md), out);
}

static uint64_t inp_dimensions(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return pack_dimensions(md);
}

static dd_string fmt_pixels(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	return df_format_pixels(df_item_metadata_dimensions(md), ft, out);
}

static uint64_t inp_pixels(const df_item_metadata* md, df_file_type_ref ft)
{
	return pack_dimensions(md) | ((uint64_t)df_file_type_has_trait(ft, DF_FILE_TRAIT_AV) << 32) |
	       ((uint64_t)df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP) << 33);
}

static dd_string fmt_exposure(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_exposure(md->exposure_time, out);
}

static uint64_t inp_exposure(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)float_bits(md->exposure_time);
}

static dd_string fmt_f_num(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_f_num(md->f_number, out);
}

static uint64_t inp_f_num(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)float_bits(md->f_number);
}

static dd_string fmt_focal(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_focal_length(md->focal_length, md->focal_length_35mm_equivalent, out);
}

static uint64_t inp_focal(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)float_bits(md->focal_length) | ((uint64_t)md->focal_length_35mm_equivalent << 32);
}

static dd_string fmt_duration(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_duration(md->duration, out);
}

static uint64_t inp_duration(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)md->duration;
}

static dd_string fmt_iso(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_iso(md->iso_speed, out);
}

static uint64_t inp_iso(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)md->iso_speed;
}

static dd_string fmt_channels(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_audio_channels(df_item_details_of(md)->audio_channels, out);
}

static uint64_t inp_channels(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)df_item_details_of(md)->audio_channels;
}

static dd_string fmt_sample_rate(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_audio_sample_rate(df_item_details_of(md)->audio_sample_rate, out);
}

static uint64_t inp_sample_rate(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)df_item_details_of(md)->audio_sample_rate;
}

static dd_string fmt_sample_type(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_text_copy(out, df_format_audio_sample_type((df_audio_sample_t)df_item_details_of(md)->audio_sample_type));
}

static uint64_t inp_sample_type(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)df_item_details_of(md)->audio_sample_type;
}

static dd_string fmt_year(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	char buf[16];
	const int len = snprintf(buf, sizeof buf, "%u", (uint32_t)md->year);
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, len > 0 ? (size_t)len : 0));
}

static uint64_t inp_year(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)md->year;
}

static dd_string fmt_bit_depth(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_bit_depth(md->bit_depth, out);
}

static uint64_t inp_bit_depth(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)md->bit_depth;
}

static dd_string fmt_frame_rate(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_format_frame_rate(md->frame_rate, out);
}

static uint64_t inp_frame_rate(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return (uint64_t)float_bits(md->frame_rate);
}

static dd_string fmt_hdr(const df_item_metadata* md, df_file_type_ref ft, dd_slice_u8 out)
{
	(void)ft;
	return df_text_copy(out, df_item_metadata_is_hdr(md) ? df_cs("HDR") : df_string_empty());
}

static uint64_t inp_hdr(const df_item_metadata* md, df_file_type_ref ft)
{
	(void)ft;
	return df_item_metadata_is_hdr(md) ? 1u : 0u;
}

static const df_text_format_field g_text_format_table[] = {
	{DF_PROP_DIMENSIONS, fmt_dimensions, inp_dimensions},
	{DF_PROP_DIMENSIONS, fmt_pixels, inp_pixels},
	{DF_PROP_EXPOSURE_TIME, fmt_exposure, inp_exposure},
	{DF_PROP_F_NUMBER, fmt_f_num, inp_f_num},
	{DF_PROP_FOCAL_LENGTH, fmt_focal, inp_focal},
	{DF_PROP_DURATION, fmt_duration, inp_duration},
	{DF_PROP_ISO_SPEED, fmt_iso, inp_iso},
	{DF_PROP_AUDIO_CHANNELS, fmt_channels, inp_channels},
	{DF_PROP_AUDIO_SAMPLE_RATE, fmt_sample_rate, inp_sample_rate},
	{DF_PROP_AUDIO_SAMPLE_TYPE, fmt_sample_type, inp_sample_type},
	{DF_PROP_YEAR, fmt_year, inp_year},
	{DF_PROP_BIT_DEPTH, fmt_bit_depth, inp_bit_depth},
	{DF_PROP_FRAME_RATE, fmt_frame_rate, inp_frame_rate},
	{DF_PROP_HDR, fmt_hdr, inp_hdr},
};

static const df_text_split_field g_text_split_table[] = {
	{false, offsetof(df_item_metadata, tags), DF_PROP_TAG, txt_str_is_separator},
	{true, offsetof(df_item_details, artist), DF_PROP_ARTIST, txt_str_is_artist_separator},
	{true, offsetof(df_item_details, album_artist), DF_PROP_ALBUM_ARTIST, txt_str_is_artist_separator},
};

df_text_contains_field_view df_text_contains_fields(void)
{
	return (df_text_contains_field_view){g_text_contains_table,
	                                     sizeof g_text_contains_table / sizeof g_text_contains_table[0]};
}

df_text_format_field_view df_text_format_fields(void)
{
	return (df_text_format_field_view){g_text_format_table, sizeof g_text_format_table / sizeof g_text_format_table[0]};
}

df_text_split_field_view df_text_split_fields(void)
{
	return (df_text_split_field_view){g_text_split_table, sizeof g_text_split_table / sizeof g_text_split_table[0]};
}

dd_status df_search_fold_key(dd_string text_in, dd_slice_u8 out, size_t* out_len)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string text = nfc_view(text_in, &scratch);
	size_t needed = 0;
	size_t pos = 0;
	while (pos < text.len)
	{
		const uint32_t c = txt_to_lower(txt_utf8_pop(text, &pos));
		if (needed + 4 <= out.len)
		{
			out.p[needed + 0] = (uint8_t)(c & 0xffu);
			out.p[needed + 1] = (uint8_t)((c >> 8) & 0xffu);
			out.p[needed + 2] = (uint8_t)((c >> 16) & 0xffu);
			out.p[needed + 3] = (uint8_t)((c >> 24) & 0xffu);
		}
		needed += 4;
	}
	dd_arena_free(&scratch);
	*out_len = needed;
	return needed <= out.len ? DD_OK : DD_TOO_SMALL;
}

static bool split_match_parts(dd_string value, txt_str_separator_fn sep, bool trim_part, const df_search_term* term,
                              compare_result* out_cmp)
{
	if (value.len == 0)
	{
		return false;
	}
	dd_string stack_parts[64];
	dd_string* heap_parts = NULL;
	dd_string* parts = stack_parts;
	size_t count = 0;
	dd_status st = txt_str_split(value, true, sep, dd_slice_string_make(stack_parts, 64), &count);
	if (st == DD_TOO_SMALL && count > 0)
	{
		heap_parts = (dd_string*)dd_alloc(df_alloc(), count * sizeof(dd_string));
		if (heap_parts == NULL)
		{
			return false;
		}
		parts = heap_parts;
		st = txt_str_split(value, true, sep, dd_slice_string_make(heap_parts, count), &count);
	}
	bool matched = false;
	if (st == DD_OK)
	{
		for (size_t i = 0; i < count; ++i)
		{
			dd_string part = parts[i];
			if (trim_part)
			{
				part = txt_str_trim(part);
			}
			const compare_result cmp = compare_str_term(term, part);
			if (cmp.match)
			{
				*out_cmp = cmp;
				matched = true;
				break;
			}
		}
	}
	if (heap_parts != NULL)
	{
		dd_free(df_alloc(), heap_parts, count * sizeof(dd_string));
	}
	return matched;
}

static df_search_result compare_text(const df_search_term* term, const df_index_file* file, const df_item_metadata* md)
{
	if (df_text_term_contains(term, df_interned_text(file->name)))
	{
		return df_search_result_make(DF_SEARCH_RESULT_MATCH_PROP, DF_PROP_FILE_NAME, df_string_empty());
	}

	char sbuf[64];
	if (df_text_term_same(term, format_size_str(file->size, dd_slice_of(sbuf, sizeof sbuf))))
	{
		return df_search_result_make(DF_SEARCH_RESULT_MATCH_PROP, DF_PROP_FILE_SIZE, df_string_empty());
	}

	if (md != NULL)
	{
		const size_t nc = sizeof g_text_contains_table / sizeof g_text_contains_table[0];
		for (size_t i = 0; i < nc; ++i)
		{
			if (df_text_term_contains(term, df_text_field_at(md, g_text_contains_table[i].in_details,
			                                                 g_text_contains_table[i].offset)))
			{
				return df_search_result_make(DF_SEARCH_RESULT_MATCH_PROP, g_text_contains_table[i].key,
				                             df_string_empty());
			}
		}

		const size_t nf = sizeof g_text_format_table / sizeof g_text_format_table[0];
		for (size_t i = 0; i < nf; ++i)
		{
			char fbuf[DF_LINE_CAP];
			const dd_string formatted = g_text_format_table[i].format(md, file->ft, dd_slice_of(fbuf, sizeof fbuf));
			if (df_text_term_same(term, formatted))
			{
				return df_search_result_make(DF_SEARCH_RESULT_MATCH_PROP, g_text_format_table[i].key,
				                             df_string_empty());
			}
		}

		const size_t ns = sizeof g_text_split_table / sizeof g_text_split_table[0];
		for (size_t i = 0; i < ns; ++i)
		{
			const dd_string value = df_text_field_at(md, g_text_split_table[i].in_details,
			                                         g_text_split_table[i].offset);
			compare_result cmp;
			if (split_match_parts(value, g_text_split_table[i].separator, false, term, &cmp))
			{
				return df_search_result_make(DF_SEARCH_RESULT_MATCH_PROP, g_text_split_table[i].key, cmp.val_matched);
			}
		}
	}

	return df_search_result_none();
}

static bool is_newline_sep(uint8_t c)
{
	return c == '\n';
}

static compare_result compare_val(const df_search_term* term, const df_index_file* file, const df_item_metadata* md)
{
	const df_item_details* details = df_item_details_of(md);
	const df_prop_id t = term->key;

	if (t == DF_PROP_MODIFIED && file->file_modified != 0)
	{
		return compare_date_term(term, file->file_modified);
	}
	if (t == DF_PROP_FILE_SIZE && file->size != 0)
	{
		return compare_file_size(term, file->size);
	}

	if (md != NULL)
	{
		if (t == DF_PROP_TAG || t == DF_PROP_ARTIST || t == DF_PROP_ALBUM_ARTIST || t == DF_PROP_GENRE ||
		    t == DF_PROP_CONTENTS)
		{
			compare_result cmp = {0};
			if (t == DF_PROP_TAG)
				(void)split_match_parts(df_interned_text(md->tags), txt_str_is_separator, true, term, &cmp);
			else if (t == DF_PROP_ARTIST)
				(void)split_match_parts(df_interned_text(details->artist), txt_str_is_artist_separator, true, term,
				                        &cmp);
			else if (t == DF_PROP_ALBUM_ARTIST)
				(void)split_match_parts(df_interned_text(details->album_artist), txt_str_is_artist_separator, true,
				                        term, &cmp);
			else if (t == DF_PROP_GENRE)
				(void)split_match_parts(df_interned_text(details->genre), txt_str_is_genre_separator, true, term, &cmp);
			else (void)split_match_parts(df_interned_text(details->contents), is_newline_sep, true, term, &cmp);
			return cmp;
		}

		if (t == DF_PROP_TITLE && df_interned_text(md->title).len > 0)
			return compare_str_term(term, df_interned_text(md->title));
		if (t == DF_PROP_DESCRIPTION && df_interned_text(md->description).len > 0)
			return compare_str_term(term, df_interned_text(md->description));
		if (t == DF_PROP_COMMENT && df_interned_text(details->comment).len > 0)
			return compare_str_term(term, df_interned_text(details->comment));
		if (t == DF_PROP_SYNOPSIS && df_interned_text(details->synopsis).len > 0)
			return compare_str_term(term, df_interned_text(details->synopsis));
		if (t == DF_PROP_COMPOSER && df_interned_text(details->composer).len > 0)
			return compare_str_term(term, df_interned_text(details->composer));
		if (t == DF_PROP_ENCODER && df_interned_text(details->encoder).len > 0)
			return compare_str_term(term, df_interned_text(details->encoder));
		if (t == DF_PROP_PUBLISHER && df_interned_text(details->publisher).len > 0)
			return compare_str_term(term, df_interned_text(details->publisher));
		if (t == DF_PROP_PERFORMER && df_interned_text(details->performer).len > 0)
			return compare_str_term(term, df_interned_text(details->performer));
		if (t == DF_PROP_COPYRIGHT_CREDIT && df_interned_text(details->copyright_credit).len > 0)
			return compare_str_term(term, df_interned_text(details->copyright_credit));
		if (t == DF_PROP_COPYRIGHT_NOTICE && df_interned_text(details->copyright_notice).len > 0)
			return compare_str_term(term, df_interned_text(details->copyright_notice));
		if (t == DF_PROP_COPYRIGHT_CREATOR && df_interned_text(details->copyright_creator).len > 0)
			return compare_str_term(term, df_interned_text(details->copyright_creator));
		if (t == DF_PROP_COPYRIGHT_SOURCE && df_interned_text(details->copyright_source).len > 0)
			return compare_str_term(term, df_interned_text(details->copyright_source));
		if (t == DF_PROP_COPYRIGHT_URL && df_interned_text(details->copyright_url).len > 0)
			return compare_str_term(term, df_interned_text(details->copyright_url));
		if (t == DF_PROP_FILE_NAME && df_interned_text(md->file_name).len > 0)
			return compare_str_term(term, df_interned_text(md->file_name));
		if (t == DF_PROP_RAW_FILE_NAME && df_interned_text(details->raw_file_name).len > 0)
			return compare_str_term(term, df_interned_text(details->raw_file_name));
		if (t == DF_PROP_PIXEL_FORMAT && df_interned_text(details->pixel_format).len > 0)
			return compare_str_term(term, df_interned_text(details->pixel_format));
		if (t == DF_PROP_BITRATE && df_interned_text(details->bitrate).len > 0)
			return compare_str_term(term, df_interned_text(details->bitrate));
		if (t == DF_PROP_ORIENTATION) return compare_int_term(term, (int32_t)md->orientation);
		if (t == DF_PROP_DIMENSIONS) return compare_xy_term(term, (df_xy16){(int16_t)md->width, (int16_t)md->height});
		if (t == DF_PROP_MEGAPIXELS) return compare_megapixels(term, md->width, md->height);
		if (t == DF_PROP_YEAR && md->year != 0) return compare_int_term(term, (int32_t)md->year);
		if (t == DF_PROP_RATING && md->rating != 0) return compare_int_term(term, (int32_t)md->rating);
		if (t == DF_PROP_SEASON && details->season != 0) return compare_int_term(term, (int32_t)details->season);
		if (t == DF_PROP_EPISODE && !df_xy16_is_null(details->episode)) return compare_xy_term(term, details->episode);
		if (t == DF_PROP_DISK_NUM && !df_xy16_is_null(details->disk)) return compare_xy_term(term, details->disk);
		if (t == DF_PROP_TRACK_NUM && !df_xy16_is_null(details->track)) return compare_xy_term(term, details->track);
		if (t == DF_PROP_DURATION && md->duration != 0) return compare_int_term(term, (int32_t)md->duration);
		if (t == DF_PROP_CREATED_UTC && df_date_pack_created(&md->dates) != 0)
			return compare_date_term(term, df_date_pack_created(&md->dates));
		if (t == DF_PROP_CREATED_EXIF && df_date_pack_original(&md->dates) != 0)
			return compare_date_term(term, df_date_pack_original(&md->dates));
		if (t == DF_PROP_EXPOSURE_TIME && md->exposure_time != 0.0f)
			return compare_exposure_time(term, md->exposure_time);
		if (t == DF_PROP_F_NUMBER && md->f_number != 0.0f) return compare_aperture(term, md->f_number);
		if (t == DF_PROP_FOCAL_LENGTH && md->focal_length != 0.0f) return compare_float32_term(term, md->focal_length);
		if (t == DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT && md->focal_length_35mm_equivalent != 0)
			return compare_int_term(term, (int32_t)md->focal_length_35mm_equivalent);
		if (t == DF_PROP_ISO_SPEED && md->iso_speed != 0) return compare_int_term(term, (int32_t)md->iso_speed);
		if (t == DF_PROP_LATITUDE && df_gps_is_valid(md->coordinate))
			return compare_double_term(term, md->coordinate.latitude);
		if (t == DF_PROP_LONGITUDE && df_gps_is_valid(md->coordinate))
			return compare_double_term(term, md->coordinate.longitude);
		if (t == DF_PROP_LOCATION_COUNTRY && df_interned_text(md->location_country).len > 0)
			return compare_str_term(term, df_interned_text(md->location_country));
		if (t == DF_PROP_LOCATION_STATE && df_interned_text(md->location_state).len > 0)
			return compare_str_term(term, df_interned_text(md->location_state));
		if (t == DF_PROP_LOCATION_PLACE && df_interned_text(md->location_place).len > 0)
			return compare_str_term(term, df_interned_text(md->location_place));
		if (t == DF_PROP_CAMERA_MANUFACTURER && df_interned_text(md->camera_manufacturer).len > 0)
			return compare_str_term(term, df_interned_text(md->camera_manufacturer));
		if (t == DF_PROP_CAMERA_MODEL && df_interned_text(md->camera_model).len > 0)
			return compare_str_term(term, df_interned_text(md->camera_model));
		if (t == DF_PROP_LENS && df_interned_text(md->lens).len > 0)
			return compare_str_term(term, df_interned_text(md->lens));
		if (t == DF_PROP_VIDEO_CODEC && df_interned_text(details->video_codec).len > 0)
			return compare_str_term(term, df_interned_text(details->video_codec));
		if (t == DF_PROP_AUDIO_SAMPLE_TYPE && details->audio_sample_type != 0)
			return compare_int_term(term, (int32_t)details->audio_sample_type);
		if (t == DF_PROP_AUDIO_SAMPLE_RATE && details->audio_sample_rate != 0)
			return compare_int_term(term, (int32_t)details->audio_sample_rate);
		if (t == DF_PROP_AUDIO_CHANNELS && details->audio_channels != 0)
			return compare_int_term(term, (int32_t)details->audio_channels);
		if (t == DF_PROP_AUDIO_CODEC && df_interned_text(details->audio_codec).len > 0)
			return compare_str_term(term, df_interned_text(details->audio_codec));
		if (t == DF_PROP_ALBUM_ARTIST && df_interned_text(details->album_artist).len > 0)
			return compare_str_term(term, df_interned_text(details->album_artist));
		if (t == DF_PROP_ARTIST && df_interned_text(details->artist).len > 0)
			return compare_str_term(term, df_interned_text(details->artist));
		if (t == DF_PROP_ALBUM && df_interned_text(details->album).len > 0)
			return compare_str_term(term, df_interned_text(details->album));
		if (t == DF_PROP_SHOW && df_interned_text(details->show).len > 0)
			return compare_str_term(term, df_interned_text(details->show));
		if (t == DF_PROP_GAME && df_interned_text(details->game).len > 0)
			return compare_str_term(term, df_interned_text(details->game));
		if (t == DF_PROP_SYSTEM && df_interned_text(details->system).len > 0)
			return compare_str_term(term, df_interned_text(details->system));
		if (t == DF_PROP_LABEL && df_interned_text(details->label).len > 0)
			return compare_str_term(term, df_interned_text(details->label));
		if (t == DF_PROP_DOC_ID && df_interned_text(details->doc_id).len > 0)
			return compare_str_term(term, df_interned_text(details->doc_id));
		if (t == DF_PROP_COLOR_PROFILE && df_interned_text(details->color_profile).len > 0)
			return compare_str_term(term, df_interned_text(details->color_profile));
		if (t == DF_PROP_HDR && df_item_metadata_is_hdr(md)) return compare_hdr(term, md->hdr);
		if (t == DF_PROP_BIT_DEPTH && md->bit_depth != 0) return compare_int_term(term, (int32_t)md->bit_depth);
		if (t == DF_PROP_FRAME_RATE && md->frame_rate > 0.0f) return compare_frame_rate(term, md->frame_rate);
	}

	return (compare_result){false, 0, df_string_empty()};
}

static bool has_type_match(df_prop_id t, const df_index_file* file, const df_item_metadata* md)
{
	const df_item_details* details = df_item_details_of(md);
	if (t == DF_PROP_MODIFIED) return file->file_modified != 0;
	if (t == DF_PROP_FILE_SIZE) return file->size != 0;
	if (md == NULL) return false;

	if (t == DF_PROP_TITLE) return df_interned_text(md->title).len > 0;
	if (t == DF_PROP_DESCRIPTION) return df_interned_text(md->description).len > 0;
	if (t == DF_PROP_COMMENT) return df_interned_text(details->comment).len > 0;
	if (t == DF_PROP_SYNOPSIS) return df_interned_text(details->synopsis).len > 0;
	if (t == DF_PROP_COMPOSER) return df_interned_text(details->composer).len > 0;
	if (t == DF_PROP_ENCODER) return df_interned_text(details->encoder).len > 0;
	if (t == DF_PROP_PUBLISHER) return df_interned_text(details->publisher).len > 0;
	if (t == DF_PROP_PERFORMER) return df_interned_text(details->performer).len > 0;
	if (t == DF_PROP_GENRE) return df_interned_text(details->genre).len > 0;
	if (t == DF_PROP_COPYRIGHT_CREDIT) return df_interned_text(details->copyright_credit).len > 0;
	if (t == DF_PROP_COPYRIGHT_NOTICE) return df_interned_text(details->copyright_notice).len > 0;
	if (t == DF_PROP_COPYRIGHT_CREATOR) return df_interned_text(details->copyright_creator).len > 0;
	if (t == DF_PROP_COPYRIGHT_SOURCE) return df_interned_text(details->copyright_source).len > 0;
	if (t == DF_PROP_COPYRIGHT_URL) return df_interned_text(details->copyright_url).len > 0;
	if (t == DF_PROP_FILE_NAME) return df_interned_text(md->file_name).len > 0;
	if (t == DF_PROP_RAW_FILE_NAME) return df_interned_text(details->raw_file_name).len > 0;
	if (t == DF_PROP_PIXEL_FORMAT) return df_interned_text(details->pixel_format).len > 0;
	if (t == DF_PROP_BITRATE) return df_interned_text(details->bitrate).len > 0;
	if (t == DF_PROP_ORIENTATION)
		return md->orientation != DD_ORIENTATION_TOP_LEFT && md->orientation != DD_ORIENTATION_NONE;
	if (t == DF_PROP_DIMENSIONS || t == DF_PROP_MEGAPIXELS) return md->width != 0;
	if (t == DF_PROP_YEAR) return md->year != 0;
	if (t == DF_PROP_RATING) return md->rating != 0;
	if (t == DF_PROP_SEASON) return details->season != 0;
	if (t == DF_PROP_EPISODE) return !df_xy16_is_null(details->episode);
	if (t == DF_PROP_DISK_NUM) return !df_xy16_is_null(details->disk);
	if (t == DF_PROP_TRACK_NUM) return !df_xy16_is_null(details->track);
	if (t == DF_PROP_DURATION) return md->duration != 0;
	if (t == DF_PROP_CREATED_UTC) return df_date_pack_created(&md->dates) != 0;
	if (t == DF_PROP_CREATED_EXIF) return df_date_pack_original(&md->dates) != 0;
	if (t == DF_PROP_EXPOSURE_TIME) return md->exposure_time != 0.0f;
	if (t == DF_PROP_F_NUMBER) return md->f_number != 0.0f;
	if (t == DF_PROP_FOCAL_LENGTH) return md->focal_length != 0.0f;
	if (t == DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT) return md->focal_length_35mm_equivalent != 0;
	if (t == DF_PROP_ISO_SPEED) return md->iso_speed != 0;
	if (t == DF_PROP_LATITUDE || t == DF_PROP_LONGITUDE) return df_gps_is_valid(md->coordinate);
	if (t == DF_PROP_LOCATION_COUNTRY) return df_interned_text(md->location_country).len > 0;
	if (t == DF_PROP_LOCATION_STATE) return df_interned_text(md->location_state).len > 0;
	if (t == DF_PROP_LOCATION_PLACE) return df_interned_text(md->location_place).len > 0;
	if (t == DF_PROP_CAMERA_MANUFACTURER) return df_interned_text(md->camera_manufacturer).len > 0;
	if (t == DF_PROP_CAMERA_MODEL) return df_interned_text(md->camera_model).len > 0;
	if (t == DF_PROP_LENS) return df_interned_text(md->lens).len > 0;
	if (t == DF_PROP_VIDEO_CODEC) return df_interned_text(details->video_codec).len > 0;
	if (t == DF_PROP_AUDIO_SAMPLE_RATE) return details->audio_sample_rate != 0;
	if (t == DF_PROP_AUDIO_SAMPLE_TYPE) return details->audio_sample_type != 0;
	if (t == DF_PROP_AUDIO_CHANNELS) return details->audio_channels != 0;
	if (t == DF_PROP_AUDIO_CODEC) return df_interned_text(details->audio_codec).len > 0;
	if (t == DF_PROP_ALTITUDE) return md->altitude != 0.0f;
	if (t == DF_PROP_GPS_SPEED) return details->gps_speed != 0.0f;
	if (t == DF_PROP_DOC_ID) return df_interned_text(details->doc_id).len > 0;
	if (t == DF_PROP_ALBUM_ARTIST) return df_interned_text(details->album_artist).len > 0;
	if (t == DF_PROP_ARTIST) return df_interned_text(details->artist).len > 0;
	if (t == DF_PROP_ALBUM) return df_interned_text(details->album).len > 0;
	if (t == DF_PROP_SHOW) return df_interned_text(details->show).len > 0;
	if (t == DF_PROP_GAME) return df_interned_text(details->game).len > 0;
	if (t == DF_PROP_SYSTEM) return df_interned_text(details->system).len > 0;
	if (t == DF_PROP_TAG) return df_interned_text(md->tags).len > 0;
	if (t == DF_PROP_PERSON) return df_interned_text(md->people).len > 0;
	if (t == DF_PROP_LABEL) return df_interned_text(details->label).len > 0;
	if (t == DF_PROP_COLOR_PROFILE) return df_interned_text(details->color_profile).len > 0;
	if (t == DF_PROP_CONTENTS) return df_interned_text(details->contents).len > 0;
	if (t == DF_PROP_HDR) return df_item_metadata_is_hdr(md);
	if (t == DF_PROP_BIT_DEPTH) return md->bit_depth != 0;
	if (t == DF_PROP_FRAME_RATE) return md->frame_rate > 0.0f;
	return false;
}

/* ---- Date matching ------------------------------------------------------------------------------------------- */

static bool is_date_match_key(const df_date_parts* term, int64_t d, const df_search_term_modifier* modifiers,
                              uint32_t now_days)
{
	if (d <= 0)
	{
		return false;
	}

	if (term->age != 0)
	{
		const uint32_t then = date_to_days_i64(d);
		const int32_t age = (int32_t)now_days - (int32_t)then;
		return age <= term->age;
	}

	const txt_day parts = date_to_day_i64(d);

	if (term->occasion != DF_OCCASION_NONE)
	{
		if ((modifiers->greater_than || modifiers->less_than) && !modifiers->equals)
		{
			return false;
		}
		return (term->year == 0 || term->year == parts.year) && df_is_occasion_day(term->occasion, parts);
	}

	int32_t term_total = 0;
	int32_t date_total = 0;

	if (term->year != 0)
	{
		term_total += term->year * 12 * 31;
		date_total += parts.year * 12 * 31;
	}
	if (term->month != 0)
	{
		term_total += term->month * 31;
		date_total += parts.month * 31;
	}
	if (term->day != 0)
	{
		term_total += term->day;
		date_total += parts.day;
	}

	const int32_t cc = term_total - date_total;
	if (term_total != 0 && date_total != 0)
	{
		if (modifiers->equals && cc == 0) return true;
		if (modifiers->greater_than && cc < 0) return true;
		if (modifiers->less_than && cc > 0) return true;
		if (!modifiers->greater_than && !modifiers->less_than) return cc == 0;
	}

	return false;
}

df_date_term_keys df_date_term_keys_of(df_date_parts_prop target, const df_index_file* file, const df_item_metadata* md)
{
	df_date_term_keys result = {0, 0, 0};
	const bool is_any = target == DF_DATE_PARTS_ANY;

	if (target == DF_DATE_PARTS_ORIGINAL || target == DF_DATE_PARTS_CREATED || is_any)
	{
		int64_t file_stamp = 0;
		utc_to_local_i64(file->file_created, &file_stamp);

		if (target == DF_DATE_PARTS_ORIGINAL || is_any)
		{
			const int64_t resolved = md != NULL ? df_item_metadata_created(md) : 0;
			result.original = resolved != 0 ? resolved : file_stamp;
		}
		if (target == DF_DATE_PARTS_CREATED || is_any)
		{
			const int64_t created = md != NULL ? df_date_pack_created(&md->dates) : 0;
			result.created = created != 0 ? created : file_stamp;
		}
	}

	if (target == DF_DATE_PARTS_MODIFIED || is_any)
	{
		utc_to_local_i64(file->file_modified, &result.modified);
	}

	return result;
}

static bool is_date_match_file(const df_search_term* term, const df_index_file* file, const df_item_metadata* md,
                               uint32_t now_days)
{
	const df_date_parts_prop target = term->date_val.target;
	const df_date_term_keys keys = df_date_term_keys_of(target, file, md);

	const bool is_any = target == DF_DATE_PARTS_ANY;
	const bool by_original = target == DF_DATE_PARTS_ORIGINAL || is_any;

	if (by_original && is_date_match_key(&term->date_val, keys.original, &term->modifiers, now_days))
	{
		return true;
	}
	if ((target == DF_DATE_PARTS_CREATED || is_any) && !(by_original && keys.created == keys.original) &&
	    is_date_match_key(&term->date_val, keys.created, &term->modifiers, now_days))
	{
		return true;
	}
	return (target == DF_DATE_PARTS_MODIFIED || is_any) &&
	       is_date_match_key(&term->date_val, keys.modified, &term->modifiers, now_days);
}

bool df_search_is_match_date(const df_search* self, df_prop_id key, int64_t date)
{
	int32_t date_term_count = 0;
	int32_t date_term_match = 0;
	const df_search_term_modifier mod = df_search_term_modifier_make(true);
	const uint32_t now_days = date_to_days_i64(sys_utc_now());

	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* term = &self->terms[i];
		if (!df_search_term_is_date(term))
		{
			continue;
		}
		date_term_count += 1;
		if ((term->date_val.target == DF_DATE_PARTS_ORIGINAL && key == DF_PROP_CREATED_EXIF) ||
		    (term->date_val.target == DF_DATE_PARTS_CREATED && key == DF_PROP_CREATED_UTC) ||
		    (term->date_val.target == DF_DATE_PARTS_MODIFIED && key == DF_PROP_MODIFIED) ||
		    term->date_val.target == DF_DATE_PARTS_ANY)
		{
			if (is_date_match_key(&term->date_val, date, &mod, now_days))
			{
				++date_term_match;
			}
		}
	}

	return date_term_match > 0 && date_term_match >= date_term_count;
}

bool df_search_is_match_int(const df_search* self, df_prop_id key, int32_t val)
{
	int32_t term_count = 0;
	int32_t term_match = 0;
	for (size_t i = 0; i < self->term_count; ++i)
	{
		const df_search_term* term = &self->terms[i];
		if (df_search_term_is_int(term))
		{
			term_count += 1;
			if (term->key == key)
			{
				const compare_result cmp = compare_int_term(term, val);
				const bool match_value = modifier_match(cmp, &term->modifiers);
				if (match_value == term->modifiers.positive)
				{
					++term_match;
				}
			}
		}
	}
	return term_match > 0 && term_match >= term_count;
}

/* ---- Features and location helpers --------------------------------------------------------------------------- */

bool df_has_feature(df_item_feature feature, df_file_type_ref ft, const df_item_metadata* md)
{
	if (feature == DF_ITEM_FEATURE_RAW)
	{
		return ft != NULL && df_file_type_has_trait(ft, DF_FILE_TRAIT_RAW);
	}
	if (md == NULL)
	{
		return false;
	}

	switch (feature)
	{
	case DF_ITEM_FEATURE_HDR: return df_item_metadata_is_hdr(md);
	case DF_ITEM_FEATURE_ANIMATED: return df_item_metadata_is_animated(md);
	case DF_ITEM_FEATURE_TRANSPARENT: return df_item_metadata_has_alpha(md);
	case DF_ITEM_FEATURE_SLOW_MOTION: return md->frame_rate >= 100.0f;
	case DF_ITEM_FEATURE_RAW:
	case DF_ITEM_FEATURE_PORTRAIT:
	case DF_ITEM_FEATURE_LANDSCAPE:
	case DF_ITEM_FEATURE_SQUARE:
	case DF_ITEM_FEATURE_WIDE: break;
	}

	const ld_size shown = df_item_metadata_displayed_dimensions(md);
	if (shown.width <= 0 || shown.height <= 0)
	{
		return false;
	}
	const int64_t longer = shown.width > shown.height ? shown.width : shown.height;
	const int64_t shorter = shown.width < shown.height ? shown.width : shown.height;
	const bool is_square = longer * 100 <= shorter * 103;

	switch (feature)
	{
	case DF_ITEM_FEATURE_SQUARE: return is_square;
	case DF_ITEM_FEATURE_PORTRAIT: return !is_square && shown.height > shown.width;
	case DF_ITEM_FEATURE_LANDSCAPE: return !is_square && shown.width > shown.height;
	case DF_ITEM_FEATURE_WIDE: return shown.width >= (int64_t)shown.height * 2;
	case DF_ITEM_FEATURE_RAW:
	case DF_ITEM_FEATURE_HDR:
	case DF_ITEM_FEATURE_ANIMATED:
	case DF_ITEM_FEATURE_TRANSPARENT:
	case DF_ITEM_FEATURE_SLOW_MOTION: break;
	}
	return false;
}

static bool matches_qualified_name(dd_string query, dd_string place, dd_string state, dd_string country)
{
	if (query.len == 0)
	{
		return false;
	}

	size_t pos = 0;
	for (;;)
	{
		const size_t comma = str_find_byte(query, ',', pos);
		const size_t end = comma == SIZE_MAX ? query.len : comma;
		const dd_string part = txt_str_trim(str_sub(query, pos, end - pos));
		if (part.len == 0)
		{
			return false;
		}
		const bool ok = (place.len > 0 && txt_icmp(part, place) == 0) ||
		                (state.len > 0 && txt_icmp(part, state) == 0) ||
		                (country.len > 0 && txt_icmp(part, country) == 0);
		if (!ok)
		{
			return false;
		}
		if (comma == SIZE_MAX)
		{
			return true;
		}
		pos = comma + 1;
	}
}

static bool eq_ext(dd_string ext1, dd_string ext2)
{
	if (ext1.len > 0 && ext1.p[0] == '.') ext1 = str_from(ext1, 1);
	if (ext2.len > 0 && ext2.p[0] == '.') ext2 = str_from(ext2, 1);
	return txt_icmp(ext1, ext2) == 0;
}

bool df_folder_term_holds(const df_search_term* term, dd_string folder_name, dd_string name)
{
	const df_item_selector* folder = &term->folder_val;
	const dd_string root = folder->folder;
	const bool in_folder = folder->recursive ? folder_contains_str(root, folder_name)
	                                         : compare_path_text(root, folder_name) == 0;
	return in_folder && (!df_item_selector_has_wildcard(folder) || txt_wildcard_icmp(name, folder->wildcard));
}

/* ---- Search matcher ------------------------------------------------------------------------------------------ */

typedef struct resolved_place_entry
{
	dd_string name; /* interned */
	df_gps position;
	uint32_t id;
} resolved_place_entry;

typedef struct attributed_location
{
	dd_string place;   /* interned */
	dd_string state;   /* interned */
	dd_string country; /* interned */
	uint32_t enclosing_city;
	df_location_attribution attribution;
} attributed_location;

typedef struct attributed_cell_entry
{
	df_attribution_cell cell;
	attributed_location loc;
} attributed_cell_entry;

typedef struct copy_group_entry
{
	dd_string folder; /* interned */
	df_hash groups;   /* uint64_t group_id -> 1 */
} copy_group_entry;

static dd_string make_file_path_str(dd_string folder_name, dd_string file_name, dd_slice_u8 out)
{
	txt_str_out b = txt_str_out_make((dd_slice_u8){out.p, out.len > 0 ? out.len - 1 : 0});
	txt_str_out_add(&b, folder_name);
	if (folder_name.len > 0 && !is_path_sep(folder_name.p[folder_name.len - 1]))
	{
		txt_str_out_byte(&b, windows_path_semantics() ? (uint8_t)'\\' : (uint8_t)'/');
	}
	txt_str_out_add(&b, file_name);
	return df_text_copy(out, txt_str_out_text(&b));
}

static dd_status init_on_this_day_relation(df_search_matcher* self)
{
	const int64_t taken = self->search.related.metadata_created;
	if (taken <= 0)
	{
		return DD_OK;
	}

	const txt_day day = date_to_day_i64(taken);
	const df_on_this_day_exclusions* ex = df_current_on_this_day_exclusions();
	df_search otd_search;
	const dd_status st = df_on_this_day_search(day.month, day.day, ex, &otd_search);
	if (ex != NULL)
	{
		df_shared_release(&ex->shared);
	}
	if (st != DD_OK)
	{
		return st;
	}

	df_search_matcher* sub = (df_search_matcher*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_search_matcher));
	if (sub == NULL)
	{
		return DD_NO_MEMORY;
	}
	const dd_status mst = df_search_matcher_init(sub, &otd_search, self->now_days, self->locations, self->face_roster);
	if (mst != DD_OK)
	{
		df_alloc()->free(df_alloc()->ctx, sub, sizeof(df_search_matcher));
		return mst;
	}

	self->on_this_day_matcher = sub;
	self->on_this_day_month = day.month;
	self->on_this_day_day = day.day;
	self->on_this_day_year = day.year;
	self->on_this_day_seconds_into_day = (taken % (int64_t)TXT_DATE_INTERVALS_PER_DAY) /
	                                     (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
	return DD_OK;
}

dd_status df_search_matcher_init(df_search_matcher* self, const df_search* s, uint32_t now_days,
                                 df_location_cache* locations, const df_roster* roster)
{
	memset(self, 0, sizeof *self);
	self->search = *s;
	self->required_presence = df_search_calc_required_presence(s);
	self->now_days = now_days != 0 ? now_days : date_to_days_i64(sys_utc_now());
	self->locations = locations;
	df_array_init(&self->drive_labels, sizeof(df_drive_label));
	df_array_init(&self->resolved_centres, sizeof(resolved_place_entry));
	df_array_init(&self->attributed, sizeof(attributed_cell_entry));
	df_gps_search_names_init(&self->gps_names);
	self->face_people = df_faces_active_overview();
	self->face_roster = roster != NULL ? df_roster_retain(roster) : NULL;
	df_array_init(&self->copy_groups, sizeof(copy_group_entry));
	self->has_terms = df_search_has_terms(s);
	self->need_metadata = df_search_needs_metadata(s);
	self->can_match_folder = df_search_can_match_folder(s);
	self->has_related = df_search_has_related(s);

	if (df_search_has_volume_term(s))
	{
		(void)df_labelled_drives(&self->drive_labels);
	}
	if (locations != NULL && df_search_has_named_location(s))
	{
		df_search_matcher_resolve_location_centres(self);
	}
	if (self->has_related)
	{
		const dd_status st = init_on_this_day_relation(self);
		if (st != DD_OK)
		{
			df_search_matcher_free(self);
			return st;
		}
	}
	return DD_OK;
}

void df_search_matcher_free(df_search_matcher* self)
{
	if (self->on_this_day_matcher != NULL)
	{
		df_search_matcher_free(self->on_this_day_matcher);
		df_alloc()->free(df_alloc()->ctx, self->on_this_day_matcher, sizeof(df_search_matcher));
		self->on_this_day_matcher = NULL;
	}
	for (size_t i = 0; i < self->copy_groups.count; ++i)
	{
		copy_group_entry* e = (copy_group_entry*)df_array_at(&self->copy_groups, i);
		df_hash_free(&e->groups);
	}
	df_array_free(&self->copy_groups);
	df_array_free(&self->drive_labels);
	df_array_free(&self->resolved_centres);
	df_array_free(&self->attributed);
	df_gps_search_names_free(&self->gps_names);
	if (self->face_people != NULL)
	{
		df_shared_release((const df_shared*)self->face_people);
		self->face_people = NULL;
	}
	if (self->face_roster != NULL)
	{
		df_shared_release((const df_shared*)self->face_roster);
		self->face_roster = NULL;
	}
}

void df_search_matcher_resolve_location_centres(df_search_matcher* self)
{
	if (self->locations == NULL)
	{
		return;
	}
	for (size_t i = 0; i < self->search.term_count; ++i)
	{
		const df_search_term* t = &self->search.terms[i];
		if (t->type != DF_SEARCH_TERM_LOCATION || df_gps_is_valid(t->coord_val) || t->text.len == 0)
		{
			continue;
		}
		bool exists = false;
		for (size_t j = 0; j < self->resolved_centres.count; ++j)
		{
			const resolved_place_entry* e = (const resolved_place_entry*)df_array_at(&self->resolved_centres, j);
			if (txt_icmp(e->name, t->text) == 0)
			{
				exists = true;
				break;
			}
		}
		if (exists)
		{
			continue;
		}
		const df_location resolved = df_location_cache_find_by_name(self->locations, t->text);
		if (df_gps_is_valid(resolved.position))
		{
			resolved_place_entry* slot = (resolved_place_entry*)df_array_push(&self->resolved_centres);
			if (slot != NULL)
			{
				slot->name = t->text;
				slot->position = resolved.position;
				slot->id = resolved.id;
			}
		}
	}
}

dd_status df_search_matcher_copy_groups(df_search_matcher* self, dd_string folder, dd_view_u32 groups)
{
	copy_group_entry* entry = NULL;
	for (size_t i = 0; i < self->copy_groups.count; ++i)
	{
		copy_group_entry* e = (copy_group_entry*)df_array_at(&self->copy_groups, i);
		if (txt_icmp(e->folder, folder) == 0)
		{
			entry = e;
			df_hash_clear(&entry->groups);
			break;
		}
	}
	if (entry == NULL)
	{
		entry = (copy_group_entry*)df_array_push(&self->copy_groups);
		if (entry == NULL)
		{
			return DD_NO_MEMORY;
		}
		entry->folder = df_intern(folder);
		df_hash_init(&entry->groups);
	}
	for (size_t i = 0; i < groups.len; ++i)
	{
		if (groups.p[i] != 0)
		{
			const dd_status st = df_hash_put(&entry->groups, (uint64_t)groups.p[i], 1);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	return DD_OK;
}

df_gps df_search_matcher_resolved_centre(const df_search_matcher* self, dd_string name)
{
	for (size_t i = 0; i < self->resolved_centres.count; ++i)
	{
		const resolved_place_entry* e = (const resolved_place_entry*)df_array_at(&self->resolved_centres, i);
		if (txt_icmp(e->name, name) == 0)
		{
			return e->position;
		}
	}
	return df_gps_empty();
}

uint32_t df_search_matcher_resolved_place_id(const df_search_matcher* self, dd_string name)
{
	for (size_t i = 0; i < self->resolved_centres.count; ++i)
	{
		const resolved_place_entry* e = (const resolved_place_entry*)df_array_at(&self->resolved_centres, i);
		if (txt_icmp(e->name, name) == 0)
		{
			return e->id;
		}
	}
	return 0;
}

static attributed_location matcher_attributed(df_search_matcher* self, df_gps coord)
{
	const df_attribution_cell cell = df_attribution_cell_from_gps(coord);
	for (size_t i = 0; i < self->attributed.count; ++i)
	{
		const attributed_cell_entry* e = (const attributed_cell_entry*)df_array_at(&self->attributed, i);
		if (df_attribution_cell_cmp(e->cell, cell) == 0)
		{
			return e->loc;
		}
	}

	df_country_loc country = {0};
	const df_located_place resolved = df_location_cache_find_attributed(self->locations, coord.latitude,
	                                                                    coord.longitude, &country);

	attributed_location result;
	memset(&result, 0, sizeof result);
	result.place = resolved.place.place;
	result.state = resolved.place.state;
	result.country = country.name.len > 0 ? country.name : resolved.place.country;
	result.attribution = resolved.attribution;
	if (resolved.attribution == DF_LOCATION_ATTR_AT)
	{
		result.enclosing_city = df_location_enclosing_city(&resolved.place);
	}

	if (df_location_cache_is_index_loaded(self->locations))
	{
		attributed_cell_entry* slot = (attributed_cell_entry*)df_array_push(&self->attributed);
		if (slot != NULL)
		{
			slot->cell = cell;
			slot->loc = result;
		}
	}

	return result;
}

bool df_search_matcher_can_contain(const df_search_matcher* self, df_search_presence_mask available_presence)
{
	return df_presence_contains_required(available_presence, self->required_presence);
}

dd_string df_search_matcher_canonical_person(const df_search_matcher* self, dd_string name)
{
	if (self->face_roster != NULL)
	{
		return df_roster_canonical_name(self->face_roster, name);
	}
	if (self->face_people != NULL)
	{
		const df_roster* r = self->face_people->roster;
		if (r != NULL)
		{
			return df_roster_canonical_name(r, name);
		}
	}
	return name;
}

bool df_search_matcher_file_name_allowed(const df_search_matcher* self, dd_string folder, dd_string file,
                                         dd_string person)
{
	if (self->face_people == NULL)
	{
		return true;
	}
	char pbuf[DF_PATH_CAP];
	const dd_string path = make_file_path_str(folder, file, dd_slice_of(pbuf, sizeof pbuf));
	return !df_overview_file_name_contradicted(self->face_people, path, person);
}

static dd_string matching_person(const df_search_matcher* self, dd_string folder, dd_string file,
                                 const df_item_metadata* md, const df_search_term* term)
{
	const bool any = term->type == DF_SEARCH_TERM_HAS_TYPE;
	if (md != NULL && df_interned_text(md->people).len > 0)
	{
		dd_string stack_parts[64];
		dd_string* heap_parts = NULL;
		dd_string* parts = stack_parts;
		size_t count = 0;
		dd_status st = txt_str_split(df_interned_text(md->people), true, txt_str_is_separator,
		                             dd_slice_string_make(stack_parts, 64), &count);
		if (st == DD_TOO_SMALL && count > 0)
		{
			heap_parts = (dd_string*)dd_alloc(df_alloc(), count * sizeof(dd_string));
			if (heap_parts != NULL)
			{
				parts = heap_parts;
				st = txt_str_split(df_interned_text(md->people), true, txt_str_is_separator,
				                   dd_slice_string_make(heap_parts, count), &count);
			}
		}
		dd_string found = df_string_empty();
		if (st == DD_OK)
		{
			for (size_t i = 0; i < count; ++i)
			{
				const dd_string raw = txt_str_trim(parts[i]);
				const dd_string name = df_search_matcher_canonical_person(self, raw);
				if (name.len > 0 && (any || df_term_names_person(term, name)) &&
				    df_search_matcher_file_name_allowed(self, folder, file, raw))
				{
					found = df_intern(name);
					break;
				}
			}
		}
		if (heap_parts != NULL)
		{
			dd_free(df_alloc(), heap_parts, count * sizeof(dd_string));
		}
		if (found.len > 0)
		{
			return found;
		}
	}

	if (self->face_people != NULL)
	{
		char pbuf[DF_PATH_CAP];
		const dd_string path = make_file_path_str(folder, file, dd_slice_of(pbuf, sizeof pbuf));
		const df_picture_people people = df_overview_find_picture_people(self->face_people, path);
		if (people.count > 0)
		{
			for (size_t i = 0; i < people.count; ++i)
			{
				const df_picture_person* pp = &people.p[i];
				if ((any || term->confirmed_person) && !pp->confirmed)
				{
					continue;
				}
				const df_face_person* fp = (const df_face_person*)df_array_at(&self->face_people->people, pp->person);
				if (any || df_term_names_person(term, fp->name))
				{
					return df_intern(fp->name);
				}
			}
		}
	}

	return df_string_empty();
}

void df_search_matcher_for_each_face_named(const df_search_matcher* self, const df_search_term* term,
                                           const df_cancel* cancel, uint32_t generation, df_face_found_fn* found,
                                           void* ctx)
{
	if (self->face_people == NULL || self->face_people->picture_people.count == 0 ||
	    self->face_people->people.count == 0)
	{
		return;
	}

	df_array wanted;
	df_array_init(&wanted, sizeof(uint8_t));
	if (df_array_reserve(&wanted, self->face_people->people.count) != DD_OK)
	{
		df_array_free(&wanted);
		return;
	}
	bool any_wanted = false;
	for (size_t i = 0; i < self->face_people->people.count; ++i)
	{
		const df_face_person* fp = (const df_face_person*)df_array_at(&self->face_people->people, i);
		const uint8_t w = (fp->name.len > 0 && df_term_names_person(term, fp->name)) ? 1 : 0;
		if (w != 0)
		{
			any_wanted = true;
		}
		uint8_t* slot = (uint8_t*)df_array_push(&wanted);
		if (slot != NULL)
		{
			*slot = w;
		}
	}
	if (!any_wanted)
	{
		df_array_free(&wanted);
		return;
	}

	const uint8_t* wanted_bits = (const uint8_t*)wanted.p;
	for (size_t i = 0; i < self->face_people->picture_people.count; ++i)
	{
		if (cancel != NULL && df_cancelled(cancel, generation))
		{
			break;
		}
		const df_picture_people_entry* entry = (const df_picture_people_entry*)
			df_array_at(&self->face_people->picture_people, i);
		const df_picture_people people = df_overview_picture_people_at(self->face_people, i);
		for (size_t j = 0; j < people.count; ++j)
		{
			const df_picture_person* pp = &people.p[j];
			if (pp->person < wanted.count && wanted_bits[pp->person] != 0 && (!term->confirmed_person || pp->confirmed))
			{
				found(ctx, df_interned_text(entry->path));
				break;
			}
		}
	}

	df_array_free(&wanted);
}

bool df_search_matcher_text_term_matches_folder(const df_search_matcher* self, const df_search_term* term,
                                                dd_string folder_name)
{
	return self->can_match_folder && str_contains_ascii(term->text, "**") && txt_wildcard_icmp(folder_name, term->text);
}

bool df_search_matcher_leaves_out_tree(const df_search_matcher* self, dd_string folder_name)
{
	for (size_t i = 0; i < self->search.term_count; ++i)
	{
		const df_search_term* t = &self->search.terms[i];
		if (t->modifiers.logical_op == DF_SEARCH_BOOL_OR || t->modifiers.begin_group != 0 ||
		    t->modifiers.end_group != 0)
		{
			return false;
		}
	}
	for (size_t i = 0; i < self->search.term_count; ++i)
	{
		const df_search_term* t = &self->search.terms[i];
		if (t->type == DF_SEARCH_TERM_FOLDER && !t->modifiers.positive && t->folder_val.recursive &&
		    !df_item_selector_has_wildcard(&t->folder_val) && folder_contains_str(t->folder_val.folder, folder_name))
		{
			return true;
		}
	}
	return false;
}

bool df_search_matcher_date_key_matches(const df_search_matcher* self, const df_search_term* term, int64_t key)
{
	return is_date_match_key(&term->date_val, key, &term->modifiers, self->now_days);
}

df_search_result df_search_matcher_match_term(df_search_matcher* self, dd_string folder_name, const df_index_file* file,
                                              const df_search_term* term)
{
	const df_item_metadata* md = file->has_metadata ? &file->metadata : NULL;
	return df_search_matcher_match_term_md(self, folder_name, file, md, term);
}

df_search_result df_search_matcher_match_term_md(df_search_matcher* self, dd_string folder_name,
                                                 const df_index_file* file, const df_item_metadata* md,
                                                 const df_search_term* term)
{
	df_search_result result = df_search_result_none();

	if (term->type == DF_SEARCH_TERM_MEDIA_TYPE)
	{
		const bool match_fg = file->ft != NULL && term->fg_val == file->ft->group;
		if (match_fg == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FILE_GROUP;
		}
	}
	else if (term->type == DF_SEARCH_TERM_EXTENSION)
	{
		const size_t ext_pos = str_find_ext(df_interned_text(file->name));
		const dd_string ext = str_from(df_interned_text(file->name), ext_pos);
		if (eq_ext(term->text, ext) == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_EXT;
		}
	}
	else if (term->type == DF_SEARCH_TERM_VOLUME)
	{
		const df_drive_label_view labels = {(const df_drive_label*)self->drive_labels.p, self->drive_labels.count};
		if (df_match_volume_label(folder_name, labels, term) == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_VOLUME;
		}
	}
	else if (term->type == DF_SEARCH_TERM_FOLDER)
	{
		if (df_folder_term_holds(term, folder_name, df_interned_text(file->name)) == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FOLDER;
		}
	}
	else if (term->type == DF_SEARCH_TERM_AREA)
	{
		const df_map_location_area area = {
			.cell = term->location_cell,
			.cell_span = term->location_cell_span,
		};
		const bool match_area = term->location_cell_span > 0 && md != NULL && df_item_metadata_has_gps(md) &&
		                        df_map_location_area_contains(&area, df_location_heat_map_calc_loc(md->coordinate));
		if (match_area == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_LOCATION;
		}
	}
	else if (term->type == DF_SEARCH_TERM_HAS_LOCATION)
	{
		const bool has_loc = md != NULL &&
		                     (df_gps_is_valid(md->coordinate) || df_interned_text(md->location_place).len > 0 ||
		                      df_interned_text(md->location_state).len > 0 ||
		                      df_interned_text(md->location_country).len > 0);
		if (has_loc == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_LOCATION;
		}
	}
	else if (term->type == DF_SEARCH_TERM_LOCATION)
	{
		bool match_loc = false;
		if (df_gps_is_valid(term->coord_val))
		{
			match_loc = md != NULL && df_item_metadata_has_gps(md) &&
			            df_gps_distance_km(term->coord_val, md->coordinate) <= term->float_val;
		}
		else if (term->float_val > 0.0)
		{
			const df_gps centre = df_search_matcher_resolved_centre(self, term->text);
			match_loc = df_gps_is_valid(centre) && md != NULL && df_item_metadata_has_gps(md) &&
			            df_gps_distance_km(centre, md->coordinate) <= term->float_val;
		}
		else if (md != NULL)
		{
			dd_string place = df_interned_text(md->location_place);
			dd_string state = df_interned_text(md->location_state);
			dd_string country_name = df_interned_text(md->location_country);

			if (self->locations != NULL && df_gps_is_valid(md->coordinate) &&
			    (place.len == 0 || state.len == 0 || country_name.len == 0))
			{
				const attributed_location resolved = matcher_attributed(self, md->coordinate);
				if (place.len == 0) place = resolved.place;
				if (state.len == 0) state = resolved.state;
				if (country_name.len == 0) country_name = resolved.country;
			}

			switch (term->level)
			{
			case DF_LOCATION_LEVEL_PLACE: match_loc = place.len > 0 && txt_icmp(term->text, place) == 0; break;
			case DF_LOCATION_LEVEL_STATE: match_loc = state.len > 0 && txt_icmp(term->text, state) == 0; break;
			case DF_LOCATION_LEVEL_COUNTRY:
				match_loc = country_name.len > 0 && txt_icmp(term->text, country_name) == 0;
				break;
			case DF_LOCATION_LEVEL_ANY:
				match_loc = matches_qualified_name(term->text, place, state, country_name);
				break;
			}

			if (!match_loc && self->locations != NULL && term->level != DF_LOCATION_LEVEL_STATE &&
			    term->level != DF_LOCATION_LEVEL_COUNTRY)
			{
				const uint32_t wanted = df_search_matcher_resolved_place_id(self, term->text);
				if (wanted != 0)
				{
					match_loc = (df_item_metadata_has_gps(md) &&
					             matcher_attributed(self, md->coordinate).enclosing_city == wanted) ||
					            df_gps_search_names_parent_of(&self->gps_names, self->locations,
					                                          df_interned_text(md->location_place),
					                                          df_interned_text(md->location_state),
					                                          df_interned_text(md->location_country)) == wanted;
				}
			}
		}

		if (match_loc == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_LOCATION;
		}
	}
	else if (term->type == DF_SEARCH_TERM_DUPLICATE)
	{
		bool has_dups = file->duplicates.count > 1;
		if (term->text.len > 0)
		{
			bool found_group = false;
			for (size_t i = 0; i < self->copy_groups.count; ++i)
			{
				const copy_group_entry* e = (const copy_group_entry*)df_array_at(&self->copy_groups, i);
				if (txt_icmp(e->folder, term->text) == 0)
				{
					found_group = file->duplicates.group != 0 &&
					              df_hash_get(&e->groups, (uint64_t)file->duplicates.group, NULL);
					break;
				}
			}
			has_dups = has_dups && found_group;
		}
		if (has_dups == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_SIMILAR;
		}
	}
	else if (term->type == DF_SEARCH_TERM_REMOTE)
	{
		const bool is_remote = self->locations != NULL && md != NULL && df_gps_is_valid(md->coordinate) &&
		                       df_interned_text(md->location_place).len == 0 &&
		                       df_interned_text(md->location_state).len == 0 &&
		                       matcher_attributed(self, md->coordinate).attribution == DF_LOCATION_ATTR_REMOTE;
		if (is_remote == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_LOCATION;
		}
	}
	else if (term->type == DF_SEARCH_TERM_PANORAMA)
	{
		const bool is_pano = md != NULL && df_item_metadata_is_panorama(md);
		if (is_pano == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FLAG;
		}
	}
	else if (term->type == DF_SEARCH_TERM_FILM || term->type == DF_SEARCH_TERM_EPISODE)
	{
		const df_media_kind wanted = term->type == DF_SEARCH_TERM_FILM ? DF_MEDIA_KIND_FILM : DF_MEDIA_KIND_EPISODE;
		const bool is_kind = md != NULL && md->kind == wanted;
		if (is_kind == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FLAG;
		}
	}
	else if (term->type == DF_SEARCH_TERM_IN_PROGRESS)
	{
		const bool started = md != NULL && df_item_metadata_is_in_progress(md);
		if (started == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FLAG;
		}
	}
	else if (term->type == DF_SEARCH_TERM_FEATURE)
	{
		const bool is_feat = df_has_feature(df_search_term_feature(term), file->ft, md);
		if (is_feat == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FLAG;
		}
	}
	else if (term->type == DF_SEARCH_TERM_FACE_FOUND || term->type == DF_SEARCH_TERM_FACE)
	{
		char pbuf[DF_PATH_CAP];
		const dd_string path = make_file_path_str(folder_name, df_interned_text(file->name),
		                                          dd_slice_of(pbuf, sizeof pbuf));
		bool found = false;
		if (term->type == DF_SEARCH_TERM_FACE_FOUND)
		{
			found = df_faces_has_found_faces(path);
		}
		else
		{
			const df_face_picture_set* set = df_faces_pictures_like(term->text);
			if (set != NULL)
			{
				found = df_face_picture_set_contains(set, path);
				df_face_picture_set_release(set);
			}
		}
		if (found == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FLAG;
		}
	}
	else if (term->type == DF_SEARCH_TERM_TEXT)
	{
		const bool match_folder = df_search_matcher_text_term_matches_folder(self, term, folder_name);
		if (!term->modifiers.positive)
		{
			if (match_folder || df_text_term_contains(term, folder_name))
			{
				return result;
			}
		}

		if (term->modifiers.positive && match_folder)
		{
			result.type = DF_SEARCH_RESULT_MATCH_FOLDER;
			result.text = df_intern(folder_name);
		}
		else
		{
			df_search_result match_text = compare_text(term, file, md);

			if (!df_search_result_is_match(&match_text))
			{
				const dd_string name = matching_person(self, folder_name, df_interned_text(file->name), md, term);
				if (name.len > 0)
				{
					match_text = df_search_result_make(DF_SEARCH_RESULT_MATCH_PROP, DF_PROP_PERSON, name);
				}
			}

			if (!df_search_result_is_match(&match_text) && self->locations != NULL && md != NULL &&
			    df_item_metadata_has_gps(md))
			{
				const df_gps_search_names_result names = df_gps_search_names_at(&self->gps_names, self->locations,
				                                                                md->coordinate);
				for (size_t i = 0; i < 5; ++i)
				{
					if (names.items[i].len > 0 && df_text_term_contains(term, names.items[i]))
					{
						match_text = df_search_result_make(DF_SEARCH_RESULT_MATCH_LOCATION, DF_PROP_NONE,
						                                   names.items[i]);
						break;
					}
				}
			}

			if (!df_search_result_is_match(&match_text) && self->locations != NULL && md != NULL)
			{
				const uint32_t id = df_gps_search_names_parent_of(&self->gps_names, self->locations,
				                                                  df_interned_text(md->location_place),
				                                                  df_interned_text(md->location_state),
				                                                  df_interned_text(md->location_country));
				if (id != 0)
				{
					const df_location city = df_location_cache_find_by_id(self->locations, id);
					if (df_text_term_contains(term, city.place))
					{
						match_text = df_search_result_make(DF_SEARCH_RESULT_MATCH_LOCATION, DF_PROP_NONE, city.place);
					}
				}
			}

			if (df_search_result_is_match(&match_text) && term->modifiers.positive)
			{
				result = match_text;
			}
			else if (!df_search_result_is_match(&match_text) && !term->modifiers.positive)
			{
				result.type = DF_SEARCH_RESULT_MATCH_TEXT;
			}
		}
	}
	else if (df_search_term_is_date(term))
	{
		if (is_date_match_file(term, file, md, self->now_days) == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_DATE;
		}
	}
	else if (term->type == DF_SEARCH_TERM_HAS_TYPE)
	{
		if (file->ft != &df_file_type_folder)
		{
			const bool match_has_type = term->key == DF_PROP_PERSON
			                                ? matching_person(self, folder_name, df_interned_text(file->name), md, term)
			                                          .len > 0
			                                : has_type_match(term->key, file, md);
			if (match_has_type == term->modifiers.positive)
			{
				result.type = DF_SEARCH_RESULT_HAS_TYPE;
			}
		}
	}
	else if (term->type == DF_SEARCH_TERM_VALUE)
	{
		compare_result cmp = {0};
		if (term->key == DF_PROP_PERSON)
		{
			const dd_string name = matching_person(self, folder_name, df_interned_text(file->name), md, term);
			if (name.len > 0)
			{
				cmp = (compare_result){true, 0, name};
			}
		}
		else
		{
			cmp = compare_val(term, file, md);
		}
		const bool match_value = modifier_match(cmp, &term->modifiers);
		if (match_value == term->modifiers.positive)
		{
			result.type = DF_SEARCH_RESULT_MATCH_PROP;
			result.key = term->key;
			result.text = cmp.val_matched;
		}
	}

	return result;
}

/* ---- Related matching ---------------------------------------------------------------------------------------- */

static uint8_t next_title_char(dd_string s, size_t* i)
{
	while (*i < s.len && !is_ascii_alnum(s.p[*i]) && s.p[*i] < 0x80)
	{
		++(*i);
	}
	return *i < s.len ? to_ascii_lower(s.p[*i]) : 0;
}

static bool same_title(dd_string a, dd_string b)
{
	size_t i = 0;
	size_t j = 0;
	for (;;)
	{
		const uint8_t ca = next_title_char(a, &i);
		const uint8_t cb = next_title_char(b, &j);
		if (ca != cb) return false;
		if (ca == 0) return true;
		++i;
		++j;
	}
}

static int64_t seconds_into_day(int64_t d)
{
	return (d % (int64_t)TXT_DATE_INTERVALS_PER_DAY) / (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
}

static bool on_this_day_match(df_search_matcher* self, dd_string path, const df_index_file* file,
                              const df_item_metadata* md, df_related_match* out_match)
{
	if (self->on_this_day_matcher == NULL || md == NULL)
	{
		return false;
	}
	const int64_t taken = df_item_metadata_created(md);
	if (taken <= 0)
	{
		return false;
	}
	const txt_day day = date_to_day_i64(taken);
	if (day.month != self->on_this_day_month || day.day != self->on_this_day_day || day.year == self->on_this_day_year)
	{
		return false;
	}
	const df_search_result m = df_search_matcher_match_item(self->on_this_day_matcher, path, file);
	if (!df_search_result_is_match(&m))
	{
		return false;
	}

	const int64_t years_apart = (int64_t)(day.year > self->on_this_day_year ? day.year - self->on_this_day_year
	                                                                        : self->on_this_day_year - day.year);
	const int64_t sid = seconds_into_day(taken);
	const int64_t time_apart = sid > self->on_this_day_seconds_into_day ? sid - self->on_this_day_seconds_into_day
	                                                                    : self->on_this_day_seconds_into_day - sid;
	out_match->axis = DF_RELATED_AXIS_ON_THIS_DAY;
	out_match->distance = years_apart * 24 * 60 * 60 + time_apart;
	return true;
}

bool df_search_matcher_evaluate_related(df_search_matcher* self, dd_string path, const df_index_file* file,
                                        df_related_match* out_match)
{
	const df_related_info* related = &self->search.related;
	if (compare_path_text(path, related->path) == 0)
	{
		out_match->axis = DF_RELATED_AXIS_DUPLICATE;
		out_match->distance = -1;
		return true;
	}

	const int64_t dup_rank = df_dup_match_rank(related, file);
	if (dup_rank >= 0)
	{
		out_match->axis = DF_RELATED_AXIS_DUPLICATE;
		out_match->distance = dup_rank;
		return true;
	}

	if (!file->has_metadata)
	{
		return false;
	}
	const df_item_metadata* md = &file->metadata;
	const df_item_details* details = df_item_details_of(md);

	if (related->kind == DF_MEDIA_KIND_FILM && md->kind == DF_MEDIA_KIND_FILM && related->title.len > 0 &&
	    same_title(df_interned_text(md->title), related->title) &&
	    (related->year == 0 || md->year == 0 || related->year == md->year))
	{
		const bool year_agrees = related->year != 0 && related->year == md->year;
		out_match->axis = DF_RELATED_AXIS_FILM;
		out_match->distance = year_agrees ? 0 : 1;
		return true;
	}

	if (related->album.len > 0 && txt_icmp(df_interned_text(details->album), related->album) == 0)
	{
		const bool artist_agrees = related->album_artist.len == 0 || df_interned_text(details->album_artist).len == 0 ||
		                           txt_icmp(df_interned_text(details->album_artist), related->album_artist) == 0;
		if (artist_agrees)
		{
			const int64_t ordinal = (int64_t)details->disk.x * 1000 + details->track.x;
			const int64_t rel_ord = df_related_info_track_ordinal(related);
			out_match->axis = DF_RELATED_AXIS_ALBUM;
			out_match->distance = ordinal > rel_ord ? ordinal - rel_ord : rel_ord - ordinal;
			return true;
		}
	}

	if (related->show.len > 0 && txt_icmp(df_interned_text(details->show), related->show) == 0)
	{
		const int64_t ordinal = (int64_t)details->season * 100000 + details->episode.x;
		const int64_t rel_ord = df_related_info_episode_ordinal(related);
		out_match->axis = DF_RELATED_AXIS_SERIES;
		out_match->distance = ordinal > rel_ord ? ordinal - rel_ord : rel_ord - ordinal;
		return true;
	}

	const int64_t created = df_item_metadata_created(md);
	if (related->metadata_created > 0 && created > 0)
	{
		const int64_t diff = created > related->metadata_created ? created - related->metadata_created
		                                                         : related->metadata_created - created;
		const int64_t delta = diff / (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
		if (delta <= DF_RELATED_TIME_WINDOW_SECONDS)
		{
			out_match->axis = DF_RELATED_AXIS_TIME;
			out_match->distance = delta;
			return true;
		}
	}

	if (on_this_day_match(self, path, file, md, out_match))
	{
		return true;
	}

	if (df_gps_is_valid(related->gps) && df_gps_is_valid(md->coordinate))
	{
		const double km = df_gps_distance_km(related->gps, md->coordinate);
		if (km <= DF_RELATED_LOCATION_WINDOW_KM)
		{
			out_match->axis = DF_RELATED_AXIS_LOCATION;
			out_match->distance = (int64_t)(km * 1000.0);
			return true;
		}
	}

	return false;
}

df_search_result df_search_matcher_match_item(df_search_matcher* self, dd_string path, const df_index_file* file)
{
	const dd_string folder = sys_path_folder(path);

	if (self->has_related)
	{
		df_related_match related;
		if (!df_search_matcher_evaluate_related(self, path, file, &related))
		{
			return df_search_result_none();
		}
		if (self->search.term_count > 0)
		{
			if (!df_search_matcher_can_contain(self, file->search_presence))
			{
				return df_search_result_none();
			}
			const df_search_result m = df_search_matcher_match_all_terms(self, folder, file);
			if (!df_search_result_is_match(&m))
			{
				return df_search_result_none();
			}
		}
		df_search_result result = df_search_result_none();
		result.type = df_related_result_type(related.axis);
		result.distance = (int32_t)related.distance;
		return result;
	}

	df_search_result result = df_search_result_none();
	if (df_search_has_selector(&self->search) && self->search.term_count == 0)
	{
		result.type = DF_SEARCH_RESULT_MATCH_FOLDER;
	}
	if (self->search.term_count == 0)
	{
		return result;
	}
	if (!df_search_matcher_can_contain(self, file->search_presence))
	{
		return df_search_result_none();
	}
	return df_search_matcher_match_all_terms(self, folder, file);
}

typedef struct bool_combine_ctx
{
	df_search_matcher* matcher;
	dd_string folder_name;
	const df_index_file* file;
	const df_item_metadata* md;
} bool_combine_ctx;

static void bool_leaf(void* ctx, const df_search_term* term, void* out_value)
{
	bool_combine_ctx* c = (bool_combine_ctx*)ctx;
	const df_search_result r = df_search_matcher_match_term_md(c->matcher, c->folder_name, c->file, c->md, term);
	*(bool*)out_value = df_search_result_is_match(&r);
}

static void bool_and_into(void* ctx, void* state, const void* value)
{
	(void)ctx;
	*(bool*)state = (*(bool*)state) && (*(const bool*)value);
}

static void bool_or_into(void* ctx, void* state, const void* value)
{
	(void)ctx;
	*(bool*)state = (*(bool*)state) || (*(const bool*)value);
}

static void bool_identity(void* ctx, void* out_value)
{
	(void)ctx;
	*(bool*)out_value = true;
}

df_search_result df_search_matcher_match_all_terms(df_search_matcher* self, dd_string folder_name,
                                                   const df_index_file* file)
{
	const df_item_metadata* md = file->has_metadata ? &file->metadata : NULL;
	return df_search_matcher_match_all_terms_md(self, folder_name, file, md);
}

df_search_result df_search_matcher_match_all_terms_md(df_search_matcher* self, dd_string folder_name,
                                                      const df_index_file* file, const df_item_metadata* md)
{
	if (self->search.term_count == 0)
	{
		return df_search_result_make(DF_SEARCH_RESULT_MATCH_MULTIPLE, DF_PROP_NONE, df_string_empty());
	}
	if (self->search.term_count == 1)
	{
		return df_search_matcher_match_term_md(self, folder_name, file, md, &self->search.terms[0]);
	}

	bool_combine_ctx ctx = {self, folder_name, file, md};
	const df_combine_ops ops = {
		.leaf = bool_leaf,
		.and_into = bool_and_into,
		.or_into = bool_or_into,
		.identity = bool_identity,
		.init_empty = NULL,
		.free_value = NULL,
		.move_value = NULL,
		.value_size = sizeof(bool),
		.ctx = &ctx,
	};
	bool matched = false;
	(void)df_combine_search_terms(self->search.terms, self->search.term_count, &ops, &matched);
	return df_search_result_make(matched ? DF_SEARCH_RESULT_MATCH_MULTIPLE : DF_SEARCH_RESULT_NO_MATCH, DF_PROP_NONE,
	                             df_string_empty());
}

df_search_result df_search_matcher_match_folder(df_search_matcher* self, dd_string folder_name, dd_string name)
{
	if (self->has_related)
	{
		return df_search_result_none();
	}
	df_index_file file;
	memset(&file, 0, sizeof file);
	file.name = df_interned_of(name);
	file.ft = &df_file_type_folder;
	return df_search_matcher_match_all_terms(self, folder_name, &file);
}

/* ---- Face spans found in video ------------------------------------------------------------------------------- */

static int32_t cmp_time_span(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_faces_time_span* sa = (const df_faces_time_span*)a;
	const df_faces_time_span* sb = (const df_faces_time_span*)b;
	if (sa->start != sb->start)
	{
		return sa->start < sb->start ? -1 : 1;
	}
	return 0;
}

dd_status df_face_spans_found(const df_search* search, dd_string path, df_array* out_spans)
{
	df_array_clear(out_spans);
	const df_overview* o = df_faces_active_overview();
	if (o == NULL)
	{
		return DD_OK;
	}
	const df_face_store* store = o->store;
	uint32_t r = 0;
	if (store == NULL || !df_face_store_find(store, path, &r))
	{
		df_overview_release(o);
		return DD_OK;
	}

	const df_picture_run* run = df_face_store_run(store, r);
	if (run == NULL || !run->video || run->count == 0)
	{
		df_overview_release(o);
		return DD_OK;
	}

	df_array found;
	df_array_init(&found, sizeof(uint8_t));
	if (df_array_reserve(&found, run->count) != DD_OK)
	{
		df_array_free(&found);
		df_overview_release(o);
		return DD_NO_MEMORY;
	}
	for (uint32_t i = 0; i < run->count; ++i)
	{
		uint8_t* slot = (uint8_t*)df_array_push(&found);
		*slot = 0;
	}
	uint8_t* found_bits = (uint8_t*)found.p;

	for (size_t ti = 0; ti < search->term_count; ++ti)
	{
		const df_search_term* term = &search->terms[ti];
		if (!term->modifiers.positive)
		{
			continue;
		}
		if (term->type == DF_SEARCH_TERM_FACE_FOUND)
		{
			for (uint32_t i = 0; i < run->count; ++i)
			{
				if (!df_overview_is_not_a_face(o, run->first + i))
				{
					found_bits[i] = 1;
				}
			}
		}
		else if (term->type == DF_SEARCH_TERM_FACE)
		{
			df_face_term named;
			if (df_faces_parse_face_term(term->text, &named))
			{
				df_array likes;
				df_array_init(&likes, sizeof(uint32_t));
				if (df_faces_named(store, &named, &likes) == DD_OK)
				{
					const float sim_thresh = df_faces_defaults()->similar;
					for (size_t li = 0; li < likes.count; ++li)
					{
						const uint32_t like = *(const uint32_t*)df_array_at(&likes, li);
						for (uint32_t i = 0; i < run->count; ++i)
						{
							const df_face_entry* entry = df_face_store_entry(store, run->first + i);
							if (entry->has_hash && df_faces_similarity_at(store, like, run->first + i) >= sim_thresh)
							{
								found_bits[i] = 1;
							}
						}
					}
				}
				df_array_free(&likes);
			}
		}
		else if (term->type == DF_SEARCH_TERM_TEXT || term->key == DF_PROP_PERSON)
		{
			const bool any = term->type == DF_SEARCH_TERM_HAS_TYPE;
			if (term->type != DF_SEARCH_TERM_TEXT && term->type != DF_SEARCH_TERM_VALUE && !any)
			{
				continue;
			}
			for (uint32_t i = 0; i < run->count; ++i)
			{
				const uint32_t face = run->first + i;
				const df_face_membership* m = df_overview_find_membership(o, face);
				if (m == NULL)
				{
					continue;
				}
				const df_face_person* fp = (const df_face_person*)df_array_at(&o->people, m->person);
				const dd_string pname = fp->name;
				if (pname.len == 0)
				{
					continue;
				}
				if ((any || term->confirmed_person) && !m->confirmed)
				{
					continue;
				}
				if (any || df_term_names_person(term, pname))
				{
					found_bits[i] = 1;
				}
			}
		}
	}

	df_array seen_lists;
	df_array_init(&seen_lists, sizeof(df_array));
	dd_status sst = df_face_store_seen(store, r, &seen_lists);
	df_array spans;
	df_array_init(&spans, sizeof(df_faces_time_span));
	if (sst == DD_OK)
	{
		for (uint32_t i = 0; i < run->count && i < seen_lists.count; ++i)
		{
			if (found_bits[i] != 0)
			{
				const df_array* sl = (const df_array*)df_array_at(&seen_lists, i);
				if (sl->count > 0)
				{
					const dd_status st = df_array_append(&spans, (dd_view_u8){(const uint8_t*)sl->p,
					                                                          sl->count * sizeof(df_faces_time_span)});
					if (st != DD_OK)
					{
						sst = st;
						break;
					}
				}
			}
		}
	}
	for (size_t i = 0; i < seen_lists.count; ++i)
	{
		df_array_free((df_array*)df_array_at(&seen_lists, i));
	}
	df_array_free(&seen_lists);

	if (sst == DD_OK)
	{
		sst = df_array_sort(&spans, cmp_time_span, NULL);
	}
	if (sst == DD_OK)
	{
		for (size_t i = 0; i < spans.count; ++i)
		{
			const df_faces_time_span* s = (const df_faces_time_span*)df_array_at(&spans, i);
			df_faces_time_span* last = (df_faces_time_span*)df_array_last(out_spans);
			if (last != NULL && s->start <= last->end)
			{
				if (s->end > last->end)
				{
					last->end = s->end;
				}
			}
			else
			{
				df_faces_time_span* slot = (df_faces_time_span*)df_array_push(out_spans);
				if (slot == NULL)
				{
					df_array_free(&spans);
					df_array_free(&found);
					df_overview_release(o);
					return DD_NO_MEMORY;
				}
				*slot = *s;
			}
		}
	}

	df_array_free(&spans);
	df_array_free(&found);
	df_overview_release(o);
	return sst;
}
