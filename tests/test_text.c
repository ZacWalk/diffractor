// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for text and localization (app_text, util_spell, po catalogs) -- translated month names,
// po catalog loading, plural form selection, and system spell checking. The C++ app's Hunspell cases - its custom
// dictionary file, downloaded dictionaries and their loading - have no counterpart: spelling is the system's checker
// (pf_spell_*), whose user dictionary is the system's own.

#include "app_text.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/messages.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "util_spell.h"

#include <stdio.h>

static void should_parse_translated_short_month(dd_test* t)
{
	/* Shipped catalogs carry short months that are not 3 bytes - ru/uk/ja/ko/zh for all 12, fr for 8. */
	txt_words w = *txt_words_english();
	w.month_short_oct = df_cs("\xd0\xbe\xd0\xba\xd1\x82"); /* ru, 6 bytes */
	w.month_short_jan = df_cs("janv");                     /* fr, 4 bytes */

	const int32_t oct = txt_month_of(&w, df_cs("\xd0\xbe\xd0\xba\xd1\x82"));
	const int32_t jan = txt_month_of(&w, df_cs("JANV"));

	df_expect_i32_eq(t, 10, oct, "6 byte translated short month", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, jan, "4 byte translated short month, case insensitive", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, txt_month_of(&w, df_cs("mar")), "ascii short month", __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, txt_month_of(&w, df_cs("May")), "long month", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_month_of(&w, df_cs("nope")), "non month", __FILE__, __LINE__);
}

static void should_format_plural_text(dd_test* t)
{
	uint8_t buf[DF_LINE_CAP];
	(void)df_text_set_language(df_cs("en"), NULL);

	df_expect_text_ieq(t, df_cs("1 item"),
	                   df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, 1, 0, dd_slice_of(buf, sizeof buf)), "singular",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("5 items"),
	                   df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, 5, 0, dd_slice_of(buf, sizeof buf)), "plural",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("0 items"),
	                   df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, 0, 0, dd_slice_of(buf, sizeof buf)), "zero",
	                   __FILE__, __LINE__);

	df_expect_text_ieq(t, df_cs("photo.jpg will be updated."),
	                   df_format_plural_named(DF_P_BE_UPDATED_FMT, df_cs("photo.jpg"), 1, 0, 0,
	                                          dd_slice_of(buf, sizeof buf)),
	                   "named singular", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("3 items will be updated."),
	                   df_format_plural_named(DF_P_BE_UPDATED_FMT, df_cs("photo.jpg"), 3, 0, 0,
	                                          dd_slice_of(buf, sizeof buf)),
	                   "named plural", __FILE__, __LINE__);
}

static void should_load_po(dd_test* t)
{
	uint8_t exe_buf[DF_PATH_CAP];
	dd_string exe = df_string_empty();
	if (!DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_EXECUTABLE, dd_slice_of(exe_buf, sizeof exe_buf), &exe, NULL)))
	{
		return;
	}

	char lang_path[DF_PATH_CAP];
	const int n = snprintf(lang_path, sizeof lang_path, "%.*s/languages/de.po", (int)exe.len, (const char*)exe.p);
	if (!DD_EXPECT(t, n > 0 && (size_t)n < sizeof lang_path))
	{
		return;
	}

	df_po_load_result po;
	df_po_load_result_init(&po);
	if (DD_EXPECT_OK(t, df_load_po(df_cs(lang_path), &po, NULL)))
	{
		const df_po_entry_view view = {(const df_po_entry*)po.entries.p, po.entries.count};
		if (DD_EXPECT_OK(t, df_text_load_lang(df_cs("de.po"), view, NULL)))
		{
			df_expect_text_ieq(t, df_cs("Datenbank bereinigen und neu indexieren.\nAlle Daten werden regeneriert."),
			                   df_tt(DF_T_RESET_DATABASE), "reset_database", __FILE__, __LINE__);
		}
	}
	(void)df_text_set_language(df_cs("en"), NULL);
	df_po_load_result_free(&po);
}

