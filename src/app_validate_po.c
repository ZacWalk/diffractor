// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements the /validate-po command line option. Validates the
// translation .po files in the languages folder against the strings registered
// in app_text (see app_text_english.c), reporting entries that are needed but missing,
// present but no longer needed, untranslated, duplicated, or have a mismatched
// plural form. Invoked headless via /validate-po.

#include "app_text.h"

#include "libdesktop/sys/console.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/messages.h"

#include <stdio.h>

typedef struct po_report
{
	char file[DF_NAME_CAP];
	size_t file_len;
	df_array missing;         /* dd_string (static from df_text_english/df_plural_english) */
	df_array not_needed;      /* dd_string (into loaded.arena) */
	df_array untranslated;    /* dd_string (static) */
	df_array plural_mismatch; /* dd_string (static) */
	df_array duplicates;      /* dd_string (into loaded.arena) */
	df_array parse_errors;    /* dd_string (into report_arena) */
	dd_arena report_arena;
} po_report;

static void po_report_init(po_report* r)
{
	memset(r->file, 0, sizeof r->file);
	r->file_len = 0;
	df_array_init(&r->missing, sizeof(dd_string));
	df_array_init(&r->not_needed, sizeof(dd_string));
	df_array_init(&r->untranslated, sizeof(dd_string));
	df_array_init(&r->plural_mismatch, sizeof(dd_string));
	df_array_init(&r->duplicates, sizeof(dd_string));
	df_array_init(&r->parse_errors, sizeof(dd_string));
	dd_arena_init_growable(&r->report_arena, df_alloc(), 4096);
}

static void po_report_free(po_report* r)
{
	df_array_free(&r->missing);
	df_array_free(&r->not_needed);
	df_array_free(&r->untranslated);
	df_array_free(&r->plural_mismatch);
	df_array_free(&r->duplicates);
	df_array_free(&r->parse_errors);
	dd_arena_free(&r->report_arena);
}

static bool po_report_has_structural_issues(const po_report* r)
{
	return r->missing.count > 0 || r->not_needed.count > 0 || r->plural_mismatch.count > 0 || r->duplicates.count > 0 ||
	       r->parse_errors.count > 0;
}

static void push_str(df_array* arr, dd_string s)
{
	dd_string* const slot = df_array_push(arr);
	if (slot != NULL)
	{
		*slot = s;
	}
}

static void console_print(dd_string s)
{
	dd_error err = {0};
	(void)sys_console_write_text(SYS_STREAM_OUT, s, &err);
}

static void console_printf_line(const char* text, size_t len)
{
	console_print(dd_string_make((const uint8_t*)text, len));
}

static void check_needed_id(const dd_string id, const df_hash* const po_by_id, df_hash* const needed,
                            po_report* const report)
{
	if (id.len == 0)
	{
		return;
	}
	const uint64_t key = df_hash_string(id);
	(void)df_hash_put(needed, key, 1);

	uint64_t ptr = 0;
	if (!df_hash_get(po_by_id, key, &ptr))
	{
		push_str(&report->missing, id);
	}
	else
	{
		const df_po_entry* const e = (const df_po_entry*)(uintptr_t)ptr;
		if (e->str.len == 0)
		{
			push_str(&report->untranslated, id);
		}
	}
}

