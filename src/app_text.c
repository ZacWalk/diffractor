// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Localization and internationalization support. Loads language files (PO format),
// publishes immutable translation tables for lock-free worker reads, and provides text formatting,
// plural selection, language names, genre lists, and media track label formatting.

#include "app_text.h"

#include "av_format.h"
#include "av_subtitle.h"
#include "model_property.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/locale.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui/messages.h"

#include <stdio.h>

/* ---- Published immutable table ------------------------------------------------------------------------------- */

typedef int32_t (*df_plural_rule_fn)(int64_t n);

typedef struct published_text_table
{
	/* The table this one replaced. Readers take no lock, so a replaced table is kept for the process. */
	const struct published_text_table* previous;
	dd_string texts[DF_TEXT_COUNT];
	dd_string plural_one[DF_PLURAL_COUNT];
	dd_string plural_other[DF_PLURAL_COUNT];
	dd_string plural_extra[DF_PLURAL_COUNT][DF_PO_EXTRA_FORMS_MAX];
	size_t plural_extra_count[DF_PLURAL_COUNT];
	df_plural_rule_fn plural_rule;
	txt_words words;      /* libdesktop's month names and booleans, translated where the catalog has them */
	ui_messages messages; /* libdesktop's key names and built-in edit command labels */
} published_text_table;

static const ui_messages english_ui_messages = {
	.keyboard_alt = DD_STR("alt"),
	.keyboard_meta = DD_STR("cmd"),
	.keyboard_backspace = DD_STR("backspace"),
	.keyboard_control = DD_STR("ctrl"),
	.keyboard_del = DD_STR("del"),
	.keyboard_down = DD_STR("down"),
	.keyboard_end = DD_STR("end"),
	.keyboard_enter = DD_STR("enter"),
	.keyboard_escape = DD_STR("escape"),
	.keyboard_f1 = DD_STR("F1"),
	.keyboard_f2 = DD_STR("F2"),
	.keyboard_f3 = DD_STR("F3"),
	.keyboard_f4 = DD_STR("F4"),
	.keyboard_f5 = DD_STR("F5"),
	.keyboard_f6 = DD_STR("F6"),
	.keyboard_f7 = DD_STR("F7"),
	.keyboard_f8 = DD_STR("F8"),
	.keyboard_f9 = DD_STR("F9"),
	.keyboard_f10 = DD_STR("F10"),
	.keyboard_f11 = DD_STR("F11"),
	.keyboard_f12 = DD_STR("F12"),
	.keyboard_home = DD_STR("home"),
	.keyboard_insert = DD_STR("insert"),
	.keyboard_left = DD_STR("left"),
	.keyboard_next = DD_STR("page-down"),
	.keyboard_oem_4 = DD_STR("["),
	.keyboard_oem_6 = DD_STR("]"),
	.keyboard_oem_minus = DD_STR("-"),
	.keyboard_oem_plus = DD_STR("+"),
	.keyboard_prior = DD_STR("page-up"),
	.keyboard_right = DD_STR("right"),
	.keyboard_shift = DD_STR("shift"),
	.keyboard_space = DD_STR("space"),
	.keyboard_tab = DD_STR("tab"),
	.keyboard_up = DD_STR("up"),
	.menu_undo = DD_STR("Undo"),
	.menu_cut = DD_STR("Cut"),
	.menu_copy = DD_STR("Copy"),
	.menu_paste = DD_STR("Paste"),
	.menu_delete = DD_STR("Delete"),
	.menu_select_all = DD_STR("Select All"),
};

typedef struct df_app_text_state
{
	uintptr_t published_ptr; /* published_text_table*, read/written atomically */
	dd_string ui_table[DF_TEXT_COUNT];
	bool ui_table_ready;
	char current_language[64];
	size_t current_language_len;
	df_array languages; /* interned codes in menu order */
	sys_mutex map_lock;
	bool map_ready;
	df_hash english_to_id;       /* hash(english) -> packed (kind << 32) | id */
	uint32_t wastebasket_cached; /* 0 = unset, 1 = recycle bin, 2 = trash */
} df_app_text_state;

static df_app_text_state state;

enum
{
	MAP_KIND_TEXT = 0,
	MAP_KIND_PLURAL_ONE = 1,
	MAP_KIND_PLURAL_OTHER = 2
};

/* ---- Plural rules -------------------------------------------------------------------------------------------- */

static int32_t plural_binary(const int64_t n)
{
	return n == 1 ? 0 : 1;
}

static int32_t plural_cs(int64_t n)
{
	if (n < 0)
	{
		n = -n;
	}
	if (n == 1)
	{
		return 0;
	}
	if (n >= 2 && n <= 4)
	{
		return 1;
	}
	return 2;
}

static int32_t plural_pl(int64_t n)
{
	if (n < 0)
	{
		n = -n;
	}
	if (n == 1)
	{
		return 0;
	}
	if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 12 || n % 100 > 14))
	{
		return 1;
	}
	return 2;
}

static int32_t plural_ru_uk(int64_t n)
{
	if (n < 0)
	{
		n = -n;
	}
	if (n % 10 == 1 && n % 100 != 11)
	{
		return 0;
	}
	if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 12 || n % 100 > 14))
	{
		return 1;
	}
	return 2;
}

static df_plural_rule_fn plural_rule_for(dd_string code)
{
	if (dd_string_eq(code, df_cs("cs")))
	{
		return plural_cs;
	}
	if (dd_string_eq(code, df_cs("pl")))
	{
		return plural_pl;
	}
	if (dd_string_eq(code, df_cs("ru")) || dd_string_eq(code, df_cs("uk")))
	{
		return plural_ru_uk;
	}
	return plural_binary;
}

static int32_t plural_index_for(const published_text_table* table, const int64_t n)
{
	const df_plural_rule_fn rule = (table != NULL && table->plural_rule != NULL) ? table->plural_rule : plural_binary;
	int32_t idx = rule(n);
	if (idx == 0 && n != 1)
	{
		idx = 1;
	}
	return idx;
}

/* ---- Core lookup --------------------------------------------------------------------------------------------- */

dd_string df_tt(const df_text_id id)
{
	if (id == DF_TEXT_EMPTY || (size_t)id >= DF_TEXT_COUNT)
	{
		return df_string_empty();
	}
	const published_text_table* const table = (const published_text_table*)sys_atomic_load_uptr(&state.published_ptr);
	if (table != NULL)
	{
		return table->texts[id];
	}
	return df_text_english[id];
}

const dd_string* df_text_table(void)
{
	if (!state.ui_table_ready)
	{
		for (size_t i = 0; i < DF_TEXT_COUNT; ++i)
		{
			state.ui_table[i] = df_text_english[i];
		}
		state.ui_table_ready = true;
	}
	return state.ui_table;
}

const txt_words* df_words(void)
{
	const published_text_table* const table = (const published_text_table*)sys_atomic_load_uptr(&state.published_ptr);
	return table != NULL ? &table->words : txt_words_english();
}

dd_string df_plural_form(const df_plural_id id, const int64_t count)
{
	if (id == DF_PLURAL_EMPTY || (size_t)id >= DF_PLURAL_COUNT)
	{
		return df_string_empty();
	}
	const published_text_table* const table = (const published_text_table*)sys_atomic_load_uptr(&state.published_ptr);
	const int32_t form = plural_index_for(table, count);
	if (table == NULL)
	{
		return form <= 0 ? df_plural_english[id].one : df_plural_english[id].plural;
	}
	if (form <= 0)
	{
		return table->plural_one[id];
	}
	if (form == 1)
	{
		return table->plural_other[id];
	}
	const size_t extra_idx = (size_t)form - 2;
	if (extra_idx < table->plural_extra_count[id] && table->plural_extra[id][extra_idx].len > 0)
	{
		return table->plural_extra[id][extra_idx];
	}
	return table->plural_other[id];
}

int32_t df_text_plural_index(const int64_t count)
{
	const published_text_table* const table = (const published_text_table*)sys_atomic_load_uptr(&state.published_ptr);
	return plural_index_for(table, count);
}

dd_string df_text_language(void)
{
	if (state.current_language_len == 0)
	{
		return df_cs("en");
	}
	return dd_string_make((const uint8_t*)state.current_language, state.current_language_len);
}

/* ---- Formatting ---------------------------------------------------------------------------------------------- */

static dd_string format_count_grouped(const int64_t value, dd_slice_u8 out)
{
	uint8_t num_buf[TXT_NUMBER_INTEGER_TEXT_MAX];
	dd_string num_str = df_string_empty();
	if (txt_number_int64_text(value, dd_slice_of(num_buf, sizeof num_buf), &num_str) != DD_OK)
	{
		return df_string_empty();
	}

	uint8_t arena_buf[256];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(arena_buf, sizeof arena_buf));
	sys_locale_numbers fmt = {0};
	dd_string grouped = df_string_empty();
	if (sys_locale_number_format(&scratch, &fmt) == DD_OK &&
	    sys_locale_group_digits(num_str, &fmt, &scratch, &grouped) == DD_OK && grouped.len <= out.len)
	{
		if (grouped.len > 0)
		{
			memcpy(out.p, grouped.p, grouped.len);
		}
		return dd_string_make(out.p, grouped.len);
	}

	const size_t n = num_str.len < out.len ? num_str.len : out.len;
	if (n > 0)
	{
		memcpy(out.p, num_str.p, n);
	}
	return dd_string_make(out.p, n);
}

