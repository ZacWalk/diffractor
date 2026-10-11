// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the shared utility layer (util*, crypto*) -- strings, wildcards, versions,
// natural compare, interning, cancellation tokens, hashes and perceptual hashes, json parsing,
// file presence, and memory-mapped files. The C++ case for the platform's buffered_file::insert is gone with that
// class: libdesktop's C sys has no in-place insert, and Diffractor never called it.

#include "app.h"
#include "app_command_line.h"
#include "app_icons.h"
#include "app_perf.h"
#include "app_util.h"
#include "app_version.h"
#include "crypto.h"
#include "crypto_sha.h"
#include "files.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/sys/app.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/mapping.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/base64.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "util_kdtree.h"
#include "util_text.h"
#include "util_top.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static bool is_windows_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static void should_icmp_natural(dd_test* t)
{
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_09"), df_cs("43_10")) < 0, "43_09 < 43_10", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_10"), df_cs("43_11")) < 0, "43_10 < 43_11", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_10"), df_cs("43_100")) < 0, "43_10 < 43_100", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_99"), df_cs("43_100")) < 0, "43_99 < 43_100", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_100"), df_cs("43_101")) < 0, "43_100 < 43_101", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_09"), df_cs("43_100")) < 0, "43_09 < 43_100", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("43_11"), df_cs("43_100")) < 0, "43_11 < 43_100", __FILE__,
	                  __LINE__);

	df_expect_i32_eq(t, 0, txt_natural_cmp(df_cs("file10"), df_cs("file10")), "equal strings", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_natural_cmp(df_cs(""), df_cs("")), "empty strings", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, txt_natural_cmp(df_cs("File10"), df_cs("file10")), "byte tie-break", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, txt_natural_cmp(df_cs("FILE10"), df_cs("file2")), "numbers before byte tie-break", __FILE__,
	                 __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file1"), df_cs("file2")) < 0, "file1 < file2", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file2"), df_cs("file10")) < 0, "file2 < file10", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file9"), df_cs("file10")) < 0, "file9 < file10", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file10"), df_cs("file11")) < 0, "file10 < file11", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file19"), df_cs("file20")) < 0, "file19 < file20", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file99"), df_cs("file100")) < 0, "file99 < file100", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file100"), df_cs("file1000")) < 0, "file100 < file1000", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file10"), df_cs("file9")) > 0, "file10 > file9", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file100"), df_cs("file99")) > 0, "file100 > file99", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("a10"), df_cs("b1")) < 0, "a10 < b1", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("img001"), df_cs("img002")) < 0, "img001 < img002", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("img009"), df_cs("img010")) < 0, "img009 < img010", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("1file"), df_cs("2file")) < 0, "1file < 2file", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("9file"), df_cs("10file")) < 0, "9file < 10file", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("10file"), df_cs("100file")) < 0, "10file < 100file", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file1-1"), df_cs("file1-2")) < 0, "file1-1 < file1-2", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file1-9"), df_cs("file1-10")) < 0, "file1-9 < file1-10", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file1-10"), df_cs("file2-1")) < 0, "file1-10 < file2-1", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file007"), df_cs("file7")) > 0,
	                  "file007 > file7 (more leading zeros)", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("file07"), df_cs("file007")) < 0,
	                  "file07 < file007 (fewer leading zeros)", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_natural_cmp(df_cs("file007"), df_cs("file007")), "same with leading zeros", __FILE__,
	                 __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("1"), df_cs("2")) < 0, "1 < 2", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("9"), df_cs("10")) < 0, "9 < 10", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("99"), df_cs("100")) < 0, "99 < 100", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("999"), df_cs("1000")) < 0, "999 < 1000", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("abc"), df_cs("abd")) < 0, "abc < abd", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("abc"), df_cs("abcd")) < 0, "abc < abcd", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, txt_natural_cmp(df_cs("abc"), df_cs("ABC")), "abc follows ABC on a tie", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("DSC_0001.jpg"), df_cs("DSC_0002.jpg")) < 0, "DSC sequence",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("DSC_0099.jpg"), df_cs("DSC_0100.jpg")) < 0, "DSC sequence 99-100",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("IMG_9999.png"), df_cs("IMG_10000.png")) < 0,
	                  "IMG sequence overflow", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("id_99999999999999999999"), df_cs("id_100000000000000000000")) < 0,
	                  "twenty digits beats twenty", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("id_18446744073709551615"), df_cs("id_18446744073709551616")) < 0,
	                  "one past the widest value a uint64 holds still orders after it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("id_9"), df_cs("id_99999999999999999999999999")) < 0,
	                  "a short run orders before a very long one", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_natural_cmp(df_cs("id_99999999999999999999"), df_cs("id_99999999999999999999")),
	                 "and two of the same are equal", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("id_1"), df_cs("id_18446744073709551616")) < 0,
	                  "two to the sixty-four is larger than one, not smaller", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_natural_cmp(df_cs("id_18446744073709551616"), df_cs("id_1")) > 0,
	                  "and the reverse holds", __FILE__, __LINE__);
}

static void should_name_files_after_the_application(dd_test* t)
{
	pf_config config;
	pf_app app;
	df_app_config(&config, &app, NULL);

	uint8_t stem_buf[64];
	dd_string stem = df_string_empty();
	(void)sys_app_stem(config.name, dd_slice_of(stem_buf, sizeof stem_buf), &stem);
	df_expect_text_eq(t, df_cs("diffractor"), stem, "file stem", __FILE__, __LINE__);

	const sys_log* log = pf_log();
	df_expect_text_eq(t, df_cs("diffractor.log"), log ? sys_path_file_name(sys_log_path(log)) : df_string_empty(),
	                  "log", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("diffractor.previous.log"),
	                  log ? sys_path_file_name(sys_log_previous_path(log)) : df_string_empty(), "previous log",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("com.diffractor.Diffractor"), config.app_id, "application ID", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, config.crash_reports && config.crash_notify != NULL,
	                  "the application reports its crashes and is told of them", __FILE__, __LINE__);

	// A data file is found beside the program where it ships, and is otherwise kept in the data folder.
	uint8_t exe_buf[DF_PATH_CAP], data_buf[DF_PATH_CAP], probe_buf[DF_PATH_CAP];
	dd_string exe_folder = df_string_empty();
	dd_string data_folder = df_string_empty();
	if (DD_EXPECT_OK(t,
	                 sys_folder_path(SYS_FOLDER_EXECUTABLE, dd_slice_of(exe_buf, sizeof exe_buf), &exe_folder, NULL)) &&
	    DD_EXPECT_OK(t, pf_app_data_folder(dd_slice_of(data_buf, sizeof data_buf), &data_folder)))
	{
		const dd_string shipped = df_probe_data_file(df_cs("location-countries.txt"),
		                                             dd_slice_of(probe_buf, sizeof probe_buf));
		df_expect_text_ieq(t, exe_folder, sys_path_folder(shipped), "a shipped file is beside the program", __FILE__,
		                   __LINE__);
		const dd_string kept = df_probe_data_file(df_cs("diffractor-no-such-file.txt"),
		                                          dd_slice_of(probe_buf, sizeof probe_buf));
		df_expect_text_ieq(t, data_folder, sys_path_folder(kept), "anything else is in the data folder", __FILE__,
		                   __LINE__);
		df_expect_text_eq(t, df_cs("diffractor-no-such-file.txt"), sys_path_file_name(kept), "by its own name",
		                  __FILE__, __LINE__);
	}
}

// A crash handler reads the type from one word, so a longer one is cut to fit, never through a character.
static void should_keep_the_last_file_type_opened(dd_test* t)
{
	uint8_t out_buf[16];
	df_last_loaded_type_set(df_cs("C:\\photos\\a.png"));
	df_expect_text_eq(t, df_cs(".png"), df_last_loaded_type_get(dd_slice_of(out_buf, sizeof out_buf)), "its type",
	                  __FILE__, __LINE__);

	char long_name[32] = "x.";
	char expected[32] = ".";
	for (size_t i = 0; i < sizeof(uintptr_t) + 3u; i++)
	{
		long_name[2 + i] = (char)('a' + i);
		if (i < sizeof(uintptr_t))
		{
			expected[1 + i] = (char)('a' + i);
		}
	}
	df_last_loaded_type_set(df_cs(long_name));
	df_expect_text_eq(t, df_cs(expected), df_last_loaded_type_get(dd_slice_of(out_buf, sizeof out_buf)),
	                  "a long type is cut to a word", __FILE__, __LINE__);

	// One byte short of a word, then a two-byte character the cut would split.
	char split_name[32] = "x.";
	char kept[32] = ".";
	for (size_t i = 0; i + 1u < sizeof(uintptr_t); i++)
	{
		split_name[2 + i] = 'a';
		kept[1 + i] = 'a';
	}
	memcpy(split_name + 1 + sizeof(uintptr_t), "\xC3\xA9", 3);
	df_last_loaded_type_set(df_cs(split_name));
	df_expect_text_eq(t, df_cs(kept), df_last_loaded_type_get(dd_slice_of(out_buf, sizeof out_buf)),
	                  "and never through a character", __FILE__, __LINE__);

	df_last_loaded_type_set(df_cs("C:\\photos\\README"));
	df_expect_size_eq(t, 0, df_last_loaded_type_get(dd_slice_of(out_buf, sizeof out_buf)).len, "a file with no type",
	                  __FILE__, __LINE__);
}

static void should_detect_utf16_either_way_round(dd_test* t)
{
	const uint8_t le_unmarked[] = {'H', 0, 'i', 0};
	const uint8_t be_unmarked[] = {0, 'H', 0, 'i'};
	const uint8_t le_bom[] = {0xff, 0xfe, 'H', 0, 'i', 0};
	const uint8_t be_bom[] = {0xfe, 0xff, 0, 'H', 0, 'i'};
	const uint8_t utf32_bom[] = {0xff, 0xfe, 0x00, 0x00};
	const uint8_t ascii[] = {'H', 'e', 'l', 'l', 'o'};
	const uint8_t utf8[] = {0xe2, 0x82, 0xac, 'x'};
	const uint8_t single[] = {'H'};

	df_expect_bool_eq(t, true, txt_utf16_detect(dd_view_of(le_unmarked, sizeof le_unmarked)),
	                  "unmarked little-endian is recognised", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_utf16_detect(dd_view_of(be_unmarked, sizeof be_unmarked)),
	                  "and so is unmarked big-endian", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_utf16_detect(dd_view_of(le_bom, 4)), "a little-endian mark is recognised", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_utf16_detect(dd_view_of(be_bom, 4)), "and so is a big-endian mark", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, txt_utf16_detect(dd_view_of(utf32_bom, sizeof utf32_bom)),
	                  "a utf-32 mark is not utf-16", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_utf16_detect(dd_view_of(ascii, sizeof ascii)), "ascii is not utf-16", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, txt_utf16_detect(dd_view_of(utf8, sizeof utf8)), "utf-8 is not utf-16", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, txt_utf16_detect(dd_view_of(single, sizeof single)), "and a single byte cannot be",
	                  __FILE__, __LINE__);

	const dd_view_u8 cases[4] = {
		dd_view_of(le_unmarked, sizeof le_unmarked),
		dd_view_of(be_unmarked, sizeof be_unmarked),
		dd_view_of(le_bom, sizeof le_bom),
		dd_view_of(be_bom, sizeof be_bom),
	};
	const char* labels[4] = {
		"unmarked little-endian decodes",
		"and so does unmarked big-endian",
		"a little-endian mark is not part of the text",
		"and a big-endian mark sets the order",
	};
	for (int i = 0; i < 4; ++i)
	{
		uint16_t u16[16];
		const size_t units = txt_utf16_from_bytes_size(cases[i]);
		if (DD_EXPECT_OK(t, txt_utf16_from_bytes(cases[i], (dd_slice_u16){u16, units})))
		{
			df_expect_size_eq(t, 2, units, labels[i], __FILE__, __LINE__);
			df_expect_bool_eq(t, true, u16[0] == (uint16_t)'H' && u16[1] == (uint16_t)'i', labels[i], __FILE__,
			                  __LINE__);
		}
	}
}

static void should_complete_result_scope(dd_test* t)
{
	df_null_status_sink s;
	df_null_status_sink_init(&s);
	s.sink.complete(s.sink.ctx, df_string_empty());
	df_expect_i32_eq(t, 1, s.complete_count, "normal scope exit completes results", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, s.abort_count, "normal scope exit does not abort results", __FILE__, __LINE__);
}

static void should_abort_result_scope_during_exception(dd_test* t)
{
	df_null_status_sink s;
	df_null_status_sink_init(&s);
	s.sink.abort(s.sink.ctx, df_cs("test"));
	df_expect_i32_eq(t, 0, s.complete_count, "exception unwinding does not complete results", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, s.abort_count, "exception unwinding aborts results", __FILE__, __LINE__);
}

static void should_cancel_superseded_tokens(dd_test* t)
{
	df_cancel c = {0};
	const uint32_t first = df_cancel_begin(&c);
	const uint32_t first_copy = first;

	df_expect_bool_eq(t, false, df_cancelled(&c, first), "current token is active", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_cancelled(&c, first_copy), "copied current token is active", __FILE__, __LINE__);

	const uint32_t second = df_cancel_begin(&c);
	df_expect_bool_eq(t, true, df_cancelled(&c, first), "new generation cancels previous token", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_cancelled(&c, first_copy), "new generation cancels copies of previous token",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_cancelled(&c, second), "new generation remains active", __FILE__, __LINE__);
}

static void should_reserve_an_empty_array_exactly(dd_test* t)
{
	df_array a;
	df_array_init(&a, sizeof(uint32_t));
	DD_EXPECT_OK(t, df_array_reserve(&a, 1000));
	df_expect_bool_eq(t, true, a.capacity == 1000, "a known count takes no more room", __FILE__, __LINE__);
	DD_EXPECT_OK(t, df_array_reserve(&a, 1001));
	df_expect_bool_eq(t, true, a.capacity == 2000, "later growth doubles", __FILE__, __LINE__);
	df_array_free(&a);
}

static void should_give_each_array_allocation_a_new_generation(dd_test* t)
{
	df_array a;
	df_array_init(&a, sizeof(uint32_t));
	df_expect_u32_eq(t, 0, a.generation, "an empty array has no generation", __FILE__, __LINE__);

	uint32_t* first = (uint32_t*)df_array_push(&a);
	df_expect_bool_eq(t, true, first != NULL, "first push", __FILE__, __LINE__);
	const uint32_t allocated = a.generation;
	df_expect_bool_eq(t, true, allocated != 0, "the first allocation has a generation", __FILE__, __LINE__);

	while (a.count < a.capacity)
	{
		(void)df_array_push(&a);
	}
	df_expect_u32_eq(t, allocated, a.generation, "pushes within capacity keep the records where they are", __FILE__,
	                 __LINE__);

	(void)df_array_push(&a);
	const uint32_t grown = a.generation;
	df_expect_bool_eq(t, true, grown != 0 && grown != allocated, "growth that moves the records changes the generation",
	                  __FILE__, __LINE__);

	df_array_clear(&a);
	df_expect_u32_eq(t, grown, a.generation, "clearing keeps the allocation", __FILE__, __LINE__);

	df_array other;
	df_array_init(&other, sizeof(uint32_t));
	(void)df_array_push(&other);
	df_expect_bool_eq(t, true, other.generation != 0 && other.generation != grown,
	                  "another array's allocation has a generation of its own", __FILE__, __LINE__);
	df_array_free(&other);

	df_array_free(&a);
	df_expect_u32_eq(t, 0, a.generation, "a freed array has no generation", __FILE__, __LINE__);
}

typedef struct folder_group_elem
{
	dd_string folder;
	int32_t id;
	bool skip;
} folder_group_elem;

static dd_string fg_elem_folder(const void* ctx, size_t index)
{
	const folder_group_elem* elems = (const folder_group_elem*)ctx;
	return elems[index].folder;
}

static bool fg_elem_include(const void* ctx, size_t index)
{
	const folder_group_elem* elems = (const folder_group_elem*)ctx;
	return !elems[index].skip;
}

static dd_string fg_collect_ids(const df_folder_groups* fg, size_t group_idx, const folder_group_elem* elems,
                                dd_slice_u8 out)
{
	const df_folder_group_entry* grp = (const df_folder_group_entry*)df_array_at(&fg->groups, group_idx);
	size_t pos = 0;
	for (uint32_t i = 0; i < grp->count && pos + 16 < out.len; ++i)
	{
		const uint32_t elem_idx = *(const uint32_t*)df_array_at(&fg->order, (size_t)(grp->first + i));
		const int n = snprintf((char*)out.p + pos, out.len - pos, "%" PRId32, elems[elem_idx].id);
		if (n > 0)
		{
			pos += (size_t)n;
		}
	}
	return dd_string_make(out.p, pos);
}