static void validate_one(dd_string lang_path, dd_string file_name, df_po_load_result* loaded, po_report* report)
{
	po_report_init(report);
	const dd_string copied = df_text_copy(dd_slice_of((uint8_t*)report->file, sizeof report->file), file_name);
	report->file_len = copied.len;

	dd_error err = {0};
	if (df_load_po_report(lang_path, loaded, &err) != DD_OK)
	{
		return;
	}

	const df_po_parse_error* const errs = (const df_po_parse_error*)loaded->errors.p;
	for (size_t i = 0; i < loaded->errors.count; ++i)
	{
		char msg_buf[DF_LINE_CAP];
		const int n = snprintf(msg_buf, sizeof msg_buf, "line %zu: %.*s", errs[i].line, (int)errs[i].message.len,
		                       (const char*)errs[i].message.p);
		if (n > 0)
		{
			uint8_t* const dst = dd_arena_alloc_uninit(&report->report_arena, (size_t)n, 1);
			if (dst != NULL)
			{
				memcpy(dst, msg_buf, (size_t)n);
				push_str(&report->parse_errors, dd_string_make(dst, (size_t)n));
			}
		}
	}

	df_hash po_by_id;
	df_hash needed;
	df_hash_init(&po_by_id);
	df_hash_init(&needed);

	const df_po_entry* const entries = (const df_po_entry*)loaded->entries.p;
	for (size_t i = 0; i < loaded->entries.count; ++i)
	{
		const df_po_entry* const e = &entries[i];
		if (e->id.len == 0)
		{
			continue;
		}
		const uint64_t key = df_hash_string(e->id);
		uint64_t existing = 0;
		if (df_hash_get(&po_by_id, key, &existing))
		{
			push_str(&report->duplicates, e->id);
		}
		else
		{
			(void)df_hash_put(&po_by_id, key, (uint64_t)(uintptr_t)e);
		}
	}

	for (size_t i = 1; i < DF_TEXT_COUNT; ++i)
	{
		check_needed_id(df_text_english[i], &po_by_id, &needed, report);
	}

	const txt_words* const tw = txt_words_english();
	const dd_string word_ids[] = {
		tw->month_january,   tw->month_february,  tw->month_march,     tw->month_april,     tw->month_may,
		tw->month_june,      tw->month_july,      tw->month_august,    tw->month_september, tw->month_october,
		tw->month_november,  tw->month_december,  tw->month_short_jan, tw->month_short_feb, tw->month_short_mar,
		tw->month_short_apr, tw->month_short_may, tw->month_short_jun, tw->month_short_jul, tw->month_short_aug,
		tw->month_short_sep, tw->month_short_oct, tw->month_short_nov, tw->month_short_dec, tw->text_true,
		tw->text_false,
	};
	for (size_t i = 0; i < sizeof word_ids / sizeof word_ids[0]; ++i)
	{
		check_needed_id(word_ids[i], &po_by_id, &needed, report);
	}

	ui_messages_install(NULL);
	const ui_messages* const um = ui_messages_text();
	const dd_string ui_ids[] = {
		um->keyboard_alt,    um->keyboard_meta,  um->keyboard_backspace, um->keyboard_control,  um->keyboard_del,
		um->keyboard_down,   um->keyboard_end,   um->keyboard_enter,     um->keyboard_escape,   um->keyboard_f1,
		um->keyboard_f2,     um->keyboard_f3,    um->keyboard_f4,        um->keyboard_f5,       um->keyboard_f6,
		um->keyboard_f7,     um->keyboard_f8,    um->keyboard_f9,        um->keyboard_f10,      um->keyboard_f11,
		um->keyboard_f12,    um->keyboard_home,  um->keyboard_insert,    um->keyboard_left,     um->keyboard_next,
		um->keyboard_oem_4,  um->keyboard_oem_6, um->keyboard_oem_minus, um->keyboard_oem_plus, um->keyboard_prior,
		um->keyboard_right,  um->keyboard_shift, um->keyboard_space,     um->keyboard_tab,      um->keyboard_up,
		um->menu_undo,       um->menu_cut,       um->menu_copy,          um->menu_paste,        um->menu_delete,
		um->menu_select_all,
	};
	for (size_t i = 0; i < sizeof ui_ids / sizeof ui_ids[0]; ++i)
	{
		check_needed_id(ui_ids[i], &po_by_id, &needed, report);
	}

	for (size_t i = 1; i < DF_PLURAL_COUNT; ++i)
	{
		const dd_string id = df_plural_english[i].one;
		const dd_string id_plural = df_plural_english[i].plural;
		if (id.len == 0)
		{
			continue;
		}
		const uint64_t key = df_hash_string(id);
		(void)df_hash_put(&needed, key, 1);

		uint64_t ptr = 0;
		if (!df_hash_get(&po_by_id, key, &ptr))
		{
			push_str(&report->missing, id);
		}
		else
		{
			const df_po_entry* const e = (const df_po_entry*)(uintptr_t)ptr;
			if (!dd_string_eq(e->id_plural, id_plural))
			{
				push_str(&report->plural_mismatch, id);
			}
			if (e->str.len == 0 || e->str_plural.len == 0)
			{
				push_str(&report->untranslated, id);
			}
		}
	}

	for (size_t i = 0; i < loaded->entries.count; ++i)
	{
		const df_po_entry* const e = &entries[i];
		if (e->id.len == 0)
		{
			continue;
		}
		uint64_t dummy = 0;
		if (!df_hash_get(&needed, df_hash_string(e->id), &dummy))
		{
			push_str(&report->not_needed, e->id);
		}
	}

	df_hash_free(&po_by_id);
	df_hash_free(&needed);
}

static void print_list(const char* label, const df_array* items, char* buf, size_t cap)
{
	if (items->count == 0)
	{
		return;
	}
	const int hdr = snprintf(buf, cap, "  %s: %zu\n", label, items->count);
	if (hdr > 0)
	{
		console_print(df_cs(buf));
	}
	const dd_string* const strs = (const dd_string*)items->p;
	for (size_t i = 0; i < items->count; ++i)
	{
		const int n = snprintf(buf, cap, "    msgid \"%.*s\"\n", (int)strs[i].len, (const char*)strs[i].p);
		if (n > 0)
		{
			console_print(df_cs(buf));
		}
	}
}

typedef struct po_validator_scratch
{
	uint8_t exe[DF_PATH_CAP];
	uint8_t folder[DF_PATH_CAP];
	uint8_t file[DF_PATH_CAP];
	uint8_t names[16 * 1024];
	char message[DF_MESSAGE_CAP];
} po_validator_scratch;