static dd_string format_size_text(const uint64_t bytes, dd_slice_u8 out)
{
	const txt_number_size s = txt_number_round_size(bytes);
	char raw_num[64];
	int raw_len = 0;
	if (s.dec == 0)
	{
		raw_len = snprintf(raw_num, sizeof raw_num, "%" PRIu64, s.n);
	}
	else
	{
		raw_len = snprintf(raw_num, sizeof raw_num, "%" PRIu64 ".%" PRIu64, s.n, s.dec);
	}
	if (raw_len <= 0)
	{
		return df_string_empty();
	}

	const dd_string raw_str = dd_string_make((const uint8_t*)raw_num, (size_t)raw_len);
	uint8_t arena_buf[256];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(arena_buf, sizeof arena_buf));
	sys_locale_numbers fmt = {0};
	dd_string num_part = raw_str;
	if (sys_locale_number_format(&scratch, &fmt) == DD_OK)
	{
		dd_string grouped = df_string_empty();
		if (sys_locale_group_digits(raw_str, &fmt, &scratch, &grouped) == DD_OK)
		{
			num_part = grouped;
		}
	}

	txt_str_out builder = txt_str_out_make(out);
	txt_str_out_add(&builder, num_part);
	txt_str_out_byte(&builder, ' ');
	txt_str_out_add(&builder, s.unit);
	return txt_str_out_text(&builder);
}

static dd_string format_one_arg(const df_fmt_arg* arg, dd_slice_u8 scratch)
{
	switch ((df_fmt_kind)arg->kind)
	{
	case DF_FMT_TEXT: return arg->text;
	case DF_FMT_INT:
	{
		dd_string text = df_string_empty();
		if (txt_number_int64_text(arg->i, scratch, &text) == DD_OK)
		{
			return text;
		}
		return df_string_empty();
	}
	case DF_FMT_COUNT: return format_count_grouped(arg->i, scratch);
	case DF_FMT_SIZE: return format_size_text(arg->u, scratch);
	case DF_FMT_DOUBLE:
	{
		dd_string text = df_string_empty();
		if (txt_number_double_text(arg->d, arg->digits, scratch, &text) == DD_OK)
		{
			return text;
		}
		return df_string_empty();
	}
	}
	return df_string_empty();
}

static bool parse_positional_index(dd_string token, size_t* out_idx)
{
	if (token.len == 0)
	{
		return false;
	}
	size_t val = 0;
	for (size_t i = 0; i < token.len; ++i)
	{
		if (token.p[i] < '0' || token.p[i] > '9')
		{
			return false;
		}
		val = val * 10 + (size_t)(token.p[i] - '0');
	}
	*out_idx = val;
	return true;
}

static const df_fmt_arg* find_arg(df_fmt_args args, dd_string token, size_t* next_positional)
{
	if (token.len == 0)
	{
		while (*next_positional < args.len)
		{
			const df_fmt_arg* const a = &args.p[*next_positional];
			++(*next_positional);
			if (a->name.len == 0)
			{
				return a;
			}
		}
		return NULL;
	}

	size_t idx = 0;
	if (parse_positional_index(token, &idx))
	{
		return idx < args.len ? &args.p[idx] : NULL;
	}

	for (size_t i = 0; i < args.len; ++i)
	{
		if (args.p[i].name.len > 0 && dd_string_eq(args.p[i].name, token))
		{
			return &args.p[i];
		}
	}
	return NULL;
}

dd_string df_format(const dd_string fmt, const df_fmt_args args, const dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const dd_slice_u8 body_out = dd_slice_u8_make(out.p, out.len - 1);
	txt_str_out builder = txt_str_out_make(body_out);
	size_t next_positional = 0;
	size_t pos = 0;

	while (pos < fmt.len)
	{
		const uint8_t ch = fmt.p[pos];
		if (ch == '{')
		{
			if (pos + 1 < fmt.len && fmt.p[pos + 1] == '{')
			{
				txt_str_out_byte(&builder, '{');
				pos += 2;
				continue;
			}

			size_t close = pos + 1;
			while (close < fmt.len && fmt.p[close] != '}')
			{
				++close;
			}
			if (close >= fmt.len)
			{
				txt_str_out_add(&builder, dd_string_make(fmt.p + pos, fmt.len - pos));
				break;
			}

			const dd_string token = dd_string_make(fmt.p + pos + 1, close - (pos + 1));
			const df_fmt_arg* const arg = find_arg(args, token, &next_positional);
			if (arg != NULL)
			{
				uint8_t scratch[512];
				const dd_string formatted = format_one_arg(arg, dd_slice_of(scratch, sizeof scratch));
				txt_str_out_add(&builder, formatted);
			}
			else
			{
				txt_str_out_add(&builder, dd_string_make(fmt.p + pos, close - pos + 1));
			}
			pos = close + 1;
		}
		else if (ch == '}' && pos + 1 < fmt.len && fmt.p[pos + 1] == '}')
		{
			txt_str_out_byte(&builder, '}');
			pos += 2;
		}
		else
		{
			txt_str_out_byte(&builder, ch);
			++pos;
		}
	}

	dd_string written = txt_str_out_text(&builder);
	if (!txt_str_out_fits(&builder))
	{
		size_t fit = written.len;
		while (fit > 0 && txt_utf8_is_continuation(out.p[fit]))
		{
			--fit;
		}
		written.len = fit;
	}
	out.p[written.len] = 0;
	return written;
}

dd_string df_format1(const dd_string fmt, const dd_string a, const dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_text(a);
	const df_fmt_args args = {&arg, 1};
	return df_format(fmt, args, out);
}

dd_string df_format2(const dd_string fmt, const dd_string a, const dd_string b, const dd_slice_u8 out)
{
	const df_fmt_arg pair[2] = {df_arg_text(a), df_arg_text(b)};
	const df_fmt_args args = {pair, 2};
	return df_format(fmt, args, out);
}

dd_string df_format_plural_named(const df_plural_id id, const dd_string first_name, const int64_t count,
                                 const uint64_t size, const int64_t of_total, const dd_slice_u8 out)
{
	const dd_string tmpl = df_plural_form(id, count);
	const df_fmt_arg items[6] = {
		df_arg_count(count),
		df_arg_named("count", df_arg_count(count)),
		df_arg_named("first-name", df_arg_text(first_name)),
		df_arg_named("other", df_arg_count(count - 1)),
		df_arg_named("total", df_arg_count(of_total)),
		df_arg_named("size", df_arg_size(size)),
	};
	const df_fmt_args args = {items, 6};
	return df_format(tmpl, args, out);
}

dd_string df_format_plural(const df_plural_id id, const int64_t count, const int64_t of_total, const dd_slice_u8 out)
{
	return df_format_plural_named(id, df_string_empty(), count, 0, of_total, out);
}

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

dd_string df_tt_prep(const dd_string result)
{
	for (size_t i = 0; i + 1 < result.len; ++i)
	{
		if (result.p[i] == '/' && result.p[i + 1] == '/')
		{
			return dd_string_make(result.p, i);
		}
	}
	return result;
}

dd_string df_format_invalid_name_message(const dd_string name, const dd_slice_u8 out)
{
	char err_buf[DF_LINE_CAP];
	const dd_string name_error = df_format1(df_tt(DF_T_ERROR_INVALID_PATH_FMT), name,
	                                        dd_slice_of((uint8_t*)err_buf, sizeof err_buf));
	const dd_string tail = df_tt(DF_T_ERROR_INVALID_PATH);
	const df_fmt_arg pair[2] = {df_arg_text(name_error), df_arg_text(tail)};
	const df_fmt_args args = {pair, 2};
	return df_format(df_cs("{}\n{} \\ / : * ? \" < > |"), args, out);
}