static void should_group_elements_by_folder(dd_test* t)
{
	const bool win = is_windows_semantics();
	const dd_string a = df_cs(win ? "c:\\a" : "/a");
	const dd_string b = df_cs(win ? "c:\\b" : "/b");
	const dd_string c = df_cs(win ? "c:\\c" : "/c");
	const dd_string a_upper = df_cs(win ? "C:\\A" : "/A");

	const folder_group_elem elements[6] = {
		{a, 1, false}, {b, 2, false}, {a, 3, false}, {b, 4, true}, {a_upper, 5, false}, {c, 6, false},
	};
	const size_t expected_groups = win ? 3 : 4;

	df_folder_groups groups;
	df_folder_groups_init(&groups);
	df_folder_groups_build(&groups, 6, fg_elem_folder, fg_elem_include, elements);

	df_expect_size_eq(t, expected_groups, groups.groups.count, "one group per distinct folder", __FILE__, __LINE__);
	df_expect_text_eq(t, a, ((const df_folder_group_entry*)df_array_at(&groups.groups, 0))->folder, "first group",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, b, ((const df_folder_group_entry*)df_array_at(&groups.groups, 1))->folder, "second group",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, c, ((const df_folder_group_entry*)df_array_at(&groups.groups, expected_groups - 1))->folder,
	                  "last group", __FILE__, __LINE__);

	uint8_t id_buf[64];
	df_expect_text_eq(t, df_cs(win ? "135" : "13"),
	                  fg_collect_ids(&groups, 0, elements, dd_slice_of(id_buf, sizeof id_buf)),
	                  "case variant follows path identity", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("2"), fg_collect_ids(&groups, 1, elements, dd_slice_of(id_buf, sizeof id_buf)),
	                  "excluded element is dropped", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("6"),
	                  fg_collect_ids(&groups, expected_groups - 1, elements, dd_slice_of(id_buf, sizeof id_buf)),
	                  "single element group", __FILE__, __LINE__);

	df_folder_groups_build(&groups, 6, fg_elem_folder, NULL, elements);
	df_expect_size_eq(t, expected_groups, groups.groups.count, "rebuild replaces the previous grouping", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("24"), fg_collect_ids(&groups, 1, elements, dd_slice_of(id_buf, sizeof id_buf)),
	                  "no predicate includes every element", __FILE__, __LINE__);

	df_array many;
	df_array_init(&many, sizeof(folder_group_elem));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);
	for (int pass = 0; pass < 2; ++pass)
	{
		for (int32_t i = 0; i < 500; ++i)
		{
			char fbuf[32];
			const int fn = snprintf(fbuf, sizeof fbuf, win ? "c:\\f%" PRId32 : "/f%" PRId32, i);
			uint8_t* p = dd_arena_alloc(&arena, (size_t)fn + 1, 1);
			memcpy(p, fbuf, (size_t)fn + 1);
			folder_group_elem* e = (folder_group_elem*)df_array_push(&many);
			if (e != NULL)
			{
				e->folder = dd_string_make(p, (size_t)fn);
				e->id = i;
				e->skip = false;
			}
		}
	}

	df_folder_groups_build(&groups, many.count, fg_elem_folder, NULL, many.p);
	df_expect_size_eq(t, 500, groups.groups.count, "grown tables keep folders distinct", __FILE__, __LINE__);
	for (size_t g = 0; g < groups.groups.count; ++g)
	{
		const df_folder_group_entry* grp = (const df_folder_group_entry*)df_array_at(&groups.groups, g);
		df_expect_u32_eq(t, 2, grp->count, "each folder collected both elements", __FILE__, __LINE__);
	}

	df_folder_groups_clear(&groups);
	df_expect_bool_eq(t, true, groups.groups.count == 0, "cleared grouping has no groups", __FILE__, __LINE__);

	dd_arena_free(&arena);
	df_array_free(&many);
	df_folder_groups_free(&groups);
}

static void should_follow_the_filesystem_for_path_identity(dd_test* t)
{
	const bool win = is_windows_semantics();
	const dd_string root = df_cs(win ? "c:\\photos" : "/photos");
	const dd_string root_upper = df_cs(win ? "C:\\PHOTOS" : "/PHOTOS");
	const dd_string lower = df_cs(win ? "c:\\photos\\holiday.jpg" : "/photos/holiday.jpg");
	const dd_string upper = df_cs(win ? "C:\\PHOTOS\\HOLIDAY.JPG" : "/PHOTOS/HOLIDAY.JPG");
	const dd_string other = df_cs(win ? "c:\\photos\\apple.jpg" : "/photos/apple.jpg");

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_string key_root = df_string_empty();
	dd_string key_root_upper = df_string_empty();
	dd_string key_lower = df_string_empty();
	dd_string key_upper = df_string_empty();
	(void)sys_path_key(root, &scratch, &key_root);
	(void)sys_path_key(root_upper, &scratch, &key_root_upper);
	(void)sys_path_key(lower, &scratch, &key_lower);
	(void)sys_path_key(upper, &scratch, &key_upper);

	df_expect_bool_eq(t, win, dd_string_eq(key_root, key_root_upper), "folder identity", __FILE__, __LINE__);
	df_expect_bool_eq(t, win, dd_string_eq(key_lower, key_upper), "file identity", __FILE__, __LINE__);
	df_expect_bool_eq(t, win, dd_string_eq(key_lower, key_upper), "file equality follows the comparison", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_icmp(lower, other) > 0, "ordering is lexicographic", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_icmp(upper, other) > 0, "a case variant orders with its twin, not before it",
	                  __FILE__, __LINE__);

	df_expect_i32_eq(t, 0, txt_icmp(sys_path_extension(lower), sys_path_extension(upper)),
	                 "extension matching stays folded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_files_file_type_from_name(lower) == df_files_file_type_from_name(upper),
	                  "file type does not follow path identity", __FILE__, __LINE__);

	bool contains = false;
	const dd_string acute_child = df_cs(win ? "c:\\album-\xc3\xa8\\child" : "/album-\xc3\xa8/child");
	const dd_string acute = df_cs(win ? "c:\\album-\xc3\xa9" : "/album-\xc3\xa9");
	const dd_string acute_real = df_cs(win ? "c:\\album-\xc3\xa9\\child" : "/album-\xc3\xa9/child");
	const dd_string photoshop = df_cs(win ? "c:\\photoshop" : "/photoshop");
	const dd_string root_child = df_cs(win ? "c:\\photos\\child" : "/photos/child");

	(void)sys_path_contains(acute, acute_child, &scratch, &contains);
	df_expect_bool_eq(t, false, contains, "accented sibling folders are distinct", __FILE__, __LINE__);

	(void)sys_path_contains(acute, acute_real, &scratch, &contains);
	df_expect_bool_eq(t, true, contains, "a real child is contained", __FILE__, __LINE__);

	(void)sys_path_contains(root, photoshop, &scratch, &contains);
	df_expect_bool_eq(t, false, contains, "prefix matches stop at a separator boundary", __FILE__, __LINE__);

	(void)sys_path_contains(root_upper, root_child, &scratch, &contains);
	df_expect_bool_eq(t, win, contains, "case aliases follow filesystem identity only", __FILE__, __LINE__);

	(void)sys_path_contains(root, root, &scratch, &contains);
	df_expect_bool_eq(t, true, contains, "a path contains itself", __FILE__, __LINE__);

	dd_arena_free(&scratch);
}

static void should_move_paths_with_their_folders(dd_test* t)
{
	const bool win = is_windows_semantics();
	const dd_string root = df_cs(win ? "c:\\photos" : "/photos");
	const dd_string from = df_cs(win ? "c:\\photos\\2024" : "/photos/2024");
	const dd_string to = df_cs(win ? "c:\\photos\\archive\\2024" : "/photos/archive/2024");
	const df_folder_move moves_arr[1] = {{from, to}};
	const df_folder_move_view moves = {moves_arr, 1};

	uint8_t out[DF_PATH_CAP];
	dd_string moved = df_string_empty();
	const dd_string sub = df_cs(win ? "c:\\photos\\2024\\june\\a.jpg" : "/photos/2024/june/a.jpg");
	const dd_string expected = df_cs(win ? "c:\\photos\\archive\\2024\\june\\a.jpg"
	                                     : "/photos/archive/2024/june/a.jpg");

	df_expect_bool_eq(t, true, df_moved_with_folder(sub, moves, dd_slice_of(out, sizeof out), &moved),
	                  "a picture beneath the folder moves with it", __FILE__, __LINE__);
	df_expect_text_ieq(t, expected, moved, "moved path matches", __FILE__, __LINE__);

	df_expect_bool_eq(t, false,
	                  df_moved_with_folder(df_cs(win ? "c:\\photos\\20245\\a.jpg" : "/photos/20245/a.jpg"), moves,
	                                       dd_slice_of(out, sizeof out), &moved),
	                  "a folder whose name only begins the same stays", __FILE__, __LINE__);

	df_expect_bool_eq(t, false,
	                  df_moved_with_folder(df_cs(win ? "c:\\photos\\2024.jpg" : "/photos/2024.jpg"), moves,
	                                       dd_slice_of(out, sizeof out), &moved),
	                  "as does a file beside the folder", __FILE__, __LINE__);

	(void)root;
	const bool case_match = df_moved_with_folder(df_cs(win ? "C:\\PHOTOS\\2024\\b.jpg" : "/PHOTOS/2024/b.jpg"), moves,
	                                             dd_slice_of(out, sizeof out), &moved);
	df_expect_bool_eq(t, win, case_match,
	                  "a folder spelled in another case is the same folder only where the filesystem says so", __FILE__,
	                  __LINE__);
}

static void should_parse_files_directly_under_the_root(dd_test* t)
{
	const bool win = is_windows_semantics();
	const dd_string root = df_cs(win ? "c:\\" : "/");
	const dd_string direct = df_cs(win ? "c:\\photo.jpg" : "/photo.jpg");
	uint8_t comb_buf[DF_PATH_CAP];
	const dd_string combined = df_path_combine(root, df_cs("photo.jpg"), dd_slice_of(comb_buf, sizeof comb_buf));

	df_expect_text_ieq(t, root, sys_path_folder(direct), "root folder is preserved", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("photo.jpg"), sys_path_file_name(direct), "root child keeps its name", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs(".jpg"), sys_path_extension(direct), "root child keeps its extension", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, direct, combined, "root child packs without a trailing folder separator", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_text_ieq(direct, combined), "direct and combined root children are equal", __FILE__,
	                  __LINE__);
	df_expect_u64_eq(t, df_hash_string_nocase(combined), df_hash_string_nocase(direct),
	                 "direct and combined root children hash alike", __FILE__, __LINE__);

	dd_string reused = df_path_combine(root, df_cs("old-name.txt"), dd_slice_of(comb_buf, sizeof comb_buf));
	reused = direct;
	df_expect_text_ieq(t, root, sys_path_folder(reused), "reuse refreshes the folder", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("photo.jpg"), sys_path_file_name(reused), "reuse refreshes the name", __FILE__,
	                   __LINE__);

	reused = root;
	df_expect_text_ieq(t, root, sys_path_folder(reused), "folder-only unpack keeps the folder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sys_path_file_name(reused).len == 0, "folder-only unpack clears a stale name", __FILE__,
	                  __LINE__);
}

