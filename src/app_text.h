// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Localized text strings and translations. Every user-visible text has an id (app_text_ids.h, generated from
// the C++ app_text_t's members) and English (app_text_english.c); a .po catalog from exe/languages replaces what df_tt
// answers, with plural forms by the language's rule. Translated text is published as the C++ published it: storage is
// only appended to while the process runs, so a worker formatting text across a language switch reads the old string or
// the new, never one being rewritten. Formats keep the C++'s placeholders - "{}" in order, and named ones such as
// "{count}", "{first-name}", "{other}" - and df_format fills them.

#ifndef DF_APP_TEXT_H
#define DF_APP_TEXT_H

#include "df_base.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/text/strings.h"

#include "app_text_ids.h"

/* ---- Texts --------------------------------------------------------------------------------------------------- */

/* Text id in the language now chosen: its translation where the catalog has one, else its English. Valid for the
   process. Any thread. DF_TEXT_EMPTY and an id past the table answer empty. */
dd_string df_tt(df_text_id id);

/* The table of every text by id, as df_tt answers them - entry 0 empty - for ui_app_def.strings (a ui_def's .label
   names its text by id). Updated in place when the language changes; the window is then drawn again. UI thread. */
const dd_string* df_text_table(void);

/* The month names and the booleans in the language now chosen, for libdesktop's date and number text (txt_words):
   what a date typed or shown in the user's language is parsed and written with. Valid for the process. Any thread. */
const txt_words* df_words(void);

/* The form of plural text id for count, in the language now chosen: its plural rule picks among the catalog's forms,
   or English's one and plural. Any thread. */
dd_string df_plural_form(df_plural_id id, int64_t count);

/* ---- Formatting ---------------------------------------------------------------------------------------------- */

/* What fills a placeholder. */
typedef enum df_fmt_kind
{
	DF_FMT_TEXT,  /* text */
	DF_FMT_INT,   /* i, as C++'s std::format gave it: no grouping */
	DF_FMT_COUNT, /* i, grouped by thousands as platform::format_number gave it: 12,345 */
	DF_FMT_SIZE,  /* u bytes, as a size: 1.2 MB (C++'s file_size::str()) */
	DF_FMT_DOUBLE /* d, with `digits` decimals */
} df_fmt_kind;

/* One value for a placeholder: positional where name is empty ("{}" takes the next positional value in turn), named
   otherwise ("{count}" takes the value named "count"). */
typedef struct df_fmt_arg
{
	dd_string name;
	uint32_t kind; /* df_fmt_kind */
	int32_t digits;
	dd_string text;
	int64_t i;
	uint64_t u;
	double d;
} df_fmt_arg;

typedef struct df_fmt_args
{
	const df_fmt_arg* p;
	size_t len;
} df_fmt_args;

static inline df_fmt_arg df_arg_text(dd_string text)
{
	df_fmt_arg a;
	memset(&a, 0, sizeof a);
	a.kind = DF_FMT_TEXT;
	a.text = text;
	return a;
}

static inline df_fmt_arg df_arg_int(int64_t value)
{
	df_fmt_arg a;
	memset(&a, 0, sizeof a);
	a.kind = DF_FMT_INT;
	a.i = value;
	return a;
}

static inline df_fmt_arg df_arg_count(int64_t value)
{
	df_fmt_arg a;
	memset(&a, 0, sizeof a);
	a.kind = DF_FMT_COUNT;
	a.i = value;
	return a;
}

static inline df_fmt_arg df_arg_size(uint64_t bytes)
{
	df_fmt_arg a;
	memset(&a, 0, sizeof a);
	a.kind = DF_FMT_SIZE;
	a.u = bytes;
	return a;
}

static inline df_fmt_arg df_arg_double(double value, int32_t digits)
{
	df_fmt_arg a;
	memset(&a, 0, sizeof a);
	a.kind = DF_FMT_DOUBLE;
	a.d = value;
	a.digits = digits;
	return a;
}

/* value, named: {name} takes it. name is a literal such as "count". */
static inline df_fmt_arg df_arg_named(const char* name, df_fmt_arg value)
{
	value.name = dd_string_cstr(name);
	return value;
}

/* fmt with its placeholders filled from args, written into out and returned as a view of it, cut where it does not fit
   (at a character's boundary, followed by a zero). A placeholder with no value is left as it is. "{{" and "}}" are a
   brace. Any thread. */
dd_string df_format(dd_string fmt, df_fmt_args args, dd_slice_u8 out);

/* df_format with one or two positional texts: the common case, df_format1(df_tt(DF_T_X_FMT), name, out). */
dd_string df_format1(dd_string fmt, dd_string a, dd_slice_u8 out);
dd_string df_format2(dd_string fmt, dd_string a, dd_string b, dd_slice_u8 out);

/* C++'s format_plural_text(fmt, count, of_total): the form for count, with {count} (grouped), {total} (of_total where it
   is not 0) and {} filled. */
dd_string df_format_plural(df_plural_id id, int64_t count, int64_t of_total, dd_slice_u8 out);

/* C++'s format_plural_text(fmt, first_name, count, size, of_total): as df_format_plural, and {first-name}, {other}
   (count - 1) and {size} too. */
dd_string df_format_plural_named(df_plural_id id, dd_string first_name, int64_t count, uint64_t size, int64_t of_total,
                                 dd_slice_u8 out);

/* ---- Languages ----------------------------------------------------------------------------------------------- */

/* Loads the catalog of language (a code: "de", "pt-br") from the running program's languages folder and makes it the
   language df_tt answers in; "en" or empty is English. The previous strings stay valid. UI thread, before the window
   is drawn again. */
dd_status df_text_set_language(dd_string language, dd_error* error);

/* The language now chosen: its code, "en" for English. */
dd_string df_text_language(void);