dd_string df_language_name(const dd_string code)
{
	typedef struct lang_map_entry
	{
		dd_string code;
		dd_string name;
	} lang_map_entry;

	static const lang_map_entry table[] = {
		{DD_STR("en"), DD_STR("English")},
		{DD_STR("eng"), DD_STR("English")},
		{DD_STR("de"), DD_STR("Deutsch (German)")},
		{DD_STR("deu"), DD_STR("Deutsch (German)")},
		{DD_STR("ger"), DD_STR("Deutsch (German)")},
		{DD_STR("br"), DD_STR("brezhoneg (Breton)")},
		{DD_STR("bre"), DD_STR("brezhoneg (Breton)")},
		{DD_STR("cs"), DD_STR("čeština (Czech)")},
		{DD_STR("ces"), DD_STR("čeština (Czech)")},
		{DD_STR("cze"), DD_STR("čeština (Czech)")},
		{DD_STR("es"), DD_STR("Español (Spanish)")},
		{DD_STR("spa"), DD_STR("Español (Spanish)")},
		{DD_STR("fr"), DD_STR("Français (French)")},
		{DD_STR("fra"), DD_STR("Français (French)")},
		{DD_STR("fre"), DD_STR("Français (French)")},
		{DD_STR("it"), DD_STR("Italiano (Italian)")},
		{DD_STR("ita"), DD_STR("Italiano (Italian)")},
		{DD_STR("ja"), DD_STR("日本語 (Japanese)")},
		{DD_STR("jpn"), DD_STR("日本語 (Japanese)")},
		{DD_STR("ko"), DD_STR("한국어 (Korean)")},
		{DD_STR("kor"), DD_STR("한국어 (Korean)")},
		{DD_STR("lv"), DD_STR("Latviešu Valoda (Latvian)")},
		{DD_STR("lav"), DD_STR("Latviešu Valoda (Latvian)")},
		{DD_STR("nl"), DD_STR("Nederlands (Dutch)")},
		{DD_STR("nld"), DD_STR("Nederlands (Dutch)")},
		{DD_STR("dut"), DD_STR("Nederlands (Dutch)")},
		{DD_STR("pl"), DD_STR("Polszczyzna (Polish)")},
		{DD_STR("pol"), DD_STR("Polszczyzna (Polish)")},
		{DD_STR("pt"), DD_STR("Português (Portuguese)")},
		{DD_STR("por"), DD_STR("Português (Portuguese)")},
		{DD_STR("ru"), DD_STR("Русский (Russian)")},
		{DD_STR("rus"), DD_STR("Русский (Russian)")},
		{DD_STR("sr"), DD_STR("српски језик (Serbian)")},
		{DD_STR("srp"), DD_STR("српски језик (Serbian)")},
		{DD_STR("tr"), DD_STR("Türkçe (Turkish)")},
		{DD_STR("tur"), DD_STR("Türkçe (Turkish)")},
		{DD_STR("uk"), DD_STR("Українська (Ukrainian)")},
		{DD_STR("ukr"), DD_STR("Українська (Ukrainian)")},
		{DD_STR("zh"), DD_STR("中文 (Chinese)")},
		{DD_STR("zho"), DD_STR("中文 (Chinese)")},
		{DD_STR("chi"), DD_STR("中文 (Chinese)")},
		{DD_STR("sv"), DD_STR("Svenska (Swedish)")},
		{DD_STR("swe"), DD_STR("Svenska (Swedish)")},
		{DD_STR("da"), DD_STR("Dansk (Danish)")},
		{DD_STR("dan"), DD_STR("Dansk (Danish)")},
		{DD_STR("no"), DD_STR("Norsk (Norwegian)")},
		{DD_STR("nb"), DD_STR("Norsk (Norwegian)")},
		{DD_STR("nor"), DD_STR("Norsk (Norwegian)")},
		{DD_STR("nob"), DD_STR("Norsk (Norwegian)")},
		{DD_STR("fi"), DD_STR("Suomi (Finnish)")},
		{DD_STR("fin"), DD_STR("Suomi (Finnish)")},
		{DD_STR("hu"), DD_STR("Magyar (Hungarian)")},
		{DD_STR("hun"), DD_STR("Magyar (Hungarian)")},
		{DD_STR("ro"), DD_STR("Română (Romanian)")},
		{DD_STR("ron"), DD_STR("Română (Romanian)")},
		{DD_STR("rum"), DD_STR("Română (Romanian)")},
		{DD_STR("el"), DD_STR("Ελληνικά (Greek)")},
		{DD_STR("ell"), DD_STR("Ελληνικά (Greek)")},
		{DD_STR("gre"), DD_STR("Ελληνικά (Greek)")},
		{DD_STR("ar"), DD_STR("العربية (Arabic)")},
		{DD_STR("ara"), DD_STR("العربية (Arabic)")},
		{DD_STR("he"), DD_STR("עברית (Hebrew)")},
		{DD_STR("heb"), DD_STR("עברית (Hebrew)")},
		{DD_STR("hi"), DD_STR("हिन्दी (Hindi)")},
		{DD_STR("hin"), DD_STR("हिन्दी (Hindi)")},
	};

	const size_t count = sizeof table / sizeof table[0];
	for (size_t i = 0; i < count; ++i)
	{
		if (dd_string_eq(table[i].code, code))
		{
			return table[i].name;
		}
	}
	return code;
}

dd_string df_format_audio_stream_name(const df_av_stream_info* const stream, const int32_t audio_track_number,
                                      const dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const dd_slice_u8 body = dd_slice_u8_make(out.p, out.len - 1);
	txt_str_out builder = txt_str_out_make(body);
	const dd_string sep = DD_STR(" - ");
	bool has_any = false;

	if (stream->title.len > 0)
	{
		txt_str_join(&builder, stream->title, sep, false);
		has_any = true;
	}
	if (stream->language.len > 0 && !dd_string_eq(stream->language, df_cs("und")))
	{
		txt_str_join(&builder, df_language_name(stream->language), sep, false);
		has_any = true;
	}
	if (stream->is_commentary)
	{
		txt_str_join(&builder, df_tt(DF_T_AUDIO_ROLE_COMMENTARY), sep, false);
		has_any = true;
	}
	if (stream->is_audio_description)
	{
		txt_str_join(&builder, df_tt(DF_T_AUDIO_ROLE_DESCRIPTION), sep, false);
		has_any = true;
	}
	if (!has_any)
	{
		char track_buf[DF_LINE_CAP];
		const df_fmt_arg arg = df_arg_int(audio_track_number);
		const df_fmt_args args = {&arg, 1};
		const dd_string track = df_format(df_tt(DF_T_AUDIO_TRACK_FMT), args,
		                                  dd_slice_of((uint8_t*)track_buf, sizeof track_buf));
		txt_str_join(&builder, track, sep, false);
	}

	if (stream->audio_channels > 0)
	{
		char ch_buf[64];
		const dd_string ch = df_format_audio_channels(stream->audio_channels,
		                                              dd_slice_of((uint8_t*)ch_buf, sizeof ch_buf));
		txt_str_join(&builder, ch, sep, false);
	}
	else if (stream->codec.len > 0)
	{
		txt_str_join(&builder, stream->codec, sep, false);
	}

	const dd_string res = txt_str_out_text(&builder);
	return df_text_copy(out, res);
}

dd_string df_format_subtitle_name(const df_subtitle_offer* const offer, const int32_t subtitle_number,
                                  const dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const dd_slice_u8 body = dd_slice_u8_make(out.p, out.len - 1);
	txt_str_out builder = txt_str_out_make(body);
	const dd_string sep = DD_STR(" - ");
	bool has_any = false;

	if (offer->title.len > 0)
	{
		txt_str_join(&builder, offer->title, sep, false);
		has_any = true;
	}
	if (offer->language.len > 0 && !dd_string_eq(offer->language, df_cs("und")))
	{
		txt_str_join(&builder, df_language_name(offer->language), sep, false);
		has_any = true;
	}
	if (offer->forced)
	{
		txt_str_join(&builder, df_tt(DF_T_SUBTITLE_FORCED), sep, false);
		has_any = true;
	}
	if (!has_any)
	{
		char track_buf[DF_LINE_CAP];
		const df_fmt_arg arg = df_arg_int(subtitle_number);
		const df_fmt_args args = {&arg, 1};
		const dd_string track = df_format(df_tt(DF_T_SUBTITLE_TRACK_FMT), args,
		                                  dd_slice_of((uint8_t*)track_buf, sizeof track_buf));
		txt_str_join(&builder, track, sep, false);
	}

	const dd_string res = txt_str_out_text(&builder);
	return df_text_copy(out, res);
}

/* ---- Wastebasket --------------------------------------------------------------------------------------------- */

bool df_wastebasket_is_trash(const sys_os_family family)
{
	return family == SYS_FAMILY_LINUX;
}

static bool this_platform_has_trash(void)
{
	uint32_t cached = sys_atomic_load_u32(&state.wastebasket_cached);
	if (cached == 0)
	{
		const sys_environment_facts facts = sys_environment_facts_now();
		cached = df_wastebasket_is_trash((sys_os_family)facts.family) ? 2u : 1u;
		sys_atomic_store_u32(&state.wastebasket_cached, cached);
	}
	return cached == 2u;
}

df_text_id df_wastebasket_text(const df_text_id recycle_bin, const df_text_id trash)
{
	return this_platform_has_trash() ? trash : recycle_bin;
}

df_plural_id df_wastebasket_plural(const df_plural_id recycle_bin, const df_plural_id trash)
{
	return this_platform_has_trash() ? trash : recycle_bin;
}

/* ---- PO parser ----------------------------------------------------------------------------------------------- */

typedef enum po_parse_state
{
	PO_STATE_NONE,
	PO_STATE_ID,
	PO_STATE_STR1,
	PO_STATE_STR,
	PO_STATE_ID_PLURAL,
	PO_STATE_EXTRA,
	PO_STATE_IGNORE
} po_parse_state;

typedef struct po_entry_buf
{
	df_array id;
	df_array str;
	df_array id_plural;
	df_array str_plural;
	df_array str_extra[DF_PO_EXTRA_FORMS_MAX];
	size_t str_extra_count;
} po_entry_buf;

static void po_entry_buf_init(po_entry_buf* b)
{
	df_array_init(&b->id, 1);
	df_array_init(&b->str, 1);
	df_array_init(&b->id_plural, 1);
	df_array_init(&b->str_plural, 1);
	for (size_t i = 0; i < DF_PO_EXTRA_FORMS_MAX; ++i)
	{
		df_array_init(&b->str_extra[i], 1);
	}
	b->str_extra_count = 0;
}

static void po_entry_buf_clear(po_entry_buf* b)
{
	df_array_clear(&b->id);
	df_array_clear(&b->str);
	df_array_clear(&b->id_plural);
	df_array_clear(&b->str_plural);
	for (size_t i = 0; i < DF_PO_EXTRA_FORMS_MAX; ++i)
	{
		df_array_clear(&b->str_extra[i]);
	}
	b->str_extra_count = 0;
}