// df_path_combine joined an empty name as "folder\", which names the folder itself, so a move or a delete aimed at an
// item whose name was lost reached its folder.
static void should_not_combine_a_folder_with_an_empty_name(dd_test* t)
{
	const bool win = is_windows_semantics();
	const dd_string folder = df_cs(win ? "c:\\photos" : "/photos");
	uint8_t buf[DF_PATH_CAP];
	memcpy(buf, "stale", 6);
	const dd_string joined = df_path_combine(folder, df_string_empty(), dd_slice_of(buf, sizeof buf));
	df_expect_bool_eq(t, true, joined.len == 0, "an empty name joins to nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, buf[0] == 0, "and leaves the buffer empty", __FILE__, __LINE__);

	df_expect_text_eq(t, df_cs("a.jpg"),
	                  df_path_combine(df_string_empty(), df_cs("a.jpg"), dd_slice_of(buf, sizeof buf)),
	                  "an empty folder answers the name alone", __FILE__, __LINE__);
}

// df_text_copy cut a path that did not fit at the buffer's end, and the shorter path named another file or folder; a path
// is copied whole or not at all.
static void should_copy_a_path_whole_or_not_at_all(dd_test* t)
{
	uint8_t buf[8];
	df_expect_text_eq(t, df_cs("c:\\a.jp"), df_path_copy(dd_slice_of(buf, sizeof buf), df_cs("c:\\a.jp")),
	                  "a path that fits is copied", __FILE__, __LINE__);
	const dd_string refused = df_path_copy(dd_slice_of(buf, sizeof buf), df_cs("c:\\a.jpg"));
	df_expect_bool_eq(t, true, refused.len == 0, "a path one byte too long is refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, buf[0] == 0, "and leaves the buffer empty", __FILE__, __LINE__);

	(void)df_path_copy(dd_slice_of(buf, sizeof buf), df_cs("c:\\a"));
	df_expect_text_eq(t, df_cs("c:\\a.jp"), df_path_append(dd_slice_of(buf, sizeof buf), df_cs(".jp")),
	                  "an append that fits joins the path", __FILE__, __LINE__);
	(void)df_path_copy(dd_slice_of(buf, sizeof buf), df_cs("c:\\a"));
	const dd_string appended = df_path_append(dd_slice_of(buf, sizeof buf), df_cs(".jpg"));
	df_expect_bool_eq(t, true, appended.len == 0, "an append that does not fit is refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, buf[0] == 0, "and leaves no part of a path behind", __FILE__, __LINE__);
}

static void should_report_file_presence(dd_test* t)
{
	uint8_t scratch_buf[DF_PATH_CAP];
	const dd_string scratch = df_test_temps_next_folder(df_cs("file-presence"),
	                                                    dd_slice_of(scratch_buf, sizeof scratch_buf));
	if (!DD_EXPECT(t, scratch.len != 0))
	{
		return;
	}
	char present_buf[DF_PATH_CAP];
	(void)snprintf(present_buf, sizeof present_buf, "%.*s/present.txt", (int)scratch.len, (const char*)scratch.p);
	const dd_string present = df_cs(present_buf);
	(void)df_test_write_file(present, dd_view_u8_make((const uint8_t*)"content", 7));

	sys_path_state found = {0};
	(void)sys_path_state_get(present, &found, NULL);
	df_expect_bool_eq(t, true, found.presence == SYS_PRESENCE_FOUND, "existing file is found", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, found.presence == SYS_PRESENCE_NOT_FOUND, "existing file is not missing", __FILE__,
	                  __LINE__);

	(void)snprintf(present_buf, sizeof present_buf, "%.*s/missing.txt", (int)scratch.len, (const char*)scratch.p);
	sys_path_state missing = {0};
	(void)sys_path_state_get(df_cs(present_buf), &missing, NULL);
	df_expect_bool_eq(t, false, missing.presence == SYS_PRESENCE_FOUND, "removed file does not exist", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, missing.presence == SYS_PRESENCE_NOT_FOUND, "removed file is confirmed missing",
	                  __FILE__, __LINE__);

	(void)snprintf(present_buf, sizeof present_buf, "%.*s/gone/missing.txt", (int)scratch.len, (const char*)scratch.p);
	sys_path_state missing_folder = {0};
	(void)sys_path_state_get(df_cs(present_buf), &missing_folder, NULL);
	df_expect_bool_eq(t, true, missing_folder.presence == SYS_PRESENCE_NOT_FOUND,
	                  "file under a missing folder is confirmed missing", __FILE__, __LINE__);

	(void)snprintf(present_buf, sizeof present_buf, "%.*s/empty.txt", (int)scratch.len, (const char*)scratch.p);
	(void)df_test_write_file(df_cs(present_buf), (dd_view_u8){NULL, 0});
	sys_path_state empty_state = {0};
	(void)sys_path_state_get(df_cs(present_buf), &empty_state, NULL);
	df_expect_bool_eq(t, true, empty_state.presence == SYS_PRESENCE_FOUND, "empty file exists", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, empty_state.size, "empty file has no bytes", __FILE__, __LINE__);

	sys_path_state scratch_state = {0};
	(void)sys_path_state_get(scratch, &scratch_state, NULL);
	df_expect_bool_eq(t, true,
	                  scratch_state.presence == SYS_PRESENCE_FOUND && (scratch_state.flags & SYS_STATE_DIRECTORY) != 0,
	                  "existing folder is found", __FILE__, __LINE__);

	(void)snprintf(present_buf, sizeof present_buf, "%.*s/gone", (int)scratch.len, (const char*)scratch.p);
	sys_path_state gone_dir = {0};
	(void)sys_path_state_get(df_cs(present_buf), &gone_dir, NULL);
	df_expect_bool_eq(t, true, gone_dir.presence == SYS_PRESENCE_NOT_FOUND, "removed folder is confirmed missing",
	                  __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4096);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* listing = NULL;
	if (DD_EXPECT_OK(t, sys_listing_list(scratch, true, &arena, &pack, &listing, NULL)))
	{
		size_t count = 0;
		(void)sys_listing_entries(listing, &count);
		df_expect_size_eq(t, 2, count, "both files enumerated", __FILE__, __LINE__);
		dd_block_free(listing, df_alloc());
	}
	dd_arena_free(&arena);

	const sys_path_state unqueried = {0};
	df_expect_bool_eq(t, false, unqueried.presence == SYS_PRESENCE_FOUND, "unqueried attributes do not exist", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, unqueried.presence == SYS_PRESENCE_NOT_FOUND,
	                  "unqueried attributes are not confirmed missing", __FILE__, __LINE__);
}

static void should_map_files(dd_test* t)
{
	uint8_t scratch_buf[DF_PATH_CAP];
	const dd_string scratch = df_test_temps_next_folder(df_cs("map-file"),
	                                                    dd_slice_of(scratch_buf, sizeof scratch_buf));
	if (!DD_EXPECT(t, scratch.len != 0))
	{
		return;
	}
	char path_buf[DF_PATH_CAP];
	(void)snprintf(path_buf, sizeof path_buf, "%.*s/mapped.txt", (int)scratch.len, (const char*)scratch.p);
	const dd_string path = df_cs(path_buf);

	df_array content;
	df_array_init(&content, 1);
	for (int32_t i = 0; content.count < 200000; ++i)
	{
		char line[64];
		const int n = snprintf(line, sizeof line, "line %" PRId32 "\n", i);
		if (n > 0)
		{
			(void)df_array_append(&content, dd_view_u8_make((const uint8_t*)line, (size_t)n));
		}
	}
	(void)df_test_write_file(path, df_array_bytes(&content));

	sys_open_mode rm = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	sys_file f;
	if (!DD_EXPECT_OK(t, sys_file_open(path, rm, &f, NULL)))
	{
		df_array_free(&content);
		return;
	}

	sys_mapping whole;
	memset(&whole, 0, sizeof whole);
	const bool whole_ok = sys_map_file(&f, 0, 0, &whole, NULL) == DD_OK;
	df_expect_bool_eq(t, true, whole_ok, "whole file maps", __FILE__, __LINE__);
	if (whole_ok)
	{
		df_expect_size_eq(t, content.count, whole.view.len, "mapped size matches the file", __FILE__, __LINE__);
		df_expect_size_eq(t, content.count, whole.view.len, "whole view covers the file", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, memcmp(whole.view.p, content.p, content.count), "mapped bytes match the file", __FILE__,
		                 __LINE__);
		sys_map_trim(&whole);
		df_expect_i32_eq(t, 0, memcmp(whole.view.p, content.p, content.count), "bytes survive a working-set release",
		                 __FILE__, __LINE__);
		sys_unmap(&whole);
	}

	sys_mapping win_map;
	memset(&win_map, 0, sizeof win_map);
	const uint64_t odd_offset = 70001;
	const size_t win_len = 4096;
	const bool win_ok = sys_map_file(&f, odd_offset, win_len, &win_map, NULL) == DD_OK;
	df_expect_bool_eq(t, true, win_ok, "windowed file maps", __FILE__, __LINE__);
	if (win_ok)
	{
		df_expect_size_eq(t, win_len, win_map.view.len, "window is the requested length", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, memcmp(win_map.view.p, content.p + odd_offset, win_len), "window starts at the offset",
		                 __FILE__, __LINE__);
		sys_unmap(&win_map);
	}

	sys_mapping tail_map;
	memset(&tail_map, 0, sizeof tail_map);
	if (DD_EXPECT_OK(t, sys_map_file(&f, content.count - 10, 0, &tail_map, NULL)))
	{
		df_expect_size_eq(t, 10, tail_map.view.len, "window past the end is clamped to the file", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, memcmp(tail_map.view.p, content.p + content.count - 10, 10),
		                 "clamped window holds the tail", __FILE__, __LINE__);
		sys_unmap(&tail_map);
	}

	sys_mapping end_map;
	memset(&end_map, 0, sizeof end_map);
	const dd_status end_status = sys_map_file(&f, content.count, 16, &end_map, NULL);
	df_expect_bool_eq(t, true, end_status != DD_OK || end_map.view.len == 0, "window at the end is empty", __FILE__,
	                  __LINE__);
	if (end_status == DD_OK)
	{
		sys_unmap(&end_map);
	}

	sys_file_close(&f);

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/missing.txt", (int)scratch.len, (const char*)scratch.p);
	sys_file missing_f;
	df_expect_bool_eq(t, true, sys_file_open(df_cs(path_buf), rm, &missing_f, NULL) != DD_OK,
	                  "a missing file does not map", __FILE__, __LINE__);

	(void)snprintf(path_buf, sizeof path_buf, "%.*s/empty.txt", (int)scratch.len, (const char*)scratch.p);
	(void)df_test_write_file(df_cs(path_buf), (dd_view_u8){NULL, 0});
	sys_file empty_f;
	if (DD_EXPECT_OK(t, sys_file_open(df_cs(path_buf), rm, &empty_f, NULL)))
	{
		sys_mapping empty_map;
		memset(&empty_map, 0, sizeof empty_map);
		const dd_status empty_status = sys_map_file(&empty_f, 0, 0, &empty_map, NULL);
		df_expect_bool_eq(t, true, empty_status != DD_OK || empty_map.view.len == 0, "an empty file does not map",
		                  __FILE__, __LINE__);
		if (empty_status == DD_OK)
		{
			sys_unmap(&empty_map);
		}
		sys_file_close(&empty_f);
	}

	df_array_free(&content);
}

static void should_save_a_blob_without_truncating_the_destination(dd_test* t)
{
	uint8_t scratch_buf[DF_PATH_CAP];
	const dd_string scratch = df_test_temps_next_folder(df_cs("blob-save"),
	                                                    dd_slice_of(scratch_buf, sizeof scratch_buf));
	char path_buf[DF_PATH_CAP];
	(void)snprintf(path_buf, sizeof path_buf, "%.*s/payload.bin", (int)scratch.len, (const char*)scratch.p);
	const dd_string path = df_cs(path_buf);

	const uint8_t whole[4] = {1, 2, 3, 4};
	uint8_t err[DF_LINE_CAP];
	dd_string res = df_save_file_replacing(path, dd_view_of(whole, sizeof whole), false, dd_slice_of(err, sizeof err));
	df_expect_bool_eq(t, true, res.len == 0, "a blob is saved", __FILE__, __LINE__);

	sys_file_info fi;
	(void)sys_path_info(path, &fi, NULL);
	df_expect_u64_eq(t, 4, fi.size, "and lands whole", __FILE__, __LINE__);

	res = df_save_file_replacing(path, (dd_view_u8){NULL, 0}, false, dd_slice_of(err, sizeof err));
	df_expect_bool_eq(t, true, res.len == 0, "an empty blob replaces it", __FILE__, __LINE__);
	(void)sys_path_info(path, &fi, NULL);
	df_expect_u64_eq(t, 0, fi.size, "with an empty file", __FILE__, __LINE__);

	char missing_buf[DF_PATH_CAP];
	(void)snprintf(missing_buf, sizeof missing_buf, "%.*s/no-such-folder/payload.bin", (int)scratch.len,
	               (const char*)scratch.p);
	res = df_save_file_replacing(df_cs(missing_buf), dd_view_of(whole, sizeof whole), false,
	                             dd_slice_of(err, sizeof err));
	df_expect_bool_eq(t, true, res.len > 0, "an unwritable destination fails", __FILE__, __LINE__);
	res = df_save_file_replacing(df_cs(missing_buf), (dd_view_u8){NULL, 0}, false, dd_slice_of(err, sizeof err));
	df_expect_bool_eq(t, true, res.len > 0, "and does so for an empty blob too", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4096);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* listing = NULL;
	if (DD_EXPECT_OK(t, sys_listing_list(scratch, true, &arena, &pack, &listing, NULL)))
	{
		size_t count = 0;
		(void)sys_listing_entries(listing, &count);
		df_expect_size_eq(t, 1, count, "the save leaves only the destination behind", __FILE__, __LINE__);
		dd_block_free(listing, df_alloc());
	}
	dd_arena_free(&arena);
}

typedef struct intern_thread_ctx
{
	dd_string handles[500];
} intern_thread_ctx;

static void intern_worker(void* arg)
{
	intern_thread_ctx* ctx = (intern_thread_ctx*)arg;
	for (int32_t i = 0; i < 500; ++i)
	{
		char buf[64];
		const int n = snprintf(buf, sizeof buf, "shared-word-%" PRId32, i);
		ctx->handles[i] = df_intern(dd_string_make((const uint8_t*)buf, (size_t)n));
	}
}

static void should_intern_strings(dd_test* t)
{
	const dd_string a = df_intern(df_cs("interned-example"));
	const dd_string b = df_intern(df_cs("interned-example"));
	df_expect_bool_eq(t, true, a.p == b.p && a.len == b.len, "same content -> same handle", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("interned-example"), a, "round-trips content", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, a.p == df_intern(df_cs("interned-different")).p,
	                  "different content -> different handle", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_intern(df_string_empty()).len == 0, "empty interns to empty", __FILE__, __LINE__);

	df_array handles;
	df_array_init(&handles, sizeof(dd_string));
	for (int32_t i = 0; i < 5000; ++i)
	{
		char buf[64];
		const int n = snprintf(buf, sizeof buf, "intern-word-%" PRId32, i);
		dd_string* slot = (dd_string*)df_array_push(&handles);
		if (slot != NULL)
		{
			*slot = df_intern(dd_string_make((const uint8_t*)buf, (size_t)n));
		}
	}
	for (int32_t i = 0; i < 5000; ++i)
	{
		char buf[64];
		const int n = snprintf(buf, sizeof buf, "intern-word-%" PRId32, i);
		const dd_string w = dd_string_make((const uint8_t*)buf, (size_t)n);
		const dd_string* stored = (const dd_string*)df_array_at(&handles, (size_t)i);
		df_expect_text_eq(t, w, *stored, "content preserved after growth", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_intern(w).p == stored->p, "re-intern returns the same handle", __FILE__,
		                  __LINE__);
	}
	df_array_free(&handles);

	const size_t bytes = 8 * sizeof(intern_thread_ctx);
	intern_thread_ctx* ctxs = dd_alloc(t->alloc, bytes);
	if (!DD_EXPECT(t, ctxs != NULL))
	{
		return;
	}
	sys_thread threads[8];
	memset(ctxs, 0, bytes);
	memset(threads, 0, sizeof threads);
	for (int32_t i = 0; i < 8; ++i)
	{
		(void)sys_thread_start(&threads[i], intern_worker, &ctxs[i], NULL);
	}
	for (int32_t i = 0; i < 8; ++i)
	{
		sys_thread_join(&threads[i]);
	}
	for (int32_t w = 0; w < 500; ++w)
	{
		for (int32_t th = 1; th < 8; ++th)
		{
			df_expect_bool_eq(t, true, ctxs[th].handles[w].p == ctxs[0].handles[w].p,
			                  "all threads share one interned handle", __FILE__, __LINE__);
		}
	}
	dd_free(t->alloc, ctxs, bytes);
}

static void should_hold_interned_text_in_32_bits(dd_test* t)
{
	const df_interned zeroed = {0};
	df_expect_bool_eq(t, true, df_interned_text(zeroed).len == 0, "a zeroed record's text is empty", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_interned_is_empty(df_interned_of(df_cs(""))), "empty text is the zero reference",
	                  __FILE__, __LINE__);

	const df_interned a = df_interned_of(df_cs("Reference-Example"));
	const dd_string text = df_interned_text(a);
	df_expect_text_eq(t, df_cs("Reference-Example"), text, "round-trips content", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, text.p[text.len] == 0, "a zero follows the text", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_intern(df_cs("Reference-Example")).p == text.p, "df_intern answers the same bytes",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_interned_eq(a, df_interned_of(text)), "equal text, equal references", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_interned_eq(a, df_interned_of(df_cs("reference-example"))), "case is kept", __FILE__,
	                  __LINE__);

	/* The longest texts the pool keeps, enough of them to need several chunks: a reference must reach every chunk, and
	   text answered before the pool grew must not move. */
	const size_t len = (size_t)DF_INTERN_MAX;
	uint8_t* big = (uint8_t*)dd_alloc(df_alloc(), len);
	if (!DD_EXPECT(t, big != NULL))
	{
		return;
	}
	memset(big, 'r', len);
	df_interned refs[6];
	for (size_t i = 0; i < 6; ++i)
	{
		big[0] = (uint8_t)('0' + i);
		refs[i] = df_interned_of(dd_string_make(big, len));
	}
	for (size_t i = 0; i < 6; ++i)
	{
		big[0] = (uint8_t)('0' + i);
		df_expect_bool_eq(t, true, dd_string_eq(dd_string_make(big, len), df_interned_text(refs[i])),
		                  "text in every chunk", __FILE__, __LINE__);
	}
	dd_free(df_alloc(), big, len);
	df_expect_bool_eq(t, true, df_interned_text(a).p == text.p, "text stays where it was", __FILE__, __LINE__);
}

// The pool keeps what it is given for the whole run, and a file's metadata could hand it text of any length; such text
// is refused with a status a caller can tell from empty text.
static void should_refuse_text_too_long_to_intern(dd_test* t)
{
	const size_t len = (size_t)DF_INTERN_MAX + 1u;
	uint8_t* text = (uint8_t*)dd_alloc(df_alloc(), len);
	if (!DD_EXPECT(t, text != NULL))
	{
		return;
	}
	memset(text, 'x', len);
	text[0] = 'q';

	dd_string out = df_cs("stale");
	df_expect_bool_eq(t, true, df_intern_checked(dd_string_make(text, len), &out) == DD_TOO_LARGE,
	                  "text longer than the pool keeps is refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, out.len == 0, "and answers empty", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_intern(dd_string_make(text, len)).len == 0, "df_intern answers it empty", __FILE__,
	                  __LINE__);

	DD_EXPECT_OK(t, df_intern_checked(dd_string_make(text, len - 1u), &out));
	df_expect_bool_eq(t, true, out.len == len - 1u && out.p[0] == 'q', "text of the longest kept length is interned",
	                  __FILE__, __LINE__);
	dd_free(df_alloc(), text, len);
}

static void should_calc_HMACSHA1(dd_test* t)
{
	uint8_t out[64];
	const dd_string sig = df_hmac_sha1(df_cs("Jefe"), df_cs("what do ya want for nothing?"),
	                                   dd_slice_of(out, sizeof out));
	df_expect_text_eq(t, df_cs("7/zfauXrL6LSdBbV8YTfnCWafHk="), sig, "Signature", __FILE__, __LINE__);
}

static void should_calc_hashes(dd_test* t)
{
	uint8_t hex[128];
	df_expect_text_ieq(t, df_cs("A9993E364706816ABA3E25717850C26C9CD0D89D"),
	                   df_to_sha1(df_cs("abc"), dd_slice_of(hex, sizeof hex)), "SHA1", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("187797D630ECAA0FC1B920CD9F809C2BBFFCBF4C"),
	                   df_to_sha1(df_cs(DF_TEST_LONG_TEXT), dd_slice_of(hex, sizeof hex)), "SHA1", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"),
	                   df_to_sha256(df_cs("abc"), dd_slice_of(hex, sizeof hex)), "SHA256", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("1660F10AEC042D762CF8B1C53E976F890C8E797BEF74807F505EDCE20308FC2F"),
	                   df_to_sha256(df_cs(DF_TEST_LONG_TEXT), dd_slice_of(hex, sizeof hex)), "SHA256", __FILE__,
	                   __LINE__);

	const dd_string crc_data = df_cs("hello world");
	df_expect_u32_eq(t, 0xc99465aaU, df_crc32c(dd_view_u8_make(crc_data.p, crc_data.len)), "crc32", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0xe3069283U, df_crc32c(dd_view_u8_make((const uint8_t*)"123456789", 9)),
	                 "crc32 standard vector", __FILE__, __LINE__);

	uint8_t boundary_data[96];
	for (uint32_t i = 0; i < 96u; ++i)
	{
		boundary_data[i] = (uint8_t)(i * 37u + 11u);
	}
	for (uint32_t offset = 0; offset < 16u; ++offset)
	{
		for (uint32_t len = 0; len <= 80u; ++len)
		{
			const uint8_t* data = boundary_data + offset;
			const uint32_t split = len / 2u;
			const uint32_t first = txt_number_crc32c_update(TXT_NUMBER_CRC32C_INIT, dd_view_u8_make(data, split));
			const uint32_t continued = ~txt_number_crc32c_update(first, dd_view_u8_make(data + split, len - split));
			df_expect_u32_eq(t, continued, df_crc32c(dd_view_u8_make(data, len)), "crc32 dispatched boundary", __FILE__,
			                 __LINE__);
		}
	}
}

static void make_phash_field(int32_t seed, uint8_t out[DF_PHASH_PIXELS])
{
	for (uint32_t y = 0; y < DF_PHASH_EXTENT; ++y)
	{
		for (uint32_t x = 0; x < DF_PHASH_EXTENT; ++x)
		{
			const uint32_t v = (x * 7u + y * 13u + (uint32_t)seed * 29u) % 251u;
			out[y * DF_PHASH_EXTENT + x] = (uint8_t)((v * v) % 256u);
		}
	}
}

static void should_calc_perceptual_hashes(dd_test* t)
{
	uint8_t field[DF_PHASH_PIXELS];
	make_phash_field(1, field);
	const uint64_t hash = df_perceptual_hash(dd_view_of(field, sizeof field));

	df_expect_bool_eq(t, true, df_phash_is_usable(hash), "a detailed field hashes", __FILE__, __LINE__);
	df_expect_u64_eq(t, hash, df_perceptual_hash(dd_view_of(field, sizeof field)), "the same pixels hash the same",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_phash_distance(hash, hash), "distance to itself", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, hash & UINT64_C(1), "a real hash never sets the reserved bit", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_phash_is_usable(DF_PHASH_DECLINED), "the declined marker is not a hash", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_phash_is_usable(0), "not computed is not a hash", __FILE__, __LINE__);

	uint8_t brightened[DF_PHASH_PIXELS];
	for (size_t i = 0; i < DF_PHASH_PIXELS; ++i)
	{
		const int32_t v = (int32_t)field[i] + 20;
		brightened[i] = (uint8_t)(v > 255 ? 255 : v);
	}
	df_expect_bool_eq(t, true,
	                  df_phash_distance(hash, df_perceptual_hash(dd_view_of(brightened, sizeof brightened))) <= 6,
	                  "brightness does not change the picture", __FILE__, __LINE__);

	uint8_t other[DF_PHASH_PIXELS];
	make_phash_field(9, other);
	df_expect_bool_eq(t, true, df_phash_distance(hash, df_perceptual_hash(dd_view_of(other, sizeof other))) > 6,
	                  "a different picture is far away", __FILE__, __LINE__);

	uint8_t blank[DF_PHASH_PIXELS];
	memset(blank, 128, sizeof blank);
	df_expect_bool_eq(t, false, df_phash_is_usable(df_perceptual_hash(dd_view_of(blank, sizeof blank))),
	                  "a blank image has no opinion", __FILE__, __LINE__);

	blank[0] = 129;
	df_expect_bool_eq(t, false, df_phash_is_usable(df_perceptual_hash(dd_view_of(blank, sizeof blank))),
	                  "one different pixel is not detail", __FILE__, __LINE__);

	df_expect_u64_eq(t, 0, df_perceptual_hash((dd_view_u8){NULL, DF_PHASH_PIXELS}), "no pixels", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, df_perceptual_hash(dd_view_of(field, DF_PHASH_PIXELS - 1)), "short buffer", __FILE__,
	                 __LINE__);
}

static uint64_t phash_of_file(dd_string name)
{
	uint8_t dir_buf[DF_PATH_CAP];
	const dd_string dir = df_test_files_folder(dd_slice_of(dir_buf, sizeof dir_buf));
	char path_buf[DF_PATH_CAP];
	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*s", (int)dir.len, (const char*)dir.p, (int)name.len,
	               (const char*)name.p);
	df_array blob;
	df_array_init(&blob, 1);
	uint64_t res = 0;
	if (df_test_read_file(df_cs(path_buf), &blob) == DD_OK)
	{
		df_files ff;
		if (df_files_init(&ff) == DD_OK)
		{
			res = df_files_calc_perceptual_hash(&ff, df_array_bytes(&blob));
			df_files_free(&ff);
		}
	}
	df_array_free(&blob);
	return res;
}

static df_phash_rotations phash_rotations_of_file(dd_string name)
{
	uint8_t dir_buf[DF_PATH_CAP];
	const dd_string dir = df_test_files_folder(dd_slice_of(dir_buf, sizeof dir_buf));
	char path_buf[DF_PATH_CAP];
	(void)snprintf(path_buf, sizeof path_buf, "%.*s/%.*s", (int)dir.len, (const char*)dir.p, (int)name.len,
	               (const char*)name.p);
	df_array blob;
	df_array_init(&blob, 1);
	df_phash_rotations res = {{0, 0, 0, 0}};
	if (df_test_read_file(df_cs(path_buf), &blob) == DD_OK)
	{
		df_files ff;
		if (df_files_init(&ff) == DD_OK)
		{
			res = df_files_calc_perceptual_hash_rotations(&ff, df_array_bytes(&blob));
			df_files_free(&ff);
		}
	}
	df_array_free(&blob);
	return res;
}

static void should_recognise_the_same_picture(dd_test* t)
{
	const uint64_t original = phash_of_file(df_cs("Test.jpg"));
	const uint64_t resized = phash_of_file(df_cs("Small.jpg"));
	df_expect_bool_eq(t, true, df_phash_is_usable(original), "Test.jpg hashes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_phash_is_usable(resized), "Small.jpg hashes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_phash_distance(original, resized), "a resized copy is the same picture", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, df_phash_distance(original, phash_of_file(df_cs("Test90.jpg"))) > 20,
	                  "a rotated copy is not the same bitmap", __FILE__, __LINE__);

	const uint64_t unrelated = phash_of_file(df_cs("IMG_0096.JPG"));
	df_expect_bool_eq(t, true, df_phash_is_usable(unrelated), "an unrelated photo hashes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_phash_distance(original, unrelated) > 20, "an unrelated photo is far away", __FILE__,
	                  __LINE__);
}

static void should_recognise_a_rotated_picture(dd_test* t)
{
	const uint64_t original = phash_of_file(df_cs("Test.jpg"));
	df_expect_bool_eq(t, true, df_phash_is_usable(original), "Test.jpg hashes", __FILE__, __LINE__);

	const char* names[3] = {"Test90.jpg", "Test180.jpg", "Test270.jpg"};
	for (int i = 0; i < 3; ++i)
	{
		const df_phash_rotations rotated = phash_rotations_of_file(df_cs(names[i]));
		df_expect_bool_eq(t, true, df_phash_is_usable(rotated.h[0]), "a turned copy hashes", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_phash_rotations_distance(original, rotated) <= 6,
		                  "a turned copy is the same picture", __FILE__, __LINE__);
	}

	const uint64_t lossless = phash_of_file(df_cs("Lossless0.jpg"));
	df_expect_bool_eq(t, true, df_phash_is_usable(lossless), "Lossless0.jpg hashes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_phash_rotations_distance(lossless, phash_rotations_of_file(df_cs("Lossless90.jpg"))) <= 6,
	                  "a losslessly rotated copy matches", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_phash_rotations_distance(phash_of_file(df_cs("Test90.jpg")),
	                                              phash_rotations_of_file(df_cs("Test.jpg"))) <= 6,
	                  "the turned file recognises the upright original", __FILE__, __LINE__);
	const df_phash_rotations test = phash_rotations_of_file(df_cs("Test.jpg"));
	df_expect_bool_eq(t, true, df_phash_is_usable(test.h[0]), "the upright original keeps a usable set of turns",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_phash_rotations_distance(original, phash_rotations_of_file(df_cs("IMG_0096.JPG"))) > 6,
	                  "an unrelated photo stays clear in every orientation", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_phash_rotations_distance(original, phash_rotations_of_file(df_cs("Lossless0.jpg"))) > 6,
	                  "a second unrelated photo stays clear in every orientation", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_phash_rotations_distance(original, phash_rotations_of_file(df_cs("Small.jpg"))),
	                 "a resized copy still matches at zero", __FILE__, __LINE__);
}

static void should_convert_utf8(dd_test* t)
{
	const char* strings[] = {
		"In vollen Z\xc3\xbcgen genie\xc3\x9f"
		"en",
		"N\xc3\xa6ldens takvinge",
		"\xf0\x9f\x92\x89\xf0\x9f\x92\x8e\xf0\x9f\x91\xa6\xf0\x9f\x8f\xbb\xf0\x9f\x91\x93\xe2\x9a\xa1",
		"\xc5\xbdi\xc5\xbekov",
		"\xd0\x94\xd0\xbe\xd0\xb1\xd1\x80\xd0\xbe\xd0\xb3\xd0\xbe \xd1\x80\xd0\xb0\xd0\xbd\xd0\xba\xd1\x83!",
		"Japanese \xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf\xe4\xb8\x96\xe7\x95\x8c",
		"Arabic \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa7\xd9\x84\xd8\xb9\xd8\xa7\xd9\x84\xd9\x85",
	};

	for (size_t i = 0; i < sizeof strings / sizeof strings[0]; ++i)
	{
		const dd_string src = df_cs(strings[i]);
		uint16_t u16[128];
		size_t units = 0;
		if (DD_EXPECT_OK(t, txt_utf8_to_utf16(src, (dd_slice_u16){u16, 128}, &units)))
		{
			uint8_t u8[256];
			size_t bytes = 0;
			if (DD_EXPECT_OK(t, txt_utf16_to_utf8((dd_view_u16){u16, units}, dd_slice_of(u8, sizeof u8), &bytes)))
			{
				df_expect_text_eq(t, src, dd_string_make(u8, bytes), "utf8 round-trip", __FILE__, __LINE__);
			}
		}
	}

	uint8_t enc[8];
	const size_t n = txt_utf8_encode((uint32_t)DF_ICON_FIT & 0xFFFFu, dd_slice_of(enc, sizeof enc));
	df_expect_size_eq(t, 3, n, "icon UTF-8 byte count", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, DF_ICON_ROTATE_CLOCKWISE != DF_ICON_ROTATE_ANTICLOCKWISE,
	                  "the two rotations are different glyphs", __FILE__, __LINE__);

	const uint16_t icon_u16[1] = {(uint16_t)DF_ICON_FIT};
	uint8_t icon_u8[8];
	size_t icon_u8_len = 0;
	if (DD_EXPECT_OK(t,
	                 txt_utf16_to_utf8((dd_view_u16){icon_u16, 1}, dd_slice_of(icon_u8, sizeof icon_u8), &icon_u8_len)))
	{
		uint16_t icon_rt[4];
		size_t icon_rt_len = 0;
		if (DD_EXPECT_OK(t, txt_utf8_to_utf16(dd_string_make(icon_u8, icon_u8_len), (dd_slice_u16){icon_rt, 4},
		                                      &icon_rt_len)))
		{
			df_expect_bool_eq(t, true, icon_rt_len == 1 && icon_rt[0] == icon_u16[0], "icon to utf8", __FILE__,
			                  __LINE__);
		}
		df_expect_text_eq(t, dd_string_make(icon_u8, icon_u8_len), dd_string_make(enc, n), "char32_to_utf8 for icon",
		                  __FILE__, __LINE__);
	}
}

static bool is_line_break_sep(uint8_t c)
{
	return c == '\n' || c == '\r';
}

static void should_split(dd_test* t)
{
	dd_string parts[16];
	size_t count = 0;

	const char* s1 = "H:\\2-Archief VIDEO priv\xc3\xa9\\Eigen video's\nF:\\1-Archief FOTOGRAFIE priv\xc3\xa9";
	/* Split on '\n' */
	(void)txt_str_split(df_cs(s1), false, txt_str_is_genre_separator, (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 2, count, "Split count", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("H:\\2-Archief VIDEO priv\xc3\xa9\\Eigen video's"), parts[0], "Split 1", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("F:\\1-Archief FOTOGRAFIE priv\xc3\xa9"), parts[1], "Split 2", __FILE__, __LINE__);

	const char* s2 = "aaa 'bbb ccc' ddd \"ee ff \"";
	(void)txt_str_split(df_cs(s2), true, NULL, (dd_slice_string){parts, 16}, &count);
	df_expect_text_ieq(t, df_cs("aaa"), parts[0], "Split 1", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("bbb ccc"), parts[1], "Split 2", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("ddd"), parts[2], "Split 3", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("ee ff "), parts[3], "Split 4", __FILE__, __LINE__);

	const char* s3 =
		"\xd0\x94\xd0\xbe\xd0\xb1\xd1\x80\xd0\xbe\xd0\xb3\xd0\xbe \xd1\x80\xd0\xb0\xd0\xbd\xd0\xba\xd1\x83!";
	(void)txt_str_split(df_cs(s3), true, NULL, (dd_slice_string){parts, 16}, &count);
	df_expect_text_ieq(t, df_cs("\xd1\x80\xd0\xb0\xd0\xbd\xd0\xba\xd1\x83!"), parts[1], "Split 5", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("Jane O'Brien; Alex"), true, txt_str_is_artist_separator, (dd_slice_string){parts, 16},
	                    &count);
	df_expect_size_eq(t, 2, count, "internal apostrophe does not merge names", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Jane O'Brien"), parts[0], "internal apostrophe is preserved", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" Alex"), parts[1], "separator policy still owns surrounding spaces", __FILE__,
	                  __LINE__);

	(void)txt_str_split(df_cs("'Jane; O\\'Brien';\"Alex, Pat\";Sam"), true, txt_str_is_artist_separator,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 3, count, "outer quotes protect separators", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Jane; O\\'Brien"), parts[0], "single-quoted separator", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Alex, Pat"), parts[1], "double-quoted separator", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Sam"), parts[2], "unquoted tail", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("Jane; \"Smith; Pat\""), true, txt_str_is_artist_separator, (dd_slice_string){parts, 16},
	                    &count);
	df_expect_size_eq(t, 2, count, "quote after separator whitespace wraps", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Smith; Pat"), parts[1], "separator whitespace is outside the wrapping quote", __FILE__,
	                  __LINE__);

	(void)txt_str_split(df_cs("\"Weird Al\" Yankovic; Madonna"), true, txt_str_is_artist_separator,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 2, count, "quoted prefix does not swallow artist separator", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("\"Weird Al\" Yankovic"), parts[0], "quoted prefix stays literal", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" Madonna"), parts[1], "quoted prefix tail splits", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("\"Doe, Jane\" ; Alex"), true, txt_str_is_artist_separator, (dd_slice_string){parts, 16},
	                    &count);
	df_expect_size_eq(t, 2, count, "space before separator keeps wrapping quote", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Doe, Jane"), parts[0], "wrapped token before spaced separator", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" Alex"), parts[1], "spaced separator tail splits", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("\"Doe, Jane\" "), true, txt_str_is_artist_separator, (dd_slice_string){parts, 16},
	                    &count);
	df_expect_size_eq(t, 1, count, "trailing whitespace keeps wrapping quote", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Doe, Jane"), parts[0], "trailing whitespace outside quote", __FILE__, __LINE__);

	const txt_str_separator_fn preds[2] = {txt_str_is_artist_separator, txt_str_is_genre_separator};
	for (size_t pi = 0; pi < 2u; ++pi)
	{
		(void)txt_str_split(df_cs("\"Doe, Jane\" \tAlex"), true, preds[pi], (dd_slice_string){parts, 16}, &count);
		df_expect_size_eq(t, 2, count, "space then tab after a closing quote ends the token", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Doe, Jane"), parts[0], "quoted token before a space and tab separator", __FILE__,
		                  __LINE__);
		df_expect_text_eq(t, df_cs("Alex"), parts[1], "token after a space and tab separator", __FILE__, __LINE__);
	}

	(void)txt_str_split(df_cs("Jane Doe; 'Bud' Abbott; Lou Costello"), true, txt_str_is_artist_separator,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 3, count, "quoted first word does not swallow later separators", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" 'Bud' Abbott"), parts[1], "quoted first word stays literal", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" Lou Costello"), parts[2], "tail after quoted first word splits", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("Alex; 'Til Tuesday; Bob"), true, txt_str_is_artist_separator,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 3, count, "unmatched leading quote does not swallow later separators", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" 'Til Tuesday"), parts[1], "unmatched leading quote stays literal", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(" Bob"), parts[2], "tail after unmatched quote splits", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("\"C:\\Photos\"\n\"D:\\\""), true, is_line_break_sep, (dd_slice_string){parts, 16},
	                    &count);
	df_expect_size_eq(t, 2, count, "quoted collection roots split", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("C:\\Photos"), parts[0], "quoted collection root", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("D:\\"), parts[1], "quoted drive root keeps trailing slash", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("\"D:\\\" -no-gpu"), true, txt_str_is_white_space, (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 2, count, "quoted drive-root argument splits from switch", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("D:\\"), parts[0], "quoted drive-root argument", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("-no-gpu"), parts[1], "switch after quoted drive-root", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("\"C:\\My Photos\\\" -no-gpu"), true, txt_str_is_white_space,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 2, count, "quoted trailing-slash path splits from switch", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("C:\\My Photos\\"), parts[0], "quoted trailing-slash path", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("-no-gpu"), parts[1], "switch after quoted trailing-slash path", __FILE__, __LINE__);

	enum
	{
		ESCAPED_ARTIST_COUNT = 50000
	};
	df_array long_escaped;
	df_array_init(&long_escaped, 1);
	for (int32_t i = 0; i < ESCAPED_ARTIST_COUNT; ++i)
	{
		if (i != 0)
		{
			(void)df_array_append(&long_escaped, dd_view_u8_make((const uint8_t*)"\\", 1));
		}
		(void)df_array_append(&long_escaped, dd_view_u8_make((const uint8_t*)"'a", 2));
	}
	df_array long_parts;
	df_array_init(&long_parts, sizeof(dd_string));
	(void)df_array_reserve(&long_parts, ESCAPED_ARTIST_COUNT + 4);
	long_parts.count = ESCAPED_ARTIST_COUNT + 4;
	(void)txt_str_split(dd_string_make(long_escaped.p, long_escaped.count), true, txt_str_is_artist_separator,
	                    (dd_slice_string){(dd_string*)long_parts.p, long_parts.count}, &count);
	df_expect_size_eq(t, ESCAPED_ARTIST_COUNT, count, "long escaped-quote artist text splits", __FILE__, __LINE__);
	if (count > 0)
	{
		const dd_string* lp = (const dd_string*)long_parts.p;
		df_expect_text_eq(t, df_cs("'a"), lp[0], "long escaped-quote first token", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("'a"), lp[count - 1], "long escaped-quote last token", __FILE__, __LINE__);
		for (size_t i = 0; i < count; ++i)
		{
			df_expect_text_eq(t, df_cs("'a"), lp[i], "long escaped-quote token", __FILE__, __LINE__);
		}
	}

	(void)df_array_append(&long_escaped, dd_view_u8_make((const uint8_t*)"'b", 2));
	(void)txt_str_split(dd_string_make(long_escaped.p, long_escaped.count), true, txt_str_is_artist_separator,
	                    (dd_slice_string){(dd_string*)long_parts.p, long_parts.count}, &count);
	df_expect_size_eq(t, ESCAPED_ARTIST_COUNT, count, "escaped-quote chain ending in an unclosed quote splits",
	                  __FILE__, __LINE__);
	if (count > 0)
	{
		const dd_string* lp = (const dd_string*)long_parts.p;
		df_expect_text_eq(t, df_cs("'a"), lp[0], "stopped chain first token", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("'a'b"), lp[count - 1], "stopped chain keeps the unclosed quote literal", __FILE__,
		                  __LINE__);
	}
	df_array_free(&long_parts);
	df_array_free(&long_escaped);

	df_array long_blank;
	df_array_init(&long_blank, 1);
	(void)df_array_append(&long_blank, dd_view_u8_make((const uint8_t*)"A;", 2));
	(void)df_array_reserve(&long_blank, 2u + 200000u + 1u);
	long_blank.count = 2u + 200000u + 1u;
	memset(long_blank.p + 2, ' ', 200000);
	long_blank.p[2u + 200000u] = 'B';
	(void)txt_str_split(dd_string_make(long_blank.p, long_blank.count), true, txt_str_is_artist_separator,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 2, count, "long whitespace-prefix token splits", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("A"), parts[0], "long whitespace first token", __FILE__, __LINE__);
	df_expect_size_eq(t, 200001u, parts[1].len, "long whitespace token length", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, parts[1].len > 0 && parts[1].p[0] == ' ', "long whitespace token starts with space",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, parts[1].len > 0 && parts[1].p[parts[1].len - 1] == 'B',
	                  "long whitespace token keeps tail", __FILE__, __LINE__);
	df_array_free(&long_blank);

	(void)txt_str_split(df_cs("\"Jane 'JJ' Doe\" 'Alex \"Ace\" Roe' \"unmatched"), true, NULL,
	                    (dd_slice_string){parts, 16}, &count);
	df_expect_size_eq(t, 3, count, "mixed quote characters split into tokens", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Jane 'JJ' Doe"), parts[0], "inner single quotes preserved", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Alex \"Ace\" Roe"), parts[1], "inner double quotes preserved", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("\"unmatched"), parts[2], "unmatched wrapping quote stays literal", __FILE__, __LINE__);
}