/* Installed catalog codes, excluding built-in English. Cached at startup for the language menu. UI thread. */
dd_view_string df_text_languages(void);

/* The plural form index (0-based) count takes in the language now chosen: C++'s app_text_t::plural_form. */
int32_t df_text_plural_index(int64_t count);

/* ---- PO catalogs --------------------------------------------------------------------------------------------- */

enum
{
	DF_MAX_SUPPORTED_PLURAL_FORMS = 4,
	DF_MAX_SUPPORTED_PLURAL_INDEX = DF_MAX_SUPPORTED_PLURAL_FORMS - 1,
	DF_PO_EXTRA_FORMS_MAX = DF_MAX_SUPPORTED_PLURAL_FORMS - 2
};

/* One entry from a .po catalog. Its strings live in the owning df_po_load_result's arena. */
typedef struct df_po_entry
{
	dd_string id;
	dd_string str;
	dd_string id_plural;
	dd_string str_plural;
	dd_string str_extra[DF_PO_EXTRA_FORMS_MAX]; /* msgstr[2], msgstr[3] */
	size_t str_extra_count;
} df_po_entry;

typedef struct df_po_entry_view
{
	const df_po_entry* p;
	size_t len;
} df_po_entry_view;

typedef struct df_po_parse_error
{
	size_t line;
	dd_string message;
} df_po_parse_error;

typedef struct df_po_load_result
{
	df_array entries; /* df_po_entry */
	df_array errors;  /* df_po_parse_error */
	dd_arena arena;   /* holds all strings referenced by entries and errors */
} df_po_load_result;

void df_po_load_result_init(df_po_load_result* r);
void df_po_load_result_free(df_po_load_result* r);

/* Reads and parses the .po file at lang_file into *out (initialized by this call; caller frees with
   df_po_load_result_free). Parse errors are recorded in out->errors with 1-based line numbers. */
dd_status df_load_po_report(dd_string lang_file, df_po_load_result* out, dd_error* error);

/* As df_load_po_report, and logs each parse error via df_log. */
dd_status df_load_po(dd_string lang_file, df_po_load_result* out, dd_error* error);

/* Reads an installed translation without publishing it. Free the result on success. Any thread. */
dd_status df_text_read_catalog(dd_string language, df_po_load_result* out, dd_error* error);

/* Applies a loaded catalog for lang_code (e.g. "de", "cs", or "de.po") and publishes the immutable table.
   UI thread. */
dd_status df_text_load_lang(dd_string lang_code, df_po_entry_view entries, dd_error* error);

/* ---- Language names, media track names, and helpers ---------------------------------------------------------- */

/* Strips any "//scope" disambiguation suffix from result. Returns a view into result. */
dd_string df_tt_prep(dd_string result);

/* Display name for an ISO 639-1 or 639-2 language code (e.g. "de" -> "Deutsch (German)"), or code if unknown.
   Returned view is static when known, or code itself when unknown. */
dd_string df_language_name(dd_string code);

typedef struct df_av_stream_info df_av_stream_info;
typedef struct df_subtitle_offer df_subtitle_offer;

/* Formats an audio stream's menu label into out and returns a view of it. Any thread. */
dd_string df_format_audio_stream_name(const df_av_stream_info* stream, int32_t audio_track_number, dd_slice_u8 out);

/* Formats a subtitle offer's menu label into out and returns a view of it. Any thread. */
dd_string df_format_subtitle_name(const df_subtitle_offer* offer, int32_t subtitle_number, dd_slice_u8 out);

/* Formats the invalid-filename error message with disallowed characters into out. Any thread. */
dd_string df_format_invalid_name_message(dd_string name, dd_slice_u8 out);

/* ---- Wastebasket words --------------------------------------------------------------------------------------- */

/* Whether Delete moves items to Trash (Linux) rather than the Recycle Bin (Windows). */
bool df_wastebasket_is_trash(sys_os_family family);

/* Chooses between the Recycle Bin and Trash text ids for the running platform. */
df_text_id df_wastebasket_text(df_text_id recycle_bin, df_text_id trash);
df_plural_id df_wastebasket_plural(df_plural_id recycle_bin, df_plural_id trash);

/* ---- Translation lookup and genres --------------------------------------------------------------------------- */

/* Which media a known genre name belongs to, so a picker offers only relevant genres. */
typedef enum df_genre_kind
{
	DF_GENRE_NONE = 0,
	DF_GENRE_AUDIO = 1u << 0,
	DF_GENRE_VIDEO = 1u << 1,
	DF_GENRE_PHOTO = 1u << 2,
	DF_GENRE_ANY = DF_GENRE_AUDIO | DF_GENRE_VIDEO | DF_GENRE_PHOTO
} df_genre_kind;

/* Looks up English text (with optional scope) in the active translation table and writes the prepared string
   (stripped of "//scope") into out. Any thread. */
dd_string df_translate_text(dd_string text, dd_string scope, dd_slice_u8 out);

/* Appends each original string in texts and its translated form (with optional scope) to out_strings (an initialized
   df_array of dd_string), deduplicated case-insensitively and interned with df_intern. */
dd_status df_add_translate_text(dd_view_string texts, dd_string scope, df_array* out_strings);

/* Fills out_strings (an initialized df_array of dd_string) with the translated, case-insensitively sorted names
   of built-in genres matching any bit in kinds. */
dd_status df_known_genres(uint32_t kinds, df_array* out_strings);

/* ---- Validation CLI ------------------------------------------------------------------------------------------ */

/* Implements the /validate-po command-line mode: validates all .po files in the running executable's languages
   folder, prints a report to stdout via sys_console_write_text, and returns 0 if all pass without structural issues
   or 1 otherwise. */
int32_t df_validate_po(void);

#endif