static void po_entry_buf_free(po_entry_buf* b)
{
	df_array_free(&b->id);
	df_array_free(&b->str);
	df_array_free(&b->id_plural);
	df_array_free(&b->str_plural);
	for (size_t i = 0; i < DF_PO_EXTRA_FORMS_MAX; ++i)
	{
		df_array_free(&b->str_extra[i]);
	}
}

static bool po_entry_buf_is_empty(const po_entry_buf* b)
{
	return b->id.count == 0 && b->str.count == 0 && b->id_plural.count == 0 && b->str_plural.count == 0 &&
	       b->str_extra_count == 0;
}

static dd_status arena_copy_string(dd_arena* arena, dd_string src, dd_string* out)
{
	if (src.len == 0)
	{
		*out = df_string_empty();
		return DD_OK;
	}
	uint8_t* const dst = dd_arena_alloc_uninit(arena, src.len + 1, 1);
	if (dst == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(dst, src.p, src.len);
	dst[src.len] = 0;
	*out = dd_string_make(dst, src.len);
	return DD_OK;
}

static dd_status po_entry_flush(po_entry_buf* b, df_po_load_result* out)
{
	if (po_entry_buf_is_empty(b))
	{
		return DD_OK;
	}
	df_po_entry* const e = df_array_push(&out->entries);
	if (e == NULL)
	{
		return DD_NO_MEMORY;
	}

	dd_status st = arena_copy_string(&out->arena, dd_string_make(b->id.p, b->id.count), &e->id);
	if (st == DD_OK)
	{
		st = arena_copy_string(&out->arena, dd_string_make(b->str.p, b->str.count), &e->str);
	}
	if (st == DD_OK)
	{
		st = arena_copy_string(&out->arena, dd_string_make(b->id_plural.p, b->id_plural.count), &e->id_plural);
	}
	if (st == DD_OK)
	{
		st = arena_copy_string(&out->arena, dd_string_make(b->str_plural.p, b->str_plural.count), &e->str_plural);
	}
	e->str_extra_count = b->str_extra_count;
	for (size_t i = 0; i < b->str_extra_count && st == DD_OK; ++i)
	{
		st = arena_copy_string(&out->arena, dd_string_make(b->str_extra[i].p, b->str_extra[i].count), &e->str_extra[i]);
	}
	po_entry_buf_clear(b);
	return st;
}

static dd_status po_push_error(df_po_load_result* out, const size_t line, dd_string message)
{
	df_po_parse_error* const err = df_array_push(&out->errors);
	if (err == NULL)
	{
		return DD_NO_MEMORY;
	}
	err->line = line;
	return arena_copy_string(&out->arena, message, &err->message);
}

static dd_status un_escape_into(dd_string line, df_array* dst)
{
	size_t start = SIZE_MAX;
	size_t end = SIZE_MAX;
	for (size_t i = 0; i < line.len; ++i)
	{
		if (line.p[i] == '"')
		{
			if (start == SIZE_MAX)
			{
				start = i;
			}
			end = i;
		}
	}
	if (start == SIZE_MAX || end == SIZE_MAX || start >= end)
	{
		return DD_OK;
	}

	const dd_string body = dd_string_make(line.p + start + 1, end - start - 1);
	if (df_array_reserve(dst, dst->count + body.len) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < body.len; ++i)
	{
		uint8_t out_ch = body.p[i];
		if (body.p[i] == '\\' && i + 1 < body.len)
		{
			switch (body.p[i + 1])
			{
			case 'n':
				out_ch = '\n';
				++i;
				break;
			case 't':
				out_ch = '\t';
				++i;
				break;
			case 'r':
				out_ch = '\r';
				++i;
				break;
			case '"':
				out_ch = '"';
				++i;
				break;
			case '\\':
				out_ch = '\\';
				++i;
				break;
			default: break;
			}
		}
		uint8_t* const slot = df_array_push(dst);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = out_ch;
	}
	return DD_OK;
}

static bool parse_msgstr_plural_index(dd_string line, df_po_load_result* out, const size_t line_number,
                                      int32_t* out_form)
{
	size_t open = SIZE_MAX;
	size_t close = SIZE_MAX;
	for (size_t i = 0; i < line.len; ++i)
	{
		if (line.p[i] == '[')
		{
			open = i;
			break;
		}
	}
	if (open != SIZE_MAX)
	{
		for (size_t i = open + 1; i < line.len; ++i)
		{
			if (line.p[i] == ']')
			{
				close = i;
				break;
			}
		}
	}

	if (open == SIZE_MAX || close == SIZE_MAX || close == open + 1)
	{
		(void)po_push_error(out, line_number, df_cs("Malformed msgstr plural index"));
		return false;
	}

	const dd_string index_text = dd_string_make(line.p + open + 1, close - open - 1);
	int64_t form = 0;
	for (size_t i = 0; i < index_text.len; ++i)
	{
		if (index_text.p[i] < '0' || index_text.p[i] > '9')
		{
			(void)po_push_error(out, line_number, df_cs("Malformed msgstr plural index"));
			return false;
		}
		if (form > 1000000)
		{
			(void)po_push_error(out, line_number, df_cs("Malformed msgstr plural index"));
			return false;
		}
		form = form * 10 + (index_text.p[i] - '0');
	}

	if ((size_t)form > DF_MAX_SUPPORTED_PLURAL_INDEX)
	{
		char msg[128];
		const int n = snprintf(msg, sizeof msg,
		                       "Unsupported msgstr plural index %" PRId64 "; Diffractor supports 0..%zu", form,
		                       (size_t)DF_MAX_SUPPORTED_PLURAL_INDEX);
		if (n > 0)
		{
			(void)po_push_error(out, line_number, dd_string_make((const uint8_t*)msg, (size_t)n));
		}
		return false;
	}

	const dd_string tail = txt_str_trim(dd_string_make(line.p + close + 1, line.len - (close + 1)));
	if (tail.len > 0 && tail.p[0] != '"')
	{
		(void)po_push_error(out, line_number, df_cs("Malformed msgstr plural index"));
		return false;
	}

	*out_form = (int32_t)form;
	return true;
}

static bool bytes_start_with(dd_string s, const char* prefix)
{
	const size_t n = strlen(prefix);
	return s.len >= n && memcmp(s.p, prefix, n) == 0;
}

void df_po_load_result_init(df_po_load_result* r)
{
	df_array_init(&r->entries, sizeof(df_po_entry));
	df_array_init(&r->errors, sizeof(df_po_parse_error));
	dd_arena_init_growable(&r->arena, df_alloc(), 16 * 1024);
}

void df_po_load_result_free(df_po_load_result* r)
{
	df_array_free(&r->entries);
	df_array_free(&r->errors);
	dd_arena_free(&r->arena);
}

dd_status df_load_po_report(const dd_string lang_file, df_po_load_result* const out, dd_error* const error)
{
	df_po_load_result_init(out);

	size_t file_size = 0;
	dd_status st = sys_file_read_all(lang_file, dd_slice_u8_make(NULL, 0), &file_size, error);
	if (st != DD_TOO_SMALL && st != DD_OK)
	{
		df_po_load_result_free(out);
		return st;
	}

	const dd_allocator* const alloc = df_alloc();
	uint8_t* buf = NULL;
	if (file_size > 0)
	{
		buf = alloc->alloc(alloc->ctx, file_size);
		if (buf == NULL)
		{
			df_po_load_result_free(out);
			return DD_NO_MEMORY;
		}
		size_t got = 0;
		st = sys_file_read_all(lang_file, dd_slice_u8_make(buf, file_size), &got, error);
		if (st != DD_OK)
		{
			alloc->free(alloc->ctx, buf, file_size);
			df_po_load_result_free(out);
			return st;
		}
		file_size = got;
	}

	po_entry_buf entry;
	po_entry_buf_init(&entry);
	po_parse_state parse_state = PO_STATE_NONE;
	size_t extra_index = 0;
	size_t line_number = 0;
	size_t pos = 0;

	while (pos <= file_size)
	{
		if (pos == file_size && line_number > 0)
		{
			break;
		}
		size_t line_end = pos;
		while (line_end < file_size && buf[line_end] != '\n')
		{
			++line_end;
		}
		++line_number;

		size_t trimmed_end = line_end;
		while (trimmed_end > pos &&
		       (buf[trimmed_end - 1] == ' ' || buf[trimmed_end - 1] == '\t' || buf[trimmed_end - 1] == '\r'))
		{
			--trimmed_end;
		}

		const dd_string line = dd_string_make(buf + pos, trimmed_end - pos);
		pos = line_end + 1;

		if (line.len > 0 && line.p[0] != '#')
		{
			if (bytes_start_with(line, "msgstr["))
			{
				int32_t form = -1;
				if (parse_msgstr_plural_index(line, out, line_number, &form))
				{
					if (form == 0)
					{
						parse_state = PO_STATE_STR;
					}
					else if (form == 1)
					{
						parse_state = PO_STATE_STR1;
					}
					else
					{
						parse_state = PO_STATE_EXTRA;
						extra_index = (size_t)form - 2;
						if (entry.str_extra_count <= extra_index)
						{
							entry.str_extra_count = extra_index + 1;
						}
					}
				}
				else
				{
					parse_state = PO_STATE_IGNORE;
				}
			}
			else if (bytes_start_with(line, "msgid_plural"))
			{
				parse_state = PO_STATE_ID_PLURAL;
			}
			else if (bytes_start_with(line, "msgstr"))
			{
				parse_state = PO_STATE_STR;
			}
			else if (bytes_start_with(line, "msgid"))
			{
				parse_state = PO_STATE_ID;
			}

			if (parse_state == PO_STATE_ID && !po_entry_buf_is_empty(&entry) && line.p[0] != '"')
			{
				st = po_entry_flush(&entry, out);
				if (st != DD_OK)
				{
					break;
				}
			}

			df_array* target = NULL;
			switch (parse_state)
			{
			case PO_STATE_STR1: target = &entry.str_plural; break;
			case PO_STATE_STR: target = &entry.str; break;
			case PO_STATE_EXTRA: target = &entry.str_extra[extra_index]; break;
			case PO_STATE_ID_PLURAL: target = &entry.id_plural; break;
			case PO_STATE_ID: target = &entry.id; break;
			case PO_STATE_NONE:
			case PO_STATE_IGNORE: break;
			}
			if (target != NULL)
			{
				st = un_escape_into(line, target);
				if (st != DD_OK)
				{
					break;
				}
			}
		}

		if (line_end == file_size)
		{
			break;
		}
	}

	if (st == DD_OK)
	{
		st = po_entry_flush(&entry, out);
	}

	po_entry_buf_free(&entry);
	if (buf != NULL)
	{
		alloc->free(alloc->ctx, buf, file_size);
	}
	if (st != DD_OK)
	{
		df_po_load_result_free(out);
	}
	return st;
}

dd_status df_load_po(const dd_string lang_file, df_po_load_result* const out, dd_error* const error)
{
	const dd_status st = df_load_po_report(lang_file, out, error);
	if (st != DD_OK)
	{
		return st;
	}
	const dd_string fname = sys_path_file_name(lang_file);
	const df_po_parse_error* const errs = (const df_po_parse_error*)out->errors.p;
	for (size_t i = 0; i < out->errors.count; ++i)
	{
		char msg[DF_LINE_CAP];
		const int n = snprintf(msg, sizeof msg, "%.*s:%zu: %.*s", (int)fname.len, (const char*)fname.p, errs[i].line,
		                       (int)errs[i].message.len, (const char*)errs[i].message.p);
		if (n > 0)
		{
			df_log(df_cs("df_load_po"), dd_string_make((const uint8_t*)msg, (size_t)n));
		}
	}
	return DD_OK;
}

/* ---- Language switching and publication ---------------------------------------------------------------------- */

dd_status df_text_load_lang(const dd_string lang_code, const df_po_entry_view entries, dd_error* const error)
{
	(void)error;
	const dd_allocator* const proc_alloc = df_alloc_process();
	published_text_table* const next = proc_alloc->alloc(proc_alloc->ctx, sizeof(published_text_table));
	if (next == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(next, 0, sizeof *next);

	dd_string code = lang_code;
	for (size_t i = 0; i < code.len; ++i)
	{
		if (code.p[i] == '.')
		{
			code.len = i;
			break;
		}
	}
	next->plural_rule = plural_rule_for(code);

	df_hash str_map;
	df_hash extra_map;
	df_hash_init(&str_map);
	df_hash_init(&extra_map);

	for (size_t i = 0; i < entries.len; ++i)
	{
		const df_po_entry* const e = &entries.p[i];
		if (e->id.len > 0 && e->str.len > 0)
		{
			(void)df_hash_put(&str_map, df_hash_string(e->id), (uint64_t)(uintptr_t)&e->str);
		}
		if (e->id_plural.len > 0 && e->str_plural.len > 0)
		{
			(void)df_hash_put(&str_map, df_hash_string(e->id_plural), (uint64_t)(uintptr_t)&e->str_plural);
		}
		if (e->id_plural.len > 0 && e->str_extra_count > 0)
		{
			(void)df_hash_put(&extra_map, df_hash_string(e->id_plural), (uint64_t)(uintptr_t)e);
		}
	}

	size_t missing = 0;
	size_t total = 0;

	next->texts[0] = df_string_empty();
	for (size_t i = 1; i < DF_TEXT_COUNT; ++i)
	{
		++total;
		uint64_t ptr = 0;
		if (df_hash_get(&str_map, df_hash_string(df_text_english[i]), &ptr))
		{
			const dd_string* const tr = (const dd_string*)(uintptr_t)ptr;
			next->texts[i] = df_intern(*tr);
		}
		else
		{
			++missing;
			next->texts[i] = df_text_english[i];
		}
	}

	for (size_t i = 1; i < DF_PLURAL_COUNT; ++i)
	{
		total += 2;
		uint64_t ptr = 0;
		if (df_hash_get(&str_map, df_hash_string(df_plural_english[i].one), &ptr))
		{
			const dd_string* const tr = (const dd_string*)(uintptr_t)ptr;
			next->plural_one[i] = df_intern(*tr);
		}
		else
		{
			++missing;
			next->plural_one[i] = df_plural_english[i].one;
		}

		if (df_hash_get(&str_map, df_hash_string(df_plural_english[i].plural), &ptr))
		{
			const dd_string* const tr = (const dd_string*)(uintptr_t)ptr;
			next->plural_other[i] = df_intern(*tr);
		}
		else
		{
			++missing;
			next->plural_other[i] = df_plural_english[i].plural;
		}

		if (df_hash_get(&extra_map, df_hash_string(df_plural_english[i].plural), &ptr))
		{
			const df_po_entry* const e = (const df_po_entry*)(uintptr_t)ptr;
			next->plural_extra_count[i] = e->str_extra_count;
			for (size_t j = 0; j < e->str_extra_count; ++j)
			{
				next->plural_extra[i][j] = df_intern(e->str_extra[j]);
			}
		}
	}

	/* libdesktop words its dates and booleans in English unless given the language's own: the catalog's msgids are
	   those English words. */
	next->words = *txt_words_english();
	dd_string* const words[] = {
		&next->words.month_january,   &next->words.month_february,  &next->words.month_march,
		&next->words.month_april,     &next->words.month_may,       &next->words.month_june,
		&next->words.month_july,      &next->words.month_august,    &next->words.month_september,
		&next->words.month_october,   &next->words.month_november,  &next->words.month_december,
		&next->words.month_short_jan, &next->words.month_short_feb, &next->words.month_short_mar,
		&next->words.month_short_apr, &next->words.month_short_may, &next->words.month_short_jun,
		&next->words.month_short_jul, &next->words.month_short_aug, &next->words.month_short_sep,
		&next->words.month_short_oct, &next->words.month_short_nov, &next->words.month_short_dec,
		&next->words.text_true,       &next->words.text_false,
	};
	for (size_t i = 0; i < sizeof words / sizeof words[0]; ++i)
	{
		uint64_t ptr = 0;
		if (df_hash_get(&str_map, df_hash_string(*words[i]), &ptr))
		{
			*words[i] = df_intern(*(const dd_string*)(uintptr_t)ptr);
		}
	}

	next->messages = english_ui_messages;
	dd_string* const ui_msgs[] = {
		&next->messages.keyboard_alt,       &next->messages.keyboard_meta,     &next->messages.keyboard_backspace,
		&next->messages.keyboard_control,   &next->messages.keyboard_del,      &next->messages.keyboard_down,
		&next->messages.keyboard_end,       &next->messages.keyboard_enter,    &next->messages.keyboard_escape,
		&next->messages.keyboard_f1,        &next->messages.keyboard_f2,       &next->messages.keyboard_f3,
		&next->messages.keyboard_f4,        &next->messages.keyboard_f5,       &next->messages.keyboard_f6,
		&next->messages.keyboard_f7,        &next->messages.keyboard_f8,       &next->messages.keyboard_f9,
		&next->messages.keyboard_f10,       &next->messages.keyboard_f11,      &next->messages.keyboard_f12,
		&next->messages.keyboard_home,      &next->messages.keyboard_insert,   &next->messages.keyboard_left,
		&next->messages.keyboard_next,      &next->messages.keyboard_oem_4,    &next->messages.keyboard_oem_6,
		&next->messages.keyboard_oem_minus, &next->messages.keyboard_oem_plus, &next->messages.keyboard_prior,
		&next->messages.keyboard_right,     &next->messages.keyboard_shift,    &next->messages.keyboard_space,
		&next->messages.keyboard_tab,       &next->messages.keyboard_up,       &next->messages.menu_undo,
		&next->messages.menu_cut,           &next->messages.menu_copy,         &next->messages.menu_paste,
		&next->messages.menu_delete,        &next->messages.menu_select_all,
	};
	for (size_t i = 0; i < sizeof ui_msgs / sizeof ui_msgs[0]; ++i)
	{
		uint64_t ptr = 0;
		if (df_hash_get(&str_map, df_hash_string(*ui_msgs[i]), &ptr))
		{
			*ui_msgs[i] = df_intern(*(const dd_string*)(uintptr_t)ptr);
		}
	}

	df_hash_free(&str_map);
	df_hash_free(&extra_map);

	/* Publish immutable table atomically for any worker thread. */
	next->previous = (const published_text_table*)sys_atomic_load_uptr(&state.published_ptr);
	sys_atomic_store_uptr(&state.published_ptr, (uintptr_t)next);
	ui_messages_install(&next->messages);

	/* Update UI thread's own table in place for ui_app_def.strings. */
	for (size_t i = 0; i < DF_TEXT_COUNT; ++i)
	{
		state.ui_table[i] = next->texts[i];
	}
	state.ui_table_ready = true;

	const dd_string saved_code = df_text_copy(dd_slice_of((uint8_t*)state.current_language,
	                                                      sizeof state.current_language),
	                                          code.len > 0 ? code : df_cs("en"));
	state.current_language_len = saved_code.len;

	if (entries.len > 0)
	{
		char log_buf[DF_LINE_CAP];
		const int n = snprintf(log_buf, sizeof log_buf, "%.*s: %zu of %zu strings translated", (int)lang_code.len,
		                       (const char*)lang_code.p, total - missing, total);
		if (n > 0)
		{
			df_log(df_cs("df_text_load_lang"), dd_string_make((const uint8_t*)log_buf, (size_t)n));
		}
	}

	return DD_OK;
}

static dd_status language_folder(dd_slice_u8 buffer, dd_string* folder, dd_error* error)
{
	uint8_t exe_buf[DF_PATH_CAP];
	dd_string exe_path = df_string_empty();
	const dd_status exe_st = sys_executable_path(dd_slice_of(exe_buf, sizeof exe_buf), &exe_path, error);
	if (exe_st != DD_OK)
	{
		return exe_st;
	}
	*folder = df_path_combine(sys_path_folder(exe_path), df_cs("languages"), buffer);
	return folder->len != 0 ? DD_OK : DD_TOO_LARGE;
}

dd_status df_text_read_catalog(dd_string language, df_po_load_result* out, dd_error* error)
{
	uint8_t folder_buf[DF_PATH_CAP], path_buf[DF_PATH_CAP];
	dd_string folder = {0};
	const dd_status st = language_folder(dd_slice_of(folder_buf, sizeof folder_buf), &folder, error);
	if (st != DD_OK)
	{
		return st;
	}
	uint8_t name_buf[DF_NAME_CAP];
	txt_str_out name = txt_str_out_make(dd_slice_of(name_buf, sizeof name_buf));
	txt_str_out_add(&name, language);
	txt_str_out_add(&name, df_cs(".po"));
	if (!txt_str_out_fits(&name))
	{
		return DD_TOO_LARGE;
	}
	const dd_string path = df_path_combine(folder, txt_str_out_text(&name), dd_slice_of(path_buf, sizeof path_buf));
	return path.len != 0 ? df_load_po(path, out, error) : DD_TOO_LARGE;
}

dd_status df_text_set_language(const dd_string language, dd_error* const error)
{
	if (language.len == 0 || df_text_ieq(language, df_cs("en")))
	{
		return df_text_load_lang(df_cs("en"), (df_po_entry_view){0}, error);
	}
	df_po_load_result loaded;
	const dd_status load_st = df_text_read_catalog(language, &loaded, error);
	if (load_st != DD_OK)
	{
		return load_st;
	}

	const df_po_entry_view entries_view = {(const df_po_entry*)loaded.entries.p, loaded.entries.count};
	const dd_status apply_st = df_text_load_lang(language, entries_view, error);
	df_po_load_result_free(&loaded);
	return apply_st;
}

/* ---- Translation lookup -------------------------------------------------------------------------------------- */

static void ensure_english_map(void)
{
	sys_mutex_lock_exclusive(&state.map_lock);
	if (!state.map_ready)
	{
		df_hash_init(&state.english_to_id);
		for (uint32_t i = 1; i < DF_TEXT_COUNT; ++i)
		{
			if (df_text_english[i].len > 0)
			{
				const uint64_t val = ((uint64_t)MAP_KIND_TEXT << 32) | (uint64_t)i;
				(void)df_hash_put(&state.english_to_id, df_hash_string(df_text_english[i]), val);
			}
		}
		for (uint32_t i = 1; i < DF_PLURAL_COUNT; ++i)
		{
			if (df_plural_english[i].one.len > 0)
			{
				const uint64_t val = ((uint64_t)MAP_KIND_PLURAL_ONE << 32) | (uint64_t)i;
				(void)df_hash_put(&state.english_to_id, df_hash_string(df_plural_english[i].one), val);
			}
			if (df_plural_english[i].plural.len > 0)
			{
				const uint64_t val = ((uint64_t)MAP_KIND_PLURAL_OTHER << 32) | (uint64_t)i;
				(void)df_hash_put(&state.english_to_id, df_hash_string(df_plural_english[i].plural), val);
			}
		}
		state.map_ready = true;
	}
	sys_mutex_unlock_exclusive(&state.map_lock);
}

static dd_string lookup_english_translation(const dd_string key)
{
	uint64_t packed = 0;
	if (!df_hash_get(&state.english_to_id, df_hash_string(key), &packed))
	{
		return df_string_empty();
	}
	const uint32_t kind = (uint32_t)(packed >> 32);
	const uint32_t id = (uint32_t)(packed & UINT32_C(0xFFFFFFFF));
	if (kind == MAP_KIND_TEXT)
	{
		return df_tt((df_text_id)id);
	}
	if (kind == MAP_KIND_PLURAL_ONE)
	{
		return df_plural_form((df_plural_id)id, 1);
	}
	if (kind == MAP_KIND_PLURAL_OTHER)
	{
		return df_plural_form((df_plural_id)id, 2);
	}
	return df_string_empty();
}

dd_string df_translate_text(const dd_string text, const dd_string scope, const dd_slice_u8 out)
{
	ensure_english_map();

	if (scope.len > 0)
	{
		char scoped_buf[DF_LINE_CAP];
		txt_str_out s_out = txt_str_out_make(dd_slice_of((uint8_t*)scoped_buf, sizeof scoped_buf));
		txt_str_out_add(&s_out, text);
		txt_str_out_add(&s_out, df_cs("//"));
		txt_str_out_add(&s_out, scope);
		if (txt_str_out_fits(&s_out))
		{
			const dd_string found = lookup_english_translation(txt_str_out_text(&s_out));
			if (found.len > 0)
			{
				return df_text_copy(out, df_tt_prep(found));
			}
		}
	}

	const dd_string found = lookup_english_translation(text);
	if (found.len > 0)
	{
		return df_text_copy(out, df_tt_prep(found));
	}
	return df_text_copy(out, df_tt_prep(text));
}

static dd_status push_unique_nocase(df_array* out_strings, df_hash* seen, dd_string s)
{
	if (s.len == 0)
	{
		return DD_OK;
	}
	const uint64_t h = df_hash_string_nocase(s);
	uint64_t dummy = 0;
	if (df_hash_get(seen, h, &dummy))
	{
		return DD_OK;
	}
	const dd_string interned = df_intern(s);
	dd_string* const slot = df_array_push(out_strings);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = interned;
	return df_hash_put(seen, h, 1);
}

dd_status df_add_translate_text(const dd_view_string texts, const dd_string scope, df_array* const out_strings)
{
	df_hash seen;
	df_hash_init(&seen);

	dd_status st = DD_OK;
	for (size_t i = 0; i < texts.len; ++i)
	{
		const dd_string orig = texts.p[i];
		st = push_unique_nocase(out_strings, &seen, orig);
		if (st != DD_OK)
		{
			break;
		}
		char tr_buf[DF_LINE_CAP];
		const dd_string tr = df_translate_text(orig, scope, dd_slice_of((uint8_t*)tr_buf, sizeof tr_buf));
		st = push_unique_nocase(out_strings, &seen, tr);
		if (st != DD_OK)
		{
			break;
		}
	}

	df_hash_free(&seen);
	return st;
}

static int32_t cmp_string_nocase(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string sa = *(const dd_string*)a;
	const dd_string sb = *(const dd_string*)b;
	return txt_icmp(sa, sb);
}

static dd_status list_languages(df_array* codes)
{
	uint8_t folder_buf[DF_PATH_CAP];
	dd_string folder = {0};
	dd_status st = language_folder(dd_slice_of(folder_buf, sizeof folder_buf), &folder, NULL);
	sys_dir_iter it = {0};
	if (st == DD_OK)
	{
		st = sys_dir_open(folder, &it, NULL);
	}
	if (st != DD_OK)
	{
		return st;
	}
	df_hash seen;
	df_hash_init(&seen);
	while (st == DD_OK)
	{
		sys_dir_entry entries[16];
		uint8_t names[DF_PATH_CAP];
		size_t count = 0;
		st = sys_dir_next(&it, (sys_dir_entries){entries, 16}, dd_slice_of(names, sizeof names), &count, NULL);
		if (st != DD_OK || count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count && st == DD_OK; ++i)
		{
			const dd_string name = entries[i].name;
			if (entries[i].info.kind != SYS_KIND_FILE || !dd_string_eq(sys_path_extension(name), df_cs(".po")))
			{
				continue;
			}
			const dd_string code = dd_string_make(name.p, name.len - 3);
			if (code.len < sizeof state.current_language && !df_text_ieq(code, df_cs("en")) &&
			    sys_path_extension(code).len == 0)
			{
				st = push_unique_nocase(codes, &seen, code);
			}
		}
	}
	sys_dir_close(&it);
	df_hash_free(&seen);
	return st == DD_OK ? df_array_sort(codes, cmp_string_nocase, NULL) : st;
}

dd_view_string df_text_languages(void)
{
	if (state.languages.stride == 0)
	{
		df_array_init(&state.languages, sizeof(dd_string));
		state.languages.alloc = df_alloc_process();
		const dd_status st = list_languages(&state.languages);
		if (st != DD_OK)
		{
			df_log(df_cs("Language menu"), dd_status_name(st));
		}
	}
	return (dd_view_string){(const dd_string*)state.languages.p, state.languages.count};
}

/* ---- Known genres -------------------------------------------------------------------------------------------- */

dd_status df_known_genres(const uint32_t kinds, df_array* const out_strings)
{
	typedef struct genre_entry
	{
		df_text_id id;
		uint32_t kind;
	} genre_entry;

	static const genre_entry table[] = {
		// clang-format off
		{DF_T_GENRE_A_CAPELLA, DF_GENRE_AUDIO},
		{DF_T_GENRE_ABSTRACT, DF_GENRE_PHOTO},
		{DF_T_GENRE_ACIDJAZZ, DF_GENRE_AUDIO},
		{DF_T_GENRE_ACIDPUNK, DF_GENRE_AUDIO},
		{DF_T_GENRE_ACID, DF_GENRE_AUDIO},
		{DF_T_GENRE_ACOUSTIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_ACTION_ADVENTURE, DF_GENRE_VIDEO},
		{DF_T_GENRE_ACTION, DF_GENRE_VIDEO},
		{DF_T_GENRE_AERIAL, DF_GENRE_PHOTO},
		{DF_T_GENRE_ALTERNATIVE, DF_GENRE_AUDIO},
		{DF_T_GENRE_ALTERNROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_AMBIENT, DF_GENRE_AUDIO},
		{DF_T_GENRE_ANALOG, DF_GENRE_PHOTO},
		{DF_T_GENRE_ANIMATION, DF_GENRE_VIDEO},
		{DF_T_GENRE_ANIME, DF_GENRE_VIDEO},
		{DF_T_GENRE_ARCHITECTURAL, DF_GENRE_PHOTO},
		{DF_T_GENRE_AVANTGARDE, DF_GENRE_AUDIO},
		{DF_T_GENRE_AVIATION, DF_GENRE_PHOTO},
		{DF_T_GENRE_BALLAD, DF_GENRE_AUDIO},
		{DF_T_GENRE_BASS, DF_GENRE_AUDIO},
		{DF_T_GENRE_BEBOB, DF_GENRE_AUDIO},
		{DF_T_GENRE_BIGBAND, DF_GENRE_AUDIO},
		{DF_T_GENRE_BLUEGRASS, DF_GENRE_AUDIO},
		{DF_T_GENRE_BLUES, DF_GENRE_AUDIO},
		{DF_T_GENRE_BOOTY_BASS, DF_GENRE_AUDIO},
		{DF_T_GENRE_BRAZILIAN, DF_GENRE_AUDIO},
		{DF_T_GENRE_CABARET, DF_GENRE_AUDIO},
		{DF_T_GENRE_CANDID, DF_GENRE_PHOTO},
		{DF_T_GENRE_CELTIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_CHAMBERMUSIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_CHANSON, DF_GENRE_AUDIO},
		{DF_T_GENRE_CHILDRENS, DF_GENRE_AUDIO | DF_GENRE_VIDEO},
		{DF_T_GENRE_CHORUS, DF_GENRE_AUDIO},
		{DF_T_GENRE_CHRISTIAN_GOSPEL, DF_GENRE_AUDIO},
		{DF_T_GENRE_CHRISTIAN_RAP, DF_GENRE_AUDIO},
		{DF_T_GENRE_CLASSIC_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_CLASSIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_CLASSICAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_CLOSE_UP, DF_GENRE_PHOTO},
		{DF_T_GENRE_CLOUDSCAPE, DF_GENRE_PHOTO},
		{DF_T_GENRE_CLUB, DF_GENRE_AUDIO},
		{DF_T_GENRE_COMEDY, DF_GENRE_AUDIO | DF_GENRE_VIDEO},
		{DF_T_GENRE_CONCEPTUAL, DF_GENRE_PHOTO},
		{DF_T_GENRE_CONCERT_FILMS, DF_GENRE_VIDEO},
		{DF_T_GENRE_CONCERT, DF_GENRE_VIDEO | DF_GENRE_PHOTO},
		{DF_T_GENRE_CONSERVATION, DF_GENRE_PHOTO},
		{DF_T_GENRE_COUNTRY, DF_GENRE_AUDIO},
		{DF_T_GENRE_CULT, DF_GENRE_VIDEO},
		{DF_T_GENRE_DANCE_HALL, DF_GENRE_AUDIO},
		{DF_T_GENRE_DANCE, DF_GENRE_AUDIO},
		{DF_T_GENRE_DARKWAVE, DF_GENRE_AUDIO},
		{DF_T_GENRE_DEATH_METAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_DISCO, DF_GENRE_AUDIO},
		{DF_T_GENRE_DOCUMENTARY, DF_GENRE_VIDEO},
		{DF_T_GENRE_DRAMA, DF_GENRE_VIDEO},
		{DF_T_GENRE_DREAM, DF_GENRE_AUDIO},
		{DF_T_GENRE_DRUM_SOLO, DF_GENRE_AUDIO},
		{DF_T_GENRE_DUET, DF_GENRE_AUDIO},
		{DF_T_GENRE_EASYLISTENING, DF_GENRE_AUDIO},
		{DF_T_GENRE_ELECTRONIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_ETHNIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_EURO_DANCE, DF_GENRE_AUDIO},
		{DF_T_GENRE_EURO_HOUSE, DF_GENRE_AUDIO},
		{DF_T_GENRE_EURO_TECHNO, DF_GENRE_AUDIO},
		{DF_T_GENRE_FAMILY, DF_GENRE_VIDEO},
		{DF_T_GENRE_FASHION, DF_GENRE_PHOTO},
		{DF_T_GENRE_FAST_FUSION, DF_GENRE_AUDIO},
		{DF_T_GENRE_FILM_STILL, DF_GENRE_PHOTO},
		{DF_T_GENRE_FINE_ART, DF_GENRE_PHOTO},
		{DF_T_GENRE_FIRE, DF_GENRE_PHOTO},
		{DF_T_GENRE_FIREWORKS, DF_GENRE_PHOTO},
		{DF_T_GENRE_FITNESS_WORKOUT, DF_GENRE_VIDEO},
		{DF_T_GENRE_FOLK, DF_GENRE_AUDIO},
		{DF_T_GENRE_FOLKLORE, DF_GENRE_AUDIO},
		{DF_T_GENRE_FOLK_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_FOOD, DF_GENRE_PHOTO},
		{DF_T_GENRE_FOREIGN, DF_GENRE_VIDEO},
		{DF_T_GENRE_FORENSIC, DF_GENRE_PHOTO},
		{DF_T_GENRE_FREESTYLE, DF_GENRE_AUDIO},
		{DF_T_GENRE_FUNK, DF_GENRE_AUDIO},
		{DF_T_GENRE_FUSION, DF_GENRE_AUDIO},
		{DF_T_GENRE_GAME, DF_GENRE_AUDIO | DF_GENRE_VIDEO},
		{DF_T_GENRE_GANGSTA, DF_GENRE_AUDIO},
		{DF_T_GENRE_GEOPHOTOGRAPHY, DF_GENRE_PHOTO},
		{DF_T_GENRE_GLAMOUR, DF_GENRE_PHOTO},
		{DF_T_GENRE_GOSPEL, DF_GENRE_AUDIO},
		{DF_T_GENRE_GOTHIC_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_GOTHIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_GRUNGE, DF_GENRE_AUDIO},
		{DF_T_GENRE_HARDROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_HIGH_KEY, DF_GENRE_PHOTO},
		{DF_T_GENRE_HIGH_SPEED, DF_GENRE_PHOTO},
		{DF_T_GENRE_HIP_HOP, DF_GENRE_AUDIO},
		{DF_T_GENRE_HIP_HOP_RAP, DF_GENRE_AUDIO},
		{DF_T_GENRE_HOLIDAY, DF_GENRE_ANY},
		{DF_T_GENRE_HORROR, DF_GENRE_VIDEO},
		{DF_T_GENRE_HOUSE, DF_GENRE_AUDIO},
		{DF_T_GENRE_HUMOUR, DF_GENRE_ANY},
		{DF_T_GENRE_INDEPENDENT, DF_GENRE_VIDEO},
		{DF_T_GENRE_INDUSTRIAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_INSTRUMENTAL_POP, DF_GENRE_AUDIO},
		{DF_T_GENRE_INSTRUMENTAL_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_INSTRUMENTAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_JAZZ, DF_GENRE_AUDIO},
		{DF_T_GENRE_JAZZFUN, DF_GENRE_AUDIO},
		{DF_T_GENRE_JUNGLE, DF_GENRE_AUDIO},
		{DF_T_GENRE_KIDS_FAMILY, DF_GENRE_VIDEO},
		{DF_T_GENRE_KIDS, DF_GENRE_VIDEO},
		{DF_T_GENRE_KIRLIAN, DF_GENRE_PHOTO},
		{DF_T_GENRE_LANDSCAPE, DF_GENRE_PHOTO},
		{DF_T_GENRE_LATIN, DF_GENRE_AUDIO},
		{DF_T_GENRE_LIFESTYLE, DF_GENRE_PHOTO},
		{DF_T_GENRE_LO_FI, DF_GENRE_AUDIO},
		{DF_T_GENRE_LOMOGRAPHY, DF_GENRE_PHOTO},
		{DF_T_GENRE_LONG_EXPOSURE, DF_GENRE_PHOTO},
		{DF_T_GENRE_LOW_KEY, DF_GENRE_PHOTO},
		{DF_T_GENRE_MACRO, DF_GENRE_PHOTO},
		{DF_T_GENRE_MEDICAL, DF_GENRE_PHOTO},
		{DF_T_GENRE_MEDITATIVE, DF_GENRE_AUDIO},
		{DF_T_GENRE_METAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_MONOCHROME, DF_GENRE_PHOTO},
		{DF_T_GENRE_MUSIC_DOCUMENTARIES, DF_GENRE_VIDEO},
		{DF_T_GENRE_MUSIC_FEATURE_FILMS, DF_GENRE_VIDEO},
		{DF_T_GENRE_MUSICAL, DF_GENRE_AUDIO | DF_GENRE_VIDEO},
		{DF_T_GENRE_MUSICALS, DF_GENRE_VIDEO},
		{DF_T_GENRE_NARRATIVE, DF_GENRE_VIDEO | DF_GENRE_PHOTO},
		{DF_T_GENRE_NATIONAL_FOLK, DF_GENRE_AUDIO},
		{DF_T_GENRE_NATIVE_AMERICAN, DF_GENRE_AUDIO},
		{DF_T_GENRE_NEW_AGE, DF_GENRE_AUDIO},
		{DF_T_GENRE_NEW_WAVE, DF_GENRE_AUDIO},
		{DF_T_GENRE_NIGHT, DF_GENRE_PHOTO},
		{DF_T_GENRE_NOISE, DF_GENRE_AUDIO},
		{DF_T_GENRE_NONFICTION, DF_GENRE_VIDEO},
		{DF_T_GENRE_OLDIES, DF_GENRE_AUDIO},
		{DF_T_GENRE_OPERA, DF_GENRE_AUDIO},
		{DF_T_GENRE_OTHER, DF_GENRE_ANY},
		{DF_T_GENRE_PANORAMA, DF_GENRE_PHOTO},
		{DF_T_GENRE_PANORAMIC, DF_GENRE_PHOTO},
		{DF_T_GENRE_FILM_NOIR, DF_GENRE_VIDEO},
		{DF_T_GENRE_PHOTO_OP, DF_GENRE_PHOTO},
		{DF_T_GENRE_PHOTOBIOGRAPHY, DF_GENRE_PHOTO},
		{DF_T_GENRE_PHOTOJOURNALISM, DF_GENRE_PHOTO},
		{DF_T_GENRE_PHOTOWALKING, DF_GENRE_PHOTO},
		{DF_T_GENRE_PODCAST, DF_GENRE_AUDIO | DF_GENRE_VIDEO},
		{DF_T_GENRE_POLAROID, DF_GENRE_PHOTO},
		{DF_T_GENRE_POLKA, DF_GENRE_AUDIO},
		{DF_T_GENRE_POP, DF_GENRE_AUDIO},
		{DF_T_GENRE_POP_FUNK, DF_GENRE_AUDIO},
		{DF_T_GENRE_POP_FOLK, DF_GENRE_AUDIO},
		{DF_T_GENRE_PORN_GROOVE, DF_GENRE_AUDIO},
		{DF_T_GENRE_PORTRAIT, DF_GENRE_PHOTO},
		{DF_T_GENRE_POWER_BALLAD, DF_GENRE_AUDIO},
		{DF_T_GENRE_PRANKS, DF_GENRE_VIDEO},
		{DF_T_GENRE_PRIMUS, DF_GENRE_AUDIO},
		{DF_T_GENRE_PROGRESSIVE_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_PSYCHADELIC, DF_GENRE_AUDIO},
		{DF_T_GENRE_PSYCHEDELIC_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_PUNK_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_PUNK, DF_GENRE_AUDIO},
		{DF_T_GENRE_RANDB, DF_GENRE_AUDIO},
		{DF_T_GENRE_RAP, DF_GENRE_AUDIO},
		{DF_T_GENRE_RAVE, DF_GENRE_AUDIO},
		{DF_T_GENRE_REALITY_TV, DF_GENRE_VIDEO},
		{DF_T_GENRE_REGGAE, DF_GENRE_AUDIO},
		{DF_T_GENRE_RETRO, DF_GENRE_AUDIO | DF_GENRE_PHOTO},
		{DF_T_GENRE_REVIVAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_RHYTHMIC_SOUL, DF_GENRE_AUDIO},
		{DF_T_GENRE_ROCK_AND_ROLL, DF_GENRE_AUDIO},
		{DF_T_GENRE_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_ROMANCE, DF_GENRE_VIDEO},
		{DF_T_GENRE_SAMBA, DF_GENRE_AUDIO},
		{DF_T_GENRE_SATELLITE, DF_GENRE_PHOTO},
		{DF_T_GENRE_SATIRE, DF_GENRE_VIDEO},
		{DF_T_GENRE_SCIFI_AND_FANTASY, DF_GENRE_VIDEO},
		{DF_T_GENRE_SHORT_FILMS, DF_GENRE_VIDEO},
		{DF_T_GENRE_SHOW_TUNES, DF_GENRE_AUDIO},
		{DF_T_GENRE_SINGER_SONGWRITER, DF_GENRE_AUDIO},
		{DF_T_GENRE_SKA, DF_GENRE_AUDIO},
		{DF_T_GENRE_SLOW_JAM, DF_GENRE_AUDIO},
		{DF_T_GENRE_SLOW_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_SOCIAL, DF_GENRE_PHOTO},
		{DF_T_GENRE_SOFT_FOCUS, DF_GENRE_PHOTO},
		{DF_T_GENRE_SONATA, DF_GENRE_AUDIO},
		{DF_T_GENRE_SOUL, DF_GENRE_AUDIO},
		{DF_T_GENRE_SOUND_CLIP, DF_GENRE_AUDIO},
		{DF_T_GENRE_SOUNDTRACK, DF_GENRE_AUDIO | DF_GENRE_VIDEO},
		{DF_T_GENRE_SOUTHERN_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_SPACE, DF_GENRE_PHOTO},
		{DF_T_GENRE_SPECIAL_INTEREST, DF_GENRE_VIDEO},
		{DF_T_GENRE_SPEECH, DF_GENRE_AUDIO},
		{DF_T_GENRE_SPORTS, DF_GENRE_VIDEO | DF_GENRE_PHOTO},
		{DF_T_GENRE_STAR_TRAIL, DF_GENRE_PHOTO},
		{DF_T_GENRE_STILL_LIFE, DF_GENRE_PHOTO},
		{DF_T_GENRE_STOCK, DF_GENRE_PHOTO},
		{DF_T_GENRE_STREET, DF_GENRE_PHOTO},
		{DF_T_GENRE_SUBMINIATURE, DF_GENRE_PHOTO},
		{DF_T_GENRE_SWING, DF_GENRE_AUDIO},
		{DF_T_GENRE_SYMPHONIC_ROCK, DF_GENRE_AUDIO},
		{DF_T_GENRE_SYMPHONY, DF_GENRE_AUDIO},
		{DF_T_GENRE_TANGO, DF_GENRE_AUDIO},
		{DF_T_GENRE_TECHNO, DF_GENRE_AUDIO},
		{DF_T_GENRE_TECHNO_INDUSTRIAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_TEENS, DF_GENRE_VIDEO},
		{DF_T_GENRE_THRILLER, DF_GENRE_VIDEO},
		{DF_T_GENRE_TIME_LAPSE, DF_GENRE_VIDEO | DF_GENRE_PHOTO},
		{DF_T_GENRE_TOP40, DF_GENRE_AUDIO},
		{DF_T_GENRE_TRAILER, DF_GENRE_VIDEO},
		{DF_T_GENRE_TRANCE, DF_GENRE_AUDIO},
		{DF_T_GENRE_TRAVEL, DF_GENRE_VIDEO | DF_GENRE_PHOTO},
		{DF_T_GENRE_TRIBAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_TRIP_HOP, DF_GENRE_AUDIO},
		{DF_T_GENRE_ULTRAVIOLET, DF_GENRE_PHOTO},
		{DF_T_GENRE_UNDERWATER, DF_GENRE_PHOTO},
		{DF_T_GENRE_UNKNOWN, DF_GENRE_ANY},
		{DF_T_GENRE_URBAN, DF_GENRE_AUDIO | DF_GENRE_PHOTO},
		{DF_T_GENRE_VERNACULAR, DF_GENRE_PHOTO},
		{DF_T_GENRE_VINTAGE, DF_GENRE_PHOTO},
		{DF_T_GENRE_VOCAL, DF_GENRE_AUDIO},
		{DF_T_GENRE_WAR, DF_GENRE_VIDEO},
		{DF_T_GENRE_WESTERN, DF_GENRE_VIDEO},
		{DF_T_GENRE_WORLD, DF_GENRE_AUDIO},
		// clang-format on
	};

	df_array_clear(out_strings);
	const size_t count = sizeof table / sizeof table[0];
	if (df_array_reserve(out_strings, count) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < count; ++i)
	{
		if ((table[i].kind & kinds) != 0)
		{
			dd_string* const slot = df_array_push(out_strings);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = df_tt(table[i].id);
		}
	}

	return df_array_sort(out_strings, cmp_string_nocase, NULL);
}