static void should_split_genre(dd_test* t)
{
	dd_string parts[8];
	size_t count = 0;

	(void)txt_str_split(df_cs("Rock; Pop ; Hip Hop"), false, txt_str_is_genre_separator, (dd_slice_string){parts, 8},
	                    &count);
	df_expect_size_eq(t, 3, count, "genre part count", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Rock"), txt_str_trim(parts[0]), "genre 1", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Pop"), txt_str_trim(parts[1]), "genre 2", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Hip Hop"), txt_str_trim(parts[2]), "genre 3", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("Action & Adventure; R&B/Soul"), false, txt_str_is_genre_separator,
	                    (dd_slice_string){parts, 8}, &count);
	df_expect_size_eq(t, 2, count, "genre part count 2", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Action & Adventure"), txt_str_trim(parts[0]), "genre with ampersand", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("R&B/Soul"), txt_str_trim(parts[1]), "genre with slash", __FILE__, __LINE__);

	(void)txt_str_split(df_cs("Jazz"), false, txt_str_is_genre_separator, (dd_slice_string){parts, 8}, &count);
	df_expect_size_eq(t, 1, count, "single genre part count", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Jazz"), txt_str_trim(parts[0]), "single genre", __FILE__, __LINE__);
}

static void should_parse_dates(dd_test* t)
{
	const txt_words* w = txt_words_english();
	txt_date d = {0};

	df_expect_bool_eq(t, true, txt_date_parse(&d, df_cs("2006-01-14 15:51:31"), w), "an ISO date parses", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 2006, txt_date_to_day(d).year, "an ISO date year", __FILE__, __LINE__);
	df_expect_i32_eq(t, 31, txt_date_to_day(d).second, "including its seconds", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_date_parse(&d, df_cs("2006:01:14 15:51:31"), w), "an EXIF date parses", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 2006, txt_date_to_day(d).year, "EXIF year", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_date_parse(&d, df_cs("2011-10-03T02:59:13.000000Z"), w), "fractional seconds parse",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 13, txt_date_to_day(d).second, "fractional seconds truncate to the second", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, txt_date_parse(&d, df_cs("2006-01-14 15:51:inf"), w), "infinite seconds is not a date",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_date_parse(&d, df_cs("2006-01-14 15:51:nan"), w),
	                  "seconds that are not a number is not a date", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_date_parse(&d, df_cs("2006-01-14 15:51:1e400"), w),
	                  "an overflowing seconds exponent is not a date", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_date_parse(&d, df_cs("2006-01-14 15:51:-1"), w), "negative seconds is not a date",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_date_parse(&d, df_cs("2006-01-14 15:51:99"), w),
	                  "seconds past a leap second is not a date", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_date_parse(&d, df_cs("2006-01-14 15:51:60"), w), "a leap second still is", __FILE__,
	                  __LINE__);
}

static void should_convert_local_dates_with_date_specific_rules(dd_test* t)
{
	int64_t out = 0;
	df_expect_bool_eq(t, true, sys_utc_to_local(SYS_TIME_UNSET, &out) != DD_OK,
	                  "an absent UTC timestamp remains absent", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sys_local_to_utc(SYS_TIME_UNSET, &out) != DD_OK,
	                  "an absent local timestamp remains absent", __FILE__, __LINE__);

	const txt_day days[4] = {
		{.year = 2024, .month = 1, .day = 15, .hour = 12, .minute = 0, .second = 0},
		{.year = 2024, .month = 7, .day = 15, .hour = 12, .minute = 0, .second = 0},
		{.year = 2024, .month = 3, .day = 10, .hour = 3, .minute = 30, .second = 0},
		{.year = 2024, .month = 11, .day = 3, .hour = 3, .minute = 30, .second = 0},
	};
	for (size_t i = 0; i < 4; ++i)
	{
		struct tm local = {0};
		local.tm_year = days[i].year - 1900;
		local.tm_mon = days[i].month - 1;
		local.tm_mday = days[i].day;
		local.tm_hour = days[i].hour;
		local.tm_min = days[i].minute;
		local.tm_isdst = -1;
		const time_t unix_time = mktime(&local);
		const int64_t fraction = 1234567;
		const int64_t expected = ((int64_t)unix_time + INT64_C(11644473600)) * INT64_C(10000000) + fraction;
		const int64_t wall = (int64_t)txt_date_from_day(days[i]).intervals + fraction;
		int64_t utc = 0;
		(void)sys_local_to_utc(wall, &utc);
		df_expect_i64_eq(t, expected, utc, "local conversion matches the date-specific timezone rule", __FILE__,
		                 __LINE__);
	}
}

static void should_extract_url(dd_test* t)
{
	const dd_string input1 = df_cs("Visit my website at https://www.example.com for more info.");
	const dd_string input2 = df_cs("Check out this article: http://anotherexample.org/article");
	const dd_string input3 = df_cs("No URLs here.");
	const dd_string input4 = df_cs(
		"Quite nice  <a href=\"http://bighugelabs.com/flickr/onblack.php?id=1397504988\"> On Black</a>");

	df_expect_text_ieq(t, df_cs("https://www.example.com"), txt_str_url_extract(input1), "extract url", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("http://anotherexample.org/article"), txt_str_url_extract(input2), "extract url",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), txt_str_url_extract(input3), "extract url", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("http://bighugelabs.com/flickr/onblack.php?id=1397504988"), txt_str_url_extract(input4),
	                   "extract url", __FILE__, __LINE__);

	dd_string links[8];
	size_t count = 0;
	const dd_string multi = df_cs(
		"See https://example.com/a and https://example.com/b then https://example.com/a again.");
	if (DD_EXPECT_OK(t, txt_str_url_extract_all(multi, (dd_slice_string){links, 8}, &count)))
	{
		df_expect_size_eq(t, 2, count, "repeated url listed once", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("https://example.com/a"), links[0], "first url in source order", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("https://example.com/b"), links[1], "second url in source order", __FILE__,
		                   __LINE__);
	}
	count = 99;
	(void)txt_str_url_extract_all(input3, (dd_slice_string){links, 8}, &count);
	df_expect_size_eq(t, 0, count, "no urls found", __FILE__, __LINE__);
}