static void should_keep_interned_translations_across_languages(dd_test* t)
{
	const df_po_entry entries[] = {{.id = df_tt(DF_T_COMMAND_COPY), .str = df_cs("Übertragen")}};
	const df_po_entry_view view = {entries, 1};
	const df_interned english = df_interned_of(df_tt(DF_T_COMMAND_COPY));
	if (DD_EXPECT_OK(t, df_text_load_lang(df_cs("de.po"), view, NULL)))
	{
		const df_interned german = df_interned_of(df_tt(DF_T_COMMAND_COPY));
		df_expect_bool_eq(t, false, df_interned_eq(english, german), "a translation is its own text", __FILE__,
		                  __LINE__);
		(void)df_text_set_language(df_cs("en"), NULL);
		df_expect_text_eq(t, df_cs("Übertragen"), df_interned_text(german), "held after the language changed", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, df_interned_eq(english, df_interned_of(df_tt(DF_T_COMMAND_COPY))),
		                  "English is English again", __FILE__, __LINE__);
	}
	(void)df_text_set_language(df_cs("en"), NULL);
}

static void should_word_platform_messages_for_the_application(dd_test* t)
{
	(void)df_text_set_language(df_cs("en"), NULL);
	const ui_messages* const en = ui_messages_text();
	df_expect_text_eq(t, df_cs("ctrl"), en->keyboard_control, "default ctrl", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("del"), en->keyboard_del, "default del", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("F5"), en->keyboard_f5, "default F5", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Undo"), en->menu_undo, "default Undo", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Copy"), en->menu_copy, "default Copy", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Select All"), en->menu_select_all, "default Select All", __FILE__, __LINE__);

	const df_po_entry entries[] = {
		{.id = df_cs("ctrl"), .str = df_cs("Strg")},
		{.id = df_cs("del"), .str = df_cs("Entf")},
		{.id = df_cs("Undo"), .str = df_cs("Rückgängig")},
	};
	const df_po_entry_view view = {entries, sizeof entries / sizeof entries[0]};
	if (DD_EXPECT_OK(t, df_text_load_lang(df_cs("de.po"), view, NULL)))
	{
		char kbuf[64];
		df_expect_text_eq(t, df_cs("Strg+Entf"),
		                  ui_key_text(UI_MOD_CTRL | UI_KEY_DELETE, dd_slice_of(kbuf, sizeof kbuf)),
		                  "translated key text", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Rückgängig"), ui_messages_text()->menu_undo, "translated Undo", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Copy"), ui_messages_text()->menu_copy, "untranslated field keeps English", __FILE__,
		                  __LINE__);
	}
	(void)df_text_set_language(df_cs("en"), NULL);
	df_expect_text_eq(t, df_cs("ctrl"), ui_messages_text()->keyboard_control, "restored English", __FILE__, __LINE__);
}