static bool validate_and_print(dd_string lang_folder, dd_string fname, po_validator_scratch* work)
{
	const dd_string lang_path = df_path_combine(lang_folder, fname, dd_slice_of(work->file, sizeof work->file));
	df_po_load_result loaded;
	po_report report;
	validate_one(lang_path, fname, &loaded, &report);

	char sec_hdr[DF_NAME_CAP + 32];
	const int sn = snprintf(sec_hdr, sizeof sec_hdr, "==== %.*s ====\n", (int)report.file_len, report.file);
	if (sn > 0)
	{
		console_printf_line(sec_hdr, (size_t)sn);
	}

	char* const msg = work->message;
	const size_t msg_cap = sizeof work->message;
	print_list("Missing (needed by app_text_english.c but absent)", &report.missing, msg, msg_cap);
	print_list("Not needed (present but not in app_text_english.c)", &report.not_needed, msg, msg_cap);
	print_list("Duplicate msgid", &report.duplicates, msg, msg_cap);
	print_list("Parse errors", &report.parse_errors, msg, msg_cap);
	print_list("Plural mismatch (msgid_plural differs from app_text_english.c)", &report.plural_mismatch, msg, msg_cap);
	print_list("Untranslated (empty translation)", &report.untranslated, msg, msg_cap);

	const bool issues = po_report_has_structural_issues(&report);
	if (!issues && report.untranslated.count == 0)
	{
		console_print(df_cs("  OK\n"));
	}
	console_print(df_cs("\n"));
	po_report_free(&report);
	df_po_load_result_free(&loaded);
	return issues;
}

static int32_t validate_po(po_validator_scratch* work)
{
	dd_string exe_path = df_string_empty();
	dd_error err = {0};
	if (sys_executable_path(dd_slice_of(work->exe, sizeof work->exe), &exe_path, &err) != DD_OK)
	{
		console_print(df_cs("ERROR: could not determine executable path\n"));
		return 1;
	}

	const dd_string app_folder = sys_path_folder(exe_path);
	const dd_string lang_folder = df_path_combine(app_folder, df_cs("languages"),
	                                              dd_slice_of(work->folder, sizeof work->folder));

	if (!df_path_is_folder(lang_folder))
	{
		char msg[DF_PATH_CAP + 64];
		const int n = snprintf(msg, sizeof msg, "ERROR: languages folder not found: %.*s\n", (int)lang_folder.len,
		                       (const char*)lang_folder.p);
		if (n > 0)
		{
			console_printf_line(msg, (size_t)n);
		}
		return 1;
	}

	char hdr_msg[DF_PATH_CAP + 64];
	const int hdr_n = snprintf(hdr_msg, sizeof hdr_msg, "Validating translation files in %.*s\n\n",
	                           (int)lang_folder.len, (const char*)lang_folder.p);
	if (hdr_n > 0)
	{
		console_printf_line(hdr_msg, (size_t)hdr_n);
	}

	sys_dir_iter it = {0};
	if (sys_dir_open(lang_folder, &it, &err) != DD_OK)
	{
		console_print(df_cs("ERROR: could not open languages folder\n"));
		return 1;
	}

	int32_t files_checked = 0;
	int32_t files_with_issues = 0;

	for (;;)
	{
		sys_dir_entry dir_entries[16];
		size_t count = 0;
		const sys_dir_entries out_entries = {dir_entries, 16};
		if (sys_dir_next(&it, out_entries, dd_slice_of(work->names, sizeof work->names), &count, &err) != DD_OK ||
		    count == 0)
		{
			break;
		}

		for (size_t i = 0; i < count; ++i)
		{
			if (dir_entries[i].info.kind != SYS_KIND_FILE)
			{
				continue;
			}
			const dd_string fname = dir_entries[i].name;
			if (!df_text_ieq(sys_path_extension(fname), df_cs(".po")))
			{
				continue;
			}

			files_checked += 1;
			if (validate_and_print(lang_folder, fname, work))
			{
				files_with_issues += 1;
			}
		}
	}

	sys_dir_close(&it);

	if (files_checked == 0)
	{
		console_print(df_cs("No .po files found.\n"));
		return 1;
	}

	char summary[128];
	const int sum_n = snprintf(summary, sizeof summary,
	                           "Checked %" PRId32 " file(s); %" PRId32 " with structural issues.\n", files_checked,
	                           files_with_issues);
	if (sum_n > 0)
	{
		console_printf_line(summary, (size_t)sum_n);
	}

	return files_with_issues == 0 ? 0 : 1;
}

int32_t df_validate_po(void)
{
	const dd_allocator* alloc = df_alloc();
	po_validator_scratch* const work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		console_print(df_cs("ERROR: could not allocate translation validator buffers\n"));
		return 1;
	}
	const int32_t result = validate_po(work);
	dd_free(alloc, work, sizeof *work);
	return result;
}