static void should_match_wildcard(dd_test* t)
{
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs(""), df_cs("")), "empty", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs(""), df_cs("*")), "*", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs(" "), df_cs("*")), "*", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs(" "), df_cs(" *")), " *", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_wildcard_icmp(df_cs(" "), df_cs("  *")), "  *", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("hello world"), df_cs("hello world")), "hello world", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("hello ?! world"), df_cs("hello * world")), "hello * world",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("hello-xx-world"), df_cs("hello*world")), "hello*world",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_wildcard_icmp(df_cs("hello-xx-world"), df_cs("hello *world")), "hello *world",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("hello-xx-world"), df_cs("*world")), "*world", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("hello-xx-world"), df_cs("hello*")), "hello*", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("HELLO-XX-WORLD"), df_cs("hello*")), "hello*", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("HELLO-XX-WORLD"), df_cs("hello*world")), "hello*world",
	                  __FILE__, __LINE__);

	df_expect_i32_eq(
		t, 0,
		txt_icmp(
			df_cs("\xd0\x94\xd0\x9e\xd0\x91\xd0\xa0\xd0\x9e\xd0\x93\xd0\x9e \xd0\xa0\xd0\x90\xd0\x9d\xd0\x9a\xd0\xa3"),
			df_cs("\xd0\x94\xd0\xbe\xd0\xb1\xd1\x80\xd0\xbe\xd0\xb3\xd0\xbe \xd1\x80\xd0\xb0\xd0\xbd\xd0\xba\xd1\x83")),
		"Доброго ранку", __FILE__, __LINE__);
	df_expect_i32_eq(
		t, 0,
		txt_icmp(
			df_cs("ARABIC \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa7\xd9\x84\xd8\xb9\xd8\xa7\xd9\x84\xd9\x85"),
			df_cs("Arabic \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa7\xd9\x84\xd8\xb9\xd8\xa7\xd9\x84\xd9\x85")),
		"Arabic مرحبا العالم", __FILE__, __LINE__);
	df_expect_i32_eq(
		t, 0,
		txt_icmp(df_cs("JAPANESE \xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf\xe4\xb8\x96\xe7\x95\x8c"),
	             df_cs(
					 "Japanese \xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf\xe4\xb8\x96\xe7\x95\x8c")),
		"Japanese こんにちは世界", __FILE__, __LINE__);
	df_expect_i32_eq(
		t, 0,
		txt_icmp(df_cs("\xf0\x9f\x92\x89\xf0\x9f\x92\x8e\xf0\x9f\x91\xa6\xf0\x9f\x8f\xbb\xf0\x9f\x91\x93\xe2\x9a\xa1"),
	             df_cs("\xf0\x9f\x92\x89\xf0\x9f\x92\x8e\xf0\x9f\x91\xa6\xf0\x9f\x8f\xbb\xf0\x9f\x91\x93\xe2\x9a\xa1")),
		"💉💎👦🏻👓⚡", __FILE__, __LINE__);

	df_expect_bool_eq(
		t, true,
		txt_wildcard_icmp(
			df_cs("\xd0\x94\xd0\xbe\xd0\xb1\xd1\x80\xd0\xbe\xd0\xb3\xd0\xbe \xd1\x80\xd0\xb0\xd0\xbd\xd0\xba\xd1\x83"),
			df_cs("\xd0\x94\xd0\xbe\xd0\xb1\xd1\x80\xd0\xbe\xd0\xb3\xd0\xbe*")),
		"Доброго*", __FILE__, __LINE__);
	df_expect_bool_eq(
		t, true,
		txt_wildcard_icmp(
			df_cs("\xd0\x94\xd0\x9e\xd0\x91\xd0\xa0\xd0\x9e\xd0\x93\xd0\x9e \xd0\xa0\xd0\x90\xd0\x9d\xd0\x9a\xd0\xa3"),
			df_cs("\xd0\x94\xd0\xbe\xd0\xb1\xd1\x80\xd0\xbe\xd0\xb3\xd0\xbe*")),
		"Доброго*", __FILE__, __LINE__);
	df_expect_bool_eq(
		t, true,
		txt_wildcard_icmp(
			df_cs("\xd0\x94\xd0\x9e\xd0\x91\xd0\xa0\xd0\x9e\xd0\x93\xd0\x9e \xd0\xa0\xd0\x90\xd0\x9d\xd0\x9a\xd0\xa3"),
			df_cs("*\xd1\x80\xd0\xb0\xd0\xbd\xd0\xba\xd1\x83")),
		"*ранку", __FILE__, __LINE__);
	df_expect_bool_eq(
		t, true,
		txt_wildcard_icmp(
			df_cs("\xf0\x9f\x92\x89\xf0\x9f\x92\x8e\xf0\x9f\x91\xa6\xf0\x9f\x8f\xbb\xf0\x9f\x91\x93\xe2\x9a\xa1"),
			df_cs("*\xf0\x9f\x92\x8e*")),
		"*💎*", __FILE__, __LINE__);
	df_expect_bool_eq(
		t, true,
		txt_wildcard_icmp(
			df_cs("\xf0\x9f\x92\x89\xf0\x9f\x92\x8e\xf0\x9f\x91\xa6\xf0\x9f\x8f\xbb\xf0\x9f\x91\x93\xe2\x9a\xa1"),
			df_cs("\xf0\x9f\x92\x89*")),
		"💉*", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_wildcard_icmp(df_cs("\xce\x9f\xce\xb4\xcf\x8c\xcf\x82"), df_cs("\xce\xbf\xce\xb4*")),
	                  "οδ*", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_wildcard_icmp(df_cs("\xce\x9f\xce\xb4\xcf\x8c\xcf\x82"), df_cs("sd*")), "sd*",
	                  __FILE__, __LINE__);
}

static void should_detect_wildcard(dd_test* t)
{
	df_expect_bool_eq(t, false, txt_is_wildcard(df_cs("")), "empty", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_is_wildcard(df_cs("abcdef")), "plain", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_is_wildcard(df_cs("abc*")), "star", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_is_wildcard(df_cs("abc\\*")), "star after separator", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_is_wildcard(df_cs("abc\\*ef")), "pattern after separator", __FILE__, __LINE__);
}

// Issue #134 - startup must process the profile and collection switches even after the stack buffer fills.
static void should_read_switches_from_a_long_command_line(dd_test* t)
{
	char text[2048];
	txt_str_out args = txt_str_out_make(dd_slice_of(text, sizeof text));
	for (size_t i = 0; i < 126; ++i)
	{
		txt_str_out_add(&args, df_cs("-no-gpu "));
	}
	txt_str_out_add(&args, df_cs("\"-profile:Test profile\" \"-collection:Test collection\""));

	df_command_line* cl = dd_alloc(t->alloc, sizeof *cl);
	if (!DD_EXPECT(t, cl != NULL))
	{
		return;
	}
	if (!DD_EXPECT_OK(t, df_command_line_parse(cl, txt_str_out_text(&args))))
	{
		dd_free(t->alloc, cl, sizeof *cl);
		return;
	}
	df_expect_text_eq(t, df_cs("Test profile"), df_cs(cl->profile_folder), "profile at the stack limit", __FILE__,
	                  __LINE__);

	txt_str_out_add(&args, df_cs(" -new-window"));
	if (!DD_EXPECT_OK(t, df_command_line_parse(cl, txt_str_out_text(&args))))
	{
		dd_free(t->alloc, cl, sizeof *cl);
		return;
	}
	df_expect_text_eq(t, df_cs("Test profile"), df_cs(cl->profile_folder), "profile survives growth", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("Test collection"), df_cs(cl->collection_folder), "collection survives growth", __FILE__,
	                  __LINE__);
	DD_EXPECT(t, cl->no_gpu && cl->new_window);

	dd_tally_refuse_nth(&t->tally, 1);
	const dd_status refused = df_command_line_parse(cl, txt_str_out_text(&args));
	t->tally.refuse_at = 0;
	dd_test_expect_status(t, DD_NO_MEMORY, refused, "a refused allocation stops the parse", __FILE__, __LINE__);
	DD_EXPECT(t, cl->profile_folder[0] == '\0' && !cl->no_gpu && !cl->new_window);
	dd_free(t->alloc, cl, sizeof *cl);
}

// Review of the C port - an argument the shell passed whole stays whole, whatever quotes or white space it holds,
// as a Linux file name may.
static void should_parse_start_arguments_whole(dd_test* t)
{
	df_command_line* cl = dd_alloc(t->alloc, sizeof *cl);
	if (!DD_EXPECT(t, cl != NULL))
	{
		return;
	}
	const dd_string args[] = {df_cs("diffractor"), df_cs("-profile:a\" b\tc"), df_cs(""), df_cs("-no-gpu")};
	DD_EXPECT_OK(t, df_command_line_parse_args(cl, (dd_view_string){args, 4}));
	df_expect_text_eq(t, df_cs("a\" b\tc"), df_cs(cl->profile_folder), "the quoted argument is one value", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, cl->no_gpu, "and the next argument is still read", __FILE__, __LINE__);
	dd_free(t->alloc, cl, sizeof *cl);
}