static void should_select_slavic_plural_forms(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".po"), dd_slice_of(path_buf, sizeof path_buf));
	static const char po_text[] = "msgid \"one apple\"\n"
								  "msgid_plural \"{count} apples\"\n"
								  "msgstr[0] \"jedno jablko\"\n"
								  "msgstr[1] \"{count} jablka\"\n"
								  "msgstr[2] \"{count} jablek\"\n"
								  "msgid \"{count} item\"\n"
								  "msgid_plural \"{count} items\"\n"
								  "msgstr[0] \"{count} polozka\"\n"
								  "msgstr[1] \"{count} polozky\"\n"
								  "msgstr[2] \"{count} polozek\"\n";
	if (!DD_EXPECT(t, df_test_write_file(path, dd_view_u8_make((const uint8_t*)po_text, sizeof po_text - 1))))
	{
		return;
	}

	df_po_load_result po;
	df_po_load_result_init(&po);
	if (!DD_EXPECT_OK(t, df_load_po(path, &po, NULL)))
	{
		df_po_load_result_free(&po);
		return;
	}

	df_expect_i32_eq(t, 2, (int32_t)po.entries.count, "entry count", __FILE__, __LINE__);
	const df_po_entry* first = (const df_po_entry*)df_array_at(&po.entries, 0);
	df_expect_text_ieq(t, df_cs("jedno jablko"), first->str, "msgstr[0]", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} jablka"), first->str_plural, "msgstr[1]", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)first->str_extra_count, "extra form count", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} jablek"), first->str_extra[0], "msgstr[2] captured", __FILE__, __LINE__);

	const df_po_entry_view view = {(const df_po_entry*)po.entries.p, po.entries.count};

	/* Czech uses three forms: one (1), few (2-4), many (0, 5+, ...). */
	if (DD_EXPECT_OK(t, df_text_load_lang(df_cs("cs.po"), view, NULL)))
	{
		df_expect_i32_eq(t, 0, df_text_plural_index(1), "cs form for 1", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, df_text_plural_index(2), "cs form for 2", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, df_text_plural_index(4), "cs form for 4", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2, df_text_plural_index(5), "cs form for 5", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2, df_text_plural_index(11), "cs form for 11", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("{count} polozek"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 5),
		                   "an extra plural form is published", __FILE__, __LINE__);
	}

	/* Russian shares three forms but its form 0 also covers 21, 31, ...; clamped to plural form. */
	if (DD_EXPECT_OK(t, df_text_load_lang(df_cs("ru.po"), view, NULL)))
	{
		df_expect_i32_eq(t, 0, df_text_plural_index(1), "ru form for 1", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, df_text_plural_index(2), "ru form for 2", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2, df_text_plural_index(5), "ru form for 5", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, df_text_plural_index(21), "ru form for 21 clamped", __FILE__, __LINE__);
	}

	/* Unlisted languages keep the binary one/plural behavior. */
	if (DD_EXPECT_OK(t, df_text_load_lang(df_cs("de.po"), view, NULL)))
	{
		df_expect_i32_eq(t, 0, df_text_plural_index(1), "de form for 1", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, df_text_plural_index(2), "de form for 2", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, df_text_plural_index(5), "de form for 5", __FILE__, __LINE__);
	}

	(void)df_text_set_language(df_cs("en"), NULL);
	df_expect_i32_eq(t, 1, df_text_plural_index(5), "clear restores binary plural rule", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} items"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 5),
	                   "clear drops extra plural forms", __FILE__, __LINE__);

	df_po_load_result_free(&po);
}

static void should_clear_duplicate_text_instances(dd_test* t)
{
	df_po_entry entries[2];
	memset(entries, 0, sizeof entries);
	entries[0].id = df_cs("Print");
	entries[0].str = df_cs("Druck");
	entries[1].id = df_cs("{count} item");
	entries[1].id_plural = df_cs("{count} items");
	entries[1].str = df_cs("{count} Ding");
	entries[1].str_plural = df_cs("{count} Dinge");
	entries[1].str_extra[0] = df_cs("{count} Dingern");
	entries[1].str_extra_count = 1;

	const df_po_entry_view view = {entries, 2};
	if (!DD_EXPECT_OK(t, df_text_load_lang(df_cs("cs.po"), view, NULL)))
	{
		return;
	}

	df_expect_text_ieq(t, df_cs("Druck"), df_tt(DF_T_COMMAND_PRINT), "first Print instance is translated", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Druck"), df_tt(DF_T_PRINT_TITLE), "second Print instance is translated", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("{count} Ding"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 1),
	                   "plural singular form is translated", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} Dinge"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 2),
	                   "plural primary form is translated", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} Dingern"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 5),
	                   "extra plural form is translated", __FILE__, __LINE__);

	(void)df_text_set_language(df_cs("en"), NULL);

	df_expect_text_ieq(t, df_cs("Print"), df_tt(DF_T_COMMAND_PRINT), "first Print instance returns to English",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Print"), df_tt(DF_T_PRINT_TITLE), "second Print instance returns to English", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("{count} item"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 1),
	                   "plural singular form returns to English", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} items"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 2),
	                   "plural primary form returns to English", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("{count} items"), df_plural_form(DF_P_TITLE_ITEM_COUNT_FMT, 5),
	                   "extra plural forms are cleared", __FILE__, __LINE__);
}

static void check_po_plural_case(dd_test* t, const char* indexed_line, bool expect_no_errors, size_t expected_extra,
                                 const char* msg)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".po"), dd_slice_of(path_buf, sizeof path_buf));
	char body[512];
	const int n = snprintf(body, sizeof body,
	                       "msgid \"one apple\"\n"
	                       "msgid_plural \"{count} apples\"\n"
	                       "msgstr[0] \"one apple\"\n"
	                       "msgstr[1] \"{count} apples\"\n"
	                       "%s\n",
	                       indexed_line);
	if (!DD_EXPECT(t, n > 0 && (size_t)n < sizeof body))
	{
		return;
	}
	if (!DD_EXPECT(t, df_test_write_file(path, dd_view_u8_make((const uint8_t*)body, (size_t)n))))
	{
		return;
	}

	df_po_load_result report;
	df_po_load_result_init(&report);
	if (DD_EXPECT_OK(t, df_load_po_report(path, &report, NULL)))
	{
		df_expect_bool_eq(t, expect_no_errors, report.errors.count == 0, msg, __FILE__, __LINE__);
		if (report.entries.count > 0)
		{
			const df_po_entry* entry = (const df_po_entry*)df_array_at(&report.entries, 0);
			df_expect_size_eq(t, expected_extra, entry->str_extra_count, msg, __FILE__, __LINE__);
		}
	}
	df_po_load_result_free(&report);
}

static void should_reject_unsupported_plural_indices(dd_test* t)
{
	check_po_plural_case(t, "msgstr[2] \"{count} apples many\"", true, 1, "highest supported plural index is accepted");
	check_po_plural_case(t, "msgstr[3] \"{count} apples fourth\"", true, 2, "shipped fourth plural index is accepted");
	check_po_plural_case(t, "msgstr[4] \"{count} apples unsupported\"", false, 0,
	                     "one beyond supported plural index is rejected");
	check_po_plural_case(t, "msgstr[2147483647] \"{count} apples huge\"", false, 0,
	                     "large plural index is rejected before allocation");
	check_po_plural_case(t, "msgstr[-1] \"{count} apples negative\"", false, 0, "negative plural index is rejected");
	check_po_plural_case(t, "msgstr[2x] \"{count} apples malformed\"", false, 0, "malformed plural index is rejected");
}

static void should_check_spelling(dd_test* t)
{
	df_spell_lazy_load();

	df_expect_bool_eq(t, true, df_spell_check(df_cs("photograph")), "a dictionary word is valid", __FILE__, __LINE__);

	if (!df_spell_is_ready())
	{
		df_expect_bool_eq(t, true, df_spell_check(df_cs("qwertyuiopasdfgh")), "no dictionary means no misspelling",
		                  __FILE__, __LINE__);
		df_spell_reset();
		return;
	}

	df_expect_bool_eq(t, false, df_spell_check(df_cs("qwertyuiopasdfgh")), "a nonsense word is not valid", __FILE__,
	                  __LINE__);

	uint8_t storage[2048];
	dd_string suggestions[16];
	size_t count = 0;
	if (DD_EXPECT_OK(t, df_spell_suggest(df_cs("photograpg"), dd_slice_of(storage, sizeof storage),
	                                     (dd_slice_string){suggestions, 16}, &count)))
	{
		df_expect_bool_eq(t, true, count > 0, "a near miss produces suggestions", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, df_spell_check(df_cs("Photograph")), "capitalisation is accepted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_spell_check(df_cs("photographs")), "an inflected form is accepted", __FILE__,
	                  __LINE__);
	df_spell_reset();
}

static const dd_test_case text_cases[] = {
	{"Should parse translated short month", should_parse_translated_short_month},
	{"Should format plural text", should_format_plural_text},
	{"Should load po", should_load_po},
	{"Should word platform messages for the application", should_word_platform_messages_for_the_application},
	{"Should keep interned translations across languages", should_keep_interned_translations_across_languages},
	{"Should select Slavic plural forms", should_select_slavic_plural_forms},
	{"Should clear duplicate text instances", should_clear_duplicate_text_instances},
	{"Should reject unsupported plural indices", should_reject_unsupported_plural_indices},
	{"Should check spelling", should_check_spelling},
};

const dd_test_suite df_test_text_suite = {
	"text",
	text_cases,
	sizeof text_cases / sizeof text_cases[0],
};