static void should_parse_command_line(dd_test* t)
{
	df_command_line* cl = dd_alloc(t->alloc, sizeof *cl);
	if (!DD_EXPECT(t, cl != NULL))
	{
		return;
	}
	char* cmd = dd_alloc(t->alloc, DF_PATH_CAP);
	if (!DD_EXPECT(t, cmd != NULL))
	{
		dd_free(t->alloc, cl, sizeof *cl);
		return;
	}
	df_command_line_reset(cl);
	df_command_line_parse(cl, df_cs("-no-gpu"));
	df_expect_bool_eq(t, true, cl->no_gpu, "no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cl->no_indexing, "no_indexing", __FILE__, __LINE__);

	df_command_line_reset(cl);
	df_command_line_parse(cl, df_cs(is_windows_semantics() ? "/new-window" : "-new-window"));
	df_expect_bool_eq(t, true, cl->new_window, "new-window accepts the Explorer switch spelling", __FILE__, __LINE__);
	uint8_t restart_buf[256];
	const dd_string restart = df_command_line_format_restart(cl, dd_slice_of(restart_buf, sizeof restart_buf));
	df_expect_bool_eq(t, true, txt_contains(restart, df_cs("-new-window")), "an independent restart stays independent",
	                  __FILE__, __LINE__);

	uint8_t test_dir_buf[DF_PATH_CAP];
	const dd_string test_dir = df_test_files_folder(dd_slice_of(test_dir_buf, sizeof test_dir_buf));
	df_command_line_reset(cl);
	df_command_line_parse(cl, test_dir);
	df_expect_bool_eq(t, false, cl->folder_path[0] == '\0', "folder_path", __FILE__, __LINE__);
	df_expect_text_eq(t, df_string_empty(), sys_path_file_name(df_cs(cl->selection)), "selection name", __FILE__,
	                  __LINE__);
	df_expect_text_ieq(t, test_dir, df_cs(cl->folder_path), "folder path", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cl->no_gpu, "no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cl->no_indexing, "no_indexing", __FILE__, __LINE__);

	char path3_buf[DF_PATH_CAP];
	const dd_string path3 = df_path_combine(test_dir, df_cs("Test.jpg"),
	                                        dd_slice_of((uint8_t*)path3_buf, sizeof path3_buf));
	(void)snprintf(cmd, DF_PATH_CAP, "%.*s -no-indexing", (int)path3.len, (const char*)path3.p);
	df_command_line_reset(cl);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_text_ieq(t, sys_path_folder(path3), df_cs(cl->folder_path), "folder_path", __FILE__, __LINE__);
	df_expect_text_ieq(t, sys_path_file_name(path3), sys_path_file_name(df_cs(cl->selection)), "selection name",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, sys_path_folder(path3), sys_path_folder(df_cs(cl->selection)), "selection folder", __FILE__,
	                   __LINE__);
	df_expect_bool_eq(t, false, cl->no_gpu, "no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cl->no_indexing, "no_indexing", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl),
	                  "explicit startup options are not lost to a handoff", __FILE__, __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s\"", (int)path3.len, (const char*)path3.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, df_command_line_can_forward_file(cl), "a plain file launch can reuse the window",
	                  __FILE__, __LINE__);
	df_command_line_parse(cl, df_cs("-new-window"));
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl), "new-window bypasses forwarding", __FILE__,
	                  __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "-test \"%.*s\"", (int)path3.len, (const char*)path3.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl), "headless commands remain independent", __FILE__,
	                  __LINE__);

	df_command_line_parse(cl, test_dir);
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl),
	                  "folder and blank launches keep their own windows", __FILE__, __LINE__);

	uint8_t spaced_buf[DF_PATH_CAP];
	const dd_string spaced = df_test_temps_next_folder(df_cs("program files"),
	                                                   dd_slice_of(spaced_buf, sizeof spaced_buf));
	(void)snprintf(cmd, DF_PATH_CAP, "--no-gpu \"%.*s\"", (int)spaced.len, (const char*)spaced.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->no_gpu, "no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cl->folder_path[0] == '\0', "folder_path with a space", __FILE__, __LINE__);

	df_command_line_parse(cl, df_cs("----- --no-gpu"));
	df_expect_bool_eq(t, true, cl->no_gpu, "no_gpu", __FILE__, __LINE__);

	const dd_string root_path = is_windows_semantics() && test_dir.len >= 3 ? dd_string_make(test_dir.p, 3)
	                                                                        : df_cs("/");
	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s\" -no-gpu", (int)root_path.len, (const char*)root_path.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->no_gpu, "quoted drive root no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cl->folder_path[0] == '\0', "quoted drive root folder path", __FILE__, __LINE__);

	const char trailing_sep = is_windows_semantics() ? '\\' : '/';
	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s%c\" -no-gpu", (int)spaced.len, (const char*)spaced.p, trailing_sep);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->no_gpu, "quoted trailing slash no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, cl->folder_path[0] == '\0', "quoted trailing slash folder path", __FILE__, __LINE__);

	df_command_line_parse(cl, df_cs("-no-gpu -no-indexing"));
	df_expect_bool_eq(t, true, cl->no_gpu, "multiple options no_gpu", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cl->no_indexing, "multiple options no_indexing", __FILE__, __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "\"-collection:%.*s\" \"%.*s\"", (int)test_dir.len, (const char*)test_dir.p,
	               (int)path3.len, (const char*)path3.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl), "an explicit collection is not lost to a handoff",
	                  __FILE__, __LINE__);

	df_command_line_reset(cl);
	df_command_line_parse(cl, df_cs("\"-collection:C:\\tutorial\\my collection\" -profile:C:\\tutorial\\profile"));
	df_expect_text_ieq(t, df_cs("C:\\tutorial\\my collection"), df_cs(cl->collection_folder), "a collection of its own",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("C:\\tutorial\\profile"), df_cs(cl->profile_folder), "settings and caches kept apart",
	                   __FILE__, __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "-mcp -mcp-ui:offscreen -MCP-ALLOW:write,capture \"%.*s\"", (int)path3.len,
	               (const char*)path3.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->agent.session, "an agent session", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("offscreen"), cl->agent.ui, "where its window is", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("write,capture"), cl->agent.allow_count > 0 ? cl->agent.allow[0] : df_string_empty(),
	                  "what it may do beyond reading", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl),
	                  "an agent session is never handed to a running window", __FILE__, __LINE__);

	df_command_line_reset(cl);
	df_command_line_parse(cl,
	                      df_cs("-tool:movie_check \"projects=C:\\my movies\\trip.dfv\" skip_missing=true -no-gpu"));
	df_expect_text_ieq(t, df_cs("movie_check"), cl->agent.tool, "a single tool call", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2, cl->agent.tool_argument_count, "its arguments are the parts after it", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("projects=C:\\my movies\\trip.dfv"),
	                  cl->agent.tool_argument_count > 0 ? cl->agent.tool_arguments[0] : df_string_empty(),
	                  "a quoted one keeps its space", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cl->no_gpu, "and a switch among them still parses", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cl->selection[0] == '\0', "an argument naming a path is the tool's, not a file to open",
	                  __FILE__, __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s\" -tool:status", (int)path3.len, (const char*)path3.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, false, df_command_line_can_forward_file(cl), "a tool call is never handed to a running window",
	                  __FILE__, __LINE__);

	df_command_line_reset(cl);
	df_command_line_parse(cl, df_cs("-test:movie*"));
	df_expect_bool_eq(t, true, cl->console_test, "a test run", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("movie*"), df_cs(cl->test_filter), "of the tests a filter names", __FILE__, __LINE__);

	const char sep = (char)df_path_separator();
	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s%c**\"", (int)test_dir.len, (const char*)test_dir.p, sep);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->folder_recursive, "a trailing ** opens the subfolders too", __FILE__, __LINE__);
	df_expect_text_ieq(t, test_dir, df_cs(cl->folder_path), "of the named folder", __FILE__, __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s**\" -no-gpu", (int)root_path.len, (const char*)root_path.p);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->folder_recursive, "a drive root with ** is recursive", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cl->no_gpu, "and the rest of the line still parses", __FILE__, __LINE__);

	(void)snprintf(cmd, DF_PATH_CAP, "\"%.*s-missing%c**\"", (int)spaced.len, (const char*)spaced.p, sep);
	df_command_line_parse(cl, df_cs(cmd));
	df_expect_bool_eq(t, true, cl->folder_path[0] == '\0', "a folder that does not exist opens nothing", __FILE__,
	                  __LINE__);

	df_command_line_parse(cl, df_cs("** -no-gpu"));
	df_expect_bool_eq(t, true, cl->folder_path[0] == '\0', "stars alone name no folder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cl->no_gpu, "and do not stop the rest of the line", __FILE__, __LINE__);

	if (is_windows_semantics())
	{
		char bare_cmd[16];
		(void)snprintf(bare_cmd, sizeof bare_cmd, "%.*s**", 2, (const char*)root_path.p);
		df_command_line_parse(cl, df_cs(bare_cmd));
		df_expect_bool_eq(t, true, cl->folder_recursive, "a drive named without its separator", __FILE__, __LINE__);
		df_expect_text_eq(t, root_path, df_cs(cl->folder_path), "is that drive's root", __FILE__, __LINE__);
	}
	dd_free(t->alloc, cmd, DF_PATH_CAP);
	dd_free(t->alloc, cl, sizeof *cl);
}

static void should_trim_strings(dd_test* t)
{
	df_expect_text_ieq(t, df_cs("xxx"), txt_str_trim(df_cs("xxx\n")), "remove cr lf", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("xxx"), txt_str_trim(df_cs("\rxxx\r")), "remove lf", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("xxx"), txt_str_trim(df_cs("   xxx\t\t ")), "remove space", __FILE__, __LINE__);
}

static void should_format_text(dd_test* t)
{
	uint8_t buf[256];
	dd_string out = df_string_empty();

	(void)txt_number_double_text(0.00123, -1, dd_slice_of(buf, sizeof buf), &out);
	df_expect_text_eq(t, df_cs("0.00123"), out, "double", __FILE__, __LINE__);
	(void)txt_number_double_text(0.00123, 3, dd_slice_of(buf, sizeof buf), &out);
	df_expect_text_eq(t, df_cs("0.001"), out, "double 3", __FILE__, __LINE__);
	(void)txt_number_double_text(5.5000, -1, dd_slice_of(buf, sizeof buf), &out);
	df_expect_text_eq(t, df_cs("5.5"), out, "double 5.5", __FILE__, __LINE__);

	const df_fmt_arg order_args[3] = {df_arg_text(df_cs("c")), df_arg_text(df_cs("d")), df_arg_text(df_cs("a"))};
	df_expect_text_eq(t, df_cs("ac-dc"),
	                  df_format(df_cs("{2}{0}-{1}{0}"), (df_fmt_args){order_args, 3}, dd_slice_of(buf, sizeof buf)),
	                  "order", __FILE__, __LINE__);

	const df_fmt_arg int_arg[1] = {df_arg_int(123)};
	df_expect_text_eq(t, df_cs("123"), df_format(df_cs("{}"), (df_fmt_args){int_arg, 1}, dd_slice_of(buf, sizeof buf)),
	                  "int", __FILE__, __LINE__);

	const df_fmt_arg str_arg[1] = {df_arg_text(df_cs("test"))};
	df_expect_text_eq(t, df_cs("-test-"),
	                  df_format(df_cs("-{}-"), (df_fmt_args){str_arg, 1}, dd_slice_of(buf, sizeof buf)), "string_view",
	                  __FILE__, __LINE__);

	const df_fmt_arg args1[1] = {df_arg_int(33)};
	df_expect_text_eq(t, df_cs("33 {} {test}"),
	                  df_format(df_cs("{} {{}} {{test}}"), (df_fmt_args){args1, 1}, dd_slice_of(buf, sizeof buf)),
	                  "braces", __FILE__, __LINE__);

	const df_fmt_arg args2[2] = {df_arg_int(22), df_arg_int(33)};
	df_expect_text_eq(t, df_cs("22 x 33"),
	                  df_format(df_cs("{} x {}"), (df_fmt_args){args2, 2}, dd_slice_of(buf, sizeof buf)), "two args",
	                  __FILE__, __LINE__);

	size_t hex_len = 0;
	(void)txt_str_to_hex_u32(0u, true, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_text_eq(t, df_cs("0"), dd_string_make(buf, hex_len), "zero hex has one digit", __FILE__, __LINE__);
	(void)txt_str_to_hex_u32(0x10u, true, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_text_eq(t, df_cs("10"), dd_string_make(buf, hex_len), "interior zero nibble preserved", __FILE__,
	                  __LINE__);
	(void)txt_str_to_hex_u32(0x1001u, true, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_text_eq(t, df_cs("1001"), dd_string_make(buf, hex_len), "interior zero byte preserved", __FILE__,
	                  __LINE__);
	(void)txt_str_to_hex_u64(UINT64_C(0x100000000), true, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_text_eq(t, df_cs("100000000"), dd_string_make(buf, hex_len), "64-bit scalar width", __FILE__, __LINE__);
	(void)txt_str_to_hex_u32(0xF0u, true, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_text_eq(t, df_cs("F0"), dd_string_make(buf, hex_len), "trailing zero nibble preserved", __FILE__,
	                  __LINE__);
	(void)txt_str_to_hex_u32(0x1001u, true, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_u32_eq(t, 0x1001u, txt_str_hex_to_num(dd_string_make(buf, hex_len)), "scalar hex round-trips", __FILE__,
	                 __LINE__);

	const uint8_t fixed_width[2] = {0x00, 0x10};
	(void)txt_str_to_hex(dd_view_of(fixed_width, 2), false, false, dd_slice_of(buf, sizeof buf), &hex_len);
	df_expect_text_eq(t, df_cs("0010"), dd_string_make(buf, hex_len), "fixed-width hex is unchanged", __FILE__,
	                  __LINE__);
}

static void should_reject_invalid_assertion_inputs(dd_test* t)
{
	dd_test scratch;
	memset(&scratch, 0, sizeof scratch);
	df_expect_bool_eq(t, false, df_expect_near(&scratch, 1.0, (double)NAN, 0.1, "nan actual", __FILE__, __LINE__),
	                  "NaN actual is rejected", __FILE__, __LINE__);
	memset(&scratch, 0, sizeof scratch);
	df_expect_bool_eq(t, false, df_expect_near(&scratch, 1.0, 1.0, (double)NAN, "nan tol", __FILE__, __LINE__),
	                  "NaN tolerance is rejected", __FILE__, __LINE__);
	memset(&scratch, 0, sizeof scratch);
	df_expect_bool_eq(t, false, df_expect_date_eq(&scratch, 100, 110, "dates", __FILE__, __LINE__),
	                  "distinct invalid dates compare by value", __FILE__, __LINE__);
}

static void should_format_a_double_of_any_magnitude(dd_test* t)
{
	uint8_t buf[TXT_NUMBER_DOUBLE_TEXT_MAX];
	dd_string huge = df_string_empty();
	if (DD_EXPECT_OK(t, txt_number_double_text(1e300, 3, dd_slice_of(buf, sizeof buf), &huge)))
	{
		df_expect_size_eq(t, 305, huge.len, "301 integer digits, the point and three decimals", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, huge.len > 0 && huge.p[0] == '1', "led by the value's first digit", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, txt_str_ends(huge, df_cs(".000")), "and closed by the decimals asked for", __FILE__,
		                  __LINE__);
	}

	dd_string lowest = df_string_empty();
	if (DD_EXPECT_OK(t, txt_number_double_text(-DBL_MAX, 2, dd_slice_of(buf, sizeof buf), &lowest)))
	{
		df_expect_size_eq(t, 313, lowest.len, "the sign, all 309 integer digits, the point and two decimals", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, txt_str_starts(lowest, df_cs("-17976931348623157")),
		                  "the most negative double formats whole", __FILE__, __LINE__);
	}

	dd_string ordinary = df_string_empty();
	if (DD_EXPECT_OK(t, txt_number_double_text(2.5, -1, dd_slice_of(buf, sizeof buf), &ordinary)))
	{
		df_expect_text_ieq(t, df_cs("2.5"), ordinary, "an ordinary value is unchanged", __FILE__, __LINE__);
	}
}

static dd_string find_and_format_result(dd_string text, dd_string query, dd_slice_u8 out)
{
	txt_find_part parts[16];
	txt_find_result r = {0};
	(void)txt_ifind2(text, query, 0, (txt_find_part_slice){parts, 16}, &r);
	if (!r.found)
	{
		return df_string_empty();
	}
	size_t pos = 0;
	size_t src = 0;
	for (size_t i = 0; i < r.count && pos < out.len; ++i)
	{
		const size_t off = parts[i].offset;
		const size_t len = parts[i].length;
		if (off > src)
		{
			const size_t n = off - src < out.len - pos ? off - src : out.len - pos;
			memcpy(out.p + pos, text.p + src, n);
			pos += n;
		}
		if (pos < out.len)
		{
			out.p[pos++] = '*';
		}
		const size_t m = len < out.len - pos ? len : out.len - pos;
		memcpy(out.p + pos, text.p + off, m);
		pos += m;
		if (pos < out.len)
		{
			out.p[pos++] = '*';
		}
		src = off + len;
	}
	if (src < text.len && pos < out.len)
	{
		const size_t n = text.len - src < out.len - pos ? text.len - src : out.len - pos;
		memcpy(out.p + pos, text.p + src, n);
		pos += n;
	}
	return dd_string_make(out.p, pos);
}

static void should_find_text(dd_test* t)
{
	uint8_t fmt_buf[128];
	df_expect_text_eq(t, df_cs("*white* on blond"),
	                  find_and_format_result(df_cs("white on blond"), df_cs("white"),
	                                         dd_slice_of(fmt_buf, sizeof fmt_buf)),
	                  "white", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("*whi*te on *bl*ond"),
	                  find_and_format_result(df_cs("white on blond"), df_cs("whi bl"),
	                                         dd_slice_of(fmt_buf, sizeof fmt_buf)),
	                  "whi bl", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("*white* on *blond*"),
	                  find_and_format_result(df_cs("white on blond"), df_cs("white blond"),
	                                         dd_slice_of(fmt_buf, sizeof fmt_buf)),
	                  "white blond", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("*white* bl on *blond*"),
	                  find_and_format_result(df_cs("white bl on blond"), df_cs("white blond"),
	                                         dd_slice_of(fmt_buf, sizeof fmt_buf)),
	                  "white blond", __FILE__, __LINE__);

	txt_find_part parts[8];
	txt_find_result res = {0};
	const dd_string cyr = df_cs("\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82");
	const dd_string sub = df_cs("\xd0\xb2\xd0\xb5");
	if (DD_EXPECT_OK(t, txt_ifind2(cyr, sub, 0, (txt_find_part_slice){parts, 8}, &res)))
	{
		df_expect_bool_eq(t, true, res.found, "cyrillic match found", __FILE__, __LINE__);
		df_expect_u32_eq(t, 6, parts[0].offset, "cyrillic match byte offset", __FILE__, __LINE__);
	}

	(void)txt_ifind2(df_cs("\xce\x9f\xce\xb4\xcf\x8c\xcf\x82"), df_cs("\xce\xbf\xce\xb4"), 0,
	                 (txt_find_part_slice){parts, 8}, &res);
	df_expect_bool_eq(t, true, res.found, "Greek case folds consistently", __FILE__, __LINE__);

	(void)txt_ifind2(df_cs("cr\xc3\xa8me br\xc3\xbbl\xc3\xa9"
	                       "e"),
	                 df_cs("creme brulee"), 0, (txt_find_part_slice){parts, 8}, &res);
	df_expect_bool_eq(t, true, res.found, "Latin accent folding remains intentional", __FILE__, __LINE__);

	(void)txt_ifind2(df_cs("\xce\x9f\xce\xb4\xcf\x8c\xcf\x82"), df_cs("sd"), 0, (txt_find_part_slice){parts, 8}, &res);
	df_expect_bool_eq(t, false, res.found, "Greek omicron is not ASCII s", __FILE__, __LINE__);
}

static void should_compare_versions(dd_test* t)
{
	const char* const replies[] = {"{\"current_version\":\"127.4\"}",
	                               "[]",
	                               "{}",
	                               "{\"current_version\":42}",
	                               "{\"nested\":{\"current_version\":\"2.0.0\"}}",
	                               "{\"current_version\":\"1.29.bad\"}"};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	for (size_t i = 0; i < sizeof replies / sizeof replies[0]; ++i)
	{
		dd_pack pack = {.alloc = df_alloc()};
		const txt_json* doc = NULL;
		if (DD_EXPECT_OK(t, txt_json_parse(df_cs(replies[i]), &scratch, &pack, &doc, NULL)))
		{
			df_expect_text_eq(t, df_cs(i == 0 ? "127.4" : ""), df_update_version(doc), replies[i], __FILE__, __LINE__);
			if (pack.allocated) dd_block_free(&doc->block, df_alloc());
		}
	}
	dd_arena_free(&scratch);

	/* A malformed update must not turn into a plausible release. */
	const char* const bad[] = {"1.29.bad", "1.29", "127.", "1..2", "1.2.3.4.5", "128.3x", "1.2147483648.0"};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		const df_app_version v = df_app_version_parse(df_cs(bad[i]));
		df_expect_bool_eq(t, true, v.major == 0 && v.minor == 0 && v.patch == 0, bad[i], __FILE__, __LINE__);
	}
	uint8_t buf[64];
	const df_app_version cur = df_app_version_parse(df_app_version_text());
	df_expect_text_ieq(t, df_app_version_text(), df_app_version_to_string(cur, dd_slice_of(buf, sizeof buf)),
	                   "Can parse and to_string current version", __FILE__, __LINE__);

	const df_app_version v1 = df_app_version_parse(df_cs("1.23.45"));
	const df_app_version v1b = df_app_version_parse(df_cs("1.23.45"));
	const df_app_version v2 = df_app_version_parse(df_cs("4.56.1"));

	df_expect_text_ieq(t, df_cs("1.23.45"), df_app_version_to_string(v1, dd_slice_of(buf, sizeof buf)),
	                   "Can parse and to_string test version 1", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("4.56.1"), df_app_version_to_string(v2, dd_slice_of(buf, sizeof buf)),
	                   "Can parse and to_string test version 2", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_version_compare(v1, v2) < 0, "Less op version", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_app_version_compare(v2, v1) < 0, "Less op version", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_app_version_compare(v1, v2) == 0, "== op version", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_version_compare(v1, v1b) == 0, "== op version", __FILE__, __LINE__);

	const df_app_version v127_4 = df_app_version_parse(df_cs("127.4"));
	const df_app_version v1_27_4 = df_app_version_parse(df_cs("1.27.4"));
	df_expect_text_ieq(t, df_cs("1.27.4"), df_app_version_to_string(v127_4, dd_slice_of(buf, sizeof buf)),
	                   "two-part version", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_version_compare(v127_4, v1_27_4) == 0, "both forms are one version", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_app_version_compare(df_app_version_parse(df_cs("127.5")), v1_27_4) > 0,
	                  "an offer in the old form is newer", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_app_version_compare(df_app_version_parse(df_cs("1.28.0")),
	                                         df_app_version_parse(df_cs("127.9"))) > 0,
	                  "the next line is newer", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_version_compare(df_app_version_parse(df_cs("1.27.4.1316")), v1_27_4) == 0,
	                  "a build is not the version", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_version_compare(df_app_version_parse(df_cs("127.4.1316")), v1_27_4) == 0,
	                  "nor in the two-part form", __FILE__, __LINE__);
	df_expect_i32_eq(t, 127, df_app_version_line(v1_27_4), "the release line", __FILE__, __LINE__);
}

static void should_handle_cyrillic_case_folding(dd_test* t)
{
	uint8_t buf[64];
	size_t len = 0;
	const dd_string upper_ha = df_cs("\xd0\xa5");
	const dd_string lower_ha = df_cs("\xd1\x85");
	if (DD_EXPECT_OK(t, txt_lower_string(upper_ha, dd_slice_of(buf, sizeof buf), &len)))
	{
		df_expect_text_eq(t, lower_ha, dd_string_make(buf, len), "Cyrillic to_lower", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 0, txt_icmp(upper_ha, lower_ha), "Cyrillic icmp", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xd0\x90"), df_cs("\xd0\xb0")), "\xd0\x90 == \xd0\xb0", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xd0\x91"), df_cs("\xd0\xb1")), "\xd0\x91 == \xd0\xb1", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xd0\xaf"), df_cs("\xd1\x8f")), "\xd0\xaf == \xd1\x8f", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xd0\xa2"), df_cs("\xd1\x82")), "T == t cyrillic", __FILE__, __LINE__);
	if (DD_EXPECT_OK(t, txt_lower_string(df_cs("\xd0\xa2\xd0\xb5\xd0\xba\xd1\x81\xd1\x82"),
	                                     dd_slice_of(buf, sizeof buf), &len)))
	{
		df_expect_text_eq(t, df_cs("\xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82"), dd_string_make(buf, len),
		                  "to_lower cyrillic word", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 0,
	                 txt_icmp(df_cs("\xd0\xa2\xd0\xb5\xd0\xba\xd1\x81\xd1\x82"),
	                          df_cs("\xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82")),
	                 "mixed Cyrillic icmp", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  txt_icmp(df_cs("\xd0\x9c\xd0\x9e\xd0\xa1\xd0\x9a\xd0\x92\xd0\x90"),
	                           df_cs("\xd0\xbc\xd0\xbe\xd1\x81\xd0\xba\xd0\xb2\xd0\xb0")) == 0,
	                  "MOSKVA icmp", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xce\x9f"), df_cs("\xce\xbf")), "Greek omicron case-folds", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, txt_icmp(df_cs("\xce\x9f"), df_cs("s")) == 0, "Greek omicron is not ASCII s", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, txt_icmp(df_cs("\xce\xbf"), df_cs("y")) == 0, "Greek omicron is not ASCII y", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, txt_normalize_for_compare(0x03bf), txt_normalize_for_compare(0x039f),
	                 "Greek omicron normalizes consistently", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_normalize_for_compare(0x039f) == (uint32_t)'s',
	                  "Greek omicron does not normalize to ASCII s", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_normalize_for_compare(0x03bf) == (uint32_t)'y',
	                  "Greek omicron does not normalize to ASCII y", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xc3\x80"), df_cs("\xc3\xa0")), "A-grave icmp", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xc3\x96"), df_cs("\xc3\xb6")), "O-umlaut icmp", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs("\xc3\x98"), df_cs("\xc3\xb8")), "O-stroke icmp", __FILE__, __LINE__);
}

static void should_case_fold_korean(dd_test* t)
{
	uint8_t buf[64];
	size_t len = 0;
	const dd_string family = df_cs("\xea\xb0\x80\xec\xa1\xb1");
	if (DD_EXPECT_OK(t, txt_lower_string(family, dd_slice_of(buf, sizeof buf), &len)))
	{
		df_expect_text_eq(t, family, dd_string_make(buf, len), "Korean to_lower identity", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 0, txt_icmp(family, family), "Korean icmp equal", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0xAC00u, txt_normalize_for_compare(0xAC00u), "Hangul normalise identity", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_icmp(family, df_cs("\xec\x97\xac\xed\x96\x89")) != 0,
	                  "different Korean words differ", __FILE__, __LINE__);
}

static void should_parse_facebook_json(dd_test* t)
{
	uint8_t dir_buf[DF_PATH_CAP];
	const dd_string dir = df_test_files_folder(dd_slice_of(dir_buf, sizeof dir_buf));
	char path_buf[DF_PATH_CAP];
	(void)snprintf(path_buf, sizeof path_buf, "%.*s/place.json", (int)dir.len, (const char*)dir.p);

	df_array bytes;
	df_array_init(&bytes, 1);
	if (!DD_EXPECT_OK(t, df_test_read_file(df_cs(path_buf), &bytes)))
	{
		df_array_free(&bytes);
		return;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const txt_json* doc = NULL;
	if (DD_EXPECT_OK(t, txt_json_parse(dd_string_make(bytes.p, bytes.count), &scratch, &pack, &doc, NULL)))
	{
		const txt_json_node root = txt_json_root(doc);
		const txt_json_node result = txt_json_find(doc, root, df_cs("result"));
		const txt_json_node ac = txt_json_find(doc, result, df_cs("address_components"));
		df_expect_size_eq(t, 5, txt_json_element_count(doc, ac), "data", __FILE__, __LINE__);
		const txt_json_node first = txt_json_element(doc, ac, 0);
		const txt_json_node ln = txt_json_find(doc, first, df_cs("long_name"));
		df_expect_text_ieq(t, df_cs("WC1X"), txt_json_string(doc, ln), "long_name", __FILE__, __LINE__);
		dd_block_free(&doc->block, df_alloc());
	}
	dd_arena_free(&scratch);
	df_array_free(&bytes);
}

static void should_query_kdtree_bounds(dd_test* t)
{
	df_kd_points pts;
	df_kd_points_init(&pts);
	for (int32_t gx = 0; gx < 10; ++gx)
	{
		for (int32_t gy = 0; gy < 10; ++gy)
		{
			(void)df_kd_points_push(&pts, (float)gx, (float)gy, (uint32_t)(gx * 10 + gy), 0, 0, 0.0f);
		}
	}

	df_kd_tree tree;
	df_kd_tree_init(&tree);
	(void)df_kd_tree_build(&tree, &pts);

	df_array found;
	df_array_init(&found, sizeof(df_kd_coordinates));
	(void)df_kd_tree_find_in_bounds(&tree, &pts, 2.5f, 2.5f, 5.5f, 5.5f, &found);
	df_expect_size_eq(t, 9, found.count, "window count", __FILE__, __LINE__);
	for (size_t i = 0; i < found.count; ++i)
	{
		const df_kd_coordinates* c = (const df_kd_coordinates*)df_array_at(&found, i);
		df_expect_bool_eq(t, true, c->x >= 2.5f && c->x <= 5.5f && c->y >= 2.5f && c->y <= 5.5f, "point in range",
		                  __FILE__, __LINE__);
	}

	df_array_clear(&found);
	(void)df_kd_tree_find_in_bounds(&tree, &pts, 100.0f, 100.0f, 200.0f, 200.0f, &found);
	df_expect_size_eq(t, 0, found.count, "empty window", __FILE__, __LINE__);

	df_array_clear(&found);
	(void)df_kd_tree_find_in_bounds(&tree, &pts, -1.0f, -1.0f, 100.0f, 100.0f, &found);
	df_expect_size_eq(t, 100, found.count, "full window", __FILE__, __LINE__);

	df_array_free(&found);
	df_kd_tree_free(&tree);
	df_kd_points_free(&pts);
}

static df_pointd rotate_point_rad(df_pointd p, double angle, df_pointd center)
{
	const double s = sin(angle);
	const double c = cos(angle);
	const double dx = p.x - center.x;
	const double dy = p.y - center.y;
	return (df_pointd){center.x + dx * c - dy * s, center.y + dx * s + dy * c};
}

static void should_rotate_points(dd_test* t)
{
	const double quarter_turn = 3.14159265358979323846 / 2.0;
	const df_pointd origin = {0.0, 0.0};
	const df_pointd point = {2.0, 3.0};

	const df_pointd zero = rotate_point_rad(point, 0.0, origin);
	df_expect_bool_eq(t, true, fabs(point.x - zero.x) < 1e-9 && fabs(point.y - zero.y) < 1e-9, "zero-angle identity",
	                  __FILE__, __LINE__);

	const df_pointd quarter = rotate_point_rad((df_pointd){2.0, 0.0}, quarter_turn, origin);
	df_expect_bool_eq(t, true, fabs(quarter.x - 0.0) < 1e-9 && fabs(quarter.y - 2.0) < 1e-9, "quarter turn", __FILE__,
	                  __LINE__);

	const df_pointd center = {10.0, 10.0};
	const df_pointd full = rotate_point_rad(point, quarter_turn * 4.0, center);
	df_expect_bool_eq(t, true, fabs(point.x - full.x) < 1e-9 && fabs(point.y - full.y) < 1e-9,
	                  "full turn around center", __FILE__, __LINE__);

	const df_pointd rotated = rotate_point_rad(point, quarter_turn, center);
	const df_pointd restored = rotate_point_rad(rotated, -quarter_turn, center);
	df_expect_bool_eq(t, true, fabs(point.x - restored.x) < 1e-9 && fabs(point.y - restored.y) < 1e-9,
	                  "inverse rotation", __FILE__, __LINE__);

	const double dx_before = point.x - center.x;
	const double dy_before = point.y - center.y;
	const double dx_after = rotated.x - center.x;
	const double dy_after = rotated.y - center.y;
	df_expect_near(t, dx_before * dx_before + dy_before * dy_before, dx_after * dx_after + dy_after * dy_after, 1e-9,
	               "distance preserved", __FILE__, __LINE__);
}

static void should_intersect_rectangle_bounds(dd_test* t)
{
	const ld_rectf a = {0.0f, 0.0f, 2.0f, 2.0f};
	const ld_rectf b = {1.0f, 1.0f, 2.0f, 2.0f};
	df_expect_bool_eq(t, true, ld_rectf_intersects(a, b), "overlap intersects", __FILE__, __LINE__);
	const ld_rectf out = ld_rectf_intersect(a, b);
	df_expect_bool_eq(t, true,
	                  fabs((double)out.x - 1.0) < 1e-6 && fabs((double)out.y - 1.0) < 1e-6 &&
	                      fabs((double)out.width - 1.0) < 1e-6 && fabs((double)out.height - 1.0) < 1e-6,
	                  "overlap result", __FILE__, __LINE__);

	const ld_rectf sep = {2.0f, 2.0f, 1.0f, 1.0f};
	df_expect_bool_eq(t, false, ld_rectf_intersects((ld_rectf){0.0f, 0.0f, 1.0f, 1.0f}, sep), "separated", __FILE__,
	                  __LINE__);
	const ld_rectf sep_out = ld_rectf_intersect((ld_rectf){0.0f, 0.0f, 1.0f, 1.0f}, sep);
	df_expect_bool_eq(t, true, sep_out.width <= 0.0f || sep_out.height <= 0.0f, "separated result is empty", __FILE__,
	                  __LINE__);

	const ld_rectf big = {0.0f, 0.0f, 4.0f, 4.0f};
	const ld_rectf inner = {1.0f, 1.0f, 1.0f, 1.0f};
	df_expect_bool_eq(t, true, ld_rectf_intersects(big, inner), "contained", __FILE__, __LINE__);
	const ld_rectf cont_out = ld_rectf_intersect(big, inner);
	df_expect_bool_eq(t, true,
	                  fabs((double)cont_out.x - 1.0) < 1e-6 && fabs((double)cont_out.y - 1.0) < 1e-6 &&
	                      fabs((double)cont_out.width - 1.0) < 1e-6 && fabs((double)cont_out.height - 1.0) < 1e-6,
	                  "contained result", __FILE__, __LINE__);

	df_expect_bool_eq(t, false,
	                  ld_rectf_intersects((ld_rectf){0.0f, 0.0f, 1.0f, 1.0f}, (ld_rectf){1.0f, 0.0f, 1.0f, 1.0f}),
	                  "touching edge", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  ld_rectf_intersects((ld_rectf){0.0f, 0.0f, 0.0f, 1.0f}, (ld_rectf){0.0f, 0.0f, 1.0f, 1.0f}),
	                  "zero-size input", __FILE__, __LINE__);

	const ld_rectf asym_a = {1.0f, 1.0f, 3.0f, 2.0f};
	const ld_rectf asym_b = {2.0f, 0.0f, 1.0f, 4.0f};
	df_expect_bool_eq(t, true, ld_rectf_intersects(asym_a, asym_b), "asymmetric overlap", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ld_rectf_intersects(asym_b, asym_a), "symmetric overlap", __FILE__, __LINE__);
	const ld_rectf asym_out = ld_rectf_intersect(asym_a, asym_b);
	const ld_rectf sym_out = ld_rectf_intersect(asym_b, asym_a);
	df_expect_bool_eq(t, true,
	                  fabs((double)(asym_out.x - sym_out.x)) < 1e-6 && fabs((double)(asym_out.y - sym_out.y)) < 1e-6 &&
	                      fabs((double)(asym_out.width - sym_out.width)) < 1e-6 &&
	                      fabs((double)(asym_out.height - sym_out.height)) < 1e-6,
	                  "intersection is symmetric", __FILE__, __LINE__);

	ld_rectf aliased = {0.0f, 0.0f, 2.0f, 2.0f};
	const bool aliased_hit = ld_rectf_intersects(aliased, b);
	aliased = ld_rectf_intersect(aliased, b);
	df_expect_bool_eq(t, true, aliased_hit, "aliased output", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fabs((double)aliased.x - 1.0) < 1e-6 && fabs((double)aliased.y - 1.0) < 1e-6 &&
	                      fabs((double)aliased.width - 1.0) < 1e-6 && fabs((double)aliased.height - 1.0) < 1e-6,
	                  "aliased result", __FILE__, __LINE__);
}

static void should_find_the_closest_kdtree_point(dd_test* t)
{
	df_kd_points pts;
	df_kd_points_init(&pts);
	float exp_x[400];
	float exp_y[400];
	uint32_t seed = 12345u;
	for (uint32_t i = 0; i < 400u; ++i)
	{
		seed = seed * 1664525u + 1013904223u;
		const float x = (float)(seed % 100000u) * 0.00001f * 4.0f;
		seed = seed * 1664525u + 1013904223u;
		const float y = (float)(seed % 100000u) * 0.00001f * 400.0f;
		exp_x[i] = x;
		exp_y[i] = y;
		(void)df_kd_points_push(&pts, x, y, i * 3u + 1u, 7u, i, 0.0f);
	}

	df_kd_tree tree;
	df_kd_tree_init(&tree);
	(void)df_kd_tree_build(&tree, &pts);

	const float qx[4] = {0.0f, 2.0f, 3.9f, -40.0f};
	const float qy[4] = {0.0f, 200.0f, 399.0f, -40.0f};
	for (int q = 0; q < 4; ++q)
	{
		double best_d2 = DBL_MAX;
		for (uint32_t i = 0; i < 400u; ++i)
		{
			const double dx = (double)exp_x[i] - (double)qx[q];
			const double dy = (double)exp_y[i] - (double)qy[q];
			const double d2 = dx * dx + dy * dy;
			if (d2 < best_d2)
			{
				best_d2 = d2;
			}
		}
		df_kd_coordinates found;
		df_expect_bool_eq(t, true, df_kd_tree_find_closest(&tree, &pts, qx[q], qy[q], 1.0f, &found), "found closest",
		                  __FILE__, __LINE__);
		const double fdx = (double)found.x - (double)qx[q];
		const double fdy = (double)found.y - (double)qy[q];
		df_expect_near(t, best_d2, fdx * fdx + fdy * fdy, 1e-6 * (best_d2 > 1.0 ? best_d2 : 1.0),
		               "matches brute-force nearest", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, found.id < 400u, "record identifies a point", __FILE__, __LINE__);
		if (found.id < 400u)
		{
			df_expect_bool_eq(t, true,
			                  fabs((double)found.x - (double)exp_x[found.id]) < 1e-6 &&
			                      fabs((double)found.y - (double)exp_y[found.id]) < 1e-6,
			                  "record travels with its coordinate", __FILE__, __LINE__);
		}
		df_expect_u32_eq(t, found.id * 3u + 1u, found.offset, "every record field travels together", __FILE__,
		                 __LINE__);
	}

	df_kd_points none;
	df_kd_points_init(&none);
	df_kd_tree empty;
	df_kd_tree_init(&empty);
	(void)df_kd_tree_build(&empty, &none);
	df_expect_bool_eq(t, true, df_kd_tree_is_empty(&empty), "an empty point set builds no nodes", __FILE__, __LINE__);
	df_kd_tree_free(&empty);
	df_kd_points_free(&none);

	df_kd_tree_free(&tree);
	df_kd_points_free(&pts);
}

static void should_weigh_longitude_by_latitude_when_finding_the_closest(dd_test* t)
{
	df_kd_points pts;
	df_kd_points_init(&pts);
	(void)df_kd_points_push(&pts, 60.0f, 1.0f, 0, 0, 0, 0.0f);
	(void)df_kd_points_push(&pts, 60.8f, 0.0f, 0, 0, 1, 0.0f);

	df_kd_tree tree;
	df_kd_tree_init(&tree);
	(void)df_kd_tree_build(&tree, &pts);

	df_kd_coordinates raw;
	(void)df_kd_tree_find_closest(&tree, &pts, 60.0f, 0.0f, 1.0f, &raw);
	df_expect_u32_eq(t, 1u, raw.id, "raw degrees pick the point that is fewer degrees away", __FILE__, __LINE__);

	df_kd_coordinates weighted;
	(void)df_kd_tree_find_closest(&tree, &pts, 60.0f, 0.0f, 0.5f, &weighted);
	df_expect_u32_eq(t, 0u, weighted.id, "weighting longitude picks the point that is actually nearer", __FILE__,
	                 __LINE__);

	df_kd_tree_free(&tree);
	df_kd_points_free(&pts);

	df_kd_points equator;
	df_kd_points_init(&equator);
	(void)df_kd_points_push(&equator, 0.0f, 1.0f, 0, 0, 0, 0.0f);
	(void)df_kd_points_push(&equator, 0.8f, 0.0f, 0, 0, 1, 0.0f);

	df_kd_tree equator_tree;
	df_kd_tree_init(&equator_tree);
	(void)df_kd_tree_build(&equator_tree, &equator);
	df_kd_coordinates eq_closest;
	(void)df_kd_tree_find_closest(&equator_tree, &equator, 0.0f, 0.0f, 1.0f, &eq_closest);
	df_expect_u32_eq(t, 1u, eq_closest.id, "on the equator a degree is a degree either way", __FILE__, __LINE__);

	df_kd_tree_free(&equator_tree);
	df_kd_points_free(&equator);
}

static void should_bucket_performance_latency(dd_test* t)
{
	/* Latency counters moved to per-subsystem structs in app_perf.h; verify df_perf_max_u32. */
	uint32_t slot = 16666u;
	df_perf_max_u32(&slot, 16667u);
	df_perf_max_u32(&slot, 50000u);
	df_perf_max_u32(&slot, 100000u);
	df_expect_u32_eq(t, 100000u, slot, "max latency tracked", __FILE__, __LINE__);
}

static void should_round_trip_base64(dd_test* t)
{
	uint8_t enc[256];
	uint8_t dec[256];
	size_t written = 0;

	(void)txt_base64_encode((dd_view_u8){NULL, 0}, dd_slice_of(enc, sizeof enc), &written);
	df_expect_text_eq(t, df_cs(""), dd_string_make(enc, written), "empty encodes to empty", __FILE__, __LINE__);

	(void)txt_base64_encode(dd_view_u8_make((const uint8_t*)"M", 1), dd_slice_of(enc, sizeof enc), &written);
	df_expect_text_eq(t, df_cs("TQ=="), dd_string_make(enc, written), "one byte pads twice", __FILE__, __LINE__);

	(void)txt_base64_encode(dd_view_u8_make((const uint8_t*)"Ma", 2), dd_slice_of(enc, sizeof enc), &written);
	df_expect_text_eq(t, df_cs("TWE="), dd_string_make(enc, written), "two bytes pad once", __FILE__, __LINE__);

	(void)txt_base64_encode(dd_view_u8_make((const uint8_t*)"Man", 3), dd_slice_of(enc, sizeof enc), &written);
	df_expect_text_eq(t, df_cs("TWFu"), dd_string_make(enc, written), "three bytes need no padding", __FILE__,
	                  __LINE__);

	for (uint32_t length = 0; length < 64u; ++length)
	{
		uint8_t data[64];
		for (uint32_t i = 0; i < length; ++i)
		{
			data[i] = (uint8_t)((i * 61u + 7u) & 0xffu);
		}
		size_t enc_len = 0;
		size_t dec_len = 0;
		(void)txt_base64_encode(dd_view_of(data, length), dd_slice_of(enc, sizeof enc), &enc_len);
		(void)txt_base64_decode(dd_string_make(enc, enc_len), dd_slice_of(dec, sizeof dec), &dec_len);
		df_expect_size_eq(t, (size_t)length, dec_len, "decoded length matches", __FILE__, __LINE__);
		if (length > 0)
		{
			df_expect_i32_eq(t, 0, memcmp(dec, data, length), "base64 round trips every length", __FILE__, __LINE__);
		}
	}

	uint8_t all[256];
	for (uint32_t i = 0; i < 256u; ++i)
	{
		all[i] = (uint8_t)i;
	}
	uint8_t enc_all[512];
	uint8_t dec_all[256];
	size_t enc_all_len = 0;
	size_t dec_all_len = 0;
	(void)txt_base64_encode(dd_view_of(all, sizeof all), dd_slice_of(enc_all, sizeof enc_all), &enc_all_len);
	(void)txt_base64_decode(dd_string_make(enc_all, enc_all_len), dd_slice_of(dec_all, sizeof dec_all), &dec_all_len);
	df_expect_bool_eq(t, true, dec_all_len == sizeof all && memcmp(dec_all, all, sizeof all) == 0,
	                  "every byte value round trips", __FILE__, __LINE__);
}

static void should_rank_the_most_common_values(dd_test* t)
{
	df_text_word_counts counts;
	df_text_word_counts_init(&counts);
	for (int i = 0; i < 3; ++i)
	{
		(void)df_text_count_ranges(&counts, df_cs("alpha"));
	}
	for (int i = 0; i < 11; ++i)
	{
		(void)df_text_count_ranges(&counts, df_cs("bravo"));
	}
	for (int i = 0; i < 7; ++i)
	{
		(void)df_text_count_ranges(&counts, df_cs("charlie"));
	}
	(void)df_text_count_ranges(&counts, df_cs("delta"));

	df_array top;
	df_array_init(&top, sizeof(dd_string));
	(void)df_top_strings(&counts, 2, &top);
	df_expect_size_eq(t, 2, top.count, "the limit bounds the result", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("bravo"), *(const dd_string*)df_array_at(&top, 0), "first by name", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("charlie"), *(const dd_string*)df_array_at(&top, 1), "second by name", __FILE__,
	                   __LINE__);

	df_array_clear(&top);
	(void)df_top_strings(&counts, 10, &top);
	df_expect_size_eq(t, 4, top.count, "a limit above the size returns everything", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("alpha"), *(const dd_string*)df_array_at(&top, 0),
	                   "sorted by name when nothing is dropped", __FILE__, __LINE__);

	df_array_clear(&top);
	(void)df_top_strings(&counts, 0, &top);
	df_expect_size_eq(t, 0, top.count, "a zero limit returns nothing", __FILE__, __LINE__);

	df_text_word_counts empty_counts;
	df_text_word_counts_init(&empty_counts);
	df_array_clear(&top);
	(void)df_top_strings(&empty_counts, 5, &top);
	df_expect_size_eq(t, 0, top.count, "no counts returns nothing", __FILE__, __LINE__);
	df_text_word_counts_free(&empty_counts);

	df_text_word_counts tied;
	df_text_word_counts_init(&tied);
	char tied_names[200][16];
	for (int32_t i = 0; i < 200; ++i)
	{
		const int n = snprintf(tied_names[i], sizeof tied_names[i], "value-%03" PRId32, i);
		df_text_word_count* entry = (df_text_word_count*)df_array_push(&tied.entries);
		entry->word = dd_string_make((const uint8_t*)tied_names[i], (size_t)n);
		entry->count = i;
	}
	static const char* const tie_labels[3] = {"tie-a", "tie-b", "tie-c"};
	for (size_t i = 0; i < 3; ++i)
	{
		df_text_word_count* entry = (df_text_word_count*)df_array_push(&tied.entries);
		entry->word = df_cs(tie_labels[i]);
		entry->count = 250;
	}
	df_array_clear(&top);
	(void)df_top_strings(&tied, 5, &top);
	df_expect_size_eq(t, 5, top.count, "large candidate set is limited", __FILE__, __LINE__);
	if (top.count == 5)
	{
		df_expect_text_eq(t, df_cs("tie-a"), *(const dd_string*)df_array_at(&top, 0), "ties are retained by name",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("tie-b"), *(const dd_string*)df_array_at(&top, 1), "second tie retained by name",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("tie-c"), *(const dd_string*)df_array_at(&top, 2), "third tie retained by name",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("value-198"), *(const dd_string*)df_array_at(&top, 3), "next non-tie retained",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("value-199"), *(const dd_string*)df_array_at(&top, 4), "highest non-tie retained",
		                  __FILE__, __LINE__);
	}
	df_text_word_counts_free(&tied);

	df_array_free(&top);
	df_text_word_counts_free(&counts);
}

static void should_count_memory_by_consumer(dd_test* t)
{
	const dd_allocator* tagged = df_alloc_process_for(DF_MEMORY_SIDEBAR);
	const df_memory_usage before = df_memory_usage_now(DF_MEMORY_SIDEBAR);
	const size_t size = (size_t)before.peak_bytes + 4096u;
	void* block = dd_alloc(tagged, size);
	if (!df_expect_bool_eq(t, true, block != NULL, "a tagged block is made", __FILE__, __LINE__))
	{
		return;
	}
	const df_memory_usage held = df_memory_usage_now(DF_MEMORY_SIDEBAR);
	dd_free(tagged, block, size);
	const df_memory_usage after = df_memory_usage_now(DF_MEMORY_SIDEBAR);

	df_expect_u64_eq(t, before.live_bytes + size, held.live_bytes, "the block's bytes are counted", __FILE__, __LINE__);
	df_expect_u64_eq(t, before.live_blocks + 1, held.live_blocks, "the block is counted", __FILE__, __LINE__);
	df_expect_u64_eq(t, before.live_bytes, after.live_bytes, "freeing takes the bytes back", __FILE__, __LINE__);
	df_expect_u64_eq(t, before.live_blocks, after.live_blocks, "freeing takes the block back", __FILE__, __LINE__);
	df_expect_u64_eq(t, held.live_bytes, after.peak_bytes, "the peak stays", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_alloc_for(DF_MEMORY_SIDEBAR) == t->alloc, "a test's tally is not bypassed", __FILE__,
	                  __LINE__);
}

static const dd_test_case util_cases[] = {
	{"Should count memory by consumer", should_count_memory_by_consumer},
	{"Should natural compare", should_icmp_natural},
	{"Should name files after the application", should_name_files_after_the_application},
	{"Should keep the last file type opened", should_keep_the_last_file_type_opened},
	{"Should detect utf16 either way round", should_detect_utf16_either_way_round},
	{"Should complete result scope", should_complete_result_scope},
	{"Should abort result scope during exception", should_abort_result_scope_during_exception},
	{"Should cancel superseded tokens", should_cancel_superseded_tokens},
	{"Should reserve an empty array exactly", should_reserve_an_empty_array_exactly},
	{"Should give each array allocation a new generation", should_give_each_array_allocation_a_new_generation},
	{"Should group elements by folder", should_group_elements_by_folder},
	{"Should follow the filesystem for path identity", should_follow_the_filesystem_for_path_identity},
	{"Should move paths with their folders", should_move_paths_with_their_folders},
	{"Should parse root child paths", should_parse_files_directly_under_the_root},
	{"Should not combine a folder with an empty name", should_not_combine_a_folder_with_an_empty_name},
	{"Should copy a path whole or not at all", should_copy_a_path_whole_or_not_at_all},
	{"Should report file presence", should_report_file_presence},
	{"Should leave other test fixture folders alone", df_test_fixture_run_preserves_other_folders},
	{"Should map files", should_map_files},
	{"Should save a blob without truncating the destination", should_save_a_blob_without_truncating_the_destination},
	{"Should intern strings", should_intern_strings},
	{"Should hold interned text in 32 bits", should_hold_interned_text_in_32_bits},
	{"Should refuse text too long to intern", should_refuse_text_too_long_to_intern},
	{"Should round-trip base64", should_round_trip_base64},
	{"Should rank the most common values", should_rank_the_most_common_values},
	{"Should calc HMAC SHA1", should_calc_HMACSHA1},
	{"Should calc Hashes", should_calc_hashes},
	{"Should calc perceptual hashes", should_calc_perceptual_hashes},
	{"Should recognise the same picture", should_recognise_the_same_picture},
	{"Should recognise a rotated picture", should_recognise_a_rotated_picture},
	{"Should rotate points", should_rotate_points},
	{"Should convert Utf8", should_convert_utf8},
	{"Should split", should_split},
	{"Should split genre", should_split_genre},
	{"Should extract url", should_extract_url},
	{"Should parse dates", should_parse_dates},
	{"Should convert local dates with date specific rules", should_convert_local_dates_with_date_specific_rules},
	{"Should detect wildcard", should_detect_wildcard},
	{"Should match wildcard", should_match_wildcard},
	{"Should compare versions", should_compare_versions},
	{"Should parse command line", should_parse_command_line},
	{"Should parse start arguments whole", should_parse_start_arguments_whole},
	{"Should read switches from a long command line", should_read_switches_from_a_long_command_line},
	{"Should trim strings", should_trim_strings},
	{"Should format text", should_format_text},
	{"Should reject invalid assertion inputs", should_reject_invalid_assertion_inputs},
	{"Should format a double of any magnitude", should_format_a_double_of_any_magnitude},
	{"Should find text", should_find_text},
	{"Should parse facebook Json", should_parse_facebook_json},
	{"Should handle Cyrillic case folding", should_handle_cyrillic_case_folding},
	{"Should case-fold Korean", should_case_fold_korean},
	{"Should query kd-tree bounds", should_query_kdtree_bounds},
	{"Should intersect rectangle bounds", should_intersect_rectangle_bounds},
	{"Should find the closest kd-tree point", should_find_the_closest_kdtree_point},
	{"Should weigh longitude by latitude when finding the closest",
     should_weigh_longitude_by_latitude_when_finding_the_closest},
	{"Should bucket performance latency", should_bucket_performance_latency},
};

const dd_test_suite df_test_util_suite = {
	"util",
	util_cases,
	sizeof util_cases / sizeof util_cases[0],
};
